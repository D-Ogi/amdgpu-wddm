# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Ratchet for the functions of the kernel-mode driver that nothing in the driver reaches.

unreached.py says how the gate finds them. The functions from headers and .inc files, which the gate does not judge,
are display tables, Linux DML and the WDK here.

The lab build of the pair is the one the lab really builds: with -PhoenixLib, so the Phoenix KMD sources and the
Phoenix branch of every conditional are in it. Nothing is hidden by that build in place of a lab build without the
library, because no function is defined in the branch a Phoenix build does not compile: every such branch holds a
macro or a few statements. A caller that only a plain lab build compiles is in the release build too, which never
defines AMDGPU_WDDM_PHOENIX_KMD, so the pair still sees it. A function that only the Phoenix sources define is in
one build alone and stays unjudged, as a release-only or lab-only function always has.

Both builds also compile one function that nothing calls. A build that keeps it in the image drops nothing, so the
gate refuses to judge that build instead of reporting every function of the driver as unreached.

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


CONTROL = 'unreached_control'


def phoenix_library(a):
    """The Phoenix library of the lab build, built in --out when it is not there yet."""
    target = a.out / 'phx-lib'
    library = target / 'nagi_phoenix.lib'
    if library.is_file():
        return library
    root = os.environ.get('BC250_ROOT')
    if not root:
        raise GateError('BC250_ROOT is necessary for the Phoenix library of the lab build')
    target.mkdir(parents=True, exist_ok=True)
    log = target / 'build.log'
    with log.open('wb') as f:
        failed = subprocess.call(
            [sys.executable, '-I', '-B', str(a.repo / 'driver/phoenix/tools/build_phoenix_lib.py'),
             '--root', root, '--out', str(target), '--flavour', 'lab', '--lib-only'], cwd=a.repo, stdout=f,
            stderr=subprocess.STDOUT)
    if failed or not library.is_file():
        print('\n'.join(log.read_text(encoding='utf-8', errors='replace').splitlines()[-15:]))
        raise GateError(f'the Phoenix library of the lab build failed ({log})')
    return library


def build(a):
    """Builds both flavours at the same time. MSVC adds CL, _CL_, LINK and _LINK_ to its command lines."""
    if not a.kits:
        raise GateError('--kits is necessary for a build')
    a.out.mkdir(parents=True, exist_ok=True)
    control = a.out / f'{CONTROL}.c'
    control.write_text(f'void {CONTROL}(void);\nvoid {CONTROL}(void) {{ }}\n', encoding='utf-8')
    library = phoenix_library(a)
    env = dict(os.environ, CL='', LINK='', _CL_='/Ob0', _LINK_='/OPT:NOICF')
    running = []
    for flavour in FLAVOURS:
        target = a.out / flavour
        target.mkdir(parents=True, exist_ok=True)
        log = target / 'build.log'
        # The lab flavour is the one the lab builds: the Phoenix KMD sources and their branch of every conditional.
        phoenix = ['-PhoenixLib', str(library)] if flavour == 'lab' else []
        with log.open('wb') as f:
            running.append((flavour, log, subprocess.Popen(
                ['pwsh', '-NoProfile', '-File', str(a.repo / 'driver/kmd/build.ps1'), '-Kits', str(a.kits.resolve()),
                 '-Out', str(target), '-Flavour', flavour, '-CompileOnly', '-ControlSource', str(control), *phoenix],
                cwd=a.repo, env=env, stdout=f, stderr=subprocess.STDOUT)))
    failed = [(flavour, log) for flavour, log, p in running if p.wait()]
    for flavour, log in failed:
        print('\n'.join(log.read_text(encoding='utf-8', errors='replace').splitlines()[-15:]))
    if failed:
        raise GateError('the build failed: ' + ', '.join(f'{flavour} ({log})' for flavour, log in failed))


GATE = Gate(name='kmd-unreached', image='driver', map='bc250kmd.map', entry='DriverEntry', sources=sources, build=build,
            control=CONTROL, baseline=pathlib.Path(__file__).resolve().with_name('kmd_unreached_baseline.txt'))


def main(argv=None):
    return GATE.main(argv, __doc__, lambda parser: parser.add_argument(
        '--kits', type=pathlib.Path, help='the WDK and SDK packages, for the two builds'))


if __name__ == '__main__':
    sys.exit(main())
