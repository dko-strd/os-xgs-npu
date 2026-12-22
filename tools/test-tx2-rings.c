/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic PF. No device, DMA mappings or kernel module.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_rings.h"

/* Independent BAR0 offsets and the observed pre-expansion ring-zero image. */
static const unsigned fields[] = {
	0x26000, 0x10010, 0x10160, 0x10000, 0x10150,
	0x10020, 0x10120, 0x10030, 0x10130, 0x10040, 0x10140,
	0x10050, 0x10100, 0x10060, 0x10110, 0x10520, 0x10510, 0x102a0, 0x103a0, 0x10500
};

struct fixture {
	struct tx2_rings r;
	struct tx2_sdp_trace trace;
	struct tx2_ring_iovas map;
	uint64_t regs[16][20], ctl, ack;
	unsigned calls, writes, reads, guards, verifies;
	unsigned fail, corrupt, skip;
	bool bme, vfs, rinfo, no_iommu;
};

static void
start(struct fixture *f)
{
	memset(f, 0, sizeof(*f));
	f->ctl = 0x10000;
	f->ack = 0x404006;
	assert(tx2_sdp_observe(&f->trace, 0xc10006) == TX2_SDP_EXPECT_REQUEST);
	assert(tx2_sdp_observe(&f->trace, 0x404005) == TX2_SDP_EXPECT_ACK);
	assert(tx2_sdp_observe(&f->trace, f->ack) == TX2_SDP_ACK_SEEN);
	f->map.iq = 0x10000000;
	for (unsigned i = 0; i < 16; i++) {
		/* Whether rings 1..15 actually match must be confirmed on each PF. */
		f->regs[i][3] = 0x14000000;
		f->regs[i][4] = 0x10000000000ULL;
		f->regs[i][13] = f->regs[i][14] = UINT64_MAX;
		f->map.oq[i] = 0x10020000 + 65536U * i;
	}
}

static uint64_t *
slot(struct fixture *f, unsigned reg)
{
	unsigned ring, first;

	if (reg == 0x10080)
		return (&f->ack);
	if (reg >= 0x26000 && reg < 0x26100) {
		assert((reg & 15) == 0);
		ring = (reg - 0x26000) / 16;
		first = 0;
	} else {
		ring = reg / 0x20000;
		first = 1;
		reg %= 0x20000;
	}
	assert(ring < 16 && (ring == 0 || f->ctl == 0x100001));
	if (first == 0)
		return (&f->regs[ring][0]);
	for (unsigned i = 1; i < 20; i++)
		if (reg == fields[i])
			return (&f->regs[ring][i]);
	assert(0);
	return (NULL);
}

static int
guard(void *arg, uint64_t ctl)
{
	struct fixture *f = arg;

	f->guards++;
	assert(ctl == (f->writes ? 0x100001 : 0x10000));
	if (++f->calls == f->fail)
		return (ETIMEDOUT);
	if (f->bme || f->vfs || f->rinfo || f->no_iommu || f->ctl != ctl)
		return (EBUSY);
	return (0);
}

static int
sample(void *arg, unsigned reg, uint64_t *value)
{
	struct fixture *f = arg;

	assert(f->guards > 0 && !f->bme && tx2_rings_readable(reg, f->ctl));
	if (++f->reads != f->skip)
		*value = *slot(f, reg);
	return (++f->calls == f->fail ? ETIMEDOUT : 0);
}

/* Exact sequence, values and address for every permitted store. */
static void
expected_write(const struct fixture *f, unsigned n, unsigned *reg, uint64_t *value)
{
	static const unsigned order[] = { 13, 11, 14, 12, 3, 5, 7, 4, 6, 8 };
	unsigned q, j;

	assert(n >= 1 && n <= 132);
	if (n == 1) {
		*reg = 0x2c020;
		*value = 0x100001;
		return;
	}
	if (n <= 17) {
		*reg = 0x26000 + 16 * (n - 2);
		*value = 0x800;
		return;
	}
	if (n <= 27) {
		q = 0;
		j = n - 18;
	} else {
		q = 1 + (n - 28) / 7;
		j = (n - 28) % 7;
		if (j >= 4)
			j += 3;
	}
	*reg = fields[order[j]] + 0x20000 * q;
	switch (j) {
	case 4:
		*value = 0x07000002;
		break;
	case 5:
		*value = f->map.iq;
		break;
	case 6:
		*value = 2048;
		break;
	case 7:
		*value = 0x04000642;
		break;
	case 8:
		*value = f->map.oq[q];
		break;
	case 9:
		*value = 4096;
		break;
	default:
		*value = 0;
	}
}

