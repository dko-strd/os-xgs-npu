/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Measured jack service on the existing XGS 4500r1 PF. The first
 * window stops after a single verified credit return. Later windows
 * may reuse slots. Never promote a link change to a packet binding.
 */
#ifndef XGS_TX2_LAN_H
#define XGS_TX2_LAN_H

#include "tx2_panel.h"
#include "tx2_lan_ports.h"
#include "tx2_keep.h"
#include "tx2_filter.h"
#include <sys/limits.h>

#define TX2_LAN_SECONDS         240U
#define TX2_LAN_BATCH           32U

struct tx2_lan {
	struct tx2_running run;
	struct tx2_native other[TX2_FRAME_PORTS];
	struct tx2_cycle reset;
	struct tx2_filter group[TX2_FRAME_PORTS];
	struct tx2_keep saved;
	struct tx2_fabric *reserved;
	unsigned attempts, windows, mask;
	bool short_run, proven, held, multi, submitting, keep;
	int last_error;
	/* Public counters are not part of the resettable window state. */
	volatile unsigned active, go, halt, phase, speed, scans, rx, tx, returned;
	volatile unsigned selected, admin, carrier;
};

static void
tx2_lan_progress(struct tx2_lan *s, unsigned phase)
{
	struct tx2_running *r = &s->run;

	atomic_store_rel_int(&s->speed, r->link);
	atomic_store_rel_int(&s->scans, r->scans);
	atomic_store_rel_int(&s->rx, r->hw.c.rx);
	atomic_store_rel_int(&s->tx, r->hw.c.tx);
	atomic_store_rel_int(&s->returned, r->hw.credited);
	atomic_store_rel_int(&s->selected, r->panel.target.selected);
	atomic_store_rel_int(&s->admin, phase == 4 ? r->panel.admin.up : 0);
	atomic_store_rel_int(&s->carrier, phase == 4 ? r->panel.up : 0);
	atomic_store_rel_int(&s->phase, phase);
}

/* No pending move is necessary. A pending, empty jack is allowed only
 * at the BEFORE observation, with no TX or LIF. Its first link report
 * terminates service on the old jack. No new jack is selected here.
 */
static bool
tx2_lan_valid(struct tx2_softc *sc, struct tx2_fabric *f, unsigned jack,
    struct tx2_frame_port *out)
{
	if (!f || f->fault || jack != f->cable || !sc->lab.link ||
	    f->pending > TX2_FRAME_PORTS ||
	    !tx2_lan_ports(&f->measured, &f->lane.bank, sc->lab.ports, sc->lab.attrs,
	    sc->lab.link->target_epoch, jack, out))
		return (false);
	if (f->pending) {
		const struct tx2_jacks *p = &f->opened[f->pending - 1];
		struct tx2_jacks_target t = {
			.list = sc->lab.ports, .inventory = sc->lab.attrs, .bank = &f->lane.bank,
			.epoch = sc->lab.link->target_epoch, .jack = f->pending,
			.previous = jack, .isolated = true
		};

		if (p->next != TX2_JACK_AFTER || p->before != (1U << (jack - 1)) ||
		    p->posted != 3 || p->released != 3 || p->receipts != 3 ||
		    p->error || !tx2_jacks_identity(p, &t) || !tx2_jacks_progress(p))
			return (false);
	}
	return (true);
}

