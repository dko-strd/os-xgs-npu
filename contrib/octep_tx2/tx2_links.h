/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 carrier for measured jacks sharing one NetAgent mailbox.
 * The owner serializes all access. Every GET includes a request and
 * receipt. No SET, LIF, packet authorization or implicit port binding.
 */
#ifndef XGS_TX2_LINKS_H
#define XGS_TX2_LINKS_H

#include "tx2_lan_ports.h"

/* All masks use bit (jack - 1). The selection is fixed for this session
 * and can be a subset of the measured bindings. The isolated cable test
 * allows at most one observed carrier across the selected jacks.
 */
struct tx2_links_target {
	const struct tx2_port_bindings *measured;
	const struct tx2_lif_bank *bank;
	const struct tx2_nwa_init *list;
	const struct tx2_attr_set *inventory;
	uint64_t epoch, session;
	unsigned selected;
	bool exclusive;
};

struct tx2_links_admin {
	unsigned up, generation[TX2_FRAME_PORTS];
};

enum tx2_links_phase {
	TX2_LINKS_UNUSED, TX2_LINKS_WAIT, TX2_LINKS_SCAN, TX2_LINKS_BUSY,
	TX2_LINKS_FAILED, TX2_LINKS_STOPPED
};

struct tx2_links {
	struct tx2_links_target target;
	struct tx2_port_bindings binding;
	struct tx2_lif_platform platform;
	uint8_t mac[TX2_FRAME_PORTS][6];
	struct tx2_links_admin stable;
	struct tx2_attr_set sample;
	const struct tx2_attr_ops *ops;
	void *arg;
	uint64_t (*clock)(void *);
	uint64_t token, next_us, until_us, last_us, scan_us, budget_us, confirmed_us;
	uint64_t calls, limit, scans, discarded;
	enum tx2_links_phase phase;
	unsigned gets, seen, up, speed[TX2_FRAME_PORTS];
	bool ambiguous;
	int error;
};

static inline void
tx2_links_revoke(struct tx2_links *s, unsigned mask)
{
	s->up &= ~mask;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (mask & (1U << i))
			s->speed[i] = 0;
}

/* Stop under the same lock, including between any two GETs. The owner
 * must still finish or quarantine the one request already in flight.
 */
static inline void
tx2_links_stop(struct tx2_links *s)
{
	if (s) {
		tx2_links_revoke(s, ~0U);
		if (s->phase != TX2_LINKS_FAILED)
			s->phase = TX2_LINKS_STOPPED;
	}
}

static inline int
tx2_links_fail(struct tx2_links *s, int error)
{
	if (!s)
		return (EINVAL);
	if (s->phase == TX2_LINKS_STOPPED)
		return (ECANCELED);
	if (s->phase != TX2_LINKS_FAILED) {
		tx2_links_revoke(s, ~0U);
		s->phase = TX2_LINKS_FAILED;
		s->error = !error || error == EAGAIN || error == EINPROGRESS ||
		    error == ENETDOWN || error == ENOLINK ? EIO : error;
	}
	return (s->error);
}

/* tx2_lan_ports checks the entire measured set against the bank and
 * inventory. Port1 is always its first required proof, even if deselected.
 */
static inline bool
tx2_links_identity(const struct tx2_links *s, const struct tx2_links_target *t)
{
	const struct tx2_links_target *saved = &s->target;
	struct tx2_frame_port first;

	if (!t || !t->session || !t->selected || t->session != saved->session ||
	    t->epoch != saved->epoch || t->selected != saved->selected ||
	    t->exclusive != saved->exclusive || t->measured != saved->measured ||
	    t->bank != saved->bank || t->list != saved->list || t->inventory != saved->inventory ||
	    !tx2_lan_ports(t->measured, t->bank, t->list, t->inventory, t->epoch, 1, &first) ||
	    (t->selected & ~t->bank->acked) || t->measured->count != s->binding.count ||
	    !tx2_lif_bank_same_platform(&t->bank->platform, &s->platform))
		return (false);
	for (unsigned i = 0; i < s->binding.count; i++)
		if (t->measured->ports[i].jack != s->binding.ports[i].jack ||
		    t->measured->ports[i].tag != s->binding.ports[i].tag)
			return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (!tx2_lif_bank_same_mac(t->inventory->ports[i].mac, s->mac[i]))
			return (false);
	return (true);
}

