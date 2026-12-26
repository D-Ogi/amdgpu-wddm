# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Controls of the code-duplication ratchet gate (code_duplication.py)."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import code_duplication  # noqa: E402

OUT = os.environ.get('BC250_TEST_OUT') or None

# >= 130 normalized tokens and >= 18 lines so CLI ratchet tests run with the real defaults (120 / 12).
SAMPLE_FN_A = """\
int compute_a(int x, int y, int z) {
    int total = 0;
    int bias = x + y - z;
    if (x > 0) {
        for (int i = 0; i < y; ++i) {
            if ((i & 1) == 0) {
                total += x * i + z + bias;
            } else {
                total -= x + i - z - bias;
            }
            if (total > 100) {
                total -= x + 3;
            } else if (total < -100) {
                total += y + 5;
            }
        }
    }
    if (total < 0) {
        return -total + bias;
    }
    return total + 1;
}
"""

SAMPLE_FN_B_RENAMED = """\
int compute_b(int alpha, int beta, int gamma) {
    /* Renamed identifiers and changed literals: still a structural clone. */
    int acc = 42;
    int offset = alpha + beta - gamma;
    if (alpha > 7) {
        for (int k = 0; k < beta; ++k) {
            if ((k & 3) == 0) {
                acc += alpha * k + gamma + offset;
            } else {
                acc -= alpha + k - gamma - offset;
            }
            if (acc > 200) {
                acc -= alpha + 9;
            } else if (acc < -200) {
                acc += beta + 11;
            }
        }
    }
    if (acc < 9) {
        return -acc + offset;
    }
    return acc + 99;
}
"""

SAMPLE_DISTINCT = """\
int unrelated_fn(const char *name) {
    if (!name) return -1;
    int len = 0;
    while (name[len] != '\\0') {
        len++;
    }
    return len;
}
"""


