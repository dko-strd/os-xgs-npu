/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 identity checks. The external tag set matches SWITCH_INIT.
 * An isolated ingress measurement is still needed for each jack.
 */
#ifndef XGS_TX2_PORTS_H
#define XGS_TX2_PORTS_H

#include "tx2_frame.h"
#include "tx2_nwa.h"

enum tx2_ports_result {
	TX2_PORTS_OK,
	TX2_PORTS_BAD_LIST,
	TX2_PORTS_DUPLICATE_TAG,
	TX2_PORTS_UNEXPECTED_EXTERNAL,
	TX2_PORTS_MISSING_EXTERNAL,
	TX2_PORTS_UNSUPPORTED_MUX,
	TX2_PORTS_BAD_MEASUREMENT,
	TX2_PORTS_TAG_MISMATCH,
	TX2_PORTS_CONFLICT
};

/* The caller must attest isolated ingress on this jack for this snapshot. */
struct tx2_port_measurement {
	unsigned jack;
	uint16_t ingress_tag;
	uint8_t isolated_confirmed;
};

struct tx2_port_bindings {
	size_t count;
	struct tx2_frame_port ports[TX2_FRAME_PORTS];
};

/*
 * SFOS 22.0.3 MR-3 mv_pport.ko .text 0x14f0-0x1546 and 0x158f-0x15ae.
 * The names in tools/fixtures/xgs4500r1.json suggest switch 2, SoC 6,
 * switch ports 4..11, then direct lanes 3, 2, 5, 4 for F1..F4. Direct
 * names expose only the low byte. SWITCH_INIT confirmed the entire set
 * of 16-bit tags. Isolated traffic confirmed jacks 1..8 on one boot.
 * Revalidate every assignment for the current target. No LIF arithmetic.
 */
static const uint16_t tx2_ports_hypothesis[TX2_FRAME_PORTS] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46,
	0x0003, 0x0002, 0x0005, 0x0004
};

/* Compare an unordered, parsed SWITCH_INIT list. This produces no bindings. */
static inline enum tx2_ports_result
tx2_ports_check(const struct tx2_nwa_init *list)
{
	unsigned i, j, external = 0;

	if (list == NULL || list->count == 0 || list->count > TX2_NWA_MAX_PORTS)
		return (TX2_PORTS_BAD_LIST);
	for (i = 0; i < list->count; i++) {
		const struct tx2_nwa_port *port = &list->ports[i];

		for (j = 0; j < i; j++)
			if (list->ports[j].tag == port->tag)
				return (TX2_PORTS_DUPLICATE_TAG);
		/*
		 * mv_nwa_host.h:26-27 and mv_nwa_host.c:1412-1420.
		 * Bit 1 selects LAG even with bit 0 set. With both clear
		 * the record is internal. Neither can supply a front port.
		 */
		if ((port->flags & 3) != 1)
			continue;
		for (j = 0; j < TX2_FRAME_PORTS; j++)
			if (port->tag == tx2_ports_hypothesis[j])
				break;
		if (j == TX2_FRAME_PORTS)
			return (TX2_PORTS_UNEXPECTED_EXTERNAL);
		external++;
	}
	/* Unique tags and exact membership make cardinality sufficient. */
	return (external == TX2_FRAME_PORTS ? TX2_PORTS_OK : TX2_PORTS_MISSING_EXTERNAL);
}

/*
 * Keep only the caller's measured subset. Never fill gaps from the
 * hypothesis or rely on NetAgent record order. The frame codec models
 * one aggregate interface. Clear the separate output on every failure.
 */
static inline enum tx2_ports_result
tx2_ports_bind(const struct tx2_nwa_init *list, const struct tx2_port_measurement *measurements,
    size_t count, struct tx2_port_bindings *out)
{
	struct tx2_port_bindings next = { 0 };
	enum tx2_ports_result result;

	if (out == NULL)
		return (TX2_PORTS_BAD_MEASUREMENT);
	*out = next;
	result = tx2_ports_check(list);
	if (result != TX2_PORTS_OK)
		return (result);
	if (list->mux_count != 1)
		return (TX2_PORTS_UNSUPPORTED_MUX);
	if (measurements == NULL || count == 0 || count > TX2_FRAME_PORTS)
		return (TX2_PORTS_BAD_MEASUREMENT);
	for (size_t i = 0; i < count; i++) {
		const struct tx2_port_measurement *m = &measurements[i];

		if (m->isolated_confirmed != 1 || m->jack == 0 || m->jack > TX2_FRAME_PORTS)
			return (TX2_PORTS_BAD_MEASUREMENT);
		if (m->ingress_tag != tx2_ports_hypothesis[m->jack - 1])
			return (TX2_PORTS_TAG_MISMATCH);
		next.ports[i].tag = m->ingress_tag;
		next.ports[i].jack = (uint8_t)m->jack;
	}
	if (!tx2_frame_ports_valid(next.ports, count))
		return (TX2_PORTS_CONFLICT);
	next.count = count;
	*out = next;
	return (TX2_PORTS_OK);
}

#endif
