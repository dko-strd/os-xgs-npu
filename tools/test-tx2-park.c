/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic post-drain OQ snapshots. No device or DMA access.
 */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "../contrib/octep_tx2/tx2_park.h"

#define Q       13U
#define BYTES   (4096U * 2048U)
#define LAP     (3U * 4096U)

static const struct tx2_frame_port copper = { .tag = 0x8446, .jack = 1 };
static const struct tx2_frame_port fiber = { .tag = 2, .jack = 10 };
static const uint8_t peer[6] = { 2, 0, 0, 0, 0, 2 };

/* Seed a previously cleaned prefix, then let finish observe late packets. */
static struct tx2_recycle
stopped(uint64_t returned, uint64_t clean, uint64_t completed, uint64_t fetched)
{
	struct tx2_recycle s = { 0 };
	struct tx2_recycle_rx_sample rx[16];
	struct tx2_recycle_tx_sample tx = {
		.counts = 2049, .packet = 0x404007 + 2049, .bell = 1ULL << 38,
		.control = TX2_RINGS_IN_CONFIG | TX2_IN_IDLE
	};

	assert(!tx2_recycle_begin(&s, 17, 0x404007));
	s.retired = 2049;
	s.oq[Q] = (struct tx2_recycle_oq){
		.returned = returned, .clean = clean, .completed = clean, .fetched = clean
	};
	for (unsigned i = 0; i < 16; i++)
		rx[i] = (struct tx2_recycle_rx_sample){ .bell = 4096 };
	rx[Q].counts = completed;
	rx[Q].bell = ((fetched & 4095) << 36) | (4096 + returned - fetched);
	assert(!tx2_recycle_finish(&s, tx, rx, 16));
	assert(s.phase == TX2_RECYCLE_STOPPED);
	return (s);
}

static void
test_counts(void)
{
	const uint64_t bell = 0x10000000fe0ULL, n = LAP + 1;
	struct tx2_recycle s = stopped(LAP - 16, LAP - 2, n, LAP + 16), bad;

	assert(tx2_park_oq(&s, Q, bell, n));
	assert(tx2_park_oq(&s, Q, bell, n | (0x3fffffULL << 32)));
	assert(!tx2_park_oq(&s, Q, bell, n | (1ULL << 54)));
	assert(!tx2_park_oq(&s, Q, bell, n - 1));
	assert(!tx2_park_oq(&s, Q, bell, n + 1));
	assert(!tx2_park_oq(&s, Q, bell, n & 4095));
	assert(!tx2_park_oq(&s, Q, bell + 14, n)); /* Cleaned is not credited. */
	assert(!tx2_park_oq(&s, Q, bell + (1ULL << 36) - 1, n)); /* New fetch. */
	assert(!tx2_park_oq(&s, Q, bell ^ (1ULL << 32), n));
	assert(!tx2_park_oq(&s, Q, bell ^ (1ULL << 63), n));
	assert(!tx2_park_oq(&s, Q, 0x1000000fe0ULL, n)); /* AOFF from completion. */
	assert(!tx2_park_oq(NULL, Q, bell, n));
	assert(!tx2_park_oq(&s, 16, bell, n));
	assert(tx2_park_oq(&s, 0, 4096, 0));
	assert(!tx2_park_oq(&s, 0, 4096, 1ULL << 32));
	assert(!tx2_park_oq(&s, 0, 0, 0));
	bad = s;
	bad.phase = TX2_RECYCLE_READY;
	assert(!tx2_park_oq(&bad, Q, bell, n));
	bad = s;
	bad.epoch = 0;
	assert(!tx2_park_oq(&bad, Q, bell, n));
	bad = s;
	bad.baseline = (1ULL << 36) - bad.retired;
	assert(!tx2_park_oq(&bad, Q, bell, n));
	bad = s;
	bad.oq[Q].clean = LAP - 17;
	assert(!tx2_park_oq(&bad, Q, bell, n));
	bad.oq[Q].clean = n + 1;
	assert(!tx2_park_oq(&bad, Q, bell, n));
	bad.oq[Q].returned = UINT64_MAX;
	assert(!tx2_park_oq(&bad, Q, bell, n));

	s = stopped(4096, 4096, 4096, 4096);
	assert(tx2_park_oq(&s, Q, 4096, 4096));
	assert(!tx2_park_oq(&s, Q, 4096, 0));
	s = stopped(0, 0, 0, 3071);
	assert(tx2_park_oq(&s, Q, (3071ULL << 36) | 1025, 0));
	s.oq[Q].fetched++;
	assert(!tx2_park_oq(&s, Q, (3072ULL << 36) | 1024, 0));
	s = stopped(0xeffff000, 0xeffff002, 0xeffff002, 0xeffff010);
	assert(tx2_park_oq(&s, Q, 0x10000000ff0ULL, 0xeffff002));
	s.oq[Q].returned++;
	assert(!tx2_park_oq(&s, Q, 0x10000000ff1ULL, 0xeffff002));
}

