/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * The default run stops port two immediately. The separate dual run
 * gives both synthetic ports a live deadline.
 * No endpoint driver, mailbox or physical transport is involved.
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
#include <net/if_types.h>
#include <net/ethernet.h>

#include "tx2_native.h"

#if !defined(TX2_RUNNING_GET) || !defined(TX2_VLAN) || !defined(__amd64__) || __FreeBSD_version != 1501000
#error "This test requires the lab amd64 kernel and the VLAN and running GET front end"
#endif

#define REQUIRE(x) do {								\
	if (!(x)) {								\
		printf("tx2_guest_pair: failed at line %d\n", __LINE__);		\
		return (EINVAL);						\
	}									\
} while (0)

static struct sx guest_lock;
SX_SYSINIT(guest_sx, &guest_lock, "tx2 pair");
static struct tx2_native ports[2], duplicate;
static struct tx2_native_frame out;
static struct tx2_port_bindings binding;
static struct tx2_native_status paused[2];
static unsigned paused_epoch[2];
static int parent_index[2], parent_generation[2], child_index[2], child_generation[2];
static const uint8_t mac[2][6] = { { 2, 0, 0, 0, 0, 1 }, { 2, 0, 0, 0, 0, 3 } };
static const struct tx2_port_measurement witness[2] = { { 1, 0x8446, 1 }, { 2, 0x8546, 1 } };
static unsigned initial, down_epoch, completed, second_epoch;
static uint64_t dropped;
static bool ready;
#ifdef TX2_GUEST_DUAL
static const bool dual = true;
#else
static const bool dual = false;
#endif

/* Refuse a guest with an existing Ethernet interface, including one
 * which happens to be down. Only loopback may be up at load time.
 */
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

static int
attach_pair(void)
{
	struct tx2_nwa_init list = { .count = 12, .mux_count = 1 };
	struct tx2_native_status st;

	for (unsigned i = 0; i < TX2_FRAME_PORTS; i++) {
		list.ports[i].tag = tx2_ports_hypothesis[i];
		list.ports[i].flags = 1;
	}
	REQUIRE(tx2_ports_bind(&list, witness, 2, &binding) == TX2_PORTS_OK);
	REQUIRE(tx2_native_attach(&ports[1], &binding.ports[1], mac[1]) == 0);
	if (!dual)
		REQUIRE(tx2_native_stop(&ports[1]) == 0);
	REQUIRE(tx2_native_attach(&duplicate, &binding.ports[0], mac[1]) == EEXIST);
	REQUIRE(tx2_native_attach(&ports[0], &binding.ports[0], mac[0]) == 0);
	REQUIRE(tx2_native_attach(&duplicate, &binding.ports[0], mac[0]) == EEXIST);
	REQUIRE(duplicate.state == NULL);
	if (dual)
		REQUIRE(tx2_native_enable(&ports[1], sbinuptime() + 60 * SBT_1S) == 0);
	REQUIRE(tx2_native_enable(&ports[0], sbinuptime() + 60 * SBT_1S) == 0);
	initial = tx2_native_epoch(&ports[0], &st);
	REQUIRE(st.attached && st.enabled && !st.admin && !st.link && !st.stopped);
	REQUIRE(tx2_native_publish(&ports[0], 1000, initial) == EINPROGRESS);
	REQUIRE(tx2_native_detach(&ports[0]) == EBUSY);
	return (0);
}

/* Distinct TEST-NET-1 /30s. Keep VID 100 common to both parents. */
static const uint8_t request[2][42] = {
	{
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 8, 6,
		0, 1, 8, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
		0, 0, 0, 0, 0, 0, 192, 0, 2, 1
	}, {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 4, 8, 6,
		0, 1, 8, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 4, 192, 0, 2, 6,
		0, 0, 0, 0, 0, 0, 192, 0, 2, 5
	}
};

