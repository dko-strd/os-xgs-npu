/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 link observations. Exercise the mailbox parser and
 * carrier decisions with an in-memory peer and a monotonic test clock.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_links.h"

#define ALL 0xfffU

static const uint16_t tags[12] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};

enum fault {
	NONE, CHECK, SEND, WAIT, READ, BAD_TURN, SHORT, BAD_ACK, REFUSED, RECEIPT, RELEASE,
	FALSE_RETRY, SLOW, REGRESSION, REPLACED, STALE_SEND, STOP, ADMIN_CHANGE
};

struct fixture {
	struct tx2_links s;
	struct tx2_links_target t;
	struct tx2_links_admin admin;
	struct tx2_port_bindings measured;
	struct tx2_lif_bank bank;
	struct tx2_nwa_init list;
	struct tx2_attr_set inventory;
	struct tx2_port_attrs live[12];
	unsigned order[24], gets, sent, receipts, released, checks, duration;
	enum { IDLE, POSTED, HELD, ACKED } phase;
	enum fault fault;
	uint32_t reply[5], length;
	uint64_t now;
};

static void
profile(struct fixture *f, unsigned measured, unsigned selected, bool exclusive)
{
	static const uint16_t records[18] = {
		6, 0, 1, 2, 3, 4, 5, 0x8c46, 0x8446, 0x8546, 0x8646, 0x8746,
		0x8846, 0x8946, 0x8a46, 0x8b46, 0x8c20, 0x8c01
	};

	memset(f, 0, sizeof(*f));
	f->t = (struct tx2_links_target){
		.measured = &f->measured, .bank = &f->bank, .list = &f->list, .inventory = &f->inventory,
		.epoch = 91, .session = 2, .selected = selected, .exclusive = exclusive
	};
	f->list.count = 18;
	f->list.mux_count = 1;
	for (unsigned i = 0; i < 18; i++) {
		f->list.ports[i].tag = records[i];
		f->list.ports[i].flags = (i >= 3 && i <= 6) || (i >= 8 && i <= 15);
		f->list.ports[i].max_mtu = 9182;
	}
	f->inventory = (struct tx2_attr_set){
		.attempted = true, .valid = true, .length = { 16, 12, 12, 20 },
		.requests = 48, .receipts = 48, .released = 48, .completed = 48
	};
	f->bank = (struct tx2_lif_bank){
		.phase = TX2_LIF_BANK_READY, .completed = 1, .target_epoch = 91,
		.platform = { 3, 18, 128, 1, 1, 16, 15 }
	};
	f->gets = 12;
	f->admin.up = selected;
	for (unsigned i = 0; i < 12; i++) {
		struct tx2_lif_evidence *p = &f->bank.ports[i];

		f->inventory.ports[i] = (struct tx2_port_attrs){
			.tag = tags[i], .fields = 4, .type = i < 8 ? 0 : 3,
			.mac = { 2, 0, 0, 0, 0, i + 1 },
			.autoneg = i < 8, .speed = i < 8 ? 0 : 10000, .duplex = i >= 8
		};
		f->live[i] = f->inventory.ports[i];
		f->admin.generation[i] = 100 + i;
		f->order[i] = i;
		if (selected & (1U << i))
			f->order[f->gets++] = i;
		if (!(measured & (1U << i)))
			continue;
		*p = (struct tx2_lif_evidence){
			.target_epoch = 91, .jack = i + 1, .tag = tags[i], .up_after = 1U << i,
			.exclusive_first_writer = 1, .fresh_target = 1, .isolated_link = 1, .unique_mac = 1
		};
		memcpy(p->mac, f->inventory.ports[i].mac, 6);
		f->bank.acked |= 1U << i;
		f->bank.completed += 4;
	}
	/* A scan must follow physical jack order regardless of measurement order. */
	for (unsigned i = 12; i > 0; i--)
		if (measured & (1U << (i - 1)))
			f->measured.ports[f->measured.count++] =
			    (struct tx2_frame_port){ .jack = i, .tag = tags[i - 1] };
	f->now = 2000;
	f->duration = 1000;
}

static void
start(struct fixture *f, unsigned selected, bool exclusive)
{
	profile(f, selected | 1, selected, exclusive);
	assert(!tx2_links_begin(&f->s, &f->t, f->now, f->now + 240000000));
	assert(!f->s.up && !f->s.calls && f->s.gets == f->gets && f->s.next_us == f->now);
	assert(f->s.budget_us == 1000000 + (f->gets - 13) * 50000);
	assert(f->s.limit == 240 * f->gets && f->s.phase == TX2_LINKS_WAIT);
}

