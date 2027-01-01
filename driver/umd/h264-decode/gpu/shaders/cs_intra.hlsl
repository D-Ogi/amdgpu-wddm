// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The intra pass of the compute decoder. One thread group reconstructs one macroblock of one
// anti-diagonal: I_PCM, Intra_4x4, Intra_16x16 with its chroma, and a concealed macroblock.
//
// The pass planner (gpu/passes.cpp) sends this shader one dispatch for each anti-diagonal that holds
// such a macroblock. Group g of the dispatch takes the macroblock at
//   mby = gFirstRow + g,  mbx = gWave - 2 * mby,
// which is the schedule of h264/compute_schedule.h. Every neighbour this shader reads lies on a lower
// anti-diagonal, so the dispatch boundary before this one is the whole synchronisation this pass needs:
//   left      (mbx - 1, mby)      has t = gWave - 1
//   top       (mbx, mby - 1)      has t = gWave - 2
//   top right (mbx + 1, mby - 1)  has t = gWave - 1
//   top left  (mbx - 1, mby - 1)  has t = gWave - 3
//
// The coefficients this shader reads are already scaled: the CPU side does the entropy decoding, the
// inverse scanning, the dequantisation of clause 8.5.9 and the DC transforms of clauses 8.5.10 and
// 8.5.11. What is left on the GPU is the inverse 4x4 transform of clause 8.5.12.2, the addition to the
// prediction and the clip of clause 8.5.14.
//
// A plane is a byte address buffer with the stride of the picture and no padding, so it has the layout
// the CPU reference uses, and the readback compares without a copy. A byte store to such a buffer is a
// read, a change and a write, so two threads that write two bytes of one dword would lose one of them.
// This shader never stores one byte: a 4x4 block row is four bytes, and every one of them starts at a
// multiple of four, because a block starts at a multiple of four in x and the stride is a multiple of
// four. One thread of each row therefore packs the row and stores it as a dword.
#include "h264_norm.hlsli"
#include "h264_intra.hlsli"
#include "dec_constants.hlsli"

// The reconstructed samples of the 4x4 block in hand, before they are packed and stored.
groupshared int gBlock[16];
// The residual of one 8x8 block. Unlike the 4x4 transform, the 8x8 one is too much arithmetic to
// repeat in every thread, and it needs two passes with a barrier between them, so it is shared.
groupshared int gBlock8[64];

// --- the macroblock record, 32 bytes, as syntax/records.h lays it out ------------------------------
struct MbRec {
    uint kind;
    uint flags;
    uint intra16Mode;
    uint chromaMode;
    uint cbp;
    uint qpY;
    uint neighbours;
    uint intraModes0;
    uint intraModes1;
    uint codedMask;
    uint coeffOffset;
};

MbRec LoadMbRec(uint a)
{
    const uint base = gOffMbs + a * 32u;
    const uint w0 = bufUpload.Load(base);
    const uint w1 = bufUpload.Load(base + 4u);
    const uint w2 = bufUpload.Load(base + 8u);
    MbRec r;
    r.kind = w0 & 0xFFu;
    r.flags = (w0 >> 8u) & 0xFFu;
    r.intra16Mode = (w0 >> 16u) & 0xFFu;
    r.chromaMode = (w0 >> 24u) & 0xFFu;
    r.cbp = w1 & 0xFFu;
    r.qpY = (w1 >> 8u) & 0xFFu;
    r.neighbours = (w2 >> 16u) & 0xFFu;
    r.intraModes0 = bufUpload.Load(base + 12u);
    r.intraModes1 = bufUpload.Load(base + 16u);
    r.codedMask = bufUpload.Load(base + 20u);
    r.coeffOffset = bufUpload.Load(base + 24u);
    return r;
}

// MbRecord::kind
static const uint kMbIntra4x4 = 0u;
static const uint kMbIntra8x8 = 1u;
static const uint kMbIntra16x16 = 2u;
static const uint kMbIntraPcm = 3u;
static const uint kMbInter = 4u;
static const uint kMbConcealed = 5u;
// MbRecord::neighbours
static const uint kIntraAvailA = 1u; // left
static const uint kIntraAvailB = 2u; // top
static const uint kIntraAvailC = 4u; // top right
static const uint kIntraAvailD = 8u; // top left

