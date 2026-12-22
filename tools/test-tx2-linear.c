/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic frames and device addresses. No hardware access.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_linear.h"

static const struct tx2_frame_port port1 = { .tag = 0x8446, .jack = 1 };
static const uint8_t local[6] = { 2, 0, 0, 0, 0, 1 };
static const uint8_t arp[60] = {
	2, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 8, 6,
	0, 1, 8, 0, 6, 4, 0, 2, 2, 0, 0, 0, 0, 1, 192, 0, 2, 1,
	2, 0, 0, 0, 0, 2, 192, 0, 2, 2
};
static const uint64_t page = 0x12345000;
static struct tx2_ring_iovas rings = { .iq = 0x100000 };

static void
reject(const struct tx2_ring_iovas *map, uint64_t addr, const struct tx2_frame_port *port,
    const uint8_t *mac, const uint8_t *frame, size_t len, int expected)
{
	static const struct tx2_linear zero;
	struct tx2_linear image;

	memset(&image, 0xa5, sizeof(image));
	assert(tx2_linear_verify(&image, map, addr, port, mac, frame, len) == expected);
	assert(tx2_linear_prepare(&image, map, addr, port, mac, frame, len) == expected);
	assert(!memcmp(&image, &zero, sizeof(image)));
}

static void
check_frames(void)
{
	static const uint8_t first[64] = {
		0, 0x50, 0x34, 0x12, 0, 0, 0, 0, 0x96, 0, 0, 0, 0xb0, 0x63, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0x12, 0x20
	};
	static const uint8_t prefix[66] = { 0x84, 0x46, 1 };
	struct tx2_linear one, two;
	uint8_t ip[1514];

	assert(!tx2_linear_prepare(&one, &rings, page, &port1, local, arp, sizeof(arp)));
	assert(!memcmp(one.instruction, first, sizeof(first)));
	assert(!memcmp(one.payload, prefix, sizeof(prefix)));
	assert(!memcmp(one.payload + 66, arp, sizeof(arp)));
	for (size_t i = 126; i < sizeof(one.payload); i++)
		assert(one.payload[i] == 0);

	memcpy(ip, arp, 14);
	ip[13] = 0;
	ip[14] = 0x45;
	for (size_t i = 15; i < sizeof(ip); i++)
		ip[i] = (uint8_t)i;
	for (size_t n = 60; n <= sizeof(ip); n++) {
		assert(!tx2_linear_prepare(&two, &rings, page + 4096, &port1, local, ip, n));
		assert(two.instruction[8] == (uint8_t)(n + 90));
		assert(two.instruction[9] == (n + 90) >> 8);
		assert(!memcmp(two.payload + 66, ip, n));
		assert(!tx2_linear_verify(&two, &rings, page + 4096, &port1, local, ip, n));
	}
	assert(!tx2_linear_verify(&one, &rings, page, &port1, local, arp, 60));
	assert(tx2_linear_verify(&two, &rings, page, &port1, local, ip, 1514) == EPROTO);
	assert(tx2_linear_verify(&two, &rings, page + 4096, &port1, local, ip, 1513) == EPROTO);
	ip[1513] ^= 1;
	assert(tx2_linear_verify(&two, &rings, page + 4096, &port1, local, ip, 1514) == EPROTO);
	assert(tx2_linear_verify(&one, &rings, page, &port1, local, one.payload + 66, 60) == EINVAL);
	assert(tx2_linear_verify(&one, &rings, page, &port1, one.payload + 72, arp, 60) == EINVAL);
	assert(tx2_linear_prepare(&two, &rings, page, &port1, local, two.payload + 66, 60) == EINVAL);

	/* Verify every bit, including DPTR, reserved fields and unused payload. */
	for (size_t bit = 0; bit < sizeof(one) * 8; bit++) {
		two = one;
		((uint8_t *)&two)[bit / 8] ^= (uint8_t)(1U << (bit % 8));
		assert(tx2_linear_verify(&two, &rings, page, &port1, local, arp, 60) == EPROTO);
	}
	memset(&two, 0xa5, sizeof(two));
	assert(!tx2_linear_prepare(&two, &rings, page, &port1, local, arp, 60));
	assert(!memcmp(&one, &two, sizeof(one)));
}

