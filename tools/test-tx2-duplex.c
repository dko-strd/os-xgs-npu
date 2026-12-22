/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 snapshots, ARP requests and a simulated stack reply.
 * No NIC, kernel, DMA, clock or network access.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_duplex.h"

struct fixture {
	struct tx2_rings rings;
	struct tx2_rpc rpc;
	struct tx2_nwa_init list;
	struct tx2_run rx;
	struct tx2_send_evidence e;
	struct tx2_duplex d;
	struct tx2_duplex_sample s;
	uint8_t buf[1602], reply[60];
};

static void
init(struct fixture *f)
{
	static const uint8_t head[] = {
		[7] = 134, [14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4
	};
	static const uint8_t request[42] = {
		255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 2, 8, 6,
		0, 1, 8, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
		0, 0, 0, 0, 0, 0, 192, 0, 2, 1
	};
	static const uint8_t reply[42] = {
		2, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 8, 6,
		0, 1, 8, 0, 6, 4, 0, 2, 2, 0, 0, 0, 0, 1, 192, 0, 2, 1,
		2, 0, 0, 0, 0, 2, 192, 0, 2, 2
	};

	memset(f, 0, sizeof(*f));
	f->rings.phase = TX2_RINGS_PROGRAMMED;
	f->rings.iovas.iq = 0x100000;
	f->rx.attempted = f->rx.master_attempted = true;
	f->rx.stores = 48;
	f->rx.resets = f->rx.enabling = f->rx.enabled = f->rx.credited = 16;
	for (unsigned i = 0; i < 16; i++) {
		f->rx.dbell[i] = 4096;
		f->rings.iovas.oq[i] = 0x200000 + 65536 * i;
	}
	f->list.count = 12;
	f->list.mux_count = 1;
	for (unsigned i = 0; i < 12; i++) {
		f->list.ports[i].tag = tx2_ports_hypothesis[11 - i];
		f->list.ports[i].flags = 1;
	}
	f->rpc = (struct tx2_rpc){
		.phase = TX2_RPC_FINISHED, .completed = 5, .cmd = 5, .iface = 4, .iova = 0x5000,
		.platform = { 3, 18, 128, 1, 1, 16, 15 },
		.entry = { .mac = { 2, 0, 0, 0, 0, 1 }, .flags = 10, .mtu = 1500 },
		.plan = {
			.phase = TX2_LIF_ACKED,
			.port = {
				.target_epoch = 9, .jack = 1, .tag = 0x8446, .up_after = 1,
				.mac = { 2, 0, 0, 0, 0, 1 }, .fresh_target = 1,
				.exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
			}
		}
	};
	f->e = (struct tx2_send_evidence){
		.rings = &f->rings, .rpc = &f->rpc, .target_epoch = 9, .iova = 0x12345000,
		.page_len = 4096, .read_only_confirmed = 1, .isolated = 1, .peer_mac = { 2, 0, 0, 0, 0, 2 },
		.local_ip = { 192, 0, 2, 1 }, .peer_ip = { 192, 0, 2, 2 }
	};
	f->s = (struct tx2_duplex_sample){
		.now_us = 100000, .guarded = 1, .pkt_cnt = 0x404006, .epvf = 0x800,
		.in = { .control = 0x17000002, .base = 0x100000, .size = 2048 }
	};
	memcpy(f->buf, head, sizeof(head));
	memcpy(f->buf + 82, request, 42);
	memset(f->buf + 124, 0xa5, 18);
	memcpy(f->reply, reply, 42);
}

static int
begin(struct fixture *f)
{
	return (tx2_duplex_begin(&f->d, &f->rx, &f->list, &f->e, f->s.now_us));
}

static void
terminal(struct fixture *f)
{
	assert(f->d.complete || f->d.error);
	assert(f->d.action.op == TX2_DUPLEX_NONE);
	assert(begin(f) == EALREADY);
	assert(tx2_duplex_poll(&f->d, &f->s) == EALREADY);
	assert(tx2_duplex_result(&f->d, 0) == EALREADY);
	assert(tx2_duplex_ingress(&f->d, 0, 0, f->buf, 142, 1) == EALREADY);
	assert(tx2_duplex_reply(&f->d, f->reply, 60, 1) == EALREADY);
}

static void
arrive(struct fixture *f, unsigned q, unsigned usec)
{
	f->s.now_us += usec;
	f->s.out[q]++;
	assert(tx2_duplex_poll(&f->d, &f->s) == EINPROGRESS);
}

static int
ingress(struct fixture *f, unsigned q)
{
	return (tx2_duplex_ingress(&f->d, q, f->d.consumed[q], f->buf, sizeof(f->buf), 1));
}

static void
bind_peer(struct fixture *f, unsigned q)
{
	init(f);
	assert(begin(f) == 0);
	for (unsigned i = 0; i < 3; i++) {
		arrive(f, q, 1000000);
		assert(f->d.binding.count == 0 && !f->d.prepared);
		assert(ingress(f, q) == (i == 2 ? 0 : EINPROGRESS));
		assert(f->d.measurements == i + 1);
	}
	assert(f->d.binding.count == 1 && f->d.binding.ports[0].jack == 1 &&
	    f->d.binding.ports[0].tag == 0x8446 && f->d.consumed[q] == 3);
}

static void
prepare(struct fixture *f, unsigned q)
{
	bind_peer(f, q);
	assert(tx2_duplex_reply(&f->d, f->reply, q & 1 ? 42 : 60, 1) == 0);
	assert(tx2_duplex_reply(&f->d, f->reply, 60, 1) == EALREADY);
	assert(f->d.prepared && !memcmp(f->d.send.payload + 66, f->reply, 60));
	assert(f->d.send.instruction[0] == 0 && f->d.send.instruction[1] == 0x50);
	assert(f->d.send.instruction[2] == 0x34 && f->d.send.instruction[3] == 0x12);
	assert(tx2_duplex_poll(&f->d, &f->s) == EINPROGRESS && f->d.action.op == TX2_DUPLEX_NONE);
	f->s.synced = 1;
}

static void
next(struct fixture *f, enum tx2_duplex_op op)
{
	static const unsigned reg[] = { 0, 0x10040, 0x10010, 0x10040, 0x10010 };
	static const unsigned width[] = { 0, 8, 8, 4, 8 };
	static const uint64_t value[] = { 0, 0xffffffff, 1, 1, 0 };

	f->s.now_us += 1000;
	assert(tx2_duplex_poll(&f->d, &f->s) == EINPROGRESS);
	assert(f->d.action.op == op && f->d.action.reg == reg[op]);
	assert(f->d.action.width == width[op] && f->d.action.value == value[op]);
	assert(tx2_duplex_action_valid(&f->d) == (op != TX2_DUPLEX_NONE));
}

static void
commit_action(struct fixture *f, enum tx2_duplex_op op)
{
	next(f, op);
	assert(tx2_duplex_result(&f->d, 0) == 0);
	assert(f->d.action.op == TX2_DUPLEX_NONE);
	if (op == TX2_DUPLEX_ENABLE)
		f->s.in.enable = 1;
	if (op == TX2_DUPLEX_DISABLE)
		f->s.in.enable = 0;
}

static void
posted(struct fixture *f, unsigned q)
{
	prepare(f, q);
	commit_action(f, TX2_DUPLEX_RESET);
	commit_action(f, TX2_DUPLEX_ENABLE);
	commit_action(f, TX2_DUPLEX_POST);
	assert(f->d.iq_possible && f->d.posted && !f->d.fetched);
}

static void
test_service(void)
{
	struct fixture f;

	for (unsigned q = 0; q < 16; q++) {
		posted(&f, q);
		f.s.in.control = 0x07000002;
		f.s.in.dbell = 1;
		next(&f, TX2_DUPLEX_NONE);
		/* Another RX packet during the IQ fetch cannot grant a second post. */
		arrive(&f, q, 1000);
		assert(ingress(&f, q) == EINPROGRESS && f.d.consumed[q] == 4);
		assert(tx2_duplex_reply(&f.d, f.reply, 60, 1) == EALREADY);
		if (q & 1)
			f.s.pkt_cnt = 0x404007;
		else
			f.s.in.counts = (7ULL << 32) | 1;
		next(&f, TX2_DUPLEX_NONE);
		f.s.in.counts = (8ULL << 32) | 1;
		f.s.pkt_cnt = 0x404007;
		next(&f, TX2_DUPLEX_NONE);
		assert(f.d.fetched);
		f.s.in.dbell = 64ULL << 32;
		commit_action(&f, TX2_DUPLEX_DISABLE);
		next(&f, TX2_DUPLEX_NONE);
		f.s.in.control |= 1U << 28;
		f.s.in.counts = (11ULL << 32) | 1;
		assert(tx2_duplex_poll(&f.d, &f.s) == 0);
		assert(f.d.complete && f.d.fetched && !f.d.iq_possible && !f.d.error);
		assert(!f.rx.master_off && !f.rx.stopped && !f.rx.complete);
		terminal(&f);
	}
}

static void
test_binding(void)
{
	struct fixture f;

	init(&f);
	assert(begin(&f) == 0);
	f.s.out[0] = 2;
	f.s.out[3] = 1;
	assert(tx2_duplex_poll(&f.d, &f.s) == EINPROGRESS);
	f.buf[7] = 0;
	assert(ingress(&f, 0) == EAGAIN && !f.d.consumed[0]);
	f.buf[7] = 134;
	assert(ingress(&f, 0) == EINPROGRESS && f.d.measurements == 1);
	f.s.now_us += 100000;
	assert(tx2_duplex_poll(&f.d, &f.s) == EINPROGRESS);
	assert(ingress(&f, 0) == EINPROGRESS && ingress(&f, 3) == EINPROGRESS);
	assert(f.d.measurements == 1 && !f.d.binding.count);
	arrive(&f, 5, 100000);
	assert(ingress(&f, 5) == EINPROGRESS && f.d.measurements == 2);
	arrive(&f, 6, 1000);
	f.s.now_us += 100000;
	assert(tx2_duplex_poll(&f.d, &f.s) == EINPROGRESS);
	assert(ingress(&f, 6) == EINPROGRESS && f.d.measurements == 2);
	arrive(&f, 7, 100000);
	f.buf[95] = 0;
	assert(ingress(&f, 7) == EINPROGRESS && f.d.measurements == 2);
	f.buf[95] = 6;
	arrive(&f, 15, 100000);
	assert(ingress(&f, 15) == 0 && f.d.measurements == 3 && f.d.binding.count == 1);
	arrive(&f, 8, 100000);
	assert(ingress(&f, 8) == 0 && f.d.measurements == 3);
}

static void
test_reject(void)
{
	static const unsigned mutate[] = { 7, 14, 16, 17, 18, 34, 88, 103, 113, 123 };
	struct fixture f;

	for (unsigned i = 0; i < sizeof(mutate) / sizeof(mutate[0]); i++) {
		init(&f);
		assert(begin(&f) == 0);
		arrive(&f, 0, 1000);
		f.buf[mutate[i]] ^= 1;
		assert(ingress(&f, 0) == EPROTO && !f.d.binding.count);
		terminal(&f);
	}
	init(&f);
	assert(begin(&f) == 0);
	arrive(&f, 0, 1000);
	assert(tx2_duplex_ingress(&f.d, 0, 0, f.buf, 142, 0) == EPROTO);
	terminal(&f);
	init(&f);
	assert(begin(&f) == 0);
	arrive(&f, 0, 1000);
	assert(ingress(&f, 0) == EINPROGRESS);
	assert(tx2_duplex_ingress(&f.d, 0, 0, f.buf, 142, 1) == EPROTO);
	terminal(&f);
	init(&f);
	assert(begin(&f) == 0);
	assert(tx2_duplex_reply(&f.d, f.reply, 60, 1) == EPERM);
	terminal(&f);
	bind_peer(&f, 0);
	assert(tx2_duplex_reply(&f.d, f.reply, 60, 0) == EPERM);
	terminal(&f);
	bind_peer(&f, 0);
	f.reply[59] = 1;
	assert(tx2_duplex_reply(&f.d, f.reply, 60, 1) != 0 && !f.d.prepared);
	terminal(&f);
	prepare(&f, 0);
	f.d.send.instruction[1] ^= 1;
	assert(tx2_duplex_poll(&f.d, &f.s) == EPERM);
	terminal(&f);
}

static void
test_errors(void)
{
	struct fixture f;

	for (unsigned i = TX2_DUPLEX_RESET; i <= TX2_DUPLEX_DISABLE; i++) {
		prepare(&f, 0);
		for (unsigned j = TX2_DUPLEX_RESET; j < i; j++)
			commit_action(&f, (enum tx2_duplex_op)j);
		if (i == TX2_DUPLEX_DISABLE) {
			f.s.pkt_cnt++;
			f.s.in.counts++;
		}
		next(&f, (enum tx2_duplex_op)i);
		f.d.action.reg += 0x20000;
		assert(!tx2_duplex_action_valid(&f.d));
		f.d.action.reg -= 0x20000;
		f.d.action.width ^= 12;
		assert(!tx2_duplex_action_valid(&f.d));
		f.d.action.width ^= 12;
		f.d.action.value ^= 1;
		assert(!tx2_duplex_action_valid(&f.d));
		f.d.action.value ^= 1;
		assert(tx2_duplex_result(&f.d, ETIMEDOUT) == ETIMEDOUT);
		assert(f.d.posted == (i >= TX2_DUPLEX_POST));
		assert(f.d.iq_possible == (i >= TX2_DUPLEX_ENABLE));
		terminal(&f);
	}
	prepare(&f, 0);
	next(&f, TX2_DUPLEX_RESET);
	f.d.action.value = 1;
	assert(tx2_duplex_result(&f.d, 0) == EPROTO);
	terminal(&f);
	prepare(&f, 0);
	next(&f, TX2_DUPLEX_RESET);
	assert(tx2_duplex_poll(&f.d, &f.s) == EIO);
	terminal(&f);
	prepare(&f, 0);
	commit_action(&f, TX2_DUPLEX_RESET);
	f.s.synced = 0;
	assert(tx2_duplex_poll(&f.d, &f.s) == EPERM);
	terminal(&f);
	prepare(&f, 0);
	commit_action(&f, TX2_DUPLEX_RESET);
	commit_action(&f, TX2_DUPLEX_ENABLE);
	f.s.in.enable = 0;
	assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO && !f.d.posted);
	terminal(&f);
	prepare(&f, 0);
	commit_action(&f, TX2_DUPLEX_RESET);
	commit_action(&f, TX2_DUPLEX_ENABLE);
	f.s.in.control &= ~(1ULL << 28);
	assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO && !f.d.posted);
	terminal(&f);
	posted(&f, 0);
	f.s.guarded = 0;
	assert(tx2_duplex_poll(&f.d, &f.s) == EIO && f.d.iq_possible);
	terminal(&f);
	posted(&f, 0);
	f.s.pkt_cnt++;
	next(&f, TX2_DUPLEX_NONE);
	f.s.pkt_cnt--;
	assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO);
	terminal(&f);
	posted(&f, 0);
	f.s.in.counts = 2;
	assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO);
	terminal(&f);
	posted(&f, 0);
	f.s.now_us += 1000000;
	assert(tx2_duplex_poll(&f.d, &f.s) == ETIMEDOUT && f.d.iq_possible);
	terminal(&f);
	posted(&f, 0);
	f.s.pkt_cnt++;
	f.s.in.counts++;
	commit_action(&f, TX2_DUPLEX_DISABLE);
	f.s.now_us += 10000;
	assert(tx2_duplex_poll(&f.d, &f.s) == ETIMEDOUT && f.d.iq_possible);
	terminal(&f);
}

