/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Synthetic backend for one isolated guest with no adapter or external network.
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

#include "tx2_ifnet.h"

#if !defined(__amd64__) || __FreeBSD_version != 1501000
#error "Only the lab amd64 kernel is supported for this test"
#endif

static struct sx guest_lock;
SX_SYSINIT(guest_sx, &guest_lock, "tx2 guest");
static struct tx2_ifnet *port;
static const uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 };
static const uint8_t peer[6] = { 2, 0, 0, 0, 0, 2 };
static volatile u_int healthy, enabled, arp_seen, block_stop, block_drain;

#define REQUIRE(x) do {								\
	if (!(x)) {								\
		printf("tx2_guest failed at line %d\n", __LINE__);		\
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

static int
ready(void *arg, const struct tx2_frame_port *b, const uint8_t *addr)
{
	if (arg != &port || b->jack != 1 || b->tag != 0x8446 || memcmp(addr, mac, 6))
		return (EINVAL);
	return (atomic_load_acq_int(&healthy) ? 0 : EIO);
}

static int
admin(void *arg __unused, bool up)
{
	if (!up && atomic_load_acq_int(&block_stop))
		return (EIO);
	atomic_store_rel_int(&enabled, up);
	return (0);
}

static int
send_frame(void *arg, const struct tx2_frame_port *b, const uint8_t *frame, size_t len)
{
	static const uint8_t arp_reply[] = {
		8, 6, 0, 1, 8, 0, 6, 4, 0, 2,
		2, 0, 0, 0, 0, 1, 192, 0, 2, 1,
		2, 0, 0, 0, 0, 2, 192, 0, 2, 2
	};

	REQUIRE(atomic_load_acq_int(&enabled));
	REQUIRE(len >= 60 && len <= 1514 && ready(arg, b, frame + 6) == 0);
	if (memcmp(frame, peer, 6) == 0 && memcmp(frame + 12, arp_reply, sizeof(arp_reply)) == 0) {
		REQUIRE(len == 60);
		for (unsigned i = 42; i < 60; i++)
			REQUIRE(frame[i] == 0);
		atomic_add_int(&arp_seen, 1);
	}
	return (0);
}

static int
drain(void *arg __unused)
{
	return (atomic_load_acq_int(&enabled) || atomic_load_acq_int(&block_drain) ? EBUSY : 0);
}

static const struct tx2_ifnet_ops ops = { ready, admin, send_frame, drain };

static int
attach_guest(void)
{
	static const uint16_t tags[] = {
		0x8446, 0x8546, 0x8646, 0x8746, 0x8846, 0x8946, 0x8a46, 0x8b46, 3, 2, 5, 4
	};
	struct tx2_nwa_init list = { .count = 12, .mux_count = 1 };
	struct tx2_port_measurement sample = { 1, 0x8446, 1 };
	struct tx2_port_bindings bindings = { 0 };
	uint8_t bad[6] = { 0 };

	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag = tags[i];
		list.ports[i].flags = 1;
	}
	REQUIRE(tx2_ifnet_attach(&port, &bindings, 1, mac, &ops, &port) == EINVAL);
	REQUIRE(tx2_ports_bind(&list, &sample, 1, &bindings) == TX2_PORTS_OK);
	REQUIRE(tx2_ifnet_attach(&port, &bindings, 2, mac, &ops, &port) == ENOENT);
	REQUIRE(tx2_ifnet_attach(&port, &bindings, 1, bad, &ops, &port) == EINVAL);
	bad[0] = 1;
	REQUIRE(tx2_ifnet_attach(&port, &bindings, 1, bad, &ops, &port) == EINVAL);
	REQUIRE(tx2_ifnet_attach(&port, &bindings, 1, mac, &ops, &port) == EIO);
	REQUIRE(port == NULL);
	atomic_store_rel_int(&healthy, 1);
	return (tx2_ifnet_attach(&port, &bindings, 1, mac, &ops, &port));
}

