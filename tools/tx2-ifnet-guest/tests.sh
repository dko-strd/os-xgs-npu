#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# Run once in a disposable, offline, single-user KVM guest.
set +x
set -eu
cd "$(dirname "$0")"
case "$#:${1-}" in
    0:) dual=0 ;;
    1:dual) dual=1 ;;
    *) echo "Usage: sh tests.sh [dual]" >&2; exit 1 ;;
esac
: "${SYSDIR:?set SYSDIR to the matching OPNsense sys directory}"
test "$(sysctl -n kern.vm_guest)" = kvm
test "$(uname -m)" = amd64
test "$(uname -v)" = "FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP"
test "$(sysctl -n kern.osreldate)" = 1501000
test "$(sha256 -q /boot/kernel/kernel)" = 1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994
case "$SYSDIR" in
    /*-12334a596709/sys) ;;
    *) echo "tx2_guest_pair: expected an absolute path ending in -12334a596709/sys" >&2; exit 1 ;;
esac
test "$(awk '/^#define[[:space:]]+__FreeBSD_version/{print $3}' "$SYSDIR/sys/param.h")" = 1501000

check_absent() {
    if ifconfig oxp0 >/dev/null 2>&1 || ifconfig oxp1 >/dev/null 2>&1 ||
        ifconfig oxp0.100 >/dev/null 2>&1 || ifconfig oxp1.100 >/dev/null 2>&1 ||
        kldstat -q -m tx2_guest_pair; then
        echo "tx2_guest_pair: unexpected interface or module" >&2
        exit 1
    fi
}

step() {
    echo "tx2_guest_pair: step $1"
    sysctl "debug.tx2_guest_pair=$1" >/dev/null
}

check_media() {
    # ifconfig queries extended media on the parents. vlan(4) forwards
    # the legacy query to the parent. Only autoselect should be listed.
    echo "tx2_guest_pair: $1 expects $2"
    ifconfig -m "$1" | awk -v active="$2" '
        $1 == "media:" {
            sub(/^[[:space:]]+/, "")
            medium = ($0 == "media: Ethernet autoselect (" active ")")
        }
        $1 == "status:" {
            sub(/^[[:space:]]+/, "")
            carrier = ($0 == (active == "none" ? "status: no carrier" : "status: active"))
        }
        $1 == "media" { count++; auto = ($2 == "autoselect") }
        END { exit !(medium && carrier && count == 1 && auto) }'
}

check_address() {
    ifconfig "$1" | awk -v ip="$2" '$1 == "inet" && $2 == ip { found++ } END { exit found != 1 }'
}

check_addresses() {
    check_address oxp0 198.51.100.1
    check_address oxp0.100 192.0.2.1
    if [ "$dual" = 1 ]; then
        check_address oxp1 198.51.100.5
        check_address oxp1.100 192.0.2.5
    fi
}

check_absent
make WITH_CTF=1 SYSDIR="$SYSDIR" TX2_GUEST_DUAL="$dual" clean
make WITH_CTF=1 SYSDIR="$SYSDIR" TX2_GUEST_DUAL="$dual"
readelf -S tx2_guest_pair.ko | grep -q '\.SUNW_ctf'
nm -D /boot/kernel/kernel > exports
nm -u tx2_guest_pair.ko > imports
awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
    $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
uname -v > tx2_guest_pair.ko.kernel
uname -v | cmp - tx2_guest_pair.ko.kernel
kldload ./tx2_guest_pair.ko

# SIOCSIFFLAGS may set IFF_UP despite a driver refusal. Check the actual
# carrier, running flag and data path inside the guest after every change.
ifconfig oxp0 up
ifconfig oxp1 up
check_media oxp0 none
check_media oxp1 none
step 1
if ifconfig oxp0 media autoselect 2>/dev/null; then
    echo "tx2_guest_pair: unexpected media write" >&2
    exit 1
fi
check_media oxp0 '1000baseT <full-duplex>'
if [ "$dual" = 1 ]; then
    check_media oxp1 '2500Base-T <full-duplex>'
else
    check_media oxp1 none
fi
ifconfig oxp0 down
if [ "$dual" = 0 ]; then
    ifconfig oxp1 down
fi
step 2
check_media oxp0 none
if [ "$dual" = 1 ]; then
    check_media oxp1 '2500Base-T <full-duplex>'
fi
ifconfig oxp0 up
if [ "$dual" = 0 ]; then
    ifconfig oxp1 up
fi
step 3
check_media oxp0 '1000baseT <full-duplex>'
ifconfig oxp0 inet 198.51.100.1/30
ifconfig oxp0.100 create
ifconfig oxp0.100 inet 192.0.2.1/30 up
if [ "$dual" = 1 ]; then
    ifconfig oxp1 inet 198.51.100.5/30
    ifconfig oxp1.100 create
    ifconfig oxp1.100 inet 192.0.2.5/30 up
fi
sleep 1
check_media oxp0.100 '1000baseT <full-duplex>'
check_addresses
step 4
check_media oxp0 none
check_media oxp1 none
check_addresses
ifconfig oxp0 down
original=$(ifconfig oxp0 | awk '$1 == "ether" {print $2; exit}')
test -n "$original"
test "${original##*:}" != 0a
ifconfig oxp0 ether "${original%:*}:0a"
step 5
ifconfig oxp0 ether "$original"
step 6
check_media oxp0 none
if [ "$dual" = 1 ]; then
    check_media oxp1 '2500Base-T <full-duplex>'
fi
check_addresses
ifconfig oxp0 up
step 7
check_addresses
check_media oxp0 none
check_media oxp1 none
if [ "$dual" = 1 ]; then
    ifconfig oxp1.100 inet 192.0.2.5 delete
    ifconfig oxp1.100 destroy
    ifconfig oxp1 inet 198.51.100.5 delete
    ifconfig oxp1 down
    ifconfig oxp1 up
fi
ifconfig oxp0.100 inet 192.0.2.1 delete
ifconfig oxp0.100 destroy
ifconfig oxp0 inet 198.51.100.1 delete
ifconfig oxp0 down
ifconfig oxp0 up
step 8
ifconfig oxp0 down
ifconfig oxp1 down
step 9
kldunload tx2_guest_pair
check_absent
if [ "$dual" = 1 ]; then
    echo "Guest dual active ports, independent queues, shared VID ARP and detach checks passed"
else
    echo "Guest two-port isolation, carrier generations, VLAN ARP and detach checks passed"
fi
