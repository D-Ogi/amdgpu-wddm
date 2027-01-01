// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The host test of the H.264 decoder: the syntax library, the CPU reference reconstruction, and the GPU
// passes measured against it.
//
//   h264dec_host --selftest
//   h264dec_host --decode stream.264 [--ref ref.yuv] [--out out.yuv] [--gpu]
//
// --decode writes the pictures in output order as planar 4:2:0. With --ref it compares each picture with the
// same picture of a reference decode, byte by byte, and names the first macroblock that differs. The exit code
// is 0 only when every picture decodes without concealment and matches, 3 when the stream uses a feature that
// the decoder does not decode yet, and 1 for every other failure.
//
// --gpu reconstructs each picture a second time with the compute passes of gpu/ and compares the two, which
// is the gate of that back end. A picture that needs a pass the GPU does not have yet is counted apart, so
// the gate measures what exists without the rest of the work hiding it.
#include "../syntax/bitreader.h"
#include "../syntax/cabac_reader.h"
#include "../../h264/cabac_tables.h"
#include "../syntax/cavlc.h"
#include "../syntax/picture_decoder.h"
#include "../syntax/scaling.h"
#include "../gpu/d3d11_executor.h"
#include "../gpu/decoder.h"
#include "../dxva/frame_decoder.h"
#include "../dxva/picture_params.h"
#include "../gpu/passes.h"
#include "dxva_frames.h"
#include "cpu_gate.h"
#include "gpu_gate.h"
#include "host_model.h"
#include "decoder_bounds.h"
#include "fuzz_corrupt.h"
#include "nv12_target.h"
#include "upload_export_gate.h"
#include "../cpu/cpu_store.h"
#include "../cpu/row_pipeline.h"
#include "../cpu/row_reconstructor.h"
#include "../gpu/pass_runner.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace bc250::h264dec;

namespace {

bool ReadFile(const char *path, std::vector<uint8_t> &out) {
    FILE *f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}

// Exercises CabacRegState directly without per-bin BitReader synchronisation over the full
// size/alignment matrix and across an I_PCM restart.
bool CabacRegWindowTest() {
    using namespace bc250h264;
    uint8_t bytes[512];
    uint32_t seed = 131;
    auto random = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (unsigned size = 0; size <= 96; ++size) for (unsigned start = 0; start < 8; ++start) {
        for (auto &v : bytes) v = uint8_t(random() >> 24);
        BitReader slow(bytes, size), fast(bytes, size);
        slow.Skip(start);
        fast.Skip(start);
        const unsigned t = size & 3, qp = (size + start) % 52;
        unsigned range = 510, offset = slow.Bits(9);
        CabacRegState reg;
        const bool ok = reg.InitFromBitReader(fast);
        if (ok != (!slow.Error() && offset < 510)) return false;
        if (!ok) {
            reg.SyncToBitReader(fast);
            if (fast.Position() != slow.Position() || !reg.Error()) return false;
            continue;
        }
        uint8_t states[32], state[32], mps[32];
        for (unsigned i = 0; i < 32; ++i) {
            const auto &mn = kCabacInitMN[i][t];
            int value = ((mn[0] * int(qp)) >> 4) + mn[1];
            value = value < 1 ? 1 : value > 126 ? 126 : value;
            state[i] = uint8_t(value < 64 ? 63 - value : value - 64);
            mps[i] = uint8_t(value >= 64);
            states[i] = uint8_t((state[i] << 1) | mps[i]);
        }
        auto normalize = [&] {
            while (range < 256) {
                range *= 2;
                offset = 2 * offset + slow.Bit();
            }
        };
        for (unsigned n = 0; n < 4096 && !slow.Error(); ++n) {
            const unsigned r = random() >> 16;
            if (!(r & 15)) {
                range -= 2;
                const bool end = offset >= range;
                if (reg.Terminate() != unsigned(end)) return false;
                if (end) {
                    if (reg.Error() != slow.Error()) return false;
                    break;
                }
                normalize();
            } else if (!(r & 3)) {
                offset = 2 * offset + slow.Bit();
                if (reg.Bypass() != unsigned(offset >= range)) return false;
                if (offset >= range) offset -= range;
            } else {
                const unsigned i = (r >> 4) & 31;
                const unsigned lps = kRangeTabLps[state[i]][(range >> 6) & 3];
                range -= lps;
                if (reg.Decision(states, i) != (mps[i] ^ unsigned(offset >= range))) return false;
                if (offset < range) state[i] = kTransIdxMps[state[i]];
                else {
                    offset -= range;
                    range = lps;
                    if (!state[i]) mps[i] ^= 1;
                    state[i] = kTransIdxLps[state[i]];
                }
                normalize();
            }
            if (reg.Error() != slow.Error()) return false;
        }
        reg.SyncToBitReader(fast);
        if (fast.Position() != slow.Position() || fast.Error() != slow.Error()) return false;
    }

    for (unsigned bit = 0; bit < 2; ++bit) {
        memset(bytes, 0, sizeof(bytes));
        bytes[387] = uint8_t(bit << 6);
        BitReader r(bytes, sizeof(bytes));
        CabacRegState reg;
        if (!reg.InitFromBitReader(r) || reg.Bypass()) return false;
        reg.SyncToBitReader(r);
        r.AlignToByte();
        r.Skip(384 * 8);
        if (!reg.InitFromBitReader(r)) return false;
        for (unsigned i = 0; i < 9; ++i) if (reg.Bypass()) return false;
        if (reg.Bypass() != bit || reg.Error()) return false;
        reg.SyncToBitReader(r);
        if (r.Error() || r.Position() != 386 * 8 + 19) return false;
    }
    return true;
}

// Verifies CompactColMotionAdapter::Fetch() fails closed on out-of-range ColMbCompact::kind
// and out-of-bounds fullIdx during B-slice direct/skip co-located motion fetches.
bool CompactColMotionBoundsTest() {
    PictureParams bp;
    bp.widthMbs = 2;
    bp.heightMbs = 1;
    bp.log2MaxFrameNum = 4;
    bp.picOrderCntType = 2;
    bp.currPoc[0] = bp.currPoc[1] = 2;
    bp.refs[0].surface = 0;
    bp.refs[0].usedTop = bp.refs[0].usedBottom = true;
    bp.refs[0].frameNum = 0;
    bp.refs[0].poc[0] = bp.refs[0].poc[1] = 0;
    bp.refs[1].surface = 1;
    bp.refs[1].usedTop = bp.refs[1].usedBottom = true;
    bp.refs[1].frameNum = 1;
    bp.refs[1].poc[0] = bp.refs[1].poc[1] = 4;

    tests::detail::BitWriter w;
    w.Ue(0);      // first_mb_in_slice
    w.Ue(1);      // slice_type = B
    w.Ue(0);      // pic_parameter_set_id
    w.Bits(0, 4); // frame_num
    w.Bit(1);     // direct_spatial_mv_pred_flag
    w.Bit(0);     // num_ref_idx_active_override_flag
    w.Bit(0);     // ref_pic_list_modification_flag_l0
    w.Bit(0);     // ref_pic_list_modification_flag_l1
    w.Se(0);      // slice_qp_delta
    w.Ue(2);      // mb_skip_run = 2 (both MBs are B_Skip)
    w.FinishRbsp();
    std::vector<uint8_t> nal;
    nal.push_back(0x01); // non-IDR slice, nal_ref_idc = 0
    nal.insert(nal.end(), w.bytes.begin(), w.bytes.end());
    const SliceNal slice{nal.data(), uint32_t(nal.size())};

    struct TestRowSink final : RowSinkInterface {
        MbRowPacket pkt;
        uint32_t committedMbs = 0;
        void OnSliceHeader(const SliceRecord &, const int16_t *, size_t) override {}
        MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) override {
            pkt.Reset(mby, widthMbs, startX);
            return pkt;
        }
        void CommitRow(MbRowPacket &p) override {
            committedMbs += uint32_t(p.mbEnd) - uint32_t(p.mbStart);
        }
    };

    auto run = [&](const CompactRefMotion &colPic, PictureStatus &st, PictureRowSummary &sum,
                   uint32_t &committed, std::string &reason) {
        PictureDecoder dec;
        CompactReferenceMotion rm{};
        rm.bySurface[1] = &colPic;
        TestRowSink sink;
        st = dec.DecodeRows(bp, ScalingLists::Flat(), rm, &slice, 1, sink, nullptr, sum);
        committed = sink.committedMbs;
        reason = dec.LastReason();
    };

    // Corrupt kind (kColFull + 1) with an in-range fullIdx must still fail closed.
    {
        CompactRefMotion col;
        col.Reset(2);
        col.full.push_back(ColMbFull{});
        col.mbs[0].kind = static_cast<uint8_t>(kColFull + 1);
        col.mbs[0].fullIdx = 0;
        PictureStatus st = PictureStatus::ok;
        PictureRowSummary sum{};
        uint32_t committed = 0;
        std::string reason;
        run(col, st, sum, committed, reason);
        if (st != PictureStatus::concealed || sum.decodedSlices != 0 || sum.failedSlices != 1 ||
            sum.concealedMbs != 2 || committed != 0 || reason != "reference motion size")
            return false;
    }

    // Corrupt kind (0xFF) with an empty full table and out-of-bounds fullIdx must fail closed
    // before Read() can index full[].
    {
        CompactRefMotion col;
        col.Reset(2);
        col.mbs[0].kind = 0xFFu;
        col.mbs[0].fullIdx = 0x12345678u;
        PictureStatus st = PictureStatus::ok;
        PictureRowSummary sum{};
        uint32_t committed = 0;
        std::string reason;
        run(col, st, sum, committed, reason);
        if (st != PictureStatus::concealed || sum.decodedSlices != 0 || sum.failedSlices != 1 ||
            sum.concealedMbs != 2 || committed != 0 || reason != "reference motion size")
            return false;
    }

