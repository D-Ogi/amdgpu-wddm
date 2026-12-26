# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Token-based code duplication detector with a line-number-free ratchet baseline.

    code_duplication.py --root <repo> --out <dir>                    the ratchet gate
    code_duplication.py --root <repo> --out <dir> --advisory         warn only (exit 0)
    code_duplication.py --root <repo> --out <dir> --prune            lower baseline to today
    code_duplication.py --root <repo> --out <dir> --accept           record today's clones

Scans authored C, C++, C#, and PowerShell production sources under driver/, compute/hip/,
tools/win/, and tools/release/. Third-party/imported/foreign files, generated sources,
shader disassembly headers, and unit tests are excluded by default so the gate focuses on
duplicated authored production logic.

Identifiers and literals are normalized ($ID, $NUM, $STR) while language keywords and
structural operators stay verbatim, catching copy-pasted blocks even after renaming variables.
The ratchet baseline is keyed by sorted file pair (file_a, file_b) and counts the union of
tokens covered by repeated qualifying windows across the pair without line numbers or window
hashes, so editing inside a known clone shrinks the covered set and passes. Per-pair covered
line spans are written to clones.json when --out is used.
"""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
DEFAULT_BASELINE = HERE / 'code_duplication_baseline.txt'
DEFAULT_MIN_TOKENS = 120
DEFAULT_MIN_LINES = 12
PAIR_TOLERANCE = 12

SCAN_ROOTS = (
    'driver/kmd',
    'driver/shim',
    'driver/umd',
    'driver/contract',
    'compute/hip',
    'tools/win',
    'tools/release',
)

EXTENSIONS = {'.c', '.h', '.cpp', '.hpp', '.inc', '.cs', '.ps1'}

EXCLUDED_PATH_PARTS = (
    '/amdgpu-import/',
    '/phoenix/upstream/',
    '/dml201/',
    '/third_party/',
    '/uapi-shim/',
    '/gen/',
    '/generated/',
    '/test/',
    '/tests/',
    '/obj/',
    '/bin/',
)

EXCLUDED_FILES = {
    'driver/umd/d3d12/ddi-ladder.h',
    'driver/kmd/chip_table_gen.h',
}

GENERATED_NAME_RE = re.compile(r'(?:\.generated\.|-program\.h$)', re.IGNORECASE)

TEST_NAME_RE = re.compile(
    r'(?:^|/)('
    r'test[-_].*|'
    r'.*[-_]test\.[^/]+|'
    r'.*Tests\.cs|'
    r'UnitTests\.cs'
    r')$',
    re.IGNORECASE,
)

C_KEYWORDS = {
    'auto', 'break', 'case', 'char', 'const', 'continue', 'default', 'do',
    'double', 'else', 'enum', 'extern', 'float', 'for', 'goto', 'if',
    'inline', 'int', 'long', 'register', 'restrict', 'return', 'short',
    'signed', 'sizeof', 'static', 'struct', 'switch', 'typedef', 'union',
    'unsigned', 'void', 'volatile', 'while', 'bool', 'true', 'false', 'null',
    'nullptr', 'class', 'namespace', 'using', 'template', 'typename', 'public',
    'private', 'protected', 'virtual', 'override', 'noexcept', 'try', 'catch',
    'throw', 'new', 'delete', 'this', 'operator', 'explicit', 'constexpr',
    'static_cast', 'reinterpret_cast', 'const_cast', 'static_assert',
    'foreach', 'in', 'out', 'ref', 'var', 'string', 'object', 'decimal',
    'finally', 'lock', 'readonly', 'sealed', 'abstract', 'interface', 'async',
    'await', 'yield', 'is', 'as', 'params', 'checked', 'unchecked',
}

PS_KEYWORDS = {
    'if', 'elseif', 'else', 'for', 'foreach', 'while', 'do', 'until', 'switch',
    'break', 'continue', 'return', 'function', 'filter', 'param', 'begin',
    'process', 'end', 'try', 'catch', 'finally', 'throw', 'trap', 'in',
    'class', 'enum', 'using', 'exit',
}

# Tokenizer for C, C++, and C# (handles C# @"..."/$@"..."/@$"..." verbatim strings,
# C++ R"d(...)d" raw strings, C++14 digit separators, u8/u/U/L prefixes, and '=').
_C_TOKEN_RE = re.compile(
    r'(?P<block_comment>/\*[\s\S]*?\*/)'
    r'|(?P<line_comment>//[^\n]*)'
    r'|(?P<raw_string>(?:u8|u|U|L)?R"(?P<delim>[^()\\\s]{0,16})\([\s\S]*?\)(?P=delim)")'
    r'|(?P<verbatim_string>(?:\$@|@\$|@)"(?:""|[^"])*")'
    r'|(?P<string>(?:u8|u|U|L)?"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\')'
    r'|(?P<num>0[bB][01](?:\'?[01])*[uUlL]*|0[xX][0-9a-fA-F](?:\'?[0-9a-fA-F])*[uUlL]*|\d(?:\'?\d)*(?:\.\d(?:\'?\d)*)?(?:[eE][+-]?\d(?:\'?\d)*)?[fFuUlL]*)'
    r'|(?P<ident>[A-Za-z_][A-Za-z0-9_]*)'
    r'|(?P<op><<=|>>=|->\*|::|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[+\-*/%&|^~!=<>]=|[{}()\[\];,.:?+\-*/%&|^~!=<>#])'
    r'|(?P<nl>\n)',
)

# Tokenizer for PowerShell (handles empty/multi-line @"..."@ and @'...'@ here-strings and multi-line quotes).
_PS_TOKEN_RE = re.compile(
    r'(?P<block_comment><#[\s\S]*?#>)'
    r'|(?P<line_comment>#[^\n]*)'
    r'|(?P<here_string>@"[ \t]*\r?\n(?:[\s\S]*?\r?\n)?"@|@\'[ \t]*\r?\n(?:[\s\S]*?\r?\n)?\'@)'
    r'|(?P<string>"(?:`.|""|[^"])*"|\'(?:\'\'|[^\'])*\')'
    r'|(?P<var>\$[A-Za-z_][A-Za-z0-9_:]*)'
    r'|(?P<num>0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?)'
    r'|(?P<flag>-(?:eq|ne|gt|ge|lt|le|and|or|not|band|bor|like|notlike|match|notmatch|in|notin|is|isnot|as|replace|split|join)\b)'
    r'|(?P<ident>[A-Za-z_][A-Za-z0-9_-]*)'
    r'|(?P<op>::|\+\+|--|\+=|-=|\*=|/=|[{}()\[\];,.|=<>!+\-*/%@&])'
    r'|(?P<nl>\n)',
    re.IGNORECASE,
)

_C_NUM_RE = re.compile(
    r"0[bB][01](?:'?[01])*[uUlL]*|"
    r"0[xX][0-9a-fA-F](?:'?[0-9a-fA-F])*[uUlL]*|"
    r"\d(?:'?\d)*(?:\.\d(?:'?\d)*)?(?:[eE][+-]?\d(?:'?\d)*)?[fFuUlL]*"
)
_C_IDENT_RE = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
_IF0_START_RE = re.compile(
    r'^[ \t]*#[ \t]*if[ \t]+0[ \t]*(?://[^\n]*|/\*[^*\n]*(?:\*(?!/)[^*\n]*)*\*/[ \t]*)?\r?$'
)
_ELIF0_RE = re.compile(
    r'^[ \t]*#[ \t]*elif[ \t]+0[ \t]*(?://[^\n]*|/\*[^*\n]*(?:\*(?!/)[^*\n]*)*\*/[ \t]*)?\r?$'
)
_PP_IF_RE = re.compile(r'^[ \t]*#[ \t]*if(?:def|ndef)?\b')
_PP_ELSE_ELIF_RE = re.compile(r'^[ \t]*#[ \t]*(?:else|elif)\b')
_PP_ENDIF_RE = re.compile(r'^[ \t]*#[ \t]*endif\b')
_RAW_START_RE = re.compile(r'(?:u8|u|U|L)?R"(?P<delim>[^()\\\s]{0,16})\(')

BASELINE_HEAD = [
    '# Copyright (c) 2026 D-Ogi',
    '# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0',
    '# code-duplication ratchet baseline: covered duplicated tokens per file pair (union of windows).',
    '# Gate: tools/quality/code_duplication.py. One line per pair:',
    '#   <tokens><tab><file_a><tab><file_b><tab><summary>[<tab><reason>]',
    '# Covered tokens per pair are ratcheted without line numbers or window hashes, so editing inside',
    '# a known clone shrinks its covered set and passes; --prune lowers caps, --accept records today.',
    '# Add a hand-written reason after a tab when duplication is intentional; --prune/--accept keep it.',
]


def is_generated(text):
    head = '\n'.join(text.splitlines()[:8])
    return ('Generated by ' in head or 'DO NOT EDIT' in head or
            'This file is generated' in head or 'auto-generated' in head.lower())


def _load_foreign_files(repo):
    """Read foreign-class paths from licence_origin/main.json so imported vendor files are skipped."""
    origin = Path(repo) / 'tools' / 'quality' / 'licence_origin' / 'main.json'
    if not origin.is_file():
        return set()
    try:
        data = json.loads(origin.read_text(encoding='utf-8-sig'))
    except (OSError, ValueError):
        return set()
    files_map = data.get('files', {})
    return {k for k, v in files_map.items() if isinstance(v, dict) and v.get('class') == 'foreign'}


def _advance_multiline_state(line, in_comment, raw_end, in_verbatim):
    """Track multi-line /* */ comments, C++ raw strings, and C# verbatim strings across one line."""
    i = 0
    n = len(line)
    while i < n:
        if in_comment:
            end = line.find('*/', i)
            if end < 0:
                return True, None, False
            in_comment = False
            i = end + 2
        elif raw_end is not None:
            end = line.find(raw_end, i)
            if end < 0:
                return False, raw_end, False
            i = end + len(raw_end)
            raw_end = None
        elif in_verbatim:
            if line[i] == '"':
                if i + 1 < n and line[i + 1] == '"':
                    i += 2
                    continue
                in_verbatim = False
            i += 1
        else:
            ch = line[i]
            if ch == '/' and i + 1 < n and line[i + 1] == '/':
                break
            if ch == '/' and i + 1 < n and line[i + 1] == '*':
                in_comment = True
                i += 2
                continue
            if ch == '@' and i + 1 < n and line[i + 1] == '"':
                in_verbatim = True
                i += 2
                continue
            if ch == '@' and i + 2 < n and line[i + 1] == '$' and line[i + 2] == '"':
                in_verbatim = True
                i += 3
                continue
            if ch == '$' and i + 2 < n and line[i + 1] == '@' and line[i + 2] == '"':
                in_verbatim = True
                i += 3
                continue
            if ch.isdigit():
                nm = _C_NUM_RE.match(line, i)
                if nm:
                    i = nm.end()
                    continue
            if ch.isalpha() or ch == '_':
                rm = _RAW_START_RE.match(line, i)
                if rm:
                    raw_end = ')' + rm.group('delim') + '"'
                    i = rm.end()
                    continue
                im = _C_IDENT_RE.match(line, i)
                if im:
                    i = im.end()
                    continue
            if ch in ('"', "'"):
                q = ch
                i += 1
                while i < n:
                    if line[i] == '\\':
                        i += 2
                        continue
                    if line[i] == q:
                        i += 1
                        break
                    i += 1
                continue
            i += 1
    return in_comment, raw_end, in_verbatim


