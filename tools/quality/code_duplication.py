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
The ratchet baseline is keyed by sorted file pair (file_a, file_b) (or <frequent> for blocks
repeated past max_window_hits) and tracks total duplicated tokens per pair without line
numbers or window hashes, so refactoring inside a known clone always lowers the total and
passes. Per-block window hashes remain in clones.json when --out is used.
"""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
DEFAULT_BASELINE = HERE / 'code_duplication_baseline.txt'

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
    '# code-duplication ratchet baseline: total duplicated tokens per file pair (and <frequent> blocks).',
    '# Gate: tools/quality/code_duplication.py. One line per pair:',
    '#   <tokens><tab><file_a><tab><file_b><tab><summary>[<tab><reason>]',
    '# Total duplicated tokens per pair are ratcheted without line numbers or window hashes, so editing',
    '# inside a known clone lowers its total and passes; --prune lowers caps, --accept records today.',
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


def _is_nontrivial_window(norm_slice, raw_slice):
    """Filter out static data tables and plain struct field lists with no executable logic."""
    if len(set(raw_slice)) < 10:
        return False
    # Require assignments or control-flow tokens (bare ';' alone matches struct field lists).
    logic_tokens = sum(
        1 for t in norm_slice
        if t in ('=', '+=', '-=', '*=', '/=', '|=', '&=', '^=', 'if', 'elseif', 'else',
                 'for', 'foreach', 'while', 'return', 'switch', 'case', 'try', 'catch', 'throw')
    )
    return logic_tokens >= 6


def _clone_key(norm_tokens):
    return hashlib.sha256('\x1f'.join(norm_tokens).encode('utf-8')).hexdigest()[:16]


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


def find_clones(files, min_tokens=120, min_lines=12, max_window_hits=64):
    """Find maximal normalized token clone pairs across (and within) files."""
    if min_tokens < 1 or min_lines < 1:
        raise ValueError('min_tokens and min_lines must be >= 1')
    sorted_files = sorted(files, key=lambda item: item[0])
    vocab = {}
    tokenized = []
    for rel, text in sorted_files:
        norm, raw, lines = tokenize(rel, text)
        if len(norm) >= min_tokens:
            ids = [vocab.setdefault(t, len(vocab) + 1) for t in norm]
            hashes = _rolling_hashes(ids, min_tokens)
            tokenized.append((rel, norm, raw, lines, hashes))

    # Index min_tokens windows by 64-bit rolling hash in O(total_tokens).
    # Keep all hits so windows exceeding max_window_hits are reported as <frequent>
    # entries instead of silently disappearing.
    index = defaultdict(list)
    for fi, (_, _, _, _, hashes) in enumerate(tokenized):
        for pos, h in enumerate(hashes):
            index[h].append((fi, pos))

    skipped_hashes = {h for h, hits in index.items() if len(hits) > max_window_hits}

    # Collect maximal matches; if the preceding window was skipped due to max_window_hits,
    # still seed here so unique suffixes immediately following common boilerplate are never hidden.
    raw_matches = []
    seen_starts = set()
    for h, hits in index.items():
        if len(hits) < 2 or h in skipped_hashes:
            continue
        for a_idx in range(len(hits)):
            f1, i1 = hits[a_idx]
            for b_idx in range(a_idx + 1, len(hits)):
                f2, i2 = hits[b_idx]
                if f1 == f2 and abs(i2 - i1) < min_tokens:
                    continue
                if (f1, i1) > (f2, i2):
                    f1_, i1_, f2_, i2_ = f2, i2, f1, i1
                else:
                    f1_, i1_, f2_, i2_ = f1, i1, f2, i2
                n_a = tokenized[f1_][1]
                n_b = tokenized[f2_][1]
                # Left-maximality check (respecting skipped_hashes so suffixes still seed).
                if i1_ > 0 and i2_ > 0 and n_a[i1_ - 1] == n_b[i2_ - 1]:
                    prev_h = tokenized[f1_][4][i1_ - 1]
                    if prev_h not in skipped_hashes:
                        continue
                # Verify exact token equality (eliminates hash collisions).
                if n_a[i1_:i1_ + min_tokens] != n_b[i2_:i2_ + min_tokens]:
                    continue
                pair_start = (f1_, i1_, f2_, i2_)
                if pair_start in seen_starts:
                    continue
                seen_starts.add(pair_start)
                # Extend right while tokens match (and without overlapping self).
                length = min_tokens
                max_len = min(len(n_a) - i1_, len(n_b) - i2_)
                if f1_ == f2_:
                    max_len = min(max_len, i2_ - i1_)
                while length < max_len and n_a[i1_ + length] == n_b[i2_ + length]:
                    length += 1
                l_a = tokenized[f1_][3]
                l_b = tokenized[f2_][3]
                span_a = l_a[i1_ + length - 1] - l_a[i1_] + 1
                span_b = l_b[i2_ + length - 1] - l_b[i2_] + 1
                if span_a < min_lines or span_b < min_lines:
                    continue
                if not _is_nontrivial_window(n_a[i1_:i1_ + length], tokenized[f1_][2][i1_:i1_ + length]):
                    continue
                raw_matches.append({
                    'f1': f1_, 'i1': i1_, 'f2': f2_, 'i2': i2_, 'tokens': length,
                    'file_a': tokenized[f1_][0], 'line_a1': l_a[i1_], 'line_a2': l_a[i1_ + length - 1],
                    'file_b': tokenized[f2_][0], 'line_b1': l_b[i2_], 'line_b2': l_b[i2_ + length - 1],
                    'lines': min(span_a, span_b),
                    'key': _clone_key(n_a[i1_:i1_ + min_tokens]),
                })

    # Suppress sub-matches contained inside a longer match on the same file pair.
    raw_matches.sort(key=lambda m: (-m['tokens'], m['file_a'], m['file_b'], m['i1'], m['i2']))
    kept = []
    for m in raw_matches:
        subsumed = False
        for k in kept:
            if k['f1'] == m['f1'] and k['f2'] == m['f2']:
                if (m['i1'] >= k['i1'] and m['i1'] + m['tokens'] <= k['i1'] + k['tokens'] and
                        m['i2'] >= k['i2'] and m['i2'] + m['tokens'] <= k['i2'] + k['tokens']):
                    subsumed = True
                    break
        if not subsumed:
            kept.append(m)

    # Record frequent (over-cap) windows as dedicated <frequent> entries so growing a
    # clone past max_window_hits never drops its pairs silently to zero.
    # Use a subsumption pass over qualifying candidates (instead of heuristic left-maximality)
    # so a diverging prefix or short/trivial leading window can never hide or truncate a
    # longer frequent body.
    frequent_candidates = []
    for h in sorted(skipped_hashes):
        by_window = defaultdict(list)
        for fi, pos in index[h]:
            win = tuple(tokenized[fi][1][pos:pos + min_tokens])
            by_window[win].append((fi, pos))
        for win, whits in by_window.items():
            # Keep non-overlapping occurrences per file.
            filtered = []
            last_pos_by_file = {}
            for fi, pos in sorted(whits):
                prev = last_pos_by_file.get(fi, -min_tokens)
                if pos - prev < min_tokens:
                    continue
                last_pos_by_file[fi] = pos
                filtered.append((fi, pos))
            if len(filtered) < 2:
                continue
            # Extend right while every occurrence matches (without overlapping the next hit in the same file).
            first_fi, first_pos = filtered[0]
            max_ext = min(len(tokenized[fi][1]) - pos for fi, pos in filtered)
            for idx_hit in range(len(filtered) - 1):
                if filtered[idx_hit][0] == filtered[idx_hit + 1][0]:
                    max_ext = min(max_ext, filtered[idx_hit + 1][1] - filtered[idx_hit][1])
            length = min_tokens
            while length < max_ext:
                tok = tokenized[first_fi][1][first_pos + length]
                if all(tokenized[fi][1][pos + length] == tok for fi, pos in filtered):
                    length += 1
                else:
                    break
            # Verify line span and nontrivial executable logic on the group occurrences.
            qualifying = []
            for fi, pos in filtered:
                l_f = tokenized[fi][3]
                span = l_f[pos + length - 1] - l_f[pos] + 1
                if span < min_lines:
                    continue
                if not _is_nontrivial_window(
                        tokenized[fi][1][pos:pos + length],
                        tokenized[fi][2][pos:pos + length]):
                    continue
                qualifying.append((fi, pos, span))
            if len(qualifying) < 2:
                continue
            q0_fi, q0_pos, _ = qualifying[0]
            l0 = tokenized[q0_fi][3]
            distinct_files = len({fi for fi, _, _ in qualifying})
            intervals = [(fi, pos, pos + length) for fi, pos, _ in qualifying]
            frequent_candidates.append((intervals, {
                'f1': q0_fi, 'i1': q0_pos, 'f2': q0_fi, 'i2': q0_pos, 'tokens': length,
                'file_a': '<frequent>', 'line_a1': l0[q0_pos], 'line_a2': l0[q0_pos + length - 1],
                'file_b': '<frequent>', 'line_b1': l0[q0_pos], 'line_b2': l0[q0_pos + length - 1],
                'lines': min(span for _, _, span in qualifying),
                'key': _clone_key(win),
                'occurrences': len(qualifying),
                'distinct_files': distinct_files,
                'sample_file': tokenized[q0_fi][0],
            }))

    # Suppress frequent candidates whose every occurrence adds fewer than min_tokens
    # uncovered tokens beyond already-kept merged coverage (eliminates back-to-back
    # boundary shifts and cyclic phase shifts of periodic runs without hiding a
    # distinct copy in another file or a longer body after a diverging prefix).
    def _uncovered_tokens(merged, start, end):
        uncovered = 0
        cursor = start
        for ks, ke in merged:
            if ke <= cursor:
                continue
            if ks >= end:
                break
            if ks > cursor:
                uncovered += ks - cursor
            if ke > cursor:
                cursor = ke
        if cursor < end:
            uncovered += end - cursor
        return uncovered

    def _add_merged_interval(merged, start, end):
        merged.append((start, end))
        merged.sort()
        out = [merged[0]]
        for ks, ke in merged[1:]:
            ps, pe = out[-1]
            if ks <= pe:
                if ke > pe:
                    out[-1] = (ps, ke)
            else:
                out.append((ks, ke))
        merged[:] = out

    frequent_candidates.sort(key=lambda item: (
        -item[1]['tokens'], -item[1]['occurrences'], item[1]['f1'], item[1]['i1'], item[1]['key'],
    ))
    kept_frequent = []
    kept_intervals_by_file = defaultdict(list)
    for intervals, entry in frequent_candidates:
        if all(
            _uncovered_tokens(kept_intervals_by_file[fi], s, e) < min_tokens
            for fi, s, e in intervals
        ):
            continue
        kept_frequent.append(entry)
        for fi, s, e in intervals:
            _add_merged_interval(kept_intervals_by_file[fi], s, e)

    kept.extend(kept_frequent)
    kept.sort(key=lambda m: (m['file_a'], m['file_b'], m['key'], m['line_a1'], m['line_b1']))
    return kept


def count_clones(clones):
    totals = {}
    blocks = defaultdict(list)
    for c in clones:
        k = (c['file_a'], c['file_b'])
        weight = c['tokens'] * c.get('occurrences', 1)
        totals[k] = totals.get(k, 0) + weight
        blocks[k].append(c)

    summaries = {}
    for k, items in blocks.items():
        top = max(items, key=lambda c: (c['tokens'] * c.get('occurrences', 1), c['tokens'], -c['line_a1']))
        n_blocks = len(items)
        blk_word = 'block' if n_blocks == 1 else 'blocks'
        if k == ('<frequent>', '<frequent>'):
            total_hits = sum(c.get('occurrences', 1) for c in items)
            unit = 'file' if top['distinct_files'] == 1 else 'files'
            summaries[k] = (
                f"{n_blocks} {blk_word}, {total_hits} hits "
                f"(top {top['tokens']} tokens / {top['lines']} lines x{top['occurrences']} "
                f"across {top['distinct_files']} {unit}, e.g. {top['sample_file']}:L{top['line_a1']}-L{top['line_a2']})"
            )
        else:
            summaries[k] = (
                f"{n_blocks} {blk_word} "
                f"(top {top['tokens']} tokens / {top['lines']} lines, "
                f"L{top['line_a1']}-L{top['line_a2']} ~ L{top['line_b1']}-L{top['line_b2']})"
            )
    return totals, summaries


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


def compare(totals, allowance):
    new = {}
    lower = {}
    for k, tok in totals.items():
        allow = allowance.get(k, 0)
        if tok > allow:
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
    ap.add_argument('--min-tokens', type=int, default=120, help='Minimum normalized tokens per clone.')
    ap.add_argument('--min-lines', type=int, default=12, help='Minimum source lines per clone.')
    ap.add_argument('--max-window-hits', type=int, default=64, help='Threshold above which a repeated window is tracked as a <frequent> kind.')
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
    if args.max_window_hits < 2:
        ap.error('--max-window-hits must be >= 2')

    if not Path(args.root).is_dir():
        print(f'code-duplication: root directory not found: {args.root}', file=sys.stderr)
        return 2

    files = collect_files(args.root, include_tests=args.include_tests)
    if not files:
        print(f'code-duplication: no source files found under {args.root}', file=sys.stderr)
        return 2

    clones = find_clones(files, min_tokens=args.min_tokens, min_lines=args.min_lines,
                         max_window_hits=args.max_window_hits)
    totals, summaries = count_clones(clones)
    allowance, reasons = read_baseline(args.baseline)
    new, lower = compare(totals, allowance)

    if args.accept:
        write_baseline(args.baseline, totals, summaries, reasons)
        print(f'code-duplication: accepted {len(totals)} pair(s) ({len(clones)} block(s)) across {len(files)} file(s)')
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
        print(f'code-duplication: {len(files)} file(s), {len(totals)} pair(s) ({len(clones)} block(s)), {len(new)} new')
        code = 0 if (not new or args.advisory) else 1

    if args.out:
        out_dir = Path(args.out)
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / 'clones.json').write_text(json.dumps(clones, indent=2) + '\n', encoding='utf-8', newline='\n')
        (out_dir / 'report.json').write_text(json.dumps({
            'files': len(files),
            'clones': len(clones),
            'pairs': len(totals),
            'new': len(new),
            'lower': len(lower),
            'min_tokens': args.min_tokens,
            'min_lines': args.min_lines,
            'max_window_hits': args.max_window_hits,
            'advisory': args.advisory,
        }, indent=2) + '\n', encoding='utf-8', newline='\n')
    return code


if __name__ == '__main__':
    sys.exit(main())
