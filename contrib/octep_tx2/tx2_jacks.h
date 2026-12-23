/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1. One isolated NetAgent open after the Port1 handover.
 * The owner retains one zeroed context per new jack and holds the PF
 * lock throughout each action. No RPC, DMA or packet binding here.
 */
#ifndef XGS_TX2_JACKS_H
#define XGS_TX2_JACKS_H

#ifndef _KERNEL
#include <stdbool.h>
#endif
#include "tx2_lif_bank.h"
#include "tx2_link.h"

enum tx2_jack_action {
	TX2_JACK_UNUSED,
	TX2_JACK_MTU,
	TX2_JACK_MAC,
	TX2_JACK_UP,
	TX2_JACK_GETMAC,
	TX2_JACK_BEFORE,
	TX2_JACK_AFTER,
	TX2_JACK_PEER,
	TX2_JACK_TX,
	TX2_JACK_DONE,
	TX2_JACK_FAILED
};

/* The operator attests continuing exclusive ownership from the initial
 * empty boot. Only previous may have a cable when opening the new jack.
 * Zero means all empty. Jack numbers 9..12 refer to F1..F4.
 */
struct tx2_jacks_target {
	const struct tx2_nwa_init *list;
	const struct tx2_attr_set *inventory;
	const struct tx2_lif_bank *bank;
	uint64_t epoch;
	unsigned jack, previous;
	bool isolated;
};

struct tx2_jacks {
	struct tx2_jacks_target target;
	struct tx2_lif_platform platform;
	struct tx2_attr_set mac;
	struct tx2_link_scan scan;
	enum tx2_jack_action next, last;
	uint16_t acked, before, after;
	uint8_t address[TX2_FRAME_PORTS][6];
	unsigned moved, peer_speed, posted, receipts, released;
	uint32_t set_length, set_ack, set_status;
	int error;
};

static inline int
tx2_jacks_fail(struct tx2_jacks *s, int error)
{
	if (s == NULL)
		return (EINVAL);
	s->next = TX2_JACK_FAILED;
	s->error = error != 0 ? error : EIO;
	return (s->error);
}

/* Keep the original inventory and all prior accepted bindings pinned.
 * The bank may advance only when the owner rechecks a completed proof
 * during that same jack's four RPCs.
 */
static inline bool
tx2_jacks_identity(const struct tx2_jacks *s, const struct tx2_jacks_target *t)
{
	const struct tx2_lif_bank *b;
	unsigned count = 0, step = 0;

	if (s == NULL || t == NULL || t->bank == NULL || !t->isolated || !s->target.isolated ||
	    !t->epoch || t->jack < 2 || t->jack > TX2_FRAME_PORTS ||
	    t->previous > TX2_FRAME_PORTS || t->jack == t->previous ||
	    t->list != s->target.list || t->inventory != s->target.inventory ||
	    t->bank != s->target.bank || t->epoch != s->target.epoch ||
	    t->jack != s->target.jack || t->previous != s->target.previous ||
	    !tx2_link_profile(t->list, t->inventory))
		return (false);
	b = t->bank;
	if (b->target_epoch != t->epoch || !tx2_lif_platform_valid(&b->platform) ||
	    !tx2_lif_bank_same_platform(&b->platform, &s->platform) ||
	    b->acked != s->acked || !(b->acked & 1) || (b->acked >> TX2_FRAME_PORTS) ||
	    (b->acked & (1U << (t->jack - 1))) ||
	    (t->previous && !(b->acked & (1U << (t->previous - 1)))))
		return (false);
	if (b->phase == TX2_LIF_BANK_PENDING && s->next == TX2_JACK_DONE) {
		const struct tx2_lif_evidence *e = &b->plan.port;

		if (b->plan.phase < TX2_LIF_WAIT_EMPTY || b->plan.phase > TX2_LIF_WAIT_PPORT ||
		    !tx2_lif_bank_same_platform(&b->platform, &b->plan.platform) ||
		    !tx2_lif_evidence_valid(e) || e->jack != t->jack || e->target_epoch != t->epoch ||
		    !tx2_lif_bank_same_mac(e->mac, s->address[t->jack - 1]))
			return (false);
		step = b->plan.phase - TX2_LIF_WAIT_EMPTY;
	} else if (b->phase != TX2_LIF_BANK_READY || b->plan.phase != TX2_LIF_UNUSED)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_lif_evidence *p = &b->ports[i];

		if (!tx2_lif_bank_same_mac(s->address[i], t->inventory->ports[i].mac))
			return (false);
		if (b->acked & (1U << i)) {
			if (!tx2_lif_evidence_valid(p) || p->target_epoch != t->epoch ||
			    p->jack != i + 1 || !tx2_lif_bank_same_mac(s->address[i], p->mac))
				return (false);
			count++;
		} else if (p->jack || p->target_epoch)
			return (false);
	}
	return (b->completed == 1 + 4 * count + step);
}

