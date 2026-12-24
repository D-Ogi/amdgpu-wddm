# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of access_record.py. Each rule of the reader has a recording that keeps it and one that breaks it."""
import contextlib
import io
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import access_record as ar  # noqa: E402

KIND = {name: number for number, name in ar.KINDS.items()}
CPU = 0xFFFFA00012340000
BUILD = (0x9A3F0D21, 0x31C000)      # TimeDateStamp and SizeOfImage of the driver
BAR5 = 0xFE800000
AMD = [(0x880000000, 0x10000000), (0xFE600000, 0x200000), (BAR5, 0x80000)]


class File:
    """Builds the bytes of a recording."""

    def __init__(self, entry="start", status=0, lost=0, maps_lost=0, ranges=AMD):
        self.head = (lost, maps_lost, status, entry)
        self.rows, self.now = [], 0
        for start, size in ranges:              # only a start asks Windows for them
            self.add("range", start, size, site=0x1000 if entry == "start" else 0)

    def add(self, kind, address, value, width=0, thread=7, site=0x1000):
        self.now += 3
        self.rows.append(ar.RECORD.pack(thread, KIND[kind], width, 0, 1, self.now, site, address, value))
        return self

    def map(self, physical=BAR5, size=0x80000, cpu=CPU, **more):
        return self.add("map", cpu, physical, **more).add("map-bytes", cpu, size, **more)

    def read(self, offset, value=1, width=4, cpu=CPU, **more):
        return self.add("read", cpu + offset, value, width, **more)

    def write(self, offset, value=1, width=4, cpu=CPU, **more):
        return self.add("write", cpu + offset, value, width, **more)

    def bytes(self):
        lost, maps_lost, status, entry = self.head
        head = ar.HEADER.pack(ar.MAGIC, ar.VERSION, ar.RECORD.size, len(self.rows), lost, maps_lost, status, 0x70D8,
                              *BUILD, 0x01DC000000000000, entry.encode())
        return head + b"".join(self.rows)


