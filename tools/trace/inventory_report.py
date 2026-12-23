# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Read a Nagi inventory report from one start.

  inventory_report.py summary report.bin
  inventory_report.py check report.bin --expect phoenix_h1.json

The PCI fields are vendor, device, subsystem vendor, subsystem device and
revision. Each expectation row gives die, hardware ID, instance, version,
effective harvest state and number of bases. Only the first three version
components were measured. Extra blocks stay in the summary. An optional
hardware ID can be absent. Every instance of it must match a reference
row if it occurs. A match does not prove a successful start.

Exit codes: 3 truncated, 4 checksum, 5 no data, 6 invalid, 7 different.
"""

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import struct
import sys
import zlib

HEADER = struct.Struct("<4sHH4I4Q4HI4H4B")
BLOCK = struct.Struct("<IHH4B")
MAX_SIZE = HEADER.size + 65536 + 10240 + 256 * BLOCK.size + 8
STATES = ("unknown", "present", "harvested")
TRUNCATED, CHECKSUM, NO_DATA, INVALID, DIFFERENT = range(3, 8)
ERRORS = {TRUNCATED: "truncated", CHECKSUM: "checksum", NO_DATA: "no data",
          INVALID: "invalid", DIFFERENT: "different"}


class ReportError(ValueError):
    def __init__(self, code, detail):
        super().__init__(f"{ERRORS[code]} - {detail}")
        self.code = code


@dataclass(frozen=True)
class Report:
    attempt: int
    time: int
    driver: str
    status: str
    pci: str
    memory: int
    offset: int
    resources: bytes
    interrupts: tuple
    image: bytes
    ip_version: int
    width: int
    blocks: dict


def translated_interrupts(data):
    """Walk x64 CM_RESOURCE_LIST (wdm.h, four-byte descriptor packing)."""
    size = len(data)
    if size < 4:
        raise ReportError(INVALID, "resource list")
    groups, = struct.unpack_from("<I", data)
    at, descriptors, interrupts = 4, 0, []
    for _ in range(groups):
        if at + 16 > size:
            raise ReportError(INVALID, "full resource descriptor")
        count, = struct.unpack_from("<I", data, at + 12)
        at += 16
        if at + count * 20 > size:
            raise ReportError(INVALID, "partial resource descriptors")
        for index in range(count):
            kind = data[at]
            descriptors += 1
            if kind == 2:  # CmResourceTypeInterrupt, including message interrupts
                # The driver builds without NT_PROCESSOR_GROUPS. Level is
                # a ULONG. The translated union has no MSI MessageCount.
                interrupts.append(struct.unpack_from("<HIIQ", data, at + 2))
            if kind == 5:  # CmResourceTypeDeviceSpecific, always last in this group
                if index + 1 != count:
                    raise ReportError(INVALID, "device-specific data order")
                extra, = struct.unpack_from("<I", data, at + 4)
                at += extra
            at += 20
    if at != size:
        raise ReportError(INVALID, "resource byte count")
    if not descriptors:
        raise ReportError(NO_DATA, "empty resource list")
    return tuple(interrupts)


def image_rows(image, ip_version, width):
    """Link the index to every original record, including optional blocks.

    Field positions follow third_party/linux-amdgpu/discovery.h. Only the IP
    table is needed here. Discovery in the driver checks the other tables.
    """
    if len(image) < 12:
        raise ReportError(INVALID, "image header")
    magic, major, _, checksum, size = struct.unpack_from("<I4H", image)
    if magic != 0x28211407 or major > 2 or size != len(image):
        raise ReportError(INVALID, "image identity or size")
    if sum(image[10:]) & 0xffff != checksum:
        raise ReportError(CHECKSUM, "discovery image")
    first = 16 if major == 2 else 12
    if size < first + 8 or (major == 2 and struct.unpack_from("<H", image, 12)[0] == 0):
        raise ReportError(INVALID, "table list")
    start, expected = struct.unpack_from("<HH", image, first)
    if not start or start + 80 > size:
        raise ReportError(INVALID, "IP header offset")
    signature, version, length, _, dies = struct.unpack_from("<IHHIH", image, start)
    end = start + length
    if signature != 0x53445049 or length < 80 or end > size or not 1 <= dies <= 16:
        raise ReportError(INVALID, "IP header")
    if sum(image[start:end]) & 0xffff != expected:
        raise ReportError(CHECKSUM, "IP table")
    base_size = 8 if version == 4 and image[start + 78] & 1 else 4
    if version != ip_version or version > 4 or base_size != width:
        raise ReportError(INVALID, "IP version or base width")
    for die in range(dies):
        at, = struct.unpack_from("<H", image, start + 16 + 4 * die)
        if at < start + 80 or at + 4 > end:
            raise ReportError(INVALID, "die offset")
        number, count = struct.unpack_from("<HH", image, at)
        if number != die:
            raise ReportError(INVALID, "die number")
        at += 4
        for _ in range(count):
            if at + 8 > end:
                raise ReportError(INVALID, "block offset")
            hw, instance, bases, ma, mi, rev, detail = struct.unpack_from("<H6B", image, at)
            after = at + 8 + bases * width
            if after > end:
                raise ReportError(INVALID, "base array")
            if hw == 12:  # VCN revision also holds two capability flags.
                rev &= 0x3f
            word = (ma << 24) | (mi << 16) | (rev << 8) | (detail if version >= 3 else 0)
            yield word, hw, at, die, instance, bases
            at = after


def decode(data):
    if not data:
        raise ReportError(NO_DATA, "empty file")
    if len(data) < HEADER.size:
        raise ReportError(TRUNCATED, "header")
    (magic, version, header_size, size, resources, length, count, attempt, time,
     memory, offset, d0, d1, d2, d3, status, vendor, device, subvendor, subdevice,
     revision, ip_version, width, reserved) = HEADER.unpack_from(data)
    if magic != b"NAGI" or version != 1 or header_size != HEADER.size:
        raise ReportError(INVALID, "report header")
    if size > len(data):
        raise ReportError(TRUNCATED, f"need {size} bytes, got {len(data)}")
    if size != len(data) or size > MAX_SIZE or data[-8:-4] != b"DONE":
        raise ReportError(INVALID, "file length or end marker")
    if zlib.crc32(data[:-4]) != struct.unpack_from("<I", data, size - 4)[0]:
        raise ReportError(CHECKSUM, "report")
    driver = (d0, d1, d2, d3)
    if not all((resources, length, count, attempt, time, memory, vendor, device, any(driver))):
        raise ReportError(NO_DATA, "missing field or section")
    if reserved or resources > 65536 or length > 10240 or count > 256 or offset + length > memory:
        raise ReportError(INVALID, "field outside limits")
    start = HEADER.size + resources
    index = start + length
    if index + BLOCK.size * count + 8 != size:
        raise ReportError(INVALID, "section sizes")
    raw = data[HEADER.size:start]
    interrupts = translated_interrupts(raw)
    image = data[start:index]
    blocks = {}
    for i, original in enumerate(image_rows(image, ip_version, width)):
        if i >= count:
            raise ReportError(INVALID, "missing index record")
        record = BLOCK.unpack_from(data, index + BLOCK.size * i)
        if record[:-1] != original or record[-1] >= len(STATES):
            raise ReportError(INVALID, f"block record {i}")
        word, hw, at, die, instance, bases, state = record
        key = die, hw, instance
        if key in blocks:
            raise ReportError(INVALID, f"duplicate block {key}")
        blocks[key] = word, STATES[state], bases, at
    if len(blocks) != count:
        raise ReportError(INVALID, "extra index record")
    pci = f"{vendor:04x}:{device:04x}:{subvendor:04x}:{subdevice:04x}:{revision:02x}"
    return Report(attempt, time, ".".join(map(str, driver)), f"0x{status:08x}", pci,
                  memory, offset, raw, interrupts, image, ip_version, width, blocks)


def version_text(word):
    return f"{word >> 24}.{word >> 16 & 255}.{word >> 8 & 255}"


def expectations(pairs):
    """JSON object hook. Keep repeated keys from hiding an earlier value."""
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ReportError(INVALID, "duplicate expectation field")
    return result


def compare(report, expected):
    if (not isinstance(expected, dict) or set(expected) != {"pci", "start", "required", "optional"}
            or not isinstance(expected["required"], list) or not expected["required"]
            or not isinstance(expected["optional"], list)):
        raise ReportError(INVALID, "expectation fields")
    if report.pci != expected["pci"] or report.status != expected["start"]:
        raise ReportError(DIFFERENT, f"PCI {report.pci}, start {report.status}")
    seen, missing, differences, matched = set(), [], [], 0
    for group in ("required", "optional"):
        for row in expected[group]:
            if not isinstance(row, list) or len(row) != 6:
                raise ReportError(INVALID, "expectation row")
            die, hw, instance, version, state, bases = row
            if (not all(type(n) is int and 0 <= n <= limit
                        for n, limit in ((die, 15), (hw, 65535), (instance, 255), (bases, 255)))
                    or state not in STATES[1:] or not isinstance(version, str)
                    or not re.fullmatch(r"[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}", version)
                    or max(map(int, version.split("."))) > 255):
                raise ReportError(INVALID, "expectation value")
            key = die, hw, instance
            if key in seen:
                raise ReportError(INVALID, f"duplicate expectation {key}")
            seen.add(key)
            if key not in report.blocks:
                if group == "required":
                    differences.append(f"absent {key}")
                continue
            word, actual, count, _ = report.blocks[key]
            if actual == "unknown":
                missing.append(str(key))
            elif (version_text(word), actual, count) != (version, state, bases):
                differences.append(f"{key} got {version_text(word)} {actual} {count}")
            else:
                matched += 1
    # Optional means that this kind of hardware can be absent. A different
    # die or instance of the same kind still needs a reference row.
    optional_ids = {row[1] for row in expected["optional"]}
    for key in report.blocks.keys() - seen:
        if key[1] in optional_ids:
            if report.blocks[key][1] == "unknown":
                missing.append(str(key))
            else:
                differences.append(f"unexpected instance {key}")
    if missing:
        raise ReportError(NO_DATA, "unknown harvest " + ", ".join(missing))
    if differences:
        raise ReportError(DIFFERENT, ", ".join(differences))
    return matched


def summary(report):
    print(f"Nagi {report.driver} attempt={report.attempt} time100ns={report.time} "
          f"pci={report.pci} start={report.status}")
    print(f"resources={len(report.resources)} interrupt_descriptors={len(report.interrupts)} "
          f"memory={report.memory} image={report.offset}+{len(report.image)} "
          f"ip={report.ip_version} base_bytes={report.width} blocks={len(report.blocks)}")
    for index, (flags, level, vector, affinity) in enumerate(report.interrupts):
        message = flags & 2  # CM_RESOURCE_INTERRUPT_MESSAGE
        kind = "message" if message else "line"
        count = " message_count=unknown" if message else ""
        print(f"irq[{index}] type={kind} flags=0x{flags:04x} level={level} "
              f"vector={vector} affinity=0x{affinity:016x}{count}")
    print("die hw_id instance version detail harvest bases offset")
    for key, (word, state, bases, at) in report.blocks.items():
        print(*key, version_text(word), f"0x{word & 255:02x}", state, bases, at)
    if any(row[1] == "unknown" for row in report.blocks.values()):
        raise ReportError(NO_DATA, "unknown harvest")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subs = parser.add_subparsers(dest="action", required=True)
    for action in ("summary", "check"):
        sub = subs.add_parser(action)
        sub.add_argument("report", type=Path)
        if action == "check":
            sub.add_argument("--expect", required=True, type=Path)
    args = parser.parse_args(argv)
    try:
        with args.report.open("rb") as stream:
            report = decode(stream.read(MAX_SIZE + 1))
        if args.action == "summary":
            summary(report)
        else:
            expected = json.loads(args.expect.read_text(encoding="utf-8"), object_pairs_hook=expectations)
            matched = compare(report, expected)
            print(f"match {matched} of {len(report.blocks)} captured blocks, "
                  f"attempt={report.attempt} pci={report.pci} start={report.status}")
    except ReportError as error:
        print(error, file=sys.stderr)
        return error.code
    except FileNotFoundError:
        print("no data - file missing", file=sys.stderr)
        return NO_DATA
    except (OSError, ValueError, RecursionError):
        print("invalid - unreadable report or expectation file", file=sys.stderr)
        return INVALID
    return 0


if __name__ == "__main__":
    sys.exit(main())
