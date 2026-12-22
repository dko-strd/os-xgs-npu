/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 active carrier observations. Only type-4 STATE and
 * KSETTINGS GETs for the existing external inventory. Requests and
 * receipts write the mailbox. No SET, LIF, ifnet or queue operation.
 */
#ifndef XGS_TX2_CARRIER_H
#define XGS_TX2_CARRIER_H

#include "tx2_jacks.h"

/* Lab policy. A scan has 13 GETs with up to 650 ms spent inside GETs.
 * Leave 350 ms for service between calls. Cool down after a completed
 * or interrupted scan. A 240-second window allows at most 3120 GETs.
 */
#define TX2_CARRIER_GET_US      50000ULL
#define TX2_CARRIER_SCAN_US     1000000ULL
#define TX2_CARRIER_PAUSE_US    1000000ULL
#define TX2_CARRIER_LEASE_US    (TX2_CARRIER_PAUSE_US + TX2_CARRIER_SCAN_US)
#define TX2_CARRIER_GETS        (TX2_FRAME_PORTS + 1U)

struct tx2_carrier_target {
	const struct tx2_port_bindings *measured;
	const struct tx2_lif_evidence *proof;
	uint64_t session;
	unsigned jack, speed;
};

enum tx2_carrier_phase {
	TX2_CARRIER_UNUSED, TX2_CARRIER_WAIT, TX2_CARRIER_SCAN, TX2_CARRIER_BUSY,
	TX2_CARRIER_FAILED, TX2_CARRIER_STOPPED
};

struct tx2_carrier {
	struct tx2_carrier_target target;
	struct tx2_port_bindings binding;
	struct tx2_lif_evidence evidence;
	struct tx2_attr_set sample;
	const struct tx2_attr_ops *ops;
	void *arg;
	uint64_t (*clock)(void *);
	uint64_t token, next_us, until_us, last_us, scan_us, confirmed_us;
	uint64_t calls, limit, scans;
	enum tx2_carrier_phase phase;
	unsigned speed;
	int error;
	bool link, admin;
};

static inline void
tx2_carrier_down(struct tx2_carrier *c)
{
	c->link = false;
	c->speed = 0;
}

static inline void
tx2_carrier_stop(struct tx2_carrier *c)
{
	if (c != NULL) {
		tx2_carrier_down(c);
		if (c->phase != TX2_CARRIER_FAILED)
			c->phase = TX2_CARRIER_STOPPED;
	}
}

static inline int
tx2_carrier_fail(struct tx2_carrier *c, int error)
{
	if (c == NULL)
		return (EINVAL);
	tx2_carrier_down(c);
	if (c->phase != TX2_CARRIER_FAILED) {
		c->phase = TX2_CARRIER_FAILED;
		/* Reserve these return values for nonfatal controller results. */
		c->error = !error || error == ENOLINK || error == ENETDOWN ||
		    error == EINPROGRESS || error == EAGAIN ? EIO : error;
	}
	return (c->error);
}

static inline bool
tx2_carrier_identity(const struct tx2_carrier *c, const struct tx2_carrier_target *t)
{
	bool found = false;

	if (!t || !t->measured || !t->session || !t->speed ||
	    t->session != c->target.session || t->speed != c->target.speed ||
	    t->jack != c->target.jack || t->measured != c->target.measured ||
	    t->proof != c->target.proof || !tx2_lif_evidence_valid(t->proof) ||
	    t->jack != t->proof->jack || t->proof->target_epoch != c->evidence.target_epoch ||
	    !tx2_lif_bank_same_mac(t->proof->mac, c->evidence.mac) ||
	    t->measured->count != c->binding.count ||
	    !tx2_frame_ports_valid(t->measured->ports, t->measured->count))
		return (false);
	for (unsigned i = 0; i < t->measured->count; i++) {
		const struct tx2_frame_port *p = &t->measured->ports[i];

		if (p->jack != c->binding.ports[i].jack || p->tag != c->binding.ports[i].tag ||
		    p->tag != tx2_ports_hypothesis[p->jack - 1])
			return (false);
		if (p->jack == t->jack)
			found = true;
	}
	return (found);
}

/* Exact tx2_fabric_links shape. A cage may report 10000/full when empty.
 * Only STATE establishes the observed transition for this measured jack.
 */
