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
from unittest import mock

import kmd_unreached as gate
import unreached

EXTERNAL, STATIC = 2, 3
HEADER, DEBUG = 20, 60  # the places of the section header and of .debug$S in an object that is not /bigobj
CONTROL = gate.GATE.control  # the function nothing calls, which every build must drop


def line_tables(files):
    """A .debug$S section for (number of a symbol, source file), and its relocations."""
    names, table, lines, relocations = b'\0', b'', b'', b''
    part = lambda kind, data: struct.pack('<II', kind, len(data)) + data.ljust(len(data) + 3 & ~3, b'\0')
    for symbol, file in files:
        at = 4 + len(lines) + 8
        relocations += struct.pack('<IIH', at, symbol, unreached.SECREL) + struct.pack('<IIH', at + 4, symbol, 0xa)
        lines += part(unreached.LINES, struct.pack('<IHHIIII', 0, 0, 0, 16, len(table), 0, 12))
        table += struct.pack('<IBBxx', len(names), 0, 0)
        names += file.encode() + b'\0'
    return struct.pack('<I', 4) + lines + part(unreached.FILES, table) + part(unreached.STRINGS, names), relocations


def object_file(functions, machine=unreached.AMD64, bigobj=False, many=False):
    """A COFF object with one symbol a function: (name, storage class, source file or None). One data symbol and one
    import come first. many: the number of relocations is in the first one, as in a section with more than 65534."""
    symbols, strings, files = b'', b'', []
    for i, (name, storage, section, code, file) in enumerate(
            [('data', EXTERNAL, 1, 0, None), ('Import', EXTERNAL, 0, unreached.FUNCTION, None)]
            + [(n, s, 1, unreached.FUNCTION, f) for n, s, f in functions]):
        raw = name.encode()
        if len(raw) > 8:
            raw, strings = struct.pack('<II', 0, 4 + len(strings)), strings + raw + b'\0'
        # One auxiliary record follows each symbol, as cl.exe writes for a section symbol. The reader must skip it.
        symbols += raw.ljust(8, b'\0') + struct.pack('<IiHBB' if bigobj else '<IhHBB', 0, section, code, storage, 1)
        symbols += b'\xff' * (20 if bigobj else 18)
        if file:
            files.append((2 * i, str(file)))
    debug, relocations = line_tables(files)
    if many:
        relocations = struct.pack('<IIH', len(relocations) // 10 + 1, 0, 0) + relocations
    number, flags = (0xffff, unreached.MANY_RELOCATIONS) if many else (len(relocations) // 10, 0)
    start = (56 if bigobj else 20) + 40
    end = start + len(debug)
    table = end + len(relocations)
    if bigobj:
        header = struct.pack('<HHHH4x16s16xIII', 0, 0xffff, 2, machine, unreached.BIGOBJ, 1, table, len(symbols) // 20)
    else:
        header = struct.pack('<HHIIIHH', machine, 1, 0, table, len(symbols) // 18, 0, 0)
    section = struct.pack('<8s8xIII4xHHI', b'.debug$S', len(debug), start, end, number, 0, flags)
    return header + section + debug + relocations + symbols + struct.pack('<I', 4 + len(strings)) + strings


def changed(data, at, value):
    return data[:at] + struct.pack('<I', value) + data[at + 4:]


class KmdUnreached(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.repo = pathlib.Path(temp.name).resolve()
        self.out, self.baseline = self.repo / 'out', self.repo / 'baseline.txt'
        self.a, self.b = self.repo / 'a.c', self.repo / 'b.c'
        self.control = self.out / f'{CONTROL}.c'
        self.files = {'a': self.a, 'b': self.b, CONTROL: self.control}
        self.objects = {'a': [('DriverEntry', EXTERNAL, self.a), ('Dropped', EXTERNAL, self.a), ('Same', STATIC, self.a),
                              ('FromHeader', STATIC, self.repo / 'a.h')],
                        'b': [('Same', STATIC, self.b), ('AVeryLongName', EXTERNAL, self.b)],
                        CONTROL: [(CONTROL, EXTERNAL, self.control)]}
        self.linked, self.statics = [('DriverEntry', 'a'), ('AVeryLongName', 'b')], [('Same', 'b')]
        for flavour in unreached.FLAVOURS:
            self.write(flavour, self.linked)

    def write(self, flavour, linked, machine=unreached.AMD64, statics=None, data=()):
        build = self.out / flavour
        (build / 'obj').mkdir(parents=True, exist_ok=True)
        (build / 'compile_commands.json').write_text(json.dumps(
            [{'file': str(self.files[n])} for n in self.objects]), encoding='utf-8')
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

    def test_each_form_of_an_object_file_gives_the_same_answer(self):
        expected = self.run_gate()
        self.objects['a'][1] = ('Dropped', EXTERNAL, f'{self.repo}/x/../A.C')
        for bigobj, many in ((False, False), (False, True), (True, False), (True, True)):
            for flavour in unreached.FLAVOURS:
                (self.out / flavour / 'obj/a.obj').write_bytes(object_file(self.objects['a'], bigobj=bigobj, many=many))
            self.assertEqual(self.run_gate(), expected)
        # The flag alone does not say that the first relocation is a number.
        flag = changed(object_file(self.objects['a']), HEADER + 36, unreached.MANY_RELOCATIONS)
        for flavour in unreached.FLAVOURS:
            (self.out / flavour / 'obj/a.obj').write_bytes(flag)
        self.assertEqual(self.run_gate(), expected)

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
        for flavour in unreached.FLAVOURS:
            self.write(flavour, self.linked, statics=[('Same', 'a'), ('Same', 'b'), ('Dropped', 'b')],
                       data=[('Dropped', 'b')])
        self.assertIn('FAIL: a.c: nothing in the driver reaches Dropped.', self.run_gate()[1])

    def test_a_source_file_that_another_one_includes_is_judged_one_time(self):
        self.objects['b'].append(('Dropped', STATIC, self.a))
        for flavour in unreached.FLAVOURS:
            self.write(flavour, self.linked)
        self.assertIn('2 unreached function(s), 2 new, 0 note(s), 2 from headers not judged', self.run_gate()[1])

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

    def refused(self, expected):
        """The gate fails with the text, and --accept and --prune do not change the baseline then."""
        before = self.baseline.read_bytes()
        for options in ((), ('--accept',), ('--prune',)):
            code, text = self.run_gate(*options)
            self.assertEqual(code, 1, expected)
            self.assertIn('kmd-unreached: FAIL, ', text)
            self.assertIn(expected, text)
        self.assertEqual(self.baseline.read_bytes(), before)

    def test_builds_that_cannot_be_judged_fail(self):
        self.assertEqual(self.run_gate('--accept')[0], 0)
        self.assertEqual(self.run_gate()[0], 0)
        self.write('lab', self.linked[1:])
        self.refused('does not have DriverEntry')
        self.write('lab', self.linked, machine=0)
        self.refused('not a plain x64 object file')
        self.write('lab', self.linked)
        obj, commands = self.out / 'lab/obj/a.obj', self.out / 'lab/compile_commands.json'
        entry = ('DriverEntry', EXTERNAL, self.a)
        no_line_table = 'no line table with a full path for '
        good, big = object_file([entry]), object_file([entry], bigobj=True)
        many = object_file([entry], many=True)
        first = struct.unpack_from('<I', many, HEADER + 24)[0]  # the relocation that is a number
        short = object_file([entry, ('Short', EXTERNAL, self.a)])  # its name is not in the strings at the end
        for path, content, expected in (
                (obj, b'\x64\x86\x01', 'not a complete object file'),
                (obj, good[:-40], 'not a complete object file'),
                (obj, short[:-20], 'are not all there'),  # the strings and a part of the last symbol
                (obj, short[:-35] + b'\2' + short[-34:], 'the last symbol has more records'),
                (obj, changed(good, HEADER + 16, 1 << 20), 'are not all there'),  # the length of .debug$S
                (obj, changed(good, HEADER + 32, 0xffff), 'are not all there'),  # the number of relocations
                (obj, changed(many, first, 0), 'are not all there'),  # it counts the number too, so it is 1 or more
                (obj, changed(good, DEBUG, 0xdeadbeef), '.debug$S has version'),  # the version of .debug$S
                (obj, changed(good, DEBUG + 8, 1 << 20), 'are not all there'),  # the length of its first part
                (obj, changed(good, DEBUG + 8, 8), 'not a complete object file'),
                # Lines that start inside a function
                (obj, changed(good, DEBUG + 12, 4), no_line_table + 'DriverEntry'),
                (obj, changed(big, 4, unreached.AMD64 << 16 | 1), 'not a plain x64 object file'),  # another version
                (obj, changed(big, 12, 0), 'not a plain x64 object file'),  # another class
                (obj, object_file([('DriverEntry', EXTERNAL, self.repo / 'a.h')]), 'does not have DriverEntry'),
                (obj, object_file([entry, ('Dropped', EXTERNAL, None)]), no_line_table + 'Dropped'),
                (obj, object_file([entry, ('Dropped', EXTERNAL, '.\\a.c')]), no_line_table + 'Dropped'),
                (commands, b'{', 'not a compile database'), (commands, b'[]', 'no source file')):
            before = path.read_bytes()
            path.write_bytes(content)
            self.refused(expected)
            path.write_bytes(before)
        (self.out / 'lab/obj/b.obj').unlink()
        self.refused('no object file for b.c')

    def test_the_build_gets_its_options_and_a_failed_build_fails(self):
        script = self.repo / 'driver/kmd/build.ps1'
        script.parent.mkdir(parents=True)
        library = self.repo / 'driver/phoenix/tools/build_phoenix_lib.py'
        library.parent.mkdir(parents=True)
        library.write_text('import pathlib, sys\n'
                           'out = pathlib.Path(sys.argv[sys.argv.index("--out") + 1])\n'
                           'out.mkdir(parents=True, exist_ok=True)\n'
                           '(out / "nagi_phoenix.lib").write_bytes(b"")\n', encoding='utf-8')
        head = 'param($Kits, $Out, $Flavour, [switch]$CompileOnly, $ControlSource, $PhoenixLib)\n'
        args = ['--repo', str(self.repo), '--out', str(self.out), '--baseline', str(self.baseline), '--kits', str(self.repo)]
        seen = ('"$env:CL$env:LINK$env:_CL_ $env:_LINK_ $CompileOnly $(Split-Path -Leaf $ControlSource) '
                '$(if ($PhoenixLib) { Split-Path -Leaf $PhoenixLib } else { "none" })" | Set-Content "$Out/seen.txt"')
        caller = mock.patch.dict('os.environ', CL='/Od', LINK='/OPT:NOREF', _CL_='/Ob2',
                                 BC250_ROOT=str(self.repo.parent))
        for tail, code, expected in ((seen, 1, '2 new'),
                                     ('Write-Host "broken here"; exit 3', 1, 'the build failed: release')):
            script.write_text(head + tail + '\n', encoding='utf-8')
            text = io.StringIO()
            with contextlib.redirect_stdout(text), caller:
                self.assertEqual(gate.main(args), code)
            self.assertIn(expected, text.getvalue())
        self.assertIn('broken here', text.getvalue())
        for flavour, phoenix in (('release', 'none'), ('lab', 'nagi_phoenix.lib')):
            self.assertEqual((self.out / flavour / 'seen.txt').read_text().strip(),
                             f'/Ob0 /OPT:NOICF True {CONTROL}.c {phoenix}')
        self.assertIn(f'void {CONTROL}(void) {{ }}', self.control.read_text(encoding='utf-8'))

    def test_a_build_that_keeps_the_control_function_cannot_be_judged(self):
        self.baseline.write_text('a.c\tDropped\na.c\tSame\n', encoding='utf-8')
        self.assertEqual(self.run_gate()[0], 0)
        self.write('lab', self.linked + [(CONTROL, CONTROL)])
        self.refused('the linker did not drop the control function')


if __name__ == '__main__':
    unittest.main()
