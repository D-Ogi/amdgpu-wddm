# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The settings the kernel driver reads against driver/state/catalog.json (the 'driver-state-settings' gate).

Also check direct DriverStateNumber, GuardStoreSetting, GuardDeleteSetting and batches in MarkedStore.
Production macros must not call these interfaces. Check calls outside driver/kmd as well as inside it.
The service parameters use a separate list in driver/state/boot-parameters.json. All are DWORD values
read at DriverEntry. Only ParameterOrDefaultDword can use Parameters/DefaultsV2 as a fallback.

Every GuardReadSetting, GuardConsumeSetting and GuardQuerySetting call under driver/kmd (test/ excluded: the host
fixtures mock the function) names a root DWORD entry of the catalog, and a literal default in a GuardReadSetting or
GuardConsumeSetting call equals the catalog's code default. A name outside the catalog reads as 0 (or
STATUS_INVALID_PARAMETER for GuardQuerySetting) at run time (DriverStateNumber returns STATUS_INVALID_PARAMETER,
guard.c maps it to 0 for GuardReadSetting), which is how BD-190 turned the boot logo and the lab diagnostics off
without a line in any log. The sweep is a small scanner, not a regex: comments are removed, every occurrence of the
names is classified, and a call whose name cannot be resolved, or whose parentheses do not
balance, is a failure, never a silent skip. The default accepts decimal, hex and octal literals with integer
suffixes, redundant parentheses, TRUE/FALSE and a macro defined with such a literal anywhere under driver/; the name
may be a macro defined as a wide literal, an indexed const PCWSTR table of wide literals, or a file-local static wrapper
with a PCWSTR parameter whose own callers are swept the same way. GuardReadSetting and GuardConsumeSetting
require direct calls so the scanner can check their default arguments. A computed default is reported in the count
and left to the catalog.

The "source" references of the catalog are checked too: each one is a file of this repository, without a line
number, that names the value as a quoted string or a generated DWORD key. A line number goes stale at the next
edit of the file. The catalog identity (AMDGPU_STATE_CATALOG_ID) hashes this field, so a correction of a stale
number alone changes the state generation. Exit 1 on any failure.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Function -> (number of arguments, index of the name).
CALLS = {
    'GuardReadSetting': (2, 0), 'GuardConsumeSetting': (2, 0), 'GuardQuerySetting': (2, 0),
    'GuardReadDword': (2, 0), 'DriverStateReadDword': (2, 0),
    'GuardStoreSetting': (2, 0), 'GuardDeleteSetting': (1, 0), 'DriverStateNumber': (4, 1),
    'ParameterDword': (3, 1), 'ParameterOrDefaultDword': (4, 1), 'MarkedStore': (5, 0),
}
READS = ('GuardReadSetting', 'GuardConsumeSetting', 'GuardQuerySetting')
BOOT = ('ParameterDword', 'ParameterOrDefaultDword')
IDENT = re.compile(r'\b(' + '|'.join(CALLS) + r')\b')
SUFFIXES = ('.c', '.h', '.inc', '.cpp', '.hpp', '.cc', '.cxx', '.inl')     # .inc: a fragment that a source file includes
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


def functions(text):
    """Find enclosing functions so that values with the same local name stay separate."""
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
                    m = re.match(r'^[\s\S]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([^()]*)\)\s*$', header)
                    if m:
                        params = split_args(m.group(2))
                        local = re.match(r'^(?:_[A-Za-z_]+_\s+)*static\b', header) is not None
                        out.append((body_start, i, m.group(1), params, local))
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


def scan_calls(text, where, pattern, signatures, failures):
    """Classify every occurrence as a call, a declaration or an error."""
    for m in pattern.finditer(text):
        fn = m.group(1)
        expected_arity, index = signatures[fn]
        line = text.count('\n', 0, m.start()) + 1
        j = m.end()
        while j < len(text) and text[j] in ' \t\r\n':
            j += 1
        if j >= len(text) or text[j] != '(':
            failures.append(f'{where}:{line}: {fn} used without a call')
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
            failures.append(f'{where}:{line}: unbalanced parentheses after {fn}')
            continue
        args = split_args(text[j + 1:k])
        after = text[k + 1:k + 64].lstrip()
        if len(args) != expected_arity:
            failures.append(f'{where}:{line}: {fn} call not understood: ({", ".join(args)})')
        elif all(PARAM.match(a) for a in args) and after.startswith(('{', ';')):
            continue
        else:
            yield fn, m.start(), line, args, index


