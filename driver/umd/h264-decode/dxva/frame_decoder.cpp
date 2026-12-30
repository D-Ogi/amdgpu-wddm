// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "frame_decoder.h"
#include "picture_params.h"
#include "../cpu/cpu_store.h"
#include "../cpu/row_pipeline.h"
#include "../gpu/upload_export.h"
#include <d3d11.h>
#include <climits>
#include <cstring>
#include <utility>
#include <vector>

namespace bc250::h264dec::dxva {

bool SliceFormFromConfig(uint8_t configBitstreamRaw, SliceForm &out) {
    switch (configBitstreamRaw) {
    case 2: out = SliceForm::shortForm; return true;
    case 1: out = SliceForm::longForm; return true;
    default: return false;
    }
}

uint8_t ConcealSurface(const PictureParams &pp) {
    if (!ValidLog2Limits(pp)) return kNoSurface;
    const int32_t maxFrameNum = int32_t(1u << pp.log2MaxFrameNum);
    uint8_t best = kNoSurface;
    int32_t bestWrap = INT32_MIN;
    for (const RefFrame &r : pp.refs) {
        if (!r.Valid() || r.longTerm || r.nonExisting) continue;
        // Clause 8.2.4.1: a FrameNum above the current frame_num belongs to the previous wrap.
        const int32_t wrap = r.frameNum > pp.frameNum ? int32_t(r.frameNum) - maxFrameNum : int32_t(r.frameNum);
        // The first of two equal values wins, which is the order of the DPB the host gives.
        if (wrap > bestWrap) {
            bestWrap = wrap;
            best = r.surface;
        }
    }
    return best;
}

unsigned FrameDecoderSelfTest() {
    unsigned failures = 0;
    const auto check = [&failures](bool ok) { if (!ok) ++failures; };
    SliceForm form = SliceForm::longForm;
    check(SliceFormFromConfig(2, form) && form == SliceForm::shortForm);
    check(SliceFormFromConfig(1, form) && form == SliceForm::longForm);
    // The neighbours of the two accepted values must be refused.
    check(!SliceFormFromConfig(0, form) && !SliceFormFromConfig(3, form));

    PictureParams pp;
    pp.log2MaxFrameNum = 4; // MaxFrameNum 16
    pp.frameNum = 3;
    check(ConcealSurface(pp) == kNoSurface); // no reference at all
    const auto ref = [](uint8_t surface, uint16_t frameNum) {
        RefFrame r;
        r.surface = surface;
        r.usedTop = r.usedBottom = true;
        r.frameNum = frameNum;
        return r;
    };
    // Frame numbers 2 and 15: 15 is above frame_num 3, so it wraps to -1 and 2 is the most recent.
    pp.refs[0] = ref(9, 15);
    pp.refs[1] = ref(5, 2);
    check(ConcealSurface(pp) == 5);
    // A long-term picture and a non-existing frame never win, however large their number.
    pp.refs[2] = ref(11, 3);
    pp.refs[2].longTerm = true;
    pp.refs[3] = ref(12, 3);
    pp.refs[3].nonExisting = true;
    check(ConcealSurface(pp) == 5);
    // An entry that is not used for reference is not a reference.
    pp.refs[4] = ref(13, 3);
    pp.refs[4].usedTop = pp.refs[4].usedBottom = false;
    check(ConcealSurface(pp) == 5);
    // The one valid short-term frame of the same number as the current picture wins.
    pp.refs[5] = ref(14, 3);
    check(ConcealSurface(pp) == 14);
    // Out-of-range log2 limits are refused cleanly without undefined shift counts.
    for (const uint8_t badLog2 : {uint8_t(3), uint8_t(17), uint8_t(32), uint8_t(255)}) {
        PictureParams bad = pp;
        bad.log2MaxFrameNum = badLog2;
        check(ConcealSurface(bad) == kNoSurface);
        bad = pp;
        bad.log2MaxPocLsb = badLog2;
        check(ConcealSurface(bad) == kNoSurface);
    }
    // M-3: FrameDecoder::Cancel() is safe on an uninitialized decoder and keeps InFrame() false.
    {
        FrameDecoder fd;
        check(!fd.InFrame());
        fd.Cancel();
        check(!fd.InFrame());
    }
    return failures;
}

namespace {
template <typename T> void ReleaseCom(T *&p) {
    if (p) p->Release();
    p = nullptr;
}
constexpr unsigned kKinds = 4;
} // namespace

struct FrameDecoder::Impl {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *deferred = nullptr;
    // Declared after the deferred context, so it is destroyed first and releases what it holds while
    // the context is still alive.
    gpu::UploadExport exporter;
    PictureDecoder syntax;
    cpu::CpuPictureStore store;
    cpu::RowPipeline pipeline;
    uint16_t widthMbs = 0, heightMbs = 0;
    unsigned surfaces = 0;
    SliceForm form = SliceForm::shortForm;
    // Compact co-located motion records per reference surface, for B-slice direct prediction.
    // Staging buffers are only swapped into slot `current` after ExecuteCommandList succeeds.
    std::vector<CompactRefMotion> colMotion;
    CompactRefMotion stagingColMotion;

