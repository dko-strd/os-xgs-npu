/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Isolated XGS 4500r1 jack measurements from private RX copies. The
 * owner serializes the whole epoch, attests the physical connection
 * independently of the observed tag and checks DMA ownership separately.
 * The bank and SWITCH_INIT inventory must remain at stable addresses.
 */
#ifndef XGS_TX2_INGRESS_H
#define XGS_TX2_INGRESS_H

#include "tx2_lif_bank.h"
#include "tx2_duplex.h"

struct tx2_ingress_peer {
	uint8_t mac[6], local_ip[4], peer_ip[4];
};

struct tx2_ingress_record {
	struct tx2_port_measurement measurement;
	struct tx2_ingress_peer peer;
	uint8_t request[TX2_SEND_ARP_BYTES];
};

enum tx2_ingress_phase {
	TX2_INGRESS_UNUSED,
	TX2_INGRESS_IDLE,
	TX2_INGRESS_ACTIVE,
	TX2_INGRESS_STOPPED
};

struct tx2_ingress {
	enum tx2_ingress_phase phase;
	const struct tx2_lif_bank *bank;
	const struct tx2_nwa_init *list;
	struct tx2_lif_platform platform;
	struct tx2_port_bindings binding;
	struct tx2_ingress_record records[TX2_FRAME_PORTS];	/* In measurement order. */
	uint16_t acked, verified;				/* Bit (jack - 1). */
	uint8_t mac[TX2_FRAME_PORTS][6];			/* In jack order. */
	struct tx2_ingress_peer peer;
	uint64_t target_epoch, start_us, now_us, measured_us;
	uint32_t received[TX2_RINGS_COUNT], consumed[TX2_RINGS_COUNT], seen[TX2_RINGS_COUNT];
	unsigned jack, polls, measurements;
};

/* Preserve observations for diagnosis. Only use binding while valid. */
static inline void
tx2_ingress_stop(struct tx2_ingress *s)
{
	if (s != NULL)
		s->phase = TX2_INGRESS_STOPPED;
}

static inline int
tx2_ingress_fail(struct tx2_ingress *s, int error)
{
	tx2_ingress_stop(s);
	return (error);
}

static inline bool
tx2_ingress_peer_valid(const struct tx2_lif_bank *b, const struct tx2_ingress_peer *p)
{
	static const uint8_t zero[6] = { 0 };

	if (p == NULL || (p->mac[0] & 1) || tx2_send_equal(p->mac, zero, 6) ||
	    !p->local_ip[0] || p->local_ip[0] == 127 || p->local_ip[0] >= 224 ||
	    !p->peer_ip[0] || p->peer_ip[0] == 127 || p->peer_ip[0] >= 224 ||
	    tx2_send_equal(p->local_ip, p->peer_ip, 4))
		return (false);
	/* A single test NIC may be moved from one jack to the next. */
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if ((b->acked & (1U << i)) && tx2_send_equal(p->mac, b->ports[i].mac, 6))
			return (false);
	return (true);
}

/* The incoming branch of the shared parser uses only these addresses.
 * The Ethernet padding never forms part of the retained request.
 */
static inline bool
tx2_ingress_arp(const struct tx2_ingress_peer *peer, const uint8_t *frame, size_t n)
{
	struct tx2_send_evidence e = { 0 };

	for (unsigned i = 0; i < 6; i++)
		e.peer_mac[i] = peer->mac[i];
	for (unsigned i = 0; i < 4; i++) {
		e.local_ip[i] = peer->local_ip[i];
		e.peer_ip[i] = peer->peer_ip[i];
	}
	return (tx2_send_arp(&e, frame, n, true));
}

/* A later jack can be acknowledged between measurements. Neither
 * removal nor replacement of any previously acknowledged slot is safe.
 */
