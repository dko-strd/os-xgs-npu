/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * A single isolated, measured ARP request and one stack-generated reply.
 * Callbacks run under the ifnet port mutex and never enter the PF.
 * The owner synchronizes with callbacks through one-way transitions.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/epoch.h>
#include <sys/socket.h>
#include <machine/atomic.h>
#include <net/if.h>
#include <net/if_var.h>
#include <netinet/in.h>

#include "tx2_backend.h"

enum tx2_backend_stage {
	TX2_BACK_NEW,
	TX2_BACK_ATTACH,
	TX2_BACK_WAIT,
	TX2_BACK_ADMIN,
	TX2_BACK_LINK,
	TX2_BACK_INPUT,
	TX2_BACK_REPLY,
	TX2_BACK_TAKEN,
	TX2_BACK_STOP
};

static const uint8_t local_ip[4] = { 192, 0, 2, 1 };
static const uint8_t peer_ip[4] = { 192, 0, 2, 2 };

static int
tx2_backend_ready(void *arg, const struct tx2_frame_port *port, const uint8_t *mac)
{
	struct tx2_backend *b = arg;
	unsigned stage = atomic_load_acq_int(&b->stage);

	if (stage < TX2_BACK_ATTACH || stage >= TX2_BACK_STOP || sbinuptime() >= b->deadline)
		return (ENETDOWN);
	if (port->jack != 1 || port->tag != 0x8446 ||
	    !tx2_send_equal(mac, b->identity.entry.mac, 6))
		return (EPERM);
	return (0);
}

static int
tx2_backend_admin(void *arg, bool up)
{
	struct tx2_backend *b = arg;

	if (!up) {
		atomic_store_rel_int(&b->stage, TX2_BACK_STOP);
		return (0);
	}
	return (atomic_cmpset_rel_int(&b->stage, TX2_BACK_WAIT, TX2_BACK_ADMIN) ? 0 : ENETDOWN);
}

/*
 * A gratuitous announcement or an unrelated outbound packet must not
 * consume the one reply. The mutex serializes senders, the release CAS
 * publishes the copy to the polling owner. Stop always wins a race.
 */
static int
tx2_backend_send(void *arg, const struct tx2_frame_port *port, const uint8_t *frame, size_t n)
{
	struct tx2_backend *b = arg;

	if (atomic_load_acq_int(&b->stage) == TX2_BACK_INPUT && n == TX2_FRAME_MIN &&
	    frame[21] == 2 && tx2_backend_ready(b, port, frame + 6) == 0 &&
	    tx2_send_arp(&b->arp, frame, n, false)) {
		memcpy(b->reply, frame, sizeof(b->reply));
		if (atomic_cmpset_rel_int(&b->stage, TX2_BACK_INPUT, TX2_BACK_REPLY)) {
			atomic_store_rel_int(&b->captured, 1);
			return (0);
		}
	}
	atomic_add_int(&b->rejected, 1);
	return (EACCES);
}

static int
tx2_backend_drain(void *arg __unused)
{
	/* A lab stop is never authorization to detach or free. */
	return (EBUSY);
}

static const struct tx2_ifnet_ops ops = {
	.ready = tx2_backend_ready, .admin = tx2_backend_admin,
	.send = tx2_backend_send, .drain = tx2_backend_drain
};

/* Only the PF owner touches duplex. The callbacks use private copies. */
static int
tx2_backend_guard(const struct tx2_backend *b)
{
	const struct tx2_duplex *d = b->duplex;

	if (d == NULL || !d->attempted || !d->polls || d->complete || d->error ||
	    d->prepared || d->measurements != TX2_DUPLEX_REQUIRED ||
	    d->evidence.binding != &d->binding || d->evidence.stack_verified ||
	    !tx2_send_ready(&d->evidence) || d->evidence.target_epoch != b->arp.target_epoch ||
	    !tx2_send_equal(d->evidence.rpc->entry.mac, b->identity.entry.mac, 6) ||
	    !tx2_send_equal(d->evidence.peer_mac, b->arp.peer_mac, 6) ||
	    !tx2_send_equal(d->evidence.local_ip, local_ip, 4) ||
	    !tx2_send_equal(d->evidence.peer_ip, peer_ip, 4) ||
	    !tx2_send_equal(d->request, b->request, sizeof(b->request)) ||
	    d->rx == NULL || d->rx->master_off || d->rx->stopped || d->rx->error ||
	    d->rx->stop_error || d->rx->drained)
		return (EPERM);
	if (sbinuptime() >= b->deadline ||
	    d->now_us - d->start_us >= TX2_DUPLEX_WINDOW_US - TX2_DUPLEX_TX_US)
		return (ETIMEDOUT);
	return (0);
}

