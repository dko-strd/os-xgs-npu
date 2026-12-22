#!/usr/bin/env python3
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.
#
"""Exercise the TX2 lab wrapper with synthetic build tools and no kernel access."""

import hashlib
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
KERNEL = 'FreeBSD 15.1-RELEASE-p1 stable/26.7-n283674-12334a596709 SMP'
KERNEL_HASH = '1cf340786b61bebc12a65556b416007baceefd8cfcb4f3750910e5243c9d8994'
SOURCE_HASH = '19d3ada82cc0088c71e0dd5a55477e465ecd01396f9122d361b67cc889626626'
TARGETS = ('base pf offer reply nwa attrs check layout buffers service calls link binding '
           'held program trial cycle filter slots fabric net lan').split()

# Run the actual source helper and build.sh. The stand-ins know nothing
# about the wrapper's temporary directory layout. Never call host make.
STUB = r'''#!/bin/sh
set -eu
bin=$(dirname "$0")
mode=$(cat "$bin/mode")
case "${0##*/}" in
uname)
    case "$1" in
        -m) echo amd64 ;;
        -v) echo '@KERNEL@' ;;
        *) exit 2 ;;
    esac ;;
sysctl) echo 1501000 ;;
sha256)
    case "$1" in
        -c) test "$2" = '@KERNEL_HASH@' && test "$3" = /boot/kernel/kernel ;;
        -q)
            case "$2" in
                /boot/kernel/kernel)
                    if [ "$mode" = badkernel ]; then echo stale; else echo '@KERNEL_HASH@'; fi ;;
                *.tar.gz)
                    if [ "$(cat "$2")" = fixture ]; then echo '@SOURCE_HASH@'; else echo wrong; fi ;;
                *) sha256sum "$2" | awk '{print $1}' ;;
            esac ;;
        *) exit 2 ;;
    esac ;;
tar)
    test "$1" = -xzf && test "$(cat "$2")" = fixture && test "$3" = -C
    echo extract >> "$bin/log"
    mkdir -p "$4/sys/sys"
    if [ "$mode" = badheaders ]; then ver=1500999; else ver=1501000; fi
    echo "#define __FreeBSD_version $ver" > "$4/sys/sys/param.h" ;;
make)
    test "$1" = WITH_CTF=1 && test "$2" = "SYSDIR=$SYSDIR"
    test -f "$SYSDIR/sys/param.h"
    test -z "${CFLAGS-}${MAKEFLAGS-}${MAKEOBJDIR-}"
    if [ "${3-}" = clean ]; then
        test ! -f previous
        touch previous
        exit 0
    fi
    test "$#" -eq 2 && test -f previous
    name=$(env | awk -F= '/^TX2_.*=1$/ {print $1}')
    case "$name" in
        "") mod=octep_tx2 ;;
        TX2_PF_DRIVER) mod=octep_tx2_pf ;;
        TX2_*_TEST) mod=octep_tx2_$(echo "$name" | sed 's/^TX2_//;s/_TEST$//' | tr A-Z a-z) ;;
        *) exit 2 ;;
    esac
    echo "$mod" >> "$bin/log"
    if [ "$mode" = failbuild ] && [ "$mod" = octep_tx2_pf ]; then exit 1; fi
    echo "$mod" > "$mod.ko" ;;
readelf)
    test "$1" = -S && test -s "$2"
    size=006c48
    if [ "$mode" = noctf ]; then size=000000; fi
    echo "  [21] .SUNW_ctf  PROGBITS 0000000000000000 01deb8 $size 00  0 0 4" ;;
nm)
    case "$1" in
        -D)
            echo "0000000000012345 T kernel_service"
            echo "0000000000012367 i memcpy"
            echo "0000000000012378 t file_local"
            echo "                 U unresolved_in_kernel" ;;
        -u)
            test -f "$2"
            case "$mode" in
                noimports) exit 0 ;;
                missing) echo "             U absent_symbol" ;;
                undefined) echo "             U unresolved_in_kernel" ;;
                private) echo "             U file_local" ;;
                internal) echo "             U tx2_missing" ;;
                *) echo "                 U kernel_service"; echo "                 U memcpy"
                   echo "                 w optional" ;;
            esac ;;
        *) exit 2 ;;
    esac ;;
*) exit 2 ;;
esac
'''


