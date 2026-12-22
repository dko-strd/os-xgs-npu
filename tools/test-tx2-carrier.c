/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic isolated NetAgent scans with a deterministic clock.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_carrier.h"

static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};

enum fault {
	NONE, CHECK, SEND, WAIT, BAD_ACK, REFUSE, SHORT, BAD_TURN, RECEIPT, RELEASE,
	LOST_SESSION, FALSE_DOWN, BAD_STATE, SLOW, REGRESSION
};

struct fixture {
	struct tx2_carrier c;
	struct tx2_carrier_target t;
	struct tx2_lif_evidence proof;
	struct tx2_port_bindings measured;
	struct tx2_attr_set base;
	struct tx2_port_attrs selected;
	unsigned up, sent, receipts, released, checks, duration;
	uint64_t now;
	enum fault fault;
	enum { IDLE, POSTED, HELD, ACKED } phase;
	uint32_t reply[5], length;
};

static void
profile(struct fixture *f, unsigned jack, unsigned speed)
{
	struct tx2_attr_set *a = &f->base;

	memset(f, 0, sizeof(*f));
	f->proof = (struct tx2_lif_evidence){
		.target_epoch = 37, .jack = jack, .tag = tags[jack - 1], .mac = { 2, 0, 0, 0, 0, 1 },
		.up_after = 1U << (jack - 1), .fresh_target = 1, .exclusive_first_writer = 1,
		.isolated_link = 1, .unique_mac = 1
	};
	f->measured.count = 1;
	f->measured.ports[0] = (struct tx2_frame_port){ .jack = jack, .tag = tags[jack - 1] };
	f->t = (struct tx2_carrier_target){
		.measured = &f->measured, .proof = &f->proof, .session = 19, .jack = jack, .speed = speed
	};
	a->attempted = a->valid = true;
	a->requests = a->receipts = a->completed = a->released = 13;
	a->last_tag = tags[jack - 1];
	a->last_attr = 0x55;
	a->last_ack = 0x14;
	a->last_len = 20;
	for (unsigned i = 0; i < 12; i++) {
		a->ports[i].fields = 1;
		a->ports[i].tag = tags[i];
	}
	f->selected = a->ports[jack - 1] = (struct tx2_port_attrs){
		.fields = 2, .tag = tags[jack - 1], .state = 1, .speed = speed,
		.autoneg = jack <= 8, .duplex = 1
	};
	f->up = 1U << (jack - 1);
	f->now = 2000;
	f->duration = 1000;
}

static void
start(struct fixture *f, unsigned jack, unsigned speed)
{
	profile(f, jack, speed);
	assert(tx2_carrier_begin(&f->c, &f->t, &f->base, f->now, f->now + 240000000) == 0);
	assert(f->c.limit == 3120 && !f->c.link && f->c.next_us == f->now);
}

static uint64_t
clock_us(void *arg)
{
	return (((struct fixture *)arg)->now);
}

static int
check(void *arg)
{
	struct fixture *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	f->checks++;
	return (f->fault == CHECK ? EIO : 0);
}

static int
read_word(void *arg, unsigned off, uint32_t *word)
{
	struct fixture *f = arg;

	assert(f->phase == HELD || f->phase == IDLE);
	switch (off) {
	case TX2_MB_STATUS: *word = f->phase == HELD; break;
	case TX2_MB_TURN:
		*word = f->phase == IDLE ? 2 : f->fault == BAD_TURN ? 0 : 1;
		break;
	case TX2_MB_REPLY_LEN:
		*word = f->phase == IDLE ? 0 : f->length;
		break;
	default:
		assert(f->phase == HELD && off >= TX2_GET_REPLY && !(off & 3));
		assert(off - TX2_GET_REPLY < f->length && off - TX2_GET_REPLY < sizeof(f->reply));
		*word = f->reply[(off - TX2_GET_REPLY) / 4];
	}
	return (0);
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct fixture *f = arg;
	unsigned step = f->c.sample.completed;
	uint32_t command[8];

	assert(f->phase == IDLE && step < 13 && f->sent == f->released);
	assert(!tx2_get_request(tag, attr, command));
	assert(command[0] == 4 && command[1] == attr && command[2] == tag);
	for (unsigned i = 3; i < 8; i++)
		assert(command[i] == 0);
	f->sent++;
	f->phase = POSTED;
	f->reply[0] = f->fault == BAD_ACK ? 0x15 : 0x14;
	f->reply[1] = f->fault == REFUSE;
	if (step < 12) {
		assert(attr == 0 && tag == tags[step]);
		f->length = f->fault == SHORT ? 9 : 12;
		f->reply[2] = f->fault == BAD_STATE ? 2 : (f->up >> step) & 1;
	} else {
		assert(attr == 0x55 && tag == tags[f->t.jack - 1]);
		f->length = f->fault == SHORT ? 17 : 20;
		f->reply[2] = f->selected.autoneg;
		f->reply[3] = f->selected.speed;
		f->reply[4] = f->selected.duplex;
	}
	return (f->fault == SEND ? EIO : 0);
}

