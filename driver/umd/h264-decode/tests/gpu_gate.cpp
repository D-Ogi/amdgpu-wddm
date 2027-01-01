// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "gpu_gate.h"
#include "../gpu/d3d11_executor.h"
#include "../reference/reconstruct.h"
#include "../syntax/records.h"
#include "../syntax/params.h" // kNoSurface
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace bc250::h264dec::gpu {
namespace {

// A macroblock's neighbours, as the syntax library derives them for a picture of one slice: a
// neighbour is available when it is inside the picture.
//
// With `filter`, the three filter bits are set and disable_deblocking_filter_idc is 0, which is what an
// ordinary stream has. Without it there is no filter bit and the idc is 1. Each prediction case runs
// both ways: Reconstruct() of the CPU reference runs clause 8.7 as its last step, so an unfiltered case
// measures the prediction and the residual alone, and a difference that appears only in the filtered
// one belongs to the deblocking pass.
uint8_t NeighboursOf(unsigned mbx, unsigned mby, unsigned widthMbs, bool filter) {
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

// A value that depends on its position, so that a wrong sample is almost never the right one by
// chance. The multipliers are odd and different, so rows and columns do not alias.
uint8_t Pattern(unsigned a, unsigned b, unsigned salt) {
    return uint8_t((a * 37u + b * 83u + salt * 151u) & 0xFFu);
}

// Builds a picture of `widthMbs` by `heightMbs` macroblocks in which every macroblock has `kind`.
// `mode` is the luma prediction mode, `chromaMode` the chroma one. With `residual`, every block of
// every macroblock carries coefficients, so the inverse transform and the addition are exercised too.
DecodedPicture MakePicture(unsigned widthMbs, unsigned heightMbs, uint8_t kind, uint8_t mode,
                           uint8_t chromaMode, bool residual, bool filter) {
    DecodedPicture pic;
    pic.widthMbs = uint16_t(widthMbs);
    pic.heightMbs = uint16_t(heightMbs);
    const unsigned count = widthMbs * heightMbs;
    pic.mbs.resize(count);
    pic.motion.resize(count);

    SliceRecord slice = {};
    slice.sliceType = 2; // I
    slice.disableDeblockingFilterIdc = filter ? uint8_t(0) : uint8_t(1);
    pic.slices.push_back(slice);

    for (unsigned a = 0; a < count; ++a) {
        const unsigned mbx = a % widthMbs, mby = a / widthMbs;
        MbRecord &mb = pic.mbs[a];
        mb.kind = kind;
        mb.intra16Mode = mode;
        mb.chromaMode = chromaMode;
        mb.qpY = 26;
        mb.qpCb = 26;
        mb.qpCr = 26;
        mb.slice = 0;
        mb.neighbours = NeighboursOf(mbx, mby, widthMbs, filter);
        if (kind == kMbIntra4x4) {
            // The same mode in all sixteen blocks, four bits each.
            uint32_t packed = 0;
            for (unsigned b = 0; b < 8; ++b) packed |= uint32_t(mode & 15u) << (b * 4u);
            mb.intraModes[0] = packed;
            mb.intraModes[1] = packed;
        }
        if (kind == kMbIntra8x8) {
            // Four blocks, four bits of mode each, all in intraModes[0]. The transform flag must be
            // set as well: an Intra_8x8 macroblock always uses the 8x8 transform, and the deblocking
            // filter reads that flag to leave the odd edges alone.
            uint32_t packed = 0;
            for (unsigned b = 0; b < 4; ++b) packed |= uint32_t(mode & 15u) << (b * 4u);
            mb.intraModes[0] = packed;
            mb.flags = uint8_t(mb.flags | kMbTransform8x8);
        }
        if (kind == kMbIntraPcm) {
            mb.coeffOffset = uint32_t(pic.pcm.size());
            for (unsigned i = 0; i < 384; ++i) pic.pcm.push_back(Pattern(a, i, 5));
            continue;
        }
        if (!residual || kind == kMbConcealed) continue;
        // Every luma and chroma block carries already-scaled coefficients. The values stay small, so
        // that the inverse transform does not saturate and a wrong sample is still visible.
        mb.codedMask = 0x00FFFFFFu;
        mb.nonZeroLuma = 0xFFFFu;
        mb.cbp = uint8_t(0x0Fu | (2u << 4u));
        mb.coeffOffset = uint32_t(pic.coeffs.size());
        if (kind == kMbIntra8x8) {
            // An 8x8 block holds 64 coefficients in raster order at the first 4x4 slot of the block,
            // and all four mask bits of that slot are set. That is how the syntax layer writes it, and
            // the offset of the next block follows from the bit count, so the four bits matter.
            // The 8x8 transform has a larger gain than the 4x4 one, so these values are smaller: a
            // sample that saturates clips on both sides and stops measuring anything.
            for (unsigned b8 = 0; b8 < 4; ++b8)
                for (unsigned i = 0; i < 64; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a * 4u + b8, i, 13) & 31u) - 16));
            for (unsigned b = 16; b < 24; ++b)
                for (unsigned i = 0; i < 16; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a * 24u + b, i, 11)) - 128));
            continue;
        }
        for (unsigned b = 0; b < 24; ++b)
            for (unsigned i = 0; i < 16; ++i)
                pic.coeffs.push_back(int16_t(int(Pattern(a * 24u + b, i, 11)) - 128));
    }
    return pic;
}

