/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The anti-diagonal schedule that the encoder and the decoder both dispatch their macroblock and
// deblocking passes with. It is not part of ITU-T Rec. H.264. It is the way this driver gets the
// dependency order of clause 8.7 without an assumption about which thread groups of one dispatch are
// resident together, which D3D11 does not promise (the encoder's audit finding A11).
#pragma once
#include <stdint.h>

namespace bc250h264 {

// One dispatch of the Waves schedule: the macroblock rows [first, last] that have a macroblock on the
// anti-diagonal t, and whether t has any at all. The shader takes mbx = t - 2 * mby, so a row belongs
// to t when that mbx is inside the picture: mby <= t / 2 for mbx >= 0, and 2 * mby >= t + 1 - widthMb
// for mbx <= widthMb - 1. Every macroblock therefore appears in exactly one dispatch, the one of its
// own t, and each of the three neighbours the filter writes into - (mbx-1, mby), (mbx, mby-1) and
// (mbx+1, mby-1) - has a smaller t, so it was filtered in an earlier dispatch. That is the whole
// dependency argument, and DeblockWaveCount says how many dispatches it takes.
struct DeblockWave {
    uint32_t first = 0;
    uint32_t last = 0;
    bool any = false;
};
inline uint32_t DeblockWaveCount(uint32_t widthMb, uint32_t heightMb)
{
    return (widthMb == 0 || heightMb == 0) ? 0u : widthMb + 2u * heightMb - 2u;
}
inline DeblockWave DeblockWaveRows(uint32_t t, uint32_t widthMb, uint32_t heightMb)
{
    DeblockWave out;
    if (widthMb == 0 || heightMb == 0) {
        return out;
    }
    const uint32_t deficit = (t + 1u > widthMb) ? (t + 1u - widthMb) : 0u;
    const uint32_t first = (deficit + 1u) / 2u;
    const uint32_t last = (t / 2u < heightMb - 1u) ? (t / 2u) : (heightMb - 1u);
    if (first > last) {
        return out;
    }
    out.first = first;
    out.last = last;
    out.any = true;
    return out;
}

} // namespace bc250h264
