/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Bounded Ethernet sessions after the Port1 handoff. Keep the existing
 * experimental owner independent of the frame ABI of this module.
 */
#ifndef XGS_TX2_SESSION_H
#define XGS_TX2_SESSION_H

#include "tx2_fabric.h"
#include "tx2_ingress.h"
#include "tx2_service_loop.h"

#define TX2_SESSION_SECONDS 240

struct tx2_session {
	struct tx2_cycle c;
	struct tx2_fabric *owner;
	struct tx2_ingress ingress;
	struct tx2_rest_memory after;
	volatile unsigned go;
	unsigned jack, speed, attempts, slot_jack;
	int last_error;
};

static const struct tx2_frame_port *
tx2_session_port(const struct tx2_session *s)
{
	const struct tx2_port_bindings *b = &s->ingress.binding;

	for (unsigned i = 0; i < b->count; i++)
		if (b->ports[i].jack == s->jack)
			return (&b->ports[i]);
	return (NULL);
}

static bool
tx2_session_binding(const struct tx2_session *s, const struct tx2_fabric *f)
{
	const struct tx2_port_bindings *b = &s->ingress.binding;

	if (s->owner != f || s->ingress.phase != TX2_INGRESS_IDLE ||
	    s->ingress.bank != &f->lane.bank || !tx2_ingress_valid(&s->ingress) ||
	    b->count == 0 || f->measured.count != b->count)
		return (false);
	for (unsigned i = 0; i < b->count; i++)
		if (b->ports[i].jack != f->measured.ports[i].jack ||
		    b->ports[i].tag != f->measured.ports[i].tag)
			return (false);
	return (true);
}

static int
tx2_session_check(struct tx2_softc *sc, struct tx2_session *s, struct tx2_fabric *f, unsigned jack)
{
	struct tx2_cycle *c = &s->c;
	int error;

	c->ready = false;
	if (f->pending || jack != f->cable || !(f->lane.bank.acked & (1U << (jack - 1))) ||
	    c->fault || c->attached || c->active || tx2_fabric_quiet(sc, f))
		return (EBUSY);
	if (!s->owner) {
		error = tx2_ingress_init(&s->ingress, &f->lane.bank, sc->lab.ports, &f->trial->duplex);
		if (error)
			return (error);
		s->owner = f;
		c->trial = f->trial;
	}
	if (!tx2_session_binding(s, f) || !tx2_lif_evidence_valid(&f->lane.bank.ports[jack - 1]) ||
	    !tx2_send_equal(f->lane.bank.ports[jack - 1].mac, sc->lab.attrs->ports[jack - 1].mac, 6))
		return (EPERM);
	if ((error = tx2_fabric_links(sc, f, jack))) {
		if (error != ENOLINK)
			f->fault = true;
		return (error);
	}
	error = tx2_rest_memory(sc, &f->old, &f->last, f->trial->duplex.evidence.peer_mac, &c->memory);
	if (error || tx2_fabric_quiet(sc, f))
		return (error ? error : EIO);
	c->old = f->old;
	s->jack = jack;
	s->speed = f->speed;
	c->checks++;
	c->expires = sbinuptime() + 120 * SBT_1S;
	c->ready = true;
	return (0);
}

/* No ifnet and no IQ post for an unmeasured jack. Use live counter
 * observations, a fresh timebase and independent private packet copies.
 */
static int
tx2_session_learn(struct tx2_softc *sc, struct tx2_session *s, const struct tx2_fabric *f)
{
	struct tx2_cycle *c = &s->c;
	struct tx2_datapath *dp = &c->dp;
	struct tx2_duplex *d = &dp->duplex;
	const struct tx2_send_evidence *e = &c->trial->duplex.evidence;
	struct tx2_ingress_peer peer;
	int error;

	memcpy(peer.local_ip, e->local_ip, sizeof(peer.local_ip));
	memcpy(peer.peer_ip, e->peer_ip, sizeof(peer.peer_ip));
	memcpy(peer.mac, e->peer_mac, sizeof(peer.mac));
	error = tx2_ingress_begin(&s->ingress, &f->lane.bank.ports[s->jack - 1], &peer,
	    tx2_engine_time(sc));
	if (error)
		return (error);
	atomic_store_rel_int(&c->progress, 5);
	while (!atomic_load_acq_int(&c->halt) && sbinuptime() < c->until) {
		error = tx2_cycle_sample(sc, c);
		if (error)
			return (error);
		error = tx2_ingress_poll(&s->ingress, tx2_engine_time(sc), d->received, s->jack);
		if (error)
			return (error);
		for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
			if (d->consumed[q] == d->received[q])
				continue;
			error = tx2_stream_copy(sc, q, d->consumed[q]);
			if (error == EAGAIN && ++dp->retries <= 64)
				continue;
			if (error)
				return (error);
			error = tx2_ingress_frame(&s->ingress, q, d->consumed[q],
			    dp->slot, sizeof(dp->slot), s->jack);
			if (error && error != EINPROGRESS)
				return (error);
			d->consumed[q]++;
			atomic_store_rel_int(&c->rx, s->ingress.measurements);
			if (!error)
				return (0);
		}
		pause("tx2learn", 1);
	}
	return (ETIMEDOUT);
}

/* Configure static VLAN children while link and DMA are down. The
 * explicit go flag requires the selected parent already admin-up.
 */
