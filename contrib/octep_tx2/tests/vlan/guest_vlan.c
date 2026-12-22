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
#include <net/if.h>
#include <net/if_var.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/ethernet.h>

#include "tx2_native.h"

#if !defined(TX2_VLAN) || !defined(__amd64__) || __FreeBSD_version != 1501000
#error "Only the lab amd64 kernel is supported for this test"
#endif

static struct sx guest_lock;
SX_SYSINIT(guest_sx, &guest_lock, "tx2 guest");
#define REQUIRE(x) do {								\
	if (!(x)) {								\
		printf("tx2_guest_vlan failed at line %d\n", __LINE__);		\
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

static const uint8_t peer_arp[] = {
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06,
	0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02,
	0xc0, 0x00, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x00, 0x02, 0x01,
};

static const uint8_t local[6] = { 2, 0, 0, 0, 0, 1 };
static struct tx2_native port;
static struct tx2_native_frame out;
static unsigned completed;
static bool ready;

static int
attach(void)
{
	struct tx2_nwa_init list = { .count = 12, .mux_count = 1 };
	struct tx2_port_measurement witness = { 1, 0x8446, 1 };
	struct tx2_port_bindings binding;

	for (unsigned i = 0; i < 12; i++) {
		list.ports[i].tag = tx2_ports_hypothesis[i];
		list.ports[i].flags = 1;
	}
	REQUIRE(tx2_ports_bind(&list, &witness, 1, &binding) == TX2_PORTS_OK);
	REQUIRE(tx2_native_attach(&port, &binding.ports[0], local) == 0);
	REQUIRE(tx2_native_enable(&port, sbinuptime() + 40 * SBT_1S) == 0);
	return (0);
}

/* Zero selects the untagged parent for the multicast isolation check. */
static int
ingress(unsigned vid, const uint8_t *peer, size_t n)
{
	uint8_t slot[146] = {
		[7] = 138, [14] = 3, 0x80, 0x84, 0x46, 0xa2, 0x99, 0x43, 0xb4
	};
	uint8_t *frame = slot + TX2_FRAME_RX_PREFIX;

	REQUIRE(n >= 14 && n <= 60);
	memcpy(frame, peer, 12);
	if (vid != 0) {
		frame[12] = 0x81;
		frame[14] = vid >> 8;
		frame[15] = vid;
		frame += 4;
	}
	memcpy(frame + 12, peer + 12, n - 12);
	return (tx2_native_rx(&port, slot, sizeof(slot)));
}

static int
multicast(if_t child)
{
	struct sockaddr_dl sdl = { .sdl_len = sizeof(sdl), .sdl_family = AF_LINK, .sdl_alen = 6 };
	uint8_t data[60] = {
		0x33, 0x33, 0xde, 0xad, 0xbe, 0xef, 2, 0, 0, 0, 0, 2, 0x86, 0xdd,
		0x60, [20] = 59, 1, 0xfe, 0x80, [37] = 2, 0xff, 0x12
	};

	memcpy(LLADDR(&sdl), data, 6);
	memcpy(data + 50, data + 2, 4);
	REQUIRE(ingress(100, data, sizeof(data)) == EACCES);
	REQUIRE(if_addmulti(child, (struct sockaddr *)&sdl, NULL) == 0);
	REQUIRE(ingress(100, data, sizeof(data)) == 0);
	REQUIRE(ingress(101, data, sizeof(data)) == EACCES);
	REQUIRE(ingress(0, data, sizeof(data)) == EACCES);
	data[53] ^= 1;
	REQUIRE(ingress(100, data, sizeof(data)) == EACCES);
	data[53] ^= 1;
	REQUIRE(if_delmulti(child, (struct sockaddr *)&sdl) == 0);
	REQUIRE(ingress(100, data, sizeof(data)) == EACCES);
	return (0);
}

static int
response(void)
{
	const uint8_t *f = out.frame;
	int error;

	REQUIRE(ingress(102, peer_arp, sizeof(peer_arp)) == EACCES);
	REQUIRE(ingress(100, peer_arp, sizeof(peer_arp)) == 0);
	for (unsigned i = 0; i < 100; i++) {
		error = tx2_native_take(&port, &out);
		if (error == EAGAIN) {
			pause("tx2peer", MAX(1, hz / 100));
			continue;
		}
		REQUIRE(error == 0 && out.port.jack == 1 && out.port.tag == 0x8446);
		REQUIRE(out.length >= 60 && memcmp(f + 6, local, 6) == 0);
		if (memcmp(f, peer_arp + 6, 6) != 0)
			continue;
		REQUIRE(f[12] == 0x81 && f[13] == 0 && f[14] == 0 && f[15] == 100);
		REQUIRE(f[16] == 8 && f[17] == 6 && f[25] == 2 &&
		    memcmp(f + 32, peer_arp + 38, 4) == 0 &&
		    memcmp(f + 42, peer_arp + 28, 4) == 0);
		return (0);
	}
	return (ETIMEDOUT);
}

/* VID zero sends 1514 bytes through the real vlan(4) software tagger. */
static int
submit(if_t ifp, unsigned vid)
{
	struct epoch_tracker et;
	struct mbuf *m;
	uint8_t *frame;
	int error;

	m = m_getcl(M_NOWAIT, MT_DATA, M_PKTHDR);
	if (m == NULL)
		return (ENOMEM);
	m->m_len = m->m_pkthdr.len = vid ? 1518 : 1514;
	frame = mtod(m, uint8_t *);
	memset(frame, 0, m->m_len);
	memcpy(frame, peer_arp + 6, 6);
	memcpy(frame + 6, local, 6);
	if (vid != 0) {
		frame[12] = 0x81;
		frame[14] = vid >> 8;
		frame[15] = vid;
		frame += 4;
	}
	frame[12] = 8;
	frame[1513] = 0x5a;
	NET_EPOCH_ENTER(et);
	error = if_transmit(ifp, m);
	NET_EPOCH_EXIT(et);
	return (error);
}

static int
check_step(int step, if_t parent, if_t child)
{
	static const uint8_t other[6] = { 2, 0, 0, 0, 0, 7 };

	switch (step) {
	case 1:
		REQUIRE(if_getcapenable(parent) == (IFCAP_LINKSTATE | IFCAP_VLAN_MTU));
		REQUIRE(tx2_native_link(&port, 1000) == 0);
		break;
	case 2:
		REQUIRE(child != NULL && if_getmtu(child) == 1500);
		REQUIRE(response() == 0);
		REQUIRE(multicast(child) == 0);
		REQUIRE(submit(child, 0) == 0);
		REQUIRE(tx2_native_take(&port, &out) == 0 && out.length == 1518 &&
		    out.frame[12] == 0x81 && out.frame[15] == 100 && out.frame[1517] == 0x5a);
		REQUIRE(submit(parent, 102) == EACCES);
		REQUIRE(submit(parent, 101) == 0);
		REQUIRE(tx2_native_take(&port, &out) == 0 && out.length == 1518 &&
		    out.frame[12] == 0x81 && out.frame[15] == 101);
		REQUIRE(submit(parent, 101) == 0);
		break;
	case 3:
		REQUIRE(tx2_native_take(&port, &out) == EACCES && out.length == 0);
		REQUIRE(submit(parent, 101) == EACCES);
		REQUIRE(ingress(101, peer_arp, sizeof(peer_arp)) == EACCES);
		REQUIRE(child != NULL && submit(child, 0) == 0);
		break;
	case 4:
		/* Same VID and MAC, different interface identity. */
		REQUIRE(child != NULL && (if_getflags(child) & IFF_UP));
		REQUIRE(tx2_native_take(&port, &out) == EACCES && out.length == 0);
		REQUIRE(if_setlladdr(child, other, 6) == 0);
		REQUIRE(ingress(100, peer_arp, sizeof(peer_arp)) == EACCES);
		REQUIRE(submit(parent, 100) == EACCES);
		REQUIRE(if_setlladdr(child, local, 6) == 0);
		REQUIRE(ifpromisc(parent, 1) == EOPNOTSUPP);
		REQUIRE(tx2_native_stop(&port) == 0);
		REQUIRE(tx2_native_detach(&port) == EBUSY);
		break;
	case 5:
		REQUIRE(tx2_native_detach(&port) == 0 && port.state == NULL);
		break;
	default:
		return (EINVAL);
	}
	return (0);
}

static int
guest_step(SYSCTL_HANDLER_ARGS)
{
	if_t parent, child;
	int error, step = 0;

	error = sysctl_handle_int(oidp, &step, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&guest_lock);
	if (!ready || step <= 0 || (unsigned)step != completed + 1)
		error = EINVAL;
	else {
		child = ifunit_ref("oxp0.100");
		parent = ifunit_ref("oxp0");
		error = parent != NULL ? check_step(step, parent, child) : ENXIO;
		if (child != NULL)
			if_rele(child);
		if (parent != NULL)
			if_rele(parent);
	}
	if (error == 0)
		completed++;
	sx_xunlock(&guest_lock);
	return (error);
}

SYSCTL_PROC(_debug, OID_AUTO, tx2_guest_vlan, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
    NULL, 0, guest_step, "I", "Synthetic VLAN test step");

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		error = guest_check();
		if (error != 0)
			return (error);
		error = attach();
		ready = error == 0;
		return (port.state != NULL ? 0 : error);
	case MOD_QUIESCE:
	case MOD_UNLOAD: return (completed == 5 ? 0 : EBUSY);
	case MOD_SHUTDOWN: return (0);
	default: return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest_vlan", guest_event, NULL };
DECLARE_MODULE(tx2_guest_vlan, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest_vlan, 1);
