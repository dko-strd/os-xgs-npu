/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Suspended TX2 interfaces. Synthetic inventory and detach callbacks only.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_keep.h"

#define ALL     0xfffU
#define SPARSE  0x881U

struct fixture {
	struct tx2_keep k;
	struct tx2_keep_view v;
	struct tx2_port_bindings measured;
	struct tx2_lif_bank bank;
	struct tx2_nwa_init list;
	struct tx2_attr_set inventory;
	uint8_t peer[6];
};

static void
profile(struct fixture *f, unsigned mask)
{
	static const uint16_t records[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};
	static const uint16_t tags[12] = {
		0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
	};

	memset(f, 0, sizeof(*f));
	f->peer[0] = 2;
	f->peer[5] = 42;
	f->v = (struct tx2_keep_view){
		.measured = &f->measured, .bank = &f->bank, .list = &f->list,
		.inventory = &f->inventory, .peer = f->peer, .epoch = 91,
		.packet = 0x404007, .jack = 1, .windows = 18, .session = 2
	};
	f->list.count = 18;
	f->list.mux_count = 1;
	for (unsigned i = 0; i < 18; i++) {
		f->list.ports[i].tag = records[i];
		f->list.ports[i].flags = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);
		f->list.ports[i].max_mtu = 9182;
	}
	f->inventory = (struct tx2_attr_set){
		.attempted = true, .valid = true, .length = { 16, 12, 12, 20 },
		.requests = 48, .receipts = 48, .released = 48, .completed = 48
	};
	f->bank = (struct tx2_lif_bank){
		.phase = TX2_LIF_BANK_READY, .completed = 1, .target_epoch = 91,
		.platform = { 3, 18, 128, 1, 1, 16, 15 }, .acked = mask
	};
	/* Bind in reverse order. Saved addresses must stay indexed by jack. */
	for (unsigned jack = 12; jack; jack--) {
		unsigned i = jack - 1;

		f->inventory.ports[i] = (struct tx2_port_attrs){
			.tag = tags[i], .fields = 4, .type = i < 8 ? 0 : 3,
			.mac = { 2, 0, 0, 0, 0, jack },
			.autoneg = i < 8, .speed = i < 8 ? 0 : 10000, .duplex = i >= 8
		};
		if (!(mask & (1U << i)))
			continue;
		f->bank.ports[i] = (struct tx2_lif_evidence){
			.target_epoch = 91, .jack = jack, .tag = tags[i], .up_after = 1U << i,
			.exclusive_first_writer = 1, .fresh_target = 1, .isolated_link = 1, .unique_mac = 1
		};
		memcpy(f->bank.ports[i].mac, f->inventory.ports[i].mac, 6);
		f->bank.completed += 4;
		f->measured.ports[f->measured.count++] = (struct tx2_frame_port){ .jack = jack, .tag = tags[i] };
	}
}

static void
save(struct fixture *f, unsigned mask)
{
	profile(f, mask);
	assert(!tx2_keep_save(&f->k, &f->v, mask));
	assert(tx2_keep_same(&f->k, &f->v, mask, false));
	assert(tx2_keep_same(&f->k, &f->v, mask, true));
	assert(tx2_keep_save(&f->k, &f->v, mask) == EBUSY);
}

static void
masks(void)
{
	struct fixture f;

	for (unsigned mask = 0; mask <= ALL; mask++) {
		profile(&f, mask);
		for (unsigned j = 0; j < 12; j++) {
			bool allowed = (mask & 1) && mask != 1 && (mask & (1U << j));
			struct tx2_keep k = { 0 };

			f.v.jack = j + 1;
			assert(tx2_keep_valid(&f.v) == allowed);
			assert(tx2_keep_save(&k, &f.v, mask) == (allowed ? 0 : EPERM));
			assert(tx2_keep_same(&k, &f.v, mask, false) == allowed);
			assert(tx2_keep_same(&k, &f.v, mask, true) == allowed);
			assert(k.selected == (allowed ? mask : 0) && k.remaining == k.selected);
		}
	}
	profile(&f, SPARSE);
	f.v.packet = (1ULL << 36) - 1;
	assert(!tx2_keep_save(&f.k, &f.v, SPARSE));
	assert(!memcmp(f.k.peer, f.peer, 6));
	for (unsigned i = 0; i < 12; i++)
		assert(!memcmp(f.k.mac[i], f.inventory.ports[i].mac, 6));
	for (unsigned bit = 0; bit <= 12; bit++) {
		unsigned wrong = SPARSE ^ (1U << bit);
		struct tx2_keep k = { 0 };

		assert(tx2_keep_save(&k, &f.v, wrong) == EPERM && !k.selected);
		assert(!tx2_keep_same(&f.k, &f.v, wrong, true));
		assert(!tx2_keep_same(&f.k, &f.v, wrong, false));
	}
}

