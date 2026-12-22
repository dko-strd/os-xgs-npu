/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Two explicit NetAgent observations on one XGS 4500r1 boot. The host
 * still writes the GET requests and receipts. No SET or polling loop.
 */
#ifndef XGS_TX2_LINK_H
#define XGS_TX2_LINK_H

#include "tx2_attrs.h"

struct tx2_link_scan {
	struct tx2_attr_set sample[2];
	const struct tx2_nwa_init *list;
	const struct tx2_attr_set *inventory;
	unsigned completed;
	uint16_t state_changed, settings_changed;
	bool attempted, stopped;
};

/* Parsed equivalent of tx2_nwa_lab_profile(), plus the released GETs.
 * The first eight candidates reported type 0 (TP), the last four 3
 * (fibre). An empty cage already reported speed 10000.
 */
static inline bool
tx2_link_profile(const struct tx2_nwa_init *list, const struct tx2_attr_set *inventory)
{
	static const uint16_t tags[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};

	if (list == NULL || list->count != 18 || list->mux_count != 1 || list->version != 0 ||
	    list->polling != 0 || tx2_ports_check(list) != TX2_PORTS_OK ||
	    inventory == NULL || !inventory->attempted || !inventory->valid ||
	    inventory->requests != 48 || inventory->receipts != 48 ||
	    inventory->released != 48 || inventory->completed != 48 ||
	    inventory->length[0] != 16 || inventory->length[1] != 12 ||
	    inventory->length[2] != 12 || inventory->length[3] != 20)
		return (false);
	for (unsigned i = 0; i < 18; i++) {
		const struct tx2_nwa_port *p = &list->ports[i];
		unsigned external = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);

		if (p->tag != tags[i] || p->flags != external || p->max_mtu != 9182)
			return (false);
	}
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		const struct tx2_port_attrs *p = &inventory->ports[i];

		if (p->tag != tx2_ports_hypothesis[i] || p->fields != TX2_GET_COUNT ||
		    p->type != (i < 8 ? 0 : 3) || !tx2_get_unique_mac(inventory, i))
			return (false);
	}
	return (true);
}

/* Caller holds the PF lock and retains the same immutable discovery and
 * inventory objects. Start with a zeroed scan. Step 1 precedes the cable
 * change, step 2 follows it. A failure consumes the observation pair.
 */
static inline int
tx2_link_once(struct tx2_link_scan *scan, unsigned step, const struct tx2_nwa_init *list,
    const struct tx2_attr_set *inventory, const struct tx2_attr_ops *ops, void *arg)
{
	static const unsigned attrs[2] = { TX2_GET_STATE, TX2_GET_KSETTINGS };
	struct tx2_attr_set *s;
	int error;

	if (scan == NULL || step < 1 || step > 2)
		return (EINVAL);
	if (scan->stopped || scan->completed >= step)
		return (EALREADY);
	if (step != scan->completed + 1)
		return (EINVAL);
	scan->stopped = true;
	if (ops == NULL || ops->check == NULL || ops->read == NULL || ops->send == NULL ||
	    ops->wait == NULL || ops->receipt == NULL)
		return (EINVAL);
	if (!tx2_link_profile(list, inventory))
		return (EPROTO);
	if (step == 1) {
		scan->list = list;
		scan->inventory = inventory;
	} else if (scan->list != list || scan->inventory != inventory || !scan->sample[0].valid)
		return (EPROTO);
	s = &scan->sample[step - 1];
	scan->attempted = true;
	for (unsigned j = 0; j < 2; j++) {
		for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
			struct tx2_port_attrs *p = &s->ports[i];

			p->tag = inventory->ports[i].tag;
			error = tx2_get_one(s, p, attrs[j], ops, arg);
			if (error != 0)
				return (error);
			/* The lab responses used word padding. Preserve unknown
			 * speed and duplex values without inferring carrier.
			 */
			if (s->last_len != inventory->length[j + 2] || p->state > 1 ||
			    p->autoneg > 1 || (p->duplex > 1 && p->duplex != 0xff))
				return (EPROTO);
			s->length[j + 2] = s->last_len;
			s->completed++;
		}
	}
	if (ops->check(arg) != 0)
		return (EIO);
	if (step == 2) {
		for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
			const struct tx2_port_attrs *a = &scan->sample[0].ports[i];
			const struct tx2_port_attrs *b = &s->ports[i];

			if (a->state != b->state)
				scan->state_changed |= 1U << i;
			if (a->speed != b->speed || a->duplex != b->duplex || a->autoneg != b->autoneg)
				scan->settings_changed |= 1U << i;
		}
	}
	s->valid = true;
	scan->completed = step;
	scan->stopped = false;
	return (0);
}

/* Correlation only. The operator must independently observe the isolated
 * peer transition on Port1. Even a match grants no packet binding.
 */
static inline bool
tx2_link_port1(const struct tx2_link_scan *scan, bool isolated, bool peer_before, bool peer_after)
{
	return (scan != NULL && scan->completed == 2 && !scan->stopped &&
	    scan->sample[0].valid && scan->sample[1].valid && isolated && !peer_before && peer_after &&
	    (scan->state_changed | scan->settings_changed) == 1);
}

#endif
