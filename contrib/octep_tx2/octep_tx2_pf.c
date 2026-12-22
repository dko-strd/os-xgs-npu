/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Native XGS 4500r1 PF. Use the octep lifecycle with CN9K resource
 * selection. Attach reads BAR0 only. A sysctl rescan samples the
 * published BAR4 pages with the same guard as the standalone diagnostic.
 * There is no automatic negotiation, reset or DMA setup.
 */
#include "tx2_pf.h"

static int
tx2_probe(device_t dev)
{
	if (pci_get_vendor(dev) != TX2_VENDOR || pci_get_device(dev) != TX2_PF ||
	    pci_get_class(dev) != PCIC_NETWORK || pci_get_subclass(dev) != PCIS_NETWORK_OTHER ||
	    pci_get_revid(dev) != 0 || pci_get_function(dev) != 0 ||
	    !tx2_model("smbios.system.maker", "Sophos") ||
	    !tx2_model("smbios.system.product", "XGS") ||
	    !tx2_model("smbios.system.version", "4500r1") ||
	    !tx2_model("smbios.planar.version", "06"))
		return (ENXIO);
	device_set_desc(dev, "Marvell OCTEON TX2 PF (Sophos XGS 4500r1)");
	return (BUS_PROBE_DEFAULT);
}

/* On any failure invalidate the previous snapshot, including its ready flag. */
static int
tx2_refresh(struct tx2_softc *sc, bool facilities)
{
	struct tx2_state next = { 0 };
	uint64_t mac;
	int error;

	sx_assert(&sc->lock, SA_XLOCKED);
	sc->state = (struct tx2_state){ 0 };
	if (sc->stopping || !tx2_idle(sc))
		return (ENXIO);
	next.scratch = bus_read_8(sc->bar0, TX2_SCRATCH);
	if (next.scratch != TX2_EXPECTED_SCRATCH) {
		sc->state.scratch = next.scratch;
		return (next.scratch == 0 ? EAGAIN : EIO);
	}
	mac = bus_read_8(sc->bar0, TX2_MAC_NUMBER);
	if ((mac & 0xff) != 2)
		return (ENXIO);
	next.rinfo = bus_read_8(sc->bar0, TX2_RINFO);
	next.ring_ctl = bus_read_8(sc->bar0, TX2_PF_RING_CTL(2));
	if (next.rinfo != 0 || next.ring_ctl != 0)
		return (EBUSY);
	if (facilities) {
		error = tx2_collect(sc->page, &next.fw);
		if (error != 0)
			return (error);
		next.ready = 1;
	}
	if (bus_read_8(sc->bar0, TX2_SCRATCH) != next.scratch || !tx2_idle(sc))
		return (EIO);
	sc->state = next;
	return (0);
}

#ifdef TX2_OFFER_TEST
/* Only in the opt-in lab build. Require one PF and no other Marvell VF. */
static int
tx2_lab_prepare(struct tx2_softc *sc)
{
	struct tx2_lab *lab = &sc->lab;
	device_t dev = sc->dev, other = NULL;

	while ((other = pci_find_base_class_from(PCIC_NETWORK, other)) != NULL) {
		if (other != dev && pci_get_vendor(other) == TX2_VENDOR &&
		    (pci_get_device(other) == TX2_PF || pci_get_device(other) == 0xb203))
			return (EBUSY);
	}
	if (pci_find_cap(dev, PCIY_EXPRESS, &lab->pcie) ||
	    pci_find_cap(dev, PCIY_MSIX, &lab->msix) ||
	    pci_find_cap(dev, PCIY_MSI, NULL) != ENOENT ||
	    pci_find_extcap(dev, PCIZ_AER, &lab->aer) ||
	    pci_find_extcap(dev, PCIZ_SEC_PCIE, &lab->sec) ||
	    pci_find_extcap(dev, PCIZ_PASID, &lab->pasid) ||
	    pci_find_extcap(dev, PCIZ_ATS, NULL) != ENOENT ||
	    pci_find_extcap(dev, PCIZ_PAGE_REQ, NULL) != ENOENT)
		return (ENXIO);
	for (unsigned i = 0; i < nitems(lab->bar); i++) {
		struct pci_map *bar = pci_find_bar(dev, PCIR_BAR(i * 2));

		if (bar == NULL)
			return (ENXIO);
		lab->bar[i] = bar->pm_value;
	}
	if (!tx2_lab_pci(sc) || !tx2_ring_state(sc, 0))
		return (EBUSY);
	return (tx2_dma_prepare(dev, &lab->tag));
}

