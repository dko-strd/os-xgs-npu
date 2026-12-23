/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic isolated cable changes and mailbox completions in RAM.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_jacks.h"
#include "../contrib/octep_tx2/tx2_lan_ports.h"

static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};
static struct tx2_nwa_init list = { .count = 18, .mux_count = 1 };
static struct tx2_attr_set inventory = {
	.attempted = true, .valid = true, .length = { 16, 12, 12, 20 },
	.requests = 48, .receipts = 48, .released = 48, .completed = 48
};

enum fault {
	NONE, POST, TIMEOUT, MOVED, SHORT, BAD_ACK, REFUSED, TRANSLATION, LOST, UNRELEASED,
	UNSTABLE, WRONG_MAC
};

struct fixture {
	struct tx2_jacks s;
	struct tx2_jacks_target t;
	struct tx2_lif_bank bank;
	struct tx2_port_attrs sample[2][12];
	enum { IDLE, SENT, HELD, ACKED } phase;
	enum fault fault;
	unsigned at, sets, gets, receipts, released, reads;
	uint32_t sent[8], reply[5], length;
};

static void
profile(void)
{
	static const uint16_t records[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};

	for (unsigned i = 0; i < 18; i++) {
		list.ports[i].tag = records[i];
		list.ports[i].flags = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);
		list.ports[i].max_mtu = 9182;
	}
	for (unsigned i = 0; i < 12; i++) {
		inventory.ports[i] = (struct tx2_port_attrs){
			.tag = tags[i], .fields = 4, .type = i < 8 ? 0 : 3,
			.mac = { 2, 0x82, 0xc3, 0xf4, 5, (uint8_t)(i + 1) },
			.autoneg = i < 8, .speed = i < 8 ? 0 : 10000, .duplex = i >= 8
		};
	}
	assert(tx2_link_profile(&list, &inventory));
}

static void
accepted(struct tx2_lif_bank *b, unsigned jack)
{
	struct tx2_lif_evidence *p = &b->ports[jack - 1];

	*p = (struct tx2_lif_evidence){
		.target_epoch = b->target_epoch, .jack = jack, .tag = tags[jack - 1],
		.up_after = 1U << (jack - 1), .exclusive_first_writer = 1, .fresh_target = 1,
		.isolated_link = 1, .unique_mac = 1
	};
	memcpy(p->mac, inventory.ports[jack - 1].mac, 6);
	b->acked |= p->up_after;
	b->completed += 4;
}

static void
init(struct fixture *f, unsigned jack, unsigned previous, unsigned speed)
{
	memset(f, 0, sizeof(*f));
	f->bank = (struct tx2_lif_bank){
		.phase = TX2_LIF_BANK_READY, .completed = 1, .target_epoch = 91,
		.platform = { 3, 18, 128, 1, 1, 16, 15 }
	};
	accepted(&f->bank, 1);
	if (previous > 1)
		accepted(&f->bank, previous);
	f->t = (struct tx2_jacks_target){
		.list = &list, .inventory = &inventory, .bank = &f->bank,
		.epoch = 91, .jack = jack, .previous = previous, .isolated = true
	};
	for (unsigned i = 0; i < 2; i++) {
		unsigned active = i ? jack : previous;

		memcpy(f->sample[i], inventory.ports, sizeof(f->sample[i]));
		if (active) {
			struct tx2_port_attrs *p = &f->sample[i][active - 1];

			p->state = p->duplex = 1;
			p->speed = i ? speed : active <= 8 ? 1000 : 10000;
		}
	}
}

static bool
fails(const struct fixture *f, enum fault fault)
{
	return (f->fault == fault && f->at == f->released);
}

static int
check(void *arg)
{
	struct fixture *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	return (0);
}

