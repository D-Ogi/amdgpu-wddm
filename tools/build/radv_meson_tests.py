# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The selected RADV meson host tests of a configured Mesa build directory: build them, run them, judge them.

Run it through run-radv-meson-tests.ps1, which sets up the Visual Studio environment and the tool paths. The build
directory must be configured with -Dbuild-tests=true (build-mesa.ps1 -ConfigureOnly -BuildTests <suite>).

  radv_meson_tests.py --build <dir> --out <new dir> [--tests a,b,c] [--ninja <ninja.exe>]

The selection: the names of --tests (each must be a test of the build), else every test whose name starts with
radv_ or ac_ and every test of the suite 'amd'. The tool builds the programs of the selected tests and the RADV
shared libraries with "ninja -k 0", so that one program that does not build does not stop the others. It then runs
the selected tests whose program built with "meson test --no-rebuild" and reads the result of each test from the
testlog.json of this run.

The rule of the result is in judge(). Exit: 0 when judge() finds no failure; 1 when it finds one; 2 for a usage or
setup error (no build directory, an unknown test name, an output directory that exists).

Output (a new directory; earlier results are immutable): record.json (the selection, the programs, the ninja exit,
the result of each test, the failures, the verdict), ninja.log, and meson-test.log. The '>>> ' lines of meson test
name the environment of a test, which holds host tokens: meson-test.log has them replaced, and record.json takes no
environment from testlog.json. The meson-logs directory of the build is meson's own and keeps them.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

DEFAULT_NAME = re.compile(r'^(radv|ac)_')
DEFAULT_SUITE = re.compile(r'(^|:)amd$')
ENV_DROP = ('MESA_', 'RADV_', 'XDG_')
ENV_LINE = '>>> [meson test environment line removed: it holds a host token]'


def select_tests(tests, names=None):
    """The selected tests, in the order of the build: the named ones, else the default selection.

    tests is the list of `meson introspect --tests`. A name that is not a test of the build is a ValueError."""
    if names:
        known = {t['name'] for t in tests}
        unknown = [n for n in names if n not in known]
        if unknown:
            raise ValueError(f"no such test: {', '.join(unknown)}")
        return [t for t in tests if t['name'] in names]
    return [t for t in tests
            if DEFAULT_NAME.match(t['name']) or any(DEFAULT_SUITE.search(s) for s in t.get('suite') or [])]


def program_of(test, build):
    """The program of a test that the build makes (an .exe under the build directory), else None (a script or a
    program from outside the build)."""
    cmd = test.get('cmd') or []
    if not cmd or not cmd[0].lower().endswith('.exe'):
        return None
    exe = Path(cmd[0]).resolve()
    root = Path(build).resolve()
    if root != exe and root not in exe.parents:
        return None
    return exe


def test_name(log_name):
    """The test name of a testlog.json record: meson writes '<suite>[+<suite>...] - <project>:<test>'."""
    _, sep, rest = log_name.partition(' - ')
    if not sep:
        rest = log_name
    _, colon, name = rest.partition(':')
    return name if colon else rest


def read_testlog(path):
    """The result of each test in a testlog.json (one JSON record per line), by test name. Only the name and the
    result are read: the env field holds host tokens. A test with more than one record keeps a result that is not
    OK."""
    results = {}
    for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
        if not line.strip():
            continue
        record = json.loads(line)
        name = test_name(str(record.get('name', '')))
        result = str(record.get('result', ''))
        if results.get(name, 'OK') == 'OK':
            results[name] = result
    return results


def judge(selected, programs, ninja_exit, results, missing_libs=(), meson_exit=0):
    """The failures of a run, as lines; no line is a pass.

    selected: the names of the selected tests. programs: name -> True (its program built), False (its program did
    not build), None (no program to build: a script). ninja_exit: the exit code of ninja over the selected targets.
    results: name -> the meson result of this run. missing_libs: the RADV shared libraries that did not build.
    meson_exit: the exit code of meson test when at least one selected test ran.

    The rule (BD-567): every selected test builds, runs and passes. The batch gate scripts before BD-567 left out a
    test whose program did not build, and the tests that ran decided: 6 programs did not build for three batches,
    and every gate passed. A failed ninja run fails the gate also when every program file exists, because an
    earlier build can leave a program file. An empty selection fails: a gate that runs no test proves nothing."""
    if not selected:
        return ['no test is selected']
    failures = []
    if ninja_exit != 0:
        failures.append(f'ninja exit {ninja_exit}: a selected program or a RADV library did not build '
                        '(a program file can be left from an earlier build)')
    failures += [f'the RADV library {lib} did not build' for lib in missing_libs]
    ran_any = any(programs.get(name) is not False for name in selected)
    if ran_any and meson_exit is not None and meson_exit != 0:
        failures.append(f'meson test exit {meson_exit}')
    for name in selected:
        if programs.get(name) is False:
            failures.append(f'{name}: the program did not build')
            continue
        result = results.get(name)
        if result is None:
            failures.append(f'{name}: no result of this run')
        elif result != 'OK':
            failures.append(f'{name}: result {result}')
    return failures


def scrub_env(base, testenv):
    """The environment of the tests: no MESA_*, RADV_* or XDG_* variable of the caller, and LOCALAPPDATA, TEMP and
    TMP in the output directory, never the profile's."""
    override_keys = {'LOCALAPPDATA', 'TEMP', 'TMP'}
    env = {k: v for k, v in base.items()
           if not k.upper().startswith(ENV_DROP) and k.upper() not in override_keys}
    local = testenv / 'LocalAppData'
    tmp = testenv / 'tmp'
    local.mkdir(parents=True, exist_ok=True)
    tmp.mkdir(parents=True, exist_ok=True)
    env.update(LOCALAPPDATA=str(local), TEMP=str(tmp), TMP=str(tmp))
    return env


