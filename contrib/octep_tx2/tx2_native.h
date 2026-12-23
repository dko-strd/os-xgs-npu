/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Per-jack, bounded Ethernet handoff. No register or DMA access.
 */
#ifndef XGS_TX2_NATIVE_H
#define XGS_TX2_NATIVE_H

#include "tx2_ifnet.h"

#if defined(TX2_RUNNING_GET)
/* Keep the admin-generation callbacks in the same resident module. */
#define tx2_native_attach	tx2_lan_native_attach
#define tx2_native_enable	tx2_lan_native_enable
#define tx2_native_link		tx2_lan_native_link
#define tx2_native_rx		tx2_lan_native_rx
#define tx2_native_take		tx2_lan_native_take
#define tx2_native_suspend	tx2_lan_native_suspend
#define tx2_native_resume	tx2_lan_native_resume
#define tx2_native_releaseable	tx2_lan_native_releaseable
#define tx2_native_stop		tx2_lan_native_stop
#define tx2_native_detach	tx2_lan_native_detach
#define tx2_native_status	tx2_lan_native_status
#elif defined(TX2_VLAN)
/* Do not resolve a 1518-byte FIFO operation to a pinned 1514-byte KLD. */
#define tx2_native_attach	tx2_vlan_native_attach
#define tx2_native_enable	tx2_vlan_native_enable
#define tx2_native_link		tx2_vlan_native_link
#define tx2_native_rx		tx2_vlan_native_rx
#define tx2_native_take		tx2_vlan_native_take
#define tx2_native_stop		tx2_vlan_native_stop
#define tx2_native_detach	tx2_vlan_native_detach
#define tx2_native_status	tx2_vlan_native_status
#endif

#define TX2_NATIVE_DEPTH        32U

struct tx2_native_frame {
	struct tx2_frame_port port;
	uint16_t length;
	uint8_t frame[TX2_FRAME_MAX];
};

struct tx2_native_status {
	bool attached, enabled, admin, link, stopped;
#ifdef TX2_RUNNING_GET
	bool suspended;
#endif
	unsigned queued;
	uint64_t rx, tx, dropped;
};

struct tx2_native_private;
struct tx2_native {
	struct tx2_native_private *state;
};

/*
 * One zero-initialized handle per measured port. The PF owner serializes
 * all calls and verifies isolation, unique MAC, current binding from
 * tx2_ports_bind(), transport health and frame ownership. Recheck hardware
 * independently before consuming output. Never pass a live DMA buffer.
 *
 * Attach and detach may sleep. Enable once with a future absolute
 * sbinuptime() deadline, then configure the interface normally. Report
 * fresh speed after every admin-up (EINPROGRESS while waiting), zero for
 * loss of carrier. Down drops all queued frames. RX includes the complete
 * TX2 prefix. Take returns EAGAIN for an empty FIFO. Supply private frame
 * storage outside the kernel stack. tx counts enqueues, dropped includes
 * full FIFO and discarded enqueues. No output is a DMA authorization.
 *
 * Stop on final exit. It is terminal for this attachment. The running
 * LAN owner may instead suspend between independently checked windows.
 * Quiesce owner calls before detach. Keep the module and context on error.
 * Successful detach resets the handle. This does not drain device DMA.
 */
int tx2_native_attach(struct tx2_native *, const struct tx2_frame_port *, const uint8_t [6]);
int tx2_native_enable(struct tx2_native *, sbintime_t);
int tx2_native_link(struct tx2_native *, unsigned);
int tx2_native_rx(struct tx2_native *, const uint8_t *, size_t);
int tx2_native_take(struct tx2_native *, struct tx2_native_frame *);
int tx2_native_stop(struct tx2_native *);
int tx2_native_detach(struct tx2_native *);
void tx2_native_status(struct tx2_native *, struct tx2_native_status *);
#ifdef TX2_RUNNING_GET
/* Suspend closes both directions and drops pending frames. Resume checks
 * the original binding and replays the current IFF_UP state. Counters
 * span the attachment. Publish fresh carrier in the new generation.
 */
int tx2_native_suspend(struct tx2_native *);
int tx2_native_resume(struct tx2_native *, const struct tx2_frame_port *, const uint8_t [6],
    sbintime_t);
/* Preflight the entire retained set before the first terminal stop.
 * The owner must still handle a later refusal from detach.
 */
int tx2_native_releaseable(struct tx2_native *);
unsigned tx2_native_epoch(struct tx2_native *, struct tx2_native_status *);
int tx2_native_publish(struct tx2_native *, unsigned, unsigned);
#endif

#endif
