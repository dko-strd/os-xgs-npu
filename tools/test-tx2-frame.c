/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 data only. Keep the byte vectors independent of the codec.
 * No physical port, tag, frame or direction has been verified on a link.
 */
#include <stdio.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_frame.h"

#define CHECK(expr) do {							\
	if (!(expr)) {								\
		fprintf(stderr, "tx2: frame test line %d failed: %s\n", __LINE__, #expr); \
		return (1);							\
	}									\
} while (0)

static const struct tx2_frame_port pair[] = {
	{ .tag = 0x85a6, .jack = 2 },
	{ .tag = 0, .jack = 9 }
};

static void
sample(uint8_t *buf)
{
	static const uint8_t head[] = {
		0, 0, 0, 0, 0, 0, 0, 134,	/* 8 + 66 + 60, big-endian */
		0, 0, 0, 0, 0, 0, 3, 0x80,	/* data opcode, little-endian */
		0x85, 0xa6, 0xa2, 0x99, 0x43, 0xb4
	};

	memset(buf, 0, 1602);
	memcpy(buf, head, sizeof(head));
	buf[94] = 8;
	buf[95] = 6;
}

static int
test_rx(uint8_t *buf)
{
	struct tx2_frame_rx rx;
	unsigned i;

	sample(buf);
	CHECK(tx2_frame_parse_rx(buf, 142, pair, 2, &rx));
	CHECK(rx.frame == buf + 82 && rx.length == 60 && rx.jack == 2);
	CHECK(!tx2_frame_parse_rx(NULL, 142, pair, 2, &rx));
	CHECK(rx.frame == NULL && rx.length == 0 && rx.jack == 0);
	CHECK(!tx2_frame_parse_rx(buf, 142, pair, 2, NULL));
	for (i = 0; i < 142; i++)
		CHECK(!tx2_frame_parse_rx(buf, i, pair, 2, &rx));
	CHECK(!tx2_frame_parse_rx(buf, 1603, pair, 2, &rx));
	CHECK(!tx2_frame_parse_rx(buf, SIZE_MAX, pair, 2, &rx));

	/*
	 * Reject every one-bit prefix mutation through the metadata ID
	 * except the two checksum bits. The length must fit 142 bytes.
	 */
	for (i = 0; i < 22 * 8; i++) {
		buf[i / 8] ^= 1U << (i % 8);
		CHECK(tx2_frame_parse_rx(buf, 142, pair, 2, &rx) == (i == 82 || i == 83));
		buf[i / 8] ^= 1U << (i % 8);
	}
	buf[10] = 12;
	CHECK(tx2_frame_parse_rx(buf, 142, pair, 2, &rx));
	buf[34] = 1;
	CHECK(!tx2_frame_parse_rx(buf, 142, pair, 2, &rx));
	buf[34] = 0;
	buf[35] = 1;
	CHECK(!tx2_frame_parse_rx(buf, 142, pair, 2, &rx));
	buf[35] = 0;
	memset(buf, 0xff, 8);
	CHECK(!tx2_frame_parse_rx(buf, 1602, pair, 2, &rx));

	/* Test every possible low 16-bit length, including underflow. */
	sample(buf);
	for (i = 0; i <= 0xffff; i++) {
		buf[6] = (uint8_t)(i >> 8);
		buf[7] = (uint8_t)i;
		CHECK(tx2_frame_parse_rx(buf, 1602, pair, 2, &rx) == (i >= 134 && i <= 1588));
		if (rx.frame != NULL)
			CHECK(rx.length == i - 74 && rx.frame == buf + 82);
	}
	return (0);
}

