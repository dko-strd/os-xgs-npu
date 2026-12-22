/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 queue inspection and in-memory scatter list construction.
 * The scan takes a read callback only. Neither operation grants credits,
 * changes ring ownership, enables a queue or authorizes DMA.
 */
#ifndef XGS_TX2_QUEUE_H
#define XGS_TX2_QUEUE_H

#ifdef _KERNEL
#include <sys/param.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

#include "tx2_frame.h"
#include "tx2_offer.h"

/* CN9K PF BAR0. Only ring zero is addressable under TX2_CLAIM_CTL. */
#define TX2_RING_STRIDE         0x20000U
#define TX2_EPVF_RING0          0x26000U
#define TX2_EPVF_STRIDE         0x10U
#define TX2_EPVF_PF             0x800U  /* PEM2, EPF8, function zero. */
#define TX2_IN_INSTR_BADDR0     0x10020U
#define TX2_IN_INSTR_RSIZE0     0x10030U
#define TX2_IN_INSTR_DBELL0     0x10040U
#define TX2_IN_CNTS0            0x10050U
#define TX2_IN_INT_LEVELS0      0x10060U
#define TX2_OUT_CNTS0           0x10100U
#define TX2_OUT_INT_LEVELS0     0x10110U
#define TX2_OUT_SLIST_BADDR0    0x10120U
#define TX2_OUT_SLIST_RSIZE0    0x10130U
#define TX2_OUT_SLIST_DBELL0    0x10140U
#define TX2_IN_INT_MDRT_CTL1_0  0x102a0U
#define TX2_OUT_INT_MDRT_CTL1_0 0x103a0U
#define TX2_MBOX_ISM0           0x10500U
#define TX2_OUT_CNTS_ISM0       0x10510U
#define TX2_IN_CNTS_ISM0        0x10520U

/* R_IN_CONTROL, R_OUT_CONTROL writable fields on CN96XX. */
#define TX2_IN_CTL_CONFIG       0x070001efULL
#define TX2_OUT_CTL_CONFIG      0xffffffffffULL

/*
 * SFOS 22.0.3 MR-3 octeon_drv.ko, default_cn93xx_pf_conf and
 * cn93xx_setup_oq_regs. The SDK's sdp.c sets OUT_WMARK to 1024 pairs.
 * A small diagnostic ring can remain in the hardware drop state.
 */
#define TX2_IQ_DESCS            2048U
#define TX2_IQ_INSTR_BYTES      64U
#define TX2_OQ_DESCS            4096U
#define TX2_OQ_BUFSIZE          TX2_FRAME_RX_CAPACITY
#define TX2_OQ_STRIDE_MIN       2048U
#define TX2_OQ_STRIDE_MAX       4096U
#define TX2_OQ_PAGE_BYTES       4096U
#define TX2_OQ_MIN_RSIZE        16U

struct tx2_queue_side {
	uint64_t control, enable, base, size, dbell, counts, levels, ism, moderation;
};

struct tx2_queue_state {
	uint64_t epvf;
	uint64_t mailbox_ism;
	struct tx2_queue_side in, out;
	uint32_t blocked;
	bool complete;
};

#define TX2_Q_FOREIGN           (1U << 0)
#define TX2_Q_ENABLED           (1U << 1)
#define TX2_Q_BUSY              (1U << 2)
#define TX2_Q_STORAGE           (1U << 3)
#define TX2_Q_PENDING           (1U << 4)
#define TX2_Q_INTERRUPTS        (1U << 5)
#define TX2_Q_ISM               (1U << 6)
#define TX2_Q_CONTROL           (1U << 7)
#define TX2_Q_CHANGED           (1U << 8)

/*
 * Exclude the packet and byte statistics, the SDP exchange word, error
 * latches, write-only registers, other rings and all unmapped holes.
 * Reads of CNTS and DBELL do not subtract counts or issue credits.
 */
static inline bool
tx2_queue_register(unsigned reg)
{
	if ((reg & 15) != 0)
		return (false);
	return ((reg >= TX2_IN_CONTROL0 && reg <= TX2_IN_INT_LEVELS0) ||
	    (reg >= TX2_OUT_CNTS0 && reg <= TX2_OUT_ENABLE0) ||
	    reg == TX2_IN_INT_MDRT_CTL1_0 || reg == TX2_OUT_INT_MDRT_CTL1_0 ||
	    reg == TX2_IN_CNTS_ISM0 || reg == TX2_OUT_CNTS_ISM0 || reg == TX2_MBOX_ISM0 ||
	    reg == TX2_EPVF_RING0);
}

