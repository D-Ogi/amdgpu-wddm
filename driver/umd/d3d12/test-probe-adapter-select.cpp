// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit test for probe-adapter-select.h multi-GPU selector (BC-250 0x13FE + Phoenix 0x15BF).
#include "probe-adapter-select.h"
#include <cstdio>

namespace {
unsigned g_checks = 0u, g_failures = 0u;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
}

int main() {
    using namespace native12::probe;

    // 1. Default selection matches single BC-250 (0x13FE) or single Phoenix (0x15BF), ignores non-AMD/unsupported.
    {
        const AdapterCandidate bc250_only[] = {
            {0x1414u, 0x008Cu, {0x111u, 0}},
            {0x1002u, 0x13FEu, {0x222u, 1}}
        };
        LUID luid{};
        UINT dev = 0u;
        AdapterSelector sel{};
        CHECK(select_adapter_from_candidates(bc250_only, 2u, sel, luid, &dev) == SelectStatus::Ok);
        CHECK(dev == 0x13FEu && luid.LowPart == 0x222u && luid.HighPart == 1);

        const AdapterCandidate phoenix_only[] = {
            {0x1414u, 0x008Cu, {0x111u, 0}},
            {0x1002u, 0x15BFu, {0x333u, 2}}
        };
        CHECK(select_adapter_from_candidates(phoenix_only, 2u, sel, luid, &dev) == SelectStatus::Ok);
        CHECK(dev == 0x15BFu && luid.LowPart == 0x333u && luid.HighPart == 2);

        const AdapterCandidate unsupported[] = {
            {0x1002u, 0x744Cu, {0x444u, 0}},
            {0x10DEu, 0x2684u, {0x555u, 0}}
        };
        CHECK(select_adapter_from_candidates(unsupported, 2u, sel, luid, &dev) == SelectStatus::NotFound);
    }

    // 2. Multi-GPU host (BC-250 + Phoenix): default fails closed as Ambiguous; --device-id and --luid disambiguate.
    {
        const AdapterCandidate dual[] = {
            {0x1002u, 0x13FEu, {0x100u, 0}},
            {0x1002u, 0x15BFu, {0x200u, 3}}
        };
        LUID luid{};
        UINT dev = 0u;
        AdapterSelector sel{};
        CHECK(select_adapter_from_candidates(dual, 2u, sel, luid, &dev) == SelectStatus::Ambiguous);

        sel.has_device_id = true;
        sel.device_id = 0x15BFu;
        CHECK(select_adapter_from_candidates(dual, 2u, sel, luid, &dev) == SelectStatus::Ok);
        CHECK(dev == 0x15BFu && luid.LowPart == 0x200u && luid.HighPart == 3);

        sel = AdapterSelector{};
        sel.has_luid = true;
        sel.luid = {0x100u, 0};
        CHECK(select_adapter_from_candidates(dual, 2u, sel, luid, &dev) == SelectStatus::Ok);
        CHECK(dev == 0x13FEu && luid.LowPart == 0x100u && luid.HighPart == 0);

        // --luid + mismatched --device-id fails closed (NotFound).
        sel.has_device_id = true;
        sel.device_id = 0x15BFu;
        CHECK(select_adapter_from_candidates(dual, 2u, sel, luid, &dev) == SelectStatus::NotFound);
    }

    // 3. CLI parsing: positional args preserved alongside --device-id / --luid, malformed args rejected.
    {
        wchar_t a0[] = L"probe.exe";
        wchar_t a1[] = L"C:\\a.dll";
        wchar_t a2[] = L"--device-id";
        wchar_t a3[] = L"0x15bf";
        wchar_t a4[] = L"C:\\b.dll";
        wchar_t a5[] = L"--luid";
        wchar_t a6[] = L"0:1234abcd";
        wchar_t a7[] = L"sparse";
        wchar_t* argv[] = {a0, a1, a2, a3, a4, a5, a6, a7};
        const wchar_t* pos[4]{};
        int pos_count = 0;
        AdapterSelector sel{};
        CHECK(parse_selector_args(8, argv, sel, pos, 4, pos_count));
        CHECK(pos_count == 3 && !std::wcscmp(pos[0], L"C:\\a.dll") &&
              !std::wcscmp(pos[1], L"C:\\b.dll") && !std::wcscmp(pos[2], L"sparse"));
        CHECK(sel.has_device_id && sel.device_id == 0x15BFu);
        CHECK(sel.has_luid && sel.luid.HighPart == 0 && sel.luid.LowPart == 0x1234ABCDu);

        // Invalid device id (0 or > 0xFFFF or non-hex) rejected.
        wchar_t bad1[] = L"0x10000";
        wchar_t* argv_bad1[] = {a0, a2, bad1};
        CHECK(!parse_selector_args(3, argv_bad1, sel, pos, 4, pos_count));
        wchar_t bad2[] = L"0";
        wchar_t* argv_bad2[] = {a0, a2, bad2};
        CHECK(!parse_selector_args(3, argv_bad2, sel, pos, 4, pos_count));
        wchar_t bad3[] = L"nothex";
        wchar_t* argv_bad3[] = {a0, a5, bad3};
        CHECK(!parse_selector_args(3, argv_bad3, sel, pos, 4, pos_count));
        // Leading sign, leading whitespace, and 32-bit overflow rejected.
        wchar_t bad4[] = L"-1";
        wchar_t* argv_bad4[] = {a0, a2, bad4};
        CHECK(!parse_selector_args(3, argv_bad4, sel, pos, 4, pos_count));
        wchar_t bad5[] = L" 15bf";
        wchar_t* argv_bad5[] = {a0, a2, bad5};
        CHECK(!parse_selector_args(3, argv_bad5, sel, pos, 4, pos_count));
        wchar_t bad6[] = L"0:100000000";
        wchar_t* argv_bad6[] = {a0, a5, bad6};
        CHECK(!parse_selector_args(3, argv_bad6, sel, pos, 4, pos_count));
        // Double-prefixed hex (0x0x...) and unknown --* flags rejected.
        wchar_t bad7[] = L"0x0x15bf";
        wchar_t* argv_bad7[] = {a0, a2, bad7};
        CHECK(!parse_selector_args(3, argv_bad7, sel, pos, 4, pos_count));
        wchar_t bad8[] = L"--unknown-flag";
        wchar_t* argv_bad8[] = {a0, bad8};
        CHECK(!parse_selector_args(2, argv_bad8, sel, pos, 4, pos_count));
        // Null pointers rejected cleanly.
        CHECK(!parse_selector_args(2, nullptr, sel, pos, 4, pos_count));
        CHECK(!parse_selector_args(1, argv, sel, nullptr, 1, pos_count));
        // Negative signed HighPart LUID hex accepted cleanly.
        wchar_t neg_hi[] = L"ffffffff:00001234";
        wchar_t* argv_neg[] = {a0, a5, neg_hi};
        CHECK(parse_selector_args(3, argv_neg, sel, pos, 4, pos_count));
        CHECK(sel.has_luid && sel.luid.HighPart == -1 && sel.luid.LowPart == 0x1234u);
        // Duplicate flag rejected.
        wchar_t* argv_dup[] = {a0, a2, a3, a2, a3};
        CHECK(!parse_selector_args(5, argv_dup, sel, pos, 4, pos_count));
    }

    // 4. Null candidate array returns InvalidArg, and streaming > 32 adapters detects ambiguity without truncation.
    {
        LUID luid{};
        UINT dev = 0u;
        AdapterSelector sel{};
        CHECK(select_adapter_from_candidates(nullptr, 1u, sel, luid, &dev) == SelectStatus::InvalidArg);

        AdapterCandidate many[40]{};
        for (size_t i = 0u; i < 40u; ++i) {
            many[i] = {0x1414u, 0x008Cu, {static_cast<DWORD>(i + 1u), 0}};
        }
        many[5] = {0x1002u, 0x13FEu, {0x500u, 0}};
        many[38] = {0x1002u, 0x15BFu, {0x600u, 1}};
        CHECK(select_adapter_from_candidates(many, 40u, sel, luid, &dev) == SelectStatus::Ambiguous);
        sel.has_device_id = true;
        sel.device_id = 0x15BFu;
        CHECK(select_adapter_from_candidates(many, 40u, sel, luid, &dev) == SelectStatus::Ok);
        CHECK(dev == 0x15BFu && luid.LowPart == 0x600u && luid.HighPart == 1);
    }

    std::printf("probe-adapter-select: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