static int
tx2_lab_check(void *arg, uint64_t expected)
{
	struct tx2_softc *sc = arg;
	struct tx2_firmware *fw = &sc->state.fw;
	int error;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc->stopping || !tx2_lab_pci(sc) || !tx2_ring_state(sc, expected))
		return (EBUSY);
	if (expected == 0) {
		error = tx2_refresh(sc, true);
		if (error != 0)
			return (error);
		if (fw->map[3] != 152 || fw->host != 0 || fw->target != 1 ||
		    fw->cookie != 0 || fw->body != 0)
			return (EPROTO);
	}
	if (tx2_dma_check(sc->dev, sc->lab.tag) != 0 || !tx2_lab_pci(sc) ||
	    !tx2_ring_state(sc, expected))
		return (EIO);
	return (0);
}

/* The only NPU write. No caller-supplied address or value. */
static int
tx2_claim_ring0(void *arg)
{
	struct tx2_softc *sc = arg;
	register_t flags;
	uint64_t word;

	flags = intr_disable();
	if (!tx2_ring_state(sc, 0)) {
		intr_restore(flags);
		return (EBUSY);
	}
	bus_write_8(sc->bar0, TX2_PF_RING_CTL(2), TX2_CLAIM_CTL);
	bus_barrier(sc->bar0, TX2_PF_RING_CTL(2), 8, BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
	word = bus_read_8(sc->bar0, TX2_PF_RING_CTL(2));
	intr_restore(flags);
	sc->state.ring_ctl = word;
	return (word == TX2_CLAIM_CTL ? 0 : EIO);
}

static int
tx2_sysctl_claim(SYSCTL_HANDLER_ARGS)
{
	static const struct tx2_offer_ops ops = {
		.check = tx2_lab_check, .claim = tx2_claim_ring0, .read = tx2_read_ring0
	};
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (sc->stopping || sc->lab.offer.attempted || !sc->lab.checked)
		error = EBUSY;
	else {
		sc->lab.checked = 0;
		error = tx2_offer_once(&sc->lab.offer, &ops, sc);
		if (error != 0)
			sc->state.ready = 0;
	}
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_offer(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_offer *o = &sc->lab.offer;
	char buf[192];

	sx_slock(&sc->lock);
	snprintf(buf, sizeof(buf),
	    "preflight=%d attempted=%d readback=%d idle=%d sampled=%d word=%#jx accepted=%d",
	    sc->lab.checked, o->attempted, o->readback, o->idle, o->sampled,
	    (uintmax_t)o->word, o->accepted);
	sx_sunlock(&sc->lock);
	return (sysctl_handle_string(oidp, buf, sizeof(buf), req));
}

static int
tx2_no_suspend(device_t dev __unused)
{
	return (EBUSY);
}
#endif

static int
tx2_sysctl_rescan(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
#ifdef TX2_OFFER_TEST
	if (sc->lab.offer.attempted)
		error = EBUSY;
	else {
		error = tx2_lab_check(sc, 0);
		sc->lab.checked = (error == 0);
		if (error != 0)
			sc->state.ready = 0;
	}
#else
	error = tx2_refresh(sc, true);
#endif
	sx_xunlock(&sc->lock);
	return (error);
}

/* No hardware access on sysctl reads, even when enumerating the tree. */
static int
tx2_sysctl_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_state s;
	char buf[384];

	sx_slock(&sc->lock);
	s = sc->state;
	sx_sunlock(&sc->lock);
	if (arg2 != 0)
		return (sysctl_handle_int(oidp, &s.ready, 0, req));
	snprintf(buf, sizeof(buf),
	    "scratch=0x%016jx rinfo=%#jx ring_ctl=%#jx map_valid=%d version=%#x "
	    "pem=%u control_spi=%u mgmt_spi=%u nwa_spi=%u rpc_spi=%u "
	    "mgmt_host=%ju mgmt_target=%ju nwa_cookie=%#jx nwa_body=%#jx",
	    (uintmax_t)s.scratch, (uintmax_t)s.rinfo, (uintmax_t)s.ring_ctl,
	    s.ready, s.fw.map[0], s.fw.map[22] & 0xff, s.fw.map[3], s.fw.map[7],
	    s.fw.map[11], s.fw.map[15], (uintmax_t)s.fw.host, (uintmax_t)s.fw.target,
	    (uintmax_t)s.fw.cookie, (uintmax_t)s.fw.body);
	return (sysctl_handle_string(oidp, buf, sizeof(buf), req));
}

static int
tx2_add_sysctls(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

#ifdef TX2_OFFER_TEST
	if (SYSCTL_ADD_PROC(&sc->ctx, top, OID_AUTO, "offer",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_offer,
	    "A", "Last SDP observation, no access on read") == NULL ||
	    SYSCTL_ADD_PROC(&sc->ctx, top, OID_AUTO, "claim",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_claim,
	    "I", "Write 1 once to claim access to ring zero and sample the offer") == NULL)
		return (ENOMEM);
#endif
	if (SYSCTL_ADD_PROC(&sc->ctx, top, OID_AUTO, "ready",
	    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 1, tx2_sysctl_status,
	    "I", "Last scan found a valid facility table") == NULL ||
	    SYSCTL_ADD_PROC(&sc->ctx, top, OID_AUTO, "status",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_status,
	    "A", "Most recent complete snapshot") == NULL ||
	    SYSCTL_ADD_PROC(&sc->ctx, top, OID_AUTO, "rescan",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_rescan,
	    "I", "Write 1 to sample BAR4 once on a stable NPU") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_map(struct tx2_softc *sc)
{
	static const unsigned offsets[] = { TX2_TABLE_OFFSET, TX2_MGMT_OFFSET, TX2_NWA_OFFSET };
	struct resource_map_request req;
	device_t dev = sc->dev;
	rman_res_t base0, base2, base4;
	int error, rid;

	if (pci_find_extcap(dev, PCIZ_SRIOV, &sc->iov) != 0 || !tx2_idle(sc) ||
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_TOTAL_VFS, 2) != 128 ||
	    pci_read_config(dev, sc->iov + PCIR_SRIOV_VF_DID, 2) != 0xb203 ||
	    tx2_bar(dev, 0, TX2_BAR0_SIZE, &base0) ||
	    tx2_bar(dev, 2, TX2_BAR2_SIZE, &base2) ||
	    tx2_bar(dev, 4, TX2_BAR4_SIZE, &base4))
		return (ENXIO);

	rid = PCIR_BAR(0);
	sc->bar0 = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid, RF_ACTIVE);
	if (sc->bar0 == NULL || rman_get_start(sc->bar0) != base0 ||
	    rman_get_size(sc->bar0) != TX2_BAR0_SIZE ||
	    rman_get_bustag(sc->bar0) != X86_BUS_SPACE_MEM)
		return (ENXIO);
	error = bus_space_subregion(rman_get_bustag(sc->bar0), rman_get_bushandle(sc->bar0),
	    TX2_SCRATCH & ~PAGE_MASK, PAGE_SIZE, &sc->page[0].handle);
	if (error != 0)
		return (error);

	/* Own BAR4 but only map three fixed pages. The GICD page is excluded. */
	rid = PCIR_BAR(4);
	sc->bar4 = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid, RF_ACTIVE | RF_UNMAPPED);
	if (sc->bar4 == NULL || rman_get_start(sc->bar4) != base4 ||
	    rman_get_size(sc->bar4) != TX2_BAR4_SIZE)
		return (ENXIO);
	for (unsigned i = 0; i < nitems(offsets); i++) {
		resource_init_map_request(&req);
		req.offset = offsets[i];
		req.length = PAGE_SIZE;
		error = bus_map_resource(dev, sc->bar4, &req, &sc->window[i]);
		if (error != 0)
			return (error);
		if (sc->window[i].r_size != PAGE_SIZE ||
		    sc->window[i].r_bustag != X86_BUS_SPACE_MEM)
			return (ENXIO);
		sc->page[i + 1].handle = sc->window[i].r_bushandle;
	}
	return (0);
}

