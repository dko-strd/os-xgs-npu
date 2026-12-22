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

#include "../contrib/octep_tx2/tx2_link_state.h"

static struct tx2_nwa_init list = { .count = 18, .mux_count = 1 };
static struct tx2_attr_set inventory = {
	.attempted = true, .valid = true, .length = { 16, 12, 12, 20 },
	.requests = 48, .receipts = 48, .released = 48, .completed = 48
};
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

enum fault {
	NONE, POST, TIMEOUT, MOVED, REFUSED, MARKER, SHORT, LARGE, LOST, UNRELEASED,
	WRONG_MAC, NO_RISE, OTHER, CHANGED_ONLY_STATE, HALF, NO_STATE, BASELINE
};

struct mock {
	struct tx2_link_state s;
	enum fault fault;
	enum { IDLE, SENT, HELD, ACKED } phase;
	unsigned sets, gets, receipts, released;
	uint32_t response[5], length;
};

static int
check(void *arg)
{
	struct mock *m = arg;

	assert(m->phase == IDLE || m->phase == HELD);
	return (0);
}

static int
read_word(void *arg, unsigned off, uint32_t *value)
{
	struct mock *m = arg;

	assert(m->phase == IDLE || m->phase == HELD);
	switch (off) {
	case TX2_MB_STATUS: *value = m->phase == HELD; break;
	case TX2_MB_TURN:
		*value = m->phase == IDLE ? 2 : m->fault == MOVED ? 0 : 1;
		break;
	case TX2_MB_REPLY_LEN: *value = m->phase == HELD ? m->length : 0; break;
	default:
		assert(m->phase == HELD && off >= TX2_GET_REPLY && off % 4 == 0);
		assert(off - TX2_GET_REPLY < m->length && off - TX2_GET_REPLY < sizeof(m->response));
		assert(m->fault != SHORT && m->fault != LARGE);
		*value = m->response[(off - TX2_GET_REPLY) / 4];
	}
	return (0);
}

static int
post(void *arg, const uint32_t *msg)
{
	struct mock *m = arg;
	uint32_t expected[8] = { 3, 0, 0x8446 };

	assert(m->phase == IDLE);
	switch (m->s.last) {
	case TX2_P1_MTU: expected[1] = 2; expected[4] = 1500; break;
	case TX2_P1_MAC:
		expected[1] = 3;
		memcpy(&expected[4], inventory.ports[0].mac, 6);
		break;
	case TX2_P1_UP: expected[4] = 1; break;
	case TX2_P1_TX:
		assert(m->s.peer && m->s.matched && m->gets == 49);
		expected[4] = 3;
		break;
	case TX2_P1_STOP: expected[4] = 2; break;
	case TX2_P1_DOWN: break;
	default: assert(0);
	}
	assert(memcmp(msg, expected, sizeof(expected)) == 0);
	m->sets++;
	m->phase = SENT;
	m->response[0] = m->fault == MARKER ? 0x15 : 0x14;
	m->response[1] = m->fault == REFUSED;
	m->length = m->fault == SHORT ? 4 : m->fault == LARGE ? 264 : 8;
	return (m->fault == POST ? EIO : 0);
}

static int
send_get(void *arg, uint16_t tag, unsigned attr)
{
	struct mock *m = arg;
	unsigned slot;

	assert(m->phase == IDLE && m->gets < 49 && m->sets == 3);
	memset(m->response, 0, sizeof(m->response));
	m->response[0] = 0x14;
	if (m->gets == 0) {
		assert(attr == 3 && tag == 0x8446);
		m->length = 16;
		memcpy(&m->response[2], inventory.ports[0].mac, 6);
		if (m->fault == WRONG_MAC)
			m->response[2] ^= 2;
	} else {
		bool after = m->gets > 24;
		bool rise = after && m->fault != NO_RISE;

		slot = (m->gets - 1) % 12;
		assert(tag == tx2_ports_hypothesis[slot]);
		if ((m->gets - 1) % 24 < 12) {
			assert(attr == TX2_GET_STATE);
			m->length = 12;
			m->response[2] = slot == 0 && m->fault != NO_STATE &&
			    (m->fault != CHANGED_ONLY_STATE || after);
		} else {
			assert(attr == TX2_GET_KSETTINGS);
			m->length = 20;
			m->response[2] = slot < 8;
			if (slot >= 8) {
				m->response[3] = 10000;
				m->response[4] = 1;
			} else if ((rise && slot == 0 && m->fault != CHANGED_ONLY_STATE) ||
			    (rise && slot == 1 && m->fault == OTHER) ||
			    (!after && slot == 0 && m->fault == BASELINE)) {
				m->response[3] = 1000;
				m->response[4] = m->fault != HALF;
			}
		}
	}
	m->phase = SENT;
	m->gets++;
	return (0);
}

static int
wait_for(void *arg, uint32_t expected)
{
	struct mock *m = arg;

	if (expected == 1) {
		assert(m->phase == SENT);
		if (m->fault == TIMEOUT)
			return (ETIMEDOUT);
		m->phase = HELD;
	} else {
		assert(expected == 0 && m->phase == ACKED);
		if (m->fault == UNRELEASED)
			return (ETIMEDOUT);
		m->phase = IDLE;
		m->released++;
	}
	return (0);
}