static int
reject_transmits(if_t ifp, const uint8_t *frame)
{
	struct m_tag *tag;
	struct mbuf *m;
	uint8_t *data;

	for (unsigned i = 0; i < 6; i++) {
		m = m_gethdr(M_NOWAIT, MT_DATA);
		REQUIRE(m != NULL);
		m->m_len = m->m_pkthdr.len = 60;
		data = mtod(m, uint8_t *);
		memcpy(data, frame, 60);
		memcpy(data + 6, mac, 6);
		switch (i) {
		case 0:
			tag = m_tag_get(PACKET_TAG_IPSEC_ACCEL_OUT, sizeof(uint32_t), M_NOWAIT);
			if (tag == NULL) {
				m_freem(m);
				return (ENOMEM);
			}
			m_tag_prepend(m, tag);
			break;
		case 1:
			m->m_flags |= M_VLANTAG;
			break;
		case 2:
			m->m_flags |= M_BRIDGE_INJECT;
			break;
		case 3:
			m->m_pkthdr.csum_flags |= CSUM_IP;
			break;
		case 4:
			memcpy(data + 6, peer, 6);
			break;
		case 5:
			data[12] = 0x81;
			data[13] = 0;
			break;
		}
		REQUIRE(if_transmit(ifp, m) == (i < 4 ? EOPNOTSUPP : EACCES));
	}
	return (0);
}

static int
multicast_test(if_t ifp, uint8_t rx[142])
{
	static const uint8_t group[] = { 0x33, 0x33, 0xde, 0xad, 0xbe, 0xef };
	struct sockaddr_dl sdl = { .sdl_len = sizeof(sdl), .sdl_family = AF_LINK, .sdl_alen = 6 };
	uint8_t *frame = rx + 82;

	memcpy(LLADDR(&sdl), group, 6);
	memcpy(frame, group, 6);
	memset(frame + 12, 0, 48);
	frame[12] = 0x86;
	frame[13] = 0xdd;
	frame[14] = 0x60;
	frame[20] = 59;
	frame[21] = 1;
	frame[22] = 0xfe;
	frame[23] = 0x80;
	frame[37] = 2;
	frame[38] = 0xff;
	frame[39] = 0x12;
	memcpy(frame + 50, group + 2, 4);
	REQUIRE(tx2_ifnet_rx(port, rx, 142) == EACCES);
	REQUIRE(if_addmulti(ifp, (struct sockaddr *)&sdl, NULL) == 0);
	REQUIRE(tx2_ifnet_rx(port, rx, 142) == 0);
	frame[53] ^= 1;
	REQUIRE(tx2_ifnet_rx(port, rx, 142) == EACCES);
	frame[53] ^= 1;
	REQUIRE(if_delmulti(ifp, (struct sockaddr *)&sdl) == 0);
	REQUIRE(tx2_ifnet_rx(port, rx, 142) == EACCES);
	return (0);
}

