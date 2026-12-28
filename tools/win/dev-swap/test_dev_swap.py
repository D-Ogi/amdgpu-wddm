# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Host tests of dev_swap.py and its lab script, on a fake lab directory tree. No lab, no ssh, no DriverStore.

The fake transport runs lab\\dev-swap-lab.ps1 in Windows PowerShell 5.1 on this PC with -FakeRoot: the package,
the guard files and the held files come from a directory tree built here, so the same lab code runs that the lab
runs, without takeown and icacls. The PE images are real (packagecheck's test builder with exports, stamped with a
version resource), so the catalog image digest of the lab script is compared with image_identity on real input.

    python -B -m unittest discover -s tools/win/dev-swap -p "test_*.py"
"""
import contextlib
import ctypes
import hashlib
import importlib.util
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
PS51 = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32' / 'WindowsPowerShell' / 'v1.0' / 'powershell.exe'
sys.path.insert(0, str(HERE))


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


dev_swap = _load('dev_swap', HERE / 'dev_swap.py')
pebuild = _load('test_packagecheck', REPO / 'tools' / 'packagecheck' / 'test_packagecheck.py')
vsbuild = _load('test_versionstamp', REPO / 'tools' / 'build' / 'test_versionstamp.py')
import versionstamp  # noqa: E402  (on the path through dev_swap)
from image_identity import image_digest  # noqa: E402

PACKAGE = 'bc250kmd.inf_amd64_0123456789abcdef'
OTHER = 'bc250kmd.inf_amd64_fedcba9876543210'
FAMILY = 'bc250kmd_phoenix.inf_amd64_0011223344556677'
CAPS = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13)


def scratch_root() -> Path:
    base = Path(os.environ.get('BC250_TEST_TMP') or REPO / 'tools' / 'test-tmp')
    base.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix='dev-swap-', dir=base))


def make_image(path: Path, role, tag: str, original=None):
    """A real DLL of the role's architecture: a distinct .text, an export directory with the role's export at RVA
    0x2000 and, unless original is False, a version resource with that OriginalFilename. The images come from the
    version-stamp tests (tools/build) and the export table from the packagecheck tests."""
    plus = role.arch == 'x64'
    text = (b'\xc3' + tag.encode('ascii')).ljust(32, b'\0')
    edata = pebuild.export_blob(0x2000, list(role.exports[:1]) or ['Nothing'], role.original)
    leaves = None
    if original is not False:
        leaves = [(versionstamp.RT_VERSION, 1, 0x409, 0, versionstamp.version_resource(
            (1, 0, 0, 0), (1, 0, 0, 0), [('OriginalFilename', original or role.original)], 2))]
    data = bytearray(vsbuild.make_pe(plus=plus, sections=((b'.text', text, 0x60000020), (b'.edata', edata, 0x40000040)),
                                     leaves=leaves))
    dirs = 0x98 + (0xF0 if plus else 0xE0) - 16 * 8
    struct.pack_into('<II', data, dirs, 0x2000, len(edata))
    path.write_bytes(bytes(data))
    return path


def record(engine: str, icd: str, version=3) -> bytes:
    return struct.pack('<17I32s32s', 0x4334314D, version, 132, 0, *CAPS, bytes.fromhex(engine), bytes.fromhex(icd))


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


class FakeLab:
    """The transport of dev_swap.main: the lab script in PowerShell 5.1 with -FakeRoot, and a local copy."""

    def __init__(self, root: Path):
        self.root = root
        self.calls = []
        # A 64-bit process gets its ProgramFiles from this variable.
        self.env = {'PROGRAMW6432': str(root / 'programs')}
        self.wmi = True

    def run(self, args, timeout):
        self.calls.append(args[1])
        # A PSModulePath inherited from PowerShell 7 hides the 5.1 modules; the lab session has its own.
        env = {k: v for k, v in os.environ.items() if k.upper() not in ('PSMODULEPATH', *self.env)}
        script, args = str(dev_swap.LAB_SCRIPT), [*args, '-FakeRoot', str(self.root)]
        if not self.wmi:
            # A function comes before the cmdlet of the same name: each query fails as with a broken WMI repository.
            words = ' '.join(a if a.startswith('-') else f"'{a}'" for a in args)
            script, args = str(self.root / 'no-wmi.ps1'), []
            Path(script).write_text('function Get-CimInstance { throw "Invalid class (0x80041010)" }\n'
                                    f"& '{dev_swap.LAB_SCRIPT}' {words}\nexit $LASTEXITCODE\n", encoding='utf-8')
        done = subprocess.run(env={**env, **self.env}, args=[str(PS51), '-NoProfile', '-NonInteractive', '-ExecutionPolicy',
                              'Bypass', '-File', script, *args], capture_output=True, text=True, timeout=timeout)
        return done.returncode, done.stdout, done.stderr

    def push(self, paths, remote_dir):
        Path(remote_dir).mkdir(parents=True, exist_ok=True)
        for p in paths:
            shutil.copyfile(p, Path(remote_dir) / Path(p).name)


@unittest.skipUnless(os.name == 'nt' and PS51.is_file(), 'the lab script runs in Windows PowerShell 5.1')
class DevSwapTests(unittest.TestCase):
    def setUp(self):
        self.root = scratch_root()
        self.addCleanup(shutil.rmtree, self.root, True)
        self.mutex = f'Local\\dev-swap-test-{self.root.name}'
        self.table = dev_swap.role_table()
        self.by_key = {r.key: r for r in self.table}
        self.base = self.root / 'labbase'
        self.src = self.root / 'src'
        self.src.mkdir()
        self.pkg = self.make_package(PACKAGE, 'base')
        self.facts(PACKAGE)
        self.lab = FakeLab(self.root)
        self.installed = {k: sha(p) for k, p in self.paths(self.pkg).items()}

    # ---- the fake tree ----
    def make_package(self, name, tag, arches=('x64', 'x86')):
        pkg = self.root / 'repo' / name
        for r in (r for r in self.table if r.arch in arches):
            sub = pkg / ('wow64' if r.arch == 'x86' else '') / r.role.split('-')[0].replace('dxvk', 'd3d11').replace('vkd3d', 'd3d12')
            sub.mkdir(parents=True, exist_ok=True)
            if r.pe:
                make_image(sub / r.name, r, f'{tag}-{r.key}')
        for arch in arches:
            rec = self.by_key[f'{arch}:d3d11-record']
            eng = next(pkg.rglob(self.by_key[f'{arch}:dxvk'].name))
            icd = next(pkg.rglob(self.by_key[f'{arch}:d3d11-icd'].name))
            (eng.parent / rec.name).write_bytes(record(image_digest(eng), image_digest(icd)))
        (pkg / 'bc250kmd.sys').write_bytes(b'kmd')
        return pkg

    def facts(self, package, guard='', held=(), trip=None, client=''):
        (self.root / 'facts.json').write_text(json.dumps({
            'repo': str(self.root / 'repo'),
            'imagePath': f'\\SystemRoot\\System32\\DriverStore\\FileRepository\\{package}\\bc250kmd.sys',
            'adapters': [{'service': 'bc250kmd', 'inf': 'oem7.inf'}],
            'infFiles': {'oem7.inf': {'packages': [package], 'active': package}},
            'guard': guard, 'client': client, 'mutex': self.mutex, 'held': list(held)}), encoding='utf-8')
        gdir = self.root / 'guard'
        gdir.mkdir(exist_ok=True)
        if trip:
            (gdir / 'trip.json').write_text(json.dumps({'reason': trip}), encoding='utf-8')
        elif (gdir / 'trip.json').exists():
            (gdir / 'trip.json').unlink()

    # A live process from a directory that the configuration of the guard names, or from the directory of the installed
    # client on a computer without the guard.
    @contextlib.contextmanager
    def client_job(self, installed=False):
        client = self.root / ('programs/Windows Kits/10/Hardware Lab Kit/Client' if installed else 'client')
        client.mkdir(parents=True, exist_ok=True)
        if not installed:
            (self.root / 'guard' / 'config.json').write_text(json.dumps({
                'services': [{'name': 'HLKSvc'}], 'processRoots': [str(client).upper()]}), encoding='utf-8')
        image = shutil.copyfile(Path(os.environ['SystemRoot']) / 'System32' / 'PING.EXE', client / 'te.exe')
        job = subprocess.Popen([str(image), '-n', '90', '127.0.0.1'], stdout=subprocess.DEVNULL)
        try:
            yield job
        finally:
            job.kill()
            job.wait()

    def paths(self, pkg=None):
        pkg = pkg or self.pkg
        return {r.key: p for r in self.table for p in pkg.rglob(r.name)}

    def new(self, key, tag, **kw):
        r = self.by_key[key]
        d = self.src / tag / r.arch
        d.mkdir(parents=True, exist_ok=True)
        return make_image(d / r.original, r, f'{tag}-{key}', **kw)

    def main(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = dev_swap.main([*argv, '--lab-base', str(self.base), '--work', str(self.root / 'work')], lab=self.lab)
        text = out.getvalue()
        self.last = text
        return code, text

    def verdict(self, text):
        return [l for l in text.splitlines() if l.split(' ')[0] in ('PLAN', 'SWAP', 'STATUS', 'RESTORE')][-1]

    def assert_installed(self):
        now = {k: sha(p) for k, p in self.paths().items()}
        self.assertEqual(now, self.installed)

    # ---- the tests ----
    def test_the_role_table_takes_the_driverstore_names(self):
        self.assertEqual(self.by_key['x86:d3d11-icd'].name, 'amdgpu_wddm_radv_d3d1132.dll')
        self.assertEqual(self.by_key['x86:d3d11-record'].name, 'amdgpu_wddm_d3d1132.config')
        self.assertEqual(self.by_key['x64:d3d12-icd'].name, 'amdgpu_wddm_radv_d3d12.dll')
        self.assertEqual(self.by_key['x86:dxvk'].original, 'amdgpu_wddm_dxvk.dll')
        self.assertEqual(len({r.name.lower() for r in self.table}), len(self.table))

    def test_the_lab_script_parses_in_powershell_51(self):
        cmd = ("$e=$null;$t=$null;[void][Management.Automation.Language.Parser]::ParseFile('%s',[ref]$t,[ref]$e);"
               "$e|%%{$_.Extent.StartLineNumber.ToString()+' '+$_.Message};'errors '+$e.Count") % dev_swap.LAB_SCRIPT
        done = subprocess.run([str(PS51), '-NoProfile', '-Command', cmd], capture_output=True, text=True, timeout=120)
        self.assertIn('errors 0', done.stdout, done.stdout + done.stderr)

    def test_status_reads_the_package_and_the_lab_digest_is_the_image_identity(self):
        code, text = self.main('status')
        self.assertEqual(code, 0, text)
        self.assertIn('STATUS PASS every role as installed', text)
        self.assertIn('matches the active engine and ICD', text)
        self.assertNotIn('DOES NOT MATCH', text)
        _, out, _ = self.lab.run(['-Action', 'status', '-RolesB64', dev_swap.roles_b64(self.table), '-Base', str(self.base)], 120)
        facts = json.loads(next(l for l in out.splitlines() if l.startswith('DEVSWAP-JSON '))[13:])
        eng = self.paths()['x86:dxvk']
        self.assertEqual(facts['roles']['x86:dxvk']['digest'], image_digest(eng))
        self.assertEqual(facts['package'], PACKAGE)

    def test_swap_of_the_engine_pair_writes_both_records_and_restore_proves_the_originals(self):
        e64, e86 = self.new('x64:dxvk', 'int5'), self.new('x86:dxvk', 'int5')
        code, text = self.main('swap', '--file', f'x64:dxvk={e64}', '--file', f'x86:dxvk={e86}', '--package', PACKAGE)
        self.assertEqual(code, 0, text)
        self.assertIn('SWAP PASS written 4', text)
        p = self.paths()
        for arch, eng in (('x64', e64), ('x86', e86)):
            self.assertEqual(sha(p[f'{arch}:dxvk']), sha(eng))
            rec = p[f'{arch}:d3d11-record'].read_bytes()
            self.assertEqual(rec[68:100].hex().upper(), image_digest(eng))
            self.assertEqual(rec[100:].hex().upper(), image_digest(p[f'{arch}:d3d11-icd']))
            self.assertEqual(rec[:68], record('00' * 32, '00' * 32)[:68])
        code, text = self.main('status')
        self.assertIn('STATUS PASS 4 roles swapped', text)
        self.assertNotIn('DOES NOT MATCH', text)
        code, text = self.main('restore')
        self.assertEqual(code, 0, text)
        self.assertIn('RESTORE PASS restored 4, proved 4 of 4 by SHA-256, state deleted', text)
        self.assert_installed()
        code, text = self.main('restore')
        self.assertIn('RESTORE PASS nothing is swapped, nothing to restore', text)

    def test_a_second_swap_on_top_is_one_step_and_restore_returns_the_first_originals(self):
        e1 = self.new('x64:dxvk', 'int5')
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e1}')[0], 0, self.last)
        s11, e2 = self.new('x64:d3d11-shell', 'rc1'), self.new('x64:dxvk', 'rc1')
        s12, s12w = self.new('x64:d3d12-shell', 'rc1'), self.new('x86:d3d12-shell', 'rc1')
        code, text = self.main('swap', '--file', f'x64:d3d11={s11}', '--file', f'x64:dxvk={e2}',
                               '--file', f'x64:d3d12={s12}', '--file', f'x86:d3d12={s12w}')
        self.assertEqual(code, 0, text)
        p = self.paths()
        self.assertEqual(p['x64:d3d11-record'].read_bytes()[68:100].hex().upper(), image_digest(e2))
        self.assertEqual(sha(p['x86:d3d12-shell']), sha(s12w))
        state = json.loads((self.base / 'state' / 'state.json').read_text(encoding='utf-8'))
        self.assertEqual(state['roles']['x64:dxvk']['sha256'], self.installed['x64:dxvk'])
        self.assertEqual(sorted(state['roles']), sorted(['x64:dxvk', 'x64:d3d11-record', 'x64:d3d11-shell',
                                                         'x64:d3d12-shell', 'x86:d3d12-shell']))
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_the_icd_alias_swaps_both_icd_lanes_and_repins_the_record(self):
        icd = self.new('x64:d3d11-icd', 'icd')
        code, text = self.main('swap', '--file', f'x64:icd={icd}')
        self.assertEqual(code, 0, text)
        p = self.paths()
        self.assertEqual(sha(p['x64:d3d11-icd']), sha(icd))
        self.assertEqual(sha(p['x64:d3d12-icd']), sha(icd))
        self.assertEqual(p['x64:d3d11-record'].read_bytes()[100:].hex().upper(), image_digest(icd))

    def test_a_held_file_is_renamed_aside(self):
        self.facts(PACKAGE, held=['amdgpu_wddm_dxvk.dll'])
        e = self.new('x64:dxvk', 'held')
        code, text = self.main('swap', '--file', f'x64:dxvk={e}')
        self.assertEqual(code, 0, text)
        self.assertIn('renamed the loaded copy aside', text)
        aside = list(self.paths()['x64:dxvk'].parent.glob('amdgpu_wddm_dxvk.dll.swap-aside-*'))
        self.assertEqual(len(aside), 1)
        self.assertEqual(sha(aside[0]), self.installed['x64:dxvk'])
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_plan_makes_no_lab_call(self):
        e = self.new('x64:dxvk', 'p')
        code, text = self.main('plan', '--file', f'x64:dxvk={e}')
        self.assertEqual(code, 0, text)
        self.assertIn('x64:d3d11-record', text)
        self.assertIn('ABI: neither', text)
        self.assertEqual(self.lab.calls, [])

    # ---- refusals: one line, nothing written ----
    def refused(self, *argv, says):
        code, text = self.main(*argv)
        self.assertEqual(code, 2, text)
        self.assertIn('REFUSED', self.verdict(text))
        self.assertIn(says, self.verdict(text))
        self.assert_installed()

    def test_refusals_of_the_input_files(self):
        e64 = self.new('x64:dxvk', 'a')
        self.refused('plan', '--file', f'x86:dxvk={e64}', says='the file is x64, the role is x86')
        self.refused('swap', '--file', f'x64:vkd3d={e64}', says='wrong role, it exports the entry point of dxvk')
        router = self.new('x64:d3d11-shell', 'r', original='bc250d3d_router.dll')
        self.refused('swap', '--file', f'x64:d3d11={router}', says='its OriginalFilename is bc250d3d_router.dll')
        text = self.src / 'not-a-pe.dll'
        text.write_bytes(b'hello')
        self.refused('swap', '--file', f'x64:dxvk={text}', says='not a PE image')
        self.refused('swap', '--file', f'x64:d3d11-record={e64}', says='never an input')
        self.assertEqual(self.lab.calls, [])

    def test_an_image_without_a_version_resource_is_named_in_the_plan(self):
        e = self.new('x64:dxvk', 'nv', original=False)
        code, text = self.main('plan', '--file', f'x64:dxvk={e}')
        self.assertEqual(code, 0, text)
        self.assertIn('no version resource: identified by its export only', text)

    def test_refusals_of_the_lab_state(self):
        e = self.new('x64:dxvk', 'g')
        self.refused('swap', '--file', f'x64:dxvk={e}', '--package', OTHER, says=f'not the expected {OTHER}')

    def test_a_swap_refuses_while_an_hlk_job_runs_or_can_start(self):
        e = self.new('x64:dxvk', 'o')
        off = dict(guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        for change, says in (
                (dict(guard='Running'), 'guard service is Running'),
                (dict(guard='StartPending', trip=None), 'guard service is StartPending'),
                (dict(client='Running Automatic'), 'client is Running Automatic'),
                (dict(client='Running Disabled'), 'client is Running Disabled'),
                (dict(client='Stopped Automatic'), 'client is Stopped Automatic'),
                (dict(client='Stopped Manual', trip=None), 'client is Stopped Manual'),
                (dict(guard='', client='Running Automatic', trip=None), 'client is Running Automatic'),
                (dict(client='Stopped Automatic', trip='cpu-temperature'), 'client is Stopped Automatic')):
            with self.subTest(change):
                self.facts(PACKAGE, **{**off, **change})
                self.refused('swap', '--file', f'x64:dxvk={e}', says=says)
                code, text = self.main('status')
                self.assertEqual(code, 0, text)
                self.assertRegex(text, f'a swap refuses now: .*{re.escape(says)}')

    def test_a_swap_refuses_while_a_process_of_the_hlk_client_runs(self):
        e = self.new('x64:dxvk', 'p')
        self.facts(PACKAGE, guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        with self.client_job() as job:
            self.refused('swap', '--file', f'x64:dxvk={e}', says=f'an HLK process runs: te {job.pid}')
        code, text = self.main('swap', '--file', f'x64:dxvk={e}')
        self.assertEqual(code, 0, text)

    def test_a_restore_runs_in_each_state_of_the_guard_that_a_restart_can_leave(self):
        off = dict(guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        config = self.root / 'guard' / 'config.json'
        for number, (change, text) in enumerate((
                (dict(guard='Running'), None),
                (dict(client='Stopped Automatic', trip=None), None),
                (dict(guard='Running', client='Running Automatic', trip=None), None),
                (dict(trip='cpu-temperature'), None),
                ({}, '{ "services": ['),
                ({}, '{"stopFile": "x"}'))):
            with self.subTest(change, config=text):
                config.unlink(missing_ok=True)
                self.facts(PACKAGE, **off)
                e = self.new('x64:dxvk', f'r{number}')
                self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
                self.facts(PACKAGE, **{**off, **change})
                if text:
                    config.write_text(text, encoding='utf-8')
                self.assertEqual(self.main('restore')[0], 0, self.last)
                self.assert_installed()

    def test_a_restore_refuses_while_a_process_of_the_hlk_client_runs(self):
        e = self.new('x64:dxvk', 'q')
        self.facts(PACKAGE, guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
        with self.client_job() as job:
            code, text = self.main('restore')
            self.assertEqual(code, 2, text)
            self.assertIn(f'an HLK process runs: te {job.pid}', self.verdict(text))
            self.assertIn('a stop of the HLK campaign guard service ends the client', self.verdict(text))
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_a_process_of_the_installed_client_counts_without_a_guard(self):
        e = self.new('x64:dxvk', 'i')
        with self.client_job(installed=True) as job:
            self.refused('swap', '--file', f'x64:dxvk={e}', says=f'an HLK process runs: te {job.pid}')

    def test_each_action_gives_its_answer_without_the_wmi_repository(self):
        e = self.new('x64:dxvk', 'w')
        self.lab.wmi = False
        with self.client_job() as job:
            self.refused('swap', '--file', f'x64:dxvk={e}', says=f'an HLK process runs: te {job.pid}')
        code, text = self.main('status')
        self.assertEqual(code, 0, text)
        self.assertIn('a swap can run now', text)
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_a_trip_file_that_another_program_holds_stops_no_action(self):
        self.facts(PACKAGE, guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.CreateFileW.restype = ctypes.c_void_p
        kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p,
                                       ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
        # Read access, no sharing, an existing file.
        held = kernel.CreateFileW(str(self.root / 'guard' / 'trip.json'), 0x80000000, 0, None, 3, 0, None)
        self.assertNotEqual(held, ctypes.c_void_p(-1).value)
        try:
            code, text = self.main('status')
            self.assertEqual(code, 0, text)
            self.assertIn('trip unreadable', text)
            e = self.new('x64:dxvk', 't')
            self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
            self.assertEqual(self.main('restore')[0], 0, self.last)
        finally:
            kernel.CloseHandle(held)
        self.assert_installed()

    def test_a_swap_refuses_a_guard_configuration_that_does_not_name_the_client(self):
        e = self.new('x64:dxvk', 'c')
        self.facts(PACKAGE, guard='Stopped', client='Stopped Disabled', trip='guard_stopped')
        good = {'services': [{'name': 'HLKSvc'}], 'processRoots': [str(self.root / 'client')]}
        for text, says in (
                ('{ "services": [', 'the configuration of the HLK campaign guard cannot be read'),
                ('{"stopFile": "x"}', 'names no client service or no client directory'),
                (json.dumps({**good, 'services': []}), 'names no client service or no client directory'),
                (json.dumps({**good, 'processRoots': None}), 'names no client service or no client directory'),
                # csrss is a protected process: Windows gives no path of it, to an elevated caller also.
                (json.dumps({**good, 'processNames': ['csrss.exe']}), 'an HLK process runs: csrss ')):
            with self.subTest(text):
                (self.root / 'guard' / 'config.json').write_text(text, encoding='utf-8')
                self.refused('swap', '--file', f'x64:dxvk={e}', says=says)
        (self.root / 'guard' / 'config.json').write_text(json.dumps(good), encoding='utf-8')
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)

    def test_a_swap_refuses_while_the_guard_is_managed(self):
        e = self.new('x64:dxvk', 'm')
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.CreateMutexW.restype = ctypes.c_void_p
        for f in (kernel.ReleaseMutex, kernel.CloseHandle):
            f.argtypes = [ctypes.c_void_p]
        mutex = kernel.CreateMutexW(None, True, self.mutex)
        self.assertTrue(mutex)
        try:
            self.refused('swap', '--file', f'x64:dxvk={e}', says='a management action of the HLK campaign guard runs')
        finally:
            kernel.ReleaseMutex(mutex)
            kernel.CloseHandle(mutex)
        code, text = self.main('swap', '--file', f'x64:dxvk={e}')
        self.assertEqual(code, 0, text)

    def test_a_swap_runs_while_hlk_is_out_of_service_with_each_trip(self):
        for guard, trip in (('Stopped', 'guard_stopped'), ('Stopped', 'cpu-temperature'), ('', 'unclean_guard_exit')):
            with self.subTest(guard=guard, trip=trip):
                self.facts(PACKAGE, guard=guard, client='Stopped Disabled', trip=trip)
                e = self.new('x64:dxvk', f's-{trip}')
                code, text = self.main('swap', '--file', f'x64:dxvk={e}')
                self.assertEqual(code, 0, text)
                code, text = self.main('status')
                self.assertIn(f'guard service {guard or "absent"}, trip {trip}, HLK client Stopped Disabled', text)
                self.assertIn('a swap can run now', text)
                code, text = self.main('restore')
                self.assertEqual(code, 0, text)
                self.assert_installed()

    def test_the_positive_control_refuses_a_record_that_does_not_pin_the_installed_engine(self):
        p = self.paths()
        rec = p['x64:d3d11-record']
        rec.write_bytes(record('AB' * 32, rec.read_bytes()[100:].hex()))
        self.installed = {k: sha(v) for k, v in p.items()}
        e = self.new('x64:dxvk', 'pc')
        self.refused('swap', '--file', f'x64:dxvk={e}', says='(positive control)')
        code, text = self.main('status')
        self.assertIn('DOES NOT MATCH', text)

    def test_the_lab_refuses_a_record_that_does_not_pin_the_new_engine(self):
        # The host is bypassed: a manifest with the installed record and a new engine reaches the lab script.
        e = self.new('x64:dxvk', 'bad')
        stage = self.base / 'in-test'
        stage.mkdir(parents=True)
        shutil.copyfile(e, stage / 'amdgpu_wddm_dxvk.dll')
        shutil.copyfile(self.paths()['x64:d3d11-record'], stage / 'amdgpu_wddm_d3d11.config')
        (stage / 'manifest.json').write_text(json.dumps({'package': PACKAGE, 'files': [
            {'key': 'x64:dxvk', 'file': 'amdgpu_wddm_dxvk.dll', 'sha256': sha(e)},
            {'key': 'x64:d3d11-record', 'file': 'amdgpu_wddm_d3d11.config', 'sha256': sha(stage / 'amdgpu_wddm_d3d11.config')}]}),
            encoding='utf-8')
        code, out, _ = self.lab.run(['-Action', 'swap', '-RolesB64', dev_swap.roles_b64(self.table), '-Base',
                                     str(self.base), '-InDir', str(stage)], 120)
        self.assertEqual(code, 2, out)
        self.assertIn('the files after the swap are', out.splitlines()[-1])
        # And an engine without any new record.
        (stage / 'manifest.json').write_text(json.dumps({'package': PACKAGE, 'files': [
            {'key': 'x64:dxvk', 'file': 'amdgpu_wddm_dxvk.dll', 'sha256': sha(e)}]}), encoding='utf-8')
        code, out, _ = self.lab.run(['-Action', 'swap', '-RolesB64', dev_swap.roles_b64(self.table), '-Base',
                                     str(self.base), '-InDir', str(stage)], 120)
        self.assertIn('carries no new record', out.splitlines()[-1])
        # And a staged file whose hash is not the one the host sent.
        (stage / 'manifest.json').write_text(json.dumps({'package': PACKAGE, 'files': [
            {'key': 'x64:d3d12-shell', 'file': 'amdgpu_wddm_dxvk.dll', 'sha256': '00' * 32}]}), encoding='utf-8')
        code, out, _ = self.lab.run(['-Action', 'swap', '-RolesB64', dev_swap.roles_b64(self.table), '-Base',
                                     str(self.base), '-InDir', str(stage)], 120)
        self.assertIn('the host sent', out.splitlines()[-1])
        self.assert_installed()
        self.assertFalse((self.base / 'state').exists())

    def test_a_state_of_another_package_is_stale(self):
        e = self.new('x64:dxvk', 's')
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
        old, before = self.pkg, self.installed
        self.pkg = self.make_package(OTHER, 'other')
        self.installed = {k: sha(p) for k, p in self.paths().items()}
        self.facts(OTHER)
        self.refused('swap', '--file', f'x64:dxvk={e}', says='the lab state belongs to package')
        # The lab script refuses this without the host too, and names no way that the restore refuses.
        _, out, _ = self.lab.run(['-Action', 'swap', '-RolesB64', dev_swap.roles_b64(self.table), '-Base', str(self.base)], 120)
        self.assertRegex(out, r'RESULT REFUSED the state belongs to package .*\(restore tells the way on\)')
        # The old package keeps the swapped file, and the state has the only copy of its installed bytes.
        for argv in (['restore'], ['restore', '--drop-stale']):
            code, text = self.main(*argv)
            self.assertEqual(code, 2, text)
            self.assertIn('which is still in the DriverStore; the active package is', text)
        self.facts(PACKAGE)
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assertEqual({k: sha(p) for k, p in self.paths(old).items()}, before)
        # The way on without the old package.
        self.assertEqual(self.main('swap', '--file', f'x64:dxvk={e}')[0], 0, self.last)
        shutil.rmtree(old)
        self.facts(OTHER)
        code, text = self.main('restore')
        self.assertEqual(code, 2, text)
        self.assertIn('restore -DropStale deletes the state', text)
        code, text = self.main('restore', '--drop-stale')
        self.assertEqual(code, 0, text)
        self.assertIn(f'dropped the stale state of package {PACKAGE}', text)
        self.assertFalse((self.base / 'state').exists())

    # The package of another GPU family has its own INF name, and it can have no WoW64 lane.
    def test_a_family_package_without_the_wow64_lane(self):
        self.pkg = self.make_package(FAMILY, 'family', arches=('x64',))
        self.installed = {k: sha(p) for k, p in self.paths().items()}
        self.facts(FAMILY)
        code, text = self.main('status')
        self.assertEqual(code, 0, text)
        self.assertIn(f'package {FAMILY}', text)
        self.assertIn('a swap can run now', text)
        icd, shell = self.new('x64:d3d11-icd', 'icd'), self.new('x86:d3d12-shell', 'x')
        self.refused('swap', '--file', f'x64:icd={icd}', '--file', f'x86:d3d12={shell}',
                     says='x86:d3d12-shell: 0 copies in the package')
        code, text = self.main('swap', '--file', f'x64:icd={icd}', '--package', FAMILY)
        self.assertEqual(code, 0, text)
        self.assertEqual(sha(self.paths()['x64:d3d11-icd']), sha(icd))
        self.assertEqual(sha(self.paths()['x64:d3d12-icd']), sha(icd))
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_a_lane_with_a_missing_file_is_refused(self):
        icd = self.new('x64:d3d11-icd', 'icd')
        for key in ('x86:vkd3d', 'x64:vkd3d'):
            with self.subTest(key):
                gone = self.paths()[key]
                kept = gone.read_bytes()
                gone.unlink()
                self.installed.pop(key)
                self.refused('swap', '--file', f'x64:icd={icd}', says=f'{key} {gone.name}: 0 copies in the package')
                gone.write_bytes(kept)
                self.installed[key] = sha(gone)

    def test_a_package_of_another_name_is_not_ours(self):
        icd = self.new('x64:d3d11-icd', 'icd')
        for name in ('bc250kmdx.inf_amd64_0', 'bc250kmd_.inf_amd64_0', 'xbc250kmd_phoenix.inf_amd64_0', 'bc250kmd_a.b.inf_amd64_0'):
            with self.subTest(name):
                self.facts(name)
                self.refused('swap', '--file', f'x64:icd={icd}', says='names no DriverStore package')

    # A laboratory package has a version 2 record. Its pins are the SHA-256 of the whole files.
    def test_a_version_2_record_pins_the_files(self):
        p, icd = self.paths(), self.new('x64:d3d11-icd', 'icd')
        rec, eng, old = p['x64:d3d11-record'], p['x64:dxvk'], p['x64:d3d11-icd']
        for name, data, says in (
                ('v2 with image digests', record(image_digest(eng), image_digest(old), 2), 'positive control'),
                ('v3 with file hashes', record(sha(eng), sha(old), 3), 'positive control'),
                ('v4', record(sha(eng), sha(old), 4), 'version 4')):
            with self.subTest(name):
                rec.write_bytes(data)
                self.installed['x64:d3d11-record'] = sha(rec)
                self.refused('swap', '--file', f'x64:icd={icd}', says=says)
        rec.write_bytes(record(sha(eng), sha(old), 2))
        self.installed['x64:d3d11-record'] = sha(rec)
        code, text = self.main('swap', '--file', f'x64:icd={icd}')
        self.assertEqual(code, 0, text)
        self.assertEqual(rec.read_bytes(), record(sha(eng), sha(icd), 2))
        self.assertNotIn('DOES NOT MATCH', self.main('status')[1])
        # The lab script does its own control: a new record with an image digest is refused.
        stage = self.root / 'stage'
        stage.mkdir()
        wrong = stage / rec.name
        wrong.write_bytes(record(sha(eng), image_digest(icd), 2))
        (stage / 'manifest.json').write_text(json.dumps({'package': PACKAGE, 'files': [
            {'key': 'x64:d3d11-record', 'file': wrong.name, 'sha256': sha(wrong)}]}), encoding='utf-8')
        _, out, _ = self.lab.run(['-Action', 'swap', '-RolesB64', dev_swap.roles_b64(self.table), '-Base', str(self.base),
                                  '-InDir', str(stage)], 120)
        self.assertRegex(out, r'RESULT REFUSED x64:d3d11-record new pins engine')
        self.assertEqual(self.main('restore')[0], 0, self.last)
        self.assert_installed()

    def test_output_masks_lab_addresses(self):
        self.assertEqual(dev_swap.mask('ssh 10.1.2.3 refused'), 'ssh <ip> refused')


if __name__ == '__main__':
    unittest.main()
