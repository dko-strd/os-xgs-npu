/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 low-ring images. No PCI, DMA or device access.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_rpc.h"

static const uint8_t cold[232] = { [7] = 1 };
static const uint8_t configured[232] = {
	0, 0xab, 0xd3, 0xd7, 1, [88] = 0x48, [93] = 0x10, [96] = 8
};
static const struct tx2_lif_evidence observed = {
	.target_epoch = 3, .jack = 1, .tag = 0x8446, .up_after = 1,
	.mac = { 2, 0, 0, 0, 0, 0x71 },
	.fresh_target = 1, .exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
};
static const unsigned commands[] = { 36, 37, 3, 37, 5 };
static const uint8_t requests[5][18] = {
	{ 0 }, { 0, 0x40, 0, 0, 1 },
	{ 0, 0x40, 0, 0, 2, 0, 0, 0, 0, 0x71, 0xdc, 5, 10, 0, 1, 0, 255, 0 },
	{ 0, 0x40, 0, 0, 1 }, { 4, 0, 0x46, 0x84 }
};
static const uint8_t request_len[] = { 0, 12, 18, 12, 4 };
static const uint8_t reply_len[] = { 232, 14, 0, 14, 0 };
static const uint16_t seeds[] = { 65534, 65535, 0, 1, 3 };
static const unsigned trailers[] = { 240, 24, 8, 24, 8 };

struct fixture {
	struct tx2_rpc rpc;
	uint8_t state[232];
	uint8_t data[4096];
};

static struct tx2_rpc_page
page_for(struct fixture *f)
{
	return ((struct tx2_rpc_page){ f->data, sizeof(f->data), 0x123456789000ULL, 1 });
}

static void
start(struct fixture *f)
{
	struct tx2_rpc_config cfg;

	memset(f, 0, sizeof(*f));
	assert(!tx2_rpc_configure(&f->rpc, cold, sizeof(cold), &cfg));
	assert(sizeof(cfg.data) == 232 && !memcmp(cfg.data, configured, sizeof(configured)));
	memcpy(f->state, cfg.data, sizeof(f->state));
	assert(tx2_rpc_ack(&f->rpc, f->state, 232) == EINPROGRESS);
	f->state[7] = 1;
	assert(!tx2_rpc_ack(&f->rpc, f->state, 232));
	assert(f->rpc.phase == TX2_RPC_READY);
	memset(f->data, 0xa5, sizeof(f->data));
}

static void
config_test(void)
{
	struct tx2_rpc_config cfg;
	struct tx2_rpc rpc;
	uint8_t raw[234], *state = raw + 1;

	assert(tx2_rpc_configure(NULL, cold, 232, &cfg) == EINVAL);
	for (size_t n = 0; n <= 233; n++) {
		if (n == 232)
			continue;
		rpc = (struct tx2_rpc){ 0 };
		assert(tx2_rpc_configure(&rpc, cold, n, &cfg) == EINVAL);
		assert(rpc.phase == TX2_RPC_STOPPED);
		rpc = (struct tx2_rpc){ 0 };
		assert(!tx2_rpc_configure(&rpc, cold, 232, &cfg));
		assert(tx2_rpc_ack(&rpc, cfg.data, n) == EPROTO);
	}
	for (unsigned i = 0; i < 232; i++) {
		rpc = (struct tx2_rpc){ 0 };
		memcpy(state, cold, 232);
		state[i] ^= 1;
		assert(tx2_rpc_configure(&rpc, state, 232, &cfg) == EBUSY);
		assert(tx2_rpc_configure(&rpc, cold, 232, &cfg) == EALREADY);
		rpc = (struct tx2_rpc){ 0 };
		assert(!tx2_rpc_configure(&rpc, cold, 232, &cfg));
		memcpy(state, configured, 232);
		state[7] = 1;
		state[i] ^= 0x80;
		assert(tx2_rpc_ack(&rpc, state, 232) == EPROTO);
		assert(rpc.phase == TX2_RPC_STOPPED);
		state[i] ^= 0x80;
		assert(tx2_rpc_ack(&rpc, state, 232) == EPROTO);
	}
	rpc = (struct tx2_rpc){ 0 };
	assert(!tx2_rpc_configure(&rpc, cold, 232, &cfg));
	assert(tx2_rpc_ack(&rpc, cold, 232) == EPROTO);
}

