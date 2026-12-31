/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "row_pipeline.h"
#include <windows.h>
#include <immintrin.h>
#include <memory>
#include <new>

namespace bc250::h264dec::cpu {

namespace {

enum ProdState : uint32_t {
    kProdIdle = 0,
    kProdRunning = 1,
    kProdEndOfStream = 2,
    kProdAbort = 3,
    kProdShutdown = 4,
};

constexpr uint32_t kParityShift = 28;
constexpr uint32_t kStateShift = 29;
constexpr uint32_t kHeadMask = (1u << kParityShift) - 1u;
// Short spin when parked between pictures (0% CPU at idle); longer active spin inside a frame
// so the worker stays awake across the ~20-60 us inter-row parse gap without kernel sleep/wake
// latency, while still falling back to WaitOnAddress if the peer is preempted.
constexpr unsigned kIdleSpinIters = 200;
constexpr unsigned kActiveSpinIters = 8192;

inline uint32_t PackProdWord(uint32_t state, uint32_t parity, uint32_t head) {
    return (state << kStateShift) | ((parity & 1u) << kParityShift) | (head & kHeadMask);
}

using WaitOnAddressFn = BOOL(WINAPI *)(volatile VOID *, PVOID, SIZE_T, DWORD);
using WakeByAddressSingleFn = VOID(WINAPI *)(PVOID);

// Picks a logical processor on a distinct physical core from the caller's current processor
// (avoiding the caller's SMT sibling when at least two physical cores exist in the same group).
bool PickDistinctPhysicalCore(PROCESSOR_NUMBER &out) {
    PROCESSOR_NUMBER caller{};
    GetCurrentProcessorNumberEx(&caller);
    const KAFFINITY callerBit = KAFFINITY(1) << caller.Number;

    DWORD len = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || len == 0) {
        return false;
    }
    // Affinity is a hint. Failure to allocate its scratch space must leave the worker usable.
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[len]);
    if (!buf) return false;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
                                          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.get()),
                                          &len)) {
        return false;
    }

    auto findFirstBit = [](KAFFINITY mask, BYTE &num) -> bool {
        unsigned long idx = 0;
        if (!mask) return false;
#if defined(_WIN64)
        if (!_BitScanForward64(&idx, mask)) return false;
#else
        if (!_BitScanForward(&idx, mask)) return false;
#endif
        num = static_cast<BYTE>(idx);
        return true;
    };

    bool haveCandidate = false;
    PROCESSOR_NUMBER fallback{};
    bool haveFallback = false;

    const uint8_t *ptr = buf.get();
    const uint8_t *end = buf.get() + len;
    while (ptr < end) {
        const auto *info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(ptr);
        if (info->Size == 0) break;
        if (info->Relationship == RelationProcessorCore && info->Processor.GroupCount > 0) {
            const GROUP_AFFINITY &ga = info->Processor.GroupMask[0];
            BYTE firstCpu = 0;
            if (findFirstBit(ga.Mask, firstCpu)) {
                if (ga.Group == caller.Group) {
                    if ((ga.Mask & callerBit) == 0) {
                        // Prefer a core adjacent in index (likely same CCX/L3), else first distinct core.
                        if (!haveCandidate || firstCpu > caller.Number) {
                            out.Group = ga.Group;
                            out.Number = firstCpu;
                            out.Reserved = 0;
                            haveCandidate = true;
                            if (firstCpu > caller.Number) return true;
                        }
                    }
                } else if (!haveFallback) {
                    fallback.Group = ga.Group;
                    fallback.Number = firstCpu;
                    fallback.Reserved = 0;
                    haveFallback = true;
                }
            }
        }
        ptr += info->Size;
    }
    if (haveCandidate) return true;
    if (haveFallback) {
        out = fallback;
        return true;
    }
    return false;
}

} // namespace

