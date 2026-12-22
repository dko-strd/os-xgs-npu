/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 single RX observation. No IQ activation, interrupt setup,
 * count acknowledgement, credit refill, restart or memory release.
 */
#ifndef XGS_TX2_RUN_H
#define XGS_TX2_RUN_H

#include "tx2_rings.h"

/*
 * SFOS 22.0.3 MR-3 octnic.ko and FreeBSD octep_oq_dbell_init grant one
 * descriptor per credit. The SDK target sets OUT_WMARK to 1024 pairs.
 * The following time limits are lab policy, not hardware guarantees.
 */
#define TX2_RUN_CREDITS         TX2_OQ_DESCS
#define TX2_RUN_ARM_US          250000U
#define TX2_RUN_POLL_US         1000U
#define TX2_RUN_WINDOW_US       1000000U
#define TX2_RUN_IDLE_US         10000U
#define TX2_RUN_DELAY_US        10U

_Static_assert(TX2_RUN_CREDITS == 4096 && TX2_RUN_CREDITS > 1024, "TX2 one-shot RX grant");

struct tx2_run {
	uint32_t counts[TX2_RINGS_COUNT];
	uint64_t dbell[TX2_RINGS_COUNT];
	unsigned stores, resets, enabling, enabled, credited, polls, stopped;
	int error, stop_error;
	bool attempted, master_attempted, master_off, idle, drained, synced, complete;
};

/*
 * One caller holds the PF lock and owns this record and the pinned arena
 * for their entire lifetime. No other queue or RPC operation may run.
 *
 * guard checks the PCI identity, BME, MSI-X off, host VFs off, link, AER,
 * IOMMU ownership, scratch, MAC=2, RINFO=0, PF_CTL, and interrupt state.
 * The adapter also checks the live claim around every BAR0 access.
 * verify checks all maps, permissions, descriptor lists and empty RX slots.
 * sync(true) hands off the lists and buffers. sync(false) returns them for
 * inspection only. A packet count does not prove a buffer is complete.
 *
 * master(false) must work independently of BAR access and prior errors.
 * It must turn off bus mastering on this PF and confirm the PCI readback.
 * drain is a separate, bounded host transaction and IOMMU check. Neither
 * it nor an IDLE ring proves global SDP multicast quiescence. Keep all
 * maps and pages pinned even on success. Never rearm a stopped ring here.
 */
struct tx2_run_ops {
	int (*guard)(void *, bool);
	int (*verify)(void *, const struct tx2_ring_iovas *);
	int (*sync)(void *, bool);
	int (*master)(void *, bool);
	int (*read)(void *, unsigned, uint64_t *);
	int (*write)(void *, unsigned, uint64_t, unsigned);
	uint64_t (*time_us)(void *);
	void (*wait_us)(void *, unsigned);
	int (*drain)(void *);
};

static inline bool
tx2_run_writable(unsigned reg, uint64_t value, unsigned width, bool bme)
{
	if (reg / TX2_RING_STRIDE >= TX2_RINGS_COUNT)
		return (false);
	switch (reg % TX2_RING_STRIDE) {
	case TX2_OUT_ENABLE0:
		return (bme && width == 8 && value <= 1);
	case TX2_OUT_SLIST_DBELL0:
		return (bme ? width == 4 && value == TX2_RUN_CREDITS :
		    width == 8 && value == UINT32_MAX);
	default:
		return (false);
	}
}

struct tx2_run_session {
	struct tx2_run *run;
	const struct tx2_rings *rings;
	const struct tx2_run_ops *ops;
	void *arg;
	uint64_t last;
};

static inline int
tx2_run_time(struct tx2_run_session *s)
{
	uint64_t now;

	now = s->ops->time_us(s->arg);
	if (now == UINT64_MAX || now < s->last)
		return (EIO);
	s->last = now;
	return (0);
}

static inline int
tx2_run_read(void *arg, unsigned reg, uint64_t *value)
{
	struct tx2_run_session *s = arg;
	int error;

	if (!tx2_rings_readable(reg, TX2_RINGS_CTL))
		return (EINVAL);
	*value = UINT64_MAX;
	error = s->ops->read(s->arg, reg, value);
	if (error != 0)
		return (error);
	return (*value == UINT64_MAX ? EIO : 0);
}

