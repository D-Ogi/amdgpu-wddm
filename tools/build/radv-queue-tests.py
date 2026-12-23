# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test the compiled hosted queue winsys objects. Run via build-radv-queue-tests.ps1.

The scripted host exercises ownership and dispatch contracts, not a GPU or the
public Vulkan instance parser. Rebuild Mesa before running this test.

The test programs, each when the tree has it, each case in its own process:
- radv_wddm2_queue_binding_test.c (the D3D ICD line), compiled with
  radv_wddm2_cs.c's flags and linked against the DLL's cs/bo objects; when the
  cs source calls the monitored fence (BD-317), also against the tree's
  vk_wddm2_monitored_fence.c (FENCE_RENAMES) and the runtime libraries;
- radv_wddm2_hosted_sync_test.c (BD-038, the D3D ICD line) and
  radv_wddm2_fence_slice_test.c (BD-179, the system line), compiled with
  vk_wddm2_monitored_fence.c's flags and linked against the runtime libraries.
A tree with none of them is an error.
The cases are every entry of each file's own tests[] table, so a new test runs
without a change here. Each executable keeps its source's name: the deferred
destroy witness checks its own module name in the logged stack.

Both flavours of a build run (BD-167); the record names the flavour, read from
the recorded compile command. A release build reads no BC250_* knob and writes
no deferred destroy log, so a check on that log prints SKIP and a test that
needs a knob prints one SKIP line and returns. In a release build a case with
SKIP lines and no failure passes; every other case needs a passed check. The
lab build stays the full gate: there a SKIP line is a failure.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

CS_REL = 'src/amd/vulkan/winsys/wddm2/radv_wddm2_cs.c'
FENCE_REL = 'src/vulkan/runtime/vk_wddm2_monitored_fence.c'
# BD-317: the cs object calls the monitored fence since c7456a94. The queue test defines its own
# vk_wddm2_monitored_fence_type (the sync type the winsys names), and the real file defines it too, so the real
# object linked into the queue test is compiled with these two data names renamed; its functions stay the real ones.
FENCE_CALL = 'vk_wddm2_monitored_fence_note_submitted('
FENCE_RENAMES = ['/Dvk_wddm2_monitored_fence_type=bd317_real_vk_wddm2_monitored_fence_type',
                 '/Dvk_wddm2_monitored_fence_hosted_type=bd317_real_vk_wddm2_monitored_fence_hosted_type']
FENCE_PREFIX = 'vk_wddm2_monitored_fence_'


def test_defined_fence_names(text):
    """The vk_wddm2_monitored_fence_* names that a test file defines at file scope.

    The tests of a line define their own stubs of the fence names the winsys uses (the D3D ICD line also has
    _hosted_bound_type, and its lifetime test a _note_submitted function). The real object then gets each of these
    names renamed too, else the link finds two definitions. A data name counts when '=' follows it; a function name
    when its declarator ends in '{' before any ';'. Indented lines, declarations and extern lines do not count."""
    lines = text.splitlines()
    names = set()
    for i, line in enumerate(lines):
        if not line or line[0].isspace() or line.startswith(('extern', '#', '/', '*')):
            continue
        # A static definition does not clash with the real object, and a rename would leave the real name unresolved.
        if line.startswith('static') or (i and lines[i - 1].startswith('static')):
            continue
        for m in re.finditer(r'\b(' + FENCE_PREFIX + r'\w+)\b', line):
            rest = line[m.end():]
            if re.match(r'\s*=', rest):
                names.add(m.group(1))
            elif rest.lstrip().startswith('('):
                text_after, j = rest, i
                while ';' not in text_after and '{' not in text_after and j + 1 < len(lines):
                    j += 1
                    text_after += lines[j]
                if '{' in text_after and (';' not in text_after or text_after.index('{') < text_after.index(';')):
                    names.add(m.group(1))
    return sorted(names)


