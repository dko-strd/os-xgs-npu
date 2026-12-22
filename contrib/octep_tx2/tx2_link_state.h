/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Single-use Port1 NetAgent experiment. The operator certifies the NPU
 * epoch and the peer independently. No sample establishes ingress.
 */
#ifndef XGS_TX2_LINK_STATE_H
#define XGS_TX2_LINK_STATE_H

#ifdef _KERNEL
#include "tx2_transport.h"
#else
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#endif
#include "tx2_open.h"
#include "tx2_lif.h"

enum tx2_p1_action {
	TX2_P1_EPOCH,
	TX2_P1_MTU,
	TX2_P1_MAC,
	TX2_P1_UP,
	TX2_P1_GETMAC,
	TX2_P1_BEFORE,
	TX2_P1_AFTER,
	TX2_P1_PEER,
	TX2_P1_TX,
	TX2_P1_STOP,
	TX2_P1_DOWN,
	TX2_P1_DONE,
	TX2_P1_FAILED
};

struct tx2_link_state {
	struct tx2_open_trace open;
	struct tx2_attr_set mac;
	struct tx2_link_scan scan;
	enum tx2_p1_action next, last;
	uint64_t target_epoch;
	uint32_t set_length;
	unsigned posted, receipts, released;
	int error;
	bool peer, matched;
};

static inline bool
tx2_p1_allowed(const struct tx2_link_state *s, enum tx2_p1_action action)
{
	if (s == NULL || s->next >= TX2_P1_DONE || action >= TX2_P1_DONE)
		return (false);
	if (action == TX2_P1_STOP)
		return (s->open.phase == TX2_OPEN_ADMIN_UP || s->open.phase == TX2_OPEN_SAW_RISE);
	return (s->next == action);
}

/* Check every tag. A disconnected optical cage already reported 10000.
 * STATE alone may reflect administrative state. Only the operator can
 * confirm that a cable was inserted and that the isolated peer saw link.
 */
static inline bool
tx2_p1_sample(const struct tx2_link_state *s, unsigned step)
{
	const struct tx2_attr_set *a;

	if (step < 1 || step > 2 || s->scan.completed < step || s->scan.stopped ||
	    s->scan.inventory != s->open.inventory || s->scan.list != s->open.list)
		return (false);
	a = &s->scan.sample[step - 1];
	if (!a->valid || !a->attempted || a->requests != 24 || a->receipts != 24 ||
	    a->released != 24 || a->completed != 24 || a->length[2] != 12 || a->length[3] != 20)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_port_attrs *p = &a->ports[i];

		if (p->fields != 2 || p->tag != tx2_ports_hypothesis[i] || p->autoneg != (i < 8))
			return (false);
		if (i != 0) {
			if (p->state != 0 || p->speed != (i < 8 ? 0U : 10000U) || p->duplex != (i >= 8))
				return (false);
		} else if (step == 1) {
			if (p->state > 1 || (p->speed != 0 && p->speed != UINT32_MAX) ||
			    (p->duplex != 0 && p->duplex != 0xff))
				return (false);
		} else if (p->state != 1 || p->duplex != 1 ||
		    (p->speed != 10 && p->speed != 100 && p->speed != 1000))
			return (false);
	}
	return (true);
}

static inline bool
tx2_p1_match(const struct tx2_link_state *s)
{
	const struct tx2_port_attrs *p = &s->mac.ports[0];

	return (tx2_link_profile(s->open.list, s->open.inventory) && s->mac.valid &&
	    s->mac.requests == 1 && s->mac.receipts == 1 && s->mac.released == 1 &&
	    s->mac.last_len == 16 && p->tag == 0x8446 && p->fields == 1 &&
	    memcmp(p->mac, s->open.mac, 6) == 0 &&
	    memcmp(p->mac, s->open.inventory->ports[0].mac, 6) == 0 &&
	    tx2_p1_sample(s, 1) && tx2_p1_sample(s, 2) && s->scan.settings_changed == 1 &&
	    (s->scan.state_changed & ~1U) == 0);
}

/*
 * The host declares an eight-byte reply but reserves room for a union.
 * Do not interpret additional bytes or accept other lengths on trust.
 * A stable held response to our own request still needs a receipt.
 */
