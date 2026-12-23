/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Per-interface link publication on the measured TX2 PF. Use one
 * physical peer in this lab step. Never forward a frame between jacks.
 */
#ifndef XGS_TX2_PANEL_H
#define XGS_TX2_PANEL_H

#include "tx2_running.h"

/* Bind the sources and current epoch once. The initial port anchors
 * the stopped audit but grants no link to itself or any other port.
 */
static int
tx2_panel_begin(struct tx2_softc *sc, struct tx2_running *r)
{
	struct tx2_panel *p = &r->panel;
	struct tx2_fabric *f = r->fabric;
	struct tx2_sources *src = &r->hw.sources;
	struct tx2_cycle *c = &r->hw.c;
	const uint8_t *peer;
	unsigned mask = 0;

	if (!f || f->fault || f->pending || f->measured.count < 2 ||
	    !c->trial || c->trial != f->trial || !r->target.jack ||
	    r->target.jack > TX2_FRAME_PORTS || r->target.jack != f->cable ||
	    !tx2_frame_ports_valid(f->measured.ports, f->measured.count) ||
	    !sc->lab.link || !c->attached || !c->active)
		return (EPERM);
	peer = c->trial->duplex.evidence.peer_mac;
	for (unsigned i = 0; i < f->measured.count; i++) {
		unsigned j = f->measured.ports[i].jack - 1;

		if (!p->port[j] || !p->port[j]->state ||
		    tx2_lif_bank_same_mac(f->lane.bank.ports[j].mac, peer))
			return (EPERM);
		memcpy(src->peer[j], peer, 6);
		mask |= 1U << j;
	}
	src->binding = f->measured;
	if (!tx2_sources_valid(src) || mask != f->lane.bank.acked ||
	    !(mask & (1U << (r->target.jack - 1))))
		return (EPERM);
	p->target = (struct tx2_links_target){
		.measured = &f->measured, .bank = &f->lane.bank,
		.list = sc->lab.ports, .inventory = sc->lab.attrs,
		.epoch = sc->lab.link->target_epoch, .session = r->target.session,
		.selected = mask, .exclusive = true
	};
	return (tx2_links_begin(&p->links, &p->target, tx2_engine_time(sc), sbttous(c->until)));
}

static int
tx2_panel_admin(struct tx2_panel *p)
{
	struct tx2_native_status st;

	p->admin.up = 0;
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		if (!(p->target.selected & (1U << j)))
			continue;
		if (!p->port[j] || !p->port[j]->state)
			return (ENXIO);
		p->admin.generation[j] = tx2_native_epoch(p->port[j], &st);
		if (!st.attached || st.stopped || !st.enabled)
			return (ENXIO);
		if (st.admin)
			p->admin.up |= 1U << j;
	}
	return (0);
}

/* Recheck the selected port and current generation before each handoff.
 * A frame already copied from one FIFO cannot follow a cable move.
 */
static bool
tx2_panel_fresh(struct tx2_softc *sc, struct tx2_panel *p, unsigned jack)
{
	struct tx2_native_status st;
	unsigned j = jack - 1;

	return (j < TX2_FRAME_PORTS && p->up == (1U << j) && p->speed[j] &&
	    p->port[j] && p->port[j]->state &&
	    tx2_native_epoch(p->port[j], &st) == p->admin.generation[j] &&
	    st.attached && st.admin && st.enabled && st.link && !st.stopped &&
	    tx2_links_speed(&p->links, jack, &p->admin, tx2_engine_time(sc)) == p->speed[j]);
}

static int
tx2_panel_publish(struct tx2_softc *sc, struct tx2_running *r)
{
	struct tx2_panel *p = &r->panel;
	struct tx2_native_status st;
	unsigned speed, generation;
	int error;

	if (!p->target.exclusive || (p->links.up & (p->links.up - 1)))
		return (EPERM);
	/* Withdraw stale reports on every port before granting a new one. */
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		if (!(p->up & (1U << j)))
			continue;
		generation = tx2_native_epoch(p->port[j], &st);
		speed = tx2_links_speed(&p->links, j + 1, &p->admin, tx2_engine_time(sc));
		if (generation == p->admin.generation[j] && st.admin && st.link &&
		    speed && speed == p->speed[j])
			continue;
		error = tx2_native_publish(p->port[j], 0, generation);
		if (error && error != EINPROGRESS)
			return (error);
		p->up &= ~(1U << j);
		p->speed[j] = 0;
		r->changes++;
		r->revoked++;
		atomic_store_rel_int(&r->link, 0);
	}
	for (unsigned j = 0; !p->up && j < TX2_FRAME_PORTS; j++) {
		if (!(p->links.up & (1U << j)))
			continue;
		speed = tx2_links_speed(&p->links, j + 1, &p->admin, tx2_engine_time(sc));
		if (!speed)
			continue;
		error = tx2_native_publish(p->port[j], speed, p->admin.generation[j]);
		if (error == EINPROGRESS) {
			/* Admin state changed during publication. Demand a new scan. */
			p->links.stable.up &= ~(1U << j);
			tx2_links_revoke(&p->links, 1U << j);
			continue;
		}
		if (error)
			return (error);
		p->up = 1U << j;
		p->speed[j] = speed;
		r->changes++;
		atomic_store_rel_int(&r->link, speed);
	}
	return (0);
}

static int
tx2_panel_tick(struct tx2_softc *sc, struct tx2_running *r)
{
	struct tx2_panel *p = &r->panel;
	uint64_t start, elapsed;
	int error;

	if (tx2_current || tx2_polling || tx2_panel_admin(p))
		return (EBUSY);
	start = tx2_engine_time(sc);
	r->deadline = start + TX2_CARRIER_GET_US;
	tx2_current = r;
	tx2_polling = true;
	error = tx2_links_step(&p->links, &p->target, p->links.token, &p->admin,
	    &tx2_running_ops, tx2_engine_time, sc);
	tx2_polling = false;
	tx2_current = NULL;
	elapsed = tx2_engine_time(sc) - start;
	if (elapsed > r->max_us)
		r->max_us = elapsed;
	if (error && error != EAGAIN && error != EINPROGRESS)
		return (error);
	if ((error = tx2_panel_admin(p)))
		return (error);
	tx2_links_prune(&p->links, &p->admin);
	atomic_store_rel_int(&r->scans, p->links.scans);
	return (tx2_panel_publish(sc, r));
}

#endif