    // Valid kColFull with out-of-bounds fullIdx (== full.size()) must fail closed.
    {
        CompactRefMotion col;
        col.Reset(2);
        col.full.push_back(ColMbFull{});
        col.mbs[0].kind = kColFull;
        col.mbs[0].fullIdx = 1;
        PictureStatus st = PictureStatus::ok;
        PictureRowSummary sum{};
        uint32_t committed = 0;
        std::string reason;
        run(col, st, sum, committed, reason);
        if (st != PictureStatus::concealed || sum.decodedSlices != 0 || sum.failedSlices != 1 ||
            sum.concealedMbs != 2 || committed != 0 || reason != "reference motion size")
            return false;
    }

    // Positive control: valid kColUniform and kColFull entries decode cleanly on row 0.
    {
        CompactRefMotion col;
        col.Reset(2);
        ColMbFull cf{};
        for (unsigned q = 0; q < 4; ++q) {
            cf.refIdx[q] = 0;
            cf.refSurface[q] = 0;
        }
        col.full.push_back(cf);
        col.mbs[0].kind = kColUniform;
        col.mbs[0].refSurface = 0;
        col.mbs[0].refIdx = 0;
        col.mbs[0].u.mvx = 0;
        col.mbs[0].u.mvy = 0;
        col.mbs[1].kind = kColFull;
        col.mbs[1].fullIdx = 0;
        PictureStatus st = PictureStatus::invalid;
        PictureRowSummary sum{};
        uint32_t committed = 0;
        std::string reason;
        run(col, st, sum, committed, reason);
        if (st != PictureStatus::ok || sum.decodedSlices != 1 || sum.failedSlices != 0 ||
            sum.concealedMbs != 0 || committed != 2 || !reason.empty())
            return false;
    }

    return true;
}

struct GpuEventWaitResult {
    bool ok = false;
    HRESULT hr = E_FAIL;
    unsigned polls = 0;
    std::string error;
};

constexpr uint64_t kBenchE2eSyncTimeoutMs = 5000u;

// Polls a D3D11 event query with a monotonic deadline and CPU backoff so a stalled GPU never hangs
// or burns a core indefinitely. pollFn(BOOL &ready) returns the GetData HRESULT; nowMsFn() returns
// monotonic milliseconds; yieldFn(unsigned polls) yields the CPU between polls.
template <typename PollFn, typename NowMsFn, typename YieldFn>
GpuEventWaitResult PollGpuEventQuery(PollFn &&pollFn, NowMsFn &&nowMsFn, YieldFn &&yieldFn,
                                     uint64_t timeoutMs, ID3D11Device *device = nullptr) {
    GpuEventWaitResult res{};
    const uint64_t startMs = nowMsFn();
    for (;;) {
        BOOL ready = FALSE;
        const HRESULT hr = pollFn(ready);
        ++res.polls;
        if (hr == S_OK && ready) {
            res.ok = true;
            res.hr = S_OK;
            return res;
        }
        if (FAILED(hr)) {
            res.hr = hr;
            char msg[192] = {};
            if (device) {
                const HRESULT removed = device->GetDeviceRemovedReason();
                snprintf(msg, sizeof(msg),
                         "GPU event query GetData failed (hr=0x%08lX, deviceRemovedReason=0x%08lX)",
                         static_cast<unsigned long>(hr), static_cast<unsigned long>(removed));
            } else {
                snprintf(msg, sizeof(msg), "GPU event query GetData failed (hr=0x%08lX)",
                         static_cast<unsigned long>(hr));
            }
            res.error = msg;
            return res;
        }
        if (hr != S_FALSE && hr != S_OK) {
            res.hr = E_UNEXPECTED;
            char msg[192] = {};
            snprintf(msg, sizeof(msg), "GPU event query GetData returned unexpected hr=0x%08lX",
                     static_cast<unsigned long>(hr));
            res.error = msg;
            return res;
        }
        const uint64_t nowMs = nowMsFn();
        const uint64_t elapsedMs = (nowMs >= startMs) ? (nowMs - startMs) : 0u;
        if (elapsedMs >= timeoutMs) {
            res.hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
            char msg[224] = {};
            if (device) {
                const HRESULT removed = device->GetDeviceRemovedReason();
                snprintf(msg, sizeof(msg),
                         "GPU event query timed out after %llu ms (polls=%u, deviceRemovedReason=0x%08lX)",
                         static_cast<unsigned long long>(elapsedMs), res.polls,
                         static_cast<unsigned long>(removed));
            } else {
                snprintf(msg, sizeof(msg),
                         "GPU event query timed out after %llu ms (polls=%u)",
                         static_cast<unsigned long long>(elapsedMs), res.polls);
            }
            res.error = msg;
            return res;
        }
        yieldFn(res.polls);
    }
}

uint64_t MonotonicNowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

void YieldGpuEventPoll(unsigned polls) {
    if (polls < 32u) SwitchToThread();
    else Sleep(1);
}

GpuEventWaitResult WaitForD3D11EventQuery(ID3D11Device *device, ID3D11DeviceContext *ctx,
                                          ID3D11Query *eventQuery,
                                          uint64_t timeoutMs = kBenchE2eSyncTimeoutMs) {
    if (!ctx || !eventQuery) {
        GpuEventWaitResult res{};
        res.hr = E_INVALIDARG;
        res.error = "GPU event query wait called with null context or query";
        return res;
    }
    auto pollFn = [&](BOOL &ready) -> HRESULT {
        return ctx->GetData(eventQuery, &ready, sizeof(ready), 0);
    };
    return PollGpuEventQuery(pollFn, MonotonicNowMs, YieldGpuEventPoll, timeoutMs, device);
}

// Verifies bounded polling, CPU backoff, immediate error reporting, and normal completion of
// PollGpuEventQuery / WaitForD3D11EventQuery.
bool GpuEventWaitSelfTest() {
    // 1. Indefinite S_FALSE with real monotonic clock and CPU backoff: exits cleanly around 20 ms
    //    with WAIT_TIMEOUT instead of hanging or spinning indefinitely.
    {
        unsigned yields = 0;
        const auto t0 = std::chrono::steady_clock::now();
        const GpuEventWaitResult r = PollGpuEventQuery(
            [](BOOL &) -> HRESULT { return S_FALSE; },
            MonotonicNowMs,
            [&](unsigned polls) {
                ++yields;
                YieldGpuEventPoll(polls);
            },
            20u);
        const double elapsedMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (r.ok || r.hr != HRESULT_FROM_WIN32(WAIT_TIMEOUT) || r.polls == 0u || yields == 0u ||
            r.error.find("timed out") == std::string::npos || elapsedMs < 15.0 || elapsedMs > 1000.0)
            return false;
    }

    // 2. Indefinite S_OK with ready == FALSE must not falsely succeed; must time out deterministically.
    {
        uint64_t fakeMs = 1000u;
        const GpuEventWaitResult r = PollGpuEventQuery(
            [](BOOL &ready) -> HRESULT {
                ready = FALSE;
                return S_OK;
            },
            [&]() -> uint64_t { return fakeMs; },
            [&](unsigned) { fakeMs += 5u; },
            20u);
        if (r.ok || r.hr != HRESULT_FROM_WIN32(WAIT_TIMEOUT) || r.polls != 5u) return false;
    }

    // 3. DXGI_ERROR_DEVICE_REMOVED fails immediately on the first poll with explicit HRESULT.
    {
        unsigned yields = 0;
        const GpuEventWaitResult r = PollGpuEventQuery(
            [](BOOL &) -> HRESULT { return DXGI_ERROR_DEVICE_REMOVED; },
            MonotonicNowMs,
            [&](unsigned) { ++yields; },
            5000u);
        if (r.ok || r.hr != DXGI_ERROR_DEVICE_REMOVED || r.polls != 1u || yields != 0u ||
            r.error.find("887A0005") == std::string::npos)
            return false;
    }

    // 4. S_FALSE x3 followed by S_OK with ready == TRUE succeeds on the 4th poll.
    {
        unsigned calls = 0, yields = 0;
        uint64_t fakeMs = 0;
        const GpuEventWaitResult r = PollGpuEventQuery(
            [&](BOOL &ready) -> HRESULT {
                if (++calls <= 3u) return S_FALSE;
                ready = TRUE;
                return S_OK;
            },
            [&]() -> uint64_t { return fakeMs; },
            [&](unsigned) {
                ++yields;
                fakeMs += 1u;
            },
            5000u);
        if (!r.ok || r.hr != S_OK || r.polls != 4u || yields != 3u || !r.error.empty()) return false;
    }

    // 5. Real WARP D3D11 event query end-to-end + deviceRemovedReason diagnostic + null guard.
    {
        const GpuEventWaitResult nullRes = WaitForD3D11EventQuery(nullptr, nullptr, nullptr, 20u);
        if (nullRes.ok || nullRes.hr != E_INVALIDARG) return false;

        gpu::D3d11Executor exec;
        std::string err;
        if (!exec.Initialize(true, err)) return false;

        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_EVENT;
        ID3D11Query *q = nullptr;
        if (FAILED(exec.Device()->CreateQuery(&qd, &q)) || !q) return false;
        exec.Context()->End(q);
        exec.Context()->Flush();
        const GpuEventWaitResult live = WaitForD3D11EventQuery(exec.Device(), exec.Context(), q, 5000u);
        q->Release();
        if (!live.ok || live.hr != S_OK || live.polls == 0u) return false;

        const GpuEventWaitResult diag = PollGpuEventQuery(
            [](BOOL &) -> HRESULT { return E_FAIL; },
            MonotonicNowMs,
            [](unsigned) {},
            5000u,
            exec.Device());
        if (diag.ok || diag.hr != E_FAIL || diag.polls != 1u ||
            diag.error.find("deviceRemovedReason=0x") == std::string::npos)
            return false;
    }

    return true;
}