static void
frame(uint8_t *p, const struct tx2_frame_port *port, unsigned type, unsigned length)
{
	uint8_t *f = p + TX2_FRAME_RX_PREFIX;

	memset(p, 0, 2048);
	p[6] = (length + 74) >> 8;
	p[7] = length + 74;
	p[10] = 12; /* Both checksum status bits are allowed. */
	p[14] = 3;
	p[15] = 0x80;
	p[16] = port->tag >> 8;
	p[17] = port->tag;
	memcpy(p + 18, (const uint8_t[]){ 0xa2, 0x99, 0x43, 0xb4 }, 4);
	f[0] = 2;
	f[5] = 1;
	memcpy(f + 6, peer, 6);
	f[12] = type >> 8;
	f[13] = type;
	p[1601] = 0x5a; /* Inside the advertised buffer, beyond the packet. */
}

static void
test_wrap(uint8_t *buf)
{
	struct tx2_recycle s = stopped(LAP - 16, LAP - 2, LAP + 1, LAP + 16);
	struct tx2_park_report m;
	uint8_t *a = buf + 4094 * 2048, *b = a + 2048;

	frame(a, &copper, 0x0806, 60);
	frame(b, &copper, 0x0800, 1514);
	frame(buf, &copper, 0x86dd, 60);
	assert(!tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m));
	assert(m.packets == 3 && m.ip4 == 1 && m.arp == 1 && m.ip6 == 1 && m.empty == 4093);
	assert(m.last_q == Q && !m.last_slot && m.last_len == 134 && m.last_header_ok &&
	    m.last_tag_ok && m.last_peer_ok && m.last_tail_ok);
	assert(a[7] == 134 && b[1601] == 0x5a && buf[94] == 0x86 && s.oq[Q].clean == LAP - 2);

	/* A hole or a bad frame in the middle must not be skipped. */
	memset(b, 0, 2048);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
	assert(m.last_slot == 4095 && m.packets == 1 && !m.last_len && !m.last_header_ok && !m.last_peer_ok);
	frame(b, &fiber, 0x0800, 60);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
	assert(m.last_header_ok && !m.last_tag_ok && m.last_slot == 4095);
	frame(b, &copper, 0x0800, 60);
	buf[88 + 5]++;
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
	assert(!m.last_slot && m.packets == 2 && !m.last_peer_ok && m.last_tag_ok);
	buf[88 + 5]--;
	for (unsigned i = 0; i < 3; i++) {
		unsigned j = (unsigned[]){ 1602, 1607, 2047 }[i];

		a[j] = 1;
		assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
		assert(!m.last_tail_ok && m.last_peer_ok && m.last_slot == 4094);
		a[j] = 0;
	}
	/* Cleared but uncredited, prefetched only, never fetched. */
	for (unsigned i = 0; i < 3; i++) {
		unsigned slot = (unsigned[]){ 4093, 1, 16 }[i];
		uint8_t *p = buf + slot * 2048;

		p[2047] = 1;
		assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
		assert(m.last_slot == slot && m.packets == 3 && !m.last_len && !m.last_tag_ok &&
		    !m.last_header_ok && !m.last_peer_ok && !m.last_tail_ok && p[2047] == 1);
		p[2047] = 0;
	}
	memset(a, 0, 4096);
	memset(buf, 0, 2048);
}

