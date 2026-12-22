/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Service a single, isolated ARP exchange. The peer uses a synthetic
 * locally administered address and the documentation prefix TEST-NET-1.
 * Packet and queue storage is retained even on success.
 */
#ifndef XGS_TX2_STREAM_H
#define XGS_TX2_STREAM_H

#include "tx2_stop.h"

static int
tx2_stream_sample(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_duplex_sample *s = &dp->sample;
	struct tx2_queue_side *iq = &s->in;
	uint64_t word;

	s->guarded = 0;
	if (tx2_engine_guard(sc, true) || !dp->rx_handed)
		return (EIO);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		if (!tx2_engine_pair(sc, q, false, true) ||
		    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CNTS0), &s->out[q]))
			return (EIO);
		if (q && (tx2_engine_read(sc, tx2_rings_offset(q, TX2_IN_ENABLE0), &word) || word))
			return (EIO);
	}
	if (tx2_engine_read(sc, TX2_EPVF_RING0, &s->epvf) ||
	    tx2_engine_read(sc, TX2_MBOX_ISM0, &s->mailbox_ism) ||
	    tx2_engine_read(sc, TX2_IN_PKT_CNT0, &s->pkt_cnt) ||
	    tx2_engine_read(sc, TX2_IN_ENABLE0, &iq->enable) ||
	    tx2_engine_read(sc, TX2_IN_CONTROL0, &iq->control) ||
	    tx2_engine_read(sc, TX2_IN_INSTR_BADDR0, &iq->base) ||
	    tx2_engine_read(sc, TX2_IN_INSTR_RSIZE0, &iq->size) ||
	    tx2_engine_read(sc, TX2_IN_INSTR_DBELL0, &iq->dbell) ||
	    tx2_engine_read(sc, TX2_IN_CNTS0, &iq->counts) ||
	    tx2_engine_read(sc, TX2_IN_INT_LEVELS0, &iq->levels) ||
	    tx2_engine_read(sc, TX2_IN_CNTS_ISM0, &iq->ism) ||
	    tx2_engine_read(sc, TX2_IN_INT_MDRT_CTL1_0, &iq->moderation) ||
	    tx2_engine_guard(sc, true))
		return (EIO);
	s->guarded = 1;
	s->synced = dp->tx_handed;
	s->now_us = tx2_engine_time(sc);
	return (0);
}

/*
 * Only consume counted slots, never an address from an RX header.
 * Each slot is unique for the entire credit grant. This amd64 lab uses
 * coherent, pinned busdma memory. Compare two private copies including
 * the complete last cache line of the legal payload.
 */
static int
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

static int
tx2_stream_ingress(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_duplex *d = &dp->duplex;
	unsigned slot, mbps;
	int error;

	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		if (d->received[q] > 64)
			return (EOVERFLOW);
		if (d->consumed[q] == d->received[q])
			continue;
		slot = d->consumed[q];
		error = tx2_stream_copy(sc, q, slot);
		if (error == EAGAIN) {
			if (++dp->retries > 32)
				return (ETIMEDOUT);
			continue;
		}
		if (error)
			return (error);
		error = tx2_duplex_ingress(d, q, slot, dp->slot, sizeof(dp->slot), 1);
		if (error == EINPROGRESS)
			continue;
		if (error)
			return (error);
		if (dp->backend.attempted)
			continue;
		memcpy(dp->witness, dp->slot, sizeof(dp->slot));
		mbps = sc->lab.link->scan.sample[1].ports[0].speed;
		dp->phase = 6;
		error = tx2_backend_begin(&dp->backend, d, mbps);
		if (error)
			return (error);
		if (tx2_engine_guard(sc, true) ||
		    tx2_engine_time(sc) - d->start_us >= TX2_DUPLEX_WINDOW_US - TX2_DUPLEX_TX_US)
			return (ETIMEDOUT);
	}
	return (0);
}

