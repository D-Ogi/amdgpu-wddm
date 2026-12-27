# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Integration controls for cache invalidation and deployment artifact identity."""
import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from artifact_gate import sha, verify
from msvc_analysis import run
from prototype_gate import compiler_and_warnings

# Where the temporary trees of these tests go. BC250_TEST_OUT keeps them off drive C: of the
# development PC; without it tempfile picks the system temporary directory.
OUT = os.environ.get("BC250_TEST_OUT") or None


def find_cl():
    """cl.exe, or None when this computer has no MSVC.

    The gate under test takes the compiler out of a compile database, where the build has already
    written its full path (msvc_analysis.run: shutil.which(argv[0]) or argv[0]). A test that writes
    its own database has to find the compiler itself, and PATH alone does not hold it: cl.exe is on
    PATH only inside a Visual Studio developer shell, and the gate runner is an ordinary shell. So
    look the way this repository's build scripts look (driver/kmd/build.ps1 and the others): PATH
    first, then the newest toolset of the installation vswhere reports.
    """
    found = shutil.which('cl')
    if found:
        return found
    program_files = os.environ.get('ProgramFiles(x86)') or r'C:\Program Files (x86)'
    vswhere = Path(program_files) / 'Microsoft Visual Studio' / 'Installer' / 'vswhere.exe'
    if not vswhere.is_file():
        return None
    try:
        probe = subprocess.run([str(vswhere), '-latest', '-products', '*', '-property', 'installationPath'],
                               capture_output=True, text=True, timeout=120)
    except (OSError, subprocess.SubprocessError):
        return None
    root = probe.stdout.strip().splitlines()
    tools = Path(root[0]) / 'VC' / 'Tools' / 'MSVC' if root else None
    if tools is None or not tools.is_dir():
        return None
    for version in sorted((p for p in tools.iterdir() if p.is_dir()), reverse=True):
        candidate = version / 'bin' / 'Hostx64' / 'x64' / 'cl.exe'
        if candidate.is_file():
            return str(candidate)
    return None


