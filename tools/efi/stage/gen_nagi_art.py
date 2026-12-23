#!/usr/bin/env python3
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
"""Generate embedded Nagi reactive portraits, idle frames, and full-body pan strips for bc250-stage.

Reads the 2x2 normal pose sheet, 2x2 holiday pose sheet, 4 pixel-locked idle
frames, and full-body standing portraits; quantizes poses and strips to
per-asset 128-color FASTOCTREE palettes and the 4 idle frames to a single
shared 128-color FASTOCTREE palette (index 0 fixed to canvas bg); encodes each
with PackBits-style byte RLE; verifies round-trip decoding; and writes a C
header suitable for freestanding UEFI builds.

Usage:
    python tools/efi/stage/gen_nagi_art.py --source <poses-2x2.jpg> \
        --fullbody <fullbody.jpg> \
        --holiday-fullbody <holiday-fullbody.jpg> \
        --holiday-poses <holiday-poses-2x2.jpg> \
        --idle-frames <f1.png> <f2.png> <f3.png> <f4.png> \
        --out tools/efi/stage/src/stage_ui_art.generated.h
"""
from __future__ import annotations

import argparse
from pathlib import Path
from PIL import Image

TARGET_SIZE = 192
FULLBODY_W = 192
FULLBODY_H = 432
PALETTE_COLORS = 128
BG_RGB = (0x0E, 0x13, 0x1D)
HOLIDAY_BG_RGB = (0x16, 0x0D, 0x12)
MARGIN_OUTER = 14
MARGIN_MID = 10
SNAP_THRESH = 8
HOLIDAY_SNAP_THRESH = 10
HOLIDAY_QUAD_INSET = 2
BBOX_THRESH = 14
IDLE_FRAME_COUNT = 4

POSES = (
    ("default", "NAGI_POSE_DEFAULT"),
    ("security", "NAGI_POSE_SECURITY"),
    ("caution", "NAGI_POSE_CAUTION"),
    ("power", "NAGI_POSE_POWER"),
)

HOLIDAY_POSES = (
    ("default", "NAGI_HOLIDAY_POSE_DEFAULT"),
    ("security", "NAGI_HOLIDAY_POSE_SECURITY"),
    ("caution", "NAGI_HOLIDAY_POSE_CAUTION"),
    ("power", "NAGI_HOLIDAY_POSE_POWER"),
)


def snap_bg(
    img: Image.Image, bg_rgb: tuple[int, int, int] = BG_RGB, thresh: int = SNAP_THRESH
) -> Image.Image:
    """Snap near-background pixels to exact bg_rgb for clean RLE runs."""
    px = img.load()
    iw, ih = img.size
    for y in range(ih):
        for x in range(iw):
            r, g, b = px[x, y]
            if (
                abs(r - bg_rgb[0]) <= thresh
                and abs(g - bg_rgb[1]) <= thresh
                and abs(b - bg_rgb[2]) <= thresh
            ):
                px[x, y] = bg_rgb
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


def quantize_and_rle(
    img: Image.Image,
    target_w: int,
    target_h: int,
    bg_rgb: tuple[int, int, int] = BG_RGB,
    snap_thresh: int = SNAP_THRESH,
) -> tuple[list[tuple[int, int, int]], bytes]:
    """Resize to target_w x target_h, snap near-BG pixels, quantize to 128 colors, and RLE-encode."""
    c = img.resize((target_w, target_h), Image.Resampling.LANCZOS)
    c = snap_bg(c, bg_rgb=bg_rgb, thresh=snap_thresh)

    q = c.quantize(
        colors=PALETTE_COLORS - 1,
        method=Image.Quantize.FASTOCTREE,
        dither=Image.Dither.NONE,
    )
    raw_pal = q.getpalette()[: (PALETTE_COLORS - 1) * 3]
    pal = [bg_rgb] + [
        (raw_pal[i], raw_pal[i + 1], raw_pal[i + 2])
        for i in range(0, len(raw_pal), 3)
    ]
    while len(pal) < PALETTE_COLORS:
        pal.append(bg_rgb)

    pal_img = Image.new("P", (1, 1))
    flat_pal: list[int] = []
    for r, g, b in pal:
        flat_pal.extend([r, g, b])
    while len(flat_pal) < 768:
        flat_pal.extend(bg_rgb)
    pal_img.putpalette(flat_pal)

    mapped = c.quantize(palette=pal_img, dither=Image.Dither.NONE)
    raw = bytes(mapped.getdata())
    expected = target_w * target_h
    if len(raw) != expected:
        raise ValueError(f"unexpected pixel count: {len(raw)}")
    if any(b >= PALETTE_COLORS for b in raw):
        raise ValueError("quantized pixel index out of 128-color range")

    comp = rle_encode(raw)
    dec = rle_decode(comp, expected)
    if dec != raw:
        raise ValueError("RLE round-trip mismatch")
    return pal, comp


