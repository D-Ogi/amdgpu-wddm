# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The settings the kernel driver reads against driver/state/catalog.json (the 'driver-state-settings' gate).

Every GuardReadSetting, GuardConsumeSetting and GuardQuerySetting call under driver/kmd (test/ excluded: the host
fixtures mock the function) names a root DWORD entry of the catalog, and a literal default in a GuardReadSetting or
GuardConsumeSetting call equals the catalog's code default. A name outside the catalog reads as 0 (or
STATUS_INVALID_PARAMETER for GuardQuerySetting) at run time (DriverStateNumber returns STATUS_INVALID_PARAMETER,
guard.c maps it to 0 for GuardReadSetting), which is how BD-190 turned the boot logo and the lab diagnostics off
without a line in any log. The sweep is a small scanner, not a regex: comments are removed, every occurrence of the
names is classified, and a call whose first argument is not a wide string literal, or whose parentheses do not
balance, is a failure, never a silent skip. The default accepts decimal, hex and octal literals with integer
suffixes, redundant parentheses, TRUE/FALSE and a macro defined with such a literal anywhere under driver/; the name
may be a macro defined as a wide literal, an indexed const PCWSTR table of wide literals, or (for GuardQuerySetting)
a file-local static wrapper whose own callers are swept the same way. A computed default is reported in the count
and left to the catalog.

The "source" references of the catalog are checked too: each one is a file of this repository, without a line
number, that names the value as a quoted string. A line number goes stale at the next edit of the file, and the
catalog identity (AMDGPU_STATE_CATALOG_ID) hashes this field, so a correction of a stale number alone changes the
state generation. Exit 1 on any failure.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NAMES = ('GuardReadSetting', 'GuardConsumeSetting', 'GuardQuerySetting')
QUERY_NAME = 'GuardQuerySetting'
SUFFIXES = ('.c', '.h', '.inc')     # .inc: a fragment that a source file includes
IDENT = re.compile(r'\b(GuardReadSetting|GuardConsumeSetting|GuardQuerySetting)\b')
WIDE = re.compile(r'^L"([A-Za-z0-9]+)"$')
# a typed parameter of the definition or a prototype: optional SAL annotation, type words, then whitespace or a
# pointer declarator as the separator, then the name (a lone identifier is not a parameter)
PARAM = re.compile(r'^(?:_[A-Za-z_]+_\s+)?(?:const\s+)?[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)*(?:\s+\**|\s*\*+)\s*[A-Za-z_]\w*$')
PCWSTR_PARAM = re.compile(r'^(?:_[A-Za-z_]+_\s+)?(?:const\s+)?PCWSTR\s+([A-Za-z_]\w*)$')
LITERAL = re.compile(r'^(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)[uUlL]*$')
DEFINE = re.compile(r'^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(\(*\s*(?:0[xX][0-9a-fA-F]+|[0-9]+)\s*[uUlL]*\s*\)*)\s*$', re.M)
NAME_DEFINE = re.compile(r'^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(L"[A-Za-z0-9]+")\s*$', re.M)
TABLE_DEFINE = re.compile(
    r'\b(?:static\s+)?const\s+PCWSTR\s+(?:const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}\s*;',
    re.S,
)
TABLE_INDEX = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]+\]$')


def strip_comments(text):
    """Replace comments with spaces, keeping every newline so that line numbers stay right."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == '/' and i + 1 < n and text[i + 1] == '/':
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif c == '/' and i + 1 < n and text[i + 1] == '*':
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:j])); i = j
        elif c == '"' or (c == 'L' and i + 1 < n and text[i + 1] == '"'):
            # keep string literals verbatim (the setting names are wide literals)
            j = i + (2 if c == 'L' else 1)
            while j < n and text[j] != '"':
                j += 2 if text[j] == '\\' else 1
            j = min(j + 1, n)
            out.append(text[i:j]); i = j
        else:
            out.append(c); i += 1
    return ''.join(out)


def literal(value):
    m = LITERAL.match(value)
    if not m:
        return None
    digits = m.group(1)
    if digits[:2] in ('0x', '0X'):
        return int(digits, 16)
    if len(digits) > 1 and digits[0] == '0':
        return int(digits, 8)
    return int(digits, 10)


def unwrap(arg):
    arg = arg.strip()
    while arg.startswith('(') and arg.endswith(')') and balanced(arg[1:-1]):
        arg = arg[1:-1].strip()
    return arg


def balanced(s):
    depth = 0
    for c in s:
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth < 0:
                return False
    return depth == 0


def split_args(s):
    """Split a call's argument text at top-level commas."""
    args, depth, start = [], 0, 0
    for i, c in enumerate(s):
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 0:
            args.append(s[start:i]); start = i + 1
    args.append(s[start:])
    return [a.strip() for a in args]