// The stored coefficients of block b, the same derivation as Coeffs() of the CPU reference: the blocks
// with stored residual come in order, sixteen values each. The result is a byte offset in bufUpload, or
// 0 when the block has no residual, which `Coded` reports separately.
bool Coded(MbRec r, uint b) { return (r.codedMask & (1u << b)) != 0u; }
uint CoeffAddr(MbRec r, uint b)
{
    const uint before = countbits(r.codedMask & ((1u << b) - 1u));
    return gOffCoeffs + (r.coeffOffset + before * 16u) * 2u;
}
// One stored coefficient, a signed 16 bit value.
int Coeff(uint addr, uint i)
{
    const uint a = addr + i * 2u;
    const uint w = bufUpload.Load(a & ~3u) >> ((a & 2u) << 3u);
    return int(w << 16u) >> 16; // sign extension through the top of the dword
}

// --- plane access ---------------------------------------------------------------------------------
uint LoadY(uint x, uint y) { return CurByteY(y * gLumaStride + x); }
uint LoadC(uint c, uint x, uint y) { return CurByteC(c, y * gChromaStride + x); }

// Stores the four samples of row `row` of gBlock at (x0, y0), as one dword. The caller must have
// synchronised the group, so that gBlock holds the whole block.
void StoreBlockRow(uint plane, uint x0, uint y0, uint row)
{
    const uint v = PackBytes(uint(gBlock[row * 4u + 0u]), uint(gBlock[row * 4u + 1u]),
                             uint(gBlock[row * 4u + 2u]), uint(gBlock[row * 4u + 3u]));
    if (plane == 0u) CurStoreY((y0 + row) * gLumaStride + x0, v);
    else CurStoreC(plane - 1u, (y0 + row) * gChromaStride + x0, v);
}

// The inverse 4x4 transform of clause 8.5.12.2 and the addition of clause 8.5.14, for one sample.
// `pred` is the prediction of the sample at (x, y) of the block. Thread tid holds sample
// (tid & 3, tid >> 2). The transform needs the whole block, so every thread runs the whole transform.
// That is sixteen times the arithmetic of a shared result, and it needs no barrier inside the block.
// One result variable and one return: fxc cannot prove that a function with more than one return
// assigns its result, and then the code generation fails (the same defect the encoder records in
// mft-h264/shaders/cs_mb.hlsl).
int AddResidualSample(MbRec r, uint b, int pred, uint x, uint y)
{
    int v = pred;
    if (Coded(r, b)) {
        int d[16];
        uint i;
        const uint addr = CoeffAddr(r, b);
        for (i = 0u; i < 16u; ++i) d[i] = Coeff(addr, i);
        Inverse4x4(d);
        v = pred + ((d[y * 4u + x] + 32) >> 6);
    }
    return int(Clip255(v));
}

// --- I_PCM, clause 8.3.5 --------------------------------------------------------------------------
// The samples are 384 bytes at MbRecord::coeffOffset: Y, then Cb, then Cr. Thread tid stores the dwords
// tid, tid + 16, ... of each plane, so the sixteen threads cover all of them.
void DoPcm(MbRec r, uint mbx, uint mby, uint tid)
{
    const uint src = gOffPcm + r.coeffOffset;
    // Luma: 16 rows of 16 bytes, which is 64 dwords. Each of the sixteen threads takes four of them.
    for (uint k = tid; k < 64u; k += 16u) {
        const uint row = k >> 2u, col = (k & 3u) * 4u;
        CurStoreY((mby * 16u + row) * gLumaStride + mbx * 16u + col,
                  bufUpload.Load(src + row * 16u + col));
    }
    // Chroma: 8 rows of 8 bytes for each component, which is 16 dwords each, one for each thread.
    const uint crow = tid >> 1u, ccol = (tid & 1u) * 4u;
    const uint caddr = (mby * 8u + crow) * gChromaStride + mbx * 8u + ccol;
    CurStoreC(0u, caddr, bufUpload.Load(src + 256u + crow * 8u + ccol));
    CurStoreC(1u, caddr, bufUpload.Load(src + 320u + crow * 8u + ccol));
}

