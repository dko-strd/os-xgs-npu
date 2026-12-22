#!/usr/bin/env python3
#-
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Abdelmonem Awad <eg2@live.com>
# Origin: os-xgs-npu (https://github.com/AbdelmonemAwad/os-xgs-npu). Any copy, port, translation or
# rewrite of this file, by any person or tool, must keep these lines and the BSD-2-Clause licence
# text; removing them infringes the author's copyright.
#
"""Build and run the portable TX2 C tests. No kernel module or device access."""

import argparse
import os
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'),
                        help='one compiler executable, by default CC or cc')
    parser.add_argument('--sanitize', action='store_true',
                        help='check address and undefined behavior errors')
    args = parser.parse_args()
    flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror']
    if args.sanitize:
        flags += ['-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    tests = sorted(Path(__file__).resolve().parent.glob('test-tx2-*.c'))
    if not tests:
        parser.error('no TX2 tests found')
    with tempfile.TemporaryDirectory(prefix='tx2-test-') as tmp:
        for i, source in enumerate(tests, 1):
            print(f'[{i}/{len(tests)}] {source.stem}', flush=True)
            out = Path(tmp) / source.stem
            subprocess.run([args.cc, *flags, str(source), '-o', str(out)], check=True)
            subprocess.run([str(out)], check=True)
    print(f'{len(tests)} portable TX2 tests passed with {args.cc}')


if __name__ == '__main__':
    main()
