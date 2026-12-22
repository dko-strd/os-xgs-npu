/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 snapshots. No real addresses, link events or mailbox.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_link.h"

static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};
static struct tx2_nwa_init list;
static struct tx2_attr_set inventory = {
	.length = { 16, 12, 12, 20 },
	.requests = 48, .receipts = 48, .released = 48, .completed = 48,
	.attempted = true, .valid = true
};

static void
init_profile(void)
{
	static const uint16_t records[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};
	uint8_t reply[2020] = { [0] = 0x14, [8] = 18, [2012] = 1 };

	for (unsigned i = 0; i < 18; i++) {
		uint8_t *p = reply + 12 + 20 * i;

		p[0] = records[i];
		p[1] = records[i] >> 8;
		p[2] = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);
		p[4] = 0xde;
		p[5] = 0x23;
	}
	assert(tx2_nwa_parse_init(reply, sizeof(reply), &list));
	for (unsigned i = 0; i < 12; i++) {
		struct tx2_port_attrs *p = &inventory.ports[i];

		p->tag = tags[i];
		p->mac[0] = 2;
		p->mac[5] = i;
		p->fields = 4;
		p->type = i < 8 ? 0 : 3;
	}
	assert(tx2_link_profile(&list, &inventory));
}

enum fault { NONE, SEND, TIMEOUT, REPLACED, RECEIPT, NO_RELEASE, BAD_ACK, BAD_SIZE, BAD_DATA };

struct fake {
	enum { IDLE, SENT, HELD, ACKED } phase;
	enum fault fault;
	unsigned at, sends, receipts, released, reads;
	unsigned state_mask, speed_mask, duplex_mask, auto_mask;
	uint32_t len, words[5];
};

static bool
fails(const struct fake *f, enum fault fault)
{
	return (f->fault == fault && f->released == f->at);
}

static int
check(void *arg)
{
	struct fake *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	return (f->phase == HELD && fails(f, REPLACED) ? ENXIO : 0);
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct fake *f = arg;
	unsigned slot = f->sends % 12, bit = f->sends < 24 ? 0 : 1U << slot;
	uint32_t msg[8];

	assert(f->phase == IDLE && f->sends == f->released && f->sends < 48);
	assert(tag == tags[slot] && attr == (f->sends % 24 < 12 ? 0 : 0x55));
	assert(tx2_get_request(tag, attr, msg) == 0);
	assert(msg[0] == 4 && msg[1] == attr && msg[2] == tag);
	for (unsigned i = 3; i < 8; i++)
		assert(msg[i] == 0);
	f->sends++;
	f->phase = SENT;
	f->reads = 0;
	f->len = fails(f, BAD_SIZE) ? 264 : (attr == 0 ? 12 : 20);
	f->words[0] = fails(f, BAD_ACK) ? 0x15 : 0x14;
	f->words[1] = 0;
	if (attr == 0)
		f->words[2] = (bit & f->state_mask) != 0;
	else {
		f->words[2] = (slot < 8) ^ ((bit & f->auto_mask) != 0);
		f->words[3] = (bit & f->speed_mask) ? 1000 : (slot < 8 ? 0 : 10000);
		f->words[4] = (slot >= 8) ^ ((bit & f->duplex_mask) != 0);
	}
	if (fails(f, BAD_DATA))
		f->words[2] = 2;
	return (fails(f, SEND) ? EIO : 0);
}

static int
read_word(void *arg, unsigned off, uint32_t *value)
{
	struct fake *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	switch (off) {
	case 0x18: *value = f->phase == IDLE ? 2 : 1; break;
	case 0x20: *value = f->phase == HELD; break;
	case 0x24: *value = f->phase == IDLE ? 0 : f->len; break;
	default:
		assert(f->phase == HELD && off == 0x54 + f->reads * 4);
		assert(f->reads < (f->released % 24 < 12 ? 3U : 5U));
		*value = f->words[f->reads++];
	}
	return (0);
}

static int
wait_status(void *arg, uint32_t status)
{
	struct fake *f = arg;

	if (status == 1) {
		assert(f->phase == SENT);
		if (fails(f, TIMEOUT))
			return (ETIMEDOUT);
		f->phase = HELD;
	} else {
		assert(status == 0 && f->phase == ACKED);
		if (fails(f, NO_RELEASE))
			return (ETIMEDOUT);
		f->phase = IDLE;
		f->released++;
	}
	return (0);
}

static int
receipt(void *arg)
{
	struct fake *f = arg;

	assert(f->phase == HELD && f->receipts == f->released);
	assert(f->reads == (f->released % 24 < 12 ? 3U : 5U));
	f->phase = ACKED;
	f->receipts++;
	return (fails(f, RECEIPT) ? EIO : 0);
}

static const struct tx2_attr_ops ops = { check, read_word, send_get, wait_status, receipt };

