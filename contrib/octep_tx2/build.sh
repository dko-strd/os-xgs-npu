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
: "${SYSDIR:?set SYSDIR to the matching OPNsense sys directory}"
kernel=$(uname -v)
revision=$(printf '%s\n' "$kernel" | sed -nE 's/.*-n[0-9]+-([a-f0-9]+) .*/\1/p')
test -n "$revision" && test "$(uname -m)" = amd64 || exit 1
case "$SYSDIR" in
    *-"$revision"/sys) ;;
    *) echo "Expected ...-$revision/sys" >&2; exit 1 ;;
esac
test "$(awk '/^#define[[:space:]]+__FreeBSD_version/{print $3}' "$SYSDIR/sys/param.h")" = "$(sysctl -n kern.osreldate)"
rm -f octep_tx2.ko.kernel
make WITH_CTF=1 SYSDIR="$SYSDIR" clean
make WITH_CTF=1 SYSDIR="$SYSDIR"
symbols=$(nm -u octep_tx2.ko)
if printf '%s\n' "$symbols" | grep -E ' (octep_|tx2_)'; then
    echo "Unresolved internal symbols" >&2
    exit 1
fi
printf '%s\n' "$kernel" > octep_tx2.ko.kernel
