// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// WDDM 2.0 D3D11 interface of an FL12 adapter: negotiation, the device and DXGI 1.4 tables, the sparse
// policy's hold on FL12, and the converting and tiled entries on an owner without an engine (no GPU).
#include "ddi-wddm2.h"
#include "ddi-wddm22.h"
#include "ddi-table.h"
#include "ddi-dxgi-table.h"
#include "ddi-adapter.h"
#include "ddi-negotiation.h"
#include "ddi-experiment.h"
#include "adapter-identity.h"
#include "ddi-srv.h"
#include "ddi-rtv.h"
#include "ddi-uav.h"
#include "ddi-query.h"
#include "ddi-format.h"
#include "ddi-direct-flip.h"
#include "ddi-flip-log.h"
#include <cstdarg>
#include "ddi-resource.h"
#include "ddi-map.h"
#include "engine-abi.h"
#include "log-lines-test.h"
#include "memory-budget.h"
#include "scanout-primary.h"
#include "../../kmd/scanout_admit.h"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>
using namespace bc250::umd;
// The line is flushed before the abort: a redirected stdout is fully buffered, and a lost message
// turns a one-line failure into a debugger session.
#define CHECK(x) do { if(!(x)) { std::printf("FAIL wddm2 line %d\n",__LINE__);std::fflush(stdout);std::abort(); } } while(0)
#if defined(BC250_TEST_FLIP_LOG)
namespace bc250::umd::flip_sink {
static bool active;
static ULONGLONG tick;
static unsigned writes;
static char line[1024];
bool enabled() noexcept { return active; }
ULONGLONG now() noexcept { return tick; }
void print(const char *format,...) noexcept {
    va_list args;
    va_start(args,format);
    const int n=std::vsnprintf(line,sizeof(line),format,args);
    va_end(args);
    CHECK(active && n>0 && size_t(n)<sizeof(line));
    ++writes;
}
}
#endif
namespace {
unsigned reported; HRESULT lastReported;
void APIENTRY count_error(D3D10DDI_HRTCORELAYER,HRESULT hr) { ++reported; lastReported=hr; }
int adapterIdentity;
// The scan-out trailer the fake writes: the source mode of the moment, as a kernel driver with display modes
// publishes it. scanout_primary() moves it between creates, and counts the queries.
UINT trailerWidth=1920,trailerHeight=1200,trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
bool trailerFail;
unsigned adapterQueries;
HRESULT APIENTRY adapter_query(HANDLE,const D3DDDICB_QUERYADAPTERINFO *args) {
    // The kernel driver writes an optional trailer only when all of it fits, so the asked-for size is the
    // whole contract between the two halves. This stands in for a driver that writes the last trailer the
    // contract defines: the check above refuses a buffer the write below would overrun.
    CHECK(args && args->PrivateDriverDataSize==BC250_SCANOUT_CAPS_TOTAL);
    ++adapterQueries;
    if (trailerFail) return E_FAIL;
    bc250_adapter_identity identity{BC250_ADAPTER_IDENTITY_MAGIC,BC250_ADAPTER_IDENTITY_VERSION,
        sizeof(bc250_adapter_identity),77,0,0};
    std::memcpy(static_cast<unsigned char *>(args->pPrivateDriverData)+BC250_ADAPTER_IDENTITY_OFFSET,&identity,sizeof(identity));
    bc250_scanout_caps scanout{BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,
        sizeof(bc250_scanout_caps),trailerFlags,trailerWidth,trailerHeight};
    std::memcpy(static_cast<unsigned char *>(args->pPrivateDriverData)+BC250_SCANOUT_CAPS_OFFSET,&scanout,sizeof(scanout));
    return S_OK;
}
// The compositor's desktop-route record of the moment, in place of the session's record, which only dwm.exe
// writes. scanout_primary() moves the route between creates and counts the reads.
unsigned desktopRoute=BC250_DESKTOP_ROUTE_GPU,desktopStatus=BC250_DESKTOP_ROUTE_READ_OK,desktopReads;
unsigned desktop_double(bc250_desktop_route *record) noexcept {
    ++desktopReads;
    if (desktopStatus!=BC250_DESKTOP_ROUTE_READ_OK) { *record={}; return desktopStatus; }
    *record=bc250_desktop_route{BC250_DESKTOP_ROUTE_MAGIC,BC250_DESKTOP_ROUTE_VERSION,BC250_DESKTOP_ROUTE_BYTES,
        desktopRoute,77,0,1,0};
    return BC250_DESKTOP_ROUTE_READ_OK;
}
bool policySparse; HRESULT policyResult; UINT64 policyLuid;
HRESULT policy(UINT64 luid,bool &sparse,D3DKMT_HANDLE &unresolved) noexcept {
    policyLuid=luid; sparse=policySparse; unresolved=0; return policyResult;
}
AdapterCaps fl12_1_caps() {
    AdapterCaps caps{}; caps.maximum=D3D_FEATURE_LEVEL_12_1;
    caps.doubles.DoublePrecisionFloatShaderOps=TRUE;
    caps.compute.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x=TRUE;
    caps.options.OutputMergerLogicOp=TRUE;
    caps.options2.TiledResourcesTier=D3D11_TILED_RESOURCES_TIER_2;
    caps.options2.TypedUAVLoadAdditionalFormats=TRUE;caps.options2.ROVsSupported=TRUE;
    caps.options2.ConservativeRasterizationTier=D3D11_CONSERVATIVE_RASTERIZATION_TIER_1;
    caps.options3.VPAndRTArrayIndexFromAnyShaderFeedingRasterizer=TRUE;
    return caps;
}
UINT flags_for(UINT pipeline) {
    return ((pipeline&7)<<D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT)|
        ((pipeline&24)<<D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT2);
}
void negotiation() {
    // The WDDM 2.0 table as the newest offer: the shell without the WDDM 2.2 interface, which withholds the WDDM 2.9
    // interface too (ddi-wddm22-test.cpp takes the other value of the switch).
    const DdiLevel newest=newest_ddi_level({D3D_FEATURE_LEVEL_12_1,true,KMT_DRIVERVERSION_WDDM_3_0,false,true});
    CHECK(newest==DdiLevel::wddm2_0);
    UINT32 count=0; UINT64 versions[3]={1,2,3};
    CHECK(supported_ddi_versions(newest,&count,nullptr)==S_OK && count==2);
    count=1;
    CHECK(supported_ddi_versions(newest,&count,versions)==HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) &&
          count==1 && versions[0]==1);
    count=3;
    CHECK(supported_ddi_versions(newest,&count,versions)==S_OK && count==2 &&
          versions[0]==D3D11_1_DDI_SUPPORTED && versions[1]==D3DWDDM2_0_DDI_SUPPORTED && versions[2]==3);
    // An FL12 adapter whose KMD is below WDDM 2.2, or whose version is unknown, keeps WDDM 2.0 as its newest offer.
    CHECK(newest_ddi_level({D3D_FEATURE_LEVEL_12_0,true,KMT_DRIVERVERSION_WDDM_2_1,true,true})==DdiLevel::wddm2_0);
    CHECK(newest_ddi_level({D3D_FEATURE_LEVEL_12_1,false,KMT_DRIVERVERSION_WDDM_3_0,true,true})==DdiLevel::wddm2_0);
    DdiLevel asked=DdiLevel::d3d11_1;
    CHECK(level_of(D3DWDDM2_0_DDI_INTERFACE_VERSION,UINT(D3DWDDM2_0_DDI_BUILD_VERSION)<<16,asked) &&
          asked==DdiLevel::wddm2_0);
    CHECK(!level_of(D3DWDDM2_0_DDI_INTERFACE_VERSION,UINT(D3DWDDM2_0_DDI_BUILD_VERSION-1)<<16,asked));
    CHECK(!level_of(D3D11_1_DDI_INTERFACE_VERSION,UINT(D3DWDDM2_0_DDI_BUILD_VERSION)<<16,asked));
    CHECK(level_of(D3D11_1_DDI_INTERFACE_VERSION,UINT(D3D11_1_DDI_BUILD_VERSION)<<16,asked) && asked==DdiLevel::d3d11_1);
    const D3D_FEATURE_LEVEL expected[]={D3D_FEATURE_LEVEL_10_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_9_1,D3D_FEATURE_LEVEL_9_1,D3D_FEATURE_LEVEL_9_1,
        D3D_FEATURE_LEVEL_12_0,D3D_FEATURE_LEVEL_12_1};
    for (UINT pipeline=0;pipeline<32;++pipeline) {
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_9_1;
        const HRESULT at2=requested_feature_level(flags_for(pipeline),level,D3DWDDM2_0_DDI_INTERFACE_VERSION);
        const bool valid=pipeline<9 && expected[pipeline]!=D3D_FEATURE_LEVEL_9_1;
        CHECK(valid ? at2==S_OK && level==expected[pipeline] : at2==E_INVALIDARG && level==D3D_FEATURE_LEVEL_9_1);
        level=D3D_FEATURE_LEVEL_9_1;
        const HRESULT at1=requested_feature_level(flags_for(pipeline),level);
        CHECK(pipeline<4 ? at1==S_OK : at1==E_INVALIDARG);
    }
}
// M15.14: the rule behind pfnCheckDirectFlipSupport, and the table entry that resolves the handles.
void ready_primary(RuntimeSurface &s,DXGI_FORMAT format,UINT width,UINT height,UINT pitch,UINT source) {
    s.phase=SurfacePhase::ready; s.allocation.allocation=0x1000+source;
    s.primary=true; s.vidpn_source=source; s.scanout=true;
    s.desc.Format=format; s.desc.Width=width; s.desc.Height=height; s.pitch=pitch;
}
#if defined(BC250_TEST_FLIP_LOG)
// Run the real table entry and destroy path with a private clock and output buffer.
void direct_flip_log() {
    namespace sink=bc250::umd::flip_sink;
    const auto table=make_wddm2_0_device_table();
    DdiDeviceHandle storage{new DeviceOwner};
    D3D10DDI_HDEVICE device{}; device.pDrvPrivate=&storage;
    RuntimeSurface a,b;
    ready_primary(a,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
    ready_primary(b,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
    b.allocation.allocation=0x2000;
    b.primary=false;
    DdiResource ra{},rb{}; ra.runtime_surface=&a; rb.runtime_surface=&b;
    D3D10DDI_HRESOURCE ha{},hb{}; ha.pDrvPrivate=&ra; hb.pDrvPrivate=&rb;
    auto ask=[&](UINT flags) {
        BOOL answer=TRUE;
        table.pfnCheckDirectFlipSupport(device,ha,hb,flags,&answer);
        CHECK(answer==FALSE);
    };
    sink::active=false;
    sink::tick=0;
    sink::writes=0;
    ask(0);
    CHECK(!sink::writes && !bc250front::FlipLogTotals(&storage.owner->flip_log()).calls);
    sink::active=true;
    ask(0);
    CHECK(sink::writes==1 && std::strstr(sink::line,"d3d11 check_direct_flip call=1 ") &&
          std::strstr(sink::line,"answer=0 rule=primary "));
    ask(0);
    CHECK(sink::writes==1);
    // Keep the rule fixed. Only the flag changes the key.
    for (unsigned i=1;i<=256;++i) ask(i%2 ? D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE : 0);
    CHECK(sink::writes==256);
    sink::tick=29999;
    ask(0);
    CHECK(sink::writes==256);
    sink::tick=30000;
    ask(0);
    const char totals[]="calls=260 true=0 false=260 immediate=128 lines=256 unchanged=3 suppressed=1 rules=primary:260";
    CHECK(sink::writes==257 && std::strstr(sink::line,"d3d11 check_direct_flip summary ") &&
          std::strstr(sink::line," at=periodic ") && std::strstr(sink::line,totals));
    // A caller can arrive late with a sample older than the last periodic summary.
    sink::tick=29999;
    ask(0);
    CHECK(sink::writes==257);
    table.pfnDestroyDevice(device);
    const char finalTotals[]="calls=261 true=0 false=261 immediate=128 lines=256 unchanged=4 suppressed=1 rules=primary:261";
    CHECK(!storage.owner && sink::writes==258 && std::strstr(sink::line," at=destroy ") &&
          std::strstr(sink::line,finalTotals));
    sink::active=false;
    std::puts("Direct flip log: 256 changes, periodic and destroy totals passed");
}
#endif
void direct_flip_rule() {
    RuntimeSurface front,back;
    ready_primary(front,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
    ready_primary(back,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
    back.allocation.allocation=0x2000;
    // Two 8-bit primaries of one source, identical layout: the one case that may flip.
    CHECK(direct_flip_supported(&front,&back) && direct_flip_supported(&back,&front));
    CHECK(direct_flip_reason(&front,&back)==BC250_DIRECT_FLIP_OK);
    CHECK(direct_flip_reason(&front,&front)==BC250_DIRECT_FLIP_HANDLE);
    back.primary=false;
    CHECK(direct_flip_reason(&front,&back)==BC250_DIRECT_FLIP_PRIMARY);
    back.primary=true;
    // The same buffer is not a flip, and a missing surface is not one either.
    CHECK(!direct_flip_supported(&front,&front) && !direct_flip_supported(&front,nullptr) &&
          !direct_flip_supported(nullptr,&back) && !direct_flip_supported(nullptr,nullptr));
    // Every single difference refuses: phase, storage, primary, source, geometry, pitch.
    const auto has_rule=[&](bc250_direct_flip_refusal rule,auto &&mutate) {
        RuntimeSurface a,b; ready_primary(a,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
        ready_primary(b,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0); b.allocation.allocation=0x2000;
        mutate(a,b);
        const auto reverse=rule==BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE ? BC250_DIRECT_FLIP_CLIENT_SCANNABLE : rule;
        const bool ok=rule==BC250_DIRECT_FLIP_OK;
        return direct_flip_reason(&a,&b)==rule && direct_flip_reason(&b,&a)==reverse &&
               direct_flip_supported(&a,&b)==ok && direct_flip_supported(&b,&a)==ok;
    };
    CHECK(has_rule(BC250_DIRECT_FLIP_RECORD,[](RuntimeSurface &,RuntimeSurface &b) { b.phase=SurfacePhase::paging; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_RECORD,[](RuntimeSurface &,RuntimeSurface &b) { b.phase=SurfacePhase::quarantined; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_RECORD,[](RuntimeSurface &,RuntimeSurface &b) { b.allocation.allocation=0; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_PRIMARY,[](RuntimeSurface &,RuntimeSurface &b) { b.primary=false; }));
    // The scan-out bit of the resource record. This is the clause that keeps the shell's answer FALSE
    // while its primaries are still aperture-resident: an aperture address is one the display core
    // cannot read and SetVidPnSourceAddress refuses, and by then the runtime has skipped the copy.
    CHECK(has_rule(BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE,[](RuntimeSurface &,RuntimeSurface &b) { b.scanout=false; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_CLIENT_SCANNABLE,[](RuntimeSurface &a,RuntimeSurface &b) { a.scanout=false; b.scanout=false; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_VIDPN_SOURCE,[](RuntimeSurface &,RuntimeSurface &b) { b.vidpn_source=1; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_OK,[](RuntimeSurface &a,RuntimeSurface &b) { a.vidpn_source=1; b.vidpn_source=1; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_VIDPN_SOURCE,[](RuntimeSurface &a,RuntimeSurface &b) {
        a.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED; b.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
    }));
    CHECK(has_rule(BC250_DIRECT_FLIP_VIDPN_SOURCE,[](RuntimeSurface &,RuntimeSurface &b) {
        b.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
    }));
    CHECK(has_rule(BC250_DIRECT_FLIP_GEOMETRY,[](RuntimeSurface &,RuntimeSurface &b) { b.desc.Width=1280; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_GEOMETRY,[](RuntimeSurface &,RuntimeSurface &b) { b.desc.Height=1080; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_PITCH,[](RuntimeSurface &,RuntimeSurface &b) { b.pitch=5120; }));
    CHECK(has_rule(BC250_DIRECT_FLIP_PITCH_UNKNOWN,[](RuntimeSurface &a,RuntimeSurface &b) { a.pitch=0; b.pitch=0; }));
    // A format difference refuses even between two scan-out rows: BGRA8 and X8 are not one mode.
    CHECK(has_rule(BC250_DIRECT_FLIP_FORMAT,[](RuntimeSurface &,RuntimeSurface &b) { b.desc.Format=DXGI_FORMAT_B8G8R8X8_UNORM; }));
    // The sRGB view of the same storage row is the same scan-out row.
    CHECK(has_rule(BC250_DIRECT_FLIP_OK,[](RuntimeSurface &,RuntimeSurface &b) { b.desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; }));
    // The composed-only rows are never candidates, so an FP16 swap chain keeps its copy (HDR-ready
    // Present architecture), and so does a format outside the table. RGBA8 and
    // RGB10A2 are SCANOUT_PRIMARY rows from 0.7.216.20, but without the trailer's PLANE_FORMATS flag,
    // which this shell does not read, bc250_scanout_format_admitted refuses them as well.
    for (auto format:{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,
                      DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_A8_UNORM,DXGI_FORMAT_R32G32B32A32_FLOAT}) {
        RuntimeSurface a,b; ready_primary(a,format,1920,1200,7680,0);
        ready_primary(b,format,1920,1200,7680,0); b.allocation.allocation=0x2000;
        CHECK(!direct_flip_supported(&a,&b));
    }
    // The flag is the only difference: with it, the same lookup admits RGBA8 and still not FP16. The 10-bit
    // row needs the kernel driver's word that the committed mode is 10-bit as well (BD-224).
    CHECK(runtime_scanout_format(DXGI_FORMAT_R8G8B8A8_UNORM,BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
          runtime_scanout_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
          !runtime_scanout_format(DXGI_FORMAT_R10G10B10A2_UNORM,BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
          !runtime_scanout_format(DXGI_FORMAT_R10G10B10A2_UNORM,BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT) &&
          runtime_scanout_format(DXGI_FORMAT_R10G10B10A2_UNORM,
                                 BC250_SCANOUT_CAPS_PLANE_FORMATS|BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT) &&
          !runtime_scanout_format(DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  BC250_SCANOUT_CAPS_PLANE_FORMATS|BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT) &&
          !runtime_scanout_format(DXGI_FORMAT_R16G16B16A16_FLOAT,BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
          !runtime_scanout_format(DXGI_FORMAT_R8G8B8A8_UNORM) &&
          runtime_scanout_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB));
    // The table entry answers from the resources' surfaces, and a resource without one refuses.
    const auto t=make_wddm2_0_device_table();
    CHECK(t.pfnCheckDirectFlipSupport);
    DdiResource a{},b{}; a.runtime_surface=&front; b.runtime_surface=&back;
    D3D10DDI_HDEVICE device{}; D3D10DDI_HRESOURCE ha{},hb{};
    ha.pDrvPrivate=&a; hb.pDrvPrivate=&b;
    BOOL supported=FALSE;
    t.pfnCheckDirectFlipSupport(device,ha,hb,0,&supported); CHECK(supported==TRUE);
    supported=FALSE;
    t.pfnCheckDirectFlipSupport(device,ha,hb,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE,&supported);
    CHECK(supported==TRUE);
    DdiResource plain{}; D3D10DDI_HRESOURCE hplain{}; hplain.pDrvPrivate=&plain;
    supported=TRUE; t.pfnCheckDirectFlipSupport(device,ha,hplain,0,&supported); CHECK(supported==FALSE);
    supported=TRUE; t.pfnCheckDirectFlipSupport(device,ha,{},0,&supported); CHECK(supported==FALSE);
    t.pfnCheckDirectFlipSupport(device,ha,hb,0,nullptr); // No output pointer: nothing is written.
    // What a surface built the way the shipped shell builds one answers today: decode_create_resource
    // writes PRIMARY and never SCANOUT, so a pair of this shell's own primaries is refused, which is
    // the pre-M15.14 answer. The day the bit is written, this is the check that has to change -
    // together with the placement, and not before it.
    {
        RuntimeSurface shipped,shipped2;
        ready_primary(shipped,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
        ready_primary(shipped2,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0);
        shipped2.allocation.allocation=0x2000;
        BC250_SURFACE_RESOURCE_PRIVATE record{};
        record.Access=BC250_SURFACE_RESOURCE_PRIMARY;      // ddi-resource.cpp's own value for a primary
        shipped.scanout=shipped2.scanout=(record.Access&BC250_SURFACE_RESOURCE_SCANOUT)!=0;
        CHECK(!direct_flip_supported(&shipped,&shipped2));
        record.Access|=BC250_SURFACE_RESOURCE_SCANOUT;     // and what the next increment must write
        shipped.scanout=shipped2.scanout=(record.Access&BC250_SURFACE_RESOURCE_SCANOUT)!=0;
        CHECK(direct_flip_supported(&shipped,&shipped2));
    }
}
// BD-071: the plane slice of a WDDM 2.0 view argument must reach the engine. A planar resource (NV12
// and the other video formats) is viewed one plane at a time, and the runtime names the plane next to
// the view format: plane 0 with R8_UNORM is the luma of an NV12 texture, plane 1 with R8G8_UNORM its
// chroma. The three create entries may report only E_OUTOFMEMORY or D3DDDIERR_DEVICEREMOVED, so a
// refusal here costs the device, and the encoder input lost it on every NV12 chroma view. Both halves
// are pure functions, so the whole path is checkable without an engine: the DDI argument becomes the
// D3D11.1 argument plus the plane, and the plane becomes DESC1.PlaneSlice for the engine.
void planar_views() {
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW srv{};
    srv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; srv.Format=DXGI_FORMAT_R8G8_UNORM;
    srv.Tex2D={0,0,1,1,1}; // MostDetailedMip, FirstArraySlice, MipLevels, ArraySize, PlaneSlice
    D3D11DDIARG_CREATESHADERRESOURCEVIEW srv11{}; UINT plane=7;
    convert_wddm2_srv(srv,srv11,plane);
    CHECK(plane==1 && srv11.ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D &&
          srv11.Format==DXGI_FORMAT_R8G8_UNORM && srv11.Tex2D.MipLevels==1 && srv11.Tex2D.ArraySize==1);
    D3D11_SHADER_RESOURCE_VIEW_DESC1 view{};
    CHECK(convert_srv(srv11,1,1,plane,view)==S_OK && view.Format==DXGI_FORMAT_R8G8_UNORM &&
          view.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D && view.Texture2D.PlaneSlice==1 &&
          view.Texture2D.MipLevels==1);
    // The luma plane of the same texture: plane 0 is not a special case, only the common one.
    srv.Tex2D.PlaneSlice=0; srv.Format=DXGI_FORMAT_R8_UNORM;
    convert_wddm2_srv(srv,srv11,plane);
    CHECK(!plane && convert_srv(srv11,1,1,plane,view)==S_OK && !view.Texture2D.PlaneSlice &&
          view.Format==DXGI_FORMAT_R8_UNORM);
    // An array of planar textures keeps the plane next to the array range.
    srv.Tex2D={0,1,1,2,1}; srv.Format=DXGI_FORMAT_R8G8_UNORM;
    convert_wddm2_srv(srv,srv11,plane);
    CHECK(plane==1 && convert_srv(srv11,3,1,plane,view)==S_OK &&
          view.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY && view.Texture2DArray.PlaneSlice==1 &&
          view.Texture2DArray.FirstArraySlice==1 && view.Texture2DArray.ArraySize==2);
    // No other view dimension has a plane field, so no plane leaves such an argument, and a plane
    // the runtime cannot have sent is refused before the engine sees it.
    srv.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; srv.BufferEx.FirstElement=0; srv.BufferEx.NumElements=4; srv.BufferEx.Flags=0;
    convert_wddm2_srv(srv,srv11,plane);
    CHECK(!plane && convert_srv(srv11,1,1,1,view)==E_INVALIDARG);
    // A planar resource is never multisampled, and a multisampled view has no plane field.
    srv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; srv.Tex2D={0,0,1,1,1};
    convert_wddm2_srv(srv,srv11,plane);
    CHECK(plane==1 && convert_srv(srv11,1,4,plane,view)==E_INVALIDARG);

    D3DWDDM2_0DDIARG_CREATERENDERTARGETVIEW rtv{};
    rtv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; rtv.Format=DXGI_FORMAT_R8G8_UNORM;
    rtv.Tex2D={0,0,1,1}; // MipSlice, FirstArraySlice, ArraySize, PlaneSlice
    D3D10DDIARG_CREATERENDERTARGETVIEW rtv11{}; plane=7;
    convert_wddm2_rtv(rtv,rtv11,plane);
    D3D11_RENDER_TARGET_VIEW_DESC1 target{};
    CHECK(plane==1 && rtv11.Format==DXGI_FORMAT_R8G8_UNORM && convert_rtv(rtv11,1,1,plane,target)==S_OK &&
          target.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D && target.Texture2D.PlaneSlice==1);
    CHECK(convert_rtv(rtv11,4,1,plane,target)==S_OK &&
          target.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY && target.Texture2DArray.PlaneSlice==1);
    rtv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D; rtv.Tex3D={0,0,1};
    convert_wddm2_rtv(rtv,rtv11,plane);
    CHECK(!plane && convert_rtv(rtv11,1,1,1,target)==E_INVALIDARG);

    D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW uav{};
    uav.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; uav.Format=DXGI_FORMAT_R8G8_UNORM;
    uav.Tex2D={0,0,1,1}; // MipSlice, FirstArraySlice, ArraySize, PlaneSlice
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uav11{}; plane=7;
    convert_wddm2_uav(uav,uav11,plane);
    D3D11_UNORDERED_ACCESS_VIEW_DESC1 access{};
    CHECK(plane==1 && uav11.Format==DXGI_FORMAT_R8G8_UNORM && convert_uav(uav11,1,1,plane,access)==S_OK &&
          access.ViewDimension==D3D11_UAV_DIMENSION_TEXTURE2D && access.Texture2D.PlaneSlice==1);
    CHECK(convert_uav(uav11,4,1,plane,access)==S_OK &&
          access.ViewDimension==D3D11_UAV_DIMENSION_TEXTURE2DARRAY && access.Texture2DArray.PlaneSlice==1);
    uav.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; uav.Buffer={0,4,0};
    convert_wddm2_uav(uav,uav11,plane);
    CHECK(!plane && convert_uav(uav11,1,1,1,access)==E_INVALIDARG);
}
// The other table. A D3D11.1 create argument has no plane field, so the view format is the only thing
// that can name a chroma plane there, and the engine derives the plane from it. The plan carries that
// decision: ddi_plane_from_view_format produces the legacy description, which has no plane field, and
// the engine entry that reads it derives the plane. Sending plane 0 instead would refuse every planar
// view on that table and cost the device there, which is BD-071 moved one table across.
void plane_from_view_format() {
    D3D11DDIARG_CREATESHADERRESOURCEVIEW srv{};
    srv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; srv.Format=DXGI_FORMAT_R8G8_UNORM;
    srv.Tex2D={0,0,1,1}; // MostDetailedMip, FirstArraySlice, MipLevels, ArraySize
    SrvRequest request{};
    CHECK(plan_srv(srv,1,1,ddi_plane_from_view_format,request)==S_OK && request.derive_plane &&
          request.legacy.Format==DXGI_FORMAT_R8G8_UNORM &&
          request.legacy.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D &&
          request.legacy.Texture2D.MipLevels==1 && !request.legacy.Texture2D.MostDetailedMip);
    // A named plane keeps the D3D11.1 description with the plane in it, and derives nothing.
    CHECK(plan_srv(srv,1,1,1,request)==S_OK && !request.derive_plane &&
          request.desc1.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D &&
          request.desc1.Texture2D.PlaneSlice==1);
    CHECK(plan_srv(srv,1,1,0,request)==S_OK && !request.derive_plane && !request.desc1.Texture2D.PlaneSlice);
    // An array view and a multisampled view travel the same way, and the array range survives.
    srv.Tex2D={0,1,1,2};
    CHECK(plan_srv(srv,3,1,ddi_plane_from_view_format,request)==S_OK && request.derive_plane &&
          request.legacy.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY &&
          request.legacy.Texture2DArray.FirstArraySlice==1 && request.legacy.Texture2DArray.ArraySize==2);
    srv.Tex2D={0,0,1,1};
    CHECK(plan_srv(srv,1,4,ddi_plane_from_view_format,request)==S_OK && request.derive_plane &&
          request.legacy.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DMS);
    // A buffer view has no plane field in either description, and the derive request still works.
    srv.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; srv.BufferEx.FirstElement=2; srv.BufferEx.NumElements=4; srv.BufferEx.Flags=D3D11_DDI_BUFFEREX_SRV_FLAG_RAW;
    CHECK(plan_srv(srv,1,1,ddi_plane_from_view_format,request)==S_OK && request.derive_plane &&
          request.legacy.ViewDimension==D3D11_SRV_DIMENSION_BUFFEREX &&
          request.legacy.BufferEx.FirstElement==2 && request.legacy.BufferEx.NumElements==4 &&
          request.legacy.BufferEx.Flags==UINT(D3D11_BUFFEREX_SRV_FLAG_RAW));
    // A refusal is still a refusal, whoever names the plane.
    srv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; srv.Tex2D={0,0,1,0};
    CHECK(plan_srv(srv,1,1,ddi_plane_from_view_format,request)==E_INVALIDARG);

    D3D10DDIARG_CREATERENDERTARGETVIEW rtv{};
    rtv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; rtv.Format=DXGI_FORMAT_R8G8_UNORM;
    rtv.Tex2D={2,0,1}; // MipSlice, FirstArraySlice, ArraySize
    RtvRequest target{};
    CHECK(plan_rtv(rtv,1,1,ddi_plane_from_view_format,target)==S_OK && target.derive_plane &&
          target.legacy.Format==DXGI_FORMAT_R8G8_UNORM &&
          target.legacy.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D && target.legacy.Texture2D.MipSlice==2);
    CHECK(plan_rtv(rtv,1,1,1,target)==S_OK && !target.derive_plane && target.desc1.Texture2D.PlaneSlice==1);
    CHECK(plan_rtv(rtv,4,1,ddi_plane_from_view_format,target)==S_OK && target.derive_plane &&
          target.legacy.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY &&
          target.legacy.Texture2DArray.MipSlice==2 && target.legacy.Texture2DArray.ArraySize==1);
    rtv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D; rtv.Tex3D={1,2,3};
    CHECK(plan_rtv(rtv,1,1,ddi_plane_from_view_format,target)==S_OK && target.derive_plane &&
          target.legacy.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE3D &&
          target.legacy.Texture3D.MipSlice==1 && target.legacy.Texture3D.FirstWSlice==2 &&
          target.legacy.Texture3D.WSize==3);

    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uav{};
    uav.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D; uav.Format=DXGI_FORMAT_R8G8_UNORM;
    uav.Tex2D={3,0,1}; // MipSlice, FirstArraySlice, ArraySize
    UavRequest access{};
    CHECK(plan_uav(uav,1,1,ddi_plane_from_view_format,access)==S_OK && access.derive_plane &&
          access.legacy.Format==DXGI_FORMAT_R8G8_UNORM &&
          access.legacy.ViewDimension==D3D11_UAV_DIMENSION_TEXTURE2D && access.legacy.Texture2D.MipSlice==3);
    CHECK(plan_uav(uav,1,1,1,access)==S_OK && !access.derive_plane && access.desc1.Texture2D.PlaneSlice==1);
    uav.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
    uav.Buffer={1,5,D3D11_DDI_BUFFER_UAV_FLAG_COUNTER};
    CHECK(plan_uav(uav,1,1,ddi_plane_from_view_format,access)==S_OK && access.derive_plane &&
          access.legacy.ViewDimension==D3D11_UAV_DIMENSION_BUFFER &&
          access.legacy.Buffer.FirstElement==1 && access.legacy.Buffer.NumElements==5 &&
          access.legacy.Buffer.Flags==UINT(D3D11_BUFFER_UAV_FLAG_COUNTER));
}
void device_table() {
    const auto t=make_wddm2_0_device_table();
    const auto b=make_render_device_table();
    const size_t retyped[]={offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnFlush),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnRelocateDeviceFuncs),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateResource),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCalcPrivateShaderResourceViewSize),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateShaderResourceView),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCalcPrivateRenderTargetViewSize),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateRenderTargetView),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCalcPrivateRasterizerStateSize),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateRasterizerState),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCalcPrivateQuerySize),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateQuery),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCalcPrivateUnorderedAccessViewSize),offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCreateUnorderedAccessView),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCheckFormatSupport),
        offsetof(D3DWDDM2_0DDI_DEVICEFUNCS,pfnCheckMultisampleQualityLevels)};
    void *slots[sizeof(t)/sizeof(void *)]; std::memcpy(slots,&t,sizeof(t));
    void *baseSlots[sizeof(b)/sizeof(void *)]; std::memcpy(baseSlots,&b,sizeof(b));
    unsigned changed=0,appended=0;
    for (size_t i=0;i<sizeof(t)/sizeof(void *);++i) {
        bool isRetyped=false;
        for (auto offset:retyped) isRetyped|=offset==i*sizeof(void *);
        if (i>=sizeof(b)/sizeof(void *)) { CHECK(slots[i]); ++appended; }
        else if (isRetyped) { CHECK(slots[i] && slots[i]!=baseSlots[i]); ++changed; }
        else CHECK(slots[i]==baseSlots[i]);
    }
    CHECK(changed==15 && appended==13);
    CHECK(t.pfnCheckFormatSupport && t.pfnCheckFormatSupport!=b.pfnCheckFormatSupport);
    CHECK(t.pfnCreateResource && t.pfnCreateResource!=b.pfnCreateResource);
    // Every entry the D3D11.1 table fills is filled here too, and the WDDM 2.0 relocation rebuilds this table.
    D3DWDDM2_0DDI_DEVICEFUNCS moved{}; std::memset(&moved,0xA5,sizeof(moved));
    DeviceOwner owner; owner.runtime().UMCallbacks.pfnSetErrorCb=count_error;
    DdiDeviceHandle storage{&owner}; D3D10DDI_HDEVICE h{}; h.pDrvPrivate=&storage;
    t.pfnRelocateDeviceFuncs(h,&moved);
    CHECK(!std::memcmp(&moved,&t,sizeof(t)) && !owner.runtime().domain.entered());

    // No engine behind this owner: every entry reports once and changes nothing else.
    reported=0;
    CHECK(!t.pfnFlush(h,0,0) && reported==1);
    CHECK(!t.pfnFlush(h,16,0) && reported==2);
    DdiShaderResourceView view{reinterpret_cast<ID3D11ShaderResourceView *>(1)};
    D3D10DDI_HSHADERRESOURCEVIEW viewHandle{}; viewHandle.pDrvPrivate=&view;
    D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW srv{}; srv.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    srv.Tex2D.ArraySize=1; srv.Tex2D.MipLevels=1; srv.Tex2D.PlaneSlice=1;
    CHECK(t.pfnCalcPrivateShaderResourceViewSize(h,&srv)==sizeof(DdiShaderResourceView));
    t.pfnCreateShaderResourceView(h,&srv,viewHandle,{});
    // BD-071 at the table: a plane slice is no longer a refusal of its own, and the only status this
    // entry may report for a view it cannot create is device removal. E_INVALIDARG here is what the
    // runtime used to answer with Dr. Watson and a deliberate device loss.
    CHECK(!view.object && reported==3 && lastReported==D3DDDIERR_DEVICEREMOVED);
    DdiQuery query{}; D3D10DDI_HQUERY queryHandle{}; queryHandle.pDrvPrivate=&query;
    D3DWDDM2_0DDIARG_CREATEQUERY queryArgs{}; queryArgs.Query=D3D10DDI_QUERY_EVENT; queryArgs.ContextType=32;
    CHECK(t.pfnCalcPrivateQuerySize(h,&queryArgs)==sizeof(DdiQuery));
    t.pfnCreateQuery(h,&queryArgs,queryHandle,{});
    CHECK(!query.object && reported==4);
    UINT packed=7,tiles=7; D3D10DDI_HRESOURCE none{};
    t.pfnGetMipPacking(h,none,&packed,&tiles);
    // GetMipPacking allows E_INVALIDARG for a missing argument, and it is not a check-type entry, so
    // a lost device is reported as lost (ddi-error-policy.h, BD-071 review).
    CHECK(!packed && !tiles && reported==5 && lastReported==D3DDDIERR_DEVICEREMOVED);
    D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE start{}; D3DWDDM1_3DDI_TILE_REGION_SIZE size{}; size.NumTiles=1;
    t.pfnUpdateTileMappings(h,none,1,&start,&size,none,0,nullptr,nullptr,nullptr,0);
    t.pfnCopyTileMappings(h,none,&start,none,&start,&size,0);
    t.pfnCopyTiles(h,none,&start,&size,none,0,0);
    t.pfnUpdateTiles(h,none,&start,&size,&packed,0);
    t.pfnTiledResourceBarrier(h,D3D10DDI_HT_RESOURCE,nullptr,D3D10DDI_HT_RESOURCE,nullptr);
    t.pfnResizeTilePool(h,none,65536);
    CHECK(reported==11 && !owner.runtime().domain.entered());
    UINT quality=9;
    t.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_R8G8B8A8_UNORM,4,D3DWDDM1_3DDI_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE,&quality);
    CHECK(!quality && reported==12 && lastReported==E_INVALIDARG);
    quality=9; t.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_R8G8B8A8_UNORM,1,0,&quality);
    CHECK(quality==1 && reported==12);
    UINT formatSupport=UINT_MAX;
    t.pfnCheckFormatSupport(h,DXGI_FORMAT_R8G8B8A8_UNORM,&formatSupport);
    CHECK(!formatSupport && reported==13 && lastReported==E_FAIL && !owner.runtime().domain.entered());
    t.pfnSetMarker(h); t.pfnSetMarkerMode(h,D3DWDDM1_3DDI_MARKER_TYPE_NONE,0);
    CHECK(reported==13);
    t.pfnSetHardwareProtection(h,none,TRUE);
    CHECK(reported==14 && t.pfnRetrieveShaderComment(h,{},nullptr,nullptr)==E_NOTIMPL);
    DdiDeviceHandle empty{}; D3D10DDI_HDEVICE emptyHandle{}; emptyHandle.pDrvPrivate=&empty;
    CHECK(!t.pfnFlush(emptyHandle,0,D3DWDDM1_3DDI_TRIM_MEMORY) && reported==14);
}
void dxgi_table() {
    const auto t=make_dxgi1_4_device_table();
    const auto b=make_dxgi_device_table();
    CHECK(!std::memcmp(&t,&b,offsetof(DXGI1_2_DDI_BASE_FUNCTIONS,pfnGetMultiplaneOverlayCaps)));
    CHECK(t.pfnPresent1 && t.pfnCheckPresentDurationSupport && t.pfnTrimResidencySet && !t.pfnReserved1 && !t.pfnReserved2);
    // BD-198: the overlay queries answer "one plane, no group, not supported" with S_OK; d3d11 removes the device
    // for any other status. The two overlay presents stay refused: with one plane there is no plane set to present.
    CHECK(t.pfnGetMultiplaneOverlayCaps(nullptr)==E_INVALIDARG &&
          t.pfnGetMultiplaneOverlayGroupCaps(nullptr)==E_INVALIDARG &&
          t.pfnPresentMultiplaneOverlay(nullptr)==D3DDDIERR_DEVICEREMOVED &&
          t.pfnCheckMultiplaneOverlayColorSpaceSupport(nullptr)==E_INVALIDARG &&
          t.pfnPresentMultiplaneOverlay1(nullptr)==D3DDDIERR_DEVICEREMOVED);
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS overlayCaps{};
    overlayCaps.MultiplaneOverlayCaps.MaxPlanes=7; overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups=7;
    CHECK(t.pfnGetMultiplaneOverlayCaps(&overlayCaps)==S_OK && overlayCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
          !overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups);
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS groupCaps{};
    groupCaps.MultiplaneOverlayGroupCaps.NumPlanes=7; groupCaps.MultiplaneOverlayGroupCaps.OverlayCaps=7;
    CHECK(t.pfnGetMultiplaneOverlayGroupCaps(&groupCaps)==S_OK && !groupCaps.MultiplaneOverlayGroupCaps.NumPlanes &&
          !groupCaps.MultiplaneOverlayGroupCaps.OverlayCaps);
    DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT colorSpace{}; colorSpace.Supported=TRUE;
    CHECK(t.pfnCheckMultiplaneOverlayColorSpaceSupport(&colorSpace)==S_OK && !colorSpace.Supported);
    DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT planeCheck{}; planeCheck.Supported=TRUE;
    CHECK(b.pfnCheckMultiplaneOverlaySupport(nullptr)==E_INVALIDARG &&
          b.pfnCheckMultiplaneOverlaySupport(&planeCheck)==S_OK && !planeCheck.Supported);
    int device=0;
    DXGI_DDI_ARG_PRESENTSURFACE surfaces[2]{};
    DXGI_DDI_ARG_PRESENT1 present{}; present.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&device);
    present.phSurfacesToPresent=surfaces; present.SurfacesToPresent=0;
    CHECK(t.pfnPresent1(nullptr)==D3DDDIERR_DEVICEREMOVED && t.pfnPresent1(&present)==D3DDDIERR_DEVICEREMOVED);
    DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT duration{}; duration.hDevice=present.hDevice;
    duration.ClosestSmallerDuration=5; duration.ClosestLargerDuration=6; duration.DesiredPresentDuration=100000;
    CHECK(t.pfnCheckPresentDurationSupport(&duration)==S_OK && !duration.ClosestSmallerDuration && !duration.ClosestLargerDuration);
    DXGI_DDI_ARG_TRIMRESIDENCYSET trim{}; trim.hDevice=present.hDevice;
    CHECK(t.pfnTrimResidencySet(&trim)==S_OK && t.pfnTrimResidencySet(nullptr)==E_INVALIDARG);
}
void adapter_policy() {
    for (int sparse=0;sparse<3;++sparse) {
        policySparse=sparse!=0; policyResult=sparse==2 ? E_FAIL : S_OK; policyLuid=0;
        AdapterConfiguration configuration{L"P:/BC-250/scratch/m14/missing-adapter-engine.dll",
            L"P:/BC-250/scratch/m14/missing-adapter-icd.dll",fl12_1_caps()};
        configuration.sparse_policy=policy;
        configuration.wddm_version=+[](UINT64,D3DKMT_DRIVERVERSION &version,D3DKMT_HANDLE &unresolved) noexcept {
            version=KMT_DRIVERVERSION_WDDM_2_2; unresolved=0; return S_OK;
        };
        D3D10_2DDI_ADAPTERFUNCS table{};
        D3DDDI_ADAPTERCALLBACKS callbacks{}; callbacks.pfnQueryAdapterInfoCb=adapter_query;
        D3D10DDIARG_OPENADAPTER args{}; args.pAdapterFuncs_2=&table; args.pAdapterCallbacks=&callbacks;
        args.hRTAdapter.handle=&adapterIdentity;
        CHECK(open_render_adapter(args,configuration)==S_OK && policyLuid==77);
        // FL12 needs the policy's sparse binding; off or unreadable leaves the adapter at FL11_1.
        const bool fl12=sparse==1;
        // BD-099: an FL12 adapter offers the WDDM 2.2 interface as well, unless the process switch withholds it
        // (ddi-experiment.h). ddi-wddm22-test.cpp checks both offers entry by entry.
        const UINT32 newest=fl12 ? (wddm2_2_offered() ? 3u : 2u) : 1u;
        UINT32 count=0;
        CHECK(table.pfnGetSupportedVersions(args.hAdapter,&count,nullptr)==S_OK && count==newest);
        D3D11DDI_3DPIPELINESUPPORT_CAPS pipelines{}; D3D10_2DDIARG_GETCAPS caps{};
        caps.Type=D3D11DDICAPS_3DPIPELINESUPPORT; caps.pData=&pipelines; caps.DataSize=sizeof(pipelines);
        CHECK(table.pfnGetCaps(args.hAdapter,&caps)==S_OK && pipelines.Caps==(fl12 ? 0x18Fu : 15u));
        D3DWDDM1_3DDI_D3D11_OPTIONS_DATA1 options1{}; caps.Type=D3DWDDM1_3DDICAPS_D3D11_OPTIONS1;
        caps.pData=&options1; caps.DataSize=sizeof(options1);
        CHECK(table.pfnGetCaps(args.hAdapter,&caps)==(fl12 ? S_OK : E_NOTIMPL) && options1.TiledResourcesSupportFlags==(fl12 ? 3u : 0u));
        D3D10DDIARG_CALCPRIVATEDEVICESIZE size{}; size.Interface=D3DWDDM2_0_DDI_INTERFACE_VERSION;
        size.Version=UINT(D3DWDDM2_0_DDI_BUILD_VERSION)<<16; size.Flags=flags_for(D3DWDDM2_0DDI_3DPIPELINELEVEL_12_1);
        CHECK(table.pfnCalcPrivateDeviceSize(args.hAdapter,&size)==(fl12 ? sizeof(DdiDeviceHandle) : 0u));
        size.Flags=flags_for(D3D11_1DDI_3DPIPELINELEVEL_11_1);
        CHECK(table.pfnCalcPrivateDeviceSize(args.hAdapter,&size)==(fl12 ? sizeof(DdiDeviceHandle) : 0u));
        size.Interface=D3D11_1_DDI_INTERFACE_VERSION; size.Version=UINT(D3D11_1_DDI_BUILD_VERSION)<<16;
        CHECK(table.pfnCalcPrivateDeviceSize(args.hAdapter,&size)==sizeof(DdiDeviceHandle));
        size.Flags=flags_for(D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0);
        CHECK(!table.pfnCalcPrivateDeviceSize(args.hAdapter,&size));
        CHECK(table.pfnCloseAdapter(args.hAdapter)==S_OK);
    }
    // The WDDM 2.0 interface is refused for an FL11 snapshot before any callback is used.
    D3DWDDM2_0DDI_DEVICEFUNCS funcs{}; DXGI1_4_DDI_BASE_FUNCTIONS dxgi{};
    DdiDeviceHandle handle{}, failed{};
    D3D10DDIARG_CREATEDEVICE create{}; create.Interface=D3DWDDM2_0_DDI_INTERFACE_VERSION;
    create.Version=UINT(D3DWDDM2_0_DDI_BUILD_VERSION)<<16;
    create.Flags=flags_for(D3D11_1DDI_3DPIPELINELEVEL_11_1); create.hDrvDevice.pDrvPrivate=&handle;
    create.pWDDM2_0DeviceFuncs=&funcs; create.DXGIBaseDDI.pDXGIDDIBaseFunctions5=&dxgi;
    BC250_DXVK_ENGINE_FUNCS engine{}; BC250_DXVK_SHELL_SERVICES services{};
    CHECK(create_render_device(create,1,nullptr,engine,D3D_FEATURE_LEVEL_11_1,services,failed,
        without_fl12(fl12_1_caps()),BC250_HOST_POLICY_SPARSE)==E_INVALIDARG && !handle.owner && !failed.owner);
}
}
// Pass the actual shared primary to the kernel rules. A compositor
// primary must reach the plane even when rotation closes client DirectFlip.
static void check_primary_flip(const RuntimeSurfaceRequest &request,UINT width,UINT height,int expected) {
    constexpr unsigned long local=1,aperture=2; // The segment IDs of the display driver.
    const auto &record=request.texture;
    const auto &surface=request.surface;
    CHECK(request.primary && request.shared);
    BC250_GDI_ALLOCATION_POLICY policy{};
    CHECK(WddmGdiRecordPolicy(&record,sizeof(record),&policy));
    BC250_SCANOUT_CANDIDATE c{};
    c.ScanoutRequested=Bc250SurfaceResourceScanout(&record,sizeof(record));
    c.Scannable=WddmGdiScannable(&policy);
    c.Segment=policy.Aperture ? aperture : local;
    c.Width=surface.Width; c.Height=surface.Height; c.Pitch=surface.Pitch;
    c.Format=surface.Format; c.Size=surface.Size;
    c.Address=BC250_SCANOUT_ADDRESS_ALIGNMENT;
    unsigned long pitch=1;
    unsigned long long bytes=1;
    CHECK(Bc250ScanoutAdmit(&c,width,height,local,&pitch,&bytes)==expected);
    if (expected==BC250_SCANOUT_ADMIT_OK) {
        CHECK(c.ScanoutRequested && c.Scannable && c.Segment==local);
        CHECK(pitch==surface.Pitch && bytes==static_cast<unsigned long long>(pitch)*height);
        // Keep the record and change only residency. The plane must refuse it.
        c.Segment=aperture;
        CHECK(Bc250ScanoutAdmit(&c,width,height,local,&pitch,&bytes)==BC250_SCANOUT_SEGMENT);
    } else {
        CHECK(!c.ScanoutRequested && !c.Scannable && c.Segment==aperture);
        CHECK(pitch==1 && bytes==1);
    }
}

