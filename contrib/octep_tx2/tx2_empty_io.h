/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Explicit acknowledgement on a fully parked XGS 4500r1 PF only.
 * SDK10.22.03 cavm-csrs-dpi.h:15803-15912 specifies W1C bit 34.
 * Marvell's CN9K PF output error handler confirms the 64-bit access.
 * Never echo the status word or acknowledge a live ring here.
 */
#ifndef XGS_TX2_EMPTY_IO_H
#define XGS_TX2_EMPTY_IO_H

#include "tx2_empty.h"
#include "tx2_fabric.h"

struct tx2_empty_io {
	struct tx2_softc *sc;
	struct tx2_fabric *fabric;
	struct tx2_empty *record;
	struct tx2_empty_epoch epoch;
};

static bool
tx2_empty_parked(struct tx2_empty_io *io)
{
	struct tx2_softc *sc = io->sc;
	struct tx2_fabric *f = io->fabric;

	sx_assert(&sc->lock, SA_XLOCKED);
	return (f && tx2_fabric_owner(sc) == f && tx2_active_lane == &f->lane &&
	    tx2_mb_packet == f->old.packet && !f->pending && !f->old.sent && !f->old.iq_bell &&
	    f->old.disabled == TX2_EMPTY_RINGS && f->windows && f->windows == io->epoch.windows &&
	    io->epoch.target == f->lane.bank.target_epoch && f->old.packet == io->epoch.packet &&
	    (f->lane.phase == TX2_RPC_LANE_IDLE || f->lane.phase == TX2_RPC_LANE_FINISHED) &&
	    tx2_lab_pci(sc));
}

/* One independent comparison for each of the 16 pairs. A normal
 * tx2_rest_errors() scan still rejects DBELL_EMPTY in every context.
 */
static int
tx2_empty_pair(struct tx2_softc *sc, unsigned q, unsigned mask)
{
	struct tx2_rest_reader rd = { .sc = sc, .q = q };
	struct tx2_queue_state pair;
	uint64_t want = TX2_R_ERR_PORT_DIS;
	register_t flags;
	bool valid;

	if (q >= TX2_RINGS_COUNT || tx2_queue_scan(&pair, tx2_rest_read, &rd) != EBUSY ||
	    !pair.complete || pair.blocked != TX2_Q_STORAGE || pair.in.dbell ||
	    pair.in.counts || pair.out.dbell || pair.out.counts)
		return (EIO);
	if (mask & (1U << q))
		want |= TX2_R_ERR_DBELL_EMPTY;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL) &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_R_ERR_TYPE0)) == want &&
	    tx2_ring_state(sc, TX2_RINGS_CTL);
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_empty_inspect(void *arg, unsigned mask)
{
	struct tx2_empty_io *io = arg;
	struct tx2_softc *sc = io->sc;
	struct tx2_fabric *f = io->fabric;
	struct tx2_rpc_lane_view v;
	struct tx2_rest_memory m;
	const struct tx2_buffer *b;

	if ((mask & ~TX2_EMPTY_RINGS) || !tx2_empty_parked(io) ||
	    tx2_engine_guard(sc, false) || tx2_storage_rpc_at(sc, io->epoch.packet) ||
	    tx2_storage_quiet(sc) || tx2_master_drain(sc, TX2_BUFFER_MAX) ||
	    !tx2_jacks_idle(&tx2_get_ops, sc) ||
	    tx2_fabric_snapshot(sc->lab.transport, &v, true) ||
	    !tx2_rpc_lane_matches(&f->lane, &v, NULL, f->lane.bank.completed))
		return (EBUSY);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++)
		if (f->old.count[q] || f->old.bell[q] || tx2_empty_pair(sc, q, mask))
			return (EIO);
	b = &sc->lab.arena->region[TX2_BUF_IQ];
	if (!tx2_storage_empty(b->memory, b->size))
		return (EPROTO);
	b = &sc->lab.arena->region[TX2_BUF_TX];
	if (!tx2_storage_empty(b->memory, b->size) ||
	    tx2_rest_memory(sc, &f->old, &f->last, f->trial->duplex.evidence.peer_mac, &m) ||
	    m.packets || !tx2_empty_parked(io) || tx2_engine_guard(sc, false) ||
	    tx2_data_pkt(sc, io->epoch.packet))
		return (EIO);
	return (0);
}

static int
tx2_empty_store(void *arg, unsigned q, uint64_t bit)
{
	struct tx2_empty_io *io = arg;
	struct tx2_softc *sc = io->sc;
	struct tx2_empty *s = io->record;
	unsigned reg, offset;
	register_t flags;
	bool valid;

	if (q >= TX2_RINGS_COUNT || bit != TX2_R_ERR_DBELL_EMPTY ||
	    !tx2_empty_current(s, &io->epoch) || s->failed || s->ready ||
	    !(s->mask & (1U << q)) || (s->attempted & ~s->cleared) != (1U << q) ||
	    !tx2_empty_parked(io) || tx2_engine_guard(sc, false) ||
	    tx2_data_pkt(sc, io->epoch.packet))
		return (EPERM);
	reg = tx2_rings_offset(q, TX2_R_ERR_TYPE0);
	offset = q * TX2_RING_STRIDE;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL) && tx2_engine_pair(sc, q, false, false) &&
	    bus_read_8(sc->bar0, offset + TX2_OUT_CONTROL0) == (TX2_OUT_IDLE | TX2_RINGS_OUT_CONFIG) &&
	    !bus_read_8(sc->bar0, offset + TX2_IN_ENABLE0) &&
	    !bus_read_8(sc->bar0, offset + TX2_OUT_CNTS0) &&
	    !bus_read_8(sc->bar0, offset + TX2_OUT_SLIST_DBELL0) &&
	    bus_read_8(sc->bar0, reg) == (TX2_R_ERR_PORT_DIS | TX2_R_ERR_DBELL_EMPTY) &&
	    tx2_empty_fresh(s, tx2_engine_time(sc));
	if (valid) {
		tx2_engine_store(sc, reg, TX2_R_ERR_DBELL_EMPTY, 8);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL) &&
		    bus_read_8(sc->bar0, reg) == TX2_R_ERR_PORT_DIS;
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_empty_action(struct tx2_softc *sc, struct tx2_fabric *f, struct tx2_empty *s,
    bool ack, unsigned mask)
{
	static const struct tx2_empty_ops ops = {
		.time = tx2_engine_time, .inspect = tx2_empty_inspect, .ack = tx2_empty_store
	};
	struct tx2_empty_io io = {
		.sc = sc, .fabric = f, .record = s,
		.epoch = { .target = f->lane.bank.target_epoch, .packet = f->old.packet,
		    .windows = f->windows }
	};
	int error;

	if (!ack)
		return (tx2_empty_check(s, &io.epoch, mask, &ops, &io));
	error = tx2_empty_ack(s, &io.epoch, mask, &ops, &io);
	if (!error && tx2_fabric_quiet(sc, f)) {
		s->failed = true;
		error = EIO;
	}
	if (s->failed)
		f->fault = true;
	return (error);
}
#endif
