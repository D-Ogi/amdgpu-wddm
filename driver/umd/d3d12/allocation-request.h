/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "allocation.h"
#include "../../contract/bc250_umd_submit.h"
#include "../../contract/amdgpu_wddm_surface_format.h"
#include "../../contract/bc250_shared_surface.h"
#include "../../contract/bc250_scanout_caps.h"
#include "../../contract/bc250_scanout_record.h"
#include "../../contract/bc250_shared_resource.h"
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <limits>
namespace native12 {
// CpuWriteCombinedLocal: local memory (the VRAM domain) that the CPU maps write-combined, the memory of a GPU upload
// or BAR1 heap (pool L1, WRITE_COMBINE; heap-access.h). The kernel driver gives it a CPU view because the blob does
// not say NO_CPU_ACCESS (driver/kmd/umd_blob.c, UmdBlobAllocCpuVisible), and places it in the local segment.
enum class AllocationAccess { GpuOnly, CpuWriteCombined, CpuCached, CpuWriteCombinedLocal };
// The LB7A v1 allocation description on the wire, as the kernel driver defines it
// (driver/kmd/gdi_private.h, BC250_WDDM_ALLOCATION_PRIVATE): 32 bytes, little endian.
struct Lb7aSurface {
    uint32_t magic,version,width,height,pitch,format; // format: D3DDDIFORMAT
    uint64_t size;
};
inline constexpr uint32_t kLb7aMagic=0x4137424Cu;
static_assert(sizeof(Lb7aSurface)==32 && offsetof(Lb7aSurface,pitch)==16 && offsetof(Lb7aSurface,size)==24);
// The E26R resource record, as the kernel driver defines it (driver/kmd/surface_resource_private.h):
// v1 is the first 12 bytes (magic, version, shared), v2 adds the CPU access intent word (16 bytes:
// PRIMARY=1, CPU_READ=2, SCANOUT=4), v3 adds the D3D11 texture description and is 64 bytes
// (BC250_SURFACE_RESOURCE_PRIVATE). Each version is the prefix of the next, so one struct holds all three
// and the version written decides how many of its bytes go on the wire (e26r_bytes). The runtime's
// allocation call accepts the composed primary with v1 and shared 1.
//   M15.14 increment 2 widened this struct to v3, because a scan-out primary must carry the v3 record:
// it is the only shape the compositor's opener takes (exactly 64 bytes of version 3) and the only one the
// kernel driver's user-mode answer about an opened surface admits (WddmGdiRecordScannable). A v2 scan-out
// record is placed in the local segment by the kernel driver and then refused by the compositor, which
// cannot open it: it costs the CPU mapping and buys no flip.
struct E26rResource {
    uint32_t magic,version,shared,access;
    uint32_t width,height,mip_levels,array_size,format;  // format: DXGI_FORMAT
    uint32_t sample_count,sample_quality,usage,bind_flags,cpu_access_flags,misc_flags,texture_layout;
};
inline constexpr uint32_t kE26rMagic=0x52363245u;
inline constexpr uint32_t kE26rV1Bytes=12,kE26rPrimary=1,kE26rCpuRead=2,kE26rScanout=4;
static_assert(offsetof(E26rResource,access)==kE26rV1Bytes);
static_assert(uint32_t(BC250_SURFACE_RESOURCE_MAGIC)==kE26rMagic &&
              uint32_t(BC250_SURFACE_RESOURCE_PRIMARY)==kE26rPrimary &&
              uint32_t(BC250_SURFACE_RESOURCE_CPU_READ)==kE26rCpuRead &&
              uint32_t(BC250_SURFACE_RESOURCE_SCANOUT)==kE26rScanout);
static_assert(sizeof(BC250_SURFACE_RESOURCE_PRIVATE)==64 && sizeof(BC250_WDDM_ALLOCATION_PRIVATE)==32);
static_assert(BC250_VIDPN_SOURCE_UNINITIALIZED==D3DDDI_ID_UNINITIALIZED);
static_assert(BC250_SCANOUT_CAPS_MAX_SOURCES==15u);
// The wire layout is the contract's, field for field: the scan-out record is built by the contract's own
// builder (Bc250ScanoutRecordInit) and copied into this struct, so every offset must be the same one.
static_assert(sizeof(E26rResource)==sizeof(BC250_SURFACE_RESOURCE_PRIVATE) &&
              offsetof(E26rResource,shared)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,Shared) &&
              offsetof(E26rResource,access)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,Access) &&
              offsetof(E26rResource,width)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,Width) &&
              offsetof(E26rResource,format)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,Format) &&
              offsetof(E26rResource,sample_count)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,SampleCount) &&
              offsetof(E26rResource,bind_flags)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,BindFlags) &&
              offsetof(E26rResource,texture_layout)==offsetof(BC250_SURFACE_RESOURCE_PRIVATE,TextureLayout),
              "E26rResource is not BC250_SURFACE_RESOURCE_PRIVATE on the wire");