static inline int
tx2_p1_set(struct tx2_link_state *s, enum tx2_p1_action action,
    const struct tx2_attr_ops *ops, int (*post)(void *, const uint32_t *), void *arg)
{
	uint32_t msg[8] = { 3, 0, 0x8446 }, reply[2] = { 0 }, word;
	struct tx2_open_exchange e = {
		.request = (const uint8_t *)msg, .request_len = sizeof(msg),
		.reply = (const uint8_t *)reply, .reply_len = sizeof(reply)
	};
	int error;

	if (!tx2_p1_allowed(s, action) || !tx2_link_profile(s->open.list, s->open.inventory) ||
	    memcmp(s->open.mac, s->open.inventory->ports[0].mac, 6) != 0)
		return (EPERM);
	switch (action) {
	case TX2_P1_MTU:
		if (s->open.phase != TX2_OPEN_WAIT_MTU)
			return (EPERM);
		msg[1] = 2;
		msg[4] = TX2_LIF_MTU;
		break;
	case TX2_P1_MAC:
		if (s->open.phase != TX2_OPEN_WAIT_MAC)
			return (EPERM);
		msg[1] = 3;
		memcpy(&msg[4], s->open.mac, 6);
		break;
	case TX2_P1_UP:
		if (s->open.phase != TX2_OPEN_WAIT_UP)
			return (EPERM);
		msg[4] = 1;
		break;
	case TX2_P1_TX:
		if (s->open.phase != TX2_OPEN_ADMIN_UP || !s->matched || !tx2_p1_match(s) ||
		    !tx2_link_port1(&s->scan, s->peer, false, s->peer))
			return (EPERM);
		e.isolated = e.peer_after = true;
		e.rise = &s->scan;
		msg[4] = 3;
		break;
	case TX2_P1_STOP:
		e.stopping = true;
		msg[4] = 2;
		break;
	case TX2_P1_DOWN:
		if (s->open.phase != TX2_OPEN_WAIT_DOWN)
			return (EPERM);
		e.stopping = true;
		break;
	default:
		return (EINVAL);
	}
	s->set_length = 0;
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 2 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 0 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != 0)
		return (EBUSY);
	error = post(arg, msg);
	if (error != 0)
		return (error);
	s->posted++;
	error = ops->wait(arg, 1);
	if (error != 0)
		return (error);
	if (ops->read(arg, TX2_MB_REPLY_LEN, &s->set_length))
		return (EIO);
	if (s->set_length != sizeof(reply))
		error = EMSGSIZE;
	else if (ops->read(arg, TX2_GET_REPLY, &reply[0]) ||
	    ops->read(arg, TX2_GET_REPLY + 4, &reply[1]))
		error = EIO;
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != s->set_length ||
	    ops->receipt(arg))
		return (EIO);
	s->receipts++;
	if (ops->wait(arg, 0) != 0)
		return (ETIMEDOUT);
	s->released++;
	if (error != 0)
		return (error);
	e.released = true;
	return (tx2_open_record(&s->open, &e) ? 0 : EPROTO);
}

/* Caller enforces an idle, translated PF before and after each action. */
static inline int
tx2_p1_run(struct tx2_link_state *s, enum tx2_p1_action action, unsigned value,
    const struct tx2_nwa_init *list, const struct tx2_attr_set *attrs,
    const struct tx2_attr_ops *ops, int (*post)(void *, const uint32_t *), void *arg)
{
	struct tx2_port_attrs *mac;
	int error;

	if (!tx2_p1_allowed(s, action) || value == 0 || (action != TX2_P1_EPOCH && value != 1))
		return (EINVAL);
	s->last = action;
	if (action == TX2_P1_EPOCH) {
		if (!tx2_open_begin(&s->open, list, attrs))
			return (EPROTO);
		s->target_epoch = value;
	} else if (s->target_epoch == 0 || list != s->open.list || attrs != s->open.inventory ||
	    !tx2_link_profile(list, attrs))
		return (EPERM);
	else if (action == TX2_P1_GETMAC) {
		mac = &s->mac.ports[0];
		mac->tag = 0x8446;
		error = tx2_get_one(&s->mac, mac, TX2_GET_MAC, ops, arg);
		if (error != 0)
			return (error);
		if (s->mac.last_len != 16 || memcmp(mac->mac, s->open.mac, 6) != 0)
			return (EPROTO);
		s->mac.completed = 1;
		s->mac.valid = true;
	} else if (action == TX2_P1_BEFORE || action == TX2_P1_AFTER) {
		error = tx2_link_once(&s->scan, action == TX2_P1_BEFORE ? 1 : 2, list, attrs, ops, arg);
		if (error != 0)
			return (error);
		if (action == TX2_P1_AFTER)
			s->matched = tx2_p1_match(s);
		/* A valid but inconclusive sample may only lead to a manual stop. */
		if ((action == TX2_P1_BEFORE && !tx2_p1_sample(s, 1)) ||
		    (action == TX2_P1_AFTER && !s->matched)) {
			s->next = TX2_P1_STOP;
			return (ENOLINK);
		}
	} else if (action == TX2_P1_PEER) {
		if (!s->matched || !tx2_p1_match(s))
			return (ENOLINK);
		s->peer = true;
	} else {
		error = tx2_p1_set(s, action, ops, post, arg);
		if (error != 0)
			return (error);
	}
	s->next = action + 1;
	return (0);
}

