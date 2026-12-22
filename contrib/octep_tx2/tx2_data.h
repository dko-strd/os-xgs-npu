/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Common fences for the XGS 4500r1 after NetAgent discovery.
 * Hold the PF lock for an entire operation. Never follow offsets from
 * a command or a response. These helpers do not change PCI command.
 */
#ifndef XGS_TX2_DATA_H
#define XGS_TX2_DATA_H

#include "tx2_companion.h"
#include "tx2_link.h"

static inline bool
tx2_profile(struct tx2_softc *sc)
{
	sx_assert(&sc->lock, SA_XLOCKED);
	if (stopping || sc != parent || sc->stopping || !sc->state.ready ||
	    !sc->lab.offer.accepted || sc->lab.offer.trace.phase != TX2_SDP_ACK_SEEN ||
	    !tx2_valid_map(sc->state.fw.map) || !tx2_link_profile(sc->lab.ports, sc->lab.attrs))
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (sc->lab.attrs->ports[i].state != 0)
			return (false);
	return (true);
}

static inline int
tx2_data_read(void *arg, unsigned reg, uint64_t *value)
{
	struct tx2_softc *sc = arg;
	uint64_t ctl = sc->state.ring_ctl;
	register_t flags;
	bool valid;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (!tx2_rings_readable(reg, ctl) || reg > TX2_BAR0_SIZE - 8)
		return (EINVAL);
	flags = intr_disable();
	valid = tx2_ring_state(sc, ctl);
	if (valid) {
		*value = bus_read_8(sc->bar0, reg);
		if (*value == UINT64_MAX)
			valid = tx2_ring_state(sc, ctl);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

/* No enabled queue, pending work, DMA or host VF permitted here. */
static inline int
tx2_data_guard(void *arg, uint64_t ctl)
{
	struct tx2_softc *sc = arg;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (stopping || sc->stopping || sc->state.ring_ctl != ctl ||
	    (ctl != TX2_CLAIM_CTL && ctl != TX2_RINGS_CTL) ||
	    !tx2_lab_pci(sc) || !tx2_ring_state(sc, ctl))
		return (EIO);
	return (0);
}

static inline int
tx2_data_pkt(struct tx2_softc *sc, uint64_t expected)
{
	uint64_t word;

	if (expected < TX2_RINGS_ACK || expected >> 36 ||
	    tx2_data_guard(sc, TX2_RINGS_CTL) != 0 ||
	    tx2_data_read(sc, TX2_IN_PKT_CNT0, &word) != 0 || word != expected)
		return (EIO);
	return (0);
}

static inline int
tx2_data_ack(struct tx2_softc *sc)
{
	return (tx2_data_pkt(sc, TX2_RINGS_ACK));
}

/* Diagnostics must not expose DMA addresses, even following a mismatch. */
static inline uint64_t
tx2_safe_value(unsigned reg, uint64_t value)
{
	switch (reg % TX2_RING_STRIDE) {
	case TX2_IN_INSTR_BADDR0:
	case TX2_OUT_SLIST_BADDR0:
	case TX2_IN_CNTS_ISM0:
	case TX2_OUT_CNTS_ISM0:
	case TX2_MBOX_ISM0:
		return (value != 0);
	default:
		return (value);
	}
}
#endif
