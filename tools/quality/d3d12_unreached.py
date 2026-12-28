# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Ratchet for the functions of the D3D12 shell that nothing in the shell reaches from OpenAdapter12.

unreached.py says how the gate finds them, and d3d12-unreached-build.ps1 makes the two builds. The names in a finding
have their namespace and class, but not their parameters, so two overloads are one name. The gate does not judge
templates, operators and the functions that the compiler makes.

d3d12_unreached_baseline.txt holds the accepted functions. docs/testing/kmd-static-checks.md says how to read a finding.
"""
import json
import pathlib
import re
import subprocess
import sys

from unreached import Gate, GateError

SHELL, ENGINE = 'tools/build/build-umd-d3d12.ps1', 'tools/build/build-engine-ddi.ps1'
ENGINE_SOURCES = 'driver/umd/d3d12/engine-ddi'
# ?name@Class@space@@..., with ?0 for a constructor and ?1 for a destructor, and ?A0x... for a space without a name.
SYMBOL = re.compile(r'\?(\?[01])?(\w+)@((?:(?:\?A0x[0-9A-Fa-f]+|\w+)@)*)@')


def names(symbol):
    """The name with its scope, such as engine_ddi::ReleaseQueue::stuck, or None for a function that is not judged."""
    if not symbol.startswith('?'):
        return symbol
    m = SYMBOL.match(symbol)
    if not m:
        return None
    special, name, scope = m.groups()
    parts = [s for s in reversed(scope.split('@')) if s and not s.startswith('?')] + [name]
    if special:
        parts.append('~' * (special == '?1') + name)
    return '::'.join(parts)


def shell_sources(repo):
    """The source files of the DLL, as its two recipes list them. A new file in a recipe is in the gate too."""
    dll = [line for line in (repo / SHELL).read_text(encoding='utf-8').splitlines()
           if '/Fe:amdgpu_wddm_d3d12.dll ' in line]
    engine = re.findall(r'\$libSources = @\((.*?)\)', (repo / ENGINE).read_text(encoding='utf-8'), re.S)
    if len(dll) != 1 or len(engine) != 1:
        raise GateError(f'{SHELL} or {ENGINE} does not list the source files as this gate reads them')
    files = [repo / f.replace('\\', '/') for f in re.findall(r'"\$repo\\([^"]+\.cpp)"', dll[0])]
    files += [repo / ENGINE_SOURCES / f.replace('\\', '/') for f in re.findall(r"'([^']+\.cpp)'", engine[0])]
    absent = [str(f) for f in files if not f.is_file()]
    if absent or len({f.stem.lower() for f in files}) != len(files):
        raise GateError(f'a source file is absent, or two have one name: {absent}')
    return files


def pinned_headers(repo, root, out):
    """Writes the headers of the engine and of Mesa from Git, at the commits that this repository names."""
    pin = json.loads((repo / ENGINE_SOURCES / 'engine-abi.json').read_text(encoding='utf-8'))
    release = json.loads((repo / 'tools/release/release-sources.json').read_text(encoding='utf-8'))
    mesa = next(f['built_from']['inputs']['mesa'] for f in release['files']
                if f['path'] == 'payload/d3d12/amdgpu_wddm_d3d12.dll')
    rows = [(pin['source_checkouts'], pin['commit'], pin['header_path'], out / 'engine')]
    rows += [(release['repositories'][mesa['repo']]['checkouts'], mesa['commit'], path,
              out / 'mesa' / pathlib.PurePosixPath(path).parent) for path in mesa['paths']]
    for checkouts, commit, path, target in rows:
        for checkout in checkouts:
            git = subprocess.run(['git', '-C', str(root / checkout), 'show', f'{commit}:{path}'], capture_output=True)
            if git.returncode == 0:
                target.mkdir(parents=True, exist_ok=True)
                (target / pathlib.PurePosixPath(path).name).write_bytes(git.stdout)
                break
        else:
            raise GateError(f'no checkout of {checkouts} has {path} at {commit}')
    # engine-abi.json names the checkouts of the engine fork in order; the Vulkan headers come from the first one
    # this workspace holds.
    vulkan = [root / c / pin['vulkan_headers_path'] for c in pin['source_checkouts']]
    here = [p for p in vulkan if p.is_dir()]
    if not here:
        raise GateError(f'no checkout of the engine fork holds {pin["vulkan_headers_path"]}: '
                        f'{", ".join(str(p) for p in vulkan)}')
    return [out / 'engine', out / 'mesa/src', out / 'mesa/src/util', here[0]]


def build(a):
    if not a.root:
        raise GateError('--root is necessary for a build')
    root = a.root.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    includes = pinned_headers(a.repo, root, a.out / 'headers')
    control = a.out / 'unreached_control.cpp'
    control.write_text('void unreached_control() {}\n', encoding='utf-8')
    (a.out / 'sources.txt').write_text('\n'.join(map(str, [*shell_sources(a.repo), control])) + '\n', encoding='utf-8')
    (a.out / 'includes.txt').write_text('\n'.join(map(str, includes)) + '\n', encoding='utf-8')
    log = a.out / 'build.log'
    with log.open('wb') as f:
        code = subprocess.run(['pwsh', '-NoProfile', '-File', str(a.repo / 'tools/quality/d3d12-unreached-build.ps1'),
                               '-Root', str(root), '-Out', str(a.out), '-Jobs', str(a.jobs)],
                              cwd=a.repo, stdout=f, stderr=subprocess.STDOUT).returncode
    if code:
        print('\n'.join(log.read_text(encoding='utf-8', errors='replace').splitlines()[-15:]))
        raise GateError(f'the build failed ({log})')


def built_sources(directory):
    """The list that both builds used."""
    files = [pathlib.Path(f) for f in (directory.parent / 'sources.txt').read_text(encoding='utf-8').split('\n') if f]
    if not files:
        raise GateError(f'{directory.parent}: no source file')
    return files


GATE = Gate(name='d3d12-unreached', image='D3D12 shell', map='shell.map', entry='OpenAdapter12', names=names,
            sources=built_sources, build=build, control='?unreached_control@@YAXXZ',
            baseline=pathlib.Path(__file__).resolve().with_name('d3d12_unreached_baseline.txt'))


def main(argv=None):
    def options(parser):
        parser.add_argument('--root', type=pathlib.Path, help='the workspace with the checkouts and toolchains')
        parser.add_argument('--jobs', type=int, default=8, help='the number of compilers at the same time')
    return GATE.main(argv, __doc__, options)


if __name__ == '__main__':
    sys.exit(main())
