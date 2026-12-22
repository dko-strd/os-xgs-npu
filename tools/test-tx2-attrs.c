/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic NetAgent GETs only. No device I/O or jack assignments.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_attrs.h"

/* Specify order, lengths and register offsets independently of the driver. */
static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};
static const unsigned attrs[4] = { 3, 10, 0, 0x55 };
static const unsigned lengths[3][4] = {
	{ 14, 9, 9, 17 }, { 16, 12, 12, 20 }, { 264, 264, 264, 264 }
};
static const unsigned words[4] = { 4, 3, 3, 5 };

/* Group by how far the failed GET may proceed, for the counters below. */
enum fault {
	NONE, GUARD, BUSY_TURN, BUSY_STATUS, STALE_LENGTH,
	SEND, NO_REPLY, NO_LENGTH, REPLACED, LOST_TURN, LOST_STATUS, LENGTH_CHANGED,
	RECEIPT, NO_RELEASE,
	READ_ERROR, TRUNCATED, SHORT_NACK, OVERSIZE, BAD_ACK, BAD_STATUS
};

struct fake {
	enum { IDLE, SENT, HELD, ACKED } phase;
	enum fault fault;
	unsigned at, format, checks, sends, receipts, released, reads;
	uint32_t len, reply[5];
};

static bool
fails(const struct fake *f, enum fault fault)
{
	return (f->released == f->at && f->fault == fault);
}

static int
check(void *arg)
{
	struct fake *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	f->checks++;
	return (fails(f, f->phase == IDLE ? GUARD : REPLACED) ? EIO : 0);
}

static int
read_word(void *arg, unsigned off, uint32_t *value)
{
	struct fake *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	if (f->phase == IDLE) {
		switch (off) {
		case 0x18: *value = fails(f, BUSY_TURN) ? 0 : 2; break;
		case 0x20: *value = fails(f, BUSY_STATUS); break;
		case 0x24: *value = fails(f, STALE_LENGTH) ? 2020 : 0; break;
		default: assert(0);
		}
		return (0);
	}
	switch (off) {
	case 0x18: *value = fails(f, LOST_TURN) ? 2 : 1; break;
	case 0x20: *value = fails(f, LOST_STATUS) ? 0 : 1; break;
	case 0x24:
		if (fails(f, NO_LENGTH))
			return (EIO);
		*value = f->len + (fails(f, LENGTH_CHANGED) && f->reads != 0);
		break;
	default:
		/* Even a full union must not cause reads past the named fields. */
		assert(off == 0x54 + f->reads * 4);
		assert(f->len >= 8 && f->len <= 264);
		assert(f->reads < (f->len == 8 ? 2 : words[f->released / 12]));
		if (fails(f, READ_ERROR) && f->reads == 2)
			return (EIO);
		*value = f->reply[f->reads++];
	}
	return (0);
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct fake *f = arg;
	unsigned slot = f->released % 12, group = f->released / 12;
	uint32_t request[8];

	assert(f->phase == IDLE && f->sends == f->released && f->sends < 48);
	assert(tag == tags[slot] && attr == attrs[group]);
	memset(request, 0xff, sizeof(request));
	assert(tx2_get_request(tag, attr, request) == 0);
	assert(request[0] == 4 && request[1] == attr && request[2] == tag);
	for (unsigned i = 3; i < 8; i++)
		assert(request[i] == 0);
	f->sends++;
	f->phase = SENT;
	f->reads = 0;
	f->len = lengths[f->format][group];
	if (fails(f, TRUNCATED)) f->len = 7;
	if (fails(f, SHORT_NACK)) f->len = 8;
	if (fails(f, OVERSIZE)) f->len = UINT32_MAX;
	f->reply[0] = fails(f, BAD_ACK) ? 0x13 : 0x14;
	f->reply[1] = fails(f, BAD_STATUS) || fails(f, SHORT_NACK) ? 7 : 0;
	/* Poison the unused bytes of the final word and alignment holes. */
	switch (attr) {
	case 3:
		f->reply[2] = 0x33221102;
		f->reply[3] = 0xaa550044 | (slot << 8);
		break;
	case 10: f->reply[2] = 0xdeadbe00 | (slot + 1); break;
	case 0: f->reply[2] = 0xdeadbe00 | (slot & 1); break;
	case 0x55:
		f->reply[2] = 0xdeadbe00 | (slot & 1);
		f->reply[3] = 0x12340000 + slot;
		f->reply[4] = 0xdeadbe00 | (1 - (slot & 1));
		break;
	default: assert(0);
	}
	return (fails(f, SEND) ? EIO : 0);
}

