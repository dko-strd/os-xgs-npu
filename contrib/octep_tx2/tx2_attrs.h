/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Fixed read-only NetAgent attributes, queried through the TX2 command
 * channel. The request and receipt still require mailbox writes.
 */
#ifndef XGS_TX2_ATTRS_H
#define XGS_TX2_ATTRS_H

#include "tx2_discover.h"

#define TX2_GET_BYTES           32U
#define TX2_GET_REPLY           (TX2_MB_BODY + TX2_GET_BYTES)
#define TX2_GET_MAX_REPLY       264U
#define TX2_GET_STATE           0U
#define TX2_GET_MAC             3U
#define TX2_GET_TYPE            10U
#define TX2_GET_KSETTINGS       0x55U
#define TX2_GET_COUNT           4U

struct tx2_port_attrs {
	uint16_t tag;
	uint8_t mac[6];
	uint8_t state, type, autoneg, duplex;
	uint32_t speed;
	unsigned fields;
};

struct tx2_attr_set {
	struct tx2_port_attrs ports[TX2_FRAME_PORTS];
	uint32_t length[TX2_GET_COUNT];
	unsigned requests, receipts, released, completed;
	uint32_t last_len, last_ack, last_status;
	uint16_t last_tag;
	uint8_t last_attr;
	bool attempted, valid;
};

struct tx2_attr_ops {
	int (*check)(void *);
	int (*read)(void *, unsigned, uint32_t *);
	int (*send)(void *, uint16_t, unsigned);
	int (*wait)(void *, uint32_t);
	int (*receipt)(void *);
};

/* No arbitrary opcode, parameter, dev_id or tag in a request. */
static inline int
tx2_get_request(uint16_t tag, unsigned attr, uint32_t req[8])
{
	unsigned i;

	if (attr != TX2_GET_STATE && attr != TX2_GET_MAC &&
	    attr != TX2_GET_TYPE && attr != TX2_GET_KSETTINGS)
		return (EINVAL);
	for (i = 0; i < TX2_FRAME_PORTS; i++)
		if (tx2_ports_hypothesis[i] == tag)
			break;
	if (i == TX2_FRAME_PORTS)
		return (EINVAL);
	req[0] = 4;
	req[1] = attr;
	req[2] = tag;
	for (i = 3; i < 8; i++)
		req[i] = 0;
	return (0);
}

/*
 * The firmware can rewrite the request's port and dev_id in place.
 * The first held Port1 MTU response on the XGS 4500r1 changed only
 * words 2 and 3 from 0x8446,0 to 4,2. Check both fields as a pair.
 * Before posting, all eight words must always match the original.
 */
static inline bool
tx2_attr_owned(const uint32_t sent[8], const uint32_t live[8], bool replying)
{
	unsigned i;

	if (sent == NULL || live == NULL || (sent[0] != 3 && sent[0] != 4) || sent[3] != 0)
		return (false);
	for (i = 0; i < TX2_FRAME_PORTS; i++)
		if (sent[2] == tx2_ports_hypothesis[i])
			break;
	if (i == TX2_FRAME_PORTS)
		return (false);
	for (i = 0; i < 8; i++)
		if (i != 2 && i != 3 && sent[i] != live[i])
			return (false);
	if (live[2] == sent[2] && live[3] == 0)
		return (true);
	return (replying && (sent[2] & 0x8000) != 0 &&
	    live[2] == ((sent[2] >> 8) & 0x3f) && live[3] == ((sent[2] >> 5) & 7));
}

/* The host reserves the full 256-byte union after the response header.
 * Some servers return just the parameter, with or without word padding.
 * Decode only the named fields and never consume padding.
 */
static inline unsigned
tx2_get_size(unsigned attr)
{
	switch (attr) {
	case TX2_GET_MAC:
		return (14);
	case TX2_GET_TYPE:
	case TX2_GET_STATE:
		return (9);
	case TX2_GET_KSETTINGS:
		return (17);
	default:
		return (0);
	}
}

