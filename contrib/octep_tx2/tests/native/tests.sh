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
    ifconfig trial0 >/dev/null 2>&1 || kldstat -q -m tx2_guest_native; then
    echo "Test interface or module already present" >&2
    exit 1
fi

make WITH_CTF=1 SYSDIR="$SYSDIR" clean
make WITH_CTF=1 SYSDIR="$SYSDIR"
readelf -S tx2_guest_native.ko | grep -q '\.SUNW_ctf'
nm -D /boot/kernel/kernel > exports
nm -u tx2_guest_native.ko > imports
awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
    $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
uname -v > tx2_guest_native.ko.kernel
uname -v | cmp - tx2_guest_native.ko.kernel
kldload ./tx2_guest_native.ko

ifconfig oxp0 up
ifconfig oxp1 up
sysctl debug.tx2_guest_native=1 >/dev/null
ifconfig oxp1 down
ifconfig oxp1 up
sysctl debug.tx2_guest_native=2 >/dev/null
ifconfig oxp0 inet 192.0.2.1/30
ifconfig oxp0 inet6 -ifdisabled
ifconfig oxp0 inet6 2001:db8:1::1/64
sleep 3
sysctl debug.tx2_guest_native=3 >/dev/null
ifconfig oxp0 down
ifconfig oxp0 up
sysctl debug.tx2_guest_native=4 >/dev/null
ifconfig oxp0 down
ifconfig oxp0 inet 192.0.2.1 delete
ifconfig oxp0 inet6 2001:db8:1::1 delete
ifconfig oxp0 name trial0
sysctl debug.tx2_guest_native=5 >/dev/null
ifconfig oxp0 up
sysctl debug.tx2_guest_native=6 >/dev/null
kldunload tx2_guest_native
if ifconfig oxp0 >/dev/null 2>&1 || ifconfig oxp1 >/dev/null 2>&1 ||
    ifconfig trial0 >/dev/null 2>&1 || kldstat -q -m tx2_guest_native; then
    echo "Guest port or module survived detach" >&2
    exit 1
fi
echo "Guest native FIFO, administration, IPv4, IPv6 and detach checks passed"
