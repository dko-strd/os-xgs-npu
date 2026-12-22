/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Offline Port1 service model. Consumes stable snapshots and a native
 * stack reply. Produces at most four single-use IQ0 operations. No BAR,
 * PCI, page, network or timer access. No synthetic ARP responder.
 */
#ifndef XGS_TX2_DUPLEX_H
#define XGS_TX2_DUPLEX_H

#include "tx2_run.h"
#include "tx2_send.h"

/* Lab bounds. The window begins after the isolated link has come up. */
#define TX2_DUPLEX_WINDOW_US    10000000U
#define TX2_DUPLEX_TX_US        1000000U
#define TX2_DUPLEX_SPACING_US   50000U
#define TX2_DUPLEX_REQUIRED     3U
#define TX2_DUPLEX_POLLS        20000U

enum tx2_duplex_op {
	TX2_DUPLEX_NONE,
	TX2_DUPLEX_RESET,
	TX2_DUPLEX_ENABLE,
	TX2_DUPLEX_POST,
	TX2_DUPLEX_DISABLE
};

struct tx2_duplex_action {
	enum tx2_duplex_op op;
	unsigned reg, width;
	uint64_t value;
};

/*
 * The owner checks the target ABI, PCI and IOMMU state, BME on, no
 * interrupts or other active IQs, all OQs healthy, unchanged RPC epoch
 * and peer isolation.
 * The packet counter is checked below, with the expected increment after
 * a post. synced attests a byte-verified copy of send in IQ0[0] and the
 * TX page, PREWRITE sync of both, and a store barrier. Keep the attestation
 * through the IQ stop without touching the handed-off pages again.
 */
struct tx2_duplex_sample {
	uint64_t now_us, out[TX2_RINGS_COUNT], pkt_cnt, epvf, mailbox_ism;
	struct tx2_queue_side in;
	unsigned guarded, synced;
};

struct tx2_duplex {
	const struct tx2_run *rx;
	const struct tx2_nwa_init *list;
	struct tx2_send_evidence evidence;
	struct tx2_port_bindings binding;
	struct tx2_send send;
	struct tx2_send_counts counts;
	struct tx2_duplex_action action;
	enum tx2_duplex_op last;
	uint64_t start_us, now_us, measured_us, arm_us, stop_us;
	uint32_t received[TX2_RINGS_COUNT], consumed[TX2_RINGS_COUNT], seen[TX2_RINGS_COUNT];
	uint8_t request[TX2_SEND_ARP_BYTES];
	unsigned polls, measurements;
	int error;
	bool attempted, prepared, iq_possible, posted, fetched, complete;
};

/*
 * Stop the service on every protocol error. The owner must independently
 * disable any possibly enabled IQ and OQs, turn off BME and drain. Keep
 * the arena pinned. A failed operation may have reached the device.
 */
static inline int
tx2_duplex_fail(struct tx2_duplex *d, int error)
{
	d->action = (struct tx2_duplex_action){ 0 };
	d->error = error;
	return (error);
}

/*
 * Use the RX preparation and both arm steps, before tx2_run_poll or
 * tx2_run_finish. The OQs stay active throughout. Keep snapshots and d at
 * stable addresses and serialize all calls, including the stack handoff.
 */
static inline int
tx2_duplex_begin(struct tx2_duplex *d, const struct tx2_run *rx, const struct tx2_nwa_init *list,
    const struct tx2_send_evidence *e, uint64_t now_us)
{
	if (d == NULL)
		return (EINVAL);
	if (d->attempted)
		return (EALREADY);
	*d = (struct tx2_duplex){ .attempted = true };
	if (rx == NULL || !rx->attempted || !rx->master_attempted || rx->master_off || rx->idle ||
	    rx->drained || rx->synced || rx->complete || rx->error || rx->stop_error || rx->stopped ||
	    rx->resets != TX2_RINGS_COUNT || rx->enabling != TX2_RINGS_COUNT || rx->enabled != TX2_RINGS_COUNT ||
	    rx->credited != TX2_RINGS_COUNT || rx->stores != TX2_RINGS_COUNT * 3 || rx->polls != 0 ||
	    now_us == UINT64_MAX || tx2_ports_check(list) != TX2_PORTS_OK || list->mux_count != 1)
		return (tx2_duplex_fail(d, EINVAL));
	if (e == NULL || e->rings == NULL || e->rings->phase != TX2_RINGS_PROGRAMMED ||
	    !tx2_rings_valid_iovas(&e->rings->iovas) || e->rpc == NULL || e->rpc->phase != TX2_RPC_FINISHED ||
	    e->rpc->completed != 5 || e->rpc->plan.phase != TX2_LIF_ACKED ||
	    !tx2_lif_evidence_valid(&e->rpc->plan.port) || e->rpc->plan.port.jack != 1 ||
	    e->rpc->plan.port.target_epoch != e->target_epoch || e->binding != NULL ||
	    e->stack_verified != 0 || e->read_only_confirmed != 1 || e->isolated != 1)
		return (tx2_duplex_fail(d, EPERM));
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (rx->counts[i] || rx->dbell[i] == 0 || (uint32_t)rx->dbell[i] > TX2_RUN_CREDITS ||
		    (rx->dbell[i] >> 32) >= TX2_OQ_DESCS * sizeof(struct tx2_oq_desc))
			return (tx2_duplex_fail(d, EPROTO));
	d->start_us = d->now_us = now_us;
	d->rx = rx;
	d->list = list;
	d->evidence = *e;
	return (0);
}

