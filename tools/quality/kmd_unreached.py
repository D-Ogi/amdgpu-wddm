# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Ratchet for the functions of the kernel-mode driver that nothing in the driver reaches.

unreached.py says how the gate finds them. The functions from headers and .inc files, which the gate does not judge,
are display tables, Linux DML and the WDK here.

kmd_unreached_baseline.txt holds the accepted functions. docs/testing/kmd-static-checks.md says how to read a finding.
"""
import json
import os
import pathlib
import subprocess
import sys

from unreached import FLAVOURS, Gate, GateError


def sources(build):
    """The source files in the compile database that build.ps1 writes."""
    commands = build / 'compile_commands.json'
    try:
        files = [pathlib.Path(c['file']) for c in json.loads(commands.read_text(encoding='utf-8-sig'))]
    except (ValueError, KeyError, TypeError) as e:
        raise GateError(f'{commands}: not a compile database ({e})') from e
    if not files:
        raise GateError(f'{commands}: no source file')
    return files


def build(a):
    """Builds both flavours at the same time. MSVC adds CL, _CL_, LINK and _LINK_ to its command lines."""
    if not a.kits:
        raise GateError('--kits is necessary for a build')
    env = dict(os.environ, CL='', LINK='', _CL_='/Ob0', _LINK_='/OPT:NOICF')
    running = []
    for flavour in FLAVOURS:
        target = a.out / flavour
        target.mkdir(parents=True, exist_ok=True)
        log = target / 'build.log'
        with log.open('wb') as f:
            running.append((flavour, log, subprocess.Popen(
                ['pwsh', '-NoProfile', '-File', str(a.repo / 'driver/kmd/build.ps1'), '-Kits', str(a.kits.resolve()),
                 '-Out', str(target), '-Flavour', flavour, '-CompileOnly'], cwd=a.repo, env=env, stdout=f,
                stderr=subprocess.STDOUT)))
    failed = [(flavour, log) for flavour, log, p in running if p.wait()]
    for flavour, log in failed:
        print('\n'.join(log.read_text(encoding='utf-8', errors='replace').splitlines()[-15:]))
    if failed:
        raise GateError('the build failed: ' + ', '.join(f'{flavour} ({log})' for flavour, log in failed))


GATE = Gate(name='kmd-unreached', image='driver', map='bc250kmd.map', entry='DriverEntry', sources=sources, build=build,
            baseline=pathlib.Path(__file__).resolve().with_name('kmd_unreached_baseline.txt'))


def main(argv=None):
    return GATE.main(argv, __doc__, lambda parser: parser.add_argument(
        '--kits', type=pathlib.Path, help='the WDK and SDK packages, for the two builds'))


if __name__ == '__main__':
    sys.exit(main())
