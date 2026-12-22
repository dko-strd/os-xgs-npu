/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 only. Each transition needs a separate caller decision.
 * No ACK clear, VF setup, queue enable, doorbell, credit or DMA start.
 */
#ifndef XGS_TX2_RINGS_H
#define XGS_TX2_RINGS_H

#ifdef _KERNEL
#include <sys/stdint.h>
#endif

#include "tx2_queue.h"
#include "tx2_reply.h"
#include "tx2.h"

/* CN93xx resume_cn93xx_setup, PEM2. SRN=0, RPPF=16, NPFS=1. */
#define TX2_RINGS_COUNT         16U
#define TX2_RINGS_CTL           ((TX2_RINGS_COUNT << 16) | 1ULL)
#define TX2_RINGS_ACK           0x404006ULL
#define TX2_RINGS_IN_INITIAL    (TX2_IN_IDLE | 0x04000000ULL)
#define TX2_RINGS_OUT_INITIAL   TX2_OUT_IDLE

/*
 * SFOS 22.0.3 MR-3 octeon_drv.ko, cn93xx_pf_setup_global_{iq,oq}_reg
 * and cn93xx_setup_oq_regs. Eight 64-byte instructions per read, ESR=1.
 * Buffer pointers only, ES_P=1, no data swap. Never write the RO IDLE bits.
 */
#define TX2_RINGS_IN_CONFIG     0x07000002ULL
#define TX2_RINGS_OUT_CONFIG    (0x04000000ULL | TX2_OQ_BUFSIZE)

_Static_assert((TX2_RINGS_IN_CONFIG & ~TX2_IN_CTL_CONFIG) == 0, "TX2 IQ writable bits");
_Static_assert((TX2_RINGS_OUT_CONFIG & ~TX2_OUT_CTL_CONFIG) == 0, "TX2 OQ writable bits");

enum tx2_rings_phase {
	TX2_RINGS_FRESH,
	TX2_RINGS_EXPANDED,
	TX2_RINGS_INSPECTED,
	TX2_RINGS_ASSIGNED,
	TX2_RINGS_PROGRAMMED,
	TX2_RINGS_FAILED
};

struct tx2_ring_iovas {
	uint64_t iq;
	uint64_t oq[TX2_RINGS_COUNT];
};

struct tx2_rings {
	enum tx2_rings_phase phase;
	unsigned scanned, assigned, stores, failed_reg, failed_ring;
	bool attempted;
	struct tx2_ring_iovas iovas;
};

/*
 * The caller serializes the whole transition and retains the record across
 * errors. guard checks PCI identity and status, BME off, no host VFs, IOMMU
 * isolation, scratch, MAC=2, RINFO=0 and the exact PF_CTL readback. The
 * adapter must also fence each 64-bit BAR0 access against loss of the PF
 * claim. A store may have reached the device even if its callback failed.
 */
struct tx2_rings_ops {
	int (*guard)(void *, uint64_t);
	int (*read)(void *, unsigned, uint64_t *);
	int (*write)(void *, unsigned, uint64_t);
};

struct tx2_rings_program_ops {
	struct tx2_rings_ops io;
	/* Verify pinned, synchronized maps, permissions and all buffer lists. */
	int (*verify)(void *, const struct tx2_ring_iovas *);
};

static inline bool
tx2_rings_readable(unsigned reg, uint64_t ctl)
{
	unsigned count;

	if (ctl != TX2_CLAIM_CTL && ctl != TX2_RINGS_CTL)
		return (false);
	count = ctl == TX2_CLAIM_CTL ? 1 : TX2_RINGS_COUNT;
	if (reg == TX2_IN_PKT_CNT0)
		return (true);
	if (reg >= TX2_EPVF_RING0 && reg < TX2_EPVF_RING0 + count * TX2_EPVF_STRIDE)
		return ((reg - TX2_EPVF_RING0) % TX2_EPVF_STRIDE == 0);
	return (reg / TX2_RING_STRIDE < count && tx2_queue_register(reg % TX2_RING_STRIDE));
}

