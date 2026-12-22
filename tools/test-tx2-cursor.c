/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Offline checks of retained XGS 4500r1 queue registers.
 */
#include <assert.h>

#include "../contrib/octep_tx2/tx2_cursor.h"

static void
test_observed(void)
{
	/* OQ13 and OQ14 fetched 16 pointer pairs for one and three frames. */
	assert(tx2_cursor_oq(0x0000010000000ff0ULL, 1));
	assert(tx2_cursor_oq(0x0000010000000ff0ULL, 3));
	assert(!tx2_cursor_oq(0x0000010000000ff0ULL, 17));
	assert(tx2_cursor_iq(0x4000000000ULL, 1));
	assert(tx2_cursor_pkt(0x404007, 0x404006, 1));
}

static void
test_counts(void)
{
	const uint64_t timer = 0x3fffffULL << 32;

	assert(tx2_cursor_count(0, 0));
	assert(!tx2_cursor_count(1, 0));
	assert(!tx2_cursor_count(0, 1));
	assert(!tx2_cursor_count(timer, 0));
	assert(tx2_cursor_count(1, 1));
	assert(tx2_cursor_count(timer | 3, 3));
	assert(!tx2_cursor_count(timer | 3, 1));
	assert(tx2_cursor_count(timer | UINT32_MAX, UINT32_MAX));
	for (unsigned bit = 32; bit < 64; bit++) {
		assert(tx2_cursor_count((1ULL << bit) | 1, 1) == (bit < 54));
		assert(!tx2_cursor_count(1ULL << bit, 0));
	}
}

static void
test_positions(void)
{
	uint64_t oq, iq;

	for (unsigned n = 0; n <= 4096; n++) {
		oq = ((uint64_t)(n & 4095) << 36) | (4096 - n);
		assert(tx2_cursor_oq(oq, 0));
		assert(tx2_cursor_oq(oq, n));
		assert(!tx2_cursor_oq(oq, n + 1));
		assert(!tx2_cursor_oq(oq ^ (1ULL << 32), n));
		assert(!tx2_cursor_oq(oq ^ (1ULL << 36), n));
		assert(!tx2_cursor_oq(oq ^ 1, n));
		iq = (uint64_t)(n & 2047) << 38;
		assert(tx2_cursor_iq(iq, n));
		assert(!tx2_cursor_iq(iq, n + 1));
		assert(!tx2_cursor_iq(iq | 1, n));
		assert(!tx2_cursor_iq(iq | (1ULL << 32), n));
	}
	assert(!tx2_cursor_oq(4097, 0));
	assert(!tx2_cursor_oq(UINT64_MAX, 0));
	assert(!tx2_cursor_oq(0, UINT32_MAX));
	assert(!tx2_cursor_oq(1ULL << 48, 4096));
	assert(!tx2_cursor_iq(1ULL << 49, 2048));
	assert(!tx2_cursor_iq(UINT64_MAX, UINT32_MAX));
	assert(tx2_cursor_iq(0x1ffc0ULL << 32, UINT32_MAX));
}

static void
test_packets(void)
{
	const uint64_t top = 0xfffffffffULL;

	assert(tx2_cursor_pkt(0x404006, 0x404006, 0));
	assert(tx2_cursor_pkt(0x404008, 0x404007, 1));
	assert(!tx2_cursor_pkt(0x404006, 0x404005, 1));
	assert(!tx2_cursor_pkt(0x404006, 0x404006, 1));
	assert(!tx2_cursor_pkt(0x404008, 0x404006, 1));
	assert(tx2_cursor_pkt(top, top, 0));
	assert(tx2_cursor_pkt(top, top - UINT32_MAX, UINT32_MAX));
	assert(!tx2_cursor_pkt(top + 1, top, 1));
	assert(!tx2_cursor_pkt(0, top, 1));
	assert(!tx2_cursor_pkt(0, UINT64_MAX, 1));
	assert(!tx2_cursor_pkt(top + 1, top + 1, 0));
}

static void
test_errors(void)
{
	assert(TX2_R_ERR_TYPE0 == 0x10400);
	assert(tx2_rings_offset(15, TX2_R_ERR_TYPE0) == 0x1f0400);
	assert(TX2_R_ERR_PORT_DIS == 0x800000000ULL);
	assert(tx2_cursor_stats(0));
	assert(!tx2_cursor_stats(UINT64_MAX));
	for (unsigned bit = 0; bit < 64; bit++) {
		assert(tx2_cursor_stats(1ULL << bit) == (bit == 35));
		assert(tx2_cursor_stats((1ULL << bit) | TX2_R_ERR_PORT_DIS) == (bit == 35));
	}
}

int
main(void)
{
	test_observed();
	test_counts();
	test_positions();
	test_packets();
	test_errors();
	return (0);
}
