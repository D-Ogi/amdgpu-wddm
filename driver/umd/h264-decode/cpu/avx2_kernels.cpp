/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "avx2_kernels.h"
#include <immintrin.h>
#include <string.h>

namespace bc250::h264dec::cpu {
namespace {

inline int Clip3(int lo, int hi, int v) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint8_t Clip1(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

inline uint32_t LoadU32(const void *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
inline void StoreU32(void *p, uint32_t v) { memcpy(p, &v, 4); }
inline uint64_t LoadU64(const void *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
inline void StoreU64(void *p, uint64_t v) { memcpy(p, &v, 8); }
inline uint16_t LoadU16(const void *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}
inline void StoreU16(void *p, uint16_t v) { memcpy(p, &v, 2); }

// -----------------------------------------------------------------------------
// Inverse Transforms (Clauses 8.5.12.2, 8.5.13.2, 8.5.14) in int32_t AVX2
// -----------------------------------------------------------------------------

inline void Transpose4x4I32(__m128i &r0, __m128i &r1, __m128i &r2, __m128i &r3) {
    const __m128i t0 = _mm_unpacklo_epi32(r0, r1);
    const __m128i t1 = _mm_unpackhi_epi32(r0, r1);
    const __m128i t2 = _mm_unpacklo_epi32(r2, r3);
    const __m128i t3 = _mm_unpackhi_epi32(r2, r3);
    r0 = _mm_unpacklo_epi64(t0, t2);
    r1 = _mm_unpackhi_epi64(t0, t2);
    r2 = _mm_unpacklo_epi64(t1, t3);
    r3 = _mm_unpackhi_epi64(t1, t3);
}

inline void Inverse4PassXmm(__m128i &d0, __m128i &d1, __m128i &d2, __m128i &d3) {
    const __m128i e0 = _mm_add_epi32(d0, d2);
    const __m128i e1 = _mm_sub_epi32(d0, d2);
    const __m128i e2 = _mm_sub_epi32(_mm_srai_epi32(d1, 1), d3);
    const __m128i e3 = _mm_add_epi32(d1, _mm_srai_epi32(d3, 1));
    d0 = _mm_add_epi32(e0, e3);
    d1 = _mm_add_epi32(e1, e2);
    d2 = _mm_sub_epi32(e1, e2);
    d3 = _mm_sub_epi32(e0, e3);
}

inline void Transpose8x8I32(__m256i &r0, __m256i &r1, __m256i &r2, __m256i &r3,
                            __m256i &r4, __m256i &r5, __m256i &r6, __m256i &r7) {
    const __m256i t0 = _mm256_unpacklo_epi32(r0, r1);
    const __m256i t1 = _mm256_unpackhi_epi32(r0, r1);
    const __m256i t2 = _mm256_unpacklo_epi32(r2, r3);
    const __m256i t3 = _mm256_unpackhi_epi32(r2, r3);
    const __m256i t4 = _mm256_unpacklo_epi32(r4, r5);
    const __m256i t5 = _mm256_unpackhi_epi32(r4, r5);
    const __m256i t6 = _mm256_unpacklo_epi32(r6, r7);
    const __m256i t7 = _mm256_unpackhi_epi32(r6, r7);

    const __m256i u0 = _mm256_unpacklo_epi64(t0, t2);
    const __m256i u1 = _mm256_unpackhi_epi64(t0, t2);
    const __m256i u2 = _mm256_unpacklo_epi64(t1, t3);
    const __m256i u3 = _mm256_unpackhi_epi64(t1, t3);
    const __m256i u4 = _mm256_unpacklo_epi64(t4, t6);
    const __m256i u5 = _mm256_unpackhi_epi64(t4, t6);
    const __m256i u6 = _mm256_unpacklo_epi64(t5, t7);
    const __m256i u7 = _mm256_unpackhi_epi64(t5, t7);

    r0 = _mm256_permute2x128_si256(u0, u4, 0x20);
    r1 = _mm256_permute2x128_si256(u1, u5, 0x20);
    r2 = _mm256_permute2x128_si256(u2, u6, 0x20);
    r3 = _mm256_permute2x128_si256(u3, u7, 0x20);
    r4 = _mm256_permute2x128_si256(u0, u4, 0x31);
    r5 = _mm256_permute2x128_si256(u1, u5, 0x31);
    r6 = _mm256_permute2x128_si256(u2, u6, 0x31);
    r7 = _mm256_permute2x128_si256(u3, u7, 0x31);
}

inline void Inverse8PassYmm(__m256i &d0, __m256i &d1, __m256i &d2, __m256i &d3,
                            __m256i &d4, __m256i &d5, __m256i &d6, __m256i &d7) {
    const __m256i e0 = _mm256_add_epi32(d0, d4);
    const __m256i e1 = _mm256_sub_epi32(_mm256_sub_epi32(_mm256_sub_epi32(d5, d3), d7), _mm256_srai_epi32(d7, 1));
    const __m256i e2 = _mm256_sub_epi32(d0, d4);
    const __m256i e3 = _mm256_sub_epi32(_mm256_sub_epi32(_mm256_add_epi32(d1, d7), d3), _mm256_srai_epi32(d3, 1));
    const __m256i e4 = _mm256_sub_epi32(_mm256_srai_epi32(d2, 1), d6);
    const __m256i e5 = _mm256_add_epi32(_mm256_add_epi32(_mm256_sub_epi32(d7, d1), d5), _mm256_srai_epi32(d5, 1));
    const __m256i e6 = _mm256_add_epi32(d2, _mm256_srai_epi32(d6, 1));
    const __m256i e7 = _mm256_add_epi32(_mm256_add_epi32(_mm256_add_epi32(d3, d5), d1), _mm256_srai_epi32(d1, 1));

    const __m256i f0 = _mm256_add_epi32(e0, e6);
    const __m256i f1 = _mm256_add_epi32(e1, _mm256_srai_epi32(e7, 2));
    const __m256i f2 = _mm256_add_epi32(e2, e4);
    const __m256i f3 = _mm256_add_epi32(e3, _mm256_srai_epi32(e5, 2));
    const __m256i f4 = _mm256_sub_epi32(e2, e4);
    const __m256i f5 = _mm256_sub_epi32(_mm256_srai_epi32(e3, 2), e5);
    const __m256i f6 = _mm256_sub_epi32(e0, e6);
    const __m256i f7 = _mm256_sub_epi32(e7, _mm256_srai_epi32(e1, 2));

    d0 = _mm256_add_epi32(f0, f7);
    d1 = _mm256_add_epi32(f2, f5);
    d2 = _mm256_add_epi32(f4, f3);
    d3 = _mm256_add_epi32(f6, f1);
    d4 = _mm256_sub_epi32(f6, f1);
    d5 = _mm256_sub_epi32(f4, f3);
    d6 = _mm256_sub_epi32(f2, f5);
    d7 = _mm256_sub_epi32(f0, f7);
}

// -----------------------------------------------------------------------------
// Luma 6-tap MC Helpers (Clause 8.4.2.2.1)
// -----------------------------------------------------------------------------

// Packs 16 signed int16_t in `v` (lanes 0..15) to 16 unsigned uint8_t in __m128i.
inline __m128i Pack16I16ToU8(__m256i v) {
    return _mm_packus_epi16(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
}

// Packs 8 signed int32_t in `v` to 8 unsigned uint8_t in low 64 bits of __m128i.
inline __m128i Pack8I32ToU8(__m256i v) {
    const __m128i lo = _mm256_castsi256_si128(v);
    const __m128i hi = _mm256_extracti128_si256(v, 1);
    const __m128i p16 = _mm_packs_epi32(lo, hi);
    return _mm_packus_epi16(p16, p16);
}

// Computes unshifted 6-tap FIR on 16 int16_t lanes: (t0+t5) + 20*(t2+t3) - 5*(t1+t4).
inline __m256i Tap6I16Ymm(__m256i t0, __m256i t1, __m256i t2, __m256i t3, __m256i t4, __m256i t5) {
    const __m256i s05 = _mm256_add_epi16(t0, t5);
    const __m256i s14 = _mm256_add_epi16(t1, t4);
    const __m256i s23 = _mm256_add_epi16(t2, t3);
    const __m256i s23x5 = _mm256_add_epi16(_mm256_slli_epi16(s23, 2), s23);
    const __m256i mid = _mm256_slli_epi16(_mm256_sub_epi16(s23x5, s14), 2);
    return _mm256_add_epi16(_mm256_sub_epi16(s05, s14), mid);
}

// Computes unshifted 6-tap FIR on 8 int16_t lanes.
inline __m128i Tap6I16Xmm(__m128i t0, __m128i t1, __m128i t2, __m128i t3, __m128i t4, __m128i t5) {
    const __m128i s05 = _mm_add_epi16(t0, t5);
    const __m128i s14 = _mm_add_epi16(t1, t4);
    const __m128i s23 = _mm_add_epi16(t2, t3);
    const __m128i s23x5 = _mm_add_epi16(_mm_slli_epi16(s23, 2), s23);
    const __m128i mid = _mm_slli_epi16(_mm_sub_epi16(s23x5, s14), 2);
    return _mm_add_epi16(_mm_sub_epi16(s05, s14), mid);
}

// Computes unshifted 6-tap FIR on 8 int32_t lanes (zero overflow for 2D vertical pass on b1).
inline __m256i Tap6I32Ymm(__m256i t0, __m256i t1, __m256i t2, __m256i t3, __m256i t4, __m256i t5) {
    const __m256i s05 = _mm256_add_epi32(t0, t5);
    const __m256i s14 = _mm256_add_epi32(t1, t4);
    const __m256i s23 = _mm256_add_epi32(t2, t3);
    const __m256i w20 = _mm256_add_epi32(_mm256_slli_epi32(s23, 4), _mm256_slli_epi32(s23, 2));
    const __m256i w5 = _mm256_add_epi32(_mm256_slli_epi32(s14, 2), s14);
    return _mm256_sub_epi32(_mm256_add_epi32(s05, w20), w5);
}

inline __m256i Load16U8ToI16(const uint8_t *p) {
    return _mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p)));
}

inline __m128i Load8U8ToI16(const uint8_t *p) {
    return _mm_cvtepu8_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p)));
}

inline __m256i HorizB1_16(const uint8_t *row) {
    return Tap6I16Ymm(Load16U8ToI16(row - 2), Load16U8ToI16(row - 1),
                      Load16U8ToI16(row + 0), Load16U8ToI16(row + 1),
                      Load16U8ToI16(row + 2), Load16U8ToI16(row + 3));
}

inline __m128i HorizB1_8(const uint8_t *row) {
    return Tap6I16Xmm(Load8U8ToI16(row - 2), Load8U8ToI16(row - 1),
                      Load8U8ToI16(row + 0), Load8U8ToI16(row + 1),
                      Load8U8ToI16(row + 2), Load8U8ToI16(row + 3));
}