int SelfTest() {
    unsigned failures = 0;
    auto check = [&](bool ok, const char *what) {
        printf("  %-52s %s\n", what, ok ? "pass" : "FAIL");
        if (!ok) ++failures;
    };
    check(tests::DecoderBounds() == 0, "picture, reference motion and crop limits");
    check(CompactColMotionBoundsTest(), "compact co-located motion rejects invalid kind/index");
    check(CavlcSelfTest() == 0, "CAVLC tables decode back to their own entries");
    check(CabacRegWindowTest(), "CABAC register engine, EOF padding and PCM restart");
    check(CabacSelfTest() == 0, "CABAC tables have their known structure");
    check(ScalingSelfTest() == 0, "scaling tables and fall-back rules");
    check(gpu::PassPlanSelfTest() == 0, "the GPU pass plan of a picture");
    check(dxva::DxvaParamsSelfTest() == 0, "the DXVA structures convert to the library's types");
    check(dxva::FrameDecoderSelfTest() == 0, "the slice form and the conceal surface of a DXVA frame");
    check(gpu::PictureStoreSelfTest() == 0, "the picture store refuses a picture that references itself");
    check(tests::CpuReconstructorSelfTest() == 0,
          "AVX2 row reconstructor matches CPU reference byte for byte");
    check(tests::RowPipelineSelfTest() == 0,
          "persistent 2-thread SPSC row pipeline matches reference and aborts cleanly");
    check(tests::UploadExportAndFrameDecoderSelfTest() == 0,
          "4-px/thread NV12 upload export and FrameDecoder cutover");
    check(GpuEventWaitSelfTest(),
          "bounded GPU event query wait (timeout, failure, S_OK)");
    {
        // L-1 / C-1 Guard B: PassRunner refuses null device and invalid picture plan.
        gpu::PassRunner runner;
        std::string err;
        const bool nullRefused = !runner.Initialize(nullptr, err);
        gpu::D3d11Executor exec;
        bool planRefused = false;
        if (exec.Initialize(true, err) && runner.Initialize(exec.Device(), err)) {
            DecodedPicture badPic; // 0x0 invalid plan
            gpu::StoreBindings dummy{};
            planRefused = !runner.Record(badPic, dummy, exec.Context(), err);
            // Re-initialization cleanly resets prior COM objects.
            planRefused = planRefused && runner.Initialize(exec.Device(), err);
        }
        check(nullRefused && planRefused, "PassRunner refuses null device and invalid plan");
    }
    check(tests::FuzzCorrupt(0xB250D03600000003ull, 256) == 0,
          "corrupt-stream fuzz (256 iterations, deterministic)");
    {
        // The byte-equality gate of the GPU passes. It needs a Direct3D 11 device, so it is the one
        // check here that can fail for a reason outside the decoder. It says which.
        std::string report;
        const unsigned bad = gpu::GateSelfTest(report);
        check(bad == 0, "the GPU passes give the same bytes as the CPU reference");
        fputs(report.c_str(), stdout);
    }
    {
        // The largest picture the capabilities allow: 4096 samples is 256 macroblocks, one more than a
        // byte holds. A size that wraps to 0 on the way to the store gives a store of no bytes.
        gpu::D3d11Executor exec;
        gpu::PictureStore store;
        std::string error;
        const uint16_t widthMbs = 256, heightMbs = 2;
        const bool made = exec.Initialize(true, error) &&
                          store.Configure(exec.Device(), widthMbs, heightMbs, 1, error);
        check(made && store.SlotBytes() == 256u * 16u * 2u * 16u * 3u / 2u,
              "the store holds a picture 256 macroblocks wide");
        if (!made) printf("    %s\n", error.c_str());
    }
    {
        // The submission pattern the shell's back end must use. It keeps the application's compute
        // state, which the byte-equality gate above cannot measure: that gate owns its whole device.
        std::string report;
        const unsigned bad = gpu::SubmitPatternSelfTest(report);
        check(bad == 0, "a command list of a deferred context keeps the application's compute state");
        fputs(report.c_str(), stdout);
    }
    {
        // scaling_list(): list 0 present, delta_scale -8 makes nextScale 0 at j = 0, so the default list applies.
        // List 1 present with delta_scale 0 sixteen times: every entry is 8. Bits: 1 000010001 | 1 1x16 | 00000.
        const uint8_t bits[] = {0x84, 0x7F, 0xFF, 0xE0};
        BitReader r(bits, sizeof(bits));
        ScalingMatrixSyntax m;
        const bool ok = ParseScalingMatrix(r, 2, m);
        const ScalingLists s = DeriveScalingLists(m, ScalingMatrixSyntax{});
        check(ok && m.useDefault[0] && !m.useDefault[1] && s.list4x4[0][15] == 42 && s.list4x4[1][0] == 8 &&
                  s.list4x4[1][15] == 8 && s.list4x4[2][0] == 8,
              "scaling_list() syntax and UseDefaultScalingMatrixFlag");
    }
    {
        // ue(v) and se(v) of clause 9.1: 1, 010, 011, 00100 -> 0, 1, 2, 3; then se 010 -> 1, 011 -> -1.
        const uint8_t bits[] = {0xA6, 0x44, 0xC0}; // 1 010 011 00100 | 010 011 | 000000
        BitReader r(bits, sizeof(bits));
        const uint32_t a = r.Ue(), b = r.Ue(), c = r.Ue(), d = r.Ue();
        const int32_t e = r.Se(), f = r.Se();
        check(a == 0 && b == 1 && c == 2 && d == 3 && e == 1 && f == -1 && !r.Error(), "ue(v) and se(v)");
    }
    {
        // Emulation prevention: 00 00 03 01 carries 00 00 01.
        const uint8_t nal[] = {0x65, 0x00, 0x00, 0x03, 0x01, 0x80};
        Rbsp rbsp;
        const bool ok = ExtractRbsp(nal, sizeof(nal), rbsp);
        check(ok && rbsp.nalUnitType == 5 && rbsp.nalRefIdc == 3 && rbsp.bytes.size() == 4 && rbsp.bytes[2] == 0x01,
              "emulation prevention bytes are removed");
    }
    {
        const uint8_t stream[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 4, 5, 0};
        const auto spans = SplitAnnexB(stream, sizeof(stream));
        check(spans.size() == 3 && spans[0].size == 3 && spans[1].size == 2 && spans[2].size == 3,
              "Annex B start codes split the NAL units");
    }
    printf("selftest: %u failure(s)\n", failures);
    return failures ? 1 : 0;
}

// The first sample where two reconstructions of one picture differ, with the record of the macroblock
// that holds it, which says which pass owns it. Both comparisons below report through this.
std::string DescribeDifference(const DecodedPicture &pic, const Frame &cpu, const Frame &out) {
    char line[256] = {};
    for (size_t i = 0; i < cpu.y.size(); ++i)
        if (cpu.y[i] != out.y[i]) {
            const unsigned x = unsigned(i % cpu.width), y = unsigned(i / cpu.width);
            const unsigned mbx = x / 16u, mby = y / 16u;
            const MbRecord &mb = pic.mbs[mby * pic.widthMbs + mbx];
            const MbMotion &mo = pic.motion[mby * pic.widthMbs + mbx];
            snprintf(line, sizeof(line),
                     "luma (%u,%u), macroblock (%u,%u): the CPU has %u, the GPU %u; kind %u, "
                     "flags %u, cbp %u, qpY %u, refIdx %d/%d, mv0 %d,%d",
                     x, y, mbx, mby, cpu.y[i], out.y[i], mb.kind, mb.flags, mb.cbp, mb.qpY,
                     mo.refIdx[0][0], mo.refIdx[1][0], mo.mv[0][0][0], mo.mv[0][0][1]);
            return line;
        }
    for (size_t i = 0; i < cpu.cb.size(); ++i)
        if (cpu.cb[i] != out.cb[i] || cpu.cr[i] != out.cr[i]) {
            const unsigned cw = cpu.width / 2;
            const unsigned x = unsigned(i % cw), y = unsigned(i / cw);
            const unsigned mbx = x / 8u, mby = y / 8u;
            const MbRecord &mb = pic.mbs[mby * pic.widthMbs + mbx];
            snprintf(line, sizeof(line),
                     "chroma (%u,%u), macroblock (%u,%u): Cb CPU %u GPU %u, Cr CPU %u GPU %u; "
                     "kind %u, flags %u, cbp %u",
                     x, y, mbx, mby, cpu.cb[i], out.cb[i], cpu.cr[i], out.cr[i], mb.kind, mb.flags,
                     mb.cbp);
            return line;
        }
    return "the frames differ but no sample does, which cannot happen";
}

bool SameFrame(const Frame &a, const Frame &b) { return a.y == b.y && a.cb == b.cb && a.cr == b.cr; }

// The byte-equality comparison over the pictures of a stream. It reconstructs each picture a second
// time with the GPU passes and compares. A picture that needs a pass the GPU does not have yet is
// counted, not failed, so the gate grows with the passes.
//
// Each picture is on its own here: the reference pictures are uploaded from the Frame objects of the
// CPU reference for every picture. StoreCompare below is the other case, the driver's.
struct GpuCompare {
    gpu::D3d11Executor exec;
    unsigned equal = 0, differed = 0, skipped = 0;
    std::string firstProblem;

    void Picture(const DecodedPicture &pic, const host::PictureSurfaces &surf, const Frame &cpu) {
        if (!surf.reconstructed || surf.unimplemented) return;
        Frame out;
        gpu::Unsupported why = gpu::Unsupported::none;
        std::string error;
        if (!exec.Reconstruct(pic, surf.table, surf.count, surf.conceal, out, why, error)) {
            ++differed;
            if (firstProblem.empty()) firstProblem = "the GPU failed: " + error;
            return;
        }
        if (why != gpu::Unsupported::none) {
            ++skipped;
            return;
        }
        if (SameFrame(out, cpu)) {
            ++equal;
            return;
        }
        ++differed;
        if (firstProblem.empty()) firstProblem = DescribeDifference(pic, cpu, out);
    }
};

