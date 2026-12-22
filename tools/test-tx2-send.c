/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 ARP and IQ0 snapshots only. No device or DMA operations.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_send.h"

static const uint8_t request[60] = {
	255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 2, 8, 6,
	0, 1, 8, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
	0, 0, 0, 0, 0, 0, 192, 0, 2, 1
};
static const uint8_t reply[60] = {
	2, 0, 0, 0, 0, 2, 2, 0, 0, 0, 0, 1, 8, 6,
	0, 1, 8, 0, 6, 4, 0, 2, 2, 0, 0, 0, 0, 1, 192, 0, 2, 1,
	2, 0, 0, 0, 0, 2, 192, 0, 2, 2
};
static const uint8_t instruction[64] = {
	0, 0x50, 0x34, 0x12, 0, 0, 0, 0, 0x96, 0, 0, 0, 0xb0, 0x63, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0x12, 0x20
};

struct fixture {
	struct tx2_rings rings;
	struct tx2_rpc rpc;
	struct tx2_port_bindings binding;
	struct tx2_send_evidence e;
};

static void
setup(struct fixture *f)
{
	struct tx2_nwa_init list = { .count = 12, .mux_count = 1 };
	const struct tx2_port_measurement seen = { 1, 0x8446, 1 };

	memset(f, 0, sizeof(*f));
	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag = tx2_ports_hypothesis[i];
		list.ports[i].flags = 1;
	}
	assert(tx2_ports_bind(&list, &seen, 1, &f->binding) == TX2_PORTS_OK);
	f->rings.phase = TX2_RINGS_PROGRAMMED;
	f->rings.iovas.iq = 0x100000;
	for (unsigned i = 0; i < 16; i++)
		f->rings.iovas.oq[i] = 0x200000U + i * 0x10000U;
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
		.rings = &f->rings, .rpc = &f->rpc, .binding = &f->binding,
		.target_epoch = 9, .iova = 0x12345000, .page_len = 4096,
		.read_only_confirmed = 1, .isolated = 1, .stack_verified = 1,
		.peer_mac = { 2, 0, 0, 0, 0, 2 },
		.local_ip = { 192, 0, 2, 1 }, .peer_ip = { 192, 0, 2, 2 }
	};
}

static void
exchange(void)
{
	static const uint8_t prefix[66] = { 0x84, 0x46, 1 };
	struct fixture f;
	struct tx2_send s, padded;
	uint8_t frame[60], short_reply[42];

	setup(&f);
	assert(!tx2_send_validate_request(&f.e, request, 42));
	memcpy(short_reply, reply, sizeof(short_reply));
	assert(!tx2_send_prepare(&s, &f.e, short_reply, 42));
	memset(short_reply, 0xa5, sizeof(short_reply));
	assert(!memcmp(s.instruction, instruction, 64));
	assert(!memcmp(s.payload, prefix, 66));
	assert(!memcmp(s.payload + 66, reply, 60));
	assert(!tx2_send_prepare(&padded, &f.e, reply, 60));
	assert(!memcmp(&s, &padded, sizeof(s)));
	assert(!tx2_send_validate_reply(&s, &f.e, request, 42));
	memcpy(frame, request, 60);
	memset(frame + 42, 0xa5, 18);
	assert(!tx2_send_validate_reply(&s, &f.e, frame, 60));
	assert(!memcmp(s.payload + 66, reply, 60));
	f.e.stack_verified = 0;
	assert(!tx2_send_validate_request(&f.e, request, 60));
	assert(tx2_send_validate_reply(&s, &f.e, request, 60) == EPERM);
	assert(tx2_send_prepare(&padded, &f.e, reply, 60) == EPERM);
	f.e.stack_verified = 1;

	/* A local ARP request can be encoded but cannot stand in for a reply. */
	memcpy(frame, request, 60);
	frame[11] = frame[27] = frame[31] = 1;
	frame[41] = 2;
	assert(!tx2_send_prepare(&s, &f.e, frame, 60));
	assert(!memcmp(s.payload + 66, frame, 60));
	assert(tx2_send_validate_reply(&s, &f.e, request, 60) == EPROTO);
	frame[32] = 2;
	assert(tx2_send_prepare(&s, &f.e, frame, 60) == EINVAL);
}