inline void StoreRowU8(uint8_t *dst, __m128i v, int bw) {
    if (bw == 16) _mm_storeu_si128(reinterpret_cast<__m128i *>(dst), v);
    else if (bw == 8) _mm_storel_epi64(reinterpret_cast<__m128i *>(dst), v);
    else StoreU32(dst, static_cast<uint32_t>(_mm_cvtsi128_si32(v)));
}

#if defined(_MSC_VER)
#define H264_FORCEINLINE __forceinline
#else
#define H264_FORCEINLINE inline __attribute__((always_inline))
#endif

template <int Stride>
H264_FORCEINLINE __m256i Tap6Vert8FromRows(const int16_t (*tmp)[Stride], int y, int colOff) {
    return Tap6I32Ymm(
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 0] + colOff))),
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 1] + colOff))),
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 2] + colOff))),
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 3] + colOff))),
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 4] + colOff))),
        _mm256_cvtepi16_epi32(_mm_load_si128(reinterpret_cast<const __m128i *>(tmp[y + 5] + colOff))));
}

H264_FORCEINLINE __m256i Tap6Vec(__m256i r0, __m256i r1, __m256i r2, __m256i r3, __m256i r4, __m256i r5) {
    return Tap6I16Ymm(r0, r1, r2, r3, r4, r5);
}
H264_FORCEINLINE __m128i Tap6Vec(__m128i r0, __m128i r1, __m128i r2, __m128i r3, __m128i r4, __m128i r5) {
    return Tap6I16Xmm(r0, r1, r2, r3, r4, r5);
}
H264_FORCEINLINE __m128i RoundShift5PackVec(__m256i v) {
    return Pack16I16ToU8(_mm256_srai_epi16(_mm256_add_epi16(v, _mm256_set1_epi16(16)), 5));
}
H264_FORCEINLINE __m128i RoundShift5PackVec(__m128i v) {
    const __m128i s = _mm_srai_epi16(_mm_add_epi16(v, _mm_set1_epi16(16)), 5);
    return _mm_packus_epi16(s, s);
}

template <int Width>
H264_FORCEINLINE void McLumaImpl(const uint8_t *src, int srcStride, int xFrac, int yFrac,
                                 uint8_t *dst, int dstStride, int bw, int bh) {
    auto loadI16 = [](const uint8_t *p) {
        if constexpr (Width == 16) return Load16U8ToI16(p);
        else return Load8U8ToI16(p);
    };
    auto loadU8 = [](const uint8_t *p) {
        if constexpr (Width == 16) return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        else return _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
    };
    auto horizB1 = [](const uint8_t *p) {
        if constexpr (Width == 16) return HorizB1_16(p);
        else return HorizB1_8(p);
    };
    auto storeDst = [bw](uint8_t *d, __m128i v) {
        if constexpr (Width == 16) {
            (void)bw;
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d), v);
        } else {
            StoreRowU8(d, v, bw);
        }
    };

    using Vec = decltype(loadI16(src));
    const unsigned idx = unsigned(yFrac) * 4u + unsigned(xFrac);
    const __m256i v512 = _mm256_set1_epi32(512);

    if (idx == 0) {
        if constexpr (Width == 16) {
            for (int y = 0; y < bh; ++y)
                _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * dstStride),
                                 _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + ptrdiff_t(y) * srcStride)));
        } else if (bw == 8) {
            for (int y = 0; y < bh; ++y)
                StoreU64(dst + ptrdiff_t(y) * dstStride, LoadU64(src + ptrdiff_t(y) * srcStride));
        } else {
            for (int y = 0; y < bh; ++y)
                StoreU32(dst + ptrdiff_t(y) * dstStride, LoadU32(src + ptrdiff_t(y) * srcStride));
        }
        return;
    }

    if (yFrac == 0) {
        for (int y = 0; y < bh; ++y) {
            const uint8_t *row = src + ptrdiff_t(y) * srcStride;
            const __m128i bH = RoundShift5PackVec(horizB1(row));
            __m128i out = bH;
            if (xFrac == 1) out = _mm_avg_epu8(loadU8(row), bH);
            else if (xFrac == 3) out = _mm_avg_epu8(bH, loadU8(row + 1));
            storeDst(dst + ptrdiff_t(y) * dstStride, out);
        }
        return;
    }

    if (xFrac == 0) {
        const uint8_t *p = src - ptrdiff_t(2) * srcStride;
        Vec r0 = loadI16(p); p += srcStride;
        Vec r1 = loadI16(p); p += srcStride;
        Vec r2 = loadI16(p); p += srcStride;
        Vec r3 = loadI16(p); p += srcStride;
        Vec r4 = loadI16(p); p += srcStride;
        for (int y = 0; y < bh; ++y) {
            const Vec r5 = loadI16(p); p += srcStride;
            const __m128i hV = RoundShift5PackVec(Tap6Vec(r0, r1, r2, r3, r4, r5));
            __m128i out = hV;
            if (yFrac == 1) out = _mm_avg_epu8(loadU8(src + ptrdiff_t(y) * srcStride), hV);
            else if (yFrac == 3) out = _mm_avg_epu8(hV, loadU8(src + ptrdiff_t(y + 1) * srcStride));
            storeDst(dst + ptrdiff_t(y) * dstStride, out);
            r0 = r1; r1 = r2; r2 = r3; r3 = r4; r4 = r5;
        }
        return;
    }

    // Diagonal quarter-pel positions (e, g, p, r) average bH and hV directly without 2D jC.
    if ((xFrac & 1) && (yFrac & 1)) {
        const int xOffV = (xFrac == 3) ? 1 : 0;
        const int yOffH = (yFrac == 3) ? 1 : 0;
        const uint8_t *pv = src + xOffV - ptrdiff_t(2) * srcStride;
        Vec r0 = loadI16(pv); pv += srcStride;
        Vec r1 = loadI16(pv); pv += srcStride;
        Vec r2 = loadI16(pv); pv += srcStride;
        Vec r3 = loadI16(pv); pv += srcStride;
        Vec r4 = loadI16(pv); pv += srcStride;
        for (int y = 0; y < bh; ++y) {
            const Vec r5 = loadI16(pv); pv += srcStride;
            const __m128i hV = RoundShift5PackVec(Tap6Vec(r0, r1, r2, r3, r4, r5));
            const __m128i bH = RoundShift5PackVec(horizB1(src + ptrdiff_t(y + yOffH) * srcStride));
            storeDst(dst + ptrdiff_t(y) * dstStride, _mm_avg_epu8(bH, hV));
            r0 = r1; r1 = r2; r2 = r3; r3 = r4; r4 = r5;
        }
        return;
    }

    // 2D center positions (f, i, j, k, q): compute unclipped horizontal b1 for bh+5 rows, then int32_t vertical 6-tap.
    alignas(Width == 16 ? 32 : 16) int16_t tmp[21][Width];
    for (int y = 0; y < bh + 5; ++y) {
        const Vec b1 = horizB1(src + ptrdiff_t(y - 2) * srcStride);
        if constexpr (Width == 16) _mm256_store_si256(reinterpret_cast<__m256i *>(tmp[y]), b1);
        else _mm_store_si128(reinterpret_cast<__m128i *>(tmp[y]), b1);
    }

    const bool needHv = (xFrac != 2);
    const int xOffV = (xFrac == 3) ? 1 : 0;
    const uint8_t *pv = src + xOffV - ptrdiff_t(2) * srcStride;
    Vec vr0{}, vr1{}, vr2{}, vr3{}, vr4{};
    if (needHv) {
        vr0 = loadI16(pv); pv += srcStride;
        vr1 = loadI16(pv); pv += srcStride;
        vr2 = loadI16(pv); pv += srcStride;
        vr3 = loadI16(pv); pv += srcStride;
        vr4 = loadI16(pv); pv += srcStride;
    }

    auto loadTmp = [](const int16_t *p) {
        if constexpr (Width == 16) return _mm256_load_si256(reinterpret_cast<const __m256i *>(p));
        else return _mm_load_si128(reinterpret_cast<const __m128i *>(p));
    };

    for (int y = 0; y < bh; ++y) {
        __m128i jC;
        if constexpr (Width == 16) {
            const __m256i jLo = _mm256_srai_epi32(_mm256_add_epi32(Tap6Vert8FromRows(tmp, y, 0), v512), 10);
            const __m256i jHi = _mm256_srai_epi32(_mm256_add_epi32(Tap6Vert8FromRows(tmp, y, 8), v512), 10);
            jC = _mm_unpacklo_epi64(Pack8I32ToU8(jLo), Pack8I32ToU8(jHi));
        } else {
            jC = Pack8I32ToU8(_mm256_srai_epi32(_mm256_add_epi32(Tap6Vert8FromRows(tmp, y, 0), v512), 10));
        }
        __m128i out = jC;
        if (yFrac == 1) {
            const __m128i bH = RoundShift5PackVec(loadTmp(tmp[y + 2]));
            out = _mm_avg_epu8(bH, jC);
        } else if (yFrac == 3) {
            const __m128i bH = RoundShift5PackVec(loadTmp(tmp[y + 3]));
            out = _mm_avg_epu8(jC, bH);
        } else if (needHv) {
            const Vec vr5 = loadI16(pv); pv += srcStride;
            const __m128i hV = RoundShift5PackVec(Tap6Vec(vr0, vr1, vr2, vr3, vr4, vr5));
            out = _mm_avg_epu8(jC, hV);
            vr0 = vr1; vr1 = vr2; vr2 = vr3; vr3 = vr4; vr4 = vr5;
        }
        storeDst(dst + ptrdiff_t(y) * dstStride, out);
    }
}

void McLumaWidth16(const uint8_t *src, int srcStride, int xFrac, int yFrac,
                   uint8_t *dst, int dstStride, int bh) {
    McLumaImpl<16>(src, srcStride, xFrac, yFrac, dst, dstStride, 16, bh);
}

void McLumaWidthSmall(const uint8_t *src, int srcStride, int xFrac, int yFrac,
                      uint8_t *dst, int dstStride, int bw, int bh) {
    McLumaImpl<8>(src, srcStride, xFrac, yFrac, dst, dstStride, bw, bh);
}

// -----------------------------------------------------------------------------
// Deblocking Filter Core (Clauses 8.7.2.3 & 8.7.2.4) in int16_t AVX2
// -----------------------------------------------------------------------------

// Expands 4 segment values (each for 4 luma lanes) into 16 int16_t lanes in ymm.
inline __m256i Expand4x4I16(int v0, int v1, int v2, int v3) {
    const __m128i lo = _mm_setr_epi16(
        int16_t(v0), int16_t(v0), int16_t(v0), int16_t(v0),
        int16_t(v1), int16_t(v1), int16_t(v1), int16_t(v1));
    const __m128i hi = _mm_setr_epi16(
        int16_t(v2), int16_t(v2), int16_t(v2), int16_t(v2),
        int16_t(v3), int16_t(v3), int16_t(v3), int16_t(v3));
    return _mm256_set_m128i(hi, lo);
}

