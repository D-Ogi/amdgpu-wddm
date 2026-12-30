/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Deterministic SplitMix64 corrupt-stream fuzz test for the H.264 compute decoder.
// Exercises malformed/truncated/duplicated/random bitstreams through both StreamDecoder and
// PictureDecoder + gpu::PlanPicture under ASan + UBSan-trap, verifying strict bounds invariants.
#pragma once
#include "../cpu/cpu_store.h"
#include "../cpu/row_pipeline.h"
#include "../cpu/row_reconstructor.h"
#include "../gpu/passes.h"
#include "../reference/reconstruct.h"
#include "../syntax/bitreader.h"
#include "../syntax/picture_decoder.h"
#include "decoder_bounds.h"
#include "host_model.h"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace bc250::h264dec::tests {

namespace fuzz_detail {

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) : state(seed) {}
    uint64_t Next() {
        uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t NextU32(uint32_t bound) { return bound ? static_cast<uint32_t>(Next() % bound) : 0u; }
    uint8_t NextByte() { return static_cast<uint8_t>(Next() & 0xFFu); }
};

inline std::vector<std::vector<uint8_t>> BuildSeedCorpus() {
    std::vector<std::vector<uint8_t>> corpus;
    // 1. Minimal Baseline 1x1 I-slice stream.
    corpus.push_back(detail::MakeMinimalStream(1, 1, {0, 0, 0, 0}));
    // 2. Baseline 2x2 stream with cropping.
    corpus.push_back(detail::MakeMinimalStream(2, 2, {1, 1, 1, 1}));
    // 3. CABAC 2x1 stream (PPS entropy_coding_mode_flag = 1) + I-slice.
    {
        std::vector<uint8_t> s;
        detail::BitWriter sps;
        sps.Bits(77, 8); sps.Bits(0, 8); sps.Bits(30, 8);
        sps.Ue(0); sps.Ue(0); sps.Ue(0); sps.Ue(0); sps.Ue(2); sps.Bit(0);
        sps.Ue(1); sps.Ue(0); sps.Bit(1); sps.Bit(1); sps.Bit(0); sps.Bit(0);
        sps.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x67, sps.bytes);

        detail::BitWriter pps;
        pps.Ue(0); pps.Ue(0); pps.Bit(1); pps.Bit(0); pps.Ue(0);
        pps.Ue(1); pps.Ue(1); pps.Bit(1); pps.Bits(2, 2);
        pps.Se(0); pps.Se(0); pps.Se(0); pps.Bit(1); pps.Bit(0); pps.Bit(0);
        pps.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x68, pps.bytes);

        detail::BitWriter sl;
        sl.Ue(0); sl.Ue(2); sl.Ue(0); sl.Bits(0, 4); sl.Ue(0); sl.Bits(0, 4);
        sl.Bit(0); sl.Bit(0); sl.Se(0); sl.Ue(0); sl.Se(0); sl.Se(0);
        while (sl.bitCount & 7u) sl.Bit(1); // cabac_alignment_one_bit
        sl.Bits(0x3Fu, 8); sl.Bits(0x80u, 8); sl.Bits(0x00u, 8);
        sl.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x65, sl.bytes);
        corpus.push_back(std::move(s));
    }
    // 4. High profile 100 CAVLC stream with P-slice + B-slice (weighted/direct).
    {
        std::vector<uint8_t> s;
        detail::BitWriter sps;
        sps.Bits(100, 8); sps.Bits(0, 8); sps.Bits(31, 8);
        sps.Ue(0); sps.Ue(1); sps.Ue(0); sps.Ue(0); sps.Bit(0); sps.Bit(0);
        sps.Ue(0); sps.Ue(0); sps.Ue(0); sps.Ue(4); sps.Bit(0);
        sps.Ue(1); sps.Ue(1); sps.Bit(1); sps.Bit(1); sps.Bit(0); sps.Bit(0);
        sps.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x67, sps.bytes);

        detail::BitWriter pps;
        pps.Ue(0); pps.Ue(0); pps.Bit(0); pps.Bit(0); pps.Ue(0);
        pps.Ue(2); pps.Ue(2); pps.Bit(1); pps.Bits(2, 2);
        pps.Se(0); pps.Se(0); pps.Se(0); pps.Bit(1); pps.Bit(0); pps.Bit(0);
        pps.Bit(1); pps.Bit(0); pps.Se(0); // transform_8x8_mode_flag = 1
        pps.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x68, pps.bytes);

        // IDR I-slice
        detail::BitWriter sl0;
        sl0.Ue(0); sl0.Ue(2); sl0.Ue(0); sl0.Bits(0, 4); sl0.Ue(0); sl0.Bits(0, 4);
        sl0.Bit(0); sl0.Bit(0); sl0.Se(0); sl0.Ue(0); sl0.Se(0); sl0.Se(0);
        for (int i = 0; i < 4; ++i) { sl0.Ue(3); sl0.Ue(0); sl0.Se(0); sl0.Bit(1); }
        sl0.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x65, sl0.bytes);

        // P-slice (weighted_pred = 1)
        detail::BitWriter sl1;
        sl1.Ue(0); sl1.Ue(0); sl1.Ue(0); sl1.Bits(1, 4); sl1.Bits(2, 4);
        sl1.Bit(0); sl1.Bit(0); // no override, no mod
        sl1.Ue(5); sl1.Ue(5);   // luma/chroma weight denom
        for (int i = 0; i < 3; ++i) { sl1.Bit(0); sl1.Bit(0); }
        sl1.Bit(0); sl1.Se(0); sl1.Ue(0); sl1.Se(0); sl1.Se(0);
        sl1.Ue(4); // mb_skip_run = 4
        sl1.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x41, sl1.bytes);

        // B-slice (implicit weights, direct spatial)
        detail::BitWriter sl2;
        sl2.Ue(0); sl2.Ue(1); sl2.Ue(0); sl2.Bits(2, 4); sl2.Bits(1, 4);
        sl2.Bit(1); sl2.Bit(0); sl2.Bit(0); sl2.Bit(0);
        sl2.Se(0); sl2.Ue(0); sl2.Se(0); sl2.Se(0);
        sl2.Ue(4); // mb_skip_run = 4
        sl2.FinishRbsp();
        detail::AppendAnnexBNal(s, 0x01, sl2.bytes);
        corpus.push_back(std::move(s));
    }
    return corpus;
}

