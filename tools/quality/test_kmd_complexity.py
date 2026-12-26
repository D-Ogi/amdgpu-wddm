# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Controls of the kmd-complexity metric-aware ratchet gate (kmd_complexity.py)."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kmd_clang  # noqa: E402
import kmd_complexity  # noqa: E402

OUT = os.environ.get('BC250_TEST_OUT') or None
LLVM = kmd_clang.default_llvm_bin()


class ComplexityParseAndRatchet(unittest.TestCase):
    def test_parse_llvm_complexity_and_size_diagnostics(self):
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            src = Path(d) / 'driver' / 'kmd' / 'sample.c'
            text = (
                f"{src}:10:5: warning: function 'Foo' exceeds recommended size/complexity thresholds "
                f"[readability-function-size]\n"
                f"{src}:10:5: note: 180 lines including whitespace and comments (threshold 150)\n"
                f"{src}:10:5: note: 10 parameters (threshold 8)\n"
                f"{src}:25:17: note: nesting level 6 starts here (threshold 4)\n"
                f"{src}:10:5: warning: function 'Foo' has cognitive complexity of 37 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
                f"{src}:12:5: note: +1, including nesting penalty of 0\n"
            )
            parsed = kmd_complexity.parse_output(text, Path(d))
            agg = kmd_complexity.aggregate_metrics(parsed)
            self.assertEqual(agg[('function-lines', 'driver/kmd/sample.c', 'Foo')]['value'], 180)
            self.assertEqual(agg[('function-parameters', 'driver/kmd/sample.c', 'Foo')]['value'], 10)
            self.assertEqual(agg[('function-nesting', 'driver/kmd/sample.c', 'Foo')]['value'], 6)
            self.assertEqual(agg[('cognitive-complexity', 'driver/kmd/sample.c', 'Foo')]['value'], 37)

            # MSVC-style file(line,col): diagnostics must also parse cleanly.
            msvc_text = (
                f"{src}(42,9): warning: function 'Bar' has cognitive complexity of 28 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
            )
            msvc_agg = kmd_complexity.aggregate_metrics(kmd_complexity.parse_output(msvc_text, Path(d)))
            self.assertEqual(msvc_agg[('cognitive-complexity', 'driver/kmd/sample.c', 'Bar')]['value'], 28)
            self.assertEqual(msvc_agg[('cognitive-complexity', 'driver/kmd/sample.c', 'Bar')]['line'], 42)

    def test_excluded_and_out_of_scope_headers_not_reported(self):
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            ext = Path(d) / 'driver' / 'shim' / 'dml201' / 'vba.c'
            ctr = Path(d) / 'driver' / 'contract' / 'shared.h'
            phx = Path(d) / 'driver' / 'phoenix' / 'include' / 'nagi_phoenix_api.h'
            cmn = Path(d) / 'driver' / 'common' / 'util.h'
            text = (
                f"{ext}:10:5: warning: function 'VbaBig' has cognitive complexity of 99 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
                f"{ctr}:20:5: warning: function 'Decode' has cognitive complexity of 30 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
                f"{phx}:30:5: warning: function 'PhxHelper' has cognitive complexity of 40 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
                f"{cmn}:40:5: warning: function 'CommonFn' has cognitive complexity of 35 (threshold 25) "
                f"[readability-function-cognitive-complexity]\n"
            )
            self.assertEqual(kmd_complexity.parse_output(text, Path(d)), [])

    def test_error_regex_ignores_source_snippets_and_catches_real_errors(self):
        snippet = "   42 |     if (err) { /* Error: fallback */ return -1; }\n"
        snippet_col = '   42 |     if (rc) { DbgPrint("x:1:2: error: fail\\n"); }\n'
        self.assertIsNone(kmd_complexity._ERROR_RE.search(snippet))
        self.assertIsNone(kmd_complexity._ERROR_RE.search(snippet_col))
        self.assertIsNotNone(kmd_complexity._ERROR_RE.search("driver/kmd/a.c:10:5: error: expected ';'\n"))
        self.assertIsNotNone(kmd_complexity._ERROR_RE.search("driver/kmd/a.c(10,5): fatal error: missing.h\n"))
        self.assertIsNotNone(kmd_complexity._ERROR_RE.search("C:\\llvm\\bin\\clang-tidy.exe: error: bad flag\n"))
        self.assertIsNotNone(kmd_complexity._ERROR_RE.search("LLVM ERROR: out of memory\n"))
        self.assertIsNotNone(kmd_complexity._ERROR_RE.search("Error while processing a.c.\n"))

    def test_metric_aware_ratchet_allows_simplification_and_blocks_regression(self):
        key = ('cognitive-complexity', 'driver/kmd/a.c', 'Foo')
        caps = {key: 37}
        # Refactoring 37 -> 30 (still above 25) MUST PASS and be flagged as an improvement.
        measured_better = {key: {'metric': key[0], 'file': key[1], 'function': key[2],
                                 'line': 12, 'value': 30, 'threshold': 25}}
        reg, imp = kmd_complexity.compare(measured_better, caps)
        self.assertEqual(reg, {})
        self.assertEqual(imp, {key: (30, 37)})

        # Worsening 37 -> 38 MUST FAIL as a regression.
        measured_worse = {key: {'metric': key[0], 'file': key[1], 'function': key[2],
                                'line': 12, 'value': 38, 'threshold': 25}}
        reg, imp = kmd_complexity.compare(measured_worse, caps)
        self.assertIn(key, reg)
        self.assertEqual(reg[key][:2], (38, 37))
        self.assertEqual(imp, {})

        # New unbaselined function MUST FAIL.
        key2 = ('function-parameters', 'driver/kmd/a.c', 'Bar')
        measured_new = {key2: {'metric': key2[0], 'file': key2[1], 'function': key2[2],
                               'line': 50, 'value': 9, 'threshold': 8}}
        reg, imp = kmd_complexity.compare(measured_new, caps)
        self.assertIn(key2, reg)
        self.assertIsNone(reg[key2][1])
        self.assertEqual(imp, {key: (0, 37)})

    def test_baseline_roundtrip_and_malformed_rejection(self):
        key = ('cognitive-complexity', 'driver/kmd/wddm.c', 'WddmStartDevice')
        with tempfile.TemporaryDirectory(dir=OUT) as d:
            p = Path(d) / 'base.txt'
            kmd_complexity.write_baseline(p, {key: 42}, {key: 'hardware bring-up\tsequence'})
            caps, reasons = kmd_complexity.read_baseline(p)
            self.assertEqual(caps, {key: 42})
            self.assertEqual(reasons, {key: 'hardware bring-up\tsequence'})

            for bad in (
                'bad-line\n',
                '0\tcognitive-complexity\tdriver/kmd/a.c\tFoo\n',
                '-5\tcognitive-complexity\tdriver/kmd/a.c\tFoo\n',
                '30\tcognitive-complexity\tdriver/kmd/a.c\tFoo\n31\tcognitive-complexity\tdriver/kmd/a.c\tFoo\n',
            ):
                bp = Path(d) / 'bad.txt'
                bp.write_text(bad, encoding='utf-8')
                with self.assertRaises(ValueError):
                    kmd_complexity.read_baseline(bp)


