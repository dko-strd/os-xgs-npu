/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Common PCI checks and guarded facility reads for the standalone
 * diagnostic and the TX2 newbus driver. Callers own the mappings.
 */
#ifndef XGS_TX2_PCI_H
#define XGS_TX2_PCI_H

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

static inline int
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

struct tx2_firmware {
	uint32_t map[TX2_MAP_WORDS];
	uint64_t host;
	uint64_t target;
	uint64_t cookie;
	uint64_t body;
};

/* Publish only on success. Never follow offsets from a partial map. */
static int
tx2_collect(struct tx2_page *pages, struct tx2_firmware *fw)
{
	uint64_t value;

	for (unsigned i = 0; i < TX2_MAP_WORDS; i++) {
		if (tx2_read(pages, 1, i * 4, 4, &value) != 0)
			return (EIO);
		fw->map[i] = value;
		if (i == 0 && value != TX2_MAP_VERSION)
			return (EINVAL);
	}
	if (!tx2_valid_map(fw->map))
		return (EINVAL);
	if (tx2_read(pages, 2, 128, 8, &fw->host) ||
	    tx2_read(pages, 2, 256, 8, &fw->target) ||
	    tx2_read(pages, 3, 0, 4, &fw->cookie) ||
	    tx2_read(pages, 3, 4, 4, &fw->body) ||
	    tx2_read(pages, 1, 0, 4, &value) || value != TX2_MAP_VERSION)
		return (EIO);
	return (0);
}

#endif
