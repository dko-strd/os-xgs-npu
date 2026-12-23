/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Measured Ethernet jacks with polled NetAgent state and shared rings.
 * Only for a direct, isolated peer on the measured XGS 4500r1 boot.
 * Loading and reading status do not start a session.
 */
#include "tx2_lan.h"
#include "tx2_empty_io.h"
#include <sys/sbuf.h>

static struct tx2_lan lan;
static struct tx2_empty empty;
static bool pinned;

static inline bool
tx2_lan_cancelled(struct tx2_cycle *c)
{
	/* The sx owner admits one credit batch or one TX at a time. Finish
	 * that ticket before honoring a graceful halt. Deadline, hardware
	 * guards and the independent cycle halt still apply at the store.
	 */
	return (c != &lan.run.hw.c ||
	    (!lan.submitting && atomic_load_acq_int(&lan.halt) == lan.attempts));
}

enum tx2_lan_step {
	LAN_CHECK, LAN_PROVE, LAN_RUN, LAN_MULTI, LAN_KEEP, LAN_JOIN, LAN_LEAVE,
	LAN_GO, LAN_HALT, LAN_PARK, LAN_EMPTY_CHECK, LAN_EMPTY_ACK, LAN_RELEASE
};

/* Prevent other pinned companions from treating a suspended panel as a
 * free PF. The reset context is private, incomplete and has no fabric
 * signature. Borrow the original parked record only under the PF sx.
 */
static struct tx2_fabric *
tx2_lan_owner(struct tx2_softc *sc, struct tx2_lan *s, enum tx2_lan_step op)
{
	struct tx2_fabric *f = s->reserved;
	struct tx2_keep_view v;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (!f)
		return (tx2_fabric_owner(sc));
	if (sc->lab.dp != &s->reset.dp || s->active || s->held || s->run.hw.c.attached ||
	    s->run.hw.c.fault || !s->proven || !s->keep ||
	    (op != LAN_CHECK && op != LAN_KEEP && op != LAN_RELEASE &&
	    op != LAN_EMPTY_CHECK && op != LAN_EMPTY_ACK))
		return (NULL);
	sc->lab.dp = &f->parked;
	if (tx2_fabric_owner(sc) != f)
		return (NULL);
	v = tx2_lan_view(sc, f, s->attempts);
	return (tx2_keep_same(&s->saved, &v, s->mask, op == LAN_RELEASE) ? f : NULL);
}

static int
tx2_lan_releasable(void *arg, unsigned j)
{
	struct tx2_lan *s = arg;

	return (tx2_native_releaseable(&s->other[j]));
}

static int
tx2_lan_detach(void *arg, unsigned j)
{
	struct tx2_lan *s = arg;
	struct tx2_native *b = &s->other[j];
	int error;

	if ((error = tx2_native_stop(b)) || (error = tx2_native_releaseable(b)) ||
	    (error = tx2_native_detach(b)))
		return (error);
	s->mask &= ~(1U << j);
	return (0);
}

static int
tx2_lan_release(struct tx2_softc *sc, struct tx2_lan *s, struct tx2_fabric *f, unsigned session)
{
	static const struct tx2_keep_ops ops = {
		.check = tx2_lan_releasable, .detach = tx2_lan_detach
	};
	int error;

	if (f != s->reserved || session != s->attempts)
		return (ESTALE);
	s->run.hw.c.ready = false;
	if (tx2_fabric_quiet(sc, f))
		return (EBUSY);
	if ((error = tx2_keep_release(&s->saved, session, &ops, s)))
		return (error);
	if (s->mask || s->saved.remaining || tx2_fabric_quiet(sc, f)) {
		f->fault = s->run.hw.c.fault = true;
		return (EIO);
	}
	s->saved = (struct tx2_keep){ 0 };
	s->reserved = NULL;
	s->keep = false;
	tx2_lan_progress(s, 6);
	return (0);
}

