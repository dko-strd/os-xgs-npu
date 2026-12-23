/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Serialize active NetAgent GETs with IQ0 and all sixteen OQs.
 * One GET per polling step, no interrupt, callout or second writer.
 */
#ifndef XGS_TX2_RUNNING_H
#define XGS_TX2_RUNNING_H

#include "tx2_refill_stop.h"
#include "tx2_carrier.h"
#include "tx2_links.h"

/* Multi-interface sessions share the original queue and polling owner.
 * The isolated cable can move only among previously measured ports.
 */
struct tx2_panel {
	struct tx2_links links;
	struct tx2_links_target target;
	struct tx2_native *port[TX2_FRAME_PORTS];
	struct tx2_native_status baseline[TX2_FRAME_PORTS];
	struct tx2_native_status stopped[TX2_FRAME_PORTS];
	struct tx2_links_admin admin;
	uint64_t dropped, rejected;
	unsigned speed[TX2_FRAME_PORTS], up;
};

struct tx2_running {
	struct tx2_refill hw;
	struct tx2_carrier monitor;
	struct tx2_carrier_target target;
	struct tx2_panel panel;
	struct tx2_fabric *fabric;
	uint64_t deadline;
	unsigned generation, changes, revoked, max_us;
	volatile unsigned link, scans;
};

/* The PF sx is held until the queues have been disabled and drained.
 * Only the running companion can select this guard, and only for the
 * duration of one GET. The quiescent path still requires BME off.
 */
static struct tx2_running *tx2_current;

static inline bool
tx2_running_expired(void)
{
	return (!tx2_current || (uint64_t)sbttous(sbinuptime()) >= tx2_current->deadline);
}

static int
tx2_running_guard(struct tx2_softc *sc)
{
	struct tx2_running *s = tx2_current;
	struct tx2_cycle *c;
	uint64_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (!s || !tx2_polling || tx2_engine_time(sc) >= s->deadline ||
	    !s->fabric || tx2_active_lane != &s->fabric->lane || s->fabric->fault)
		return (ETIMEDOUT);
	c = &s->hw.c;
	if (sc->lab.dp != &c->dp || !c->active || !c->attached || !c->dp.rx_handed ||
	    c->dp.tx_handed || !c->iq_enabled || c->posts != c->completions ||
	    c->posts != s->hw.ring.retired || s->hw.ring.phase != TX2_RECYCLE_READY ||
	    s->hw.ring.epoch != s->target.session || tx2_engine_guard(sc, true) ||
	    !tx2_engine_pair(sc, 0, true, true) || tx2_data_read(sc, TX2_IN_PKT_CNT0, &word) ||
	    !tx2_cursor_pkt(word, c->old.packet, c->posts))
		return (EIO);
	return (tx2_engine_time(sc) < s->deadline ? 0 : ETIMEDOUT);
}

static int
tx2_running_send(void *arg, uint16_t tag, unsigned attr)
{
	struct tx2_running *s = tx2_current;
	unsigned i;

	if (tx2_running_guard(arg))
		return (EIO);
	if (s->panel.target.selected) {
		if (!s->panel.target.exclusive ||
		    !tx2_links_request(&s->panel.links, tag, attr))
			return (EPERM);
		return (tx2_get_send(arg, tag, attr));
	}
	i = s->monitor.sample.completed;
	if (s->monitor.phase != TX2_CARRIER_BUSY || i >= TX2_CARRIER_GETS ||
	    attr != (i < TX2_FRAME_PORTS ? TX2_GET_STATE : TX2_GET_KSETTINGS) ||
	    tag != tx2_ports_hypothesis[i < TX2_FRAME_PORTS ? i : s->target.jack - 1])
		return (EPERM);
	return (tx2_get_send(arg, tag, attr));
}

static int
tx2_running_wait(void *arg, uint32_t expected)
{
	struct tx2_softc *sc = arg;
	uint32_t value;

	if (expected > 1 || !tx2_current)
		return (EINVAL);
	while (tx2_engine_time(sc) < tx2_current->deadline) {
		if (tx2_running_guard(sc) || tx2_mb_read(sc, TX2_MB_STATUS, &value) || value > 1)
			return (EIO);
		if (value == expected) {
			bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
			    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
			return (0);
		}
		DELAY(20);
	}
	return (ETIMEDOUT);
}

static const struct tx2_attr_ops tx2_running_ops = {
	.check = tx2_mb_check, .read = tx2_get_read, .send = tx2_running_send,
	.wait = tx2_running_wait, .receipt = tx2_get_receipt
};

static bool
tx2_running_fresh(struct tx2_softc *sc, struct tx2_running *s)
{
	struct tx2_native_status st;

	return (tx2_carrier_fresh(&s->monitor, tx2_engine_time(sc)) &&
	    tx2_native_epoch(&s->hw.c.port, &st) == s->generation &&
	    st.enabled && st.admin && st.link);
}

/* Never carry a response across an ifconfig down/up pair. A down edge
 * invalidates a partly collected scan and flushes queued output too.
 */
static int
tx2_running_tick(struct tx2_softc *sc, struct tx2_running *s)
{
	struct tx2_carrier *m = &s->monitor;
	struct tx2_native *b = &s->hw.c.port;
	struct tx2_native_status st;
	uint64_t start, elapsed;
	unsigned prev, current;
	bool admin, fresh;
	int error;

	if (tx2_current || tx2_polling || !b->state)
		return (EBUSY);
	prev = tx2_native_epoch(b, &st);
	if (!st.enabled || !st.attached || st.stopped)
		return (ENXIO);
	admin = st.admin && prev == s->generation;
	s->generation = prev;
	start = tx2_engine_time(sc);
	s->deadline = start + TX2_CARRIER_GET_US;
	tx2_current = s;
	tx2_polling = true;
	error = tx2_carrier_step(m, &s->target, m->token, admin, &tx2_running_ops, tx2_engine_time, sc);
	tx2_polling = false;
	tx2_current = NULL;
	elapsed = tx2_engine_time(sc) - start;
	if (elapsed > s->max_us)
		s->max_us = elapsed;
	if (error && error != EAGAIN && error != EINPROGRESS && error != ENETDOWN && error != ENOLINK)
		return (error);
	current = tx2_native_epoch(b, &st);
	if (prev != current || (!st.admin && m->admin)) {
		error = tx2_carrier_step(m, &s->target, m->token, false,
		    &tx2_running_ops, tx2_engine_time, sc);
		if (error != ENETDOWN)
			return (error ? error : EPROTO);
		s->generation = current;
	}
	fresh = st.enabled && st.admin && tx2_carrier_fresh(m, tx2_engine_time(sc));
	if (fresh != st.link) {
		error = tx2_native_publish(b, fresh ? m->speed : 0, current);
		if (error && error != EINPROGRESS)
			return (error);
		if (error)
			fresh = false;
	}
	if (fresh != !!s->link) {
		s->changes++;
		if (!fresh)
			s->revoked++;
		atomic_store_rel_int(&s->link, fresh ? m->speed : 0);
	}
	atomic_store_rel_int(&s->scans, m->scans);
	return (0);
}

#endif
