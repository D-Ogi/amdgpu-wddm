# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Negative control of the kmd-analysis gate (BD-555): a new /analyze finding in wddm.c fails the gate.

The control takes the build command of wddm.c from the KMD compile database, and analyses a copy of wddm.c with one
added function that dereferences NULL (C6011). It runs msvc_analysis.py with the baseline of the gate. The gate
must refuse the copy with exactly one new finding kind, and that kind must name the added pointer: a refusal for
another reason (a finding of the baseline that does not match, a header finding, a compile error) is a FAIL of the
control. The copy keeps the repository-relative path of wddm.c under its own root, because the baseline names a
finding by that path, and the directory of the original goes first on the include path, so its quoted headers are
found.

python tools/quality/kmd_analysis_control.py --database <Out>/kmd/compile_commands.json
    --msvc-baseline tools/quality/msvc_kmd_baseline.txt --out <dir>
"""
import argparse
import contextlib
import io
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import msvc_analysis  # noqa: E402

POINTER = 'bc250AnalysisControlPointer'
CONTROL = ('\n/* tools/quality/kmd_analysis_control.py: one new analysis finding (C6011). Never in a build. */\n'
           'int Bc250AnalysisControl(void);\n'
           'int Bc250AnalysisControl(void) { int* %s = NULL; return *%s; }\n' % (POINTER, POINTER))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('--database', type=Path, required=True)
    p.add_argument('--msvc-baseline', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--timeout', type=int, default=120)
    args = p.parse_args(argv)
    out = args.out.resolve()
    db = json.loads(args.database.read_text(encoding='utf-8-sig'))
    entries = [e for e in db if re.search(r'/driver/kmd/wddm\.c$', e['file'].replace('\\', '/'))]
    if len(entries) != 1:
        print('kmd-analysis control: FAIL, %d entries for wddm.c in %s' % (len(entries), args.database))
        return 1
    entry = entries[0]
    original = (Path(entry['directory']) / entry['file']).resolve()
    try:
        relative = original.relative_to(Path(entry['directory']).resolve())
    except ValueError:
        print('kmd-analysis control: FAIL, wddm.c is outside the directory of its command')
        return 1
    root = out / 'tree'
    copy = root / relative
    copy.parent.mkdir(parents=True, exist_ok=True)
    copy.write_bytes(original.read_bytes() + CONTROL.encode('utf-8'))
    command = list(entry.get('arguments') or msvc_analysis.split_command(entry['command']))
    named = [i for i, a in enumerate(command) if i and Path(entry['directory'], a).resolve() == original]
    if len(named) != 1:
        print('kmd-analysis control: FAIL, the command of wddm.c names its source %d times' % len(named))
        return 1
    command[named[0]] = str(copy)
    command.insert(1, '/I' + str(original.parent))
    control_db = out / 'compile_commands.json'
    control_db.write_text(json.dumps([{'directory': str(root), 'file': str(copy), 'arguments': command}]),
                          encoding='utf-8')
    run_args = argparse.Namespace(database=control_db, match=r'/wddm\.c$', out=out / 'analysis',
                                  timeout=args.timeout, force=True, clang_baseline=None,
                                  msvc_baseline=args.msvc_baseline, msvc_accept=False, msvc_prune=False)
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            msvc_analysis.run(run_args)
    except RuntimeError as exc:
        report = out / 'analysis' / 'new-findings.txt'
        text = report.read_text(encoding='utf-8') if report.is_file() else ''
        kinds = [line for line in text.splitlines() if line.startswith('new ')]
        if len(kinds) == 1 and kinds[0].startswith('new C6011 ') and POINTER in text:
            print('kmd-analysis control: PASS, the gate refused the one added finding (C6011 %s) in wddm.c' % POINTER)
            return 0
        print('kmd-analysis control: FAIL, the gate refused the copy for another reason: %s' % exc)
        for line in text.splitlines()[:12]:
            print('  ' + line)
        return 1
    print('kmd-analysis control: FAIL, the gate passed a wddm.c with a new C6011')
    return 1


if __name__ == '__main__':
    sys.exit(main())
