/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Simulated firmware, including delayed ACKs and ambiguous completion.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "../contrib/octep_tx2/tx2_reply.h"

struct fake {
	unsigned fail;
	unsigned delay;
	unsigned writes;
	unsigned samples;
	uint64_t last;
};

static int
preflight(void *arg)
{
	struct fake *f = arg;

	assert(f->writes == 0 && f->samples == 0);
	return (f->fail == 1 ? ENXIO : 0);
}

static int
send_word(void *arg)
{
	struct fake *f = arg;

	assert(f->writes == 0 && f->samples == 0);
	f->writes++;
	return (f->fail == 2 ? EIO : 0);
}

static int
sample(void *arg, uint64_t *word)
{
	struct fake *f = arg;

	assert(f->writes == 1);
	*word = ++f->samples <= f->delay ? 0x404005 : f->last;
	return (f->fail == 3 ? EIO : 0);
}

static int
verify(void *arg)
{
	struct fake *f = arg;

	assert(f->writes == 1 && f->samples == f->delay + 1);
	return (f->fail == 4 ? EBUSY : 0);
}

static void
tick(void)
{
}

static void
run(unsigned fail, unsigned delay, uint64_t last, int expected)
{
	const struct tx2_reply_ops ops = { preflight, send_word, sample, verify, tick };
	struct tx2_offer o = { .attempted = true, .readback = true, .idle = true,
	    .sampled = true, .accepted = true, .word = 0xc10006 };
	struct tx2_reply r = { 0 };
	struct fake f = { .fail = fail, .delay = delay, .last = last };

	assert(tx2_reply_once(&o, &r, &ops, &f) == EALREADY);
	assert(tx2_sdp_observe(&o.trace, o.word) == TX2_SDP_EXPECT_REQUEST);
	o.idle = false;
	assert(tx2_reply_once(&o, &r, &ops, &f) == EINVAL);
	o.idle = true;
	assert(f.writes == 0 && f.samples == 0);
	assert(tx2_reply_once(&o, &r, &ops, &f) == expected);
	assert(r.ack == (expected == 0));
	assert(r.polls == f.samples && r.polls <= 40);
	assert(f.writes == (fail != 1) && r.attempted == (fail != 1));
	if (r.ack) {
		assert(o.trace.phase == TX2_SDP_ACK_SEEN);
		assert(o.trace.request == 0x404005 && o.trace.vf_start == 64);
		assert(o.trace.vf_end == 80 && o.trace.pf_count == 16);
	}
	if (r.attempted) {
		assert(tx2_reply_once(&o, &r, &ops, &f) == EALREADY);
		r = (struct tx2_reply){ 0 };
		assert(tx2_reply_once(&o, &r, &ops, &f) == EALREADY);
		assert(f.writes == 1);
	}
}

int
main(void)
{
	for (unsigned i = 0; i < 40; i++)
		run(0, i, 0x404006, 0);
	run(0, 40, 0x404006, ETIMEDOUT);
	run(0, 0, 0x404005, ETIMEDOUT);
	run(0, 0, 0xc10006, EPROTO);
	run(0, 0, 0, EPROTO);
	run(0, 0, UINT64_MAX, EPROTO);
	for (unsigned i = 0; i < 64; i++)
		run(0, 1, 0x404006 ^ (1ULL << i), EPROTO);
	run(1, 0, 0, ENXIO);
	run(2, 0, 0, EIO);
	run(3, 0, 0x404006, EIO);
	run(4, 0, 0x404006, EBUSY);
	return (0);
}
