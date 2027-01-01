// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BC250_H264_INTRA_HLSLI
#define BC250_H264_INTRA_HLSLI

// This file holds the intra prediction of ITU-T Rec. H.264 (clause 8.3) as pure functions.
// It is the shader companion of the CPU reference in h264-decode/reference/reconstruct.cpp.
// Each function gets the neighbour samples in arrays and gives back one predicted sample.
// The caller collects the neighbour samples and adds the residual.
// The file declares no buffer, no texture, no cbuffer, no group-shared variable and no
// global variable, and it has no entry point. Both GPU back ends and a test can include it.
//
// Two rules apply to every function here.
// Rule 1. One result variable, one return. fxc cannot prove that a function with more than
// one return assigns its result, and then the code generation fails.
// Rule 2. The compiler can evaluate both arms of a conditional. An index that is in range
// only on the path that the guard allows must also be clamped. The neighbour read helpers
// below do that clamp.
//
// Element 0 of the top array and element 0 of the left array must BOTH hold p[-1,-1]. The
// reference sets them together (`t[0] = l[0] = corner ? ... : 0`), and the prediction depends
// on it: the reference's lambda sends p[-1,-1] to the top array, while some transliterated
// index lands on element 0 of the left array instead. The two agree only if the caller sets
// both. The reference uses 0 for a neighbour sample that is not available, and the caller must
// do the same. The encoder's own intra path uses 128 there, which is a different contract.
// Neither value can change a conformant result, because a mode that needs such a sample is not
// signalled, but the byte-equality test against the reference needs 0.

// Neighbour read for a 4x4 block, from the lambda P of Intra4x4() in the reference:
// P(x,-1) is t[1 + x] and P(-1,y) is l[1 + y]. P(-1,-1) is therefore t[0].
// The index is clamped: mode 3 forms t[1 + x + y + 2], which is 9 at x = 3 and y = 3, and
// mode 5 forms l[1 + y - 3], which is negative at small y. Both are guarded, and both arms
// of the guard can be evaluated.
int IntraTop4(int t[9], int x) { return t[clamp(1 + x, 0, 8)]; }
int IntraLeft4(int l[5], int y) { return l[clamp(1 + y, 0, 4)]; }

// Neighbour read for an 8x8 block, from the lambda P of Intra8x8() in the reference:
// P(x,-1) with x >= 0 is t[1 + x], P(-1,-1) is t[0], and P(-1,y) is l[1 + y]. The reference
// keeps the filtered corner in a separate variable; here it is element 0 of the top array.
// The clamp has the same reason as above. Mode 3 forms t[1 + 7 + 7 + 2], which is 17, mode 8
// forms l[1 + 7 + 3 + 2], which is 13, and modes 5 and 6 form large negative indexes.
int IntraTop8(int t[17], int x) { return t[clamp(1 + x, 0, 16)]; }
int IntraLeft8(int l[9], int y) { return l[clamp(1 + y, 0, 8)]; }