static void
addresses(void)
{
	static const uint8_t group[6] = { 0x33, 0x33, 0xff, 0, 0, 2 };
	static const unsigned mismatch[] = { 0, 1, 2, 3, 4, 5, 14, 38, 50, 51, 52, 53 };
	struct tx2_linear out;
	uint8_t f[60];

	memcpy(f, arp, sizeof(f));
	memset(f, 255, 6);
	assert(!tx2_linear_prepare(&out, &rings, page, &port1, local, f, 60));
	assert(!tx2_linear_verify(&out, &rings, page, &port1, local, f, 60));
	f[5]--;
	reject(&rings, page, &port1, local, f, 60, EACCES);
	memset(f, 0, 6);
	reject(&rings, page, &port1, local, f, 60, EACCES);
	memcpy(f, group, 6);
	reject(&rings, page, &port1, local, f, 60, EACCES);
	f[12] = 0x86;
	f[13] = 0xdd;
	f[14] = 0x60;
	f[38] = 0xff;
	memcpy(f + 50, group + 2, 4);
	assert(!tx2_linear_prepare(&out, &rings, page, &port1, local, f, 60));
	assert(!tx2_linear_verify(&out, &rings, page, &port1, local, f, 60));
	for (unsigned i = 0; i < sizeof(mismatch) / sizeof(*mismatch); i++) {
		f[mismatch[i]] ^= 0x10;
		reject(&rings, page, &port1, local, f, 60, EACCES);
		f[mismatch[i]] ^= 0x10;
	}
	memcpy(f, arp, 6);
	assert(!tx2_linear_prepare(&out, &rings, page, &port1, local, f, 60));
	assert(!tx2_linear_verify(&out, &rings, page, &port1, local, f, 60));
	for (unsigned i = 6; i < 12; i++) {
		f[i] ^= 1;
		reject(&rings, page, &port1, local, f, 60, EACCES);
		f[i] ^= 1;
	}
	memset(f + 6, 0, 6);
	reject(&rings, page, &port1, f + 6, f, 60, EACCES);
	f[6] = 1;
	reject(&rings, page, &port1, f + 6, f, 60, EACCES);
}

static void
boundaries(void)
{
	static const unsigned unsupported[] = { 0, 0x8100, 0x88a8, 0x88cc, 0xffff };
	static const uint64_t bad[] = {
		0, 1, 0x100000, 0x11f000, 0x200000, 0x2ff000, 0x12345001,
		0xfee00000, 0xfeeff000, 0x100000000ULL, UINT64_MAX
	};
	static const uint64_t good[] = { 0x1000, 0x120000, 0x300000, 0xfedff000, 0xfef00000, 0xfffff000 };
	struct tx2_ring_iovas invalid = rings;
	struct tx2_frame_port port;
	struct tx2_linear out;
	uint8_t f[60];

	assert(tx2_linear_prepare(NULL, &rings, page, &port1, local, arp, 60) == EINVAL);
	assert(tx2_linear_verify(NULL, &rings, page, &port1, local, arp, 60) == EINVAL);
	reject(NULL, page, &port1, local, arp, 60, EINVAL);
	reject(&rings, page, NULL, local, arp, 60, EINVAL);
	reject(&rings, page, &port1, NULL, arp, 60, EINVAL);
	reject(&rings, page, &port1, local, NULL, 60, EINVAL);
	for (size_t n = 0; n < 60; n++)
		reject(&rings, page, &port1, local, arp, n, EMSGSIZE);
	reject(&rings, page, &port1, local, arp, 1515, EMSGSIZE);
	reject(&rings, page, &port1, local, arp, SIZE_MAX, EMSGSIZE);
	memcpy(f, arp, 60);
	for (size_t i = 0; i < sizeof(unsupported) / sizeof(*unsupported); i++) {
		f[12] = (uint8_t)(unsupported[i] >> 8);
		f[13] = (uint8_t)unsupported[i];
		reject(&rings, page, &port1, local, f, 60, EACCES);
	}
	for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
		reject(&rings, bad[i], &port1, local, arp, 60, EPERM);
	for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) {
		assert(!tx2_linear_prepare(&out, &rings, good[i], &port1, local, arp, 60));
		assert(!tx2_linear_verify(&out, &rings, good[i], &port1, local, arp, 60));
	}
	invalid.oq[15] = invalid.oq[3];
	reject(&invalid, page, &port1, local, arp, 60, EPERM);
	port = port1;
	port.tag = 0xfe;
	reject(&rings, page, &port, local, arp, 60, EPERM);
	port.tag = 0xc446;
	reject(&rings, page, &port, local, arp, 60, EPERM);
	for (unsigned jack = 0; jack <= 13; jack++) {
		port = port1;
		port.jack = (uint8_t)jack;
		if (jack != 1)
			reject(&rings, page, &port, local, arp, 60, EPERM);
		if (jack == 0 || jack == 13)
			continue;
		port.tag = tx2_ports_hypothesis[jack - 1];
		assert(!tx2_linear_prepare(&out, &rings, page, &port, local, arp, 60));
		assert(out.payload[0] == port.tag >> 8 && out.payload[1] == (uint8_t)port.tag);
		assert(!tx2_linear_verify(&out, &rings, page, &port, local, arp, 60));
		if (jack != 1)
			assert(tx2_linear_verify(&out, &rings, page, &port1, local, arp, 60) == EPROTO);
	}
}

int
main(void)
{
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		rings.oq[i] = 0x200000U + i * 0x10000U;
	check_frames();
	addresses();
	boundaries();
	return (0);
}