static inline int
tx2_run_expect(struct tx2_run_session *s, unsigned reg, uint64_t expected)
{
	uint64_t value;
	int error;

	error = tx2_run_read(s, reg, &value);
	if (error != 0)
		return (error);
	return (value == expected ? 0 : EIO);
}

static inline int
tx2_run_guard(struct tx2_run_session *s, bool bme)
{
	int error;

	error = s->ops->guard(s->arg, bme);
	if (error != 0)
		return (error);
	return (tx2_run_expect(s, TX2_IN_PKT_CNT0, TX2_RINGS_ACK));
}

static inline int
tx2_run_stopped(void *arg, uint64_t ctl)
{
	struct tx2_run_session *s = arg;

	return (ctl == TX2_RINGS_CTL ? s->ops->guard(s->arg, false) : EINVAL);
}

/*
 * CN93xx OUT_SLIST_DBELL is retained across FLR. Reset the offset and
 * count only while disabled, after programming the base and size. An
 * accidental reset on a live queue can over-credit the device.
 */
static inline int
tx2_run_prepare(struct tx2_run_session *s)
{
	static const struct tx2_rings_ops read_only = { tx2_run_stopped, tx2_run_read, NULL };
	struct tx2_rings copy = *s->rings;
	struct tx2_rings_scan scan = {
		.r = &copy, .ops = &read_only, .arg = s, .ctl = TX2_RINGS_CTL, .map = &copy.iovas
	};
	unsigned reg;
	int error;

	if (copy.phase != TX2_RINGS_PROGRAMMED || !copy.attempted || copy.scanned != TX2_RINGS_COUNT ||
	    copy.assigned != TX2_RINGS_COUNT || copy.stores != 1 + TX2_RINGS_COUNT * 8 + 3 ||
	    !tx2_rings_valid_iovas(&copy.iovas))
		return (EINVAL);
	error = tx2_run_guard(s, false);
	if (error != 0)
		return (error);
	s->run->master_off = true;
	error = s->ops->verify(s->arg, &copy.iovas);
	if (error != 0)
		return (error);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&scan, i))
			return (scan.error);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		if (tx2_rings_check(&scan, i))
			return (scan.error);
		reg = tx2_rings_offset(i, TX2_OUT_SLIST_DBELL0);
		s->run->stores++;
		error = s->ops->write(s->arg, reg, UINT32_MAX, 8);
		if (error != 0)
			return (error);
		if ((error = tx2_run_guard(s, false)) != 0 || (error = tx2_run_expect(s, reg, 0)) != 0)
			return (error);
		s->run->resets++;
	}
	error = s->ops->sync(s->arg, true);
	if (error != 0)
		return (error);
	return (tx2_run_guard(s, false));
}

/* Check the exact PF assignment and buffer-list ownership before a store. */
static inline int
tx2_run_owner(struct tx2_run_session *s, unsigned q)
{
	int error;

	if ((error = tx2_run_expect(s, tx2_rings_offset(q, TX2_EPVF_RING0), TX2_EPVF_PF)) != 0 ||
	    (error = tx2_run_expect(s, tx2_rings_offset(q, TX2_IN_ENABLE0), 0)) != 0 ||
	    (error = tx2_run_expect(s, tx2_rings_offset(q, TX2_OUT_SLIST_BADDR0), s->rings->iovas.oq[q])) != 0 ||
	    (error = tx2_run_expect(s, tx2_rings_offset(q, TX2_OUT_SLIST_RSIZE0), TX2_OQ_DESCS)) != 0)
		return (error);
	return (0);
}

/*
 * DBELL counts remaining pointer pairs, CNTS counts packets. Pairs can
 * be prefetched or consumed in multiples for one packet. Keep the offset
 * as evidence, never turn it into a CPU pointer or infer frame boundaries.
 */
static inline int
tx2_run_credits(struct tx2_run_session *s, unsigned q, bool initial)
{
	struct tx2_run *r = s->run;
	uint64_t value;
	uint32_t remaining;
	int error;

	error = tx2_run_read(s, tx2_rings_offset(q, TX2_OUT_SLIST_DBELL0), &value);
	if (error != 0)
		return (error);
	remaining = (uint32_t)value;
	if ((initial && value == 0) || (!initial && remaining > (uint32_t)r->dbell[q]) ||
	    remaining > TX2_RUN_CREDITS || r->counts[q] > TX2_RUN_CREDITS - remaining ||
	    (value >> 32) >= TX2_OQ_DESCS * sizeof(struct tx2_oq_desc))
		return (EPROTO);
	r->dbell[q] = value;
	return (0);
}

