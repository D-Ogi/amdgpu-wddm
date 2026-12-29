// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "reconstruct.h"
#include "../syntax/params.h"
#include <string.h>

namespace bc250::h264dec {
namespace {

// The luma4x4BlkIdx positions in 4x4 units (clause 6.4.3).
constexpr uint8_t kBx[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
constexpr uint8_t kBy[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};

int Clip3(int lo, int hi, int v) { return v < lo ? lo : v > hi ? hi : v; }
int Clip1(int v) { return Clip3(0, 255, v); }
int Abs(int v) { return v < 0 ? -v : v; }

unsigned PopCount(uint32_t v) {
    unsigned n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

// Plane access: the stride is the plane width.
struct Plane {
    uint8_t *p;
    int w, h;
    uint8_t &At(int x, int y) { return p[size_t(y) * size_t(w) + size_t(x)]; }
    int Clamped(int x, int y) const { return p[size_t(Clip3(0, h - 1, y)) * size_t(w) + size_t(Clip3(0, w - 1, x))]; }
};
Plane LumaOf(Frame &f) { return {f.y.data(), int(f.width), int(f.height)}; }
Plane ChromaOf(Frame &f, unsigned c) { return {(c ? f.cr : f.cb).data(), int(f.width / 2), int(f.height / 2)}; }
Plane LumaOf(const Frame &f) { return LumaOf(const_cast<Frame &>(f)); }
Plane ChromaOf(const Frame &f, unsigned c) { return ChromaOf(const_cast<Frame &>(f), c); }

// Clause 8.5.12.2 and 8.5.14: the inverse transform of one 4x4 block, rows first, and the addition to the
// prediction. `d` is in raster order (row, column).
void AddResidual4x4(const int16_t *coeffs, int pred[16], uint8_t *dst, int stride) {
    int d[16];
    if (coeffs) {
        for (unsigned i = 0; i < 16; ++i) d[i] = coeffs[i];
        for (unsigned i = 0; i < 4; ++i) {
            const int d0 = d[i * 4], d1 = d[i * 4 + 1], d2 = d[i * 4 + 2], d3 = d[i * 4 + 3];
            const int e0 = d0 + d2, e1 = d0 - d2, e2 = (d1 >> 1) - d3, e3 = d1 + (d3 >> 1);
            d[i * 4] = e0 + e3; d[i * 4 + 1] = e1 + e2; d[i * 4 + 2] = e1 - e2; d[i * 4 + 3] = e0 - e3;
        }
        for (unsigned j = 0; j < 4; ++j) {
            const int f0 = d[j], f1 = d[4 + j], f2 = d[8 + j], f3 = d[12 + j];
            const int g0 = f0 + f2, g1 = f0 - f2, g2 = (f1 >> 1) - f3, g3 = f1 + (f3 >> 1);
            d[j] = g0 + g3; d[4 + j] = g1 + g2; d[8 + j] = g1 - g2; d[12 + j] = g0 - g3;
        }
        for (unsigned i = 0; i < 16; ++i) d[i] = (d[i] + 32) >> 6;
    } else {
        for (unsigned i = 0; i < 16; ++i) d[i] = 0;
    }
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) dst[size_t(y) * size_t(stride) + x] = uint8_t(Clip1(pred[y * 4 + x] + d[y * 4 + x]));
}

// Clause 8.5.13.2: one pass of the 8x8 inverse transform over 8 values, s[k * step].
void Inverse8(int *s, unsigned step) {
    const int d0 = s[0], d1 = s[step], d2 = s[2 * step], d3 = s[3 * step];
    const int d4 = s[4 * step], d5 = s[5 * step], d6 = s[6 * step], d7 = s[7 * step];
    const int e0 = d0 + d4, e1 = -d3 + d5 - d7 - (d7 >> 1), e2 = d0 - d4, e3 = d1 + d7 - d3 - (d3 >> 1);
    const int e4 = (d2 >> 1) - d6, e5 = -d1 + d7 + d5 + (d5 >> 1), e6 = d2 + (d6 >> 1), e7 = d3 + d5 + d1 + (d1 >> 1);
    const int f0 = e0 + e6, f1 = e1 + (e7 >> 2), f2 = e2 + e4, f3 = e3 + (e5 >> 2);
    const int f4 = e2 - e4, f5 = (e3 >> 2) - e5, f6 = e0 - e6, f7 = e7 - (e1 >> 2);
    s[0] = f0 + f7; s[step] = f2 + f5; s[2 * step] = f4 + f3; s[3 * step] = f6 + f1;
    s[4 * step] = f6 - f1; s[5 * step] = f4 - f3; s[6 * step] = f2 - f5; s[7 * step] = f0 - f7;
}

// Clause 8.5.13.2 and 8.5.14 for one 8x8 block: rows, then columns, then the addition to the prediction. `coeffs`
// is in raster order, null for a block without residual.
void AddResidual8x8(const int16_t *coeffs, const int pred[64], uint8_t *dst, int stride) {
    int d[64] = {};
    if (coeffs) {
        for (unsigned i = 0; i < 64; ++i) d[i] = coeffs[i];
        for (unsigned i = 0; i < 8; ++i) Inverse8(d + i * 8, 1);
        for (unsigned j = 0; j < 8; ++j) Inverse8(d + j, 8);
        for (unsigned i = 0; i < 64; ++i) d[i] = (d[i] + 32) >> 6;
    }
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) dst[size_t(y) * size_t(stride) + x] = uint8_t(Clip1(pred[y * 8 + x] + d[y * 8 + x]));
}

class MbReconstructor {
public:
    MbReconstructor(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
                    const Frame *conceal, Frame &out)
        : m_pic(pic), m_surfaces(surfaces), m_surfaceCount(surfaceCount), m_conceal(conceal), m_y(LumaOf(out)), m_c{ChromaOf(out, 0), ChromaOf(out, 1)} {}

