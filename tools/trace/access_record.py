# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reader of the hardware access recordings of a lab kernel driver (driver/kmd/access_record.h).

  access_record.py summary FILE [--image SYS]      counts, memory ranges, mappings and every address that was used
  access_record.py list FILE                       every record, one line each
  access_record.py compare A B [--reads]           is the sequence of accesses the same? exit 0 yes, 1 no
  access_record.py check FILE --allow LIST         is every access in the list? exit 0 yes, 1 no
  access_record.py check FILE --none               are there no accesses at all?

An address in a memory range of the device prints as BAR0, BAR2 or BAR5 plus an offset, when the device has the three
ranges of an AMD GPU, and as RANGE<n> plus an offset when it has another number. Any other address is physical.

`compare` takes each thread by itself, in the order of their first access, because the interleaving of two threads is
not the same in two runs. A run of equal reads of one address (a poll), with its stalls and sleeps, counts as one read.
The place in the code, the time and the processor do not count. The values of reads count only with --reads.

The list of `check` has one rule for each line, `#` starts a comment:
  read|write|map  <place>[-<last place>]     a place is BAR5+0x1234 or a physical address
  config-read|config-write  <offset>[-<last offset>]
  port-read|port-write|bus-data  <number>[-<last number>]
Stalls, sleeps, unmaps and the memory ranges themselves need no rule. A recording that lost records never passes."""
import argparse
import struct
import subprocess
import sys
from collections import OrderedDict, namedtuple
from pathlib import Path

MAGIC = 0x43434142
VERSION = 1
HEADER = struct.Struct("<8I Q 24s")
RECORD = struct.Struct("<I 4B 2I 2Q")
KINDS = {1: "read", 2: "write", 3: "port-read", 4: "port-write", 5: "config-read", 6: "config-write", 7: "bus-data",
         8: "map", 9: "map-bytes", 10: "unmap", 11: "stall", 12: "sleep", 13: "physical-copy", 14: "range"}
WAITS = ("stall", "sleep")
FREE = ("stall", "sleep", "unmap", "map-bytes", "range")        # no rule needed in a list of `check`
AMD_RANGES = ("BAR0", "BAR2", "BAR5")
READS = ("read", "port-read", "config-read", "bus-data")

Header = namedtuple("Header", "records lost maps_lost status driver begin entry")
Access = namedtuple("Access", "index thread kind width irql processor time site place value")


class Recording:
    """One file. `accesses` holds the records with their addresses turned into places."""

    def __init__(self, path):
        data = Path(path).read_bytes()
        if len(data) < HEADER.size:
            raise ValueError(f"{path}: {len(data)} bytes, no header")
        magic, version, size, count, lost, maps_lost, status, driver, begin, entry = HEADER.unpack_from(data)
        if magic != MAGIC or version != VERSION or size != RECORD.size:
            raise ValueError(f"{path}: not a recording of version {VERSION}")
        if len(data) != HEADER.size + count * RECORD.size:
            raise ValueError(f"{path}: {len(data)} bytes, {count} records need {HEADER.size + count * RECORD.size}")
        self.path = str(path)
        self.header = Header(count, lost, maps_lost, status, driver, begin, entry.split(b"\0")[0].decode("ascii"))
        self.ranges = []                        # (physical, bytes, name)
        self.mappings = []                      # (physical, bytes) in the order of the recording
        raw = [RECORD.unpack_from(data, HEADER.size + i * RECORD.size) for i in range(count)]
        memory = [(r[7], r[8]) for r in raw if KINDS.get(r[1]) == "range"]
        for number, (physical, size) in enumerate(memory):
            name = AMD_RANGES[number] if len(memory) == len(AMD_RANGES) else f"RANGE{number}"
            self.ranges.append((physical, size, name))
        self.accesses = self._resolve(raw)

    def place(self, physical):
        for start, size, name in self.ranges:
            if start <= physical < start + size:
                return f"{name}+0x{physical - start:X}"
        return f"0x{physical:X}"

    def _resolve(self, raw):
        live = {}                               # CPU address -> [physical, bytes]
        accesses = []
        for index, (thread, kind, width, irql, processor, time, site, address, value) in enumerate(raw):
            name = KINDS.get(kind)
            if name is None:
                raise ValueError(f"{self.path}: record {index} has the unknown kind {kind}")
            place = f"0x{address:X}"
            if name == "map":
                if address:
                    live[address] = [value, 0]
                place = self.place(value)
                value = 0 if address else 1     # 1: the mapping failed
            elif name == "map-bytes":
                if address:
                    if address not in live:
                        raise ValueError(f"{self.path}: record {index} gives the length of an unknown mapping")
                    live[address][1] = value
                    self.mappings.append(tuple(live[address]))
                    place = self.place(live[address][0])
                else:
                    place = "-"
            elif name == "unmap":
                place = self.place(live.pop(address)[0]) if address in live else "?" + place
            elif name in ("read", "write"):
                for base, (physical, size) in live.items():
                    if base <= address < base + size:
                        place = self.place(physical + address - base)
                        break
                else:
                    place = "?" + place         # a mapping that the recorder did not see
            elif name in ("physical-copy", "range"):
                place = self.place(address) if name == "physical-copy" else place
            elif name in ("config-read", "config-write", "bus-data"):
                space, offset = address >> 32, address & 0xFFFFFFFF
                place = f"0x{offset:X}" if space == 0 else f"{space}:0x{offset:X}"
            elif name in WAITS:
                place = "-"
            accesses.append(Access(index, thread, name, width, irql, processor, time, site, place, value))
        return accesses


def sequences(recording, reads):
    """The accesses of each thread as (kind, width, place, value), one list for each thread in the order of their first
    access. A poll is one read: its last value counts with `reads`."""
    threads = OrderedDict()
    for a in recording.accesses:
        if a.kind in WAITS or a.kind == "range":
            continue
        steps = threads.setdefault(a.thread, [])
        value = a.value if a.kind not in READS or reads else None
        step = (a.kind, a.width, a.place, value)
        if a.kind in READS and steps and steps[-1][0][:3] == step[:3]:
            steps[-1] = (step, a.index)
        else:
            steps.append((step, a.index))
    return list(threads.values())


def text(step):
    kind, width, place, value = step
    return f"{kind}{width * 8 if width else ''} {place}" + ("" if value is None else f" = 0x{value:X}")


def compare(a, b, reads=False):
    """The differences as lines of text; none means that the sequences are equal."""
    lines = []
    for r in (a, b):
        if r.header.lost or r.header.maps_lost:
            lines.append(f"{r.path}: {r.header.lost} records and {r.header.maps_lost} mappings are lost")
    if a.header.entry != b.header.entry or a.header.status != b.header.status:
        lines.append(f"entry {a.header.entry} 0x{a.header.status:08X} against {b.header.entry} 0x{b.header.status:08X}")
    left, right = sequences(a, reads), sequences(b, reads)
    if len(left) != len(right):
        lines.append(f"{len(left)} threads against {len(right)}")
    for number, (x, y) in enumerate(zip(left, right)):
        for i in range(max(len(x), len(y))):
            p = x[i] if i < len(x) else None
            q = y[i] if i < len(y) else None
            if p is None or q is None or p[0] != q[0]:
                lines.append(f"thread {number}, step {i}: "
                             + (f"{text(p[0])} (record {p[1]})" if p else "no more accesses") + " against "
                             + (f"{text(q[0])} (record {q[1]})" if q else "no more accesses"))
                break
    return lines


def parse_place(word):
    """(space, number): the name of the range or an empty name, and the offset or the address."""
    name, plus, offset = word.partition("+")
    return (name, int(offset, 0)) if plus else ("", int(word, 0))


class Rules:
    def __init__(self, lines):
        self.rules = []
        for number, line in enumerate(lines, 1):
            words = line.split("#")[0].split()
            if not words:
                continue
            if len(words) != 2 or words[0] not in KINDS.values() or words[0] in FREE:
                raise ValueError(f"rule {number}: {line.strip()}")
            first, _, last = words[1].partition("-")
            low = parse_place(first)
            high = parse_place(last) if last else low
            if low[0] != high[0] or low[1] > high[1]:
                raise ValueError(f"rule {number}: {line.strip()}")
            self.rules.append((words[0], low, high))

    def allow(self, access):
        if access.place.startswith("?") or ":" in access.place:
            return False
        space, number = parse_place(access.place)
        last = number + max(access.width, 1) - 1
        return any(kind == access.kind and low[0] == space and low[1] <= number and
                   (last <= high[1] or number == low[1] == high[1]) for kind, low, high in self.rules)


def check(recording, rules):
    """The accesses that no rule allows, as lines of text. `rules` None: no access at all is allowed."""
    h = recording.header
    lines = [f"{h.lost} records and {h.maps_lost} mappings are lost"] if h.lost or h.maps_lost else []
    for a in recording.accesses:
        if rules is None and a.kind in ("range",) + WAITS:
            continue
        if rules is not None and (a.kind in FREE or rules.allow(a)):
            continue
        lines.append(f"record {a.index}: {text((a.kind, a.width, a.place, a.value))}")
    return lines


def functions(image, sites):
    """The function of each place, from the PDB next to the image. Without the tool or the PDB: no names."""
    tool = next(iter(sorted(Path(__file__).resolve().parents[2].parent.glob("toolchain/llvm-*/bin/llvm-symbolizer.exe"))),
                None) or "llvm-symbolizer"
    try:
        out = subprocess.run([str(tool), f"--obj={image}", "--relative-address", "--output-style=LLVM", "--functions",
                              "--no-inlines"], input="\n".join(f"0x{s:X}" for s in sites) + "\n", text=True,
                             capture_output=True, check=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return {}
    blocks = [b.strip().splitlines() for b in out.strip().split("\n\n")]
    return {s: b[0] for s, b in zip(sites, blocks) if b and b[0] != "??"}


def summary(recording, image=None):
    h = recording.header
    yield (f"{h.entry}: status 0x{h.status:08X}, {h.records} records, {h.lost} lost, {h.maps_lost} mappings lost, "
           f"driver 0x{h.driver:X}")
    for physical, size, name in recording.ranges:
        yield f"range {name}: 0x{physical:X}, 0x{size:X} bytes"
    for physical, size in recording.mappings:
        yield f"mapping {recording.place(physical)}, 0x{size:X} bytes"
    counts, places = OrderedDict(), OrderedDict()
    for a in recording.accesses:
        counts[a.kind] = counts.get(a.kind, 0) + 1
        if a.kind not in FREE + ("map",):
            row = places.setdefault((a.kind, a.width, a.place), [0, a.value, a.value, set()])
            row[0] += 1
            row[2] = a.value
            row[3].add(a.site)
    yield "records: " + (", ".join(f"{k} {n}" for k, n in counts.items()) or "none")
    names = functions(image, sorted({s for row in places.values() for s in row[3]})) if image else {}
    for (kind, width, place), (count, first, last, sites) in places.items():
        values = f"0x{first:X}" if first == last else f"0x{first:X} .. 0x{last:X}"
        yield (f"{kind}{width * 8 if width else ''} {place} x{count} {values} from "
               + ", ".join(sorted({names.get(s, f'+0x{s:X}') for s in sites})))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("summary")
    p.add_argument("file")
    p.add_argument("--image", help="the driver image with its PDB, for the names of the functions")
    commands.add_parser("list").add_argument("file")
    p = commands.add_parser("compare")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--reads", action="store_true", help="the values of reads count too")
    p = commands.add_parser("check")
    p.add_argument("file")
    p.add_argument("--allow", help="the file with the rules")
    p.add_argument("--none", action="store_true", help="no access at all")
    args = parser.parse_args(argv)

    if args.command == "compare":
        lines = compare(Recording(args.a), Recording(args.b), args.reads)
        print("\n".join(lines) if lines else "the accesses are the same")
        return 1 if lines else 0
    recording = Recording(args.file)
    if args.command == "summary":
        print("\n".join(summary(recording, args.image)))
        return 0
    if args.command == "list":
        for a in recording.accesses:
            print(f"{a.index} {a.time} us thread {a.thread} irql {a.irql} +0x{a.site:X} "
                  + text((a.kind, a.width, a.place, a.value)))
        return 0
    if bool(args.allow) == args.none:
        parser.error("check needs --allow or --none")
    rules = None if args.none else Rules(Path(args.allow).read_text(encoding="utf-8").splitlines())
    lines = check(recording, rules)
    print("\n".join(lines[:50]) if lines else f"{recording.header.entry}: every access is allowed")
    if len(lines) > 50:
        print(f"... {len(lines)} lines")
    return 1 if lines else 0


if __name__ == "__main__":
    sys.exit(main())
