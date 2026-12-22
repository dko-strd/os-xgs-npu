/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic RX slots and RPC replies. No NIC, live addresses or DMA.
 */
#include <assert.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_ingress.h"

static const struct tx2_ingress_peer peer = {
	.mac = { 2, 0, 0, 0, 0, 32 }, .local_ip = { 192, 0, 2, 1 }, .peer_ip = { 192, 0, 2, 2 }
};
static const uint8_t request[42] = {
	255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0, 32, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1,
	2, 0, 0, 0, 0, 32, 192, 0, 2, 2, 0, 0, 0, 0, 0, 0, 192, 0, 2, 1
};
static const uint8_t reply[42] = {
	2, 0, 0, 0, 0, 32, 2, 0, 0, 0, 0, 1, 8, 6, 0, 1, 8, 0, 6, 4, 0, 2,
	2, 0, 0, 0, 0, 1, 192, 0, 2, 1, 2, 0, 0, 0, 0, 32, 192, 0, 2, 2
};

struct fixture {
	struct tx2_lif_bank b;
	struct tx2_nwa_init list;
	struct tx2_ingress s;
	struct tx2_rpc rpc;
	struct tx2_rings rings;
	struct tx2_run rx;
	struct tx2_duplex trial;
	uint32_t received[16];
	uint8_t buf[1602];
};

static struct tx2_lif_evidence
port(unsigned jack)
{
	return ((struct tx2_lif_evidence){
		.target_epoch = 91, .jack = jack, .tag = tx2_ports_hypothesis[jack - 1],
		.up_after = 1U << (jack - 1), .mac = { 2, 0, 0, 0, 0, (uint8_t)jack },
		.fresh_target = 1, .exclusive_first_writer = 1, .isolated_link = 1, .unique_mac = 1
	});
}

static void
slot(struct fixture *f, unsigned jack)
{
	uint16_t tag = tx2_ports_hypothesis[jack - 1];

	memset(f->buf, 0, sizeof(f->buf));
	f->buf[7] = 134;
	f->buf[14] = 3;
	f->buf[15] = 0x80;
	f->buf[16] = (uint8_t)(tag >> 8);
	f->buf[17] = (uint8_t)tag;
	memcpy(f->buf + 18, (const uint8_t[]){ 0xa2, 0x99, 0x43, 0xb4 }, 4);
	memcpy(f->buf + 82, request, 42);
	memset(f->buf + 124, 0xa5, 18);
}

static void
start(struct fixture *f)
{
	struct tx2_duplex *d = &f->trial;
	const struct tx2_lif_platform platform = { 3, 18, 128, 1, 1, 16, 15 };

	memset(f, 0, sizeof(*f));
	f->list.count = 12;
	f->list.mux_count = 1;
	for (unsigned i = 0; i < 12; i++) {
		f->list.ports[i].flags = 1;
		f->list.ports[i].tag = tx2_ports_hypothesis[11 - i];
	}
	f->rpc = (struct tx2_rpc){
		.phase = TX2_RPC_FINISHED, .completed = 5, .cmd = 5, .iface = 4,
		.iova = 0x5000, .platform = platform, .plan = { TX2_LIF_ACKED, platform, port(1) },
		.readback = { 2, 0, 0, 0, 0, 1, 220, 5, 10 }
	};
	assert(tx2_lif_read_decode(0, f->rpc.readback, 14, &f->rpc.entry));
	assert(!tx2_lif_bank_init(&f->b, &f->rpc, 91));
	f->rings.phase = TX2_RINGS_PROGRAMMED;
	f->rings.iovas.iq = 0x100000;
	for (unsigned i = 0; i < 16; i++)
		f->rings.iovas.oq[i] = 0x200000 + 65536 * i;
	f->rx.master_off = f->rx.drained = f->rx.idle = f->rx.synced = f->rx.complete = true;
	f->rx.stopped = 16;
	d->rx = &f->rx;
	d->list = &f->list;
	d->evidence = (struct tx2_send_evidence){
		.rings = &f->rings, .rpc = &f->rpc, .target_epoch = 91, .binding = &d->binding,
		.iova = 0x12345000, .page_len = 4096, .read_only_confirmed = 1, .isolated = 1,
		.stack_verified = 1, .peer_mac = { 2, 0, 0, 0, 0, 32 },
		.local_ip = { 192, 0, 2, 1 }, .peer_ip = { 192, 0, 2, 2 }
	};
	d->binding = (struct tx2_port_bindings){ .count = 1, .ports = { { 0x8446, 1 } } };
	d->attempted = d->prepared = d->complete = d->posted = d->fetched = d->counts.done = true;
	d->measurements = 3;
	d->start_us = 100;
	d->measured_us = 100100;
	d->now_us = 101000;
	memcpy(d->request, request, sizeof(request));
	assert(!tx2_send_prepare(&d->send, &d->evidence, reply, sizeof(reply)));
	slot(f, 1);
}

