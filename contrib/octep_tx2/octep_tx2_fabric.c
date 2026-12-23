/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Reuse the measured Port1 LO session across isolated cable moves.
 * The sysctls accept jack numbers and observed full-duplex speeds
 * only. Port association for packets still requires measured ingress.
 */
#include "tx2_lane_io.h"
#include "tx2_late.h"
#include "tx2_lan_ports.h"
#include <sys/sbuf.h>

#ifdef TX2_VLAN
#error The old cycle uses the untagged frame ABI
#endif

static struct tx2_fabric board;
static struct tx2_lane_receipt receipt[4];
static bool pinned;
static int last_error;

enum tx2_jack_op { TX2_HANDOFF, TX2_SENSE, TX2_PREPARE, TX2_MOVED, TX2_BIND, TX2_RESELECT };

static int
tx2_handoff(struct tx2_softc *sc, struct tx2_fabric *f)
{
	struct tx2_cycle *c;
	struct tx2_rpc_lane_view v;
	int error;

	if (pinned || (c = tx2_late_owner(sc)) == NULL)
		return (EBUSY);
	tx2_mb_packet = c->old.packet;
	if (tx2_late_guard(sc, c) || tx2_fabric_snapshot(sc->lab.transport, &v, true))
		return (EBUSY);
	memset(f, 0, sizeof(*f));
	error = tx2_rpc_lane_init(&f->lane, sc->lab.rpc, sc->lab.link->target_epoch, &v);
	if (error || tx2_late_guard(sc, c))
		return (error ? error : EBUSY);
	f->trial = c->trial;
	f->old = c->old;
	f->last = *tx2_cycle_port(c);
	f->measured = f->trial->duplex.binding;
	f->cable = 1;
	f->parked.phase = TX2_FABRIC_ABI;
	f->parked.duplex.rx = &f->parked.rx;
	sc->lab.dp = &f->parked;
	tx2_active_lane = &f->lane;
	error = tx2_fabric_quiet(sc, f);
	if (error) {
		sc->lab.dp = &c->dp;
		return (error);
	}
	c->ready = false;
	pinned = true;
	return (0);
}

static struct tx2_jacks_target
tx2_target(struct tx2_softc *sc, struct tx2_fabric *f)
{
	return ((struct tx2_jacks_target){ .list = sc->lab.ports, .inventory = sc->lab.attrs,
	    .bank = &f->lane.bank, .epoch = sc->lab.link->target_epoch, .jack = f->pending,
	    .previous = f->cable, .isolated = true });
}

static int
tx2_jack_action(struct tx2_softc *sc, struct tx2_fabric *f, enum tx2_jack_action action,
    unsigned value)
{
	struct tx2_jacks *s = &f->opened[f->pending - 1];
	struct tx2_jacks_target t = tx2_target(sc, f);
	int error;

	if (tx2_fabric_quiet(sc, f))
		return (tx2_jacks_fail(s, EBUSY));
	error = tx2_jacks_run(s, &t, action, value, &tx2_get_ops, tx2_post_attr, sc);
	if (error)
		return (error);
	if (tx2_fabric_quiet(sc, f))
		return (tx2_jacks_fail(s, EBUSY));
	return (0);
}

/* Never use a candidate LIF as the sole evidence of the preceding
 * physical connection. Finish packet measurements before moving on.
 */
static int
tx2_jack_open(struct tx2_softc *sc, struct tx2_fabric *f, unsigned jack)
{
	struct tx2_jacks_target t;
	bool measured = false;
	int error;

	if (f->pending || jack < 2 || jack > TX2_FRAME_PORTS || jack == f->cable ||
	    f->lane.phase != TX2_RPC_LANE_IDLE || (f->lane.bank.acked & (1U << (jack - 1))) ||
	    f->opened[jack - 1].next != TX2_JACK_UNUSED)
		return (EINVAL);
	for (unsigned i = 0; i < f->measured.count; i++)
		if (f->measured.ports[i].jack == f->cable)
			measured = true;
	if (!measured)
		return (EPERM);
	if ((error = tx2_fabric_links(sc, f, f->cable)))
		return (error);
	f->pending = jack;
	t = tx2_target(sc, f);
	error = tx2_jacks_begin(&f->opened[jack - 1], &t);
	for (unsigned i = TX2_JACK_MTU; !error && i <= TX2_JACK_BEFORE; i++)
		error = tx2_jack_action(sc, f, i, 1);
	return (error);
}