def boot_parameters(root, failures):
    file = root / 'driver/state/boot-parameters.json'
    if not file.exists():
        return set(), set()   # A small test tree may have no parameter calls.
    try:
        data = json.loads(file.read_text(encoding='utf-8'))
        groups = data['groups']
        fallback = data['defaults_v2']
        if (data['scope'], data['read'], data['type']) != ('service', 'DriverEntry', 'REG_DWORD'):
            raise ValueError('expected service DWORD values at DriverEntry')
        if not isinstance(groups, dict) or set(groups) != {'all', 'lab', 'lab-phoenix'}:
            raise ValueError('invalid build groups')
        for group in [*groups.values(), fallback]:
            if not isinstance(group, list) or not all(isinstance(s, str) and re.fullmatch('[A-Za-z0-9]+', s) for s in group):
                raise ValueError('invalid name list')
        names = [name for group in groups.values() for name in group]
        if len(set(names)) != len(names) or len(set(fallback)) != len(fallback) or set(fallback) - set(names):
            raise ValueError('duplicate or unknown name')
        return set(names), set(fallback)
    except (ValueError, KeyError, TypeError) as error:
        failures.append(f'boot-parameters.json: {error}')
        return set(), set()


def marked_names(prefix, array, names, tables):
    """MarkedStore consumes a local array. CPU uses initializers, DPM assigns each Name."""
    if not re.fullmatch(r'\w+', array):
        return None
    local = rf'\b{array}\s*\[[^]]*\]'
    decl = re.search(rf'\bBC250_STORED_VALUE\s+{local}\s*(?:=\s*\{{(.*?)\}}\s*)?;', prefix, re.S)
    if not decl:
        return None
    items = []
    if decl[1] is not None:
        for row in split_args(decl[1]):
            if not row:
                continue
            if not row.startswith('{') or not row.endswith('}'):
                return None
            parts = split_args(row[1:-1])
            if len(parts) != 3:
                return None
            items.append(parts[0])
    for m in re.finditer(local + r'\s*(?:\.\s*(\w+)\s*)?=\s*([^;]+);', prefix[decl.end():]):
        if not m[1]:
            return None
        if m[1] == 'Name':
            items.append(m[2])
    result = []
    for item in items:
        resolved = resolve_names(item, names, tables)
        if not resolved:
            return None
        result.extend(resolved)
    return result or None


def resolved_calls(text, where, names, tables, failures):
    """Resolve the actual argument at each call of a static forwarding function."""
    scopes = functions(text)
    forwarded = {}
    for fn, pos, line, args, index in scan_calls(text, where, IDENT, CALLS, failures):
        key = unwrap(args[index])
        site = f'{where}:{line}'
        if fn == 'DriverStateNumber' and unwrap(args[0]) != 'L""':
            failures.append(f'{site}: unsupported DriverStateNumber path {args[0]}')
            continue
        scope = next((f for f in scopes if f[0] < pos < f[1]), None)
        resolved = resolve_names(key, names, tables)
        if fn in ('GuardReadDword', 'DriverStateReadDword'):
            if (fn == 'DriverStateReadDword' and where == 'driver/kmd/guard.c' and scope and
                    scope[2] == 'GuardReadDword' and scope[4] and len(scope[3]) == 2 and
                    re.fullmatch(r'const\s+AMDGPU_STATE_SPEC\s*\*\s*' + re.escape(key), scope[3][0])):
                continue  # The wrapper takes its key from the call sites checked below.
            match = re.fullmatch(r'AmdgpuDword_([A-Za-z0-9]+)', key)
            resolved = [match[1]] if match else None
        elif fn == 'MarkedStore':
            values = marked_names(text[scope[0]:pos], args[2], names, tables) if scope else None
            resolved = resolved + values if resolved and values else None
        elif not resolved and scope:
            _, _, parent, params, local = scope
            if (where == 'driver/kmd/marked_store.h' and parent == 'MarkedStore' and
                    fn in ('GuardStoreSetting', 'GuardDeleteSetting') and key in ('Pending', 'Values[i].Name')):
                continue  # Both arguments are checked at every MarkedStore call.
            for i, param in enumerate(params):
                match = PCWSTR_PARAM.match(param)
                if match and match[1] == key:
                    break
            else:
                i = None
            if (where == 'driver/kmd/guard.c' and parent in READS and fn == 'DriverStateNumber' and i == 0):
                continue  # All callers of these three public entry points are scanned.
            if local and i is not None and fn in (*BOOT, 'GuardQuerySetting', 'GuardStoreSetting', 'GuardDeleteSetting'):
                forwarded[parent, fn, i] = (len(params), line)
                continue
        if not resolved:
            failures.append(f'{site}: {fn} call not understood: ({", ".join(args)})')
        else:
            yield fn, line, resolved, args[1] if fn in (*READS[:2], 'GuardReadDword') else None
    for (wrapper, fn, index), (arity, origin) in forwarded.items():
        pattern = re.compile(rf'\b({re.escape(wrapper)})\b')
        seen = False
        for _, _, line, args, i in scan_calls(text, where, pattern, {wrapper: (arity, index)}, failures):
            seen = True
            resolved = resolve_names(args[i], names, tables)
            if not resolved:
                failures.append(f'{where}:{line}: {wrapper} call not understood: {args[i]}')
            else:
                yield fn, line, resolved, None
        if not seen:
            failures.append(f'{where}:{origin}: {fn} wrapper {wrapper} has no calls')