static void
invalid(void)
{
	struct fixture f;

	assert(!tx2_keep_valid(NULL) && !tx2_keep_same(NULL, NULL, 0, false));
	for (unsigned i = 0; i < 29; i++) {
		struct tx2_keep fresh = { 0 };

		save(&f, SPARSE);
		switch (i) {
		case 0: f.v.measured = NULL; break;
		case 1: f.v.bank = NULL; break;
		case 2: f.v.list = NULL; break;
		case 3: f.v.inventory = NULL; break;
		case 4: f.v.peer = NULL; break;
		case 5: f.v.pending = 2; break;
		case 6: f.v.jack = 0; break;
		case 7: f.v.jack = 13; break;
		case 8: f.v.epoch = 0; break;
		case 9: f.v.windows = 0; break;
		case 10: f.v.session = 0; break;
		case 11: f.v.packet = 0x404006; break;
		case 12: f.v.packet = 1ULL << 36; break;
		case 13: f.peer[0] |= 1; break;
		case 14: memset(f.peer, 0, 6); break;
		case 15: f.measured.count = 13; break;
		case 16: f.measured.ports[0].tag++; break;
		case 17: f.measured.ports[1].jack = 1; break;
		case 18: f.bank.acked ^= 2; break;
		case 19: f.bank.completed--; break;
		case 20: f.bank.ports[7].target_epoch++; break;
		case 21: f.bank.ports[11].isolated_link = 0; break;
		case 22: f.bank.phase = TX2_LIF_BANK_PENDING; break;
		case 23: f.list.mux_count++; break;
		case 24: f.list.ports[3].max_mtu--; break;
		case 25: f.inventory.receipts--; break;
		case 26: f.inventory.ports[2].fields--; break;
		case 27: f.inventory.ports[10].type = 0; break;
		case 28: memcpy(f.inventory.ports[9].mac, f.inventory.ports[8].mac, 6); break;
		}
		assert(!tx2_keep_valid(&f.v));
		assert(tx2_keep_save(&fresh, &f.v, SPARSE) == EPERM && !fresh.selected);
		assert(!tx2_keep_same(&f.k, &f.v, SPARSE, false));
		assert(!tx2_keep_same(&f.k, &f.v, SPARSE, true));
	}
}

static void
identity(void)
{
	struct fixture f, saved;

	save(&saved, SPARSE);
	for (unsigned i = 0; i < 9; i++) {
		profile(&f, SPARSE);
		assert(tx2_keep_same(&saved.k, &f.v, SPARSE, false));
		switch (i) {
		case 0: f.v.windows++; break;
		case 1: f.v.session++; break;
		case 2: f.v.packet++; break;
		case 3: f.v.jack = 12; break;
		case 4: f.peer[4]++; break;
		case 5: f.bank.platform.num_workers--; break;
		case 6: f.bank.platform.num_vfs--; break;
		case 7: profile(&f, ALL); break;
		case 8:
			f.bank.target_epoch = ++f.v.epoch;
			for (unsigned j = 0; j < 12; j++)
				if (SPARSE & (1U << j))
					f.bank.ports[j].target_epoch = f.v.epoch;
			break;
		}
		assert(tx2_keep_valid(&f.v));
		assert(!tx2_keep_same(&saved.k, &f.v, SPARSE, false));
		assert(!tx2_keep_same(&saved.k, &f.v, SPARSE, true));
	}
	/* Even a valid, consistent replacement on an unmeasured jack
	 * changes the inventory. No local address can identify the peer.
	 */
	for (unsigned j = 0; j < 12; j++) {
		save(&f, SPARSE);
		f.v.peer = f.inventory.ports[j].mac;
		assert(!tx2_keep_valid(&f.v));
		f.v.peer = f.peer;
		f.inventory.ports[j].mac[4]++;
		if (SPARSE & (1U << j))
			f.bank.ports[j].mac[4]++;
		assert(tx2_keep_valid(&f.v));
		assert(!tx2_keep_same(&f.k, &f.v, SPARSE, false));
		assert(!tx2_keep_same(&f.k, &f.v, SPARSE, true));
	}
}

enum fault { NONE, PREFLIGHT, RECHECK, DETACH };

struct handles {
	const struct tx2_keep *k;
	unsigned present, pending, checked, blocked;
	enum fault fault;
};