static inline bool
tx2_ingress_bank(const struct tx2_ingress *s)
{
	const struct tx2_lif_bank *b = s->bank;
	unsigned completed = 1;

	if (b == NULL || b->phase != TX2_LIF_BANK_READY || b->plan.phase != TX2_LIF_UNUSED ||
	    !b->acked || (b->acked >> TX2_FRAME_PORTS) || (s->acked & ~b->acked) ||
	    !s->target_epoch || b->target_epoch != s->target_epoch ||
	    !tx2_lif_platform_valid(&b->platform) || !tx2_lif_bank_same_platform(&b->platform, &s->platform) ||
	    tx2_ports_check(s->list) != TX2_PORTS_OK || s->list->mux_count != 1)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_lif_evidence *p = &b->ports[i];

		if (!(b->acked & (1U << i))) {
			if (p->jack || p->target_epoch)
				return (false);
			continue;
		}
		if (!tx2_lif_evidence_valid(p) || p->jack != i + 1 || p->target_epoch != s->target_epoch ||
		    ((s->acked & (1U << i)) && !tx2_send_equal(s->mac[i], p->mac, 6)))
			return (false);
		for (unsigned j = 0; j < i; j++)
			if ((b->acked & (1U << j)) && tx2_send_equal(b->ports[j].mac, p->mac, 6))
				return (false);
		completed += 4;
	}
	return (completed == b->completed);
}

static inline void
tx2_ingress_remember(struct tx2_ingress *s)
{
	s->acked = s->bank->acked;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (s->acked & (1U << i))
			for (unsigned j = 0; j < 6; j++)
				s->mac[i][j] = s->bank->ports[i].mac[j];
}

/* Rebuild the measured subset and compare with the cached bindings.
 * A valid empty set can start a measurement, but authorizes no ifnet.
 */
static inline bool
tx2_ingress_valid(const struct tx2_ingress *s)
{
	struct tx2_port_measurement m[TX2_FRAME_PORTS];
	struct tx2_port_bindings checked;
	unsigned mask = 0;

	if (s == NULL || (s->phase != TX2_INGRESS_IDLE && s->phase != TX2_INGRESS_ACTIVE) ||
	    !tx2_ingress_bank(s) || s->binding.count > TX2_FRAME_PORTS || (s->verified & ~s->acked))
		return (false);
	if (s->phase == TX2_INGRESS_ACTIVE &&
	    (s->acked != s->bank->acked || s->jack == 0 || s->jack > TX2_FRAME_PORTS ||
	    !(s->acked & (1U << (s->jack - 1))) || (s->verified & (1U << (s->jack - 1))) ||
	    !tx2_ingress_peer_valid(s->bank, &s->peer) || s->measurements >= TX2_DUPLEX_REQUIRED))
		return (false);
	for (size_t i = 0; i < s->binding.count; i++) {
		const struct tx2_ingress_record *r = &s->records[i];

		m[i] = r->measurement;
		if (!m[i].jack || m[i].jack > TX2_FRAME_PORTS ||
		    !tx2_ingress_peer_valid(s->bank, &r->peer) ||
		    !tx2_ingress_arp(&r->peer, r->request, sizeof(r->request)))
			return (false);
		mask |= 1U << (m[i].jack - 1);
	}
	if (mask != s->verified)
		return (false);
	if (!s->binding.count)
		return (true);
	if (tx2_ports_bind(s->list, m, s->binding.count, &checked) != TX2_PORTS_OK)
		return (false);
	for (size_t i = 0; i < checked.count; i++)
		if (checked.ports[i].jack != s->binding.ports[i].jack ||
		    checked.ports[i].tag != s->binding.ports[i].tag)
			return (false);
	return (true);
}

/* Import the original Port1 trial only after its successful stop.
 * A #5 acknowledgement, a saved tag or an arbitrary mapping cannot
 * substitute for the measured exchange and native reply.
 */
