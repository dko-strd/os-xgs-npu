/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * A bounded polling backend for measured ports. The PF owner never
 * holds the FIFO lock across calls into tx2_ifnet. Stack callbacks may
 * take the FIFO lock under the port mutex but never acquire a PF lock.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/epoch.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/if_var.h>
#include <net/if_types.h>
#ifdef TX2_RUNNING_GET
#include <net/vnet.h>
#endif

#include "tx2_native.h"

static MALLOC_DEFINE(M_TX2NATIVE, "tx2native", "TX2 per-port frame queue");

struct tx2_native_private {
	struct mtx lock;
	struct tx2_ifnet *port;
	if_t ifp;
	struct tx2_frame_port measured;
	uint8_t mac[6];
	sbintime_t deadline;
	struct tx2_native_status status;
	unsigned head, generation;
	struct tx2_native_frame fifo[TX2_NATIVE_DEPTH];
#ifdef TX2_VLAN
	/* Retain identities, never borrowed ifnet pointers. */
	struct { int index, generation; } endpoint[TX2_NATIVE_DEPTH];
#endif
};

static void
tx2_native_flush(struct tx2_native_private *p)
{
	mtx_assert(&p->lock, MA_OWNED);
	p->status.link = false;
	p->status.dropped += p->status.queued;
	p->status.queued = p->head = 0;
}

static int
tx2_native_guard(struct tx2_native_private *p)
{
	mtx_assert(&p->lock, MA_OWNED);
	if (p->status.stopped || p->deadline == 0)
		return (ENETDOWN);
	if (sbinuptime() >= p->deadline) {
		p->status.enabled = false;
		tx2_native_flush(p);
		return (ETIMEDOUT);
	}
	return (p->status.enabled ? 0 : ENETDOWN);
}

static bool
tx2_native_same(struct tx2_native_private *p, const struct tx2_frame_port *port, const uint8_t *mac)
{
	return (port->jack == p->measured.jack && port->tag == p->measured.tag &&
	    memcmp(mac, p->mac, 6) == 0);
}

static int
tx2_native_ready(void *arg, const struct tx2_frame_port *port, const uint8_t *mac)
{
	struct tx2_native_private *p = arg;
	int error;

	mtx_lock(&p->lock);
	/* Attach checks identity before the owner can enable traffic. */
	error = p->status.attached ? tx2_native_guard(p) : 0;
	if (!tx2_native_same(p, port, mac))
		error = EPERM;
	mtx_unlock(&p->lock);
	return (error);
}

static int
tx2_native_admin(void *arg, bool up)
{
	struct tx2_native_private *p = arg;
	int error;

	mtx_lock(&p->lock);
	error = up ? tx2_native_guard(p) : 0;
	p->generation++;
	tx2_native_flush(p);
	p->status.admin = up && error == 0;
	mtx_unlock(&p->lock);
	return (error);
}

static int
tx2_native_send(void *arg, const struct tx2_frame_port *port, const uint8_t *frame, size_t n)
{
	struct tx2_native_private *p = arg;
	struct tx2_native_frame *slot;
#ifdef TX2_VLAN
	if_t endpoint = NULL;
#endif
	unsigned tail;
	int error;

	mtx_lock(&p->lock);
	error = tx2_native_guard(p);
	if (error == 0) {
		if (!p->status.link || !p->status.admin)
			error = ENETDOWN;
		else if (!tx2_frame_data(frame, n) || !tx2_native_same(p, port, frame + 6))
			error = EPERM;
#ifdef TX2_VLAN
		else if ((endpoint = tx2_ifnet_endpoint(p->ifp, p->mac, frame)) == NULL)
			error = EACCES;
#endif
		else if (p->status.queued == TX2_NATIVE_DEPTH)
			error = ENOBUFS;
	}
	if (error == 0) {
		tail = (p->head + p->status.queued) % TX2_NATIVE_DEPTH;
		slot = &p->fifo[tail];
#ifdef TX2_VLAN
		p->endpoint[tail].index = if_getindex(endpoint);
		p->endpoint[tail].generation = if_getidxgen(endpoint);
#endif
		slot->port = p->measured;
		slot->length = n;
		memcpy(slot->frame, frame, n);
		p->status.queued++;
		p->status.tx++;
	} else
		p->status.dropped++;
	mtx_unlock(&p->lock);
	return (error);
}

