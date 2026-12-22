/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * PCI control for a pinned, independently verified TX2 lab mapping.
 * Never depend on NPU reads or a working mailbox to stop bus mastering.
 * Transaction Pending covers outstanding reads, not all posted writes.
 * No check here authorizes returning a page to the allocator.
 */
#ifndef XGS_TX2_MASTER_H
#define XGS_TX2_MASTER_H

#include "tx2_hold.h"

static inline int
tx2_master_off(struct tx2_softc *sc)
{
	device_t dev = sc->dev;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (pci_read_config(dev, PCIR_VENDOR, 4) != ((uint32_t)TX2_PF << 16 | TX2_VENDOR))
		return (ENXIO);
	if ((pci_read_config(dev, PCIR_COMMAND, 2) & PCIM_CMD_BUSMASTEREN) != 0 &&
	    pci_disable_busmaster(dev) != 0)
		return (EIO);
	return (tx2_idle(sc) ? 0 : EIO);
}

static inline int
tx2_master_drain(struct tx2_softc *sc, unsigned count)
{
	if (!tx2_idle(sc) || !pcie_wait_for_pending_transactions(sc->dev, 250) ||
	    !tx2_lab_mode(sc, false) || tx2_hold_mapping(sc, count))
		return (EIO);
	return (0);
}

#endif
