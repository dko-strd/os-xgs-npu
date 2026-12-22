/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic CN9K ring-zero samples and scatter list bytes. No device,
 * kernel module, IOMMU mapping or DMA is needed or exercised.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_queue.h"

/* Deliberately independent of the constants in the implementation. */
static const unsigned sequence[] = {
	0x26000, 0x10010, 0x10160, 0x10000, 0x10150,
	0x10020, 0x10120, 0x10030, 0x10130, 0x10040, 0x10140,
	0x10050, 0x10100, 0x10060, 0x10110, 0x10520, 0x10510, 0x102a0, 0x103a0, 0x10500,
	0x10000, 0x10150, 0x10010, 0x10160, 0x26000
};

struct fixture {
	uint64_t words[25];
	unsigned reads;
	unsigned fail;
};

static const struct fixture empty = { .words = {
	[3] = 1ULL << 28, [4] = 1ULL << 40, [20] = 1ULL << 28, [21] = 1ULL << 40
} };

static int
sample(void *arg, unsigned reg, uint64_t *value)
{
	struct fixture *f = arg;

	assert(f->reads < 25 && reg == sequence[f->reads]);
	*value = f->words[f->reads++];
	return (f->reads == f->fail ? ETIMEDOUT : 0);
}

static void
test_offsets(void)
{
	unsigned i, matches = 0;
	uint64_t value;
	struct fixture f = empty;

	assert(TX2_RING_STRIDE == 0x20000 && TX2_EPVF_STRIDE == 16);
	assert(TX2_IQ_DESCS == 2048 && TX2_IQ_INSTR_BYTES == 64);
	for (unsigned reg = 0; reg < 0x800000; reg++) {
		if (!tx2_queue_register(reg))
			continue;
		for (i = 0; i < 20; i++)
			if (reg == sequence[i])
				break;
		assert(i < 20);
		matches++;
	}
	assert(matches == 20 && !tx2_queue_register(UINT32_MAX));
	assert(tx2_queue_read(NULL, &f, 0x10000, &value) == EINVAL && f.reads == 0);
	assert(tx2_queue_read(sample, &f, 0x10000, NULL) == EINVAL && f.reads == 0);
	assert(tx2_queue_read(sample, &f, 0x10080, &value) == EIO && f.reads == 0);
	assert(tx2_queue_read(sample, &f, 0x26010, &value) == EIO && f.reads == 0);
}

static void
test_scan(void)
{
	static const uint32_t reason[] = {
		TX2_Q_FOREIGN, TX2_Q_ENABLED, TX2_Q_ENABLED, TX2_Q_BUSY, TX2_Q_BUSY,
		TX2_Q_STORAGE, TX2_Q_STORAGE, TX2_Q_STORAGE, TX2_Q_STORAGE,
		TX2_Q_PENDING, TX2_Q_PENDING, TX2_Q_PENDING, TX2_Q_PENDING,
		TX2_Q_INTERRUPTS, TX2_Q_INTERRUPTS, TX2_Q_ISM, TX2_Q_ISM,
		TX2_Q_INTERRUPTS, TX2_Q_INTERRUPTS, TX2_Q_ISM, TX2_Q_CHANGED, TX2_Q_CHANGED,
		TX2_Q_CHANGED, TX2_Q_CHANGED, TX2_Q_CHANGED
	};
	struct tx2_queue_state q;
	struct fixture f = empty;

	assert(tx2_queue_scan(NULL, sample, &f) == EINVAL && f.reads == 0);
	assert(tx2_queue_scan(&q, sample, &f) == 0 && f.reads == 25);
	assert(q.complete && q.blocked == 0 && q.epvf == 0);
	assert(tx2_queue_scan(&q, NULL, &f) == EINVAL && !q.complete);

	f = empty;
	f.words[0] = f.words[24] = 0x800;
	f.words[8] = 16;
	f.words[3] = f.words[20] = (1ULL << 28) | 0x07000002;
	f.words[4] = f.words[21] = (1ULL << 40) | (1ULL << 36) | 0x04000642;
	assert(tx2_queue_scan(&q, sample, &f) == 0 && q.complete && f.reads == 25);
	assert(q.epvf == 0x800 && q.out.size == 16 && q.in.size == 0);
	assert(q.in.control == f.words[3] && q.out.control == f.words[4]);

	for (unsigned i = 0; i < 25; i++) {
		f = empty;
		f.fail = i + 1;
		assert(tx2_queue_scan(&q, sample, &f) == EIO && !q.complete && f.reads == i + 1);
		f = empty;
		f.words[i] = UINT64_MAX;
		if (i == 13 || i == 14) {
			assert(tx2_queue_scan(&q, sample, &f) == EBUSY && q.complete && f.reads == 25);
			assert(q.blocked == TX2_Q_INTERRUPTS);
		} else {
			assert(tx2_queue_scan(&q, sample, &f) == EIO && !q.complete && f.reads == i + 1);
		}
		for (unsigned bit = 0; bit < 64; bit++) {
			f = empty;
			f.words[i] ^= 1ULL << bit;
			if (i == 8 && bit == 4) {
				assert(tx2_queue_scan(&q, sample, &f) == 0 && q.complete);
				continue;
			}
			assert(tx2_queue_scan(&q, sample, &f) == EBUSY);
			if (i == 0 && bit == 11)
				assert(q.blocked == TX2_Q_CHANGED);
			else if ((i == 3 && bit != 28) || (i == 4 && bit != 40))
				assert(q.blocked == TX2_Q_CONTROL || q.blocked == TX2_Q_CHANGED);
			else
				assert(q.blocked == reason[i]);
			assert(f.reads == (q.complete ? 25U : (i == 0 ? 1U : 5U)));
		}
	}
	f = empty;
	f.words[5] = 0x2000;
	f.words[10] = 0x100000000ULL;
	f.words[15] = 1;
	f.words[18] = 1ULL << 63;
	assert(tx2_queue_scan(&q, sample, &f) == EBUSY && q.complete);
	assert(q.blocked == (TX2_Q_STORAGE | TX2_Q_PENDING | TX2_Q_ISM | TX2_Q_INTERRUPTS));
	assert(q.in.base == 0x2000 && q.out.base == 0 && q.out.dbell == (1ULL << 32));
	assert(q.in.ism == 1 && q.out.moderation == (1ULL << 63));
}

