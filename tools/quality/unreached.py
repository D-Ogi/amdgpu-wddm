# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The parts that the gates of unreached functions share: kmd_unreached.py (the kernel-mode driver) and
d3d12_unreached.py (the D3D12 shell).

A gate builds its image two times, as release and as lab, without inlining (/Ob0) and without folding (/OPT:NOICF).
The linker then drops each function that no code reaches from the entry point. A function that an object file defines
and that the map of the linked image does not have is unreached. Only a function that both flavours drop counts. A
caller in a test does not count, because no test is linked here.

A gate judges a function only when the source file of its object defines it. The line tables that the compiler writes
into the object (/Z7 or /Zi) name the file of each function. The gate counts the other functions, which come from
headers and included files, and does not judge them. An inline function that nothing calls is not in an object at
all, so these gates cannot see it.
"""
import argparse
import dataclasses
import functools
import pathlib
import re
import struct
import typing

FLAVOURS = ('release', 'lab')
AMD64 = 0x8664
FUNCTION, STATIC = 0x20, 3
BIGOBJ = bytes.fromhex('c7a1bad1eebaa94baf20faf66aa4dcb8')  # the class in a /bigobj header. /GL and imports have another.
LINES, STRINGS, FILES, SECREL = 0xf2, 0xf3, 0xf4, 0xb  # the parts of a .debug$S section, and a relocation to a symbol
MANY_RELOCATIONS = 0x1000000  # more than 65534: the header has 65535, and the first relocation has their number
# The linker marks a function with f, and a function that is inline also with i. Data has no f.
MAP_FUNCTION = re.compile(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+[0-9a-f]{16}\s+f\s+(?:i\s+)?(\S+)\s*$')


class GateError(Exception):
    """The builds cannot be judged. This is never a pass."""


def piece(data, at, size):
    """A part of an object file. A slice alone gives fewer bytes when the file ends too early, and no error."""
    if not 0 <= size <= len(data) - at:
        raise ValueError(f'{size} bytes at {at} are not all there')
    return data[at:at + size]


def text(data, at):
    return data[at:data.index(b'\0', at)].decode('utf-8')


def source_files(data, first, sections):
    """The source file of each function that has a line table: {number of its symbol: path}."""
    lines, parts = {}, {}
    for i in range(sections):
        name, length, start, at, relocations, flags = struct.unpack_from('<8s8xIII4xH2xI', data, first + i * 40)
        if name != b'.debug$S':
            continue
        if flags & MANY_RELOCATIONS and relocations == 0xffff:
            at, relocations = at + 10, struct.unpack_from('<I', data, at)[0] - 1
        symbols = {address: symbol for address, symbol, kind in struct.iter_unpack(
            '<IIH', piece(data, at, relocations * 10)) if kind == SECREL}
        section = piece(data, start, length)
        version, part = struct.unpack_from('<I', section)[0], 4
        if version != 4:
            raise ValueError(f'.debug$S has version {version}')
        while part < length:
            kind, size = struct.unpack_from('<II', section, part)
            content = piece(section, part + 8, size)
            if kind == LINES:  # the lines from one place in a function, and the first file is that of the first line
                offset, file = struct.unpack_from('<I8xI', content)
                if offset == 0:
                    lines[symbols[part + 8]] = file
            else:
                parts[kind] = content
            part += 8 + (size + 3 & ~3)
    return {symbol: text(parts[STRINGS], struct.unpack_from('<I', parts[FILES], file)[0])
            for symbol, file in lines.items()}


def object_functions(path):
    """The functions that an object file defines: (name, is static, source file or None)."""
    data = path.read_bytes()
    if data[:4] == b'\0\0\xff\xff':  # /bigobj: 32-bit section numbers, for a file with more than 65279 sections
        version, machine, kind, sections, table, count = struct.unpack_from('<4xHH4x16s16xIII', data)
        machine = machine if (version, kind) == (2, BIGOBJ) else 0
        first, size, layout = 56, 20, '<iHBB'
    else:
        machine, sections, _, table, count, optional, _ = struct.unpack_from('<HHIIIHH', data)
        first, size, layout = 20 + optional, 18, '<hHBB'
    if machine != AMD64:
        raise GateError(f'{path}: not a plain x64 object file (machine 0x{machine:04x})')
    files, strings, found, i = source_files(data, first, sections), table + count * size, [], 0
    symbols = piece(data, table, count * size)
    while i < count:
        raw = symbols[i * size:i * size + 8]
        section, kind, storage, extra = struct.unpack_from(layout, symbols, i * size + 12)
        if kind == FUNCTION and section > 0:
            long = raw[:4] == b'\0\0\0\0'
            name = text(data, strings + struct.unpack('<I', raw[4:])[0]) if long else raw.rstrip(b'\0').decode('utf-8')
            found.append((name, storage == STATIC, files.get(i)))
        i += 1 + extra
    if i != count:
        raise ValueError('the last symbol has more records than the table')
    return found


def linked_functions(path):
    """The functions of a linker map: (names of the public ones, pairs (name, object file) of the static ones)."""
    publics, _, statics = path.read_text(encoding='utf-8', errors='replace').partition('\n Static symbols')
    read = lambda part: [m.groups() for m in map(MAP_FUNCTION.match, part.splitlines()) if m]
    return {name for name, _ in read(publics)}, {(name, obj.lower()) for name, obj in read(statics)}


def load(path):
    """The baseline: (head lines, {(file, name): reason})."""
    head, rows = [], {}
    for line in path.read_text(encoding='utf-8').splitlines() if path.is_file() else []:
        if line.startswith('#') or not line.strip():
            head.append(line)
            continue
        parts = line.split('\t')
        if len(parts) not in (2, 3):
            raise GateError(f'{path}: a line is not <file><tab><function>[<tab><reason>]: {line}')
        rows[(parts[0], parts[1])] = parts[2] if len(parts) == 3 else ''
    return head, rows


def save(path, head, rows):
    lines = ['\t'.join(filter(None, (*key, rows[key]))) for key in sorted(rows)]
    path.write_text('\n'.join(head + lines) + '\n', encoding='utf-8', newline='\n')


@dataclasses.dataclass
class Gate:
    """One image. sources(directory) gives the source files of the build in that directory. build(arguments) makes the
    two builds in --out: <flavour>/obj/<source>.obj and <flavour>/<map>. names(symbol) gives the name to report, or None
    for a function that the gate does not judge. control is the symbol of a function that nothing calls and that the
    build adds. A build that keeps it cannot show an unreached function."""
    name: str
    image: str
    map: str
    entry: str
    baseline: pathlib.Path
    sources: typing.Callable
    build: typing.Callable
    names: typing.Callable = lambda symbol: symbol
    control: str = ''

    def unreached(self, build):
        """The functions that the linker dropped from one build: {(source file, symbol, that file defines it)}."""
        publics, statics = linked_functions(build / self.map)
        resolved = functools.cache(lambda file: pathlib.Path(file).resolve())
        dropped, reached = set(), set()
        for source in self.sources(build):
            obj = build / 'obj' / (source.stem + '.obj')
            if not obj.is_file():
                raise GateError(f'{build}: no object file for {source.name}')
            try:
                functions = object_functions(obj)
            except (struct.error, ValueError, KeyError) as e:
                raise GateError(f'{obj}: not a complete object file ({e!r})') from e
            for symbol, static, file in functions:
                if self.names(symbol) and not (file and pathlib.Path(file).is_absolute()):
                    raise GateError(f'{obj}: no line table with a full path for {symbol}')
                own = bool(file) and resolved(file) == resolved(source)
                # Two files can each have a static function with one name, so a static needs its own object in the map.
                if (symbol, obj.name.lower()) not in statics if static else symbol not in publics:
                    dropped.add((source, symbol, own))
                elif own:
                    reached.add(symbol)
        # Without this, a build whose files all look like headers has nothing to judge, and passes.
        if self.entry not in reached:
            raise GateError(f'{build}: the image does not have {self.entry} from a source file')
        if self.control and self.control not in {symbol for _, symbol, own in dropped if own}:
            raise GateError(f'{build}: the linker did not drop the control function, so it drops nothing')
        return {row for row in dropped if row[1] != self.control}

    def findings(self, builds, repo):
        """(functions to judge as (file, name), number of the others)."""
        release, lab = (self.unreached(builds / f) for f in FLAVOURS)
        both = [(source, own and self.names(symbol)) for source, symbol, own in release & lab]
        judged = {(source.resolve().relative_to(repo).as_posix(), name) for source, name in both if name}
        return judged, sum(not name for _, name in both)

    def main(self, argv, doc, options=lambda parser: None):
        here = pathlib.Path(__file__).resolve()
        p = argparse.ArgumentParser(description=doc.splitlines()[0])
        p.add_argument('--repo', type=pathlib.Path, default=here.parents[2])
        p.add_argument('--out', type=pathlib.Path, required=True, help='the directory of the two builds')
        p.add_argument('--baseline', type=pathlib.Path, default=self.baseline)
        p.add_argument('--no-build', action='store_true', help='judge the builds that are in --out already')
        p.add_argument('--accept', action='store_true', help='add the new functions to the baseline')
        p.add_argument('--prune', action='store_true',
                       help='remove the baseline lines that the code does not need any more')
        options(p)
        a = p.parse_args(argv)
        a.repo, a.out = a.repo.resolve(), a.out.resolve()
        try:
            head, accepted = load(a.baseline)
            if not a.no_build:
                self.build(a)
            found, others = self.findings(a.out, a.repo)
        except (GateError, OSError) as e:
            print(f'{self.name}: FAIL, {e}')
            return 1
        new, gone = sorted(found - accepted.keys()), sorted(accepted.keys() - found)
        if a.accept or a.prune:
            rows = {k: v for k, v in accepted.items() if k in found or not a.prune}
            rows.update({k: '' for k in new if a.accept})
            save(a.baseline, head, rows)
            print(f'{self.name}: {len(rows)} line(s) in {a.baseline}, {len(accepted)} before')
            return 0
        for file, name in gone:
            print(f'note: {file}: {name} is reached now, or is gone. Remove its baseline line (--prune).')
        for file, name in new:
            print(f'FAIL: {file}: nothing in the {self.image} reaches {name}. Remove it, or call it.')
        print(f'{self.name}: {"FAIL" if new else "PASS"}, {len(found)} unreached function(s), {len(new)} new, '
              f'{len(gone)} note(s), {others} from headers not judged')
        return 1 if new else 0
