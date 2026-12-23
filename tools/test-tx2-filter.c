/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic front-port SETs and mailbox replies. No I/O or hardware claims.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_filter.h"

static const struct tx2_nwa_port port = {
	.tag = 0x8446, .flags = 1, .multicast_limit = 1, .mac_limit = 2
};
static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};

/* Fixed little-endian bytes. Check all reserved bytes and both MAC words. */
static const uint8_t expected[][32] = {
	[TX2_FILTER_JOIN] = { 3, [4] = 0x49, [8] = 0x46, 0x84, [16] = 0x33, 0x33, 0xff, 0, 0, 1 },
	[TX2_FILTER_LEAVE] = { 3, [4] = 0x4a, [8] = 0x46, 0x84, [16] = 0x33, 0x33, 0xff, 0, 0, 1 },
	[TX2_FILTER_ON] = { 3, [4] = 0x46, [8] = 0x46, 0x84, [16] = 1 },
	[TX2_FILTER_OFF] = { 3, [4] = 0x46, [8] = 0x46, 0x84 }
};

static void
encoding(enum tx2_filter_op op, const uint32_t *msg)
{
	for (unsigned i = 0; i < 32; i++)
		assert((uint8_t)(msg[i / 4] >> (8 * (i % 4))) == expected[op][i]);
}

static void
limits(void)
{
	static const uint16_t limits[] = { 0, 1, 2, 65534, 65535 };
	struct tx2_nwa_port p = port;
	struct tx2_filter f = { 0 };
	uint32_t msg[8];

	assert(!tx2_filter_room(NULL));
	assert(tx2_filter_request(NULL, &p, TX2_FILTER_JOIN, msg) == EINVAL);
	assert(tx2_filter_request(&f, NULL, TX2_FILTER_JOIN, msg) == EINVAL);
	assert(tx2_filter_request(&f, &p, TX2_FILTER_JOIN, NULL) == EINVAL);
	assert(tx2_filter_request(&f, &p, 0, msg) == EINVAL);
	assert(tx2_filter_request(&f, &p, 5, msg) == EINVAL);
	assert(tx2_filter_request(&f, &p, 32, msg) == EINVAL);
	for (unsigned op = TX2_FILTER_JOIN; op <= TX2_FILTER_OFF; op++) {
		f.active = op == TX2_FILTER_LEAVE ? TX2_FILTER_JOIN :
		    op == TX2_FILTER_OFF ? TX2_FILTER_ON : 0;
		memset(msg, 0xff, sizeof(msg));
		assert(tx2_filter_request(&f, &port, op, msg) == 0);
		encoding(op, msg);
		for (unsigned bit = 0; bit < 16; bit++) {
			p = port;
			p.tag ^= 1U << bit;
			assert(tx2_filter_request(&f, &p, op, msg) == EINVAL);
			p = port;
			p.flags ^= 1U << bit;
			assert(tx2_filter_request(&f, &p, op, msg) == EINVAL);
		}
		for (unsigned i = 0; i < 5; i++) {
			for (unsigned j = 0; j < 5; j++) {
				bool room = i >= 1 && i <= 3 && j >= 2 && j <= 3;

				p = port;
				p.multicast_limit = limits[i];
				p.mac_limit = limits[j];
				assert(tx2_filter_room(&p) == room);
				/* All-multicast has no per-address slot requirement. */
				assert(tx2_filter_request(&f, &p, op, msg) ==
				    (room || op >= TX2_FILTER_ON ? 0 : EPERM));
			}
		}
	}
	f = (struct tx2_filter){ .posted = 1 };
	assert(tx2_filter_request(&f, &port, TX2_FILTER_JOIN, msg) == EBUSY);
	f.receipts = 1;
	assert(tx2_filter_request(&f, &port, TX2_FILTER_JOIN, msg) == EBUSY);
	f.released = 1;
	f.error = EIO;
	assert(tx2_filter_request(&f, &port, TX2_FILTER_JOIN, msg) == EBUSY);
}

/* Check read order and inject one failure or inconsistent word at a time. */
enum step {
	IDLE, TURN, STATUS, LENGTH, POST, WAIT,
	HELD, SIZE, ACK, RC, OWNER, READY, SIZE2, ACK2, RC2, RECEIPT, RELEASE,
	FINAL, TURN2, STATUS2, LENGTH2, DONE
};

struct bus {
	const struct tx2_filter *f;
	enum tx2_filter_op op;
	enum step step, fault;
	uint32_t rc;
	int error;
	unsigned jack;
	uint32_t sent[8];
	bool wrong_owner;
};

