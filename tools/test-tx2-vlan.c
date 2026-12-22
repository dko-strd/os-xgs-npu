/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Single software 802.1Q header in synthetic RX and linear TX images.
 * The FreeBSD guest independently exercises live VLAN membership.
 */
#include <assert.h>
#include <string.h>

#ifndef TX2_VLAN
#define TX2_VLAN 1
#endif
#include "../contrib/octep_tx2/tx2_linear.h"

static const struct tx2_frame_port port = { .tag = 0x8446, .jack = 1 };
static const uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 };
static const uint64_t page = 0x12345000;
static struct tx2_ring_iovas rings = { .iq = 0x100000 };
static uint8_t slot[1601] = {
	[14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4,
	[82] = 2, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 0x81, 0, 0, 100, 8, 0
};
static uint8_t *const f = slot + 82;

static void
check(size_t n, int valid)
{
	static const struct tx2_linear zero;
	struct tx2_linear out;
	struct tx2_frame_rx rx;

	slot[6] = (uint8_t)((n + 74) >> 8);
	slot[7] = (uint8_t)(n + 74);
	assert(!!tx2_frame_parse_rx(slot, n + 82, &port, 1, &rx) == valid);
	assert(!tx2_frame_parse_rx(slot, n + 81, &port, 1, &rx));
	assert(!!tx2_frame_data(f, n) == valid);
	memset(&out, 0x5a, sizeof(out));
	if (!valid) {
		assert(tx2_linear_prepare(&out, &rings, page, &port, mac, f, n) != 0);
		assert(!memcmp(&out, &zero, sizeof(out)));
		return;
	}
	assert(tx2_frame_parse_rx(slot, n + 82, &port, 1, &rx));
	assert(rx.frame == f && rx.jack == 1 && rx.length == n);
	assert(!tx2_linear_prepare(&out, &rings, page, &port, mac, f, n));
	assert(out.instruction[8] == (uint8_t)(n + 90) && out.instruction[9] == (n + 90) >> 8);
	assert(out.payload[0] == 0x84 && out.payload[1] == 0x46 && out.payload[2] == 1);
	assert(!memcmp(out.payload + 66, f, n));
	assert(!tx2_linear_verify(&out, &rings, page, &port, mac, f, n));
	out.payload[66 + 15] ^= 1;
	assert(tx2_linear_verify(&out, &rings, page, &port, mac, f, n) == EPROTO);
}

static void
tagged(void)
{
	for (size_t n = 0; n <= 1519; n++)
		check(n, n >= 60 && n <= 1518);
	/* Every TCI, including all PCP and DEI values. No priority-only VLAN. */
	for (unsigned tci = 0; tci < 65536; tci++) {
		unsigned vid = tci & 4095;

		f[14] = tci >> 8;
		f[15] = tci;
		assert(!!tx2_frame_data(f, 60) == (vid != 0 && vid != 4095));
	}
	f[14] = 0;
	f[15] = 100;
	/* Exhaust the inner EtherType space, including control and stacked types. */
	for (unsigned type = 0; type < 65536; type++) {
		f[16] = type >> 8;
		f[17] = type;
		assert(!!tx2_frame_data(f, 60) ==
		    (type == 0x0800 || type == 0x0806 || type == 0x86dd));
	}
	f[16] = 0x81;
	f[17] = 0;
	check(60, 0);
	f[16] = 0x88;
	f[17] = 0xa8;
	check(60, 0);
	f[16] = 8;
	f[17] = 6;
	check(60, 1);
	f[12] = 0x88;
	f[13] = 0xa8;
	check(60, 0);
	f[12] = 8;
	f[13] = 0;
	check(1514, 1);
	for (size_t n = 1515; n <= 1518; n++)
		check(n, 0);
}

static void
multicast(void)
{
	static const uint8_t group[] = { 0x33, 0x33, 0xff, 1, 2, 3 };
	static const unsigned offsets[] = { 1, 2, 3, 4, 5, 16, 17, 18, 42, 54, 55, 56, 57 };
	struct tx2_linear out;

	memcpy(f, group, 6);
	f[12] = 0x81;
	f[13] = 0;
	f[16] = 0x86;
	f[17] = 0xdd;
	f[18] = 0x60;
	f[42] = 0xff;
	memcpy(f + 54, group + 2, 4);
	check(60, 1);
	for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		f[offsets[i]] ^= 0x10;
		assert(!tx2_frame_ipv6_multicast(f));
		assert(tx2_linear_prepare(&out, &rings, page, &port, mac, f, 60) == EACCES);
		f[offsets[i]] ^= 0x10;
	}
}

int
main(void)
{
	_Static_assert(TX2_FRAME_MAX == 1518 && TX2_FRAME_RX_PREFIX + TX2_FRAME_MAX == 1600,
	    "single VLAN RX ceiling");
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		rings.oq[i] = 0x200000U + i * 0x10000U;
	tagged();
	multicast();
	return (0);
}