// One macroblock whose only residual is coefficient `i` of luma block 0. Intra_16x16 vertical with no
// neighbour above predicts 0, so the reconstructed block is the inverse transform of that one
// coefficient and nothing else. A case like this names the coefficient that a back end reads wrongly,
// which a picture with a full residual cannot do: there the rounding of clause 8.5.14 hides a small
// error in one coefficient and shows it in another sample.
DecodedPicture MakeImpulse(unsigned i, int16_t value) {
    DecodedPicture pic;
    pic.widthMbs = 1;
    pic.heightMbs = 1;
    pic.mbs.resize(1);
    pic.motion.resize(1);
    SliceRecord slice = {};
    slice.sliceType = 2;
    slice.disableDeblockingFilterIdc = 1; // see NeighboursOf
    pic.slices.push_back(slice);
    MbRecord &mb = pic.mbs[0];
    mb.kind = kMbIntra16x16;
    mb.intra16Mode = 0; // vertical, and the row above is not available, so the prediction is 0
    mb.chromaMode = 2;  // vertical, for the same reason
    mb.qpY = 26;
    mb.qpCb = 26;
    mb.qpCr = 26;
    mb.neighbours = 0; // no neighbour, and no filter: see NeighboursOf
    mb.codedMask = 1u; // luma block 0 only
    mb.nonZeroLuma = 1u;
    mb.cbp = 0x0Fu;
    mb.coeffOffset = 0;
    pic.coeffs.assign(16, 0);
    pic.coeffs[i] = value;
    return pic;
}

// A third oracle for the first four impulses, worked out by hand from clause 8.5.12.2 and written here
// as the result, so that it does not repeat either implementation. It answers the question that a
// comparison of two implementations cannot: which of the two is right.
//
// With one coefficient c at raster position (i, j) of the block, the row pass leaves row j alone with
// values and the other rows at zero, and then the column pass copies each column's single value to all
// four rows. So every row of the block is the same, and the block is (row + 32) >> 6 clipped, added to
// a prediction of 0.
//   c = 64 at (0,0): the row pass gives (64, 64, 64, 64), so every sample is (64+32)>>6 = 1.
//   c = 64 at (1,0): e2 = 32 and e3 = 64, so the row is (64, 32, -32, -64) and the samples are 1,1,0,0.
//   c = 64 at (2,0): e0 = 64 and e1 = -64, so the row is (64, -64, -64, 64) and the samples are 1,0,0,1.
//   c = 64 at (3,0): e2 = -64 and e3 = 32, so the row is (32, -64, 64, -32) and the samples are 1,0,1,0.
// A negative value gives 0 after the clip, because the prediction is 0.
static const uint8_t kImpulseRow[4][4] = {
    {1, 1, 1, 1}, // coefficient 0
    {1, 1, 0, 0}, // coefficient 1
    {1, 0, 0, 1}, // coefficient 2
    {1, 0, 1, 0}, // coefficient 3
};

