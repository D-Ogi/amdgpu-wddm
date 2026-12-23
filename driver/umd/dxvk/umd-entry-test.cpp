// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "adapter-config.h"
#include "../../contract/amdgpu_driver_package.h"
#include "../../contract/bc250_adapter_identity.h"
#include "../../contract/bc250_scanout_caps.h"
#include <string>
#include <cstdio>
#include <cstdlib>
using namespace bc250::umd;
#define CHECK(x) do{if(!(x)){std::printf("FAIL line %d\n",__LINE__);std::abort();}}while(0)
HRESULT APIENTRY query(HANDLE,const D3DDDICB_QUERYADAPTERINFO *args) {
    CHECK(args && args->PrivateDriverDataSize==BC250_SCANOUT_CAPS_TOTAL);
    bc250_adapter_identity identity{BC250_ADAPTER_IDENTITY_MAGIC,1,24,123,0,0};
    std::memcpy(static_cast<unsigned char *>(args->pPrivateDriverData)+BC250_ADAPTER_IDENTITY_OFFSET,&identity,sizeof(identity));
    return S_OK;
}
void write_record(const std::wstring &path,const AdapterConfigRecord &record,DWORD length=sizeof(AdapterConfigRecord)) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    CHECK(file!=INVALID_HANDLE_VALUE);DWORD count=0;
    CHECK(WriteFile(file,&record,length,&count,nullptr) && count==length);CloseHandle(file);
}
int wmain(int argc,wchar_t **argv) {
    CHECK(argc==2);
    const std::wstring dll=argv[1];const auto slash=dll.find_last_of(L"\\/");CHECK(slash!=std::wstring::npos);
    const auto config=dll.substr(0,slash+1)+AMDGPU_D3D11_CONFIG_FILE;
    DeleteFileW(config.c_str());
    HMODULE module=LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    CHECK(module);
    auto open=reinterpret_cast<HRESULT(APIENTRY *)(D3D10DDIARG_OPENADAPTER *)>(GetProcAddress(module,"OpenAdapter10_2"));
    CHECK(open && open(nullptr)==E_INVALIDARG);
    D3D10_2DDI_ADAPTERFUNCS table{};std::memset(&table,0xA5,sizeof(table));const auto before=table;
    D3DDDI_ADAPTERCALLBACKS callbacks{};callbacks.pfnQueryAdapterInfoCb=query;
    D3D10DDIARG_OPENADAPTER args{};args.pAdapterCallbacks=&callbacks;args.pAdapterFuncs_2=&table;
    int identity=0;args.hRTAdapter.handle=&identity;args.hAdapter.pDrvPrivate=&identity;
    CHECK(FAILED(open(&args)) && args.hAdapter.pDrvPrivate==&identity && !std::memcmp(&before,&table,sizeof(table)));
    AdapterConfigRecord record{};record.magic=adapter_config_magic;record.version=1;record.size=sizeof(record);
    record.maximum=D3D_FEATURE_LEVEL_11_0;record.compute=1;
    std::memset(record.engine_sha256,1,32);std::memset(record.icd_sha256,2,32);
    write_record(config,record,sizeof(record)-1);CHECK(open(&args)==E_INVALIDARG);
    record.version=2;write_record(config,record);CHECK(open(&args)==E_INVALIDARG);record.version=1;
    record.reserved=1;write_record(config,record);CHECK(open(&args)==E_INVALIDARG);record.reserved=0;
    record.doubles=2;write_record(config,record);CHECK(open(&args)==E_INVALIDARG);record.doubles=0;
    record.compute=0;write_record(config,record);CHECK(open(&args)==E_INVALIDARG);record.compute=1;
    CHECK(args.hAdapter.pDrvPrivate==&identity && !std::memcmp(&before,&table,sizeof(table)));
    write_record(config,record);CHECK(open(&args)==S_OK && args.hAdapter.pDrvPrivate!=&identity);
    UINT32 entries=0;CHECK(table.pfnGetSupportedVersions(args.hAdapter,&entries,nullptr)==S_OK && entries==1);
    D3D11DDI_3DPIPELINESUPPORT_CAPS pipelines{};D3D10_2DDIARG_GETCAPS capArgs{};
    capArgs.Type=D3D11DDICAPS_3DPIPELINESUPPORT;capArgs.pData=&pipelines;capArgs.DataSize=sizeof(pipelines);
    CHECK(table.pfnGetCaps(args.hAdapter,&capArgs)==S_OK && pipelines.Caps==7);
    CHECK(table.pfnCloseAdapter(args.hAdapter)==S_OK);
    // Version 2 (FL12). This LUID names no adapter, so the sparse policy cannot be read: FL11_1 only.
    AdapterConfigRecord2 record2{};record2.magic=adapter_config_magic;record2.version=2;record2.size=sizeof(record2);
    record2.maximum=D3D_FEATURE_LEVEL_12_1;record2.compute=1;record2.logic_op=1;
    record2.tiled_tier=2;record2.typed_uav_loads=1;record2.rovs=1;record2.conservative_tier=1;
    std::memset(record2.engine_sha256,1,32);std::memset(record2.icd_sha256,2,32);
    auto write2=[&](const AdapterConfigRecord2 &r,DWORD length) {
        HANDLE file=CreateFileW(config.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        CHECK(file!=INVALID_HANDLE_VALUE);DWORD count=0;
        CHECK(WriteFile(file,&r,length,&count,nullptr) && count==length);CloseHandle(file);
    };
    args.hAdapter.pDrvPrivate=&identity;
    write2(record2,sizeof(AdapterConfigRecord));CHECK(open(&args)==E_INVALIDARG);
    record2.rovs=0;write2(record2,sizeof(record2));CHECK(open(&args)==E_INVALIDARG);record2.rovs=1;
    record2.version=1;write2(record2,sizeof(record2));CHECK(open(&args)==E_INVALIDARG);record2.version=2;
    CHECK(args.hAdapter.pDrvPrivate==&identity);
    write2(record2,sizeof(record2));CHECK(open(&args)==S_OK && args.hAdapter.pDrvPrivate!=&identity);
    entries=0;CHECK(table.pfnGetSupportedVersions(args.hAdapter,&entries,nullptr)==S_OK && entries==1);
    CHECK(table.pfnGetCaps(args.hAdapter,&capArgs)==S_OK && pipelines.Caps==15);
    CHECK(table.pfnCloseAdapter(args.hAdapter)==S_OK);
    record2.version=3;write2(record2,sizeof(record2));
    AdapterConfiguration decoded{};
    CHECK(decode_adapter_config(record2,decoded)==S_OK && decoded.authenticode);
    CHECK(open(&args)==S_OK);CHECK(table.pfnCloseAdapter(args.hAdapter)==S_OK);
    record2.version=4;write2(record2,sizeof(record2));CHECK(open(&args)==E_INVALIDARG);
    record2.version=2;
    CHECK(decode_adapter_config(record2,decoded)==S_OK && !decoded.authenticode);
    CHECK(FreeLibrary(module));CHECK(DeleteFileW(config.c_str()));
    std::puts("PASS exported OpenAdapter10_2: missing/malformed configuration, v1/v2/v3 records, negotiation and close (no GPU)");
}