static void
peer_link(struct fixture *f, unsigned jack, unsigned speed)
{
	struct tx2_port_attrs *p = &f->live[jack - 1];

	p->state = p->duplex = speed != 0;
	p->speed = speed;
}

static unsigned
speed(const struct fixture *f, unsigned jack)
{
	return (tx2_links_speed(&f->s, jack, &f->admin, f->now));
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
		*word = f->phase == HELD ? f->length : 0;
		break;
	default:
		assert(f->phase == HELD && off >= TX2_GET_REPLY && !(off & 3));
		assert(off - TX2_GET_REPLY < f->length && off - TX2_GET_REPLY < sizeof(f->reply));
		if (f->fault == READ)
			return (EIO);
		*word = f->reply[(off - TX2_GET_REPLY) / 4];
	}
	return (0);
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct fixture *f = arg;
	unsigned n = f->sent % f->gets, i = f->order[n];
	const struct tx2_port_attrs *p = &f->live[i];
	uint32_t command[8];

	assert(f->phase == IDLE && f->sent == f->released && f->s.sample.completed == n);
	assert(tag == tags[i] && attr == (n < 12 ? 0 : 0x55));
	if (f->fault == STALE_SEND) {
		f->bank.ports[0].target_epoch++;
		assert(!tx2_links_request(&f->s, tag, attr));
		return (EIO);
	}
	assert(tx2_links_request(&f->s, tag, attr));
	assert(!tx2_links_request(&f->s, tags[(i + 1) % 12], attr));
	assert(!tx2_links_request(&f->s, tag, attr ^ 0x55));
	assert(!tx2_links_request(&f->s, tag, TX2_GET_MAC));
	assert(!tx2_get_request(tag, attr, command));
	assert(command[0] == 4 && command[1] == attr && command[2] == tag);
	for (unsigned j = 3; j < 8; j++)
		assert(!command[j]);
	f->sent++;
	f->phase = POSTED;
	f->reply[0] = f->fault == BAD_ACK ? 0x15 : 0x14;
	f->reply[1] = f->fault == REFUSED;
	f->length = n < 12 ? 12 : 20;
	if (f->fault == SHORT)
		f->length -= 3;
	f->reply[2] = n < 12 ? p->state : p->autoneg;
	f->reply[3] = p->speed;
	f->reply[4] = p->duplex;
	return (f->fault == SEND ? EIO : 0);
}