static int
read_word(void *arg, unsigned off, uint32_t *word)
{
	struct fixture *f = arg;

	assert(f->phase == IDLE || f->phase == HELD);
	switch (off) {
	case TX2_MB_STATUS:
		*word = f->phase == HELD;
		break;
	case TX2_MB_TURN:
		*word = f->phase == IDLE ? 2 : fails(f, MOVED) ? 0 : 1;
		break;
	case TX2_MB_REPLY_LEN:
		*word = f->phase == IDLE ? 0 : f->length;
		break;
	default:
		assert(f->phase == HELD && off >= TX2_GET_REPLY && off % 4 == 0);
		assert(off - TX2_GET_REPLY < f->length && off - TX2_GET_REPLY < sizeof(f->reply));
		*word = f->reply[(off - TX2_GET_REPLY) / 4];
		if (++f->reads == 4 && fails(f, UNSTABLE))
			*word ^= 1;
	}
	return (0);
}

static int
submit(struct fixture *f, const uint32_t *msg, uint32_t length)
{
	assert(f->phase == IDLE && f->sets + f->gets == f->released + 1);
	memcpy(f->sent, msg, sizeof(f->sent));
	assert(tx2_attr_owned(msg, f->sent, false));
	f->phase = SENT;
	f->reads = 0;
	f->length = fails(f, SHORT) ? 4 : length;
	f->reply[0] = fails(f, BAD_ACK) ? 0x15 : 0x14;
	f->reply[1] = fails(f, REFUSED);
	return (fails(f, POST) ? EIO : 0);
}

static int
post(void *arg, const uint32_t *msg)
{
	struct fixture *f = arg;
	unsigned slot = f->t.jack - 1;
	uint32_t expected[8] = { 3, 0, tags[slot] };

	switch (f->sets++) {
	case 0: expected[1] = 2; expected[4] = 1500; break;
	case 1:
		expected[1] = 3;
		expected[4] = 0xf4c38202;
		expected[5] = 5 | (f->t.jack << 8);
		break;
	case 2: expected[4] = 1; break;
	case 3:
		assert(f->gets == 49 && f->released == 52 && f->s.moved == f->t.jack);
		assert(f->s.peer_speed == f->sample[1][slot].speed);
		expected[4] = 3;
		break;
	default: assert(0);
	}
	assert(!memcmp(msg, expected, sizeof(expected)));
	return (submit(f, msg, 8));
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct fixture *f = arg;
	const struct tx2_port_attrs *p;
	unsigned index = f->gets++, slot = f->t.jack - 1;
	uint32_t msg[8];

	assert(index < 49 && f->sets == 3 && !tx2_get_request(tag, attr, msg));
	if (index == 0) {
		assert(attr == 3 && tag == tags[slot]);
		f->reply[2] = 0xf4c38202 ^ (fails(f, WRONG_MAC) ? 2 : 0);
		f->reply[3] = 5 | (f->t.jack << 8);
		return (submit(f, msg, 16));
	}
	slot = (index - 1) % 12;
	p = &f->sample[(index - 1) / 24][slot];
	assert(tag == tags[slot]);
	if ((index - 1) % 24 < 12) {
		assert(attr == 0);
		f->reply[2] = p->state;
		return (submit(f, msg, 12));
	}
	assert(attr == 0x55);
	f->reply[2] = p->autoneg;
	f->reply[3] = p->speed;
	f->reply[4] = p->duplex;
	return (submit(f, msg, 20));
}

static int
wait_for(void *arg, uint32_t expected)
{
	struct fixture *f = arg;

	if (expected == 1) {
		assert(f->phase == SENT);
		if (fails(f, TIMEOUT))
			return (ETIMEDOUT);
		f->phase = HELD;
	} else {
		assert(expected == 0 && f->phase == ACKED);
		if (fails(f, UNRELEASED))
			return (ETIMEDOUT);
		f->released++;
		f->phase = IDLE;
	}
	return (0);
}

static int
receipt(void *arg)
{
	struct fixture *f = arg;
	uint32_t live[8];

	assert(f->phase == HELD && f->receipts == f->released);
	memcpy(live, f->sent, sizeof(live));
	if (live[2] & 0x8000) {
		live[2] = (live[2] >> 8) & 0x3f;
		live[3] = 2;
		assert(!tx2_attr_owned(f->sent, live, false));
	}
	if (fails(f, TRANSLATION))
		live[3] ^= 1;
	if (!tx2_attr_owned(f->sent, live, true) || fails(f, LOST))
		return (EIO);
	f->receipts++;
	f->phase = ACKED;
	return (0);
}

