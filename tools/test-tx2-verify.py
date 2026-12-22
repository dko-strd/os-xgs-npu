#!/usr/bin/env python3
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.
"""Exercise the checkout verifier with synthetic SMBIOS and PCI command replies."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = 'src/opnsense/scripts/xgs'
PF = 'none0@pci0:12:0:0: vendor=0x177d device=0xb200'
VF = 'none1@pci0:12:2:0: vendor=0x177d device=0xb203 subvendor=0x177d subdevice=0xb200'
CN83XX = 'octep0@pci0:7:0:0: vendor=0x177d device=0xa300'
ARMADA = 'none0@pci0:5:0:0: chip=0x708011ab'
READS = ['-r pci0:12:0:0 0x100', '-r -h pci0:12:0:0 0x104', '-r -h pci0:12:0:0 0x106',
         '-r -b pci0:12:0:0 0x108']


class VerifyTX2(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tree = Path(tmp.name) / 'source tree'
        self.root = Path(tmp.name) / 'root'
        self.bin = Path(tmp.name) / 'bin'
        self.calls = Path(tmp.name) / 'calls'
        self.bin.mkdir()
        (self.tree / '.git').mkdir(parents=True)
        (self.root / 'usr/local/sbin').mkdir(parents=True)
        (self.root / 'usr/local/sbin/opnsense-version').touch()
        (self.root / 'boot/modules').mkdir(parents=True)
        (self.root / 'boot/modules/octep.ko').touch()
        (self.root / 'boot/modules/octep.ko.kernel').write_text('test kernel\n', encoding='utf-8')
        # Exercise the actual board, model and probe logic. Redirect all
        # appliance commands and records into the temporary fixture.
        for path in ('install/verify.sh', 'tools/tx2_probe.py', SCRIPTS + '/models.py', SCRIPTS + '/board.sh'):
            text = (ROOT / path).read_text(encoding='utf-8')
            for name in ('/bin/kenv', '/usr/sbin/pciconf', '/usr/local/bin/php'):
                text = text.replace(name, str(self.bin / Path(name).name))
            for directory in ('/boot/', '/usr/local/', '/var/db/', '/var/log/'):
                text = text.replace(directory, str(self.root) + directory)
            dest = self.tree / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_text(text, encoding='utf-8')
        self.stub('uname', 'echo "test kernel"')
        self.stub('git', 'exit 1')
        self.stub('opnsense-version', 'echo "test image"')
        self.stub('php', 'echo amdtemp')
        self.stub('kldstat', '[ "$*" = "-q -m pci/octep" ]')
        self.stub('ifconfig', '[ "$*" = "-l" ] && echo oxp0 oxp1 oxp2 oxp3 oxp4 oxp5 oxp6 oxp7 oxp8 oxp9 oxp10 oxp11')
        self.stub('sysctl', '[ "$*" = "-n dev.cpu.0.temperature" ] && echo "$TEMP"')
        self.stub('kenv', '''
case "$*" in
    "-q smbios.system.product") echo "$PRODUCT" ;;
    "-q smbios.system.version") echo "$VERSION" ;;
    "-q smbios.planar.serial") echo "private_fixture_${ASSEMBLY}_end" ;;
    "-q smbios.planar.version") echo 06 ;;
    *) exit 1 ;;
esac''')
        self.stub('pciconf', '''
echo "$*" >> "$CALLS"
case "$*" in
    -l) printf '%s\\n' "$LISTING" ;;
    "-r pci0:12:0:0 0x100")
        [ "$HEADER" != denied ] || { echo private_fixture_denied >&2; exit 1; }
        echo "$HEADER" ;;
    "-r -h pci0:12:0:0 0x104") echo 00a3 ;;
    "-r -h pci0:12:0:0 0x106") echo 00c1 ;;
    "-r -b pci0:12:0:0 0x108") echo "$STATUS" ;;
    *) echo private_fixture_error >&2; exit 1 ;;
esac''')

    def stub(self, name, body):
        dest = self.bin / name
        dest.write_text('#!/bin/sh\n' + body + '\n', encoding='utf-8')
        dest.chmod(0o700)

    def verify(self, installed=False, **args):
        env = dict(os.environ, PATH=str(self.bin) + os.pathsep + os.environ['PATH'],
                   PRODUCT='XGS', VERSION='4500r1', ASSEMBLY='AMDA0209-0002', LISTING=PF,
                   TEMP='46.0C', HEADER='0001000b', STATUS='00', CALLS=str(self.calls))
        env.update(args)
        self.calls.write_text('', encoding='utf-8')
        script = self.tree / 'install/verify.sh'
        if installed:
            copy = self.root / 'usr/local/opnsense/scripts/npuctl/verify.sh'
            copy.parent.mkdir(parents=True, exist_ok=True)
            copy.write_bytes(script.read_bytes())
            script = copy
        p = subprocess.run(['/bin/sh', script], cwd=self.root, env=env,
                           capture_output=True, text=True, timeout=15)
        self.assertNotIn('private_fixture_', p.stdout + p.stderr)
        self.assertNotIn('pci0:', p.stdout)
        self.assertEqual(p.stderr, '')
        commands = self.calls.read_text(encoding='utf-8').splitlines()
        self.assertTrue(all(c == '-l' or c in READS for c in commands))
        return p.returncode, p.stdout, [c for c in commands if c != '-l']

    def diagnostic(self, **args):
        rc, output, reads = self.verify(**args)
        self.assertEqual(rc, 1)
        self.assertIn('system version 4500r1, board revision 06', output)
        self.assertIn('front-port operation remains unverified', output)
        self.assertNotIn('assembly 4500r1', output)
        self.assertNotIn('chain is intact', output)
        self.assertNotIn('does not currently have working front ports', output)
        self.assertNotIn('octep is loaded', output)
        return output, reads

    def test_status_is_distinct_from_sophos_readiness(self):
        for status, listing in [('00', VF + '\n' + PF), ('01', 'none0@pci0:12:0:0: chip=0xb200177d')]:
            output, reads = self.diagnostic(STATUS=status, LISTING=listing)
            self.assertEqual(reads, READS)
            self.assertIn('Host planar AMDA0209-0002', output)
            self.assertIn('NPU board file is AMDA0203-0002', output)
            self.assertIn('VSEC 0x00a3 status byte 0x' + status, output)
            self.assertIn('cannot establish Sophos firmware readiness', output)
            self.assertIn('CPU temperature readable', output)

    def test_missing_vsec_and_unreadable_data(self):
        output, reads = self.diagnostic(HEADER='00010001')
        self.assertEqual(reads, READS[:1])
        self.assertIn('VSEC 0x00a3 absent', output)
        for header in ('ffffffff', 'invalid', 'denied'):
            output, reads = self.diagnostic(HEADER=header, TEMP='')
            self.assertIn('identity or PCI read unconfirmed', output)
            self.assertIn('no CPU temperature', output)
            self.assertNotIn('status byte 0x00', output)
            self.assertEqual(reads, READS[:1])

    def test_ambiguous_endpoint_or_unknown_host_gets_no_register_reads(self):
        for listing in ('', VF, CN83XX, PF + '\n' + PF, PF + '\n' + CN83XX, PF + '\n' + ARMADA):
            output, reads = self.diagnostic(LISTING=listing)
            self.assertEqual(reads, [])
            self.assertIn('identity or PCI read unconfirmed', output)
        for assembly in ('', 'AMDA0203-0002', 'AMDA0299-0001'):
            output, reads = self.diagnostic(ASSEMBLY=assembly)
            self.assertEqual(reads, [])
            self.assertNotIn('Host planar AMDA0209-0002', output)

    def test_supported_assembly_wins_even_with_a_conflicting_version(self):
        for version in ('3300r1', '4500r1'):
            rc, output, reads = self.verify(VERSION=version, ASSEMBLY='AMDA0202-0004', LISTING=CN83XX,
                                            XGS_PLANAR_SERIAL='AMDA0209-0002', XGS_SYSTEM_VERSION='4500r1',
                                            XGS_SYSTEM_PRODUCT='XGS')
            self.assertEqual(rc, 0)
            self.assertEqual(reads, [])
            self.assertNotIn('passive PCI check', output)
            self.assertIn('12 front-port interfaces', output)

    def test_checkout_and_model_scope(self):
        for options in ({'PRODUCT': 'other'}, {'VERSION': '4500r3'}, {'VERSION': '4300r1'},
                        {'ASSEMBLY': 'AMDA0201-0003'}, {'installed': True}):
            _, output, reads = self.verify(**options)
            self.assertEqual(reads, [])
            self.assertNotIn('passive PCI check', output)
        (self.tree / '.git').rmdir()
        _, output, reads = self.verify()
        self.assertEqual(reads, [])
        self.assertNotIn('passive PCI check', output)

    def test_incomplete_checkout_cannot_pass(self):
        (self.tree / 'tools/tx2_probe.py').unlink()
        output, reads = self.diagnostic()
        self.assertIn('identity or PCI read unconfirmed', output)
        self.assertEqual(reads, [])


if __name__ == '__main__':
    unittest.main()
