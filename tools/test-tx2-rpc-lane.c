/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic XGS 4500r1 LO ring and one ordinary byte array. No hardware.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_rpc_lane.h"

#define PAGE_IOVA       0x12345000ULL

struct fixture {
	struct tx2_rpc_lane lane;
	struct tx2_rpc_lane_view view;
	struct tx2_lif_evidence e;
	uint8_t bytes[4096];
};

static const unsigned commands[] = { 37, 3, 37, 5 };
static const unsigned lengths[] = { 12, 18, 12, 4 };

static struct tx2_lif_evidence
port(unsigned jack)
{
	return ((struct tx2_lif_evidence){
		.target_epoch = 99, .jack = jack, .tag = tx2_ports_hypothesis[jack - 1],
		.up_after = 1U << (jack - 1), .mac = { 2, 0, 0, 0, 0, (uint8_t)jack },
		.fresh_target = 1, .exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
	});
}

static struct tx2_rpc_page
page_for(struct fixture *f)
{
	return ((struct tx2_rpc_page){ f->bytes, sizeof(f->bytes), PAGE_IOVA, 1 });
}

static void
profile(uint8_t *p, const struct tx2_lif_evidence *e)
{
	memcpy(p, e->mac, 6);
	memcpy(p + 6, (const uint8_t[]){ 220, 5, 10, 0, 0, 0, 0x0a, 0 }, 8);
}

static struct tx2_rpc
first(struct fixture *f)
{
	const struct tx2_lif_platform platform = { 3, 18, 128, 1, 1, 16, 15 };
	struct tx2_rpc r = {
		.phase = TX2_RPC_FINISHED, .completed = 5, .cmd = 5, .iface = 4,
		.iova = PAGE_IOVA, .seed = 65534, .platform = platform,
		.plan = { TX2_LIF_ACKED, platform, port(1) }
	};
	static const uint8_t initial[] = { 232, 14, 0, 14, 0 };

	memset(f, 0, sizeof(*f));
	profile(r.readback, &r.plan.port);
	assert(tx2_lif_read_decode(0, r.readback, 14, &r.entry));
	memcpy(f->view.state, tx2_rpc_lo.data, sizeof(f->view.state));
	f->view.state[7] = 1;
	f->view.state[72] = f->view.state[80] = 5;
	for (unsigned i = 0; i < 5; i++) {
		memcpy(f->view.slots[i], (const uint8_t[]){ 0, 0x50, 0x34, 0x12 }, 4);
		f->view.slots[i][8] = initial[i];
		f->view.slots[i][10] = 2;
	}
	return (r);
}

static void
stopped(const struct tx2_rpc_lane *l, unsigned completed)
{
	assert(l->phase == TX2_RPC_LANE_STOPPED && l->bank.phase == TX2_LIF_BANK_STOPPED);
	assert(!l->call.sequence && l->bank.completed == completed);
}

static void
reject_init(struct tx2_rpc r, const struct tx2_rpc_lane_view *v)
{
	struct tx2_rpc_lane l = { 0 };

	assert(tx2_rpc_lane_init(&l, &r, 99, v));
	assert(l.phase == TX2_RPC_LANE_STOPPED && !l.call.sequence);
	assert(tx2_rpc_lane_init(&l, &r, 99, v));
}

static void
init_test(void)
{
	struct fixture f;
	struct tx2_rpc r = first(&f), bad;
	struct tx2_rpc_lane_view v;
	static const uint64_t invalid[] = { 0, 1, PAGE_IOVA + 1, 0xfee00000ULL, UINT64_MAX - 4095 };

	assert(tx2_rpc_lane_init(NULL, &r, 99, &f.view) == EINVAL);
	reject_init(r, NULL);
	for (unsigned i = 0; i < 232; i++) {
		v = f.view;
		v.state[i] ^= 0x80;
		reject_init(r, &v);
	}
	for (unsigned i = 0; i < 128; i++) {
		v = f.view;
		v.slots[i / 16][i % 16] ^= 1;
		reject_init(r, &v);
	}
	for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		bad = r;
		bad.iova = invalid[i];
		reject_init(bad, &f.view);
	}
	bad = r;
	bad.completed = 1;
	reject_init(bad, &f.view);
	bad = r;
	bad.plan.port.target_epoch++;
	reject_init(bad, &f.view);
	v = f.view;
	for (unsigned i = 0; i < 5; i++)
		v.slots[i][8] = i == 0 ? 0 : (uint8_t)lengths[i - 1];
	reject_init(r, &v);		/* The original request lengths are stale. */
}

