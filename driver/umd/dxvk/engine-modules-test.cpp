// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "engine-abi.h"
#include "engine-modules.h"
#include "artifact-hash.h"
#include <cstdlib>
#include <iostream>
#include <string>
using namespace bc250::umd;
int wmain(int argc,wchar_t **argv) {
    if (argc!=4 || std::wcslen(argv[2])!=64 || std::wcslen(argv[3])!=64) return 2;
    unsigned char digest[32]{}, imageDigest[32]{};
    for(unsigned input=2;input<=3;++input) for(unsigned i=0;i<32;++i) {
        wchar_t pair[]={argv[input][2*i],argv[input][2*i+1],0};wchar_t *end=nullptr;
        const auto value=std::wcstoul(pair,&end,16);
        if(end!=pair+2 || value>255) return 2;
        (input==2?digest:imageDigest)[i]=static_cast<unsigned char>(value);
    }
    {
        VerifiedArtifact artifact;
        if(artifact.open(argv[1],digest)!=S_OK)std::abort();
        HANDLE write=CreateFileW(argv[1],GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(write!=INVALID_HANDLE_VALUE){CloseHandle(write);std::abort();}
        if(GetLastError()!=ERROR_SHARING_VIOLATION)std::abort();
    }
    for (const wchar_t *p:std::initializer_list<const wchar_t *>{nullptr,L"",L"x",L"C:",L"C:engine.dll",L"engine.dll",L"\\engine.dll",L"\\\\host\\share\\engine.dll"})
        if (EngineModules::absolute_path(p)) std::abort();
    if (!EngineModules::absolute_path(argv[1])) std::abort();
    EngineModules modules;
    unsigned char wrong[32]{};
    if(modules.open(argv[1],argv[1],digest,nullptr)!=E_INVALIDARG || modules.loaded())std::abort();
    if(modules.open(argv[1],argv[1],wrong,digest)!=HRESULT_FROM_WIN32(ERROR_CRC) || modules.loaded())std::abort();
    if(modules.open(argv[1],argv[1],digest,wrong)!=HRESULT_FROM_WIN32(ERROR_CRC) || modules.loaded())std::abort();
    if(GetModuleHandleW(argv[1]))std::abort();  // not loaded before the first successful open
    if(modules.open(argv[1],argv[1],digest,digest)!=S_OK || !modules.loaded())std::abort();
    modules.close();
    // BD-315: the open pinned the module (module-pin.h): close() dropped the references, the module stays loaded.
    if(!GetModuleHandleW(argv[1]))std::abort();
    // v3 uses the Windows image digest, including the same file lock and rollback.
    if(modules.open(argv[1],argv[1],wrong,imageDigest,true)!=HRESULT_FROM_WIN32(ERROR_CRC) || modules.loaded())std::abort();
    if(modules.open(argv[1],argv[1],imageDigest,wrong,true)!=HRESULT_FROM_WIN32(ERROR_CRC) || modules.loaded())std::abort();
    if(modules.open(argv[1],argv[1],imageDigest,imageDigest,true)!=S_OK || !modules.loaded())std::abort();
    HANDLE changed=CreateFileW(argv[1],GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(changed!=INVALID_HANDLE_VALUE){CloseHandle(changed);std::abort();}
    if(GetLastError()!=ERROR_SHARING_VIOLATION)std::abort();
    modules.close();
    if (modules.open(L"engine.dll",argv[1])!=E_INVALIDARG || modules.loaded()) std::abort();
    if (modules.open(argv[1],argv[1])!=S_OK || !modules.loaded() || !modules.functions().CreateDevice) std::abort();
    if (modules.open(argv[1],argv[1])!=E_UNEXPECTED || !modules.loaded()) std::abort();
    modules.close(); modules.close();
    if (modules.loaded() || modules.functions().CreateDevice || modules.get_instance_proc_addr()) std::abort();
    const std::wstring missing=std::wstring(argv[1])+L".absent";
    if (SUCCEEDED(modules.open(argv[1],missing.c_str())) || modules.loaded() || modules.functions().CreateDevice) std::abort();
    if (modules.open(argv[1],argv[1])!=S_OK) std::abort();
    modules.close();
    HMODULE fixture=LoadLibraryExW(argv[1],nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!fixture) std::abort();
    auto mode=reinterpret_cast<void (APIENTRY *)(UINT)>(GetProcAddress(fixture,"SetFixtureMode"));
    if (!mode) std::abort();
    for (UINT i=1;i<=3;++i) {
        mode(i);
        const HRESULT expected=i==3 ? E_FAIL : E_NOINTERFACE;
        if (modules.open(argv[1],argv[1])!=expected || modules.loaded() || modules.functions().CreateDevice) std::abort();
    }
    if (!compatible_engine_abi(0x10001,0x10000) || compatible_engine_abi(0x10000,0x10001) || compatible_engine_abi(0x20000,0x10000)) std::abort();
    mode(4);
    if (modules.open(argv[1],argv[1])!=S_OK) std::abort();
    modules.close();
    if (!FreeLibrary(fixture)) std::abort();
    if (!GetModuleHandleW(argv[1])) std::abort();  // pinned: no FreeLibrary unloads it
    std::cout << "PASS DLL loader positive fixture, rollback, retry, path controls and module pin (no GPU)\n";
}