static int
wait_for(void *arg, uint32_t expected)
{
	struct fixture *f = arg;

	if (expected == 1) {
		assert(f->phase == POSTED);
		if (f->fault == WAIT || f->fault == FALSE_DOWN)
			return (f->fault == WAIT ? ETIMEDOUT : ENOLINK);
		f->phase = HELD;
	} else {
		assert(!expected && f->phase == ACKED);
		if (f->fault == RELEASE)
			return (ETIMEDOUT);
		f->phase = IDLE;
		f->released++;
		if (f->fault == LOST_SESSION)
			f->t.session++;
		if (f->fault == REGRESSION)
			f->now--;
		else
			f->now += f->fault == SLOW ? 50001 : f->duration;
	}
	return (0);
}

static int
receipt(void *arg)
{
	struct fixture *f = arg;

	assert(f->phase == HELD && f->receipts == f->released);
	if (f->fault == RECEIPT)
		return (EIO);
	f->receipts++;
	f->phase = ACKED;
	return (0);
}

static const struct tx2_attr_ops ops = {
	.check = check, .read = read_word, .send = send_get, .wait = wait_for, .receipt = receipt
};

static int
step(struct fixture *f, bool admin)
{
	return (tx2_carrier_step(&f->c, &f->t, f->c.token, admin, &ops, clock_us, f));
}

static void
scan(struct fixture *f, bool up)
{
	unsigned before = f->sent;
	bool prior = f->c.link;

	f->now = f->c.next_us;
	for (unsigned i = 0; i < 12; i++) {
		assert(step(f, true) == EINPROGRESS);
		assert(f->c.link == (prior && (up || i + 1 < f->t.jack)));
		assert(tx2_carrier_fresh(&f->c, f->now) == f->c.link);
	}
	assert(step(f, true) == (up ? 0 : ENOLINK));
	assert(f->sent == before + 13 && f->receipts == f->sent && f->released == f->sent);
	assert(f->c.link == up && f->c.speed == (up ? f->t.speed : 0));
	assert(f->c.sample.completed == 13 && f->c.sample.valid);
	assert(f->c.next_us == f->now + 1000000);
}

static void
links(void)
{
	struct fixture f;

	for (unsigned jack = 1; jack <= 12; jack++) {
		start(&f, jack, jack <= 4 ? 1000 : jack <= 8 ? 2500 : 10000);
		scan(&f, true);
		assert(tx2_carrier_fresh(&f.c, f.now + 1999999));
		assert(!tx2_carrier_fresh(&f.c, f.now + 2000000));
		for (unsigned i = 0; i < 4; i++) {
			unsigned checks = f.checks;
			uint64_t token = f.c.token;

			f.now = f.c.next_us - 1;
			assert(step(&f, true) == EAGAIN && f.c.token == token);
			assert(checks == f.checks && f.c.link);
			scan(&f, true);
			f.up = 0;
			if (jack <= 8) {
				f.selected.speed = UINT32_MAX;
				f.selected.duplex = 0xff;
			}
			scan(&f, false);
			scan(&f, false);
			f.up = 1U << (jack - 1);
			f.selected = f.base.ports[jack - 1];
			scan(&f, true);
		}
		assert(f.c.scans == 17 && f.c.calls == 17 * 13);
		tx2_carrier_stop(&f.c);
		assert(!f.c.link && !f.c.speed && step(&f, true) == ECANCELED);
	}
}

static void
admin_changes(void)
{
	struct fixture f;

	start(&f, 4, 1000);
	assert(step(&f, false) == ENETDOWN && !f.checks);
	scan(&f, true);
	assert(step(&f, false) == ENETDOWN && !f.c.link);
	assert(step(&f, true) == EAGAIN && !f.c.link);
	scan(&f, true);
	for (unsigned n = 1; n <= 12; n++) {
		f.now = f.c.next_us;
		for (unsigned i = 0; i < n; i++)
			assert(step(&f, true) == EINPROGRESS && f.c.link);
		unsigned before = f.sent;
		assert(step(&f, false) == ENETDOWN && !f.c.link && !f.c.speed);
		assert(step(&f, false) == ENETDOWN && f.sent == before);
		assert(step(&f, true) == EAGAIN && !f.c.link && f.sent == before);
		scan(&f, true);
	}
}

