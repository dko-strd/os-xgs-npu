/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic TX2 ring accounting. No queues, hardware access or DMA.
 */
#include <assert.h>

#include "../contrib/octep_tx2/tx2_recycle.h"

#define RX_PROOF (TX2_RECYCLE_POSTREAD | TX2_RECYCLE_COPIED | TX2_RECYCLE_CLEARED | \
    TX2_RECYCLE_PREREAD | TX2_RECYCLE_FENCED)
#define TX_PROOF (TX2_RECYCLE_VERIFIED | TX2_RECYCLE_PREWRITE | TX2_RECYCLE_FENCED)
#define DONE_PROOF (TX2_RECYCLE_POSTWRITE | TX2_RECYCLE_CLEARED)

static const struct tx2_frame_port ports[] = {
	{ .tag = 0x8446, .jack = 1 }, { .tag = 0x8546, .jack = 2 }
};
static uint8_t copy[142] = {
	[7] = 134, [14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4, [94] = 8, 6
};

static struct tx2_recycle
fresh(void)
{
	struct tx2_recycle s = { 0 };

	assert(!tx2_recycle_begin(&s, 17, 0x404007));
	return (s);
}

static struct tx2_recycle_rx_sample
rx(uint64_t returned, uint64_t completed, uint64_t fetched)
{
	return ((struct tx2_recycle_rx_sample){
		.counts = completed ? completed | (0x1234ULL << 32) : 0,
		.bell = ((fetched & 4095) << 36) | (4096 + returned - fetched)
	});
}

static struct tx2_recycle_tx_sample
tx(uint64_t n)
{
	return ((struct tx2_recycle_tx_sample){
		.counts = n ? n | (0x3fffffULL << 32) : 0,
		.packet = 0x404007 + n, .bell = (n & 2047) << 38,
		.control = TX2_RINGS_IN_CONFIG | TX2_IN_IDLE
	});
}

static void
receive(struct tx2_recycle *s, unsigned q, uint64_t seq)
{
	struct tx2_recycle_ticket t;

	assert(!tx2_recycle_rx(s, q, &t));
	assert(t.op == TX2_RECYCLE_RX && t.epoch == 17 && t.sequence == seq &&
	    t.queue == q && t.slot == seq % 4096 && t.amount == 1);
	assert(!tx2_recycle_rx_done(s, &t, copy, sizeof(copy), ports, 2, RX_PROOF));
}

static void
test_rollover(void)
{
	struct tx2_recycle s = fresh(), fork;
	struct tx2_recycle_ticket t, old = { 0 };
	struct tx2_recycle_rx_sample final[16] = { 0 };
	uint64_t next[16] = { 0 }, fetched[16] = { 0 };

	/* Recurring waves with asymmetric prefetch and partial credit batches. */
	for (unsigned wave = 0; wave < 175; wave++) {
		for (unsigned q = 0; q < 16; q++) {
			uint64_t start = next[q], n = 67 + (q + wave) % 31, returned = start;

			next[q] += n;
			fetched[q] = (next[q] + 15) / 16 * 16;
			assert(!tx2_recycle_observe(&s, q, rx(start, next[q], fetched[q])));
			for (uint64_t seq = start; seq < next[q]; seq++)
				receive(&s, q, seq);
			assert(tx2_recycle_rx(&s, q, &t) == EAGAIN);
			while (returned < next[q]) {
				assert(!tx2_recycle_credit(&s, q, rx(returned, next[q], fetched[q]), &t));
				assert(t.epoch == 17 && t.op == TX2_RECYCLE_CREDIT &&
				    t.sequence == returned && t.slot == returned % 4096 && t.queue == q);
				assert(t.amount && t.amount <= 64 && t.slot + t.amount <= 4096 &&
				    returned + t.amount <= next[q]);
				if (!q && !returned)
					old = t;
				if (!q && returned == 4096) {
					fork = s;
					assert(tx2_recycle_credited(&fork, &old, 0,
					    rx(returned + t.amount, next[q], fetched[q])) == EPROTO);
				}
				returned += t.amount;
				fetched[q] += 2;
				assert(!tx2_recycle_credited(&s, &t, 0,
				    rx(returned, next[q], fetched[q])));
			}
			assert(s.oq[q].returned == next[q] && s.oq[q].clean == next[q]);
			assert(tx2_recycle_credit(&s, q, rx(returned, next[q], fetched[q]), &t) == EAGAIN);
		}
	}
	for (unsigned q = 0; q < 16; q++) {
		assert(next[q] > 3 * 4096);
		final[q] = rx(next[q], next[q] + 1, fetched[q]);
	}
	fork = s;
	assert(tx2_recycle_finish(&fork, tx(0), final, 15) == EPROTO);
	fork = s;
	final[15].bell ^= 1;
	assert(tx2_recycle_finish(&fork, tx(0), final, 16) == EPROTO);
	final[15].bell ^= 1;
	assert(!tx2_recycle_finish(&s, tx(0), final, 16));
	assert(s.phase == TX2_RECYCLE_STOPPED);
	assert(tx2_recycle_rx(&s, 1, &t) == EINVAL);
	assert(tx2_recycle_begin(&s, 18, 0x404007) == EINVAL);
}

static void
test_credits(void)
{
	struct tx2_recycle s = fresh(), fork;
	struct tx2_recycle_ticket t, wrong;
	struct tx2_recycle_rx_sample r = { .counts = 3, .bell = 0x10000000ff0ULL };

	/* The board's 16-pair prefetch does not grant 16 host completions. */
	assert(!tx2_recycle_observe(&s, 14, r));
	assert(tx2_recycle_credit(&s, 14, r, &t) == EAGAIN);
	for (unsigned seq = 0; seq < 3; seq++)
		receive(&s, 14, seq);
	assert(tx2_recycle_rx(&s, 14, &t) == EAGAIN);
	assert(!tx2_recycle_credit(&s, 14, r, &t));
	assert(t.amount == 3 && t.slot == 0);
	fork = s;
	assert(tx2_recycle_credit(&fork, 14, r, &wrong) == EINVAL);
	fork = s;
	assert(tx2_recycle_credited(&fork, &t, EIO, rx(3, 3, 16)) == EIO);
	assert(fork.phase == TX2_RECYCLE_FAILED);
	assert(tx2_recycle_credited(&fork, &t, 0, rx(3, 3, 16)) == EPROTO);
	fork = s;
	assert(tx2_recycle_credited(&fork, &t, 0, r) == EPROTO);
	assert(fork.phase == TX2_RECYCLE_FAILED && !fork.oq[14].returned);
	fork = s;
	assert(tx2_recycle_credited(&fork, &t, EAGAIN, r) == EIO);
	assert(fork.phase == TX2_RECYCLE_FAILED && !fork.oq[14].returned);
	fork = s;
	assert(tx2_recycle_credited(&fork, &fork.pending, 0, rx(3, 3, 16)) == EPROTO);
	for (unsigned mutation = 0; mutation < 6; mutation++) {
		fork = s;
		wrong = t;
		switch (mutation) {
		case 0: wrong.queue++; break;
		case 1: wrong.epoch++; break;
		case 2: wrong.amount++; break;
		case 3: wrong.slot++; break;
		case 4: wrong.sequence += 4096; break;
		case 5: wrong.op = TX2_RECYCLE_RX; break;
		}
		assert(tx2_recycle_credited(&fork, &wrong, 0, rx(3, 3, 16)) == EPROTO);
	}
	/* Another fetch and new completions between issue and readback. */
	assert(!tx2_recycle_credited(&s, &t, 0, rx(3, 22, 32)));
	assert(s.oq[14].returned == 3 && s.oq[14].clean == 3 && s.oq[14].completed == 22);
	assert(tx2_recycle_credited(&s, &t, 0, rx(6, 22, 32)) == EPROTO);
	assert(s.phase == TX2_RECYCLE_FAILED);
}

static void
test_bad_rx(void)
{
	struct tx2_recycle s = fresh(), fork;
	struct tx2_recycle_ticket t, t2;
	struct tx2_recycle_rx_sample bad[] = {
		rx(0, 3, 2), rx(0, 1, 16), rx(0, 2, 15), rx(0, 2, 3072),
		rx(0, 2, 4096), { 2, 4097 }, { 2, 0x10100000ff0ULL },
		{ 1ULL << 32, 4096 }, { UINT64_MAX, UINT64_MAX }
	};

	assert(!tx2_recycle_observe(&s, 0, rx(0, 2, 16)));
	fork = s;
	assert(tx2_recycle_rx(&fork, 0, &fork.pending) == EINVAL);
	fork = s;
	assert(tx2_recycle_rx(&fork, 16, &t) == EINVAL);
	fork = s;
	assert(tx2_recycle_credit(&fork, 0, rx(0, 2, 16), &fork.pending) == EINVAL);
	fork = s;
	assert(tx2_recycle_stage(&fork, tx(0), &fork.pending) == EPROTO);
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		fork = s;
		assert(tx2_recycle_observe(&fork, 0, bad[i]) != 0);
		assert(fork.phase == TX2_RECYCLE_FAILED);
	}
	for (unsigned bit = 54; bit < 64; bit++) {
		struct tx2_recycle_rx_sample r = rx(0, 2, 16);

		fork = s;
		r.counts |= 1ULL << bit;
		assert(tx2_recycle_observe(&fork, 0, r) == EPROTO);
	}
	assert(!tx2_recycle_rx(&s, 0, &t));
	fork = s;
	assert(tx2_recycle_rx(&fork, 0, &t2) == EINVAL);
	fork = s;
	assert(tx2_recycle_credit(&fork, 0, rx(0, 2, 16), &t2) == EINVAL);
	for (unsigned bit = 0; bit < 8; bit++) {
		fork = s;
		assert(tx2_recycle_rx_done(&fork, &t, copy, sizeof(copy), ports, 2,
		    RX_PROOF ^ (1U << bit)) == EPROTO);
		assert(!fork.oq[0].clean);
	}
	for (unsigned n = 0; n < sizeof(copy); n++) {
		fork = s;
		assert(tx2_recycle_rx_done(&fork, &t, copy, n, ports, 2, RX_PROOF) == EPROTO);
	}
	fork = s;
	copy[6] = 8;
	assert(tx2_recycle_rx_done(&fork, &t, copy, sizeof(copy), ports, 2, RX_PROOF) == EPROTO);
	copy[6] = 0;
	fork = s;
	assert(tx2_recycle_rx_done(&fork, &t, copy, sizeof(copy), ports + 1, 1, RX_PROOF) == EPROTO);
	assert(!tx2_recycle_rx_done(&s, &t, copy, sizeof(copy), ports, 2, RX_PROOF));
	assert(!tx2_recycle_rx(&s, 0, &t2));
	assert(tx2_recycle_rx_done(&s, &t, copy, sizeof(copy), ports, 2, RX_PROOF) == EPROTO);
}