static int
store(void *arg, unsigned reg, uint64_t value)
{
	struct fixture *f = arg;
	uint64_t expected, *p;
	unsigned off;

	assert(!f->bme && !f->vfs && !f->rinfo && !f->no_iommu && f->ack == 0x404006);
	assert(f->r.attempted && f->r.stores == f->writes + 1);
	expected_write(f, ++f->writes, &off, &expected);
	assert(reg == off && value == expected);
	assert(tx2_rings_mapping_write(reg, value) == (f->writes <= 17));
	assert(tx2_rings_program_write(reg, value, &f->map) == (f->writes > 17));
	p = reg == 0x2c020 ? &f->ctl : slot(f, reg);
	if (f->writes > 17) {
		unsigned q = reg / 0x20000;

		assert(f->verifies == 1 && f->regs[q][0] == 0x800);
		assert(f->regs[q][1] == 0 && f->regs[q][2] == 0);
		if (reg % 0x20000 == 0x10000)
			value |= 1ULL << 28;
		if (reg % 0x20000 == 0x10150)
			value |= 1ULL << 40;
	}
	*p = value ^ (f->writes == f->corrupt);
	/* A failed PCIe store may already have reached the device. */
	return (++f->calls == f->fail ? ETIMEDOUT : 0);
}

static int
verify(void *arg, const struct tx2_ring_iovas *map)
{
	struct fixture *f = arg;

	assert(f->writes == (f->verifies ? 132U : 17U));
	assert(map != &f->map && memcmp(map, &f->map, sizeof(*map)) == 0);
	f->verifies++;
	return (++f->calls == f->fail ? ETIMEDOUT : 0);
}

static const struct tx2_rings_ops mapping = { guard, sample, store };
static const struct tx2_rings_ops inspect = { guard, sample, NULL };
static const struct tx2_rings_program_ops program = { { guard, sample, store }, verify };

static int
run(struct fixture *f)
{
	int error;

	error = tx2_rings_expand(&f->r, &f->trace, &mapping, f);
	if (error == 0) {
		assert(f->writes == 1 && f->r.phase == TX2_RINGS_EXPANDED);
		error = tx2_rings_inspect(&f->r, &inspect, f);
	}
	if (error == 0) {
		assert(f->writes == 1 && f->r.scanned == 16 && f->r.phase == TX2_RINGS_INSPECTED);
		error = tx2_rings_assign(&f->r, &mapping, f);
	}
	if (error == 0) {
		assert(f->writes == 17 && f->r.assigned == 16 && f->r.phase == TX2_RINGS_ASSIGNED);
		error = tx2_rings_program(&f->r, &f->map, &program, f);
	}
	return (error);
}

static void
terminal(struct fixture *f)
{
	unsigned calls = f->calls;

	assert(f->writes == f->r.stores && f->r.attempted == (f->writes != 0));
	assert(tx2_rings_expand(&f->r, &f->trace, &mapping, f) == EALREADY);
	assert(tx2_rings_inspect(&f->r, &inspect, f) == EALREADY);
	assert(tx2_rings_assign(&f->r, &mapping, f) == EALREADY);
	assert(tx2_rings_program(&f->r, &f->map, &program, f) == EALREADY);
	assert(f->calls == calls);
}

