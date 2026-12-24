# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A complete synthetic inventory and the raw records of the same start."""
from dataclasses import replace
import io
import json
from pathlib import Path
import struct
import subprocess
import sys
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import access_record as ar
import inventory_pair as pair
import inventory_report as inv
from test_inventory_report import REFERENCE, change, sample

BARS = [(0x880000000, 256 << 20), (0xfe600000, 2 << 20), (0xfe800000, 512 << 10)]
VA = 0xffffa00012000000
KIND = {name: key for key, name in ar.KINDS.items()}


def resources():
    return (struct.pack("<IIIHHI", 1, 5, 0, 1, 1, 4)
            + b"".join(struct.pack("<BBHQII", 3, 1, 0x80, base, size, 0) for base, size in BARS)
            + struct.pack("<BBHIIQ", 2, 1, 2, 5, 49, 1))


def trace(image, delay=True):
    rows = []

    def add(kind, address, value, width=0):
        rows.append(ar.RECORD.pack(7, KIND[kind], width, 0, 1, len(rows), 0x1000, address, value))

    for base, size in BARS:
        add("range", base, size)
    bar = BARS[-1][0]
    for address, width, value in [(0, 4, 0x15bf1002), (8, 1, 4), (44, 4, 0x381217aa), (36, 4, bar)]:
        add("config-read", address, value, width)
    for offset, result in [(pair.mmMP0_SMN_C2PMSG_33, 1 << 31), (pair.mmRCC_CONFIG_MEMSIZE, 8192)]:
        ptr = VA + offset
        add("map", ptr, bar + offset)
        add("map-bytes", ptr, 4)
        if delay and offset == pair.mmMP0_SMN_C2PMSG_33:
            add("read", ptr, 0, 4)
            add("sleep", 0, (1 << 64) - 10000)
        add("read", ptr, result, 4)
        add("unmap", ptr, 4)

    add("map", VA, bar)
    add("map-bytes", VA, 28)
    for at, (word,) in enumerate(struct.iter_unpack("<I", image.ljust(10240, b"\xaa"))):
        add("write", VA + pair.mmMM_INDEX, 0xffff0000 + at * 4, 4)
        if not at:
            add("write", VA + pair.mmMM_INDEX_HI, 3, 4)
        add("read", VA + pair.mmMM_DATA, word, 4)
    add("unmap", VA, 28)
    return rows


def recording(rows, **changes):
    values = dict(magic=ar.MAGIC, version=ar.VERSION, size=32, count=len(rows), lost=0, maps_lost=0,
                  status=0xc0000240, version_id=0x700d8, stamp=0xfedcbacd,
                  image_size=0x321000, begin=0x100000002, entry=b"start")
    values.update(changes)
    return ar.HEADER.pack(*values.values()) + b"".join(rows)


class PairTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = sample(resources=resources(), harvest=[])
        cls.report = inv.decode(cls.raw)
        cls.expected = json.loads(REFERENCE.read_text(encoding="ascii"))
        cls.rows = trace(cls.report.image)
        cls.data = recording(cls.rows)

    def rejected(self, data, code=inv.DIFFERENT, report=None, version=None):
        with self.assertRaises(inv.ReportError) as error:
            pair.check(report or self.report, data, version or self.report.driver, self.expected)
        self.assertEqual(error.exception.code, code, str(error.exception))

    def test_two_valid_traces_can_share_a_start_time(self):
        for delay, size in [(False, 5139), (True, 5141)]:
            data = recording(trace(self.report.image, delay=delay))
            self.assertEqual(ar.HEADER.unpack_from(data)[10], self.report.attempt)
            self.assertEqual(pair.check(self.report, data, self.report.driver, self.expected), (10, size))

    def test_previous_ranges(self):
        def previous(bars, thread=7, time=0):
            return [ar.RECORD.pack(thread, KIND["range"], 0, 0, 1, time, 0, base, size) for base, size in bars]

        old = previous(BARS)
        moved = BARS[:-1] + [(BARS[2][0] + BARS[2][1], BARS[2][1])]
        for prefix in (old, previous(moved)):
            data = recording(prefix + self.rows)
            self.assertEqual(pair.check(self.report, data, self.report.driver, self.expected),
                             (10, len(prefix) + len(self.rows)))

        # access_record.h limits the saved descriptions to BC250_ACCESS_RANGES.
        extra = previous([(BARS[0][0] + i * BARS[0][1], BARS[0][1]) for i in range(9)])
        self.assertEqual(pair.check(self.report, recording(extra[:8] + self.rows),
                                    self.report.driver, self.expected), (10, len(self.rows) + 8))
        self.rejected(recording(extra + self.rows))

        # Change only at the boundary between the saved and the fresh ranges.
        self.rejected(recording(previous(BARS, thread=8) + self.rows))
        self.rejected(recording(previous(BARS, time=1) + self.rows))

        # No previous description can supply a missing or different range in this start.
        for i in range(3):
            self.rejected(recording(old + self.rows[:i] + self.rows[i+1:]))
        self.rejected(recording(old + self.rows[3:]))
        wrong = self.rows.copy()
        wrong[2] = ar.RECORD.pack(*ar.RECORD.unpack(wrong[2])[:-2], *moved[2])
        self.rejected(recording(old + wrong))
        self.rejected(recording(self.rows[:1] + old + self.rows[1:]))
        self.rejected(recording(old + self.rows, count=len(self.rows)), inv.INVALID)

        for column, value in ((0, 0), (0, 8), (1, KIND["read"]), (2, 4), (3, 1),
                              (5, 1), (7, 0), (8, 0), (7, 1 << 52)):
            with self.subTest(column=column, value=value):
                fields = list(ar.RECORD.unpack(old[0]))
                fields[column] = value
                self.rejected(recording([ar.RECORD.pack(*fields)] + old[1:] + self.rows))

    def test_identity(self):
        for name, value in [("stamp", 1), ("image_size", 0x320000), ("entry", b"add"),
                            ("entry", b"start\0extra"), ("begin", 2), ("status", 0), ("status", 0xc00002ea)]:
            self.rejected(recording(self.rows, **{name: value}))
        self.rejected(self.data, version="1.2.345.6788")
        self.rejected(self.data, report=replace(self.report, status="0xc00002ea"))
        standalone = change(change(self.raw, 32, "Q", self.report.attempt), 79, "B", 0)
        self.rejected(self.data, inv.NO_DATA, inv.decode(standalone))

    def test_lengths_and_loss(self):
        self.rejected(b"", inv.NO_DATA)
        for size in (1, ar.HEADER.size - 1, ar.HEADER.size, len(self.data) - 1):
            self.rejected(self.data[:size], inv.TRUNCATED)
        self.rejected(self.data + b"!", inv.INVALID)
        self.rejected(recording([]), inv.NO_DATA)
        for field in ("lost", "maps_lost"):
            self.rejected(recording(self.rows, **{field: 1}), inv.NO_DATA)
        for field in ("magic", "version", "size", "count"):
            self.rejected(recording(self.rows, **{field: 0xffffffff}), inv.INVALID)
        self.rejected(recording(self.rows[:-1]), inv.NO_DATA)
        self.rejected(recording(self.rows + self.rows[-1:]))

    def test_harvest_evidence(self):
        for entries, error in ((None, inv.NO_DATA), ([(12, 0)], inv.DIFFERENT),
                               ([(271, 1)], inv.DIFFERENT), ([(11, 32)], inv.NO_DATA)):
            report = inv.decode(sample(resources=resources(), harvest=entries))
            self.rejected(recording(trace(report.image)), error, report)
        for binary in (1, 2):
            report = inv.decode(sample(resources=resources(), harvest=[(12, 1)], binary=binary))
            self.assertEqual(pair.check(report, recording(trace(report.image)), report.driver, self.expected)[0], 10)

    def test_deadline(self):
        def stamp(row, time):
            words = list(ar.RECORD.unpack(row))
            words[5] = time
            return ar.RECORD.pack(*words)

        # The last clear sample at two seconds is followed by unmap.
        def delayed(times, mapping=0, elapsed=2_000_000):
            rows = self.rows[:7] + [stamp(row, 9 + mapping) for row in self.rows[7:9]]
            for t in times:
                rows.extend(stamp(row, 9 + t) for row in self.rows[9:11])
            now = 9 + elapsed
            rows.append(stamp(self.rows[9], now))
            rows.extend(stamp(row, now + i) for i, row in enumerate(self.rows[12:]))
            return rows

        for step in (1000, 15625):
            rows = delayed(range(0, 2000000, step))
            self.assertEqual(pair.check(self.report, recording(rows), self.report.driver, self.expected),
                             (10, 5139 + 2 * (2000000 // step)))
        # Mapping consumes part of the wait. The clocks can differ by one tick.
        for mapping, elapsed in [(15625, 2_000_000), (62500, 2_000_000), (0, 1_990_000),
                                 (0, 2_010_000), (2_000_000, 2_000_000)]:
            times = range(mapping, elapsed, 15625)
            rows = delayed(times, mapping, elapsed)
            self.assertEqual(pair.check(self.report, recording(rows), self.report.driver, self.expected),
                             (10, 5139 + 2 * len(times)))
        self.rejected(recording(delayed([0], elapsed=1_970_000)))
        self.rejected(recording(delayed([0, 2_030_000], elapsed=2_060_000)))
        self.rejected(recording(self.rows[:10] + self.rows[12:]))
        late = self.rows[:11] + [stamp(row, 10000000 + i) for i, row in enumerate(self.rows[9:])]
        self.rejected(recording(late))

    def test_resource_flags(self):
        for at, fmt, value in [(61, "B", 0), (21, "B", 0), (41, "B", 4), (22, "H", 0x180),
                               (42, "H", 0x280), (22, "H", 3), (42, "H", 0x8000)]:
            with self.subTest(at=at, value=value):
                report = inv.decode(change(self.raw, inv.HEADER.size + at, fmt, value))
                self.rejected(self.data, report=report)

    def test_raw_order(self):
        # Thread, kind, width, IRQL, time, return address, CPU address and data.
        for index, field, value in [(0, 0, 0), (1, 3, 2), (2, 6, 0x1100), (3, 8, 4), (4, 2, 4),
                                    (5, 7, 0), (6, 8, BARS[-1][0] | 1), (7, 7, 0), (8, 6, 0), (9, 8, 1 << 31),
                                    (10, 8, 0), (11, 8, 0xffffffff), (12, 8, 2), (13, 6, 0x321000),
                                    (14, 8, 8), (15, 8, 256), (16, 5, 1), (17, 0, 42), (18, 8, 4),
                                    (19, 8, 0), (20, 8, 1), (21, 8, 7), (22, 1, KIND["read"]),
                                    (-2, 2, 8), (-1, 7, VA + 4)]:
            with self.subTest(index=index, field=field):
                rows = self.rows.copy()
                fields = list(ar.RECORD.unpack(rows[index]))
                fields[field] = value
                rows[index] = ar.RECORD.pack(*fields)
                self.rejected(recording(rows))
        for index in (0, 10, 13, 19, 20, 21, -2):
            rows = self.rows.copy()
            del rows[index]
            self.rejected(recording(rows))

    def test_matching_bad_ranges(self):
        # A bad assignment must fail even when both files agree about it.
        for i, base, size in [(0, BARS[0][0], 128 << 20), (1, BARS[1][0], 1 << 20),
                              (0, BARS[0][0] + 4096, BARS[0][1]), (1, BARS[1][0] - 4096, BARS[1][1])]:
            with self.subTest(index=i, base=base, size=size):
                memory = bytearray(resources())
                struct.pack_into("<QI", memory, 24 + i * 20, base, size)
                report = inv.decode(sample(resources=bytes(memory), harvest=[]))
                rows = self.rows.copy()
                rows[i] = ar.RECORD.pack(*ar.RECORD.unpack(rows[i])[:-2], base, size)
                self.rejected(recording(rows), report=report)

    def test_data_source(self):
        other = self.report.image[:-1] + bytes([self.report.image[-1] ^ 1])
        self.rejected(recording(trace(other)))
        self.rejected(self.data, report=replace(self.report, memory=4096 << 20))
        self.rejected(self.data, report=replace(self.report, offset=0))
        for at, fmt, value in [(20, "B", 0), (44, "Q", BARS[0][0]), (62, "H", 2),
                               (62, "H", 4), (72, "I", 1)]:
            report = inv.decode(change(self.raw, inv.HEADER.size + at, fmt, value))
            self.rejected(self.data, report=report)

    def test_directory_note(self):
        # The table and its checksum are intact. Only the directory size differs.
        data = bytearray(self.raw)
        image = inv.HEADER.size + len(self.report.resources)
        end = image + len(self.report.image)
        struct.pack_into("<H", data, image + 32, 1)
        struct.pack_into("<H", data, image + 8, sum(data[image + 10:end]) & 65535)
        struct.pack_into("<I", data, len(data) - 4, zlib.crc32(data[:-4]))
        files = {"report": bytes(data), "access": recording(trace(bytes(data[image:end])))}
        real_open = Path.open

        def read(path, *args, **kwargs):
            if str(path) in files:
                return io.BytesIO(files[str(path)])
            return real_open(path, *args, **kwargs)

        expect = ["--expect", str(REFERENCE)]
        for main, args in [(inv.main, ["summary", "report"]), (inv.main, ["check", "report"] + expect),
                           (pair.main, ["report", "access", "--driver", self.report.driver] + expect)]:
            with patch.object(Path, "open", read), patch("sys.stdout", io.StringIO()), \
                    patch("sys.stderr", io.StringIO()) as err:
                self.assertEqual(main(args), 0)
                self.assertEqual(err.getvalue().strip(), "warning - HARV size (bytes) directory=1 table=136")

    def test_isolated_cli(self):
        result = subprocess.run([sys.executable, "-I", "-B", pair.__file__, "--help"],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--driver", result.stdout)
        self.assertIn("before the recorder writes the access file", result.stdout)
        self.assertIn("final return from StartDevice", result.stdout)
        help_text = " ".join(result.stdout.split())
        self.assertIn("Use a fresh capture of one start.", help_text)
        self.assertIn("Reject the capture if it has more than one report or more than one StartDevice recording.", help_text)

    def test_cli(self):
        args = ["report", "access", "--driver", self.report.driver, "--expect", str(REFERENCE)]
        real_open = Path.open
        for trace_bytes, code in ((self.data, 0), (self.data[:-1], 3), (b"", 5)):
            def read(path, *a, **kw):
                if str(path) in ("access", "report"):
                    return io.BytesIO(trace_bytes if str(path) == "access" else self.raw)
                return real_open(path, *a, **kw)
            with patch.object(Path, "open", read), patch("sys.stdout", io.StringIO()) as out, \
                    patch("sys.stderr", io.StringIO()):
                self.assertEqual(pair.main(args), code)
                if not code:
                    self.assertIn("matched=10/10 records=5141", out.getvalue())
                    self.assertIn("files match the planned stop", out.getvalue())
                    self.assertIn("verify the flush and final StartDevice result separately", out.getvalue())
                else:
                    self.assertEqual(out.getvalue(), "")


if __name__ == "__main__":
    unittest.main()
