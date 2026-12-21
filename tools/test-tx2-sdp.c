/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * The complete three-word trace was observed on the 4500r1 lab PF.
 * Replay it in memory. All malformed sequences here are synthetic.
 */
#include <stdint.h>
#include <stdio.h>

#include "../contrib/octep_tx2/tx2.h"
#include "../contrib/octep_tx2/tx2_sdp.h"

static const uint64_t words[] = { 0xc10006, 0x404005, 0x404006 };

static int
rejects(unsigned index, uint64_t sample)
{
	struct tx2_sdp_trace trace = { 0 };

	for (unsigned i = 0; i < index; i++)
		tx2_sdp_observe(&trace, words[i]);
	if (tx2_sdp_observe(&trace, sample) != TX2_SDP_REJECTED ||
	    trace.request || trace.pf_count || trace.vf_start || trace.vf_end)
		return (0);
	return (tx2_sdp_observe(&trace, words[0]) == TX2_SDP_REJECTED);
}

int
main(void)
{
	struct tx2_sdp_trace trace = { 0 };

	if (tx2_sdp_observe(&trace, words[0]) != TX2_SDP_EXPECT_REQUEST ||
	    tx2_sdp_observe(&trace, words[1]) != TX2_SDP_EXPECT_ACK ||
	    tx2_sdp_observe(&trace, words[2]) != TX2_SDP_ACK_SEEN ||
	    trace.pf_count != 16 || trace.vf_start != 64 || trace.vf_end != 80)
		return (1);
	/* CN93_RING_OFFSET in Marvell's octep_regs_cn9k_pf.h is 128 KiB.
	 * The inferred VF start is already outside the host PF aperture. */
	if (trace.pf_count > trace.vf_start ||
	    trace.vf_start != TX2_BAR0_SIZE / (1U << 17))
		return (1);
	/* A stale offer during ACK and a second ACK both fail closed. */
	if (!rejects(2, words[0]) || !rejects(3, words[2]))
		return (1);
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned j = 0; j < 3; j++)
			if (i != j && !rejects(i, words[j]))
				return (1);
		if (!rejects(i, 0) || !rejects(i, UINT64_MAX))
			return (1);
		for (unsigned bit = 0; bit < 64; bit++) {
			if (!rejects(i, words[i] ^ (UINT64_C(1) << bit))) {
				fprintf(stderr, "tx2: accepted event %u bit %u\n", i, bit);
				return (1);
			}
		}
	}
	return (0);
}