static inline bool
tx2_rings_mapping_write(unsigned reg, uint64_t value)
{
	if (reg == TX2_PF_RING_CTL(2))
		return (value == TX2_RINGS_CTL);
	return (value == TX2_EPVF_PF && reg >= TX2_EPVF_RING0 &&
	    reg < TX2_EPVF_RING0 + TX2_RINGS_COUNT * TX2_EPVF_STRIDE &&
	    (reg - TX2_EPVF_RING0) % TX2_EPVF_STRIDE == 0);
}

/* Translate an approved ring-zero offset. EPVF has a separate stride. */
static inline unsigned
tx2_rings_offset(unsigned ring, unsigned reg)
{
	return (reg + ring * (reg == TX2_EPVF_RING0 ? TX2_EPVF_STRIDE : TX2_RING_STRIDE));
}

/*
 * Exact pre- and post-programming images. The all-ones LEVELS values are
 * the observed ring-zero profile, not a reset guarantee for the other 15.
 * Reject any difference, including an already owned or configured ring.
 */
static inline uint64_t
tx2_rings_expected(unsigned ring, unsigned reg, bool assigned, const struct tx2_ring_iovas *map)
{
	switch (reg) {
	case TX2_EPVF_RING0:
		return (assigned ? TX2_EPVF_PF : 0);
	case TX2_IN_INT_LEVELS0:
	case TX2_OUT_INT_LEVELS0:
		return (map == NULL ? UINT64_MAX : 0);
	case TX2_IN_CONTROL0:
		return (map != NULL && ring == 0 ? TX2_IN_IDLE | TX2_RINGS_IN_CONFIG : TX2_RINGS_IN_INITIAL);
	case TX2_OUT_CONTROL0:
		return (map != NULL ? TX2_OUT_IDLE | TX2_RINGS_OUT_CONFIG : TX2_RINGS_OUT_INITIAL);
	case TX2_IN_INSTR_BADDR0:
		return (map != NULL && ring == 0 ? map->iq : 0);
	case TX2_IN_INSTR_RSIZE0:
		return (map != NULL && ring == 0 ? TX2_IQ_DESCS : 0);
	case TX2_OUT_SLIST_BADDR0:
		return (map != NULL ? map->oq[ring] : 0);
	case TX2_OUT_SLIST_RSIZE0:
		return (map != NULL ? TX2_OQ_DESCS : 0);
	default:
		return (0);
	}
}

struct tx2_rings_scan {
	struct tx2_rings *r;
	const struct tx2_rings_ops *ops;
	void *arg;
	uint64_t ctl;
	unsigned ring;
	const struct tx2_ring_iovas *map;
	int error;
};

static inline int
tx2_rings_failure(struct tx2_rings_scan *s, unsigned reg, int error)
{
	s->r->failed_ring = s->ring;
	s->r->failed_reg = reg;
	s->r->phase = TX2_RINGS_FAILED;
	s->error = error;
	return (error);
}

static inline int
tx2_rings_expect(struct tx2_rings_scan *s, unsigned reg, uint64_t want)
{
	uint64_t value = ~want;
	int error;

	if (!tx2_rings_readable(reg, s->ctl))
		return (tx2_rings_failure(s, reg, EINVAL));
	error = s->ops->read(s->arg, reg, &value);
	if (error != 0 || value != want)
		return (tx2_rings_failure(s, reg, error != 0 ? error : EIO));
	return (0);
}

static inline int
tx2_rings_guard(struct tx2_rings_scan *s)
{
	int error;

	error = s->ops->guard(s->arg, s->ctl);
	if (error != 0)
		return (tx2_rings_failure(s, TX2_PF_RING_CTL(2), error));
	return (tx2_rings_expect(s, TX2_IN_PKT_CNT0, TX2_RINGS_ACK));
}

static inline int
tx2_rings_sample(void *arg, unsigned reg, uint64_t *value)
{
	struct tx2_rings_scan *s = arg;

	*value = tx2_rings_expected(s->ring, reg, s->ring < s->r->assigned, s->map);
	return (tx2_rings_expect(s, tx2_rings_offset(s->ring, reg), *value));
}