static void
test_destinations(void)
{
	uint8_t f[64] = { [12] = 8, [13] = 6 };
	uint8_t other[6] = { 2, 0, 0, 0, 0, 3 };
	uint8_t zero[6] = { 0 };

	memcpy(f, peer, 6);
	assert(tx2_sources_destination(peer, f, sizeof(f)));
	assert(!tx2_sources_destination(peer, NULL, 60));
	assert(!tx2_sources_destination(peer, f, 59));
	assert(!tx2_sources_destination(other, f, sizeof(f)));
	memset(f, 255, 6);
	assert(tx2_sources_destination(other, f, sizeof(f)));
	assert(!tx2_sources_destination(NULL, f, sizeof(f)));
	assert(!tx2_sources_destination(zero, f, sizeof(f)));
	assert(!tx2_sources_destination(f, f, sizeof(f)));
	f[0] = f[1] = 0x33;
	assert(!tx2_sources_destination(peer, f, sizeof(f)));
	f[12] = 0x86;
	f[13] = 0xdd;
	f[14] = 0x60;
	f[38] = 0xff;
	memcpy(f + 50, f + 2, 4);
	assert(tx2_sources_destination(peer, f, sizeof(f)));
	f[53] ^= 1;
	assert(!tx2_sources_destination(peer, f, sizeof(f)));
}

static void
test_shared_ring(uint8_t *buf)
{
	struct tx2_recycle s = stopped(LAP - 16, LAP - 1, LAP + 1, LAP + 16);
	struct tx2_park_report m;
	struct tx2_frame_rx rx;
	struct tx2_sources map = {
		.binding = { .count = 2, .ports = { fiber, copper } },
		.peer = { [0] = { 2, 0, 0, 0, 0, 2 }, [9] = { 2, 0, 0, 0, 0, 3 } }
	};
	uint8_t *p = buf + BYTES - 2048;

	/* Ingress order, queue, binding order and jack numbers are independent. */
	frame(p, &copper, 0x0806, 60);
	frame(buf, &fiber, 0x86dd, 100);
	assert(tx2_sources_peer(&map, &copper) == map.peer[0]);
	assert(tx2_sources_peer(&map, &fiber) == map.peer[9]);
	assert(!tx2_sources_peer(&map, &(struct tx2_frame_port){ .jack = 1, .tag = 2 }));
	assert(!tx2_sources_peer(&map, &(struct tx2_frame_port){ .jack = 10, .tag = 0x8446 }));
	assert(!tx2_sources_peer(&map, NULL));
	assert(!tx2_sources_peer(NULL, &copper));
	assert(tx2_sources_rx(&map, p, 1602, &rx) && rx.jack == 1);
	assert(!tx2_sources_rx(&map, buf, 1602, &rx) && !rx.frame && !rx.jack && !rx.length);
	assert(tx2_park_sources(&s, Q, buf, BYTES, &map, &m) == EPROTO);
	assert(m.packets == 1 && m.last_slot == 0 && m.last_tag_ok && !m.last_peer_ok);
	memcpy(buf + TX2_FRAME_RX_PREFIX + 6, map.peer[9], 6);
	assert(tx2_sources_rx(&map, buf, 1602, &rx) && rx.jack == 10 && rx.length == 100);
	assert(!tx2_park_sources(&s, Q, buf, BYTES, &map, &m));
	assert(m.packets == 2 && m.empty == 4094 && m.arp == 1 && m.ip6 == 1);
	assert(tx2_park_sources(&s, Q, buf, BYTES, &map, (void *)&map) == EINVAL);
	assert(tx2_park_sources(&s, Q, buf, BYTES, NULL, &m) == EINVAL);
	assert(!tx2_sources_rx(&map, p, 1602, NULL));
	assert(!tx2_sources_rx(NULL, buf, 1602, &rx));
	assert(!tx2_sources_rx(&map, p, 2048, &rx));
	/* A single test peer can be moved. The tag must still select the jack. */
	memcpy(map.peer[9], peer, 6);
	memcpy(buf + TX2_FRAME_RX_PREFIX + 6, peer, 6);
	assert(tx2_sources_rx(&map, buf, 1602, &rx) && rx.jack == 10);
	assert(tx2_sources_rx(&map, p, 1602, &rx) && rx.jack == 1);
	assert(!tx2_park_sources(&s, Q, buf, BYTES, &map, &m));
	map.binding.ports[0].tag = 3;
	assert(!tx2_sources_valid(&map));
	map.binding.ports[0] = copper;
	assert(!tx2_sources_valid(&map));
	map.binding.ports[0] = fiber;
	map.peer[9][0] = 3;
	assert(!tx2_sources_valid(&map));
	memset(map.peer[9], 0, 6);
	assert(!tx2_sources_valid(&map));
	map.binding.count = 1;
	assert(!tx2_sources_valid(&map));
	map.binding.ports[0] = copper;
	assert(tx2_sources_valid(&map));
	assert(!tx2_sources_rx(&map, buf, 1602, &rx));
	map.peer[9][5] = 2;
	assert(!tx2_sources_valid(&map));
	map.binding.count = 13;
	assert(!tx2_sources_valid(&map));
	memset(p, 0, 2048);
	memset(buf, 0, 2048);
}

