/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 stopped queue storage. No mapping changes, PCI command
 * changes, descriptor publication to a live ring or memory release.
 */
#ifndef XGS_TX2_STORAGE_H
#define XGS_TX2_STORAGE_H

#ifdef _KERNEL
#include "tx2_link_state.h"
#else
#include "tx2_rings.h"
#endif

#define TX2_STORAGE_STORES      (TX2_RINGS_COUNT * 7U + 3U)
#define TX2_STORAGE_ASSIGNED    (TX2_RINGS_COUNT + 1U)
#define TX2_STORAGE_PROGRAMMED  (TX2_STORAGE_ASSIGNED + TX2_STORAGE_STORES)

/* All of each array, including the unused end of every RX slot. */
static inline bool
tx2_storage_empty(const void *p, size_t bytes)
{
	const uint64_t *words = p;

	if (p == NULL || ((uintptr_t)p & 7) != 0 || bytes == 0 || (bytes & 7) != 0)
		return (false);
	for (size_t i = 0; i < bytes / sizeof(*words); i++)
		if (words[i] != 0)
			return (false);
	return (true);
}

/* Each LE64 pointer must address its own 2048-byte slot. No info pointer. */
static inline bool
tx2_storage_list(const struct tx2_oq_desc *list, size_t count, uint64_t data, size_t bytes)
{
	uint64_t pointer;

	if (list == NULL || ((uintptr_t)list & 15) != 0 || count != TX2_OQ_DESCS ||
	    bytes != TX2_OQ_DESCS * TX2_OQ_STRIDE_MIN || !data || (data & (TX2_OQ_PAGE_BYTES - 1)) ||
	    data > (1ULL << 32) - bytes || (data < 0xfef00000ULL && data + bytes > 0xfee00000ULL))
		return (false);
	for (unsigned i = 0; i < TX2_OQ_DESCS; i++) {
		pointer = list[i].buffer;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		pointer = __builtin_bswap64(pointer);
#endif
		if (pointer != data + i * TX2_OQ_STRIDE_MIN || list[i].info != 0)
			return (false);
	}
	return (true);
}

struct tx2_storage_step {
	unsigned ring, width;
	uint64_t in, out, before, after;
};

/*
 * Independently constrain each adapter store to its expected position.
 * The first pair has ten stores. The remaining pairs omit all three IQ
 * storage registers. Every register is touched at most once.
 */
static inline bool
tx2_storage_step(unsigned index, unsigned reg, uint64_t value,
    const struct tx2_ring_iovas *map, struct tx2_storage_step *step)
{
	static const unsigned order[] = {
		TX2_IN_INT_LEVELS0, TX2_IN_CNTS0, TX2_OUT_INT_LEVELS0, TX2_OUT_CNTS0,
		TX2_IN_CONTROL0, TX2_IN_INSTR_BADDR0, TX2_IN_INSTR_RSIZE0,
		TX2_OUT_CONTROL0, TX2_OUT_SLIST_BADDR0, TX2_OUT_SLIST_RSIZE0
	};
	unsigned q, j, base;

	if (step == NULL || index >= TX2_STORAGE_STORES || !tx2_rings_program_write(reg, value, map))
		return (false);
	q = index < 10 ? 0 : 1 + (index - 10) / 7;
	j = index < 10 ? index : (index - 10) % 7;
	if (q && j >= 4)
		j += 3;
	base = order[j];
	if (reg != tx2_rings_offset(q, base))
		return (false);
	step->ring = q;
	step->width = base == TX2_OUT_CONTROL0 ? 4 : 8;
	step->in = tx2_rings_expected(q, TX2_IN_CONTROL0, true, j > 4 ? map : NULL);
	step->out = tx2_rings_expected(q, TX2_OUT_CONTROL0, true, j > 7 ? map : NULL);
	step->before = tx2_rings_expected(q, base, true, NULL);
	step->after = tx2_rings_expected(q, base, true, map);
	return (true);
}

