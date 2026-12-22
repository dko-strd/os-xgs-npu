#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.

# One offline build in a private amd64 OPNsense 26.7 guest. See
# docs/octeontx/tx2-lab.md for the kernel, source and isolation checks.
# Run from the fork root with a stable, read-only source archive.
#
#   sh contrib/octep_tx2/build-lab.sh src-12334a596709.tar.gz build-tx2
#
# The output parent must exist. Export the entire new directory to the
# development computer before discarding the guest. Verify SHA256SUMS
# against the digest printed here, then run sha256sum -c SHA256SUMS
# inside the exported directory. SOURCES.sha256 uses fork-relative paths.
# These are build targets, never a module load sequence.
set -eu
umask 077
export LC_ALL=C
unset CDPATH

fail() {
    echo "TX2 lab build failed: $*" >&2
    exit 1
}

if [ "$#" -ne 2 ] || [ -z "$1" ] || [ -z "$2" ]; then
    echo "usage: sh build-lab.sh src-12334a596709.tar.gz NEW-OUTPUT-DIRECTORY" >&2
    exit 64
fi
kernel='FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP'
kernel_hash=1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994
source_hash=19d3ada82cc0088c71e0dd5a55477e465ecd01396f9122d361b67cc889626626
archive_name=src-12334a596709.tar.gz
root=$(cd "$(dirname "$0")/../.." && pwd -P)
[ -f "$1" ] || fail "missing pinned kernel source archive $archive_name"
archive=$(realpath "$1") || fail "cannot resolve source archive"
case "$2" in
    /*) target=$2 ;;
    *) target=$PWD/$2 ;;
esac
parent=$(cd "$(dirname "$target")" && pwd -P) || fail "output parent does not exist"
target=$parent/$(basename "$target")
[ ! -e "$target" ] && [ ! -L "$target" ] || fail "output already exists"

check_kernel() {
    [ "$(uname -m)" = amd64 ] && [ "$(uname -v)" = "$kernel" ] ||
        fail "expected amd64 $kernel"
    [ "$(sysctl -n kern.osreldate)" = 1501000 ] || fail "unexpected kern.osreldate"
    [ "$(sha256 -q /boot/kernel/kernel)" = "$kernel_hash" ] ||
        fail "unexpected /boot/kernel/kernel digest"
}

check_archive() {
    [ "$(sha256 -q "$archive")" = "$source_hash" ] ||
        fail "source digest mismatch for $archive_name"
}

check_kernel
check_archive
work=$(mktemp -d "$parent/.tx2-lab.XXXXXXXX") || fail "cannot create private workspace"
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
out=$work/artifacts
src=$work/contrib/octep_tx2
helper=contrib/npuep/fetch-sources.sh
mkdir -p "$src" "$work/contrib/npuep" "$work/pool" "$out"

# Snapshot the driver once. Avoid old generated headers, flags and objects
# from the invoking checkout. Each target gets a fresh copy of the snapshot.
cd "$root"
for f in "$helper" contrib/octep_tx2/Makefile contrib/octep_tx2/build.sh contrib/octep_tx2/build-lab.sh \
    contrib/octep_tx2/octep_tx2*.c contrib/octep_tx2/tx2*.c contrib/octep_tx2/tx2*.h
do
    [ -f "$f" ] && [ ! -L "$f" ] || fail "missing or linked input $f"
    cp "$f" "$work/$f"
    digest=$(sha256 -q "$work/$f") || fail "cannot hash $f"
    printf '%s  %s\n' "$digest" "$f" >> "$out/SOURCES.sha256"
done

# build.sh is the allowlist. Check every declared KMOD has one selection
# and every selection yields the expected name. The diagnostic has no arg.
cd "$work"
awk '
    FILENAME == ARGV[1] && /^KMOD[[:space:]]*=/ {
        sub(/^KMOD[[:space:]]*=[[:space:]]*/, "")
        if ($1 !~ /^octep_tx2(_[a-z][a-z0-9_]*)?$/ || declared[$1]++) bad = 1
    }
    FILENAME == ARGV[2] && $2 ~ /^module=/ {
        name = $1
        sub(/^1:/, "", name)
        sub(/\)$/, "", name)
        if ($1 == "0:)") mod = "octep_tx2"
        else if ($1 ~ /^1:[a-z][a-z0-9_]*\)$/) mod = "octep_tx2_" name
        else { bad = 1; next }
        sub(/;$/, "", $2)
        if (!(mod in declared) || used[mod]++ || $2 != "module=" mod ".ko") bad = 1
        print mod
    }
    END {
        for (m in declared) if (!used[m]) bad = 1
        if (!used["octep_tx2"] || !used["octep_tx2_pf"] || !used["octep_tx2_offer"] ||
            !used["octep_tx2_fabric"] || !used["octep_tx2_net"]) bad = 1
        exit bad
    }
