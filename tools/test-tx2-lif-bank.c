/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic RPC completions and isolated link observations in RAM only.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_lif_bank.h"

static const uint8_t ids[] = { 4, 5, 6, 7, 8, 9, 10, 11, 1, 0, 3, 2 };
static const uint16_t tags[] = {
	0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
};
static const unsigned cmds[] = { 37, 3, 37, 5 };
static const uint8_t empty[14];
static const struct tx2_lif_request none;

static struct tx2_lif_evidence
evidence(unsigned jack)
{
	return ((struct tx2_lif_evidence){
		.target_epoch = 91, .jack = jack, .tag = tags[jack - 1], .up_after = 1U << (jack - 1),
		.mac = { 2, 0, 0, 0, 0, (uint8_t)jack }, .fresh_target = 1, .exclusive_first_writer = 1,
		.isolated_link = 1, .unique_mac = 1
	});
}

static void
entry(uint8_t *p, unsigned jack)
{
	struct tx2_lif_evidence e = evidence(jack);

	memcpy(p, e.mac, 6);
	memcpy(p + 6, (const uint8_t[]){ 0xdc, 5, 10, 0, 0, 0, 0x55, 0xaa }, 8);
}

/* Build both handover fixtures through the original five-call RPC codec.
 * The descriptors and replies exist solely in the test's byte arrays.
 */
static struct tx2_rpc
handover(unsigned count)
{
	struct tx2_lif_evidence port = evidence(1);
	struct tx2_rpc rpc = { 0 };
	struct tx2_rpc_config config;
	struct tx2_rpc_post post;
	uint8_t state[232] = { [7] = 1 }, buf[4096];
	struct tx2_rpc_page page = { buf, sizeof(buf), 0x12345000, 1 };

	assert(!tx2_rpc_configure(&rpc, state, sizeof(state), &config));
	memcpy(state, config.data, sizeof(state));
	state[7] = 1;
	assert(!tx2_rpc_ack(&rpc, state, sizeof(state)));
	for (unsigned i = 0; i < count; i++) {
		unsigned cmd = i ? cmds[i - 1] : 36;
		unsigned n = cmd == 36 ? 232 : cmd == 37 ? 14 : 0;
		unsigned trailer = 8 + ((n + 3) & ~3U);
		uint8_t *p = buf + 8;

		assert(!tx2_rpc_prepare(&rpc, state, sizeof(state), &page, cmd, i ? 4 : 0,
		    i == 2 || i == 4 ? &port : NULL, &post));
		state[72] = state[80] = (uint8_t)post.posted;
		memset(buf, 0, sizeof(buf));
		buf[2] = 1;
		buf[3] = (uint8_t)cmd;
		buf[4] = (uint8_t)(2 * i + 1);
		buf[6] = (uint8_t)n;
		if (i == 0) {
			memcpy(p, "XGS_1UL", 8);
			memcpy(p + 64, "UNKNOWN_VERSION", 16);
			memcpy(p + 128, "AMDA0203-0002", 14);
			memcpy(p + 192, (const uint8_t[]){ 3, 18, 128, 1 }, 4);
			memcpy(p + 228, (const uint8_t[]){ 1, 16, 15 }, 3);
		} else if (i == 3)
			entry(p, 1);
		memcpy(buf + trailer, buf, 4);
		buf[trailer] = (uint8_t)post.posted;
		assert(!tx2_rpc_complete(&rpc, state, sizeof(state), &page));
	}
	return (rpc);
}

static void
no_call(const struct tx2_lif_bank_call *c)
{
	assert(!c->sequence && !c->jack && !c->iface && !c->capacity);
	assert(!memcmp(&c->request, &none, sizeof(none)));
}

static void
check_call(const struct tx2_lif_bank_call *c, unsigned jack, unsigned seq, unsigned step)
{
	struct tx2_lif_evidence e = evidence(jack);
	uint8_t iface = ids[jack - 1];
	uint8_t data[18] = { 0 };

	assert(c->sequence == seq && c->jack == jack && c->iface == iface);
	assert(c->request.cmd == cmds[step]);
	assert(c->capacity == (cmds[step] == 37 ? 14U : 0U));
	if (cmds[step] == 37) {
		assert(c->request.len == 12);
		data[1] = (uint8_t)(iface << 4);
		data[4] = 1;
	} else if (cmds[step] == 3) {
		assert(c->request.len == 18);
		data[1] = (uint8_t)(iface << 4);
		memcpy(data + 4, e.mac, 6);
		memcpy(data + 10, (const uint8_t[]){ 0xdc, 5, 10, 0, 1, 0, 255, 0 }, 8);
	} else {
		assert(c->request.len == 4);
		data[0] = iface;
		data[2] = (uint8_t)e.tag;
		data[3] = (uint8_t)(e.tag >> 8);
	}
	assert(!memcmp(c->request.data, data, sizeof(data)));
}

