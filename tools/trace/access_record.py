# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reader of the hardware access recordings of a lab kernel driver (driver/kmd/access_record.h).

  access_record.py summary FILE [--image SYS]      counts, memory ranges, mappings and every address that was used
  access_record.py list FILE                       every record, one line each
  access_record.py compare A B [--reads] [--waits] is the sequence of accesses the same? exit 0 yes, 1 no
  access_record.py check FILE --allow LIST         is every access in the list? exit 0 yes, 1 no
  access_record.py check FILE --none               are there no accesses at all?
  access_record.py check ... --closed              and is no mapping left at the end?

Exit 2: a wrong argument, or a file that is not there, is damaged, or has a wrong rule. The reason is on stderr.

An address in a memory range of the device prints as BAR0, BAR2 or BAR5 plus an offset, when the device has the three
ranges of an AMD GPU, and as RANGE<n> plus an offset when it has another number. Any other address is physical. The
ranges are the ones that Windows gave in this entry, and in an entry without a start the ones of the last start.

`compare` takes each thread by itself, because the interleaving of two threads is not the same in two runs, and the
thread that starts first is not the same either. A run of equal reads of one address (a poll) counts as one read, with
the stalls and sleeps between them. The place in the code, the time and the processor do not count. The values of reads
count only with --reads. The number and the order of the accesses of interrupts, DPCs and code at device IRQL depend on
the time, so only the set of their kinds and places is compared, without their values and their stalls.

A stall or a sleep outside of a poll counts only with --waits, with its length. Without it, a wait that a change of the
code drops, adds or makes longer is no difference. With it, two equal runs can differ: a loop that waits for something
in memory has as many waits as the device needs time.

The list of `check` has one rule for each line, `<kind> <place>[-<last place>]`, and `#` starts a comment. A place has the
form that `list` prints:
  read, write, map, physical-copy     BAR5+0x1234 or a physical address
  config-read, config-write           the offset, and 1:0x10 for the offset 0x10 in the space 1 (DXGK_WHICHSPACE_ROM)
  port-read, port-write               the port
  bus-data                            <bus data type>:<bus>:<slot>+<offset>
An access passes when one rule holds all of its bytes, so a rule with one place permits one byte: a register is
`read BAR5+0x100-BAR5+0x103`. A mapping counts with its whole length, and one that failed counts too. Stalls, sleeps,
unmaps, the memory ranges themselves and a mapping that is older than the recording need no rule. A recording that lost
records, or that can miss an older mapping, never passes. One with a map or an unmap that dxgkrnl refused does not pass.