static inline int
tx2_ingress_init(struct tx2_ingress *s, const struct tx2_lif_bank *bank,
    const struct tx2_nwa_init *list, const struct tx2_duplex *trial)
{
	struct tx2_ingress_record *r;
	const struct tx2_run *rx;

	if (s == NULL)
		return (EINVAL);
	if (s->phase != TX2_INGRESS_UNUSED || bank == NULL || list == NULL)
		return (tx2_ingress_fail(s, EINVAL));
	*s = (struct tx2_ingress){ .phase = TX2_INGRESS_IDLE, .bank = bank, .list = list,
	    .target_epoch = bank->target_epoch, .platform = bank->platform };
	if (!tx2_ingress_bank(s))
		return (tx2_ingress_fail(s, EPERM));
	tx2_ingress_remember(s);
	if (trial == NULL)
		return (0);
	rx = trial->rx;
	if (!(s->acked & 1) || rx == NULL || !rx->complete || !rx->master_off || !rx->synced ||
	    !rx->drained || !rx->idle || rx->stopped != TX2_RINGS_COUNT || rx->error || rx->stop_error ||
	    trial->list != list || !trial->attempted || !trial->complete || trial->error || !trial->prepared ||
	    !trial->posted || !trial->fetched || trial->iq_possible || !trial->counts.done || trial->counts.failed ||
	    trial->measurements != TX2_DUPLEX_REQUIRED || trial->evidence.binding != &trial->binding ||
	    trial->evidence.target_epoch != s->target_epoch || trial->evidence.stack_verified != 1 ||
	    trial->measured_us < trial->start_us || trial->now_us < trial->measured_us ||
	    trial->measured_us - trial->start_us < (TX2_DUPLEX_REQUIRED - 1) * TX2_DUPLEX_SPACING_US ||
	    trial->now_us - trial->start_us >= TX2_DUPLEX_WINDOW_US ||
	    tx2_send_validate_reply(&trial->send, &trial->evidence, trial->request, sizeof(trial->request)) ||
	    !tx2_send_equal(trial->evidence.rpc->entry.mac, s->mac[0], 6))
		return (tx2_ingress_fail(s, EPERM));
	r = &s->records[0];
	r->measurement = (struct tx2_port_measurement){ 1, trial->binding.ports[0].tag, 1 };
	for (unsigned i = 0; i < 6; i++)
		r->peer.mac[i] = trial->evidence.peer_mac[i];
	for (unsigned i = 0; i < 4; i++) {
		r->peer.peer_ip[i] = trial->evidence.peer_ip[i];
		r->peer.local_ip[i] = trial->evidence.local_ip[i];
	}
	for (unsigned i = 0; i < sizeof(r->request); i++)
		r->request[i] = trial->request[i];
	s->binding = trial->binding;
	s->verified = 1;
	if (!tx2_ingress_valid(s))
		return (tx2_ingress_fail(s, EPROTO));
	return (0);
}

/* Each window starts at independently verified zero OQ counts and
 * freshly emptied slots. It runs only after the isolated link is up.
 */
static inline int
tx2_ingress_begin(struct tx2_ingress *s, const struct tx2_lif_evidence *e,
    const struct tx2_ingress_peer *peer, uint64_t now_us)
{
	if (!tx2_ingress_valid(s) || s->phase != TX2_INGRESS_IDLE || !tx2_lif_evidence_valid(e) ||
	    now_us == UINT64_MAX || now_us < s->now_us || e->target_epoch != s->target_epoch ||
	    !(s->bank->acked & (1U << (e->jack - 1))) || (s->verified & (1U << (e->jack - 1))) ||
	    !tx2_send_equal(e->mac, s->bank->ports[e->jack - 1].mac, 6) || !tx2_ingress_peer_valid(s->bank, peer))
		return (tx2_ingress_fail(s, EPERM));
	tx2_ingress_remember(s);
	s->peer = *peer;
	s->jack = e->jack;
	s->start_us = s->now_us = now_us;
	s->measured_us = s->polls = s->measurements = 0;
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		s->received[i] = s->seen[i] = s->consumed[i] = 0;
	s->phase = TX2_INGRESS_ACTIVE;
	return (0);
}

