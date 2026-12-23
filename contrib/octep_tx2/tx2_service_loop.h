/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Polled data path for one measured jack and an isolated peer. The only TX source
 * is the FreeBSD interface. Leave packet checksums to the native stack.
 */
#ifndef XGS_TX2_SERVICE_LOOP_H
#define XGS_TX2_SERVICE_LOOP_H

#include "tx2_cycle.h"

#define TX2_CYCLE_RX_LIMIT      2048U
#define TX2_CYCLE_TX_LIMIT      (TX2_IQ_DESCS - 1U)
#define TX2_CYCLE_WAIT          (100 * SBT_1MS)

static int
tx2_cycle_sample(struct tx2_softc *sc, struct tx2_cycle *c)
{
	struct tx2_datapath *dp = &c->dp;
	struct tx2_duplex *d = &dp->duplex;
	uint64_t word;
	uint32_t n;

	if (sc->lab.dp != dp || !dp->rx_handed || dp->tx_handed || !c->iq_enabled ||
	    dp->rx.credited != TX2_RINGS_COUNT || c->posts != c->completions ||
	    tx2_engine_guard(sc, true) || !tx2_engine_pair(sc, 0, true, true) ||
	    tx2_engine_read(sc, TX2_IN_PKT_CNT0, &word) ||
	    !tx2_cursor_pkt(word, c->old.packet, c->posts) ||
	    tx2_engine_read(sc, TX2_IN_CNTS0, &word) || !tx2_cursor_count(word, c->posts) ||
	    tx2_engine_read(sc, TX2_IN_INSTR_DBELL0, &word) || !tx2_cursor_iq(word, c->posts))
		return (EIO);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		if (!tx2_engine_pair(sc, q, false, true) ||
		    (q && (tx2_engine_read(sc, tx2_rings_offset(q, TX2_IN_ENABLE0), &word) || word)) ||
		    tx2_rest_errors(sc, q, &word) ||
		    tx2_engine_read(sc, tx2_rings_offset(q, TX2_OUT_CNTS0), &word))
			return (EIO);
		n = (uint32_t)word;
		if (!tx2_cursor_count(word, n) || n < d->received[q] || n > TX2_RUN_CREDITS)
			return (EPROTO);
		d->received[q] = n;
		if (n >= TX2_CYCLE_RX_LIMIT)
			return (ENOSPC);
	}
	d->polls++;
	return (0);
}

static int
tx2_cycle_ingress(struct tx2_softc *sc, struct tx2_cycle *c, const struct tx2_frame_port *port)
{
	const uint8_t *peer = c->trial->duplex.evidence.peer_mac;
	struct tx2_datapath *dp = &c->dp;
	struct tx2_duplex *d = &dp->duplex;
	struct tx2_frame_rx frame;
	int error;

	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		if (d->consumed[q] == d->received[q])
			continue;
		error = tx2_stream_copy(sc, q, d->consumed[q]);
		if (error == EAGAIN) {
			if (++dp->retries > 64)
				return (ETIMEDOUT);
			continue;
		}
		if (error)
			return (error);
		if (!tx2_frame_parse_rx(dp->slot, sizeof(dp->slot), port, 1, &frame) ||
		    memcmp(frame.frame + 6, peer, 6))
			return (EPROTO);
		d->consumed[q]++;
		error = tx2_native_rx(&c->port, dp->slot, sizeof(dp->slot));
		if (error == EACCES || error == ENETDOWN || error == ENOBUFS) {
			c->skipped++;
			continue;
		}
		if (error)
			return (error);
		switch (be16dec(frame.frame + 12 + tx2_frame_tag_bytes(frame.frame))) {
		case 0x0800: c->in4++; break;
		case 0x0806: c->arp++; break;
		case 0x86dd: c->in6++; break;
		default: return (EPROTO);
		}
		atomic_add_int(&c->rx, 1);
	}
	return (0);
}

/* IN_CNTS is the TX buffer retirement index in both host drivers.
 * Also demand an idle engine, an empty doorbell at exactly the next
 * offset, and the 36-bit statistic increment before reusing a page.
 */