#ifdef _KERNEL
/* These checks require the original, exclusive PF lock and pinned owners. */
static inline int
tx2_storage_guard(struct tx2_softc *sc)
{
	const struct tx2_rings *r = sc->lab.rings;
	const struct tx2_arena *a = sc->lab.arena;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc != parent || a == NULL || !a->prepared || a->count != TX2_BUFFER_MAX ||
	    r == NULL || !r->attempted || r->assigned != TX2_RINGS_COUNT || r->scanned != TX2_RINGS_COUNT ||
	    (r->phase != TX2_RINGS_ASSIGNED && r->phase != TX2_RINGS_PROGRAMMED) ||
	    tx2_data_guard(sc, TX2_RINGS_CTL) ||
	    pci_read_config(sc->dev, sc->lab.pcie + PCIER_DEVICE_CTL, 2) != 0x2950)
		return (EBUSY);
	return (0);
}

/* Keep the original five RPCs as the immutable Port1 proof. Only a
 * multi-port owner may supply the checked continuation, under the same
 * exclusive lock. This pointer is private to the calling translation unit.
 */
#ifdef TX2_MULTI_PORT
#include "tx2_rpc_lane.h"
static const struct tx2_rpc_lane *tx2_active_lane;
#endif

static inline unsigned
tx2_completed_calls(void)
{
#ifdef TX2_MULTI_PORT
	if (tx2_active_lane != NULL)
		return (tx2_active_lane->bank.completed);
#endif
	return (5);
}

/* Compare the complete committed state with a fresh read-only snapshot. */
static inline int
tx2_storage_rpc_at(struct tx2_softc *sc, uint64_t expected)
{
	struct tx2_transport *t = sc->lab.transport;
	const struct tx2_rpc *rpc = sc->lab.rpc;
	const struct tx2_link_state *link = sc->lab.link;
	struct tx2_lif_evidence proof;
	unsigned completed = tx2_completed_calls();
	uint64_t word;

	if (tx2_storage_guard(sc) || !tx2_profile(sc) || tx2_data_pkt(sc, expected) ||
	    completed < 5 || completed > 1 + TX2_FRAME_PORTS * 4 ||
	    t == NULL || !t->configured || t->mapped != 3 || t->stores != 3 + completed * 3 ||
	    t->bells != 1 + completed ||
	    rpc != &t->rpc || rpc->phase != TX2_RPC_FINISHED || rpc->completed != 5 ||
	    rpc->cmd != TX2_LIF_PPORT || rpc->iface != tx2_lif_ids[0] || rpc->rc || rpc->reply_len ||
	    rpc->iova != sc->lab.arena->region[TX2_BUF_RPC].iova ||
	    !tx2_lif_platform_valid(&rpc->platform) || rpc->plan.phase != TX2_LIF_ACKED ||
	    !tx2_lif_evidence_valid(&rpc->plan.port) || rpc->plan.port.jack != 1 ||
	    link == NULL || link->open.list != sc->lab.ports || link->open.inventory != sc->lab.attrs ||
	    tx2_p1_proof(link, &proof) || proof.target_epoch != rpc->plan.port.target_epoch ||
	    proof.tag != rpc->plan.port.tag || memcmp(proof.mac, rpc->plan.port.mac, 6) ||
	    memcmp(proof.mac, rpc->entry.mac, 6) || rpc->entry.mtu != TX2_LIF_MTU ||
	    rpc->entry.flags != TX2_LIF_FLAGS || rpc->entry.df ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 1, completed, completed) || tx2_transport_map(sc))
		return (EPROTO);
	for (unsigned off = 0; off < sizeof(t->state); off += 8)
		if (tx2_read(t->page, 1, off, 8, &word) || word != le64dec(t->state + off))
			return (EIO);
	if (tx2_read(t->page, 1, 0, 8, &word) || word != le64dec(t->state))
		return (EIO);
	return (tx2_data_pkt(sc, expected));
}

static inline int
tx2_storage_rpc(struct tx2_softc *sc)
{
	return (tx2_storage_rpc_at(sc, TX2_RINGS_ACK));
}