`summary --image` takes the names of the functions from the PDB in the directory of the image. The image must be the
build that made the recording: the header of the file has its time stamp and its size. The command starts the
llvm-symbolizer of the newest toolchain/llvm-<version> in the workspace (BC250_ROOT, or the nearest directory above
this file that has one), else the one on the PATH."""
import argparse
import os
import re
import struct
import subprocess
import sys
from collections import Counter, OrderedDict, namedtuple
from pathlib import Path

MAGIC = 0x43434142
VERSION = 1
HEADER = struct.Struct("<10I Q 24s")
RECORD = struct.Struct("<I 4B 2I 2Q")
KINDS = {1: "read", 2: "write", 3: "port-read", 4: "port-write", 5: "config-read", 6: "config-write", 7: "bus-data",
         8: "map", 9: "map-bytes", 10: "unmap", 11: "stall", 12: "sleep", 13: "physical-copy", 14: "range", 15: "failed"}
WAITS = ("stall", "sleep")
FREE = ("stall", "sleep", "unmap", "map", "range")      # need no rule. The second record of a mapping has its length
RULED = ("read", "write", "map", "physical-copy", "config-read", "config-write", "port-read", "port-write", "bus-data")
AMD_RANGES = ("BAR0", "BAR2", "BAR5")
READS = ("read", "port-read", "config-read", "bus-data")

Header = namedtuple("Header", "records lost maps_lost status driver build begin entry")   # build: see build_of
Access = namedtuple("Access", "index thread kind width irql processor time site place value")


class Recording:
    """One file. `accesses` holds the records with their addresses turned into places."""

    def __init__(self, path):
        data = Path(path).read_bytes()
        if len(data) < HEADER.size:
            raise ValueError(f"{path}: {len(data)} bytes, no header")
        magic, version, size, count, lost, maps_lost, status, driver, stamp, image, begin, entry = HEADER.unpack_from(data)
        if magic != MAGIC or version != VERSION or size != RECORD.size:
            raise ValueError(f"{path}: not a recording of version {VERSION}")
        if len(data) != HEADER.size + count * RECORD.size:
            raise ValueError(f"{path}: {len(data)} bytes, {count} records need {HEADER.size + count * RECORD.size}")
        self.path = str(path)
        self.header = Header(count, lost, maps_lost, status, driver, (stamp, image), begin,
                             entry.split(b"\0")[0].decode("ascii"))
        self.ranges = []                        # (physical, bytes, name)
        self.older = []                         # (physical, bytes) of the mappings from before the recording
        self.mappings = []                      # the same for the ones of this entry, in their order
        self.open = []                          # the same for the mappings that are left at the end
        raw = [RECORD.unpack_from(data, HEADER.size + i * RECORD.size) for i in range(count)]
        found = [(r[6], (r[7], r[8])) for r in raw if KINDS.get(r[1]) == "range"]
        own = [memory for site, memory in found if site]        # Windows can give other ranges at a new start
        memory = list(OrderedDict.fromkeys(own or [memory for _, memory in found]))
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
        live = {}                               # CPU address -> (physical, bytes)
        started = {}                            # (thread, CPU address) -> physical: a mapping without its length yet
        ended = {}                              # thread -> (CPU address, mapping), when its newest record is an unmap
        accesses = []
        for index, (thread, kind, width, irql, processor, time, site, address, value) in enumerate(raw):
            name = KINDS.get(kind)
            if kind == 0 and self.header.lost:
                continue                        # the driver took this place and did not fill it (access_record.h, Lost)
            if name is None:
                raise ValueError(f"{self.path}: record {index} has the unknown kind {kind}")
            unmapped = ended.pop(thread, None)
            place = f"0x{address:X}"
            older = site == 0                   # a range or a mapping from before the recording has no place in the code
            if name == "map":
                started[thread, address] = value
                place = self.place(value)
                value = 0 if address else 1     # 1: the mapping failed
            elif name == "map-bytes":
                # Also an error when records are lost. The buffer fills in order, so a mapping that is lost takes its
                # length with it. And a recording begins under the lock of the mappings, so never between the two.
                if (thread, address) not in started:
                    raise ValueError(f"{self.path}: record {index} gives the length of an unknown mapping")
                physical = started.pop((thread, address))
                place = self.place(physical)
                if address:
                    live[address] = (physical, value)
                    (self.older if older else self.mappings).append(live[address])
            elif name == "unmap":
                if address in live:
                    ended[thread] = (address, live.pop(address))
                    place = self.place(ended[thread][1][0])
                else:
                    place = "?" + place
            elif name in ("read", "write"):
                for base, (physical, size) in live.items():
                    if base <= address < base + size:
                        place = self.place(physical + address - base)
                        break
                else:
                    place = "?" + place         # a mapping that the recorder did not see
            elif name in ("physical-copy", "range"):
                place = self.place(address) if name == "physical-copy" else place
            elif name in ("config-read", "config-write"):
                space, offset = address >> 32, address & 0xFFFFFFFF
                place = f"0x{offset:X}" if space == 0 else f"{space}:0x{offset:X}"
            elif name == "bus-data":
                bus_type, bus, slot, offset = (address >> shift & 0xFFFF for shift in (48, 32, 16, 0))
                place = f"{bus_type}:{bus}:0x{slot:X}+0x{offset:X}"
            elif name in WAITS + ("failed",):   # the record before it in the same thread says what failed
                place = "-"
                if name == "failed" and unmapped:
                    live[unmapped[0]] = unmapped[1]     # dxgkrnl did not unmap it
            if not (older and name in ("range", "map", "map-bytes")):
                accesses.append(Access(index, thread, name, width, irql, processor, time, site, place, value))
        if started and not self.header.lost:
            raise ValueError(f"{self.path}: a mapping has no length")
        self.open = list(live.values())
        return accesses


def extent(access):
    """(the kind of its rule, the bytes that it touches). An access without a width has its byte count in the value."""
    kind = "map" if access.kind == "map-bytes" else access.kind
    return kind, max(1, access.width or access.value)


def sequences(recording, reads, waits):
    """The accesses of each thread as [(kind, width, place, value), record], one list for each thread, and the set of the
    accesses that have no thread. A poll is one read: its last value counts with `reads`. The waits of the threads are
    steps too with `waits`, but not the ones inside a poll."""
    threads, loose = OrderedDict(), set()
    for a in recording.accesses:
        if a.kind == "range" or a.kind in WAITS and not (waits and a.thread):
            continue
        if a.thread == 0:
            loose.add((a.kind, a.width, a.place, None))
            continue
        steps = threads.setdefault(a.thread, [])
        value = a.value if a.kind not in READS or reads else None
        step = (a.kind, a.width, a.place, value)
        last = len(steps) - 1                   # the step before the waits at the end of the list
        while last >= 0 and steps[last][0][0] in WAITS:
            last -= 1
        if a.kind in READS and last >= 0 and steps[last][0][:3] == step[:3]:
            del steps[last:]                    # the poll goes on
        steps.append((step, a.index))
    return list(threads.values()), loose


def text(step):
    kind, width, place, value = step
    return f"{kind}{width * 8 if width else ''} {place}" + ("" if value is None else f" = 0x{value:X}")


def holes(header):
    """What a recording does not have, as text."""
    return f"{header.lost} records lost, {header.maps_lost} mappings without a place"


def compare(a, b, reads=False, waits=False):
    """The differences as lines of text; none means that the sequences are equal."""
    lines = []
    for r in (a, b):
        if r.header.lost or r.header.maps_lost:
            lines.append(f"{r.path}: {holes(r.header)}")
    if a.header.entry != b.header.entry or a.header.status != b.header.status:
        lines.append(f"entry {a.header.entry} 0x{a.header.status:08X} against {b.header.entry} 0x{b.header.status:08X}")
    before = [Counter((r.place(start), size) for start, size in r.older) for r in (a, b)]
    if before[0] != before[1]:
        lines.append(f"older mappings: {sorted(before[0].elements())} against {sorted(before[1].elements())}")
    (left, loose), (right, other) = sequences(a, reads, waits), sequences(b, reads, waits)
    for r, only in ((a, loose - other), (b, other - loose)):
        lines += [f"without a thread, only in {r.path}: {text(step)}" for step in sorted(only, key=text)]
    if len(left) != len(right):
        lines.append(f"{len(left)} threads against {len(right)}")
    # The threads with the same work go first, and what is left is compared in the order of the first access.
    for x in list(left):
        y = next((y for y in right if [step for step, _ in x] == [step for step, _ in y]), None)
        if y is not None:
            left.remove(x)
            right.remove(y)
    for number, (x, y) in enumerate(zip(left, right)):
        for i in range(max(len(x), len(y))):
            p = x[i] if i < len(x) else None
            q = y[i] if i < len(y) else None
            if p is None or q is None or p[0] != q[0]:
                lines.append(f"different thread {number}, step {i}: "
                             + (f"{text(p[0])} (record {p[1]})" if p else "no more accesses") + " against "
                             + (f"{text(q[0])} (record {q[1]})" if q else "no more accesses"))
                break
    return lines


def parse_place(word):
    """(space, number). The number is the last one of the place, and the space is all that stands before it, with each
    of its numbers in one form: 1:0x10 and 0x1:16 are the same place."""
    *space, number = re.split("([:+])", word)
    if "" in space:
        raise ValueError(word)
    return [int(part, 0) if part[:1].isdigit() else part for part in space], int(number, 0)


class Rules:
    def __init__(self, lines):
        self.rules = []
        for number, line in enumerate(lines, 1):
            words = line.split("#")[0].split()
            if not words:
                continue
            try:
                kind, places = words
                first, dash, last = places.partition("-")
                low = parse_place(first)
                high = parse_place(last) if dash else low
            except ValueError:
                kind = None                     # not two words, or not a place
            if kind not in RULED or low[0] != high[0] or low[1] > high[1]:
                raise ValueError(f"rule {number}: {line.strip()}")
            self.rules.append((kind, low, high))

    def allow(self, access):
        if access.kind == "failed" or access.place.startswith("?"):
            return False
        space, first = parse_place(access.place)
        kind, size = extent(access)
        return any(rule == kind and low[0] == space and low[1] <= first and first + size - 1 <= high[1]
                   for rule, low, high in self.rules)


def check(recording, rules, closed=False):
    """The accesses that no rule allows, as lines of text. `rules` None: no access at all is allowed. `closed`: a
    mapping that is left at the end is a line too."""
    h = recording.header
    lines = [holes(h)] if h.lost or h.maps_lost else []
    for a in recording.accesses:
        if rules is None and a.kind in ("range",) + WAITS:
            continue
        if rules is not None and (a.kind in FREE or rules.allow(a)):
            continue
        lines.append(f"record {a.index}: {text((a.kind, a.width, a.place, a.value))}")
    if closed:
        lines += [f"still mapped at the end: {recording.place(start)}, 0x{size:X} bytes" for start, size in recording.open]
    return lines


def symbolizer():
    """The newest llvm-symbolizer of the workspace, else the name of the one on the PATH."""
    root = os.environ.get("BC250_ROOT")
    for workspace in [Path(root)] if root else Path(__file__).resolve().parents:
        tools = list(workspace.glob("toolchain/llvm-[0-9]*/bin/llvm-symbolizer.exe"))
        if tools:
            return max(tools, key=lambda tool: [int(number) for number in re.findall(r"\d+", tool.parents[1].name)])
    return "llvm-symbolizer"


def build_of(image):
    """TimeDateStamp and SizeOfImage of a driver file. A recording has the ones of the driver that made it."""
    data = Path(image).read_bytes()
    at = struct.unpack_from("<I", data, 0x3C)[0] if data[:2] == b"MZ" and len(data) >= 0x40 else len(data)
    if data[at:at + 4] != b"PE\0\0" or len(data) < at + 84:
        raise ValueError(f"{image}: no driver image")
    return struct.unpack_from("<I", data, at + 8) + struct.unpack_from("<I", data, at + 80)


def functions(image, sites):
    """The function of each place, from the PDB in the directory of the image. No name at all: a line on stderr says why."""
    if not sites:
        return {}
    out, reason = "", f"{image} and its PDB have none for these places"
    try:
        done = subprocess.run([str(symbolizer()), f"--obj={image}", "--relative-address", "--output-style=LLVM",
                               "--functions", "--no-inlines"], input="\n".join(f"0x{s:X}" for s in sites) + "\n",
                              text=True, capture_output=True, timeout=60)
        out, reason = done.stdout, (done.stderr.strip().splitlines() or [reason])[0]
    except (OSError, subprocess.SubprocessError) as error:
        reason = str(error)
    blocks = [b.strip().splitlines() for b in out.strip().split("\n\n")]
    names = {s: b[0] for s, b in zip(sites, blocks) if b and b[0] != "??"}
    if not names:
        print(f"access_record.py: no names of functions: {reason}", file=sys.stderr)
    return names


def summary(recording, image=None):
    h = recording.header
    if image and build_of(image) != h.build:
        raise ValueError(f"{image}: not the build of the recording, so its functions are at other places")
    yield (f"{h.entry}: status 0x{h.status:08X}, {h.records} records, {holes(h)}, driver 0x{h.driver:X}, "
           f"image 0x{h.build[0]:X} of 0x{h.build[1]:X} bytes")
    for physical, size, name in recording.ranges:
        yield f"range {name}: 0x{physical:X}, 0x{size:X} bytes"
    for title, mappings in (("mapped before:", recording.older), ("mapping", recording.mappings),
                            ("still mapped at the end:", recording.open)):
        for physical, size in mappings:
            yield f"{title} {recording.place(physical)}, 0x{size:X} bytes"
    counts, places = OrderedDict(), OrderedDict()
    for a in recording.accesses:
        counts[a.kind] = counts.get(a.kind, 0) + 1
        if a.kind not in FREE + ("map-bytes",):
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
    p.add_argument("--image", help="the driver image, for the names of the functions; its PDB is beside it")
    commands.add_parser("list").add_argument("file")
    p = commands.add_parser("compare")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--reads", action="store_true", help="the values of reads count too")
    p.add_argument("--waits", action="store_true", help="the stalls and sleeps outside of a poll count too")
    p = commands.add_parser("check")
    p.add_argument("file")
    p.add_argument("--allow", help="the file with the rules")
    p.add_argument("--none", action="store_true", help="no access at all")
    p.add_argument("--closed", action="store_true", help="and no mapping is left at the end")
    args = parser.parse_args(argv)
    if args.command == "check" and bool(args.allow) == args.none:
        parser.error("check needs --allow or --none")
    try:
        return run(args)
    except (OSError, ValueError) as error:
        print(f"access_record.py: {error}", file=sys.stderr)
        return 2


def run(args):
    if args.command == "compare":
        lines = compare(Recording(args.a), Recording(args.b), args.reads, args.waits)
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
    rules = None if args.none else Rules(Path(args.allow).read_text(encoding="utf-8").splitlines())
    lines = check(recording, rules, args.closed)
    print("\n".join(lines[:50]) if lines else f"{recording.header.entry}: every access is allowed")
    if len(lines) > 50:
        print(f"... {len(lines)} lines")
    return 1 if lines else 0


if __name__ == "__main__":
    sys.exit(main())
