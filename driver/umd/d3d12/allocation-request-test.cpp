// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "allocation-request.h"
#include "scanout-mode.h"
#include "adapter-contract.h"
#include "shared-buffer-record.h"
#include "../../contract/bc250_shared_resource_alloc.h"
#include "../../kmd/gdi_private.h"
extern "C" {
#include "../../kmd/umd_blob.h"
}
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <vector>
using namespace native12;
namespace {
unsigned checks=0;
// Not assert: the gate must not depend on NDEBUG, and a count of checks makes a test that silently ran
// nothing visible in the build log.
#define CHECK(expr) do{++checks;if(!(expr)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#expr);std::fflush(stdout);std::abort();}}while(0)
bc250_scanout_caps caps_on(unsigned width=1920,unsigned height=1200,unsigned extra=0) {
    bc250_scanout_caps caps{};
    caps.magic=BC250_SCANOUT_CAPS_MAGIC;caps.version=BC250_SCANOUT_CAPS_VERSION;caps.size=sizeof(caps);
    caps.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|extra;caps.post_width=width;caps.post_height=height;
    return caps;
}
// The record on the wire, read as the words the kernel driver and the compositor's opener read.
void check_scanout_record(const AllocationRequest& r,unsigned width,unsigned height,unsigned dxgi) {
    CHECK(r.args.pPrivateDriverData==&r.resource);
    CHECK(r.args.PrivateDriverDataSize==sizeof(BC250_SURFACE_RESOURCE_PRIVATE));
    unsigned long w[16];std::memcpy(w,r.args.pPrivateDriverData,sizeof(w));
    CHECK(w[0]==BC250_SURFACE_RESOURCE_MAGIC && w[1]==3 && w[2]==1 &&
          w[3]==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT));
    CHECK(w[4]==width && w[5]==height && w[6]==1 && w[7]==1 && w[8]==dxgi);
    CHECK(w[9]==1 && w[10]==0 && w[11]==BC250_SCANOUT_RECORD_USAGE && w[12]==BC250_SCANOUT_RECORD_BIND);
    CHECK(!w[13] && !w[14] && w[15]==BC250_SCANOUT_RECORD_LAYOUT);
    // Byte for byte the contract builder's record: the D3D11 shell's write and this one are one shape.
    BC250_SURFACE_RESOURCE_PRIVATE built{};
    Bc250ScanoutRecordInit(&built,width,height,dxgi);
    CHECK(!std::memcmp(&built,r.args.pPrivateDriverData,sizeof(built)));
    // The parsers the kernel driver and the compositor use must both admit it, and must read it as a
    // shared scan-out record with no cached CPU reader.
    int shared=0,cached=0;
    CHECK(Bc250SurfaceResourcePolicy(r.args.pPrivateDriverData,r.args.PrivateDriverDataSize,&shared,&cached));
    CHECK(shared==1 && !cached);
    CHECK(Bc250SurfaceResourceScanout(r.args.pPrivateDriverData,r.args.PrivateDriverDataSize));
    unsigned long version=0,access=0;
    CHECK(Bc250SurfaceResourceIntent(r.args.pPrivateDriverData,r.args.PrivateDriverDataSize,&version,&access));
    CHECK(version==3 && access==5);
    // And the placement arithmetic must call it scannable from the opened side, which is the one
    // question the compositor's CheckDirectFlipSupport asks about an application's buffer.
    CHECK(WddmGdiRecordScannable(r.args.pPrivateDriverData,r.args.PrivateDriverDataSize));
    CHECK(WddmGdiCreatedScannable(r.args.pPrivateDriverData,r.args.PrivateDriverDataSize));
}
// A kernel driver's mode list for scanout_mode_offered (C71): the entries the three D3DKMT calls see, and
// what each call does. grow makes the first read find one entry more than the count said
// (STATUS_BUFFER_TOO_SMALL), as a list that changed between the two calls.
struct FakeKmt {
    std::vector<D3DKMT_DISPLAYMODE> modes;
    NTSTATUS open_status=0,count_status=0,read_status=0,close_status=0;
    D3DKMT_HANDLE handle=0x40;
    unsigned grow=0;
    unsigned opens=0,counts=0,reads=0,closes=0;
    LUID luid{};
    D3DDDI_VIDEO_PRESENT_SOURCE_ID source=99;
} kmt_fake;
NTSTATUS APIENTRY fake_open(D3DKMT_OPENADAPTERFROMLUID* args) {
    ++kmt_fake.opens;kmt_fake.luid=args->AdapterLuid;
    if(kmt_fake.open_status>=0)args->hAdapter=kmt_fake.handle;
    return kmt_fake.open_status;
}
NTSTATUS APIENTRY fake_list(D3DKMT_GETDISPLAYMODELIST* args) {
    CHECK(args->hAdapter==kmt_fake.handle);
    kmt_fake.source=args->VidPnSourceId;
    if(!args->pModeList){
        ++kmt_fake.counts;
        if(kmt_fake.count_status)return kmt_fake.count_status;
        args->ModeCount=UINT(kmt_fake.modes.size());
        return 0;
    }
    ++kmt_fake.reads;
    if(kmt_fake.read_status)return kmt_fake.read_status;
    if(kmt_fake.grow){
        --kmt_fake.grow;
        D3DKMT_DISPLAYMODE extra{};extra.Width=1280;extra.Height=720;
        kmt_fake.modes.push_back(extra);
    }
    if(args->ModeCount<kmt_fake.modes.size())return static_cast<NTSTATUS>(0xC0000023L);
    for(size_t i=0;i<kmt_fake.modes.size();++i)args->pModeList[i]=kmt_fake.modes[i];
    args->ModeCount=UINT(kmt_fake.modes.size());
    return 0;
}
NTSTATUS APIENTRY fake_close(const D3DKMT_CLOSEADAPTER* args) {
    CHECK(args->hAdapter==kmt_fake.handle);
    ++kmt_fake.closes;
    return kmt_fake.close_status;
}
D3DKMT_DISPLAYMODE mode(unsigned width,unsigned height,D3DDDIFORMAT format=D3DDDIFMT_A8R8G8B8) {
    D3DKMT_DISPLAYMODE m{};m.Width=width;m.Height=height;m.Format=format;
    return m;
}
}
int main() {
    HANDLE owner=reinterpret_cast<HANDLE>(UINT_PTR(0x123));
    AllocationRequest r;
    for(auto access:{AllocationAccess::GpuOnly,AllocationAccess::CpuWriteCombined,AllocationAccess::CpuCached}) {
        CHECK(r.prepare(65537,65536,access,owner)==S_OK);
        CHECK(r.args.hResource==owner && r.args.NumAllocations==1 && !r.args.hKMResource);
        CHECK(r.args.pAllocationInfo==&r.info && r.info.pPrivateDriverData==&r.blob);
        umd_alloc_view view{};
        CHECK(UmdBlobParseAlloc(r.info.pPrivateDriverData,r.info.PrivateDriverDataSize,&view)==UMD_BLOB_OK);
        CHECK(view.bytes==131072 && view.alignment==65536 && !view.exact_va && !view.requested_va);
        CHECK(view.cache_policy_valid && r.blob.va_size==view.bytes);
        CHECK(UmdBlobAllocCpuCached(&view)==(access==AllocationAccess::CpuCached));
        CHECK(view.heap==(access==AllocationAccess::GpuOnly?UMD_BLOB_HEAP_VRAM:UMD_BLOB_HEAP_GTT));
    }
    {
        // BD-405 / BD-502: GPU upload / BAR1 heap (pool L1, WRITE_COMBINE) against driver/kmd/umd_blob.c.
        // A VRAM blob without NO_CPU_ACCESS is CPU-visible, uncached (VidMm maps it write-combined), placed in
        // the local segment, and keeps its create-time CPU view (not CpuVisibleOnDemand).
        CHECK(r.prepare(65536,65536,AllocationAccess::CpuWriteCombinedLocal,owner)==S_OK);
        CHECK(r.blob.preferred_heap==AMDGPU_GEM_DOMAIN_VRAM && r.blob.gem_flags==AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED);
        umd_alloc_view view{};
        CHECK(UmdBlobParseAlloc(r.info.pPrivateDriverData,r.info.PrivateDriverDataSize,&view)==UMD_BLOB_OK);
        CHECK(view.heap==UMD_BLOB_HEAP_VRAM && view.cache_policy_valid && !view.scanout);
        CHECK(UmdBlobAllocCpuVisible(&view) && !UmdBlobAllocCpuCached(&view));
        CHECK(UmdBlobCpuViewClass(&view)==1ul);   // BC250_CPU_VIEW_UMD_MAPPABLE
        umd_placement placement{};
        CHECK(!UmdBlobPlacement(&view,1,2,0,&placement) && placement.preferred[0]==1 && !placement.preferred[1] &&
              placement.supported==1ul);
        CHECK(!UmdBlobAllocCpuVisibleOnDemand(&view,placement.supported,1ul<<1));
        CHECK(r.prepare(65536,65536,AllocationAccess::CpuWriteCombinedLocal,owner,true)==E_INVALIDARG &&
              !r.args.pAllocationInfo && !r.blob.magic);
    }
    // private-tiled (heap-import.h, EnvelopeCreate::Probe): the GPU-only request with a CPU view. To the kernel
    // driver's own parser the two forms differ in CpuVisible alone: the same heap, the same size, no cached view.
    for(const bool cpuView:{false,true}) {
        CHECK(r.prepare(65537,65536,AllocationAccess::GpuOnly,owner,cpuView)==S_OK);
        CHECK(r.args.hResource==owner && !r.args.pPrivateDriverData && !r.args.PrivateDriverDataSize);
        umd_alloc_view view{};
        CHECK(UmdBlobParseAlloc(r.info.pPrivateDriverData,r.info.PrivateDriverDataSize,&view)==UMD_BLOB_OK);
        CHECK(view.heap==UMD_BLOB_HEAP_VRAM && view.bytes==131072 && view.cache_policy_valid && !view.scanout);
        CHECK(view.gem_flags==(cpuView?0ull:uint64_t(AMDGPU_GEM_CREATE_NO_CPU_ACCESS)));
        CHECK(UmdBlobAllocCpuVisible(&view)==(cpuView?1:0) && !UmdBlobAllocCpuCached(&view));
        umd_placement placement{};
        CHECK(UmdBlobPlacement(&view,1,2,1,&placement)==1 && placement.preferred[0]==1 && placement.preferred[1]==2);
        // The view of a VRAM-first allocation is made at the create: the set has the local segment.
        CHECK(!UmdBlobAllocCpuVisibleOnDemand(&view,placement.supported,2));
    }
    for(auto access:{AllocationAccess::CpuWriteCombined,AllocationAccess::CpuCached})
        CHECK(r.prepare(65536,65536,access,owner,true)==E_INVALIDARG && !r.args.pAllocationInfo && !r.blob.magic);
    for(auto alignment:{uint64_t(0),uint64_t(2048),uint64_t(6144)})
        CHECK(r.prepare(1,alignment,AllocationAccess::GpuOnly)==E_INVALIDARG && !r.args.pAllocationInfo);
    CHECK(r.prepare(0,4096,AllocationAccess::GpuOnly)==E_INVALIDARG);
    CHECK(r.prepare(UINT64_MAX,4096,AllocationAccess::GpuOnly)==E_INVALIDARG);
    CHECK(r.prepare(1,4096,static_cast<AllocationAccess>(99))==E_INVALIDARG && !r.blob.magic);
    CHECK(r.prepare(1,4096,AllocationAccess::CpuCached)==S_OK && r.blob.alloc_size==4096);
    {
        r.blob.flags=BC250_UMD_A_SPARSE;umd_alloc_view view{};
        CHECK(UmdBlobParseAlloc(&r.blob,sizeof(r.blob),&view)==UMD_BLOB_BAD_FLAGS);
    }

    // BD-075: the shared surface's two records. The pair a create publishes must be the pair an opener decodes,
    // so the test decodes what it wrote and compares every field, and the kernel driver's own parser must admit it.
    {
        const uint32_t width=256,height=254,pitch=1024;
        const uint64_t size=uint64_t(pitch)*256;        // the rows a reader of four-row blocks takes
        const uint32_t bind=BC250_SHARED_BIND_SHADER_RESOURCE|BC250_SHARED_BIND_RENDER_TARGET;
        CHECK(r.prepare_shared_surface(width,height,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind,owner)==S_OK);
        CHECK(r.args.hResource==owner && r.args.NumAllocations==1 && !r.args.hKMResource);
        CHECK(r.args.pAllocationInfo==&r.info && r.info.pPrivateDriverData==&r.surface);
        CHECK(r.info.PrivateDriverDataSize==32 && r.args.PrivateDriverDataSize==64);
        CHECK(r.args.pPrivateDriverData==&r.texture);
        // Not a primary: no information flag and no video present source.
        CHECK(r.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE && r.info.VidPnSourceId==0);
        CHECK(r.held==size);
        CHECK(r.surface.magic==kLb7aMagic && r.surface.version==1 && r.surface.width==width &&
              r.surface.height==height && r.surface.pitch==pitch && r.surface.size==size &&
              r.surface.format==D3DDDIFMT_A8R8G8B8);
        CHECK(r.texture.Magic==BC250_SURFACE_RESOURCE_MAGIC && r.texture.Version==3 && r.texture.Shared==1 &&
              r.texture.Access==0 && r.texture.Width==width && r.texture.Height==height && r.texture.MipLevels==1 &&
              r.texture.ArraySize==1 && r.texture.Format==DXGI_FORMAT_B8G8R8A8_UNORM && r.texture.SampleCount==1 &&
              !r.texture.SampleQuality && r.texture.Usage==0 && r.texture.BindFlags==bind &&
              !r.texture.CpuAccessFlags && !r.texture.MiscFlags && r.texture.TextureLayout==0);
        int shared_cpu=-1,cached_cpu=-1;
        CHECK(Bc250SurfaceResourcePolicy(&r.texture,sizeof(r.texture),&shared_cpu,&cached_cpu)==1);
        CHECK(shared_cpu==1 && cached_cpu==0);          // shared, and no cached CPU mapping is asked for
        BC250_SHARED_SURFACE back{};
        CHECK(Bc250SharedSurfaceDecodeWhy(&r.texture,sizeof(r.texture),&r.surface,sizeof(r.surface),&back,nullptr)==
              BC250_SHARED_SURFACE_OK);
        CHECK(back.Width==width && back.Height==height && back.Pitch==pitch && back.Size==size &&
              back.DxgiFormat==DXGI_FORMAT_B8G8R8A8_UNORM && back.D3dDdiFormat==D3DDDIFMT_A8R8G8B8 &&
              back.BindFlags==bind && back.BytesPerPixel==4 && back.Shared==1 && !back.Access && !back.MiscFlags);
        // The other composed rows, with their own pixel size and D3DDDIFORMAT.
        struct Row { DXGI_FORMAT dxgi; uint32_t d3dddi,bpp; };
        for(const Row row:{Row{DXGI_FORMAT_R8G8B8A8_UNORM,D3DDDIFMT_A8B8G8R8,4},
                           Row{DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,D3DDDIFMT_A8R8G8B8,4},
                           Row{DXGI_FORMAT_R10G10B10A2_UNORM,D3DDDIFMT_A2B10G10R10,4},
                           Row{DXGI_FORMAT_R16G16B16A16_FLOAT,D3DDDIFMT_A16B16G16R16F,8},
                           Row{DXGI_FORMAT_A8_UNORM,D3DDDIFMT_A8,1}}) {
            const uint32_t row_pitch=((64*row.bpp+255)&~255u);
            CHECK(r.prepare_shared_surface(64,64,row_pitch,row.dxgi,uint64_t(row_pitch)*64,
                                           BC250_SHARED_BIND_RENDER_TARGET,owner)==S_OK);
            CHECK(r.surface.format==row.d3dddi && r.texture.Format==uint32_t(row.dxgi));
        }
        // BD-408: the X views of the BGRA8 storage row. The LB7A format is the storage row's, A8R8G8B8, and the
        // resource record keeps the X format, so the opener rebuilds the X format and never exposes the fourth byte.
        for(const DXGI_FORMAT x:{DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB}) {
            CHECK(r.prepare_shared_surface(624,441,2560,x,1138688,bind,owner)==S_OK);
            CHECK(r.surface.format==D3DDDIFMT_A8R8G8B8 && r.texture.Format==uint32_t(x) &&
                  r.args.PrivateDriverDataSize==64 && r.info.PrivateDriverDataSize==32);
            BC250_SHARED_SURFACE xb{};
            CHECK(Bc250SharedSurfaceDecodeWhy(&r.texture,sizeof(r.texture),&r.surface,sizeof(r.surface),&xb,nullptr)==
                  BC250_SHARED_SURFACE_OK && xb.DxgiFormat==uint32_t(x) && xb.D3dDdiFormat==D3DDDIFMT_A8R8G8B8);
        }
        CHECK(r.prepare_shared_surface(624,441,2560,DXGI_FORMAT_B8G8R8X8_TYPELESS,1138688,bind,owner)==E_NOTIMPL);
        // Every refusal, each leaving nothing behind: a pitch that is not a multiple of 16 and one below the row,
        // a size that is not page rounded and one that does not cover four-row blocks, an empty and an oversized
        // edge, bind flags outside the mask, and a format no shared surface has.
        for(const uint32_t bad_pitch:{uint32_t(0),uint32_t(1020),uint32_t(512)})
            CHECK(r.prepare_shared_surface(256,254,bad_pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind)==E_INVALIDARG &&
                  !r.texture.Magic && !r.surface.magic && !r.args.pAllocationInfo);
        CHECK(r.prepare_shared_surface(256,254,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size+16,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(256,254,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,uint64_t(pitch)*252,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(0,254,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(256,0,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(8193,254,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(256,8193,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,bind)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(256,254,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,0x4,owner)==E_INVALIDARG);
        CHECK(r.prepare_shared_surface(256,254,pitch,DXGI_FORMAT_R32_UINT,size,bind)==E_NOTIMPL &&
              !r.texture.Magic && !r.surface.magic);
        // The primary's own record is unchanged by all this: v1, PRIMARY, and no texture record on the wire.
        CHECK(r.prepare_surface(256,254,pitch,D3DDDIFMT_A8R8G8B8,size,owner)==S_OK);
        CHECK(r.args.PrivateDriverDataSize==kE26rV1Bytes && r.args.pPrivateDriverData==&r.resource &&
              r.resource.version==1 && r.resource.shared==1 && !r.resource.access && !r.texture.Magic &&
              r.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY);
    }

    // (a) M15.14 increment 2: the scan-out primary's description on the wire. The LB7A blob stays the
    // composed one and the resource record becomes the 64-byte v3 texture record the compositor's opener
    // takes, written into the widened E26rResource.
    {
        const unsigned width=1920,height=1200,pitch=scanout_row_pitch(width);
        const uint64_t size=uint64_t(pitch)*height;
        AllocationRequest direct;
        static_assert(scanout_row_pitch(1920)==7680);
        CHECK(direct.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                     BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(direct,width,height,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM);
        CHECK(direct.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY);
        CHECK(direct.info.VidPnSourceId==BC250_SCANOUT_VIDPN_SOURCE);
        CHECK(direct.info.pPrivateDriverData==&direct.surface && direct.info.PrivateDriverDataSize==32);
        CHECK(direct.surface.magic==kLb7aMagic && direct.surface.version==1 && direct.surface.width==width &&
              direct.surface.height==height && direct.surface.pitch==pitch &&
              direct.surface.format==AMDGPU_WDDM_D3DDDI_A8R8G8B8 && direct.surface.size==size);
        CHECK(direct.held==size && !direct.texture.Magic);
        // The negative control of the widening: the same record cut to the 16-byte v2 shape the shell
        // wrote before this increment. The kernel driver's parser refuses a v3 header on 16 bytes, and
        // both user-mode scannable answers refuse it, so the old write could never become a flip.
        CHECK(!WddmGdiRecordScannable(direct.args.pPrivateDriverData,16));
        int shared=0,cached=0;
        CHECK(!Bc250SurfaceResourcePolicy(direct.args.pPrivateDriverData,16,&shared,&cached));
        E26rResource v2=direct.resource;v2.version=2;
        CHECK(Bc250SurfaceResourcePolicy(&v2,16,&shared,&cached) && Bc250SurfaceResourceScanout(&v2,16));
        CHECK(!WddmGdiRecordScannable(&v2,16) && !WddmGdiRecordScannable(&v2,sizeof(v2)));
        // The composed primary and the present-cached primary keep their measured shapes: v1 in 12 bytes,
        // v2 in 16, with the texture fields of the widened struct zero and not on the wire.
        AllocationRequest composed;
        CHECK(composed.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner)==S_OK);
        CHECK(composed.args.pPrivateDriverData==&composed.resource && composed.args.PrivateDriverDataSize==12);
        CHECK(composed.resource.version==1 && !composed.resource.width && !composed.resource.format);
        CHECK(composed.info.VidPnSourceId==D3DDDI_ID_UNINITIALIZED);
        AllocationRequest cachedReq;
        CHECK(cachedReq.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,true,true)==S_OK);
        CHECK(cachedReq.args.pPrivateDriverData==&cachedReq.resource && cachedReq.args.PrivateDriverDataSize==16);
        CHECK(cachedReq.resource.version==2 && cachedReq.resource.access==kE26rCpuRead && !cachedReq.resource.width);
        CHECK(Bc250SurfaceResourcePolicy(cachedReq.args.pPrivateDriverData,16,&shared,&cached) && shared==1 && cached);
        // A reused request keeps nothing of the previous call: after a scan-out call, a composed call on
        // the same object sends v1 in 12 bytes and the texture fields are zero again.
        CHECK(direct.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner)==S_OK);
        CHECK(direct.args.PrivateDriverDataSize==12 && direct.resource.version==1 && !direct.resource.access &&
              !direct.resource.width && !direct.resource.bind_flags);
        // Multi-source and fail-closed VidPnSourceId contract:
        // - scanout=true with explicit secondary source 1 -> S_OK, VidPnSourceId == 1, 64-byte E26R v3.
        // - scanout=true omitting vidpnSourceId (default D3DDDI_ID_UNINITIALIZED) -> E_INVALIDARG, zero side effects.
        // - scanout=false passing an explicit source id (0 or 1) -> E_INVALIDARG.
        {
            AllocationRequest s1;
            CHECK(s1.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                     1u)==S_OK);
            check_scanout_record(s1,width,height,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM);
            CHECK(s1.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY && s1.info.VidPnSourceId==1u);
            AllocationRequest bad;
            CHECK(bad.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true)==E_INVALIDARG);
            CHECK(!bad.args.pAllocationInfo && !bad.held);
            CHECK(bad.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                      D3DDDI_ID_UNINITIALIZED)==E_INVALIDARG);
            CHECK(!bad.args.pAllocationInfo && !bad.held);
            CHECK(bad.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,false,false,false,
                                      0u)==E_INVALIDARG);
            CHECK(bad.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,false,false,false,
                                      1u)==E_INVALIDARG);
            CHECK(bad.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,false,false,false,false,
                                      1u)==E_INVALIDARG);
        }
    }
    // (b) The pitch pin. The kernel driver's flip clause admits any whole number of 4-byte pixels that
    // holds the row, but only one pitch is derived by every component on the path, so only that one is
    // asked for; a composed primary keeps the engine's own pitch.
    {
        const unsigned width=1920,height=1200;
        AllocationRequest p;
        for(unsigned pitch:{7936u,8192u,15360u}) {
            const uint64_t size=uint64_t(pitch)*height;
            CHECK(p.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                    BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
            CHECK(p.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner)==S_OK);
        }
        CHECK(p.prepare_surface(width,height,7696,D3DDDIFMT_A8R8G8B8,7696ull*height+2816,owner,false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        // 1900 is not a multiple of 64 pixels: the pin is the rounded pitch, not width*4.
        static_assert(scanout_row_pitch(1900)==7680 && 1900u*4u==7600u);
        CHECK(p.prepare_surface(1900,height,7600,D3DDDIFMT_A8R8G8B8,7600ull*height,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        CHECK(p.prepare_surface(1900,height,7680,D3DDDIFMT_A8R8G8B8,7680ull*height,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(p,1900,height,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM);
        // Any other source geometry gets its own record and its own pin: nothing here knows 1920x1200.
        CHECK(p.prepare_surface(1280,720,5120,D3DDDIFMT_A8R8G8B8,5120ull*720,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(p,1280,720,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM);
        CHECK(p.prepare_surface(3840,2160,15360,D3DDDIFMT_A8R8G8B8,15360ull*2160,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(p,3840,2160,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM);
    }
    // (c) The rows a scan-out primary may have. X8 is a SCANOUT_PRIMARY row with no DXGI name, so no v3
    // record can describe it and the compositor could never open it: refused here rather than placed in
    // VRAM for a flip that could not be admitted. The composed-only rows are refused as before.
    {
        const unsigned width=1920,height=1200,pitch=7680;const uint64_t size=uint64_t(pitch)*height;
        AllocationRequest c;
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_NOTIMPL);
        // M15.14 (0.7.216.20): RGBA8 and RGB10A2 are SCANOUT_PRIMARY rows, so the record names their own
        // DXGI format and the blob their own D3DDDIFORMAT. Whether the kernel driver's caps admit them is
        // scanout_decide's question (d), not this function's.
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A8B8G8R8,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(c,width,height,AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM);
        CHECK(c.surface.format==AMDGPU_WDDM_D3DDDI_A8B8G8R8 && c.surface.pitch==pitch);
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A2B10G10R10,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        check_scanout_record(c,width,height,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM);
        CHECK(c.surface.format==AMDGPU_WDDM_D3DDDI_A2B10G10R10);
        // The pin follows the row's bytes per pixel and not a constant: an RGBA8 pitch that is not the
        // pinned one is refused like a BGRA8 one.
        CHECK(c.prepare_surface(width,height,7936,D3DDDIFMT_A8B8G8R8,7936ull*height,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        // FP16 stays COMPOSED only: refused at its own 8-byte pin as well as at the 4-byte one.
        static_assert(scanout_row_pitch(1920,8)==15360);
        CHECK(c.prepare_surface(width,height,15360,D3DDDIFMT_A16B16G16R16F,15360ull*height,owner,false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_NOTIMPL);
        CHECK(c.prepare_surface(width,height,15360,D3DDDIFMT_A16B16G16R16F,15360ull*height,owner)==S_OK);
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A8,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_NOTIMPL);
        // Scan-out contradicts the other two intents and is refused rather than silently reduced.
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,true,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,false,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        // And the geometry rules of the composed path still hold for it.
        CHECK(c.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,4096,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        CHECK(c.prepare_surface(0,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        CHECK(c.prepare_surface(width,0,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
    }
    // (c2) BD-133: the Present copy's destination for a D3D9 X8R8G8B8 back buffer (DXGI 88, lab arms B and C of
    // 2026-10-12). X8R8G8B8 has no COMPOSED row, so the composed rule still refuses it for every caller that does
    // not say "driver surface"; a surface of the driver's own may have it, because the kernel driver's own type-0
    // admission takes it through the SCANOUT_PRIMARY row - in both forms, the 12-byte v1 record with and without
    // PRIMARY. Since lab arm B of 2026-10-12 18:35Z the Present copy itself asks for the A8R8G8B8 tag of those
    // bytes instead (present-copy.h, present_copy_alpha_tag); this rule of prepare_surface is kept as it is.
    {
        const unsigned width=1280,height=720,pitch=5120;const uint64_t size=uint64_t(pitch)*height;
        // The rule the shell widens to is the kernel driver's: a type-0 LB7A blob of X8R8G8B8 is 4 bytes a pixel
        // there, through the SCANOUT_PRIMARY clause of the composed stage.
        CHECK(WddmSurfaceFormatBpp(AMDGPU_WDDM_D3DDDI_X8R8G8B8,BC250_SURFACE_COMPOSED)==4);
        CHECK(!amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_d3dddi(AMDGPU_WDDM_D3DDDI_X8R8G8B8),
                                         AMDGPU_WDDM_SURFACE_COMPOSED));
        AllocationRequest own;
        // Unchanged for every other caller, with or without a runtime resource and in either form.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,owner)==E_NOTIMPL);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size)==E_NOTIMPL);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,false)==E_NOTIMPL);
        // The primary form: LB7A X8R8G8B8 at the engine's pitch, v1 in 12 bytes with Shared 1, PRIMARY, no video
        // present source, no runtime resource.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,true,false,true)==S_OK);
        CHECK(own.surface.magic==kLb7aMagic && own.surface.version==1 && own.surface.width==width &&
              own.surface.height==height && own.surface.pitch==pitch &&
              own.surface.format==AMDGPU_WDDM_D3DDDI_X8R8G8B8 && own.surface.size==size);
        CHECK(own.args.pPrivateDriverData==&own.resource && own.args.PrivateDriverDataSize==12 &&
              own.resource.version==1 && own.resource.shared==1 && !own.resource.access && !own.texture.Magic);
        CHECK(own.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY &&
              own.info.VidPnSourceId==D3DDDI_ID_UNINITIALIZED);
        CHECK(!own.args.hResource && own.held==size);
        int shared=0,cached=0;
        CHECK(Bc250SurfaceResourcePolicy(own.args.pPrivateDriverData,own.args.PrivateDriverDataSize,&shared,&cached));
        CHECK(shared==1 && !cached);
        // The shared form: what the runtime sees of the BGRA8 shared form (no PRIMARY, video present source 0),
        // under the v1 record, which the kernel driver places exactly as the shared surface's v3 record.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,false,false,true)==S_OK);
        CHECK(own.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE && !own.info.VidPnSourceId);
        CHECK(own.args.PrivateDriverDataSize==12 && own.resource.version==1 && own.resource.shared==1 &&
              own.surface.format==AMDGPU_WDDM_D3DDDI_X8R8G8B8 && !own.args.hResource);
        shared=0;cached=1;
        CHECK(Bc250SurfaceResourcePolicy(own.args.pPrivateDriverData,own.args.PrivateDriverDataSize,&shared,&cached));
        AllocationRequest wire;
        CHECK(wire.prepare_shared_surface(width,height,pitch,DXGI_FORMAT_B8G8R8A8_UNORM,size,0)==S_OK);
        CHECK(wire.info.Flags==own.info.Flags && wire.info.VidPnSourceId==own.info.VidPnSourceId);
        int wire_shared=0,wire_cached=1;
        CHECK(Bc250SurfaceResourcePolicy(wire.args.pPrivateDriverData,wire.args.PrivateDriverDataSize,&wire_shared,
                                         &wire_cached));
        CHECK(wire_shared==shared && wire_cached==cached && shared==1 && !cached);
        // BD-210: the private GPU-copy form explicitly opts out; no other surface changes by inference.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,false,false,true,true)==S_OK);
        CHECK(own.args.PrivateDriverDataSize==sizeof(BC250_SURFACE_GPU_ONLY_RECORD) &&
              Bc250SurfaceResourceNoCpuAccess(own.args.pPrivateDriverData,own.args.PrivateDriverDataSize));
        BC250_GDI_ALLOCATION_POLICY gpu_only{};
        CHECK(WddmGdiRecordPolicy(own.args.pPrivateDriverData,own.args.PrivateDriverDataSize,&gpu_only) &&
              !gpu_only.CpuVisible && !gpu_only.Cached && gpu_only.Aperture && !gpu_only.AccessedPhysically);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,true,false,true,true)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,nullptr,false,false,false,false,true)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,false,false,true,true)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,nullptr,true,false,false,true,true)==E_INVALIDARG);
        // A surface of the driver's own is never scanned out and names no runtime resource.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,nullptr,false,true,true,true,false,
                                  BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8R8G8B8,size,owner,false,true,false,true)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,owner,false,false,false,true)==E_INVALIDARG);
        // The geometry rules hold for it as for every row: a pitch that is not 16-byte aligned, or short of the row.
        CHECK(own.prepare_surface(width,height,5116,D3DDDIFMT_X8R8G8B8,size,nullptr,false,true,false,true)==E_INVALIDARG);
        CHECK(own.prepare_surface(width,height,5104,D3DDDIFMT_X8R8G8B8,size,nullptr,false,true,false,true)==E_INVALIDARG);
        // The widening is the X8 row and nothing else: a format with no row of the table stays refused.
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_R5G6B5,size,nullptr,false,true,false,true)==E_NOTIMPL);
        CHECK(own.prepare_surface(width,height,pitch,D3DDDIFMT_X8B8G8R8,size,nullptr,false,true,false,true)==E_NOTIMPL);
        // A composed row's request is the same request whether or not it says driver surface.
        AllocationRequest said,unsaid;
        CHECK(said.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,nullptr,false,true,false,true)==S_OK);
        CHECK(unsaid.prepare_surface(width,height,pitch,D3DDDIFMT_A8R8G8B8,size,nullptr,false,true,false,false)==S_OK);
        CHECK(!std::memcmp(&said.surface,&unsaid.surface,sizeof(said.surface)) &&
              !std::memcmp(&said.resource,&unsaid.resource,sizeof(said.resource)) &&
              said.info.Flags==unsaid.info.Flags && said.info.VidPnSourceId==unsaid.info.VidPnSourceId &&
              said.args.PrivateDriverDataSize==unsaid.args.PrivateDriverDataSize && said.held==unsaid.held);
    }
    // (d) The stand-down decision, one case per clause. Every refusal leaves the composed primary, so the
    // test asserts the reason and not a failure. Increment 3: no list is the default, which is on, and the
    // geometry is the trailer's source mode at the moment of the decision, whatever a list names.
    {
        const bc250_scanout_caps on=caps_on(),off{},planes=caps_on(1920,1200,BC250_SCANOUT_CAPS_PLANE_FORMATS),
            deep=caps_on(1920,1200,BC250_SCANOUT_CAPS_PLANE_FORMATS|BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT),
            deep_only=caps_on(1920,1200,BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT);
        bc250_scanout_caps planes_only=planes;planes_only.flags=BC250_SCANOUT_CAPS_PLANE_FORMATS;
        // BD-223: the trailer of a kernel driver that answers the multiplane-overlay DDIs, and the MPO flag
        // alone, which is no trailer.
        const bc250_scanout_caps mpo=caps_on(1920,1200,BC250_SCANOUT_CAPS_MPO);
        bc250_scanout_caps mpo_only=mpo;mpo_only.flags=BC250_SCANOUT_CAPS_MPO;
        const unsigned bgra=AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM,pitch=7680;
        const char* none="";
        struct Case { const char* list;bc250_scanout_caps caps;unsigned long force;bool desktop;
                      unsigned dxgi,w,h,pitch;ScanoutStandDown reason;ScanoutSwitch state; };
        const Case cases[]={
            {none,on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {"none",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {"raytracing-tier",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            // The increment-2 spellings are an explicit on, and the geometry they name is not compared.
            {"scanout-flip",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Named},
            {"scanout-flip-1920x1200",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Named},
            {"scanout-flip-1920x1200",caps_on(1920,1080),0,true,bgra,1920,1080,pitch,ScanoutStandDown::Admitted,
             ScanoutSwitch::Named},
            // A token that only looks like the mode is no switch, so the default answers.
            {"scanout-flip-1920",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            // The off switch, alone or with the explicit on: the off switch wins, in either order.
            {"scanout-flip-off",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::ModeOff,ScanoutSwitch::Off},
            {"scanout-flip,scanout-flip-off",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::ModeOff,ScanoutSwitch::Off},
            {"scanout-flip-off,scanout-flip-1920x1200",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::ModeOff,
             ScanoutSwitch::Off},
            {"present-cached",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::OtherIntent,ScanoutSwitch::Default},
            {"scanout-flip,present-noprimary",on,0,true,bgra,1920,1200,pitch,ScanoutStandDown::OtherIntent,
             ScanoutSwitch::Named},
            {none,on,1,true,bgra,1920,1200,pitch,ScanoutStandDown::ForceCpu,ScanoutSwitch::Default},
            {none,on,7,true,bgra,1920,1200,pitch,ScanoutStandDown::ForceCpu,ScanoutSwitch::Default},
            // The compositor's record does not say GPU (a CPU route, the fallback, or no record): the chain the
            // trailer admits stands down, under the default and under the explicit on alike. The kill switch is
            // asked first, and the operator's off switch before both.
            {none,on,0,false,bgra,1920,1200,pitch,ScanoutStandDown::DesktopRoute,ScanoutSwitch::Default},
            {"scanout-flip",on,0,false,bgra,1920,1200,pitch,ScanoutStandDown::DesktopRoute,ScanoutSwitch::Named},
            {none,on,1,false,bgra,1920,1200,pitch,ScanoutStandDown::ForceCpu,ScanoutSwitch::Default},
            {"scanout-flip-off",on,0,false,bgra,1920,1200,pitch,ScanoutStandDown::ModeOff,ScanoutSwitch::Off},
            {none,off,0,false,bgra,1920,1200,pitch,ScanoutStandDown::DesktopRoute,ScanoutSwitch::Default},
            {none,off,0,true,bgra,1920,1200,pitch,ScanoutStandDown::CapsClosed,ScanoutSwitch::Default},
            // The source mode, not the native one: 478's exclusive 1080 chain on a committed 1080 mode admits,
            // and the same chain on a 1200 mode (the mode change has not reached the kernel driver) stands down.
            {none,caps_on(1920,1080),0,true,bgra,1920,1080,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,on,0,true,bgra,1920,1080,pitch,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,caps_on(1920,1080),0,true,bgra,1920,1200,pitch,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,caps_on(1280,720),0,true,bgra,1280,720,5120,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,caps_on(1280,720),0,true,bgra,1920,1200,pitch,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,on,0,true,bgra,1200,1920,pitch,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,on,0,true,bgra,0,1200,pitch,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            // The increment-2 token names 1920x1200 but the source mode is 1280x720: the trailer decides.
            {"scanout-flip-1920x1200",caps_on(1280,720),0,true,bgra,1920,1200,pitch,ScanoutStandDown::SourceGeometry,
             ScanoutSwitch::Named},
            {none,on,0,true,AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT,1920,1200,pitch,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,on,0,true,0,1920,1200,pitch,ScanoutStandDown::Format,ScanoutSwitch::Default},
            {none,on,0,true,bgra,1920,1200,0,ScanoutStandDown::Pitch,ScanoutSwitch::Default},
            {none,on,0,true,bgra,1920,1200,7600,ScanoutStandDown::Pitch,ScanoutSwitch::Default},
            {none,on,0,true,bgra,1920,1200,7936,ScanoutStandDown::Pitch,ScanoutSwitch::Default},
            // RGBA8 and RGB10A2 are SCANOUT_PRIMARY rows, and they need the trailer's PLANE_FORMATS flag:
            // a kernel driver that does not program the plane's pixel format would refuse their flip only
            // after SharedPrimaryTransition. FP16 is refused with the flag too (it has no plane encoding).
            // RGB10A2 also needs SOURCE_MODE_10BIT (BD-224): under the 8-bit desktop mode dxgkrnl never
            // flips a 10-bit primary, and the admitted chain blanked the output twice a second.
            {none,on,0,true,AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM,1920,1200,pitch,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,on,0,true,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM,1920,1200,pitch,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,planes,0,true,AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM,1920,1200,pitch,ScanoutStandDown::Admitted,
             ScanoutSwitch::Default},
            {none,planes,0,true,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM,1920,1200,pitch,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,deep,0,true,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM,1920,1200,pitch,ScanoutStandDown::Admitted,
             ScanoutSwitch::Default},
            {none,deep_only,0,true,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM,1920,1200,pitch,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,planes,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,planes,0,true,AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT,1920,1200,15360,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,planes,0,true,AMDGPU_WDDM_DXGI_A8_UNORM,1920,1200,2048,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,planes,0,true,AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM,1920,1200,7936,ScanoutStandDown::Pitch,
             ScanoutSwitch::Default},
            {none,deep,0,true,AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM,1920,1200,15360,ScanoutStandDown::Pitch,
             ScanoutSwitch::Default},
            // The flag alone is not DIRECT_FLIP: without it the trailer is closed.
            {none,planes_only,0,true,AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM,1920,1200,pitch,
             ScanoutStandDown::CapsClosed,ScanoutSwitch::Default},
            // BD-223: with the MPO flag a chain that is not the mode is a scan-out primary for the plane, from
            // 64 pixels up to a stretch of 16 and down to the S2 shrink limits in each direction
            // (bc250_scanout_mpo_geometry): 1920x1201 is a small downscale and is admitted; more than
            // BC250_MPO_MAX_SHRINK_MILLI / 1000 times down, or wider than both the mode and
            // BC250_MPO_MAX_SHRINK_WIDTH, is refused.
            // The 1920x1080 chain on the 1920x1200 mode is the case of the defect. The 1280x720 chain is
            // admitted here although the kernel driver's present stage refuses its pitch at the plane check:
            // that refusal composes the frame and goes away with that stage, so the shell does not copy it.
            {none,mpo,0,true,bgra,1920,1080,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,1280,720,5120,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,120,75,512,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,1920,1200,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,119,75,512,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,63,1200,256,ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,1920,1201,pitch,ScanoutStandDown::Admitted,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,1920,1200*BC250_MPO_MAX_SHRINK_MILLI/1000+1,pitch,
             ScanoutStandDown::SourceGeometry,ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,BC250_MPO_MAX_SHRINK_WIDTH+1,1200,
             bc250_scanout_primary_pitch(BC250_MPO_MAX_SHRINK_WIDTH+1,4),ScanoutStandDown::SourceGeometry,
             ScanoutSwitch::Default},
            {none,mpo,0,true,bgra,1280,720,5376,ScanoutStandDown::Pitch,ScanoutSwitch::Default},
            {none,mpo,0,true,AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT,1280,720,10240,ScanoutStandDown::Format,
             ScanoutSwitch::Default},
            {none,mpo,1,true,bgra,1920,1080,pitch,ScanoutStandDown::ForceCpu,ScanoutSwitch::Default},
            {none,mpo,0,false,bgra,1920,1080,pitch,ScanoutStandDown::DesktopRoute,ScanoutSwitch::Default},
            {"scanout-flip-off",mpo,0,true,bgra,1920,1080,pitch,ScanoutStandDown::ModeOff,ScanoutSwitch::Off},
            {none,mpo_only,0,true,bgra,1920,1080,pitch,ScanoutStandDown::CapsClosed,ScanoutSwitch::Default},
        };
        for(const auto& c:cases) {
            const ScanoutDecision d=scanout_decide(scanout_request(c.list),c.caps,c.force,c.desktop,c.dxgi,c.w,c.h,c.pitch);
            if(d.reason!=c.reason || d.switch_state!=c.state)
                std::printf("case '%s' %ux%u format %u pitch %u caps %08x: got %s/%s, expected %s/%s\n",c.list,c.w,c.h,
                            c.dxgi,c.pitch,c.caps.flags,scanout_stand_down_text(d.reason),
                            scanout_switch_text(d.switch_state),scanout_stand_down_text(c.reason),
                            scanout_switch_text(c.state));
            CHECK(d.reason==c.reason);
            CHECK(d.switch_state==c.state);
            CHECK(d.admitted==(c.reason==ScanoutStandDown::Admitted));
            CHECK(std::strcmp(scanout_stand_down_text(d.reason),"unknown")!=0);
        }
        for(unsigned reason=0;reason<unsigned(ScanoutStandDown::Count);++reason)
            CHECK(std::strcmp(scanout_stand_down_text(ScanoutStandDown(reason)),"unknown")!=0);
        CHECK(!std::strcmp(scanout_stand_down_text(ScanoutStandDown::SourceGeometry),"source-geometry"));
        for(unsigned state=0;state<=unsigned(ScanoutSwitch::Off);++state)
            CHECK(std::strcmp(scanout_switch_text(ScanoutSwitch(state)),"unknown")!=0);
        CHECK(kScanoutDefaultOn);
        // A trailer with the right header and the flag clear reads exactly as no trailer at all, which is
        // what a start with the operator's switch off and an older kernel driver must have in common. A
        // trailer with the flag but a wrong header is no trailer either (the decoder zeroes it; the rule
        // checks again, so a caller that skips the decoder cannot open the path).
        bc250_scanout_caps flagless=on;flagless.flags=0;
        CHECK(scanout_decide(scanout_request(none),flagless,0,true,bgra,1920,1200,pitch).reason==ScanoutStandDown::CapsClosed);
        bc250_scanout_caps unsigned_caps=on;unsigned_caps.magic=0;
        CHECK(scanout_decide(scanout_request(none),unsigned_caps,0,true,bgra,1920,1200,pitch).reason==ScanoutStandDown::CapsClosed);
        bc250_scanout_caps newer=on;newer.version=BC250_SCANOUT_CAPS_VERSION+1;
        CHECK(scanout_decide(scanout_request(none),newer,0,true,bgra,1920,1200,pitch).reason==ScanoutStandDown::CapsClosed);
        CHECK(bc250_scanout_primary_rule(nullptr,0,1,bgra,1920,1200,pitch,1)==BC250_SCANOUT_PRIMARY_CAPS_CLOSED);
        // A null list is the same as an empty one: the default.
        CHECK(scanout_decide(scanout_request(nullptr),on,0,true,bgra,1920,1200,pitch).reason==ScanoutStandDown::Admitted);
        // C71, session 480: the chain made before the mode commit. W3's exclusive 1080 chain on a trailer that
        // still says 1200, and its 1200 chain on the way back on a trailer that still says 1080, admit when the
        // kernel driver's mode list offers their geometry, and stay composed when it does not.
        const bc250_scanout_caps on1080=caps_on(1920,1080);
        CHECK(scanout_decide(scanout_request(none),on,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::Admitted);
        CHECK(scanout_decide(scanout_request(none),on1080,0,true,bgra,1920,1200,pitch,true).reason==ScanoutStandDown::Admitted);
        CHECK(scanout_decide(scanout_request(none),on,0,true,bgra,1920,1080,pitch,false).reason==ScanoutStandDown::SourceGeometry);
        CHECK(scanout_decide(scanout_request(none),on1080,0,true,bgra,1920,1200,pitch).reason==ScanoutStandDown::SourceGeometry);
        CHECK(scanout_decide(scanout_request(none),caps_on(1280,720),0,true,bgra,1920,1080,pitch,true).admitted);
        // An offered mode turns the geometry clause only. Every other clause still answers first or after it.
        CHECK(scanout_decide(scanout_request("scanout-flip-off"),on,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::ModeOff);
        CHECK(scanout_decide(scanout_request("present-cached"),on,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::OtherIntent);
        CHECK(scanout_decide(scanout_request(none),on,1,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::ForceCpu);
        CHECK(scanout_decide(scanout_request(none),on,0,false,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::DesktopRoute);
        CHECK(scanout_decide(scanout_request(none),off,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::CapsClosed);
        CHECK(scanout_decide(scanout_request(none),flagless,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::CapsClosed);
        // Multi-source and live active_sources topology checks (P019.6 Pre 6c):
        // - Legacy v1 trailer (bits 9..16 == 0) decodes to source_count == 1u, single_active_source == 0u.
        // - SourceCount = 4, active_sources = 1 (single_active_source = 0 or 1) admits scanout.
        // - active_sources = 0 or >= 2 (MULTI_SOURCE set) or corrupt single_active_source >= source_count stands down to CapsClosed.
        const bc250_scanout_caps multi=caps_on(1920,1200,bc250_scanout_pack_source_topology(4u,2u,0u));
        const bc250_scanout_caps zeroActive=caps_on(1920,1200,bc250_scanout_pack_source_topology(4u,0u,0u));
        const bc250_scanout_caps src4Act0=caps_on(1920,1200,bc250_scanout_pack_source_topology(4u,1u,0u));
        const bc250_scanout_caps src4Act1=caps_on(1920,1200,bc250_scanout_pack_source_topology(4u,1u,1u));
        bc250_scanout_caps corruptSrc=caps_on(1920,1200,
            (4u<<BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT)|(4u<<BC250_SCANOUT_CAPS_SINGLE_ACTIVE_SOURCE_SHIFT));
        CHECK(bc250_scanout_single_source(&on)==1 && bc250_scanout_source_count(&on)==1u &&
              bc250_scanout_single_active_source(&on)==0u);
        CHECK(bc250_scanout_single_source(&src4Act0)==1 && bc250_scanout_source_count(&src4Act0)==4u &&
              bc250_scanout_single_active_source(&src4Act0)==0u);
        CHECK(bc250_scanout_single_source(&src4Act1)==1 && bc250_scanout_source_count(&src4Act1)==4u &&
              bc250_scanout_single_active_source(&src4Act1)==1u);
        CHECK(bc250_scanout_single_source(&multi)==0 && bc250_scanout_source_count(&multi)==4u);
        CHECK(bc250_scanout_single_source(&zeroActive)==0 && bc250_scanout_source_count(&zeroActive)==4u);
        CHECK(bc250_scanout_single_source(&corruptSrc)==0 && bc250_scanout_single_source(&flagless)==0 &&
              bc250_scanout_single_source(nullptr)==0);
        CHECK(scanout_decide(scanout_request(none),src4Act0,0,true,bgra,1920,1200,pitch,false).admitted);
        CHECK(scanout_decide(scanout_request(none),src4Act1,0,true,bgra,1920,1200,pitch,false).admitted);
        CHECK(scanout_decide(scanout_request(none),zeroActive,0,true,bgra,1920,1200,pitch,false).reason==ScanoutStandDown::CapsClosed);
        CHECK(scanout_decide(scanout_request(none),corruptSrc,0,true,bgra,1920,1200,pitch,false).reason==ScanoutStandDown::CapsClosed);
        CHECK(scanout_decide(scanout_request(none),multi,0,true,bgra,1920,1200,pitch,false).reason==ScanoutStandDown::CapsClosed);
        CHECK(!scanout_decide(scanout_request(none),multi,0,true,bgra,1920,1200,pitch,false).admitted);
        CHECK(scanout_decide(scanout_request(none),multi,0,true,bgra,1920,1080,pitch,true).reason==ScanoutStandDown::CapsClosed);
        CHECK(scanout_decide(scanout_request(none),multi,1,true,bgra,1920,1200,pitch,false).reason==ScanoutStandDown::ForceCpu);
        CHECK(scanout_decide(scanout_request(none),multi,0,false,bgra,1920,1200,pitch,false).reason==ScanoutStandDown::DesktopRoute);
        CHECK(scanout_decide(scanout_request("scanout-flip-off"),multi,0,true,bgra,1920,1200,pitch,false).reason==
              ScanoutStandDown::ModeOff);
        CHECK(scanout_decide(scanout_request(none),on,0,true,AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT,1920,1080,15360,true).reason==
              ScanoutStandDown::Format);
        CHECK(scanout_decide(scanout_request(none),on,0,true,bgra,1920,1080,7936,true).reason==ScanoutStandDown::Pitch);
        CHECK(scanout_decide(scanout_request(none),on,0,true,bgra,0,1080,pitch,true).reason==ScanoutStandDown::SourceGeometry);
        CHECK(scanout_decide(scanout_request(none),on,0,true,bgra,1920,0,pitch,true).reason==ScanoutStandDown::SourceGeometry);
        CHECK(bc250_scanout_primary_rule(&on,0,1,bgra,1920,1080,pitch,1)==BC250_SCANOUT_PRIMARY_ADMITTED);
        CHECK(bc250_scanout_primary_rule(&on,0,1,bgra,1920,1080,pitch,0)==BC250_SCANOUT_PRIMARY_SOURCE_GEOMETRY);
        CHECK(bc250_scanout_primary_rule(&on,0,1,bgra,1920,0,pitch,1)==BC250_SCANOUT_PRIMARY_SOURCE_GEOMETRY);
        // The contract's pitch is the shell's pitch for every 4-byte width, so the rule that the D3D11 shell
        // shares cannot pin a different row than the one prepare_surface pins here.
        for(unsigned width=1;width<=4096;++width)
            CHECK(bc250_scanout_primary_pitch(width,4)==scanout_row_pitch(width));
        CHECK(!bc250_scanout_primary_pitch(0,4) && !bc250_scanout_primary_pitch(1920,0));
        CHECK(!bc250_scanout_primary_pitch(0xffffffffu,4));
        for(unsigned reason=BC250_SCANOUT_PRIMARY_ADMITTED;reason<=BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE;++reason)
            CHECK(std::strcmp(bc250_scanout_primary_text(reason),"unknown")!=0);
        CHECK(!std::strcmp(bc250_scanout_primary_text(99),"unknown"));
        // Every admitted decision describes a surface prepare_surface then accepts: the two are one rule.
        AllocationRequest d;
        CHECK(d.prepare_surface(1920,1200,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1200,owner,false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        CHECK(d.prepare_surface(1920,1080,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1080,owner,false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
        // Multi-source range bounds: SourceId < sourceCount admitted (including source 1 on 4-source adapter);
        // SourceId >= sourceCount or >= BC250_SCANOUT_CAPS_MAX_SOURCES refused with E_INVALIDARG.
        CHECK(d.prepare_surface(1920,1200,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1200,owner,false,true,true,false,
                                false,1u,4u)==S_OK && d.info.VidPnSourceId==1u);
        CHECK(d.prepare_surface(1920,1200,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1200,owner,false,true,true,false,
                                false,4u,4u)==E_INVALIDARG);
        CHECK(d.prepare_surface(1920,1200,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1200,owner,false,true,true,false,
                                false,BC250_SCANOUT_CAPS_MAX_SOURCES)==E_INVALIDARG);
        CHECK(d.prepare_surface(1920,1200,pitch,D3DDDIFMT_A8R8G8B8,uint64_t(pitch)*1200,owner,false,true,true,false,
                                false,0u,0u)==E_INVALIDARG);
        for(const auto& c:cases) {
            if(c.reason!=ScanoutStandDown::Admitted)continue;
            const auto* row=amdgpu_wddm_surface_format_by_dxgi(c.dxgi);
            // The backing as engine-ddi sizes it (INTEGRATION.md): the pitch times the height rounded up to 4,
            // rounded up to 4 KiB. An overlay chain's height need not be a multiple of 4 (BD-223, 120x75).
            const uint64_t bytes=(uint64_t(c.pitch)*((c.h+3u)&~3u)+4095u)&~uint64_t(4095);
            CHECK(row && d.prepare_surface(c.w,c.h,c.pitch,D3DDDIFORMAT(row->d3dddi),bytes,owner,
                                           false,true,true,false,false,BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
            check_scanout_record(d,c.w,c.h,c.dxgi);
        }
    }
    // (e) The adapter trailer as query_contract decodes it: the header must be whole, and anything else
    // reads as no trailer, so a shell on an older kernel driver asks for nothing.
    {
        unsigned char data[BC250_SCANOUT_CAPS_TOTAL]{};
        CHECK(!decode_scanout_caps(data,sizeof(data)).flags);
        CHECK(!decode_scanout_caps(nullptr,sizeof(data)).flags);
        const bc250_scanout_caps good=caps_on();
        std::memcpy(data+BC250_SCANOUT_CAPS_OFFSET,&good,sizeof(good));
        CHECK(decode_scanout_caps(data,sizeof(data)).flags==BC250_SCANOUT_CAPS_DIRECT_FLIP);
        CHECK(decode_scanout_caps(data,sizeof(data)).post_width==1920);
        CHECK(decode_scanout_caps(data,sizeof(data)).post_height==1200);
        // A buffer one byte short of the trailer: the kernel driver writes nothing there, and a reader
        // that read it anyway would read another trailer's bytes.
        CHECK(!decode_scanout_caps(data,sizeof(data)-1).flags);
        for(unsigned field=0;field<4;++field) {
            bc250_scanout_caps bad=good;
            if(field==0)bad.magic=0;else if(field==1)bad.version=BC250_SCANOUT_CAPS_VERSION+1;
            else if(field==2)bad.size=sizeof(bad)-1;else bad.post_width=0;
            std::memcpy(data+BC250_SCANOUT_CAPS_OFFSET,&bad,sizeof(bad));
            CHECK(!decode_scanout_caps(data,sizeof(data)).flags);
        }
        bc250_scanout_caps noheight=good;noheight.post_height=0;
        std::memcpy(data+BC250_SCANOUT_CAPS_OFFSET,&noheight,sizeof(noheight));
        CHECK(!decode_scanout_caps(data,sizeof(data)).flags);
    }
    // (f) The kill switch is read the way the router reads it. The value on this machine is whatever it
    // is; what the test holds is that the read is cached and never throws.
    {
        const unsigned long once=scanout_force_cpu_state().value;
        CHECK(once==scanout_force_cpu_state().value && once==scanout_force_cpu_state().value);
        // BD-223: pure parsing of DwmForceCpu status and AppContainer fallback via BC250_SCANOUT_CAPS_DESKTOP_GPU.
        CHECK(scanout_force_cpu_setting(ERROR_FILE_NOT_FOUND,0,0,0).value==0 &&
              !scanout_force_cpu_setting(ERROR_FILE_NOT_FOUND,0,0,0).denied);
        CHECK(scanout_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,0).value==0 &&
              !scanout_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,0).denied);
        CHECK(scanout_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,2).value==2 &&
              !scanout_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,2).denied);
        CHECK(scanout_force_cpu_setting(ERROR_SUCCESS,REG_SZ,4,0).value==1 &&
              !scanout_force_cpu_setting(ERROR_SUCCESS,REG_SZ,4,0).denied);
        CHECK(scanout_force_cpu_setting(ERROR_ACCESS_DENIED,0,0,0).value==1 &&
              scanout_force_cpu_setting(ERROR_ACCESS_DENIED,0,0,0).denied);
        const bc250_scanout_caps oldKmd=caps_on();
        bc250_scanout_caps desktopGpu=oldKmd;
        desktopGpu.flags|=BC250_SCANOUT_CAPS_DESKTOP_GPU;
        bc250_desktop_route rec{};
        rec.route=BC250_DESKTOP_ROUTE_GPU;
        CHECK(scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_OK,&rec,oldKmd));
        rec.route=BC250_DESKTOP_ROUTE_FALLBACK;
        CHECK(!scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_OK,&rec,desktopGpu));
        CHECK(scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_ABSENT,&rec,desktopGpu));
        CHECK(scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_DENIED,&rec,desktopGpu));
        CHECK(!scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_ABSENT,&rec,oldKmd));
        CHECK(!scanout_desktop_gpu(BC250_DESKTOP_ROUTE_READ_DENIED,&rec,oldKmd));
        // AppContainer: access-denied DwmForceCpu + DESKTOP_GPU -> Admitted; explicit DwmForceCpu or old KMD -> ForceCpu.
        CHECK(scanout_decide(scanout_request(""),desktopGpu,1,true,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM,1920,1200,7680,false,true).reason==
              ScanoutStandDown::Admitted);
        CHECK(scanout_decide(scanout_request(""),desktopGpu,1,true,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM,1920,1200,7680,false,false).reason==
              ScanoutStandDown::ForceCpu);
        CHECK(scanout_decide(scanout_request(""),oldKmd,1,true,AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM,1920,1200,7680,false,true).reason==
              ScanoutStandDown::ForceCpu);
    }
    // (g) The compositor's desktop-route record (driver/contract/bc250_desktop_route.h), through the one writer
    // the router uses and the one reader both shells use, under a name of this test's own. The owner a reader
    // trusts is a parameter: this process's default owner here, the compositor's account in the shells.
    {
        HANDLE token=nullptr;DWORD bytes=0;
        CHECK(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)!=0);
        GetTokenInformation(token,TokenOwner,nullptr,0,&bytes);
        std::vector<unsigned char> info(bytes?bytes:1);
        CHECK(bytes && GetTokenInformation(token,TokenOwner,info.data(),bytes,&bytes));
        CloseHandle(token);
        const PSID self=reinterpret_cast<TOKEN_OWNER*>(info.data())->Owner;
        wchar_t name[96];
        swprintf(name,96,L"Local\\bc250-desktop-route-test-%lu",GetCurrentProcessId());
        bc250_desktop_route record{};
        CHECK(bc250_desktop_route_read(name,self,&record)==BC250_DESKTOP_ROUTE_READ_ABSENT && !record.magic);
        DWORD error=0;
        bc250_desktop_route* view=bc250_desktop_route_create(name,&error);
        CHECK(view!=nullptr && !error);
        if(view){
            // Made, no decision yet: a whole header and route NONE, which is not GPU.
            unsigned status=bc250_desktop_route_read(name,self,&record);
            CHECK(status==BC250_DESKTOP_ROUTE_READ_OK && record.route==BC250_DESKTOP_ROUTE_NONE && !bc250_desktop_route_gpu(status,&record));
            CHECK(!std::strcmp(bc250_desktop_route_text(status,record.route),"none"));
            bc250_desktop_route_store(view,BC250_DESKTOP_ROUTE_GPU,4242,0);
            status=bc250_desktop_route_read(name,self,&record);
            CHECK(status==BC250_DESKTOP_ROUTE_READ_OK && bc250_desktop_route_gpu(status,&record) && record.pid==4242 &&
                  record.decisions==1 && record.size==BC250_DESKTOP_ROUTE_BYTES);
            CHECK(!std::strcmp(bc250_desktop_route_text(status,record.route),"gpu"));
            // Every CPU route reads as not GPU, with its own word for the trace.
            const struct { unsigned route;const char* word; } cpu[]={
                {BC250_DESKTOP_ROUTE_KILL_SWITCH,"cpu-kill-switch"},{BC250_DESKTOP_ROUTE_SWITCHES_OFF,"cpu-switches-off"},
                {BC250_DESKTOP_ROUTE_FALLBACK,"cpu-fallback"},{99,"unknown"}};
            for(const auto& c:cpu){
                bc250_desktop_route_store(view,c.route,4242,0x80004005u);
                status=bc250_desktop_route_read(name,self,&record);
                CHECK(status==BC250_DESKTOP_ROUTE_READ_OK && record.route==c.route && !bc250_desktop_route_gpu(status,&record));
                CHECK(!std::strcmp(bc250_desktop_route_text(status,record.route),c.word));
            }
            CHECK(record.decisions==5 && record.hosted_hr==0x80004005u);
            // The trust clause: the same record read with the compositor's account as the owner is refused, and
            // so it is for the session reader, whose record (if any) this test did not write.
            bc250_desktop_route_store(view,BC250_DESKTOP_ROUTE_GPU,4242,0);
            SE_SID dwm{};DWORD session=0;
            CHECK(ProcessIdToSessionId(GetCurrentProcessId(),&session) && bc250_desktop_route_compositor_sid(session,&dwm));
            status=bc250_desktop_route_read(name,&dwm.Sid,&record);
            CHECK(status==BC250_DESKTOP_ROUTE_READ_OWNER && !record.route && !bc250_desktop_route_gpu(status,&record));
            CHECK(!std::strcmp(bc250_desktop_route_text(status,record.route),"foreign-owner"));
            CHECK(bc250_desktop_route_read(name,nullptr,&record)==BC250_DESKTOP_ROUTE_READ_OWNER);
            // S-1-5-90-0-<session>: Window Manager\DWM-<session>.
            CHECK(*GetSidSubAuthorityCount(&dwm.Sid)==3 && *GetSidSubAuthority(&dwm.Sid,0)==90 &&
                  *GetSidSubAuthority(&dwm.Sid,1)==0 && *GetSidSubAuthority(&dwm.Sid,2)==session);
            // A header of another version, or torn, is no record: GPU in the route word does not count.
            view->version=BC250_DESKTOP_ROUTE_VERSION+1;
            status=bc250_desktop_route_read(name,self,&record);
            CHECK(status==BC250_DESKTOP_ROUTE_READ_SHAPE && !record.route && !bc250_desktop_route_gpu(status,&record));
            CHECK(!std::strcmp(bc250_desktop_route_text(status,record.route),"bad-record"));
            view->version=BC250_DESKTOP_ROUTE_VERSION;view->magic=0;
            CHECK(bc250_desktop_route_read(name,self,&record)==BC250_DESKTOP_ROUTE_READ_SHAPE);
            view->magic=BC250_DESKTOP_ROUTE_MAGIC;
            CHECK(bc250_desktop_route_gpu(bc250_desktop_route_read(name,self,&record),&record));
            // A status other than OK never reads as GPU, whatever the record holds.
            CHECK(!bc250_desktop_route_gpu(BC250_DESKTOP_ROUTE_READ_DENIED,&record));
            CHECK(!std::strcmp(bc250_desktop_route_text(BC250_DESKTOP_ROUTE_READ_DENIED,0),"denied"));
            CHECK(!std::strcmp(bc250_desktop_route_text(BC250_DESKTOP_ROUTE_READ_ABSENT,0),"absent"));
        }
        // The shells' production reader on this machine: whatever it finds, it never reads GPU from a record
        // that the compositor's account did not write, and it never fails open.
        bc250_desktop_route s{};
        const unsigned session_status=scanout_desktop_route_read(&s);
        CHECK(session_status<=BC250_DESKTOP_ROUTE_READ_SHAPE);
        if(session_status!=BC250_DESKTOP_ROUTE_READ_OK)CHECK(!s.magic && !s.route);
    }
    // (h) The kernel driver's mode list (C71), through D3DKMT doubles: the shape of the three calls, the
    // geometry match, and every failure reading as "not offered" or "failed", never as "offered".
    {
        const ScanoutModeKmt kmt{&fake_open,&fake_list,&fake_close};
        LUID luid{};luid.LowPart=0x1234;luid.HighPart=7;
        const auto reset=[](std::initializer_list<D3DKMT_DISPLAYMODE> modes){
            kmt_fake=FakeKmt{};kmt_fake.modes.assign(modes.begin(),modes.end());
        };
        // The lab's kind of list: the native mode and scaled ones, each in more than one format.
        reset({mode(1920,1200),mode(1920,1200,D3DDDIFMT_A8B8G8R8),mode(1920,1080),mode(1920,1080,D3DDDIFMT_A2B10G10R10),
               mode(1280,720)});
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Offered);
        CHECK(kmt_fake.opens==1 && kmt_fake.counts==1 && kmt_fake.reads==1 && kmt_fake.closes==1);
        CHECK(kmt_fake.luid.LowPart==0x1234 && kmt_fake.luid.HighPart==7 && kmt_fake.source==BC250_SCANOUT_VIDPN_SOURCE);
        // Secondary sources forward the caller's source_id verbatim.
        CHECK(scanout_mode_offered(luid,kmt,1u,1920,1080)==ScanoutModeList::Offered && kmt_fake.source==1u);
        CHECK(scanout_mode_offered(luid,kmt,2u,1920,1080)==ScanoutModeList::Offered && kmt_fake.source==2u);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1200)==ScanoutModeList::Offered);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1280,720)==ScanoutModeList::Offered);
        // Width and height both: a transposed or a one-sided match is no mode.
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1200,1920)==ScanoutModeList::NotOffered);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1000)==ScanoutModeList::NotOffered);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1600,900)==ScanoutModeList::NotOffered);
        CHECK(kmt_fake.opens==kmt_fake.closes);
        // An empty list offers nothing and reads nothing.
        reset({});
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::NotOffered &&
              !kmt_fake.reads && kmt_fake.closes==1);
        // A list that grew between the count and the read is counted once more.
        reset({mode(1920,1200),mode(1920,1080)});kmt_fake.grow=1;
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1280,720)==ScanoutModeList::Offered);
        CHECK(kmt_fake.counts==2 && kmt_fake.reads==2 && kmt_fake.closes==1);
        // ... but only once: a list that keeps growing is a failure, not a loop.
        reset({mode(1920,1200),mode(1920,1080)});kmt_fake.grow=5;
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed);
        CHECK(kmt_fake.counts==2 && kmt_fake.closes==1);
        // Failures: open, count, read and close, and a list above the cap.
        reset({mode(1920,1080)});kmt_fake.open_status=static_cast<NTSTATUS>(0xC000000DL);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              !kmt_fake.counts && !kmt_fake.closes);
        reset({mode(1920,1080)});kmt_fake.count_status=static_cast<NTSTATUS>(0xC0000001L);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              kmt_fake.closes==1);
        reset({mode(1920,1080)});kmt_fake.read_status=static_cast<NTSTATUS>(0xC0000001L);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              kmt_fake.closes==1);
        reset({mode(1920,1080)});kmt_fake.close_status=static_cast<NTSTATUS>(0xC0000008L);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              kmt_fake.closes==1);
        reset({});kmt_fake.modes.resize(kScanoutModeListMax+1,mode(1920,1080));
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              !kmt_fake.reads && kmt_fake.closes==1);
        // An informational open status with a handle: the handle is closed and nothing is read.
        reset({mode(1920,1080)});kmt_fake.open_status=1;
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed &&
              !kmt_fake.counts && kmt_fake.closes==1);
        // A missing entry, an empty geometry, or an uninitialized source asks nothing.
        reset({mode(1920,1080)});
        CHECK(scanout_mode_offered(luid,ScanoutModeKmt{&fake_open,nullptr,&fake_close},
                                   BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,0,1080)==ScanoutModeList::Failed);
        CHECK(scanout_mode_offered(luid,kmt,BC250_SCANOUT_VIDPN_SOURCE,1920,0)==ScanoutModeList::Failed && !kmt_fake.opens);
        CHECK(scanout_mode_offered(luid,kmt,D3DDDI_ID_UNINITIALIZED,1920,1080)==ScanoutModeList::Failed && !kmt_fake.opens);
        // The shell's reader with no adapter LUID or uninitialized source asks nothing.
        CHECK(scanout_mode_list_read(0,BC250_SCANOUT_VIDPN_SOURCE,1920,1080)==ScanoutModeList::Failed);
        CHECK(scanout_mode_list_read(0x1234,D3DDDI_ID_UNINITIALIZED,1920,1080)==ScanoutModeList::Failed);
        for(unsigned value=0;value<=unsigned(ScanoutModeList::Failed);++value)
            CHECK(std::strcmp(scanout_mode_list_text(ScanoutModeList(value)),"unknown")!=0);
        CHECK(!std::strcmp(scanout_mode_list_text(ScanoutModeList::Offered),"offered"));
    }
    {
        // BD-373 step 5: the ENGINE LAYOUT form of a committed buffer that this shell creates. The record and the
        // BC2A blob must pass the opener's own checks (the contract's decode, blob check and match rule), so a
        // D3D11 or a D3D12 opener of this driver takes them.
        EngineLayoutBufferCreate c{};
        c.width=100;c.unordered_access=false;c.create_usage=0x20023u;c.buffer_size=65536;c.memory_size=65536;
        c.memory_alignment=256;c.memory_type_bits=0x7;
        for(unsigned i=0;i<16;++i){c.device_uuid[i]=uint8_t(0x10+i);c.driver_uuid[i]=uint8_t(0x40+i);}
        BC250_SHARED_RESOURCE record{};
        CHECK(engine_layout_buffer_record(c,&record));
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&record)));
        CHECK(record.Dimension==BC250_SHARED_RESOURCE_BUFFER && record.Width==100 && record.Height==1 &&
              record.MipLevels==1 && record.ArraySize==1 && !record.Format && record.SampleCount==1 &&
              record.Usage==BC250_SR_USAGE_DEFAULT && !record.CpuAccessFlags && !record.MiscFlags &&
              !record.StructureByteStride);
        CHECK(record.BindFlags==(BC250_SR_BIND_VERTEX_BUFFER|BC250_SR_BIND_INDEX_BUFFER|BC250_SR_BIND_SHADER_RESOURCE));
        CHECK(record.CreatorApi==BC250_SR_CREATOR_D3D12 && record.BufferSize==65536 && record.MemorySize==65536 &&
              record.MemoryAlignment==256 && record.MemoryTypeBits==0x7 && !record.LayoutHash);
        CHECK(!std::memcmp(record.DeviceUuid,c.device_uuid,16) && !std::memcmp(record.DriverUuid,c.driver_uuid,16));
        c.unordered_access=true;
        CHECK(engine_layout_buffer_record(c,&record) && (record.BindFlags&BC250_SR_BIND_UNORDERED_ACCESS));
        // What the record cannot carry: a Width above 32 bits, no identity, requirements the form refuses.
        BC250_SHARED_RESOURCE none{};
        auto refused=[&](EngineLayoutBufferCreate bad){
            none.Magic=1;
            const bool written=engine_layout_buffer_record(bad,&none);
            BC250_SHARED_RESOURCE zero{};
            return !written && !std::memcmp(&none,&zero,sizeof(zero));
        };
        EngineLayoutBufferCreate bad=c;bad.width=uint64_t(UINT32_MAX)+1;CHECK(refused(bad));
        bad=c;bad.width=0;CHECK(refused(bad));
        bad=c;std::memset(bad.device_uuid,0,16);CHECK(refused(bad));
        bad=c;bad.memory_alignment=3;CHECK(refused(bad));
        bad=c;bad.memory_alignment=uint64_t(BC250_SHARED_RESOURCE_MAX_ALIGNMENT)*2;CHECK(refused(bad));
        bad=c;bad.memory_type_bits=0;CHECK(refused(bad));
        bad=c;bad.create_usage=0;CHECK(refused(bad));
        bad=c;bad.buffer_size=50;CHECK(refused(bad));
        CHECK(!engine_layout_buffer_record(c,nullptr));

        // The wire: the raw GPU-only allocation of prepare, the flag, and the record as resource-level data.
        AllocationRequest req;
        CHECK(engine_layout_buffer_record(c,&record));
        CHECK(req.prepare_engine_layout_buffer(record,65536,65536,reinterpret_cast<HANDLE>(uintptr_t(0x77)))==S_OK);
        CHECK(req.args.pPrivateDriverData==&req.engine_record && req.args.PrivateDriverDataSize==BC250_SHARED_RESOURCE_BYTES);
        CHECK(req.args.hResource==reinterpret_cast<HANDLE>(uintptr_t(0x77)) && req.args.NumAllocations==1 && req.held==65536);
        CHECK(req.info.pPrivateDriverData==&req.blob && req.info.PrivateDriverDataSize==sizeof(req.blob));
        CHECK(req.blob.flags==BC250_UMD_A_SHARED && req.blob.alloc_size==65536 && req.blob.va_size==65536 &&
              req.blob.phys_alignment==65536 && req.blob.preferred_heap==AMDGPU_GEM_DOMAIN_VRAM &&
              req.blob.gem_flags==AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
        BC250_SHARED_RESOURCE received{};
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceDecodeWhy(req.args.pPrivateDriverData,
                                                                    req.args.PrivateDriverDataSize,&received)));
        unsigned long long allocation=0;
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceAllocWhy(req.info.pPrivateDriverData,
                                                                   req.info.PrivateDriverDataSize,&received,&allocation)) &&
              allocation==65536);
        // An opener's own record of the same description: another engine's buffer of Width bytes on this adapter.
        BC250_SHARED_RESOURCE mine=received;
        mine.CreatorApi=BC250_SR_CREATOR_D3D11;mine.CreateUsage=0x1ffu;mine.BufferSize=100;mine.MemorySize=112;
        mine.MemoryAlignment=16;mine.MemoryTypeBits=0x1;
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceMatchWhy(&received,&mine,allocation)));
        mine.DeviceUuid[0]^=1;
        CHECK(!Bc250SharedResourceWhyOk(Bc250SharedResourceMatchWhy(&received,&mine,allocation)));
        // The kernel driver's parser takes the blob as the ordinary GPU-only one: the flag changes no placement.
        AllocationRequest plain;CHECK(plain.prepare(65536,65536,AllocationAccess::GpuOnly)==S_OK);
        bc250_umd_alloc_private shared_blob=req.blob;shared_blob.flags=0;
        CHECK(!std::memcmp(&shared_blob,&plain.blob,sizeof(shared_blob)));
        // A record this form refuses, or an alignment the opener cannot map, allocates nothing.
        BC250_SHARED_RESOURCE broken=record;broken.Magic=0;
        CHECK(req.prepare_engine_layout_buffer(broken,65536,65536,nullptr)==E_INVALIDARG && !req.held && !req.args.pPrivateDriverData);
        CHECK(req.prepare_engine_layout_buffer(record,65536,131072,nullptr)==E_INVALIDARG && !req.held);
        broken=record;broken.MemoryAlignment=65536;
        CHECK(req.prepare_engine_layout_buffer(broken,65536,4096,nullptr)==E_INVALIDARG && !req.held);
        broken=record;broken.MemorySize=131072;
        CHECK(req.prepare_engine_layout_buffer(broken,65536,65536,nullptr)==E_INVALIDARG && !req.held);
        // Every other form leaves the record zero.
        CHECK(req.prepare(4096,4096,AllocationAccess::GpuOnly)==S_OK && !req.engine_record.Magic && !req.args.pPrivateDriverData);
    }
    // BD-503: explicit DEFAULT shared heap (S26R BC250_SHARED_RESOURCE_HEAP + BC2A v2 with BC250_UMD_A_SHARED).
    {
        EngineLayoutHeapCreate hc{};
        hc.byte_size=131072;hc.heap_categories=BC250_SR_HEAP_CATEGORY_MASK;
        hc.create_usage=0x20023u;hc.memory_size=131072;hc.memory_alignment=65536;hc.memory_type_bits=0x7;
        for(unsigned i=0;i<16;++i){hc.device_uuid[i]=uint8_t(0x21+i);hc.driver_uuid[i]=uint8_t(0x61+i);}
        BC250_SHARED_RESOURCE hrec{};
        CHECK(engine_layout_heap_record(hc,&hrec));
        CHECK(hrec.Dimension==BC250_SHARED_RESOURCE_HEAP && hrec.Width==0 && hrec.BufferSize==131072 &&
              hrec.MiscFlags==BC250_SR_HEAP_CATEGORY_MASK && hrec.CreatorApi==BC250_SR_CREATOR_D3D12);
        AllocationRequest req;
        CHECK(req.prepare_engine_layout_heap(hrec,131072,65536,reinterpret_cast<HANDLE>(uintptr_t(0x88)))==S_OK);
        CHECK(req.args.pPrivateDriverData==&req.engine_record && req.args.PrivateDriverDataSize==BC250_SHARED_RESOURCE_BYTES);
        CHECK(req.blob.flags==BC250_UMD_A_SHARED && req.blob.alloc_size==131072 && req.held==131072);
        BC250_SHARED_RESOURCE decoded{};
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceDecodeWhy(req.args.pPrivateDriverData,
                                                                    req.args.PrivateDriverDataSize,&decoded)));
        unsigned long long alloc=0;
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceAllocWhy(req.info.pPrivateDriverData,
                                                                   req.info.PrivateDriverDataSize,&decoded,&alloc)) &&
              alloc==131072);
        // Refusals: wrong dimension, zero/invalid categories, alignment > 64 KiB.
        BC250_SHARED_RESOURCE bad=hrec;bad.Dimension=BC250_SHARED_RESOURCE_BUFFER;
        CHECK(req.prepare_engine_layout_heap(bad,131072,65536,nullptr)==E_INVALIDARG && !req.held);
        CHECK(req.prepare_engine_layout_heap(hrec,131072,131072,nullptr)==E_INVALIDARG && !req.held);
        EngineLayoutHeapCreate bad_hc=hc;bad_hc.heap_categories=0;
        CHECK(!engine_layout_heap_record(bad_hc,&hrec) && !hrec.Magic);
        bad_hc=hc;bad_hc.heap_categories=BC250_SR_HEAP_CATEGORY_MASK|0x1u;
        CHECK(!engine_layout_heap_record(bad_hc,&hrec) && !hrec.Magic);
    }
    // BD-435: ENGINE LAYOUT 2D texture (S26R v2 + BC2A v2 with BC250_UMD_A_SHARED).
    {
        BC250_SHARED_RESOURCE trec{};
        trec.Magic=BC250_SHARED_RESOURCE_MAGIC;trec.Version=BC250_SHARED_RESOURCE_VERSION;
        trec.Bytes=BC250_SHARED_RESOURCE_BYTES;trec.Dimension=BC250_SHARED_RESOURCE_TEXTURE2D;
        trec.Width=120;trec.Height=1;trec.MipLevels=1;trec.ArraySize=1;
        trec.Format=DXGI_FORMAT_R32_SINT;trec.SampleCount=1;trec.Usage=BC250_SR_USAGE_DEFAULT;
        trec.BindFlags=BC250_SR_BIND_SHADER_RESOURCE|BC250_SR_BIND_UNORDERED_ACCESS;
        trec.CreateUsage=0x13u;trec.SharingMode=BC250_SR_VK_SHARING_EXCLUSIVE;
        trec.ImageType=BC250_SR_VK_IMAGE_TYPE_2D;trec.VkFormat=99u; // VK_FORMAT_R32_SINT
        trec.ExtentWidth=120;trec.ExtentHeight=1;trec.ExtentDepth=1;
        trec.VkMipLevels=1;trec.VkArrayLayers=1;trec.VkSamples=BC250_SR_VK_SAMPLE_COUNT_1;
        trec.Tiling=BC250_SR_VK_TILING_LINEAR;trec.InitialLayout=BC250_SR_VK_LAYOUT_UNDEFINED;
        trec.MemorySize=512;trec.MemoryAlignment=256;trec.MemoryTypeBits=0x7;
        trec.CreatorApi=BC250_SR_CREATOR_D3D12;
        trec.LayoutHash=Bc250SharedResourceLayoutAdd(BC250_SR_FNV_BASIS,0,512,0,0);
        for(unsigned i=0;i<16;++i){trec.DeviceUuid[i]=uint8_t(0x43+i);trec.DriverUuid[i]=uint8_t(0x80+i);}
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&trec)));

        AllocationRequest req;
        CHECK(req.prepare_engine_layout_texture(trec,4096,4096,reinterpret_cast<HANDLE>(uintptr_t(0x78)))==S_OK);
        CHECK(req.args.pPrivateDriverData==&req.engine_record && req.args.PrivateDriverDataSize==BC250_SHARED_RESOURCE_BYTES);
        CHECK(req.args.hResource==reinterpret_cast<HANDLE>(uintptr_t(0x78)) && req.args.NumAllocations==1 && req.held==4096);
        CHECK(req.info.pPrivateDriverData==&req.blob && req.info.PrivateDriverDataSize==sizeof(req.blob));
        CHECK(req.blob.flags==BC250_UMD_A_SHARED && req.blob.alloc_size==4096 && req.blob.va_size==4096 &&
              req.blob.phys_alignment==4096 && req.blob.preferred_heap==AMDGPU_GEM_DOMAIN_VRAM &&
              req.blob.gem_flags==AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
        BC250_SHARED_RESOURCE received{};
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceDecodeWhy(req.args.pPrivateDriverData,
                                                                    req.args.PrivateDriverDataSize,&received)));
        unsigned long long allocation=0;
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceAllocWhy(req.info.pPrivateDriverData,
                                                                   req.info.PrivateDriverDataSize,&received,&allocation)) &&
              allocation==4096);
        BC250_SHARED_RESOURCE mine=received;
        mine.CreatorApi=BC250_SR_CREATOR_D3D11;mine.CreateUsage=0xffu;
        CHECK(Bc250SharedResourceWhyOk(Bc250SharedResourceMatchWhy(&received,&mine,allocation)));
        // Refusals: buffer record, invalid magic, alignment > 64 KiB, alignment < record's, size < record's.
        BC250_SHARED_RESOURCE bad=trec;bad.Dimension=BC250_SHARED_RESOURCE_BUFFER;
        CHECK(req.prepare_engine_layout_texture(bad,4096,4096,nullptr)==E_INVALIDARG && !req.held && !req.args.pPrivateDriverData);
        bad=trec;bad.Magic=0;
        CHECK(req.prepare_engine_layout_texture(bad,4096,4096,nullptr)==E_INVALIDARG && !req.held);
        CHECK(req.prepare_engine_layout_texture(trec,4096,131072,nullptr)==E_INVALIDARG && !req.held);
        bad=trec;bad.MemoryAlignment=65536;
        CHECK(req.prepare_engine_layout_texture(bad,65536,4096,nullptr)==E_INVALIDARG && !req.held);
        bad=trec;bad.MemorySize=8192;
        CHECK(req.prepare_engine_layout_texture(bad,4096,4096,nullptr)==E_INVALIDARG && !req.held);
    }
    // BD-453: cross-adapter heap (BC2A in GTT aperture with BC250_UMD_A_SHARED) and committed cross-adapter
    // ROW_MAJOR 2D surface (LB7A v1 + E26R v3 with Access = BC250_SURFACE_RESOURCE_CROSS_ADAPTER).
    {
        AllocationRequest xa;
        CHECK(xa.prepare_cross_adapter_heap(65536,65536,AllocationAccess::GpuOnly,owner)==S_OK);
        CHECK(xa.blob.magic==BC250_UMD_ALLOC_MAGIC && xa.blob.flags==BC250_UMD_A_SHARED &&
              xa.blob.preferred_heap==AMDGPU_GEM_DOMAIN_GTT &&
              xa.blob.gem_flags==AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED && xa.held==65536);
        CHECK(xa.prepare_cross_adapter_heap(65536,65536,AllocationAccess::CpuWriteCombined,owner)==S_OK);
        CHECK(xa.blob.gem_flags==(AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED|AMDGPU_GEM_CREATE_CPU_GTT_USWC));
        CHECK(xa.prepare_cross_adapter_surface(32,32,128,DXGI_FORMAT_B8G8R8A8_UNORM,4096,owner)==S_OK);
        CHECK(xa.surface.magic==kLb7aMagic && xa.surface.pitch==128 && xa.surface.format==AMDGPU_WDDM_D3DDDI_A8R8G8B8 &&
              xa.texture.Magic==BC250_SURFACE_RESOURCE_MAGIC && xa.texture.Shared==1 &&
              xa.texture.Access==BC250_SURFACE_RESOURCE_CROSS_ADAPTER && xa.held==4096);
        int sh=0,ca=0;
        CHECK(Bc250SurfaceResourcePolicy(&xa.texture,sizeof(xa.texture),&sh,&ca)==1 && sh==1 && ca==0);
        CHECK(xa.prepare_cross_adapter_surface(64,64,128,DXGI_FORMAT_B5G6R5_UNORM,8192,owner)==S_OK &&
              xa.surface.format==BC250_FORMAT_R5G6B5);
        CHECK(xa.prepare_cross_adapter_surface(64,64,256,DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,16384,owner)==S_OK &&
              xa.surface.format==BC250_FORMAT_A2B10G10R10_XR_BIAS &&
              xa.texture.Format==DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM);
        // Refusals: non-128B pitch, non-displayable format, size below 4-row aligned height.
        CHECK(xa.prepare_cross_adapter_surface(32,32,64,DXGI_FORMAT_B8G8R8A8_UNORM,4096,owner)==E_INVALIDARG);
        CHECK(xa.prepare_cross_adapter_surface(32,32,128,DXGI_FORMAT_R32_FLOAT,4096,owner)==E_NOTIMPL);
        CHECK(xa.prepare_cross_adapter_surface(32,5,128,DXGI_FORMAT_B8G8R8A8_UNORM,512,owner)==E_INVALIDARG);
    }
    std::printf("native allocation request: %u checks, 0 failures\n",checks);
    std::puts("KMD parser, cache/rounding/refusal gates, shared surface records, scan-out v3 record, pitch pin, "
              "stand-down table, the adapter scan-out trailer, the desktop-route record and the ENGINE LAYOUT buffer passed");
}
