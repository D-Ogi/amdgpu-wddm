# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of kmd_unreached.py with small object files and maps that the test writes."""
import contextlib
import io
import json
import pathlib
import struct
import tempfile
import unittest

import kmd_unreached as gate

EXTERNAL, STATIC = 2, 3


def object_file(functions, machine=gate.AMD64):
    """A COFF object with one symbol a function: (name, storage class). One data symbol and one import come first."""
    symbols, strings = b'', b''
    for name, storage, section, kind in [('data', EXTERNAL, 1, 0), ('Import', EXTERNAL, 0, gate.FUNCTION)] + [
            (n, s, 1, gate.FUNCTION) for n, s in functions]:
        raw = name.encode()
        if len(raw) > 8:
            raw, strings = struct.pack('<II', 0, 4 + len(strings)), strings + raw + b'\0'
        # One auxiliary record follows each symbol, as cl.exe writes for a section symbol. The reader must skip it.
        symbols += raw.ljust(8, b'\0') + struct.pack('<IhHBB', 0, section, kind, storage, 1) + b'\xff' * 18
    header = struct.pack('<HHIIIHH', machine, 1, 0, 20, len(symbols) // 18, 0, 0)
    return header + symbols + struct.pack('<I', 4 + len(strings)) + strings


class KmdUnreached(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.repo = pathlib.Path(temp.name).resolve()
        self.out, self.baseline = self.repo / 'out', self.repo / 'baseline.txt'
        self.sources = {'a': 'void DriverEntry(void) { }\nvoid Dropped(void) { }\nstatic void Same(void) { }\n',
                        'b': 'static void Same(void) { }\nvoid AVeryLongName(void) { }\n'}
        for name, text in self.sources.items():
            (self.repo / f'{name}.c').write_text(text, encoding='utf-8')
        self.objects = {'a': [('DriverEntry', EXTERNAL), ('Dropped', EXTERNAL), ('Same', STATIC), ('FromHeader', STATIC)],
                        'b': [('Same', STATIC), ('AVeryLongName', EXTERNAL)]}
        self.linked, self.statics = [('DriverEntry', 'a'), ('AVeryLongName', 'b')], [('Same', 'b')]
        for flavour in gate.FLAVOURS:
            self.write(flavour, self.linked)

    def write(self, flavour, linked, machine=gate.AMD64, statics=None, data=()):
        build = self.out / flavour
        (build / 'obj').mkdir(parents=True, exist_ok=True)
        (build / 'compile_commands.json').write_text(json.dumps(
            [{'file': str(self.repo / f'{n}.c')} for n in self.sources]), encoding='utf-8')
        for name, functions in self.objects.items():
            (build / 'obj' / f'{name}.obj').write_bytes(object_file(functions, machine))
        line = ' 0001:{:08x}       {:<26} {:016x} {}   {}.obj\n'
        rows = lambda pairs, mark='f': ''.join(line.format(i * 16, name, 0x140001000 + i * 16, mark, obj)
                                               for i, (name, obj) in enumerate(pairs))
        (build / 'bc250kmd.map').write_text(
            ' bc250kmd\n\n  Address         Publics by Value              Rva+Base               Lib:Object\n\n'
            + rows(linked) + rows(data, ' ') + '\n entry point at        0001:00000000\n\n Static symbols\n\n'
            + rows(self.statics if statics is None else statics), encoding='utf-8')

    def run_gate(self, *options):
        text = io.StringIO()
        with contextlib.redirect_stdout(text):
            code = gate.main(['--repo', str(self.repo), '--out', str(self.out), '--baseline', str(self.baseline),
                              '--no-build', *options])
        return code, text.getvalue()

    def test_a_function_outside_the_map_fails(self):
        code, text = self.run_gate()
        self.assertEqual(code, 1)
        self.assertIn('FAIL: a.c: nothing in the driver reaches Dropped.', text)
        self.assertNotIn('AVeryLongName', text)
        self.assertNotIn('Import', text)

    def test_a_static_function_needs_its_own_object_in_the_map(self):
        text = self.run_gate()[1]
        self.assertIn('FAIL: a.c: nothing in the driver reaches Same.', text)
        self.assertNotIn('b.c', text)

    def test_a_function_from_a_header_is_counted_and_not_judged(self):
        text = self.run_gate()[1]
        self.assertNotIn('FromHeader', text)
        self.assertIn('2 unreached function(s), 2 new, 0 note(s), 1 from headers not judged', text)

    def test_one_flavour_that_reaches_the_function_is_enough(self):
        self.write('lab', self.linked + [('Dropped', 'a')], statics=[('Same', 'a'), ('Same', 'b')])
        self.assertEqual(self.run_gate()[0], 0)

    def test_a_live_static_or_variable_of_the_same_name_hides_nothing(self):
        for flavour in gate.FLAVOURS:
            self.write(flavour, self.linked, statics=[('Same', 'a'), ('Same', 'b'), ('Dropped', 'b')],
                       data=[('Dropped', 'b')])
        self.assertIn('FAIL: a.c: nothing in the driver reaches Dropped.', self.run_gate()[1])

    def test_a_call_is_not_a_definition(self):
        (self.repo / 'a.c').write_text(
            self.sources['a'] + 'void Caller(void) { if (FromHeader()) { FromHeader(); } }\n'
            '/* static int FromHeader(void) { */\n', encoding='utf-8')
        self.assertNotIn('FromHeader', self.run_gate()[1])

    def test_definitions(self):
        self.assertEqual(gate.definitions('''
            _Use_decl_annotations_ NTSTATUS First(_In_reads_(Count) const int* A, ULONG Count)
            {
                char c = '('; const char* s = ") {"; /* No(1) { */
                while (Call(A)) { }  // Neither(2) {
            }
            #define MACRO(x) (x)
            static __inline int Second(void)   /* a comment */
            { return MACRO(1); }
            int Declared(void);
            ''') - {'while'}, {'First', 'Second'})

    def test_the_baseline_accepts_and_keeps_its_reasons(self):
        self.baseline.write_text('# head\na.c\tDropped\tprepared part\na.c\tGone\told\n', encoding='utf-8')
        self.assertEqual(self.run_gate()[0], 1)
        self.assertEqual(self.run_gate('--accept')[0], 0)
        code, text = self.run_gate()
        self.assertEqual(code, 0)
        self.assertIn('note: a.c: Gone is reached now, or is gone.', text)
        self.assertEqual(self.run_gate('--prune')[0], 0)
        self.assertEqual(self.baseline.read_text(encoding='utf-8'), '# head\na.c\tDropped\tprepared part\na.c\tSame\n')

    def test_prune_does_not_accept_a_new_function(self):
        self.baseline.write_text('a.c\tSame\n', encoding='utf-8')
        self.assertEqual(self.run_gate('--prune')[0], 0)
        self.assertEqual(self.run_gate()[0], 1)

    def test_builds_that_cannot_be_judged_fail(self):
        self.assertEqual(self.run_gate('--accept')[0], 0)
        self.assertEqual(self.run_gate()[0], 0)
        self.write('lab', self.linked[1:])
        self.assertIn('does not have DriverEntry', self.run_gate()[1])
        self.write('lab', self.linked, machine=0)
        self.assertIn('not a plain x64 object file', self.run_gate()[1])
        self.write('lab', self.linked)
        for name, content in (('obj/a.obj', b'\x64\x86\x01'), ('compile_commands.json', b'{'),
                              ('compile_commands.json', b'[]')):
            path = self.out / 'lab' / name
            good = path.read_bytes()
            path.write_bytes(content)
            code, text = self.run_gate()
            self.assertEqual(code, 1, name)
            self.assertIn('kmd-unreached: FAIL, ', text)
            path.write_bytes(good)
        (self.out / 'lab/obj/b.obj').unlink()
        code, text = self.run_gate()
        self.assertEqual(code, 1)
        self.assertIn('no object file for b.c', text)

    def test_the_build_gets_its_options_and_a_failed_build_fails(self):
        script = self.repo / 'driver/kmd/build.ps1'
        script.parent.mkdir(parents=True)
        head = 'param($Kits, $Out, $Flavour, [switch]$CompileOnly)\n'
        args = ['--repo', str(self.repo), '--out', str(self.out), '--baseline', str(self.baseline), '--kits', str(self.repo)]
        for tail, code, expected in (('"$env:_CL_ $env:_LINK_ $CompileOnly" | Set-Content "$Out/seen.txt"', 1, '2 new'),
                                     ('Write-Host "broken here"; exit 3', 1, 'the build failed: release')):
            script.write_text(head + tail + '\n', encoding='utf-8')
            text = io.StringIO()
            with contextlib.redirect_stdout(text):
                self.assertEqual(gate.main(args), code)
            self.assertIn(expected, text.getvalue())
        self.assertIn('broken here', text.getvalue())
        for flavour in gate.FLAVOURS:
            self.assertEqual((self.out / flavour / 'seen.txt').read_text().strip(), '/Ob0 /OPT:NOICF True')


if __name__ == '__main__':
    unittest.main()
