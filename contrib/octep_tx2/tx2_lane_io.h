/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Continue the existing LO ring. Keep IQ0 and every OQ disabled.
 * One synchronized call on the original page. Never retry a store,
 * change a mapping, clear LO or touch the GIC distributor for reads.
 */
#ifndef XGS_TX2_LANE_IO_H
#define XGS_TX2_LANE_IO_H

#include "tx2_fabric.h"

struct tx2_lane_receipt {
	unsigned seq, cmd, slot, polls, flag, echo, length, pad;
	bool handed, staged, master, posted, notified, done, off, drained, returned, complete;
	int error;
};

/* Unlike tx2_engine_guard the done counter may advance here. The
 * original layout, device, memory, owner and packet count may not.
 */
static int
tx2_lane_valid(struct tx2_softc *sc, const struct tx2_fabric *f, bool master)
{
	struct tx2_transport *t = sc->lab.transport;
	const uint32_t *map = sc->state.fw.map;
	uint64_t word;

	if (tx2_fabric_owner(sc) != f || tx2_active_lane != &f->lane ||
	    !sc->state.ready || sc->state.ring_ctl != TX2_RINGS_CTL ||
	    !tx2_valid_map(map) || map[13] != TX2_RPC_BASE || map[15] != TX2_RPC_SPI || map[16] != 5 ||
	    t == NULL || !t->configured || t->mapped != 3 || sc->lab.rpc != &t->rpc ||
	    sc->lab.rings == NULL || sc->lab.rings->phase != TX2_RINGS_PROGRAMMED ||
	    sc->lab.rings->stores != TX2_STORAGE_PROGRAMMED ||
	    !tx2_lab_mode(sc, master) ||
	    pci_read_config(sc->dev, sc->lab.pcie + PCIER_DEVICE_CTL, 2) != 0x2950 ||
	    tx2_arena_owned(sc->dev, sc->lab.tag, sc->lab.arena) ||
	    !tx2_ring_state(sc, TX2_RINGS_CTL) ||
	    tx2_data_read(sc, TX2_IN_PKT_CNT0, &word) || word != f->old.packet ||
	    tx2_read(t->page, 1, 0, 8, &word) || word != le64dec(t->state))
		return (EIO);
	return (0);
}

/* Only steps 0 (address), 1 (request length/flags) and 2 (posted)
 * exist. Derive every destination and value here. Check the original
 * completed slot before the first store, including on each ring wrap.
 */
