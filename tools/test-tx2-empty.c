/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Simulated stopped rings and W1C readback. No device access or DMA.
 */
#include <assert.h>

#include "../contrib/octep_tx2/tx2_empty.h"

#define EMPTY   (1ULL << 34)
#define DIS     (1ULL << 35)
#define MASK    0x12U

static const struct tx2_empty_epoch parked = { .target = 7, .packet = 0x404010, .windows = 2 };

struct fixture {
	struct tx2_empty state;
	uint64_t now, err[16];
	unsigned checks, seen[18], calls, writes;
	unsigned timeout, fail_check, fail_ack, stuck, again;
	bool master, enabled, credited, pending;
};

static void
start(struct fixture *f, unsigned mask)
{
	*f = (struct fixture){ .now = 100 };
	for (unsigned q = 0; q < 16; q++)
		f->err[q] = DIS | ((mask & (1U << q)) ? EMPTY : 0);
}

static uint64_t
now(void *arg)
{
	return (((struct fixture *)arg)->now);
}

/* Check the entire PF, including unselected rings and the final zero mask. */
static int
inspect(void *arg, unsigned mask)
{
	struct fixture *f = arg;

	assert(f->checks < 18);
	f->seen[f->checks++] = mask;
	if (f->timeout == f->checks)
		f->now += TX2_EMPTY_TTL_US;
	if (f->fail_check == f->checks)
		return (EIO);
	if (f->master || f->enabled || f->credited || f->pending)
		return (EBUSY);
	for (unsigned q = 0; q < 16; q++) {
		uint64_t expected = (mask & (1U << q)) ? EMPTY : 0;

		if ((f->err[q] & ~DIS) != expected)
			return (EPROTO);
	}
	return (0);
}

static int
ack(void *arg, unsigned q, uint64_t value)
{
	struct fixture *f = arg;
	unsigned bit;

	assert(q < 16 && value == EMPTY && !f->state.ready);
	bit = 1U << q;
	assert((f->state.mask & bit) && !(f->writes & bit));
	assert(f->state.attempted == (f->writes | bit) && f->state.cleared == f->writes);
	assert(f->checks == f->calls + 2 && f->seen[f->checks - 1] == (f->state.mask & ~f->writes));
	assert(!f->master && !f->enabled && !f->credited && !f->pending);
	assert((f->err[q] & ~DIS) == EMPTY);
	if (++f->calls == f->fail_ack)
		return (EIO);
	f->writes |= bit;
	if (f->calls != f->stuck)
		f->err[q] &= ~value;
	if (f->err[q] & ~DIS)
		return (EIO);
	if (f->calls == f->again)
		f->err[q] |= EMPTY;
	return (0);
}

static const struct tx2_empty_ops ops = { now, inspect, ack };

static void
arm(struct fixture *f)
{
	start(f, MASK);
	assert(!tx2_empty_check(&f->state, &parked, MASK, &ops, f));
	assert(f->state.ready && !f->state.failed && !f->calls && f->checks == 1);
}

static void
test_masks(void)
{
	struct fixture f;

	assert(TX2_R_ERR_DBELL_EMPTY == EMPTY && TX2_R_ERR_PORT_DIS == DIS);
	assert(TX2_EMPTY_RINGS == 0xffff && TX2_EMPTY_TTL_US == 60000000);
	assert(!tx2_cursor_stats(EMPTY) && !tx2_cursor_stats(EMPTY | DIS));
	for (unsigned mask = 1; mask <= 0xffff; mask++) {
		start(&f, mask);
		assert(!tx2_empty_check(&f.state, &parked, mask, &ops, &f));
		assert(!f.writes && !f.calls);
		f.now += TX2_EMPTY_TTL_US - 1;
		assert(!tx2_empty_ack(&f.state, &parked, mask, &ops, &f));
		assert(!f.state.failed && !f.state.ready && f.state.attempted == mask);
		assert(f.writes == mask && f.state.cleared == mask && f.checks == f.calls + 2);
		assert(f.seen[0] == mask && f.seen[1] == mask && !f.seen[f.checks - 1]);
		for (unsigned q = 0; q < 16; q++)
			assert(f.err[q] == DIS);
	}
}

static void
test_replay(void)
{
	struct tx2_empty_epoch next = parked;
	struct fixture f;

	start(&f, MASK);
	assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
	assert(!f.checks && !f.calls);
	arm(&f);
	assert(!tx2_empty_ack(&f.state, &parked, MASK, &ops, &f));
	assert(f.seen[0] == 0x12 && f.seen[1] == 0x12 && f.seen[2] == 0x10 && !f.seen[3]);
	assert(f.checks == 4 && f.calls == 2 && f.writes == 0x12);
	assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
	assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == EBUSY);
	next.packet++;
	assert(tx2_empty_check(&f.state, &next, MASK, &ops, &f) == EBUSY);
	next.windows++;
	next.target++;
	assert(tx2_empty_check(&f.state, &next, MASK, &ops, &f) == EBUSY);
	next.target--;
	next.packet -= 2;
	assert(tx2_empty_check(&f.state, &next, MASK, &ops, &f) == EBUSY);
	assert(f.checks == 4 && f.calls == 2);

	/* New parked window without TX. A stale check cannot roll it back. */
	next.packet++;
	f.err[15] = EMPTY;
	f.calls = f.writes = f.checks = 0;
	assert(!tx2_empty_check(&f.state, &next, 0x8000, &ops, &f));
	assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == EBUSY);
	next.packet++;
	assert(tx2_empty_check(&f.state, &next, 0x8000, &ops, &f) == EBUSY);
	next.packet--;
	assert(!f.calls && f.checks == 1);
	assert(!tx2_empty_ack(&f.state, &next, 0x8000, &ops, &f));
	assert(f.writes == 0x8000 && !f.err[15]);
}

