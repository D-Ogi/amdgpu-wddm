// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The inter pass of the compute decoder: clause 8.4.2 for a P or B macroblock. One thread group takes
// one macroblock of the picture, and a group whose macroblock is not inter returns at once.
//
// This pass needs no anti-diagonal schedule. Inter prediction reads reference pictures and never a
// neighbour of the macroblock it writes, so every inter macroblock of a picture is independent and the
// planner gives the whole pass one dispatch. The intra and deblocking passes run after it, and the
// dispatch boundary separates them.
//
// The three steps of clause 8.4.2 for each of the sixteen 4x4 blocks: the prediction of each reference
// list (8.4.2.2), the weighted combination of the two (8.4.2.3), and the residual (8.5.12 or 8.5.13).
// The residual comes last and over the whole macroblock, because the transform is 4x4 or 8x8 and the
// 8x8 case crosses the 4x4 block boundaries the prediction uses.
#include "h264_norm.hlsli"
#include "dec_constants.hlsli"

// The prediction of the macroblock, before the residual. Luma is 16 by 16 and each chroma plane 8 by 8.
groupshared int gPredY[256];
groupshared int gPredC[2][64];
// The residual of one 8x8 block, as in the intra pass.
groupshared int gBlock8[64];

// MbRecord::kind and MbRecord::flags
static const uint kMbInter = 4u;
static const uint kMbTransform8x8 = 1u;
// MbMotion::refIdx uses -1 for a list this partition does not use, and refSurface this value for a
// surface that is not there. It is 0x7F and not 0xFF: DXVA marks an unused reference with bPicEntry
// 0xFF, whose Index7Bits are 127, and syntax/params.h keeps that value.
static const uint kNoSurface = 0x7Fu;

// SliceRecord::weightMode, as syntax/records.h declares it.
static const uint kWeightDefault = 0u;
static const uint kWeightExplicit = 1u;
static const uint kWeightImplicit = 2u;

struct InterMb {
    uint kind;
    uint flags;
    uint slice;
    uint codedMask;
    uint coeffOffset;
};

InterMb LoadInterMb(uint a)
{
    const uint base = gOffMbs + a * 32u;
    const uint w0 = bufUpload.Load(base);
    InterMb m;
    m.kind = w0 & 0xFFu;
    m.flags = (w0 >> 8u) & 0xFFu;
    m.slice = bufUpload.Load(base + 8u) & 0xFFFFu;
    m.codedMask = bufUpload.Load(base + 20u);
    m.coeffOffset = bufUpload.Load(base + 24u);
    return m;
}

bool Coded(InterMb m, uint b) { return (m.codedMask & (1u << b)) != 0u; }
uint CoeffAddr(InterMb m, uint b)
{
    const uint before = countbits(m.codedMask & ((1u << b) - 1u));
    return gOffCoeffs + (m.coeffOffset + before * 16u) * 2u;
}
int Coeff(uint addr, uint i)
{
    const uint a = addr + i * 2u;
    const uint w = bufUpload.Load(a & ~3u) >> ((a & 2u) << 3u);
    return int(w << 16u) >> 16;
}

// MbMotion is 144 bytes: mv[2][16][2] as int16 at 0, refSurface[2][4] at 128, refIdx[2][4] at 136.
int MotionMv(uint a, uint list, uint blk, uint comp)
{
    const uint addr = gOffMotion + a * 144u + list * 64u + blk * 4u + comp * 2u;
    const uint w = bufUpload.Load(addr & ~3u) >> ((addr & 2u) << 3u);
    return int(w << 16u) >> 16;
}
uint MotionRefSurface(uint a, uint list, uint part)
{
    const uint addr = gOffMotion + a * 144u + 128u + list * 4u + part;
    return (bufUpload.Load(addr & ~3u) >> ((addr & 3u) << 3u)) & 0xFFu;
}
int MotionRefIdx(uint a, uint list, uint part)
{
    const uint addr = gOffMotion + a * 144u + 136u + list * 4u + part;
    const uint b = (bufUpload.Load(addr & ~3u) >> ((addr & 3u) << 3u)) & 0xFFu;
    return int(b << 24u) >> 24;
}