static inline int
tx2_jacks_begin(struct tx2_jacks *s, const struct tx2_jacks_target *t)
{
	if (s == NULL || t == NULL)
		return (EINVAL);
	if (s->next != TX2_JACK_UNUSED || s->target.epoch || s->last || s->error ||
	    s->posted || s->receipts || s->released || s->mac.attempted || s->scan.attempted)
		return (EALREADY);
	if (t->bank == NULL || t->inventory == NULL)
		return (tx2_jacks_fail(s, EINVAL));
	s->target = *t;
	s->platform = t->bank->platform;
	s->acked = t->bank->acked;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		for (unsigned j = 0; j < 6; j++)
			s->address[i][j] = t->inventory->ports[i].mac[j];
	if (!tx2_jacks_identity(s, t))
		return (tx2_jacks_fail(s, EPERM));
	s->next = TX2_JACK_MTU;
	return (0);
}

/* xgs-bsp/data/AMDA0203-0002R00.txt and R05 give the copper ceilings.
 * An empty optical cage reported 10000/full. Accept either autoneg bit
 * and retain the actual settings. A 1G optic is a test candidate only.
 */
static inline bool
tx2_jacks_settings(const struct tx2_port_attrs *p, unsigned slot)
{
	if (p == NULL || slot >= TX2_FRAME_PORTS || p->fields != 2 ||
	    p->tag != tx2_ports_hypothesis[slot] || p->state > 1 ||
	    p->autoneg > 1 || (slot < 8 && !p->autoneg))
		return (false);
	if (!p->state && (p->speed == 0 || p->speed == UINT32_MAX))
		return (p->duplex == 0 || p->duplex == 0xff);
	if (p->duplex != 1)
		return (false);
	if (slot >= 8)
		return (p->speed == 1000 || p->speed == 10000);
	/* Port1 retained its negotiated 1000/full after unplug. Only
	 * STATE indicates carrier. Preserve the raw settings for comparison.
	 */
	if (!p->state)
		return (p->speed == 1000);
	return (p->speed == 10 || p->speed == 100 ||
	    p->speed == 1000 || (slot >= 4 && p->speed == 2500));
}

/* STATE must agree with the cable observations on every jack. A change
 * in settings alone cannot establish carrier. Reject unrelated changes.
 */
static inline bool
tx2_jacks_sample(const struct tx2_jacks *s, unsigned step)
{
	const struct tx2_link_scan *scan = &s->scan;
	const struct tx2_attr_set *a;
	unsigned previous = s->target.previous, up = 0, changed = 0;

	if (step < 1 || step > 2 || previous > TX2_FRAME_PORTS ||
	    s->target.jack < 2 || s->target.jack > TX2_FRAME_PORTS)
		return (false);
	a = &scan->sample[step - 1];
	if (!scan->attempted || scan->stopped || scan->completed < step ||
	    scan->list != s->target.list || scan->inventory != s->target.inventory ||
	    !a->valid || !a->attempted || a->completed != 24 || a->requests != 24 ||
	    a->receipts != 24 || a->released != 24 || a->length[2] != 12 || a->length[3] != 20)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_port_attrs *p = &a->ports[i], *q = &scan->sample[0].ports[i];

		if (!tx2_jacks_settings(p, i))
			return (false);
		/* Only a previously acknowledged jack may retain settings.
		 * A falling edge must retain the actual preceding negotiation.
		 */
		if (i < 8 && !p->state && p->speed == 1000 &&
		    (!(s->acked & (1U << i)) || q->speed != p->speed ||
		    q->duplex != p->duplex || q->autoneg != p->autoneg))
			return (false);
		up |= (unsigned)p->state << i;
		if (p->speed != q->speed || p->duplex != q->duplex || p->autoneg != q->autoneg)
			changed |= 1U << i;
	}
	if (step == 1)
		return (up == s->before && up == (previous == 0 ? 0U : 1U << (previous - 1)));
	return (up == s->after && up == (1U << (s->target.jack - 1)) &&
	    scan->state_changed == (s->before | up) && scan->settings_changed == changed &&
	    (changed & ~scan->state_changed) == 0);
}

