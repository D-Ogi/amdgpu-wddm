# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline gates of the generic KMD transition tool, on the development PC only (no lab access).

    python check-offline.py            py_compile, PowerShell 5.1 parse, literal gates and every host test
    python check-offline.py --quick    the same without the tests that launch bounded-child.exe

The bounded-child tests start short-lived hidden powershell.exe children inside a Job that the helper kills (at
most a few seconds); nothing resident, nothing with a visible window. Invalid select-driver arguments are
tested before any device opens. Full mode also tests the receipt-pipe fixture built from source.
Outputs go to host-tests/<UTC stamp>/ under this directory, never to C:.
"""
import argparse
import json
import os
import py_compile
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from kmdcommon import BASE, OPS, POWERSHELL, TEMPLATE, HOST_TESTS, ps_env  # noqa: E402
import build_helpers  # noqa: E402

PURE = ['test-identity', 'test-legacy-state', 'test-hang-detector', 'test-child-closure', 'test-cpu-snapshot', 'test-deployment-acceptance',
        'test-health-order', 'test-health-wait', 'test-install-observation', 'test-logged-transition',
        'test-package-cleanup', 'test-pnp-idle', 'test-readiness-health', 'test-readiness', 'test-registered-package',
        'test-setup-log', 'test-verify-cpu', 'test-parameters']
WITH_OUT = ['test-registration', 'test-release', 'test-stage', 'test-transition-policy']
WITH_TOOL = ['test-arm-helper', 'test-supervisor']
# The kit runs on the installed release and needs nothing from the old lab directories C:\BC250\m8 to m14, which go
# away (2026-10-08). The KMD client is the release's, resolved through InstallRoot: a kit file that names a
# client by path has a copy of its own, which can answer about another driver than the one on the GPU.
LEGACY_DIRECTORY = re.compile(r'(?i)C:\\BC250\\m(?:8|9|1[0-4])\\')
CLIENT_BY_PATH = re.compile(r'(?i)[a-z]:\\[^\s"\']*bc250kmd_cli\.exe')
SCANNED = ('.py', '.ps1', '.md', '.json', '.cpp', '.c')
# This file states both rules; every other file of the kit must satisfy them.
SCAN_EXEMPT = ('check-offline.py',)
# The kit's own files: its Python drivers and its README, and everything under these three directories. The
# operator copy holds more beside them (its frozen attempts, its host-test output and its own one-off scripts).
# A frozen attempt is never rewritten: it names what the lab was when it was frozen, and that is its purpose.
SCAN_DIRECTORIES = ('ops', 'template', 'tools')


def kit_files():
    """The kit's own files with a text suffix this gate reads, in one sorted list."""
    found = [path for path in BASE.glob('*.py')] + [BASE / 'README.md']
    for name in SCAN_DIRECTORIES:
        found += [path for path in (BASE / name).rglob('*')
                  if path.is_file() and '__pycache__' not in path.parts]
    return sorted(path for path in found
                  if path.is_file() and path.suffix.lower() in SCANNED and path.name not in SCAN_EXEMPT)


def legacy_paths():
    """Every kit file that names an old lab directory or a KMD client by path, as 'name:line rule' rows."""
    hits = []
    for path in kit_files():
        rel = path.relative_to(BASE).as_posix()
        for number, line in enumerate(path.read_text(encoding='utf-8', errors='replace').splitlines(), 1):
            if LEGACY_DIRECTORY.search(line):
                hits.append(f'{rel}:{number} old lab directory')
            if CLIENT_BY_PATH.search(line):
                hits.append(f'{rel}:{number} KMD client by path')
    return hits