static inline int
tx2_get_decode(struct tx2_port_attrs *port, unsigned attr, const uint32_t *words, uint32_t size)
{
	unsigned need = tx2_get_size(attr);

	if (need == 0 || (size != need && size != ((need + 3) & ~3U) && size != TX2_GET_MAX_REPLY))
		return (EMSGSIZE);
	if (words[0] != TX2_NWA_ACK || words[1] != 0)
		return (EPROTO);
	switch (attr) {
	case TX2_GET_MAC:
		for (unsigned i = 0; i < 6; i++)
			port->mac[i] = words[2 + i / 4] >> (8 * (i % 4));
		break;
	case TX2_GET_TYPE:
		port->type = words[2];
		break;
	case TX2_GET_STATE:
		port->state = words[2];
		break;
	case TX2_GET_KSETTINGS:
		port->autoneg = words[2];
		port->speed = words[3];
		port->duplex = words[4];
		break;
	default:
		return (EINVAL);
	}
	port->fields++;
	return (0);
}

/* A valid reply may still contain no usable address, e.g. a port down. */
static inline bool
tx2_get_unique_mac(const struct tx2_attr_set *set, unsigned slot)
{
	const uint8_t *mac;
	unsigned j;

	if (slot >= TX2_FRAME_PORTS || set->ports[slot].fields == 0)
		return (false);
	mac = set->ports[slot].mac;
	if (mac[0] & 1)
		return (false);
	for (j = 0; j < 6 && mac[j] == 0; j++)
		;
	if (j == 6)
		return (false);
	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		if (i == slot || set->ports[i].fields == 0)
			continue;
		for (j = 0; j < 6 && mac[j] == set->ports[i].mac[j]; j++)
			;
		if (j == 6)
			return (false);
	}
	return (true);
}

static inline int
tx2_get_one(struct tx2_attr_set *set, struct tx2_port_attrs *port, unsigned attr,
    const struct tx2_attr_ops *ops, void *arg)
{
	uint32_t response[5] = { 0 }, word;
	unsigned need = tx2_get_size(attr);
	int error;

	if (need == 0 || set->requests >= TX2_FRAME_PORTS * TX2_GET_COUNT ||
	    ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 2 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 0 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != 0)
		return (EBUSY);
	set->last_tag = port->tag;
	set->last_attr = attr;
	set->last_len = set->last_ack = set->last_status = 0;
	set->attempted = true;
	set->requests++;
	if (ops->send(arg, port->tag, attr) != 0)
		return (EIO);
	error = ops->wait(arg, 1);
	if (error != 0)
		return (error);
	if (ops->read(arg, TX2_MB_REPLY_LEN, &set->last_len))
		return (EIO);
	/* A short negative ACK may have just the two header words. */
	if (set->last_len >= 8 && set->last_len <= TX2_GET_MAX_REPLY) {
		unsigned count = set->last_len >= need ? (need + 3) / 4 : 2;

		for (unsigned i = 0; i < count; i++) {
			if (ops->read(arg, TX2_GET_REPLY + i * 4, &response[i])) {
				error = EIO;
				break;
			}
		}
	}
	set->last_ack = response[0];
	set->last_status = response[1];
	/* Release our response before interpreting it, including on an error. */
	if (ops->check(arg) || ops->read(arg, TX2_MB_TURN, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_STATUS, &word) || word != 1 ||
	    ops->read(arg, TX2_MB_REPLY_LEN, &word) || word != set->last_len ||
	    ops->receipt(arg))
		return (EIO);
	set->receipts++;
	if (ops->wait(arg, 0) != 0)
		return (ETIMEDOUT);
	set->released++;
	if (error != 0)
		return (error);
	return (tx2_get_decode(port, attr, response, set->last_len));
}

static inline int
tx2_attrs_once(struct tx2_attr_set *set, const struct tx2_nwa_init *list,
    const struct tx2_attr_ops *ops, void *arg)
{
	static const unsigned attrs[TX2_GET_COUNT] = {
		TX2_GET_MAC, TX2_GET_TYPE, TX2_GET_STATE, TX2_GET_KSETTINGS
	};
	int error;

	if (set->attempted)
		return (EALREADY);
	if (tx2_ports_check(list) != TX2_PORTS_OK || list->mux_count != 1)
		return (EPROTO);
	for (unsigned j = 0; j < TX2_GET_COUNT; j++) {
		for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
			struct tx2_port_attrs *port = &set->ports[i];

			/* The complete tag set was checked first. No jack binding. */
			port->tag = tx2_ports_hypothesis[i];
			error = tx2_get_one(set, port, attrs[j], ops, arg);
			if (error != 0)
				return (error);
			set->length[j] = set->last_len;
			set->completed++;
		}
	}
	if (ops->check(arg))
		return (EIO);
	set->valid = true;
	return (0);
}

#endif
