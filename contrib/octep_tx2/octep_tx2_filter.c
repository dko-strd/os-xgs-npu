/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Test Port1 multicast reception on the isolated peer. Adjust only
 * a single solicited-node group or the per-port multicast filter.
 * No general-purpose mailbox writes or change to the LIF or offload.
 */
#include "tx2_late.h"
#include "tx2_filter.h"
#include <sys/sbuf.h>

static struct tx2_filter filter;
static struct tx2_attr_set links;
static bool pinned;
static int last_result;

static int
tx2_filter_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_cycle *c;
	uint32_t msg[8];
	unsigned released;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	c = tx2_late_owner(sc);
	if (!c || !tx2_profile(sc)) {
		error = EBUSY;
		goto out;
	}
	error = tx2_filter_request(&filter, &sc->lab.ports->ports[8], arg2, msg);
	if (error)
		goto out;
	tx2_mb_packet = c->old.packet;
	error = tx2_late_guard(sc, c);
	if (error)
		goto out;
	pinned = true;
	released = filter.released;
	error = tx2_late_link(sc, c, &links);
	if (error == ENOLINK) {
		c->ready = false;
		goto out;
	}
	if (!error)
		error = tx2_filter_once(&filter, &sc->lab.ports->ports[8], arg2, &tx2_get_ops,
		    tx2_post_attr, sc);
	if (error != 0 && (error != EOPNOTSUPP || filter.error || !filter.last_rc ||
	    filter.released != released + 1 || filter.receipts != filter.released ||
	    filter.posted != filter.released))
		c->fault = true;
	else if (tx2_late_guard(sc, c)) {
		error = EIO;
		c->fault = true;
	}
out:
	last_result = error;
	tx2_mb_packet = 0;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_filter_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 512, req);
	if (!sb)
		return (ENOMEM);
	if (!sx_try_slock(&sc->lock)) {
		sbuf_delete(sb);
		return (EBUSY);
	}
	sbuf_printf(sb, "pinned=%d used=%#x accepted=%u requests=%u receipts=%u released=%u "
	    "length=%u marker=%#x rc=%u error=%d last=%d checks=%u up=%u speed=%u",
	    pinned, filter.used, filter.active, filter.posted, filter.receipts, filter.released,
	    filter.last_len, filter.last_ack, filter.last_rc, filter.error, last_result,
	    links.released, links.ports[0].state, links.ports[0].speed);
	if (sc->lab.ports != NULL && sc->lab.ports->count == 18) {
		for (unsigned i = 0; i < 18; i++) {
			const struct tx2_nwa_port *p = &sc->lab.ports->ports[i];

			if (p->tag == 0x8446 || p->tag == 2 || p->tag == 6)
				sbuf_printf(sb, "\ntag=%#x uc=%u mc=%u total=%u features=%#x config=%#x",
				    p->tag, p->unicast_limit, p->multicast_limit, p->mac_limit,
				    p->valid_features, p->config_features);
		}
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_filter_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "multicast",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_filter_status,
	    "A", "Cached Port1 filter transactions and capacity") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_join",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 1,
	    tx2_filter_step, "I", "Write 1 to request one solicited-node MAC at Port1") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_leave",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 2,
	    tx2_filter_step, "I", "Write 1 to remove only the test subscription") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_multicast",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 3,
	    tx2_filter_step, "I", "Write 1 to ask Port1 to admit multicast") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_restore",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 4,
	    tx2_filter_step, "I", "Write 1 to request the original Port1 multicast filter") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_filter_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_filter_register, &pinned));
}

static moduledata_t tx2_filter_module = { "octep_tx2_filter", tx2_filter_event, NULL };
DECLARE_MODULE(octep_tx2_filter, tx2_filter_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_filter, 1);
MODULE_DEPEND(octep_tx2_filter, pci, 1, 1, 1);
MODULE_DEPEND(octep_tx2_filter, octep_tx2_cycle, 1, 1, 1);