typedef int (*tx2_queue_reader)(void *, unsigned, uint64_t *);

static inline int
tx2_queue_read(tx2_queue_reader read, void *arg, unsigned reg, uint64_t *value)
{
	if (read == NULL || value == NULL)
		return (EINVAL);
	*value = UINT64_MAX;
	if (!tx2_queue_register(reg) || read(arg, reg, value) != 0)
		return (EIO);
	/*
	 * Both INT_LEVELS registers retain all 64 bits across resets.
	 * Finish collecting the safety state on an all-ones threshold.
	 * It still blocks use of the ring like any other nonzero level.
	 */
	if (*value == UINT64_MAX && reg != TX2_IN_INT_LEVELS0 && reg != TX2_OUT_INT_LEVELS0)
		return (EIO);
	return (0);
}

/*
 * The caller must serialize the scan and verify the PCI identity, PF
 * claim, stable SDP ACK, scratch and DMA isolation independently. A zero
 * EPVF is consistent with an unassigned ring under the provisional claim.
 * It must never be treated as permission to use this PF for I/O.
 */
static inline int
tx2_queue_scan(struct tx2_queue_state *state, tx2_queue_reader read, void *arg)
{
	struct tx2_queue_side *in, *out;
	uint64_t value;

	if (state == NULL)
		return (EINVAL);
	*state = (struct tx2_queue_state){ 0 };
	if (read == NULL)
		return (EINVAL);
	in = &state->in;
	out = &state->out;
	if (tx2_queue_read(read, arg, TX2_EPVF_RING0, &state->epvf))
		return (EIO);
	if (state->epvf != 0 && state->epvf != TX2_EPVF_PF) {
		state->blocked = TX2_Q_FOREIGN;
		return (EBUSY);
	}
	if (tx2_queue_read(read, arg, TX2_IN_ENABLE0, &in->enable) ||
	    tx2_queue_read(read, arg, TX2_OUT_ENABLE0, &out->enable) ||
	    tx2_queue_read(read, arg, TX2_IN_CONTROL0, &in->control) ||
	    tx2_queue_read(read, arg, TX2_OUT_CONTROL0, &out->control))
		return (EIO);
	if (in->enable != 0 || out->enable != 0)
		state->blocked |= TX2_Q_ENABLED;
	if (!(in->control & TX2_IN_IDLE) || !(out->control & TX2_OUT_IDLE))
		state->blocked |= TX2_Q_BUSY;
	/* RPVF must be zero with RINFO zero. Reject reserved control bits. */
	if ((in->control & ~(TX2_IN_IDLE | TX2_IN_CTL_CONFIG)) != 0 ||
	    (out->control & ~(TX2_OUT_IDLE | TX2_OUT_CTL_CONFIG)) != 0)
		state->blocked |= TX2_Q_CONTROL;
	if (state->blocked != 0)
		return (EBUSY);

	if (tx2_queue_read(read, arg, TX2_IN_INSTR_BADDR0, &in->base) ||
	    tx2_queue_read(read, arg, TX2_OUT_SLIST_BADDR0, &out->base) ||
	    tx2_queue_read(read, arg, TX2_IN_INSTR_RSIZE0, &in->size) ||
	    tx2_queue_read(read, arg, TX2_OUT_SLIST_RSIZE0, &out->size) ||
	    tx2_queue_read(read, arg, TX2_IN_INSTR_DBELL0, &in->dbell) ||
	    tx2_queue_read(read, arg, TX2_OUT_SLIST_DBELL0, &out->dbell) ||
	    tx2_queue_read(read, arg, TX2_IN_CNTS0, &in->counts) ||
	    tx2_queue_read(read, arg, TX2_OUT_CNTS0, &out->counts) ||
	    tx2_queue_read(read, arg, TX2_IN_INT_LEVELS0, &in->levels) ||
	    tx2_queue_read(read, arg, TX2_OUT_INT_LEVELS0, &out->levels) ||
	    tx2_queue_read(read, arg, TX2_IN_CNTS_ISM0, &in->ism) ||
	    tx2_queue_read(read, arg, TX2_OUT_CNTS_ISM0, &out->ism) ||
	    tx2_queue_read(read, arg, TX2_IN_INT_MDRT_CTL1_0, &in->moderation) ||
	    tx2_queue_read(read, arg, TX2_OUT_INT_MDRT_CTL1_0, &out->moderation) ||
	    tx2_queue_read(read, arg, TX2_MBOX_ISM0, &state->mailbox_ism))
		return (EIO);
	/* TX2 forces OQ sizes below 16 to 16, including an attempted zero. */
	if (in->base || out->base || in->size || (out->size && out->size != TX2_OQ_MIN_RSIZE))
		state->blocked |= TX2_Q_STORAGE;
	/* Include address offsets, timers and pending interrupt indications. */
	if (in->dbell || out->dbell || in->counts || out->counts)
		state->blocked |= TX2_Q_PENDING;
	if (in->levels || out->levels || in->moderation || out->moderation)
		state->blocked |= TX2_Q_INTERRUPTS;
	if (in->ism || out->ism || state->mailbox_ism)
		state->blocked |= TX2_Q_ISM;

	/* Fence the observation with a second ownership and idle check. */
	if (tx2_queue_read(read, arg, TX2_IN_CONTROL0, &value))
		return (EIO);
	if (value != in->control)
		state->blocked |= TX2_Q_CHANGED;
	if (tx2_queue_read(read, arg, TX2_OUT_CONTROL0, &value))
		return (EIO);
	if (value != out->control)
		state->blocked |= TX2_Q_CHANGED;
	if (tx2_queue_read(read, arg, TX2_IN_ENABLE0, &value))
		return (EIO);
	if (value != in->enable)
		state->blocked |= TX2_Q_CHANGED;
	if (tx2_queue_read(read, arg, TX2_OUT_ENABLE0, &value))
		return (EIO);
	if (value != out->enable)
		state->blocked |= TX2_Q_CHANGED;
	if (tx2_queue_read(read, arg, TX2_EPVF_RING0, &value))
		return (EIO);
	if (value != state->epvf)
		state->blocked |= TX2_Q_CHANGED;
	state->complete = true;
	return (state->blocked == 0 ? 0 : EBUSY);
}

