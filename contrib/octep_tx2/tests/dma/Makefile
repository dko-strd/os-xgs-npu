#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# No PF driver, hardware attachment, interrupts or queue control.
.PATH.c: ${.CURDIR}/../..
KMOD=	tx2_guest_dma
SRCS=	guest_dma.c tx2_buffers.c tx2_iommu.c device_if.h bus_if.h pci_if.h
CFLAGS+=	-I${.CURDIR}/../.. -g -gdwarf-4 -DTX2_BUFFERS

.include <bsd.kmod.mk>