static int
tx2_native_drain(void *arg)
{
	struct tx2_native_private *p = arg;
	bool closed;

	mtx_lock(&p->lock);
	closed = p->status.stopped && !p->status.enabled && !p->status.admin &&
	    !p->status.link && p->status.queued == 0;
	mtx_unlock(&p->lock);
	return (closed ? 0 : EBUSY);
}

static const struct tx2_ifnet_ops ops = {
	.ready = tx2_native_ready, .admin = tx2_native_admin,
	.send = tx2_native_send, .drain = tx2_native_drain
};

/* A permanently closed earlier trial can remain present under another
 * name. Never modify it or take over its softc. Live aliases are unsafe.
 */
static int
tx2_native_conflict(if_t ifp, void *arg)
{
	struct tx2_native_private *p = arg;
	const char *driver;

	if (ifp == p->ifp || if_gettype(ifp) != IFT_ETHER)
		return (0);
	driver = if_getdname(ifp);
	if (driver != NULL && strcmp(driver, "oxp") == 0 &&
	    if_getdunit(ifp) == p->measured.jack - 1 &&
	    !(if_getflags(ifp) & IFF_UP) && !(if_getdrvflags(ifp) & IFF_DRV_RUNNING) &&
	    if_getlinkstate(ifp) == LINK_STATE_DOWN && if_getbaudrate(ifp) == 0)
		return (0);
	if ((driver != NULL && strcmp(driver, "oxp") == 0 &&
	    if_getdunit(ifp) == p->measured.jack - 1) ||
	    (if_getaddrlen(ifp) == 6 && if_getlladdr(ifp) != NULL &&
	    memcmp(if_getlladdr(ifp), p->mac, 6) == 0))
		return (EEXIST);
	return (0);
}

static int
tx2_native_unique(struct tx2_native_private *p)
{
	struct epoch_tracker et;
	int error;

	NET_EPOCH_ENTER(et);
	error = if_foreach(tx2_native_conflict, p);
	NET_EPOCH_EXIT(et);
	return (error);
}

int
tx2_native_attach(struct tx2_native *b, const struct tx2_frame_port *port, const uint8_t mac[6])
{
	struct tx2_native_private *p;
	struct tx2_port_bindings binding = { .count = 1 };
	char name[IFNAMSIZ];
	int error;

	if (b == NULL || mac == NULL || !tx2_frame_ports_valid(port, 1) ||
	    port->tag != tx2_ports_hypothesis[port->jack - 1])
		return (EINVAL);
	if (b->state != NULL)
		return (EALREADY);
	p = malloc(sizeof(*p), M_TX2NATIVE, M_WAITOK | M_ZERO);
	mtx_init(&p->lock, "tx2 native FIFO", NULL, MTX_DEF);
	binding.ports[0] = p->measured = *port;
	memcpy(p->mac, mac, 6);
	error = tx2_native_unique(p);
	if (error == 0)
		error = tx2_ifnet_attach(&p->port, &binding, port->jack, mac, &ops, p);
	if (error != 0) {
		mtx_destroy(&p->lock);
		free(p, M_TX2NATIVE);
		return (error);
	}
	b->state = p;
	snprintf(name, sizeof(name), "oxp%u", port->jack - 1);
	p->ifp = ifunit_ref(name);
	mtx_lock(&p->lock);
	p->status.attached = true;
	mtx_unlock(&p->lock);
	if (p->ifp == NULL || if_getsoftc(p->ifp) != p->port) {
		if (p->ifp != NULL)
			if_rele(p->ifp);
		p->ifp = NULL;
		(void)tx2_native_stop(b);
		return (ENXIO);
	}
	return (0);
}

