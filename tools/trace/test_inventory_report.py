# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reader tests. The host runner also supplies the file from the C packer."""

import io
import json
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import inventory_report as inv

REFERENCE = HERE / "phoenix_h1.json"
PACKED = None


def seal(data):
    return bytes(data[:-4]) + struct.pack("<I", zlib.crc32(data[:-4]))


def sample(vcn=True, version=4, width=8, extra=False, binary=1, vcn_instance=0, resources=None,
           harvest=None, secondary=False):
    """Build the same example independently of the C serializer."""
    pack = struct.pack
    if resources is None:
        resources = (pack("<IIIHHI", 1, 5, 0, 1, 1, 2) + pack("<BBHQII", 3, 1, 0, 0x1000000, 65536, 0)
                     + pack("<BBHIIQ", 2, 1, 2, 5, 49, 0x8000000000000001))
    ref = json.loads(REFERENCE.read_text(encoding="ascii"))
    rows = ref["required"] + (ref["optional"] if vcn else [])
    if vcn:
        rows[-1][2] = vcn_instance
    if extra:
        rows.append([0, 11, 1, "1.2.3", "harvested", 0])
    records, index = b"", b""
    start = 64 if binary == 2 else 60
    for i, (die, hw, instance, text, state, count) in enumerate(rows):
        ma, mi, rev = map(int, text.split("."))
        word = (ma << 24) | (mi << 16) | (rev << 8) | (0x21 if version >= 3 else 0)
        index += pack("<IHHBBBB", word, hw, start + 84 + len(records), die, instance,
                      count, 1 if state == "present" else 2)
        records += pack("<H6B", hw, instance, count, ma, mi, rev | (192 if hw == 12 else 0), 33)
        records += bytes(range(i + 1, i + 1 + count * width))
    ip = pack("<IHHIHHH60xHHH", 0x53445049, version, 84 + len(records), 0, 1, 0,
              start + 80, int(width == 8), 0, len(rows)) + records
    disabled = bytes()
    if harvest is not None:
        disabled = pack("<II", 0x56524148, 1)
        disabled += b"".join(pack("<HBB", hw, instance, 0) for hw, instance in harvest).ljust(128, b"\0")
    gc = pack("<IHHI", 0x4347, 1, 0, 12) if secondary else b""
    video = pack("<IHHI", 0x004e4356, 1, 0, 12) if secondary else b""
    directory = tables = b""
    for table in (ip, gc, disabled, video):
        directory += pack("<4H", start + len(tables) if table else 0, sum(table) & 65535, len(table), 0)
        tables += table
    tail = pack("<H", start + len(tables)) + (pack("<HH", 6, 0) if binary == 2 else b"")
    tail += directory + bytes(16) + tables
    image = pack("<IHHH", 0x28211407, binary, 0, sum(tail) & 65535) + tail
    header = pack("<4sHH4I4Q4HI4H4B2I", b"NAGI", 1, 88, 96 + len(resources + image + index),
                  len(resources), len(image), len(rows), 0x100000002, 0x0102030405060708,
                  0x200000000, 0x1ffff0000, 1, 2, 345, 6789, 0xc0000240, 0x1002, 0x15bf,
                  0x17aa, 0x3812, 4, version, width, 1, 0xfedcbacd, 0x321000)
    return seal(header + resources + image + index + b"DONE....")


def change(data, at, fmt, value):
    out = bytearray(data)
    struct.pack_into("<" + fmt, out, at, value)
    return seal(out)