// Compares one 4x4 block of a frame with the hand-worked row. Gives an empty string when they agree.
std::string CheckImpulseRow(const Frame &f, unsigned coefficient) {
    char line[160] = {};
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
            const uint8_t want = kImpulseRow[coefficient][x];
            const uint8_t got = f.y[y * f.width + x];
            if (want != got) {
                snprintf(line, sizeof(line), "(%u,%u) should be %u by clause 8.5.12.2, not %u", x, y,
                         want, got);
                return line;
            }
        }
    return std::string();
}

struct Case {
    const char *name;
    DecodedPicture pic;
    // An inter case needs reference pictures. The frames are owned here, so a case moves as one
    // object and the pointers the comparison builds from it stay valid.
    std::vector<std::shared_ptr<Frame>> references;
    // The surface a concealed macroblock copies. The decoder picks it apart from the reference lists,
    // so it is a parameter of its own and not an entry of `references`, although it may be one of them.
    std::shared_ptr<Frame> conceal;
};

// The first byte that differs, as a plane and a position, so that a failure names a macroblock.
std::string FirstDifference(const Frame &cpu, const Frame &gpu) {
    char line[160] = {};
    for (size_t i = 0; i < cpu.y.size(); ++i)
        if (cpu.y[i] != gpu.y[i]) {
            const unsigned x = unsigned(i % cpu.width), y = unsigned(i / cpu.width);
            snprintf(line, sizeof(line), "Y (%u,%u) macroblock (%u,%u): the CPU has %u, the GPU %u", x, y,
                     x / 16u, y / 16u, cpu.y[i], gpu.y[i]);
            return line;
        }
    const unsigned cw = cpu.width / 2;
    for (unsigned c = 0; c < 2; ++c) {
        const std::vector<uint8_t> &a = c ? cpu.cr : cpu.cb;
        const std::vector<uint8_t> &b = c ? gpu.cr : gpu.cb;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i]) {
                const unsigned x = unsigned(i % cw), y = unsigned(i / cw);
                snprintf(line, sizeof(line), "%s (%u,%u) macroblock (%u,%u): the CPU has %u, the GPU %u",
                         c ? "Cr" : "Cb", x, y, x / 8u, y / 8u, a[i], b[i]);
                return line;
            }
    }
    return "no difference";
}

bool SameFrame(const Frame &a, const Frame &b) {
    return a.width == b.width && a.height == b.height && a.y == b.y && a.cb == b.cb && a.cr == b.cr;
}

void Add(std::vector<Case> &cases, const char *name, DecodedPicture &&pic,
         std::vector<std::shared_ptr<Frame>> references = {},
         std::shared_ptr<Frame> conceal = nullptr) {
    Case c;
    c.name = name;
    c.pic = std::move(pic);
    c.references = std::move(references);
    c.conceal = std::move(conceal);
    cases.push_back(std::move(c));
}

// A reference picture with a pattern that has no flat area and no symmetry, so that a wrong sample
// position shows up. The six-tap filter of clause 8.4.2.2.1 reads up to three samples outside the
// block, and the clamping at the picture edge is part of what the inter cases measure, so the pattern
// must differ from row to row and column to column right up to the edges.
std::shared_ptr<Frame> MakeReference(unsigned widthMbs, unsigned heightMbs, unsigned salt) {
    auto f = std::make_shared<Frame>();
    f->width = widthMbs * 16;
    f->height = heightMbs * 16;
    f->y.resize(size_t(f->width) * f->height);
    f->cb.resize(f->y.size() / 4);
    f->cr.resize(f->y.size() / 4);
    for (unsigned y = 0; y < f->height; ++y)
        for (unsigned x = 0; x < f->width; ++x) f->y[size_t(y) * f->width + x] = Pattern(x, y, salt);
    const unsigned cw = f->width / 2, ch = f->height / 2;
    for (unsigned y = 0; y < ch; ++y)
        for (unsigned x = 0; x < cw; ++x) {
            f->cb[size_t(y) * cw + x] = Pattern(x, y, salt + 3u);
            f->cr[size_t(y) * cw + x] = Pattern(x, y, salt + 7u);
        }
    return f;
}

