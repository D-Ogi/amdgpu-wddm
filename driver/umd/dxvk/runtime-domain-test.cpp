// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "runtime-domain.h"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <type_traits>

using bc250::umd::RuntimeDomain;
static void require(bool condition) { if (!condition) std::abort(); }
#if BC250_UMD_SSE_CONTROL
// Keeps a floating-point operation in the program without a read of its result. External
// linkage, so the compiler cannot call the sink itself unused.
volatile float fp_sink = 0.0f;
static void sink_unused(float value) { fp_sink = value; }
#endif
#if BC250_UMD_X87_CONTROL
// The control reads and writes the x87 state itself, so that it does not depend on the private
// helpers of the scope. fnstcw, fnstsw, fnstenv and fnclex are no-wait forms and are safe while an
// exception of the caller is armed. fldcw is not: it arms a pending flag, and the first waiting x87
// instruction after it takes the exception, so every fldcw below follows an fnclex.
static std::uint16_t x87_control() { std::uint16_t value; __asm { fnstcw value } return value; }
static std::uint16_t x87_status() { std::uint16_t value; __asm { fnstsw value } return value; }
static void x87_clear_flags() { __asm { fnclex } }
static void x87_set_control(std::uint16_t value) {
    x87_clear_flags();
    __asm { fldcw value }
}
static void x87_save_environment(void *image) {
    __asm { mov eax, image }
    __asm { fnstenv [eax] }
}
static void x87_load_environment(const void *image) {
    __asm { mov eax, image }
    __asm { fldenv [eax] }
}
// A real x87 conversion of a double to a 64-bit integer, and the operation that ends the process
// when a caller leaves PM clear: the stored value is not the source value, so the store raises the
// precision exception. It is written in assembly because the two compilers of the host tests do not
// agree on the lowering of the C++ cast: clang-cl, the compiler of the shipped shells, gives it to
// the x87 unit (fisttp, or fistp with a change of the control word where SSE3 is absent, which is
// what the census of the shipped 32-bit DLLs counts), and cl gives it to the SSE unit (cvttsd2si),
// where it would prove the other half of the guard. The control states the instructions instead of
// depending on that choice.
volatile double fp_double_source = 1.5;
volatile long long fp_int_sink = 0;
static void convert_through_x87() {
    // Twice, because the x87 report is deferred: the first store sets PE and the first *waiting*
    // x87 instruction after it is the one that takes the exception. The second fld is that
    // instruction. One conversion arms the fault and the next piece of floating-point work takes
    // it, which is what a sequence of driver work does.
    __asm {
        fld fp_double_source
        fistp fp_int_sink
        fld fp_double_source
        fistp fp_int_sink
    }
}
#endif
struct Witness { std::atomic<unsigned> calls{0}; };
static std::int32_t callback(void *user, std::uint32_t op, void *arg) {
    auto *witness = static_cast<Witness *>(user);
    require(op == 34 && arg == witness);
    ++witness->calls;
    return 103; // Preserve success/pending/error values verbatim.
}
int main() {
    static_assert(!std::is_copy_constructible_v<RuntimeDomain>);
    static_assert(!std::is_move_constructible_v<RuntimeDomain::Scope>);
    RuntimeDomain a, b;
    Witness witness;
    auto invoke = [&](const RuntimeDomain &d) {
        return d.dispatch(callback, &witness, 34, &witness);
    };
    require(invoke(a) == RuntimeDomain::wrong_domain);
    {
        RuntimeDomain::Scope outer(a);
        require(invoke(a) == 103);
        require(invoke(b) == RuntimeDomain::wrong_domain);
        std::thread worker([&] {
            require(invoke(a) == RuntimeDomain::wrong_domain);
            require(invoke(b) == RuntimeDomain::wrong_domain);
        });
        worker.join();
        {
            RuntimeDomain::Scope nested(b);
            require(invoke(a) == RuntimeDomain::wrong_domain);
            require(invoke(b) == 103);
            { RuntimeDomain::Scope reentrant(b); require(invoke(b) == 103); }
            require(b.entered());
        }
        require(a.entered() && !b.entered());
        try { RuntimeDomain::Scope nested(b); throw 7; }
        catch (int) { require(a.entered() && !b.entered()); }
        require(a.dispatch(nullptr, nullptr, 0, nullptr) == RuntimeDomain::wrong_domain);
    }
    require(!a.entered() && !b.entered());
    // Runtime entry may migrate threads: creation-thread affinity is incorrect.
    std::thread migrated([&] {
        require(invoke(a) == RuntimeDomain::wrong_domain);
        { RuntimeDomain::Scope entry(a); require(invoke(a) == 103); }
        require(invoke(a) == RuntimeDomain::wrong_domain);
    });
    migrated.join();
    require(witness.calls == 4);

#if BC250_UMD_SSE_CONTROL
    // A caller may enter the driver with SSE exceptions unmasked, and the 32-bit D3D11
    // conformance harness does. The scope masks them on the outermost entry and gives the
    // caller's control state back on every exit path. The checks below are the control:
    // without the mask the inexact difference in the scope raises #XF and ends the process.
    {
        const std::uint32_t masks = 0x1F80u;  // IM, DM, ZM, OM, UM, PM
        const std::uint32_t status = 0x003Fu; // IE, DE, ZE, OE, UE, PE
        const std::uint32_t rc_zero = 0x6000u; // round toward zero
        const std::uint32_t ftz = 0x8000u, daz = 0x0040u;
        const std::uint32_t orig_csr = _mm_getcsr();
        // Fast path: every mask is already set, so the scope changes nothing.
        {
            RuntimeDomain::Scope fast(a);
            require(_mm_getcsr() == orig_csr);
            require((_mm_getcsr() & masks) == masks);
        }
        require(_mm_getcsr() == orig_csr);
        // Unmask Invalid Operation (IM) and Precision (PM) and keep caller control state that
        // the scope must not touch: rounding mode, FTZ and DAZ.
        const std::uint32_t unmasked = (orig_csr & ~(masks | status | rc_zero)) |
                                       (masks & ~(0x0080u | 0x1000u)) | rc_zero | ftz | daz;
        _mm_setcsr(unmasked);
        {
            RuntimeDomain::Scope outer(a);
            const std::uint32_t inside = _mm_getcsr();
            require((inside & masks) == masks);              // all six masked
            require((inside & rc_zero) == rc_zero);          // rounding mode kept
            require((inside & (ftz | daz)) == (ftz | daz));  // FTZ and DAZ kept
            require((inside & status) == 0u);                // caller status not reported back
            // SSE operations that raise PE and IE. They are the ones BD-592 faulted on
            // (16.0f - 2^31 is the float->unsigned sequence of radv_scissor_from_viewport).
            // Intrinsics, not float operators: a 32-bit build may give float operators to x87, and
            // this block has to prove the MXCSR half of the guard, not the x87 half below it.
            sink_unused(_mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(16.0f), _mm_set_ss(2147483648.0f))));
            sink_unused(_mm_cvtss_f32(_mm_div_ss(_mm_set_ss(0.0f), _mm_set_ss(0.0f))));
            require((_mm_getcsr() & status) != 0u); // the operations did set status bits
            {
                RuntimeDomain::Scope inner(b);
                require((_mm_getcsr() & masks) == masks);
            }
            require((_mm_getcsr() & masks) == masks); // a nested exit restores nothing
            try {
                RuntimeDomain::Scope unwind(b);
                throw 11;
            } catch (int) {
                require((_mm_getcsr() & masks) == masks);
            }
        }
        // The caller gets its own MXCSR back: unmasked bits, rounding mode, FTZ and DAZ, and
        // none of the status bits the driver set inside the scope.
        require(_mm_getcsr() == unmasked);
        // The same on the exit path of an exception out of the outermost scope.
        try {
            RuntimeDomain::Scope outermost_unwind(a);
            require((_mm_getcsr() & masks) == masks);
            sink_unused(_mm_cvtss_f32(_mm_sub_ss(_mm_set_ss(16.0f), _mm_set_ss(2147483648.0f))));
            throw 13;
        } catch (int) {
            require(_mm_getcsr() == unmasked);
        }
        _mm_setcsr(orig_csr);
    }