static const struct tx2_attr_ops ops = { check, read_word, send_get, wait_for, receipt };

static int
run(struct fixture *f, enum tx2_jack_action action, unsigned value)
{
	return (tx2_jacks_run(&f->s, &f->t, action, value, &ops, post, f));
}

static void
no_proof(const struct fixture *f)
{
	struct tx2_lif_evidence e = { .target_epoch = 1, .jack = 2 };

	assert(tx2_jacks_proof(&f->s, &f->t, &e));
	assert(!e.target_epoch && !e.jack && !e.isolated_link && !e.unique_mac);
}

static int
advance(struct fixture *f, enum tx2_jack_action through)
{
	int error = tx2_jacks_begin(&f->s, &f->t);

	for (enum tx2_jack_action a = TX2_JACK_MTU; a <= through && !error; a++) {
		unsigned value = a == TX2_JACK_AFTER ? f->t.jack :
		    a == TX2_JACK_PEER ? f->sample[1][f->t.jack - 1].speed : 1;

		no_proof(f);
		if (a != TX2_JACK_TX)
			assert(run(f, TX2_JACK_TX, 1) == EBUSY);
		error = run(f, a, value);
		assert(run(f, a, value) == EBUSY);
	}
	return (error);
}

static void
bank_test(struct fixture *f)
{
	struct tx2_lif_bank_call call;
	struct tx2_lif_evidence e;
	uint8_t empty[14] = { 0 }, entry[14] = { [6] = 0xdc, [7] = 5, [8] = 10 };
	static const unsigned cmds[] = { 37, 3, 37, 5 };
	unsigned jack = f->t.jack;

	assert(!tx2_jacks_proof(&f->s, &f->t, &e) && tx2_lif_evidence_valid(&e));
	assert(e.jack == jack && e.tag == tags[jack - 1] && e.target_epoch == 91);
	assert(e.up_before == 0 && e.up_after == f->s.after && !memcmp(e.mac, inventory.ports[jack - 1].mac, 6));
	assert(!tx2_lif_bank_begin(&f->bank, &e, &call));
	memcpy(entry, e.mac, 6);
	for (unsigned i = 0; i < 4; i++) {
		assert(!tx2_jacks_proof(&f->s, &f->t, &e));
		assert(call.jack == jack && call.request.cmd == cmds[i] && call.iface == tx2_lif_ids[jack - 1]);
		assert(!tx2_lif_bank_step(&f->bank, &e, call.sequence, cmds[i], 0,
		    i == 0 ? empty : i == 2 ? entry : NULL, i % 2 ? 0 : 14, &call));
	}
	assert(f->bank.acked == (f->s.acked | f->s.after));
	no_proof(f);
}

static void
check_moves(void)
{
	static const unsigned speeds[] = { 10, 100, 1000, 2500, 10000 };
	struct fixture f;

	for (unsigned jack = 2; jack <= 12; jack++) {
		for (unsigned old = 0; old <= 12; old++) {
			if (old == jack)
				continue;
			for (unsigned i = 0; i < sizeof(speeds) / sizeof(speeds[0]); i++) {
				unsigned speed = speeds[i];
				bool valid = jack <= 4 ? speed <= 1000 :
				    jack <= 8 ? speed <= 2500 : speed == 1000 || speed == 10000;

				init(&f, jack, old, speed);
				if (jack > 8)
					f.sample[1][jack - 1].autoneg = old % 2;
				if (!valid) {
					assert(advance(&f, TX2_JACK_TX) == ENOLINK && f.sets == 3);
					no_proof(&f);
					continue;
				}
				assert(!advance(&f, TX2_JACK_TX));
				assert(f.s.next == TX2_JACK_DONE && f.sets == 4 && f.gets == 49);
				assert(f.released == 53 && f.receipts == 53 && f.s.released == 4);
				assert(f.s.before == (old ? 1U << (old - 1) : 0) && f.s.after == (1U << (jack - 1)));
				assert(f.s.peer_speed == speed && f.s.scan.sample[1].ports[jack - 1].autoneg ==
				    f.sample[1][jack - 1].autoneg);
				assert(tx2_jacks_begin(&f.s, &f.t) == EALREADY && run(&f, TX2_JACK_TX, 1) == EBUSY);
				bank_test(&f);
			}
		}
	}
}

