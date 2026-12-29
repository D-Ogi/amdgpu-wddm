// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The deblocking pass of the compute decoder, clause 8.7. One thread group filters one macroblock of
// one anti-diagonal, in place on the reconstruction.
//
// The order of clause 8.7 is strict: a macroblock filters its own edges after its left and its top
// neighbour have filtered theirs, and edge e of a macroblock reads samples that edge e-1 has already
// changed. The anti-diagonal schedule of h264/compute_schedule.h gives the first part, because the
// left neighbour is on anti-diagonal t-1 and the top one on t-2. Two macroblocks of one anti-diagonal
// differ by (+2,-1), so the columns one of them writes, which reach three samples into its left
// neighbour, never reach the other. The edges inside a macroblock are the loop below, in order.
//
// A thread takes one line across the edge. For a vertical edge that line is a row, so the samples a
// thread writes are in its own row and no other thread of the group shares a dword with it: the thread
// changes the bytes in place. For a horizontal edge the line is a column, so the six samples a thread
// writes are each in a row it shares with the other fifteen threads. There the threads put their
// results in group-shared memory, and then one thread of each group of four packs four columns and
// stores a dword. Without that, two threads would read, change and write the same dword and one of the
// two results would be lost.
#include "h264_norm.hlsli"
#include "dec_constants.hlsli"

groupshared int gBs[16];      // the boundary strength of the sixteen lines of the edge in hand
groupshared int gOut[16][8];  // the filtered line of each thread, for the packed store

// MbRecord::kind, and MbRecord::neighbours
static const uint kMbIntraPcm = 3u;
static const uint kMbConcealed = 5u;
static const uint kFilterLeftEdge = 16u;
static const uint kFilterTopEdge = 32u;
static const uint kFilterInternalEdges = 64u;
static const uint kMbTransform8x8 = 1u;

// The fields of MbRecord (32 bytes) that this pass reads, and of SliceRecord (16 bytes of header).
struct DbMb {
    uint kind;
    uint flags;
    uint qpY;
    uint qpCb;
    uint qpCr;
    uint slice;
    uint neighbours;
    uint nonZeroLuma;
};

DbMb LoadMb(uint a)
{
    const uint base = gOffMbs + a * 32u;
    const uint w0 = bufUpload.Load(base);
    const uint w1 = bufUpload.Load(base + 4u);
    const uint w2 = bufUpload.Load(base + 8u);
    DbMb m;
    m.kind = w0 & 0xFFu;
    m.flags = (w0 >> 8u) & 0xFFu;
    m.qpY = (w1 >> 8u) & 0xFFu;
    m.qpCb = (w1 >> 16u) & 0xFFu;
    m.qpCr = (w1 >> 24u) & 0xFFu;
    m.slice = w2 & 0xFFFFu;
    m.neighbours = (w2 >> 16u) & 0xFFu;
    m.nonZeroLuma = bufUpload.Load(base + 28u);
    return m;
}

// SliceRecord: disable_deblocking_filter_idc is byte 1, and the two offsets are bytes 2 and 3, signed.
int SliceOffsetA(uint slice)
{
    const uint w = bufUpload.Load(gOffSlices + slice * 784u);
    return int(w << 8u) >> 24; // byte 2, sign extended
}
int SliceOffsetB(uint slice)
{
    const uint w = bufUpload.Load(gOffSlices + slice * 784u);
    return int(w) >> 24; // byte 3, sign extended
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
    return int(b << 24u) >> 24; // signed, -1 means no reference
}

bool IsIntraKind(uint kind) { return kind <= kMbIntraPcm; }

// Raster 4x4 position inside the macroblock to luma4x4BlkIdx, the inverse of the clause 6.4.3 scan.
uint RasterToBlkIdx(uint r)
{
    const uint x = r & 3u, y = r >> 2u;
    return (y >> 1u) * 8u + (x >> 1u) * 4u + (y & 1u) * 2u + (x & 1u);
}