static int
receipt(void *arg)
{
	struct mock *m = arg;

	assert(m->phase == HELD);
	m->phase = ACKED;
	m->receipts++;
	return (m->fault == LOST ? EIO : 0);
}

static int
run(struct mock *m, enum tx2_p1_action action)
{
	static const struct tx2_attr_ops ops = {
		.check = check, .read = read_word, .send = send_get,
		.wait = wait_for, .receipt = receipt
	};
	int error;

	if (!tx2_p1_allowed(&m->s, action))
		return (EBUSY);
	error = tx2_p1_run(&m->s, action, action == TX2_P1_EPOCH ? 77 : 1,
	    &list, &inventory, &ops, post, m);
	return (tx2_p1_finish(&m->s, error));
}

static void
no_proof(const struct mock *m)
{
	struct tx2_lif_evidence proof = { .target_epoch = 77, .unique_mac = 1 };

	assert(tx2_p1_proof(&m->s, &proof) == EPERM);
	assert(proof.target_epoch == 0 && proof.unique_mac == 0 && proof.mac[0] == 0);
}

static void
check_happy_path(void)
{
	struct mock m = { 0 }, copy;
	struct tx2_lif_evidence proof;

	assert(run(&m, TX2_P1_UP) == EBUSY);
	assert(tx2_p1_run(&m.s, TX2_P1_EPOCH, 0, &list, &inventory, NULL, NULL, NULL) == EINVAL);
	for (unsigned i = TX2_P1_EPOCH; i <= TX2_P1_TX; i++) {
		no_proof(&m);
		if (i >= TX2_P1_GETMAC) {
			copy = m;
			assert(run(&copy, TX2_P1_STOP) == 0);
			assert(run(&copy, TX2_P1_DOWN) == 0);
			no_proof(&copy);
		}
		assert(run(&m, i) == 0);
		assert(run(&m, i) == EBUSY);
	}
	assert(m.sets == 4 && m.gets == 49 && m.receipts == 53 && m.released == 53);
	assert(tx2_p1_proof(&m.s, &proof) == 0 && tx2_lif_evidence_valid(&proof));
	assert(proof.target_epoch == 77 && proof.jack == 1 && proof.tag == 0x8446);
	assert(memcmp(proof.mac, inventory.ports[0].mac, 6) == 0);
	copy = m;
	copy.s.scan.sample[1].ports[2].state = 1;
	no_proof(&copy);
	copy = m;
	copy.s.scan.sample[1].ports[0].speed = 0;
	no_proof(&copy);
	copy = m;
	copy.s.mac.ports[0].mac[4] ^= 1;
	no_proof(&copy);
	copy = m;
	copy.s.peer = false;
	no_proof(&copy);
	copy = m;
	copy.s.released--;
	no_proof(&copy);
	assert(run(&m, TX2_P1_STOP) == 0);
	no_proof(&m);
	assert(run(&m, TX2_P1_DOWN) == 0 && m.s.next == TX2_P1_DONE);
	assert(run(&m, TX2_P1_EPOCH) == EBUSY && m.sets == 6);
}

static void
check_failures(void)
{
	for (enum fault f = POST; f <= BASELINE; f++) {
		struct mock m = { .fault = f };

		assert(run(&m, TX2_P1_EPOCH) == 0);
		if (f < WRONG_MAC) {
			assert(run(&m, TX2_P1_MTU) != 0 && m.s.next == TX2_P1_FAILED);
			assert(m.sets == 1 && m.gets == 0);
			assert(m.receipts == (unsigned)(f > MOVED));
			assert(m.released == (unsigned)(f > MOVED && f < LOST));
		} else {
			assert(run(&m, TX2_P1_MTU) == 0);
			assert(run(&m, TX2_P1_MAC) == 0);
			assert(run(&m, TX2_P1_UP) == 0);
			if (f == WRONG_MAC) {
				assert(run(&m, TX2_P1_GETMAC) == EPROTO && m.s.next == TX2_P1_FAILED);
			} else {
				assert(run(&m, TX2_P1_GETMAC) == 0);
				if (f == BASELINE)
					assert(run(&m, TX2_P1_BEFORE) == ENOLINK);
				else {
					assert(run(&m, TX2_P1_BEFORE) == 0);
					assert(run(&m, TX2_P1_AFTER) == ENOLINK);
				}
				assert(m.s.next == TX2_P1_STOP && !m.s.peer);
				assert(run(&m, TX2_P1_STOP) == 0 && run(&m, TX2_P1_DOWN) == 0);
			}
		}
		no_proof(&m);
		assert(run(&m, TX2_P1_MTU) == EBUSY && run(&m, TX2_P1_PEER) == EBUSY);
		assert(run(&m, TX2_P1_TX) == EBUSY);
	}
}

int
main(void)
{
	setup();
	check_happy_path();
	check_failures();
	return (0);
}