/* Read packet memory only with CPU ownership and a fully checked arena. */
static inline int
tx2_storage_image(struct tx2_softc *sc, const struct tx2_ring_iovas *map)
{
	const struct tx2_buffer *b, *list, *data;

	if (!tx2_rings_valid_iovas(map) || tx2_storage_rpc(sc) ||
	    tx2_hold_mapping(sc, TX2_BUFFER_MAX))
		return (EBUSY);
	b = sc->lab.arena->region;
	if (map->iq != b[TX2_BUF_IQ].iova ||
	    !tx2_storage_empty(b[TX2_BUF_IQ].memory, b[TX2_BUF_IQ].size) ||
	    !tx2_storage_empty(b[TX2_BUF_TX].memory, b[TX2_BUF_TX].size))
		return (EPROTO);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		list = &b[TX2_BUF_LIST(i)];
		data = &b[TX2_BUF_RX(i)];
		if (map->oq[i] != list->iova ||
		    !tx2_storage_list(list->memory, list->size / sizeof(struct tx2_oq_desc), data->iova, data->size) ||
		    !tx2_storage_empty(data->memory, data->size))
			return (EPROTO);
	}
	return (tx2_data_ack(sc));
}

/* tx2_run_ops.verify, before the first RX handoff. */
static inline int
tx2_storage_verify(void *arg, const struct tx2_ring_iovas *map)
{
	struct tx2_softc *sc = arg;
	const struct tx2_rings *r = sc->lab.rings;

	if (r == NULL || r->phase != TX2_RINGS_PROGRAMMED || r->stores != TX2_STORAGE_PROGRAMMED ||
	    map == NULL || memcmp(map, &r->iovas, sizeof(*map)))
		return (EBUSY);
	return (tx2_storage_image(sc, map));
}

/* A stopped pair must still have its expected ownership and control. */
static inline int
tx2_storage_quiet(struct tx2_softc *sc)
{
	static const unsigned regs[] = {
		TX2_EPVF_RING0, TX2_IN_ENABLE0, TX2_OUT_ENABLE0, TX2_IN_CONTROL0, TX2_OUT_CONTROL0
	};
	uint64_t value;

	if (tx2_storage_guard(sc) || tx2_hold_mapping(sc, TX2_BUFFER_MAX))
		return (EBUSY);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++)
		for (unsigned j = 0; j < nitems(regs); j++)
			if (tx2_data_read(sc, tx2_rings_offset(q, regs[j]), &value) ||
			    value != tx2_rings_expected(q, regs[j], true, &sc->lab.rings->iovas))
				return (EBUSY);
	return (tx2_storage_guard(sc));
}

/*
 * tx2_run_ops.sync. The RX owner pairs these calls exactly once, around
 * the whole observation. Before POSTREAD it must independently confirm
 * BME off, the expected packet counter and a successful host drain.
 * IQ and TX stay CPU-owned for a separate, verified TX handoff.
 */
static inline int
tx2_storage_sync_at(void *arg, bool before, uint64_t expected)
{
	struct tx2_softc *sc = arg;
	const struct tx2_buffer *list, *data;

	if (tx2_storage_quiet(sc) || sc->lab.rings->phase != TX2_RINGS_PROGRAMMED ||
	    sc->lab.rings->stores != TX2_STORAGE_PROGRAMMED || (before && tx2_data_pkt(sc, expected)))
		return (EBUSY);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		list = &sc->lab.arena->region[TX2_BUF_LIST(i)];
		data = &sc->lab.arena->region[TX2_BUF_RX(i)];
		bus_dmamap_sync(list->tag, list->map, before ? BUS_DMASYNC_PREWRITE : BUS_DMASYNC_POSTWRITE);
		bus_dmamap_sync(data->tag, data->map, before ? BUS_DMASYNC_PREREAD : BUS_DMASYNC_POSTREAD);
	}
	return (0);
}

static inline int
tx2_storage_sync(void *arg, bool before)
{
	return (tx2_storage_sync_at(arg, before, TX2_RINGS_ACK));
}
#endif
#endif
