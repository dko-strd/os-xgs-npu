/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic host traces only. No transport, measured addresses or I/O.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_open.h"

static struct tx2_nwa_init list = { .count = 18, .mux_count = 1 };
static struct tx2_attr_set inventory = {
	.attempted = true, .valid = true, .length = { 16, 12, 12, 20 },
	.requests = 48, .receipts = 48, .released = 48, .completed = 48
};
static struct tx2_link_scan rise = {
	.list = &list, .inventory = &inventory, .completed = 2,
	.sample = { { .valid = true }, { .valid = true } },
	.attempted = true, .settings_changed = 1
};

enum sample { MTU, MAC, UP, RISE, FALL, STOP, DOWN, COUNT };

static const uint8_t requests[COUNT][32] = {
	[MTU]  = { 3, [4] = 2, [8] = 0x46, 0x84, [16] = 0xdc, 5 },
	[MAC]  = { 3, [4] = 3, [8] = 0x46, 0x84, [16] = 2, 1, 2, 3, 4, 5 },
	[UP]   = { 3, [8] = 0x46, 0x84, [16] = 1 },
	[RISE] = { 3, [8] = 0x46, 0x84, [16] = 3 },
	[FALL] = { 3, [8] = 0x46, 0x84, [16] = 2 },
	[STOP] = { 3, [8] = 0x46, 0x84, [16] = 2 },
	[DOWN] = { 3, [8] = 0x46, 0x84, [16] = 0 }
};
static const uint8_t ack[8] = { 0x14 };

static void
setup(void)
{
	static const uint16_t tags[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};

	for (unsigned i = 0; i < 18; i++) {
		list.ports[i].tag = tags[i];
		list.ports[i].flags = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);
		list.ports[i].max_mtu = 9182;
	}
	for (unsigned i = 0; i < 12; i++) {
		struct tx2_port_attrs *p = &inventory.ports[i];

		p->tag = tx2_ports_hypothesis[i];
		p->type = i < 8 ? 0 : 3;
		p->fields = 4;
		for (unsigned j = 0; j < 6; j++)
			p->mac[j] = j == 0 ? 2 : j;
		p->mac[5] += i;
	}
}

static struct tx2_open_exchange
event(enum sample which)
{
	return ((struct tx2_open_exchange){
	    .request = requests[which], .request_len = 32, .reply = ack, .reply_len = 8,
	    .released = true, .stopping = which == STOP || which == DOWN,
	    .isolated = which == RISE || which == FALL, .peer_before = which == FALL,
	    .peer_after = which == RISE, .rise = which == RISE ? &rise : NULL
	});
}

static void
reject(struct tx2_open_trace t, struct tx2_open_exchange e)
{
	struct tx2_open_exchange first = event(MTU);

	assert(!tx2_open_record(&t, &e));
	assert(t.phase == TX2_OPEN_REJECTED);
	assert(!tx2_open_begin(&t, &list, &inventory));
	assert(!tx2_open_record(&t, &first));
}

static void
check_corruption(struct tx2_open_trace t, enum sample which)
{
	struct tx2_open_exchange e = event(which);
	uint8_t q[32], r[8];

	memcpy(q, e.request, sizeof(q));
	memcpy(r, e.reply, sizeof(r));
	e.request = q;
	e.reply = r;
	for (unsigned bit = 0; bit < 32 * 8; bit++) {
		q[bit / 8] ^= 1U << (bit % 8);
		reject(t, e);
		q[bit / 8] ^= 1U << (bit % 8);
	}
	for (unsigned bit = 0; bit < 8 * 8; bit++) {
		r[bit / 8] ^= 1U << (bit % 8);
		reject(t, e);
		r[bit / 8] ^= 1U << (bit % 8);
	}
	e.request_len = 31;
	reject(t, e);
	e.request_len = 33;
	reject(t, e);
	e.request_len = 32;
	e.reply_len = 264;
	reject(t, e);
	e.reply_len = 7;
	reject(t, e);
	e.reply_len = 8;
	e.released = false;
	reject(t, e);
	e.reply = NULL;
	e.reply_len = 0;
	reject(t, e);
}

static void
check_edges(struct tx2_open_trace t)
{
	struct tx2_open_exchange e = event(RISE);
	struct tx2_link_scan other = rise;

	reject(t, event(DOWN));
	reject(t, event(FALL));
	e.rise = NULL;
	reject(t, e);
	e.rise = &other;
	other.inventory = NULL;
	reject(t, e);
	other = rise;
	other.settings_changed = 3;
	reject(t, e);
	other.settings_changed = 0;
	reject(t, e);
	e = event(RISE);
	e.peer_before = true;
	reject(t, e);
	e.peer_before = false;
	e.peer_after = false;
	reject(t, e);
	e.peer_after = true;
	e.isolated = false;
	reject(t, e);
}

static void
check_stop(struct tx2_open_trace t)
{
	struct tx2_open_exchange stop = event(STOP), down = event(DOWN);

	assert(tx2_open_record(&t, &stop));
	assert(t.phase == TX2_OPEN_WAIT_DOWN);
	assert(tx2_open_record(&t, &down));
	assert(t.phase == TX2_OPEN_ADMIN_DOWN);
	reject(t, down);
}

int
main(void)
{
	static const enum tx2_open_phase after[COUNT] = {
		TX2_OPEN_WAIT_MAC, TX2_OPEN_WAIT_UP, TX2_OPEN_ADMIN_UP, TX2_OPEN_SAW_RISE,
		TX2_OPEN_SAW_FALL, TX2_OPEN_WAIT_DOWN, TX2_OPEN_ADMIN_DOWN
	};
	struct tx2_open_trace t = { 0 };

	setup();
	inventory.valid = false;
	assert(!tx2_open_begin(&t, &list, &inventory));
	inventory.valid = true;
	assert(!tx2_open_begin(&t, &list, &inventory));
	t = (struct tx2_open_trace){ 0 };
	assert(tx2_open_begin(&t, &list, &inventory));
	assert(t.phase == TX2_OPEN_WAIT_MTU);
	reject(t, event(MAC));
	reject(t, event(UP));
	for (enum sample i = MTU; i < COUNT; i++) {
		struct tx2_open_exchange e = event(i);

		check_corruption(t, i);
		inventory.ports[0].mac[1] ^= 1;
		reject(t, e);
		inventory.ports[0].mac[1] ^= 1;
		assert(tx2_open_record(&t, &e) && t.phase == after[i]);
		reject(t, e);
		if (i == UP)
			check_edges(t);
		if (i == UP || i == RISE || i == FALL)
			check_stop(t);
	}
	return (0);
}
