/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Validate a stopped, drained image after a real TX2 packet transfer.
 * Never equate a pointer fetch with completion or reuse a queued credit.
 */
#ifndef XGS_TX2_REST_H
#define XGS_TX2_REST_H

#include "tx2_stop.h"
#include "tx2_cursor.h"

struct tx2_rest {
	uint64_t packet, iq_bell, bell[TX2_RINGS_COUNT];
	uint32_t sent, count[TX2_RINGS_COUNT], disabled;
};

struct tx2_rest_reader {
	struct tx2_softc *sc;
	unsigned q;
};

/* R_ERR_TYPE is sticky W1C. No read-modify-write or error clearing.
 * Marvell octep_regs_cn9k_pf.h, SDP_R_ERR_TYPE. ATF cavm-csrs-dpi.h
 * 15803-15912. The earlier discovery probe deliberately excludes it.
 */
static int
tx2_rest_errors(struct tx2_softc *sc, unsigned q, uint64_t *word)
{
	register_t flags;
	bool valid;

	if (q >= TX2_RINGS_COUNT)
		return (EINVAL);
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	if (valid) {
		*word = bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_R_ERR_TYPE0));
		valid = tx2_cursor_stats(*word) && tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_rest_read(void *arg, unsigned reg, uint64_t *word)
{
	const struct tx2_rest_reader *rd = arg;
	struct tx2_softc *sc = rd->sc;

	if (tx2_data_read(sc, tx2_rings_offset(rd->q, reg), word))
		return (EIO);
	if (reg == TX2_OUT_CNTS0 || reg == TX2_OUT_SLIST_DBELL0 ||
	    (rd->q == 0 && (reg == TX2_IN_CNTS0 || reg == TX2_IN_INSTR_DBELL0)))
		return (0);
	return (*word == tx2_rings_expected(rd->q, reg, true, &sc->lab.rings->iovas) ? 0 : EIO);
}

/* No reset, clear or post here. Inspect every original queue pair, not
 * only the ring on which the earlier packet happened to arrive. The
 * caller must also compare each OQ doorbell with its grant history.
 */
static int
tx2_rest_counters(struct tx2_softc *sc, struct tx2_rest *r, uint64_t packet, uint32_t sent)
{
	struct tx2_rest_reader rd = { .sc = sc };
	struct tx2_queue_state pair;
	uint64_t word;

	*r = (struct tx2_rest){ .packet = packet, .sent = sent };
	if (tx2_engine_guard(sc, false) || tx2_storage_rpc_at(sc, packet) ||
	    tx2_storage_quiet(sc) || tx2_master_drain(sc, TX2_BUFFER_MAX))
		return (EBUSY);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		rd.q = q;
		if (tx2_queue_scan(&pair, tx2_rest_read, &rd) != EBUSY || !pair.complete ||
		    (pair.blocked & ~TX2_Q_PENDING) != TX2_Q_STORAGE ||
		    tx2_rest_errors(sc, q, &word))
			return (EIO);
		if (word & TX2_R_ERR_PORT_DIS)
			r->disabled |= 1U << q;
		if (q == 0) {
			r->iq_bell = pair.in.dbell;
			if (!tx2_cursor_count(pair.in.counts, sent) || !tx2_cursor_iq(pair.in.dbell, sent))
				return (EPROTO);
		}
		r->count[q] = (uint32_t)pair.out.counts;
		r->bell[q] = pair.out.dbell;
		if (!tx2_cursor_count(pair.out.counts, r->count[q]))
			return (EPROTO);
	}
	return (tx2_data_pkt(sc, packet));
}

static int
tx2_rest_read_all(struct tx2_softc *sc, struct tx2_rest *r, uint64_t packet,
    uint32_t sent, bool granted)
{
	int error = tx2_rest_counters(sc, r, packet, sent);

	if (error)
		return (error);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++)
		if (granted ? !tx2_cursor_oq(r->bell[q], r->count[q]) : r->count[q] || r->bell[q])
			return (EPROTO);
	return (0);
}

/* The 22-bit timers in CNTS can advance across observations. */
static bool
tx2_rest_same(const struct tx2_rest *a, const struct tx2_rest *b)
{
	return (a->packet == b->packet && a->sent == b->sent && a->iq_bell == b->iq_bell &&
	    a->disabled == b->disabled && !memcmp(a->count, b->count, sizeof(a->count)) &&
	    !memcmp(a->bell, b->bell, sizeof(a->bell)));
}

/* The only initial source of a live binding is the completed trial.
 * Retain its record, backing pages and one-way backend permanently.
 */