// In-register 16-lane luma filter for bS in {0, 1, 2, 3}. Returns false if no lane is modified.
inline bool FilterLuma16_Bs123(__m256i p2, __m256i &p1, __m256i &p0, __m256i &q0, __m256i &q1, __m256i q2,
                               const uint8_t bs[4], int alpha, int beta, const int8_t tc0[4]) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i v1 = _mm256_set1_epi16(1);
    const __m256i v4 = _mm256_set1_epi16(4);
    const __m256i v255 = _mm256_set1_epi16(255);
    const __m256i vAlpha = _mm256_set1_epi16(int16_t(alpha));
    const __m256i vBeta = _mm256_set1_epi16(int16_t(beta));
    const __m256i vBsActive = _mm256_cmpgt_epi16(Expand4x4I16(bs[0], bs[1], bs[2], bs[3]), zero);
    const __m256i vTc0 = Expand4x4I16(tc0[0], tc0[1], tc0[2], tc0[3]);

    const __m256i absP0Q0 = _mm256_abs_epi16(_mm256_sub_epi16(p0, q0));
    const __m256i absP1P0 = _mm256_abs_epi16(_mm256_sub_epi16(p1, p0));
    const __m256i absQ1Q0 = _mm256_abs_epi16(_mm256_sub_epi16(q1, q0));
    const __m256i cond = _mm256_and_si256(
        vBsActive,
        _mm256_and_si256(_mm256_cmpgt_epi16(vAlpha, absP0Q0),
                         _mm256_and_si256(_mm256_cmpgt_epi16(vBeta, absP1P0),
                                          _mm256_cmpgt_epi16(vBeta, absQ1Q0))));
    if (_mm256_testz_si256(cond, cond)) return false;

    const __m256i apLt = _mm256_cmpgt_epi16(vBeta, _mm256_abs_epi16(_mm256_sub_epi16(p2, p0)));
    const __m256i aqLt = _mm256_cmpgt_epi16(vBeta, _mm256_abs_epi16(_mm256_sub_epi16(q2, q0)));

    // tc = tc0 + (ap < beta) + (aq < beta). apLt/aqLt are -1 when true, so subtract their sum.
    const __m256i vTc = _mm256_sub_epi16(vTc0, _mm256_add_epi16(apLt, aqLt));
    const __m256i negTc = _mm256_sub_epi16(zero, vTc);
    const __m256i rawDelta = _mm256_srai_epi16(
        _mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(_mm256_sub_epi16(q0, p0), 2),
                                          _mm256_sub_epi16(p1, q1)), v4), 3);
    const __m256i delta = _mm256_min_epi16(_mm256_max_epi16(rawDelta, negTc), vTc);

    const __m256i newP0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_add_epi16(p0, delta), zero), v255);
    const __m256i newQ0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_sub_epi16(q0, delta), zero), v255);

    const __m256i avgP0Q0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(p0, q0), v1), 1);
    const __m256i negTc0 = _mm256_sub_epi16(zero, vTc0);

    const __m256i rawDp1 = _mm256_srai_epi16(
        _mm256_sub_epi16(_mm256_add_epi16(p2, avgP0Q0), _mm256_slli_epi16(p1, 1)), 1);
    const __m256i newP1 = _mm256_add_epi16(p1, _mm256_min_epi16(_mm256_max_epi16(rawDp1, negTc0), vTc0));

    const __m256i rawDq1 = _mm256_srai_epi16(
        _mm256_sub_epi16(_mm256_add_epi16(q2, avgP0Q0), _mm256_slli_epi16(q1, 1)), 1);
    const __m256i newQ1 = _mm256_add_epi16(q1, _mm256_min_epi16(_mm256_max_epi16(rawDq1, negTc0), vTc0));

    p0 = _mm256_blendv_epi8(p0, newP0, cond);
    q0 = _mm256_blendv_epi8(q0, newQ0, cond);
    p1 = _mm256_blendv_epi8(p1, newP1, _mm256_and_si256(cond, apLt));
    q1 = _mm256_blendv_epi8(q1, newQ1, _mm256_and_si256(cond, aqLt));
    return true;
}

// In-register 16-lane luma filter for bS == 4. Returns false if no lane is modified.
inline bool FilterLuma16_Bs4(__m256i p3, __m256i &p2, __m256i &p1, __m256i &p0,
                             __m256i &q0, __m256i &q1, __m256i &q2, __m256i q3,
                             int alpha, int beta) {
    const __m256i v2 = _mm256_set1_epi16(2);
    const __m256i v4 = _mm256_set1_epi16(4);
    const __m256i vAlpha = _mm256_set1_epi16(int16_t(alpha));
    const __m256i vBeta = _mm256_set1_epi16(int16_t(beta));
    const __m256i vSmallThresh = _mm256_set1_epi16(int16_t((alpha >> 2) + 2));

    const __m256i absP0Q0 = _mm256_abs_epi16(_mm256_sub_epi16(p0, q0));
    const __m256i absP1P0 = _mm256_abs_epi16(_mm256_sub_epi16(p1, p0));
    const __m256i absQ1Q0 = _mm256_abs_epi16(_mm256_sub_epi16(q1, q0));
    const __m256i cond = _mm256_and_si256(
        _mm256_cmpgt_epi16(vAlpha, absP0Q0),
        _mm256_and_si256(_mm256_cmpgt_epi16(vBeta, absP1P0), _mm256_cmpgt_epi16(vBeta, absQ1Q0)));
    if (_mm256_testz_si256(cond, cond)) return false;

    const __m256i small = _mm256_cmpgt_epi16(vSmallThresh, absP0Q0);
    const __m256i apLt = _mm256_cmpgt_epi16(vBeta, _mm256_abs_epi16(_mm256_sub_epi16(p2, p0)));
    const __m256i aqLt = _mm256_cmpgt_epi16(vBeta, _mm256_abs_epi16(_mm256_sub_epi16(q2, q0)));
    const __m256i strongP = _mm256_and_si256(cond, _mm256_and_si256(apLt, small));
    const __m256i strongQ = _mm256_and_si256(cond, _mm256_and_si256(aqLt, small));

    const __m256i p0q0 = _mm256_add_epi16(p0, q0);
    const __m256i p1p0q0 = _mm256_add_epi16(p1, p0q0);
    const __m256i q1p0q0 = _mm256_add_epi16(q1, p0q0);

    // P side
    const __m256i weakP0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(p1, 1), p0), _mm256_add_epi16(q1, v2)), 2);
    const __m256i strongP0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(p2, q1), _mm256_add_epi16(_mm256_slli_epi16(p1p0q0, 1), v4)), 3);
    const __m256i strongP1 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(p2, p1p0q0), v2), 2);
    const __m256i p3x2p2x3 = _mm256_add_epi16(_mm256_slli_epi16(_mm256_add_epi16(p3, p2), 1), p2);
    const __m256i strongP2 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(p3x2p2x3, p1p0q0), v4), 3);

    // Q side
    const __m256i weakQ0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(q1, 1), q0), _mm256_add_epi16(p1, v2)), 2);
    const __m256i strongQ0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(q2, p1), _mm256_add_epi16(_mm256_slli_epi16(q1p0q0, 1), v4)), 3);
    const __m256i strongQ1 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(q2, q1p0q0), v2), 2);
    const __m256i q3x2q2x3 = _mm256_add_epi16(_mm256_slli_epi16(_mm256_add_epi16(q3, q2), 1), q2);
    const __m256i strongQ2 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(q3x2q2x3, q1p0q0), v4), 3);

    p0 = _mm256_blendv_epi8(p0, _mm256_blendv_epi8(weakP0, strongP0, strongP), cond);
    p1 = _mm256_blendv_epi8(p1, strongP1, strongP);
    p2 = _mm256_blendv_epi8(p2, strongP2, strongP);
    q0 = _mm256_blendv_epi8(q0, _mm256_blendv_epi8(weakQ0, strongQ0, strongQ), cond);
    q1 = _mm256_blendv_epi8(q1, strongQ1, strongQ);
    q2 = _mm256_blendv_epi8(q2, strongQ2, strongQ);
    return true;
}

// 8x8 byte transpose: input `r[0..7]` holds 8 rows of 8 bytes in low 64 bits; output `c[0..7]` holds 8 cols in low 64 bits.
inline void Transpose8x8U8(const __m128i r[8], __m128i c[8]) {
    const __m128i t0 = _mm_unpacklo_epi8(r[0], r[1]);
    const __m128i t1 = _mm_unpacklo_epi8(r[2], r[3]);
    const __m128i t2 = _mm_unpacklo_epi8(r[4], r[5]);
    const __m128i t3 = _mm_unpacklo_epi8(r[6], r[7]);

    const __m128i u0 = _mm_unpacklo_epi16(t0, t1);
    const __m128i u1 = _mm_unpackhi_epi16(t0, t1);
    const __m128i u2 = _mm_unpacklo_epi16(t2, t3);
    const __m128i u3 = _mm_unpackhi_epi16(t2, t3);

    const __m128i v0 = _mm_unpacklo_epi32(u0, u2);
    const __m128i v1 = _mm_unpackhi_epi32(u0, u2);
    const __m128i v2 = _mm_unpacklo_epi32(u1, u3);
    const __m128i v3 = _mm_unpackhi_epi32(u1, u3);

    c[0] = v0;
    c[1] = _mm_srli_si128(v0, 8);
    c[2] = v1;
    c[3] = _mm_srli_si128(v1, 8);
    c[4] = v2;
    c[5] = _mm_srli_si128(v2, 8);
    c[6] = v3;
    c[7] = _mm_srli_si128(v3, 8);
}