// Bytes an E26R record of a given version occupies on the wire. v3 is the full texture description and
// is 64 bytes (driver/contract/bc250_scanout_record.h); the compositor's opener takes exactly that many
// and refuses anything else. kE26rWritten is the highest version this shell writes, and raising it past
// what this struct can describe does not compile.
inline constexpr uint32_t e26r_bytes(uint32_t version) noexcept {
    return version>=3?64u:version==2?16u:kE26rV1Bytes;
}
inline constexpr uint32_t kE26rWritten=3; // raise this and E26rResource together, never alone
static_assert(kE26rWritten==BC250_SURFACE_RESOURCE_TEXTURE_VERSION &&
              e26r_bytes(kE26rWritten)==sizeof(E26rResource),
              "E26rResource cannot describe the record version this shell writes");
// The byte pitch a scan-out surface of this width and row size must have, and the only one every
// component along the path derives on its own: the compositor's hosted driver rounds the row
// (width * bytes_per_pixel) up to 256 bytes (the router's HostedSurfacePitch), and for a 4-byte row that
// is also the kernel driver's primary layout, DcnPrimaryPitch (driver/kmd/dcn_translate.c), which rounds
// the width up to 64 pixels of 4 bytes. bytes_per_pixel comes from the format's row of the shared table,
// never from a constant: an 8-byte row (RGBA16F) gets width * 8 rounded to 256 bytes. The flip clause
// itself is weaker - any whole number of pixels that holds the row - but a pitch nothing else derives is a
// pitch no other component can check, and the cost of being wrong is not a refusal before the flip: the
// OS has already taken SharedPrimaryTransition and does not fall back to composition seamlessly, so the
// output goes black. 0 for a width or a row size this pitch cannot express.
inline constexpr uint32_t scanout_row_pitch(uint32_t width,uint32_t bytes_per_pixel=4u) noexcept {
    const uint64_t row=uint64_t(width)*bytes_per_pixel;
    return !width || !bytes_per_pixel || row>0xffffff00ull?0u:uint32_t((row+255ull)&~255ull);
}
static_assert(scanout_row_pitch(1920)==7680 && scanout_row_pitch(1280)==5120 && scanout_row_pitch(1366)==5632 &&
              scanout_row_pitch(1)==256 && scanout_row_pitch(65)==512 && !scanout_row_pitch(0) &&
              scanout_row_pitch(1920,8)==15360 && scanout_row_pitch(1366,8)==11008 &&
              scanout_row_pitch(33,8)==512 && !scanout_row_pitch(1920,0));
