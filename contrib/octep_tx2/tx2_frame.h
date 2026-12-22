/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 candidate packet layout from SFOS 22.0.3 MR-3 Build 576.
 * The evidence below is static. No TX2 packet capture yet. Use private
 * RAM copies and separate output storage. No MMIO or DMA operations.
 */
#ifndef XGS_TX2_FRAME_H
#define XGS_TX2_FRAME_H

#ifdef _KERNEL
#include <sys/param.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#define TX2_FRAME_PORTS         12
#define TX2_FRAME_MIN           60      /* Padded Ethernet, excluding FCS. */
#define TX2_FRAME_UNTAGGED      1514    /* MTU 1500, excluding FCS. */
#ifdef TX2_VLAN
/* Use the same build flag for all users of the native FIFO and TX images. */
#define TX2_FRAME_MAX           (TX2_FRAME_UNTAGGED + 4)
#ifdef _KERNEL
/* Returns a borrowed interface for a validated frame under NET_EPOCH. */
#ifdef TX2_RUNNING_GET
#define tx2_ifnet_endpoint	tx2_lan_ifnet_endpoint
#endif
struct ifnet;
struct ifnet *tx2_ifnet_endpoint(struct ifnet *, const uint8_t *, const uint8_t *);
#endif
#else
#define TX2_FRAME_MAX           TX2_FRAME_UNTAGGED
#endif
#define TX2_FRAME_PRIVATE       (2 + 64)
#define TX2_FRAME_RX_PREFIX     (8 + 8 + TX2_FRAME_PRIVATE)
/* SDK octeon_config.h:63,117, CN93XX_OQ_BUF_SIZE under CONFIG_PPORT. */
#define TX2_FRAME_RX_CAPACITY   (1536 + TX2_FRAME_PRIVATE)
#define TX2_FRAME_TX_FSZ        24
#define TX2_FRAME_TX_PKIND      59

/*
 * Caller supplies confirmed physical bindings only. The local jack IDs
 * are 1..12. Neither their order nor the LIF number determines a tag.
 * Zero is a possible tag, so an empty mapping must be explicit.
 */
struct tx2_frame_port {
	uint16_t tag;
	uint8_t jack;
};

struct tx2_frame_rx {
	const uint8_t *frame;
	uint16_t length;
	uint8_t jack;
};

struct tx2_frame_tx {
	uint8_t instruction[64];
	uint8_t prefix[TX2_FRAME_PRIVATE];
};

static inline int
tx2_frame_ports_valid(const struct tx2_frame_port *ports, size_t count)
{
	if (ports == NULL || count == 0 || count > TX2_FRAME_PORTS)
		return (0);
	for (size_t i = 0; i < count; i++) {
		uint16_t tag = ports[i].tag;

		/*
		 * worker_ordered at 0x87c1ec reserves 0xfe for control and
		 * at 0x87c2a4 uses five bits for the SoC port. Only switch
		 * tags can have more bits. Exclude trunks in this profile
		 * (soc_agent_core.h:21-27).
		 */
		if (ports[i].jack == 0 || ports[i].jack > TX2_FRAME_PORTS ||
		    tag == 0xfe || (tag & 0x4000) != 0 ||
		    ((tag & 0x8000) == 0 && tag > 0x1f))
			return (0);
		for (size_t j = 0; j < i; j++) {
			if (ports[j].tag == tag || ports[j].jack == ports[i].jack)
				return (0);
			/*
			 * A switch uplink requires the switch bit
			 * (soc_agent_tag.c:125-134). Exclude a direct
			 * jack on the same SoC port.
			 */
			if ((ports[j].tag & 0x1f) == (tag & 0x1f) &&
			    ((ports[j].tag ^ tag) & 0x8000) != 0)
				return (0);
		}
	}
	return (1);
}

/* Only call on a complete Ethernet frame of at least TX2_FRAME_MIN bytes. */
static inline unsigned
tx2_frame_tag_bytes(const uint8_t *frame)
{
#ifdef TX2_VLAN
	return (frame[12] == 0x81 && frame[13] == 0 ? 4 : 0);
#else
	(void)frame;
	return (0);
#endif
}

/*
 * IPv4, ARP and IPv6 only, including after an optional single 802.1Q
 * header. VID 0 (priority only) and 4095 are reserved. The ifnet owner
 * must independently verify a configured child before RX or TX.
 */
static inline int
tx2_frame_data(const uint8_t *frame, size_t length)
{
	unsigned type;

	if (frame == NULL || length < TX2_FRAME_MIN || length > TX2_FRAME_MAX)
		return (0);
	if (tx2_frame_tag_bytes(frame)) {
		unsigned vid = ((frame[14] & 15U) << 8) | frame[15];

		if (vid == 0 || vid == 4095)
			return (0);
		frame += 4;
	} else if (length > TX2_FRAME_UNTAGGED)
		return (0);
	type = ((unsigned)frame[12] << 8) | frame[13];
	return (type == 0x0800 || type == 0x0806 || type == 0x86dd);
}