inline bool CheckDecodedPictureInvariants(const DecodedPicture &pic, const char *&why) {
    const uint32_t mbCount = uint32_t(pic.widthMbs) * pic.heightMbs;
    if (pic.mbs.empty()) return true;
    if (mbCount == 0 || mbCount > 36864u) { why = "mbCount out of range"; return false; }
    if (pic.mbs.size() != mbCount || pic.motion.size() != mbCount) { why = "mbs/motion size mismatch"; return false; }
    if (pic.slices.size() > mbCount || pic.slices.size() >= 65536u) { why = "slice count exceeded mbCount"; return false; }
    if (pic.coeffs.size() > size_t(mbCount) * 384u) { why = "coeffs size exceeded 384*mbCount"; return false; }
    if (pic.pcm.size() > size_t(mbCount) * 384u) { why = "pcm size exceeded 384*mbCount"; return false; }
    for (const MbRecord &mb : pic.mbs) {
        if (mb.kind != kMbConcealed && mb.slice >= pic.slices.size()) {
            why = "non-concealed mb.slice out of range";
            return false;
        }
    }
    const gpu::PicturePlan plan = gpu::PlanPicture(pic);
    if (!plan.valid) { why = "PlanPicture rejected valid DecodedPicture"; return false; }
    if (plan.upload.bytes > gpu::kMaxUploadBytes || (plan.upload.bytes % 16u) != 0) {
        why = "upload bytes exceeded ceiling or unaligned";
        return false;
    }
    const uint32_t offs[] = {plan.upload.mbs, plan.upload.motion, plan.upload.coeffs,
                             plan.upload.pcm, plan.upload.slices, plan.upload.implicitWeights};
    for (unsigned i = 0; i < 6; ++i) {
        if ((offs[i] % 16u) != 0 || offs[i] > plan.upload.bytes) {
            why = "upload offset unaligned or past end";
            return false;
        }
        if (i > 0 && offs[i] < offs[i - 1]) {
            why = "upload offsets not monotonic";
            return false;
        }
    }
    return true;
}

