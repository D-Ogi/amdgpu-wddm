# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Controls for the driver-state-settings gate (check_settings.py): every call form the kernel source uses is
read, a declaration is recognised positively, and an unresolved call fails instead of being skipped."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
GATE = HERE / 'check_settings.py'

CATALOG = {'values': [
    {'path': '', 'name': 'Known', 'kind': 'setting', 'type': 'dword', 'code': 1},
    {'path': '', 'name': 'Other', 'kind': 'setting', 'type': 'dword', 'code': 0},
    {'path': '', 'name': 'OverrideOnly', 'kind': 'setting', 'type': 'dword', 'code': None},
    {'path': '', 'name': 'Rec', 'kind': 'record', 'type': 'dword', 'code': None},
    {'path': '', 'name': 'Qword', 'kind': 'setting', 'type': 'qword', 'code': 0},
]}


def run_gate(source, header='', catalog=CATALOG, name='probe.c'):
    """A throwaway tree with one catalog, one kernel source file and one header; returns (exit, output)."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / 'driver/state').mkdir(parents=True)
        (root / 'driver/kmd/sub').mkdir(parents=True)
        (root / 'driver/kmd/test').mkdir(parents=True)
        (root / 'driver/state/catalog.json').write_text(json.dumps(catalog), encoding='utf-8')
        (root / 'driver/kmd/bc250kmd.h').write_text(
            'ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default);\n'
            'BOOLEAN GuardConsumeSetting (_In_z_ PCWSTR Name, ULONG Default);\n'
            'NTSTATUS GuardQuerySetting(_In_z_ PCWSTR Name, _Out_ ULONG* Value);\n' + header, encoding='utf-8')
        (root / 'driver/kmd/sub' / name).write_text(source, encoding='utf-8')
        # a host fixture mock must not count: test/ is excluded
        (root / 'driver/kmd/test/mock.c').write_text('static ULONG GuardReadSetting(const wchar_t* n, ULONG d){return 1;}\n'
                                                      'void t(void){ GuardReadSetting(L"NotInCatalog", 0); }\n', encoding='utf-8')
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
        r = subprocess.run([sys.executable, '-I', str(GATE), '--root', str(root)], capture_output=True, text=True, env=env)
        return r.returncode, r.stdout + r.stderr


class CheckSettingsTests(unittest.TestCase):
    def test_every_call_form_is_read(self):
        code, out = run_gate(
            '#define NAME_MACRO L"Known"\n'
            '#define DEFAULT_MACRO (1u)\n'
            'ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default)\n{\n    return Default;\n}\n'
            'static void f(void) {\n'
            '    ULONG a = GuardReadSetting(L"Known", 1);\n'
            '    ULONG b = GuardReadSetting (L"Known", (1));\n'
            '    ULONG c = GuardReadSetting(NAME_MACRO, 0x1);\n'
            '    ULONG d = GuardReadSetting(L"Known", DEFAULT_MACRO);\n'
            '    ULONG e = GuardReadSetting(L"Known", 01);\n'
            '    ULONG g = GuardReadSetting(L"Known", a + 1);\n'
            '    if (GuardConsumeSetting(L"Other", FALSE)) return;\n'
            '    // GuardReadSetting(L"Commented", 0) and /* GuardReadSetting(L"AlsoCommented", 0) */\n'
            '    GuardReadSetting(NAME_MACRO, 1);\n'
            '}\n')
        self.assertEqual(code, 0, out)
        self.assertIn('8 reads match the catalog (1 with a computed default), 0 failures', out)

    def test_assignment_through_a_name_macro_is_checked(self):
        # the BD-190 class through a macro: the review found this form skipped as a declaration
        code, out = run_gate('#define NAME_MACRO L"NotInCatalog"\nstatic ULONG base;\n'
                             'static void f(void) {\n    base = GuardReadSetting(NAME_MACRO, 0);\n}\n')
        self.assertEqual(code, 1, out)
        self.assertIn('NotInCatalog is not a root DWORD entry', out)

    def test_unknown_name_and_default_mismatch_fail(self):
        code, out = run_gate('static void f(void) {\n    GuardReadSetting(L"NotInCatalog", 0);\n'
                             '    GuardReadSetting(L"Known", 0);\n    GuardReadSetting(L"Known", 0x2);\n'
                             '    GuardReadSetting(L"Qword", 0);\n}\n')
        self.assertEqual(code, 1, out)
        self.assertIn('NotInCatalog is not a root DWORD entry', out)
        self.assertIn('Known default 0 in the call, 1 in the catalog', out)
        self.assertIn('Known default 2 in the call, 1 in the catalog', out)
        self.assertIn('Qword is not a root DWORD entry', out)
        self.assertIn('4 failures', out)

    def test_an_included_fragment_is_read(self):
        code, out = run_gate('static void f(void) {\n    GuardReadSetting(L"NotInCatalog", 0);\n}\n', name='probe.inc')
        self.assertEqual(code, 1, out)
        self.assertIn('driver/kmd/sub/probe.inc:2: NotInCatalog is not a root DWORD entry', out)

    def test_unresolved_call_is_a_failure_not_a_skip(self):
        for source in ('static void f(PCWSTR name) {\n    ULONG v = GuardReadSetting(name, 0);\n}\n',
                       # two plain identifiers are not two typed parameters (a lone identifier is not a parameter)
                       'static void f(PCWSTR name, ULONG defaultValue) {\n    unsigned v=GuardReadSetting(name,defaultValue);\n}\n',
                       'static void f(PCWSTR name, ULONG d) {\n    GuardReadSetting(name, d);\n}\n',
                       'static void f(void) {\n    ULONG v = GuardReadSetting(L"Known");\n}\n',
                       'static void f(void) {\n    ULONG (*fn)(PCWSTR, ULONG) = GuardReadSetting;\n}\n'):
            code, out = run_gate(source)
            self.assertEqual(code, 1, out)
            self.assertRegex(out, r'call not understood|used without a call')

    def test_source_references_name_a_file_that_names_the_value(self):
        source = '#define NAME_MACRO L"Known"\nstatic void f(void) {\n    GuardReadSetting(NAME_MACRO, 1);\n}\n'
        good = {'values': [dict(CATALOG['values'][0], source=['driver/kmd/sub/probe.c']),
                           dict(CATALOG['values'][1], path='Sub', source=[])] + CATALOG['values'][2:]}
        code, out = run_gate(source, catalog=good)
        self.assertEqual(code, 0, out)
        self.assertIn('1 catalog source references, 0 failures', out)
        bad = {'values': [dict(CATALOG['values'][0], source=['driver/kmd/sub/probe.c:2', 'driver/kmd/missing.c',
                                                             'driver/kmd/bc250kmd.h'])] + CATALOG['values'][1:]}
        code, out = run_gate(source, catalog=bad)
        self.assertEqual(code, 1, out)
        self.assertIn('source driver/kmd/sub/probe.c:2 has a line number', out)
        self.assertIn('source driver/kmd/missing.c is not a file of the repository', out)
        self.assertIn('source driver/kmd/bc250kmd.h does not name the value', out)
        self.assertIn('3 catalog source references, 3 failures', out)

    def test_guard_query_setting_direct_table_and_wrapper(self):
        code, out = run_gate(
            '#define QUERY_MACRO L"OverrideOnly"\n'
            'static const PCWSTR g_Table[2] = { L"Known", L"Rec", };\n'
            'NTSTATUS GuardQuerySetting(_In_z_ PCWSTR Name, _Out_ ULONG* Value)\n{\n    *Value = 0; return 0;\n}\n'
            'static BOOLEAN QueryWrap(PCWSTR Name, ULONG* Out)\n{\n    return GuardQuerySetting(Name, Out) == 0;\n}\n'
            'static void f(ULONG i) {\n'
            '    ULONG v = 0;\n'
            '    (void)GuardQuerySetting(L"OverrideOnly", &v);\n'
            '    (void)GuardQuerySetting(QUERY_MACRO, &v);\n'
            '    (void)GuardQuerySetting(g_Table[i], &v);\n'
            '    (void)QueryWrap(L"Other", &v);\n'
            '    (void)QueryWrap(g_Table[i], &v);\n'
            '}\n')
        self.assertEqual(code, 0, out)
        self.assertIn('7 reads match the catalog (0 with a computed default), 0 failures', out)

    def test_uncataloged_guard_query_setting_fails(self):
        code, out = run_gate(
            'static const PCWSTR g_BadTable[2] = { L"Known", L"TableMissing" };\n'
            'static BOOLEAN QueryWrap(PCWSTR Name, ULONG* Out)\n{\n    return GuardQuerySetting(Name, Out) == 0;\n}\n'
            'static void f(ULONG i) {\n'
            '    ULONG v = 0;\n'
            '    (void)GuardQuerySetting(L"NotInCatalog", &v);\n'
            '    (void)GuardQuerySetting(L"Qword", &v);\n'
            '    (void)GuardQuerySetting(g_BadTable[i], &v);\n'
            '    (void)QueryWrap(L"WrapMissing", &v);\n'
            '}\n')
        self.assertEqual(code, 1, out)
        self.assertIn('NotInCatalog is not a root DWORD entry', out)
        self.assertIn('Qword is not a root DWORD entry', out)
        self.assertIn('TableMissing is not a root DWORD entry', out)
        self.assertIn('WrapMissing is not a root DWORD entry', out)
        self.assertIn('4 failures', out)

    def test_unresolved_guard_query_setting_and_bad_wrappers_fail(self):
        for source, expected in (
            # non-static wrapper could be called from another file unchecked
            ('BOOLEAN PublicWrap(PCWSTR Name, ULONG* Out) {\n    return GuardQuerySetting(Name, Out) == 0;\n}\n',
             r'call not understood'),
            # unused static wrapper proves nothing
            ('static BOOLEAN UnusedWrap(PCWSTR Name, ULONG* Out) {\n    return GuardQuerySetting(Name, Out) == 0;\n}\n',
             r'wrapper UnusedWrap has no calls'),
            # local variable rather than parameter
            ('static void f(PCWSTR other) {\n    ULONG v = 0; PCWSTR local = other;\n'
             '    (void)GuardQuerySetting(local, &v);\n}\n',
             r'call not understood'),
        ):
            code, out = run_gate(source)
            self.assertEqual(code, 1, out)
            self.assertRegex(out, expected)


if __name__ == '__main__':
    unittest.main()
