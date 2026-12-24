// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Read-only probe of the adapter's instance policy: what the system answers for the policy value of the
// adapter's software key. No device, no ICD, no engine. Run under an external bounded process Job.
#include "instance-policy.h"
#include "probe-adapter-select.h"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
namespace {
template<class Function> Function system_entry(HMODULE module,const char* name) noexcept {
    const auto address=GetProcAddress(module,name);Function entry{};
    static_assert(sizeof(entry)==sizeof(address));std::memcpy(&entry,&address,sizeof(entry));return entry;
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc==2 && !wcscmp(argv[1],L"--help")){
        std::puts("instance-policy-probe [--device-id <hex>] [--luid <high:low>]; no device, external watchdog required");
        return 0;
    }
    native12::probe::AdapterSelector selector{};
    const wchar_t* pos[1]{};
    int pos_count=0;
    if(!native12::probe::parse_selector_args(argc,argv,selector,pos,0,pos_count) || pos_count!=0){
        std::puts("instance-policy-probe [--device-id <hex>] [--luid <high:low>]; no device, external watchdog required");
        return 2;
    }
    LUID luid{};UINT matched_device=0u;
    if(!native12::probe::find_dxgi_adapter(selector,luid,&matched_device))return 1;
    std::printf("selected adapter device_id=0x%04x luid=%08lx:%08lx\n",
        matched_device,static_cast<unsigned long>(luid.HighPart),static_cast<unsigned long>(luid.LowPart));
    HMODULE gdi=LoadLibraryExW(L"gdi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);if(!gdi)return 1;
    const native12::MemoryPolicyKmt kmt{
        system_entry<PFND3DKMT_OPENADAPTERFROMLUID>(gdi,"D3DKMTOpenAdapterFromLuid"),
        system_entry<PFND3DKMT_QUERYADAPTERINFO>(gdi,"D3DKMTQueryAdapterInfo"),
        system_entry<PFND3DKMT_CLOSEADAPTER>(gdi,"D3DKMTCloseAdapter")};
    native12::SparsePolicy policy{};D3DKMT_HANDLE unresolved{};
    const HRESULT hr=native12::query_sparse_policy(luid,kmt,&policy,&unresolved);
    FreeLibrary(gdi);
    std::printf("instance-policy hr=%08lx sparse=%u source=%u status=%08lx unresolved=%u\n",static_cast<unsigned long>(hr),
        unsigned(policy.sparse),static_cast<unsigned>(policy.source),static_cast<unsigned long>(policy.status),
        unsigned(unresolved!=0));
    return hr==S_OK && !unresolved?0:1;
}