static int
check(void *arg)
{
	struct bus *b = arg;
	enum step step = b->step++;

	assert(step == IDLE || step == HELD || step == FINAL);
	return (step == b->fault ? EIO : 0);
}

static int
read_word(void *arg, unsigned off, uint32_t *value)
{
	struct bus *b = arg;
	enum step step = b->step++;

	switch (step) {
	case TURN:
	case TURN2:
	case OWNER:
		assert(off == 0x18);
		*value = step == OWNER ? 1 : 2;
		break;
	case STATUS:
	case STATUS2:
	case READY:
		assert(off == 0x20);
		*value = step == READY;
		break;
	case LENGTH:
	case LENGTH2:
	case SIZE:
	case SIZE2:
		assert(off == 0x24);
		*value = step == SIZE || step == SIZE2 ? 8 : 0;
		break;
	case ACK:
	case ACK2:
		assert(off == 0x54);
		*value = 0x14;
		break;
	case RC:
	case RC2:
		assert(off == 0x58);
		*value = b->rc;
		break;
	default:
		assert(0);
	}
	if (step == b->fault) {
		*value ^= 1;
		return (b->error);
	}
	return (0);
}

static int
post(void *arg, const uint32_t *msg)
{
	struct bus *b = arg;

	assert(b->step++ == POST);
	assert(b->f->error != 0 && (b->f->used & (1U << b->op)));
	if (b->jack) {
		uint32_t baseline[8];

		assert(b->jack <= 12 && b->f->jack == b->jack && msg[2] == tags[b->jack - 1]);
		memcpy(b->sent, msg, sizeof(b->sent));
		memcpy(baseline, msg, sizeof(baseline));
		baseline[2] = port.tag;
		encoding(b->op, baseline);
		assert(tx2_attr_owned(b->sent, msg, false));
	} else
		encoding(b->op, msg);
	return (b->fault == POST ? b->error : 0);
}

static int
wait_for(void *arg, uint32_t status)
{
	struct bus *b = arg;
	enum step step = b->step++;

	assert(step == (status == 1 ? WAIT : RELEASE) && status <= 1);
	return (b->fault == step ? b->error : 0);
}

static int
receipt(void *arg)
{
	struct bus *b = arg;

	assert(b->step++ == RECEIPT);
	assert(b->f->posted == b->f->receipts + 1);
	if (b->jack) {
		uint32_t live[8];

		memcpy(live, b->sent, sizeof(live));
		if (b->jack <= 8) {
			live[2] = b->jack + 3;
			live[3] = 2;
			assert(!tx2_attr_owned(b->sent, live, false));
		}
		if (b->wrong_owner)
			live[3] ^= 2;
		if (!tx2_attr_owned(b->sent, live, true))
			return (EPROTO);
	}
	return (b->fault == RECEIPT ? b->error : 0);
}

static const struct tx2_attr_ops ops = {
	.check = check, .read = read_word, .wait = wait_for, .receipt = receipt
};

static int
run(struct tx2_filter *f, enum tx2_filter_op op, struct bus *b)
{
	b->op = op;
	b->f = f;
	return (tx2_filter_once(f, &port, op, &ops, post, b));
}

static void
blocked(struct tx2_filter *f, enum tx2_filter_op op, int error)
{
	struct bus b = { .fault = DONE };
	struct tx2_filter old = *f;

	assert(run(f, op, &b) == error && b.step == IDLE);
	assert(memcmp(f, &old, sizeof(old)) == 0);
}

static void
exchange(struct tx2_filter *f, enum tx2_filter_op op, uint32_t rc, unsigned active)
{
	struct bus b = { .fault = DONE, .rc = rc };
	unsigned posted = f->posted;

	assert(run(f, op, &b) == (rc ? EOPNOTSUPP : 0));
	assert(b.step == DONE && f->posted == posted + 1);
	assert(f->posted == f->receipts && f->receipts == f->released);
	assert(f->last_ack == 0x14 && f->last_len == 8 && f->last_rc == rc);
	assert(f->error == 0 && f->active == active);
	blocked(f, op, EBUSY);
}

static void
group_blocked(struct tx2_filter *f, const struct tx2_nwa_port *caps, unsigned jack,
    enum tx2_filter_op op, int error)
{
	struct bus b = { .fault = DONE };
	struct tx2_filter old = *f;
	uint32_t msg[8];

	assert(tx2_filter_group_request(f, caps, jack, op, msg) == error);
	assert(tx2_filter_group_once(f, caps, jack, op, &ops, post, &b) == error);
	assert(b.step == IDLE && memcmp(f, &old, sizeof(old)) == 0);
}