static int
wait_for(void *arg, uint32_t expected)
{
	struct fixture *f = arg;

	if (expected == 1) {
		assert(f->phase == POSTED);
		if (f->fault == WAIT || f->fault == FALSE_RETRY)
			return (f->fault == WAIT ? ETIMEDOUT : EAGAIN);
		f->phase = HELD;
		return (0);
	}
	assert(!expected && f->phase == ACKED);
	if (f->fault == RELEASE)
		return (ETIMEDOUT);
	f->phase = IDLE;
	f->released++;
	if (f->fault == REPLACED)
		f->t.session++;
	if (f->fault == STOP)
		tx2_links_stop(&f->s);
	if (f->fault == ADMIN_CHANGE)
		f->admin.generation[0]++;
	if (f->fault == REGRESSION)
		f->now--;
	else
		f->now += f->fault == SLOW ? 50001 : f->duration;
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
step(struct fixture *f)
{
	unsigned before = f->sent;
	int error;

	error = tx2_links_step(&f->s, &f->t, f->s.token, &f->admin, &ops, clock_us, f);
	assert(f->sent == before || f->sent == before + 1);
	assert(!tx2_links_request(&f->s, tags[0], TX2_GET_STATE));
	return (error);
}

static void
scan(struct fixture *f)
{
	unsigned before = f->sent;

	f->now = f->s.next_us;
	for (unsigned i = 0; i < f->gets - 1; i++)
		assert(step(f) == EINPROGRESS && !f->s.sample.valid);
	assert(!step(f) && f->s.sample.valid && f->s.sample.completed == f->gets);
	assert(f->sent == before + f->gets && f->released == f->sent && f->receipts == f->sent);
	assert(f->s.calls == f->sent && f->s.sample.length[2] == 12 && f->s.sample.length[3] == 20);
}

static void
all_jacks(void)
{
	static const unsigned rates[] = { 10, 100, 1000, 1000, 2500, 1000, 100, 10, 10000, 1000, 10000, 1000 };
	struct fixture f;

	start(&f, ALL, false);
	for (unsigned j = 1; j <= 12; j++) {
		assert(!speed(&f, j));
		peer_link(&f, j, rates[j - 1]);
	}
	f.live[9].autoneg = 1;
	for (unsigned i = 0; i < 23; i++)
		assert(step(&f) == EINPROGRESS && !f.s.up && !speed(&f, 1));
	assert(!step(&f) && f.s.up == ALL && f.s.scans == 1 && f.sent == 24);
	assert(!speed(&f, 0) && !speed(&f, 13));
	for (unsigned j = 1; j <= 12; j++) {
		assert(speed(&f, j) == rates[j - 1]);
		assert(f.s.sample.ports[j - 1].fields == 2);
	}
	/* A nominal 10G indication in an empty cage cannot assert carrier. */
	memcpy(f.live, f.inventory.ports, sizeof(f.live));
	f.live[4].speed = UINT32_MAX;
	f.live[4].duplex = 0xff;
	scan(&f);
	assert(!f.s.up && !speed(&f, 5) && !speed(&f, 9));
	start(&f, (1U << 4) | (1U << 9), false);
	peer_link(&f, 5, 2500);
	peer_link(&f, 10, 10000);
	scan(&f);
	assert(!speed(&f, 1) && speed(&f, 5) == 2500 && speed(&f, 10) == 10000);
	assert(f.s.sample.ports[0].fields == 1 && f.sent == 14);
	peer_link(&f, 5, 1000);
	f.now = f.s.next_us;
	for (unsigned i = 0; i < 12; i++)
		assert(step(&f) == EINPROGRESS && speed(&f, 5) == 2500);
	assert(step(&f) == EINPROGRESS && !speed(&f, 5) && speed(&f, 10) == 10000);
	assert(!step(&f) && speed(&f, 5) == 1000 && speed(&f, 10) == 10000);
	peer_link(&f, 5, 0);
	f.now = f.s.next_us;
	for (unsigned i = 0; i < 5; i++)
		assert(step(&f) == EINPROGRESS && speed(&f, 5) == (i == 4 ? 0 : 1000));
	assert(speed(&f, 10) == 10000);
}

static void
selections(void)
{
	struct fixture f;

	/* Cover every nonempty ordered subset, including masks that skip
	 * Port1 while still requiring its proof in the measured bank.
	 */
	for (unsigned mask = 1; mask <= ALL; mask++) {
		start(&f, mask, false);
		for (unsigned i = 0; i < 12; i++)
			if (mask & (1U << i))
				peer_link(&f, i + 1, i < 8 ? 1000 : 10000);
		scan(&f);
		assert(f.s.up == mask);
		for (unsigned i = 0; i < 12; i++)
			assert(f.s.sample.ports[i].fields == 1U + !!(mask & (1U << i)));
	}
}

static void
retained_settings(void)
{
	struct fixture f;

	/* Model Port1 after unplug. Its last negotiated 1G/full settings
	 * persist, including autoneg, although the STATE reply is down.
	 */
	for (unsigned exclusive = 0; exclusive <= 1; exclusive++) {
		start(&f, 3, exclusive);
		peer_link(&f, 1, 1000);
		scan(&f);
		assert(speed(&f, 1) == 1000 && !speed(&f, 2));
		f.live[0].state = 0;
		peer_link(&f, 2, 1000);
		f.now = f.s.next_us;
		for (unsigned i = 0; i < 13; i++)
			assert(step(&f) == EINPROGRESS && !f.s.up && !speed(&f, 1) && !speed(&f, 2));
		assert(!step(&f) && f.s.up == 2 && f.s.scans == 2 && !f.s.discarded);
		assert(!speed(&f, 1) && !f.s.speed[0] && speed(&f, 2) == 1000);
		assert(!f.s.sample.ports[0].state && f.s.sample.ports[0].speed == 1000 &&
		    f.s.sample.ports[0].autoneg == 1 && f.s.sample.ports[0].duplex == 1);
		f.live[1].state = 0;
		scan(&f);
		assert(!f.s.up && !speed(&f, 1) && !speed(&f, 2) && !f.s.discarded);
		f.live[0].state = 1;
		scan(&f);
		assert(speed(&f, 1) == 1000 && !speed(&f, 2) && !f.s.discarded);
	}
}

static void
cable(void)
{
	struct fixture f;

	start(&f, 3, true);
	peer_link(&f, 1, 1000);
	scan(&f);
	assert(f.s.up == 1 && speed(&f, 1) == 1000);
	f.now = f.s.next_us;
	assert(step(&f) == EINPROGRESS && f.s.up == 1);
	/* Port1 was read before, Port2 after the same cable move. */
	peer_link(&f, 1, 0);
	peer_link(&f, 2, 1000);
	for (unsigned i = 1; i < 13; i++)
		assert(step(&f) == EINPROGRESS && !f.s.up);
	assert(step(&f) == EAGAIN && f.s.discarded == 1 && !f.s.sample.valid);
	assert(f.sent == 28 && f.s.scans == 1 && !f.s.up);
	scan(&f);
	assert(f.s.up == 2 && !speed(&f, 1) && speed(&f, 2) == 1000);
	/* A new carrier seen before the old jack is read revokes the old one immediately. */
	peer_link(&f, 1, 100);
	peer_link(&f, 2, 0);
	f.now = f.s.next_us;
	for (unsigned i = 0; i < 13; i++)
		assert(step(&f) == EINPROGRESS && !f.s.up);
	assert(!step(&f) && f.s.up == 1 && speed(&f, 1) == 100);
	/* Move after reading both STATEs. The settings alone are inconclusive. */
	f.now = f.s.next_us;
	for (unsigned i = 0; i < 12; i++)
		assert(step(&f) == EINPROGRESS && f.s.up == 1);
	peer_link(&f, 1, 0);
	peer_link(&f, 2, 1000);
	assert(step(&f) == EINPROGRESS && !f.s.up);
	assert(step(&f) == EAGAIN && f.s.discarded == 2 && !f.s.sample.valid);
	scan(&f);
	assert(f.s.up == 2 && speed(&f, 2) == 1000);
	/* Persistent ambiguity never grants either port. */
	peer_link(&f, 1, 1000);
	for (unsigned n = 0; n < 3; n++) {
		f.now = f.s.next_us;
		for (unsigned i = 0; i < 13; i++)
			assert(step(&f) == EINPROGRESS && !f.s.up);
		assert(step(&f) == EAGAIN && !f.s.up && f.s.discarded == n + 3);
	}
	peer_link(&f, 2, 0);
	scan(&f);
	assert(f.s.up == 1 && speed(&f, 1) == 1000);
	/* Any link outside the selection is terminal, even if measured. */
	profile(&f, 3, 2, true);
	assert(!tx2_links_begin(&f.s, &f.t, f.now, f.now + 4000000));
	peer_link(&f, 1, 1000);
	assert(step(&f) == EPERM && !f.s.up && f.sent == 1);
	assert(step(&f) == EPERM && f.sent == 1);
}

static void
admin_changes(void)
{
	struct fixture f;

	start(&f, 3, false);
	peer_link(&f, 1, 1000);
	peer_link(&f, 2, 100);
	scan(&f);
	assert(f.s.up == 3);
	f.admin.up = 2;
	assert(!speed(&f, 1) && step(&f) == EAGAIN && f.s.up == 2);
	f.admin.up = 3;
	assert(step(&f) == EAGAIN && !speed(&f, 1) && speed(&f, 2) == 100);
	scan(&f);
	for (unsigned i = 0; i < f.gets; i++) {
		f.now = f.s.next_us;
		f.fault = NONE;
		for (unsigned j = 0; j < f.gets; j++) {
			/* Simulate an admin down/up pair during a GET. */
			f.fault = j == i ? ADMIN_CHANGE : NONE;
			assert(step(&f) == (j == f.gets - 1 ? 0 : EINPROGRESS));
			assert(speed(&f, 1) == (j < i ? 1000 : 0));
			assert(speed(&f, 2) == 100);
		}
		f.fault = NONE;
		scan(&f);
		assert(speed(&f, 1) == 1000 && speed(&f, 2) == 100);
	}
	f.admin.generation[1]++;
	assert(!speed(&f, 2) && speed(&f, 1) == 1000);
	assert(step(&f) == EAGAIN && !speed(&f, 2));
	scan(&f);
	assert(speed(&f, 2) == 100);
	f.admin.up = 0;
	scan(&f);
	assert(!f.s.up);
	f.admin.up = 4;
	assert(step(&f) == EPERM && !f.s.up);
}

static void
identity(void)
{
	struct fixture f;
	struct tx2_attr_ops copy = ops;

	assert(tx2_links_begin(NULL, NULL, 0, 1) == EINVAL);
	assert(tx2_links_step(NULL, NULL, 0, NULL, NULL, NULL, NULL) == EINVAL);
	assert(!tx2_links_request(NULL, 0, 0) && !tx2_links_speed(NULL, 1, NULL, 1));
	for (unsigned i = 0; i < 12; i++) {
		profile(&f, 3, 1, false);
		switch (i) {
		case 0: f.t.selected = 0; break;
		case 1: f.t.selected = 4; break;
		case 2: f.t.selected = 1U << 12; break;
		case 3: f.t.epoch++; break;
		case 4: f.t.session = 0; break;
		case 5: f.measured.ports[0].tag++; break;
		case 6: f.measured.count = 13; break;
		case 7: f.bank.acked ^= 1; break;
		case 8: f.bank.ports[1].fresh_target = 0; break;
		case 9: f.inventory.ports[0].mac[4]++; break;
		case 10: f.list.mux_count++; break;
		case 11: f.bank.completed--; break;
		}
		assert(tx2_links_begin(&f.s, &f.t, 0, 10000000) == EPERM);
		assert(step(&f) == EPERM && !f.sent && !f.s.up);
	}
	for (unsigned i = 0; i < 9; i++) {
		start(&f, 3, false);
		peer_link(&f, 1, 1000);
		scan(&f);
		switch (i) {
		case 0: f.t.selected = 1; break;
		case 1: f.t.exclusive = true; break;
		case 2: f.t.session++; break;
		case 3: f.t.bank = NULL; break;
		case 4: f.bank.ports[1].target_epoch++; break;
		case 5: f.measured.ports[1].jack++; break;
		case 6: f.inventory.ports[11].mac[4]++; break;
		case 7: f.bank.platform.num_workers--; break;
		case 8: f.bank.ports[1].mac[4]++; f.inventory.ports[1].mac[4]++; break;
		}
		if (i >= 4)
			assert(!speed(&f, 1));
		assert(step(&f) == EPERM && !f.s.up && f.sent == 14);
	}
	start(&f, 1, true);
	assert(step(&f) == EINPROGRESS);
	assert(tx2_links_step(&f.s, &f.t, 1, &f.admin, &ops, clock_us, &f) == ESTALE);
	assert(step(&f) == ESTALE && f.sent == 1);
	start(&f, 1, true);
	assert(step(&f) == EINPROGRESS);
	assert(tx2_links_step(&f.s, &f.t, f.s.token, &f.admin, &copy, clock_us, &f) == EPERM);
	assert(step(&f) == EPERM && f.sent == 1);
	start(&f, 1, true);
	assert(tx2_links_begin(&f.s, &f.t, 0, 240000000) == EALREADY);
	assert(step(&f) == EALREADY && !f.sent);
	start(&f, 1, true);
	peer_link(&f, 1, 1000);
	scan(&f);
	/* A partial reset must not carry a previous observation into a new session. */
	f.s.phase = TX2_LINKS_UNUSED;
	f.s.token = 0;
	f.t.session++;
	assert(tx2_links_begin(&f.s, &f.t, f.now, f.now + 240000000) == EALREADY);
	assert(!speed(&f, 1) && step(&f) == EALREADY && f.sent == 13);
}

static void
errors(void)
{
	struct fixture f;

	for (unsigned n = 0; n < 24; n++) {
		for (enum fault fault = CHECK; fault <= STOP; fault++) {
			unsigned before;
			int error;

			start(&f, ALL, false);
			peer_link(&f, 1, 1000);
			scan(&f);
			f.now = f.s.next_us;
			for (unsigned i = 0; i < n; i++)
				assert(step(&f) == EINPROGRESS && f.s.up);
			f.fault = fault;
			error = step(&f);
			before = f.sent;
			assert(error && error != EAGAIN && error != EINPROGRESS && !f.s.up);
			assert(f.s.phase == (fault == STOP ? TX2_LINKS_STOPPED : TX2_LINKS_FAILED));
			if (fault == SHORT || fault == BAD_ACK || fault == REFUSED || fault == READ)
				assert(f.sent == f.released && f.phase == IDLE);
			if (fault == RELEASE || fault == WAIT || fault == SLOW || fault == REGRESSION)
				assert(error == ETIMEDOUT);
			if (fault == STOP)
				assert(error == ECANCELED);
			if (fault == STALE_SEND)
				assert(error == EIO && f.sent == 24 + n && f.phase == IDLE);
			assert(step(&f) == error && !speed(&f, 1) && before == f.sent);
			tx2_links_stop(&f.s);
			assert(step(&f) == error && before == f.sent);
		}
	}
	for (unsigned i = 0; i < 6; i++) {
		start(&f, 1, true);
		peer_link(&f, 1, 1000);
		switch (i) {
		case 0: f.live[0].state = 2; break;
		case 1: f.live[0].autoneg = 0; break;
		case 2: f.live[0].speed = 2500; break;
		case 3: f.live[0].duplex = 0; break;
		case 4: f.live[0].speed = 0; break;
		case 5: f.live[0].speed = 10000; break;
		}
		if (i)
			for (unsigned j = 0; j < 12; j++)
				assert(step(&f) == EINPROGRESS);
		assert(step(&f) == EPROTO && !f.s.up);
	}
	/* No result may be published after damage to an earlier reply.
	 * Both states of an SFP+ cage can legitimately report 10G/full.
	 */
	for (unsigned i = 0; i < 5; i++) {
		start(&f, 3U << 8, false);
		peer_link(&f, 9, 10000);
		for (unsigned j = 0; j < 13; j++)
			assert(step(&f) == EINPROGRESS);
		switch (i) {
		case 0: f.s.sample.ports[8].state = 0; break;
		case 1: f.s.sample.ports[8].duplex = 0; break;
		case 2: f.s.sample.ports[8].tag++; break;
		case 3: f.s.sample.ports[8].fields--; break;
		case 4: f.s.sample.ports[0].fields++; break;
		}
		assert(step(&f) == EPROTO && !f.s.up && !f.s.sample.valid);
	}
}

static void
budgets(void)
{
	struct fixture f;

	start(&f, ALL, false);
	peer_link(&f, 12, 10000);
	f.duration = 0;
	for (unsigned i = 0; i < 239; i++)
		scan(&f);
	assert(f.s.calls == 239 * 24 && speed(&f, 12) == 10000);
	f.now = f.s.next_us;
	assert(step(&f) == EAGAIN && f.s.next_us == f.s.until_us);
	f.now = f.s.until_us;
	assert(step(&f) == ETIMEDOUT && !f.s.up);
	start(&f, ALL, false);
	f.duration = 50000;
	peer_link(&f, 1, 1000);
	scan(&f);
	assert(f.now == 1202000);
	assert(tx2_links_speed(&f.s, 1, &f.admin, f.s.confirmed_us + 2549999) == 1000);
	assert(!tx2_links_speed(&f.s, 1, &f.admin, f.s.confirmed_us + 2550000));
	f.now = f.s.next_us;
	assert(step(&f) == EINPROGRESS);
	f.now += 1450001;
	assert(step(&f) == ETIMEDOUT && f.sent == 25 && !f.s.up);
	profile(&f, 3, 3, true);
	assert(tx2_links_begin(&f.s, &f.t, 0, 1049999) == EINVAL);
	profile(&f, 3, 3, true);
	f.now = UINT64_MAX - 1100000;
	assert(!tx2_links_begin(&f.s, &f.t, f.now, UINT64_MAX));
	scan(&f);
	f.now = f.s.next_us;
	assert(step(&f) == EAGAIN && f.s.next_us == UINT64_MAX);
	for (unsigned n = 0; n <= 14; n++) {
		start(&f, 3, false);
		peer_link(&f, 2, 1000);
		scan(&f);
		assert(f.s.up == 2);
		f.now = f.s.next_us;
		for (unsigned i = 0; i < n; i++)
			assert(step(&f) == (i == 13 ? 0 : EINPROGRESS));
		tx2_links_stop(&f.s);
		assert(step(&f) == ECANCELED && !speed(&f, 2) && !f.s.up && f.sent == 14 + n);
	}
}

int
main(void)
{
	all_jacks();
	selections();
	retained_settings();
	cable();
	admin_changes();
	identity();
	errors();
	budgets();
	return (0);
}