/* Reuse the ownership and IDLE fences of the read-only queue scan. */
static inline int
tx2_rings_check(struct tx2_rings_scan *s, unsigned ring)
{
	struct tx2_queue_state state;
	uint32_t expected;
	int error;

	s->ring = ring;
	if (ring >= TX2_RINGS_COUNT || (s->ctl == TX2_CLAIM_CTL && ring != 0))
		return (tx2_rings_failure(s, TX2_PF_RING_CTL(2), EINVAL));
	if (tx2_rings_guard(s))
		return (s->error);
	error = tx2_queue_scan(&state, tx2_rings_sample, s);
	if (s->error)
		return (s->error);
	expected = s->map == NULL ? TX2_Q_INTERRUPTS : TX2_Q_STORAGE;
	if (error != EBUSY || !state.complete || state.blocked != expected)
		return (tx2_rings_failure(s, tx2_rings_offset(ring, TX2_EPVF_RING0), EPROTO));
	return (tx2_rings_guard(s));
}

static inline int
tx2_rings_expand(struct tx2_rings *r, const struct tx2_sdp_trace *trace,
    const struct tx2_rings_ops *ops, void *arg)
{
	struct tx2_rings_scan s = { .r = r, .ops = ops, .arg = arg, .ctl = TX2_CLAIM_CTL };
	int error;

	if (r == NULL || trace == NULL || ops == NULL || !ops->guard || !ops->read || !ops->write)
		return (EINVAL);
	if (r->phase != TX2_RINGS_FRESH || r->attempted || r->stores || r->assigned || r->scanned)
		return (EALREADY);
	if (trace->phase != TX2_SDP_ACK_SEEN || trace->vf_start != 64 || trace->vf_end != 80 ||
	    trace->pf_count != TX2_RINGS_COUNT || trace->request != TX2_SDP_REQUEST)
		return (EPROTO);
	if (tx2_rings_check(&s, 0) || tx2_rings_check(&s, 0))
		return (s.error);
	r->attempted = true;
	r->stores++;
	error = ops->write(arg, TX2_PF_RING_CTL(2), TX2_RINGS_CTL);
	if (error != 0)
		return (tx2_rings_failure(&s, TX2_PF_RING_CTL(2), error));
	s.ctl = TX2_RINGS_CTL;
	if (tx2_rings_guard(&s))
		return (s.error);
	r->phase = TX2_RINGS_EXPANDED;
	return (0);
}

static inline int
tx2_rings_inspect(struct tx2_rings *r, const struct tx2_rings_ops *ops, void *arg)
{
	struct tx2_rings_scan s = { .r = r, .ops = ops, .arg = arg, .ctl = TX2_RINGS_CTL };

	if (r == NULL || ops == NULL || !ops->guard || !ops->read)
		return (EINVAL);
	if (r->phase != TX2_RINGS_EXPANDED || !r->attempted || r->stores != 1 || r->assigned || r->scanned)
		return (EALREADY);
	for (; r->scanned < TX2_RINGS_COUNT; r->scanned++)
		if (tx2_rings_check(&s, r->scanned))
			return (s.error);
	r->phase = TX2_RINGS_INSPECTED;
	return (0);
}

