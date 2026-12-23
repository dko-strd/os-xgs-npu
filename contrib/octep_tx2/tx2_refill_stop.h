/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Quiesce a recycling window. No interpretation of old slots as new
 * ingress, no automatic restart, and no teardown of the pinned arena.
 */
#ifndef XGS_TX2_REFILL_STOP_H
#define XGS_TX2_REFILL_STOP_H

#include "tx2_refill.h"

static int
tx2_refill_stable(struct tx2_softc *sc, const struct tx2_refill *h)
{
	const struct tx2_rest *r = &h->c.next;
	struct tx2_rest copy;

	if (r->sent != h->ring.retired || r->packet != h->ring.baseline + h->ring.retired ||
	    tx2_rest_counters(sc, &copy, r->packet, r->sent) || !tx2_rest_same(r, &copy))
		return (EIO);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++)
		if (!tx2_park_oq(&h->ring, q, copy.bell[q], copy.count[q]))
			return (EPROTO);
	return (0);
}

static int
tx2_refill_audit(struct tx2_softc *sc, struct tx2_refill *h)
{
	const struct tx2_buffer *b = sc->lab.arena->region;
	const struct tx2_datapath *dp = &h->c.dp;
	uint64_t copies = 0, credits = 0;
	unsigned late = 0;
	int error;

	if (sc->lab.dp != dp || dp->tx_handed || dp->rx_handed ||
	    !dp->rx.master_off || !dp->rx.drained || !dp->rx.synced ||
	    !dp->iq_idle || !dp->rx.idle || dp->rx.stopped != TX2_RINGS_COUNT ||
	    tx2_refill_stable(sc, h) || !tx2_storage_empty(b[TX2_BUF_IQ].memory, b[TX2_BUF_IQ].size) ||
	    !tx2_storage_empty(b[TX2_BUF_TX].memory, b[TX2_BUF_TX].size))
		return (EBUSY);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		const struct tx2_buffer *list = &b[TX2_BUF_LIST(q)], *data = &b[TX2_BUF_RX(q)];
		const struct tx2_recycle_oq *o = &h->ring.oq[q];

		if (list->iova != sc->lab.rings->iovas.oq[q] ||
		    !tx2_storage_list(list->memory, list->size / sizeof(struct tx2_oq_desc),
		    data->iova, data->size))
			return (EIO);
		error = tx2_park_sources(&h->ring, q, data->memory, data->size, &h->sources,
		    &h->report[q]);
		if (error || h->report[q].packets != o->completed - o->clean) {
			h->last_q = q;
			h->last_slot = h->report[q].last_slot;
			return (error ? error : EPROTO);
		}
		copies += o->clean;
		credits += o->returned;
		late += h->report[q].packets;
	}
	if (copies != h->copies || copies != h->c.skipped + (uint64_t)h->c.rx ||
	    credits != h->credited || dp->oq_stores != TX2_RINGS_COUNT * 4 + h->grants ||
	    dp->iq_stores != h->c.posts + 3 || h->c.posts != h->ring.retired ||
	    tx2_refill_stable(sc, h))
		return (EPROTO);
	h->late = late;
	return (0);
}

/* Always run the hardware stop, even if the credit model has failed. */
static int
tx2_refill_stop(struct tx2_softc *sc, struct tx2_refill *h)
{
	struct tx2_cycle *c = &h->c;
	struct tx2_datapath *dp = &c->dp;
	struct tx2_recycle_rx_sample rx[TX2_RINGS_COUNT];
	struct tx2_recycle_tx_sample tx;
	int error;

	error = tx2_cycle_quiesce(sc, c);
	if (error || !dp->rx.master_attempted)
		return (error);
	if (h->ring.phase != TX2_RECYCLE_READY || !dp->rx.idle || !dp->iq_idle ||
	    tx2_rest_counters(sc, &c->next, c->old.packet + c->posts, c->posts) ||
	    tx2_refill_in(sc, &tx, false))
		return (EIO);
	if (!dp->rx_handed || tx2_storage_sync(sc, false))
		return (EIO);
	dp->rx_handed = false;
	dp->rx.synced = true;
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		rx[q].counts = c->next.count[q];
		rx[q].bell = c->next.bell[q];
		if (!tx2_recycle_floor(&h->ring.oq[q], &h->floor[q], rx[q].counts))
			return (EPROTO);
	}
	error = tx2_recycle_finish(&h->ring, tx, rx, nitems(rx));
	if (!error)
		error = tx2_refill_audit(sc, h);
	if (!error)
		dp->rx.complete = true;
	return (error);
}

/* Only after a second, external global idle/drop observation. Use a
 * distinct, zeroed reset context with the verified absolute counters,
 * not a modulo index, to subtract CNTS exactly once. No new credit and
 * no bus mastering. The packet statistic retains its full history.
 */
static int
tx2_refill_park(struct tx2_softc *sc, struct tx2_refill *h, struct tx2_fabric *f,
    struct tx2_cycle *reset)
{
	struct tx2_rest empty;
	struct tx2_cycle *c = &h->c;
	const struct tx2_buffer *b;
	int error;

	if (sc->lab.dp != &c->dp || c->attached || c->active || c->fault || c->stop ||
	    c->error || c->backend || !c->dp.rx.complete || f->fault || tx2_active_lane != &f->lane ||
	    tx2_mb_packet != c->next.packet || !tx2_jacks_idle(&tx2_get_ops, sc) ||
	    tx2_refill_audit(sc, h))
		return (EBUSY);
	memset(reset, 0, sizeof(*reset));
	reset->old = c->next;
	reset->dp.rx.master_off = true;
	reset->dp.duplex.rx = &reset->dp.rx;
	sc->lab.dp = &reset->dp;
	error = tx2_cycle_reset(sc, reset, 0, true);
	for (unsigned q = 0; !error && q < TX2_RINGS_COUNT; q++)
		error = tx2_cycle_reset(sc, reset, q, false);
	if (error || tx2_rest_read_all(sc, &empty, c->next.packet, 0, false))
		goto fail;
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		const struct tx2_recycle_oq *o = &h->ring.oq[q];

		b = &sc->lab.arena->region[TX2_BUF_RX(q)];
		for (uint64_t i = o->clean; i < o->completed; i++) {
			size_t off = (i % TX2_OQ_DESCS) * TX2_OQ_STRIDE_MIN;

			memset((uint8_t *)b->memory + off, 0, TX2_OQ_STRIDE_MIN);
		}
		mb();
		if (!tx2_storage_empty(b->memory, b->size))
			goto fail;
	}
	f->old = empty;
	f->last = h->port;
	f->windows++;
	sc->lab.dp = &f->parked;
	if (!tx2_fabric_quiet(sc, f))
		return (0);
fail:
	f->fault = true;
	sc->lab.dp = &reset->dp;
	return (error ? error : EIO);
}
#endif
