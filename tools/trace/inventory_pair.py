# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Check one planned Phoenix H1 inventory stop on the host.

  inventory_pair.py REPORT ACCESS --driver A.B.C.D --expect phoenix_h1.json

Use the four fields of PackageProductVersion from the candidate INF.
Use a fresh capture of one start. Reject the capture if it has more
than one report or more than one StartDevice recording. The system
clock can give two starts the same time. This tool checks only the
two files that you supply. Both must refer to the same loaded image.
Check the exact access order of inventory.c, including the selectors, data and
last unmap. The header has the status before the recorder writes the access file.
Verify the flush and the final return from StartDevice separately. A failed
flush can leave a complete file. Check the signature and recovery separately.
Exit codes follow inventory_report.py.
"""
import argparse
import json
from pathlib import Path
import struct
import sys

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import access_record as ar
import inventory_report as inv

# BAR5 byte offsets from regcalc, Linux amdgpu_discovery.c and bif_4_1_d.h.
mmMP0_SMN_C2PMSG_33 = 0x58184
mmRCC_CONFIG_MEMSIZE = 0x378C
mmMM_INDEX = 0x0
mmMM_INDEX_HI = 0x18
mmMM_DATA = 0x4

PLANNED_STOP = 0xc0000240  # STATUS_REQUEST_ABORTED
H1_BAR_BYTES = (256 << 20, 2 << 20, 512 << 10)  # BAR0, BAR2 and BAR5 for this trial
SPAN = 10240               # BC250_IP_IMAGE_BYTES
BELOW_END = 65536          # BC250_IP_IMAGE_BELOW_END
FIRMWARE_WAIT_US = 2_000_000  # inventory.c
CLOCK_MARGIN_US = 15_625      # H1 trace policy, one 1/64 s tick
MAX_SAVED_RANGES = 8      # BC250_ACCESS_RANGES
MAX_RECORDS = 262144       # BC250_ACCESS_CAPACITY
MAX_ACCESS = ar.HEADER.size + MAX_RECORDS * ar.RECORD.size


def require(condition, reason, code=inv.DIFFERENT):
    if not condition:
        raise inv.ReportError(code, reason)


def memory_ranges(resources):
    """The report decoder has already checked the x64 descriptor bounds."""
    groups, = struct.unpack_from("<I", resources)
    require(groups == 1, "expected one full resource descriptor")
    count, = struct.unpack_from("<I", resources, 16)
    ranges = []
    for i in range(count):
        kind, share, flags, base, size = struct.unpack_from("<BBHQI", resources, 20 + i * 20)
        if kind not in (3, 7):   # CmResourceTypeMemory and CmResourceTypeMemoryLarge
            continue
        if kind == 7:
            shift = {0x200: 8, 0x400: 16, 0x800: 32}.get(flags & 0xe00)
            require(shift is not None, "memory length flags", inv.INVALID)
            size <<= shift
        # wdm.h reserves share 0 and restricts the large length flags to type 7.
        # The H1 memory BARs are read/write. Allow BAR, prefetch and cache attributes.
        allowed = 0x80 | 0x04 | 0x08 | 0x20 | (0xe00 if kind == 7 else 0)
        require(1 <= share <= 3 and not flags & ~allowed, "invalid memory attributes")
        require(base and size and base + size <= 1 << 52, "invalid memory range")
        for prior, length in ranges:
            require(base >= prior + length or base + size <= prior, "overlapping memory ranges")
        ranges.append((base, size))
        if len(ranges) == 3:
            # mmio.c and bc250_mmio_bar.h. A standalone 32-bit memory BAR.
            require(kind == 3 and base + size <= 1 << 32
                    and not flags & ~0x80, "invalid register resource")
    require(tuple(size for _, size in ranges) == H1_BAR_BYTES, "expected Phoenix H1 BAR lengths")
    require(all(base % size == 0 for base, size in ranges), "unaligned BAR")
    return ranges


def range_prefix(records):
    """Read the saved range descriptions and return the first new record, if any."""
    index, owner, last_time = 0, None, 0
    for row in records:
        thread, kind, size, irql, _, time, site, base, length = row
        if ar.KINDS.get(kind) != "range" or site != 0:
            return index, owner, last_time, row
        require(index < MAX_SAVED_RANGES, "too many saved ranges")
        require(thread and (owner is None or thread == owner) and irql == 0 and size == 0
                and time >= last_time, f"saved range context at record {index}")
        require(base and length and base + length <= 1 << 52, f"saved range at record {index}")
        index += 1
        owner, last_time = thread, time
    return index, owner, last_time, None


def verify_trace(report, records):
    """Compare raw pairs before the normal reader resolves CPU addresses to BARs."""
    # Only the fresh ranges from Windows can identify the BARs of this start.
    index, owner, last_time, pending = range_prefix(records)

    def take(name, width, address=None, value=None):
        nonlocal index, owner, last_time, pending
        row = pending
        require(row is not None, f"missing {name} at record {index}", inv.NO_DATA)
        thread, kind, size, irql, _, time, site, at, data = row
        if owner is None:
            owner = thread
        require(thread and thread == owner and irql == 0 and 0 < site < report.driver_bytes
                and time >= last_time, f"execution context of record {index}")
        require(ar.KINDS.get(kind) == name and size == width and (address is None or address == at)
                and (value is None or value == data) and (not width or data < 1 << (width * 8)),
                f"expected {name} at record {index}")
        index += 1
        pending = next(records, None)
        last_time = time
        return at, data, site

    ranges = memory_ranges(report.resources)
    sites = {take("range", 0, base, size)[2] for base, size in ranges}
    require(len(sites) == 1, "resource sites")
    vendor, device, sv, sd, revision = (int(n, 16) for n in report.pci.split(":"))
    take("config-read", 4, 0, vendor | device << 16)
    take("config-read", 1, 8, revision)
    take("config-read", 4, 0x2c, sv | sd << 16)
    bar = ranges[2][0]
    take("config-read", 4, 0x24, bar)

    def mapping(offset, length):
        base, _, site = take("map", 0, value=bar + offset)
        mapped = last_time
        require(0xffff800000000000 <= base <= (1 << 64) - length
                and base % 4096 == (bar + offset) % 4096, "mapping address")
        require(take("map-bytes", 0, base, length)[2] == site, "mapping site")
        return base, mapped

    # WaitForFirmware reads interrupt time between the last config read
    # and the first map record. The recorder uses the performance counter.
    # Bound the deadline from both sides. A thread can pause between a
    # read, the clock check and the next recorded operation.
    earliest = last_time + FIRMWARE_WAIT_US - CLOCK_MARGIN_US
    message, mapped = mapping(mmMP0_SMN_C2PMSG_33, 4)
    latest = mapped + FIRMWARE_WAIT_US + CLOCK_MARGIN_US
    while True:
        ready = take("read", 4, message)[1]
        require(ready != 0xffffffff, "firmware message")
        if ready & (1 << 31) or pending is None or ar.KINDS.get(pending[1]) != "sleep":
            break
        require(last_time < latest, "firmware sleep after timeout")
        take("sleep", 0, 0, (1 << 64) - 10000)
    take("unmap", 0, message, 4)
    require(ready & (1 << 31) or last_time >= earliest, "firmware wait ended early")
    length, _ = mapping(mmRCC_CONFIG_MEMSIZE, 4)
    mib = take("read", 4, length)[1]
    require(0 < mib < 0xffffffff and mib << 20 == report.memory and
            report.offset == report.memory - BELOW_END, "memory size or image position")
    take("unmap", 0, length, 4)

    window = mmMM_INDEX_HI + 4 - mmMM_INDEX
    base, _ = mapping(mmMM_INDEX, window)
    image = bytearray()
    last_high = None
    for pos in range(report.offset, report.offset + SPAN, 4):
        high, low = divmod(pos, 1 << 31)
        take("write", 4, base, low | 1 << 31)
        if high != last_high:
            take("write", 4, base + mmMM_INDEX_HI - mmMM_INDEX, high)
            last_high = high
        data = take("read", 4, base + mmMM_DATA - mmMM_INDEX)[1]
        image.extend(data.to_bytes(4, "little"))
    take("unmap", 0, base, window)
    require(pending is None, "extra record after last unmap")
    require(image[:len(report.image)] == report.image, "reported table differs from the reads")


def check(report, data, driver, expected):
    require(report.recorded and data, "no recording for this attempt", inv.NO_DATA)
    require(len(data) >= ar.HEADER.size, "access header", inv.TRUNCATED)
    (magic, version, width, count, lost, maps_lost, status, _, stamp,
     image_size, begin, entry) = ar.HEADER.unpack_from(data)
    require((magic, version, width) == (ar.MAGIC, ar.VERSION, ar.RECORD.size)
            and count <= MAX_RECORDS, "access header", inv.INVALID)
    length = ar.HEADER.size + count * width
    require(len(data) >= length, "access records", inv.TRUNCATED)
    require(len(data) == length, "extra access bytes", inv.INVALID)
    require(not lost and not maps_lost and count, "incomplete recording", inv.NO_DATA)
    require(entry == b"start".ljust(24, b"\0"), "expected a start recording")
    require(begin == report.attempt, "different attempt")
    require((stamp, image_size) == (report.stamp, report.driver_bytes), "different PE image")
    require(driver == report.driver, "different INF version")
    require(status == PLANNED_STOP == int(report.status, 16), "expected a planned stop")
    matched = inv.compare(report, expected, require_harvest=True)
    verify_trace(report, ar.RECORD.iter_unpack(memoryview(data)[ar.HEADER.size:]))
    return matched, count


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("report", type=Path)
    parser.add_argument("access", type=Path)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--expect", required=True, type=Path)
    args = parser.parse_args(argv)
    try:
        with args.report.open("rb") as stream:
            report = inv.decode(stream.read(inv.MAX_SIZE + 1))
        report.show_notes()
        require(report.recorded, "no recording for this attempt", inv.NO_DATA)
        with args.access.open("rb") as stream:
            data = stream.read(MAX_ACCESS + 1)
        expected = json.loads(args.expect.read_text(encoding="utf-8"), object_pairs_hook=inv.expectations)
        matched, count = check(report, data, args.driver, expected)
        print(f"files match the planned stop, attempt={report.attempt} driver={report.driver} "
              f"stamp=0x{report.stamp:08x} driver_bytes={report.driver_bytes} "
              f"matched={matched}/{len(report.blocks)} records={count}, "
              "verify the flush and final StartDevice result separately")
    except inv.ReportError as error:
        print(error, file=sys.stderr)
        return error.code
    except FileNotFoundError:
        print("no data - file missing", file=sys.stderr)
        return inv.NO_DATA
    except (OSError, ValueError, RecursionError, struct.error):
        print("invalid inventory or access file", file=sys.stderr)
        return inv.INVALID
    return 0


if __name__ == "__main__":
    sys.exit(main())
