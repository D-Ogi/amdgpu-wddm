"""The rule of radv_meson_tests.py (BD-567): every selected RADV host test builds, runs and passes.

The negative controls are the shape of BD-567 (31 selected tests, 6 programs that did not build, ninja exit 1, the
other 25 OK: the batch gate scripts passed it for three batches), a program left from an earlier build while ninja
fails, a test with no result of this run, SKIP and TIMEOUT, and a selection of no test. The positive control is a
run where every selected test built and passed. No Mesa build is needed: the cases give the judge its inputs.
"""
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import radv_meson_tests as t  # noqa: E402

# The 6 programs of BD-567 (hlk-batch20 to hlk-batch22 gate logs: the same names in every run).
NOT_BUILT = ['radv_bc250_dgc_push_test', 'radv_bc250_dgc_query_test', 'radv_bc250_indirect_test',
             'radv_predicated_transfers_test', 'radv_ps_front_face_test', 'radv_ray_query_lowering']
BUILT = [f'radv_built_{i:02}' for i in range(25)]


def run(selected, programs=None, ninja_exit=0, results=None, missing_libs=()):
    programs = {n: True for n in selected} if programs is None else programs
    results = {n: 'OK' for n in selected} if results is None else results
    return t.judge(selected, programs, ninja_exit, results, missing_libs)


class Judge(unittest.TestCase):
    def test_all_built_and_passed(self):
        self.assertEqual(run(BUILT + NOT_BUILT), [])

    def test_bd567_shape_fails(self):
        selected = BUILT + NOT_BUILT
        programs = {n: n in BUILT for n in selected}
        results = {n: 'OK' for n in BUILT}
        failures = run(selected, programs, 1, results)
        for name in NOT_BUILT:
            self.assertIn(f'{name}: the program did not build', failures)
        self.assertTrue(any(f.startswith('ninja exit 1') for f in failures), failures)

    def test_ninja_failure_with_old_programs_fails(self):
        # Every program file exists (an earlier build left them) and every test passes, but ninja failed now.
        failures = run(BUILT, ninja_exit=1)
        self.assertTrue(any(f.startswith('ninja exit 1') for f in failures), failures)

    def test_no_result_of_this_run_fails(self):
        results = {n: 'OK' for n in BUILT[1:]}
        self.assertEqual(run(BUILT, results=results), [f'{BUILT[0]}: no result of this run'])

    def test_skip_and_timeout_fail(self):
        results = {n: 'OK' for n in BUILT}
        results[BUILT[0]] = 'SKIP'
        results[BUILT[1]] = 'TIMEOUT'
        failures = run(BUILT, results=results)
        self.assertEqual(failures, [f'{BUILT[0]}: result SKIP', f'{BUILT[1]}: result TIMEOUT'])

    def test_no_selected_test_fails(self):
        self.assertEqual(run([]), ['no test is selected'])

    def test_missing_library_fails(self):
        failures = run(BUILT, missing_libs=['src/amd/vulkan/vulkan_radeon.dll'])
        self.assertIn('the RADV library src/amd/vulkan/vulkan_radeon.dll did not build', failures)

    def test_script_test_needs_its_result(self):
        # A test with no program to build (a script) is judged by its result alone.
        programs = {'radv symbols check': None}
        self.assertEqual(run(['radv symbols check'], programs, 0, {'radv symbols check': 'OK'}), [])
        self.assertEqual(run(['radv symbols check'], programs, 0, {}), ['radv symbols check: no result of this run'])


class Inputs(unittest.TestCase):
    TESTS = [
        {'name': 'ac_nir_tests', 'suite': ['mesa:amd'], 'cmd': ['B:/b/src/amd/common/ac_nir_tests.exe']},
        {'name': 'radv symbols check', 'suite': ['mesa:amd'], 'cmd': ['C:/py/python.exe', 'symbols-check.py']},
        {'name': 'radv_ray_query_cull_mask', 'suite': ['mesa:compiler', 'mesa:nir'],
         'cmd': ['B:/b/src/amd/vulkan/radv_ray_query_cull_mask.exe']},
        {'name': 'nir_tests', 'suite': ['mesa:compiler'], 'cmd': ['B:/b/src/compiler/nir/nir_tests.exe']},
        {'name': 'radv_ps_front_face_test', 'suite': ['mesa:amd'],
         'cmd': ['B:/b/src/amd/vulkan/radv_ps_front_face_test.exe']},
    ]

    def test_default_selection(self):
        names = [x['name'] for x in t.select_tests(self.TESTS)]
        self.assertEqual(names, ['ac_nir_tests', 'radv symbols check', 'radv_ray_query_cull_mask',
                                 'radv_ps_front_face_test'])

    def test_named_selection(self):
        self.assertEqual([x['name'] for x in t.select_tests(self.TESTS, ['nir_tests'])], ['nir_tests'])
        with self.assertRaises(ValueError):
            t.select_tests(self.TESTS, ['nir_tests', 'no_such_test'])

    def test_program_of(self):
        self.assertEqual(t.program_of(self.TESTS[0], 'B:/b'), Path('B:/b/src/amd/common/ac_nir_tests.exe').resolve())
        self.assertIsNone(t.program_of(self.TESTS[1], 'B:/b'))
        self.assertIsNone(t.program_of(self.TESTS[0], 'B:/other'))

    def test_read_testlog(self):
        rows = [
            {'name': 'amd - mesa:ac_nir_tests', 'result': 'OK', 'env': {'TOKEN': 'x'}},
            {'name': 'amd - mesa:radv symbols check', 'result': 'OK', 'env': {}},
            {'name': 'amd+bc250 - mesa:radv_nggc_clip_cull_test', 'result': 'OK', 'env': {}},
            {'name': 'amd+bc250 - mesa:radv_nggc_clip_cull_test', 'result': 'FAIL', 'env': {}},
            {'name': 'amd+bc250 - mesa:radv_nggc_clip_cull_test', 'result': 'OK', 'env': {}},
        ]
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'testlog.json'
            p.write_text(''.join(json.dumps(r) + '\n' for r in rows), encoding='utf-8')
            self.assertEqual(t.read_testlog(p), {'ac_nir_tests': 'OK', 'radv symbols check': 'OK',
                                                 'radv_nggc_clip_cull_test': 'FAIL'})


if __name__ == '__main__':
    unittest.main()