/*
 * SDP_BUF_INFO_PAIR_S.cn9 with IMODE=0. Hardware swaps each LE64
 * pointer (ES_P=1), leaving the received packet bytes unchanged (ES_D=0).
 */
struct tx2_oq_desc {
	uint64_t buffer;
	uint64_t info;
};

_Static_assert(sizeof(struct tx2_oq_desc) == 16, "TX2 scatter list entry size");
_Static_assert(TX2_OQ_BUFSIZE <= TX2_OQ_STRIDE_MIN, "TX2 receive buffer stride");

/*
 * Fill one unpublished list in RAM. The caller must supply a separate,
 * page-aligned, contiguous IOVA range mapped only for these buffers on
 * this PF, verify its IOMMU permissions and synchronize the maps. A CPU
 * address is never substituted for an IOVA. Reject the local APIC range
 * reserved by the lab kernel (tx2_iommu.c). No partial list on failure.
 */
static inline int
tx2_queue_fill_oq(struct tx2_oq_desc *list, size_t count, uint64_t buffers,
    size_t bytes, unsigned stride)
{
	uint64_t address;

	if (list == NULL || ((uintptr_t)list & 15) != 0 || count != TX2_OQ_DESCS ||
	    (stride != TX2_OQ_STRIDE_MIN && stride != TX2_OQ_STRIDE_MAX) ||
	    bytes != count * stride || buffers == 0 || (buffers & (TX2_OQ_PAGE_BYTES - 1)) != 0 ||
	    buffers > UINT64_MAX - bytes || (buffers < 0xfef00000ULL && buffers + bytes > 0xfee00000ULL))
		return (EINVAL);
	for (size_t i = 0; i < count; i++) {
		address = buffers + i * stride;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		address = __builtin_bswap64(address);
#endif
		list[i].buffer = address;
		list[i].info = 0;
	}
	return (0);
}

#endif
