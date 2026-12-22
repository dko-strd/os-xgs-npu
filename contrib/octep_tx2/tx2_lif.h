/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1, SFOS 22.0.3 MR-3 Build 576. Offline RPC payloads only.
 * The transport must first establish the command numbering independently
 * (36 changed in SFOS 23), correlate each completion with its request and
 * supply separate RAM copies. No transport, DMA or packet authorization.
 */
#ifndef XGS_TX2_LIF_H
#define XGS_TX2_LIF_H

#include "tx2_ports.h"

#define TX2_LIF_PLATFORM        36
#define TX2_LIF_READ            37
#define TX2_LIF_ADD             3
#define TX2_LIF_PPORT           5
#define TX2_LIF_PLATFORM_BYTES  232
#define TX2_LIF_ENTRY_BYTES     14
#define TX2_LIF_MTU             1500
#define TX2_LIF_FLAGS           0x0a    /* L3, admin up, offload disabled. */

struct tx2_lif_request {
	uint8_t cmd, len, data[18];
};

struct tx2_lif_platform {
	uint8_t id, cores, max_ifaces, rpc_rings, num_pfs, num_vfs, num_workers;
};

struct tx2_lif_entry {
	uint8_t mac[6];
	uint16_t mtu;
	uint8_t flags, df;
};

/* usfp_firewall.ko platform_read 0xede0 sends zero bytes on this build. */
static inline int
tx2_lif_platform_request(struct tx2_lif_request *out)
{
	if (out == NULL)
		return (0);
	*out = (struct tx2_lif_request){ .cmd = TX2_LIF_PLATFORM };
	return (1);
}

static inline int
tx2_lif_platform_valid(const struct tx2_lif_platform *p)
{
	return (p != NULL && p->id == 3 && p->cores == 18 && p->max_ifaces == 128 &&
	    p->rpc_rings == 1 && p->num_pfs == 1 && p->num_vfs <= 128 &&
	    p->num_workers != 0 && p->num_workers <= p->cores);
}

/*
 * usfp_rh.ko platform_read 0x3048, usfp platforms[3] at 0x984e10.
 * fp_state_init 0x885b80-0x885ce4 supplies assembly, VFs and workers at
 * runtime. The version string alone cannot establish the firmware ABI.
 */
static inline int
tx2_lif_platform_decode(unsigned rc, const uint8_t *p, size_t n, struct tx2_lif_platform *out)
{
	static const uint8_t name[] = "XGS_1UL";
	static const uint8_t version[] = "UNKNOWN_VERSION";
	static const uint8_t board[] = "AMDA0203-0002";
	struct tx2_lif_platform next;

	if (out == NULL)
		return (0);
	*out = (struct tx2_lif_platform){ 0 };
	if (rc != 0 || p == NULL || n != TX2_LIF_PLATFORM_BYTES)
		return (0);
	for (size_t i = 0; i < sizeof(name); i++)
		if (p[i] != name[i])
			return (0);
	for (size_t i = 0; i < sizeof(version); i++)
		if (p[64 + i] != version[i])
			return (0);
	for (size_t i = 0; i < sizeof(board); i++)
		if (p[128 + i] != board[i])
			return (0);
	next = (struct tx2_lif_platform){ p[192], p[193], p[194], p[195], p[228], p[229], p[230] };
	if (!tx2_lif_platform_valid(&next))
		return (0);
	*out = next;
	return (1);
}

/* One base LIF, VLAN 0, LE32 index = iface << 12. No range or wildcards. */
static inline int
tx2_lif_read_request(const struct tx2_lif_platform *platform, unsigned iface,
    struct tx2_lif_request *out)
{
	if (out == NULL)
		return (0);
	*out = (struct tx2_lif_request){ 0 };
	if (!tx2_lif_platform_valid(platform) || iface >= platform->max_ifaces)
		return (0);
	out->cmd = TX2_LIF_READ;
	out->len = 12;
	out->data[1] = (uint8_t)(iface << 4);
	out->data[2] = (uint8_t)(iface >> 4);
	out->data[4] = 1;
	return (1);
}