// In-register 16-lane chroma filter (low 8 lanes = Cb, high 8 lanes = Cr) for bS < 4.
inline bool FilterChroma16_Bs123(__m256i p1, __m256i &p0, __m256i &q0, __m256i q1,
                                 const uint8_t bs[4],
                                 int alphaCb, int betaCb, const int8_t tc0Cb[4],
                                 int alphaCr, int betaCr, const int8_t tc0Cr[4]) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i v4 = _mm256_set1_epi16(4);
    const __m256i v255 = _mm256_set1_epi16(255);

    const __m128i bs8 = _mm_setr_epi16(
        bs[0], bs[0], bs[1], bs[1], bs[2], bs[2], bs[3], bs[3]);
    const __m256i vBsActive = _mm256_cmpgt_epi16(_mm256_set_m128i(bs8, bs8), zero);

    const __m256i vAlpha = _mm256_set_m128i(_mm_set1_epi16(int16_t(alphaCr)), _mm_set1_epi16(int16_t(alphaCb)));
    const __m256i vBeta = _mm256_set_m128i(_mm_set1_epi16(int16_t(betaCr)), _mm_set1_epi16(int16_t(betaCb)));
    const __m128i tcCb = _mm_setr_epi16(
        int16_t(tc0Cb[0] + 1), int16_t(tc0Cb[0] + 1), int16_t(tc0Cb[1] + 1), int16_t(tc0Cb[1] + 1),
        int16_t(tc0Cb[2] + 1), int16_t(tc0Cb[2] + 1), int16_t(tc0Cb[3] + 1), int16_t(tc0Cb[3] + 1));
    const __m128i tcCr = _mm_setr_epi16(
        int16_t(tc0Cr[0] + 1), int16_t(tc0Cr[0] + 1), int16_t(tc0Cr[1] + 1), int16_t(tc0Cr[1] + 1),
        int16_t(tc0Cr[2] + 1), int16_t(tc0Cr[2] + 1), int16_t(tc0Cr[3] + 1), int16_t(tc0Cr[3] + 1));
    const __m256i vTc = _mm256_set_m128i(tcCr, tcCb);

    const __m256i absP0Q0 = _mm256_abs_epi16(_mm256_sub_epi16(p0, q0));
    const __m256i absP1P0 = _mm256_abs_epi16(_mm256_sub_epi16(p1, p0));
    const __m256i absQ1Q0 = _mm256_abs_epi16(_mm256_sub_epi16(q1, q0));
    const __m256i cond = _mm256_and_si256(
        vBsActive,
        _mm256_and_si256(_mm256_cmpgt_epi16(vAlpha, absP0Q0),
                         _mm256_and_si256(_mm256_cmpgt_epi16(vBeta, absP1P0),
                                          _mm256_cmpgt_epi16(vBeta, absQ1Q0))));
    if (_mm256_testz_si256(cond, cond)) return false;

    const __m256i negTc = _mm256_sub_epi16(zero, vTc);
    const __m256i rawDelta = _mm256_srai_epi16(
        _mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(_mm256_sub_epi16(q0, p0), 2),
                                          _mm256_sub_epi16(p1, q1)), v4), 3);
    const __m256i delta = _mm256_min_epi16(_mm256_max_epi16(rawDelta, negTc), vTc);
    const __m256i newP0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_add_epi16(p0, delta), zero), v255);
    const __m256i newQ0 = _mm256_min_epi16(_mm256_max_epi16(_mm256_sub_epi16(q0, delta), zero), v255);

    p0 = _mm256_blendv_epi8(p0, newP0, cond);
    q0 = _mm256_blendv_epi8(q0, newQ0, cond);
    return true;
}

// In-register 16-lane chroma filter (low 8 = Cb, high 8 = Cr) for bS == 4.
inline bool FilterChroma16_Bs4(__m256i p1, __m256i &p0, __m256i &q0, __m256i q1,
                               int alphaCb, int betaCb, int alphaCr, int betaCr) {
    const __m256i v2 = _mm256_set1_epi16(2);
    const __m256i vAlpha = _mm256_set_m128i(_mm_set1_epi16(int16_t(alphaCr)), _mm_set1_epi16(int16_t(alphaCb)));
    const __m256i vBeta = _mm256_set_m128i(_mm_set1_epi16(int16_t(betaCr)), _mm_set1_epi16(int16_t(betaCb)));

    const __m256i absP0Q0 = _mm256_abs_epi16(_mm256_sub_epi16(p0, q0));
    const __m256i absP1P0 = _mm256_abs_epi16(_mm256_sub_epi16(p1, p0));
    const __m256i absQ1Q0 = _mm256_abs_epi16(_mm256_sub_epi16(q1, q0));
    const __m256i cond = _mm256_and_si256(
        _mm256_cmpgt_epi16(vAlpha, absP0Q0),
        _mm256_and_si256(_mm256_cmpgt_epi16(vBeta, absP1P0), _mm256_cmpgt_epi16(vBeta, absQ1Q0)));
    if (_mm256_testz_si256(cond, cond)) return false;

    const __m256i newP0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(p1, 1), p0), _mm256_add_epi16(q1, v2)), 2);
    const __m256i newQ0 = _mm256_srai_epi16(_mm256_add_epi16(_mm256_add_epi16(_mm256_slli_epi16(q1, 1), q0), _mm256_add_epi16(p1, v2)), 2);
    p0 = _mm256_blendv_epi8(p0, newP0, cond);
    q0 = _mm256_blendv_epi8(q0, newQ0, cond);
    return true;
}

inline __m256i LoadChromaPair(const uint8_t *cb, const uint8_t *cr) {
    const __m128i lo = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(cb));
    const __m128i hi = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(cr));
    return _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(lo, hi));
}

inline void StoreChromaPair(uint8_t *cb, uint8_t *cr, __m256i v) {
    const __m128i packed = Pack16I16ToU8(v);
    _mm_storel_epi64(reinterpret_cast<__m128i *>(cb), packed);
    _mm_storel_epi64(reinterpret_cast<__m128i *>(cr), _mm_srli_si128(packed, 8));
}

template <int N, int Scale>
H264_FORCEINLINE void ComputeIntraPlaneCoeffs(const uint8_t *dst, int stride,
                                              bool availLeft, bool availTop, bool availCorner,
                                              int &a, int &b, int &c) {
    constexpr int kHalf = N / 2;
    int t[N + 1], l[N + 1];
    t[0] = l[0] = availCorner ? dst[-stride - 1] : 0;
    for (int k = 0; k < N; ++k) {
        t[1 + k] = availTop ? dst[-stride + k] : 0;
        l[1 + k] = availLeft ? dst[ptrdiff_t(k) * stride - 1] : 0;
    }
    int H = 0, V = 0;
    for (int k = 0; k < kHalf; ++k) {
        H += (k + 1) * (t[kHalf + 1 + k] - t[kHalf - 1 - k]);
        V += (k + 1) * (l[kHalf + 1 + k] - l[kHalf - 1 - k]);
    }
    a = 16 * (l[N] + t[N]);
    b = (Scale * H + 32) >> 6;
    c = (Scale * V + 32) >> 6;
}

} // namespace

// =============================================================================
// Public Kernel Implementations
// =============================================================================

void AddResidual4x4InPlace(const int16_t *coeffs, uint8_t *dst, int stride) {
    __m128i r0 = _mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(coeffs + 0)));
    __m128i r1 = _mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(coeffs + 4)));
    __m128i r2 = _mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(coeffs + 8)));
    __m128i r3 = _mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(coeffs + 12)));

    // Rows first: transpose so columns hold the 4 horizontal lanes.
    Transpose4x4I32(r0, r1, r2, r3);
    Inverse4PassXmm(r0, r1, r2, r3);
    // Columns second: transpose back to row layout.
    Transpose4x4I32(r0, r1, r2, r3);
    Inverse4PassXmm(r0, r1, r2, r3);

    const __m128i v32 = _mm_set1_epi32(32);
    auto addStore4 = [&](int y, __m128i d) {
        uint8_t *row = dst + ptrdiff_t(y) * stride;
        const __m128i pred = _mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(LoadU32(row))));
        const __m128i sum = _mm_add_epi32(pred, _mm_srai_epi32(_mm_add_epi32(d, v32), 6));
        const __m128i p16 = _mm_packs_epi32(sum, sum);
        const __m128i p8 = _mm_packus_epi16(p16, p16);
        StoreU32(row, static_cast<uint32_t>(_mm_cvtsi128_si32(p8)));
    };
    addStore4(0, r0);
    addStore4(1, r1);
    addStore4(2, r2);
    addStore4(3, r3);
}

void AddResidual8x8InPlace(const int16_t *coeffs, uint8_t *dst, int stride) {
    __m256i r0 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 0)));
    __m256i r1 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 8)));
    __m256i r2 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 16)));
    __m256i r3 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 24)));
    __m256i r4 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 32)));
    __m256i r5 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 40)));
    __m256i r6 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 48)));
    __m256i r7 = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(coeffs + 56)));

    Transpose8x8I32(r0, r1, r2, r3, r4, r5, r6, r7);
    Inverse8PassYmm(r0, r1, r2, r3, r4, r5, r6, r7);
    Transpose8x8I32(r0, r1, r2, r3, r4, r5, r6, r7);
    Inverse8PassYmm(r0, r1, r2, r3, r4, r5, r6, r7);

    const __m256i v32 = _mm256_set1_epi32(32);
    auto addStore8 = [&](int y, __m256i d) {
        uint8_t *row = dst + ptrdiff_t(y) * stride;
        const __m256i pred = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(row)));
        const __m128i out = Pack8I32ToU8(_mm256_add_epi32(pred, _mm256_srai_epi32(_mm256_add_epi32(d, v32), 6)));
        _mm_storel_epi64(reinterpret_cast<__m128i *>(row), out);
    };
    addStore8(0, r0);
    addStore8(1, r1);
    addStore8(2, r2);
    addStore8(3, r3);
    addStore8(4, r4);
    addStore8(5, r5);
    addStore8(6, r6);
    addStore8(7, r7);
}

void PredIntra16x16(uint8_t *dst, int stride, unsigned mode, bool availLeft, bool availTop, bool availCorner) {
    if (mode == 0) {
        const __m128i top = availTop
            ? _mm_loadu_si128(reinterpret_cast<const __m128i *>(dst - stride))
            : _mm_setzero_si128();
        for (int y = 0; y < 16; ++y)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * stride), top);
        return;
    }
    if (mode == 1) {
        for (int y = 0; y < 16; ++y) {
            const uint8_t v = availLeft ? dst[ptrdiff_t(y) * stride - 1] : 0;
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * stride), _mm_set1_epi8(static_cast<char>(v)));
        }
        return;
    }
    if (mode == 2) {
        int dc = 128;
        if (availTop && availLeft) {
            int s = 0;
            const uint8_t *t = dst - stride;
            for (int k = 0; k < 16; ++k) s += t[k] + dst[ptrdiff_t(k) * stride - 1];
            dc = (s + 16) >> 5;
        } else if (availLeft) {
            int s = 0;
            for (int k = 0; k < 16; ++k) s += dst[ptrdiff_t(k) * stride - 1];
            dc = (s + 8) >> 4;
        } else if (availTop) {
            int s = 0;
            const uint8_t *t = dst - stride;
            for (int k = 0; k < 16; ++k) s += t[k];
            dc = (s + 8) >> 4;
        }
        const __m128i vdc = _mm_set1_epi8(static_cast<char>(dc));
        for (int y = 0; y < 16; ++y)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * stride), vdc);
        return;
    }

    // Mode 3: Plane (clause 8.3.3.4)
    int a = 0, b = 0, c = 0;
    ComputeIntraPlaneCoeffs<16, 5>(dst, stride, availLeft, availTop, availCorner, a, b, c);
    const __m256i xOff = _mm256_setr_epi16(-7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8);
    const __m256i bx = _mm256_mullo_epi16(xOff, _mm256_set1_epi16(static_cast<int16_t>(b)));
    for (int y = 0; y < 16; ++y) {
        const __m256i base = _mm256_set1_epi16(static_cast<int16_t>(a + c * (y - 7) + 16));
        const __m256i v = _mm256_srai_epi16(_mm256_add_epi16(base, bx), 5);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * stride), Pack16I16ToU8(v));
    }
}