static int
tx2_lan_check(struct tx2_softc *sc, struct tx2_lan *s, struct tx2_fabric *f, unsigned jack)
{
	struct tx2_running *r = &s->run;
	struct tx2_cycle *c = &r->hw.c;
	struct tx2_frame_port port;
	int error;

	if (s->held || (s->mask && !s->reserved) || s->active || c->attached || c->fault ||
	    s->attempts >= INT_MAX)
		return (EBUSY);
	/* A failed replacement must not leave the previous check usable. */
	c->ready = false;
	if (tx2_fabric_quiet(sc, f))
		return (EBUSY);
	if (!tx2_lan_valid(sc, f, jack, &port))
		return (EPERM);
	if ((error = tx2_fabric_links(sc, f, jack))) {
		if (error != ENOLINK)
			f->fault = true;
		return (error);
	}
	if (tx2_carrier_result(&f->sample, jack, f->speed) ||
	    tx2_rest_memory(sc, &f->old, &f->last, f->trial->duplex.evidence.peer_mac, &c->memory) ||
	    tx2_fabric_quiet(sc, f))
		return (EIO);
	memset(r, 0, sizeof(*r));
	r->hw.port = port;
	r->hw.sources.binding.count = 1;
	r->hw.sources.binding.ports[0] = port;
	memcpy(r->hw.sources.peer[jack - 1], f->trial->duplex.evidence.peer_mac, 6);
	if (!tx2_sources_valid(&r->hw.sources))
		return (EPERM);
	r->fabric = f;
	r->target = (struct tx2_carrier_target){
		.measured = &f->measured, .proof = &f->lane.bank.ports[jack - 1],
		.jack = jack, .speed = f->speed, .session = s->attempts + 1
	};
	c->trial = f->trial;
	c->old = f->old;
	c->dp.duplex.rx = &c->dp.rx;
	c->dp.rx.master_off = true;
	c->dp.rx.attempted = true;
	c->expires = sbinuptime() + 120 * SBT_1S;
	c->ready = true;
	tx2_lan_progress(s, 0);
	return (0);
}

static const struct tx2_nwa_port *
tx2_lan_caps(const struct tx2_nwa_init *list, unsigned jack)
{
	if (!list || list->count != 18 || !jack || jack > TX2_FRAME_PORTS)
		return (NULL);
	for (unsigned i = 0; i < list->count; i++)
		if (list->ports[i].flags == 1 && list->ports[i].tag == tx2_ports_hypothesis[jack - 1])
			return (&list->ports[i]);
	return (NULL);
}

/* Consume a fresh stopped check. One fixed solicited-node group per
 * measured jack. Never post a SET from the active GET polling path.
 */
static int
tx2_lan_group(struct tx2_softc *sc, struct tx2_lan *s, struct tx2_fabric *f,
    unsigned jack, enum tx2_filter_op op)
{
	struct tx2_running *r = &s->run;
	struct tx2_cycle *c = &r->hw.c;
	const struct tx2_nwa_port *caps;
	struct tx2_filter *g;
	struct tx2_frame_port port;
	uint32_t msg[8];
	unsigned released;
	int error;

	if (!jack || jack > TX2_FRAME_PORTS || !c->ready || c->active || c->fault ||
	    c->attached || s->active || s->held || s->mask || tx2_polling || tx2_current ||
	    r->fabric != f || f->pending || jack != r->target.jack ||
	    sbinuptime() >= c->expires || !tx2_rest_same(&f->old, &c->old) ||
	    !tx2_lan_valid(sc, f, jack, &port) || port.tag != r->hw.port.tag ||
	    port.jack != r->hw.port.jack || tx2_fabric_quiet(sc, f))
		return (EPERM);
	g = &s->group[jack - 1];
	caps = tx2_lan_caps(sc->lab.ports, jack);
	if ((error = tx2_filter_group_request(g, caps, jack, op, msg)))
		return (error);
	c->ready = false;
	if ((error = tx2_fabric_links(sc, f, jack))) {
		if (error != ENOLINK)
			f->fault = true;
		return (error);
	}
	if (tx2_carrier_result(&f->sample, jack, r->target.speed) || sbinuptime() >= c->expires)
		return (ENOLINK);
	released = g->released;
	error = tx2_filter_group_once(g, caps, jack, op, &tx2_get_ops, tx2_post_attr, sc);
	if ((error && error != EOPNOTSUPP) || g->error || g->released != released + 1 ||
	    g->released != g->receipts || g->receipts != g->posted ||
	    (!!error != !!g->last_rc) || tx2_fabric_quiet(sc, f)) {
		f->fault = c->fault = true;
		return (error && error != EOPNOTSUPP ? error : EIO);
	}
	return (error);
}