/* Start once with a zeroed controller. Keep all input records immutable
 * and separate from the controller. No link is inherited from inventory.
 * Keep the single-port interleaving allowance plus 50 ms for each extra
 * settings GET. A twelve-port scan therefore has at most 1550 ms.
 */
static inline int
tx2_links_begin(struct tx2_links *s, const struct tx2_links_target *t,
    uint64_t now_us, uint64_t until_us)
{
	if (!s)
		return (EINVAL);
	if (s->phase != TX2_LINKS_UNUSED || s->token || s->target.session ||
	    s->calls || s->scans || s->discarded || s->up || s->sample.attempted)
		return (tx2_links_fail(s, EALREADY));
	if (!t || !t->measured || !t->bank || !t->inventory || !t->list || until_us <= now_us)
		return (tx2_links_fail(s, EINVAL));
	s->target = *t;
	s->binding = *t->measured;
	s->platform = t->bank->platform;
	s->gets = TX2_FRAME_PORTS;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		for (unsigned j = 0; j < 6; j++)
			s->mac[i][j] = t->inventory->ports[i].mac[j];
		s->gets += !!(t->selected & (1U << i));
	}
	if (!tx2_links_identity(s, t))
		return (tx2_links_fail(s, EPERM));
	s->budget_us = TX2_CARRIER_SCAN_US + (s->gets - TX2_CARRIER_GETS) * TX2_CARRIER_GET_US;
	if (until_us - now_us < s->budget_us)
		return (tx2_links_fail(s, EINVAL));
	s->next_us = s->last_us = now_us;
	s->until_us = until_us;
	s->limit = (1 + (until_us - now_us - 1) / TX2_CARRIER_PAUSE_US) * s->gets;
	s->token = 1;
	s->phase = TX2_LINKS_WAIT;
	return (0);
}

/* First all STATEs, then KSETTINGS in jack order, even for an empty
 * selected cage. Use only these two GETs, independent of binding order.
 */
static inline unsigned
tx2_links_slot(const struct tx2_links *s)
{
	unsigned n = s->sample.completed;

	if (n < TX2_FRAME_PORTS)
		return (n);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if ((s->target.selected & (1U << i)) && n-- == TX2_FRAME_PORTS)
			return (i);
	return (TX2_FRAME_PORTS);
}

/* The bus adapter checks this in its send callback before posting. */
static inline bool
tx2_links_request(const struct tx2_links *s, uint16_t tag, unsigned attr)
{
	unsigned i;

	if (!s || s->phase != TX2_LINKS_BUSY || s->sample.completed >= s->gets ||
	    !s->sample.attempted || s->sample.valid || s->sample.last_tag != tag ||
	    s->sample.last_attr != attr || !tx2_links_identity(s, &s->target) ||
	    s->sample.requests != s->sample.completed + 1 ||
	    s->sample.receipts != s->sample.completed || s->sample.released != s->sample.completed)
		return (false);
	i = tx2_links_slot(s);
	return (i < TX2_FRAME_PORTS && tag == tx2_ports_hypothesis[i] &&
	    attr == (s->sample.completed < TX2_FRAME_PORTS ? TX2_GET_STATE : TX2_GET_KSETTINGS));
}

/* The caller takes a fresh admin snapshot after each GET and checks
 * before using a link. A partial scan can revoke an old result, never
 * create one. Age the last complete observation from its first STATE.
 */
