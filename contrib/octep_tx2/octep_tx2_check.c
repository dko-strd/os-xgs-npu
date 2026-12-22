/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Read-only observations on the claimed PF. Inspect ring 0 and the
 * RPC state, never the interrupt distributor or a command descriptor.
 */
#include "tx2_companion.h"
#include "tx2_queue.h"
#include <sys/sbuf.h>

#define TX2_RPC_OFFSET          (TX2_TABLE_OFFSET + 3 * TX2_FACILITY_SIZE)
#define TX2_RPC_BYTES           232U

static struct tx2_queue_state queue;
static uint64_t rpc_cfg;
static unsigned rpc_other;
static bool rpc_complete, checked;

static int
tx2_check_read(void *arg, unsigned reg, uint64_t *value)
{
	struct tx2_softc *sc = arg;
	register_t flags;
	bool valid;

	if (!tx2_queue_register(reg))
		return (EINVAL);
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_CLAIM_CTL);
	if (valid) {
		*value = bus_read_8(sc->bar0, reg);
		if (*value == UINT64_MAX)
			valid = tx2_ring_state(sc, TX2_CLAIM_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_check_rpc(struct tx2_softc *sc)
{
	struct tx2_page pages[2] = { sc->page[0], { 0 } };
	struct resource_map_request req;
	struct resource_map window;
	uint64_t val;
	int error;

	if (!tx2_valid_map(sc->state.fw.map) || sc->state.fw.map[13] != TX2_RPC_OFFSET ||
	    sc->state.fw.map[15] != 155 || sc->state.fw.map[16] != 5)
		return (EPROTO);
	resource_init_map_request(&req);
	req.offset = TX2_RPC_OFFSET;
	req.length = PAGE_SIZE;
	error = bus_map_resource(sc->dev, sc->bar4, &req, &window);
	if (error != 0)
		return (error);
	if (window.r_size != PAGE_SIZE || window.r_bustag != X86_BUS_SPACE_MEM) {
		error = EIO;
		goto out;
	}
	pages[1].handle = window.r_bushandle;
	if (tx2_read(pages, 1, 0, 8, &rpc_cfg)) {
		error = EIO;
		goto out;
	}
	for (unsigned off = 8; off < TX2_RPC_BYTES; off += 8) {
		if (tx2_read(pages, 1, off, 8, &val)) {
			error = EIO;
			goto out;
		}
		if (val != 0)
			rpc_other++;
	}
	if (tx2_read(pages, 1, 0, 8, &val) || val != rpc_cfg)
		error = EIO;
	else
		rpc_complete = true;
out:
	bus_unmap_resource(sc->dev, sc->bar4, &window);
	return (error);
}

static int
tx2_sysctl_inspect(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (stopping || checked || sc->lab.offer.trace.phase != TX2_SDP_ACK_SEEN ||
	    !sc->state.ready || tx2_stopped_pair(sc)) {
		error = EBUSY;
		goto out;
	}
	checked = true;
	error = tx2_check_rpc(sc);
	if (error == 0)
		error = tx2_queue_scan(&queue, tx2_check_read, sc);
	if (tx2_stopped_pair(sc) != 0) {
		queue.complete = false;
		rpc_complete = false;
		error = EIO;
	}
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static void
tx2_report(struct sbuf *sb, const char *name, const struct tx2_queue_side *side)
{
	sbuf_printf(sb, "\n%s ctl=%#jx en=%#jx mapped=%d size=%ju dbell=%#jx counts=%#jx "
	    "levels=%#jx ism_set=%d moderation=%#jx", name, (uintmax_t)side->control,
	    (uintmax_t)side->enable, side->base != 0, (uintmax_t)side->size,
	    (uintmax_t)side->dbell, (uintmax_t)side->counts, (uintmax_t)side->levels,
	    side->ism != 0, (uintmax_t)side->moderation);
}

static int
tx2_sysctl_rings(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 512, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "checked=%u complete=%u blocked=%#x epvf=%#jx mbox_ism=%d "
	    "rpc_complete=%d cfg=%#jx other_nonzero=%u", checked, queue.complete, queue.blocked,
	    (uintmax_t)queue.epvf, queue.mailbox_ism != 0, rpc_complete, (uintmax_t)rpc_cfg, rpc_other);
	tx2_report(sb, "iq0", &queue.in);
	tx2_report(sb, "oq0", &queue.out);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_check_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "rings",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_rings,
	    "A", "Last inspection of the ring and RPC state") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "inspect",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_sysctl_inspect, "I", "Write 1 to inspect ring 0 and RPC state once") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_check_event(module_t mod __unused, int event, void *arg __unused)
{
	static bool passive;

	return (tx2_companion_event(event, tx2_check_register, &passive));
}

static moduledata_t tx2_check_module = { "octep_tx2_check", tx2_check_event, NULL };
DECLARE_MODULE(octep_tx2_check, tx2_check_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_check, 1);
MODULE_DEPEND(octep_tx2_check, pci, 1, 1, 1);
