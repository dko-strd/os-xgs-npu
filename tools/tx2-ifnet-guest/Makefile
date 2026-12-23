#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

TX2DIR=	${.CURDIR}/../../contrib/octep_tx2
.PATH.c: ${TX2DIR}
KMOD=	tx2_guest_pair
SRCS=	guest_pair.c tx2_native.c tx2_ifnet.c opt_global.h
CFLAGS+=	-I${TX2DIR} -DTX2_VLAN -DTX2_RUNNING_GET -g -gdwarf-4
.if ${TX2_GUEST_DUAL:U0} == 1
CFLAGS+=	-DTX2_GUEST_DUAL
.endif

.include <bsd.kmod.mk>
