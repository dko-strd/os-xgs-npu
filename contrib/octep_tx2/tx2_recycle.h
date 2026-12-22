/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Portable, serialized accounting for one TX2 polling window. No MMIO,
 * DMA, counter acknowledgement, initialization or memory release here.
 * Ring rollover is independent of hardware packet counter overflow.
 */
#ifndef XGS_TX2_RECYCLE_H
#define XGS_TX2_RECYCLE_H

#include "tx2_cursor.h"

/*
 * ATF cavm-csrs-dpi.h:15691-15701,16487-16494,17344-17355,18284-18292.
 * With BMODE clear, CNTS counts packets. DBELL falls on pointer fetch.
 * Require margin over the target's OUT_WMARK even with backpressure off.
 * 64 is a local batch ceiling. Never subtract CNTS here. End the window
 * before the SDK octeon_droq.c:46-53 high-count acknowledgement range.
 */
#define TX2_RECYCLE_WMARK       1024U
#define TX2_RECYCLE_BATCH       64U
#define TX2_RECYCLE_LIMIT       0xf0000000ULL

_Static_assert(TX2_RECYCLE_BATCH < TX2_OQ_DESCS - TX2_RECYCLE_WMARK &&
    TX2_FRAME_RX_PREFIX + TX2_FRAME_MAX <= TX2_OQ_BUFSIZE, "TX2 single-buffer window");

/* Assertions supplied by the busdma owner in the documented order. */
#define TX2_RECYCLE_POSTREAD    (1U << 0)
#define TX2_RECYCLE_COPIED      (1U << 1)
#define TX2_RECYCLE_CLEARED     (1U << 2)
#define TX2_RECYCLE_PREREAD     (1U << 3)
#define TX2_RECYCLE_VERIFIED    (1U << 4)
#define TX2_RECYCLE_PREWRITE    (1U << 5)
#define TX2_RECYCLE_FENCED      (1U << 6)
#define TX2_RECYCLE_POSTWRITE   (1U << 7)

enum tx2_recycle_phase {
	TX2_RECYCLE_NEW, TX2_RECYCLE_READY, TX2_RECYCLE_RX, TX2_RECYCLE_CREDIT,
	TX2_RECYCLE_STAGE, TX2_RECYCLE_POST, TX2_RECYCLE_WAIT, TX2_RECYCLE_SYNC,
	TX2_RECYCLE_STOPPED, TX2_RECYCLE_FAILED
};

struct tx2_recycle_oq {
	uint64_t fetched, completed, clean, returned;
};

struct tx2_recycle_rx_sample {
	uint64_t counts, bell;
};

struct tx2_recycle_tx_sample {
	uint64_t counts, packet, bell, control;
};

/* Sequence identifies a generation even after the slot index repeats. */
struct tx2_recycle_ticket {
	uint64_t epoch, sequence;
	unsigned queue, slot, amount;
	enum tx2_recycle_phase op;
};

struct tx2_recycle {
	struct tx2_recycle_oq oq[TX2_RINGS_COUNT];
	uint64_t epoch, baseline, retired;
	struct tx2_recycle_ticket pending;
	enum tx2_recycle_phase phase;
	unsigned seen;
};

/* Any ambiguity terminates this object. Retain the pending ticket for
 * diagnostics. The owner must independently stop and drain on all exits.
 */
static inline int
tx2_recycle_fail(struct tx2_recycle *s, int error)
{
	if (s != NULL && s->phase != TX2_RECYCLE_STOPPED)
		s->phase = TX2_RECYCLE_FAILED;
	/* EAGAIN is reserved for ordinary empty queues and bounded polls. */
	return (error && error != EAGAIN ? error : EIO);
}

/*
 * Once per zeroed object after independently verified fresh counters,
 * offsets, cleared buffers, IQ0-only enable and exactly one full grant
 * per OQ. The owner must guard identity, epoch, masks, exclusive maps,
 * ring configuration, errors and deadline across every operation.
 * Use a distinct nonzero epoch for every window. No concurrent calls.
 * Tickets use separate caller storage and are valid only on success.
 * Stop on any error except EAGAIN. Abort externally on loss of ownership.
 */
static inline int
tx2_recycle_begin(struct tx2_recycle *s, uint64_t epoch, uint64_t baseline)
{
	if (s == NULL || s->phase != TX2_RECYCLE_NEW || s->epoch || !epoch ||
	    !tx2_cursor_pkt(baseline, baseline, 0))
		return (tx2_recycle_fail(s, EINVAL));
	*s = (struct tx2_recycle){
		.epoch = epoch, .baseline = baseline, .phase = TX2_RECYCLE_READY
	};
	return (0);
}