static void
check_transport(void)
{
	struct fixture f;

	for (unsigned i = 0; i < 53; i++) {
		for (enum fault fault = POST; fault <= UNSTABLE; fault++) {
			bool set = i < 3 || i == 52;

			if (fault == UNSTABLE && !set)
				continue;
			init(&f, 9, 1, 10000);
			f.fault = fault;
			f.at = i;
			assert(advance(&f, TX2_JACK_TX) != 0 && f.s.next == TX2_JACK_FAILED);
			assert(f.sets + f.gets == i + 1);
			assert(f.released == i + (fault == REFUSED || (!set && (fault == SHORT || fault == BAD_ACK))));
			assert(f.receipts == f.released + (fault == UNRELEASED));
			assert(run(&f, f.s.last, 1) == EBUSY && tx2_jacks_begin(&f.s, &f.t) == EALREADY);
			no_proof(&f);
		}
	}
	init(&f, 2, 1, 1000);
	f.fault = WRONG_MAC;
	f.at = 3;
	assert(advance(&f, TX2_JACK_TX) == EPROTO && f.released == 4 && !f.s.mac.valid);
	no_proof(&f);
}

static void
check_identity(void)
{
	struct fixture f;
	struct tx2_attr_set duplicate = inventory;
	struct tx2_lif_bank copy;
	struct tx2_lif_evidence e;

#define REJECT(field, value) do { \
	init(&f, 9, 1, 10000); \
	f.field = (value); \
	assert(tx2_jacks_begin(&f.s, &f.t) && f.s.next == TX2_JACK_FAILED); \
	assert(!f.gets && !f.sets); \
	no_proof(&f); \
} while (0)
	REJECT(t.jack, 0);
	REJECT(t.jack, 1);
	REJECT(t.jack, 13);
	REJECT(t.previous, 2);
	REJECT(t.previous, 9);
	REJECT(t.previous, 13);
	REJECT(t.epoch, 0);
	REJECT(t.isolated, false);
	REJECT(t.inventory, NULL);
	REJECT(t.list, NULL);
	REJECT(t.bank, NULL);
	REJECT(bank.target_epoch, 92);
	REJECT(bank.phase, TX2_LIF_BANK_PENDING);
	REJECT(bank.acked, 0);
	REJECT(bank.acked, 0x1001);
	REJECT(bank.completed, 1);
	REJECT(bank.platform.id, 0);
	REJECT(bank.ports[0].target_epoch, 92);
	REJECT(bank.ports[0].mac[4], 0);
	REJECT(bank.ports[0].tag, tags[2]);
	REJECT(bank.ports[2].jack, 3);
#undef REJECT
	init(&f, 2, 0, 1000);
	accepted(&f.bank, 2);
	assert(tx2_jacks_begin(&f.s, &f.t) == EPERM);
	init(&f, 2, 0, 1000);
	assert(!advance(&f, TX2_JACK_MTU));
	f.t.inventory = &duplicate;
	assert(run(&f, TX2_JACK_MAC, 1) == EPERM && f.sets == 1);
	init(&f, 2, 0, 1000);
	assert(!advance(&f, TX2_JACK_MTU));
	inventory.ports[1].mac[3] ^= 2;
	assert(run(&f, TX2_JACK_MAC, 1) == EPERM && f.sets == 1);
	inventory.ports[1].mac[3] ^= 2;
	init(&f, 2, 0, 1000);
	assert(!advance(&f, TX2_JACK_PEER));
	copy = f.bank;
	f.t.bank = &copy;
	assert(run(&f, TX2_JACK_TX, 1) == EPERM && f.sets == 3);
	init(&f, 2, 0, 1000);
	assert(!advance(&f, TX2_JACK_TX));
	assert(!tx2_jacks_proof(&f.s, &f.t, &e));
	assert(tx2_jacks_proof(&f.s, &f.t, &f.bank.ports[0]) == EINVAL);
	assert(tx2_jacks_proof(&f.s, &f.t, (void *)&inventory) == EINVAL);
	assert(tx2_jacks_proof(&f.s, &f.t, (void *)&list) == EINVAL);
	assert(tx2_jacks_proof(&f.s, &f.t, NULL) == EINVAL);
	assert(!tx2_jacks_proof(&f.s, &f.t, &e));
	tx2_jacks_fail(&f.s, EBUSY);
	no_proof(&f);
}