static inline bool
tx2_jacks_progress(const struct tx2_jacks *s)
{
	const struct tx2_attr_set *m = &s->mac;
	unsigned slot = s->target.jack - 1;
	unsigned sets = s->last <= TX2_JACK_UP ? (unsigned)s->last : 3U + (s->last == TX2_JACK_TX);
	unsigned scans = (s->last >= TX2_JACK_BEFORE) + (s->last >= TX2_JACK_AFTER);

	if (slot >= TX2_FRAME_PORTS || s->error || (unsigned)s->last > TX2_JACK_TX ||
	    s->next != s->last + 1 || s->posted != sets || s->receipts != sets ||
	    s->released != sets || (sets && (s->set_length != 8 || s->set_ack != TX2_NWA_ACK ||
	    s->set_status)) || s->scan.completed != scans || s->scan.stopped)
		return (false);
	if (s->last >= TX2_JACK_GETMAC && (!m->attempted || !m->valid || m->requests != 1 ||
	    m->receipts != 1 || m->released != 1 || m->completed != 1 || m->last_len != 16 ||
	    m->last_ack != TX2_NWA_ACK || m->last_status || m->last_attr != TX2_GET_MAC ||
	    m->last_tag != tx2_ports_hypothesis[slot] || m->ports[slot].fields != 1 ||
	    m->ports[slot].tag != m->last_tag || !tx2_lif_bank_same_mac(m->ports[slot].mac, s->address[slot])))
		return (false);
	return ((!scans || tx2_jacks_sample(s, 1)) && (scans < 2 ||
	    (s->moved == s->target.jack && tx2_jacks_sample(s, 2))) &&
	    (s->last < TX2_JACK_PEER || s->peer_speed == s->scan.sample[1].ports[slot].speed));
}

static inline bool
tx2_jacks_idle(const struct tx2_attr_ops *ops, void *arg)
{
	uint32_t word;

	return (!ops->check(arg) && !ops->read(arg, TX2_MB_TURN, &word) && word == 2 &&
	    !ops->read(arg, TX2_MB_STATUS, &word) && !word &&
	    !ops->read(arg, TX2_MB_REPLY_LEN, &word) && !word);
}

/*
 * Use tx2_get_ops and tx2_post_attr with TX2_DATA. Their ownership
 * checks require the original command before posting and permit the
 * measured switch translation only on receipt. Direct SFP tags must
 * remain unchanged. The caller checks PF, queue and RPC quiescence on
 * both sides of each action and calls tx2_jacks_fail on any guard loss.
 *
 * BEFORE confirms the original cable position. AFTER requires the new
 * jack number as an operator assertion that only this jack is cabled.
 * PEER supplies the independently observed full-duplex Mbit/s after
 * the isolated peer was seen down then up. All other values must be 1.
 */