static void
reject_frames(void)
{
	const struct tx2_send empty = { 0 };
	struct fixture f;
	struct tx2_send s, bad;
	uint8_t frame[60];

	setup(&f);
	assert(!tx2_send_prepare(&s, &f.e, reply, 60));
	assert(tx2_send_prepare(NULL, &f.e, reply, 60) == EINVAL);
	assert(tx2_send_prepare(&bad, NULL, reply, 60) == EPERM);
	assert(tx2_send_prepare(&bad, &f.e, NULL, 60) == EINVAL);
	assert(tx2_send_validate_request(NULL, request, 60) == EPERM);
	assert(tx2_send_validate_reply(&s, &f.e, NULL, 60) == EINVAL);
	assert(tx2_send_validate_reply(NULL, &f.e, request, 60) != 0);
	for (size_t n = 0; n < 128; n++) {
		if (n == 42 || n == 60)
			continue;
		assert(tx2_send_prepare(&bad, &f.e, reply, n) == EINVAL);
		assert(tx2_send_validate_reply(&s, &f.e, request, n) == EINVAL);
	}
	assert(tx2_send_prepare(&bad, &f.e, reply, SIZE_MAX) == EINVAL);
	assert(tx2_send_validate_request(&f.e, request, SIZE_MAX) == EINVAL);
	for (unsigned bit = 0; bit < 60 * 8; bit++) {
		memcpy(frame, reply, 60);
		frame[bit / 8] ^= (uint8_t)(1U << (bit % 8));
		bad = s;
		assert(tx2_send_prepare(&bad, &f.e, frame, 60) == EINVAL);
		assert(!memcmp(&bad, &empty, sizeof(bad)));
		memcpy(frame, request, 60);
		frame[bit / 8] ^= (uint8_t)(1U << (bit % 8));
		assert((tx2_send_validate_reply(&s, &f.e, frame, 60) == 0) == (bit >= 42 * 8));
	}
	/* Includes DPTR, IH3, IRH, reserved words, tag, metadata and padding. */
	for (size_t bit = 0; bit < sizeof(s) * 8; bit++) {
		bad = s;
		((uint8_t *)&bad)[bit / 8] ^= (uint8_t)(1U << (bit % 8));
		assert(tx2_send_validate_reply(&bad, &f.e, request, 42) == EPROTO);
	}
}

static void
reject_evidence(void)
{
	static const uint64_t invalid[] = {
		0, 1, 0x5000, 0x100000, 0x11f000, 0x200000, 0x2ff000,
		0x12345001, 0xfee00000, 0xfeeff000, 0x100000000ULL, UINT64_MAX
	};
	static const uint64_t valid[] = {
		0x1000, 0x120000, 0x300000, 0xfedff000, 0xfef00000, 0xfffff000
	};
	struct fixture f;
	struct tx2_send s;

	setup(&f);
	for (unsigned i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
		f.e.iova = valid[i];
		assert(!tx2_send_prepare(&s, &f.e, reply, 42));
		assert(!tx2_send_validate_reply(&s, &f.e, request, 42));
	}
	for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		f.e.iova = invalid[i];
		assert(tx2_send_prepare(&s, &f.e, reply, 42) == EPERM);
	}