def parse_table(body, names):
    """Return every setting name in a const PCWSTR table initializer, or None if any element is not a wide literal."""
    items = [part.strip() for part in body.split(',')]
    if items and items[-1] == '':
        items.pop()
    if not items:
        return None
    resolved = []
    for item in items:
        item = names.get(item, item)
        m = WIDE.match(item)
        if not m:
            return None
        resolved.append(m.group(1))
    return resolved


def static_wrappers(text):
    """Top-level static functions whose first parameter is PCWSTR: (body_start, body_end, name, param, arity)."""
    out, depth, i, n = [], 0, 0, len(text)
    body_start, header_start = -1, 0
    while i < n:
        c = text[i]
        if c == '"' or (c == 'L' and i + 1 < n and text[i + 1] == '"'):
            j = i + (2 if c == 'L' else 1)
            while j < n and text[j] != '"':
                j += 2 if text[j] == '\\' else 1
            i = min(j + 1, n)
            continue
        if c == "'":
            j = i + 1
            while j < n and text[j] != "'":
                j += 2 if text[j] == '\\' else 1
            i = min(j + 1, n)
            continue
        if depth == 0 and c == ';':
            header_start = i + 1
        elif c == '{':
            if depth == 0:
                body_start = i
            depth += 1
        elif c == '}':
            if depth > 0:
                depth -= 1
                if depth == 0 and body_start >= 0:
                    header = re.sub(r'(?m)^\s*#(?:\\\n|[^\n])*$', '', text[header_start:body_start]).strip()
                    m = re.match(r'^static\b[\s\S]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([^()]*)\)\s*$', header)
                    if m:
                        params = split_args(m.group(2))
                        pm = PCWSTR_PARAM.match(params[0]) if params else None
                        if pm and all(PARAM.match(p) for p in params):
                            out.append((body_start, i, m.group(1), pm.group(1), len(params)))
                    body_start, header_start = -1, i + 1
        i += 1
    return out


def resolve_names(arg, names, tables):
    """Resolve a call's first argument to setting names (literal, macro, or indexed PCWSTR table), or None."""
    arg = unwrap(arg)
    if arg in names:
        arg = names[arg]
    m = WIDE.match(arg)
    if m:
        return [m.group(1)]
    tm = TABLE_INDEX.match(arg)
    if tm and tm.group(1) in tables:
        return tables[tm.group(1)]
    return None


def scan_calls(text, where, pattern, expected_arity, names, tables, wrappers=None):
    """Every occurrence matching pattern: ('call', fn, line, names, default), ('forward', ...), ('decl', ...), or ('bad', ...)."""
    for m in pattern.finditer(text):
        fn = m.group(1)
        line = text.count('\n', 0, m.start()) + 1
        j = m.end()
        while j < len(text) and text[j] in ' \t\r\n':
            j += 1
        if j >= len(text) or text[j] != '(':
            yield ('bad', fn, line, f'{where}:{line}: {fn} used without a call', None)
            continue
        depth, k = 0, j
        while k < len(text):
            if text[k] == '(':
                depth += 1
            elif text[k] == ')':
                depth -= 1
                if depth == 0:
                    break
            k += 1
        if depth != 0:
            yield ('bad', fn, line, f'{where}:{line}: unbalanced parentheses after {fn}', None)
            continue
        args = split_args(text[j + 1:k])
        after = text[k + 1:k + 64].lstrip()
        if len(args) == expected_arity and args[0] in names:
            args = [names[args[0]]] + args[1:]      # the name behind a macro, before any classification
        if len(args) == expected_arity and all(PARAM.match(a) for a in args) and (after.startswith('{') or after.startswith(';')):
            yield ('decl', fn, line, args, None)    # the definition or a prototype: typed parameters
            continue
        if len(args) != expected_arity:
            yield ('bad', fn, line, f'{where}:{line}: {fn} call not understood: ({", ".join(args)})', None)
            continue
        resolved = resolve_names(args[0], names, tables)
        if resolved is not None:
            yield ('call', fn, line, resolved, args[1] if len(args) > 1 else None)
            continue
        if fn == QUERY_NAME and wrappers:
            arg0 = unwrap(args[0])
            enclosing = next((w for w in wrappers if w[0] < m.start() < w[1] and w[3] == arg0), None)
            if enclosing is not None:
                yield ('forward', enclosing[2], line, enclosing[4], None)
                continue
        yield ('bad', fn, line, f'{where}:{line}: {fn} call not understood: ({", ".join(args)})', None)


