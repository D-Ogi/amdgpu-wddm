// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "scaling.h"
#include <string.h>

namespace bc250::h264dec {

const uint8_t kZigZag8x8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

const uint8_t kNormAdjust8x8[6][6] = {{20, 18, 32, 19, 25, 24}, {22, 19, 35, 21, 28, 26}, {26, 23, 42, 24, 33, 31},
                                      {28, 25, 45, 26, 35, 33}, {32, 28, 51, 30, 40, 38}, {36, 32, 58, 34, 46, 43}};

unsigned Norm8x8Class(unsigned i, unsigned j) {
    if (i % 4 == 0 && j % 4 == 0) return 0;
    if (i % 2 == 1 && j % 2 == 1) return 1;
    if (i % 4 == 2 && j % 4 == 2) return 2;
    if ((i % 4 == 0 && j % 2 == 1) || (i % 2 == 1 && j % 4 == 0)) return 3;
    if ((i % 4 == 0 && j % 4 == 2) || (i % 4 == 2 && j % 4 == 0)) return 4;
    return 5;
}

const uint8_t kDefault4x4Intra[16] = {6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42};
const uint8_t kDefault4x4Inter[16] = {10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34};
const uint8_t kDefault8x8Intra[64] = {
    6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25,
    25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31,
    31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42};
const uint8_t kDefault8x8Inter[64] = {
    9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22,
    22, 22, 22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27,
    27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35};

namespace {

// Clause 7.3.2.1.1.1 with the semantics of clause 7.4.2.1.1.1.
bool ParseList(BitReader &r, uint8_t *list, unsigned size, bool &useDefault) {
    int last = 8, next = 8;
    useDefault = false;
    for (unsigned j = 0; j < size; ++j) {
        if (next != 0) {
            const int delta = r.Se();
            if (delta < -128 || delta > 127) return false;
            next = (last + delta + 256) % 256;
            useDefault = j == 0 && next == 0;
        }
        list[j] = uint8_t(next == 0 ? last : next);
        last = list[j];
    }
    return !r.Error();
}

// The 12 lists of one level, each list in zig-zag order. 4x4 lists use the first 16 entries.
struct Level {
    uint8_t l[12][64];
};

const uint8_t *DefaultList(unsigned i) {
    switch (i) {
    case 0: case 1: case 2: return kDefault4x4Intra;
    case 3: case 4: case 5: return kDefault4x4Inter;
    default: return (i % 2) == 0 ? kDefault8x8Intra : kDefault8x8Inter; // 6, 8, 10 intra; 7, 9, 11 inter
    }
}

unsigned ListSize(unsigned i) { return i < 6 ? 16u : 64u; }

// The list of index i that the syntax gives, or null when the list is not present.
const uint8_t *SyntaxList(const ScalingMatrixSyntax &m, unsigned i) {
    if (!m.listPresent[i]) return nullptr;
    if (m.useDefault[i]) return DefaultList(i);
    return i < 6 ? m.list4x4[i] : m.list8x8[i - 6];
}

// The fall-back of Table 7-2 for the lists that are not present: index 0, 3, 6 and 7 take `firstFallback` (rule A:
// the default list; rule B: the sequence-level list), the others the list of the same level with the index of
// the "for i =" column.
void FillLevel(const ScalingMatrixSyntax &m, const Level *sequence, Level &out) {
    for (unsigned i = 0; i < 12; ++i) {
        const unsigned size = ListSize(i);
        const uint8_t *src = SyntaxList(m, i);
        if (!src) {
            if (i == 0 || i == 3 || i == 6 || i == 7) src = sequence ? sequence->l[i] : DefaultList(i);
            else src = out.l[i < 6 ? i - 1 : i - 2];
        }
        memcpy(out.l[i], src, size);
    }
}

} // namespace

bool ParseScalingMatrix(BitReader &r, unsigned count, ScalingMatrixSyntax &m) {
    m = ScalingMatrixSyntax{};
    m.present = true;
    if (count > 12) return false;
    for (unsigned i = 0; i < count; ++i) {
        m.listPresent[i] = r.Flag();
        if (!m.listPresent[i]) continue;
        uint8_t *dst = i < 6 ? m.list4x4[i] : m.list8x8[i - 6];
        if (!ParseList(r, dst, ListSize(i), m.useDefault[i])) return false;
    }
    return !r.Error();
}

ScalingLists DeriveScalingLists(const ScalingMatrixSyntax &sps, const ScalingMatrixSyntax &pps) {
    Level seq;
    if (sps.present) {
        FillLevel(sps, nullptr, seq);
    } else {
        memset(&seq, 16, sizeof(seq)); // Flat_4x4_16 and Flat_8x8_16
    }
    Level pic;
    // Which fall-back rule the picture level uses depends on seq_scaling_matrix_present_flag, not on the values of
    // the sequence-level lists: a list that the PPS does not send falls back by rule B (the sequence-level list)
    // only when the SPS sent a scaling matrix. When the SPS sent none, rule A applies and the list is the default
    // one, which is not the same as the flat sequence-level list. x264 writes its JVT matrices this way: the PPS
    // sets pic_scaling_matrix_present_flag and sends no list at all.
    // Clause 7.4.2.2, pic_scaling_list_present_flag, says it directly: a scaling list that the picture parameter
    // set does not send takes fall-back rule set A of Table 7-2 when seq_scaling_matrix_present_flag is 0, and
    // rule set B when it is 1. Rule A of Table 7-2 gives the default list for indices 0, 3, 6 and 7, and the
    // previous list for the chroma indices. No conformance stream of the H.264.1 set reaches this path.
    if (pps.present) FillLevel(pps, sps.present ? &seq : nullptr, pic);
    else pic = seq;
    ScalingLists s{};
    for (unsigned i = 0; i < 6; ++i) memcpy(s.list4x4[i], pic.l[i], 16);
    memcpy(s.list8x8[0], pic.l[6], 64); // Sl_8x8_Intra_Y
    memcpy(s.list8x8[1], pic.l[7], 64); // Sl_8x8_Inter_Y
    return s;
}

int ScalingSelfTest() {
    int failures = 0;
    // The scan visits every position once, and it is the zig-zag walk of Figure 8-9 (a): along the anti-diagonals,
    // up and to the right on an even diagonal, down and to the left on an odd one.
    {
        bool seen[64] = {};
        unsigned k = 0;
        for (unsigned d = 0; d < 15; ++d) {
            for (unsigned s = 0; s <= d; ++s) {
                const unsigned row = (d % 2) ? s : d - s, col = d - row;
                if (row > 7 || col > 7) continue;
                if (kZigZag8x8[k] != row * 8 + col) ++failures;
                ++k;
            }
        }
        for (unsigned i = 0; i < 64; ++i) {
            if (kZigZag8x8[i] > 63 || seen[kZigZag8x8[i]]) ++failures;
            else seen[kZigZag8x8[i]] = true;
        }
        if (k != 64) ++failures;
    }
    // Equation 8-317: 4 positions of class 0, 16 of class 1, 4 of class 2, 16 of class 3, 8 of class 4, 16 of class 5.
    {
        unsigned n[6] = {};
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = 0; j < 8; ++j) ++n[Norm8x8Class(i, j)];
        const unsigned expect[6] = {4, 16, 4, 16, 8, 16};
        for (unsigned c = 0; c < 6; ++c)
            if (n[c] != expect[c]) ++failures;
    }
    // The default 4x4 lists do not decrease along the scan. The default 8x8 matrices are symmetric: the weight of
    // row i, column j is the weight of row j, column i.
    for (const uint8_t *l : {kDefault4x4Intra, kDefault4x4Inter})
        for (unsigned i = 1; i < 16; ++i) if (l[i] < l[i - 1]) ++failures;
    for (const uint8_t *l : {kDefault8x8Intra, kDefault8x8Inter}) {
        uint8_t w[64];
        for (unsigned k = 0; k < 64; ++k) w[kZigZag8x8[k]] = l[k];
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = 0; j < 8; ++j) if (w[i * 8 + j] != w[j * 8 + i]) ++failures;
    }
    // Fall-back rules: an SPS with only list 1 present gives the default for 0 and list 1 for 2 (rule A). A PPS
    // without lists gives the sequence-level lists for 0, 3, 6 and 7 (rule B).
    {
        ScalingMatrixSyntax sps, pps;
        sps.present = true;
        sps.listPresent[1] = true;
        for (unsigned k = 0; k < 16; ++k) sps.list4x4[1][k] = uint8_t(20 + k);
        const ScalingLists a = DeriveScalingLists(sps, pps);
        if (memcmp(a.list4x4[0], kDefault4x4Intra, 16) != 0) ++failures;
        if (a.list4x4[2][5] != 25 || a.list4x4[1][0] != 20) ++failures;
        if (memcmp(a.list4x4[3], kDefault4x4Inter, 16) != 0) ++failures;
        if (memcmp(a.list8x8[1], kDefault8x8Inter, 64) != 0) ++failures;
        // Rule B takes list 1 from list 0 of the picture level, not from the sequence level.
        pps.present = true;
        const ScalingLists b = DeriveScalingLists(sps, pps);
        if (memcmp(b.list4x4[0], a.list4x4[0], 16) != 0 || memcmp(b.list4x4[1], kDefault4x4Intra, 16) != 0) ++failures;
        if (memcmp(b.list8x8, a.list8x8, sizeof(a.list8x8)) != 0) ++failures;
        const ScalingLists flat = DeriveScalingLists(ScalingMatrixSyntax{}, ScalingMatrixSyntax{});
        const ScalingLists f = ScalingLists::Flat();
        if (memcmp(&flat, &f, sizeof(f)) != 0) ++failures;
    }
    // A PPS that sets its matrix flag and sends no list, over an SPS that sent no matrix: rule A gives the default
    // lists, not the flat sequence-level ones. This is how x264 writes the JVT matrices.
    {
        ScalingMatrixSyntax pps;
        pps.present = true;
        const ScalingLists s = DeriveScalingLists(ScalingMatrixSyntax{}, pps);
        if (memcmp(s.list4x4[0], kDefault4x4Intra, 16) != 0) ++failures;
        if (memcmp(s.list4x4[1], kDefault4x4Intra, 16) != 0) ++failures; // copied down from list 0
        if (memcmp(s.list4x4[3], kDefault4x4Inter, 16) != 0) ++failures;
        if (memcmp(s.list8x8[0], kDefault8x8Intra, 64) != 0) ++failures;
        if (memcmp(s.list8x8[1], kDefault8x8Inter, 64) != 0) ++failures;
    }
    return failures;
}

} // namespace bc250::h264dec