@unittest.skipUnless((LLVM / 'clang-tidy.exe').is_file(), 'workspace LLVM (clang-tidy.exe) is required')
class RealClangTidyComplexity(unittest.TestCase):
    SIMPLE = 'int fn(int a) {\n    return a + 1;\n}\n'
    COMPLEX = (
        'int fn(int a, int b, int c, int d, int e, int f, int g, int h, int i) {\n'
        '    int r = 0;\n'
        '    if (a) { /* Error: nested branch comment must not trip error detector */\n'
        '        if (b) { if (c) { if (d) { if (e) { r += f + g + h + i; } } } }\n'
        '    }\n'
        '    if (a && b && c && d && e && f) r++;\n'
        '    if (a || b || c || d || e || f) r++;\n'
        '    if (g) { for (int k = 0; k < h; k++) { if (k & 1) r += k; else r -= k; } }\n'
        '    if (h) { for (int m = 0; m < i; m++) { if (m & 1) r += m; else r -= m; } }\n'
        '    return r;\n'
        '}\n'
    )
    SIMPLIFIED = (
        'int fn(int a, int b, int c, int d, int e, int f, int g, int h, int i) {\n'
        '    int r = 0;\n'
        '    if (a) { if (b) { if (c) { if (d) { if (e) { r += f + g + h + i; } } } } }\n'
        '    if (a && b && c && d && e && f) r++;\n'
        '    if (a || b || c || d || e || f) r++;\n'
        '    if (g) { for (int k = 0; k < h; k++) { if (k & 1) r += k; else r -= k; } }\n'
        '    return r;\n'
        '}\n'
    )
    BROKEN = 'int fn(int a) { this is not valid C;\n'

    def _run(self, d, extra=()):
        argv = ['--database', str(d / 'compile_commands.json'), '--out', str(d / 'out'),
                '--repo', str(d), '--baseline', str(d / 'baseline.txt'),
                '--jobs', '1', *extra]
        out_buf = io.StringIO()
        err_buf = io.StringIO()
        with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
            code = kmd_complexity.main(argv)
        rep_path = d / 'out' / 'report.json'
        rep = json.loads(rep_path.read_text(encoding='utf-8')) if rep_path.is_file() else {}
        return code, rep, out_buf.getvalue() + err_buf.getvalue()

    def test_real_clang_tidy_complexity_ratchet(self):
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            d = Path(tmp)
            kmd_dir = d / 'driver' / 'kmd'
            kmd_dir.mkdir(parents=True)
            src = kmd_dir / 'unit.c'
            (d / 'compile_commands.json').write_text(json.dumps(
                [{'directory': str(d), 'file': str(src), 'arguments': ['cl.exe', '/c', '/W4', str(src)]}]),
                encoding='utf-8')
            src.write_text(self.SIMPLE, encoding='utf-8')
            code, rep, txt = self._run(d)
            self.assertEqual((code, rep['metrics'], rep['broken']), (0, 0, []), txt)

            # Missing config, missing database, and invalid regex must fail fast with exit 2.
            code, _, txt = self._run(d, ['--config', str(d / 'missing.clang-tidy'), '--advisory'])
            self.assertEqual(code, 2, txt)
            code, _, txt = self._run(d, ['--database', str(d / 'missing.json')])
            self.assertEqual(code, 2, txt)
            code, _, txt = self._run(d, ['--match', '[invalid'])
            self.assertEqual(code, 2, txt)

            # Plant complex function (including '/* Error: ... */' comment): advisory warns & passes, strict fails.
            src.write_text(self.COMPLEX, encoding='utf-8')
            code, rep, txt = self._run(d, ['--advisory'])
            self.assertEqual((code, rep['broken']), (0, []), txt)
            self.assertGreaterEqual(rep['regressions'], 3, txt)
            code, rep, txt = self._run(d)
            self.assertEqual(code, 1, txt)

            # Accept into baseline, verify post-accept report.json shows 0 regressions / 0 improvements.
            code, rep, txt = self._run(d, ['--accept'])
            self.assertEqual((code, rep['regressions'], rep['improvements']), (0, 0, 0), txt)
            base = d / 'baseline.txt'
            lines = [ln + '\tkept for test' if not ln.startswith('#') and ln.strip() else ln
                     for ln in base.read_text(encoding='utf-8').splitlines()]
            base.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
            code, rep, txt = self._run(d)
            self.assertEqual((code, rep['regressions']), (0, 0), txt)

            # Simplify function while staying above threshold 25 -> MUST PASS, and --prune MUST
            # lower the surviving cognitive-complexity cap (not just delete vanished keys) while keeping reasons.
            cog_key = ('cognitive-complexity', 'driver/kmd/unit.c', 'fn')
            old_caps, _ = kmd_complexity.read_baseline(base)
            src.write_text(self.SIMPLIFIED, encoding='utf-8')
            code, rep, txt = self._run(d)
            self.assertEqual((code, rep['regressions']), (0, 0), txt)
            self.assertGreaterEqual(rep['improvements'], 1, txt)
            code, rep, txt = self._run(d, ['--prune'])
            self.assertEqual((code, rep['improvements']), (0, 0), txt)
            new_caps, new_reasons = kmd_complexity.read_baseline(base)
            self.assertIn(cog_key, new_caps)
            self.assertLess(new_caps[cog_key], old_caps[cog_key])
            self.assertEqual(new_reasons.get(cog_key), 'kept for test')

            # Regressing back to COMPLEX under --prune must fail and NOT rewrite baseline.
            pruned_text = base.read_text(encoding='utf-8')
            src.write_text(self.COMPLEX, encoding='utf-8')
            code, rep, txt = self._run(d, ['--prune'])
            self.assertEqual(code, 1, txt)
            self.assertIn('NEW', txt)
            self.assertEqual(base.read_text(encoding='utf-8'), pruned_text)

            # Broken C syntax MUST fail even in --advisory mode.
            src.write_text(self.BROKEN, encoding='utf-8')
            code, rep, txt = self._run(d, ['--advisory'])
            self.assertEqual(code, 1, txt)
            self.assertTrue(rep['broken'], txt)

            # Custom --match MUST be refused on --prune and --accept without touching baseline.
            src.write_text(self.SIMPLIFIED, encoding='utf-8')
            kept_base = base.read_text(encoding='utf-8')
            for flag in ('--prune', '--accept'):
                code, _, txt = self._run(d, ['--match', r'unit\.c$', flag])
                self.assertEqual(code, 2, txt)
                self.assertEqual(base.read_text(encoding='utf-8'), kept_base)

            # Foreign-tree compile database (0 units inside --repo) MUST exit 2 and never wipe baseline on --prune.
            with tempfile.TemporaryDirectory(dir=OUT) as other_tmp:
                other = Path(other_tmp)
                other_kmd = other / 'driver' / 'kmd'
                other_kmd.mkdir(parents=True)
                other_src = other_kmd / 'unit.c'
                other_src.write_text(self.SIMPLE, encoding='utf-8')
                foreign_db = d / 'foreign_compile_commands.json'
                foreign_db.write_text(json.dumps([
                    {'directory': str(other), 'file': str(other_src),
                     'arguments': ['cl.exe', '/c', '/W4', str(other_src)]},
                ]), encoding='utf-8')
                code, _, txt = self._run(d, ['--database', str(foreign_db)])
                self.assertEqual(code, 2, txt)
                code, _, txt = self._run(d, ['--database', str(foreign_db), '--prune'])
                self.assertEqual(code, 2, txt)
                self.assertEqual(base.read_text(encoding='utf-8'), kept_base)

                # Mixed-tree compile database (1 in-scope + 1 foreign unit) MUST exit 2 under default --match.
                mixed_db = d / 'mixed_compile_commands.json'
                mixed_db.write_text(json.dumps([
                    {'directory': str(d), 'file': str(src),
                     'arguments': ['cl.exe', '/c', '/W4', str(src)]},
                    {'directory': str(other), 'file': str(other_src),
                     'arguments': ['cl.exe', '/c', '/W4', str(other_src)]},
                ]), encoding='utf-8')
                code, _, txt = self._run(d, ['--database', str(mixed_db)])
                self.assertEqual(code, 2, txt)
                code, _, txt = self._run(d, ['--database', str(mixed_db), '--prune'])
                self.assertEqual(code, 2, txt)
                self.assertEqual(base.read_text(encoding='utf-8'), kept_base)

            # Partial compile database omitting an existing baselined .c file MUST refuse --prune and --accept with exit 2.
            other_local = kmd_dir / 'other.c'
            other_local.write_text(self.SIMPLE, encoding='utf-8')
            partial_db = d / 'partial_compile_commands.json'
            partial_db.write_text(json.dumps([
                {'directory': str(d), 'file': str(other_local),
                 'arguments': ['cl.exe', '/c', '/W4', str(other_local)]},
            ]), encoding='utf-8')
            for flag in ('--prune', '--accept'):
                code, _, txt = self._run(d, ['--database', str(partial_db), flag])
                self.assertEqual(code, 2, txt)
                self.assertEqual(base.read_text(encoding='utf-8'), kept_base)


if __name__ == '__main__':
    unittest.main()
