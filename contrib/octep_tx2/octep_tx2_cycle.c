/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Bounded, polled native Ethernet on a measured, isolated Port1.
 * Keep the original PF, completed trial and all allocations pinned.
 * An operator must check the global multicast state before each run.
 */
#include "tx2_service_loop.h"
#include <sys/sbuf.h>

#define TX2_CYCLE_SECONDS 180

static struct tx2_cycle window;
static bool pinned;

static int
tx2_cycle_go(struct tx2_softc *sc, struct tx2_cycle *c)
{
	struct tx2_native_status status;
	struct tx2_datapath *dp = &c->dp;
	sbintime_t wait;
	int error;

	if (!c->ready || c->attached || c->fault || sbinuptime() >= c->expires ||
	    sc->lab.dp != (c->runs ? dp : c->trial) ||
	    sc->lab.backend != &c->trial->backend || tx2_engine_guard(sc, false) ||
	    tx2_data_pkt(sc, c->old.packet))
		return (EPERM);
	c->ready = false;
	pinned = true;
	atomic_store_rel_int(&c->progress, 1);
	atomic_store_rel_int(&c->halt, 0);
	atomic_store_rel_int(&c->active, 1);
	atomic_store_rel_int(&c->rx, 0);
	atomic_store_rel_int(&c->tx, 0);
	c->clears = c->posts = c->completions = c->skipped = 0;
	c->in4 = c->in6 = c->arp = c->out4 = c->out6 = c->outarp = 0;
	c->iq_enabled = c->changed = false;
	c->error = c->stop = c->backend = 0;
	memset(dp, 0, sizeof(*dp));
	sc->lab.dp = dp;
	dp->rx.master_off = true;
	dp->rx.attempted = true;
	c->runs++;
	c->until = sbinuptime() + TX2_CYCLE_SECONDS * SBT_1S;
	error = tx2_native_attach(&c->port, tx2_cycle_port(c), sc->lab.rpc->entry.mac);
	c->attached = c->port.state != NULL;
	if (error)
		goto finish;
	error = tx2_native_enable(&c->port, c->until + SBT_1S);
	if (error)
		goto finish;
	wait = sbinuptime() + 15 * SBT_1S;
	for (;;) {
		if (sbinuptime() >= wait || atomic_load_acq_int(&c->halt)) {
			error = ETIMEDOUT;
			goto finish;
		}
		tx2_native_status(&c->port, &status);
		if (status.enabled && status.admin)
			break;
		pause("tx2up", MAX(1, hz / 100));
	}
	if ((error = tx2_cycle_prepare(sc, c, tx2_cycle_port(c), false)) == 0 &&
	    (error = tx2_cycle_arm(sc, c)) == 0)
		error = tx2_cycle_service(sc, c, tx2_cycle_port(c), sc->lab.rpc->entry.mac,
		    sc->lab.link->scan.sample[1].ports[0].speed);
finish:
	c->error = error;
	c->stop = tx2_cycle_stop(sc, c);
	if (c->attached)
		c->backend = tx2_native_stop(&c->port);
	if (c->stop || c->backend)
		error = EIO;
	if (!error) {
		dp->rx.complete = true;
		c->old = c->next;
	} else if (c->changed || c->stop || c->backend)
		c->fault = true;
	atomic_store_rel_int(&c->active, 0);
	return (error);
}

