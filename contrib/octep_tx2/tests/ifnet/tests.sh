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
if ifconfig oxp0 >/dev/null 2>&1 || kldstat -q -m tx2_guest; then
    echo "Test interface or module already present" >&2
    exit 1
fi

make WITH_CTF=1 SYSDIR="$SYSDIR" clean
make WITH_CTF=1 SYSDIR="$SYSDIR"
readelf -S tx2_guest.ko | grep -q '\.SUNW_ctf'
nm -D /boot/kernel/kernel > exports
nm -u tx2_guest.ko > imports
awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
    $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
uname -v > tx2_guest.ko.kernel
uname -v | cmp - tx2_guest.ko.kernel
kldload ./tx2_guest.ko

guest_step()
{
    sysctl "debug.tx2_guest=$1" >/dev/null
}

if ifconfig oxp0 mtu 1499 >/dev/null 2>&1; then
    echo "Unexpected MTU change" >&2
    exit 1
fi
ifconfig oxp0 up
guest_step 1
ifconfig oxp0 inet 192.0.2.1/24
guest_step 2
for _ in 1 2 3 4 5; do
    if [ "$(sysctl -n debug.tx2_guest)" -ge 2 ]; then break; fi
    sleep 1
done
guest_step 3
ifconfig oxp0 down
guest_step 4
ifconfig oxp0 up
guest_step 1
guest_step 5
kldunload tx2_guest
if ifconfig oxp0 >/dev/null 2>&1 || kldstat -q -m tx2_guest; then
    echo "Test interface or module survived unload" >&2
    exit 1
fi
echo "Synthetic ifnet, ARP, multicast, carrier and detach checks passed"