static void
bad_identity(void)
{
	struct fixture f;

	for (unsigned i = 0; i < 13; i++) {
		profile(&f, 1, 1000);
		switch (i) {
		case 0: f.proof.fresh_target = 0; break;
		case 1: f.t.jack = 0; break;
		case 2: f.t.jack = 13; break;
		case 3: f.base.valid = false; break;
		case 4: f.base.receipts--; break;
		case 5: f.base.ports[3].state = 1; break;
		case 6: f.base.ports[0].state = 0; break;
		case 7: f.base.ports[0].speed = 2500; break;
		case 8: f.base.last_tag = 0; break;
		case 9: f.measured.count = 0; break;
		case 10: f.measured.ports[0].tag++; break;
		case 11: f.t.session = 0; break;
		case 12: f.t.speed = 100; break;
		}
		assert(tx2_carrier_begin(&f.c, &f.t, &f.base, 0, 3000000) == EPERM);
		assert(!f.sent && !f.c.link);
	}
	for (unsigned i = 0; i < 6; i++) {
		start(&f, 1, 1000);
		scan(&f, true);
		switch (i) {
		case 0: f.proof.target_epoch++; break;
		case 1: f.proof.mac[5]++; break;
		case 2: f.t.session++; break;
		case 3: f.t.speed = 100; break;
		case 4: f.measured.count = 0; break;
		case 5: f.measured.ports[0].tag++; break;
		}
		assert(step(&f, true) == EPERM && !f.c.link && f.sent == 13);
	}
	start(&f, 1, 1000);
	assert(step(&f, true) == EINPROGRESS);
	assert(tx2_carrier_step(&f.c, &f.t, 1, true, &ops, clock_us, &f) == ESTALE);
	assert(step(&f, true) == ESTALE && f.sent == 1);
}

static void
errors(void)
{
	struct fixture f;

	for (unsigned at = 0; at < 13; at++) {
		for (enum fault fault = CHECK; fault <= REGRESSION; fault++) {
			if (at == 12 && fault == BAD_STATE)
				continue;
			start(&f, 1, 1000);
			scan(&f, true);
			f.now = f.c.next_us;
			for (unsigned i = 0; i < at; i++)
				assert(step(&f, true) == EINPROGRESS);
			f.fault = fault;
			int error = step(&f, true);
			unsigned sent = f.sent;

			assert(error != 0 && error != ENOLINK && error != EAGAIN);
			assert(f.c.phase == TX2_CARRIER_FAILED && !f.c.link && !f.c.speed);
			assert(step(&f, true) == error && f.sent == sent);
			if (fault == BAD_ACK || fault == REFUSE || fault == SHORT)
				assert(f.released == sent && f.phase == IDLE);
			if (fault == RELEASE || fault == SLOW || fault == REGRESSION || fault == WAIT)
				assert(error == ETIMEDOUT);
		}
	}
	start(&f, 3, 1000);
	scan(&f, true);
	f.now = f.c.next_us;
	f.up |= 1;
	assert(step(&f, true) == EPERM && !f.c.link && f.sent == 14);
	for (unsigned i = 0; i < 4; i++) {
		start(&f, 3, 1000);
		scan(&f, true);
		f.now = f.c.next_us;
		for (unsigned j = 0; j < 12; j++)
			assert(step(&f, true) == EINPROGRESS && f.c.link);
		switch (i) {
		case 0: f.selected.speed = 100; break;
		case 1: f.selected.speed = 2500; break;
		case 2: f.selected.autoneg = 0; break;
		case 3: f.selected.duplex = 0; break;
		}
		assert(step(&f, true) == (i ? EPROTO : EPERM) && !f.c.link);
	}
}

static void
budgets(void)
{
	struct fixture f;

	start(&f, 1, 1000);
	f.duration = 0;
	for (unsigned i = 0; i < 240; i++)
		scan(&f, true);
	assert(f.sent == 3120 && f.c.calls == f.c.limit);
	f.now = f.c.next_us;
	assert(step(&f, true) == ETIMEDOUT && !f.c.link);
	start(&f, 1, 1000);
	f.duration = 50000;
	scan(&f, true);
	assert(f.now == 652000);
	f.now = f.c.next_us;
	assert(step(&f, true) == EINPROGRESS);
	f.now += 900001;
	assert(step(&f, true) == ETIMEDOUT && !f.c.link);
	profile(&f, 1, 1000);
	f.now = UINT64_MAX - 1100000;
	assert(!tx2_carrier_begin(&f.c, &f.t, &f.base, f.now, UINT64_MAX));
	for (unsigned i = 0; i < 13; i++)
		assert(step(&f, true) == (i < 12 ? EINPROGRESS : 0));
	f.now = f.c.next_us;
	assert(step(&f, true) == EAGAIN && f.c.next_us == UINT64_MAX);
	assert(f.sent == 13);
}

int
main(void)
{
	links();
	admin_changes();
	bad_identity();
	errors();
	budgets();
	return (0);
}