def encode_pose(panel: Image.Image) -> tuple[list[tuple[int, int, int]], bytes]:
    """Quantize one 192x192 pose to 128 colors (index 0 = BG_RGB) and RLE-encode."""
    return quantize_and_rle(panel, TARGET_SIZE, TARGET_SIZE, bg_rgb=BG_RGB)


def frame_fullbody(
    img: Image.Image, bg_rgb: tuple[int, int, int] = BG_RGB
) -> Image.Image:
    """Crop horizontal excess around the full-body subject and preserve exact 192:432 aspect ratio
    with clean top/bottom bg_rgb padding so head and barefoot toes are framed inside the strip."""
    w, h = img.size
    px = img.load()
    min_x, min_y, max_x, max_y = w, h, 0, 0
    for y in range(h):
        for x in range(w):
            r, g, b = px[x, y]
            if (
                abs(r - bg_rgb[0]) > BBOX_THRESH
                or abs(g - bg_rgb[1]) > BBOX_THRESH
                or abs(b - bg_rgb[2]) > BBOX_THRESH
            ):
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y
    if min_x >= max_x or min_y >= max_y:
        return Image.new("RGB", (FULLBODY_W, FULLBODY_H), bg_rgb)

    subj_w = max_x - min_x + 1
    subj_h = max_y - min_y + 1
    pad_top = max(12, int(round(subj_h * 0.045)))
    pad_bot = max(12, int(round(subj_h * 0.045)))
    crop_h = subj_h + pad_top + pad_bot
    # Match exact FULLBODY_W:FULLBODY_H aspect ratio without clipping subject width.
    crop_w = int(round(crop_h * FULLBODY_W / FULLBODY_H))
    min_crop_w = int(round(subj_w * 1.12))
    if crop_w < min_crop_w:
        crop_w = min_crop_w
        crop_h = int(round(crop_w * FULLBODY_H / FULLBODY_W))

    cx = (min_x + max_x) / 2.0
    x0 = int(round(cx - crop_w / 2.0))
    y0 = min_y - pad_top
    extra_h = crop_h - (subj_h + pad_top + pad_bot)
    if extra_h > 0:
        y0 -= extra_h // 2

    canvas = Image.new("RGB", (crop_w, crop_h), bg_rgb)
    src_x0 = max(0, x0)
    src_y0 = max(0, y0)
    src_x1 = min(w, x0 + crop_w)
    src_y1 = min(h, y0 + crop_h)
    if src_x1 > src_x0 and src_y1 > src_y0:
        region = img.crop((src_x0, src_y0, src_x1, src_y1))
        canvas.paste(region, (src_x0 - x0, src_y0 - y0))
    return canvas


def encode_fullbody(
    img: Image.Image, bg_rgb: tuple[int, int, int] = BG_RGB
) -> tuple[list[tuple[int, int, int]], bytes]:
    """Frame, resize to 192x432, quantize to 128 colors (index 0 = bg_rgb), and RLE-encode."""
    framed = frame_fullbody(img, bg_rgb=bg_rgb)
    return quantize_and_rle(framed, FULLBODY_W, FULLBODY_H, bg_rgb=bg_rgb)


def encode_holiday_pose(panel: Image.Image) -> tuple[list[tuple[int, int, int]], bytes]:
    """Quantize one 192x192 holiday pose to 128 colors (index 0 = #160D12) and RLE-encode."""
    return quantize_and_rle(
        panel,
        TARGET_SIZE,
        TARGET_SIZE,
        bg_rgb=HOLIDAY_BG_RGB,
        snap_thresh=HOLIDAY_SNAP_THRESH,
    )


