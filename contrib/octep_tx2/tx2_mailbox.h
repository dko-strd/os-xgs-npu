/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Common guarded access to the first NetAgent command page.
 * Request and response words use the native little-endian PCI layout.
 */
#ifndef XGS_TX2_MAILBOX_H
#define XGS_TX2_MAILBOX_H

#include "tx2_companion.h"
#include "tx2_discover.h"
#ifdef TX2_DATA
#include "tx2_data.h"
#ifdef TX2_PACKET_NWA
static uint64_t tx2_mb_packet;
#ifdef TX2_RUNNING_GET
static bool tx2_polling;
static int tx2_running_guard(struct tx2_softc *);
static inline bool tx2_running_expired(void);
#endif
#endif

/* The boot sequence requires the untouched SDP acknowledgement.
 * A later, quiescent companion may attest a completed packet count
 * under the PF lock, using its pinned owner and stopped queue image.
 */
static inline int
tx2_mb_counter(struct tx2_softc *sc)
{
#ifdef TX2_PACKET_NWA
#ifdef TX2_RUNNING_GET
	if (tx2_polling)
		return (tx2_running_guard(sc));
#endif
	return (tx2_data_pkt(sc, tx2_mb_packet));
#else
	return (tx2_data_ack(sc));
#endif
}
#endif

static int
tx2_mb_read(void *arg, unsigned off, uint32_t *word)
{
	struct tx2_softc *sc = arg;
	uint64_t val;

	if (off >= TX2_MB_REPLY + TX2_NWA_INIT_BYTES ||
	    tx2_read(sc->page, 3, off, 4, &val) != 0)
		return (EIO);
	*word = val;
	return (0);
}

static int
tx2_mb_check(void *arg)
{
	struct tx2_softc *sc = arg;
	uint32_t word;

	sx_assert(&sc->lock, SA_XLOCKED);
	if (stopping || sc->lab.offer.trace.phase != TX2_SDP_ACK_SEEN ||
	    !sc->state.ready || sc->state.fw.cookie != TX2_MB_COOKIE ||
	    sc->state.fw.body != TX2_MB_BODY ||
#ifdef TX2_DATA
	    tx2_mb_counter(sc) ||
	    tx2_mb_read(sc, 8, &word) || word != 0x7fcc ||
	    tx2_mb_read(sc, 12, &word) || word != 0x8000 ||
	    tx2_mb_read(sc, 16, &word) || word != 0x8000 ||
#else
	    tx2_stopped_pair(sc) ||
#endif
	    tx2_mb_read(sc, 0, &word) || word != TX2_MB_COOKIE ||
	    tx2_mb_read(sc, 4, &word) || word != TX2_MB_BODY)
		return (ENXIO);
	return (0);
}

/* Only the fixed request words, length and TURN are host owned. */
static inline int
tx2_mb_store(struct tx2_softc *sc, unsigned off, uint32_t value, uint32_t expected_turn)
{
	register_t flags;
	uint32_t status, turn;
	bool ack = expected_turn == 1;
	bool valid;

	if (expected_turn > 2 || (off != TX2_MB_TURN && off != TX2_MB_REQ_LEN &&
	    (off < TX2_MB_BODY || off >= TX2_MB_BODY + 32 || (off & 3) != 0)) ||
	    (ack && (off != TX2_MB_TURN || value != 2)) ||
	    (!ack && off == TX2_MB_TURN && value != 1))
		return (EINVAL);
	if (tx2_mb_check(sc) || tx2_mb_read(sc, TX2_MB_STATUS, &status) ||
	    tx2_mb_read(sc, TX2_MB_TURN, &turn) ||
	    status != (uint32_t)ack || turn != expected_turn)
		return (EBUSY);
	flags = intr_disable();
	bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
	    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
	valid = bus_read_8(sc->bar0, TX2_SCRATCH) == TX2_EXPECTED_SCRATCH;
#ifdef TX2_RUNNING_GET
	if (tx2_polling && tx2_running_expired())
		valid = false;
#endif
	if (valid) {
		bus_space_write_4(X86_BUS_SPACE_MEM, sc->page[3].handle, off, value);
		bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
		    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
	}
	intr_restore(flags);
	return (valid ? 0 : EIO);
}

static inline int
tx2_mb_wait(void *arg, uint32_t expected)
{
	struct tx2_softc *sc = arg;
	uint32_t status;
	sbintime_t until = sbinuptime() + (expected ? 30 * SBT_1S : SBT_1S);

	do {
#ifdef TX2_DATA
		if (tx2_mb_counter(sc) ||
#else
		if (!tx2_ring_state(sc, TX2_CLAIM_CTL) ||
#endif
		    tx2_mb_read(sc, TX2_MB_STATUS, &status) || status > 1)
			return (EIO);
		if (status == expected) {
			bus_space_barrier(X86_BUS_SPACE_MEM, sc->page[3].handle, 0, PAGE_SIZE,
			    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
			return (0);
		}
		pause("tx2nwa", 1);
	} while (sbinuptime() < until);
	return (ETIMEDOUT);
}

#endif