static void
check_observations(void)
{
	struct fixture f;

#define NO_LINK(field, value) do { \
	init(&f, 9, 1, 10000); \
	f.field = (value); \
	assert(advance(&f, TX2_JACK_TX) && f.s.next == TX2_JACK_FAILED); \
	assert(f.sets == 3 && f.gets <= 49); \
	no_proof(&f); \
} while (0)
	NO_LINK(sample[0][0].state, 0);
	NO_LINK(sample[0][8].state, 1);
	NO_LINK(sample[0][10].state, 1);
	NO_LINK(sample[1][0], f.sample[0][0]);
	NO_LINK(sample[1][8].state, 0);
	NO_LINK(sample[1][8].duplex, 0);
	NO_LINK(sample[1][8].autoneg, 2);
	NO_LINK(sample[1][8].speed, UINT32_MAX);
	NO_LINK(sample[1][9].state, 1);
	NO_LINK(sample[1][9].speed, 1000);
	NO_LINK(sample[1][10].autoneg, 1);
	NO_LINK(sample[1][4].speed, 1000);
#undef NO_LINK
	init(&f, 9, 0, 1000);
	f.sample[1][8].state = 0;
	assert(advance(&f, TX2_JACK_TX) == ENOLINK && f.sets == 3);
	init(&f, 4, 0, 1000);
	f.sample[0][0].state = f.sample[0][0].duplex = 1;
	f.sample[0][0].speed = 1000;
	assert(advance(&f, TX2_JACK_TX) == ENOLINK && f.gets == 25);
	init(&f, 5, 1, 2500);
	f.sample[1][4].duplex = 0;
	assert(advance(&f, TX2_JACK_TX) == ENOLINK && f.sets == 3);
	init(&f, 5, 1, 2500);
	f.sample[0][4].speed = UINT32_MAX;
	f.sample[0][4].duplex = 0xff;
	assert(!advance(&f, TX2_JACK_TX));
	init(&f, 3, 1, 1000);
	assert(!advance(&f, TX2_JACK_BEFORE));
	assert(run(&f, TX2_JACK_AFTER, 2) == EINVAL && f.gets == 25);
	init(&f, 3, 1, 1000);
	assert(!advance(&f, TX2_JACK_AFTER));
	assert(run(&f, TX2_JACK_PEER, 100) == ENOLINK && f.sets == 3);
	assert(run(&f, TX2_JACK_PEER, 1000) == EBUSY);
	init(&f, 3, 1, 1000);
	assert(!advance(&f, TX2_JACK_AFTER));
	assert(run(&f, TX2_JACK_PEER, 0) == EINVAL && f.sets == 3);
	init(&f, 3, 1, 1000);
	assert(!advance(&f, TX2_JACK_BEFORE));
	assert(tx2_jacks_run(&f.s, &f.t, TX2_JACK_AFTER, 3, NULL, post, &f) == EINVAL);
	assert(f.gets == 25);
}

