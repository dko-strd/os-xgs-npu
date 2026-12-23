/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 stopped, drained RX snapshots after tx2_recycle_finish().
 * No queue access, slot clears, credit grants or permission to restart.
 */
#ifndef XGS_TX2_PARK_H
#define XGS_TX2_PARK_H

#include "tx2_recycle.h"
#include "tx2_sources.h"

/* Per queue. Report a slot index and predicates, never raw metadata or
 * packet bytes. TX2_OQ_DESCS means no late or unexpected slot was seen.
 */
struct tx2_park_report {
	unsigned packets, arp, ip4, ip6, empty;
	unsigned last_q, last_slot, last_len;
	unsigned last_tag_ok, last_header_ok, last_peer_ok, last_tail_ok;
};

static inline bool
tx2_park_state(const struct tx2_recycle *s, unsigned q)
{
	const struct tx2_recycle_oq *o;

	if (s == NULL || s->phase != TX2_RECYCLE_STOPPED || !s->epoch || q >= TX2_RINGS_COUNT ||
	    s->retired > TX2_RECYCLE_LIMIT || !tx2_cursor_pkt(s->baseline + s->retired, s->baseline, s->retired))
		return (false);
	o = &s->oq[q];
	return (tx2_recycle_ordered(o) && TX2_OQ_DESCS + o->returned - o->fetched > TX2_RECYCLE_WMARK);
}

/* The hardware counts all completed packets, including those already
 * cleaned. Only confirmed grants affect remaining credits. AOFF tracks
 * pointer fetch, which may lead completion across the ring boundary.
 * The CNTS timer may advance, but no packet or fetch may advance here.
 */
static inline bool
tx2_park_oq(const struct tx2_recycle *s, unsigned q, uint64_t bell, uint64_t counts)
{
	const struct tx2_recycle_oq *o;

	if (!tx2_park_state(s, q))
		return (false);
	o = &s->oq[q];
	return (tx2_cursor_count(counts, o->completed) &&
	    (uint32_t)bell == TX2_OQ_DESCS + o->returned - o->fetched &&
	    (bell >> 32) == (o->fetched % TX2_OQ_DESCS) * sizeof(struct tx2_oq_desc));
}

/* Stable private copies need not retain the DMA mapping's alignment. */
static inline bool
tx2_park_empty(const uint8_t *p, size_t n)
{
	uint64_t word;

	while (n >= sizeof(word)) {
		__builtin_memcpy(&word, p, sizeof(word));
		if (word)
			return (false);
		p += sizeof(word);
		n -= sizeof(word);
	}
	for (size_t i = 0; i < n; i++)
		if (p[i])
			return (false);
	return (true);
}

static inline bool
tx2_park_overlap(const struct tx2_park_report *out, const void *input, size_t bytes)
{
	uintptr_t a = (uintptr_t)out, b = (uintptr_t)input;

	return (a >= b ? a - b < bytes : b - a < sizeof(*out));
}

/*
 * The owner checks the epoch, disable, drain, synchronization, descriptor
 * list and mapping separately, supplies the same measured bindings and
 * peers as live RX, and rechecks tx2_park_oq() against stable registers.
 * Inspect exactly one lap in sequence order. Only [clean, completed) may
 * contain frames. Prefetched and cleared but uncredited slots must be zero.
 * As in tx2_rest_memory(), bytes past the 1602-byte buffer are never owned
 * by the device. Bytes inside it beyond the packet have no defined value.
 */
static inline int
tx2_park_sources(const struct tx2_recycle *s, unsigned q, const void *buf, size_t bytes,
    const struct tx2_sources *sources, struct tx2_park_report *out)
{
	const struct tx2_recycle_oq *o;
	struct tx2_frame_rx frame;
	const uint8_t *p, *type;
	unsigned slot;

	if (out == NULL || buf == NULL || bytes != TX2_OQ_DESCS * TX2_OQ_STRIDE_MIN ||
	    s == NULL || sources == NULL || tx2_park_overlap(out, s, sizeof(*s)) ||
	    tx2_park_overlap(out, buf, bytes) || tx2_park_overlap(out, sources, sizeof(*sources)))
		return (EINVAL);
	*out = (struct tx2_park_report){ .last_q = q, .last_slot = TX2_OQ_DESCS };
	if (!tx2_park_state(s, q) || !tx2_sources_valid(sources))
		return (EINVAL);
	o = &s->oq[q];
	for (unsigned i = 0; i < TX2_OQ_DESCS; i++) {
		uint64_t length = 0, response = 0;

		slot = (o->clean + i) % TX2_OQ_DESCS;
		p = (const uint8_t *)buf + slot * TX2_OQ_STRIDE_MIN;
		if (i >= o->completed - o->clean) {
			if (!tx2_park_empty(p, TX2_OQ_STRIDE_MIN)) {
				out->last_slot = slot;
				out->last_len = out->last_tag_ok = out->last_header_ok = 0;
				out->last_peer_ok = out->last_tail_ok = 0;
				return (EPROTO);
			}
			out->empty++;
			continue;
		}
		for (unsigned j = 0; j < 8; j++) {
			length = (length << 8) | p[j];
			response |= (uint64_t)p[8 + j] << (8 * j);
		}
		out->last_slot = slot;
		out->last_len = length <= TX2_OQ_BUFSIZE ? (unsigned)length : 0;
		out->last_tag_ok = 0;
		for (size_t j = 0; j < sources->binding.count; j++)
			if (((p[16] << 8) | p[17]) == sources->binding.ports[j].tag)
				out->last_tag_ok = 1;
		out->last_header_ok = (response & ~(3ULL << 18)) == (0x8003ULL << 48);
		out->last_peer_ok = 0;
		out->last_tail_ok = tx2_park_empty(p + TX2_OQ_BUFSIZE, TX2_OQ_STRIDE_MIN - TX2_OQ_BUFSIZE);
		if (!tx2_sources_rx(sources, p, TX2_OQ_BUFSIZE, &frame))
			return (EPROTO);
		out->last_peer_ok = 1;
		if (!out->last_tail_ok)
			return (EPROTO);
		type = frame.frame + 12 + tx2_frame_tag_bytes(frame.frame);
		switch ((type[0] << 8) | type[1]) {
		case 0x0800: out->ip4++; break;
		case 0x0806: out->arp++; break;
		case 0x86dd: out->ip6++; break;
		default: return (EPROTO);
		}
		out->packets++;
	}
	return (0);
}

static inline int
tx2_park_memory(const struct tx2_recycle *s, unsigned q, const void *buf, size_t bytes,
    const struct tx2_frame_port *port, const uint8_t peer[6], struct tx2_park_report *out)
{
	struct tx2_sources sources = { 0 };

	if (!out || !port || !peer || tx2_park_overlap(out, port, sizeof(*port)) ||
	    tx2_park_overlap(out, peer, 6) || !tx2_frame_ports_valid(port, 1))
		return (EINVAL);
	sources.binding.count = 1;
	sources.binding.ports[0] = *port;
	__builtin_memcpy(sources.peer[port->jack - 1], peer, 6);
	return (tx2_park_sources(s, q, buf, bytes, &sources, out));
}

#endif