/* A host request occupies just one 16-byte slot. No implicit command or POST. */
static void
prepare(struct fixture *f, unsigned i)
{
	const struct tx2_lif_evidence *proof = i == 2 || i == 4 ? &observed : NULL;
	struct tx2_rpc_page page = page_for(f);
	struct tx2_rpc_post post;
	uint8_t desc[16] = { 0, 0x90, 0x78, 0x56, 0x34, 0x12, 0, 0, request_len[i], 0, 2 };
	uint8_t header[8] = { reply_len[i], 0, 0, (uint8_t)commands[i] };

	memset(&post, 0xa5, sizeof(post));
	assert(!tx2_rpc_prepare(&f->rpc, f->state, 232, &page, commands[i], i ? 4 : 0, proof, &post));
	assert(!memcmp(post.desc, desc, 16) && post.offset == 4096 + 16 * i && post.posted == i + 1);
	assert(!memcmp(f->data, header, 8) && !memcmp(f->data + 8, requests[i], 18));
	for (unsigned j = 8 + request_len[i]; j < sizeof(f->data); j++)
		assert(f->data[j] == 0);
	assert(f->state[72] == i && f->state[80] == i && f->rpc.phase == TX2_RPC_PENDING);
	f->state[72] = (uint8_t)post.posted;
	assert(tx2_rpc_complete(&f->rpc, f->state, 232, &page) == EINPROGRESS);
}

/* Model the target independently of the transport's endian and padding helpers. */
static void
answer(struct fixture *f, unsigned i, unsigned rc)
{
	uint8_t *p = f->data;
	unsigned at = rc ? 8 : trailers[i];
	unsigned sum = rc + i + 1;

	memset(p, 0, sizeof(f->data));
	p[0] = (uint8_t)rc;
	p[1] = (uint8_t)(rc >> 8);
	p[2] = 1;
	p[3] = (uint8_t)commands[i];
	p[4] = (uint8_t)seeds[i];
	p[5] = (uint8_t)(seeds[i] >> 8);
	p[6] = rc ? 0 : reply_len[i];
	if (!rc && i == 0) {
		memcpy(p + 8, "XGS_1UL", 8);
		memcpy(p + 72, "UNKNOWN_VERSION", 16);
		memcpy(p + 136, "AMDA0203-0002", 14);
		p[200] = 3;
		p[201] = 18;
		p[202] = 128;
		p[203] = 1;
		p[236] = 1;
		p[237] = 16;
		p[238] = 12;
	} else if (!rc && (i == 1 || i == 3)) {
		if (i == 3)
			memcpy(p + 8, requests[2] + 4, 10);
		memset(p + 20, 0x55, 4); /* Unwritten tail and padding. */
	}
	p[at] = (uint8_t)sum;
	p[at + 1] = (uint8_t)(sum >> 8);
	p[at + 2] = (uint8_t)(1U + (sum >> 16));
	p[at + 3] = (uint8_t)commands[i];
	f->state[80] = (uint8_t)(i + 1);
}

static void
reject(struct fixture *f, const struct tx2_rpc_page *page, unsigned cmd, unsigned iface,
    const struct tx2_lif_evidence *proof)
{
	struct tx2_rpc rpc = f->rpc;
	struct tx2_rpc_post post;
	uint8_t data[4096], zero[16] = { 0 };

	memcpy(data, f->data, sizeof(data));
	memset(&post, 0xa5, sizeof(post));
	assert(tx2_rpc_prepare(&rpc, f->state, 232, page, cmd, iface, proof, &post) != 0);
	assert(rpc.phase == TX2_RPC_STOPPED && !memcmp(data, f->data, sizeof(data)));
	assert(!post.offset && !post.posted && !memcmp(post.desc, zero, 16));
	assert(tx2_rpc_configure(&rpc, cold, 232, NULL) == EALREADY);
}