static inline int
tx2_p1_finish(struct tx2_link_state *s, int error)
{
	s->error = error;
	if (error != 0 && !(error == ENOLINK && s->next == TX2_P1_STOP &&
	    s->open.phase == TX2_OPEN_ADMIN_UP))
		s->next = TX2_P1_FAILED;
	return (error);
}

/* The four SETs on the successful path all require their own release. */
static inline int
tx2_p1_proof(const struct tx2_link_state *s, struct tx2_lif_evidence *out)
{
	if (out == NULL)
		return (EINVAL);
	*out = (struct tx2_lif_evidence){ 0 };
	if (s == NULL || s->next != TX2_P1_STOP || s->open.phase != TX2_OPEN_SAW_RISE ||
	    s->error != 0 || !s->peer || !s->matched || s->target_epoch == 0 ||
	    s->posted != 4 || s->receipts != 4 || s->released != 4 || !tx2_p1_match(s))
		return (EPERM);
	*out = (struct tx2_lif_evidence){
		.target_epoch = s->target_epoch, .jack = 1, .tag = s->mac.ports[0].tag,
		.up_before = 0, .up_after = 1, .fresh_target = 1, .exclusive_first_writer = 1,
		.isolated_link = 1, .unique_mac = 1
	};
	memcpy(out->mac, s->open.mac, sizeof(out->mac));
	if (!tx2_lif_evidence_valid(out)) {
		*out = (struct tx2_lif_evidence){ 0 };
		return (EPERM);
	}
	return (0);
}

#ifdef _KERNEL
/* Only the two correlated reads may precede a Port1 decision. */
static inline int
tx2_p1_guard(struct tx2_softc *sc, unsigned completed)
{
	const struct tx2_rpc *rpc = sc->lab.rpc;
	struct tx2_transport *t = sc->lab.transport;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (rpc == NULL || t == NULL || !t->configured || rpc != &t->rpc ||
	    rpc->phase != TX2_RPC_READY || rpc->completed != completed ||
	    (completed != 2 && completed != 4) || rpc->cmd != TX2_LIF_READ ||
	    rpc->iface != tx2_lif_ids[0] || rpc->rc != 0 || rpc->reply_len != TX2_LIF_ENTRY_BYTES ||
	    !tx2_lif_platform_valid(&rpc->platform) || tx2_hold(sc, 1) ||
	    tx2_transport_snapshot(sc, false) || tx2_transport_map(sc) ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 1, completed, completed))
		return (EBUSY);
	if (completed == 2) {
		if (rpc->plan.phase != TX2_LIF_UNUSED)
			return (EBUSY);
		for (unsigned i = 0; i < sizeof(rpc->readback); i++)
			if (rpc->readback[i] != 0)
				return (EBUSY);
	} else if (rpc->plan.phase != TX2_LIF_WAIT_READBACK)
		return (EBUSY);
	return (0);
}

/* Called under the same PF lock before #3 or #5, with bus mastering off.
 * No NetAgent command, no claim of packet delivery, no persistent grant.
 */
static inline int
tx2_link_evidence(struct tx2_softc *sc, struct tx2_lif_evidence *out)
{
	struct tx2_link_state *s = sc->lab.link;
	unsigned completed;
	int error;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (out == NULL)
		return (EINVAL);
	*out = (struct tx2_lif_evidence){ 0 };
	if (s == NULL || sc->lab.rpc == NULL || s->open.list != sc->lab.ports ||
	    s->open.inventory != sc->lab.attrs)
		return (EPERM);
	completed = sc->lab.rpc->completed;
	error = tx2_p1_guard(sc, completed);
	if (error == 0)
		error = tx2_p1_proof(s, out);
	if (error == 0)
		error = tx2_p1_guard(sc, completed);
	if (error != 0) {
		*out = (struct tx2_lif_evidence){ 0 };
		s->error = error;
		s->next = TX2_P1_FAILED;
	}
	return (error);
}
#endif

#endif
