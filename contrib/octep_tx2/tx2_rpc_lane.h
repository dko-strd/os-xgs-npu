/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 SFOS 22.0.3 MR-3. Continue the existing five LO calls
 * using the same single RPC page. Only the owner touches hardware.
 * Serialize across the whole epoch and supply independent RAM snapshots.
 * A failure is terminal. It never grants permission to reclaim a page.
 */
#ifndef XGS_TX2_RPC_LANE_H
#define XGS_TX2_RPC_LANE_H

#include "tx2_lif_bank.h"

#define TX2_RPC_LANE_CALLS      (1U + 4U * TX2_FRAME_PORTS)

_Static_assert(TX2_RPC_DESC_COUNT == 8 && TX2_RPC_DESC_BYTES == 16 &&
    TX2_RPC_LANE_CALLS == 49, "Only the eight-slot SFOS 22 LO profile is supported");

struct tx2_rpc_lane_view {
	uint8_t state[TX2_RPC_STATE_BYTES];
	uint8_t slots[TX2_RPC_DESC_COUNT][TX2_RPC_DESC_BYTES];
};

enum tx2_rpc_lane_phase {
	TX2_RPC_LANE_UNUSED,
	TX2_RPC_LANE_IDLE,		/* The next jack still requires evidence. */
	TX2_RPC_LANE_READY,		/* One new request can be prepared. */
	TX2_RPC_LANE_STAGED,		/* Check the descriptor before publishing. */
	TX2_RPC_LANE_PENDING,
	TX2_RPC_LANE_REPLIED,		/* Still requires drain and CPU sync. */
	TX2_RPC_LANE_FINISHED,
	TX2_RPC_LANE_STOPPED
};

struct tx2_rpc_lane {
	enum tx2_rpc_lane_phase phase;
	struct tx2_lif_bank bank;
	struct tx2_lif_bank_call call;
	uint64_t iova;
	uint16_t seed;
	uint8_t slots[TX2_RPC_DESC_COUNT][TX2_RPC_DESC_BYTES]; /* Last completed images. */
};

static inline void
tx2_rpc_lane_stop(struct tx2_rpc_lane *l)
{
	if (l != NULL) {
		tx2_lif_bank_stop(&l->bank);
		l->call = (struct tx2_lif_bank_call){ 0 };
		l->phase = TX2_RPC_LANE_STOPPED;
	}
}

/* octep_rpc.c:1112-1128 uses posted & (count - 1). The target uses
 * done & (count - 1) at usfp_rh.ko process_ring 0x136c-0x1384 and
 * increments the full done counter at 0x131c-0x132c. Before staging,
 * posted == done == completed. Only the descriptor index wraps.
 */
static inline unsigned
tx2_rpc_lane_slot(const struct tx2_rpc_lane *l)
{
	return (l->bank.completed & (TX2_RPC_DESC_COUNT - 1));
}

static inline void
tx2_rpc_lane_desc(uint8_t *d, uint64_t iova, uint8_t length)
{
	for (unsigned i = 0; i < 8; i++)
		d[i] = (uint8_t)(iova >> (8 * i));
	for (unsigned i = 8; i < TX2_RPC_DESC_BYTES; i++)
		d[i] = 0;
	d[8] = length;
	d[10] = 2;			/* NO_AGG_DMA, with POST clear. */
}

/* process_ring 0x12ec passes &desc[8] to the handler. On success
 * platform_read 0x3060 writes 232 and lif_read 0x5728 writes 14.
 * lif_add_update 0x57e4 and pport_update 0x4fdc write zero. The
 * response DMA takes that length at 0x1470. No other byte may change.
 * A cleared or foreign descriptor is never a reusable slot here.
 */
static inline int
tx2_rpc_lane_matches(const struct tx2_rpc_lane *l, const struct tx2_rpc_lane_view *v,
    const uint8_t *replacement, unsigned count)
{
	if (v == NULL || tx2_lif_bank_overlap(l, sizeof(*l), v, sizeof(*v)) ||
	    !tx2_rpc_matches(v->state, sizeof(v->state), 1, count, count))
		return (0);
	for (unsigned i = 0; i < TX2_RPC_DESC_COUNT; i++) {
		const uint8_t *want = replacement && i == tx2_rpc_lane_slot(l) ? replacement : l->slots[i];

		for (unsigned j = 0; j < TX2_RPC_DESC_BYTES; j++)
			if (v->slots[i][j] != want[j])
				return (0);
	}
	return (1);
}

