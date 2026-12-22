/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1, SFOS 22.0.3 MR-3 Build 576. First IQ0 ARP experiment.
 * RAM copies only. Nothing here accesses a queue, maps memory, starts
 * DMA, grants credits or writes a doorbell. The wire path is unverified.
 */
#ifndef XGS_TX2_SEND_H
#define XGS_TX2_SEND_H

#include "tx2_rings.h"
#include "tx2_rpc.h"

#define TX2_SEND_ARP_BYTES      42U
#define TX2_SEND_PAYLOAD_BYTES  (TX2_FRAME_PRIVATE + TX2_FRAME_MIN)

struct tx2_send {
	uint8_t instruction[TX2_IQ_INSTR_BYTES];
	uint8_t payload[TX2_SEND_PAYLOAD_BYTES];
};

_Static_assert(TX2_IQ_INSTR_BYTES == 64 && TX2_FRAME_PRIVATE == 66 && TX2_FRAME_MIN == 60,
    "TX2 ARP layout");

/*
 * The owner supplies stable, separate snapshots from one boot. Require
 * the completed RPC sequence, a live isolated Port1 and tx2_ports_bind
 * after actual ingress. A SWITCH_INIT tag or an RPC ACK alone cannot
 * bind a jack. RX must have verified the tag and peer through the PF.
 *
 * read_only_confirmed attests that tx2_arena_check verified TX2_BUF_TX,
 * including the unique mapping, its separation from RX buffers and the
 * IOMMU permissions for this PF. Only the dedicated page base is valid.
 * stack_verified attests a frame from the native interface with no VLAN,
 * checksum, TSO, IPsec or forwarding request. Addresses are in wire order.
 */
struct tx2_send_evidence {
	const struct tx2_rings *rings;
	const struct tx2_rpc *rpc;
	const struct tx2_port_bindings *binding;
	uint64_t target_epoch, iova;
	size_t page_len;
	unsigned read_only_confirmed, isolated, stack_verified;
	uint8_t peer_mac[6], local_ip[4], peer_ip[4];
};

static inline bool
tx2_send_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (a[i] != b[i])
			return (false);
	return (true);
}

/* The lab arena uses 4 KiB pages below 4 GiB, excluding the local APIC. */
static inline bool
tx2_send_page(const struct tx2_ring_iovas *map, uint64_t address)
{
	if (map == NULL || address == 0 || (address & (TX2_OQ_PAGE_BYTES - 1)) != 0 ||
	    address > (1ULL << 32) - TX2_OQ_PAGE_BYTES ||
	    (address >= 0xfee00000ULL && address < 0xfef00000ULL))
		return (false);
	if (address >= map->iq && address - map->iq < TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES)
		return (false);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (address >= map->oq[i] && address - map->oq[i] < TX2_OQ_DESCS * sizeof(struct tx2_oq_desc))
			return (false);
	return (true);
}

static inline bool
tx2_send_ready(const struct tx2_send_evidence *e)
{
	static const uint8_t zero[6] = { 0 };
	const struct tx2_rpc *rpc;
	const struct tx2_lif_evidence *port;

	if (e == NULL || e->rpc == NULL || e->rings == NULL || e->binding == NULL ||
	    e->read_only_confirmed != 1 || e->isolated != 1 || e->stack_verified > 1 ||
	    e->page_len != TX2_OQ_PAGE_BYTES || e->rings->phase != TX2_RINGS_PROGRAMMED ||
	    !tx2_rings_valid_iovas(&e->rings->iovas) || !tx2_send_page(&e->rings->iovas, e->iova))
		return (false);
	rpc = e->rpc;
	port = &rpc->plan.port;
	if (rpc->phase != TX2_RPC_FINISHED || rpc->completed != 5 || rpc->cmd != TX2_LIF_PPORT ||
	    rpc->rc != 0 || rpc->reply_len != 0 || rpc->iface != tx2_lif_ids[0] ||
	    rpc->iova == e->iova || !tx2_send_page(&e->rings->iovas, rpc->iova) ||
	    !tx2_lif_platform_valid(&rpc->platform) || rpc->plan.phase != TX2_LIF_ACKED ||
	    !tx2_lif_evidence_valid(port) || port->jack != 1 || port->target_epoch != e->target_epoch ||
	    rpc->entry.flags != TX2_LIF_FLAGS || rpc->entry.df != 0 || rpc->entry.mtu != TX2_LIF_MTU ||
	    !tx2_send_equal(port->mac, rpc->entry.mac, 6) || e->binding->count != 1 ||
	    e->binding->ports[0].jack != port->jack || e->binding->ports[0].tag != port->tag)
		return (false);
	return (!(e->peer_mac[0] & 1) && !tx2_send_equal(e->peer_mac, zero, 6) &&
	    !tx2_send_equal(e->peer_mac, port->mac, 6) &&
	    e->local_ip[0] != 0 && e->local_ip[0] != 127 && e->local_ip[0] < 224 &&
	    e->peer_ip[0] != 0 && e->peer_ip[0] != 127 && e->peer_ip[0] < 224 &&
	    !tx2_send_equal(e->local_ip, e->peer_ip, 4));
}