def _strip_if0_blocks(text):
    """Blank disabled #if 0 branches (preserving line numbers and live #else/#elif branches)."""
    if '#' not in text:
        return text
    out = []
    skip_depth = 0
    in_comment = False
    raw_end = None
    in_verbatim = False
    for line in text.splitlines(keepends=True):
        nl = '\n' if line.endswith('\n') else ''
        if skip_depth == 0:
            if not in_comment and raw_end is None and not in_verbatim and _IF0_START_RE.match(line):
                skip_depth = 1
                out.append(nl)
            else:
                out.append(line)
                in_comment, raw_end, in_verbatim = _advance_multiline_state(
                    line, in_comment, raw_end, in_verbatim
                )
        else:
            if not in_comment and raw_end is None:
                if _PP_IF_RE.match(line):
                    skip_depth += 1
                elif skip_depth == 1 and _PP_ELSE_ELIF_RE.match(line):
                    if not _ELIF0_RE.match(line):
                        skip_depth = 0
                elif _PP_ENDIF_RE.match(line):
                    skip_depth -= 1
            in_comment, raw_end, _ = _advance_multiline_state(line, in_comment, raw_end, False)
            out.append(('/*' + nl) if (skip_depth == 0 and in_comment) else nl)
    return ''.join(out)


def collect_files(repo, roots=SCAN_ROOTS, include_tests=False):
    repo = Path(repo).resolve()
    foreign = _load_foreign_files(repo)
    excluded_parts = tuple(
        p for p in EXCLUDED_PATH_PARTS
        if not (include_tests and p in ('/test/', '/tests/'))
    )
    files = []
    for rel_root in roots:
        base = repo / rel_root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob('*')):
            if not path.is_file() or path.suffix.lower() not in EXTENSIONS:
                continue
            rel = path.relative_to(repo).as_posix()
            rel_padded = '/' + rel + '/'
            if rel in EXCLUDED_FILES or rel in foreign:
                continue
            if GENERATED_NAME_RE.search(path.name):
                continue
            if any(part in rel_padded for part in excluded_parts):
                continue
            if not include_tests and TEST_NAME_RE.search(rel):
                continue
            try:
                text = path.read_text(encoding='utf-8-sig', errors='replace')
            except OSError:
                continue
            if is_generated(text):
                continue
            files.append((rel, text))
    files.sort(key=lambda item: item[0])
    return files


