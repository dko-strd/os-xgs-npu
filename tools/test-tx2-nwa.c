/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic SWITCH_INIT replies plus the measured 4500r1 profile.
 * Keep the byte offsets independent
 * of the decoder so a layout change cannot move the test data with it.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_nwa.h"

#define CHECK(expr) do {							\
	if (!(expr)) {								\
		fprintf(stderr, "tx2: NWA test line %d failed: %s\n", __LINE__, #expr); \
		return (1);							\
	}									\
} while (0)

static void
make_reply(uint8_t *reply)
{
	static const uint8_t first[] = {
		0x14, 0, 0, 0, 0, 0, 0, 0, 12, 0, 0, 0,
		0x67, 0x45, 0xcd, 0xab, 0xdc, 0x05, 0x20, 0x01, 0x30, 0x02, 0x50, 0x03,
		0x01, 0x23, 0x45, 0xf7, 0x01, 0x20, 0x40, 0x80
	};
	unsigned i;

	memset(reply, 0, 2020);
	memcpy(reply, first, sizeof(first));
	for (i = 1; i < 100; i++) {
		reply[12 + 20 * i] = 0x67;
		reply[13 + 20 * i] = 0x80 + i;
	}
	reply[2012] = 1;
	memset(reply + 2013, 0xff, 3);
	reply[2016] = 1;
	reply[2018] = 0xaa;
	reply[2019] = 0xaa;
}

/* Reconstruct only fields observed in the released reply. */
static int
test_released(void)
{
	static const uint16_t tags[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};
	uint8_t bytes[2020] = { [0] = 0x14, [8] = 18, [2012] = 1 };
	struct tx2_nwa_init out;
	uint8_t saved[sizeof(out)];

	for (unsigned i = 0; i < 18; i++) {
		uint8_t *p = bytes + 12 + i * 20;

		p[0] = tags[i];
		p[1] = tags[i] >> 8;
		p[2] = (0xff78U >> i) & 1;
		p[4] = 0xde;
		p[5] = 0x23;
	}
	CHECK(tx2_nwa_parse_init(bytes, 2020, &out));
	CHECK(out.version == 0 && out.count == 18 && out.mux_count == 1);
	CHECK(out.ports[15].max_mtu == 9182 && out.ports[8].tag == 0x8446);
	memcpy(saved, &out, sizeof(out));
	for (unsigned i = 0; i < 2020; i++) {
		if (i >= 12 && i < 2012 && (i >= 372 || (i - 12) % 20 >= 6))
			continue;
		if (i > 2012 && i < 2016)
			continue;
		for (unsigned bit = 0; bit < 8; bit++) {
			bytes[i] ^= 1U << bit;
			CHECK(!tx2_nwa_parse_init(bytes, 2020, &out));
			bytes[i] ^= 1U << bit;
		}
	}
	CHECK(memcmp(&out, saved, sizeof(out)) == 0);
	return (0);
}

int
main(void)
{
	_Alignas(4) uint8_t storage[2022];
	uint8_t *reply = storage + 1;
	struct tx2_nwa_init out;
	uint8_t saved[sizeof(out)];
	const struct tx2_nwa_port *port;
	unsigned i, j;

	CHECK(test_released() == 0);
	/* A capture may begin at an unaligned address. */
	make_reply(reply);
	memset(&out, 0xff, sizeof(out));
	CHECK(tx2_nwa_parse_init(reply, 2020, &out));
	CHECK(out.count == 12 && out.mux_count == 1 && out.polling == 0);
	port = &out.ports[0];
	CHECK(port->tag == 0x4567 && port->flags == 0xabcd && port->max_mtu == 1500);
	CHECK(port->unicast_limit == 0x120 && port->multicast_limit == 0x230 && port->mac_limit == 0x350);
	CHECK(port->valid_features == 0xf7452301U && port->config_features == 0x80402001U);
	CHECK(out.ports[11].tag == 0x8b67 && out.ports[12].tag == 0);
	memcpy(saved, &out, sizeof(out));

	CHECK(!tx2_nwa_parse_init(NULL, 2020, &out));
	CHECK(!tx2_nwa_parse_init(reply, 2020, NULL));
	for (i = 0; i < 2020; i++)
		CHECK(!tx2_nwa_parse_init(reply, i, &out));
	CHECK(!tx2_nwa_parse_init(reply, 2021, &out));
	CHECK(!tx2_nwa_parse_init(reply, SIZE_MAX, &out));

	/* Every ACK, status and version bit matters except the polling flag. */
	for (i = 0; i < 96; i++) {
		unsigned off = i < 64 ? i / 8 : 2016 + (i - 64) / 8;

		if (i == 64 + 16)
			continue;
		reply[off] ^= 1U << (i % 8);
		CHECK(!tx2_nwa_parse_init(reply, 2020, &out));
		reply[off] ^= 1U << (i % 8);
	}
	reply[8] = 0;
	CHECK(!tx2_nwa_parse_init(reply, 2020, &out));
	reply[8] = 101;
	CHECK(!tx2_nwa_parse_init(reply, 2020, &out));
	memset(reply + 8, 0xff, 4);
	CHECK(!tx2_nwa_parse_init(reply, 2020, &out));
	CHECK(memcmp(&out, saved, sizeof(out)) == 0);

	make_reply(reply);
	reply[2018] |= 1;
	for (i = 1; i <= 100; i++) {
		reply[8] = i;
		CHECK(tx2_nwa_parse_init(reply, 2020, &out));
		CHECK(out.count == i && out.polling == 1);
	}
	CHECK(out.ports[99].tag == 0xe367);
	memcpy(saved, &out, sizeof(out));
	for (i = 1; i < 100; i++) {
		for (j = 0; j < i; j++) {
			reply[13 + 20 * i] = reply[13 + 20 * j];
			CHECK(!tx2_nwa_parse_init(reply, 2020, &out));
		}
		reply[13 + 20 * i] = 0x80 + i;
	}
	CHECK(memcmp(&out, saved, sizeof(out)) == 0);

	/* Unused slots can contain stale data, including duplicate tags. */
	reply[8] = 1;
	memcpy(reply + 32, reply + 12, 20);
	CHECK(tx2_nwa_parse_init(reply, 2020, &out));
	CHECK(out.ports[1].tag == 0 && out.ports[99].tag == 0);
	return (0);
}