/*
 * usfp_rh.ko lif_fpop_read 0xc884-0xc8ec fills only the low four
 * flag bits, DF as LE16 and no bytes at +12..13. The upper flag bits
 * retain our zero end index. Never infer a PPORT binding from a LIF.
 */
static inline int
tx2_lif_read_decode(unsigned rc, const uint8_t *p, size_t n, struct tx2_lif_entry *out)
{
	if (out == NULL)
		return (0);
	*out = (struct tx2_lif_entry){ 0 };
	if (rc != 0 || p == NULL || n != TX2_LIF_ENTRY_BYTES ||
	    tx2_nwa_le16(p + 8) > 15 || tx2_nwa_le16(p + 10) > 1)
		return (0);
	for (unsigned i = 0; i < 6; i++)
		out->mac[i] = p[i];
	out->mtu = tx2_nwa_le16(p + 6);
	out->flags = p[8];
	out->df = p[10];
	return (1);
}

/*
 * The caller attests a fresh target process and exclusive ownership
 * from that initialization through this first sequence. This requires
 * knowing there were no other RPC writers, including before attachment.
 * A host reboot, a zero ring or an empty #37 cannot establish it.
 * usfp fp_state_init 0x885ef0-0x885f1c fills both maps with all ones.
 * usfp_rh.ko pport_fpop_update 0xb3b0 updates two slots without
 * invalidating aliases. There is no map read in these four commands.
 *
 * Use two complete, isolated link snapshots, bits in hypothesis order,
 * and a MAC verified unique across all external NetAgent records.
 * A link transition suffices for this experiment only. Actual packet
 * delivery still needs independent ingress evidence in tx2_ports_bind.
 */
struct tx2_lif_evidence {
	uint64_t target_epoch;
	unsigned jack;
	uint16_t tag, up_before, up_after;
	uint8_t mac[6];
	uint8_t fresh_target, exclusive_first_writer, isolated_link, unique_mac;
};

enum tx2_lif_phase {
	TX2_LIF_UNUSED,
	TX2_LIF_WAIT_EMPTY,
	TX2_LIF_WAIT_ADD,
	TX2_LIF_WAIT_READBACK,
	TX2_LIF_WAIT_PPORT,
	TX2_LIF_ACKED,
	TX2_LIF_STOPPED
};

struct tx2_lif_plan {
	enum tx2_lif_phase phase;
	struct tx2_lif_platform platform;
	struct tx2_lif_evidence port;
};

static inline int
tx2_lif_evidence_valid(const struct tx2_lif_evidence *e)
{
	if (e == NULL || e->target_epoch == 0 || e->fresh_target != 1 ||
	    e->exclusive_first_writer != 1 || e->isolated_link != 1 || e->unique_mac != 1 ||
	    e->jack == 0 || e->jack > TX2_FRAME_PORTS || e->tag != tx2_ports_hypothesis[e->jack - 1] ||
	    e->up_before != 0 || e->up_after != (1U << (e->jack - 1)) || (e->mac[0] & 1) != 0)
		return (0);
	for (unsigned i = 0; i < 6; i++)
		if (e->mac[i] != 0)
			return (1);
	return (0);
}

/* Recorded SFOS iface IDs in jack order, independent of the wire tags. */
static const uint8_t tx2_lif_ids[TX2_FRAME_PORTS] = { 4, 5, 6, 7, 8, 9, 10, 11, 1, 0, 3, 2 };

/* Start once, with a zeroed plan. */
static inline int
tx2_lif_begin(struct tx2_lif_plan *plan, const struct tx2_lif_platform *platform,
    const struct tx2_lif_evidence *e, struct tx2_lif_request *out)
{
	if (out != NULL)
		*out = (struct tx2_lif_request){ 0 };
	if (plan == NULL || plan->phase != TX2_LIF_UNUSED)
		return (0);
	plan->phase = TX2_LIF_STOPPED;
	if (!tx2_lif_evidence_valid(e) ||
	    !tx2_lif_read_request(platform, tx2_lif_ids[e->jack - 1], out))
		return (0);
	plan->platform = *platform;
	plan->port = *e;
	plan->phase = TX2_LIF_WAIT_EMPTY;
	return (1);
}