/* The passive XGS 4500r1 snapshot after five successful calls showed
 * the same page and NO_AGG_DMA on slots 0..4, lengths 232/14/0/14/0,
 * and zeroes in slots 5..7. The owner checks the live mapping and
 * target epoch independently. Subsequent wrap is a separate test.
 */
static inline int
tx2_rpc_lane_init(struct tx2_rpc_lane *l, const struct tx2_rpc *r, uint64_t epoch,
    const struct tx2_rpc_lane_view *v)
{
	static const uint8_t lengths[] = { TX2_LIF_PLATFORM_BYTES, TX2_LIF_ENTRY_BYTES,
	    0, TX2_LIF_ENTRY_BYTES, 0 };

	if (l == NULL)
		return (EINVAL);
	if (l->phase != TX2_RPC_LANE_UNUSED || r == NULL ||
	    tx2_lif_bank_overlap(l, sizeof(*l), r, sizeof(*r)) ||
	    r->completed != 5 || !r->iova || (r->iova & (TX2_RPC_PAGE_BYTES - 1)) ||
	    r->iova > UINT64_MAX - TX2_RPC_PAGE_BYTES ||
	    (r->iova >= 0xfee00000ULL && r->iova < 0xfef00000ULL) ||
	    tx2_lif_bank_init(&l->bank, r, epoch))
		goto failed;
	l->iova = r->iova;
	l->seed = r->seed;
	for (unsigned i = 0; i < TX2_RPC_DESC_COUNT; i++) {
		for (unsigned j = 0; j < TX2_RPC_DESC_BYTES; j++)
			l->slots[i][j] = 0;
		if (i < 5)
			tx2_rpc_lane_desc(l->slots[i], l->iova, lengths[i]);
	}
	if (!tx2_rpc_lane_matches(l, v, NULL, 5))
		goto failed;
	l->phase = TX2_RPC_LANE_IDLE;
	return (0);
failed:
	tx2_rpc_lane_stop(l);
	return (EPROTO);
}

static inline int
tx2_rpc_lane_begin(struct tx2_rpc_lane *l, const struct tx2_lif_evidence *e)
{
	if (l == NULL)
		return (EINVAL);
	if (l->phase != TX2_RPC_LANE_IDLE || tx2_lif_bank_overlap(l, sizeof(*l), e, sizeof(*e)) ||
	    tx2_lif_bank_begin(&l->bank, e, &l->call)) {
		tx2_rpc_lane_stop(l);
		return (EPERM);
	}
	l->phase = TX2_RPC_LANE_READY;
	return (0);
}

/* Recheck the next fixed request against the owner's current evidence.
 * The only inputs to the descriptor are the original page and this call.
 */