static void
test_sequence(void)
{
	struct fixture f;
	unsigned calls;

	start(&f);
	assert(run(&f) == 0 && f.r.phase == TX2_RINGS_PROGRAMMED);
	assert(f.writes == 132 && f.verifies == 2 && f.ack == 0x404006 && f.ctl == 0x100001);
	for (unsigned q = 0; q < 16; q++) {
		const uint64_t *v = f.regs[q];

		assert(v[0] == 0x800 && v[1] == 0 && v[2] == 0);
		assert(v[3] == (q ? 0x14000000 : 0x17000002) && v[4] == 0x10004000642ULL);
		assert(v[5] == (q ? 0 : f.map.iq) && v[6] == f.map.oq[q]);
		assert(v[7] == (q ? 0 : 2048) && v[8] == 4096);
		for (unsigned j = 9; j < 20; j++)
			assert(v[j] == 0);
	}
	terminal(&f);
	calls = f.calls;
	for (unsigned i = 1; i <= calls; i++) {
		start(&f);
		f.fail = i;
		assert(run(&f) == ETIMEDOUT && f.calls == i && f.r.phase == TX2_RINGS_FAILED);
		terminal(&f);
	}
	for (unsigned i = 1; i <= 132; i++) {
		start(&f);
		f.corrupt = i;
		assert(run(&f) != 0 && f.writes == i && f.r.phase == TX2_RINGS_FAILED);
		if (i >= 2 && i <= 17)
			assert(f.r.assigned == i - 2 && f.r.failed_reg == 0x26000 + (i - 2) * 16);
		terminal(&f);
	}
}

static void
test_guards(void)
{
	struct fixture f;

	start(&f);
	assert(tx2_rings_inspect(&f.r, &inspect, &f) == EALREADY);
	assert(tx2_rings_assign(&f.r, &mapping, &f) == EALREADY);
	assert(tx2_rings_program(&f.r, &f.map, &program, &f) == EALREADY);
	assert(tx2_rings_expand(&f.r, &f.trace, &inspect, &f) == EINVAL);
	assert(tx2_rings_expand(NULL, &f.trace, &mapping, &f) == EINVAL);
	assert(tx2_rings_expand(&f.r, NULL, &mapping, &f) == EINVAL);
	assert(tx2_rings_inspect(&f.r, NULL, &f) == EINVAL);
	assert(tx2_rings_assign(&f.r, NULL, &f) == EINVAL);
	assert(tx2_rings_program(&f.r, &f.map, NULL, &f) == EINVAL);
	assert(f.calls == 0);
	for (unsigned i = 0; i < 5; i++) {
		start(&f);
		switch (i) {
		case 0:
			f.trace.phase = TX2_SDP_EXPECT_ACK;
			break;
		case 1:
			f.trace.vf_start = 16;
			break;
		case 2:
			f.trace.vf_end = 32;
			break;
		case 3:
			f.trace.pf_count = 64;
			break;
		case 4:
			f.trace.request = 0x404006;
			break;
		}
		assert(run(&f) == EPROTO && f.calls == 0);
	}
	for (unsigned i = 0; i < 7; i++) {
		start(&f);
		f.bme = i == 0;
		f.vfs = i == 1;
		f.rinfo = i == 2;
		f.no_iommu = i == 3;
		if (i == 4)
			f.ctl = 0x100001;
		if (i == 5)
			f.ack = 0x404005;
		if (i == 6)
			f.ack = UINT64_MAX;
		assert(run(&f) != 0 && f.writes == 0);
		assert(f.reads == (i >= 5 ? 1U : 0U));
		terminal(&f);
	}
	/* An unwritten output parameter is never a successful LEVELS read. */
	for (unsigned i = 1; i <= 54; i++) {
		start(&f);
		f.skip = i;
		assert(run(&f) == EIO && f.writes == 0);
	}
}

static void
test_changed(void)
{
	struct fixture f;

	for (unsigned q = 0; q < 16; q++) {
		for (unsigned j = 0; j < 20; j++) {
			start(&f);
			f.regs[q][j] ^= 1;
			assert(run(&f) == EIO && f.writes == (q != 0));
			assert(f.r.scanned == q && f.r.failed_ring == q);
			assert(f.r.failed_reg == fields[j] + q * (j == 0 ? 16 : 0x20000));
			terminal(&f);
		}
	}
	start(&f);
	assert(tx2_rings_expand(&f.r, &f.trace, &mapping, &f) == 0);
	assert(tx2_rings_inspect(&f.r, &inspect, &f) == 0);
	f.regs[15][0] = 0x800;
	assert(tx2_rings_assign(&f.r, &mapping, &f) == EIO && f.writes == 1);
	terminal(&f);
	start(&f);
	assert(tx2_rings_expand(&f.r, &f.trace, &mapping, &f) == 0);
	assert(tx2_rings_inspect(&f.r, &inspect, &f) == 0);
	assert(tx2_rings_assign(&f.r, &mapping, &f) == 0);
	f.regs[15][19] = 1;
	assert(tx2_rings_program(&f.r, &f.map, &program, &f) == EIO && f.writes == 17);
	terminal(&f);
	start(&f);
	assert(tx2_rings_expand(&f.r, &f.trace, &mapping, &f) == 0);
	assert(tx2_rings_inspect(&f.r, &inspect, &f) == 0);
	assert(tx2_rings_assign(&f.r, &mapping, &f) == 0);
	f.bme = true;
	assert(tx2_rings_program(&f.r, &f.map, &program, &f) == EBUSY && f.writes == 17);
	assert(f.verifies == 0);
	terminal(&f);
}