/* All OQs must accept their enable before the first queue receives credits. */
static inline int
tx2_run_arm(struct tx2_run_session *s, uint64_t start, bool credit)
{
	struct tx2_run *r = s->run;
	unsigned reg;
	int error;

	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		reg = tx2_rings_offset(i, TX2_OUT_ENABLE0);
		if ((error = tx2_run_guard(s, true)) != 0 || (error = tx2_run_owner(s, i)) != 0 ||
		    (error = tx2_run_expect(s, reg, credit ? 1 : 0)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(i, TX2_OUT_CONTROL0),
		    TX2_OUT_IDLE | TX2_RINGS_OUT_CONFIG)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(i, TX2_OUT_INT_LEVELS0), 0)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(i, TX2_OUT_CNTS_ISM0), 0)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(i, TX2_OUT_CNTS0), 0)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(i, TX2_OUT_SLIST_DBELL0), 0)) != 0 ||
		    (error = tx2_run_time(s)) != 0)
			return (error);
		if (s->last - start >= TX2_RUN_ARM_US)
			return (ETIMEDOUT);
		r->stores++;
		if (credit) {
			reg = tx2_rings_offset(i, TX2_OUT_SLIST_DBELL0);
			error = s->ops->write(s->arg, reg, TX2_RUN_CREDITS, 4);
		} else {
			/* Include an uncertain store in the set that must be stopped. */
			r->enabling++;
			error = s->ops->write(s->arg, reg, 1, 8);
		}
		if (error != 0 || (error = tx2_run_guard(s, true)) != 0)
			return (error);
		if (credit) {
			error = tx2_run_credits(s, i, true);
			if (error != 0)
				return (error);
			r->credited++;
		} else {
			error = tx2_run_expect(s, reg, 1);
			if (error != 0)
				return (error);
			r->enabled++;
		}
	}
	return (0);
}

/*
 * SDK SDP_R_OUT_CNTS, BMODE=0. TIMER[53:32] advances with a nonzero
 * count even when TIME_CNT_ENA is clear. Reject pending interrupts,
 * reserved bits and a count moving backwards or beyond the credit grant.
 */
static inline int
tx2_run_count(struct tx2_run_session *s, unsigned q)
{
	uint64_t word;
	uint32_t count;
	int error;

	error = tx2_run_read(s, tx2_rings_offset(q, TX2_OUT_CNTS0), &word);
	if (error != 0)
		return (error);
	count = (uint32_t)word;
	if ((word >> 54) || (!count && word) || count > TX2_RUN_CREDITS || count < s->run->counts[q])
		return (EPROTO);
	s->run->counts[q] = count;
	return (0);
}

static inline int
tx2_run_poll(struct tx2_run_session *s)
{
	uint64_t start;
	bool found;
	int error;

	if ((error = tx2_run_time(s)) != 0)
		return (error);
	start = s->last;
	for (unsigned i = 0; i <= TX2_RUN_WINDOW_US / TX2_RUN_POLL_US; i++) {
		if ((error = tx2_run_guard(s, true)) != 0)
			return (error);
		found = false;
		for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
			if ((error = tx2_run_count(s, q)) != 0)
				return (error);
			found |= s->run->counts[q] != 0;
		}
		s->run->polls++;
		if ((error = tx2_run_time(s)) != 0)
			return (error);
		if (found || s->last - start >= TX2_RUN_WINDOW_US)
			return (0);
		s->ops->wait_us(s->arg, TX2_RUN_POLL_US);
	}
	return (ETIMEDOUT);
}

/*
 * Clear every potentially enabled OQ, including an enable whose callback
 * reported an error. On loss of the global claim stop BAR operations.
 * The independent PCI master-off path must still be taken.
 */
