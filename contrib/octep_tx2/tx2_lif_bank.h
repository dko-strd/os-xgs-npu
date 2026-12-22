/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1, SFOS 22.0.3 MR-3. One serialized owner from target
 * initialization, one zeroed bank per epoch, one outstanding call.
 * The owner correlates each reply with a live RPC completion, checks
 * the transport and supplies independent, stable RAM snapshots here.
 * No ring wrap, descriptor reuse, DMA or MMIO is authorized here.
 */
#ifndef XGS_TX2_LIF_BANK_H
#define XGS_TX2_LIF_BANK_H

#include "tx2_rpc.h"

_Static_assert(TX2_FRAME_PORTS == 12 && TX2_LIF_WAIT_ADD == TX2_LIF_WAIT_EMPTY + 1 &&
    TX2_LIF_WAIT_READBACK == TX2_LIF_WAIT_EMPTY + 2 && TX2_LIF_WAIT_PPORT == TX2_LIF_WAIT_EMPTY + 3,
    "The bank tracks four consecutive replies for each of the twelve XGS 4500r1 jacks");

enum tx2_lif_bank_phase {
	TX2_LIF_BANK_UNUSED,
	TX2_LIF_BANK_READY,
	TX2_LIF_BANK_PENDING,
	TX2_LIF_BANK_STOPPED
};

struct tx2_lif_bank_call {
	unsigned sequence, jack, iface, capacity;
	struct tx2_lif_request request;
};

/* acked records RPC #5 acceptance only. Never use these slots as
 * tx2_port_bindings. Each jack still needs measured packet ingress.
 */
struct tx2_lif_bank {
	enum tx2_lif_bank_phase phase;
	unsigned completed;
	uint16_t acked;			/* Bit (jack - 1), including LIF 0. */
	uint8_t retained_flags;		/* Validated preceding #37 readback. */
	uint64_t target_epoch;
	struct tx2_lif_platform platform;
	struct tx2_lif_evidence ports[TX2_FRAME_PORTS];
	struct tx2_lif_plan plan;
};

/* Call on timeout, indeterminate posting or lost ownership. Retain all
 * earlier acknowledgements for diagnosis. Never retry even a partial add.
 */
static inline void
tx2_lif_bank_stop(struct tx2_lif_bank *b)
{
	if (b != NULL) {
		b->phase = TX2_LIF_BANK_STOPPED;
		b->plan.phase = TX2_LIF_STOPPED;
	}
}

static inline int
tx2_lif_bank_same_mac(const uint8_t *a, const uint8_t *b)
{
	for (unsigned i = 0; i < 6; i++)
		if (a[i] != b[i])
			return (0);
	return (1);
}

static inline int
tx2_lif_bank_overlap(const void *p, size_t n, const void *q, size_t m)
{
	uintptr_t a = (uintptr_t)p, b = (uintptr_t)q;

	return (p && q && n && m && (a <= b ? b - a < n : a - b < m));
}

static inline int
tx2_lif_bank_same_platform(const struct tx2_lif_platform *a, const struct tx2_lif_platform *b)
{
	return (a->id == b->id && a->cores == b->cores && a->max_ifaces == b->max_ifaces &&
	    a->rpc_rings == b->rpc_rings && a->num_pfs == b->num_pfs &&
	    a->num_vfs == b->num_vfs && a->num_workers == b->num_workers);
}

/* Import the completed Port1 sequence without repeating either write.
 * #37 leaves bytes 12..13 unspecified. Check every defined field both
 * in the retained payload and in the owner's decoded entry.
 */
static inline int
tx2_lif_bank_first(const struct tx2_rpc *r, uint64_t epoch)
{
	const struct tx2_lif_evidence *e = &r->plan.port;
	struct tx2_lif_entry entry;

	return (r->phase == TX2_RPC_FINISHED && r->completed == 5 && r->cmd == TX2_LIF_PPORT &&
	    r->iface == tx2_lif_ids[0] && r->reply_len == 0 && r->plan.phase == TX2_LIF_ACKED &&
	    tx2_lif_bank_same_platform(&r->platform, &r->plan.platform) &&
	    tx2_lif_evidence_valid(e) && e->jack == 1 && e->target_epoch == epoch &&
	    tx2_lif_read_decode(r->rc, r->readback, sizeof(r->readback), &entry) &&
	    entry.flags == TX2_LIF_FLAGS && entry.mtu == TX2_LIF_MTU && entry.df == 0 &&
	    tx2_lif_bank_same_mac(entry.mac, e->mac) && tx2_lif_bank_same_mac(r->entry.mac, e->mac) &&
	    r->entry.flags == entry.flags && r->entry.mtu == entry.mtu && r->entry.df == entry.df);
}