/*
 * Consume in-order slots at most once, without returning any credits.
 * Require a stable, synchronized private copy from the owner. A zero
 * length can precede DMA visibility even when CNTS has already advanced.
 * Never walk past a slot with an uncertain length or a multi-buffer frame.
 *
 * Only a new count beyond the previous measurement's entire snapshot can
 * supply another witness. A queued burst split across polls cannot qualify.
 * Return 0 to deliver this request to the bound ifnet, EINPROGRESS when
 * consumed without delivery, EAGAIN to defer this slot to the next poll.
 */
static inline int
tx2_duplex_ingress(struct tx2_duplex *d, unsigned q, unsigned slot, const uint8_t *copy, size_t n,
    unsigned isolated)
{
	static const uint8_t empty[8] = { 0 };
	struct tx2_port_measurement m;
	struct tx2_port_bindings b;
	struct tx2_send_evidence e;
	struct tx2_frame_rx frame;

	if (d == NULL || !d->attempted)
		return (EINVAL);
	if (d->complete || d->error)
		return (EALREADY);
	if (!d->polls || q >= TX2_RINGS_COUNT || slot != d->consumed[q] || slot >= d->received[q] ||
	    copy == NULL || n < TX2_FRAME_RX_PREFIX || n > TX2_OQ_BUFSIZE || isolated != 1)
		return (tx2_duplex_fail(d, EPROTO));
	if (tx2_send_equal(copy, empty, sizeof(empty)))
		return (EAGAIN);
	m = (struct tx2_port_measurement){
		.jack = 1, .ingress_tag = (uint16_t)((copy[16] << 8) | copy[17]), .isolated_confirmed = 1
	};
	if (tx2_ports_bind(d->list, &m, 1, &b) != TX2_PORTS_OK ||
	    !tx2_frame_parse_rx(copy, n, b.ports, b.count, &frame) || frame.jack != 1 ||
	    !tx2_send_equal(frame.frame + 6, d->evidence.peer_mac, 6))
		return (tx2_duplex_fail(d, EPROTO));
	d->consumed[q]++;
	if (frame.frame[12] != 8 || frame.frame[13] != 6)
		return (EINPROGRESS);
	e = d->evidence;
	e.binding = &b;
	if (tx2_send_validate_request(&e, frame.frame, frame.length) != 0)
		return (tx2_duplex_fail(d, EPROTO));
	if (d->prepared)
		return (EINPROGRESS);
	if (d->measurements < TX2_DUPLEX_REQUIRED) {
		if (slot < d->seen[q] || (d->measurements &&
		    d->now_us - d->measured_us < TX2_DUPLEX_SPACING_US))
			return (EINPROGRESS);
		d->measured_us = d->now_us;
		d->measurements++;
		for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
			d->seen[i] = d->received[i];
		if (d->measurements < TX2_DUPLEX_REQUIRED)
			return (EINPROGRESS);
		d->binding = b;
		d->evidence.binding = &d->binding;
	}
	for (unsigned i = 0; i < sizeof(d->request); i++)
		d->request[i] = frame.frame[i];
	return (0);
}

/* One native stack reply to the measured peer, never a generated reply. */
static inline int
tx2_duplex_reply(struct tx2_duplex *d, const uint8_t *frame, size_t n, unsigned stack_verified)
{
	int error;

	if (d == NULL || !d->attempted)
		return (EINVAL);
	if (d->complete || d->error || d->prepared)
		return (EALREADY);
	if (d->measurements != TX2_DUPLEX_REQUIRED || stack_verified != 1)
		return (tx2_duplex_fail(d, EPERM));
	d->evidence.stack_verified = stack_verified;
	error = tx2_send_prepare(&d->send, &d->evidence, frame, n);
	if (error == 0)
		error = tx2_send_validate_reply(&d->send, &d->evidence, d->request, sizeof(d->request));
	if (error != 0)
		return (tx2_duplex_fail(d, error));
	d->prepared = true;
	return (0);
}