// The same comparison with the pictures kept on the GPU, which is what the driver does. One
// gpu::Decoder holds the store for the whole stream: a picture is decoded into the slot of its surface
// and the next pictures read it there, so no reference sample is uploaded. A picture the passes do not
// accept, and a frame the stream says is missing, are put into their slot from the CPU instead, and
// counted, so that one such picture does not write off the rest of the stream.
struct StoreCompare {
    // Enough slots for the largest reference list the standard allows (16), the current picture, and
    // room to spare. The host model gives a surface the lowest free index, so the indices of a stream
    // stay inside this. A stream that leaves it is a failure with a reason, never a silent skip.
    static const unsigned kSlots = 24;

    // The slice of the output surface the export writes. A real decoder gets it from the runtime; one
    // slice is all a WARP device gives, so this is the only value a run here can use.
    static const unsigned kSlice = 0;

    gpu::Decoder dec;
    tests::Nv12Target surface;
    ID3D11Device *device = nullptr;          // borrowed from GpuCompare's executor
    ID3D11DeviceContext *context = nullptr;  // borrowed, the immediate context
    uint16_t widthMbs = 0, heightMbs = 0;
    unsigned equal = 0, differed = 0, uploaded = 0;
    unsigned exported = 0, exportDiffered = 0;
    std::string firstProblem;
    std::string firstExportProblem;

    void FailExport(const std::string &why) {
        ++exportDiffered;
        if (firstExportProblem.empty()) firstExportProblem = why;
    }

    void Fail(const std::string &why) {
        ++differed;
        if (firstProblem.empty()) firstProblem = why;
    }

    // The store holds pictures of one size. A new picture size is a new decoder, which is what the
    // runtime does as well: a stream that changes size gets a new CreateVideoDecoder.
    bool Ready(uint16_t w, uint16_t h, std::string &error) {
        if (widthMbs == w && heightMbs == h) return true;
        if (!dec.Initialize(device, context, w, h, kSlots, error)) return false;
        if (!surface.Create(device, unsigned(w) * 16u, unsigned(h) * 16u, kSlice, error)) return false;
        widthMbs = w;
        heightMbs = h;
        return true;
    }

    // The export of the picture that was just decoded, compared with the NV12 bytes of the CPU
    // reference. It is the last step of a frame in the driver as well, so it runs here on the same
    // slot and the same context as the decode.
    void Export(unsigned slot, const Frame &cpu) {
        std::string error;
        if (!dec.Export(slot, surface.Planes(), error)) { FailExport("the export: " + error); return; }
        std::vector<uint8_t> got;
        if (!surface.Read(context, got, error)) { FailExport("the export readback: " + error); return; }
        std::vector<uint8_t> expect;
        tests::ToNv12(cpu, expect);
        const std::string difference = surface.Difference(expect, got);
        if (difference.empty()) {
            ++exported;
            return;
        }
        FailExport(difference);
    }

    void Picture(const DecodedPicture &pic, const host::PictureSurfaces &surf, const Frame &cpu) {
        std::string error;
        if (!Ready(pic.widthMbs, pic.heightMbs, error)) { Fail("the store decoder: " + error); return; }
        // A picture this path cannot produce still has to reach its slot, or every later picture that
        // references it differs for a reason that is not the passes.
        if (!surf.reconstructed || surf.unimplemented || gpu::Decoder::Supported(pic) != gpu::Unsupported::none) {
            ++uploaded;
            if (!dec.Put(surf.current, cpu, error)) {
                Fail("the store could not take a picture: " + error);
                return;
            }
            // The slot now holds the reference frame, so the export over it is still measured against
            // the same oracle. The export does not care which path filled the slot.
            if (!surf.unimplemented) Export(surf.current, cpu);
            return;
        }
        const unsigned conceal = surf.conceal ? surf.concealIndex : gpu::Decoder::kNoSurfaceIndex;
        if (!dec.Decode(pic, surf.current, conceal, error)) { Fail("the store decode: " + error); return; }
        Frame out;
        if (!dec.Read(context, surf.current, out, error)) { Fail("the readback: " + error); return; }
        if (SameFrame(out, cpu)) {
            ++equal;
            // Only a slot that matches the reference can measure the export: otherwise a difference
            // the passes made would be counted a second time as an export difference.
            Export(surf.current, cpu);
            return;
        }
        ++differed;
        if (firstProblem.empty()) firstProblem = DescribeDifference(pic, cpu, out);
    }
};

// The driver's whole frame path, from the DXVA buffers to the NV12 surface. Each picture goes through
// dxva::FrameDecoder as the shell's BeginFrame, SubmitBuffers and EndFrame give it: the buffers an
// application fills, the passes recorded on a deferred context, and the command list run on the
// immediate context with RestoreContextState TRUE. The result is the export, compared with the CPU
// reference converted to NV12. No picture is uploaded: a picture this path cannot produce is a failure.
struct DxvaCompare {
    std::unique_ptr<dxva::FrameDecoder> dec;
    tests::Nv12Target surface;
    ID3D11Device *device = nullptr;         // borrowed from GpuCompare's executor
    ID3D11DeviceContext *context = nullptr; // borrowed, the immediate context
    uint16_t widthMbs = 0, heightMbs = 0;
    unsigned equal = 0, differed = 0;
    uint32_t statusReports = 0;
    std::string firstProblem;

    void Fail(const std::string &why) {
        ++differed;
        if (firstProblem.empty()) firstProblem = why;
    }

    // A new size is a new decoder, as CreateVideoDecoder is for the runtime.
    bool Ready(uint16_t w, uint16_t h, std::string &error) {
        if (dec && widthMbs == w && heightMbs == h) return true;
        dec.reset(new dxva::FrameDecoder);
        if (!dec->Initialize(device, w, h, StoreCompare::kSlots, dxva::SliceForm::shortForm, error)) return false;
        if (!surface.Create(device, unsigned(w) * 16u, unsigned(h) * 16u, StoreCompare::kSlice, error)) return false;
        widthMbs = w;
        heightMbs = h;
        return true;
    }

    void Picture(const DecodedPicture &pic, const host::PictureSurfaces &surf, const Frame &cpu) {
        if (!surf.params || !surf.scaling) { Fail("the host model gave no picture parameters"); return; }
        if (!surf.reconstructed) { Fail("a picture the host model did not decode reached the DXVA path"); return; }
        std::string error;
        if (!Ready(surf.params->widthMbs, surf.params->heightMbs, error)) { Fail("the frame decoder: " + error); return; }
        tests::DxvaFrame frame;
        tests::MakeDxvaFrame(*surf.params, *surf.scaling, surf.slices, surf.sliceCount, ++statusReports, frame);
        dxva::FrameResult result;
        const bool ok =
            dec->Begin(surf.current, error) &&
            dec->Submit(dxva::BufferKind::pictureParams, &frame.pp, sizeof(frame.pp), error) &&
            dec->Submit(dxva::BufferKind::qmatrix, &frame.qmatrix, sizeof(frame.qmatrix), error) &&
            dec->Submit(dxva::BufferKind::sliceControl, frame.slices.data(),
                        uint32_t(frame.slices.size() * sizeof(frame.slices[0])), error) &&
            dec->Submit(dxva::BufferKind::bitstream, frame.bitstream.data(), uint32_t(frame.bitstream.size()),
                        error) &&
            dec->End(context, surface.Planes(), result, error);
        if (!ok) { Fail("the frame: " + error); return; }
        // Run End even for an unsupported picture so later pictures see its reference state.
        if (surf.unimplemented) return;
        // The same picture status as the host model's own decode of the same slices.
        if (result.concealedMbs != pic.concealedMbs || result.badSlices) {
            Fail("the frame decoder concealed " + std::to_string(result.concealedMbs) + " macroblocks and refused " +
                 std::to_string(result.badSlices) + " slices, the host model concealed " +
                 std::to_string(pic.concealedMbs));
            return;
        }
        std::vector<uint8_t> got, expect;
        if (!surface.Read(context, got, error)) { Fail("the readback: " + error); return; }
        tests::ToNv12(cpu, expect);
        const std::string difference = surface.Difference(expect, got);
        if (difference.empty()) ++equal;
        else Fail(difference);
    }
};

// Resident CPU row-reconstructor comparison over every picture of a stream.
// Drives PictureDecoder::DecodeRows + CompactRefMotion + cpu::CpuPictureStore + cpu::RowReconstructor
// directly with padded DPB slots and compares every decoded picture byte-for-byte with reference::Reconstruct.
struct CpuCompare {
    PictureDecoder dec;
    cpu::CpuPictureStore store;
    cpu::RowReconstructor recon;
    CompactRefMotion colMotion[cpu::kMaxSlots];
    unsigned equal = 0, differed = 0, uploaded = 0;
    std::string firstProblem;

    void Fail(const std::string &why) {
        ++differed;
        if (firstProblem.empty()) firstProblem = why;
    }

    void Picture(const DecodedPicture &pic, const host::PictureSurfaces &surf, const Frame &cpu) {
        if (!surf.params || !surf.scaling) { Fail("host model gave no picture parameters"); return; }
        const uint16_t wMbs = surf.params->widthMbs, hMbs = surf.params->heightMbs;
        if (!store.Configure(wMbs, hMbs)) { Fail("CpuPictureStore::Configure failed"); return; }
        if (surf.current >= cpu::kMaxSlots) { Fail("surface index out of range"); return; }

        if (!surf.reconstructed) {
            // Gap or refused frame installed by host model without decode.
            ++uploaded;
            cpu::CpuPicture *slot = store.AcquireSlot(surf.current);
            if (!slot || !slot->ImportFromFrame(cpu)) { Fail("failed to import non-decoded frame"); return; }
            colMotion[surf.current].Clear();
            return;
        }

        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);
        const cpu::CpuPicture *concealPic = surf.conceal ? store.Slot(surf.concealIndex) : nullptr;
        cpu::CpuPicture *staging = store.Staging();
        if (!staging || !recon.BeginPicture(wMbs, hMbs, refPtrs, cpu::kMaxSlots, concealPic, *staging)) {
            Fail("RowReconstructor::BeginPicture failed");
            return;
        }

