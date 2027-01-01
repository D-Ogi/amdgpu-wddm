/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Comprehensive self-test and negative-control gate for cpu::CpuPictureStore and cpu::RowReconstructor,
// comparing byte-for-byte against reference::Reconstruct across all H.264 High Profile tools.
#pragma once
#include "../cpu/avx2_kernels.h"
#include "../cpu/cpu_store.h"
#include "../cpu/row_pipeline.h"
#include "../cpu/row_reconstructor.h"
#include "../reference/reconstruct.h"
#include "../syntax/params.h"
#include "../syntax/records.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

namespace bc250::h264dec::tests {

namespace cpu_gate_detail {

inline uint8_t Pattern(unsigned a, unsigned b, unsigned salt) {
    return static_cast<uint8_t>((a * 37u + b * 83u + salt * 151u) & 0xFFu);
}

inline uint8_t NeighboursOf(unsigned mbx, unsigned mby, unsigned widthMbs, bool filter) {
    uint8_t n = 0;
    if (mbx > 0) n |= kIntraAvailA;
    if (mby > 0) n |= kIntraAvailB;
    if (mby > 0 && mbx + 1 < widthMbs) n |= kIntraAvailC;
    if (mby > 0 && mbx > 0) n |= kIntraAvailD;
    if (filter) {
        n |= kFilterInternalEdges;
        if (mbx > 0) n |= kFilterLeftEdge;
        if (mby > 0) n |= kFilterTopEdge;
    }
    return n;
}

inline bool IsUniformL0Motion(const MbMotion &m) {
    for (unsigned p = 0; p < 4; ++p) {
        if (m.refIdx[1][p] >= 0) return false;
        if (m.refIdx[0][p] != m.refIdx[0][0] || m.refSurface[0][p] != m.refSurface[0][0]) return false;
    }
    for (unsigned blk = 1; blk < 16; ++blk) {
        if (m.mv[0][blk][0] != m.mv[0][0][0] || m.mv[0][blk][1] != m.mv[0][0][1]) return false;
    }
    return true;
}

inline unsigned PopCount32(uint32_t v) {
    unsigned n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

// Feeds a flat DecodedPicture into cpu::RowReconstructor as MbRowPackets (optionally out-of-order / split).
inline bool ReconstructViaCpuRows(const DecodedPicture &pic,
                                  const Frame *const *refs, unsigned refCount,
                                  const Frame *conceal,
                                  Frame &out,
                                  bool reverseRows = false,
                                  bool splitMidRow = false) {
    std::vector<std::unique_ptr<cpu::CpuPicture>> cpuRefs(refCount);
    const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
    const unsigned nRefs = refCount > cpu::kMaxSlots ? cpu::kMaxSlots : refCount;
    for (unsigned i = 0; i < nRefs; ++i) {
        if (!refs || !refs[i]) continue;
        cpuRefs[i] = std::make_unique<cpu::CpuPicture>();
        if (!cpuRefs[i]->ImportFromFrame(*refs[i])) return false;
        refPtrs[i] = cpuRefs[i].get();
    }
    std::unique_ptr<cpu::CpuPicture> cpuConceal;
    if (conceal) {
        cpuConceal = std::make_unique<cpu::CpuPicture>();
        if (!cpuConceal->ImportFromFrame(*conceal)) return false;
    }

    cpu::CpuPicture dst;
    if (!dst.Allocate(pic.widthMbs, pic.heightMbs)) return false;

    cpu::RowReconstructor recon;
    if (!recon.BeginPicture(pic.widthMbs, pic.heightMbs, refPtrs, nRefs, cpuConceal.get(), dst)) return false;

    for (const SliceRecord &sr : pic.slices) {
        const int16_t *imp = nullptr;
        size_t impCount = 0;
        if (sr.weightMode == kWeightImplicit && sr.implicitOffset < pic.implicitWeights.size()) {
            imp = pic.implicitWeights.data() + sr.implicitOffset;
            impCount = pic.implicitWeights.size() - sr.implicitOffset;
            if (impCount > 1024u) impCount = 1024u;
        }
        recon.OnSliceHeader(sr, imp, impCount);
    }

    auto emitSpan = [&](uint16_t mby, uint16_t startX, uint16_t endX) {
        // Skip spans where every MB is concealed (matches PictureDecoder omitting failed/missing spans).
        uint16_t x = startX;
        while (x < endX) {
            while (x < endX && pic.mbs[size_t(mby) * pic.widthMbs + x].kind == kMbConcealed) ++x;
            if (x >= endX) break;
            uint16_t runStart = x;
            while (x < endX && pic.mbs[size_t(mby) * pic.widthMbs + x].kind != kMbConcealed &&
                   (x - runStart) < kMaxRowPacketMbs) ++x;
            MbRowPacket &pkt = recon.AcquireRow(mby, pic.widthMbs, runStart);
            for (uint16_t cx = runStart; cx < x; ++cx) {
                const uint32_t addr = uint32_t(mby) * pic.widthMbs + cx;
                const MbRecord &src = pic.mbs[addr];
                const MbMotion &mot = pic.motion[addr];
                MbCompact &dstMb = pkt.mbs[cx - runStart];
                memset(&dstMb, 0, sizeof(dstMb));
                dstMb.kind = src.kind;
                dstMb.flags = src.flags & kMbCompactTransform8x8;
                dstMb.intra16Mode = src.intra16Mode;
                dstMb.chromaMode = src.chromaMode;
                dstMb.cbp = src.cbp;
                dstMb.qpY = src.qpY;
                dstMb.qpCb = src.qpCb;
                dstMb.qpCr = src.qpCr;
                dstMb.slice = src.slice;
                dstMb.neighbours = src.neighbours;
                dstMb.codedMask = src.codedMask;
                dstMb.nonZeroLuma = src.nonZeroLuma;
                if (src.kind == kMbIntra4x4 || src.kind == kMbIntra8x8) {
                    dstMb.intraModes[0] = src.intraModes[0];
                    dstMb.intraModes[1] = src.intraModes[1];
                } else if (src.kind == kMbInter) {
                    if (IsUniformL0Motion(mot)) {
                        dstMb.flags |= kMbFlagUniformL0;
                        dstMb.inter.mvx = mot.mv[0][0][0];
                        dstMb.inter.mvy = mot.mv[0][0][1];
                        dstMb.inter.refSurface = mot.refSurface[0][0];
                        dstMb.inter.refIdx = mot.refIdx[0][0];
                    } else {
                        dstMb.flags |= kMbFlagFullMotion;
                        dstMb.inter.motionIdx = static_cast<uint16_t>(pkt.fullMotion.size());
                        pkt.fullMotion.push_back(mot);
                    }
                }
                if (src.kind == kMbIntraPcm) {
                    dstMb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                    pkt.pcm.insert(pkt.pcm.end(), pic.pcm.begin() + src.coeffOffset,
                                   pic.pcm.begin() + src.coeffOffset + 384u);
                } else if (src.codedMask) {
                    dstMb.coeffOffset = static_cast<uint32_t>(pkt.coeffs.size());
                    const unsigned vals = PopCount32(src.codedMask) * 16u;
                    pkt.coeffs.insert(pkt.coeffs.end(), pic.coeffs.begin() + src.coeffOffset,
                                      pic.coeffs.begin() + src.coeffOffset + vals);
                }
            }
            pkt.mbEnd = x;
            recon.CommitRow(pkt);
        }
    };

    for (unsigned idx = 0; idx < pic.heightMbs; ++idx) {
        const uint16_t mby = reverseRows ? uint16_t(pic.heightMbs - 1u - idx) : uint16_t(idx);
        if (splitMidRow && pic.widthMbs >= 2) {
            const uint16_t mid = uint16_t(pic.widthMbs / 2u);
            emitSpan(mby, 0, mid);
            emitSpan(mby, mid, pic.widthMbs);
        } else {
            emitSpan(mby, 0, pic.widthMbs);
        }
    }

    recon.EndPicture();
    dst.ExportToFrame(out);
    return true;
}

inline Frame MakeRefFrame(unsigned widthMbs, unsigned heightMbs, unsigned salt) {
    Frame f;
    f.Allocate(widthMbs, heightMbs);
    for (unsigned y = 0; y < f.height; ++y)
        for (unsigned x = 0; x < f.width; ++x)
            f.y[size_t(y) * f.width + x] = Pattern(x, y, salt);
    const unsigned cw = f.width / 2u, ch = f.height / 2u;
    for (unsigned y = 0; y < ch; ++y)
        for (unsigned x = 0; x < cw; ++x) {
            f.cb[size_t(y) * cw + x] = Pattern(x, y, salt + 3u);
            f.cr[size_t(y) * cw + x] = Pattern(x, y, salt + 7u);
        }
    return f;
}

inline bool FramesEqual(const Frame &a, const Frame &b) {
    return a.width == b.width && a.height == b.height && a.y == b.y && a.cb == b.cb && a.cr == b.cr;
}

inline bool VerifyAgainstRef(const DecodedPicture &pic,
                             const Frame *const *refs, unsigned refCount,
                             const Frame *conceal,
                             const char *name,
                             bool reverseRows = false,
                             bool splitMidRow = false) {
    Frame refOut, cpuOut;
    Reconstruct(pic, refs, refCount, conceal, refOut);
    if (!ReconstructViaCpuRows(pic, refs, refCount, conceal, cpuOut, reverseRows, splitMidRow)) {
        std::fprintf(stderr, "cpu_gate FAIL (%s): ReconstructViaCpuRows returned false\n", name);
        return false;
    }
    if (!FramesEqual(refOut, cpuOut)) {
        for (size_t i = 0; i < refOut.y.size(); ++i) {
            if (refOut.y[i] != cpuOut.y[i]) {
                std::fprintf(stderr, "cpu_gate FAIL (%s): Y(%zu,%zu) ref=%u cpu=%u\n",
                             name, i % refOut.width, i / refOut.width, refOut.y[i], cpuOut.y[i]);
                return false;
            }
        }
        const unsigned cw = refOut.width / 2u;
        for (size_t i = 0; i < refOut.cb.size(); ++i) {
            if (refOut.cb[i] != cpuOut.cb[i] || refOut.cr[i] != cpuOut.cr[i]) {
                std::fprintf(stderr, "cpu_gate FAIL (%s): C(%zu,%zu) Cb ref=%u cpu=%u Cr ref=%u cpu=%u\n",
                             name, i % cw, i / cw, refOut.cb[i], cpuOut.cb[i], refOut.cr[i], cpuOut.cr[i]);
                return false;
            }
        }
        return false;
    }
    return true;
}

} // namespace cpu_gate_detail

inline unsigned CpuReconstructorSelfTest() {
    using namespace cpu_gate_detail;
    unsigned failures = 0;
    auto check = [&](bool ok, const char *what) {
        if (!ok) {
            ++failures;
            std::fprintf(stderr, "cpu_gate FAIL: %s\n", what);
        }
    };

    // 1. Stride set-aliasing guard & store staging commit semantics.
    {
        check(cpu::ComputeSafeStride(1920 + 64) == 1984, "1080p Y stride == 1984");
        check(cpu::ComputeSafeStride(960 + 32) == 1088, "1080p C stride == 1088");
        for (int w = 16; w <= 4096; w += 16) {
            const int s = cpu::ComputeSafeStride(w + 64);
            if ((s & 63) != 0 || (s & 1023) == 0 || s < w + 64) {
                check(false, "ComputeSafeStride invariant");
                break;
            }
        }
        cpu::CpuPictureStore store;
        check(store.Configure(4, 3), "CpuPictureStore::Configure");
        cpu::CpuPicture *slot0 = store.AcquireSlot(0);
        check(slot0 != nullptr && slot0->Valid(), "AcquireSlot(0)");
        slot0->FillMidGrey();
        cpu::CpuPicture *stg = store.Staging();
        check(stg != nullptr && stg != slot0, "Staging distinct from slot 0");
        memset(stg->Y(), 42, size_t(stg->WidthY()));
        // Before commit, slot 0 stays mid-grey (rollback safety).
        check(store.Slot(0)->Y()[0] == 128, "slot 0 untouched before commit");
        check(store.CommitStagingToSlot(0), "CommitStagingToSlot(0)");
        check(store.Slot(0)->Y()[0] == 42, "slot 0 updated after commit");
    }

    // 1b. ImportFromFrame input-bounds negative tests (empty/truncated planes and MB-count wrap).
    {
        Frame emptyPlanes;
        emptyPlanes.width = 16;
        emptyPlanes.height = 16;
        cpu::CpuPicture pic;
        check(!pic.ImportFromFrame(emptyPlanes) && !pic.Valid(),
              "ImportFromFrame rejects 16x16 frame with empty planes");

        Frame badY = MakeRefFrame(1, 1, 5);
        badY.y.pop_back();
        check(!pic.ImportFromFrame(badY) && !pic.Valid(),
              "ImportFromFrame rejects truncated Y plane");

        Frame badCb = MakeRefFrame(1, 1, 7);
        badCb.cb.pop_back();
        check(!pic.ImportFromFrame(badCb) && !pic.Valid(),
              "ImportFromFrame rejects truncated Cb plane");

        Frame badCr = MakeRefFrame(1, 1, 9);
        badCr.cr.pop_back();
        check(!pic.ImportFromFrame(badCr) && !pic.Valid(),
              "ImportFromFrame rejects truncated Cr plane");

        Frame wrapWidth = MakeRefFrame(1, 1, 11);
        wrapWidth.width = 0x10001u * 16u;
        check(!pic.ImportFromFrame(wrapWidth) && !pic.Valid(),
              "ImportFromFrame rejects width exceeding 16-bit MB range");

        Frame good = MakeRefFrame(1, 1, 13);
        Frame roundTrip;
        check(pic.ImportFromFrame(good) && pic.Valid(), "ImportFromFrame accepts valid 16x16 frame");
        check(!pic.ImportFromFrame(emptyPlanes) && pic.Valid(),
              "ImportFromFrame failure preserves prior valid picture");
        pic.ExportToFrame(roundTrip);
        check(FramesEqual(good, roundTrip), "ImportFromFrame round-trip matches source frame");
    }

    // 2. Extreme int16_t [-32768, 32767] 4x4 & 8x8 IDCT bit-exactness vs reference.
    for (unsigned is8 : {0u, 1u}) {
        DecodedPicture pic;
        pic.widthMbs = 2; pic.heightMbs = 2;
        pic.mbs.resize(4); pic.motion.resize(4);
        SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 1;
        pic.slices.push_back(sr);
        for (unsigned a = 0; a < 4; ++a) {
            MbRecord &mb = pic.mbs[a];
            mb.kind = is8 ? kMbIntra8x8 : kMbIntra4x4;
            mb.flags = is8 ? kMbTransform8x8 : 0u;
            mb.qpY = mb.qpCb = mb.qpCr = 26;
            mb.neighbours = NeighboursOf(a & 1u, a >> 1u, 2, false);
            mb.codedMask = 0x00FFFFFFu;
            mb.nonZeroLuma = 0xFFFFu;
            mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
            const int16_t extreme[8] = {-32768, 32767, -32767, 32766, -16384, 16384, -1, 1};
            for (unsigned i = 0; i < 384; ++i)
                pic.coeffs.push_back(extreme[(i + a * 3u) & 7u]);
        }
        check(VerifyAgainstRef(pic, nullptr, 0, nullptr, is8 ? "idct8x8-extreme" : "idct4x4-extreme"),
              is8 ? "idct8x8 extreme int16" : "idct4x4 extreme int16");
    }

    // 3. All Intra4x4 (0..8), Intra8x8 (0..8 with 1-2-1 filter), Intra16x16 (0..3), IntraChroma (0..3), I_PCM.
    for (unsigned mode = 0; mode < 9; ++mode) {
        for (uint8_t kind : {uint8_t(kMbIntra4x4), uint8_t(kMbIntra8x8)}) {
            DecodedPicture pic;
            pic.widthMbs = 3; pic.heightMbs = 3;
            pic.mbs.resize(9); pic.motion.resize(9);
            SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 0;
            sr.filterOffsetA = 4; sr.filterOffsetB = -2;
            pic.slices.push_back(sr);
            for (unsigned a = 0; a < 9; ++a) {
                MbRecord &mb = pic.mbs[a];
                mb.kind = (a == 4) ? kMbIntraPcm : kind;
                mb.flags = (mb.kind == kMbIntra8x8) ? kMbTransform8x8 : 0u;
                mb.chromaMode = uint8_t(mode & 3u);
                mb.qpY = (mb.kind == kMbIntraPcm) ? 0u : uint8_t(20u + a * 2u);
                mb.qpCb = (mb.kind == kMbIntraPcm) ? 0u : uint8_t(18u + a);
                mb.qpCr = (mb.kind == kMbIntraPcm) ? 6u : uint8_t(24u + a);
                mb.neighbours = NeighboursOf(a % 3u, a / 3u, 3, true);
                if (mb.kind == kMbIntraPcm) {
                    mb.coeffOffset = static_cast<uint32_t>(pic.pcm.size());
                    for (unsigned i = 0; i < 384; ++i) pic.pcm.push_back(Pattern(a, i, 19));
                    continue;
                }
                uint32_t packed = 0;
                for (unsigned b = 0; b < 8; ++b) packed |= uint32_t(mode) << (b * 4u);
                mb.intraModes[0] = packed;
                mb.intraModes[1] = (mb.kind == kMbIntra4x4) ? packed : 0u;
                mb.codedMask = 0x00FFFFFFu;
                mb.nonZeroLuma = 0xFFFFu;
                mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
                for (unsigned i = 0; i < 384; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a, i, mode + 1)) - 128));
            }
            check(VerifyAgainstRef(pic, nullptr, 0, nullptr, kind == kMbIntra8x8 ? "intra8x8-pcm-db" : "intra4x4-pcm-db"),
                  "intra NxN + PCM + deblock");
        }
    }
    for (unsigned mode = 0; mode < 4; ++mode) {
        DecodedPicture pic;
        pic.widthMbs = 3; pic.heightMbs = 3;
        pic.mbs.resize(9); pic.motion.resize(9);
        SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 0;
        pic.slices.push_back(sr);
        for (unsigned a = 0; a < 9; ++a) {
            MbRecord &mb = pic.mbs[a];
            mb.kind = kMbIntra16x16;
            mb.intra16Mode = uint8_t(mode);
            mb.chromaMode = uint8_t((mode + 1u) & 3u);
            mb.qpY = 28; mb.qpCb = 15; mb.qpCr = 30;
            mb.neighbours = NeighboursOf(a % 3u, a / 3u, 3, true);
            mb.codedMask = 0x00FFFFFFu;
            mb.nonZeroLuma = 0x55AAu;
            mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
            for (unsigned i = 0; i < 384; ++i)
                pic.coeffs.push_back(int16_t(int(Pattern(a, i, mode + 40)) - 128));
        }
        check(VerifyAgainstRef(pic, nullptr, 0, nullptr, "intra16x16-db"), "intra16x16 + asymmetric chroma QP");
    }

    // 4. All 16 luma quarter-pel positions, chroma 1/8-pel, OOB extreme MVs, weighted (default/explicit/implicit),
    //    multi-partition B/P, transform_8x8, ASO, mid-row splits, and concealment.
    {
        Frame ref0 = MakeRefFrame(4, 3, 11);
        Frame ref1 = MakeRefFrame(4, 3, 53);
        const Frame *refs[2] = {&ref0, &ref1};

        // 4a. Sweep all 16 luma quarter-pel and chroma 1/8-pel positions (plus extreme OOB MVs).
        const int16_t extremeMvs[][2] = {
            {-32768, -32768}, {32767, 32767}, {-32768, 32767}, {32767, -32768},
            {-73, -61}, {301, 211}, {0, 0}, {1, 2}, {3, 3}, {2, 2}, {6, 5}, {7, 7}
        };
        for (unsigned pos = 0; pos < 16; ++pos) {
            const int xF = int(pos & 3u), yF = int(pos >> 2u);
            DecodedPicture pic;
            pic.widthMbs = 4; pic.heightMbs = 3;
            pic.mbs.resize(12); pic.motion.resize(12);
            SliceRecord sr{};
            sr.sliceType = 1; // B
            sr.disableDeblockingFilterIdc = 0;
            sr.weightMode = uint8_t(pos % 3u);
            sr.lumaLog2Wd = (pos & 1u) ? 6u : 0u;
            sr.chromaLog2Wd = (pos & 2u) ? 5u : 0u;
            for (unsigned l = 0; l < 2; ++l)
                for (unsigned r = 0; r < 32; ++r)
                    for (unsigned c = 0; c < 3; ++c) {
                        sr.weights[l][r][c][0] = int16_t((l == 0 ? 70 : 54) + int(c) * 3 - int(r));
                        sr.weights[l][r][c][1] = int16_t((l == 0 ? 5 : -4) + int(c));
                    }
            sr.implicitOffset = 1024u;
            pic.implicitWeights.assign(2048u, 11);
            for (unsigned r0 = 0; r0 < 32; ++r0)
                for (unsigned r1 = 0; r1 < 32; ++r1)
                    pic.implicitWeights[1024u + r0 * 32u + r1] = int16_t(-64 + int((r0 * 17u + r1 * 23u) % 193u));
            pic.slices.push_back(sr);

            for (unsigned a = 0; a < 12; ++a) {
                MbRecord &mb = pic.mbs[a];
                MbMotion &mo = pic.motion[a];
                FillDefaultMotion(mo);
                mb.kind = kMbInter;
                mb.flags = (a & 1u) ? kMbTransform8x8 : 0u;
                mb.qpY = uint8_t(22u + a);
                mb.qpCb = uint8_t(20u + a);
                mb.qpCr = uint8_t(26u + a);
                mb.neighbours = NeighboursOf(a % 4u, a / 4u, 4, true);

                if (a < 4) {
                    // Uniform L0 with exact fractional position or extreme OOB MV
                    const int16_t mx = (a == 3) ? extremeMvs[pos % 12u][0] : int16_t((int(a) * 4 - 4) + xF);
                    const int16_t my = (a == 3) ? extremeMvs[pos % 12u][1] : int16_t((int(a) * 4 - 4) + yF);
                    for (unsigned p = 0; p < 4; ++p) { mo.refIdx[0][p] = 0; mo.refSurface[0][p] = 0; }
                    for (unsigned blk = 0; blk < 16; ++blk) { mo.mv[0][blk][0] = mx; mo.mv[0][blk][1] = my; }
                } else if (a < 8) {
                    // Bi-predicted 16x8 / 8x16 / 8x8 / 4x4 sub-partitions
                    for (unsigned p = 0; p < 4; ++p) {
                        mo.refIdx[0][p] = int8_t((p + a) & 1u);
                        mo.refSurface[0][p] = uint8_t((p + a) & 1u);
                        mo.refIdx[1][p] = int8_t(((p + a + 1u) & 1u));
                        mo.refSurface[1][p] = uint8_t((p + a + 1u) & 1u);
                    }
                    for (unsigned blk = 0; blk < 16; ++blk) {
                        const int sub = (a == 7) ? int(blk) : int(blk >> 2);
                        mo.mv[0][blk][0] = int16_t(sub * 2 + xF - 3);
                        mo.mv[0][blk][1] = int16_t(-sub * 2 + yF + 1);
                        mo.mv[1][blk][0] = int16_t(-sub + xF + 5);
                        mo.mv[1][blk][1] = int16_t(sub * 3 + yF - 7);
                    }
                } else {
                    // Mixed uni-L0, uni-L1, bi-pred across quadrants
                    for (unsigned p = 0; p < 4; ++p) {
                        if (p != 1) { mo.refIdx[0][p] = 0; mo.refSurface[0][p] = 0; }
                        if (p != 0) { mo.refIdx[1][p] = 1; mo.refSurface[1][p] = 1; }
                    }
                    for (unsigned blk = 0; blk < 16; ++blk) {
                        mo.mv[0][blk][0] = int16_t(xF + int(blk) - 8);
                        mo.mv[0][blk][1] = int16_t(yF - int(blk) + 4);
                        mo.mv[1][blk][0] = int16_t(xF + 3);
                        mo.mv[1][blk][1] = int16_t(yF - 2);
                    }
                }

                if (a % 3u != 0) {
                    mb.codedMask = (mb.flags & kMbTransform8x8) ? 0x00FF00FFu : 0x00AA55AAu;
                    mb.nonZeroLuma = mb.codedMask & 0xFFFFu;
                    mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
                    const unsigned vals = PopCount32(mb.codedMask) * 16u;
                    for (unsigned i = 0; i < vals; ++i)
                        pic.coeffs.push_back(int16_t(int(Pattern(a, i, pos + 70)) - 128));
                }
            }
            check(VerifyAgainstRef(pic, refs, 2, &ref0, "inter-sweep"), "inter full sweep");
        }

        // 4b. Multi-slice, ASO (reverse row arrival), mid-row splits, mixed idc=0/1/2, and concealed MBs.
        {
            DecodedPicture pic;
            pic.widthMbs = 4; pic.heightMbs = 3;
            pic.mbs.resize(12); pic.motion.resize(12);
            SliceRecord s0{}; s0.sliceType = 0; s0.disableDeblockingFilterIdc = 0;
            SliceRecord s1{}; s1.sliceType = 0; s1.disableDeblockingFilterIdc = 1;
            SliceRecord s2{}; s2.sliceType = 0; s2.disableDeblockingFilterIdc = 2; s2.filterOffsetA = 6; s2.filterOffsetB = 4;
            pic.slices = {s0, s1, s2};
            for (unsigned a = 0; a < 12; ++a) {
                MbRecord &mb = pic.mbs[a];
                MbMotion &mo = pic.motion[a];
                FillDefaultMotion(mo);
                const unsigned mbx = a % 4u, mby = a / 4u;
                if (a == 2 || a == 5 || a == 11) {
                    mb.kind = kMbConcealed;
                    continue;
                }
                mb.slice = uint16_t(mby % 3u);
                mb.kind = (a % 4u == 0) ? kMbIntra4x4 : kMbInter;
                mb.qpY = 28; mb.qpCb = 28; mb.qpCr = 28;
                uint8_t nb = 0;
                if (mbx > 0) nb |= kIntraAvailA;
                if (mby > 0 && mb.slice == pic.mbs[a - 4].slice) nb |= kIntraAvailB;
                if (pic.slices[mb.slice].disableDeblockingFilterIdc != 1) {
                    nb |= kFilterInternalEdges;
                    if (mbx > 0 && (pic.slices[mb.slice].disableDeblockingFilterIdc == 0 ||
                                    mb.slice == pic.mbs[a - 1].slice)) nb |= kFilterLeftEdge;
                    if (mby > 0 && (pic.slices[mb.slice].disableDeblockingFilterIdc == 0 ||
                                    mb.slice == pic.mbs[a - 4].slice)) nb |= kFilterTopEdge;
                }
                mb.neighbours = nb;
                if (mb.kind == kMbInter) {
                    for (unsigned p = 0; p < 4; ++p) { mo.refIdx[0][p] = 0; mo.refSurface[0][p] = 0; }
                    for (unsigned blk = 0; blk < 16; ++blk) { mo.mv[0][blk][0] = 5; mo.mv[0][blk][1] = -3; }
                }
                mb.codedMask = 0x00FF000Fu;
                mb.nonZeroLuma = 0x000Fu;
                mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
                const unsigned vals = PopCount32(mb.codedMask) * 16u;
                for (unsigned i = 0; i < vals; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a, i, 91)) - 128));
            }
            check(VerifyAgainstRef(pic, refs, 2, &ref0, "multi-slice-conceal-ref", false, true),
                  "multi-slice + conceal ref + mid-row split");
            check(VerifyAgainstRef(pic, refs, 2, nullptr, "multi-slice-conceal-grey", false, true),
                  "multi-slice + conceal mid-grey");
            check(VerifyAgainstRef(pic, refs, 2, &ref0, "aso-reverse-rows", true, true),
                  "ASO reverse-row arrival + conceal");
        }
    }

    // 5. Negative controls (MUST detect 1-pixel flip, skipped deblocking, and swapped Cb/Cr).
    {
        DecodedPicture pic;
        pic.widthMbs = 2; pic.heightMbs = 2;
        pic.mbs.resize(4); pic.motion.resize(4);
        SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 0;
        pic.slices.push_back(sr);
        for (unsigned a = 0; a < 4; ++a) {
            MbRecord &mb = pic.mbs[a];
            mb.kind = kMbIntra4x4;
            mb.qpY = 36; mb.qpCb = 36; mb.qpCr = 36;
            mb.neighbours = NeighboursOf(a & 1u, a >> 1u, 2, true);
            mb.codedMask = 0x00FFFFFFu;
            mb.nonZeroLuma = 0xFFFFu;
            mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
            for (unsigned i = 0; i < 384; ++i)
                pic.coeffs.push_back(int16_t(int(Pattern(a, i, 123)) - 128));
        }
        Frame refOut, cpuOut;
        Reconstruct(pic, nullptr, 0, nullptr, refOut);
        ReconstructViaCpuRows(pic, nullptr, 0, nullptr, cpuOut);
        check(FramesEqual(refOut, cpuOut), "negative-control baseline matches");

        // Neg 1: flip 1 pixel in Y
        Frame flipped = cpuOut;
        flipped.y[17] ^= 1u;
        check(!FramesEqual(refOut, flipped), "negative control: 1-pixel Y flip detected");

        // Neg 2: skip deblocking
        DecodedPicture noDbPic = pic;
        noDbPic.slices[0].disableDeblockingFilterIdc = 1;
        for (auto &mb : noDbPic.mbs) mb.neighbours &= uint8_t(~(kFilterInternalEdges | kFilterLeftEdge | kFilterTopEdge));
        Frame noDbOut;
        ReconstructViaCpuRows(noDbPic, nullptr, 0, nullptr, noDbOut);
        check(!FramesEqual(refOut, noDbOut), "negative control: skipped deblock detected");

        // Neg 3: swap Cb and Cr
        Frame swapped = cpuOut;
        std::swap(swapped.cb, swapped.cr);
        check(!FramesEqual(refOut, swapped), "negative control: Cb/Cr swap detected");
    }

    return failures;
}