static int
ingress(unsigned dst, unsigned source, uint8_t vid, const uint8_t *unicast)
{
	uint8_t slot[TX2_FRAME_RX_PREFIX + 64] = {
		[14] = 3, 0x80, [18] = 0xa2, 0x99, 0x43, 0xb4
	};
	uint8_t *f = slot + TX2_FRAME_RX_PREFIX;

	slot[7] = sizeof(slot) - 8;
	slot[16] = witness[source].ingress_tag >> 8;
	slot[17] = witness[source].ingress_tag & 0xff;
	memcpy(f, request[dst], 12);
	if (unicast != NULL)
		memcpy(f, unicast, 6);
	if (vid != 0) {
		f[12] = 0x81;
		f[15] = vid;
		f += 4;
	}
	memcpy(f + 12, request[dst] + 12, sizeof(request[dst]) - 12);
	return (tx2_native_rx(&ports[dst], slot, sizeof(slot)));
}

/* Go through the driver's real if_transmit callback, including on the
 * stopped port. The same mbuf layout must succeed with a live carrier.
 */
static int
submit(if_t ifp, unsigned source)
{
	struct epoch_tracker et;
	struct mbuf *m;
	uint8_t *f;
	int error;

	m = m_gethdr(M_NOWAIT, MT_DATA);
	if (m == NULL)
		return (ENOMEM);
	m->m_len = m->m_pkthdr.len = TX2_FRAME_MIN;
	f = mtod(m, uint8_t *);
	memset(f, 0, TX2_FRAME_MIN);
	memcpy(f, request[source], sizeof(request[source]));
	memcpy(f + 6, mac[source], 6);
	memcpy(f + 22, mac[source], 6);
	f[TX2_FRAME_MIN - 1] = 0xa0 + source;
	NET_EPOCH_ENTER(et);
	error = if_transmit(ifp, m);
	NET_EPOCH_EXIT(et);
	return (error);
}

static int
blocked(if_t ifp, unsigned i)
{
	REQUIRE(if_getlinkstate(ifp) == LINK_STATE_DOWN && if_getbaudrate(ifp) == 0);
	REQUIRE(submit(ifp, i) == ENETDOWN);
	REQUIRE(ingress(i, i, 0, NULL) == ENETDOWN);
	REQUIRE(tx2_native_take(&ports[i], &out) == ENETDOWN && out.length == 0);
	return (0);
}

static int
isolated(if_t ifp)
{
	struct tx2_native_status st, before;
	unsigned generation;

	generation = tx2_native_epoch(&ports[1], &before);
	REQUIRE(tx2_native_enable(&ports[1], sbinuptime() + SBT_1S) == EALREADY);
	REQUIRE(tx2_native_publish(&ports[1], 1000, generation) == ENETDOWN);
	REQUIRE(!(if_getdrvflags(ifp) & IFF_DRV_RUNNING));
	REQUIRE(blocked(ifp, 1) == 0 && ingress(1, 1, 100, NULL) == ENETDOWN);
	REQUIRE(tx2_native_epoch(&ports[1], &st) == generation);
	REQUIRE(st.attached && st.stopped && !st.suspended && !st.enabled && !st.admin && !st.link);
	REQUIRE(!st.queued && st.rx == before.rx && st.tx == before.tx);
	if (dual)
		REQUIRE(st.rx == 2 && st.tx >= 4);
	else
		REQUIRE(!st.rx && !st.tx);
	return (0);
}

/* Only a packet from the expected jack and MAC may leave its FIFO. */
static bool
matches(unsigned i)
{
	return (out.port.jack == i + 1 && out.port.tag == witness[i].ingress_tag &&
	    out.length >= TX2_FRAME_MIN && !memcmp(out.frame + 6, mac[i], 6));
}

/* Skip any independent kernel announcements preceding our queued marker. */
static int
take_marker(unsigned i)
{
	for (unsigned n = 0; n < TX2_NATIVE_DEPTH; n++) {
		REQUIRE(tx2_native_take(&ports[i], &out) == 0 && matches(i));
		if (out.length == TX2_FRAME_MIN && out.frame[TX2_FRAME_MIN - 1] == 0xa0 + i)
			return (0);
	}
	return (ENOENT);
}