// M15.14 increment 3: the D3D11 shell's scan-out primary (scanout-primary.h). The switch and the router's
// DwmForceCpu reading, then a fullscreen primary through convert_runtime_resource against the trailer of
// each create, one stand-down per clause, and the record the compositor's side must take.
void scanout_primary() {
    using S=ScanoutPrimarySetting; using W=ScanoutPrimarySwitch; using R=ScanoutPrimaryReason;
    CHECK(scanout_primary_environment_setting(nullptr)==S::Absent);
    CHECK(scanout_primary_environment_setting("1")==S::On);
    for (const char *text:{"0","","2","on","1 ","yes"}) CHECK(scanout_primary_environment_setting(text)==S::Off);
    CHECK(scanout_primary_machine_setting(ERROR_FILE_NOT_FOUND,0,0,0)==S::Absent);
    CHECK(scanout_primary_machine_setting(ERROR_SUCCESS,REG_DWORD,4,1)==S::On);
    CHECK(scanout_primary_machine_setting(ERROR_SUCCESS,REG_DWORD,4,0)==S::Off);
    CHECK(scanout_primary_machine_setting(ERROR_SUCCESS,REG_DWORD,4,2)==S::Off);
    CHECK(scanout_primary_machine_setting(ERROR_SUCCESS,REG_SZ,4,1)==S::Off);
    CHECK(scanout_primary_machine_setting(ERROR_MORE_DATA,REG_QWORD,8,1)==S::Off);
    CHECK(scanout_primary_machine_setting(ERROR_ACCESS_DENIED,0,0,0)==S::Off);
    CHECK(scanout_primary_switch(S::Absent,S::Absent)==W::Default);
    // BD-256: on by default, as the D3D12 shell; ScanoutPrimary=0 (or the lab variable "0") is the rollback.
    CHECK(scanout_primary_requested(W::Default)==kScanoutPrimaryDefaultOn && kScanoutPrimaryDefaultOn);
    CHECK(ScanoutSource{}.switch_state==W::Default);
    CHECK(scanout_primary_switch(S::Absent,S::Off)==W::Off && !scanout_primary_requested(W::Off));
    CHECK(scanout_primary_switch(S::Absent,S::On)==W::On && scanout_primary_requested(W::On));
    CHECK(scanout_primary_switch(S::Off,S::On)==W::Off && !scanout_primary_requested(W::Off));
    CHECK(scanout_primary_switch(S::On,S::Off)==W::On);
    CHECK(scanout_primary_force_cpu_setting(ERROR_FILE_NOT_FOUND,0,0,0)==0);
    CHECK(scanout_primary_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,0)==0);
    CHECK(scanout_primary_force_cpu_setting(ERROR_SUCCESS,REG_DWORD,4,3)==3);
    CHECK(scanout_primary_force_cpu_setting(ERROR_MORE_DATA,REG_SZ,10,0)==1);
    CHECK(scanout_primary_force_cpu_setting(ERROR_SUCCESS,REG_SZ,4,0)==1);
    CHECK(scanout_primary_force_cpu_setting(ERROR_ACCESS_DENIED,0,0,0)==1);
    CHECK(scanout_primary_force_cpu_denied(ERROR_ACCESS_DENIED));
    CHECK(!scanout_primary_force_cpu_denied(ERROR_SUCCESS));
    CHECK(!scanout_primary_force_cpu_denied(ERROR_FILE_NOT_FOUND));
    CHECK(!scanout_primary_force_cpu_denied(ERROR_MORE_DATA));

    // A fullscreen primary of a flip-model chain: 1920x1200 BGRA8, shared, source 0.
    D3D11DDIARG_CREATERESOURCE desc{};
    D3D10DDI_MIPINFO mip{}; mip.TexelWidth=1920; mip.TexelHeight=1200; mip.TexelDepth=1;
    desc.pMipInfoList=&mip; desc.MipLevels=desc.ArraySize=1; desc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    desc.SampleDesc.Count=1; desc.Usage=D3D10_DDI_USAGE_DEFAULT; desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags=D3D10_DDI_BIND_PRESENT|D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE;
    desc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
    DXGI_DDI_PRIMARY_DESC primary{}; primary.VidPnSourceId=0; desc.pPrimaryDesc=&primary;
    int runtimeResource=0;
    // The production reader is the default of a source: the session's record from the compositor's account.
    CHECK(ScanoutSource{}.desktop_route==&scanout_primary_desktop_route_read);
    ScanoutSource on{}; on.adapter=&adapterIdentity; on.query=adapter_query; on.switch_state=W::On;
    on.desktop_route=desktop_double;
    RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 texture{};
    const auto convert=[&](const ScanoutSource *source) {
        request={}; texture={};
        return convert_runtime_resource(desc,&runtimeResource,request,texture,source);
    };
    const auto composed=[&](const ScanoutSource *source) {
        return convert(source)==S_OK && !request.scanout && request.primary &&
            request.texture.Access==BC250_SURFACE_RESOURCE_PRIMARY;
    };
    unsigned queries=adapterQueries;
    CHECK(convert(&on)==S_OK && request.scanout && request.primary && request.vidpn_source==0 &&
          request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT) &&
          request.surface.Pitch==7680 && request.surface.Format==D3DDDIFMT_A8R8G8B8 &&
          request.surface.Pitch==bc250_scanout_primary_pitch(1920,4) && adapterQueries==queries+1);
    // The record the compositor's side reads: the front's client-scannable clause and the opener both take it,
    // and the composed record of the same chain is not scannable (the front answers FALSE for it).
    CHECK(WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
    D3DDDI_OPENALLOCATIONINFO2 openAllocation{};
    D3D10DDIARG_OPENRESOURCE openArgs{}; openArgs.NumAllocations=1; openArgs.pOpenAllocationInfo2=&openAllocation;
    openAllocation.hAllocation=31; openAllocation.pPrivateDriverData=&request.surface;
    openAllocation.PrivateDriverDataSize=sizeof(request.surface);
    openArgs.pPrivateDriverData=&request.texture; openArgs.PrivateDriverDataSize=sizeof(request.texture);
    BC250_WDDM_ALLOCATION_PRIVATE decodedSurface{}; D3D11_TEXTURE2D_DESC1 decodedDesc{};
    CHECK(decode_open_resource(openArgs,decodedSurface,decodedDesc)==S_OK && decodedDesc.Width==1920 &&
          decodedSurface.Pitch==7680);
    {
        // BD-373 step 3: the form of a shared resource. A primary and a present buffer stay LINEAR SURFACE; a shared
        // texture of the LINEAR SURFACE shape stays there too; the rest that D3D11 shares is ENGINE LAYOUT.
        CHECK(!engine_layout_resource(desc) && !engine_layout_open(openArgs));
        auto plain=desc; plain.pPrimaryDesc=nullptr; plain.BindFlags&=~UINT(D3D10_DDI_BIND_PRESENT);
        CHECK(!engine_layout_resource(plain));
        auto unshared=plain; unshared.MiscFlags=0; unshared.MipLevels=3;
        CHECK(!engine_layout_resource(unshared));
        D3D10DDI_MIPINFO chain[3]{{64,32,1,64,32,1},{32,16,1,32,16,1},{16,8,1,16,8,1}};
        auto mips=plain; mips.pMipInfoList=chain; mips.MipLevels=3; mips.ArraySize=2;
        mips.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER;
        CHECK(engine_layout_resource(mips));
        EngineResourceDesc engineDesc{}; ResourceDescription converted; const char *why=nullptr;
        CHECK(convert_engine_resource(mips,engineDesc,converted,&why)==S_OK && Bc250SharedResourceWhyOk(why) &&
              !engineDesc.buffer && engineDesc.texture.Width==64 && engineDesc.texture.MipLevels==3 &&
              engineDesc.texture.ArraySize==2 && !engineDesc.texture.MiscFlags &&
              engineDesc.texture.BindFlags==(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE));
        // A format with no composed row takes this form at one mip as well.
        auto typeless=plain; typeless.Format=DXGI_FORMAT_R32G32B32A32_UINT; typeless.pMipInfoList=chain;
        CHECK(engine_layout_resource(typeless) && convert_engine_resource(typeless,engineDesc,converted,&why)==S_OK);
        // The D3D11 contract excludes these from sharing; each refusal is named.
        auto refused=[&](D3D11DDIARG_CREATERESOURCE d,const char *want) {
            EngineResourceDesc e{}; ResourceDescription c; const char *w=nullptr;
            return engine_layout_resource(d) && FAILED(convert_engine_resource(d,e,c,&w)) && w && !std::strcmp(w,want);
        };
        { auto d=mips; d.MapFlags=D3D10_DDI_CPU_ACCESS_READ; d.Usage=D3D10_DDI_USAGE_STAGING; d.BindFlags=0;
          CHECK(refused(d,BC250_SR_WHY_USAGE)); }
        { auto d=mips; d.SampleDesc.Count=4; d.MipLevels=1; d.ArraySize=1; CHECK(refused(d,BC250_SR_WHY_SAMPLES)); }
        { auto d=mips; d.BindFlags=D3D10_DDI_BIND_DEPTH_STENCIL; d.Format=DXGI_FORMAT_D32_FLOAT; CHECK(refused(d,BC250_SR_WHY_BIND)); }
        { auto d=mips; d.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D; CHECK(refused(d,BC250_SR_WHY_DIMENSION)); }
        { auto d=mips; d.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D; CHECK(refused(d,BC250_SR_WHY_DIMENSION)); }
        { auto d=mips; d.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE; CHECK(refused(d,BC250_SR_WHY_DIMENSION)); }
        { auto d=mips; d.MiscFlags|=D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP; CHECK(refused(d,BC250_SR_WHY_MISC)); }
        // RESTRICTED_CONTENT asks for protected content, which this driver does not have.
        { auto d=mips; d.MiscFlags|=D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT; CHECK(refused(d,BC250_SR_WHY_DESCRIPTION)); }
        // A shared buffer.
        D3D10DDI_MIPINFO bytes{4096,1,1,4096,1,1};
        auto shared=plain; shared.ResourceDimension=D3D11DDIRESOURCE_BUFFEREX; shared.pMipInfoList=&bytes;
        shared.Format=DXGI_FORMAT_UNKNOWN; shared.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_UNORDERED_ACCESS;
        shared.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        CHECK(engine_layout_resource(shared) && convert_engine_resource(shared,engineDesc,converted,&why)==S_OK &&
              engineDesc.buffer && engineDesc.buffer_desc.ByteWidth==4096 &&
              engineDesc.buffer_desc.MiscFlags==D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
        // Open: an S26R record is this form; the E26R and LB7A records of the LINEAR SURFACE form are not, and they
        // keep their decode (above). A short record is not.
        BC250_SHARED_RESOURCE record{}; record.Magic=BC250_SHARED_RESOURCE_MAGIC;
        auto engineOpen=openArgs; engineOpen.pPrivateDriverData=&record; engineOpen.PrivateDriverDataSize=sizeof(record);
        CHECK(engine_layout_open(engineOpen));
        // The LINEAR SURFACE decode, which is also the whole open path of a shell before this form, refuses the new
        // pair: the S26R record and a BC2A blob.
        unsigned char bc2a[192]{'B','C','2','A'};
        D3DDDI_OPENALLOCATIONINFO2 engineAllocation=openAllocation;
        engineAllocation.pPrivateDriverData=bc2a; engineAllocation.PrivateDriverDataSize=sizeof(bc2a);
        engineOpen.pOpenAllocationInfo2=&engineAllocation;
        BC250_WDDM_ALLOCATION_PRIVATE oldSurface{}; D3D11_TEXTURE2D_DESC1 oldDesc{};
        CHECK(FAILED(decode_open_resource(engineOpen,oldSurface,oldDesc)));
        engineOpen.PrivateDriverDataSize=2; CHECK(!engine_layout_open(engineOpen));
        engineOpen.pPrivateDriverData=nullptr; engineOpen.PrivateDriverDataSize=0; CHECK(!engine_layout_open(engineOpen));
    }
    CHECK(composed(nullptr) && !WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
    // No source and the off switch make no query at all. The default asks, as an explicit on.
    queries=adapterQueries;
    ScanoutSource off=on; off.switch_state=W::Off;
    ScanoutSource byDefault=on; byDefault.switch_state=W::Default;
    CHECK(composed(nullptr) && composed(&off) && adapterQueries==queries);
    CHECK(convert(&byDefault)==S_OK && request.scanout && adapterQueries==queries+1);
    CHECK(scanout_primary_decide(&byDefault,true,0,87,1920,1200,7680).admitted);
    queries=adapterQueries;
    CHECK(scanout_primary_decide(&off,true,0,87,1920,1200,7680).reason==R::Off);
    // A buffer without a primary descriptor (a windowed flip-model chain, M746) and an uninitialized video
    // present source stand down before the query; source_count range bounds and single_active_source apply.
    CHECK(scanout_primary_decide(&on,false,0,87,1920,1200,7680).reason==R::NotPrimary);
    // Legacy v1 trailer (source_count == 0 -> 1u) rejects source 1 as out-of-range.
    primary.VidPnSourceId=1;
    CHECK(composed(&on) && request.vidpn_source==1 && adapterQueries==queries+1);
    CHECK(scanout_primary_decide(&on,true,1,87,1920,1200,7680).reason==R::VidPnSource);
    // SourceCount = 4, active_sources = 1, single_active_source = 1 admits source 1 and refuses 0 and 4.
    {
        const UINT savedTrailerFlags=trailerFlags;
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,1u,1u);
        queries=adapterQueries;
        CHECK(convert(&on)==S_OK && request.scanout && request.vidpn_source==1 && adapterQueries==queries+1);
        CHECK(scanout_primary_decide(&on,true,1,87,1920,1200,7680).admitted);
        CHECK(scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::VidPnSource);
        CHECK(scanout_primary_decide(&on,true,4,87,1920,1200,7680).reason==R::VidPnSource);
        // Active_sources = 2 (MULTI_SOURCE): app primary stands down; compositor primary admitted for < 4, refused for 4.
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,2u,0u);
        CHECK(scanout_primary_decide(&on,true,1,87,1920,1200,7680).reason==R::VidPnSource);
        CHECK(scanout_primary_decide(&on,true,1,87,1920,1200,7680,0,0,false,true).admitted);
        CHECK(scanout_primary_decide(&on,true,4,87,1920,1200,7680,0,0,false,true).reason==R::VidPnSource);
        trailerFlags=savedTrailerFlags;
    }
    queries=adapterQueries;
    primary.VidPnSourceId=D3DDDI_ID_UNINITIALIZED;
    CHECK(composed(&on) && request.vidpn_source==D3DDDI_ID_UNINITIALIZED && adapterQueries==queries);
    CHECK(scanout_primary_decide(&on,true,D3DDDI_ID_UNINITIALIZED,87,1920,1200,7680).reason==R::VidPnSource);
    primary.VidPnSourceId=0;
    auto window=desc; window.pPrimaryDesc=nullptr;
    window.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED|D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
    // BD-223 step R3: a displayable buffer reads the trailer (one query), and a trailer without DISPLAYABLE and MPO
    // keeps it composed with the record it always had.
    CHECK(convert_runtime_resource(window,&runtimeResource,request,texture,&on)==S_OK && !request.scanout &&
          !request.primary && request.displayable && !request.texture.Access && adapterQueries==queries+1);
    CHECK(scanout_primary_decide(&on,false,0,87,1920,1200,7680,0,0,true).reason==R::NotPrimary);
    // The shared rule, one clause at a time, against the trailer of the create.
    ScanoutSource cpu=on; cpu.force_cpu=1;
    CHECK(composed(&cpu) && scanout_primary_decide(&cpu,true,0,87,1920,1200,7680).reason==R::ForceCpu);
    // The compositor's record, read for every primary: a CPU route (the fallback after a failed hosted open
    // among them) stands the chain down with DwmForceCpu at 0, and so does a source with no reader at all.
    // The GPU route admits again without a new adapter.
    unsigned reads=desktopReads;
    for (unsigned route:{BC250_DESKTOP_ROUTE_FALLBACK,BC250_DESKTOP_ROUTE_KILL_SWITCH,BC250_DESKTOP_ROUTE_SWITCHES_OFF,
                         BC250_DESKTOP_ROUTE_NONE}) {
        desktopRoute=route;
        CHECK(composed(&on));
        const ScanoutPrimaryDecision decision=scanout_primary_decide(&on,true,0,87,1920,1200,7680);
        CHECK(decision.reason==R::DesktopRoute && decision.desktop_read && decision.desktop.route==route &&
              decision.desktop_status==BC250_DESKTOP_ROUTE_READ_OK);
    }
    CHECK(desktopReads==reads+8);
    ScanoutSource unread=on; unread.desktop_route=nullptr;
    CHECK(composed(&unread) && scanout_primary_decide(&unread,true,0,87,1920,1200,7680).reason==R::DesktopRoute);
    desktopRoute=BC250_DESKTOP_ROUTE_GPU;
    CHECK(convert(&on)==S_OK && request.scanout);
    trailerFlags=0;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::CapsClosed);
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP; trailerFail=true;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::CapsClosed);
    trailerFail=false;
    // Trial 478 (b), from the other side: a 1920x1080 mode is committed. The 1200 chain stands down, and a
    // chain made at the committed mode asks - the geometry follows the trailer of each create.
    trailerHeight=1080;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::SourceGeometry);
    mip.TexelHeight=1080;
    CHECK(convert(&on)==S_OK && request.scanout && request.surface.Height==1080 && request.surface.Pitch==7680);
    trailerHeight=1200;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1080,7680).reason==R::SourceGeometry);
    // C71 (session 480): the runtime creates the primary of a mode change before it sets the mode, so the
    // trailer still names the previous mode. The descriptor's own ModeDesc at the chain's geometry admits the
    // chain; a ModeDesc of another geometry, or none, does not, and the named mode overrides no other clause.
    primary.ModeDesc.Width=1920; primary.ModeDesc.Height=1080;
    CHECK(convert(&on)==S_OK && request.scanout && request.surface.Height==1080 && request.surface.Pitch==7680);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1080,7680,1920,1080).reason==R::Admitted);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1080,7680,1920,1200).reason==R::SourceGeometry);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1080,7680,1080,1920).reason==R::SourceGeometry);
    CHECK(scanout_primary_decide(&on,true,0,87,0,1080,7680,0,1080).reason==R::SourceGeometry);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,0,7680,1920,0).reason==R::SourceGeometry);
    CHECK(composed(&cpu) && scanout_primary_decide(&cpu,true,0,87,1920,1080,7680,1920,1080).reason==R::ForceCpu);
    CHECK(composed(&unread) && scanout_primary_decide(&unread,true,0,87,1920,1080,7680,1920,1080).reason==R::DesktopRoute);
    CHECK(scanout_primary_decide(&off,true,0,87,1920,1080,7680,1920,1080).reason==R::Off);
    CHECK(scanout_primary_decide(&on,false,0,87,1920,1080,7680,1920,1080).reason==R::NotPrimary);
    CHECK(scanout_primary_decide(&on,true,1,87,1920,1080,7680,1920,1080).reason==R::VidPnSource);
    CHECK(scanout_primary_decide(&on,true,D3DDDI_ID_UNINITIALIZED,87,1920,1080,7680,1920,1080).reason==R::VidPnSource);
    CHECK(scanout_primary_decide(&on,true,0,UINT(DXGI_FORMAT_R10G10B10A2_UNORM),1920,1080,7680,1920,1080).reason==
          R::Format);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1080,7936,1920,1080).reason==R::Pitch);
    trailerFlags=0;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1080,7680,1920,1080).reason==R::CapsClosed);
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
    primary.ModeDesc.Height=1200;
    CHECK(composed(&on));
    primary.ModeDesc={};
    CHECK(composed(&on));
    mip.TexelHeight=1200;
    // A 10-bit chain keeps its composed primary (HDR-ready Present), and so does the sRGB
    // view, because the front compares the storage column alone and would refuse the pair.
    for (auto format:{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB}) {
        desc.Format=format;
        CHECK(composed(&on));
        CHECK(scanout_primary_decide(&on,true,0,UINT(format),1920,1200,request.surface.Pitch).reason==R::Format);
    }
    // The primary producer itself with a kernel driver that programs plane formats: the 10-bit chain still
    // stands down on the format clause until the trailer also says the committed mode is 10-bit, then its
    // primary is admitted (a synthetic control; no kernel driver sets the flag yet). FP16 has no scan-out
    // row and stands down with both flags.
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_PLANE_FORMATS;
    desc.Format=DXGI_FORMAT_R10G10B10A2_UNORM;
    CHECK(composed(&on));
    CHECK(scanout_primary_decide(&on,true,0,UINT(desc.Format),1920,1200,7680).reason==R::Format);
    trailerFlags|=BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
    CHECK(convert(&on)==S_OK && request.scanout && request.surface.Pitch==7680);
    CHECK(scanout_primary_decide(&on,true,0,UINT(desc.Format),1920,1200,7680).reason==R::Admitted);
    desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    CHECK(composed(&on));
    CHECK(scanout_primary_decide(&on,true,0,UINT(desc.Format),1920,1200,request.surface.Pitch).reason==R::Format);
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    // The pitch clause, which the conversion cannot reach for a 4-byte row: the rule checks the equality
    // rather than assuming it.
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1200,7936).reason==R::Pitch);
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::Admitted);
    // BD-223: with the trailer's MPO flag a primary that is not the mode asks for scan-out, for the overlay
    // plane: the 1920x1080 chain on the committed 1920x1200 mode gets the scan-out record through the
    // conversion, at the scan-out pitch. The kernel driver's plane check decides each flip of it. The limits
    // are the shared rule's (bc250_scanout_mpo_geometry); the 1280x720 chain asks although the kernel
    // driver's present stage refuses its pitch at the plane check. A windowed buffer without a primary
    // descriptor cannot ask on this trailer: it asks only when the trailer also has DISPLAYABLE (step R3 below).
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO;
    mip.TexelHeight=1080;
    CHECK(convert(&on)==S_OK && request.scanout && request.primary && request.surface.Height==1080 &&
          request.surface.Pitch==bc250_scanout_primary_pitch(1920,4) &&
          request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT));
    CHECK(WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1080,7680).reason==R::Admitted);
    CHECK(scanout_primary_decide(&on,true,0,87,1280,720,5120).reason==R::Admitted);
    CHECK(scanout_primary_decide(&on,true,0,87,120,75,512).reason==R::Admitted);
    CHECK(scanout_primary_decide(&on,true,0,87,119,75,512).reason==R::SourceGeometry);
    CHECK(scanout_primary_decide(&on,true,0,87,63,1200,256).reason==R::SourceGeometry);
    // A chain larger than the mode is a downscale on the plane (S2): 1920x1201 is admitted. More than
    // BC250_MPO_MAX_SHRINK_MILLI / 1000 times down, or wider than both the mode and BC250_MPO_MAX_SHRINK_WIDTH,
    // is still refused.
    CHECK(scanout_primary_decide(&on,true,0,87,1920,1201,7680).reason==R::Admitted);
    {
        const UINT tall=1200*BC250_MPO_MAX_SHRINK_MILLI/1000+1, wide=BC250_MPO_MAX_SHRINK_WIDTH+1;
        CHECK(scanout_primary_decide(&on,true,0,87,1920,tall,7680).reason==R::SourceGeometry);
        CHECK(scanout_primary_decide(&on,true,0,87,wide,1200,bc250_scanout_primary_pitch(wide,4)).reason==
              R::SourceGeometry);
    }
    CHECK(scanout_primary_decide(&on,true,0,87,1280,720,5376).reason==R::Pitch);
    CHECK(scanout_primary_decide(&on,true,0,UINT(DXGI_FORMAT_R16G16B16A16_FLOAT),1280,720,10240).reason==R::Format);
    CHECK(composed(&cpu) && scanout_primary_decide(&cpu,true,0,87,1920,1080,7680).reason==R::ForceCpu);
    CHECK(composed(&unread) && scanout_primary_decide(&unread,true,0,87,1920,1080,7680).reason==R::DesktopRoute);
    CHECK(composed(&off) && scanout_primary_decide(&off,true,0,87,1920,1080,7680).reason==R::Off);
    CHECK(scanout_primary_decide(&on,false,0,87,1920,1080,7680).reason==R::NotPrimary);
    CHECK(scanout_primary_decide(&on,true,1,87,1920,1080,7680).reason==R::VidPnSource);
    CHECK(scanout_primary_decide(&on,true,D3DDDI_ID_UNINITIALIZED,87,1920,1080,7680).reason==R::VidPnSource);
    CHECK(convert_runtime_resource(window,&runtimeResource,request,texture,&on)==S_OK && !request.scanout &&
          !request.primary && request.displayable && !request.texture.Access);
    // BD-223 step R3: with DISPLAYABLE next to DIRECT_FLIP and MPO the window buffer asks too. Its record says
    // SCANOUT | DISPLAYABLE and no PRIMARY, the compositor's side reads it as scannable, and the opener takes it.
    // The front's DirectFlip rule still refuses it (no primary): the overlay present is its only route.
    {
        const unsigned open=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO|BC250_SCANOUT_CAPS_DISPLAYABLE;
        const unsigned long shown=BC250_SURFACE_RESOURCE_SCANOUT|BC250_SURFACE_RESOURCE_DISPLAYABLE;
        trailerFlags=open;
        unsigned before=adapterQueries;
        CHECK(convert_runtime_resource(window,&runtimeResource,request,texture,&on)==S_OK && request.scanout &&
              !request.primary && request.displayable && request.vidpn_source==0 && request.surface.Height==1080 &&
              request.surface.Pitch==bc250_scanout_primary_pitch(1920,4) && request.texture.Access==shown &&
              adapterQueries==before+1);
        CHECK(WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
        CHECK(decode_open_resource(openArgs,decodedSurface,decodedDesc)==S_OK && decodedDesc.Width==1920 &&
              decodedDesc.Height==1080 && decodedSurface.Pitch==7680);
        // A primary that the runtime also marked displayable stays a primary: PRIMARY | SCANOUT, no DISPLAYABLE.
        auto both=desc; both.MiscFlags|=D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
        CHECK(convert_runtime_resource(both,&runtimeResource,request,texture,&on)==S_OK && request.scanout &&
              request.primary && request.displayable &&
              request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT));
        const auto shownAs=[&](const ScanoutSource *source,unsigned dxgi,unsigned width,unsigned height,unsigned pitch,
                               unsigned modeWidth=0,unsigned modeHeight=0) {
            return scanout_primary_decide(source,false,0,dxgi,width,height,pitch,modeWidth,modeHeight,true);
        };
        const ScanoutPrimaryDecision admitted=shownAs(&on,87,1920,1200,7680);
        CHECK(admitted.reason==R::Admitted && admitted.admitted && admitted.displayable &&
              scanout_primary_record_access(admitted)==shown);
        CHECK(shownAs(&on,87,1280,720,5120).reason==R::Admitted);
        CHECK(shownAs(&on,87,119,75,512).reason==R::SourceGeometry);
        CHECK(shownAs(&on,87,1280,720,5376).reason==R::Pitch);
        CHECK(shownAs(&on,UINT(DXGI_FORMAT_R16G16B16A16_FLOAT),1280,720,10240).reason==R::Format);
        // No descriptor, so no offered mode: a mode the caller passes is not used. 4000x1200 is wider than both
        // the mode and BC250_MPO_MAX_SHRINK_WIDTH; a primary naming that mode would pass the geometry clause.
        CHECK(shownAs(&on,87,4000,1200,bc250_scanout_primary_pitch(4000,4),4000,1200).reason==R::SourceGeometry);
        CHECK(scanout_primary_decide(&on,true,0,87,4000,1200,bc250_scanout_primary_pitch(4000,4),4000,1200).reason==
              R::Admitted);
        CHECK(shownAs(&cpu,87,1920,1200,7680).reason==R::ForceCpu);
        CHECK(shownAs(&unread,87,1920,1200,7680).reason==R::DesktopRoute);
        CHECK(scanout_primary_record_access(shownAs(&cpu,87,1920,1200,7680))==0ul);
        // The off switch and a buffer that is neither a primary nor displayable make no query.
        before=adapterQueries;
        CHECK(shownAs(&off,87,1920,1200,7680).reason==R::Off && adapterQueries==before);
        CHECK(scanout_primary_decide(&on,false,0,87,1920,1200,7680).reason==R::NotPrimary && adapterQueries==before);
        // Each of the three trailer bits is needed: without one the buffer keeps its composed record.
        for (unsigned missing:{unsigned(BC250_SCANOUT_CAPS_DIRECT_FLIP),unsigned(BC250_SCANOUT_CAPS_MPO),
                               unsigned(BC250_SCANOUT_CAPS_DISPLAYABLE)}) {
            trailerFlags=open&~missing;
            CHECK(convert_runtime_resource(window,&runtimeResource,request,texture,&on)==S_OK && !request.scanout &&
                  request.displayable && !request.texture.Access);
            const ScanoutPrimaryDecision closed=shownAs(&on,87,1920,1200,7680);
            CHECK(closed.reason==R::NotPrimary && !closed.displayable && !scanout_primary_record_access(closed));
        }
        // Multi-source topology stands down non-primary displayable surfaces symmetrically with primaries;
        // single active source 1 still admits.
        trailerFlags=open|bc250_scanout_pack_source_topology(4u,2u,0u);
        {
            const ScanoutPrimaryDecision multi=shownAs(&on,87,1920,1200,7680);
            CHECK(multi.reason==R::NotPrimary && !multi.admitted && !multi.displayable &&
                  !scanout_primary_record_access(multi));
        }
        trailerFlags=open|bc250_scanout_pack_source_topology(4u,1u,1u);
        {
            const ScanoutPrimaryDecision single1=shownAs(&on,87,1920,1200,7680);
            CHECK(single1.reason==R::Admitted && single1.admitted && single1.displayable &&
                  scanout_primary_record_access(single1)==shown);
        }
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO;
    }
    // The MPO flag alone is no trailer, and without it the same chain stays composed.
    trailerFlags=BC250_SCANOUT_CAPS_MPO;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1080,7680).reason==R::CapsClosed);
    trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
    CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1080,7680).reason==R::SourceGeometry);
    mip.TexelHeight=1200;
    // BD-223: AppContainer sandbox fallback via BC250_SCANOUT_CAPS_DESKTOP_GPU.
    {
        const UINT savedFlags=trailerFlags;
        const UINT savedW=trailerWidth,savedH=trailerHeight;
        trailerWidth=1920; trailerHeight=1200;
        // 1. Older KMD (DESKTOP_GPU == 0): unreadable section or access-denied DwmForceCpu stands down.
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
        desktopStatus=BC250_DESKTOP_ROUTE_READ_ABSENT;
        CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::DesktopRoute);
        desktopStatus=BC250_DESKTOP_ROUTE_READ_DENIED;
        CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::DesktopRoute);
        ScanoutSource denied=on; denied.force_cpu=1; denied.force_cpu_denied=true;
        desktopStatus=BC250_DESKTOP_ROUTE_READ_OK; desktopRoute=BC250_DESKTOP_ROUTE_GPU;
        CHECK(composed(&denied) && scanout_primary_decide(&denied,true,0,87,1920,1200,7680).reason==R::ForceCpu);
        // 2. KMD with DESKTOP_GPU: AppContainer unreadable section (ABSENT/DENIED) AND access-denied DwmForceCpu -> Admitted.
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_DESKTOP_GPU;
        desktopStatus=BC250_DESKTOP_ROUTE_READ_ABSENT;
        CHECK(convert(&on)==S_OK && request.scanout);
        CHECK(convert(&denied)==S_OK && request.scanout);
        CHECK(scanout_primary_decide(&denied,true,0,87,1920,1200,7680).reason==R::Admitted);
        desktopStatus=BC250_DESKTOP_ROUTE_READ_DENIED;
        CHECK(convert(&denied)==S_OK && request.scanout);
        // 3. Explicitly readable DwmForceCpu != 0 (force_cpu_denied == false) STILL stands down even with DESKTOP_GPU.
        CHECK(composed(&cpu) && scanout_primary_decide(&cpu,true,0,87,1920,1200,7680).reason==R::ForceCpu);
        // 4. Explicitly readable bc250-desktop-route saying CPU STILL stands down even with DESKTOP_GPU.
        desktopStatus=BC250_DESKTOP_ROUTE_READ_OK;
        for (unsigned route:{BC250_DESKTOP_ROUTE_FALLBACK,BC250_DESKTOP_ROUTE_KILL_SWITCH,
                             BC250_DESKTOP_ROUTE_SWITCHES_OFF,BC250_DESKTOP_ROUTE_NONE}) {
            desktopRoute=route;
            CHECK(composed(&on) && scanout_primary_decide(&on,true,0,87,1920,1200,7680).reason==R::DesktopRoute);
            CHECK(composed(&denied) && scanout_primary_decide(&denied,true,0,87,1920,1200,7680).reason==R::DesktopRoute);
        }
        desktopStatus=BC250_DESKTOP_ROUTE_READ_OK; desktopRoute=BC250_DESKTOP_ROUTE_GPU;
        trailerFlags=savedFlags; trailerWidth=savedW; trailerHeight=savedH;
    }
    // Rotated display path (270 deg landscape on portrait 1600x2560 panel): KMD clears DIRECT_FLIP (BD-247) so
    // unrotated client apps do not DirectFlip sideways, while dwm.exe's own composited rotated primary must still
    // receive PRIMARY | SCANOUT so KMD MPO3 flips do not fail with BC250_SCANOUT_SEGMENT.
    {
        const UINT savedFlags=trailerFlags;
        const UINT savedW=trailerWidth,savedH=trailerHeight;
        const UINT savedMipW=mip.TexelWidth,savedMipH=mip.TexelHeight;
        desktopStatus=BC250_DESKTOP_ROUTE_READ_OK; desktopRoute=BC250_DESKTOP_ROUTE_GPU;
        ScanoutSource dwm=on; dwm.compositor=true;
        trailerFlags=BC250_SCANOUT_CAPS_DESKTOP_GPU|BC250_SCANOUT_CAPS_DIRECT_FLIP;
        trailerWidth=mip.TexelWidth=1920; trailerHeight=mip.TexelHeight=1200;
        CHECK(convert(&dwm)==S_OK);
        check_primary_flip(request,1920,1200,BC250_SCANOUT_ADMIT_OK);
        trailerWidth=1600; trailerHeight=2560;
        mip.TexelWidth=1600; mip.TexelHeight=2560;
        trailerFlags=BC250_SCANOUT_CAPS_DESKTOP_GPU; // DIRECT_FLIP == 0
        // (a) Non-compositor primary with DIRECT_FLIP == 0 -> CapsClosed (BD-247 untouched).
        CHECK(composed(&on) && !WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
        check_primary_flip(request,1600,2560,BC250_SCANOUT_SEGMENT);
        CHECK(scanout_primary_decide(&on,true,0,87,1600,2560,6400).reason==R::CapsClosed);
        // (b) Compositor primary with DIRECT_FLIP == 0, valid trailer, desktop_gpu -> Admitted (PRIMARY | SCANOUT).
        CHECK(convert(&dwm)==S_OK);
        check_primary_flip(request,1600,2560,BC250_SCANOUT_ADMIT_OK);
        CHECK(request.scanout && request.primary && request.vidpn_source==0 &&
              request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT) &&
              request.surface.Pitch==6400 && WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
        CHECK(scanout_primary_decide(&dwm,true,0,87,1600,2560,6400).reason==R::Admitted);
        // Also admitted when desktop-route section is absent/unreadable but KMD trailer carries DESKTOP_GPU.
        desktopStatus=BC250_DESKTOP_ROUTE_READ_ABSENT;
        CHECK(convert(&dwm)==S_OK && request.scanout &&
              request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT) &&
              WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
        desktopStatus=BC250_DESKTOP_ROUTE_READ_OK; desktopRoute=BC250_DESKTOP_ROUTE_GPU;
        // Direct compositor argument also admits; non-primary displayable never bypasses DIRECT_FLIP.
        CHECK(scanout_primary_decide(&on,true,0,87,1600,2560,6400,0,0,false,true).reason==R::Admitted);
        CHECK(scanout_primary_decide(&dwm,false,0,87,1600,2560,6400,0,0,true).reason==R::NotPrimary);
        // Geometry mismatch on compositor primary still stands down with SourceGeometry.
        CHECK(scanout_primary_decide(&dwm,true,0,87,1280,720,5120).reason==R::SourceGeometry);
        // Trailer flags == 0 (valid magic/version, desktop_route OK = GPU) also admits BGRA8 compositor primary.
        trailerFlags=0;
        CHECK(convert(&dwm)==S_OK && request.scanout &&
              request.texture.Access==(BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT) &&
              WddmGdiRecordScannable(&request.texture,sizeof(request.texture)));
        trailerFlags=BC250_SCANOUT_CAPS_DESKTOP_GPU;
        // (c) Compositor primary with DwmForceCpu = 1 -> ForceCpu.
        ScanoutSource dwmCpu=dwm; dwmCpu.force_cpu=1;
        CHECK(composed(&dwmCpu) && scanout_primary_decide(&dwmCpu,true,0,87,1600,2560,6400).reason==R::ForceCpu);
        // (d) Compositor primary with invalid/failed KMD trailer -> CapsClosed.
        trailerFail=true;
        CHECK(composed(&dwm) && scanout_primary_decide(&dwm,true,0,87,1600,2560,6400).reason==R::CapsClosed);
        trailerFail=false;
        // Restore test fixture state.
        mip.TexelWidth=savedMipW; mip.TexelHeight=savedMipH;
        trailerFlags=savedFlags; trailerWidth=savedW; trailerHeight=savedH;
    }
    CHECK(trailerWidth==1920 && trailerHeight==1200 && trailerFlags==BC250_SCANOUT_CAPS_DIRECT_FLIP && !trailerFail);
}
// The split of convert_runtime_resource (record_may_be_opened): a create whose record an opener can reach is
// written by the contract, every other create by this shell. One case per side, and the side is the only
// difference between them: the same 512x512 BGRA8 texture with D3D11_RESOURCE_MISC_TILED, once shared and
// once private. Tiled is outside BC250_SHARED_MISC_MASK, and this driver reports tiled resources tier 3, so
// the runtime can send it (BD-419 holds the separate question of a linear record for a tiled resource).
void opened_record_split() {
    D3D11DDIARG_CREATERESOURCE desc{};
    D3D10DDI_MIPINFO mip{}; mip.TexelWidth=512; mip.TexelHeight=512; mip.TexelDepth=1;
    desc.pMipInfoList=&mip; desc.MipLevels=desc.ArraySize=1; desc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    desc.SampleDesc.Count=1; desc.Usage=D3D10_DDI_USAGE_DEFAULT; desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    int runtimeResource=0;
    RuntimeSurfaceRequest request{}; D3D11_TEXTURE2D_DESC1 texture{};
    const auto convert=[&]{ request={}; texture={};
        return convert_runtime_resource(desc,&runtimeResource,request,texture,nullptr); };

    // Private and tiled: this shell writes the record, the create succeeds, and the record carries the flag.
    desc.MiscFlags=D3DWDDM1_3DDI_RESOURCE_MISC_TILED;
    CHECK(convert()==S_OK && !record_may_be_opened(request) && !request.shared && !request.primary &&
          !request.displayable && request.texture.Magic==BC250_SURFACE_RESOURCE_MAGIC &&
          request.texture.MiscFlags==UINT(D3D11_RESOURCE_MISC_TILED) &&
          (request.texture.MiscFlags&~BC250_SHARED_MISC_MASK)!=0);

    // The same create, shared: the contract refuses a record it would have to hand to an opener, so the
    // create is refused here and no record with that flag ever reaches another shell.
    desc.MiscFlags=D3DWDDM1_3DDI_RESOURCE_MISC_TILED|D3D10_DDI_RESOURCE_MISC_SHARED;
    CHECK(convert()==E_INVALIDARG);

    // Shared without the flag still succeeds, so the refusal above is the flag and not the sharing, and the
    // contract's writer produces the record this shell used to write itself.
    desc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
    CHECK(convert()==S_OK && record_may_be_opened(request) && request.shared && request.texture.Shared==1 &&
          !request.texture.Access && request.texture.Width==512 && request.texture.Height==512 &&
          request.texture.MipLevels==1 && request.texture.ArraySize==1 && request.texture.SampleCount==1 &&
          request.texture.MiscFlags==0 && request.texture.BindFlags==UINT(D3D11_BIND_SHADER_RESOURCE) &&
          request.texture.Version==BC250_SURFACE_RESOURCE_TEXTURE_VERSION);
}
void compositor_direct_flip_and_mpo() {
    auto init_client=[](RuntimeSurface &s,DXGI_FORMAT format,UINT width,UINT height,UINT pitch,UINT32 access) {
        ready_primary(s,format,width,height,pitch,0);
        s.opened=true;
        s.primary=(access&BC250_SURFACE_RESOURCE_PRIMARY)!=0;
        s.scanout=(access&BC250_SURFACE_RESOURCE_SCANOUT)!=0;
        s.record={};
        s.record.Magic=BC250_SURFACE_RESOURCE_MAGIC;
        s.record.Version=BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
        s.record.Shared=1;
        s.record.Access=access;
        s.record.Width=width; s.record.Height=height; s.record.MipLevels=1; s.record.ArraySize=1;
        s.record.Format=UINT(format); s.record.SampleCount=1;
    };
    auto init_compositor=[](RuntimeSurface &s,DXGI_FORMAT format,UINT width,UINT height,UINT pitch,UINT32 shared,UINT32 access) {
        ready_primary(s,format,width,height,pitch,0);
        s.allocation.allocation=0x2000;
        s.opened=false;
        s.primary=(access&BC250_SURFACE_RESOURCE_PRIMARY)!=0;
        s.scanout=(access&BC250_SURFACE_RESOURCE_SCANOUT)!=0;
        s.record={};
        s.record.Magic=BC250_SURFACE_RESOURCE_MAGIC;
        s.record.Version=BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
        s.record.Shared=shared;
        s.record.Access=access;
        s.record.Width=width; s.record.Height=height; s.record.MipLevels=1; s.record.ArraySize=1;
        s.record.Format=UINT(format); s.record.SampleCount=1;
    };
    bc250_scanout_caps caps{BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,sizeof(bc250_scanout_caps),
        BC250_SCANOUT_CAPS_DIRECT_FLIP,1920,1200};
    // Positive: opened client BGRA8 (PRIMARY|SCANOUT, v3) + created non-shared compositor BGRA8 (PRIMARY only).
    {
        RuntimeSurface client,comp;
        init_client(client,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,
            BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
        init_compositor(comp,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0,BC250_SURFACE_RESOURCE_PRIMARY);
        const bc250_direct_flip_resource cr=direct_flip_resource_of(client);
        const bc250_direct_flip_resource dr=direct_flip_resource_of(comp);
        CHECK(bc250_direct_flip_reason(&caps,&cr,&dr,0)==BC250_DIRECT_FLIP_OK);
        CHECK(bc250_direct_flip_reason(&caps,&cr,&dr,BC250_DIRECT_FLIP_CHECK_IMMEDIATE)==BC250_DIRECT_FLIP_OK);
        CHECK(direct_flip_supported(caps,&client,&comp,0));
        CHECK(direct_flip_reason(caps,&client,&comp,0)==BC250_DIRECT_FLIP_OK);
        CHECK(direct_flip_reason(caps,&comp,&client,0)==BC250_DIRECT_FLIP_SIDES);
        CHECK(direct_flip_supported(caps,&client,&comp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE));
        // Reversed sides: created as client + opened as compositor -> SIDES refusal.
        CHECK(bc250_direct_flip_reason(&caps,&dr,&cr,0)==BC250_DIRECT_FLIP_SIDES);
        CHECK(!direct_flip_supported(caps,&comp,&client,0));
        // Same resource -> HANDLE refusal (through direct_flip_supported).
        CHECK(!direct_flip_supported(caps,&client,&client,0));
        CHECK(bc250_direct_flip_reason(&caps,nullptr,&dr,0)==BC250_DIRECT_FLIP_HANDLE);
        // Closed or absent caps -> GATED.
        bc250_scanout_caps closed=caps; closed.flags=0;
        CHECK(bc250_direct_flip_reason(&closed,&cr,&dr,0)==BC250_DIRECT_FLIP_GATED);
        CHECK(bc250_direct_flip_reason(nullptr,&cr,&dr,0)==BC250_DIRECT_FLIP_GATED);
        CHECK(!direct_flip_supported(closed,&client,&comp,0));
        // Client missing SCANOUT -> CLIENT_SCANNABLE.
        RuntimeSurface noScan;
        init_client(noScan,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,BC250_SURFACE_RESOURCE_PRIMARY);
        const bc250_direct_flip_resource nsr=direct_flip_resource_of(noScan);
        CHECK(bc250_direct_flip_reason(&caps,&nsr,&dr,0)==BC250_DIRECT_FLIP_CLIENT_SCANNABLE);
        // Client with legacy v2 record -> CLIENT_SCANNABLE.
        RuntimeSurface v2Client;
        init_client(v2Client,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,
            BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
        v2Client.record.Version=2;
        const bc250_direct_flip_resource v2r=direct_flip_resource_of(v2Client);
        CHECK(bc250_direct_flip_reason(&caps,&v2r,&dr,0)==BC250_DIRECT_FLIP_CLIENT_SCANNABLE);
        // Client DISPLAYABLE|SCANOUT without PRIMARY -> PRIMARY.
        RuntimeSurface disp;
        init_client(disp,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,
            BC250_SURFACE_RESOURCE_DISPLAYABLE|BC250_SURFACE_RESOURCE_SCANOUT);
        const bc250_direct_flip_resource dispr=direct_flip_resource_of(disp);
        CHECK(bc250_direct_flip_reason(&caps,&dispr,&dr,0)==BC250_DIRECT_FLIP_PRIMARY);
        // Shared compositor without SCANOUT -> COMPOSITOR_SCANNABLE.
        RuntimeSurface sharedComp;
        init_compositor(sharedComp,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,1,BC250_SURFACE_RESOURCE_PRIMARY);
        const bc250_direct_flip_resource scr=direct_flip_resource_of(sharedComp);
        CHECK(bc250_direct_flip_reason(&caps,&cr,&scr,0)==BC250_DIRECT_FLIP_COMPOSITOR_SCANNABLE);
        // Mismatched source geometry -> SOURCE_GEOMETRY.
        bc250_scanout_caps otherMode=caps; otherMode.post_height=1080;
        CHECK(bc250_direct_flip_reason(&otherMode,&cr,&dr,0)==BC250_DIRECT_FLIP_SOURCE_GEOMETRY);
        // Mismatched pitch -> PITCH.
        RuntimeSurface badPitch;
        init_client(badPitch,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7936,
            BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
        const bc250_direct_flip_resource bpr=direct_flip_resource_of(badPitch);
        CHECK(bc250_direct_flip_reason(&caps,&bpr,&dr,0)==BC250_DIRECT_FLIP_PITCH);
        // Asymmetric compositor VidPnSourceId truth table (P019.6 Pre 6c):
        // - MULTI_SOURCE set (active_sources == 0 or >= 2): refuse ALL pairs (implicit or explicit).
        // - SourceCount = 4, active_sources = 1, single_active_source = 0 or 1: admit matching active_src,
        //   reject other sources and any source >= source_count.
        {
            bc250_scanout_caps multiCaps=caps;
            multiCaps.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,2u,0u);
            bc250_scanout_caps zeroCaps=caps;
            zeroCaps.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,0u,0u);
            bc250_scanout_caps src4Act0=caps;
            src4Act0.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,1u,0u);
            bc250_scanout_caps src4Act1=caps;
            src4Act1.flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,1u,1u);
            RuntimeSurface cl,cp;
            init_client(cl,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,
                BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
            init_compositor(cp,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0,BC250_SURFACE_RESOURCE_PRIMARY);
            cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED; cp.vidpn_source=0;
            CHECK(direct_flip_reason(caps,&cl,&cp,0)==BC250_DIRECT_FLIP_OK);
            CHECK(direct_flip_reason(src4Act0,&cl,&cp,0)==BC250_DIRECT_FLIP_OK);
            CHECK(direct_flip_reason(multiCaps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(zeroCaps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            // Single-source active 0 rejects explicit non-zero sources (1, 2, 4) in normal and IMMEDIATE modes.
            cp.vidpn_source=1;
            CHECK(direct_flip_reason(caps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(src4Act0,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(caps,&cl,&cp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cl.vidpn_source=1;
            CHECK(direct_flip_reason(caps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(caps,&cl,&cp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cp.vidpn_source=4; cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
            CHECK(direct_flip_reason(src4Act0,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            // SourceCount = 4, active_sources = 1, single_active_source = 1 admits source 1 and refuses 0 / 4.
            cp.vidpn_source=1; cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
            CHECK(direct_flip_reason(src4Act1,&cl,&cp,0)==BC250_DIRECT_FLIP_OK);
            cl.vidpn_source=1;
            CHECK(direct_flip_reason(src4Act1,&cl,&cp,0)==BC250_DIRECT_FLIP_OK);
            cl.vidpn_source=0;
            CHECK(direct_flip_reason(src4Act1,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cl.vidpn_source=4;
            CHECK(direct_flip_reason(src4Act1,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED; cp.vidpn_source=0;
            CHECK(direct_flip_reason(src4Act1,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            // MULTI_SOURCE stands down ALL explicit pairs too.
            cp.vidpn_source=1; cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
            CHECK(direct_flip_reason(multiCaps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cl.vidpn_source=1;
            CHECK(direct_flip_reason(multiCaps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            cl.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED; cp.vidpn_source=BC250_VIDPN_SOURCE_UNINITIALIZED;
            CHECK(direct_flip_reason(caps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(multiCaps,&cl,&cp,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            // App-side created primaries also respect source_count and active_src when evaluated with caps.
            RuntimeSurface appA,appB;
            init_compositor(appA,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0,BC250_SURFACE_RESOURCE_PRIMARY);
            init_compositor(appB,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0,BC250_SURFACE_RESOURCE_PRIMARY);
            appA.scanout=true; appB.scanout=true;
            appA.vidpn_source=1; appB.vidpn_source=1;
            CHECK(direct_flip_reason(src4Act1,&appA,&appB,0)==BC250_DIRECT_FLIP_OK);
            CHECK(direct_flip_reason(src4Act0,&appA,&appB,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            CHECK(direct_flip_reason(multiCaps,&appA,&appB,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
            appA.vidpn_source=4; appB.vidpn_source=4;
            CHECK(direct_flip_reason(src4Act1,&appA,&appB,0)==BC250_DIRECT_FLIP_VIDPN_SOURCE);
        }
    }
    // Cross-format RGBA8 client + BGRA8 compositor: admitted with PLANE_FORMATS when flags==0,
    // refused by K4 with D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE.
    {
        RuntimeSurface client,comp;
        init_client(client,DXGI_FORMAT_R8G8B8A8_UNORM,1920,1200,7680,
            BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
        init_compositor(comp,DXGI_FORMAT_B8G8R8A8_UNORM,1920,1200,7680,0,BC250_SURFACE_RESOURCE_PRIMARY);
        const bc250_direct_flip_resource cr=direct_flip_resource_of(client);
        const bc250_direct_flip_resource dr=direct_flip_resource_of(comp);
        CHECK(bc250_direct_flip_reason(&caps,&cr,&dr,0)==BC250_DIRECT_FLIP_FORMAT);
        bc250_scanout_caps planeCaps=caps; planeCaps.flags|=BC250_SCANOUT_CAPS_PLANE_FORMATS;
        CHECK(bc250_direct_flip_reason(&planeCaps,&cr,&dr,0)==BC250_DIRECT_FLIP_OK);
        CHECK(direct_flip_supported(planeCaps,&client,&comp,0));
        CHECK(bc250_direct_flip_reason(&planeCaps,&cr,&dr,BC250_DIRECT_FLIP_CHECK_IMMEDIATE)==
              BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE);
        CHECK(!direct_flip_supported(planeCaps,&client,&comp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE));
        // sRGB swapchain parity: B8G8R8A8_UNORM_SRGB over B8G8R8A8_UNORM admitted normal & immediate;
        // R8G8B8A8_UNORM_SRGB over B8G8R8A8_UNORM admitted with PLANE_FORMATS when non-immediate,
        // refused with IMMEDIATE_SWIZZLE when immediate; opaque B8G8R8X8 views stay refused.
        {
            RuntimeSurface bgraSrgb,rgbaSrgb,bgrx,bgrxSrgb;
            init_client(bgraSrgb,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,1920,1200,7680,
                BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
            const bc250_direct_flip_resource bsr=direct_flip_resource_of(bgraSrgb);
            CHECK(bc250_direct_flip_reason(&caps,&bsr,&dr,0)==BC250_DIRECT_FLIP_OK);
            CHECK(bc250_direct_flip_reason(&caps,&bsr,&dr,BC250_DIRECT_FLIP_CHECK_IMMEDIATE)==BC250_DIRECT_FLIP_OK);
            CHECK(direct_flip_supported(caps,&bgraSrgb,&comp,0));
            CHECK(direct_flip_supported(caps,&bgraSrgb,&comp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE));
            init_client(rgbaSrgb,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,1920,1200,7680,
                BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
            const bc250_direct_flip_resource rsr=direct_flip_resource_of(rgbaSrgb);
            CHECK(bc250_direct_flip_reason(&caps,&rsr,&dr,0)==BC250_DIRECT_FLIP_FORMAT);
            CHECK(bc250_direct_flip_reason(&planeCaps,&rsr,&dr,0)==BC250_DIRECT_FLIP_OK);
            CHECK(direct_flip_supported(planeCaps,&rgbaSrgb,&comp,0));
            CHECK(bc250_direct_flip_reason(&planeCaps,&rsr,&dr,BC250_DIRECT_FLIP_CHECK_IMMEDIATE)==
                  BC250_DIRECT_FLIP_IMMEDIATE_SWIZZLE);
            CHECK(!direct_flip_supported(planeCaps,&rgbaSrgb,&comp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE));
            init_client(bgrx,DXGI_FORMAT_B8G8R8X8_UNORM,1920,1200,7680,
                BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
            init_client(bgrxSrgb,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,1920,1200,7680,
                BC250_SURFACE_RESOURCE_PRIMARY|BC250_SURFACE_RESOURCE_SCANOUT);
            const bc250_direct_flip_resource xr=direct_flip_resource_of(bgrx);
            const bc250_direct_flip_resource xsr=direct_flip_resource_of(bgrxSrgb);
            CHECK(bc250_direct_flip_reason(&planeCaps,&xr,&dr,0)==BC250_DIRECT_FLIP_FORMAT);
            CHECK(bc250_direct_flip_reason(&planeCaps,&xsr,&dr,0)==BC250_DIRECT_FLIP_FORMAT);
        }
        // End-to-end through pfnCheckDirectFlipSupport on a DeviceOwner backed by adapter_query.
        DeviceOwner owner;
        ScanoutSource src{}; src.adapter=&adapterIdentity; src.query=adapter_query;
        src.switch_state=ScanoutPrimarySwitch::On; src.desktop_route=desktop_double;
        owner.set_scanout(src);
        DdiDeviceHandle devStorage{&owner};
        D3D10DDI_HDEVICE hDev{}; hDev.pDrvPrivate=&devStorage;
        DdiResource rc{},rd{}; rc.runtime_surface=&client; rd.runtime_surface=&comp;
        D3D10DDI_HRESOURCE hClient{},hComp{}; hClient.pDrvPrivate=&rc; hComp.pDrvPrivate=&rd;
        const auto ddi=make_wddm2_0_device_table();
        const UINT savedFlags=trailerFlags;
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_PLANE_FORMATS;
        BOOL supported=FALSE;
        ddi.pfnCheckDirectFlipSupport(hDev,hClient,hComp,0,&supported);
        CHECK(supported==TRUE);
        supported=TRUE;
        ddi.pfnCheckDirectFlipSupport(hDev,hClient,hComp,D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE,&supported);
        CHECK(supported==FALSE);
        trailerFlags=0;
        supported=TRUE;
        ddi.pfnCheckDirectFlipSupport(hDev,hClient,hComp,0,&supported);
        CHECK(supported==FALSE);
        // MPO caps, group caps, and color space support through the DXGI 1.4 table.
        const auto dxgi=make_dxgi1_4_device_table();
        const DXGI_DDI_HDEVICE dxgiDev=reinterpret_cast<DXGI_DDI_HDEVICE>(&devStorage);
        // Without MPO flag: BD-198 safe S_OK defaults (1 plane, 0 capability groups, color space unsupported).
        DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS mpoCaps{};
        mpoCaps.hDevice=dxgiDev; mpoCaps.VidPnSourceId=0;
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==0);
        DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT cs{};
        cs.hDevice=dxgiDev; cs.VidPnSourceId=0; cs.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709; cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && !cs.Supported);
        // With DIRECT_FLIP|MPO: 1 plane, 1 capability group, BGRA8 sRGB supported.
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO;
        mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==1);
        DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS grp{};
        grp.hDevice=dxgiDev; grp.VidPnSourceId=0; grp.GroupIndex=0;
        CHECK(dxgi.pfnGetMultiplaneOverlayGroupCaps(&grp)==S_OK &&
              grp.MultiplaneOverlayGroupCaps.NumPlanes==1 &&
              grp.MultiplaneOverlayGroupCaps.MaxStretchFactor==float(BC250_MPO_MAX_STRETCH_MILLI)/1000.0f &&
              grp.MultiplaneOverlayGroupCaps.MaxShrinkFactor==float(BC250_MPO_MAX_SHRINK_MILLI)/1000.0f &&
              grp.MultiplaneOverlayGroupCaps.OverlayCaps==(DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB|
                  DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_BILINEAR_FILTER|
                  DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_HIGH_FILTER));
        grp.GroupIndex=1;
        CHECK(dxgi.pfnGetMultiplaneOverlayGroupCaps(&grp)==E_INVALIDARG);
        cs.Format=DXGI_FORMAT_B8G8R8A8_UNORM; cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709; cs.Supported=FALSE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==TRUE);
        cs.Format=DXGI_FORMAT_R8G8B8A8_UNORM; cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==FALSE);
        cs.Format=DXGI_FORMAT_B8G8R8A8_UNORM; cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==FALSE);
        // Legacy single-source (source_count == 1) refuses VidPnSourceId == 1 and UNINITIALIZED;
        // 4-source trailer admits VidPnSourceId == 1 (< 4) and refuses VidPnSourceId == 4 (>= 4).
        mpoCaps.VidPnSourceId=1; mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==0);
        cs.VidPnSourceId=1; cs.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709; cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==FALSE);
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO|
            bc250_scanout_pack_source_topology(4u,1u,1u);
        mpoCaps.VidPnSourceId=1; mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==1);
        mpoCaps.VidPnSourceId=4; mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==0);
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO;
        mpoCaps.VidPnSourceId=D3DDDI_ID_UNINITIALIZED; mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==0);
        cs.VidPnSourceId=D3DDDI_ID_UNINITIALIZED; cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==FALSE);
        // VBlankPacer source selection: explicit preferred source wins over fallback; UNINITIALIZED uses fallback.
        static_assert(VBlankPacer::select_source(1u,0u)==1u);
        static_assert(VBlankPacer::select_source(0u,1u)==0u);
        static_assert(VBlankPacer::select_source(BC250_VIDPN_SOURCE_UNINITIALIZED,2u)==2u);
        CHECK(VBlankPacer::select_source(1u,0u)==1u &&
              VBlankPacer::select_source(0u,1u)==0u &&
              VBlankPacer::select_source(BC250_VIDPN_SOURCE_UNINITIALIZED,2u)==2u);
        // With MPO_PLANE1 + PLANE_FORMATS + SOURCE_MODE_10BIT: 2 planes, RGBA8 and RGB10A2 admitted, FP16 refused.
        trailerFlags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_MPO|BC250_SCANOUT_CAPS_MPO_PLANE1|
            BC250_SCANOUT_CAPS_PLANE_FORMATS|BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        mpoCaps.VidPnSourceId=0; mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==2 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==1);
        const auto dxgi161=make_dxgi1_6_1_device_table();
        mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi161.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==2 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==1);
        // DXGI 1.2 base table stays on safe 1-plane / 0-group defaults even when MPO is active.
        const auto dxgi12=make_dxgi_device_table();
        mpoCaps.MultiplaneOverlayCaps={};
        CHECK(dxgi12.pfnGetMultiplaneOverlayCaps(&mpoCaps)==S_OK &&
              mpoCaps.MultiplaneOverlayCaps.MaxPlanes==1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups==0);
        grp.GroupIndex=0; grp.MultiplaneOverlayGroupCaps={};
        CHECK(dxgi.pfnGetMultiplaneOverlayGroupCaps(&grp)==S_OK && grp.MultiplaneOverlayGroupCaps.NumPlanes==2);
        cs.VidPnSourceId=0; cs.ColorSpace=D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        cs.Format=DXGI_FORMAT_R8G8B8A8_UNORM; cs.Supported=FALSE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==TRUE);
        cs.Format=DXGI_FORMAT_R10G10B10A2_UNORM; cs.Supported=FALSE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==TRUE);
        cs.Format=DXGI_FORMAT_R16G16B16A16_FLOAT; cs.Supported=TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlayColorSpaceSupport(&cs)==S_OK && cs.Supported==FALSE);
        trailerFlags=savedFlags;
    }
}
void mpo_present_ddi_status() {
    // End-to-end BD-170 status mapping through present_mpo_work (DXGI 1.4 and DXGI 1.6.1 MPO present entries).
    static ID3D11Device *mpoDev=nullptr;
    static ID3D11DeviceContext *mpoCtx=nullptr;
    static HRESULT mpoSubmitHr=S_OK,mpoCbHr=S_OK,mpoSignalHr=S_OK;
    static int mpoId=0,mpoPresentCtx=0,mpoOpaque=0;
    static UINT64 mpoCpu=0;
    struct MpoEngine final : IBc250DxvkDevice4 {
        ULONG refs=1;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
            if (id!=__uuidof(IBc250DxvkDevice4)) { *out=nullptr; return E_NOINTERFACE; }
            *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override { return --refs; }
        HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override { return mpoDev->QueryInterface(id,out); }
        HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override { return mpoCtx->QueryInterface(id,out); }
        HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *,VkImageCreateInfo *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return mpoSubmitHr; }
        HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
        HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
    };
    static MpoEngine mpoEngine;
    static VkPhysicalDeviceFeatures2 mpoFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    struct MpoCallbacks {
        static VkResult VKAPI_PTR vkCreateInstance(const VkInstanceCreateInfo *,const VkAllocationCallbacks *,VkInstance *o) {
            *o=reinterpret_cast<VkInstance>(1); return VK_SUCCESS;
        }
        static void VKAPI_PTR vkDestroyInstance(VkInstance,const VkAllocationCallbacks *) {}
        static VkResult VKAPI_PTR vkEnumeratePhysicalDevices(VkInstance,uint32_t *c,VkPhysicalDevice *o) {
            *c=1; if (o) *o=reinterpret_cast<VkPhysicalDevice>(2); return VK_SUCCESS;
        }
        static void VKAPI_PTR vkGetPhysicalDeviceProperties2(VkPhysicalDevice,VkPhysicalDeviceProperties2 *o) {
            auto *id=static_cast<VkPhysicalDeviceIDProperties *>(o->pNext); UINT64 l=1; std::memcpy(id->deviceLUID,&l,sizeof(l)); id->deviceLUIDValid=VK_TRUE;
        }
        static VkResult VKAPI_PTR vkCreateDevice(VkPhysicalDevice,const VkDeviceCreateInfo *,const VkAllocationCallbacks *,VkDevice *o) {
            *o=reinterpret_cast<VkDevice>(3); return VK_SUCCESS;
        }
        static void VKAPI_PTR vkDestroyDevice(VkDevice,const VkAllocationCallbacks *) {}
        static void VKAPI_PTR vkGetDeviceQueue(VkDevice,uint32_t,uint32_t,VkQueue *o) {
            *o=reinterpret_cast<VkQueue>(4);
        }
        static PFN_vkVoidFunction VKAPI_PTR vkGet(VkInstance,const char *name) {
            if (!std::strcmp(name,"vkCreateInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateInstance);
            if (!std::strcmp(name,"vkDestroyInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyInstance);
            if (!std::strcmp(name,"vkEnumeratePhysicalDevices")) return reinterpret_cast<PFN_vkVoidFunction>(vkEnumeratePhysicalDevices);
            if (!std::strcmp(name,"vkGetPhysicalDeviceProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetPhysicalDeviceProperties2);
            if (!std::strcmp(name,"vkCreateDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateDevice);
            if (!std::strcmp(name,"vkDestroyDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyDevice);
            if (!std::strcmp(name,"vkGetDeviceQueue")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceQueue);
            return nullptr;
        }
        static HRESULT APIENTRY createContextVirtual(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL *o) { o->hContext=&mpoPresentCtx; return S_OK; }
        static HRESULT APIENTRY destroyContext(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
        static HRESULT APIENTRY destroySync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { return S_OK; }
        static HRESULT APIENTRY createSync2(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *o) {
            o->hSyncObject=62; o->Info.MonitoredFence.FenceValueCPUVirtualAddress=&mpoCpu; return S_OK;
        }
        static HRESULT APIENTRY waitSync(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *) { return S_OK; }
        static HRESULT APIENTRY signalSync2(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *i) {
            if (SUCCEEDED(mpoSignalHr)) mpoCpu=i->MonitoredFenceValueArray[0];
            return mpoSignalHr;
        }
        static HRESULT APIENTRY presentMpo(HANDLE,const DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY *) { return mpoCbHr; }
        static HRESULT APIENTRY presentMpo1(HANDLE,const DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY1 *) { return mpoCbHr; }
        static HRESULT APIENTRY queryReqs(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_DEVICE_REQUIREMENTS *o) { o->Features=&mpoFeatures; return S_OK; }
        static void APIENTRY freeReqs(BC250_DXVK_DEVICE_REQUIREMENTS *) {}
        static HRESULT APIENTRY adapterInfo(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_ADAPTER_INFO *o) { o->MaxFeatureLevel=D3D_FEATURE_LEVEL_11_0; return S_OK; }
        static HRESULT APIENTRY createEngine(const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **o) { mpoEngine.refs=1; *o=&mpoEngine; return S_OK; }
    };
    const HMODULE mod=LoadLibraryExW(L"d3d11.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32); CHECK(mod);
    const auto createD3d=reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(mod,"D3D11CreateDevice")); CHECK(createD3d);
    CHECK(SUCCEEDED(createD3d(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&mpoDev,nullptr,&mpoCtx)));
    D3D11_TEXTURE2D_DESC texDesc{}; texDesc.Width=4; texDesc.Height=4; texDesc.MipLevels=1; texDesc.ArraySize=1;
    texDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM; texDesc.SampleDesc.Count=1; texDesc.Usage=D3D11_USAGE_DEFAULT;
    ID3D11Texture2D *tex=nullptr; CHECK(mpoDev->CreateTexture2D(&texDesc,nullptr,&tex)==S_OK);
    DdiResource res{}; res.object=tex; res.present_allocation=120; res.present_subresource=0;

    D3DDDI_DEVICECALLBACKS kt{};
    kt.pfnCreateContextVirtualCb=MpoCallbacks::createContextVirtual;
    kt.pfnDestroyContextCb=MpoCallbacks::destroyContext;
    kt.pfnDestroySynchronizationObjectCb=MpoCallbacks::destroySync;
    kt.pfnCreateSynchronizationObject2Cb=MpoCallbacks::createSync2;
    kt.pfnWaitForSynchronizationObjectFromGpuCb=MpoCallbacks::waitSync;
    kt.pfnSignalSynchronizationObjectFromGpu2Cb=MpoCallbacks::signalSync2;
    D3D10DDI_CORELAYER_DEVICECALLBACKS um{}; um.pfnSetErrorCb=count_error;
    DXGI_DDI_BASE_CALLBACKS dxgiCb{};
    dxgiCb.pfnPresentMultiplaneOverlayCb=MpoCallbacks::presentMpo;
    dxgiCb.pfnPresentMultiplaneOverlay1Cb=MpoCallbacks::presentMpo1;
    BC250_DXVK_ENGINE_FUNCS funcs{
        sizeof(funcs),kRequiredEngineAbi,
        MpoCallbacks::queryReqs,
        MpoCallbacks::freeReqs,
        MpoCallbacks::adapterInfo,
        MpoCallbacks::createEngine
    };
    BC250_DXVK_SHELL_SERVICES services{}; services.Size=sizeof(services);
    const auto dxgi14=make_dxgi1_4_device_table();
    const auto dxgi161=make_dxgi1_6_1_device_table();

    auto run_case=[&](bool v161,HRESULT submitHr,HRESULT cbHr,HRESULT signalHr,bool badPlane) -> HRESULT {
        DeviceOwner owner; DdiDeviceHandle storage{&owner};
        D3D10DDIARG_CREATEDEVICE args{};
        args.Interface=v161 ? D3DWDDM2_2_DDI_INTERFACE_VERSION : D3DWDDM2_0_DDI_INTERFACE_VERSION;
        args.Version=v161 ? (UINT(D3DWDDM2_2_DDI_BUILD_VERSION)<<16) : (UINT(D3DWDDM2_0_DDI_BUILD_VERSION)<<16);
        args.hRTDevice.handle=&mpoId; args.pKTCallbacks=&kt; args.pUMCallbacks=&um;
        args.DXGIBaseDDI.pDXGIBaseCallbacks=&dxgiCb;
        { RuntimeDomain::Scope s(owner.runtime().domain); CHECK(owner.initialize(args,1,MpoCallbacks::vkGet,funcs,D3D_FEATURE_LEVEL_11_0,services)==S_OK); }
        mpoSubmitHr=submitHr; mpoCbHr=cbHr; mpoSignalHr=signalHr;
        HRESULT result=E_FAIL;
        if (v161) {
            DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY a{};
            DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY1 plane{};
            plane.Enabled=TRUE;
            plane.hResource=badPlane ? 0 : reinterpret_cast<DXGI_DDI_HRESOURCE>(&res);
            a.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
            a.pDXGIContext=&mpoOpaque; a.PresentPlaneCount=1; a.pPresentPlanes=&plane;
            result=dxgi161.pfnPresentMultiplaneOverlay1(&a);
        } else {
            DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 a{};
            DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY1 plane{};
            plane.Enabled=TRUE;
            plane.hResource=badPlane ? 0 : reinterpret_cast<DXGI_DDI_HRESOURCE>(&res);
            a.hDevice=reinterpret_cast<DXGI_DDI_HDEVICE>(&storage);
            a.pDXGIContext=&mpoOpaque; a.PresentPlaneCount=1; a.pPresentPlanes=&plane;
            result=dxgi14.pfnPresentMultiplaneOverlay1(&a);
        }
        { RuntimeDomain::Scope s(owner.runtime().domain); (void)owner.close(); }
        return result;
    };
    for (bool v161:{false,true}) {
        // Occluded success status -> S_OK
        CHECK(run_case(v161,S_OK,DXGI_STATUS_OCCLUDED,S_OK,false)==S_OK);
        // Transient kernel callback refusals -> S_OK (runtime maps kernel status)
        CHECK(run_case(v161,S_OK,E_INVALIDARG,S_OK,false)==S_OK);
        CHECK(run_case(v161,S_OK,E_FAIL,S_OK,false)==S_OK);
        // Internal failures -> D3DDDIERR_DEVICEREMOVED (never raw E_FAIL / E_INVALIDARG)
        CHECK(run_case(v161,E_FAIL,S_OK,S_OK,false)==D3DDDIERR_DEVICEREMOVED);
        CHECK(run_case(v161,S_OK,S_OK,E_FAIL,false)==D3DDDIERR_DEVICEREMOVED);
        CHECK(run_case(v161,S_OK,S_OK,S_OK,true)==D3DDDIERR_DEVICEREMOVED);
        // Device loss -> D3DDDIERR_DEVICEREMOVED
        CHECK(run_case(v161,S_OK,DXGI_ERROR_DEVICE_REMOVED,S_OK,false)==D3DDDIERR_DEVICEREMOVED);
    }
    tex->Release(); mpoCtx->Release(); mpoDev->Release(); mpoCtx=nullptr; mpoDev=nullptr;
    FreeLibrary(mod);
}
// WDDM 2.0 MapOnDefaultTextures: TextureLayout conversion, pfnGetResourceLayout, and NULL-output / planar Map semantics.
void map_default_texture_ddi() {
    // 1. convert_texture_layout and convert_resource(wddm2_0=false vs true).
    D3D11_TEXTURE_LAYOUT tl=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    CHECK(convert_texture_layout(D3DWDDM2_0DDI_TL_UNDEFINED,tl)==S_OK && tl==D3D11_TEXTURE_LAYOUT_UNDEFINED);
    CHECK(convert_texture_layout(D3DWDDM2_0DDI_TL_ROW_MAJOR,tl)==S_OK && tl==D3D11_TEXTURE_LAYOUT_ROW_MAJOR);
    // Supports64KStandardSwizzle is FALSE and DeviceDependentLayoutCount is 0 -> refused directly.
    CHECK(convert_texture_layout(D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE,tl)==DXGI_DDI_ERR_UNSUPPORTED);
    CHECK(convert_texture_layout(D3DWDDM2_0DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,tl)==DXGI_DDI_ERR_UNSUPPORTED);
    CHECK(convert_texture_layout(static_cast<D3DWDDM2_0DDI_TEXTURE_LAYOUT>(2),tl)==DXGI_DDI_ERR_UNSUPPORTED);

    D3D10DDI_MIPINFO mip2d{32,16,1,32,16,1};
    D3D11DDIARG_CREATERESOURCE arg{};
    arg.pMipInfoList=&mip2d; arg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    arg.Usage=D3D10_DDI_USAGE_DEFAULT; arg.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;
    arg.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
    arg.Format=DXGI_FORMAT_R8G8B8A8_UNORM; arg.SampleDesc={1,0}; arg.MipLevels=1; arg.ArraySize=1;
    arg.TextureLayout=static_cast<D3DWDDM2_0DDI_TEXTURE_LAYOUT>(0xcccccccc);
    ResourceDescription rd{};
    // D3D11.1 path must never touch TextureLayout.
    CHECK(convert_resource(arg,rd,false)==S_OK && rd.texture_layout==D3D11_TEXTURE_LAYOUT_UNDEFINED);
    // WDDM 2.0 path reads and validates TextureLayout.
    CHECK(convert_resource(arg,rd,true)==DXGI_DDI_ERR_UNSUPPORTED);
    arg.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
    CHECK(convert_resource(arg,rd,true)==S_OK && rd.texture_layout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR &&
          rd.texture2d.BindFlags==(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET));
    arg.TextureLayout=D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
    CHECK(convert_resource(arg,rd,true)==DXGI_DDI_ERR_UNSUPPORTED);
    arg.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
    CHECK(convert_resource(arg,rd,true)==S_OK && rd.texture_layout==D3D11_TEXTURE_LAYOUT_UNDEFINED);
    // Shared engine_layout path validates TextureLayout and CPU access on WDDM 2.0+.
    {
        auto shared=arg;
        shared.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
        shared.MapFlags=0;
        shared.MipLevels=2;
        D3D10DDI_MIPINFO mipsShared[2]={{32,16,1,32,16,1},{16,8,1,16,8,1}};
        shared.pMipInfoList=mipsShared;
        shared.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
        EngineResourceDesc ed{}; ResourceDescription cd{}; const char *why=nullptr;
        CHECK(convert_engine_resource(shared,ed,cd,&why,true)==E_NOTIMPL &&
              !std::strcmp(why,BC250_SR_WHY_MISC));
        shared.TextureLayout=D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
        CHECK(convert_engine_resource(shared,ed,cd,&why,true)==DXGI_DDI_ERR_UNSUPPORTED);
        // Single-mip single-array DEFAULT shared + CPU-accessible UNDEFINED, ROW_MAJOR, and NV12 route through S26R.
        shared.MipLevels=1; shared.ArraySize=1; shared.pMipInfoList=&mipsShared[0];
        shared.Usage=D3D10_DDI_USAGE_DEFAULT;
        shared.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
        shared.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
        CHECK(engine_layout_resource(shared) && convert_engine_resource(shared,ed,cd,&why,true)==S_OK &&
              !ed.buffer && ed.texture.CPUAccessFlags==(D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE) &&
              ed.texture.TextureLayout==D3D11_TEXTURE_LAYOUT_UNDEFINED);
        shared.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
        CHECK(engine_layout_resource(shared) && convert_engine_resource(shared,ed,cd,&why,true)==S_OK &&
              !ed.buffer && ed.texture.TextureLayout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR &&
              ed.texture.CPUAccessFlags==(D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE));
        // Shared CPU-accessible NV12 routes to S26R (not LB7A).
        auto sharedNv12=shared;
        sharedNv12.Format=DXGI_FORMAT_NV12; sharedNv12.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
        sharedNv12.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
        CHECK(engine_layout_resource(sharedNv12) && convert_engine_resource(sharedNv12,ed,cd,&why,true)==S_OK &&
              ed.texture.Format==DXGI_FORMAT_NV12 &&
              ed.texture.CPUAccessFlags==(D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE));
        // Negative: IMMUTABLE + CPU refused.
        auto immCpu=shared; immCpu.Usage=D3D10_DDI_USAGE_IMMUTABLE; immCpu.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
        CHECK(engine_layout_resource(immCpu) && FAILED(convert_engine_resource(immCpu,ed,cd,&why,true)));
        // c9edf01d: shared ROW_MAJOR D32_FLOAT with BindFlags == 0 is admitted; BIND_DEPTH_STENCIL stays refused.
        auto sharedD32=shared;
        sharedD32.Format=DXGI_FORMAT_D32_FLOAT;
        sharedD32.BindFlags=0;
        sharedD32.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
        sharedD32.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
        CHECK(engine_layout_resource(sharedD32) && convert_engine_resource(sharedD32,ed,cd,&why,true)==S_OK &&
              ed.texture.Format==DXGI_FORMAT_D32_FLOAT && ed.texture.BindFlags==0 &&
              ed.texture.TextureLayout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR);
        sharedD32.BindFlags=D3D10_DDI_BIND_DEPTH_STENCIL;
        CHECK(convert_engine_resource(sharedD32,ed,cd,&why,true)==E_NOTIMPL && !std::strcmp(why,BC250_SR_WHY_MISC));
    }
    // c9edf01d: STAGING + TL_ROW_MAJOR succeeds for both 2D and 3D textures on WDDM 2.0.
    {
        D3D11DDIARG_CREATERESOURCE stg{};
        stg.pMipInfoList=&mip2d; stg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
        stg.Usage=D3D10_DDI_USAGE_STAGING; stg.BindFlags=0;
        stg.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
        stg.Format=DXGI_FORMAT_R8G8B8A8_UNORM; stg.SampleDesc={1,0}; stg.MipLevels=1; stg.ArraySize=1;
        stg.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
        CHECK(convert_resource(stg,rd,true)==S_OK && rd.texture2d.Usage==D3D11_USAGE_STAGING &&
              rd.texture_layout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR);
        D3D10DDI_MIPINFO mip3dStg{16,8,4,16,8,4};
        stg.pMipInfoList=&mip3dStg; stg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D;
        CHECK(convert_resource(stg,rd,true)==S_OK && rd.texture3d.Usage==D3D11_USAGE_STAGING &&
              rd.texture_layout==D3D11_TEXTURE_LAYOUT_ROW_MAJOR);
    }
    // 3D texture honors TextureLayout validation on WDDM 2.0 too.
    D3D10DDI_MIPINFO mip3d{16,8,4,16,8,4};
    arg.pMipInfoList=&mip3d; arg.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D;
    arg.TextureLayout=D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
    CHECK(convert_resource(arg,rd,true)==DXGI_DDI_ERR_UNSUPPORTED);
    arg.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
    CHECK(convert_resource(arg,rd,true)==S_OK && rd.texture_layout==D3D11_TEXTURE_LAYOUT_UNDEFINED);
    // Buffer ignores TextureLayout even on WDDM 2.0.
    D3D10DDI_MIPINFO mipBuf{256,1,1,256,1,1};
    arg.pMipInfoList=&mipBuf; arg.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
    arg.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE; arg.Format=DXGI_FORMAT_UNKNOWN;
    arg.TextureLayout=D3DWDDM2_0DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0;
    CHECK(convert_resource(arg,rd,true)==S_OK && rd.texture_layout==D3D11_TEXTURE_LAYOUT_UNDEFINED);

    // 2. pfnGetResourceLayout on the WDDM 2.0 device table.
    const auto t=make_wddm2_0_device_table();
    CHECK(t.pfnGetResourceLayout!=nullptr);
    DeviceOwner owner; owner.runtime().UMCallbacks.pfnSetErrorCb=count_error;
    DdiDeviceHandle devHandle{&owner}; D3D10DDI_HDEVICE hDev{}; hDev.pDrvPrivate=&devHandle;
    reported=0;

    // Mappable DEFAULT + UNDEFINED 2D texture with 2 mips and 2 array slices -> ROW_MAJOR with exact pitches.
    DdiResource tex2d{};
    tex2d.dimension=D3D10DDIRESOURCE_TEXTURE2D; tex2d.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    tex2d.width=32; tex2d.height=16; tex2d.depth=1; tex2d.mip_levels=2; tex2d.array_size=2;
    tex2d.usage=D3D11_USAGE_DEFAULT; tex2d.cpu_access=D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE;
    tex2d.texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    D3D10DDI_HRESOURCE hRes{}; hRes.pDrvPrivate=&tex2d;
    D3DKMT_HANDLE alloc=77; D3DWDDM2_0DDI_TEXTURE_LAYOUT layout=D3DWDDM2_0DDI_TL_UNDEFINED;
    UINT mipTransition=99;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT subs[4]{};
    t.pfnGetResourceLayout(hDev,hRes,4,&alloc,&layout,&mipTransition,subs);
    CHECK(reported==0 && alloc==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR && mipTransition==0);
    CHECK(subs[0].BaseOffset==0 && subs[0].RowPitch==128 && subs[0].DepthPitch==2048);
    CHECK(subs[1].BaseOffset==0 && subs[1].RowPitch==64 && subs[1].DepthPitch==512);
    CHECK(subs[2].BaseOffset==0 && subs[2].RowPitch==128 && subs[2].DepthPitch==2048);
    CHECK(subs[3].BaseOffset==0 && subs[3].RowPitch==64 && subs[3].DepthPitch==512);
    CHECK(!subs[0].PreswizzleOffsets.RowByteOffset && !subs[0].PreswizzleOffsets.ColumnOffset &&
          !subs[0].PreswizzleOffsets.DepthOffset);
    // Optional pSubresourceLayout == nullptr succeeds cleanly.
    t.pfnGetResourceLayout(hDev,hRes,4,&alloc,&layout,&mipTransition,nullptr);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR);

    // Texture1D, Texture3D, Buffer, YUY2, R8G8_B8G8_UNORM, P010, P016, BC1.
    DdiResource tex1d{};
    tex1d.dimension=D3D10DDIRESOURCE_TEXTURE1D; tex1d.format=DXGI_FORMAT_R32_FLOAT;
    tex1d.width=16; tex1d.height=1; tex1d.depth=1; tex1d.mip_levels=2; tex1d.array_size=1;
    tex1d.usage=D3D11_USAGE_DEFAULT; tex1d.cpu_access=D3D11_CPU_ACCESS_READ;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT t1Subs[2]{};
    hRes.pDrvPrivate=&tex1d;
    t.pfnGetResourceLayout(hDev,hRes,2,&alloc,&layout,&mipTransition,t1Subs);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          t1Subs[0].RowPitch==64 && t1Subs[0].DepthPitch==64 &&
          t1Subs[1].RowPitch==32 && t1Subs[1].DepthPitch==32);

    DdiResource tex3d{};
    tex3d.dimension=D3D10DDIRESOURCE_TEXTURE3D; tex3d.format=DXGI_FORMAT_R16G16_UNORM;
    tex3d.width=8; tex3d.height=4; tex3d.depth=2; tex3d.mip_levels=2; tex3d.array_size=1;
    tex3d.usage=D3D11_USAGE_DEFAULT; tex3d.cpu_access=D3D11_CPU_ACCESS_WRITE;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT t3Subs[2]{};
    hRes.pDrvPrivate=&tex3d;
    t.pfnGetResourceLayout(hDev,hRes,2,&alloc,&layout,&mipTransition,t3Subs);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          t3Subs[0].RowPitch==32 && t3Subs[0].DepthPitch==128 &&
          t3Subs[1].RowPitch==16 && t3Subs[1].DepthPitch==32);

    DdiResource bufRes{};
    bufRes.dimension=D3D10DDIRESOURCE_BUFFER; bufRes.width=512; bufRes.height=1; bufRes.depth=1;
    bufRes.mip_levels=1; bufRes.array_size=1; bufRes.usage=D3D11_USAGE_DEFAULT; bufRes.cpu_access=D3D11_CPU_ACCESS_READ;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT bufSub{};
    hRes.pDrvPrivate=&bufRes;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&bufSub);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR && bufSub.RowPitch==512 && bufSub.DepthPitch==512);

    for (DXGI_FORMAT fmt422:{DXGI_FORMAT_YUY2,DXGI_FORMAT_R8G8_B8G8_UNORM}) {
        DdiResource yuy{};
        yuy.dimension=D3D10DDIRESOURCE_TEXTURE2D; yuy.format=fmt422;
        yuy.width=12; yuy.height=6; yuy.depth=1; yuy.mip_levels=1; yuy.array_size=1;
        yuy.usage=D3D11_USAGE_DEFAULT; yuy.cpu_access=D3D11_CPU_ACCESS_READ;
        D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT ySub{};
        hRes.pDrvPrivate=&yuy;
        t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&ySub);
        CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR && ySub.RowPitch==24 && ySub.DepthPitch==144);
    }

    for (DXGI_FORMAT fmtP01x:{DXGI_FORMAT_P010,DXGI_FORMAT_P016}) {
        DdiResource p01x{};
        p01x.dimension=D3D10DDIRESOURCE_TEXTURE2D; p01x.format=fmtP01x;
        p01x.width=16; p01x.height=8; p01x.depth=1; p01x.mip_levels=1; p01x.array_size=1;
        p01x.usage=D3D11_USAGE_DEFAULT; p01x.cpu_access=D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE;
        D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT pSubs[2]{};
        hRes.pDrvPrivate=&p01x;
        t.pfnGetResourceLayout(hDev,hRes,2,&alloc,&layout,&mipTransition,pSubs);
        CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
              pSubs[0].BaseOffset==0 && pSubs[0].RowPitch==32 && pSubs[0].DepthPitch==256 &&
              pSubs[1].BaseOffset==256 && pSubs[1].RowPitch==32 && pSubs[1].DepthPitch==128);
    }

    // Block-compressed BC1 texture (10x6 -> 3x2 blocks, 8 bytes/block -> RowPitch=24, DepthPitch=48).
    DdiResource bc1{};
    bc1.dimension=D3D10DDIRESOURCE_TEXTURE2D; bc1.format=DXGI_FORMAT_BC1_UNORM;
    bc1.width=10; bc1.height=6; bc1.depth=1; bc1.mip_levels=1; bc1.array_size=1;
    bc1.usage=D3D11_USAGE_DEFAULT; bc1.cpu_access=D3D11_CPU_ACCESS_WRITE;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT bc1Sub{};
    hRes.pDrvPrivate=&bc1;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&bc1Sub);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR && bc1Sub.RowPitch==24 && bc1Sub.DepthPitch==48);

    // Unknown format or out-of-range subresourceCount falls back to TL_UNDEFINED with zeroed layouts.
    DdiResource badFmt=bc1; badFmt.format=DXGI_FORMAT_UNKNOWN;
    bc1Sub.RowPitch=99;
    hRes.pDrvPrivate=&badFmt;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&bc1Sub);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_UNDEFINED && bc1Sub.RowPitch==0 && bc1Sub.DepthPitch==0);

    // Planar NV12 texture (16x8): plane 0 at offset 0 (RowPitch=16, DepthPitch=128), plane 1 at offset 128 (RowPitch=16, DepthPitch=64).
    DdiResource nv12{};
    nv12.dimension=D3D10DDIRESOURCE_TEXTURE2D; nv12.format=DXGI_FORMAT_NV12;
    nv12.width=16; nv12.height=8; nv12.depth=1; nv12.mip_levels=1; nv12.array_size=1;
    nv12.usage=D3D11_USAGE_DEFAULT; nv12.cpu_access=D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT nv12Subs[2]{};
    hRes.pDrvPrivate=&nv12;
    t.pfnGetResourceLayout(hDev,hRes,2,&alloc,&layout,&mipTransition,nv12Subs);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR);
    CHECK(nv12Subs[0].BaseOffset==0 && nv12Subs[0].RowPitch==16 && nv12Subs[0].DepthPitch==128);
    CHECK(nv12Subs[1].BaseOffset==128 && nv12Subs[1].RowPitch==16 && nv12Subs[1].DepthPitch==64);

    // Non-mappable DEFAULT + UNDEFINED texture stays TL_UNDEFINED without error.
    DdiResource gpuOnly=tex2d; gpuOnly.cpu_access=0;
    hRes.pDrvPrivate=&gpuOnly;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,nullptr);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_UNDEFINED);

    // c9edf01d: STAGING + UNDEFINED textures (2D and 3D) report TL_ROW_MAJOR with exact linear pitches.
    DdiResource stg2d=tex2d;
    stg2d.usage=D3D11_USAGE_STAGING; stg2d.texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    stg2d.mip_levels=1; stg2d.array_size=1;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT stg2dSub{};
    hRes.pDrvPrivate=&stg2d;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&stg2dSub);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          stg2dSub.RowPitch==128 && stg2dSub.DepthPitch==2048);

    DdiResource stg3d=tex3d;
    stg3d.usage=D3D11_USAGE_STAGING; stg3d.texture_layout=D3D11_TEXTURE_LAYOUT_UNDEFINED;
    stg3d.mip_levels=1;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT stg3dSub{};
    hRes.pDrvPrivate=&stg3d;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&stg3dSub);
    CHECK(reported==0 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          stg3dSub.RowPitch==32 && stg3dSub.DepthPitch==128);

    // RuntimeSurface (RGB and linear NV12) reports kernel allocation and per-plane pitches/offsets.
    RuntimeSurface rs{}; rs.pitch=256; rs.desc.Height=12;
    DdiResource rtRes{}; rtRes.runtime_surface=&rs; rtRes.present_allocation=0x42;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT rtSub{};
    hRes.pDrvPrivate=&rtRes;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&rtSub);
    CHECK(reported==0 && alloc==0x42 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          rtSub.RowPitch==256 && rtSub.DepthPitch==3072);

    RuntimeSurface nvRs{};
    nvRs.nv12.Surface.Version=BC250_WDDM_NV12_VERSION;
    nvRs.nv12.Surface.Width=64; nvRs.nv12.Surface.Height=16; nvRs.nv12.Surface.Pitch=256;
    nvRs.nv12.SurfaceOffset=0; nvRs.nv12.ChromaOffset=4096; nvRs.nv12.ChromaPitch=256;
    DdiResource rtNv12{}; rtNv12.runtime_surface=&nvRs; rtNv12.present_allocation=0x43;
    D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT rtNvSubs[2]{};
    hRes.pDrvPrivate=&rtNv12;
    t.pfnGetResourceLayout(hDev,hRes,2,&alloc,&layout,&mipTransition,rtNvSubs);
    CHECK(reported==0 && alloc==0x43 && layout==D3DWDDM2_0DDI_TL_ROW_MAJOR &&
          rtNvSubs[0].BaseOffset==0 && rtNvSubs[0].RowPitch==256 && rtNvSubs[0].DepthPitch==4096 &&
          rtNvSubs[1].BaseOffset==4096 && rtNvSubs[1].RowPitch==256 && rtNvSubs[1].DepthPitch==2048);

    // NULL resource reports DEVICEREMOVED without crashing.
    hRes.pDrvPrivate=nullptr;
    t.pfnGetResourceLayout(hDev,hRes,1,&alloc,&layout,&mipTransition,&rtSub);
    CHECK(reported==1 && lastReported==D3DDDIERR_DEVICEREMOVED);

    // 3. dispatch_resource_map / dispatch_resource_unmap: NULL output, non-NULL output, and planar plane 1.
    struct MapStubContext final : ID3D11DeviceContext {
        unsigned mapCalls=0,unmapCalls=0;
        UINT lastSub=UINT(-1),lastUnmapSub=UINT(-1);
        D3D11_MAP lastType{}; UINT lastFlags=0;
        bool lastMappedNonNull=false;
        HRESULT nextHr=S_OK;
        unsigned char backing[256]{};
        UINT retRowPitch=16,retDepthPitch=192;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void **) override { return E_NOINTERFACE; }
        ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
        ULONG STDMETHODCALLTYPE Release() override { return 1; }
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
        HRESULT STDMETHODCALLTYPE Map(ID3D11Resource *,UINT sub,D3D11_MAP mapType,UINT mapFlags,
            D3D11_MAPPED_SUBRESOURCE *mapped) override {
            ++mapCalls; lastSub=sub; lastType=mapType; lastFlags=mapFlags;
            lastMappedNonNull=(mapped!=nullptr);
            if (FAILED(nextHr)) return nextHr;
            if (mapped) { mapped->pData=backing; mapped->RowPitch=retRowPitch; mapped->DepthPitch=retDepthPitch; }
            return S_OK;
        }
        void STDMETHODCALLTYPE Unmap(ID3D11Resource *,UINT sub) override { ++unmapCalls; lastUnmapSub=sub; }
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
        void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView *const *,
            ID3D11DepthStencilView *,UINT,UINT,ID3D11UnorderedAccessView *const *,const UINT *) override {}
        void STDMETHODCALLTYPE OMSetBlendState(ID3D11BlendState *,const FLOAT[4],UINT) override {}
        void STDMETHODCALLTYPE OMSetDepthStencilState(ID3D11DepthStencilState *,UINT) override {}
        void STDMETHODCALLTYPE SOSetTargets(UINT,ID3D11Buffer *const *,const UINT *) override {}
        void STDMETHODCALLTYPE DrawAuto() override {}
        void STDMETHODCALLTYPE DrawIndexedInstancedIndirect(ID3D11Buffer *,UINT) override {}
        void STDMETHODCALLTYPE DrawInstancedIndirect(ID3D11Buffer *,UINT) override {}
        void STDMETHODCALLTYPE Dispatch(UINT,UINT,UINT) override {}
        void STDMETHODCALLTYPE DispatchIndirect(ID3D11Buffer *,UINT) override {}
        void STDMETHODCALLTYPE RSSetState(ID3D11RasterizerState *) override {}
        void STDMETHODCALLTYPE RSSetViewports(UINT,const D3D11_VIEWPORT *) override {}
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
        void STDMETHODCALLTYPE OMGetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView **,
            ID3D11DepthStencilView **,UINT,UINT,ID3D11UnorderedAccessView **) override {}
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
    } stubCtx;

    // DXVA buffers have no engine object. The map still checks the DDI arguments.
    {
        unsigned char bytes[32]{};
        DdiResource input{};
        input.decoder_bytes=bytes;
        input.decoder_bytes_size=sizeof(bytes);
        D3D10DDI_MAPPED_SUBRESOURCE view{};
        CHECK(dispatch_resource_map(stubCtx,input,0,D3D10_DDI_MAP_WRITE,D3D10_DDI_MAP_FLAG_DONOTWAIT,&view)==S_OK);
        CHECK(view.pData==bytes && view.RowPitch==sizeof(bytes) && view.DepthPitch==sizeof(bytes));
        dispatch_resource_unmap(stubCtx,input,0);
        CHECK(dispatch_resource_map(stubCtx,input,1,D3D10_DDI_MAP_WRITE,0,&view)==D3DDDIERR_DEVICEREMOVED);
        CHECK(!view.pData && !view.RowPitch && !view.DepthPitch);
        CHECK(dispatch_resource_map(stubCtx,input,0,D3D10_DDI_MAP_WRITE,0,nullptr)==D3DDDIERR_DEVICEREMOVED);
        CHECK(dispatch_resource_map(stubCtx,input,0,D3D10_DDI_MAP_WRITE,0x80000000u,&view)==D3DDDIERR_DEVICEREMOVED);
        input.decoder_bytes_size=0;
        CHECK(dispatch_resource_map(stubCtx,input,0,D3D10_DDI_MAP_READ,0,&view)==D3DDDIERR_DEVICEREMOVED);
        CHECK(stubCtx.mapCalls==0 && stubCtx.unmapCalls==0);
    }
    tex2d.object=reinterpret_cast<ID3D11Resource *>(1);
    // NULL output (D3D11.3 DEFAULT + UNDEFINED) forwards nullptr to engine and succeeds.
    CHECK(dispatch_resource_map(stubCtx,tex2d,2,D3D10_DDI_MAP_READ,0,nullptr)==S_OK);
    CHECK(stubCtx.mapCalls==1 && stubCtx.lastSub==2 && !stubCtx.lastMappedNonNull && stubCtx.lastType==D3D11_MAP_READ);
    // Non-NULL output forwards &result and returns pointer + pitches.
    D3D10DDI_MAPPED_SUBRESOURCE mapped{};
    CHECK(dispatch_resource_map(stubCtx,tex2d,0,D3D10_DDI_MAP_WRITE,0,&mapped)==S_OK);
    CHECK(stubCtx.mapCalls==2 && stubCtx.lastMappedNonNull && mapped.pData==stubCtx.backing &&
          mapped.RowPitch==16 && mapped.DepthPitch==192);
    // DO_NOT_WAIT -> DXGI_DDI_ERR_WASSTILLDRAWING.
    stubCtx.nextHr=DXGI_ERROR_WAS_STILL_DRAWING;
    CHECK(dispatch_resource_map(stubCtx,tex2d,0,D3D10_DDI_MAP_READ,D3D10_DDI_MAP_FLAG_DONOTWAIT,nullptr)==
          DXGI_DDI_ERR_WASSTILLDRAWING);
    stubCtx.nextHr=S_OK;
    // Planar NV12: out-of-range subresource 2 is rejected cleanly with zero engine Map calls.
    nv12.object=reinterpret_cast<ID3D11Resource *>(2);
    const unsigned mapsBefore=stubCtx.mapCalls;
    CHECK(dispatch_resource_map(stubCtx,nv12,2,D3D10_DDI_MAP_READ,0,&mapped)==D3DDDIERR_DEVICEREMOVED &&
          stubCtx.mapCalls==mapsBefore);
    // Planar NV12 concurrent plane 0 + plane 1: plane 0 gets exact plane-0 DepthPitch (128, not combined 192),
    // first Map opens DXVK with READ_WRITE, second concurrent plane reuses the mapping with zero extra Map calls,
    // and Unmap calls context.Unmap once when the final plane unmaps.
    D3D10DDI_MAPPED_SUBRESOURCE mapped0{},mapped1{};
    CHECK(dispatch_resource_map(stubCtx,nv12,0,D3D10_DDI_MAP_READ,0,&mapped0)==S_OK);
    CHECK(stubCtx.mapCalls==mapsBefore+1 && stubCtx.lastSub==0 && stubCtx.lastType==D3D11_MAP_READ_WRITE &&
          mapped0.pData==stubCtx.backing && mapped0.RowPitch==16 && mapped0.DepthPitch==128);
    CHECK(dispatch_resource_map(stubCtx,nv12,1,D3D10_DDI_MAP_WRITE,0,&mapped1)==S_OK);
    CHECK(stubCtx.mapCalls==mapsBefore+1 &&
          mapped1.pData==stubCtx.backing+128 && mapped1.RowPitch==16 && mapped1.DepthPitch==64);
    // Re-mapping an already-mapped plane fails cleanly.
    CHECK(dispatch_resource_map(stubCtx,nv12,1,D3D10_DDI_MAP_WRITE,0,&mapped1)==D3DDDIERR_DEVICEREMOVED);
    dispatch_resource_unmap(stubCtx,nv12,0);
    CHECK(stubCtx.unmapCalls==0);
    dispatch_resource_unmap(stubCtx,nv12,1);
    CHECK(stubCtx.unmapCalls==1 && stubCtx.lastUnmapSub==0 && nv12.planar_maps==nullptr);
}
void create_resource_refused_diag() {
    // Process-wide budget starts at 16 lines per process.
    CHECK(create_refused_note_budget().load()==16u);

    // 1. step=engine, Texture2D, wddm2_0=true with ROW_MAJOR layout and MSAA/CPU flags.
    D3D10DDI_MIPINFO tex2dMips[2]={{64,32,1,64,32,1},{32,16,1,32,16,1}};
    D3D11DDIARG_CREATERESOURCE desc2d{};
    desc2d.pMipInfoList=tex2dMips;
    desc2d.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    desc2d.Usage=D3D10_DDI_USAGE_DEFAULT;
    desc2d.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;
    desc2d.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
    desc2d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    desc2d.SampleDesc={4,2};
    desc2d.MipLevels=2;
    desc2d.ArraySize=3;
    desc2d.TextureLayout=D3DWDDM2_0DDI_TL_ROW_MAJOR;
    ResourceDescription conv2d{};
    CHECK(convert_resource(desc2d,conv2d,true)==S_OK);
    char line[640]{};
    const int n2d=format_create_refused_note(line,sizeof(line),"engine",E_INVALIDARG,
        create_refusal(desc2d,E_INVALIDARG),true,desc2d,&conv2d,4242ul);
    const char *expect2d=
        "BC250: CreateResource refused: step=engine hr=80070057 reported=8007000E wddm2_0=1 dimension=3 format=28 "
        "64x32x1 mips=2 array=3 samples=4/2 usage=0 bind=00000028 cpu=00030000 misc=00000000 layout=1 tid=4242\n";
    CHECK(n2d>0 && std::strcmp(line,expect2d)==0);

    // 2. step=engine, Texture3D (WxHxD), wddm2_0=true.
    D3D10DDI_MIPINFO tex3dMips[2]={{16,8,4,16,8,4},{8,4,2,8,4,2}};
    D3D11DDIARG_CREATERESOURCE desc3d{};
    desc3d.pMipInfoList=tex3dMips;
    desc3d.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D;
    desc3d.Usage=D3D10_DDI_USAGE_DEFAULT;
    desc3d.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    desc3d.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc3d.SampleDesc={1,0};
    desc3d.MipLevels=2;
    desc3d.ArraySize=1;
    desc3d.TextureLayout=D3DWDDM2_0DDI_TL_UNDEFINED;
    ResourceDescription conv3d{};
    CHECK(convert_resource(desc3d,conv3d,true)==S_OK);
    const int n3d=format_create_refused_note(line,sizeof(line),"engine",E_INVALIDARG,
        create_refusal(desc3d,E_INVALIDARG),true,desc3d,&conv3d,99ul);
    const char *expect3d=
        "BC250: CreateResource refused: step=engine hr=80070057 reported=8007000E wddm2_0=1 dimension=4 format=10 "
        "16x8x4 mips=2 array=1 samples=1/0 usage=0 bind=00000008 cpu=00000000 misc=00000000 layout=0 tid=99\n";
    CHECK(n3d>0 && std::strcmp(line,expect3d)==0);

    // 3. step=engine, Texture1D, wddm2_0=false.
    D3D10DDI_MIPINFO tex1dMip{128,1,1,128,1,1};
    D3D11DDIARG_CREATERESOURCE desc1d{};
    desc1d.pMipInfoList=&tex1dMip;
    desc1d.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D;
    desc1d.Usage=D3D10_DDI_USAGE_DYNAMIC;
    desc1d.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    desc1d.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;
    desc1d.Format=DXGI_FORMAT_R32_FLOAT;
    desc1d.SampleDesc={1,0};
    desc1d.MipLevels=1;
    desc1d.ArraySize=2;
    ResourceDescription conv1d{};
    CHECK(convert_resource(desc1d,conv1d,false)==S_OK);
    const int n1d=format_create_refused_note(line,sizeof(line),"engine",E_FAIL,
        create_refusal(desc1d,E_FAIL),false,desc1d,&conv1d,7ul);
    const char *expect1d=
        "BC250: CreateResource refused: step=engine hr=80004005 reported=8007000E wddm2_0=0 dimension=2 format=41 "
        "128x1x1 mips=1 array=2 samples=1/0 usage=2 bind=00000008 cpu=00010000 misc=00000000 layout=0 tid=7\n";
    CHECK(n1d>0 && std::strcmp(line,expect1d)==0);

    // 4. step=engine, Buffer (byteWidth).
    D3D10DDI_MIPINFO bufMip{4096,1,1,4096,1,1};
    D3D11DDIARG_CREATERESOURCE descBuf{};
    descBuf.pMipInfoList=&bufMip;
    descBuf.ResourceDimension=D3D10DDIRESOURCE_BUFFER;
    descBuf.Usage=D3D10_DDI_USAGE_DEFAULT;
    descBuf.BindFlags=D3D11_DDI_BIND_UNORDERED_ACCESS;
    descBuf.MiscFlags=D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    descBuf.MipLevels=1;
    descBuf.ArraySize=1;
    ResourceDescription convBuf{};
    CHECK(convert_resource(descBuf,convBuf,true)==S_OK);
    const int nBuf=format_create_refused_note(line,sizeof(line),"engine",E_INVALIDARG,
        create_refusal(descBuf,E_INVALIDARG),true,descBuf,&convBuf,15ul);
    const char *expectBuf=
        "BC250: CreateResource refused: step=engine hr=80070057 reported=8007000E wddm2_0=1 dimension=1 format=0 "
        "byteWidth=4096 mips=1 array=1 samples=1/0 usage=0 bind=00000080 cpu=00000000 misc=00000020 layout=0 tid=15\n";
    CHECK(nBuf>0 && std::strcmp(line,expectBuf)==0);

    // 5. step=convert, wddm2_0=true with unsupported 64K standard swizzle layout.
    auto badLayout=desc2d;
    badLayout.TextureLayout=D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE;
    const HRESULT hrLayout=convert_resource(badLayout,conv2d,true);
    CHECK(hrLayout==DXGI_DDI_ERR_UNSUPPORTED);
    const int nConv=format_create_refused_note(line,sizeof(line),"convert",hrLayout,
        create_refusal(badLayout,hrLayout),true,badLayout,nullptr,77ul);
    const char *expectConv=
        "BC250: CreateResource refused: step=convert hr=887B0002 reported=8007000E wddm2_0=1 dimension=3 format=28 "
        "64x32x1 mips=2 array=3 samples=4/2 usage=0 bind=00000028 cpu=00000003 misc=00000000 layout=3 tid=77\n";
    CHECK(nConv>0 && std::strcmp(line,expectConv)==0);

    // 6. step=convert, wddm2_0=false with nullptr pMipInfoList and poisoned TextureLayout (must not be read).
    D3D11DDIARG_CREATERESOURCE badLegacy{};
    badLegacy.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    badLegacy.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    badLegacy.TextureLayout=static_cast<D3DWDDM2_0DDI_TEXTURE_LAYOUT>(0xDEAD);
    const int nLegacy=format_create_refused_note(line,sizeof(line),"convert",E_INVALIDARG,
        create_refusal(badLegacy,E_INVALIDARG),false,badLegacy,nullptr,88ul);
    const char *expectLegacy=
        "BC250: CreateResource refused: step=convert hr=80070057 reported=8007000E wddm2_0=0 dimension=3 format=87 "
        "0x0x0 mips=0 array=0 samples=0/0 usage=0 bind=00000000 cpu=00000000 misc=00000000 layout=0 tid=88\n";
    CHECK(nLegacy>0 && std::strcmp(line,expectLegacy)==0);

    // 7. Bounded emission: 16 lines decrement to 0 and saturate without underflow.
    std::atomic_uint localBudget{16};
    for (unsigned i=0;i<20;++i) {
        create_refused_note(localBudget,"engine",E_INVALIDARG,E_OUTOFMEMORY,true,desc2d,&conv2d);
        const unsigned expectedLeft=(i<16) ? (15u-i) : 0u;
        CHECK(localBudget.load()==expectedLeft);
    }
    // Process-wide budget was untouched by the local-budget checks above.
    CHECK(create_refused_note_budget().load()==16u);
}
// The scripted kernel of the memory budget line: it counts its calls, and its open waits a short time for a second
// caller, so that two threads meet inside the query when the slot is taken too late.
std::atomic_uint memoryOpens{0},memoryQueries{0},memoryCloses{0},memoryInOpen{0};
NTSTATUS APIENTRY memory_budget_open(D3DKMT_OPENADAPTERFROMLUID *a) {
    UINT64 luid=0; std::memcpy(&luid,&a->AdapterLuid,sizeof(luid));
    CHECK(luid==0x4411);
    ++memoryOpens;
    memoryInOpen.fetch_add(1,std::memory_order_relaxed);
    for (unsigned waited=0;waited<100 && memoryInOpen.load(std::memory_order_relaxed)<2;++waited)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    a->hAdapter=0x31;
    return 0;
}
NTSTATUS APIENTRY memory_budget_query(D3DKMT_QUERYVIDEOMEMORYINFO *q) {
    CHECK(q->hAdapter==0x31 && !q->hProcess && q->PhysicalAdapterIndex==0);
    ++memoryQueries;
    const bool local=q->MemorySegmentGroup==D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL;
    q->CurrentUsage=local ? 18u : 3556u; q->Budget=local ? 7200u : 3560u;
    return 0;
}
NTSTATUS APIENTRY memory_budget_close(const D3DKMT_CLOSEADAPTER *c) {
    CHECK(c->hAdapter==0x31);
    ++memoryCloses;
    return 0;
}
// The entries are read once in the driver, from gdi32.dll, so this provider counts how often a note asks for them.
std::atomic_uint memoryTables{0};
const MemoryBudgetKmt &memory_budget_table() noexcept {
    static const MemoryBudgetKmt kmt{memory_budget_open,memory_budget_query,memory_budget_close};
    ++memoryTables;
    return kmt;
}
void refused_memory_note_checks() {
    std::atomic_uint notes{16};
    HANDLE runtime=&adapterIdentity;
    LogLines log("BC250: memory at a refused surface: ");
    // 1. Only a refusal for lack of memory asks the kernel. No other status spends a line or reads the entries.
    refused_memory_note(notes,0x4411,&memory_budget_table,"wait",S_OK,runtime);
    refused_memory_note(notes,0x4411,&memory_budget_table,"adopt",E_INVALIDARG,runtime);
    refused_memory_note(notes,0x4411,&memory_budget_table,"begin",D3DDDIERR_DEVICEREMOVED,runtime);
    CHECK(notes.load()==16u && !memoryOpens && !memoryQueries && !memoryCloses && !memoryTables && !log.count());
    // 2. The first refusal of memory: one line, with the two groups of this process and no fault of its own.
    refused_memory_note(notes,0x4411,&memory_budget_table,"begin",E_OUTOFMEMORY,runtime);
    char expect[512]{};
    // The pointer is formatted here as well: its text has the width of the architecture.
    std::snprintf(expect,sizeof(expect),"BC250: memory at a refused surface: step=begin failure=8007000E "
        "runtime=%p local=18/7200 non-local=3556/3560 query=00000000 close=00000000 open-handle=0 tid=%lu\n",
        runtime,static_cast<unsigned long>(GetCurrentThreadId()));
    std::printf("memory note line: %s",log.last().c_str());
    std::fflush(stdout);
    CHECK(log.count()==1u && log.last()==expect);
    CHECK(notes.load()==15u && memoryTables==1u && memoryOpens==1u && memoryQueries==2u && memoryCloses==1u);
    // 3. Fourteen more refusals, one behind the other: one line and one complete query each.
    for (unsigned i=0;i<14;++i) refused_memory_note(notes,0x4411,&memory_budget_table,"begin",E_OUTOFMEMORY,runtime);
    CHECK(notes.load()==1u && memoryOpens==15u && memoryQueries==30u && memoryCloses==15u && log.count()==15u);
    // 4. Two threads that arrive together take the last slot once: one line, and one query for it.
    memoryInOpen.store(0,std::memory_order_relaxed);
    std::atomic_uint ready{0};
    const auto refuse=[&] {
        ready.fetch_add(1,std::memory_order_relaxed);
        while (ready.load(std::memory_order_relaxed)<2) std::this_thread::yield();
        refused_memory_note(notes,0x4411,&memory_budget_table,"adopt",E_OUTOFMEMORY,runtime);
    };
    std::thread first(refuse),second(refuse);
    first.join(); second.join();
    // 5. The budget is spent, and every further refusal is silent, asks nothing and reads no entries.
    for (unsigned i=0;i<32;++i) refused_memory_note(notes,0x4411,&memory_budget_table,"adopt",E_OUTOFMEMORY,runtime);
    std::printf("memory note: lines=%u tables=%u opens=%u queries=%u closes=%u left=%u\n",log.count(),
        memoryTables.load(),memoryOpens.load(),memoryQueries.load(),memoryCloses.load(),notes.load());
    std::fflush(stdout);
    CHECK(notes.load()==0u && log.count()==16u && memoryTables==16u && memoryOpens==16u && memoryQueries==32u &&
          memoryCloses==16u);
    // The last line is the one of the two threads: the same line, the step of its own call, and another thread.
    char raceHead[512]{};
    std::snprintf(raceHead,sizeof(raceHead),"BC250: memory at a refused surface: step=adopt failure=8007000E "
        "runtime=%p local=18/7200 non-local=3556/3560 query=00000000 close=00000000 open-handle=0 tid=",runtime);
    CHECK(log.last().rfind(raceHead,0)==0);
    // 6. A note without entries writes nothing and spends nothing.
    notes.store(4);
    refused_memory_note(notes,0x4411,nullptr,"begin",E_OUTOFMEMORY,runtime);
    CHECK(notes.load()==4u && log.count()==16u && memoryTables==16u);
    // 7. The text of a refused query names the status of the query and of the close apart, and the open handle.
    MemoryBudgets budgets{};
    budgets.status=E_ACCESSDENIED;
    budgets.close_status=E_UNEXPECTED;
    budgets.unresolved=0x31;
    char line[320]{};
    const int n=format_refused_memory_note(line,sizeof(line),"bridge",E_OUTOFMEMORY,runtime,budgets,55ul);
    std::snprintf(expect,sizeof(expect),"BC250: memory at a refused surface: step=bridge failure=8007000E "
        "runtime=%p local=0/0 non-local=0/0 query=80070005 close=8000FFFF open-handle=49 tid=55\n",runtime);
    CHECK(n>0 && std::strcmp(line,expect)==0);
}
void format_plane_count_checks() {
    // Compile-time and runtime verification of inline constexpr format_plane_count() (ddi-resource.h).
    static_assert(format_plane_count(DXGI_FORMAT_NV12)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_420_OPAQUE)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_P010)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_P016)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_NV11)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_P208)==2u);
    static_assert(format_plane_count(DXGI_FORMAT_UNKNOWN)==1u);
    static_assert(format_plane_count(DXGI_FORMAT_R8G8B8A8_UNORM)==1u);
    static_assert(format_plane_count(DXGI_FORMAT_B8G8R8A8_UNORM)==1u);
    static_assert(format_plane_count(DXGI_FORMAT_BC7_UNORM)==1u);
    static_assert(format_plane_count(DXGI_FORMAT_D24_UNORM_S8_UINT)==1u);
    static_assert(format_plane_count(DXGI_FORMAT_R32_FLOAT)==1u);
    for (DXGI_FORMAT f:{DXGI_FORMAT_NV12,DXGI_FORMAT_420_OPAQUE,DXGI_FORMAT_P010,DXGI_FORMAT_P016,
                        DXGI_FORMAT_NV11,DXGI_FORMAT_P208}) {
        CHECK(format_plane_count(f)==2u);
    }
    for (DXGI_FORMAT f:{DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_FORMAT_BC7_UNORM,DXGI_FORMAT_D24_UNORM_S8_UINT,DXGI_FORMAT_R32_FLOAT}) {
        CHECK(format_plane_count(f)==1u);
    }
}
void test_wddm2_0_ddi() {
    negotiation();
    direct_flip_rule();
#if defined(BC250_TEST_FLIP_LOG)
    direct_flip_log();
#endif
    scanout_primary();
    opened_record_split();
    compositor_direct_flip_and_mpo();
    mpo_present_ddi_status();
    planar_views();
    plane_from_view_format();
    format_plane_count_checks();
    device_table();
    map_default_texture_ddi();
    create_resource_refused_diag();
    refused_memory_note_checks();
    dxgi_table();
    adapter_policy();
    std::cout << "PASS WDDM 2.0 DDI: negotiation, device and DXGI 1.4 tables, sparse policy gate, direct-flip rule, scan-out primary, plane views, plane from the view format, format plane count, map default texture, create-refused diagnostics, memory budget line, tiled entries (no GPU)\n";
}