inline unsigned RowPipelineSelfTest() {
    using namespace cpu_gate_detail;
    unsigned failures = 0;
    auto check = [&](bool ok, const char *what) {
        if (!ok) {
            ++failures;
            std::fprintf(stderr, "pipe_gate FAIL: %s\n", what);
        }
    };

    auto runViaPipeline = [](cpu::RowPipeline &pipe, const DecodedPicture &pic,
                             const Frame *const *refs, unsigned refCount,
                             const Frame *conceal, Frame &out,
                             bool reverseRows, bool splitMidRow) -> bool {
        std::vector<std::unique_ptr<cpu::CpuPicture>> cpuRefs(refCount);
        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        const unsigned nRefs = refCount > cpu::kMaxSlots ? cpu::kMaxSlots : refCount;
        for (unsigned i = 0; i < nRefs; ++i) {
            if (!refs || !refs[i]) continue;
            cpuRefs[i] = std::make_unique<cpu::CpuPicture>();
            if (!cpuRefs[i]->ImportFromFrame(*refs[i])) return false;
            refPtrs[i] = cpuRefs[i].get();
        }
        std::unique_ptr<cpu::CpuPicture> cpuConceal;
        if (conceal) {
            cpuConceal = std::make_unique<cpu::CpuPicture>();
            if (!cpuConceal->ImportFromFrame(*conceal)) return false;
        }
        cpu::CpuPicture dst;
        if (!dst.Allocate(pic.widthMbs, pic.heightMbs)) return false;
        if (!pipe.BeginPicture(pic.widthMbs, pic.heightMbs, refPtrs, nRefs, cpuConceal.get(), dst)) return false;

        for (const SliceRecord &sr : pic.slices) {
            const int16_t *imp = nullptr;
            size_t impCount = 0;
            if (sr.weightMode == kWeightImplicit && sr.implicitOffset < pic.implicitWeights.size()) {
                imp = pic.implicitWeights.data() + sr.implicitOffset;
                impCount = pic.implicitWeights.size() - sr.implicitOffset;
                if (impCount > 1024u) impCount = 1024u;
            }
            pipe.OnSliceHeader(sr, imp, impCount);
        }

        auto emitSpan = [&](uint16_t mby, uint16_t startX, uint16_t endX) {
            uint16_t x = startX;
            while (x < endX) {
                while (x < endX && pic.mbs[size_t(mby) * pic.widthMbs + x].kind == kMbConcealed) ++x;
                if (x >= endX) break;
                uint16_t runStart = x;
                while (x < endX && pic.mbs[size_t(mby) * pic.widthMbs + x].kind != kMbConcealed &&
                       (x - runStart) < kMaxRowPacketMbs) ++x;
                MbRowPacket &pkt = pipe.AcquireRow(mby, pic.widthMbs, runStart);
                for (uint16_t cx = runStart; cx < x; ++cx) {
                    const uint32_t addr = uint32_t(mby) * pic.widthMbs + cx;
                    const MbRecord &src = pic.mbs[addr];
                    const MbMotion &mot = pic.motion[addr];
                    MbCompact &dstMb = pkt.mbs[cx - runStart];
                    memset(&dstMb, 0, sizeof(dstMb));
                    dstMb.kind = src.kind;
                    dstMb.flags = src.flags & kMbCompactTransform8x8;
                    dstMb.intra16Mode = src.intra16Mode;
                    dstMb.chromaMode = src.chromaMode;
                    dstMb.cbp = src.cbp;
                    dstMb.qpY = src.qpY;
                    dstMb.qpCb = src.qpCb;
                    dstMb.qpCr = src.qpCr;
                    dstMb.slice = src.slice;
                    dstMb.neighbours = src.neighbours;
                    dstMb.codedMask = src.codedMask;
                    dstMb.nonZeroLuma = src.nonZeroLuma;
                    if (src.kind == kMbIntra4x4 || src.kind == kMbIntra8x8) {
                        dstMb.intraModes[0] = src.intraModes[0];
                        dstMb.intraModes[1] = src.intraModes[1];
                    } else if (src.kind == kMbInter) {
                        if (IsUniformL0Motion(mot)) {
                            dstMb.flags |= kMbFlagUniformL0;
                            dstMb.inter.mvx = mot.mv[0][0][0];
                            dstMb.inter.mvy = mot.mv[0][0][1];
                            dstMb.inter.refSurface = mot.refSurface[0][0];
                            dstMb.inter.refIdx = mot.refIdx[0][0];
                        } else {
                            dstMb.flags |= kMbFlagFullMotion;
                            dstMb.inter.motionIdx = static_cast<uint16_t>(pkt.fullMotion.size());
                            pkt.fullMotion.push_back(mot);
                        }
                    }
                    if (src.kind == kMbIntraPcm) {
                        dstMb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                        pkt.pcm.insert(pkt.pcm.end(), pic.pcm.begin() + src.coeffOffset,
                                       pic.pcm.begin() + src.coeffOffset + 384u);
                    } else if (src.codedMask) {
                        dstMb.coeffOffset = static_cast<uint32_t>(pkt.coeffs.size());
                        const unsigned vals = PopCount32(src.codedMask) * 16u;
                        pkt.coeffs.insert(pkt.coeffs.end(), pic.coeffs.begin() + src.coeffOffset,
                                          pic.coeffs.begin() + src.coeffOffset + vals);
                    }
                }
                pkt.mbEnd = x;
                pipe.CommitRow(pkt);
            }
        };

        for (unsigned idx = 0; idx < pic.heightMbs; ++idx) {
            const uint16_t mby = reverseRows ? uint16_t(pic.heightMbs - 1u - idx) : uint16_t(idx);
            if (splitMidRow && pic.widthMbs >= 2) {
                const uint16_t mid = uint16_t(pic.widthMbs / 2u);
                emitSpan(mby, 0, mid);
                emitSpan(mby, mid, pic.widthMbs);
            } else {
                emitSpan(mby, 0, pic.widthMbs);
            }
        }
        if (!pipe.EndPicture()) return false;
        dst.ExportToFrame(out);
        return true;
    };

    // 1. Multi-row (> kRingSlots = 8) + > 64 slices + implicit weight overflow chunks under 2-thread SPSC ring.
    {
        Frame ref0 = MakeRefFrame(4, 20, 17);
        Frame ref1 = MakeRefFrame(4, 20, 61);
        const Frame *refs[2] = {&ref0, &ref1};

        DecodedPicture pic;
        pic.widthMbs = 4;
        pic.heightMbs = 20; // 80 MBs -> 80 slices (> kSliceChunkSize=64) and 20 rows (> kRingSlots=8)
        pic.mbs.resize(80);
        pic.motion.resize(80);
        for (unsigned s = 0; s < 80; ++s) {
            SliceRecord sr{};
            sr.sliceType = 1; // B
            sr.disableDeblockingFilterIdc = uint8_t(s % 3u == 0 ? 0 : (s % 3u == 1 ? 2 : 0));
            sr.filterOffsetA = int8_t((int(s % 5u) - 2) * 2);
            sr.filterOffsetB = int8_t((int(s % 3u) - 1) * 2);
            sr.weightMode = (s % 4u == 0) ? kWeightImplicit : kWeightDefault;
            if (sr.weightMode == kWeightImplicit) {
                sr.implicitOffset = static_cast<uint32_t>(pic.implicitWeights.size());
                for (unsigned i = 0; i < 1024u; ++i)
                    pic.implicitWeights.push_back(int16_t(-32 + int((s * 13u + i * 7u) % 129u)));
            }
            pic.slices.push_back(sr);
        }
        for (unsigned a = 0; a < 80; ++a) {
            MbRecord &mb = pic.mbs[a];
            MbMotion &mo = pic.motion[a];
            FillDefaultMotion(mo);
            const unsigned mbx = a % 4u, mby = a / 4u;
            mb.slice = uint16_t(a);
            if (a == 7 || a == 43 || a == 79) {
                mb.kind = kMbConcealed;
                continue;
            }
            mb.kind = (a % 7u == 0) ? kMbIntraPcm : ((a % 5u == 0) ? kMbIntra4x4 : kMbInter);
            mb.qpY = (mb.kind == kMbIntraPcm) ? 0u : uint8_t(20u + (a % 20u));
            mb.qpCb = mb.qpY;
            mb.qpCr = mb.qpY;
            mb.neighbours = NeighboursOf(mbx, mby, 4, pic.slices[a].disableDeblockingFilterIdc != 1);
            if (mb.kind == kMbIntraPcm) {
                mb.coeffOffset = static_cast<uint32_t>(pic.pcm.size());
                for (unsigned i = 0; i < 384u; ++i) pic.pcm.push_back(Pattern(a, i, 29));
            } else {
                if (mb.kind == kMbInter) {
                    const bool bi = (a % 3u == 0);
                    for (unsigned p = 0; p < 4; ++p) {
                        mo.refIdx[0][p] = 0; mo.refSurface[0][p] = 0;
                        if (bi) { mo.refIdx[1][p] = 1; mo.refSurface[1][p] = 1; }
                    }
                    for (unsigned blk = 0; blk < 16; ++blk) {
                        mo.mv[0][blk][0] = int16_t(int(a % 11u) - 5);
                        mo.mv[0][blk][1] = int16_t(int(a % 7u) - 3);
                        if (bi) {
                            mo.mv[1][blk][0] = int16_t(3 - int(a % 9u));
                            mo.mv[1][blk][1] = int16_t(2 - int(a % 5u));
                        }
                    }
                }
                mb.codedMask = 0x00FF000Fu;
                mb.nonZeroLuma = 0x000Fu;
                mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
                for (unsigned i = 0; i < 192u; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a, i, 41)) - 128));
            }
        }

        Frame refOut, pipeRaster, pipeAso;
        Reconstruct(pic, refs, 2, &ref0, refOut);
        cpu::RowPipeline pipe;
        check(runViaPipeline(pipe, pic, refs, 2, &ref0, pipeRaster, false, true), "pipeline 80-slice raster");
        check(pipe.HasWorker(), "pipeline spawned persistent worker thread");
        check(FramesEqual(refOut, pipeRaster), "pipeline 80-slice raster matches reference");
        check(runViaPipeline(pipe, pic, refs, 2, &ref0, pipeAso, true, true), "pipeline 80-slice ASO");
        check(FramesEqual(refOut, pipeAso), "pipeline 80-slice ASO matches reference");
    }

    // 2. Abort / rollback contract: staging-only writes leave committed DPB slots untouched.
    {
        cpu::CpuPictureStore store;
        check(store.Configure(4, 12), "rollback store configure");
        cpu::CpuPicture *slot0 = store.AcquireSlot(0);
        slot0->FillMidGrey();
        const uint8_t origY = slot0->Y()[0];
        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);

        cpu::RowPipeline pipe;
        cpu::CpuPicture *stg = store.Staging();
        check(pipe.BeginPicture(4, 12, refPtrs, cpu::kMaxSlots, nullptr, *stg), "abort begin");
        SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 0;
        pipe.OnSliceHeader(sr, nullptr, 0);
        for (uint16_t y = 0; y < 6; ++y) {
            MbRowPacket &pkt = pipe.AcquireRow(y, 4, 0);
            for (uint16_t x = 0; x < 4; ++x) {
                MbCompact &mb = pkt.mbs[x];
                memset(&mb, 0, sizeof(mb));
                mb.kind = kMbIntraPcm;
                mb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                pkt.pcm.insert(pkt.pcm.end(), 384u, uint8_t(77));
            }
            pkt.mbEnd = 4;
            pipe.CommitRow(pkt);
        }
        pipe.AbortPicture();
        // Committed slot 0 must remain completely untouched.
        check(store.Slot(0)->Y()[0] == origY && store.Slot(0)->Y()[0] == 128, "slot 0 untouched after AbortPicture");

        // Subsequent normal picture on the same persistent worker succeeds cleanly.
        check(pipe.BeginPicture(4, 12, refPtrs, cpu::kMaxSlots, nullptr, *stg), "post-abort begin");
        pipe.OnSliceHeader(sr, nullptr, 0);
        for (uint16_t y = 0; y < 12; ++y) {
            MbRowPacket &pkt = pipe.AcquireRow(y, 4, 0);
            for (uint16_t x = 0; x < 4; ++x) {
                MbCompact &mb = pkt.mbs[x];
                memset(&mb, 0, sizeof(mb));
                mb.kind = kMbIntraPcm;
                mb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                pkt.pcm.insert(pkt.pcm.end(), 384u, uint8_t(201));
            }
            pkt.mbEnd = 4;
            pipe.CommitRow(pkt);
        }
        check(pipe.EndPicture(), "post-abort EndPicture succeeds");
        check(stg->Y()[0] == 201 && stg->Y()[ptrdiff_t(12 * 16 - 1) * stg->StrideY() + 63] == 201,
              "post-abort decode produces expected pixels");
        check(store.Slot(0)->Y()[0] == 128, "slot 0 still untouched before CommitStagingToSlot");
    }

    // 3. Repeated create-decode-cancel-destroy stress (200 cycles, 0 races, 0 hangs, 0 leaks).
    {
        cpu::CpuPicture dst;
        check(dst.Allocate(2, 10), "stress dst allocate");
        SliceRecord sr{}; sr.sliceType = 2; sr.disableDeblockingFilterIdc = 1;
        for (unsigned cycle = 0; cycle < 200; ++cycle) {
            cpu::RowPipeline pipe;
            const cpu::CpuPicture *none[1] = {nullptr};
            if (!pipe.BeginPicture(2, 10, none, 0, nullptr, dst)) {
                check(false, "stress BeginPicture");
                break;
            }
            pipe.OnSliceHeader(sr, nullptr, 0);
            const uint16_t rowsToEmit = uint16_t(cycle % 11u);
            for (uint16_t y = 0; y < rowsToEmit; ++y) {
                MbRowPacket &pkt = pipe.AcquireRow(y, 2, 0);
                for (uint16_t x = 0; x < 2; ++x) {
                    MbCompact &mb = pkt.mbs[x];
                    memset(&mb, 0, sizeof(mb));
                    mb.kind = kMbIntraPcm;
                    mb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                    pkt.pcm.insert(pkt.pcm.end(), 384u, uint8_t((cycle + y) & 0xFFu));
                }
                pkt.mbEnd = 2;
                pipe.CommitRow(pkt);
            }
            const unsigned action = cycle % 3u;
            if (action == 0) check(pipe.EndPicture(), "stress EndPicture");
            else if (action == 1) pipe.AbortPicture();
            // action == 2: let ~RowPipeline() abort & join an active worker directly!
        }
    }

    // 4. Worker exception resilience (std::bad_alloc): no process termination, no hang when ring is full
    //    or on EndPicture, failure propagated via EndPicture() == false, DPB slot untouched, and the
    //    subsequent picture decodes cleanly and bit-identically.
    {
        Frame ref0 = MakeRefFrame(4, 20, 73);
        const Frame *refs[1] = {&ref0};
        DecodedPicture pic;
        pic.widthMbs = 4;
        pic.heightMbs = 20; // 20 rows > kRingSlots (8) so ring saturation is exercised cleanly
        pic.mbs.resize(80);
        pic.motion.resize(80);
        SliceRecord sr{};
        sr.sliceType = 2; // I
        sr.disableDeblockingFilterIdc = 0;
        pic.slices.push_back(sr);
        for (unsigned a = 0; a < 80; ++a) {
            MbRecord &mb = pic.mbs[a];
            mb.kind = (a % 5u == 0) ? kMbIntraPcm : kMbIntra4x4;
            mb.qpY = (mb.kind == kMbIntraPcm) ? 0u : uint8_t(22u + (a % 12u));
            mb.qpCb = mb.qpY;
            mb.qpCr = mb.qpY;
            mb.neighbours = NeighboursOf(a % 4u, a / 4u, 4, true);
            if (mb.kind == kMbIntraPcm) {
                mb.coeffOffset = static_cast<uint32_t>(pic.pcm.size());
                for (unsigned i = 0; i < 384u; ++i) pic.pcm.push_back(Pattern(a, i, 91));
            } else {
                mb.codedMask = 0x00FF000Fu;
                mb.nonZeroLuma = 0x000Fu;
                mb.coeffOffset = static_cast<uint32_t>(pic.coeffs.size());
                for (unsigned i = 0; i < 192u; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a, i, 107)) - 128));
            }
        }
        Frame refOut;
        Reconstruct(pic, refs, 1, &ref0, refOut);

        cpu::CpuPictureStore store;
        check(store.Configure(4, 20), "bad_alloc store configure");
        cpu::CpuPicture *slot0 = store.AcquireSlot(0);
        slot0->FillMidGrey();
        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);
        cpu::CpuPicture *stg = store.Staging();

        cpu::RowPipeline pipe;

        auto emitRows = [&](bool reverseRows, std::atomic<uint32_t> *submittedCounter) -> bool {
            if (!pipe.BeginPicture(4, 20, refPtrs, cpu::kMaxSlots, nullptr, *stg)) return false;
            pipe.OnSliceHeader(sr, nullptr, 0);
            for (unsigned idx = 0; idx < 20u; ++idx) {
                const uint16_t mby = reverseRows ? uint16_t(19u - idx) : uint16_t(idx);
                MbRowPacket &pkt = pipe.AcquireRow(mby, 4, 0);
                for (uint16_t x = 0; x < 4; ++x) {
                    const uint32_t addr = uint32_t(mby) * 4u + x;
                    const MbRecord &src = pic.mbs[addr];
                    MbCompact &dstMb = pkt.mbs[x];
                    memset(&dstMb, 0, sizeof(dstMb));
                    dstMb.kind = src.kind;
                    dstMb.qpY = src.qpY;
                    dstMb.qpCb = src.qpCb;
                    dstMb.qpCr = src.qpCr;
                    dstMb.slice = src.slice;
                    dstMb.neighbours = src.neighbours;
                    dstMb.codedMask = src.codedMask;
                    dstMb.nonZeroLuma = src.nonZeroLuma;
                    if (src.kind == kMbIntraPcm) {
                        dstMb.coeffOffset = static_cast<uint32_t>(pkt.pcm.size());
                        pkt.pcm.insert(pkt.pcm.end(), pic.pcm.begin() + src.coeffOffset,
                                       pic.pcm.begin() + src.coeffOffset + 384u);
                    } else if (src.codedMask) {
                        dstMb.coeffOffset = static_cast<uint32_t>(pkt.coeffs.size());
                        const unsigned vals = PopCount32(src.codedMask) * 16u;
                        pkt.coeffs.insert(pkt.coeffs.end(), pic.coeffs.begin() + src.coeffOffset,
                                          pic.coeffs.begin() + src.coeffOffset + vals);
                    }
                }
                pkt.mbEnd = 4;
                pipe.CommitRow(pkt);
                if (submittedCounter) submittedCounter->fetch_add(1u, std::memory_order_release);
            }
            return pipe.EndPicture();
        };

        auto checkNextPictureRecovers = [&](const char *label) {
            pipe.SetFaultHook(nullptr, nullptr);
            const bool nextOk = emitRows(false, nullptr);
            Frame nextOut;
            stg->ExportToFrame(nextOut);
            check(nextOk && FramesEqual(refOut, nextOut) && store.Slot(0)->Y()[0] == 128, label);
        };

        // 4a. std::bad_alloc on the first packet (StashPacket).
        {
            struct FirstPktCtx {
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](cpu::RowReconstructor::FaultSite site, void *raw) {
                if (site != cpu::RowReconstructor::FaultSite::stashPacket) return;
                auto *c = static_cast<FirstPktCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    throw std::bad_alloc();
                }
            };
            pipe.SetFaultHook(hook, &ctx);
            const bool ok = emitRows(true, nullptr);
            check(!ok && pipe.HasWorker() && ctx.hits.load() == 1u && store.Slot(0)->Y()[0] == 128,
                  "bad_alloc on first packet fails cleanly without hang");
            checkNextPictureRecovers("next picture after first-packet bad_alloc decodes bit-identically");
        }

        // 4b. std::bad_alloc when the ring is full (producer blocked inside AcquireRow waiting on m_tail).
        {
            struct FullRingCtx {
                std::atomic<uint32_t> submitted{0};
                std::atomic<bool> sawRingFull{false};
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](cpu::RowReconstructor::FaultSite site, void *raw) {
                if (site != cpu::RowReconstructor::FaultSite::stashPacket) return;
                auto *c = static_cast<FullRingCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                    while (c->submitted.load(std::memory_order_acquire) < cpu::RowPipeline::kRingSlots &&
                           std::chrono::steady_clock::now() < deadline) {
                        std::this_thread::yield();
                    }
                    if (c->submitted.load(std::memory_order_acquire) >= cpu::RowPipeline::kRingSlots) {
                        c->sawRingFull.store(true, std::memory_order_release);
                        // Give the producer time to block in AcquireRow's WaitOnU32(m_tail, 0).
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    throw std::bad_alloc();
                }
            };
            pipe.SetFaultHook(hook, &ctx);
            const bool ok = emitRows(true, &ctx.submitted);
            check(!ok && ctx.sawRingFull.load(std::memory_order_acquire) && ctx.hits.load() == 1u &&
                      store.Slot(0)->Y()[0] == 128,
                  "bad_alloc with full ring wakes AcquireRow and fails cleanly");
            checkNextPictureRecovers("next picture after full-ring bad_alloc decodes bit-identically");
        }

        // 4c. std::bad_alloc during EndPicture (producer waiting on m_workerDoneSeq).
        {
            struct EndPicCtx {
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](cpu::RowReconstructor::FaultSite site, void *raw) {
                if (site != cpu::RowReconstructor::FaultSite::endPicture) return;
                auto *c = static_cast<EndPicCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    throw std::bad_alloc();
                }
            };
            pipe.SetFaultHook(hook, &ctx);
            const bool ok = emitRows(false, nullptr);
            check(!ok && ctx.hits.load() == 1u && store.Slot(0)->Y()[0] == 128,
                  "bad_alloc during EndPicture publishes completion and fails cleanly");
            checkNextPictureRecovers("next picture after EndPicture bad_alloc decodes bit-identically");
        }

        // 4d. Exception escaping WorkerLoop into WorkerThreadEntry outer catch(...) on a short
        // picture (<= kRingSlots rows): marks worker dead, reaps handle, fails current picture,
        // and decodes the immediately following picture bit-identically via synchronous fallback.
        {
            struct OuterShortCtx {
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](void *raw) {
                auto *c = static_cast<OuterShortCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    throw std::bad_alloc();
                }
            };
            pipe.SetWorkerLoopFaultHook(hook, &ctx);
            bool ok = false;
            if (pipe.BeginPicture(4, 20, refPtrs, cpu::kMaxSlots, nullptr, *stg)) {
                pipe.OnSliceHeader(sr, nullptr, 0);
                MbRowPacket &pkt = pipe.AcquireRow(0, 4, 0);
                pkt.mbEnd = 4;
                pipe.CommitRow(pkt);
                ok = pipe.EndPicture();
            }
            pipe.SetWorkerLoopFaultHook(nullptr, nullptr);
            check(!ok && !pipe.HasWorker() && ctx.hits.load() == 1u && store.Slot(0)->Y()[0] == 128,
                  "outer catch(...) on short picture reaps dead worker and fails cleanly");
            checkNextPictureRecovers("next picture after outer catch(...) falls back synchronously bit-identically");
            check(!pipe.HasWorker(), "dead worker does not respawn automatically on subsequent pictures");
        }

        // 4e. Explicit Shutdown() after dead worker allows spawning a fresh worker, then outer
        // catch(...) escape while producer is blocked in AcquireRow on a saturated ring wakes
        // AcquireRow, fails EndPicture, and recovers synchronously on the next picture.
        {
            pipe.Shutdown();
            checkNextPictureRecovers("Shutdown() after dead worker allows clean worker restart");
            check(pipe.HasWorker(), "worker restarted cleanly after explicit Shutdown()");

            struct OuterFullRingCtx {
                std::atomic<uint32_t> submitted{0};
                std::atomic<bool> sawRingFull{false};
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](void *raw) {
                auto *c = static_cast<OuterFullRingCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                    while (c->submitted.load(std::memory_order_acquire) < cpu::RowPipeline::kRingSlots &&
                           std::chrono::steady_clock::now() < deadline) {
                        std::this_thread::yield();
                    }
                    if (c->submitted.load(std::memory_order_acquire) >= cpu::RowPipeline::kRingSlots) {
                        c->sawRingFull.store(true, std::memory_order_release);
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    throw std::bad_alloc();
                }
            };
            pipe.SetWorkerLoopFaultHook(hook, &ctx);
            const bool ok = emitRows(false, &ctx.submitted);
            pipe.SetWorkerLoopFaultHook(nullptr, nullptr);
            check(!ok && !pipe.HasWorker() && ctx.sawRingFull.load(std::memory_order_acquire) &&
                      ctx.hits.load() == 1u && store.Slot(0)->Y()[0] == 128,
                  "outer catch(...) with full ring wakes AcquireRow and fails cleanly");
            checkNextPictureRecovers("next picture after full-ring outer catch(...) decodes bit-identically");
        }

        // 4f. Outer catch(...) escape while producer calls AbortPicture() returns without hang
        // and recovers synchronously on the next picture.
        {
            pipe.Shutdown();
            checkNextPictureRecovers("fresh worker before outer catch(...) AbortPicture test");
            check(pipe.HasWorker(), "fresh worker active before AbortPicture outer catch(...)");

            struct OuterAbortCtx {
                std::atomic<uint32_t> hits{0};
            } ctx;
            auto hook = [](void *raw) {
                auto *c = static_cast<OuterAbortCtx *>(raw);
                if (c->hits.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    throw std::bad_alloc();
                }
            };
            pipe.SetWorkerLoopFaultHook(hook, &ctx);
            const bool began = pipe.BeginPicture(4, 20, refPtrs, cpu::kMaxSlots, nullptr, *stg);
            if (began) {
                pipe.OnSliceHeader(sr, nullptr, 0);
                pipe.AbortPicture();
            }
            pipe.SetWorkerLoopFaultHook(nullptr, nullptr);
            check(began && !pipe.HasWorker() && ctx.hits.load() == 1u && store.Slot(0)->Y()[0] == 128,
                  "outer catch(...) with AbortPicture returns cleanly and reaps dead worker");
            checkNextPictureRecovers("next picture after AbortPicture outer catch(...) decodes bit-identically");
        }
    }

    return failures;
}

} // namespace bc250::h264dec::tests