/*
 * One Ethernet/IPv4 ARP exchange. Requests use broadcast and zero THA,
 * replies use unicast. No gratuitous ARP, probes, VLAN, FCS or extra data.
 * The peer can supply Ethernet padding. Never echo it into a local frame.
 */
static inline bool
tx2_send_arp(const struct tx2_send_evidence *e, const uint8_t *f, size_t n, bool incoming)
{
	static const uint8_t header[] = { 8, 6, 0, 1, 8, 0, 6, 4, 0 };
	static const uint8_t broadcast[6] = { 255, 255, 255, 255, 255, 255 }, zero[6] = { 0 };
	const uint8_t *sender = incoming ? e->peer_mac : e->rpc->entry.mac;

	if (f == NULL || (n != TX2_SEND_ARP_BYTES && n != TX2_FRAME_MIN) ||
	    !tx2_send_equal(f + 12, header, sizeof(header)) ||
	    !tx2_send_equal(f + 6, sender, 6) || !tx2_send_equal(f + 22, sender, 6) ||
	    !tx2_send_equal(f + 28, incoming ? e->peer_ip : e->local_ip, 4) ||
	    !tx2_send_equal(f + 38, incoming ? e->local_ip : e->peer_ip, 4))
		return (false);
	if (!incoming)
		for (size_t i = TX2_SEND_ARP_BYTES; i < n; i++)
			if (f[i] != 0)
				return (false);
	if (f[21] == 1)
		return (tx2_send_equal(f, broadcast, 6) && tx2_send_equal(f + 32, zero, 6));
	return (!incoming && f[21] == 2 && tx2_send_equal(f, e->peer_mac, 6) &&
	    tx2_send_equal(f + 32, e->peer_mac, 6));
}

/* Only the received request is available at this stage. */
static inline int
tx2_send_validate_request(const struct tx2_send_evidence *e, const uint8_t *request, size_t n)
{
	if (!tx2_send_ready(e))
		return (EPERM);
	return (tx2_send_arp(e, request, n, true) ? 0 : EINVAL);
}

/*
 * SFOS octnic.ko octnet_xmit 0x3f6b-0x3fd0 and SDK octeon_network.c
 * 569-600 map the complete linear skb at DPTR. Only partial IP checksums
 * request an offset. ARP has none. Keep the 3300 checksum workaround
 * out of this TX2-only experiment. usfp worker_ordered 0x87c15c-0x87c1d8
 * strips 24 + 66 bytes and 0x87d858/0x87d7cc selects non-IP parsing.
 */
static inline int
tx2_send_prepare(struct tx2_send *s, const struct tx2_send_evidence *e,
    const uint8_t *frame, size_t n)
{
	struct tx2_frame_tx tx;

	if (s == NULL)
		return (EINVAL);
	*s = (struct tx2_send){ 0 };
	if (!tx2_send_ready(e) || e->stack_verified != 1)
		return (EPERM);
	if (!tx2_send_arp(e, frame, n, false))
		return (EINVAL);
	for (unsigned i = 0; i < TX2_SEND_ARP_BYTES; i++)
		s->payload[TX2_FRAME_PRIVATE + i] = frame[i];
	if (!tx2_frame_prepare_tx(s->payload + TX2_FRAME_PRIVATE, TX2_FRAME_MIN, 1,
	    e->binding->ports, 1, &tx)) {
		*s = (struct tx2_send){ 0 };
		return (EPROTO);
	}
	for (unsigned i = 0; i < 8; i++)
		s->instruction[i] = (uint8_t)(e->iova >> (8 * i));
	for (unsigned i = 8; i < sizeof(tx.instruction); i++)
		s->instruction[i] = tx.instruction[i];
	for (unsigned i = 0; i < sizeof(tx.prefix); i++)
		s->payload[i] = tx.prefix[i];
	return (0);
}