        CompactReferenceMotion crm{};
        for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
            if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];

        CompactRefMotion newCol;
        PictureRowSummary summary{};
        const PictureStatus st = dec.DecodeRows(*surf.params, *surf.scaling, crm,
                                                surf.slices, surf.sliceCount,
                                                recon, &newCol, summary);
        if (st == PictureStatus::invalid) {
            Fail("DecodeRows returned invalid");
            return;
        }
        recon.EndPicture();

        Frame got;
        staging->ExportToFrame(got);
        if (!store.CommitStagingToSlot(surf.current)) {
            Fail("CommitStagingToSlot failed");
            return;
        }
        if (surf.params->refPic) colMotion[surf.current] = std::move(newCol);
        else colMotion[surf.current].Clear();
        if (surf.unimplemented) return;

        if (SameFrame(got, cpu)) {
            ++equal;
            return;
        }
        ++differed;
        if (firstProblem.empty()) firstProblem = DescribeDifference(pic, cpu, got);
    }
};

// Resident 2-thread SPSC RowPipeline comparison over every picture of a stream.
struct PipeCompare {
    PictureDecoder dec;
    cpu::CpuPictureStore store;
    cpu::RowPipeline pipe;
    CompactRefMotion colMotion[cpu::kMaxSlots];
    unsigned equal = 0, differed = 0, uploaded = 0;
    std::string firstProblem;

    void Fail(const std::string &why) {
        ++differed;
        if (firstProblem.empty()) firstProblem = why;
    }

    void Picture(const DecodedPicture &pic, const host::PictureSurfaces &surf, const Frame &cpu) {
        if (!surf.params || !surf.scaling) { Fail("host model gave no picture parameters"); return; }
        const uint16_t wMbs = surf.params->widthMbs, hMbs = surf.params->heightMbs;
        if (!store.Configure(wMbs, hMbs)) { Fail("CpuPictureStore::Configure failed"); return; }
        if (surf.current >= cpu::kMaxSlots) { Fail("surface index out of range"); return; }

        if (!surf.reconstructed) {
            ++uploaded;
            cpu::CpuPicture *slot = store.AcquireSlot(surf.current);
            if (!slot || !slot->ImportFromFrame(cpu)) { Fail("failed to import non-decoded frame"); return; }
            colMotion[surf.current].Clear();
            return;
        }

        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);
        const cpu::CpuPicture *concealPic = surf.conceal ? store.Slot(surf.concealIndex) : nullptr;
        cpu::CpuPicture *staging = store.Staging();
        if (!staging || !pipe.BeginPicture(wMbs, hMbs, refPtrs, cpu::kMaxSlots, concealPic, *staging)) {
            Fail("RowPipeline::BeginPicture failed");
            return;
        }

        CompactReferenceMotion crm{};
        for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
            if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];

        CompactRefMotion newCol;
        PictureRowSummary summary{};
        const PictureStatus st = dec.DecodeRows(*surf.params, *surf.scaling, crm,
                                                surf.slices, surf.sliceCount,
                                                pipe, &newCol, summary);
        if (st == PictureStatus::invalid) {
            pipe.AbortPicture();
            Fail("DecodeRows returned invalid");
            return;
        }
        if (!pipe.EndPicture()) {
            Fail("RowPipeline::EndPicture failed");
            return;
        }

        Frame got;
        staging->ExportToFrame(got);
        if (!store.CommitStagingToSlot(surf.current)) {
            Fail("CommitStagingToSlot failed");
            return;
        }
        if (surf.params->refPic) colMotion[surf.current] = std::move(newCol);
        else colMotion[surf.current].Clear();
        if (surf.unimplemented) return;

        if (SameFrame(got, cpu)) {
            ++equal;
            return;
        }
        ++differed;
        if (firstProblem.empty()) firstProblem = DescribeDifference(pic, cpu, got);
    }
};

struct BenchCaptureSink final : public RowSinkInterface {
    struct SliceEntry {
        SliceRecord sr;
        std::vector<int16_t> imp;
    };
    std::vector<SliceEntry> slices;
    std::vector<MbRowPacket> packets;

    void Clear() {
        slices.clear();
        packets.clear();
    }
    void OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) override {
        SliceEntry e;
        e.sr = sr;
        if (implicitWeights && implicitCount) e.imp.assign(implicitWeights, implicitWeights + implicitCount);
        slices.push_back(std::move(e));
    }
    MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) override {
        packets.emplace_back();
        packets.back().Reset(mby, widthMbs, startX);
        return packets.back();
    }
    void CommitRow(MbRowPacket &) override {}
};

int BenchCpu(const char *streamPath, unsigned iters) {
    std::vector<uint8_t> data;
    if (!ReadFile(streamPath, data)) { fprintf(stderr, "cannot read %s\n", streamPath); return 2; }

    struct CapturedPic {
        PictureParams pp;
        ScalingLists scaling;
        std::vector<std::vector<uint8_t>> nals;
        unsigned current = 0;
        unsigned concealIndex = 0;
        bool hasConceal = false;
        bool isIdr = false;
        Frame refFrame;
    };
    std::vector<CapturedPic> pics;
    {
        host::StreamDecoder sd;
        sd.SetPictureWatcher([&](const DecodedPicture &, const host::PictureSurfaces &surf, const Frame &cpu) {
            if (!surf.reconstructed || !surf.params || !surf.scaling) return;
            CapturedPic cp;
            cp.pp = *surf.params;
            cp.scaling = *surf.scaling;
            cp.current = surf.current;
            cp.hasConceal = surf.conceal != nullptr;
            cp.concealIndex = surf.concealIndex;
            cp.refFrame = cpu;
            for (size_t i = 0; i < surf.sliceCount; ++i) {
                const uint8_t *p = surf.slices[i].data;
                const uint32_t sz = surf.slices[i].size;
                if (sz > 0 && (p[0] & 31u) == 5u) cp.isIdr = true;
                cp.nals.emplace_back(p, p + sz);
            }
            pics.push_back(std::move(cp));
        });
        if (!sd.DecodeStream(data.data(), data.size(), [](const host::OutputPicture &) {})) {
            fprintf(stderr, "bench-cpu: stream decode failed (%s)\n", sd.Stats().firstProblem.c_str());
            return 1;
        }
    }
    if (pics.empty()) { fprintf(stderr, "bench-cpu: no pictures\n"); return 1; }

    // Pre-capture row packets for isolated RowReconstructor timing and verify byte-exact parity.
    PictureDecoder dec;
    cpu::CpuPictureStore store;
    cpu::RowReconstructor recon;
    CompactRefMotion colMotion[cpu::kMaxSlots];
    std::vector<BenchCaptureSink> captured(pics.size());
    for (size_t pi = 0; pi < pics.size(); ++pi) {
        const CapturedPic &cp = pics[pi];
        if (!store.Configure(cp.pp.widthMbs, cp.pp.heightMbs)) return 1;
        std::vector<SliceNal> nals;
        for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
        CompactReferenceMotion crm{};
        for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
            if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
        CompactRefMotion newCol;
        PictureRowSummary sum{};
        if (dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), captured[pi], &newCol, sum) == PictureStatus::invalid)
            return 1;

        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);
        cpu::CpuPicture *stg = store.Staging();
        recon.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                           cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg);
        for (const auto &se : captured[pi].slices)
            recon.OnSliceHeader(se.sr, se.imp.empty() ? nullptr : se.imp.data(), se.imp.size());
        for (const auto &pkt : captured[pi].packets) recon.ProcessPacket(pkt);
        recon.EndPicture();
        Frame got;
        stg->ExportToFrame(got);
        if (!SameFrame(got, cp.refFrame)) {
            fprintf(stderr, "bench-cpu: picture %zu mismatch vs reference!\n", pi);
            return 1;
        }
        store.CommitStagingToSlot(cp.current);
        if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
        else colMotion[cp.current].Clear();
    }

    struct NullSink final : public RowSinkInterface {
        MbRowPacket scratch;
        void OnSliceHeader(const SliceRecord &, const int16_t *, size_t) override {}
        MbRowPacket &AcquireRow(uint16_t mby, uint16_t w, uint16_t sx) override {
            scratch.Reset(mby, w, sx);
            return scratch;
        }
        void CommitRow(MbRowPacket &) override {}
    } nullSink;

    std::vector<double> parseP, reconP, totalP;
    std::vector<double> parseI, reconI, totalI;
    const unsigned totalPasses = iters + 1u; // pass 0 = warm-up

    for (unsigned pass = 0; pass < totalPasses; ++pass) {
        // 1. Isolated DecodeRows (parse only)
        for (auto &c : colMotion) c.Clear();
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            const CapturedPic &cp = pics[pi];
            std::vector<SliceNal> nals;
            for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
            CompactReferenceMotion crm{};
            for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
                if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
            CompactRefMotion newCol;
            PictureRowSummary sum{};
            const auto t0 = std::chrono::steady_clock::now();
            (void)dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), nullSink, &newCol, sum);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
            else colMotion[cp.current].Clear();
            if (pass > 0) (cp.isIdr ? parseI : parseP).push_back(ms);
        }

        // 2. Isolated RowReconstructor (AVX2 recon + trailing-1-row deblock + border pad)
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            const CapturedPic &cp = pics[pi];
            const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
            store.FillRefTable(refPtrs);
            cpu::CpuPicture *stg = store.Staging();
            const auto t0 = std::chrono::steady_clock::now();
            recon.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                               cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg);
            for (const auto &se : captured[pi].slices)
                recon.OnSliceHeader(se.sr, se.imp.empty() ? nullptr : se.imp.data(), se.imp.size());
            for (const auto &pkt : captured[pi].packets) recon.ProcessPacket(pkt);
            recon.EndPicture();
            store.CommitStagingToSlot(cp.current);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (pass > 0) (cp.isIdr ? reconI : reconP).push_back(ms);
        }

        // 3. Combined single-thread DecodeRows -> RowReconstructor
        for (auto &c : colMotion) c.Clear();
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            const CapturedPic &cp = pics[pi];
            std::vector<SliceNal> nals;
            for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
            CompactReferenceMotion crm{};
            for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
                if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
            CompactRefMotion newCol;
            PictureRowSummary sum{};
            const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
            store.FillRefTable(refPtrs);
            cpu::CpuPicture *stg = store.Staging();
            const auto t0 = std::chrono::steady_clock::now();
            recon.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                               cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg);
            (void)dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), recon, &newCol, sum);
            recon.EndPicture();
            store.CommitStagingToSlot(cp.current);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
            else colMotion[cp.current].Clear();
            if (pass > 0) (cp.isIdr ? totalI : totalP).push_back(ms);
        }
    }

    auto stats = [](std::vector<double> &v, double &mean, double &med) {
        if (v.empty()) { mean = med = 0.0; return; }
        double sum = 0.0;
        for (double x : v) sum += x;
        mean = sum / double(v.size());
        std::sort(v.begin(), v.end());
        med = v[v.size() / 2];
    };
    double pm, pmed, rm, rmed, tm, tmed;
    printf("bench-cpu: %s (%zu pics, %u timed passes, byte-exact verified)\n", streamPath, pics.size(), iters);
    stats(parseP, pm, pmed); stats(reconP, rm, rmed); stats(totalP, tm, tmed);
    printf("  P-frames   (%zu samples): parse mean=%.3f ms (med=%.3f) | recon+deblock mean=%.3f ms (med=%.3f) | combined mean=%.3f ms (med=%.3f)\n",
           parseP.size(), pm, pmed, rm, rmed, tm, tmed);
    stats(parseI, pm, pmed); stats(reconI, rm, rmed); stats(totalI, tm, tmed);
    printf("  IDR-frames (%zu samples): parse mean=%.3f ms (med=%.3f) | recon+deblock mean=%.3f ms (med=%.3f) | combined mean=%.3f ms (med=%.3f)\n",
           parseI.size(), pm, pmed, rm, rmed, tm, tmed);
    return 0;
}