/* The first recycling proof and the original single-port test leave
 * all other jacks closed. The separate multi-interface session enables
 * every measured jack with its own address, admin state and FIFO.
 */
static int
tx2_lan_attach(struct tx2_lan *s, bool resume)
{
	struct tx2_running *r = &s->run;
	struct tx2_cycle *c = &r->hw.c;
	struct tx2_fabric *f = r->fabric;
	struct tx2_native_status st;
	sbintime_t wait;
	int error;

	for (unsigned i = 0; i < f->measured.count; i++) {
		const struct tx2_frame_port *port = &f->measured.ports[i];
		unsigned j = port->jack - 1;
		struct tx2_native *b = &s->other[j];

		if (port->jack == r->target.jack)
			continue;
		if (resume) {
			r->panel.port[j] = b;
			error = tx2_native_resume(b, port, f->lane.bank.ports[j].mac, c->until + SBT_1S);
			if (error)
				return (error);
			continue;
		}
		error = tx2_native_attach(b, port, f->lane.bank.ports[j].mac);
		if (b->state)
			s->mask |= 1U << j;
		if (error)
			return (error);
		if (s->multi) {
			r->panel.port[j] = b;
			if ((error = tx2_native_enable(b, c->until + SBT_1S)))
				return (error);
			continue;
		}
		if ((error = tx2_native_stop(b)))
			return (error);
		tx2_native_status(b, &st);
		if (!st.attached || !st.stopped || st.enabled || st.admin || st.link ||
		    st.queued || st.rx || st.tx)
			return (EIO);
	}
	if (resume)
		error = tx2_native_resume(&c->port, &r->hw.port, r->target.proof->mac,
		    c->until + SBT_1S);
	else {
		error = tx2_native_attach(&c->port, &r->hw.port, r->target.proof->mac);
		c->attached = c->port.state != NULL;
		if (!error)
			error = tx2_native_enable(&c->port, c->until + SBT_1S);
	}
	if (error)
		return (error);
	if (s->multi)
		r->panel.port[r->target.jack - 1] = &c->port;
	wait = sbinuptime() + 60 * SBT_1S;
	tx2_lan_progress(s, 1);
	do {
		if (atomic_load_acq_int(&s->halt) == s->attempts)
			return (ECANCELED);
		r->generation = tx2_native_epoch(&c->port, &st);
		if (st.enabled && st.admin && !st.stopped && !st.link &&
		    atomic_load_acq_int(&s->go) == s->attempts)
			return (0);
		pause("tx2lan", MAX(1, hz / 100));
	} while (sbinuptime() < wait && sbinuptime() < c->expires);
	return (ETIMEDOUT);
}

static int
tx2_lan_input(struct tx2_softc *sc, struct tx2_running *r, unsigned q)
{
	struct tx2_refill *h = &r->hw;
	struct tx2_cycle *c = &h->c;
	struct tx2_recycle_ticket t;
	const uint8_t *frame = c->dp.slot + TX2_FRAME_RX_PREFIX;
	int error;

	for (unsigned i = 0; i < 4; i++) {
		error = tx2_recycle_rx(&h->ring, q, &t);
		if (error == EAGAIN)
			break;
		if (error || (error = tx2_refill_copy(sc, h, &t)))
			return (error);
		if (r->panel.target.selected) {
			if (!tx2_panel_fresh(sc, &r->panel, h->last_jack)) {
				c->skipped++;
				continue;
			}
			error = tx2_native_rx(r->panel.port[h->last_jack - 1],
			    c->dp.slot, sizeof(c->dp.slot));
		} else if (h->last_jack != r->target.jack)
			return (EPROTO);
		else
			error = tx2_running_fresh(sc, r) ?
			    tx2_native_rx(&c->port, c->dp.slot, sizeof(c->dp.slot)) : ENETDOWN;
		if (error == EACCES || error == ENETDOWN || error == ENOBUFS) {
			c->skipped++;
			continue;
		}
		if (error)
			return (error);
		switch (be16dec(frame + 12 + tx2_frame_tag_bytes(frame))) {
		case 0x0800: c->in4++; break;
		case 0x0806: c->arp++; break;
		case 0x86dd: c->in6++; break;
		default: return (EPROTO);
		}
		atomic_add_int(&c->rx, 1);
	}
	return (0);
}

