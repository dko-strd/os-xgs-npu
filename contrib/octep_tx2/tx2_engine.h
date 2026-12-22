/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Polled Port1 trial. Accept only the programmed ring image. Never
 * reuse a credit or a TX slot. No new allocations after bus mastering
 * except the ordinary FreeBSD Ethernet interface and network stack.
 */
#ifndef XGS_TX2_ENGINE_H
#define XGS_TX2_ENGINE_H

#include "tx2_storage.h"
#include "tx2_master.h"
#include "tx2_backend.h"

struct tx2_datapath {
	struct tx2_run rx;
	struct tx2_duplex duplex;
	struct tx2_backend backend;
	struct tx2_duplex_sample sample;
	uint8_t slot[TX2_OQ_BUFSIZE], other[TX2_OQ_BUFSIZE], witness[TX2_OQ_BUFSIZE];
	unsigned phase, q, observed, retries, iq_stores, oq_stores, oq_enables;
	unsigned failed_reg;
	uint64_t last_word;
	bool issued, iq_idle, rx_handed, tx_handed, tx_returned;
	int error, stop_error, backend_error;
};

static inline uint64_t
tx2_engine_time(void *arg __unused)
{
	return (sbttous(sbinuptime()));
}

static inline void
tx2_engine_wait(void *arg __unused, unsigned us)
{
	if (us <= TX2_RUN_DELAY_US)
		DELAY(us);
}

/* Check the completed RPC epoch without assuming the old IQ counter
 * is still unchanged after an actual instruction fetch.
 */
static int
tx2_engine_guard(void *arg, bool master)
{
	struct tx2_softc *sc = arg;
	struct tx2_transport *t = sc->lab.transport;
	struct tx2_datapath *dp = sc->lab.dp;
	unsigned completed = tx2_completed_calls();
	uint64_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc != parent || stopping || sc->stopping || dp == NULL ||
	    !sc->state.ready || sc->state.ring_ctl != TX2_RINGS_CTL ||
	    sc->lab.rings == NULL || sc->lab.rings->phase != TX2_RINGS_PROGRAMMED ||
	    sc->lab.rings->stores != TX2_STORAGE_PROGRAMMED ||
	    t == NULL || !t->configured || t->mapped != 3 || sc->lab.rpc != &t->rpc ||
	    t->rpc.phase != TX2_RPC_FINISHED || t->rpc.plan.phase != TX2_LIF_ACKED ||
	    !tx2_lab_mode(sc, master) ||
	    pci_read_config(sc->dev, sc->lab.pcie + PCIER_DEVICE_CTL, 2) != 0x2950 ||
	    tx2_arena_owned(sc->dev, sc->lab.tag, sc->lab.arena) ||
	    !tx2_ring_state(sc, TX2_RINGS_CTL) ||
	    tx2_read(t->page, 1, 0, 8, &word) || word != le64dec(t->state) ||
	    completed < 5 || completed > 1 + TX2_FRAME_PORTS * 4 ||
	    tx2_read(t->page, 1, TX2_RPC_POSTED, 8, &word) || word != completed ||
	    tx2_read(t->page, 1, TX2_RPC_DONE, 8, &word) || word != completed)
		return (EIO);
	return (0);
}

static int
tx2_engine_read(void *arg, unsigned reg, uint64_t *value)
{
	struct tx2_softc *sc = arg;
	int error;

	error = tx2_data_read(sc, reg, value);
	if (error == 0 && !sc->lab.dp->rx.drained) {
		sc->lab.dp->failed_reg = reg;
		sc->lab.dp->last_word = tx2_safe_value(reg, *value);
	}
	return (error);
}

static int
tx2_engine_sync(void *arg, bool before)
{
	struct tx2_softc *sc = arg;
	struct tx2_datapath *dp = sc->lab.dp;
	int error;

	if (before == dp->rx_handed)
		return (EALREADY);
	error = tx2_storage_sync(sc, before);
	if (error == 0)
		dp->rx_handed = before;
	return (error);
}

static int
tx2_engine_master(void *arg, bool enable)
{
	struct tx2_softc *sc = arg;
	struct tx2_datapath *dp = sc->lab.dp;

	if (!enable)
		return (tx2_master_off(sc));
	if (dp->rx.resets != TX2_RINGS_COUNT || dp->rx.enabled != 0 ||
	    !dp->rx_handed || dp->tx_handed || !dp->rx.master_attempted ||
	    tx2_engine_guard(sc, false) || tx2_storage_quiet(sc) || tx2_storage_rpc(sc) ||
	    pci_enable_busmaster(sc->dev))
		return (EBUSY);
	return (tx2_engine_guard(sc, true));
}

static int
tx2_engine_drain(void *arg)
{
	return (tx2_master_drain(arg, TX2_BUFFER_MAX));
}

/* Caller brackets each store with the PCI / IOMMU checks and an exact
 * action check. Limit the interrupt-off interval to the MMIO fence.
 */
