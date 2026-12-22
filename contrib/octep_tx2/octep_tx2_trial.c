/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * One Port1 test. No raw send facility. Keep all mappings, the port and
 * the complete operation record pinned, irrespective of the result.
 */
#include "tx2_stream.h"
#include <sys/sbuf.h>

static struct tx2_datapath path;
static bool pinned;

static int
tx2_trial_step(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	sx_xlock(&sc->lock);
	if (pinned || sc->lab.dp != NULL || sc->lab.backend != NULL) {
		error = EALREADY;
	} else if (stopping || tx2_storage_rpc(sc) || tx2_storage_quiet(sc)) {
		error = EBUSY;
	} else {
		pinned = true;
		sc->lab.dp = &path;
		sc->lab.backend = &path.backend;
		error = tx2_engine_arm(sc);
		if (!error)
			error = tx2_stream(sc);
		path.error = path.rx.error = error;
		path.stop_error = path.rx.stop_error = tx2_engine_stop(sc);
		path.backend_error = tx2_backend_stop(&path.backend);
		if (path.stop_error || path.backend_error)
			error = EIO;
	}
	sx_xunlock(&sc->lock);
	return (error);
}

/* Report only format checks and the position of the known test header. */
static void
tx2_trial_format(struct sbuf *sb, const uint8_t *buf)
{
	static const uint8_t test[] = { 255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 2, 8, 6 };
	uint64_t be = be64dec(buf), le = le64dec(buf);
	unsigned pos = 0;

	for (unsigned i = 8; i <= 192; i++)
		if (!memcmp(buf + i, test, sizeof(test))) {
			pos = i;
			break;
		}
	sbuf_printf(sb, " be_len=%u le_len=%u opcode=%d response=%d tag=%d swapped=%d "
	    "magic=%d sa_zero=%d arp_at=%u", be <= 4096 ? (unsigned)be : 0,
	    le <= 4096 ? (unsigned)le : 0, le16dec(buf + 14) == 0x8003,
	    (le64dec(buf + 8) & ~(3ULL << 18)) == (0x8003ULL << 48),
	    be16dec(buf + 16) == 0x8446, le16dec(buf + 16) == 0x8446,
	    be32dec(buf + 18) == 0xa29943b4, !be16dec(buf + 34), pos);
}

static int
tx2_trial_status(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	const struct tx2_datapath *dp = &path;
	const struct tx2_run *r = &dp->rx;
	const struct tx2_duplex *d = &dp->duplex;
	const struct tx2_duplex_sample *s = &dp->sample;
	struct tx2_backend_status b;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 1024, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	tx2_backend_status(&dp->backend, &b);
	sbuf_printf(sb, "phase=%u error=%d stop=%d backend=%d complete=%d resets=%u "
	    "enabled=%u credits=%u oq_stores=%u stopped=%u iq_idle=%d idle=%d "
	    "master_off=%d drained=%d synced=%d last_reg=%#x value=%#jx",
	    dp->phase, dp->error, dp->stop_error, dp->backend_error, r->complete,
	    r->resets, r->enabled, r->credited, dp->oq_stores, r->stopped, dp->iq_idle,
	    r->idle, r->master_off, r->drained, r->synced, dp->failed_reg, (uintmax_t)dp->last_word);
	sbuf_printf(sb, " polls=%u rx=%u retries=%u measured=%u attached=%d delivered=%d "
	    "captured=%d taken=%d rejected=%u iq_stores=%u issued=%d fetched=%d returned=%d "
	    "pkt=%#jx in=%#jx dbell=%#jx iq_ctl=%#jx",
	    d->polls, dp->observed, dp->retries, d->measurements, b.attached, b.delivered,
	    b.captured, b.taken, b.rejected, dp->iq_stores, dp->issued, d->fetched,
	    dp->tx_returned, (uintmax_t)s->pkt_cnt, (uintmax_t)s->in.counts,
	    (uintmax_t)s->in.dbell, (uintmax_t)s->in.control);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (s->out[i] || r->counts[i])
			sbuf_printf(sb, " oq%u=%#jx/%u/%u/%u", i, (uintmax_t)s->out[i],
			    d->consumed[i], r->counts[i], (uint32_t)r->dbell[i]);
	if (dp->observed) {
		sbuf_printf(sb, " q=%u", dp->q);
		tx2_trial_format(sb, dp->slot);
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}

static int
tx2_trial_register(struct tx2_softc *sc)
{
	struct sysctl_oid_list *top = SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev));

	sysctl_ctx_init(&ctx);
	if (SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "traffic",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0, tx2_trial_status,
	    "A", "Last isolated Port1 exchange") == NULL ||
	    SYSCTL_ADD_PROC(&ctx, top, OID_AUTO, "trial",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_SECURE | CTLFLAG_MPSAFE, sc, 0,
	    tx2_trial_step, "I", "Write 1 to try one isolated Port1 ARP exchange") == NULL)
		return (ENOMEM);
	return (0);
}

static int
tx2_trial_event(module_t mod __unused, int event, void *arg __unused)
{
	return (tx2_companion_event(event, tx2_trial_register, &pinned));
}

static moduledata_t tx2_trial_module = { "octep_tx2_trial", tx2_trial_event, NULL };
DECLARE_MODULE(octep_tx2_trial, tx2_trial_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(octep_tx2_trial, 1);
MODULE_DEPEND(octep_tx2_trial, pci, 1, 1, 1);