#endif

#if BC250_UMD_X87_CONTROL
    // The x87 half of the guard, 32-bit x86 only. A caller's _controlfp_s unmasks the x87
    // exceptions together with the SSE ones, and the 64-bit integer conversions of a 32-bit build
    // go through x87. Without the guard the conversion inside the scope ends the process with
    // STATUS_FLOAT_INEXACT_RESULT, so the conversion comes first inside every scope below.
    {
        const std::uint16_t cw_masks = 0x003Fu;   // IM, DM, ZM, OM, UM, PM
        const std::uint16_t sw_flags = 0x003Fu;   // IE, DE, ZE, OE, UE, PE
        const std::uint16_t cw_control = 0x0F00u; // precision control and rounding control
        const std::uint16_t rc_zero = 0x0C00u;    // round toward zero
        const std::uint32_t sse_masks = 0x1F80u;
        const std::uint16_t orig_cw = x87_control();
        const std::uint32_t orig_csr = _mm_getcsr();
        // The caller's state: nothing masked, a rounding mode and a precision control that the
        // scope must keep (round toward zero, 24-bit precision).
        const std::uint16_t cw_unmasked =
            static_cast<std::uint16_t>((orig_cw & ~(cw_masks | cw_control)) | rc_zero);
        const std::uint32_t csr_unmasked = orig_csr & ~sse_masks;

        // Fast path: both control words already mask everything, so the scope writes neither.
        {
            RuntimeDomain::Scope fast(a);
            require(x87_control() == orig_cw);
            require(_mm_getcsr() == orig_csr);
        }
        require(x87_control() == orig_cw);

        // The two words are independent, so all four combinations are checked.
        for (int combination = 0; combination < 4; ++combination) {
            const std::uint16_t want_cw = (combination & 1) != 0 ? cw_unmasked : orig_cw;
            const std::uint32_t want_csr = (combination & 2) != 0 ? csr_unmasked : orig_csr;
            x87_set_control(want_cw);
            _mm_setcsr(want_csr);
            {
                RuntimeDomain::Scope outer(a);
                convert_through_x87();                  // without the guard the process ends here
                require((x87_control() & cw_masks) == cw_masks);
                require((_mm_getcsr() & sse_masks) == sse_masks);
                require((x87_control() & cw_control) == (want_cw & cw_control)); // PC and RC kept
                require((x87_status() & sw_flags) != 0u); // the conversion did raise, masked
                {
                    RuntimeDomain::Scope nested(b);
                    require((x87_control() & cw_masks) == cw_masks);
                }
                require((x87_control() & cw_masks) == cw_masks); // a nested exit restores nothing
            }
            require(x87_control() == want_cw);            // control word back, exactly
            require(_mm_getcsr() == want_csr);
            if ((want_cw & cw_masks) != cw_masks) {
                require((x87_status() & sw_flags) == 0u); // guarded: the driver's flags stay inside
            } else {
                // Not guarded, because this caller masks all six itself. Then the status flags of
                // the driver do reach it, as they do for MXCSR on the same fast path. The flags
                // are the volatile part of the floating-point state and a masked flag raises
                // nothing, so the scope pays nothing to keep them.
                require((x87_status() & sw_flags) != 0u);
                x87_clear_flags();
            }
        }

        // The same on the exit path of an exception out of the outermost scope.
        x87_set_control(cw_unmasked);
        try {
            RuntimeDomain::Scope outermost_unwind(a);
            convert_through_x87();
            require((x87_control() & cw_masks) == cw_masks);
            throw 17;
        } catch (int) {
            require(x87_control() == cw_unmasked);
            require((x87_status() & sw_flags) == 0u);
        }

        // A caller can arrive with an exception armed: unmasked, with the flag already set. fldenv
        // and frstor put such a state back without taking the exception, so a caller that uses
        // fesetenv can be in it. The scope must not fault in that window, and must give the flag
        // back, so that the exception is taken in the caller and not inside the driver.
        {
            std::uint32_t crafted[7]; // the 28-byte image, aligned by its element type
            unsigned char *image = reinterpret_cast<unsigned char *>(crafted);
            x87_set_control(orig_cw);
            x87_save_environment(crafted);
            image[0] = static_cast<unsigned char>(cw_unmasked & 0xffu);
            image[1] = static_cast<unsigned char>(cw_unmasked >> 8);
            image[4] = 0x20u; // PE in the status word
            image[5] = 0x00u;
            x87_load_environment(crafted);
            require((x87_status() & 0x20u) != 0u);
            {
                RuntimeDomain::Scope outer(a); // fnstcw and fnstenv do not wait
                convert_through_x87();
                require((x87_control() & cw_masks) == cw_masks);
                require((x87_status() & sw_flags) != 0u);
            }
            require(x87_control() == cw_unmasked);
            require((x87_status() & 0x20u) != 0u); // the caller's armed PE is back
            x87_clear_flags();                     // no-wait, so this is safe while it is armed
        }
        x87_set_control(orig_cw);
        _mm_setcsr(orig_csr);
    }