static int
wait_status(void *arg, uint32_t status)
{
	struct fake *f = arg;

	if (status == 1) {
		assert(f->phase == SENT);
		if (fails(f, NO_REPLY))
			return (ETIMEDOUT);
		f->phase = HELD;
	} else {
		assert(status == 0 && f->phase == ACKED);
		if (fails(f, NO_RELEASE))
			return (ETIMEDOUT);
		f->released++;
		f->phase = IDLE;
	}
	return (0);
}

static int
receipt(void *arg)
{
	struct fake *f = arg;

	assert(f->phase == HELD && f->receipts == f->released);
	assert(f->checks == 2 * f->sends);
	if (fails(f, TRUNCATED) || fails(f, OVERSIZE))
		assert(f->reads == 0);
	else if (fails(f, SHORT_NACK) || fails(f, READ_ERROR))
		assert(f->reads == 2);
	else
		assert(f->reads == words[f->released / 12]);
	f->receipts++;
	f->phase = ACKED;
	return (fails(f, RECEIPT) ? EIO : 0);
}

static const struct tx2_attr_ops ops = { check, read_word, send_get, wait_status, receipt };

static void
test_complete(const struct tx2_nwa_init *list, unsigned format)
{
	struct fake f = { .format = format };
	struct tx2_attr_set set = { 0 };

	assert(tx2_attrs_once(&set, list, &ops, &f) == 0);
	assert(f.sends == 48 && f.receipts == 48 && f.released == 48 && f.checks == 97);
	assert(set.attempted && set.valid && set.requests == 48 && set.completed == 48);
	assert(set.receipts == 48 && set.released == 48);
	assert(set.last_tag == 4 && set.last_attr == 0x55 && set.last_len == lengths[format][3]);
	assert(set.last_ack == 0x14 && set.last_status == 0);
	for (unsigned i = 0; i < 4; i++)
		assert(set.length[i] == lengths[format][i]);
	for (unsigned i = 0; i < 12; i++) {
		const struct tx2_port_attrs *p = &set.ports[i];
		const uint8_t mac[6] = { 2, 0x11, 0x22, 0x33, 0x44, i };

		assert(p->fields == 4 && p->tag == tags[i]);
		assert(memcmp(p->mac, mac, sizeof(mac)) == 0 && tx2_get_unique_mac(&set, i));
		assert(p->type == i + 1 && p->state == (i & 1));
		assert(p->autoneg == (i & 1) && p->duplex == 1 - (i & 1));
		assert(p->speed == 0x12340000 + i);
	}
	assert(tx2_attrs_once(&set, list, NULL, NULL) == EALREADY && set.valid);
}

static void
test_failure(const struct tx2_nwa_init *list, unsigned at, enum fault fault, int expected)
{
	struct fake f = { .fault = fault, .at = at };
	struct tx2_attr_set set = { 0 };

	assert(tx2_attrs_once(&set, list, &ops, &f) == expected);
	assert(!set.valid && set.completed == at);
	assert(set.requests == at + (fault >= SEND) && f.sends == set.requests);
	assert(f.receipts == at + (fault >= RECEIPT));
	assert(set.receipts == at + (fault >= NO_RELEASE));
	assert(set.released == at + (fault >= READ_ERROR) && f.released == set.released);
	for (unsigned i = 0; i < 12; i++)
		assert(set.ports[i].fields == at / 12 + (i < at % 12));
	if (fault >= SEND) {
		assert(set.last_tag == tags[at % 12] && set.last_attr == attrs[at / 12]);
		if (fault == SEND || fault == NO_REPLY || fault == NO_LENGTH)
			assert(!set.last_len && !set.last_ack && !set.last_status);
		if (fault == SHORT_NACK)
			assert(set.last_len == 8 && set.last_ack == 0x14 && set.last_status == 7);
		if (fault == BAD_ACK)
			assert(set.last_ack == 0x13);
		if (fault == BAD_STATUS)
			assert(set.last_status == 7);
	}
	assert(set.attempted == (f.sends != 0));
	if (set.attempted)
		assert(tx2_attrs_once(&set, list, NULL, NULL) == EALREADY);
}