static bool
tx2_engine_pair(struct tx2_softc *sc, unsigned q, bool input, bool enabled)
{
	const struct tx2_ring_iovas *map = &sc->lab.rings->iovas;
	unsigned offset = q * TX2_RING_STRIDE;
	uint64_t ctl;

	if (q >= TX2_RINGS_COUNT || (input && q != 0) ||
	    !tx2_ring_state(sc, TX2_RINGS_CTL) ||
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_EPVF_RING0)) != TX2_EPVF_PF)
		return (false);
	if (input) {
		ctl = bus_read_8(sc->bar0, TX2_IN_CONTROL0);
		return ((ctl & ~TX2_IN_IDLE) == TX2_RINGS_IN_CONFIG &&
		    bus_read_8(sc->bar0, TX2_IN_ENABLE0) == enabled &&
		    bus_read_8(sc->bar0, TX2_IN_INSTR_BADDR0) == map->iq &&
		    bus_read_8(sc->bar0, TX2_IN_INSTR_RSIZE0) == TX2_IQ_DESCS &&
		    bus_read_8(sc->bar0, TX2_IN_INT_LEVELS0) == 0 &&
		    bus_read_8(sc->bar0, TX2_IN_CNTS_ISM0) == 0);
	}
	ctl = bus_read_8(sc->bar0, offset + TX2_OUT_CONTROL0);
	return ((ctl & ~TX2_OUT_IDLE) == TX2_RINGS_OUT_CONFIG &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_ENABLE0) == enabled &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_SLIST_BADDR0) == map->oq[q] &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_SLIST_RSIZE0) == TX2_OQ_DESCS &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_INT_LEVELS0) == 0 &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_CNTS_ISM0) == 0);
}

static inline void
tx2_engine_store(struct tx2_softc *sc, unsigned reg, uint64_t value, unsigned width)
{
	bus_barrier(sc->bar0, reg, width, BUS_SPACE_BARRIER_WRITE);
	if (width == 4)
		bus_write_4(sc->bar0, reg, (uint32_t)value);
	else
		bus_write_8(sc->bar0, reg, value);
	bus_barrier(sc->bar0, reg, width, BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
}

/* Reset only while disabled, credit only after every enable read back.
 * The shutdown path has its own check independent of the old SDP ACK.
 */
static int
tx2_engine_arm_store(void *arg, unsigned reg, uint64_t value, unsigned width)
{
	struct tx2_softc *sc = arg;
	struct tx2_datapath *dp = sc->lab.dp;
	const struct tx2_run *r = &dp->rx;
	unsigned q = reg / TX2_RING_STRIDE;
	bool valid, credit, master = !r->master_off;
	register_t flags;

	if (!tx2_run_writable(reg, value, width, master) || value == 0 ||
	    tx2_engine_guard(sc, master) || dp->oq_stores + 1 != r->stores)
		return (EINVAL);
	credit = master && reg % TX2_RING_STRIDE == TX2_OUT_SLIST_DBELL0;
	if (!master) {
		if (q != r->resets || r->master_attempted)
			return (EINVAL);
	} else if (!dp->rx_handed || !r->master_attempted ||
	    (credit ? q != r->credited || r->enabled != TX2_RINGS_COUNT :
	    q != r->enabled || q + 1 != r->enabling))
		return (EINVAL);

	flags = intr_disable();
	valid = tx2_engine_pair(sc, q, false, credit) &&
	    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) == TX2_RINGS_ACK &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_OUT_SLIST_DBELL0)) == 0;
	if (valid) {
		dp->oq_stores++;
		if (master && !credit)
			dp->oq_enables++;
		tx2_engine_store(sc, reg, value, width);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static const struct tx2_run_ops tx2_engine_ops = {
	.guard = tx2_engine_guard, .verify = tx2_storage_verify, .sync = tx2_engine_sync,
	.master = tx2_engine_master, .read = tx2_engine_read, .write = tx2_engine_arm_store,
	.time_us = tx2_engine_time, .wait_us = tx2_engine_wait, .drain = tx2_engine_drain
};

static inline int
tx2_engine_arm(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_run *r = &dp->rx;
	struct tx2_run_session s = {
		.run = r, .rings = sc->lab.rings, .ops = &tx2_engine_ops, .arg = sc
	};
	uint64_t start;
	int error;

	if (r->attempted)
		return (EALREADY);
	r->attempted = true;
	dp->phase = 1;
	error = tx2_run_prepare(&s);
	if (error)
		return (error);
	dp->phase = 2;
	r->master_attempted = true;
	r->master_off = false;
	error = tx2_engine_master(sc, true);
	if (error)
		return (error);
	dp->phase = 3;
	start = tx2_engine_time(sc);
	error = tx2_run_arm(&s, start, false);
	if (error)
		return (error);
	dp->phase = 4;
	return (tx2_run_arm(&s, start, true));
}

/*
 * Only consume counted slots, never an address from an RX header.
 * Each slot is unique for the entire credit grant. This amd64 lab uses
 * coherent, pinned busdma memory. Compare two private copies including
 * the complete last cache line of the legal payload.
 */
static inline int
tx2_stream_copy(struct tx2_softc *sc, unsigned q, unsigned slot)
{
	struct tx2_datapath *dp = sc->lab.dp;
	const struct tx2_buffer *b;
	const uint8_t *src;
	size_t offset;

	if (q >= TX2_RINGS_COUNT || slot >= TX2_OQ_DESCS || !dp->rx_handed ||
	    slot >= dp->duplex.received[q] || slot != dp->duplex.consumed[q])
		return (EINVAL);
	b = &sc->lab.arena->region[TX2_BUF_RX(q)];
	offset = slot * TX2_OQ_STRIDE_MIN;
	if (offset + sizeof(dp->slot) > b->size)
		return (EOVERFLOW);
	src = (const uint8_t *)b->memory + offset;
	bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTREAD);
	memcpy(dp->slot, src, sizeof(dp->slot));
	atomic_thread_fence_seq_cst();
	memcpy(dp->other, src, sizeof(dp->other));
	bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD);
	if (!be64dec(dp->slot) || memcmp(dp->slot, dp->other, sizeof(dp->slot)) != 0)
		return (EAGAIN);
	dp->q = q;
	dp->observed++;
	return (0);
}

#endif
