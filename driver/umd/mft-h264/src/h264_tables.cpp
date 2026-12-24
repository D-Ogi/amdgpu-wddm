// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// H.264 tables, entered from ITU-T Rec. H.264 clauses 8 and 9. See h264_tables.h and ../PROVENANCE.md.
// A length of 0 marks a (trailingOnes, totalCoeff) pair that cannot occur, so the self-test can treat
// every non-zero entry as a real codeword and check the whole table for prefix-freeness.

#include "h264_tables.h"

namespace bc250h264 {

// Table 9-5, column group "0 <= nC < 2".
const uint8_t kCoeffTokenLen[4][4 * 17] = {
    {
         1, 0, 0, 0,     6, 2, 0, 0,     8, 6, 3, 0,     9, 8, 7, 5,
        10, 9, 8, 6,    11,10, 9, 7,    13,11,10, 8,    13,13,11, 9,
        13,13,13,10,    14,14,13,11,    14,14,14,13,    15,15,14,14,
        15,15,15,14,    16,15,15,15,    16,16,16,15,    16,16,16,16,
        16,16,16,16,
    },
    {
         2, 0, 0, 0,     6, 2, 0, 0,     6, 5, 3, 0,     7, 6, 6, 4,
         8, 6, 6, 4,     8, 7, 7, 5,     9, 8, 8, 6,    11, 9, 9, 6,
        11,11,11, 7,    12,11,11, 9,    12,12,12,11,    12,12,12,11,
        13,13,13,12,    13,13,13,13,    13,14,13,13,    14,14,14,13,
        14,14,14,14,
    },
    {
         4, 0, 0, 0,     6, 4, 0, 0,     6, 5, 4, 0,     6, 5, 5, 4,
         7, 5, 5, 4,     7, 5, 5, 4,     7, 6, 6, 4,     7, 6, 6, 4,
         8, 7, 7, 5,     8, 8, 7, 6,     9, 8, 8, 7,     9, 9, 8, 8,
         9, 9, 9, 8,    10, 9, 9, 9,    10,10,10,10,    10,10,10,10,
        10,10,10,10,
    },
    {
         6, 0, 0, 0,     6, 6, 0, 0,     6, 6, 6, 0,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,
    },
};

const uint8_t kCoeffTokenBits[4][4 * 17] = {
    {
         1, 0, 0, 0,     5, 1, 0, 0,     7, 4, 1, 0,     7, 6, 5, 3,
         7, 6, 5, 3,     7, 6, 5, 4,    15, 6, 5, 4,    11,14, 5, 4,
         8,10,13, 4,    15,14, 9, 4,    11,10,13,12,    15,14, 9,12,
        11,10,13, 8,    15, 1, 9,12,    11,14,13, 8,     7,10, 9,12,
         4, 6, 5, 8,
    },
    {
         3, 0, 0, 0,    11, 2, 0, 0,     7, 7, 3, 0,     7,10, 9, 5,
         7, 6, 5, 4,     4, 6, 5, 6,     7, 6, 5, 8,    15, 6, 5, 4,
        11,14,13, 4,    15,10, 9, 4,    11,14,13,12,     8,10, 9, 8,
        15,14,13,12,    11,10, 9,12,     7,11, 6, 8,     9, 8,10, 1,
         7, 6, 5, 4,
    },
    {
        15, 0, 0, 0,    15,14, 0, 0,    11,15,13, 0,     8,12,14,12,
        15,10,11,11,    11, 8, 9,10,     9,14,13, 9,     8,10, 9, 8,
        15,14,13,13,    11,14,10,12,    15,10,13,12,    11,14, 9,12,
         8,10,13, 8,    13, 7, 9,12,     9,12,11,10,     5, 8, 7, 6,
         1, 4, 3, 2,
    },
    {
         3, 0, 0, 0,     0, 1, 0, 0,     4, 5, 6, 0,     8, 9,10,11,
        12,13,14,15,    16,17,18,19,    20,21,22,23,    24,25,26,27,
        28,29,30,31,    32,33,34,35,    36,37,38,39,    40,41,42,43,
        44,45,46,47,    48,49,50,51,    52,53,54,55,    56,57,58,59,
        60,61,62,63,
    },
};

// Table 9-5, column group "nC == -1" (chroma DC, ChromaArrayType == 1).
const uint8_t kCoeffTokenChromaDcLen[4 * 5] = {
     2, 0, 0, 0,     6, 1, 0, 0,     6, 6, 3, 0,     6, 7, 7, 6,
     6, 8, 8, 7,
};
const uint8_t kCoeffTokenChromaDcBits[4 * 5] = {
     1, 0, 0, 0,     7, 1, 0, 0,     4, 6, 1, 0,     3, 3, 2, 5,
     2, 3, 2, 0,
};

// Tables 9-7 and 9-8, total_zeros for 4x4 blocks. Row tzVlcIndex-1; only total_zeros values up to
// maxNumCoeff-totalCoeff are valid, the rest are left 0.
const uint8_t kTotalZerosLen[15][16] = {
    { 1, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 9 },
    { 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6, 6, 6, 0 },
    { 4, 3, 3, 3, 4, 4, 3, 3, 4, 5, 5, 6, 5, 6, 0, 0 },
    { 5, 3, 4, 4, 3, 3, 3, 4, 3, 4, 5, 5, 5, 0, 0, 0 },
    { 4, 4, 4, 3, 3, 3, 3, 3, 4, 5, 4, 5, 0, 0, 0, 0 },
    { 6, 5, 3, 3, 3, 3, 3, 3, 4, 3, 6, 0, 0, 0, 0, 0 },
    { 6, 5, 3, 3, 3, 2, 3, 4, 3, 6, 0, 0, 0, 0, 0, 0 },
    { 6, 4, 5, 3, 2, 2, 3, 3, 6, 0, 0, 0, 0, 0, 0, 0 },
    { 6, 6, 4, 2, 2, 3, 2, 5, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 5, 5, 3, 2, 2, 2, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 4, 4, 3, 3, 1, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 4, 4, 2, 1, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 3, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 2, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
};
const uint8_t kTotalZerosBits[15][16] = {
    { 1, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 1 },
    { 7, 6, 5, 4, 3, 5, 4, 3, 2, 3, 2, 3, 2, 1, 0, 0 },
    { 5, 7, 6, 5, 4, 3, 4, 3, 2, 3, 2, 1, 1, 0, 0, 0 },
    { 3, 7, 5, 4, 6, 5, 4, 3, 3, 2, 2, 1, 0, 0, 0, 0 },
    { 5, 4, 3, 7, 6, 5, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0 },
    { 1, 1, 7, 6, 5, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0 },
    { 1, 1, 5, 4, 3, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 1, 1, 3, 3, 2, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 0, 1, 3, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 0, 1, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 1, 2, 1, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
};

// Table 9-9 (a), chroma DC 2x2 (maxNumCoeff 4).
const uint8_t kTotalZerosChromaDcLen[3][4] = {
    { 1, 2, 3, 3 },
    { 1, 2, 2, 0 },
    { 1, 1, 0, 0 },
};
const uint8_t kTotalZerosChromaDcBits[3][4] = {
    { 1, 1, 1, 0 },
    { 1, 1, 0, 0 },
    { 1, 0, 0, 0 },
};

// Table 9-10, run_before. Row min(zerosLeft,7)-1.
const uint8_t kRunBeforeLen[7][16] = {
    { 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 2, 2, 2, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 2, 2, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 2, 3, 3, 3, 3, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 3, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9,10,11, 0 },
};
const uint8_t kRunBeforeBits[7][16] = {
    { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 2, 3, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 3, 0, 1, 3, 2, 5, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0 },
};

// Table 9-4 (a), ChromaArrayType 1 or 2.
const uint8_t kCbpIntraFromCodeNum[48] = {
    47, 31, 15,  0, 23, 27, 29, 30,  7, 11, 13, 14, 39, 43, 45, 46,
    16,  3,  5, 10, 12, 19, 21, 26, 28, 35, 37, 42, 44,  1,  2,  4,
     8, 17, 18, 20, 24,  6,  9, 22, 25, 32, 33, 34, 36, 40, 38, 41,
};
const uint8_t kCbpInterFromCodeNum[48] = {
     0, 16,  1,  2,  4,  8, 32,  3,  5, 10, 12, 15, 47,  7, 11, 13,
    14,  6,  9, 31, 35, 37, 42, 44, 33, 34, 36, 40, 39, 43, 45, 46,
    17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41,
};

// Table 8-15, QPc for qPi 30..51.
const uint8_t kChromaQpFromQpi30[22] = {
    29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38,
    38, 38, 39, 39, 39, 39,
};

// Table 8-14, normAdjust4x4. Class 0: i and j both even; 1: both odd; 2: otherwise.
const uint8_t kNormAdjust4x4[6][3] = {
    { 10, 16, 13 },
    { 11, 18, 14 },
    { 13, 20, 16 },
    { 14, 23, 18 },
    { 16, 25, 20 },
    { 18, 29, 23 },
};

// Encoder-side forward multipliers, in the same class order. These are not round(2^15/normAdjust):
// the forward core transform of clause 8.5.9 has a different gain per position class (4 for the
// doubly even positions, 2.56 for the doubly odd, 3.2 for the rest), and the multiplier compensates
// for it, so normAdjust * quantCoef is 2^17, 0.64 * 2^17 and 0.8 * 2^17 respectively. The self test
// checks exactly that relation.
const uint16_t kQuantCoef4x4[6][3] = {
    { 13107, 5243, 8066 },
    { 11916, 4660, 7490 },
    { 10082, 4194, 6554 },
    {  9362, 3647, 5825 },
    {  8192, 3355, 5243 },
    {  7282, 2893, 4559 },
};

const uint8_t kZigZag4x4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };

const uint8_t kBlk4x4X[16] = { 0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3 };
const uint8_t kBlk4x4Y[16] = { 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3 };

static uint8_t g_cbpCodeNumIntra[48];
static uint8_t g_cbpCodeNumInter[48];
static bool g_derivedReady = false;

void InitDerivedTables()
{
    if (g_derivedReady) {
        return;
    }
    for (uint32_t i = 0; i < 48; ++i) {
        g_cbpCodeNumIntra[kCbpIntraFromCodeNum[i]] = static_cast<uint8_t>(i);
        g_cbpCodeNumInter[kCbpInterFromCodeNum[i]] = static_cast<uint8_t>(i);
    }
    g_derivedReady = true;
}

uint32_t CbpToCodeNum(uint32_t cbp, bool intra)
{
    InitDerivedTables();
    // The coded block pattern of a 4:2:0 macroblock is cbpLuma + 16 * cbpChroma, so 0..47. A mask of
    // 47 would silently drop bit 4 (47 is 0b101111): the index has to be range checked instead.
    const uint32_t index = (cbp < 48u) ? cbp : 0u;
    return intra ? g_cbpCodeNumIntra[index] : g_cbpCodeNumInter[index];
}

} // namespace bc250h264