def tokenize(rel_path, text):
    """Return (norm_tokens, raw_tokens, line_numbers) for one source file."""
    is_ps = rel_path.lower().endswith('.ps1')
    if not is_ps:
        text = _strip_if0_blocks(text)
    regex = _PS_TOKEN_RE if is_ps else _C_TOKEN_RE
    keywords = PS_KEYWORDS if is_ps else C_KEYWORDS
    norm = []
    raw = []
    lines = []
    line = 1
    for m in regex.finditer(text):
        kind = m.lastgroup
        val = m.group()
        if kind == 'nl':
            line += 1
            continue
        if kind == 'block_comment':
            line += val.count('\n')
            continue
        if kind == 'line_comment':
            continue
        start_line = line
        if kind in ('verbatim_string', 'raw_string', 'here_string', 'string'):
            norm.append('$STR')
            line += val.count('\n')
        elif kind == 'num':
            norm.append('$NUM')
        elif kind == 'var':
            norm.append('$ID')
        elif kind == 'flag':
            norm.append(val.lower())
        elif kind == 'ident':
            low = val.lower() if is_ps else val
            norm.append(low if low in keywords else '$ID')
        else:
            norm.append(val)
        raw.append(val)
        lines.append(start_line)
    return norm, raw, lines


_LOGIC_TOKENS = frozenset({
    '=', '+=', '-=', '*=', '/=', '|=', '&=', '^=',
    'if', 'elseif', 'else', 'for', 'foreach', 'while', 'return',
    'switch', 'case', 'try', 'catch', 'throw',
})