/* The adapter can independently validate the exact outstanding operation. */
static inline bool
tx2_duplex_action_valid(const struct tx2_duplex *d)
{
	const struct tx2_duplex_action *a;

	if (d == NULL || !d->attempted || !d->prepared || d->complete || d->error ||
	    d->measurements != TX2_DUPLEX_REQUIRED || d->evidence.binding != &d->binding ||
	    tx2_send_validate_reply(&d->send, &d->evidence, d->request, sizeof(d->request)) != 0)
		return (false);
	a = &d->action;
	switch (a->op) {
	case TX2_DUPLEX_RESET:
		return (d->last == TX2_DUPLEX_NONE && !d->iq_possible && !d->posted &&
		    a->reg == TX2_IN_INSTR_DBELL0 && a->width == 8 && a->value == UINT32_MAX);
	case TX2_DUPLEX_ENABLE:
		return (d->last == TX2_DUPLEX_RESET && d->iq_possible && !d->posted &&
		    a->reg == TX2_IN_ENABLE0 && a->width == 8 && a->value == 1);
	case TX2_DUPLEX_POST:
		return (d->last == TX2_DUPLEX_ENABLE && d->iq_possible && d->posted && !d->fetched &&
		    d->counts.armed && !d->counts.failed && !d->counts.done &&
		    a->reg == TX2_IN_INSTR_DBELL0 && a->width == 4 && a->value == 1);
	case TX2_DUPLEX_DISABLE:
		return (d->last == TX2_DUPLEX_POST && d->iq_possible && d->posted && d->fetched &&
		    d->counts.done && a->reg == TX2_IN_ENABLE0 && a->width == 8 && a->value == 0);
	default:
		return (false);
	}
}

/*
 * A result reports only the adapter's store status. A later fresh poll
 * must confirm each transition. Consume every action even on uncertainty.
 */
static inline int
tx2_duplex_result(struct tx2_duplex *d, int error)
{
	if (d == NULL || !d->attempted)
		return (EINVAL);
	if (d->complete || d->error)
		return (EALREADY);
	if (error != 0 || !tx2_duplex_action_valid(d))
		return (tx2_duplex_fail(d, error ? error : EPROTO));
	d->last = d->action.op;
	d->action = (struct tx2_duplex_action){ 0 };
	return (0);
}

/*
 * One full sample per tick. EINPROGRESS keeps RX running. If action.op
 * is nonzero, execute it exactly once under a fresh guard, then report
 * tx2_duplex_result before the next poll. Store widths are in bytes.
 *
 * SDK cn93xx_enable_input_queue resets DBELL before enabling IQ0. The
 * shipped octeon_drv.ko octeon_iq_post_command at 0x85f9 and 0x8627-2e
 * fences the descriptor before a 32-bit store. Keep TIME_CNT_ENA off.
 * The only successful endpoint here is a confirmed IQ fetch and stop.
 * The peer must independently confirm receipt. OQs and BME still need
 * explicit teardown accepting the advanced packet counter.
 */