class BuildLab(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.src = self.root / 'contrib/octep_tx2'
        self.src.mkdir(parents=True)
        for file in ('Makefile', 'build.sh', 'build-lab.sh'):
            shutil.copyfile(ROOT / 'contrib/octep_tx2' / file, self.src / file)
        helper = self.root / 'contrib/npuep/fetch-sources.sh'
        helper.parent.mkdir()
        shutil.copyfile(ROOT / 'contrib/npuep/fetch-sources.sh', helper)
        for file in ('octep_tx2.c', 'tx2_iommu.c', 'tx2_pf.h'):
            (self.src / file).write_text('fixture\n')
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        stub = (STUB.replace('@KERNEL@', KERNEL).replace('@KERNEL_HASH@', KERNEL_HASH)
                .replace('@SOURCE_HASH@', SOURCE_HASH))
        for tool in ('uname', 'sysctl', 'sha256', 'tar', 'make', 'readelf', 'nm'):
            path = self.bin / tool
            path.write_text(stub)
            path.chmod(0o700)
        self.archive = self.root / 'src-12334a596709.tar.gz'
        self.archive.write_text('fixture')
        self.out = self.root / 'build-tx2'

    def invoke(self, mode='ok', error=None):
        (self.bin / 'mode').write_text(mode)
        env = dict(os.environ, PATH=str(self.bin) + os.pathsep + os.environ['PATH'],
                   MAKEFLAGS='bad', CFLAGS='bad', MAKEOBJDIR='/invalid', TX2_NET_TEST='1')
        result = subprocess.run(['sh', self.src / 'build-lab.sh', self.archive.name, self.out.name],
                                cwd=self.root, env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(list(self.root.glob('.tx2-lab.*')), [])
        if error is not None:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(error, result.stderr)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def verify_manifest(self, manifest, directory, expected):
        entries = {}
        for line in manifest.read_text().splitlines():
            digest, name = line.split('  ')
            self.assertNotIn(name, entries)
            entries[name] = digest
            self.assertEqual(digest, hashlib.sha256((directory / name).read_bytes()).hexdigest())
        self.assertEqual(set(entries), set(expected))

    def test_complete_build_and_future_target(self):
        script = self.src / 'build.sh'
        script.write_text(script.read_text().replace(
            '    *) echo "usage:', '    1:extra) module=octep_tx2_extra.ko; '
            'export TX2_EXTRA_TEST=1 ;;\n    *) echo "usage:'))
        with (self.src / 'Makefile').open('a') as f:
            f.write('\nKMOD=\toctep_tx2_extra\n')
        (self.src / 'octep_tx2.ko').write_text('preserved')
        # A second candidate must never reach the helper.
        (self.root / 'a-12334a596709.tar.gz').write_text('wrong')
        stdout = self.invoke()
        self.assertEqual((self.src / 'octep_tx2.ko').read_text(), 'preserved')
        mods = re.findall(r'^[ \t]*[01]:[^)]*\) module=(octep_tx2\w*)\.ko',
                          script.read_text(), re.MULTILINE)
        required = {'octep_tx2' if name == 'base' else 'octep_tx2_' + name
                    for name in TARGETS + ['extra']}
        self.assertFalse(required.difference(mods))
        self.assertEqual((self.bin / 'log').read_text().splitlines(), ['extract'] + mods)
        files = ['SOURCES.sha256', 'BUILD.txt']
        for mod in mods:
            ko = mod + '.ko'
            self.assertEqual((self.out / ko).read_text(), mod + '\n')
            self.assertEqual((self.out / (ko + '.kernel')).read_text(), KERNEL + '\n')
            files.extend([ko, ko + '.kernel'])
        self.assertEqual({p.name for p in self.out.iterdir()}, set(files + ['SHA256SUMS']))
        self.verify_manifest(self.out / 'SHA256SUMS', self.out, files)
        self.verify_manifest(self.out / 'SOURCES.sha256', self.root, [
            str(p.relative_to(self.root)) for p in (self.root / 'contrib').rglob('*')
            if p.is_file() and p.suffix != '.ko'])
        digest = hashlib.sha256((self.out / 'SHA256SUMS').read_bytes()).hexdigest()
        self.assertIn('SHA256 (SHA256SUMS) = ' + digest, stdout)
        self.invoke(error='output already exists')

    def test_source_pins(self):
        self.archive.unlink()
        self.invoke(error='missing pinned kernel source')
        self.archive.write_text('other')
        self.invoke(error='source digest mismatch')
        self.assertFalse((self.bin / 'log').exists())

    def test_failures_publish_nothing(self):
        for mode, error in (
                ('badkernel', 'kernel digest'), ('badheaders', 'sys/sys/param.h'),
                ('failbuild', 'build.sh rejected octep_tx2_pf'), ('noctf', 'empty CTF'),
                ('noimports', 'unverified kernel imports'), ('missing', 'absent_symbol'),
                ('undefined', 'unresolved_in_kernel'), ('private', 'file_local'),
                ('internal', 'build.sh rejected')):
            with self.subTest(mode=mode):
                self.invoke(mode, error)
                self.assertFalse(self.out.exists())

    def test_mismatched_target_lists(self):
        with (self.src / 'Makefile').open('a') as f:
            f.write('\nKMOD=\toctep_tx2_orphan\n')
        self.invoke(error='inconsistent Makefile')
        self.assertFalse((self.bin / 'log').exists())

    def test_wrong_stamp(self):
        with (self.src / 'build.sh').open('a') as f:
            f.write('\necho stale >> "$module.kernel"\n')
        self.invoke(error='incorrect kernel stamp')
        self.assertFalse(self.out.exists())


if __name__ == '__main__':
    unittest.main()