// --- the slice record, for the weighted prediction of clause 8.4.2.3 ------------------------------
// SliceRecord, 784 bytes. The byte map, counted off the declaration in syntax/records.h:
//   0 sliceType, 1 disableDeblockingFilterIdc, 2 filterOffsetA, 3 filterOffsetB, 4 weightMode,
//   5 lumaLog2Wd, 6 chromaLog2Wd, 7 chromaQpIndexOffset, 8 secondChromaQpIndexOffset,
//   9 to 11 reserved, 12 implicitOffset (a dword), 16 weights[2][32][3][2] of int16.
// Count the bytes before implicitOffset rather than assuming: nine named bytes and three reserved
// put it at 12, and a first version of this file read it at 8. Byte 8 is zero in most streams, so
// every stream but the two with implicit weighted biprediction agreed anyway.
uint SliceByte(uint slice, uint offset)
{
    const uint addr = gOffSlices + slice * 784u + offset;
    return (bufUpload.Load(addr & ~3u) >> ((addr & 3u) << 3u)) & 0xFFu;
}
uint SliceWeightMode(uint slice) { return SliceByte(slice, 4u); }
int SliceLog2Wd(uint slice, uint comp) { return int(SliceByte(slice, comp != 0u ? 6u : 5u)); }
uint SliceImplicitOffset(uint slice) { return bufUpload.Load(gOffSlices + slice * 784u + 12u); }

// weights[list][refIdx][comp][which]: which 0 is the weight and 1 the offset.
int SliceWeight(uint slice, uint list, uint refIdx, uint comp, uint which)
{
    const uint addr = gOffSlices + slice * 784u + 16u +
                      ((list * 32u + refIdx) * 3u + comp) * 4u + which * 2u;
    const uint w = bufUpload.Load(addr & ~3u) >> ((addr & 2u) << 3u);
    return int(w << 16u) >> 16;
}
int ImplicitWeight(uint slice, uint r0, uint r1)
{
    const uint addr = gOffWeights + (SliceImplicitOffset(slice) + r0 * 32u + r1) * 2u;
    const uint w = bufUpload.Load(addr & ~3u) >> ((addr & 2u) << 3u);
    return int(w << 16u) >> 16;
}

// Clause 8.4.2.3. `flags` bit 0 is predFlagL0 and bit 1 predFlagL1. comp is 0 for luma, 1 for Cb and
// 2 for Cr. One result variable and one return, as h264_norm.hlsli explains.
int Weighted(uint slice, int a, int b, uint flags, int refIdx0, int refIdx1, uint comp)
{
    const uint mode = SliceWeightMode(slice);
    int result;
    if (flags == 3u && mode == kWeightImplicit) {
        // Clause 8.4.2.3.1 with logWD 5 and both offsets 0.
        const int w1 = ImplicitWeight(slice, uint(refIdx0), uint(refIdx1));
        result = int(Clip255((a * (64 - w1) + b * w1 + 32) >> 6));
    } else if (mode != kWeightExplicit) {
        // Clause 8.4.2.3.1, the default: the average of the two, or the one list in use.
        result = (flags == 3u) ? ((a + b + 1) >> 1) : ((flags == 1u) ? a : b);
    } else if (flags == 3u) {
        // Clause 8.4.2.3.2, both lists.
        const int logWD = SliceLog2Wd(slice, comp);
        const int w0 = SliceWeight(slice, 0u, uint(refIdx0), comp, 0u);
        const int o0 = SliceWeight(slice, 0u, uint(refIdx0), comp, 1u);
        const int w1 = SliceWeight(slice, 1u, uint(refIdx1), comp, 0u);
        const int o1 = SliceWeight(slice, 1u, uint(refIdx1), comp, 1u);
        result = int(Clip255(((a * w0 + b * w1 + (1 << logWD)) >> (logWD + 1)) + ((o0 + o1 + 1) >> 1)));
    } else {
        // Clause 8.4.2.3.2, one list.
        const int logWD = SliceLog2Wd(slice, comp);
        const uint l = (flags == 1u) ? 0u : 1u;
        const int v = (l != 0u) ? b : a;
        const uint r = (l != 0u) ? uint(refIdx1) : uint(refIdx0);
        const int w = SliceWeight(slice, l, r, comp, 0u);
        const int o = SliceWeight(slice, l, r, comp, 1u);
        if (logWD >= 1) result = int(Clip255(((v * w + (1 << (logWD - 1))) >> logWD) + o));
        else result = int(Clip255(v * w + o));
    }
    return result;
}

// --- the reference pictures -----------------------------------------------------------------------
// The byte offset of a surface's luma plane, or kRefAbsent. kNoSurface is refused here and not only
// left out of the table, so that this agrees with Surface() of the CPU reference even when a picture
// fills all 128 slots: that function refuses the index whatever the table holds.
uint RefBase(uint surface)
{
    if (surface >= 128u || surface == kNoSurface) return kRefAbsent;
    return bufRefTable.Load(surface * 4u);
}

// RefY and RefC, the clamped sample accessors, are in dec_constants.hlsli with the bindings they read.

