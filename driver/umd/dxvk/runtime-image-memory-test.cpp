// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "runtime-image-memory.h"
#include "runtime-texture.h"
#include "runtime-surface.h"
#include "runtime-surface-allocation.h"
#include "../../contract/bc250_hosted_va.h"
#include "runtime-surface-format.h"
#include "../../contract/bc250_nv12_layout.h"
#include "../../kmd/dcn_translate.h"
#include <cstdlib>
#include <iostream>
using namespace bc250::umd;
namespace {
int identity; unsigned allocations,bindings,frees,checks;
// BD-253: the identity the hosted ICD knows the device by, RuntimeDevice::host_identity, not the runtime handle.
void *hostIdentity=nullptr;
VkDeviceMemory memory=(VkDeviceMemory)(uintptr_t(7));
VkResult allocationResult=VK_SUCCESS,bindResult=VK_SUCCESS;
uint32_t lastImportSType=0u;
uint32_t lastImportFlags=0u;
bool nv12Prepare=false;
VkMemoryRequirements nv12Memory{8192,256,2};
VkSubresourceLayout nv12Planes[2]{{0,4096,256,0,0},{4096,2048,256,0,0}};
void check(bool b) { ++checks; if (!b) { std::cerr << "FAIL image-memory check " << checks << '\n'; std::abort(); } }
void VKAPI_CALL requirements(VkDevice,VkImage,VkMemoryRequirements *r) { *r=nv12Prepare ? nv12Memory : VkMemoryRequirements{4096,256,2}; }
VkResult VKAPI_CALL allocate(VkDevice,const VkMemoryAllocateInfo *a,const VkAllocationCallbacks *,VkDeviceMemory *m) {
    ++allocations;
    auto *i=static_cast<const bc250_host_import *>(a->pNext);
    auto *d=static_cast<const VkMemoryDedicatedAllocateInfo *>(i->pNext);
    // BD-412: the hosted winsys (radv_wddm2_bo_from_hosted, mesa-wddm2-runtime-queues 0007) refuses an import
    // whose VA or size is not whole pages.
    if ((i->va&4095) || (i->size&4095)) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    lastImportSType=i->sType;
    lastImportFlags=i->flags;
    check(i->identity==hostIdentity && i->allocation==31 && i->va==BC250_HOSTED_VA_MIN && i->size==8192 && d->image);
    check(d->sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO && a->allocationSize==(nv12Prepare ? nv12Memory.size : 4096) && a->memoryTypeIndex==1);
    if (allocationResult==VK_SUCCESS) *m=memory; return allocationResult;
}
VkResult VKAPI_CALL bind(VkDevice,VkImage,VkDeviceMemory m,VkDeviceSize offset) { ++bindings; check(m==memory && !offset); return bindResult; }
void VKAPI_CALL release(VkDevice,VkDeviceMemory m,const VkAllocationCallbacks *) { ++frees; check(m==memory); }
}
namespace {
unsigned imageCreates=0,imageDestroys=0;
bool badPitch=false;
VkImageCreateInfo createdInfo{};
const VkFormat viewFormats[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB};
const VkImageFormatListCreateInfo formatList{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,nullptr,2,viewFormats};
VkResult VKAPI_CALL image_create(VkDevice,const VkImageCreateInfo *info,const VkAllocationCallbacks *,VkImage *out) {
    createdInfo=*info; ++imageCreates; check(info->usage==VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    *out=(VkImage)(uintptr_t(2)); return VK_SUCCESS;
}
void VKAPI_CALL image_destroy(VkDevice,VkImage,const VkAllocationCallbacks *) { ++imageDestroys; }
void VKAPI_CALL image_layout(VkDevice,VkImage,const VkImageSubresource *sub,VkSubresourceLayout *out) {
    if (nv12Prepare) {
        check((sub->aspectMask==VK_IMAGE_ASPECT_PLANE_0_BIT || sub->aspectMask==VK_IMAGE_ASPECT_PLANE_1_BIT) &&
            !sub->mipLevel && !sub->arrayLayer);
        *out=nv12Planes[sub->aspectMask==VK_IMAGE_ASPECT_PLANE_1_BIT ? 1 : 0]; return;
    }
    check(sub->aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && !sub->mipLevel && !sub->arrayLayer);
    *out={0,4096,badPitch ? 512u : 256u,0,0};
}
}
namespace {
HRESULT textureWait=S_OK,textureWrap=S_OK; ULONG remainingRefs=0;
unsigned releases=0;
bool failA8Rtv=false;
HRESULT failA8Hr=E_INVALIDARG;
VkResult failA8RetryAllocResult=VK_SUCCESS;
VkFormat describedFormat=VK_FORMAT_R8G8B8A8_UNORM;
HRESULT describe_texture(void *,const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *i) {
    *i={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; i->imageType=VK_IMAGE_TYPE_2D; i->format=describedFormat;
    i->pNext=&formatList; i->flags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    i->extent={64,16,1}; i->mipLevels=i->arrayLayers=1; i->samples=VK_SAMPLE_COUNT_1_BIT;
    i->usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; i->tiling=VK_IMAGE_TILING_OPTIMAL; return S_OK;
}
HRESULT wrap_texture(void *,const D3D11_TEXTURE2D_DESC1 *desc,const VkImageCreateInfo *info,VkImage,ID3D11Texture2D **t) {
    check(info && info->tiling==VK_IMAGE_TILING_LINEAR && info->usage==VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    check(info->extent.width==64 && info->extent.height==16);
    check(info->pNext==&formatList && info->flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    check(createdInfo.pNext==info->pNext && createdInfo.flags==info->flags && createdInfo.tiling==info->tiling);
    if (failA8Rtv && desc && (desc->BindFlags&D3D11_BIND_RENDER_TARGET)) {
        if (failA8RetryAllocResult!=VK_SUCCESS) {
            allocationResult=failA8RetryAllocResult;
            failA8RetryAllocResult=VK_SUCCESS;
        }
        return failA8Hr;
    }
    if (SUCCEEDED(textureWrap)) *t=reinterpret_cast<ID3D11Texture2D *>(uintptr_t(9)); return textureWrap;
}
HRESULT wait_texture(void *,ID3D11Texture2D *) { return textureWait; }
ULONG release_texture(ID3D11Texture2D *) { ++releases; return remainingRefs; }
}
namespace {
UINT64 surfaceFence=0;
RuntimeSurface *closingSurface=nullptr;
unsigned surfaceAllocates=0,surfaceUnmaps=0,surfaceDeallocates=0;
bool failSurfaceDeallocate=false,failSurfaceResident=false;
bool failSurfaceAllocate=false;
HRESULT lostSurfaceDeallocate=S_OK;
HRESULT APIENTRY surface_allocate(HANDLE h,D3DDDICB_ALLOCATE *a) {
    check(h==&identity); ++surfaceAllocates;
    if (nv12Prepare) {
        const auto *n=static_cast<const BC250_WDDM_NV12_PRIVATE *>(a->pAllocationInfo2[0].pPrivateDriverData);
        check(Bc250Nv12PrivateValid(n,a->pAllocationInfo2[0].PrivateDriverDataSize));
        check(n->SurfaceOffset==nv12Planes[0].offset && n->ChromaOffset==nv12Planes[1].offset &&
            n->ChromaPitch==nv12Planes[1].rowPitch && n->Surface.Size==nv12Memory.size);
    }
    if (failSurfaceAllocate) return E_OUTOFMEMORY;
    a->pAllocationInfo2[0].hAllocation=31; return S_OK;
}
HRESULT APIENTRY surface_deallocate(HANDLE,const D3DDDICB_DEALLOCATE2 *a) {
    check((a->hResource==&identity && !a->NumAllocations) || (a->NumAllocations==1 && *a->HandleList==31));
    check(closingSurface && !closingSurface->texture.image.image && !closingSurface->texture.image.memory && !closingSurface->texture.texture);
    check(!a->Flags.Value);
    if (failSurfaceDeallocate) return E_FAIL;
    if (lostSurfaceDeallocate!=S_OK) return lostSurfaceDeallocate;
    ++surfaceDeallocates; return S_OK;
}
HRESULT APIENTRY surface_map(HANDLE,D3DDDI_MAPGPUVIRTUALADDRESS *m) {
    check(m->hAllocation==31 && m->SizeInPages==2);
    check(!m->BaseAddress && m->MinimumAddress==BC250_HOSTED_VA_MIN && m->MaximumAddress==BC250_HOSTED_VA_MAX);
    m->VirtualAddress=BC250_HOSTED_VA_MIN; m->PagingFenceValue=5; return E_PENDING;
}
HRESULT APIENTRY surface_resident(HANDLE,D3DDDI_MAKERESIDENT *r) {
    check(r->hPagingQueue==7 && r->NumAllocations==1 && *r->AllocationList==31 &&
          r->Flags.CantTrimFurther==1 && !r->Flags.MustSucceed && !r->Flags.Reserved &&
          r->Flags.Value==1 && !r->PriorityList);
    if (failSurfaceResident) return E_OUTOFMEMORY;
    r->PagingFenceValue=9; return E_PENDING;
}
HRESULT APIENTRY surface_unmap(HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS *m) {
    check(m->BaseAddress==BC250_HOSTED_VA_MIN && m->Size==8192);
    check(closingSurface && !closingSurface->texture.texture && !closingSurface->texture.image.image && !closingSurface->texture.image.memory);
    ++surfaceUnmaps;
    std::abort(); // Surface close must never release VA separately from allocation.
}
}
namespace {
#pragma warning(push)
#pragma warning(disable:4100)
struct ImportEngine final : IBc250DxvkDevice2 {
    bool supported=true; unsigned drops=0,wraps=0; HRESULT wrapResult=S_OK;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **p) override {
        check(id==__uuidof(IBc250DxvkDevice2)); *p=nullptr;
        if (!supported) return E_NOINTERFACE;
        *p=static_cast<IBc250DxvkDevice2 *>(this); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { ++drops; return 1; }
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID riid, void **device) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID riid, void **context) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *desc, REFIID riid,
                                                   void **shader) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *layout,
                                                        ID3D11InputLayout **inputLayout) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT format, VkFormat *vkFormat,
                                                      UINT *elementSize) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *desc,
                                                         VkImageCreateInfo *info) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *desc, VkImage image,
                                                               ID3D11Texture2D **texture) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *resource) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *resource, UINT subresource) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *source, UINT subresource) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *resources, UINT count) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *blt) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *d,
        const VkImageCreateInfo *i,VkImage image,ID3D11Texture2D **t) override {
        check(d && i && i->tiling==VK_IMAGE_TILING_LINEAR && image); ++wraps;
        if (SUCCEEDED(wrapResult)) *t=reinterpret_cast<ID3D11Texture2D *>(uintptr_t(9));
        return wrapResult;
    }
} importEngine;
#pragma warning(pop)
}
int main() {
    RuntimeDevice runtime; runtime.hDevice=&identity;
    // BD-253: the owner's own address is the identity, and the switch gives the runtime handle as before.
    hostIdentity=runtime.host_identity();
    check(hostIdentity==&runtime && hostIdentity!=static_cast<void *>(&identity));
    runtime.legacy_host_identity=true; check(runtime.host_identity()==&identity); runtime.legacy_host_identity=false;
    VkDevice device=reinterpret_cast<VkDevice>(uintptr_t(1)); VkImage image=(VkImage)(uintptr_t(2));
    ImageMemoryDispatch dispatch{requirements,allocate,bind,release};
    VkPhysicalDeviceMemoryProperties properties{}; properties.memoryTypeCount=2; properties.memoryTypes[1].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    bc250_host_import imported{}; imported.sType=BC250_HOST_IMPORT_STYPE; imported.identity=hostIdentity;
    imported.allocation=31; imported.va=BC250_HOSTED_VA_MIN; imported.size=8192;
    VkDeviceMemory out=VK_NULL_HANDLE;
    auto run=[&]() { return import_runtime_image_memory(runtime,device,image,dispatch,properties,imported,out); };
    check(run()==E_INVALIDARG && !allocations);
    RuntimeDomain::Scope scope(runtime.domain);
    imported.size=100; check(run()==E_INVALIDARG && !allocations); imported.size=8192;
    ++imported.va; check(run()==E_INVALIDARG && !allocations); --imported.va;
    imported.identity=nullptr; check(run()==E_INVALIDARG && !allocations);
    // The runtime handle is not this device's identity any more: an import that names it is refused.
    imported.identity=&identity; check(run()==E_INVALIDARG && !allocations); imported.identity=hostIdentity;
    allocationResult=VK_ERROR_OUT_OF_DEVICE_MEMORY; check(run()==E_OUTOFMEMORY && !out && !bindings && !frees);
    allocationResult=VK_SUCCESS; bindResult=VK_ERROR_DEVICE_LOST;
    check(run()==D3DDDIERR_DEVICEREMOVED && !out && frees==1);
    bindResult=VK_SUCCESS; check(run()==S_OK && out==memory && allocations==3 && bindings==2 && frees==1);
    check(run()==E_UNEXPECTED && allocations==3);
    RuntimeImageDispatch imageDispatch{image_create,image_destroy,image_layout,dispatch};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType=VK_IMAGE_TYPE_2D; info.extent={64,16,1}; info.mipLevels=info.arrayLayers=1;
    info.format=VK_FORMAT_R8G8B8A8_UNORM; info.samples=VK_SAMPLE_COUNT_1_BIT;
    info.tiling=VK_IMAGE_TILING_LINEAR; info.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    RuntimeImage importedImage{};
    auto createImage=[&]() { return create_linear_runtime_image(runtime,device,imageDispatch,properties,info,imported,256,256,importedImage); };
    badPitch=true; check(createImage()==E_INVALIDARG && imageDestroys==1 && allocations==3 && !importedImage.image);
    badPitch=false; bindResult=VK_ERROR_DEVICE_LOST;
    check(createImage()==D3DDDIERR_DEVICEREMOVED && imageDestroys==2 && frees==2 && !importedImage.image);
    bindResult=VK_SUCCESS; check(createImage()==S_OK && importedImage.image && importedImage.memory);
    destroy_runtime_image(device,imageDispatch,importedImage);
    check(!importedImage.image && !importedImage.memory && imageDestroys==3 && frees==3);
    destroy_runtime_image(device,imageDispatch,importedImage);
    info.extent.height=UINT32_MAX; check(createImage()==E_INVALIDARG && imageCreates==3);
    info.extent.height=16; info.tiling=VK_IMAGE_TILING_OPTIMAL; check(createImage()==E_NOTIMPL && imageCreates==3);
    // Composed formats at their texel size (M14.1): the engine's A8 image (A8_UNORM_KHR, or R8_UNORM
    // with a swizzle) has 1-byte texels, RGBA16F 8-byte ones. A row of another size is refused.
    auto createRow=[&](VkDeviceSize pitch,VkDeviceSize rowBytes) {
        return create_linear_runtime_image(runtime,device,imageDispatch,properties,info,imported,pitch,rowBytes,importedImage);
    };
    info.tiling=VK_IMAGE_TILING_LINEAR;
    for (VkFormat format:{VK_FORMAT_A8_UNORM_KHR,VK_FORMAT_R8_UNORM}) {
        info.format=format; const unsigned created=imageCreates;
        check(createRow(256,256)==E_INVALIDARG && imageCreates==created);
        check(createRow(256,64)==S_OK && importedImage.image && imageCreates==created+1);
        destroy_runtime_image(device,imageDispatch,importedImage);
    }
    info.format=VK_FORMAT_R16G16B16A16_SFLOAT; info.extent.height=8; badPitch=true; // layout pitch 512
    const unsigned createdBeforeHalf=imageCreates;
    check(createRow(512,256)==E_INVALIDARG && imageCreates==createdBeforeHalf);
    check(createRow(512,512)==S_OK && importedImage.image && imageCreates==createdBeforeHalf+1);
    destroy_runtime_image(device,imageDispatch,importedImage);
    info.format=VK_FORMAT_R16_SFLOAT; check(createRow(256,128)==E_NOTIMPL && imageCreates==createdBeforeHalf+1);
    info.format=VK_FORMAT_R8G8B8A8_UNORM; info.extent.height=16; badPitch=false;
    TextureImportDispatch textureDispatch{&identity,describe_texture,wrap_texture,wait_texture,release_texture};
    D3D11_TEXTURE2D_DESC1 textureDesc{}; textureDesc.Width=64; textureDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    // A device that queued GPU work: the closes below need the kernel's proof (BD-198, device_queued_no_work).
    HostBridge bridge{}; bridge.device=&runtime; bridge.gpu_work_calls=1;
    RuntimeTexture texture{};
    auto makeTexture=[&]() { return create_runtime_texture(runtime,device,imageDispatch,textureDispatch,properties,textureDesc,imported,256,texture); };
    textureWrap=E_OUTOFMEMORY;
    check(makeTexture()==E_OUTOFMEMORY && !texture.texture && !texture.image.image);
    textureWrap=S_OK; check(makeTexture()==S_OK && texture.texture);
    const unsigned beforeDestroy=imageDestroys;
    textureWait=E_FAIL;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,texture)==E_FAIL && !releases && imageDestroys==beforeDestroy);
    textureWait=S_OK;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,texture)==S_OK && releases==1 && !texture.image.image);
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,texture)==S_OK && releases==1);
    check(makeTexture()==S_OK); remainingRefs=1;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,texture)==E_UNEXPECTED && texture.retained && texture.image.image);
    const unsigned retainedDestroy=imageDestroys;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,texture)==E_UNEXPECTED && imageDestroys==retainedDestroy && releases==2);
    // An A8 texture's logical row is its width in bytes; a format outside the table never reaches the engine.
    RuntimeTexture atlas{}; remainingRefs=0;
    describedFormat=VK_FORMAT_A8_UNORM_KHR; textureDesc.Format=DXGI_FORMAT_A8_UNORM;
    check(create_runtime_texture(runtime,device,imageDispatch,textureDispatch,properties,textureDesc,imported,256,atlas)==S_OK && atlas.texture);
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,atlas)==S_OK && !atlas.image.image && releases==3);
    // BD-253: a wait that reports a lost device closes the texture only when the kernel has ended the device's work
    // (a fence of the bridge reads the lost value). A latched loss alone, or another failure, keeps it.
    describedFormat=VK_FORMAT_R8G8B8A8_UNORM; textureDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    RuntimeTexture lost{};
    check(create_runtime_texture(runtime,device,imageDispatch,textureDispatch,properties,textureDesc,imported,256,lost)==S_OK);
    textureWait=DXGI_ERROR_DEVICE_RESET; bridge.device_lost=true;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,lost)==DXGI_ERROR_DEVICE_RESET &&
          lost.texture && releases==3);
    UINT64 fenceValue=7; bridge.progress[2].cpu_address=&fenceValue;
    check(!kernel_ended_device_work(bridge) &&
          close_runtime_texture(bridge,device,imageDispatch,textureDispatch,lost)==DXGI_ERROR_DEVICE_RESET && lost.texture);
    fenceValue=UINT64_MAX; textureWait=E_FAIL;
    check(kernel_ended_device_work(bridge) &&
          close_runtime_texture(bridge,device,imageDispatch,textureDispatch,lost)==E_FAIL && lost.texture);
    textureWait=DXGI_ERROR_DEVICE_REMOVED;
    check(close_runtime_texture(bridge,device,imageDispatch,textureDispatch,lost)==S_OK && !lost.texture &&
          !lost.image.image && releases==4);
    // BD-198: a lost device that queued no GPU work needs no proof of the kernel: its texture closes at once.
    {
        RuntimeTexture unused{};
        bridge.progress[2]={}; bridge.gpu_work_calls=0;
        check(create_runtime_texture(runtime,device,imageDispatch,textureDispatch,properties,textureDesc,imported,256,unused)==S_OK);
        const unsigned releasedBefore=releases;
        check(!kernel_ended_device_work(bridge) &&
              close_runtime_texture(bridge,device,imageDispatch,textureDispatch,unused)==S_OK && !unused.texture &&
              releases==releasedBefore+1);
        bridge.gpu_work_calls=1; bridge.drain_tried=false;
    }
    UINT64 presentValue=UINT64_MAX; bridge.progress[2]={}; bridge.present_cpu=&presentValue;
    check(kernel_ended_device_work(bridge));
    bridge.present_cpu=nullptr; bridge.device_lost=false; textureWait=S_OK;
    check(!kernel_ended_device_work(bridge));
    textureDesc.Format=DXGI_FORMAT_R16_FLOAT; const unsigned createsBeforeUnknown=imageCreates;
    check(create_runtime_texture(runtime,device,imageDispatch,textureDispatch,properties,textureDesc,imported,256,atlas)==E_NOTIMPL);
    check(!atlas.texture && !atlas.image.image && imageCreates==createsBeforeUnknown);
    describedFormat=VK_FORMAT_R8G8B8A8_UNORM; textureDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    runtime.KTCallbacks.pfnAllocateCb=surface_allocate;
    runtime.KTCallbacks.pfnDeallocate2Cb=surface_deallocate;
    runtime.KTCallbacks.pfnMapGpuVirtualAddressCb=surface_map;
    runtime.KTCallbacks.pfnMakeResidentCb=surface_resident;
    runtime.KTCallbacks.pfnFreeGpuVirtualAddressCb=surface_unmap;
    SurfacePagingQueue queue{7,8,&surfaceFence};
    RuntimeSurfaceRequest request{};
    request.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,64,16,256,D3DDDIFMT_A8B8G8R8,8192};
    textureDesc.Height=16; textureDesc.MipLevels=textureDesc.ArraySize=1;
    textureDesc.SampleDesc.Count=1; textureDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    RuntimeSurface surface; closingSurface=&surface;
    auto begin=[&]() { return begin_runtime_surface(runtime,queue,request,textureDesc,surface); };
    auto finish=[&]() { return finish_runtime_surface(device,imageDispatch,textureDispatch,properties,surface); };
    auto close=[&]() { return close_runtime_surface(bridge,device,imageDispatch,textureDispatch,surface); };
    textureDesc.Height=15; check(begin()==E_INVALIDARG && !surfaceAllocates); textureDesc.Height=16;
    check(begin()==S_FALSE && surfaceAllocates==1 && !surface.texture.texture);
    check(begin()==E_UNEXPECTED && surfaceAllocates==1);
    unsigned previousCreates=imageCreates;
    check(finish()==S_FALSE && imageCreates==previousCreates);
    surfaceFence=5; check(finish()==S_FALSE && imageCreates==previousCreates);
    surfaceFence=9; remainingRefs=0;
    check(finish()==S_OK && surface.phase==SurfacePhase::ready && surface.texture.texture);
    check(finish()==S_OK && imageCreates==previousCreates+1);
    textureWait=E_FAIL;
    check(close()==E_FAIL && !surfaceUnmaps && !surfaceDeallocates);
    check(finish()==E_UNEXPECTED); // A closing resource cannot be republished.
    textureWait=S_OK; failSurfaceDeallocate=true;
    check(close()==E_FAIL && !surface.texture.image.image && surface.mapping.address && !surfaceDeallocates);
    const unsigned releasedOnce=releases;
    failSurfaceDeallocate=false; check(close()==S_OK && surfaceDeallocates==1 && releases==releasedOnce);
    check(close()==S_OK && surfaceDeallocates==1 && surface.phase==SurfacePhase::empty);
    // BD-253: a Deallocate2 that reports a lost device. Without the kernel's proof the surface keeps its allocation;
    // with it the close completes, and the kernel frees the allocation together with the device. This path does not
    // wait (DestroyResource runs on the application's thread), and a FALSE is not kept.
    check(begin()==S_FALSE && finish()==S_OK && surface.allocation.allocation);
    lostSurfaceDeallocate=D3DDDIERR_DEVICEREMOVED; bridge.device_lost=true;
    UINT64 surfaceProgress=3; bridge.progress[1].cpu_address=&surfaceProgress;
    const ULONGLONG lostStart=GetTickCount64();
    check(close()==D3DDDIERR_DEVICEREMOVED && surface.allocation.allocation && !bridge.drain_tried);
    check(GetTickCount64()-lostStart<500);
    surfaceProgress=UINT64_MAX;
    check(close()==S_OK && !surface.allocation.allocation && surface.phase==SurfacePhase::empty && surfaceDeallocates==1);
    lostSurfaceDeallocate=S_OK; bridge.device_lost=false; bridge.progress[1]={};
    surfaceFence=0; failSurfaceResident=true;
    check(begin()==E_OUTOFMEMORY && surface.mapping.address && !surface.mapping.resident);
    check(finish()==E_UNEXPECTED && close()==S_OK && surfaceDeallocates==2 && !surface.mapping.address && !surfaceUnmaps);
    surfaceFence=5; check(close()==S_OK && surfaceDeallocates==2);
    failSurfaceResident=false; surfaceFence=9;
    check(begin()==S_FALSE); textureWrap=E_OUTOFMEMORY;
    check(finish()==E_OUTOFMEMORY && surface.phase==SurfacePhase::failed);
    check(close()==S_OK && surfaceDeallocates==3); textureWrap=S_OK;
    check(begin()==S_FALSE && finish()==S_OK); remainingRefs=1;
    const unsigned unmappedBeforeRetention=surfaceUnmaps;
    check(close()==E_UNEXPECTED && surface.texture.retained);
    check(close()==E_UNEXPECTED && surfaceUnmaps==unmappedBeforeRetention && surfaceDeallocates==3);
    surface.phase=SurfacePhase::quarantined; surface.allocation.runtime_resource=nullptr;
    const unsigned beforeQuarantineFree=surfaceDeallocates,beforeQuarantineRelease=releases;
    check(close()==E_UNEXPECTED && surfaceDeallocates==beforeQuarantineFree && releases==beforeQuarantineRelease);
    RuntimeSurface adopted; closingSurface=&adopted;
    RuntimeSurfaceAllocation opened{&identity,31,77};
    const unsigned allocationsBeforeAdopt=surfaceAllocates;
    textureDesc.Height=15;
    check(adopt_runtime_surface(runtime,queue,opened,request.surface,textureDesc,adopted)==E_INVALIDARG);
    check(opened.allocation==31 && !adopted.owner);
    textureDesc.Height=16; surfaceFence=0; failSurfaceResident=true;
    check(adopt_runtime_surface(runtime,queue,opened,request.surface,textureDesc,adopted)==E_OUTOFMEMORY);
    check(!opened.allocation && adopted.allocation.kernel_resource==77 && adopted.mapping.address);
    check(surfaceAllocates==allocationsBeforeAdopt);
    check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,adopted)==S_OK && !adopted.mapping.address && !surfaceUnmaps);
    surfaceFence=5;
    check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,adopted)==S_OK);
    opened={&identity,31,77}; surfaceFence=9; failSurfaceResident=false; remainingRefs=0;
    check(adopted.vidpn_source==BC250_VIDPN_SOURCE_UNINITIALIZED);
    check(adopt_runtime_surface(runtime,queue,opened,request.surface,textureDesc,adopted)==S_FALSE);
    check(adopted.vidpn_source==BC250_VIDPN_SOURCE_UNINITIALIZED);
    check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,adopted)==S_OK);
    check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,adopted)==S_OK);
    check(adopted.vidpn_source==BC250_VIDPN_SOURCE_UNINITIALIZED);
    check(surfaceAllocates==allocationsBeforeAdopt && !opened.runtime_resource);
    // DWM surface interop: bare D3DDDIFMT_X8R8G8B8 -> B8G8R8X8_UNORM, E26R v3 B8G8R8X8_UNORM_SRGB,
    // surface metadata (opened, bare_open, primary, scanout, record) preserved & cleared on close.
    {
        BC250_WDDM_ALLOCATION_PRIVATE x8Surface=request.surface;
        x8Surface.Format=D3DDDIFMT_X8R8G8B8;
        D3D11_TEXTURE2D_DESC1 x8Desc=textureDesc;
        x8Desc.Format=DXGI_FORMAT_B8G8R8X8_UNORM;
        x8Desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        BC250_SURFACE_RESOURCE_PRIVATE x8Rec{};
        x8Rec.Magic=BC250_SURFACE_RESOURCE_MAGIC; x8Rec.Version=2; x8Rec.Shared=1;
        x8Rec.Access=BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT;
        x8Rec.Width=64; x8Rec.Height=16; x8Rec.MipLevels=1; x8Rec.ArraySize=1;
        x8Rec.Format=UINT(DXGI_FORMAT_B8G8R8X8_UNORM); x8Rec.SampleCount=1;
        describedFormat=VK_FORMAT_B8G8R8A8_UNORM;
        RuntimeSurface x8Adopted; closingSurface=&x8Adopted;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,x8Surface,x8Desc,x8Adopted,nullptr,nullptr,false,&x8Rec,true)==S_FALSE);
        check(x8Adopted.opened && x8Adopted.bare_open && x8Adopted.primary && !x8Adopted.scanout &&
              x8Adopted.record.Version==2 && x8Adopted.record.Format==UINT(DXGI_FORMAT_B8G8R8X8_UNORM));
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==S_OK &&
              x8Adopted.phase==SurfacePhase::ready && x8Adopted.texture.texture);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        check(!x8Adopted.opened && !x8Adopted.bare_open && !x8Adopted.primary && !x8Adopted.scanout &&
              !x8Adopted.record.Magic);
        // E26R v3 B8G8R8X8_UNORM_SRGB PRIMARY|SCANOUT over A8R8G8B8 LB7A storage:
        // opened client scanout surfaces must NOT carry BC250_HOST_IMPORT_PRIMARY.
        BC250_WDDM_ALLOCATION_PRIVATE bgraSurface=request.surface;
        bgraSurface.Format=D3DDDIFMT_A8R8G8B8;
        D3D11_TEXTURE2D_DESC1 x8SrgbDesc=x8Desc;
        x8SrgbDesc.Format=DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
        x8Rec.Version=BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
        x8Rec.Access=BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT;
        x8Rec.Format=UINT(DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
        describedFormat=VK_FORMAT_B8G8R8A8_SRGB;
        opened={&identity,31,77}; surfaceFence=9;
        lastImportSType=0u; lastImportFlags=0xFFFFFFFFu;
        check(adopt_runtime_surface(runtime,queue,opened,bgraSurface,x8SrgbDesc,x8Adopted,nullptr,nullptr,false,&x8Rec,false)==S_FALSE);
        check(x8Adopted.opened && !x8Adopted.bare_open && x8Adopted.primary && x8Adopted.scanout);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==S_OK &&
              x8Adopted.phase==SurfacePhase::ready &&
              lastImportSType==BC250_HOST_IMPORT_STYPE && lastImportFlags==0u);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        // Adopted E26R v3 DISPLAYABLE|SCANOUT also omits BC250_HOST_IMPORT_PRIMARY.
        x8Rec.Access=BC250_SURFACE_RESOURCE_DISPLAYABLE|BC250_SURFACE_RESOURCE_SCANOUT;
        opened={&identity,31,77}; surfaceFence=9;
        lastImportSType=0u; lastImportFlags=0xFFFFFFFFu;
        check(adopt_runtime_surface(runtime,queue,opened,bgraSurface,x8SrgbDesc,x8Adopted,nullptr,nullptr,false,&x8Rec,false)==S_FALSE);
        check(x8Adopted.opened && !x8Adopted.bare_open && !x8Adopted.primary && x8Adopted.scanout);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==S_OK &&
              x8Adopted.phase==SurfacePhase::ready &&
              lastImportSType==BC250_HOST_IMPORT_STYPE && lastImportFlags==0u);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        // Created begin_runtime_surface scanout (not opened) STILL passes BC250_HOST_IMPORT_PRIMARY.
        {
            RuntimeSurfaceRequest scanoutReq=request;
            scanoutReq.shared=true; scanoutReq.primary=true; scanoutReq.scanout=true;
            scanoutReq.surface=bgraSurface;
            scanoutReq.texture=x8Rec;
            scanoutReq.texture.Access=BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT;
            scanoutReq.texture.Format=UINT(DXGI_FORMAT_B8G8R8A8_UNORM);
            D3D11_TEXTURE2D_DESC1 scanoutDesc=textureDesc;
            scanoutDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            describedFormat=VK_FORMAT_B8G8R8A8_UNORM;
            RuntimeSurface scanoutCreated; closingSurface=&scanoutCreated;
            surfaceFence=9;
            lastImportSType=0u; lastImportFlags=0u;
            check(begin_runtime_surface(runtime,queue,scanoutReq,scanoutDesc,scanoutCreated)==S_FALSE);
            check(!scanoutCreated.opened && scanoutCreated.primary && scanoutCreated.scanout);
            check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,scanoutCreated)==S_OK &&
                  scanoutCreated.phase==SurfacePhase::ready &&
                  lastImportSType==BC250_HOST_IMPORT_FLAGS_STYPE && lastImportFlags==BC250_HOST_IMPORT_PRIMARY);
            check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,scanoutCreated)==S_OK);
            closingSurface=&x8Adopted;
        }
        // BD-168 parity: bare-opened A8_UNORM linear surface falls back from SRV|RTV to SRV-only on non-OOM failure.
        BC250_WDDM_ALLOCATION_PRIVATE a8Surface=request.surface;
        a8Surface.Format=D3DDDIFMT_A8; a8Surface.Pitch=256; a8Surface.Size=8192;
        D3D11_TEXTURE2D_DESC1 a8Desc=textureDesc;
        a8Desc.Format=DXGI_FORMAT_A8_UNORM;
        a8Desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        describedFormat=VK_FORMAT_R8_UNORM;
        failA8Rtv=true; failA8Hr=E_INVALIDARG;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,a8Surface,a8Desc,x8Adopted,nullptr,nullptr,false,nullptr,true)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==S_OK &&
              x8Adopted.phase==SurfacePhase::ready && x8Adopted.desc.BindFlags==D3D11_BIND_SHADER_RESOURCE &&
              x8Adopted.texture.texture);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        // Retry failing with VK_ERROR_DEVICE_LOST or VK_ERROR_OUT_OF_DEVICE_MEMORY must propagate, not be swallowed.
        failA8RetryAllocResult=VK_ERROR_DEVICE_LOST;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,a8Surface,a8Desc,x8Adopted,nullptr,nullptr,false,nullptr,true)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==D3DDDIERR_DEVICEREMOVED &&
              x8Adopted.phase==SurfacePhase::failed);
        allocationResult=VK_SUCCESS;
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        failA8RetryAllocResult=VK_ERROR_OUT_OF_DEVICE_MEMORY;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,a8Surface,a8Desc,x8Adopted,nullptr,nullptr,false,nullptr,true)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==E_OUTOFMEMORY &&
              x8Adopted.phase==SurfacePhase::failed);
        allocationResult=VK_SUCCESS;
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        // Negative controls: no fallback on E_OUTOFMEMORY, no fallback on non-bare open, no fallback on BGRA8.
        failA8Hr=E_OUTOFMEMORY;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,a8Surface,a8Desc,x8Adopted,nullptr,nullptr,false,nullptr,true)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==E_OUTOFMEMORY &&
              x8Adopted.phase==SurfacePhase::failed);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        failA8Hr=E_INVALIDARG;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,a8Surface,a8Desc,x8Adopted,nullptr,nullptr,false,nullptr,false)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==E_INVALIDARG &&
              x8Adopted.phase==SurfacePhase::failed);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        describedFormat=VK_FORMAT_B8G8R8A8_UNORM;
        D3D11_TEXTURE2D_DESC1 bgraDesc=a8Desc; bgraDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        opened={&identity,31,77}; surfaceFence=9;
        check(adopt_runtime_surface(runtime,queue,opened,bgraSurface,bgraDesc,x8Adopted,nullptr,nullptr,false,nullptr,true)==S_FALSE);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,x8Adopted)==E_INVALIDARG &&
              x8Adopted.phase==SurfacePhase::failed);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,x8Adopted)==S_OK);
        failA8Rtv=false;
        describedFormat=VK_FORMAT_R8G8B8A8_UNORM;
        closingSurface=&adopted;
    }
    // BD-412: a record whose size is not whole pages, as the KMD writes for a window's GDI surface
    // (DcnSharedTextureLayout: pitch * rows rounded up to 4, 2816 * 520 = 357.5 pages at 656x519). The
    // contract lets the producer do that (Bc250SharedSurfaceGeometry) and the mapping covers whole pages, so the
    // import names the mapped range. Before the fix the import carried the record's 4100 bytes, the winsys
    // refused it, and the open failed (the windowed blt-model Present of every such window).
    {
        BC250_WDDM_ALLOCATION_PRIVATE ragged=request.surface; ragged.Size=4100;
        RuntimeSurface partial; closingSurface=&partial;
        opened={&identity,31,77};
        check(adopt_runtime_surface(runtime,queue,opened,ragged,textureDesc,partial)==S_FALSE);
        check(partial.bytes==4100 && partial.mapping.bytes==8192);
        check(finish_runtime_surface(device,imageDispatch,textureDispatch,properties,partial)==S_OK &&
              partial.phase==SurfacePhase::ready && partial.texture.texture);
        check(close_runtime_surface(bridge,device,imageDispatch,textureDispatch,partial)==S_OK);
        closingSurface=&adopted;
    }
    // BD-412: the KMD's GDI type-1 layout against the import rule, for every width the shell can open: the import
    // range (the mapping, whole pages) is at least the record's size, and the record passes the shared geometry rule.
    for (unsigned long w=1;w<=4096;++w) {
        for (unsigned long h:{1ul,2ul,3ul,4ul,5ul,7ul,16ul,63ul,64ul,480ul,519ul,843ul,1080ul,2160ul}) {
            unsigned long pitch=0; unsigned long long bytes=0;
            check(DcnSharedTextureLayout(w,h,&pitch,&bytes)!=0);
            BC250_WDDM_ALLOCATION_PRIVATE kmd{BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,w,h,pitch,D3DDDIFMT_A8R8G8B8,bytes};
            check(runtime_surface_geometry(kmd,4));
            const UINT64 mapped=runtime_surface_mapped_bytes(bytes);
            if ((mapped&4095) || mapped<bytes || mapped-bytes>4095) check(false);
        }
    }
    auto realDispatch=texture_import_dispatch(importEngine);
    ID3D11Texture2D *wrapped=nullptr;
    info.tiling=VK_IMAGE_TILING_LINEAR;
    check(realDispatch.wrap(realDispatch.engine,&textureDesc,&info,image,&wrapped)==S_OK);
    check(wrapped && importEngine.wraps==1 && importEngine.drops==1);
    importEngine.supported=false; wrapped=nullptr;
    check(realDispatch.wrap(realDispatch.engine,&textureDesc,&info,image,&wrapped)==E_NOINTERFACE);
    check(!wrapped && importEngine.wraps==1 && importEngine.drops==1);
    importEngine.supported=true; importEngine.wrapResult=E_INVALIDARG;
    check(realDispatch.wrap(realDispatch.engine,&textureDesc,&info,image,&wrapped)==E_INVALIDARG);
    check(!wrapped && importEngine.wraps==2 && importEngine.drops==2);
    // NV12 preparation measures both components of the same retained image.
    // No memory import or KMD allocation is allowed while discovering layout.
    nv12Prepare=true;
    info.format=VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    info.extent={64,16,1}; info.flags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT|VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    info.pNext=&formatList;
    RuntimeImage preparedImage{}; RuntimeImageLayout preparedLayout{};
    const unsigned memoryBefore=allocations,bindBefore=bindings,allocateBefore=surfaceAllocates;
    auto prepare=[&]() { return prepare_linear_runtime_image(runtime,device,imageDispatch,info,preparedImage,preparedLayout); };
    auto refused=[&]() {
        const unsigned destroyed=imageDestroys;
        check(prepare()==E_INVALIDARG && !preparedImage.image && !preparedImage.memory && !preparedLayout.planes);
        check(imageDestroys==destroyed+1 && allocations==memoryBefore && bindings==bindBefore);
    };
    check(prepare()==S_OK && preparedLayout.planes==2 && preparedLayout.plane[1].offset==4096 &&
        preparedLayout.plane[1].rowPitch==256 && preparedLayout.memory.size==8192);
    check(createdInfo.flags==info.flags && createdInfo.pNext==info.pNext);
    const unsigned retainedCreates=imageCreates;
    check(prepare()==E_UNEXPECTED && imageCreates==retainedCreates && preparedImage.image);
    destroy_runtime_image(device,imageDispatch,preparedImage);
    // Retain measured padding/offset rather than computing UV as width*height.
    nv12Planes[1]={6144,2048,256,0,0};
    check(prepare()==S_OK && preparedLayout.plane[1].offset==6144);
    destroy_runtime_image(device,imageDispatch,preparedImage);
    nv12Planes[1]={4096,2048,256,0,0};
    nv12Planes[1].rowPitch=UINT64_MAX; refused(); nv12Planes[1].rowPitch=256;
    nv12Planes[1].offset=2048; refused(); nv12Planes[1].offset=4096;
    nv12Planes[1].offset=UINT64_MAX-31; refused(); nv12Planes[1].offset=4096;
    nv12Planes[1].size=2047; refused(); nv12Planes[1].size=2048;
    // An odd UV offset splits a two-byte sample: refused by the integrity rule on any GPU.
    nv12Planes[1].offset=4097; refused(); nv12Planes[1].offset=4096;
    // Another GPU's layout answer (64-byte row padding, UV right after Y) is admitted: the UMD applies no display
    // engine's 256-byte alignment or size limit (the DCN201 limits are the KMD's, dcn_nv12_layout_test.c).
    nv12Planes[0]={0,3072,192,0,0}; nv12Planes[1]={3072,1536,192,0,0}; nv12Memory.size=4608;
    check(prepare()==S_OK && preparedLayout.plane[0].rowPitch==192 && preparedLayout.plane[1].offset==3072);
    destroy_runtime_image(device,imageDispatch,preparedImage);
    {
        const BC250_NV12_STORAGE other{64,16,192,192,4608,0,3072};
        check(Bc250Nv12StorageIntegrity(&other));
        const BC250_NV12_STORAGE dcn{64,16,256,256,8192,0,4096};
        check(Bc250Nv12StorageIntegrity(&dcn));
        const BC250_NV12_STORAGE wide{16384,16,16384,16384,16384ull*24,0,16384ull*16};
        check(Bc250Nv12StorageIntegrity(&wide));  // past the DCN201 extent limit: not a UMD rule
        const BC250_NV12_STORAGE oddPitch{64,16,192,193,4608,0,3072};
        check(!Bc250Nv12StorageIntegrity(&oddPitch));
        const BC250_NV12_STORAGE overlap{64,16,192,192,4608,0,2048};
        check(!Bc250Nv12StorageIntegrity(&overlap));
        const BC250_NV12_STORAGE outside{64,16,192,192,4607,0,3072};
        check(!Bc250Nv12StorageIntegrity(&outside));
        const BC250_NV12_STORAGE narrow{64,16,62,192,4608,0,3072};
        check(!Bc250Nv12StorageIntegrity(&narrow));
        check(!Bc250Nv12StorageIntegrity(nullptr));
    }
    nv12Planes[0]={0,4096,256,0,0}; nv12Planes[1]={4096,2048,256,0,0}; nv12Memory.size=8192;
    nv12Memory.size=6143; refused(); nv12Memory.size=8192;
    nv12Memory.alignment=3; refused(); nv12Memory.alignment=256;
    nv12Memory.memoryTypeBits=0; refused(); nv12Memory.memoryTypeBits=2;
    const unsigned noCreate=imageCreates;
    info.extent.width=63; check(prepare()==E_INVALIDARG && imageCreates==noCreate); info.extent.width=64;
    info.flags|=VK_IMAGE_CREATE_DISJOINT_BIT;
    check(prepare()==E_NOTIMPL && imageCreates==noCreate); info.flags&=~VK_IMAGE_CREATE_DISJOINT_BIT;
    check(allocations==memoryBefore && bindings==bindBefore && surfaceAllocates==allocateBefore);
    // Actual producer -> AllocateCb -> pending paging -> import -> teardown.
    // The record uses a padded UV offset different from Y pitch*height.
    nv12Planes[1].offset=6144; describedFormat=VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    textureDesc={64,16,1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,0,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    RuntimeSurfaceRequest planarRequest{};
    planarRequest.runtime_resource=&identity;
    planarRequest.surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,BC250_WDDM_NV12_VERSION,64,16,0,BC250_NV12_D3DDDI_FORMAT,0};
    planarRequest.texture={BC250_SURFACE_RESOURCE_MAGIC,BC250_SURFACE_RESOURCE_TEXTURE_VERSION,0,0,
        64,16,1,1,DXGI_FORMAT_NV12,1,0,D3D11_USAGE_DEFAULT,0,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
    RuntimeSurface planarSurface; closingSurface=&planarSurface;
    const RuntimeSurfacePreparation preparation{device,&imageDispatch,&textureDispatch};
    auto planarBegin=[&]() { return begin_runtime_surface(runtime,queue,planarRequest,textureDesc,planarSurface,&preparation); };
    auto planarFinish=[&]() { return finish_runtime_surface(device,imageDispatch,textureDispatch,properties,planarSurface); };
    auto planarClose=[&]() { return close_runtime_surface(bridge,device,imageDispatch,textureDispatch,planarSurface); };
    surfaceFence=0;
    check(planarBegin()==S_FALSE && planarSurface.texture.image.image && !planarSurface.texture.image.memory &&
        planarSurface.nv12.ChromaOffset==6144 && planarSurface.nv12.Surface.Size==8192);
    const unsigned preparedCreates=imageCreates;
    check(planarFinish()==S_FALSE && imageCreates==preparedCreates);
    surfaceFence=9; check(planarFinish()==S_OK && imageCreates==preparedCreates && planarSurface.texture.texture);
    const auto wire=planarSurface.nv12;
    check(planarClose()==S_OK && !planarSurface.texture.image.image && !planarSurface.owner);
    failSurfaceAllocate=true;
    check(planarBegin()==E_OUTOFMEMORY && planarSurface.texture.image.image && !planarSurface.allocation.allocation);
    check(planarClose()==S_OK && !planarSurface.texture.image.image); failSurfaceAllocate=false;
    // An opener must use the exported layout exactly and must not consume an
    // allocation when its newly prepared image cannot match that record.
    RuntimeSurfaceAllocation nvOpened{&identity,31,77};
    auto badWire=wire; badWire.ChromaOffset=5120;
    check(adopt_runtime_surface(runtime,queue,nvOpened,badWire.Surface,textureDesc,planarSurface,&badWire,&preparation)==E_INVALIDARG &&
        nvOpened.allocation==31 && !planarSurface.owner && !planarSurface.texture.image.image);
    check(adopt_runtime_surface(runtime,queue,nvOpened,wire.Surface,textureDesc,planarSurface,&wire,&preparation)==S_FALSE &&
        !nvOpened.allocation && planarSurface.nv12.ChromaOffset==6144);
    const unsigned openedCreates=imageCreates;
    check(planarFinish()==S_OK && imageCreates==openedCreates);
    check(planarClose()==S_OK);
    nv12Prepare=false;
    // This test uses synthetic handles only, never an actual allocation/image.
    std::cout << "PASS image import and surface lifecycle: " << checks << " checks, pending paging, teardown order, failure retention, NV12 preparation (mock callbacks)\n";
}
