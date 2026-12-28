# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of d3d12_unreached.py with small object files, maps and Git checkouts that the test writes.

test_kmd_unreached.py tests the parts that both gates share."""
import contextlib
import io
import json
import pathlib
import subprocess
import tempfile
import unittest

import d3d12_unreached as gate
import unreached
from test_kmd_unreached import EXTERNAL, STATIC, object_file

ENTRY, CONTROL = 'OpenAdapter12', gate.GATE.control
DEAD = [('??0ReleaseQueue@native12@@QEAA@H@Z', EXTERNAL), ('?stuck@ReleaseQueue@native12@@QEBA_NXZ', EXTERNAL),
        ('?find@native12@@YAPEAURecord@1@H@Z', EXTERNAL), ('?helper@?A0x8417fefe@native12@@YAXXZ', STATIC)]
COMPILER = [('??$each@H@native12@@YAXH@Z', EXTERNAL), ('??_GReleaseQueue@native12@@QEAAPEAXI@Z', EXTERNAL)]
HEADER = [('?from_header@native12@@YAXXZ', EXTERNAL)]


class D3d12Unreached(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.repo = pathlib.Path(temp.name).resolve()
        self.out, self.baseline = self.repo / 'out', self.repo / 'baseline.txt'

    def write(self, path, text):
        path = self.repo / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')
        return path

    def builds(self, linked=(ENTRY,), bigobj=False, control_file='out/unreached_control.cpp'):
        """Both builds of one source file and the control file. The map has only the functions of linked."""
        files = self.write('shell.cpp', ''), self.write('out/unreached_control.cpp', 'void unreached_control() {}\n')
        self.write('out/sources.txt', '\n'.join(map(str, files)) + '\n')
        rows = ''.join(f' 0001:{i * 16:08x}       {name} {0x140001000 + i * 16:016x} f   shell.obj\n'
                       for i, name in enumerate(linked))
        source = files[0]
        functions = [(*f, source) for f in [(ENTRY, EXTERNAL), *DEAD, *COMPILER]] + [
            (*f, self.repo / 'shell.h') for f in HEADER] + [('?catch$1@?0??find@native12@@Z@4HA', STATIC, None)]
        for flavour in unreached.FLAVOURS:
            self.write(f'out/{flavour}/shell.map', rows + '\n Static symbols\n\n')
            objects = self.out / flavour / 'obj'
            objects.mkdir(exist_ok=True)
            (objects / 'shell.obj').write_bytes(object_file(functions, bigobj=bigobj))
            (objects / 'unreached_control.obj').write_bytes(object_file(
                [(CONTROL, EXTERNAL, self.repo / control_file)]))

    def run_gate(self, *options):
        text = io.StringIO()
        with contextlib.redirect_stdout(text):
            code = gate.main(['--repo', str(self.repo), '--out', str(self.out), '--baseline', str(self.baseline),
                              *options])
        return code, text.getvalue()

    def test_names(self):
        for symbol, expected in {
                'OpenAdapter12': 'OpenAdapter12',
                '?stuck@ReleaseQueue@engine_ddi@@QEBA_NXZ': 'engine_ddi::ReleaseQueue::stuck',
                '??0Device@@QEAA@XZ': 'Device::Device',
                '??1Device@native12@@QEAA@XZ': 'native12::Device::~Device',
                '?local@?A0x1234ABCD@native12@@YAXXZ': 'native12::local',
                '?local@?A0x8417fefe@@YAXXZ': 'local', '?catch$1@?0??local@@Z@4HA': None,
                '??$each@H@native12@@YAXH@Z': None, '??_GDevice@@QEAAPEAXI@Z': None, '??4Device@@QEAAXXZ': None,
        }.items():
            self.assertEqual(gate.names(symbol), expected, symbol)

    def test_each_kind_of_function_that_the_source_defines_is_found(self):
        for bigobj in (False, True):
            self.builds(bigobj=bigobj)
            code, text = self.run_gate('--no-build')
            self.assertEqual(code, 1)
            for name in ('ReleaseQueue::ReleaseQueue', 'ReleaseQueue::stuck', 'find', 'helper'):
                self.assertIn(f'FAIL: shell.cpp: nothing in the D3D12 shell reaches native12::{name}.', text)
            self.assertIn('4 unreached function(s), 4 new, 0 note(s), 4 from headers not judged', text)
            self.assertNotIn('unreached_control', text)

    def test_a_linker_that_drops_nothing_is_not_a_pass(self):
        everything = [ENTRY, CONTROL, *(name for name, _ in DEAD + COMPILER + HEADER)]
        for options in ({'linked': everything}, {'control_file': 'control.h'}):
            self.builds(**options)
            code, text = self.run_gate('--no-build')
            self.assertEqual(code, 1)
            self.assertIn('the linker did not drop the control function', text)

    def test_the_source_list_comes_from_the_recipes(self):
        repo = pathlib.Path(gate.__file__).resolve().parents[2]
        found = {f.relative_to(repo).as_posix() for f in gate.shell_sources(repo)}
        self.assertLessEqual({'driver/umd/d3d12/adapter.cpp', 'driver/umd/d3d12/hosted-dispatch.cpp',
                              'driver/umd/d3d12/engine-ddi/resources.cpp'}, found)
        self.assertFalse([f for f in found if 'test' in f])
        dll = '& cl.exe @flags /Fe:amdgpu_wddm_d3d12.dll "$repo\\a.cpp" "$repo\\b.cpp"\n'
        for shell, engine, expected in (
                (dll, "$libSources = @('c.cpp')", None), (dll, "$libSources = @('absent.cpp')", 'absent'),
                (dll, '$other = 1', 'does not list'), ('', "$libSources = @('c.cpp')", 'does not list'),
                (dll, "$libSources = @('A.cpp')", 'two have one name')):
            self.write(gate.SHELL, shell)
            self.write(gate.ENGINE, engine)
            for name in ('a.cpp', 'b.cpp', gate.ENGINE_SOURCES + '/a.cpp', gate.ENGINE_SOURCES + '/c.cpp'):
                self.write(name, '')
            if expected:
                with self.assertRaisesRegex(unreached.GateError, expected):
                    gate.shell_sources(self.repo)
            else:
                self.assertEqual([f.name for f in gate.shell_sources(self.repo)], ['a.cpp', 'b.cpp', 'c.cpp'])

    def checkout(self, name, files):
        """A Git checkout with two commits. It returns the first, and the second changes each file."""
        for path, text in files.items():
            self.write(f'{name}/{path}', text)
        git = lambda *a: subprocess.run(['git', '-C', str(self.repo / name), '-c', 'user.name=t', '-c', 'user.email=t@t',
                                         *a], check=True, capture_output=True, text=True).stdout.strip()
        git('init', '-q')
        git('add', '.')
        git('commit', '-q', '-m', 'one')
        for path in files:
            self.write(f'{name}/{path}', 'changed later')
        git('commit', '-q', '-a', '-m', 'two')
        return git('rev-parse', 'HEAD~')

    def test_a_build_uses_the_pinned_headers_and_a_failed_build_fails(self):
        engine, mesa = self.checkout('engine', {'include/e.h': 'engine'}), self.checkout('mesa', {'src/util/m.h': 'mesa'})
        self.checkout('other', {'x.h': ''})
        # The engine pin names its checkouts in order, as release-sources.json does: the first place is not in this
        # workspace, so the header and the Vulkan headers both come from the second.
        self.write('engine/vk/v.h', 'vulkan')
        self.write(gate.ENGINE_SOURCES + '/engine-abi.json', json.dumps(
            {'source_checkouts': ['absent-engine', 'engine'], 'commit': engine, 'header_path': 'include/e.h',
             'vulkan_headers_path': 'vk'}))
        release = {'repositories': {'mesa': {'checkouts': ['absent', 'other', 'mesa']}}, 'files': [
            {'path': 'payload/d3d12/amdgpu_wddm_d3d12.dll',
             'built_from': {'inputs': {'mesa': {'repo': 'mesa', 'commit': mesa, 'paths': ['src/util/m.h']}}}}]}
        self.write('tools/release/release-sources.json', json.dumps(release))
        self.write(gate.SHELL, '/Fe:amdgpu_wddm_d3d12.dll "$repo\\shell.cpp"\n')
        self.write(gate.ENGINE, '$libSources = @()\n')
        self.builds()
        self.baseline.write_text('\n'.join(f'shell.cpp\tnative12::{n}' for n in (
            'ReleaseQueue::ReleaseQueue', 'ReleaseQueue::stuck', 'find', 'helper')) + '\n', encoding='utf-8')
        script = 'tools/quality/d3d12-unreached-build.ps1'
        options = ('--root', str(self.repo), '--jobs', '3')
        self.write(script, 'param($Root,$Out,$Jobs)\n"$Root|$Jobs" | Set-Content "$Out/seen.txt"\n')
        self.assertEqual(self.run_gate(*options), (0, 'd3d12-unreached: PASS, 4 unreached function(s), 0 new, 0 note(s), '
                                                      '4 from headers not judged\n'))
        self.assertEqual((self.out / 'seen.txt').read_text().strip(), f'{self.repo}|3')
        self.assertEqual((self.out / 'headers/engine/e.h').read_text(), 'engine')
        self.assertEqual((self.out / 'headers/mesa/src/util/m.h').read_text(), 'mesa')
        self.assertEqual((self.out / 'sources.txt').read_text().splitlines(),
                         [str(self.repo / 'shell.cpp'), str(self.out / 'unreached_control.cpp')])
        self.write(script, 'Write-Host "broken here"; exit 3\n')
        code, text = self.run_gate(*options)
        self.assertEqual(code, 1)
        self.assertIn('broken here', text)
        self.assertIn('the build failed', text)
        release['repositories']['mesa']['checkouts'].pop()
        self.write('tools/release/release-sources.json', json.dumps(release))
        for given, expected in ((options, 'no checkout of'), ((), '--root is necessary')):
            code, text = self.run_gate(*given)
            self.assertEqual(code, 1)
            self.assertIn(expected, text)


if __name__ == '__main__':
    unittest.main()