static inline int
tx2_rest_trial(struct tx2_softc *sc, const struct tx2_datapath *dp, struct tx2_rest *r)
{
	const struct tx2_duplex *d;
	const struct tx2_run *rx;
	const struct tx2_buffer *b;

	if (dp == NULL || sc->lab.dp != dp || sc->lab.backend != &dp->backend ||
	    dp->error || dp->stop_error || dp->backend_error || dp->phase != 9 ||
	    !dp->issued || !dp->tx_handed || !dp->tx_returned || dp->rx_handed ||
	    !dp->iq_idle || dp->iq_stores != 4 || dp->oq_enables != TX2_RINGS_COUNT ||
	    dp->oq_stores != TX2_RINGS_COUNT * 4 || !dp->backend.delivered || !dp->backend.taken)
		return (EPERM);
	d = &dp->duplex;
	rx = &dp->rx;
	if (!rx->complete || !rx->master_off || !rx->synced || !rx->drained || !rx->idle ||
	    rx->stopped != TX2_RINGS_COUNT || d->rx != rx || d->list != sc->lab.ports ||
	    d->error || !d->complete || !d->posted || !d->fetched || d->iq_possible ||
	    d->measurements != TX2_DUPLEX_REQUIRED || d->evidence.binding != &d->binding ||
	    d->evidence.rpc != sc->lab.rpc || d->evidence.rings != sc->lab.rings ||
	    tx2_send_validate_reply(&d->send, &d->evidence, d->request, sizeof(d->request)))
		return (EPERM);
	if (tx2_rest_read_all(sc, r, TX2_RINGS_ACK + 1, 1, true) ||
	    memcmp(rx->counts, r->count, sizeof(r->count)) || memcmp(rx->dbell, r->bell, sizeof(r->bell)))
		return (EIO);
	b = sc->lab.arena->region;
	if (memcmp(b[TX2_BUF_IQ].memory, d->send.instruction, sizeof(d->send.instruction)) ||
	    memcmp(b[TX2_BUF_TX].memory, d->send.payload, sizeof(d->send.payload)) ||
	    b[TX2_BUF_TX].iova != d->evidence.iova || b[TX2_BUF_IQ].iova != sc->lab.rings->iovas.iq)
		return (EPROTO);
	return (0);
}

/* A valid next session may consume only complete one-buffer frames.
 * A packet count by itself does not attest that final DMA bytes arrived.
 * Retain the complete data area on any discrepancy.
 */
struct tx2_rest_memory {
	unsigned packets, arp, ip4, ip6, last_q, last_len, last_tag_ok, last_header_ok;
};

static inline int
tx2_rest_memory(struct tx2_softc *sc, const struct tx2_rest *r, const struct tx2_frame_port *port,
    const uint8_t peer[6], struct tx2_rest_memory *m)
{
	const struct tx2_buffer *list, *data;
	struct tx2_frame_rx frame;
	const uint8_t *buf;
	size_t used;

	*m = (struct tx2_rest_memory){ 0 };
	if (!tx2_frame_ports_valid(port, 1) || tx2_engine_guard(sc, false) || tx2_storage_quiet(sc) ||
	    tx2_data_pkt(sc, r->packet))
		return (EBUSY);
	for (unsigned q = 0; q < TX2_RINGS_COUNT; q++) {
		list = &sc->lab.arena->region[TX2_BUF_LIST(q)];
		data = &sc->lab.arena->region[TX2_BUF_RX(q)];
		if (list->iova != sc->lab.rings->iovas.oq[q] ||
		    !tx2_storage_list(list->memory, list->size / sizeof(struct tx2_oq_desc), data->iova, data->size) ||
		    r->count[q] > TX2_OQ_DESCS)
			return (EIO);
		buf = data->memory;
		used = r->count[q] * TX2_OQ_STRIDE_MIN;
		if (used > data->size || (used != data->size && !tx2_storage_empty(buf + used, data->size - used)))
			return (EPROTO);
		for (unsigned j = 0; j < r->count[q]; j++, buf += TX2_OQ_STRIDE_MIN) {
			m->last_q = q;
			m->last_len = be64dec(buf) <= TX2_OQ_BUFSIZE ? (unsigned)be64dec(buf) : 0;
			m->last_tag_ok = be16dec(buf + 16) == port->tag;
			m->last_header_ok = (le64dec(buf + 8) & ~(3ULL << 18)) == (0x8003ULL << 48);
			if (!tx2_frame_parse_rx(buf, TX2_OQ_BUFSIZE, port, 1, &frame) ||
			    memcmp(frame.frame + 6, peer, 6) ||
			    !tx2_send_equal(buf + TX2_OQ_BUFSIZE, (const uint8_t[8]){ 0 },
			    roundup2(TX2_OQ_BUFSIZE, 8) - TX2_OQ_BUFSIZE) ||
			    !tx2_storage_empty(buf + roundup2(TX2_OQ_BUFSIZE, 8),
			    TX2_OQ_STRIDE_MIN - roundup2(TX2_OQ_BUFSIZE, 8)))
				return (EPROTO);
			m->packets++;
			switch (be16dec(frame.frame + 12 + tx2_frame_tag_bytes(frame.frame))) {
			case 0x0800: m->ip4++; break;
			case 0x0806: m->arp++; break;
			case 0x86dd: m->ip6++; break;
			default: return (EPROTO);
			}
		}
	}
	return (tx2_data_pkt(sc, r->packet));
}
#endif