    void Run() {
        for (unsigned a = 0; a < m_pic.mbs.size(); ++a) {
            m_mbx = int(a % m_pic.widthMbs);
            m_mby = int(a / m_pic.widthMbs);
            m_rec = &m_pic.mbs[a];
            m_mot = &m_pic.motion[a];
            switch (m_rec->kind) {
            case kMbIntraPcm: Pcm(); break;
            case kMbIntra4x4: Intra4x4(); IntraChroma(); break;
            case kMbIntra8x8: Intra8x8(); IntraChroma(); break;
            case kMbIntra16x16: Intra16x16(); IntraChroma(); break;
            case kMbInter: Inter(); break;
            default: Conceal(); break;
            }
        }
    }

private:
    const DecodedPicture &m_pic;
    const Frame *const *m_surfaces;
    unsigned m_surfaceCount;
    const Frame *m_conceal;
    Plane m_y;
    Plane m_c[2];
    int m_mbx = 0, m_mby = 0;
    const MbRecord *m_rec = nullptr;
    const MbMotion *m_mot = nullptr;

    // The stored coefficients of block b (0..15 luma, 16..19 Cb, 20..23 Cr), or null when it has none. For an 8x8
    // transform block, b is its first 4x4 block and the 64 values follow in raster order.
    const int16_t *Coeffs(unsigned b) const {
        if (!(m_rec->codedMask & (1u << b))) return nullptr;
        return m_pic.coeffs.data() + m_rec->coeffOffset + PopCount(m_rec->codedMask & ((1u << b) - 1u)) * 16u;
    }
    bool Avail(uint8_t bit) const { return (m_rec->neighbours & bit) != 0; }

    void Pcm() {
        const uint8_t *s = m_pic.pcm.data() + m_rec->coeffOffset;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) m_y.At(m_mbx * 16 + x, m_mby * 16 + y) = *s++;
        for (unsigned c = 0; c < 2; ++c)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) m_c[c].At(m_mbx * 8 + x, m_mby * 8 + y) = *s++;
    }