// --- a concealed macroblock -----------------------------------------------------------------------
// The co-located samples of the conceal surface, or mid grey when the picture has none. The surface is
// not one of the reference surfaces of the inter pass: the decoder picks it separately, so it has its
// own offset in the constants rather than an index in the surface table.
void DoConceal(uint mbx, uint mby, uint tid)
{
    const bool haveRef = gOffConceal != kRefAbsent;
    const uint grey = PackBytes(128u, 128u, 128u, 128u);
    uint k;
    for (k = tid; k < 64u; k += 16u) {
        const uint row = k >> 2u, col = (k & 3u) * 4u;
        const uint y = mby * 16u + row, x = mbx * 16u + col;
        uint v = grey;
        if (haveRef) {
            v = PackBytes(uint(RefY(gOffConceal, int(x), int(y))),
                          uint(RefY(gOffConceal, int(x + 1u), int(y))),
                          uint(RefY(gOffConceal, int(x + 2u), int(y))),
                          uint(RefY(gOffConceal, int(x + 3u), int(y))));
        }
        CurStoreY(y * gLumaStride + x, v);
    }
    const uint crow = tid >> 1u, ccol = (tid & 1u) * 4u;
    const uint cy = mby * 8u + crow, cx = mbx * 8u + ccol;
    const uint caddr = cy * gChromaStride + cx;
    uint vcb = grey, vcr = grey;
    if (haveRef) {
        vcb = PackBytes(uint(RefC(gOffConceal, 0u, int(cx), int(cy))),
                        uint(RefC(gOffConceal, 0u, int(cx + 1u), int(cy))),
                        uint(RefC(gOffConceal, 0u, int(cx + 2u), int(cy))),
                        uint(RefC(gOffConceal, 0u, int(cx + 3u), int(cy))));
        vcr = PackBytes(uint(RefC(gOffConceal, 1u, int(cx), int(cy))),
                        uint(RefC(gOffConceal, 1u, int(cx + 1u), int(cy))),
                        uint(RefC(gOffConceal, 1u, int(cx + 2u), int(cy))),
                        uint(RefC(gOffConceal, 1u, int(cx + 3u), int(cy))));
    }
    CurStoreC(0u, caddr, vcb);
    CurStoreC(1u, caddr, vcr);
}

// --- Intra_4x4, clause 8.3.1 ----------------------------------------------------------------------
// The sixteen blocks run in order, because a block predicts from the reconstructed samples of the
// blocks before it. The group synchronises after each block.
void DoIntra4x4(MbRec r, uint mbx, uint mby, uint tid)
{
    const uint x = tid & 3u, y = tid >> 2u;
    const bool availA = (r.neighbours & kIntraAvailA) != 0u;
    const bool availB = (r.neighbours & kIntraAvailB) != 0u;
    const bool availC = (r.neighbours & kIntraAvailC) != 0u;
    const bool availD = (r.neighbours & kIntraAvailD) != 0u;

    for (uint blk = 0u; blk < 16u; ++blk) {
        const uint bx = kBlk4x4X[blk], by = kBlk4x4Y[blk];
        const uint x0 = mbx * 16u + bx * 4u, y0 = mby * 16u + by * 4u;
        const bool left = bx > 0u || availA;
        const bool top = by > 0u || availB;
        const bool corner = (bx > 0u && by > 0u) || (bx == 0u && by > 0u && availA) ||
                            (by == 0u && bx > 0u && availB) || (bx == 0u && by == 0u && availD);
        bool topRight;
        if (by == 0u) topRight = (bx < 3u) ? availB : availC;
        else topRight = bx < 3u && blk != 3u && blk != 11u;

        int t[9];
        int l[5];
        uint k;
        t[0] = corner ? int(LoadY(x0 - 1u, y0 - 1u)) : 0;
        l[0] = t[0]; // p[-1,-1] is element 0 of both arrays, as the reference sets it
        for (k = 0u; k < 4u; ++k) t[1u + k] = top ? int(LoadY(x0 + k, y0 - 1u)) : 0;
        for (k = 4u; k < 8u; ++k) t[1u + k] = top ? (topRight ? int(LoadY(x0 + k, y0 - 1u)) : t[4]) : 0;
        for (k = 0u; k < 4u; ++k) l[1u + k] = left ? int(LoadY(x0 - 1u, y0 + k)) : 0;

        const uint mode = ((blk < 8u ? r.intraModes0 : r.intraModes1) >> ((blk & 7u) * 4u)) & 15u;
        const int pred = PredIntra4x4(mode, t, l, top, left, int(x), int(y));
        gBlock[tid] = AddResidualSample(r, blk, pred, x, y);
        GroupMemoryBarrierWithGroupSync();
        if (tid < 4u) StoreBlockRow(0u, x0, y0, tid);
        DeviceMemoryBarrierWithGroupSync();
    }
}