static inline bool
tx2_recycle_match(const struct tx2_recycle *s, const struct tx2_recycle_ticket *t,
    enum tx2_recycle_phase phase)
{
	return (s != NULL && s->phase == phase && t != NULL && t != &s->pending &&
	    t->epoch == s->epoch && t->epoch == s->pending.epoch && t->op == s->pending.op &&
	    t->sequence == s->pending.sequence && t->queue == s->pending.queue &&
	    t->slot == s->pending.slot && t->amount == s->pending.amount);
}

#ifndef _KERNEL
/* Simulation only. The vendor drivers avoid high OQ counts. A bounded
 * unsigned delta alone cannot distinguish a wrap from a reset or ACK.
 */
static inline bool
tx2_recycle_simulate_wrap(uint64_t before, uint32_t low, unsigned budget, uint64_t *after)
{
	uint32_t n = low - (uint32_t)before;

	if (after == NULL || budget > TX2_OQ_DESCS || n > budget || before > UINT64_MAX - n)
		return (false);
	*after = before + n;
	return (true);
}
#endif

static inline bool
tx2_recycle_ordered(const struct tx2_recycle_oq *o)
{
	return (o->returned <= TX2_RECYCLE_LIMIT - TX2_OQ_DESCS &&
	    o->returned <= o->clean && o->clean <= o->completed &&
	    o->completed <= o->fetched && o->fetched <= o->returned + TX2_OQ_DESCS);
}

/* Extra OUT_CNTS reads around a DMA copy can lead the most recent
 * CNTS/DBELL pair. Preserve every observation without releasing another
 * slot. Only observe() can confirm completion against pointer fetches.
 */
static inline bool
tx2_recycle_floor(const struct tx2_recycle_oq *o, uint32_t *floor, uint64_t counts)
{
	uint32_t n = counts;

	if (!o || !floor || !tx2_recycle_ordered(o) || !tx2_cursor_count(counts, n) ||
	    n < *floor || n < o->completed || n > TX2_OQ_DESCS + o->returned)
		return (false);
	*floor = n;
	return (true);
}

/* Read OUT_CNTS first, then the whole DBELL. Fetch can advance between
 * the reads. Only single-buffer packets can be released in this model.
 * Invariant: returned <= clean <= completed <= fetched <= granted.
 */
static inline int
tx2_recycle_observe(struct tx2_recycle *s, unsigned q, struct tx2_recycle_rx_sample r)
{
	struct tx2_recycle_oq *o;
	uint64_t granted, fetched;
	uint32_t count = (uint32_t)r.counts, left = (uint32_t)r.bell;

	if (s == NULL || s->phase != TX2_RECYCLE_READY || q >= TX2_RINGS_COUNT)
		return (tx2_recycle_fail(s, EINVAL));
	o = &s->oq[q];
	if (!tx2_recycle_ordered(o) || left > TX2_OQ_DESCS)
		return (tx2_recycle_fail(s, EPROTO));
	granted = TX2_OQ_DESCS + o->returned;
	fetched = granted - left;
	if (!tx2_cursor_count(r.counts, count) || count < o->completed || count > fetched ||
	    fetched < o->fetched ||
	    (r.bell >> 32) != (fetched % TX2_OQ_DESCS) * sizeof(struct tx2_oq_desc))
		return (tx2_recycle_fail(s, EPROTO));
	if (left <= TX2_RECYCLE_WMARK)
		return (tx2_recycle_fail(s, ENOSPC));
	o->completed = count;
	o->fetched = fetched;
	return (0);
}

/* Never use AOFF as a host consumer index. EAGAIN means no counted slot. */
static inline int
tx2_recycle_rx(struct tx2_recycle *s, unsigned q, struct tx2_recycle_ticket *t)
{
	struct tx2_recycle_oq *o;

	if (s == NULL || s->phase != TX2_RECYCLE_READY || q >= TX2_RINGS_COUNT ||
	    t == NULL || t == &s->pending)
		return (tx2_recycle_fail(s, EINVAL));
	*t = (struct tx2_recycle_ticket){ 0 };
	o = &s->oq[q];
	if (!tx2_recycle_ordered(o))
		return (tx2_recycle_fail(s, EPROTO));
	if (o->clean == o->completed)
		return (EAGAIN);
	s->phase = TX2_RECYCLE_RX;
	*t = s->pending = (struct tx2_recycle_ticket){
		s->epoch, o->clean, q, o->clean % TX2_OQ_DESCS, 1, s->phase
	};
	return (0);
}

