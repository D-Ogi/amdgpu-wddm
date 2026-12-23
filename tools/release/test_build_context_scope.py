# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Selected recipe context fixtures; never visit the installed toolchain."""
import json
import os
from pathlib import Path
import tempfile
import stat
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import build_context as c

class ScopeTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory(dir=os.environ.get('BC250_TEST_OUT'))
        self.root=Path(self.tmp.name);self.repo=self.root/'repo'
        for name in c.RUNTIME_HELPERS:self.write(self.repo/name,b'helper')
        self.write(self.root/'toolchain/selected/cc.exe',b'compiler')
        self.write(self.root/'toolchain/sdk/header.h',b'header')
        self.write(self.root/'ref/selected/contract.h',b'contract')
        self.row={'id':'a','repo':'recipes','commit':'a'*40,'recipe':'build.ps1','args':[]}
        self.manifest={'recipe_repository':'recipes','recipe_commit':'a'*40,'rows':[self.row]}
        self.decl={'schema':1,'recipes':[{'recipe':'build.ps1','commit':'a'*40,'inputs':[
            {'path':'{root}/toolchain/selected','parameter':'CompilerPath'},
            {'path':'{root}/toolchain/sdk','parameter':'Kits'},
            {'path':'{root}/ref/selected'}]}]}
    def tearDown(self):self.tmp.cleanup()
    def write(self,path,data):path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(data)
    def capture(self,**kw):
        options=dict(environ={},executables={},discover_vs=False,manifest=self.manifest,declarations=self.decl)
        options.update(kw)
        return c.capture_context(self.root,self.repo,**options)
    def test_actual_selected_compiler_sdk_reference_each_invalidates(self):
        for path in ('toolchain/selected/cc.exe','toolchain/sdk/header.h','ref/selected/contract.h'):
            before=self.capture();self.write(self.root/path,b'changed-'+path.encode())
            self.assertNotEqual(before['fingerprint'],self.capture()['fingerprint'])
    def closure_fixture(self):
        self.decl['recipes'][0]['reference_closures']=[dict(path='{root}/ref/closure',
            include_dirs=['include'],sources=['main.c'],external_or_generated=['stdio.h'],
            generators=['gen.py'],external_python=['sys'],data=['table.json'])]
        for name,data in {'main.c':b'#include "one.h"\n#include <stdio.h>\n',
                          'include/one.h':b'int one;', 'gen.py':b'import helper\nimport sys\n',
                          'helper.py':b'value=1\n','table.json':b'{}'}.items():
            self.write(self.root/'ref/closure'/name,data)
        return self.root/'ref/closure'
    def test_closure_tracks_headers_generator_imports_and_data(self):
        base=self.closure_fixture()
        for name in ['include/one.h','helper.py','table.json']:
            before=self.capture();self.assertTrue(before['complete'],before['incomplete_inputs'])
            path=base/name;path.write_bytes(path.read_bytes()+b'\n')
            self.assertNotEqual(before['fingerprint'],self.capture()['fingerprint'])
        (base/'include/one.h').write_text('#include "two.h"\n')
        self.write(base/'include/two.h',b'int two;')
        before=self.capture();self.assertTrue(before['complete'])
        self.write(base/'include/two.h',b'int changed;')
        self.assertNotEqual(before['fingerprint'],self.capture()['fingerprint'])
    def test_closure_ignores_unconsumed_files(self):
        base=self.closure_fixture();before=self.capture()
        self.write(base/'unrelated/README.rst',b'unrelated')
        self.assertEqual(before,self.capture())
    def test_closure_unknown_include_macro_import_and_missing_refuse(self):
        base=self.closure_fixture()
        for text in ['#include "missing.h"\n','#include MACRO\n']:
            (base/'main.c').write_text(text)
            result=self.capture();self.assertFalse(result['complete'])
            self.assertEqual(result['incomplete_inputs'][0]['state'],'unresolved-reference-closure')
        (base/'main.c').write_text('#include "one.h"\n')
        (base/'gen.py').write_text('import unreviewed\n')
        self.assertFalse(self.capture()['complete'])
        (base/'gen.py').write_text('import sys\n');(base/'table.json').unlink()
        self.assertFalse(self.capture()['complete'])
    def test_closure_required_unreadable_refuses(self):
        base=self.closure_fixture();original=Path.read_bytes
        def read(path):
            if path==base/'include/one.h':raise PermissionError('required denied')
            return original(path)
        with patch.object(Path,'read_bytes',read):self.assertFalse(self.capture()['complete'])
    def test_closure_required_link_and_linked_ancestor_refuse(self):
        base=self.closure_fixture();original=Path.lstat
        declaration=self.decl['recipes'][0]['reference_closures'][0]
        for linked in [base/'include/one.h',base/'include']:
            def lstat(path,*a,**kw):
                if path==linked:return SimpleNamespace(st_mode=stat.S_IFLNK,st_file_attributes=0x400)
                return original(path,*a,**kw)
            with patch.object(Path,'lstat',lstat),self.assertRaisesRegex(ValueError,'linked'):
                c.discover_reference_closure(base,declaration,{})
    def test_closure_discovery_hash_cannot_be_raced(self):
        base=self.closure_fixture();original=c.discover_reference_closure
        def discover(*a,**kw):
            result=original(*a,**kw)
            (base/'include/one.h').write_text('int changed_after_discovery;')
            return result
        with patch.object(c,'discover_reference_closure',discover):result=self.capture()
        self.assertFalse(result['complete'])
        self.assertTrue(any(p['state']=='reference-changed-during-capture' for p in result['incomplete_inputs']))
    def test_unrelated_old_llvm_and_smartplug_do_not_change_or_get_read(self):
        before=self.capture()
        for path in ('toolchain/old-llvm/cc.exe','toolchain/smartplug-python/secret.py'):
            self.write(self.root/path,b'unrelated')
        original=Path.open
        def opened(path,*a,**k):
            if 'old-llvm' in str(path) or 'smartplug' in str(path):raise AssertionError('unrelated input touched')
            return original(path,*a,**k)
        with patch.object(Path,'open',opened):self.assertEqual(before,self.capture())
    def test_selected_unreadable_refuses(self):
        original=Path.open
        def opened(path,*a,**k):
            if path==self.root/'toolchain/sdk/header.h':raise PermissionError('required denied')
            return original(path,*a,**k)
        with patch.object(Path,'open',opened):result=self.capture()
        self.assertFalse(result['complete']);self.assertTrue(any(x['state']=='unreadable' for x in result['incomplete_inputs']))
    def test_selected_override_is_hashed_default_not_selected(self):
        self.write(self.root/'alternate/cc.exe',b'alternate')
        self.row['args']=['-CompilerPath',str(self.root/'alternate')]
        first=self.capture();self.write(self.root/'toolchain/selected/cc.exe',b'unused change')
        self.assertEqual(first,self.capture())
        self.write(self.root/'alternate/cc.exe',b'new alternate')
        self.assertNotEqual(first['fingerprint'],self.capture()['fingerprint'])
    def test_unknown_revision_refuses_before_any_fingerprinting(self):
        self.row['commit']='b'*40
        with patch.object(c.Fingerprinter,'capture',side_effect=AssertionError('must not read inputs')):
            result=self.capture()
        self.assertFalse(result['complete']);self.assertEqual(result['incomplete_inputs'][0]['state'],'recipe-inputs-not-audited')
    def test_tool_placeholder_explicit_mapping_is_consumed(self):
        self.row['args']=['-Sdk','{tool:kits}']
        self.write(self.root/'custom/header.h',b'custom')
        first=self.capture(tools={'kits':str(self.root/'custom')})
        self.write(self.root/'custom/header.h',b'changed')
        self.assertNotEqual(first['fingerprint'],self.capture(tools={'kits':str(self.root/'custom')})['fingerprint'])
    def test_root_output_argument_not_input(self):
        self.row['args']=['-Out','{root}/scratch/output']
        first=self.capture();self.write(self.root/'scratch/output/result.bin',b'output')
        self.assertEqual(first,self.capture())
    def test_sdk_bundle_does_not_hash_unselected_package(self):
        self.decl['recipes'][0]['inputs'][1]['children']=['selected']
        self.write(self.root/'toolchain/sdk/selected/header.h',b'header')
        self.row['args']=['-Kits','{root}/toolchain/sdk']
        before=self.capture();self.write(self.root/'toolchain/sdk/old-package/blob',b'unrelated')
        self.assertEqual(before,self.capture())
        self.write(self.root/'toolchain/sdk/selected/header.h',b'changed')
        self.assertNotEqual(before['fingerprint'],self.capture()['fingerprint'])
    def test_sdk_environment_override_uses_selected_bundle(self):
        self.decl['recipes'][0]['inputs'][1]['children']=['selected']
        self.row['args']=['-Kits','{tool:kits}']
        self.write(self.root/'custom-kits/selected/header.h',b'header')
        env={'BC250_TOOL_KITS':str(self.root/'custom-kits')}
        before=self.capture(environ=env)
        bundle=before['inputs']['environment_inputs']['BC250_TOOL_KITS'][0]
        self.assertEqual(bundle['state'],'selected-bundle')
        self.write(self.root/'custom-kits/unrelated-package/file',b'unrelated')
        self.assertEqual(before,self.capture(environ=env))
        self.write(self.root/'custom-kits/selected/header.h',b'changed')
        self.assertNotEqual(before['fingerprint'],self.capture(environ=env)['fingerprint'])
    def test_firmware_directory_override_selects_same_named_members(self):
        self.decl['recipes'][0]['inputs']=[{'path':'{root}/firmware/one.bin','parameter':'FirmwareDir','override_append':'one.bin'}]
        self.write(self.root/'alternate-fw/one.bin',b'firmware')
        self.row['args']=['-FirmwareDir',str(self.root/'alternate-fw')]
        before=self.capture();self.assertTrue(before['complete'])
        self.write(self.root/'alternate-fw/one.bin',b'changed')
        self.assertNotEqual(before['fingerprint'],self.capture()['fingerprint'])
    def test_new_revision_requires_equal_audited_helper_bindings(self):
        self.row['commit']='b'*40
        self.decl['recipes'][0]['bindings']={'build.ps1':'c'*40,'helpers':'d'*40}
        from types import SimpleNamespace
        with patch.object(c.subprocess,'run',return_value=SimpleNamespace(returncode=0,stdout='c'*40+'\n'+'d'*40+'\n')):
            self.assertTrue(self.capture()['complete'])
        with patch.object(c.subprocess,'run',return_value=SimpleNamespace(returncode=0,stdout='c'*40+'\n'+'e'*40+'\n')):
            self.assertFalse(self.capture()['complete'])

    def test_adding_unrelated_row_with_new_toolchain_preserves_existing_row_scope(self):
        before = self.capture()
        self.assertTrue(before['complete'])
        self.assertIn('a', before['rows'])
        row_a_before = before['rows']['a']['fingerprint']
        self.write(self.root / 'toolchain/llvm-mingw/bin/clang.exe', b'mingw')
        self.write(self.root / 'toolchain/iasl/iasl.exe', b'iasl')
        efi_row = {'id': 'efi-stage', 'repo': 'recipes', 'commit': 'a' * 40, 'recipe': 'efi.ps1', 'args': []}
        self.manifest['rows'].append(efi_row)
        self.decl['recipes'].append({
            'recipe': 'efi.ps1', 'commit': 'a' * 40,
            'inputs': [
                {'path': '{root}/toolchain/llvm-mingw'},
                {'path': '{root}/toolchain/iasl/iasl.exe'},
            ],
        })
        after = self.capture()
        self.assertTrue(after['complete'])
        self.assertNotEqual(before['fingerprint'], after['fingerprint'])
        self.assertEqual(after['rows']['a']['fingerprint'], row_a_before)
        self.assertIn(str((self.root / 'toolchain/llvm-mingw').absolute()), after['rows']['efi-stage']['paths'])
        self.assertNotIn(str((self.root / 'toolchain/llvm-mingw').absolute()), after['rows']['a']['paths'])

    def test_modifying_tool_invalidates_owner_and_downstream_consumer_only(self):
        self.write(self.root / 'toolchain/tool_b/b.exe', b'b1')
        self.write(self.root / 'toolchain/tool_c/c.exe', b'c1')
        self.row['flavour'] = 'release'
        self.row['outputs'] = [{'file': 'a.bin', 'path': 'payload/a.bin'}]
        consumer = {
            'id': 'b', 'repo': 'recipes', 'commit': 'a' * 40, 'recipe': 'b.ps1',
            'flavour': 'release', 'args': ['-Payload', '{payload:payload/a.bin}'],
            'outputs': [{'file': 'b.bin', 'path': 'payload/b.bin'}],
        }
        unrelated = {
            'id': 'c', 'repo': 'recipes', 'commit': 'a' * 40, 'recipe': 'c.ps1',
            'flavour': 'release', 'args': [],
            'outputs': [{'file': 'c.bin', 'path': 'payload/c.bin'}],
        }
        self.manifest['rows'] = [self.row, consumer, unrelated]
        self.decl['recipes'].extend([
            {'recipe': 'b.ps1', 'commit': 'a' * 40, 'inputs': [{'path': '{root}/toolchain/tool_b'}]},
            {'recipe': 'c.ps1', 'commit': 'a' * 40, 'inputs': [{'path': '{root}/toolchain/tool_c'}]},
        ])
        first = self.capture()
        self.assertTrue(first['complete'])
        self.assertEqual(first['rows']['b']['upstream_rows'], ['a'])
        self.assertEqual(first['rows']['c']['upstream_rows'], [])
        # Changing row a's compiler invalidates a and downstream b, but not unrelated c.
        self.write(self.root / 'toolchain/selected/cc.exe', b'compiler-v2')
        second = self.capture()
        self.assertNotEqual(second['rows']['a']['fingerprint'], first['rows']['a']['fingerprint'])
        self.assertNotEqual(second['rows']['b']['fingerprint'], first['rows']['b']['fingerprint'])
        self.assertEqual(second['rows']['c']['fingerprint'], first['rows']['c']['fingerprint'])
        # Changing row c's tool invalidates only c.
        self.write(self.root / 'toolchain/tool_c/c.exe', b'c2')
        third = self.capture()
        self.assertEqual(third['rows']['a']['fingerprint'], second['rows']['a']['fingerprint'])
        self.assertEqual(third['rows']['b']['fingerprint'], second['rows']['b']['fingerprint'])
        self.assertNotEqual(third['rows']['c']['fingerprint'], second['rows']['c']['fingerprint'])

    def test_derive_row_context_from_legacy_receipt_matches_scoped_fingerprint(self):
        first = self.capture()
        legacy_receipt = {k: v for k, v in first.items() if k != 'rows'}
        self.write(self.root / 'toolchain/llvm-mingw/bin/clang.exe', b'mingw')
        self.manifest['rows'].append({'id': 'efi-stage', 'repo': 'recipes', 'commit': 'a' * 40, 'recipe': 'efi.ps1', 'args': []})
        self.decl['recipes'].append({'recipe': 'efi.ps1', 'commit': 'a' * 40, 'inputs': [{'path': '{root}/toolchain/llvm-mingw'}]})
        second = self.capture()
        rc = second['rows']['a']
        derived = c.derive_row_context_from_receipt(legacy_receipt, 'a', rc['paths'], rc['used_tools'], rc['upstream_rows'])
        self.assertIsNotNone(derived)
        self.assertTrue(derived['complete'])
        self.assertEqual(derived['fingerprint'], rc['fingerprint'])

    def test_row_fingerprint_is_invariant_across_worktree_paths_but_tracks_helper_content(self):
        other_repo = self.root / 'other-worktree'
        for name in c.RUNTIME_HELPERS:
            self.write(other_repo / name, b'helper')
        first = self.capture()
        second = c.capture_context(self.root, other_repo, environ={}, executables={}, discover_vs=False,
                                   manifest=self.manifest, declarations=self.decl)
        self.assertTrue(first['complete'])
        self.assertTrue(second['complete'])
        self.assertNotEqual(first['inputs']['helpers'][c.RUNTIME_HELPERS[0]]['path'],
                            second['inputs']['helpers'][c.RUNTIME_HELPERS[0]]['path'])
        self.assertEqual(first['rows']['a']['fingerprint'], second['rows']['a']['fingerprint'])
        # Legacy manifest-wide receipt from the first worktree derives the same row fingerprint for the second.
        legacy_first = {k: v for k, v in first.items() if k != 'rows'}
        rc2 = second['rows']['a']
        derived = c.derive_row_context_from_receipt(legacy_first, 'a', rc2['paths'], rc2['used_tools'], rc2['upstream_rows'])
        self.assertIsNotNone(derived)
        self.assertTrue(derived['complete'])
        self.assertEqual(derived['fingerprint'], rc2['fingerprint'])
        # Editing helper bytes in the second worktree invalidates the row fingerprint.
        self.write(other_repo / c.RUNTIME_HELPERS[0], b'helper-changed')
        third = c.capture_context(self.root, other_repo, environ={}, executables={}, discover_vs=False,
                                  manifest=self.manifest, declarations=self.decl)
        self.assertTrue(third['complete'])
        self.assertNotEqual(third['rows']['a']['fingerprint'], first['rows']['a']['fingerprint'])
        # Removing a required helper in the second worktree still fails closed.
        target_helper = other_repo / c.RUNTIME_HELPERS[0]
        # Unreadable helper in the second worktree fails closed for row_complete.
        orig_open = Path.open
        def deny_helper(path, *a, **k):
            if path == target_helper:
                raise PermissionError('helper denied')
            return orig_open(path, *a, **k)
        with patch.object(Path, 'open', deny_helper):
            unreadable = c.capture_context(self.root, other_repo, environ={}, executables={}, discover_vs=False,
                                           manifest=self.manifest, declarations=self.decl)
        self.assertFalse(unreadable['complete'])
        self.assertFalse(unreadable['rows']['a']['complete'])
        # Symlinked/reparse helper in the second worktree fails closed for row_complete.
        orig_lstat = Path.lstat
        def link_helper(path, *a, **k):
            if path == target_helper:
                return SimpleNamespace(st_mode=stat.S_IFLNK, st_file_attributes=0x400)
            return orig_lstat(path, *a, **k)
        with patch.object(Path, 'lstat', link_helper):
            linked = c.capture_context(self.root, other_repo, environ={}, executables={}, discover_vs=False,
                                       manifest=self.manifest, declarations=self.decl)
        self.assertFalse(linked['complete'])
        self.assertFalse(linked['rows']['a']['complete'])
        # Malformed non-dict helpers in a legacy receipt returns None instead of raising.
        bad_legacy = json.loads(json.dumps(legacy_first))
        bad_legacy['inputs']['helpers'] = ['not-a-dict']
        self.assertIsNone(c.derive_row_context_from_receipt(bad_legacy, 'a', rc2['paths'], rc2['used_tools'], rc2['upstream_rows']))
        target_helper.unlink()
        fourth = c.capture_context(self.root, other_repo, environ={}, executables={}, discover_vs=False,
                                   manifest=self.manifest, declarations=self.decl)
        self.assertFalse(fourth['complete'])
        self.assertFalse(fourth['rows']['a']['complete'])

    def test_tpm_engine_and_efi_stage_declarations_wire_internal_payload_scope(self):
        real_decl = json.loads((Path(__file__).resolve().parent / 'build-context-inputs.json').read_text(encoding='utf-8'))
        tpm_rules = [r for r in real_decl['recipes'] if r['recipe'] == 'tools/efi/tpm/engine/build.ps1']
        stage_rules = [r for r in real_decl['recipes'] if r['recipe'] == 'tools/efi/stage/build.ps1']
        self.assertTrue(tpm_rules, 'tools/efi/tpm/engine/build.ps1 must be declared in build-context-inputs.json')
        self.assertTrue(stage_rules, 'tools/efi/stage/build.ps1 must be declared in build-context-inputs.json')
        tpm_commit = tpm_rules[-1]['commit']
        stage_commit = stage_rules[-1]['commit']
        for rel in (
            'toolchain/llvm-23.1.4-win64/bin/clang.exe',
            'toolchain/llvm-mingw-20261020-ucrt-x86_64/bin/mingw32-make.exe',
            'scratch/t39/tpm-core-check/src/tpm.c',
            'scratch/t39/tpm-core-check/openssl-3.5.9.tar.gz',
            'scratch/t39/tpm-core-check/perl-lib/Locale/Maketext/Simple.pm',
            'toolchain/acpica-iasl-20260930/iasl.exe',
            'toolchain/unrelated/other.exe',
        ):
            self.write(self.root / rel, b'stub-' + rel.encode('ascii'))
        decl = {'schema': real_decl['schema'], 'recipes': [
            tpm_rules[-1],
            stage_rules[-1],
            {'recipe': 'other.ps1', 'commit': 'a' * 40, 'inputs': [{'path': '{root}/toolchain/unrelated'}]},
        ]}
        manifest = {
            'recipe_repository': 'amdgpu-wddm',
            'recipe_commit': tpm_commit,
            'rows': [
                {
                    'id': 'tpm-engine', 'repo': 'amdgpu-wddm', 'commit': tpm_commit, 'flavour': 'shared',
                    'recipe': 'tools/efi/tpm/engine/build.ps1',
                    'args': [
                        '-Out', '{out}', '-Llvm', '{root}/toolchain/llvm-23.1.4-win64/bin',
                        '-Mingw', '{root}/toolchain/llvm-mingw-20261020-ucrt-x86_64',
                        '-Libtpms', '{root}/scratch/t39/tpm-core-check/src',
                        '-OpenSslArchive', '{root}/scratch/t39/tpm-core-check/openssl-3.5.9.tar.gz',
                        '-PerlLib', '{root}/scratch/t39/tpm-core-check/perl-lib',
                        '-Compiler', 'clang-cl',
                    ],
                    'outputs': [{'file': 'tpm_engine.lib', 'path': 'internal/tpm/tpm_engine.lib', 'internal': True, 'flavour': 'shared'}],
                },
                {
                    'id': 'efi-stage', 'repo': 'amdgpu-wddm', 'commit': stage_commit, 'flavour': 'release',
                    'recipe': 'tools/efi/stage/build.ps1',
                    'args': [
                        '-Out', '{out}', '-Llvm', '{root}/toolchain/llvm-23.1.4-win64/bin',
                        '-Mingw', '{root}/toolchain/llvm-mingw-20261020-ucrt-x86_64/bin',
                        '-Iasl', '{root}/toolchain/acpica-iasl-20260930/iasl.exe',
                        '-TpmEngine', '{payload:internal/tpm/tpm_engine.lib}',
                        '-Compiler', 'clang-cl',
                    ],
                    'outputs': [{'file': 'bc250-stage.efi', 'path': 'payload/efi/bc250-stage.efi', 'flavour': 'shared'}],
                },
                {
                    'id': 'other', 'repo': 'amdgpu-wddm', 'commit': 'a' * 40, 'flavour': 'release',
                    'recipe': 'other.ps1', 'args': [],
                    'outputs': [{'file': 'other.bin', 'path': 'payload/other.bin'}],
                },
            ],
        }
        first = self.capture(manifest=manifest, declarations=decl)
        self.assertTrue(first['complete'], first['incomplete_inputs'])
        self.assertEqual(first['rows']['tpm-engine']['upstream_rows'], [])
        self.assertEqual(first['rows']['efi-stage']['upstream_rows'], ['tpm-engine'])
        self.assertEqual(first['rows']['other']['upstream_rows'], [])
        # Changing an upstream tpm-engine input invalidates tpm-engine and efi-stage, not unrelated rows.
        self.write(self.root / 'scratch/t39/tpm-core-check/openssl-3.5.9.tar.gz', b'openssl-updated')
        second = self.capture(manifest=manifest, declarations=decl)
        self.assertNotEqual(second['rows']['tpm-engine']['fingerprint'], first['rows']['tpm-engine']['fingerprint'])
        self.assertNotEqual(second['rows']['efi-stage']['fingerprint'], first['rows']['efi-stage']['fingerprint'])
        self.assertEqual(second['rows']['other']['fingerprint'], first['rows']['other']['fingerprint'])
        # Changing an efi-stage-only input invalidates only efi-stage, not tpm-engine or unrelated rows.
        self.write(self.root / 'toolchain/acpica-iasl-20260930/iasl.exe', b'iasl-updated')
        third = self.capture(manifest=manifest, declarations=decl)
        self.assertEqual(third['rows']['tpm-engine']['fingerprint'], second['rows']['tpm-engine']['fingerprint'])
        self.assertNotEqual(third['rows']['efi-stage']['fingerprint'], second['rows']['efi-stage']['fingerprint'])
        self.assertEqual(third['rows']['other']['fingerprint'], second['rows']['other']['fingerprint'])

    def test_declared_bindings_match_their_pinned_commits(self):
        repo = Path(__file__).resolve().parents[2]
        real_decl = json.loads((repo / 'tools/release/build-context-inputs.json').read_text(encoding='utf-8'))
        specs, expected = [], []
        for entry in real_decl['recipes']:
            commit = entry['commit']
            for rel_path, want in (entry.get('bindings') or {}).items():
                specs.append(f'{commit}:{rel_path}')
                expected.append((entry['recipe'], commit, rel_path, want))
        self.assertTrue(expected, 'build-context-inputs.json must declare recipe bindings')
        proc = c.subprocess.run(
            ['git', '-C', str(repo), 'cat-file', '--batch-check=%(objectname)'],
            input='\n'.join(specs) + '\n', capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        actual = proc.stdout.splitlines()
        self.assertEqual(len(actual), len(expected))
        mismatches = [
            f'{recipe}@{commit[:8]}:{rel_path} declared {want} != git {got}'
            for (recipe, commit, rel_path, want), got in zip(expected, actual)
            if got != want
        ]
        self.assertEqual(mismatches, [], '\n'.join(mismatches))

if __name__=='__main__':unittest.main(verbosity=2)