[numthreads(16, 1, 1)]
void CSInter(uint3 gid : SV_GroupID, uint tid : SV_GroupIndex)
{
    const uint a = gid.x;
    // Uniform for the group, so either every thread leaves or none does and no barrier below hangs.
    if (a >= gWidthMbs * gHeightMbs) return;
    const InterMb m = LoadInterMb(a);
    if (m.kind != kMbInter) return;

    const uint mbx = a % gWidthMbs, mby = a / gWidthMbs;

    // The prediction. Thread tid takes 4x4 block tid, which is one of the sixteen blocks of the
    // clause 6.4.3 scan, and the chroma 2x2 block under it.
    {
        const uint blk = tid;
        const uint bx = kBlk4x4X[blk] * 4u, by = kBlk4x4Y[blk] * 4u;
        // The partition a block belongs to, which carries the reference indices.
        const uint part = (kBlk4x4Y[blk] >> 1u) * 2u + (kBlk4x4X[blk] >> 1u);
        const int refIdx0 = MotionRefIdx(a, 0u, part);
        const int refIdx1 = MotionRefIdx(a, 1u, part);
        uint flags = 0u;
        uint base0 = kRefAbsent, base1 = kRefAbsent;
        bool missing = false;
        if (refIdx0 >= 0) {
            flags |= 1u;
            base0 = RefBase(MotionRefSurface(a, 0u, part));
            if (base0 == kRefAbsent) missing = true;
        }
        if (refIdx1 >= 0) {
            flags |= 2u;
            base1 = RefBase(MotionRefSurface(a, 1u, part));
            if (base1 == kRefAbsent) missing = true;
        }
        // A block with no usable reference predicts mid grey, as the CPU reference does.
        const bool usable = flags != 0u && !missing;

        const int mvx0 = MotionMv(a, 0u, blk, 0u), mvy0 = MotionMv(a, 0u, blk, 1u);
        const int mvx1 = MotionMv(a, 1u, blk, 0u), mvy1 = MotionMv(a, 1u, blk, 1u);

        uint sx, sy;
        for (sy = 0u; sy < 4u; ++sy) {
            for (sx = 0u; sx < 4u; ++sx) {
                int v0 = 128, v1 = 128;
                if (usable && (flags & 1u) != 0u) {
                    const int xi = int(mbx * 16u + bx + sx) + (mvx0 >> 2);
                    const int yi = int(mby * 16u + by + sy) + (mvy0 >> 2);
                    // Static bounds, so fxc unrolls this and every index of w is a constant.
                    int w[36];
                    int dx, dy;
                    for (dy = -2; dy <= 3; ++dy)
                        for (dx = -2; dx <= 3; ++dx)
                            w[(dy + 2) * 6 + (dx + 2)] = RefY(base0, xi + dx, yi + dy);
                    v0 = InterpLumaWindow(w, uint(mvx0) & 3u, uint(mvy0) & 3u);
                }
                if (usable && (flags & 2u) != 0u) {
                    const int xi = int(mbx * 16u + bx + sx) + (mvx1 >> 2);
                    const int yi = int(mby * 16u + by + sy) + (mvy1 >> 2);
                    int w[36];
                    int dx, dy;
                    for (dy = -2; dy <= 3; ++dy)
                        for (dx = -2; dx <= 3; ++dx)
                            w[(dy + 2) * 6 + (dx + 2)] = RefY(base1, xi + dx, yi + dy);
                    v1 = InterpLumaWindow(w, uint(mvx1) & 3u, uint(mvy1) & 3u);
                }
                gPredY[(by + sy) * 16u + bx + sx] =
                    usable ? Weighted(m.slice, v0, v1, flags, refIdx0, refIdx1, 0u) : 128;
            }
        }

        // Clause 8.4.2.2.2: the chroma 2x2 block under this luma block, with the vector in eighths.
        uint c;
        for (c = 0u; c < 2u; ++c) {
            for (sy = 0u; sy < 2u; ++sy) {
                for (sx = 0u; sx < 2u; ++sx) {
                    int v0 = 128, v1 = 128;
                    if (usable && (flags & 1u) != 0u) {
                        const int xi = int(mbx * 8u + bx / 2u + sx) + (mvx0 >> 3);
                        const int yi = int(mby * 8u + by / 2u + sy) + (mvy0 >> 3);
                        v0 = InterpChroma4(RefC(base0, c, xi, yi), RefC(base0, c, xi + 1, yi),
                                           RefC(base0, c, xi, yi + 1), RefC(base0, c, xi + 1, yi + 1),
                                           uint(mvx0) & 7u, uint(mvy0) & 7u);
                    }
                    if (usable && (flags & 2u) != 0u) {
                        const int xi = int(mbx * 8u + bx / 2u + sx) + (mvx1 >> 3);
                        const int yi = int(mby * 8u + by / 2u + sy) + (mvy1 >> 3);
                        v1 = InterpChroma4(RefC(base1, c, xi, yi), RefC(base1, c, xi + 1, yi),
                                           RefC(base1, c, xi, yi + 1), RefC(base1, c, xi + 1, yi + 1),
                                           uint(mvx1) & 7u, uint(mvy1) & 7u);
                    }
                    gPredC[c][(by / 2u + sy) * 8u + bx / 2u + sx] =
                        usable ? Weighted(m.slice, v0, v1, flags, refIdx0, refIdx1, 1u + c) : 128;
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // --- the luma residual and the store ----------------------------------------------------------
    if ((m.flags & kMbTransform8x8) != 0u) {
        uint b8;
        for (b8 = 0u; b8 < 4u; ++b8) {
            const uint bx = (b8 & 1u) * 8u, by = (b8 >> 1u) * 8u;
            const bool coded = Coded(m, b8 * 4u);
            if (coded) {
                const uint addr = CoeffAddr(m, b8 * 4u);
                uint k;
                for (k = tid; k < 64u; k += 16u) gBlock8[k] = Coeff(addr, k);
                GroupMemoryBarrierWithGroupSync();
                if (tid < 8u) {
                    int s[8];
                    for (k = 0u; k < 8u; ++k) s[k] = gBlock8[tid * 8u + k];
                    Inverse8(s);
                    for (k = 0u; k < 8u; ++k) gBlock8[tid * 8u + k] = s[k];
                }
                GroupMemoryBarrierWithGroupSync();
                if (tid < 8u) {
                    int s[8];
                    for (k = 0u; k < 8u; ++k) s[k] = gBlock8[k * 8u + tid];
                    Inverse8(s);
                    for (k = 0u; k < 8u; ++k) gBlock8[k * 8u + tid] = s[k];
                }
                GroupMemoryBarrierWithGroupSync();
            }
            // Thread tid takes row tid / 2 and one dword of it, as the Intra_8x8 pass does.
            const uint row = tid >> 1u, col = (tid & 1u) * 4u;
            uint packed = 0u;
            uint j;
            for (j = 0u; j < 4u; ++j) {
                const uint sx = col + j;
                int v = gPredY[(by + row) * 16u + bx + sx];
                if (coded) v += (gBlock8[row * 8u + sx] + 32) >> 6;
                packed |= (uint(Clip255(v)) & 0xFFu) << (j * 8u);
            }
            GroupMemoryBarrierWithGroupSync();
            CurStoreY((mby * 16u + by + row) * gLumaStride + mbx * 16u + bx + col, packed);
        }
    } else {
        // Thread tid takes 4x4 block tid, computes its four rows and stores each as one dword.
        const uint blk = tid;
        const uint bx = kBlk4x4X[blk] * 4u, by = kBlk4x4Y[blk] * 4u;
        const bool coded = Coded(m, blk);
        int d[16];
        uint i;
        for (i = 0u; i < 16u; ++i) d[i] = 0;
        if (coded) {
            const uint addr = CoeffAddr(m, blk);
            for (i = 0u; i < 16u; ++i) d[i] = Coeff(addr, i);
            Inverse4x4(d);
        }
        uint row;
        for (row = 0u; row < 4u; ++row) {
            uint packed = 0u;
            for (i = 0u; i < 4u; ++i) {
                int v = gPredY[(by + row) * 16u + bx + i];
                if (coded) v += (d[row * 4u + i] + 32) >> 6;
                packed |= (uint(Clip255(v)) & 0xFFu) << (i * 8u);
            }
            // A 4x4 block row is four bytes at a multiple of four, so this dword is this thread's.
            CurStoreY((mby * 16u + by + row) * gLumaStride + mbx * 16u + bx, packed);
        }
    }

    // --- the chroma residual and the store --------------------------------------------------------
    // Eight chroma 4x4 blocks, two planes of four. Thread tid takes block tid / 2 and two of its rows.
    {
        const uint cb = tid >> 1u;              // 0 to 7: plane cb / 4, block cb & 3
        const uint plane = cb >> 2u, b = cb & 3u;
        const uint bx = (b & 1u) * 4u, by = (b >> 1u) * 4u;
        const uint blk = 16u + plane * 4u + b;  // the slot of this block in codedMask
        const bool coded = Coded(m, blk);
        int d[16];
        uint i;
        for (i = 0u; i < 16u; ++i) d[i] = 0;
        if (coded) {
            const uint addr = CoeffAddr(m, blk);
            for (i = 0u; i < 16u; ++i) d[i] = Coeff(addr, i);
            Inverse4x4(d);
        }
        uint row;
        for (row = tid & 1u; row < 4u; row += 2u) {
            uint packed = 0u;
            for (i = 0u; i < 4u; ++i) {
                int v = gPredC[plane][(by + row) * 8u + bx + i];
                if (coded) v += (d[row * 4u + i] + 32) >> 6;
                packed |= (uint(Clip255(v)) & 0xFFu) << (i * 8u);
            }
            const uint addr = (mby * 8u + by + row) * gChromaStride + mbx * 8u + bx;
            CurStoreC(plane, addr, packed);
        }
    }
}
