/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Host mapping checks for one disposable KVM guest. No PCI driver
 * registration, bus mastering, BAR access or publication of any IOVA.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/bus.h>
#include <sys/reboot.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <machine/bus.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "tx2_iommu.h"
#include "tx2_buffers.h"

static struct tx2_arena arena;
static bool changed;
static int passed;
SYSCTL_INT(_debug, OID_AUTO, tx2_guest_dma, CTLFLAG_RD, &passed, 0,
    "All guest mapping checks passed");

/*
 * This guest has no NIC, passthrough, monitor or device hotplug.
 * Require the one unbound QEMU pci-testdev and recheck its live identity
 * and command register before each allocation stage and before cleanup.
 */
static device_t
guest_device(void)
{
	device_t dev;

	dev = pci_find_device(0x1b36, 0x0005);
	if (dev == NULL || device_is_attached(dev) ||
	    pci_find_base_class_from(PCIC_NETWORK, NULL) != NULL ||
	    pci_find_class_from(PCIC_OLD, 0xff, NULL) != dev ||
	    pci_find_class_from(PCIC_OLD, 0xff, dev) != NULL ||
	    pci_read_config(dev, PCIR_VENDOR, 4) != 0x00051b36 ||
	    pci_read_config(dev, PCIR_SUBVEND_0, 4) != 0x11001af4 ||
	    pci_read_config(dev, PCIR_REVID, 4) != 0x00ff0000 ||
	    (pci_read_config(dev, PCIR_COMMAND, 2) & PCIM_CMD_BUSMASTEREN) != 0)
		return (NULL);
	return (dev);
}

static bool
still_idle(device_t dev)
{
	/* A later good sample cannot clear an earlier failure. */
	bus_topo_lock();
	if (guest_device() != dev)
		changed = true;
	bus_topo_unlock();
	return (!changed);
}

static int
check_lists(void)
{
	const struct tx2_oq_desc *desc;
	bus_addr_t base;

	if (!arena.prepared || arena.count != 35 || arena.pages != 33058 ||
	    TX2_BUFFER_OQS != 16 || TX2_OQ_DESCS != 4096 || TX2_OQ_STRIDE_MIN != 2048)
		return (EINVAL);
	for (unsigned i = 0; i < 16; i++) {
		desc = arena.region[TX2_BUF_LIST(i)].memory;
		base = arena.region[TX2_BUF_RX(i)].iova;
		for (unsigned j = 0; j < 4096; j++)
			if (desc[j].buffer != base + 2048 * j || desc[j].info != 0)
				return (EINVAL);
	}
	return (0);
}

static int
check_arena(device_t dev, bus_dma_tag_t tag)
{
	struct tx2_buffer *rpc = &arena.region[TX2_BUF_RPC];
	struct tx2_buffer *tx = &arena.region[TX2_BUF_TX];
	bus_addr_t original;
	int error;

	error = tx2_arena_prepare(dev, tag, &arena, 1, 0);
	if (error != 0)
		return (error);
	if (!arena.prepared || arena.count != 1 || arena.pages != 1 || !rpc->writable ||
	    rpc->size != PAGE_SIZE || !still_idle(dev) || tx2_arena_owned(dev, tag, &arena) != EINVAL)
		return (EINVAL);
	original = rpc->iova;
	error = tx2_arena_prepare(dev, tag, &arena, TX2_BUFFER_MAX, 0);
	if (error != 0)
		return (error);
	if (!still_idle(dev) || rpc->iova != original || check_lists() != 0 ||
	    tx2_arena_owned(dev, tag, &arena) != 0 ||
	    tx2_arena_prepare(dev, tag, &arena, 1, 0) != EALREADY || tx->writable)
		return (EINVAL);

	/* Corrupt only the private expectations. Never edit a PTE or map. */
	tx->writable = true;
	error = tx2_arena_owned(dev, tag, &arena) == EIO ?
	    tx2_arena_check(dev, tag, &arena, 0) : EINVAL;
	tx->writable = false;
	if (error != ENXIO)
		return (EINVAL);
	rpc->iova += PAGE_SIZE;
	error = tx2_arena_owned(dev, tag, &arena) == EIO ?
	    tx2_arena_check(dev, tag, &arena, 0) : EINVAL;
	rpc->iova = original;
	if (error != ENXIO)
		return (EINVAL);
	return (tx2_arena_check(dev, tag, &arena, 0));
}

static int
guest_test(void)
{
	bus_dma_tag_t tag = NULL;
	device_t dev;
	int error;

	if (vm_guest != VM_GUEST_KVM || (boothowto & RB_SINGLE) == 0 ||
	    strcmp(version, "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP\n") != 0)
		return (ENXIO);
	bus_topo_lock();
	dev = guest_device();
	error = dev == NULL ? ENXIO : tx2_dma_prepare(dev, &tag);
	bus_topo_unlock();
	if (error != 0)
		return (error);
	if (!still_idle(dev))
		return (EBUSY);
	error = check_arena(dev, tag);
	if (!still_idle(dev)) {
		/* Keep the module resident with a failed test result. */
		printf("tx2_guest_dma: device changed, discard the guest\n");
		return (0);
	}
	/*
	 * These buffers were private throughout. Do not copy this cleanup
	 * into a driver that gives a device access to a descriptor.
	 */
	tx2_arena_free(&arena);
	if (error != 0)
		return (error);
	/* No remap or retry. Check the immediate post-unload state once. */
	if (tx2_arena_empty(dev, tag, TX2_BUFFER_MAX) != EBUSY ||
	    tx2_dma_check(dev, tag) != ENXIO || !still_idle(dev))
		return (EINVAL);
	passed = 1;
	return (0);
}

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	switch (event) {
	case MOD_LOAD:
		return (guest_test());
	case MOD_QUIESCE:
	case MOD_UNLOAD:
		return (arena.count != 0 ? EBUSY : 0);
	case MOD_SHUTDOWN:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest_dma", guest_event, NULL };
DECLARE_MODULE(tx2_guest_dma, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest_dma, 1);
