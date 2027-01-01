// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The normative parts of ITU-T Rec. H.264 that both GPU back ends need, in HLSL: the tables, the
// dequantisation, the inverse transforms and the arithmetic helpers they are written with. The encoder
// (driver/umd/mft-h264) and the compute decoder (driver/umd/h264-decode) both include this file. It is the
// shader companion of h264_tables.cpp, and the values agree with it.
//
// Everything here is self-contained: no function reads a buffer, a constant buffer or any other global of
// the back end that includes it. The sample accessors of a back end, and the interpolation written on top
// of them, therefore stay with that back end.
//
// What is NOT here, on purpose:
//  - the forward quantisation and the forward core transform. Only the inverse is normative, and the
//    encoder is the only back end with a forward path.
//  - kQuantCoef, the forward companion of kNormAdjust, which the standard does not define.
#ifndef BC250_H264_NORM_HLSLI
#define BC250_H264_NORM_HLSLI

// ---------------------------------------------------------------------------------------------------
// Tables of the standard. Mirrors of h264_tables.cpp.
// ---------------------------------------------------------------------------------------------------
// normAdjust4x4 of clause 8.5.9, by (qp % 6, position class).
static const uint kNormAdjust[6][3] = {
    { 10, 16, 13 }, { 11, 18, 14 }, { 13, 20, 16 },
    { 14, 23, 18 }, { 16, 25, 20 }, { 18, 29, 23 },
};
// clause 8.5.6 zig-zag scan: kZigZag[scanPos] = raster index inside the 4x4 block.
static const uint kZigZag[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
// clause 6.4.3 inverse 4x4 luma block scan: the position of luma4x4BlkIdx in 4x4 units in the
// macroblock. The same pair also gives a chroma 4x4 block's position, for the first four indices.
static const uint kBlk4x4X[16] = { 0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3 };
static const uint kBlk4x4Y[16] = { 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3 };

// Scaling class: 0 both indices even, 1 both odd, 2 otherwise.
uint PosClass(uint i, uint j)
{
    const uint ie = i & 1u;
    const uint je = j & 1u;
    if (ie == 0u && je == 0u) return 0u;
    if (ie == 1u && je == 1u) return 1u;
    return 2u;
}

// ---------------------------------------------------------------------------------------------------
// Byte addressing helpers. The pictures live in byte address buffers with a padded stride, because a
// codec needs exact integer arithmetic and byte addresses, and a typed UAV store to R8_UNORM is not a
// guaranteed D3D11 capability.
// ---------------------------------------------------------------------------------------------------
uint LoadByteRO(ByteAddressBuffer b, uint addr)
{
    return (b.Load(addr & ~3u) >> ((addr & 3u) << 3u)) & 0xFFu;
}
uint LoadByteRW(RWByteAddressBuffer b, uint addr)
{
    return (b.Load(addr & ~3u) >> ((addr & 3u) << 3u)) & 0xFFu;
}
uint PackBytes(uint b0, uint b1, uint b2, uint b3)
{
    return (b0 & 0xFFu) | ((b1 & 0xFFu) << 8u) | ((b2 & 0xFFu) << 16u) | ((b3 & 0xFFu) << 24u);
}

uint Clip255(int v) { return uint(clamp(v, 0, 255)); }

// The six-tap kernel of the luma half sample positions, clause 8.4.2.2.1 and Table 8-12. The sample
// accessor is the caller's, so this is the only part of the interpolation that is shared.
int Tap6(int a, int b, int c, int d, int e, int f)
{
    return a - 5 * b + 20 * c + 20 * d - 5 * e + f;
}

// ---------------------------------------------------------------------------------------------------
// The normative inverse steps, clauses 8.5.10 to 8.5.12
// ---------------------------------------------------------------------------------------------------
// clause 8.5.12.1, flat scaling list: LevelScale4x4 = 16 * normAdjust4x4.
int Dequant4x4(int level, uint qp, uint cls)
{
    const int ls = int(16u * kNormAdjust[qp % 6u][cls]);
    const uint q6 = qp / 6u;
    if (q6 >= 4u) {
        return (level * ls) << (q6 - 4u);
    }
    return (level * ls + (1 << (3u - q6))) >> (4u - q6);
}
// clause 8.5.10 scaling of the Intra_16x16 luma DC, after the inverse Hadamard transform.
int DequantLumaDc(int f, uint qp)
{
    const int ls = int(16u * kNormAdjust[qp % 6u][0]);
    const uint q6 = qp / 6u;
    if (q6 >= 6u) {
        return (f * ls) << (q6 - 6u);
    }
    return (f * ls + (1 << (5u - q6))) >> (6u - q6);
}
// clause 8.5.11.2 scaling of the chroma DC, after the 2x2 inverse Hadamard transform.
int DequantChromaDc(int f, uint qp)
{
    const int ls = int(16u * kNormAdjust[qp % 6u][0]);
    return ((f * ls) << (qp / 6u)) >> 5;
}

// clause 8.5.12.2 inverse transform, before the final (x + 32) >> 6.
void Inverse4x4(inout int d[16])
{
    int i;
    for (i = 0; i < 4; ++i) {
        const int d0 = d[i * 4 + 0], d1 = d[i * 4 + 1], d2 = d[i * 4 + 2], d3 = d[i * 4 + 3];
        const int e0 = d0 + d2, e1 = d0 - d2, e2 = (d1 >> 1) - d3, e3 = d1 + (d3 >> 1);
        d[i * 4 + 0] = e0 + e3;
        d[i * 4 + 1] = e1 + e2;
        d[i * 4 + 2] = e1 - e2;
        d[i * 4 + 3] = e0 - e3;
    }
    for (i = 0; i < 4; ++i) {
        const int f0 = d[0 * 4 + i], f1 = d[1 * 4 + i], f2 = d[2 * 4 + i], f3 = d[3 * 4 + i];
        const int g0 = f0 + f2, g1 = f0 - f2, g2 = (f1 >> 1) - f3, g3 = f1 + (f3 >> 1);
        d[0 * 4 + i] = g0 + g3;
        d[1 * 4 + i] = g1 + g2;
        d[2 * 4 + i] = g1 - g2;
        d[3 * 4 + i] = g0 - g3;
    }
}

// The 4x4 Hadamard of clause 8.5.10, used for the Intra_16x16 luma DC block in both directions (the
// matrix is its own transpose, and the forward and the inverse differ only by a scale factor that the
// quantiser carries). The output row order matters: the matrix is
//     1  1  1  1
//     1  1 -1 -1
//     1 -1 -1  1
//     1 -1  1 -1
// and the butterfly below produces exactly those four rows in that order. A butterfly that emits them as
// rows 0, 2, 3, 1 - which is what the core transform's butterfly looks like - still gives a
// self-consistent encoder, but its reconstruction disagrees with every decoder, because the bitstream
// carries the coefficients in the array positions the standard defines.
void Hadamard4x4(inout int b[16])
{
    int i;
    for (i = 0; i < 4; ++i) {
        const int x0 = b[i * 4 + 0], x1 = b[i * 4 + 1], x2 = b[i * 4 + 2], x3 = b[i * 4 + 3];
        const int a0 = x0 + x3, a1 = x1 + x2, a2 = x1 - x2, a3 = x0 - x3;
        b[i * 4 + 0] = a0 + a1;
        b[i * 4 + 1] = a3 + a2;
        b[i * 4 + 2] = a0 - a1;
        b[i * 4 + 3] = a3 - a2;
    }
    for (i = 0; i < 4; ++i) {
        const int x0 = b[0 * 4 + i], x1 = b[1 * 4 + i], x2 = b[2 * 4 + i], x3 = b[3 * 4 + i];
        const int a0 = x0 + x3, a1 = x1 + x2, a2 = x1 - x2, a3 = x0 - x3;
        b[0 * 4 + i] = a0 + a1;
        b[1 * 4 + i] = a3 + a2;
        b[2 * 4 + i] = a0 - a1;
        b[3 * 4 + i] = a3 - a2;
    }
}

// ---------------------------------------------------------------------------------------------------
// Inter prediction, clause 8.4.2.2
// ---------------------------------------------------------------------------------------------------
// The window one luma sample of clause 8.4.2.2.1 needs: w[(dy + 2) * 6 + (dx + 2)] is the reference
// sample at (x + dx, y + dy) for dx and dy from -2 to 3, already clamped to the reference picture by
// the caller. Thirty-six samples is the whole extent: the farthest reads are G(x + 3, y) for the
// horizontal half sample, G(x, y + 3) for the vertical one, and the six-by-six block for the centre
// sample j, which filters horizontally over rows y - 2 to y + 3 and then vertically.
int RefWin(int w[36], int dx, int dy) { return w[(dy + 2) * 6 + (dx + 2)]; }

// Clause 8.4.2.2.1 for one luma sample, with xFrac and yFrac in quarter samples.
//
// This is the four-branch form, not the sixteen-case table of Table 8-12. Write the fraction as a half
// sample part (hx, hy) and a quarter sample part (ox, oy): a position with no quarter part is one of
// the four half sample positions G, b, h and j, and every other position is the average of two of
// them. The two forms were checked against each other case by case, and all sixteen agree.
int InterpLumaWindow(int w[36], uint xFrac, uint yFrac)
{
    // The six horizontal six-tap filters, rows y - 2 to y + 3, unclipped as clause 8.4.2.2.1 keeps
    // them: b1 of the clause. The vertical filter of the centre sample reads all six.
    int b1[6];
    int i;
    for (i = 0; i < 6; ++i) {
        const int dy = i - 2;
        b1[i] = Tap6(RefWin(w, -2, dy), RefWin(w, -1, dy), RefWin(w, 0, dy),
                     RefWin(w, 1, dy), RefWin(w, 2, dy), RefWin(w, 3, dy));
    }
    // The vertical six-tap filters over columns x and x + 1.
    int v0 = Tap6(RefWin(w, 0, -2), RefWin(w, 0, -1), RefWin(w, 0, 0),
                  RefWin(w, 0, 1), RefWin(w, 0, 2), RefWin(w, 0, 3));
    int v1 = Tap6(RefWin(w, 1, -2), RefWin(w, 1, -1), RefWin(w, 1, 0),
                  RefWin(w, 1, 1), RefWin(w, 1, 2), RefWin(w, 1, 3));

    // The four half sample positions this sample can average, at (x, y) and at the next whole sample.
    const int gAt00 = RefWin(w, 0, 0);
    const int gAt10 = RefWin(w, 1, 0);
    const int gAt01 = RefWin(w, 0, 1);
    const int bAt00 = int(Clip255((b1[2] + 16) >> 5));        // b at (x, y)
    const int bAt01 = int(Clip255((b1[3] + 16) >> 5));        // b at (x, y + 1)
    const int hAt00 = int(Clip255((v0 + 16) >> 5));           // h at (x, y)
    const int hAt10 = int(Clip255((v1 + 16) >> 5));           // h at (x + 1, y)
    const int jAt00 = int(Clip255((Tap6(b1[0], b1[1], b1[2], b1[3], b1[4], b1[5]) + 512) >> 10));

    const uint hx = xFrac >> 1u, hy = yFrac >> 1u;
    const uint ox = xFrac & 1u, oy = yFrac & 1u;
    // At a quarter position the second sample of the average is at the next whole sample, which is
    // only the case when the fraction is three quarters.
    const bool nx = xFrac == 3u, ny = yFrac == 3u;

    // The half sample at (x, y) with the half offsets (hx, hy): G, b, h or j.
    const int atHalf = (hy == 0u) ? ((hx == 0u) ? gAt00 : bAt00) : ((hx == 0u) ? hAt00 : jAt00);

    int result = atHalf;
    if (ox != 0u && oy != 0u) {
        // A diagonal quarter position averages b and h, never G or j (positions e, g, p and r).
        result = ((ny ? bAt01 : bAt00) + (nx ? hAt10 : hAt00) + 1) >> 1;
    } else if (ox != 0u) {
        // The other sample is the half sample with the horizontal offset inverted.
        const int other = (hy == 0u) ? ((hx == 0u) ? bAt00 : gAt10) : ((hx == 0u) ? jAt00 : hAt10);
        result = (atHalf + other + 1) >> 1;
    } else if (oy != 0u) {
        // The same with the vertical offset inverted.
        const int other = (hx == 0u) ? ((hy == 0u) ? hAt00 : gAt01) : ((hy == 0u) ? jAt00 : bAt01);
        result = (atHalf + other + 1) >> 1;
    }
    return result;
}

// Clause 8.4.2.2.2 for one chroma sample: the bilinear of the four samples around the eighth sample
// position. a is at (x, y), b at (x + 1, y), c at (x, y + 1) and d at (x + 1, y + 1), all clamped by
// the caller. The result of a bilinear of samples in range is in range, so it needs no clip.
int InterpChroma4(int a, int b, int c, int d, uint xFrac, uint yFrac)
{
    const int xf = int(xFrac), yf = int(yFrac);
    return ((8 - xf) * (8 - yf) * a + xf * (8 - yf) * b +
            (8 - xf) * yf * c + xf * yf * d + 32) >> 6;
}

// Clause 8.5.13.2: one pass of the 8x8 inverse transform over eight values. The caller runs it over the
// eight rows and then over the eight columns, and then scales by clause 8.5.14. The CPU reference takes
// a pointer and a step instead, which HLSL has no equivalent of, so the caller gathers and scatters.
void Inverse8(inout int s[8])
{
    const int d0 = s[0], d1 = s[1], d2 = s[2], d3 = s[3];
    const int d4 = s[4], d5 = s[5], d6 = s[6], d7 = s[7];
    const int e0 = d0 + d4, e1 = -d3 + d5 - d7 - (d7 >> 1), e2 = d0 - d4, e3 = d1 + d7 - d3 - (d3 >> 1);
    const int e4 = (d2 >> 1) - d6, e5 = -d1 + d7 + d5 + (d5 >> 1), e6 = d2 + (d6 >> 1), e7 = d3 + d5 + d1 + (d1 >> 1);
    const int f0 = e0 + e6, f1 = e1 + (e7 >> 2), f2 = e2 + e4, f3 = e3 + (e5 >> 2);
    const int f4 = e2 - e4, f5 = (e3 >> 2) - e5, f6 = e0 - e6, f7 = e7 - (e1 >> 2);
    s[0] = f0 + f7; s[1] = f2 + f5; s[2] = f4 + f3; s[3] = f6 + f1;
    s[4] = f6 - f1; s[5] = f4 - f3; s[6] = f2 - f5; s[7] = f0 - f7;
}

// ---------------------------------------------------------------------------------------------------
// The deblocking filter, clause 8.7
// ---------------------------------------------------------------------------------------------------
// Table 8-16.
static const int kAlpha[52] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      4,   4,   5,   6,   7,   8,   9,  10,  12,  13,  15,  17,  20,  22,  25,  28,
     32,  36,  40,  45,  50,  56,  63,  71,  80,  90, 101, 113, 127, 144, 162, 182,
    203, 226, 255, 255,
};
static const int kBeta[52] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
      2,   2,   2,   3,   3,   3,   3,   4,   4,   4,   6,   6,   7,   7,   8,   8,
      9,   9,  10,  10,  11,  11,  12,  12,  13,  13,  14,  14,  15,  15,  16,  16,
     17,  17,  18,  18,
};
// Table 8-17, tc0 for bS 1, 2 and 3. Rows below indexA 16 are never reached because alpha is 0 there.
//
// Rows 35 and up were one off before: {2,2,4} was repeated at 34 and 35 and every later row sat one
// index too low, so the last row (13,17,25) was missing. The decoder oracle localised it exactly -
// all-intra pictures were bit exact at indexA 33..36 and 39 and differed at 37, 38 and 40..51, and
// indexA 35 passed only because its one wrong column is bS 2, which an I slice never uses.
static const int kTc0[52][3] = {
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},
    {0,0,0},{0,0,1},{0,0,1},{0,0,1},{0,0,1},{0,1,1},{0,1,1},{1,1,1},
    {1,1,1},{1,1,1},{1,1,1},{1,1,2},{1,1,2},{1,1,2},{1,1,2},{1,2,3},
    {1,2,3},{2,2,3},{2,2,4},{2,3,4},{2,3,4},{3,3,5},{3,4,6},{3,4,6},
    {4,5,7},{4,5,8},{4,6,9},{5,7,10},{6,8,11},{6,8,13},{7,10,14},{8,11,16},
    {9,12,18},{10,13,20},{11,15,23},{13,17,25},
};