static inline int
tx2_rings_assign(struct tx2_rings *r, const struct tx2_rings_ops *ops, void *arg)
{
	struct tx2_rings_scan s = { .r = r, .ops = ops, .arg = arg, .ctl = TX2_RINGS_CTL };
	unsigned reg;
	int error;

	if (r == NULL || ops == NULL || !ops->guard || !ops->read || !ops->write)
		return (EINVAL);
	if (r->phase != TX2_RINGS_INSPECTED || !r->attempted || r->stores != 1 ||
	    r->scanned != TX2_RINGS_COUNT || r->assigned)
		return (EALREADY);
	/* A stale observation of any ring must prevent even the first store. */
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&s, i))
			return (s.error);
	for (; r->assigned < TX2_RINGS_COUNT; r->assigned++) {
		if (tx2_rings_check(&s, r->assigned))
			return (s.error);
		reg = tx2_rings_offset(r->assigned, TX2_EPVF_RING0);
		r->stores++;
		error = ops->write(arg, reg, TX2_EPVF_PF);
		if (error != 0)
			return (tx2_rings_failure(&s, reg, error));
		if (tx2_rings_guard(&s) || tx2_rings_expect(&s, reg, TX2_EPVF_PF))
			return (s.error);
	}
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&s, i))
			return (s.error);
	r->phase = TX2_RINGS_ASSIGNED;
	return (0);
}

/*
 * Only the descriptor arrays are advertised in BADDR. Their IOVAs must
 * also match the actual arena under verify(). Match the 32-bit aperture
 * enforced by tx2_alloc and tx2_walk. Exclude the lab kernel's local APIC
 * range, wraparound and any overlap between advertised arrays.
 */
static inline bool
tx2_rings_valid_iovas(const struct tx2_ring_iovas *map)
{
	const uint64_t ilen = TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES;
	const uint64_t olen = TX2_OQ_DESCS * sizeof(struct tx2_oq_desc);
	uint64_t addr, len;

	if (map == NULL)
		return (false);
	for (unsigned i = 0; i <= TX2_RINGS_COUNT; i++) {
		addr = i == 0 ? map->iq : map->oq[i - 1];
		len = i == 0 ? ilen : olen;
		if (addr == 0 || (addr & (TX2_OQ_PAGE_BYTES - 1)) || addr > (1ULL << 32) - len ||
		    (addr < 0xfef00000ULL && addr + len > 0xfee00000ULL))
			return (false);
		if (i != 0 && addr < map->iq + ilen && map->iq < addr + len)
			return (false);
		for (unsigned j = 0; j + 1 < i; j++)
			if (addr < map->oq[j] + olen && map->oq[j] < addr + len)
				return (false);
	}
	return (true);
}

/* Deliberately disjoint from tx2_rings_mapping_write(). */
static inline bool
tx2_rings_program_write(unsigned reg, uint64_t value, const struct tx2_ring_iovas *map)
{
	unsigned ring = reg / TX2_RING_STRIDE;

	if (ring >= TX2_RINGS_COUNT || !tx2_rings_valid_iovas(map))
		return (false);
	switch (reg % TX2_RING_STRIDE) {
	case TX2_IN_INT_LEVELS0:
	case TX2_IN_CNTS0:
	case TX2_OUT_INT_LEVELS0:
	case TX2_OUT_CNTS0:
		return (value == 0);
	case TX2_IN_CONTROL0:
		return (ring == 0 && value == TX2_RINGS_IN_CONFIG);
	case TX2_IN_INSTR_BADDR0:
		return (ring == 0 && value == map->iq);
	case TX2_IN_INSTR_RSIZE0:
		return (ring == 0 && value == TX2_IQ_DESCS);
	case TX2_OUT_CONTROL0:
		return (value == TX2_RINGS_OUT_CONFIG);
	case TX2_OUT_SLIST_BADDR0:
		return (value == map->oq[ring]);
	case TX2_OUT_SLIST_RSIZE0:
		return (value == TX2_OQ_DESCS);
	default:
		return (false);
	}
}

/*
 * Stopped rings only. Zero each LEVELS and then write zero to CNTS to
 * refresh interrupt state (SDK SDP_R_IN/OUT_INT_LEVELS). Do not subtract
 * pending counts, issue SEND_ISM/RESEND or reset doorbells. IQs 1..15
 * retain their original control, zero size and zero base.
 */
