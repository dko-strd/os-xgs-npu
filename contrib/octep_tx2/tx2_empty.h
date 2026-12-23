/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Acknowledge only DBELL_EMPTY observed between two lab windows.
 * All other paths keep the original R_ERR_TYPE mask. The caller must
 * independently verify idle drop state and the bitmap on the target.
 */
#ifndef XGS_TX2_EMPTY_H
#define XGS_TX2_EMPTY_H

#include "tx2_cursor.h"

#define TX2_EMPTY_TTL_US 60000000ULL
#define TX2_EMPTY_RINGS ((1U << TX2_RINGS_COUNT) - 1U)

struct tx2_empty_epoch {
	uint64_t target, packet;
	unsigned windows;
};

struct tx2_empty {
	struct tx2_empty_epoch epoch;
	uint64_t start;
	unsigned mask, attempted, cleared;
	bool ready, failed;
};

struct tx2_empty_ops {
	uint64_t (*time)(void *);
	/* Require a disabled, uncredited, drained PF and the exact mask. */
	int (*inspect)(void *, unsigned);
	/* Recheck the selected ring at the store and verify its readback. */
	int (*ack)(void *, unsigned, uint64_t);
};

static inline bool
tx2_empty_current(const struct tx2_empty *s, const struct tx2_empty_epoch *e)
{
	return (s && e && e->target && e->packet > TX2_RINGS_ACK && e->packet < (1ULL << 36) &&
	    e->windows && e->target == s->epoch.target && e->packet == s->epoch.packet &&
	    e->windows == s->epoch.windows);
}

static inline bool
tx2_empty_fresh(const struct tx2_empty *s, uint64_t now)
{
	return (now >= s->start && now - s->start < TX2_EMPTY_TTL_US);
}

/* Check does not perform an acknowledgement or authorize DMA. Do not
 * refresh the lifetime after any attempt in this parked window.
 */
static inline int
tx2_empty_check(struct tx2_empty *s, const struct tx2_empty_epoch *e,
    unsigned mask, const struct tx2_empty_ops *ops, void *arg)
{
	struct tx2_empty next = { 0 };
	int error;

	if (!s || !e || !ops || !ops->time || !ops->inspect || !ops->ack)
		return (EINVAL);
	if (s->failed || (s->epoch.windows && (e->target != s->epoch.target ||
	    e->packet < s->epoch.packet || e->windows < s->epoch.windows ||
	    (e->windows == s->epoch.windows && (s->attempted || e->packet != s->epoch.packet)))))
		return (EBUSY);
	s->ready = false;
	next.epoch = *e;
	if (!mask || (mask & ~TX2_EMPTY_RINGS) || !tx2_empty_current(&next, e))
		return (EINVAL);
	next.mask = mask;
	next.start = ops->time(arg);
	if ((error = ops->inspect(arg, mask)))
		return (error);
	if (!tx2_empty_fresh(&next, ops->time(arg)))
		return (ETIMEDOUT);
	next.ready = true;
	*s = next;
	return (0);
}

static inline int
tx2_empty_ack(struct tx2_empty *s, const struct tx2_empty_epoch *e,
    unsigned mask, const struct tx2_empty_ops *ops, void *arg)
{
	int error;

	if (!s || !e || !ops || !ops->time || !ops->inspect || !ops->ack)
		return (EINVAL);
	if (!s->ready || s->failed || s->attempted || s->cleared)
		return (EBUSY);
	s->ready = false;
	if (!mask || (mask & ~TX2_EMPTY_RINGS) || mask != s->mask || !tx2_empty_current(s, e))
		return (EPERM);
	if (!tx2_empty_fresh(s, ops->time(arg)))
		return (ETIMEDOUT);
	if ((error = ops->inspect(arg, mask)))
		return (error);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		unsigned bit = 1U << q;

		if (!(mask & bit))
			continue;
		if (!tx2_empty_fresh(s, ops->time(arg))) {
			s->failed = s->attempted != 0;
			return (ETIMEDOUT);
		}
		s->attempted |= bit;
		error = ops->ack(arg, q, TX2_R_ERR_DBELL_EMPTY);
		if (error) {
			s->failed = true;
			return (error);
		}
		s->cleared |= bit;
		if ((error = ops->inspect(arg, mask & ~s->cleared))) {
			s->failed = true;
			return (error);
		}
	}
	return (0);
}
#endif