static void
test_offsets(void)
{
	struct fixture f;
	unsigned one = 0, all = 0, mapped = 0, reg;
	uint64_t value;

	start(&f);
	for (unsigned off = 0; off < 0x800000; off++) {
		assert(!tx2_rings_readable(off, 0));
		if (tx2_rings_readable(off, 0x10000)) {
			assert(slot(&f, off) != NULL);
			one++;
		}
		if (tx2_rings_readable(off, 0x100001)) {
			f.ctl = 0x100001;
			assert(slot(&f, off) != NULL);
			f.ctl = 0x10000;
			all++;
		}
		if (tx2_rings_mapping_write(off, 0x800))
			mapped++;
		assert(tx2_rings_mapping_write(off, 0x100001) == (off == 0x2c020));
	}
	assert(one == 21 && all == 321 && mapped == 16);
	assert(!tx2_rings_readable(UINT32_MAX, 0x100001));
	assert(!tx2_rings_readable(0x10080, 0x200001));
	assert(!tx2_rings_program_write(0x10020, f.map.iq, NULL));
	for (unsigned n = 1; n <= 132; n++) {
		expected_write(&f, n, &reg, &value);
		for (unsigned bit = 0; bit < 64; bit++) {
			assert(!tx2_rings_mapping_write(reg, value ^ (1ULL << bit)));
			assert(!tx2_rings_program_write(reg, value ^ (1ULL << bit), &f.map));
		}
	}
	for (unsigned q = 0; q < 17; q++) {
		for (unsigned j = 1; j < 20; j++) {
			reg = fields[j] + q * 0x20000;
			assert(!tx2_rings_program_write(reg, 1, &f.map));
			assert(!tx2_rings_program_write(reg, UINT32_MAX, &f.map));
			assert(!tx2_rings_program_write(reg, UINT64_MAX, &f.map));
			assert(tx2_rings_program_write(reg, 0, &f.map) == (j >= 11 && j <= 14 && q < 16));
		}
	}
}

static void
test_iovas(void)
{
	struct fixture f;

	start(&f);
	assert(tx2_rings_valid_iovas(&f.map));
	assert(!tx2_rings_valid_iovas(NULL));
	for (unsigned i = 0; i <= 16; i++) {
		uint64_t *addr = i == 0 ? &f.map.iq : &f.map.oq[i - 1];
		unsigned len = i == 0 ? 131072 : 65536;
		uint64_t old = *addr;

		*addr = 0;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = old + 1;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = UINT64_MAX - len + 1;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = (1ULL << 32) - len;
		assert(tx2_rings_valid_iovas(&f.map));
		*addr += 4096;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = 1ULL << 32;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = 0xfee00000ULL - len;
		assert(tx2_rings_valid_iovas(&f.map));
		*addr += 4096;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = 0xfef00000ULL;
		assert(tx2_rings_valid_iovas(&f.map));
		*addr = i == 0 ? f.map.oq[15] : f.map.iq + 131072 - 4096;
		assert(!tx2_rings_valid_iovas(&f.map));
		*addr = old;
	}
	f.map.oq[15] = f.map.oq[0] + 65536 - 4096;
	assert(run(&f) == EINVAL && f.writes == 17 && f.verifies == 0);
	terminal(&f);
}

int
main(void)
{
	test_offsets();
	test_guards();
	test_changed();
	test_iovas();
	test_sequence();
	return (0);
}