def check_macro_bodies(text, where, failures):
    """Forbid settings calls at their definition instead of tracking macro users."""
    logical = text.replace('\\\n', '')
    for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)(?:\([^)\n]*\))?([^\n]*)', logical, re.M):
        body = re.sub(r'"(?:\\.|[^"\\])*"', '""', m[2])
        if any(body[fn.end():].lstrip().startswith('(') for fn in IDENT.finditer(body)):
            failures.append(f'{where}: settings call in macro {m[1]}')


def sweep(root):
    catalog = json.loads((root / 'driver/state/catalog.json').read_text(encoding='utf-8'))
    settings = {s['name']: s for s in catalog['values'] if s['path'] == ''}
    failures, checked, computed = [], 0, 0
    sources = []
    macros, names, tables = {}, {}, {}
    raw_tables = []
    for p in sorted(p for p in (root / 'driver').rglob('*') if p.suffix in SUFFIXES):
        relative = p.relative_to(root / 'driver')
        if {'test', 'tests'}.intersection(relative.parts) or (relative.parts[0] != 'kmd' and p.stem.endswith(('_test', '_mock'))):
            continue
        text = strip_comments(p.read_text(encoding='utf-8', errors='replace'))
        if '#' in text and 'define' in text:
            check_macro_bodies(text, p.relative_to(root).as_posix(), failures)
        if IDENT.search(text):
            sources.append((p, text))
        for m in DEFINE.finditer(text):
            v = literal(unwrap(m.group(2)))
            if v is not None:
                macros.setdefault(m.group(1), set()).add(v)
        for m in NAME_DEFINE.finditer(text):
            if names.setdefault(m[1], m[2]) != m[2]:
                failures.append(f'{relative.as_posix()}: conflicting setting names for {m[1]}')
        for m in TABLE_DEFINE.finditer(text):
            raw_tables.append((m.group(1), m.group(2)))
    for tname, tbody in raw_tables:
        parsed = parse_table(tbody, names)
        if tables.setdefault(tname, parsed) != parsed:
            failures.append(f'{tname}: conflicting setting name tables')
    parameters, fallback = boot_parameters(root, failures)
    used, used_fallback = set(), set()
    for p, text in sources:
        where = p.relative_to(root).as_posix()
        for fn, line, payload, default_arg in resolved_calls(text, where, names, tables, failures):
            if not where.startswith('driver/kmd/'):
                failures.append(f'{where}: settings access outside driver/kmd at line {line}')
                continue
            for name in payload:
                if fn in BOOT:
                    used.add(name)
                    if fn == 'ParameterOrDefaultDword':
                        used_fallback.add(name)
                    if name not in parameters or (fn == 'ParameterOrDefaultDword' and name not in fallback):
                        failures.append(f'{where}:{line}: {name} not listed for {fn} in boot-parameters.json')
                    continue
                spec = settings.get(name)
                if fn == 'GuardDeleteSetting':
                    if spec is None:
                        failures.append(f'{where}:{line}: {name} is not a root entry of the catalog')
                    else:
                        checked += 1
                    continue
                if spec is None or spec['type'] != 'dword':
                    failures.append(f'{where}:{line}: {name} is not a root DWORD entry of the catalog')
                    continue
                checked += 1
                if default_arg is None:
                    continue
                default = unwrap(default_arg)
                value = literal(default)
                if value is None and default in ('TRUE', 'FALSE'):
                    value = 1 if default == 'TRUE' else 0
                if value is None and default in macros:
                    if len(macros[default]) != 1:
                        failures.append(f'{where}:{line}: conflicting values for {default}')
                        continue
                    value = next(iter(macros[default]))
                if value is None:
                    computed += 1       # a computed default: the catalog code default still decides at run time
                    continue
                if spec['kind'] == 'setting' and spec['code'] is not None and spec['code'] != value:
                    failures.append(f'{where}:{line}: {name} default {value} in the call, {spec["code"]} in the catalog')
    for name in sorted(parameters - used):
        failures.append(f'boot-parameters.json: unused parameter {name}')
    for name in sorted(fallback - used_fallback):
        failures.append(f'boot-parameters.json: unused DefaultsV2 entry {name}')
    return checked, computed, failures


def names_dword(text, name):
    """Match the generated key itself, outside comments and quoted text."""
    if 'AmdgpuDword_' not in text:
        return False
    code = re.sub(r'"(?:\\.|[^"\\])*"', ' ', strip_comments(text))
    return re.search(r'\bAmdgpuDword_' + re.escape(name) + r'\b', code) is not None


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
                if s['path'] or s['type'] != 'dword' or not names_dword(texts[ref], s['name']):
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
    print(f'driver-state-settings: {checked} accesses match the catalog ({computed} with a computed default), '
          f'{len(failures)} failures')
    print(f'driver-state-settings: {refs} catalog source references, {len(source_failures)} failures')
    sys.exit(1 if failures or source_failures else 0)


if __name__ == '__main__':
    main()