static int
tx2_lane_write(struct tx2_softc *sc, struct tx2_fabric *f, const struct tx2_rpc_post *p, unsigned step)
{
	struct tx2_transport *t = sc->lab.transport;
	const struct tx2_rpc_lane *l = &f->lane;
	unsigned count = l->bank.completed, slot = tx2_rpc_lane_slot(l);
	unsigned offset = slot * TX2_RPC_DESC_BYTES;
	unsigned length = (count - 1) % 4;
	bus_space_handle_t h;
	register_t flags;
	uint64_t word;
	bool valid;

	length = length == 1 ? 18 : length == 3 ? 4 : 12;
	if (step > 2 || count < 5 || count >= TX2_RPC_LANE_CALLS ||
	    l->phase != (step == 2 ? TX2_RPC_LANE_PENDING : TX2_RPC_LANE_STAGED) ||
	    p->posted != count + 1 || p->offset != TX2_RPC_DESC_OFF + offset ||
	    le64dec(p->desc) != sc->lab.arena->region[TX2_BUF_RPC].iova ||
	    le64dec(p->desc + 8) != (0x20000U | length) ||
	    tx2_lane_valid(sc, f, step == 2) || tx2_engine_guard(sc, step == 2) ||
	    t->stores != 3 + count * 3 + step || t->bells != 1 + count)
		return (EPROTO);
	if (step == 2) {
		if (tx2_transport_slot(t, slot, p->desc))
			return (EIO);
		h = t->page[1].handle;
		offset = TX2_RPC_POSTED;
		word = count + 1;
	} else {
		if (!step && tx2_transport_slot(t, slot, l->slots[slot]))
			return (EIO);
		h = t->page[2].handle;
		offset += step * 8;
		word = step ? 0x20000U | length : l->iova;
	}
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	if (valid) {
		bus_space_barrier(X86_BUS_SPACE_MEM, h, offset, 8, BUS_SPACE_BARRIER_WRITE);
		t->stores++;
		bus_space_write_8(X86_BUS_SPACE_MEM, h, offset, word);
		bus_space_barrier(X86_BUS_SPACE_MEM, h, offset, 8,
		    BUS_SPACE_BARRIER_WRITE | BUS_SPACE_BARRIER_READ);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_lane_signal(struct tx2_softc *sc, struct tx2_fabric *f, struct tx2_rpc_lane_view *v)
{
	struct tx2_transport *t = sc->lab.transport;
	unsigned seq = f->lane.bank.completed + 1;
	bus_space_handle_t h;
	register_t flags;
	bool valid;

	if (f->lane.phase != TX2_RPC_LANE_PENDING || seq < 6 || seq > TX2_RPC_LANE_CALLS ||
	    tx2_lane_valid(sc, f, true) || t->bells != seq || t->stores != 3 + 3 * seq ||
	    tx2_transport_map(sc) || tx2_fabric_snapshot(t, v, false) ||
	    !tx2_rpc_matches(v->state, sizeof(v->state), 1, seq, seq - 1))
		return (EIO);
	h = t->windows[2].r_bushandle;
	flags = intr_disable();
	valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	if (valid) {
		t->bells++;
		bus_space_write_4(X86_BUS_SPACE_MEM, h, TX2_GICD_OFFSET & PAGE_MASK, TX2_RPC_SPI);
		bus_space_barrier(X86_BUS_SPACE_MEM, h, TX2_GICD_OFFSET & PAGE_MASK, 4,
		    BUS_SPACE_BARRIER_WRITE);
		valid = tx2_ring_state(sc, TX2_RINGS_CTL);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static int
tx2_lane_poll(struct tx2_softc *sc, struct tx2_fabric *f, struct tx2_rpc_lane_view *v,
    struct tx2_lane_receipt *r)
{
	sbintime_t until = sbinuptime() + 2 * SBT_1S;
	int error;

	do {
		r->polls++;
		if (tx2_lane_valid(sc, f, true) || tx2_fabric_snapshot(sc->lab.transport, v, false))
			return (EIO);
		error = tx2_rpc_lane_progress(&f->lane, v->state, sizeof(v->state));
		if (!error) {
			r->done = true;
			DELAY(100);
			return (0);
		}
		if (error != EINPROGRESS)
			return (error);
		if (r->polls < 100)
			DELAY(20);
		else
			pause("tx2lo", 1);
	} while (r->polls < 2200 && sbinuptime() < until);
	return (ETIMEDOUT);
}

/* The only exit after the PRE sync goes through the independent BME
 * stop. An unconfirmed transfer never authorizes reuse of any page.
 */
static int
tx2_lane_call(struct tx2_softc *sc, struct tx2_fabric *f, struct tx2_jacks *s,
    const struct tx2_jacks_target *target, struct tx2_lane_receipt *r)
{
	struct tx2_transport *t = sc->lab.transport;
	struct tx2_rpc_lane *l = &f->lane;
	struct tx2_rpc_lane_view v;
	struct tx2_lif_evidence proof;
	struct tx2_rpc_page page;
	struct tx2_rpc_post post;
	struct tx2_buffer *b;
	int error = EBUSY;

	*r = (struct tx2_lane_receipt){ .seq = l->call.sequence, .cmd = l->call.request.cmd,
	    .slot = tx2_rpc_lane_slot(l) };
	if (l->phase != TX2_RPC_LANE_READY || tx2_jacks_proof(s, target, &proof) ||
	    tx2_fabric_quiet(sc, f) || tx2_fabric_snapshot(t, &v, true))
		goto fail;
	b = &sc->lab.arena->region[TX2_BUF_RPC];
	page = (struct tx2_rpc_page){ b->memory, b->size, b->iova, 1 };
	error = tx2_rpc_lane_prepare(l, &proof, &v, &page, &post);
	if (error)
		goto fail;
	bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
	r->handed = true;
	error = EIO;
	if (tx2_lane_write(sc, f, &post, 0) || tx2_lane_write(sc, f, &post, 1) ||
	    tx2_fabric_snapshot(t, &v, true) || tx2_rpc_lane_staged(l, &v))
		goto stop;
	r->staged = true;
	if (tx2_storage_quiet(sc) || tx2_transport_map(sc) || tx2_engine_guard(sc, false) ||
	    tx2_data_pkt(sc, f->old.packet) || !tx2_jacks_idle(&tx2_get_ops, sc) ||
	    pci_enable_busmaster(sc->dev))
		goto stop;
	r->master = true;
	if (tx2_lane_write(sc, f, &post, 2))
		goto stop;
	r->posted = true;
	if (tx2_lane_signal(sc, f, &v))
		goto stop;
	r->notified = true;
	error = tx2_lane_poll(sc, f, &v, r);
stop:
	r->off = tx2_master_off(sc) == 0;
	r->drained = r->off && tx2_master_drain(sc, TX2_BUFFER_MAX) == 0;
	if (!r->drained)
		error = EIO;
	if (error)
		goto fail;
	error = EIO;
	if (!r->done || tx2_lane_valid(sc, f, false) || tx2_storage_quiet(sc) ||
	    tx2_fabric_snapshot(t, &v, true) || tx2_jacks_proof(s, target, &proof))
		goto fail;
	bus_dmamap_sync(b->tag, b->map, BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
	r->returned = true;
	r->flag = page.data[2];
	r->echo = page.data[3];
	r->length = le16dec(page.data + 6);
	if (r->cmd == TX2_LIF_READ && r->length == TX2_LIF_ENTRY_BYTES) {
		uint16_t pad = le16dec(page.data + TX2_RPC_HEADER_BYTES + 12);
		r->pad = pad == 0 || pad == TX2_LIF_FLAGS ? pad : UINT32_MAX;
	}
	error = tx2_rpc_lane_complete(l, &proof, &v, &page);
	if (error)
		goto fail;
	memcpy(t->state, v.state, sizeof(t->state));
	error = tx2_fabric_quiet(sc, f);
	if (error)
		goto fail;
	r->complete = true;
	return (0);
fail:
	tx2_rpc_lane_stop(l);
	f->fault = true;
	return (r->error = error);
}

#endif