// An inter picture whose every macroblock uses one reference list with the vector (mvx, mvy) in
// quarter samples. `weightMode` picks the path of clause 8.4.2.3, and with `bi` both lists use the
// same surface, which is what exercises the two-list arithmetic.
DecodedPicture MakeInter(unsigned widthMbs, unsigned heightMbs, int mvx, int mvy, bool residual,
                         bool filter, uint8_t weightMode, bool bi, bool transform8x8,
                         uint8_t refIdx = 0) {
    DecodedPicture pic;
    pic.widthMbs = uint16_t(widthMbs);
    pic.heightMbs = uint16_t(heightMbs);
    const unsigned count = widthMbs * heightMbs;
    pic.mbs.resize(count);
    pic.motion.resize(count);

    SliceRecord slice = {};
    slice.sliceType = bi ? uint8_t(1) : uint8_t(0); // B or P
    slice.disableDeblockingFilterIdc = filter ? uint8_t(0) : uint8_t(1);
    slice.weightMode = weightMode;
    slice.lumaLog2Wd = 6;
    slice.chromaLog2Wd = 5;
    // Weights that are not the identity, so that a path which ignores them differs. They vary with
    // the list, the reference index and the component, so that a wrong index into this four-dimensional
    // array shows up instead of cancelling out.
    for (unsigned l = 0; l < 2; ++l)
        for (unsigned r = 0; r < 32; ++r)
            for (unsigned c = 0; c < 3; ++c) {
                slice.weights[l][r][c][0] = int16_t((l == 0 ? 72 : 56) + int(r) * 2 + int(c));
                slice.weights[l][r][c][1] = int16_t((l == 0 ? 4 : -3) + int(r) - int(c));
            }
    // A non-zero implicitOffset, with a table's worth of padding in front of the real table. A back
    // end that reads implicitOffset from the wrong byte of the record, or ignores it, lands in the
    // padding and gets 11 instead of the real weight. With offset 0 this case cannot say anything,
    // and that is how a wrong offset survived a whole gate run.
    const uint32_t implicitOffset = 32 * 32;
    slice.implicitOffset = implicitOffset;
    pic.implicitWeights.assign(implicitOffset + 32 * 32, 11);
    for (unsigned r0 = 0; r0 < 32; ++r0)
        for (unsigned r1 = 0; r1 < 32; ++r1)
            // Varies with both indices, so a wrong reference index inside the table shows as well.
            // Never 32, so that w0 and w1 differ and the two lists are not interchangeable.
            pic.implicitWeights[implicitOffset + r0 * 32 + r1] = int16_t(21 + r0 * 3 + r1);
    pic.slices.push_back(slice);

    for (unsigned a = 0; a < count; ++a) {
        const unsigned mbx = a % widthMbs, mby = a / widthMbs;
        MbRecord &mb = pic.mbs[a];
        mb.kind = kMbInter;
        mb.qpY = 26;
        mb.qpCb = 26;
        mb.qpCr = 26;
        mb.slice = 0;
        mb.neighbours = NeighboursOf(mbx, mby, widthMbs, filter);
        if (transform8x8) mb.flags = uint8_t(mb.flags | kMbTransform8x8);

        MbMotion &mo = pic.motion[a];
        for (unsigned l = 0; l < 2; ++l)
            for (unsigned p = 0; p < 4; ++p) {
                const bool use = l == 0 || bi;
                // The reference index selects the row of the weight tables, and the surface index is
                // the same number here, so a case with refIdx 1 needs two surfaces in the table.
                mo.refIdx[l][p] = use ? int8_t(refIdx) : int8_t(-1);
                mo.refSurface[l][p] = use ? refIdx : kNoSurface;
            }
        // A different vector in each partition, so one wrong partition index shows up.
        for (unsigned l = 0; l < 2; ++l)
            for (unsigned b = 0; b < 16; ++b) {
                const unsigned part = (b >> 3) * 2 + ((b & 3) >> 1);
                mo.mv[l][b][0] = int16_t(mvx + int(part) + int(l) * 2);
                mo.mv[l][b][1] = int16_t(mvy - int(part) + int(l));
            }
        if (!residual) continue;
        mb.nonZeroLuma = 0xFFFFu;
        mb.cbp = uint8_t(0x0Fu | (2u << 4u));
        mb.coeffOffset = uint32_t(pic.coeffs.size());
        if (transform8x8) {
            mb.codedMask = 0x00FFFFFFu;
            for (unsigned b8 = 0; b8 < 4; ++b8)
                for (unsigned i = 0; i < 64; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a * 4u + b8, i, 17) & 31u) - 16));
            for (unsigned b = 16; b < 24; ++b)
                for (unsigned i = 0; i < 16; ++i)
                    pic.coeffs.push_back(int16_t(int(Pattern(a * 24u + b, i, 19)) - 128));
            continue;
        }
        mb.codedMask = 0x00FFFFFFu;
        for (unsigned b = 0; b < 24; ++b)
            for (unsigned i = 0; i < 16; ++i)
                pic.coeffs.push_back(int16_t(int(Pattern(a * 24u + b, i, 19)) - 128));
    }
    return pic;
}

} // namespace