#endif

    // DirectGuard: fast path enters/leaves cleanly for masked FP on outermost or same-domain
    // nesting, and refuses (returning false without mutating current_) on foreign-domain nesting
    // or any unmasked SSE/x87 exception so the caller falls back to full RuntimeDomain::Scope.
    {
        RuntimeDomain::DirectGuard g;
        require(!a.entered() && g.enter(a) && a.entered());
        RuntimeDomain::DirectGuard same;
        require(same.enter(a) && a.entered());
        same.leave();
        require(a.entered());
        RuntimeDomain::DirectGuard foreign;
        require(!foreign.enter(b) && a.entered() && !b.entered());
        g.leave();
        require(!a.entered());
#if BC250_UMD_SSE_CONTROL
        {
            const std::uint32_t orig_csr = _mm_getcsr();
            _mm_setcsr((orig_csr | 0x1F80u) & ~0x0080u);
            RuntimeDomain::DirectGuard unmasked_sse;
            require(!unmasked_sse.enter(a) && !a.entered());
            _mm_setcsr(orig_csr);
        }
#endif
#if BC250_UMD_X87_CONTROL
        {
            const std::uint16_t orig_cw = x87_control();
            x87_set_control(static_cast<std::uint16_t>(orig_cw & ~0x0020u));
            RuntimeDomain::DirectGuard unmasked_x87;
            require(!unmasked_x87.enter(a) && !a.entered());
            x87_set_control(orig_cw);
        }
#endif
    }

    std::cout << "PASS runtime domain: device/thread isolation, nesting, unwind, migration, mxcsr, direct-guard"
#if BC250_UMD_X87_CONTROL
                 ", x87"
#endif
                 "\n";
}
