/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * A single isolated, measured jack. Retire and recycle complete slots
 * on the existing coherent amd64 arena. The older session still uses
 * one grant only. Never infer completion from an OQ doorbell.
 */
#ifndef XGS_TX2_REFILL_H
#define XGS_TX2_REFILL_H

#include "tx2_fabric.h"
#include "tx2_service_loop.h"
#include "tx2_park.h"

#ifndef __amd64__
#error The recycling path requires the audited amd64 DMA implementation
#endif

_Static_assert(TX2_OQ_STRIDE_MIN == 2048 && TX2_OQ_BUFSIZE == 1602 &&
    TX2_OQ_STRIDE_MIN % CACHE_LINE_SIZE == 0, "One buffer in disjoint cache lines");
_Static_assert(TX2_RINGS_OUT_CONFIG == (0x04000000UL | TX2_OQ_BUFSIZE) &&
    TX2_RINGS_IN_CONFIG == 0x07000002, "No relaxed ordering or no-snoop");

struct tx2_refill {
	struct tx2_cycle c;
	struct tx2_recycle ring;
	struct tx2_park_report report[TX2_RINGS_COUNT];
	struct tx2_frame_port port;
	struct tx2_sources sources;
	struct tx2_recycle_tx_sample last_tx;
	struct tx2_recycle_rx_sample last_rx;
	uint32_t floor[TX2_RINGS_COUNT];
	unsigned copies, grants, high, wraps, late, last_q, last_slot, last_jack, step;
	volatile unsigned credited;
};

/* Preserve the fetch offsets already seen during the first credit
 * grant. An engine cannot rewind between enable and the first poll.
 */
static int
tx2_refill_begin(struct tx2_softc *sc, struct tx2_refill *h, uint64_t epoch)
{
	struct tx2_cycle *c = &h->c;
	struct tx2_run *r = &c->dp.rx;
	int error;

	if (sc->lab.dp != &c->dp || !c->dp.rx_handed || c->dp.tx_handed ||
	    !c->iq_enabled || r->credited != TX2_RINGS_COUNT || c->posts ||
	    c->completions || tx2_engine_guard(sc, true))
		return (EIO);
	error = tx2_recycle_begin(&h->ring, epoch, c->old.packet);
	for (unsigned q = 0; !error && q < TX2_RINGS_COUNT; q++) {
		struct tx2_recycle_rx_sample rx = { .bell = r->dbell[q] };

		error = tx2_recycle_observe(&h->ring, q, rx);
	}
	return (error);
}

static inline int
tx2_refill_out(struct tx2_softc *sc, unsigned q, struct tx2_recycle_rx_sample *r)
{
	uint64_t word;

	if (q >= TX2_RINGS_COUNT || !tx2_engine_pair(sc, q, false, true) ||
	    (q && (tx2_engine_read(sc, tx2_rings_offset(q, TX2_IN_ENABLE0), &word) || word)) ||
	    tx2_rest_errors(sc, q, &word) ||
	    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CNTS0), &r->counts) ||
	    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_SLIST_DBELL0), &r->bell))
		return (EIO);
	return (0);
}

static inline int
tx2_refill_in(struct tx2_softc *sc, struct tx2_recycle_tx_sample *r, bool enabled)
{
	uint64_t word;

	if (!tx2_engine_pair(sc, 0, true, enabled) || tx2_rest_errors(sc, 0, &word) ||
	    tx2_engine_read(sc, TX2_IN_CNTS0, &r->counts) ||
	    tx2_engine_read(sc, TX2_IN_PKT_CNT0, &r->packet) ||
	    tx2_engine_read(sc, TX2_IN_INSTR_DBELL0, &r->bell) ||
	    tx2_engine_read(sc, TX2_IN_CONTROL0, &r->control))
		return (EIO);
	return (0);
}

static int
tx2_refill_sample(struct tx2_softc *sc, struct tx2_refill *h)
{
	struct tx2_cycle *c = &h->c;
	struct tx2_datapath *dp = &c->dp;
	int error;

	h->step = 1;
	if (sc->lab.dp != dp || !dp->rx_handed || dp->tx_handed || !c->iq_enabled ||
	    dp->rx.credited != TX2_RINGS_COUNT || c->posts != c->completions ||
	    c->posts != h->ring.retired || tx2_engine_guard(sc, true) ||
	    tx2_refill_in(sc, &h->last_tx, true) || !tx2_recycle_idle(&h->ring, h->last_tx))
		return (EIO);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		h->last_q = q;
		if (tx2_refill_out(sc, q, &h->last_rx) ||
		    !tx2_recycle_floor(&h->ring.oq[q], &h->floor[q], h->last_rx.counts))
			return (EIO);
		error = tx2_recycle_observe(&h->ring, q, h->last_rx);
		if (error)
			return (error);
		if (h->ring.oq[q].completed > h->high)
			h->high = h->ring.oq[q].completed;
	}
	dp->duplex.polls++;
	return (0);
}

