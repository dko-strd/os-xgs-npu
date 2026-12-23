/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Per-jack sources for an isolated lab session. The PF owner supplies
 * confirmed bindings and peer addresses after the previous drain. The
 * same peer can be moved between jacks. Never identify a jack by MAC.
 */
#ifndef XGS_TX2_SOURCES_H
#define XGS_TX2_SOURCES_H

#include "tx2_ports.h"

struct tx2_sources {
	struct tx2_port_bindings binding;
	uint8_t peer[TX2_FRAME_PORTS][6];	/* Indexed by jack minus one. */
};

static inline int
tx2_sources_valid(const struct tx2_sources *s)
{
	static const uint8_t zero[6] = { 0 };
	unsigned present = 0;

	if (!s || !tx2_frame_ports_valid(s->binding.ports, s->binding.count))
		return (0);
	for (size_t i = 0; i < s->binding.count; i++) {
		const struct tx2_frame_port *p = &s->binding.ports[i];

		if (p->tag != tx2_ports_hypothesis[p->jack - 1])
			return (0);
		present |= 1U << (p->jack - 1);
	}
	for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
		int assigned = __builtin_memcmp(s->peer[j], zero, sizeof(zero)) != 0;

		if ((s->peer[j][0] & 1) || assigned != !!(present & (1U << j)))
			return (0);
	}
	return (1);
}

static inline const uint8_t *
tx2_sources_peer(const struct tx2_sources *s, const struct tx2_frame_port *port)
{
	if (!port || !tx2_sources_valid(s))
		return (NULL);
	for (size_t i = 0; i < s->binding.count; i++) {
		const struct tx2_frame_port *p = &s->binding.ports[i];

		if (p->jack == port->jack && p->tag == port->tag)
			return (s->peer[p->jack - 1]);
	}
	return (NULL);
}

/* Only the verified peer, broadcast and a matching IPv6 multicast group
 * may consume a TX ticket. The staging path rechecks the full image.
 */
static inline int
tx2_sources_destination(const uint8_t peer[6], const uint8_t *frame, size_t n)
{
	static const uint8_t zero[6] = { 0 };
	static const uint8_t broadcast[6] = { 255, 255, 255, 255, 255, 255 };

	if (!peer || (peer[0] & 1) || !__builtin_memcmp(peer, zero, 6) ||
	    !tx2_frame_data(frame, n))
		return (0);
	if (!(frame[0] & 1))
		return (!__builtin_memcmp(frame, peer, 6));
	return (!__builtin_memcmp(frame, broadcast, 6) || tx2_frame_ipv6_multicast(frame));
}

/* Never expose a parsed frame if its source belongs to a different
 * peer. Link state, destination and VLAN eligibility are separate.
 */
static inline int
tx2_sources_rx(const struct tx2_sources *s, const uint8_t *buf, size_t n,
    struct tx2_frame_rx *out)
{
	struct tx2_frame_rx rx;

	if (!out)
		return (0);
	*out = (struct tx2_frame_rx){ 0 };
	if (!tx2_sources_valid(s) ||
	    !tx2_frame_parse_rx(buf, n, s->binding.ports, s->binding.count, &rx) ||
	    __builtin_memcmp(rx.frame + 6, s->peer[rx.jack - 1], 6))
		return (0);
	*out = rx;
	return (1);
}

#endif
