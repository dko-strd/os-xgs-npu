/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Offline checker for the Port1 candidate. Consume bounded copies of
 * completed exchanges. No command construction, transport or TX grant.
 */
#ifndef XGS_TX2_OPEN_H
#define XGS_TX2_OPEN_H

#include "tx2_link.h"

/*
 * SFOS 22.0.3 MR-3 mv_pport.ko .text 0x2bf6-0x2c8c calls MTU, MAC
 * and STATE(1) in order. The link worker passes 3 after carrier-on
 * (0x8b4-0x8dc), 2 before carrier-off (0x7d4-0x7de). Stop passes 2
 * then 0 (0x2322-0x2359). The shipped mv_nwa_host.ko stores the low
 * byte unchanged at 0x677 despite the boolean source declaration.
 * The worker ignores both return codes. Target semantics remain open.
 */
enum tx2_open_phase {
	TX2_OPEN_UNUSED,
	TX2_OPEN_WAIT_MTU,
	TX2_OPEN_WAIT_MAC,
	TX2_OPEN_WAIT_UP,
	TX2_OPEN_ADMIN_UP,
	TX2_OPEN_SAW_RISE,
	TX2_OPEN_SAW_FALL,
	TX2_OPEN_WAIT_DOWN,
	TX2_OPEN_ADMIN_DOWN,
	TX2_OPEN_REJECTED
};

struct tx2_open_trace {
	enum tx2_open_phase phase;
	const struct tx2_nwa_init *list;
	const struct tx2_attr_set *inventory;
	uint8_t mac[6];
};

struct tx2_open_exchange {
	const uint8_t *request, *reply;
	size_t request_len, reply_len;
	bool released, stopping;
	/* Only link events carry independent observations at the peer. */
	bool isolated, peer_before, peer_after;
	const struct tx2_link_scan *rise;
};

static inline bool
tx2_open_begin(struct tx2_open_trace *t, const struct tx2_nwa_init *list,
    const struct tx2_attr_set *inventory)
{
	if (t == NULL || t->phase != TX2_OPEN_UNUSED)
		return (false);
	t->phase = TX2_OPEN_REJECTED;
	if (!tx2_link_profile(list, inventory))
		return (false);
	t->list = list;
	t->inventory = inventory;
	for (unsigned i = 0; i < 6; i++)
		t->mac[i] = inventory->ports[0].mac[i];
	t->phase = TX2_OPEN_WAIT_MTU;
	return (true);
}

/*
 * One isolated open/close cycle, at most one rising and falling edge.
 * The eight-byte common reply is the host ABI (mv_nwa_host.h:310-313,
 * 327-329). Its actual TX2 wire length has not been measured. A timeout,
 * failed release or unexpected exchange terminates the trace.
 */
static inline bool
tx2_open_record(struct tx2_open_trace *t, const struct tx2_open_exchange *e)
{
	enum tx2_open_phase phase;
	const uint8_t *q;
	uint32_t attr, value;
	bool edge;

	if (t == NULL)
		return (false);
	phase = t->phase;
	t->phase = TX2_OPEN_REJECTED;
	if (e == NULL || !e->released || e->request == NULL || e->request_len != 32 ||
	    e->reply == NULL || e->reply_len != 8 || tx2_nwa_le32(e->reply) != TX2_NWA_ACK ||
	    tx2_nwa_le32(e->reply + 4) != 0 || !tx2_link_profile(t->list, t->inventory))
		return (false);
	q = e->request;
	if (tx2_nwa_le32(q) != 3 || tx2_nwa_le32(q + 8) != 0x8446 || tx2_nwa_le32(q + 12) != 0)
		return (false);
	attr = tx2_nwa_le32(q + 4);
	value = tx2_nwa_le32(q + 16);
	for (unsigned i = 0; i < 6; i++)
		if (t->inventory->ports[0].mac[i] != t->mac[i] || (attr == 3 && q[16 + i] != t->mac[i]))
			return (false);
	for (unsigned i = attr == 3 ? 22 : 20; i < 32; i++)
		if (q[i] != 0)
			return (false);
	edge = e->isolated || e->peer_before || e->peer_after || e->rise != NULL;
	if (phase == TX2_OPEN_WAIT_MTU && !edge && !e->stopping && attr == 2 && value == 1500)
		t->phase = TX2_OPEN_WAIT_MAC;
	else if (phase == TX2_OPEN_WAIT_MAC && !edge && !e->stopping && attr == 3)
		t->phase = TX2_OPEN_WAIT_UP;
	else if (attr != 0)
		return (false);
	else if (phase == TX2_OPEN_WAIT_UP && !edge && !e->stopping && value == 1)
		t->phase = TX2_OPEN_ADMIN_UP;
	else if (phase == TX2_OPEN_ADMIN_UP && !e->stopping && value == 3 &&
	    tx2_link_port1(e->rise, e->isolated, e->peer_before, e->peer_after) &&
	    e->rise->list == t->list && e->rise->inventory == t->inventory)
		t->phase = TX2_OPEN_SAW_RISE;
	else if (phase == TX2_OPEN_SAW_RISE && !e->stopping && value == 2 && e->rise == NULL &&
	    e->isolated && e->peer_before && !e->peer_after)
		t->phase = TX2_OPEN_SAW_FALL;
	else if ((phase == TX2_OPEN_ADMIN_UP || phase == TX2_OPEN_SAW_RISE ||
	    phase == TX2_OPEN_SAW_FALL) && !edge && e->stopping && value == 2)
		t->phase = TX2_OPEN_WAIT_DOWN;
	else if (phase == TX2_OPEN_WAIT_DOWN && !edge && e->stopping && value == 0)
		t->phase = TX2_OPEN_ADMIN_DOWN;
	return (t->phase != TX2_OPEN_REJECTED);
}

#endif