static inline int
tx2_carrier_result(const struct tx2_attr_set *a, unsigned jack, unsigned speed)
{
	const struct tx2_port_attrs *p;

	if (!a || !a->valid || !a->attempted || jack < 1 || jack > TX2_FRAME_PORTS ||
	    a->completed != TX2_CARRIER_GETS || a->requests != a->completed ||
	    a->receipts != a->completed || a->released != a->completed ||
	    a->last_attr != TX2_GET_KSETTINGS || a->last_tag != tx2_ports_hypothesis[jack - 1] ||
	    a->last_len != 20 || a->last_ack != TX2_NWA_ACK || a->last_status)
		return (EPROTO);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		p = &a->ports[i];
		if (p->tag != tx2_ports_hypothesis[i] || p->fields != 1U + (i + 1 == jack) ||
		    p->state > 1)
			return (EPROTO);
		if (i + 1 != jack && p->state)
			return (EPERM);
	}
	p = &a->ports[jack - 1];
	if (!tx2_jacks_settings(p, jack - 1))
		return (EPROTO);
	if (!p->state)
		return (ENOLINK);
	return (p->speed == speed ? 0 : EPERM);
}

/* Seed a zeroed controller once from the just completed, quiescent
 * tx2_fabric_links sample. The caller verifies the matching LIF bank ACK,
 * packet-derived binding, unique session and isolated peer speed. A new
 * active scan is required before publishing carrier even on first up.
 */
static inline int
tx2_carrier_begin(struct tx2_carrier *c, const struct tx2_carrier_target *t,
    const struct tx2_attr_set *fabric_sample, uint64_t now_us, uint64_t until_us)
{
	if (!c || !t || !t->proof || !t->measured || until_us <= now_us ||
	    until_us - now_us < TX2_CARRIER_SCAN_US)
		return (tx2_carrier_fail(c, EINVAL));
	if (c->phase != TX2_CARRIER_UNUSED || c->token)
		return (tx2_carrier_fail(c, EALREADY));
	c->target = *t;
	c->binding = *t->measured;
	c->evidence = *t->proof;
	if (!tx2_carrier_identity(c, t) || tx2_carrier_result(fabric_sample, t->jack, t->speed))
		return (tx2_carrier_fail(c, EPERM));
	c->until_us = until_us;
	c->next_us = c->last_us = now_us;
	c->limit = (1 + (until_us - now_us - 1) / TX2_CARRIER_PAUSE_US) * TX2_CARRIER_GETS;
	c->token = 1;
	c->phase = TX2_CARRIER_WAIT;
	return (0);
}

/* Check before using the last observation, including between steps.
 * The caller separately checks current admin generation and PF ownership.
 */
static inline bool
tx2_carrier_fresh(const struct tx2_carrier *c, uint64_t now_us)
{
	return (c && (c->phase == TX2_CARRIER_WAIT || c->phase == TX2_CARRIER_SCAN) &&
	    c->admin && c->link && c->speed && c->speed == c->target.speed &&
	    now_us >= c->last_us && now_us < c->until_us &&
	    now_us - c->confirmed_us < TX2_CARRIER_LEASE_US);
}

static inline void
tx2_carrier_pause(struct tx2_carrier *c)
{
	c->phase = TX2_CARRIER_WAIT;
	c->next_us = c->until_us - c->last_us <= TX2_CARRIER_PAUSE_US ?
	    c->until_us : c->last_us + TX2_CARRIER_PAUSE_US;
}

/*
 * Serialize every call under the exclusive PF lock. The same immutable
 * ops and argument must guard the same active target, BME, PCI ownership,
 * command words and release. A bounded adapter must enforce the entire
 * GET deadline including both waits. The old quiescent 30s + 1s waits
 * cannot be used. The clock callback returns monotonic microseconds.
 *
 * Pass c->token for one step. Recheck admin after every GET. Report a
 * down edge (also a missed down/up generation) even during cooldown,
 * withdraw carrier and drop queued output. No automatic port changes.
 * EAGAIN means wait until next_us, EINPROGRESS means another GET is
 * needed. A confirmed link stays usable through those two results only
 * while fresh(). ENETDOWN is administrative. ENOLINK is a completed
 * down sample. All other errors are terminal, including stale tokens.
 */