static void
ack(struct fixture *f, unsigned jack)
{
	struct tx2_lif_bank_call c;
	struct tx2_lif_evidence e = port(jack);
	uint8_t data[14] = { 0 };

	assert(!tx2_lif_bank_begin(&f->b, &e, &c));
	assert(!tx2_ingress_valid(&f->s));
	assert(!tx2_lif_bank_step(&f->b, &e, c.sequence, 37, 0, data, 14, &c));
	assert(!tx2_lif_bank_step(&f->b, &e, c.sequence, 3, 0, NULL, 0, &c));
	memcpy(data, e.mac, 6);
	data[6] = 220;
	data[7] = 5;
	data[8] = 10;
	assert(!tx2_lif_bank_step(&f->b, &e, c.sequence, 37, 0, data, 14, &c));
	assert(!tx2_lif_bank_step(&f->b, &e, c.sequence, 5, 0, NULL, 0, &c));
}

static void
begin(struct fixture *f, unsigned jack)
{
	struct tx2_lif_evidence e = port(jack);

	memset(f->received, 0, sizeof(f->received));
	slot(f, jack);
	assert(!tx2_ingress_begin(&f->s, &e, &peer, f->s.now_us + 200000));
	assert(tx2_ingress_valid(&f->s) && f->s.phase == TX2_INGRESS_ACTIVE);
}

static void
poll_after(struct fixture *f, unsigned elapsed)
{
	assert(!tx2_ingress_poll(&f->s, f->s.now_us + elapsed, f->received, f->s.jack));
}

static int
consume(struct fixture *f, unsigned q)
{
	return (tx2_ingress_frame(&f->s, q, f->s.consumed[q], f->buf, sizeof(f->buf), f->s.jack));
}

static void
all_jacks(bool import)
{
	static const unsigned order[] = { 10, 12, 9, 3, 7, 11, 6, 4, 2, 8, 5 };
	struct fixture f;
	struct tx2_ingress copy;
	unsigned total = import ? 1 : 0;

	start(&f);
	assert(!tx2_ingress_init(&f.s, &f.b, &f.list, import ? &f.trial : NULL));
	assert(tx2_ingress_valid(&f.s) && f.s.binding.count == total);
	for (unsigned i = total; i < 12; i++) {
		unsigned jack = i ? order[i - 1] : 1;

		if (i)
			ack(&f, jack);
		assert(tx2_ingress_valid(&f.s) && f.s.binding.count == i);
		begin(&f, jack);
		for (unsigned k = 0; k < 3; k++) {
			unsigned q = (i * 3 + k) % 16;

			f.received[q]++;
			poll_after(&f, k ? 50000 : 0);
			assert(consume(&f, q) == (k == 2 ? 0 : EINPROGRESS));
			assert(f.s.measurements == k + 1);
			assert(f.s.binding.count == i + (k == 2));
		}
		assert(f.s.binding.ports[i].jack == jack && f.s.binding.ports[i].tag == tx2_ports_hypothesis[jack - 1]);
		assert(f.s.phase == TX2_INGRESS_IDLE && (f.s.verified & (1U << (jack - 1))));
		assert(!memcmp(f.s.records[i].request, request, 42));
		copy = f.s;
		assert(tx2_ingress_valid(&f.s) && !memcmp(&copy, &f.s, sizeof(copy)));
		assert(tx2_ingress_begin(&copy, &f.b.ports[jack - 1], &peer, f.s.now_us + 1));
		assert(!tx2_ingress_valid(&copy));
	}
	assert(f.s.verified == 0xfff && f.s.binding.count == 12 && f.b.completed == 49);
	for (unsigned i = 0; i < 12; i++) {
		copy = f.s;
		copy.records[i].request[40]++;
		assert(!tx2_ingress_valid(&copy));
		copy = f.s;
		copy.records[i].measurement.isolated_confirmed = 0;
		assert(!tx2_ingress_valid(&copy));
		copy = f.s;
		copy.binding.ports[i].tag ^= 1;
		assert(!tx2_ingress_valid(&copy));
		f.b.ports[i].mac[3]++;
		assert(!tx2_ingress_valid(&f.s));
		f.b.ports[i].mac[3]--;
	}
	tx2_ingress_stop(&f.s);
	assert(!tx2_ingress_valid(&f.s));
}