inline std::vector<uint8_t> Mutate(SplitMix64 &rng, const std::vector<std::vector<uint8_t>> &corpus, unsigned mode) {
    const auto &base = corpus[rng.NextU32(static_cast<uint32_t>(corpus.size()))];
    std::vector<uint8_t> out = base;
    switch (mode) {
    case 0: {
        // Mode 0: single/multi-bit flips inside the bitstream.
        const unsigned flips = 1u + rng.NextU32(12u);
        for (unsigned f = 0; f < flips && !out.empty(); ++f) {
            const size_t pos = rng.NextU32(static_cast<uint32_t>(out.size()));
            out[pos] ^= uint8_t(1u << (rng.NextU32(8u)));
        }
        break;
    }
    case 1: {
        // Mode 1: random truncation at arbitrary byte offset.
        const size_t cut = rng.NextU32(static_cast<uint32_t>(out.size() + 1u));
        out.resize(cut);
        break;
    }
    case 2: {
        // Mode 2: duplicate/repeat slice NALs (stresses overlapping MBs and slice cap).
        const auto spans = SplitAnnexB(base.data(), base.size());
        if (!spans.empty()) {
            const auto &last = spans.back();
            const unsigned reps = 2u + rng.NextU32(20u);
            for (unsigned r = 0; r < reps; ++r) {
                out.push_back(0); out.push_back(0); out.push_back(1);
                out.insert(out.end(), base.data() + last.offset, base.data() + last.offset + last.size);
            }
        }
        break;
    }
    case 3: {
        // Mode 3: inject extreme Golomb / I_PCM / weight / ref_idx bit patterns.
        static const uint8_t kPatterns[][8] = {
            {0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00}, // 32-zero prefix
            {0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01}, // 31-zero prefix (0x80000000)
            {0x00, 0x00, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF}, // max ue/se
            {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, // all ones
            {0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x01, 0x80}, // emulation prevention burst
        };
        const auto &pat = kPatterns[rng.NextU32(5u)];
        if (out.size() > 8) {
            const size_t pos = rng.NextU32(static_cast<uint32_t>(out.size() - 8u));
            const unsigned len = 2u + rng.NextU32(7u);
            for (unsigned i = 0; i < len; ++i) out[pos + i] = pat[i];
        }
        break;
    }
    default: {
        // Mode 4: pure random Annex B NAL stream.
        out.clear();
        const unsigned nals = 1u + rng.NextU32(6u);
        static const uint8_t kHeaders[] = {0x67, 0x68, 0x65, 0x41, 0x01, 0x06, 0x09, 0x7F, 0x80};
        for (unsigned n = 0; n < nals; ++n) {
            out.push_back(0); out.push_back(0);
            if (rng.NextU32(2u)) out.push_back(0);
            out.push_back(1);
            out.push_back(kHeaders[rng.NextU32(9u)]);
            const unsigned len = rng.NextU32(96u);
            for (unsigned i = 0; i < len; ++i) out.push_back(rng.NextByte());
        }
        break;
    }
    }
    return out;
}

} // namespace fuzz_detail