static int
tx2_jack_move(struct tx2_softc *sc, struct tx2_fabric *f, unsigned speed)
{
	int error;

	if (!f->pending || f->opened[f->pending - 1].next != TX2_JACK_AFTER)
		return (EINVAL);
	if ((error = tx2_fabric_links(sc, f, f->pending)))
		return (error);
	if (speed != f->speed)
		return (ENOLINK);
	for (unsigned i = TX2_JACK_AFTER; i <= TX2_JACK_TX; i++) {
		error = tx2_jack_action(sc, f, i, i == TX2_JACK_AFTER ? f->pending :
		    i == TX2_JACK_PEER ? speed : 1);
		if (error)
			return (error);
	}
	return (0);
}

static int
tx2_jack_bind(struct tx2_softc *sc, struct tx2_fabric *f, unsigned jack)
{
	struct tx2_jacks_target t = tx2_target(sc, f);
	struct tx2_lif_evidence proof;
	struct tx2_jacks *s;
	int error;

	if (jack != f->pending || jack < 2 || jack > TX2_FRAME_PORTS ||
	    f->lane.phase != TX2_RPC_LANE_IDLE)
		return (EINVAL);
	s = &f->opened[jack - 1];
	if (tx2_jacks_proof(s, &t, &proof))
		return (EPERM);
	if ((error = tx2_fabric_links(sc, f, jack)))
		return (error);
	if (f->speed != s->peer_speed)
		return (ENOLINK);
	memset(receipt, 0, sizeof(receipt));
	if (tx2_rpc_lane_begin(&f->lane, &proof))
		return (EPROTO);
	for (unsigned i = 0; i < nitems(receipt); i++)
		if ((error = tx2_lane_call(sc, f, s, &t, &receipt[i])))
			return (error);
	if ((f->lane.phase != TX2_RPC_LANE_IDLE && f->lane.phase != TX2_RPC_LANE_FINISHED) ||
	    f->lane.bank.acked != (s->acked | (1U << (jack - 1))))
		return (EPROTO);
	f->cable = jack;
	f->pending = 0;
	return (0);
}

/* Only change the host's cable selection. The memory audit still needs
 * f->last from the previous session, even after several cable moves.
 */
static int
tx2_jack_reselect(struct tx2_softc *sc, struct tx2_fabric *f, unsigned speed)
{
	struct tx2_jacks_target t = tx2_target(sc, f);
	int error;

	t.jack = f->last_check;
	if ((f->lane.phase != TX2_RPC_LANE_IDLE && f->lane.phase != TX2_RPC_LANE_FINISHED) ||
	    !tx2_lan_reselect(&f->measured, &t, f->pending, &f->sample, speed))
		return (EPERM);
	if ((error = tx2_fabric_links(sc, f, t.jack)))
		return (error);
	if (!tx2_lan_reselect(&f->measured, &t, f->pending, &f->sample, speed))
		return (ENOLINK);
	f->cable = t.jack;
	return (0);
}

