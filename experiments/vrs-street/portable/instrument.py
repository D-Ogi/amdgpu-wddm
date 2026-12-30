# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Instrument the two known HLSL sources in a temporary directory."""

from pathlib import Path
import re
import sys

source = Path(sys.argv[1]).read_text()
for symbol, function in (("depth", "readZ"), ("hdr", "readColor")):
    # Both versions use simple texture subscripts. Refuse unhandled forms.
    pattern = r"\b" + symbol + r"\s*\[([^\[\]]+)\]"
    source, sites = re.subn(pattern, function + r"(\1)", source)
    print(f"{sys.argv[1]} - {sites} {symbol} lookup sites")
    if not sites or re.search(r"\b" + symbol + r"\s*(\.\w|\[)", source):
        raise SystemExit(f"Unsupported texture access for {symbol}")

pos = source.index(";", source.index("candidates : register(u0)")) + 1
# Counters are grouped by input tile. With 8x8 tiles, the current shaders
# perform far fewer than 65536 reads per texture per input tile.
helpers = """
void countRead(uint2 pos, uint add) {
    uint2 group = pos / tileSize;
    group.x += 2 * ((sizePx.x + tileSize - 1) / tileSize);
    InterlockedAdd(candidates[group], add);
}
float readZ(uint2 pos) { countRead(pos, 65536); return depth[pos]; }
float4 readColor(uint2 pos) { countRead(pos, 1); return hdr[pos]; }
"""
Path(sys.argv[2]).write_text(source[:pos] + helpers + source[pos:])