def _rolling_hashes(token_ids, width):
    """Return list of 64-bit Rabin-Karp rolling hashes for every width-sized window in O(N)."""
    mask = (1 << 64) - 1
    base = 1000003
    pow_w = pow(base, width - 1, 1 << 64)
    h = 0
    for i in range(width):
        h = ((h * base) + token_ids[i]) & mask
    hashes = [h]
    for i in range(width, len(token_ids)):
        h = ((h - token_ids[i - width] * pow_w) * base + token_ids[i]) & mask
        hashes.append(h)
    return hashes


def _merge_window_starts(starts, width):
    """Merge window start indices [s, s + width) into disjoint sorted [start, end) intervals."""
    merged = []
    for s in sorted(starts):
        e = s + width
        if merged and s <= merged[-1][1]:
            if e > merged[-1][1]:
                merged[-1] = (merged[-1][0], e)
        else:
            merged.append((s, e))
    return merged


def find_duplication(files, min_tokens=DEFAULT_MIN_TOKENS, min_lines=DEFAULT_MIN_LINES):
    """Measure per-file-pair union of tokens covered by repeated qualifying windows.

    Returns (totals, summaries, details) where:
      - totals[(file_a, file_b)] is the exact count of tokens in file_a (plus file_b when
        file_a != file_b) covered by at least one repeated qualifying window of min_tokens.
      - summaries[(file_a, file_b)] is a compact human-readable span summary for the baseline.
      - details is a deterministic list of per-pair span records for clones.json.
    """
    if min_tokens < 1 or min_lines < 1:
        raise ValueError('min_tokens and min_lines must be >= 1')
    sorted_files = sorted(files, key=lambda item: item[0])
    vocab = {}
    tokenized = []
    index = defaultdict(list)

    for fi, (rel, text) in enumerate(sorted_files):
        norm, raw, lines = tokenize(rel, text)
        tokenized.append((rel, norm, raw, lines))
        if len(norm) < min_tokens:
            continue
        ids = [vocab.setdefault(t, len(vocab) + 1) for t in norm]
        hashes = _rolling_hashes(ids, min_tokens)
        span_offset = min_tokens - 1
        for at, h in enumerate(hashes):
            if lines[at + span_offset] - lines[at] + 1 >= min_lines:
                index[h].append((fi, at))

    marks = {}
    for hits in index.values():
        if len(hits) < 2:
            continue
        by_window = defaultdict(list)
        for fi, at in hits:
            by_window[tuple(tokenized[fi][1][at:at + min_tokens])].append((fi, at))
        for win, whits in by_window.items():
            if len(whits) < 2:
                continue
            if sum(1 for t in win if t in _LOGIC_TOKENS) < 6:
                continue
            by_file = defaultdict(list)
            for fi, at in whits:
                if len(set(tokenized[fi][2][at:at + min_tokens])) >= 10:
                    by_file[fi].append(at)
            if not by_file:
                continue
            fids = sorted(by_file)
            for idx_a, fa in enumerate(fids):
                pa = by_file[fa]
                if pa[-1] - pa[0] >= min_tokens:
                    pmin, pmax = pa[0], pa[-1]
                    valid = [p for p in pa if p - pmin >= min_tokens or pmax - p >= min_tokens]
                    if valid:
                        pair = (fa, fa)
                        entry = marks.get(pair)
                        if entry is None:
                            entry = (set(),)
                            marks[pair] = entry
                        entry[0].update(valid)
                for fb in fids[idx_a + 1:]:
                    pb = by_file[fb]
                    pair = (fa, fb)
                    entry = marks.get(pair)
                    if entry is None:
                        entry = (set(), set())
                        marks[pair] = entry
                    entry[0].update(pa)
                    entry[1].update(pb)

    totals = {}
    summaries = {}
    details = []
    for fa, fb in sorted(marks):
        rel_a, _, _, lines_a = tokenized[fa]
        rel_b, _, _, lines_b = tokenized[fb]
        key = (rel_a, rel_b)
        entry = marks[(fa, fb)]
        iv_a = _merge_window_starts(entry[0], min_tokens)
        spans_a = [{'line1': lines_a[s], 'line2': lines_a[e - 1], 'tokens': e - s} for s, e in iv_a]
        if fa == fb:
            total = sum(sp['tokens'] for sp in spans_a)
            top = max(spans_a, key=lambda sp: (sp['tokens'], -sp['line1']))
            n_spans = len(spans_a)
            word = 'span' if n_spans == 1 else 'spans'
            summaries[key] = (
                f"{n_spans} {word} (largest {top['tokens']} tokens, L{top['line1']}-L{top['line2']})"
            )
            details.append({
                'file_a': rel_a, 'file_b': rel_b, 'tokens': total,
                'spans_a': spans_a, 'spans_b': spans_a,
            })
        else:
            iv_b = _merge_window_starts(entry[1], min_tokens)
            spans_b = [{'line1': lines_b[s], 'line2': lines_b[e - 1], 'tokens': e - s} for s, e in iv_b]
            total = sum(sp['tokens'] for sp in spans_a) + sum(sp['tokens'] for sp in spans_b)
            top_a = max(spans_a, key=lambda sp: (sp['tokens'], -sp['line1']))
            top_b = max(spans_b, key=lambda sp: (sp['tokens'], -sp['line1']))
            summaries[key] = (
                f"{len(spans_a)}+{len(spans_b)} spans "
                f"(largest {top_a['tokens']}+{top_b['tokens']} tokens, "
                f"L{top_a['line1']}-L{top_a['line2']} ~ L{top_b['line1']}-L{top_b['line2']})"
            )
            details.append({
                'file_a': rel_a, 'file_b': rel_b, 'tokens': total,
                'spans_a': spans_a, 'spans_b': spans_b,
            })
        totals[key] = total

    return totals, summaries, details


