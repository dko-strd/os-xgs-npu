/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Handoff from the pinned untagged Port1 experiment to the same
 * firmware, arena and queue pairs. Only this record crosses the API
 * boundary. Keep variable-size Ethernet frames out of the shared ABI.
 */
#ifndef XGS_TX2_FABRIC_H
#define XGS_TX2_FABRIC_H

#define TX2_MULTI_PORT
#include "tx2_rest.h"
#include "tx2_get.h"
#include "tx2_jacks.h"

#define TX2_FABRIC_ABI 0x4500f001U

struct tx2_fabric {
	struct tx2_datapath parked;
	const struct tx2_datapath *trial;
	struct tx2_rpc_lane lane;
	struct tx2_rest old;
	struct tx2_frame_port last;	/* Source of previous session, for audit. */
	struct tx2_port_bindings measured;
	struct tx2_jacks opened[TX2_FRAME_PORTS];
	struct tx2_attr_set sample;
	unsigned cable, pending, last_check, speed, windows;
	uint16_t up;
	bool fault;
};

/* The parked record can never pass the trial or Port1 window guards.
 * The module holding it is pinned. The caller must also depend on
 * octep_tx2_fabric v1. The session takes exclusive use only under sx.
 */
static inline struct tx2_fabric *
tx2_fabric_owner(struct tx2_softc *sc)
{
	struct tx2_datapath *dp = sc->lab.dp;
	struct tx2_fabric *f;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (sc != parent || stopping || sc->stopping || dp == NULL ||
	    dp->phase != TX2_FABRIC_ABI || dp->duplex.rx != &dp->rx ||
	    dp->rx.complete || dp->rx_handed || dp->tx_handed)
		return (NULL);
	f = __containerof(dp, struct tx2_fabric, parked);
	if (f->fault || !f->trial || sc->lab.backend != &f->trial->backend ||
	    !f->trial->duplex.complete || sc->lab.backend->duplex != &f->trial->duplex ||
	    sc->lab.rpc != f->trial->duplex.evidence.rpc || sc->lab.rpc == NULL ||
	    f->lane.iova != sc->lab.rpc->iova || f->lane.bank.target_epoch == 0 ||
	    f->lane.bank.target_epoch != sc->lab.rpc->plan.port.target_epoch ||
	    f->cable < 1 || f->cable > TX2_FRAME_PORTS || f->pending > TX2_FRAME_PORTS ||
	    !tx2_frame_ports_valid(&f->last, 1) || f->last.tag != tx2_ports_hypothesis[f->last.jack - 1] ||
	    !tx2_frame_ports_valid(f->measured.ports, f->measured.count) ||
	    !(f->lane.bank.acked & 1) || !tx2_send_ready(&f->trial->duplex.evidence))
		return (NULL);
	return (f);
}

/* Never inspect a descriptor being processed by firmware. */
static inline int
tx2_fabric_snapshot(struct tx2_transport *t, struct tx2_rpc_lane_view *v, bool slots)
{
	uint64_t word;

	for (unsigned off = 0; off < sizeof(v->state); off += 8) {
		if (tx2_read(t->page, 1, off, 8, &word))
			return (EIO);
		le64enc(v->state + off, word);
	}
	if (slots)
		for (unsigned i = 0; i < TX2_RPC_DESC_COUNT; i++)
			for (unsigned j = 0; j < TX2_RPC_DESC_BYTES; j += 8) {
				if (tx2_read(t->page, 2, i * TX2_RPC_DESC_BYTES + j, 8, &word))
					return (EIO);
				le64enc(v->slots[i] + j, word);
			}
	if (tx2_read(t->page, 1, 0, 8, &word) || word != le64dec(v->state))
		return (EIO);
	return (0);
}

static inline int
tx2_fabric_quiet(struct tx2_softc *sc, const struct tx2_fabric *f)
{
	struct tx2_rpc_lane_view v;
	struct tx2_rest r;

	if (f == NULL || tx2_fabric_owner(sc) != f || tx2_active_lane != &f->lane ||
	    tx2_mb_packet != f->old.packet ||
	    (f->lane.phase != TX2_RPC_LANE_IDLE && f->lane.phase != TX2_RPC_LANE_READY &&
	    f->lane.phase != TX2_RPC_LANE_FINISHED) ||
	    tx2_rest_read_all(sc, &r, f->old.packet, f->old.sent, true) ||
	    !tx2_rest_same(&r, &f->old) || !tx2_jacks_idle(&tx2_get_ops, sc) ||
	    tx2_fabric_snapshot(sc->lab.transport, &v, true) ||
	    !tx2_rpc_lane_matches(&f->lane, &v, NULL, f->lane.bank.completed) ||
	    tx2_engine_guard(sc, false) || tx2_data_pkt(sc, f->old.packet))
		return (EBUSY);
	return (0);
}

/* Passive with respect to the ports. Each GET uses the same guarded
 * command/reply ownership transfer as the initial inventory. A link
 * mismatch is a result, never permission to proceed with another jack.
 */
static inline int
tx2_fabric_links(struct tx2_softc *sc, struct tx2_fabric *f, unsigned wanted)
{
	struct tx2_attr_set *a = &f->sample;
	uint16_t mask = 0;
	int error;

	if (wanted < 1 || wanted > TX2_FRAME_PORTS || tx2_fabric_quiet(sc, f))
		return (EBUSY);
	memset(a, 0, sizeof(*a));
	f->last_check = f->up = f->speed = 0;
	a->attempted = true;
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		struct tx2_port_attrs *p = &a->ports[i];

		p->tag = tx2_ports_hypothesis[i];
		error = tx2_get_one(a, p, TX2_GET_STATE, &tx2_get_ops, sc);
		if (error || a->last_len != 12 || p->state > 1)
			return (error ? error : EPROTO);
		a->completed++;
		mask |= (unsigned)p->state << i;
	}
	error = tx2_get_one(a, &a->ports[wanted - 1], TX2_GET_KSETTINGS, &tx2_get_ops, sc);
	if (error || a->last_len != 20)
		return (error ? error : EPROTO);
	a->completed++;
	if (a->requests != 13 || a->receipts != 13 || a->released != 13 || tx2_fabric_quiet(sc, f))
		return (EIO);
	a->valid = true;
	f->last_check = wanted;
	f->up = mask;
	f->speed = a->ports[wanted - 1].state ? a->ports[wanted - 1].speed : 0;
	if (mask != (1U << (wanted - 1)) || !tx2_jacks_settings(&a->ports[wanted - 1], wanted - 1))
		return (ENOLINK);
	return (0);
}
#endif
