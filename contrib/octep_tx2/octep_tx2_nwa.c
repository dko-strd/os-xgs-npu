/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 NetAgent discovery only. Keep the octep turn/acknowledge
 * discipline. The TX2 agent polls, so there is no doorbell or DMA.
 */
#include "tx2_companion.h"
#include "tx2_discover.h"
#include <sys/sbuf.h>

static struct tx2_discovery discovery;

static int
tx2_mb_read(void *arg, unsigned off, uint32_t *word)
{
	struct tx2_softc *sc = arg;
	uint64_t val;

	if (off >= TX2_MB_REPLY + TX2_NWA_INIT_BYTES ||
	    tx2_read(sc->page, 3, off, 4, &val) != 0)
		return (EIO);
	*word = val;
	return (0);
}

static int
tx2_mb_check(void *arg)
{
	struct tx2_softc *sc = arg;
	uint32_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (stopping || sc->lab.offer.trace.phase != TX2_SDP_ACK_SEEN ||
	    !sc->state.ready || sc->state.fw.cookie != TX2_MB_COOKIE ||
	    sc->state.fw.body != TX2_MB_BODY || tx2_stopped_pair(sc) ||
	    tx2_mb_read(sc, 0, &word) || word != TX2_MB_COOKIE ||
	    tx2_mb_read(sc, 4, &word) || word != TX2_MB_BODY)
		return (ENXIO);
	return (0);
}

/* No user-supplied offsets, lengths, commands, tags or values. */
static int
tx2_mb_post(void *arg, enum tx2_mb_action action)
{
	struct tx2_softc *sc = arg;
	unsigned off;
	uint32_t value, status, turn;
	register_t flags;
	bool valid;

	switch (action) {
	case TX2_MB_LENGTH:
		off = TX2_MB_REQ_LEN;
		value = 4;
		break;
	case TX2_MB_INIT:
		off = TX2_MB_BODY;
		value = 1;
		break;
	case TX2_MB_SEND:
		off = TX2_MB_TURN;
		value = 1;
		break;
	case TX2_MB_ACK:
		off = TX2_MB_TURN;
		value = 2;
		break;
	default:
		return (EINVAL);
	}
	if (tx2_mb_check(sc) || tx2_mb_read(sc, TX2_MB_STATUS, &status) ||
	    tx2_mb_read(sc, TX2_MB_TURN, &turn) ||
	    status != (action == TX2_MB_ACK) || turn != (action == TX2_MB_ACK))
		return (EBUSY);
	flags = intr_disable();
	bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
	    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
	valid = bus_read_8(sc->bar0, TX2_SCRATCH) == TX2_EXPECTED_SCRATCH;
	if (valid) {
		bus_space_write_4(X86_BUS_SPACE_MEM, sc->page[3].handle, off, value);
		bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
		    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_mb_wait(void *arg, uint32_t expected)
{
	struct tx2_softc *sc = arg;
	uint32_t status;
	sbintime_t until = sbinuptime() + (expected ? 30 * SBT_1S : SBT_1S);

	do {
		if (!tx2_ring_state(sc, TX2_CLAIM_CTL) ||
		    tx2_mb_read(sc, TX2_MB_STATUS, &status) || status > 1)
			return (EIO);
		if (status == expected) {
			bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
			    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
			return (0);
		}
		pause("tx2nwa", 1);
	} while (sbinuptime() < until);
	return (ETIMEDOUT);
}

static int
tx2_sysctl_discover(SYSCTL_HANDLER_ARGS)
{
	static const struct tx2_mb_ops ops = {
		.check = tx2_mb_check, .read = tx2_mb_read, .post = tx2_mb_post, .wait = tx2_mb_wait
	};
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	error = tx2_discover_once(&discovery, &ops, sc);
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_sysctl_inventory(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	const struct tx2_discovery *d = &discovery;
	const struct tx2_nwa_init *list = &d->list;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 512, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "cmd_len=%#x evt_off=%#x evt_len=%#x initial_turn=%u initial_status=%u "
	    "attempted=%d sent=%d received=%d length=%u ack=%d released=%d valid=%d",
	    d->command_bytes, d->event_offset, d->event_bytes, d->turn, d->status, d->attempted,
	    d->sent, d->received, d->length, d->acknowledged, d->released, d->valid);
	if (d->valid) {
		sbuf_printf(sb, "\nports=%u mux=%u version=%#x polling_bit=%u profile_match=%d",
		    list->count, list->mux_count, list->version, list->polling,
		    tx2_ports_check(list) == TX2_PORTS_OK);
		for (unsigned i = 0; i < list->count; i++) {
			const struct tx2_nwa_port *p = &list->ports[i];
			sbuf_printf(sb, "\nrecord=%u tag=0x%04x flags=%#x max_mtu=%u",
			    i, p->tag, p->flags, p->max_mtu);
		}
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_nwa_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "inventory",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_sysctl_inventory,
	    "A", "Cached NetAgent discovery, no physical assignment") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "discover",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_sysctl_discover, "I", "Write 1 once to query the NetAgent port list") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_nwa_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_nwa_register, &discovery.attempted));
}

static moduledata_t tx2_nwa_module = { "octep_tx2_nwa", tx2_nwa_event, NULL };
DECLARE_MODULE(octep_tx2_nwa, tx2_nwa_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_nwa, 1);
MODULE_DEPEND(octep_tx2_nwa, pci, 1, 1, 1);
