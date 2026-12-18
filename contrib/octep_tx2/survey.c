/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Standalone FreeBSD/amd64 survey of an idle XGS 4500r1 PF. No driver
 * attachment, BAR activation, interrupt setup or bus mastering.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/pciio.h>
#include <vm/vm.h>
#include <dev/pci/pcireg.h>

#include <err.h>
#include <fcntl.h>
#include <inttypes.h>
#include <kenv.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tx2.h"

#ifndef __amd64__
#error "This survey requires FreeBSD/amd64"
#endif

static void
require_smbios(const char *key, const char *expected)
{
	char buf[128] = {0};

	if (kenv(KENV_GET, key, buf, sizeof(buf) - 1) < 0 ||
	    strcmp(buf, expected) != 0)
		errx(1, "unexpected or missing %s", key);
}

static struct pcisel
find_pf(int fd)
{
	struct pci_match_conf pattern = {
		.pc_vendor = TX2_VENDOR, .pc_device = TX2_PF,
		.flags = PCI_GETCONF_MATCH_VENDOR | PCI_GETCONF_MATCH_DEVICE
	};
	struct pci_conf pf;
	struct pci_conf_io list = {
		.patterns = &pattern, .num_patterns = 1, .pat_buf_len = sizeof(pattern),
		.matches = &pf, .match_buf_len = sizeof(pf)
	};

	if (ioctl(fd, PCIOCGETCONF, &list) < 0)
		err(1, "PCIOCGETCONF");
	if (list.status != PCI_GETCONF_LAST_DEVICE || list.num_matches != 1 ||
	    pf.pc_vendor != TX2_VENDOR || pf.pc_device != TX2_PF)
		errx(1, "expected exactly one 177d:b200");
	return (pf.pc_sel);
}

static uint32_t
config(int fd, struct pcisel sel, int reg, int width)
{
	struct pci_io io = { .pi_sel = sel, .pi_reg = reg, .pi_width = width };

	if (ioctl(fd, PCIOCREAD, &io) < 0)
		err(1, "PCIOCREAD");
	return (io.pi_data);
}

static void
check_pf(int fd, struct pcisel sel)
{
	struct pci_io io = { .pi_sel = sel };
	const uint64_t sizes[] = { TX2_BAR0_SIZE, TX2_BAR2_SIZE, TX2_BAR4_SIZE };

	if (ioctl(fd, PCIOCATTACHED, &io) < 0)
		err(1, "PCIOCATTACHED");
	if (io.pi_data != 0 || config(fd, sel, PCIR_VENDOR, 4) !=
	    ((uint32_t)TX2_PF << 16 | TX2_VENDOR) ||
	    config(fd, sel, PCIR_COMMAND, 2) != PCIM_CMD_MEMEN)
		errx(1, "expected an unattached PF with only memory decoding enabled");
	for (unsigned i = 0; i < 3; i++) {
		struct pci_bar_io bar = { .pbi_sel = sel, .pbi_reg = PCIR_BAR(i * 2) };

		if (ioctl(fd, PCIOCGETBAR, &bar) < 0)
			err(1, "PCIOCGETBAR");
		if (!bar.pbi_enabled || bar.pbi_length != sizes[i])
			errx(1, "unexpected BAR%u", i * 2);
	}
}

static uint64_t
csr(const volatile uint8_t *base, unsigned off)
{
	uint64_t value;

	if (off % 8 != 0 || off > TX2_BAR0_SIZE - 8)
		errx(1, "invalid CSR offset");
	value = *(const volatile uint64_t *)(base + off);
	if (value == UINT64_MAX)
		errx(1, "BAR0+%#x returned all ones", off);
	return (value);
}

int
main(int argc, char **argv)
{
	struct pci_bar_mmap map = { .pbm_reg = PCIR_BAR(0),
	    .pbm_flags = 0, .pbm_memattr = VM_MEMATTR_DEVICE };
	struct pcisel sel;
	const volatile uint8_t *base;
	uint64_t word, rinfo, mac, ctl;
	int fd;

	if (argc != 2 || (strcmp(argv[1], "--scratch") != 0 &&
	    strcmp(argv[1], "--rings") != 0))
		errx(1, "usage: survey --scratch | --rings");
	require_smbios("smbios.system.maker", "Sophos");
	require_smbios("smbios.system.product", "XGS");
	require_smbios("smbios.system.version", "4500r1");

	/* FreeBSD requires FWRITE even for a VM_PROT_READ BAR mapping. */
	fd = open("/dev/pci", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		err(1, "/dev/pci");
	sel = find_pf(fd);
	check_pf(fd, sel);
	map.pbm_sel = sel;
	if (ioctl(fd, PCIOCBARMMAP, &map) < 0)
		err(1, "PCIOCBARMMAP");
	if (map.pbm_bar_off != 0 || map.pbm_bar_length != TX2_BAR0_SIZE ||
	    map.pbm_map_length != TX2_BAR0_SIZE)
		errx(1, "unexpected BAR0 mapping");
	check_pf(fd, sel);
	base = map.pbm_map_base;
	word = csr(base, TX2_SCRATCH);
	printf("scratch=0x%016" PRIx64 " profile_match=%u\n", word,
	    (unsigned)(word == TX2_EXPECTED_SCRATCH));
	if (word != TX2_EXPECTED_SCRATCH)
		return (2);
	if (strcmp(argv[1], "--rings") == 0) {
		rinfo = csr(base, TX2_RINFO);
		mac = csr(base, TX2_MAC_NUMBER) & 0xff;
		if (mac > 2)
			errx(1, "unsupported PCIe MAC number %u", (unsigned)mac);
		ctl = csr(base, TX2_PF_RING_CTL(mac));
		if (csr(base, TX2_SCRATCH) != word)
			errx(1, "scratch changed during survey");
		printf("rinfo=0x%016" PRIx64 " pcie_mac=%u pf_ring_ctl=0x%016" PRIx64 "\n",
		    rinfo, (unsigned)mac, ctl);
		printf("vf_start=%u rings_per_vf=%u nvfs=%u pf_start=%u rings_per_pf=%u\n",
		    (unsigned)(rinfo & 0xff), (unsigned)(rinfo >> 32 & 0xf),
		    (unsigned)(rinfo >> 48 & 0xff), (unsigned)(ctl >> 8 & 0xff),
		    (unsigned)(ctl >> 16 & 0x3f));
	}
	return (0);
}
