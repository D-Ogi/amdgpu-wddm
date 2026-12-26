# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""clang-tidy cognitive complexity and function size ratchet gate for KMD.

    kmd_complexity.py --database <out>/kmd/compile_commands.json --out <dir>            the gate
    kmd_complexity.py ... --advisory                                                    warn only (exit 0)
    kmd_complexity.py ... --prune                                                       lower caps to today
    kmd_complexity.py ... --accept                                                      record today's caps

Runs only the two AST readability checks in driver/kmd/.clang-tidy-complexity
(readability-function-cognitive-complexity and readability-function-size) using the
clang-cl replay database built by kmd_clang.py.

Unlike kmd_tidy.py (which hashes diagnostic text verbatim for binary defect checks),
this gate uses a metric-aware ratchet keyed by (metric, file, function):
  - A new function exceeding a threshold fails (or warns in --advisory mode).
  - A baselined function whose metric increases (e.g. complexity 37 -> 38) fails.
  - A baselined function whose metric decreases (e.g. complexity 37 -> 30) PASSES
    and prints a prune note so refactoring is never punished by the baseline.
  - A compile error or non-zero clang-tidy exit ALWAYS fails (even with --advisory).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kmd_clang  # noqa: E402

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
CONFIG = REPO / 'driver' / 'kmd' / '.clang-tidy-complexity'
BASELINE = HERE / 'kmd_complexity_baseline.txt'
MATCH = r'/driver/(kmd|shim)/[^/]+\.c$'

# Allowlist KMD and shim directories and exclude upstream/imported/generated trees.
INCLUDED_PREFIXES = (
    'driver/kmd/',
    'driver/shim/',
)

EXCLUDED_PREFIXES = (
    'driver/shim/dml201/',
    'driver/shim/generated/',
    'driver/amdgpu-import/',
    'driver/contract/',
    'driver/state/',
    'third_party/',
)

_WARN_RE = re.compile(
    r'^(?P<file>.+?)(?::(?P<l1>\d+):(?P<c1>\d+):|\((?P<l2>\d+),(?P<c2>\d+)\)\s*:)\s*'
    r'warning:\s*(?P<msg>.*?)\s*\[(?P<check>[^\]]+)\]\s*$'
)
_NOTE_RE = re.compile(
    r'^(?P<file>.+?)(?::(?P<l1>\d+):(?P<c1>\d+):|\((?P<l2>\d+),(?P<c2>\d+)\)\s*:)\s*'
    r'note:\s*(?P<msg>.*?)\s*$'
)
_ERROR_RE = re.compile(
    r'^(?!\s*\d+\s*\|)(?:'
    r'.+?(?::\d+:\d+:|\(\d+,\d+\)\s*:)\s*(?:fatal\s+)?error:|'
    r'(?:[^\r\n]*?(?:clang-tidy|clang-cl)(?:\.exe)?:\s*)?(?:fatal\s+)?error:|'
    r'LLVM ERROR:|'
    r'Error while )',
    re.M,
)

_COG_RE = re.compile(
    r"^function '(?P<func>[^']+)' has cognitive complexity of (?P<val>\d+) \(threshold (?P<thresh>\d+)\)$"
)
_SIZE_WARN_RE = re.compile(
    r"^function '(?P<func>[^']+)' exceeds recommended size/complexity thresholds$"
)
_SIZE_LINES_RE = re.compile(r'^(?P<val>\d+) lines\b.*\(threshold (?P<thresh>\d+)\)$')
_SIZE_PARAMS_RE = re.compile(r'^(?P<val>\d+) parameters \(threshold (?P<thresh>\d+)\)$')
_SIZE_NEST_RE = re.compile(r'^nesting level (?P<val>\d+) starts here \(threshold (?P<thresh>\d+)\)$')