#define REJECT(member, value) do {						\
	setup(&f);								\
	f.member = (value);							\
	assert(tx2_send_prepare(&s, &f.e, reply, 42) == EPERM);			\
} while (0)
	REJECT(e.binding, NULL);
	REJECT(e.rpc, NULL);
	REJECT(e.rings, NULL);
	REJECT(e.page_len, 4095);
	REJECT(e.page_len, 4097);
	REJECT(e.read_only_confirmed, 0);
	REJECT(e.isolated, 0);
	REJECT(e.stack_verified, 2);
	REJECT(e.target_epoch, 8);
	REJECT(rings.phase, TX2_RINGS_ASSIGNED);
	REJECT(rings.iovas.oq[9], f.rings.iovas.iq);
	REJECT(binding.count, 0);
	REJECT(binding.count, 2);
	REJECT(binding.ports[0].jack, 2);
	REJECT(binding.ports[0].tag, 0x8546);
	REJECT(rpc.iova, 0);
	REJECT(rpc.iova, f.rings.iovas.oq[15]);
	REJECT(rpc.phase, TX2_RPC_PENDING);
	REJECT(rpc.completed, 4);
	REJECT(rpc.iface, 5);
	REJECT(rpc.cmd, 37);
	REJECT(rpc.rc, 1);
	REJECT(rpc.reply_len, 14);
	REJECT(rpc.platform.id, 0);
	REJECT(rpc.plan.phase, TX2_LIF_WAIT_PPORT);
	REJECT(rpc.plan.port.fresh_target, 0);
	REJECT(rpc.plan.port.up_after, 3);
	REJECT(rpc.plan.port.tag, 0xfe);
	REJECT(rpc.plan.port.mac[5], 3);
	REJECT(rpc.entry.flags, 2);
	REJECT(rpc.entry.df, 1);
	REJECT(rpc.entry.mtu, 9000);
	REJECT(rpc.entry.mac[5], 3);
	REJECT(e.peer_mac[0], 1);
	REJECT(e.peer_mac[5], 1);
	REJECT(e.local_ip[0], 0);
	REJECT(e.peer_ip[0], 127);
	REJECT(e.peer_ip[0], 224);
	REJECT(e.peer_ip[3], 1);
#undef REJECT
}

static void
counts(void)
{
	const uint64_t ack = 0x404006;
	struct tx2_send_counts c;

	assert(tx2_send_observe(NULL, ack, 0) == EINVAL);
	for (unsigned i = 0; i < 4; i++) {
		unsigned p = i & 1, f = i >> 1;

		c = (struct tx2_send_counts){ 0 };
		assert(!tx2_send_observe(&c, ack, 0));
		assert(c.armed && !c.done && !c.failed);
		if (i != 3) {
			assert(tx2_send_observe(&c, ack + p, f) == EINPROGRESS);
			assert(tx2_send_observe(&c, ack + p, f) == EINPROGRESS);
		}
		assert(!tx2_send_observe(&c, ack + 1, 1));
		assert(c.done && !c.failed);
		assert(tx2_send_observe(&c, ack, 0) == EALREADY);
		if (i == 0)
			continue;
		c = (struct tx2_send_counts){ 0 };
		assert(tx2_send_observe(&c, ack + p, f) == EBUSY && c.failed);
		assert(tx2_send_observe(&c, ack, 0) == EALREADY);
		if (i == 3)
			continue;
		c = (struct tx2_send_counts){ 0 };
		assert(!tx2_send_observe(&c, ack, 0));
		assert(tx2_send_observe(&c, ack + p, f) == EINPROGRESS);
		assert(tx2_send_observe(&c, ack, 0) == EPROTO && c.failed);
	}
	for (unsigned i = 0; i < 64; i++) {
		c = (struct tx2_send_counts){ 0 };
		assert(!tx2_send_observe(&c, ack, 0));
		assert(tx2_send_observe(&c, (ack + 1) ^ (1ULL << i), 1) ==
		    (i == 0 ? EINPROGRESS : EPROTO));
	}
	c = (struct tx2_send_counts){ 0 };
	assert(!tx2_send_observe(&c, ack, 0));
	assert(tx2_send_observe(&c, ack + 1, 2) == EPROTO && c.failed);
	assert(tx2_send_observe(&c, ack + 1, 1) == EALREADY);
}

int
main(void)
{
	exchange();
	reject_frames();
	reject_evidence();
	counts();
	return (0);
}
