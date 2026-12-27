/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "../d3d12/memory-policy.h"
#include <cstring>
namespace bc250::umd {
// The memory budgets of the calling process on one adapter, for the log line of a refused surface. The kernel refuses
// a residency request with E_OUTOFMEMORY when one of the two groups is used up, and the status does not say which one:
// a shared surface can fail while the video memory is almost empty. The query needs an adapter handle and no device.
struct MemoryBudgetKmt {
    PFND3DKMT_OPENADAPTERFROMLUID open=nullptr;
    PFND3DKMT_QUERYVIDEOMEMORYINFO query=nullptr;
    PFND3DKMT_CLOSEADAPTER close=nullptr;
};
struct MemoryGroupBudget { UINT64 used=0, budget=0; };
// The answer of one query. status: the open and the two reads, and S_OK only when all of them gave an exact
// success. The two group numbers come with that success alone, because half an answer would read as an empty
// group. close_status: the close of the adapter handle, apart from status, because a failed close does not make
// the numbers wrong, and a read failure must not hide it. unresolved: the handle that a failed close left open.
struct MemoryBudgets {
    HRESULT status=S_OK, close_status=S_OK;
    D3DKMT_HANDLE unresolved=0;
    MemoryGroupBudget local, system;
};
inline MemoryBudgets query_memory_budgets(UINT64 luid,const MemoryBudgetKmt &kmt) noexcept {
    using native12::memory_policy_detail::status_result;
    MemoryBudgets answer{};
    if (!luid || !kmt.open || !kmt.query || !kmt.close) { answer.status=E_INVALIDARG; return answer; }
    D3DKMT_OPENADAPTERFROMLUID opened{};
    std::memcpy(&opened.AdapterLuid,&luid,sizeof(luid));
    const NTSTATUS status=kmt.open(&opened);
    // A refusal gives no handle, whatever it left in the field, so nothing of it is read or closed.
    if (status<0) { answer.status=status_result(status); return answer; }
    native12::memory_policy_detail::AdapterHandle adapter(opened.hAdapter,kmt.close,&answer.unresolved);
    const auto read=[&](D3DKMT_MEMORY_SEGMENT_GROUP group,MemoryGroupBudget &out) {
        D3DKMT_QUERYVIDEOMEMORYINFO info{};   // hProcess null: the calling process
        info.hAdapter=opened.hAdapter; info.MemorySegmentGroup=group;
        const HRESULT result=status_result(kmt.query(&info));
        out={info.CurrentUsage,info.Budget};
        return result;
    };
    MemoryGroupBudget local,system;
    if (status!=0 || !opened.hAdapter) answer.status=E_UNEXPECTED;
    else answer.status=read(D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL,local);
    if (answer.status==S_OK) answer.status=read(D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL,system);
    answer.close_status=adapter.close();
    if (answer.status==S_OK) { answer.local=local; answer.system=system; }
    return answer;
}
// The entries of gdi32.dll, read once. gdi32.dll is loaded in every process that has a D3D11 device.
inline const MemoryBudgetKmt &system_memory_budget_kmt() noexcept {
    static const MemoryBudgetKmt kmt=[] {
        MemoryBudgetKmt entries{};
        HMODULE gdi=GetModuleHandleW(L"gdi32.dll");
        if (!gdi) gdi=LoadLibraryExW(L"gdi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (gdi) {
            const auto entry=[gdi](const char *name) { return reinterpret_cast<void *>(GetProcAddress(gdi,name)); };
            entries.open=reinterpret_cast<PFND3DKMT_OPENADAPTERFROMLUID>(entry("D3DKMTOpenAdapterFromLuid"));
            entries.query=reinterpret_cast<PFND3DKMT_QUERYVIDEOMEMORYINFO>(entry("D3DKMTQueryVideoMemoryInfo"));
            entries.close=reinterpret_cast<PFND3DKMT_CLOSEADAPTER>(entry("D3DKMTCloseAdapter"));
        }
        return entries;
    }();
    return kmt;
}
}