/* In this kernel dev/iommu/busdma_iommu.c supplies direct memory, no
 * bounce copies and no cache maintenance. tx2_arena_check verifies the
 * backend and every mapping before activation. PRE/POST alone do not
 * order PCI reads and memory. Require a second ordered counter read,
 * local idle, stable private copies, a single complete packet, the
 * expected source and an intact guard area before clearing any bytes.
 * Never touch the next slot even when it shares the same CPU page.
 */
static int
tx2_refill_copy(struct tx2_softc *sc, struct tx2_refill *h, const struct tx2_recycle_ticket *t)
{
	struct tx2_datapath *dp = &h->c.dp;
	struct tx2_recycle *r = &h->ring;
	const struct tx2_buffer *b;
	struct tx2_frame_rx frame;
	uint64_t cn, ctl;
	uint8_t *buf;
	unsigned q = t->queue;
	int error;

	h->step = 2;
	h->last_jack = 0;
	if (!tx2_recycle_match(r, t, TX2_RECYCLE_RX) || !dp->rx_handed ||
	    q >= TX2_RINGS_COUNT || t->sequence != r->oq[q].clean ||
	    t->slot != t->sequence % TX2_OQ_DESCS || t->sequence >= r->oq[q].completed ||
	    tx2_engine_guard(sc, true))
		return (EPERM);
	h->last_q = q;
	h->last_slot = t->slot;
	b = &sc->lab.arena->region[TX2_BUF_RX(q)];
	if (!b->writable || b->size != TX2_OQ_DESCS * TX2_OQ_STRIDE_MIN)
		return (EIO);
	buf = (uint8_t *)b->memory + t->slot * TX2_OQ_STRIDE_MIN;
	for (unsigned retry = 0; retry < 128; retry++) {
		if (!tx2_engine_pair(sc, q, false, true) ||
		    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CNTS0), &cn) ||
		    !tx2_recycle_floor(&r->oq[q], &h->floor[q], cn) ||
		    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CONTROL0), &ctl))
			return (EIO);
		if (ctl != (TX2_RINGS_OUT_CONFIG | TX2_OUT_IDLE)) {
			dp->retries++;
			DELAY(5);
			continue;
		}
		bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTREAD);
		mb();
		memcpy(dp->slot, buf, sizeof(dp->slot));
		mb();
		memcpy(dp->other, buf, sizeof(dp->other));
		mb();
		if (!be64dec(dp->slot) || memcmp(dp->slot, dp->other, sizeof(dp->slot))) {
			bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD);
			dp->retries++;
			DELAY(5);
			continue;
		}
		h->step = 3;
		if (!tx2_sources_rx(&h->sources, dp->slot, sizeof(dp->slot), &frame) ||
		    !tx2_park_empty(buf + TX2_OQ_BUFSIZE, TX2_OQ_STRIDE_MIN - TX2_OQ_BUFSIZE) ||
		    !tx2_engine_pair(sc, q, false, true) ||
		    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CNTS0), &ctl) ||
		    !tx2_recycle_floor(&r->oq[q], &h->floor[q], ctl) ||
		    memcmp(dp->slot, buf, sizeof(dp->slot))) {
			bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD);
			return (EPROTO);
		}
		memset(buf, 0, TX2_OQ_STRIDE_MIN);
		mb();
		error = tx2_storage_empty(buf, TX2_OQ_STRIDE_MIN) ? 0 : EIO;
		bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD);
		mb();
		if (error)
			return (error);
		error = tx2_recycle_rx_done(r, t, dp->slot, sizeof(dp->slot),
		    h->sources.binding.ports, h->sources.binding.count,
		    TX2_RECYCLE_POSTREAD | TX2_RECYCLE_COPIED | TX2_RECYCLE_CLEARED |
		    TX2_RECYCLE_PREREAD | TX2_RECYCLE_FENCED);
		if (!error) {
			h->last_jack = frame.jack;
			h->copies++;
			if (t->slot == TX2_OQ_DESCS - 1)
				h->wraps++;
			dp->observed++;
		}
		return (error);
	}
	return (ETIMEDOUT);
}

/* Return only consecutive spent, zeroed and resynchronized buffers.
 * The owner never writes a fresh full-ring grant over a live count.
 */