unsigned GateSelfTest(std::string &report) {
    char line[256] = {};
    std::string error;
    D3d11Executor exec;
    if (!exec.Initialize(true, error)) {
        snprintf(line, sizeof(line), "    the GPU device could not be created: %s\n", error.c_str());
        report += line;
        return 1;
    }
    snprintf(line, sizeof(line), "    device: %s\n", exec.AdapterName().c_str());
    report += line;

    unsigned failures = 0, compared = 0, equal = 0;
    // Before the two implementations are compared with each other, the first four impulses are
    // compared with the hand-worked result of clause 8.5.12.2. Without this, a difference between the
    // CPU reference and the GPU says only that they disagree, not which one is wrong.
    for (unsigned i = 0; i < 4; ++i) {
        const DecodedPicture pic = MakeImpulse(i, 64);
        const Frame *none[1] = {nullptr};
        Frame cpu, gpuFrame;
        Reconstruct(pic, none, 0, nullptr, cpu);
        const std::string cpuBad = CheckImpulseRow(cpu, i);
        Unsupported why = Unsupported::none;
        std::string gpuBad = "the GPU did not run";
        if (exec.Reconstruct(pic, none, 0, nullptr, gpuFrame, why, error) && why == Unsupported::none)
            gpuBad = CheckImpulseRow(gpuFrame, i);
        if (!cpuBad.empty() || !gpuBad.empty()) {
            snprintf(line, sizeof(line), "    impulse %u against clause 8.5.12.2: CPU %s, GPU %s\n", i,
                     cpuBad.empty() ? "agrees" : cpuBad.c_str(), gpuBad.empty() ? "agrees" : gpuBad.c_str());
            report += line;
            ++failures;
        }
    }

    // The filtered cases below would pass for the wrong reason if the filter changed nothing: two
    // implementations that both do nothing agree. So the same picture is reconstructed with the filter
    // off and on, and the two results must differ. This says the filtered cases measure the filter.
    {
        const DecodedPicture off = MakePicture(4, 3, kMbIntra16x16, 2, 0, true, false);
        const DecodedPicture on = MakePicture(4, 3, kMbIntra16x16, 2, 0, true, true);
        const Frame *none[1] = {nullptr};
        Frame a, b;
        Reconstruct(off, none, 0, nullptr, a);
        Reconstruct(on, none, 0, nullptr, b);
        unsigned changed = 0;
        for (size_t i = 0; i < a.y.size(); ++i)
            if (a.y[i] != b.y[i]) ++changed;
        if (!changed) {
            report += "    the deblocking filter changed no luma sample, so the filtered cases prove nothing\n";
            ++failures;
        } else {
            snprintf(line, sizeof(line), "    the deblocking filter changes %u of %u luma samples\n",
                     changed, unsigned(a.y.size()));
            report += line;
        }
    }

    std::vector<Case> cases;
    // The impulses come first: they name a wrongly read coefficient before a full residual hides it.
    static char impulseNames[16][32];
    for (unsigned i = 0; i < 16; ++i) {
        snprintf(impulseNames[i], sizeof(impulseNames[i]), "impulse at coefficient %u", i);
        Add(cases, impulseNames[i], MakeImpulse(i, 64));
    }
    Add(cases, "I_PCM", MakePicture(3, 2, kMbIntraPcm, 0, 0, false, false));
    Add(cases, "a concealed macroblock, no reference", MakePicture(2, 2, kMbConcealed, 0, 0, false, false));
    // Intra_16x16: the four modes of clause 8.3.3, with each chroma mode of clause 8.3.4 in turn.
    static const char *k16[4] = {"Intra_16x16 vertical", "Intra_16x16 horizontal", "Intra_16x16 DC",
                                 "Intra_16x16 plane"};
    for (uint8_t m = 0; m < 4; ++m) {
        Add(cases, k16[m], MakePicture(4, 3, kMbIntra16x16, m, m, false, false));
        Add(cases, k16[m], MakePicture(4, 3, kMbIntra16x16, m, m, true, false));
    }
    // Intra_4x4: the nine modes of clause 8.3.1.2, each one in all sixteen blocks.
    static const char *k4[9] = {"Intra_4x4 vertical",          "Intra_4x4 horizontal",
                                "Intra_4x4 DC",                "Intra_4x4 diagonal down left",
                                "Intra_4x4 diagonal down right", "Intra_4x4 vertical right",
                                "Intra_4x4 horizontal down",   "Intra_4x4 vertical left",
                                "Intra_4x4 horizontal up"};
    for (uint8_t m = 0; m < 9; ++m) {
        Add(cases, k4[m], MakePicture(4, 3, kMbIntra4x4, m, uint8_t(m & 3u), false, false));
        Add(cases, k4[m], MakePicture(4, 3, kMbIntra4x4, m, uint8_t(m & 3u), true, false));
    }
    // One macroblock, so that every neighbour is unavailable and the DC fall-backs are exercised.
    Add(cases, "one macroblock, no neighbour", MakePicture(1, 1, kMbIntra16x16, 2, 0, true, false));
    Add(cases, "one macroblock row", MakePicture(5, 1, kMbIntra4x4, 2, 0, true, false));
    Add(cases, "one macroblock column", MakePicture(1, 5, kMbIntra4x4, 2, 0, true, false));

    // The same pictures with the deblocking filter of clause 8.7 on, which is what every ordinary
    // stream has. An intra macroblock gives boundary strength 4 on a macroblock edge and 3 inside, so
    // every edge of these pictures is filtered. The cases above keep the filter off, so that a
    // difference says whether the prediction or the filter is at fault.
    static const char *k16f[4] = {"filtered Intra_16x16 vertical", "filtered Intra_16x16 horizontal",
                                  "filtered Intra_16x16 DC", "filtered Intra_16x16 plane"};
    for (uint8_t m = 0; m < 4; ++m) {
        Add(cases, k16f[m], MakePicture(4, 3, kMbIntra16x16, m, m, false, true));
        Add(cases, k16f[m], MakePicture(4, 3, kMbIntra16x16, m, m, true, true));
    }
    static char k4f[9][48];
    for (uint8_t m = 0; m < 9; ++m) {
        snprintf(k4f[m], sizeof(k4f[m]), "filtered %s", k4[m]);
        Add(cases, k4f[m], MakePicture(4, 3, kMbIntra4x4, m, uint8_t(m & 3u), true, true));
    }
    // Intra_8x8: the nine modes of clause 8.3.2.2, which also exercise the reference sample filtering
    // of clause 8.3.2.2.1 and the 8x8 inverse transform of clause 8.5.13.2. Three shapes, because the
    // substitution of p[x,-1] for x = 8 to 15 depends on which neighbour each of the four blocks has.
    static const char *k8[9] = {"Intra_8x8 vertical", "Intra_8x8 horizontal", "Intra_8x8 DC",
                                "Intra_8x8 diagonal down left", "Intra_8x8 diagonal down right",
                                "Intra_8x8 vertical right", "Intra_8x8 horizontal down",
                                "Intra_8x8 vertical left", "Intra_8x8 horizontal up"};
    static char k8f[9][48];
    for (uint8_t m = 0; m < 9; ++m) {
        Add(cases, k8[m], MakePicture(4, 3, kMbIntra8x8, m, uint8_t(m & 3u), false, false));
        Add(cases, k8[m], MakePicture(4, 3, kMbIntra8x8, m, uint8_t(m & 3u), true, false));
        snprintf(k8f[m], sizeof(k8f[m]), "filtered %s", k8[m]);
        Add(cases, k8f[m], MakePicture(4, 3, kMbIntra8x8, m, uint8_t(m & 3u), true, true));
    }
    Add(cases, "Intra_8x8, one macroblock, no neighbour", MakePicture(1, 1, kMbIntra8x8, 2, 0, true, false));
    Add(cases, "Intra_8x8, one macroblock row", MakePicture(5, 1, kMbIntra8x8, 3, 0, true, true));
    Add(cases, "Intra_8x8, one macroblock column", MakePicture(1, 5, kMbIntra8x8, 8, 0, true, true));

    Add(cases, "filtered I_PCM", MakePicture(3, 2, kMbIntraPcm, 0, 0, false, true));
    Add(cases, "filtered, one macroblock", MakePicture(1, 1, kMbIntra16x16, 2, 0, true, true));
    Add(cases, "filtered, one macroblock row", MakePicture(5, 1, kMbIntra4x4, 2, 0, true, true));
    Add(cases, "filtered, one macroblock column", MakePicture(1, 5, kMbIntra4x4, 2, 0, true, true));
    Add(cases, "filtered, a wide picture", MakePicture(9, 5, kMbIntra16x16, 1, 1, true, true));

    // --- the inter pass, clause 8.4.2 -------------------------------------------------------------
    // The sixteen quarter sample positions of clause 8.4.2.2.1 one at a time, so that a wrong
    // fractional case names itself. Each one is a whole-sample vector plus the fraction, and the
    // whole-sample part is odd so that the block does not sit on the reference block it copies.
    {
        auto ref = MakeReference(4, 3, 23);
        static char names[16][48];
        for (unsigned f = 0; f < 16; ++f) {
            const int fx = int(f & 3u), fy = int(f >> 2u);
            snprintf(names[f], sizeof(names[f]), "inter quarter sample (%d/4, %d/4)", fx, fy);
            Add(cases, names[f], MakeInter(4, 3, 4 * 3 + fx, 4 * 2 + fy, false, false, kWeightDefault,
                                           false, false), {ref});
        }
    }
    // A vector that points outside the picture on each side, which is what the clamping of the
    // reference sample positions is for. A picture edge is where a wrong clamp shows.
    {
        auto ref = MakeReference(3, 3, 31);
        Add(cases, "inter past the left and top edges", MakeInter(3, 3, -4 * 20 + 1, -4 * 20 + 2, false, false, kWeightDefault, false, false), {ref});
        Add(cases, "inter past the right and bottom edges", MakeInter(3, 3, 4 * 20 + 3, 4 * 20 + 1, false, false, kWeightDefault, false, false), {ref});
    }
    // The residual on top of the prediction, both transforms, and the deblocking filter over it.
    {
        auto ref = MakeReference(4, 3, 41);
        Add(cases, "inter with a 4x4 residual", MakeInter(4, 3, 9, 7, true, false, kWeightDefault, false, false), {ref});
        Add(cases, "inter with an 8x8 residual", MakeInter(4, 3, 9, 7, true, false, kWeightDefault, false, true), {ref});
        Add(cases, "filtered inter with a 4x4 residual", MakeInter(4, 3, 9, 7, true, true, kWeightDefault, false, false), {ref});
        Add(cases, "filtered inter with an 8x8 residual", MakeInter(4, 3, 9, 7, true, true, kWeightDefault, false, true), {ref});
    }
    // The three paths of clause 8.4.2.3, one list and two. The two-list cases are also the first
    // thing to exercise the two-vector rules of the deblocking boundary strength in clause 8.7.2.1.
    {
        auto ref = MakeReference(4, 3, 53);
        Add(cases, "inter one list, explicit weights", MakeInter(4, 3, 9, 7, false, false, kWeightExplicit, false, false), {ref});
        Add(cases, "inter two lists, default weights", MakeInter(4, 3, 9, 7, false, false, kWeightDefault, true, false), {ref});
        Add(cases, "inter two lists, explicit weights", MakeInter(4, 3, 9, 7, false, false, kWeightExplicit, true, false), {ref});
        Add(cases, "inter two lists, implicit weights", MakeInter(4, 3, 9, 7, false, false, kWeightImplicit, true, false), {ref});
        Add(cases, "filtered inter two lists", MakeInter(4, 3, 9, 7, true, true, kWeightImplicit, true, false), {ref});
    }
    // Reference index 1, so that the weight tables and the surface table are indexed by something
    // other than zero. The two surfaces differ, so a back end that takes the wrong one differs too.
    {
        auto ref0 = MakeReference(4, 3, 61);
        auto ref1 = MakeReference(4, 3, 67);
        Add(cases, "inter reference index 1", MakeInter(4, 3, 9, 7, false, false, kWeightDefault, false, false, 1), {ref0, ref1});
        Add(cases, "inter reference index 1, explicit", MakeInter(4, 3, 9, 7, false, false, kWeightExplicit, true, false, 1), {ref0, ref1});
        Add(cases, "inter reference index 1, implicit", MakeInter(4, 3, 9, 7, false, false, kWeightImplicit, true, false, 1), {ref0, ref1});
    }
    // A size change can leave unrelated old-size frames in the host table.
    Add(cases, "IDR with stale surface", MakePicture(2, 2, kMbIntra16x16, 2, 0, true, false),
        {MakeReference(3, 2, 71)});
    Add(cases, "inter with stale unused surface", MakeInter(2, 2, 9, 7, false, false, kWeightDefault, false, false, 1),
        {MakeReference(3, 2, 71), MakeReference(2, 2, 73)});
    // A block whose reference surface is not in the table predicts mid grey, in both implementations.
    Add(cases, "inter with no reference surface", MakeInter(2, 2, 9, 7, false, false, kWeightDefault, false, false));

    // A concealed macroblock copies the co-located samples of the conceal surface. That surface is
    // chosen apart from the reference lists, so the two cases below are the one with it also in the
    // surface table and the one with it only as the conceal surface, which take different paths
    // through the executor and must give the same bytes.
    {
        auto conceal = MakeReference(3, 2, 71);
        Add(cases, "conceal from a surface in the table", MakePicture(3, 2, kMbConcealed, 0, 0, false, false),
            {conceal}, conceal);
        Add(cases, "conceal from a surface of its own", MakePicture(3, 2, kMbConcealed, 0, 0, false, false),
            {}, conceal);
    }

    for (Case &c : cases) {
        Frame cpu, gpuFrame;
        const Frame *table[4] = {nullptr, nullptr, nullptr, nullptr};
        const unsigned refCount = unsigned(c.references.size());
        for (unsigned i = 0; i < refCount && i < 4; ++i) table[i] = c.references[i].get();
        Reconstruct(c.pic, table, refCount, c.conceal.get(), cpu);
        Unsupported why = Unsupported::none;
        if (!exec.Reconstruct(c.pic, table, refCount, c.conceal.get(), gpuFrame, why, error)) {
            snprintf(line, sizeof(line), "    %-34s the GPU failed: %s\n", c.name, error.c_str());
            report += line;
            ++failures;
            continue;
        }
        if (why != Unsupported::none) {
            snprintf(line, sizeof(line), "    %-40s not covered yet: %s\n", c.name, UnsupportedName(why));
            report += line;
            ++failures; // every case here is one the passes claim to cover
            continue;
        }
        ++compared;
        if (SameFrame(cpu, gpuFrame)) {
            ++equal;
        } else {
            snprintf(line, sizeof(line), "    %-34s DIFFERS: %s\n", c.name,
                     FirstDifference(cpu, gpuFrame).c_str());
            report += line;
            // A one-macroblock case is small enough to show. The first 4x4 block of both sides says
            // what the inverse transform did, which is what an impulse case is for.
            if (cpu.width == 16 && cpu.height == 16) {
                for (unsigned row = 0; row < 4; ++row) {
                    snprintf(line, sizeof(line),
                             "      row %u  CPU %4u %4u %4u %4u   GPU %4u %4u %4u %4u\n", row,
                             cpu.y[row * 16 + 0], cpu.y[row * 16 + 1], cpu.y[row * 16 + 2], cpu.y[row * 16 + 3],
                             gpuFrame.y[row * 16 + 0], gpuFrame.y[row * 16 + 1], gpuFrame.y[row * 16 + 2],
                             gpuFrame.y[row * 16 + 3]);
                    report += line;
                }
            }
            ++failures;
        }
    }
    snprintf(line, sizeof(line), "    %u of %u cases byte-equal\n", equal, unsigned(cases.size()));
    report += line;
    if (!compared) {
        report += "    no case reached the comparison, so the gate proved nothing\n";
        return failures ? failures : 1;
    }
    return failures;
}

} // namespace bc250::h264dec::gpu
