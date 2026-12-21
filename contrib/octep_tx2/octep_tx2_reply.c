/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * One explicit reply to the offer captured by the active lab PF.
 * The endpoint may start its own network services on receipt. Use only
 * with the front panel disconnected. No counter clear, PF reassignment,
 * host VF or queue setup. Never retry a lost acknowledgement.
 */
#include "tx2_companion.h"
#include "tx2_reply.h"

static struct tx2_softc *parent;
static struct sysctl_ctx_list ctx;
static struct tx2_reply reply;
static bool stopping;

static int
tx2_reply_preflight(void *arg)
{
	struct tx2_softc *sc = arg;
	struct tx2_firmware *fw = &sc->state.fw;
	int error;

	error = tx2_companion_scan(sc);
	if (error != 0)
		return (error);
	if (fw->map[3] != 152 || fw->host != 0 || fw->target != 1 ||
	    fw->cookie != 0 || fw->body != 0)
		return (EPROTO);
	return (0);
}

static int
tx2_reply_send(void *arg)
{
	struct tx2_softc *sc = arg;
	register_t flags;

	flags = intr_disable();
	if (!tx2_ring_state(sc, TX2_CLAIM_CTL) ||
	    bus_read_8(sc->bar0, TX2_IN_PKT_CNT0) != TX2_SDP_OFFER) {
		intr_restore(flags);
		return (EBUSY);
	}
	bus_write_8(sc->bar0, TX2_IN_PKT_CNT0, TX2_SDP_REQUEST);
	bus_barrier(sc->bar0, TX2_IN_PKT_CNT0, 8, BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
	intr_restore(flags);
	return (0);
}

static int
tx2_reply_sample(void *arg, uint64_t *word)
{
	struct tx2_softc *sc = arg;

	if (sc->stopping || !tx2_lab_pci(sc))
		return (EIO);
	return (tx2_read_ring0(sc, TX2_IN_PKT_CNT0, word));
}

static int
tx2_reply_verify(void *arg)
{
	return (tx2_stopped_pair(arg));
}

static void
tx2_reply_wait(void)
{
	pause("tx2sdp", MAX(hz / 10, 1));
}

static int
tx2_reply_control(SYSCTL_HANDLER_ARGS)
{
	static const struct tx2_reply_ops ops = {
		.preflight = tx2_reply_preflight, .send = tx2_reply_send,
		.sample = tx2_reply_sample, .verify = tx2_reply_verify, .wait = tx2_reply_wait
	};
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (stopping || sc->stopping)
		error = EBUSY;
	else if (arg2 != 0)
		error = reply.ack ? tx2_companion_scan(sc) : EBUSY;
	else {
		error = tx2_reply_once(&sc->lab.offer, &reply, &ops, sc);
		/* A pre-reply snapshot cannot describe a newly started target. */
		if (reply.attempted && error != EALREADY)
			sc->state.ready = 0;
	}
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_reply_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	char buf[128];

	sx_slock(&sc->lock);
	snprintf(buf, sizeof(buf), "attempted=%d polls=%u last=%#jx ack=%d",
	    reply.attempted, reply.polls, (uintmax_t)reply.last, reply.ack);
	sx_sunlock(&sc->lock);
	return (sysctl_handle_string(oidp, buf, sizeof(buf), req));
}

static int
tx2_reply_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));
	const int flags = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE;

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "sdp",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_reply_status,
	    "A", "Last SDP request result") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "snapshot", flags, sc, 1, tx2_reply_control,
	    "I", "Write 1 after ACK to refresh the guarded facility snapshot") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "reply", flags, sc, 0, tx2_reply_control,
	    "I", "Write 1 once to request the XGS 4500r1 SDP profile") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_reply_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		bus_topo_lock();
		parent = tx2_claimed_pf();
		bus_topo_unlock();
		if (parent == NULL)
			return (ENXIO);
		error = tx2_reply_register(parent);
		if (error == 0)
			return (0);
		break;
	case MOD_UNLOAD:
	case MOD_QUIESCE:
		if (parent == NULL)
			return (0);
		sx_xlock(&parent->lock);
		if (reply.attempted) {
			sx_xunlock(&parent->lock);
			return (EBUSY);
		}
		if (event == MOD_QUIESCE) {
			sx_xunlock(&parent->lock);
			return (0);
		}
		stopping = true;
		sx_xunlock(&parent->lock);
		error = 0;
		break;
	case MOD_SHUTDOWN:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
	if (sysctl_ctx_free(&ctx) != 0)
		return (EBUSY);
	bus_topo_lock();
	device_unbusy(parent->dev);
	bus_topo_unlock();
	parent = NULL;
	return (error);
}

static moduledata_t tx2_reply_module = { "octep_tx2_reply", tx2_reply_event, NULL };
DECLARE_MODULE(octep_tx2_reply, tx2_reply_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_reply, 1);
MODULE_DEPEND(octep_tx2_reply, pci, 1, 1, 1);