static void
test_guards(void)
{
	struct fixture f;

	init(&f);
	f.rx.master_off = true;
	assert(begin(&f) == EINVAL);
	terminal(&f);
	init(&f);
	f.rx.credited = 15;
	assert(begin(&f) == EINVAL);
	terminal(&f);
	init(&f);
	f.e.binding = &f.d.binding;
	assert(begin(&f) == EPERM);
	terminal(&f);
	init(&f);
	assert(begin(&f) == 0);
	f.s.now_us += 10000000;
	assert(tx2_duplex_poll(&f.d, &f.s) == ETIMEDOUT);
	terminal(&f);
	init(&f);
	assert(begin(&f) == 0);
	f.s.now_us--;
	assert(tx2_duplex_poll(&f.d, &f.s) == EIO);
	terminal(&f);
	prepare(&f, 0);
	f.s.now_us = f.d.start_us + 9000000;
	assert(tx2_duplex_poll(&f.d, &f.s) == ETIMEDOUT);
	terminal(&f);
	for (unsigned i = 0; i < 16; i++) {
		init(&f);
		assert(begin(&f) == 0);
		f.s.out[i] = (5ULL << 32) | 4096;
		assert(tx2_duplex_poll(&f.d, &f.s) == EINPROGRESS);
		f.s.out[i]--;
		assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO);
		terminal(&f);
	}
	for (unsigned bit = 54; bit < 64; bit++) {
		posted(&f, 0);
		f.s.in.counts = (1ULL << bit) | 1;
		assert(tx2_duplex_poll(&f.d, &f.s) == EPROTO);
		terminal(&f);
	}
	for (unsigned i = 0; i < 14; i++) {
		uint64_t *bad[] = {
			&f.s.pkt_cnt, &f.s.epvf, &f.s.mailbox_ism, &f.s.in.control,
			&f.s.in.enable, &f.s.in.base, &f.s.in.size, &f.s.in.dbell,
			&f.s.in.counts, &f.s.in.levels, &f.s.in.ism, &f.s.in.moderation,
			&f.s.out[15], &f.rpc.plan.port.target_epoch
		};

		prepare(&f, 0);
		*bad[i] = UINT64_MAX;
		assert(tx2_duplex_poll(&f.d, &f.s) != EINPROGRESS);
		terminal(&f);
	}
}

int
main(void)
{
	test_service();
	test_binding();
	test_reject();
	test_errors();
	test_guards();
	return (0);
}
