/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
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

// The x87 control word is guarded on 32-bit x86 only. There a caller's `_controlfp_s` unmasks the
// x87 exceptions together with the SSE ones, and the 32-bit build converts between a 64-bit integer
// and a floating-point type through x87 (fild, fistp, fisttp), where a truncating store of a value
// with a fraction raises the precision exception. On x64 `_controlfp_s` changes only MXCSR, the
// calling convention makes the x87 control word nonvolatile, and the compiler emits no x87 for
// ordinary code, so the scope leaves it alone and the code of an x64 entry does not change.
#if defined(_M_IX86) || defined(__i386__)
#define BC250_UMD_X87_CONTROL 1
#else
#define BC250_UMD_X87_CONTROL 0
#endif

#if defined(_MSC_VER)
#define BC250_UMD_NOINLINE __declspec(noinline)
#define BC250_UMD_FORCEINLINE __forceinline
#define BC250_UMD_SAFEBUFFERS __declspec(safebuffers)
#else
#define BC250_UMD_NOINLINE __attribute__((noinline))
#define BC250_UMD_FORCEINLINE inline __attribute__((always_inline))
#define BC250_UMD_SAFEBUFFERS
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
private:
    struct FpState {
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
#if BC250_UMD_X87_CONTROL
        static constexpr std::uint16_t kX87AllMasks = 0x003Fu; // IM, DM, ZM, OM, UM, PM

        // Inline assembly, because clang-cl and cl have no intrinsic for these instructions and
        // _control87 is a call into the C runtime, which the entry of a DDI call must not make.
        // The reader is one instruction with a memory operand and the compiler keeps it inline.
        static std::uint16_t x87_control_word() noexcept {
            std::uint16_t control_word;
            __asm { fnstcw control_word }
            return control_word;
        }
        // fnstenv saves the environment and then masks all six exceptions, in one no-wait
        // instruction, and fnclex clears the caller's status flags, so that neither the driver nor
        // the library code it calls reads them as its own. The precision and rounding control
        // fields are part of the saved image and the entry leaves them as they are. fldenv puts
        // the caller's control word, status word and tag word back exactly, which is the only way
        // to give a status word back, and it drops what the driver raised. Both writes are out of
        // line, for the reason above the MXCSR helpers.
        BC250_UMD_NOINLINE void mask_x87_exceptions() noexcept {
            restore_x87_ = true;
            void *image = saved_x87_env_;
            __asm {
                mov eax, image
                fnstenv [eax]
                fnclex
            }
        }
        BC250_UMD_NOINLINE void restore_x87_environment() noexcept {
            void *image = saved_x87_env_;
            __asm {
                mov eax, image
                fldenv [eax]
            }
        }

        // The 28-byte image that fnstenv writes in 32-bit protected mode: control word, status
        // word, tag word and the instruction and data pointers. Seven 32-bit words, not a byte
        // array, so that the image is 4-byte aligned without an alignment specifier. It has no
        // initializer on purpose, because the common path never writes it and 28 bytes of zeroes
        // at every entry is the cost this guard is built to avoid. restore_x87_ says whether it
        // holds anything.
        std::uint32_t saved_x87_env_[7];
        bool restore_x87_ = false;
#endif
        BC250_UMD_FORCEINLINE void enter() noexcept {
#if BC250_UMD_X87_CONTROL
            // Mask the six x87 exceptions as well, for the same reason and on the same entry.
            // The read is fnstcw, a no-wait form.
            if ((x87_control_word() & kX87AllMasks) != kX87AllMasks) {
                mask_x87_exceptions();
            }
#endif
#if BC250_UMD_SSE_CONTROL
            // Mask the six SSE exceptions on the outermost entry of this thread (BD-592).
            // A caller that masks all six already (the default state of a process) needs no
            // change at all: one read of MXCSR and no write.
            const std::uint32_t csr = _mm_getcsr();
            if ((csr & kMxcsrAllMasks) != kMxcsrAllMasks) {
                mask_exceptions(csr);
            }
#endif
        }
        BC250_UMD_FORCEINLINE void leave() noexcept {
#if BC250_UMD_SSE_CONTROL
            if (restore_mxcsr_) {
                restore_control();
            }
#endif
#if BC250_UMD_X87_CONTROL
            // Last of the two, because fldenv arms the caller's own exception again.
            if (restore_x87_) {
                restore_x87_environment();
            }
#endif
        }
    };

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
            if (previous_ == nullptr) {
                fp_.enter();
            }
        }
        ~Scope() {
            fp_.leave();
            current_ = previous_;
        }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        Scope(Scope &&) = delete;
        Scope &operator=(Scope &&) = delete;

    private:
        FpState fp_;
        const RuntimeDomain *previous_;
    };

    // Lightweight inline domain + MXCSR/x87 FP-exception guard for direct command-list recording ops
    // (Draw*, Dispatch, SetPipelineState, SetDescriptorHeaps, OMSetRenderTargets) that bypass
    // EntryThunk/HostedInstanceBootstrap/DeviceEngineScope/try-catch while still preserving WDDM
    // domain authority and BD-592 FP exception masking (lazy viewport/scissor/depth-bias FP ops
    // inside vkd3d-proton and RADV). Refuses foreign nested entry so callers fall back to EntryThunk.
    class DirectScope final {
    public:
        BC250_UMD_FORCEINLINE explicit DirectScope(const RuntimeDomain &domain) noexcept
            : previous_(current_), entered_(!current_ || current_ == &domain) {
            if (entered_) {
                current_ = &domain;
                if (previous_ == nullptr) {
                    fp_.enter();
                }
            }
        }
        BC250_UMD_FORCEINLINE ~DirectScope() noexcept {
            if (entered_) {
                fp_.leave();
                current_ = previous_;
            }
        }
        DirectScope(const DirectScope &) = delete;
        DirectScope &operator=(const DirectScope &) = delete;
        DirectScope(DirectScope &&) = delete;
        DirectScope &operator=(DirectScope &&) = delete;
        bool entered() const noexcept { return entered_; }

    private:
        FpState fp_;
        const RuntimeDomain *previous_;
        bool entered_;
    };

    // Destructor-free variant of DirectScope for guaranteed-non-throwing hot DDI wrappers
    // whose COM callees never throw across the DLL boundary. Verifies BD-592 SSE/x87 FP
    // exception masks inline and returns false (deferring to full RuntimeDomain::Scope) if
    // a foreign domain is active or if the caller unmasked any SSE/x87 exception. Keeps
    // identical domain authority and BD-592 protection with zero FpState stack state, zero
    // /EHsc unwind frames, and zero callee-saved spills for cold FP masking calls.
    struct DirectGuard final {
        BC250_UMD_FORCEINLINE bool enter(const RuntimeDomain &domain) noexcept {
            previous_ = current_;
            if (previous_ && previous_ != &domain) {
                return false;
            }
            if (previous_ == nullptr) {
#if BC250_UMD_X87_CONTROL
                if ((FpState::x87_control_word() & FpState::kX87AllMasks) != FpState::kX87AllMasks) {
                    return false;
                }
#endif
#if BC250_UMD_SSE_CONTROL
                if ((_mm_getcsr() & FpState::kMxcsrAllMasks) != FpState::kMxcsrAllMasks) {
                    return false;
                }
#endif
            }
            current_ = &domain;
            return true;
        }
        BC250_UMD_FORCEINLINE void leave() noexcept {
            current_ = previous_;
        }
        const RuntimeDomain *previous_ = nullptr;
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