static inline int
tx2_run_stop(struct tx2_run_session *s)
{
	struct tx2_run *r = s->run;
	uint64_t start, en, ctl;
	unsigned reg;
	int first = 0, error;

	for (unsigned q = 0; q < r->enabling; q++) {
		if ((error = tx2_run_guard(s, true)) != 0)
			return (error);
		reg = tx2_rings_offset(q, TX2_OUT_ENABLE0);
		if ((error = tx2_run_owner(s, q)) == 0 &&
		    (error = tx2_run_read(s, reg, &en)) == 0) {
			if (en == 1) {
				r->stores++;
				error = s->ops->write(s->arg, reg, 0, 8);
			} else if (en != 0 || q < r->enabled)
				error = EIO;
		}
		if (error != 0 && first == 0)
			first = error;
	}
	if (first != 0)
		return (first);
	if ((error = tx2_run_time(s)) != 0)
		return (error);
	start = s->last;
	for (unsigned i = 0; i < TX2_RUN_IDLE_US / TX2_RUN_DELAY_US; i++) {
		if ((error = tx2_run_guard(s, true)) != 0)
			return (error);
		r->stopped = 0;
		for (unsigned q = 0; q < r->enabling; q++) {
			if ((error = tx2_run_read(s, tx2_rings_offset(q, TX2_OUT_ENABLE0), &en)) != 0 ||
			    (error = tx2_run_read(s, tx2_rings_offset(q, TX2_OUT_CONTROL0), &ctl)) != 0)
				return (error);
			if (en > 1 || (ctl & ~TX2_OUT_IDLE) != TX2_RINGS_OUT_CONFIG)
				return (EIO);
			if (en == 0 && (ctl & TX2_OUT_IDLE))
				r->stopped++;
		}
		if (r->stopped == r->enabling) {
			r->idle = true;
			return (0);
		}
		if ((error = tx2_run_time(s)) != 0)
			return (error);
		if (s->last - start >= TX2_RUN_IDLE_US)
			break;
		s->ops->wait_us(s->arg, TX2_RUN_DELAY_US);
	}
	return (ETIMEDOUT);
}

static inline int
tx2_run_finish(struct tx2_run_session *s)
{
	struct tx2_run *r = s->run;
	int error;

	if (r->enabling)
		r->stop_error = tx2_run_stop(s);
	error = s->ops->master(s->arg, false);
	if (error != 0)
		return (error);
	r->master_off = true;
	if ((error = s->ops->drain(s->arg)) != 0 || (error = tx2_run_guard(s, false)) != 0)
		return (error);
	r->drained = true;
	if (r->stop_error != 0 || r->error != 0)
		return (r->stop_error);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		if ((error = tx2_run_owner(s, q)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(q, TX2_OUT_ENABLE0), 0)) != 0 ||
		    (error = tx2_run_expect(s, tx2_rings_offset(q, TX2_OUT_CONTROL0),
		    TX2_OUT_IDLE | TX2_RINGS_OUT_CONFIG)) != 0 ||
		    (error = tx2_run_count(s, q)) != 0 || (error = tx2_run_credits(s, q, false)) != 0)
			return (error);
	}
	if ((error = tx2_run_guard(s, false)) != 0 || (error = s->ops->sync(s->arg, false)) != 0)
		return (error);
	r->synced = true;
	r->complete = true;
	return (0);
}

static inline int
tx2_run_rx(struct tx2_run *r, const struct tx2_rings *rings, const struct tx2_run_ops *ops, void *arg)
{
	struct tx2_run_session s = { .run = r, .rings = rings, .ops = ops, .arg = arg };
	uint64_t start;
	int error;

	if (r == NULL || rings == NULL || ops == NULL || !ops->guard || !ops->verify || !ops->sync ||
	    !ops->master || !ops->read || !ops->write || !ops->time_us || !ops->wait_us || !ops->drain)
		return (EINVAL);
	if (r->attempted)
		return (EALREADY);
	*r = (struct tx2_run){ .attempted = true };
	error = tx2_run_prepare(&s);
	if (error == 0)
		error = tx2_run_time(&s);
	if (error != 0)
		return (r->error = error);
	start = s.last;
	r->master_attempted = true;
	r->master_off = false;
	error = ops->master(arg, true);
	if (error == 0)
		error = tx2_run_arm(&s, start, false);
	if (error == 0)
		error = tx2_run_arm(&s, start, true);
	if (error == 0)
		error = tx2_run_poll(&s);
	r->error = error;
	error = tx2_run_finish(&s);
	if (error != 0) {
		r->stop_error = error;
		return (error);
	}
	return (r->error);
}

#endif