static inline unsigned
tx2_links_speed(const struct tx2_links *s, unsigned jack,
    const struct tx2_links_admin *admin, uint64_t now_us)
{
	unsigned i = jack - 1;

	if (!s || !admin || i >= TX2_FRAME_PORTS ||
	    (s->phase != TX2_LINKS_WAIT && s->phase != TX2_LINKS_SCAN) ||
	    (admin->up & ~s->target.selected) || !(s->up & admin->up & (1U << i)) ||
	    admin->generation[i] != s->stable.generation[i] || !s->scans ||
	    now_us < s->last_us || now_us >= s->until_us ||
	    now_us - s->confirmed_us >= s->budget_us + TX2_CARRIER_PAUSE_US ||
	    (s->phase == TX2_LINKS_SCAN && now_us - s->scan_us >= s->budget_us) ||
	    !tx2_links_identity(s, &s->target))
		return (0);
	return (s->speed[i]);
}

/* A down/up edge, even if only visible as a generation change, excludes
 * this jack for the rest of the scan. Other jacks keep their own results.
 */
static inline void
tx2_links_prune(struct tx2_links *s, const struct tx2_links_admin *admin)
{
	s->stable.up &= admin->up;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (s->stable.generation[i] != admin->generation[i])
			s->stable.up &= ~(1U << i);
	tx2_links_revoke(s, s->up & ~s->stable.up);
}

static inline int
tx2_links_observe(struct tx2_links *s, unsigned i, unsigned attr)
{
	struct tx2_port_attrs p = s->sample.ports[i];
	unsigned bit = 1U << i;

	if (p.state > 1 || p.tag != tx2_ports_hypothesis[i])
		return (EPROTO);
	if (attr == TX2_GET_STATE) {
		if (p.fields != 1)
			return (EPROTO);
		if (!p.state)
			tx2_links_revoke(s, bit);
		else if (!(s->target.selected & bit))
			return (EPERM);
		else {
			/* Retire an older carrier before considering its replacement. */
			if (s->target.exclusive && (s->up & ~bit))
				tx2_links_revoke(s, ~0U);
			if (s->target.exclusive && s->seen)
				s->ambiguous = true;
			s->seen |= bit;
		}
	} else if (!tx2_jacks_settings(&p, i)) {
		/* The isolated cable may have moved between STATE and
		 * KSETTINGS. Only an otherwise valid opposite state qualifies.
		 */
		p.state ^= 1;
		if (!s->target.exclusive || !tx2_jacks_settings(&p, i))
			return (EPROTO);
		s->ambiguous = true;
	} else if (!p.state || p.speed != s->speed[i])
		tx2_links_revoke(s, bit);
	if (s->ambiguous)
		tx2_links_revoke(s, ~0U);
	return (0);
}

/* Serialize under the PF lock and supply the current token and admin
 * generations. The adapter enforces the 50 ms deadline through both
 * waits, validates the request and guards the live PF before every store.
 * Return 0 for a full sample, including all down. EINPROGRESS needs the
 * next GET. EAGAIN waits until next_us, including after an ambiguous move.
 * Any other result is terminal. No retries on a transport error.
 */