/* POSTREAD, obtain matching private copies, validate a single-buffer
 * packet and its binding, clear the entire spent slot (including length),
 * restore PREREAD and fence. The immutable descriptor list stays pinned.
 * 'copy' must be private and stable. No upper layer may retain DMA memory.
 * Require independently safe synchronization of the spent slot while
 * other slots remain owned by the device. Never clear a shared live map.
 */
static inline int
tx2_recycle_rx_done(struct tx2_recycle *s, const struct tx2_recycle_ticket *t,
    const uint8_t *copy, size_t n, const struct tx2_frame_port *ports, size_t count,
    unsigned proof)
{
	struct tx2_frame_rx frame;

	if (!tx2_recycle_match(s, t, TX2_RECYCLE_RX) || t->queue >= TX2_RINGS_COUNT ||
	    t->sequence != s->oq[t->queue].clean ||
	    proof != (TX2_RECYCLE_POSTREAD | TX2_RECYCLE_COPIED | TX2_RECYCLE_CLEARED |
	    TX2_RECYCLE_PREREAD | TX2_RECYCLE_FENCED) ||
	    !tx2_frame_parse_rx(copy, n, ports, count, &frame))
		return (tx2_recycle_fail(s, EPROTO));
	s->oq[t->queue].clean++;
	s->phase = TX2_RECYCLE_READY;
	return (0);
}

/* One additive 32-bit grant after a fresh sample. The batch cannot span
 * the ring end. No call authorizes a reset, ACK or an automatic retry.
 */
static inline int
tx2_recycle_credit(struct tx2_recycle *s, unsigned q, struct tx2_recycle_rx_sample r,
    struct tx2_recycle_ticket *t)
{
	struct tx2_recycle_oq *o;
	unsigned slot, amount;
	int error;

	if (s == NULL || t == NULL || t == &s->pending)
		return (tx2_recycle_fail(s, EINVAL));
	*t = (struct tx2_recycle_ticket){ 0 };
	error = tx2_recycle_observe(s, q, r);
	if (error)
		return (error);
	o = &s->oq[q];
	if (o->returned == o->clean)
		return (EAGAIN);
	slot = o->returned % TX2_OQ_DESCS;
	amount = o->clean - o->returned;
	if (amount > TX2_RECYCLE_BATCH)
		amount = TX2_RECYCLE_BATCH;
	if (amount > TX2_OQ_DESCS - slot)
		amount = TX2_OQ_DESCS - slot;
	if (o->returned + TX2_OQ_DESCS + amount > TX2_RECYCLE_LIMIT)
		return (tx2_recycle_fail(s, EOVERFLOW));
	s->phase = TX2_RECYCLE_CREDIT;
	*t = s->pending = (struct tx2_recycle_ticket){
		s->epoch, o->returned, q, slot, amount, s->phase
	};
	return (0);
}

/* A flushed write may race a new fetch. Reconstruct the total from
 * cumulative grants and verify the offset, not just the low word.
 */
static inline int
tx2_recycle_credited(struct tx2_recycle *s, const struct tx2_recycle_ticket *t,
    int error, struct tx2_recycle_rx_sample after)
{
	if (!tx2_recycle_match(s, t, TX2_RECYCLE_CREDIT) || t->queue >= TX2_RINGS_COUNT ||
	    t->sequence != s->oq[t->queue].returned || error)
		return (tx2_recycle_fail(s, error ? error : EPROTO));
	s->oq[t->queue].returned += t->amount;
	s->phase = TX2_RECYCLE_READY;
	error = tx2_recycle_observe(s, t->queue, after);
	if (error)
		s->oq[t->queue].returned = t->sequence; /* Last confirmed grant. */
	return (error);
}

/* One shared TX page, one outstanding IQ0 instruction. Demand matching
 * IN_CNTS, retained packet baseline, next byte offset and idle together.
 */
static inline bool
tx2_recycle_idle(const struct tx2_recycle *s, struct tx2_recycle_tx_sample r)
{
	return (s->retired <= TX2_RECYCLE_LIMIT &&
	    tx2_cursor_count(r.counts, s->retired) &&
	    tx2_cursor_pkt(r.packet, s->baseline, s->retired) &&
	    tx2_cursor_iq(r.bell, s->retired) &&
	    r.control == (TX2_RINGS_IN_CONFIG | TX2_IN_IDLE));
}

static inline int
tx2_recycle_stage(struct tx2_recycle *s, struct tx2_recycle_tx_sample r,
    struct tx2_recycle_ticket *t)
{
	if (s == NULL || s->phase != TX2_RECYCLE_READY || t == NULL ||
	    t == &s->pending || !tx2_recycle_idle(s, r))
		return (tx2_recycle_fail(s, EPROTO));
	if (s->retired == TX2_RECYCLE_LIMIT || s->baseline + s->retired == (1ULL << 36) - 1)
		return (tx2_recycle_fail(s, EOVERFLOW));
	s->phase = TX2_RECYCLE_STAGE;
	*t = s->pending = (struct tx2_recycle_ticket){
		s->epoch, s->retired, 0, s->retired % TX2_IQ_DESCS, 1, s->phase
	};
	return (0);
}