struct RowPipeline::SyncBackend {
    WaitOnAddressFn waitOnAddress = nullptr;
    WakeByAddressSingleFn wakeByAddressSingle = nullptr;
    SRWLOCK fallbackLock = SRWLOCK_INIT;
    CONDITION_VARIABLE fallbackCv = CONDITION_VARIABLE_INIT;

    SyncBackend() {
        HMODULE mod = GetModuleHandleW(L"kernelbase.dll");
        if (!mod) mod = GetModuleHandleW(L"api-ms-win-core-synch-l1-2-0.dll");
        if (mod) {
            const auto w = reinterpret_cast<WaitOnAddressFn>(GetProcAddress(mod, "WaitOnAddress"));
            const auto s = reinterpret_cast<WakeByAddressSingleFn>(GetProcAddress(mod, "WakeByAddressSingle"));
            if (w && s) {
                waitOnAddress = w;
                wakeByAddressSingle = s;
            }
        }
    }
};

RowPipeline::RowPipeline() : m_sync(new SyncBackend()) {}

RowPipeline::~RowPipeline() {
    Shutdown();
    delete m_sync;
    m_sync = nullptr;
}

void RowPipeline::WaitOnU32(std::atomic<uint32_t> &addr, uint32_t expected) {
    if (m_sync->waitOnAddress) {
        uint32_t cmp = expected;
        m_sync->waitOnAddress(&addr, &cmp, sizeof(uint32_t), INFINITE);
        return;
    }
    AcquireSRWLockExclusive(&m_sync->fallbackLock);
    if (addr.load(std::memory_order_acquire) == expected) {
        SleepConditionVariableSRW(&m_sync->fallbackCv, &m_sync->fallbackLock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&m_sync->fallbackLock);
}

void RowPipeline::WakeU32(std::atomic<uint32_t> &addr) {
    if (m_sync->wakeByAddressSingle) {
        m_sync->wakeByAddressSingle(&addr);
        return;
    }
    AcquireSRWLockExclusive(&m_sync->fallbackLock);
    ReleaseSRWLockExclusive(&m_sync->fallbackLock);
    WakeAllConditionVariable(&m_sync->fallbackCv);
}

void RowPipeline::ReapDeadWorker() {
    if (m_workerThread) {
        WaitForSingleObject(static_cast<HANDLE>(m_workerThread), INFINITE);
        CloseHandle(static_cast<HANDLE>(m_workerThread));
        m_workerThread = nullptr;
    }
}

bool RowPipeline::EnsureWorkerStarted() {
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
        return false;
    }
    if (m_workerThread) return true;
    if (m_spawnAttempted) return false;
    m_spawnAttempted = true;
    HANDLE h = CreateThread(nullptr, 0, &RowPipeline::WorkerThreadEntry, this, 0, nullptr);
    if (!h) return false;
    m_workerThread = h;
    PROCESSOR_NUMBER ideal{};
    if (PickDistinctPhysicalCore(ideal)) {
        SetThreadIdealProcessorEx(h, &ideal, nullptr);
    }
    return true;
}

unsigned long __stdcall RowPipeline::WorkerThreadEntry(void *param) {
    auto *self = static_cast<RowPipeline *>(param);
    try {
        self->WorkerLoop();
    } catch (...) {
        self->m_recon.AbortPicture();
        self->m_pictureFailed.store(true, std::memory_order_release);
        self->m_workerDead.store(true, std::memory_order_seq_cst);
        self->m_tail.fetch_add(1u, std::memory_order_seq_cst);
        self->WakeU32(self->m_tail);
        self->m_workerDoneSeq.fetch_add(1u, std::memory_order_seq_cst);
        self->WakeU32(self->m_workerDoneSeq);
    }
    return 0;
}

