/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Shared layout of the pinned Port1 session owner. The cycle module
 * is the sole publisher. Preserve this ABI through all companions.
 */
#ifndef XGS_TX2_WINDOW_H
#define XGS_TX2_WINDOW_H

#include "tx2_rest.h"
#include "tx2_native.h"
#include "tx2_linear.h"

struct tx2_cycle {
	struct tx2_datapath dp;
	const struct tx2_datapath *trial;
	struct tx2_native port;
	struct tx2_native_frame frame;
	struct tx2_linear image;
	struct tx2_rest old, next;
	struct tx2_rest_memory memory;
	sbintime_t expires, until;
	unsigned checks, runs, clears, posts, completions, skipped;
	unsigned in4, in6, arp, out4, out6, outarp;
	volatile unsigned active, halt, progress, rx, tx;
	bool ready, changed, fault, attached, iq_enabled;
	int error, stop, backend;
};

static inline const struct tx2_frame_port *
tx2_cycle_port(const struct tx2_cycle *c)
{
	return (&c->trial->duplex.binding.ports[0]);
}

#endif
