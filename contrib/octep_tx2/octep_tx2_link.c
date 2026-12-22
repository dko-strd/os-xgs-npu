/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Single-use NetAgent lab companion. Each action needs its own sysctl.
 * No general-purpose mailbox writes, carrier polling or packet binding.
 */
#include "tx2_transport.h"
#include "tx2_link_state.h"
#include "tx2_get.h"
#include <sys/sbuf.h>

static struct tx2_link_state link_state;
static bool pinned;

static const struct {
	const char *name, *description;
} actions[] = {
	[TX2_P1_EPOCH] = { "p1_epoch", "Positive epoch attests fresh NPU, exclusive ownership "
	    "since initialization and all jacks isolated and empty" },
	[TX2_P1_MTU] = { "p1_mtu", "Set Port1 candidate MTU to 1500" },
	[TX2_P1_MAC] = { "p1_mac", "Set the unique inventoried Port1 MAC" },
	[TX2_P1_UP] = { "p1_up", "Set Port1 STATE 1 with all jacks empty" },
	[TX2_P1_GETMAC] = { "p1_getmac", "Read and compare the Port1 MAC" },
	[TX2_P1_BEFORE] = { "p1_before", "Read STATE and KSETTINGS on all twelve empty jacks" },
	[TX2_P1_AFTER] = { "p1_after", "Repeat the two GETs per jack with only Port1 cabled" },
	[TX2_P1_PEER] = { "p1_peer", "Attest the isolated peer was down and now reports link "
	    "on Port1 only, with the same exclusive NPU epoch" },
	[TX2_P1_TX] = { "p1_tx", "Set Port1 STATE 3 after the isolated rise" },
	[TX2_P1_STOP] = { "p1_stop", "Abandon this test before LIF add and set Port1 STATE 2" },
	[TX2_P1_DOWN] = { "p1_down", "Set Port1 STATE 0 after stop" },
	[TX2_P1_DONE] = { "closed", NULL },
	[TX2_P1_FAILED] = { "blocked", NULL }
};

static const char *
tx2_p1_result(int error)
{
	switch (error) {
	case 0: return ("ok");
	case EBUSY: return ("PF, RPC or mailbox not idle in expected state");
	case EMSGSIZE: return ("unexpected reply length");
	case ETIMEDOUT: return ("reply or release timed out");
	case ENOLINK: return ("isolated Port1 rise not established");
	case EPROTO: return ("unexpected response or profile");
	case EPERM: return ("identity or link evidence rejected");
	default: return ("guard, transport or receipt failed");
	}
}

static int
tx2_p1_idle(struct tx2_softc *sc)
{
	uint32_t word;

	if (tx2_mb_check(sc) || tx2_mb_read(sc, TX2_MB_STATUS, &word) || word != 0 ||
	    tx2_mb_read(sc, TX2_MB_TURN, &word) || word != 2 ||
	    tx2_mb_read(sc, TX2_MB_REPLY_LEN, &word) || word != 0)
		return (EBUSY);
	return (0);
}

static int
tx2_p1_action_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	struct tx2_link_state *s = &link_state;
	enum tx2_p1_action action = arg2;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value <= 0 || (action != TX2_P1_EPOCH && value != 1))
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (stopping || sc->stopping || sc != parent || !tx2_p1_allowed(s, action) ||
	    sc->lab.link != (pinned ? s : NULL)) {
		error = EBUSY;
		goto out;
	}
	s->last = action;
	error = tx2_p1_guard(sc, 2);
	if (error == 0)
		error = tx2_p1_idle(sc);
	if (error == 0) {
		pinned = true;
		sc->lab.link = s;
		error = tx2_p1_run(s, action, value, sc->lab.ports, sc->lab.attrs,
		    &tx2_get_ops, tx2_post_attr, sc);
		if ((tx2_p1_guard(sc, 2) || tx2_p1_idle(sc)) &&
		    (error == 0 || error == ENOLINK))
			error = EIO;
	}
	if (pinned)
		tx2_p1_finish(s, error);
	else
		s->error = error;
out:
	sx_xunlock(&sc->lock);
	return (error);
}

static int
tx2_p1_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	const struct tx2_link_state *s = &link_state;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 768, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	sbuf_printf(sb, "epoch_confirmed=%d last=%s next=%s error=%d (%s) phase=%u "
	    "sets=%u receipts=%u released=%u set_len=%u mac_match=%d mac_len=%u",
	    s->target_epoch != 0, actions[s->last].name, actions[s->next].name,
	    s->error, tx2_p1_result(s->error), s->open.phase, s->posted, s->receipts,
	    s->released, s->set_length, s->mac.valid, s->mac.last_len);
	sbuf_printf(sb, "\nscans=%u state_changed=%#x settings_changed=%#x matched=%d peer=%d",
	    s->scan.completed, s->scan.state_changed, s->scan.settings_changed,
	    s->matched, s->peer);
	for (unsigned i = 0; i < 2; i++) {
		const struct tx2_attr_set *a = &s->scan.sample[i];
		const struct tx2_port_attrs *p = &a->ports[0];

		if (!a->attempted)
			continue;
		sbuf_printf(sb, "\n%s gets=%u released=%u valid=%d len=%u",
		    i == 0 ? "before" : "after", a->requests, a->released, a->valid, a->last_len);
		if (a->valid)
			sbuf_printf(sb, " state=%u autoneg=%u speed=%u duplex=%u",
			    p->state, p->autoneg, p->speed, p->duplex);
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_link_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "p1_status",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_p1_status,
	    "A", "Cached Port1 results and next action") == NULL)
		return (ENOMEM);
	for (unsigned i = 0; i < TX2_P1_DONE; i++)
		if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, actions[i].name,
		    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE,
		    sc, i, tx2_p1_action_sysctl, "I", actions[i].description) == NULL)
			return (ENOMEM);
	return (0);
}

static int
tx2_link_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_link_register, &pinned));
}

static moduledata_t tx2_link_module = { "octep_tx2_link", tx2_link_event, NULL };
DECLARE_MODULE(octep_tx2_link, tx2_link_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_link, 1);
MODULE_DEPEND(octep_tx2_link, pci, 1, 1, 1);