static inline int
tx2_duplex_poll(struct tx2_duplex *d, const struct tx2_duplex_sample *s)
{
	const struct tx2_queue_side *in;
	uint32_t count;
	int error;

	if (d == NULL || !d->attempted)
		return (EINVAL);
	if (d->complete || d->error)
		return (EALREADY);
	if (s == NULL || s->guarded != 1 || s->synced > 1 || s->now_us == UINT64_MAX ||
	    s->now_us < d->now_us || d->action.op != TX2_DUPLEX_NONE ||
	    d->rx->master_off || d->rx->stopped || d->rx->error || d->rx->stop_error ||
	    d->evidence.rpc->plan.port.target_epoch != d->evidence.target_epoch)
		return (tx2_duplex_fail(d, EIO));
	d->now_us = s->now_us;
	if (++d->polls > TX2_DUPLEX_POLLS || s->now_us - d->start_us >= TX2_DUPLEX_WINDOW_US ||
	    (d->last != TX2_DUPLEX_NONE && s->now_us - d->arm_us >= TX2_DUPLEX_TX_US) ||
	    (d->last == TX2_DUPLEX_DISABLE && s->now_us - d->stop_us >= TX2_RUN_IDLE_US))
		return (tx2_duplex_fail(d, ETIMEDOUT));
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		count = (uint32_t)s->out[i];
		if ((s->out[i] >> 54) || (!count && s->out[i]) ||
		    count < d->received[i] || count > TX2_RUN_CREDITS)
			return (tx2_duplex_fail(d, EPROTO));
		d->received[i] = count;
		/* Do not turn a delayed copy of an earlier burst into a witness. */
		if (d->measurements && d->now_us - d->measured_us < TX2_DUPLEX_SPACING_US)
			d->seen[i] = count;
	}
	in = &s->in;
	count = (uint32_t)in->counts;
	if (s->epvf != TX2_EPVF_PF || s->mailbox_ism || in->enable > 1 ||
	    (in->control & ~TX2_IN_IDLE) != TX2_RINGS_IN_CONFIG ||
	    in->base != d->evidence.rings->iovas.iq || in->size != TX2_IQ_DESCS ||
	    in->ism || in->moderation || in->levels || (in->counts >> 54) || (!count && in->counts) ||
	    (uint32_t)in->dbell > 1 || (in->dbell >> 32) >= TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES)
		return (tx2_duplex_fail(d, EPROTO));
	if (!d->posted && (s->pkt_cnt != TX2_RINGS_ACK || in->counts || in->dbell))
		return (tx2_duplex_fail(d, EPROTO));
	if (d->last < TX2_DUPLEX_ENABLE && (in->enable || !(in->control & TX2_IN_IDLE)))
		return (tx2_duplex_fail(d, EBUSY));
	if (!d->prepared)
		return (s->synced ? tx2_duplex_fail(d, EPERM) : EINPROGRESS);
	if (tx2_send_validate_reply(&d->send, &d->evidence, d->request, sizeof(d->request)) != 0 ||
	    (!s->synced && d->last != TX2_DUPLEX_NONE))
		return (tx2_duplex_fail(d, EPERM));
	if (!s->synced)
		return (EINPROGRESS);
	switch (d->last) {
	case TX2_DUPLEX_NONE:
		if (d->now_us - d->start_us >= TX2_DUPLEX_WINDOW_US - TX2_DUPLEX_TX_US)
			return (tx2_duplex_fail(d, ETIMEDOUT));
		d->arm_us = s->now_us;
		d->action = (struct tx2_duplex_action){ TX2_DUPLEX_RESET, TX2_IN_INSTR_DBELL0, 8, UINT32_MAX };
		break;
	case TX2_DUPLEX_RESET:
		d->iq_possible = true;
		d->action = (struct tx2_duplex_action){ TX2_DUPLEX_ENABLE, TX2_IN_ENABLE0, 8, 1 };
		break;
	case TX2_DUPLEX_ENABLE:
		if (in->enable != 1 || !(in->control & TX2_IN_IDLE) ||
		    tx2_send_observe(&d->counts, s->pkt_cnt, count) != 0)
			return (tx2_duplex_fail(d, EPROTO));
		d->posted = true;
		d->action = (struct tx2_duplex_action){ TX2_DUPLEX_POST, TX2_IN_INSTR_DBELL0, 4, 1 };
		break;
	case TX2_DUPLEX_POST:
		if (in->enable != 1)
			return (tx2_duplex_fail(d, EIO));
		if (!d->fetched) {
			error = tx2_send_observe(&d->counts, s->pkt_cnt, count);
			if (error == EINPROGRESS)
				return (EINPROGRESS);
			if (error != 0)
				return (tx2_duplex_fail(d, error));
			d->fetched = true;
		}
		if (s->pkt_cnt != TX2_RINGS_ACK + 1 || count != 1)
			return (tx2_duplex_fail(d, EPROTO));
		if ((uint32_t)in->dbell)
			return (EINPROGRESS);
		d->stop_us = s->now_us;
		d->action = (struct tx2_duplex_action){ TX2_DUPLEX_DISABLE, TX2_IN_ENABLE0, 8, 0 };
		break;
	case TX2_DUPLEX_DISABLE:
		if (s->pkt_cnt != TX2_RINGS_ACK + 1 || count != 1 || (uint32_t)in->dbell)
			return (tx2_duplex_fail(d, EPROTO));
		if (in->enable || !(in->control & TX2_IN_IDLE))
			return (EINPROGRESS);
		d->iq_possible = false;
		d->complete = true;
		return (0);
	default:
		return (tx2_duplex_fail(d, EPROTO));
	}
	return (EINPROGRESS);
}

#endif
