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
if ifconfig oxp0 >/dev/null 2>&1 || kldstat -q -m tx2_guest_backend; then
    echo "Test interface or module already present" >&2
    exit 1
fi

case "${1:-}" in
    reply) step=1 ;;
    abort) step=2 ;;
    *) echo "Select reply or abort, once per disposable guest" >&2; exit 1 ;;
esac
make WITH_CTF=1 SYSDIR="$SYSDIR" clean
make WITH_CTF=1 SYSDIR="$SYSDIR"
readelf -S tx2_guest_backend.ko | grep -q '\.SUNW_ctf'
nm -D /boot/kernel/kernel > exports
nm -u tx2_guest_backend.ko > imports
awk 'NR == FNR { if (NF == 3) exports[$3] = 1; next }
    $1 == "U" && !($2 in exports) { print "missing", $2; exit 1 }' exports imports
uname -v > tx2_guest_backend.ko.kernel
uname -v | cmp - tx2_guest_backend.ko.kernel
kldload ./tx2_guest_backend.ko

# The test holds its owner lock while the shell configures the new interface.
sysctl "debug.tx2_guest_backend=$step" >/dev/null &
owner=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do
    if ifconfig oxp0 >/dev/null 2>&1; then break; fi
    sleep 0.1
done
sleep 0.1
ifconfig oxp0 inet 192.0.2.1/30 up
wait "$owner"
ifconfig oxp0 down
# FreeBSD net/if.c discards the SIOCSIFFLAGS driver return value. Verify
# the driver flags, carrier and both data directions after this request.
ifconfig oxp0 up
sysctl debug.tx2_guest_backend=3 >/dev/null
ifconfig oxp0 down
echo "Guest backend $1 and stop checks passed"