static int
tx2_cycle_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_cycle *c = &window;
	int value = 0, error;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	if (arg2 == 3) {
		if (!atomic_load_acq_int(&c->active))
			return (ENOENT);
		atomic_store_rel_int(&c->halt, 1);
		return (0);
	}
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	if (stopping || sc->stopping || c->fault || c->active)
		error = EBUSY;
	else if (arg2 == 1)
		error = c->error = tx2_cycle_inspect(sc, c);
	else if (arg2 == 2)
		error = tx2_cycle_go(sc, c);
	else if (arg2 == 4 && c->attached && !c->stop && !c->backend &&
	    tx2_lab_pci(sc) && sc->lab.dp == &c->dp) {
		error = tx2_native_detach(&c->port);
		if (!error)
			c->attached = false;
	} else
		error = EINVAL;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_cycle_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_cycle *c = &window;
	const struct tx2_datapath *dp = &c->dp;
	const struct tx2_run *r = &dp->rx;
	const struct tx2_rest_memory *m = &c->memory;
	struct tx2_native_status b;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 1024, req);
	if (sb == NULL)
		return (ENOMEM);
	sbuf_printf(sb, "active=%u phase=%u rx=%u tx=%u", atomic_load_acq_int(&c->active),
	    atomic_load_acq_int(&c->progress), atomic_load_acq_int(&c->rx), atomic_load_acq_int(&c->tx));
	if (sx_try_slock(&sc->lock)) {
		tx2_native_status(&c->port, &b);
		sbuf_printf(sb, " ready=%d runs=%u checks=%u error=%d stop=%d backend=%d "
		    "fault=%d attached=%d complete=%d prior_rx=%u prior_arp=%u prior_ip4=%u "
		    "prior_ip6=%u prior_q=%u len=%u tag=%d header=%d port_dis=%#x",
		    c->ready, c->runs, c->checks, c->error, c->stop, c->backend,
		    c->fault, c->attached, r->complete, m->packets, m->arp, m->ip4,
		    m->ip6, m->last_q, m->last_len, m->last_tag_ok, m->last_header_ok, c->old.disabled);
		sbuf_printf(sb, " clears=%u resets=%u enabled=%u credited=%u polls=%u "
		    "in4=%u in6=%u arp=%u out4=%u out6=%u outarp=%u skipped=%u dropped=%ju "
		    "posts=%u completions=%u pkt=%#jx stopped=%u idle=%d master_off=%d "
		    "drained=%d synced=%d last_reg=%#x value=%#jx",
		    c->clears, r->resets, r->enabled, r->credited, dp->duplex.polls,
		    c->in4, c->in6, c->arp, c->out4, c->out6, c->outarp, c->skipped,
		    (uintmax_t)b.dropped, c->posts, c->completions, (uintmax_t)c->old.packet,
		    r->stopped, r->idle, c->runs ? (int)r->master_off : -1,
		    r->drained, r->synced, dp->failed_reg,
		    (uintmax_t)dp->last_word);
		for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
			if (c->old.count[i] || dp->duplex.received[i])
				sbuf_printf(sb, " oq%u=%u/%u/%u", i, dp->duplex.received[i],
				    dp->duplex.consumed[i], c->old.count[i]);
		if (dp->observed)
			sbuf_printf(sb, " last_q=%u len=%u tag=%d response=%d magic=%d sa_zero=%d",
			    dp->q, be64dec(dp->slot) < 4096 ? (unsigned)be64dec(dp->slot) : 0,
			    be16dec(dp->slot + 16) == 0x8446,
			    (le64dec(dp->slot + 8) & ~(3ULL << 18)) == (0x8003ULL << 48),
			    be32dec(dp->slot + 18) == 0xa29943b4, !be16dec(dp->slot + 34));
		sx_sunlock(&sc->lock);
	}
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_cycle_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "packets",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_cycle_status,
	    "A", "Bounded Port1 activity and last shutdown") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_audit",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 1,
	    tx2_cycle_step, "I", "Write 1 to attest isolated peer, global idle and drop state and check the stopped image") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_window",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 2,
	    tx2_cycle_step, "I", "Write 1 to run native Ethernet on isolated Port1 for at most 180 seconds") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_halt",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 3,
	    tx2_cycle_step, "I", "Write 1 to end the current Port1 window early") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_release",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 4,
	    tx2_cycle_step, "I", "Write 1 to detach only the stopped native interface") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_cycle_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_cycle_register, &pinned));
}

static moduledata_t tx2_cycle_module = { "octep_tx2_cycle", tx2_cycle_event, NULL };
DECLARE_MODULE(octep_tx2_cycle, tx2_cycle_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_cycle, 1);
MODULE_DEPEND(octep_tx2_cycle, pci, 1, 1, 1);
