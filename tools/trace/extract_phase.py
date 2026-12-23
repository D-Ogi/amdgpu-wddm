#!/usr/bin/env python3
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""List, in order, the register writes (and optionally reads) of one part of amdgpu's init trace, by name.

summarize_init.py gives the big picture; this gives the exact recipe of one step, which is what a driver
milestone is written from. Consecutive identical accesses are folded into one line with a count.

    python tools/trace/extract_phase.py <amdgpu-events.txt> --match 'GCVM|GCMC|MMVM|MMMC' [--reads] [--until 0.26]

Times are seconds since the first register access. Output goes to stdout. `accesses()` is the same thing for
other scripts (driver/kmd/gen_regs.py builds the write table of a kernel command from it).
"""

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from summarize_init import EVENT, register_names  # noqa: E402


def accesses(events, match, reads=False, since=0.0, until=1e9, names=None):
    """Yield (seconds, 'W'|'R', name, byte offset, value) for every access whose register name matches."""
    names = names or register_names()
    want = re.compile(match)
    t0 = None
    for line in Path(events).read_text(encoding="utf-8", errors="replace").splitlines():
        m = EVENT.search(line)
        if not m:
            continue
        t, kind, reg, val = float(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)
        if t0 is None:
            t0 = t
        t -= t0
        if t < since or t > until or (kind == "rreg" and not reads):
            continue
        off = reg * 4
        name = names.get(off, f"?0x{off:05x}")
        if want.search(name):
            yield t, "W" if kind == "wreg" else "R", name, off, val


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("events")
    ap.add_argument("--match", required=True, help="regex on the register name")
    ap.add_argument("--reads", action="store_true", help="include reads")
    ap.add_argument("--since", type=float, default=0.0)
    ap.add_argument("--until", type=float, default=1e9)
    ap.add_argument("--no-fold", action="store_true",
                    help="one line per access, no xN runs. The folding is a reading aid; a consumer "
                         "that replays the accesses in order (driver/shim/test) wants them all, and "
                         "expanding xN back out is guesswork once reads and writes are interleaved.")
    ap.add_argument("--precision", type=int, default=3,
                    help="decimals on the timestamp (default 3; 6 separates accesses within a "
                         "microsecond, which matters when a window is a fraction of a millisecond)")
    args = ap.parse_args()

    last, count = None, 0

    def flush():
        if last is not None:
            t, kind, name, off, val = last
            print(f"{t:{args.precision + 5}.{args.precision}f}  {kind}  {name:<44} 0x{off:05x}  {val:08X}"
                  + (f"   x{count}" if count > 1 else ""))

    for access in accesses(args.events, args.match, args.reads, args.since, args.until):
        if not args.no_fold and last is not None and last[1:] == access[1:]:
            count += 1
            continue
        flush()
        last, count = access, 1
    flush()


if __name__ == "__main__":
    main()
