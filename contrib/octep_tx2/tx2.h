/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 lab profile. See docs/families/octeon-tx2.md for sources.
 */
#ifndef XGS_TX2_H
#define XGS_TX2_H

#define TX2_VENDOR              0x177d
#define TX2_PF                  0xb200
#define TX2_BAR0_SIZE           0x00800000
#define TX2_BAR2_SIZE           0x10000000
#define TX2_BAR4_SIZE           0x04000000

/* CN9K PF CSRs, PCI BAR0. */
#define TX2_SCRATCH             0x205e0
#define TX2_RINFO               0x205f0
#define TX2_MAC_NUMBER          0x2c100
#define TX2_PF_RING_CTL(mac)    (0x2c000 + (mac) * 16)

#define TX2_READY_MAGIC         0xabcdabcdU
#define TX2_TABLE_OFFSET        0x02000000U
#define TX2_EXPECTED_SCRATCH    (((uint64_t)TX2_TABLE_OFFSET << 32) | TX2_READY_MAGIC)

/* Table v0.2. The fifth entry is unused. Never follow a device-supplied offset. */
#define TX2_MAP_WORDS           23
#define TX2_MAP_VERSION         2
#define TX2_FACILITY_SIZE       0x00100000U
#define TX2_MGMT_OFFSET         (TX2_TABLE_OFFSET + TX2_FACILITY_SIZE)
#define TX2_NWA_OFFSET          (TX2_TABLE_OFFSET + 2 * TX2_FACILITY_SIZE)
#define TX2_GICD_OFFSET         0x03c00040U

static inline int
tx2_valid_map(const uint32_t *words)
{
	uint32_t spi = words[3];

	if (words[0] != TX2_MAP_VERSION || spi < 32 || spi > 1019 - 7 ||
	    words[21] != TX2_GICD_OFFSET || (words[22] & 0xff) != 2)
		return (0);
	for (unsigned i = 0; i < 4; i++) {
		const uint32_t *entry = words + 1 + 4 * i;
		if (entry[0] != TX2_TABLE_OFFSET + i * TX2_FACILITY_SIZE ||
		    entry[1] != TX2_FACILITY_SIZE || entry[2] != spi + i ||
		    entry[3] != (i == 3 ? 5U : 1U))
			return (0);
	}
	return ((words[17] | words[18] | words[19] | words[20]) == 0);
}

#endif