static void
reject_prepare(struct tx2_rpc_lane l, const struct tx2_lif_evidence *e, const struct tx2_rpc_lane_view *v,
    const struct tx2_rpc_page *page)
{
	struct tx2_rpc_post post;
	unsigned completed = l.bank.completed;

	memset(&post, 0xa5, sizeof(post));
	assert(tx2_rpc_lane_prepare(&l, e, v, page, &post));
	stopped(&l, completed);
	assert(!post.posted && !post.offset);
	assert(tx2_rpc_lane_prepare(&l, e, v, page, &post));
}

static void
prepare_test(struct fixture *f)
{
	struct tx2_rpc_lane l;
	struct tx2_rpc_lane_view v;
	struct tx2_rpc_page p = page_for(f), bad;
	struct tx2_lif_evidence changed = f->e;

	reject_prepare(f->lane, NULL, &f->view, &p);
	reject_prepare(f->lane, &f->e, NULL, &p);
	reject_prepare(f->lane, &f->e, &f->view, NULL);
	changed.mac[2] ^= 1;
	reject_prepare(f->lane, &changed, &f->view, &p);
	bad = p;
	bad.confirmed = 0;
	reject_prepare(f->lane, &f->e, &f->view, &bad);
	bad = p;
	bad.len--;
	reject_prepare(f->lane, &f->e, &f->view, &bad);
	bad = p;
	bad.iova += 4096;
	reject_prepare(f->lane, &f->e, &f->view, &bad);
	for (unsigned i = 0; i < sizeof(l.call.request); i++) {
		l = f->lane;
		((uint8_t *)&l.call.request)[i] ^= 1;
		reject_prepare(l, &f->e, &f->view, &p);
	}
	l = f->lane;
	l.call.sequence += 8;
	reject_prepare(l, &f->e, &f->view, &p);
	l = f->lane;
	l.call.capacity++;
	reject_prepare(l, &f->e, &f->view, &p);
	v = f->view;
	v.state[80]--;
	reject_prepare(f->lane, &f->e, &v, &p);
	for (unsigned i = 0; i < 128; i++) {
		v = f->view;
		v.slots[i / 16][i % 16] ^= 1;
		reject_prepare(f->lane, &f->e, &v, &p);
	}
	v = f->view;
	memset(v.slots[f->lane.bank.completed % 8], 0, 16);
	reject_prepare(f->lane, &f->e, &v, &p);
}

static void
stage(struct fixture *f, unsigned seq)
{
	struct tx2_rpc_lane *l = &f->lane, copy;
	struct tx2_rpc_page p = page_for(f);
	struct tx2_rpc_post post;
	struct tx2_rpc_lane_view v;
	unsigned idx = (seq - 1) % 8, k = (seq - 2) % 4;
	uint8_t expected[4096] = { 0 };
	uint8_t desc[16] = { 0, 0x50, 0x34, 0x12, [10] = 2 };

	memset(f->bytes, 0xa5, sizeof(f->bytes));
	if (seq >= 9 && seq <= 12)
		prepare_test(f);
	for (unsigned i = 0; i < sizeof(f->bytes); i++)
		assert(f->bytes[i] == 0xa5);
	assert(l->phase == TX2_RPC_LANE_READY && l->call.sequence == seq);
	assert(!tx2_rpc_lane_prepare(l, &f->e, &f->view, &p, &post));
	assert(l->phase == TX2_RPC_LANE_STAGED && post.posted == seq && post.offset == 4096 + 16 * idx);
	desc[8] = (uint8_t)lengths[k];
	assert(!memcmp(post.desc, desc, 16));
	expected[0] = commands[k] == 37 ? 14 : 0;
	expected[3] = (uint8_t)commands[k];
	memcpy(expected + 8, l->call.request.data, lengths[k]);
	assert(!memcmp(f->bytes, expected, sizeof(expected)));
	reject_prepare(*l, &f->e, &f->view, &p);
	copy = *l;
	assert(tx2_rpc_lane_staged(&copy, &f->view)); /* No descriptor write yet. */
	stopped(&copy, seq - 1);
	memcpy(f->view.slots[idx], post.desc, 16);
	for (unsigned i = 0; i < 128 && seq == 9; i++) {
		v = f->view;
		v.slots[i / 16][i % 16] ^= 1;
		copy = *l;
		assert(tx2_rpc_lane_staged(&copy, &v));
		stopped(&copy, seq - 1);
	}
	copy = *l;
	v = f->view;
	v.state[72]++;
	assert(tx2_rpc_lane_staged(&copy, &v));
	assert(!tx2_rpc_lane_staged(l, &f->view));
	assert(l->phase == TX2_RPC_LANE_PENDING);
	copy = *l;
	assert(tx2_rpc_lane_staged(&copy, &f->view));
	stopped(&copy, seq - 1);
}

