/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
 * Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
 * rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
 * text; removing them infringes the author's copyright.
 *
 * Matched OPNsense 26.7 lab kernel only. No DMA buffers are provisioned.
 */
#ifndef XGS_TX2_IOMMU_H
#define XGS_TX2_IOMMU_H

int tx2_dma_prepare(device_t dev, bus_dma_tag_t *tag);
int tx2_dma_check(device_t dev, bus_dma_tag_t tag);

#endif
