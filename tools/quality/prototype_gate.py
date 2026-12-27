# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Prove that a C build stops at a call that does not fit its prototype.

The gate takes the compiler of each selected command, and its options for warnings and for the C version in the
spellings of cl and clang-cl. With them it compiles one right call and the two wrong calls that an option can let
pass. A wrong number of arguments is not one of them: it is an error in cl and in clang-cl, not a warning. The gate
does not read the options that a command keeps in another file, so it refuses such a command. Run it in the same
MSVC environment as the build. No GPU or lab access.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess

# A call, and the text that must be in its refusal: from cl or from clang.
CASES = (
    ('valid', 'int declared(int a, int b); int main(void) { return declared(1, 2); }', None),
    ('missing', 'int main(void) { return undeclared(1, 2); }', ('C4013', 'undeclared function')),
    ('not-a-pointer', 'int declared(int* a); int main(void) { return declared(1); }', ('C4024', 'integer to pointer')),
)


def compiler_and_warnings(command):
    """The compiler of a command, and its options for warnings and for the C version, in their order."""
    argv = [a.replace('"', '') for a in re.findall(r'(?:[^\s"]|"[^"]*")+', command)]
    for a in argv[1:]:
        if re.match(r'(?i)@|(/clang:)?--warning-suppression-mappings', a):
            raise SystemExit('FAIL: the gate cannot read the options behind '+a)
    # clang-cl takes an option of clang itself behind /clang:, and such an option can switch a refusal off.
    return argv[0], tuple(a for a in argv[1:] if re.match(r'(?i)(/clang:)?[-/](w|std[:=])', a))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--compile-commands', required=True, type=Path)
    ap.add_argument('--out', required=True, type=Path)
    ap.add_argument('--match', default=r'/src/amd/vulkan/')
    args = ap.parse_args()
    # utf-8-sig, not utf-8: Windows PowerShell 5.1 writes a byte-order mark for `Set-Content -Encoding utf8` and
    # PowerShell 7 does not, so the build host decided whether this gate could read its own compile_commands.json.
    entries = json.loads(args.compile_commands.read_text(encoding='utf-8-sig'))
    selected = [e for e in entries if re.search(args.match, e['file'].replace('\\', '/')) and e['file'].endswith('.c')]
    if not selected:
        raise SystemExit('FAIL: no selected C compilation commands')
    configurations = {}
    for entry in selected:
        command = entry.get('command') or subprocess.list2cmdline(entry['arguments'])
        configurations.setdefault(compiler_and_warnings(command), entry['file'])
    args.out.mkdir(parents=True, exist_ok=True)
    for group, ((compiler, flags), first) in enumerate(sorted(configurations.items())):
        for name, source, refusal in CASES:
            path = args.out / (str(group)+'-'+name+'.c')
            path.write_text(source+'\n', encoding='utf-8')
            proc = subprocess.run([compiler, '/nologo', '/c', *flags, str(path), '/Fo'+str(path.with_suffix('.obj'))],
                                  capture_output=True)
            output = proc.stdout + proc.stderr
            path.with_suffix('.log').write_bytes(output)
            if refusal is None:
                ok = proc.returncode == 0
            else:
                ok = proc.returncode != 0 and any(text.encode() in output for text in refusal)
            if not ok:
                raise SystemExit('FAIL: the call "'+name+'" with the options of '+first+'; see '
                                 + str(path.with_suffix('.log')))
    print('PASS:', len(selected), 'selected C commands;', len(configurations),
          'compiler and warning configurations, each takes the right call and refuses the two wrong ones')


if __name__ == '__main__':
    main()
