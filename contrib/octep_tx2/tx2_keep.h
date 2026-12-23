/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Preserve the identity of a suspended panel between audited windows.
 * No object references to a resettable session and no hardware access.
 */
#ifndef XGS_TX2_KEEP_H
#define XGS_TX2_KEEP_H

#include "tx2_lan_ports.h"
#include "tx2_cursor.h"

struct tx2_keep_view {
	const struct tx2_port_bindings *measured;
	const struct tx2_lif_bank *bank;
	const struct tx2_nwa_init *list;
	const struct tx2_attr_set *inventory;
	const uint8_t *peer;
	uint64_t epoch, packet;
	unsigned jack, pending, windows, session;
};

struct tx2_keep {
	uint64_t epoch, packet;
	unsigned jack, windows, session, selected, remaining;
	struct tx2_lif_platform platform;
	uint8_t peer[6], mac[TX2_FRAME_PORTS][6];
	bool releasing;
};

/* A parked snapshot needs the whole measured panel, including the
 * original trial. Entries are indexed by jack, never by binding order.
 */
static inline bool
tx2_keep_valid(const struct tx2_keep_view *v)
{
	static const uint8_t zero[6] = { 0 };
	struct tx2_frame_port p;

	if (!v || !v->windows || !v->session || v->pending || !v->peer ||
	    (v->peer[0] & 1) || tx2_lif_bank_same_mac(v->peer, zero) ||
	    v->packet <= TX2_RINGS_ACK || v->packet >= (1ULL << 36) ||
	    !tx2_lan_ports(v->measured, v->bank, v->list, v->inventory,
	    v->epoch, v->jack, &p) || v->measured->count < 2)
		return (false);
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++)
		if (tx2_lif_bank_same_mac(v->peer, v->inventory->ports[j].mac))
			return (false);
	return (true);
}

static inline int
tx2_keep_save(struct tx2_keep *k, const struct tx2_keep_view *v, unsigned attached)
{
	if (!k || k->selected || k->remaining || k->releasing)
		return (EBUSY);
	if (!tx2_keep_valid(v) || attached != v->bank->acked)
		return (EPERM);
	k->epoch = v->epoch;
	k->packet = v->packet;
	k->jack = v->jack;
	k->windows = v->windows;
	k->session = v->session;
	k->selected = k->remaining = attached;
	k->platform = v->bank->platform;
	__builtin_memcpy(k->peer, v->peer, 6);
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++)
		__builtin_memcpy(k->mac[j], v->inventory->ports[j].mac, 6);
	return (0);
}

/* Partial release is terminal. Only completion of the same release
 * may use the remaining handles, even if all are still present.
 */
static inline bool
tx2_keep_same(const struct tx2_keep *k, const struct tx2_keep_view *v,
    unsigned attached, bool release)
{
	if (!k || !k->selected || k->remaining != attached || (attached & ~k->selected) ||
	    (k->releasing ? !release : attached != k->selected) || !tx2_keep_valid(v) ||
	    k->epoch != v->epoch || k->packet != v->packet || k->jack != v->jack ||
	    k->windows != v->windows || k->session != v->session || k->selected != v->bank->acked ||
	    !tx2_lif_bank_same_platform(&k->platform, &v->bank->platform) ||
	    !tx2_lif_bank_same_mac(k->peer, v->peer))
		return (false);
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++)
		if (!tx2_lif_bank_same_mac(k->mac[j], v->inventory->ports[j].mac))
			return (false);
	return (true);
}

struct tx2_keep_ops {
	int (*check)(void *, unsigned);
	int (*detach)(void *, unsigned);
};

/* Refuse a live VLAN or admin-up anywhere before the first teardown.
 * Recheck at each detach, recording progress only after success.
 */
static inline int
tx2_keep_release(struct tx2_keep *k, unsigned session, const struct tx2_keep_ops *ops, void *arg)
{
	int error;

	if (!k || !ops || !ops->check || !ops->detach || !session ||
	    !(k->selected & 1) || k->selected == 1 || (k->selected >> TX2_FRAME_PORTS) ||
	    !k->remaining ||
	    (k->remaining & ~k->selected) || (!k->releasing && k->remaining != k->selected))
		return (EINVAL);
	if (session != k->session)
		return (ESTALE);
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++)
		if ((k->remaining & (1U << j)) && (error = ops->check(arg, j)))
			return (error);
	k->releasing = true;
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		if (!(k->remaining & (1U << j)))
			continue;
		if ((error = ops->check(arg, j)) || (error = ops->detach(arg, j)))
			return (error);
		k->remaining &= ~(1U << j);
	}
	return (0);
}
#endif