def ps(script, *args, timeout=120):
    return subprocess.run([POWERSHELL, '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(script), *map(str, args)],
                          capture_output=True, text=True, timeout=timeout, env=ps_env())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--quick', action='store_true')
    parser.add_argument('--helper-build', type=Path, help='Test these freshly built freeze outputs as well')
    args = parser.parse_args()
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    out = HOST_TESTS / stamp
    out.mkdir(parents=True, exist_ok=False)
    temp = out / 'tmp'
    temp.mkdir()
    os.environ['TEMP'] = os.environ['TMP'] = str(temp)
    results = []

    def record(name, ok, detail):
        results.append({'check': name, 'pass': ok, 'detail': detail.strip()[-600:]})
        print(('PASS ' if ok else 'FAIL ') + name + (': ' + detail.strip().splitlines()[-1] if detail.strip() else ''))

    for py in sorted(BASE.glob('*.py')):
        try:
            py_compile.compile(str(py), cfile=str(out / (py.stem + '.pyc')), doraise=True)
            record('py_compile ' + py.name, True, '')
        except py_compile.PyCompileError as error:
            record('py_compile ' + py.name, False, str(error))
    r = ps(OPS / 'parse-check.ps1', '-Root', f'{TEMPLATE};{OPS}')
    record('parse-check', r.returncode == 0, r.stdout + r.stderr)
    hits = legacy_paths()
    record('legacy lab paths', not hits, '\n'.join(hits[:10]) if hits else 'no kit file names C:\\BC250\\m8..m14 '
           'or a KMD client by path')

    # Two independent fresh builds prove deterministic bytes, then source/output tampering must be refused.
    r = subprocess.run([sys.executable, str(BASE / 'tools/test_helpers.py'), '--out', str(out / 'helpers')],
                       capture_output=True, text=True, timeout=300)
    (out / 'helper-build.log').write_text(r.stdout + r.stderr, encoding='utf-8')
    record('source helper builds', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    if r.returncode:
        raise SystemExit('Helper build refused; see ' + str(out / 'helper-build.log'))

    transition = TEMPLATE / 'kmd-transition'
    kmd168 = TEMPLATE / 'kmd168-transition'
    built = out / 'helpers/first'
    if args.helper_build:
        measured = json.loads((built / 'build-manifest.json').read_text(encoding='utf-8'))
        candidate = json.loads((args.helper_build / 'build-manifest.json').read_text(encoding='utf-8'))
        build_helpers.verify(args.helper_build, candidate)
        if candidate['files'] != measured['files'] or candidate['source_files'] != measured['source_files']:
            raise SystemExit('Freeze helper build differs from deterministic source builds')
        built = args.helper_build
        record('freeze helper binding', True, 'exact freeze outputs match both fresh builds and receive the host tests')
    r = ps(transition / 'test-select-driver-args.ps1', '-Exe', built / 'select-driver.exe')
    record('select-driver invalid arguments', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    for name in PURE:
        r = ps(transition / (name + '.ps1'))
        record(name, r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    for name in WITH_OUT:
        r = ps(transition / (name + '.ps1'), '-Out', out / name)
        record(name, r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    r = ps(BASE / 'tools/test-identity-revisions.ps1', '-Out', out / 'identity-revisions')
    record('identity revisions', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    # The desktop pins freeze derives from lab-baseline.json (CPU desktop, or the router desktop's CPU route).
    r = subprocess.run([sys.executable, str(BASE / 'tools/test_desktop_pins.py')], capture_output=True, text=True, timeout=120)
    record('desktop pins', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    # The package identity (R, B) from DriverVer 0.7.R.B, the release rule, labels and the freeze refusals.
    r = subprocess.run([sys.executable, str(BASE / 'tools/test_versions.py')], capture_output=True, text=True, timeout=300)
    record('versions', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    r = ps(kmd168 / 'test-deadline.ps1')
    record('kmd168 test-deadline', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    if not args.quick:
        tool = built / 'bounded-child.exe'
        for name in WITH_TOOL:
            r = ps(transition / (name + '.ps1'), '-Tool', tool, '-Out', out / name)
            record(name, r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
        r = ps(kmd168 / 'test-bounded-child.ps1', '-Exe', tool, '-Out', out / 'test-bounded-child')
        record('kmd168 test-bounded-child', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
        r = ps(kmd168 / 'test-receipt-pipe.ps1', '-Fixture', built / 'receipt-pipe-fixture.exe',
               '-Out', out / 'test-receipt-pipe')
        record('kmd168 test-receipt-pipe', r.returncode == 0 and 'PASS' in r.stdout, r.stdout + r.stderr)
    failed = [x['check'] for x in results if not x['pass']]
    summary = {'utc': stamp, 'quick': args.quick, 'checks': len(results), 'failed': failed, 'results': results,
               'tested_helper_build': str(built),
               'tested_helper_files': json.loads((built / 'build-manifest.json').read_text(encoding='utf-8'))['files']}
    (out / 'summary.json').write_text(json.dumps(summary, indent=1) + '\n', encoding='utf-8')
    print(f'{len(results) - len(failed)}/{len(results)} passed; summary {out / "summary.json"}')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