def meson(*args):
    return [sys.executable, '-m', 'mesonbuild.mesonmain', *args]


def introspect(build, what):
    r = subprocess.run(meson('introspect', f'--{what}', str(build)), capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'meson introspect --{what} failed ({r.returncode}): {r.stderr.strip()}')
    return json.loads(r.stdout)


def radv_libraries(targets, build):
    """The RADV shared libraries of the build (defined in src/amd/vulkan), as resolved paths under build."""
    root = Path(build).resolve()
    libs = []
    for t in targets:
        if t.get('type') == 'shared library' and re.search(r'src[\\/]amd[\\/]vulkan', t.get('defined_in', '')):
            for f in t.get('filename', []):
                p = Path(f).resolve()
                if root == p or root in p.parents:
                    libs.append(p)
    return libs


def parse_test_names(raw):
    """Parse --tests into None (default selection) or a non-empty list of names."""
    if raw == '':
        return None
    names = [n.strip() for n in raw.split(',') if n.strip()]
    if not names:
        raise ValueError('--tests gave no test name')
    return names


def relative_target(path, build):
    return os.path.relpath(path, build).replace('\\', '/')


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--build', required=True)
    p.add_argument('--out', required=True)
    p.add_argument('--tests', default='', help='comma-separated test names (default: the RADV and ac tests)')
    p.add_argument('--ninja', default='ninja')
    a = p.parse_args(argv)
    build = Path(a.build).resolve()
    out = Path(a.out).resolve()
    if not (build / 'build.ninja').is_file():
        print(f'setup: {build} is not a configured meson build directory (no build.ninja)')
        return 2
    if out.exists():
        print(f'setup: {out} exists: use a new output directory (results are immutable)')
        return 2
    try:
        names = parse_test_names(a.tests)
        selected = select_tests(introspect(build, 'tests'), names)
        libs = radv_libraries(introspect(build, 'targets'), build)
    except (RuntimeError, ValueError) as e:
        print(f'setup: {e}')
        return 2
    out.mkdir(parents=True)

    exes = {t['name']: program_of(t, build) for t in selected}
    targets = sorted({relative_target(e, build) for e in exes.values() if e} | {relative_target(l, build) for l in libs})
    print(f"selected {len(selected)}: {', '.join(t['name'] for t in selected)}")
    ninja_exit = None
    meson_exit = None
    programs = {}
    missing_libs = []
    results = {}
    if selected:
        if targets:
            with open(out / 'ninja.log', 'w', encoding='utf-8', errors='replace') as log:
                ninja_exit = subprocess.run([a.ninja, '-C', str(build), '-k', '0', *targets], stdout=log,
                                            stderr=subprocess.STDOUT).returncode
        else:
            (out / 'ninja.log').write_text('no build targets for selected tests\n', encoding='utf-8')
            ninja_exit = 0
        programs = {n: (None if e is None else e.is_file()) for n, e in exes.items()}
        missing_libs = [relative_target(l, build) for l in libs if not l.is_file()]
        not_built = [n for n, built in programs.items() if built is False]
        print(f"ninja exit {ninja_exit}; programs not built {len(not_built)}: {', '.join(not_built) or '-'}")

        to_run = [t['name'] for t in selected if programs[t['name']] is not False]
        testlog = build / 'meson-logs' / 'testlog.json'
        # The results must be of this run: an earlier testlog.json must not answer for a test that did not run now.
        for stale in (testlog, testlog.with_suffix('.txt')):
            if stale.exists():
                stale.unlink()
        if to_run:
            env = scrub_env(os.environ, out / 'testenv')
            r = subprocess.run(meson('test', '-C', str(build), '--no-rebuild', '--print-errorlogs', '--', *to_run),
                               capture_output=True, text=True, errors='replace', env=env)
            meson_exit = r.returncode
            lines = (r.stdout + r.stderr).splitlines()
            masked = [ENV_LINE if line.startswith('>>> ') else line for line in lines]
            (out / 'meson-test.log').write_text('\n'.join(masked) + '\n', encoding='utf-8')
        results = read_testlog(testlog) if testlog.exists() else {}
    names_selected = [t['name'] for t in selected]
    failures = judge(names_selected, programs, ninja_exit, results, missing_libs, meson_exit=meson_exit)
    verdict = 'FAIL' if failures else 'PASS'
    record = {
        'build': str(build),
        'selected': names_selected,
        'programs': {n: (None if e is None else relative_target(e, build)) for n, e in exes.items()},
        'built': programs,
        'ninja_exit': ninja_exit,
        'missing_libraries': missing_libs,
        'meson_test_exit': meson_exit,
        'results': {n: results.get(n) for n in names_selected},
        'failures': failures,
        'verdict': verdict,
    }
    (out / 'record.json').write_text(json.dumps(record, indent=1) + '\n', encoding='utf-8')
    ok = sum(1 for n in names_selected if results.get(n) == 'OK')
    print(f'meson test exit {meson_exit}; results OK {ok} of {len(names_selected)} selected')
    for f in failures:
        print(f'FAIL {f}')
    print(f'radv meson tests: {verdict}')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
