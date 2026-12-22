/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic ingress through the FreeBSD stack in one isolated guest.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/epoch.h>
#include <sys/lock.h>
#include <sys/mbuf.h>
#include <sys/module.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <machine/atomic.h>
#include <net/if.h>
#include <net/if_var.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/ethernet.h>

#include "tx2_native.h"

#if !defined(__amd64__) || __FreeBSD_version != 1501000
#error "Only the lab amd64 kernel is supported for this test"
#endif

static struct sx guest_lock;
SX_SYSINIT(guest_sx, &guest_lock, "tx2 guest");
#define REQUIRE(x) do {								\
	if (!(x)) {								\
		printf("tx2_guest_native failed at line %d\n", __LINE__);		\
		return (EINVAL);						\
	}									\
} while (0)

/* A host with an Ethernet attachment is outside this test, even if down. */
static int
check_interface(if_t ifp, void *arg __unused)
{
	if (if_gettype(ifp) == IFT_LOOP)
		return (0);
	return (if_gettype(ifp) == IFT_ETHER || (if_getflags(ifp) & IFF_UP) ? EBUSY : 0);
}

static int
guest_check(void)
{
	struct epoch_tracker et;
	int error;

	if (vm_guest != VM_GUEST_KVM || (boothowto & RB_SINGLE) == 0 ||
	    strcmp(version, "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP\n") != 0)
		return (ENXIO);
	NET_EPOCH_ENTER(et);
	error = if_foreach(check_interface, NULL);
	NET_EPOCH_EXIT(et);
	return (error);
}

/* Fixed peer frames, including IP and transport checksums. The TCP SYN
 * and UDP datagram target unused ports in the isolated guest. */
static const uint8_t peer_arp[] = {
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06,
	0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02,
	0xc0, 0x00, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x00, 0x02, 0x01,
};
static const uint8_t peer_echo4[] = {
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x00,
	0x45, 0x00, 0x00, 0x24, 0x00, 0x01, 0x00, 0x00, 0x40, 0x01, 0xf6, 0xd4, 0xc0, 0x00,
	0x02, 0x02, 0xc0, 0x00, 0x02, 0x01, 0x08, 0x00, 0x88, 0x5d, 0x00, 0x02, 0x00, 0x07,
	0x54, 0x58, 0x32, 0x67, 0x75, 0x65, 0x73, 0x74,
};
static const uint8_t peer_tcp[] = {
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x00,
	0x45, 0x00, 0x00, 0x28, 0x00, 0x01, 0x00, 0x00, 0x40, 0x06, 0xf6, 0xcb, 0xc0, 0x00,
	0x02, 0x02, 0xc0, 0x00, 0x02, 0x01, 0xa0, 0x28, 0xa7, 0xf8, 0x00, 0x00, 0x01, 0x20,
	0x00, 0x00, 0x00, 0x00, 0x50, 0x02, 0x10, 0x00, 0xd2, 0x9d, 0x00, 0x00,
};
static const uint8_t peer_udp[] = {
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x00,
	0x45, 0x00, 0x00, 0x24, 0x00, 0x01, 0x00, 0x00, 0x40, 0x11, 0xf6, 0xc4, 0xc0, 0x00,
	0x02, 0x02, 0xc0, 0x00, 0x02, 0x01, 0xa0, 0x29, 0xa7, 0xf9, 0x00, 0x10, 0xc4, 0x0d,
	0x54, 0x58, 0x32, 0x67, 0x75, 0x65, 0x73, 0x74,
};
static const uint8_t peer_solicit[] = {
	0x33, 0x33, 0xff, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x86, 0xdd,
	0x60, 0x00, 0x00, 0x00, 0x00, 0x20, 0x3a, 0xff, 0x20, 0x01, 0x0d, 0xb8, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0x02, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xff, 0x00, 0x00, 0x01, 0x87, 0x00,
	0x1c, 0x25, 0x00, 0x00, 0x00, 0x00, 0x20, 0x01, 0x0d, 0xb8, 0x00, 0x01, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x02, 0x00, 0x00, 0x00,
	0x00, 0x02,
};
static const uint8_t peer_echo6[] = {
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x86, 0xdd,
	0x60, 0x00, 0x00, 0x00, 0x00, 0x10, 0x3a, 0xff, 0x20, 0x01, 0x0d, 0xb8, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x20, 0x01, 0x0d, 0xb8,
	0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00,
	0xb4, 0x9b, 0x00, 0x02, 0x00, 0x07, 0x54, 0x58, 0x32, 0x67, 0x75, 0x65, 0x73, 0x74,
};