// clauses 8.7.2.3 and 8.7.2.4, on one line of samples across an edge. s holds p3,p2,p1,p0,q0,q1,q2,q3.
// The caller gives the samples and takes them back, so the filter reads no picture of its own. For
// chroma, only p1,p0,q0,q1 (s[2] to s[5]) are read and only s[3] and s[4] are written, so the caller
// may leave s[0], s[1], s[6] and s[7] at any value.
void FilterEdge(inout int s[8], uint bS, int alpha, int beta, int tc0, bool chroma)
{
    if (bS == 0u) {
        return;
    }
    const int p3 = s[0], p2 = s[1], p1 = s[2], p0 = s[3];
    const int q0 = s[4], q1 = s[5], q2 = s[6], q3 = s[7];
    if (!(abs(p0 - q0) < alpha && abs(p1 - p0) < beta && abs(q1 - q0) < beta)) {
        return;
    }
    const int ap = abs(p2 - p0);
    const int aq = abs(q2 - q0);
    if (bS < 4u) {
        const int tC = chroma ? (tc0 + 1)
                              : (tc0 + ((ap < beta) ? 1 : 0) + ((aq < beta) ? 1 : 0));
        const int delta = clamp((((q0 - p0) << 2) + (p1 - q1) + 4) >> 3, -tC, tC);
        s[3] = clamp(p0 + delta, 0, 255);
        s[4] = clamp(q0 - delta, 0, 255);
        if (!chroma && ap < beta) {
            s[2] = p1 + clamp((p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1, -tc0, tc0);
        }
        if (!chroma && aq < beta) {
            s[5] = q1 + clamp((q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1, -tc0, tc0);
        }
        return;
    }
    if (chroma) {
        s[3] = (2 * p1 + p0 + q1 + 2) >> 2;
        s[4] = (2 * q1 + q0 + p1 + 2) >> 2;
        return;
    }
    const bool near = abs(p0 - q0) < ((alpha >> 2) + 2);
    if (ap < beta && near) {
        s[3] = (p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3;
        s[2] = (p2 + p1 + p0 + q0 + 2) >> 2;
        s[1] = (2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3;
    } else {
        s[3] = (2 * p1 + p0 + q1 + 2) >> 2;
    }
    if (aq < beta && near) {
        s[4] = (q2 + 2 * q1 + 2 * q0 + 2 * p0 + p1 + 4) >> 3;
        s[5] = (q2 + q1 + q0 + p0 + 2) >> 2;
        s[6] = (2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3;
    } else {
        s[4] = (2 * q1 + q0 + p1 + 2) >> 2;
    }
}

#endif // BC250_H264_NORM_HLSLI
