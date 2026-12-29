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


def run_gate(source, header='', catalog=CATALOG, name='probe.c', parameters=None, extra=None):
    """A throwaway tree with one catalog, one kernel source file and one header; returns (exit, output)."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / 'driver/state').mkdir(parents=True)
        (root / 'driver/kmd/sub').mkdir(parents=True)
        (root / 'driver/kmd/test').mkdir(parents=True)
        (root / 'driver/state/catalog.json').write_text(json.dumps(catalog), encoding='utf-8')
        if parameters is not None:
            (root / 'driver/state/boot-parameters.json').write_text(json.dumps(parameters), encoding='utf-8')
        (root / 'driver/kmd/bc250kmd.h').write_text(
            'ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default);\n'
            'BOOLEAN GuardConsumeSetting (_In_z_ PCWSTR Name, ULONG Default);\n'
            'NTSTATUS GuardQuerySetting(_In_z_ PCWSTR Name, _Out_ ULONG* Value);\n' + header, encoding='utf-8')
        (root / 'driver/kmd/sub' / name).write_text(source, encoding='utf-8')
        for path, text in (extra or {}).items():
            file = root / 'driver' / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(text, encoding='utf-8')
        # a host fixture mock must not count: test/ is excluded
        (root / 'driver/kmd/test/mock.c').write_text('static ULONG GuardReadSetting(const wchar_t* n, ULONG d){return 1;}\n'
                                                      'void t(void){ GuardReadSetting(L"NotInCatalog", 0); }\n', encoding='utf-8')
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
        r = subprocess.run([sys.executable, '-I', str(GATE), '--root', str(root)], capture_output=True, text=True, env=env)
        return r.returncode, r.stdout + r.stderr


class CheckSettingsTests(unittest.TestCase):
    def test_conflicting_definitions(self):
        table = 'static const PCWSTR g_Table[] = { L"Known", L"Other" };'
        for path, first, second, call in (
                ('common/a.h', '#define KEY L"Known"', '#define KEY L"Unknown"', 'GuardReadSetting(KEY, 1)'),
                ('common/a.h', table, table.replace('Other', 'Missing'), 'GuardQuerySetting(g_Table[i], &v)'),
                ('kmd/test/a.c', '#define KEY L"Known"', '#define KEY L"Unknown"', 'GuardReadSetting(KEY, 1)'),
                ('common/a.h', '#define ON 1', '#define ON 0', 'GuardReadSetting(L"Known", ON)')):
            with self.subTest(path=path, call=call):
                source = second + '\nvoid f(void){ ' + call + '; }\n'
                code, out = run_gate('', extra={path: first + '\n', 'kmd/wddm.h': source})
                self.assertEqual(code, 1, out)
                self.assertRegex(out, 'conflicting|Unknown is not')
        code, out = run_gate('#define KEY L"Known"\nvoid f(void){GuardReadSetting(KEY, 1);}',
                             header='#define KEY L"Known"\n')
        self.assertEqual(code, 0, out)

    def test_outside_kernel_directory(self):
        for path, body, call in (
                ('common/board/x.c', 'void f(void){GuardReadSetting(L"Missing", 0);}', ''),
                ('common/board/x.h', 'static void f(void){GuardReadSetting(L"Missing", 0);}', ''),
                ('shim/x.h', '#define READ_SETTING(n,d) GuardReadSetting((n),(d))', 'READ_SETTING(L"Typo",0)')):
            with self.subTest(path=path):
                code, out = run_gate('void g(void){' + call + ';}', extra={path: body})
                self.assertEqual(code, 1, out)
                self.assertIn(path, out)

    def test_declarations_outside_kernel_directory(self):
        code, out = run_gate('', extra={'contract/x.h':
            'ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default);\n'
            'static ULONG ParameterDword(ULONG a, ULONG b, ULONG c) { return a + b + c; }\n'})
        self.assertEqual(code, 0, out)
        self.assertIn('0 accesses', out)

    def test_setting_in_macro_body(self):
        code, out = run_gate('', header='#define READ_KNOWN() GuardReadSetting(L"Known", 1)\n',
                             extra={'common/board/x.c': 'ULONG f(void) { return READ_KNOWN(); }'})
        self.assertEqual(code, 1, out)
        self.assertIn('settings call in macro READ_KNOWN', out)

    def test_annotated_wrapper(self):
        code, out = run_gate('_Must_inspect_result_ static BOOLEAN Query(PCWSTR Name, ULONG* v) '
                             '{ return GuardQuerySetting(Name, v); }\nvoid f(void){Query(L"Known", &v);}')
        self.assertEqual(code, 0, out)
        self.assertIn('1 accesses', out)

    def test_kernel_coverage_floor(self):
        # A moved or disguised call must not silently reduce the known production coverage.
        result = subprocess.run([sys.executable, '-I', '-B', str(GATE)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreaterEqual(int(result.stdout.split(' accesses')[0].split()[-1]), 276)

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
        self.assertIn('8 accesses match the catalog (1 with a computed default), 0 failures', out)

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
        self.assertIn('7 accesses match the catalog (0 with a computed default), 0 failures', out)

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


    def test_direct_number_and_changes(self):
        code, out = run_gate(
            '#define WHICH L"Known"\n'
            'NTSTATUS DriverStateNumber(PCWSTR child, PCWSTR name, BOOLEAN effective, ULONG *out);\n'
            'NTSTATUS GuardDeleteSetting(_In_z_ PCWSTR Name);\n'
            'void f(void) { s=DriverStateNumber(L"", WHICH, FALSE, &v);\n'
            '    GuardStoreSetting(WHICH, 735); GuardDeleteSetting(L"Qword"); }\n')
        self.assertEqual(code, 0, out)
        for call, reason in (
                ('DriverStateNumber(L"", L"Unknown", TRUE, &v)', 'Unknown'),
                ('DriverStateNumber(L"Child", L"Known", TRUE, &v)', 'path'),
                ('DriverStateNumber(L"", L"Qword", FALSE, &v)', 'Qword'),
                ('GuardStoreSetting(L"Qword", 0)', 'Qword'),
                ('GuardDeleteSetting(L"Unknown")', 'Unknown'),
                ('GuardStoreSetting(name, 0)', 'not understood'),
                ('GuardDeleteSetting', 'without a call'),
                ('GuardDeleteSetting(L"Known", 0)', 'not understood')):
            with self.subTest(call=call):
                code, out = run_gate('void f(void){ status = ' + call + '; }')
                self.assertEqual(code, 1, out)
                self.assertIn(reason, out)

    def test_named_dword(self):
        wrapper = ('_Must_inspect_result_ static ULONG GuardReadDword(const AMDGPU_STATE_SPEC *Key, ULONG Default) '
                   '{ ULONG v; DriverStateReadDword(Key, &v); return v; }')
        code, out = run_gate('', extra={'kmd/guard.c': wrapper + '\nvoid f(void){GuardReadDword(AmdgpuDword_Known, 1);}'})
        self.assertEqual(code, 0, out)
        self.assertIn('1 accesses match', out)
        catalog = json.loads(json.dumps(CATALOG))
        catalog['values'][0]['source'] = ['driver/kmd/sub/probe.c']
        src = ('static ULONG GuardReadDword(const AMDGPU_STATE_SPEC *Key, ULONG Default);\n'
               'void f(void) { GuardReadDword(AmdgpuDword_Known, 1); }')
        code, out = run_gate(src, catalog=catalog)
        self.assertEqual(code, 0, out)
        self.assertIn('1 accesses match', out)
        for key, expected in [('Known', 0), ('Missing', 1), ('Qword', 1)]:
            code, out = run_gate(f'DriverStateReadDword(AmdgpuDword_{key}, &out);')
            self.assertEqual(code, expected, out)
        for key in ['AmdgpuDword_Gone', 'AmdgpuDword_Qword', 'unknown',
                    'AmdgpuDword_Known.spec', 'AmdgpuDword_Known.other', 'L"Known"', 'AmdgpuDword_Known + 1']:
            code, out = run_gate(src.replace('AmdgpuDword_Known', key))
            self.assertEqual(code, 1, out)
        code, out = run_gate(src.replace('Known, 1', 'Known, 0'))
        self.assertEqual(code, 1, out)
        self.assertIn('Known default 0', out)
        for fake in ['// AmdgpuDword_Known', 'AmdgpuDword_KnownMore',
                     'const char *s = "AmdgpuDword_Known";']:
            code, out = run_gate(fake, catalog=catalog)
            self.assertIn('does not name the value', out)
            self.assertEqual(code, 1, out)

    def test_write_wrappers(self):
        source = (
            'static void Put(PCWSTR Key, ULONG v) { GuardStoreSetting(Key, v); }\n'
            'static void Drop(PCWSTR Key) { GuardDeleteSetting(Key); }\n'
            'static const PCWSTR names[] = {L"Known", L"Other"};\n'
            'void f(void) { Put(names[i], 100); Drop(L"Rec"); }')
        self.assertEqual(run_gate(source)[0], 0)
        for old in ['Other', 'Rec']:
            code, out = run_gate(source.replace(old, 'Typo'))
            self.assertEqual(code, 1, out)
            self.assertIn('Typo', out)

    def test_boot_parameter_calls(self):
        manifest = dict(scope='service', read='DriverEntry', type='REG_DWORD',
                        groups={'all': ['Enabled'], 'lab': ['HangA', 'HangB'], 'lab-phoenix': ['UseGpu']},
                        defaults_v2=['UseGpu'])
        source = (
            'static void Hang(PDRIVER_OBJECT d, ULONG Node, PCWSTR Key) { ParameterDword(d, Key, &v); }\n'
            'void f(void) { ParameterDword(d, L"Enabled", &v);\n'
            '    ParameterOrDefaultDword(d, L"UseGpu", &v, &src);\n'
            '    Hang(d, 0, L"HangA"); Hang(d, 1, L"HangB"); }')
        code, out = run_gate(source, parameters=manifest)
        self.assertEqual(code, 0, out)
        for old, new in [('Enabled', 'Known'), ('HangB', 'Typo'), ('UseGpu', 'Enabled'),
                         ('L"HangA"', 'dynamic'), ('Key, &v', 'other, &v')]:
            code, out = run_gate(source.replace(old, new), parameters=manifest)
            self.assertEqual(code, 1, out)
            self.assertIn('FAIL ', out)
        for bad in [None, dict(manifest, read='submit'), dict(manifest, defaults_v2=['Unknown']),
                    dict(manifest, groups=dict(manifest['groups'], lab=['HangA','HangB','Enabled']))]:
            code, out = run_gate(source, parameters=bad)
            self.assertEqual(code, 1, out)
            self.assertIn('FAIL ', out)

    def test_marked_store_sources(self):
        source = (
            'static const PCWSTR curve[] = {L"Other", L"Known"};\n'
            'static void a(void) { const BC250_STORED_VALUE values[] = {{L"Known", 5, TRUE},};\n'
            '    MarkedStore(L"Rec", 3, values, ARRAYSIZE(values), &left); }\n'
            'static void b(void) { BC250_STORED_VALUE values[N+1];\n'
            '    values[i].Name = curve[i]; values[N].Name = L"OverrideOnly";\n'
            '    MarkedStore(L"Other", 0, values, ARRAYSIZE(values), &left); }')
        code, out = run_gate(source)
        self.assertEqual(code, 0, out)
        for old in ['Rec', 'OverrideOnly', 'Known', 'Other']:
            code, out = run_gate(source.replace(old, 'Bad'))
            self.assertEqual(code, 1, out)
            self.assertIn('Bad', out)
        for old, new in [('curve[i]', 'unknown(i)'), ('3, values', '3, opaque'),
                         ('values[N].Name = L"OverrideOnly"', 'values[N] = x')]:
            code, out = run_gate(source.replace(old, new))
            self.assertEqual(code, 1, out)
            self.assertIn('not understood', out)


if __name__ == '__main__':
    unittest.main()
