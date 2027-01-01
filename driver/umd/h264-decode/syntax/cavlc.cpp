// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "cavlc.h"
#include "h264_tables.h"
#include <string.h>

namespace bc250::h264dec {
using namespace bc250h264;
namespace {

// Finds the entry whose code is the prefix of the next bits. The tables hold at most 68 codes of at most
// 16 bits, so a scan by length is enough here; a lookup table replaces it when a measurement asks.
template <unsigned N>
int MatchCode(BitReader &r, const uint8_t (&len)[N], const uint8_t (&bits)[N]) {
    const uint32_t next = r.Peek(16);
    for (unsigned l = 1; l <= 16; ++l) {
        const uint32_t prefix = next >> (16 - l);
        for (unsigned i = 0; i < N; ++i) {
            if (len[i] == l && bits[i] == prefix) {
                r.Skip(l);
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}
// The same for a row of a two-dimensional table.
int MatchRow(BitReader &r, const uint8_t *len, const uint8_t *bits, unsigned n) {
    const uint32_t next = r.Peek(16);
    for (unsigned l = 1; l <= 16; ++l) {
        const uint32_t prefix = next >> (16 - l);
        for (unsigned i = 0; i < n; ++i) {
            if (len[i] == l && bits[i] == prefix) {
                r.Skip(l);
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

int ReadCoeffToken(BitReader &r, int nC) {
    if (nC == -1) return MatchCode(r, kCoeffTokenChromaDcLen, kCoeffTokenChromaDcBits);
    const unsigned table = nC < 2 ? 0 : nC < 4 ? 1 : nC < 8 ? 2 : 3;
    return MatchRow(r, kCoeffTokenLen[table], kCoeffTokenBits[table], 4 * 17);
}

} // namespace

bool ReadResidualBlockCavlc(BitReader &r, int nC, unsigned startIdx, unsigned endIdx, unsigned maxNumCoeff,
                            int32_t *coeffLevel, unsigned &totalCoeff) {
    for (unsigned i = 0; i < maxNumCoeff; ++i) coeffLevel[i] = 0;
    totalCoeff = 0;
    const int token = ReadCoeffToken(r, nC);
    if (token < 0) return false;
    const unsigned trailingOnes = static_cast<unsigned>(token) & 3u;
    totalCoeff = static_cast<unsigned>(token) >> 2;
    if (totalCoeff > maxNumCoeff || trailingOnes > totalCoeff) return false;
    if (totalCoeff == 0) return !r.Error();
    if (totalCoeff > endIdx - startIdx + 1) return false;

    int32_t levelVal[16];
    unsigned suffixLength = (totalCoeff > 10 && trailingOnes < 3) ? 1u : 0u;
    for (unsigned i = 0; i < totalCoeff; ++i) {
        if (i < trailingOnes) {
            levelVal[i] = 1 - 2 * static_cast<int32_t>(r.Bit()); // trailing_ones_sign_flag
            continue;
        }
        // Clause 9.2.2.1: level_prefix is the count of leading zero bits.
        unsigned levelPrefix = 0;
        while (!r.Bit()) {
            if (r.Error() || ++levelPrefix > 31) return false;
        }
        int32_t levelCode = static_cast<int32_t>((levelPrefix < 15 ? levelPrefix : 15u) << suffixLength);
        unsigned levelSuffixSize = suffixLength;
        if (levelPrefix == 14 && suffixLength == 0) levelSuffixSize = 4;
        if (levelPrefix >= 15) levelSuffixSize = levelPrefix - 3;
        if (levelSuffixSize > 0) levelCode += static_cast<int32_t>(r.Bits(levelSuffixSize));
        if (levelPrefix >= 15 && suffixLength == 0) levelCode += 15;
        if (levelPrefix >= 16) levelCode += (1 << (levelPrefix - 3)) - 4096;
        if (i == trailingOnes && trailingOnes < 3) levelCode += 2;
        levelVal[i] = (levelCode % 2 == 0) ? (levelCode + 2) >> 1 : (-levelCode - 1) >> 1;
        if (suffixLength == 0) suffixLength = 1;
        const int32_t a = levelVal[i] < 0 ? -levelVal[i] : levelVal[i];
        if (a > (3 << (suffixLength - 1)) && suffixLength < 6) ++suffixLength;
    }

    unsigned zerosLeft = 0;
    if (totalCoeff < endIdx - startIdx + 1) {
        int tz;
        if (maxNumCoeff == 4) {
            tz = MatchRow(r, kTotalZerosChromaDcLen[totalCoeff - 1], kTotalZerosChromaDcBits[totalCoeff - 1], 4);
        } else {
            tz = MatchRow(r, kTotalZerosLen[totalCoeff - 1], kTotalZerosBits[totalCoeff - 1], 16);
        }
        if (tz < 0) return false;
        zerosLeft = static_cast<unsigned>(tz);
    }
    if (zerosLeft + totalCoeff > endIdx - startIdx + 1) return false;

    unsigned runVal[16];
    for (unsigned i = 0; i + 1 < totalCoeff; ++i) {
        if (zerosLeft > 0) {
            const unsigned row = (zerosLeft < 7 ? zerosLeft : 7u) - 1;
            const int run = MatchRow(r, kRunBeforeLen[row], kRunBeforeBits[row], 16);
            if (run < 0 || static_cast<unsigned>(run) > zerosLeft) return false;
            runVal[i] = static_cast<unsigned>(run);
        } else {
            runVal[i] = 0;
        }
        zerosLeft -= runVal[i];
    }
    runVal[totalCoeff - 1] = zerosLeft;

    int coeffNum = -1;
    for (int i = static_cast<int>(totalCoeff) - 1; i >= 0; --i) {
        coeffNum += static_cast<int>(runVal[i]) + 1;
        coeffLevel[startIdx + static_cast<unsigned>(coeffNum)] = levelVal[i];
    }
    return !r.Error();
}

unsigned CavlcSelfTest() {
    unsigned failures = 0;
    auto check = [&](const uint8_t *len, const uint8_t *bits, unsigned n, auto decode) {
        for (unsigned i = 0; i < n; ++i) {
            if (!len[i]) continue;
            uint8_t buf[4] = {};
            const uint32_t v = uint32_t(bits[i]) << (32 - len[i]);
            buf[0] = uint8_t(v >> 24); buf[1] = uint8_t(v >> 16); buf[2] = uint8_t(v >> 8); buf[3] = uint8_t(v);
            BitReader r(buf, 4);
            if (decode(r) != static_cast<int>(i) || r.Position() != len[i]) ++failures;
        }
    };
    for (unsigned t = 0; t < 4; ++t) {
        const int nC = t == 0 ? 0 : t == 1 ? 2 : t == 2 ? 4 : 8;
        check(kCoeffTokenLen[t], kCoeffTokenBits[t], 4 * 17, [&](BitReader &r) { return ReadCoeffToken(r, nC); });
    }
    check(kCoeffTokenChromaDcLen, kCoeffTokenChromaDcBits, 4 * 5, [](BitReader &r) { return ReadCoeffToken(r, -1); });
    for (unsigned row = 0; row < 15; ++row)
        check(kTotalZerosLen[row], kTotalZerosBits[row], 16,
              [&](BitReader &r) { return MatchRow(r, kTotalZerosLen[row], kTotalZerosBits[row], 16); });
    for (unsigned row = 0; row < 7; ++row)
        check(kRunBeforeLen[row], kRunBeforeBits[row], 16,
              [&](BitReader &r) { return MatchRow(r, kRunBeforeLen[row], kRunBeforeBits[row], 16); });
    return failures;
}

} // namespace bc250::h264dec
