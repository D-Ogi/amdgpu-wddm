#!/usr/bin/env bash
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Run from the repository root. DXC must be on PATH.
set -euo pipefail

src=experiments/vrs-street/src
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
dxc --version
compile() {
    local source=$1 profile=$2 entry=$3
    dxc -nologo -WX -O3 -T "$profile" -E "$entry" -Fo "$work/$entry.dxil" "$src/$source.hlsl"
    printf "%s %s %s bytes\n" "$entry" "$profile" "$(wc -c < "$work/$entry.dxil")"
    if command -v dxv >/dev/null; then
        dxv "$work/$entry.dxil"
        echo
    fi
}
for name in Probe Classify ExpandDetail; do compile vrs_map cs_6_0 "$name"; done
compile vrs_observe vs_6_4 VS_WorldScene
compile vrs_observe ps_6_4 PS_Observe
# The Windows build uses FXC for these two shaders. This checks the
# same HLSL with DXC and does not replace the SM 5.0 build.
for name in PS_BloomBlurH PS_BloomBlurV; do
    compile shaders_post_concert ps_6_0 "$name"
done
