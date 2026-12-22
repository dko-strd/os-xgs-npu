/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic one-shot TX2 receive sequence. No device or DMA.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_run.h"

static const unsigned fields[] = {
	0x26000, 0x10010, 0x10160, 0x10000, 0x10150,
	0x10020, 0x10120, 0x10030, 0x10130, 0x10040, 0x10140,
	0x10050, 0x10100, 0x10060, 0x10110, 0x10520, 0x10510, 0x102a0, 0x103a0, 0x10500
};

struct fixture {
	struct tx2_rings rings;
	struct tx2_run run;
	uint64_t regs[16][20], ack, now, first, final, after_credit;
	unsigned calls, fail, lost_at, arm_us, waits, idle_waits, busy;
	unsigned starts, stops, pre, post, drains, reset, enable, credit, disable;
	unsigned arrival, ring, broken;
	bool bme, frozen, backwards, lost, stuck, no_start, posted;
};

static void
start(struct fixture *f)
{
	memset(f, 0, sizeof(*f));
	f->now = 100000;
	f->ack = 0x404006;
	f->ring = 15;
	f->first = (7ULL << 32) | 1;
	f->final = (42ULL << 32) | 1;
	f->after_credit = (16ULL << 32) | 4095;
	f->rings.phase = TX2_RINGS_PROGRAMMED;
	f->rings.attempted = true;
	f->rings.assigned = f->rings.scanned = 16;
	f->rings.stores = 132;
	f->rings.iovas.iq = 0x10000000;
	for (unsigned i = 0; i < 16; i++) {
		f->rings.iovas.oq[i] = 0x10020000 + 65536U * i;
		f->regs[i][0] = 0x800;
		f->regs[i][3] = i == 0 ? 0x17000002 : 0x14000000;
		f->regs[i][4] = 0x10004000642ULL;
		f->regs[i][5] = i == 0 ? 0x10000000 : 0;
		f->regs[i][6] = f->rings.iovas.oq[i];
		f->regs[i][7] = i == 0 ? 2048 : 0;
		f->regs[i][8] = 4096;
	}
}

static bool
failed(struct fixture *f)
{
	return (++f->calls == f->fail);
}

static int
guard(void *arg, bool bme)
{
	struct fixture *f = arg;

	if (failed(f))
		return (ETIMEDOUT);
	if (f->lost_at && f->credit == f->lost_at)
		f->lost = true;
	return (f->lost || f->bme != bme ? EIO : 0);
}

static int
verify(void *arg, const struct tx2_ring_iovas *map)
{
	struct fixture *f = arg;

	assert(!f->bme && !f->pre && !f->reset);
	assert(memcmp(map, &f->rings.iovas, sizeof(*map)) == 0);
	return (failed(f) ? ETIMEDOUT : 0);
}

static int
sync_maps(void *arg, bool before)
{
	struct fixture *f = arg;

	assert(!f->bme && !f->post && f->reset == 16);
	if (before) {
		assert(!f->starts && !f->pre);
		f->pre++;
	} else {
		assert(f->pre == 1 && f->stops == 1 && f->drains == 1 && f->disable == 16);
		assert(f->run.idle && f->run.master_off && f->run.drained);
		f->post++;
	}
	return (failed(f) ? ETIMEDOUT : 0);
}

static int
master(void *arg, bool on)
{
	struct fixture *f = arg;

	assert(f->run.master_attempted && f->pre == 1 && !f->post && !f->stops);
	if (on) {
		assert(!f->bme && !f->starts && !f->enable && !f->credit);
		f->starts++;
		f->now += f->arm_us;
		if (f->no_start)
			return (EIO);
		f->bme = true;
	} else {
		assert(f->starts == 1);
		f->stops++;
		if (f->stuck)
			return (EIO);
		f->bme = false;
	}
	/* Simulate a lost completion after the PCI command changed. */
	return (failed(f) ? ETIMEDOUT : 0);
}

static int
drain(void *arg)
{
	struct fixture *f = arg;

	assert(!f->bme && f->stops == 1 && !f->post && !f->drains);
	f->drains++;
	if (f->posted) {
		f->regs[f->ring][12] = f->final;
		f->regs[f->ring][10] = f->after_credit;
	}
	return (failed(f) ? ETIMEDOUT : 0);
}

static int
sample(void *arg, unsigned reg, uint64_t *value)
{
	struct fixture *f = arg;
	unsigned ring, j;

	assert(!f->lost && !f->post);
	if (failed(f))
		return (ETIMEDOUT);
	if (reg == 0x10080) {
		*value = f->ack;
		return (0);
	}
	if (reg >= 0x26000 && reg < 0x26100) {
		assert(reg % 16 == 0);
		*value = f->regs[(reg - 0x26000) / 16][0];
		return (0);
	}
	ring = reg / 0x20000;
	reg %= 0x20000;
	for (j = 1; j < 20; j++)
		if (reg == fields[j])
			break;
	assert(j < 20 && ring < 16);
	if (reg == 0x10100 && ring == f->ring && f->credit == 16 && !f->disable &&
	    !f->posted && f->waits >= f->arrival) {
		f->regs[ring][12] = f->first;
		f->posted = true;
	}
	*value = f->regs[ring][j];
	return (0);
}

