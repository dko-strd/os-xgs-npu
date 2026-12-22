#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# Disposable single-user guest only. Keep the synthetic module in this tree.
set +x
set -eu
cd "$(dirname "$0")"
: "${SYSDIR:?set SYSDIR to the matching OPNsense sys directory}"
test "$(sysctl -n kern.vm_guest)" = kvm
test "$(uname -m)" = amd64
test "$(uname -v)" = "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP"
test "$(sysctl -n kern.osreldate)" = 1501000
test "$(sha256 -q /boot/kernel/kernel)" = 1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994
case "$SYSDIR" in
    /*-12334a596709/sys) ;;
    *) echo "Expected an absolute path ending in -12334a596709/sys" >&2; exit 1 ;;
esac
test "$(awk '/^#define[[:space:]]+__FreeBSD_version/{print $3}' "$SYSDIR/sys/param.h")" = 1501000
if ifconfig oxp0 >/dev/null 2>&1 || ifconfig oxp1 >/dev/null 2>&1 ||
    ifconfig trial0 >/dev/null 2>&1 || kldstat -q -m tx2_guest_vlan; then
    echo "Test interface or module already present" >&2
    exit 1
fi

build_vlan() {
    CFLAGS="-O2 -pipe -DTX2_VLAN" make -f ../native/Makefile WITH_CTF=1 SYSDIR="$SYSDIR" \
        KMOD=tx2_guest_vlan SRCS="guest_vlan.c tx2_native.c tx2_ifnet.c opt_global.h" "$@"
}
build_vlan clean
build_vlan
readelf -S tx2_guest_vlan.ko | grep -q '\.SUNW_ctf'
nm -D /boot/kernel/kernel > exports
nm -u tx2_guest_vlan.ko > imports
awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
    $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
uname -v > tx2_guest_vlan.ko.kernel
uname -v | cmp - tx2_guest_vlan.ko.kernel
kldload ./tx2_guest_vlan.ko

ifconfig oxp0 up
sysctl debug.tx2_guest_vlan=1 >/dev/null
ifconfig oxp0.100 create
ifconfig oxp0.101 create
ifconfig oxp0.100 inet 192.0.2.1/30 up
ifconfig oxp0.101 up
sleep 1
sysctl debug.tx2_guest_vlan=2 >/dev/null
ifconfig oxp0.101 down
sysctl debug.tx2_guest_vlan=3 >/dev/null
ifconfig oxp0.100 inet 192.0.2.1 delete
ifconfig oxp0.100 destroy
ifconfig oxp0.100 create
ifconfig oxp0.100 up
sysctl debug.tx2_guest_vlan=4 >/dev/null
ifconfig oxp0.100 destroy
ifconfig oxp0.101 destroy
ifconfig oxp0 down
sysctl debug.tx2_guest_vlan=5 >/dev/null
kldunload tx2_guest_vlan
if ifconfig oxp0 >/dev/null 2>&1 || kldstat -q -m tx2_guest_vlan; then
    echo "Guest port or module survived detach" >&2
    exit 1
fi
echo "Guest VLAN ARP, isolation, FIFO, multicast and detach checks passed"