class InventoryTest(unittest.TestCase):
    def setUp(self):
        self.data = sample()
        self.ref = json.loads(REFERENCE.read_text(encoding="ascii"))

    def error(self, code, function, *args):
        with self.assertRaises(inv.ReportError) as caught:
            function(*args)
        self.assertEqual(code, caught.exception.code)

    def test_harvest_index_agreement(self):
        for binary in (1, 2):
            for entries, error in (([(11, 0)], inv.DIFFERENT), ([(271, 1)], inv.DIFFERENT),
                                   ([(11, 32)], inv.NO_DATA)):
                with self.subTest(binary=binary, entries=entries):
                    report = inv.decode(sample(binary=binary, harvest=entries))
                    self.error(error, inv.compare, report, self.ref)
            valid = inv.decode(sample(binary=binary, harvest=[(11, 1)], extra=True))
            self.assertEqual(inv.compare(valid, self.ref), 10)

    def test_exact_capture(self):
        if PACKED is not None:
            self.assertEqual(self.data, PACKED.read_bytes())
        report = inv.decode(self.data)
        self.assertEqual((report.attempt, report.time, report.driver),
                         (0x100000002, 0x0102030405060708, "1.2.345.6789"))
        self.assertEqual((report.recorded, report.stamp, report.driver_bytes), (True, 0xfedcbacd, 0x321000))
        self.assertEqual((report.memory, report.offset), (0x200000000, 0x1ffff0000))
        self.assertEqual(report.resources, self.data[88:148])
        self.assertEqual(len(report.interrupts), 1)
        self.assertEqual(report.image, self.data[148:676])
        self.assertEqual(report.blocks[0, 12, 0], (0x04000221, "present", 2, 504))
        self.assertEqual(len(self.ref["required"]), 9)
        self.assertEqual(inv.compare(report, self.ref), 10)

    def test_versions_and_optional_block(self):
        for version, width in ((2, 4), (3, 4), (4, 4), (4, 8)):
            for binary in (1, 2):
                report = inv.decode(sample(False, version, width, True, binary))
                self.assertEqual(inv.compare(report, self.ref), 9)
                self.assertEqual(report.blocks[0, 11, 1][1], "harvested")
                self.assertEqual(report.blocks[0, 11, 0][0] & 255, 33 if version >= 3 else 0)

    def test_each_cut_and_bit_change(self):
        self.error(inv.NO_DATA, inv.decode, b"")
        for i in range(1, len(self.data)):
            self.error(inv.TRUNCATED, inv.decode, self.data[:i])
        for i in range(len(self.data)):
            changed = bytearray(self.data)
            changed[i] ^= 1
            with self.assertRaises(inv.ReportError, msg=f"byte {i}"):
                inv.decode(changed)
        self.error(inv.INVALID, inv.decode, self.data + b"!")
        self.error(inv.CHECKSUM, inv.decode, self.data[:-1] + b"\x00")

    def test_table_directory(self):
        data = sample(binary=2, harvest=[])
        at = 148
        size, = struct.unpack_from("<I", data, 16)

        def alter(offset, value):
            result = bytearray(data)
            struct.pack_into("<H", result, at + offset, value)
            struct.pack_into("<H", result, at + 8, sum(result[at + 10:at + size]) & 65535)
            return seal(result)

        for offset, value in [(12, 7), (12, 65535), (24, size - 1), (40, size - 1),
                              (24, 64), (40, size - 136), (32, 63)]:
            with self.subTest(offset=offset, value=value):
                self.error(inv.INVALID, inv.decode, alter(offset, value))

    def test_table_sizes(self):
        for binary in (1, 2):
            data = sample(binary=binary, harvest=[], secondary=True)
            self.assertEqual(inv.compare(inv.decode(data), self.ref), 10)
            first = 12 if binary == 1 else 16
            at = 148
            length, = struct.unpack_from("<I", data, 16)

            def with_size(slot, size):
                out = bytearray(data)
                struct.pack_into("<H", out, at + first + slot * 8 + 4, size)
                struct.pack_into("<H", out, at + 8, sum(out[at + 10:at + length]) & 65535)
                return seal(out)

            for slot, name in enumerate(("IP", "GC", "HARV", "VCN_INFO")):
                actual, = struct.unpack_from("<H", data, at + first + slot * 8 + 4)
                for declared in (0, 1, actual, 65535):
                    with self.subTest(binary=binary, name=name, declared=declared):
                        report = inv.decode(with_size(slot, declared))
                        self.assertEqual(inv.compare(report, self.ref), 10)
                        expected = () if declared in (0, actual) else (
                            f"warning - {name} size (bytes) directory={declared} table={actual}",)
                        self.assertEqual(report.notes, expected)

    def test_bad_sections_with_good_crc(self):
        for at in (12, 16, 20):
            self.error(inv.NO_DATA, inv.decode, change(self.data, at, "I", 0))
            self.error(inv.INVALID, inv.decode, change(self.data, at, "I", 0xffffffff))
        for at, fmt, value in ((48, "Q", 2**64 - 1), (12, "I", 61), (77, "B", 3),
                               (78, "B", 4), (79, "B", 2), (88, "I", 2), (104, "I", 3),
                               (108, "B", 5), (676, "I", 0), (682, "H", 65535),
                               (684, "B", 1), (686, "B", 2), (687, "B", 3)):
            self.error(inv.INVALID, inv.decode, change(self.data, at, fmt, value))
        self.error(inv.CHECKSUM, inv.decode, change(self.data, 675, "B", 0))

    def test_missing_index_record(self):
        # Drop just the optional entry and repair both report lengths.
        data = self.data[:-20] + self.data[-8:]
        data = change(change(data, 20, "I", 9), 8, "I", len(data))
        self.error(inv.INVALID, inv.decode, data)

    def test_optional_hardware_with_another_instance(self):
        # A block of the optional kind is present, but not at the expected key.
        for state, error in ((0, inv.NO_DATA), (1, inv.DIFFERENT), (2, inv.DIFFERENT)):
            data = change(sample(vcn_instance=1), 795, "B", state)
            report = inv.decode(data)
            self.error(error, inv.compare, report, self.ref)

    def test_comparison(self):
        for at in (687, 795):
            for state, error in ((0, inv.NO_DATA), (2, inv.DIFFERENT)):
                report = inv.decode(change(self.data, at, "B", state))
                self.error(error, inv.compare, report, self.ref)
        for at, fmt, value in ((64, "I", 0), (64, "I", 0xc00002ea), (76, "B", 5), (72, "H", 1)):
            self.error(inv.DIFFERENT, inv.compare, inv.decode(change(self.data, at, fmt, value)), self.ref)
        report = inv.decode(self.data)
        first = self.ref["required"][0]
        for field, value in ((0, 1), (1, 23), (2, 1), (3, "11.0.2"), (4, "harvested"), (5, 2)):
            row = first.copy()
            row[field] = value
            self.ref["required"][0] = row
            self.error(inv.DIFFERENT, inv.compare, report, self.ref)

    def test_bad_expectation(self):
        report = inv.decode(self.data)
        first = self.ref["required"][0]
        for rows in ([], [first, first], [first[:-1]], [self.ref["optional"][0]],
                     [[True] + first[1:]], [first[:4] + ["unknown", 3]]):
            self.error(inv.INVALID, inv.compare, report, dict(self.ref, required=rows))
        self.error(inv.INVALID, inv.expectations, [("start", 1), ("start", 2)])

    def test_translated_interrupts(self):
        for flags, kind in ((0, "line"), (1, "line"), (2, "message"), (3, "message")):
            # The upper 16 bits of the translated level do not give MessageCount.
            data = change(change(self.data, 130, "H", flags), 134, "H", 4)
            with patch("sys.stdout", io.StringIO()) as out:
                inv.summary(inv.decode(data))
            text = out.getvalue()
            self.assertIn("interrupt_descriptors=1", text)
            self.assertIn(f"type={kind} flags=0x{flags:04x} level=262149 vector=49", text)
            self.assertIn("affinity=0x8000000000000001", text)
            self.assertEqual("message_count=unknown" in text, kind == "message")
            self.assertNotIn("message_count=4", text)

    def test_cli(self):
        real_open = Path.open
        for data, code, message in ((self.data, 0, "match 10"), (b"", 5, "no data"),
                                    (self.data[:-1], 3, "truncated"),
                                    (self.data[:-1] + b"!", 4, "checksum"),
                                    (change(self.data, 687, "B", 0), 5, "no data"),
                                    (change(self.data, 687, "B", 2), 7, "different")):
            def fixture(path, *args, **kwargs):
                if path == Path("fixture.bin"):
                    return io.BytesIO(data)
                return real_open(path, *args, **kwargs)

            with patch.object(Path, "open", fixture), patch("sys.stdout", io.StringIO()) as out, \
                    patch("sys.stderr", io.StringIO()) as err:
                self.assertEqual(inv.main(["check", "fixture.bin", "--expect", str(REFERENCE)]), code)
                self.assertIn(message, (err if code else out).getvalue())
                self.assertEqual(inv.main(["summary", "fixture.bin"]), 0 if code == 7 else code)
                if not code:
                    self.assertIn("interrupt_descriptors=1", out.getvalue())


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1].endswith(".bin"):
        PACKED = Path(sys.argv.pop(1))
    unittest.main()
