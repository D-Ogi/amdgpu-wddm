#!/usr/bin/env bash
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Run from the repository root or pass both HLSL paths.
set -euo pipefail

if (( $# > 2 )); then
    echo "Usage: bash run.sh [patched.hlsl [baseline.hlsl]]" >&2
    exit 2
fi
root=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cp -- "${1:-$root/../src/vrs_map.hlsl}" "$work/patch.hlsl"
if (( $# == 2 )); then
    cp -- "$2" "$work/base.hlsl"
else
    base=dc73bf7ececf5c024f98674b499bb315f0980d79
    git -C "$root" show "$base:experiments/vrs-street/src/vrs_map.hlsl" > "$work/base.hlsl" || {
        echo "Missing the original shader. Pass the current and original HLSL files as arguments." >&2
        exit 1
    }
fi

cd "$work"
"${CXX:-c++}" -std=c++17 -O2 -Wall -shared -fPIC "$root/dispatch.cpp" -l:libvulkan.so.1 -o dispatch.so
dxc --version
compile() {
    local prefix=$1 entry
    shift
    for entry in "$@"; do
        dxc -nologo -WX -O3 -spirv -fspv-target-env=vulkan1.1 -fvk-use-dx-layout \
            -fvk-t-shift 4 0 -fvk-u-shift 6 0 -T cs_6_0 -E "$entry" \
            -Fo "$prefix.$entry.spv" "$prefix.hlsl"
        spirv-val --target-env vulkan1.1 "$prefix.$entry.spv"
    done
}

# Check the uninstrumented kernels first.
compile base Classify ExpandDetail
compile patch Probe Classify ExpandDetail
python3 -B "$root/check.py" base patch

# Instrument temporary copies only. Never use these shaders for timing.
python3 -B "$root/instrument.py" base.hlsl counted_base.hlsl
python3 -B "$root/instrument.py" patch.hlsl counted_patch.hlsl
compile counted_base Classify ExpandDetail
compile counted_patch Probe Classify ExpandDetail
python3 -B "$root/count.py" counted_base counted_patch
