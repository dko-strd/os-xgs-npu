/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 SDP trace validation. See docs/families/octeon-tx2.md
 * for the observed offer, SFOS counts and the SDK field definitions.
 * This header consumes samples only. It has no CSR or DMA operations.
 */
#ifndef XGS_TX2_SDP_H
#define XGS_TX2_SDP_H

enum tx2_sdp_phase {
	TX2_SDP_EXPECT_OFFER,
	TX2_SDP_EXPECT_REQUEST,
	TX2_SDP_EXPECT_ACK,
	TX2_SDP_ACK_SEEN,
	TX2_SDP_REJECTED
};

struct tx2_sdp_trace {
	enum tx2_sdp_phase phase;
	unsigned vf_start;
	unsigned pf_count;
	unsigned vf_end;	/* Exclusive, one ring per additional VF. */
	uint64_t request;
};

/*
 * Input is an ordered trace of three distinct events, not a polling loop.
 * Restrict it to the recorded board profile until other layouts are measured.
 * An ACK precedes target VF setup and never authorizes queue initialization.
 */
static inline enum tx2_sdp_phase
tx2_sdp_observe(struct tx2_sdp_trace *trace, uint64_t word)
{
	unsigned dir = word & 3;
	unsigned per_vf = (word >> 2) & 0xff;
	unsigned pf = (word >> 10) & 0xff;
	unsigned vfs = (word >> 18) & 0xff;
	unsigned start = (word >> 26) & 0xff;

	if ((word >> 34) != 0 || start != 0 || per_vf != 1)
		goto reject;
	switch (trace->phase) {
	case TX2_SDP_EXPECT_OFFER:
		if (dir != 2 || pf != 64 || vfs != 48)
			goto reject;
		/* The reserved span survives negotiation of a smaller PF. */
		trace->vf_start = start + pf;
		return (trace->phase = TX2_SDP_EXPECT_REQUEST);
	case TX2_SDP_EXPECT_REQUEST:
		if (dir != 1 || pf != 16 || vfs != 16)
			goto reject;
		trace->request = word;
		trace->pf_count = pf;
		trace->vf_end = trace->vf_start + per_vf * vfs;
		return (trace->phase = TX2_SDP_EXPECT_ACK);
	case TX2_SDP_EXPECT_ACK:
		/* Only the two direction bits change in the target echo. */
		if (dir != 2 || (word >> 2) != (trace->request >> 2))
			goto reject;
		return (trace->phase = TX2_SDP_ACK_SEEN);
	default:
		break;
	}
reject:
	*trace = (struct tx2_sdp_trace){ .phase = TX2_SDP_REJECTED };
	return (trace->phase);
}
#endif