int
tx2_backend_begin(struct tx2_backend *b, const struct tx2_duplex *d, unsigned mbps)
{
	uint64_t elapsed;
	int error;

	if (b == NULL || d == NULL)
		return (EINVAL);
	if (b->attempted || b->stage != TX2_BACK_NEW)
		return (EALREADY);
	b->attempted = true;
	if ((mbps != 10 && mbps != 100 && mbps != 1000) ||
	    tx2_send_validate_request(&d->evidence, d->request, sizeof(d->request)) != 0)
		return (EPERM);
	elapsed = d->now_us - d->start_us;
	if (elapsed >= TX2_DUPLEX_WINDOW_US - TX2_DUPLEX_TX_US)
		return (ETIMEDOUT);
	b->deadline = sbinuptime() + (TX2_DUPLEX_WINDOW_US - TX2_DUPLEX_TX_US - elapsed) * SBT_1US;
	b->duplex = d;
	b->mbps = mbps;
	b->arp.rpc = &b->identity;
	b->arp.target_epoch = d->evidence.target_epoch;
	memcpy(b->identity.entry.mac, d->evidence.rpc->entry.mac, 6);
	memcpy(b->arp.peer_mac, d->evidence.peer_mac, 6);
	memcpy(b->arp.local_ip, local_ip, 4);
	memcpy(b->arp.peer_ip, peer_ip, 4);
	memcpy(b->request, d->request, sizeof(b->request));
	error = tx2_backend_guard(b);
	if (error != 0)
		return (error);
	atomic_store_rel_int(&b->stage, TX2_BACK_ATTACH);
	error = tx2_ifnet_attach(&b->port, &d->binding, 1, b->identity.entry.mac, &ops, b);
	if (error == 0) {
		b->ifp = ifunit_ref("oxp0");
		if (b->ifp == NULL || if_getsoftc(b->ifp) != b->port)
			error = ENXIO;
		else if (!atomic_cmpset_rel_int(&b->stage, TX2_BACK_ATTACH, TX2_BACK_WAIT))
			error = ENETDOWN;
		else
			error = tx2_backend_guard(b);
	}
	if (error != 0)
		(void)tx2_backend_stop(b);
	return (error);
}

/* if_foreach_addr_type holds the network epoch. Count all IPv4 aliases. */
static u_int
tx2_backend_address(void *arg, struct ifaddr *ifa, u_int count __unused)
{
	const struct sockaddr_in *a = (const struct sockaddr_in *)ifa->ifa_addr;
	const struct sockaddr_in *mask = (const struct sockaddr_in *)ifa->ifa_netmask;
	bool *matched = arg;

	*matched = mask != NULL && ifa->ifa_carp == NULL &&
	    memcmp(&a->sin_addr, local_ip, 4) == 0 && ntohl(mask->sin_addr.s_addr) == 0xfffffffcU;
	return (1);
}

int
tx2_backend_poll(struct tx2_backend *b)
{
	unsigned stage, addresses;
	bool matched = false;
	int error;

	if (b == NULL || b->ifp == NULL || b->port == NULL)
		return (EINVAL);
	stage = atomic_load_acq_int(&b->stage);
	if (stage == TX2_BACK_STOP || if_getsoftc(b->ifp) != b->port)
		return (ENETDOWN);
	error = tx2_backend_guard(b);
	if (error != 0)
		return (error);
	if (stage == TX2_BACK_WAIT)
		return (EINPROGRESS);
	if (!(if_getdrvflags(b->ifp) & IFF_DRV_RUNNING))
		return (stage == TX2_BACK_ADMIN ? EINPROGRESS : ENETDOWN);
	if ((if_getflags(b->ifp) & (IFF_UP | IFF_NOARP | IFF_DYING)) != IFF_UP ||
	    memcmp(if_getlladdr(b->ifp), b->identity.entry.mac, 6) != 0)
		return (EPERM);
	addresses = if_foreach_addr_type(b->ifp, AF_INET, tx2_backend_address, &matched);
	if (addresses == 0 && stage == TX2_BACK_ADMIN)
		return (EINPROGRESS);
	if (addresses != 1 || !matched)
		return (EADDRNOTAVAIL);
	if (stage == TX2_BACK_ADMIN) {
		error = tx2_ifnet_link(b->port, true, b->mbps);
		if (error != 0)
			return (error);
		if (!atomic_cmpset_rel_int(&b->stage, TX2_BACK_ADMIN, TX2_BACK_LINK))
			return (ENETDOWN);
	}
	return (if_getlinkstate(b->ifp) == LINK_STATE_UP ? 0 : ENETDOWN);
}