/* A complete pass over the remaining handles precedes any detach. */
static int
check(void *arg, unsigned j)
{
	struct handles *h = arg;
	unsigned bit;

	assert(j < 12 && h->k->remaining == h->present && !h->checked);
	bit = 1U << j;
	if (h->pending) {
		assert((h->pending & bit) && !(h->pending & (bit - 1)));
		if (h->fault == PREFLIGHT && h->blocked == bit)
			return (EBUSY);
		h->pending &= ~bit;
	} else {
		assert(h->k->releasing && (h->present & bit) && !(h->present & (bit - 1)));
		if (h->fault == RECHECK && h->blocked == bit)
			return (EBUSY);
		h->checked = bit;
	}
	return (0);
}

static int
detach(void *arg, unsigned j)
{
	struct handles *h = arg;

	assert(j < 12 && !h->pending && h->checked == (1U << j));
	assert(h->k->releasing && h->k->remaining == h->present && (h->present & h->checked));
	h->checked = 0;
	if (h->fault == DETACH && h->blocked == (1U << j))
		return (EIO);
	h->present &= ~(1U << j);
	return (0);
}

static const struct tx2_keep_ops ops = { check, detach };

static void
malformed(void)
{
	struct fixture f;
	static const struct tx2_keep_ops incomplete[] = { { NULL, detach }, { check, NULL } };
	static const unsigned bad[] = { 0, 1, 6, 0x1001, ~0U };

	save(&f, SPARSE);
	assert(tx2_keep_release(NULL, 2, &ops, NULL) == EINVAL);
	assert(tx2_keep_release(&f.k, 0, &ops, NULL) == EINVAL);
	assert(tx2_keep_release(&f.k, 2, NULL, NULL) == EINVAL);
	for (unsigned i = 0; i < 2; i++)
		assert(tx2_keep_release(&f.k, 2, &incomplete[i], NULL) == EINVAL);
	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		struct tx2_keep k = f.k;

		k.selected = k.remaining = bad[i];
		assert(!tx2_keep_same(&k, &f.v, k.remaining, true));
		assert(tx2_keep_release(&k, 2, &ops, NULL) == EINVAL);
	}
	for (unsigned i = 0; i < 3; i++) {
		struct tx2_keep k = f.k;

		k.remaining = i == 0 ? 1 : SPARSE | (i == 1 ? 2 : 0x1000);
		k.releasing = i != 0;
		assert(!tx2_keep_same(&k, &f.v, k.remaining, false));
		assert(!tx2_keep_same(&k, &f.v, k.remaining, true));
		assert(tx2_keep_release(&k, 2, &ops, NULL) == EINVAL);
	}
}

static void
teardown(unsigned mask, unsigned bit, enum fault fault)
{
	struct fixture f;
	struct handles h = { .k = &f.k, .present = mask, .pending = mask, .blocked = bit, .fault = fault };
	unsigned left = fault == PREFLIGHT ? mask : mask & ~(bit - 1);

	save(&f, mask);
	assert(tx2_keep_release(&f.k, 3, &ops, &h) == ESTALE && h.pending == mask);
	assert(tx2_keep_release(&f.k, 2, &ops, &h) == (fault == DETACH ? EIO : EBUSY));
	assert(h.present == left && f.k.remaining == left && f.k.selected == mask);
	assert(f.k.releasing == (fault != PREFLIGHT));
	assert(tx2_keep_same(&f.k, &f.v, left, false) == (fault == PREFLIGHT));
	assert(tx2_keep_same(&f.k, &f.v, left, true));
	assert(!tx2_keep_same(&f.k, &f.v, left ^ bit, true));
	assert(tx2_keep_save(&f.k, &f.v, mask) == EBUSY);

	/* A second preflight failure cannot undo the decision to release. */
	h.pending = left;
	h.fault = PREFLIGHT;
	assert(tx2_keep_release(&f.k, 2, &ops, &h) == EBUSY);
	assert(tx2_keep_same(&f.k, &f.v, left, false) == (fault == PREFLIGHT));
	h.pending = left;
	h.fault = NONE;
	assert(tx2_keep_release(&f.k, 1, &ops, &h) == ESTALE && h.pending == left);
	assert(!tx2_keep_release(&f.k, 2, &ops, &h));
	assert(!h.present && !h.pending && !h.checked && f.k.releasing && !f.k.remaining);
	assert(!tx2_keep_same(&f.k, &f.v, 0, false));
	assert(tx2_keep_release(&f.k, 2, &ops, &h) == EINVAL);
}

int
main(void)
{
	masks();
	invalid();
	identity();
	malformed();
	for (unsigned bit = 1; bit <= ALL; bit <<= 1)
		for (enum fault fault = PREFLIGHT; fault <= DETACH; fault++) {
			teardown(ALL, bit, fault);
			if (SPARSE & bit)
				teardown(SPARSE, bit, fault);
		}
	return (0);
}
