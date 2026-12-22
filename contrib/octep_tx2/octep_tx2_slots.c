/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Read back the first five completed RPC descriptors on the same
 * stopped PF. Never expose a bus address or access the distributor.
 * No request, DMA operation, descriptor change or counter reset.
 */
#include "tx2_late.h"
#include <sys/sbuf.h>

static struct {
	unsigned reads, mapped, flags, empty, lengths, stable;
	unsigned length[TX2_RPC_DESC_COUNT];
	int error;
} sample;
static bool pinned;

static int
tx2_slot_image(struct tx2_softc *sc)
{
	static const unsigned expected[] = { TX2_LIF_PLATFORM_BYTES, TX2_LIF_ENTRY_BYTES,
	    0, TX2_LIF_ENTRY_BYTES, 0 };
	struct tx2_cycle *c = tx2_late_owner(sc);
	struct tx2_transport *t = sc->lab.transport;
	uint64_t addr, meta, prev[TX2_RPC_DESC_COUNT][2];

	memset(&sample, 0, sizeof(sample));
	if (!c || !t)
		return (EBUSY);
	tx2_mb_packet = c->old.packet;
	for (unsigned pass = 0; pass < 2; pass++) {
		if (tx2_late_guard(sc, c))
			return (EBUSY);
		for (unsigned i = 0; i < TX2_RPC_DESC_COUNT; i++) {
			unsigned off = i * TX2_RPC_DESC_BYTES;

			if (tx2_read(t->page, 2, off, 8, &addr) ||
			    tx2_read(t->page, 2, off + 8, 8, &meta))
				return (EIO);
			sample.reads++;
			if (pass) {
				if (prev[i][0] == addr && prev[i][1] == meta)
					sample.stable |= 1U << i;
				continue;
			}
			prev[i][0] = addr;
			prev[i][1] = meta;
			if (!addr && !meta)
				sample.empty |= 1U << i;
			if (addr == t->rpc.iova)
				sample.mapped |= 1U << i;
			if ((meta >> 16) == 2)
				sample.flags |= 1U << i;
			sample.length[i] = meta & 0xffff;
			if (i < nitems(expected) && sample.length[i] == expected[i])
				sample.lengths |= 1U << i;
		}
	}
	if (tx2_late_guard(sc, c) || sample.stable != 0xff || sample.mapped != 0x1f ||
	    sample.flags != 0x1f || sample.empty != 0xe0 || sample.lengths != 0x1f)
		return (EPROTO);
	return (0);
}

static int
tx2_slots_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	error = sample.error = tx2_slot_image(sc);
	tx2_mb_packet = 0;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_slots_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	char line[256];
	int error;

	if (!sx_try_slock(&sc->lock))
		return (EBUSY);
	snprintf(line, sizeof(line), "reads=%u mapped=%#x flags=%#x empty=%#x lengths=%#x "
	    "stable=%#x len=%u,%u,%u,%u,%u error=%d", sample.reads, sample.mapped,
	    sample.flags, sample.empty, sample.lengths, sample.stable, sample.length[0],
	    sample.length[1], sample.length[2], sample.length[3], sample.length[4], sample.error);
	sx_sunlock(&sc->lock);
	error = sysctl_handle_string(oidp, line, sizeof(line), req);
	return (error);
}

static int
tx2_slots_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "lo_image",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_slots_status,
	    "A", "Last checked RPC descriptor lengths and masks") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "lo_inspect",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_slots_step, "I", "Write 1 to read the stopped RPC descriptor ring twice") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_slots_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_slots_register, &pinned));
}

static moduledata_t tx2_slots_module = { "octep_tx2_slots", tx2_slots_event, NULL };
DECLARE_MODULE(octep_tx2_slots, tx2_slots_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_slots, 1);
MODULE_DEPEND(octep_tx2_slots, pci, 1, 1, 1);
MODULE_DEPEND(octep_tx2_slots, octep_tx2_cycle, 1, 1, 1);