static int
tx2_session_attach(struct tx2_session *s, const struct tx2_frame_port *port, const uint8_t mac[6])
{
	struct tx2_cycle *c = &s->c;
	struct tx2_native_status status;
	sbintime_t wait;
	int error;

	error = tx2_native_attach(&c->port, port, mac);
	c->attached = c->port.state != NULL;
	if (error)
		return (error);
	if ((error = tx2_native_enable(&c->port, c->until + SBT_1S)))
		return (error);
	wait = sbinuptime() + 60 * SBT_1S;
	do {
		if (atomic_load_acq_int(&c->halt))
			return (ECANCELED);
		tx2_native_status(&c->port, &status);
		if (status.enabled && status.admin && atomic_load_acq_int(&s->go))
			return (0);
		pause("tx2admin", MAX(1, hz / 100));
	} while (sbinuptime() < wait && sbinuptime() < c->expires);
	return (ETIMEDOUT);
}

/* Serialize all uses of the same rings with the original PF sx. Never
 * publish a measurement until stop, drain, POST sync and a full audit
 * including any slots that arrived while the queues were stopping.
 */
static int
tx2_session_run(struct tx2_softc *sc, struct tx2_session *s, struct tx2_fabric *f,
    unsigned jack, bool learn)
{
	struct tx2_cycle *c = &s->c;
	const struct tx2_frame_port *port;
	const uint8_t *mac;
	int error;

	if (!c->ready || c->attached || c->active || c->fault || sbinuptime() >= c->expires ||
	    jack != s->jack || jack != f->cable || f->pending || !tx2_session_binding(s, f) ||
	    !tx2_rest_same(&f->old, &c->old) || tx2_fabric_quiet(sc, f))
		return (EPERM);
	port = tx2_session_port(s);
	if ((port == NULL) != learn || !(f->lane.bank.acked & (1U << (jack - 1))))
		return (EINVAL);
	mac = f->lane.bank.ports[jack - 1].mac;
	c->ready = false;
	atomic_store_rel_int(&s->go, 0);
	atomic_store_rel_int(&c->progress, 1);
	atomic_store_rel_int(&c->halt, 0);
	atomic_store_rel_int(&c->rx, 0);
	atomic_store_rel_int(&c->tx, 0);
	atomic_store_rel_int(&c->active, 1);
	c->clears = c->posts = c->completions = c->skipped = 0;
	c->in4 = c->in6 = c->arp = c->out4 = c->out6 = c->outarp = 0;
	c->iq_enabled = c->changed = false;
	c->error = c->stop = c->backend = 0;
	memset(&c->dp, 0, sizeof(c->dp));
	/* A later net_check can select another jack without replacing this RX image. */
	s->slot_jack = jack;
	memset(&s->after, 0, sizeof(s->after));
	c->dp.duplex.rx = &c->dp.rx;
	c->dp.rx.master_off = true;
	c->dp.rx.attempted = true;
	s->attempts++;
	c->until = sbinuptime() + TX2_SESSION_SECONDS * SBT_1S;
	if (!learn && (error = tx2_session_attach(s, port, mac)))
		goto finish;
	error = tx2_fabric_links(sc, f, jack);
	if (error || s->speed != f->speed || !tx2_session_binding(s, f)) {
		if (error && error != ENOLINK)
			f->fault = true;
		if (!error)
			error = ENOLINK;
		goto finish;
	}
	sc->lab.dp = &c->dp;
	if (!(error = tx2_cycle_prepare(sc, c, &f->last, learn)) &&
	    !(error = tx2_cycle_arm(sc, c)))
		error = learn ? tx2_session_learn(sc, s, f) :
		    tx2_cycle_service(sc, c, port, mac, s->speed);
finish:
	c->stop = tx2_cycle_stop(sc, c);
	if (c->attached)
		c->backend = tx2_native_stop(&c->port);
	if (c->stop || c->backend)
		error = EIO;
	if (!error) {
		port = tx2_session_port(s);
		if (sc->lab.dp != &c->dp || !port || !tx2_ingress_valid(&s->ingress) ||
		    s->ingress.phase != TX2_INGRESS_IDLE || !c->dp.rx.synced || !c->dp.rx.drained ||
		    c->dp.rx.stopped != TX2_RINGS_COUNT || !c->dp.rx.master_off || !c->dp.rx.idle ||
		    !c->dp.iq_idle || c->dp.rx_handed || c->dp.tx_handed ||
		    tx2_rest_memory(sc, &c->next, port, c->trial->duplex.evidence.peer_mac, &s->after))
			error = EIO;
	}
	if (!error) {
		c->dp.rx.complete = true;
		f->last = *port;
		f->old = c->next;
		f->measured = s->ingress.binding;
		f->windows++;
		c->runs++;
		tx2_mb_packet = f->old.packet;
		sc->lab.dp = &f->parked;
		if (tx2_fabric_quiet(sc, f))
			error = EIO;
	}
	if (error && (c->changed || c->stop || c->backend || f->fault)) {
		f->fault = c->fault = true;
		tx2_ingress_stop(&s->ingress);
	}
	/* Keep the old control paths closed until successful detach. */
	sc->lab.dp = c->attached || c->fault ? &c->dp : &f->parked;
	c->error = error;
	atomic_store_rel_int(&c->active, 0);
	return (error);
}

#endif