def read_baseline(path):
    rows = {}
    reasons = {}
    if not Path(path).is_file():
        return rows, reasons
    for raw in Path(path).read_text(encoding='utf-8-sig').splitlines():
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        if len(parts) < 3:
            raise ValueError('Malformed baseline line: ' + raw)
        key = (parts[1], parts[2])
        if key in rows:
            raise ValueError('Duplicate baseline key: ' + '\t'.join(key))
        tok = int(parts[0])
        if tok < 1:
            raise ValueError('Baseline token cap must be >= 1: ' + raw)
        rows[key] = tok
        if len(parts) >= 5:
            reason = '\t'.join(parts[4:]).strip()
            if reason:
                reasons[key] = reason
    return rows, reasons


def write_baseline(path, totals, summaries, reasons=None):
    out = list(BASELINE_HEAD)
    reasons = reasons or {}
    for k in sorted(totals):
        row = [str(totals[k]), k[0], k[1], summaries.get(k, '')]
        if reasons.get(k):
            row.append(reasons[k])
        out.append('\t'.join(row))
    Path(path).write_text('\n'.join(out) + '\n', encoding='utf-8', newline='\n')


def compare(totals, allowance, tolerance=PAIR_TOLERANCE):
    new = {}
    lower = {}
    for k, tok in totals.items():
        allow = allowance.get(k, 0)
        if allow == 0:
            if tok > 0:
                new[k] = (tok, 0)
        elif tok > allow + tolerance:
            new[k] = (tok, allow)
    for k, allow in allowance.items():
        tok = totals.get(k, 0)
        if tok < allow:
            lower[k] = (tok, allow)
    return new, lower