static void
group_exchange(struct tx2_filter *f, const struct tx2_nwa_port *caps, unsigned jack,
    enum tx2_filter_op op, uint32_t rc)
{
	struct bus b = { .fault = DONE, .rc = rc, .jack = jack, .f = f, .op = op };
	unsigned posted = f->posted, active = f->active;
	uint32_t msg[8];

	assert(!tx2_filter_group_request(f, caps, jack, op, msg));
	assert(tx2_filter_group_once(f, caps, jack, op, &ops, post, &b) == (rc ? EOPNOTSUPP : 0));
	assert(b.step == DONE && f->posted == posted + 1 && f->jack == jack);
	assert(memcmp(b.sent, msg, sizeof(msg)) == 0);
	assert(f->posted == f->receipts && f->receipts == f->released && !f->error);
	assert(f->last_ack == 0x14 && f->last_len == 8 && f->last_rc == rc);
	assert(f->active == (rc ? active : op == TX2_FILTER_JOIN ? TX2_FILTER_JOIN : 0));
	group_blocked(f, caps, jack, op, EBUSY);
}

static void
groups(void)
{
	for (unsigned j = 1; j <= 12; j++) {
		struct tx2_filter f = { 0 }, stale;
		struct tx2_nwa_port p = port, bad;
		struct bus b = { .fault = DONE, .jack = j, .f = &f, .op = TX2_FILTER_JOIN,
		    .wrong_owner = true };

		p.tag = tags[j - 1];
		group_blocked(&f, &p, 0, TX2_FILTER_JOIN, EINVAL);
		group_blocked(&f, &p, 13, TX2_FILTER_JOIN, EINVAL);
		group_blocked(&f, &p, j, TX2_FILTER_LEAVE, EPERM);
		group_blocked(&f, &p, j, TX2_FILTER_ON, EINVAL);
		group_blocked(&f, &p, j, TX2_FILTER_OFF, EINVAL);
		group_blocked(&f, &p, j, 32, EINVAL);
		bad = p;
		bad.flags = 3;
		group_blocked(&f, &bad, j, TX2_FILTER_JOIN, EINVAL);
		bad = p;
		bad.tag = 0x8c46;
		group_blocked(&f, &bad, j, TX2_FILTER_JOIN, EINVAL);
		bad = p;
		bad.mac_limit = 1;
		group_blocked(&f, &bad, j, TX2_FILTER_JOIN, EPERM);
		bad = p;
		bad.multicast_limit = 0;
		group_blocked(&f, &bad, j, TX2_FILTER_JOIN, EPERM);

		group_exchange(&f, &p, j, TX2_FILTER_JOIN, 0);
		for (unsigned other = 1; other <= 12; other++) {
			if (other == j)
				continue;
			bad = p;
			bad.tag = tags[other - 1];
			group_blocked(&f, &bad, j, TX2_FILTER_LEAVE, EINVAL);
			group_blocked(&f, &bad, other, TX2_FILTER_LEAVE, EBUSY);
		}
		if (j != 1)
			blocked(&f, TX2_FILTER_LEAVE, EBUSY);
		stale = f;
		stale.last_ack = 0;
		group_blocked(&stale, &p, j, TX2_FILTER_LEAVE, EPERM);
		stale = f;
		stale.released = 0;
		group_blocked(&stale, &p, j, TX2_FILTER_LEAVE, EBUSY);
		group_exchange(&f, &p, j, TX2_FILTER_LEAVE, 0);
		group_blocked(&f, &p, j, TX2_FILTER_JOIN, EBUSY);

		f = (struct tx2_filter){ 0 };
		group_exchange(&f, &p, j, TX2_FILTER_JOIN, 95);
		group_blocked(&f, &p, j, TX2_FILTER_LEAVE, EPERM);
		f = (struct tx2_filter){ 0 };
		group_exchange(&f, &p, j, TX2_FILTER_JOIN, 0);
		group_exchange(&f, &p, j, TX2_FILTER_LEAVE, 7);
		assert(f.active == TX2_FILTER_JOIN);

		f = (struct tx2_filter){ 0 };
		assert(tx2_filter_group_once(&f, &p, j, TX2_FILTER_JOIN, &ops, post, &b) == EPROTO);
		assert(f.jack == j && f.posted == 1 && !f.receipts && !f.released && f.error == EPROTO);
		group_blocked(&f, &p, j, TX2_FILTER_JOIN, EBUSY);
		group_blocked(&f, &p, j, TX2_FILTER_LEAVE, EBUSY);
	}
}