    void Conceal() {
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const int X = m_mbx * 16 + x, Y = m_mby * 16 + y;
                m_y.At(X, Y) = m_conceal ? uint8_t(LumaOf(*m_conceal).Clamped(X, Y)) : 128;
            }
        for (unsigned c = 0; c < 2; ++c)
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const int X = m_mbx * 8 + x, Y = m_mby * 8 + y;
                    m_c[c].At(X, Y) = m_conceal ? uint8_t(ChromaOf(*m_conceal, c).Clamped(X, Y)) : 128;
                }
    }

    // Clause 8.3.1.2.
    void Intra4x4() {
        for (unsigned blk = 0; blk < 16; ++blk) {
            const int bx = kBx[blk], by = kBy[blk];
            const int x0 = m_mbx * 16 + bx * 4, y0 = m_mby * 16 + by * 4;
            const bool left = bx > 0 || Avail(kIntraAvailA);
            const bool top = by > 0 || Avail(kIntraAvailB);
            const bool corner = (bx > 0 && by > 0) || (bx == 0 && by > 0 && Avail(kIntraAvailA)) ||
                                (by == 0 && bx > 0 && Avail(kIntraAvailB)) || (bx == 0 && by == 0 && Avail(kIntraAvailD));
            bool topRight;
            if (by == 0) topRight = bx < 3 ? Avail(kIntraAvailB) : Avail(kIntraAvailC);
            else topRight = bx < 3 && blk != 3 && blk != 11;
            int t[9]; // t[0] = p[-1,-1], t[1 + x] = p[x,-1] for x = 0..7
            int l[5]; // l[0] = p[-1,-1], l[1 + y] = p[-1,y]
            t[0] = l[0] = corner ? m_y.At(x0 - 1, y0 - 1) : 0;
            for (int x = 0; x < 4; ++x) t[1 + x] = top ? m_y.At(x0 + x, y0 - 1) : 0;
            for (int x = 4; x < 8; ++x) t[1 + x] = top ? (topRight ? m_y.At(x0 + x, y0 - 1) : t[4]) : 0;
            for (int y = 0; y < 4; ++y) l[1 + y] = left ? m_y.At(x0 - 1, y0 + y) : 0;
            auto P = [&](int x, int y) { return y < 0 ? t[1 + x] : l[1 + y]; }; // p[x,y] with x or y = -1
            const unsigned mode = (m_rec->intraModes[blk >> 3] >> ((blk & 7) * 4)) & 15u;
            int pred[16];
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    int v = 128;
                    switch (mode) {
                    case 0: v = P(x, -1); break;
                    case 1: v = P(-1, y); break;
                    case 2: {
                        int s = 0;
                        if (top && left) { for (int k = 0; k < 4; ++k) s += P(k, -1) + P(-1, k); v = (s + 4) >> 3; }
                        else if (left) { for (int k = 0; k < 4; ++k) s += P(-1, k); v = (s + 2) >> 2; }
                        else if (top) { for (int k = 0; k < 4; ++k) s += P(k, -1); v = (s + 2) >> 2; }
                        break;
                    }
                    case 3:
                        if (x == 3 && y == 3) v = (P(6, -1) + 3 * P(7, -1) + 2) >> 2;
                        else v = (P(x + y, -1) + 2 * P(x + y + 1, -1) + P(x + y + 2, -1) + 2) >> 2;
                        break;
                    case 4:
                        if (x > y) v = (P(x - y - 2, -1) + 2 * P(x - y - 1, -1) + P(x - y, -1) + 2) >> 2;
                        else if (x < y) v = (P(-1, y - x - 2) + 2 * P(-1, y - x - 1) + P(-1, y - x) + 2) >> 2;
                        else v = (P(0, -1) + 2 * P(-1, -1) + P(-1, 0) + 2) >> 2;
                        break;
                    case 5: {
                        const int z = 2 * x - y;
                        if (z >= 0 && (z & 1) == 0) v = (P(x - (y >> 1) - 1, -1) + P(x - (y >> 1), -1) + 1) >> 1;
                        else if (z >= 0) v = (P(x - (y >> 1) - 2, -1) + 2 * P(x - (y >> 1) - 1, -1) + P(x - (y >> 1), -1) + 2) >> 2;
                        else if (z == -1) v = (P(-1, 0) + 2 * P(-1, -1) + P(0, -1) + 2) >> 2;
                        else v = (P(-1, y - 1) + 2 * P(-1, y - 2) + P(-1, y - 3) + 2) >> 2;
                        break;
                    }
                    case 6: {
                        const int z = 2 * y - x;
                        if (z >= 0 && (z & 1) == 0) v = (P(-1, y - (x >> 1) - 1) + P(-1, y - (x >> 1)) + 1) >> 1;
                        else if (z >= 0) v = (P(-1, y - (x >> 1) - 2) + 2 * P(-1, y - (x >> 1) - 1) + P(-1, y - (x >> 1)) + 2) >> 2;
                        else if (z == -1) v = (P(-1, 0) + 2 * P(-1, -1) + P(0, -1) + 2) >> 2;
                        else v = (P(x - 1, -1) + 2 * P(x - 2, -1) + P(x - 3, -1) + 2) >> 2;
                        break;
                    }
                    case 7:
                        if ((y & 1) == 0) v = (P(x + (y >> 1), -1) + P(x + (y >> 1) + 1, -1) + 1) >> 1;
                        else v = (P(x + (y >> 1), -1) + 2 * P(x + (y >> 1) + 1, -1) + P(x + (y >> 1) + 2, -1) + 2) >> 2;
                        break;
                    case 8: {
                        const int z = x + 2 * y;
                        if (z < 5 && (z & 1) == 0) v = (P(-1, y + (x >> 1)) + P(-1, y + (x >> 1) + 1) + 1) >> 1;
                        else if (z < 5) v = (P(-1, y + (x >> 1)) + 2 * P(-1, y + (x >> 1) + 1) + P(-1, y + (x >> 1) + 2) + 2) >> 2;
                        else if (z == 5) v = (P(-1, 2) + 3 * P(-1, 3) + 2) >> 2;
                        else v = P(-1, 3);
                        break;
                    }
                    default: break;
                    }
                    pred[y * 4 + x] = v;
                }
            }
            AddResidual4x4(Coeffs(blk), pred, &m_y.At(x0, y0), m_y.w);
        }
    }

    // Clause 8.3.2.2: the samples of one 8x8 block, then the residual.
    void Intra8x8() {
        for (unsigned b8 = 0; b8 < 4; ++b8) {
            const int bx = int(b8 & 1), by = int(b8 >> 1);
            const int x0 = m_mbx * 16 + bx * 8, y0 = m_mby * 16 + by * 8;
            const bool left = bx > 0 || Avail(kIntraAvailA);
            const bool top = by > 0 || Avail(kIntraAvailB);
            const bool corner = b8 == 3 || (b8 == 0 && Avail(kIntraAvailD)) || (b8 == 1 && Avail(kIntraAvailB)) ||
                                (b8 == 2 && Avail(kIntraAvailA));
            // p[x, -1] for x = 8..15: the macroblock above (block 0), above right (block 1), the current macroblock
            // (block 2, decoded before), and never for block 3.
            const bool topRight = b8 == 0 ? Avail(kIntraAvailB) : b8 == 1 ? Avail(kIntraAvailC) : b8 == 2;
            int t[16], l[8], c = 0; // p[x, -1], p[-1, y], p[-1, -1]
            for (int x = 0; x < 16; ++x) t[x] = top ? m_y.At(x0 + (x < 8 || topRight ? x : 7), y0 - 1) : 0;
            for (int y = 0; y < 8; ++y) l[y] = left ? m_y.At(x0 - 1, y0 + y) : 0;
            if (corner) c = m_y.At(x0 - 1, y0 - 1);

            // Clause 8.3.2.2.1: the reference sample filtering. After the substitution above, the top row is either
            // available in full or not at all.
            // An unavailable neighbour reads as 0, as in Intra4x4(): a mode that needs it is not signalled.
            int ft[16] = {}, fl[8] = {}, fc = c;
            if (top) {
                ft[0] = corner ? (c + 2 * t[0] + t[1] + 2) >> 2 : (3 * t[0] + t[1] + 2) >> 2;
                for (int x = 1; x < 15; ++x) ft[x] = (t[x - 1] + 2 * t[x] + t[x + 1] + 2) >> 2;
                ft[15] = (t[14] + 3 * t[15] + 2) >> 2;
            }
            if (corner) {
                if (top && left) fc = (t[0] + 2 * c + l[0] + 2) >> 2;
                else if (top) fc = (3 * c + t[0] + 2) >> 2;
                else if (left) fc = (3 * c + l[0] + 2) >> 2;
            }
            if (left) {
                fl[0] = corner ? (c + 2 * l[0] + l[1] + 2) >> 2 : (3 * l[0] + l[1] + 2) >> 2;
                for (int y = 1; y < 7; ++y) fl[y] = (l[y - 1] + 2 * l[y] + l[y + 1] + 2) >> 2;
                fl[7] = (l[6] + 3 * l[7] + 2) >> 2;
            }
            // p'[x, y] with x = -1 or y = -1.
            auto P = [&](int x, int y) { return y < 0 ? (x < 0 ? fc : ft[x]) : fl[y]; };

            const unsigned mode = (m_rec->intraModes[0] >> (b8 * 4)) & 15u;
            int pred[64];
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    int v = 128;
                    switch (mode) {
                    case 0: v = P(x, -1); break;
                    case 1: v = P(-1, y); break;
                    case 2: {
                        int s = 0;
                        if (top && left) { for (int k = 0; k < 8; ++k) s += P(k, -1) + P(-1, k); v = (s + 8) >> 4; }
                        else if (left) { for (int k = 0; k < 8; ++k) s += P(-1, k); v = (s + 4) >> 3; }
                        else if (top) { for (int k = 0; k < 8; ++k) s += P(k, -1); v = (s + 4) >> 3; }
                        break;
                    }
                    case 3:
                        if (x == 7 && y == 7) v = (P(14, -1) + 3 * P(15, -1) + 2) >> 2;
                        else v = (P(x + y, -1) + 2 * P(x + y + 1, -1) + P(x + y + 2, -1) + 2) >> 2;
                        break;
                    case 4:
                        if (x > y) v = (P(x - y - 2, -1) + 2 * P(x - y - 1, -1) + P(x - y, -1) + 2) >> 2;
                        else if (x < y) v = (P(-1, y - x - 2) + 2 * P(-1, y - x - 1) + P(-1, y - x) + 2) >> 2;
                        else v = (P(0, -1) + 2 * P(-1, -1) + P(-1, 0) + 2) >> 2;
                        break;
                    case 5: {
                        const int z = 2 * x - y;
                        if (z >= 0 && (z & 1) == 0) v = (P(x - (y >> 1) - 1, -1) + P(x - (y >> 1), -1) + 1) >> 1;
                        else if (z >= 0) v = (P(x - (y >> 1) - 2, -1) + 2 * P(x - (y >> 1) - 1, -1) + P(x - (y >> 1), -1) + 2) >> 2;
                        else if (z == -1) v = (P(-1, 0) + 2 * P(-1, -1) + P(0, -1) + 2) >> 2;
                        else v = (P(-1, y - 2 * x - 1) + 2 * P(-1, y - 2 * x - 2) + P(-1, y - 2 * x - 3) + 2) >> 2;
                        break;
                    }
                    case 6: {
                        const int z = 2 * y - x;
                        if (z >= 0 && (z & 1) == 0) v = (P(-1, y - (x >> 1) - 1) + P(-1, y - (x >> 1)) + 1) >> 1;
                        else if (z >= 0) v = (P(-1, y - (x >> 1) - 2) + 2 * P(-1, y - (x >> 1) - 1) + P(-1, y - (x >> 1)) + 2) >> 2;
                        else if (z == -1) v = (P(-1, 0) + 2 * P(-1, -1) + P(0, -1) + 2) >> 2;
                        else v = (P(x - 2 * y - 1, -1) + 2 * P(x - 2 * y - 2, -1) + P(x - 2 * y - 3, -1) + 2) >> 2;
                        break;
                    }
                    case 7:
                        if ((y & 1) == 0) v = (P(x + (y >> 1), -1) + P(x + (y >> 1) + 1, -1) + 1) >> 1;
                        else v = (P(x + (y >> 1), -1) + 2 * P(x + (y >> 1) + 1, -1) + P(x + (y >> 1) + 2, -1) + 2) >> 2;
                        break;
                    case 8: {
                        const int z = x + 2 * y;
                        if (z < 13 && (z & 1) == 0) v = (P(-1, y + (x >> 1)) + P(-1, y + (x >> 1) + 1) + 1) >> 1;
                        else if (z < 13) v = (P(-1, y + (x >> 1)) + 2 * P(-1, y + (x >> 1) + 1) + P(-1, y + (x >> 1) + 2) + 2) >> 2;
                        else if (z == 13) v = (P(-1, 6) + 3 * P(-1, 7) + 2) >> 2;
                        else v = P(-1, 7);
                        break;
                    }
                    default: break;
                    }
                    pred[y * 8 + x] = v;
                }
            }
            AddResidual8x8(Coeffs(b8 * 4), pred, &m_y.At(x0, y0), m_y.w);
        }
    }

    // Clause 8.3.3.
    void Intra16x16() {
        const int x0 = m_mbx * 16, y0 = m_mby * 16;
        const bool left = Avail(kIntraAvailA), top = Avail(kIntraAvailB), corner = Avail(kIntraAvailD);
        int t[17], l[17]; // index 0 is p[-1,-1]
        t[0] = l[0] = corner ? m_y.At(x0 - 1, y0 - 1) : 0;
        for (int k = 0; k < 16; ++k) {
            t[1 + k] = top ? m_y.At(x0 + k, y0 - 1) : 0;
            l[1 + k] = left ? m_y.At(x0 - 1, y0 + k) : 0;
        }
        int pred[256];
        const unsigned mode = m_rec->intra16Mode;
        if (mode == 3) {
            int H = 0, V = 0;
            for (int k = 0; k < 8; ++k) {
                H += (k + 1) * (t[1 + 8 + k] - t[1 + 6 - k]);
                V += (k + 1) * (l[1 + 8 + k] - l[1 + 6 - k]);
            }
            const int a = 16 * (l[16] + t[16]);
            const int b = (5 * H + 32) >> 6, c = (5 * V + 32) >> 6;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x) pred[y * 16 + x] = Clip1((a + b * (x - 7) + c * (y - 7) + 16) >> 5);
        } else {
            int dc = 128;
            if (mode == 2) {
                int st = 0, sl = 0;
                for (int k = 0; k < 16; ++k) { st += t[1 + k]; sl += l[1 + k]; }
                if (top && left) dc = (st + sl + 16) >> 5;
                else if (left) dc = (sl + 8) >> 4;
                else if (top) dc = (st + 8) >> 4;
            }
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    pred[y * 16 + x] = mode == 0 ? t[1 + x] : mode == 1 ? l[1 + y] : dc;
        }
        for (unsigned blk = 0; blk < 16; ++blk) {
            const int bx = kBx[blk] * 4, by = kBy[blk] * 4;
            int p4[16];
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x) p4[y * 4 + x] = pred[(by + y) * 16 + bx + x];
            AddResidual4x4(Coeffs(blk), p4, &m_y.At(x0 + bx, y0 + by), m_y.w);
        }
    }

    // Clause 8.3.4 for 4:2:0.
    void IntraChroma() {
        const bool left = Avail(kIntraAvailA), top = Avail(kIntraAvailB), corner = Avail(kIntraAvailD);
        for (unsigned c = 0; c < 2; ++c) {
            Plane &pl = m_c[c];
            const int x0 = m_mbx * 8, y0 = m_mby * 8;
            int t[9], l[9];
            t[0] = l[0] = corner ? pl.At(x0 - 1, y0 - 1) : 0;
            for (int k = 0; k < 8; ++k) {
                t[1 + k] = top ? pl.At(x0 + k, y0 - 1) : 0;
                l[1 + k] = left ? pl.At(x0 - 1, y0 + k) : 0;
            }
            int pred[64];
            const unsigned mode = m_rec->chromaMode;
            if (mode == 0) {
                for (int b = 0; b < 4; ++b) {
                    const int xO = (b & 1) * 4, yO = (b >> 1) * 4;
                    int st = 0, sl = 0;
                    for (int k = 0; k < 4; ++k) { st += t[1 + xO + k]; sl += l[1 + yO + k]; }
                    int dc = 128;
                    if ((xO == 0 && yO == 0) || (xO > 0 && yO > 0)) {
                        if (top && left) dc = (st + sl + 4) >> 3;
                        else if (left) dc = (sl + 2) >> 2;
                        else if (top) dc = (st + 2) >> 2;
                    } else if (xO > 0) {
                        if (top) dc = (st + 2) >> 2;
                        else if (left) dc = (sl + 2) >> 2;
                    } else {
                        if (left) dc = (sl + 2) >> 2;
                        else if (top) dc = (st + 2) >> 2;
                    }
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) pred[(yO + y) * 8 + xO + x] = dc;
                }
            } else if (mode == 1) {
                for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) pred[y * 8 + x] = l[1 + y];
            } else if (mode == 2) {
                for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) pred[y * 8 + x] = t[1 + x];
            } else {
                int H = 0, V = 0;
                for (int k = 0; k < 4; ++k) {
                    H += (k + 1) * (t[1 + 4 + k] - t[1 + 2 - k]);
                    V += (k + 1) * (l[1 + 4 + k] - l[1 + 2 - k]);
                }
                const int a = 16 * (l[8] + t[8]);
                const int b = (34 * H + 32) >> 6, cc = (34 * V + 32) >> 6;
                for (int y = 0; y < 8; ++y)
                    for (int x = 0; x < 8; ++x) pred[y * 8 + x] = Clip1((a + b * (x - 3) + cc * (y - 3) + 16) >> 5);
            }
            AddChroma(c, pred);
        }
    }

    void AddChroma(unsigned c, const int pred[64]) {
        Plane &pl = m_c[c];
        for (unsigned b = 0; b < 4; ++b) {
            const int xO = int(b & 1) * 4, yO = int(b >> 1) * 4;
            int p4[16];
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x) p4[y * 4 + x] = pred[(yO + y) * 8 + xO + x];
            AddResidual4x4(Coeffs(16 + c * 4 + b), p4, &pl.At(m_mbx * 8 + xO, m_mby * 8 + yO), pl.w);
        }
    }

    // Clause 8.4.2.2.1: one luma sample at full-sample position (xInt, yInt) with fraction (xFrac, yFrac).
    static int LumaSample(const Plane &r, int xI, int yI, int xF, int yF) {
        auto G = [&](int x, int y) { return r.Clamped(x, y); };
        auto tap = [](int e, int f, int g, int h, int i, int j) { return e - 5 * f + 20 * g + 20 * h - 5 * i + j; };
        auto b1 = [&](int x, int y) { return tap(G(x - 2, y), G(x - 1, y), G(x, y), G(x + 1, y), G(x + 2, y), G(x + 3, y)); };
        auto h1 = [&](int x, int y) { return tap(G(x, y - 2), G(x, y - 1), G(x, y), G(x, y + 1), G(x, y + 2), G(x, y + 3)); };
        auto bH = [&](int x, int y) { return Clip1((b1(x, y) + 16) >> 5); };
        auto hV = [&](int x, int y) { return Clip1((h1(x, y) + 16) >> 5); };
        auto jC = [&](int x, int y) {
            const int j1 = tap(b1(x, y - 2), b1(x, y - 1), b1(x, y), b1(x, y + 1), b1(x, y + 2), b1(x, y + 3));
            return Clip1((j1 + 512) >> 10);
        };
        const int x = xI, y = yI;
        switch (yF * 4 + xF) {
        case 0: return G(x, y);
        case 1: return (G(x, y) + bH(x, y) + 1) >> 1;          // a
        case 2: return bH(x, y);                               // b
        case 3: return (bH(x, y) + G(x + 1, y) + 1) >> 1;      // c
        case 4: return (G(x, y) + hV(x, y) + 1) >> 1;          // d
        case 5: return (bH(x, y) + hV(x, y) + 1) >> 1;         // e
        case 6: return (bH(x, y) + jC(x, y) + 1) >> 1;         // f
        case 7: return (bH(x, y) + hV(x + 1, y) + 1) >> 1;     // g
        case 8: return hV(x, y);                               // h
        case 9: return (hV(x, y) + jC(x, y) + 1) >> 1;         // i
        case 10: return jC(x, y);                              // j
        case 11: return (jC(x, y) + hV(x + 1, y) + 1) >> 1;    // k
        case 12: return (G(x, y + 1) + hV(x, y) + 1) >> 1;     // n
        case 13: return (hV(x, y) + bH(x, y + 1) + 1) >> 1;    // p
        case 14: return (jC(x, y) + bH(x, y + 1) + 1) >> 1;    // q
        default: return (hV(x + 1, y) + bH(x, y + 1) + 1) >> 1; // r
        }
    }

    const Frame *Surface(uint8_t s) const {
        if (s == kNoSurface || s >= m_surfaceCount) return nullptr;
        return m_surfaces[s];
    }

    // Clause 8.4.2.3: the weighted sample prediction from the list predictions a (L0) and b (L1). Bit 0 of `flags`
    // is predFlagL0 and bit 1 predFlagL1. comp is 0 for luma, 1 for Cb and 2 for Cr.
    int Weighted(int a, int b, unsigned flags, const int refIdx[2], unsigned comp) const {
        const SliceRecord &s = m_pic.slices[m_rec->slice];
        if (flags == 3 && s.weightMode == kWeightImplicit) { // clause 8.4.2.3.1: logWD 5, offsets 0
            const int w1 = m_pic.implicitWeights[s.implicitOffset + unsigned(refIdx[0]) * 32 + unsigned(refIdx[1])];
            return Clip1((a * (64 - w1) + b * w1 + 32) >> 6);
        }
        if (s.weightMode != kWeightExplicit) return flags == 3 ? (a + b + 1) >> 1 : flags == 1 ? a : b; // 8.4.2.3.1
        const int logWD = comp ? s.chromaLog2Wd : s.lumaLog2Wd;
        if (flags == 3) { // clause 8.4.2.3.2, both lists
            const int w0 = s.weights[0][refIdx[0]][comp][0], o0 = s.weights[0][refIdx[0]][comp][1];
            const int w1 = s.weights[1][refIdx[1]][comp][0], o1 = s.weights[1][refIdx[1]][comp][1];
            return Clip1(((a * w0 + b * w1 + (1 << logWD)) >> (logWD + 1)) + ((o0 + o1 + 1) >> 1));
        }
        const unsigned l = flags == 1 ? 0 : 1;
        const int v = l ? b : a;
        const int w = s.weights[l][refIdx[l]][comp][0], o = s.weights[l][refIdx[l]][comp][1];
        if (logWD >= 1) return Clip1(((v * w + (1 << (logWD - 1))) >> logWD) + o);
        return Clip1(v * w + o);
    }

    // Clause 8.4.2 for a P or B macroblock: the prediction of each list, then the weighted prediction.
    void Inter() {
        int predY[256], predC[2][64];
        for (unsigned blk = 0; blk < 16; ++blk) {
            const unsigned part = (kBy[blk] >> 1) * 2 + (kBx[blk] >> 1);
            const int refIdx[2] = {m_mot->refIdx[0][part], m_mot->refIdx[1][part]};
            const Frame *ref[2] = {nullptr, nullptr};
            unsigned flags = 0;
            bool missing = false;
            for (unsigned l = 0; l < 2; ++l) {
                if (refIdx[l] < 0) continue;
                flags |= 1u << l;
                ref[l] = Surface(m_mot->refSurface[l][part]);
                if (!ref[l]) missing = true;
            }
            // A block without a usable reference predicts mid grey.
            const bool usable = flags != 0 && !missing;
            const int bx = kBx[blk] * 4, by = kBy[blk] * 4;
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    int v[2] = {128, 128};
                    for (unsigned l = 0; usable && l < 2; ++l) {
                        if (!(flags & (1u << l))) continue;
                        const int mvx = m_mot->mv[l][blk][0], mvy = m_mot->mv[l][blk][1];
                        const int xI = m_mbx * 16 + bx + x + (mvx >> 2), yI = m_mby * 16 + by + y + (mvy >> 2);
                        v[l] = LumaSample(LumaOf(*ref[l]), xI, yI, mvx & 3, mvy & 3);
                    }
                    predY[(by + y) * 16 + bx + x] = usable ? Weighted(v[0], v[1], flags, refIdx, 0) : 128;
                }
            }
            // Clause 8.4.2.2.2: the chroma 2x2 block under this luma block, 1/8 sample vector.
            for (unsigned c = 0; c < 2; ++c) {
                for (int y = 0; y < 2; ++y) {
                    for (int x = 0; x < 2; ++x) {
                        int v[2] = {128, 128};
                        for (unsigned l = 0; usable && l < 2; ++l) {
                            if (!(flags & (1u << l))) continue;
                            const int mvx = m_mot->mv[l][blk][0], mvy = m_mot->mv[l][blk][1];
                            const Plane pl = ChromaOf(*ref[l], c);
                            const int xI = m_mbx * 8 + bx / 2 + x + (mvx >> 3), yI = m_mby * 8 + by / 2 + y + (mvy >> 3);
                            const int xF = mvx & 7, yF = mvy & 7;
                            const int A = pl.Clamped(xI, yI), B = pl.Clamped(xI + 1, yI);
                            const int C = pl.Clamped(xI, yI + 1), D = pl.Clamped(xI + 1, yI + 1);
                            v[l] = ((8 - xF) * (8 - yF) * A + xF * (8 - yF) * B + (8 - xF) * yF * C + xF * yF * D + 32) >> 6;
                        }
                        predC[c][(by / 2 + y) * 8 + bx / 2 + x] = usable ? Weighted(v[0], v[1], flags, refIdx, 1 + c) : 128;
                    }
                }
            }
        }
        if (m_rec->flags & kMbTransform8x8) {
            for (unsigned b8 = 0; b8 < 4; ++b8) {
                const int bx = int(b8 & 1) * 8, by = int(b8 >> 1) * 8;
                int p8[64];
                for (int y = 0; y < 8; ++y)
                    for (int x = 0; x < 8; ++x) p8[y * 8 + x] = predY[(by + y) * 16 + bx + x];
                AddResidual8x8(Coeffs(b8 * 4), p8, &m_y.At(m_mbx * 16 + bx, m_mby * 16 + by), m_y.w);
            }
        } else {
            for (unsigned blk = 0; blk < 16; ++blk) {
                const int bx = kBx[blk] * 4, by = kBy[blk] * 4;
                int p4[16];
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x) p4[y * 4 + x] = predY[(by + y) * 16 + bx + x];
                AddResidual4x4(Coeffs(blk), p4, &m_y.At(m_mbx * 16 + bx, m_mby * 16 + by), m_y.w);
            }
        }
        for (unsigned c = 0; c < 2; ++c) AddChroma(c, predC[c]);
    }
};

