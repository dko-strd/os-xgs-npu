/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * End an isolated TX2 run. Revoke PCI bus mastering even if an idle
 * check failed. Preserve the full DMA arena, masks and counters on all
 * paths. Never reset a doorbell here. The old SDP ACK can increment once.
 */
#ifndef XGS_TX2_STOP_H
#define XGS_TX2_STOP_H

#include "tx2_engine.h"

/*
 * An error after a store is ambiguous. Read back the live enable bit
 * under the exact PF claim. Only stop a queue owned by this experiment.
 * No retry if the normal IQ stop already reached the write primitive.
 */
static int
tx2_stop_pair(struct tx2_softc *sc, unsigned q, bool input)
{
	struct tx2_datapath *dp = sc->lab.dp;
	unsigned reg = tx2_rings_offset(q, input ? TX2_IN_ENABLE0 : TX2_OUT_ENABLE0);
	uint64_t enabled;
	register_t flags;
	bool valid;

	if (q >= TX2_RINGS_COUNT || (input && q != 0) || !tx2_lab_mode(sc, true) ||
	    tx2_data_read(sc, reg, &enabled) || enabled > 1)
		return (EIO);
	if (!enabled)
		return (0);
	if (input ? dp->iq_stores < 2 || dp->iq_stores >= 4 : q >= dp->oq_enables)
		return (EIO);
	flags = intr_disable();
	valid = tx2_engine_pair(sc, q, input, true);
	if (valid) {
		tx2_engine_store(sc, reg, 0, 8);
		if (input)
			dp->iq_stores++;
		else
			dp->oq_stores++;
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_stop_wait(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	uint64_t value, ctl;
	sbintime_t until = sbinuptime() + TX2_RUN_IDLE_US * SBT_1US;

	do {
		if (!tx2_lab_mode(sc, true) ||
		    tx2_data_read(sc, TX2_IN_ENABLE0, &value) || value > 1 ||
		    tx2_data_read(sc, TX2_IN_CONTROL0, &ctl) ||
		    (ctl & ~TX2_IN_IDLE) != TX2_RINGS_IN_CONFIG)
			return (EIO);
		dp->iq_idle = !value && (ctl & TX2_IN_IDLE);
		dp->rx.stopped = 0;
		for (unsigned i = 0; i < dp->rx.enabling; i++) {
			if (tx2_data_read(sc, tx2_rings_offset(i, TX2_OUT_ENABLE0), &value) ||
			    value > 1 || tx2_data_read(sc, tx2_rings_offset(i, TX2_OUT_CONTROL0), &ctl) ||
			    (ctl & ~TX2_OUT_IDLE) != TX2_RINGS_OUT_CONFIG)
				return (EIO);
			if (!value && (ctl & TX2_OUT_IDLE))
				dp->rx.stopped++;
		}
		if (dp->iq_idle && dp->rx.stopped == dp->rx.enabling) {
			dp->rx.idle = true;
			return (0);
		}
		DELAY(TX2_RUN_DELAY_US);
	} while (sbinuptime() < until);
	return (ETIMEDOUT);
}

static int
tx2_stop_verify(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_run *r = &dp->rx;
	struct tx2_run_session s = {
		.run = r, .rings = sc->lab.rings, .ops = &tx2_engine_ops, .arg = sc
	};
	uint64_t count, pkt, bell;

	if (tx2_engine_guard(sc, false) || tx2_storage_quiet(sc) ||
	    tx2_data_read(sc, TX2_IN_PKT_CNT0, &pkt) ||
	    tx2_data_read(sc, TX2_IN_CNTS0, &count) || (count >> 54) ||
	    tx2_data_read(sc, TX2_IN_INSTR_DBELL0, &bell) || (uint32_t)bell != 0 ||
	    pkt != TX2_RINGS_ACK + (unsigned)dp->issued || (uint32_t)count != (unsigned)dp->issued)
		return (EIO);
	for (unsigned i = 0; i < r->credited; i++) {
		r->counts[i] = dp->duplex.received[i];
		if (tx2_run_owner(&s, i) || tx2_run_count(&s, i) || tx2_run_credits(&s, i, false))
			return (EIO);
	}
	return (0);
}

static int
tx2_engine_stop(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_run *r = &dp->rx;
	const struct tx2_buffer *b;
	int error = 0;

	if (!r->master_attempted)
		return (r->master_off && tx2_idle(sc) ? 0 : EIO);
	if (dp->iq_stores >= 2 && dp->iq_stores < 4 && tx2_stop_pair(sc, 0, true))
		error = EIO;
	for (unsigned q = 0; q < dp->oq_enables; q++)
		if (tx2_stop_pair(sc, q, false))
			error = EIO;
	if (tx2_stop_wait(sc))
		error = EBUSY;
	r->master_off = tx2_master_off(sc) == 0;
	if (!r->master_off || tx2_engine_drain(sc))
		return (EIO);
	r->drained = true;
	if (error || tx2_stop_verify(sc))
		return (error ? error : EIO);
	if (dp->rx_handed && tx2_engine_sync(sc, false))
		return (EIO);
	r->synced = true;
	if (dp->tx_handed) {
		for (unsigned i = TX2_BUF_IQ; i <= TX2_BUF_TX; i++) {
			b = &sc->lab.arena->region[i];
			bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTWRITE);
		}
		dp->tx_returned = true;
	}
	r->complete = dp->duplex.complete && dp->issued && dp->tx_returned;
	return (0);
}
#endif