// Clause 8.7.2.1 for frame macroblocks. (pa, pb) and (qa, qb) are macroblock addresses with raster 4x4
// positions inside them. One result variable and one return, for the reason h264_norm.hlsli gives.
int BoundaryStrength(uint pa, uint pb, uint qa, uint qb, bool mbEdge, DbMb P, DbMb Q)
{
    int result = 0;
    const uint pi = RasterToBlkIdx(pb), qi = RasterToBlkIdx(qb);
    if (IsIntraKind(P.kind) || IsIntraKind(Q.kind)) {
        result = mbEdge ? 4 : 3;
    } else if (((P.nonZeroLuma >> pi) & 1u) != 0u || ((Q.nonZeroLuma >> qi) & 1u) != 0u) {
        result = 2;
    } else {
        // The pictures each block references, as a set of up to two, with the vectors that go with them.
        const uint pp = (pb >> 3u) * 2u + ((pb & 3u) >> 1u);
        const uint qp = (qb >> 3u) * 2u + ((qb & 3u) >> 1u);
        uint aPic[2] = {0u, 0u};
        uint bPic[2] = {0u, 0u};
        int aMv[2][2] = {{0, 0}, {0, 0}};
        int bMv[2][2] = {{0, 0}, {0, 0}};
        int an = 0, bn = 0;
        uint l;
        for (l = 0u; l < 2u; ++l) {
            if (MotionRefIdx(pa, l, pp) >= 0) {
                aPic[an] = MotionRefSurface(pa, l, pp);
                aMv[an][0] = MotionMv(pa, l, pi, 0u);
                aMv[an][1] = MotionMv(pa, l, pi, 1u);
                ++an;
            }
        }
        for (l = 0u; l < 2u; ++l) {
            if (MotionRefIdx(qa, l, qp) >= 0) {
                bPic[bn] = MotionRefSurface(qa, l, qp);
                bMv[bn][0] = MotionMv(qa, l, qi, 0u);
                bMv[bn][1] = MotionMv(qa, l, qi, 1u);
                ++bn;
            }
        }
        if (an != bn) {
            result = 1;
        } else if (an == 1) {
            if (aPic[0] != bPic[0]) {
                result = 1;
            } else {
                result = (abs(aMv[0][0] - bMv[0][0]) >= 4 || abs(aMv[0][1] - bMv[0][1]) >= 4) ? 1 : 0;
            }
        } else {
            // Two vectors each: the same two pictures in some order, or the strength is 1.
            const bool same = (aPic[0] == bPic[0] && aPic[1] == bPic[1]) ||
                              (aPic[0] == bPic[1] && aPic[1] == bPic[0]);
            const bool d00 = abs(aMv[0][0] - bMv[0][0]) >= 4 || abs(aMv[0][1] - bMv[0][1]) >= 4;
            const bool d11 = abs(aMv[1][0] - bMv[1][0]) >= 4 || abs(aMv[1][1] - bMv[1][1]) >= 4;
            const bool d01 = abs(aMv[0][0] - bMv[1][0]) >= 4 || abs(aMv[0][1] - bMv[1][1]) >= 4;
            const bool d10 = abs(aMv[1][0] - bMv[0][0]) >= 4 || abs(aMv[1][1] - bMv[0][1]) >= 4;
            if (!same) {
                result = 1;
            } else if (aPic[0] != aPic[1]) {
                if (aPic[0] == bPic[0]) result = (d00 || d11) ? 1 : 0;
                else result = (d01 || d10) ? 1 : 0;
            } else {
                // Both reference the same picture: either pairing within the limit is enough.
                result = ((d00 || d11) && (d01 || d10)) ? 1 : 0;
            }
        }
    }
    return result;
}

// --- plane access -----------------------------------------------------------------------------------
uint LoadY(int x, int y) { return CurByteY(uint(y) * gLumaStride + uint(x)); }
uint LoadC(uint c, int x, int y) { return CurByteC(c, uint(y) * gChromaStride + uint(x)); }