def encode_idle_frames(
    frames: list[Image.Image],
    bg_rgb: tuple[int, int, int] = BG_RGB,
    snap_thresh: int = SNAP_THRESH,
) -> tuple[list[tuple[int, int, int]], list[bytes]]:
    """Quantize 4 pixel-locked idle frames to 192x192 using ONE shared 128-color
    FASTOCTREE palette (index 0 = bg_rgb) and RLE-encode each frame."""
    if len(frames) != IDLE_FRAME_COUNT:
        raise ValueError(f"expected {IDLE_FRAME_COUNT} idle frames, got {len(frames)}")

    resized = [
        snap_bg(
            im.resize((TARGET_SIZE, TARGET_SIZE), Image.Resampling.LANCZOS),
            bg_rgb=bg_rgb,
            thresh=snap_thresh,
        )
        for im in frames
    ]

    # Build a combined strip so FASTOCTREE derives a single shared palette across all 4 frames.
    strip = Image.new("RGB", (TARGET_SIZE * IDLE_FRAME_COUNT, TARGET_SIZE), bg_rgb)
    for idx, im in enumerate(resized):
        strip.paste(im, (idx * TARGET_SIZE, 0))

    q = strip.quantize(
        colors=PALETTE_COLORS - 1,
        method=Image.Quantize.FASTOCTREE,
        dither=Image.Dither.NONE,
    )
    raw_pal = q.getpalette()[: (PALETTE_COLORS - 1) * 3]
    pal = [bg_rgb] + [
        (raw_pal[i], raw_pal[i + 1], raw_pal[i + 2])
        for i in range(0, len(raw_pal), 3)
    ]
    while len(pal) < PALETTE_COLORS:
        pal.append(bg_rgb)

    pal_img = Image.new("P", (1, 1))
    flat_pal: list[int] = []
    for r, g, b in pal:
        flat_pal.extend([r, g, b])
    while len(flat_pal) < 768:
        flat_pal.extend(bg_rgb)
    pal_img.putpalette(flat_pal)

    expected = TARGET_SIZE * TARGET_SIZE
    encoded_frames: list[bytes] = []
    for im in resized:
        mapped = im.quantize(palette=pal_img, dither=Image.Dither.NONE)
        raw = bytes(mapped.getdata())
        if len(raw) != expected:
            raise ValueError(f"unexpected idle frame pixel count: {len(raw)}")
        if any(b >= PALETTE_COLORS for b in raw):
            raise ValueError("quantized idle pixel index out of 128-color range")
        comp = rle_encode(raw)
        dec = rle_decode(comp, expected)
        if dec != raw:
            raise ValueError("idle frame RLE round-trip mismatch")
        encoded_frames.append(comp)

    return pal, encoded_frames


