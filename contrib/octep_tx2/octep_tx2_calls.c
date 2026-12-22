/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Read the platform block and then base LIF 4, once each.
 * These are active DMA tests, despite the read-only RPC opcodes.
 */
#include "tx2_exchange.h"

static bool pinned;

static int
tx2_calls_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (arg2 != 0 && arg2 != 1)
		error = EINVAL;
	else if (stopping || sc->stopping || (arg2 == 0 && pinned) ||
	    (arg2 == 1 && (!pinned || !exchange.flight.complete || exchange.count != 1)))
		error = EBUSY;
	else {
		error = tx2_exchange_call(sc, arg2, NULL);
		if (exchange.flight.attempted)
			pinned = true;
	}
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_calls_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "calls",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_exchange,
	    "A", "Results of the last platform or LIF read") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "platform",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_calls_step, "I", "Write 1 to read the platform through one DMA page") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "initial",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 1,
	    tx2_calls_step, "I", "Write 1 to read the initial entry for LIF 4") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_calls_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_calls_register, &pinned));
}

static moduledata_t tx2_calls_module = { "octep_tx2_calls", tx2_calls_event, NULL };
DECLARE_MODULE(octep_tx2_calls, tx2_calls_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_calls, 1);
MODULE_DEPEND(octep_tx2_calls, pci, 1, 1, 1);