    bool inFrame = false;
    unsigned current = 0;
    bool have[kKinds] = {};
    std::vector<uint8_t> bytes[kKinds];

    ~Impl() {
        pipeline.Shutdown();
        ReleaseCom(deferred);
        ReleaseCom(device);
    }
    void Clear() {
        inFrame = false;
        for (unsigned k = 0; k < kKinds; ++k) {
            have[k] = false;
            bytes[k].clear();
        }
    }
};

FrameDecoder::FrameDecoder() : m_impl(new Impl) {}
FrameDecoder::~FrameDecoder() = default;

bool FrameDecoder::InFrame() const { return m_impl->inFrame; }
void FrameDecoder::Cancel() { m_impl->Clear(); }

bool FrameDecoder::Initialize(ID3D11Device *device, uint16_t widthMbs, uint16_t heightMbs, unsigned surfaces,
                              SliceForm form, std::string &error) {
    Impl &d = *m_impl;
    if (d.device) { error = "the decoder is already initialized"; return false; }
    if (!device) { error = "the decoder needs a device"; return false; }
    if (!surfaces || surfaces > cpu::kMaxSlots) {
        error = "the output array must hold 1 to 128 surfaces";
        return false;
    }
    if (!d.store.Configure(widthMbs, heightMbs)) {
        error = "the picture dimensions are out of range";
        return false;
    }
    if (FAILED(device->CreateDeferredContext(0, &d.deferred))) {
        d.store.Clear();
        error = "CreateDeferredContext failed";
        return false;
    }
    if (!d.exporter.Initialize(device, uint32_t(widthMbs) * 16u, uint32_t(heightMbs) * 16u, error)) {
        ReleaseCom(d.deferred);
        d.store.Clear();
        return false;
    }
    device->AddRef();
    d.device = device;
    d.widthMbs = widthMbs;
    d.heightMbs = heightMbs;
    d.surfaces = surfaces;
    d.form = form;
    d.colMotion.assign(surfaces, {});
    return true;
}

bool FrameDecoder::Begin(unsigned surface, std::string &error) {
    Impl &d = *m_impl;
    d.Clear();
    if (!d.device) { error = "the decoder is not initialized"; return false; }
    if (surface >= d.surfaces) { error = "the output surface is outside the array"; return false; }
    d.inFrame = true;
    d.current = surface;
    return true;
}

bool FrameDecoder::Submit(BufferKind kind, const void *bytes, uint32_t size, std::string &error) {
    Impl &d = *m_impl;
    const unsigned k = unsigned(kind);
    if (!d.inFrame) { error = "a buffer outside a frame"; return false; }
    if (k >= kKinds) { error = "a buffer of an unknown kind"; return false; }
    if (d.have[k]) { error = "a second buffer of the same kind in one frame"; return false; }
    if (size && !bytes) { error = "a buffer without bytes"; return false; }
    d.bytes[k].assign(static_cast<const uint8_t *>(bytes), static_cast<const uint8_t *>(bytes) + size);
    d.have[k] = true;
    return true;
}

namespace {
// The slices of the frame. The two forms start with the same three fields, and the decoder parses the
// header from the bits either way, so only the stride differs.
template <typename Slice>
void CollectSlices(const std::vector<uint8_t> &control, const std::vector<uint8_t> &bitstream,
                   size_t maxSlices, std::vector<SliceNal> &nals, FrameResult &result) {
    const size_t count = control.size() / sizeof(Slice);
    const size_t limit = count < maxSlices ? count : maxSlices;
    if (count > maxSlices) {
        const size_t excess = count - maxSlices;
        const uint32_t room = UINT32_MAX - result.badSlices;
        result.badSlices += static_cast<uint32_t>(excess > room ? room : excess);
    }
    for (size_t i = 0; i < limit; ++i) {
        Slice s;
        std::memcpy(&s, control.data() + i * sizeof(Slice), sizeof(Slice));
        const SliceLocation at = ToSliceLocation(s, bitstream.data(), uint32_t(bitstream.size()));
        if (at.Valid()) nals.push_back(at.nal);
        else ++result.badSlices;
    }
}
} // namespace

bool FrameDecoder::End(ID3D11DeviceContext *immediate, const gpu::Nv12Planes &planes, FrameResult &result,
                       std::string &error) {
    Impl &d = *m_impl;
    result = FrameResult{};
    struct EndOfFrame {
        Impl &d;
        ~EndOfFrame() { d.Clear(); }
    } end{d};
    if (!d.inFrame) { error = "EndFrame without BeginFrame"; return false; }
    if (!immediate || !planes.luma || !planes.chroma) { error = "EndFrame needs a context and two plane views"; return false; }
    const auto &ppBytes = d.bytes[unsigned(BufferKind::pictureParams)];
    if (!d.have[unsigned(BufferKind::pictureParams)] || ppBytes.size() < sizeof(DXVA_PicParams_H264)) {
        error = "the frame has no complete picture parameters";
        return false;
    }
    if (!d.have[unsigned(BufferKind::sliceControl)] || !d.have[unsigned(BufferKind::bitstream)]) {
        error = "the frame has no slice control or no bitstream";
        return false;
    }
    DXVA_PicParams_H264 dxvaPp;
    std::memcpy(&dxvaPp, ppBytes.data(), sizeof(dxvaPp));
    const PictureParams pp = ToPictureParams(dxvaPp);
    if (pp.widthMbs != d.widthMbs || pp.heightMbs != d.heightMbs) {
        error = "the picture size differs from the size of the decoder";
        return false;
    }
    // The surface index of the current picture names the slice of the output view. The references use
    // the same indices, so a picture whose own index disagrees with its view would decode against the
    // wrong pictures.
    if (pp.currSurface != d.current) {
        error = "CurrPic names another surface than the output view";
        return false;
    }

    ScalingLists scaling = ScalingLists::Flat();
    const auto &qBytes = d.bytes[unsigned(BufferKind::qmatrix)];
    if (d.have[unsigned(BufferKind::qmatrix)]) {
        if (qBytes.size() < sizeof(DXVA_Qmatrix_H264)) { error = "the quantization matrix buffer is short"; return false; }
        DXVA_Qmatrix_H264 q;
        std::memcpy(&q, qBytes.data(), sizeof(q));
        scaling = ToScalingLists(q);
    }

    std::vector<SliceNal> nals;
    const auto &control = d.bytes[unsigned(BufferKind::sliceControl)];
    const auto &bitstream = d.bytes[unsigned(BufferKind::bitstream)];
    const size_t maxSlices = pp.MbCount();
    if (d.form == SliceForm::shortForm)
        CollectSlices<DXVA_Slice_H264_Short>(control, bitstream, maxSlices, nals, result);
    else
        CollectSlices<DXVA_Slice_H264_Long>(control, bitstream, maxSlices, nals, result);
    result.slices = uint32_t(nals.size());

    CompactReferenceMotion refMotion{};
    for (const RefFrame &r : pp.refs) {
        if (!r.Valid() || r.nonExisting || r.surface >= d.surfaces || r.surface == d.current) continue;
        if (!d.colMotion[r.surface].mbs.empty()) refMotion.bySurface[r.surface] = &d.colMotion[r.surface];
    }

    const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
    d.store.FillRefTable(refPtrs);
    for (unsigned s = d.surfaces; s < cpu::kMaxSlots; ++s) refPtrs[s] = nullptr;
    // A picture never references its own slot while being reconstructed.
    refPtrs[d.current] = nullptr;

    const uint8_t conceal = ConcealSurface(pp);
    const cpu::CpuPicture *concealRef =
        (conceal != kNoSurface && conceal < d.surfaces && conceal != d.current) ? d.store.Slot(conceal) : nullptr;
    cpu::CpuPicture *staging = d.store.Staging();
    if (!staging || !d.pipeline.BeginPicture(d.widthMbs, d.heightMbs, refPtrs, d.surfaces, concealRef, *staging)) {
        error = "failed to prepare CPU reconstruction staging buffer";
        return false;
    }

    PictureRowSummary summary{};
    result.status = d.syntax.DecodeRows(pp, scaling, refMotion, nals.data(), nals.size(),
                                        d.pipeline, &d.stagingColMotion, summary);
    result.reason = d.syntax.LastReason();
    result.concealedMbs = summary.concealedMbs;
    if (result.status == PictureStatus::invalid) {
        d.pipeline.AbortPicture();
        error = "the picture parameters are not usable";
        return false;
    }
    if (!d.pipeline.EndPicture()) {
        error = "CPU reconstruction failed";
        return false;
    }

    // Upload on the immediate context (zero deferred shadow allocation/copy, touches no pipeline
    // state), then record only the single CSUploadExport dispatch on the deferred context so
    // ExecuteCommandList(..., TRUE) preserves the application's immediate-context state.
    const bool uploaded = d.exporter.Upload(immediate, *staging, error);
    const bool recorded = uploaded && d.exporter.Dispatch(d.deferred, planes, error);
    // The command list is finished in every case, so that the deferred context starts the next frame
    // empty. Only a complete recording runs.
    ID3D11CommandList *list = nullptr;
    const HRESULT finished = d.deferred->FinishCommandList(FALSE, &list);
    if (recorded && SUCCEEDED(finished)) immediate->ExecuteCommandList(list, TRUE);
    if (FAILED(finished)) d.deferred->ClearState();
    ReleaseCom(list);
    if (!recorded) return false;
    if (FAILED(finished)) { error = "FinishCommandList failed"; return false; }

    // Commit staging picture and co-located motion only after ExecuteCommandList succeeds.
    if (!d.store.CommitStagingToSlot(d.current)) {
        error = "failed to commit staging picture to DPB slot";
        return false;
    }
    if (pp.refPic) std::swap(d.colMotion[d.current], d.stagingColMotion);
    else d.colMotion[d.current].Clear();
    return true;
}

} // namespace bc250::h264dec::dxva