/* Start immediately after #36, or hand over once from the Port1 owner.
 * A fresh process and no other writers are external requirements.
 */
static inline int
tx2_lif_bank_init(struct tx2_lif_bank *b, const struct tx2_rpc *r, uint64_t epoch)
{
	if (b == NULL)
		return (EINVAL);
	if (b->phase != TX2_LIF_BANK_UNUSED) {
		tx2_lif_bank_stop(b);
		return (EALREADY);
	}
	b->phase = TX2_LIF_BANK_STOPPED;
	if (r == NULL || tx2_lif_bank_overlap(b, sizeof(*b), r, sizeof(*r)) ||
	    !epoch || b->completed || b->acked || b->target_epoch || b->retained_flags ||
	    b->plan.phase != TX2_LIF_UNUSED || r->rc || !tx2_lif_platform_valid(&r->platform))
		return (EINVAL);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (b->ports[i].target_epoch || b->ports[i].jack)
			return (EINVAL);
	if (tx2_lif_bank_first(r, epoch)) {
		b->ports[0] = r->plan.port;
		b->acked = 1;
		b->retained_flags = tx2_nwa_le16(r->readback + 12) == TX2_LIF_FLAGS;
	} else if (r->phase != TX2_RPC_READY || r->completed != 1 || r->cmd != TX2_LIF_PLATFORM ||
	    r->iface != 0 || r->reply_len != TX2_LIF_PLATFORM_BYTES || r->plan.phase != TX2_LIF_UNUSED)
		return (EPROTO);
	b->completed = r->completed;
	b->target_epoch = epoch;
	b->platform = r->platform;
	b->phase = TX2_LIF_BANK_READY;
	return (0);
}

/* pport_fpop_update (usfp_rh.ko 0xb3d0 and 0xb3dc) writes both maps
 * without retiring earlier aliases. Check both keys, the SoC uplink
 * constraint and MAC uniqueness again before each transition.
 * fresh_target and exclusive_first_writer refer to the same owner
 * since initialization, including every entry already in this bank.
 */
static inline int
tx2_lif_bank_guard(const struct tx2_lif_bank *b, const struct tx2_lif_evidence *e, unsigned step)
{
	struct tx2_frame_port keys[TX2_FRAME_PORTS];
	const struct tx2_lif_evidence *ports[TX2_FRAME_PORTS];
	unsigned count = 0, ids = 0;

	if (tx2_lif_bank_overlap(b, sizeof(*b), e, sizeof(*e)) ||
	    !tx2_lif_platform_valid(&b->platform) || !tx2_lif_evidence_valid(e) ||
	    e->target_epoch != b->target_epoch || (b->acked >> TX2_FRAME_PORTS) ||
	    (b->acked & (1U << (e->jack - 1))))
		return (0);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_lif_evidence *p = &b->ports[i];

		if (!(b->acked & (1U << i)) && (p->jack || p->target_epoch))
			return (0);
		if (i == e->jack - 1)
			p = e;
		else if (!(b->acked & (1U << i)))
			continue;
		if (!tx2_lif_evidence_valid(p) || p->jack != i + 1 || p->target_epoch != b->target_epoch ||
		    tx2_lif_ids[i] >= TX2_FRAME_PORTS || (ids & (1U << tx2_lif_ids[i])))
			return (0);
		for (unsigned j = 0; j < count; j++)
			if (tx2_lif_bank_same_mac(ports[j]->mac, p->mac))
				return (0);
		ids |= 1U << tx2_lif_ids[i];
		ports[count] = p;
		keys[count++] = (struct tx2_frame_port){ .tag = p->tag, .jack = (uint8_t)p->jack };
	}
	return (b->completed == 1 + 4 * (count - 1) + step && tx2_frame_ports_valid(keys, count));
}

/* In particular, clearing an aliased output must not turn a nonempty
 * #37 into an apparent all-zero response. Discard out on any error.
 */
