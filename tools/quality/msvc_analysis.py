# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Bounded static analysis with the compiler from the actual build commands.

MSVC results use dependency caching. Clang results always execute the analyzer.

MSVC reads the headers that come in with angle brackets (the WDK and the SDK) as external headers: /analyze does
not analyse them, and their compiler warnings are off. A WDK header finding (C28301 in wdm.h) otherwise stopped the
analysis of wddm.c before its own code (BD-555). The sources and their quoted headers keep the warning bar of the
build (its /WX too); /analyze:WX- keeps the analysis findings out of /WX, and the baseline step judges them. Without
--msvc-baseline every analysis finding fails. With it, a finding kind fails when it has more findings than its count
in the baseline (a ratchet, as kmd_tidy.py); --msvc-accept and --msvc-prune write the baseline.
"""
import argparse
from collections import Counter
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
import plistlib
from pathlib import Path
import re
import shutil
import subprocess
import time


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def split_command(command):
    shell = ctypes.windll.shell32
    shell.CommandLineToArgvW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int)]
    shell.CommandLineToArgvW.restype = ctypes.POINTER(wintypes.LPWSTR)
    n = ctypes.c_int()
    ptr = shell.CommandLineToArgvW(command, ctypes.byref(n))
    if not ptr:
        raise ValueError('Cannot parse compiler command')
    try:
        return [ptr[i] for i in range(n.value)]
    finally:
        ctypes.windll.kernel32.LocalFree.argtypes = [ctypes.c_void_p]
        ctypes.windll.kernel32.LocalFree(ptr)


def clang_analysis_command(compiler, argv, report):
    # Preserve the build's target, defines, includes and warning policy. The
    # analyzer emits a plist instead of the build's object/PDB or include trace.
    filtered = [x for x in argv[1:] if not x.lower().startswith(('/fo', '/fd', '/analyze'))
                and x.lower() not in ('/c', '-c', '/showincludes', '--analyze')]
    return [str(compiler), *filtered, '--analyze', '-Xclang', '-analyzer-output=plist-multi-file',
            '-o', str(report)]


def clang_report_passed(code, log, report, baseline=None, cwd=None, source=None):
    if code or re.search(rb'\berror:', log):
        return False
    if not report.is_file():
        return False
    data = plistlib.loads(report.read_bytes())
    diagnostics = data.get('diagnostics')
    if not isinstance(diagnostics, list):
        return False
    # Every textual warning must also have a structured diagnostic. In particular,
    # ignored arguments and incomplete analyzer reports cannot be baselined.
    if len(re.findall(rb'\bwarning:', log)) != len(diagnostics):
        return False
    if not diagnostics:
        return True
    if not baseline or not cwd or not source:
        return False
    if digest(source) != baseline['translation_unit_sha256']:
        return False
    for diagnostic in diagnostics:
        location = diagnostic['location']
        path = (cwd / data['files'][location['file']]).resolve()
        actual = {key: diagnostic[key] for key in ('check_name', 'description', 'issue_context',
                                                   'issue_hash_content_of_line_in_context')}
        actual.update(line=location['line'], col=location['col'], file_sha256=digest(path))
        if not any(all(row.get(k) == v for k, v in actual.items()) and row.get('reason')
                   for row in baseline['diagnostics']):
            return False
    return True


# The MSVC analysis keeps the build's /WX for compiler warnings; /analyze:WX- keeps the analysis findings out of it,
# so that one finding does not end the analysis and the baseline can judge them all.
MSVC_ANALYZE = ['/analyze', '/analyze:WX-', '/analyze:external-', '/external:anglebrackets', '/external:W0']
# "path(line) : warning C6011: text". The analysis codes: C6xxx (PREfast), C26xxx (the lock and the core checks),
# C28xxx (the driver annotations), C33xxx (the security checks).
MSVC_FINDING = re.compile(r'^(?P<path>.+?)\((?P<line>\d+)\)\s*:\s*warning (?P<code>C(?:6\d{3}|2[68]\d{3}|33\d{3})):\s*'
                          r'(?P<text>.*)$')
# Any warning or error line of cl, in any language: the code is not translated.
MSVC_DIAGNOSTIC = re.compile(r'\b(?:warning|error)\s+[A-Z]+\d+\s*:')
# The quotes around a symbol in a message: ASCII, and the English and Polish typographic ones.
MSVC_QUOTED = re.compile('["\'\\u201e\\u201c\\u2018]([^"\'\\u201c\\u201d\\u2018\\u2019\\u201e]+)["\'\\u201d\\u201c\\u2019]')
MSVC_BASELINE_HEAD = [
    '# MSVC /analyze ratchet baseline of the kernel-mode driver: the findings of the day the gate started to read',
    '# wddm.c (BD-555). The gate: tools/quality/msvc_analysis.py --msvc-baseline, run by tools/quality/quick.ps1',
    '# (kmd-analysis). The WDK and SDK headers are external (not analysed).',
    '#',
    '# One line a finding kind: <count><tab><code><tab><file><tab><key><tab><message>[<tab><reason>]. The key is a',
    '# hash of the code, the quoted symbols of the message and the text of the source line, so a line move keeps the',
    '# finding in its line, and the language of the compiler messages does not change it. The message column is for',
    '# the reader only. The gate fails when a key has more findings than its count. --msvc-prune lowers counts after',
    '# a fix; --msvc-accept writes the findings of today, and the reviewer of that change reads each new line.',
    '#',
    '# The reason column says in one line why the code is right as it stands, for a finding that is not going to be',
    '# fixed. Write it by hand; --msvc-prune and --msvc-accept keep it. A line without one is a finding of the day',
    '# the gate started, which nobody has judged yet.',
]


def decode_log(log):
    """cl writes in the code page of its console (UTF-8 on the development PC, 2026-12-15). A log that is not UTF-8
    is read in the console code page, else in the ANSI code page. A wrong guess can only change a key, and a changed
    key fails the gate: it cannot hide a finding."""
    try:
        return log.decode('utf-8')
    except UnicodeDecodeError:
        pass
    pages = []
    try:
        console = ctypes.windll.kernel32.GetConsoleOutputCP()
        if console:
            pages.append('cp%d' % console)
    except (AttributeError, OSError):
        pass
    for page in pages + ['mbcs']:
        try:
            return log.decode(page)
        except (UnicodeDecodeError, LookupError):
            continue
    return log.decode('latin-1')


def relative_to(path, root):
    """A path as a POSIX string relative to root, or the absolute path when it is outside root."""
    try:
        return Path(path).resolve().relative_to(Path(root).resolve()).as_posix()
    except ValueError:
        return Path(path).resolve().as_posix()


def msvc_symbols(text):
    """The quoted symbols of a message. A symbol is a quoted C name or expression ('*Token', 'pData->pData'); quoted
    prose, which the compiler translates ('<function class name> <FunctionName>'), and quoted paths are not
    symbols."""
    text = re.split(r'\s*:?\s*Lines:', text)[0]
    return [s for s in MSVC_QUOTED.findall(text) if re.fullmatch(r'[A-Za-z_*&(][\w*&\->.\[\]()]*', s)]


def msvc_finding_key(code, text, source_line):
    """The line-free key of one finding: the code, the quoted symbols of the message, and the source line without
    its spacing."""
    key = '\n'.join([code, '\x1f'.join(msvc_symbols(text)), re.sub(r'\s+', ' ', source_line).strip()])
    return hashlib.sha256(key.encode('utf-8')).hexdigest()[:16]


def msvc_reader_text(text, source_line):
    """The message column of the baseline: the symbols and the source line. The compiler message is translated (the
    repository is in English) and holds the paths of the machine, so the baseline does not keep it."""
    line = re.sub(r'\s+', ' ', source_line).strip()
    return '%s | %s' % (', '.join(msvc_symbols(text)) or '-', line[:120])


def msvc_findings(log, root):
    """The analysis findings of one cl log: a dict a finding with its place and its key. Raises when a warning
    line is not an analysis finding (a compiler warning that the build's /WX did not stop, a command line warning)
    or when a finding line does not parse, so that nothing passes by its form."""
    text = decode_log(log)
    findings, sources = [], {}
    for raw in text.splitlines():
        line = raw.strip()
        if not MSVC_DIAGNOSTIC.search(line):
            continue
        m = MSVC_FINDING.match(line)
        if not m:
            raise RuntimeError('Not an analysis finding: ' + line[:300])
        path = m['path'].strip()
        if path not in sources:
            try:
                sources[path] = Path(root, path).read_text(encoding='utf-8', errors='replace').splitlines()
            except OSError:
                sources[path] = []
        number = int(m['line'])
        source_line = sources[path][number - 1] if 0 < number <= len(sources[path]) else ''
        findings.append({'file': relative_to(Path(root, path), root), 'line': number, 'code': m['code'],
                         'message': m['text'].strip(), 'key': msvc_finding_key(m['code'], m['text'], source_line),
                         'reader': msvc_reader_text(m['text'], source_line)})
    return findings


def read_msvc_baseline(path):
    rows = {}
    for raw in Path(path).read_text(encoding='utf-8').splitlines():
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        if len(parts) < 4:
            raise ValueError('Malformed baseline line: ' + raw)
        rows[(parts[1], parts[2], parts[3])] = int(parts[0])
    return rows


def read_msvc_reasons(path):
    """The hand-written reason of each baselined finding, which a rewrite keeps."""
    rows = {}
    if path and Path(path).is_file():
        for raw in Path(path).read_text(encoding='utf-8').splitlines():
            parts = raw.split('\t')
            if not raw.startswith('#') and len(parts) > 5 and parts[5]:
                rows[(parts[1], parts[2], parts[3])] = parts[5]
    return rows


def write_msvc_baseline(path, counts, messages, reasons=None):
    out = list(MSVC_BASELINE_HEAD)
    reasons = reasons or {}
    for k in sorted(counts):
        row = [str(counts[k]), k[0], k[1], k[2], messages.get(k, '')]
        if reasons.get(k):
            row.append(reasons[k])
        out.append('\t'.join(row))
    Path(path).write_text('\n'.join(out) + '\n', encoding='utf-8', newline='\n')


def count_msvc(findings):
    return Counter((f['code'], f['file'], f['key']) for f in findings)


def msvc_new_findings(findings, allowance):
    """The finding kinds above their baseline counts: {(code, file, key): (count, allowed)}."""
    counts = count_msvc(findings)
    return {k: (n, allowance.get(k, 0)) for k, n in counts.items() if n > allowance.get(k, 0)}


def unique_msvc(per_unit):
    """A header finding comes once from every translation unit that includes the header: count it once. Two equal
    findings of one unit stay two."""
    merged, first = Counter(), {}
    for findings in per_unit:
        counts = Counter((f['file'], f['line'], f['code'], f['message']) for f in findings)
        for f in findings:
            first.setdefault((f['file'], f['line'], f['code'], f['message']), f)
        for k, n in counts.items():
            merged[k] = max(merged[k], n)
    return [first[k] for k in sorted(merged) for _ in range(merged[k])]


def judge_msvc(args, per_unit):
    """The baseline step of the MSVC findings of all units: accept, prune, or fail on a finding kind above its
    count. Returns the report lines."""
    baseline = getattr(args, 'msvc_baseline', None)
    findings = unique_msvc(per_unit)
    messages = {}
    for f in findings:
        messages.setdefault((f['code'], f['file'], f['key']), f['reader'])
    reasons = read_msvc_reasons(baseline)
    lines = []
    if getattr(args, 'msvc_accept', False):
        write_msvc_baseline(baseline, count_msvc(findings), messages, reasons)
        lines.append('%s: %d lines written from %d findings' % (baseline, len(count_msvc(findings)), len(findings)))
    allowance = read_msvc_baseline(baseline) if baseline else {}
    new = msvc_new_findings(findings, allowance)
    counts = count_msvc(findings)
    if getattr(args, 'msvc_prune', False) and not new:
        kept = {k: min(n, counts[k]) for k, n in allowance.items() if counts.get(k)}
        write_msvc_baseline(baseline, kept, messages, reasons)
        lines.append('%s: pruned to %d lines' % (baseline, len(kept)))
        allowance = kept
    report = args.out / 'new-findings.txt'
    if new:
        text = []
        for k, (n, allowed) in sorted(new.items()):
            text.append('new %s in %s (%d, baseline %d), key %s:' % (k[0], k[1], n, allowed, k[2]))
            text += ['  %s:%d %s' % (f['file'], f['line'], f['message']) for f in findings
                     if (f['code'], f['file'], f['key']) == k]
        report.write_text('\n'.join(text) + '\n', encoding='utf-8')
        raise RuntimeError('Analysis found %d new finding kind(s); %s' % (len(new), report))
    lower = sum(1 for k, n in allowance.items() if counts.get(k, 0) < n)
    lines.append('msvc analysis: %d findings, %d new, %d baseline lines above today (--msvc-prune)' % (
        len(findings), 0, lower))
    return lines


def run(args):
    args.out = args.out.resolve()
    if (getattr(args, 'msvc_accept', False) or getattr(args, 'msvc_prune', False)) and not getattr(args, 'msvc_baseline', None):
        raise ValueError('--msvc-accept and --msvc-prune need --msvc-baseline')
    db = json.loads(args.database.read_text(encoding='utf-8-sig'))
    selected = [e for e in db if re.search(args.match, e['file'].replace('\\', '/'))]
    if not selected:
        raise ValueError('No compilation commands matched')
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / 'new-findings.txt').unlink(missing_ok=True)
    results = []
    # The MSVC units: their findings, and the cache records that are written when the baseline step passes.
    per_unit, pending = [], []
    for entry in selected:
        start = time.monotonic()
        cwd = Path(entry['directory'])
        argv = entry.get('arguments') or split_command(entry['command'])
        compiler = Path(shutil.which(argv[0]) or argv[0]).resolve()
        if compiler.name.lower() not in ('cl.exe', 'clang-cl.exe'):
            raise ValueError('Expected cl.exe or clang-cl.exe, found '+str(compiler))
        source = (cwd / entry['file']).resolve()
        ident = hashlib.sha256(str(source).encode()).hexdigest()[:16]
        out = args.out / ident
        out.mkdir(exist_ok=True)
        record = out / 'pass.json'
        if compiler.name.lower() == 'clang-cl.exe':
            record.unlink(missing_ok=True)
            report = out / 'analysis.plist'
            report.unlink(missing_ok=True)
            cmd = clang_analysis_command(compiler, argv, report)
            before = digest(source)
            try:
                result = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=args.timeout)
            except subprocess.TimeoutExpired as exc:
                (out / 'analysis.log').write_bytes((exc.stdout or b'') + (exc.stderr or b''))
                raise RuntimeError('Analysis deadline: ' + str(source))
            log = result.stdout + result.stderr
            (out / 'analysis.log').write_bytes(log)
            baseline = json.loads(args.clang_baseline.read_text()) if args.clang_baseline else None
            if not clang_report_passed(result.returncode, log, report, baseline, cwd, source):
                raise RuntimeError('Clang analysis failed: ' + str(source) + '; ' + str(out / 'analysis.log'))
            if before != digest(source):
                raise RuntimeError('Source changed during analysis')
            record.write_text(json.dumps({'compiler': str(compiler), 'compiler_sha256': digest(compiler),
                                         'source_sha256': before, 'command': cmd,
                                         'report_sha256': digest(report), 'cached': False,
                                         'baseline_sha256': digest(args.clang_baseline) if baseline else None}, indent=2))
            results.append({'file': str(source), 'status': 'PASS',
                            'seconds': round(time.monotonic() - start, 3)})
            continue
        # Include lookup order and new shadowing headers are inputs too.
        include_dirs = [x[2:].strip('"') for x in argv[1:] if x.lower().startswith('/i') or x.startswith('-I')]
        include_dirs += os.environ.get('INCLUDE', '').split(';')
        names = []
        for directory in sorted(set(include_dirs)):
            if not directory:
                continue
            root = (cwd / directory).resolve()
            if root.is_dir():
                names += [str(p) for p in root.rglob('*') if p.is_file() and p.suffix.lower() in ('.h','.hpp','.inl','.inc')]
        tools = [compiler] + sorted(compiler.parent.glob('*.dll'))
        signature = hashlib.sha256(json.dumps({
            'argv':argv, 'cwd':str(cwd), 'checker':digest(__file__),
            'tools':{str(p):digest(p) for p in tools},
            'include':os.environ.get('INCLUDE',''), 'headers':sorted(set(names)),
        },sort_keys=True).encode()).hexdigest()
        # A cached unit gives its stored findings to the baseline step, which runs again every time.
        if record.exists() and not args.force and os.environ.get('BC250_GATE_NOCACHE') != '1':
            old = json.loads(record.read_text())
            if old['signature'] == signature and all(Path(p).is_file() and digest(p)==h for p,h in old['dependencies'].items()):
                per_unit.append(old['findings'])
                results.append({'file':str(source),'status':'CACHED','seconds':round(time.monotonic()-start,3)})
                continue
        record.unlink(missing_ok=True)
        # Keep all original defines/include paths and warning choices (the build's /WX too), redirect outputs.
        filtered = [x for x in argv[1:] if not x.lower().startswith(('/fo','/fd','/analyze'))]
        cmd = [str(compiler), *filtered, *MSVC_ANALYZE, '/we4013', '/we4020', '/we4024',
               '/sourceDependencies',str(out/'dependencies.json'),'/Fo'+str(out/'analysis.obj'),'/Fd'+str(out/'analysis.pdb')]
        before = digest(source)
        try:
            result = subprocess.run(cmd,cwd=cwd,capture_output=True,timeout=args.timeout)
        except subprocess.TimeoutExpired as exc:
            (out/'analysis.log').write_bytes((exc.stdout or b'')+(exc.stderr or b''))
            raise RuntimeError('Analysis deadline: '+str(source))
        log = result.stdout+result.stderr
        (out/'analysis.log').write_bytes(log)
        if result.returncode:
            raise RuntimeError('Analysis failed: '+str(source)+'; '+str(out/'analysis.log'))
        try:
            found = msvc_findings(log, cwd)
        except RuntimeError as exc:
            raise RuntimeError('Analysis failed: %s; %s; %s' % (source, out/'analysis.log', exc))
        deps = json.loads((out/'dependencies.json').read_text(encoding='utf-8-sig'))['Data']
        paths = set(deps.get('Includes', [])) | {str(source)}
        hashes = {str(Path(p).resolve()):digest(p) for p in paths}
        if before != hashes[str(source)]:
            raise RuntimeError('Source changed during analysis')
        per_unit.append(found)
        pending.append((record, {'signature':signature,'dependencies':hashes,'command':cmd,'findings':found}))
        results.append({'file':str(source),'status':'PASS','seconds':round(time.monotonic()-start,3)})
    lines = judge_msvc(args, per_unit) if per_unit else []
    for record, data in pending:
        record.write_text(json.dumps(data, indent=2))
    (args.out/'summary.json').write_text(json.dumps(results,indent=2))
    for row in results:
        print(row['status'],row['seconds'],Path(row['file']).name)
    for line in lines:
        print(line)


if __name__ == '__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--database',type=Path,required=True)
    p.add_argument('--match',required=True)
    p.add_argument('--out',type=Path,required=True)
    p.add_argument('--timeout',type=int,default=60)
    p.add_argument('--force',action='store_true')
    p.add_argument('--clang-baseline', type=Path)
    p.add_argument('--msvc-baseline', type=Path, help='the ratchet baseline of the MSVC findings (its head says how)')
    g = p.add_mutually_exclusive_group()
    g.add_argument('--msvc-prune', action='store_true', help='lower the baseline to the findings of today')
    g.add_argument('--msvc-accept', action='store_true',
                   help='write every finding of today into the baseline (a human reviews the diff)')
    run(p.parse_args())