void PredIntraChroma8x8(uint8_t *dst, int stride, unsigned mode, bool availLeft, bool availTop, bool availCorner) {
    if (mode == 0) {
        int t[8] = {}, l[8] = {};
        if (availTop) {
            const uint8_t *tr = dst - stride;
            for (int k = 0; k < 8; ++k) t[k] = tr[k];
        }
        if (availLeft) {
            for (int k = 0; k < 8; ++k) l[k] = dst[ptrdiff_t(k) * stride - 1];
        }
        const int st0 = t[0] + t[1] + t[2] + t[3];
        const int st1 = t[4] + t[5] + t[6] + t[7];
        const int sl0 = l[0] + l[1] + l[2] + l[3];
        const int sl1 = l[4] + l[5] + l[6] + l[7];
        uint8_t dc00 = 128, dc10 = 128, dc01 = 128, dc11 = 128;
        if (availTop && availLeft) {
            dc00 = static_cast<uint8_t>((st0 + sl0 + 4) >> 3);
            dc10 = static_cast<uint8_t>((st1 + 2) >> 2);
            dc01 = static_cast<uint8_t>((sl1 + 2) >> 2);
            dc11 = static_cast<uint8_t>((st1 + sl1 + 4) >> 3);
        } else if (availLeft) {
            dc00 = dc10 = static_cast<uint8_t>((sl0 + 2) >> 2);
            dc01 = dc11 = static_cast<uint8_t>((sl1 + 2) >> 2);
        } else if (availTop) {
            dc00 = dc01 = static_cast<uint8_t>((st0 + 2) >> 2);
            dc10 = dc11 = static_cast<uint8_t>((st1 + 2) >> 2);
        }
        const uint32_t w00 = uint32_t(dc00) * 0x01010101u;
        const uint32_t w10 = uint32_t(dc10) * 0x01010101u;
        const uint32_t w01 = uint32_t(dc01) * 0x01010101u;
        const uint32_t w11 = uint32_t(dc11) * 0x01010101u;
        for (int y = 0; y < 4; ++y) {
            StoreU32(dst + ptrdiff_t(y) * stride, w00);
            StoreU32(dst + ptrdiff_t(y) * stride + 4, w10);
            StoreU32(dst + ptrdiff_t(y + 4) * stride, w01);
            StoreU32(dst + ptrdiff_t(y + 4) * stride + 4, w11);
        }
        return;
    }
    if (mode == 1) {
        // Horizontal (clause 8.3.4.3)
        for (int y = 0; y < 8; ++y) {
            const uint64_t v = uint64_t(availLeft ? dst[ptrdiff_t(y) * stride - 1] : 0) * 0x0101010101010101ull;
            StoreU64(dst + ptrdiff_t(y) * stride, v);
        }
        return;
    }
    if (mode == 2) {
        // Vertical (clause 8.3.4.4)
        const uint64_t top = availTop ? LoadU64(dst - stride) : 0ull;
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, top);
        return;
    }

    // Mode 3: Plane (clause 8.3.4.5)
    int a = 0, b = 0, cc = 0;
    ComputeIntraPlaneCoeffs<8, 34>(dst, stride, availLeft, availTop, availCorner, a, b, cc);
    const __m128i xOff = _mm_setr_epi16(-3, -2, -1, 0, 1, 2, 3, 4);
    const __m128i bx = _mm_mullo_epi16(xOff, _mm_set1_epi16(static_cast<int16_t>(b)));
    for (int y = 0; y < 8; ++y) {
        const __m128i base = _mm_set1_epi16(static_cast<int16_t>(a + cc * (y - 3) + 16));
        const __m128i v = _mm_srai_epi16(_mm_add_epi16(base, bx), 5);
        _mm_storel_epi64(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * stride), _mm_packus_epi16(v, v));
    }
}

void PredIntra4x4(uint8_t *dst, int stride, unsigned mode,
                  bool availLeft, bool availTop, bool availCorner, bool availTopRight) {
    if (mode == 0) {
        const uint32_t top = availTop ? LoadU32(dst - stride) : 0u;
        StoreU32(dst + ptrdiff_t(0) * stride, top);
        StoreU32(dst + ptrdiff_t(1) * stride, top);
        StoreU32(dst + ptrdiff_t(2) * stride, top);
        StoreU32(dst + ptrdiff_t(3) * stride, top);
        return;
    }
    if (mode == 1) {
        for (int y = 0; y < 4; ++y) {
            const uint32_t v = uint32_t(availLeft ? dst[ptrdiff_t(y) * stride - 1] : 0) * 0x01010101u;
            StoreU32(dst + ptrdiff_t(y) * stride, v);
        }
        return;
    }

    int t0 = availTop ? dst[-stride + 0] : 0;
    int t1 = availTop ? dst[-stride + 1] : 0;
    int t2 = availTop ? dst[-stride + 2] : 0;
    int t3 = availTop ? dst[-stride + 3] : 0;
    int l0 = availLeft ? dst[ptrdiff_t(0) * stride - 1] : 0;
    int l1 = availLeft ? dst[ptrdiff_t(1) * stride - 1] : 0;
    int l2 = availLeft ? dst[ptrdiff_t(2) * stride - 1] : 0;
    int l3 = availLeft ? dst[ptrdiff_t(3) * stride - 1] : 0;

    if (mode == 2) {
        int dc = 128;
        if (availTop && availLeft) dc = (t0 + t1 + t2 + t3 + l0 + l1 + l2 + l3 + 4) >> 3;
        else if (availLeft) dc = (l0 + l1 + l2 + l3 + 2) >> 2;
        else if (availTop) dc = (t0 + t1 + t2 + t3 + 2) >> 2;
        const uint32_t w = uint32_t(dc) * 0x01010101u;
        StoreU32(dst + ptrdiff_t(0) * stride, w);
        StoreU32(dst + ptrdiff_t(1) * stride, w);
        StoreU32(dst + ptrdiff_t(2) * stride, w);
        StoreU32(dst + ptrdiff_t(3) * stride, w);
        return;
    }

    const int lt = availCorner ? dst[-stride - 1] : 0;
    const int t4 = availTop ? (availTopRight ? dst[-stride + 4] : t3) : 0;
    const int t5 = availTop ? (availTopRight ? dst[-stride + 5] : t3) : 0;
    const int t6 = availTop ? (availTopRight ? dst[-stride + 6] : t3) : 0;
    const int t7 = availTop ? (availTopRight ? dst[-stride + 7] : t3) : 0;

    auto avg2 = [](int a, int b) -> uint8_t { return static_cast<uint8_t>((a + b + 1) >> 1); };
    auto avg3 = [](int a, int b, int c) -> uint8_t { return static_cast<uint8_t>((a + 2 * b + c + 2) >> 2); };
    auto pack4 = [](uint8_t a, uint8_t b, uint8_t c, uint8_t d) -> uint32_t {
        return uint32_t(a) | (uint32_t(b) << 8) | (uint32_t(c) << 16) | (uint32_t(d) << 24);
    };

    switch (mode) {
    case 3: { // Diagonal Down-Left
        const uint8_t d0 = avg3(t0, t1, t2);
        const uint8_t d1 = avg3(t1, t2, t3);
        const uint8_t d2 = avg3(t2, t3, t4);
        const uint8_t d3 = avg3(t3, t4, t5);
        const uint8_t d4 = avg3(t4, t5, t6);
        const uint8_t d5 = avg3(t5, t6, t7);
        const uint8_t d6 = avg3(t6, t7, t7);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(d0, d1, d2, d3));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(d1, d2, d3, d4));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(d2, d3, d4, d5));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(d3, d4, d5, d6));
        break;
    }
    case 4: { // Diagonal Down-Right
        const uint8_t a0 = avg3(l3, l2, l1);
        const uint8_t a1 = avg3(l2, l1, l0);
        const uint8_t a2 = avg3(l1, l0, lt);
        const uint8_t a3 = avg3(l0, lt, t0);
        const uint8_t a4 = avg3(lt, t0, t1);
        const uint8_t a5 = avg3(t0, t1, t2);
        const uint8_t a6 = avg3(t1, t2, t3);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(a3, a4, a5, a6));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(a2, a3, a4, a5));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(a1, a2, a3, a4));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(a0, a1, a2, a3));
        break;
    }
    case 5: { // Vertical-Right
        const uint8_t vr0 = avg2(lt, t0), vr1 = avg2(t0, t1), vr2 = avg2(t1, t2), vr3 = avg2(t2, t3);
        const uint8_t vr4 = avg3(l0, lt, t0), vr5 = avg3(lt, t0, t1), vr6 = avg3(t0, t1, t2), vr7 = avg3(t1, t2, t3);
        const uint8_t vr8 = avg3(l1, l0, lt), vr9 = avg3(l2, l1, l0);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(vr0, vr1, vr2, vr3));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(vr4, vr5, vr6, vr7));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(vr8, vr0, vr1, vr2));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(vr9, vr4, vr5, vr6));
        break;
    }
    case 6: { // Horizontal-Down
        const uint8_t hd0 = avg2(lt, l0), hd1 = avg3(l0, lt, t0), hd2 = avg3(lt, t0, t1), hd3 = avg3(t0, t1, t2);
        const uint8_t hd4 = avg2(l0, l1), hd5 = avg3(l1, l0, lt);
        const uint8_t hd6 = avg2(l1, l2), hd7 = avg3(l2, l1, l0);
        const uint8_t hd8 = avg2(l2, l3), hd9 = avg3(l3, l2, l1);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(hd0, hd1, hd2, hd3));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(hd4, hd5, hd0, hd1));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(hd6, hd7, hd4, hd5));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(hd8, hd9, hd6, hd7));
        break;
    }
    case 7: { // Vertical-Left
        const uint8_t vl0 = avg2(t0, t1), vl1 = avg2(t1, t2), vl2 = avg2(t2, t3), vl3 = avg2(t3, t4), vl4 = avg2(t4, t5);
        const uint8_t vl5 = avg3(t0, t1, t2), vl6 = avg3(t1, t2, t3), vl7 = avg3(t2, t3, t4), vl8 = avg3(t3, t4, t5), vl9 = avg3(t4, t5, t6);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(vl0, vl1, vl2, vl3));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(vl5, vl6, vl7, vl8));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(vl1, vl2, vl3, vl4));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(vl6, vl7, vl8, vl9));
        break;
    }
    case 8: { // Horizontal-Up
        const uint8_t hu0 = avg2(l0, l1), hu1 = avg3(l0, l1, l2);
        const uint8_t hu2 = avg2(l1, l2), hu3 = avg3(l1, l2, l3);
        const uint8_t hu4 = avg2(l2, l3), hu5 = avg3(l2, l3, l3);
        const uint8_t hu6 = static_cast<uint8_t>(l3);
        StoreU32(dst + ptrdiff_t(0) * stride, pack4(hu0, hu1, hu2, hu3));
        StoreU32(dst + ptrdiff_t(1) * stride, pack4(hu2, hu3, hu4, hu5));
        StoreU32(dst + ptrdiff_t(2) * stride, pack4(hu4, hu5, hu6, hu6));
        StoreU32(dst + ptrdiff_t(3) * stride, pack4(hu6, hu6, hu6, hu6));
        break;
    }
    default: {
        const uint32_t w = 0x80808080u;
        for (int y = 0; y < 4; ++y) StoreU32(dst + ptrdiff_t(y) * stride, w);
        break;
    }
    }
}