class QualityControls(unittest.TestCase):
    def test_artifact_identity(self):
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            path=Path(d)/'driver.dll';path.write_bytes(b'tested')
            receipt={'status':'PASS','exit_code':0,'loaded_artifacts':{'driver.dll':sha(path)}}
            verify(receipt,{'driver.dll':path})
            path.write_bytes(b'rebuilt')
            with self.assertRaises(ValueError):verify(receipt,{'driver.dll':path})
            receipt['status']='FAIL'
            with self.assertRaises(ValueError):verify(receipt,{'driver.dll':path})

    def test_prototype_gate_options(self):
        """Every option that can change a warning goes to the probe, also one that clang-cl hands to clang."""
        self.assertEqual(compiler_and_warnings(
            '"C:/a b/clang-cl.exe" /nologo /c /W4 -WX /O2 /DWIDE=1 -Werror=int-conversion /clang:-Wno-int-conversion '
            '/clang:-O2 /clang:-std=c17 /std:c17 "/IC:/w w/x" /Fo"o/a.obj" C:/k/a.c'),
            ('C:/a b/clang-cl.exe', ('/W4', '-WX', '-Werror=int-conversion', '/clang:-Wno-int-conversion',
                                     '/clang:-std=c17', '/std:c17')))
        for hidden in ('@o/a.rsp', '"@o/a b.rsp"', '--warning-suppression-mappings=a.txt',
                       '/clang:--warning-suppression-mappings=a.txt'):
            with self.assertRaisesRegex(SystemExit, 'cannot read the options'):
                compiler_and_warnings('clang-cl.exe /c /W4 /WX ' + hidden + ' C:/k/a.c')

    def test_prototype_gate(self):
        """The gate asks the compiler of the build. It refuses a build whose options let one wrong call pass."""
        cl = find_cl()
        if not cl:
            self.skipTest('no cl.exe on PATH and none under the Visual Studio installation vswhere reports')
        self.check_prototype_gate(cl, ['/W3', '/we4013', '/we4020', '/we4024'], (
            (['/W3', '/we4024'], 'missing'), (['/W3', '/we4013'], 'not-a-pointer'),
            (['/W3', '/we4013', '/we4024', '/wd4013'], 'missing'),
            (['/W3', '/we4013', '/we4024', '/wd4024'], 'not-a-pointer')))

    def test_prototype_gate_with_clang(self):
        """The same with clang-cl, whose own options stand behind /clang:."""
        clang = Path(os.environ.get('BC250_ROOT', '')) / 'toolchain/llvm-23.1.4-win64/bin/clang-cl.exe'
        if not clang.is_file():
            self.skipTest('BC250_ROOT names no directory with toolchain/llvm-23.1.4-win64/bin/clang-cl.exe')
        self.check_prototype_gate(str(clang), ['/W3', '/clang:-Wextra'], (
            (['/W4', '/WX', '/clang:-Wno-int-conversion'], 'not-a-pointer'),
            (['/W4', '/WX', '-Wno-implicit-function-declaration'], 'missing')))

    def check_prototype_gate(self, compiler, fatal, refused):
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            root = Path(d)

            def gate(*flag_sets):
                db = root / 'compile_commands.json'
                db.write_text(json.dumps([{'directory': d, 'file': '/kmd/%d.c' % i, 'arguments': [compiler, '/c', *flags]}
                                          for i, flags in enumerate(flag_sets)]))
                r = subprocess.run([sys.executable, str(Path(__file__).with_name('prototype_gate.py')),
                                    '--compile-commands', str(db), '--match', '/kmd/', '--out', str(root / 'out')],
                                   capture_output=True, text=True)
                return r.returncode, r.stdout + r.stderr

            code, text = gate(fatal, fatal, ['/W4', '/WX'])
            self.assertEqual((code, '3 selected C commands; 2 compiler' in text), (0, True), text)
            for flags, call in refused:
                code, text = gate(fatal, flags)
                self.assertEqual((code, 'the call "%s" with the options of /kmd/1.c' % call in text), (1, True), text)

    @unittest.skipUnless(shutil.which('cl'), 'MSVC cl.exe is not on PATH: run from a Visual Studio developer '
                         'environment (tools/build/common.ps1 Import-VsDevEnvironment)')
    @patch.dict(os.environ, {'BC250_GATE_NOCACHE': '0'})
    def test_analysis_cache_and_warning(self):
        cl = find_cl()
        if not cl:
            # Never an error: this control checks the analysis gate by running the compiler, and a
            # computer without MSVC cannot run it. Say which tool is missing and where it was sought.
            self.skipTest('no cl.exe on PATH and none under the Visual Studio installation vswhere reports: '
                          'this control runs the compiler it checks')
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            root=Path(d);header=root/'value.h';source=root/'control.c'
            header.write_text('#define VALUE 1\n')
            source.write_text('#include "value.h"\nint f(int flag) { int value; if (flag) value = 1; return VALUE; }\n')
            db=root/'compile_commands.json';db.write_text(json.dumps([{'directory':str(root),'file':str(source),'arguments':[cl,'/nologo','/c','/W4',str(source)]}]))
            args=argparse.Namespace(database=db,match='control.c$',out=root/'results',timeout=30,force=False)
            def check():
                with contextlib.redirect_stdout(io.StringIO()):run(args)
                return json.loads((args.out/'summary.json').read_text())[0]['status']
            self.assertEqual(check(),'PASS')
            self.assertEqual(check(),'CACHED')
            # This is a fixture cache, even inside a forced release run. Check
            # the forced path too; no production gate inherits this override.
            with patch.dict(os.environ, {'BC250_GATE_NOCACHE': '1'}):
                self.assertEqual(check(),'PASS')
            header.write_text('#define VALUE 2\n')
            self.assertEqual(check(),'PASS')
            header.write_text('#define VALUE value\n')
            with self.assertRaises(RuntimeError):check()
            logs = b'\n'.join(p.read_bytes() for p in args.out.glob('*/analysis.log'))
            self.assertIn(b'C6001', logs)
            self.assertFalse(list(args.out.glob('*/pass.json')))

    @unittest.skipUnless(shutil.which('cl'), 'MSVC cl.exe is not on PATH: run from a Visual Studio developer '
                         'environment (tools/build/common.ps1 Import-VsDevEnvironment)')
    @patch.dict(os.environ, {'BC250_GATE_NOCACHE': '0'})
    def test_analysis_baseline_and_external_headers(self):
        """BD-555. A header that comes in with angle brackets is external: its finding is not read, so it cannot
        stop the analysis of the source. The baseline is a ratchet: a finding that it counts passes, also after a
        line move; a new finding fails and is named; --msvc-prune lowers the count after a fix. A compiler warning
        fails without /WX too."""
        cl = find_cl()
        if not cl:
            self.skipTest('no cl.exe on PATH and none under the Visual Studio installation vswhere reports: '
                          'this control runs the compiler it checks')
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            root = Path(d); ext = root / 'ext'; ext.mkdir()
            (ext / 'ext.h').write_text('static __inline int ExtRead(int* headerPointer)\n'
                                       '{ return headerPointer ? 0 : *headerPointer; }\n')
            source = root / 'control.c'
            kept = 'int f(void) { int* keptPointer = 0; return *keptPointer; }\n'
            tail = 'int g(int* p) { return ExtRead(p); }\n'
            db = root / 'compile_commands.json'

            def database(wx=True):
                argv = [cl, '/nologo', '/c', '/W4', *(['/WX'] if wx else []), '/I' + str(ext), str(source)]
                db.write_text(json.dumps([{'directory': str(root), 'file': str(source), 'arguments': argv}]))

            database()
            baseline = root / 'baseline.txt'
            args = argparse.Namespace(database=db, match='control.c$', out=root / 'results', timeout=60, force=False,
                                      clang_baseline=None, msvc_baseline=None, msvc_accept=False, msvc_prune=False)

            def check(**flags):
                for k in ('msvc_accept', 'msvc_prune'):
                    setattr(args, k, flags.get(k, False))
                with contextlib.redirect_stdout(io.StringIO()):
                    run(args)
                return json.loads((args.out / 'summary.json').read_text())[0]['status']

            def report():
                path = args.out / 'new-findings.txt'
                return path.read_text() if path.is_file() else ''

            # Positive control: the same header with quotes is analysed, and its finding fails.
            source.write_text('#include "ext.h"\n' + kept + tail)
            with self.assertRaises(RuntimeError):
                check()
            self.assertIn('headerPointer', report())
            # With angle brackets it is external. Without a baseline the finding of the source fails.
            source.write_text('#include <ext.h>\n' + kept + tail)
            with self.assertRaises(RuntimeError):
                check()
            self.assertIn('keptPointer', report())
            self.assertNotIn('headerPointer', report())
            self.assertFalse(list(args.out.glob('*/pass.json')))
            # --msvc-accept writes it into the baseline; then the gate passes, and a cached unit passes too.
            args.msvc_baseline = baseline
            self.assertEqual(check(msvc_accept=True), 'PASS')
            rows = [r for r in baseline.read_text().splitlines() if r and not r.startswith('#')]
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0].split('\t')[:3], ['1', 'C6011', 'control.c'])
            self.assertEqual(check(), 'CACHED')
            # A line move keeps the finding in the baseline.
            source.write_text('#include <ext.h>\n/* a line above */\n' + kept + tail)
            self.assertEqual(check(), 'PASS')
            # A new finding fails, and only the new one is named.
            source.write_text('#include <ext.h>\n' + kept + tail + 'int h(void) { int* newPointer = 0; return *newPointer; }\n')
            with self.assertRaises(RuntimeError):
                check()
            self.assertIn('newPointer', report())
            self.assertNotIn('keptPointer', report())
            # After the fix of the kept finding the gate passes, and --msvc-prune lowers the baseline to zero lines.
            source.write_text('#include <ext.h>\n' + tail)
            self.assertEqual(check(), 'PASS')
            self.assertEqual(check(msvc_prune=True), 'CACHED')
            self.assertEqual([r for r in baseline.read_text().splitlines() if r and not r.startswith('#')], [])
            # A compiler warning (C4101, an unused local) fails also when the build has no /WX.
            database(wx=False)
            source.write_text('#include <ext.h>\nint u(void) { int unused; return 0; }\n' + tail)
            with self.assertRaises(RuntimeError) as caught:
                check()
            self.assertIn('C4101', str(caught.exception))

    def test_analysis_finding_key(self):
        """The key of a finding has no line number and no message prose, which the compiler translates: the same
        finding in English and in Polish (bytes of cl 14.44 with the 1045 resources, 2026-12-15) has one key. Another
        symbol or another source line is another key. A warning line that is not an analysis finding fails."""
        from msvc_analysis import msvc_findings
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            root = Path(d)
            (root / 'probe.c').write_text('int f(void) { int* pointerName = 0; return *pointerName; }\n'
                                          '\n'
                                          'int g(void) { int* other = 0; return *other; }\n')
            polish = (b'probe.c(1) : warning C6011: Wy\xc5\x82uskanie wska\xc5\xbanika NULL '
                      b'\xe2\x80\x9epointerName\xe2\x80\x9d. : Lines: 1')
            english = b"probe.c(1) : warning C6011: Dereferencing NULL pointer 'pointerName'. : Lines: 1, 2"
            moved = b"probe.c(2) : warning C6011: Dereferencing NULL pointer 'pointerName'."
            other = b"probe.c(3) : warning C6011: Dereferencing NULL pointer 'other'."
            keys = [msvc_findings(log, root)[0]['key'] for log in (polish, english, moved, other)]
            self.assertEqual(keys[0], keys[1])
            self.assertEqual(len(set(keys)), 3)
            finding = msvc_findings(english, root)[0]
            self.assertEqual((finding['file'], finding['line'], finding['code']), ('probe.c', 1, 'C6011'))
            for line in (b"cl : Command line warning D9025 : overriding '/W4' with '/W3'",
                         b"probe.c(1) : warning C4101: 'unused': unreferenced local variable"):
                with self.assertRaises(RuntimeError):
                    msvc_findings(line, root)

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--out',required=True,type=Path);a=p.parse_args()
    OUT=a.out.resolve();OUT.mkdir(parents=True,exist_ok=True)
    unittest.main(argv=['quality-controls'])
