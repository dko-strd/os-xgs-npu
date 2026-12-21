/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Once per verified offer. A request still visible in the counter
 * means "pending". A new offer or any other word is never an ACK.
 */
#ifndef XGS_TX2_REPLY_H
#define XGS_TX2_REPLY_H

#include "tx2_offer.h"

#define TX2_SDP_OFFER           0xc10006ULL
#define TX2_SDP_REQUEST         0x404005ULL
#define TX2_SDP_POLLS           40

struct tx2_reply {
	uint64_t last;
	unsigned polls;
	bool attempted;
	bool ack;
};

struct tx2_reply_ops {
	int (*preflight)(void *);
	int (*send)(void *);
	int (*sample)(void *, uint64_t *);
	int (*verify)(void *);
	void (*wait)(void);
};

static inline int
tx2_reply_once(struct tx2_offer *o, struct tx2_reply *r, const struct tx2_reply_ops *ops, void *arg)
{
	int error;

	if (r->attempted || o->trace.phase != TX2_SDP_EXPECT_REQUEST)
		return (EALREADY);
	if (!o->attempted || !o->readback || !o->idle || !o->sampled ||
	    !o->accepted || o->word != TX2_SDP_OFFER || o->trace.vf_start != 64)
		return (EINVAL);
	error = ops->preflight(arg);
	if (error != 0)
		return (error);
	/* Consume the opportunity before the store. A timeout is terminal. */
	if (tx2_sdp_observe(&o->trace, TX2_SDP_REQUEST) != TX2_SDP_EXPECT_ACK)
		return (EPROTO);
	r->attempted = true;
	error = ops->send(arg);
	if (error != 0)
		return (error);
	while (r->polls < TX2_SDP_POLLS) {
		ops->wait();
		r->polls++;
		error = ops->sample(arg, &r->last);
		if (error != 0)
			return (error);
		if (r->last == TX2_SDP_REQUEST)
			continue;
		if (tx2_sdp_observe(&o->trace, r->last) != TX2_SDP_ACK_SEEN)
			return (EPROTO);
		error = ops->verify(arg);
		if (error != 0)
			return (error);
		r->ack = true;
		return (0);
	}
	return (ETIMEDOUT);
}

#endif