static bool
tx2_lan_end(struct tx2_lan *s)
{
	return (atomic_load_acq_int(&s->halt) == s->attempts ||
	    sbinuptime() + 75 * SBT_1MS >= s->run.hw.c.until);
}

static int
tx2_lan_poll(struct tx2_softc *sc, struct tx2_lan *s)
{
	struct tx2_running *r = &s->run;
	struct tx2_refill *h = &r->hw;
	struct tx2_cycle *c = &h->c;
	const uint8_t *frame = c->frame.frame;
	unsigned before;
	int error;

	while (!tx2_lan_end(s)) {
		tx2_lan_progress(s, 4);
		if ((error = tx2_refill_sample(sc, h)))
			return (error);
		error = s->multi ? tx2_panel_tick(sc, r) : tx2_running_tick(sc, r);
		if (error) {
			/* The only anticipated foreign carrier is a separately
			 * prepared, still unbound jack. Never switch to it.
			 */
			unsigned n = r->fabric->pending;
			const struct tx2_attr_set *a = &r->monitor.sample;

			if (!s->multi && error == EPERM && n && n <= TX2_FRAME_PORTS &&
			    a->completed == n && a->ports[n - 1].state == 1 &&
			    a->requests == n && a->receipts == n && a->released == n &&
			    a->last_attr == TX2_GET_STATE && a->last_tag == tx2_ports_hypothesis[n - 1])
				return (0);
			return (error);
		}
		before = h->copies + c->posts;
		for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
			const struct tx2_recycle_oq *o = &h->ring.oq[q];

			if (o->completed == o->clean)
				continue;
			if ((error = tx2_lan_input(sc, r, q)))
				return (error);
			if (o->clean - o->returned >= TX2_LAN_BATCH) {
				if (tx2_lan_end(s))
					break;
				s->submitting = true;
				error = tx2_refill_grant(sc, h, q);
				s->submitting = false;
				if (error)
					return (error);
				if (s->short_run)
					break;
			}
		}
		for (unsigned i = 0; i < 16 && !tx2_lan_end(s); i++) {
			struct tx2_native *b = &c->port;
			const struct tx2_frame_port *port = &h->port;
			const uint8_t *mac = r->target.proof->mac;
			const uint8_t *peer;

			if (s->multi) {
				unsigned jack = ffs(r->panel.up);

				if (!tx2_panel_fresh(sc, &r->panel, jack))
					break;
				b = r->panel.port[jack - 1];
				mac = r->fabric->lane.bank.ports[jack - 1].mac;
				port = NULL;
				for (size_t j = 0; j < h->sources.binding.count; j++)
					if (h->sources.binding.ports[j].jack == jack)
						port = &h->sources.binding.ports[j];
				if (!port)
					return (EPROTO);
			} else if (!tx2_running_fresh(sc, r))
				break;
			error = tx2_native_take(b, &c->frame);
			if (error == EAGAIN || error == ENETDOWN)
				break;
			if (error == EACCES)
				continue;
			if (error)
				return (error);
			if (s->multi ? !tx2_panel_fresh(sc, &r->panel, port->jack) :
			    !tx2_running_fresh(sc, r))
				break;
			peer = tx2_sources_peer(&h->sources, port);
			if (!peer || c->frame.port.jack != port->jack || c->frame.port.tag != port->tag ||
			    !tx2_frame_data(frame, c->frame.length) || memcmp(frame + 6, mac, 6))
				return (EPROTO);
			if (!tx2_sources_destination(peer, frame, c->frame.length)) {
				r->panel.rejected++;
				continue;
			}
			if (tx2_lan_end(s))
				break;
			s->submitting = true;
			error = tx2_refill_send(sc, h, port, mac);
			s->submitting = false;
			if (error)
				return (error);
			switch (be16dec(frame + 12 + tx2_frame_tag_bytes(frame))) {
			case 0x0800: c->out4++; break;
			case 0x0806: c->outarp++; break;
			case 0x86dd: c->out6++; break;
			default: return (EPROTO);
			}
		}
		if (s->short_run && (h->grants || c->posts >= TX2_CYCLE_TX_LIMIT - 16))
			break;
		if (before == h->copies + c->posts && (s->multi ?
		    r->panel.links.phase != TX2_LINKS_SCAN : r->monitor.phase != TX2_CARRIER_SCAN))
			pause_sbt("tx2lan", 250 * SBT_1US, 0, 0);
	}
	return (0);
}

