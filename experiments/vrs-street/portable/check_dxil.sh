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
    shift 3
    dxc -nologo -WX -O3 "$@" -T "$profile" -E "$entry" -Fo "$work/$entry.dxil" "$src/$source.hlsl"
    printf "%s %s %s bytes\n" "$entry" "$profile" "$(wc -c < "$work/$entry.dxil")"
    if command -v dxv >/dev/null; then
        dxv "$work/$entry.dxil"
        echo
    fi
}
# The renderer leaves t3 unbound on the simple D3D12 path. Check both
# versions so the test also detects a missing flare in the full composite.
check_world() {
    local source=$1 profile=$2 suffix=$3
    shift 3
    local full=PS_Composite_World$suffix simple=PS_Composite_WorldSimple$suffix
    compile "$source" "$profile" "$full" -Fc "$work/$full.ll" "$@"
    compile "$source" "$profile" "$simple" -Fc "$work/$simple.ll" "$@"
    # DXC lists the HLSL register just before the resource count.
    local textures='$3 == "texture" { print $2, $(NF-1) }'
    if [[ $(awk "$textures" "$work/$full.ll" | sort) != $'gTex0 t0\ngTex1 t1\ngTex2 t3' ||
          $(awk "$textures" "$work/$simple.ll" | sort) != $'gTex0 t0\ngTex1 t1' ]]; then
        echo "Unexpected texture bindings in the $profile composites" >&2
        exit 1
    fi
    if [[ $(grep -c 'call .*@dx.op.sample\.' "$work/$simple.ll") != 2 ]]; then
        echo "$simple must sample only HDR and bloom" >&2
        exit 1
    fi
}
check_world shaders_post_display ps_6_0 ""
check_world shaders_post_world_sm69 ps_6_8 _SM69 -enable-16bit-types
check_world shaders_post_world_sm69 ps_6_9 _SM69 -enable-16bit-types

for name in Probe Classify ExpandDetail; do compile vrs_map cs_6_0 "$name"; done
compile vrs_observe vs_6_4 VS_WorldScene
compile vrs_observe ps_6_4 PS_Observe
# The Windows build uses FXC for these two shaders. This checks the
# same HLSL with DXC and does not replace the SM 5.0 build.
for name in PS_BloomBlurH PS_BloomBlurV; do
    compile shaders_post_concert ps_6_0 "$name"
done