// Changes one byte in place. The caller must own the dword: every use below is on a line that belongs
// to one thread of the group, so no other thread reads, changes and writes the same dword.
void StoreByteY(int x, int y, uint value)
{
    const uint addr = uint(y) * gLumaStride + uint(x);
    const uint a = addr & ~3u, shift = (addr & 3u) << 3u;
    CurStoreY(a, (CurLoadY(a) & ~(0xFFu << shift)) | ((value & 0xFFu) << shift));
}
void StoreByteC(uint c, int x, int y, uint value)
{
    const uint addr = uint(y) * gChromaStride + uint(x);
    const uint a = addr & ~3u, shift = (addr & 3u) << 3u;
    CurStoreC(c, a, (CurLoadC(c, a) & ~(0xFFu << shift)) | ((value & 0xFFu) << shift));
}

[numthreads(16, 1, 1)]
void CSDeblock(uint3 gid : SV_GroupID, uint tid : SV_GroupIndex)
{
    const uint mby = gFirstRow + gid.x;
    const uint mbx = gWave - 2u * mby;
    // Uniform for the group, so either every thread leaves or none does, and no barrier below hangs.
    if (mby >= gHeightMbs || mbx >= gWidthMbs) return;

    const uint a = mby * gWidthMbs + mbx;
    const DbMb Q = LoadMb(a);
    if (Q.kind == kMbConcealed || (Q.neighbours & kFilterInternalEdges) == 0u) return;

    const int offA = SliceOffsetA(Q.slice), offB = SliceOffsetB(Q.slice);
    const int bx = int(mbx) * 16, by = int(mby) * 16;
    const int cx = int(mbx) * 8, cy = int(mby) * 8;

    for (uint dir = 0u; dir < 2u; ++dir) {
        for (uint e = 0u; e < 4u; ++e) {
            uint pa = a;
            bool skip = false;
            if (e == 0u) {
                const uint bit = (dir != 0u) ? kFilterTopEdge : kFilterLeftEdge;
                if ((Q.neighbours & bit) == 0u) skip = true;
                else pa = (dir != 0u) ? a - gWidthMbs : a - 1u;
            }
            if ((Q.flags & kMbTransform8x8) != 0u && (e & 1u) != 0u) skip = true;
            const DbMb P = LoadMb(pa);
            if (e == 0u && !skip && P.kind == kMbConcealed) skip = true;

            if (!skip) {
                // The boundary strength of this thread's line.
                const uint qb = (dir != 0u) ? e * 4u + tid / 4u : (tid / 4u) * 4u + e;
                uint pb;
                if (e == 0u) pb = (dir != 0u) ? 12u + tid / 4u : (tid / 4u) * 4u + 3u;
                else pb = (dir != 0u) ? (e - 1u) * 4u + tid / 4u : (tid / 4u) * 4u + e - 1u;
                gBs[tid] = BoundaryStrength(pa, pb, a, qb, e == 0u, P, Q);
                GroupMemoryBarrierWithGroupSync();

                // --- luma ---
                {
                    const int qPav = int((P.qpY + Q.qpY + 1u) >> 1u);
                    const int iA = clamp(qPav + offA, 0, 51), iB = clamp(qPav + offB, 0, 51);
                    const int bS = gBs[tid];
                    int s[8];
                    uint i;
                    for (i = 0u; i < 8u; ++i) {
                        const int d = int(i) - 4;
                        const int x = (dir != 0u) ? bx + int(tid) : bx + int(e) * 4 + d;
                        const int y = (dir != 0u) ? by + int(e) * 4 + d : by + int(tid);
                        s[i] = int(LoadY(x, y));
                    }
                    if (bS != 0) {
                        FilterEdge(s, uint(bS), kAlpha[iA], kBeta[iB],
                                   (bS < 4) ? kTc0[iA][bS - 1] : 0, false);
                    }
                    if (dir == 0u) {
                        // The line is a row of this thread, so the bytes belong to it alone.
                        if (bS != 0) {
                            for (i = 1u; i < 7u; ++i) {
                                const int d = int(i) - 4;
                                StoreByteY(bx + int(e) * 4 + d, by + int(tid), uint(s[i]));
                            }
                        }
                    } else {
                        // The line is a column, so the group packs the rows.
                        for (i = 0u; i < 8u; ++i) gOut[tid][i] = s[i];
                        GroupMemoryBarrierWithGroupSync();
                        // Six rows of sixteen samples: twenty-four dwords for sixteen threads.
                        for (uint j = tid; j < 24u; j += 16u) {
                            const uint row = j / 4u + 1u, col = (j & 3u) * 4u;
                            const int y = by + int(e) * 4 + int(row) - 4;
                            CurStoreY(uint(y) * gLumaStride + uint(bx) + col,
                                       PackBytes(uint(gOut[col + 0u][row]), uint(gOut[col + 1u][row]),
                                                 uint(gOut[col + 2u][row]), uint(gOut[col + 3u][row])));
                        }
                        DeviceMemoryBarrierWithGroupSync();
                    }
                }

                // --- chroma: edges 0 and 2 of luma are the chroma edges 0 and 4 in 4:2:0 ---
                if ((e & 1u) == 0u) {
                    for (uint c = 0u; c < 2u; ++c) {
                        const uint qPp = (c != 0u) ? P.qpCr : P.qpCb;
                        const uint qPq = (c != 0u) ? Q.qpCr : Q.qpCb;
                        const int qPav = int((qPp + qPq + 1u) >> 1u);
                        const int iA = clamp(qPav + offA, 0, 51), iB = clamp(qPav + offB, 0, 51);
                        const int ce = int(e) * 2;
                        // Eight lines, and line k takes the strength of luma line 2k.
                        const int bS = (tid < 8u) ? gBs[tid * 2u] : 0;
                        int s[8] = {0, 0, 0, 0, 0, 0, 0, 0};
                        uint i;
                        if (tid < 8u) {
                            for (i = 2u; i < 6u; ++i) {
                                const int d = int(i) - 4;
                                const int x = (dir != 0u) ? cx + int(tid) : cx + ce + d;
                                const int y = (dir != 0u) ? cy + ce + d : cy + int(tid);
                                s[i] = int(LoadC(c, x, y));
                            }
                            if (bS != 0) {
                                FilterEdge(s, uint(bS), kAlpha[iA], kBeta[iB],
                                           (bS < 4) ? kTc0[iA][bS - 1] : 0, true);
                            }
                        }
                        if (dir == 0u) {
                            if (tid < 8u && bS != 0) {
                                StoreByteC(c, cx + ce - 1, cy + int(tid), uint(s[3]));
                                StoreByteC(c, cx + ce, cy + int(tid), uint(s[4]));
                            }
                        } else {
                            for (i = 0u; i < 8u; ++i) gOut[tid][i] = s[i];
                            GroupMemoryBarrierWithGroupSync();
                            // Two rows of eight samples: four dwords.
                            if (tid < 4u) {
                                const uint row = 3u + (tid >> 1u), col = (tid & 1u) * 4u;
                                const int y = cy + ce + int(row) - 4;
                                const uint addr = uint(y) * gChromaStride + uint(cx) + col;
                                const uint v = PackBytes(uint(gOut[col + 0u][row]), uint(gOut[col + 1u][row]),
                                                         uint(gOut[col + 2u][row]), uint(gOut[col + 3u][row]));
                                CurStoreC(c, addr, v);
                            }
                            DeviceMemoryBarrierWithGroupSync();
                        }
                    }
                }
            }
            // Every thread of the group reaches this, because `skip` is the same for all of them.
            DeviceMemoryBarrierWithGroupSync();
        }
    }
}