void RowPipeline::WorkerLoop() {
    uint32_t completedJob = 0;
    uint32_t expectedParity = 1;

    for (;;) {
        uint32_t pw = m_prodWord.load(std::memory_order_acquire);
        uint32_t st = pw >> kStateShift;
        if (st == kProdShutdown) break;

        if (((pw >> kParityShift) & 1u) != expectedParity) {
            // Wait for the next picture or shutdown.
            bool ready = false;
            for (unsigned spin = 0; spin < kIdleSpinIters; ++spin) {
                _mm_pause();
                pw = m_prodWord.load(std::memory_order_acquire);
                st = pw >> kStateShift;
                if (st == kProdShutdown || ((pw >> kParityShift) & 1u) == expectedParity) {
                    ready = true;
                    break;
                }
            }
            if (!ready) {
                m_workerSleeping.store(1, std::memory_order_seq_cst);
                const uint32_t recheck = m_prodWord.load(std::memory_order_acquire);
                const uint32_t reSt = recheck >> kStateShift;
                if (reSt != kProdShutdown && ((recheck >> kParityShift) & 1u) != expectedParity) {
                    WaitOnU32(m_prodWord, recheck);
                }
                m_workerSleeping.store(0, std::memory_order_relaxed);
            }
            continue;
        }

        // Active job: drain packets [tail, head) until EndOfStream or Abort.
        // Any C++ exception from RowReconstructor marks this picture failed, resets reconstructor
        // state, and keeps draining incoming packets while advancing m_tail so the producer never
        // blocks in AcquireRow or EndPicture.
        if (m_loopFaultHook) {
            m_loopFaultHook(m_loopFaultCtx);
        }
        uint32_t tail = 0;
        bool jobFailed = false;
        for (;;) {
            pw = m_prodWord.load(std::memory_order_acquire);
            st = pw >> kStateShift;
            const uint32_t head = pw & kHeadMask;

            if (st == kProdAbort || st == kProdShutdown) {
                m_recon.AbortPicture();
                break;
            }
            if (tail != head) {
                if (!jobFailed && !m_pictureFailed.load(std::memory_order_acquire)) {
                    try {
                        m_recon.ProcessPacket(m_ring[tail & kRingMask]);
                    } catch (...) {
                        jobFailed = true;
                        m_recon.AbortPicture();
                    }
                }
                ++tail;
                m_tail.exchange(tail, std::memory_order_seq_cst);
                if (m_producerSleeping.load(std::memory_order_acquire)) {
                    WakeU32(m_tail);
                }
                continue;
            }
            if (st == kProdEndOfStream) {
                if (!jobFailed && !m_pictureFailed.load(std::memory_order_acquire)) {
                    try {
                        m_recon.EndPicture();
                    } catch (...) {
                        jobFailed = true;
                        m_recon.AbortPicture();
                    }
                }
                break;
            }

            // Ring is empty while producer is still parsing: spin across inter-row gap, then wait.
            bool changed = false;
            for (unsigned spin = 0; spin < kActiveSpinIters; ++spin) {
                _mm_pause();
                if (m_prodWord.load(std::memory_order_acquire) != pw) {
                    changed = true;
                    break;
                }
            }
            if (changed) continue;

            m_workerSleeping.store(1, std::memory_order_seq_cst);
            const uint32_t recheck = m_prodWord.load(std::memory_order_acquire);
            if (recheck == pw) {
                WaitOnU32(m_prodWord, pw);
            }
            m_workerSleeping.store(0, std::memory_order_relaxed);
        }

        if (jobFailed) {
            m_pictureFailed.store(true, std::memory_order_release);
        }
        ++completedJob;
        expectedParity ^= 1u;
        m_workerDoneSeq.exchange(completedJob, std::memory_order_seq_cst);
        WakeU32(m_workerDoneSeq);

        if (st == kProdShutdown) break;
    }
}