static int
tx2_lan_action(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_lan *s = &lan;
	struct tx2_fabric *f;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || req->newptr == NULL)
		return (error);
	if (arg2 != LAN_CHECK && (value <= 0 || (arg2 <= LAN_LEAVE && value > TX2_FRAME_PORTS)))
		return (EINVAL);
	if (arg2 == LAN_GO || arg2 == LAN_HALT) {
		volatile unsigned *flag = arg2 == LAN_GO ? &s->go : &s->halt;
		unsigned before = atomic_load_acq_int(flag);

		if ((unsigned)value != atomic_load_acq_int(&s->active))
			return (ESTALE);
		if (arg2 == LAN_GO && atomic_load_acq_int(&s->phase) != 1)
			return (EBUSY);
		if (before >= (unsigned)value || !atomic_cmpset_int(flag, before, value))
			return (EALREADY);
		return (0);
	}
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	/* Invalidate a previous check even if the new selection is invalid
	 * or another companion now owns the PF.
	 */
	if (arg2 == LAN_CHECK)
		s->run.hw.c.ready = false;
	if (arg2 == LAN_CHECK && (value <= 0 || value > TX2_FRAME_PORTS))
		error = EINVAL;
	else if (sc != parent || stopping || sc->stopping || tx2_polling || tx2_current)
		error = EBUSY;
	else if (arg2 == LAN_PARK) {
		struct tx2_cycle *c = &s->run.hw.c;

		if ((unsigned)value != s->attempts || !s->held || !s->run.fabric)
			error = ESTALE;
		else {
			tx2_active_lane = &s->run.fabric->lane;
			tx2_mb_packet = c->changed ? c->next.packet : c->old.packet;
			error = tx2_lan_park(sc, s);
			if (s->run.fabric->fault)
				c->fault = true;
		}
	} else if ((f = tx2_lan_owner(sc, s, arg2)) == NULL)
		error = EBUSY;
	else {
		tx2_mb_packet = f->old.packet;
		tx2_active_lane = &f->lane;
		if (arg2 == LAN_EMPTY_CHECK || arg2 == LAN_EMPTY_ACK) {
			if (s->active || (s->mask && !s->reserved) || s->held || s->run.hw.c.attached ||
			    s->run.hw.c.fault || s->run.hw.c.ready || value > TX2_EMPTY_RINGS)
				error = EBUSY;
			else {
				pinned = true;
				error = tx2_empty_action(sc, f, &empty, arg2 == LAN_EMPTY_ACK, value);
			}
		} else if (arg2 == LAN_RELEASE)
			error = tx2_lan_release(sc, s, f, value);
		else if (arg2 == LAN_CHECK)
			error = tx2_lan_check(sc, s, f, value);
		else if (arg2 == LAN_PROVE || arg2 == LAN_RUN || arg2 == LAN_MULTI || arg2 == LAN_KEEP) {
			pinned = true;
			error = tx2_lan_run(sc, s, f, value, arg2 == LAN_PROVE,
			    arg2 == LAN_MULTI || arg2 == LAN_KEEP, arg2 == LAN_KEEP);
		} else if (arg2 == LAN_JOIN || arg2 == LAN_LEAVE) {
			pinned = true;
			error = tx2_lan_group(sc, s, f, value,
			    arg2 == LAN_JOIN ? TX2_FILTER_JOIN : TX2_FILTER_LEAVE);
		} else
			error = EINVAL;
	}
	if (s->reserved) {
		if (s->reserved->fault)
			s->run.hw.c.fault = true;
		if (sc->lab.dp == &s->reserved->parked)
			sc->lab.dp = &s->reset.dp;
	}
	s->last_error = error;
	tx2_active_lane = NULL;
	tx2_mb_packet = 0;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_lan_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_lan *s = &lan;
	struct tx2_running *r = &s->run;
	struct tx2_refill *h = &r->hw;
	struct tx2_cycle *c = &h->c;
	struct tx2_run *rx = &c->dp.rx;
	struct tx2_carrier *m = &r->monitor;
	struct tx2_links *links = &r->panel.links;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 1536, req);
	if (!sb)
		return (ENOMEM);
	sbuf_printf(sb, "Marvell OCTEON TX2 CN9265 active=%u phase=%u speed=%u scans=%u "
	    "rx=%u tx=%u returned=%u selected=%#x admin=%#x carrier=%#x",
	    atomic_load_acq_int(&s->active), atomic_load_acq_int(&s->phase),
	    atomic_load_acq_int(&s->speed), atomic_load_acq_int(&s->scans),
	    atomic_load_acq_int(&s->rx), atomic_load_acq_int(&s->tx),
	    atomic_load_acq_int(&s->returned), atomic_load_acq_int(&s->selected),
	    atomic_load_acq_int(&s->admin), atomic_load_acq_int(&s->carrier));
	if (sx_try_slock(&sc->lock)) {
		const struct tx2_nwa_port *caps = tx2_lan_caps(sc->lab.ports, r->target.jack);
		const struct tx2_attr_set *a = links->target.selected ? &links->sample : &m->sample;

		sbuf_printf(sb, "\njack=%u session=%ju held=%d attached=%d others=%#x ready=%d proven=%d "
		    "windows=%u error=%d run_error=%d stop=%d backend=%d fault=%d",
		    r->target.jack, (uintmax_t)r->target.session, s->held, c->attached, s->mask,
		    c->ready, s->proven, s->windows, s->last_error, c->error, c->stop, c->backend, c->fault);
		if (s->keep)
			sbuf_printf(sb, "\nkeep=1 reserved=%#x parked_session=%u releasing=%d",
			    s->saved.remaining, s->saved.session, s->saved.releasing);
		if (empty.epoch.windows)
			sbuf_printf(sb, "\nempty_window=%u mask=%#x prepared=%d attempted=%#x cleared=%#x failed=%d",
			    empty.epoch.windows, empty.mask, empty.ready, empty.attempted, empty.cleared,
			    empty.failed);
		if (caps) {
			const struct tx2_filter *g = &s->group[r->target.jack - 1];

			sbuf_printf(sb, "\nmc=%u/%u group=%u used=%#x set=%u/%u/%u len=%u ack=%#x rc=%u",
			    caps->multicast_limit, caps->mac_limit, g->active, g->used, g->posted,
			    g->receipts, g->released, g->last_len, g->last_ack, g->last_rc);
		}
		sbuf_printf(sb, "\ngets=%ju max_us=%u changes=%u revoked=%u carrier_error=%d last=%u "
		    "requests=%u/%u/%u step=%u ring=%u q=%u slot=%u retries=%u",
		    (uintmax_t)(links->target.selected ? links->calls : m->calls),
		    r->max_us, r->changes, r->revoked, links->target.selected ? links->error : m->error,
		    a->last_attr, a->requests, a->receipts, a->released,
		    h->step, h->ring.phase, h->last_q, h->last_slot, c->dp.retries);
		if (links->target.selected)
			sbuf_printf(sb, " discarded=%ju", (uintmax_t)links->discarded);
		sbuf_printf(sb, "\nframes=%u skipped=%u dropped=%ju in=%u/%u/%u out=%u/%u/%u grants=%u "
		    "high=%u wraps=%u late=%u posts=%u completions=%u pkt=%#jx",
		    h->copies, c->skipped, (uintmax_t)r->panel.dropped, c->arp, c->in4, c->in6,
		    c->outarp, c->out4, c->out6, h->grants, h->high, h->wraps, h->late,
		    c->posts, c->completions, (uintmax_t)c->next.packet);
		sbuf_printf(sb, " rejected=%ju", (uintmax_t)r->panel.rejected);
		if (links->target.selected) {
			sbuf_printf(sb, "\nrx/enqueued/dropped");
			for (unsigned j = 0; j < TX2_FRAME_PORTS; j++) {
				const struct tx2_native_status *st = &r->panel.stopped[j];

				if (st->attached)
					sbuf_printf(sb, " oxp%u=%ju/%ju/%ju", j, (uintmax_t)st->rx,
					    (uintmax_t)st->tx, (uintmax_t)st->dropped);
			}
		}
		sbuf_printf(sb, "\nstopped=%u idle=%d iq_idle=%d master_off=%d drained=%d synced=%d "
		    "complete=%d reg=%#x value=%#jx", rx->stopped, rx->idle, c->dp.iq_idle,
		    rx->master_off, rx->drained, rx->synced, rx->complete, c->dp.failed_reg,
		    (uintmax_t)c->dp.last_word);
		for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
			const struct tx2_recycle_oq *o = &h->ring.oq[i];

			if (o->completed || o->returned)
				sbuf_printf(sb, " oq%u=%ju/%ju/%ju/%ju", i, (uintmax_t)o->fetched,
				    (uintmax_t)o->completed, (uintmax_t)o->clean, (uintmax_t)o->returned);
		}
		sx_sunlock(&sc->lock);
	}
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_lan_register(struct tx2_softc *sc)
{
	static const struct {
		const char *name, *desc;
	} actions[] = {
		[LAN_CHECK] = { "lan_check", "Attest isolation, NCB idle and drops for a measured jack" },
		[LAN_PROVE] = { "lan_prove", "Run until one batch of consumed RX slots has been returned" },
		[LAN_RUN] = { "lan_run", "Serve one isolated jack for at most 240 seconds" },
		[LAN_MULTI] = { "lan_multi", "Enable measured jacks for one isolated peer, starting on this jack" },
		[LAN_KEEP] = { "lan_keep", "Serve measured jacks and suspend their interfaces between windows" },
		[LAN_RELEASE] = { "lan_release", "Release suspended interfaces by parked session after admin down" },
		[LAN_JOIN] = { "lan_join", "Request the lab solicited-node group on the checked jack" },
		[LAN_LEAVE] = { "lan_leave", "Release the same group on the checked jack" },
		[LAN_GO] = { "lan_go", "Submit session number after static configuration and admin up" },
		[LAN_HALT] = { "lan_halt", "Submit session number to stop and drain" },
		[LAN_EMPTY_CHECK] = { "lan_empty_check", "Check target DBELL_EMPTY mask on the parked PF" },
		[LAN_EMPTY_ACK] = { "lan_empty_ack", "Acknowledge checked DBELL_EMPTY mask once while parked" },
		[LAN_PARK] = { "lan_park", "Attest NCB idle and drops again, park the drained session" }
	};
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "lan_status",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_lan_status,
	    "A", "Last TX2 recycling and link observations") == NULL)
		return (ENOMEM);
	for (unsigned i = 0; i < nitems(actions); i++)
		if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, actions[i].name,
		    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, i,
		    tx2_lan_action, "I", actions[i].desc) == NULL)
			return (ENOMEM);
	return (0);
}

static int
tx2_lan_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_lan_register, &pinned));
}

static moduledata_t tx2_lan_module = { "octep_tx2_lan", tx2_lan_event, NULL };
DECLARE_MODULE(octep_tx2_lan, tx2_lan_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_lan, 1);
MODULE_DEPEND(octep_tx2_lan, pci, 1, 1, 1);
MODULE_DEPEND(octep_tx2_lan, octep_tx2_fabric, 1, 1, 1);
