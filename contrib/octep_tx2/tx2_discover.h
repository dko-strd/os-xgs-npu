/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 NetAgent discovery. Unlike the 32-byte attribute requests
 * in octep_nwa.c, SWITCH_INIT on the TX2 host has just one LE32 word.
 * The output buffer starts immediately after this four-byte request.
 */
#ifndef XGS_TX2_DISCOVER_H
#define XGS_TX2_DISCOVER_H

#include "tx2_ports.h"

#define TX2_MB_COOKIE           0xcafebabeU
#define TX2_MB_BODY             0x34U
#define TX2_MB_REPLY            (TX2_MB_BODY + 4)
#define TX2_MB_TURN             0x18U
#define TX2_MB_REQ_LEN          0x1cU
#define TX2_MB_STATUS           0x20U
#define TX2_MB_REPLY_LEN        0x24U

enum tx2_mb_action {
	TX2_MB_LENGTH,
	TX2_MB_INIT,
	TX2_MB_SEND,
	TX2_MB_ACK
};

struct tx2_mb_ops {
	int (*check)(void *);
	int (*read)(void *, unsigned, uint32_t *);
	int (*post)(void *, enum tx2_mb_action);
	int (*wait)(void *, uint32_t);
};

struct tx2_discovery {
	uint32_t command_bytes, event_offset, event_bytes;
	uint32_t turn, status, length;
	bool attempted, sent, received, acknowledged, released, valid;
	uint32_t words[TX2_NWA_INIT_BYTES / 4];
	struct tx2_nwa_init list;
};

/* Restrict the first exchange to a fresh, empty, known mailbox. */
static inline int
tx2_mb_ready(struct tx2_discovery *d, const struct tx2_mb_ops *ops, void *arg)
{
	uint32_t val;

	if (ops->check(arg) || ops->read(arg, 0, &val) || val != TX2_MB_COOKIE ||
	    ops->read(arg, 4, &val) || val != TX2_MB_BODY ||
	    ops->read(arg, 8, &d->command_bytes) || ops->read(arg, 12, &d->event_offset) ||
	    ops->read(arg, 16, &d->event_bytes) || ops->read(arg, TX2_MB_TURN, &d->turn) ||
	    ops->read(arg, TX2_MB_STATUS, &d->status) || ops->read(arg, TX2_MB_REPLY_LEN, &d->length))
		return (EIO);
	if (d->command_bytes != 0x7fcc || d->event_offset != 0x8000 || d->event_bytes != 0x8000)
		return (EPROTO);
	if (d->turn != 0 || d->status != 0 || d->length != 0)
		return (EBUSY);
	return (0);
}

static inline int
tx2_discover_once(struct tx2_discovery *d, const struct tx2_mb_ops *ops, void *arg)
{
	uint32_t val;
	int error;

	if (d->attempted)
		return (EALREADY);
	error = tx2_mb_ready(d, ops, arg);
	if (error != 0)
		return (error);
	d->attempted = true;
	if (ops->post(arg, TX2_MB_LENGTH) || ops->post(arg, TX2_MB_INIT) ||
	    ops->post(arg, TX2_MB_SEND))
		return (EIO);
	d->sent = true;
	error = ops->wait(arg, 1);
	if (error != 0)
		return (error);
	if (ops->read(arg, TX2_MB_REPLY_LEN, &d->length) != 0)
		return (EIO);
	d->received = true;
	if (d->length == TX2_NWA_INIT_BYTES) {
		for (unsigned i = 0; i < TX2_NWA_INIT_BYTES / 4; i++) {
			if (ops->read(arg, TX2_MB_REPLY + i * 4, &d->words[i]) != 0) {
				error = EIO;
				break;
			}
		}
	} else {
		/* Do not follow an arbitrary length. Release only our held reply. */
		error = EMSGSIZE;
	}
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &val) || val != 1 ||
	    ops->read(arg, TX2_MB_STATUS, &val) || val != 1 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &val) || val != d->length ||
	    ops->post(arg, TX2_MB_ACK))
		return (EIO);
	d->acknowledged = true;
	if (ops->wait(arg, 0) != 0)
		return (ETIMEDOUT);
	d->released = true;
	if (error != 0)
		return (error);
	if (ops->check(arg) ||
	    !tx2_nwa_parse_init((const uint8_t *)d->words, d->length, &d->list))
		return (EPROTO);
	d->valid = true;
	return (0);
}

#endif
