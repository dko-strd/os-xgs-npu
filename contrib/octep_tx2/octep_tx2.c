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

#include "tx2.h"

#ifndef __amd64__
#error "XGS 4500r1 inspection requires amd64"
#endif

struct tx2_page {
	bus_space_handle_t handle;
	unsigned offset;
};

static bool
tx2_model(const char *key, const char *expected)
{
	char buf[128];

	return (getenv_string(key, buf, sizeof(buf)) && strcmp(buf, expected) == 0);
}

static int
tx2_bar(device_t dev, int number, rman_res_t size, rman_res_t *base)
{
	int rid = PCIR_BAR(number);
	struct pci_map *bar = pci_find_bar(dev, rid);
	rman_res_t start, length;

	if (bar == NULL || !PCI_BAR_MEM(bar->pm_value) ||
	    (bar->pm_value & PCIM_BAR_MEM_TYPE) != PCIM_BAR_MEM_64 ||
	    !pci_bar_enabled(dev, bar) || bar->pm_size >= 64 ||
	    (1ULL << bar->pm_size) != size ||
	    bus_get_resource(dev, SYS_RES_MEMORY, rid, &start, &length) != 0 ||
	    length != size || start == 0 || (start & (size - 1)) != 0 ||
	    start != (bar->pm_value & PCIM_BAR_MEM_BASE) ||
	    pci_read_config(dev, rid, 4) != (uint32_t)bar->pm_value ||
	    pci_read_config(dev, rid + 4, 4) != (bar->pm_value >> 32))
		return (ENXIO);
	return (bus_translate_resource(dev, SYS_RES_MEMORY, start, base));
}

/*
 * As in octep_bar2_open(), narrow the reset race to one pair of reads.
 * Recheck the entire scratch word before every access. The caller only
 * maps fixed pages for the table and two headers, never the GICD page.
 */
static int
tx2_read(struct tx2_page *pages, unsigned which, unsigned off, unsigned width,
    uint64_t *value)
{
	register_t flags;
	uint64_t word;

	if (which < 1 || which > 3 || (width != 4 && width != 8) ||
	    off > PAGE_SIZE - width || off % width != 0)
		return (EINVAL);
	flags = intr_disable();
	word = bus_space_read_8(X86_BUS_SPACE_MEM, pages[0].handle,
	    TX2_SCRATCH & PAGE_MASK);
	if (word == TX2_EXPECTED_SCRATCH) {
		if (width == 4)
			*value = bus_space_read_4(X86_BUS_SPACE_MEM, pages[which].handle, off);
		else
			*value = bus_space_read_8(X86_BUS_SPACE_MEM, pages[which].handle, off);
	}
	intr_restore(flags);
	if (word != TX2_EXPECTED_SCRATCH ||
	    *value == (width == 4 ? UINT32_MAX : UINT64_MAX))
		return (EIO);
	return (0);
}

static int
tx2_snapshot(struct tx2_page *pages)
{
	uint32_t words[TX2_MAP_WORDS];
	uint64_t value, host, target, cookie, body;
	const char *names[] = { "control", "mgmt-netdev", "nwa", "rpc", "unused" };

	for (unsigned i = 0; i < TX2_MAP_WORDS; i++) {
		if (tx2_read(pages, 1, i * 4, 4, &value) != 0)
			return (EIO);
		words[i] = value;
		if (i == 0 && value != TX2_MAP_VERSION) {
			printf("octep_tx2: unsupported BAR4 table version %#jx\n", (uintmax_t)value);
			return (EINVAL);
		}
	}
	printf("octep_tx2: BAR4+%#x version 0.2 PEM %u GICD %#x\n",
	    TX2_TABLE_OFFSET, words[22] & 0xff, words[21]);
	for (unsigned i = 0; i < 5; i++) {
		const uint32_t *e = words + 1 + i * 4;
		printf("octep_tx2: %s offset=%#x size=%#x first=%u count=%u\n",
		    names[i], e[0], e[1], e[2], e[3]);
	}
	if (!tx2_valid_map(words))
		return (EINVAL);
	if (tx2_read(pages, 2, 128, 8, &host) ||
	    tx2_read(pages, 2, 256, 8, &target) ||
	    tx2_read(pages, 3, 0, 4, &cookie) ||
	    tx2_read(pages, 3, 4, 4, &body) ||
	    tx2_read(pages, 1, 0, 4, &value) || value != TX2_MAP_VERSION)
		return (EIO);
	printf("octep_tx2: mgmt host=%ju target=%ju nwa cookie=%#jx body=%#jx\n",
	    (uintmax_t)host, (uintmax_t)target, (uintmax_t)cookie, (uintmax_t)body);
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
