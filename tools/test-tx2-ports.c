/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic SWITCH_INIT and isolated ingress observations only. No
 * hardware measurements, packet I/O or interface registration.
 */
#include <stdio.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_ports.h"

#define CHECK(expr) do {							\
	if (!(expr)) {								\
		fprintf(stderr, "tx2: port test line %d failed: %s\n", __LINE__, #expr); \
		return (1);							\
	}									\
} while (0)

/* Deliberately unrelated to jack order, NetAgent index or fast-path LIF. */
static const struct tx2_port_measurement sample[] = {
	{ 11, 0x0005, 1 }, {  1, 0x8446, 1 }, {  6, 0x8946, 1 }, {  9, 0x0003, 1 },
	{  3, 0x8646, 1 }, {  8, 0x8b46, 1 }, { 10, 0x0002, 1 }, {  4, 0x8746, 1 },
	{  5, 0x8846, 1 }, {  7, 0x8a46, 1 }, {  2, 0x8546, 1 }, { 12, 0x0004, 1 }
};

static int
test_profile(struct tx2_nwa_init *list)
{
	uint8_t reply[2020] = {
		[0] = 0x14, [8] = 12, [2012] = 1, [2016] = 1, [2018] = 0xab, [2019] = 0xaa
	};
	unsigned i, bit;

	for (i = 0; i < 12; i++) {
		uint16_t tag = sample[11 - i].ingress_tag;

		reply[12 + 20 * i] = (uint8_t)tag;
		reply[13 + 20 * i] = (uint8_t)(tag >> 8);
		reply[14 + 20 * i] = 1;
	}
	CHECK(tx2_nwa_parse_init(reply, sizeof(reply), list));
	CHECK(tx2_ports_check(list) == TX2_PORTS_OK);
	CHECK(tx2_ports_check(NULL) == TX2_PORTS_BAD_LIST);
	list->count = 0;
	CHECK(tx2_ports_check(list) == TX2_PORTS_BAD_LIST);
	list->count = 101;
	CHECK(tx2_ports_check(list) == TX2_PORTS_BAD_LIST);
	list->count = UINT32_MAX;
	CHECK(tx2_ports_check(list) == TX2_PORTS_BAD_LIST);
	list->count = 11;
	CHECK(tx2_ports_check(list) == TX2_PORTS_MISSING_EXTERNAL);
	list->count = 12;

	for (i = 0; i < 12; i++) {
		/* Even a direct port with the same low byte must match in full. */
		for (bit = 0; bit < 16; bit++) {
			list->ports[i].tag ^= 1U << bit;
			CHECK(tx2_ports_check(list) != TX2_PORTS_OK);
			list->ports[i].tag ^= 1U << bit;
		}
		for (unsigned flags = 0; flags < 4; flags++) {
			list->ports[i].flags = 0x8000 | flags;
			CHECK(tx2_ports_check(list) == (flags == 1 ? TX2_PORTS_OK : TX2_PORTS_MISSING_EXTERNAL));
		}
		list->ports[i].flags = 1;
	}

	/* Additional internal and LAG entries must not create bindings. */
	for (i = 12; i < 100; i++) {
		list->ports[i].tag = 0x2000 + i;
		list->ports[i].flags = (i % 3 == 0 ? 0 : (i % 3 == 1 ? 2 : 3));
	}
	list->count = 100;
	CHECK(tx2_ports_check(list) == TX2_PORTS_OK);
	list->ports[99].flags = 1;
	CHECK(tx2_ports_check(list) == TX2_PORTS_UNEXPECTED_EXTERNAL);
	list->ports[99].flags = 0;
	list->ports[99].tag = list->ports[0].tag;
	CHECK(tx2_ports_check(list) == TX2_PORTS_DUPLICATE_TAG);
	list->count = 12;
	return (0);
}

static int
test_subsets(const struct tx2_nwa_init *list)
{
	struct tx2_port_measurement measured[12];
	struct tx2_port_bindings bound;
	uint8_t frame[60] = { [12] = 8, [13] = 6 };
	struct tx2_frame_tx tx;
	unsigned i, mask, count;

	for (mask = 1; mask < (1U << 12); mask++) {
		count = 0;
		for (i = 0; i < 12; i++)
			if ((mask & (1U << i)) != 0)
				measured[count++] = sample[i];
		CHECK(tx2_ports_bind(list, measured, count, &bound) == TX2_PORTS_OK);
		CHECK(bound.count == count);
		for (i = 0; i < count; i++) {
			CHECK(bound.ports[i].tag == measured[i].ingress_tag);
			CHECK(bound.ports[i].jack == measured[i].jack);
		}
		for (i = count; i < 12; i++)
			CHECK(bound.ports[i].jack == 0 && bound.ports[i].tag == 0);
		for (i = 0; i < 12; i++) {
			int selected = (mask & (1U << i)) != 0;

			CHECK(tx2_frame_prepare_tx(frame, sizeof(frame), sample[i].jack, bound.ports,
			    bound.count, &tx) == selected);
			if (selected)
				CHECK(((tx.prefix[0] << 8) | tx.prefix[1]) == sample[i].ingress_tag);
		}
	}
	return (0);
}

static int
test_rejections(struct tx2_nwa_init *list)
{
	struct tx2_port_measurement pair[2] = { sample[0], sample[1] };
	struct tx2_port_bindings out;

	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_OK);
	CHECK(tx2_ports_bind(list, NULL, 1, &out) == TX2_PORTS_BAD_MEASUREMENT);
	CHECK(out.count == 0 && out.ports[0].jack == 0);
	CHECK(tx2_ports_bind(NULL, pair, 2, &out) == TX2_PORTS_BAD_LIST);
	CHECK(tx2_ports_bind(list, pair, 2, NULL) == TX2_PORTS_BAD_MEASUREMENT);
	CHECK(tx2_ports_bind(list, pair, 0, &out) == TX2_PORTS_BAD_MEASUREMENT);
	CHECK(tx2_ports_bind(list, pair, 13, &out) == TX2_PORTS_BAD_MEASUREMENT);
	CHECK(tx2_ports_bind(list, pair, SIZE_MAX, &out) == TX2_PORTS_BAD_MEASUREMENT);
	list->mux_count = 0;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_UNSUPPORTED_MUX);
	list->mux_count = 2;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_UNSUPPORTED_MUX);
	list->mux_count = 1;
	list->ports[0].flags = 3;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_MISSING_EXTERNAL);
	list->ports[0].flags = 1;

	pair[1].isolated_confirmed = 0;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_BAD_MEASUREMENT);
	pair[1].isolated_confirmed = 2;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_BAD_MEASUREMENT);
	pair[1] = sample[1];
	pair[1].jack = 0;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_BAD_MEASUREMENT);
	pair[1].jack = 257;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_BAD_MEASUREMENT);
	pair[1] = pair[0];
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_CONFLICT);
	pair[1].ingress_tag = 0x0105;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_TAG_MISMATCH);
	pair[1].ingress_tag = sample[1].ingress_tag;
	CHECK(tx2_ports_bind(list, pair, 2, &out) == TX2_PORTS_TAG_MISMATCH);
	CHECK(out.count == 0 && out.ports[0].jack == 0 && out.ports[1].jack == 0);
	return (0);
}

int
main(void)
{
	struct tx2_nwa_init list;

	CHECK(test_profile(&list) == 0);
	CHECK(test_subsets(&list) == 0);
	CHECK(test_rejections(&list) == 0);
	return (0);
}