' "$src/Makefile" "$src/build.sh" > targets || fail "inconsistent Makefile and build.sh targets"

# Only one archive is visible to the helper. A symlink avoids allocating
# another 350 MiB in the guest tmpfs. Never reuse an extracted sys tree.
ln -s "$archive" "pool/$archive_name"
dst=$work/src-26.7-12334a596709
env -i PATH="$PATH" LC_ALL=C NONET=1 SRCPOOL="$work/pool" DST="$dst" sh "$helper" ||
    fail "offline extraction of $archive_name failed"
check_archive
sys=$dst/sys
[ -f "$sys/sys/param.h" ] &&
    [ "$(awk '/^#define[[:space:]]+__FreeBSD_version/{print $3}' "$sys/sys/param.h")" = 1501000 ] ||
    fail "missing or incompatible extracted sys/sys/param.h"

nm -D /boot/kernel/kernel > exports || fail "cannot read kernel exports"
[ -s exports ] || fail "kernel export table is empty"
printf '%s\n' "$kernel" > expected.kernel
{
    echo "kernel=$kernel"
    echo "kernel_sha256=$kernel_hash"
    echo "architecture=amd64"
    echo "osreldate=1501000"
    echo "kernel_source_commit=12334a596709d195acb73f0f069da82c570a3d84"
    echo "kernel_source_sha256=$source_hash"
    echo "validation=kernel stamp, nonempty CTF and strong kernel imports"
} > "$out/BUILD.txt"

validate_module() {
    ko=$1
    [ -s "$ko" ] && [ ! -L "$ko" ] || fail "missing module $ko"
    [ -f "$ko.kernel" ] && [ ! -L "$ko.kernel" ] && cmp -s "$ko.kernel" "$work/expected.kernel" ||
        fail "missing or incorrect kernel stamp for $ko"
    readelf -S "$ko" > "$work/sections" || fail "cannot read sections for $ko"
    awk '
        { for (i = 1; i + 4 <= NF; i++)
            if ($i == ".SUNW_ctf" && $(i+1) == "PROGBITS" &&
                $(i+4) ~ /^[0-9a-fA-F]+$/ && $(i+4) !~ /^0+$/) found++ }
        END { exit (found != 1) }
    ' "$work/sections" || fail "missing or empty CTF for $ko"
    nm -u "$ko" > "$work/imports" || fail "cannot read imports for $ko"
    awk '
        FILENAME == ARGV[1] {
            # FreeBSD nm marks globally exported IFUNCs such as memcpy
            # and memset with a lowercase i in this pinned kernel.
            if (NF == 3 && $1 ~ /^[0-9a-fA-F]+$/ && $2 ~ /^[A-Zi]$/ && $2 != "U")
                exports[$3] = 1
            next
        }
        NF == 2 && $1 == "U" {
            strong++
            if (!($2 in exports)) { print "Missing kernel export", $2; bad = 1 }
            next
        }
        NF == 2 && ($1 == "w" || $1 == "v") { next }
        NF { print "Unexpected nm line", $0; bad = 1 }
        END { exit (bad || !strong) }
    ' "$work/exports" "$work/imports" >&2 || fail "unverified kernel imports for $ko"
}

count=0
while IFS= read -r mod; do
    echo "Building $mod"
    (
        mkdir "$work/module"
        cd "$work/module"
        cp "$src"/* .
        if [ "$mod" = octep_tx2 ]; then
            set --
        else
            set -- "${mod#octep_tx2_}"
        fi
        env -i PATH="$PATH" LC_ALL=C SYSDIR="$sys" sh build.sh "$@" </dev/null ||
            fail "build.sh rejected $mod"
        validate_module "$mod.ko"
        cp "$mod.ko" "$mod.ko.kernel" "$out/"
    )
    rm -rf "$work/module"
    echo "module=$mod.ko" >> "$out/BUILD.txt"
    count=$((count + 1))
done < targets
check_kernel
(
    cd "$out"
    for f in BUILD.txt SOURCES.sha256 *.ko *.ko.kernel; do
        digest=$(sha256 -q "$f") || fail "cannot hash $f"
        printf '%s  %s\n' "$digest" "$f"
    done > SHA256SUMS
)
digest=$(sha256 -q "$out/SHA256SUMS") || fail "cannot hash final manifest"
[ ! -e "$target" ] && [ ! -L "$target" ] || fail "output appeared during build"
mv "$out" "$target"
echo "Verified $count lab modules"
echo "SHA256 (SHA256SUMS) = $digest"
