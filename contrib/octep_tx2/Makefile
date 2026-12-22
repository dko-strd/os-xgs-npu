#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

CFLAGS+=	-g -gdwarf-4
.if defined(TX2_LAN_TEST)
KMOD=	octep_tx2_lan
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS -DTX2_PACKET_NWA -DTX2_VLAN -DTX2_RUNNING_GET
SRCS=	octep_tx2_lan.c tx2_iommu.c tx2_native.c tx2_ifnet.c
.elif defined(TX2_NET_TEST)
KMOD=	octep_tx2_net
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS -DTX2_PACKET_NWA -DTX2_VLAN
SRCS=	octep_tx2_net.c tx2_iommu.c tx2_native.c tx2_ifnet.c
.elif defined(TX2_FABRIC_TEST)
KMOD=	octep_tx2_fabric
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS -DTX2_PACKET_NWA
SRCS=	octep_tx2_fabric.c tx2_iommu.c
.elif defined(TX2_SLOTS_TEST)
KMOD=	octep_tx2_slots
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS -DTX2_PACKET_NWA
SRCS=	octep_tx2_slots.c tx2_iommu.c
.elif defined(TX2_FILTER_TEST)
KMOD=	octep_tx2_filter
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS -DTX2_PACKET_NWA
SRCS=	octep_tx2_filter.c tx2_iommu.c
.elif defined(TX2_CYCLE_TEST)
KMOD=	octep_tx2_cycle
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_cycle.c tx2_iommu.c tx2_native.c tx2_ifnet.c
.elif defined(TX2_TRIAL_TEST)
KMOD=	octep_tx2_trial
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_trial.c tx2_iommu.c tx2_backend.c tx2_ifnet.c
.elif defined(TX2_PROGRAM_TEST)
KMOD=	octep_tx2_program
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_program.c tx2_iommu.c
.elif defined(TX2_HELD_TEST)
KMOD=	octep_tx2_held
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_held.c tx2_iommu.c
.elif defined(TX2_BINDING_TEST)
KMOD=	octep_tx2_binding
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_binding.c tx2_iommu.c
.elif defined(TX2_LINK_TEST)
KMOD=	octep_tx2_link
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_link.c tx2_iommu.c
.elif defined(TX2_CALLS_TEST)
KMOD=	octep_tx2_calls
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_calls.c tx2_iommu.c
.elif defined(TX2_SERVICE_TEST)
KMOD=	octep_tx2_service
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_service.c tx2_iommu.c
.elif defined(TX2_BUFFERS_TEST)
KMOD=	octep_tx2_buffers
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA -DTX2_BUFFERS
SRCS=	octep_tx2_buffers.c tx2_iommu.c tx2_buffers.c
.elif defined(TX2_LAYOUT_TEST)
KMOD=	octep_tx2_layout
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION -DTX2_DATA
SRCS=	octep_tx2_layout.c tx2_iommu.c
.elif defined(TX2_CHECK_TEST)
KMOD=	octep_tx2_check
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION
SRCS=	octep_tx2_check.c tx2_iommu.c
.elif defined(TX2_ATTRS_TEST)
KMOD=	octep_tx2_attrs
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION
SRCS=	octep_tx2_attrs.c tx2_iommu.c
.elif defined(TX2_NWA_TEST)
KMOD=	octep_tx2_nwa
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION
SRCS=	octep_tx2_nwa.c tx2_iommu.c
.elif defined(TX2_REPLY_TEST)
KMOD=	octep_tx2_reply
CFLAGS+=	-DTX2_OFFER_TEST -DTX2_COMPANION
SRCS=	octep_tx2_reply.c tx2_iommu.c
.elif defined(TX2_OFFER_TEST)
KMOD=	octep_tx2_offer
CFLAGS+=	-DTX2_OFFER_TEST
SRCS=	octep_tx2_pf.c tx2_iommu.c
.elif defined(TX2_PF_DRIVER)
KMOD=	octep_tx2_pf
SRCS=	octep_tx2_pf.c
.else
KMOD=	octep_tx2
SRCS=	octep_tx2.c
.endif
SRCS+=	device_if.h bus_if.h pci_if.h

.include <bsd.kmod.mk>