static inline int
tx2_carrier_step(struct tx2_carrier *c, const struct tx2_carrier_target *t,
    uint64_t token, bool admin, const struct tx2_attr_ops *ops,
    uint64_t (*now_us)(void *), void *arg)
{
	struct tx2_attr_set *a;
	struct tx2_port_attrs *p;
	uint64_t now, end;
	unsigned i, attr;
	int error;

	if (!c)
		return (EINVAL);
	if (c->phase == TX2_CARRIER_FAILED)
		return (c->error);
	if (c->phase == TX2_CARRIER_STOPPED)
		return (ECANCELED);
	if (c->phase != TX2_CARRIER_WAIT && c->phase != TX2_CARRIER_SCAN)
		return (tx2_carrier_fail(c, EBUSY));
	if (token != c->token)
		return (tx2_carrier_fail(c, ESTALE));
	if (!tx2_carrier_identity(c, t) || !now_us || !ops || !ops->check || !ops->read ||
	    !ops->send || !ops->receipt || !ops->wait ||
	    (c->ops && (c->ops != ops || c->clock != now_us || c->arg != arg)))
		return (tx2_carrier_fail(c, EPERM));
	c->ops = ops;
	c->clock = now_us;
	c->arg = arg;
	now = now_us(arg);
	if (now < c->last_us || now >= c->until_us)
		return (tx2_carrier_fail(c, ETIMEDOUT));
	c->last_us = now;
	if (!admin) {
		tx2_carrier_down(c);
		if (c->admin)
			c->token++;
		c->admin = false;
		if (c->phase == TX2_CARRIER_SCAN)
			tx2_carrier_pause(c);
		return (ENETDOWN);
	}
	c->admin = true;
	if (!tx2_carrier_fresh(c, now))
		tx2_carrier_down(c);
	a = &c->sample;
	if (c->phase == TX2_CARRIER_WAIT) {
		if (now < c->next_us)
			return (EAGAIN);
		if (c->until_us - now < TX2_CARRIER_SCAN_US) {
			c->next_us = c->until_us;
			return (EAGAIN);
		}
		c->scan_us = now;
		*a = (struct tx2_attr_set){ 0 };
	}
	if (now - c->scan_us > TX2_CARRIER_SCAN_US - TX2_CARRIER_GET_US ||
	    c->calls >= c->limit || a->completed >= TX2_CARRIER_GETS)
		return (tx2_carrier_fail(c, ETIMEDOUT));
	i = a->completed;
	attr = i < TX2_FRAME_PORTS ? TX2_GET_STATE : TX2_GET_KSETTINGS;
	if (attr == TX2_GET_KSETTINGS)
		i = t->jack - 1;
	p = &a->ports[i];
	p->tag = tx2_ports_hypothesis[i];
	c->phase = TX2_CARRIER_BUSY;
	c->token++;
	c->calls++;
	error = tx2_get_one(a, p, attr, ops, arg);
	if (error)
		return (tx2_carrier_fail(c, error));
	if (!tx2_jacks_idle(ops, arg) || !tx2_carrier_identity(c, t) || c->phase != TX2_CARRIER_BUSY)
		return (tx2_carrier_fail(c, EIO));
	end = now_us(arg);
	if (end < now || end - now > TX2_CARRIER_GET_US || end >= c->until_us ||
	    end - c->scan_us > TX2_CARRIER_SCAN_US)
		return (tx2_carrier_fail(c, ETIMEDOUT));
	c->last_us = c->next_us = end;
	if (a->last_len != (attr == TX2_GET_STATE ? 12U : 20U) || p->state > 1)
		return (tx2_carrier_fail(c, EPROTO));
	a->completed++;
	if (attr == TX2_GET_STATE) {
		if (p->state && i + 1 != t->jack)
			return (tx2_carrier_fail(c, EPERM));
		if (!p->state && i + 1 == t->jack)
			tx2_carrier_down(c);
		c->phase = TX2_CARRIER_SCAN;
		return (EINPROGRESS);
	}
	a->valid = true;
	error = tx2_carrier_result(a, t->jack, t->speed);
	if (error && error != ENOLINK)
		return (tx2_carrier_fail(c, error));
	tx2_carrier_pause(c);
	c->scans++;
	c->confirmed_us = end;
	c->link = !error;
	c->speed = c->link ? t->speed : 0;
	return (error);
}

#endif
