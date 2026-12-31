/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Persistent two-thread SPSC row pipeline wrapping cpu::RowReconstructor.
//
// The caller (producer) drives PictureDecoder::DecodeRows into an 8-slot MbRowPacket ring while
// a persistent worker thread (consumer) overlaps AVX2 reconstruction, trailing-row deblocking,
// and border padding on a distinct physical core. Consumer writes target only the caller's
// staging picture; on parse error or cancellation, AbortPicture drains the worker cleanly
// without touching any committed DPB slot.
#pragma once
#include "row_reconstructor.h"
#include <atomic>
#include <stdint.h>

namespace bc250::h264dec::cpu {

class RowPipeline final : public RowSinkInterface {
public:
    static constexpr uint32_t kRingSlots = 8;
    static constexpr uint32_t kRingMask = kRingSlots - 1u;

    RowPipeline();
    ~RowPipeline() override;
    RowPipeline(const RowPipeline &) = delete;
    RowPipeline &operator=(const RowPipeline &) = delete;

    // Starts a picture decode targeting `dst` (must be a staging buffer distinct from `refs`).
    // Lazily spawns the persistent worker thread on the first call.
    bool BeginPicture(uint16_t widthMbs, uint16_t heightMbs,
                      const CpuPicture *const *refs, unsigned refCount,
                      const CpuPicture *concealRef, CpuPicture &dst);

    // RowSinkInterface (producer thread).
    void OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) override;
    MbRowPacket &AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) override;
    void CommitRow(MbRowPacket &pkt) override;

    // Signals end-of-picture and waits for the worker to drain all rows, finish trailing deblock,
    // conceal any missing macroblocks, and pad borders. Returns false if reconstruction failed
    // (for example on worker allocation failure) so the caller can roll back cleanly.
    bool EndPicture();

    // Cancels an active picture and waits for the worker to park without finishing or committing.
    void AbortPicture();

    // Stops and joins the persistent worker thread cleanly.
    void Shutdown();

    // True when the persistent worker thread is running (false if creation failed or the worker exited).
    bool HasWorker() const {
        return m_workerThread != nullptr && !m_workerDead.load(std::memory_order_acquire);
    }

    // Forwards an optional fault-injection hook to the owned RowReconstructor for host testing.
    void SetFaultHook(RowReconstructor::FaultHook hook, void *ctx) noexcept {
        m_recon.SetFaultHook(hook, ctx);
    }

    // Optional fault-injection hook invoked inside WorkerLoop outside the per-packet try/catch
    // blocks so host tests can exercise the outer WorkerThreadEntry catch(...) path.
    using LoopFaultHook = void (*)(void *ctx);
    void SetWorkerLoopFaultHook(LoopFaultHook hook, void *ctx) noexcept {
        m_loopFaultHook = hook;
        m_loopFaultCtx = ctx;
    }

private:
    static unsigned long __stdcall WorkerThreadEntry(void *param);
    void WorkerLoop();
    bool EnsureWorkerStarted();
    void ReapDeadWorker();
    void WaitOnU32(std::atomic<uint32_t> &addr, uint32_t expected);
    void WakeU32(std::atomic<uint32_t> &addr);

    struct SyncBackend;

    RowReconstructor m_recon;
    MbRowPacket m_ring[kRingSlots];

    // Packed producer state word:
    //   bits 0..27: head (published packet count for the current picture)
    //   bit 28:     job parity (toggles on each BeginPicture)
    //   bits 29..31: ProdState (idle/running/endOfStream/abort/shutdown)
    alignas(64) std::atomic<uint32_t> m_prodWord{0};
    alignas(64) std::atomic<uint32_t> m_tail{0};
    alignas(64) std::atomic<uint32_t> m_workerDoneSeq{0};
    alignas(64) std::atomic<uint32_t> m_workerSleeping{0};
    alignas(64) std::atomic<uint32_t> m_producerSleeping{0};
    alignas(64) std::atomic<bool> m_pictureFailed{false};
    alignas(64) std::atomic<bool> m_workerDead{false};

    uint32_t m_localHead = 0;
    uint32_t m_jobSeq = 0;
    bool m_active = false;
    bool m_syncFallback = false;
    bool m_spawnAttempted = false;
    void *m_workerThread = nullptr;
    SyncBackend *m_sync = nullptr;
    LoopFaultHook m_loopFaultHook = nullptr;
    void *m_loopFaultCtx = nullptr;
};

} // namespace bc250::h264dec::cpu