static void
reject_init(struct tx2_rpc rpc, uint64_t epoch)
{
	struct tx2_lif_bank b = { 0 };

	assert(tx2_lif_bank_init(&b, &rpc, epoch));
	assert(b.phase == TX2_LIF_BANK_STOPPED && !b.acked);
	assert(tx2_lif_bank_init(&b, &rpc, 91) == EALREADY);
}

static void
init_test(void)
{
	struct tx2_rpc good = handover(5), bad;
	struct tx2_lif_bank b = { 0 };

	assert(tx2_lif_bank_init(NULL, &good, 91) == EINVAL);
	assert(tx2_lif_bank_init(&b, NULL, 91) == EINVAL);
	assert(b.phase == TX2_LIF_BANK_STOPPED);
	for (unsigned i = 0; i < 5; i++)
		if (i != 1)
			reject_init(handover(i), 91);
	reject_init(good, 0);
	reject_init(good, 92);
	for (unsigned i = 0; i < 12; i++) {
		bad = good;
		bad.readback[i] ^= 1;
		reject_init(bad, 91);
	}
#define BAD(field, value) do { bad = good; bad.field = (value); reject_init(bad, 91); } while (0)
	BAD(phase, TX2_RPC_READY);
	BAD(completed, 4);
	BAD(cmd, 37);
	BAD(iface, 0);
	BAD(rc, 1);
	BAD(reply_len, 1);
	BAD(platform.id, 0);
	BAD(plan.platform.cores, 12);
	BAD(plan.phase, TX2_LIF_WAIT_PPORT);
	BAD(plan.port, evidence(2));
	BAD(plan.port.unique_mac, 0);
	BAD(entry.mac[0], 4);
	BAD(entry.mtu, 1501);
	BAD(entry.flags, 2);
	BAD(entry.df, 1);
	good = handover(1);
	BAD(phase, TX2_RPC_PENDING);
	BAD(cmd, 37);
	BAD(iface, 4);
	BAD(reply_len, 0);
	BAD(plan.phase, TX2_LIF_ACKED);
#undef BAD
}

static void
reject_begin(struct tx2_lif_bank b, const struct tx2_lif_evidence *e)
{
	struct tx2_lif_bank_call c;
	struct tx2_lif_evidence other = evidence(3);
	unsigned acked = b.acked, completed = b.completed;

	memset(&c, 0xa5, sizeof(c));
	assert(tx2_lif_bank_begin(&b, e, &c));
	no_call(&c);
	assert(b.phase == TX2_LIF_BANK_STOPPED && b.acked == acked && b.completed == completed);
	assert(tx2_lif_bank_begin(&b, &other, &c));
	no_call(&c);
}

static void
reject_step(struct tx2_lif_bank b, const struct tx2_lif_evidence *e, unsigned seq,
    unsigned cmd, unsigned rc, const uint8_t *p, size_t n)
{
	struct tx2_lif_bank_call c;
	unsigned acked = b.acked, completed = b.completed;

	memset(&c, 0xa5, sizeof(c));
	assert(tx2_lif_bank_step(&b, e, seq, cmd, rc, p, n, &c));
	no_call(&c);
	assert(b.phase == TX2_LIF_BANK_STOPPED && b.acked == acked && b.completed == completed);
	assert(tx2_lif_bank_step(&b, e, completed + 1, cmd, 0, p, n, &c));
	no_call(&c);
	reject_begin(b, e);
}