static void
progress(struct fixture *f, unsigned seq)
{
	struct tx2_rpc_lane *l = &f->lane, copy;
	uint8_t *s = f->view.state, bad[232];

	copy = *l;
	assert(tx2_rpc_lane_progress(&copy, s, 232) == EPROTO);
	stopped(&copy, seq - 1);
	s[72] = (uint8_t)seq;
	if (seq % 2 == 0) {
		assert(tx2_rpc_lane_progress(l, s, 232) == EINPROGRESS);
		assert(tx2_rpc_lane_progress(l, s, 232) == EINPROGRESS);
	}
	if (seq == 9) {
		for (unsigned i = 0; i < sizeof(bad); i++) {
			copy = *l;
			memcpy(bad, s, 232);
			bad[i] ^= 0x80;
			assert(tx2_rpc_lane_progress(&copy, bad, 232) == EPROTO);
			stopped(&copy, seq - 1);
		}
		copy = *l;
		assert(tx2_rpc_lane_progress(&copy, s, 231) == EPROTO);
		copy = *l;
		memcpy(bad, s, 232);
		bad[72] = 1;
		bad[80] = 0;
		assert(tx2_rpc_lane_progress(&copy, bad, 232) == EPROTO);
	}
	s[80] = (uint8_t)seq;
	assert(!tx2_rpc_lane_progress(l, s, 232));
	assert(l->phase == TX2_RPC_LANE_REPLIED);
	copy = *l;
	assert(tx2_rpc_lane_progress(&copy, s, 232) == EPROTO);
	stopped(&copy, seq - 1);
}

static void
reject_reply(struct tx2_rpc_lane l, const struct tx2_lif_evidence *e,
    const struct tx2_rpc_lane_view *v, const struct tx2_rpc_page *p)
{
	unsigned completed = l.bank.completed;

	assert(tx2_rpc_lane_complete(&l, e, v, p));
	stopped(&l, completed);
	assert(tx2_rpc_lane_complete(&l, e, v, p));
}