static int
tx2_lan_stop_ports(struct tx2_lan *s)
{
	struct tx2_cycle *c = &s->run.hw.c;
	struct tx2_panel *p = &s->run.panel;
	unsigned anchor = s->run.target.jack - 1;
	int error = 0;

	/* Native counters span the attachment. Report only this session. */
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		const struct tx2_native_status *base = &p->baseline[j];
		struct tx2_native_status *st = &p->stopped[j];
		struct tx2_native *b = j == anchor ? &c->port : &s->other[j];

		if (j == anchor ? !c->attached : !(s->mask & (1U << j)))
			continue;
		tx2_native_status(b, st);
		if (s->keep) {
			/* A failed resume can leave a subset still suspended. */
			if (!st->suspended && tx2_native_suspend(b))
				error = EIO;
		} else if (!st->stopped && tx2_native_stop(b))
			error = EIO;
		tx2_native_status(b, st);
		if (!st->attached || st->stopped == s->keep || st->suspended != s->keep ||
		    st->admin || st->enabled || st->link || st->queued ||
		    (!s->multi && j != anchor && (st->rx || st->tx)) ||
		    st->rx < base->rx || st->tx < base->tx || st->dropped < base->dropped) {
			error = EIO;
			continue;
		}
		st->rx -= base->rx;
		st->tx -= base->tx;
		st->dropped -= base->dropped;
		p->dropped += st->dropped;
	}
	return (error);
}

static struct tx2_keep_view
tx2_lan_view(struct tx2_softc *sc, struct tx2_fabric *f, unsigned session)
{
	return ((struct tx2_keep_view){
		.measured = &f->measured, .bank = &f->lane.bank,
		.list = sc->lab.ports, .inventory = sc->lab.attrs,
		.peer = f->trial->duplex.evidence.peer_mac,
		.epoch = sc->lab.link ? sc->lab.link->target_epoch : 0,
		.packet = f->old.packet, .jack = f->cable, .pending = f->pending,
		.windows = f->windows, .session = session
	});
}

/* Preserve only suspended handles. The anchor must leave the resettable
 * cycle before a new check can clear it. No ifnet points at the handle.
 */
static int
tx2_lan_suspend_panel(struct tx2_lan *s)
{
	struct tx2_cycle *c = &s->run.hw.c;
	unsigned j = s->run.target.jack - 1;

	if (!s->multi || j >= TX2_FRAME_PORTS || !c->attached || !c->port.state ||
	    s->other[j].state || (s->mask & (1U << j)) ||
	    (s->mask | (1U << j)) != s->run.fabric->lane.bank.acked)
		return (EIO);
	s->other[j] = c->port;
	c->port.state = NULL;
	c->attached = false;
	s->mask |= 1U << j;
	return (0);
}