// Clause 8.3.1.2, one luma sample of a 4x4 block.
// Mode numbers are the case labels of Intra4x4() in the reference (Table 8-2):
// 0 vertical, 1 horizontal, 2 DC, 3 diagonal down left, 4 diagonal down right,
// 5 vertical right, 6 horizontal down, 7 vertical left, 8 horizontal up.
// A mode above 8 gives 128, which is what the `default` of the reference leaves.
// `top` and `left` select the DC variant. With neither of them, DC is 128.
// t[0] = p[-1,-1]; t[1 + i] = p[i,-1] for i = 0 to 7.
// l[0] = p[-1,-1]; l[1 + j] = p[-1,j] for j = 0 to 3.
int PredIntra4x4(uint mode, int t[9], int l[5], bool top, bool left, int x, int y)
{
    int v = 128;
    if (mode == 0u) {
        v = IntraTop4(t, x);
    } else if (mode == 1u) {
        v = IntraLeft4(l, y);
    } else if (mode == 2u) {
        int s = 0;
        if (top && left) {
            for (int k = 0; k < 4; ++k) s += IntraTop4(t, k) + IntraLeft4(l, k);
            v = (s + 4) >> 3;
        } else if (left) {
            for (int k = 0; k < 4; ++k) s += IntraLeft4(l, k);
            v = (s + 2) >> 2;
        } else if (top) {
            for (int k = 0; k < 4; ++k) s += IntraTop4(t, k);
            v = (s + 2) >> 2;
        }
    } else if (mode == 3u) {
        if (x == 3 && y == 3) {
            v = (IntraTop4(t, 6) + 3 * IntraTop4(t, 7) + 2) >> 2;
        } else {
            v = (IntraTop4(t, x + y) + 2 * IntraTop4(t, x + y + 1) + IntraTop4(t, x + y + 2) + 2) >> 2;
        }
    } else if (mode == 4u) {
        if (x > y) {
            v = (IntraTop4(t, x - y - 2) + 2 * IntraTop4(t, x - y - 1) + IntraTop4(t, x - y) + 2) >> 2;
        } else if (x < y) {
            v = (IntraLeft4(l, y - x - 2) + 2 * IntraLeft4(l, y - x - 1) + IntraLeft4(l, y - x) + 2) >> 2;
        } else {
            v = (IntraTop4(t, 0) + 2 * IntraTop4(t, -1) + IntraLeft4(l, 0) + 2) >> 2;
        }
    } else if (mode == 5u) {
        const int z = 2 * x - y;
        if (z >= 0 && (z & 1) == 0) {
            v = (IntraTop4(t, x - (y >> 1) - 1) + IntraTop4(t, x - (y >> 1)) + 1) >> 1;
        } else if (z >= 0) {
            v = (IntraTop4(t, x - (y >> 1) - 2) + 2 * IntraTop4(t, x - (y >> 1) - 1) + IntraTop4(t, x - (y >> 1)) + 2) >> 2;
        } else if (z == -1) {
            v = (IntraLeft4(l, 0) + 2 * IntraTop4(t, -1) + IntraTop4(t, 0) + 2) >> 2;
        } else {
            v = (IntraLeft4(l, y - 1) + 2 * IntraLeft4(l, y - 2) + IntraLeft4(l, y - 3) + 2) >> 2;
        }
    } else if (mode == 6u) {
        const int z = 2 * y - x;
        if (z >= 0 && (z & 1) == 0) {
            v = (IntraLeft4(l, y - (x >> 1) - 1) + IntraLeft4(l, y - (x >> 1)) + 1) >> 1;
        } else if (z >= 0) {
            v = (IntraLeft4(l, y - (x >> 1) - 2) + 2 * IntraLeft4(l, y - (x >> 1) - 1) + IntraLeft4(l, y - (x >> 1)) + 2) >> 2;
        } else if (z == -1) {
            v = (IntraLeft4(l, 0) + 2 * IntraTop4(t, -1) + IntraTop4(t, 0) + 2) >> 2;
        } else {
            v = (IntraTop4(t, x - 1) + 2 * IntraTop4(t, x - 2) + IntraTop4(t, x - 3) + 2) >> 2;
        }
    } else if (mode == 7u) {
        if ((y & 1) == 0) {
            v = (IntraTop4(t, x + (y >> 1)) + IntraTop4(t, x + (y >> 1) + 1) + 1) >> 1;
        } else {
            v = (IntraTop4(t, x + (y >> 1)) + 2 * IntraTop4(t, x + (y >> 1) + 1) + IntraTop4(t, x + (y >> 1) + 2) + 2) >> 2;
        }
    } else if (mode == 8u) {
        const int z = x + 2 * y;
        if (z < 5 && (z & 1) == 0) {
            v = (IntraLeft4(l, y + (x >> 1)) + IntraLeft4(l, y + (x >> 1) + 1) + 1) >> 1;
        } else if (z < 5) {
            v = (IntraLeft4(l, y + (x >> 1)) + 2 * IntraLeft4(l, y + (x >> 1) + 1) + IntraLeft4(l, y + (x >> 1) + 2) + 2) >> 2;
        } else if (z == 5) {
            v = (IntraLeft4(l, 2) + 3 * IntraLeft4(l, 3) + 2) >> 2;
        } else {
            v = IntraLeft4(l, 3);
        }
    }
    return v;
}

