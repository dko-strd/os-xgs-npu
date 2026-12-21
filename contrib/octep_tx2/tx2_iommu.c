/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Verify an unused AMD translation domain for the TX2 lab PF. This
 * checks FreeBSD's software state and page tables. It cannot prove
 * hardware behaviour or protect against an independent target reset.
 * Only bus_get_dma_tag() sets up translation, through the PCI bus.
 * No driver access to IOMMU registers, no DMA map or transfer.
 *
 * Kernel internals are specific to OPNsense src 12334a596709. See
 * pci_get_dma_tag(), amdiommu_domain_alloc() and dte_entry_init_one().
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/interrupt.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/memdesc.h>
#include <sys/mutex.h>
#include <sys/rwlock.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <sys/taskqueue.h>
#include <sys/tree.h>
#include <sys/vmem.h>
#include <vm/vm.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/pmap.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>
#include <machine/bus.h>
#include <x86/include/busdma_impl.h>
#include <dev/iommu/busdma_iommu.h>
#include <x86/iommu/amd_reg.h>
#include <x86/iommu/x86_iommu.h>
#include <x86/iommu/amd_iommu.h>

#include "tx2_iommu.h"

#if !defined(__amd64__) || __FreeBSD_version != 1501000
#error "Only the lab amd64 kernel is supported for the SDP test"
#endif

static int
tx2_dma_stop(device_t dev, const char *why)
{
	device_printf(dev, "SDP blocked by DMA checks (%s)\n", why);
	return (ENXIO);
}

/* Only the two placeholders and the unmapped local APIC reservation. */
static bool
tx2_empty_space(struct iommu_domain *dom)
{
	const unsigned placeholder = IOMMU_MAP_ENTRY_PLACE | IOMMU_MAP_ENTRY_UNMAPPED;
	const struct iommu_map_entry *first, *last, *msi;
	bool ok;

	IOMMU_DOMAIN_LOCK(dom);
	first = dom->first_place;
	last = dom->last_place;
	msi = dom->msi_entry;
	ok = atomic_load_int(&dom->entries_cnt) == 3 && TAILQ_EMPTY(&dom->unload_entries) &&
	    first != NULL && last != NULL && msi != NULL &&
	    first->flags == placeholder && first->start == 0 && first->end == 0 &&
	    last->flags == placeholder && last->start == dom->end && last->end == dom->end &&
	    msi->flags == IOMMU_MAP_ENTRY_UNMAPPED &&
	    msi->start == 0xfee00000 && msi->end == 0xfef00000;
	IOMMU_DOMAIN_UNLOCK(dom);
	return (ok);
}

/* Only inspect the root page allocated by the OS for this exact domain. */
static bool
tx2_empty_root(struct amdiommu_domain *ad)
{
	const uint64_t *entries;
	vm_paddr_t pa;
	bool ok;

	AMDIOMMU_DOMAIN_PGLOCK(ad);
	pa = VM_PAGE_TO_PHYS(ad->pgtblr);
	ok = PHYS_IN_DMAP(pa) && ad->pgtbl_obj->resident_page_count == 1 &&
	    vm_page_lookup(ad->pgtbl_obj, 0) == ad->pgtblr;
	if (ok) {
		entries = (const uint64_t *)PHYS_TO_DMAP(pa);
		for (unsigned i = 0; i < PAGE_SIZE / sizeof(*entries); i++) {
			if (atomic_load_64(&entries[i]) != 0) {
				ok = false;
				break;
			}
		}
	}
	AMDIOMMU_DOMAIN_PGUNLOCK(ad);
	return (ok);
}