static inline int
tx2_lif_bank_output(struct tx2_lif_bank *b, const struct tx2_lif_evidence *e,
    const uint8_t *reply, size_t n, struct tx2_lif_bank_call *out)
{
	if (out == NULL || tx2_lif_bank_overlap(out, sizeof(*out), b, sizeof(*b)) ||
	    tx2_lif_bank_overlap(out, sizeof(*out), e, sizeof(*e)) ||
	    tx2_lif_bank_overlap(out, sizeof(*out), reply, n)) {
		tx2_lif_bank_stop(b);
		return (EINVAL);
	}
	*out = (struct tx2_lif_bank_call){ 0 };
	return (b == NULL ? EINVAL : 0);
}

/* Sequence numbers count commands, including #36. They are never
 * wrapped descriptor indices. Only consume out on success.
 */
static inline void
tx2_lif_bank_call_info(const struct tx2_lif_bank *b, struct tx2_lif_bank_call *out)
{
	out->sequence = b->completed + 1;
	out->jack = b->plan.port.jack;
	out->iface = tx2_lif_ids[out->jack - 1];
	out->capacity = out->request.cmd == TX2_LIF_READ ? TX2_LIF_ENTRY_BYTES : 0;
}

static inline int
tx2_lif_bank_begin(struct tx2_lif_bank *b, const struct tx2_lif_evidence *e,
    struct tx2_lif_bank_call *out)
{
	if (tx2_lif_bank_output(b, e, NULL, 0, out))
		return (EINVAL);
	if (b->phase != TX2_LIF_BANK_READY || b->plan.phase != TX2_LIF_UNUSED ||
	    !tx2_lif_bank_guard(b, e, 0) || !tx2_lif_begin(&b->plan, &b->platform, e, &out->request)) {
		tx2_lif_bank_stop(b);
		return (EPERM);
	}
	b->phase = TX2_LIF_BANK_PENDING;
	tx2_lif_bank_call_info(b, out);
	return (0);
}

/* The first twelve bytes of an unused LIF must all be zero. The
 * initial #37 also requires a zero tail. lif_fpop_read writes only
 * bytes 0..11. Port1's confirmed readback retained the two flag bytes
 * from the preceding add at 12..13. A later empty read may carry the
 * same residue only after observing it in that epoch's last readback.
 * A successful #5 leaves out empty. Never start another jack implicitly.
 */
static inline int
tx2_lif_bank_step(struct tx2_lif_bank *b, const struct tx2_lif_evidence *e, unsigned sequence,
    unsigned cmd, unsigned rc, const uint8_t *reply, size_t n, struct tx2_lif_bank_call *out)
{
	unsigned step;

	if (tx2_lif_bank_output(b, e, reply, n, out))
		return (EINVAL);
	if (b->phase != TX2_LIF_BANK_PENDING || sequence != b->completed + 1 ||
	    tx2_lif_bank_overlap(b, sizeof(*b), reply, n) ||
	    tx2_lif_bank_overlap(e, sizeof(*e), reply, n) || !tx2_lif_evidence_valid(&b->plan.port) ||
	    !tx2_lif_bank_same_platform(&b->platform, &b->plan.platform) ||
	    b->plan.phase < TX2_LIF_WAIT_EMPTY || b->plan.phase > TX2_LIF_WAIT_PPORT)
		goto failed;
	step = (unsigned)b->plan.phase - TX2_LIF_WAIT_EMPTY;
	if (!tx2_lif_bank_guard(b, e, step))
		goto failed;
	if (step == 0 && (reply == NULL || n != TX2_LIF_ENTRY_BYTES || reply[13] ||
	    (reply[12] && (!b->acked || b->retained_flags != 1 || reply[12] != TX2_LIF_FLAGS))))
		goto failed;
	if (!tx2_lif_step(&b->plan, e, cmd, rc, reply, n, &out->request))
		goto failed;
	if (step == 2)
		b->retained_flags = tx2_nwa_le16(reply + 12) == TX2_LIF_FLAGS;
	b->completed++;
	if (b->plan.phase == TX2_LIF_ACKED) {
		b->ports[e->jack - 1] = *e;
		b->acked |= 1U << (e->jack - 1);
		b->plan = (struct tx2_lif_plan){ 0 };
		b->phase = TX2_LIF_BANK_READY;
	} else
		tx2_lif_bank_call_info(b, out);
	return (0);
failed:
	tx2_lif_bank_stop(b);
	return (EPROTO);
}

#endif