static void
binding_test(unsigned imported)
{
	static const unsigned order[] = { 10, 12, 4, 9, 2, 8, 7, 6, 3, 11, 5, 1 };
	struct tx2_rpc rpc = handover(imported);
	struct tx2_lif_bank b = { 0 };
	struct tx2_lif_bank_call c;
	unsigned acked = imported == 5, seq = imported;

	assert(!tx2_lif_bank_init(&b, &rpc, 91));
	assert(b.phase == TX2_LIF_BANK_READY && b.acked == acked && b.completed == seq);
	for (unsigned i = 0; i < 12 - (imported == 5); i++) {
		unsigned jack = order[i];
		struct tx2_lif_evidence e = evidence(jack);
		uint8_t readback[14];

		entry(readback, jack);
		assert(!tx2_lif_bank_begin(&b, &e, &c));
		for (unsigned step = 0; step < 4; step++) {
			const uint8_t *p = step == 0 ? empty : step == 2 ? readback : NULL;
			unsigned cmd = cmds[step], n = p ? 14 : 0;
			struct tx2_lif_bank stopped = b;
			struct tx2_lif_evidence changed = e;

			assert(b.phase == TX2_LIF_BANK_PENDING && b.acked == acked && b.completed == seq);
			check_call(&c, jack, ++seq, step);
			reject_begin(b, &e);
			reject_step(b, &e, seq - 1, cmd, 0, p, n);
			reject_step(b, &e, seq + 1, cmd, 0, p, n);
			reject_step(b, &e, seq, cmds[(step + 1) % 4], 0, p, n);
			reject_step(b, &e, seq, cmd, 1, p, n);
			reject_step(b, &e, seq, cmd, 0, p, n + 1);
			reject_step(b, NULL, seq, cmd, 0, p, n);
			changed.mac[3]++;
			reject_step(b, &changed, seq, cmd, 0, p, n);
			changed = e;
			changed.target_epoch++;
			reject_step(b, &changed, seq, cmd, 0, p, n);
			changed = e;
			changed.isolated_link = 0;
			reject_step(b, &changed, seq, cmd, 0, p, n);
			tx2_lif_bank_stop(&stopped);
			reject_step(stopped, &e, seq, cmd, 0, p, n);
			if (n) {
				uint8_t bad[14];

				reject_step(b, &e, seq, cmd, 0, NULL, n);
				for (size_t len = 0; len < n; len++)
					reject_step(b, &e, seq, cmd, 0, p, len);
				for (unsigned byte = 0; byte < (step ? 12U : 14U); byte++) {
					memcpy(bad, p, sizeof(bad));
					bad[byte] ^= 1;
					reject_step(b, &e, seq, cmd, 0, bad, n);
				}
			}
			assert(!tx2_lif_bank_step(&b, &e, seq, cmd, 0, p, n, &c));
			reject_step(b, &e, seq, cmd, 0, p, n);
		}
		no_call(&c);
		acked |= 1U << (jack - 1);
		assert(b.phase == TX2_LIF_BANK_READY && b.acked == acked && b.completed == seq);
		assert(b.ports[jack - 1].jack == jack && b.ports[jack - 1].tag == tags[jack - 1]);
		reject_begin(b, &e);
	}
	assert(b.acked == 0xfff && b.completed == 49);
	assert(tx2_lif_bank_init(&b, &rpc, 91) == EALREADY);
	assert(b.phase == TX2_LIF_BANK_STOPPED && b.acked == 0xfff);
}

static void
guard_test(void)
{
	struct tx2_rpc rpc = handover(5);
	struct tx2_lif_bank b = { 0 }, copy;
	struct tx2_lif_bank_call c;
	struct tx2_lif_evidence e = evidence(2), bad;

	assert(!tx2_lif_bank_init(&b, &rpc, 91));
	reject_begin(b, NULL);
	reject_step(b, &e, 6, 37, 0, empty, 14);
#define BAD(field, value) do { bad = e; bad.field = (value); reject_begin(b, &bad); } while (0)
	BAD(target_epoch, 92);
	BAD(fresh_target, 0);
	BAD(exclusive_first_writer, 0);
	BAD(unique_mac, 0);
	BAD(isolated_link, 2);
	BAD(up_before, 1);
	BAD(up_after, 3);
	BAD(jack, 0);
	BAD(jack, 13);
	BAD(tag, tags[0]);
	BAD(tag, 6);
	BAD(mac[0], 1);
	BAD(mac[5], 1);
#undef BAD
	copy = b;
	copy.ports[0].target_epoch++;
	reject_begin(copy, &e);
	copy = b;
	copy.acked |= 0x1000;
	reject_begin(copy, &e);
	copy = b;
	copy.ports[0].tag = tags[1];
	reject_begin(copy, &e);
	copy = b;
	copy.completed += 4;
	reject_begin(copy, &e);
	copy = b;
	copy.acked = 0;
	copy.completed = 1;
	reject_begin(copy, &e);
	copy = b;
	assert(tx2_lif_bank_begin(&copy, &e, NULL));
	assert(copy.phase == TX2_LIF_BANK_STOPPED);
	assert(!tx2_lif_bank_begin(&b, &e, &c));
	copy = b;
	assert(tx2_lif_bank_step(&copy, &copy.plan.port, 6, 37, 0, empty, 14, &c));
	assert(copy.phase == TX2_LIF_BANK_STOPPED);
	copy = b;
	assert(tx2_lif_bank_step(&copy, &e, 6, 37, 0, empty, 14, NULL));
	assert(copy.phase == TX2_LIF_BANK_STOPPED);
	copy = b;
	memset(&c, 0xa5, sizeof(c));
	assert(tx2_lif_bank_step(&copy, &e, 6, 37, 0, c.request.data, 14, &c));
	assert(copy.phase == TX2_LIF_BANK_STOPPED && c.request.data[0] == 0xa5);
	copy = b;
	copy.plan.platform.num_workers--;
	reject_step(copy, &e, 6, 37, 0, empty, 14);
	copy = b;
	copy.plan.phase = TX2_LIF_WAIT_READBACK;
	reject_step(copy, &e, 6, 37, 0, empty, 14);
}

int
main(void)
{
	init_test();
	binding_test(1);
	binding_test(5);
	guard_test();
	return (0);
}