static void
test_iq(void)
{
	struct tx2_recycle s = fresh(), fork;
	struct tx2_recycle_ticket t, old = { 0 }, other;

	for (unsigned n = 0; n < 8200; n++) {
		struct tx2_recycle_tx_sample r = tx(n);

		assert(!tx2_recycle_stage(&s, r, &t));
		assert(t.sequence == n && t.slot == n % 2048 && !t.queue && t.amount == 1);
		if (!n)
			old = t;
		fork = s;
		assert(tx2_recycle_post(&fork, &t, r, TX_PROOF ^ TX2_RECYCLE_PREWRITE) == EPROTO);
		assert(!tx2_recycle_post(&s, &t, r, TX_PROOF));
		fork = s;
		assert(tx2_recycle_posted(&fork, &t, EIO) == EIO);
		assert(tx2_recycle_posted(&fork, &t, 0) == EPROTO);
		assert(!tx2_recycle_posted(&s, &t, 0));
		fork = s;
		assert(tx2_recycle_posted(&fork, &t, 0) == EPROTO);
		fork = s;
		assert(tx2_recycle_stage(&fork, r, &other) == EPROTO);
		r.bell++;
		assert(tx2_recycle_poll(&s, r) == EAGAIN);
		r.bell = tx(n + 1).bell;
		assert(tx2_recycle_poll(&s, r) == EAGAIN);
		fork = s;
		assert(tx2_recycle_retire(&fork, &t, DONE_PROOF) == EPROTO);
		r.counts = tx(n + 1).counts;
		assert(tx2_recycle_poll(&s, r) == EAGAIN);
		r.control &= ~TX2_IN_IDLE;
		r.packet++;
		assert(tx2_recycle_poll(&s, r) == EAGAIN);
		assert(!tx2_recycle_poll(&s, tx(n + 1)));
		fork = s;
		assert(tx2_recycle_stage(&fork, tx(n + 1), &other) == EPROTO);
		if (n == 2048) {
			fork = s;
			assert(tx2_recycle_retire(&fork, &old, DONE_PROOF) == EPROTO);
		}
		fork = s;
		assert(tx2_recycle_retire(&fork, &t, TX2_RECYCLE_CLEARED) == EPROTO);
		assert(!tx2_recycle_retire(&s, &t, DONE_PROOF));
		assert(s.retired == n + 1 && s.phase == TX2_RECYCLE_READY);
	}
}