static void
test_frame(uint8_t *buf)
{
	struct tx2_recycle s = stopped(0, 0, 1, 16);
	struct tx2_park_report m;
	static const unsigned corrupt[] = { 0, 8, 18, 19, 20, 21, 34, 35, 94 };

	frame(buf, &fiber, 0x0806, 60);
	assert(!tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m));
	assert(m.arp == 1 && m.empty == 4095);
	for (unsigned i = 0; i < sizeof(corrupt) / sizeof(*corrupt); i++) {
		buf[corrupt[i]] ^= 1;
		assert(tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m) == EPROTO);
		assert(!m.last_slot && !m.packets);
		if (!i)
			assert(!m.last_len);
		if (i == 1)
			assert(!m.last_header_ok);
		buf[corrupt[i]] ^= 1;
	}
	frame(buf, &fiber, 0x0806, 59);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m) == EPROTO);
	frame(buf, &fiber, 0x8100, 1518);
	buf[97] = 1;
	buf[98] = 0x86;
	buf[99] = 0xdd;
#ifdef TX2_VLAN
	assert(!tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m));
	assert(m.ip6 == 1 && m.packets == 1);
#else
	assert(tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m) == EPROTO);
#endif
	buf[97] = 0;
	assert(tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m) == EPROTO);
	memset(buf, 0, 2048);
}

static void
test_backlog(uint8_t *buf)
{
	/* Largest permitted late interval, near the hardware count limit. */
	uint64_t clean = 0xefffeff8;
	struct tx2_recycle s = stopped(clean, clean, clean + 3071, clean + 3071);
	struct tx2_park_report m;

	for (unsigned i = 0; i < 3071; i++)
		frame(buf + ((4088 + i) % 4096) * 2048, &fiber, 0x0800, 60);
	assert(!tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m));
	assert(m.packets == 3071 && m.ip4 == 3071 && m.empty == 1025 && m.last_slot == 3062);
	buf[3062 * 2048 + 1602] = 1;
	assert(tx2_park_memory(&s, Q, buf, BYTES, &fiber, peer, &m) == EPROTO);
	assert(m.packets == 3070 && m.last_slot == 3062 && !m.last_tail_ok);
	memset(buf, 0, BYTES);
}

static void
test_empty(uint8_t *buf)
{
	struct tx2_recycle s = stopped(LAP - 1, LAP, LAP, LAP + 16);
	struct tx2_park_report m;
	struct tx2_frame_port wrong = { .jack = 2, .tag = 0x8446 };
	uint8_t zero[6] = { 0 };

	assert(!tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m));
	assert(m.empty == 4096 && !m.packets && m.last_slot == 4096);
	frame(buf, &copper, 0x0806, 60);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EPROTO);
	assert(!m.last_slot && !m.packets && !m.last_len && buf[7] == 134);
	memset(buf, 0, 2048);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &wrong, peer, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, zero, &m) == EINVAL);
	zero[0] = 1;
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, zero, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, NULL, BYTES, &copper, peer, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, NULL, peer, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, NULL, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, NULL) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES - 1, &copper, peer, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, 2 * BYTES, &copper, peer, &m) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, (void *)(buf + 7)) == EINVAL);
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, (void *)&s) == EINVAL);
	assert(!tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m));
	s.phase = TX2_RECYCLE_FAILED;
	assert(tx2_park_memory(&s, Q, buf, BYTES, &copper, peer, &m) == EINVAL);
}

int
main(void)
{
	uint8_t *raw = calloc(1, BYTES + 1);

	assert(raw != NULL);
	test_counts();
	test_wrap(raw + 1);
	test_destinations();
	test_shared_ring(raw + 1);
	test_frame(raw + 1);
	test_backlog(raw + 1);
	test_empty(raw + 1);
	free(raw);
	return (0);
}
