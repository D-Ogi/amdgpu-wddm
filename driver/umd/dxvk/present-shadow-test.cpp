// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// BD-065, BD-440: which presents go through a shadow of the destination's row, and the shadow's allocation
// request, checked against the same allocate_runtime_surface admission a swap-chain buffer passes (stub runtime
// callbacks, no GPU).
#include "present-shadow.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <source_location>
using namespace bc250::umd;
namespace {
void check(bool b,std::source_location at=std::source_location::current()) {
    if (b) return;
    std::cerr << "FAIL present-shadow-test.cpp line " << at.line() << "\n";
    std::abort();
}
int deviceIdentity; unsigned allocates=0,deallocates=0;
BC250_WDDM_ALLOCATION_PRIVATE seenSurface{}; BC250_SURFACE_GPU_ONLY_RECORD seenGroup{}; HANDLE seenResource=&deviceIdentity;
HRESULT APIENTRY allocate(HANDLE h,D3DDDICB_ALLOCATE *a) {
    ++allocates; check(h==&deviceIdentity && a->NumAllocations==1 && a->PrivateDriverDataSize==sizeof(seenGroup));
    seenResource=a->hResource;
    std::memcpy(&seenGroup,a->pPrivateDriverData,sizeof(seenGroup));
    BC250_GDI_ALLOCATION_POLICY policy{};
    check(Bc250SurfaceResourceNoCpuAccess(&seenGroup,sizeof(seenGroup)) &&
          WddmGdiRecordPolicy(&seenGroup,sizeof(seenGroup),&policy) && !policy.CpuVisible && !policy.Cached);
    std::memcpy(&seenSurface,a->pAllocationInfo2[0].pPrivateDriverData,sizeof(seenSurface));
    check(!a->pAllocationInfo2[0].Flags.Primary);
    a->pAllocationInfo2[0].hAllocation=51; a->hKMResource=0; return S_OK;
}
HRESULT APIENTRY deallocate(HANDLE h,const D3DDDICB_DEALLOCATE2 *a) {
    ++deallocates;
    // A shell-owned device allocation is freed by its handle: there is no runtime resource to close.
    check(h==&deviceIdentity && !a->hResource && a->NumAllocations==1 && *a->HandleList==51); return S_OK;
}
DXGI_DDI_PRESENT_FLAGS flags(UINT value) { DXGI_DDI_PRESENT_FLAGS f{}; f.Value=value; return f; }
}
int main() {
    const auto blt=flags(1),flip=flags(2),both=flags(3),none=flags(0);
    constexpr DXGI_FORMAT unnamed=DXGI_FORMAT_UNKNOWN;
    // Session 353 (Stygian, Unity 2017): a windowed blt-model RGBA buffer, no destination.
    check(present_shadow_format(blt,false,unnamed,true,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
    check(present_shadow_format(blt,false,unnamed,true,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    // BD-440 (HLK DXGI WinPresent): a windowed blt-model buffer of the 10-bit row or of the half-float row, no
    // destination. Each row that is not the row of the redirection surface goes to the B8G8R8A8 shadow.
    check(present_shadow_format(blt,false,unnamed,true,DXGI_FORMAT_R10G10B10A2_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
    check(present_shadow_format(blt,false,unnamed,true,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_B8G8R8A8_UNORM);
    // Left alone: a buffer the kernel driver copies as it is, a format that is not presentable, a flip, a flip-model
    // buffer.
    for (DXGI_FORMAT f:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,DXGI_FORMAT_A8_UNORM,
                        DXGI_FORMAT_R32G32B32A32_FLOAT,DXGI_FORMAT_UNKNOWN})
        check(present_shadow_format(blt,false,unnamed,true,f)==DXGI_FORMAT_UNKNOWN);
    for (DXGI_FORMAT b:{DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT}) {
        for (auto f:{flip,both,none})
            check(present_shadow_format(f,false,unnamed,true,b)==DXGI_FORMAT_UNKNOWN);
        check(present_shadow_format(blt,false,unnamed,false,b)==DXGI_FORMAT_UNKNOWN);
    }
    // BD-253 (GOG Galaxy, Qt 6): a named destination, the window's redirection surface opened as a GDI texture in
    // A8R8G8B8. The shadow has its D3DDDI format, as an sRGB view of the same storage does.
    for (DXGI_FORMAT d:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB}) {
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_UNKNOWN);
        check(present_shadow_format(blt,true,d,false,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_UNKNOWN);
        check(present_shadow_format(flip,true,d,true,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_UNKNOWN);
        // BD-440: the same destination, a buffer of the 10-bit row or of the half-float row.
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_R10G10B10A2_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    // A named destination of the buffer's own row, or of a format that the shell does not know or does not present,
    // leaves the buffer as it is.
    for (DXGI_FORMAT d:{DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_A8_UNORM,
                        DXGI_FORMAT_R32G32B32A32_FLOAT,DXGI_FORMAT_UNKNOWN})
        check(present_shadow_format(blt,true,d,true,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_UNKNOWN);
    for (DXGI_FORMAT f:{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT})
        check(present_shadow_format(blt,true,f,true,f)==DXGI_FORMAT_UNKNOWN);
    // A named destination of another row gives the shadow its row. The shadow is an sRGB view when the buffer is
    // one and the row has such a view.
    check(present_shadow_format(blt,true,DXGI_FORMAT_R10G10B10A2_UNORM,true,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_R10G10B10A2_UNORM);
    check(present_shadow_format(blt,true,DXGI_FORMAT_R10G10B10A2_UNORM,true,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)==DXGI_FORMAT_R10G10B10A2_UNORM);
    check(present_shadow_format(blt,true,DXGI_FORMAT_R16G16B16A16_FLOAT,true,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_R16G16B16A16_FLOAT);
    check(present_shadow_format(blt,true,DXGI_FORMAT_R8G8B8A8_UNORM,true,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    check(present_shadow_format(blt,true,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,true,DXGI_FORMAT_R10G10B10A2_UNORM)==DXGI_FORMAT_R8G8B8A8_UNORM);

    // The request: the B8G8R8A8 LB7A row (A8R8G8B8), the engine's 256-byte pitch, whole pages, no runtime resource.
    RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 desc{};
    check(present_shadow_request(1920,1200,DXGI_FORMAT_B8G8R8A8_UNORM,request,desc)==S_OK);
    check(request.surface.Format==D3DDDIFMT_A8R8G8B8 && request.surface.Pitch==7680 && request.surface.Size==9216000 &&
          request.surface.Width==1920 && request.surface.Height==1200);
    check(!request.runtime_resource && !request.primary && !request.shared && !request.displayable && !request.cpu_read &&
          request.no_cpu_access);
    check(desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM && desc.BindFlags==(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE) &&
          desc.Usage==D3D11_USAGE_DEFAULT && desc.MipLevels==1 && desc.ArraySize==1 && desc.SampleDesc.Count==1);
    check(request.texture.Format==UINT(DXGI_FORMAT_B8G8R8A8_UNORM) && request.texture.Shared==0 && request.texture.Access==0);
    // An odd size: pitch rounded up to 256 bytes, rows to 4, size to a page.
    check(present_shadow_request(33,7,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,request,desc)==S_OK);
    check(request.surface.Pitch==256 && request.surface.Size==4096 && request.surface.Format==D3DDDIFMT_A8R8G8B8);
    for (auto bad:{DXGI_FORMAT_A8_UNORM,DXGI_FORMAT_R32G32B32A32_FLOAT,DXGI_FORMAT_UNKNOWN})
        check(present_shadow_request(64,64,bad,request,desc)==E_INVALIDARG);
    // BD-407: the resolve shadow of a multisampled FP16 buffer, 8 bytes a pixel, and of an RGB10A2 buffer.
    check(present_shadow_request(1280,720,DXGI_FORMAT_R16G16B16A16_FLOAT,request,desc)==S_OK);
    check(request.surface.Format==D3DDDIFMT_A16B16G16R16F && request.surface.Pitch==10240 &&
          request.surface.Size==7372800 && desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT && desc.SampleDesc.Count==1);
    check(present_shadow_request(1920,1200,DXGI_FORMAT_R10G10B10A2_UNORM,request,desc)==S_OK);
    check(request.surface.Format==D3DDDIFMT_A2B10G10R10 && request.surface.Pitch==7680);

    // BD-407 (HLK DXGI FSPresentMS): a multisampled blt-model buffer has no allocation, so each Present resolves.
    // Without a destination the resolve has the format of present_shadow_format: each row that is not the row of
    // the redirection surface goes to B8G8R8A8 (BD-440 for the 10-bit row and the half-float row), and a buffer of
    // that row keeps its format.
    check(present_resolve_format(blt,false,unnamed,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
    check(present_resolve_format(blt,false,unnamed,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    for (DXGI_FORMAT f:{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT})
        check(present_resolve_format(blt,false,unnamed,f)==DXGI_FORMAT_B8G8R8A8_UNORM);
    for (DXGI_FORMAT f:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB})
        check(present_resolve_format(blt,false,unnamed,f)==f);
    // A named destination of a known format gives its row (a full-screen Blt present to the primary), and a
    // buffer of that row keeps its format.
    check(present_resolve_format(blt,true,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_B8G8R8A8_UNORM);
    check(present_resolve_format(blt,true,DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R10G10B10A2_UNORM)==DXGI_FORMAT_R10G10B10A2_UNORM);
    check(present_resolve_format(blt,true,DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_R10G10B10A2_UNORM);
    check(present_resolve_format(blt,true,DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_R16G16B16A16_FLOAT);
    check(present_resolve_format(blt,true,unnamed,DXGI_FORMAT_R8G8B8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
    check(present_resolve_format(blt,true,unnamed,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_B8G8R8A8_UNORM);
    // Refused: a flip, no Blt flag, a format without a composed row, A8.
    for (auto f:{flip,both,none})
        check(present_resolve_format(f,false,unnamed,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_UNKNOWN);
    for (DXGI_FORMAT f:{DXGI_FORMAT_A8_UNORM,DXGI_FORMAT_R32G32B32A32_FLOAT,DXGI_FORMAT_UNKNOWN}) {
        check(present_resolve_format(blt,false,unnamed,f)==DXGI_FORMAT_UNKNOWN);
        check(present_resolve_format(blt,true,f,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    // Every resolve format has a shadow request.
    for (DXGI_FORMAT f:{DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_R10G10B10A2_UNORM,
                        DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_B8G8R8A8_UNORM})
        check(present_shadow_request(1920,1200,present_resolve_format(blt,false,unnamed,f),request,desc)==S_OK);
    check(present_shadow_request(0,64,DXGI_FORMAT_B8G8R8A8_UNORM,request,desc)==E_INVALIDARG);
    check(present_shadow_request(16385,64,DXGI_FORMAT_B8G8R8A8_UNORM,request,desc)==E_INVALIDARG);

    // The request passes the same admission as a swap-chain buffer and allocates without a runtime resource.
    RuntimeDevice device; device.hDevice=&deviceIdentity;
    device.KTCallbacks.pfnAllocateCb=allocate; device.KTCallbacks.pfnDeallocate2Cb=deallocate;
    check(present_shadow_request(1920,1200,DXGI_FORMAT_B8G8R8A8_UNORM,request,desc)==S_OK);
    RuntimeSurfaceAllocation allocation{};
    {
        RuntimeDomain::Scope scope(device.domain);
        check(allocate_runtime_surface(device,request,allocation)==S_OK && allocates==1);
        check(!seenResource && allocation.allocation==51 && !allocation.runtime_resource);
        check(seenSurface.Format==D3DDDIFMT_A8R8G8B8 && seenSurface.Pitch==7680 && seenGroup.Shared==0);
        check(deallocate_runtime_surface(device,allocation)==S_OK && deallocates==1 && !allocation.allocation);
        // Opt-in cannot accidentally follow a shared, CPU, runtime-owned or displayable request.
        auto bad=request;bad.shared=true;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
        bad=request;bad.primary=true;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
        bad=request;bad.cpu_read=true;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
        bad=request;bad.runtime_resource=&deviceIdentity;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
        bad=request;bad.displayable=true;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
        bad=request;bad.texture.CpuAccessFlags=D3D11_CPU_ACCESS_READ;
        check(allocate_runtime_surface(device,bad,allocation)==E_INVALIDARG && allocates==1);
    }
    std::cout << "PASS present shadow: a blt-model buffer of another row than the destination's (BD-065, BD-440), "
        "BGRA LB7A request admitted, multisampled blt-model buffers resolve (BD-407)\n";
    return 0;
}
