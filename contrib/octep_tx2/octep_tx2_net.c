/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 native Ethernet on a measured jack. No interface is
 * created while loading. This remains an isolated lab driver.
 */
#include "tx2_session.h"
#include <sys/sbuf.h>

static struct tx2_session session;
static bool pinned;

enum tx2_net_step { NET_CHECK, NET_LEARN, NET_RUN, NET_GO, NET_HALT, NET_RELEASE };

static int
tx2_net_release(struct tx2_softc *sc, struct tx2_session *s)
{
	struct tx2_cycle *c = &s->c;
	int error;

	if (sc != parent || stopping || sc->stopping || !s->owner || !c->attached || c->active ||
	    c->fault || c->stop || c->backend || sc->lab.dp != &c->dp || !tx2_lab_pci(sc) ||
	    !c->dp.rx.master_off || c->dp.rx_handed || c->dp.tx_handed)
		return (EBUSY);
	error = tx2_native_detach(&c->port);
	if (!error) {
		c->attached = false;
		sc->lab.dp = &s->owner->parked;
	}
	return (error);
}

static int
tx2_net_action(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_session *s = &session;
	struct tx2_fabric *f;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || req->newptr == NULL)
		return (error);
	if (value < 1 || value > TX2_FRAME_PORTS || (arg2 >= NET_GO && value != 1))
		return (EINVAL);
	if (arg2 == NET_GO || arg2 == NET_HALT) {
		if (!atomic_load_acq_int(&s->c.active))
			return (ENOENT);
		if (arg2 == NET_GO) {
			if (atomic_load_acq_int(&s->c.progress) != 1)
				return (EBUSY);
			atomic_store_rel_int(&s->go, 1);
		} else
			atomic_store_rel_int(&s->c.halt, 1);
		return (0);
	}
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	if (arg2 == NET_RELEASE)
		error = tx2_net_release(sc, s);
	else if ((f = tx2_fabric_owner(sc)) == NULL)
		error = EBUSY;
	else {
		tx2_mb_packet = f->old.packet;
		tx2_active_lane = &f->lane;
		if (arg2 == NET_CHECK)
			error = tx2_session_check(sc, s, f, value);
		else if (arg2 == NET_LEARN || arg2 == NET_RUN) {
			if (s->owner != f || !s->c.ready || s->jack != value)
				error = EPERM;
			else {
				pinned = true;
				error = tx2_session_run(sc, s, f, value, arg2 == NET_LEARN);
			}
		} else
			error = EINVAL;
		tx2_mb_packet = 0;
		tx2_active_lane = NULL;
	}
	s->last_error = error;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_net_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_session *s = &session;
	struct tx2_cycle *c = &s->c;
	struct tx2_datapath *dp = &c->dp;
	struct tx2_run *r = &dp->rx;
	struct tx2_native_status b;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 1024, req);
	if (!sb)
		return (ENOMEM);
	sbuf_printf(sb, "Marvell OCTEON TX2 CN9265 active=%u phase=%u rx=%u tx=%u",
	    atomic_load_acq_int(&c->active), atomic_load_acq_int(&c->progress),
	    atomic_load_acq_int(&c->rx), atomic_load_acq_int(&c->tx));
	if (sx_try_slock(&sc->lock)) {
		tx2_native_status(&c->port, &b);
		sbuf_printf(sb, " jack=%u speed=%u frame_max=%u ready=%d error=%d run_error=%d stop=%d "
		    "backend=%d attached=%d fault=%d measured=%#x witnesses=%u runs=%u/%u",
		    s->jack, s->speed, TX2_FRAME_MAX, c->ready, s->last_error, c->error, c->stop,
		    c->backend, c->attached, c->fault, s->ingress.verified, s->ingress.measurements,
		    c->runs, s->attempts);
		sbuf_printf(sb, "\narp=%u in4=%u in6=%u outarp=%u out4=%u out6=%u skipped=%u dropped=%ju "
		    "slots=%u posts=%u completions=%u pkt=%#jx stopped=%u idle=%d master_off=%d "
		    "drained=%d synced=%d last_reg=%#x value=%#jx",
		    c->arp, c->in4, c->in6, c->outarp, c->out4, c->out6, c->skipped,
		    (uintmax_t)b.dropped, s->after.packets, c->posts, c->completions,
		    (uintmax_t)c->next.packet, r->stopped, r->idle, r->master_off, r->drained,
		    r->synced, dp->failed_reg, (uintmax_t)dp->last_word);
		/* A final EAGAIN from tx2_stream_copy can overwrite an earlier observation. */
		if (dp->observed && s->slot_jack && s->slot_jack <= TX2_FRAME_PORTS &&
		    be64dec(dp->slot) && !memcmp(dp->slot, dp->other, sizeof(dp->slot)))
			sbuf_printf(sb, "\nlast_q=%u len=%u tag_ok=%d header_ok=%d source_ok=%d tagged=%d "
			    "slot_jack=%u",
			    dp->q, be64dec(dp->slot) < 4096 ? (unsigned)be64dec(dp->slot) : 0,
			    be16dec(dp->slot + 16) == tx2_ports_hypothesis[s->slot_jack - 1],
			    (le64dec(dp->slot + 8) & ~(3ULL << 18)) == (0x8003ULL << 48),
			    !memcmp(dp->slot + TX2_FRAME_RX_PREFIX + 6, c->trial->duplex.evidence.peer_mac, 6),
			    tx2_frame_tag_bytes(dp->slot + TX2_FRAME_RX_PREFIX) != 0, s->slot_jack);
		for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
			if (c->next.count[i] || dp->duplex.received[i])
				sbuf_printf(sb, " oq%u=%u/%u/%u", i, dp->duplex.received[i],
				    dp->duplex.consumed[i], c->next.count[i]);
		sx_sunlock(&sc->lock);
	}
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_net_register(struct tx2_softc *sc)
{
	static const struct {
		const char *name, *desc;
	} actions[] = {
		[NET_CHECK] = { "net_check", "Attest the isolated jack and target idle and drop state" },
		[NET_LEARN] = { "net_learn", "Measure three isolated ARP arrivals on the selected jack" },
		[NET_RUN] = { "net_run", "Attach measured jack for a bounded 240 second session" },
		[NET_GO] = { "net_go", "Write 1 after static VLAN setup and admin up" },
		[NET_HALT] = { "net_halt", "Write 1 to end the session early" },
		[NET_RELEASE] = { "net_release", "Write 1 to detach a stopped port with no VLAN children" }
	};
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "net_status",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_net_status,
	    "A", "Last TX2 Ethernet session") == NULL)
		return (ENOMEM);
	for (unsigned i = 0; i < nitems(actions); i++)
		if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, actions[i].name,
		    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, i,
		    tx2_net_action, "I", actions[i].desc) == NULL)
			return (ENOMEM);
	return (0);
}

static int
tx2_net_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_net_register, &pinned));
}

static moduledata_t tx2_net_module = { "octep_tx2_net", tx2_net_event, NULL };
DECLARE_MODULE(octep_tx2_net, tx2_net_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_net, 1);
MODULE_DEPEND(octep_tx2_net, pci, 1, 1, 1);
MODULE_DEPEND(octep_tx2_net, octep_tx2_fabric, 1, 1, 1);