static void
sequences(void)
{
	struct tx2_filter f = { 0 };

	blocked(&f, TX2_FILTER_LEAVE, EPERM);
	blocked(&f, TX2_FILTER_OFF, EPERM);
	exchange(&f, TX2_FILTER_JOIN, 0, TX2_FILTER_JOIN);
	blocked(&f, TX2_FILTER_ON, EPERM);
	blocked(&f, TX2_FILTER_OFF, EPERM);
	exchange(&f, TX2_FILTER_LEAVE, 0, 0);
	exchange(&f, TX2_FILTER_ON, 0, TX2_FILTER_ON);
	exchange(&f, TX2_FILTER_OFF, 0, 0);
	assert(f.used == 0x1e && f.posted == 4);
	for (unsigned i = 1; i <= 4; i++)
		blocked(&f, i, EBUSY);

	/* A released refusal consumes the attempt without changing active. */
	f = (struct tx2_filter){ 0 };
	exchange(&f, TX2_FILTER_JOIN, 95, 0);
	blocked(&f, TX2_FILTER_LEAVE, EPERM);
	exchange(&f, TX2_FILTER_ON, 0, TX2_FILTER_ON);
	exchange(&f, TX2_FILTER_OFF, 7, TX2_FILTER_ON);
	f = (struct tx2_filter){ 0 };
	exchange(&f, TX2_FILTER_ON, 22, 0);
	exchange(&f, TX2_FILTER_JOIN, 0, TX2_FILTER_JOIN);
	exchange(&f, TX2_FILTER_LEAVE, 1, TX2_FILTER_JOIN);
	assert(f.released == 3 && f.active == TX2_FILTER_JOIN);
	f = (struct tx2_filter){ 0 };
	exchange(&f, TX2_FILTER_ON, 0, TX2_FILTER_ON);
	blocked(&f, TX2_FILTER_JOIN, EPERM);
	blocked(&f, TX2_FILTER_LEAVE, EPERM);
}

static void
failure(enum step fault, int error)
{
	struct tx2_filter f = { 0 };
	struct bus b = { .fault = fault, .rc = 95, .error = error };
	int result;

	result = run(&f, TX2_FILTER_JOIN, &b);
	/* Only the second read can expose a changed, nonzero return code. */
	assert(b.step == (fault == RC && !error ? RC2 : fault) + 1);
	assert(f.active == 0 && f.released == 0);
	if (fault < POST) {
		assert(result == EBUSY && f.error == 0 && f.used == 0);
		assert(f.posted == 0 && f.receipts == 0);
		return;
	}
	assert(result != 0 && f.used == (1U << TX2_FILTER_JOIN));
	assert(f.posted == (unsigned)(fault > POST));
	assert(f.receipts == (unsigned)(fault > RECEIPT));
	if (fault >= HELD && fault <= RC2)
		assert(result == EPROTO);
	else if (fault >= FINAL)
		assert(result == EIO);
	else
		assert(result == error);
	/* A transport EOPNOTSUPP is ambiguous, unlike a released target rc. */
	assert(f.error == result);
	for (unsigned op = 1; op <= 4; op++)
		blocked(&f, op, EBUSY);
}

static void
callbacks(void)
{
	struct tx2_filter f = { 0 };
	struct tx2_attr_ops bad;
	struct bus b = { .fault = DONE };

	assert(tx2_filter_once(&f, &port, TX2_FILTER_ON, NULL, post, &b) == EINVAL);
	assert(tx2_filter_once(&f, &port, TX2_FILTER_ON, &ops, NULL, &b) == EINVAL);
	for (unsigned i = 0; i < 4; i++) {
		bad = ops;
		switch (i) {
		case 0: bad.check = NULL; break;
		case 1: bad.read = NULL; break;
		case 2: bad.wait = NULL; break;
		case 3: bad.receipt = NULL; break;
		}
		assert(tx2_filter_once(&f, &port, TX2_FILTER_ON, &bad, post, &b) == EINVAL);
	}
	assert(b.step == IDLE && f.used == 0);
}

int
main(void)
{
	limits();
	callbacks();
	sequences();
	groups();
	for (enum step step = IDLE; step < DONE; step++) {
		failure(step, EIO);
		if (step == POST || step == RECEIPT)
			failure(step, EOPNOTSUPP);
		else if (step == WAIT || step == RELEASE)
			failure(step, ETIMEDOUT);
		else if (step != IDLE && step != HELD && step != FINAL)
			failure(step, 0);
	}
	return (0);
}
