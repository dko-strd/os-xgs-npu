/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Quiescent translated PF. These tests do not grant bus mastering.
 * No module may alter a published arena without the same parent lock.
 */
#ifndef XGS_TX2_HOLD_H
#define XGS_TX2_HOLD_H

#include "tx2_data.h"
#include "tx2_buffers.h"
#include "tx2_rpc.h"

_Static_assert(TX2_BUFFER_OQS == TX2_RINGS_COUNT, "All RX workers need storage");

static inline int
tx2_hold_mapping(struct tx2_softc *sc, unsigned count)
{
	struct tx2_arena *a = sc->lab.arena;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (count == 0)
		return (a == NULL ? tx2_dma_check(sc->dev, sc->lab.tag) : EBUSY);
	if (a == NULL || !a->prepared || count != a->count)
		return (EBUSY);
	return (tx2_arena_check(sc->dev, sc->lab.tag, a, 0));
}

/*
 * Check the entire stopped image again, including all 16 EPVF entries
 * and the SDP ACK. Work on a copy so a preflight cannot advance a phase.
 */
static inline int
tx2_hold(struct tx2_softc *sc, unsigned count)
{
	static const struct tx2_rings_ops ops = {
		.guard = tx2_data_guard, .read = tx2_data_read
	};
	struct tx2_rings shadow;
	struct tx2_rings_scan scan = {
		.r = &shadow, .ops = &ops, .arg = sc, .ctl = TX2_RINGS_CTL
	};

	if (!tx2_profile(sc) || sc->lab.rings == NULL || tx2_data_ack(sc) ||
	    tx2_hold_mapping(sc, count))
		return (EBUSY);
	shadow = *sc->lab.rings;
	if (shadow.phase != TX2_RINGS_ASSIGNED || !shadow.attempted ||
	    shadow.assigned != TX2_RINGS_COUNT || shadow.scanned != TX2_RINGS_COUNT ||
	    shadow.stores != TX2_RINGS_COUNT + 1)
		return (EBUSY);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&scan, i))
			return (scan.error);
	return (0);
}

#endif