static int
run_test(if_t ifp, int step)
{
	/* One complete synthetic RX buffer carrying a peer ARP request. */
	uint8_t rx[142] = {
		[7] = 134, [14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4,
		[82] = 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2,
		8, 6, 0, 1, 8, 0, 6, 4, 0, 1,
		2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
		0, 0, 0, 0, 0, 0, 192, 0, 2, 1
	};

	REQUIRE(if_getmtu(ifp) == 1500 && if_getcapenable(ifp) == IFCAP_LINKSTATE);
	REQUIRE(memcmp(if_getlladdr(ifp), mac, 6) == 0);
	switch (step) {
	case 1:
		REQUIRE(atomic_load_acq_int(&enabled));
		REQUIRE(if_getdrvflags(ifp) & IFF_DRV_RUNNING);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == ENETDOWN);
		REQUIRE(tx2_ifnet_link(port, true, 1000) == 0);
		REQUIRE(if_getlinkstate(ifp) == LINK_STATE_UP && if_getbaudrate(ifp) == 1000000000);
		break;
	case 2:
		REQUIRE(reject_transmits(ifp, rx + 82) == 0);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx) - 1) == EPROTO);
		rx[16] = 0x85;
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == EPROTO);
		rx[16] = 0x84;
		rx[94] = 0x81;
		rx[95] = 0;
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == EPROTO);
		rx[94] = 8;
		rx[95] = 6;
		rx[82] = 2;
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == EACCES);
		rx[82] = 0xff;
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == 0);
		memcpy(rx + 82, mac, 6);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == 0);
		REQUIRE(multicast_test(ifp, rx) == 0);
		break;
	case 3:
		REQUIRE(atomic_load_acq_int(&arp_seen) == 2);
		atomic_store_rel_int(&healthy, 0);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == EIO);
		REQUIRE(if_getlinkstate(ifp) == LINK_STATE_DOWN && if_getbaudrate(ifp) == 0);
		REQUIRE(tx2_ifnet_link(port, true, 1000) == EIO);
		atomic_store_rel_int(&healthy, 1);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == ENETDOWN);
		REQUIRE(tx2_ifnet_link(port, true, 0) == EINVAL);
		REQUIRE(tx2_ifnet_link(port, true, 2500) == 0);
		REQUIRE(if_getbaudrate(ifp) == 2500000000ULL);
		REQUIRE(tx2_ifnet_link(port, false, 0) == 0);
		break;
	case 4:
		REQUIRE(!atomic_load_acq_int(&enabled));
		REQUIRE(!(if_getdrvflags(ifp) & IFF_DRV_RUNNING));
		REQUIRE(ifpromisc(ifp, 1) == EOPNOTSUPP);
		REQUIRE(if_allmulti(ifp, 1) == EOPNOTSUPP);
		REQUIRE(!(if_getflags(ifp) & (IFF_PROMISC | IFF_ALLMULTI)));
		REQUIRE(tx2_ifnet_link(port, true, 1000) == ENETDOWN);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == ENETDOWN);
		break;
	case 5:
		REQUIRE(atomic_load_acq_int(&enabled));
		atomic_store_rel_int(&block_stop, 1);
		REQUIRE(tx2_ifnet_detach(&port) == EIO && port != NULL);
		REQUIRE(tx2_ifnet_rx(port, rx, sizeof(rx)) == ENETDOWN);
		atomic_store_rel_int(&block_stop, 0);
		atomic_store_rel_int(&block_drain, 1);
		REQUIRE(tx2_ifnet_detach(&port) == EBUSY && port != NULL);
		REQUIRE(!atomic_load_acq_int(&enabled));
		atomic_store_rel_int(&block_drain, 0);
		break;
	default:
		return (EINVAL);
	}
	return (0);
}

static int
guest_step(SYSCTL_HANDLER_ARGS)
{
	if_t ifp;
	int error, step = atomic_load_acq_int(&arp_seen);

	error = sysctl_handle_int(oidp, &step, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&guest_lock);
	ifp = ifunit_ref("oxp0");
	error = ENXIO;
	if (ifp != NULL) {
		if (port != NULL && if_getsoftc(ifp) == port && guest_check(ifp) == 0)
			error = run_test(ifp, step);
		if_rele(ifp);
	}
	sx_xunlock(&guest_lock);
	return (error);
}

SYSCTL_PROC(_debug, OID_AUTO, tx2_guest, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
    NULL, 0, guest_step, "I", "Synthetic guest test step, reads count matching ARP replies");

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		error = guest_check(NULL);
		if (error != 0)
			return (error);
		sx_xlock(&guest_lock);
		error = attach_guest();
		if (error != 0 && port != NULL)
			(void)tx2_ifnet_detach(&port);
		sx_xunlock(&guest_lock);
		return (error);
	case MOD_QUIESCE:
	case MOD_SHUTDOWN:
		return (0);
	case MOD_UNLOAD:
		sx_xlock(&guest_lock);
		error = port == NULL ? 0 : tx2_ifnet_detach(&port);
		sx_xunlock(&guest_lock);
		return (error);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest", guest_event, NULL };
DECLARE_MODULE(tx2_guest, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest, 1);