static int
tx2_cycle_retire(struct tx2_softc *sc, struct tx2_cycle *c)
{
	sbintime_t until = sbinuptime() + TX2_CYCLE_WAIT;
	struct tx2_datapath *dp = &c->dp;
	const struct tx2_buffer *b;
	uint64_t pkt, word, bell, ctl;

	if (!dp->tx_handed || c->posts != c->completions + 1)
		return (EPERM);
	do {
		if (tx2_engine_guard(sc, true) || !tx2_engine_pair(sc, 0, true, true) ||
		    tx2_rest_errors(sc, 0, &word) ||
		    tx2_engine_read(sc, TX2_IN_CNTS0, &word) ||
		    tx2_engine_read(sc, TX2_IN_PKT_CNT0, &pkt) ||
		    tx2_engine_read(sc, TX2_IN_INSTR_DBELL0, &bell) ||
		    tx2_engine_read(sc, TX2_IN_CONTROL0, &ctl))
			return (EIO);
		if ((!tx2_cursor_count(word, c->posts) && !tx2_cursor_count(word, c->completions)) ||
		    (!tx2_cursor_pkt(pkt, c->old.packet, c->posts) &&
		    !tx2_cursor_pkt(pkt, c->old.packet, c->completions)) ||
		    (uint32_t)bell > 1 || (bell >> 32) >= TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES ||
		    (ctl & ~TX2_IN_IDLE) != TX2_RINGS_IN_CONFIG)
			return (EPROTO);
		if ((uint32_t)word == c->posts && pkt == c->old.packet + c->posts &&
		    (ctl & TX2_IN_IDLE) && tx2_cursor_iq(bell, c->posts)) {
			for (unsigned i = TX2_BUF_IQ; i <= TX2_BUF_TX; i++) {
				b = &sc->lab.arena->region[i];
				bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTWRITE);
			}
			dp->tx_handed = false;
			c->completions++;
			atomic_add_int(&c->tx, 1);
			return (0);
		}
		DELAY(10);
	} while (sbinuptime() < until);
	return (ETIMEDOUT);
}

/* Caller proves eligibility of this IQ slot. The first-grant owner
 * never wraps. The replenishing owner requires a fresh slot ticket.
 */
static int
tx2_cycle_stage(struct tx2_softc *sc, struct tx2_cycle *c, unsigned slot,
    const struct tx2_frame_port *port, const uint8_t mac[6], const uint8_t peer[6])
{
	const struct tx2_buffer *iq = &sc->lab.arena->region[TX2_BUF_IQ];
	const struct tx2_buffer *tx = &sc->lab.arena->region[TX2_BUF_TX];
	const struct tx2_ring_iovas *map = &sc->lab.rings->iovas;
	struct tx2_native_frame *f = &c->frame;
	struct tx2_linear *img = &c->image;
	struct tx2_datapath *dp = &c->dp;
	uint8_t *entry;
	int error;

	if (sc->lab.dp != dp || !c->iq_enabled || dp->tx_handed || c->posts != c->completions ||
	    slot != c->posts % TX2_IQ_DESCS || f->port.jack != port->jack || f->port.tag != port->tag ||
	    iq->writable || tx->writable || iq->iova != map->iq || tx->iova != c->trial->duplex.evidence.iova ||
	    iq->size != TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES || tx->size != TX2_OQ_PAGE_BYTES ||
	    tx2_engine_guard(sc, true))
		return (EPERM);
	if (!peer || (!(f->frame[0] & 1) && memcmp(f->frame, peer, 6)))
		return (EACCES);
	error = tx2_linear_prepare(img, map, tx->iova, port, mac, f->frame, f->length);
	if (error)
		return (error);
	entry = (uint8_t *)iq->memory + slot * TX2_IQ_INSTR_BYTES;
	if (!tx2_storage_empty(entry, TX2_IQ_INSTR_BYTES))
		return (EPROTO);
	memcpy(tx->memory, img->payload, sizeof(img->payload));
	memcpy(entry, img->instruction, sizeof(img->instruction));
	if (tx2_linear_verify(img, map, tx->iova, port, mac, f->frame, f->length) ||
	    memcmp(tx->memory, img->payload, sizeof(img->payload)) ||
	    memcmp(entry, img->instruction, sizeof(img->instruction)))
		return (EIO);
	bus_dmamap_sync(tx->tag, tx->map, BUS_DMASYNC_PREWRITE);
	bus_dmamap_sync(iq->tag, iq->map, BUS_DMASYNC_PREWRITE);
	dp->tx_handed = true;
	atomic_thread_fence_seq_cst();
	return (0);
}

