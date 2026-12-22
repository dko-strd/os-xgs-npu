#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# Lab only. Use the same Ethernet front end as the TX2 tree.
.PATH.c: ${.CURDIR}/../..
KMOD=	tx2_guest_backend
SRCS=	guest_backend.c tx2_backend.c tx2_ifnet.c
CFLAGS+=	-I${.CURDIR}/../.. -g -gdwarf-4

.include <bsd.kmod.mk>
