/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Shared private layout of the PF and its matched lab companions.
 * They use one device lock and one set of BAR mappings. Rebuild them
 * together for any change of the softc.
 */
#ifndef XGS_TX2_PF_H
#define XGS_TX2_PF_H

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/bus.h>
#include <sys/rman.h>
#include <sys/lock.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <machine/bus.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "tx2_pci.h"
#ifdef TX2_OFFER_TEST
#include "tx2_iommu.h"
#include "tx2_offer.h"

/* Match the live parent before sharing results between lab stages. */
#define TX2_LAB_ABI             0x45000002U

struct tx2_lab {
	uint32_t abi;
	struct tx2_offer offer;
	bus_dma_tag_t tag;
	uint64_t bar[3];
	int pcie, msix, aer, sec, pasid;
	int checked;
	/*
	 * Publish only complete results under sc->lock. Owners are pinned
	 * after an attempt. A later stage never owns an earlier allocation.
	 */
	const struct tx2_nwa_init *ports;
	const struct tx2_attr_set *attrs;
	struct tx2_link_state *link;
	struct tx2_arena *arena;
	struct tx2_rpc *rpc;
	struct tx2_rings *rings;
	struct tx2_datapath *dp;
	struct tx2_transport *transport;
	struct tx2_backend *backend;
};
#endif

struct tx2_state {
	uint64_t scratch;
	uint64_t rinfo;
	uint64_t ring_ctl;
	struct tx2_firmware fw;
	int ready;
};

struct tx2_softc {
	device_t dev;
	struct resource *bar0;
	struct resource *bar4;
	struct resource_map window[3];
	struct tx2_page page[4];
	struct sysctl_ctx_list ctx;
	struct sx lock;
	struct tx2_state state;
	int iov;
	int stopping;
#ifdef TX2_OFFER_TEST
	struct tx2_lab lab;
#endif
};

/* An active experiment may require precisely MEMEN | BUSMASTEREN. */
static bool
tx2_command(struct tx2_softc *sc, bool master)
{
	device_t dev = sc->dev;

	return (pci_read_config(dev, PCIR_VENDOR, 4) == ((uint32_t)TX2_PF << 16 | TX2_VENDOR) &&
	    pci_read_config(dev, PCIR_COMMAND, 2) ==
	    (PCIM_CMD_MEMEN | (master ? PCIM_CMD_BUSMASTEREN : 0)) &&
	    pci_get_powerstate(dev) == PCI_POWERSTATE_D0 &&
	    (pci_read_config(dev, sc->iov + PCIR_SRIOV_CTL, 2) &
	    (PCIM_SRIOV_VF_EN | PCIM_SRIOV_VF_MSE)) == 0 &&
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_NUM_VFS, 2) == 0);
}

static inline bool
tx2_idle(struct tx2_softc *sc)
{
	return (tx2_command(sc, false));
}

#ifdef TX2_OFFER_TEST
/*
 * The exact PCIe status includes the advisory non-fatal indication and
 * the sticky unsupported-request bit present before either driver loaded.
 * Never clear evidence or accept a new error or link change. A pending
 * request is permitted only during an explicitly active transfer.
 */
static bool
tx2_lab_mode(struct tx2_softc *sc, bool master)
{
	struct tx2_lab *lab = &sc->lab;
	device_t dev = sc->dev;

	if (!tx2_command(sc, master) || pci_read_config(dev, PCIR_REVID, 4) != 0x02800000 ||
	    pci_read_config(dev, PCIR_SUBVEND_0, 4) != 0xb200177d ||
	    pci_read_config(dev, PCIR_STATUS, 2) != PCIM_STATUS_CAPPRESENT ||
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_CTL, 2) != 0 ||
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_TOTAL_VFS, 2) != 128 ||
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_VF_DID, 2) != 0xb203 ||
	    pci_read_config(dev, lab->msix + PCIR_MSIX_CTRL, 2) != 79 ||
	    pci_read_config(dev, lab->pcie + PCIER_LINK_STA, 2) != 0x1084 ||
	    (pci_read_config(dev, lab->pcie + PCIER_DEVICE_STA, 2) &
	    ~(master ? PCIEM_STA_TRANSACTION_PND : 0)) != 0x0019 ||
	    pci_read_config(dev, lab->aer + PCIR_AER_UC_STATUS, 4) != 0 ||
	    pci_read_config(dev, lab->aer + PCIR_AER_COR_STATUS, 4) != PCIM_AER_COR_ADVISORY_NF_ERROR ||
	    pci_read_config(dev, lab->sec + 8, 4) != 0 || pci_read_config(dev, lab->pasid + 6, 2) != 0)
		return (false);
	for (unsigned i = 0; i < nitems(lab->bar); i++) {
		int reg = PCIR_BAR(i * 2);

		if (pci_read_config(dev, reg, 4) != (uint32_t)lab->bar[i] ||
		    pci_read_config(dev, reg + 4, 4) != (lab->bar[i] >> 32))
			return (false);
	}
	return (true);
}

static bool
tx2_lab_pci(struct tx2_softc *sc)
{
	return (tx2_lab_mode(sc, false));
}

static bool
tx2_ring_state(struct tx2_softc *sc, uint64_t expected)
{
	return (bus_read_8(sc->bar0, TX2_SCRATCH) == TX2_EXPECTED_SCRATCH &&
	    (bus_read_8(sc->bar0, TX2_MAC_NUMBER) & 0xff) == 2 &&
	    bus_read_8(sc->bar0, TX2_RINFO) == 0 &&
	    bus_read_8(sc->bar0, TX2_PF_RING_CTL(2)) == expected);
}

static int
tx2_read_ring0(void *arg, unsigned reg, uint64_t *word)
{
	struct tx2_softc *sc = arg;
	register_t flags;
	bool valid;

	if (reg != TX2_IN_ENABLE0 && reg != TX2_OUT_ENABLE0 && reg != TX2_IN_CONTROL0 &&
	    reg != TX2_OUT_CONTROL0 && reg != TX2_IN_PKT_CNT0)
		return (EINVAL);
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_CLAIM_CTL);
	if (valid)
		*word = bus_read_8(sc->bar0, reg);
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

#endif
#endif