void PredIntra8x8(uint8_t *dst, int stride, unsigned mode,
                  bool availLeft, bool availTop, bool availCorner, bool availTopRight) {
    int t[16], l[8];
    const int c = availCorner ? dst[-stride - 1] : 0;
    if (availTop) {
        const uint8_t *tr = dst - stride;
        for (int x = 0; x < 8; ++x) t[x] = tr[x];
        if (availTopRight) {
            for (int x = 8; x < 16; ++x) t[x] = tr[x];
        } else {
            for (int x = 8; x < 16; ++x) t[x] = t[7];
        }
    } else {
        for (int x = 0; x < 16; ++x) t[x] = 0;
    }
    for (int y = 0; y < 8; ++y) l[y] = availLeft ? dst[ptrdiff_t(y) * stride - 1] : 0;

    // Clause 8.3.2.2.1: reference sample filtering.
    int ft[16] = {}, fl[8] = {}, fc = c;
    if (availTop) {
        ft[0] = availCorner ? (c + 2 * t[0] + t[1] + 2) >> 2 : (3 * t[0] + t[1] + 2) >> 2;
        for (int x = 1; x < 15; ++x) ft[x] = (t[x - 1] + 2 * t[x] + t[x + 1] + 2) >> 2;
        ft[15] = (t[14] + 3 * t[15] + 2) >> 2;
    }
    if (availCorner) {
        if (availTop && availLeft) fc = (t[0] + 2 * c + l[0] + 2) >> 2;
        else if (availTop) fc = (3 * c + t[0] + 2) >> 2;
        else if (availLeft) fc = (3 * c + l[0] + 2) >> 2;
    }
    if (availLeft) {
        fl[0] = availCorner ? (c + 2 * l[0] + l[1] + 2) >> 2 : (3 * l[0] + l[1] + 2) >> 2;
        for (int y = 1; y < 7; ++y) fl[y] = (l[y - 1] + 2 * l[y] + l[y + 1] + 2) >> 2;
        fl[7] = (l[6] + 3 * l[7] + 2) >> 2;
    }

    auto P = [&](int x, int y) -> int { return y < 0 ? (x < 0 ? fc : ft[x]) : fl[y]; };
    auto avg2 = [](int a, int b) -> uint8_t { return static_cast<uint8_t>((a + b + 1) >> 1); };
    auto avg3 = [](int a, int b, int cc) -> uint8_t { return static_cast<uint8_t>((a + 2 * b + cc + 2) >> 2); };

    switch (mode) {
    case 0: { // Vertical
        uint8_t row[8];
        for (int x = 0; x < 8; ++x) row[x] = static_cast<uint8_t>(ft[x]);
        const uint64_t w = LoadU64(row);
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, w);
        break;
    }
    case 1: { // Horizontal
        for (int y = 0; y < 8; ++y)
            StoreU64(dst + ptrdiff_t(y) * stride, uint64_t(uint8_t(fl[y])) * 0x0101010101010101ull);
        break;
    }
    case 2: { // DC
        int dc = 128;
        if (availTop && availLeft) {
            int s = 0;
            for (int k = 0; k < 8; ++k) s += ft[k] + fl[k];
            dc = (s + 8) >> 4;
        } else if (availLeft) {
            int s = 0;
            for (int k = 0; k < 8; ++k) s += fl[k];
            dc = (s + 4) >> 3;
        } else if (availTop) {
            int s = 0;
            for (int k = 0; k < 8; ++k) s += ft[k];
            dc = (s + 4) >> 3;
        }
        const uint64_t w = uint64_t(uint8_t(dc)) * 0x0101010101010101ull;
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, w);
        break;
    }
    case 3: { // Diagonal Down-Left
        uint8_t diag[15];
        for (int i = 0; i < 14; ++i) diag[i] = avg3(ft[i], ft[i + 1], ft[i + 2]);
        diag[14] = avg3(ft[14], ft[15], ft[15]);
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, LoadU64(diag + y));
        break;
    }
    case 4: { // Diagonal Down-Right
        uint8_t diag[15];
        // diag[7 + x - y]
        for (int i = 0; i < 6; ++i) diag[i] = avg3(fl[7 - i], fl[6 - i], fl[5 - i]);
        diag[6] = avg3(fl[1], fl[0], fc);
        diag[7] = avg3(fl[0], fc, ft[0]);
        diag[8] = avg3(fc, ft[0], ft[1]);
        for (int i = 0; i < 6; ++i) diag[9 + i] = avg3(ft[i], ft[i + 1], ft[i + 2]);
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, LoadU64(diag + 7 - y));
        break;
    }
    case 5: { // Vertical-Right
        for (int y = 0; y < 8; ++y) {
            uint8_t *row = dst + ptrdiff_t(y) * stride;
            for (int x = 0; x < 8; ++x) {
                const int z = 2 * x - y;
                if (z >= 0 && (z & 1) == 0) row[x] = avg2(P(x - (y >> 1) - 1, -1), P(x - (y >> 1), -1));
                else if (z >= 0) row[x] = avg3(P(x - (y >> 1) - 2, -1), P(x - (y >> 1) - 1, -1), P(x - (y >> 1), -1));
                else if (z == -1) row[x] = avg3(fl[0], fc, ft[0]);
                else row[x] = avg3(P(-1, y - 2 * x - 1), P(-1, y - 2 * x - 2), P(-1, y - 2 * x - 3));
            }
        }
        break;
    }
    case 6: { // Horizontal-Down
        for (int y = 0; y < 8; ++y) {
            uint8_t *row = dst + ptrdiff_t(y) * stride;
            for (int x = 0; x < 8; ++x) {
                const int z = 2 * y - x;
                if (z >= 0 && (z & 1) == 0) row[x] = avg2(P(-1, y - (x >> 1) - 1), P(-1, y - (x >> 1)));
                else if (z >= 0) row[x] = avg3(P(-1, y - (x >> 1) - 2), P(-1, y - (x >> 1) - 1), P(-1, y - (x >> 1)));
                else if (z == -1) row[x] = avg3(fl[0], fc, ft[0]);
                else row[x] = avg3(P(x - 2 * y - 1, -1), P(x - 2 * y - 2, -1), P(x - 2 * y - 3, -1));
            }
        }
        break;
    }
    case 7: { // Vertical-Left
        uint8_t even[11], odd[11];
        for (int i = 0; i < 11; ++i) {
            even[i] = avg2(ft[i], ft[i + 1]);
            odd[i] = avg3(ft[i], ft[i + 1], ft[i + 2]);
        }
        for (int y = 0; y < 8; ++y) {
            const uint8_t *src = (y & 1) ? odd : even;
            StoreU64(dst + ptrdiff_t(y) * stride, LoadU64(src + (y >> 1)));
        }
        break;
    }
    case 8: { // Horizontal-Up
        for (int y = 0; y < 8; ++y) {
            uint8_t *row = dst + ptrdiff_t(y) * stride;
            for (int x = 0; x < 8; ++x) {
                const int z = x + 2 * y;
                if (z < 13 && (z & 1) == 0) row[x] = avg2(fl[y + (x >> 1)], fl[y + (x >> 1) + 1]);
                else if (z < 13) row[x] = avg3(fl[y + (x >> 1)], fl[y + (x >> 1) + 1], fl[y + (x >> 1) + 2]);
                else if (z == 13) row[x] = avg3(fl[6], fl[7], fl[7]);
                else row[x] = static_cast<uint8_t>(fl[7]);
            }
        }
        break;
    }
    default: {
        const uint64_t w = 0x8080808080808080ull;
        for (int y = 0; y < 8; ++y) StoreU64(dst + ptrdiff_t(y) * stride, w);
        break;
    }
    }
}

void McLuma(const uint8_t *srcBase, int srcStride, int refWidth, int refHeight,
            int xInt, int yInt, int xFrac, int yFrac,
            uint8_t *dst, int dstStride, int bw, int bh) {
    const int xClamped = Clip3(-(bw + 2), refWidth + 1, xInt);
    const int yClamped = Clip3(-(bh + 2), refHeight + 1, yInt);
    const uint8_t *src = srcBase + ptrdiff_t(yClamped) * srcStride + xClamped;
    if (bw == 16) McLumaWidth16(src, srcStride, xFrac, yFrac, dst, dstStride, bh);
    else McLumaWidthSmall(src, srcStride, xFrac, yFrac, dst, dstStride, bw, bh);
}

void McChroma(const uint8_t *srcBase, int srcStride, int refWidth, int refHeight,
              int xInt, int yInt, int xFrac, int yFrac,
              uint8_t *dst, int dstStride, int bw, int bh) {
    const int xClamped = Clip3(-bw, refWidth - 1, xInt);
    const int yClamped = Clip3(-bh, refHeight - 1, yInt);
    const uint8_t *src = srcBase + ptrdiff_t(yClamped) * srcStride + xClamped;

    if (xFrac == 0 && yFrac == 0) {
        if (bw == 8) {
            for (int y = 0; y < bh; ++y) StoreU64(dst + ptrdiff_t(y) * dstStride, LoadU64(src + ptrdiff_t(y) * srcStride));
        } else if (bw == 4) {
            for (int y = 0; y < bh; ++y) StoreU32(dst + ptrdiff_t(y) * dstStride, LoadU32(src + ptrdiff_t(y) * srcStride));
        } else {
            for (int y = 0; y < bh; ++y) StoreU16(dst + ptrdiff_t(y) * dstStride, LoadU16(src + ptrdiff_t(y) * srcStride));
        }
        return;
    }

    const uint8_t wA = static_cast<uint8_t>((8 - xFrac) * (8 - yFrac));
    const uint8_t wB = static_cast<uint8_t>(xFrac * (8 - yFrac));
    const uint8_t wC = static_cast<uint8_t>((8 - xFrac) * yFrac);
    const uint8_t wD = static_cast<uint8_t>(xFrac * yFrac);

    if (bw == 2) {
        for (int y = 0; y < bh; ++y) {
            const uint8_t *r0 = src + ptrdiff_t(y) * srcStride;
            const uint8_t *r1 = r0 + srcStride;
            uint8_t *d = dst + ptrdiff_t(y) * dstStride;
            d[0] = static_cast<uint8_t>((wA * r0[0] + wB * r0[1] + wC * r1[0] + wD * r1[1] + 32) >> 6);
            d[1] = static_cast<uint8_t>((wA * r0[1] + wB * r0[2] + wC * r1[1] + wD * r1[2] + 32) >> 6);
        }
        return;
    }

    if (yFrac == 0) {
        const __m128i wH = _mm_set1_epi16(static_cast<int16_t>((8 - xFrac) | (xFrac << 8)));
        const __m128i v4 = _mm_set1_epi16(4);
        for (int y = 0; y < bh; ++y) {
            const __m128i r = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + ptrdiff_t(y) * srcStride));
            const __m128i ab = _mm_unpacklo_epi8(r, _mm_srli_si128(r, 1));
            const __m128i sum = _mm_srli_epi16(_mm_add_epi16(_mm_maddubs_epi16(ab, wH), v4), 3);
            const __m128i out = _mm_packus_epi16(sum, sum);
            StoreRowU8(dst + ptrdiff_t(y) * dstStride, out, bw);
        }
        return;
    }

    if (xFrac == 0) {
        const __m128i wV = _mm_set1_epi16(static_cast<int16_t>((8 - yFrac) | (yFrac << 8)));
        const __m128i v4 = _mm_set1_epi16(4);
        __m128i r0 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(src));
        for (int y = 0; y < bh; ++y) {
            const __m128i r1 = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(src + ptrdiff_t(y + 1) * srcStride));
            const __m128i ac = _mm_unpacklo_epi8(r0, r1);
            const __m128i sum = _mm_srli_epi16(_mm_add_epi16(_mm_maddubs_epi16(ac, wV), v4), 3);
            StoreRowU8(dst + ptrdiff_t(y) * dstStride, _mm_packus_epi16(sum, sum), bw);
            r0 = r1;
        }
        return;
    }

    const __m128i wAB = _mm_set1_epi16(static_cast<int16_t>(wA | (wB << 8)));
    const __m128i wCD = _mm_set1_epi16(static_cast<int16_t>(wC | (wD << 8)));
    const __m128i v32 = _mm_set1_epi16(32);

    __m128i row0 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src));
    __m128i ab0 = _mm_unpacklo_epi8(row0, _mm_srli_si128(row0, 1));

    for (int y = 0; y < bh; ++y) {
        const __m128i row1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + ptrdiff_t(y + 1) * srcStride));
        const __m128i ab1 = _mm_unpacklo_epi8(row1, _mm_srli_si128(row1, 1));
        const __m128i p0 = _mm_maddubs_epi16(ab0, wAB);
        const __m128i p1 = _mm_maddubs_epi16(ab1, wCD);
        const __m128i sum = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(p0, p1), v32), 6);
        const __m128i out = _mm_packus_epi16(sum, sum);
        StoreRowU8(dst + ptrdiff_t(y) * dstStride, out, bw);
        ab0 = ab1;
    }
}