// Clause 8.3.2.2.1, the reference sample filtering that runs before PredIntra8x8().
// t[0] = p[-1,-1]; t[1 + i] = p[i,-1] for i = 0 to 15.
// l[0] = p[-1,-1]; l[1 + j] = p[-1,j] for j = 0 to 7.
// `topRight` says whether p[8,-1] to p[15,-1] are real samples. `corner` says whether
// p[-1,-1] is a real sample.
// The reference does three steps: it uses 0 for a neighbour that is not available, it
// repeats p[7,-1] in p[8,-1] to p[15,-1] when the samples above right are not available,
// and then it filters. All three steps run here, so that the result does not depend on how
// the caller collected the samples. The filtered values come from the unfiltered values,
// so the function works on copies.
// The filtered corner goes into element 0 of both arrays. The reference reads the corner
// through the top array only, and the second write keeps the two arrays consistent.
void FilterIntra8x8Refs(bool top, bool left, bool topRight, bool corner, inout int t[17], inout int l[9])
{
    int ot[17];
    int ol[9];
    int i;
    for (i = 0; i < 17; ++i) ot[i] = t[i];
    for (i = 0; i < 9; ++i) ol[i] = l[i];

    const int c0 = corner ? ot[0] : 0;
    if (!top) {
        for (i = 1; i < 17; ++i) ot[i] = 0;
    } else if (!topRight) {
        for (i = 9; i < 17; ++i) ot[i] = ot[8];
    }
    if (!left) {
        for (i = 1; i < 9; ++i) ol[i] = 0;
    }

    int ft[17];
    int fl[9];
    for (i = 0; i < 17; ++i) ft[i] = 0;
    for (i = 0; i < 9; ++i) fl[i] = 0;
    int fc = c0;
    if (top) {
        ft[1] = corner ? ((c0 + 2 * ot[1] + ot[2] + 2) >> 2) : ((3 * ot[1] + ot[2] + 2) >> 2);
        for (i = 1; i < 15; ++i) ft[1 + i] = (ot[i] + 2 * ot[1 + i] + ot[2 + i] + 2) >> 2;
        ft[16] = (ot[15] + 3 * ot[16] + 2) >> 2;
    }
    if (corner) {
        if (top && left) fc = (ot[1] + 2 * c0 + ol[1] + 2) >> 2;
        else if (top) fc = (3 * c0 + ot[1] + 2) >> 2;
        else if (left) fc = (3 * c0 + ol[1] + 2) >> 2;
    }
    if (left) {
        fl[1] = corner ? ((c0 + 2 * ol[1] + ol[2] + 2) >> 2) : ((3 * ol[1] + ol[2] + 2) >> 2);
        for (i = 1; i < 7; ++i) fl[1 + i] = (ol[i] + 2 * ol[1 + i] + ol[2 + i] + 2) >> 2;
        fl[8] = (ol[7] + 3 * ol[8] + 2) >> 2;
    }

    for (i = 1; i < 17; ++i) t[i] = ft[i];
    for (i = 1; i < 9; ++i) l[i] = fl[i];
    t[0] = fc;
    l[0] = fc;
}