static void
test_rejections(struct tx2_nwa_init list)
{
	struct tx2_attr_set set = { 0 };
	struct fake f = { 0 };
	uint32_t req[8], reply[5] = { 0x14 };

	assert(tx2_get_request(0x0103, 3, req) == EINVAL);
	assert(tx2_get_request(0x8c46, 3, req) == EINVAL);
	assert(tx2_get_request(0x8446, 4, req) == EINVAL);
	assert(tx2_get_request(3, 0x103, req) == EINVAL);
	assert(tx2_get_one(&set, &set.ports[0], 4, &ops, &f) == EBUSY);
	set.requests = 48;
	assert(tx2_get_one(&set, &set.ports[0], 3, &ops, &f) == EBUSY);
	set.requests = 0;
	for (unsigned j = 0; j < 4; j++) {
		for (unsigned len = 0; len <= 265; len++) {
			struct tx2_port_attrs p = { 0 };
			bool ok = len == lengths[0][j] || len == lengths[1][j] || len == 264;

			assert(tx2_get_decode(&p, attrs[j], reply, len) == (ok ? 0 : EMSGSIZE));
			assert(p.fields == (unsigned)ok);
		}
	}
	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag ^= 0x1000;
		assert(tx2_attrs_once(&set, &list, &ops, &f) == EPROTO);
		list.ports[i].tag ^= 0x1000;
	}
	list.mux_count = 0;
	assert(tx2_attrs_once(&set, &list, &ops, &f) == EPROTO);
	list.mux_count = 2;
	assert(tx2_attrs_once(&set, &list, &ops, &f) == EPROTO);
	list.mux_count = 1;
	list.ports[0].tag = list.ports[1].tag;
	assert(tx2_attrs_once(&set, &list, &ops, &f) == EPROTO);
	assert(!set.attempted && !set.valid && !f.checks && !f.sends);
}

static void
test_mac(void)
{
	struct tx2_attr_set set = { 0 };
	struct tx2_port_attrs *p = &set.ports[0];

	assert(!tx2_get_unique_mac(&set, 12));
	p->mac[5] = 1;
	assert(!tx2_get_unique_mac(&set, 0));
	p->fields = 1;
	assert(tx2_get_unique_mac(&set, 0));
	set.ports[11] = *p;
	assert(!tx2_get_unique_mac(&set, 0) && !tx2_get_unique_mac(&set, 11));
	set.ports[11].fields = 0;
	assert(tx2_get_unique_mac(&set, 0));
	p->mac[5] = 0;
	assert(!tx2_get_unique_mac(&set, 0));
	p->mac[0] = 1;
	assert(!tx2_get_unique_mac(&set, 0));
	memset(p->mac, 0xff, sizeof(p->mac));
	assert(!tx2_get_unique_mac(&set, 0));
}

static void
test_in_place(void)
{
	uint32_t sent[8] = { 3, 2, 0x8446, 0, 1500 }, live[8];

	for (unsigned i = 0; i < 12; i++) {
		if (i != 0)
			assert(tx2_get_request(tags[i], TX2_GET_STATE, sent) == 0);
		memcpy(live, sent, sizeof(live));
		assert(tx2_attr_owned(sent, live, false) && tx2_attr_owned(sent, live, true));
		if (i < 8) {
			live[2] = i + 4;
			live[3] = 2;
			assert(!tx2_attr_owned(sent, live, false) && tx2_attr_owned(sent, live, true));
		}
		for (unsigned j = 0; j < 256; j++) {
			live[j / 32] ^= 1U << (j & 31);
			assert(!tx2_attr_owned(sent, live, true));
			live[j / 32] ^= 1U << (j & 31);
		}
	}
	sent[2] = live[2] = 0x8c46;
	assert(!tx2_attr_owned(sent, live, true));
}

int
main(void)
{
	struct tx2_nwa_init list = { .count = 14, .mux_count = 1 };

	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag = tags[11 - i];
		list.ports[i].flags = 1;
	}
	list.ports[12].tag = 0x8c46;
	list.ports[13].tag = 6;
	list.ports[13].flags = 3;
	test_in_place();
	test_rejections(list);
	test_mac();
	for (unsigned i = 0; i < 3; i++)
		test_complete(&list, i);
	for (unsigned i = 0; i < 48; i++) {
		for (enum fault fault = GUARD; fault <= BAD_STATUS; fault++) {
			int error = EIO;

			if (fault <= STALE_LENGTH)
				error = EBUSY;
			if (fault == NO_REPLY || fault == NO_RELEASE)
				error = ETIMEDOUT;
			if (fault == TRUNCATED || fault == SHORT_NACK || fault == OVERSIZE)
				error = EMSGSIZE;
			if (fault == BAD_ACK || fault == BAD_STATUS)
				error = EPROTO;
			test_failure(&list, i, fault, error);
		}
	}
	test_failure(&list, 48, GUARD, EIO);
	return (0);
}