def encode_blank(
    w: int, h: int, bg_rgb: tuple[int, int, int]
) -> tuple[list[tuple[int, int, int]], bytes]:
    """Fallback solid bg_rgb asset when an optional source image is omitted."""
    pal = [bg_rgb] * PALETTE_COLORS
    comp = rle_encode(bytes(w * h))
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
    encoded: list[tuple[str, str, list[tuple[int, int, int]], bytes]],
    holiday_encoded: list[tuple[str, str, list[tuple[int, int, int]], bytes]],
    idle_frames: tuple[list[tuple[int, int, int]], list[bytes]],
    fullbody: tuple[list[tuple[int, int, int]], bytes],
    holiday_fullbody: tuple[list[tuple[int, int, int]], bytes],
) -> str:
    idle_pal, idle_comps = idle_frames
    fb_pal, fb_comp = fullbody
    hfb_pal, hfb_comp = holiday_fullbody
    parts = [
        # The generated file stands in the area of the EFI loader, so it carries the licensor and
        # the additional terms of LICENSE-EFI-TPM.md, as every file of ours there does.
        "/* Copyright (c) 2026 D-Ogi */",
        "/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */",
        "/*",
        " * Embedded 192x192 Nagi reactive portraits, 4-frame Setup idle animation,",
        " * 4-pose F9 Holiday reactive portraits, and 192x432 full-body pan strips",
        " * for the BC-250 stage GOP UI.",
        " * Generated by tools/efi/stage/gen_nagi_art.py - do not edit by hand.",
        " *",
        " * Each asset uses a 128-color RGB palette (index 0 = canvas bg) and PackBits-style",
        " * byte RLE: bit7=1 repeats next byte ((hdr & 0x7F) + 3) times; bit7=0 copies",
        " * (hdr + 1) literal bytes.",
        " */",
        "#ifndef STAGE_UI_ART_GENERATED_H",
        "#define STAGE_UI_ART_GENERATED_H",
        "",
        f"#define NAGI_FULLBODY_W\t\t{FULLBODY_W}u",
        f"#define NAGI_FULLBODY_H\t\t{FULLBODY_H}u",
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

    for name, _enum_name, pal, comp in holiday_encoded:
        parts.append(
            f"static const unsigned char nagi_holiday_pal_{name}[{PALETTE_COLORS}][3] = {{"
        )
        parts.append(format_palette(pal))
        parts.append("};")
        parts.append("")
        parts.append(
            f"static const unsigned char nagi_holiday_rle_{name}[{len(comp)}] = {{"
        )
        parts.append(format_byte_array(comp))
        parts.append("};")
        parts.append("")

    parts.append(
        "static const struct nagi_pose_art nagi_holiday_pose_table[NAGI_HOLIDAY_POSE_COUNT] = {"
    )
    for name, enum_name, _pal, comp in holiday_encoded:
        parts.append(
            f"\t[{enum_name}] = {{ nagi_holiday_pal_{name}, nagi_holiday_rle_{name}, {len(comp)}u }},"
        )
    parts.append("};")
    parts.append("")

    parts.append(
        f"static const unsigned char nagi_idle_pal[{PALETTE_COLORS}][3] = {{"
    )
    parts.append(format_palette(idle_pal))
    parts.append("};")
    parts.append("")
    for idx, comp in enumerate(idle_comps):
        parts.append(
            f"static const unsigned char nagi_idle_rle_{idx}[{len(comp)}] = {{"
        )
        parts.append(format_byte_array(comp))
        parts.append("};")
        parts.append("")
    parts.append(
        "static const struct nagi_pose_art nagi_idle_table[NAGI_IDLE_FRAMES] = {"
    )
    for idx, comp in enumerate(idle_comps):
        parts.append(
            f"\t[{idx}u] = {{ nagi_idle_pal, nagi_idle_rle_{idx}, {len(comp)}u }},"
        )
    parts.append("};")
    parts.append("")

    for sym, pal, comp in (
        ("nagi_fullbody", fb_pal, fb_comp),
        ("nagi_holiday_fullbody", hfb_pal, hfb_comp),
    ):
        parts.append(f"static const unsigned char {sym}_pal[{PALETTE_COLORS}][3] = {{")
        parts.append(format_palette(pal))
        parts.append("};")
        parts.append("")
        parts.append(f"static const unsigned char {sym}_rle[{len(comp)}] = {{")
        parts.append(format_byte_array(comp))
        parts.append("};")
        parts.append("")
        parts.append(
            f"static const struct nagi_pose_art {sym}_art = "
            f"{{ {sym}_pal, {sym}_rle, {len(comp)}u }};"
        )
        parts.append("")

    parts.append("#endif")
    parts.append("")
    return "\n".join(parts)


def main() -> int:
    default_out = Path(__file__).resolve().parent / "src" / "stage_ui_art.generated.h"
    parser = argparse.ArgumentParser(
        description="Generate stage_ui_art.generated.h from Nagi pose sheets, idle frames, and full-body strips."
    )
    parser.add_argument(
        "--source",
        required=True,
        type=Path,
        help="Path to the 2x2 normal source pose image.",
    )
    parser.add_argument(
        "--fullbody",
        default=None,
        type=Path,
        help="Optional path to the full-body standing portrait for Loading Screen pan.",
    )
    parser.add_argument(
        "--holiday-fullbody",
        default=None,
        type=Path,
        help="Optional path to the full-body Holiday Easter Egg portrait.",
    )
    parser.add_argument(
        "--holiday-poses",
        default=None,
        type=Path,
        help="Optional path to the 2x2 Holiday reactive pose sheet (4 equal quadrants on #160D12).",
    )
    parser.add_argument(
        "--idle-frames",
        nargs=IDLE_FRAME_COUNT,
        default=None,
        type=Path,
        metavar=("F1", "F2", "F3", "F4"),
        help="Optional paths to 4 pixel-locked idle animation frames on #0E131D.",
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
            f"pose {name:8s}    : rle={len(comp):5d} B + pal={len(pal) * 3:3d} B = {pose_bytes:5d} B"
        )

    holiday_encoded = []
    if args.holiday_poses is not None:
        him = Image.open(args.holiday_poses).convert("RGB")
        hw, hh = him.size
        hhw, hhh = hw // 2, hh // 2
        m = HOLIDAY_QUAD_INSET
        hboxes = [
            (m, m, hhw - m, hhh - m),
            (hhw + m, m, hw - m, hhh - m),
            (m, hhh + m, hhw - m, hh - m),
            (hhw + m, hhh + m, hw - m, hh - m),
        ]
        for (name, enum_name), box in zip(HOLIDAY_POSES, hboxes):
            pal, comp = encode_holiday_pose(him.crop(box))
            holiday_encoded.append((name, enum_name, pal, comp))
            pose_bytes = len(comp) + len(pal) * 3
            total_bytes += pose_bytes
            print(
                f"holiday {name:8s} : rle={len(comp):5d} B + pal={len(pal) * 3:3d} B = {pose_bytes:5d} B"
            )
    else:
        for name, enum_name in HOLIDAY_POSES:
            pal, comp = encode_blank(TARGET_SIZE, TARGET_SIZE, HOLIDAY_BG_RGB)
            holiday_encoded.append((name, enum_name, pal, comp))
            pose_bytes = len(comp) + len(pal) * 3
            total_bytes += pose_bytes
            print(
                f"holiday {name:8s} : rle={len(comp):5d} B + pal={len(pal) * 3:3d} B = {pose_bytes:5d} B (blank)"
            )

    if args.idle_frames is not None:
        idle_imgs = [Image.open(p).convert("RGB") for p in args.idle_frames]
        idle_pal, idle_comps = encode_idle_frames(idle_imgs)
    else:
        idle_pal = [BG_RGB] * PALETTE_COLORS
        idle_comps = [rle_encode(bytes(TARGET_SIZE * TARGET_SIZE))] * IDLE_FRAME_COUNT
    idle_rle_sum = sum(len(c) for c in idle_comps)
    idle_bytes = idle_rle_sum + len(idle_pal) * 3
    total_bytes += idle_bytes
    for idx, comp in enumerate(idle_comps):
        print(f"idle frame {idx}     : rle={len(comp):5d} B (shared pal)")
    print(
        f"idle total (4f)  : rle={idle_rle_sum:5d} B + pal={len(idle_pal) * 3:3d} B = {idle_bytes:5d} B"
    )

    if args.fullbody is not None:
        fb_pal, fb_comp = encode_fullbody(
            Image.open(args.fullbody).convert("RGB"), bg_rgb=BG_RGB
        )
    else:
        fb_pal, fb_comp = encode_blank(FULLBODY_W, FULLBODY_H, BG_RGB)
    fb_bytes = len(fb_comp) + len(fb_pal) * 3
    total_bytes += fb_bytes
    print(
        f"fullbody         : rle={len(fb_comp):5d} B + pal={len(fb_pal) * 3:3d} B = {fb_bytes:5d} B ({FULLBODY_W}x{FULLBODY_H})"
    )

    if args.holiday_fullbody is not None:
        hfb_pal, hfb_comp = encode_fullbody(
            Image.open(args.holiday_fullbody).convert("RGB"), bg_rgb=HOLIDAY_BG_RGB
        )
    else:
        hfb_pal, hfb_comp = encode_blank(FULLBODY_W, FULLBODY_H, HOLIDAY_BG_RGB)
    hfb_bytes = len(hfb_comp) + len(hfb_pal) * 3
    total_bytes += hfb_bytes
    print(
        f"holiday_fullbody : rle={len(hfb_comp):5d} B + pal={len(hfb_pal) * 3:3d} B = {hfb_bytes:5d} B ({FULLBODY_W}x{FULLBODY_H})"
    )

    header_text = generate_header(
        encoded,
        holiday_encoded,
        (idle_pal, idle_comps),
        (fb_pal, fb_comp),
        (hfb_pal, hfb_comp),
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(header_text, encoding="ascii", newline="\n")
    print(
        f"wrote {args.out} ({total_bytes} payload bytes, {total_bytes / 1024:.1f} KiB)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