BASELINE_HEAD = [
    '# Copyright (c) 2026 D-Ogi',
    '# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0',
    '# kmd-complexity metric-aware ratchet baseline: cognitive complexity and function size caps',
    '# for driver/kmd and driver/shim sources (excluding dml201/ and generated/;',
    '# config: driver/kmd/.clang-tidy-complexity, gate: tools/quality/kmd_complexity.py).',
    '#',
    '# One line per (metric, file, function):',
    '#   <max_allowed><tab><metric><tab><file><tab><function>[<tab><reason>]',
    '#',
    '# Metric-aware ratchet: a function whose measured value stays at or below <max_allowed>',
    '# passes (lowering it prints a prune note); an increase or a new function over threshold',
    '# fails (or warns with --advisory). --prune lowers caps; --accept writes today\'s values.',
]


def _in_scope(rel_path):
    if not any(rel_path.startswith(prefix) for prefix in INCLUDED_PREFIXES):
        return False
    if any(rel_path.startswith(prefix) for prefix in EXCLUDED_PREFIXES):
        return False
    return True


def parse_output(text, repo):
    """Parse clang-tidy complexity and function-size findings into metric records."""
    found = []
    pending_size = None
    for raw in text.splitlines():
        line_s = raw.strip()
        wm = _WARN_RE.match(line_s)
        if wm:
            pending_size = None
            check = wm.group('check')
            msg = wm.group('msg')
            line_no = int(wm.group('l1') or wm.group('l2'))
            rel = kmd_clang.repo_relative(str(Path(wm.group('file')).resolve()), repo)
            if not _in_scope(rel):
                continue
            if check == 'readability-function-cognitive-complexity':
                cm = _COG_RE.match(msg)
                if cm:
                    found.append({
                        'metric': 'cognitive-complexity',
                        'file': rel,
                        'function': cm.group('func'),
                        'line': line_no,
                        'value': int(cm.group('val')),
                        'threshold': int(cm.group('thresh')),
                    })
            elif check == 'readability-function-size':
                sm = _SIZE_WARN_RE.match(msg)
                if sm:
                    pending_size = (rel, sm.group('func'), line_no)
            continue

        if pending_size is not None:
            nm = _NOTE_RE.match(line_s)
            if nm:
                nmsg = nm.group('msg')
                rel, func, line_no = pending_size
                for metric, pat in (
                    ('function-lines', _SIZE_LINES_RE),
                    ('function-parameters', _SIZE_PARAMS_RE),
                    ('function-nesting', _SIZE_NEST_RE),
                ):
                    mm = pat.match(nmsg)
                    if mm:
                        found.append({
                            'metric': metric,
                            'file': rel,
                            'function': func,
                            'line': line_no,
                            'value': int(mm.group('val')),
                            'threshold': int(mm.group('thresh')),
                        })
                        break
    return found


def aggregate_metrics(findings):
    """Deduplicate header findings and take the maximum measured metric per (metric, file, function)."""
    best = {}
    for f in findings:
        key = (f['metric'], f['file'], f['function'])
        prev = best.get(key)
        if prev is None or f['value'] > prev['value']:
            best[key] = dict(f)
    return best


def read_baseline(path):
    caps = {}
    reasons = {}
    if not Path(path).is_file():
        return caps, reasons
    for raw in Path(path).read_text(encoding='utf-8-sig').splitlines():
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        if len(parts) < 4:
            raise ValueError('Malformed baseline line: ' + raw)
        key = (parts[1], parts[2], parts[3])
        if key in caps:
            raise ValueError('Duplicate baseline key: ' + '\t'.join(key))
        val = int(parts[0])
        if val < 1:
            raise ValueError('Baseline cap must be >= 1: ' + raw)
        caps[key] = val
        if len(parts) >= 5:
            reason = '\t'.join(parts[4:]).strip()
            if reason:
                reasons[key] = reason
    return caps, reasons


def write_baseline(path, caps, reasons=None):
    out = list(BASELINE_HEAD)
    reasons = reasons or {}
    for k in sorted(caps):
        row = [str(caps[k]), k[0], k[1], k[2]]
        if reasons.get(k):
            row.append(reasons[k])
        out.append('\t'.join(row))
    Path(path).write_text('\n'.join(out) + '\n', encoding='utf-8', newline='\n')