static int
tx2_refill_grant(struct tx2_softc *sc, struct tx2_refill *h, unsigned q)
{
	struct tx2_recycle_ticket t;
	struct tx2_recycle *r = &h->ring;
	struct tx2_recycle_rx_sample after = { 0 };
	const struct tx2_recycle_oq *o;
	unsigned reg;
	register_t flags;
	bool valid;
	int error;

	h->step = 4;
	if (q >= TX2_RINGS_COUNT || !h->c.dp.rx_handed || !h->c.iq_enabled ||
	    sc->lab.dp != &h->c.dp || h->c.dp.tx_handed || tx2_engine_guard(sc, true) ||
	    tx2_refill_out(sc, q, &h->last_rx) ||
	    !tx2_recycle_floor(&r->oq[q], &h->floor[q], h->last_rx.counts))
		return (EIO);
	if (tx2_cycle_halted(&h->c) || sbinuptime() >= h->c.until)
		return (ECANCELED);
	error = tx2_recycle_credit(r, q, h->last_rx, &t);
	if (error)
		return (error);
	o = &r->oq[q];
	if (t.queue != q || !t.amount || t.amount > TX2_RECYCLE_BATCH ||
	    t.sequence != o->returned || t.slot != o->returned % TX2_OQ_DESCS ||
	    t.slot + t.amount > TX2_OQ_DESCS || t.sequence + t.amount > o->clean ||
	    !tx2_recycle_match(r, &t, TX2_RECYCLE_CREDIT))
		return (EPROTO);
	reg = tx2_rings_offset(q, TX2_OUT_SLIST_DBELL0);
	mb();
	flags = intr_disable();
	valid = !tx2_cycle_halted(&h->c) && sbinuptime() < h->c.until &&
	    tx2_engine_pair(sc, q, false, true) &&
	    tx2_cursor_pkt(bus_read_8(sc->bar0, TX2_IN_PKT_CNT0), h->c.old.packet, h->c.posts);
	if (valid) {
		h->c.dp.oq_stores++;
		tx2_engine_store(sc, reg, t.amount, 4);
		mb();
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	h->step = 5;
	error = valid ? tx2_refill_out(sc, q, &after) : EIO;
	h->last_rx = after;
	error = tx2_recycle_credited(r, &t, error, after);
	if (!error) {
		h->grants++;
		atomic_add_int(&h->credited, t.amount);
	}
	return (error);
}

/* IQ0 uses exactly one device-read-only TX page. The old instruction
 * and the entire page must be CPU-owned and clear at each new stage.
 */
static int
tx2_refill_send(struct tx2_softc *sc, struct tx2_refill *h,
    const struct tx2_frame_port *port, const uint8_t mac[6])
{
	struct tx2_cycle *c = &h->c;
	const struct tx2_buffer *iq = &sc->lab.arena->region[TX2_BUF_IQ];
	const struct tx2_buffer *tx = &sc->lab.arena->region[TX2_BUF_TX];
	const uint8_t *peer = tx2_sources_peer(&h->sources, port);
	struct tx2_recycle_ticket t;
	uint8_t *entry;
	sbintime_t until;
	int error;

	h->step = 6;
	if (!peer || c->dp.tx_handed || c->posts != h->ring.retired || tx2_engine_guard(sc, true) ||
	    !tx2_storage_empty(tx->memory, tx->size) || tx2_refill_in(sc, &h->last_tx, true))
		return (EIO);
	error = tx2_recycle_stage(&h->ring, h->last_tx, &t);
	if (error)
		return (error);
	error = tx2_cycle_stage(sc, c, t.slot, port, mac, peer);
	if (error)
		return (error);
	mb();
	h->step = 7;
	if (tx2_refill_in(sc, &h->last_tx, true) ||
	    tx2_recycle_post(&h->ring, &t, h->last_tx, TX2_RECYCLE_VERIFIED |
	    TX2_RECYCLE_PREWRITE | TX2_RECYCLE_FENCED))
		return (EPROTO);
	error = tx2_cycle_kick(sc, c);
	if (tx2_recycle_posted(&h->ring, &t, error))
		return (EIO);
	h->step = 8;
	until = sbinuptime() + TX2_CYCLE_WAIT;
	for (;;) {
		if (tx2_engine_guard(sc, true) || tx2_refill_in(sc, &h->last_tx, true))
			return (EIO);
		error = tx2_recycle_poll(&h->ring, h->last_tx);
		if (!error)
			break;
		if (error != EAGAIN || sbinuptime() >= until)
			return (error == EAGAIN ? ETIMEDOUT : error);
		DELAY(10);
	}
	h->step = 9;
	bus_dmamap_sync(iq->tag, iq->map, BUS_DMASYNC_POSTWRITE);
	bus_dmamap_sync(tx->tag, tx->map, BUS_DMASYNC_POSTWRITE);
	c->dp.tx_handed = false;
	entry = (uint8_t *)iq->memory + t.slot * TX2_IQ_INSTR_BYTES;
	mb();
	if (memcmp(entry, c->image.instruction, sizeof(c->image.instruction)) ||
	    memcmp(tx->memory, c->image.payload, sizeof(c->image.payload)))
		return (EIO);
	memset(entry, 0, TX2_IQ_INSTR_BYTES);
	memset(tx->memory, 0, tx->size);
	mb();
	if (!tx2_storage_empty(entry, TX2_IQ_INSTR_BYTES) || !tx2_storage_empty(tx->memory, tx->size))
		return (EIO);
	error = tx2_recycle_retire(&h->ring, &t, TX2_RECYCLE_POSTWRITE | TX2_RECYCLE_CLEARED);
	if (!error) {
		c->completions++;
		atomic_add_int(&c->tx, 1);
	}
	return (error);
}
#endif
