/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 RPC windows, shared under the PF lock. The interrupt
 * distributor has no read accessor. The only possible notification
 * is one 32-bit write of the negotiated first RPC SPI to SETSPI_NSR.
 */
#ifndef XGS_TX2_TRANSPORT_H
#define XGS_TX2_TRANSPORT_H

#include "tx2_hold.h"
#include <sys/endian.h>

#define TX2_RPC_BASE            (TX2_TABLE_OFFSET + 3 * TX2_FACILITY_SIZE)
#define TX2_RPC_SPI             155U

_Static_assert(PAGE_SIZE == TX2_RPC_DESC_OFF, "LO descriptors on page two");
_Static_assert(TX2_GICD_OFFSET == 0x03c00040U, "XGS 4500r1 SETSPI_NSR");

struct tx2_transport {
	struct resource_map windows[3];
	struct tx2_page page[3]; /* scratch, state, descriptors */
	struct tx2_rpc rpc;
	uint8_t state[TX2_RPC_STATE_BYTES];
	unsigned mapped, stores, bells, polls;
	bool configured;
};

static inline int
tx2_transport_guard(struct tx2_softc *sc, bool master)
{
	struct tx2_transport *t = sc->lab.transport;
	const uint32_t *map = sc->state.fw.map;
	uint64_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc != parent || stopping || sc->stopping || t == NULL || t->mapped != 3 ||
	    sc->lab.rpc != &t->rpc || sc->lab.arena == NULL || !sc->lab.arena->prepared ||
	    sc->lab.arena->count != 1 || sc->lab.rings == NULL ||
	    sc->lab.rings->phase != TX2_RINGS_ASSIGNED ||
	    sc->state.ring_ctl != TX2_RINGS_CTL || !sc->state.ready ||
	    !tx2_valid_map(map) || map[13] != TX2_RPC_BASE || map[15] != TX2_RPC_SPI ||
	    map[16] != 5 || !tx2_lab_mode(sc, master) ||
	    pci_read_config(sc->dev, sc->lab.pcie + PCIER_DEVICE_CTL, 2) != 0x2950 ||
	    tx2_data_read(sc, TX2_IN_PKT_CNT0, &word) || word != TX2_RINGS_ACK)
		return (EIO);
	return (0);
}

/* Check the live routing table too, never just a cached SPI. */
static inline int
tx2_transport_map(struct tx2_softc *sc)
{
	struct tx2_firmware fw = { 0 };

	if (tx2_collect(sc->page, &fw) ||
	    memcmp(sc->state.fw.map, fw.map, sizeof(fw.map)) != 0 ||
	    fw.target != 1 || fw.host != 0 || fw.cookie != 0xcafebabe || fw.body != 0x34)
		return (EPROTO);
	return (0);
}

static inline int
tx2_transport_snapshot(struct tx2_softc *sc, bool master)
{
	struct tx2_transport *t = sc->lab.transport;
	uint64_t word;

	if (tx2_transport_guard(sc, master))
		return (EIO);
	for (unsigned off = 0; off < sizeof(t->state); off += 8) {
		if (tx2_read(t->page, 1, off, 8, &word))
			return (EIO);
		le64enc(t->state + off, word);
	}
	if (tx2_read(t->page, 1, 0, 8, &word) || word != le64dec(t->state))
		return (EIO);
	return (0);
}

/* No pending request or stale descriptor may be silently overwritten. */
static inline int
tx2_transport_slot(struct tx2_transport *t, unsigned slot, const uint8_t *want)
{
	uint64_t word;

	if (slot >= TX2_RPC_DESC_COUNT)
		return (EINVAL);
	for (unsigned off = 0; off < TX2_RPC_DESC_BYTES; off += 8)
		if (tx2_read(t->page, 2, slot * TX2_RPC_DESC_BYTES + off, 8, &word) ||
		    word != (want == NULL ? 0 : le64dec(want + off)))
			return (EBUSY);
	return (0);
}

/* Private primitive for the fixed state and descriptor words below.
 * No general-purpose register or host data is accepted from a sysctl.
 */
static inline int
tx2_transport_write(struct tx2_softc *sc, unsigned page, unsigned off, uint64_t word)
{
	struct tx2_transport *t = sc->lab.transport;
	bus_space_handle_t h;
	register_t flags;
	bool valid;

	if (t == NULL || (off & 7) != 0)
		return (EINVAL);
	if (page == 1) {
		if (t->rpc.phase == TX2_RPC_CONFIGURING) {
			if ((off != 88 && off != 96 && off != 0) || word != le64dec(tx2_rpc_lo.data + off))
				return (EINVAL);
		} else if (t->rpc.phase != TX2_RPC_PENDING || off != TX2_RPC_POSTED ||
		    word != t->rpc.completed + 1U || word > 5)
			return (EINVAL);
	} else if (page != 2 || t->rpc.phase != TX2_RPC_PENDING ||
	    t->rpc.completed >= 5 || off / TX2_RPC_DESC_BYTES != t->rpc.completed)
		return (EINVAL);
	if (tx2_transport_guard(sc, page == 1 && off == TX2_RPC_POSTED))
		return (EIO);
	h = t->page[page].handle;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	if (valid) {
		bus_space_barrier(X86_BUS_SPACE_MEM, h, off, 8, BUS_SPACE_BARRIER_WRITE);
		t->stores++;
		bus_space_write_8(X86_BUS_SPACE_MEM, h, off, word);
		bus_space_barrier(X86_BUS_SPACE_MEM, h, off, 8,
		    BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

/* Never read the GIC distributor, including for posted-write flushes. */
static inline int
tx2_transport_notify(struct tx2_softc *sc, bool master)
{
	struct tx2_transport *t = sc->lab.transport;
	bus_space_handle_t h;
	register_t flags;
	bool valid;

	if (tx2_transport_guard(sc, master) || tx2_transport_map(sc) ||
	    (master && (t->rpc.phase != TX2_RPC_PENDING || t->bells != t->rpc.completed + 1U)) ||
	    (!master && (t->rpc.phase != TX2_RPC_CONFIGURING || t->bells != 0)))
		return (EIO);
	h = t->windows[2].r_bushandle;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	if (valid) {
		t->bells++;
		bus_space_write_4(X86_BUS_SPACE_MEM, h, TX2_GICD_OFFSET & PAGE_MASK, TX2_RPC_SPI);
		bus_space_barrier(X86_BUS_SPACE_MEM, h, TX2_GICD_OFFSET & PAGE_MASK, 4,
		    BUS_SPACE_BARRIER_WRITE);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

#endif
