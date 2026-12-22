/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Expand the acknowledged SDP PF claim and check each pair while
 * bus mastering is off and the AMD domain is still empty. A separate
 * operation assigns EPF8. No SR-IOV, queue setup, ACK clear or retry.
 */
#include "tx2_data.h"
#include <sys/sbuf.h>

static struct tx2_rings layout;
static unsigned last_reg;
static uint64_t last_word;
static int last_error;
static bool pinned;

static int
tx2_layout_guard(void *arg, uint64_t ctl)
{
	struct tx2_softc *sc = arg;

	if (sc->lab.arena != NULL || sc->lab.rings != &layout ||
	    tx2_data_guard(sc, ctl) || tx2_dma_check(sc->dev, sc->lab.tag))
		return (EBUSY);
	return (0);
}

static int
tx2_layout_read(void *arg, unsigned reg, uint64_t *value)
{
	int error;

	error = tx2_data_read(arg, reg, value);
	if (error == 0) {
		last_reg = reg;
		last_word = tx2_safe_value(reg, *value);
	}
	return (error);
}

static int
tx2_layout_write(void *arg, unsigned reg, uint64_t value)
{
	struct tx2_softc *sc = arg;
	uint64_t ctl, old;
	register_t flags;
	bool valid;

	if (!tx2_rings_mapping_write(reg, value))
		return (EINVAL);
	if (reg == TX2_PF_RING_CTL(2)) {
		if (layout.phase != TX2_RINGS_FRESH || layout.stores != 1)
			return (EINVAL);
		ctl = old = TX2_CLAIM_CTL;
	} else {
		if (layout.phase != TX2_RINGS_INSPECTED || layout.assigned >= TX2_RINGS_COUNT ||
		    reg != tx2_rings_offset(layout.assigned, TX2_EPVF_RING0))
			return (EINVAL);
		ctl = TX2_RINGS_CTL;
		old = 0;
	}
	if (tx2_layout_guard(sc, ctl) != 0)
		return (EBUSY);
	flags = intr_disable();
	valid = tx2_ring_state(sc, ctl) &&
	    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) == TX2_RINGS_ACK &&
	    bus_read_8(sc->bar0, reg) == old;
	if (valid) {
		bus_write_8(sc->bar0, reg, value);
		bus_barrier(sc->bar0, reg, 8, BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL) &&
		    bus_read_8(sc->bar0, reg) == value;
	}
	intr_restore(flags);
	if (!valid)
		return (EIO);
	sc->state.ring_ctl = TX2_RINGS_CTL;
	return (0);
}

static int
tx2_sysctl_layout_step(SYSCTL_HANDLER_ARGS)
{
	static const struct tx2_rings_ops ops = {
		.guard = tx2_layout_guard, .read = tx2_layout_read, .write = tx2_layout_write
	};
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (!tx2_profile(sc) || sc->lab.arena != NULL || sc->lab.rpc != NULL ||
	    (sc->lab.rings != NULL && sc->lab.rings != &layout)) {
		error = EBUSY;
		goto out;
	}
	if (layout.phase != (enum tx2_rings_phase)arg2) {
		error = EALREADY;
		goto out;
	}
	pinned = true;
	sc->lab.rings = &layout;
	switch (arg2) {
	case TX2_RINGS_FRESH:
		error = tx2_rings_expand(&layout, &sc->lab.offer.trace, &ops, sc);
		break;
	case TX2_RINGS_EXPANDED:
		error = tx2_rings_inspect(&layout, &ops, sc);
		break;
	case TX2_RINGS_INSPECTED:
		error = tx2_rings_assign(&layout, &ops, sc);
		break;
	default:
		error = EINVAL;
	}
	last_error = error;
	if (error != 0)
		layout.phase = TX2_RINGS_FAILED;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_layout(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 256, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "phase=%u pf_ctl=%#jx scanned=%u assigned=%u stores=%u error=%d",
	    layout.phase, (uintmax_t)sc->state.ring_ctl, layout.scanned, layout.assigned,
	    layout.stores, last_error);
	if (last_error)
		sbuf_printf(sb, " ring=%u reg=%#x last_reg=%#x last=%#jx", layout.failed_ring,
		    layout.failed_reg, last_reg, (uintmax_t)last_word);
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_layout_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "layout",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_layout,
	    "A", "Last TX2 ring layout result") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "expand",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, TX2_RINGS_FRESH,
	    tx2_sysctl_layout_step, "I", "Write 1 to expand the PF to 16 stopped pairs") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "inspect16",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, TX2_RINGS_EXPANDED,
	    tx2_sysctl_layout_step, "I", "Write 1 to check all 16 pairs without stores") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "assign",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, TX2_RINGS_INSPECTED,
	    tx2_sysctl_layout_step, "I", "Write 1 to assign 16 stopped pairs to EPF8") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_layout_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_layout_register, &pinned));
}

static moduledata_t tx2_layout_module = { "octep_tx2_layout", tx2_layout_event, NULL };
DECLARE_MODULE(octep_tx2_layout, tx2_layout_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_layout, 1);
MODULE_DEPEND(octep_tx2_layout, pci, 1, 1, 1);