/*
 * Advance one correlated reply at a time. Any unexpected result consumes
 * the attempt. A timeout after a write is indeterminate and must never
 * be retried on that epoch. ACKED only means the RPCs were accepted.
 */
static inline int
tx2_lif_step(struct tx2_lif_plan *plan, const struct tx2_lif_evidence *e, unsigned cmd,
    unsigned rc, const uint8_t *p, size_t n, struct tx2_lif_request *out)
{
	struct tx2_lif_entry entry;
	enum tx2_lif_phase phase;
	uint8_t iface;

	if (out != NULL)
		*out = (struct tx2_lif_request){ 0 };
	if (plan == NULL)
		return (0);
	phase = plan->phase;
	plan->phase = TX2_LIF_STOPPED;
	if (out == NULL || rc != 0 || !tx2_lif_platform_valid(&plan->platform) ||
	    !tx2_lif_evidence_valid(e) ||
	    plan->port.target_epoch != e->target_epoch || plan->port.jack != e->jack ||
	    plan->port.tag != e->tag)
		return (0);
	for (unsigned i = 0; i < 6; i++)
		if (plan->port.mac[i] != e->mac[i])
			return (0);
	iface = tx2_lif_ids[e->jack - 1];
	switch (phase) {
	case TX2_LIF_WAIT_EMPTY:
		if (cmd != TX2_LIF_READ || !tx2_lif_read_decode(rc, p, n, &entry) ||
		    entry.flags != 0 || entry.mtu != 0 || entry.df != 0)
			return (0);
		for (unsigned i = 0; i < 6; i++)
			if (entry.mac[i] != 0)
				return (0);
		/* lif_fpop_add_update 0xbe74-0xbe9c accepts 0xff only on a free slot. */
		out->cmd = TX2_LIF_ADD;
		out->len = 18;
		out->data[1] = (uint8_t)(iface << 4);
		for (unsigned i = 0; i < 6; i++)
			out->data[4 + i] = e->mac[i];
		out->data[10] = (uint8_t)TX2_LIF_MTU;
		out->data[11] = TX2_LIF_MTU >> 8;
		out->data[12] = TX2_LIF_FLAGS;
		out->data[14] = 1;    /* DF update mask. DF itself remains zero. */
		out->data[16] = 0xff;
		plan->phase = TX2_LIF_WAIT_ADD;
		return (1);
	case TX2_LIF_WAIT_ADD:
		if (cmd != TX2_LIF_ADD || n != 0 ||
		    !tx2_lif_read_request(&plan->platform, iface, out))
			return (0);
		plan->phase = TX2_LIF_WAIT_READBACK;
		return (1);
	case TX2_LIF_WAIT_READBACK:
		if (cmd != TX2_LIF_READ || !tx2_lif_read_decode(rc, p, n, &entry) ||
		    entry.flags != TX2_LIF_FLAGS || entry.mtu != TX2_LIF_MTU || entry.df != 0)
			return (0);
		for (unsigned i = 0; i < 6; i++)
			if (entry.mac[i] != e->mac[i])
				return (0);
		out->cmd = TX2_LIF_PPORT;
		out->len = 4;
		out->data[0] = iface;
		out->data[2] = (uint8_t)e->tag;
		out->data[3] = (uint8_t)(e->tag >> 8);
		plan->phase = TX2_LIF_WAIT_PPORT;
		return (1);
	case TX2_LIF_WAIT_PPORT:
		if (cmd != TX2_LIF_PPORT || n != 0)
			return (0);
		plan->phase = TX2_LIF_ACKED;
		return (1);
	default:
		return (0);
	}
}

#endif