def fence_renames(test, switch):
    """FENCE_RENAMES plus a rename of each fence name the test file defines itself (switch is '/D' or '-D')."""
    base = [switch + r[2:] for r in FENCE_RENAMES]
    have = {r[2:].split('=')[0] for r in FENCE_RENAMES}
    extra = [n for n in test_defined_fence_names(test.read_text(encoding='utf-8', errors='replace')) if n not in have]
    return base + [switch + n + '=bd317_real_' + n for n in extra]
WDDM2 = 'src/amd/vulkan/winsys/wddm2'
QUEUE_TEST = WDDM2 + '/tests/radv_wddm2_queue_binding_test.c'
SYNC_TEST = WDDM2 + '/tests/radv_wddm2_hosted_sync_test.c'
# The tests of the CPU fence wait, each when the tree has it: the D3D ICD line has the hosted sync test, the
# system line has the slice test (BD-179). Both link against the runtime libraries.
SYNC_TESTS = (SYNC_TEST, WDDM2 + '/tests/radv_wddm2_fence_slice_test.c')
TIMEOUT = 60
# The winsys knobs a test must not inherit from the shell; the deferred destroy log and configuration are pointed
# at files of this run (the configuration at one that does not exist, so no test reads C:\BC250\tmp).
KNOBS = ('BC250_DEFERRED_DESTROY', 'BC250_DEFERRED_WITNESS', 'BC250_DEFERRED_CAP_MB', 'BC250_IB_NOCOPY',
         'BC250_IB_DWORDS', 'BC250_DEFERRED_SUMMARY_S', 'BC250_SUBMIT_COALESCE', 'BC250_GATHER_SLOTS',
         'BC250_PROGRESS_FENCE', 'BC250_TRACE_SUBMITS', 'BC250_DRAW_STATS', 'BC250_BARRIER_TRACK',
         'BC250_MAKERESIDENT_LEGACY', 'AMDGPU_WDDM_DDI_TRACE')
LAB_MACRO = 'AMDGPU_WDDM_LAB_FLAVOUR'
SYSLIBS = ['kernel32.lib', 'synchronization.lib', 'ws2_32.lib', 'advapi32.lib',
           'user32.lib', 'dbghelp.lib', 'ole32.lib', 'shlwapi.lib']

def table(path):
    """The names of a test file's tests[] table, in order."""
    names = re.findall(r'^\s*\{"(\w+)", test_\w+\},', path.read_text(encoding='utf-8'), re.M)
    if not names:
        raise SystemExit('no tests[] table in ' + str(path))
    return names

def sha(path):
    return hashlib.sha256(open(path, 'rb').read()).hexdigest().upper()

def split_windows(command):
    """The command line as cl.exe itself parses it (CommandLineToArgvW)."""
    import ctypes
    from ctypes import wintypes
    f = ctypes.windll.shell32.CommandLineToArgvW
    f.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int)]
    f.restype = ctypes.POINTER(wintypes.LPWSTR)
    n = ctypes.c_int()
    argv = f(command, ctypes.byref(n))
    try:
        return [argv[i] for i in range(n.value)]
    finally:
        ctypes.windll.kernel32.LocalFree(argv)

def compile_command(rel):
    cc = json.load(open(os.path.join(BUILD, 'compile_commands.json')))
    for e in cc:
        if e['file'].replace('\\', '/').endswith(rel):
            return e['directory'], split_windows(e['command'])
    raise SystemExit('no compile command for ' + rel + ' in ' + BUILD)

def flags_only(argv, rel):
    keep = []
    for a in argv[1:]:
        u = a
        if u in ('/showIncludes', '/c') or u.startswith('/Fd') or u.startswith('/Fo'):
            continue
        if u.replace('\\', '/').endswith(rel):
            continue
        keep.append(u)
    keep.append('-I' + os.path.join(SRC, WDDM2))
    if 'clang-cl' in os.path.basename(argv[0]).lower():
        # Mesa 27.0.0-devel passes -Werror=pragma-pack on vk_wddm2_monitored_fence.c, which trips on Windows SDK
        # pshpack*/poppack headers when clang-cl compiles standalone x86 host tests outside meson's include setup.
        keep.extend(['-Wno-pragma-pack', '-Wno-pragma-pack-suspicious-include'])
    return keep

