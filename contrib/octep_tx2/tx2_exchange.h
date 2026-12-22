/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * RPC transport for a single verified 4 KiB busdma mapping. Use the
 * octep low-ring order and the actual TX2 descriptor and reply checks.
 * Requires the exclusive PF lock for the whole call. No queue traffic.
 */
#ifndef XGS_TX2_EXCHANGE_H
#define XGS_TX2_EXCHANGE_H

#include "tx2_transport.h"
#include "tx2_flight.h"
#include "tx2_master.h"
#include <sys/sbuf.h>

struct tx2_exchange {
	struct tx2_flight flight;
	unsigned polls, cmd, count;
	uint8_t echo, flag;
	bool trailer, bounded;
};

static struct tx2_exchange exchange;

static int
tx2_exchange_sync(void *arg, int before)
{
	struct tx2_softc *sc = arg;
	struct tx2_buffer *b = &sc->lab.arena->region[TX2_BUF_RPC];
	struct tx2_rpc *rpc = sc->lab.rpc;
	const uint8_t *p = b->memory;
	unsigned size;

	if (tx2_transport_guard(sc, false) || rpc->phase != TX2_RPC_PENDING ||
	    b->iova != rpc->iova || b->size != TX2_RPC_PAGE_BYTES || tx2_hold_mapping(sc, 1))
		return (EIO);
	if (before) {
		bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
		return (0);
	}
	bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
	exchange.flag = p[2];
	exchange.echo = p[3];
	size = TX2_RPC_HEADER_BYTES + ((le16dec(p + 6) + 3U) & ~3U);
	if (size <= b->size - TX2_RPC_TRAILER_BYTES)
		exchange.trailer = le32dec(p + size) == le32dec(p) + rpc->completed + 1U;
	/* Beyond both the padded request and the largest legal reply, the
	 * zeroed page must be untouched. Never expose raw page contents. */
	size = rpc->cmd == TX2_LIF_PLATFORM ? 244 : 28;
	for (unsigned off = size; off < b->size; off++)
		if (p[off] != 0)
			return (EOVERFLOW);
	exchange.bounded = true;
	return (0);
}

static int
tx2_exchange_stage(void *arg, const struct tx2_rpc_post *post)
{
	struct tx2_softc *sc = arg;
	struct tx2_transport *t = sc->lab.transport;
	unsigned slot = t->rpc.completed;
	unsigned off = slot * TX2_RPC_DESC_BYTES;
	unsigned length = slot == 0 ? 0 : slot == 2 ? 18 : slot == 4 ? 4 : 12;

	if (slot >= 5 || t->bells != slot + 1 || t->stores != 3 + slot * 3 ||
	    post->posted != slot + 1 || post->offset != TX2_RPC_DESC_OFF + off ||
	    le64dec(post->desc) != sc->lab.arena->region[TX2_BUF_RPC].iova ||
	    le64dec(post->desc + 8) != (0x20000U | length) ||
	    tx2_transport_snapshot(sc, false) ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 1, slot, slot) ||
	    tx2_transport_slot(t, slot, NULL))
		return (EPROTO);
	if (tx2_transport_write(sc, 2, off, le64dec(post->desc)) ||
	    tx2_transport_write(sc, 2, off + 8, le64dec(post->desc + 8)) ||
	    tx2_transport_slot(t, slot, post->desc))
		return (EIO);
	return (0);
}

static int
tx2_exchange_master(void *arg, int enable)
{
	struct tx2_softc *sc = arg;
	struct tx2_transport *t = sc->lab.transport;
	unsigned slot = t->rpc.completed;

	if (!enable)
		return (tx2_master_off(sc));
	if (tx2_hold(sc, 1) || tx2_transport_map(sc) ||
	    tx2_transport_snapshot(sc, false) ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 1, slot, slot) ||
	    pci_enable_busmaster(sc->dev) != 0)
		return (EBUSY);
	return (tx2_transport_guard(sc, true));
}

static int
tx2_exchange_publish(void *arg, uint64_t count)
{
	struct tx2_softc *sc = arg;
	struct tx2_transport *t = sc->lab.transport;

	if (tx2_transport_write(sc, 1, TX2_RPC_POSTED, count) ||
	    tx2_transport_snapshot(sc, true) ||
	    !tx2_rpc_matches(t->state, sizeof(t->state), 1, count, count - 1))
		return (EIO);
	return (0);
}

static int
tx2_exchange_notify(void *arg)
{
	return (tx2_transport_notify(arg, true));
}

