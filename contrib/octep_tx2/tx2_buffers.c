/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * XGS 4500r1 host allocations. Use busdma IOVAs and zero-filled pages.
 * No NPU access. Never call free after publication to a device unless
 * independent shutdown and DMA drain have been established.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/limits.h>
#include <machine/bus.h>

#include "tx2_buffers.h"

_Static_assert(PAGE_SIZE == TX2_OQ_PAGE_BYTES, "lab page size");

static void
tx2_mapped(void *arg, bus_dma_segment_t *segs, int nseg, int error)
{
	struct tx2_buffer *b = arg;

	b->error = error;
	if (error != 0)
		return;
	b->loaded = true;
	if (nseg != 1 || segs[0].ds_len != b->size || segs[0].ds_addr == 0 ||
	    (segs[0].ds_addr & PAGE_MASK) != 0) {
		b->error = EFBIG;
		return;
	}
	b->iova = segs[0].ds_addr;
}

static int
tx2_alloc(bus_dma_tag_t root, struct tx2_buffer *b, unsigned i)
{
	int error, flags;

	b->size = tx2_buffer_size(i);
	b->writable = tx2_buffer_writable(i);
	if (b->size == 0 || (b->size & PAGE_MASK) != 0)
		return (EINVAL);
	error = bus_dma_tag_create(root, PAGE_SIZE, 0, BUS_SPACE_MAXADDR_32BIT, BUS_SPACE_MAXADDR,
	    NULL, NULL, b->size, 1, b->size, 0, NULL, NULL, &b->tag);
	if (error != 0)
		return (error);
	error = bus_dmamem_alloc(b->tag, &b->memory, BUS_DMA_WAITOK | BUS_DMA_ZERO, &b->map);
	if (error != 0)
		return (error);
	/* Never leave a deferred callback to transfer ownership after an error. */
	flags = BUS_DMA_NOWAIT | (b->writable ? 0 : BUS_DMA_NOWRITE);
	b->error = EIO;
	error = bus_dmamap_load(b->tag, b->map, b->memory, b->size, tx2_mapped, b, flags);
	return (error != 0 ? error : b->error);
}

void
tx2_arena_free(struct tx2_arena *a)
{
	struct tx2_buffer *b;

	while (a->count != 0) {
		b = &a->region[--a->count];
		if (b->loaded)
			bus_dmamap_unload(b->tag, b->map);
		if (b->memory != NULL)
			bus_dmamem_free(b->tag, b->memory, b->map);
		if (b->tag != NULL)
			bus_dma_tag_destroy(b->tag);
	}
	memset(a, 0, sizeof(*a));
}

/*
 * Start with the one RPC page. Grow the same domain without replacing
 * that page while the host PF is quiescent. Never roll back previously
 * published mappings after a failed extension.
 */
int
tx2_arena_prepare(device_t dev, bus_dma_tag_t root, struct tx2_arena *a, unsigned count, unsigned prior)
{
	const struct tx2_buffer *list, *data;
	unsigned initial;
	int error;

	if (a == NULL || (count != 1 && count != TX2_BUFFER_MAX) || prior > UINT_MAX - count)
		return (EINVAL);
	initial = a->count;
	if (initial == 0 && !a->prepared)
		error = tx2_arena_empty(dev, root, prior);
	else if (initial == 1 && a->prepared && count == TX2_BUFFER_MAX)
		error = tx2_arena_check(dev, root, a, prior);
	else
		return (EALREADY);
	if (error != 0)
		return (error);
	a->prepared = false;
	for (unsigned i = initial; i < count; i++) {
		a->count++;
		error = tx2_alloc(root, &a->region[i], i);
		if (error != 0)
			goto fail;
	}
	error = tx2_arena_check(dev, root, a, prior);
	if (error != 0)
		goto fail;
	if (count == TX2_BUFFER_MAX) {
		for (unsigned i = 0; i < TX2_BUFFER_OQS; i++) {
			list = &a->region[TX2_BUF_LIST(i)];
			data = &a->region[TX2_BUF_RX(i)];
			error = tx2_queue_fill_oq(list->memory, TX2_OQ_DESCS, data->iova, data->size,
			    TX2_OQ_STRIDE_MIN);
			if (error != 0)
				goto fail;
		}
	}
	a->prepared = true;
	return (0);
fail:
	if (initial == 0)
		tx2_arena_free(a);
	return (error);
}
