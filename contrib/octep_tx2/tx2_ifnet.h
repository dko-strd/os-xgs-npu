/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * A single measured TX2 jack. No register, queue or DMA implementation.
 */
#ifndef XGS_TX2_IFNET_H
#define XGS_TX2_IFNET_H

#include "tx2_ports.h"

#if defined(TX2_RUNNING_GET)
#define tx2_ifnet_attach	tx2_lan_ifnet_attach
#define tx2_ifnet_reinit	tx2_lan_ifnet_reinit
#define tx2_ifnet_link		tx2_lan_ifnet_link
#define tx2_ifnet_rx		tx2_lan_ifnet_rx
#define tx2_ifnet_detach	tx2_lan_ifnet_detach
#elif defined(TX2_VLAN)
/* The untagged Port1 experiment can still be pinned on this boot. */
#define tx2_ifnet_attach	tx2_vlan_ifnet_attach
#define tx2_ifnet_link		tx2_vlan_ifnet_link
#define tx2_ifnet_rx		tx2_vlan_ifnet_rx
#define tx2_ifnet_detach	tx2_vlan_ifnet_detach
#endif

struct tx2_ifnet;

/*
 * One backend context per jack. Return zero on success or a FreeBSD errno.
 * ready, admin and send run under the port mutex. Never sleep, re-enter
 * this API or hold a backend lock across a call into the port. A backend
 * requiring blocking configuration must prepare it outside these callbacks.
 *
 * ready verifies current transport health, isolation, the measured binding
 * and its active, unique MAC even when administratively down. admin gates
 * delivery in both directions. A failed enable still requires a safe disable.
 * send must copy the whole Ethernet frame (zero padded, no FCS) before it
 * returns success. No pointer into the port may be retained by the backend.
 *
 * drain runs unlocked and may sleep. On success no link or RX callback is
 * executing or can start, and all outstanding sends have been retired.
 * Failed disable or drain keeps the port allocated and closed to traffic.
 */
struct tx2_ifnet_ops {
	int (*ready)(void *, const struct tx2_frame_port *, const uint8_t *);
	int (*admin)(void *, bool);
	int (*send)(void *, const struct tx2_frame_port *, const uint8_t *, size_t);
	int (*drain)(void *);
};

/*
 * The owner serializes attach/detach and supplies a NULL handle and only
 * bindings from tx2_ports_bind() on this boot. Start callbacks after attach.
 * Each successful admin-up requires a fresh link report in Mbit/s. RX takes
 * one complete, stable RAM copy including the TX2 prefix. Detach succeeds
 * only after drain and resets the handle to NULL. Preserve the context and
 * module on error. Retry cleanup only after checking the backend state.
 */
int tx2_ifnet_attach(struct tx2_ifnet **, const struct tx2_port_bindings *,
    unsigned, const uint8_t [6], const struct tx2_ifnet_ops *, void *);
#ifdef TX2_RUNNING_GET
int tx2_ifnet_reinit(struct tx2_ifnet *);
#endif
int tx2_ifnet_link(struct tx2_ifnet *, bool, unsigned);
int tx2_ifnet_rx(struct tx2_ifnet *, const uint8_t *, size_t);
int tx2_ifnet_detach(struct tx2_ifnet **);

#endif