int
tx2_backend_rx(struct tx2_backend *b, const uint8_t *copy, size_t n)
{
	struct tx2_frame_rx frame;
	const struct tx2_port_bindings *binding;
	int error;

	error = tx2_backend_poll(b);
	if (error != 0)
		return (error);
	binding = &b->duplex->binding;
	if (!tx2_frame_parse_rx(copy, n, binding->ports, binding->count, &frame) ||
	    frame.jack != 1 || frame.length != TX2_FRAME_MIN ||
	    !tx2_send_equal(frame.frame, b->request, sizeof(b->request)) ||
	    !tx2_send_arp(&b->arp, frame.frame, frame.length, true))
		return (EPROTO);
	if (!atomic_cmpset_rel_int(&b->stage, TX2_BACK_LINK, TX2_BACK_INPUT))
		return (EALREADY);
	/* if_input can transmit the reply before returning. */
	error = tx2_ifnet_rx(b->port, copy, n);
	if (error != 0)
		(void)tx2_backend_stop(b);
	else
		b->delivered = true;
	return (error);
}

int
tx2_backend_take(struct tx2_backend *b, uint8_t reply[TX2_FRAME_MIN])
{
	unsigned stage;
	int error;

	if (b == NULL || reply == NULL)
		return (EINVAL);
	memset(reply, 0, TX2_FRAME_MIN);
	if (b->taken)
		return (EALREADY);
	error = tx2_backend_poll(b);
	if (error != 0)
		return (error);
	stage = atomic_load_acq_int(&b->stage);
	if (!b->delivered || stage == TX2_BACK_INPUT)
		return (EINPROGRESS);
	if (stage != TX2_BACK_REPLY || b->reply[21] != 2 ||
	    !tx2_send_arp(&b->duplex->evidence, b->reply, sizeof(b->reply), false) ||
	    !atomic_cmpset_rel_int(&b->stage, TX2_BACK_REPLY, TX2_BACK_TAKEN))
		return (EPROTO);
	memcpy(reply, b->reply, TX2_FRAME_MIN);
	b->taken = true;
	return (0);
}

int
tx2_backend_stop(struct tx2_backend *b)
{
	if (b == NULL)
		return (EINVAL);
	atomic_store_rel_int(&b->stage, TX2_BACK_STOP);
	if (b->port == NULL)
		return (0);
	/*
	 * The ordinary driver init path now sees ready() fail. It serializes
	 * with transmit and clears RUNNING, baud rate and carrier without
	 * touching the operator's IFF_UP request, addresses or routes.
	 */
	if (b->ifp == NULL || if_getsoftc(b->ifp) != b->port)
		return (ENXIO);
	if_init(b->ifp, b->port);
	return ((if_getdrvflags(b->ifp) & IFF_DRV_RUNNING) ||
	    if_getlinkstate(b->ifp) != LINK_STATE_DOWN || if_getbaudrate(b->ifp) != 0 ? EBUSY : 0);
}

void
tx2_backend_status(const struct tx2_backend *b, struct tx2_backend_status *out)
{
	unsigned stage = atomic_load_acq_int(&b->stage);

	*out = (struct tx2_backend_status){
		.attached = b->port != NULL,
		.admin = stage >= TX2_BACK_ADMIN && stage < TX2_BACK_STOP,
		.link = stage >= TX2_BACK_LINK && stage < TX2_BACK_STOP &&
		    if_getlinkstate(b->ifp) == LINK_STATE_UP,
		.delivered = b->delivered, .captured = atomic_load_acq_int(&b->captured) != 0,
		.taken = b->taken, .stopped = stage == TX2_BACK_STOP,
		.rejected = atomic_load_acq_int(&b->rejected)
	};
}
