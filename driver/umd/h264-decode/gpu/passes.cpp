// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "passes.h"
#include "compute_schedule.h"

namespace bc250::h264dec::gpu {
namespace {

constexpr uint64_t kAlign = 16;

// The offset of the next array, and the running total in 64-bit arithmetic with a 256 MiB ceiling.
// A size of 0 moves nothing, so an empty array keeps the offset of the array that follows it.
bool Place(uint64_t &cursor, size_t count, size_t elemSize, uint32_t &offsetOut)
{
    if (cursor > kMaxUploadBytes) {
        return false;
    }
    if (elemSize && count > (static_cast<uint64_t>(kMaxUploadBytes) - cursor) / elemSize) {
        return false;
    }
    const uint64_t bytes = static_cast<uint64_t>(count) * elemSize;
    const uint64_t next = (cursor + bytes + (kAlign - 1u)) & ~(kAlign - 1u);
    if (next < cursor || next > kMaxUploadBytes) {
        return false;
    }
    offsetOut = static_cast<uint32_t>(cursor);
    cursor = next;
    return true;
}

bool IsIntra(uint8_t kind)
{
    return kind == kMbIntra4x4 || kind == kMbIntra8x8 || kind == kMbIntra16x16;
}

} // namespace

PicturePlan PlanPicture(const DecodedPicture &pic)
{
    PicturePlan plan;
    plan.widthMbs = pic.widthMbs;
    plan.heightMbs = pic.heightMbs;
    const size_t mbCount = static_cast<size_t>(pic.widthMbs) * pic.heightMbs;
    if (!mbCount || mbCount > 36864u || pic.mbs.size() != mbCount || pic.motion.size() != mbCount) {
        return plan; // not valid: the executor conceals the picture
    }
    plan.mbCount = static_cast<uint32_t>(mbCount);
    plan.waves = bc250h264::DeblockWaveCount(pic.widthMbs, pic.heightMbs);

    uint64_t cursor = 0;
    if (!Place(cursor, pic.mbs.size(), sizeof(MbRecord), plan.upload.mbs) ||
        !Place(cursor, pic.motion.size(), sizeof(MbMotion), plan.upload.motion) ||
        !Place(cursor, pic.coeffs.size(), sizeof(int16_t), plan.upload.coeffs) ||
        !Place(cursor, pic.pcm.size(), 1, plan.upload.pcm) ||
        !Place(cursor, pic.slices.size(), sizeof(SliceRecord), plan.upload.slices) ||
        !Place(cursor, pic.implicitWeights.size(), sizeof(int16_t), plan.upload.implicitWeights)) {
        return PicturePlan{};
    }
    plan.upload.bytes = static_cast<uint32_t>(cursor);

    // What the picture holds. The counters decide which passes the plan needs, so they come first.
    for (const MbRecord &mb : pic.mbs) {
        if (mb.kind == kMbInter) {
            ++plan.interMbs;
        } else if (mb.kind == kMbIntraPcm) {
            ++plan.pcmMbs;
        } else if (mb.kind == kMbConcealed) {
            ++plan.concealedMbs;
        } else {
            ++plan.intraMbs;
        }
    }

    if (plan.interMbs) {
        Dispatch inter;
        inter.kind = PassKind::inter;
        inter.groups = plan.mbCount;
        plan.dispatches.push_back(inter);
    }

    // The intra pass: one dispatch for each anti-diagonal that holds an intra macroblock. I_PCM is one
    // too, because its samples go into the reconstruction the same way, from the pcm array.
    for (uint32_t t = 0; t < plan.waves; ++t) {
        const bc250h264::DeblockWave wave = bc250h264::DeblockWaveRows(t, pic.widthMbs, pic.heightMbs);
        if (!wave.any) {
            continue;
        }
        bool needed = false;
        for (uint32_t mby = wave.first; mby <= wave.last && !needed; ++mby) {
            const uint32_t mbx = t - 2u * mby;
            const uint8_t kind = pic.mbs[static_cast<size_t>(mby) * pic.widthMbs + mbx].kind;
            needed = IsIntra(kind) || kind == kMbIntraPcm || kind == kMbConcealed;
        }
        if (!needed) {
            continue;
        }
        Dispatch intra;
        intra.kind = PassKind::intra;
        intra.wave = t;
        intra.firstRow = wave.first;
        intra.groups = wave.last - wave.first + 1u;
        plan.dispatches.push_back(intra);
    }

    // The deblocking pass: every anti-diagonal. A macroblock of this dispatch filters edges it shares with
    // macroblocks of earlier dispatches, so the pass cannot drop an anti-diagonal whose own macroblocks
    // have nothing to filter.
    for (uint32_t t = 0; t < plan.waves; ++t) {
        const bc250h264::DeblockWave wave = bc250h264::DeblockWaveRows(t, pic.widthMbs, pic.heightMbs);
        if (!wave.any) {
            continue;
        }
        Dispatch deblock;
        deblock.kind = PassKind::deblock;
        deblock.wave = t;
        deblock.firstRow = wave.first;
        deblock.groups = wave.last - wave.first + 1u;
        plan.dispatches.push_back(deblock);
    }

    Dispatch output;
    output.kind = PassKind::output;
    plan.dispatches.push_back(output);

    plan.valid = true;
    return plan;
}

namespace {

DecodedPicture MakePicture(uint16_t widthMbs, uint16_t heightMbs, uint8_t kind)
{
    DecodedPicture pic;
    pic.widthMbs = widthMbs;
    pic.heightMbs = heightMbs;
    const size_t count = static_cast<size_t>(widthMbs) * heightMbs;
    pic.mbs.resize(count);
    pic.motion.resize(count);
    for (MbRecord &mb : pic.mbs) {
        mb.kind = kind;
    }
    pic.slices.resize(1);
    return pic;
}

// Every macroblock of the picture, exactly once, from the dispatches of one kind. False when a macroblock
// is missing, is there twice, or the derived address is outside the picture.
bool CoversEveryMacroblockOnce(const PicturePlan &plan, PassKind kind)
{
    std::vector<uint8_t> seen(plan.mbCount, 0);
    for (const Dispatch &d : plan.dispatches) {
        if (d.kind != kind) {
            continue;
        }
        for (uint32_t g = 0; g < d.groups; ++g) {
            const uint32_t mby = d.firstRow + g;
            if (mby >= plan.heightMbs || d.wave < 2u * mby) {
                return false;
            }
            const uint32_t mbx = d.wave - 2u * mby;
            if (mbx >= plan.widthMbs) {
                return false;
            }
            const size_t at = static_cast<size_t>(mby) * plan.widthMbs + mbx;
            if (seen[at]) {
                return false;
            }
            seen[at] = 1;
        }
    }
    for (const uint8_t s : seen) {
        if (!s) {
            return false;
        }
    }
    return true;
}

unsigned CountOf(const PicturePlan &plan, PassKind kind)
{
    unsigned n = 0;
    for (const Dispatch &d : plan.dispatches) {
        if (d.kind == kind) {
            ++n;
        }
    }
    return n;
}

// The order the command stream needs: every inter dispatch, then every intra dispatch, then every
// deblocking dispatch, then one output dispatch last. Each of the two anti-diagonal passes goes up.
bool InOrder(const PicturePlan &plan)
{
    int stage = 0;
    uint32_t previousWave = 0;
    bool first = true;
    for (const Dispatch &d : plan.dispatches) {
        int next = 0;
        switch (d.kind) {
        case PassKind::inter: next = 0; break;
        case PassKind::intra: next = 1; break;
        case PassKind::deblock: next = 2; break;
        case PassKind::output: next = 3; break;
        }
        if (next < stage) {
            return false;
        }
        if (next != stage) {
            stage = next;
            first = true;
        }
        if ((d.kind == PassKind::intra || d.kind == PassKind::deblock) && !first && d.wave <= previousWave) {
            return false;
        }
        previousWave = d.wave;
        first = false;
    }
    return !plan.dispatches.empty() && plan.dispatches.back().kind == PassKind::output;
}

} // namespace

unsigned PassPlanSelfTest()
{
    unsigned failures = 0;

    // A picture of inter macroblocks only: one inter dispatch, no intra dispatch, one deblocking dispatch
    // for each anti-diagonal that holds a macroblock, and the output last. 3x2 has 3 + 2 * 2 - 2 = 5
    // anti-diagonals and every one of them holds a macroblock.
    {
        const PicturePlan plan = PlanPicture(MakePicture(3, 2, kMbInter));
        if (!plan.valid || plan.mbCount != 6 || plan.waves != 5) ++failures;
        if (plan.interMbs != 6 || plan.intraMbs || plan.pcmMbs || plan.concealedMbs) ++failures;
        if (CountOf(plan, PassKind::inter) != 1 || CountOf(plan, PassKind::intra) != 0 ||
            CountOf(plan, PassKind::deblock) != 5 || CountOf(plan, PassKind::output) != 1) ++failures;
        if (plan.dispatches.size() != 7) ++failures;
        if (!InOrder(plan)) ++failures;
        if (!CoversEveryMacroblockOnce(plan, PassKind::deblock)) ++failures;
        // The inter dispatch is the whole picture in raster order.
        if (plan.dispatches[0].groups != 6 || plan.dispatches[0].wave || plan.dispatches[0].firstRow) ++failures;
    }

    // A picture of intra macroblocks only: no inter dispatch, and one intra dispatch for each
    // anti-diagonal. The intra dispatches cover every macroblock exactly once, as the deblocking ones do.
    {
        const PicturePlan plan = PlanPicture(MakePicture(3, 2, kMbIntra4x4));
        if (!plan.valid || plan.intraMbs != 6 || plan.interMbs) ++failures;
        if (CountOf(plan, PassKind::inter) != 0 || CountOf(plan, PassKind::intra) != 5 ||
            CountOf(plan, PassKind::deblock) != 5) ++failures;
        if (plan.dispatches.size() != 11) ++failures;
        if (!InOrder(plan)) ++failures;
        if (!CoversEveryMacroblockOnce(plan, PassKind::intra)) ++failures;
        if (!CoversEveryMacroblockOnce(plan, PassKind::deblock)) ++failures;
    }

    // One intra macroblock in a picture of inter macroblocks gives exactly one intra dispatch, the one of
    // its own anti-diagonal. This is the control of the rule that an anti-diagonal without intra work is
    // left out: a planner that dispatched every anti-diagonal gives 5 here, and one that dispatched none
    // gives 0. Macroblock (1, 1) of a 3x2 picture has t = 1 + 2 * 1 = 3.
    {
        DecodedPicture pic = MakePicture(3, 2, kMbInter);
        pic.mbs[1 * 3 + 1].kind = kMbIntra8x8;
        const PicturePlan plan = PlanPicture(pic);
        if (plan.interMbs != 5 || plan.intraMbs != 1) ++failures;
        if (CountOf(plan, PassKind::intra) != 1) ++failures;
        if (plan.dispatches.size() != 8) ++failures;
        if (!InOrder(plan)) ++failures;
        const Dispatch *intra = nullptr;
        for (const Dispatch &d : plan.dispatches) {
            if (d.kind == PassKind::intra) {
                intra = &d;
            }
        }
        if (!intra || intra->wave != 3 || intra->firstRow != 1 || intra->groups != 1) ++failures;
    }

    // I_PCM and a concealed macroblock belong to the intra pass as well: both put samples into the
    // reconstruction without reading a reference picture.
    {
        DecodedPicture pcm = MakePicture(3, 2, kMbInter);
        pcm.mbs[0].kind = kMbIntraPcm;
        const PicturePlan pcmPlan = PlanPicture(pcm);
        if (pcmPlan.pcmMbs != 1 || pcmPlan.intraMbs || CountOf(pcmPlan, PassKind::intra) != 1) ++failures;
        DecodedPicture hidden = MakePicture(3, 2, kMbInter);
        hidden.mbs[0].kind = kMbConcealed;
        const PicturePlan hiddenPlan = PlanPicture(hidden);
        if (hiddenPlan.concealedMbs != 1 || CountOf(hiddenPlan, PassKind::intra) != 1) ++failures;
        // The counters always add up to the whole picture.
        if (pcmPlan.interMbs + pcmPlan.intraMbs + pcmPlan.pcmMbs + pcmPlan.concealedMbs != pcmPlan.mbCount)
            ++failures;
    }

    // The anti-diagonal arithmetic over picture shapes, square and not, down to one macroblock and up to
    // 1920x1088. Every macroblock in exactly one dispatch of each anti-diagonal pass.
    {
        const uint16_t sizes[][2] = {{1, 1}, {1, 4}, {4, 1}, {2, 3}, {3, 2}, {5, 4}, {16, 9}, {120, 68}};
        for (const auto &wh : sizes) {
            const PicturePlan plan = PlanPicture(MakePicture(wh[0], wh[1], kMbIntra4x4));
            if (!plan.valid) ++failures;
            if (plan.waves != uint32_t(wh[0]) + 2u * wh[1] - 2u) ++failures;
            if (!InOrder(plan)) ++failures;
            if (!CoversEveryMacroblockOnce(plan, PassKind::intra)) ++failures;
            if (!CoversEveryMacroblockOnce(plan, PassKind::deblock)) ++failures;
        }
    }

    // The upload layout: every offset a multiple of 16, the arrays in order and each one inside the
    // buffer. The coefficient and weight arrays are given sizes that are not multiples of 16, so the
    // rounding is exercised and a planner that forgot it fails the alignment check.
    {
        DecodedPicture pic = MakePicture(3, 2, kMbInter);
        pic.coeffs.resize(10);           // 20 bytes
        pic.pcm.resize(384);             // one I_PCM macroblock
        pic.implicitWeights.resize(33);  // 66 bytes
        const PicturePlan plan = PlanPicture(pic);
        const UploadLayout &u = plan.upload;
        const uint32_t offsets[] = {u.mbs, u.motion, u.coeffs, u.pcm, u.slices, u.implicitWeights};
        for (const uint32_t at : offsets) {
            if (at % 16u) ++failures;
        }
        if (u.bytes % 16u) ++failures;
        for (unsigned i = 1; i < 6; ++i) {
            if (offsets[i] < offsets[i - 1]) ++failures;
        }
        if (u.mbs != 0) ++failures;
        if (u.motion < pic.mbs.size() * sizeof(MbRecord)) ++failures;
        if (u.coeffs < u.motion + pic.motion.size() * sizeof(MbMotion)) ++failures;
        if (u.pcm < u.coeffs + pic.coeffs.size() * sizeof(int16_t)) ++failures;
        if (u.slices < u.pcm + pic.pcm.size()) ++failures;
        if (u.implicitWeights < u.slices + pic.slices.size() * sizeof(SliceRecord)) ++failures;
        if (u.bytes < u.implicitWeights + pic.implicitWeights.size() * sizeof(int16_t)) ++failures;
        // An array of no entries keeps the offset of the one after it, and adds nothing.
        DecodedPicture bare = MakePicture(3, 2, kMbInter);
        const UploadLayout &b = PlanPicture(bare).upload;
        if (b.coeffs != b.pcm || b.pcm != b.slices) ++failures;
    }

    // A picture the back end cannot plan. The caller conceals it instead of dispatching it.
    {
        if (PlanPicture(MakePicture(0, 0, kMbInter)).valid) ++failures;
        if (PlanPicture(MakePicture(3, 0, kMbInter)).valid) ++failures;
        DecodedPicture shortRecords = MakePicture(3, 2, kMbInter);
        shortRecords.mbs.pop_back();
        if (PlanPicture(shortRecords).valid) ++failures;
        DecodedPicture shortMotion = MakePicture(3, 2, kMbInter);
        shortMotion.motion.pop_back();
        if (PlanPicture(shortMotion).valid) ++failures;
        // An invalid plan carries no dispatches, so a caller that ignored `valid` still does no GPU work.
        if (!PlanPicture(shortRecords).dispatches.empty()) ++failures;
        // C-1 Guard B: mbCount > 36864 is rejected.
        if (PlanPicture(MakePicture(193, 192, kMbInter)).valid) ++failures;
        // C-1 Guard B: 64-bit Place() refuses 32-bit wrap (4 GiB) and > 256 MiB ceiling without overflow.
        {
            uint64_t cur = 0;
            uint32_t off = 0;
            // Exact 4 GiB wrap counterexample: 2^31 * 2 bytes = 4 GiB -> must fail, not wrap to 0.
            if (Place(cur, size_t(1) << 31, sizeof(int16_t), off)) ++failures;
            // Exact 256 MiB ceiling succeeds; 256 MiB + 1 byte fails.
            cur = 0;
            if (!Place(cur, kMaxUploadBytes, 1, off) || off != 0 || cur != kMaxUploadBytes) ++failures;
            cur = 0;
            if (Place(cur, size_t(kMaxUploadBytes) + 1u, 1, off)) ++failures;
            // Element-count multiplication overflow (SIZE_MAX / 2 * 4) fails cleanly.
            cur = 0;
            if (Place(cur, SIZE_MAX / 2u, 4, off)) ++failures;
        }
    }

    return failures;
}

} // namespace bc250::h264dec::gpu