static void
check_retained_settings(void)
{
	struct fixture f;

	/* Measured Port1 -> Port2 move. Only Port2 changed its settings. */
	init(&f, 2, 1, 1000);
	f.sample[1][0].speed = 1000;
	f.sample[1][0].duplex = 1;
	assert(!advance(&f, TX2_JACK_TX));
	assert(f.s.before == 1 && f.s.after == 2 && f.s.scan.state_changed == 3);
	assert(f.s.scan.settings_changed == 2 && f.s.peer_speed == 1000);
	assert(f.gets == 49 && f.sets == 4 && f.released == 53);
	bank_test(&f);

	/* The next move can keep the earlier disconnected jack unchanged. */
	init(&f, 3, 2, 1000);
	f.sample[0][0].speed = f.sample[1][0].speed = f.sample[1][1].speed = 1000;
	f.sample[0][0].duplex = f.sample[1][0].duplex = f.sample[1][1].duplex = 1;
	assert(!advance(&f, TX2_JACK_TX));
	assert(f.s.scan.state_changed == 6 && f.s.scan.settings_changed == 4);
	bank_test(&f);

	/* Unacknowledged, mismatched and unrelated retained settings fail
	 * before the final SET even when the carrier mask is correct.
	 */
	for (unsigned fault = 0; fault < 7; fault++) {
		init(&f, 2, 1, 1000);
		f.sample[1][0].speed = 1000;
		f.sample[1][0].duplex = 1;
		switch (fault) {
		case 0: f.sample[0][0].speed = 100; break;
		case 1: f.sample[1][0].speed = 100; break;
		case 2: f.sample[1][0].duplex = 0; break;
		case 3: f.sample[1][0].autoneg = 0; break;
		case 4: f.sample[1][0].state = 1; break;
		case 5:
			f.sample[0][2].speed = f.sample[1][2].speed = 1000;
			f.sample[0][2].duplex = f.sample[1][2].duplex = 1;
			break;
		case 6:
			accepted(&f.bank, 3);
			f.sample[0][2].speed = 1000;
			f.sample[0][2].duplex = 1;
			break;
		}
		assert(advance(&f, TX2_JACK_TX) == ENOLINK && f.sets == 3);
		no_proof(&f);
	}
}

static void
check_revalidation(void)
{
	struct fixture f;

#define STALE(field, value) do { \
	init(&f, 10, 4, 10000); \
	assert(!advance(&f, TX2_JACK_PEER)); \
	f.field = (value); \
	assert(run(&f, TX2_JACK_TX, 1) && f.sets == 3); \
	no_proof(&f); \
	init(&f, 10, 4, 10000); \
	assert(!advance(&f, TX2_JACK_TX)); \
	f.field = (value); \
	no_proof(&f); \
} while (0)
	STALE(t.epoch, 92);
	STALE(t.isolated, false);
	STALE(t.jack, 12);
	STALE(t.previous, 0);
	STALE(s.moved, 0);
	STALE(s.peer_speed, 1000);
	STALE(s.before, 0);
	STALE(s.after, 1);
	STALE(s.address[9][0], 4);
	STALE(s.mac.ports[9].mac[0], 4);
	STALE(s.mac.ports[9].tag, 3);
	STALE(s.mac.released, 0);
	STALE(s.scan.sample[0].ports[9].state, 1);
	STALE(s.scan.sample[1].ports[3].state, 1);
	STALE(s.scan.sample[1].ports[9].state, 0);
	STALE(s.scan.sample[1].ports[9].speed, 1000);
	STALE(s.scan.sample[1].receipts, 23);
	STALE(s.scan.state_changed, 0);
	STALE(s.scan.settings_changed, 0);
	STALE(s.scan.stopped, true);
	STALE(s.receipts, 2);
	STALE(s.released, 2);
	STALE(s.set_ack, 0);
	STALE(s.set_status, 1);
	STALE(bank.platform.num_workers, 14);
	STALE(bank.phase, TX2_LIF_BANK_STOPPED);
	STALE(bank.ports[3].tag, tags[4]);
#undef STALE
}

