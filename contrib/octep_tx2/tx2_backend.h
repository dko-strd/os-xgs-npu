/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * One Port1 ARP transaction through FreeBSD Ethernet. No DMA or queue
 * operations in the callbacks. The owner pins the module permanently.
 */
#ifndef XGS_TX2_BACKEND_H
#define XGS_TX2_BACKEND_H

#include "tx2_duplex.h"
#include "tx2_ifnet.h"

struct tx2_backend_status {
	bool attached, admin, link, delivered, captured, taken, stopped;
	unsigned rejected;
};

struct tx2_backend {
	struct tx2_ifnet *port;
	struct ifnet *ifp;
	const struct tx2_duplex *duplex;
	struct tx2_rpc identity;
	struct tx2_send_evidence arp;
	uint8_t request[TX2_SEND_ARP_BYTES], reply[TX2_FRAME_MIN];
	sbintime_t deadline;
	unsigned mbps;
	volatile unsigned stage, captured, rejected;
	bool attempted, delivered, taken;
};

/*
 * Keep the zero-initialized backend, duplex and its evidence resident.
 * Serialize these calls under the PF sx lock. Callbacks take no PF lock.
 * Begin only after the third measured ingress. Attach can sleep. Recheck
 * the deadline and hardware guards immediately afterwards. Retain the
 * synchronized private copy of that slot until poll returns zero.
 *
 * Poll returns EINPROGRESS until the operator configures the test IPv4
 * address. Deliver the slot once, then take the native 60-byte reply
 * once (EINPROGRESS while waiting). Hand it to tx2_duplex_reply for an
 * independent check. Stop on all exits. Stop never unloads the driver,
 * releases a mapping or acts as a hardware drain.
 */
int tx2_backend_begin(struct tx2_backend *, const struct tx2_duplex *, unsigned);
int tx2_backend_poll(struct tx2_backend *);
int tx2_backend_rx(struct tx2_backend *, const uint8_t *, size_t);
int tx2_backend_take(struct tx2_backend *, uint8_t [TX2_FRAME_MIN]);
int tx2_backend_stop(struct tx2_backend *);
void tx2_backend_status(const struct tx2_backend *, struct tx2_backend_status *);

#endif