// The surface format table's numbers are the SDK's and the WDK's.
static_assert(AMDGPU_WDDM_DXGI_R16G16B16A16_FLOAT==DXGI_FORMAT_R16G16B16A16_FLOAT &&
              AMDGPU_WDDM_DXGI_R10G10B10A2_UNORM==DXGI_FORMAT_R10G10B10A2_UNORM &&
              AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM==DXGI_FORMAT_R8G8B8A8_UNORM &&
              AMDGPU_WDDM_DXGI_R8G8B8A8_UNORM_SRGB==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
              AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM==DXGI_FORMAT_B8G8R8A8_UNORM &&
              AMDGPU_WDDM_DXGI_B8G8R8A8_UNORM_SRGB==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
static_assert(AMDGPU_WDDM_D3DDDI_A8R8G8B8==D3DDDIFMT_A8R8G8B8 && AMDGPU_WDDM_D3DDDI_X8R8G8B8==D3DDDIFMT_X8R8G8B8 &&
              AMDGPU_WDDM_D3DDDI_A2B10G10R10==D3DDDIFMT_A2B10G10R10 && AMDGPU_WDDM_D3DDDI_A8B8G8R8==D3DDDIFMT_A8B8G8R8 &&
              AMDGPU_WDDM_D3DDDI_A16B16G16R16F==D3DDDIFMT_A16B16G16R16F);
// Non-sparse, non-shared memory: raw (prepare), or one linear surface that a reader
// outside the engine opens by its LB7A description (prepare_surface). Storage is
// owned so callback pointers cannot dangle.
struct AllocationRequest final {
    bc250_umd_alloc_private blob{};
    Lb7aSurface surface{};
    E26rResource resource{};
    // The shared surface's own resource record (E26R v3, 64 bytes). It replaces resource on the wire for
    // prepare_shared_surface alone; the primary and the raw forms leave it zero.
    BC250_SURFACE_RESOURCE_PRIVATE texture{};
    // BD-373 step 5: the ENGINE LAYOUT record (S26R, 240 bytes) of a buffer this shell creates. It replaces resource on
    // the wire for prepare_engine_layout_buffer alone; every other form leaves it zero.
    BC250_SHARED_RESOURCE engine_record{};
    uint64_t held{};                            // what the allocation holds: mapped and imported
    D3D12DDI_ALLOCATION_INFO_0022 info{};
    D3D12DDICB_ALLOCATE_0022 args{};
    AllocationRequest()=default;
    AllocationRequest(const AllocationRequest&)=delete;
    AllocationRequest& operator=(const AllocationRequest&)=delete;
    // cpuView (heap-import.h, EnvelopeCreate::Probe): a GpuOnly request that does not say NO_CPU_ACCESS, so the
    // kernel driver keeps the allocation CpuVisible (driver/kmd/umd_blob.c, UmdBlobAllocCpuVisible) with the same
    // VRAM-first placement. That is the BC2A allocation of the time before BD-210, which the runtime refuses for
    // a resource created shared. Nothing in this driver maps the view: the Vulkan import stays device-local.
    HRESULT prepare(uint64_t bytes,uint64_t alignment,AllocationAccess access,
                    HANDLE runtimeOwner=nullptr,bool cpuView=false) noexcept {
        blob={};surface={};resource={};texture={};engine_record={};info={};args={};held=0;
        constexpr uint64_t page=4096;
        // The other two kinds of access have a CPU view by their own request.
        if(cpuView && access!=AllocationAccess::GpuOnly) return E_INVALIDARG;
        // Do not silently shrink an engine requirement or overflow rounding.
        if(!bytes || alignment<page || (alignment&(alignment-1)) ||
           bytes>std::numeric_limits<uint64_t>::max()-(alignment-1)) return E_INVALIDARG;
        uint64_t rounded=(bytes+alignment-1)&~(alignment-1);
        if(rounded>0xfffffffffffff000ull) return E_INVALIDARG;
        uint32_t heap=0;uint64_t flags=0;
        switch(access){
        case AllocationAccess::GpuOnly:
            heap=AMDGPU_GEM_DOMAIN_VRAM;flags=cpuView?0:AMDGPU_GEM_CREATE_NO_CPU_ACCESS;break;
        case AllocationAccess::CpuWriteCombined:
            heap=AMDGPU_GEM_DOMAIN_GTT;
            flags=AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED|AMDGPU_GEM_CREATE_CPU_GTT_USWC;break;
        case AllocationAccess::CpuCached:
            heap=AMDGPU_GEM_DOMAIN_GTT;flags=AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;break;
        case AllocationAccess::CpuWriteCombinedLocal:
            heap=AMDGPU_GEM_DOMAIN_VRAM;flags=AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;break;
        default:return E_INVALIDARG;
        }
        blob.magic=BC250_UMD_ALLOC_MAGIC;
        blob.version=BC250_UMD_ALLOC_VERSION_CACHE_POLICY;blob.size=sizeof(blob);
        blob.alloc_size=rounded;blob.phys_alignment=alignment;
        blob.preferred_heap=heap;blob.gem_flags=flags;blob.va_size=rounded;
        // phys_alignment is the physical alignment of the allocation the kernel driver makes. The GPU virtual
        // address is a separate request, made by the mapping (paging.h, PagingDomain::map): the DDI's map
        // structure has no alignment field, so an alignment above the runtime's own granularity is obtained
        // from a reservation and the mapping is placed at the aligned offset inside it (BD-101). Nothing here
        // promises an address.
        info.pPrivateDriverData=&blob;info.PrivateDriverDataSize=sizeof(blob);
        args.hResource=runtimeOwner;args.NumAllocations=1;args.pAllocationInfo=&info;
        held=rounded;
        return S_OK;
    }
    // BD-373 step 5: a buffer of the ENGINE LAYOUT form, which another shell can open. The allocation is the raw
    // GPU-only one of prepare, with two changes: the BC2A blob carries BC250_UMD_A_SHARED, and the resource-level
    // private data is the 240-byte S26R record (shared-buffer-record.h writes it). The opener's check of the blob,
    // Bc250SharedResourceAllocWhy, admits it: the flag alone, VRAM, NO_CPU_ACCESS, va_size equal to alloc_size, a page
    // multiple of at least the record's MemorySize, and an alignment from the record's to 64 KiB. The kernel driver
    // reads neither the flag nor the record, so the allocation is the one prepare makes.
    HRESULT prepare_engine_layout_buffer(const BC250_SHARED_RESOURCE& record,uint64_t bytes,uint64_t alignment,
                                         HANDLE runtimeOwner) noexcept {
        HRESULT hr=prepare(bytes,alignment,AllocationAccess::GpuOnly,runtimeOwner);
        if(FAILED(hr))return hr;
        if(record.Dimension!=BC250_SHARED_RESOURCE_BUFFER ||
           !Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&record)) ||
           alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT || alignment<record.MemoryAlignment ||
           blob.alloc_size<record.MemorySize){
            blob={};info={};args={};held=0;return E_INVALIDARG;
        }
        blob.flags=BC250_UMD_A_SHARED;
        engine_record=record;
        args.pPrivateDriverData=&engine_record;args.PrivateDriverDataSize=sizeof(engine_record);
        return S_OK;
    }
    // BD-435: a 2D texture of the ENGINE LAYOUT form (S26R + BC2A, bc250_shared_resource.h), for a simultaneous-access
    // texture outside the LB7A shared surface envelope. Same wire rules as prepare_engine_layout_buffer.
    HRESULT prepare_engine_layout_texture(const BC250_SHARED_RESOURCE& record,uint64_t bytes,uint64_t alignment,
                                          HANDLE runtimeOwner) noexcept {
        HRESULT hr=prepare(bytes,alignment,AllocationAccess::GpuOnly,runtimeOwner);
        if(FAILED(hr))return hr;
        if(record.Dimension!=BC250_SHARED_RESOURCE_TEXTURE2D ||
           !Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&record)) ||
           alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT || alignment<record.MemoryAlignment ||
           blob.alloc_size<record.MemorySize){
            blob={};info={};args={};held=0;return E_INVALIDARG;
        }
        blob.flags=BC250_UMD_A_SHARED;
        engine_record=record;
        args.pPrivateDriverData=&engine_record;args.PrivateDriverDataSize=sizeof(engine_record);
        return S_OK;
    }
    // BD-503: an explicit DEFAULT shared heap of the ENGINE LAYOUT form (S26R BC250_SHARED_RESOURCE_HEAP + BC2A).
    HRESULT prepare_engine_layout_heap(const BC250_SHARED_RESOURCE& record,uint64_t bytes,uint64_t alignment,
                                       HANDLE runtimeOwner) noexcept {
        HRESULT hr=prepare(bytes,alignment,AllocationAccess::GpuOnly,runtimeOwner);
        if(FAILED(hr))return hr;
        if(record.Dimension!=BC250_SHARED_RESOURCE_HEAP ||
           !Bc250SharedResourceWhyOk(Bc250SharedResourceRecordWhy(&record)) ||
           alignment>BC250_SHARED_RESOURCE_MAX_ALIGNMENT || alignment<record.MemoryAlignment ||
           blob.alloc_size<record.MemorySize){
            blob={};info={};args={};held=0;return E_INVALIDARG;
        }
        blob.flags=BC250_UMD_A_SHARED;
        engine_record=record;
        args.pPrivateDriverData=&engine_record;args.PrivateDriverDataSize=sizeof(engine_record);
        return S_OK;
    }
    // The primary: the 32-byte LB7A v1 description, which the kernel driver and the compositor's
    // opener read, under the 12-byte E26R v1 resource record. pitch and size are the bound image's,
    // never chosen here. By default the allocation is a primary of no video present source: it is
    // composed, not scanned out, so its format is one the surface format table enables for composition.
    // scanout (M15.14): the selected mode for an eligible chain (scanout-mode.h decides which formats the
    // kernel driver's caps admit; this function checks only the table). The record becomes the 64-byte
    // v3 one with PRIMARY and SCANOUT (bc250_scanout_record.h), which asks the kernel driver for the
    // local segment and is the only shape the compositor's opener takes, and the allocation names video
    // present source 0, so SetVidPnSourceAddress can be given this surface. The
    // kernel driver re-derives every fact behind that request and refuses the flip otherwise; this is a
    // request for scan-out, not a claim that scan-out will happen. Composition of the same buffer stays
    // possible, which is what the OS falls back to when a window overlaps the output.
    // Two lab experiments change this for the CPU compositor, which reads the surface on every
    // composition (104: dwm ~33% of the machine in llvmpipe shader code for a 1280x720 window; 107:
    // its streaming shadow copy of the default surface runs at ~92 MiB/s in DWM, where the same
    // copy of a non-primary E26R v1 aperture surface ran at ~3.3 GiB/s in wc-read).
    // cpuRead (present-cached): the 16-byte v2 record with CPU_READ and without the PRIMARY intent
    // bit, so the kernel driver asks for a cached CPU mapping of the shared aperture backing (M470).
    // On a primary dxgkrnl refuses that (105: CreateHeapAndResource E_INVALIDARG). No document we hold
    // limits the rule against Cached primaries to scanout.
    // primary=false (present-noprimary): the allocation is not a primary; whether the runtime and a
    // windowed flip-model Present accept that is what the experiment measures.
    // GPU writes to the aperture are snooped (CacheCoherent), so a cached CPU reader stays coherent.
    // driverSurface (BD-133): the surface is the driver's own - the Present copy's destination, which names no
    // runtime resource, is opened by no other component and is never scanned out. Such a surface may also have
    // the one format the kernel driver admits as a type-0 surface without a COMPOSED row: a SCANOUT_PRIMARY row
    // (driver\kmd\surface_format.h, WddmSurfaceFormatBpp at BC250_SURFACE_COMPOSED), which is X8R8G8B8. The
    // Present copy of a D3D9 X8R8G8B8 back buffer does not ask for it: since lab arm B of 2026-10-12 18:35Z it
    // carries the A8R8G8B8 tag of the same bytes, a COMPOSED row, because the kernel present refused X8R8G8B8
    // against the A8R8G8B8 redirection surface (present-copy.h, present_copy_alpha_tag). The record of every format
    // is unchanged by it, and every other caller passes false and gets exactly the rule it had.
    HRESULT prepare_surface(uint32_t width,uint32_t height,uint32_t pitch,D3DDDIFORMAT format,
                            uint64_t size,HANDLE runtimeOwner=nullptr,bool cpuRead=false,
                            bool primary=true,bool scanout=false,bool driverSurface=false,
                            bool noCpuAccess=false,
                            D3DDDI_VIDEO_PRESENT_SOURCE_ID vidpnSourceId=D3DDDI_ID_UNINITIALIZED,
                            uint32_t sourceCount=BC250_SCANOUT_CAPS_MAX_SOURCES) noexcept {
        blob={};surface={};resource={};texture={};engine_record={};info={};args={};held=0;
        constexpr uint32_t edge=8192;
        // Scan-out needs the SCANOUT_PRIMARY policy bit (BGRA8, RGBA8 and RGB10A2 today; the caller has
        // already checked the caps with bc250_scanout_format_admitted), and it needs the surface to be a
        // primary bound to an explicit video present source within the adapter's source count: a scanned-out
        // buffer with no source or an out-of-range source is refused, and a non-scanout surface must not
        // claim a source id.
        // Composition keeps the COMPOSED bit and every row that has it.
        if(scanout && (!primary || cpuRead))return E_INVALIDARG;
        if(scanout && (vidpnSourceId==D3DDDI_ID_UNINITIALIZED || !sourceCount ||
                       sourceCount>BC250_SCANOUT_CAPS_MAX_SOURCES || vidpnSourceId>=sourceCount))
            return E_INVALIDARG;
        if(!scanout && vidpnSourceId!=D3DDDI_ID_UNINITIALIZED)return E_INVALIDARG;
        // A surface of the driver's own has no runtime resource and is never scanned out; a request that says
        // otherwise is two contracts at once.
        if(driverSurface && (scanout || runtimeOwner))return E_INVALIDARG;
        // Only the driver's private, non-primary GPU-copy form may make the v4 promise.
        if(noCpuAccess && (!driverSurface || runtimeOwner || cpuRead || primary || scanout))return E_INVALIDARG;
        const auto* row=amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_d3dddi(uint32_t(format)),
                                                  scanout?AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY
                                                         :AMDGPU_WDDM_SURFACE_COMPOSED);
        if(!row && driverSurface)
            row=amdgpu_wddm_surface_admit(amdgpu_wddm_surface_format_by_d3dddi(uint32_t(format)),
                                          AMDGPU_WDDM_SURFACE_SCANOUT_PRIMARY);
        if(!row)return E_NOTIMPL;
        // A scan-out surface must also be one the compositor can open, because the OS asks the
        // compositor's driver about the pair before it flips: the v3 record names a DXGI format and the
        // opener maps that back to this same table. The X8 row has no DXGI number (it is the GDI side's
        // own), so no record can describe it and no flip of it is possible - refused here rather than
        // allocated into VRAM for a flip that could never be admitted.
        if(scanout && !row->dxgi)return E_NOTIMPL;
        if(!width || width>edge || !height || height>edge || !pitch || (pitch&15))return E_INVALIDARG;
        // The pitch pin (scanout_row_pitch): for scan-out the description carries the one pitch every
        // component derives, not whatever the engine's image layout happened to produce.
        if(scanout && pitch!=scanout_row_pitch(width,row->bytes_per_pixel))return E_INVALIDARG;
        const uint64_t width4=(uint64_t(width)+3)&~3ull,height4=(uint64_t(height)+3)&~3ull;
        if(pitch<width4*row->bytes_per_pixel || !size || (size&4095) || size>0xfffff000ull || size<uint64_t(pitch)*height4)
            return E_INVALIDARG;
        surface.magic=kLb7aMagic;surface.version=1;
        surface.width=width;surface.height=height;surface.pitch=pitch;
        surface.format=static_cast<uint32_t>(format);surface.size=size;
        info.pPrivateDriverData=&surface;info.PrivateDriverDataSize=sizeof(surface);
        info.Flags=primary?D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY:D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
        // A composed primary carries no video present source, because it is never the argument of
        // SetVidPnSourceAddress. A scan-out primary carries the caller's explicit source id, and a
        // non-primary allocation leaves VidPnSourceId at 0.
        info.VidPnSourceId=scanout?vidpnSourceId:(primary?D3DDDI_ID_UNINITIALIZED:0u);
        // shared stays 1 for a scan-out surface as well: the OS composes this buffer again whenever a
        // window overlaps the output, and the compositor can only open what the record shares. What the
        // SCANOUT bit changes is the placement - the local segment, the only one the display core reads -
        // and not who may open it (M15.14).
        //   Three wire shapes, one struct. Scan-out: v3, 64 bytes, built by the contract's builder from the
        // bound image's width, height and DXGI format. present-cached: v2, 16 bytes with CPU_READ, exactly
        // as experiments 104-107 measured it. Every other primary: v1, 12 bytes. The bytes past the
        // version's length stay zero and are not sent.
        uint32_t version=1u;
        if(scanout){
            BC250_SURFACE_RESOURCE_PRIVATE record{};
            Bc250ScanoutRecordInit(&record,width,height,row->dxgi);
            std::memcpy(&resource,&record,sizeof(resource));
            version=kE26rWritten;
        } else {
            resource.magic=kE26rMagic;resource.shared=1;
            resource.access=cpuRead?kE26rCpuRead:0u;
            version=cpuRead?2u:1u;
            resource.version=version;
        }
        args.pPrivateDriverData=&resource;
        args.PrivateDriverDataSize=e26r_bytes(version);
        if(noCpuAccess){
            BC250_SURFACE_GPU_ONLY_RECORD gpuOnly{};
            if(!Bc250SurfaceGpuOnlyRecordInit(&gpuOnly,1))return E_INVALIDARG;
            static_assert(sizeof(gpuOnly)==16);
            std::memcpy(&resource,&gpuOnly,sizeof(gpuOnly));
            args.PrivateDriverDataSize=sizeof(gpuOnly);
        }
        args.hResource=runtimeOwner;args.NumAllocations=1;args.pAllocationInfo=&info;
        held=size;
        return S_OK;
    }
    // BD-075, the shared surface: the same LB7A v1 description as a primary's, under the 64-byte E26R v3
    // resource record that carries the D3D11 texture description a D3D11 or a D3D12 opener rebuilds its own
    // resource from. The pair is written by bc250_shared_surface.h, so a record this driver creates is a
    // record this driver opens, and a field neither side checks cannot exist.
    //   - no primary: the allocation is of no video present source (VidPnSourceId 0) and the information
    //     flags are NONE. A shared surface is not scanned out and is not the compositor's primary; the
    //     measurement BD-075 rests on is a runtime refusal of an ordinary allocation shape, not of a primary.
    //   - Shared 1 and Access 0: it is shared and asks for no CPU mapping and no display placement, so the
    //     kernel driver's own parser places it in the shared aperture as any type-0 surface.
    //   - the bind flags are the resource's, in D3D11 numbers: a render target, a shader resource, an
    //     unordered access view. They say what the opener may build over the memory, and nothing else.
    // pitch and size are the engine's linear image's, exactly as for a primary, never chosen here.
    HRESULT prepare_shared_surface(uint32_t width,uint32_t height,uint32_t pitch,uint32_t dxgiFormat,
                                   uint64_t size,uint32_t bindFlags,HANDLE runtimeOwner=nullptr) noexcept {
        blob={};surface={};resource={};texture={};engine_record={};info={};args={};held=0;
        constexpr uint32_t edge=8192;
        // BD-408: the record row, so an X view (88, 93) gets the LB7A format of its storage row.
        const auto* row=Bc250SharedSurfaceRecordFormat(dxgiFormat);
        if(!row)return E_NOTIMPL;
        if(!width || width>edge || !height || height>edge || !pitch || (pitch&15))return E_INVALIDARG;
        const uint64_t width4=(uint64_t(width)+3)&~3ull,height4=(uint64_t(height)+3)&~3ull;
        if(pitch<width4*row->bytes_per_pixel || !size || (size&4095) || size>0xfffff000ull ||
           size<uint64_t(pitch)*height4)return E_INVALIDARG;
        if(bindFlags&~uint32_t(BC250_SHARED_BIND_MASK))return E_INVALIDARG;
        BC250_SHARED_SURFACE shared{};
        shared.Width=width;shared.Height=height;shared.Pitch=pitch;
        shared.DxgiFormat=dxgiFormat;shared.D3dDdiFormat=row->d3dddi;shared.BindFlags=bindFlags;
        shared.BytesPerPixel=row->bytes_per_pixel;shared.Size=size;
        shared.MiscFlags=0;shared.Shared=1;shared.Access=0;
        BC250_WDDM_ALLOCATION_PRIVATE a{};
        switch(Bc250SharedSurfaceEncode(&shared,&a,&texture)){
        case BC250_SHARED_SURFACE_OK:break;
        case BC250_SHARED_SURFACE_FORMAT:texture={};return E_NOTIMPL;
        default:texture={};return E_INVALIDARG;
        }
        surface.magic=a.Magic;surface.version=a.Version;surface.width=a.Width;surface.height=a.Height;
        surface.pitch=a.Pitch;surface.format=a.Format;surface.size=a.Size;
        info.pPrivateDriverData=&surface;info.PrivateDriverDataSize=sizeof(surface);
        info.Flags=D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
        info.VidPnSourceId=0;
        args.pPrivateDriverData=&texture;args.PrivateDriverDataSize=sizeof(texture);
        args.hResource=runtimeOwner;args.NumAllocations=1;args.pAllocationInfo=&info;
        held=size;
        return S_OK;
    }
    // BD-453: cross-adapter heap (BC2A in GTT aperture, CPU-accessible, BC250_UMD_A_SHARED).
    // Even for NOT_AVAILABLE (GpuOnly) cross-adapter heaps, KMD must place the allocation in the shared aperture
    // segment with CpuVisible=1, CpuVisibleOnDemand=0, Alignment>=4096 so cross-adapter opens and WARP can map it.
    HRESULT prepare_cross_adapter_heap(uint64_t bytes,uint64_t alignment,AllocationAccess access,
                                       HANDLE runtimeOwner=nullptr) noexcept {
        blob={};surface={};resource={};texture={};engine_record={};info={};args={};held=0;
        constexpr uint64_t page=4096;
        if(!bytes || alignment<page || (alignment&(alignment-1)) ||
           bytes>std::numeric_limits<uint64_t>::max()-(alignment-1))return E_INVALIDARG;
        const uint64_t rounded=(bytes+alignment-1)&~(alignment-1);
        if(rounded>0xfffffffffffff000ull)return E_INVALIDARG;
        uint64_t gem_flags=AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
        switch(access){
        case AllocationAccess::GpuOnly:
        case AllocationAccess::CpuCached:
            break;
        case AllocationAccess::CpuWriteCombined:
            gem_flags|=AMDGPU_GEM_CREATE_CPU_GTT_USWC;
            break;
        default:return E_INVALIDARG;
        }
        blob.magic=BC250_UMD_ALLOC_MAGIC;
        blob.version=BC250_UMD_ALLOC_VERSION_CACHE_POLICY;blob.size=sizeof(blob);
        blob.flags=BC250_UMD_A_SHARED;
        blob.alloc_size=rounded;blob.phys_alignment=alignment;
        blob.preferred_heap=AMDGPU_GEM_DOMAIN_GTT;blob.gem_flags=gem_flags;blob.va_size=rounded;
        info.pPrivateDriverData=&blob;info.PrivateDriverDataSize=sizeof(blob);
        args.hResource=runtimeOwner;args.NumAllocations=1;args.pAllocationInfo=&info;
        held=rounded;
        return S_OK;
    }
    // BD-453: committed cross-adapter ROW_MAJOR 2D texture with a cross-adapter displayable format.
    // Writes 32-byte LB7A v1 + 64-byte E26R v3 with Shared=1 and Access=BC250_SURFACE_RESOURCE_CROSS_ADAPTER
    // so KMD places it aperture-only with CpuVisible=1, CpuVisibleOnDemand=0, AccessedPhysically=0.
    static bool cross_adapter_d3dddi_format(uint32_t dxgiFormat,uint32_t* d3dddi,uint32_t* bpp) noexcept {
        switch(dxgiFormat){
        case DXGI_FORMAT_A8_UNORM:
            *d3dddi=AMDGPU_WDDM_D3DDDI_A8;*bpp=1;return true;
        case DXGI_FORMAT_B5G6R5_UNORM:
            *d3dddi=BC250_FORMAT_R5G6B5;*bpp=2;return true;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            *d3dddi=AMDGPU_WDDM_D3DDDI_A8R8G8B8;*bpp=4;return true;
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            *d3dddi=AMDGPU_WDDM_D3DDDI_X8R8G8B8;*bpp=4;return true;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            *d3dddi=AMDGPU_WDDM_D3DDDI_A8B8G8R8;*bpp=4;return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            *d3dddi=AMDGPU_WDDM_D3DDDI_A2B10G10R10;*bpp=4;return true;
        case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
            *d3dddi=BC250_FORMAT_A2B10G10R10_XR_BIAS;*bpp=4;return true;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            *d3dddi=AMDGPU_WDDM_D3DDDI_A16B16G16R16F;*bpp=8;return true;
        default:
            return false;
        }
    }
    HRESULT prepare_cross_adapter_surface(uint32_t width,uint32_t height,uint32_t pitch,uint32_t dxgiFormat,
                                          uint64_t size,HANDLE runtimeOwner=nullptr) noexcept {
        blob={};surface={};resource={};texture={};engine_record={};info={};args={};held=0;
        uint32_t d3dddi=0,bpp=0;
        if(!cross_adapter_d3dddi_format(dxgiFormat,&d3dddi,&bpp))return E_NOTIMPL;
        if(!width || width>BC250_CROSS_ADAPTER_MAX_EXTENT || !height || height>BC250_CROSS_ADAPTER_MAX_EXTENT)
            return E_INVALIDARG;
        if(!pitch || (pitch&(BC250_CROSS_ADAPTER_PITCH_ALIGN-1)) || (pitch%bpp))return E_INVALIDARG;
        if(uint64_t(width)*bpp>pitch)return E_INVALIDARG;
        const uint64_t h4=(uint64_t(height)+(BC250_CROSS_ADAPTER_HEIGHT_ALIGN-1))&~uint64_t(BC250_CROSS_ADAPTER_HEIGHT_ALIGN-1);
        if(!size || (size&4095) || size>0xfffff000ull || size<uint64_t(pitch)*h4)return E_INVALIDARG;
        BC250_SURFACE_RESOURCE_PRIVATE r{};
        if(Bc250SharedSurfaceResourceEncode(dxgiFormat,width,height,0,0,1,
                                            BC250_SURFACE_RESOURCE_CROSS_ADAPTER,&r)!=BC250_SHARED_SURFACE_OK)
            return E_INVALIDARG;
        surface.magic=kLb7aMagic;surface.version=1;
        surface.width=width;surface.height=height;surface.pitch=pitch;
        surface.format=d3dddi;surface.size=size;
        texture=r;
        info.pPrivateDriverData=&surface;info.PrivateDriverDataSize=sizeof(surface);
        info.Flags=D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
        info.VidPnSourceId=0;
        args.pPrivateDriverData=&texture;args.PrivateDriverDataSize=sizeof(texture);
        args.hResource=runtimeOwner;args.NumAllocations=1;args.pAllocationInfo=&info;
        held=size;
        return S_OK;
    }
};
}
