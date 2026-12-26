# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Ratchet for the functions of the kernel-mode driver that nothing in the driver reaches.

The gate builds the driver two times, as release and as lab, without inlining (/Ob0) and without folding
(/OPT:NOICF). The linker then drops each function that no code reaches from DriverEntry. A function that an object
file defines and that the map of the linked driver does not have is unreached. Only a function that both flavours drop
counts. A caller in a test does not count, because no test is linked here.

The gate judges a function only when the .c file of its object defines it. It counts the other functions, which come
from headers and .inc files (display tables, Linux DML, WDK), and does not judge them. A static inline function that nothing calls is not in an
object at all, so this gate cannot see it.

kmd_unreached_baseline.txt holds the accepted functions. docs/testing/kmd-static-checks.md says how to read a finding.
"""
import argparse
import json
import os
import pathlib
import re
import struct
import subprocess
import sys

FLAVOURS = ('release', 'lab')
AMD64 = 0x8664
FUNCTION, STATIC = 0x20, 3
# The linker marks a function with f, and a function that is inline also with i. Data has no f.
MAP_FUNCTION = re.compile(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+[0-9a-f]{16}\s+f\s+(?:i\s+)?(\S+)\s*$')
NOT_CODE = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|^[ \t]*#(?:\\\n|[^\n])*', re.S | re.M)


class GateError(Exception):
    """The builds cannot be judged. This is never a pass."""


def object_functions(path):
    """The functions that an object file defines: (name, is static)."""
    data = path.read_bytes()
    machine, _, _, table, count, _, _ = struct.unpack_from('<HHIIIHH', data)
    if machine != AMD64:
        raise GateError(f'{path}: not a plain x64 object file (machine 0x{machine:04x})')
    strings, found, i = table + count * 18, [], 0
    while i < count:
        at = table + i * 18
        raw = data[at:at + 8]
        if raw[:4] == b'\0\0\0\0':
            start = strings + struct.unpack('<I', raw[4:])[0]
            raw = data[start:data.index(b'\0', start)]
        section, kind, storage, extra = struct.unpack_from('<hHBB', data, at + 12)
        if kind == FUNCTION and section > 0:
            found.append((raw.rstrip(b'\0').decode('utf-8'), storage == STATIC))
        i += 1 + extra
    return found


def linked_functions(path):
    """The functions of a linker map: (names of the public ones, pairs (name, object file) of the static ones)."""
    publics, _, statics = path.read_text(encoding='utf-8', errors='replace').partition('\n Static symbols')
    read = lambda text: [m.groups() for m in map(MAP_FUNCTION.match, text.splitlines()) if m]
    return {name for name, _ in read(publics)}, {(name, obj.lower()) for name, obj in read(statics)}


def definitions(text):
    """The names that a C source defines as functions: name(...) and then {. Keywords such as while are in it too."""
    text, found = NOT_CODE.sub(' ', text), set()
    for m in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', text):
        depth, at = 1, m.end()
        while depth and at < len(text):
            depth += {'(': 1, ')': -1}.get(text[at], 0)
            at += 1
        if text[at:at + 80].lstrip().startswith('{'):
            found.add(m.group(1))
    return found


def unreached(build):
    """The functions that the linker dropped from one build: {(source file, name)}."""
    commands = build / 'compile_commands.json'
    try:
        sources = [pathlib.Path(c['file']) for c in json.loads(commands.read_text(encoding='utf-8-sig'))]
    except (ValueError, KeyError, TypeError) as e:
        raise GateError(f'{commands}: not a compile database ({e})') from e
    if not sources:
        raise GateError(f'{commands}: no source file')
    publics, statics = linked_functions(build / 'bc250kmd.map')
    if 'DriverEntry' not in publics:
        raise GateError(f'{build}: the map does not have DriverEntry')
    dropped = set()
    for source in sources:
        obj = build / 'obj' / (source.stem + '.obj')
        if not obj.is_file():
            raise GateError(f'{build}: no object file for {source.name}')
        try:
            functions = object_functions(obj)
        except (struct.error, ValueError) as e:
            raise GateError(f'{obj}: not a complete object file ({e})') from e
        for name, static in functions:
            # Two files can each have a static function with one name, so a static needs its own object in the map.
            if (name, obj.name.lower()) not in statics if static else name not in publics:
                dropped.add((source, name))
    return dropped


def findings(builds, repo):
    """(functions to judge as (file, name), number of functions from headers)."""
    release, lab = (unreached(builds / f) for f in FLAVOURS)
    defined, judged, headers = {}, set(), 0
    for source, name in release & lab:
        if source not in defined:
            defined[source] = definitions(source.read_text(encoding='utf-8'))
        if name in defined[source]:
            judged.add((source.resolve().relative_to(repo).as_posix(), name))
        else:
            headers += 1
    return judged, headers


def build(repo, kits, out):
    """Builds both flavours at the same time. MSVC adds _CL_ and _LINK_ to the end of its command lines."""
    env = dict(os.environ, _CL_='/Ob0', _LINK_='/OPT:NOICF')
    running = []
    for flavour in FLAVOURS:
        target = out / flavour
        target.mkdir(parents=True, exist_ok=True)
        log = target / 'build.log'
        with log.open('wb') as f:
            running.append((flavour, log, subprocess.Popen(
                ['pwsh', '-NoProfile', '-File', str(repo / 'driver/kmd/build.ps1'), '-Kits', str(kits), '-Out',
                 str(target), '-Flavour', flavour, '-CompileOnly'], cwd=repo, env=env, stdout=f,
                stderr=subprocess.STDOUT)))
    failed = [(flavour, log) for flavour, log, p in running if p.wait()]
    for flavour, log in failed:
        print('\n'.join(log.read_text(encoding='utf-8', errors='replace').splitlines()[-15:]))
    if failed:
        raise GateError('the build failed: ' + ', '.join(f'{flavour} ({log})' for flavour, log in failed))


def load(path):
    """The baseline: (head lines, {(file, name): reason})."""
    head, rows = [], {}
    for line in path.read_text(encoding='utf-8').splitlines() if path.is_file() else []:
        if line.startswith('#') or not line.strip():
            head.append(line)
            continue
        parts = line.split('\t')
        if len(parts) not in (2, 3):
            raise GateError(f'{path}: a line is not <file><tab><function>[<tab><reason>]: {line}')
        rows[(parts[0], parts[1])] = parts[2] if len(parts) == 3 else ''
    return head, rows


def save(path, head, rows):
    lines = ['\t'.join(filter(None, (*key, rows[key]))) for key in sorted(rows)]
    path.write_text('\n'.join(head + lines) + '\n', encoding='utf-8', newline='\n')


def main(argv=None):
    here = pathlib.Path(__file__).resolve()
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--repo', type=pathlib.Path, default=here.parents[2])
    p.add_argument('--kits', type=pathlib.Path, help='the WDK and SDK packages, for the two builds')
    p.add_argument('--out', type=pathlib.Path, required=True, help='the directory of the two builds')
    p.add_argument('--baseline', type=pathlib.Path, default=here.with_name('kmd_unreached_baseline.txt'))
    p.add_argument('--no-build', action='store_true', help='judge the builds that are in --out already')
    p.add_argument('--accept', action='store_true', help='add the new functions to the baseline')
    p.add_argument('--prune', action='store_true', help='remove the baseline lines that the code does not need any more')
    a = p.parse_args(argv)
    repo, out = a.repo.resolve(), a.out.resolve()
    try:
        head, accepted = load(a.baseline)
        if not a.no_build:
            if not a.kits:
                p.error('--kits is necessary for a build')
            build(repo, a.kits.resolve(), out)
        found, headers = findings(out, repo)
    except (GateError, OSError) as e:
        print(f'kmd-unreached: FAIL, {e}')
        return 1
    new, gone = sorted(found - accepted.keys()), sorted(accepted.keys() - found)
    if a.accept or a.prune:
        rows = {k: v for k, v in accepted.items() if k in found or not a.prune}
        rows.update({k: '' for k in new if a.accept})
        save(a.baseline, head, rows)
        print(f'kmd-unreached: {len(rows)} line(s) in {a.baseline}, {len(accepted)} before')
        return 0
    for file, name in gone:
        print(f'note: {file}: {name} is reached now, or is gone. Remove its baseline line (--prune).')
    for file, name in new:
        print(f'FAIL: {file}: nothing in the driver reaches {name}. Remove it, or call it.')
    print(f'kmd-unreached: {"FAIL" if new else "PASS"}, {len(found)} unreached function(s), {len(new)} new, '
          f'{len(gone)} note(s), {headers} from headers not judged')
    return 1 if new else 0


if __name__ == '__main__':
    sys.exit(main())