int BenchPipe(const char *streamPath, unsigned iters) {
    std::vector<uint8_t> data;
    if (!ReadFile(streamPath, data)) { fprintf(stderr, "cannot read %s\n", streamPath); return 2; }

    struct CapturedPic {
        PictureParams pp;
        ScalingLists scaling;
        std::vector<std::vector<uint8_t>> nals;
        unsigned current = 0;
        unsigned concealIndex = 0;
        bool hasConceal = false;
        bool isIdr = false;
        Frame refFrame;
    };
    std::vector<CapturedPic> pics;
    {
        host::StreamDecoder sd;
        sd.SetPictureWatcher([&](const DecodedPicture &, const host::PictureSurfaces &surf, const Frame &cpu) {
            if (!surf.reconstructed || !surf.params || !surf.scaling) return;
            CapturedPic cp;
            cp.pp = *surf.params;
            cp.scaling = *surf.scaling;
            cp.current = surf.current;
            cp.hasConceal = surf.conceal != nullptr;
            cp.concealIndex = surf.concealIndex;
            cp.refFrame = cpu;
            for (size_t i = 0; i < surf.sliceCount; ++i) {
                const uint8_t *p = surf.slices[i].data;
                const uint32_t sz = surf.slices[i].size;
                if (sz > 0 && (p[0] & 31u) == 5u) cp.isIdr = true;
                cp.nals.emplace_back(p, p + sz);
            }
            pics.push_back(std::move(cp));
        });
        if (!sd.DecodeStream(data.data(), data.size(), [](const host::OutputPicture &) {})) {
            fprintf(stderr, "bench-pipe: stream decode failed (%s)\n", sd.Stats().firstProblem.c_str());
            return 1;
        }
    }
    if (pics.empty()) { fprintf(stderr, "bench-pipe: no pictures\n"); return 1; }

    PictureDecoder dec;
    cpu::CpuPictureStore store;
    cpu::RowReconstructor recon;
    cpu::RowPipeline pipe;
    CompactRefMotion colMotion[cpu::kMaxSlots];

    // Byte-exact validation pass through 2-thread RowPipeline.
    for (size_t pi = 0; pi < pics.size(); ++pi) {
        const CapturedPic &cp = pics[pi];
        if (!store.Configure(cp.pp.widthMbs, cp.pp.heightMbs)) return 1;
        std::vector<SliceNal> nals;
        for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
        CompactReferenceMotion crm{};
        for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
            if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
        CompactRefMotion newCol;
        PictureRowSummary sum{};
        const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
        store.FillRefTable(refPtrs);
        cpu::CpuPicture *stg = store.Staging();
        if (!pipe.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                               cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg)) return 1;
        if (dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), pipe, &newCol, sum) == PictureStatus::invalid) {
            pipe.AbortPicture();
            return 1;
        }
        if (!pipe.EndPicture()) {
            fprintf(stderr, "bench-pipe: picture %zu EndPicture failed!\n", pi);
            return 1;
        }
        Frame got;
        stg->ExportToFrame(got);
        if (!SameFrame(got, cp.refFrame)) {
            fprintf(stderr, "bench-pipe: picture %zu mismatch vs reference!\n", pi);
            return 1;
        }
        store.CommitStagingToSlot(cp.current);
        if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
        else colMotion[cp.current].Clear();
    }

    std::vector<double> singleP, pipeP, singleI, pipeI;
    const unsigned totalPasses = iters + 1u; // pass 0 = warm-up
    for (unsigned pass = 0; pass < totalPasses; ++pass) {
        // 1. 1-thread combined DecodeRows -> RowReconstructor
        for (auto &c : colMotion) c.Clear();
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            const CapturedPic &cp = pics[pi];
            std::vector<SliceNal> nals;
            for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
            CompactReferenceMotion crm{};
            for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
                if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
            CompactRefMotion newCol;
            PictureRowSummary sum{};
            const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
            store.FillRefTable(refPtrs);
            cpu::CpuPicture *stg = store.Staging();
            const auto t0 = std::chrono::steady_clock::now();
            recon.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                               cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg);
            (void)dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), recon, &newCol, sum);
            recon.EndPicture();
            store.CommitStagingToSlot(cp.current);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
            else colMotion[cp.current].Clear();
            if (pass > 0) (cp.isIdr ? singleI : singleP).push_back(ms);
        }

        // 2. 2-thread SPSC ring DecodeRows -> RowPipeline
        for (auto &c : colMotion) c.Clear();
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            const CapturedPic &cp = pics[pi];
            std::vector<SliceNal> nals;
            for (const auto &v : cp.nals) nals.push_back({v.data(), uint32_t(v.size())});
            CompactReferenceMotion crm{};
            for (unsigned i = 0; i < cpu::kMaxSlots; ++i)
                if (!colMotion[i].mbs.empty()) crm.bySurface[i] = &colMotion[i];
            CompactRefMotion newCol;
            PictureRowSummary sum{};
            const cpu::CpuPicture *refPtrs[cpu::kMaxSlots]{};
            store.FillRefTable(refPtrs);
            cpu::CpuPicture *stg = store.Staging();
            const auto t0 = std::chrono::steady_clock::now();
            pipe.BeginPicture(cp.pp.widthMbs, cp.pp.heightMbs, refPtrs, cpu::kMaxSlots,
                              cp.hasConceal ? store.Slot(cp.concealIndex) : nullptr, *stg);
            (void)dec.DecodeRows(cp.pp, cp.scaling, crm, nals.data(), nals.size(), pipe, &newCol, sum);
            if (!pipe.EndPicture()) return 1;
            store.CommitStagingToSlot(cp.current);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (cp.pp.refPic) colMotion[cp.current] = std::move(newCol);
            else colMotion[cp.current].Clear();
            if (pass > 0) (cp.isIdr ? pipeI : pipeP).push_back(ms);
        }
    }

    auto stats = [](std::vector<double> &v, double &mean, double &med, double &p95) {
        if (v.empty()) { mean = med = p95 = 0.0; return; }
        double sum = 0.0;
        for (double x : v) sum += x;
        mean = sum / double(v.size());
        std::sort(v.begin(), v.end());
        med = v[v.size() / 2];
        p95 = v[(v.size() * 95u) / 100u];
    };
    double sm, smed, sp95, pm, pmed, pp95;
    printf("bench-pipe: %s (%zu pics, %u timed passes, worker=%s, byte-exact verified)\n",
           streamPath, pics.size(), iters, pipe.HasWorker() ? "active" : "fallback");
    stats(singleP, sm, smed, sp95); stats(pipeP, pm, pmed, pp95);
    printf("  P-frames   (%zu samples): 1T mean=%.3f ms (med=%.3f p95=%.3f) | 2T SPSC mean=%.3f ms (med=%.3f p95=%.3f) | speedup=%.2fx\n",
           singleP.size(), sm, smed, sp95, pm, pmed, pp95, pm > 0.0 ? sm / pm : 0.0);
    stats(singleI, sm, smed, sp95); stats(pipeI, pm, pmed, pp95);
    printf("  IDR-frames (%zu samples): 1T mean=%.3f ms (med=%.3f p95=%.3f) | 2T SPSC mean=%.3f ms (med=%.3f p95=%.3f) | speedup=%.2fx\n",
           singleI.size(), sm, smed, sp95, pm, pmed, pp95, pm > 0.0 ? sm / pm : 0.0);
    return 0;
}