static int
tx2_fabric_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_fabric *f = &board;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || req->newptr == NULL)
		return (error);
	if (value <= 0 || (arg2 != TX2_MOVED && arg2 != TX2_RESELECT && value > TX2_FRAME_PORTS))
		return (EINVAL);
	if (!sx_try_xlock(&sc->lock))
		return (EBUSY);
	if (arg2 == TX2_HANDOFF)
		error = value == 1 ? tx2_handoff(sc, f) : EINVAL;
	else if (!pinned || tx2_fabric_owner(sc) != f)
		error = EBUSY;
	else {
		tx2_mb_packet = f->old.packet;
		tx2_active_lane = &f->lane;
		switch (arg2) {
		case TX2_SENSE:
			error = tx2_fabric_links(sc, f, value);
			break;
		case TX2_PREPARE:
			error = tx2_jack_open(sc, f, value);
			break;
		case TX2_MOVED:
			error = tx2_jack_move(sc, f, value);
			break;
		case TX2_BIND:
			error = tx2_jack_bind(sc, f, value);
			break;
		case TX2_RESELECT:
			error = tx2_jack_reselect(sc, f, value);
			break;
		default:
			error = EINVAL;
		}
		if ((error && error != EINVAL && error != EPERM && error != ENOLINK) ||
		    (f->pending && f->opened[f->pending - 1].next == TX2_JACK_FAILED) ||
		    f->lane.phase == TX2_RPC_LANE_STOPPED)
			f->fault = true;
	}
	last_error = error;
	tx2_active_lane = NULL;
	tx2_mb_packet = 0;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_fabric_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_fabric *f = &board;
	struct sbuf *sb;
	unsigned pad;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 1024, req);
	if (sb == NULL)
		return (ENOMEM);
	if (!sx_try_slock(&sc->lock)) {
		sbuf_delete(sb);
		return (EBUSY);
	}
	pad = sc->lab.rpc ? le16dec(sc->lab.rpc->readback + 12) : UINT32_MAX;
	sbuf_printf(sb, "Marvell OCTEON TX2 CN9265 XGS 4500r1 owner=%d error=%d fault=%d "
	    "cable=%u pending=%u sample=%u up=%#x speed=%u rpc=%u lane=%u acked=%#x "
	    "measured=%zu windows=%u pkt=%#jx prior_pad=%u",
	    pinned, last_error, f->fault, f->cable, f->pending, f->last_check, f->up, f->speed,
	    f->lane.bank.completed, f->lane.phase, f->lane.bank.acked, f->measured.count,
	    f->windows, (uintmax_t)f->old.packet, pad == 0 || pad == TX2_LIF_FLAGS ? pad : UINT32_MAX);
	if (f->pending || f->cable > 1) {
		unsigned n = f->pending ? f->pending : f->cable;
		const struct tx2_jacks *s = &f->opened[n - 1];

		sbuf_printf(sb, "\njack=%u tag=%#x lif=%u last=%u next=%u set=%u/%u/%u "
		    "before=%#x after=%#x peer=%u scans=%u error=%d state_changed=%#x "
		    "settings_changed=%#x", n, tx2_ports_hypothesis[n - 1],
		    tx2_lif_ids[n - 1], s->last, s->next, s->posted, s->receipts, s->released,
		    s->before, s->after, s->peer_speed, s->scan.completed, s->error,
		    s->scan.state_changed, s->scan.settings_changed);
		if (s->scan.completed == 2 && s->target.previous &&
		    s->target.previous <= TX2_FRAME_PORTS) {
			unsigned slot = s->target.previous - 1;
			const struct tx2_port_attrs *prev = &s->scan.sample[1].ports[slot];

			sbuf_printf(sb, " previous=%u previous_state=%u previous_setting=%u/%u",
			    slot + 1, prev->state, prev->speed, prev->duplex);
		}
	}
	for (unsigned i = 0; i < nitems(receipt) && receipt[i].seq; i++) {
		const struct tx2_lane_receipt *r = &receipt[i];

		sbuf_printf(sb, "\nseq=%u cmd=%u slot=%u polls=%u flag=%u echo=%u len=%u pad=%u "
		    "handed=%d staged=%d master=%d posted=%d notified=%d done=%d "
		    "off=%d drained=%d returned=%d complete=%d error=%d", r->seq, r->cmd, r->slot,
		    r->polls, r->flag, r->echo, r->length, r->pad, r->handed, r->staged,
		    r->master, r->posted, r->notified, r->done, r->off, r->drained, r->returned,
		    r->complete, r->error);
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_fabric_register(struct tx2_softc *sc)
{
	static const struct {
		const char *name, *desc;
	} ops[] = {
		[TX2_HANDOFF] = { "jack_take", "Write 1 to take over the audited, released Port1 session" },
		[TX2_SENSE] = { "jack_sense", "Check all link states and the selected jack speed" },
		[TX2_PREPARE] = { "jack_prepare", "Open one empty isolated jack and take a baseline" },
		[TX2_MOVED] = { "jack_moved", "Attest the direct cable move and peer full-duplex speed in Mbps" },
		[TX2_BIND] = { "jack_bind", "Run the four LIF RPCs once for the attested jack" },
		[TX2_RESELECT] = { "jack_reselect", "Attest peer Mbps after jack_sense on a previously measured jack" }
	};
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "fabric",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_fabric_status,
	    "A", "Last TX2 jack observations and LO receipts") == NULL)
		return (ENOMEM);
	for (unsigned i = 0; i < nitems(ops); i++)
		if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, ops[i].name,
		    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, i,
		    tx2_fabric_step, "I", ops[i].desc) == NULL)
			return (ENOMEM);
	return (0);
}

static int
tx2_fabric_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_fabric_register, &pinned));
}

static moduledata_t tx2_fabric_module = { "octep_tx2_fabric", tx2_fabric_event, NULL };
DECLARE_MODULE(octep_tx2_fabric, tx2_fabric_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_fabric, 1);
MODULE_DEPEND(octep_tx2_fabric, pci, 1, 1, 1);
MODULE_DEPEND(octep_tx2_fabric, octep_tx2_cycle, 1, 1, 1);