class Case(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.count = 0

    def load(self, content):
        self.count += 1
        path = Path(self.directory.name) / f"{self.count}.bin"
        path.write_bytes(content.bytes() if isinstance(content, File) else content)
        return ar.Recording(path)

    def path(self, content):
        self.load(content)
        return str(Path(self.directory.name) / f"{self.count}.bin")

    def rules(self, *lines):
        return ar.Rules(lines)


class Format(Case):
    def test_the_layout_is_the_one_of_the_driver(self):
        header = (Path(__file__).resolve().parents[2] / "driver/kmd/access_record.h").read_text(encoding="utf-8")
        self.assertEqual(int(re.search(r"BC250_ACCESS_MAGIC (0x[0-9A-F]+)u", header)[1], 16), ar.MAGIC)
        self.assertEqual(int(re.search(r"BC250_ACCESS_VERSION (\d+)u", header)[1]), ar.VERSION)
        kinds = dict(re.findall(r"#define BC250_ACCESS_([A-Z_]+) (\d+)u\s+/\*", header))
        named = {k.lower().replace("_", "-"): int(v) for k, v in kinds.items()}
        for other in ("magic", "version", "capacity", "maps", "ranges"):
            named.pop(other, None)
        self.assertEqual(named, {name: number for number, name in ar.KINDS.items()})
        self.assertEqual((ar.RECORD.size, ar.HEADER.size), (32, 72))

    def test_a_damaged_file_is_refused(self):
        good = File().map().read(0).bytes()
        self.load(good)
        for bad in (good[:-1], good + b"\0", good[:20], b"XXXX" + good[4:], good[:4] + struct.pack("<I", 9) + good[8:]):
            with self.assertRaises(ValueError):
                self.load(bad)

    def test_a_mapping_and_its_length_belong_together(self):
        for bad in (File().add("map", CPU, BAR5), File().add("map-bytes", CPU, 4), File().map().add("map-bytes", CPU, 4),
                    File().add("map", CPU, BAR5).add("map-bytes", CPU, 4, thread=8),
                    File().add("map", 0, BAR5).add("map-bytes", CPU, 4)):
            with self.assertRaises(ValueError):
                self.load(bad)
        self.load(File(lost=1).add("map", CPU, BAR5))       # the buffer was full between the two

    def test_an_unknown_kind_is_refused(self):
        for kind, lost in ((99, 0), (99, 1), (0, 0)):
            content = File(lost=lost)
            content.rows.append(ar.RECORD.pack(1, kind, 4, 0, 0, 0, 0, 0, 0))
            with self.assertRaises(ValueError):
                self.load(content)

    def test_a_record_that_the_driver_did_not_fill_is_left_out_and_counts_as_lost(self):
        content = File(lost=1).map().read(4)
        content.rows.append(bytes(ar.RECORD.size))
        r = self.load(content.read(8))
        self.assertEqual([a.place for a in r.accesses if a.kind == "read"], ["BAR5+0x4", "BAR5+0x8"])
        self.assertTrue(ar.check(r, self.rules("map BAR5+0x0-BAR5+0x7FFFF", "read BAR5+0x0-BAR5+0xFF")))


class Places(Case):
    def test_an_address_becomes_a_range_and_an_offset(self):
        r = self.load(File().map().read(0x1234 * 4, 5).map(0x880001000, 0x1000, CPU + 0x100000)
                      .write(0x10, 6, cpu=CPU + 0x100000).add("physical-copy", 0x9FC00000, 16))
        self.assertEqual([a.place for a in r.accesses if a.kind in ("read", "write", "physical-copy")],
                         ["BAR5+0x48D0", "BAR0+0x1010", "0x9FC00000"])

    def test_another_number_of_ranges_gets_neutral_names(self):
        r = self.load(File(ranges=AMD[1:]).map().read(4))
        self.assertEqual(r.accesses[-1].place, "RANGE1+0x4")

    def test_an_address_outside_of_every_mapping_is_marked(self):
        after = File().map().add("unmap", CPU, 0x80000).read(4)
        for content in (File().read(4), File().map().read(0x80000), after):
            self.assertTrue(self.load(content).accesses[-1].place.startswith("?"))

    def test_a_cpu_address_can_come_back_for_another_mapping(self):
        r = self.load(File().map().read(4).add("unmap", CPU, 0x80000).map(0xFE600000, 0x1000).read(4))
        self.assertEqual([a.place for a in r.accesses if a.kind == "read"], ["BAR5+0x4", "BAR2+0x4"])

    def test_a_range_counts_one_time(self):
        # The driver can ask Windows for its resources more than one time in one entry.
        r = self.load(File(ranges=AMD + AMD).map().read(4))
        self.assertEqual((r.accesses[-1].place, r.ranges), ("BAR5+0x4", self.load(File()).ranges))

    def test_a_stop_has_the_ranges_of_the_last_start(self):
        stop = self.load(File("stop").map(site=0).read(4))
        self.assertEqual([(a.kind, a.place) for a in stop.accesses], [("read", "BAR5+0x4")])
        self.assertEqual(stop.ranges, self.load(File()).ranges)
        self.assertEqual(ar.check(stop, self.rules("read BAR5+0x4-BAR5+0x7")), [])

    def test_the_ranges_that_windows_gives_take_the_place_of_the_older_ones(self):
        start = File(ranges=[])
        for site, move in ((0, 0), (0x1000, 0x100000)):
            for physical, size in AMD:
                start.add("range", physical + move, size, site=site)
        r = self.load(start.map(BAR5 + 0x100000).read(4))
        self.assertEqual((r.accesses[-1].place, len(r.ranges)), ("BAR5+0x4", 3))
        self.assertEqual(sum(a.kind == "range" for a in r.accesses), 3)

    def test_the_type_the_bus_the_slot_and_the_offset_of_bus_data_are_apart(self):
        r = self.load(File().add("bus-data", 0x0D0000, 1, 1).add("bus-data", 1 << 32 | 0x900000, 28)
                      .add("bus-data", 1 << 32 | 0x90, 28).add("bus-data", 4 << 48 | 0xFFFF << 32 | 2 << 16 | 0x10, 1, 4))
        self.assertEqual([a.place for a in r.accesses if a.kind == "bus-data"],
                         ["0:0:0xD+0x0", "0:1:0x90+0x0", "0:1:0x0+0x90", "4:65535:0x2+0x10"])

    def test_the_configuration_space_and_the_rom_differ(self):
        r = self.load(File().add("config-read", 0x10, 5, 4).add("config-read", 1 << 32 | 0x10, 64))
        self.assertEqual([a.place for a in r.accesses if a.kind == "config-read"], ["0x10", "1:0x10"])


class Compare(Case):
    def same(self, a, b, **more):
        return ar.compare(self.load(a), self.load(b), **more)

    def base(self, cpu=CPU, thread=7):
        f = File().map(cpu=cpu, thread=thread)
        return f.read(0x10, 0, cpu=cpu, thread=thread).write(0x20, 3, cpu=cpu, thread=thread)

    def test_another_cpu_address_another_thread_and_another_time_are_equal(self):
        other = self.base(CPU + 0x5000000, 99)
        self.assertEqual(self.same(self.base(), other), [])

    def test_a_changed_write_is_a_difference(self):
        self.assertTrue(self.same(self.base().write(0x24, 1), self.base().write(0x24, 2)))
        self.assertTrue(self.same(self.base().write(0x24, 1), self.base().write(0x28, 1)))
        self.assertTrue(self.same(self.base().write(0x24, 1), self.base().write(0x24, 1, width=8)))
        self.assertTrue(self.same(self.base().write(0x24, 1), self.base()))
        self.assertTrue(self.same(self.base().write(1, 1).write(2, 2), self.base().write(2, 2).write(1, 1)))

    def test_a_read_that_is_missing_or_moved_is_a_difference(self):
        self.assertTrue(self.same(self.base().read(0x30), self.base()))
        self.assertTrue(self.same(self.base().read(0x30).write(4), self.base().write(4).read(0x30)))

    def test_the_length_of_a_poll_does_not_count(self):
        long = self.base().read(0x30, 0).add("stall", 0, 10).read(0x30, 0).add("sleep", 0, 5).read(0x30, 1)
        short = self.base().read(0x30, 1)
        self.assertEqual(self.same(long, short), [])
        self.assertEqual(self.same(long, short, reads=True), [])
        self.assertTrue(self.same(long, self.base().read(0x30, 0), reads=True))

    def test_a_wait_outside_of_a_poll_counts_only_on_request(self):
        stall, sleep = lambda n: self.base().add("stall", 0, n), lambda n: self.base().add("sleep", 0, n)
        for a, b in ((stall(10), self.base()), (self.base(), stall(10)), (stall(10), stall(99999)), (sleep(10), stall(10)),
                     (stall(10).write(4), self.base().write(4).add("stall", 0, 10)), (stall(10).add("stall", 0, 10), stall(10))):
            self.assertEqual(self.same(a, b), [])
            self.assertTrue(self.same(a, b, waits=True))
            self.assertEqual(self.same(a, a, waits=True), [])
        loose = self.base().add("stall", 0, 5, thread=0)            # an interrupt: only its places count
        self.assertEqual(self.same(loose, self.base(), waits=True), [])

    def test_the_waits_of_a_poll_never_count(self):
        def poll(rounds, wait=10):
            f = self.base()
            for _ in range(rounds):
                f.read(0x30, 0).add("stall", 0, wait).add("sleep", 0, 5)
            return f.read(0x30, 1).write(0x34, 1)
        for other in (poll(1), poll(7), poll(3, 99), poll(0)):
            self.assertEqual(self.same(poll(3), other, waits=True), [])
            self.assertEqual(self.same(poll(3), other, waits=True, reads=True), [])
        after = poll(3).add("stall", 0, 10)                         # one after the poll is not a part of it
        self.assertTrue(self.same(poll(3), after, waits=True))
        self.assertTrue(self.same(self.base().read(0x30).add("stall", 0, 9).read(0x38), self.base().read(0x30).read(0x38), waits=True))

    def test_the_value_of_a_read_counts_only_on_request(self):
        a, b = self.base().read(0x30, 1), self.base().read(0x30, 2)
        self.assertEqual(self.same(a, b), [])
        self.assertTrue(self.same(a, b, reads=True))

    def test_the_interleaving_of_two_threads_does_not_count_but_their_work_does(self):
        def two(order, last=9):
            f = File().map()
            for t in order:
                f.read(0x40 + 4 * t, 0, thread=t)
                f.write(0x80 + 4 * t, last if t == 2 else 1, thread=t)
            return f
        self.assertEqual(self.same(two([1, 2, 1, 2]), two([1, 1, 2, 2])), [])
        self.assertTrue(self.same(two([1, 2, 1, 2]), two([1, 2, 1, 2], last=8)))
        self.assertTrue(self.same(two([1, 2]), two([1, 1])))
        self.assertEqual(self.same(two([1, 2]), two([2, 1])), [])          # the other thread was the first one
        self.assertTrue(self.same(two([1, 2]), two([2, 1], last=8)))
        self.assertTrue(self.same(two([1, 2]), two([1])))
        self.assertTrue(self.same(two([1]), two([1, 2])))

    def test_of_an_interrupt_only_the_set_of_places_counts(self):
        def start(*extra):
            f = self.base()
            for offset, value in extra:
                f.write(offset, value, thread=0)
            return f.write(0x24, 1)
        self.assertEqual(self.same(start(), self.base().write(0x24, 1)), [])
        self.assertEqual(self.same(start((0x60, 1), (0x64, 2)), start((0x64, 9), (0x60, 1), (0x60, 2))), [])
        for other in (start(), start((0x60, 1)), start((0x60, 1), (0x68, 2))):
            self.assertTrue(self.same(start((0x60, 1), (0x64, 2)), other))
            self.assertTrue(self.same(other, start((0x60, 1), (0x64, 2))))

    def test_a_mapping_from_before_the_recording_counts_in_any_order(self):
        def stop(*older):
            f = File("stop")
            for number, start in enumerate(older):
                f.map(start, 0x1000, CPU + number * 0x100000, site=0)
            return f.read(4)
        self.assertEqual(self.same(stop(BAR5, 0xFE600000).add("unmap", CPU, 4), stop(BAR5, 0xFE600000).add("unmap", CPU, 4)), [])
        self.assertEqual(self.same(stop(BAR5), stop(BAR5)), [])
        self.assertTrue(self.same(stop(BAR5), stop(BAR5, 0xFE600000)))
        self.assertTrue(self.same(stop(BAR5), stop(BAR5, BAR5)))
        swapped = File("stop").map(0xFE600000, 0x1000, CPU + 0x100000, site=0).map(BAR5, 0x1000, CPU, site=0).read(4)
        self.assertEqual(self.same(stop(BAR5, 0xFE600000), swapped), [])

    def test_a_refused_call_and_its_status_count(self):
        def refused(*status):
            f = File().map(cpu=0)
            for value in status:
                f.add("failed", 0, value)
            return f.write(0x10, 1)
        self.assertEqual(self.same(refused(0xC000009A), refused(0xC000009A)), [])
        self.assertTrue(self.same(refused(0xC000009A), refused()))
        self.assertTrue(self.same(refused(0xC000009A), refused(0xC000000D)))

    def test_a_lost_record_and_another_status_are_differences(self):
        full, lost = File().map().read(0), File(lost=1).map().read(0)
        self.assertTrue(self.same(full, lost))
        self.assertTrue(self.same(File(), File(status=0xC00000BB)))
        self.assertTrue(self.same(File(), File(entry="stop")))


class Check(Case):
    def test_no_access_at_all(self):
        self.assertEqual(ar.check(self.load(File("add", 0xC00000BB, ranges=[])), None), [])
        self.assertEqual(ar.check(self.load(File().add("stall", 0, 10)), None), [])
        for content in (File().map(), File().add("config-read", 0, 1, 4), File().add("port-read", 0x72, 1, 1),
                        File().add("bus-data", 0xD, 1, 1), File().add("physical-copy", 0x1000, 8), File(lost=1),
                        File(maps_lost=1)):
            self.assertTrue(ar.check(self.load(content), None))
        self.assertIn("1 mappings without a place", ar.check(self.load(File(maps_lost=1)), None)[0])

    def test_a_rule_can_name_each_place_that_a_recording_prints(self):
        content = (File().map(size=0x40).read(4, width=1).add("physical-copy", 0x9FC00000, 1).add("port-read", 0x72, 1, 1)
                   .add("config-read", 0x10, 5, 1).add("config-read", 1 << 32 | 0x10, 5, 1)
                   .add("bus-data", 1 << 32 | 0x100000, 1, 1).add("bus-data", 1 << 32 | 0x10, 1, 1).add("bus-data", 0x10, 1, 1))
        found = [a for a in self.load(content).accesses if a.kind in ar.RULED and a.kind != "map"]
        self.assertEqual(len(found), 8)
        for a in found:
            for b in found:
                self.assertEqual(self.rules(f"{a.kind} {b.place}").allow(a), a is b, (a.place, b.place))
        self.assertTrue(self.rules("bus-data 0x0:1:16+0x0-0:0x1:0x10+3").allow(found[5]))   # the form of a number is free
        self.assertFalse(self.rules("bus-data 0:1:0x10:0x0").allow(found[5]))
        self.assertFalse(self.rules("read BAR5:0x4").allow(found[0]))

    def test_only_what_the_list_allows(self):
        rules = self.rules("# the list", "map BAR5+0x0-BAR5+0x7FFFF", "read BAR5+0x100-BAR5+0x1FF",
                           "read BAR5+0x300-BAR5+0x303  # one register", "config-read 0x0-0x3F", "")
        good = File().map().read(0x100).read(0x1FC).read(0x300).add("config-read", 0x3C, 1, 4).add("stall", 0, 1)
        self.assertEqual(ar.check(self.load(good), rules), [])
        for bad in (File().map().write(0x100), File().map().read(0xFC), File().map().read(0x1FC, width=8),
                    File().map().read(0x200), File().map().read(0x304), File().map(0xFE600000, 0x1000),
                    File().map().add("config-write", 0x3C, 1, 4), File().map().add("config-read", 1 << 32, 1, 4),
                    File().map().add("config-read", 0x40, 1, 4), File().read(0x100), File(lost=2)):
            self.assertTrue(ar.check(self.load(bad), rules), bad.rows[-1])

    def test_each_byte_of_an_access_needs_its_rule(self):
        rules = self.rules("config-read 0x8", "config-read 0x2C-0x2F", "map BAR5+0x58184-BAR5+0x58187",
                           "read BAR5+0x58184-BAR5+0x58187", "physical-copy 0x9FC00000-0x9FC0000F")

        def register(size=4, start=0x58184):
            return File().map(BAR5 + start, size)
        for good in (File().add("config-read", 0x8, 4, 1).add("config-read", 0x2C, 1, 4), register().read(0),
                     File().add("physical-copy", 0x9FC00000, 16), register(0)):
            self.assertEqual(ar.check(self.load(good), rules), [], good.rows[-1])
        for bad in (File().add("config-read", 0x8, 4, 4), File().add("config-read", 0x2C, 64),
                    File().add("config-read", 0x2C, 1, 8), register(0x1000), register(4, 0x58188), register(5),
                    register(4, 0x58180), register().read(0, width=8), File().add("physical-copy", 0x9FC00000, 17)):
            self.assertTrue(ar.check(self.load(bad), rules), bad.rows[-1])

    def test_a_mapping_that_failed_needs_its_rule_too(self):
        rules = self.rules("map BAR5+0x100-BAR5+0x103")
        self.assertEqual(ar.check(self.load(File().map(BAR5 + 0x100, 4, cpu=0)), rules), [])
        for start, size in ((0x104, 4), (0x100, 8)):
            self.assertTrue(ar.check(self.load(File().map(BAR5 + start, size, cpu=0)), rules))

    def test_a_call_that_dxgkrnl_refused_never_passes(self):
        rules = self.rules("map BAR5+0x100-BAR5+0x103", "read BAR5+0x0-BAR5+0x7FFFF")
        self.assertEqual(ar.check(self.load(File().map(BAR5 + 0x100, 4).add("unmap", CPU, 4)), rules), [])
        for content in (File().map(BAR5 + 0x100, 4, cpu=0).add("failed", 0, 0xC000009A),
                        File().map(BAR5 + 0x100, 4).add("unmap", CPU, 4).add("failed", 0, 0xC000000D)):
            self.assertEqual(len(ar.check(self.load(content), rules)), 1)
            self.assertTrue(ar.check(self.load(content), None))

    def test_a_mapping_stays_when_its_unmap_failed(self):
        def ended(*rows):
            f = File().map(BAR5 + 0x100, 4)
            for kind, address, value, thread in rows:
                f.add(kind, address, value, thread=thread)
            return self.load(f).open
        unmap, failed = ("unmap", CPU, 4, 7), ("failed", 0, 0xC000000D, 7)
        self.assertEqual(ended(unmap), [])
        self.assertEqual(ended(unmap, failed), [(BAR5 + 0x100, 4)])
        self.assertEqual(ended(unmap, ("read", 0x1000, 0, 8), failed), [(BAR5 + 0x100, 4)])     # another thread between them
        self.assertEqual(ended(unmap, ("failed", 0, 0xC000000D, 8)), [])                        # not its call
        self.assertEqual(ended(unmap, failed, unmap), [])

    def test_a_mapping_from_before_the_recording_is_no_access(self):
        old = self.load(File("stop").map(site=0).read(0x100).add("unmap", CPU, 0x80000))
        self.assertEqual((old.older, old.mappings, old.open), ([(BAR5, 0x80000)], [], []))
        self.assertEqual([a.kind for a in old.accesses], ["read", "unmap"])
        self.assertEqual(ar.check(old, self.rules("read BAR5+0x100-BAR5+0x103"), closed=True), [])
        self.assertEqual(ar.check(self.load(File("add", ranges=[]).map(site=0)), None), [])
        self.assertTrue(ar.check(self.load(File("add", ranges=[]).map(site=0)), None, closed=True))

    def test_a_mapping_that_stays_is_found_on_request(self):
        rules = self.rules("map BAR5+0x0-BAR5+0x7FFFF")
        stays, gone = self.load(File().map()), self.load(File().map().add("unmap", CPU, 0x80000))
        self.assertEqual((stays.open, gone.open), ([(BAR5, 0x80000)], []))
        self.assertEqual(ar.check(stays, rules), [])
        self.assertTrue(ar.check(stays, rules, closed=True))
        self.assertEqual(ar.check(gone, rules, closed=True), [])

    def test_a_wrong_rule_is_refused(self):
        for line in ("read", "peek 0x10", "stall 0", "unmap BAR5+0x0", "map-bytes BAR5+0x0", "range 0x0",
                     "read BAR5+0x20-BAR5+0x10", "read BAR5+0x0-BAR0+0x10", "read zero", "read BAR5+", "read ?0x10",
                     "bus-data 0:0:0xD+0x0-0:1:0xD+0x3", "bus-data 0::0xD+0x0", "config-read 1:0x10-0x13"):
            with self.assertRaisesRegex(ValueError, "^rule 2: " + re.escape(line) + "$", msg=line):
                self.rules("read 0x0", line)


class CommandLine(Case):
    def test_exit_codes(self):
        a, b = self.path(File().map().write(4, 1)), self.path(File().map().write(4, 2))
        empty = self.path(File("add", ranges=[]))
        rules = Path(self.directory.name) / "list.txt"
        rules.write_text("map BAR5+0x0-BAR5+0x7FFFF\nwrite BAR5+0x4-BAR5+0x7\n", encoding="utf-8")
        self.assertEqual(ar.main(["compare", a, a]), 0)
        self.assertEqual(ar.main(["compare", a, b]), 1)
        waits = self.path(File().map().write(4, 1).add("stall", 0, 10))
        self.assertEqual((ar.main(["compare", a, waits]), ar.main(["compare", a, waits, "--waits"])), (0, 1))
        self.assertEqual(ar.main(["check", empty, "--none"]), 0)
        self.assertEqual(ar.main(["check", a, "--none"]), 1)
        self.assertEqual(ar.main(["check", a, "--allow", str(rules)]), 0)
        self.assertEqual(ar.main(["check", a, "--allow", str(rules), "--closed"]), 1)
        self.assertEqual(ar.main(["check", empty, "--none", "--closed"]), 0)
        self.assertEqual(ar.main(["summary", a]), 0)
        self.assertEqual(ar.main(["list", a]), 0)

    def test_a_file_that_cannot_be_read_ends_with_one_line(self):
        good = self.path(File().map().write(4, 1))
        damaged, rules = Path(self.directory.name) / "damaged.bin", Path(self.directory.name) / "wrong.txt"
        damaged.write_bytes(Path(good).read_bytes()[:-1])
        rules.write_text("peek 0x10\n", encoding="utf-8")
        for words, reason in ((["summary", str(damaged)], "damaged.bin"), (["list", str(damaged)], "damaged.bin"),
                              (["compare", good, str(damaged)], "damaged.bin"), (["check", str(damaged), "--none"], "damaged.bin"),
                              (["summary", good + ".missing"], "missing"), (["check", good, "--allow", str(rules)], "peek 0x10"),
                              (["check", good, "--allow", str(rules) + ".missing"], "missing")):
            out, error = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(error):
                self.assertEqual(ar.main(words), 2, words)
            self.assertEqual((out.getvalue(), error.getvalue().count("\n")), ("", 1), words)
            self.assertIn(reason, error.getvalue())


class Names(Case):
    """The functions that `summary --image` prints. The tool is a stand-in: its path and its answer count here."""

    def image(self, stamp=BUILD[0], size=BUILD[1], cut=0x100):
        """The begin of a driver file."""
        data = bytearray(0x100)
        data[:2], data[0x80:0x84] = b"MZ", b"PE\0\0"
        struct.pack_into("<I", data, 0x3C, 0x80)
        struct.pack_into("<I", data, 0x88, stamp)
        struct.pack_into("<I", data, 0xD0, size)
        path = Path(self.directory.name) / "built.sys"
        path.write_bytes(data[:cut])
        return str(path)

    def ask(self, answer, call=lambda: ar.functions("driver.sys", [0x1000, 0x2000]), root="", image="driver.sys"):
        """What `call` returns and prints, stderr, and the path of the tool that it started."""
        out, error, tools = io.StringIO(), io.StringIO(), []

        def run(command, **more):
            tools.append(command[0])
            self.assertEqual((command[1], more["input"]), (f"--obj={image}", "0x1000\n0x2000\n"))
            if isinstance(answer, Exception):
                raise answer
            return subprocess.CompletedProcess(command, 0, *(answer if isinstance(answer, tuple) else (answer, "")))

        with mock.patch.dict(os.environ, {"BC250_ROOT": str(root)}), mock.patch.object(ar.subprocess, "run", run), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(error):
            result = call()
        return result, out.getvalue(), error.getvalue(), tools

    def test_the_newest_tool_of_the_workspace_and_then_the_path(self):
        root = Path(self.directory.name) / "workspace"
        self.assertEqual(self.ask("", root=root)[3], ["llvm-symbolizer"])
        for name in ("llvm-9.0.1-win64", "llvm-23.1.10-win64", "llvm-23.1.4-win64", "llvm-mingw-20261020-ucrt-x86_64"):
            tool = root / "toolchain" / name / "bin" / "llvm-symbolizer.exe"
            tool.parent.mkdir(parents=True)
            tool.touch()
        newest = [str(root / "toolchain" / "llvm-23.1.10-win64" / "bin" / "llvm-symbolizer.exe")]
        self.assertEqual(self.ask("", root=root)[3], newest)
        for tree in ("repository", "scratch/job/wt"):       # no BC250_ROOT: the workspace is above the file, near or far
            with mock.patch.object(ar, "__file__", str(root / tree / "tools" / "trace" / "access_record.py")):
                self.assertEqual(self.ask("")[3], [str(Path(newest[0]).resolve())], tree)

    def test_a_place_without_a_name(self):
        names, _, error, _ = self.ask("Bc250StartDevice\npnp.c:10:0\n\n??\n??:0:0\n\n")
        self.assertEqual((names, error), ({0x1000: "Bc250StartDevice"}, ""))
        self.assertEqual(self.ask("", lambda: ar.functions("driver.sys", [])), ({}, "", "", []))     # nothing to ask

    def test_no_names_at_all_is_one_line_on_stderr(self):
        nothing = "driver.sys and its PDB have none"
        for answer, reason in ((FileNotFoundError(2, "not found"), "not found"), ("", nothing),
                               (subprocess.TimeoutExpired("llvm-symbolizer", 60), "timed out"),
                               ("??\n??:0:0\n\n??\n??:0:0\n\n", nothing), (("", "no PDB\nno PDB\n"), "no PDB")):
            names, _, error, _ = self.ask(answer)
            self.assertEqual((names, error.count("\n")), ({}, 1), answer)
            self.assertIn("no names of functions: ", error)
            self.assertIn(reason, error)

    def test_summary_prints_the_names(self):
        path, image = self.path(File().map().read(4, site=0x1000).write(8, site=0x2000)), self.image()
        code, out, _, _ = self.ask("Bc250StartDevice\npnp.c:10:0\n\n??\n??:0:0\n\n",
                                   lambda: ar.main(["summary", path, "--image", image]), image=image)
        self.assertEqual(code, 0)
        self.assertIn("driver 0x70D8, image 0x9A3F0D21 of 0x31C000 bytes\n", out)
        self.assertRegex(out, r"read32 BAR5\+0x4 .* from Bc250StartDevice\n")
        self.assertRegex(out, r"write32 BAR5\+0x8 .* from \+0x2000\n")

    def test_the_names_of_another_build_are_refused(self):
        path = self.path(File().map().read(4))
        for wrong, reason in (({"stamp": BUILD[0] + 1}, "not the build of the recording"),
                              ({"size": BUILD[1] + 0x1000}, "not the build of the recording"),
                              ({"cut": 0xD3}, "no driver image"), ({"cut": 0x20}, "no driver image"), ({"cut": 0}, "no driver image")):
            image = self.image(**wrong)
            code, out, error, tools = self.ask("", lambda: ar.main(["summary", path, "--image", image]))
            self.assertEqual((code, out, error.count("\n"), tools), (2, "", 1, []), wrong)
            self.assertIn(reason, error)


if __name__ == "__main__":
    unittest.main()
