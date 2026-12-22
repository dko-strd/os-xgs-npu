/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * NetAgent for a verified, stopped Ethernet session. The first member
 * of the pinned cycle owner is its public data path. The calling module
 * must depend on that exact module and match its private layout.
 */
#ifndef XGS_TX2_LATE_H
#define XGS_TX2_LATE_H

#include "tx2_window.h"
#include "tx2_get.h"

static inline struct tx2_cycle *
tx2_late_owner(struct tx2_softc *sc)
{
	const struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_cycle *c;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (stopping || sc != parent || sc->stopping || dp == NULL || sc->lab.backend == NULL ||
	    sc->lab.backend == &dp->backend || !dp->rx.complete || dp->duplex.rx != NULL ||
	    !dp->rx.master_off || !dp->rx.drained || !dp->rx.synced || !dp->rx.idle ||
	    !dp->iq_idle || dp->rx_handed || dp->tx_handed || dp->rx.stopped != TX2_RINGS_COUNT)
		return (NULL);
	c = __containerof(sc->lab.dp, struct tx2_cycle, dp);
	if (!c->ready || c->active || c->attached || c->fault || !c->checks || !c->runs ||
	    c->stop || c->backend || c->error || c->trial == NULL ||
	    sc->lab.backend != &c->trial->backend || !c->trial->duplex.complete ||
	    sc->lab.backend->duplex != &c->trial->duplex ||
	    c->old.packet <= TX2_RINGS_ACK || c->old.sent != c->completions ||
	    c->posts != c->completions || c->dp.iq_stores != c->posts + 3 ||
	    tx2_cycle_port(c)->jack != 1 || tx2_cycle_port(c)->tag != 0x8446 ||
	    !tx2_send_ready(&c->trial->duplex.evidence) || sbinuptime() >= c->expires)
		return (NULL);
	return (c);
}

static inline int
tx2_late_guard(struct tx2_softc *sc, const struct tx2_cycle *c)
{
	struct tx2_rest s;
	uint32_t word;

	if (c == NULL || tx2_late_owner(sc) != c || tx2_mb_packet != c->old.packet ||
	    tx2_rest_read_all(sc, &s, c->old.packet, c->old.sent, true) ||
	    !tx2_rest_same(&s, &c->old) || tx2_mb_check(sc) ||
	    tx2_mb_read(sc, TX2_MB_STATUS, &word) || word ||
	    tx2_mb_read(sc, TX2_MB_TURN, &word) || word != 2 ||
	    tx2_mb_read(sc, TX2_MB_REPLY_LEN, &word) || word)
		return (EBUSY);
	return (0);
}

/* Obtain fresh state for all twelve ports before adjusting the filter.
 * A new or missing link is not a request to change any port.
 */
static inline int
tx2_late_link(struct tx2_softc *sc, const struct tx2_cycle *c, struct tx2_attr_set *a)
{
	int error;

	memset(a, 0, sizeof(*a));
	a->attempted = true;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		struct tx2_port_attrs *p = &a->ports[i];

		p->tag = tx2_ports_hypothesis[i];
		error = tx2_get_one(a, p, TX2_GET_STATE, &tx2_get_ops, sc);
		if (error || a->last_len != 12)
			return (error ? error : EPROTO);
		a->completed++;
	}
	error = tx2_get_one(a, &a->ports[0], TX2_GET_KSETTINGS, &tx2_get_ops, sc);
	if (error || a->last_len != 20)
		return (error ? error : EPROTO);
	a->completed++;
	if (a->requests != 13 || a->receipts != 13 || a->released != 13 || tx2_late_guard(sc, c))
		return (EIO);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (a->ports[i].state != (i == 0))
			return (ENOLINK);
	if (a->ports[0].duplex != 1 || a->ports[0].speed != sc->lab.link->scan.sample[1].ports[0].speed)
		return (ENOLINK);
	a->valid = true;
	return (0);
}
#endif