def compare(measured, caps):
    """Return (regressions, improvements) dictionaries for a metric-aware ratchet."""
    regressions = {}
    improvements = {}
    for k, row in measured.items():
        val = row['value']
        if k not in caps:
            regressions[k] = (val, None, row['threshold'], row['line'])
        elif val > caps[k]:
            regressions[k] = (val, caps[k], row['threshold'], row['line'])
        elif val < caps[k]:
            improvements[k] = (val, caps[k])
    for k, cap in caps.items():
        if k not in measured:
            improvements[k] = (0, cap)
    return regressions, improvements


def run_one(entry, clang_tidy, config, database_dir, timeout):
    source = str(Path(entry['directory'], entry['file']))
    cmd = [str(clang_tidy), '--quiet', '--config-file=' + str(config), '-p', str(database_dir), source]
    start = time.monotonic()
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return {'file': source, 'code': None, 'output': f'timeout after {timeout} s',
                'seconds': round(time.monotonic() - start, 2)}
    text = (r.stdout + r.stderr).decode('utf-8', errors='replace')
    return {'file': source, 'code': r.returncode, 'output': text,
            'seconds': round(time.monotonic() - start, 2)}


def main(argv=None):
    ap = argparse.ArgumentParser(description='clang-tidy complexity and function size ratchet gate.')
    ap.add_argument('--database', required=True, help='Path to compile_commands.json.')
    ap.add_argument('--out', required=True, help='Output directory for replayed DB and reports.')
    ap.add_argument('--repo', default=str(REPO), help='Repository root for relative paths.')
    ap.add_argument('--match', default=MATCH, help='Regex selecting translation units to analyse.')
    ap.add_argument('--config', default=str(CONFIG), help='clang-tidy complexity config file.')
    ap.add_argument('--baseline', default=str(BASELINE), help='Metric ratchet baseline file.')
    ap.add_argument('--llvm', default=str(kmd_clang.default_llvm_bin()), help='LLVM bin directory.')
    ap.add_argument('--jobs', type=int, default=4, help='Parallel clang-tidy workers.')
    ap.add_argument('--timeout', type=int, default=180, help='Per-TU timeout in seconds.')
    ap.add_argument('--advisory', action='store_true', help='Report regressions as warnings (exit 0).')
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--prune', action='store_true', help='Lower baseline caps to current values.')
    mode.add_argument('--accept', action='store_true', help='Write today\'s measured caps into baseline.')
    args = ap.parse_args(argv)
    if args.jobs < 1:
        ap.error('--jobs must be >= 1')
    if args.timeout < 1:
        ap.error('--timeout must be >= 1')
    if (args.prune or args.accept) and args.match != MATCH:
        print('kmd-complexity: --prune and --accept require the default --match filter', file=sys.stderr)
        return 2

    repo = Path(args.repo).resolve()
    llvm = Path(args.llvm)
    clang_tidy = llvm / 'clang-tidy.exe'
    clang_cl = llvm / 'clang-cl.exe'
    config = Path(args.config).resolve()
    for label, p in (('clang-tidy', clang_tidy), ('clang-cl', clang_cl), ('config', config)):
        if not p.is_file():
            print(f'kmd-complexity: {label} not found at {p}', file=sys.stderr)
            return 2

    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    db_dir = out_dir / 'db'
    db_dir.mkdir(parents=True, exist_ok=True)
    try:
        entries = kmd_clang.load_entries(Path(args.database), args.match)
        translated = [
            {'directory': e['directory'], 'file': str(Path(e['directory'], e['file'])),
             'arguments': kmd_clang.clang_cl_argv(e, clang_cl)}
            for e in entries
        ]
    except (OSError, ValueError, re.error) as exc:
        print(f'kmd-complexity: cannot load compile database: {exc}', file=sys.stderr)
        return 2
    in_scope_rels = [
        kmd_clang.repo_relative(str(Path(e['file']).resolve()), repo)
        for e in translated
    ]
    in_scope_units = [rel for rel in in_scope_rels if _in_scope(rel)]
    if not in_scope_units:
        print(
            f'kmd-complexity: compile database has 0 in-scope translation unit(s) under {repo} '
            f'(loaded {len(translated)} unit(s))',
            file=sys.stderr,
        )
        return 2
    if args.match == MATCH and len(in_scope_units) != len(translated):
        print(
            f'kmd-complexity: compile database has {len(translated) - len(in_scope_units)} '
            f'out-of-scope translation unit(s) under {repo}',
            file=sys.stderr,
        )
        return 2
    analyzed_units = set(in_scope_units)
    if args.prune or args.accept:
        existing_caps, _ = read_baseline(args.baseline)
        missing_units = sorted({
            k[1] for k in existing_caps
            if k[1].endswith('.c') and (repo / k[1]).is_file() and k[1] not in analyzed_units
        })
        if missing_units:
            print(
                f'kmd-complexity: refusing --prune/--accept on partial compile database '
                f'({len(missing_units)} baselined source file(s) not analyzed, e.g. {missing_units[0]})',
                file=sys.stderr,
            )
            return 2
    (db_dir / 'compile_commands.json').write_text(json.dumps(translated, indent=1), encoding='utf-8')

    results = []
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futs = [pool.submit(run_one, e, clang_tidy, config, db_dir, args.timeout) for e in translated]
        for fut in futs:
            results.append(fut.result())

    broken = []
    raw_findings = []
    for res in results:
        if res['code'] is None or res['code'] != 0 or _ERROR_RE.search(res['output']):
            broken.append({'file': kmd_clang.repo_relative(res['file'], repo),
                           'code': res['code'], 'output': res['output'][:1000]})
        raw_findings.extend(parse_output(res['output'], repo))

    measured = aggregate_metrics(raw_findings)
    measured_caps = {k: row['value'] for k, row in measured.items()}
    caps, reasons = read_baseline(args.baseline)
    regressions, improvements = compare(measured, caps)

    if broken:
        for b in broken:
            print(f"kmd-complexity: FAIL clang-tidy error in {b['file']} (exit {b['code']}): {b['output']}",
                  file=sys.stderr)
        code = 1
    elif args.accept:
        write_baseline(args.baseline, measured_caps, reasons)
        print(f'kmd-complexity: accepted {len(measured_caps)} metric cap(s) across {len(entries)} unit(s)')
        caps, _ = read_baseline(args.baseline)
        regressions, improvements = compare(measured, caps)
        code = 0
    else:
        for k, (val, cap, thresh, line_no) in sorted(regressions.items()):
            tag = 'WARN' if args.advisory else 'NEW'
            cap_s = f'cap {cap}' if cap is not None else f'threshold {thresh}'
            print(f'  {tag} {k[1]}:{line_no} {k[2]} [{k[0]}]: {val} > {cap_s}')
        if args.prune and not regressions:
            pruned = {k: min(cap, measured_caps[k]) for k, cap in caps.items() if k in measured_caps}
            write_baseline(args.baseline, pruned, reasons)
            print(f'kmd-complexity: pruned baseline to {len(pruned)} cap(s)')
            caps, _ = read_baseline(args.baseline)
            regressions, improvements = compare(measured, caps)
        elif args.prune and regressions:
            print('kmd-complexity: baseline not pruned while regressions exist')
        if improvements:
            print(f'kmd-complexity: {len(improvements)} cap(s) improved (--prune lowers the line)')
        print(f'kmd-complexity: {len(entries)} unit(s), {len(measured)} metric(s) over threshold, '
              f'{len(regressions)} regression(s)')
        code = 0 if (not regressions or args.advisory) else 1

    per_metric = {}
    for k in measured:
        per_metric[k[0]] = per_metric.get(k[0], 0) + 1
    (out_dir / 'findings.json').write_text(
        json.dumps([measured[k] for k in sorted(measured)], indent=2) + '\n',
        encoding='utf-8', newline='\n')
    (out_dir / 'report.json').write_text(json.dumps({
        'units': len(entries),
        'metrics': len(measured),
        'per_metric': per_metric,
        'regressions': len(regressions),
        'improvements': len(improvements),
        'broken': broken,
        'advisory': args.advisory,
    }, indent=2) + '\n', encoding='utf-8', newline='\n')
    return code


if __name__ == '__main__':
    sys.exit(main())