static void
burst_test(void)
{
	struct fixture f;

	start(&f);
	assert(!tx2_ingress_init(&f.s, &f.b, &f.list, &f.trial));
	ack(&f, 10);
	begin(&f, 10);
	f.received[0] = 2;
	f.received[4] = 1;
	poll_after(&f, 0);
	f.buf[7] = 0;
	assert(consume(&f, 0) == EAGAIN && !f.s.consumed[0]);
	f.buf[7] = 134;
	assert(consume(&f, 0) == EINPROGRESS && f.s.measurements == 1);
	f.received[5]++;
	poll_after(&f, 49999);
	poll_after(&f, 1);
	/* All three were visible before a second witness could qualify. */
	assert(consume(&f, 0) == EINPROGRESS && f.s.measurements == 1);
	assert(consume(&f, 4) == EINPROGRESS && f.s.measurements == 1);
	assert(consume(&f, 5) == EINPROGRESS && f.s.measurements == 1);
	f.received[5]++;
	poll_after(&f, 1);
	f.buf[82 + 13] = 0;
	assert(consume(&f, 5) == EINPROGRESS && f.s.measurements == 1);
	f.buf[82 + 13] = 6;
	f.received[15]++;
	poll_after(&f, 1);
	assert(consume(&f, 15) == EINPROGRESS && f.s.measurements == 2);
	f.received[15]++;
	poll_after(&f, 50000);
	assert(!consume(&f, 15) && f.s.measurements == 3 && f.s.binding.count == 2);
}

static void
reject_frame(struct tx2_ingress s, unsigned q, unsigned index, const uint8_t *p, size_t n, unsigned jack)
{
	assert(tx2_ingress_frame(&s, q, index, p, n, jack) == EPROTO);
	assert(!tx2_ingress_valid(&s) && s.binding.count == 1 && s.verified == 1);
}