def run(argv, cwd, log):
    p = subprocess.run(argv, cwd=cwd, capture_output=True, text=True, errors='replace')
    log.write('> ' + subprocess.list2cmdline(argv) + '\n' + p.stdout + p.stderr + '\n')
    return p.returncode

def run_tests(exe, vdir, tests, env):
    results = {}
    for t in tests:
        try:
            p = subprocess.run([exe, t], capture_output=True, text=True, errors='replace', timeout=TIMEOUT, env=env)
            code, out, err = p.returncode, p.stdout, p.stderr
        except subprocess.TimeoutExpired as e:
            code, out, err = 'timeout', e.stdout or '', e.stderr or ''
            out = out if isinstance(out, str) else out.decode(errors='replace')
            err = err if isinstance(err, str) else err.decode(errors='replace')
        open(os.path.join(vdir, t + '.txt'), 'w', encoding='utf-8', errors='replace').write(
            out + '\n--- stderr ---\n' + err)
        fails = [l for l in out.splitlines() if l.startswith('FAIL')]
        passes = [l for l in out.splitlines() if l.startswith('PASS')]
        skips = [l for l in out.splitlines() if l.startswith('SKIP')]
        summary = [l for l in out.splitlines() if l.startswith('tests=')]
        results[t] = dict(exit=code if isinstance(code, str) else '0x%X' % (code & 0xFFFFFFFF),
                          passed=code == 0, checks_passed=len(passes), checks_failed=len(fails),
                          checks_skipped=len(skips), skip_reasons=skips[:4], first_failures=fails[:4],
                          summary=summary[0] if summary else None)
    return results


def flavour(argv):
    """'lab' when the recorded compile command defines the lab macro, else 'release' (BD-167)."""
    return 'lab' if any(re.match(r'[-/]D' + LAB_MACRO + r'(=|$)', a) for a in argv) else 'release'


def case_ok(item, which):
    """A case passes with exit 0, no failed check and a passed check; in a release build SKIP lines stand in
    for the passed check. A lab build compiles every check, so a SKIP there is a failure."""
    if not item['passed'] or item['checks_failed']:
        return False
    if which == 'lab':
        return item['checks_passed'] > 0 and not item['checks_skipped']
    return item['checks_passed'] > 0 or item['checks_skipped'] > 0


def build_program(out, log, test, rel, links):
    """Compile a test file with rel's recorded flags and link it; the executable keeps the source's name."""
    cwd, argv = compile_command(rel)
    obj, exe = out / (test.stem + '.obj'), out / (test.stem + '.exe')
    if run([argv[0], *flags_only(argv, rel), '/c', '/Fo' + str(obj), str(test)], cwd, log):
        raise SystemExit('test compile failed (' + test.name + '); see build.log')
    if run(['link', '/nologo', '/OUT:' + str(exe), str(obj), *map(str, links), *SYSLIBS], cwd, log):
        raise SystemExit('test link failed (' + test.name + '); see build.log')
    return exe


