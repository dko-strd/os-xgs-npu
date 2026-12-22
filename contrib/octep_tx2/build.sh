#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# Lab builds only. Use the result of contrib/npuep/fetch-sources.sh.
set -eu
cd "$(dirname "$0")"
unset TX2_PF_DRIVER TX2_OFFER_TEST TX2_REPLY_TEST TX2_NWA_TEST TX2_ATTRS_TEST TX2_CHECK_TEST TX2_LAYOUT_TEST TX2_BUFFERS_TEST TX2_SERVICE_TEST TX2_CALLS_TEST TX2_LINK_TEST TX2_BINDING_TEST TX2_HELD_TEST TX2_PROGRAM_TEST TX2_TRIAL_TEST TX2_CYCLE_TEST TX2_FILTER_TEST TX2_SLOTS_TEST TX2_FABRIC_TEST TX2_NET_TEST TX2_LAN_TEST
case "$#:${1-}" in
    0:) module=octep_tx2.ko ;;
    1:pf) module=octep_tx2_pf.ko; export TX2_PF_DRIVER=1 ;;
    1:offer) module=octep_tx2_offer.ko; export TX2_OFFER_TEST=1 ;;
    1:reply) module=octep_tx2_reply.ko; export TX2_REPLY_TEST=1 ;;
    1:nwa) module=octep_tx2_nwa.ko; export TX2_NWA_TEST=1 ;;
    1:attrs) module=octep_tx2_attrs.ko; export TX2_ATTRS_TEST=1 ;;
    1:check) module=octep_tx2_check.ko; export TX2_CHECK_TEST=1 ;;
    1:layout) module=octep_tx2_layout.ko; export TX2_LAYOUT_TEST=1 ;;
    1:buffers) module=octep_tx2_buffers.ko; export TX2_BUFFERS_TEST=1 ;;
    1:service) module=octep_tx2_service.ko; export TX2_SERVICE_TEST=1 ;;
    1:calls) module=octep_tx2_calls.ko; export TX2_CALLS_TEST=1 ;;
    1:link) module=octep_tx2_link.ko; export TX2_LINK_TEST=1 ;;
    1:binding) module=octep_tx2_binding.ko; export TX2_BINDING_TEST=1 ;;
    1:held) module=octep_tx2_held.ko; export TX2_HELD_TEST=1 ;;
    1:program) module=octep_tx2_program.ko; export TX2_PROGRAM_TEST=1 ;;
    1:trial) module=octep_tx2_trial.ko; export TX2_TRIAL_TEST=1 ;;
    1:cycle) module=octep_tx2_cycle.ko; export TX2_CYCLE_TEST=1 ;;
    1:filter) module=octep_tx2_filter.ko; export TX2_FILTER_TEST=1 ;;
    1:slots) module=octep_tx2_slots.ko; export TX2_SLOTS_TEST=1 ;;
    1:fabric) module=octep_tx2_fabric.ko; export TX2_FABRIC_TEST=1 ;;
    1:net) module=octep_tx2_net.ko; export TX2_NET_TEST=1 ;;
    1:lan) module=octep_tx2_lan.ko; export TX2_LAN_TEST=1 ;;
    *) echo "usage: sh build.sh [pf|offer|reply|nwa|attrs|check|layout|buffers|service|calls|link|binding|held|program|trial|cycle|filter|slots|fabric|net|lan]" >&2; exit 64 ;;
esac
: "${SYSDIR:?set SYSDIR to the matching OPNsense sys directory}"
kernel=$(uname -v)
if [ "$module" != octep_tx2.ko ] && [ "$module" != octep_tx2_pf.ko ]; then
    test "$kernel" = "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP"
    sha256 -c 1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994 /boot/kernel/kernel
fi
revision=$(printf '%s\n' "$kernel" | sed -nE 's/.*-n[0-9]+-([a-f0-9]+) .*/\1/p')
test -n "$revision" && test "$(uname -m)" = amd64 || exit 1
case "$SYSDIR" in
    *-"$revision"/sys) ;;
    *) echo "Expected ...-$revision/sys" >&2; exit 1 ;;
esac
test "$(awk '/^#define[[:space:]]+__FreeBSD_version/{print $3}' "$SYSDIR/sys/param.h")" = "$(sysctl -n kern.osreldate)"
rm -f "$module.kernel"
make WITH_CTF=1 SYSDIR="$SYSDIR" clean
make WITH_CTF=1 SYSDIR="$SYSDIR"
symbols=$(nm -u "$module")
if printf '%s\n' "$symbols" | grep -E ' (octep_|tx2_)'; then
    echo "Unresolved internal symbols" >&2
    exit 1
fi
printf '%s\n' "$kernel" > "$module.kernel"