static void
guard_test(struct fixture *f, unsigned i)
{
	struct tx2_rpc_page page = page_for(f), bad;
	struct tx2_lif_evidence changed = observed;
	unsigned cmd = commands[i], iface = i ? 4 : 0;
	const struct tx2_lif_evidence *proof = i == 2 || i == 4 ? &observed : NULL;

	reject(f, NULL, cmd, iface, proof);
	bad = page;
	bad.confirmed = 0;
	reject(f, &bad, cmd, iface, proof);
	bad = page;
	bad.data = NULL;
	reject(f, &bad, cmd, iface, proof);
	for (int delta = -1; delta <= 1; delta += 2) {
		bad = page;
		bad.len = (size_t)(4096 + delta);
		reject(f, &bad, cmd, iface, proof);
	}
	bad = page;
	bad.iova = 0;
	reject(f, &bad, cmd, iface, proof);
	bad.iova = 0x1234;
	reject(f, &bad, cmd, iface, proof);
	bad.iova = 0xfee00000;
	reject(f, &bad, cmd, iface, proof);
	bad.iova = UINT64_MAX - 4095;
	reject(f, &bad, cmd, iface, proof);
	if (i != 0) {
		bad.iova = page.iova + 4096;
		reject(f, &bad, cmd, iface, proof);
	}
	for (unsigned j = 0; j < 256; j++)
		if (j != cmd)
			reject(f, &page, j, iface, proof);
	reject(f, &page, cmd, i == 1 ? 128 : iface + 1, proof);
	reject(f, &page, cmd, iface, proof == NULL ? &observed : NULL);
	changed.exclusive_first_writer = 0;
	reject(f, &page, cmd, iface, &changed);
	if (i == 4) {
		changed = observed;
		changed.target_epoch++;
		reject(f, &page, cmd, iface, &changed);
		changed = observed;
		changed.mac[5]++;
		reject(f, &page, cmd, iface, &changed);
	}
	if (proof != NULL) {
		for (unsigned j = 0; j < 12; j++) {
			f->rpc.readback[j] ^= 1;
			reject(f, &page, cmd, iface, proof);
			f->rpc.readback[j] ^= 1;
		}
	}
	for (unsigned j = 0; j < 232; j++) {
		f->state[j] ^= 0x80;
		reject(f, &page, cmd, iface, proof);
		f->state[j] ^= 0x80;
	}
}

static void
fault_test(struct fixture *f, unsigned i)
{
	static const unsigned errors[] = { 1, 9, 17, 18, 31, 0x800b, 65535 };
	struct tx2_rpc_page page = page_for(f);
	struct tx2_rpc rpc;

	reject(f, &page, commands[i], i ? 4 : 0, i == 2 || i == 4 ? &observed : NULL);
	for (size_t j = 0; j < sizeof(errors) / sizeof(errors[0]); j++) {
		rpc = f->rpc;
		answer(f, i, errors[j]);
		assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EIO);
		assert(rpc.rc == errors[j] && rpc.completed == i && rpc.phase == TX2_RPC_STOPPED);
	}
	answer(f, i, 0);
	rpc = f->rpc;
	assert(tx2_rpc_complete(&rpc, f->state, 232, NULL) == EPROTO);
	rpc = f->rpc;
	page.len = 4095;
	assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
	page.len = 4096;
	rpc = f->rpc;
	f->data[6] = 0xff;
	f->data[7] = 0xff;
	assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
	answer(f, i, 0);
	if (i == 0 || i == 1) {
		unsigned at = i == 0 ? 8 : 18;

		rpc = f->rpc;
		f->data[at] ^= 0x80;
		assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
		f->data[at] ^= 0x80;
	}
	for (unsigned j = 0; j < 232; j++) {
		rpc = f->rpc;
		f->state[j] ^= 0x80;
		assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
		f->state[j] ^= 0x80;
		assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
	}
	for (unsigned j = 0; j < 12; j++) {
		unsigned at = j < 8 ? j : trailers[i] + j - 8;

		if (i == 0 && (at == 4 || at == 5))
			continue; /* No prior seed yet. */
		rpc = f->rpc;
		f->data[at] ^= 0x80;
		assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
		f->data[at] ^= 0x80;
	}
	rpc = f->rpc;
	tx2_rpc_stop(&rpc);
	assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
	rpc = f->rpc;
	page.iova += 4096;
	assert(tx2_rpc_complete(&rpc, f->state, 232, &page) == EPROTO);
}

int
main(void)
{
	struct fixture f;
	struct tx2_rpc_page page = page_for(&f);
	uint8_t stale[28];

	config_test();
	start(&f);
	for (unsigned i = 0; i < 5; i++) {
		guard_test(&f, i);
		prepare(&f, i);
		fault_test(&f, i);
		if (i == 1)
			memcpy(stale, f.data, sizeof(stale));
		if (i == 3) {
			struct tx2_rpc rpc = f.rpc;

			memcpy(f.data, stale, sizeof(stale));
			assert(tx2_rpc_complete(&rpc, f.state, 232, &page) == EPROTO);
			answer(&f, i, 0);
		}
		assert(!tx2_rpc_complete(&f.rpc, f.state, 232, &page));
		assert(f.rpc.completed == i + 1 && f.rpc.rc == 0 && f.rpc.seed == seeds[i]);
		assert(f.rpc.reply_len == reply_len[i] && f.rpc.platform.max_ifaces == 128);
	}
	assert(f.rpc.entry.mtu == 1500 && f.rpc.entry.flags == 10);
	assert(f.rpc.phase == TX2_RPC_FINISHED && f.rpc.plan.phase == TX2_LIF_ACKED);
	reject(&f, &page, 5, 4, &observed);
	assert(tx2_rpc_complete(&f.rpc, f.state, 232, &page) == EPROTO);
	return (0);
}