bool RowPipeline::BeginPicture(uint16_t widthMbs, uint16_t heightMbs,
                               const CpuPicture *const *refs, unsigned refCount,
                               const CpuPicture *concealRef, CpuPicture &dst) {
    if (m_active) AbortPicture();
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
    }
    m_pictureFailed.store(false, std::memory_order_relaxed);
    try {
        if (!m_recon.BeginPicture(widthMbs, heightMbs, refs, refCount, concealRef, dst)) {
            return false;
        }
    } catch (...) {
        m_recon.AbortPicture();
        return false;
    }

    m_syncFallback = !EnsureWorkerStarted();
    m_active = true;
    if (m_syncFallback) return true;

    m_localHead = 0;
    m_tail.store(0, std::memory_order_relaxed);
    ++m_jobSeq;
    m_prodWord.exchange(PackProdWord(kProdRunning, m_jobSeq & 1u, 0), std::memory_order_seq_cst);
    if (m_workerSleeping.load(std::memory_order_acquire)) {
        WakeU32(m_prodWord);
    }
    return true;
}

void RowPipeline::OnSliceHeader(const SliceRecord &sr, const int16_t *implicitWeights, size_t implicitCount) {
    if (!m_active || m_pictureFailed.load(std::memory_order_acquire) ||
        m_workerDead.load(std::memory_order_acquire)) {
        return;
    }
    // SlicePool uses fixed chunk pointer tables that never reallocate. This write happens-before
    // the subsequent CommitRow seq_cst publish of m_prodWord.
    try {
        m_recon.OnSliceHeader(sr, implicitWeights, implicitCount);
    } catch (...) {
        m_pictureFailed.store(true, std::memory_order_release);
    }
}

MbRowPacket &RowPipeline::AcquireRow(uint16_t mby, uint16_t widthMbs, uint16_t startX) {
    if (m_syncFallback) {
        return m_recon.AcquireRow(mby, widthMbs, startX);
    }
    if (m_workerDead.load(std::memory_order_acquire)) {
        MbRowPacket &pkt = m_ring[0];
        pkt.Reset(mby, widthMbs, startX);
        return pkt;
    }
    uint32_t tail = m_tail.load(std::memory_order_acquire);
    while ((m_localHead - tail) >= kRingSlots) {
        if (m_workerDead.load(std::memory_order_acquire)) {
            MbRowPacket &pkt = m_ring[0];
            pkt.Reset(mby, widthMbs, startX);
            return pkt;
        }
        bool freed = false;
        for (unsigned spin = 0; spin < kActiveSpinIters; ++spin) {
            _mm_pause();
            if (m_workerDead.load(std::memory_order_acquire)) {
                MbRowPacket &pkt = m_ring[0];
                pkt.Reset(mby, widthMbs, startX);
                return pkt;
            }
            tail = m_tail.load(std::memory_order_acquire);
            if ((m_localHead - tail) < kRingSlots) {
                freed = true;
                break;
            }
        }
        if (freed) break;

        m_producerSleeping.store(1, std::memory_order_seq_cst);
        tail = m_tail.load(std::memory_order_seq_cst);
        if (m_workerDead.load(std::memory_order_seq_cst)) {
            m_producerSleeping.store(0, std::memory_order_relaxed);
            MbRowPacket &pkt = m_ring[0];
            pkt.Reset(mby, widthMbs, startX);
            return pkt;
        }
        if ((m_localHead - tail) >= kRingSlots) {
            WaitOnU32(m_tail, tail);
        }
        m_producerSleeping.store(0, std::memory_order_relaxed);
        tail = m_tail.load(std::memory_order_acquire);
    }

    MbRowPacket &pkt = m_ring[m_localHead & kRingMask];
    pkt.Reset(mby, widthMbs, startX);
    return pkt;
}

void RowPipeline::CommitRow(MbRowPacket &pkt) {
    if (!m_active) return;
    if (m_syncFallback) {
        if (!m_pictureFailed.load(std::memory_order_relaxed)) {
            try {
                m_recon.CommitRow(pkt);
            } catch (...) {
                m_pictureFailed.store(true, std::memory_order_relaxed);
                m_recon.AbortPicture();
            }
        }
        return;
    }
    if (m_workerDead.load(std::memory_order_acquire)) return;
    ++m_localHead;
    m_prodWord.exchange(PackProdWord(kProdRunning, m_jobSeq & 1u, m_localHead), std::memory_order_seq_cst);
    if (m_workerSleeping.load(std::memory_order_acquire)) {
        WakeU32(m_prodWord);
    }
}

