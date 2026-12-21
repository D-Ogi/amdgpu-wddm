// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
// The SSE control register exists on x86 and x86-64 only. One name for the condition, because the
// scope, its members and its control all test it.
#if defined(_M_IX86) || defined(_M_X64) || defined(__x86_64__) || defined(__i386__)
#define BC250_UMD_SSE_CONTROL 1
#include <xmmintrin.h>
#else
#define BC250_UMD_SSE_CONTROL 0
#endif

#if defined(_MSC_VER)
#define BC250_UMD_NOINLINE __declspec(noinline)
#else
#define BC250_UMD_NOINLINE __attribute__((noinline))
#endif

namespace bc250::umd {

// A runtime entry grants authority only to this device on the entering thread.
// This is not a lock and does not by itself grant engine workers permission to
// call DDI callbacks. The one worker that enters a domain is the D3D12 shell's
// deferred-replay worker, which enters it together with
// HostedDispatch::WorkerScope; that scope narrows what the worker may call.
// The runtime owns serialization and device lifetime. Keep this
// object alive until engine workers have stopped and all scopes have returned.
// Instantiate and use the guard in the UMD module, not independently in two DLLs.
class RuntimeDomain final {
public:
    using Dispatch = std::int32_t (*)(void *, std::uint32_t, void *);
    static constexpr std::int32_t wrong_domain =
        static_cast<std::int32_t>(0xc000000du); // STATUS_INVALID_PARAMETER

    RuntimeDomain() = default;
    RuntimeDomain(const RuntimeDomain &) = delete;
    RuntimeDomain &operator=(const RuntimeDomain &) = delete;
    RuntimeDomain(RuntimeDomain &&) = delete;
    RuntimeDomain &operator=(RuntimeDomain &&) = delete;

    // One driver entry on one thread. The scope holds two kinds of per-entry state: the device
    // authority above, and the floating-point control state of the caller. Both belong to the same
    // thread-local nesting, and `previous_` is the one record of it that tells an outermost entry
    // from a nested one, so they stay in one class instead of two scopes that a new entry point
    // could take one of and forget the other.
    class Scope final {
    public:
        explicit Scope(const RuntimeDomain &domain) noexcept
            : previous_(current_) {
            current_ = &domain;
#if BC250_UMD_SSE_CONTROL
            // Mask the six SSE exceptions on the outermost entry of this thread. A caller that
            // unmasks them makes the driver raise a hardware exception in the caller's process:
            // the float to unsigned sequence of a 32-bit build subtracts 2^31 and raises the
            // precision exception, and a 32-bit conformance test stopped there. The x64 calling
            // convention makes MXCSR[6:15] nonvolatile, states that no unwind descriptor covers
            // it, and names a destructor as the way to put it back. The status bits (MXCSR[0:5])
            // are the volatile part, so the entry starts with them clear and the exit gives the
            // caller its own back. The rounding mode, FTZ and DAZ are not touched. A caller that
            // masks all six already (the default state of a process) needs no change at all, and
            // then this adds one read of MXCSR and no write.
            if (previous_ == nullptr) {
                const std::uint32_t csr = _mm_getcsr();
                if ((csr & kMxcsrAllMasks) != kMxcsrAllMasks) {
                    mask_exceptions(csr);
                }
            }
#endif
        }
        ~Scope() {
#if BC250_UMD_SSE_CONTROL
            if (restore_mxcsr_) {
                restore_control();
            }
#endif
            current_ = previous_;
        }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        Scope(Scope &&) = delete;
        Scope &operator=(Scope &&) = delete;
    private:
#if BC250_UMD_SSE_CONTROL
        static constexpr std::uint32_t kMxcsrAllMasks = 0x1F80u;
        static constexpr std::uint32_t kMxcsrStatusBits = 0x003Fu;

        // The two writes of MXCSR stay out of line. The scope is a header class that a DDI entry
        // point inlines, and the D3D12 shell inlines it at approximately 950 places, so inline
        // code for the write and for the restore is approximately 950 copies of a path that runs
        // only for a caller that unmasked the exceptions. Out of line, each entry point keeps the
        // read, the test and a call that the common path does not take.
        BC250_UMD_NOINLINE void mask_exceptions(std::uint32_t csr) noexcept {
            saved_mxcsr_ = csr;
            restore_mxcsr_ = true;
            _mm_setcsr((csr | kMxcsrAllMasks) & ~kMxcsrStatusBits);
        }
        BC250_UMD_NOINLINE void restore_control() noexcept { _mm_setcsr(saved_mxcsr_); }

        std::uint32_t saved_mxcsr_ = 0u;
        bool restore_mxcsr_ = false;
#endif
        const RuntimeDomain *previous_;
    };

    bool entered() const noexcept { return current_ == this; }

    std::int32_t dispatch(Dispatch callback, void *userdata,
                          std::uint32_t operation, void *argument) const {
        if (!entered() || !callback)
            return wrong_domain;
        return callback(userdata, operation, argument);
    }

private:
    inline static thread_local const RuntimeDomain *current_ = nullptr;
};

} // namespace bc250::umd