def sweep(root):
    catalog = json.loads((root / 'driver/state/catalog.json').read_text(encoding='utf-8'))
    settings = {s['name']: s for s in catalog['values'] if s['path'] == ''}
    sources = sorted(p for p in (root / 'driver/kmd').rglob('*')
                     if p.suffix in SUFFIXES and 'test' not in p.relative_to(root / 'driver/kmd').parts)
    macros, names, tables = {}, {}, {}
    raw_tables = []
    for p in sorted(p for p in (root / 'driver').rglob('*') if p.suffix in SUFFIXES):
        text = strip_comments(p.read_text(encoding='utf-8', errors='replace'))
        for m in DEFINE.finditer(text):
            v = literal(unwrap(m.group(2)))
            if v is not None:
                macros.setdefault(m.group(1), v)
        for m in NAME_DEFINE.finditer(text):
            names.setdefault(m.group(1), m.group(2))    # a setting name behind a macro (fan.c, hwmon.c)
        for m in TABLE_DEFINE.finditer(text):
            raw_tables.append((m.group(1), m.group(2)))
    for tname, tbody in raw_tables:
        parsed = parse_table(tbody, names)
        if parsed is not None:
            tables.setdefault(tname, parsed)
    failures, checked, computed = [], 0, 0
    for p in sources:
        where = p.relative_to(root).as_posix()
        text = strip_comments(p.read_text(encoding='utf-8', errors='replace'))
        wrappers = static_wrappers(text) if p.suffix == '.c' else []
        forwarded = {}
        for kind, fn, line, payload, default_arg in scan_calls(text, where, IDENT, 2, names, tables, wrappers):
            if kind == 'decl':
                continue
            if kind == 'bad':
                failures.append(payload)
                continue
            if kind == 'forward':
                forwarded.setdefault(fn, (payload, line))
                continue
            default = unwrap(default_arg) if default_arg is not None else ''
            for name in payload:
                spec = settings.get(name)
                if spec is None or spec['type'] != 'dword':
                    failures.append(f'{where}:{line}: {name} is not a root DWORD entry of the catalog')
                    continue
                checked += 1
                if fn == QUERY_NAME:
                    continue
                value = literal(default)
                if value is None and default in ('TRUE', 'FALSE'):
                    value = 1 if default == 'TRUE' else 0
                if value is None and default in macros:
                    value = macros[default]
                if value is None:
                    computed += 1       # a computed default: the catalog code default still decides at run time
                    continue
                if spec['kind'] == 'setting' and spec['code'] is not None and spec['code'] != value:
                    failures.append(f'{where}:{line}: {name} default {value} in the call, {spec["code"]} in the catalog')
        for w_name, (w_arity, def_line) in forwarded.items():
            w_pattern = re.compile(rf'\b({re.escape(w_name)})\b')
            seen = 0
            for kind, fn, line, payload, _ in scan_calls(text, where, w_pattern, w_arity, names, tables):
                if kind == 'decl':
                    continue
                seen += 1
                if kind == 'bad':
                    failures.append(payload)
                    continue
                for name in payload:
                    spec = settings.get(name)
                    if spec is None or spec['type'] != 'dword':
                        failures.append(f'{where}:{line}: {name} is not a root DWORD entry of the catalog')
                        continue
                    checked += 1
            if seen == 0:
                failures.append(f'{where}:{def_line}: {QUERY_NAME} wrapper {w_name} has no calls')
    return checked, computed, failures


def check_sources(root):
    """Every catalog "source" reference: a repository file without a line number that names the value."""
    catalog = json.loads((root / 'driver/state/catalog.json').read_text(encoding='utf-8'))
    texts, failures, checked = {}, [], 0
    for s in catalog['values']:
        where = (s['path'] + '\\' if s['path'] else '') + s['name']
        for ref in s.get('source') or []:
            checked += 1
            if re.search(r':\d+$', ref):
                failures.append(f'catalog {where}: source {ref} has a line number; name the file only')
                continue
            path = root / ref
            if ref not in texts:
                texts[ref] = path.read_text(encoding='utf-8', errors='replace') if path.is_file() else None
            if texts[ref] is None:
                failures.append(f'catalog {where}: source {ref} is not a file of the repository')
            elif not re.search(r'''(?<![A-Za-z0-9_])L?(["']){}\1'''.format(re.escape(s['name'])), texts[ref]):
                failures.append(f'catalog {where}: source {ref} does not name the value')
    return checked, failures


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', default=str(ROOT), help='repository root (default: this checkout)')
    args = parser.parse_args()
    root = Path(args.root).resolve()
    checked, computed, failures = sweep(root)
    refs, source_failures = check_sources(root)
    for line in failures + source_failures:
        print('FAIL ' + line)
    print(f'driver-state-settings: {checked} reads match the catalog ({computed} with a computed default), '
          f'{len(failures)} failures')
    print(f'driver-state-settings: {refs} catalog source references, {len(source_failures)} failures')
    sys.exit(1 if failures or source_failures else 0)


if __name__ == '__main__':
    main()
