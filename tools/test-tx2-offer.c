/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Inject a failure at every step of the single-use SDP observation.
 * All registers here are simulated. No target is required.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "../contrib/octep_tx2/tx2_offer.h"

struct fake {
	unsigned calls;
	unsigned fail;
	unsigned writes;
	unsigned samples;
	uint64_t registers[5];
};

static int
step(struct fake *f)
{
	return (++f->calls == f->fail ? EIO : 0);
}

static int
check(void *arg, uint64_t expected)
{
	struct fake *f = arg;

	assert(f->calls == 0 || f->calls == 2 || f->calls == 8);
	assert(expected == (f->calls == 0 ? 0 : 0x10000));
	return (step(f));
}

static int
claim(void *arg)
{
	struct fake *f = arg;

	assert(f->calls == 1 && f->writes == 0);
	f->writes++;
	return (step(f));
}

static int
read_ring(void *arg, unsigned reg, uint64_t *value)
{
	static const unsigned offsets[] = { 0x10010, 0x10160, 0x10000, 0x10150, 0x10080 };
	struct fake *f = arg;

	assert(f->writes == 1 && f->calls >= 3 && f->calls < 8);
	assert(offsets[f->calls - 3] == reg);
	if (reg == 0x10080)
		f->samples++;
	*value = f->registers[f->calls - 3];
	return (step(f));
}

static void
run(unsigned fail, unsigned change, uint64_t word)
{
	const struct tx2_offer_ops ops = { check, claim, read_ring };
	struct tx2_offer offer = { 0 };
	struct fake f = { .fail = fail, .registers = { 0, 0, 1ULL << 28, 1ULL << 40, 0xc10006 } };
	unsigned calls;

	if (change < 5)
		f.registers[change] = word;
	int error = tx2_offer_once(&offer, &ops, &f);
	assert((error == 0) == (fail == 0 && change == 5));
	assert(offer.accepted == (error == 0));
	assert(f.writes == (fail != 1) && offer.attempted == (fail != 1));
	assert(f.samples == ((fail == 0 || fail >= 8) && change >= 4));
	assert(offer.sampled == (f.samples && fail != 8));
	assert(offer.readback == (fail == 0 || fail >= 4));
	if (offer.accepted) {
		assert(offer.trace.phase == TX2_SDP_EXPECT_REQUEST);
		assert(offer.trace.vf_start == 64 && offer.trace.request == 0);
	}
	if (offer.attempted) {
		calls = f.calls;
		assert(tx2_offer_once(&offer, &ops, &f) == EALREADY);
		assert(calls == f.calls && f.writes == 1);
	}
}

int
main(void)
{
	for (unsigned i = 0; i <= 9; i++)
		run(i, 5, 0);
	for (unsigned i = 0; i < 5; i++)
		run(0, i, UINT64_MAX);
	for (unsigned i = 0; i < 64; i++) {
		run(0, 0, 1ULL << i);
		run(0, 1, 1ULL << i);
		run(0, 4, 0xc10006 ^ (1ULL << i));
	}
	run(0, 2, 0);
	run(0, 3, 0);
	run(0, 4, 0x404005);
	run(0, 4, 0x404006);
	return (0);
}
