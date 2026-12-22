// SPDX-License-Identifier: MIT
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
            // Intrinsics, not float operators: a 32-bit build may give float operators to x87,
            // whose control word this scope does not change, and the check would prove nothing.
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

    std::cout << "PASS runtime domain: device/thread isolation, nesting, unwind, migration, mxcsr\n";
}