// Table 8-16 and Table 8-17.
constexpr uint8_t kAlpha[52] = {0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   4,   4,
                                5,   6,   7,   8,   9,   10,  12,  13,  15,  17,  20,  22,  25,  28,  32,  36,  40,  45,
                                50,  56,  63,  71,  80,  90,  101, 113, 127, 144, 162, 182, 203, 226, 255, 255};
constexpr uint8_t kBeta[52] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  2,  2,  2,  3,  3,  3,  3,  4,  4,  4,
                               6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18};
constexpr uint8_t kTc0[52][3] = {
    {0, 0, 0},  {0, 0, 0},  {0, 0, 0},  {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},  {0, 0, 0},
    {0, 0, 0},  {0, 0, 0},  {0, 0, 0},  {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},   {0, 0, 0},  {0, 0, 1},
    {0, 0, 1},  {0, 0, 1},  {0, 0, 1},  {0, 1, 1},   {0, 1, 1},   {1, 1, 1},   {1, 1, 1},   {1, 1, 1},  {1, 1, 1},
    {1, 1, 2},  {1, 1, 2},  {1, 1, 2},  {1, 1, 2},   {1, 2, 3},   {1, 2, 3},   {2, 2, 3},   {2, 2, 4},  {2, 3, 4},
    {2, 3, 4},  {3, 3, 5},  {3, 4, 6},  {3, 4, 6},   {4, 5, 7},   {4, 5, 8},   {4, 6, 9},   {5, 7, 10}, {6, 8, 11},
    {6, 8, 13}, {7, 10, 14}, {8, 11, 16}, {9, 12, 18}, {10, 13, 20}, {11, 15, 23}, {13, 17, 25}};