void BiAvg(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
           uint8_t *dst, int dstStride, int bw, int bh) {
    if (bw == 16) {
        for (int y = 0; y < bh; ++y) {
            const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i *>(a + ptrdiff_t(y) * aStride));
            const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i *>(b + ptrdiff_t(y) * bStride));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * dstStride), _mm_avg_epu8(va, vb));
        }
    } else if (bw == 8) {
        for (int y = 0; y < bh; ++y) {
            const __m128i va = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(a + ptrdiff_t(y) * aStride));
            const __m128i vb = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(b + ptrdiff_t(y) * bStride));
            _mm_storel_epi64(reinterpret_cast<__m128i *>(dst + ptrdiff_t(y) * dstStride), _mm_avg_epu8(va, vb));
        }
    } else if (bw == 4) {
        for (int y = 0; y < bh; ++y) {
            const __m128i va = _mm_cvtsi32_si128(static_cast<int>(LoadU32(a + ptrdiff_t(y) * aStride)));
            const __m128i vb = _mm_cvtsi32_si128(static_cast<int>(LoadU32(b + ptrdiff_t(y) * bStride)));
            StoreU32(dst + ptrdiff_t(y) * dstStride, static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_avg_epu8(va, vb))));
        }
    } else {
        for (int y = 0; y < bh; ++y) {
            const uint8_t *ra = a + ptrdiff_t(y) * aStride;
            const uint8_t *rb = b + ptrdiff_t(y) * bStride;
            uint8_t *rd = dst + ptrdiff_t(y) * dstStride;
            rd[0] = static_cast<uint8_t>((int(ra[0]) + int(rb[0]) + 1) >> 1);
            rd[1] = static_cast<uint8_t>((int(ra[1]) + int(rb[1]) + 1) >> 1);
        }
    }
}

void WeightUniInPlace(uint8_t *dst, int dstStride, int bw, int bh, int w, int o, int logWD) {
    if (bw >= 8) {
        const __m256i vw = _mm256_set1_epi32(w);
        const __m256i vo = _mm256_set1_epi32(o);
        const __m256i vRound = _mm256_set1_epi32(logWD >= 1 ? (1 << (logWD - 1)) : 0);
        const __m128i vShift = _mm_cvtsi32_si128(logWD);
        for (int y = 0; y < bh; ++y) {
            uint8_t *row = dst + ptrdiff_t(y) * dstStride;
            for (int x = 0; x < bw; x += 8) {
                const __m256i v = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(row + x)));
                __m256i prod = _mm256_mullo_epi32(v, vw);
                if (logWD >= 1) prod = _mm256_sra_epi32(_mm256_add_epi32(prod, vRound), vShift);
                const __m128i out = Pack8I32ToU8(_mm256_add_epi32(prod, vo));
                _mm_storel_epi64(reinterpret_cast<__m128i *>(row + x), out);
            }
        }
        return;
    }
    const int round = logWD >= 1 ? (1 << (logWD - 1)) : 0;
    for (int y = 0; y < bh; ++y) {
        uint8_t *row = dst + ptrdiff_t(y) * dstStride;
        for (int x = 0; x < bw; ++x) {
            const int v = logWD >= 1 ? (((int(row[x]) * w + round) >> logWD) + o) : (int(row[x]) * w + o);
            row[x] = Clip1(v);
        }
    }
}

void WeightBi(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
              uint8_t *dst, int dstStride, int bw, int bh,
              int w0, int o0, int w1, int o1, int logWD) {
    const int off = (o0 + o1 + 1) >> 1;
    const int round = 1 << logWD;
    const int shift = logWD + 1;
    if (bw >= 8) {
        const __m256i vw0 = _mm256_set1_epi32(w0);
        const __m256i vw1 = _mm256_set1_epi32(w1);
        const __m256i vRound = _mm256_set1_epi32(round);
        const __m256i vOff = _mm256_set1_epi32(off);
        const __m128i vShift = _mm_cvtsi32_si128(shift);
        for (int y = 0; y < bh; ++y) {
            const uint8_t *ra = a + ptrdiff_t(y) * aStride;
            const uint8_t *rb = b + ptrdiff_t(y) * bStride;
            uint8_t *rd = dst + ptrdiff_t(y) * dstStride;
            for (int x = 0; x < bw; x += 8) {
                const __m256i va = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(ra + x)));
                const __m256i vb = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(rb + x)));
                const __m256i sum = _mm256_add_epi32(_mm256_add_epi32(_mm256_mullo_epi32(va, vw0),
                                                                     _mm256_mullo_epi32(vb, vw1)), vRound);
                const __m128i out = Pack8I32ToU8(_mm256_add_epi32(_mm256_sra_epi32(sum, vShift), vOff));
                _mm_storel_epi64(reinterpret_cast<__m128i *>(rd + x), out);
            }
        }
        return;
    }
    for (int y = 0; y < bh; ++y) {
        const uint8_t *ra = a + ptrdiff_t(y) * aStride;
        const uint8_t *rb = b + ptrdiff_t(y) * bStride;
        uint8_t *rd = dst + ptrdiff_t(y) * dstStride;
        for (int x = 0; x < bw; ++x)
            rd[x] = Clip1((((int(ra[x]) * w0 + int(rb[x]) * w1 + round) >> shift) + off));
    }
}

void WeightBiImplicit(const uint8_t *a, int aStride, const uint8_t *b, int bStride,
                      uint8_t *dst, int dstStride, int bw, int bh, int w1) {
    const int w0 = 64 - w1;
    if (bw >= 8) {
        const __m256i vw0 = _mm256_set1_epi32(w0);
        const __m256i vw1 = _mm256_set1_epi32(w1);
        const __m256i v32 = _mm256_set1_epi32(32);
        for (int y = 0; y < bh; ++y) {
            const uint8_t *ra = a + ptrdiff_t(y) * aStride;
            const uint8_t *rb = b + ptrdiff_t(y) * bStride;
            uint8_t *rd = dst + ptrdiff_t(y) * dstStride;
            for (int x = 0; x < bw; x += 8) {
                const __m256i va = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(ra + x)));
                const __m256i vb = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(rb + x)));
                const __m256i sum = _mm256_add_epi32(_mm256_add_epi32(_mm256_mullo_epi32(va, vw0),
                                                                     _mm256_mullo_epi32(vb, vw1)), v32);
                const __m128i out = Pack8I32ToU8(_mm256_srai_epi32(sum, 6));
                _mm_storel_epi64(reinterpret_cast<__m128i *>(rd + x), out);
            }
        }
        return;
    }
    for (int y = 0; y < bh; ++y) {
        const uint8_t *ra = a + ptrdiff_t(y) * aStride;
        const uint8_t *rb = b + ptrdiff_t(y) * bStride;
        uint8_t *rd = dst + ptrdiff_t(y) * dstStride;
        for (int x = 0; x < bw; ++x)
            rd[x] = Clip1((int(ra[x]) * w0 + int(rb[x]) * w1 + 32) >> 6);
    }
}

void DeblockLumaH_Bs123(uint8_t *edge, int stride, const uint8_t bs[4], int alpha, int beta, const int8_t tc0[4]) {
    const __m256i p2 = Load16U8ToI16(edge - ptrdiff_t(3) * stride);
    __m256i p1 = Load16U8ToI16(edge - ptrdiff_t(2) * stride);
    __m256i p0 = Load16U8ToI16(edge - ptrdiff_t(1) * stride);
    __m256i q0 = Load16U8ToI16(edge + ptrdiff_t(0) * stride);
    __m256i q1 = Load16U8ToI16(edge + ptrdiff_t(1) * stride);
    const __m256i q2 = Load16U8ToI16(edge + ptrdiff_t(2) * stride);

    if (!FilterLuma16_Bs123(p2, p1, p0, q0, q1, q2, bs, alpha, beta, tc0)) return;

    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge - ptrdiff_t(2) * stride), Pack16I16ToU8(p1));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge - ptrdiff_t(1) * stride), Pack16I16ToU8(p0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge + ptrdiff_t(0) * stride), Pack16I16ToU8(q0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge + ptrdiff_t(1) * stride), Pack16I16ToU8(q1));
}

void DeblockLumaH_Bs4(uint8_t *edge, int stride, int alpha, int beta) {
    const __m256i p3 = Load16U8ToI16(edge - ptrdiff_t(4) * stride);
    __m256i p2 = Load16U8ToI16(edge - ptrdiff_t(3) * stride);
    __m256i p1 = Load16U8ToI16(edge - ptrdiff_t(2) * stride);
    __m256i p0 = Load16U8ToI16(edge - ptrdiff_t(1) * stride);
    __m256i q0 = Load16U8ToI16(edge + ptrdiff_t(0) * stride);
    __m256i q1 = Load16U8ToI16(edge + ptrdiff_t(1) * stride);
    __m256i q2 = Load16U8ToI16(edge + ptrdiff_t(2) * stride);
    const __m256i q3 = Load16U8ToI16(edge + ptrdiff_t(3) * stride);

    if (!FilterLuma16_Bs4(p3, p2, p1, p0, q0, q1, q2, q3, alpha, beta)) return;

    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge - ptrdiff_t(3) * stride), Pack16I16ToU8(p2));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge - ptrdiff_t(2) * stride), Pack16I16ToU8(p1));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge - ptrdiff_t(1) * stride), Pack16I16ToU8(p0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge + ptrdiff_t(0) * stride), Pack16I16ToU8(q0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge + ptrdiff_t(1) * stride), Pack16I16ToU8(q1));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(edge + ptrdiff_t(2) * stride), Pack16I16ToU8(q2));
}