bool RowPipeline::EndPicture() {
    if (!m_active) return false;
    m_active = false;
    if (m_syncFallback) {
        if (!m_pictureFailed.load(std::memory_order_relaxed)) {
            try {
                m_recon.EndPicture();
            } catch (...) {
                m_pictureFailed.store(true, std::memory_order_relaxed);
                m_recon.AbortPicture();
            }
        }
        return !m_pictureFailed.load(std::memory_order_relaxed);
    }
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
        return false;
    }
    const uint32_t target = m_jobSeq;
    m_prodWord.exchange(PackProdWord(kProdEndOfStream, target & 1u, m_localHead), std::memory_order_seq_cst);
    if (m_workerSleeping.load(std::memory_order_acquire)) {
        WakeU32(m_prodWord);
    }

    while (m_workerDoneSeq.load(std::memory_order_acquire) != target) {
        if (m_workerDead.load(std::memory_order_acquire)) {
            ReapDeadWorker();
            return false;
        }
        bool done = false;
        for (unsigned spin = 0; spin < kActiveSpinIters; ++spin) {
            _mm_pause();
            if (m_workerDoneSeq.load(std::memory_order_acquire) == target) {
                done = true;
                break;
            }
            if (m_workerDead.load(std::memory_order_acquire)) {
                ReapDeadWorker();
                return false;
            }
        }
        if (done) break;
        const uint32_t cur = m_workerDoneSeq.load(std::memory_order_seq_cst);
        if (m_workerDead.load(std::memory_order_seq_cst)) {
            ReapDeadWorker();
            return false;
        }
        if (cur != target) {
            WaitOnU32(m_workerDoneSeq, cur);
        }
    }
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
        return false;
    }
    return !m_pictureFailed.load(std::memory_order_acquire);
}

void RowPipeline::AbortPicture() {
    if (!m_active) return;
    m_active = false;
    if (m_syncFallback) {
        m_recon.AbortPicture();
        return;
    }
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
        return;
    }

    const uint32_t target = m_jobSeq;
    m_prodWord.exchange(PackProdWord(kProdAbort, target & 1u, m_localHead), std::memory_order_seq_cst);
    if (m_workerSleeping.load(std::memory_order_acquire)) {
        WakeU32(m_prodWord);
    }

    while (m_workerDoneSeq.load(std::memory_order_acquire) != target) {
        const uint32_t cur = m_workerDoneSeq.load(std::memory_order_seq_cst);
        if (m_workerDead.load(std::memory_order_seq_cst)) {
            ReapDeadWorker();
            return;
        }
        if (cur != target) {
            WaitOnU32(m_workerDoneSeq, cur);
        }
    }
    if (m_workerDead.load(std::memory_order_acquire)) {
        ReapDeadWorker();
    }
}

void RowPipeline::Shutdown() {
    if (m_active) AbortPicture();
    if (m_workerThread) {
        if (!m_workerDead.load(std::memory_order_acquire)) {
            m_prodWord.exchange(PackProdWord(kProdShutdown, 0, 0), std::memory_order_seq_cst);
            WakeU32(m_prodWord);
        }
        ReapDeadWorker();
    }
    m_workerDead.store(false, std::memory_order_relaxed);
    m_spawnAttempted = false;
    m_jobSeq = 0;
    m_localHead = 0;
    m_workerDoneSeq.store(0, std::memory_order_relaxed);
    m_tail.store(0, std::memory_order_relaxed);
    m_prodWord.store(PackProdWord(kProdIdle, 0, 0), std::memory_order_relaxed);
}

} // namespace bc250::h264dec::cpu