/* Lose carrier on the second port while a frame waits on the first.
 * Then leave both queues populated for the first port's admin-down.
 */
static int
dual_fifo(if_t first, if_t second)
{
	struct tx2_native_status st;
	struct tx2_native *b = &ports[1];

	second_epoch = tx2_native_epoch(b, &st);
	REQUIRE(st.admin && st.enabled && !st.link && blocked(second, 1) == 0);
	REQUIRE(tx2_native_publish(b, 2500, second_epoch) == 0);
	REQUIRE(submit(second, 0) == EACCES && submit(second, 1) == 0);
	REQUIRE(tx2_native_publish(b, 0, second_epoch) == 0);
	REQUIRE(tx2_native_epoch(b, &st) == second_epoch && st.admin && !st.queued && st.dropped);
	REQUIRE(blocked(second, 1) == 0 && take_marker(0) == 0);
	REQUIRE(tx2_native_publish(b, 2500, second_epoch) == 0);
	REQUIRE(submit(first, 0) == 0 && submit(second, 1) == 0);
	return (0);
}

static int
vlan_request(unsigned i)
{
	REQUIRE(ingress(i, i ^ 1, 100, NULL) == EPROTO);
	REQUIRE(ingress(i, i, 101, NULL) == EACCES);
	REQUIRE(ingress(i, i, 100, mac[i ^ 1]) == EACCES);
	REQUIRE(ingress(i, i, 100, NULL) == 0);
	return (0);
}

/* Expect the VLAN child to answer through FreeBSD ARP and vlan(4).
 * Skip unrelated announcements while checking every frame's identity.
 */
static int
vlan_reply(unsigned port)
{
	const uint8_t *f = out.frame, *peer = request[port];
	int error;

	for (unsigned i = 0; i < 100; i++) {
		error = tx2_native_take(&ports[port], &out);
		if (error == EAGAIN) {
			pause("tx2arp", MAX(1, hz / 100));
			continue;
		}
		REQUIRE(error == 0 && matches(port));
		REQUIRE(out.length != TX2_FRAME_MIN || f[TX2_FRAME_MIN - 1] != 0xa0 + port);
		REQUIRE(memcmp(f, request[port ^ 1] + 6, 6) != 0);
		if (memcmp(f, peer + 6, 6) != 0)
			continue;
		REQUIRE(f[12] == 0x81 && !f[13] && !f[14] && f[15] == 100);
		REQUIRE(f[16] == 8 && f[17] == 6 && f[24] == 0 && f[25] == 2);
		REQUIRE(!memcmp(f + 26, mac[port], 6) && !memcmp(f + 32, peer + 38, 4));
		REQUIRE(!memcmp(f + 36, peer + 6, 6) && !memcmp(f + 42, peer + 28, 4));
		return (0);
	}
	return (ETIMEDOUT);
}

static int
check_child(unsigned i, bool save)
{
	if_t child = ifunit_ref(i ? "oxp1.100" : "oxp0.100");
	int index, generation;

	REQUIRE(child != NULL);
	index = if_getindex(child);
	generation = if_getidxgen(child);
	if_rele(child);
	if (save) {
		child_index[i] = index;
		child_generation[i] = generation;
	} else
		REQUIRE(index == child_index[i] && generation == child_generation[i]);
	return (0);
}