bool IsIntra(uint8_t kind) { return kind <= kMbIntraPcm; }

// Clause 8.7.2.1 for frame macroblocks. (p, q) are the macroblock addresses and 4x4 block indices in raster
// order inside the macroblock (row * 4 + column).
int BoundaryStrength(const DecodedPicture &pic, uint32_t pa, unsigned pb, uint32_t qa, unsigned qb, bool mbEdge) {
    const MbRecord &P = pic.mbs[pa], &Q = pic.mbs[qa];
    if (IsIntra(P.kind) || IsIntra(Q.kind)) return mbEdge ? 4 : 3;
    auto blkIdx = [](unsigned r) { // raster 4x4 position to luma4x4BlkIdx
        const unsigned x = r & 3, y = r >> 2;
        return (y >> 1) * 8 + (x >> 1) * 4 + (y & 1) * 2 + (x & 1);
    };
    const unsigned pi = blkIdx(pb), qi = blkIdx(qb);
    if ((P.nonZeroLuma >> pi) & 1u || (Q.nonZeroLuma >> qi) & 1u) return 2;
    const MbMotion &mp = pic.motion[pa], &mq = pic.motion[qa];
    const unsigned pp = (pb >> 3) * 2 + ((pb & 3) >> 1), qp = (qb >> 3) * 2 + ((qb & 3) >> 1);
    // The pictures each block references, as a set of up to two, and the vectors that go with them.
    struct Pred { int n; uint8_t pic[2]; int mv[2][2]; };
    auto pred = [](const MbMotion &m, unsigned part, unsigned blk) {
        Pred r{0, {0, 0}, {{0, 0}, {0, 0}}};
        for (unsigned l = 0; l < 2; ++l) {
            if (m.refIdx[l][part] < 0) continue;
            r.pic[r.n] = m.refSurface[l][part];
            r.mv[r.n][0] = m.mv[l][blk][0];
            r.mv[r.n][1] = m.mv[l][blk][1];
            ++r.n;
        }
        return r;
    };
    const Pred a = pred(mp, pp, pi), b = pred(mq, qp, qi);
    if (a.n != b.n) return 1;
    auto Apart = [](const int *u, const int *v) { return Abs(u[0] - v[0]) >= 4 || Abs(u[1] - v[1]) >= 4; };
    if (a.n == 1) {
        if (a.pic[0] != b.pic[0]) return 1;
        return Apart(a.mv[0], b.mv[0]) ? 1 : 0;
    }
    // Two vectors each: the same two pictures in some order.
    const bool same = (a.pic[0] == b.pic[0] && a.pic[1] == b.pic[1]) || (a.pic[0] == b.pic[1] && a.pic[1] == b.pic[0]);
    if (!same) return 1;
    if (a.pic[0] != a.pic[1]) {
        if (a.pic[0] == b.pic[0]) return Apart(a.mv[0], b.mv[0]) || Apart(a.mv[1], b.mv[1]) ? 1 : 0;
        return Apart(a.mv[0], b.mv[1]) || Apart(a.mv[1], b.mv[0]) ? 1 : 0;
    }
    // Both vectors reference the same picture: either pairing within the limit is enough.
    const bool direct = Apart(a.mv[0], b.mv[0]) || Apart(a.mv[1], b.mv[1]);
    const bool crossed = Apart(a.mv[0], b.mv[1]) || Apart(a.mv[1], b.mv[0]);
    return direct && crossed ? 1 : 0;
}