static int
tx2_cycle_kick(struct tx2_softc *sc, struct tx2_cycle *c)
{
	struct tx2_datapath *dp = &c->dp;
	register_t flags;
	bool valid;

	if (sc->lab.dp != dp || !dp->tx_handed || c->posts != c->completions ||
	    tx2_engine_guard(sc, true) || sbinuptime() >= c->until)
		return (EIO);
	flags = intr_disable();
	valid = !tx2_cycle_halted(c) && tx2_engine_pair(sc, 0, true, true) &&
	    (bus_read_8(sc->bar0, TX2_IN_CONTROL0) & TX2_IN_IDLE) &&
	    tx2_cursor_pkt(bus_read_8(sc->bar0, TX2_IN_PKT_CNT0), c->old.packet, c->posts) &&
	    tx2_cursor_count(bus_read_8(sc->bar0, TX2_IN_CNTS0), c->posts) &&
	    tx2_cursor_iq(bus_read_8(sc->bar0, TX2_IN_INSTR_DBELL0), c->posts);
	if (valid) {
		dp->iq_stores++;
		c->posts++;
		tx2_engine_store(sc, TX2_IN_INSTR_DBELL0, 1, 4);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_cycle_post(struct tx2_softc *sc, struct tx2_cycle *c,
    const struct tx2_frame_port *port, const uint8_t mac[6])
{
	const struct tx2_native_frame *f = &c->frame;
	int error;

	if (c->posts >= TX2_CYCLE_TX_LIMIT)
		return (EPERM);
	if ((error = tx2_cycle_stage(sc, c, c->posts, port, mac, c->trial->duplex.evidence.peer_mac)) ||
	    (error = tx2_cycle_kick(sc, c)) || (error = tx2_cycle_retire(sc, c)))
		return (error);
	switch (be16dec(f->frame + 12 + tx2_frame_tag_bytes(f->frame))) {
	case 0x0800: c->out4++; break;
	case 0x0806: c->outarp++; break;
	case 0x86dd: c->out6++; break;
	default: return (EPROTO);
	}
	return (0);
}

static inline int
tx2_cycle_service(struct tx2_softc *sc, struct tx2_cycle *c,
    const struct tx2_frame_port *port, const uint8_t mac[6], unsigned speed)
{
	struct tx2_native_status status;
	unsigned before;
	int error;

	atomic_store_rel_int(&c->progress, 4);
	while (sbinuptime() + SBT_1MS * 20 < c->until && !atomic_load_acq_int(&c->halt)) {
		error = tx2_cycle_sample(sc, c);
		if (error == ENOSPC)
			return (0);
		if (error)
			return (error);
		tx2_native_status(&c->port, &status);
		if (status.admin && !status.link) {
			error = tx2_native_link(&c->port, speed);
			if (error && error != EINPROGRESS)
				return (error);
		}
		before = c->dp.observed + c->posts;
		if ((error = tx2_cycle_ingress(sc, c, port)))
			return (error);
		for (unsigned i = 0; i < 8; i++) {
			if (c->posts == TX2_CYCLE_TX_LIMIT || atomic_load_acq_int(&c->halt))
				return (0);
			error = tx2_native_take(&c->port, &c->frame);
			if (error == EAGAIN || error == ENETDOWN)
				break;
			if (error || (error = tx2_cycle_post(sc, c, port, mac)))
				return (error);
		}
		if (before == c->dp.observed + c->posts)
			pause("tx2port", 1);
	}
	return (0);
}

/* A single bounded shutdown attempt even when an enable readback,
 * post or completion check failed. The PCI command step is independent.
 */
static int
tx2_cycle_quiesce(struct tx2_softc *sc, struct tx2_cycle *c)
{
	struct tx2_datapath *dp = &c->dp;
	struct tx2_run *r = &dp->rx;
	int error = 0;

	if (!r->master_attempted)
		return (tx2_idle(sc) ? 0 : EIO);
	if (c->iq_enabled && tx2_disable_owned(sc, 0, true))
		error = EIO;
	for (unsigned q = 0; q < dp->oq_enables; q++)
		if (tx2_disable_owned(sc, q, false))
			error = EIO;
	if (tx2_stop_wait(sc))
		error = EBUSY;
	r->master_off = tx2_master_off(sc) == 0;
	if (!r->master_off || tx2_engine_drain(sc))
		return (EIO);
	r->drained = true;
	if (error || r->credited != TX2_RINGS_COUNT || c->posts != c->completions || dp->tx_handed)
		return (error ? error : EIO);
	return (0);
}

static inline int
tx2_cycle_stop(struct tx2_softc *sc, struct tx2_cycle *c)
{
	struct tx2_datapath *dp = &c->dp;
	struct tx2_run *r = &dp->rx;
	int error = tx2_cycle_quiesce(sc, c);

	if (error || !r->master_attempted)
		return (error);
	if (tx2_rest_read_all(sc, &c->next, c->old.packet + c->posts, c->posts, true))
		return (EIO);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++)
		if (c->next.count[q] < dp->duplex.received[q] ||
		    (uint32_t)c->next.bell[q] > (uint32_t)r->dbell[q])
			return (EPROTO);
	if (!dp->rx_handed || tx2_storage_sync(sc, false))
		return (EIO);
	dp->rx_handed = false;
	r->synced = true;
	return (0);
}
#endif