static void
check_reselect(void)
{
	struct fixture f;
	struct tx2_port_bindings b = { 0 };
	struct tx2_attr_set a;

	/* Return from every other jack to Port1 and back. The two
	 * measured bindings are intentionally in reverse order.
	 */
	for (unsigned j = 2; j <= 12; j++) {
		init(&f, j, 1, 1000);
		accepted(&f.bank, j);
		b.count = 2;
		b.ports[0] = (struct tx2_frame_port){ .jack = j, .tag = tags[j - 1] };
		b.ports[1] = (struct tx2_frame_port){ .jack = 1, .tag = tags[0] };
		for (unsigned direction = 0; direction < 2; direction++) {
			unsigned next = direction ? j : 1, old = direction ? 1 : j;
			unsigned speed = next > 8 ? 10000 : 1000;

			f.t.previous = old;
			f.t.jack = next;
			a = (struct tx2_attr_set){
				.valid = true, .attempted = true, .completed = 13, .requests = 13,
				.receipts = 13, .released = 13, .last_len = 20, .last_ack = 0x14,
				.last_attr = 0x55, .last_tag = tags[next - 1]
			};
			for (unsigned i = 0; i < 12; i++)
				a.ports[i] = (struct tx2_port_attrs){ .tag = tags[i], .fields = 1 };
			a.ports[next - 1] = (struct tx2_port_attrs){
				.tag = tags[next - 1], .state = 1, .fields = 2,
				.speed = speed, .autoneg = next <= 8, .duplex = 1
			};
			assert(tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			assert(!tx2_lan_reselect(&b, &f.t, 3, &a, speed));
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, 100));
			assert(!tx2_lan_reselect(&b, &f.t, 0, NULL, speed));
			assert(!tx2_lan_reselect(&b, NULL, 0, &a, speed));
			a.ports[old - 1].state = 1;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			a.ports[old - 1].state = 0;
			a.ports[next - 1].state = 0;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			a.ports[next - 1].state = 1;
			a.released--;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			a.released++;
			f.t.previous = next;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			f.t.previous = old;
			f.t.epoch++;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			f.t.epoch--;
			f.t.isolated = false;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			f.t.isolated = true;
			b.count--;
			assert(!tx2_lan_reselect(&b, &f.t, 0, &a, speed));
			b.count++;
		}
	}
}

static void
check_lan(void)
{
	static const unsigned order[12] = { 1, 2, 9, 6, 12, 4, 3, 10, 5, 11, 8, 7 };
	struct fixture f;
	struct tx2_frame_port p = { 0 };
	struct tx2_port_bindings b = { 0 };
	struct tx2_lif_bank bad;

	init(&f, 2, 1, 1000);
	for (unsigned i = 0; i < 12; i++) {
		unsigned j = order[i];

		if (i)
			accepted(&f.bank, j);
		assert(!tx2_lan_ports(&b, &f.bank, &list, &inventory, 91, j, &p));
		b.ports[b.count++] = (struct tx2_frame_port){ .jack = j, .tag = tags[j - 1] };
		for (unsigned k = 0; k <= i; k++) {
			assert(tx2_lan_ports(&b, &f.bank, &list, &inventory, 91, order[k], &p));
			assert(p.jack == order[k] && p.tag == tags[p.jack - 1]);
		}
		assert(!tx2_lan_ports(&b, &f.bank, &list, &inventory, 92, j, &p));
		assert(!tx2_lan_ports(&b, &f.bank, &list, &inventory, 91, 13, &p));
		bad = f.bank;
		bad.ports[j - 1].target_epoch++;
		assert(!tx2_lan_ports(&b, &bad, &list, &inventory, 91, 1, &p));
		bad = f.bank;
		bad.ports[j - 1].mac[4]++;
		assert(!tx2_lan_ports(&b, &bad, &list, &inventory, 91, 1, &p));
		bad = f.bank;
		bad.acked ^= 1U << (j - 1);
		assert(!tx2_lan_ports(&b, &bad, &list, &inventory, 91, j, &p));
		bad = f.bank;
		bad.phase = TX2_LIF_BANK_PENDING;
		assert(!tx2_lan_ports(&b, &bad, &list, &inventory, 91, 1, &p));
	}
	b.ports[2].tag = tags[3];
	assert(!tx2_lan_ports(&b, &f.bank, &list, &inventory, 91, 1, &p));
}

int
main(void)
{
	profile();
	check_lan();
	check_reselect();
	check_moves();
	check_transport();
	check_identity();
	check_observations();
	check_retained_settings();
	check_revalidation();
	return (0);
}