static _Alignas(4096) struct {
	uint8_t before[4096];
	struct tx2_oq_desc entries[4096];
	uint8_t after[4096];
} arena;

static void
test_list(unsigned stride)
{
	const uint64_t start = 0x102030405000ULL;
	const size_t bytes = 4096U * stride;
	struct tx2_oq_desc *list = arena.entries;
	const uint8_t *raw = (const uint8_t *)list;
	uint64_t addr;

	assert(TX2_OQ_DESCS == 4096 && TX2_OQ_BUFSIZE == 1602);
	memset(&arena, 0xa5, sizeof(arena));
	assert(tx2_queue_fill_oq(NULL, 4096, start, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq((struct tx2_oq_desc *)(void *)(raw + 8), 4096, start, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4095, start, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4097, start, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, SIZE_MAX, start, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, start, bytes - 1, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, start, bytes + 1, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, start, SIZE_MAX, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, 0, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, UINT64_MAX - bytes + 1, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, 0xfee00000, bytes, stride) == EINVAL);
	assert(tx2_queue_fill_oq(list, 4096, 0xfee01000 - bytes, bytes, stride) == EINVAL);
	for (unsigned i = 1; i < 4096; i++)
		assert(tx2_queue_fill_oq(list, 4096, start + i, bytes, stride) == EINVAL);
	for (unsigned i = 0; i <= 8192; i++)
		if (i != 2048 && i != 4096)
			assert(tx2_queue_fill_oq(list, 4096, start, 4096U * i, i) == EINVAL);
	for (size_t i = 0; i < sizeof(arena); i++)
		assert(((const uint8_t *)&arena)[i] == 0xa5);

	assert(tx2_queue_fill_oq(list, 4096, 0xfee00000 - bytes, bytes, stride) == 0);
	assert(tx2_queue_fill_oq(list, 4096, 0xfef00000, bytes, stride) == 0);
	assert(tx2_queue_fill_oq(list, 4096, start, bytes, stride) == 0);
	for (unsigned i = 0; i < 4096; i++) {
		addr = start + i * stride;
		assert(addr + 1602 <= start + bytes && (addr & 4095) + 1602 <= 4096);
		for (unsigned j = 0; j < 8; j++) {
			assert(raw[16 * i + j] == (uint8_t)(addr >> (8 * j)));
			assert(raw[16 * i + j + 8] == 0);
		}
		assert(arena.before[i] == 0xa5 && arena.after[i] == 0xa5);
	}
}

int
main(void)
{
	test_offsets();
	test_scan();
	test_list(2048);
	test_list(4096);
	return (0);
}
