/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * One-shot, opt-in XGS 4500r1 diagnostic. No PCI driver registration:
 * a normal probe/attach can restore PCI config and activate resources.
 * Inspect only already decoded windows and keep no mappings after MOD_LOAD.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/bus.h>
#include <sys/rman.h>
#include <machine/bus.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "tx2_pci.h"

static int
tx2_snapshot(struct tx2_page *pages)
{
	struct tx2_firmware fw = { 0 };
	const uint32_t *words = fw.map;
	const char *names[] = { "control", "mgmt-netdev", "nwa", "rpc", "unused" };
	int error;

	error = tx2_collect(pages, &fw);
	if (error != 0) {
		if (error == EINVAL && words[0] != TX2_MAP_VERSION)
			printf("octep_tx2: unsupported BAR4 table version %#x\n", words[0]);
		return (error);
	}
	printf("octep_tx2: BAR4+%#x version 0.2 PEM %u GICD %#x\n",
	    TX2_TABLE_OFFSET, words[22] & 0xff, words[21]);
	for (unsigned i = 0; i < 5; i++) {
		const uint32_t *e = words + 1 + i * 4;
		printf("octep_tx2: %s offset=%#x size=%#x first=%u count=%u\n",
		    names[i], e[0], e[1], e[2], e[3]);
	}
	printf("octep_tx2: mgmt host=%ju target=%ju nwa cookie=%#jx body=%#jx\n",
	    (uintmax_t)fw.host, (uintmax_t)fw.target, (uintmax_t)fw.cookie, (uintmax_t)fw.body);
	return (0);
}

static int
tx2_inspect(void)
{
	struct tx2_page pages[] = {
		{ .offset = TX2_SCRATCH & ~PAGE_MASK },
		{ .offset = TX2_TABLE_OFFSET },
		{ .offset = TX2_MGMT_OFFSET },
		{ .offset = TX2_NWA_OFFSET }
	};
	device_t dev = NULL, pf = NULL;
	rman_res_t bar0, bar2, bar4;
	unsigned mapped = 0;
	int error, iov;

	while ((dev = pci_find_base_class_from(PCIC_NETWORK, dev)) != NULL) {
		if (pci_get_vendor(dev) == TX2_VENDOR && pci_get_device(dev) == TX2_PF) {
			if (pf != NULL)
				return (ENXIO);
			pf = dev;
		}
	}
	if (pf == NULL || device_is_attached(pf) ||
	    pci_read_config(pf, PCIR_VENDOR, 4) != ((uint32_t)TX2_PF << 16 | TX2_VENDOR) ||
	    pci_read_config(pf, PCIR_COMMAND, 2) != PCIM_CMD_MEMEN ||
	    pci_find_extcap(pf, PCIZ_SRIOV, &iov) != 0 ||
	    (pci_read_config(pf, iov + PCIR_SRIOV_CTL, 2) &
	    (PCIM_SRIOV_VF_EN | PCIM_SRIOV_VF_MSE)) != 0 ||
	    tx2_bar(pf, 0, TX2_BAR0_SIZE, &bar0) ||
	    tx2_bar(pf, 2, TX2_BAR2_SIZE, &bar2) ||
	    tx2_bar(pf, 4, TX2_BAR4_SIZE, &bar4))
		return (ENXIO);
	for (; mapped < nitems(pages); mapped++) {
		error = bus_space_map(X86_BUS_SPACE_MEM,
		    (mapped == 0 ? bar0 : bar4) + pages[mapped].offset,
		    PAGE_SIZE, 0, &pages[mapped].handle);
		if (error != 0)
			goto out;
	}
	error = tx2_snapshot(pages);
out:
	while (mapped > 0)
		bus_space_unmap(X86_BUS_SPACE_MEM, pages[--mapped].handle, PAGE_SIZE);
	return (error);
}

static int
tx2_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		if (!tx2_model("smbios.system.maker", "Sophos") ||
		    !tx2_model("smbios.system.product", "XGS") ||
		    !tx2_model("smbios.system.version", "4500r1"))
			return (ENXIO);
		bus_topo_lock();
		error = tx2_inspect();
		bus_topo_unlock();
		if (error != 0)
			printf("octep_tx2: inspection stopped, error %d\n", error);
		return (error);
	case MOD_UNLOAD:
	case MOD_SHUTDOWN:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t tx2_mod = { "octep_tx2", tx2_event, NULL };
DECLARE_MODULE(octep_tx2, tx2_mod, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2, 1);
MODULE_DEPEND(octep_tx2, pci, 1, 1, 1);
