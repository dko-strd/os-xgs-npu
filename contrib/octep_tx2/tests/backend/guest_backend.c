/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic ingress and real FreeBSD ARP for one isolated guest with no adapter or external network.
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

#include "tx2_backend.h"

#if !defined(__amd64__) || __FreeBSD_version != 1501000
#error "Only the lab amd64 kernel is supported for this test"
#endif

static struct sx guest_lock;
SX_SYSINIT(guest_sx, &guest_lock, "tx2 guest");
#define REQUIRE(x) do {								\
	if (!(x)) {								\
		printf("tx2_guest_backend failed at line %d\n", __LINE__);		\
		return (EINVAL);						\
	}									\
} while (0)

/* A host with an Ethernet attachment is outside this test, even if down. */
static int
check_interface(if_t ifp, void *allowed)
{
	if (ifp == allowed || if_gettype(ifp) == IFT_LOOP)
		return (0);
	return (if_gettype(ifp) == IFT_ETHER || (if_getflags(ifp) & IFF_UP) ? EBUSY : 0);
}

static int
guest_check(if_t allowed)
{
	struct epoch_tracker et;
	int error;

	if (vm_guest != VM_GUEST_KVM || (boothowto & RB_SINGLE) == 0 ||
	    strcmp(version, "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP\n") != 0)
		return (ENXIO);
	NET_EPOCH_ENTER(et);
	error = if_foreach(check_interface, allowed);
	NET_EPOCH_EXIT(et);
	return (error);
}

static struct tx2_backend backend;
static struct tx2_backend invalid;
static bool attempted, checked;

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

static struct fixture f;

/* Even an exact byte match is forbidden before RX and after stop. */
static int
reject_output(int expected)
{
	struct mbuf *m;
	uint8_t *frame;

	for (unsigned i = 0; i < 3; i++) {
		m = m_gethdr(M_NOWAIT, MT_DATA);
		REQUIRE(m != NULL);
		m->m_len = m->m_pkthdr.len = sizeof(f.reply);
		frame = mtod(m, uint8_t *);
		memcpy(frame, f.reply, sizeof(f.reply));
		if (i == 1) {
			memset(frame, 0xff, 6);
			frame[21] = 1;
			memset(frame + 32, 0, 6);
			memcpy(frame + 38, frame + 28, 4);
		} else if (i == 2) {
			frame[12] = 0x81;
			frame[13] = 0;
		}
		REQUIRE(if_transmit(backend.ifp, m) == expected);
	}
	return (0);
}

static int
closed(void)
{
	struct tx2_backend_status status;
	if_t ifp = backend.ifp;

	tx2_backend_status(&backend, &status);
	REQUIRE(status.attached && status.stopped && !status.admin && !status.link);
	REQUIRE(ifp != NULL && !(if_getdrvflags(ifp) & IFF_DRV_RUNNING));
	REQUIRE(if_getlinkstate(ifp) == LINK_STATE_DOWN && if_getbaudrate(ifp) == 0);
	REQUIRE(tx2_backend_poll(&backend) == ENETDOWN);
	REQUIRE(tx2_backend_rx(&backend, f.buf, sizeof(f.buf)) == ENETDOWN);
	REQUIRE(tx2_ifnet_rx(backend.port, f.buf, sizeof(f.buf)) == ENETDOWN);
	REQUIRE(reject_output(ENETDOWN) == 0);
	REQUIRE(tx2_backend_begin(&backend, &f.d, 1000) == EALREADY);
	return (0);
}

static int
run_test(bool abort_test)
{
	struct tx2_backend_status status;
	uint8_t reply[TX2_FRAME_MIN];
	int error;

	init(&f);
	REQUIRE(tx2_duplex_begin(&f.d, &f.rx, &f.list, &f.e, f.s.now_us) == 0);
	for (unsigned i = 0; i < 3; i++) {
		f.s.now_us += 100000;
		f.s.out[0]++;
		REQUIRE(tx2_duplex_poll(&f.d, &f.s) == EINPROGRESS);
		REQUIRE(tx2_duplex_ingress(&f.d, 0, i, f.buf, sizeof(f.buf), 1) ==
		    (i < 2 ? EINPROGRESS : 0));
		if (i == 1)
			REQUIRE(tx2_backend_begin(&invalid, &f.d, 1000) == EPERM);
	}
	REQUIRE(tx2_backend_begin(&backend, &f.d, 1000) == 0);
	REQUIRE(guest_check(backend.ifp) == 0);
	REQUIRE(tx2_backend_poll(&backend) == EINPROGRESS);
	for (unsigned i = 0; i < 500; i++) {
		error = tx2_backend_poll(&backend);
		if (error != EINPROGRESS)
			break;
		pause("tx2wait", MAX(1, hz / 100));
	}
	REQUIRE(error == 0 && if_getlinkstate(backend.ifp) == LINK_STATE_UP);
	REQUIRE(reject_output(EACCES) == 0);
	tx2_backend_status(&backend, &status);
	REQUIRE(status.attached && status.admin && status.link && !status.delivered);
	REQUIRE(!status.captured && !status.taken && !status.stopped && status.rejected >= 2);
	REQUIRE(tx2_backend_take(&backend, reply) == EINPROGRESS);
	if (abort_test) {
		REQUIRE(tx2_backend_stop(&backend) == 0);
		REQUIRE(tx2_backend_take(&backend, reply) == ENETDOWN);
		tx2_backend_status(&backend, &status);
		REQUIRE(!status.delivered && !status.captured && !status.taken);
		return (closed());
	}
	REQUIRE(tx2_backend_rx(&backend, f.buf, sizeof(f.buf)) == 0);
	REQUIRE(tx2_backend_rx(&backend, f.buf, sizeof(f.buf)) == EALREADY);
	for (unsigned i = 0; i < 100; i++) {
		error = tx2_backend_take(&backend, reply);
		if (error != EINPROGRESS)
			break;
		pause("tx2arp", MAX(1, hz / 100));
	}
	REQUIRE(error == 0 && memcmp(reply, f.reply, sizeof(reply)) == 0);
	REQUIRE(tx2_duplex_reply(&f.d, reply, sizeof(reply), 1) == 0);
	REQUIRE(tx2_backend_take(&backend, reply) == EALREADY);
	tx2_backend_status(&backend, &status);
	REQUIRE(status.delivered && status.captured && status.taken);
	REQUIRE(tx2_backend_stop(&backend) == 0);
	return (closed());
}

static int
guest_step(SYSCTL_HANDLER_ARGS)
{
	int error, step = 0;

	error = sysctl_handle_int(oidp, &step, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&guest_lock);
	if (step == 3 && checked)
		error = closed();
	else if ((step == 1 || step == 2) && !attempted && guest_check(NULL) == 0) {
		attempted = true;
		error = run_test(step == 2);
		if (tx2_backend_stop(&backend) != 0)
			error = EIO;
		checked = error == 0;
	} else
		error = EINVAL;
	sx_xunlock(&guest_lock);
	return (error);
}

SYSCTL_PROC(_debug, OID_AUTO, tx2_guest_backend, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
    NULL, 0, guest_step, "I", "One synthetic ingress trial or stop check");

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	switch (event) {
	case MOD_LOAD: return (guest_check(NULL));
	case MOD_QUIESCE:
	case MOD_UNLOAD: return (EBUSY);
	case MOD_SHUTDOWN: return (0);
	default: return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest_backend", guest_event, NULL };
DECLARE_MODULE(tx2_guest_backend, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest_backend, 1);