static int
suspend_port(if_t ifp, unsigned i)
{
	struct tx2_native *b = &ports[i];
	struct tx2_native_status before, *st = &paused[i];
	unsigned generation;

	parent_index[i] = if_getindex(ifp);
	parent_generation[i] = if_getidxgen(ifp);
	REQUIRE(check_child(i, true) == 0);
	REQUIRE(submit(ifp, i) == 0);
	generation = tx2_native_epoch(b, &before);
	REQUIRE(before.queued && before.admin && before.link && !before.suspended);
	REQUIRE(tx2_native_suspend(b) == 0);
	paused_epoch[i] = tx2_native_epoch(b, st);
	REQUIRE(paused_epoch[i] != generation && st->attached && !st->stopped && st->suspended);
	REQUIRE(!st->enabled && !st->admin && !st->link && !st->queued);
	REQUIRE(st->tx >= before.tx && st->rx == before.rx && st->dropped >= before.dropped + before.queued);
	REQUIRE((if_getflags(ifp) & IFF_UP) && !(if_getdrvflags(ifp) & IFF_DRV_RUNNING));
	REQUIRE(tx2_native_releaseable(b) == EBUSY);
	REQUIRE(tx2_native_suspend(b) == EALREADY && tx2_native_detach(b) == EBUSY);
	REQUIRE(tx2_native_enable(b, sbinuptime() + SBT_1S) == EALREADY);
	REQUIRE(tx2_native_publish(b, 1000, generation) == ENETDOWN);
	REQUIRE(blocked(ifp, i) == 0 && ingress(i, i, 100, NULL) == ENETDOWN);
	return (0);
}

static int
resume_port(if_t ifp, unsigned i, bool up)
{
	struct tx2_native *b = &ports[i];
	const struct tx2_frame_port *port = &binding.ports[i];
	struct tx2_native_status st;
	sbintime_t until = sbinuptime() + 60 * SBT_1S;
	unsigned current;

	REQUIRE(if_getindex(ifp) == parent_index[i] && if_getidxgen(ifp) == parent_generation[i]);
	REQUIRE(check_child(i, false) == 0 && !!(if_getflags(ifp) & IFF_UP) == up);
	/* A VLAN child blocks release even when its parent is down. */
	REQUIRE(tx2_native_releaseable(b) == EBUSY);
	REQUIRE(tx2_native_resume(b, &binding.ports[i ^ 1], mac[i], until) == EPERM);
	REQUIRE(tx2_native_resume(b, port, mac[i ^ 1], until) == EPERM);
	REQUIRE(tx2_native_resume(b, port, mac[i], sbinuptime()) == ETIMEDOUT);
	REQUIRE(blocked(ifp, i) == 0);
	REQUIRE(tx2_native_resume(b, port, mac[i], until) == 0);
	REQUIRE(tx2_native_resume(b, port, mac[i], until) == EALREADY);
	current = tx2_native_epoch(b, &st);
	REQUIRE(current != paused_epoch[i] && st.attached && !st.stopped && !st.suspended);
	REQUIRE(st.enabled && st.admin == up && !st.link && !st.queued);
	REQUIRE(st.rx == paused[i].rx && st.tx == paused[i].tx && st.dropped == paused[i].dropped);
	REQUIRE(!!(if_getdrvflags(ifp) & IFF_DRV_RUNNING) == up);
	REQUIRE(tx2_native_publish(b, 1000, paused_epoch[i]) == EINPROGRESS);
	REQUIRE(blocked(ifp, i) == 0);
	if (up)
		REQUIRE(tx2_native_publish(b, i ? 2500 : 1000, current) == 0);
	else
		REQUIRE(tx2_native_publish(b, 1000, current) == EINPROGRESS);
	return (0);
}

