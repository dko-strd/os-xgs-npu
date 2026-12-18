/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic facility tables only. No PCI or FreeBSD dependencies.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2.h"

static const uint32_t profile[23] = {
	2,
	0x02000000, 0x00100000, 100, 1,
	0x02100000, 0x00100000, 101, 1,
	0x02200000, 0x00100000, 102, 1,
	0x02300000, 0x00100000, 103, 5,
	0, 0, 0, 0,
	0x03c00040, 2
};

static int
check_spis(uint32_t first, int expected)
{
	uint32_t words[23];
	unsigned i;

	memcpy(words, profile, sizeof(words));
	for (i = 0; i < 4; i++)
		words[3 + i * 4] = first + i;
	if (tx2_valid_map(words) == expected)
		return (0);
	fprintf(stderr, "tx2: unexpected result for first SPI %u\n", (unsigned)first);
	return (1);
}

int
main(void)
{
	uint32_t words[23];
	unsigned i, bit;
	int expected;

	/* Eight contiguous doorbells must fit in SPIs 32 through 1019. */
	for (i = 0; i <= 1020; i++)
		if (check_spis(i, i >= 32 && i <= 1012))
			return (1);
	for (i = 0; i < 8; i++)
		if (check_spis(UINT32_MAX - i, 0))
			return (1);

	/* Changing one field must fail, except for padding after the PEM byte. */
	for (i = 0; i < 23; i++) {
		for (bit = 0; bit < 32; bit++) {
			memcpy(words, profile, sizeof(words));
			words[i] ^= UINT32_C(1) << bit;
			expected = i == 22 && bit >= 8;
			if (tx2_valid_map(words) != expected) {
				fprintf(stderr, "tx2: unexpected result for word %u bit %u\n", i, bit);
				return (1);
			}
		}
		memcpy(words, profile, sizeof(words));
		words[i] = UINT32_MAX;
		if (tx2_valid_map(words)) {
			fprintf(stderr, "tx2: accepted all ones in word %u\n", i);
			return (1);
		}
	}
	memset(words, 0xff, sizeof(words));
	if (tx2_valid_map(words)) {
		fprintf(stderr, "tx2: accepted an all-ones table\n");
		return (1);
	}
	return (0);
}
