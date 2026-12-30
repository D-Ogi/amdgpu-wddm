# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compile the production wave-access wrapper against a CPU-only fault model."""
import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--display", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    source = args.source.read_text(encoding="utf-8")
    start = "static void GfxWaveSamplingReset(BC250_DEVICE* Device)"
    end = "void GfxRecordWavesBeforeKill("
    if source.count(start) != 1 or source.count(end) != 1:
        raise SystemExit("Wave wrapper extraction anchors changed")
    body = source[source.index(start):source.index(end)]
    template = Path(__file__).with_name("wave_access_test.c").read_text(encoding="utf-8")
    marker = "/* ACTUAL_SOURCE */"
    if template.count(marker) != 1:
        raise SystemExit("Test template must have one production-source marker")
    display = args.display.read_text(encoding="utf-8")
    admin = "static BOOLEAN CallerIsAdmin(void)"
    begin_display = "static void WaveEscape("
    end_display = "static NTSTATUS Bc250VariableEscape("
    if any(display.count(anchor) != 1 for anchor in (admin, begin_display, end_display)):
        raise SystemExit("Wave escape extraction anchors changed")
    offset = display.index(admin)
    escape_body = (display[offset:display.index("\n}\n", offset) + 3] +
                   display[display.index(begin_display):display.index(end_display)])
    escape_marker = "/* ACTUAL_ESCAPE */"
    if template.count(escape_marker) != 1:
        raise SystemExit("Test template must have one escape-source marker")
    mmio = args.source.with_name("mmio.c").read_text(encoding="utf-8")
    mmio_start = "NTSTATUS MmioGfxWrite("
    if mmio.count(mmio_start) != 1:
        raise SystemExit("MMIO write extraction anchor changed")
    offset = mmio.index(mmio_start)
    mmio_body = mmio[offset:mmio.index("\n}\n", offset) + 3]
    mmio_body = mmio_body.replace("MmioGfxWrite(", "ProductionMmioGfxWrite(", 1)
    mmio_marker = "/* ACTUAL_MMIO */"
    if template.count(mmio_marker) != 1:
        raise SystemExit("Test template must have one MMIO-source marker")
    args.out.write_text(template.replace(marker, body).replace(escape_marker, escape_body)
                        .replace(mmio_marker, mmio_body), encoding="utf-8")


if __name__ == "__main__":
    main()