static int
exercise(int step, if_t first, if_t second)
{
	struct tx2_native_status st;
	struct tx2_native *b = &ports[0];
	unsigned current;

	REQUIRE(if_getindex(first) != if_getindex(second));
	REQUIRE((memcmp(if_getlladdr(first), mac[0], 6) != 0) == (step == 5));
	REQUIRE(!memcmp(if_getlladdr(second), mac[1], 6));
	if (!dual || step == 8)
		REQUIRE(isolated(second) == 0);
	else if ((step > 1 && step <= 4) || step == 7) {
		REQUIRE(tx2_native_epoch(&ports[1], &st) == second_epoch && st.admin && st.link);
		REQUIRE(if_getlinkstate(second) == LINK_STATE_UP && if_getbaudrate(second) == 2500000000ULL);
	}
	current = tx2_native_epoch(b, &st);
	switch (step) {
	case 1:
		REQUIRE(st.admin && st.enabled && !st.link && current != initial);
		REQUIRE(if_getdrvflags(first) & IFF_DRV_RUNNING);
		REQUIRE(blocked(first, 0) == 0);
		initial = current;
		REQUIRE(tx2_native_publish(b, 1000, initial) == 0);
		REQUIRE(if_getlinkstate(first) == LINK_STATE_UP && if_getbaudrate(first) == 1000000000);
		REQUIRE(submit(first, 1) == EACCES);
		REQUIRE(submit(first, 0) == 0);
		REQUIRE(tx2_native_epoch(b, &st) == initial && st.link && st.queued > 0);
		REQUIRE(tx2_native_releaseable(b) == EBUSY);
		dropped = st.dropped;
		if (dual)
			REQUIRE(dual_fifo(first, second) == 0);
		break;
	case 2:
		down_epoch = current;
		REQUIRE(current != initial && !st.admin && !st.link && st.enabled && !st.queued);
		REQUIRE(st.dropped > dropped && !(if_getdrvflags(first) & IFF_DRV_RUNNING));
		REQUIRE(tx2_native_publish(b, 1000, initial) == EINPROGRESS);
		REQUIRE(blocked(first, 0) == 0);
		/* Admin-down alone is insufficient. A successful preflight
		 * leaves the suspended parent intact and able to resume.
		 */
		REQUIRE(tx2_native_releaseable(b) == EBUSY);
		REQUIRE(tx2_native_suspend(b) == 0 && tx2_native_releaseable(b) == 0);
		REQUIRE(tx2_native_detach(b) == EBUSY);
		REQUIRE(tx2_native_resume(b, &binding.ports[0], mac[0], sbinuptime() + 60 * SBT_1S) == 0);
		if (dual)
			REQUIRE(take_marker(1) == 0);
		break;
	case 3:
		REQUIRE(current != initial && current != down_epoch && st.admin && !st.link);
		REQUIRE(tx2_native_publish(b, 1000, initial) == EINPROGRESS);
		REQUIRE(blocked(first, 0) == 0);
		REQUIRE(tx2_native_publish(b, 1000, current) == 0);
		REQUIRE(submit(first, 0) == 0);
		REQUIRE(tx2_native_publish(b, 0, current) == 0);
		REQUIRE(tx2_native_epoch(b, &st) == current && st.admin && !st.link && !st.queued);
		REQUIRE(blocked(first, 0) == 0);
		REQUIRE(tx2_native_publish(b, 1000, current) == 0);
		REQUIRE(if_getlinkstate(first) == LINK_STATE_UP);
		break;
	case 4:
	case 7:
		if (step == 7) {
			REQUIRE(st.admin && !st.link && current != paused_epoch[0]);
			REQUIRE(tx2_native_publish(b, 1000, current) == 0);
			/* Also resume an administratively up first port in both profiles. */
			REQUIRE(suspend_port(first, 0) == 0 && resume_port(first, 0, true) == 0);
			current = tx2_native_epoch(b, &st);
		}
		REQUIRE(st.admin && st.link && st.enabled && st.rx == (step == 7 ? 1 : 0));
		/* Inject both before polling either response. */
		REQUIRE(vlan_request(0) == 0);
		if (dual)
			REQUIRE(vlan_request(1) == 0);
		REQUIRE(vlan_reply(0) == 0);
		REQUIRE(tx2_native_epoch(b, &st) == current && st.rx == (step == 7 ? 2 : 1) && st.link);
		if (step == 4)
			REQUIRE(suspend_port(first, 0) == 0);
		else {
			REQUIRE(tx2_native_stop(b) == 0);
			REQUIRE(tx2_native_detach(b) == EBUSY && b->state != NULL);
		}
		if (dual) {
			REQUIRE(vlan_reply(1) == 0);
			REQUIRE(tx2_native_epoch(&ports[1], &st) == second_epoch && st.link);
			REQUIRE(suspend_port(second, 1) == 0);
			if (step == 7) {
				REQUIRE(tx2_native_stop(&ports[1]) == 0);
				REQUIRE(tx2_native_detach(&ports[1]) == EBUSY && ports[1].state != NULL);
			}
		}
		break;
	case 5:
		/* Even a down parent must retain its originally measured MAC. */
		REQUIRE(!(if_getflags(first) & IFF_UP));
		REQUIRE(tx2_native_resume(b, &binding.ports[0], mac[0], sbinuptime() + SBT_1S) == EPERM);
		tx2_native_status(b, &st);
		REQUIRE(st.suspended && !st.enabled && !st.admin && !st.link && !st.queued);
		REQUIRE(blocked(first, 0) == 0);
		break;
	case 6:
		REQUIRE(resume_port(first, 0, false) == 0);
		if (dual) {
			REQUIRE(resume_port(second, 1, true) == 0);
			second_epoch = tx2_native_epoch(&ports[1], &st);
		}
		break;
	case 8:
		REQUIRE(st.stopped && !st.suspended && !st.enabled && !st.admin && !st.link && !st.queued);
		REQUIRE(!(if_getdrvflags(first) & IFF_DRV_RUNNING));
		if (if_getflags(first) & IFF_UP)
			REQUIRE(tx2_native_releaseable(b) == EBUSY);
		REQUIRE(tx2_native_suspend(b) == EALREADY);
		REQUIRE(tx2_native_resume(b, &binding.ports[0], mac[0], sbinuptime() + SBT_1S) == EALREADY);
		REQUIRE(tx2_native_publish(b, 1000, current) == ENETDOWN);
		REQUIRE(blocked(first, 0) == 0);
		break;
	default:
		return (EINVAL);
	}
	return (dual && step < 7 ? 0 : isolated(second));
}

