# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""BD-218 negative controls, including aliases, conditionals and C line splicing."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import kmd_nx as gate


class KmdNx(unittest.TestCase):
    def test_each_forbidden_token(self):
        for token in gate.FORBIDDEN:
            with self.subTest(token=token):
                self.assertEqual(token, gate.findings(f'void f() {{ {token}; }}')[0]['token'])

    def test_nx_apis_and_flags_pass(self):
        self.assertEqual([], gate.findings('''
ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, tag);
ExAllocatePool2(POOL_FLAG_PAGED, bytes, tag);
MmAllocateContiguousNodeMemory(n,l,h,b,PAGE_READWRITE,MM_ANY_NODE_OK);
MmMapIoSpaceEx(p,n,PAGE_READONLY | PAGE_NOCACHE);
MmMapIoSpaceEx(p,n,PAGE_READWRITE | PAGE_WRITECOMBINE);
NonPagedPoolNx; NonPagedPoolNxCacheAligned;
'''))

    def test_comments_and_literals_are_not_requests(self):
        self.assertEqual([], gate.findings(r'''
// MmAllocateContiguousMemorySpecifyCache(...)
/* PAGE_EXECUTE_READWRITE */
const char *s = "PAGE_EXECUTE_READWRITE \\";
const char *t = "quoted \" NonPagedPool";
char c = '\'';
'''))

    def test_macro_alias_and_inactive_branch_are_checked(self):
        source = '#define allocate MmAllocateContiguousMemory\n#if LAB\nPAGE_EXECUTE_READWRITE\n#endif'
        self.assertEqual([1, 3], [h['line'] for h in gate.findings(source)])

    def test_line_splicing_and_physical_line(self):
        source = '\nMmAllocateContiguous\\\r\nMemory(4096);\nPAGE_EXECUTE;'
        self.assertEqual([2, 4], [h['line'] for h in gate.findings(source)])

    def test_spliced_line_comment_stays_comment(self):
        self.assertEqual([], gate.findings('// old API \\\nMmAllocateContiguousMemory();\n'))

    def test_longer_identifier_is_not_forbidden(self):
        self.assertEqual([], gate.findings('MyNonPagedPool; PAGE_EXECUTE_READWRITE_DESCRIPTION;'))

    def test_missing_tree_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            result = gate.check(Path(directory))
            self.assertEqual('FAIL', result['status'])
            self.assertTrue(any('missing required' in e for e in result['errors']))

    def test_an_included_fragment_is_checked(self):
        with tempfile.TemporaryDirectory() as directory:
            kmd = Path(directory) / 'driver/kmd'
            kmd.mkdir(parents=True)
            (kmd / 'part.inc').write_text('void f(void) { NonPagedPool; }\n', encoding='utf-8')
            self.assertIn('driver/kmd/part.inc:1: executable-memory token NonPagedPool',
                          gate.check(Path(directory))['errors'])

    def test_incomplete_scan_cannot_pass(self):
        with patch.object(gate.os, 'walk', side_effect=PermissionError('unreadable source')):
            result = gate.check(Path(__file__).resolve().parents[2])
            self.assertEqual('FAIL', result['status'])
            self.assertTrue(any('incomplete source scan' in e for e in result['errors']))

    def test_test_directory_excluded_but_production_header_checked(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            base = root / 'driver/kmd'
            (base / 'test').mkdir(parents=True)
            for name in ('gart.c', 'gpumem.c'):
                (base / name).write_text('/* no allocation */', encoding='utf-8')
            (base / 'test/negative.c').write_text('PAGE_EXECUTE;', encoding='utf-8')
            self.assertEqual('PASS', gate.check(root)['status'])
            (base / 'helper.h').write_text('#define protection PAGE_EXECUTE_READWRITE', encoding='utf-8')
            result = gate.check(root)
            self.assertEqual('FAIL', result['status'])
            self.assertEqual(3, len(result['files']))
            self.assertIn('helper.h:1:', result['errors'][0])
            self.assertFalse(result['hvci_acceptance'])

    def test_each_forbidden_registry_api(self):
        for api in gate.FORBIDDEN_REGISTRY_APIS:
            with self.subTest(api=api):
                hits = gate.registry_findings(f'void f(void) {{ {api}(); }}')
                self.assertEqual(1, len(hits))
                self.assertEqual('registry-api', hits[0]['kind'])
                self.assertEqual(api, hits[0]['token'])

    def test_registry_api_macro_branch_and_splice(self):
        source = (
            '#define q RtlQuery\\\r\nRegistryValues\n'
            '#if 0\nWdfDriverOpenParametersRegistryKey();\n#endif\n'
        )
        hits = gate.registry_findings(source)
        self.assertEqual([1, 4], [h['line'] for h in hits])

    def test_registry_api_in_comments_literals_and_longer_ids_ignored(self):
        source = r'''
// RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ...);
// old API \
RtlDeleteRegistryValue();
/* WdfDriverOpenParametersRegistryKey */
const char *s = "RtlWriteRegistryValue";
const wchar_t *w = L"RtlCheckRegistryKey";
void MyRtlCreateRegistryKey(void);
void use_allowed_apis(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo, PHANDLE key) {
    IoOpenDriverRegistryKey(drv, DriverRegKeyParameters, KEY_READ, 0, key);
    IoOpenDeviceRegistryKey(pdo, PLUGPLAY_REGKEY_DRIVER, KEY_READ, key);
}
'''
        self.assertEqual([], gate.registry_findings(source))

    def test_each_forbidden_registry_path_substring(self):
        samples = [
            (r'L"\\Registry\\Machine\\Software"', '\\registry\\'),
            (r'"System\\CurrentControlSet\\Control"', 'currentcontrolset'),
            (r'L"Services\\bc250kmd\\Parameters"', 'services\\'),
            (r'"HKLM\\System\\Foo"', 'hklm\\'),
            (r'"HKEY_LOCAL_MACHINE\\Software"', 'hkey_'),
            (r'L"Software\\amdgpu-wddm\\State"', 'software\\amdgpu-wddm'),
            (r'"Control\\GraphicsDrivers\\TdrLevel"', 'control\\graphicsdrivers'),
        ]
        for literal, expected in samples:
            with self.subTest(literal=literal):
                hits = gate.registry_findings(f'PCWSTR p = {literal};\n')
                self.assertEqual(1, len(hits))
                self.assertEqual('registry-path', hits[0]['kind'])
                self.assertEqual(expected, hits[0]['token'])

    def test_adjacent_spliced_and_escaped_registry_path_literals(self):
        source = (
            'PCWSTR a = L"\\\\Reg" /* split */ L"istry\\\\Machine";\n'
            'const char *b = "Current" // comment\n    "ControlSet";\n'
            'const char *c = "Serv\\\r\nices\\\\bc250kmd";\n'
            'const char *d = "\\x5cRegistry\\x5cUser";\n'
        )
        hits = gate.registry_findings(source)
        self.assertEqual([1, 2, 4, 6], [h['line'] for h in hits])
        self.assertEqual(['\\registry\\', 'currentcontrolset', 'services\\', '\\registry\\'],
                         [h['token'] for h in hits])

    def test_registry_paths_in_comments_non_adjacent_and_safe_paths_pass(self):
        source = r'''
// \Registry\Machine\System\CurrentControlSet\Services\bc250kmd
/* HKLM\Software\amdgpu-wddm Control\GraphicsDrivers HKEY_LOCAL_MACHINE */
PCWSTR a = L"\\DriverData\\amdgpu-wddm\\BoardMemory";
PCWSTR b = L"\\Callback\\PowerState";
PCWSTR c = L"DefaultsV2";
PCWSTR d = L"StateV2\\Generations";
void pair(const char *x, const char *y);
void separate_args(void) {
    pair("Services", /* not adjacent */ "\\bc250kmd");
    pair("Current" /* split */, "ControlSet");
}
'''
        self.assertEqual([], gate.registry_findings(source))

    def test_check_integrates_registry_findings_and_passes_repo(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            base = root / 'driver/kmd'
            (base / 'test').mkdir(parents=True)
            for name in ('gart.c', 'gpumem.c'):
                (base / name).write_text('/* clean */', encoding='utf-8')
            (base / 'test/reg.c').write_text(
                'PCWSTR p = L"\\\\Registry\\\\Machine"; RtlQueryRegistryValues();',
                encoding='utf-8',
            )
            self.assertEqual('PASS', gate.check(root)['status'])
            (base / 'bad.c').write_text(
                'void f(void) {\n'
                '    PCWSTR p = L"\\\\Registry\\\\Machine";\n'
                '    RtlQueryRegistryValues();\n'
                '}\n',
                encoding='utf-8',
            )
            result = gate.check(root)
            self.assertEqual('FAIL', result['status'])
            self.assertEqual(2, len(result['errors']))
        real = gate.check(Path(__file__).resolve().parents[2])
        self.assertEqual('PASS', real['status'], real['errors'])


if __name__ == '__main__':
    unittest.main()