static int
tx2_lan_resume_panel(struct tx2_lan *s)
{
	struct tx2_cycle *c = &s->run.hw.c;
	unsigned anchor = s->run.target.jack - 1;

	if (anchor >= TX2_FRAME_PORTS || c->port.state || !(s->mask & (1U << anchor)))
		return (EIO);
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		struct tx2_native_status *st = &s->run.panel.baseline[j];

		if (!!s->other[j].state != !!(s->mask & (1U << j)))
			return (EIO);
		if (!s->other[j].state)
			continue;
		tx2_native_status(&s->other[j], st);
		if (!st->attached || !st->suspended || st->stopped || st->enabled ||
		    st->admin || st->link || st->queued)
			return (EBUSY);
	}
	c->port = s->other[anchor];
	s->other[anchor].state = NULL;
	s->mask &= ~(1U << anchor);
	c->attached = true;
	s->reserved = NULL;
	s->saved = (struct tx2_keep){ 0 };
	return (0);
}

/* Cleanup is a separate operator action after the second global NCB
 * observation. Complete each detach once. No rollback of an MMIO error.
 */
static int
tx2_lan_park(struct tx2_softc *sc, struct tx2_lan *s)
{
	struct tx2_running *r = &s->run;
	struct tx2_cycle *c = &r->hw.c;
	struct tx2_fabric *f = r->fabric;
	int error;

	if (!f || !s->held || s->active || c->active || c->fault || c->stop || c->backend ||
	    f->fault || sc->lab.dp != &c->dp || !c->dp.rx.master_off || c->dp.tx_handed ||
	    c->dp.rx_handed || !tx2_lab_pci(sc) || tx2_engine_guard(sc, false) ||
	    (c->changed && (!c->dp.rx.complete || c->error || tx2_refill_audit(sc, &r->hw))))
		return (EBUSY);
	if (s->keep) {
		if ((error = tx2_lan_suspend_panel(s)))
			return (error);
	} else {
		for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
			if (!(s->mask & (1U << j)))
				continue;
			if ((error = tx2_native_detach(&s->other[j])))
				return (error);
			s->mask &= ~(1U << j);
		}
		if (c->attached) {
			if ((error = tx2_native_detach(&c->port)))
				return (error);
			c->attached = false;
		}
	}
	if (c->changed) {
		error = tx2_refill_park(sc, &r->hw, f, &s->reset);
		if (error) {
			if (s->keep)
				f->fault = true;
			return (error);
		}
		s->windows++;
		if (s->short_run && r->hw.grants == 1 && r->hw.credited >= TX2_LAN_BATCH &&
		    c->rx && c->posts && r->monitor.scans)
			s->proven = true;
	} else {
		sc->lab.dp = &f->parked;
		if (tx2_fabric_quiet(sc, f)) {
			f->fault = true;
			sc->lab.dp = &c->dp;
			return (EIO);
		}
	}
	if (s->keep) {
		struct tx2_keep_view view = tx2_lan_view(sc, f, s->attempts);

		if (tx2_keep_save(&s->saved, &view, s->mask)) {
			f->fault = true;
			sc->lab.dp = &c->dp;
			return (EIO);
		}
		s->reserved = f;
	}
	s->held = false;
	tx2_lan_progress(s, 6);
	return (0);
}

