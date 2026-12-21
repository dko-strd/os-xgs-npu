/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 SWITCH_INIT reply. Layout inferred from the SFOS
 * 22.0.3 MR-3 host ABI (module-host/mv_nwa_host.h and mv_nwa_host.ko,
 * nwa_wq_create_pports). See the live exception below for the trailer.
 */
#ifndef XGS_TX2_NWA_H
#define XGS_TX2_NWA_H

#ifdef _KERNEL
#include <sys/param.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#define TX2_NWA_MAX_PORTS       100
#define TX2_NWA_PORT_BYTES      20
#define TX2_NWA_HEADER_BYTES    12
#define TX2_NWA_MUX_OFFSET      (TX2_NWA_HEADER_BYTES + TX2_NWA_MAX_PORTS * TX2_NWA_PORT_BYTES)
#define TX2_NWA_INIT_BYTES      (TX2_NWA_MUX_OFFSET + 8)
#define TX2_NWA_ACK             0x14U
#define TX2_NWA_VERSION_1       0xaaaa0001U
#define TX2_NWA_POLLING         0x00010000U

/* Preserve the agent's order and opaque tags. Neither identifies a jack or LIF. */
struct tx2_nwa_port {
	uint16_t tag;
	uint16_t flags;
	uint16_t max_mtu;
	uint16_t unicast_limit;
	uint16_t multicast_limit;
	uint16_t mac_limit;
	uint32_t valid_features;
	uint32_t config_features;
};

struct tx2_nwa_init {
	uint32_t count;
	uint32_t version;
	uint8_t mux_count;
	uint8_t polling;
	struct tx2_nwa_port ports[TX2_NWA_MAX_PORTS];
};

static inline uint16_t
tx2_nwa_le16(const uint8_t *p)
{
	return ((uint16_t)(p[0] | p[1] << 8));
}

static inline uint32_t
tx2_nwa_le32(const uint8_t *p)
{
	return (tx2_nwa_le16(p) | (uint32_t)tx2_nwa_le16(p + 2) << 16);
}

/*
 * The released 2020-byte reply on the lab 4500r1 had a zero trailer.
 * The Linux host warns on a missing version and continues. Instead,
 * restrict this exception to the measured order, roles, tags and limits.
 * These fields describe inventory only. They authorize no port traffic.
 */
static inline int
tx2_nwa_lab_profile(const uint8_t *reply, size_t len)
{
	static const uint16_t tags[] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};
	const unsigned n = sizeof(tags) / sizeof(tags[0]);

	if (reply == NULL || len != TX2_NWA_INIT_BYTES ||
	    tx2_nwa_le32(reply) != TX2_NWA_ACK || tx2_nwa_le32(reply + 4) != 0 ||
	    tx2_nwa_le32(reply + 8) != n || reply[TX2_NWA_MUX_OFFSET] != 1 ||
	    tx2_nwa_le32(reply + TX2_NWA_MUX_OFFSET + 4) != 0)
		return (0);
	for (unsigned i = 0; i < n; i++) {
		const uint8_t *p = reply + TX2_NWA_HEADER_BYTES + TX2_NWA_PORT_BYTES * i;
		unsigned external = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);

		if (tx2_nwa_le16(p) != tags[i] || tx2_nwa_le16(p + 2) != external ||
		    tx2_nwa_le16(p + 4) != 9182)
			return (0);
	}
	return (1);
}

/*
 * Supply an immutable RAM copy beginning at the ACK, including the actual
 * number of bytes received. The version follows all 100 slots, even for
 * a short port list. Ignore inactive slots and the three mux padding bytes.
 * The caller owns separate output storage. Leave it untouched on rejection.
 */
static inline int
tx2_nwa_parse_init(const uint8_t *reply, size_t len, struct tx2_nwa_init *out)
{
	const uint8_t *records, *p;
	struct tx2_nwa_port *port;
	uint32_t count, version;
	unsigned i, j;

	if (reply == NULL || out == NULL || len != TX2_NWA_INIT_BYTES)
		return (0);
	if (tx2_nwa_le32(reply) != TX2_NWA_ACK || tx2_nwa_le32(reply + 4) != 0)
		return (0);
	count = tx2_nwa_le32(reply + 8);
	version = tx2_nwa_le32(reply + TX2_NWA_MUX_OFFSET + 4);
	if (count == 0 || count > TX2_NWA_MAX_PORTS ||
	    ((version & ~TX2_NWA_POLLING) != TX2_NWA_VERSION_1 && !tx2_nwa_lab_profile(reply, len)))
		return (0);

	/* Bounded comparisons avoid a second full table on the kernel stack. */
	records = reply + TX2_NWA_HEADER_BYTES;
	for (i = 1; i < count; i++) {
		uint16_t tag = tx2_nwa_le16(records + i * TX2_NWA_PORT_BYTES);

		for (j = 0; j < i; j++)
			if (tag == tx2_nwa_le16(records + j * TX2_NWA_PORT_BYTES))
				return (0);
	}

	out->count = count;
	out->version = version;
	out->mux_count = reply[TX2_NWA_MUX_OFFSET];
	out->polling = (version & TX2_NWA_POLLING) != 0;
	for (i = 0; i < count; i++) {
		p = records + i * TX2_NWA_PORT_BYTES;
		port = &out->ports[i];
		port->tag = tx2_nwa_le16(p);
		port->flags = tx2_nwa_le16(p + 2);
		port->max_mtu = tx2_nwa_le16(p + 4);
		port->unicast_limit = tx2_nwa_le16(p + 6);
		port->multicast_limit = tx2_nwa_le16(p + 8);
		port->mac_limit = tx2_nwa_le16(p + 10);
		port->valid_features = tx2_nwa_le32(p + 12);
		port->config_features = tx2_nwa_le32(p + 16);
	}
	for (; i < TX2_NWA_MAX_PORTS; i++)
		out->ports[i] = (struct tx2_nwa_port){ 0 };
	return (1);
}

#endif
