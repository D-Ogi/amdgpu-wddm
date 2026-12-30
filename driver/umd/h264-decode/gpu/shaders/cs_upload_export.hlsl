// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Thin single-dispatch NV12 upload-to-surface export shader (4 pixels per thread).
//
// Reads packed unpadded planar 4:2:0 bytes (Y, then Cb, then Cr) from a dynamic raw SRV
// buffer (t0) and writes typed UINT NV12 plane UAVs (u0 = R8_UINT luma, u1 = R8G8_UINT
// interleaved chroma). Handles both 4-pixel-aligned macroblock widths and non-multiple-of-4
// edge widths cleanly.

cbuffer UploadExportConstants : register(b0)
{
    uint gWidth;
    uint gHeight;
    uint gCbOffset;
    uint gCrOffset;
};

ByteAddressBuffer srcPlanes : register(t0);
RWTexture2DArray<uint> outLuma : register(u0);
RWTexture2DArray<uint2> outChroma : register(u1);

[numthreads(8, 8, 1)]
void CSUploadExport(uint3 tid : SV_DispatchThreadID)
{
    const uint x0 = tid.x * 4u;
    const uint y = tid.y;
    if (x0 >= gWidth || y >= gHeight) return;

    // Luma: 1 dword load -> up to 4 R8_UINT UAV stores.
    const uint yByteOff = y * gWidth + x0;
    const uint yAligned = yByteOff & ~3u;
    const uint yShift = (yByteOff & 3u) * 8u;
    uint yWord = srcPlanes.Load(yAligned);
    if (yShift != 0u) {
        const uint yNext = (yAligned + 4u < gCbOffset) ? srcPlanes.Load(yAligned + 4u) : 0u;
        yWord = (yWord >> yShift) | (yNext << (32u - yShift));
    }
    const uint remY = gWidth - x0;
    outLuma[uint3(x0, y, 0u)] = yWord & 0xFFu;
    if (remY > 1u) outLuma[uint3(x0 + 1u, y, 0u)] = (yWord >> 8u) & 0xFFu;
    if (remY > 2u) outLuma[uint3(x0 + 2u, y, 0u)] = (yWord >> 16u) & 0xFFu;
    if (remY > 3u) outLuma[uint3(x0 + 3u, y, 0u)] = (yWord >> 24u) & 0xFFu;

    // Chroma: 1 Cb dword + 1 Cr dword -> up to 4 R8G8_UINT UAV stores.
    const uint cw = gWidth >> 1u;
    const uint ch = gHeight >> 1u;
    if (x0 < cw && y < ch) {
        const uint cByteOff = y * cw + x0;
        const uint cAligned = cByteOff & ~3u;
        const uint cShift = (cByteOff & 3u) * 8u;
        const uint cPlaneBytes = (cw * ch + 3u) & ~3u;
        const uint cbAddr = gCbOffset + cAligned;
        const uint crAddr = gCrOffset + cAligned;
        uint cbWord = srcPlanes.Load(cbAddr);
        uint crWord = srcPlanes.Load(crAddr);
        if (cShift != 0u) {
            const uint cbNext = (cAligned + 4u < cPlaneBytes) ? srcPlanes.Load(cbAddr + 4u) : 0u;
            const uint crNext = (cAligned + 4u < cPlaneBytes) ? srcPlanes.Load(crAddr + 4u) : 0u;
            cbWord = (cbWord >> cShift) | (cbNext << (32u - cShift));
            crWord = (crWord >> cShift) | (crNext << (32u - cShift));
        }
        const uint remC = cw - x0;
        outChroma[uint3(x0, y, 0u)] = uint2(cbWord & 0xFFu, crWord & 0xFFu);
        if (remC > 1u) outChroma[uint3(x0 + 1u, y, 0u)] = uint2((cbWord >> 8u) & 0xFFu, (crWord >> 8u) & 0xFFu);
        if (remC > 2u) outChroma[uint3(x0 + 2u, y, 0u)] = uint2((cbWord >> 16u) & 0xFFu, (crWord >> 16u) & 0xFFu);
        if (remC > 3u) outChroma[uint3(x0 + 3u, y, 0u)] = uint2((cbWord >> 24u) & 0xFFu, (crWord >> 24u) & 0xFFu);
    }
}
