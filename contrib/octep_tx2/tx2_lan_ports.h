/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Eligibility of measured ports on a single, isolated PF. No LIF can
 * create a binding. Only use the published, post-drain measurements.
 */
#ifndef XGS_TX2_LAN_PORTS_H
#define XGS_TX2_LAN_PORTS_H

#include "tx2_carrier.h"

static inline bool
tx2_lan_ports(const struct tx2_port_bindings *b, const struct tx2_lif_bank *bank,
    const struct tx2_nwa_init *list, const struct tx2_attr_set *attrs,
    uint64_t epoch, unsigned jack, struct tx2_frame_port *out)
{
	struct tx2_frame_port active = { 0 };
	unsigned mask = 0, ids = 0;

	if (!b || !bank || !epoch || bank->target_epoch != epoch ||
	    !out || !jack || jack > TX2_FRAME_PORTS || !tx2_link_profile(list, attrs) ||
	    !tx2_frame_ports_valid(b->ports, b->count) || !tx2_lif_platform_valid(&bank->platform) ||
	    bank->phase != TX2_LIF_BANK_READY || bank->plan.phase != TX2_LIF_UNUSED ||
	    bank->completed != 1 + 4 * b->count || !(bank->acked & 1))
		return (false);
	for (unsigned k = 0; k < b->count; k++) {
		const struct tx2_frame_port *p = &b->ports[k];
		unsigned i = p->jack - 1;
		const struct tx2_lif_evidence *e = &bank->ports[i];

		if (!tx2_lif_evidence_valid(e) || e->jack != p->jack || e->target_epoch != epoch ||
		    e->tag != p->tag || p->tag != attrs->ports[i].tag ||
		    !tx2_lif_bank_same_mac(e->mac, attrs->ports[i].mac) ||
		    tx2_lif_ids[i] >= TX2_FRAME_PORTS || (ids & (1U << tx2_lif_ids[i])))
			return (false);
		mask |= 1U << i;
		ids |= 1U << tx2_lif_ids[i];
		if (p->jack == jack)
			active = *p;
	}
	if (mask != bank->acked || !active.jack)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++)
		if (!(mask & (1U << i)) && (bank->ports[i].target_epoch || bank->ports[i].jack))
			return (false);
	*out = active;
	return (true);
}

/* Moving the same isolated peer back to a measured jack never opens a
 * new LIF. Both endpoints must still belong to this exact inventory.
 * The owner checks the cached sample and a second scan under the PF lock.
 */
static inline bool
tx2_lan_reselect(const struct tx2_port_bindings *b, const struct tx2_jacks_target *t,
    unsigned pending, const struct tx2_attr_set *sample, unsigned peer_speed)
{
	struct tx2_frame_port port;

	return (t && t->isolated && !pending && t->previous != t->jack && peer_speed &&
	    tx2_lan_ports(b, t->bank, t->list, t->inventory, t->epoch, t->previous, &port) &&
	    tx2_lan_ports(b, t->bank, t->list, t->inventory, t->epoch, t->jack, &port) &&
	    tx2_carrier_result(sample, t->jack, peer_speed) == 0);
}

#endif