static int
test_tx(uint8_t *frame)
{
	static const uint8_t instruction[64] = {
		[8] = 0x96, [12] = 0xb0, [13] = 0x63, [24] = 0x12, [25] = 0x20
	};
	static const uint8_t prefix[66] = { 0x85, 0xa6, 1 };
	static const struct tx2_frame_tx blank;
	struct tx2_frame_tx tx;

	memset(&tx, 0xff, sizeof(tx));
	CHECK(tx2_frame_prepare_tx(frame, 60, 2, pair, 2, &tx));
	CHECK(memcmp(tx.instruction, instruction, 64) == 0);
	CHECK(memcmp(tx.prefix, prefix, 66) == 0);
	CHECK(tx2_frame_prepare_tx(frame, 1514, 9, pair, 2, &tx));
	CHECK(tx.instruction[8] == 0x44 && tx.instruction[9] == 6);
	CHECK(tx.prefix[0] == 0 && tx.prefix[1] == 0 && tx.prefix[2] == 1);
	CHECK(!tx2_frame_prepare_tx(frame, 1515, 2, pair, 2, &tx));
	CHECK(memcmp(&tx, &blank, sizeof(tx)) == 0);
	CHECK(!tx2_frame_prepare_tx(frame, SIZE_MAX, 2, pair, 2, &tx));
	CHECK(!tx2_frame_prepare_tx(frame, 59, 2, pair, 2, &tx));
	CHECK(!tx2_frame_prepare_tx(NULL, 60, 2, pair, 2, &tx));
	CHECK(!tx2_frame_prepare_tx(frame, 60, 2, pair, 2, NULL));
	CHECK(!tx2_frame_prepare_tx(frame, 60, 0, pair, 2, &tx));
	CHECK(!tx2_frame_prepare_tx(frame, 60, 1, pair, 2, &tx));
	CHECK(!tx2_frame_prepare_tx(frame, 60, 258, pair, 2, &tx));
	return (0);
}

static int
test_isolation(uint8_t *buf)
{
	struct tx2_frame_port ports[12];
	struct tx2_frame_rx rx;
	struct tx2_frame_tx tx;
	unsigned i;

	sample(buf);
	CHECK(!tx2_frame_ports_valid(NULL, 1));
	CHECK(!tx2_frame_ports_valid(pair, 0));
	CHECK(!tx2_frame_ports_valid(pair, 13));
	/* All twelve tags share a SoC port. Match the entire tag. */
	for (i = 0; i < 12; i++) {
		ports[i].tag = (uint16_t)(0x8061 + (i << 8));
		ports[i].jack = (uint8_t)(12 - i);
	}
	for (i = 0; i < 12; i++) {
		buf[16] = (uint8_t)(0x80 + i);
		buf[17] = 0x61;
		CHECK(tx2_frame_parse_rx(buf, 142, ports, 12, &rx));
		CHECK(rx.jack == 12 - i);
		CHECK(tx2_frame_prepare_tx(rx.frame, rx.length, rx.jack, ports, 12, &tx));
		CHECK(memcmp(tx.prefix, buf + 16, 2) == 0);
	}
	ports[0].jack = 0;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[0].jack = 13;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[0].jack = 1;
	CHECK(!tx2_frame_parse_rx(buf, 142, ports, 12, &rx));
	ports[0].jack = 12;
	ports[0].tag = ports[1].tag;
	CHECK(!tx2_frame_prepare_tx(buf + 82, 60, 1, ports, 12, &tx));
	/* A switch uplink cannot also be a direct jack in this profile. */
	ports[0].tag = 1;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[0].tag = 2;
	CHECK(tx2_frame_ports_valid(ports, 12));
	ports[11].tag = 1;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[11].tag = 0x8b61;
	ports[0].tag = 0xc123;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[0].tag = 0x0021;
	CHECK(!tx2_frame_ports_valid(ports, 12));
	ports[0].tag = 0xfe;
	buf[16] = 0;
	buf[17] = 0xfe;
	CHECK(!tx2_frame_parse_rx(buf, 142, ports, 12, &rx));
	CHECK(!tx2_frame_prepare_tx(buf + 82, 60, 12, ports, 12, &tx));

	/*
	 * Only the three explicitly supported data EtherTypes can pass.
	 * This includes a negative test for 0xefef even on a known port.
	 */
	sample(buf);
	for (i = 0; i <= 0xffff; i++) {
		int allowed = i == 0x0800 || i == 0x0806 || i == 0x86dd;

		buf[94] = (uint8_t)(i >> 8);
		buf[95] = (uint8_t)i;
		CHECK(tx2_frame_parse_rx(buf, 142, pair, 2, &rx) == allowed);
		CHECK(tx2_frame_prepare_tx(buf + 82, 60, 2, pair, 2, &tx) == allowed);
	}
	return (0);
}

int
main(void)
{
	_Alignas(8) uint8_t storage[1603];
	uint8_t *buf = storage + 1;

	sample(buf);
	return (test_tx(buf + 82) || test_rx(buf) || test_isolation(buf));
}
