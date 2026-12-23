// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Production table dispatch and owner initialization; controlled engine/kernel callbacks.
// WARP supplies real COM devices/resources without a window. This is not a hosted-GPU rendering test.
#include "ddi-wddm2.h"
#include "ddi-wddm22.h"
#include "ddi-resource.h"
#include "ddi-transfer.h"
#include "engine-abi.h"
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
        rriDev=dev; rriCtx=ctx; rriNextAlloc=201; rriPagingCpu=10; rriPresentCpu=0;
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
            m->PagingFenceValue=rriPagingCpu;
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

            create_refused_note_budget().store(noteBudgetBefore);
            ddi_error_line_budget.store(ddiBudgetBefore);
            owner2.runtime().UMCallbacks.pfnSetErrorCb=prevSetError;
        }

        {RuntimeDomain::Scope scope(owner2.runtime().domain);REQUIRE(owner2.close()==S_OK);}
        REQUIRE(rriEngine.refs==0 && !owner2.has_live_objects());
        ctx->Release(); dev->Release(); FreeLibrary(d3dMod);
        std::puts("PASS BD-447 heterogeneous RRI lifecycle: mixed RuntimeSurface/ordinary rotation, alias re-bind, Present after rotation, DestroyResource in both orders");
    }
}