static void
test_pair(struct fake f)
{
	struct tx2_link_scan scan = { 0 };
	unsigned settings = f.auto_mask | f.duplex_mask | f.speed_mask;

	assert(tx2_link_once(&scan, 2, &list, &inventory, &ops, &f) == EINVAL);
	assert(tx2_link_once(&scan, 1, &list, &inventory, &ops, &f) == 0);
	assert(scan.completed == 1 && scan.attempted && !scan.stopped && f.released == 24);
	assert(!tx2_link_port1(&scan, true, false, true));
	assert(tx2_link_once(&scan, 1, NULL, NULL, NULL, NULL) == EALREADY);
	assert(tx2_link_once(&scan, 2, &list, &inventory, &ops, &f) == 0);
	assert(tx2_link_once(&scan, 2, NULL, NULL, NULL, NULL) == EALREADY);
	assert(scan.completed == 2 && !scan.stopped && f.released == 48);
	for (unsigned j = 0; j < 2; j++) {
		const struct tx2_attr_set *s = &scan.sample[j];

		assert(s->valid && s->requests == 24 && s->receipts == 24 && s->released == 24);
		assert(s->completed == 24 && s->length[2] == 12 && s->length[3] == 20);
		for (unsigned i = 0; i < 12; i++)
			assert(s->ports[i].tag == tags[i] && s->ports[i].fields == 2);
	}
	assert(scan.state_changed == f.state_mask && scan.settings_changed == settings);
	for (unsigned i = 0; i < 8; i++)
		assert(tx2_link_port1(&scan, i & 4, i & 2, i & 1) ==
		    (i == 5 && (settings | f.state_mask) == 1));
}

static void
test_failure(unsigned at, enum fault fault)
{
	struct tx2_link_scan scan = { 0 };
	struct fake f = { .at = at, .fault = fault };
	unsigned step = at / 24 + 1;
	int error;

	if (step == 2)
		assert(tx2_link_once(&scan, 1, &list, &inventory, &ops, &f) == 0);
	error = tx2_link_once(&scan, step, &list, &inventory, &ops, &f);
	assert(error == (fault == TIMEOUT || fault == NO_RELEASE ? ETIMEDOUT :
	    (fault >= BAD_ACK ? EPROTO : EIO)));
	assert(scan.attempted && scan.stopped && scan.completed == step - 1);
	assert(!scan.sample[step - 1].valid && !tx2_link_port1(&scan, true, false, true));
	assert(f.sends == at + 1 && f.receipts == at + (fault >= RECEIPT));
	assert(f.released == at + (fault >= BAD_ACK));
	assert(tx2_link_once(&scan, 1, NULL, NULL, NULL, NULL) == EALREADY);
	assert(tx2_link_once(&scan, 2, NULL, NULL, NULL, NULL) == EALREADY);
}

static void
test_profile(void)
{
	struct tx2_nwa_init other = list;
	struct tx2_attr_set a = inventory;
	struct tx2_link_scan scan = { 0 };
	struct fake f = { 0 };

	other.count--;
	assert(!tx2_link_profile(&other, &a));
	other = list;
	other.ports[0].tag = 7;
	assert(!tx2_link_profile(&other, &a));
	other = list;
	other.ports[3].max_mtu--;
	assert(!tx2_link_profile(&other, &a));
	other = list;
	other.version = 0xaaaa0001;
	assert(!tx2_link_profile(&other, &a));
	other = list;
	other.ports[8].flags = 3;
	assert(!tx2_link_profile(&other, &a));
	for (unsigned i = 0; i < 12; i++) {
		a = inventory;
		a.ports[i].type ^= 3;
		assert(!tx2_link_profile(&list, &a));
		a = inventory;
		a.ports[i].fields--;
		assert(!tx2_link_profile(&list, &a));
		a = inventory;
		a.ports[i].tag ^= 0x100;
		assert(!tx2_link_profile(&list, &a));
		a = inventory;
		a.ports[i].mac[5] = (i + 1) % 12;
		assert(!tx2_link_profile(&list, &a));
		a.ports[i].mac[0] = 1;
		assert(!tx2_link_profile(&list, &a));
		memset(a.ports[i].mac, 0, 6);
		assert(!tx2_link_profile(&list, &a));
	}
	a = inventory;
	a.released--;
	assert(!tx2_link_profile(&list, &a));
	a = inventory;
	a.valid = false;
	assert(tx2_link_once(&scan, 1, &list, &a, &ops, &f) == EPROTO);
	assert(!scan.attempted && scan.stopped && f.sends == 0);
	scan = (struct tx2_link_scan){ 0 };
	assert(tx2_link_once(&scan, 1, &list, &inventory, &ops, &f) == 0);
	a = inventory;
	assert(tx2_link_once(&scan, 2, &list, &a, &ops, &f) == EPROTO);
	assert(scan.stopped && f.sends == 24);
}

int
main(void)
{
	init_profile();
	test_profile();
	test_pair((struct fake){ 0 });
	for (unsigned i = 0; i < 12; i++) {
		test_pair((struct fake){ .state_mask = 1U << i });
		test_pair((struct fake){ .auto_mask = 1U << i });
		test_pair((struct fake){ .duplex_mask = 1U << i });
		test_pair((struct fake){ .state_mask = 1, .speed_mask = 1U << i });
	}
	for (unsigned i = 0; i < 48; i++)
		for (enum fault fault = SEND; fault <= BAD_DATA; fault++)
			test_failure(i, fault);
	return (0);
}
