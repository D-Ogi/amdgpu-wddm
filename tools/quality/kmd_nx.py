# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reject known executable-memory requests in production KMD C sources.

BD-218 regression guard, not an HVCI compatibility proof. Scan every conditional
branch, excluding driver/kmd/test. Comments and string/character literals do not
count. This lexical check cannot resolve numeric protections, computed values,
token-pasting macros, external libraries, or runtime mappings. These still need
compiled-artifact inspection and Code Integrity Verifier/HVCI acceptance.

Also reject forbidden registry APIs and hardcoded registry path string literals
in production KMD sources.

Contracts: WDK wdm.h and MicrosoftDocs/windows-driver-docs,
driversecurity/implement-hvci-compatible-code.md. Legacy contiguous allocators
return executable memory; use MmAllocateContiguousNodeMemory with NX protection.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re


FORBIDDEN = frozenset({
    "MmAllocateContiguousMemory", "MmAllocateContiguousMemorySpecifyCache",
    "MmAllocateContiguousMemorySpecifyCacheNode", "NonPagedPool",
    "NonPagedPoolExecute", "NonPagedPoolCacheAligned",
    "POOL_FLAG_NON_PAGED_EXECUTE", "PAGE_EXECUTE", "PAGE_EXECUTE_READ",
    "PAGE_EXECUTE_READWRITE", "PAGE_EXECUTE_WRITECOPY",
})
FORBIDDEN_REGISTRY_APIS = frozenset({
    "RtlQueryRegistryValues", "RtlQueryRegistryValuesEx",
    "RtlWriteRegistryValue", "RtlDeleteRegistryValue",
    "RtlCheckRegistryKey", "RtlCreateRegistryKey",
    "WdfDriverOpenParametersRegistryKey",
})
FORBIDDEN_REGISTRY_PATHS = (
    "\\registry\\", "currentcontrolset", "services\\", "hklm\\", "hkey_",
    "software\\amdgpu-wddm", "control\\graphicsdrivers",
)
LEX = re.compile(
    r'/\*.*?\*/|//[^\n]*|'
    r'(?:u8|[LuU])?"(?:\\.|[^"\\])*"|'
    r"(?:u8|[LuU])?'(?:\\.|[^'\\])*'|"
    r'[A-Za-z_][A-Za-z_0-9]*', re.S)
_STRING_ESCAPES = {
    '\\': '\\', '"': '"', "'": "'", 'n': '\n', 'r': '\r',
    't': '\t', 'a': '\a', 'b': '\b', 'f': '\f', 'v': '\v', '?': '?',
}
_STRING_ESCAPE_RE = re.compile(r'\\([0-7]{1,3}|x[0-9A-Fa-f]+|.)', re.S)


def _splice(source):
    # Translation phase 2 precedes comment removal. Retain physical line numbers
    # even when an identifier, string literal or // comment continues across a
    # spliced newline.
    parts, locations, line, pos = [], [], 1, 0
    for match in re.finditer(r'\\\r?\n', source):
        chunk = source[pos:match.start()]
        parts.append(chunk)
        for c in chunk:
            locations.append(line)
            line += c == '\n'
        line += 1
        pos = match.end()
    chunk = source[pos:]
    parts.append(chunk)
    for c in chunk:
        locations.append(line)
        line += c == '\n'
    return ''.join(parts), locations


def findings(source):
    text, locations = _splice(source)
    return [{'line': locations[m.start()], 'token': m[0]}
            for m in LEX.finditer(text) if m[0] in FORBIDDEN]


def _unescape_c_string(raw):
    def replace(match):
        esc = match.group(1)
        if esc in _STRING_ESCAPES:
            return _STRING_ESCAPES[esc]
        if esc[0] == 'x':
            return chr(int(esc[1:], 16) & 0xFF)
        if '0' <= esc[0] <= '7':
            return chr(int(esc, 8) & 0xFF)
        return '\\' + esc
    return _STRING_ESCAPE_RE.sub(replace, raw[raw.index('"') + 1:-1])


def registry_findings(source):
    text, locations = _splice(source)
    hits, pieces, start_line, prev_end = [], [], 0, 0

    def flush():
        if not pieces:
            return
        joined = ''.join(pieces).lower()
        for needle in FORBIDDEN_REGISTRY_PATHS:
            if needle in joined:
                hits.append({'line': start_line, 'kind': 'registry-path',
                             'token': needle, 'message': f'hardcoded registry path {needle!r}'})
                break
        pieces.clear()

    for match in LEX.finditer(text):
        tok = match.group(0)
        adjacent = bool(pieces) and not text[prev_end:match.start()].strip()
        if tok.startswith(('//', '/*')):
            if adjacent:
                prev_end = match.end()
            else:
                flush()
            continue
        if tok.endswith('"'):
            if not adjacent:
                flush()
                start_line = locations[match.start()]
            pieces.append(_unescape_c_string(tok))
            prev_end = match.end()
            continue
        flush()
        if tok in FORBIDDEN_REGISTRY_APIS:
            hits.append({'line': locations[match.start()], 'kind': 'registry-api',
                         'token': tok, 'message': f'forbidden registry API {tok}'})
    flush()
    return hits


def check(root):
    base = root / 'driver/kmd'
    errors, files = [], []
    for required in ('gart.c', 'gpumem.c'):
        if not (base / required).is_file():
            errors.append(f'missing required production source: driver/kmd/{required}')
    def traversal_error(error):
        raise error

    try:
        # pathlib glob can suppress directory access errors. Incomplete scans
        # must fail, including an unreadable directory that has no known anchor.
        for directory, dirs, names in os.walk(base, onerror=traversal_error):
            dirs.sort()
            if Path(directory) == base:
                dirs[:] = [d for d in dirs if d.lower() != 'test']
            for filename in sorted(names):
                path = Path(directory) / filename
                if path.suffix.lower() not in ('.c', '.h', '.inc'):
                    continue
                raw = path.read_bytes()
                name = path.relative_to(root).as_posix()
                files.append({'path': name, 'sha256': hashlib.sha256(raw).hexdigest()})
                source = raw.decode('utf-8-sig')
                for hit in findings(source):
                    errors.append(f"{name}:{hit['line']}: executable-memory token {hit['token']}")
                for hit in registry_findings(source):
                    errors.append(f"{name}:{hit['line']}: {hit['message']}")
    except (OSError, UnicodeError) as error:
        errors.append(f'incomplete source scan: {error}')
    return {'status': 'FAIL' if errors else 'PASS', 'errors': errors, 'files': files,
            'scope': 'production driver/kmd C, H and INC lexical regression check only',
            'hvci_acceptance': False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    result = check(args.root)
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        (args.out / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f"kmd-nx: {result['status']}, {len(result['files'])} source files")
    for error in result['errors']:
        print(error)
    return int(bool(result['errors']))


if __name__ == '__main__':
    raise SystemExit(main())