/* Verify the previous slot is clear, stage and verify a linear TX
 * image, PREWRITE the page and instruction, fence and sample again.
 * Only success allows the owner to attempt the single IQ0 doorbell.
 */
static inline int
tx2_recycle_post(struct tx2_recycle *s, const struct tx2_recycle_ticket *t,
    struct tx2_recycle_tx_sample r, unsigned proof)
{
	if (!tx2_recycle_match(s, t, TX2_RECYCLE_STAGE) || !tx2_recycle_idle(s, r) ||
	    proof != (TX2_RECYCLE_VERIFIED | TX2_RECYCLE_PREWRITE | TX2_RECYCLE_FENCED))
		return (tx2_recycle_fail(s, EPROTO));
	s->phase = TX2_RECYCLE_POST;
	return (0);
}

static inline int
tx2_recycle_posted(struct tx2_recycle *s, const struct tx2_recycle_ticket *t, int error)
{
	if (!tx2_recycle_match(s, t, TX2_RECYCLE_POST) || error)
		return (tx2_recycle_fail(s, error ? error : EPROTO));
	s->phase = TX2_RECYCLE_WAIT;
	s->seen = 0;
	return (0);
}

/* Sample in field order. Reads may straddle completion. EAGAIN permits
 * bounded polling only, never another post. Timeout must call fail().
 */
static inline int
tx2_recycle_poll(struct tx2_recycle *s, struct tx2_recycle_tx_sample r)
{
	uint32_t old, next;
	unsigned seen = 0;

	if (s == NULL || s->phase != TX2_RECYCLE_WAIT || s->retired >= TX2_RECYCLE_LIMIT)
		return (tx2_recycle_fail(s, EINVAL));
	old = s->retired;
	next = old + 1;
	if (tx2_cursor_count(r.counts, next))
		seen |= 1;
	else if (!tx2_cursor_count(r.counts, old))
		return (tx2_recycle_fail(s, EPROTO));
	if (tx2_cursor_pkt(r.packet, s->baseline, next))
		seen |= 2;
	else if (!tx2_cursor_pkt(r.packet, s->baseline, old))
		return (tx2_recycle_fail(s, EPROTO));
	if (tx2_cursor_iq(r.bell, next))
		seen |= 4;
	else if (seen || (uint32_t)r.bell != 1 || !tx2_cursor_iq(r.bell - 1, old))
		return (tx2_recycle_fail(s, EPROTO));
	if ((s->seen & ~seen) || (r.control & ~TX2_IN_IDLE) != TX2_RINGS_IN_CONFIG)
		return (tx2_recycle_fail(s, EPROTO));
	s->seen = seen;
	if (seen != 7 || !(r.control & TX2_IN_IDLE))
		return (EAGAIN);
	s->phase = TX2_RECYCLE_SYNC;
	return (0);
}

/* POSTWRITE both mappings before clearing the spent instruction and
 * payload. Until then neither may be reused, even if IQ0 appears idle.
 */
static inline int
tx2_recycle_retire(struct tx2_recycle *s, const struct tx2_recycle_ticket *t, unsigned proof)
{
	if (!tx2_recycle_match(s, t, TX2_RECYCLE_SYNC) ||
	    proof != (TX2_RECYCLE_POSTWRITE | TX2_RECYCLE_CLEARED))
		return (tx2_recycle_fail(s, EPROTO));
	s->retired++;
	s->phase = TX2_RECYCLE_READY;
	return (0);
}

/* Terminal accounting after independent disable, idle, BME off, drain
 * and final synchronization. Late packets may remain unconsumed.
 * This never releases memory or permits restart from retained state.
 */
static inline int
tx2_recycle_finish(struct tx2_recycle *s, struct tx2_recycle_tx_sample tx,
    const struct tx2_recycle_rx_sample *rx, size_t count)
{
	int error;

	if (s == NULL || s->phase != TX2_RECYCLE_READY || !tx2_recycle_idle(s, tx) ||
	    rx == NULL || count != TX2_RINGS_COUNT)
		return (tx2_recycle_fail(s, EPROTO));
	for (unsigned q = 0; q < count; q++) {
		error = tx2_recycle_observe(s, q, rx[q]);
		if (error)
			return (error);
	}
	s->phase = TX2_RECYCLE_STOPPED;
	return (0);
}

#endif