static inline int
tx2_rings_program(struct tx2_rings *r, const struct tx2_ring_iovas *map,
    const struct tx2_rings_program_ops *ops, void *arg)
{
	static const unsigned order[] = {
		TX2_IN_INT_LEVELS0, TX2_IN_CNTS0, TX2_OUT_INT_LEVELS0, TX2_OUT_CNTS0,
		TX2_IN_CONTROL0, TX2_IN_INSTR_BADDR0, TX2_IN_INSTR_RSIZE0,
		TX2_OUT_CONTROL0, TX2_OUT_SLIST_BADDR0, TX2_OUT_SLIST_RSIZE0
	};
	struct tx2_rings_scan s = { .r = r, .arg = arg, .ctl = TX2_RINGS_CTL };
	uint64_t in, out, want, value;
	unsigned reg, off;
	int error;

	if (r == NULL || ops == NULL || !ops->io.guard || !ops->io.read || !ops->io.write ||
	    !ops->verify || map == NULL)
		return (EINVAL);
	if (r->phase != TX2_RINGS_ASSIGNED || !r->attempted || r->stores != 1 + TX2_RINGS_COUNT ||
	    r->scanned != TX2_RINGS_COUNT || r->assigned != TX2_RINGS_COUNT)
		return (EALREADY);
	r->iovas = *map;
	if (!tx2_rings_valid_iovas(&r->iovas))
		return (tx2_rings_failure(&s, 0, EINVAL));
	s.ops = &ops->io;
	if (tx2_rings_guard(&s))
		return (s.error);
	error = ops->verify(arg, &r->iovas);
	if (error != 0)
		return (tx2_rings_failure(&s, 0, error));
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&s, i))
			return (s.error);
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++) {
		if (tx2_rings_check(&s, i))
			return (s.error);
		in = TX2_RINGS_IN_INITIAL;
		out = TX2_RINGS_OUT_INITIAL;
		for (unsigned j = 0; j < sizeof(order) / sizeof(order[0]); j++) {
			reg = order[j];
			if (i != 0 && (reg == TX2_IN_CONTROL0 || reg == TX2_IN_INSTR_BADDR0 ||
			    reg == TX2_IN_INSTR_RSIZE0))
				continue;
			off = tx2_rings_offset(i, reg);
			want = tx2_rings_expected(i, reg, true, &r->iovas);
			value = want;
			if (reg == TX2_IN_CONTROL0)
				value &= ~TX2_IN_IDLE;
			if (reg == TX2_OUT_CONTROL0)
				value &= ~TX2_OUT_IDLE;
			if (!tx2_rings_program_write(off, value, &r->iovas))
				return (tx2_rings_failure(&s, off, EINVAL));
			if (tx2_rings_guard(&s) ||
			    tx2_rings_expect(&s, tx2_rings_offset(i, TX2_EPVF_RING0), TX2_EPVF_PF) ||
			    tx2_rings_expect(&s, tx2_rings_offset(i, TX2_IN_ENABLE0), 0) ||
			    tx2_rings_expect(&s, tx2_rings_offset(i, TX2_OUT_ENABLE0), 0) ||
			    tx2_rings_expect(&s, tx2_rings_offset(i, TX2_IN_CONTROL0), in) ||
			    tx2_rings_expect(&s, tx2_rings_offset(i, TX2_OUT_CONTROL0), out) ||
			    tx2_rings_expect(&s, off, tx2_rings_expected(i, reg, true, NULL)))
				return (s.error);
			r->stores++;
			error = ops->io.write(arg, off, value);
			if (error != 0)
				return (tx2_rings_failure(&s, off, error));
			if (tx2_rings_guard(&s) || tx2_rings_expect(&s, off, want))
				return (s.error);
			if (reg == TX2_IN_CONTROL0)
				in = want;
			if (reg == TX2_OUT_CONTROL0)
				out = want;
		}
	}
	s.map = &r->iovas;
	for (unsigned i = 0; i < TX2_RINGS_COUNT; i++)
		if (tx2_rings_check(&s, i))
			return (s.error);
	error = ops->verify(arg, &r->iovas);
	if (error != 0)
		return (tx2_rings_failure(&s, 0, error));
	if (tx2_rings_guard(&s))
		return (s.error);
	r->phase = TX2_RINGS_PROGRAMMED;
	return (0);
}

#endif