static void
test_bad_iq(void)
{
	struct tx2_recycle s = fresh(), fork;
	struct tx2_recycle_ticket t;
	struct tx2_recycle_tx_sample r;

	assert(!tx2_recycle_stage(&s, tx(0), &t));
	assert(!tx2_recycle_post(&s, &t, tx(0), TX_PROOF));
	assert(!tx2_recycle_posted(&s, &t, 0));
	for (unsigned i = 0; i < 7; i++) {
		r = tx(1);
		switch (i) {
		case 0: r.control ^= 1; break;
		case 1: r.counts |= 1ULL << 54; break;
		case 2: r.packet++; break;
		case 3: r.counts++; break;
		case 4: r.bell = 1; break;
		case 5: r.bell ^= 1ULL << 32; break;
		case 6: r.bell += 2; break;
		}
		fork = s;
		assert(tx2_recycle_poll(&fork, r) == EPROTO);
	}
	r = tx(0);
	r.bell = tx(1).bell;
	assert(tx2_recycle_poll(&s, r) == EAGAIN);
	fork = s;
	assert(tx2_recycle_fail(&fork, ETIMEDOUT) == ETIMEDOUT);
	assert(tx2_recycle_poll(&fork, tx(1)) == EINVAL);
	r.bell = 1;
	assert(tx2_recycle_poll(&s, r) == EPROTO);
}