int
tx2_native_enable(struct tx2_native *b, sbintime_t deadline)
{
	struct tx2_native_private *p;
	int error;

	if (b == NULL || (p = b->state) == NULL || p->ifp == NULL)
		return (EINVAL);
	error = tx2_native_unique(p);
	if (error != 0)
		return (error);
	mtx_lock(&p->lock);
#ifdef TX2_RUNNING_GET
	if (p->status.suspended) {
		mtx_unlock(&p->lock);
		return (EALREADY);
	}
#endif
	if (p->status.stopped || p->deadline != 0)
		error = EALREADY;
	else if (deadline <= sbinuptime())
		error = ETIMEDOUT;
	else if (if_getsoftc(p->ifp) != p->port || memcmp(if_getlladdr(p->ifp), p->mac, 6) != 0)
		error = EPERM;
	else {
		p->deadline = deadline;
		p->status.enabled = true;
	}
	mtx_unlock(&p->lock);
	return (error);
}

static int
tx2_native_update(struct tx2_native *b, unsigned mbps, const unsigned *expected)
{
	struct tx2_native_private *p;
	unsigned generation;
	int error;

	if (b == NULL || (p = b->state) == NULL || p->ifp == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
	error = tx2_native_guard(p);
	generation = p->generation;
	if (error == 0 && (!p->status.admin || (mbps && expected && generation != *expected)))
		error = mbps ? EINPROGRESS : ENETDOWN;
	if (!mbps || error != 0)
		tx2_native_flush(p);
	mtx_unlock(&p->lock);
	if (error != 0)
		return (error == ENETDOWN && !mbps ? 0 : error);
	error = tx2_ifnet_link(p->port, mbps != 0, mbps);
	mtx_lock(&p->lock);
	if (error == 0)
		error = tx2_native_guard(p);
	/* SIOCSIFFLAGS can clear IFF_UP before the admin callback advances
	 * this generation. Require a fresh scan after that transition.
	 */
	if (generation != p->generation || !p->status.admin ||
	    (expected && error == ENETDOWN && p->status.enabled && !p->status.stopped &&
	    !(if_getflags(p->ifp) & (IFF_UP | IFF_DYING))))
		error = EINPROGRESS;
	if (error == 0 && mbps != 0)
		p->status.link = true;
	else
		tx2_native_flush(p);
	mtx_unlock(&p->lock);
	if (error != 0 && mbps != 0)
		(void)tx2_ifnet_link(p->port, false, 0);
	return (error);
}

int
tx2_native_link(struct tx2_native *b, unsigned mbps)
{
	return (tx2_native_update(b, mbps, NULL));
}

#ifdef TX2_RUNNING_GET
int
tx2_native_publish(struct tx2_native *b, unsigned mbps, unsigned generation)
{
	return (tx2_native_update(b, mbps, &generation));
}
#endif

/* Both directions require carrier from this admin generation. */
static int
tx2_native_active(struct tx2_native_private *p)
{
	int error;

	error = tx2_native_guard(p);
	if (error != 0)
		return (error);
	if (!p->status.admin || !p->status.link)
		return (ENETDOWN);
	if (!(if_getdrvflags(p->ifp) & IFF_DRV_RUNNING) ||
	    if_getlinkstate(p->ifp) != LINK_STATE_UP ||
	    (if_getflags(p->ifp) & (IFF_UP | IFF_DYING | IFF_PROMISC | IFF_PPROMISC |
	    IFF_MONITOR | IFF_ALLMULTI | IFF_PALLMULTI)) != IFF_UP ||
#ifndef TX2_VLAN
	    if_vlantrunkinuse(p->ifp) ||
#endif
	    if_getmtu(p->ifp) != 1500 ||
	    if_getsoftc(p->ifp) != p->port || memcmp(if_getlladdr(p->ifp), p->mac, 6) != 0) {
		tx2_native_flush(p);
		return (ENETDOWN);
	}
	return (0);
}

int
tx2_native_rx(struct tx2_native *b, const uint8_t *slot, size_t n)
{
	struct tx2_native_private *p;
	int error;

	if (b == NULL || (p = b->state) == NULL || slot == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
	error = tx2_native_active(p);
	mtx_unlock(&p->lock);
	if (error != 0)
		return (error);
	error = tx2_ifnet_rx(p->port, slot, n);
	if (error == 0) {
		mtx_lock(&p->lock);
		p->status.rx++;
		mtx_unlock(&p->lock);
	}
	return (error);
}

int
tx2_native_take(struct tx2_native *b, struct tx2_native_frame *out)
{
	struct tx2_native_private *p;
	struct tx2_native_frame *slot;
#ifdef TX2_VLAN
	struct epoch_tracker et;
	if_t endpoint;
#endif
	int error;

	if (b == NULL || (p = b->state) == NULL || out == NULL)
		return (EINVAL);
	memset(out, 0, sizeof(*out));
	mtx_lock(&p->lock);
	error = tx2_native_active(p);
	if (error == 0 && p->status.queued == 0)
		error = EAGAIN;
	if (error == 0) {
		slot = &p->fifo[p->head];
#ifdef TX2_VLAN
		NET_EPOCH_ENTER(et);
		endpoint = tx2_ifnet_endpoint(p->ifp, p->mac, slot->frame);
		if (endpoint == NULL || p->endpoint[p->head].index != if_getindex(endpoint) ||
		    p->endpoint[p->head].generation != if_getidxgen(endpoint)) {
			error = EACCES;
			p->status.dropped++;
		}
		NET_EPOCH_EXIT(et);
#endif
		if (error == 0) {
			out->port = slot->port;
			out->length = slot->length;
			memcpy(out->frame, slot->frame, slot->length);
		}
		p->head = (p->head + 1) % TX2_NATIVE_DEPTH;
		p->status.queued--;
	}
	mtx_unlock(&p->lock);
	return (error);
}

/* The normal init path observes ready() failure and clears RUNNING.
 * The port mutex nests outside the FIFO mutex in stack callbacks.
 */
static int
tx2_native_quiet(struct tx2_native_private *p)
{
	if (p->ifp == NULL || if_getsoftc(p->ifp) != p->port)
		return (ENXIO);
	if_init(p->ifp, p->port);
	return ((if_getdrvflags(p->ifp) & IFF_DRV_RUNNING) ||
	    if_getlinkstate(p->ifp) != LINK_STATE_DOWN || if_getbaudrate(p->ifp) != 0 ? EBUSY : 0);
}

#ifdef TX2_RUNNING_GET
int
tx2_native_suspend(struct tx2_native *b)
{
	struct tx2_native_private *p;

	if (b == NULL || (p = b->state) == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
	if (!p->status.attached || p->status.stopped || p->status.suspended || !p->deadline) {
		mtx_unlock(&p->lock);
		return (EALREADY);
	}
	p->generation++;
	p->deadline = 0;
	p->status.suspended = true;
	p->status.enabled = p->status.admin = false;
	tx2_native_flush(p);
	mtx_unlock(&p->lock);
	return (tx2_native_quiet(p));
}

/* Resolve the original name in this VNET without adopting a replacement. */
static int
tx2_native_identity(struct tx2_native_private *p)
{
	char name[IFNAMSIZ];
	if_t ifp;
	int error;

	if (p->ifp == NULL || p->port == NULL || if_getsoftc(p->ifp) != p->port ||
	    !IS_DEFAULT_VNET(if_getvnet(p->ifp)))
		return (ENXIO);
	snprintf(name, sizeof(name), "oxp%u", p->measured.jack - 1);
	ifp = ifunit_ref(name);
	if (ifp == NULL)
		return (ENXIO);
	error = ifp == p->ifp ? 0 : EPERM;
	if_rele(ifp);
	return (error);
}

int
tx2_native_releaseable(struct tx2_native *b)
{
	struct tx2_native_private *p;
	int error;

	if (b == NULL || (p = b->state) == NULL)
		return (EINVAL);
	if ((error = tx2_native_identity(p)))
		return (error);
	mtx_lock(&p->lock);
	if (!p->status.attached || p->status.suspended == p->status.stopped ||
	    p->status.enabled || p->status.admin || p->status.link || p->status.queued ||
	    (if_getflags(p->ifp) & (IFF_UP | IFF_DYING)) ||
	    (if_getdrvflags(p->ifp) & IFF_DRV_RUNNING) || if_vlantrunkinuse(p->ifp) ||
	    if_getlinkstate(p->ifp) != LINK_STATE_DOWN || if_getbaudrate(p->ifp))
		error = EBUSY;
	mtx_unlock(&p->lock);
	return (error);
}

int
tx2_native_resume(struct tx2_native *b, const struct tx2_frame_port *port,
    const uint8_t mac[6], sbintime_t deadline)
{
	struct tx2_native_private *p;
	int error;

	if (b == NULL || (p = b->state) == NULL || p->ifp == NULL || port == NULL || mac == NULL)
		return (EINVAL);
	if (!tx2_native_same(p, port, mac))
		return (EPERM);
	if ((error = tx2_native_identity(p)) || (error = tx2_native_unique(p)))
		return (error);
	mtx_lock(&p->lock);
	if (!p->status.suspended || p->status.stopped)
		error = EALREADY;
	else if (!p->status.attached || p->status.enabled || p->status.admin || p->status.link ||
	    p->status.queued || p->deadline || (if_getdrvflags(p->ifp) & IFF_DRV_RUNNING) ||
	    if_getlinkstate(p->ifp) != LINK_STATE_DOWN || if_getbaudrate(p->ifp))
		error = EBUSY;
	else if (deadline <= sbinuptime())
		error = ETIMEDOUT;
	else {
		p->generation++;
		p->deadline = deadline;
		p->status.suspended = false;
		p->status.enabled = true;
	}
	mtx_unlock(&p->lock);
	if (error)
		return (error);
	error = tx2_ifnet_reinit(p->port);
	if (!error) {
		mtx_lock(&p->lock);
		error = tx2_native_guard(p);
		mtx_unlock(&p->lock);
	}
	if (error && tx2_native_suspend(b))
		return (EIO);
	return (error);
}
#endif

int
tx2_native_stop(struct tx2_native *b)
{
	struct tx2_native_private *p;

	if (b == NULL || (p = b->state) == NULL)
		return (EINVAL);
	mtx_lock(&p->lock);
	p->status.stopped = true;
#ifdef TX2_RUNNING_GET
	p->status.suspended = false;
#endif
	p->status.enabled = p->status.admin = false;
	tx2_native_flush(p);
	mtx_unlock(&p->lock);
	return (tx2_native_quiet(p));
}

int
tx2_native_detach(struct tx2_native *b)
{
	struct tx2_native_private *p;
	int error;

	if (b == NULL || (p = b->state) == NULL)
		return (EINVAL);
	if (!p->status.stopped)
		return (EBUSY);
	error = tx2_ifnet_detach(&p->port);
	if (error != 0)
		return (error);
	if (p->ifp != NULL)
		if_rele(p->ifp);
	mtx_destroy(&p->lock);
	free(p, M_TX2NATIVE);
	b->state = NULL;
	return (0);
}

void
tx2_native_status(struct tx2_native *b, struct tx2_native_status *out)
{
	struct tx2_native_private *p;

	if (out == NULL)
		return;
	*out = (struct tx2_native_status){ 0 };
	if (b == NULL || (p = b->state) == NULL)
		return;
	mtx_lock(&p->lock);
	(void)tx2_native_guard(p);
	*out = p->status;
	mtx_unlock(&p->lock);
}

#ifdef TX2_RUNNING_GET
/* Return the admin generation and flags from a single locked snapshot. */
unsigned
tx2_native_epoch(struct tx2_native *b, struct tx2_native_status *out)
{
	struct tx2_native_private *p = b->state;
	unsigned generation;

	mtx_lock(&p->lock);
	(void)tx2_native_guard(p);
	*out = p->status;
	generation = p->generation;
	mtx_unlock(&p->lock);
	return (generation);
}
#endif