static void
reply(struct fixture *f, unsigned seq)
{
	struct tx2_rpc_lane *l = &f->lane;
	struct tx2_rpc_lane_view v;
	struct tx2_rpc_page p = page_for(f);
	struct tx2_lif_evidence e = f->e;
	unsigned idx = (seq - 1) % 8, k = (seq - 2) % 4;
	unsigned len = commands[k] == 37 ? 14 : 0, trailer = len ? 24 : 8;
	uint16_t seed = (uint16_t)(l->seed + (seq % 2 ? 1 : 2));
	uint8_t *a = f->bytes;

	/* Empty successes overwrite only the first 12 bytes. */
	memset(a, 0, trailer + 4);
	a[2] = 1;
	a[3] = (uint8_t)commands[k];
	a[4] = (uint8_t)seed;
	a[5] = (uint8_t)(seed >> 8);
	a[6] = (uint8_t)len;
	if (k == 2)
		profile(a + 8, &e);
	if (len)
		a[22] = a[23] = 0xa5;		/* Unspecified alignment padding. */
	memcpy(a + trailer, a, 4);
	a[trailer] = (uint8_t)seq;
	reject_reply(*l, &e, &f->view, &p);	/* Stale request length at +8. */
	f->view.slots[idx][8] = (uint8_t)len;
	if (!k) {
		struct tx2_rpc_lane no_residue = *l;

		assert(l->bank.retained_flags);
		no_residue.bank.retained_flags = 0;
		a[20] = 10;
		reject_reply(no_residue, &e, &f->view, &p);
		a[21] = 1;
		reject_reply(*l, &e, &f->view, &p);
		a[21] = 0;
		for (unsigned j = 1; j < 256; j++) {
			if (j == 10)
				continue;
			a[20] = (uint8_t)j;
			reject_reply(*l, &e, &f->view, &p);
		}
		a[20] = seq % 8 == 6 ? 10 : 0;
	}
	for (unsigned i = 0; i < 128 && seq == 9; i++) {
		v = f->view;
		v.slots[i / 16][i % 16] ^= 1;
		reject_reply(*l, &e, &v, &p);
	}
	for (unsigned i = 0; i < trailer + 4; i++) {
		if (len && i >= 20 && i < 24)
			continue;
		a[i] ^= 0x80;
		reject_reply(*l, &e, &f->view, &p);
		a[i] ^= 0x80;
	}
	a[4095] = 1;
	reject_reply(*l, &e, &f->view, &p);
	a[4095] = 0;
	a[28] = 1;
	reject_reply(*l, &e, &f->view, &p);
	a[28] = 0;
	for (int delta = -1; delta <= 3; delta++) {
		uint16_t bad = (uint16_t)(l->seed + delta);

		if (delta == 1 || delta == 2)
			continue;
		a[4] = (uint8_t)bad;
		a[5] = (uint8_t)(bad >> 8);
		reject_reply(*l, &e, &f->view, &p);
	}
	a[4] = (uint8_t)seed;
	a[5] = (uint8_t)(seed >> 8);
	if (seq > 8) {
		a[trailer] -= 8;	/* Previous use of the same slot. */
		reject_reply(*l, &e, &f->view, &p);
		a[trailer] += 8;
	}
	v = f->view;
	v.state[80]--;
	reject_reply(*l, &e, &v, &p);
	e.exclusive_first_writer = 0;
	reject_reply(*l, &e, &f->view, &p);
	p.confirmed = 0;
	reject_reply(*l, &f->e, &f->view, &p);
	p.confirmed = 1;
	assert(!tx2_rpc_lane_complete(l, &f->e, &f->view, &p));
	assert(l->seed == seed && l->bank.completed == seq);
	assert(!memcmp(l->slots, f->view.slots, sizeof(l->slots)));
	reject_reply(*l, &f->e, &f->view, &p);
}

static void
wrap_test(void)
{
	static const unsigned order[] = { 10, 3, 9, 8, 2, 6, 11, 12, 5, 4, 7 };
	struct fixture f;
	struct tx2_rpc r = first(&f);
	struct tx2_rpc_lane *l = &f.lane, copy;
	unsigned seq = 5;

	assert(!tx2_rpc_lane_init(l, &r, 99, &f.view));
	assert(l->seed == r.seed && l->iova == r.iova && l->bank.acked == 1);
	for (unsigned i = 0; i < 11; i++) {
		f.e = port(order[i]);
		assert(l->phase == TX2_RPC_LANE_IDLE && !l->call.sequence);
		assert(!tx2_rpc_lane_begin(l, &f.e));
		for (unsigned j = 0; j < 4; j++) {
			struct tx2_rpc_page p = page_for(&f);

			copy = *l;
			assert(tx2_rpc_lane_begin(&copy, &f.e));
			stopped(&copy, seq);
			stage(&f, ++seq);
			reject_reply(*l, &f.e, &f.view, &p);
			progress(&f, seq);
			reply(&f, seq);
		}
		assert(l->bank.acked & (1U << (order[i] - 1)));
	}
	assert(seq == 49 && l->phase == TX2_RPC_LANE_FINISHED && l->bank.acked == 0xfff);
	assert(f.view.state[72] == 49 && f.view.state[80] == 49);
	assert(tx2_rpc_lane_begin(l, &f.e));
	stopped(l, 49);
	assert(tx2_rpc_lane_init(l, &r, 99, &f.view));
}

int
main(void)
{
	init_test();
	wrap_test();
	return (0);
}
