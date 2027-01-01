// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The export pass of the compute decoder: one picture of the store into the NV12 surface of the
// runtime. It is the last pass of a frame, and the only one that writes something the decoder does not
// own.
//
// It is a dispatch and not a draw, which is a decision with a reason. The planned route was two draws
// into render target views of the two planes, and that works, but a draw brings the whole graphics
// state with it: the two programs, the targets, the viewport, the rasterizer, the blend and the depth
// state, and the topology. The decoder shares the device with an application and gives the state back
// with `RestoreContextState`, and what the engine was measured to restore is the compute state. A
// dispatch stays inside that. It also needs no second view of the store: the passes already bind it as
// an unordered access view, and this pass reads it through the same one.
//
// NV12 is two planes of one texture, so each plane is its own unordered access view with its own
// format: plane 0 as R8_UINT and plane 1 as R8G8_UINT. The views are UINT and not UNORM on purpose. A
// UNORM view would make this shader divide a sample by 255 and the hardware multiply it back, and the
// samples of a decoded picture have to come out byte for byte, so the typed UINT write puts the byte
// itself in the surface and leaves nothing to rounding.
//
// The array slice of the output surface is part of the view the caller makes, not of this shader, so
// the slice costs nothing here and a decoder writing slice 7 runs the same code as one writing slice 0.
#include "h264_norm.hlsli"
#include "dec_constants.hlsli"

// The two planes of the output surface. A view covers one array slice, so the shader addresses index 0
// of it.
RWTexture2DArray<uint> outLuma : register(u1);
RWTexture2DArray<uint2> outChroma : register(u2);

[numthreads(8, 8, 1)]
void CSExport(uint3 tid : SV_DispatchThreadID)
{
    const uint w = gWidthMbs * 16u, h = gHeightMbs * 16u;
    if (tid.x >= w || tid.y >= h) return;

    // The luma plane: one sample for each thread of the dispatch.
    outLuma[uint3(tid.x, tid.y, 0u)] = LoadByteRW(bufStore, gOffCur + tid.y * w + tid.x);

    // The chroma plane is half as wide and half as high, so a quarter of the threads write it. Cb and
    // Cr are two planes of the store and one interleaved plane of NV12, which is where they are
    // brought together.
    const uint cw = w >> 1u, ch = h >> 1u;
    if (tid.x < cw && tid.y < ch) {
        const uint plane = gOffCur + w * h;
        const uint a = plane + tid.y * cw + tid.x;
        outChroma[uint3(tid.x, tid.y, 0u)] = uint2(LoadByteRW(bufStore, a),
                                                   LoadByteRW(bufStore, a + cw * ch));
    }
}
