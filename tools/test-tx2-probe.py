#!/usr/bin/env python3
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.
#
"""Exercise the PCI probe with XGS 4500r1 readings and a stand-in for FreeBSD commands."""

import contextlib
import importlib.util
import io
import json
import subprocess
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location('tx2_probe', HERE / 'tx2_probe.py')
probe = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(probe)

SELECTOR = 'pci0:9:0:0'
PF = ('none0@pci0:9:0:0:\tclass=0x028000 rev=0x00 hdr=0x00 vendor=0x177d device=0xb200 '
      'subvendor=0x177d subdevice=0xb200\n')
VF = ('none1@pci0:9:2:0:\tclass=0x028000 rev=0x00 hdr=0x00 vendor=0x177d device=0xb203 '
      'subvendor=0x177d subdevice=0xb200\n')
LEGACY = 'none0@pci0:9:0:0:\tclass=0x028000 card=0xb200177d chip=0xb200177d rev=0x00 hdr=0x00\n'
KEN_PRODUCT = ('/bin/kenv', '-q', 'smbios.system.product')
KEN_VERSION = ('/bin/kenv', '-q', 'smbios.system.version')
LIST_PCI = ('/usr/sbin/pciconf', '-l')


class Tx2Probe(unittest.TestCase):
    def setUp(self):
        self.fixture = json.loads((HERE / 'fixtures' / 'xgs4500r1.json').read_text(encoding='utf-8'))
        self.readings = self.fixture['pci_reads']

    def test_selects_only_the_physical_function(self):
        for listing in (VF + PF, LEGACY + VF):
            with self.subTest(listing=listing):
                self.assertEqual(probe.endpoint(listing), SELECTOR)

    def test_refuses_missing_or_ambiguous_endpoint(self):
        for listing in ('', VF, PF + PF.replace('pci0:9:', 'pci0:10:')):
            with self.subTest(listing=listing), self.assertRaises(ValueError):
                probe.endpoint(listing)

    def test_recorded_vsec_is_present_with_status_zero(self):
        def read(offset, width):
            value = self.readings[hex(offset)]
            self.assertEqual(len(value), width * 2)
            return int(value, 16)

        self.assertEqual(probe.firmware_status(read), (0x4c8, 0))

    def test_ends_without_matching_vsec(self):
        registers = {(0x100, 4): 0x0001000b, (0x104, 2): 0x0002}
        self.assertIsNone(probe.firmware_status(lambda offset, width: registers[offset, width]))

    def test_rejects_malformed_capability_chains(self):
        for headers in ({0x100: 0xffffffff}, {0x100: 0x08010001}, {0x100: 0x10210001},
                        {0x100: 0x10410001, 0x104: 0x10010001}, {0x100: 0xffc10001, 0xffc: 0x0001000b}):
            with self.subTest(headers=headers), self.assertRaises(ValueError):
                probe.firmware_status(lambda offset, width: headers[offset])

    def test_short_or_overlapping_vsec_is_rejected_before_reading_status(self):
        for header, length in ((0x0001000b, 0x0081), (0x1081000b, 0x00c1), (0x0001000b, 0xfff1)):
            registers = {(0x100, 4): header, (0x104, 2): 0x00a3, (0x106, 2): length}
            with self.subTest(header=header, length=length), self.assertRaises(ValueError):
                probe.firmware_status(lambda offset, width: registers[offset, width])

    def test_skips_vsec_payload_if_the_next_header_overlaps_it(self):
        registers = {(0x100, 4): 0x1041000b}
        with self.assertRaises(ValueError):
            probe.firmware_status(lambda offset, width: registers[offset, width])

    def test_backward_link_cannot_reuse_a_header_as_vsec_id_or_status(self):
        # A previous header ending in 01 would look like firmware ready at byte 8.
        for previous in (0x10c, 0x110):
            registers = {(0x100, 4): (previous << 20) | 0x10001, (previous, 4): 0x10810001,
                         (0x108, 4): 0x0001000b}
            if previous == 0x110:
                registers.update({(0x10c, 2): 0x00a3, (0x10e, 2): 0x00c1})
            with self.subTest(previous=previous), self.assertRaises(ValueError):
                probe.firmware_status(lambda offset, width: registers[offset, width])

    def test_backward_link_allows_vsec_ending_at_previous_header(self):
        registers = {(0x100, 4): 0x11410001, (0x114, 4): 0x10810001, (0x108, 4): 0x0001000b,
                     (0x10c, 2): 0x00a3, (0x10e, 2): 0x00c1, (0x110, 1): 1}
        self.assertEqual(probe.firmware_status(lambda offset, width: registers[offset, width]), (0x108, 1))

    def test_recorded_front_port_mapping(self):
        ports = {port['label']: (port['pport'], port['fp_lifindex']) for port in self.fixture['ports']}
        self.assertEqual(len(self.fixture['ports']), 12)
        copper = {f'Port{n}': (f'pport_l6s2p{n + 3}', n + 3) for n in range(1, 9)}
        fibre = {'PortF1': ('pport_l3', 1), 'PortF2': ('pport_l2', 0),
                 'PortF3': ('pport_l5', 3), 'PortF4': ('pport_l4', 2)}
        self.assertEqual(ports, {**copper, **fibre})

    def fake_commands(self, args, **kwargs):
        self.assertFalse(kwargs.get('shell', False))
        command = tuple(args)
        replies = self.replies
        if command in replies:
            return subprocess.CompletedProcess(args, 0, stdout=replies[command], stderr='')
        self.assertEqual(command[:2], ('/usr/sbin/pciconf', '-r'))
        self.assertEqual(command[-2], SELECTOR)
        value = self.readings[command[-1]]
        size_flags = {2: ('-b',), 4: ('-h',), 8: ()}
        self.assertEqual(command[2:-2], size_flags[len(value)])
        return subprocess.CompletedProcess(args, 0, stdout=value + ' \n', stderr='')

    def test_live_probe_only_reads_the_recorded_pci_registers(self):
        self.replies = {KEN_PRODUCT: 'XGS\n', KEN_VERSION: '4500r1\n', LIST_PCI: VF + PF}
        for status in (0, 1, 2):
            with self.subTest(status=status):
                self.readings['0x4d0'] = f'{status:02x}'
                with patch.object(probe.subprocess, 'run', side_effect=self.fake_commands) as run:
                    result = probe.live()
                commands = [tuple(call.args[0]) for call in run.call_args_list]
                self.assertCountEqual(commands[:2], (KEN_PRODUCT, KEN_VERSION))
                self.assertEqual(commands[2], LIST_PCI)
                self.assertCountEqual([command[-1] for command in commands[3:]], self.readings)
                self.assertEqual(result['vsec_offset'], 0x4c8)
                self.assertEqual(result['status_byte'], status)
                self.assertIs(result['marvell_ready'], status == 1)
                self.assertIsNone(result['driver'])

    def test_wrong_appliance_stops_before_pci_commands(self):
        for product, version in (('other', '4500r1'), ('XGS', '4300r1'), ('XGS', '4500r2')):
            self.replies = {KEN_PRODUCT: product + '\n', KEN_VERSION: version + '\n'}
            with self.subTest(product=product, version=version):
                with patch.object(probe.subprocess, 'run', side_effect=self.fake_commands) as run:
                    with self.assertRaises(ValueError):
                        probe.live()
                self.assertTrue(all(tuple(call.args[0]) in self.replies for call in run.call_args_list))

    def test_live_probe_rejects_a_malformed_register_reply(self):
        self.replies = {KEN_PRODUCT: 'XGS\n', KEN_VERSION: '4500r1\n', LIST_PCI: PF,
                        ('/usr/sbin/pciconf', '-r', SELECTOR, '0x100'): 'malformed\n'}
        with patch.object(probe.subprocess, 'run', side_effect=self.fake_commands):
            with self.assertRaises(ValueError):
                probe.live()

    def test_live_probe_distinguishes_absent_vsec_from_status_zero(self):
        self.replies = {KEN_PRODUCT: 'XGS\n', KEN_VERSION: '4500r1\n', LIST_PCI: PF}
        self.readings = {'0x100': '00010001'}
        with patch.object(probe.subprocess, 'run', side_effect=self.fake_commands):
            result = probe.live()
        self.assertIsNone(result['vsec_offset'])
        self.assertIsNone(result['status_byte'])
        self.assertIs(result['marvell_ready'], False)

    def test_replay_prints_the_sfos_startup_values_without_running_commands(self):
        stdout = io.StringIO()
        with patch.object(probe.subprocess, 'run') as run, contextlib.redirect_stdout(stdout):
            self.assertEqual(probe.main(['--replay']), 0)
        run.assert_not_called()
        result = json.loads(stdout.getvalue())
        self.assertEqual(result['source'], 'SFOS recording')
        self.assertEqual(result['vsec_offset'], 0x4c8)
        self.assertEqual(result['status_byte'], 0)
        self.assertIs(result['marvell_ready'], False)
        self.assertIs(result['tx_scratch_magic_matches'], True)
        self.assertEqual(result['candidate_table_offset'], 32 * 1024 * 1024)
        self.assertIsNone(result['driver'])

    def test_recorded_opnsense_map_matches_sfos_facilities(self):
        with patch.object(probe.subprocess, 'run') as run:
            data = probe.replay_opnsense()
        run.assert_not_called()
        self.assertEqual(data['bar_bytes'], self.fixture['bar_bytes'])
        self.assertEqual(data['bar0']['scratch'], self.fixture['scratch_word'])
        self.assertEqual(int(data['bar4']['offset'], 16), probe.replay()['candidate_table_offset'])
        self.assertEqual(data['bar4']['pem'], data['npu']['pem_num'])
        self.assertEqual([(f['name'], f['bytes'], f['count']) for f in data['bar4']['facilities']],
                         [(f['name'], f['bytes'], f['h2t_dbells']) for f in self.fixture['facilities']])

    def test_offer_matches_device_tree_and_target_vf_limit(self):
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            self.assertEqual(probe.main(['--replay-opnsense']), 0)
        data = json.loads(stdout.getvalue())
        self.assertTrue(data['offer_matches_target'])
        self.assertEqual(data['sdp_offer'], dict(vf0_rings=64, vfx_rings=1, vfs=48, pf_srn=0))
        self.assertEqual(data['host_vfs_enabled'], 0)
        self.assertFalse(data['npu']['sdp_vf0_rings_present'])

    def test_sdp_field_boundaries_and_direction(self):
        self.assertEqual(probe.sdp_offer(2 | (3 << 2) | (17 << 10) | (45 << 18) | (72 << 26)),
                         dict(vf0_rings=17, vfx_rings=3, vfs=45, pf_srn=72))
        for word in (-2, 0, 1, 3, 0xc10005, 2 | (1 << 34), 0xffffffffffffffff):
            with self.subTest(word=word), self.assertRaises(ValueError):
                probe.sdp_offer(word)

    def test_live_command_errors_are_reported_on_stderr(self):
        failures = (OSError('device unavailable'), subprocess.CalledProcessError(1, KEN_PRODUCT))
        for error in failures:
            with self.subTest(error=error):
                stdout, stderr = io.StringIO(), io.StringIO()
                with patch.object(probe.subprocess, 'run', side_effect=error) as run:
                    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                        self.assertEqual(probe.main(['--live']), 1)
                self.assertEqual(run.call_count, 1)
                self.assertEqual(stdout.getvalue(), '')
                self.assertIn(str(error), stderr.getvalue())

    def test_denied_pci_read_is_not_reported_as_status_zero(self):
        command = (probe.PCICONF, '-r', SELECTOR, '0x100')
        with patch.object(probe.subprocess, 'run', side_effect=subprocess.CalledProcessError(1, command)):
            with self.assertRaisesRegex(ValueError, 'PCI configuration read failed'):
                probe.output(*command)


if __name__ == '__main__':
    unittest.main()