// Clause 8.7.2.3 and 8.7.2.4 on one line of samples across the edge. s[0..3] = p3..p0, s[4..7] = q0..q3.
void FilterLine(int s[8], int bS, int alpha, int beta, int tc0, bool chroma) {
    const int p0 = s[3], p1 = s[2], p2 = s[1], p3 = s[0], q0 = s[4], q1 = s[5], q2 = s[6], q3 = s[7];
    if (!(Abs(p0 - q0) < alpha && Abs(p1 - p0) < beta && Abs(q1 - q0) < beta)) return;
    const int ap = Abs(p2 - p0), aq = Abs(q2 - q0);
    if (bS < 4) {
        const int tc = chroma ? tc0 + 1 : tc0 + (ap < beta) + (aq < beta);
        const int delta = Clip3(-tc, tc, ((q0 - p0) * 4 + (p1 - q1) + 4) >> 3);
        s[3] = Clip1(p0 + delta);
        s[4] = Clip1(q0 - delta);
        if (!chroma) {
            if (ap < beta) s[2] = p1 + Clip3(-tc0, tc0, (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1);
            if (aq < beta) s[5] = q1 + Clip3(-tc0, tc0, (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1);
        }
        return;
    }
    const bool small = Abs(p0 - q0) < ((alpha >> 2) + 2);
    if (!chroma && ap < beta && small) {
        s[3] = (p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3;
        s[2] = (p2 + p1 + p0 + q0 + 2) >> 2;
        s[1] = (2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3;
    } else {
        s[3] = (2 * p1 + p0 + q1 + 2) >> 2;
    }
    if (!chroma && aq < beta && small) {
        s[4] = (p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3;
        s[5] = (p0 + q0 + q1 + q2 + 2) >> 2;
        s[6] = (2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3;
    } else {
        s[4] = (2 * q1 + q0 + p1 + 2) >> 2;
    }
}

} // namespace

void Deblock(const DecodedPicture &pic, Frame &frame) {
    Plane Y = LumaOf(frame);
    Plane C[2] = {ChromaOf(frame, 0), ChromaOf(frame, 1)};
    const unsigned W = pic.widthMbs;
    for (uint32_t a = 0; a < pic.mbs.size(); ++a) {
        const MbRecord &q = pic.mbs[a];
        if (q.kind == kMbConcealed || !(q.neighbours & kFilterInternalEdges)) continue;
        const int mbx = int(a % W), mby = int(a / W);
        const SliceRecord &sr = pic.slices[q.slice];
        for (unsigned dir = 0; dir < 2; ++dir) { // 0: vertical edges, 1: horizontal edges
            for (unsigned e = 0; e < 4; ++e) {
                uint32_t pa = a;
                if (e == 0) {
                    if (!(q.neighbours & (dir ? kFilterTopEdge : kFilterLeftEdge))) continue;
                    pa = dir ? a - W : a - 1;
                    if (pic.mbs[pa].kind == kMbConcealed) continue;
                }
                const MbRecord &p = pic.mbs[pa];
                if (q.flags & kMbTransform8x8 && (e & 1)) continue;
                int bS[16];
                for (unsigned k = 0; k < 16; ++k) {
                    const unsigned qb = dir ? e * 4 + k / 4 : (k / 4) * 4 + e;
                    unsigned pb;
                    if (e == 0) pb = dir ? 12 + k / 4 : (k / 4) * 4 + 3;
                    else pb = dir ? (e - 1) * 4 + k / 4 : (k / 4) * 4 + e - 1;
                    bS[k] = BoundaryStrength(pic, pa, pb, a, qb, e == 0);
                }
                // Luma.
                {
                    const int qPav = (p.qpY + q.qpY + 1) >> 1;
                    const int iA = Clip3(0, 51, qPav + sr.filterOffsetA), iB = Clip3(0, 51, qPav + sr.filterOffsetB);
                    for (unsigned k = 0; k < 16; ++k) {
                        if (!bS[k]) continue;
                        int s[8];
                        for (int i = 0; i < 8; ++i) {
                            const int d = i - 4;
                            const int x = dir ? mbx * 16 + int(k) : mbx * 16 + int(e) * 4 + d;
                            const int y = dir ? mby * 16 + int(e) * 4 + d : mby * 16 + int(k);
                            s[i] = Y.At(x, y);
                        }
                        FilterLine(s, bS[k], kAlpha[iA], kBeta[iB], bS[k] < 4 ? kTc0[iA][bS[k] - 1] : 0, false);
                        for (int i = 1; i < 7; ++i) {
                            const int d = i - 4;
                            const int x = dir ? mbx * 16 + int(k) : mbx * 16 + int(e) * 4 + d;
                            const int y = dir ? mby * 16 + int(e) * 4 + d : mby * 16 + int(k);
                            Y.At(x, y) = uint8_t(s[i]);
                        }
                    }
                }
                // Chroma: edges 0 and 2 of luma are the chroma edges 0 and 4 (4:2:0).
                if (e & 1) continue;
                for (unsigned c = 0; c < 2; ++c) {
                    const int qPp = c ? p.qpCr : p.qpCb, qPq = c ? q.qpCr : q.qpCb;
                    const int qPav = (qPp + qPq + 1) >> 1;
                    const int iA = Clip3(0, 51, qPav + sr.filterOffsetA), iB = Clip3(0, 51, qPav + sr.filterOffsetB);
                    for (unsigned k = 0; k < 8; ++k) {
                        const int b = bS[k * 2];
                        if (!b) continue;
                        int s[8];
                        const int ce = int(e) * 2;
                        for (int i = 2; i < 6; ++i) {
                            const int d = i - 4;
                            const int x = dir ? mbx * 8 + int(k) : mbx * 8 + ce + d;
                            const int y = dir ? mby * 8 + ce + d : mby * 8 + int(k);
                            s[i] = C[c].At(x, y);
                        }
                        s[0] = s[1] = s[6] = s[7] = 0;
                        FilterLine(s, b, kAlpha[iA], kBeta[iB], b < 4 ? kTc0[iA][b - 1] : 0, true);
                        for (int i = 3; i < 5; ++i) {
                            const int d = i - 4;
                            const int x = dir ? mbx * 8 + int(k) : mbx * 8 + ce + d;
                            const int y = dir ? mby * 8 + ce + d : mby * 8 + int(k);
                            C[c].At(x, y) = uint8_t(s[i]);
                        }
                    }
                }
            }
        }
    }
}

void Reconstruct(const DecodedPicture &pic, const Frame *const *surfaces, unsigned surfaceCount,
                 const Frame *concealSurface, Frame &out) {
    out.Allocate(pic.widthMbs, pic.heightMbs);
    MbReconstructor(pic, surfaces, surfaceCount, concealSurface, out).Run();
    Deblock(pic, out);
}

} // namespace bc250::h264dec