static inline int
tx2_jacks_run(struct tx2_jacks *s, const struct tx2_jacks_target *t, enum tx2_jack_action action,
    unsigned value, const struct tx2_attr_ops *ops, int (*post)(void *, const uint32_t *), void *arg)
{
	uint32_t msg[8] = { 3 }, word;
	unsigned slot, step, up = 0;
	int error;

	if (s == NULL || action < TX2_JACK_MTU || action > TX2_JACK_TX)
		return (EINVAL);
	if (s->next != action)
		return (EBUSY);
	if (!tx2_jacks_identity(s, t) || !tx2_jacks_progress(s))
		return (tx2_jacks_fail(s, EPERM));
	if (ops == NULL || !ops->check || !ops->read || !ops->send || !ops->wait ||
	    !ops->receipt || !post || !value ||
	    (action == TX2_JACK_AFTER ? value != t->jack : action != TX2_JACK_PEER && value != 1))
		return (tx2_jacks_fail(s, EINVAL));
	slot = t->jack - 1;
	s->last = action;
	s->next = TX2_JACK_FAILED;
	if (!tx2_jacks_idle(ops, arg))
		return (tx2_jacks_fail(s, EBUSY));
	msg[2] = tx2_ports_hypothesis[slot];
	/* Build 576 mv_pport.ko 0x2bf6-0x2c8c, 0x8b4-0x8dc. */
	switch (action) {
	case TX2_JACK_MTU:
		msg[1] = 2;
		msg[4] = TX2_LIF_MTU;
		break;
	case TX2_JACK_MAC:
		msg[1] = 3;
		for (unsigned i = 0; i < 6; i++)
			msg[4 + i / 4] |= (uint32_t)s->address[slot][i] << (8 * (i % 4));
		break;
	case TX2_JACK_UP:
		msg[4] = 1;
		break;
	case TX2_JACK_GETMAC:
		s->mac.ports[slot].tag = msg[2];
		error = tx2_get_one(&s->mac, &s->mac.ports[slot], TX2_GET_MAC, ops, arg);
		if (error)
			return (tx2_jacks_fail(s, error));
		if (s->mac.last_len != 16 || !tx2_lif_bank_same_mac(s->address[slot], s->mac.ports[slot].mac))
			return (tx2_jacks_fail(s, EPROTO));
		s->mac.completed = 1;
		s->mac.valid = true;
		goto check;
	case TX2_JACK_BEFORE:
	case TX2_JACK_AFTER:
		step = action == TX2_JACK_BEFORE ? 1 : 2;
		error = tx2_link_once(&s->scan, step, t->list, t->inventory, ops, arg);
		if (error)
			return (tx2_jacks_fail(s, error));
		if (step == 2)
			s->moved = value;
		for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
			if (s->scan.sample[step - 1].ports[i].state)
				up |= 1U << i;
		if (step == 1)
			s->before = up;
		else
			s->after = up;
		goto check;
	case TX2_JACK_PEER:
		s->peer_speed = value;
		goto check;
	case TX2_JACK_TX:
		msg[4] = 3;
		break;
	default:
		return (tx2_jacks_fail(s, EINVAL));
	}
	s->set_length = s->set_ack = s->set_status = 0;
	if ((error = post(arg, msg)))
		return (tx2_jacks_fail(s, error));
	s->posted++;
	if ((error = ops->wait(arg, 1)))
		return (tx2_jacks_fail(s, error));
	if (ops->check(arg) || ops->read(arg, TX2_MB_REPLY_LEN, &s->set_length) ||
	    s->set_length != 8 || ops->read(arg, TX2_GET_REPLY, &s->set_ack) ||
	    s->set_ack != TX2_NWA_ACK || ops->read(arg, TX2_GET_REPLY + 4, &s->set_status) ||
	    ops->read(arg, TX2_MB_TURN, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != s->set_length ||
	    ops->read(arg, TX2_GET_REPLY, &word) || word != s->set_ack ||
	    ops->read(arg, TX2_GET_REPLY + 4, &word) || word != s->set_status)
		return (tx2_jacks_fail(s, EPROTO));
	if ((error = ops->receipt(arg)))
		return (tx2_jacks_fail(s, error));
	s->receipts++;
	if ((error = ops->wait(arg, 0)))
		return (tx2_jacks_fail(s, error));
	s->released++;
check:
	if (!tx2_jacks_idle(ops, arg) || !tx2_jacks_identity(s, t))
		return (tx2_jacks_fail(s, EIO));
	s->next = action + 1;
	if (!tx2_jacks_progress(s))
		return (tx2_jacks_fail(s, action >= TX2_JACK_BEFORE && action <= TX2_JACK_PEER ?
		    ENOLINK : EPROTO));
	return (0);
}

/* Only the newly isolated rising edge enters the LIF plan. Both full
 * snapshots remain in s. A falling edge must be the one declared,
 * previously acknowledged jack. Packet identity still needs ingress.
 */
static inline int
tx2_jacks_proof(const struct tx2_jacks *s, const struct tx2_jacks_target *t,
    struct tx2_lif_evidence *out)
{
	unsigned slot;

	if (out == NULL || tx2_lif_bank_overlap(out, sizeof(*out), s, sizeof(*s)) ||
	    tx2_lif_bank_overlap(out, sizeof(*out), t, sizeof(*t)) ||
	    (t && (tx2_lif_bank_overlap(out, sizeof(*out), t->bank, sizeof(*t->bank)) ||
	    tx2_lif_bank_overlap(out, sizeof(*out), t->list, sizeof(*t->list)) ||
	    tx2_lif_bank_overlap(out, sizeof(*out), t->inventory, sizeof(*t->inventory)))))
		return (EINVAL);
	*out = (struct tx2_lif_evidence){ 0 };
	if (s == NULL || s->next != TX2_JACK_DONE || !tx2_jacks_identity(s, t) || !tx2_jacks_progress(s))
		return (EPERM);
	slot = t->jack - 1;
	*out = (struct tx2_lif_evidence){
		.target_epoch = t->epoch, .jack = t->jack, .tag = s->mac.ports[slot].tag,
		.up_before = s->before & (1U << slot), .up_after = s->after, .fresh_target = 1,
		.exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
	};
	for (unsigned i = 0; i < 6; i++)
		out->mac[i] = s->address[slot][i];
	if (!tx2_lif_evidence_valid(out)) {
		*out = (struct tx2_lif_evidence){ 0 };
		return (EPERM);
	}
	return (0);
}

#endif