def main():
    global SRC, BUILD
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', required=True)
    parser.add_argument('--build', required=True)
    parser.add_argument('--output', required=True)
    args = parser.parse_args()
    SRC, BUILD = os.path.abspath(args.source), os.path.abspath(args.build)
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=False)
    env = {k: v for k, v in os.environ.items() if k not in KNOBS}
    env['BC250_DEFERRED_LOG'] = str(out / 'deferred-test.log')
    env['BC250_DEFERRED_CFG'] = str(out / 'absent.cfg')
    build = Path(BUILD)
    objdir = build / 'src/amd/vulkan/vulkan_radeon.dll.p'
    objects = [objdir / ('winsys_wddm2_radv_wddm2_' + k + '.c.obj') for k in ('cs', 'bo')]
    util = [build / p for p in ('src/vulkan/util/libvulkan_util.a', 'src/util/libmesa_util.a',
                                'src/c11/impl/libmesa_util_c11.a')]
    runtime = [build / p for p in ('src/vulkan/runtime/libvulkan_lite_runtime.a',
                                   'src/vulkan/runtime/libvulkan_instance.a',
                                   'src/compiler/libcompiler.a')]
    programs = []
    # BD-317: since c7456a94 the cs object calls vk_wddm2_monitored_fence_note_submitted. At a tree whose cs source
    # has the call, the queue test also links the real vk_wddm2_monitored_fence.c of the tree (compiled below with
    # FENCE_RENAMES) and the runtime libraries; an older tree links exactly as before.
    fence = (Path(SRC) / QUEUE_TEST).exists() and FENCE_CALL in (Path(SRC) / CS_REL).read_text(
        encoding='utf-8', errors='replace')
    fence_obj = out / 'vk_wddm2_monitored_fence.bd317.obj'
    if (Path(SRC) / QUEUE_TEST).exists():
        links = [*objects, build / 'src/amd/common/libamd_common.a', *util]
        if fence:
            links = [*objects, str(fence_obj), build / 'src/amd/common/libamd_common.a', *runtime, *util,
                     'gdi32.lib']
        programs.append((Path(SRC) / QUEUE_TEST, CS_REL, links,
                         [Path(SRC) / CS_REL, Path(SRC) / WDDM2 / 'radv_wddm2_bo.c',
                          *([Path(SRC) / FENCE_REL] if fence else [])]))
    for sync_test in SYNC_TESTS:
        if (Path(SRC) / sync_test).exists():
            programs.append((Path(SRC) / sync_test, FENCE_REL, runtime + util + ['gdi32.lib'],
                             [Path(SRC) / FENCE_REL]))
    if not programs:
        raise SystemExit('none of the test programs is in ' + SRC)
    record = {'source_head': subprocess.check_output(
        ['git', '-C', SRC, 'rev-parse', 'HEAD'], text=True).strip(), 'inputs': {}, 'programs': {}}
    # HEAD alone does not identify a modified working tree. Keep exact input hashes.
    for test, _, links, sources in programs:
        for p in [test, *sources, *[q for q in links if isinstance(q, Path)]]:
            record['inputs'][str(p)] = sha(p)
    record['inputs'][str(build / 'src/amd/vulkan/vulkan_radeon.dll')] = sha(build / 'src/amd/vulkan/vulkan_radeon.dll')
    ok = True
    record['fence_object'] = fence
    with (out / 'build.log').open('w', encoding='utf-8', errors='replace') as log:
        if fence:
            fcwd, fargv = compile_command(FENCE_REL)
            renames = fence_renames(Path(SRC) / QUEUE_TEST, '/D')
            record['fence_renames'] = renames
            if run([fargv[0], *flags_only(fargv, FENCE_REL), *renames, '/c', '/Fo' + str(fence_obj),
                    str(Path(SRC) / FENCE_REL)], fcwd, log):
                raise SystemExit('vk_wddm2_monitored_fence.c did not compile; see build.log')
            record['inputs'][str(fence_obj)] = sha(fence_obj)
        for test, rel, links, _ in programs:
            which = flavour(compile_command(rel)[1])
            exe = build_program(out, log, test, rel, links)
            vdir = out / test.stem
            vdir.mkdir()
            results = run_tests(str(exe), str(vdir), table(test), env)
            record['programs'][test.stem] = {'exe_sha256': sha(exe), 'flavour': which, 'results': results}
            for name, item in results.items():
                print(f"{test.stem} ({which}) {name}: exit={item['exit']}, checks={item['checks_passed']}, "
                      f"failures={item['checks_failed']}, skipped={item['checks_skipped']}")
            ok = ok and all(case_ok(v, which) for v in results.values())
    (out / 'record.json').write_text(json.dumps(record, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