static inline int
tx2_links_step(struct tx2_links *s, const struct tx2_links_target *t,
    uint64_t token, const struct tx2_links_admin *admin, const struct tx2_attr_ops *ops,
    uint64_t (*now_us)(void *), void *arg)
{
	struct tx2_attr_set *a;
	uint64_t now, end;
	unsigned i, attr, n;
	int error;

	if (!s)
		return (EINVAL);
	if (s->phase != TX2_LINKS_WAIT && s->phase != TX2_LINKS_SCAN)
		return (tx2_links_fail(s, EBUSY));
	if (token != s->token)
		return (tx2_links_fail(s, ESTALE));
	if (!tx2_links_identity(s, t) || !admin || (admin->up & ~t->selected) ||
	    !now_us || !ops || !ops->check || !ops->read || !ops->send || !ops->wait ||
	    !ops->receipt || (s->ops && (s->ops != ops || s->clock != now_us || s->arg != arg)))
		return (tx2_links_fail(s, EPERM));
	s->ops = ops;
	s->clock = now_us;
	s->arg = arg;
	now = now_us(arg);
	if (now < s->last_us || now >= s->until_us)
		return (tx2_links_fail(s, ETIMEDOUT));
	s->last_us = now;
	tx2_links_prune(s, admin);
	if (now - s->confirmed_us >= s->budget_us + TX2_CARRIER_PAUSE_US)
		tx2_links_revoke(s, ~0U);
	a = &s->sample;
	if (s->phase == TX2_LINKS_WAIT) {
		if (now < s->next_us)
			return (EAGAIN);
		if (s->until_us - now < s->budget_us) {
			s->next_us = s->until_us;
			return (EAGAIN);
		}
		s->scan_us = now;
		s->stable = *admin;
		s->seen = 0;
		s->ambiguous = false;
		*a = (struct tx2_attr_set){ 0 };
	}
	if (now - s->scan_us > s->budget_us - TX2_CARRIER_GET_US ||
	    s->calls >= s->limit || s->until_us - now < TX2_CARRIER_GET_US)
		return (tx2_links_fail(s, ETIMEDOUT));
	n = a->completed;
	i = tx2_links_slot(s);
	if (s->phase == TX2_LINKS_STOPPED || i >= TX2_FRAME_PORTS || n >= s->gets ||
	    a->requests != n || a->receipts != n || a->released != n ||
	    s->calls != (s->scans + s->discarded) * s->gets + n)
		return (tx2_links_fail(s, EPROTO));
	attr = n < TX2_FRAME_PORTS ? TX2_GET_STATE : TX2_GET_KSETTINGS;
	a->ports[i].tag = tx2_ports_hypothesis[i];
	s->phase = TX2_LINKS_BUSY;
	s->token++;
	s->calls++;
	error = tx2_get_one(a, &a->ports[i], attr, ops, arg);
	if (error)
		return (tx2_links_fail(s, error));
	if (!tx2_jacks_idle(ops, arg) || !tx2_links_identity(s, t) || (admin->up & ~t->selected))
		return (tx2_links_fail(s, EIO));
	end = now_us(arg);
	if (s->phase != TX2_LINKS_BUSY)
		return (tx2_links_fail(s, EBUSY));
	if (end < now || end - now > TX2_CARRIER_GET_US || end >= s->until_us ||
	    end - s->scan_us > s->budget_us)
		return (tx2_links_fail(s, ETIMEDOUT));
	s->last_us = s->next_us = end;
	tx2_links_prune(s, admin);
	if (a->completed != n || a->requests != n + 1 || a->receipts != n + 1 ||
	    a->released != n + 1 || a->last_attr != attr || a->last_tag != tx2_ports_hypothesis[i] ||
	    a->last_len != (attr == TX2_GET_STATE ? 12U : 20U) ||
	    a->last_ack != TX2_NWA_ACK || a->last_status)
		return (tx2_links_fail(s, EPROTO));
	error = tx2_links_observe(s, i, attr);
	if (error)
		return (tx2_links_fail(s, error));
	a->length[attr == TX2_GET_STATE ? 2 : 3] = a->last_len;
	if (++a->completed != s->gets) {
		s->phase = TX2_LINKS_SCAN;
		return (EINPROGRESS);
	}
	s->phase = TX2_LINKS_WAIT;
	s->next_us = s->until_us - end <= TX2_CARRIER_PAUSE_US ?
	    s->until_us : end + TX2_CARRIER_PAUSE_US;
	if (s->ambiguous) {
		s->discarded++;
		return (EAGAIN);
	}
	/* A disconnected copper port can retain its previous 1G/full
	 * KSETTINGS. Preserve that reply for diagnostics. Only positive
	 * STATEs from this scan may contribute to the carrier mask.
	 */
	for (i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_port_attrs *p = &a->ports[i];
		unsigned bit = 1U << i;

		if (p->tag != tx2_ports_hypothesis[i] || p->state != !!(s->seen & bit) ||
		    (t->selected & bit ? !tx2_jacks_settings(p, i) : p->fields != 1 || p->state))
			return (tx2_links_fail(s, EPROTO));
		s->speed[i] = p->state && (s->stable.up & bit) ? p->speed : 0;
	}
	s->up = s->seen & s->stable.up;
	s->confirmed_us = s->scan_us;
	s->scans++;
	a->valid = true;
	return (0);
}

#endif