static inline int
tx2_rpc_lane_call_valid(const struct tx2_rpc_lane *l, const struct tx2_lif_evidence *e)
{
	static const unsigned cmds[] = { TX2_LIF_READ, TX2_LIF_ADD, TX2_LIF_READ, TX2_LIF_PPORT };
	const struct tx2_lif_bank_call *c = &l->call;
	const struct tx2_lif_bank *b = &l->bank;
	struct tx2_lif_request want = { 0 };
	unsigned step = (b->completed - 1U) % 4;

	if (b->completed < 5 || b->completed >= TX2_RPC_LANE_CALLS || b->phase != TX2_LIF_BANK_PENDING ||
	    (unsigned)b->plan.phase != TX2_LIF_WAIT_EMPTY + step ||
	    !tx2_lif_bank_same_platform(&b->platform, &b->plan.platform) ||
	    !tx2_lif_evidence_valid(&b->plan.port) || tx2_lif_bank_overlap(l, sizeof(*l), e, sizeof(*e)) ||
	    !tx2_lif_bank_guard(b, e, step) || e->jack != b->plan.port.jack ||
	    e->target_epoch != b->plan.port.target_epoch || !tx2_lif_bank_same_mac(e->mac, b->plan.port.mac) ||
	    c->jack != e->jack || c->iface != tx2_lif_ids[e->jack - 1] || c->sequence != b->completed + 1 ||
	    c->request.cmd != cmds[step] || c->capacity != (cmds[step] == TX2_LIF_READ ? TX2_LIF_ENTRY_BYTES : 0))
		return (0);
	if (cmds[step] == TX2_LIF_READ) {
		if (!tx2_lif_read_request(&b->platform, c->iface, &want))
			return (0);
	} else if (cmds[step] == TX2_LIF_ADD) {
		want.len = 18;
		want.data[1] = (uint8_t)(c->iface << 4);
		for (unsigned i = 0; i < 6; i++)
			want.data[4 + i] = e->mac[i];
		want.data[10] = (uint8_t)TX2_LIF_MTU;
		want.data[11] = TX2_LIF_MTU >> 8;
		want.data[12] = TX2_LIF_FLAGS;
		want.data[14] = 1;
		want.data[16] = 0xff;
	} else {
		want.len = 4;
		want.data[0] = (uint8_t)c->iface;
		want.data[2] = (uint8_t)e->tag;
		want.data[3] = (uint8_t)(e->tag >> 8);
	}
	for (unsigned i = 0; i < sizeof(want.data); i++)
		if (c->request.data[i] != want.data[i])
			return (0);
	return (c->request.len == want.len);
}

static inline int
tx2_rpc_lane_page(const struct tx2_rpc_lane *l, const struct tx2_rpc_page *page,
    const struct tx2_lif_evidence *e, const struct tx2_rpc_lane_view *v)
{
	return (page && page->data && page->len == TX2_RPC_PAGE_BYTES && page->confirmed == 1 &&
	    page->iova == l->iova && !tx2_lif_bank_overlap(page->data, page->len, page, sizeof(*page)) &&
	    !tx2_lif_bank_overlap(page->data, page->len, l, sizeof(*l)) &&
	    !tx2_lif_bank_overlap(page->data, page->len, e, sizeof(*e)) &&
	    !tx2_lif_bank_overlap(page->data, page->len, v, sizeof(*v)));
}

/* Only consume post on success. Sync the page, stage both descriptor
 * words and obtain a fresh snapshot before tx2_rpc_lane_staged().
 */
static inline int
tx2_rpc_lane_prepare(struct tx2_rpc_lane *l, const struct tx2_lif_evidence *e,
    const struct tx2_rpc_lane_view *v, const struct tx2_rpc_page *page, struct tx2_rpc_post *post)
{
	if (l == NULL)
		return (EINVAL);
	if (post == NULL || tx2_lif_bank_overlap(post, sizeof(*post), l, sizeof(*l)) ||
	    tx2_lif_bank_overlap(post, sizeof(*post), page, sizeof(*page)) ||
	    tx2_lif_bank_overlap(post, sizeof(*post), e, sizeof(*e)) ||
	    tx2_lif_bank_overlap(post, sizeof(*post), v, sizeof(*v)) ||
	    (page && tx2_lif_bank_overlap(post, sizeof(*post), page->data, page->len)))
		goto failed;
	*post = (struct tx2_rpc_post){ 0 };
	if (l->phase != TX2_RPC_LANE_READY || !tx2_rpc_lane_call_valid(l, e) ||
	    !tx2_rpc_lane_matches(l, v, NULL, l->bank.completed) || !tx2_rpc_lane_page(l, page, e, v))
		goto failed;
	for (unsigned i = 0; i < TX2_RPC_PAGE_BYTES; i++)
		page->data[i] = 0;
	page->data[0] = (uint8_t)l->call.capacity;
	page->data[3] = l->call.request.cmd;
	for (unsigned i = 0; i < l->call.request.len; i++)
		page->data[TX2_RPC_HEADER_BYTES + i] = l->call.request.data[i];
	tx2_rpc_lane_desc(post->desc, l->iova, l->call.request.len);
	post->offset = TX2_RPC_DESC_OFF + tx2_rpc_lane_slot(l) * TX2_RPC_DESC_BYTES;
	post->posted = l->call.sequence;
	l->phase = TX2_RPC_LANE_STAGED;
	return (0);
failed:
	tx2_rpc_lane_stop(l);
	return (EPROTO);
}

