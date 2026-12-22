/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Configure the low priority RPC queue once. No host address, command,
 * host DMA or bus mastering. The target must acknowledge the exact
 * configuration before the separate command module can use it.
 */
#include "tx2_transport.h"
#include <sys/sbuf.h>

static struct tx2_transport service;
static unsigned verified_slots;
static int last_error;
static bool pinned;

static int
tx2_service_map(struct tx2_softc *sc)
{
	static const unsigned offsets[] = {
		TX2_RPC_BASE, TX2_RPC_BASE + TX2_RPC_DESC_OFF, TX2_GICD_OFFSET & ~PAGE_MASK
	};
	struct resource_map_request req;
	struct resource_map *w;
	int error;

	service.page[0] = sc->page[0];
	for (unsigned i = 0; i < nitems(offsets); i++) {
		w = &service.windows[i];
		resource_init_map_request(&req);
		req.offset = offsets[i];
		req.length = PAGE_SIZE;
		error = bus_map_resource(sc->dev, sc->bar4, &req, w);
		if (error != 0)
			return (error);
		if (w->r_size != PAGE_SIZE || w->r_bustag != X86_BUS_SPACE_MEM)
			return (EIO);
		if (i < 2)
			service.page[i + 1].handle = w->r_bushandle;
		service.mapped++;
	}
	return (0);
}

static int
tx2_configure_service(struct tx2_softc *sc)
{
	struct tx2_transport *t = &service;
	struct tx2_rpc_config config;
	sbintime_t until;
	int error;

	if (tx2_transport_snapshot(sc, false) ||
	    tx2_rpc_configure(&t->rpc, t->state, sizeof(t->state), &config))
		return (EPROTO);
	for (; verified_slots < TX2_RPC_DESC_COUNT; verified_slots++)
		if (tx2_transport_slot(t, verified_slots, NULL))
			return (EBUSY);
	if (tx2_hold(sc, 1) || tx2_transport_map(sc))
		return (EBUSY);

	/* Offset, slot count and zero ring flags. Posted and done stay zero. */
	if (tx2_transport_write(sc, 1, 88, le64dec(config.data + 88)) ||
	    tx2_transport_write(sc, 1, 96, le64dec(config.data + 96)) ||
	    tx2_transport_snapshot(sc, false) || le64dec(t->state) != (1ULL << 56) ||
	    memcmp(t->state + 8, config.data + 8, sizeof(t->state) - 8) != 0)
		return (EIO);
	/* Publish with one aligned transaction, then notify on SPI 155. */
	if (tx2_transport_write(sc, 1, 0, le64dec(config.data)) ||
	    tx2_transport_snapshot(sc, false) ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 0, 0, 0) ||
	    tx2_transport_notify(sc, false))
		return (EIO);
	until = sbinuptime() + 3 * SBT_1S;
	do {
		t->polls++;
		if (tx2_transport_snapshot(sc, false))
			return (EIO);
		error = tx2_rpc_ack(&t->rpc, t->state, sizeof(t->state));
		if (error == 0) {
			if (tx2_hold(sc, 1) || tx2_transport_snapshot(sc, false) ||
			    !tx2_rpc_matches(t->state, sizeof(t->state), 1, 0, 0))
				return (EIO);
			t->configured = true;
			return (0);
		}
		if (error != EINPROGRESS)
			return (error);
		pause("tx2cfg", 1);
	} while (sbinuptime() < until);
	return (ETIMEDOUT);
}

static int
tx2_sysctl_configure(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (pinned || sc->lab.transport != NULL || sc->lab.rpc != NULL) {
		error = EALREADY;
		goto out;
	}
	if (tx2_hold(sc, 1) || tx2_transport_map(sc)) {
		error = EBUSY;
		goto out;
	}
	pinned = true;
	sc->lab.transport = &service;
	sc->lab.rpc = &service.rpc;
	error = tx2_service_map(sc);
	if (error == 0)
		error = tx2_configure_service(sc);
	if (error != 0)
		tx2_rpc_stop(&service.rpc);
	last_error = error;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_service(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_transport *t = &service;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 196, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "configured=%d mapped=%u empty_slots=%u cfg=%#jx phase=%u stores=%u "
	    "bells=%u polls=%u error=%d", t->configured, t->mapped, verified_slots,
	    (uintmax_t)le64dec(t->state), t->rpc.phase, t->stores, t->bells, t->polls, last_error);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_service_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "service",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_service,
	    "A", "Last TX2 RPC configuration result") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "configure",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_sysctl_configure, "I", "Write 1 to configure and notify the empty LO ring") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_service_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_service_register, &pinned));
}

static moduledata_t tx2_service_module = { "octep_tx2_service", tx2_service_event, NULL };
DECLARE_MODULE(octep_tx2_service, tx2_service_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_service, 1);
MODULE_DEPEND(octep_tx2_service, pci, 1, 1, 1);