static inline int
tx2_ingress_poll(struct tx2_ingress *s, uint64_t now_us, const uint32_t *received, unsigned isolated_jack)
{
	if (!tx2_ingress_valid(s) || s->phase != TX2_INGRESS_ACTIVE || isolated_jack != s->jack ||
	    received == NULL || now_us == UINT64_MAX || now_us < s->now_us)
		return (tx2_ingress_fail(s, EPERM));
	if (now_us - s->start_us >= TX2_DUPLEX_WINDOW_US || ++s->polls > TX2_DUPLEX_POLLS)
		return (tx2_ingress_fail(s, ETIMEDOUT));
	s->now_us = now_us;
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		if (received[i] < s->received[i] || received[i] > TX2_RUN_CREDITS)
			return (tx2_ingress_fail(s, EPROTO));
		s->received[i] = received[i];
		/* Do not turn a delayed copy of an earlier burst into a witness. */
		if (s->measurements && now_us - s->measured_us < TX2_DUPLEX_SPACING_US)
			s->seen[i] = received[i];
	}
	return (0);
}

/* EAGAIN leaves this slot pending. EINPROGRESS consumes it without
 * delivery. Zero records the third witness and returns to idle. The
 * owner must then stop the measurement and drain the queues separately.
 */
static inline int
tx2_ingress_frame(struct tx2_ingress *s, unsigned q, unsigned slot, const uint8_t *copy, size_t n,
    unsigned isolated_jack)
{
	static const uint8_t empty[8] = { 0 };
	struct tx2_port_measurement m[TX2_FRAME_PORTS];
	struct tx2_port_bindings candidate;
	struct tx2_frame_rx frame;
	struct tx2_ingress_record *r;
	size_t count;

	if (!tx2_ingress_valid(s) || s->phase != TX2_INGRESS_ACTIVE || isolated_jack != s->jack ||
	    !s->polls || q >= TX2_RINGS_COUNT || slot != s->consumed[q] || slot >= s->received[q] ||
	    copy == NULL || n < TX2_FRAME_RX_PREFIX || n > TX2_OQ_BUFSIZE ||
	    tx2_lif_bank_overlap(s, sizeof(*s), copy, n))
		return (tx2_ingress_fail(s, EPROTO));
	if (tx2_send_equal(copy, empty, sizeof(empty)))
		return (EAGAIN);
	count = s->binding.count;
	if (count >= TX2_FRAME_PORTS)
		return (tx2_ingress_fail(s, EPROTO));
	for (size_t i = 0; i < count; i++)
		m[i] = s->records[i].measurement;
	m[count] = (struct tx2_port_measurement){ isolated_jack, (uint16_t)((copy[16] << 8) | copy[17]), 1 };
	if (tx2_ports_bind(s->list, m, count + 1, &candidate) != TX2_PORTS_OK ||
	    !tx2_frame_parse_rx(copy, n, candidate.ports, candidate.count, &frame) || frame.jack != isolated_jack ||
	    !tx2_send_equal(frame.frame + 6, s->peer.mac, 6))
		return (tx2_ingress_fail(s, EPROTO));
	s->consumed[q]++;
	if (frame.frame[12] != 8 || frame.frame[13] != 6)
		return (EINPROGRESS);
	if (!tx2_ingress_arp(&s->peer, frame.frame, frame.length))
		return (tx2_ingress_fail(s, EPROTO));
	if (slot < s->seen[q] || (s->measurements && s->now_us - s->measured_us < TX2_DUPLEX_SPACING_US))
		return (EINPROGRESS);
	s->measured_us = s->now_us;
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		s->seen[i] = s->received[i];
	if (++s->measurements < TX2_DUPLEX_REQUIRED)
		return (EINPROGRESS);
	r = &s->records[count];
	r->measurement = m[count];
	r->peer = s->peer;
	for (unsigned i = 0; i < sizeof(r->request); i++)
		r->request[i] = frame.frame[i];
	s->binding = candidate;
	s->verified |= 1U << (s->jack - 1);
	s->phase = TX2_INGRESS_IDLE;
	return (0);
}

#endif
