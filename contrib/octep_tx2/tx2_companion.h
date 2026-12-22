/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Support for lab modules which must use the existing, claimed PF.
 * Do not reprobe the bus, create another mapping, or claim a second time.
 */
#ifndef XGS_TX2_COMPANION_H
#define XGS_TX2_COMPANION_H

#include "tx2_pf.h"
#include <sys/linker.h>
#ifdef TX2_DATA
#include "tx2_rings.h"
#endif

/* Must be called under the topology lock. Only the exact lab PF is eligible. */
static struct tx2_softc *
tx2_claimed_pf(void)
{
	struct tx2_softc *sc;
	devclass_t dc;
	device_t dev;
	module_t mod;
	bool match;

	MOD_SLOCK;
	mod = module_lookupbyname("pci/octep_tx2");
	match = mod != NULL && module_file(mod) != NULL &&
	    strcmp(module_file(mod)->filename, "octep_tx2_offer.ko") == 0;
	MOD_SUNLOCK;
	if (!match || !tx2_model("smbios.system.maker", "Sophos") ||
	    !tx2_model("smbios.system.product", "XGS") ||
	    !tx2_model("smbios.system.version", "4500r1") ||
	    !tx2_model("smbios.planar.version", "06"))
		return (NULL);
	dc = devclass_find("octep_tx2");
	if (dc == NULL || (dev = devclass_get_device(dc, 0)) == NULL ||
	    !device_is_attached(dev) || device_get_driver(dev) == NULL ||
	    device_get_driver(dev)->size != sizeof(*sc) ||
	    pci_get_vendor(dev) != TX2_VENDOR || pci_get_device(dev) != TX2_PF ||
	    pci_get_function(dev) != 0)
		return (NULL);
	sc = device_get_softc(dev);
	if (sc == NULL || sc->dev != dev || sc->bar0 == NULL || sc->bar4 == NULL)
		return (NULL);
	sx_slock(&sc->lock);
	match = !sc->stopping && sc->lab.abi == TX2_LAB_ABI &&
	    sc->state.ready && sc->lab.offer.accepted &&
	    sc->lab.tag != NULL && (sc->state.ring_ctl == TX2_CLAIM_CTL
#ifdef TX2_DATA
	    || (sc->lab.rings != NULL && sc->state.ring_ctl == TX2_RINGS_CTL)
#endif
	    );
	sx_sunlock(&sc->lock);
	if (!match)
		return (NULL);
	device_busy(dev);
	return (sc);
}

static int
tx2_stopped_pair(struct tx2_softc *sc)
{
	uint64_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc->stopping || !tx2_lab_pci(sc) || tx2_dma_check(sc->dev, sc->lab.tag) != 0 ||
	    tx2_read_ring0(sc, TX2_IN_ENABLE0, &word) || word != 0 ||
	    tx2_read_ring0(sc, TX2_OUT_ENABLE0, &word) || word != 0 ||
	    tx2_read_ring0(sc, TX2_IN_CONTROL0, &word) || word == UINT64_MAX ||
	    (word & TX2_IN_IDLE) == 0 ||
	    tx2_read_ring0(sc, TX2_OUT_CONTROL0, &word) || word == UINT64_MAX ||
	    (word & TX2_OUT_IDLE) == 0)
		return (EBUSY);
	return (0);
}

/* Refresh the facility snapshot only on explicit request or preflight. */
static inline int
tx2_companion_scan(struct tx2_softc *sc)
{
	struct tx2_firmware next = { 0 };
	int error;

	sc->state.ready = 0;
	error = tx2_stopped_pair(sc);
	if (error != 0)
		return (error);
	error = tx2_collect(sc->page, &next);
	if (error != 0)
		return (error);
	if (memcmp(sc->state.fw.map, next.map, sizeof(next.map)) != 0 ||
	    !tx2_lab_pci(sc) || !tx2_ring_state(sc, TX2_CLAIM_CTL))
		return (EIO);
	sc->state.fw = next;
	sc->state.ready = 1;
	return (0);
}

/* Each companion has a private context and pins the same PF. */
static struct tx2_softc *parent;
static struct sysctl_ctx_list ctx;
static bool stopping;

static int
tx2_companion_event(int event, int (*register_nodes)(struct tx2_softc *), bool *attempted)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		bus_topo_lock();
		parent = tx2_claimed_pf();
		bus_topo_unlock();
		if (parent == NULL)
			return (ENXIO);
		error = register_nodes(parent);
		if (error == 0)
			return (0);
		break;
	case MOD_UNLOAD:
	case MOD_QUIESCE:
		if (parent == NULL)
			return (0);
		sx_xlock(&parent->lock);
		if (*attempted) {
			sx_xunlock(&parent->lock);
			return (EBUSY);
		}
		if (event == MOD_QUIESCE) {
			sx_xunlock(&parent->lock);
			return (0);
		}
		stopping = true;
		sx_xunlock(&parent->lock);
		error = 0;
		break;
	case MOD_SHUTDOWN:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
	if (sysctl_ctx_free(&ctx) != 0)
		return (EBUSY);
	bus_topo_lock();
	device_unbusy(parent->dev);
	bus_topo_unlock();
	parent = NULL;
	return (error);
}

#endif
