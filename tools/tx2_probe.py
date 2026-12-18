#!/usr/bin/env python3
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.
#
"""Inspect the XGS 4500r1 PCI firmware status without binding a driver.

The selector and the two PCI listing formats follow scripts/npuctl/npuhs.py.
The only live inputs here are the SMBIOS model and selected PCI configuration
fields. BAR readings are available here solely from offline recordings.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

PCICONF = '/usr/sbin/pciconf'
SELECTOR = re.compile(r'^[^@\s]*@(pci[0-9]+:[0-9]+:[0-9]+:[0-9]+):?\s')
ENDPOINT_ID = re.compile(r'\bchip=0xb200177d\b|\bvendor=0x177d\s+device=0xb200\b', re.I)
WIDTH_FLAGS = {4: (), 2: ('-h',), 1: ('-b',)}
FW_STATUS_VSEC_ID = 0xa3
READY_MAGIC = 0xabcdabcd  # contrib/octep/octep.h, OCTEP_READY_MAGIC


def endpoint(listing):
    """Return one physical function, independently of the bus number or driver name."""
    matches = []
    for line in listing.splitlines():
        match = SELECTOR.match(line)
        if match and ENDPOINT_ID.search(line):
            matches.append(match.group(1))
    if len(matches) != 1:
        raise ValueError(f'expected one 177d:b200 physical function, found {len(matches)}')
    return matches[0]


def firmware_status(read):
    """Follow PCIe extended capability headers. Never read an unrelated capability payload."""
    pos = 0x100
    seen = set()
    while pos:
        if len(seen) >= 64:
            raise ValueError('excessively long PCIe capability list')
        seen.add(pos)
        header = read(pos, 4)
        if header == 0 and pos == 0x100:
            return None
        if header in (0, 0xffffffff):
            raise ValueError(f'unreadable PCIe capability at {pos:#x}')
        following = header >> 20
        if following and (following < 0x100 or following % 4 or following in seen):
            raise ValueError(f'invalid PCIe capability link at {pos:#x}')
        if header & 0xffff == 0x000b:
            # After a backward link, a header already visited can bound this VSEC.
            limit = min((offset for offset in seen | {following} if offset > pos), default=0x1000)
            if pos + 8 > limit:
                raise ValueError('truncated vendor-specific capability')
            if read(pos + 4, 2) == FW_STATUS_VSEC_ID:
                # VSEC length includes both headers. The low nibble is the revision.
                length = read(pos + 6, 2) >> 4
                if length < 9 or pos + length > limit:
                    raise ValueError('invalid firmware status capability length')
                return pos, read(pos + 8, 1)
        pos = following
    return None


def register(value, width):
    if not re.fullmatch(r'[0-9a-fA-F]{%d}' % (2 * width), value):
        raise ValueError('unexpected PCI register value or width')
    return int(value, 16)


def report(read):
    offset, status = firmware_status(read) or (None, None)
    return {'model': 'XGS 4500r1', 'pf': '177d:b200', 'driver': None,
            'vsec_offset': offset, 'status_byte': status, 'marvell_ready': status == 1}


def output(*args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=5, check=True)
    except subprocess.CalledProcessError as error:
        if args[:2] == (PCICONF, '-r'):
            raise ValueError('PCI configuration read failed. Check /dev/pci permissions and securelevel.') from error
        raise
    return result.stdout.strip()


def live():
    product = output('/bin/kenv', '-q', 'smbios.system.product')
    version = output('/bin/kenv', '-q', 'smbios.system.version')
    if (product, version) != ('XGS', '4500r1'):
        raise ValueError('this probe requires an XGS 4500r1')
    selector = endpoint(output(PCICONF, '-l'))

    def read(offset, width):
        value = output(PCICONF, '-r', *WIDTH_FLAGS[width], selector, hex(offset))
        return register(value, width)

    return dict(report(read), source='FreeBSD PCI configuration', selector=selector)


def replay():
    path = Path(__file__).with_name('fixtures') / 'xgs4500r1.json'
    data = json.loads(path.read_text(encoding='utf-8'))
    if (data['system_product'], data['system_version'], data['pf']) != ('XGS', '4500r1', '177d:b200'):
        raise ValueError('wrong recording for this probe')

    def read(offset, width):
        return register(data['pci_reads'][hex(offset)], width)

    word = register(data['scratch_word'].removeprefix('0x'), 8)
    matches = word & 0xffffffff == READY_MAGIC
    return dict(report(read), source='SFOS recording', firmware=data['sfos'],
                tx_scratch_magic_matches=matches, candidate_table_offset=word >> 32 if matches else None)


def sdp_offer(word):
    """Decode the target boot log using the historical CN93xx ring exchange.

    The initial offer and a later acknowledgement share a direction tag.
    Only the boot log establishes which one this is. Never construct a reply.
    """
    if word < 0 or word >> 34 or word & 3 != 2:
        raise ValueError('unexpected SDP firmware word')
    return {'vf0_rings': (word >> 10) & 0xff, 'vfx_rings': (word >> 2) & 0xff,
            'vfs': (word >> 18) & 0xff, 'pf_srn': (word >> 26) & 0xff}


def replay_opnsense():
    path = Path(__file__).with_name('fixtures') / 'xgs4500r1-opnsense.json'
    data = json.loads(path.read_text(encoding='utf-8'))
    if (data['system_product'], data['system_version'], data['pf']) != ('XGS', '4500r1', '177d:b200'):
        raise ValueError('wrong recording for this probe')
    npu = data['npu']
    offer = sdp_offer(int(npu['ring_info_log'], 16))
    matches = ([offer['vf0_rings'], offer['vfx_rings']] == npu['num_vf_rings']
               and offer['pf_srn'] == npu['pf_srn']
               and offer['vfs'] + 1 == npu['sriov_totalvfs'])
    return dict(data, source='OPNsense and NPU console recording', sdp_offer=offer,
                offer_matches_target=matches)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--live', action='store_true', help='read configuration on FreeBSD')
    mode.add_argument('--replay', action='store_true', help='use the recorded SFOS fields offline')
    mode.add_argument('--replay-opnsense', action='store_true', help='compare the recorded SDP offer with target data')
    args = parser.parse_args(argv)
    try:
        if args.live:
            result = live()
        elif args.replay_opnsense:
            result = replay_opnsense()
        else:
            result = replay()
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f'TX2 probe failed: {error}', file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
