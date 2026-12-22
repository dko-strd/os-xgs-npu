/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Port1 only. Add the LIF with offload disabled, read it back, then
 * install the inventoried tag after repeating the link evidence check.
 * An acknowledged update is not a measured packet binding.
 */
#include "tx2_exchange.h"
#include "tx2_link_state.h"

static bool pinned;

static int
tx2_binding_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_lif_evidence proof;
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (stopping || sc->stopping || sc->lab.rpc == NULL || arg2 < 2 || arg2 > 4 ||
	    sc->lab.rpc->phase != TX2_RPC_READY || (unsigned)arg2 != sc->lab.rpc->completed ||
	    (arg2 == 2 && pinned) ||
	    (arg2 != 2 && (!pinned || !exchange.flight.complete || exchange.count != (unsigned)arg2))) {
		error = EBUSY;
		goto out;
	}
	if (arg2 != 3 && (error = tx2_link_evidence(sc, &proof)) != 0)
		goto out;
	error = tx2_exchange_call(sc, arg2, arg2 == 3 ? NULL : &proof);
	if (exchange.flight.attempted)
		pinned = true;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_binding_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "binding",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_exchange,
	    "A", "Last Port1 LIF operation") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_add",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 2,
	    tx2_binding_step, "I", "Write 1 to add the unused base LIF for Port1") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_read",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 3,
	    tx2_binding_step, "I", "Write 1 to read back the Port1 LIF") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_bind",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 4,
	    tx2_binding_step, "I", "Write 1 to associate the verified Port1 LIF with its candidate tag") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_binding_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_binding_register, &pinned));
}

static moduledata_t tx2_binding_module = { "octep_tx2_binding", tx2_binding_event, NULL };
DECLARE_MODULE(octep_tx2_binding, tx2_binding_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_binding, 1);
MODULE_DEPEND(octep_tx2_binding, pci, 1, 1, 1);