// Clause 8.3.2.2, one luma sample of an 8x8 block, on reference samples that
// FilterIntra8x8Refs() has already filtered.
// Mode numbers are the case labels of Intra8x8() in the reference (Table 8-3), the same
// numbers as for a 4x4 block:
// 0 vertical, 1 horizontal, 2 DC, 3 diagonal down left, 4 diagonal down right,
// 5 vertical right, 6 horizontal down, 7 vertical left, 8 horizontal up.
// A mode above 8 gives 128, as in the reference.
// Modes 5 and 6 use a different last case than the 4x4 modes of the same number. That is
// what the standard and the reference do.
// t[0] = p[-1,-1]; t[1 + i] = p[i,-1] for i = 0 to 15.
// l[0] = p[-1,-1]; l[1 + j] = p[-1,j] for j = 0 to 7.
int PredIntra8x8(uint mode, int t[17], int l[9], bool top, bool left, int x, int y)
{
    int v = 128;
    if (mode == 0u) {
        v = IntraTop8(t, x);
    } else if (mode == 1u) {
        v = IntraLeft8(l, y);
    } else if (mode == 2u) {
        int s = 0;
        if (top && left) {
            for (int k = 0; k < 8; ++k) s += IntraTop8(t, k) + IntraLeft8(l, k);
            v = (s + 8) >> 4;
        } else if (left) {
            for (int k = 0; k < 8; ++k) s += IntraLeft8(l, k);
            v = (s + 4) >> 3;
        } else if (top) {
            for (int k = 0; k < 8; ++k) s += IntraTop8(t, k);
            v = (s + 4) >> 3;
        }
    } else if (mode == 3u) {
        if (x == 7 && y == 7) {
            v = (IntraTop8(t, 14) + 3 * IntraTop8(t, 15) + 2) >> 2;
        } else {
            v = (IntraTop8(t, x + y) + 2 * IntraTop8(t, x + y + 1) + IntraTop8(t, x + y + 2) + 2) >> 2;
        }
    } else if (mode == 4u) {
        if (x > y) {
            v = (IntraTop8(t, x - y - 2) + 2 * IntraTop8(t, x - y - 1) + IntraTop8(t, x - y) + 2) >> 2;
        } else if (x < y) {
            v = (IntraLeft8(l, y - x - 2) + 2 * IntraLeft8(l, y - x - 1) + IntraLeft8(l, y - x) + 2) >> 2;
        } else {
            v = (IntraTop8(t, 0) + 2 * IntraTop8(t, -1) + IntraLeft8(l, 0) + 2) >> 2;
        }
    } else if (mode == 5u) {
        const int z = 2 * x - y;
        if (z >= 0 && (z & 1) == 0) {
            v = (IntraTop8(t, x - (y >> 1) - 1) + IntraTop8(t, x - (y >> 1)) + 1) >> 1;
        } else if (z >= 0) {
            v = (IntraTop8(t, x - (y >> 1) - 2) + 2 * IntraTop8(t, x - (y >> 1) - 1) + IntraTop8(t, x - (y >> 1)) + 2) >> 2;
        } else if (z == -1) {
            v = (IntraLeft8(l, 0) + 2 * IntraTop8(t, -1) + IntraTop8(t, 0) + 2) >> 2;
        } else {
            v = (IntraLeft8(l, y - 2 * x - 1) + 2 * IntraLeft8(l, y - 2 * x - 2) + IntraLeft8(l, y - 2 * x - 3) + 2) >> 2;
        }
    } else if (mode == 6u) {
        const int z = 2 * y - x;
        if (z >= 0 && (z & 1) == 0) {
            v = (IntraLeft8(l, y - (x >> 1) - 1) + IntraLeft8(l, y - (x >> 1)) + 1) >> 1;
        } else if (z >= 0) {
            v = (IntraLeft8(l, y - (x >> 1) - 2) + 2 * IntraLeft8(l, y - (x >> 1) - 1) + IntraLeft8(l, y - (x >> 1)) + 2) >> 2;
        } else if (z == -1) {
            v = (IntraLeft8(l, 0) + 2 * IntraTop8(t, -1) + IntraTop8(t, 0) + 2) >> 2;
        } else {
            v = (IntraTop8(t, x - 2 * y - 1) + 2 * IntraTop8(t, x - 2 * y - 2) + IntraTop8(t, x - 2 * y - 3) + 2) >> 2;
        }
    } else if (mode == 7u) {
        if ((y & 1) == 0) {
            v = (IntraTop8(t, x + (y >> 1)) + IntraTop8(t, x + (y >> 1) + 1) + 1) >> 1;
        } else {
            v = (IntraTop8(t, x + (y >> 1)) + 2 * IntraTop8(t, x + (y >> 1) + 1) + IntraTop8(t, x + (y >> 1) + 2) + 2) >> 2;
        }
    } else if (mode == 8u) {
        const int z = x + 2 * y;
        if (z < 13 && (z & 1) == 0) {
            v = (IntraLeft8(l, y + (x >> 1)) + IntraLeft8(l, y + (x >> 1) + 1) + 1) >> 1;
        } else if (z < 13) {
            v = (IntraLeft8(l, y + (x >> 1)) + 2 * IntraLeft8(l, y + (x >> 1) + 1) + IntraLeft8(l, y + (x >> 1) + 2) + 2) >> 2;
        } else if (z == 13) {
            v = (IntraLeft8(l, 6) + 3 * IntraLeft8(l, 7) + 2) >> 2;
        } else {
            v = IntraLeft8(l, 7);
        }
    }
    return v;
}