static int
store(void *arg, unsigned reg, uint64_t value, unsigned width)
{
	struct fixture *f = arg;
	unsigned q = reg / 0x20000;

	assert(tx2_run_writable(reg, value, width, f->bme) && q < 16);
	assert(!f->post && !f->lost && f->regs[q][0] == 0x800 && f->regs[q][1] == 0);
	reg %= 0x20000;
	if (!f->bme) {
		assert(reg == 0x10140 && width == 8 && value == UINT32_MAX);
		assert(!f->pre && !f->starts && !f->regs[q][2] && f->reset == q);
		f->reset++;
		f->regs[q][10] = f->broken == 1 ? 1 : 0;
	} else if (reg == 0x10160) {
		assert(width == 8 && value <= 1 && f->pre == 1);
		if (value) {
			assert(!f->credit && !f->regs[q][2] && f->enable == q);
			f->enable++;
			f->regs[q][2] = f->broken == 2 ? 0 : 1;
		} else {
			assert(f->regs[q][2] == 1);
			f->disable++;
			f->regs[q][2] = f->broken == 4 ? 1 : 0;
			if (q == 15 && f->busy)
				f->regs[q][4] &= ~(1ULL << 40);
		}
	} else {
		assert(reg == 0x10140 && width == 4 && value == 4096);
		assert(f->enable == 16 && f->credit == q && f->regs[q][2] && !f->disable);
		f->credit++;
		f->regs[q][10] = f->broken == 3 ? 0 : value;
	}
	return (failed(f) ? ETIMEDOUT : 0);
}

static uint64_t
time_us(void *arg)
{
	struct fixture *f = arg;

	if (failed(f))
		return (UINT64_MAX);
	if (f->backwards && f->credit)
		return (f->now - 1);
	return (f->now);
}

static void
wait_us(void *arg, unsigned usec)
{
	struct fixture *f = arg;

	assert(f->bme && !f->stops && !f->post);
	if (usec == 1000) {
		assert(!f->disable);
		f->waits++;
	} else {
		assert(usec == 10 && f->disable);
		if (++f->idle_waits == f->busy)
			f->regs[15][4] |= 1ULL << 40;
	}
	if (!f->frozen)
		f->now += usec;
}

static const struct tx2_run_ops ops = {
	guard, verify, sync_maps, master, sample, store, time_us, wait_us, drain
};

static int
run(struct fixture *f)
{
	struct tx2_rings copy = f->rings;
	unsigned calls;
	int error;

	error = tx2_run_rx(&f->run, &f->rings, &ops, f);
	assert(f->run.attempted && f->run.complete == (error == 0));
	assert(f->run.synced == f->run.complete && f->ack == 0x404006);
	assert(f->starts == f->stops && f->starts <= 1 && (!f->bme || f->stuck));
	assert(f->run.stores == f->reset + f->enable + f->credit + f->disable);
	assert(memcmp(&f->rings, &copy, sizeof(copy)) == 0);
	calls = f->calls;
	assert(tx2_run_rx(&f->run, &f->rings, &ops, f) == EALREADY && f->calls == calls);
	return (error);
}

static void
test_success(void)
{
	struct fixture f;

	for (unsigned i = 0; i < 16; i++) {
		start(&f);
		f.ring = i;
		f.arrival = i;
		f.busy = i;
		assert(run(&f) == 0 && f.run.complete && f.run.master_off && f.run.idle && f.run.drained);
		assert(f.run.resets == 16 && f.run.enabled == 16 && f.run.credited == 16);
		assert(f.run.stopped == 16 && f.run.stores == 64 && f.run.polls == i + 1);
		assert(f.waits == i && f.idle_waits == i && f.post == 1);
		for (unsigned q = 0; q < 16; q++) {
			assert(f.run.counts[q] == (q == i));
			assert(f.run.dbell[q] == (q == i ? f.after_credit : 4096));
			assert(!f.regs[q][1] && !f.regs[q][2]);
		}
	}
	start(&f);
	f.arrival = 1001;
	assert(run(&f) == 0 && !f.posted && f.waits == 1000 && f.run.polls == 1001);
	start(&f);
	f.first = 0;
	f.final = (1ULL << 32) | 1;
	assert(run(&f) == 0 && f.run.counts[15] == 1);
	start(&f);
	f.first = f.final = (0x3fffffULL << 32) | 4096;
	f.after_credit = 0;
	assert(run(&f) == 0 && f.run.counts[15] == 4096);
}