static struct tx2_native ports[2], duplicate;
static struct tx2_port_bindings binding;
static const uint8_t mac[2][6] = { { 2, 0, 0, 0, 0, 1 }, { 2, 0, 0, 0, 0, 3 } };
static struct tx2_native_frame out;
static unsigned completed;
static bool ready;
static uint8_t slot[TX2_FRAME_RX_CAPACITY];

static int
attach(void)
{
	struct tx2_nwa_init list = { .count = 12, .mux_count = 1 };
	struct tx2_port_measurement witness[2] = { { 1, 0x8446, 1 }, { 2, 0x8546, 1 } };
	struct tx2_frame_port bad = { .jack = 2, .tag = 0x8446 };

	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag = tx2_ports_hypothesis[i];
		list.ports[i].flags = 1;
	}
	REQUIRE(tx2_ports_bind(&list, witness, 2, &binding) == TX2_PORTS_OK);
	REQUIRE(tx2_native_attach(&duplicate, &bad, mac[0]) == EINVAL);
	for (unsigned i = 0; i < 2; i++) {
		if (i == 1)
			REQUIRE(tx2_native_attach(&duplicate, &binding.ports[i], mac[0]) == EEXIST);
		REQUIRE(tx2_native_attach(&ports[i], &binding.ports[i], mac[i]) == 0);
		REQUIRE(tx2_native_attach(&duplicate, &binding.ports[i], mac[i]) == EEXIST);
		REQUIRE(tx2_native_link(&ports[i], 1000) == ENETDOWN);
		REQUIRE(tx2_native_enable(&ports[i], sbinuptime()) == ETIMEDOUT);
		REQUIRE(tx2_native_enable(&ports[i], sbinuptime() + 40 * SBT_1S) == 0);
		REQUIRE(tx2_native_link(&ports[i], 1000) == EINPROGRESS);
		REQUIRE(tx2_native_detach(&ports[i]) == EBUSY);
	}
	return (0);
}