// Clause 8.3.3, one luma sample of a 16x16 macroblock.
// Mode numbers are those of Intra16x16() in the reference (Table 8-4):
// 0 vertical, 1 horizontal, 2 DC, 3 plane. A mode above 3 gives 128, because the reference
// leaves its `dc` at 128 for such a mode and then selects `dc`.
// t[0] = p[-1,-1]; t[1 + i] = p[i,-1] for i = 0 to 15.
// l[0] = p[-1,-1]; l[1 + j] = p[-1,j] for j = 0 to 15.
// The DC sum and the plane sums run on each call. The index 1 + 6 - k reaches element 0,
// which is p[-1,-1], at k = 7, so no index here goes out of range and no clamp is needed.
// The plane mode does not look at `top` and `left`, as in the reference.
int PredIntra16x16(uint mode, int t[17], int l[17], bool top, bool left, int x, int y)
{
    int v = 128;
    if (mode == 3u) {
        int H = 0;
        int V = 0;
        for (int k = 0; k < 8; ++k) {
            H += (k + 1) * (t[1 + 8 + k] - t[1 + 6 - k]);
            V += (k + 1) * (l[1 + 8 + k] - l[1 + 6 - k]);
        }
        const int a = 16 * (l[16] + t[16]);
        const int b = (5 * H + 32) >> 6;
        const int c = (5 * V + 32) >> 6;
        // clamp(..., 0, 255) is the Clip1 of the reference.
        v = clamp((a + b * (x - 7) + c * (y - 7) + 16) >> 5, 0, 255);
    } else if (mode == 0u) {
        v = t[1 + x];
    } else if (mode == 1u) {
        v = l[1 + y];
    } else if (mode == 2u) {
        int st = 0;
        int sl = 0;
        for (int k = 0; k < 16; ++k) {
            st += t[1 + k];
            sl += l[1 + k];
        }
        if (top && left) v = (st + sl + 16) >> 5;
        else if (left) v = (sl + 8) >> 4;
        else if (top) v = (st + 8) >> 4;
    }
    return v;
}

// Clause 8.3.4, one sample of one 8x8 chroma component, for 4:2:0.
// Mode numbers are those of IntraChroma() in the reference (Table 8-5):
// 0 DC, 1 horizontal, 2 vertical, 3 plane. A mode above 3 gives the plane prediction,
// because the reference selects the plane mode in its last `else`.
// t[0] = p[-1,-1]; t[1 + i] = p[i,-1] for i = 0 to 7.
// l[0] = p[-1,-1]; l[1 + j] = p[-1,j] for j = 0 to 7.
// The reference computes the DC mode for each 4x4 block of the component. Here the block of
// the sample comes from the sample position: xO = (x >> 2) * 4 and yO = (y >> 2) * 4. The
// caller must keep x and y in the range 0 to 7, which the signature expects.
// No index here goes out of range, so no clamp is needed.
int PredIntraChroma(uint mode, int t[9], int l[9], bool top, bool left, int x, int y)
{
    int v = 128;
    if (mode == 0u) {
        const int xO = (x >> 2) * 4;
        const int yO = (y >> 2) * 4;
        int st = 0;
        int sl = 0;
        for (int k = 0; k < 4; ++k) {
            st += t[1 + xO + k];
            sl += l[1 + yO + k];
        }
        if ((xO == 0 && yO == 0) || (xO > 0 && yO > 0)) {
            if (top && left) v = (st + sl + 4) >> 3;
            else if (left) v = (sl + 2) >> 2;
            else if (top) v = (st + 2) >> 2;
        } else if (xO > 0) {
            if (top) v = (st + 2) >> 2;
            else if (left) v = (sl + 2) >> 2;
        } else {
            if (left) v = (sl + 2) >> 2;
            else if (top) v = (st + 2) >> 2;
        }
    } else if (mode == 1u) {
        v = l[1 + y];
    } else if (mode == 2u) {
        v = t[1 + x];
    } else {
        int H = 0;
        int V = 0;
        for (int k = 0; k < 4; ++k) {
            H += (k + 1) * (t[1 + 4 + k] - t[1 + 2 - k]);
            V += (k + 1) * (l[1 + 4 + k] - l[1 + 2 - k]);
        }
        const int a = 16 * (l[8] + t[8]);
        const int b = (34 * H + 32) >> 6;
        const int cc = (34 * V + 32) >> 6;
        // clamp(..., 0, 255) is the Clip1 of the reference.
        v = clamp((a + b * (x - 3) + cc * (y - 3) + 16) >> 5, 0, 255);
    }
    return v;
}

#endif // BC250_H264_INTRA_HLSLI