static void
test_faults(void)
{
	struct fixture f;
	unsigned calls;

	start(&f);
	assert(run(&f) == 0);
	calls = f.calls;
	for (unsigned i = 1; i <= calls; i++) {
		start(&f);
		f.fail = i;
		assert(run(&f) != 0 && f.calls >= i && !f.run.complete);
		assert(f.run.error || f.run.stop_error);
		if (f.starts && f.run.master_off)
			assert(f.drains == 1);
	}
	for (unsigned i = 1; i <= 4; i++) {
		start(&f);
		f.broken = i;
		assert(run(&f) != 0 && !f.post);
		if (i == 1)
			assert(!f.starts && f.reset == 1);
		if (i == 2)
			assert(f.enable == 1 && !f.credit && f.stops == 1);
		if (i == 3)
			assert(f.credit == 1 && f.disable == 16);
		if (i == 4)
			assert(f.run.stop_error == ETIMEDOUT && !f.run.idle);
	}
	start(&f);
	f.no_start = true;
	assert(run(&f) == EIO && f.stops == 1 && !f.enable && !f.post);
	start(&f);
	f.stuck = true;
	assert(run(&f) == EIO && !f.run.master_off && !f.drains && !f.post);
	for (unsigned i = 1; i <= 16; i++) {
		start(&f);
		f.lost_at = i;
		assert(run(&f) == EIO && f.lost && !f.disable && !f.post && f.credit == i);
		assert(f.stops == 1 && f.run.master_off);
	}
}

static void
test_limits(void)
{
	struct fixture f;

	start(&f);
	f.backwards = true;
	assert(run(&f) == EIO && f.credit == 1 && !f.post);
	start(&f);
	f.arm_us = 250000;
	assert(run(&f) == ETIMEDOUT && f.enable == 0 && f.stops == 1);
	start(&f);
	f.frozen = true;
	f.arrival = 5000;
	assert(run(&f) == ETIMEDOUT && f.waits <= 1001 && f.stops == 1);
	start(&f);
	f.busy = 2000;
	assert(run(&f) == ETIMEDOUT && f.run.stopped == 15 && f.idle_waits <= 1000);
	for (unsigned bit = 54; bit < 64; bit++) {
		start(&f);
		f.first |= 1ULL << bit;
		assert(run(&f) == EPROTO && !f.post && f.disable == 16);
	}
	start(&f);
	f.first = 1ULL << 32;
	assert(run(&f) == EPROTO && !f.post);
	start(&f);
	f.first = 4097;
	assert(run(&f) == EPROTO && !f.post);
	start(&f);
	f.final = 0;
	assert(run(&f) == EPROTO && !f.post);
	start(&f);
	f.final = 2;
	assert(run(&f) == EPROTO && !f.post);
	start(&f);
	f.after_credit = 4097;
	assert(run(&f) == EPROTO && !f.post);
	start(&f);
	f.after_credit = (65536ULL << 32) | 4095;
	assert(run(&f) == EPROTO && !f.post);
}

static void
test_preflight(void)
{
	struct tx2_run_ops invalid = ops;
	struct fixture f;

	start(&f);
	invalid.drain = NULL;
	assert(tx2_run_rx(&f.run, &f.rings, &invalid, &f) == EINVAL && !f.calls);
	assert(tx2_run_rx(NULL, &f.rings, &ops, &f) == EINVAL && !f.calls);
	assert(tx2_run_rx(&f.run, NULL, &ops, &f) == EINVAL && !f.calls);
	assert(tx2_run_rx(&f.run, &f.rings, NULL, &f) == EINVAL && !f.calls);
	f.rings.phase = TX2_RINGS_ASSIGNED;
	assert(run(&f) == EINVAL && !f.calls);
	start(&f);
	f.rings.stores--;
	assert(run(&f) == EINVAL && !f.calls);
	start(&f);
	f.rings.iovas.oq[15] = f.rings.iovas.iq;
	assert(run(&f) == EINVAL && !f.calls);
	for (unsigned q = 0; q < 16; q++)
		for (unsigned j = 0; j < 20; j++) {
			start(&f);
			f.regs[q][j] ^= 1;
			assert(run(&f) == EIO && !f.reset && !f.pre && !f.starts);
		}
}

static void
test_writes(void)
{
	unsigned count = 0;

	for (unsigned reg = 0; reg < 0x800000; reg++) {
		bool dbell = reg / 0x20000 < 16 && reg % 0x20000 == 0x10140;
		bool en = reg / 0x20000 < 16 && reg % 0x20000 == 0x10160;

		assert(tx2_run_writable(reg, UINT32_MAX, 8, false) == dbell);
		assert(tx2_run_writable(reg, 4096, 4, true) == dbell);
		assert(tx2_run_writable(reg, 1, 8, true) == en);
		assert(tx2_run_writable(reg, 0, 8, true) == en);
		assert(!tx2_run_writable(reg, UINT32_MAX, 8, true));
		assert(!tx2_run_writable(reg, 4096, 4, false));
		assert(!tx2_run_writable(reg, 1, 8, false));
		assert(!tx2_run_writable(reg, 1, 4, true));
		assert(!tx2_run_writable(reg, 4096, 8, true));
		assert(!tx2_run_writable(reg, 4097, 4, true));
		if (dbell || en)
			count++;
	}
	assert(count == 32);
}

int
main(void)
{
	test_writes();
	test_preflight();
	test_success();
	test_faults();
	test_limits();
	return (0);
}