def main(argv=None):
    ap = argparse.ArgumentParser(description='Token-based code duplication ratchet gate.')
    ap.add_argument('--root', default=str(REPO), help='Repository root to scan.')
    ap.add_argument('--baseline', default=str(DEFAULT_BASELINE), help='Ratchet baseline file.')
    ap.add_argument('--out', default='', help='Optional output directory for report.json and clones.json.')
    ap.add_argument('--min-tokens', type=int, default=DEFAULT_MIN_TOKENS, help='Minimum normalized tokens per window.')
    ap.add_argument('--min-lines', type=int, default=DEFAULT_MIN_LINES, help='Minimum source lines per window.')
    ap.add_argument('--include-tests', action='store_true', help='Also scan test directories and test files.')
    ap.add_argument('--advisory', action='store_true', help='Report new clones as warnings without failing.')
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--prune', action='store_true', help='Lower baseline token caps to current values.')
    mode.add_argument('--accept', action='store_true', help='Record current per-pair token totals into the baseline.')
    args = ap.parse_args(argv)

    if args.min_tokens < 1:
        ap.error('--min-tokens must be >= 1')
    if args.min_lines < 1:
        ap.error('--min-lines must be >= 1')
    if (args.prune or args.accept) and (
        args.min_tokens != DEFAULT_MIN_TOKENS
        or args.min_lines != DEFAULT_MIN_LINES
        or args.include_tests
    ):
        print(
            'code-duplication: --prune and --accept require the default thresholds '
            f'(--min-tokens {DEFAULT_MIN_TOKENS}, --min-lines {DEFAULT_MIN_LINES}, without --include-tests)',
            file=sys.stderr,
        )
        return 2

    if not Path(args.root).is_dir():
        print(f'code-duplication: root directory not found: {args.root}', file=sys.stderr)
        return 2

    files = collect_files(args.root, include_tests=args.include_tests)
    if not files:
        print(f'code-duplication: no source files found under {args.root}', file=sys.stderr)
        return 2

    totals, summaries, details = find_duplication(files, min_tokens=args.min_tokens, min_lines=args.min_lines)
    allowance, reasons = read_baseline(args.baseline)
    new, lower = compare(totals, allowance)

    if args.accept:
        write_baseline(args.baseline, totals, summaries, reasons)
        print(f'code-duplication: accepted {len(totals)} pair(s) ({sum(totals.values())} tokens) across {len(files)} file(s)')
        allowance, _ = read_baseline(args.baseline)
        new, lower = compare(totals, allowance)
        code = 0
    else:
        for k, (got_t, allow_t) in sorted(new.items()):
            level = 'WARN' if args.advisory else 'NEW'
            print(f'  {level} ({got_t} tokens vs {allow_t}) {k[0]} <-> {k[1]} {summaries.get(k, "")}')
        if args.prune and not new:
            pruned = {k: min(allowance[k], totals[k]) for k in allowance if k in totals}
            write_baseline(args.baseline, pruned, summaries, reasons)
            print(f'code-duplication: pruned baseline to {len(pruned)} pair(s)')
            allowance, _ = read_baseline(args.baseline)
            new, lower = compare(totals, allowance)
        elif args.prune and new:
            print('code-duplication: baseline not pruned while new clones exist')
        if lower:
            print(f'code-duplication: {len(lower)} baseline pair(s) improved (--prune lowers the line)')
        print(f'code-duplication: {len(files)} file(s), {len(totals)} pair(s) ({sum(totals.values())} tokens), {len(new)} new')
        code = 0 if (not new or args.advisory) else 1

    if args.out:
        out_dir = Path(args.out)
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / 'clones.json').write_text(json.dumps(details, indent=2) + '\n', encoding='utf-8', newline='\n')
        (out_dir / 'report.json').write_text(json.dumps({
            'files': len(files),
            'pairs': len(totals),
            'tokens': sum(totals.values()),
            'new': len(new),
            'lower': len(lower),
            'min_tokens': args.min_tokens,
            'min_lines': args.min_lines,
            'tolerance': PAIR_TOLERANCE,
            'advisory': args.advisory,
        }, indent=2) + '\n', encoding='utf-8', newline='\n')
    return code


if __name__ == '__main__':
    sys.exit(main())
