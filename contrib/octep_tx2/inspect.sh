#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# One snapshot on the isolated XGS 4500r1. Supply digests from the trusted
# build machine. Keep this script, the survey, module and stamp together.
set -eu
cd "$(dirname "$0")"
if [ "$#" -ne 3 ]; then
    echo "usage: sh inspect.sh KERNEL_SHA256 MODULE_SHA256 SURVEY_SHA256" >&2
    exit 64
fi
verify() {
    if [ "$(sha256 -q "$1")" != "$2" ]; then
        echo "SHA-256 mismatch for $1" >&2
        exit 1
    fi
}
test "$(uname -m)" = amd64
uname -v | cmp - octep_tx2.ko.kernel
verify /boot/kernel/kernel "$1"
verify octep_tx2.ko "$2"
verify survey "$3"
if kldstat -q -n octep_tx2.ko; then
    echo "octep_tx2 already loaded" >&2
    exit 1
fi
./survey --rings
kldload ./octep_tx2.ko
kldunload octep_tx2
./survey --scratch