static void
test_arguments(void)
{
	static const unsigned masks[] = { 0, 0x10000, 0x10012, ~0U };
	struct tx2_empty_epoch e;
	struct fixture f;

	start(&f, MASK);
	for (unsigned i = 0; i < 6; i++) {
		struct tx2_empty_ops partial = ops;
		struct tx2_empty *s = i == 0 ? NULL : &f.state;
		const struct tx2_empty_epoch *epoch = i == 1 ? NULL : &parked;
		const struct tx2_empty_ops *io = i == 2 ? NULL : &partial;

		if (i == 3)
			partial.time = NULL;
		if (i == 4)
			partial.inspect = NULL;
		if (i == 5)
			partial.ack = NULL;
		assert(tx2_empty_check(s, epoch, MASK, io, &f) == EINVAL);
		assert(tx2_empty_ack(s, epoch, MASK, io, &f) == EINVAL);
	}
	for (unsigned i = 0; i < 4; i++) {
		assert(tx2_empty_check(&f.state, &parked, masks[i], &ops, &f) == EINVAL);
		e = parked;
		switch (i) {
		case 0: e.target = 0; break;
		case 1: e.packet = 0x404006; break;
		case 2: e.packet = 1ULL << 36; break;
		case 3: e.windows = 0; break;
		}
		assert(tx2_empty_check(&f.state, &e, MASK, &ops, &f) == EINVAL);
	}
	assert(!f.calls && !f.checks && !f.state.ready);
	for (unsigned i = 0; i < 6; i++) {
		unsigned mask = MASK;

		arm(&f);
		e = parked;
		switch (i) {
		case 0: e.target++; break;
		case 1: e.packet++; break;
		case 2: e.windows++; break;
		case 3: mask = 0; break;
		case 4: mask = 2; break;
		case 5: mask = 0x10012; break;
		}
		assert(tx2_empty_ack(&f.state, &e, mask, &ops, &f) == EPERM);
		assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
		assert(!f.calls && f.checks == 1 && !f.state.ready);
	}
}

static void
test_guards(void)
{
	struct fixture f;

	/* A failed replacement check consumes the previous permission. */
	arm(&f);
	f.fail_check = 2;
	assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == EIO);
	assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
	assert(!f.state.ready && !f.calls);

	for (unsigned q = 0; q < 16; q++) {
		for (unsigned bit = 0; bit < 64; bit++) {
			if (bit == 35)
				continue;
			arm(&f);
			f.err[q] ^= 1ULL << bit;
			assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EPROTO);
			assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == EPROTO);
			assert(!f.state.ready && !f.calls && !f.writes);
		}
	}
	for (unsigned i = 0; i < 4; i++) {
		arm(&f);
		f.master = i == 0;
		f.enabled = i == 1;
		f.credited = i == 2;
		f.pending = i == 3;
		assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
		assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == EBUSY);
		assert(!f.state.ready && !f.calls && !f.writes);
	}
}

static void
test_time(void)
{
	struct fixture f;

	start(&f, MASK);
	f.timeout = 1;
	assert(tx2_empty_check(&f.state, &parked, MASK, &ops, &f) == ETIMEDOUT);
	assert(!f.state.ready && !f.calls);
	for (unsigned i = 0; i < 3; i++) {
		arm(&f);
		if (i == 0)
			f.now--;
		else if (i == 1)
			f.now += TX2_EMPTY_TTL_US;
		else
			f.timeout = 2;
		assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == ETIMEDOUT);
		assert(!f.calls && !f.state.ready && !f.state.attempted);
		assert(f.checks == (i == 2 ? 2U : 1U));
	}
	/* The deadline gates each write. The final verification still runs. */
	arm(&f);
	f.timeout = 4;
	assert(!tx2_empty_ack(&f.state, &parked, MASK, &ops, &f));
	assert(f.checks == 4 && f.writes == MASK && f.state.cleared == MASK);
}

/* Failures from the first attempt onward block even a new window.
 * A failed W1C readback leaves the actual result unknown.
 */
static void
test_failures(void)
{
	struct tx2_empty_epoch next = parked;
	struct fixture f;

	next.windows++;
	for (unsigned n = 1; n <= 2; n++) {
		unsigned prior = n == 1 ? 0 : 2, attempted = n == 1 ? 2 : MASK;

		for (unsigned i = 0; i < 5; i++) {
			int error = EIO;

			arm(&f);
			switch (i) {
			case 0: f.fail_ack = n; break;
			case 1: f.stuck = n; break;
			case 2: f.fail_check = n + 2; break;
			case 3: f.again = n; error = EPROTO; break;
			case 4:
				if (n == 2)
					continue;
				f.timeout = 3;
				error = ETIMEDOUT;
				break;
			}
			assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == error);
			assert(f.state.failed && !f.state.ready && f.state.attempted == attempted);
			assert(f.state.cleared == (i < 2 ? prior : attempted));
			assert(f.writes == (i == 0 ? prior : attempted));
			assert(tx2_empty_ack(&f.state, &parked, MASK, &ops, &f) == EBUSY);
			assert(tx2_empty_check(&f.state, &next, MASK, &ops, &f) == EBUSY);
			assert(f.calls == n && f.checks == n + (i < 2 ? 1U : 2U));
		}
	}
}

int
main(void)
{
	test_masks();
	test_replay();
	test_arguments();
	test_guards();
	test_time();
	test_failures();
	return (0);
}