static inline int
tx2_rpc_lane_staged(struct tx2_rpc_lane *l, const struct tx2_rpc_lane_view *v)
{
	uint8_t desc[TX2_RPC_DESC_BYTES];

	if (l == NULL)
		return (EINVAL);
	tx2_rpc_lane_desc(desc, l->iova, l->call.request.len);
	if (l->phase != TX2_RPC_LANE_STAGED || !tx2_rpc_lane_matches(l, v, desc, l->bank.completed)) {
		tx2_rpc_lane_stop(l);
		return (EPROTO);
	}
	l->phase = TX2_RPC_LANE_PENDING;
	return (0);
}

/* Read only the state block while the target owns the page and slot.
 * A fast completion may already be visible on the first observation.
 * EINPROGRESS allows another poll within the same deadline, never a post.
 */
static inline int
tx2_rpc_lane_progress(struct tx2_rpc_lane *l, const uint8_t *state, size_t n)
{
	if (l == NULL)
		return (EINVAL);
	if (l->phase == TX2_RPC_LANE_PENDING) {
		unsigned seq = l->bank.completed + 1;

		if (tx2_rpc_matches(state, n, 1, seq, seq - 1))
			return (EINPROGRESS);
		if (tx2_rpc_matches(state, n, 1, seq, seq)) {
			l->phase = TX2_RPC_LANE_REPLIED;
			return (0);
		}
	}
	tx2_rpc_lane_stop(l);
	return (EPROTO);
}

/* Call only after progress returned zero, bus mastering is off, the
 * owner verified drain and the RPC page was synchronized for CPU access.
 * rpc_cmd_put 0x10d4-0x1160 increments the seed once or twice and appends
 * the first LE32 plus the new done count after the padded reply.
 */
static inline int
tx2_rpc_lane_complete(struct tx2_rpc_lane *l, const struct tx2_lif_evidence *e,
    const struct tx2_rpc_lane_view *v, const struct tx2_rpc_page *page)
{
	struct tx2_lif_bank_call next;
	uint8_t desc[TX2_RPC_DESC_BYTES];
	const uint8_t *p;
	unsigned slot, seq, len, trailer;
	uint16_t seed, delta;

	if (l == NULL)
		return (EINVAL);
	if (l->phase != TX2_RPC_LANE_REPLIED || !tx2_rpc_lane_call_valid(l, e) ||
	    !tx2_rpc_lane_page(l, page, e, v))
		goto failed;
	slot = tx2_rpc_lane_slot(l);
	seq = l->call.sequence;
	len = l->call.capacity;
	tx2_rpc_lane_desc(desc, l->iova, (uint8_t)len);
	if (!tx2_rpc_lane_matches(l, v, desc, seq))
		goto failed;
	p = page->data;
	seed = tx2_nwa_le16(p + 4);
	delta = (uint16_t)(seed - l->seed);
	trailer = TX2_RPC_HEADER_BYTES + ((len + 3U) & ~3U);
	if (tx2_nwa_le16(p) || p[2] != 1 || p[3] != l->call.request.cmd ||
	    (delta != 1 && delta != 2) || tx2_nwa_le16(p + 6) != len ||
	    tx2_nwa_le32(p + trailer) != tx2_nwa_le32(p) + seq)
		goto failed;
	/* As in tx2_exchange_sync, allow padding and original request
	 * residues, but never a write beyond the largest legal transaction.
	 */
	for (unsigned i = 28; i < TX2_RPC_PAGE_BYTES; i++)
		if (p[i])
			goto failed;
	if (tx2_lif_bank_step(&l->bank, e, seq, p[3], 0, p + TX2_RPC_HEADER_BYTES, len, &next))
		goto failed;
	for (unsigned i = 0; i < TX2_RPC_DESC_BYTES; i++)
		l->slots[slot][i] = desc[i];
	l->seed = seed;
	l->call = next;
	if (seq == TX2_RPC_LANE_CALLS)
		l->phase = TX2_RPC_LANE_FINISHED;
	else
		l->phase = next.sequence ? TX2_RPC_LANE_READY : TX2_RPC_LANE_IDLE;
	return (0);
failed:
	tx2_rpc_lane_stop(l);
	return (EPROTO);
}

#endif
