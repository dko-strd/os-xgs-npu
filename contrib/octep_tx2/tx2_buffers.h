/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Busdma-owned pages for the lab PF. An arena is owned exclusively by
 * its caller. No IOVA is published to the device by these operations.
 */
#ifndef XGS_TX2_BUFFERS_H
#define XGS_TX2_BUFFERS_H

#include "tx2_queue.h"

#define TX2_BUFFER_OQS          16
#define TX2_BUF_RPC             0
#define TX2_BUF_IQ              1
#define TX2_BUF_TX              2
#define TX2_BUF_LIST(i)         (3 + 2 * (i))
#define TX2_BUF_RX(i)           (4 + 2 * (i))
#define TX2_BUFFER_MAX          (3 + TX2_BUFFER_OQS * 2)

struct tx2_buffer {
	bus_dma_tag_t tag;
	bus_dmamap_t map;
	void *memory;
	bus_addr_t iova;
	bus_size_t size;
	int error;
	bool writable, loaded;
};

struct tx2_arena {
	struct tx2_buffer region[TX2_BUFFER_MAX];
	unsigned count, pages, tables;
	bool prepared;
};

/* IQ instructions, TX frames and scatter lists are device-read-only.
 * busdma always gives read permission. Only RPC and RX also require write.
 */
static inline bool
tx2_buffer_writable(unsigned slot)
{
	return (slot == TX2_BUF_RPC || (slot >= TX2_BUF_RX(0) && (slot & 1) == 0));
}

static inline bus_size_t
tx2_buffer_size(unsigned slot)
{
	if (slot == TX2_BUF_RPC || slot == TX2_BUF_TX)
		return (PAGE_SIZE);
	if (slot == TX2_BUF_IQ)
		return (TX2_IQ_DESCS * TX2_IQ_INSTR_BYTES);
	if (slot >= TX2_BUFFER_MAX)
		return (0);
	if (slot & 1)
		return (TX2_OQ_DESCS * sizeof(struct tx2_oq_desc));
	return (TX2_OQ_DESCS * TX2_OQ_STRIDE_MIN);
}

int tx2_arena_prepare(device_t, bus_dma_tag_t, struct tx2_arena *, unsigned, unsigned);
int tx2_arena_check(device_t, bus_dma_tag_t, struct tx2_arena *, unsigned);
int tx2_arena_owned(device_t, bus_dma_tag_t, const struct tx2_arena *);
int tx2_arena_empty(device_t, bus_dma_tag_t, unsigned);
void tx2_arena_free(struct tx2_arena *);

#endif