int BenchE2e(const char *streamPath, unsigned iters, bool hardware, bool gpuSync, const char *csvPath) {
    std::vector<uint8_t> data;
    if (!ReadFile(streamPath, data)) { fprintf(stderr, "cannot read %s\n", streamPath); return 2; }

    struct CapturedDxva {
        tests::DxvaFrame frame;
        std::vector<uint8_t> expectNv12;
        unsigned current = 0;
        uint16_t widthMbs = 0, heightMbs = 0;
        bool isIdr = false;
    };
    std::vector<CapturedDxva> pics;
    {
        host::StreamDecoder sd;
        sd.SetPictureWatcher([&](const DecodedPicture &, const host::PictureSurfaces &surf, const Frame &cpu) {
            if (!surf.reconstructed || !surf.params || !surf.scaling) return;
            CapturedDxva c;
            c.current = surf.current;
            c.widthMbs = surf.params->widthMbs;
            c.heightMbs = surf.params->heightMbs;
            for (size_t i = 0; i < surf.sliceCount; ++i) {
                if (surf.slices[i].size > 0 && (surf.slices[i].data[0] & 31u) == 5u) c.isIdr = true;
            }
            tests::MakeDxvaFrame(*surf.params, *surf.scaling, surf.slices, surf.sliceCount,
                                 static_cast<uint32_t>(pics.size() + 1u), c.frame);
            tests::ToNv12(cpu, c.expectNv12);
            pics.push_back(std::move(c));
        });
        if (!sd.DecodeStream(data.data(), data.size(), [](const host::OutputPicture &) {})) {
            fprintf(stderr, "bench-e2e: stream decode failed (%s)\n", sd.Stats().firstProblem.c_str());
            return 1;
        }
    }
    if (pics.empty()) { fprintf(stderr, "bench-e2e: no pictures\n"); return 1; }

    gpu::D3d11Executor exec;
    std::string err;
    if (!exec.Initialize(!hardware, err)) {
        fprintf(stderr, "bench-e2e: D3D11 init failed: %s\n", err.c_str());
        return 1;
    }

    const uint16_t wMbs = pics[0].widthMbs, hMbs = pics[0].heightMbs;
    dxva::FrameDecoder fd;
    tests::Nv12Target target;
    if (!fd.Initialize(exec.Device(), wMbs, hMbs, StoreCompare::kSlots, dxva::SliceForm::shortForm, err) ||
        !target.Create(exec.Device(), unsigned(wMbs) * 16u, unsigned(hMbs) * 16u, 0, err)) {
        fprintf(stderr, "bench-e2e: FrameDecoder/Nv12Target init failed: %s\n", err.c_str());
        return 1;
    }

    ID3D11Query *eventQuery = nullptr;
    if (gpuSync) {
        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_EVENT;
        if (FAILED(exec.Device()->CreateQuery(&qd, &eventQuery))) {
            fprintf(stderr, "bench-e2e: CreateQuery(EVENT) failed\n");
            return 1;
        }
    }

    auto runOne = [&](const CapturedDxva &c, dxva::FrameResult &res) -> bool {
        return fd.Begin(c.current, err) &&
               fd.Submit(dxva::BufferKind::pictureParams, &c.frame.pp, sizeof(c.frame.pp), err) &&
               fd.Submit(dxva::BufferKind::qmatrix, &c.frame.qmatrix, sizeof(c.frame.qmatrix), err) &&
               fd.Submit(dxva::BufferKind::sliceControl, c.frame.slices.data(),
                         uint32_t(c.frame.slices.size() * sizeof(c.frame.slices[0])), err) &&
               fd.Submit(dxva::BufferKind::bitstream, c.frame.bitstream.data(),
                         uint32_t(c.frame.bitstream.size()), err) &&
               fd.End(exec.Context(), target.Planes(), res, err);
    };

    // Validation pass: verify every frame's exported NV12 matches reference byte-for-byte.
    for (size_t pi = 0; pi < pics.size(); ++pi) {
        dxva::FrameResult res{};
        if (!runOne(pics[pi], res)) {
            fprintf(stderr, "bench-e2e: validation frame %zu failed: %s\n", pi, err.c_str());
            if (eventQuery) eventQuery->Release();
            return 1;
        }
        std::vector<uint8_t> got;
        if (!target.Read(exec.Context(), got, err)) {
            fprintf(stderr, "bench-e2e: validation readback %zu failed: %s\n", pi, err.c_str());
            if (eventQuery) eventQuery->Release();
            return 1;
        }
        const std::string diff = target.Difference(pics[pi].expectNv12, got);
        if (!diff.empty()) {
            fprintf(stderr, "bench-e2e: validation frame %zu mismatch: %s\n", pi, diff.c_str());
            if (eventQuery) eventQuery->Release();
            return 1;
        }
    }

    FILE *csv = nullptr;
    if (csvPath) {
        if (fopen_s(&csv, csvPath, "wb") != 0 || !csv) {
            fprintf(stderr, "bench-e2e: cannot open csv %s\n", csvPath);
            if (eventQuery) eventQuery->Release();
            return 2;
        }
        fprintf(csv, "pass,frame,type,ms\n");
    }

    std::vector<double> pMs, iMs;
    const unsigned totalPasses = iters + 1u; // pass 0 = warm-up
    for (unsigned pass = 0; pass < totalPasses; ++pass) {
        for (size_t pi = 0; pi < pics.size(); ++pi) {
            dxva::FrameResult res{};
            const auto t0 = std::chrono::steady_clock::now();
            if (!runOne(pics[pi], res)) {
                fprintf(stderr, "bench-e2e: pass %u frame %zu failed: %s\n", pass, pi, err.c_str());
                if (csv) fclose(csv);
                if (eventQuery) eventQuery->Release();
                return 1;
            }
            if (eventQuery) {
                exec.Context()->End(eventQuery);
                exec.Context()->Flush();
                const GpuEventWaitResult wait =
                    WaitForD3D11EventQuery(exec.Device(), exec.Context(), eventQuery, kBenchE2eSyncTimeoutMs);
                if (!wait.ok) {
                    fprintf(stderr, "bench-e2e: pass %u frame %zu sync failed: %s\n",
                            pass, pi, wait.error.c_str());
                    if (csv) fclose(csv);
                    eventQuery->Release();
                    return 1;
                }
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (pass > 0) {
                (pics[pi].isIdr ? iMs : pMs).push_back(ms);
                if (csv) fprintf(csv, "%u,%zu,%s,%.6f\n", pass, pi, pics[pi].isIdr ? "IDR" : "P", ms);
            }
        }
    }
    if (csv) fclose(csv);
    if (eventQuery) eventQuery->Release();

    auto stats = [](std::vector<double> &v, double &mean, double &mn, double &med, double &p95) {
        if (v.empty()) { mean = mn = med = p95 = 0.0; return; }
        double sum = 0.0;
        for (double x : v) sum += x;
        mean = sum / double(v.size());
        std::sort(v.begin(), v.end());
        mn = v.front();
        med = v[v.size() / 2];
        p95 = v[(v.size() * 95u) / 100u];
    };
    double mean, mn, med, p95;
    printf("bench-e2e: %s (%zu pics, %u timed passes, device=%s, sync=%s, NV12 byte-exact verified)\n",
           streamPath, pics.size(), iters, exec.AdapterName().c_str(), gpuSync ? "event" : "async");
    stats(pMs, mean, mn, med, p95);
    printf("  P-frames   (%zu samples): mean=%.3f ms min=%.3f med=%.3f p95=%.3f\n",
           pMs.size(), mean, mn, med, p95);
    stats(iMs, mean, mn, med, p95);
    printf("  IDR-frames (%zu samples): mean=%.3f ms min=%.3f med=%.3f p95=%.3f\n",
           iMs.size(), mean, mn, med, p95);
    return 0;
}

int Decode(const char *stream, const char *refPath, const char *outPath, bool compareGpu, bool compareCpu,
           bool comparePipe, bool compareDxva) {
    std::vector<uint8_t> data, ref;
    if (!ReadFile(stream, data)) { fprintf(stderr, "cannot read %s\n", stream); return 2; }
    if (refPath && !ReadFile(refPath, ref)) { fprintf(stderr, "cannot read %s\n", refPath); return 2; }
    FILE *out = nullptr;
    if (outPath && (fopen_s(&out, outPath, "wb") != 0 || !out)) { fprintf(stderr, "cannot write %s\n", outPath); return 2; }

    host::StreamDecoder dec;
    std::unique_ptr<gpu::D3d11Executor> dxvaExec;
    std::unique_ptr<GpuCompare> gpuCompare;
    std::unique_ptr<StoreCompare> storeCompare;
    std::unique_ptr<DxvaCompare> dxvaCompare;
    std::unique_ptr<CpuCompare> cpuCompare;
    std::unique_ptr<PipeCompare> pipeCompare;
    if (compareCpu) cpuCompare.reset(new CpuCompare);
    if (comparePipe) pipeCompare.reset(new PipeCompare);
    if (compareGpu) {
        gpuCompare.reset(new GpuCompare);
        std::string error;
        if (!gpuCompare->exec.Initialize(true, error)) {
            fprintf(stderr, "the GPU device could not be created: %s\n", error.c_str());
            return 2;
        }
        // Both comparisons run on the one device of the test. They are two uses of the same passes:
        // the pictures uploaded for each picture, and the pictures kept in the store between them.
        storeCompare.reset(new StoreCompare);
        storeCompare->device = gpuCompare->exec.Device();
        storeCompare->context = gpuCompare->exec.Context();
        dxvaCompare.reset(new DxvaCompare);
        dxvaCompare->device = gpuCompare->exec.Device();
        dxvaCompare->context = gpuCompare->exec.Context();
    } else if (compareDxva) {
        dxvaExec.reset(new gpu::D3d11Executor);
        std::string error;
        if (!dxvaExec->Initialize(true, error)) {
            fprintf(stderr, "the GPU device could not be created: %s\n", error.c_str());
            return 2;
        }
        dxvaCompare.reset(new DxvaCompare);
        dxvaCompare->device = dxvaExec->Device();
        dxvaCompare->context = dxvaExec->Context();
    }
    if (compareGpu || compareCpu || comparePipe || compareDxva) {
        GpuCompare *g = gpuCompare.get();
        StoreCompare *s = storeCompare.get();
        DxvaCompare *x = dxvaCompare.get();
        CpuCompare *c = cpuCompare.get();
        PipeCompare *p = pipeCompare.get();
        dec.SetPictureWatcher([g, s, x, c, p](const DecodedPicture &pic, const host::PictureSurfaces &surf,
                                              const Frame &cpu) {
            if (g) g->Picture(pic, surf, cpu);
            if (s) s->Picture(pic, surf, cpu);
            if (x) x->Picture(pic, surf, cpu);
            if (c) c->Picture(pic, surf, cpu);
            if (p) p->Picture(pic, surf, cpu);
        });
    }
    unsigned index = 0, matched = 0, differed = 0;
    size_t refOffset = 0;
    dec.DecodeStream(data.data(), data.size(), [&](const host::OutputPicture &p) {
        if (out) fwrite(p.i420.data(), 1, p.i420.size(), out);
        if (refPath) {
            const size_t n = p.i420.size();
            if (p.unimplemented) {
                printf("  picture %3u: unsupported, comparison skipped\n", index);
            } else if (refOffset > ref.size() || n > ref.size() - refOffset) {
                printf("  picture %3u: the reference has no picture here\n", index);
                ++differed;
            } else {
                const uint8_t *r = ref.data() + refOffset;
                size_t diff = 0, first = SIZE_MAX;
                for (size_t i = 0; i < n; ++i)
                    if (p.i420[i] != r[i]) { ++diff; if (first == SIZE_MAX) first = i; }
                if (!diff) {
                    ++matched;
                    printf("  picture %3u: match\n", index);
                } else {
                    ++differed;
                    const size_t ySize = size_t(p.width) * p.height, cSize = ySize / 4;
                    const char *plane = first < ySize ? "Y" : first < ySize + cSize ? "Cb" : "Cr";
                    const size_t off = first < ySize ? first : (first - ySize) % cSize;
                    const unsigned w = first < ySize ? p.width : p.width / 2;
                    const unsigned x = unsigned(off % w), y = unsigned(off / w);
                    const unsigned mb = first < ySize ? 16 : 8;
                    printf("  picture %3u: DIFFERS in %zu of %zu bytes, first in %s at (%u,%u), macroblock (%u,%u)\n",
                           index, diff, n, plane, x, y, x / mb, y / mb);
                }
            }
            refOffset += n;
        }
        ++index;
    });
    if (out) fclose(out);
    const auto &st = dec.Stats();
    printf("pictures %u, concealed %u, refused %u, not implemented yet %u\n", st.pictures, st.concealedPictures,
           st.refusedPictures, st.unimplementedPictures);
    printf("coverage: scaled pictures %u, Intra_8x8 macroblocks %u, inter 8x8-transform macroblocks %u\n",
           st.scaledPictures, st.intra8x8Mbs, st.inter8x8Mbs);
    if (!st.firstProblem.empty()) printf("first problem: %s\n", st.firstProblem.c_str());
    bool ok = true;
    if (refPath) {
        if (refOffset != ref.size()) {
            printf("  the reference holds %zu bytes, the decode %zu\n", ref.size(), refOffset);
            ok = false;
        }
        printf("compare: pass %u, fail %u\n", matched, differed);
        ok = ok && differed == 0;
    }
    if (gpuCompare) {
        printf("gpu: byte-equal %u, differ %u, passes missing %u\n", gpuCompare->equal,
               gpuCompare->differed, gpuCompare->skipped);
        if (!gpuCompare->firstProblem.empty())
            printf("first gpu problem: %s\n", gpuCompare->firstProblem.c_str());
        // A stream whose every picture needs a pass that does not exist yet says nothing either way,
        // and that is not a failure. A picture that reached the comparison and differed is one.
        ok = ok && gpuCompare->differed == 0;
    }
    if (storeCompare) {
        printf("store: byte-equal %u, differ %u, uploaded %u\n", storeCompare->equal,
               storeCompare->differed, storeCompare->uploaded);
        if (!storeCompare->firstProblem.empty())
            printf("first store problem: %s\n", storeCompare->firstProblem.c_str());
        ok = ok && storeCompare->differed == 0;
        // The export of the same pictures into an NV12 surface, which is how a picture leaves the
        // decoder. Only a slot that already matched the reference is exported, so a difference here is
        // the export's own.
        printf("export: byte-equal %u, differ %u\n", storeCompare->exported,
               storeCompare->exportDiffered);
        if (!storeCompare->firstExportProblem.empty())
            printf("first export problem: %s\n", storeCompare->firstExportProblem.c_str());
        ok = ok && storeCompare->exportDiffered == 0;
    }
    if (dxvaCompare) {
        printf("dxva: byte-equal %u, differ %u\n", dxvaCompare->equal, dxvaCompare->differed);
        if (!dxvaCompare->firstProblem.empty())
            printf("first dxva problem: %s\n", dxvaCompare->firstProblem.c_str());
        ok = ok && dxvaCompare->differed == 0;
    }
    if (cpuCompare) {
        printf("cpu: byte-equal %u, differ %u, uploaded %u\n", cpuCompare->equal, cpuCompare->differed,
               cpuCompare->uploaded);
        if (!cpuCompare->firstProblem.empty())
            printf("first cpu problem: %s\n", cpuCompare->firstProblem.c_str());
        ok = ok && cpuCompare->differed == 0;
    }
    if (pipeCompare) {
        printf("pipe: byte-equal %u, differ %u, uploaded %u\n", pipeCompare->equal, pipeCompare->differed,
               pipeCompare->uploaded);
        if (!pipeCompare->firstProblem.empty())
            printf("first pipe problem: %s\n", pipeCompare->firstProblem.c_str());
        ok = ok && pipeCompare->differed == 0;
    }
    return st.ExitCode(ok);
}

} // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--selftest")) return SelfTest();
    if (argc >= 2 && !strcmp(argv[1], "--fuzz")) {
        uint64_t seed = 0xB250D036F0020003ull;
        unsigned iters = 2000;
        for (int i = 2; i < argc; ++i) {
            if (i + 1 >= argc) { fprintf(stderr, "%s needs a value\n", argv[i]); return 2; }
            if (!strcmp(argv[i], "--seed")) seed = strtoull(argv[++i], nullptr, 0);
            else if (!strcmp(argv[i], "--iters")) iters = static_cast<unsigned>(strtoul(argv[++i], nullptr, 0));
            else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        }
        return tests::FuzzCorrupt(seed, iters) ? 1 : 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "--bench-cpu")) {
        unsigned iters = 5;
        for (int i = 3; i < argc; ++i) {
            if (!strcmp(argv[i], "--iters") && i + 1 < argc) iters = static_cast<unsigned>(strtoul(argv[++i], nullptr, 0));
            else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        }
        return BenchCpu(argv[2], iters);
    }
    if (argc >= 3 && !strcmp(argv[1], "--bench-pipe")) {
        unsigned iters = 5;
        for (int i = 3; i < argc; ++i) {
            if (!strcmp(argv[i], "--iters") && i + 1 < argc) iters = static_cast<unsigned>(strtoul(argv[++i], nullptr, 0));
            else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        }
        return BenchPipe(argv[2], iters);
    }
    if (argc >= 3 && !strcmp(argv[1], "--bench-e2e")) {
        unsigned iters = 5;
        bool hw = false, sync = false;
        const char *csv = nullptr;
        for (int i = 3; i < argc; ++i) {
            if (!strcmp(argv[i], "--hw")) { hw = true; continue; }
            if (!strcmp(argv[i], "--sync")) { sync = true; continue; }
            if (!strcmp(argv[i], "--iters") && i + 1 < argc) {
                iters = static_cast<unsigned>(strtoul(argv[++i], nullptr, 0));
                continue;
            }
            if (!strcmp(argv[i], "--csv") && i + 1 < argc) { csv = argv[++i]; continue; }
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
        return BenchE2e(argv[2], iters, hw, sync, csv);
    }
    if (argc >= 3 && !strcmp(argv[1], "--decode")) {
        const char *ref = nullptr, *out = nullptr;
        bool gpu = false, cpu = false, pipe = false, dxva = false;
        for (int i = 3; i < argc; ++i) {
            if (!strcmp(argv[i], "--gpu")) { gpu = true; continue; }
            if (!strcmp(argv[i], "--cpu")) { cpu = true; continue; }
            if (!strcmp(argv[i], "--pipe")) { pipe = true; continue; }
            if (!strcmp(argv[i], "--dxva")) { dxva = true; continue; }
            if (i + 1 >= argc) { fprintf(stderr, "%s needs a value\n", argv[i]); return 2; }
            if (!strcmp(argv[i], "--ref")) ref = argv[++i];
            else if (!strcmp(argv[i], "--out")) out = argv[++i];
            else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        }
        return Decode(argv[2], ref, out, gpu, cpu, pipe, dxva);
    }
    fprintf(stderr, "usage: h264dec_host --selftest | --fuzz [--seed X] [--iters N] | --bench-cpu stream.264 [--iters N] | --bench-pipe stream.264 [--iters N] | --bench-e2e stream.264 [--iters N] [--hw] [--sync] [--csv out.csv] | --decode stream.264 [--ref ref.yuv] [--out out.yuv] [--gpu] [--dxva] [--cpu] [--pipe]\n");
    return 2;
}
