// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Production table dispatch and owner initialization; controlled engine/kernel callbacks.
// WARP supplies real COM devices/resources without a window. This is not a hosted-GPU rendering test.
#include "ddi-wddm2.h"
#include "ddi-wddm22.h"
#include "ddi-shader.h"
#include "ddi-table.h"
#include "ddi-resource.h"
#include "ddi-buffer-binding.h"
#include "ddi-transfer.h"
#include "engine-abi.h"
#include "log-lines-test.h"
#include "../../contract/bc250_hosted_va.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
using namespace bc250::umd;
namespace {
#define REQUIRE(x) do { if(!(x)){std::printf("FAIL present batch line %d\n",__LINE__);std::fflush(stdout);std::abort();} } while(0)
DeviceOwner *active;
ID3D11Device *comDevice;
ID3D11DeviceContext *comContext;
ID3D11Resource *lastResource;
UINT lastSubresource;
D3DKMT_HANDLE lastAllocation;
int identity,presentContext,renderA,renderB,opaque;
UINT64 presentCpu=0,renderCpuA=0,renderCpuB=0;
std::string order;
unsigned submissions,callbacks;
bool refuseRetire=false;
ID3D11Resource *retiringResource;
struct Engine final : IBc250DxvkDevice4 {
    ULONG refs=1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if(id!=__uuidof(IBc250DxvkDevice4)){*out=nullptr;return E_NOINTERFACE;}
        *out=static_cast<IBc250DxvkDevice4 *>(this);AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {return --refs;}
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override {return comDevice->QueryInterface(id,out);}
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override {return comContext->QueryInterface(id,out);}
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *resource) override {
        REQUIRE(order=="Q" && resource==retiringResource);order+='E';return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override {return S_OK;}
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *source,UINT subresource) override {
        REQUIRE(active->runtime().domain.entered() && source==lastResource && subresource==lastSubresource);
        REQUIRE(order.empty());order+='F';++submissions;
        comContext->Flush();
        // Both contexts publish NEW progress during the single global flush.
        active->bridge().progress[0]={1,61,19,&renderCpuA};
        active->bridge().progress[1]={2,63,29,&renderCpuB};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE TrimMemory() override {return S_OK;}
    HRESULT STDMETHODCALLTYPE TakeDeferredError() override {return S_OK;}
} engine;
VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
VkResult VKAPI_PTR createInstance(const VkInstanceCreateInfo *,const VkAllocationCallbacks *,VkInstance *out){*out=reinterpret_cast<VkInstance>(1);return VK_SUCCESS;}
void VKAPI_PTR destroyInstance(VkInstance,const VkAllocationCallbacks *){}
VkResult VKAPI_PTR enumerate(VkInstance,uint32_t *count,VkPhysicalDevice *out){*count=1;if(out)*out=reinterpret_cast<VkPhysicalDevice>(2);return VK_SUCCESS;}
void VKAPI_PTR properties(VkPhysicalDevice,VkPhysicalDeviceProperties2 *out){
    auto *id=static_cast<VkPhysicalDeviceIDProperties *>(out->pNext);UINT64 luid=1;
    std::memcpy(id->deviceLUID,&luid,sizeof(luid));id->deviceLUIDValid=VK_TRUE;
}
VkResult VKAPI_PTR createDevice(VkPhysicalDevice,const VkDeviceCreateInfo *,const VkAllocationCallbacks *,VkDevice *out){*out=reinterpret_cast<VkDevice>(3);return VK_SUCCESS;}
void VKAPI_PTR destroyDevice(VkDevice,const VkAllocationCallbacks *){}
void VKAPI_PTR getQueue(VkDevice,uint32_t,uint32_t,VkQueue *out){*out=reinterpret_cast<VkQueue>(4);}
PFN_vkVoidFunction VKAPI_PTR get(VkInstance,const char *name){
#define ENTRY(n,f) if(!std::strcmp(name,n))return reinterpret_cast<PFN_vkVoidFunction>(f)
    ENTRY("vkCreateInstance",createInstance);ENTRY("vkDestroyInstance",destroyInstance);
    ENTRY("vkEnumeratePhysicalDevices",enumerate);ENTRY("vkGetPhysicalDeviceProperties2",properties);
    ENTRY("vkCreateDevice",createDevice);ENTRY("vkDestroyDevice",destroyDevice);ENTRY("vkGetDeviceQueue",getQueue);
#undef ENTRY
    return nullptr;
}
HRESULT APIENTRY adapter(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_ADAPTER_INFO *out){out->MaxFeatureLevel=D3D_FEATURE_LEVEL_11_0;return S_OK;}
HRESULT APIENTRY requirements(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_DEVICE_REQUIREMENTS *out){out->Features=&features;return S_OK;}
void APIENTRY freeRequirements(BC250_DXVK_DEVICE_REQUIREMENTS *){}
HRESULT APIENTRY createEngine(const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **out){engine.refs=1;*out=&engine;return S_OK;}
HRESULT APIENTRY createContext(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL *out){out->hContext=&presentContext;return S_OK;}
HRESULT APIENTRY destroyContext(HANDLE,const D3DDDICB_DESTROYCONTEXT *){return S_OK;}
HRESULT APIENTRY destroySync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *){return S_OK;}
void APIENTRY setError(D3D10DDI_HRTCORELAYER,HRESULT){REQUIRE(false);}
HRESULT APIENTRY createSync(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *out){
    REQUIRE(order=="F");order+='C';out->hSyncObject=62;
    out->Info.MonitoredFence.FenceValueCPUVirtualAddress=&presentCpu;return S_OK;
}
HRESULT APIENTRY wait(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *in){
    REQUIRE(order=="FC" || order=="F");REQUIRE(in->hContext==&presentContext && in->ObjectCount==2);
    REQUIRE(in->ObjectHandleArray[0]==61 && in->MonitoredFenceValueArray[0]==19);
    REQUIRE(in->ObjectHandleArray[1]==63 && in->MonitoredFenceValueArray[1]==29);order+='W';return S_OK;
}
HRESULT APIENTRY callback(HANDLE,DXGIDDICB_PRESENT *in){
    REQUIRE(order=="FCW" || order=="FW");REQUIRE(in->hSrcAllocation==lastAllocation && !in->hDstAllocation);
    REQUIRE(in->pDXGIContext==&opaque && in->hContext==&presentContext);++callbacks;order+='P';return S_OK;
}
HRESULT APIENTRY signal(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *in){
    REQUIRE(order=="FCWP" || order=="FWP");REQUIRE(in->ObjectCount==1 && in->ObjectHandleArray[0]==62);
    presentCpu=in->MonitoredFenceValueArray[0];order+='S';return S_OK;
}
HRESULT APIENTRY retire(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *in){
    REQUIRE(order.empty() && in->ObjectCount==1 && in->ObjectHandleArray[0]==62);
    REQUIRE(in->FenceValueArray[0]==active->bridge().present_value);order+='Q';
    if(refuseRetire)return E_FAIL;
    presentCpu=in->FenceValueArray[0];REQUIRE(SetEvent(in->hAsyncEvent));return S_OK;
}
ULONG releaseTexture(ID3D11Texture2D *texture){REQUIRE(order=="QE");order+='R';return texture->Release();}
void VKAPI_PTR releaseImage(VkDevice,VkImage,const VkAllocationCallbacks *){REQUIRE(order=="QER");order+='D';}
void VKAPI_PTR releaseMemory(VkDevice,VkDeviceMemory,const VkAllocationCallbacks *){REQUIRE(order=="QERD");order+='M';}
}
void test_present_batches(){
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0,_WRITE_ABORT_MSG|_CALL_REPORTFAULT);
    const HMODULE module=LoadLibraryExW(L"d3d11.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);REQUIRE(module);
    const auto create=reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(module,"D3D11CreateDevice"));REQUIRE(create);
    REQUIRE(SUCCEEDED(create(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&comDevice,nullptr,&comContext)));
    DeviceOwner owner;active=&owner;DdiDeviceHandle storage{&owner};
    D3DDDI_DEVICECALLBACKS kt{};kt.pfnCreateContextVirtualCb=createContext;kt.pfnDestroyContextCb=destroyContext;
    kt.pfnDestroySynchronizationObjectCb=destroySync;kt.pfnCreateSynchronizationObject2Cb=createSync;
    kt.pfnWaitForSynchronizationObjectFromGpuCb=wait;kt.pfnSignalSynchronizationObjectFromGpu2Cb=signal;
    kt.pfnWaitForSynchronizationObjectFromCpuCb=retire;
    D3D10DDI_CORELAYER_DEVICECALLBACKS um{};um.pfnSetErrorCb=setError;
    DXGI_DDI_BASE_CALLBACKS dxgi{};dxgi.pfnPresentCb=callback;
    D3D10DDIARG_CREATEDEVICE args{};args.hRTDevice.handle=&identity;args.pKTCallbacks=&kt;args.pUMCallbacks=&um;
    args.DXGIBaseDDI.pDXGIBaseCallbacks=&dxgi;
    BC250_DXVK_ENGINE_FUNCS funcs{sizeof(funcs),kRequiredEngineAbi,requirements,freeRequirements,adapter,createEngine};
    BC250_DXVK_SHELL_SERVICES services{};services.Size=sizeof(services);
    {RuntimeDomain::Scope scope(owner.runtime().domain);REQUIRE(owner.initialize(args,1,get,funcs,D3D_FEATURE_LEVEL_11_0,services)==S_OK);}
    owner.bridge().contexts[0]=&renderA;owner.bridge().contexts[1]=&renderB;
    DdiResource resources[3]{};DXGI_DDI_ARG_PRESENTSURFACE surfaces[3]{};
    for(UINT i=0;i<3;++i){
        D3D11_TEXTURE2D_DESC desc{};desc.Width=4;desc.Height=4;desc.MipLevels=3;desc.ArraySize=1;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;
        ID3D11Texture2D *texture=nullptr;REQUIRE(comDevice->CreateTexture2D(&desc,nullptr,&texture)==S_OK);
        resources[i].object=texture;resources[i].present_allocation=120+i;resources[i].present_subresource=i;
        surfaces[i].hSurface=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resources[i]);surfaces[i].SubResourceIndex=i;
    }
    const auto oldTable=make_dxgi1_4_device_table();const auto newTable=make_dxgi1_6_1_device_table();
    for(UINT version=0;version<2;++version)for(UINT count=1;count<=3;++count){
        // Record work to every source before one batch submission. No map/readback can flush it for us.
        const UINT pixels[16]={0xff000001,0xff000002,0xff000003};
        for(UINT i=0;i<count;++i)comContext->UpdateSubresource(resources[i].object,i,nullptr,pixels,16,0);
        lastResource=resources[count-1].object;lastSubresource=count-1;lastAllocation=120+count-1;
        owner.bridge().progress[0]={1,61,3,&renderCpuA};owner.bridge().progress[1]={2,63,7,&renderCpuB};
        submissions=callbacks=0;order.clear();
        DXGI_DDI_ARG_PRESENT1 a{};a.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
        a.phSurfacesToPresent=surfaces;a.SurfacesToPresent=count;a.pDXGIContext=&opaque;a.Flags.Blt=1;
        a.FlipInterval=DXGI_DDI_FLIP_INTERVAL_TWO;
        HRESULT hr;
        if(!version)hr=oldTable.pfnPresent1(&a);
        else{
            DXGI1_6_1_DDI_ARG_PRESENT b{};b.hDevice=a.hDevice;b.phSurfacesToPresent=surfaces;b.SurfacesToPresent=count;
            b.pDXGIContext=a.pDXGIContext;b.Flags=a.Flags;b.FlipInterval=a.FlipInterval;
            hr=newTable.pfnPresent1(&b);
        }
        REQUIRE(hr==S_OK && submissions==1 && callbacks==1 && (order=="FCWPS" || order=="FWPS"));
        REQUIRE(!owner.runtime().domain.entered());
    }
    // The first source must remain alive until the single batch Present retires,
    // even though only the last source was translated for the callback.
    RuntimeTexture first{};first.texture=static_cast<ID3D11Texture2D *>(resources[0].object);
    // A non-dispatchable handle is a uint64_t on x86, so a C-style cast is the portable spelling.
    first.image.image=(VkImage)(uintptr_t(123));first.image.memory=(VkDeviceMemory)(uintptr_t(124));
    RuntimeImageDispatch vk{};vk.destroy=releaseImage;vk.memory.free=releaseMemory;
    auto imported=texture_import_dispatch(engine);imported.release=releaseTexture;
    retiringResource=resources[0].object;presentCpu=0;refuseRetire=true;order.clear();
    {
        RuntimeDomain::Scope scope(owner.runtime().domain);
        REQUIRE(close_runtime_texture(owner.bridge(),VK_NULL_HANDLE,vk,imported,first)==E_FAIL);
        REQUIRE(order=="Q" && first.texture==retiringResource && first.image.image && first.image.memory && !first.retained);
        refuseRetire=false;order.clear();
        REQUIRE(close_runtime_texture(owner.bridge(),VK_NULL_HANDLE,vk,imported,first)==S_OK);
        REQUIRE(order=="QERDM" && !first.texture && !first.image.image && !first.image.memory);
    }
    resources[1].object->Release();resources[2].object->Release();
    {RuntimeDomain::Scope scope(owner.runtime().domain);REQUIRE(owner.close()==S_OK);}
    REQUIRE(engine.refs==0 && !owner.has_live_objects());
    comContext->Release();comDevice->Release();FreeLibrary(module);
    std::puts("PASS Present1 batches: both tables, 1/2/3 real resources, LAST allocation/subresource, one global submit, two NEW context fences, one callback, first-source retirement and failure retention");

    // BD-447: End-to-end heterogeneous RotateResourceIdentities -> Present -> DestroyResource
    // in both destruction orders, including linear RuntimeSurface re-aliasing across BindFlags/Format.
    {
        const HMODULE d3dMod=LoadLibraryExW(L"d3d11.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);REQUIRE(d3dMod);
        const auto createD3D=reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(d3dMod,"D3D11CreateDevice"));REQUIRE(createD3D);
        ID3D11Device *dev=nullptr; ID3D11DeviceContext *ctx=nullptr;
        REQUIRE(SUCCEEDED(createD3D(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx)));

        static ID3D11Device *rriDev=nullptr;
        static ID3D11DeviceContext *rriCtx=nullptr;
        static UINT rriNextAlloc=201;
        static UINT64 rriPagingCpu=10;
        static UINT64 rriPresentCpu=0;
        static D3DKMT_HANDLE rriPresentedAlloc=0;
        static unsigned rriPresentCallbacks=0;
        static std::vector<HANDLE> rriDeallocated;
        static unsigned rriLiveImages=0, rriLiveMemories=0;
        static uintptr_t rriNextVk=0x1000;
        static unsigned rriRotateCalls=0, rriLastRotateCount=0;
        static int rriIdentity=0, rriPresentCtx=0, rriOpaque=0;
        // A mapping that the kernel accepted but has not finished, and the status of the wait for it. The wait
        // completes the fence, so that the close of the refused surface is an ordinary one.
        static UINT64 rriPagingPending=0;
        static HRESULT rriWaitStatus=S_OK;
        rriDev=dev; rriCtx=ctx; rriNextAlloc=201; rriPagingCpu=10; rriPresentCpu=0;
        rriPagingPending=0; rriWaitStatus=S_OK;
        rriPresentedAlloc=0; rriPresentCallbacks=0; rriDeallocated.clear();
        rriLiveImages=0; rriLiveMemories=0; rriNextVk=0x1000; rriRotateCalls=0; rriLastRotateCount=0;

        struct RriEngine final : IBc250DxvkDevice4 {
            ULONG refs=1;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id!=__uuidof(IUnknown) && id!=__uuidof(IBc250DxvkDevice) &&
                    id!=__uuidof(IBc250DxvkDevice2) && id!=__uuidof(IBc250DxvkDevice3) &&
                    id!=__uuidof(IBc250DxvkDevice4)) { *out=nullptr; return E_NOINTERFACE; }
                *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK;
            }
            ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
            ULONG STDMETHODCALLTYPE Release() override {return --refs;}
            HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override {return rriDev->QueryInterface(id,out);}
            HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override {return rriCtx->QueryInterface(id,out);}
            HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *d,VkImageCreateInfo *out) override {
                if (!d || !out) return E_INVALIDARG;
                *out={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                out->imageType=VK_IMAGE_TYPE_2D;
                out->format=(d->Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
                out->extent={d->Width,d->Height,1};
                out->mipLevels=d->MipLevels; out->arrayLayers=d->ArraySize;
                out->samples=VK_SAMPLE_COUNT_1_BIT; out->tiling=VK_IMAGE_TILING_OPTIMAL;
                out->usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
                if (d->BindFlags&D3D11_BIND_RENDER_TARGET) out->usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                if (d->BindFlags&D3D11_BIND_UNORDERED_ACCESS) out->usage|=VK_IMAGE_USAGE_STORAGE_BIT;
                if (d->Format==DXGI_FORMAT_R8G8B8A8_TYPELESS) out->flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override {return S_OK;}
            HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override {return S_OK;}
            HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override {rriCtx->Flush(); return S_OK;}
            HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT count) override {
                ++rriRotateCalls; rriLastRotateCount=count; return S_OK;
            }
            HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *d,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **out) override {
                D3D11_TEXTURE2D_DESC td{d->Width,d->Height,d->MipLevels,d->ArraySize,d->Format,d->SampleDesc,
                    d->Usage,d->BindFlags,d->CPUAccessFlags,d->MiscFlags};
                return rriDev->CreateTexture2D(&td,nullptr,out);
            }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override {return E_NOTIMPL;}
            HRESULT STDMETHODCALLTYPE TrimMemory() override {return S_OK;}
            HRESULT STDMETHODCALLTYPE TakeDeferredError() override {return S_OK;}
        };
        static RriEngine rriEngine;
        rriEngine.refs=1;

        struct RriVk {
            static void VKAPI_PTR memProps(VkPhysicalDevice,VkPhysicalDeviceMemoryProperties *p) {
                *p={}; p->memoryTypeCount=1; p->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            }
            static VkResult VKAPI_PTR createImg(VkDevice,const VkImageCreateInfo *,const VkAllocationCallbacks *,VkImage *out) {
                *out=(VkImage)(++rriNextVk); ++rriLiveImages; return VK_SUCCESS;
            }
            static void VKAPI_PTR destroyImg(VkDevice,VkImage img,const VkAllocationCallbacks *) {
                if (img) { REQUIRE(rriLiveImages>0); --rriLiveImages; }
            }
            static void VKAPI_PTR layout(VkDevice,VkImage,const VkImageSubresource *,VkSubresourceLayout *out) {
                *out={0,4096,256,0,0};
            }
            static void VKAPI_PTR reqs(VkDevice,VkImage,VkMemoryRequirements *out) {
                *out={4096,256,1};
            }
            static VkResult VKAPI_PTR alloc(VkDevice,const VkMemoryAllocateInfo *,const VkAllocationCallbacks *,VkDeviceMemory *out) {
                *out=(VkDeviceMemory)(++rriNextVk); ++rriLiveMemories; return VK_SUCCESS;
            }
            static VkResult VKAPI_PTR bind(VkDevice,VkImage,VkDeviceMemory,VkDeviceSize) { return VK_SUCCESS; }
            static void VKAPI_PTR freeMem(VkDevice,VkDeviceMemory mem,const VkAllocationCallbacks *) {
                if (mem) { REQUIRE(rriLiveMemories>0); --rriLiveMemories; }
            }
            static PFN_vkVoidFunction VKAPI_PTR gdpa(VkDevice,const char *name) {
                if (!std::strcmp(name,"vkCreateImage")) return reinterpret_cast<PFN_vkVoidFunction>(createImg);
                if (!std::strcmp(name,"vkDestroyImage")) return reinterpret_cast<PFN_vkVoidFunction>(destroyImg);
                if (!std::strcmp(name,"vkGetImageSubresourceLayout")) return reinterpret_cast<PFN_vkVoidFunction>(layout);
                if (!std::strcmp(name,"vkGetImageMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(reqs);
                if (!std::strcmp(name,"vkAllocateMemory")) return reinterpret_cast<PFN_vkVoidFunction>(alloc);
                if (!std::strcmp(name,"vkBindImageMemory")) return reinterpret_cast<PFN_vkVoidFunction>(bind);
                if (!std::strcmp(name,"vkFreeMemory")) return reinterpret_cast<PFN_vkVoidFunction>(freeMem);
                return nullptr;
            }
            static PFN_vkVoidFunction VKAPI_PTR gipa(VkInstance,const char *name) {
                if (!std::strcmp(name,"vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(gdpa);
                if (!std::strcmp(name,"vkGetPhysicalDeviceMemoryProperties")) return reinterpret_cast<PFN_vkVoidFunction>(memProps);
                return get(nullptr,name);
            }
        };
        const PFN_vkGetInstanceProcAddr gipa=RriVk::gipa;

        auto rriCreateEngine=[](const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **out) -> HRESULT {
            rriEngine.refs=1; *out=&rriEngine; return S_OK;
        };
        auto rriCreateCtx=[](HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL *out) -> HRESULT { out->hContext=&rriPresentCtx; return S_OK; };
        auto rriCreatePaging=[](HANDLE,D3DDDICB_CREATEPAGINGQUEUE *out) -> HRESULT {
            out->hPagingQueue=71; out->hSyncObject=72; out->FenceValueCPUVirtualAddress=&rriPagingCpu; return S_OK;
        };
        auto rriDestroyPaging=[](HANDLE,const D3DDDI_DESTROYPAGINGQUEUE *) -> HRESULT { return S_OK; };
        auto rriAllocate=[](HANDLE,D3DDDICB_ALLOCATE *a) -> HRESULT {
            REQUIRE(a->NumAllocations==1 && a->pAllocationInfo2);
            a->pAllocationInfo2[0].hAllocation=rriNextAlloc++;
            a->hKMResource=a->pAllocationInfo2[0].hAllocation+1000;
            return S_OK;
        };
        auto rriDeallocate2=[](HANDLE,const D3DDDICB_DEALLOCATE2 *d) -> HRESULT {
            REQUIRE(d && d->hResource && !d->NumAllocations);
            rriDeallocated.push_back(d->hResource);
            return S_OK;
        };
        auto rriMapGpuVa=[](HANDLE,D3DDDI_MAPGPUVIRTUALADDRESS *m) -> HRESULT {
            m->VirtualAddress=BC250_HOSTED_VA_MIN+UINT64(m->hAllocation)*0x10000;
            m->PagingFenceValue=rriPagingCpu+rriPagingPending;
            return S_OK;
        };
        auto rriFreeGpuVa=[](HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS *) -> HRESULT { return S_OK; };
        auto rriMakeResident=[](HANDLE,D3DDDI_MAKERESIDENT *m) -> HRESULT { m->PagingFenceValue=rriPagingCpu; return S_OK; };
        auto rriEvict=[](HANDLE,D3DDDICB_EVICT *) -> HRESULT { return S_OK; };
        auto rriCreateSync=[](HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *out) -> HRESULT {
            out->hSyncObject=73; out->Info.MonitoredFence.FenceValueCPUVirtualAddress=&rriPresentCpu; return S_OK;
        };
        auto rriWaitGpu=[](HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *) -> HRESULT { return S_OK; };
        auto rriSignalGpu=[](HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *in) -> HRESULT {
            rriPresentCpu=in->MonitoredFenceValueArray[0]; return S_OK;
        };
        auto rriWaitCpu=[](HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *in) -> HRESULT {
            if (rriWaitStatus!=S_OK) { rriPagingCpu+=rriPagingPending; return rriWaitStatus; }
            rriPresentCpu=in->FenceValueArray[0]; REQUIRE(SetEvent(in->hAsyncEvent)); return S_OK;
        };
        auto rriPresentCb=[](HANDLE,DXGIDDICB_PRESENT *in) -> HRESULT {
            rriPresentedAlloc=in->hSrcAllocation; ++rriPresentCallbacks; return S_OK;
        };

        static std::vector<unsigned char> xaAperture(4096, 0);
        static unsigned xaLock2Calls=0, xaUnlock2Calls=0;
        xaLock2Calls=0; xaUnlock2Calls=0;
        auto rriLock2=[](HANDLE,D3DDDICB_LOCK2 *l) -> HRESULT {
            ++xaLock2Calls; l->pData=xaAperture.data(); return S_OK;
        };
        auto rriUnlock2=[](HANDLE,const D3DDDICB_UNLOCK2 *) -> HRESULT {
            ++xaUnlock2Calls; return S_OK;
        };
        DeviceOwner owner2; DdiDeviceHandle devHandle{&owner2};
        D3DDDI_DEVICECALLBACKS kt2{};
        kt2.pfnCreateContextVirtualCb=rriCreateCtx; kt2.pfnDestroyContextCb=destroyContext;
        kt2.pfnDestroySynchronizationObjectCb=destroySync; kt2.pfnCreateSynchronizationObject2Cb=rriCreateSync;
        kt2.pfnWaitForSynchronizationObjectFromGpuCb=rriWaitGpu; kt2.pfnSignalSynchronizationObjectFromGpu2Cb=rriSignalGpu;
        kt2.pfnWaitForSynchronizationObjectFromCpuCb=rriWaitCpu;
        kt2.pfnCreatePagingQueueCb=rriCreatePaging; kt2.pfnDestroyPagingQueueCb=rriDestroyPaging;
        kt2.pfnAllocateCb=rriAllocate; kt2.pfnDeallocate2Cb=rriDeallocate2;
        kt2.pfnMapGpuVirtualAddressCb=rriMapGpuVa; kt2.pfnFreeGpuVirtualAddressCb=rriFreeGpuVa;
        kt2.pfnMakeResidentCb=rriMakeResident; kt2.pfnEvictCb=rriEvict;
        kt2.pfnLock2Cb=rriLock2; kt2.pfnUnlock2Cb=rriUnlock2;
        auto rriSetError=[](D3D10DDI_HRTCORELAYER,HRESULT hr) {
            std::printf("FAIL rriSetError hr=%08X\n",unsigned(hr)); std::fflush(stdout); std::abort();
        };
        D3D10DDI_CORELAYER_DEVICECALLBACKS um2{}; um2.pfnSetErrorCb=rriSetError;
        DXGI_DDI_BASE_CALLBACKS dxgi2{}; dxgi2.pfnPresentCb=rriPresentCb;
        D3D10DDIARG_CREATEDEVICE cargs{}; cargs.hRTDevice.handle=&rriIdentity;
        cargs.pKTCallbacks=&kt2; cargs.pUMCallbacks=&um2; cargs.DXGIBaseDDI.pDXGIBaseCallbacks=&dxgi2;
        BC250_DXVK_ENGINE_FUNCS funcs2{sizeof(funcs2),kRequiredEngineAbi,requirements,freeRequirements,adapter,rriCreateEngine};
        BC250_DXVK_SHELL_SERVICES svc2{}; svc2.Size=sizeof(svc2);
        {RuntimeDomain::Scope scope(owner2.runtime().domain);REQUIRE(owner2.initialize(cargs,1,gipa,funcs2,D3D_FEATURE_LEVEL_11_0,svc2)==S_OK);}

        D3D11_1DDI_DEVICEFUNCS devFuncs{};
        install_resource_ddi(devFuncs);
        install_transfer_ddi(devFuncs);
        const auto dxgiTable=make_dxgi1_4_device_table();
        const D3D10DDI_HDEVICE hDev{&devHandle};

        for (int pass=0; pass<2; ++pass) {
            // pass 0: compatible BindFlags/Format (no alias), destroy slot 0 (ordinary) then slot 1 (surface).
            // pass 1: heterogeneous Format/BindFlags (triggers alias_surface_image), destroy slot 1 (surface) then slot 0 (ordinary).
            int rtTokens[2]{};
            DdiResource slots[2]{};
            D3D11DDIARG_CREATERESOURCE surfArg{};
            D3D10DDI_MIPINFO mip{16,16,1,16,16,1};
            surfArg.pMipInfoList=&mip; surfArg.MipLevels=1; surfArg.ArraySize=1;
            surfArg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; surfArg.SampleDesc={1,0};
            surfArg.Usage=D3D10_DDI_USAGE_DEFAULT; surfArg.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            surfArg.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE;
            surfArg.MiscFlags=D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
            devFuncs.pfnCreateResource(hDev,&surfArg,D3D10DDI_HRESOURCE{&slots[0]},D3D10DDI_HRTRESOURCE{&rtTokens[0]});
            REQUIRE(slots[0].object && slots[0].runtime_surface && slots[0].present_allocation && slots[0].runtime_resource==&rtTokens[0]);
            const D3DKMT_HANDLE origAlloc=slots[0].present_allocation;
            const VkImage origVkImage=slots[0].runtime_surface->texture.image.image;

            D3D11DDIARG_CREATERESOURCE ordArg{};
            ordArg.pMipInfoList=&mip; ordArg.MipLevels=1; ordArg.ArraySize=1;
            ordArg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; ordArg.SampleDesc={1,0};
            ordArg.Usage=D3D10_DDI_USAGE_DEFAULT;
            ordArg.Format=(pass==0) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_TYPELESS;
            ordArg.BindFlags=(pass==0) ? D3D10_DDI_BIND_SHADER_RESOURCE :
                (D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_UNORDERED_ACCESS);
            devFuncs.pfnCreateResource(hDev,&ordArg,D3D10DDI_HRESOURCE{&slots[1]},D3D10DDI_HRTRESOURCE{&rtTokens[1]});
            REQUIRE(slots[1].object && !slots[1].runtime_surface && !slots[1].present_allocation && slots[1].runtime_resource==&rtTokens[1]);

            DXGI_DDI_HRESOURCE pair[2]={reinterpret_cast<DXGI_DDI_HRESOURCE>(&slots[0]),reinterpret_cast<DXGI_DDI_HRESOURCE>(&slots[1])};
            DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rarg{};
            rarg.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&devHandle);
            rarg.pResources=pair; rarg.Resources=2;
            rriLastRotateCount=0;
            REQUIRE(dxgiTable.pfnRotateResourceIdentities(&rarg)==S_OK && rriRotateCalls==unsigned(pass+1));
            REQUIRE(!slots[0].runtime_surface && !slots[0].present_allocation && slots[0].runtime_resource==&rtTokens[0]);
            REQUIRE(slots[1].runtime_surface && slots[1].present_allocation==origAlloc && slots[1].runtime_resource==&rtTokens[1]);
            REQUIRE(slots[1].runtime_surface->allocation.runtime_resource==&rtTokens[1]);
            if (pass==0) {
                REQUIRE(rriLastRotateCount==2 && slots[1].runtime_surface->texture.image.image==origVkImage);
            } else {
                REQUIRE(rriLastRotateCount==3 && slots[1].runtime_surface->texture.image.image!=origVkImage);
                REQUIRE(slots[1].runtime_surface->desc.Format==DXGI_FORMAT_R8G8B8A8_TYPELESS);
                REQUIRE(slots[1].runtime_surface->desc.BindFlags==(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS));
                REQUIRE(rriLiveImages==1 && rriLiveMemories==1);
            }

            // Present on slot 1 (which received the RuntimeSurface) must succeed and present origAlloc.
            rriPresentedAlloc=0; rriPresentCallbacks=0;
            DXGI_DDI_ARG_PRESENT parg{};
            parg.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&devHandle);
            parg.hSurfaceToPresent=pair[1]; parg.pDXGIContext=&rriOpaque; parg.Flags.Flip=1;
            REQUIRE(dxgiTable.pfnPresent(&parg)==S_OK && rriPresentCallbacks==1 && rriPresentedAlloc==origAlloc);

            // Present on slot 0 (which lost the RuntimeSurface) must be rejected without calling pfnPresentCb.
            parg.hSurfaceToPresent=pair[0];
            REQUIRE(dxgiTable.pfnPresent(&parg)==D3DDDIERR_DEVICEREMOVED && rriPresentCallbacks==1);

            // Destroy in both orders: pass 0 destroys slot 0 then slot 1; pass 1 destroys slot 1 then slot 0.
            rriDeallocated.clear();
            if (pass==0) {
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[0]});
                REQUIRE(rriDeallocated.empty() && owner2.surface_count()==1);
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[1]});
                REQUIRE(rriDeallocated.size()==1 && rriDeallocated[0]==&rtTokens[1] && owner2.surface_count()==0);
            } else {
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[1]});
                REQUIRE(rriDeallocated.size()==1 && rriDeallocated[0]==&rtTokens[1] && owner2.surface_count()==0);
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[0]});
                REQUIRE(rriDeallocated.size()==1 && owner2.surface_count()==0);
            }
            REQUIRE(rriLiveImages==0 && rriLiveMemories==0);
        }

        // BD-447 CoreTest scenario: CreateSurfaceInternal with RESTRICT_SHARED_RESOURCE_DRIVER
        // on Resource B (both IsPrimaryB=false and IsPrimaryB=true) rotated against plain Resource A.
        for (int isPrimaryB=0; isPrimaryB<2; ++isPrimaryB) {
            int rtTokens[2]{};
            DdiResource slots[2]{};
            D3D10DDI_MIPINFO mip{16,16,1,16,16,1};
            D3D11DDIARG_CREATERESOURCE argA{};
            argA.pMipInfoList=&mip; argA.MipLevels=1; argA.ArraySize=1;
            argA.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; argA.SampleDesc={1,0};
            argA.Usage=D3D10_DDI_USAGE_DEFAULT; argA.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            argA.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET;
            devFuncs.pfnCreateResource(hDev,&argA,D3D10DDI_HRESOURCE{&slots[0]},D3D10DDI_HRTRESOURCE{&rtTokens[0]});
            REQUIRE(slots[0].object && slots[0].runtime_surface && slots[0].present_allocation && slots[0].runtime_resource==&rtTokens[0]);

            DXGI_DDI_PRIMARY_DESC primB{}; primB.VidPnSourceId=0;
            D3D11DDIARG_CREATERESOURCE argB=argA;
            argB.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET|D3D11_DDI_BIND_UNORDERED_ACCESS;
            argB.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER|
                (isPrimaryB ? D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE : 0u);
            argB.pPrimaryDesc=isPrimaryB ? &primB : nullptr;
            devFuncs.pfnCreateResource(hDev,&argB,D3D10DDI_HRESOURCE{&slots[1]},D3D10DDI_HRTRESOURCE{&rtTokens[1]});
            REQUIRE(slots[1].object && slots[1].runtime_surface && slots[1].present_allocation && slots[1].runtime_resource==&rtTokens[1]);
            REQUIRE(slots[1].runtime_surface->primary==(isPrimaryB!=0));

            const D3DKMT_HANDLE allocA=slots[0].present_allocation;
            const D3DKMT_HANDLE allocB=slots[1].present_allocation;
            DXGI_DDI_HRESOURCE pair[2]={reinterpret_cast<DXGI_DDI_HRESOURCE>(&slots[0]),reinterpret_cast<DXGI_DDI_HRESOURCE>(&slots[1])};
            DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rarg{};
            rarg.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&devHandle);
            rarg.pResources=pair; rarg.Resources=2;
            REQUIRE(dxgiTable.pfnRotateResourceIdentities(&rarg)==S_OK);
            REQUIRE(slots[0].present_allocation==allocB && slots[1].present_allocation==allocA);
            REQUIRE(slots[0].runtime_resource==&rtTokens[0] && slots[1].runtime_resource==&rtTokens[1]);
            REQUIRE(slots[0].runtime_surface->allocation.runtime_resource==&rtTokens[0]);
            REQUIRE(slots[1].runtime_surface->allocation.runtime_resource==&rtTokens[1]);

            rriDeallocated.clear();
            devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[0]});
            devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&slots[1]});
            REQUIRE(rriDeallocated.size()==2 && rriDeallocated[0]==&rtTokens[0] && rriDeallocated[1]==&rtTokens[1]);
            REQUIRE(owner2.surface_count()==0 && rriLiveImages==0 && rriLiveMemories==0);
        }

        // BD-453 review fixes: bare GDI Type 7 X8B8G8R8 cross-adapter open via adopt_runtime_surface + cpu_bridge,
        // and partial CopySubresourceRegion preserving pixels outside the target box via aperture pre-sync.
        {
            int rtXaToken{};
            DdiResource xaSlot{}, srcSlot{};
            BC250_GDI_PRIVATE gdiX8{};
            gdiX8.Surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,128,BC250_FORMAT_X8B8G8R8,4096};
            gdiX8.Magic=BC250_GDI_PRIVATE_MAGIC;
            gdiX8.Type=BC250_GDISURFACE_TEXTURE_CROSSADAPTER;
            D3DDDI_OPENALLOCATIONINFO2 openAlloc{};
            openAlloc.hAllocation=777;
            openAlloc.pPrivateDriverData=&gdiX8;
            openAlloc.PrivateDriverDataSize=sizeof(gdiX8);
            D3D10DDIARG_OPENRESOURCE openArgs{};
            openArgs.NumAllocations=1;
            openArgs.pOpenAllocationInfo2=&openAlloc;
            devFuncs.pfnOpenResource(hDev,&openArgs,D3D10DDI_HRESOURCE{&xaSlot},D3D10DDI_HRTRESOURCE{&rtXaToken});
            REQUIRE(xaSlot.object && xaSlot.runtime_surface && xaSlot.runtime_surface->cross_adapter &&
                    xaSlot.runtime_surface->cpu_bridge &&
                    xaSlot.runtime_surface->desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM);

            // Create a 32x32 RGBA8 source texture filled with 0x55446677.
            std::vector<uint32_t> srcPixels(32*32, 0x55446677u);
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width=32; sd.Height=32; sd.MipLevels=1; sd.ArraySize=1;
            sd.Format=DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc={1,0};
            sd.Usage=D3D11_USAGE_DEFAULT; sd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{srcPixels.data(), 32*4, 0};
            ID3D11Texture2D *srcTex=nullptr;
            REQUIRE(SUCCEEDED(dev->CreateTexture2D(&sd,&init,&srcTex)) && srcTex);
            srcSlot.object=srcTex;

            // Pre-fill aperture buffer with sentinel 0xAA112233.
            auto *apWords=reinterpret_cast<uint32_t *>(xaAperture.data());
            for (size_t i=0;i<xaAperture.size()/4;++i) apWords[i]=0xAA112233u;
            xaLock2Calls=0; xaUnlock2Calls=0;

            // Partial CopySubresourceRegion into [4..12) x [4..12) must pre-sync aperture -> shadow first.
            D3D10_DDI_BOX partBox{0,0,0,8,8,1};
            devFuncs.pfnResourceCopyRegion(hDev,D3D10DDI_HRESOURCE{&xaSlot},0,4,4,0,
                                           D3D10DDI_HRESOURCE{&srcSlot},0,&partBox,0);
            REQUIRE(xaLock2Calls==2 && xaUnlock2Calls==2);
            for (UINT py=0;py<32;++py) {
                for (UINT px=0;px<32;++px) {
                    const bool inside=(px>=4 && px<12 && py>=4 && py<12);
                    const uint32_t got=apWords[py*32+px];
                    REQUIRE(got==(inside ? 0x55446677u : 0xAA112233u));
                }
            }

            // Full 2D CopySubresourceRegion at (0,0,0) covering 32x32 skips redundant pre-sync.
            xaLock2Calls=0; xaUnlock2Calls=0;
            D3D10_DDI_BOX fullBox{0,0,0,32,32,1};
            devFuncs.pfnResourceCopyRegion(hDev,D3D10DDI_HRESOURCE{&xaSlot},0,0,0,0,
                                           D3D10DDI_HRESOURCE{&srcSlot},0,&fullBox,0);
            REQUIRE(xaLock2Calls==1 && xaUnlock2Calls==1);
            for (UINT py=0;py<32;++py)
                for (UINT px=0;px<32;++px)
                    REQUIRE(apWords[py*32+px]==0x55446677u);

            srcTex->Release(); srcSlot={};
            rriDeallocated.clear();
            devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&xaSlot});
            REQUIRE(rriDeallocated.size()==1 && rriDeallocated[0]==&rtXaToken);
            REQUIRE(owner2.surface_count()==0);
        }

        // BD-453 XR_BIAS end-to-end: ordinary CreateResource(R10G10B10_XR_BIAS_A2_UNORM) backed by R10G10B10A2_UNORM,
        // bare GDI Type 7 A2B10G10R10_XR_BIAS open + cpu_bridge shadow/staging, and bit-exact CopyResource to aperture.
        {
            int rtXrSrcToken{}, rtXrXaToken{};
            DdiResource xrSrcSlot{}, xrXaSlot{};
            std::vector<uint32_t> xrPixels(32*32, 0x3FD55444u);
            D3D10DDI_MIPINFO xrMip{32,32,1,32,32,1};
            D3D10_DDIARG_SUBRESOURCE_UP xrInit{xrPixels.data(), 32*4, 0};
            D3D11DDIARG_CREATERESOURCE xrDesc{};
            xrDesc.pMipInfoList=&xrMip;
            xrDesc.pInitialDataUP=&xrInit;
            xrDesc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
            xrDesc.Usage=D3D10_DDI_USAGE_DEFAULT;
            xrDesc.Format=DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM;
            xrDesc.SampleDesc={1,0}; xrDesc.MipLevels=1; xrDesc.ArraySize=1;
            devFuncs.pfnCreateResource(hDev,&xrDesc,D3D10DDI_HRESOURCE{&xrSrcSlot},D3D10DDI_HRTRESOURCE{&rtXrSrcToken});
            REQUIRE(xrSrcSlot.object);
            ID3D11Texture2D *xrSrcTex=nullptr;
            REQUIRE(SUCCEEDED(xrSrcSlot.object->QueryInterface(__uuidof(ID3D11Texture2D),
                reinterpret_cast<void **>(&xrSrcTex))) && xrSrcTex);
            D3D11_TEXTURE2D_DESC gotSrcDesc{};
            xrSrcTex->GetDesc(&gotSrcDesc);
            xrSrcTex->Release();
            REQUIRE(gotSrcDesc.Format==DXGI_FORMAT_R10G10B10A2_UNORM);

            BC250_GDI_PRIVATE gdiXr{};
            gdiXr.Surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,128,BC250_FORMAT_A2B10G10R10_XR_BIAS,4096};
            gdiXr.Magic=BC250_GDI_PRIVATE_MAGIC;
            gdiXr.Type=BC250_GDISURFACE_TEXTURE_CROSSADAPTER;
            D3DDDI_OPENALLOCATIONINFO2 openXr{};
            openXr.hAllocation=778;
            openXr.pPrivateDriverData=&gdiXr;
            openXr.PrivateDriverDataSize=sizeof(gdiXr);
            D3D10DDIARG_OPENRESOURCE openXrArgs{};
            openXrArgs.NumAllocations=1;
            openXrArgs.pOpenAllocationInfo2=&openXr;
            devFuncs.pfnOpenResource(hDev,&openXrArgs,D3D10DDI_HRESOURCE{&xrXaSlot},D3D10DDI_HRTRESOURCE{&rtXrXaToken});
            REQUIRE(xrXaSlot.object && xrXaSlot.runtime_surface && xrXaSlot.runtime_surface->cross_adapter &&
                    xrXaSlot.runtime_surface->cpu_bridge &&
                    xrXaSlot.runtime_surface->desc.Format==DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM);

            auto *apWords=reinterpret_cast<uint32_t *>(xaAperture.data());
            for (size_t i=0;i<xaAperture.size()/4;++i) apWords[i]=0u;
            devFuncs.pfnResourceCopy(hDev,D3D10DDI_HRESOURCE{&xrXaSlot},D3D10DDI_HRESOURCE{&xrSrcSlot});
            for (UINT py=0;py<32;++py)
                for (UINT px=0;px<32;++px)
                    REQUIRE(apWords[py*32+px]==0x3FD55444u);

            devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&xrSrcSlot});
            rriDeallocated.clear();
            devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&xrXaSlot});
            REQUIRE(rriDeallocated.size()==1 && rriDeallocated[0]==&rtXrXaToken);
            REQUIRE(owner2.surface_count()==0);
        }

        // Non-shared CreateResource refusal diagnostics: success leaves budget untouched, while
        // step=convert and step=engine failures report E_OUTOFMEMORY and consume one note each.
        {
            static unsigned diagErrors=0;
            static HRESULT diagLastHr=S_OK;
            diagErrors=0; diagLastHr=S_OK;
            auto prevSetError=owner2.runtime().UMCallbacks.pfnSetErrorCb;
            owner2.runtime().UMCallbacks.pfnSetErrorCb=[](D3D10DDI_HRTCORELAYER,HRESULT hr) {
                ++diagErrors; diagLastHr=hr;
            };
            const unsigned noteBudgetBefore=create_refused_note_budget().load();
            const unsigned ddiBudgetBefore=ddi_error_line_budget.load();
            const auto wddm2Funcs=make_wddm2_0_device_table();

            // Success path: zero refusal notes spent.
            int okToken{}; DdiResource okSlot{};
            D3D10DDI_MIPINFO okMip{16,16,1,16,16,1};
            D3D11DDIARG_CREATERESOURCE okDesc{};
            okDesc.pMipInfoList=&okMip; okDesc.MipLevels=1; okDesc.ArraySize=1;
            okDesc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
            okDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
            okDesc.SampleDesc={1,0}; okDesc.Usage=D3D10_DDI_USAGE_DEFAULT;
            okDesc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
            okDesc.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
            wddm2Funcs.pfnCreateResource(hDev,&okDesc,D3D10DDI_HRESOURCE{&okSlot},D3D10DDI_HRTRESOURCE{&okToken});
            REQUIRE(okSlot.object && diagErrors==0 && create_refused_note_budget().load()==noteBudgetBefore);
            wddm2Funcs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&okSlot});

            // step=convert failure (unsupported 64K standard swizzle layout on WDDM 2.0).
            int convToken{}; DdiResource convSlot{};
            auto badConv=okDesc;
            badConv.TextureLayout=D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
            wddm2Funcs.pfnCreateResource(hDev,&badConv,D3D10DDI_HRESOURCE{&convSlot},D3D10DDI_HRTRESOURCE{&convToken});
            REQUIRE(!convSlot.object && diagErrors==1 && diagLastHr==E_OUTOFMEMORY &&
                    create_refused_note_budget().load()==noteBudgetBefore-1u);

            // step=engine failure (convert_resource accepts STAGING + RENDER_TARGET, engine rejects E_INVALIDARG).
            int engToken{}; DdiResource engSlot{};
            auto badEng=okDesc;
            badEng.Usage=D3D10_DDI_USAGE_STAGING;
            badEng.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
            badEng.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
            ResourceDescription checkConv{};
            REQUIRE(convert_resource(badEng,checkConv,true)==S_OK);
            wddm2Funcs.pfnCreateResource(hDev,&badEng,D3D10DDI_HRESOURCE{&engSlot},D3D10DDI_HRTRESOURCE{&engToken});
            REQUIRE(!engSlot.object && diagErrors==2 && diagLastHr==E_OUTOFMEMORY &&
                    create_refused_note_budget().load()==noteBudgetBefore-2u);

            // step=engine failure through the D3D11.1 table (wddm2_0=false).
            int legToken{}; DdiResource legSlot{};
            devFuncs.pfnCreateResource(hDev,&badEng,D3D10DDI_HRESOURCE{&legSlot},D3D10DDI_HRTRESOURCE{&legToken});
            REQUIRE(!legSlot.object && diagErrors==3 && diagLastHr==E_OUTOFMEMORY &&
                    create_refused_note_budget().load()==noteBudgetBefore-3u);

            // Live WARP DdiResource cached buffer flags (has_buffer_flags) on CreateResource.
            {
                const auto renderFuncs=make_render_device_table();
                int indToken{},soToken{}; DdiResource indSlot{},soSlot{};
                D3D10DDI_MIPINFO bufMip{64,1,1,64,1,1};
                D3D11DDIARG_CREATERESOURCE indDesc{};
                indDesc.pMipInfoList=&bufMip; indDesc.MipLevels=1; indDesc.ArraySize=1;
                indDesc.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
                indDesc.Usage=D3D10_DDI_USAGE_DEFAULT;
                indDesc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
                indDesc.MiscFlags=D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS;
                devFuncs.pfnCreateResource(hDev,&indDesc,D3D10DDI_HRESOURCE{&indSlot},D3D10DDI_HRTRESOURCE{&indToken});
                REQUIRE(indSlot.object && indSlot.has_buffer_flags && indSlot.width==64 &&
                        (indSlot.misc_flags & D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS)!=0 &&
                        (indSlot.bind_flags & D3D11_BIND_SHADER_RESOURCE)!=0);
                renderFuncs.pfnDrawInstancedIndirect(hDev,D3D10DDI_HRESOURCE{&indSlot},0);
                REQUIRE(diagErrors==3);
                renderFuncs.pfnDrawInstancedIndirect(hDev,D3D10DDI_HRESOURCE{&indSlot},60);
                REQUIRE(diagErrors==4 && diagLastHr==D3DDDIERR_DEVICEREMOVED);
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&indSlot});

                D3D11DDIARG_CREATERESOURCE soDesc{};
                soDesc.pMipInfoList=&bufMip; soDesc.MipLevels=1; soDesc.ArraySize=1;
                soDesc.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
                soDesc.Usage=D3D10_DDI_USAGE_DEFAULT;
                soDesc.BindFlags=D3D10_DDI_BIND_STREAM_OUTPUT|D3D10_DDI_BIND_VERTEX_BUFFER;
                devFuncs.pfnCreateResource(hDev,&soDesc,D3D10DDI_HRESOURCE{&soSlot},D3D10DDI_HRTRESOURCE{&soToken});
                REQUIRE(soSlot.object && soSlot.has_buffer_flags && soSlot.width==64 &&
                        (soSlot.bind_flags & D3D11_BIND_STREAM_OUTPUT)!=0);
                const UINT soOff=0;
                const D3D10DDI_HRESOURCE soH{&soSlot};
                renderFuncs.pfnSoSetTargets(hDev,1,3,&soH,&soOff);
                renderFuncs.pfnSoSetTargets(hDev,0,4,nullptr,nullptr);
                REQUIRE(diagErrors==4);
                devFuncs.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&soSlot});
            }

            // A refused OpenResource reports the memory budgets at the same steps as a refused create. A paging
            // wait that fails for lack of memory spends one line, and the status the runtime gets is unchanged.
            {
                const unsigned memoryBefore=refused_memory_note_budget().load();
                const unsigned errorsBefore=diagErrors;
                LogLines log("BC250: memory at a refused surface: ");
                BC250_GDI_PRIVATE gdiWait{};
                gdiWait.Surface={BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,1,32,32,128,BC250_FORMAT_A2B10G10R10_XR_BIAS,4096};
                gdiWait.Magic=BC250_GDI_PRIVATE_MAGIC;
                gdiWait.Type=BC250_GDISURFACE_TEXTURE_CROSSADAPTER;
                D3DDDI_OPENALLOCATIONINFO2 openWait{};
                openWait.hAllocation=781;
                openWait.pPrivateDriverData=&gdiWait;
                openWait.PrivateDriverDataSize=sizeof(gdiWait);
                D3D10DDIARG_OPENRESOURCE openWaitArgs{};
                openWaitArgs.NumAllocations=1;
                openWaitArgs.pOpenAllocationInfo2=&openWait;
                int waitToken{}; DdiResource waitSlot{};
                rriPagingPending=1; rriWaitStatus=E_OUTOFMEMORY;
                devFuncs.pfnOpenResource(hDev,&openWaitArgs,D3D10DDI_HRESOURCE{&waitSlot},D3D10DDI_HRTRESOURCE{&waitToken});
                rriPagingPending=0; rriWaitStatus=S_OK;
                // The line of that refusal names the step of the DDI and the refusal the kernel gave. The two
                // group numbers come from the adapter of this device, so only the head of the line is fixed.
                char head[256]{};
                std::snprintf(head,sizeof(head),"BC250: memory at a refused surface: step=wait failure=8007000E "
                    "runtime=%p local=",owner2.runtime().hDevice);
                std::printf("open wait refusal: object=%u errors=%u reported=%08X surfaces=%u memory-notes=%u\n%s",
                    waitSlot.object ? 1u : 0u,diagErrors-errorsBefore,unsigned(diagLastHr),
                    unsigned(owner2.surface_count()),memoryBefore-refused_memory_note_budget().load(),log.last().c_str());
                std::fflush(stdout);
                REQUIRE(!waitSlot.object && diagErrors==errorsBefore+1 && diagLastHr==E_OUTOFMEMORY &&
                        owner2.surface_count()==0 && refused_memory_note_budget().load()==memoryBefore-1u);
                REQUIRE(log.count()==1 && log.last().rfind(head,0)==0);
                refused_memory_note_budget().store(memoryBefore);
            }

            create_refused_note_budget().store(noteBudgetBefore);
            ddi_error_line_budget.store(ddiBudgetBefore);
            owner2.runtime().UMCallbacks.pfnSetErrorCb=prevSetError;
        }

        {RuntimeDomain::Scope scope(owner2.runtime().domain);REQUIRE(owner2.close()==S_OK);}
        REQUIRE(rriEngine.refs==0 && !owner2.has_live_objects());
        ctx->Release(); dev->Release(); FreeLibrary(d3dMod);
        std::puts("PASS BD-447 heterogeneous RRI lifecycle: mixed RuntimeSurface/ordinary rotation, alias re-bind, Present after rotation, DestroyResource in both orders");
    }

    // Complementary D3D11 shell hot-path controls: zero-GetDesc cached buffer flags (accept + reject + fallback),
    // fill_viewports zero-copy (count==0/count>0/invalid), stack[32] vs heap bind_ifaces, and DdiEntryClassScope.
    {
        struct SpyBuffer final : ID3D11Buffer {
            D3D11_BUFFER_DESC desc{};
            unsigned getDescCalls=0;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void **out) override { *out=nullptr; return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
            ULONG STDMETHODCALLTYPE Release() override { return 1; }
            void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION *t) override { *t=D3D11_RESOURCE_DIMENSION_BUFFER; }
            void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
            UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
            void STDMETHODCALLTYPE GetDesc(D3D11_BUFFER_DESC *p) override { ++getDescCalls; *p=desc; }
        };
        struct SpyContext final : ID3D11DeviceContext4 {
            ULONG refs=1;
            unsigned rsVpCalls=0,indCalls=0,soCalls=0;
            UINT lastCount=99;
            bool lastPtrNull=false;
            D3D11_VIEWPORT lastVp0{};
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(ID3D11DeviceContext4) || id==__uuidof(ID3D11DeviceContext)) { *out=this; AddRef(); return S_OK; }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE VSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE PSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE PSSetShader(ID3D11PixelShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE PSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE VSSetShader(ID3D11VertexShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE DrawIndexed(UINT,UINT,INT) override {}
            void STDMETHODCALLTYPE Draw(UINT,UINT) override {}
            HRESULT STDMETHODCALLTYPE Map(ID3D11Resource *,UINT,D3D11_MAP,UINT,D3D11_MAPPED_SUBRESOURCE *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE Unmap(ID3D11Resource *,UINT) override {}
            void STDMETHODCALLTYPE PSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE IASetInputLayout(ID3D11InputLayout *) override {}
            void STDMETHODCALLTYPE IASetVertexBuffers(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE IASetIndexBuffer(ID3D11Buffer *,DXGI_FORMAT,UINT) override {}
            void STDMETHODCALLTYPE DrawIndexedInstanced(UINT,UINT,UINT,INT,UINT) override {}
            void STDMETHODCALLTYPE DrawInstanced(UINT,UINT,UINT,UINT) override {}
            void STDMETHODCALLTYPE GSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE GSSetShader(ID3D11GeometryShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY) override {}
            void STDMETHODCALLTYPE VSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE VSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE Begin(ID3D11Asynchronous *) override {}
            void STDMETHODCALLTYPE End(ID3D11Asynchronous *) override {}
            HRESULT STDMETHODCALLTYPE GetData(ID3D11Asynchronous *,void *,UINT,UINT) override { return S_OK; }
            void STDMETHODCALLTYPE SetPredication(ID3D11Predicate *,BOOL) override {}
            void STDMETHODCALLTYPE GSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE GSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE OMSetRenderTargets(UINT,ID3D11RenderTargetView *const *,ID3D11DepthStencilView *) override {}
            void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView *const *,ID3D11DepthStencilView *,UINT,UINT,ID3D11UnorderedAccessView *const *,const UINT *) override {}
            void STDMETHODCALLTYPE OMSetBlendState(ID3D11BlendState *,const FLOAT[4],UINT) override {}
            void STDMETHODCALLTYPE OMSetDepthStencilState(ID3D11DepthStencilState *,UINT) override {}
            void STDMETHODCALLTYPE SOSetTargets(UINT n,ID3D11Buffer *const *p,const UINT *) override { ++soCalls; lastCount=n; lastPtrNull=(p==nullptr); }
            void STDMETHODCALLTYPE DrawAuto() override {}
            void STDMETHODCALLTYPE DrawIndexedInstancedIndirect(ID3D11Buffer *,UINT) override { ++indCalls; }
            void STDMETHODCALLTYPE DrawInstancedIndirect(ID3D11Buffer *,UINT) override { ++indCalls; }
            void STDMETHODCALLTYPE Dispatch(UINT,UINT,UINT) override {}
            void STDMETHODCALLTYPE DispatchIndirect(ID3D11Buffer *,UINT) override { ++indCalls; }
            void STDMETHODCALLTYPE RSSetState(ID3D11RasterizerState *) override {}
            void STDMETHODCALLTYPE RSSetViewports(UINT n,const D3D11_VIEWPORT *v) override {
                ++rsVpCalls; lastCount=n; lastPtrNull=(v==nullptr); if (n && v) lastVp0=v[0];
            }
            void STDMETHODCALLTYPE RSSetScissorRects(UINT,const D3D11_RECT *) override {}
            void STDMETHODCALLTYPE CopySubresourceRegion(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
            void STDMETHODCALLTYPE CopyResource(ID3D11Resource *,ID3D11Resource *) override {}
            void STDMETHODCALLTYPE UpdateSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
            void STDMETHODCALLTYPE CopyStructureCount(ID3D11Buffer *,UINT,ID3D11UnorderedAccessView *) override {}
            void STDMETHODCALLTYPE ClearRenderTargetView(ID3D11RenderTargetView *,const FLOAT[4]) override {}
            void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView *,const UINT[4]) override {}
            void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView *,const FLOAT[4]) override {}
            void STDMETHODCALLTYPE ClearDepthStencilView(ID3D11DepthStencilView *,UINT,FLOAT,UINT8) override {}
            void STDMETHODCALLTYPE GenerateMips(ID3D11ShaderResourceView *) override {}
            void STDMETHODCALLTYPE SetResourceMinLOD(ID3D11Resource *,FLOAT) override {}
            FLOAT STDMETHODCALLTYPE GetResourceMinLOD(ID3D11Resource *) override { return 0.f; }
            void STDMETHODCALLTYPE ResolveSubresource(ID3D11Resource *,UINT,ID3D11Resource *,UINT,DXGI_FORMAT) override {}
            void STDMETHODCALLTYPE ExecuteCommandList(ID3D11CommandList *,BOOL) override {}
            void STDMETHODCALLTYPE HSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE HSSetShader(ID3D11HullShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE HSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE HSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE DSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE DSSetShader(ID3D11DomainShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE DSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE DSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE CSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
            void STDMETHODCALLTYPE CSSetUnorderedAccessViews(UINT,UINT,ID3D11UnorderedAccessView *const *,const UINT *) override {}
            void STDMETHODCALLTYPE CSSetShader(ID3D11ComputeShader *,ID3D11ClassInstance *const *,UINT) override {}
            void STDMETHODCALLTYPE CSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
            void STDMETHODCALLTYPE CSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
            void STDMETHODCALLTYPE VSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE PSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE PSGetShader(ID3D11PixelShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE PSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE VSGetShader(ID3D11VertexShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE PSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE IAGetInputLayout(ID3D11InputLayout **) override {}
            void STDMETHODCALLTYPE IAGetVertexBuffers(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE IAGetIndexBuffer(ID3D11Buffer **,DXGI_FORMAT *,UINT *) override {}
            void STDMETHODCALLTYPE GSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE GSGetShader(ID3D11GeometryShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY *) override {}
            void STDMETHODCALLTYPE VSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE VSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE GetPredication(ID3D11Predicate **,BOOL *) override {}
            void STDMETHODCALLTYPE GSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE GSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE OMGetRenderTargets(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **) override {}
            void STDMETHODCALLTYPE OMGetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **,UINT,UINT,ID3D11UnorderedAccessView **) override {}
            void STDMETHODCALLTYPE OMGetBlendState(ID3D11BlendState **,FLOAT[4],UINT *) override {}
            void STDMETHODCALLTYPE OMGetDepthStencilState(ID3D11DepthStencilState **,UINT *) override {}
            void STDMETHODCALLTYPE SOGetTargets(UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE RSGetState(ID3D11RasterizerState **) override {}
            void STDMETHODCALLTYPE RSGetViewports(UINT *,D3D11_VIEWPORT *) override {}
            void STDMETHODCALLTYPE RSGetScissorRects(UINT *,D3D11_RECT *) override {}
            void STDMETHODCALLTYPE HSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE HSGetShader(ID3D11HullShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE HSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE HSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE DSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE DSGetShader(ID3D11DomainShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE DSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE DSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE CSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
            void STDMETHODCALLTYPE CSGetUnorderedAccessViews(UINT,UINT,ID3D11UnorderedAccessView **) override {}
            void STDMETHODCALLTYPE CSGetShader(ID3D11ComputeShader **,ID3D11ClassInstance **,UINT *) override {}
            void STDMETHODCALLTYPE CSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
            void STDMETHODCALLTYPE CSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
            void STDMETHODCALLTYPE ClearState() override {}
            void STDMETHODCALLTYPE Flush() override {}
            D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE GetType() override { return D3D11_DEVICE_CONTEXT_IMMEDIATE; }
            UINT STDMETHODCALLTYPE GetContextFlags() override { return 0; }
            HRESULT STDMETHODCALLTYPE FinishCommandList(BOOL,ID3D11CommandList **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CopySubresourceRegion1(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *,UINT) override {}
            void STDMETHODCALLTYPE UpdateSubresource1(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT,UINT) override {}
            void STDMETHODCALLTYPE DiscardResource(ID3D11Resource *) override {}
            void STDMETHODCALLTYPE DiscardView(ID3D11View *) override {}
            void STDMETHODCALLTYPE VSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE HSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE DSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE GSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE PSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE CSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
            void STDMETHODCALLTYPE VSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE HSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE DSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE GSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE PSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE CSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
            void STDMETHODCALLTYPE SwapDeviceContextState(ID3DDeviceContextState *,ID3DDeviceContextState **) override {}
            void STDMETHODCALLTYPE ClearView(ID3D11View *,const FLOAT[4],const D3D11_RECT *,UINT) override {}
            void STDMETHODCALLTYPE DiscardView1(ID3D11View *,const D3D11_RECT *,UINT) override {}
            HRESULT STDMETHODCALLTYPE UpdateTileMappings(ID3D11Resource *,UINT,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT,const UINT *,const UINT *,const UINT *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CopyTileMappings(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,UINT) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CopyTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT64,UINT) override {}
            void STDMETHODCALLTYPE UpdateTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,const void *,UINT) override {}
            HRESULT STDMETHODCALLTYPE ResizeTilePool(ID3D11Buffer *,UINT64) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE TiledResourceBarrier(ID3D11DeviceChild *,ID3D11DeviceChild *) override {}
            BOOL STDMETHODCALLTYPE IsAnnotationEnabled() override { return FALSE; }
            void STDMETHODCALLTYPE SetMarkerInt(LPCWSTR,INT) override {}
            void STDMETHODCALLTYPE BeginEventInt(LPCWSTR,INT) override {}
            void STDMETHODCALLTYPE EndEvent() override {}
            void STDMETHODCALLTYPE Flush1(D3D11_CONTEXT_TYPE,HANDLE) override {}
            void STDMETHODCALLTYPE SetHardwareProtectionState(BOOL) override {}
            void STDMETHODCALLTYPE GetHardwareProtectionState(BOOL *) override {}
            HRESULT STDMETHODCALLTYPE Signal(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Wait(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
        };
        struct SpyDevice final : ID3D11Device5 {
            ULONG refs=1;
            ID3D11Buffer *createdBuf=nullptr;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(ID3D11Device5) || id==__uuidof(ID3D11Device)) { *out=this; AddRef(); return S_OK; }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Buffer **out) override {
                if (!out || !createdBuf) return E_NOTIMPL;
                createdBuf->AddRef(); *out=createdBuf; return S_OK;
            }
            HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture1D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC *,ID3D11ShaderResourceView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC *,ID3D11UnorderedAccessView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC *,ID3D11RenderTargetView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource *,const D3D11_DEPTH_STENCIL_VIEW_DESC *,ID3D11DepthStencilView **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC *,UINT,const void *,SIZE_T,ID3D11InputLayout **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateVertexShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11VertexShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void *,SIZE_T,const D3D11_SO_DECLARATION_ENTRY *,UINT,const UINT *,UINT,UINT,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePixelShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11PixelShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateHullShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11HullShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDomainShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11DomainShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateComputeShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11ComputeShader **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC *,ID3D11BlendState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC *,ID3D11DepthStencilState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC *,ID3D11RasterizerState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC *,ID3D11SamplerState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC *,ID3D11Query **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC *,ID3D11Predicate **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC *,ID3D11Counter **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT,ID3D11DeviceContext **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT,UINT,UINT *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO *) override {}
            HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC *,D3D11_COUNTER_TYPE *,UINT *,LPSTR,UINT *,LPSTR,UINT *,LPSTR,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
            D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override { return D3D_FEATURE_LEVEL_11_1; }
            UINT STDMETHODCALLTYPE GetCreationFlags() override { return 0; }
            HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
            void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext **) override {}
            HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT) override { return S_OK; }
            UINT STDMETHODCALLTYPE GetExceptionMode() override { return 0; }
            void STDMETHODCALLTYPE GetImmediateContext1(ID3D11DeviceContext1 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext1(UINT,ID3D11DeviceContext1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateBlendState1(const D3D11_BLEND_DESC1 *,ID3D11BlendState1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState1(const D3D11_RASTERIZER_DESC1 *,ID3D11RasterizerState1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateDeviceContextState(UINT,const D3D_FEATURE_LEVEL *,UINT,UINT,REFIID,D3D_FEATURE_LEVEL *,ID3DDeviceContextState **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResource1(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE OpenSharedResourceByName(LPCWSTR,DWORD,REFIID,void **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetImmediateContext2(ID3D11DeviceContext2 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext2(UINT,ID3D11DeviceContext2 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetResourceTiling(ID3D11Resource *,UINT *,D3D11_PACKED_MIP_DESC *,D3D11_TILE_SHAPE *,UINT *,UINT,D3D11_SUBRESOURCE_TILING *) override {}
            HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels1(DXGI_FORMAT,UINT,UINT,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2D1(const D3D11_TEXTURE2D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture3D1(const D3D11_TEXTURE3D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRasterizerState2(const D3D11_RASTERIZER_DESC2 *,ID3D11RasterizerState2 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateShaderResourceView1(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC1 *,ID3D11ShaderResourceView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView1(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC1 *,ID3D11UnorderedAccessView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateRenderTargetView1(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC1 *,ID3D11RenderTargetView1 **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateQuery1(const D3D11_QUERY_DESC1 *,ID3D11Query1 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE GetImmediateContext3(ID3D11DeviceContext3 **) override {}
            HRESULT STDMETHODCALLTYPE CreateDeferredContext3(UINT,ID3D11DeviceContext3 **) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE WriteToSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
            void STDMETHODCALLTYPE ReadFromSubresource(void *,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
            HRESULT STDMETHODCALLTYPE RegisterDeviceRemovedEvent(HANDLE,DWORD *) override { return E_NOTIMPL; }
            void STDMETHODCALLTYPE UnregisterDeviceRemoved(DWORD) override {}
            HRESULT STDMETHODCALLTYPE OpenSharedFence(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateFence(UINT64,D3D11_FENCE_FLAG,REFIID,void **) override { return E_NOTIMPL; }
        };
#if BC250_DXVK_ENGINE_ABI_MINOR>=11
        struct SpyEngine final : IBc250DxvkDevice8 {
            ULONG refs=1; SpyDevice *dev=nullptr; SpyContext *ctx=nullptr;
            unsigned ifaceCalls=0; UINT32 lastIfaceCount=0;
            std::vector<BC250_DXVK_POINTER_DATA> lastIfaceData;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(IBc250DxvkDevice4)) { *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK; }
                if (id==__uuidof(IBc250DxvkDevice8)) { *out=static_cast<IBc250DxvkDevice8 *>(this); AddRef(); return S_OK; }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override { return dev->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override { return ctx->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE PrepareOffer(ID3D11Resource *,UINT,BC250_DXVK_OFFER_MEMORY *,UINT *) override { return S_FALSE; }
            HRESULT STDMETHODCALLTYPE EndOffer(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE TrackResourceMemory(ID3D11Resource *,UINT64) override { return S_FALSE; }
            void STDMETHODCALLTYPE SetMemoryReporting(BOOL) override {}
            void STDMETHODCALLTYPE ReportMemory() override {}
            HRESULT STDMETHODCALLTYPE GetBufferCreateInfo(const D3D11_BUFFER_DESC *,VkBufferCreateInfo *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateBufferFromVkBuffer(const D3D11_BUFFER_DESC *,const VkBufferCreateInfo *,VkBuffer,ID3D11Buffer **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetShaderWithIfaces(REFIID,IUnknown *,UINT32 count,const UINT32 *,const BC250_DXVK_POINTER_DATA *pd) override {
                ++ifaceCalls; lastIfaceCount=count;
                lastIfaceData.assign(pd,pd+count);
                return S_OK;
            }
            UINT32 STDMETHODCALLTYPE GetMaxIfaceSlots() override { return 64u; }
        };
#else
        struct SpyEngine final : IBc250DxvkDevice4 {
            ULONG refs=1; SpyDevice *dev=nullptr; SpyContext *ctx=nullptr;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
                if (id==__uuidof(IBc250DxvkDevice4)) { *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK; }
                *out=nullptr; return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
            ULONG STDMETHODCALLTYPE Release() override { return --refs; }
            HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override { return dev->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override { return ctx->QueryInterface(id,out); }
            HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
            HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
        };
#endif
        const unsigned spyDdiBudgetBefore=ddi_error_line_budget.load();
        static SpyEngine spyEng; static SpyDevice spyDev; static SpyContext spyCtx;
        spyDev={}; spyCtx={}; spyEng={}; spyEng.dev=&spyDev; spyEng.ctx=&spyCtx;
        static unsigned spyErrors=0; static HRESULT spyLastHr=S_OK;
        spyErrors=0; spyLastHr=S_OK;
        auto spySetError=[](D3D10DDI_HRTCORELAYER,HRESULT hr) { ++spyErrors; spyLastHr=hr; };
        auto spyCreateEngine=[](const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **out) -> HRESULT {
            spyEng.refs=1; *out=&spyEng; return S_OK;
        };
        DeviceOwner spyOwner; DdiDeviceHandle spyHandle{&spyOwner};
        D3DDDI_DEVICECALLBACKS skt{}; skt.pfnCreateContextVirtualCb=createContext;
        skt.pfnDestroyContextCb=destroyContext; skt.pfnDestroySynchronizationObjectCb=destroySync;
        D3D10DDI_CORELAYER_DEVICECALLBACKS sum{}; sum.pfnSetErrorCb=spySetError;
        DXGI_DDI_BASE_CALLBACKS sdxgi{};
        D3D10DDIARG_CREATEDEVICE sargs{}; sargs.hRTDevice.handle=&identity; sargs.pKTCallbacks=&skt;
        sargs.pUMCallbacks=&sum; sargs.DXGIBaseDDI.pDXGIBaseCallbacks=&sdxgi;
        auto spyAdapter=[](const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_ADAPTER_INFO *out) -> HRESULT {
            out->MaxFeatureLevel=D3D_FEATURE_LEVEL_11_1; return S_OK;
        };
        BC250_DXVK_ENGINE_FUNCS sfuncs{sizeof(sfuncs),kRequiredEngineAbi,requirements,freeRequirements,spyAdapter,spyCreateEngine};
        BC250_DXVK_SHELL_SERVICES ssvc{}; ssvc.Size=sizeof(ssvc);
        {RuntimeDomain::Scope sc(spyOwner.runtime().domain); REQUIRE(spyOwner.initialize(sargs,1,get,sfuncs,D3D_FEATURE_LEVEL_11_1,ssvc)==S_OK);}

        const auto tbl=make_render_device_table();
        const D3D10DDI_HDEVICE sh{&spyHandle};

        // 1. fill_viewports zero-copy (count==0 -> nullptr, count>0 -> exact data, invalid inputs rejected).
        tbl.pfnSetViewports(sh,0,16,nullptr);
        REQUIRE(spyErrors==0 && spyCtx.rsVpCalls==1 && spyCtx.lastCount==0 && spyCtx.lastPtrNull);
        const D3D10_DDI_VIEWPORT vp{1.f,2.f,640.f,360.f,0.f,1.f};
        tbl.pfnSetViewports(sh,1,15,&vp);
        REQUIRE(spyErrors==0 && spyCtx.rsVpCalls==2 && spyCtx.lastCount==1 && !spyCtx.lastPtrNull &&
                spyCtx.lastVp0.Width==640.f && spyCtx.lastVp0.Height==360.f);
        tbl.pfnSetViewports(sh,17,0,&vp);
        tbl.pfnSetViewports(sh,1,16,&vp);
        tbl.pfnSetViewports(sh,1,0,nullptr);
        REQUIRE(spyErrors==3 && spyLastHr==D3DDDIERR_DEVICEREMOVED && spyCtx.rsVpCalls==2);

        // 2. Cached buffer flags avoid GetDesc on indirect draw and SO targets (accept, reject, and fallback).
        SpyBuffer sb{};
        sb.desc.ByteWidth=64; sb.desc.BindFlags=D3D11_BIND_STREAM_OUTPUT; sb.desc.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        DdiResource cachedBuf{};
        cachedBuf.object=&sb; cachedBuf.dimension=D3D10DDIRESOURCE_BUFFER;
        cachedBuf.width=64; cachedBuf.usage=D3D11_USAGE_STAGING; cachedBuf.cpu_access=D3D11_CPU_ACCESS_READ;
        cachedBuf.bind_flags=D3D11_BIND_STREAM_OUTPUT;
        cachedBuf.misc_flags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS; cachedBuf.has_buffer_flags=true;
        const D3D10DDI_HRESOURCE ch{&cachedBuf};
        const D3D11_BUFFER_DESC gotCached=cached_buffer_desc(ch,&sb);
        REQUIRE(gotCached.ByteWidth==64 && gotCached.Usage==D3D11_USAGE_STAGING &&
                gotCached.CPUAccessFlags==D3D11_CPU_ACCESS_READ &&
                gotCached.BindFlags==D3D11_BIND_STREAM_OUTPUT &&
                gotCached.MiscFlags==D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS && sb.getDescCalls==0);
        // Tile pools can be resized via ResizeTilePool, so CreateResource leaves has_buffer_flags false.
        {
            SpyBuffer tileBuf{};
            spyDev.createdBuf=&tileBuf;
            DdiResource tileSlot{};
            int tileToken=0;
            D3D10DDI_MIPINFO tileMip{65536,1,1,65536,1,1};
            D3D11DDIARG_CREATERESOURCE tileDesc{};
            tileDesc.pMipInfoList=&tileMip; tileDesc.MipLevels=1; tileDesc.ArraySize=1;
            tileDesc.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
            tileDesc.Usage=D3D10_DDI_USAGE_DEFAULT;
            tileDesc.MiscFlags=D3DWDDM1_3DDI_RESOURCE_MISC_TILE_POOL;
            tbl.pfnCreateResource(sh,&tileDesc,D3D10DDI_HRESOURCE{&tileSlot},D3D10DDI_HRTRESOURCE{&tileToken});
            REQUIRE(tileSlot.object==&tileBuf && !tileSlot.has_buffer_flags &&
                    (tileSlot.misc_flags & D3D11_RESOURCE_MISC_TILE_POOL)!=0);
            tbl.pfnDestroyResource(sh,D3D10DDI_HRESOURCE{&tileSlot});
            spyDev.createdBuf=nullptr;
        }
        const UINT zeroOff=0,badSoOff=68;
        tbl.pfnSoSetTargets(sh,0,4,nullptr,nullptr);
        REQUIRE(spyCtx.soCalls==1 && spyCtx.lastCount==0 && spyCtx.lastPtrNull);
        tbl.pfnDrawInstancedIndirect(sh,ch,0);
        tbl.pfnDrawIndexedInstancedIndirect(sh,ch,4);
        tbl.pfnDispatchIndirect(sh,ch,8);
        tbl.pfnSoSetTargets(sh,1,3,&ch,&zeroOff);
        REQUIRE(spyErrors==3 && spyCtx.indCalls==3 && spyCtx.soCalls==2 && sb.getDescCalls==0);
        tbl.pfnDrawInstancedIndirect(sh,ch,60);
        tbl.pfnSoSetTargets(sh,1,3,&ch,&badSoOff);
        cachedBuf.misc_flags=0; cachedBuf.bind_flags=0;
        tbl.pfnDrawInstancedIndirect(sh,ch,0);
        tbl.pfnSoSetTargets(sh,1,3,&ch,&zeroOff);
        REQUIRE(spyErrors==7 && spyCtx.indCalls==3 && spyCtx.soCalls==2 && sb.getDescCalls==0);
        cachedBuf.has_buffer_flags=false;
        tbl.pfnDrawInstancedIndirect(sh,ch,0);
        tbl.pfnSoSetTargets(sh,1,3,&ch,&zeroOff);
        REQUIRE(spyErrors==7 && spyCtx.indCalls==4 && spyCtx.soCalls==3 && sb.getDescCalls==2);

#if BC250_DXVK_ENGINE_ABI_MINOR>=11
        // 3. bind_ifaces exercises both stack[32] (count==2) and heap fallback (count==40).
        {
            int psTok{};
            DdiShader ps{reinterpret_cast<IUnknown *>(&psTok),ShaderStage::pixel};
            const D3D10DDI_HSHADER psH{&ps};
            UINT ifaces[40]{}; D3D11DDIARG_POINTERDATA pd[40]{};
            for (UINT i=0;i<40;++i) {
                ifaces[i]=100u+i;
                pd[i].uCBOffset=i*4u; pd[i].uCBID=i%14u; pd[i].uBaseSamp=i%16u; pd[i].uBaseTex=i%128u;
            }
            tbl.pfnPsSetShaderWithIfaces(sh,psH,2,ifaces,pd);
            REQUIRE(spyErrors==7 && spyEng.ifaceCalls==1 && spyEng.lastIfaceCount==2 &&
                    spyEng.lastIfaceData[1].CbOffset==4u && spyEng.lastIfaceData[1].CbId==1u &&
                    spyEng.lastIfaceData[1].BaseSampler==1u && spyEng.lastIfaceData[1].BaseTexture==1u);
            tbl.pfnPsSetShaderWithIfaces(sh,psH,40,ifaces,pd);
            REQUIRE(spyErrors==7 && spyEng.ifaceCalls==2 && spyEng.lastIfaceCount==40 &&
                    spyEng.lastIfaceData[39].CbOffset==156u && spyEng.lastIfaceData[39].CbId==11u &&
                    spyEng.lastIfaceData[39].BaseSampler==7u && spyEng.lastIfaceData[39].BaseTexture==39u);
        }
#endif

        // 4. DdiEntryClassScope preserves step-by-step nested restoration including from pre-seeded nothing.
        REQUIRE(ddi_entry_class==DdiErrorClass::removed_only);
        {
            DdiEntryClassScope s0(DdiErrorClass::removed_only);
            REQUIRE(!s0.changed && ddi_entry_class==DdiErrorClass::removed_only);
            {
                DdiEntryClassScope s1(DdiErrorClass::out_of_memory);
                REQUIRE(s1.changed && ddi_entry_class==DdiErrorClass::out_of_memory);
                {
                    DdiEntryClassScope s2(DdiErrorClass::removed_only);
                    REQUIRE(s2.changed && ddi_entry_class==DdiErrorClass::removed_only);
                }
                REQUIRE(ddi_entry_class==DdiErrorClass::out_of_memory);
            }
            REQUIRE(ddi_entry_class==DdiErrorClass::removed_only);
        }
        REQUIRE(ddi_entry_class==DdiErrorClass::removed_only);
        ddi_entry_class=DdiErrorClass::nothing;
        {
            DdiEntryClassScope s3(DdiErrorClass::removed_only);
            REQUIRE(s3.changed && ddi_entry_class==DdiErrorClass::removed_only);
        }
        REQUIRE(ddi_entry_class==DdiErrorClass::nothing);
        ddi_entry_class=DdiErrorClass::removed_only;

        // 5. Present hazard classification via DDI pfnPresent / pfnPresent1:
        //    - Single-surface non-Blt on owned scanout RuntimeSurface tracks per-allocation without raising barrier.
        //    - Blt, destination, opened, non-scanout, and multi-surface Present1 batch all raise present_barrier.
        {
            RuntimeSurface surfA{}; surfA.scanout=true; surfA.opened=false;
            surfA.desc={64,64,1,1,DXGI_FORMAT_B8G8R8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET,0,0,D3D11_TEXTURE_LAYOUT_UNDEFINED};
            RuntimeSurface surfB{}; surfB.scanout=true; surfB.opened=false;
            surfB.desc=surfA.desc;
            RuntimeSurface surfOpened{}; surfOpened.scanout=true; surfOpened.opened=true; surfOpened.desc=surfA.desc;
            RuntimeSurface surfNoScan{}; surfNoScan.scanout=false; surfNoScan.opened=false; surfNoScan.desc=surfA.desc;
            DdiResource resA{}; resA.object=&sb; resA.present_allocation=301; resA.runtime_surface=&surfA;
            DdiResource resB{}; resB.object=&sb; resB.present_allocation=302; resB.runtime_surface=&surfB;
            DdiResource resOpened{}; resOpened.object=&sb; resOpened.present_allocation=303; resOpened.runtime_surface=&surfOpened;
            DdiResource resNoScan{}; resNoScan.object=&sb; resNoScan.present_allocation=304; resNoScan.runtime_surface=&surfNoScan;
            DdiDeviceHandle spyStorage{&spyOwner};
            int dxgiTok=0;
            const auto dxgi14=make_dxgi1_4_device_table();
            const auto dxgi161=make_dxgi1_6_1_device_table();
            static UINT64 hCpu=0; hCpu=0;
            spyOwner.runtime().KTCallbacks.pfnCreateSynchronizationObject2Cb=[](HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *out)->HRESULT{
                out->hSyncObject=801; out->Info.MonitoredFence.FenceValueCPUVirtualAddress=&hCpu; return S_OK;
            };
            spyOwner.runtime().KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb=[](HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *)->HRESULT{ return S_OK; };
            spyOwner.runtime().KTCallbacks.pfnSignalSynchronizationObjectFromGpu2Cb=[](HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *)->HRESULT{ return S_OK; };
            DXGI_DDI_BASE_CALLBACKS hDxgi{};
            hDxgi.pfnPresentCb=[](HANDLE,DXGIDDICB_PRESENT *)->HRESULT{ return S_OK; };
            spyOwner.runtime().DXGICallbacks=&hDxgi;

            // 5a. Flags.Flip on owned scanout primary -> tracked, barrier stays 0.
            DXGI_DDI_ARG_PRESENT pa{};
            pa.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&spyStorage);
            pa.hSurfaceToPresent=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resA);
            pa.pDXGIContext=&dxgiTok; pa.Flags.Flip=1;
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==1 && spyOwner.bridge().present_barrier==0 &&
                    spyOwner.bridge().present_inflight[0].allocation==301 &&
                    spyOwner.bridge().present_inflight[0].value==1);

            // 5b. Windowed flip-model (Flags.Flip==0, Flags.Blt==0) on owned scanout primary -> tracked, barrier stays 0.
            pa.hSurfaceToPresent=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resB);
            pa.Flags.Value=0;
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==2 && spyOwner.bridge().present_barrier==0 &&
                    spyOwner.bridge().present_inflight[1].allocation==302 &&
                    spyOwner.bridge().present_inflight[1].value==2);

            // 5c. Flags.Blt -> conservative barrier.
            pa.hSurfaceToPresent=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resA);
            pa.Flags.Blt=1;
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==3 && spyOwner.bridge().present_barrier==3);

            // 5d. Named destination -> conservative barrier.
            pa.Flags.Value=0; pa.Flags.Flip=1;
            pa.hDstResource=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resB);
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==4 && spyOwner.bridge().present_barrier==4);
            pa.hDstResource=0;

            // 5e. Opened scanout surface -> conservative barrier.
            pa.hSurfaceToPresent=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resOpened);
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==5 && spyOwner.bridge().present_barrier==5);

            // 5f. Non-scanout surface -> conservative barrier.
            pa.hSurfaceToPresent=reinterpret_cast<DXGI_DDI_HRESOURCE>(&resNoScan);
            REQUIRE(dxgi14.pfnPresent(&pa)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==6 && spyOwner.bridge().present_barrier==6);

            // 5g. Present1 single-surface flip -> tracked; Present1 multi-surface batch (2 surfaces) -> conservative barrier.
            DXGI_DDI_ARG_PRESENTSURFACE ps[2]{
                {reinterpret_cast<DXGI_DDI_HRESOURCE>(&resA),0},
                {reinterpret_cast<DXGI_DDI_HRESOURCE>(&resB),0},
            };
            DXGI_DDI_ARG_PRESENT1 p1{};
            p1.hDevice=pa.hDevice; p1.phSurfacesToPresent=ps; p1.SurfacesToPresent=1;
            p1.pDXGIContext=&dxgiTok; p1.Flags.Flip=1;
            REQUIRE(dxgi14.pfnPresent1(&p1)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==7 && spyOwner.bridge().present_barrier==6);
            p1.SurfacesToPresent=2;
            REQUIRE(dxgi14.pfnPresent1(&p1)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==8 && spyOwner.bridge().present_barrier==8);
            DXGI1_6_1_DDI_ARG_PRESENT p161{};
            p161.hDevice=pa.hDevice; p161.phSurfacesToPresent=ps; p161.SurfacesToPresent=1;
            p161.pDXGIContext=&dxgiTok; p161.Flags.Flip=1;
            REQUIRE(dxgi161.pfnPresent1(&p161)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==9 && spyOwner.bridge().present_barrier==8);
            p161.SurfacesToPresent=2;
            REQUIRE(dxgi161.pfnPresent1(&p161)==S_OK);
            REQUIRE(spyOwner.bridge().present_value==10 && spyOwner.bridge().present_barrier==10);

            // Retire fence before DeviceOwner::close().
            hCpu=10;
        }

        {RuntimeDomain::Scope sc(spyOwner.runtime().domain); REQUIRE(spyOwner.close()==S_OK);}
        REQUIRE(spyEng.refs==0 && spyDev.refs==1 && spyCtx.refs==1 && !spyOwner.has_live_objects());
        ddi_error_line_budget.store(spyDdiBudgetBefore);
        std::puts("PASS D3D11 complementary hot-path controls: zero-GetDesc cached buffer flags, fill_viewports zero-copy, stack/heap bind_ifaces, DdiEntryClassScope, present hazard classification");
    }
}