/* After tx2_frame_data(), both layouts contain the entire IPv6 header. */
static inline int
tx2_frame_ipv6_multicast(const uint8_t *frame)
{
	const uint8_t *type = frame + 12 + tx2_frame_tag_bytes(frame);

	if (frame[0] != 0x33 || frame[1] != 0x33 || type[0] != 0x86 || type[1] != 0xdd ||
	    (type[2] >> 4) != 6 || type[26] != 0xff)
		return (0);
	for (unsigned i = 0; i < 4; i++)
		if (frame[2 + i] != type[38 + i])
			return (0);
	return (1);
}

/*
 * A single completed buffer. In octeon_droq_fast_process_packets()
 * (SDK octeon_droq.c:1169-1185) the BE length includes the response
 * word but excludes itself. worker_ordered 0x87aa28-0x87ab50 prepends
 * the private bytes, then a little-endian 0x8003 response. Ignore the
 * two checksum status bits. The host must still verify all checksums.
 */
static inline int
tx2_frame_parse_rx(const uint8_t *buf, size_t available,
    const struct tx2_frame_port *ports, size_t count, struct tx2_frame_rx *rx)
{
	const uint8_t *meta;
	uint64_t length = 0, response = 0;
	uint16_t tag;

	if (rx == NULL)
		return (0);
	*rx = (struct tx2_frame_rx){ 0 };
	if (buf == NULL || available < TX2_FRAME_RX_PREFIX || available > TX2_FRAME_RX_CAPACITY ||
	    !tx2_frame_ports_valid(ports, count))
		return (0);
	for (unsigned i = 0; i < 8; i++) {
		length = (length << 8) | buf[i];
		response |= (uint64_t)buf[8 + i] << (8 * i);
	}
	if (length < TX2_FRAME_RX_PREFIX - 8 || length > available - 8 ||
	    (response & ~(3ULL << 18)) != (0x8003ULL << 48))
		return (0);
	length -= TX2_FRAME_RX_PREFIX - 8;
	if (length > TX2_FRAME_MAX || !tx2_frame_data(buf + TX2_FRAME_RX_PREFIX, length))
		return (0);

	/*
	 * mrvl_cst_set_rx_meta() 0xfde0 and 0xfdf9 in usfp_firewall.ko.
	 * Only accept host data with no security association index.
	 */
	meta = buf + 18;
	if (meta[0] != 0xa2 || meta[1] != 0x99 || meta[2] != 0x43 ||
	    meta[3] != 0xb4 || meta[16] != 0 || meta[17] != 0)
		return (0);
	tag = (uint16_t)((buf[16] << 8) | buf[17]);
	for (size_t i = 0; i < count; i++) {
		if (ports[i].tag != tag)
			continue;
		rx->jack = ports[i].jack;
		rx->length = (uint16_t)length;
		rx->frame = buf + TX2_FRAME_RX_PREFIX;
		return (1);
	}
	return (0);
}

/*
 * Offline template only. DPTR stays zero. Never post this instruction.
 * octnet_prepare_pci_cmd() (SDK octeon_nic.h:136-210) has no PKI_IH3
 * for TX2. Its linear IH3 is little-endian and the IRH is big-endian.
 * octeon_get_app_mode() (octeon_device.c:1771-1802) selects PKIND 59.
 * The model assumes software checksums. Before live use, validate the
 * zero checksum offset on TX2. See the CN83XX warning in octep.h.
 */
static inline int
tx2_frame_prepare_tx(const uint8_t *frame, size_t length, unsigned jack,
    const struct tx2_frame_port *ports, size_t count, struct tx2_frame_tx *tx)
{
	uint64_t ih;
	size_t i;

	if (tx == NULL)
		return (0);
	*tx = (struct tx2_frame_tx){ 0 };
	if (!tx2_frame_data(frame, length) || !tx2_frame_ports_valid(ports, count))
		return (0);
	for (i = 0; i < count; i++)
		if (ports[i].jack == jack)
			break;
	if (i == count)
		return (0);
	/*
	 * mv_pport.ko pport_dev_hard_start_xmit() at 0x21a1-0x21c5.
	 * mrvl_cst_set_tx_meta() at 0xfcbb writes metadata byte zero.
	 */
	tx->prefix[0] = (uint8_t)(ports[i].tag >> 8);
	tx->prefix[1] = (uint8_t)ports[i].tag;
	tx->prefix[2] = 1;
	ih = (length + TX2_FRAME_PRIVATE + TX2_FRAME_TX_FSZ) |
	    ((uint64_t)TX2_FRAME_TX_PKIND << 36) | ((uint64_t)TX2_FRAME_TX_FSZ << 42);
	for (i = 0; i < 8; i++)
		tx->instruction[8 + i] = (uint8_t)(ih >> (8 * i));
	/* OCT_NW_PKT_OP, single aggregate ifidx 0 (octeon_netmain.c:247-248). */
	tx->instruction[24] = 0x12;
	tx->instruction[25] = 0x20;
	return (1);
}

#endif