static void
frame_test(void)
{
	static const unsigned offsets[] = { 0, 7, 8, 14, 15, 16, 17, 18, 19, 20, 21, 34, 35 };
	struct fixture f;
	struct tx2_ingress copy;

	start(&f);
	ack(&f, 2);
	assert(!tx2_ingress_init(&f.s, &f.b, &f.list, &f.trial));
	begin(&f, 2);
	reject_frame(f.s, 0, 0, f.buf, 142, 2);
	f.received[0] = 2;
	poll_after(&f, 0);
	reject_frame(f.s, 0, 0, f.buf, 142, 1);
	reject_frame(f.s, 16, 0, f.buf, 142, 2);
	reject_frame(f.s, 0, 1, f.buf, 142, 2);
	reject_frame(f.s, 0, 0, NULL, 142, 2);
	reject_frame(f.s, 0, 0, f.buf, 1603, 2);
	for (unsigned n = 0; n < 142; n++)
		reject_frame(f.s, 0, 0, f.buf, n, 2);
	for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		f.buf[offsets[i]] ^= 1;
		reject_frame(f.s, 0, 0, f.buf, 142, 2);
		f.buf[offsets[i]] ^= 1;
	}
	for (unsigned i = 0; i < sizeof(request); i++) {
		f.buf[82 + i] ^= 1;
		reject_frame(f.s, 0, 0, f.buf, 142, 2);
		f.buf[82 + i] ^= 1;
	}
	slot(&f, 1);
	reject_frame(f.s, 0, 0, f.buf, 142, 2);
	slot(&f, 2);
	f.buf[10] = 0x0c;	/* Checksum status is advisory. */
	assert(consume(&f, 0) == EINPROGRESS && f.s.measurements == 1);
	reject_frame(f.s, 0, 0, f.buf, 142, 2);
	copy = f.s;
	assert(tx2_ingress_poll(&copy, f.s.now_us - 1, f.received, 2));
	copy = f.s;
	assert(tx2_ingress_poll(&copy, f.s.now_us, f.received, 1));
	copy = f.s;
	assert(tx2_ingress_poll(&copy, f.s.now_us + 10000000, f.received, 2) == ETIMEDOUT);
	copy = f.s;
	copy.polls = TX2_DUPLEX_POLLS;
	assert(tx2_ingress_poll(&copy, f.s.now_us, f.received, 2) == ETIMEDOUT);
	copy = f.s;
	f.received[0] = 1;
	assert(tx2_ingress_poll(&copy, f.s.now_us, f.received, 2) == EPROTO);
	copy = f.s;
	f.received[0] = 4097;
	assert(tx2_ingress_poll(&copy, f.s.now_us, f.received, 2) == EPROTO);
	ack(&f, 3);		/* Even a valid fresh ACK must wait until idle. */
	assert(!tx2_ingress_valid(&f.s));
}

static void
guard_test(void)
{
	struct tx2_ingress_peer p;
	struct tx2_lif_evidence e = port(2);
	struct tx2_ingress copy;
	struct fixture f;

	start(&f);
	assert(!tx2_ingress_valid(NULL));
#define BAD(field, value) do { \
	f.field = (value); \
	assert(tx2_ingress_init(&f.s, &f.b, &f.list, &f.trial)); \
	assert(!tx2_ingress_valid(&f.s)); \
	start(&f); \
} while (0)
	BAD(trial.complete, false);
	BAD(trial.measurements, 2);
	BAD(trial.measured_us, 100099);
	BAD(trial.evidence.target_epoch, 2);
	BAD(trial.request[28], 0);
	BAD(trial.send.payload[66], 0);
	BAD(rx.drained, false);
	BAD(list.mux_count, 2);
	BAD(list.ports[0].tag, 0x8446);
	BAD(b.ports[0].mac[3], 1);
	BAD(b.completed, 1);
	BAD(b.phase, TX2_LIF_BANK_PENDING);
#undef BAD
	assert(!tx2_ingress_init(&f.s, &f.b, &f.list, &f.trial));
	copy = f.s;
	assert(tx2_ingress_begin(&copy, &e, &peer, 200000));
	ack(&f, 2);
	assert(tx2_ingress_valid(&f.s));
	for (unsigned i = 0; i < 7; i++) {
		copy = f.s;
		p = peer;
		switch (i) {
		case 0: p.mac[0] |= 1; break;
		case 1: memset(p.mac, 0, 6); break;
		case 2: p.mac[5] = 1; break;
		case 3: p.mac[5] = 2; break;
		case 4: p.local_ip[0] = 127; break;
		case 5: p.peer_ip[0] = 224; break;
		case 6: memcpy(p.local_ip, p.peer_ip, 4); break;
		}
		assert(tx2_ingress_begin(&copy, &e, &p, 200000));
		assert(!tx2_ingress_valid(&copy));
	}
	f.b.ports[1].mac[5] = 1;
	assert(!tx2_ingress_valid(&f.s));
}

int
main(void)
{
	all_jacks(false);
	all_jacks(true);
	burst_test();
	frame_test();
	guard_test();
	return (0);
}
