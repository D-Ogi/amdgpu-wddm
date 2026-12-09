#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Generate embedded 192x192 RLE-compressed Nagi reactive portraits for bc250-stage.

Reads a 2x2 pose sheet (default, security, caution, power), quantizes each panel
to a per-pose 128-color FASTOCTREE palette with index 0 fixed to #0E131D, encodes
each panel with PackBits-style byte RLE, verifies round-trip decoding, and writes
a C header suitable for freestanding UEFI builds.

Usage:
    python tools/efi/stage/gen_nagi_art.py --source <poses-2x2.jpg> \
        --out tools/efi/stage/src/stage_ui_art.generated.h
"""
from __future__ import annotations

import argparse
from pathlib import Path
from PIL import Image

TARGET_SIZE = 192
PALETTE_COLORS = 128
BG_RGB = (0x0E, 0x13, 0x1D)
MARGIN_OUTER = 14
MARGIN_MID = 10
SNAP_THRESH = 8

POSES = (
    ("default", "NAGI_POSE_DEFAULT"),
    ("security", "NAGI_POSE_SECURITY"),
    ("caution", "NAGI_POSE_CAUTION"),
    ("power", "NAGI_POSE_POWER"),
)


def snap_bg(img: Image.Image, thresh: int = SNAP_THRESH) -> Image.Image:
    """Snap near-background dark slate pixels to exact BG_RGB for clean RLE runs."""
    px = img.load()
    iw, ih = img.size
    for y in range(ih):
        for x in range(iw):
            r, g, b = px[x, y]
            if (
                abs(r - BG_RGB[0]) <= thresh
                and abs(g - BG_RGB[1]) <= thresh
                and abs(b - BG_RGB[2]) <= thresh
            ):
                px[x, y] = BG_RGB
    return img


def rle_encode(indices: bytes) -> bytes:
    """PackBits-style byte RLE:
    - bit7=1: repeat next byte (len = (hdr & 0x7F) + 3), range 3..130
    - bit7=0: literal run of (hdr + 1) bytes, range 1..128
    """
    out = bytearray()
    n = len(indices)
    i = 0
    while i < n:
        run = 1
        while i + run < n and indices[i + run] == indices[i] and run < 130:
            run += 1
        if run >= 3:
            out.append(0x80 | (run - 3))
            out.append(indices[i])
            i += run
        else:
            lit_start = i
            lit_len = 0
            while i < n and lit_len < 128:
                r = 1
                while i + r < n and indices[i + r] == indices[i] and r < 3:
                    r += 1
                if r >= 3:
                    break
                i += 1
                lit_len += 1
            out.append(lit_len - 1)
            out.extend(indices[lit_start : lit_start + lit_len])
    return bytes(out)


def rle_decode(data: bytes, expected: int) -> bytes:
    """Reference decoder matching stage_ui_rle_decode() in C."""
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        hdr = data[i]
        i += 1
        if hdr & 0x80:
            cnt = (hdr & 0x7F) + 3
            if i >= n:
                raise ValueError("truncated repeat run")
            out.extend([data[i]] * cnt)
            i += 1
        else:
            cnt = hdr + 1
            if i + cnt > n:
                raise ValueError("truncated literal run")
            out.extend(data[i : i + cnt])
            i += cnt
    if len(out) != expected:
        raise ValueError(f"decoded {len(out)} bytes, expected {expected}")
    return bytes(out)


def encode_pose(panel: Image.Image) -> tuple[list[tuple[int, int, int]], bytes]:
    """Quantize one 192x192 pose to 128 colors (index 0 = BG_RGB) and RLE-encode."""
    c = panel.resize((TARGET_SIZE, TARGET_SIZE), Image.Resampling.LANCZOS)
    c = snap_bg(c, thresh=SNAP_THRESH)

    q = c.quantize(
        colors=PALETTE_COLORS - 1,
        method=Image.Quantize.FASTOCTREE,
        dither=Image.Dither.NONE,
    )
    raw_pal = q.getpalette()[: (PALETTE_COLORS - 1) * 3]
    pal = [BG_RGB] + [
        (raw_pal[i], raw_pal[i + 1], raw_pal[i + 2])
        for i in range(0, len(raw_pal), 3)
    ]
    while len(pal) < PALETTE_COLORS:
        pal.append(BG_RGB)

    pal_img = Image.new("P", (1, 1))
    flat_pal: list[int] = []
    for r, g, b in pal:
        flat_pal.extend([r, g, b])
    while len(flat_pal) < 768:
        flat_pal.extend(BG_RGB)
    pal_img.putpalette(flat_pal)

    mapped = c.quantize(palette=pal_img, dither=Image.Dither.NONE)
    raw = bytes(mapped.getdata())
    if len(raw) != TARGET_SIZE * TARGET_SIZE:
        raise ValueError(f"unexpected pixel count: {len(raw)}")
    if any(b >= PALETTE_COLORS for b in raw):
        raise ValueError("quantized pixel index out of 128-color range")

    comp = rle_encode(raw)
    dec = rle_decode(comp, TARGET_SIZE * TARGET_SIZE)
    if dec != raw:
        raise ValueError("RLE round-trip mismatch")
    return pal, comp


def format_byte_array(data: bytes, indent: str = "\t", per_line: int = 16) -> str:
    lines = []
    for i in range(0, len(data), per_line):
        chunk = data[i : i + per_line]
        lines.append(indent + ", ".join(f"0x{b:02X}u" for b in chunk) + ",")
    return "\n".join(lines)


def format_palette(pal: list[tuple[int, int, int]]) -> str:
    lines = []
    for i in range(0, len(pal), 4):
        chunk = pal[i : i + 4]
        items = [f"{{ 0x{r:02X}u, 0x{g:02X}u, 0x{b:02X}u }}" for r, g, b in chunk]
        lines.append("\t" + ", ".join(items) + ",")
    return "\n".join(lines)


def generate_header(
    encoded: list[tuple[str, str, list[tuple[int, int, int]], bytes]]
) -> str:
    parts = [
        "/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */",
        "/*",
        " * Embedded 192x192 Nagi reactive portraits for the BC-250 stage GOP UI.",
        " * Generated by tools/efi/stage/gen_nagi_art.py - do not edit by hand.",
        " *",
        " * Each pose uses a 128-color RGB palette (index 0 = #0E131D) and PackBits-style",
        " * byte RLE: bit7=1 repeats next byte ((hdr & 0x7F) + 3) times; bit7=0 copies",
        " * (hdr + 1) literal bytes.",
        " */",
        "#ifndef STAGE_UI_ART_GENERATED_H",
        "#define STAGE_UI_ART_GENERATED_H",
        "",
    ]

    for name, _enum_name, pal, comp in encoded:
        parts.append(
            f"static const unsigned char nagi_pal_{name}[{PALETTE_COLORS}][3] = {{"
        )
        parts.append(format_palette(pal))
        parts.append("};")
        parts.append("")
        parts.append(
            f"static const unsigned char nagi_rle_{name}[{len(comp)}] = {{"
        )
        parts.append(format_byte_array(comp))
        parts.append("};")
        parts.append("")

    parts.append(
        "static const struct nagi_pose_art nagi_pose_table[NAGI_POSE_COUNT] = {"
    )
    for name, enum_name, _pal, comp in encoded:
        parts.append(
            f"\t[{enum_name}] = {{ nagi_pal_{name}, nagi_rle_{name}, {len(comp)}u }},"
        )
    parts.append("};")
    parts.append("")
    parts.append("#endif")
    parts.append("")
    return "\n".join(parts)


def main() -> int:
    default_out = Path(__file__).resolve().parent / "src" / "stage_ui_art.generated.h"
    parser = argparse.ArgumentParser(
        description="Generate stage_ui_art.generated.h from a 2x2 Nagi pose sheet."
    )
    parser.add_argument(
        "--source",
        required=True,
        type=Path,
        help="Path to the 2x2 source pose image.",
    )
    parser.add_argument(
        "--out",
        default=default_out,
        type=Path,
        help="Output C header path (default: src/stage_ui_art.generated.h).",
    )
    args = parser.parse_args()

    im = Image.open(args.source).convert("RGB")
    w, h = im.size
    half_w, half_h = w // 2, h // 2
    boxes = [
        (MARGIN_OUTER, MARGIN_OUTER, half_w - MARGIN_MID, half_h - MARGIN_MID),
        (half_w + MARGIN_MID, MARGIN_OUTER, w - MARGIN_OUTER, half_h - MARGIN_MID),
        (MARGIN_OUTER, half_h + MARGIN_MID, half_w - MARGIN_MID, h - MARGIN_OUTER),
        (half_w + MARGIN_MID, half_h + MARGIN_MID, w - MARGIN_OUTER, h - MARGIN_OUTER),
    ]

    encoded = []
    total_bytes = 0
    for (name, enum_name), box in zip(POSES, boxes):
        pal, comp = encode_pose(im.crop(box))
        encoded.append((name, enum_name, pal, comp))
        pose_bytes = len(comp) + len(pal) * 3
        total_bytes += pose_bytes
        print(
            f"pose {name:8s}: rle={len(comp):5d} B + pal={len(pal) * 3} B = {pose_bytes:5d} B"
        )

    header_text = generate_header(encoded)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(header_text, encoding="ascii", newline="\n")
    print(
        f"wrote {args.out} ({total_bytes} payload bytes, {total_bytes / 1024:.1f} KiB)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