static int
tx2_exchange_wait(void *arg, uint64_t count)
{
	struct tx2_softc *sc = arg;
	struct tx2_transport *t = sc->lab.transport;
	sbintime_t until = sbinuptime() + 2 * SBT_1S;
	uint64_t done;

	do {
		exchange.polls++;
		if (tx2_transport_guard(sc, true) ||
		    tx2_read(t->page, 1, TX2_RPC_DONE, 8, &done))
			return (EIO);
		if (done == count) {
			if (tx2_transport_snapshot(sc, true) ||
			    !tx2_rpc_matches(t->state, sizeof(t->state), 1, count, count))
				return (EPROTO);
			/* Let the final posted response reach the still-pinned
			 * page. Actual completion also requires a valid trailer. */
			DELAY(100);
			return (0);
		}
		if (done != count - 1)
			return (EPROTO);
		if (exchange.polls < 100)
			DELAY(20);
		else
			pause("tx2rpc", 1);
	} while (exchange.polls < 2200 && sbinuptime() < until);
	return (ETIMEDOUT);
}

static int
tx2_exchange_drain(void *arg)
{
	struct tx2_softc *sc = arg;

	if (tx2_master_drain(sc, 1) || tx2_transport_snapshot(sc, false) ||
	    tx2_hold(sc, 1))
		return (EIO);
	return (0);
}

static int
tx2_exchange_call(struct tx2_softc *sc, unsigned index, const struct tx2_lif_evidence *proof)
{
	static const struct tx2_flight_ops ops = {
		.sync = tx2_exchange_sync, .stage = tx2_exchange_stage, .master = tx2_exchange_master,
		.publish = tx2_exchange_publish, .notify = tx2_exchange_notify,
		.wait = tx2_exchange_wait, .drain = tx2_exchange_drain
	};
	static const unsigned cmds[] = {
		TX2_LIF_PLATFORM, TX2_LIF_READ, TX2_LIF_ADD, TX2_LIF_READ, TX2_LIF_PPORT
	};
	struct tx2_transport *t = sc->lab.transport;
	struct tx2_rpc_page page;
	struct tx2_buffer *b;

	if (index >= nitems(cmds) || t == NULL || !t->configured || sc->lab.rpc != &t->rpc ||
	    t->rpc.phase != TX2_RPC_READY || t->rpc.completed != index ||
	    (proof != NULL && (proof->jack != 1 || proof->tag != 0x8446)) ||
	    tx2_hold(sc, 1) || tx2_transport_map(sc) || tx2_transport_snapshot(sc, false) ||
	    tx2_transport_slot(t, index, NULL))
		return (EBUSY);
	b = &sc->lab.arena->region[TX2_BUF_RPC];
	page = (struct tx2_rpc_page){ b->memory, b->size, b->iova, 1 };
	exchange = (struct tx2_exchange){ .count = index + 1, .cmd = cmds[index] };
	return (tx2_fly(&exchange.flight, &t->rpc, t->state, &page, cmds[index],
	    index ? tx2_lif_ids[0] : 0, proof, &ops, sc));
}

static int
tx2_sysctl_exchange(SYSCTL_HANDLER_ARGS)
{
	struct tx2_softc *sc = arg1;
	const struct tx2_flight *f = &exchange.flight;
	const struct tx2_rpc *r;
	struct sbuf *sb;
	int error;

	sb = sbuf_new_for_sysctl(NULL, NULL, 512, req);
	if (sb == NULL)
		return (ENOMEM);
	sx_slock(&sc->lock);
	r = sc->lab.rpc;
	sbuf_printf(sb, "index=%u cmd=%u staged=%u master_on=%u posted=%u notified=%u polls=%u "
	    "done=%u master_off=%u drained=%u synced=%u flag=%u echo=%u trailer=%d bounded=%d "
	    "complete=%u error=%d", exchange.count, exchange.cmd, f->staged, f->enabled, f->published,
	    f->notified, exchange.polls, f->done, f->disabled, f->drained, f->returned, exchange.flag,
	    exchange.echo, exchange.trailer, exchange.bounded, f->complete, f->error);
	if (r != NULL) {
		sbuf_printf(sb, "\nphase=%u completed=%u rc=%u length=%u", r->phase, r->completed,
		    r->rc, r->reply_len);
		if (r->completed >= 1)
			sbuf_printf(sb, "\nXGS_1UL AMDA0203-0002 platform=%u cores=%u max_ifaces=%u "
			    "rpc_rings=%u PF=%u VF=%u workers=%u", r->platform.id, r->platform.cores,
			    r->platform.max_ifaces, r->platform.rpc_rings, r->platform.num_pfs,
			    r->platform.num_vfs, r->platform.num_workers);
		if (r->completed >= 2)
			sbuf_printf(sb, "\nlif=%u mac_set=%d mtu=%u flags=%#x df=%u plan=%u", r->iface,
			    memcmp(r->entry.mac, "\0\0\0\0\0", 6) != 0, r->entry.mtu, r->entry.flags,
			    r->entry.df, r->plan.phase);
	}
	sx_sunlock(&sc->lock);
	error = sbuf_finish(sb);
	sbuf_delete(sb);
	return (error);
}
#endif