static int
tx2_stream_reply(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_duplex *d = &dp->duplex;
	struct tx2_backend *b = &dp->backend;
	const struct tx2_buffer *iq, *tx;
	uint8_t frame[TX2_FRAME_MIN];
	int error;

	if (!b->attempted || dp->tx_handed)
		return (0);
	error = tx2_backend_poll(b);
	if (error == EINPROGRESS)
		return (0);
	if (error)
		return (error);
	if (!b->delivered) {
		dp->phase = 7;
		error = tx2_backend_rx(b, dp->witness, sizeof(dp->witness));
		if (error)
			return (error);
	}
	error = tx2_backend_take(b, frame);
	if (error == EINPROGRESS)
		return (0);
	if (error)
		return (error);
	dp->phase = 8;
	error = tx2_duplex_reply(d, frame, sizeof(frame), 1);
	if (error)
		return (error);
	iq = &sc->lab.arena->region[TX2_BUF_IQ];
	tx = &sc->lab.arena->region[TX2_BUF_TX];
	if (tx2_engine_guard(sc, true) || !tx2_engine_pair(sc, 0, true, false) ||
	    iq->writable || tx->writable || iq->iova != sc->lab.rings->iovas.iq ||
	    tx->iova != d->evidence.iova || le64dec(d->send.instruction) != tx->iova ||
	    !tx2_storage_empty(iq->memory, iq->size) || !tx2_storage_empty(tx->memory, tx->size))
		return (EIO);
	memcpy(tx->memory, d->send.payload, sizeof(d->send.payload));
	memcpy(iq->memory, d->send.instruction, sizeof(d->send.instruction));
	if (memcmp(tx->memory, d->send.payload, sizeof(d->send.payload)) ||
	    memcmp(iq->memory, d->send.instruction, sizeof(d->send.instruction)))
		return (EIO);
	bus_dmamap_sync(tx->tag, tx->map, BUS_DMASYNC_PREWRITE);
	bus_dmamap_sync(iq->tag, iq->map, BUS_DMASYNC_PREWRITE);
	atomic_thread_fence_seq_cst();
	dp->tx_handed = true;
	return (0);
}

/* Only an IQ0 enable following a fresh reset, one verified post and one
 * disable can be requested by the duplex state machine. No direct send.
 */
static int
tx2_stream_action(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_duplex *d = &dp->duplex;
	const struct tx2_duplex_action *a = &d->action;
	bool valid;
	register_t flags;

	if (!dp->tx_handed || !tx2_duplex_action_valid(d) || dp->iq_stores + 1U != (unsigned)a->op ||
	    tx2_engine_guard(sc, true) || dp->issued != (a->op == TX2_DUPLEX_DISABLE) ||
	    tx2_engine_time(sc) - d->arm_us >= TX2_DUPLEX_TX_US)
		return (EPERM);
	flags = intr_disable();
	valid = tx2_engine_pair(sc, 0, true, a->op >= TX2_DUPLEX_POST) &&
	    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) == TX2_RINGS_ACK + (unsigned)dp->issued &&
	    (uint32_t)bus_read_8(sc->bar0, TX2_IN_CNTS0) == (unsigned)dp->issued &&
	    (uint32_t)bus_read_8(sc->bar0, TX2_IN_INSTR_DBELL0) == 0;
	if (valid) {
		dp->iq_stores++;
		if (a->op == TX2_DUPLEX_POST)
			dp->issued = true;
		atomic_thread_fence_seq_cst();
		tx2_engine_store(sc, a->reg, a->value, a->width);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (tx2_duplex_result(d, valid ? 0 : EIO));
}

static int
tx2_stream(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	const struct tx2_buffer *tx = &sc->lab.arena->region[TX2_BUF_TX];
	struct tx2_send_evidence e = {
		.rings = sc->lab.rings, .rpc = sc->lab.rpc, .target_epoch = sc->lab.link->target_epoch,
		.iova = tx->iova, .page_len = tx->size, .read_only_confirmed = !tx->writable,
		.isolated = sc->lab.link->peer, .peer_mac = { 2, 0, 0, 0, 0, 2 },
		.local_ip = { 192, 0, 2, 1 }, .peer_ip = { 192, 0, 2, 2 }
	};
	struct tx2_duplex *d = &dp->duplex;
	int error;

	dp->phase = 5;
	error = tx2_duplex_begin(d, &dp->rx, sc->lab.ports, &e, tx2_engine_time(sc));
	if (error)
		return (error);
	for (;;) {
		error = tx2_stream_sample(sc);
		if (error)
			return (error);
		error = tx2_duplex_poll(d, &dp->sample);
		if (error != EINPROGRESS)
			return (error);
		if (d->action.op != TX2_DUPLEX_NONE) {
			dp->phase = 9;
			error = tx2_stream_action(sc);
			if (error)
				return (error);
			continue;
		}
		if (d->prepared) {
			DELAY(10);
			continue;
		}
		if ((error = tx2_stream_ingress(sc)) || (error = tx2_stream_reply(sc)))
			return (error);
		if (!dp->tx_handed)
			pause("tx2port", 1);
	}
}

#endif