static int
tx2_detach(device_t dev)
{
	struct tx2_softc *sc = device_get_softc(dev);

	sx_xlock(&sc->lock);
#ifdef TX2_OFFER_TEST
	if (sc->lab.offer.attempted) {
		sx_xunlock(&sc->lock);
		return (EBUSY);
	}
#endif
	sc->stopping = 1;
	sx_xunlock(&sc->lock);
	/* As in octep_detach(), drain handlers before tearing down mappings. */
	if (sysctl_ctx_free(&sc->ctx) != 0) {
		sx_xlock(&sc->lock);
		sc->stopping = 0;
		sx_xunlock(&sc->lock);
		return (EBUSY);
	}
	for (unsigned i = nitems(sc->window); i > 0; i--)
		if (sc->window[i - 1].r_size != 0)
			bus_unmap_resource(dev, sc->bar4, &sc->window[i - 1]);
	if (sc->bar4 != NULL)
		bus_release_resource(dev, sc->bar4);
	if (sc->bar0 != NULL)
		bus_release_resource(dev, sc->bar0);
	sx_destroy(&sc->lock);
	return (0);
}

static int
tx2_attach(device_t dev)
{
	struct tx2_softc *sc = device_get_softc(dev);
	int error;

	sc->dev = dev;
	sx_init(&sc->lock, "octep_tx2");
	sysctl_ctx_init(&sc->ctx);
	error = tx2_map(sc);
	if (error != 0)
		goto fail;
	sx_xlock(&sc->lock);
	error = tx2_refresh(sc, false);
	sx_xunlock(&sc->lock);
	if (error != 0 && error != EAGAIN)
		goto fail;
#ifdef TX2_OFFER_TEST
	error = tx2_lab_prepare(sc);
	if (error != 0)
		goto fail;
	sc->lab.abi = TX2_LAB_ABI;
	device_printf(dev, "SDP lab build, empty AMD translation domain, no ring claimed\n");
#endif
	error = tx2_add_sysctls(sc);
	if (error != 0)
		goto fail;
	device_printf(dev, "scratch=0x%016jx, BAR4 scan on request, bus mastering off\n",
	    (uintmax_t)sc->state.scratch);
	return (0);
fail:
	device_printf(dev, "PF attach stopped, error %d\n", error);
	(void)tx2_detach(dev);
	return (error);
}

static device_method_t tx2_methods[] = {
	DEVMETHOD(device_probe, tx2_probe),
	DEVMETHOD(device_attach, tx2_attach),
	DEVMETHOD(device_detach, tx2_detach),
#ifdef TX2_OFFER_TEST
	DEVMETHOD(device_suspend, tx2_no_suspend),
#endif
	DEVMETHOD_END
};

static driver_t tx2_driver = {
	"octep_tx2", tx2_methods, sizeof(struct tx2_softc)
};
DRIVER_MODULE(octep_tx2, pci, tx2_driver, NULL, NULL);
MODULE_VERSION(octep_tx2, 1);
MODULE_DEPEND(octep_tx2, pci, 1, 1, 1);
