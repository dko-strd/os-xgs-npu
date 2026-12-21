/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Simulated TX2 discovery, with independent offsets and word ordering.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_discover.h"

struct fake {
	uint32_t regs[13];
	uint32_t len;
	unsigned stores, reads, fail_at;
	bool timeout, replaced, bad_ack;
};

static int
check(void *arg)
{
	struct fake *f = arg;

	return (f->replaced && f->stores == 3 ? ENXIO : 0);
}

static int
read_word(void *arg, unsigned off, uint32_t *word)
{
	struct fake *f = arg;

	assert(off % 4 == 0);
	if (off < 0x34) {
		*word = f->regs[off / 4];
		return (0);
	}
	assert(off == 0x38 + f->reads * 4 && f->reads < 505 && f->stores == 3);
	f->reads++;
	*word = 0;
	switch (off - 0x38) {
	case 0: *word = f->bad_ack ? 0x13 : 0x14; break;
	case 8: *word = 1; break;
	case 12: *word = 0x18446; break;
	case 2012: *word = 1; break;
	case 2016: *word = 0xaaaa0001; break;
	}
	return (0);
}

static int
post(void *arg, enum tx2_mb_action action)
{
	struct fake *f = arg;

	assert((unsigned)action == f->stores++);
	if (f->fail_at == f->stores)
		return (EIO);
	if (action == TX2_MB_SEND)
		f->regs[6] = 1;
	if (action == TX2_MB_ACK) {
		assert(f->regs[8] == 1);
		f->regs[6] = 2;
	}
	return (0);
}

static int
wait(void *arg, uint32_t status)
{
	struct fake *f = arg;

	if (status == 1) {
		assert(f->stores == 3);
		if (f->timeout)
			return (ETIMEDOUT);
		f->regs[8] = 1;
		f->regs[9] = f->len;
	} else {
		assert(status == 0 && f->stores == 4 && f->regs[6] == 2);
		f->regs[8] = f->regs[9] = 0;
	}
	return (0);
}

int
main(void)
{
	const struct tx2_mb_ops ops = { check, read_word, post, wait };
	const struct fake clean = { .regs = { 0xcafebabe, 0x34, 0x7fcc, 0x8000, 0x8000 },
	    .len = 2020 };
	struct fake f;
	struct tx2_discovery d;

	for (unsigned i = 0; i < 10; i++) {
		if (i == 5 || i == 7)
			continue;
		f = clean;
		f.regs[i] ^= 1;
		memset(&d, 0, sizeof(d));
		assert(tx2_discover_once(&d, &ops, &f) != 0 && f.stores == 0);
	}
	for (unsigned i = 0; i < 10; i++) {
		f = clean;
		memset(&d, 0, sizeof(d));
		if (i <= 4) f.fail_at = i;
		if (i == 5) f.timeout = true;
		if (i == 6) f.replaced = true;
		if (i == 7) f.len = UINT32_MAX;
		if (i == 8) f.len = 2019;
		if (i == 9) f.bad_ack = true;
		assert((tx2_discover_once(&d, &ops, &f) == 0) == (i == 0));
		assert(d.valid == (i == 0));
		if (i == 0) {
			assert(f.reads == 505 && d.released && f.stores == 4);
			assert(d.list.count == 1 && d.list.ports[0].tag == 0x8446);
		}
		if (i == 5 || i == 6)
			assert(f.stores == 3 && !d.acknowledged);
		if (i == 7 || i == 8)
			assert(f.reads == 0 && d.released);
		assert(tx2_discover_once(&d, &ops, &f) == EALREADY);
	}
	return (0);
}