static void
test_boundaries(void)
{
	struct tx2_recycle s = { 0 };
	struct tx2_recycle_ticket t;
	struct tx2_recycle_tx_sample r = tx(0);
	uint64_t total, last = TX2_RECYCLE_LIMIT - 4096;

	assert(tx2_recycle_begin(&s, 0, 0x404006) == EINVAL);
	s = (struct tx2_recycle){ 0 };
	assert(tx2_recycle_begin(&s, 1, 0x404005) == EINVAL);
	s = (struct tx2_recycle){ 0 };
	r.packet = (1ULL << 36) - 1;
	assert(!tx2_recycle_begin(&s, 1, r.packet));
	assert(tx2_recycle_stage(&s, r, &t) == EOVERFLOW);
	s = fresh();
	s.retired = TX2_RECYCLE_LIMIT;
	assert(tx2_recycle_stage(&s, tx(s.retired), &t) == EOVERFLOW);
	s = fresh();
	s.oq[0] = (struct tx2_recycle_oq){ last, last, last, last };
	assert(!tx2_recycle_observe(&s, 0, rx(last, last + 1, last + 16)));
	receive(&s, 0, last);
	assert(tx2_recycle_credit(&s, 0, rx(last, last + 1, last + 16), &t) == EOVERFLOW);

	assert(tx2_recycle_simulate_wrap(UINT32_MAX, 0, 1, &total) && total == (1ULL << 32));
	assert(tx2_recycle_simulate_wrap(total - 16, 16, 32, &total) && total == (1ULL << 32) + 16);
	assert(!tx2_recycle_simulate_wrap(total, 15, 4096, &total));
	assert(!tx2_recycle_simulate_wrap(UINT64_MAX, 0, 1, &total));
	assert(!tx2_recycle_simulate_wrap(UINT32_MAX, 0, 0, &total));
	assert(!tx2_recycle_simulate_wrap(UINT32_MAX, 0, 4097, &total));
	assert(!tx2_recycle_simulate_wrap(UINT32_MAX, 0, 1, NULL));
}

static void
test_counter_floor(void)
{
	struct tx2_recycle_oq o = { 5, 3, 2, 1 };
	uint32_t min_count = 0;

	assert(!tx2_recycle_floor(&o, &min_count, 2));
	assert(tx2_recycle_floor(&o, &min_count, 3));
	assert(tx2_recycle_floor(&o, &min_count, 7ULL | (12ULL << 32)));
	assert(o.completed == 3 && o.fetched == 5 && min_count == 7);
	assert(!tx2_recycle_floor(&o, &min_count, 4));
	assert(!tx2_recycle_floor(&o, &min_count, 8ULL | (1ULL << 54)));
	assert(!tx2_recycle_floor(&o, &min_count, TX2_OQ_DESCS + 2));
	assert(min_count == 7 && tx2_recycle_floor(&o, &min_count, 7));
	assert(tx2_recycle_floor(&o, &min_count, TX2_OQ_DESCS + 1));
	assert(!tx2_recycle_floor(NULL, &min_count, 0));
	assert(!tx2_recycle_floor(&o, NULL, 0));
}

int
main(void)
{
	test_counter_floor();
	test_rollover();
	test_credits();
	test_bad_rx();
	test_iq();
	test_bad_iq();
	test_boundaries();
	return (0);
}
