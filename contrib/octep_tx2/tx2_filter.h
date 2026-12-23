/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Bounded multicast tests. Use only a measured, isolated jack.
 * The NetAgent result is a receipt, not evidence that a frame passed.
 */
#ifndef XGS_TX2_FILTER_H
#define XGS_TX2_FILTER_H

#include "tx2_attrs.h"

enum tx2_filter_op {
	TX2_FILTER_JOIN = 1, TX2_FILTER_LEAVE, TX2_FILTER_ON, TX2_FILTER_OFF
};

struct tx2_filter {
	unsigned used, posted, receipts, released;
	uint32_t last_len, last_ack, last_rc;
	unsigned active, jack;
	int error;
};

static inline bool
tx2_filter_room(const struct tx2_nwa_port *caps)
{
	/* Reserve the primary address. Treat unknown limits as unavailable. */
	return (caps != NULL && caps->multicast_limit >= 1 && caps->multicast_limit < 65535 &&
	    caps->mac_limit > 1 && caps->mac_limit < 65535);
}

/* Build 576 mv_nwa_host.ko 0x7c0,0x850,0xb80. The single solicited-node
 * group belongs to the lab address 2001:db8:1::1. No user MAC input,
 * promiscuous mode, FDB operations or changes to the LIF.
 */
static inline int
tx2_filter_build(const struct tx2_filter *f, const struct tx2_nwa_port *caps,
    unsigned jack, bool group_only, enum tx2_filter_op op, uint32_t msg[8])
{
	if (f == NULL || caps == NULL || msg == NULL || !jack || jack > TX2_FRAME_PORTS ||
	    caps->tag != tx2_ports_hypothesis[jack - 1] || caps->flags != 1 ||
	    (!group_only && jack != 1) || op < TX2_FILTER_JOIN ||
	    op > (group_only ? TX2_FILTER_LEAVE : TX2_FILTER_OFF))
		return (EINVAL);
	if (f->error || f->posted != f->receipts || f->released != f->posted ||
	    (f->used & (1U << op)) || ((f->jack || f->used || f->posted) && f->jack != jack))
		return (EBUSY);
	/* A group-only sequence starts empty. A leave needs the matching
	 * successful join receipt from this same jack.
	 */
	if (group_only && op == TX2_FILTER_JOIN && (f->used || f->posted || f->jack))
		return (EPERM);
	if (group_only && op == TX2_FILTER_LEAVE && (f->jack != jack ||
	    f->used != (1U << TX2_FILTER_JOIN) || f->posted != 1 ||
	    f->last_ack != TX2_NWA_ACK || f->last_len != 8 || f->last_rc))
		return (EPERM);
	for (unsigned i = 0; i < 8; i++)
		msg[i] = 0;
	msg[0] = 3;
	msg[2] = caps->tag;
	switch (op) {
	case TX2_FILTER_JOIN:
	case TX2_FILTER_LEAVE:
		if (!tx2_filter_room(caps) ||
		    f->active != (op == TX2_FILTER_JOIN ? 0U : TX2_FILTER_JOIN))
			return (EPERM);
		msg[1] = op == TX2_FILTER_JOIN ? 0x49 : 0x4a;
		msg[4] = 0x00ff3333;
		msg[5] = 0x00000100;
		break;
	case TX2_FILTER_ON:
	case TX2_FILTER_OFF:
		if (f->active != (op == TX2_FILTER_ON ? 0U : TX2_FILTER_ON))
			return (EPERM);
		msg[1] = 0x46;
		msg[4] = op == TX2_FILTER_ON;
		break;
	default:
		return (EINVAL);
	}
	return (0);
}

static inline int
tx2_filter_request(const struct tx2_filter *f, const struct tx2_nwa_port *caps,
    enum tx2_filter_op op, uint32_t msg[8])
{
	return (tx2_filter_build(f, caps, 1, false, op, msg));
}

/* The caller also checks the live inventory, measured binding and link
 * under the PF lock. Each jack has its own persistent transaction record.
 */
static inline int
tx2_filter_group_request(const struct tx2_filter *f, const struct tx2_nwa_port *caps,
    unsigned jack, enum tx2_filter_op op, uint32_t msg[8])
{
	return (tx2_filter_build(f, caps, jack, true, op, msg));
}

/* Consume each opportunity before posting. Release only our exact,
 * stable response, including a target refusal. No blind retry.
 */
static inline int
tx2_filter_exchange(struct tx2_filter *f, const struct tx2_nwa_port *caps,
    unsigned jack, bool group_only, enum tx2_filter_op op,
    const struct tx2_attr_ops *ops, int (*post)(void *, const uint32_t *), void *arg)
{
	uint32_t msg[8], word;
	int error;

	if (ops == NULL || !ops->check || !ops->read || !ops->wait || !ops->receipt || !post)
		return (EINVAL);
	error = tx2_filter_build(f, caps, jack, group_only, op, msg);
	if (error)
		return (error);
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 2 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 0 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != 0)
		return (EBUSY);
	f->jack = jack;
	f->used |= 1U << op;
	f->last_len = f->last_ack = f->last_rc = 0;
	f->error = EIO;
	if ((error = post(arg, msg)))
		return (f->error = error);
	f->posted++;
	if ((error = ops->wait(arg, 1)))
		return (f->error = error);
	if (ops->check(arg) || ops->read(arg, TX2_MB_REPLY_LEN, &f->last_len) ||
	    f->last_len != 8 || ops->read(arg, TX2_GET_REPLY, &f->last_ack) ||
	    f->last_ack != TX2_NWA_ACK || ops->read(arg, TX2_GET_REPLY + 4, &f->last_rc) ||
	    ops->read(arg, TX2_MB_TURN, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != f->last_len ||
	    ops->read(arg, TX2_GET_REPLY, &word) || word != f->last_ack ||
	    ops->read(arg, TX2_GET_REPLY + 4, &word) || word != f->last_rc)
		return (f->error = EPROTO);
	if ((error = ops->receipt(arg)))
		return (f->error = error);
	f->receipts++;
	if ((error = ops->wait(arg, 0)))
		return (f->error = error);
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 2 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 0 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != 0)
		return (EIO);
	f->released++;
	f->error = 0;
	if (f->last_rc)
		return (EOPNOTSUPP);
	f->active = op == TX2_FILTER_JOIN || op == TX2_FILTER_ON ? op : 0;
	return (0);
}

static inline int
tx2_filter_once(struct tx2_filter *f, const struct tx2_nwa_port *caps, enum tx2_filter_op op,
    const struct tx2_attr_ops *ops, int (*post)(void *, const uint32_t *), void *arg)
{
	return (tx2_filter_exchange(f, caps, 1, false, op, ops, post, arg));
}

static inline int
tx2_filter_group_once(struct tx2_filter *f, const struct tx2_nwa_port *caps,
    unsigned jack, enum tx2_filter_op op, const struct tx2_attr_ops *ops,
    int (*post)(void *, const uint32_t *), void *arg)
{
	return (tx2_filter_exchange(f, caps, jack, true, op, ops, post, arg));
}
#endif