int
tx2_dma_check(device_t dev, bus_dma_tag_t tag)
{
	struct bus_dma_tag_iommu *it;
	struct amdiommu_domain *ad;
	struct amdiommu_unit *amd;
	const struct amdiommu_dte *dte;
	struct iommu_ctx *ctx;
	struct iommu_domain *dom;
	uint16_t rid;
	bool ok;

	if (amdiommu_is_running() != 0 || tag == NULL ||
	    ((struct bus_dma_tag_common *)tag)->impl != &bus_dma_iommu_impl)
		return (tx2_dma_stop(dev, "no translated tag"));
	it = (struct bus_dma_tag_iommu *)tag;
	ctx = it->ctx;
	rid = pci_get_rid(dev);
	if (it->owner != dev || ctx == NULL || ctx->tag != it || it->map_count != 0 ||
	    ctx->rid != rid || atomic_load_long(&ctx->loads) != 0 ||
	    atomic_load_long(&ctx->unloads) != 0)
		return (tx2_dma_stop(dev, "tag owner, requester or transfer history"));
	dom = ctx->domain;
	if (dom == NULL || dom->ops != &amdiommu_domain_map_ops)
		return (tx2_dma_stop(dev, "unexpected translation provider"));
	ad = IODOM2DOM(dom);
	amd = ad->unit;
	if (amd == NULL || dom->iommu != AMD2IOMMU(amd) ||
	    ad->pgtbl_obj == NULL || ad->pgtblr == NULL || ad->pglvl != 6)
		return (tx2_dma_stop(dev, "unexpected page table"));

	AMDIOMMU_LOCK(amd);
	dte = &amd->dev_tbl[rid];
	ok = amd->iommu.dma_enabled && amd->irte_enabled &&
	    (amd->hw_ctrl & AMDIOMMU_CTRL_EN) != 0 &&
	    (amd->efr & AMDIOMMU_EFR_HATS_MASK) == AMDIOMMU_EFR_HATS_6LVL &&
	    !iommu_is_buswide_ctx(&amd->iommu, PCI_RID2BUS(rid)) &&
	    amdiommu_find_ctx_locked(amd, rid) == IOCTX2CTX(ctx) &&
	    ctx->flags == 0 && ctx->refs == 1 && ad->ctx_cnt == 1 &&
	    LIST_FIRST(&dom->contexts) == ctx && LIST_NEXT(ctx, link) == NULL &&
	    dom->flags == (IOMMU_DOMAIN_GAS_INITED | IOMMU_DOMAIN_PGTBL_INITED) &&
	    dte->v && dte->tv && dte->iv && !dte->ex && !dte->gv && !dte->i &&
	    dte->pgmode == ad->pglvl && dte->domainid == ad->domain &&
	    dte->ptroot == (VM_PAGE_TO_PHYS(ad->pgtblr) >> PAGE_SHIFT);
	AMDIOMMU_UNLOCK(amd);
	if (!ok)
		return (tx2_dma_stop(dev, "domain ownership or translation entry"));
	if (!tx2_empty_space(dom) || !tx2_empty_root(ad))
		return (tx2_dma_stop(dev, "address space is not empty"));
	return (0);
}

#ifndef TX2_REPLY_TEST
/*
 * Called once, with the newbus topology stable. Require normal busdma
 * selection and a fresh requester. A bus-supplied parent tag is retained
 * for this boot. Never destroy the bus tag or drop its context by hand.
 */
int
tx2_dma_prepare(device_t dev, bus_dma_tag_t *tag)
{
	struct amdiommu_unit *amd;
	device_t requester;
	uint16_t rid, actual;
	char key[80];
	bool fresh;

	if (*tag != NULL)
		return (EALREADY);
	if (strcmp(version, "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP\n") != 0)
		return (tx2_dma_stop(dev, "kernel mismatch"));
	snprintf(key, sizeof(key), "hw.busdma.pci%d.%d.%d.%d", pci_get_domain(dev),
	    pci_get_bus(dev), pci_get_slot(dev), pci_get_function(dev));
	if (testenv("hw.busdma.default") || testenv(key))
		return (tx2_dma_stop(dev, "busdma overrides present"));
	if (amdiommu_is_running() != 0 ||
	    iommu_get_requester(dev, &requester, &rid) != 0 ||
	    requester != dev || rid != pci_get_rid(dev) ||
	    amdiommu_find_unit(dev, &amd, &actual, NULL, NULL, false) != 0 ||
	    actual != rid || amd == NULL || amd->unit_dom != pci_get_domain(dev) ||
	    amd->dev_tbl == NULL || !amd->iommu.dma_enabled || !amd->irte_enabled ||
	    (amd->efr & AMDIOMMU_EFR_HATS_MASK) != AMDIOMMU_EFR_HATS_6LVL)
		return (tx2_dma_stop(dev, "AMD remapping or requester unavailable"));
	AMDIOMMU_LOCK(amd);
	fresh = !iommu_is_buswide_ctx(&amd->iommu, PCI_RID2BUS(rid)) &&
	    amdiommu_find_ctx_locked(amd, rid) == NULL && !amd->dev_tbl[rid].v;
	AMDIOMMU_UNLOCK(amd);
	if (!fresh)
		return (tx2_dma_stop(dev, "requester already has a context or bus alias"));
	*tag = bus_get_dma_tag(dev);
	return (tx2_dma_check(dev, *tag));
}
#endif