/*
 * Independently check the staged reply against the observed ARP request
 * and fixed octnic.ko octnet_prepare_pci_cmd layout at 0x3376-0x347f,
 * 0x3504-0x3542. IH3 LE: 150 bytes, PKIND 59, FSZ 24. IRH BE: opcode
 * 0x1220, ifidx 0, no response, no checksum or segmentation request.
 * Port1 tag in network order, metadata type 1, no SA or debug pattern.
 */
static inline int
tx2_send_validate_reply(const struct tx2_send *s, const struct tx2_send_evidence *e,
    const uint8_t *request, size_t n)
{
	static const uint8_t instruction[64] = {
		[8] = 0x96, [12] = 0xb0, [13] = 0x63, [24] = 0x12, [25] = 0x20
	};
	static const uint8_t prefix[66] = { 0x84, 0x46, 1 };
	const uint8_t *frame;

	if (s == NULL || !tx2_send_ready(e) || e->stack_verified != 1)
		return (EPERM);
	if (!tx2_send_arp(e, request, n, true))
		return (EINVAL);
	for (unsigned i = 0; i < 8; i++)
		if (s->instruction[i] != (uint8_t)(e->iova >> (8 * i)))
			return (EPROTO);
	frame = s->payload + TX2_FRAME_PRIVATE;
	if (!tx2_send_equal(s->instruction + 8, instruction + 8, sizeof(instruction) - 8) ||
	    !tx2_send_equal(s->payload, prefix, sizeof(prefix)) || frame[21] != 2 ||
	    !tx2_send_arp(e, frame, TX2_FRAME_MIN, false))
		return (EPROTO);
	return (0);
}

/*
 * One zeroed record per target epoch. The first call checks the baseline
 * immediately before the only permitted post, after verifying the reply,
 * the pinned IQ0 and TX maps, synchronization, guards and empty doorbell.
 * Subsequent calls consume snapshots within the caller's single deadline.
 * A timeout or lost guard ends the attempt. Never repost or unmap here.
 *
 * ATF cavm-csrs-dpi.h:16904-16931,16057-16068. IN_PKT_CNT0 retains
 * the SDP ACK as its 36-bit starting count. IN_CNTS0[31:0] starts at
 * zero. The caller checks interrupt state separately and excludes the
 * running timer. Reads can straddle the increment in either order.
 * Both increments prove a fetch only. Confirm delivery at the peer.
 */
struct tx2_send_counts {
	bool armed, done, failed;
	uint8_t packets, fetched;
};

static inline int
tx2_send_observe(struct tx2_send_counts *c, uint64_t pkt_cnt, uint32_t in_cnt)
{
	if (c == NULL)
		return (EINVAL);
	if (c->failed || c->done)
		return (EALREADY);
	c->failed = true;
	if (pkt_cnt < TX2_RINGS_ACK || pkt_cnt > TX2_RINGS_ACK + 1 || in_cnt > 1 ||
	    pkt_cnt - TX2_RINGS_ACK < c->packets || in_cnt < c->fetched)
		return (EPROTO);
	if (!c->armed) {
		if (pkt_cnt != TX2_RINGS_ACK || in_cnt != 0)
			return (EBUSY);
		c->armed = true;
		c->failed = false;
		return (0);
	}
	c->packets = (uint8_t)(pkt_cnt - TX2_RINGS_ACK);
	c->fetched = (uint8_t)in_cnt;
	c->failed = false;
	c->done = c->packets == 1 && c->fetched == 1;
	return (c->done ? 0 : EINPROGRESS);
}

#endif