static int
run_step(int step)
{
	if_t first, second;
	int error;

	if (step == 9) {
		REQUIRE(tx2_native_releaseable(&ports[0]) == 0 && tx2_native_releaseable(&ports[1]) == 0);
		REQUIRE(tx2_native_detach(&ports[1]) == 0 && ports[1].state == NULL);
		REQUIRE(tx2_native_releaseable(&ports[1]) == EINVAL);
		REQUIRE(tx2_native_releaseable(&ports[0]) == 0);
		REQUIRE(tx2_native_detach(&ports[0]) == 0 && ports[0].state == NULL);
		return (0);
	}
	first = ifunit_ref("oxp0");
	second = ifunit_ref("oxp1");
	error = first && second ? exercise(step, first, second) : ENXIO;
	if (first)
		if_rele(first);
	if (second)
		if_rele(second);
	return (error);
}

static int
guest_step(SYSCTL_HANDLER_ARGS)
{
	int error, step = 0;

	error = sysctl_handle_int(oidp, &step, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_xlock(&guest_lock);
	if (!ready || step <= 0 || step > 9 || (unsigned)step != completed + 1)
		error = EINVAL;
	else if ((error = run_step(step)) == 0)
		completed++;
	else
		ready = false;
	sx_xunlock(&guest_lock);
	return (error);
}

SYSCTL_PROC(_debug, OID_AUTO, tx2_guest_pair, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE,
    NULL, 0, guest_step, "I", "Offline two-port guest test step");

static int
guest_event(module_t mod __unused, int event, void *arg __unused)
{
	int error;

	switch (event) {
	case MOD_LOAD:
		error = guest_check();
		if (error != 0)
			return (error);
		error = attach_pair();
		ready = error == 0;
		/* Even a partial attach can expose callbacks. Leave the code
		 * resident on failure and discard the whole guest.
		 */
		if (error && (ports[0].state || ports[1].state || duplicate.state))
			return (0);
		return (error);
	case MOD_QUIESCE:
	case MOD_UNLOAD:
		return (completed == 9 ? 0 : EBUSY);
	case MOD_SHUTDOWN:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t guest_module = { "tx2_guest_pair", guest_event, NULL };
DECLARE_MODULE(tx2_guest_pair, guest_module, SI_SUB_DRIVERS, SI_ORDER_ANY);
MODULE_VERSION(tx2_guest_pair, 1);
