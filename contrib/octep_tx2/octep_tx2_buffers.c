/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Allocate without enabling DMA or publishing any address to the NPU.
 * Initially expose just one RPC page in the PF domain. Allocate the
 * packet arrays only after a separate explicit decision with BME off.
 * Keep maps and code pinned for the rest of the lab boot.
 */
#include "tx2_hold.h"
#include <sys/sbuf.h>

static struct tx2_arena arena;
static int last_error;
static bool pinned, extended;

static int
tx2_sysctl_allocate(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	const struct tx2_rpc *rpc;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	rpc = sc->lab.rpc;
	if (arg2 == 1) {
		if (pinned || sc->lab.arena != NULL || rpc != NULL) {
			error = EALREADY;
			goto out;
		}
	} else if (arg2 != TX2_BUFFER_MAX || !pinned || extended || last_error != 0 ||
	    sc->lab.arena != &arena || rpc == NULL || rpc->phase != TX2_RPC_FINISHED ||
	    rpc->completed != 5 || rpc->iova != arena.region[TX2_BUF_RPC].iova) {
		error = EBUSY;
		goto out;
	}
	error = tx2_hold(sc, arg2 == 1 ? 0 : 1);
	if (error != 0)
		goto out;
	pinned = true;
	extended = arg2 == TX2_BUFFER_MAX;
	error = tx2_arena_prepare(sc->dev, sc->lab.tag, &arena, arg2, 0);
	if (error == 0) {
		sc->lab.arena = &arena;
		error = tx2_hold(sc, arg2);
	}
	if (error != 0)
		arena.prepared = false;
	last_error = error;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_buffers(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 196, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "pinned=%d prepared=%d regions=%u pages=%u tables=%u extended=%d error=%d",
	    pinned, arena.prepared, arena.count, arena.pages, arena.tables, extended, last_error);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_buffers_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "buffers",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_buffers,
	    "A", "Last TX2 host buffer validation") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "rpcpage",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 1,
	    tx2_sysctl_allocate, "I", "Write 1 to allocate the RPC page") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "packetpages",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, TX2_BUFFER_MAX,
	    tx2_sysctl_allocate, "I", "Write 1 to allocate stopped queue storage") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_buffers_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_buffers_register, &pinned));
}

static moduledata_t tx2_buffers_module = { "octep_tx2_buffers", tx2_buffers_event, NULL };
DECLARE_MODULE(octep_tx2_buffers, tx2_buffers_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_buffers, 1);
MODULE_DEPEND(octep_tx2_buffers, pci, 1, 1, 1);