static int
tx2_lan_run(struct tx2_softc *sc, struct tx2_lan *s, struct tx2_fabric *f,
    unsigned jack, bool short_run, bool multi, bool keep)
{
	struct tx2_running *r = &s->run;
	struct tx2_cycle *c = &r->hw.c;
	struct tx2_frame_port port;
	struct tx2_native_status st;
	bool resume = s->reserved != NULL;
	int error;

	if (!c->ready || c->attached || c->active || c->fault || s->active || s->held ||
	    (resume ? !keep || f != s->reserved : s->mask != 0) || (keep && !multi) ||
	    (multi && (short_run || f->pending || f->measured.count < 2)) ||
	    (!short_run && !s->proven) || sbinuptime() >= c->expires || f != r->fabric ||
	    jack != r->target.jack || r->target.session != s->attempts + 1 ||
	    !tx2_rest_same(&f->old, &c->old) || tx2_fabric_quiet(sc, f) ||
	    !tx2_lan_valid(sc, f, jack, &port) || port.tag != r->hw.port.tag ||
	    port.jack != r->hw.port.jack)
		return (EPERM);
	c->ready = false;
	/* Reject an inventory or peer conflict before attaching or starting
	 * a session that could not be preserved at the following park.
	 */
	if (keep) {
		struct tx2_keep_view v = tx2_lan_view(sc, f, s->attempts + 1);

		if (!tx2_keep_valid(&v))
			return (EPERM);
	}
	if (resume && (error = tx2_lan_resume_panel(s)))
		return (error);
	s->short_run = short_run;
	s->multi = multi;
	s->keep = keep;
	s->held = true;
	c->active = 1;
	c->until = sbinuptime() + TX2_LAN_SECONDS * SBT_1S;
	s->attempts++;
	atomic_store_rel_int(&s->active, s->attempts);
	if ((error = tx2_lan_attach(s, resume)))
		goto finish;
	tx2_lan_progress(s, 2);
	error = tx2_fabric_links(sc, f, jack);
	if (error || r->target.speed != f->speed) {
		if (error && error != ENOLINK)
			f->fault = true;
		if (!error)
			error = ENOLINK;
		goto finish;
	}
	if (!tx2_lan_valid(sc, f, jack, &port) || port.tag != r->hw.port.tag ||
	    tx2_native_epoch(&c->port, &st) != r->generation || !st.admin || !st.enabled ||
	    tx2_lan_end(s)) {
		error = ECANCELED;
		goto finish;
	}
	/* Keep the first scan independent of the dormant memory audit. */
	error = multi ? tx2_panel_begin(sc, r) :
	    tx2_carrier_begin(&r->monitor, &r->target, &f->sample, tx2_engine_time(sc), sbttous(c->until));
	if (error)
		goto finish;
	sc->lab.dp = &c->dp;
	error = tx2_cycle_prepare(sc, c, &f->last, false);
	tx2_lan_progress(s, 3);
	if (!error && (tx2_lan_end(s) || tx2_native_epoch(&c->port, &st) != r->generation ||
	    !st.admin || !st.enabled))
		error = ECANCELED;
	if (!error && !(error = tx2_cycle_arm(sc, c)) &&
	    !(error = tx2_refill_begin(sc, &r->hw, r->target.session)))
		error = tx2_lan_poll(sc, s);
finish:
	if (multi)
		tx2_links_stop(&r->panel.links);
	else
		tx2_carrier_stop(&r->monitor);
	atomic_store_rel_int(&r->link, 0);
	tx2_lan_progress(s, 5);
	sc->lab.dp = &c->dp;
	c->stop = tx2_refill_stop(sc, &r->hw);
	if (!error && (!c->dp.rx.complete || c->dp.rx_handed || c->dp.tx_handed ||
	    !c->dp.rx.master_off || !c->dp.rx.drained || !c->dp.rx.synced))
		error = EIO;
	/* Resume failures before any store leave the original panel parked
	 * after an explicit audit. A partial first attachment is terminal.
	 */
	if (c->stop || f->fault || (error && (!resume || c->changed)))
		s->keep = false;
	c->backend = tx2_lan_stop_ports(s);
	if (c->stop || c->backend)
		error = EIO;
	if (error && (c->changed || c->stop || c->backend || f->fault))
		c->fault = f->fault = true;
	c->error = error;
	c->active = 0;
	atomic_store_rel_int(&s->active, 0);
	return (error);
}

#endif