inline unsigned FuzzCorrupt(uint64_t seed, unsigned iters) {
    std::printf("fuzz: seed=0x%016llx iters=%u\n", static_cast<unsigned long long>(seed), iters);
    std::fflush(stdout);
    const auto t0 = std::chrono::steady_clock::now();
    fuzz_detail::SplitMix64 rng(seed);
    const auto corpus = fuzz_detail::BuildSeedCorpus();
    PictureDecoder directDec;
    DecodedPicture directPic;
    cpu::CpuPictureStore fuzzStore;
    cpu::RowReconstructor fuzzRecon;
    cpu::RowPipeline fuzzPipe;
    unsigned failures = 0;

    for (unsigned iter = 0; iter < iters; ++iter) {
        const unsigned mode = iter % 5u;
        const std::vector<uint8_t> bytes = fuzz_detail::Mutate(rng, corpus, mode);

        // Path 1: StreamDecoder with PictureWatcher invariant verification.
        {
            host::StreamDecoder sd;
            const char *badWhy = nullptr;
            sd.SetPictureWatcher([&](const DecodedPicture &pic, const host::PictureSurfaces &, const Frame &) {
                const char *w = nullptr;
                if (!badWhy && !fuzz_detail::CheckDecodedPictureInvariants(pic, w)) badWhy = w;
            });
            (void)sd.DecodeStream(bytes.data(), bytes.size(), [](const host::OutputPicture &) {});
            if (badWhy) {
                std::fprintf(stderr, "fuzz FAIL: seed=0x%016llx iter=%u mode=%u (stream): %s\n",
                             static_cast<unsigned long long>(seed), iter, mode, badWhy);
                ++failures;
                break;
            }
        }

        // Path 2: Direct PictureDecoder::Decode with randomized/extreme PictureParams + fuzzed NALs.
        {
            PictureParams pp;
            pp.widthMbs = uint16_t(1u + rng.NextU32(4u));
            pp.heightMbs = uint16_t(1u + rng.NextU32(4u));
            pp.log2MaxFrameNum = uint8_t(4u + rng.NextU32(13u));
            pp.log2MaxPocLsb = uint8_t(4u + rng.NextU32(13u));
            pp.picOrderCntType = uint8_t(rng.NextU32(3u));
            pp.entropyCodingMode = (rng.NextU32(2u) != 0);
            pp.weightedPred = (rng.NextU32(2u) != 0);
            pp.weightedBipredIdc = uint8_t(rng.NextU32(3u));
            pp.transform8x8Mode = (rng.NextU32(2u) != 0);
            pp.deblockingFilterControlPresent = (rng.NextU32(2u) != 0);
            pp.numRefIdxL0DefaultMinus1 = uint8_t(rng.NextU32(4u));
            pp.numRefIdxL1DefaultMinus1 = uint8_t(rng.NextU32(4u));
            // Exercise extreme POC differences in ImplicitWeights and temporal DirectMotion.
            const int32_t extremePocs[] = {0, 2, -2, INT32_MAX, INT32_MIN, INT32_MAX - 1, -1};
            pp.currPoc[0] = pp.currPoc[1] = extremePocs[rng.NextU32(7u)];
            for (unsigned r = 0; r < 4; ++r) {
                pp.refs[r].surface = uint8_t(r);
                pp.refs[r].usedTop = pp.refs[r].usedBottom = true;
                pp.refs[r].frameNum = uint16_t(r);
                pp.refs[r].poc[0] = pp.refs[r].poc[1] = extremePocs[rng.NextU32(7u)];
                pp.refs[r].longTerm = (rng.NextU32(4u) == 0);
            }

            const auto spans = SplitAnnexB(bytes.data(), bytes.size());
            std::vector<SliceNal> nals;
            nals.reserve(spans.size());
            for (const auto &sp : spans) nals.push_back({bytes.data() + sp.offset, uint32_t(sp.size)});
            const PictureStatus st = directDec.Decode(pp, ScalingLists::Flat(), {}, nals.data(), nals.size(), directPic);
            const char *badWhy = nullptr;
            if (!fuzz_detail::CheckDecodedPictureInvariants(directPic, badWhy)) {
                std::fprintf(stderr, "fuzz FAIL: seed=0x%016llx iter=%u mode=%u (direct): %s\n",
                             static_cast<unsigned long long>(seed), iter, mode, badWhy);
                ++failures;
                break;
            }
            if (st != PictureStatus::invalid && !directPic.mbs.empty()) {
                fuzzStore.Configure(pp.widthMbs, pp.heightMbs);
                cpu::CpuPicture *stg = fuzzStore.Staging();
                const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
                if (stg && fuzzRecon.BeginPicture(pp.widthMbs, pp.heightMbs, refPtrs, cpu::kMaxSlots, nullptr, *stg)) {
                    PictureRowSummary sum{};
                    CompactRefMotion colOut;
                    (void)directDec.DecodeRows(pp, ScalingLists::Flat(), {}, nals.data(), nals.size(),
                                               fuzzRecon, &colOut, sum);
                    fuzzRecon.EndPicture();
                    Frame refOut, cpuOut;
                    Reconstruct(directPic, nullptr, 0, nullptr, refOut);
                    stg->ExportToFrame(cpuOut);
                    if (refOut.y != cpuOut.y || refOut.cb != cpuOut.cb || refOut.cr != cpuOut.cr) {
                        std::fprintf(stderr, "fuzz FAIL: seed=0x%016llx iter=%u mode=%u: RowReconstructor mismatch vs reference\n",
                                     static_cast<unsigned long long>(seed), iter, mode);
                        ++failures;
                        break;
                    }
                    if (fuzzPipe.BeginPicture(pp.widthMbs, pp.heightMbs, refPtrs, cpu::kMaxSlots, nullptr, *stg)) {
                        PictureRowSummary psum{};
                        CompactRefMotion pcolOut;
                        (void)directDec.DecodeRows(pp, ScalingLists::Flat(), {}, nals.data(), nals.size(),
                                                   fuzzPipe, &pcolOut, psum);
                        if (!fuzzPipe.EndPicture()) {
                            std::fprintf(stderr, "fuzz FAIL: seed=0x%016llx iter=%u mode=%u: RowPipeline::EndPicture failed\n",
                                         static_cast<unsigned long long>(seed), iter, mode);
                            ++failures;
                            break;
                        }
                        Frame pipeOut;
                        stg->ExportToFrame(pipeOut);
                        if (refOut.y != pipeOut.y || refOut.cb != pipeOut.cb || refOut.cr != pipeOut.cr) {
                            std::fprintf(stderr, "fuzz FAIL: seed=0x%016llx iter=%u mode=%u: RowPipeline mismatch vs reference\n",
                                         static_cast<unsigned long long>(seed), iter, mode);
                            ++failures;
                            break;
                        }
                    }
                }
            }
        }
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("fuzz: %s (seed=0x%016llx iters=%u elapsed=%.3fs)\n",
                failures ? "FAIL" : "pass", static_cast<unsigned long long>(seed), iters, secs);
    return failures;
}

} // namespace bc250::h264dec::tests
