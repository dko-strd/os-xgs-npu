/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Program stopped IQ0 and OQ0..15 on the claimed XGS 4500r1 PF.
 * The existing arena remains pinned. No queue enable, PCI command
 * change, new DMA mapping, credit, doorbell or SDP counter reset.
 */
#include "tx2_storage.h"
#include <sys/sbuf.h>

static struct {
	unsigned checks, stores, readbacks, narrow, failed_ring;
	bool handed, returned, complete;
	int error;
} storage;
static bool pinned;

static int
tx2_program_guard(void *arg, uint64_t ctl)
{
	struct tx2_softc *sc = arg;

	if (!pinned || ctl != TX2_RINGS_CTL || tx2_storage_guard(sc) ||
	    sc->lab.rings->phase != TX2_RINGS_ASSIGNED || sc->lab.dp != NULL)
		return (EBUSY);
	return (0);
}

/*
 * Only IQ and list addresses can appear in the stopped ring registers.
 * Pair PREWRITE with POSTWRITE after the final stopped image is verified.
 * On an uncertain transition keep the ownership record and all mappings.
 * The RX and TX payload pages remain CPU-owned at this stage.
 */
static void
tx2_program_sync(struct tx2_softc *sc, bus_dmasync_op_t op)
{
	const struct tx2_buffer *b;

	b = &sc->lab.arena->region[TX2_BUF_IQ];
	bus_dmamap_sync(b->tag, b->map, op);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		b = &sc->lab.arena->region[TX2_BUF_LIST(i)];
		bus_dmamap_sync(b->tag, b->map, op);
	}
}

static int
tx2_program_verify(void *arg, const struct tx2_ring_iovas *map)
{
	struct tx2_softc *sc = arg;
	int error;

	if (tx2_program_guard(sc, TX2_RINGS_CTL) || map != &sc->lab.rings->iovas ||
	    storage.checks > 1 || sc->lab.rings->stores != TX2_STORAGE_ASSIGNED + storage.stores)
		return (EBUSY);
	if (storage.checks == 1) {
		if (!storage.handed || storage.returned || storage.stores != TX2_STORAGE_STORES ||
		    storage.readbacks != TX2_STORAGE_STORES || storage.narrow != TX2_RINGS_COUNT ||
		    tx2_storage_quiet(sc) || tx2_data_ack(sc))
			return (EIO);
		tx2_program_sync(sc, BUS_DMASYNC_POSTWRITE);
		storage.returned = true;
	} else if (storage.handed || storage.stores)
		return (EALREADY);
	error = tx2_storage_image(sc, map);
	if (error != 0)
		return (error);
	if (!storage.handed) {
		tx2_program_sync(sc, BUS_DMASYNC_PREWRITE);
		storage.handed = true;
	}
	storage.checks++;
	return (0);
}

/*
 * The SFOS 22.0.3 MR-3 octeon_drv.ko writes the low 32 bits of
 * OUT_CONTROL (cn93xx_setup_oq_regs at 0xfd69-0xfd8c). FreeBSD's
 * octep_setup_oq_regs_cn93_pf uses 64 bits. Preserve the observed upper
 * half and verify the full register before and after the narrower store.
 */
static int
tx2_program_write(void *arg, unsigned reg, uint64_t value)
{
	struct tx2_softc *sc = arg;
	struct tx2_storage_step step;
	const struct tx2_rings *r = sc->lab.rings;
	register_t flags;
	unsigned q;
	bool valid;

	if (storage.checks != 1 || !storage.handed || storage.returned ||
	    storage.stores != storage.readbacks || tx2_program_guard(sc, TX2_RINGS_CTL) ||
	    r->stores != TX2_STORAGE_ASSIGNED + storage.stores + 1 ||
	    !tx2_storage_step(storage.stores, reg, value, &r->iovas, &step))
		return (EINVAL);
	q = step.ring;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL) &&
	    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) == TX2_RINGS_ACK &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_EPVF_RING0)) == TX2_EPVF_PF &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_IN_ENABLE0)) == 0 &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_OUT_ENABLE0)) == 0 &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_IN_CONTROL0)) == step.in &&
	    bus_read_8(sc->bar0, tx2_rings_offset(q, TX2_OUT_CONTROL0)) == step.out &&
	    bus_read_8(sc->bar0, reg) == step.before;
	if (valid) {
		storage.stores++;
		if (step.width == 4) {
			storage.narrow++;
			bus_write_4(sc->bar0, reg, (uint32_t)value);
		} else
			bus_write_8(sc->bar0, reg, value);
		bus_barrier(sc->bar0, reg, 8, BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL) &&
		    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) == TX2_RINGS_ACK &&
		    bus_read_8(sc->bar0, reg) == step.after;
		if (valid)
			storage.readbacks++;
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_sysctl_program(SYSCTL_HANDLER_ARGS)
{
	static const struct tx2_rings_program_ops ops = {
		.io = { .guard = tx2_program_guard, .read = tx2_data_read, .write = tx2_program_write },
		.verify = tx2_program_verify
	};
	struct tx2_softc *sc = arg1;
	struct tx2_ring_iovas map;
	const struct tx2_arena *a;
	int error, value = 0;

	(void)arg2;
	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (pinned) {
		error = EALREADY;
		goto out;
	}
	if (sc->lab.dp != NULL || tx2_hold(sc, TX2_BUFFER_MAX) || tx2_storage_rpc(sc)) {
		error = storage.error = EBUSY;
		goto out;
	}
	a = sc->lab.arena;
	map.iq = a->region[TX2_BUF_IQ].iova;
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		map.oq[i] = a->region[TX2_BUF_LIST(i)].iova;
	pinned = true;
	error = tx2_rings_program(sc->lab.rings, &map, &ops, sc);
	storage.error = error;
	storage.failed_ring = sc->lab.rings->failed_ring;
	storage.complete = error == 0 && sc->lab.rings->phase == TX2_RINGS_PROGRAMMED;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_storage(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	int error;

	(void)oidp;
	(void)arg2;
	sb = sbuf_new_for_sysctl(NULL, NULL, 256, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "pinned=%d checks=%u lists=%u entries=%u handed=%d returned=%d "
	    "stores=%u readbacks=%u oq_control_32=%u complete=%d failed_ring=%u error=%d",
	    pinned, storage.checks, storage.checks ? TX2_RINGS_COUNT : 0,
	    storage.checks ? TX2_RINGS_COUNT * TX2_OQ_DESCS : 0, storage.handed, storage.returned,
	    storage.stores, storage.readbacks, storage.narrow, storage.complete, storage.failed_ring, storage.error);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_program_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "storage",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_storage,
	    "A", "Last stopped TX2 queue programming result") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "program",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_sysctl_program, "I", "Write 1 to program the stopped IQ0 and 16 output queues once") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_program_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_program_register, &pinned));
}

static moduledata_t tx2_program_module = { "octep_tx2_program", tx2_program_event, NULL };
DECLARE_MODULE(octep_tx2_program, tx2_program_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_program, 1);
MODULE_DEPEND(octep_tx2_program, pci, 1, 1, 1);
