/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic DMA ordering, including a failed enable that took effect.
 */
#include <assert.h>
#include <string.h>
#include "../contrib/octep_tx2/tx2_flight.h"

struct fixture {
	struct tx2_flight f;
	struct tx2_rpc rpc;
	uint8_t state[232], data[4096];
	unsigned step, fail, master, stale, stops, touched;
};

static int
step(struct fixture *f, unsigned next)
{
	assert(++f->step == next);
	return (f->fail == next ? EIO : 0);
}

static int
sync_page(void *arg, int before)
{
	struct fixture *f = arg;

	assert(!f->master);
	if (before) {
		assert(f->data[0] == 232 && f->data[3] == 36);
		return (step(f, 1));
	}
	assert(f->stops == 1 && f->f.done && f->f.drained);
	f->touched++;
	return (step(f, 9));
}

static int
stage(void *arg, const struct tx2_rpc_post *post)
{
	struct fixture *f = arg;

	assert(!f->master && post->posted == 1 && post->offset == 4096);
	assert(post->desc[1] == 0x20 && post->desc[10] == 2 && !post->desc[8]);
	return (step(f, 2));
}

static int
master(void *arg, int enable)
{
	struct fixture *f = arg;

	if (enable) {
		assert(!f->master);
		f->master = 1;
		return (step(f, 3));
	}
	assert(f->master && !f->stops++);
	if (f->fail < 3 || f->fail > 6)
		assert(f->step == 6);
	f->step = 6;
	if (step(f, 7))
		return (EIO);
	f->master = 0;
	return (0);
}

static int
publish(void *arg, uint64_t count)
{
	struct fixture *f = arg;

	assert(f->master && !f->state[72] && count == 1);
	f->state[72] = 1;
	return (step(f, 4));
}

static int
notify(void *arg)
{
	struct fixture *f = arg;

	assert(f->master && f->state[72] == 1);
	return (step(f, 5));
}

static int
wait_done(void *arg, uint64_t count)
{
	struct fixture *f = arg;
	uint8_t *p = f->data;

	assert(f->master && count == 1 && f->state[80] == 0);
	if (step(f, 6))
		return (ETIMEDOUT);
	f->state[80] = 1;
	p[0] = 0;
	p[2] = p[4] = 1;
	p[6] = 232;
	memcpy(p + 8, "XGS_1UL", 8);
	memcpy(p + 72, "UNKNOWN_VERSION", 16);
	memcpy(p + 136, "AMDA0203-0002", 14);
	p[200] = 3;
	p[201] = 18;
	p[202] = 128;
	p[203] = p[236] = 1;
	p[237] = 16;
	p[238] = 12;
	p[240] = p[242] = 1;
	p[243] = 36;
	return (0);
}

static int
drain(void *arg)
{
	struct fixture *f = arg;

	assert(!f->master && f->stops == 1);
	if (f->stale == 1)
		f->state[80] = 0;
	if (f->stale == 2)
		f->data[242] = 0;
	return (step(f, 8));
}

int
main(void)
{
	static const struct tx2_flight_ops ops = {
		sync_page, stage, master, publish, notify, wait_done, drain
	};

	for (unsigned i = 0; i < 12; i++) {
		struct fixture fix = { .fail = i, .stale = i > 9 ? i - 9 : 0 };
		struct tx2_rpc_page page = { fix.data, sizeof(fix.data), 0x2000, 1 };
		int error;

		memcpy(fix.state, tx2_rpc_lo.data, sizeof(fix.state));
		fix.rpc.phase = TX2_RPC_CONFIGURING;
		fix.state[7] = 1;
		assert(tx2_rpc_ack(&fix.rpc, fix.state, sizeof(fix.state)) == 0);
		error = tx2_fly(&fix.f, &fix.rpc, fix.state, &page, 36, 0, NULL, &ops, &fix);
		assert((error == 0) == (i == 0));
		assert(fix.f.complete == (i == 0) && fix.master == (i == 7));
		assert(fix.stops == (i != 1 && i != 2));
		assert(fix.touched == (!i || i == 9 || i == 11));
		assert(fix.rpc.phase == (i ? TX2_RPC_STOPPED : TX2_RPC_READY));
		assert(tx2_fly(&fix.f, &fix.rpc, fix.state, &page, 36, 0, NULL, &ops, &fix) == EALREADY);
	}
	return (0);
}