class CodeDuplicationTests(unittest.TestCase):
    def _run(self, root, baseline, out_dir, extra=()):
        argv = ['--root', str(root), '--baseline', str(baseline), '--out', str(out_dir), *extra]
        out_buf = io.StringIO()
        err_buf = io.StringIO()
        with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
            code = code_duplication.main(argv)
        rep_path = Path(out_dir) / 'report.json'
        report = json.loads(rep_path.read_text(encoding='utf-8')) if rep_path.is_file() else {}
        return code, report, out_buf.getvalue() + err_buf.getvalue()

    def test_renamed_clone_fails_ratchet_and_survives_line_shift(self):
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            baseline = Path(tmp) / 'baseline.txt'
            out_dir = Path(tmp) / 'out'

            # Clean: two distinct functions produce zero duplicated pairs.
            (kmd / 'a.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'b.c').write_text(SAMPLE_DISTINCT, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual((code, rep['pairs'], rep['new']), (0, 0, 0), txt)

            # Plant a renamed copy-paste clone -> strict mode fails, advisory warns with exit 0.
            (kmd / 'b.c').write_text(SAMPLE_FN_B_RENAMED, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir, ['--advisory'])
            self.assertEqual(code, 0, txt)
            self.assertEqual((rep['pairs'], rep['new']), (1, 1), txt)
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual(code, 1, txt)
            self.assertEqual(rep['new'], 1, txt)

            # Accept into baseline, verify post-accept report.json shows 0 new / 0 lower,
            # attach a hand-written reason, and shift lines above the clone.
            code, rep, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual((code, rep['new'], rep['lower']), (0, 0, 0), txt)
            lines = baseline.read_text(encoding='utf-8').splitlines()
            updated = [ln + '\tintentional test reason' if not ln.startswith('#') and ln.strip() else ln
                       for ln in lines]
            baseline.write_text('\n'.join(updated) + '\n', encoding='utf-8', newline='\n')

            (kmd / 'a.c').write_text('\n\n// Added lines above\n\n' + SAMPLE_FN_A, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual((code, rep['pairs'], rep['new']), (0, 1, 0), txt)

            # Verify hand-written reason survives --accept rewrite and --prune lowering.
            code, _, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual(code, 0, txt)
            self.assertIn('intentional test reason', baseline.read_text(encoding='utf-8'))

            # Bump baseline token cap +20 manually so --prune lowers it while keeping the reason.
            orig_rows, _ = code_duplication.read_baseline(baseline)
            orig_tok = next(iter(orig_rows.values()))
            bumped = []
            for ln in baseline.read_text(encoding='utf-8').splitlines():
                if not ln.startswith('#') and ln.strip():
                    parts = ln.split('\t')
                    parts[0] = str(int(parts[0]) + 20)
                    ln = '\t'.join(parts)
                bumped.append(ln)
            baseline.write_text('\n'.join(bumped) + '\n', encoding='utf-8', newline='\n')
            code, rep, txt = self._run(root, baseline, out_dir, ['--prune'])
            self.assertEqual((code, rep['lower']), (0, 0), txt)
            rows, reasons = code_duplication.read_baseline(baseline)
            self.assertEqual(list(rows.values()), [orig_tok])
            self.assertEqual(list(reasons.values()), ['intentional test reason'])

            # Adding a third copy (c.c) causes --prune to fail and refuse rewriting the baseline.
            before_prune = baseline.read_text(encoding='utf-8')
            (kmd / 'c.c').write_text(SAMPLE_FN_B_RENAMED, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir, ['--prune'])
            self.assertEqual(code, 1, txt)
            self.assertIn('NEW', txt)
            self.assertEqual(baseline.read_text(encoding='utf-8'), before_prune)
            (kmd / 'c.c').unlink()

            # Deduplicate b.c -> passes with improvement note, and --prune removes the baseline entry.
            (kmd / 'b.c').write_text(SAMPLE_DISTINCT, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual((code, rep['pairs'], rep['lower']), (0, 0, 1), txt)
            code, _, txt = self._run(root, baseline, out_dir, ['--prune'])
            self.assertEqual(code, 0, txt)
            rows, _ = code_duplication.read_baseline(baseline)
            self.assertEqual(rows, {})

    def test_c_assignment_tokenized_and_plain_structs_ignored(self):
        norm, _, _ = code_duplication.tokenize('x.c', 'int x = 1; x = 2;')
        self.assertIn('=', norm)
        self.assertNotEqual(code_duplication.tokenize('x.c', 'a = b;')[0],
                            code_duplication.tokenize('x.c', 'uint32_t b;')[0])
        struct_a = 'typedef struct A {\n' + '\n'.join(f'    unsigned int field_{i};' for i in range(40)) + '\n} A;\n'
        struct_b = 'typedef struct B {\n' + '\n'.join(f'    unsigned long item_{i};' for i in range(40)) + '\n} B;\n'
        totals, _, details = code_duplication.find_duplication(
            [('driver/kmd/a.h', struct_a), ('compute/hip/b.h', struct_b)],
            min_tokens=40, min_lines=10,
        )
        self.assertEqual(totals, {})
        self.assertEqual(details, [])

    def test_csharp_verbatim_string_cpp_raw_string_and_if0_block(self):
        cs = 'string a = @"C:\\dir\\"; string b = @$"C:\\{x}\\"; string c = $@"D:\\{y}\\"; string d = "ok";'
        norm, _, _ = code_duplication.tokenize('a.cs', cs)
        self.assertEqual(
            norm,
            ['string', '$ID', '=', '$STR', ';', 'string', '$ID', '=', '$STR', ';',
             'string', '$ID', '=', '$STR', ';', 'string', '$ID', '=', '$STR', ';'],
        )

        cpp = "const char* s = R\"raw(line1\n#if 0\nline2)raw\";\nint x = 1'000 + 0xFF'00;\n"
        norm_cpp, _, lines_cpp = code_duplication.tokenize('a.cpp', cpp)
        self.assertEqual(norm_cpp[norm_cpp.index('int'):], ['int', '$ID', '=', '$NUM', '+', '$NUM', ';'])
        self.assertEqual(lines_cpp[norm_cpp.index('int')], 4)

        # #if 0 ... #else ... #endif preserves live #else branch.
        if0_else = '#if 0\nint dead = 1;\n#else\nint live = 2;\n#endif\n'
        self.assertEqual(code_duplication.tokenize('a.c', if0_else)[0], ['int', '$ID', '=', '$NUM', ';', '#', '$ID'])

        # #if 0 || defined(FOO) is a live condition and must NOT be stripped.
        if0_or = '#if 0 || defined(FOO)\nint live = 2;\n#endif\n'
        self.assertIn('int', code_duplication.tokenize('a.c', if0_or)[0])

        # #if 0 inside a /* ... */ block comment must NOT blank subsequent live code.
        if0_cmt = '/*\n#if 0\n*/\nint live = 2;\n'
        self.assertEqual(code_duplication.tokenize('a.c', if0_cmt)[0], ['int', '$ID', '=', '$NUM', ';'])

        # Spaced '# if 0 ... # endif' is stripped even without a spaceless '#if' in the file.
        if0_spaced = '# if 0\nint dead = 1;\n# endif\nint ok = 1;\n'
        self.assertEqual(code_duplication.tokenize('a.h', if0_spaced)[0], ['int', '$ID', '=', '$NUM', ';'])

        # C++14 digit separator before /* #if 0 */ or R"raw(#if 0)raw" must not eat the opener.
        sep_cmt = "int x = 1'000; /*\n#if 0\n*/\nint live = 2;\n"
        self.assertEqual(
            code_duplication.tokenize('a.cpp', sep_cmt)[0],
            ['int', '$ID', '=', '$NUM', ';', 'int', '$ID', '=', '$NUM', ';'],
        )
        sep_raw = "int x = 1'000; const char* s = R\"raw(\n#if 0\n)raw\";\nint live = 2;\n"
        norm_sr = code_duplication.tokenize('a.cpp', sep_raw)[0]
        self.assertEqual(norm_sr[-5:], ['int', '$ID', '=', '$NUM', ';'])

        # Macro ending in 'R' before "(" must not open a fake C++ raw string and disable later #if 0 stripping.
        macro_r = 'const char* s = FMT_R"(%d";\n#if 0\nint dead = 1;\n#endif\nint live = 2;\n'
        norm_mr = code_duplication.tokenize('a.c', macro_r)[0]
        self.assertEqual(norm_mr[-5:], ['int', '$ID', '=', '$NUM', ';'])
        self.assertNotIn('dead', code_duplication.tokenize('a.c', macro_r)[1])

        # C++14/C23 binary literal digit separators must tokenize cleanly and not eat multi-line openers.
        bin_cmt = "int x = 0b1010'0101; /*\n#if 0\n*/\nint live = 0b10'01 | 0b11'00;\n"
        self.assertEqual(
            code_duplication.tokenize('a.cpp', bin_cmt)[0],
            ['int', '$ID', '=', '$NUM', ';', 'int', '$ID', '=', '$NUM', '|', '$NUM', ';'],
        )

        # #elif 0 stays disabled until a live #else, and /* #endif */ or raw strings inside #if 0 do not end skip.
        elif0 = '#if 0\nint dead1 = 1;\n#elif 0\nint dead2 = 2;\n#else\nint live = 3;\n#endif\n'
        self.assertEqual(code_duplication.tokenize('a.c', elif0)[0], ['int', '$ID', '=', '$NUM', ';', '#', '$ID'])
        cmt_endif = '#if 0\n/*\n#endif\n*/\nint still_dead = 1;\n#endif\nint live = 2;\n'
        self.assertEqual(code_duplication.tokenize('a.c', cmt_endif)[0], ['int', '$ID', '=', '$NUM', ';'])
        raw_endif = '#if 0\nconst char* s = R"(\n#endif\n)";\nint still_dead = 1;\n#endif\nint live = 2;\n'
        self.assertEqual(code_duplication.tokenize('a.cpp', raw_endif)[0], ['int', '$ID', '=', '$NUM', ';'])
        # Block comments opened on #else/#endif exit lines stay synchronized for the tokenizer.
        else_cmt = '#if 0\nint dead = 1;\n#else /* start\n#if 0\n*/\nint live = 2;\n#endif\n'
        self.assertEqual(code_duplication.tokenize('a.c', else_cmt)[0], ['int', '$ID', '=', '$NUM', ';', '#', '$ID'])
        endif_cmt = '#if 0\nint dead = 1;\n#endif /* start\ncomment line\n*/\nint live = 2;\n'
        self.assertEqual(code_duplication.tokenize('a.c', endif_cmt)[0], ['int', '$ID', '=', '$NUM', ';'])

    def test_self_clone_and_lexicographical_pair_order(self):
        totals, _, _ = code_duplication.find_duplication(
            [('tools/win/z.c', SAMPLE_FN_A), ('compute/hip/a.c', SAMPLE_FN_B_RENAMED)],
        )
        self.assertEqual(list(totals.keys()), [('compute/hip/a.c', 'tools/win/z.c')])

        self_totals, _, _ = code_duplication.find_duplication(
            [('driver/kmd/self.c', SAMPLE_FN_A + '\n' + SAMPLE_FN_B_RENAMED)],
        )
        self.assertEqual(list(self_totals.keys()), [('driver/kmd/self.c', 'driver/kmd/self.c')])
        self.assertGreaterEqual(self_totals[('driver/kmd/self.c', 'driver/kmd/self.c')], 240)

    def test_generated_foreign_and_test_files_excluded_by_default(self):
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            gen_dir = root / 'tools' / 'win' / 'x' / 'gen'
            test_dir = kmd / 'test'
            origin_dir = root / 'tools' / 'quality' / 'licence_origin'
            for d in (kmd, gen_dir, test_dir, origin_dir):
                d.mkdir(parents=True)
            (kmd / 'a.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'vendor.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'x.generated.h').write_text(SAMPLE_FN_A, encoding='utf-8')
            (gen_dir / 'shader.h').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'ray-program.h').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'gen.h').write_text('/* Generated by script. DO NOT EDIT. */\n' + SAMPLE_FN_A,
                                       encoding='utf-8')
            (test_dir / 'a_test.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (origin_dir / 'main.json').write_text(json.dumps({
                'files': {'driver/kmd/vendor.c': {'state': 'tracked', 'class': 'foreign'}},
            }), encoding='utf-8')
            files = code_duplication.collect_files(root)
            self.assertEqual([f[0] for f in files], ['driver/kmd/a.c'])

            # --include-tests includes test_dir/a_test.c but MUST still exclude /obj/ and /generated/ under test/.
            test_obj = test_dir / 'obj'
            test_gen = test_dir / 'generated'
            test_obj.mkdir(parents=True)
            test_gen.mkdir(parents=True)
            (test_obj / 'junk.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (test_gen / 'auto.h').write_text(SAMPLE_FN_A, encoding='utf-8')
            with_tests = [f[0] for f in code_duplication.collect_files(root, include_tests=True)]
            self.assertEqual(with_tests, ['driver/kmd/a.c', 'driver/kmd/test/a_test.c'])

    def test_powershell_clone_detected(self):
        ps_a = """\
function Invoke-Alpha($Items, $Limit) {
    $acc = 0
    foreach ($it in $Items) {
        if ($it -gt $Limit) {
            $acc += $it - $Limit
        } elseif ($it -eq $Limit) {
            $acc += 1
        } else {
            $acc -= 1
        }
    }
    if ($acc -lt 0) { return 0 }
    return $acc
}
"""
        ps_b = """\
function Invoke-Beta($List, $Cap) {
    # Comment ignored
    $sum = 5
    foreach ($elem in $List) {
        if ($elem -gt $Cap) {
            $sum += $elem - $Cap
        } elseif ($elem -eq $Cap) {
            $sum += 2
        } else {
            $sum -= 3
        }
    }
    if ($sum -lt 1) { return 1 }
    return $sum
}
"""
        totals, _, _ = code_duplication.find_duplication(
            [('tools/release/a.ps1', ps_a), ('tools/release/b.ps1', ps_b)],
            min_tokens=40, min_lines=8,
        )
        self.assertEqual(list(totals.keys()), [('tools/release/a.ps1', 'tools/release/b.ps1')])

        # Empty here-string and multi-line single-quoted string keep subsequent code tokenized and line numbers accurate.
        ps_str = '@"\n"@\n$x = 1\n$s = \'line1\nline2\'\n$y = 2\n'
        norm_ps, _, lines_ps = code_duplication.tokenize('t.ps1', ps_str)
        self.assertEqual(norm_ps, ['$STR', '$ID', '=', '$NUM', '$ID', '=', '$STR', '$ID', '=', '$NUM'])
        self.assertEqual(lines_ps[-3], 6)

    def test_static_data_table_ignored(self):
        table = 'static const int t[] = {\n' + '\n'.join(
            f'    {{ {i}, {i+1}, {i+2}, {i+3}, {i+4}, {i+5} }},' for i in range(24)
        ) + '\n};\n'
        totals, _, _ = code_duplication.find_duplication(
            [('driver/kmd/t1.c', table), ('driver/kmd/t2.c', table)],
            min_tokens=40, min_lines=8,
        )
        self.assertEqual(totals, {})

    def test_invalid_thresholds_nondefault_writes_and_bad_baseline_rejected(self):
        with self.assertRaises(ValueError):
            code_duplication.find_duplication([], min_tokens=0, min_lines=10)
        with self.assertRaises(ValueError):
            code_duplication.find_duplication([], min_tokens=10, min_lines=0)
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            (kmd / 'a.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'b.c').write_text(SAMPLE_FN_B_RENAMED, encoding='utf-8')
            baseline = Path(tmp) / 'baseline.txt'
            baseline.write_text('260\tdriver/kmd/a.c\tdriver/kmd/b.c\tsum\n', encoding='utf-8')
            orig = baseline.read_text(encoding='utf-8')

            # Missing root and empty root must return exit 2 and never wipe the baseline on --prune.
            code, _, _ = self._run(Path(tmp) / 'missing', baseline, Path(tmp) / 'out1', ['--prune'])
            self.assertEqual(code, 2)
            self.assertEqual(baseline.read_text(encoding='utf-8'), orig)
            empty_root = Path(tmp) / 'empty'
            empty_root.mkdir()
            code, _, _ = self._run(empty_root, baseline, Path(tmp) / 'out2', ['--prune'])
            self.assertEqual(code, 2)
            self.assertEqual(baseline.read_text(encoding='utf-8'), orig)

            # Non-default thresholds or --include-tests MUST be refused on --accept and --prune (exit 2).
            for extra in (
                ['--min-tokens', '60', '--accept'],
                ['--min-tokens', '60', '--prune'],
                ['--min-lines', '6', '--accept'],
                ['--min-lines', '6', '--prune'],
                ['--include-tests', '--accept'],
                ['--include-tests', '--prune'],
            ):
                code, _, txt = self._run(root, baseline, Path(tmp) / 'out_bad', extra)
                self.assertEqual(code, 2, f'expected exit 2 for {extra}, got {code}: {txt}')
                self.assertEqual(baseline.read_text(encoding='utf-8'), orig)

            # Malformed, duplicate, and <= 0 baseline entries must raise ValueError.
            for bad in (
                'bad-line\n',
                '120\ta.c\n',
                '0\ta.c\tb.c\tsum\n',
                '-5\ta.c\tb.c\tsum\n',
                '120\ta.c\tb.c\tsum\n120\ta.c\tb.c\tsum\n',
            ):
                p = Path(tmp) / 'bad.txt'
                p.write_text(bad, encoding='utf-8')
                with self.assertRaises(ValueError):
                    code_duplication.read_baseline(p)

    def test_known_clone_growth_in_tokens_fails_ratchet(self):
        """Extending an already-baselined clone with more duplicated lines must fail."""
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            baseline = Path(tmp) / 'baseline.txt'
            out_dir = Path(tmp) / 'out'

            (kmd / 'a.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'b.c').write_text(SAMPLE_FN_B_RENAMED, encoding='utf-8')
            code, _, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual(code, 0, txt)

            # Grow the same clone by appending extra shared logic inside both functions (+50+ tokens > tolerance).
            extra = """\
    if (total > 10) {
        for (int j = 0; j < z; ++j) {
            total += j * 3;
        }
    }
    return total + 1;
}
"""
            extra_b = """\
    if (acc > 20) {
        for (int m = 0; m < gamma; ++m) {
            acc += m * 5;
        }
    }
    return acc + 99;
}
"""
            grown_a = SAMPLE_FN_A.replace('    return total + 1;\n}\n', extra)
            grown_b = SAMPLE_FN_B_RENAMED.replace('    return acc + 99;\n}\n', extra_b)
            (kmd / 'a.c').write_text(grown_a, encoding='utf-8')
            (kmd / 'b.c').write_text(grown_b, encoding='utf-8')

            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual(code, 1, txt)
            self.assertEqual(rep['new'], 1, txt)

    def test_editing_middle_of_long_and_periodic_clones_passes_without_false_new(self):
        """Inserting a statement in the middle of a long clone or periodic assignment block must never fail as NEW."""
        # 1. Long two-half clone split in the middle.
        half = (
            '    for (int i = 0; i < b; ++i) {\n'
            '        if ((i & 1) == 0) { s += a * i + b; }\n'
            '        else { s -= a + i - b; }\n'
            '        if (s > 10) { s -= a + 3; }\n'
            '        if (s < -10) { s += b + 5; }\n'
            '        if (s == 0) { s ^= a + i; }\n'
            '        if (s > 50) { s -= 7; }\n'
            '        if (s < -50) { s += 9; }\n'
            '        s += (i & 3) ? a : b;\n'
            '        s -= (i & 7) ? 1 : 2;\n'
            '        if (s > 90) { s -= 11; }\n'
            '        if (s < -90) { s += 13; }\n'
            '    }\n'
        )
        long_fn = 'int big(int a, int b) {\n    int s = a + b;\n' + half + '    s ^= a;\n' + half + '    return s;\n}\n'
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            baseline = Path(tmp) / 'baseline.txt'
            out_dir = Path(tmp) / 'out'

            (kmd / 'a.c').write_text(long_fn, encoding='utf-8')
            (kmd / 'b.c').write_text(long_fn.replace('big', 'big_b'), encoding='utf-8')
            code, _, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual(code, 0, txt)
            before_rows, _ = code_duplication.read_baseline(baseline)
            pair = ('driver/kmd/a.c', 'driver/kmd/b.c')
            self.assertIn(pair, before_rows)

            edited_b = long_fn.replace('big', 'big_b').replace(
                '    s ^= a;\n',
                '    zz ? 1 : 2;\n',
            )
            (kmd / 'b.c').write_text(edited_b, encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual((code, rep['new'], rep['lower']), (0, 0, 1), txt)

            code, _, txt = self._run(root, baseline, out_dir, ['--prune'])
            self.assertEqual(code, 0, txt)
            after_rows, _ = code_duplication.read_baseline(baseline)
            self.assertLess(after_rows[pair], before_rows[pair])

        # 2. Periodic assignment run inside one file (the exact pattern where maximal-match sums jumped upward).
        periodic_lines = ['void copy_tbl(struct T *out, const struct T *src) {']
        for idx in range(80):
            periodic_lines.append(f'    out->f{idx} = src->f{idx};')
        periodic_lines.append('}\n')
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            baseline = Path(tmp) / 'baseline.txt'
            out_dir = Path(tmp) / 'out'
            (kmd / 'tbl.c').write_text('\n'.join(periodic_lines), encoding='utf-8')
            code, _, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual(code, 0, txt)

            # Break the middle of the periodic run -> MUST pass with 0 new!
            edited_lines = periodic_lines[:40] + ['    zz ? 1 : 2;'] + periodic_lines[40:]
            (kmd / 'tbl.c').write_text('\n'.join(edited_lines), encoding='utf-8')
            code, rep, txt = self._run(root, baseline, out_dir)
            self.assertEqual((code, rep['new']), (0, 0), txt)

    def test_compare_tolerance_applies_only_to_baselined_pairs(self):
        k = ('a.c', 'b.c')
        # New pair (allow == 0) has zero tolerance.
        new, lower = code_duplication.compare({k: 1}, {})
        self.assertEqual(new, {k: (1, 0)})
        self.assertEqual(lower, {})

        # Baselined pair absorbs small edge jitter <= PAIR_TOLERANCE without flagging NEW or lower.
        new, lower = code_duplication.compare({k: 500 + code_duplication.PAIR_TOLERANCE}, {k: 500})
        self.assertEqual(new, {})
        self.assertEqual(lower, {})

        # Exceeding PAIR_TOLERANCE fails strictly as NEW.
        new, lower = code_duplication.compare({k: 500 + code_duplication.PAIR_TOLERANCE + 1}, {k: 500})
        self.assertEqual(new, {k: (500 + code_duplication.PAIR_TOLERANCE + 1, 500)})
        self.assertEqual(lower, {})

        # Lower count passes and is reported as an improvement.
        new, lower = code_duplication.compare({k: 499}, {k: 500})
        self.assertEqual(new, {})
        self.assertEqual(lower, {k: (499, 500)})

    def test_exact_covered_counts_for_pair_merge_and_self_overlap(self):
        # 1. Exact 2 * N covered tokens across a pair catches broken interval merging and single-file counting.
        norm_a, _, _ = code_duplication.tokenize('driver/kmd/a.c', SAMPLE_FN_A)
        self.assertGreater(len(norm_a), code_duplication.DEFAULT_MIN_TOKENS)
        totals, _, _ = code_duplication.find_duplication([
            ('driver/kmd/a.c', SAMPLE_FN_A),
            ('driver/kmd/b.c', SAMPLE_FN_B_RENAMED),
        ])
        self.assertEqual(totals, {('driver/kmd/a.c', 'driver/kmd/b.c'): 2 * len(norm_a)})

        # 2. Self-pair with 30-token period P repeated 3 times + 12-token prefix (102 tokens total, W=42):
        #    window starts at 0, 30, 60; middle start 30 overlaps both 0 and 60 (< 42 away) and must be excluded,
        #    leaving [0, 42) U [60, 102) = 84 covered tokens (not 102).
        p_block = '\n'.join([
            'r0 = c0 + 1;',
            'r1 = c1 - 2;',
            'r2 = c2 * 3;',
            'r3 = c3 & 4;',
            'r4 = c4 | 5;',
        ])
        p_prefix = '\n'.join(['r0 = c0 + 1;', 'r1 = c1 - 2;'])
        src = p_block + '\n' + p_block + '\n' + p_block + '\n' + p_prefix + '\n'
        norm_s, _, _ = code_duplication.tokenize('driver/kmd/self_gap.c', src)
        self.assertEqual(len(norm_s), 102)
        self_tot, _, _ = code_duplication.find_duplication(
            [('driver/kmd/self_gap.c', src)], min_tokens=42, min_lines=4,
        )
        self.assertEqual(self_tot, {('driver/kmd/self_gap.c', 'driver/kmd/self_gap.c'): 84})

    def test_prune_never_raises_cap_within_tolerance(self):
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            root = Path(tmp) / 'repo'
            kmd = root / 'driver' / 'kmd'
            kmd.mkdir(parents=True)
            baseline = Path(tmp) / 'baseline.txt'
            out_dir = Path(tmp) / 'out'
            (kmd / 'a.c').write_text(SAMPLE_FN_A, encoding='utf-8')
            (kmd / 'b.c').write_text(SAMPLE_FN_B_RENAMED, encoding='utf-8')

            code, _, txt = self._run(root, baseline, out_dir, ['--accept'])
            self.assertEqual(code, 0, txt)
            pair = ('driver/kmd/a.c', 'driver/kmd/b.c')
            orig_cap = code_duplication.read_baseline(baseline)[0][pair]
            lowered_cap = orig_cap - 10
            # Lower baseline cap by 10 so current total sits inside PAIR_TOLERANCE (12) above cap.
            lines = []
            for ln in baseline.read_text(encoding='utf-8').splitlines():
                if not ln.startswith('#') and ln.strip():
                    parts = ln.split('\t')
                    parts[0] = str(lowered_cap)
                    ln = '\t'.join(parts)
                lines.append(ln)
            baseline.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')

            code, rep, txt = self._run(root, baseline, out_dir, ['--prune'])
            self.assertEqual((code, rep['new']), (0, 0), txt)
            after_cap = code_duplication.read_baseline(baseline)[0][pair]
            self.assertEqual(after_cap, lowered_cap)

    def test_low_token_diversity_repetitive_assignments_ignored(self):
        # >= 120 tokens, >= 12 lines, and >= 6 '=' logic tokens, but only 6 distinct raw tokens (< 10).
        rep = ''.join('a = 1; b = 0;\n' for _ in range(20))
        totals, _, _ = code_duplication.find_duplication([
            ('driver/kmd/r1.c', rep),
            ('driver/kmd/r2.c', rep),
        ])
        self.assertEqual(totals, {})


if __name__ == '__main__':
    unittest.main()