static int
ingress(unsigned i, const uint8_t *peer, size_t n)
{
	static const uint8_t prefix[] = {
		[14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4
	};

	memset(slot, 0, sizeof(slot));
	memcpy(slot, prefix, sizeof(prefix));
	slot[7] = TX2_FRAME_RX_PREFIX - 8 + MAX(n, TX2_FRAME_MIN);
	memcpy(slot + TX2_FRAME_RX_PREFIX, peer, n);
	return (tx2_native_rx(&ports[i], slot, sizeof(slot)));
}

/* A real mbuf submitted to the second port. Overrun must drop the new
 * frame. Check wraparound and ordering before testing the admin purge.
 */
static int
submit(if_t ifp, uint8_t seq)
{
	struct mbuf *m;
	uint8_t *frame;

	m = m_gethdr(M_NOWAIT, MT_DATA);
	if (m == NULL)
		return (ENOMEM);
	m->m_len = m->m_pkthdr.len = 60;
	frame = mtod(m, uint8_t *);
	memset(frame, 0, 60);
	memcpy(frame, peer_arp + 6, 6);
	memcpy(frame + 6, mac[1], 6);
	frame[12] = 8;
	frame[55] = seq;
	return (if_transmit(ifp, m));
}

static int
fifo(if_t second)
{
	struct tx2_native_status s;

	REQUIRE(tx2_native_link(&ports[0], 1000) == 0);
	REQUIRE(tx2_native_link(&ports[1], 1000) == 0);
	REQUIRE(ingress(1, peer_arp, sizeof(peer_arp)) == EPROTO);
	for (unsigned i = 0; i < TX2_NATIVE_DEPTH; i++)
		REQUIRE(submit(second, i) == 0);
	REQUIRE(submit(second, 99) == ENOBUFS);
	tx2_native_status(&ports[1], &s);
	REQUIRE(s.admin && s.link && s.queued == TX2_NATIVE_DEPTH && s.dropped == 1);
	for (unsigned i = 0; i < 10; i++) {
		REQUIRE(tx2_native_take(&ports[1], &out) == 0 && out.frame[55] == i);
		REQUIRE(submit(second, TX2_NATIVE_DEPTH + i) == 0);
	}
	for (unsigned i = 10; i < TX2_NATIVE_DEPTH + 10; i++) {
		REQUIRE(tx2_native_take(&ports[1], &out) == 0 && out.frame[55] == i);
		REQUIRE(out.length == 60 && out.port.tag == 0x8546 && out.port.jack == 2);
	}
	REQUIRE(tx2_native_take(&ports[1], &out) == EAGAIN && out.length == 0);
	REQUIRE(submit(second, 12) == 0);
	return (0);
}

static int
admin_check(if_t second)
{
	struct tx2_native_status s;

	tx2_native_status(&ports[1], &s);
	REQUIRE(s.admin && !s.link && s.queued == 0 && s.dropped == 2);
	REQUIRE(tx2_native_take(&ports[1], &out) == ENETDOWN);
	REQUIRE(submit(second, 1) == ENETDOWN);
	REQUIRE(tx2_native_link(&ports[1], 1000) == 0);
	REQUIRE(submit(second, 1) == 0);
	REQUIRE(tx2_native_link(&ports[1], 0) == 0);
	tx2_native_status(&ports[1], &s);
	REQUIRE(s.admin && !s.link && s.queued == 0 && s.dropped == 3);
	REQUIRE(tx2_native_link(&ports[1], 1000) == 0);
	return (0);
}

static int
response(const uint8_t *peer, size_t n, unsigned type, unsigned code)
{
	const uint8_t *f = out.frame;
	int error;

	REQUIRE(ingress(0, peer, n) == 0);
	for (unsigned i = 0; i < 100; i++) {
		error = tx2_native_take(&ports[0], &out);
		if (error == EAGAIN) {
			pause("tx2peer", MAX(1, hz / 100));
			continue;
		}
		REQUIRE(error == 0 && out.port.jack == 1 && out.port.tag == 0x8446);
		REQUIRE(out.length >= 60 && memcmp(f + 6, mac[0], 6) == 0);
		if (memcmp(f, peer_arp + 6, 6) != 0)
			continue;
		if (type == 0)
			REQUIRE(f[12] == 8 && f[13] == 6 && f[21] == 2 &&
			    memcmp(f + 28, peer + 38, 4) == 0 && memcmp(f + 38, peer + 28, 4) == 0);
		else if (type == 58)
			REQUIRE(f[12] == 0x86 && f[13] == 0xdd && f[20] == 58 && f[54] == code &&
			    memcmp(f + 38, peer + 22, 16) == 0);
		else {
			REQUIRE(f[12] == 8 && f[13] == 0 && f[23] == type &&
			    memcmp(f + 26, peer + 30, 4) == 0 && memcmp(f + 30, peer + 26, 4) == 0);
			if (type == 6)
				REQUIRE(f[47] == 0x14 && memcmp(f + 34, peer + 36, 2) == 0 &&
				    memcmp(f + 36, peer + 34, 2) == 0);
			else if (code == 3)
				REQUIRE(f[34] == 3 && f[35] == 3 && out.length >= 70 &&
				    memcmp(f + 62, peer + 34, 8) == 0);
			else
				REQUIRE(f[34] == 0 && memcmp(f + 38, peer + 38, 12) == 0);
		}
		return (0);
	}
	return (ETIMEDOUT);
}

static int
stack_check(void)
{
	struct tx2_native_status s;

	REQUIRE(response(peer_arp, sizeof(peer_arp), 0, 0) == 0);
	REQUIRE(response(peer_echo4, sizeof(peer_echo4), 1, 0) == 0);
	REQUIRE(response(peer_tcp, sizeof(peer_tcp), 6, 0) == 0);
	REQUIRE(response(peer_udp, sizeof(peer_udp), 1, 3) == 0);
	REQUIRE(response(peer_solicit, sizeof(peer_solicit), 58, 136) == 0);
	REQUIRE(response(peer_echo6, sizeof(peer_echo6), 58, 129) == 0);
	tx2_native_status(&ports[0], &s);
	REQUIRE(s.rx == 6 && s.tx >= 6);
	tx2_native_status(&ports[1], &s);
	REQUIRE(s.rx == 0);
	for (unsigned i = 0; i < 2; i++)
		REQUIRE(tx2_native_stop(&ports[i]) == 0);
	return (0);
}

static int
stopped(void)
{
	struct tx2_native_status s;

	for (unsigned i = 0; i < 2; i++) {
		tx2_native_status(&ports[i], &s);
		REQUIRE(s.stopped && !s.admin && !s.link && !s.enabled && !s.queued);
		REQUIRE(tx2_native_enable(&ports[i], sbinuptime() + SBT_1S) == EALREADY);
		REQUIRE(tx2_native_take(&ports[i], &out) == ENETDOWN);
	}
	REQUIRE(tx2_native_attach(&duplicate, &binding.ports[0], mac[0]) == EEXIST);
	return (0);
}

static int
replacement(void)
{
	if_t old = ifunit_ref("trial0");
	bool down;

	REQUIRE(old != NULL);
	down = !(if_getflags(old) & IFF_UP) && !(if_getdrvflags(old) & IFF_DRV_RUNNING) &&
	    if_getlinkstate(old) == LINK_STATE_DOWN && if_getbaudrate(old) == 0;
	if_rele(old);
	REQUIRE(down);
	REQUIRE(tx2_native_attach(&duplicate, &binding.ports[0], mac[0]) == 0);
	REQUIRE(tx2_native_enable(&duplicate, sbinuptime() + SBT_1S) == 0);
	return (0);
}

static int
finish(void)
{
	struct tx2_native_status s;

	REQUIRE(tx2_native_link(&duplicate, 1000) == 0);
	pause("tx2expiry", hz + hz / 4);
	REQUIRE(tx2_native_take(&duplicate, &out) == ETIMEDOUT);
	tx2_native_status(&duplicate, &s);
	REQUIRE(!s.enabled && !s.link && !s.queued);
	REQUIRE(tx2_native_enable(&duplicate, sbinuptime() + SBT_1S) == EALREADY);
	REQUIRE(tx2_native_stop(&duplicate) == 0);
	REQUIRE(tx2_native_detach(&duplicate) == 0);
	for (unsigned i = 0; i < 2; i++) {
		REQUIRE(tx2_native_detach(&ports[i]) == 0);
		REQUIRE(ports[i].state == NULL);
	}
	REQUIRE(tx2_native_attach(&ports[0], &binding.ports[0], mac[0]) == 0);
	REQUIRE(tx2_native_stop(&ports[0]) == 0);
	REQUIRE(tx2_native_detach(&ports[0]) == 0);
	return (0);
}

static int
guest_step(SYSCTL_HANDLER_ARGS)
{
	if_t second;
	int error, step = 0;

	error = sysctl_handle_int(oidp, &step, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&guest_lock);
	if (!ready || step <= 0 || (unsigned)step != completed + 1 || step > 6)
		error = EINVAL;
	else if (step <= 2) {
		second = ifunit_ref("oxp1");
		if (second == NULL)
			error = ENXIO;
		else {
			error = step == 1 ? fifo(second) : admin_check(second);
			if_rele(second);
		}
	} else if (step == 3)
		error = stack_check();
	else if (step == 4)
		error = stopped();
	else
		error = step == 5 ? replacement() : finish();
	if (error == 0)
		completed++;
	sx_xunlock(&guest_lock);
	return (error);
}

SYSCTL_PROC(_debug, OID_AUTO, tx2_guest_native, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
    NULL, 0, guest_step, "I", "Synthetic native Ethernet test step");

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		error = guest_check();
		if (error != 0)
			return (error);
		/* Keep callbacks resident even if only one port attached. */
		error = attach();
		ready = error == 0;
		if (error != 0 && (ports[0].state != NULL || ports[1].state != NULL ||
		    duplicate.state != NULL))
			return (0);
		return (error);
	case MOD_QUIESCE:
	case MOD_UNLOAD: return (completed == 6 ? 0 : EBUSY);
	case MOD_SHUTDOWN: return (0);
	default: return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest_native", guest_event, NULL };
DECLARE_MODULE(tx2_guest_native, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest_native, 1);
