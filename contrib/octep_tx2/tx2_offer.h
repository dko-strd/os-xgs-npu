/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Single-use observation of the XGS 4500r1 SDP offer. The callbacks
 * have no general write operation. The caller serializes the whole
 * transaction and keeps the attempt record for the life of the PF.
 */
#ifndef XGS_TX2_OFFER_H
#define XGS_TX2_OFFER_H

#include "tx2_sdp.h"

/* CN96XX, BAR0. The host can only index ring zero once RPPF is one. */
#define TX2_CLAIM_CTL           (1ULL << 16)
#define TX2_IN_CONTROL0         0x10000
#define TX2_IN_ENABLE0          0x10010
#define TX2_IN_PKT_CNT0         0x10080
#define TX2_OUT_CONTROL0        0x10150
#define TX2_OUT_ENABLE0         0x10160
#define TX2_IN_IDLE             (1ULL << 28)
#define TX2_OUT_IDLE            (1ULL << 40)

struct tx2_offer {
	uint64_t word;
	struct tx2_sdp_trace trace;
	bool attempted;
	bool readback;
	bool idle;
	bool sampled;
	bool accepted;
};

struct tx2_offer_ops {
	int (*check)(void *, uint64_t);
	int (*claim)(void *);
	int (*read)(void *, unsigned, uint64_t *);
};

/*
 * No access to a ring before successful readback. A failed operation
 * following the last preflight check consumes this attempt, even if the
 * transport cannot tell whether the store reached the device. Never clear,
 * restore or repeat it. A reboot alone does not grant another attempt.
 */
static inline int
tx2_offer_once(struct tx2_offer *o, const struct tx2_offer_ops *ops, void *arg)
{
	uint64_t en, ctl;
	int error;

	if (o->attempted)
		return (EALREADY);
	error = ops->check(arg, 0);
	if (error != 0)
		return (error);
	o->attempted = true;
	error = ops->claim(arg);
	if (error != 0)
		return (error);
	error = ops->check(arg, TX2_CLAIM_CTL);
	if (error != 0)
		return (error);
	o->readback = true;
	if (ops->read(arg, TX2_IN_ENABLE0, &en) != 0 || en != 0 ||
	    ops->read(arg, TX2_OUT_ENABLE0, &en) != 0 || en != 0 ||
	    ops->read(arg, TX2_IN_CONTROL0, &ctl) != 0 || ctl == UINT64_MAX ||
	    (ctl & TX2_IN_IDLE) == 0 ||
	    ops->read(arg, TX2_OUT_CONTROL0, &ctl) != 0 || ctl == UINT64_MAX ||
	    (ctl & TX2_OUT_IDLE) == 0)
		return (EIO);
	o->idle = true;
	error = ops->read(arg, TX2_IN_PKT_CNT0, &o->word);
	if (error != 0)
		return (error);
	o->sampled = true;
	error = ops->check(arg, TX2_CLAIM_CTL);
	if (error != 0)
		return (error);
	if (tx2_sdp_observe(&o->trace, o->word) != TX2_SDP_EXPECT_REQUEST)
		return (EPROTO);
	o->accepted = true;
	return (0);
}

#endif