// --- Intra_8x8, clause 8.3.2 ----------------------------------------------------------------------
// The four 8x8 blocks run in order, because a block predicts from the reconstructed samples of the
// blocks before it. A block takes the reference sample filtering of clause 8.3.2.2.1 first.
//
// The coefficients of an 8x8 block are 64 values in raster order at the first 4x4 slot of the block,
// and the syntax layer sets all four mask bits of that slot, so Coded and CoeffAddr take blk = b8 * 4
// and need no change for this transform.
void DoIntra8x8(MbRec r, uint mbx, uint mby, uint tid)
{
    const bool availA = (r.neighbours & kIntraAvailA) != 0u;
    const bool availB = (r.neighbours & kIntraAvailB) != 0u;
    const bool availC = (r.neighbours & kIntraAvailC) != 0u;
    const bool availD = (r.neighbours & kIntraAvailD) != 0u;
    // Thread tid takes the four samples of row tid / 2, columns (tid & 1) * 4 to that plus three,
    // which is one dword of the plane.
    const uint row = tid >> 1u, col = (tid & 1u) * 4u;

    for (uint b8 = 0u; b8 < 4u; ++b8) {
        const uint bx = b8 & 1u, by = b8 >> 1u;
        const uint x0 = mbx * 16u + bx * 8u, y0 = mby * 16u + by * 8u;
        const bool left = bx > 0u || availA;
        const bool top = by > 0u || availB;
        const bool corner = b8 == 3u || (b8 == 0u && availD) || (b8 == 1u && availB) || (b8 == 2u && availA);
        // p[x,-1] for x = 8 to 15 comes from the macroblock above (block 0), the one above right
        // (block 1), this macroblock (block 2, already reconstructed), and never for block 3.
        const bool topRight = (b8 == 0u) ? availB : (b8 == 1u) ? availC : (b8 == 2u);

        int t[17];
        int l[9];
        uint k;
        t[0] = corner ? int(LoadY(x0 - 1u, y0 - 1u)) : 0;
        l[0] = t[0]; // p[-1,-1] is element 0 of both arrays, as the reference sets it
        for (k = 0u; k < 16u; ++k) {
            t[1u + k] = top ? int(LoadY(x0 + ((k < 8u || topRight) ? k : 7u), y0 - 1u)) : 0;
        }
        for (k = 0u; k < 8u; ++k) l[1u + k] = left ? int(LoadY(x0 - 1u, y0 + k)) : 0;
        FilterIntra8x8Refs(top, left, topRight, corner, t, l);

        // The residual, once for the group: the rows, then the columns, then clause 8.5.14.
        const bool coded = Coded(r, b8 * 4u);
        if (coded) {
            const uint addr = CoeffAddr(r, b8 * 4u);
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

        const uint mode = (r.intraModes0 >> (b8 * 4u)) & 15u;
        uint packed = 0u;
        for (k = 0u; k < 4u; ++k) {
            const uint sx = col + k;
            int v = PredIntra8x8(mode, t, l, top, left, int(sx), int(row));
            if (coded) v += (gBlock8[row * 8u + sx] + 32) >> 6;
            packed |= (uint(Clip255(v)) & 0xFFu) << (k * 8u);
        }
        // Every thread owns one dword of the plane, so the store needs no packing by another thread.
        // The barrier before it protects gBlock8, which the next block overwrites.
        GroupMemoryBarrierWithGroupSync();
        CurStoreY((y0 + row) * gLumaStride + x0 + col, packed);
        DeviceMemoryBarrierWithGroupSync();
    }
}

// --- Intra_16x16, clause 8.3.3 --------------------------------------------------------------------
// The prediction reads only the samples around the macroblock, so the sixteen blocks have no order
// between them. One barrier for each block is still needed, because the group shares gBlock.
void DoIntra16x16(MbRec r, uint mbx, uint mby, uint tid)
{
    const uint x = tid & 3u, y = tid >> 2u;
    const uint x0 = mbx * 16u, y0 = mby * 16u;
    const bool left = (r.neighbours & kIntraAvailA) != 0u;
    const bool top = (r.neighbours & kIntraAvailB) != 0u;
    const bool corner = (r.neighbours & kIntraAvailD) != 0u;

    int t[17];
    int l[17];
    uint k;
    t[0] = corner ? int(LoadY(x0 - 1u, y0 - 1u)) : 0;
    l[0] = t[0];
    for (k = 0u; k < 16u; ++k) {
        t[1u + k] = top ? int(LoadY(x0 + k, y0 - 1u)) : 0;
        l[1u + k] = left ? int(LoadY(x0 - 1u, y0 + k)) : 0;
    }

    for (uint blk = 0u; blk < 16u; ++blk) {
        const uint bx = kBlk4x4X[blk] * 4u, by = kBlk4x4Y[blk] * 4u;
        const int pred = PredIntra16x16(r.intra16Mode, t, l, top, left, int(bx + x), int(by + y));
        gBlock[tid] = AddResidualSample(r, blk, pred, x, y);
        GroupMemoryBarrierWithGroupSync();
        if (tid < 4u) StoreBlockRow(0u, x0 + bx, y0 + by, tid);
        DeviceMemoryBarrierWithGroupSync();
    }
}

// --- the chroma of an intra macroblock, clause 8.3.4 ----------------------------------------------
void DoIntraChroma(MbRec r, uint mbx, uint mby, uint tid)
{
    const uint x = tid & 3u, y = tid >> 2u;
    const bool left = (r.neighbours & kIntraAvailA) != 0u;
    const bool top = (r.neighbours & kIntraAvailB) != 0u;
    const bool corner = (r.neighbours & kIntraAvailD) != 0u;
    const uint x0 = mbx * 8u, y0 = mby * 8u;

    for (uint c = 0u; c < 2u; ++c) {
        int t[9];
        int l[9];
        uint k;
        t[0] = corner ? int(LoadC(c, x0 - 1u, y0 - 1u)) : 0;
        l[0] = t[0];
        for (k = 0u; k < 8u; ++k) {
            t[1u + k] = top ? int(LoadC(c, x0 + k, y0 - 1u)) : 0;
            l[1u + k] = left ? int(LoadC(c, x0 - 1u, y0 + k)) : 0;
        }
        for (uint b = 0u; b < 4u; ++b) {
            const uint xO = (b & 1u) * 4u, yO = (b >> 1u) * 4u;
            const int pred = PredIntraChroma(r.chromaMode, t, l, top, left, int(xO + x), int(yO + y));
            gBlock[tid] = AddResidualSample(r, 16u + c * 4u + b, pred, x, y);
            GroupMemoryBarrierWithGroupSync();
            if (tid < 4u) StoreBlockRow(1u + c, x0 + xO, y0 + yO, tid);
            DeviceMemoryBarrierWithGroupSync();
        }
    }
}

[numthreads(16, 1, 1)]
void CSIntra(uint3 gid : SV_GroupID, uint tid : SV_GroupIndex)
{
    const uint mby = gFirstRow + gid.x;
    const uint mbx = gWave - 2u * mby;
    // The test is the same for every thread of the group, so either all of them return or none does.
    // A barrier below would hang if one thread of a group left before it.
    if (mby >= gHeightMbs || mbx >= gWidthMbs) return;

    const MbRec r = LoadMbRec(mby * gWidthMbs + mbx);
    if (r.kind == kMbIntraPcm) {
        DoPcm(r, mbx, mby, tid);
    } else if (r.kind == kMbConcealed) {
        DoConceal(mbx, mby, tid);
    } else if (r.kind == kMbIntra4x4) {
        DoIntra4x4(r, mbx, mby, tid);
        DoIntraChroma(r, mbx, mby, tid);
    } else if (r.kind == kMbIntra8x8) {
        DoIntra8x8(r, mbx, mby, tid);
        DoIntraChroma(r, mbx, mby, tid);
    } else if (r.kind == kMbIntra16x16) {
        DoIntra16x16(r, mbx, mby, tid);
        DoIntraChroma(r, mbx, mby, tid);
    }
    // An inter macroblock belongs to a pass this shader does not hold. The planner refuses a picture
    // with a macroblock kind that no pass covers, so reaching this point means the kind is another
    // pass's work.
}