void DeblockLumaV_Bs123(uint8_t *edge, int stride, const uint8_t bs[4], int alpha, int beta, const int8_t tc0[4]) {
    __m128i topR[8], botR[8], topC[8], botC[8];
    for (int y = 0; y < 8; ++y) {
        topR[y] = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(edge - 4 + ptrdiff_t(y) * stride));
        botR[y] = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(edge - 4 + ptrdiff_t(y + 8) * stride));
    }
    Transpose8x8U8(topR, topC);
    Transpose8x8U8(botR, botC);

    const __m256i p2 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[1], botC[1]));
    __m256i p1 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[2], botC[2]));
    __m256i p0 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[3], botC[3]));
    __m256i q0 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[4], botC[4]));
    __m256i q1 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[5], botC[5]));
    const __m256i q2 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[6], botC[6]));

    if (!FilterLuma16_Bs123(p2, p1, p0, q0, q1, q2, bs, alpha, beta, tc0)) return;

    const __m128i cp1 = Pack16I16ToU8(p1);
    const __m128i cp0 = Pack16I16ToU8(p0);
    const __m128i cq0 = Pack16I16ToU8(q0);
    const __m128i cq1 = Pack16I16ToU8(q1);

    topC[2] = cp1; botC[2] = _mm_srli_si128(cp1, 8);
    topC[3] = cp0; botC[3] = _mm_srli_si128(cp0, 8);
    topC[4] = cq0; botC[4] = _mm_srli_si128(cq0, 8);
    topC[5] = cq1; botC[5] = _mm_srli_si128(cq1, 8);

    __m128i topOut[8], botOut[8];
    Transpose8x8U8(topC, topOut);
    Transpose8x8U8(botC, botOut);
    for (int y = 0; y < 8; ++y) {
        _mm_storel_epi64(reinterpret_cast<__m128i *>(edge - 4 + ptrdiff_t(y) * stride), topOut[y]);
        _mm_storel_epi64(reinterpret_cast<__m128i *>(edge - 4 + ptrdiff_t(y + 8) * stride), botOut[y]);
    }
}

void DeblockLumaV_Bs4(uint8_t *edge, int stride, int alpha, int beta) {
    __m128i topR[8], botR[8], topC[8], botC[8];
    for (int y = 0; y < 8; ++y) {
        topR[y] = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(edge - 4 + ptrdiff_t(y) * stride));
        botR[y] = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(edge - 4 + ptrdiff_t(y + 8) * stride));
    }
    Transpose8x8U8(topR, topC);
    Transpose8x8U8(botR, botC);

    const __m256i p3 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[0], botC[0]));
    __m256i p2 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[1], botC[1]));
    __m256i p1 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[2], botC[2]));
    __m256i p0 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[3], botC[3]));
    __m256i q0 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[4], botC[4]));
    __m256i q1 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[5], botC[5]));
    __m256i q2 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[6], botC[6]));
    const __m256i q3 = _mm256_cvtepu8_epi16(_mm_unpacklo_epi64(topC[7], botC[7]));

    if (!FilterLuma16_Bs4(p3, p2, p1, p0, q0, q1, q2, q3, alpha, beta)) return;

    const __m128i cp2 = Pack16I16ToU8(p2);
    const __m128i cp1 = Pack16I16ToU8(p1);
    const __m128i cp0 = Pack16I16ToU8(p0);
    const __m128i cq0 = Pack16I16ToU8(q0);
    const __m128i cq1 = Pack16I16ToU8(q1);
    const __m128i cq2 = Pack16I16ToU8(q2);

    topC[1] = cp2; botC[1] = _mm_srli_si128(cp2, 8);
    topC[2] = cp1; botC[2] = _mm_srli_si128(cp1, 8);
    topC[3] = cp0; botC[3] = _mm_srli_si128(cp0, 8);
    topC[4] = cq0; botC[4] = _mm_srli_si128(cq0, 8);
    topC[5] = cq1; botC[5] = _mm_srli_si128(cq1, 8);
    topC[6] = cq2; botC[6] = _mm_srli_si128(cq2, 8);

    __m128i topOut[8], botOut[8];
    Transpose8x8U8(topC, topOut);
    Transpose8x8U8(botC, botOut);
    for (int y = 0; y < 8; ++y) {
        _mm_storel_epi64(reinterpret_cast<__m128i *>(edge - 4 + ptrdiff_t(y) * stride), topOut[y]);
        _mm_storel_epi64(reinterpret_cast<__m128i *>(edge - 4 + ptrdiff_t(y + 8) * stride), botOut[y]);
    }
}

void DeblockChromaH_Bs123(uint8_t *edgeCb, uint8_t *edgeCr, int stride, const uint8_t bs[4],
                          int alphaCb, int betaCb, const int8_t tc0Cb[4],
                          int alphaCr, int betaCr, const int8_t tc0Cr[4]) {
    const __m256i p1 = LoadChromaPair(edgeCb - ptrdiff_t(2) * stride, edgeCr - ptrdiff_t(2) * stride);
    __m256i p0 = LoadChromaPair(edgeCb - ptrdiff_t(1) * stride, edgeCr - ptrdiff_t(1) * stride);
    __m256i q0 = LoadChromaPair(edgeCb, edgeCr);
    const __m256i q1 = LoadChromaPair(edgeCb + ptrdiff_t(1) * stride, edgeCr + ptrdiff_t(1) * stride);

    if (!FilterChroma16_Bs123(p1, p0, q0, q1, bs, alphaCb, betaCb, tc0Cb, alphaCr, betaCr, tc0Cr)) return;

    StoreChromaPair(edgeCb - ptrdiff_t(1) * stride, edgeCr - ptrdiff_t(1) * stride, p0);
    StoreChromaPair(edgeCb, edgeCr, q0);
}

void DeblockChromaH_Bs4(uint8_t *edgeCb, uint8_t *edgeCr, int stride,
                        int alphaCb, int betaCb, int alphaCr, int betaCr) {
    const __m256i p1 = LoadChromaPair(edgeCb - ptrdiff_t(2) * stride, edgeCr - ptrdiff_t(2) * stride);
    __m256i p0 = LoadChromaPair(edgeCb - ptrdiff_t(1) * stride, edgeCr - ptrdiff_t(1) * stride);
    __m256i q0 = LoadChromaPair(edgeCb, edgeCr);
    const __m256i q1 = LoadChromaPair(edgeCb + ptrdiff_t(1) * stride, edgeCr + ptrdiff_t(1) * stride);

    if (!FilterChroma16_Bs4(p1, p0, q0, q1, alphaCb, betaCb, alphaCr, betaCr)) return;

    StoreChromaPair(edgeCb - ptrdiff_t(1) * stride, edgeCr - ptrdiff_t(1) * stride, p0);
    StoreChromaPair(edgeCb, edgeCr, q0);
}

void DeblockChromaV_Bs123(uint8_t *edgeCb, uint8_t *edgeCr, int stride, const uint8_t bs[4],
                          int alphaCb, int betaCb, const int8_t tc0Cb[4],
                          int alphaCr, int betaCr, const int8_t tc0Cr[4]) {
    uint8_t p1b[16], p0b[16], q0b[16], q1b[16];
    for (int y = 0; y < 8; ++y) {
        const uint8_t *rcb = edgeCb - 2 + ptrdiff_t(y) * stride;
        const uint8_t *rcr = edgeCr - 2 + ptrdiff_t(y) * stride;
        p1b[y] = rcb[0]; p0b[y] = rcb[1]; q0b[y] = rcb[2]; q1b[y] = rcb[3];
        p1b[8 + y] = rcr[0]; p0b[8 + y] = rcr[1]; q0b[8 + y] = rcr[2]; q1b[8 + y] = rcr[3];
    }
    const __m256i p1 = Load16U8ToI16(p1b);
    __m256i p0 = Load16U8ToI16(p0b);
    __m256i q0 = Load16U8ToI16(q0b);
    const __m256i q1 = Load16U8ToI16(q1b);

    if (!FilterChroma16_Bs123(p1, p0, q0, q1, bs, alphaCb, betaCb, tc0Cb, alphaCr, betaCr, tc0Cr)) return;

    _mm_storeu_si128(reinterpret_cast<__m128i *>(p0b), Pack16I16ToU8(p0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(q0b), Pack16I16ToU8(q0));
    for (int y = 0; y < 8; ++y) {
        edgeCb[ptrdiff_t(y) * stride - 1] = p0b[y];
        edgeCb[ptrdiff_t(y) * stride + 0] = q0b[y];
        edgeCr[ptrdiff_t(y) * stride - 1] = p0b[8 + y];
        edgeCr[ptrdiff_t(y) * stride + 0] = q0b[8 + y];
    }
}

void DeblockChromaV_Bs4(uint8_t *edgeCb, uint8_t *edgeCr, int stride,
                        int alphaCb, int betaCb, int alphaCr, int betaCr) {
    uint8_t p1b[16], p0b[16], q0b[16], q1b[16];
    for (int y = 0; y < 8; ++y) {
        const uint8_t *rcb = edgeCb - 2 + ptrdiff_t(y) * stride;
        const uint8_t *rcr = edgeCr - 2 + ptrdiff_t(y) * stride;
        p1b[y] = rcb[0]; p0b[y] = rcb[1]; q0b[y] = rcb[2]; q1b[y] = rcb[3];
        p1b[8 + y] = rcr[0]; p0b[8 + y] = rcr[1]; q0b[8 + y] = rcr[2]; q1b[8 + y] = rcr[3];
    }
    const __m256i p1 = Load16U8ToI16(p1b);
    __m256i p0 = Load16U8ToI16(p0b);
    __m256i q0 = Load16U8ToI16(q0b);
    const __m256i q1 = Load16U8ToI16(q1b);

    if (!FilterChroma16_Bs4(p1, p0, q0, q1, alphaCb, betaCb, alphaCr, betaCr)) return;

    _mm_storeu_si128(reinterpret_cast<__m128i *>(p0b), Pack16I16ToU8(p0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(q0b), Pack16I16ToU8(q0));
    for (int y = 0; y < 8; ++y) {
        edgeCb[ptrdiff_t(y) * stride - 1] = p0b[y];
        edgeCb[ptrdiff_t(y) * stride + 0] = q0b[y];
        edgeCr[ptrdiff_t(y) * stride - 1] = p0b[8 + y];
        edgeCr[ptrdiff_t(y) * stride + 0] = q0b[8 + y];
    }
}

} // namespace bc250::h264dec::cpu
