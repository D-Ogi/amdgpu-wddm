// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <type_traits>
#include "heap-import.h"
#include "heap-access.h"
#include "device-state.h"
#include "allocation-request.h"
#include "scanout-mode.h"
#include "ddi-trace.h"
#include "../../contract/bc250_shared_resource_alloc.h"
#include "../../contract/bc250_hosted_va.h"
#include <bc250_host_bootstrap.h>
#include <d3dkmthk.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <utility>
#include <string>
#include <tuple>
#include <thread>
#include <utility>
using namespace native12;
// A fake handle: a pointer type gets the address, an integer handle (a non-dispatchable Vulkan handle is
// uint64_t on x86) the value.
template<class T> T handle(uintptr_t n){if constexpr(std::is_pointer_v<T>) return reinterpret_cast<T>(n); else return static_cast<T>(n);}
static std::string events;
static UINT64 completed=10;
static UINT64 gpu_address=BC250_HOSTED_VA_MIN;
static D3DKMT_HANDLE next_allocation=50;
static bool pending=false,fail_free=false,fail_import=false,unlock_on_free=false,fail_deallocate=false;
static bool resident_pending=false,fail_wait=false,fail_evict=false;
static bool lock_on_import=false;
static VkResult import_failure=VK_ERROR_OUT_OF_DEVICE_MEMORY;   // the ICD's answer when fail_import is set
// BD-436: the ddi_refusal lines written since the last mark, counted by the budget they took. The budget is
// decremented for every line, also when it is spent, so the count stays exact over the whole suite.
static int32_t lines_mark=0;
static void mark_lines(){lines_mark=ddi_refusal_budget.load();}
static int32_t lines_since_mark(){return lines_mark-ddi_refusal_budget.load();}
static unsigned fail_deallocate_count=0;      // the next N deallocate callbacks fail, then they succeed again
static bool fail_lock=false,fail_unlock=false;  // BD-045: the kernel refuses Lock2 or Unlock2
static HRESULT resident_result=S_OK;
// The accept-then-fail window of PagingDomain::make_resident (paging.h): the callback accepts the request, so the
// video memory manager holds the reference, and then the wrapper refuses the answer, after it has marked the
// mapping resident. CountChanged answers with another allocation count, PendingWithoutFence answers E_PENDING
// without a paging fence value.
enum class ResidentAnswer{Normal,CountChanged,PendingWithoutFence};
static ResidentAnswer resident_answer=ResidentAnswer::Normal;
// BD-313 edge test: free() of a record while its residency hand-back runs. The Evict callback re-enters on
// the same thread after the notice dropped lock_ (heap-import.cpp, end_residency_hold); the borrowed record
// must answer E_PENDING. The hook fires once, for the named allocation.
static native12::RuntimeHeapImports* evict_free_owner=nullptr;
static engine_ddi::ImportedMemory* evict_free_target=nullptr;
static HRESULT evict_free_result=S_OK;
static bool evict_free_done=false;
static unsigned surfaces=0;
static unsigned scanout_surfaces=0;
D3DDDI_VIDEO_PRESENT_SOURCE_ID expected_scanout_source=BC250_SCANOUT_VIDPN_SOURCE;           // M15.14: primaries created with the v3 scan-out record
static bool last_alloc_scanout=false;           // whether the most recent allocate_cb created a scan-out primary
static unsigned scanout_block_composed=0;     // the composed primaries the M15.14 block made
// M15.14 increment 3: the adapter's QueryAdapterInfo, answering with the trailer of "now". The geometry
// moves between calls exactly as a committed source mode does when a game changes the display mode.
static unsigned trailer_queries=0;
static uint32_t trailer_width=0,trailer_height=0,trailer_flags=0;
static bool trailer_fail=false;
static HRESULT APIENTRY trailer_query(HANDLE adapter,const D3DDDICB_QUERYADAPTERINFO* request){
 assert(adapter==handle<HANDLE>(0x4321) && request->PrivateDriverDataSize==BC250_SCANOUT_CAPS_TOTAL);
 ++trailer_queries;
 if(trailer_fail)return E_FAIL;
 bc250_scanout_caps caps{BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,sizeof(bc250_scanout_caps),
     trailer_flags,trailer_width,trailer_height};
 std::memcpy(static_cast<unsigned char*>(request->pPrivateDriverData)+BC250_SCANOUT_CAPS_OFFSET,&caps,sizeof(caps));
 return S_OK;
}
// The compositor's desktop-route record of "now", in place of the session's record that only dwm.exe can write.
static unsigned desktop_reads=0,desktop_route=BC250_DESKTOP_ROUTE_GPU,desktop_status=BC250_DESKTOP_ROUTE_READ_OK;
static unsigned desktop_double(bc250_desktop_route* record) noexcept {
 ++desktop_reads;
 *record=bc250_desktop_route{};
 if(desktop_status!=BC250_DESKTOP_ROUTE_READ_OK)return desktop_status;
 *record={BC250_DESKTOP_ROUTE_MAGIC,BC250_DESKTOP_ROUTE_VERSION,BC250_DESKTOP_ROUTE_BYTES,desktop_route,77,0,1,0};
 return BC250_DESKTOP_ROUTE_READ_OK;
}
// The kernel driver's mode list of "now" (C71), in place of D3DKMTGetDisplayModeList: one offered geometry.
static unsigned mode_reads=0;
static uint32_t offered_width=0,offered_height=0;
static UINT64 mode_luid=0;
static D3DDDI_VIDEO_PRESENT_SOURCE_ID mode_source=D3DDDI_ID_UNINITIALIZED;
static ScanoutModeList mode_double(UINT64 luid,D3DDDI_VIDEO_PRESENT_SOURCE_ID source_id,
                                   unsigned width,unsigned height) noexcept {
 ++mode_reads;mode_luid=luid;mode_source=source_id;
 return width==offered_width && height==offered_height?ScanoutModeList::Offered:ScanoutModeList::NotOffered;
}
static unsigned long surface_format=0;
static uint32_t surface_width=256;            // LB7A.Width the next primary must carry
// BD-075, what the next shared create must publish: the LB7A geometry and the E26R v3 texture beside it.
static unsigned shared_created=0;
static bool refuse_shareable_create=false;    // the runtime's E_INVALIDARG for a shared resource's first attempt
static HRESULT refuse_shareable_status=E_INVALIDARG;
// private-tiled (EnvelopeCreate::Probe): the next GPU-only BC2A allocation is the probe, which keeps its CPU view.
static bool expect_cpu_view=false;
static UINT64 accepted_view_bytes=0;          // GPU-only BC2A probes accepted with a create-time CPU view
static void* expected_rt_owner=handle<void*>(2);
static uint32_t shared_width=256,shared_height=64,shared_pitch=1024,shared_dxgi=0,shared_bind=0;
static uint64_t shared_size=65536;
static unsigned creates=0,makes_resident=0,evictions=0,waits=0,probes=0;
static uint32_t expected_type=0;
// BD-405 / BD-502: what the allocation blob asks the kernel driver for (allocation-request.h).
static std::optional<AllocationAccess> named_access;
static AllocationAccess expected_access(){
 if(named_access)return *named_access;
 return expected_type==0?AllocationAccess::GpuOnly:
        expected_type==1?AllocationAccess::CpuWriteCombined:
        expected_type==4?AllocationAccess::CpuWriteCombinedLocal:AllocationAccess::CpuCached;
}
static void* identity=handle<void*>(0x5432);
static RuntimeHeapImports* imports;
// The device-wide progress source of the release gate (device-progress.h), as the hosted dispatch
// implements it: one mark, retired or not as the test says.
static bool progress_retired_flag=true;
static unsigned snapshots=0;
static void progress_snapshot_cb(void*,ProgressSnapshot* out) noexcept {
 ++snapshots;*out={};out->count=1;out->marks[0]={1,7};
}
static bool progress_retired_cb(void*,const ProgressSnapshot* snapshot) noexcept {
 return snapshot && snapshot->count==1 && snapshot->marks[0].value==7 && progress_retired_flag;
}
static char mapped[65536];
// BD-101: the 4 MiB MSAA placement alignment. Zero for every request of the suite, which asks for 64 KiB and
// whose expectations below are unchanged. Set, the mocks expect the documented reservation route: a reservation
// of held + alignment, the map at the first aligned address inside it, and one free of the whole reservation.
static UINT64 msaa_alignment=0;
static UINT64 reserve_base=UINT64_C(0x280040000);   // 64 KiB aligned, inside hosted VA window, not 4 MiB aligned
static UINT64 reserved_span=0,aligned_va=0;
static unsigned reserves=0;
static HRESULT reserve_result=S_OK;
static UINT64 map_answer=0;                          // the address the map mock answers, 0: the ordinary one
// What the allocation holds: the request's 4096 bytes rounded up to the alignment asked for.
// Override the size for an adopted allocation or a larger texture without changing the alignment.
static UINT64 held_override=0;
static UINT64 held_bytes(){return held_override?held_override:msaa_alignment?msaa_alignment:UINT64_C(65536);}
// BD-133: the Present copy's surface is allocated on the driver's own request, with no runtime resource.
static bool driver_surface_request=false;
// BD-133, the D3D9 back buffer: the shared form of the driver's own copy surface of a B8G8R8X8 source (tagged
// A8R8G8B8), counted apart from the shared surfaces of the wire's v3 record.
static unsigned own_shared_surfaces=0;
// BD-373 step 5: committed GPU-only buffers that carried the ENGINE LAYOUT record, and the last record, as an opener
// decodes it.
static unsigned engine_layout_buffers=0;
static BC250_SHARED_RESOURCE engine_layout_record{};
static HRESULT APIENTRY allocate_cb(D3D12DDI_HRTDEVICE d,D3D12DDICB_ALLOCATE_0022* a){
 last_alloc_scanout=false;
 assert(d.handle==handle<void*>(1) && !a->hKMResource);
 assert(a->hResource==(driver_surface_request?nullptr:expected_rt_owner));
 assert(a->NumAllocations==1);
 if(a->pAllocationInfo->PrivateDriverDataSize==32 && a->PrivateDriverDataSize==64 &&
    a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY){
  // M15.14, the scan-out primary: the same LB7A v1 description at the scan-out pitch, PRIMARY on the scan-out
  // video present source, under the 64-byte E26R v3 record with Access PRIMARY|SCANOUT.
  assert(a->pPrivateDriverData && a->pAllocationInfo->VidPnSourceId==expected_scanout_source);
  uint32_t w[8];std::memcpy(w,a->pAllocationInfo->pPrivateDriverData,sizeof(w));
  assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==surface_width && w[3]==64 && w[4]==1024);
  assert(w[5]==surface_format && w[6]==65536 && w[7]==0);
  uint32_t r[16];std::memcpy(r,a->pPrivateDriverData,sizeof(r));
  assert(r[0]==0x52363245u && r[1]==3 && r[2]==1 && r[3]==5);
  assert(r[4]==surface_width && r[5]==64 && r[6]==1 && r[7]==1 && r[8]==DXGI_FORMAT_B8G8R8A8_UNORM);
  ++scanout_surfaces;last_alloc_scanout=true;events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
 }
 if(a->pAllocationInfo->PrivateDriverDataSize==32 && a->PrivateDriverDataSize==64){
  // BD-075 shared surface (Access 0) or BD-453 committed cross-adapter surface (Access CROSS_ADAPTER).
  assert(a->pPrivateDriverData);
  assert(a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE);
  assert(!a->pAllocationInfo->VidPnSourceId);
  uint32_t r[16];std::memcpy(r,a->pPrivateDriverData,sizeof(r));
  if(r[0]==0x52363245u && r[1]==3 && r[2]==1 && r[3]==BC250_SURFACE_RESOURCE_CROSS_ADAPTER){
   uint32_t w[8];std::memcpy(w,a->pAllocationInfo->pPrivateDriverData,sizeof(w));
   assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==r[4] && w[3]==r[5] && w[4]>=w[2] && (w[4]&127u)==0);
   events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
  }
  uint32_t w[8];std::memcpy(w,a->pAllocationInfo->pPrivateDriverData,sizeof(w));
  assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==shared_width && w[3]==shared_height && w[4]==shared_pitch);
  assert(w[5]==surface_format && w[6]==uint32_t(shared_size) && !w[7]);
  assert(r[0]==0x52363245u && r[1]==3 && r[2]==1 && !r[3]);
  assert(r[4]==shared_width && r[5]==shared_height && r[6]==1 && r[7]==1 && r[8]==shared_dxgi);
  assert(r[9]==1 && !r[10] && !r[11] && r[12]==shared_bind && !r[13] && !r[14] && !r[15]);
  ++shared_created;events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
 }
 if(a->pAllocationInfo->PrivateDriverDataSize==32 && a->PrivateDriverDataSize==16 &&
    a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE){
  // BD-210: the private GPU-copy form explicitly promises no CPU reader, keeping its aperture placement.
  assert(driver_surface_request && a->pPrivateDriverData && !a->pAllocationInfo->VidPnSourceId);
  uint32_t e[4];std::memcpy(e,a->pPrivateDriverData,sizeof(e));
  assert(e[0]==0x52363245u && e[1]==4 && e[2]==1 && e[3]==BC250_SURFACE_RESOURCE_NO_CPU_ACCESS);
  BC250_GDI_ALLOCATION_POLICY policy{};
  assert(WddmGdiRecordPolicy(a->pPrivateDriverData,a->PrivateDriverDataSize,&policy) &&
         !policy.CpuVisible && !policy.Cached && policy.Aperture && !policy.AccessedPhysically);
  uint32_t w[8];std::memcpy(w,a->pAllocationInfo->pPrivateDriverData,sizeof(w));
  assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==shared_width && w[3]==shared_height && w[4]==shared_pitch);
  assert(w[5]==surface_format && w[6]==uint32_t(shared_size) && !w[7]);
  ++own_shared_surfaces;events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
 }
 if(a->pAllocationInfo->PrivateDriverDataSize==32){
  // The primary: the 32-byte LB7A v1 description, PRIMARY, no video present source, under the
  // 12-byte E26R v1 record with shared 1. Read as the words on the wire, not through the
  // producer's own structures.
  assert(a->pPrivateDriverData && a->PrivateDriverDataSize==12);
  uint32_t e[3];std::memcpy(e,a->pPrivateDriverData,sizeof(e));
  assert(e[0]==0x52363245u && e[1]==1 && e[2]==1);
  uint32_t w[8];std::memcpy(w,a->pAllocationInfo->pPrivateDriverData,sizeof(w));
  assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==surface_width && w[3]==64 && w[4]==1024);
  assert(w[5]==surface_format && w[6]==65536 && w[7]==0);
  assert(a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY);
  assert(a->pAllocationInfo->VidPnSourceId==D3DDDI_ID_UNINITIALIZED);
  ++surfaces;events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
 }
 if(a->PrivateDriverDataSize==BC250_SHARED_RESOURCE_BYTES){
  // BD-373 step 5: the ENGINE LAYOUT form of a committed GPU-only buffer. Both records must pass the opener's own
  // checks: the contract's decode of the 240 bytes, and its field check of the BC2A blob against that record.
  assert(a->pPrivateDriverData && a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE &&
         !a->pAllocationInfo->VidPnSourceId && a->pAllocationInfo->PrivateDriverDataSize==sizeof(bc250_umd_alloc_private));
  BC250_SHARED_RESOURCE received{};
  assert(Bc250SharedResourceWhyOk(Bc250SharedResourceDecodeWhy(a->pPrivateDriverData,a->PrivateDriverDataSize,&received)));
  unsigned long long bytes=0;
  assert(Bc250SharedResourceWhyOk(Bc250SharedResourceAllocWhy(a->pAllocationInfo->pPrivateDriverData,
      a->pAllocationInfo->PrivateDriverDataSize,&received,&bytes)) && bytes==held_bytes());
  engine_layout_record=received;++engine_layout_buffers;
  events+='A';a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
 }
 assert(!a->pPrivateDriverData && !a->PrivateDriverDataSize);
 assert(a->pAllocationInfo->Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE && !a->pAllocationInfo->VidPnSourceId);
 assert(a->pAllocationInfo->PrivateDriverDataSize==sizeof(bc250_umd_alloc_private));
 auto blob=static_cast<const bc250_umd_alloc_private*>(a->pAllocationInfo->pPrivateDriverData);
 assert(blob->alloc_size==held_bytes() && blob->phys_alignment==(msaa_alignment?msaa_alignment:65536));
 if(blob->flags==BC250_UMD_A_SHARED){
  assert(blob->preferred_heap==uint32_t(AMDGPU_GEM_DOMAIN_GTT));
  assert(blob->gem_flags==(expected_type==1
      ?uint64_t(AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED|AMDGPU_GEM_CREATE_CPU_GTT_USWC)
      :uint64_t(AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED)));
 } else {
  const AllocationAccess access=expected_access();
  assert(blob->preferred_heap==uint32_t(access==AllocationAccess::GpuOnly ||
      access==AllocationAccess::CpuWriteCombinedLocal?AMDGPU_GEM_DOMAIN_VRAM:AMDGPU_GEM_DOMAIN_GTT));
  assert(blob->gem_flags==(access==AllocationAccess::GpuOnly?uint64_t(expect_cpu_view?0:AMDGPU_GEM_CREATE_NO_CPU_ACCESS):
      access==AllocationAccess::CpuWriteCombined?
          uint64_t(AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED|AMDGPU_GEM_CREATE_CPU_GTT_USWC):
      uint64_t(AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED)));
 }
 events+='A';
 // BD-075: the runtime's measured answer to the allocate callback of a shared resource whose allocation
 // carries no resource-level private data (lab-20261005T172552Z, ddi.log line 50860).
 if(refuse_shareable_create)return refuse_shareable_status;
 if(blob->preferred_heap==uint32_t(AMDGPU_GEM_DOMAIN_VRAM) && !blob->gem_flags)accepted_view_bytes+=blob->alloc_size;
 a->pAllocationInfo->hAllocation=++next_allocation;return S_OK;
}
// D: by handle list, with the resident object's two flags. R: by the runtime resource with both flags (retired).
// r: by the runtime resource with flags NONE (unproved). O: by handle list with flags NONE (BD-201 R v2).
static HRESULT APIENTRY deallocate_cb(D3D12DDI_HRTDEVICE,const D3D12DDICB_DEALLOCATE_0022* a){
 if(a->hResource){
  assert(a->hResource==expected_rt_owner && !a->NumAllocations && !a->HandleList &&
         (unsigned(a->Flags)==3u || !unsigned(a->Flags)));
  events+=unsigned(a->Flags)?'R':'r';return fail_deallocate?E_FAIL:S_OK;
 }
 assert(a->NumAllocations==1 && a->HandleList && (unsigned(a->Flags)==3u || !unsigned(a->Flags)));
 events+=unsigned(a->Flags)?'D':'O';
 if(fail_deallocate_count){--fail_deallocate_count;return E_FAIL;}
 return fail_deallocate?E_FAIL:S_OK;
}
static HRESULT APIENTRY paging_create(HANDLE d,D3DDDICB_CREATEPAGINGQUEUE* a){assert(d==handle<void*>(1));++creates;a->hPagingQueue=9;a->hSyncObject=10;a->FenceValueCPUVirtualAddress=&completed;return S_OK;}
static HRESULT APIENTRY paging_destroy(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE*){events+='P';return S_OK;}
// S: the GPU virtual address reservation an alignment above the runtime's own granularity needs (BD-101).
static HRESULT APIENTRY reserve_cb(HANDLE d,D3DDDI_RESERVEGPUVIRTUALADDRESS* a){
 assert(d==handle<void*>(1) && !a->BaseAddress &&
        a->MinimumAddress==BC250_HOSTED_VA_MIN && a->MaximumAddress==BC250_HOSTED_VA_MAX);
 assert(a->Size && !(a->Size&UINT64_C(65535)));
 ++reserves;reserved_span=a->Size;events+='S';
 if(FAILED(reserve_result))return reserve_result;
 a->VirtualAddress=reserve_base;
 aligned_va=(reserve_base+msaa_alignment-1)&~(msaa_alignment-1);
 return S_OK;
}
// The address the engine is given: the reservation's aligned offset when one was taken, else the one the
// runtime picks by itself.
static UINT64 import_va(){return map_answer?map_answer:msaa_alignment?aligned_va:gpu_address;}
static HRESULT APIENTRY map_cb(HANDLE d,D3DDDI_MAPGPUVIRTUALADDRESS* a){
 assert(d==handle<void*>(1) && a->SizeInPages==held_bytes()/4096);
 assert(a->BaseAddress==(msaa_alignment?aligned_va:UINT64_C(0)));
 if(!a->BaseAddress)assert(a->MinimumAddress==BC250_HOSTED_VA_MIN && a->MaximumAddress==BC250_HOSTED_VA_MAX);
 else assert(!a->MinimumAddress && !a->MaximumAddress);
 events+='M';a->VirtualAddress=import_va();a->PagingFenceValue=20;return pending?E_PENDING:S_OK;}
static UINT64 memory_va_bias=0;
static HRESULT APIENTRY unmap_cb(HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS* a){
 // One free of the whole reservation when there was one; otherwise the mapped range alone, as before.
 if(msaa_alignment)assert(a->BaseAddress==reserve_base && a->Size==reserved_span);
 else assert(a->BaseAddress==gpu_address+memory_va_bias && a->Size==held_bytes());
 events+='U';return fail_free?E_FAIL:S_OK;}
// Z: the import's own residency reference, on its paging queue, for the allocation it just mapped.
// E: that reference released before the VA. W: the CPU wait for the largest pending value.
static HRESULT APIENTRY make_cb(HANDLE d,D3DDDI_MAKERESIDENT* a){
 assert(d==handle<void*>(1) && a->hPagingQueue==9 && a->NumAllocations==1 && a->AllocationList);
 // CantTrimFurther only: D3D12's default residency succeeds over the current budget.
 assert(a->AllocationList[0]==next_allocation && a->Flags.Value==1 && a->Flags.CantTrimFurther && !a->PriorityList);
 ++makes_resident;events+='Z';
 if(resident_result!=S_OK)return resident_result;
 if(resident_answer==ResidentAnswer::CountChanged){a->NumAllocations=2;return S_OK;}
 if(resident_answer==ResidentAnswer::PendingWithoutFence){a->PagingFenceValue=0;return E_PENDING;}
 if(resident_pending){a->PagingFenceValue=30;return E_PENDING;}
 return S_OK;
}
static HRESULT APIENTRY evict_cb(HANDLE d,D3DDDICB_EVICT* a){
 assert(d==handle<void*>(1) && a->NumAllocations==1 && a->AllocationList && a->AllocationList[0] && !a->Flags.Value);
 events+='E';
 if(evict_free_owner && !evict_free_done && a->AllocationList[0]==evict_free_target->allocation){
     evict_free_done=true;evict_free_result=evict_free_owner->free(evict_free_target);
 }
 if(fail_evict)return E_FAIL;++evictions;return S_OK;
}
static HRESULT APIENTRY wait_cpu_cb(HANDLE d,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU* a){
 assert(d==handle<void*>(1) && a->ObjectCount==1 && a->ObjectHandleArray[0]==10 && !a->hAsyncEvent && !a->Flags.Value);
 events+='W';++waits;
 // The largest pending value: the residency's when it is pending, else the mapping's.
 assert(a->FenceValueArray[0]==(resident_pending?30u:20u));
 if(fail_wait)return E_FAIL;
 completed=a->FenceValueArray[0];return S_OK;
}
// BD-052: the GPU wait an internal submission is ordered with (order_internal_submission). The sync object
// is the paging queue's own (10), and the value is the largest this driver has queued on it.
static HANDLE order_context=reinterpret_cast<HANDLE>(UINT_PTR(0x10000052u));
static unsigned order_waits=0;
static UINT64 order_value=0;
static HRESULT order_result=S_OK;
static HANDLE order_entered=nullptr,order_resume=nullptr;
static HRESULT APIENTRY order_wait_cb(HANDLE d,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU* a){
 assert(d==handle<void*>(1) && a->ObjectCount==1 && a->ObjectHandleArray[0]==10 && a->hContext==order_context);
 ++order_waits;order_value=a->MonitoredFenceValueArray[0];
 if(order_entered){SetEvent(order_entered);assert(WaitForSingleObject(order_resume,5000)==WAIT_OBJECT_0);}
 return order_result;
}
static HRESULT APIENTRY lock_actual(HANDLE,D3DDDICB_LOCK2* a){events+='L';if(fail_lock)return E_FAIL;a->pData=mapped;return S_OK;}
static HRESULT APIENTRY unlock_cb(HANDLE,const D3DDDICB_UNLOCK2*){events+='N';return fail_unlock?E_FAIL:S_OK;}
// BD-405 / BD-502: alternate memory-type orders to prove dynamic selection respects want + avoid.
static bool local_types_first=false;
static bool cached_local_first=false;
static void VKAPI_CALL memory_properties(VkPhysicalDevice d,VkPhysicalDeviceMemoryProperties* out){
 assert(d==handle<VkPhysicalDevice>(3));*out={};out->memoryTypeCount=cached_local_first?6:5;
 constexpr VkMemoryPropertyFlags host_coherent=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
 constexpr VkMemoryPropertyFlags local_visible=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|host_coherent;
 constexpr VkMemoryPropertyFlags local_cached=local_visible|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
 out->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
 out->memoryTypes[1].propertyFlags=local_types_first?local_visible:host_coherent;
 out->memoryTypes[2].propertyFlags=host_coherent|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
 out->memoryTypes[3].propertyFlags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
 if(cached_local_first){
  out->memoryTypes[4].propertyFlags=local_cached;
  out->memoryTypes[5].propertyFlags=local_visible;
 } else {
  out->memoryTypes[4].propertyFlags=local_types_first?host_coherent:local_visible;
 }
}
// The probe uses the request's byte size, usually 4096 bytes.
static UINT64 probe_size=4096;
static VkResult VKAPI_CALL buffer_create(VkDevice d,const VkBufferCreateInfo* info,const VkAllocationCallbacks*,VkBuffer* out){
 assert(d==handle<VkDevice>(4) && info->size==probe_size && (info->usage&VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT));++probes;*out=handle<VkBuffer>(7);return VK_SUCCESS;
}
static void VKAPI_CALL buffer_destroy(VkDevice,VkBuffer,const VkAllocationCallbacks*){}
// The size a probe buffer needs: 64 KiB, or (BD-373) one page for the one-page buffer the D3D11 shell shares.
static UINT64 probe_need=65536;
static uint32_t probe_bits=15;
static void VKAPI_CALL buffer_requirements(VkDevice,VkBuffer,VkMemoryRequirements* out){*out={probe_need,65536,probe_bits};}
static VkResult VKAPI_CALL memory_allocate(VkDevice d,const VkMemoryAllocateInfo* info,const VkAllocationCallbacks*,VkDeviceMemory* out){
 assert(d==handle<VkDevice>(4) && info->allocationSize==held_bytes() && info->memoryTypeIndex==expected_type);
 auto flags=static_cast<const VkMemoryAllocateFlagsInfo*>(info->pNext);
 assert(flags->sType==VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO && flags->flags==VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT);
 auto host=static_cast<const bc250_host_import*>(flags->pNext);
 assert(host->sType==BC250_HOST_IMPORT_FLAGS_STYPE && !host->pNext && host->identity==identity && host->allocation==next_allocation);
 assert(host->va==import_va() && host->size==held_bytes());
 // Only a CPU-visible heap asks the ICD to map it; type 0 is the GPU-only policy.
 // A scan-out primary also carries BC250_HOST_IMPORT_PRIMARY so SubmitCommand reports it in WrittenPrimaries.
 const uint32_t expected_host_flags=(info->memoryTypeIndex?BC250_HOST_IMPORT_CPU_MAP:0u)|
  (last_alloc_scanout?BC250_HOST_IMPORT_PRIMARY:0u);
 assert(host->flags==expected_host_flags);
 last_alloc_scanout=false;
 events+='I';if(fail_import)return import_failure;
 if(lock_on_import){
  D3DKMT_LOCK2 lock{};lock.hAllocation=host->allocation;
  if(FAILED(imports->dispatch(BC250_HOST_Lock2,&lock)))return VK_ERROR_MEMORY_MAP_FAILED;
 }
 *out=handle<VkDeviceMemory>(0x1000+next_allocation);return VK_SUCCESS;
}
static void VKAPI_CALL memory_free(VkDevice,VkDeviceMemory,const VkAllocationCallbacks*){
 events+='V';if(unlock_on_free){D3DKMT_UNLOCK2 args{};args.hAllocation=next_allocation;assert(imports->dispatch(BC250_HOST_Unlock2,&args)==S_OK);}
}
static PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice,const char* name){
#define FN(n,f) if(!std::strcmp(name,n))return reinterpret_cast<PFN_vkVoidFunction>(f)
 FN("vkAllocateMemory",memory_allocate);FN("vkFreeMemory",memory_free);FN("vkCreateBuffer",buffer_create);
 FN("vkDestroyBuffer",buffer_destroy);FN("vkGetBufferMemoryRequirements",buffer_requirements);return nullptr;
#undef FN
}
static PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance i,const char* name){
 assert(i==handle<VkInstance>(5));
 if(!std::strcmp(name,"vkGetPhysicalDeviceMemoryProperties"))return reinterpret_cast<PFN_vkVoidFunction>(memory_properties);
 if(!std::strcmp(name,"vkGetDeviceProcAddr"))return reinterpret_cast<PFN_vkVoidFunction>(gdpa);return nullptr;
}
int main(int argc,char** argv){
 const bool off=argc==2 && !std::strcmp(argv[1],"--scanout-off");
 assert(argc==1 || off);
 test_experiments(off);
 Device device{};device.runtime={handle<void*>(1)};device.callbacks.pfnAllocateCb=allocate_cb;device.callbacks.pfnDeallocateCb=deallocate_cb;
 auto& k=device.kernel_callbacks;k.pfnCreatePagingQueueCb=paging_create;k.pfnDestroyPagingQueueCb=paging_destroy;k.pfnMapGpuVirtualAddressCb=map_cb;
 k.pfnFreeGpuVirtualAddressCb=unmap_cb;k.pfnReserveGpuVirtualAddressCb=reserve_cb;
 k.pfnMakeResidentCb=make_cb;k.pfnLock2Cb=lock_actual;k.pfnUnlock2Cb=unlock_cb;
 k.pfnEvictCb=evict_cb;k.pfnWaitForSynchronizationObjectFromCpuCb=wait_cpu_cb;
 k.pfnWaitForSynchronizationObjectFromGpuCb=order_wait_cb;   // BD-052
 bc250::umd::RuntimeDomain domain;
 // The whole suite below runs with the release gate off (ImportReleasePolicy::off(), the two experiment
 // switches import-progress-gate-off and import-quarantine-off): every event string here is adapter106's,
 // so the suite is also the proof that the switches off reproduce it. The gate itself is tested at the end.
 RuntimeHeapImports owner(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,
                          ImportReleasePolicy::off());imports=&owner;
 assert(scanout_request().state==(off?ScanoutSwitch::Off:ScanoutSwitch::Default));
 assert(ddi_lookup_count>0);
 assert(owner.initialize()==E_UNEXPECTED);bc250::umd::RuntimeDomain::Scope scope(domain);assert(owner.initialize()==S_OK);
 D3D12DDIARG_CREATEHEAP_0001 heap{};heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CreationNodeMask=heap.VisibleNodeMask=1;
 D3D12DDIARG_CREATERESOURCE_0088 resource{};resource.ResourceType=D3D12DDI_RT_BUFFER;
 engine_ddi::MemoryRequest req{};req.size=sizeof(req);req.rt_owner={handle<void*>(2)};req.heap=&heap;req.resource=&resource;req.byte_size=4096;req.alignment=65536;req.flags=engine_ddi::kMemoryDedicated;
 engine_ddi::ImportedMemory memory{};
 for(expected_type=0;expected_type<3;++expected_type){
 heap.CPUPageProperty=expected_type==0?D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE:expected_type==1?D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE:D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
 events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.allocation==next_allocation && memory.memory_type_index==expected_type);
 assert(owner.owns_allocation(memory.allocation) && owner.close_after_engine_retirement()==E_PENDING);
 if(expected_type){D3DKMT_LOCK2 lock{};lock.hAllocation=memory.allocation;assert(owner.dispatch(BC250_HOST_Lock2,&lock)==S_OK && lock.pData==mapped);unlock_on_free=true;}
 assert(owner.free(&memory)==S_OK);assert(events==(expected_type?"AMZIELVNUD":"AMZIEVUD"));unlock_on_free=false;
 assert(!owner.owns_allocation(memory.allocation) && owner.free(&memory)==E_INVALIDARG);
 }
 {
  // BD-405 / BD-502: GPU upload / BAR1 heap (CUSTOM, pool L1, WRITE_COMBINE, with or without COHERENT_SYSTEMWIDE).
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,false).access==
                AllocationAccess::CpuWriteCombinedLocal);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,true).access==
                AllocationAccess::CpuWriteCombinedLocal);
  static_assert(!heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,true).refusal);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,true).want==
                (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|
                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,true).avoid==
                VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L0,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,false).avoid==
                (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT));
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L0,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,false).avoid==
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,false).refusal!=nullptr);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,true).refusal!=nullptr);
  static_assert(heap_access(D3D12DDI_MEMORY_POOL_L1,D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,true).refusal!=nullptr);
  static_assert(!heap_access(D3D12DDI_MEMORY_POOL_L0,D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,true).refusal);
  probe_bits=31;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
  expected_type=4;events.clear();
  assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==4);
  {D3DKMT_LOCK2 lock{};lock.hAllocation=memory.allocation;
   assert(owner.dispatch(BC250_HOST_Lock2,&lock)==S_OK && lock.pData==mapped);}
  unlock_on_free=true;assert(owner.free(&memory)==S_OK && events=="AMZIELVNUD");unlock_on_free=false;
  // With COHERENT_SYSTEMWIDE and all resource categories (heap flags 0x2e, as D3D12Core passes for BAR1/GPU upload).
  {
   const auto saved_flags=heap.Flags;
   heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|
       D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
   assert(unsigned(heap.Flags)==0x2eu);
   events.clear();
   assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==4);
   assert(!owner.last_report().refusal);
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
   // L1 + NOT_AVAILABLE + COHERENT_SYSTEMWIDE stays refused before any probe.
   heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;events.clear();
   const auto unchanged=next_allocation;
   assert(owner.allocate(&req,&memory)==E_NOTIMPL && events.empty() && next_allocation==unchanged &&
          !std::strcmp(owner.last_report().refusal,"systemwide coherency"));
   heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;heap.Flags=saved_flags;
  }
  // Adapter without a DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT type refuses without allocating.
  probe_bits=15;events.clear();const auto before=next_allocation;
  assert(owner.allocate(&req,&memory)==E_INVALIDARG && !memory.memory && events.empty() && next_allocation==before);
  probe_bits=31;
  // L1 + WRITE_BACK is refused before any probe.
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;events.clear();
  assert(owner.allocate(&req,&memory)==E_NOTIMPL && events.empty() && next_allocation==before &&
         !std::strcmp(owner.last_report().refusal,"L1 write-back"));
  // Dynamic selection avoids HOST_CACHED local type in favor of non-cached DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT.
  cached_local_first=true;
  {
   const unsigned queues_before=creates;
   RuntimeHeapImports cached_local(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),
                                   gipa,identity,ImportReleasePolicy::off());
   assert(cached_local.initialize()==S_OK);
   probe_bits=63;
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   expected_type=5;named_access=AllocationAccess::CpuWriteCombinedLocal;events.clear();
   assert(cached_local.allocate(&req,&memory)==S_OK && memory.memory_type_index==5);
   assert(cached_local.free(&memory)==S_OK && events=="AMZIEVUD");
   // Fallback: if only the cached local type is admitted, it still succeeds.
   probe_bits=1u<<4;expected_type=4;events.clear();
   assert(cached_local.allocate(&req,&memory)==S_OK && memory.memory_type_index==4);
   assert(cached_local.free(&memory)==S_OK && events=="AMZIEVUD");
   assert(creates==queues_before+1);
   assert(cached_local.close_after_engine_retirement()==S_OK && cached_local.discard_metadata()==0);
   creates=queues_before;
  }
  cached_local_first=false;
  // Dynamic selection when local visible type precedes plain host-coherent type.
  local_types_first=true;
  {
   const unsigned queues_before=creates;
   RuntimeHeapImports swapped(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),
                              gipa,identity,ImportReleasePolicy::off());
   assert(swapped.initialize()==S_OK);
   probe_bits=31;
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   expected_type=4;named_access=AllocationAccess::CpuWriteCombined;events.clear();
   assert(swapped.allocate(&req,&memory)==S_OK && memory.memory_type_index==4);
   assert(swapped.free(&memory)==S_OK && events=="AMZIEVUD");
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;expected_type=1;
   named_access=AllocationAccess::CpuWriteCombinedLocal;events.clear();
   assert(swapped.allocate(&req,&memory)==S_OK && memory.memory_type_index==1);
   assert(swapped.free(&memory)==S_OK && events=="AMZIEVUD");
   // Fallback: L0 write-combine when only the local visible type is admitted still asks for GTT.
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;probe_bits=1u<<1;expected_type=1;
   named_access=AllocationAccess::CpuWriteCombined;events.clear();
   assert(swapped.allocate(&req,&memory)==S_OK && memory.memory_type_index==1);
   assert(swapped.free(&memory)==S_OK && events=="AMZIEVUD");
   assert(creates==queues_before+1);
   assert(swapped.close_after_engine_retirement()==S_OK && swapped.discard_metadata()==0);
   creates=queues_before;
  }
  local_types_first=false;probe_bits=15;named_access.reset();
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;expected_type=0;
 }
 {
  // BD-373 step 5, the ENGINE LAYOUT record (the default, set by device-engine.cpp): a committed buffer on a GPU-only heap carries the ENGINE
  // LAYOUT record with this device's identity; a CPU-visible heap, a heap without a resource, a Width the record
  // cannot carry and the switch off keep the ordinary allocation. The memory and the events are the same either way.
  assert(!owner.engine_layout_buffers());
  uint8_t device_uuid[16],driver_uuid[16];
  for(unsigned i=0;i<16;++i){device_uuid[i]=uint8_t(0x20+i);driver_uuid[i]=uint8_t(0x60+i);}
  uint8_t zero_uuid[16]{};
  owner.write_engine_layout_buffers(zero_uuid,driver_uuid);assert(!owner.engine_layout_buffers());
  owner.write_engine_layout_buffers(device_uuid,driver_uuid);assert(owner.engine_layout_buffers());
  auto allocate_once=[&](unsigned type,bool record){
   expected_type=type;
   heap.CPUPageProperty=type==0?D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE:D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   const unsigned before=engine_layout_buffers;events.clear();
   assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==type);
   assert(engine_layout_buffers==before+(record?1u:0u));
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
  };
  resource.Width=100;
  resource.Flags=static_cast<decltype(resource.Flags)>(D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
  allocate_once(0,true);
  const BC250_SHARED_RESOURCE& r=engine_layout_record;
  assert(r.Dimension==BC250_SHARED_RESOURCE_BUFFER && r.Width==100 && r.CreatorApi==BC250_SR_CREATOR_D3D12);
  assert(r.BindFlags==(BC250_SR_BIND_VERTEX_BUFFER|BC250_SR_BIND_INDEX_BUFFER|BC250_SR_BIND_SHADER_RESOURCE|
                       BC250_SR_BIND_UNORDERED_ACCESS));
  assert(r.BufferSize==4096 && r.MemorySize==65536 && r.MemoryAlignment==65536 && r.MemoryTypeBits==15);
  assert(!std::memcmp(r.DeviceUuid,device_uuid,16) && !std::memcmp(r.DriverUuid,driver_uuid,16));
  resource.Flags=static_cast<decltype(resource.Flags)>(0);
  allocate_once(0,true);
  assert(engine_layout_record.BindFlags==(BC250_SR_BIND_VERTEX_BUFFER|BC250_SR_BIND_INDEX_BUFFER|
                                          BC250_SR_BIND_SHADER_RESOURCE));
  allocate_once(1,false);
  resource.Width=uint64_t(UINT32_MAX)+1;allocate_once(0,false);resource.Width=100;
  req.resource=nullptr;req.flags=0;allocate_once(0,false);req.resource=&resource;req.flags=engine_ddi::kMemoryDedicated;
#if defined(D3D12DDI_BUILD_VERSION_0119)
  // BD-503: on DDI 0115+, explicit DEFAULT heaps lack D3D12DDI_HEAP_FLAG_0115_IMPLICIT (even with D3D12Core's
  // synthesized buffer res_desc) and emit BC250_SHARED_RESOURCE_HEAP preserving the creator's category mask;
  // committed buffers carry IMPLICIT and keep BC250_SHARED_RESOURCE_BUFFER unchanged.
  {
   const UINT saved_ddi=device.ddi_version;
   const auto saved_flags=heap.Flags;
   const auto saved_pool=heap.MemoryPool;
   device.ddi_version=D3D12DDI_BUILD_VERSION_0119<<16;
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
   // Explicit Tier 2 DEFAULT shared heap (!IMPLICIT, BUFFERS|NON_RT_DS_TEXTURES|RT_DS_TEXTURES = 0x26).
   heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|
                                  D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES);
   resource.Width=4096;
   allocate_once(0,true);
   assert(engine_layout_record.Dimension==BC250_SHARED_RESOURCE_HEAP &&
          engine_layout_record.MiscFlags==BC250_SR_HEAP_CATEGORY_MASK &&
          engine_layout_record.BufferSize==4096 && engine_layout_record.MemorySize==65536 &&
          engine_layout_record.CreatorApi==BC250_SR_CREATOR_D3D12);
   // Explicit heap with req.resource == nullptr (!IMPLICIT) also emits BC250_SHARED_RESOURCE_HEAP.
   req.resource=nullptr;req.flags=0;
   allocate_once(0,true);
   assert(engine_layout_record.Dimension==BC250_SHARED_RESOURCE_HEAP &&
          engine_layout_record.MiscFlags==BC250_SR_HEAP_CATEGORY_MASK);
   req.resource=&resource;req.flags=engine_ddi::kMemoryDedicated;
   // Committed shared buffer (IMPLICIT, 0xa6) keeps BC250_SHARED_RESOURCE_BUFFER unchanged.
   heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(heap.Flags)|unsigned(D3D12DDI_HEAP_FLAG_0115_IMPLICIT));
   resource.Width=100;
   allocate_once(0,true);
   assert(engine_layout_record.Dimension==BC250_SHARED_RESOURCE_BUFFER && engine_layout_record.Width==100 &&
          engine_layout_record.CreatorApi==BC250_SR_CREATOR_D3D12);
   heap.Flags=saved_flags;heap.MemoryPool=saved_pool;device.ddi_version=saved_ddi;
  }
#endif
  owner.write_engine_layout_buffers(nullptr,nullptr);assert(!owner.engine_layout_buffers());
  allocate_once(0,false);
  resource.Width=0;expected_type=3;
 }
 // Both CPU-visible L0 policies accept the explicit coherent flag, including
 // heaps allowing every resource category. A texture on such a heap is the BD-430 case below.
 heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|
     D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
 heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
 for(expected_type=1;expected_type<=2;++expected_type){
  heap.CPUPageProperty=expected_type==1?D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE:D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
  events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==expected_type);
  assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
 }
#if defined(D3D12DDI_BUILD_VERSION_0119)
 // From DDI 0115 a committed resource arrives with the IMPLICIT bit beside the heap's own flags: the lab saw
 // 0xae on a committed buffer at DDI 0120. The bit changes nothing, so the same memory comes back.
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(heap.Flags)|unsigned(D3D12DDI_HEAP_FLAG_0115_IMPLICIT));
 assert(unsigned(heap.Flags)==0xaeu);
 for(expected_type=1;expected_type<=2;++expected_type){
  heap.CPUPageProperty=expected_type==1?D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE:D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
  events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==expected_type);
  assert(!owner.last_report().refusal);
  assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
 }
 // BD-436: the committed buffer of HLK job 4c9b092d (Debug Layer GBV, 2026-12-07): 65536 bytes with shader resource
 // and unordered access on the same heap, WRITE_COMBINE, L0. Unit A answered E_FAIL with no refusal line. The
 // shell reads no resource flag of a buffer on a CPU-visible heap, so the request takes the path of the buffer
 // above and gets the same memory.
 {
  D3D12DDIARG_CREATERESOURCE_0088 uav=resource;
  uav.Width=65536;uav.Height=1;uav.DepthOrArraySize=1;uav.MipLevels=1;uav.SampleDesc.Count=1;
  uav.Layout=D3D12DDI_TL_ROW_MAJOR;
  uav.Flags=static_cast<decltype(uav.Flags)>(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE|
                                             D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
  assert(unsigned(uav.Flags)==0x90u);
  req.resource=&uav;req.byte_size=65536;probe_size=65536;expected_type=1;
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
  mark_lines();events.clear();
  assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==1);
  assert(!owner.last_report().refusal && owner.last_report().stage==ImportStage::Done);
  assert(lines_since_mark()==0 && !owner.last_report().line_written);   // a success writes no line
  assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
  // The diagnostic of BD-436: a failure after admission writes one line with the stage, the code and the ICD's own
  // answer, which from_vk folds into E_FAIL. The answer here is the one RADV's hosted import gives for a handle,
  // address or size it does not accept (radv_wddm2_bo_from_hosted).
  fail_import=true;import_failure=VK_ERROR_INVALID_EXTERNAL_HANDLE;mark_lines();events.clear();
  assert(owner.allocate(&req,&memory)==E_FAIL && !memory.memory && events=="AMZIEUD");
  fail_import=false;import_failure=VK_ERROR_OUT_OF_DEVICE_MEMORY;
  {
   const auto& report=owner.last_report();
   assert(report.stage==ImportStage::Import && report.vk_result==VK_ERROR_INVALID_EXTERNAL_HANDLE);
   assert(report.line_written && lines_since_mark()==1);
   char text[600];
   assert(import_failure_text(text,sizeof(text),"import",E_FAIL,report,req.flags,&heap,&uav)>0);
   for(const char* part:{"heap import failed at import: 80004005, vulkan -1000072003","heap flags 0xae","pool 0",
                         "cpu page 1","memory type 1","65536 bytes","alignment 65536",
                         "type 1, 65536x1, depth 1, mips 1, format 0, samples 1, layout 1, flags 0x90"})
    if(!std::strstr(text,part)){std::printf("FAIL BD-436: \"%s\" lacks \"%s\"\n",text,part);return 1;}
   assert(!std::strcmp(import_stage_name(ImportStage::MapReady),"map ready") &&
          !std::strcmp(import_stage_name(ImportStage::AllocateCallback),"allocate callback"));
  }
  req.resource=&resource;req.byte_size=4096;probe_size=4096;
 }
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(heap.Flags)&~unsigned(D3D12DDI_HEAP_FLAG_0115_IMPLICIT));
#endif
 // A cached, visible type alone cannot fulfill COHERENT_SYSTEMWIDE. Nor can it
 // fulfill the existing upload policy, which already requires HOST_COHERENT.
 req.memory_type_bits=1u<<3;events.clear();const auto before_allocation=next_allocation;
 assert(owner.allocate(&req,&memory)==E_INVALIDARG && !memory.memory && events.empty() && next_allocation==before_allocation);
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
 assert(owner.allocate(&req,&memory)==E_INVALIDARG && !memory.memory && events.empty() && next_allocation==before_allocation);
 heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;expected_type=3;
 assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==3);
 assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");req.memory_type_bits=0;
 const auto coherent_flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
 heap.Flags=coherent_flags;
 // Every refusal taken before a probe names the check that took it in the report (BD-075: that name and the
 // heap flags beside it are what a shared create has to be read off a lab log), and nothing is allocated.
 auto reject_before_probe=[&](const char* why,uint32_t unimplemented=0){
  const auto old_probes=probes;const auto old_allocation=next_allocation;events.clear();mark_lines();
  assert(owner.allocate(&req,&memory)==E_NOTIMPL && !memory.memory && events.empty());
  assert(probes==old_probes && next_allocation==old_allocation);
  const auto& report=owner.last_report();
  assert(report.refusal && !std::strcmp(report.refusal,why) && report.unimplemented_heap_flags==unimplemented);
  assert(report.line_written && lines_since_mark()==1);   // BD-436: the refusal's own line and no second one
 };
 // BD-453: L0 COHERENT_SYSTEMWIDE with NOT_AVAILABLE is admitted as a cross-adapter heap (DEVICE_LOCAL
 // Vulkan type on GTT aperture BC2A), while L1 and unknown pools remain refused as "systemwide coherency".
 expected_type=0;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;events.clear();
 assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==0);
 assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
 heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;reject_before_probe("systemwide coherency");
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
 reject_before_probe("L1 write-back");
 heap.MemoryPool=static_cast<D3D12DDI_MEMORY_POOL>(2);reject_before_probe("systemwide coherency");
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;reject_before_probe("systemwide coherency");
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
 heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
 heap.CreationNodeMask=2;reject_before_probe("node mask");heap.CreationNodeMask=1;
 heap.VisibleNodeMask=2;reject_before_probe("node mask");heap.VisibleNodeMask=1;
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(coherent_flags)|0x80000000u);
 reject_before_probe("heap flags",0x80000000u);
 // The shape of a shared create: the heap flag the D3D12 runtime adds is undefined in the DDI, so each
 // candidate bit is declined by the same check, under its own name, with the bit in the report.
 for(const uint32_t bit:{0x1u,0x40u}){
  heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(coherent_flags)|bit);reject_before_probe("heap flags",bit);
 }
 // BD-430: a texture on a CPU-visible heap needs L0 and a heap that allows buffers. The admitted case is the
 // committed texture above.
 resource.ResourceType=D3D12DDI_RT_TEXTURE2D;
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)|unsigned(D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE));
 reject_before_probe("texture on this heap");
 heap.Flags=coherent_flags;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;reject_before_probe("texture on this heap");
 heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;resource.ResourceType=D3D12DDI_RT_BUFFER;
 heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
 assert(creates==1 && makes_resident && makes_resident==evictions);
 expected_type=0;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
 // A committed texture on a heap without CPU access is raw memory like a buffer.
 for(const auto type:{D3D12DDI_RT_TEXTURE1D,D3D12DDI_RT_TEXTURE2D,D3D12DDI_RT_TEXTURE3D})
 for(const auto flags:{D3D12DDI_HEAP_FLAG_BUFFERS,D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES}){
  resource.ResourceType=type;
  heap.Flags=flags;events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==0);
  assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
#if defined(D3D12DDI_BUILD_VERSION_0119)
  // The same committed texture with the IMPLICIT bit of DDI 0115 and later.
  heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(flags)|unsigned(D3D12DDI_HEAP_FLAG_0115_IMPLICIT));events.clear();
  assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==0);
  assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
#endif
 }
#if defined(D3D12DDI_BUILD_VERSION_0119)
 // The committed GPU-only buffer of the same lab run: heap flags 0xa6 on L1.
 resource.ResourceType=D3D12DDI_RT_BUFFER;
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(D3D12DDI_HEAP_FLAG_0115_IMPLICIT)|unsigned(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)|
     unsigned(D3D12DDI_HEAP_FLAG_BUFFERS)|unsigned(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES));
 assert(unsigned(heap.Flags)==0xa6u);
 events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==0);
 assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
#endif
 resource.ResourceType=D3D12DDI_RT_TEXTURE2D;
 // System-wide coherence alone refuses a non-cross-adapter texture on a heap without CPU access.
 heap.Flags=D3D12DDI_HEAP_FLAGS(unsigned(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)|unsigned(D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE));
 reject_before_probe("texture on this heap");
 // Refused before any probe or allocation: a texture that is not the heap's one resource, a texture on a
 // CPU-visible heap that does not allow buffers, an unknown resource type, and a heap for buffers that does not
 // allow buffers.
 heap.Flags=D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
 req.flags=0;reject_before_probe("texture on this heap");req.flags=engine_ddi::kMemoryDedicated;
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;reject_before_probe("texture on this heap");
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;reject_before_probe("texture on this heap");
 heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
 resource.ResourceType=static_cast<D3D12DDI_RESOURCE_TYPE>(0x7f);reject_before_probe("resource type");
 resource.ResourceType=D3D12DDI_RT_BUFFER;reject_before_probe("buffer heap");
 req.resource=nullptr;reject_before_probe("buffer heap");req.resource=&resource;
 heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
 req.flags=engine_ddi::kMemoryPrimary;reject_before_probe("request flags");req.flags=engine_ddi::kMemoryDedicated;
 // BD-436: every failure after admission writes exactly one line, also where no check of this module declined.
 auto one_line=[&](ImportStage stage){
  const auto& report=owner.last_report();
  assert(report.stage==stage && report.line_written && lines_since_mark()==1);
 };
 mark_lines();req.memory_type_bits=2;assert(owner.allocate(&req,&memory)==E_INVALIDARG);req.memory_type_bits=0;
 one_line(ImportStage::MemoryType);
 mark_lines();gpu_address+=4096;events.clear();assert(owner.allocate(&req,&memory)==E_INVALIDARG && events=="AMZEUD" && !memory.memory);gpu_address-=4096;
 one_line(ImportStage::AddressAlignment);
 mark_lines();events.clear();fail_import=true;assert(owner.allocate(&req,&memory)==E_OUTOFMEMORY && !memory.memory && events=="AMZIEUD");fail_import=false;
 one_line(ImportStage::Import);assert(owner.last_report().vk_result==VK_ERROR_OUT_OF_DEVICE_MEMORY);
 events.clear();assert(owner.allocate(&req,&memory)==S_OK);fail_free=true;assert(owner.free(&memory)==E_FAIL && events=="AMZIEVU");
 fail_free=false;assert(owner.close_after_engine_retirement()==S_OK && events=="AMZIEVUUDP");
 // The runtime refuses the release by handle list: the record and its allocation stay, and the later
 // cleanup asks again with the same flags, without a second Vulkan free or unmap.
 events.clear();assert(owner.allocate(&req,&memory)==S_OK);fail_deallocate=true;
 assert(owner.free(&memory)==E_FAIL && events=="AMZIEVUD" && owner.owns_allocation(memory.allocation));
 assert(owner.last_free_report().stage==FreeStage::Deallocate && !owner.last_free_report().owner_expired);
 events.clear();assert(owner.close_after_engine_retirement()==E_FAIL && events=="D" && owner.owns_allocation(memory.allocation));
 // Owned for its cleanup, but retired: it is no backing for a new view.
 assert(!owner.borrow_backing(memory.allocation));
 fail_deallocate=false;events.clear();
 assert(owner.close_after_engine_retirement()==S_OK && events=="DP" && !owner.owns_allocation(memory.allocation));
 // Backing lent to a runtime callback: its release waits for every return and changes nothing before.
 events.clear();assert(owner.allocate(&req,&memory)==S_OK && !owner.borrow_backing(memory.allocation+1));
 assert(owner.borrow_backing(memory.allocation) && owner.borrow_backing(memory.allocation));
 assert(owner.free(&memory)==E_PENDING && events=="AMZIE");owner.return_backing(memory.allocation);
 assert(owner.free(&memory)==E_PENDING && events=="AMZIE");owner.return_backing(memory.allocation);
 owner.return_backing(memory.allocation);assert(owner.borrow_backing(memory.allocation));owner.return_backing(memory.allocation);
 assert(owner.free(&memory)==S_OK && events=="AMZIEVUD" && !owner.borrow_backing(memory.allocation));
 events.clear();assert(owner.close_after_engine_retirement()==S_OK && events=="P");
 // BD-045: a lock the ICD left (its Unlock2 failed, then vkFreeMemory gave the BO up) belongs to the release.
 // The shell unlocks it after vkFreeMemory, before the unmap: V N E U D.
 {
  const auto saved_type=expected_type;const auto saved_page=heap.CPUPageProperty;
  expected_type=1;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
  events.clear();assert(owner.allocate(&req,&memory)==S_OK && events=="AMZIE");
  D3DKMT_LOCK2 lock{};lock.hAllocation=memory.allocation;assert(owner.dispatch(BC250_HOST_Lock2,&lock)==S_OK);
  assert(owner.free(&memory)==S_OK && events=="AMZIELVNUD" && owner.last_free_report().unlocked);
  // The shell's own Unlock2 fails: the release stops there, the record keeps the lock and the allocation,
  // and close retries it, then releases the rest.
  events.clear();assert(owner.allocate(&req,&memory)==S_OK);
  lock={};lock.hAllocation=memory.allocation;assert(owner.dispatch(BC250_HOST_Lock2,&lock)==S_OK);
  fail_unlock=true;assert(owner.free(&memory)==E_FAIL && events=="AMZIELVN" && owner.owns_allocation(memory.allocation) &&
                          owner.last_free_report().stage==FreeStage::Unlock && !owner.last_free_report().unlocked);
  events.clear();assert(owner.close_after_engine_retirement()==E_FAIL && events=="N" && owner.owns_allocation(memory.allocation));
  fail_unlock=false;events.clear();
  assert(owner.close_after_engine_retirement()==S_OK && events=="NUDP" && !owner.owns_allocation(memory.allocation));
  // A failed Lock2 leaves no lock: free unlocks nothing.
  events.clear();assert(owner.allocate(&req,&memory)==S_OK);
  lock={};lock.hAllocation=memory.allocation;fail_lock=true;assert(owner.dispatch(BC250_HOST_Lock2,&lock)==E_FAIL);fail_lock=false;
  assert(owner.free(&memory)==S_OK && events=="AMZIELVUD" && !owner.last_free_report().unlocked);
  events.clear();assert(owner.close_after_engine_retirement()==S_OK && events=="P");
  expected_type=saved_type;heap.CPUPageProperty=saved_page;
 }
 // The linear primary: all three flags on a PRIMARY heap. The memory type is one of the image's, no
 // buffer is probed, the address needs the image's alignment only, and the kernel gets the LB7A
 // description with the image's pitch and the backing's size.
 {
  const auto old_probes=probes;const auto old_surfaces=surfaces;
  constexpr uint32_t primary=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
  D3D12DDIARG_CREATERESOURCE_0088 target{};target.ResourceType=D3D12DDI_RT_TEXTURE2D;target.Width=256;target.Height=64;
  target.DepthOrArraySize=1;target.MipLevels=1;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.SampleDesc={1,0};
  heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
  engine_ddi::MemoryRequest s=req;s.resource=&target;s.flags=primary;s.byte_size=65536;s.alignment=128;
  s.memory_type_bits=1;s.surface_row_pitch=1024;s.surface_layout_size=65536;expected_type=0;
  surface_format=D3DDDIFMT_A8R8G8B8;events.clear();
  // Created in one resource DDI, released in the one that destroys it: by the runtime resource.
  {OwnerScope create(&owner,0);
   assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE" && memory.memory_type_index==0 && memory.byte_size==65536);}
  {OwnerScope destroy(&owner,memory.allocation);
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUR" && probes==old_probes && surfaces==old_surfaces+1);
   assert(!owner.last_free_report().owner_expired && owner.last_free_report().surface);}
  assert(!owner.owns_allocation(memory.allocation));
  // A page-aligned address is enough for it; raw memory above needed 64 KiB. Handed back inside
  // the DDI that created it, as after an import the engine refuses.
  gpu_address+=4096;target.Format=DXGI_FORMAT_R8G8B8A8_UNORM;surface_format=D3DDDIFMT_A8B8G8R8;events.clear();
  {OwnerScope create(&owner,0);
   assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE" && memory.gpu_va==gpu_address);
   gpu_address-=4096;memory_va_bias=4096;assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");memory_va_bias=0;}
  // A 10-bit swap chain is four bytes a pixel as well and composed the same way, whatever the monitor's
  // depth: the kernel gets its D3DDDIFORMAT, A2B10G10R10 (the DXGI name counts from the low bits).
  target.Format=DXGI_FORMAT_R10G10B10A2_UNORM;surface_format=D3DDDIFMT_A2B10G10R10;events.clear();
  {OwnerScope create(&owner,0);
   assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
  // Construction that fails after the allocation releases it in the same DDI, by the same form.
  {OwnerScope create(&owner,0);target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;surface_format=D3DDDIFMT_A8R8G8B8;
   events.clear();fail_import=true;
   assert(owner.allocate(&s,&memory)==E_OUTOFMEMORY && !memory.memory && events=="AMZIEUR");fail_import=false;}
  target.Format=DXGI_FORMAT_R8G8B8A8_UNORM;surface_format=D3DDDIFMT_A8B8G8R8;
  // The image's memory types are the only ones: type 0 is not among these.
  s.memory_type_bits=2;events.clear();assert(owner.allocate(&s,&memory)==E_INVALIDARG && events.empty());s.memory_type_bits=1;
  auto refused=[&](HRESULT expected){
   const auto before=next_allocation;events.clear();
   assert(owner.allocate(&s,&memory)==expected && !memory.memory && events.empty() && next_allocation==before);
  };
  // Refused before any callback: a description the surface does not exist for, and one that the
  // reader's rules do not admit.
  // An FP16 swap chain is eight bytes a pixel: 128 pixels fill the 1024-byte pitch that held 256
  // four-byte ones, so the kernel gets A16B16G16R16F with the same pitch and size. At 256 pixels the
  // pitch is short by half: refused before any callback, by the table's bytes, not by a width * 4.
  target.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;refused(E_INVALIDARG);
  target.Width=128;surface_width=128;surface_format=D3DDDIFMT_A16B16G16R16F;events.clear();
  {OwnerScope create(&owner,0);
   assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE" && memory.byte_size==65536);
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
  target.Width=256;surface_width=256;surface_format=D3DDDIFMT_A8B8G8R8;
  target.Format=DXGI_FORMAT_R10G10B10A2_UINT;refused(E_NOTIMPL);target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  // A primary keeps the storage column: there is no D3DDDIFORMAT for an sRGB view, so a primary asked for in one
  // is refused here and not quietly given the UNORM row (BD-075 round 2, where the shared surface moved to
  // Bc250SharedSurfaceFormat and the primary did not).
  target.Format=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;refused(E_NOTIMPL);
  target.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;refused(E_NOTIMPL);target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  // BD-133, the D3D9 back buffer (lab arms B and C, 2026-10-12: format 88 refused). The primary form of the
  // Present copy's own surface for a B8G8R8X8 source and for its sRGB view: LB7A A8R8G8B8 (the A tag of the X8
  // bytes, lab arm B of 2026-10-12 18:35Z: the kernel present refused X8R8G8B8 against the A8R8G8B8 redirection
  // surface), the composed primary's v1 record and flags, no runtime resource, released by handle. The same request
  // with a runtime resource is refused by "primary format" as before: 88 and 93 have no row of their own, so no
  // primary of an application ever finds one.
  {
   engine_ddi::MemoryRequest own=s;own.rt_owner={};
   for(const DXGI_FORMAT f:{DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB}){
    target.Format=f;surface_format=D3DDDIFMT_A8R8G8B8;driver_surface_request=true;
    const auto before=surfaces;events.clear();
    assert(owner.allocate(&own,&memory)==S_OK && events=="AMZIE" && surfaces==before+1);
    assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
    assert(owner.last_free_report().driver_surface && owner.last_free_report().surface);
    driver_surface_request=false;
    refused(E_NOTIMPL);
    assert(owner.last_report().refusal && !std::strcmp(owner.last_report().refusal,"primary format"));
   }
   // The widening is the X8 pair and nothing else: the typeless family of B8G8R8X8 is refused for the driver's
   // own surface as well, before any callback.
   target.Format=DXGI_FORMAT_B8G8R8X8_TYPELESS;driver_surface_request=true;
   {
    const auto before=next_allocation;events.clear();
    assert(owner.allocate(&own,&memory)==E_NOTIMPL && !memory.memory && events.empty() && next_allocation==before);
    assert(owner.last_report().refusal && !std::strcmp(owner.last_report().refusal,"primary format"));
   }
   driver_surface_request=false;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;surface_format=D3DDDIFMT_A8B8G8R8;
  }
  target.MipLevels=2;refused(E_NOTIMPL);target.MipLevels=1;
  target.SampleDesc.Count=4;refused(E_NOTIMPL);target.SampleDesc.Count=1;
  target.DepthOrArraySize=2;refused(E_NOTIMPL);target.DepthOrArraySize=1;
  heap.Flags=D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;refused(E_NOTIMPL);
  heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;refused(E_NOTIMPL);
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
  s.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary;refused(E_NOTIMPL);
  s.flags=engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;refused(E_NOTIMPL);s.flags=primary;
  s.memory_type_bits=0;refused(E_INVALIDARG);s.memory_type_bits=1;
  s.surface_row_pitch=0;refused(E_INVALIDARG);s.surface_row_pitch=1000;refused(E_INVALIDARG);
  s.surface_row_pitch=1008;refused(E_INVALIDARG);s.surface_row_pitch=1024;
  s.byte_size=61440;s.surface_layout_size=61440;refused(E_INVALIDARG);
  s.byte_size=65537;refused(E_INVALIDARG);s.byte_size=65536;s.surface_layout_size=65536;
  s.surface_layout_size=65537;refused(E_INVALIDARG);s.surface_layout_size=65536;
  target.Width=8193;refused(E_INVALIDARG);target.Width=256;
  s.reserved2=1;refused(E_INVALIDARG);s.reserved2=0;
  // Raw memory carries no surface fields.
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;s=req;s.surface_row_pitch=1024;refused(E_INVALIDARG);
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
 }
 // BD-075, the shell half of a shared resource. Three requests, in the order one create makes them:
 // the shareable envelope (an ordinary dedicated request that says the resource may have to be shared),
 // the linear surface the runtime's refusal of that request asks for, and - on the opening side - an
 // allocation the runtime made itself, adopted without any allocate callback.
 {
  constexpr uint32_t shareable_flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable;
  constexpr uint32_t shared_flags=shareable_flags|engine_ddi::kMemoryLinearSurface;
  D3D12DDIARG_CREATERESOURCE_0088 target{};target.ResourceType=D3D12DDI_RT_TEXTURE2D;target.Width=256;target.Height=64;
  target.DepthOrArraySize=1;target.MipLevels=1;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.SampleDesc={1,0};
  target.Flags=static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(unsigned(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)|
      unsigned(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE));
  heap.Flags=D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;expected_type=0;
  engine_ddi::MemoryRequest s=req;s.resource=&target;s.flags=shareable_flags;
  // The policy of the envelope comes from the experiment list of the process. The checks of BD-217 below are
  // those of the default, whatever list the machine that runs this test has.
  assert(owner.envelope()==envelope_create(ddi_experiment_name()));
  owner.create_envelope_with(EnvelopeCreate::Linear);
  // BD-217: a runtime which accepts the ordinary allocation must not let BC2A
  // escape as a shared texture. Ask for LB7A before any allocation or import.
  events.clear();
  if(owner.allocate(&s,&memory)!=engine_ddi::kShareRequired || memory.memory || !events.empty()){
   std::puts("FAIL BD-217: shared-capable texture reached ordinary BC2A allocation");return 1;
  }
  // The decision is independent of the runtime's historical E_INVALIDARG.
  {
   const auto before=next_allocation;refuse_shareable_create=true;events.clear();mark_lines();
   assert(owner.allocate(&s,&memory)==engine_ddi::kShareRequired && !memory.memory && events.empty() &&
          next_allocation==before);
   const auto& report=owner.last_report();
   assert(report.stage==ImportStage::Surface && report.refusal &&
          !std::strcmp(report.refusal,"shared resource needs a surface record"));
   // BD-436: the answer that asks engine-ddi for the surface form is not a failure and writes no line.
   assert(!report.line_written && lines_since_mark()==0);
   // A request without sharing permission still passes through the callback's status.
   s.flags=engine_ddi::kMemoryDedicated;events.clear();mark_lines();
   assert(owner.allocate(&s,&memory)==E_INVALIDARG && !memory.memory && events=="A");
   assert(report.stage==ImportStage::AllocateCallback && report.line_written && lines_since_mark()==1);
   s.flags=shareable_flags;refuse_shareable_create=false;
  }
  // 3. The surface itself: the pitch and the backing engine-ddi measured for the image, published as the
  // LB7A description with the E26R v3 texture beside it. No buffer is probed, the address needs the
  // image's alignment only, and the record is the one the opener decodes.
  s.flags=shared_flags;s.byte_size=65536;s.alignment=128;s.memory_type_bits=1;
  s.surface_row_pitch=1024;s.surface_layout_size=65536;
  surface_format=D3DDDIFMT_A8R8G8B8;shared_dxgi=DXGI_FORMAT_B8G8R8A8_UNORM;shared_bind=0x28;
  {
   const auto old_probes=probes,old_surfaces=surfaces,old_shared=shared_created;
   events.clear();
   {OwnerScope create(&owner,0);
    assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE" && memory.byte_size==65536 &&
           memory.memory_type_index==0);}
   assert(shared_created==old_shared+1 && probes==old_probes && surfaces==old_surfaces);
   // One image owns this memory, so nothing is placed beside it; the allocation is this driver's.
   assert(owner.owns_allocation(memory.allocation) && !owner.borrow_backing(memory.allocation));
   {OwnerScope destroy(&owner,memory.allocation);
    assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");
    assert(owner.last_free_report().surface && !owner.last_free_report().adopted &&
           !owner.last_free_report().owner_expired);}
  }
  // The three view flags the DDI states positively are the three the record carries, and no others.
  for(const auto pair:{std::pair<unsigned,uint32_t>{unsigned(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET),0x20u},
                       {unsigned(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE),0x8u},
                       {unsigned(D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS),0x80u},
                       {unsigned(D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS),0u},
                       {0u,0u}}){
   target.Flags=static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(pair.first);shared_bind=pair.second;
   events.clear();{OwnerScope create(&owner,0);assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");}
   {OwnerScope destroy(&owner,memory.allocation);assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
  }
  target.Flags=static_cast<D3D12DDI_RESOURCE_FLAGS_0003>(unsigned(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)|
      unsigned(D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE));shared_bind=0x28;
  // The three policies of the envelope and the lists that select them. shared-create-retry-off wins,
  // private-tiled-off overrides private-tiled and the 64-bit Probe default, and a name is matched whole.
  constexpr EnvelopeCreate kDefaultEnvelope=sizeof(void*)>=8?EnvelopeCreate::Probe:EnvelopeCreate::Linear;
  assert(envelope_create(nullptr)==kDefaultEnvelope && envelope_create("")==kDefaultEnvelope);
  assert(envelope_create("deferred-replay-off,scanout-flip-off")==kDefaultEnvelope);
  assert(envelope_create("private-tiled")==EnvelopeCreate::Probe);
  assert(envelope_create("deferred-replay-off,private-tiled")==EnvelopeCreate::Probe);
  assert(envelope_create("private-tiled-off")==EnvelopeCreate::Linear &&
         envelope_create("private-tiled,private-tiled-off")==EnvelopeCreate::Linear &&
         envelope_create("private-tile")==kDefaultEnvelope);
  assert(envelope_create("shared-create-retry-off")==EnvelopeCreate::Ordinary);
  assert(envelope_create("private-tiled,shared-create-retry-off")==EnvelopeCreate::Ordinary);
  assert(envelope_create("private-tiled-off,shared-create-retry-off")==EnvelopeCreate::Ordinary);
  // private-tiled, EnvelopeCreate::Probe. The first request of a create inside the envelope is the ordinary
  // BC2A allocation with a CPU view, and the runtime's answer to it decides.
  {
   engine_ddi::MemoryRequest p=req;p.resource=&target;p.flags=shareable_flags;
   owner.create_envelope_with(EnvelopeCreate::Probe);expect_cpu_view=true;
   const auto tiled=owner.envelope_tiled(),shared=owner.envelope_shared();
   // A private texture: the runtime accepts the probe, so the texture is an ordinary allocation of this
   // driver. No surface record, no kShareRequired, and the release is the ordinary one by handle.
   {
    const auto old_shared=shared_created,old_surfaces=surfaces,old_probes=probes;
    events.clear();
    assert(owner.allocate(&p,&memory)==S_OK && events=="AMZIE" && memory.memory && memory.memory_type_index==0);
    assert(!owner.last_report().refusal && owner.last_report().stage==ImportStage::Done);
    assert(owner.envelope_tiled()==tiled+1 && owner.envelope_shared()==shared);
    assert(shared_created==old_shared && surfaces==old_surfaces && probes==old_probes+1);
    assert(owner.owns_allocation(memory.allocation));
    assert(owner.free(&memory)==S_OK && events=="AMZIEVUD" && !owner.last_free_report().surface);
   }
   // A shared create: the runtime refuses the probe with E_INVALIDARG. Nothing is kept, and the answer asks
   // engine-ddi for the linear surface.
   {
    const auto before=next_allocation;refuse_shareable_create=true;events.clear();
    assert(owner.allocate(&p,&memory)==engine_ddi::kShareRequired && !memory.memory && events=="A" &&
           next_allocation==before);
    const auto& report=owner.last_report();
    assert(report.stage==ImportStage::AllocateCallback && report.refusal &&
           !std::strcmp(report.refusal,"shared resource needs a surface record"));
    assert(owner.envelope_tiled()==tiled+1 && owner.envelope_shared()==shared+1);
    // Only E_INVALIDARG is that answer. Any other failure of the callback is the create's own failure.
    refuse_shareable_status=E_OUTOFMEMORY;events.clear();
    assert(owner.allocate(&p,&memory)==E_OUTOFMEMORY && !memory.memory && events=="A");
    assert(owner.envelope_shared()==shared+1);
    refuse_shareable_status=E_INVALIDARG;
    // A request without sharing permission is no probe: no CPU view, and the callback's status as it is.
    expect_cpu_view=false;p.flags=engine_ddi::kMemoryDedicated;events.clear();
    assert(owner.allocate(&p,&memory)==E_INVALIDARG && !memory.memory && events=="A");
    assert(owner.envelope_shared()==shared+1);
    p.flags=shareable_flags;refuse_shareable_create=false;
   }
   // The second request of that shared create is the surface of BD-075, unchanged by the policy.
   {
    const auto old_shared=shared_created;
    events.clear();
    {OwnerScope create(&owner,0);assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");}
    assert(shared_created==old_shared+1 && owner.envelope_tiled()==tiled+1);
    {OwnerScope destroy(&owner,memory.allocation);assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
   }
   // shared-create-retry-off, EnvelopeCreate::Ordinary: the GPU-only allocation without a CPU view, and never
   // kShareRequired, also when the runtime refuses.
   owner.create_envelope_with(EnvelopeCreate::Ordinary);
   events.clear();
   assert(owner.allocate(&p,&memory)==S_OK && events=="AMZIE" && owner.envelope_tiled()==tiled+1);
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
   refuse_shareable_create=true;events.clear();
   assert(owner.allocate(&p,&memory)==E_INVALIDARG && !memory.memory && events=="A");
   assert(owner.envelope_shared()==shared+1);
   refuse_shareable_create=false;
   owner.create_envelope_with(EnvelopeCreate::Linear);
  }
  // #62: keep the WPF target, unrelated private BGRA targets and one shared texture live together.
  // Count accepted BC2A view bytes at the peak. The fake runtime cannot measure process VA.
  {
   constexpr unsigned private_count=5;
   constexpr UINT64 tiled_bytes=589824;       // #62 before the linear retry, also 384 x 384 x 4
   auto peak=[&](std::optional<EnvelopeCreate> forced){
    ImportReleasePolicy policy{};policy.progress_gate=true;
    RuntimeHeapImports batch(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),
                             gipa,identity,policy);
    batch.bind_progress({&batch,progress_snapshot_cb,progress_retired_cb});
    assert(batch.initialize()==S_OK);
    if(forced)batch.create_envelope_with(*forced);
    else if(*ddi_experiment_name())batch.create_envelope_with(envelope_create(nullptr));
    const auto before=accepted_view_bytes;
    engine_ddi::ImportedMemory items[private_count+1]{};
    expect_cpu_view=batch.envelope()==EnvelopeCreate::Probe;
    for(unsigned i=0;i<=private_count;++i){
     auto image=target;
     image.Width=shared_width=384;image.Height=shared_height=(i?384:261);
     image.Format=i?DXGI_FORMAT_B8G8R8A8_UNORM:DXGI_FORMAT_B8G8R8X8_UNORM;
     shared_dxgi=image.Format;shared_pitch=1536;shared_size=i?tiled_bytes:405504;
     auto p=req;p.resource=&image;p.flags=shareable_flags;p.byte_size=probe_size=held_override=tiled_bytes;
     p.rt_owner.handle=expected_rt_owner=handle<void*>(2+i);
     OwnerScope create(&batch,0);
     refuse_shareable_create=(i==private_count);
     HRESULT hr=batch.allocate(&p,&items[i]);
     if(refuse_shareable_create)assert(hr==engine_ddi::kShareRequired);
     refuse_shareable_create=false;
     if(hr==engine_ddi::kShareRequired){
      p.flags=shared_flags;p.memory_type_bits=1;p.alignment=128;p.surface_row_pitch=shared_pitch;
      p.byte_size=p.surface_layout_size=held_override=shared_size;
      hr=batch.allocate(&p,&items[i]);
     }
     assert(hr==S_OK && batch.owns_allocation(items[i].allocation));
    }
    const UINT64 bytes=accepted_view_bytes-before;
    events.clear();progress_retired_flag=false;
    for(unsigned i=0;i<=private_count;++i){
     held_override=items[i].byte_size;expected_rt_owner=handle<void*>(2+i);
     OwnerScope destroy(&batch,items[i].allocation);
     assert(batch.free(&items[i])==S_OK);
    }
    // Only accepted private probes can outlive their destroy. All have the same size in this batch.
    const auto held=batch.held_count();
    assert(batch.held_bytes()==bytes && held*tiled_bytes==bytes);
    assert(std::count(events.begin(),events.end(),'R')==int(private_count+1-held));
    events.clear();progress_retired_flag=true;batch.retire_held();
    assert(std::count(events.begin(),events.end(),'D')==int(held));
    assert(!batch.held_count() && !batch.held_bytes() && !batch.forced_releases());
    assert(batch.close_after_engine_retirement()==S_OK && batch.discard_metadata()==0);
    return bytes;
   };
   const auto probe=peak(EnvelopeCreate::Probe),linear=peak(EnvelopeCreate::Linear);
   assert(probe==private_count*tiled_bytes && !linear);
   assert(peak(std::nullopt)==(sizeof(void*)<8?linear:probe));
   expected_rt_owner=handle<void*>(2);expect_cpu_view=false;held_override=0;probe_size=4096;
   shared_width=256;shared_height=64;shared_pitch=1024;shared_size=65536;
  }
  // Every refusal of the shared surface names its own check, before any callback, and allocates nothing.
  auto refused=[&](HRESULT expected,const char* why){
   const auto before=next_allocation;events.clear();
   assert(owner.allocate(&s,&memory)==expected && !memory.memory && events.empty() && next_allocation==before);
   const auto& report=owner.last_report();
   assert(report.refusal && !std::strcmp(report.refusal,why));
  };
  // A shared surface is nobody's primary, and it lives in the one video memory pool this part has. The
  // PRIMARY heap flag is admitted for a primary request alone, so a shared request on such a heap is
  // declined one check earlier, by the heap flags, with the bit in the report.
  heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
  refused(E_NOTIMPL,"heap flags");
  assert(owner.last_report().unimplemented_heap_flags==unsigned(D3D12DDI_HEAP_FLAG_PRIMARY));
  heap.Flags=D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;refused(E_NOTIMPL,"shared surface shape");
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
  // The two flag combinations that are two contracts at once, and the one that is a heap to place shared
  // resources in later: each declined by name, not reduced to something this shell knows.
  s.flags=shared_flags|engine_ddi::kMemoryPrimary;refused(E_NOTIMPL,"request flags");
  s.flags=engine_ddi::kMemoryShareable;refused(E_NOTIMPL,"shareable heap without a resource");
  s.flags=shared_flags;
  // The geometry and the format are the surface rules, under the shared names.
  target.Format=DXGI_FORMAT_R10G10B10A2_UINT;refused(E_NOTIMPL,"shared surface format");
  target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  // BD-075 round 2: a shared surface's format is Bc250SharedSurfaceFormat's, so the sRGB view of either 8-bit row
  // is admitted and publishes its storage row - the LB7A format and the record's own DXGI number, which is the
  // view the creator asked for. This gate was the storage column alone, and s12to11-srgb died here with
  // "shared surface format" after engine-ddi had already admitted the description and retried (lab 03:06Z).
  // The other COMPOSED rows have no sRGB sibling, so there is nothing more to admit.
  for(const auto& row:{std::tuple<DXGI_FORMAT,DXGI_FORMAT,unsigned long>
                      {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,D3DDDIFMT_A8R8G8B8},
                      {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,D3DDDIFMT_A8B8G8R8},
                      // BD-408: the X views of the BGRA8 storage row, for a runtime resource (the HLK FlipQueue
                      // writer's D3D9 X8R8G8B8 texture): LB7A A8R8G8B8 under a record of the X format itself.
                      {DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM,D3DDDIFMT_A8R8G8B8},
                      {DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,D3DDDIFMT_A8R8G8B8}}){
   target.Format=std::get<0>(row);shared_dxgi=std::get<1>(row);surface_format=std::get<2>(row);
   const auto before=shared_created;events.clear();
   {OwnerScope create(&owner,0);assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");}
   assert(shared_created==before+1);
   {OwnerScope destroy(&owner,memory.allocation);assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
  }
  target.Format=DXGI_FORMAT_B8G8R8X8_TYPELESS;refused(E_NOTIMPL,"shared surface format");
  target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;shared_dxgi=DXGI_FORMAT_B8G8R8A8_UNORM;
  surface_format=D3DDDIFMT_A8R8G8B8;
  s.surface_layout_size=65537;refused(E_INVALIDARG,"shared surface layout");s.surface_layout_size=65536;
  s.surface_row_pitch=0;refused(E_INVALIDARG,"shared surface layout");s.surface_row_pitch=1024;
  target.MipLevels=2;refused(E_NOTIMPL,"shared surface shape");target.MipLevels=1;
  target.SampleDesc.Count=4;refused(E_NOTIMPL,"shared surface shape");target.SampleDesc.Count=1;
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;refused(E_NOTIMPL,"shared surface shape");
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
  // A pitch the record's own rules refuse never reaches a callback either: prepare_shared_surface takes it.
  {
   const auto before=next_allocation;s.surface_row_pitch=1020;events.clear();
   assert(owner.allocate(&s,&memory)==E_INVALIDARG && events.empty() && next_allocation==before);
   s.surface_row_pitch=1024;
  }
  // BD-435: ENGINE LAYOUT 2D texture (kMemoryDedicated | kMemoryEngineLayout), reproducing the exact HLK 5e82cf1e
  // WGF11PixelShader shape (R32_UINT/R32_SINT, 120x1/30x1, heap flags 0xa6, pool L1, CPU page NOT_AVAILABLE).
  // Publishes the 240-byte S26R record + 192-byte BC2A shared blob, does not set record->surface, and releases by
  // handle (D) rather than owner (R).
  {
   D3D12DDIARG_CREATEHEAP_0001 el_heap{};
   el_heap.ByteSize=4096;el_heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   el_heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
   el_heap.Flags=static_cast<D3D12DDI_HEAP_FLAGS>(
       D3D12DDI_HEAP_FLAG_BUFFERS|D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES
#if defined(D3D12DDI_BUILD_VERSION_0119)
       |D3D12DDI_HEAP_FLAG_0115_IMPLICIT
#endif
   );
   el_heap.CreationNodeMask=el_heap.VisibleNodeMask=1;
   D3D12DDIARG_CREATERESOURCE_0088 el_res{};
   el_res.ResourceType=D3D12DDI_RT_TEXTURE2D;el_res.Width=120;el_res.Height=1;
   el_res.DepthOrArraySize=1;el_res.MipLevels=1;el_res.Format=DXGI_FORMAT_R32_SINT;
   el_res.SampleDesc={1,0};
   el_res.Flags=static_cast<decltype(el_res.Flags)>(
       D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE|D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS|
       D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
   BC250_SHARED_RESOURCE trec{};
   trec.Magic=BC250_SHARED_RESOURCE_MAGIC;trec.Version=BC250_SHARED_RESOURCE_VERSION;
   trec.Bytes=BC250_SHARED_RESOURCE_BYTES;trec.Dimension=BC250_SHARED_RESOURCE_TEXTURE2D;
   trec.Width=120;trec.Height=1;trec.MipLevels=1;trec.ArraySize=1;
   trec.Format=DXGI_FORMAT_R32_SINT;trec.SampleCount=1;trec.Usage=BC250_SR_USAGE_DEFAULT;
   trec.BindFlags=BC250_SR_BIND_SHADER_RESOURCE|BC250_SR_BIND_UNORDERED_ACCESS;
   trec.CreateUsage=0x13u;trec.SharingMode=BC250_SR_VK_SHARING_EXCLUSIVE;
   trec.ImageType=BC250_SR_VK_IMAGE_TYPE_2D;trec.VkFormat=99u;
   trec.ExtentWidth=120;trec.ExtentHeight=1;trec.ExtentDepth=1;
   trec.VkMipLevels=1;trec.VkArrayLayers=1;trec.VkSamples=BC250_SR_VK_SAMPLE_COUNT_1;
   trec.Tiling=BC250_SR_VK_TILING_LINEAR;trec.InitialLayout=BC250_SR_VK_LAYOUT_UNDEFINED;
   trec.MemorySize=512;trec.MemoryAlignment=256;trec.MemoryTypeBits=1;
   trec.CreatorApi=BC250_SR_CREATOR_D3D12;
   trec.LayoutHash=Bc250SharedResourceLayoutAdd(BC250_SR_FNV_BASIS,0,512,0,0);
   for(unsigned i=0;i<16;++i){trec.DeviceUuid[i]=uint8_t(0x43+i);trec.DriverUuid[i]=uint8_t(0x80+i);}

   engine_ddi::MemoryRequest el{};el.size=sizeof(el);
   el.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryEngineLayout;
   el.rt_owner={handle<void*>(2)};el.heap=&el_heap;el.resource=&el_res;
   el.byte_size=4096;el.alignment=4096;el.memory_type_bits=1;
   el.engine_layout_record=&trec;el.engine_layout_bytes=sizeof(trec);

   held_override=4096;expected_type=0;
   const unsigned before_el=engine_layout_buffers;events.clear();
   assert(owner.allocate(&el,&memory)==S_OK && events=="AMZIE" && engine_layout_buffers==before_el+1 &&
          memory.byte_size==4096 && memory.memory_type_index==0);
   assert(engine_layout_record.Dimension==BC250_SHARED_RESOURCE_TEXTURE2D && engine_layout_record.Width==120 &&
          engine_layout_record.Format==DXGI_FORMAT_R32_SINT);
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD" && !owner.last_free_report().surface &&
          !owner.last_free_report().adopted);

   auto el_refused=[&](HRESULT want,const char* why){
    const auto alloc_before=next_allocation;events.clear();
    assert(owner.allocate(&el,&memory)==want && events.empty() && next_allocation==alloc_before &&
           owner.last_report().refusal && !std::strcmp(owner.last_report().refusal,why));
   };
   el.reserved3=1;el_refused(E_INVALIDARG,"malformed request");el.reserved3=0;
   el.flags=engine_ddi::kMemoryEngineLayout;el_refused(E_NOTIMPL,"request flags");
   el.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryEngineLayout|engine_ddi::kMemoryShareable;
   el_refused(E_NOTIMPL,"request flags");
   el.flags=engine_ddi::kMemoryDedicated;el_refused(E_INVALIDARG,"engine layout record without flag");
   el.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryEngineLayout;
   el.engine_layout_bytes=BC250_SHARED_RESOURCE_BYTES-1;el_refused(E_INVALIDARG,"engine layout texture");
   el.engine_layout_bytes=sizeof(trec);
   el_heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;el_refused(E_INVALIDARG,"engine layout texture");
   el_heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
   el_res.Width=30;el_refused(E_INVALIDARG,"engine layout texture match");el_res.Width=120;
   el.memory_type_bits=2;el_refused(E_INVALIDARG,"engine layout texture match");el.memory_type_bits=1;
   BC250_SHARED_RESOURCE broken=trec;broken.Magic=0;el.engine_layout_record=&broken;
   el_refused(E_INVALIDARG,"engine layout texture record");el.engine_layout_record=&trec;
   held_override=0;
  }
  // BD-133: the Present copy's own surface. engine-ddi asks for this same shared linear surface with no
  // runtime resource of its own (resources.cpp, make_present_copy leaves rt_owner empty), because no resource
  // of the runtime's owns it: the shell created it inside pfnPresent to copy a back buffer into. So the
  // allocation is this driver's alone, the runtime destroys nothing of it, and the release goes by handle list
  // (D) and not by the resource (R) - outside any owner scope, which is where a Present's release happens.
  {
   engine_ddi::MemoryRequest own=s;own.rt_owner={};
   driver_surface_request=true;
   const auto before=shared_created;events.clear();
   assert(owner.allocate(&own,&memory)==S_OK && events=="AMZIE" && shared_created==before+1);
   assert(owner.owns_allocation(memory.allocation));
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
   {
    const auto& report=owner.last_free_report();
    assert(report.driver_surface && report.surface && !report.adopted && !report.owner_expired &&
           report.stage==FreeStage::Done);
   }
   // The owner rule of a linear primary is the runtime resource's; a surface with no resource takes no
   // authority from a create scope it happens to run inside, and its release is the same by-handle release
   // there as anywhere else. Before BD-133 the authority was given by the scope alone, so such a surface
   // could only ever be released on that one thread inside that one DDI, and never by a Present.
   events.clear();
   {OwnerScope create(&owner,0);assert(owner.allocate(&own,&memory)==S_OK && events=="AMZIE");}
   assert(owner.free(&memory)==S_OK && events=="AMZIEVUD" && owner.last_free_report().driver_surface);
   // The negative control: the same surface request with a runtime resource is unchanged - released by that
   // resource, inside its own destroy, and never marked a driver surface.
   driver_surface_request=false;events.clear();
   {OwnerScope create(&owner,0);assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");}
   {OwnerScope destroy(&owner,memory.allocation);
    assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");
    const auto& report=owner.last_free_report();
    assert(report.surface && !report.driver_surface && !report.adopted && !report.owner_expired);}
  }
  // BD-133, the D3D9 back buffer (lab arms B and C, 2026-10-12: "format has no linear surface", format 88). The
  // shared form of the Present copy's own surface for a B8G8R8X8 source and for its sRGB view. The wire has no
  // record for a B8G8R8X8 source (no row has its DXGI number), so the surface goes out as LB7A A8R8G8B8, the A tag
  // of its bytes, under the 12-byte v1 record, without PRIMARY and on video present source 0, and never as a v3
  // record that would name a DXGI format the record's LB7A format does not have. With a runtime resource the same
  // request is an application's shared surface (BD-408, the HLK FlipQueue writer's D3D9 X8R8G8B8 texture): it gets
  // the v3 record of the X view over the storage row.
  {
   engine_ddi::MemoryRequest own=s;own.rt_owner={};
   for(const DXGI_FORMAT f:{DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB}){
    target.Format=f;surface_format=D3DDDIFMT_A8R8G8B8;driver_surface_request=true;
    const auto before_own=own_shared_surfaces,before_wire=shared_created;events.clear();
    assert(owner.allocate(&own,&memory)==S_OK && events=="AMZIE");
    assert(own_shared_surfaces==before_own+1 && shared_created==before_wire);
    assert(owner.owns_allocation(memory.allocation));
    D3DKMT_LOCK2 forbidden{};forbidden.hAllocation=memory.allocation;
    assert(owner.dispatch(BC250_HOST_Lock2,&forbidden)==E_INVALIDARG && events=="AMZIE");
    assert(owner.free(&memory)==S_OK && events=="AMZIEVUD");
    assert(owner.last_free_report().driver_surface && owner.last_free_report().surface &&
           owner.last_free_report().stage==FreeStage::Done);
    driver_surface_request=false;
    // BD-408: with a runtime resource the same request is an application's shared surface of an X view. It gets the
    // v3 record of the X format over LB7A A8R8G8B8 (the record row), not the copy surface's form above.
    shared_dxgi=f;
    {
     const auto app_own=own_shared_surfaces,app_wire=shared_created;events.clear();
     {OwnerScope create(&owner,0);assert(owner.allocate(&s,&memory)==S_OK && events=="AMZIE");}
     assert(shared_created==app_wire+1 && own_shared_surfaces==app_own);
     {OwnerScope destroy(&owner,memory.allocation);assert(owner.free(&memory)==S_OK && events=="AMZIEVUR");}
    }
   }
   // The typeless family of B8G8R8X8 has no surface for the driver's own request either.
   target.Format=DXGI_FORMAT_B8G8R8X8_TYPELESS;driver_surface_request=true;
   {
    const auto before=next_allocation;events.clear();
    assert(owner.allocate(&own,&memory)==E_NOTIMPL && !memory.memory && events.empty() && next_allocation==before);
    assert(owner.last_report().refusal && !std::strcmp(owner.last_report().refusal,"shared surface format"));
   }
   driver_surface_request=false;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
   surface_format=D3DDDIFMT_A8R8G8B8;shared_dxgi=DXGI_FORMAT_B8G8R8A8_UNORM;
  }
  // 4. The open path. The allocation exists, the runtime opened it for this device: no allocate callback runs,
  // and destroying the opened resource inside pfnDestroyHeapAndResource calls pfnDeallocateCb with rt_owner
  // (d3cc07b7, ResourceHeaps.md "DestroyHeap"). Failed-open rollbacks and DestroyDevice teardown do not.
  engine_ddi::AdoptRequest adopt{};adopt.size=sizeof(adopt);adopt.flags=shared_flags;
  adopt.rt_owner={handle<void*>(2)};adopt.byte_size=65536;adopt.alignment=128;adopt.memory_type_bits=1;
  {
   engine_ddi::ImportedMemory borrowed{};
   adopt.allocation=++next_allocation;                  // the handle pOpenAllocationInfo[0] carried
   const unsigned adopted_makes=makes_resident,adopted_evicts=evictions;
   events.clear();
   assert(owner.adopt(&adopt,&borrowed)==S_OK && events=="MZIE" && borrowed.allocation==adopt.allocation &&
          borrowed.byte_size==65536 && borrowed.memory_type_index==0 && borrowed.gpu_va==gpu_address);
   // The open DDI still owns a live handle here. Its temporary residency increment
   // must be returned now, before a later destroy can make that handle stale.
   assert(makes_resident==adopted_makes+1 && evictions==adopted_evicts+1);
   // In the store like any other allocation, so the ICD's Lock2/Unlock2 reach this record and its own state
   // checks (owns_allocation). No view is ever placed beside the opened image.
   assert(owner.owns_allocation(borrowed.allocation) && !owner.borrow_backing(borrowed.allocation));
   // The same handle adopted twice with distinct rt_owners: two records, two imports, two independent releases.
   // destroy_in_owner_scope identifies each record by its cookie so each destroy deallocates its own rt_owner.
   {
    engine_ddi::AdoptRequest adopt2=adopt;adopt2.rt_owner={handle<void*>(3)};
    engine_ddi::ImportedMemory again{};events.clear();
    assert(owner.adopt(&adopt2,&again)==S_OK && events=="MZIE" && again.allocation==adopt.allocation &&
           again.cookie && again.cookie!=borrowed.cookie);
    assert(makes_resident==adopted_makes+2 && evictions==adopted_evicts+2);
    assert(owner.owns_allocation(again.allocation));
    // A scope naming borrowed's cookie does not authorize again's deallocate callback.
    events.clear();
    {OwnerScope wrong(&owner,borrowed.allocation,borrowed.cookie);
     assert(owner.free(&again)==S_OK && events=="VU");}
    assert(owner.last_free_report().adopted && owner.last_free_report().stage==FreeStage::Done);
    assert(owner.free(&again)==E_INVALIDARG && owner.owns_allocation(borrowed.allocation));
    // Re-adopt with distinct rt_owner and destroy inside its own cookie scope -> calls pfnDeallocateCb(rt_owner=3).
    events.clear();assert(owner.adopt(&adopt2,&again)==S_OK && events=="MZIE");
    expected_rt_owner=handle<void*>(3);events.clear();
    assert(destroy_in_owner_scope(&owner,again.allocation,again.cookie,[&]() noexcept {
     assert(owner.free(&again)==S_OK && events=="VUR");
    })==S_OK);
    expected_rt_owner=handle<void*>(2);
    assert(owner.owns_allocation(borrowed.allocation));
   }
   // Destroying an adopted allocation inside its destroy owner scope calls pfnDeallocateCb with rt_owner
   // and ASSUME_NOT_IN_USE | SYNCHRONOUS_DESTROY ('R'), releasing the kernel DXGRESOURCE/DXGALLOCATION
   // before pfnDestroyHeapAndResource returns (d3cc07b7, ResourceHeaps.md).
   const unsigned evicted_before=evictions;
   events.clear();
   assert(destroy_in_owner_scope(&owner,borrowed.allocation,borrowed.cookie,[&]() noexcept {
    assert(owner.free(&borrowed)==S_OK && events=="VUR" && evictions==evicted_before);
   })==S_OK);
   assert(owner.last_free_report().adopted && owner.last_free_report().surface &&
          owner.last_free_report().stage==FreeStage::Done && !owner.last_free_report().owner_expired);
   assert(!owner.owns_allocation(borrowed.allocation) && owner.free(&borrowed)==E_INVALIDARG);
   // d3cc07b7: adopted allocation destroyed inside destroy_in_owner_scope with proved == false calls
   // pfnDeallocateCb with hResource = rt_owner and flags NONE ('r'), releasing mapping to OS (no 'U', no 'E').
   {
    engine_ddi::AdoptRequest unp=adopt;unp.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_unp{};events.clear();
    assert(owner.adopt(&unp,&mem_unp)==S_OK && events=="MZIE");
    events.clear();
    assert(destroy_in_owner_scope(&owner,mem_unp.allocation,mem_unp.cookie,[&]() noexcept {
     assert(owner.free(&mem_unp,false)==S_OK && events=="Vr");
    })==S_OK);
    assert(owner.last_free_report().adopted && owner.last_free_report().stage==FreeStage::Done &&
           !owner.last_free_report().owner_expired);
    assert(!owner.owns_allocation(mem_unp.allocation));
   }
   // Defensive fallback when rt_owner is null: destroy_in_owner_scope calls pfnDeallocateCb by HandleList.
   {
    engine_ddi::AdoptRequest null_rt=adopt;null_rt.rt_owner={};null_rt.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_null{};events.clear();
    assert(owner.adopt(&null_rt,&mem_null)==S_OK && events=="MZIE");
    events.clear();
    assert(destroy_in_owner_scope(&owner,mem_null.allocation,mem_null.cookie,[&]() noexcept {
     assert(owner.free(&mem_null)==S_OK && events=="VUD");
    })==S_OK);
    assert(!owner.owns_allocation(mem_null.allocation));
   }
   // Failed-open rollback inside create_in_owner_scope (as when CreateHeapFromMemory/CreatePlacedResource1 fails
   // after adopt_memory succeeds) must NOT call pfnDeallocateCb (zero double-free).
   {
    engine_ddi::AdoptRequest rollback=adopt;rollback.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_rb{};events.clear();
    assert(create_in_owner_scope(&owner,[&]() noexcept {
     assert(owner.adopt(&rollback,&mem_rb)==S_OK && events=="MZIE");
     events.clear();
     assert(owner.free(&mem_rb)==S_OK && events=="VU");
     return E_OUTOFMEMORY;
    })==E_OUTOFMEMORY);
    assert(!owner.owns_allocation(rollback.allocation));
   }
   // Placed resource + adopted heap refcount order (res-then-heap and heap-then-res): an earlier
   // destroy_in_owner_scope that drops refs without freeing the backing does NOT revoke rt_owner; the
   // final destroy_in_owner_scope that drops refs to 0 calls pfnDeallocateCb exactly once ('R').
   for(int order=0;order<2;++order){
    engine_ddi::AdoptRequest placed_heap=adopt;placed_heap.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_ph{};events.clear();
    assert(owner.adopt(&placed_heap,&mem_ph)==S_OK && events=="MZIE");
    // First destroy call (placed resource in order 0, heap in order 1): refs remain > 0, no free().
    events.clear();
    assert(destroy_in_owner_scope(&owner,mem_ph.allocation,mem_ph.cookie,[&]() noexcept {})==S_OK);
    assert(events.empty() && owner.owns_allocation(mem_ph.allocation));
    // Second destroy call (heap in order 0, placed resource in order 1): refs reach 0, free() runs once.
    events.clear();
    assert(destroy_in_owner_scope(&owner,mem_ph.allocation,mem_ph.cookie,[&]() noexcept {
     assert(owner.free(&mem_ph)==S_OK && events=="VUR");
    })==S_OK);
    assert(!owner.owns_allocation(mem_ph.allocation));
   }
   // DestroyDevice teardown (close_after_engine_retirement outside destroy_in_owner_scope) after a failed
   // pfnDeallocateCb inside destroy_in_owner_scope forgets the borrowed record without calling pfnDeallocateCb again.
   {
    RuntimeHeapImports teardown(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),
                                gipa,identity,ImportReleasePolicy::off());
    assert(teardown.initialize()==S_OK);
    engine_ddi::AdoptRequest td=adopt;td.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_td{};events.clear();
    assert(teardown.adopt(&td,&mem_td)==S_OK && events=="MZIE");
    fail_deallocate=true;events.clear();
    assert(destroy_in_owner_scope(&teardown,mem_td.allocation,mem_td.cookie,[&]() noexcept {
     assert(teardown.free(&mem_td)==E_FAIL && events=="VUR");
    })==S_OK);
    fail_deallocate=false;
    assert(teardown.owns_allocation(td.allocation));
    events.clear();
    assert(teardown.close_after_engine_retirement()==S_OK && events=="P");
    assert(!teardown.owns_allocation(td.allocation) && teardown.discard_metadata()==0);
   }
  }
  // BD-373, the open of a buffer in the ENGINE LAYOUT form: kMemoryDedicated|kMemoryShareable alone and no memory
  // types. The types and the alignment come from a probe buffer of the whole allocation, as allocate() takes them;
  // destroy inside its destroy owner scope calls pfnDeallocateCb with rt_owner ('R') and no Evict.
  {
   engine_ddi::AdoptRequest open=adopt;open.flags=shareable_flags;open.memory_type_bits=0;open.alignment=65536;
   open.allocation=++next_allocation;
   engine_ddi::ImportedMemory borrowed{};
   // The heap alignment (64 KiB) is above one page, and the creator chose the allocation's placement, so the
   // address comes from a reservation ('S'), not from what VidMm picks.
   probe_size=65536;msaa_alignment=65536;
   const auto old_probes=probes;const unsigned makes=makes_resident,evicts=evictions;
   events.clear();reserves=0;
   assert(owner.adopt(&open,&borrowed)==S_OK && events=="SMZIE" && probes==old_probes+1 && reserves==1 &&
          reserved_span==131072 && borrowed.allocation==open.allocation && borrowed.byte_size==65536 &&
          borrowed.memory_type_index==0 && borrowed.gpu_va==aligned_va && !(aligned_va&65535));
   assert(makes_resident==makes+1 && evictions==evicts+1);
   assert(owner.owns_allocation(borrowed.allocation) && !owner.borrow_backing(borrowed.allocation));
   const unsigned evicted_before=evictions;
   events.clear();
   {OwnerScope destroy(&owner,borrowed.allocation,borrowed.cookie);
    assert(owner.free(&borrowed)==S_OK && events=="VUR" && evictions==evicted_before);}
   assert(owner.last_free_report().adopted && !owner.last_free_report().surface &&
          owner.last_free_report().stage==FreeStage::Done && !owner.last_free_report().owner_expired);
   // An allocation smaller than a buffer of this device over it needs (the stub's buffers need 64 KiB) is refused
   // after the probe and before any map.
   probe_size=4096;open.allocation=next_allocation+1;open.byte_size=4096;
   engine_ddi::ImportedMemory short_memory{};events.clear();mark_lines();
   assert(owner.adopt(&open,&short_memory)==E_INVALIDARG && !short_memory.memory && events.empty());
   assert(owner.last_report().refusal &&
          !std::strcmp(owner.last_report().refusal,"buffer needs more than the allocation"));
   // BD-436: an open that fails also writes its one line.
   assert(owner.last_report().line_written && lines_since_mark()==1);
   // The lab shape (2026-11-13, buffer-100 of tools/win/shared-interop): a 100-byte D3D11 shared buffer is one
   // page, and VidMm placed it at a 4 KiB address (100a01000, off by 4096), which the 64 KiB check refused. The
   // map now names a 64 KiB base inside a reservation of one page plus the alignment, rounded to 64 KiB. The map
   // mock asserts that the base it is given is that aligned base, never 0 (the runtime's own pick).
   {
    const UINT64 saved_base=reserve_base;reserve_base=UINT64_C(0x200a10000);
    probe_size=4096;probe_need=4096;held_override=4096;
    engine_ddi::AdoptRequest page=open;page.allocation=++next_allocation;page.byte_size=4096;
    engine_ddi::ImportedMemory one_page{};events.clear();reserves=0;
    assert(owner.adopt(&page,&one_page)==S_OK && events=="SMZIE" && reserves==1 && reserved_span==131072);
    assert(one_page.byte_size==4096 && one_page.gpu_va==aligned_va && !(one_page.gpu_va&65535) &&
           one_page.gpu_va>=reserve_base && one_page.gpu_va+4096<=reserve_base+reserved_span);
    assert(owner.last_report().stage==ImportStage::Done && owner.last_report().address==one_page.gpu_va);
    // One free of the whole reservation, and pfnDeallocateCb via rt_owner inside destroy scope, no Evict.
    events.clear();
    {OwnerScope destroy(&owner,one_page.allocation,one_page.cookie);
     assert(owner.free(&one_page)==S_OK && events=="VUR");}
    probe_need=65536;held_override=0;reserve_base=saved_base;
   }
   msaa_alignment=0;probe_size=4096;
  }
  // A handle this driver created itself is never adopted over: that is the store corruption the refusal exists
  // for, and the only shape adopt still declines on a known handle.
  {
   engine_ddi::MemoryRequest plain=req;plain.resource=&target;plain.flags=engine_ddi::kMemoryDedicated;
   engine_ddi::ImportedMemory created{},stolen{};
   events.clear();assert(owner.allocate(&plain,&created)==S_OK && events=="AMZIE");
   engine_ddi::AdoptRequest over=adopt;over.allocation=created.allocation;events.clear();
   assert(owner.adopt(&over,&stolen)==E_INVALIDARG && !stolen.memory && events.empty());
   assert(owner.last_report().refusal &&
          !std::strcmp(owner.last_report().refusal,"the allocation is one this driver created"));
   events.clear();assert(owner.free(&created)==S_OK && events=="VUD");
  }
  // Every malformed adopt request is refused before the paging queue is touched, by one name.
  {
   auto bad=[&](const engine_ddi::AdoptRequest& request){
    engine_ddi::ImportedMemory out{};events.clear();
    assert(owner.adopt(&request,&out)==E_INVALIDARG && !out.memory && events.empty());
    const auto& report=owner.last_report();
    assert(report.stage==ImportStage::Request && report.refusal &&
           !std::strcmp(report.refusal,"malformed adopt request"));
   };
   engine_ddi::ImportedMemory out{};
   assert(owner.adopt(nullptr,&out)==E_INVALIDARG && owner.adopt(&adopt,nullptr)==E_INVALIDARG);
   auto bad_request=[&](auto change){engine_ddi::AdoptRequest r=adopt;r.allocation=next_allocation+1;change(r);bad(r);};
   bad_request([](engine_ddi::AdoptRequest& r){r.size=sizeof(r)-4;});
   // The buffer and cross-adapter heap forms name no memory types (BD-373, BD-453, BD-454): with the surface's
   // type mask, or with kMemoryCpuVisible alone / kMemoryCrossAdapter on adopt, they are malformed.
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=shareable_flags;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryShareable;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryCpuVisible;r.memory_type_bits=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryCrossAdapter;r.memory_type_bits=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=engine_ddi::kMemoryDedicated;r.memory_type_bits=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.flags=shared_flags|engine_ddi::kMemoryPrimary;});
   bad_request([](engine_ddi::AdoptRequest& r){r.allocation=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.memory_type_bits=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.byte_size=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.byte_size=65535;});     // not page rounded
   bad_request([](engine_ddi::AdoptRequest& r){r.alignment=0;});
   bad_request([](engine_ddi::AdoptRequest& r){r.alignment=96;});        // not a power of two
   // A type mask without video memory in it: the opened surface is GPU-only, as the created one is.
   engine_ddi::AdoptRequest host=adopt;host.allocation=next_allocation+1;host.memory_type_bits=1u<<1;
   events.clear();assert(owner.adopt(&host,&out)==E_INVALIDARG && events.empty());
   assert(owner.last_report().refusal && !std::strcmp(owner.last_report().refusal,"no device-local memory type"));
  }
  // A borrowed allocation is never quarantined, whatever the release policy holds: the runtime destroys it
  // with the opened resource, so holding its address back would hold an address that is no longer ours.
  {
   ImportReleasePolicy policy{};policy.quarantine_depth=3;policy.quarantine_count_cap=64;
   RuntimeHeapImports held(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,
                           policy);
   assert(held.initialize()==S_OK && policy.holds());
   engine_ddi::AdoptRequest open=adopt;open.allocation=++next_allocation;
   engine_ddi::ImportedMemory borrowed{};
   events.clear();assert(held.adopt(&open,&borrowed)==S_OK && events=="MZIE");
   events.clear();
   {OwnerScope destroy(&held,borrowed.allocation,borrowed.cookie);
    assert(held.free(&borrowed)==S_OK && events=="VUR" && !held.held_count() && !held.held_bytes());}
   assert(held.last_free_report().adopted && held.last_free_report().stage==FreeStage::Done);
   // BD-373: an opened buffer is adopted without being a surface, and is not held either.
   engine_ddi::AdoptRequest buffer=open;buffer.flags=shareable_flags;buffer.memory_type_bits=0;buffer.alignment=65536;
   buffer.allocation=++next_allocation;probe_size=65536;msaa_alignment=65536;
   events.clear();assert(held.adopt(&buffer,&borrowed)==S_OK && events=="SMZIE");
   events.clear();
   {OwnerScope destroy(&held,borrowed.allocation,borrowed.cookie);
    assert(held.free(&borrowed)==S_OK && events=="VUR" && !held.held_count() && !held.held_bytes());}
   assert(held.last_free_report().adopted && !held.last_free_report().surface);
   probe_size=4096;msaa_alignment=0;
   assert(held.close_after_engine_retirement()==S_OK && held.discard_metadata()==0);
  }
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
 }
 // Pending paging: allocate() returns the GPU VA immediately without blocking the CPU before Import.
 // On this owner (ImportReleasePolicy::off(), residency_hold=false), release_import_residency waits for
 // the largest pending fence (20 for map, 30 for make_resident) before Evict ("AMZIWE").
 pending=true;completed=10;events.clear();auto before_waits=waits;
 assert(owner.allocate(&req,&memory)==S_OK && memory.memory && events=="AMZIWE" && waits==before_waits+1 && completed==20);
 assert(owner.free(&memory)==S_OK && events=="AMZIWEVUD");
 resident_pending=true;completed=10;events.clear();
 assert(owner.allocate(&req,&memory)==S_OK && memory.memory && events=="AMZIWE" && completed==30);
 assert(owner.free(&memory)==S_OK && events=="AMZIWEVUD");
 // A wait that fails inside release_import_residency releases the Vulkan import and hands nothing to the engine.
 // The record keeps its reference and mapping until both have completed; the later cleanup releases them in order.
 completed=10;fail_wait=true;events.clear();mark_lines();
 assert(owner.allocate(&req,&memory)==E_FAIL && !memory.memory && events=="AMZIWVW");fail_wait=false;
 one_line(ImportStage::Resident);
 completed=30;events.clear();assert(owner.close_after_engine_retirement()==S_OK && events=="EUDP");
 resident_pending=false;
 // Async paging on the shipped residency_hold=true policy: allocate() performs ZERO CPU waits while
 // pending, GPU submissions order behind the paging fence once per context via synced_paging_fence and
 // re-order when queued_fence advances, Lock2 waits on CPU before Lock2Cb (and propagates failure),
 // end_residency_hold(evicted=true) waits before Evict on retry, and immediate free() waits before Evict/Unmap.
 {
  const HANDLE saved_order_context=order_context;
  native12::ImportReleasePolicy direct_hold=native12::ImportReleasePolicy::off();
  direct_hold.residency_hold=true;
  RuntimeHeapImports async_owner(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
                                 handle<VkInstance>(5),gipa,identity,direct_hold);
  assert(async_owner.initialize()==S_OK);
  // Before any mapping opens the paging queue, order_internal_submission returns S_FALSE.
  UINT64 synced=0;
  assert(async_owner.order_internal_submission(nullptr,&synced)==S_FALSE);
  pending=true;completed=10;events.clear();const auto w0=waits;
  engine_ddi::ImportedMemory am{};
  assert(async_owner.allocate(&req,&am)==S_OK && am.memory && events=="AMZI" && waits==w0 && completed==10);
  // Null context must be rejected even with a synced pointer once the paging queue is open.
  assert(async_owner.order_internal_submission(nullptr,&synced)==E_INVALIDARG);
  // Lock2 failure when wait_ready fails: no Lock2Cb, error propagated.
  fail_wait=true;
  D3DKMT_LOCK2 lk{};lk.hAllocation=am.allocation;
  assert(async_owner.dispatch(BC250_HOST_Lock2,&lk)==E_FAIL && waits==w0+1 && !lk.pData);
  fail_wait=false;
  // Lock2 waits on CPU when the mapping's paging fence has not retired yet.
  assert(async_owner.dispatch(BC250_HOST_Lock2,&lk)==S_OK && waits==w0+2 && completed==20 && lk.pData);
  D3DKMT_UNLOCK2 ulk{};ulk.hAllocation=am.allocation;
  assert(async_owner.dispatch(BC250_HOST_Unlock2,&ulk)==S_OK);
  // Second pending allocation: verify per-context synced_paging_fence deduplication and fence-advance re-wait.
  completed=10;events.clear();const auto w1=waits;
  engine_ddi::ImportedMemory am2{};
  assert(async_owner.allocate(&req,&am2)==S_OK && am2.memory && events=="AMZI" && waits==w1 && completed==10);
  const unsigned ord0=async_owner.residency_orders();
  order_context=handle<HANDLE>(0x9001);
  assert(async_owner.order_internal_submission(order_context,&synced)==S_OK &&
         synced==20 && async_owner.residency_orders()==ord0+1);
  assert(async_owner.order_internal_submission(order_context,&synced)==S_FALSE &&
         async_owner.residency_orders()==ord0+1);
  // Third pending allocation with higher make_resident fence (30 > 20) triggers a new GPU order wait.
  resident_pending=true;completed=10;events.clear();
  engine_ddi::ImportedMemory am3{};
  assert(async_owner.allocate(&req,&am3)==S_OK && am3.memory && events=="AMZI" && waits==w1 && completed==10);
  assert(async_owner.order_internal_submission(order_context,&synced)==S_OK &&
         synced==30 && async_owner.residency_orders()==ord0+2);
  assert(async_owner.order_internal_submission(order_context,&synced)==S_FALSE &&
         async_owner.residency_orders()==ord0+2);
  // end_residency_hold(evicted=true) retry waits on CPU before Evict when a prior MakeResident hand-back failed.
  fail_evict=true;events.clear();
  async_owner.note_runtime_residency(&am3.allocation,1);
  assert(events=="E" && completed==10); // MakeResident hand-back stays non-blocking (no W)
  fail_evict=false;events.clear();const auto w2=waits;
  async_owner.note_runtime_eviction(&am3.allocation,1);
  assert(events=="WE" && waits==w2+1 && completed==30);
  resident_pending=false;
  // Immediate free() (quarantine off) while pending waits on CPU before Evict/Unmap.
  completed=10;events.clear();const auto w3=waits;
  assert(async_owner.free(&am2)==S_OK && events=="VWEUD" && waits==w3+1 && completed==20);
  completed=30; // am3 already retired at 30 during note_runtime_eviction above
  assert(async_owner.free(&am3)==S_OK);
  assert(async_owner.free(&am)==S_OK);
  assert(async_owner.close_after_engine_retirement()==S_OK && async_owner.discard_metadata()==0);
  order_context=saved_order_context;
 }
 // A refused reference (over budget) takes nothing: the mapping completes and is freed, no eviction.
 completed=10;resident_result=E_OUTOFMEMORY;events.clear();mark_lines();
 assert(owner.allocate(&req,&memory)==E_OUTOFMEMORY && !memory.memory && events=="AMZWUD");
 one_line(ImportStage::Resident);
 resident_result=S_OK;pending=false;completed=20;
 // BD-052: an eviction that fails holds nothing. The hand-back of the import's own residency reference is
 // where the Evict callback is made now, so the failure happens there; the reference is dropped either way
 // (deallocation drops residency in VidMm), and the later release still frees the VA and the allocation, so
 // A refused hand-back fails creation, frees the Vulkan import and destroys the
 // owned allocation. No successful heap may retain the driver's increment.
 fail_evict=true;events.clear();mark_lines();
 assert(owner.allocate(&req,&memory)==E_FAIL && !memory.memory && !memory.cookie && events=="AMZIEVEUD");
 assert(owner.last_report().stage==ImportStage::Resident &&
        !std::strcmp(owner.last_report().refusal,"residency hand-back"));
 one_line(ImportStage::Resident);
 assert(!owner.owns_allocation(next_allocation));fail_evict=false;
 events.clear();assert(owner.close_after_engine_retirement()==S_OK && events=="P");
 assert(owner.discard_metadata()==0 && owner.allocate(&req,&memory)==E_UNEXPECTED && !owner.owns_allocation(next_allocation));
 // Every accepted reference was returned except the failed eviction. makes_resident
 // also counts one refused reference. All three borrowed imports return their own
 // increments during open; their later teardown still makes no Evict callback.
 // Seven primaries: the five of the linear primary section and the two primary forms of BD-133's X8 copy surface
 // (88 and 93); the two shared forms of that surface are counted apart.
 assert(makes_resident==evictions+2);assert(surfaces==7);assert(own_shared_surfaces==2);
 // The owner's authority ends with its DDI. Records that outlive it keep the allocation and never
 // reach the runtime again, in either form. A second owner, so that the first one's closure above
 // stays what it was.
 {
  RuntimeHeapImports late(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,
                          ImportReleasePolicy::off());
  assert(late.initialize()==S_OK);
  constexpr uint32_t primary=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
  D3D12DDIARG_CREATERESOURCE_0088 target{};target.ResourceType=D3D12DDI_RT_TEXTURE2D;target.Width=256;target.Height=64;
  target.DepthOrArraySize=1;target.MipLevels=1;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.SampleDesc={1,0};
  heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
  heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
  engine_ddi::MemoryRequest s=req;s.resource=&target;s.flags=primary;s.byte_size=65536;s.alignment=128;
  s.memory_type_bits=1;s.surface_row_pitch=1024;s.surface_layout_size=65536;expected_type=0;
  surface_format=D3DDDIFMT_A8R8G8B8;
  engine_ddi::ImportedMemory first{},second{},third{};
  // 1. The release callback fails inside the resource's DDI; the later cleanup makes no callback.
  events.clear();{OwnerScope create(&late,0);assert(late.allocate(&s,&first)==S_OK);}
  {OwnerScope destroy(&late,first.allocation);fail_deallocate=true;
   assert(late.free(&first)==E_FAIL && events=="AMZIEVUR");fail_deallocate=false;}
  events.clear();assert(late.close_after_engine_retirement()==kOwnerExpired && events.empty());
  assert(late.last_free_report().owner_expired && late.owns_allocation(first.allocation));
  // 2. The work retires only after the resource's DDI has returned: the release comes from a later
  // DDI, here the destruction of another primary, and names neither owner.
  events.clear();{OwnerScope create(&late,0);assert(late.allocate(&s,&second)==S_OK);}
  {OwnerScope create(&late,0);assert(late.allocate(&s,&third)==S_OK);}
  {OwnerScope destroy(&late,second.allocation);}
  events.clear();
  {OwnerScope destroy(&late,third.allocation);
   assert(late.free(&second)==kOwnerExpired && events=="VU" && late.last_free_report().owner_expired);
   assert(late.free(&third)==S_OK && events=="VUVUR");}
  assert(late.owns_allocation(second.allocation) && !late.owns_allocation(third.allocation));
  // Outside any resource DDI the same holds.
  events.clear();{OwnerScope create(&late,0);assert(late.allocate(&s,&third)==S_OK);}
  events.clear();assert(late.free(&third)==kOwnerExpired && events=="VU");
  // 3. Construction fails and its release fails: the record stays, without an owner.
  events.clear();{OwnerScope create(&late,0);fail_import=true;fail_deallocate=true;
   assert(late.allocate(&s,&memory)==E_OUTOFMEMORY && events=="AMZIEUR");fail_import=false;fail_deallocate=false;}
  events.clear();assert(late.close_after_engine_retirement()==kOwnerExpired && events.empty());
  // 4. A resource DDI entered inside another one is refused before its engine call and leaves the
  // outer scope as it was: the outer destroy still releases its primary, the outer create still
  // gives authority to what it allocates.
  {
   engine_ddi::ImportedMemory outer{};unsigned inner_calls=0,outer_calls=0;
   events.clear();{OwnerScope create(&late,0);assert(!create.refused() && late.allocate(&s,&outer)==S_OK);}
   events.clear();
   assert(destroy_in_owner_scope(&late,outer.allocation,[&]() noexcept {
    ++outer_calls;
    assert(create_in_owner_scope(&late,[&]() noexcept {++inner_calls;return S_OK;})==E_UNEXPECTED);
    assert(destroy_in_owner_scope(&late,outer.allocation,[&]() noexcept {++inner_calls;})==E_UNEXPECTED);
    assert(late.free(&outer)==S_OK && events=="VUR");
   })==S_OK && outer_calls==1 && !inner_calls && !late.owns_allocation(outer.allocation));
   events.clear();
   assert(create_in_owner_scope(&late,[&]() noexcept {
    ++outer_calls;
    assert(destroy_in_owner_scope(&late,0,[&]() noexcept {++inner_calls;})==E_UNEXPECTED);
    assert(late.allocate(&s,&outer)==S_OK && late.free(&outer)==S_OK && events=="AMZIEVUR");
    return S_OK;
   })==S_OK && outer_calls==2 && !inner_calls);
   // Without imports there is no scope to refuse: the engine call runs.
   assert(create_in_owner_scope(nullptr,[&]() noexcept {++inner_calls;return S_FALSE;})==S_FALSE && inner_calls==1);events.clear();
  }
  // Four allocations stay owned, and the paging queue with them.
  assert(late.discard_metadata()==5 && events.empty());
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
 }
 assert(surfaces==14);                        // 12, and the two primary forms of BD-133's X8 copy surface
 {
  // present-cached: the 16-byte E26R v2 record, shared 1, CPU_READ without the PRIMARY intent bit; the
  // allocation itself is unchanged (LB7A v1, PRIMARY, no video present source). Default stays v1.
  AllocationRequest cached;
  assert(cached.prepare_surface(256,64,1024,D3DDDIFMT_A8R8G8B8,65536,handle<void*>(2),true)==S_OK);
  assert(cached.args.PrivateDriverDataSize==16);
  uint32_t e[4];std::memcpy(e,cached.args.pPrivateDriverData,sizeof(e));
  assert(e[0]==0x52363245u && e[1]==2 && e[2]==1 && e[3]==2);
  assert(cached.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY && cached.info.VidPnSourceId==D3DDDI_ID_UNINITIALIZED);
  assert(cached.info.PrivateDriverDataSize==32);
  AllocationRequest plain;
  assert(plain.prepare_surface(256,64,1024,D3DDDIFMT_A8R8G8B8,65536,handle<void*>(2))==S_OK);
  assert(plain.args.PrivateDriverDataSize==12);
  std::memcpy(e,plain.args.pPrivateDriverData,12);
  assert(e[0]==0x52363245u && e[1]==1 && e[2]==1);
  assert(plain.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY && plain.info.VidPnSourceId==D3DDDI_ID_UNINITIALIZED);
  // present-noprimary: the same LB7A v1 surface under the same record, as an ordinary allocation.
  AllocationRequest ordinary;
  assert(ordinary.prepare_surface(256,64,1024,D3DDDIFMT_A8R8G8B8,65536,handle<void*>(2),false,false)==S_OK);
  assert(ordinary.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE && ordinary.info.VidPnSourceId==0);
  assert(ordinary.info.PrivateDriverDataSize==32 && ordinary.args.PrivateDriverDataSize==12);
  std::memcpy(e,ordinary.args.pPrivateDriverData,12);
  assert(e[0]==0x52363245u && e[1]==1 && e[2]==1);
  // Both experiments: the v2 CPU_READ record on an ordinary allocation.
  AllocationRequest both;
  assert(both.prepare_surface(256,64,1024,D3DDDIFMT_A8R8G8B8,65536,handle<void*>(2),true,false)==S_OK);
  assert(both.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE && both.args.PrivateDriverDataSize==16);
  std::memcpy(e,both.args.pPrivateDriverData,sizeof(e));
  assert(e[0]==0x52363245u && e[1]==2 && e[2]==1 && e[3]==2);
  // The pitch rule takes the bytes a pixel from the format's row: 4 for the 8- and 10-bit rows, 8 for FP16.
  // The LB7A words carry the format as given; the reader opens it by the same table.
  AllocationRequest fp16;
  assert(fp16.prepare_surface(256,64,2048,D3DDDIFMT_A16B16G16R16F,131072,handle<void*>(2))==S_OK);
  uint32_t w[8];std::memcpy(w,fp16.info.pPrivateDriverData,sizeof(w));
  assert(w[0]==0x4137424Cu && w[1]==1 && w[2]==256 && w[3]==64 && w[4]==2048 && w[5]==113 && w[6]==131072 && !w[7]);
  assert(fp16.prepare_surface(256,64,1024,D3DDDIFMT_A16B16G16R16F,131072,handle<void*>(2))==E_INVALIDARG);
  assert(fp16.prepare_surface(256,64,2048,D3DDDIFMT_A16B16G16R16F,65536,handle<void*>(2))==E_INVALIDARG);
  assert(fp16.prepare_surface(256,64,1024,D3DDDIFMT_A2B10G10R10,65536,handle<void*>(2))==S_OK);
  // Rows the table does not have, or has without COMPOSED: A2R10G10B10 (35), X8R8G8B8 (scan-out only).
  assert(fp16.prepare_surface(256,64,1024,D3DDDIFMT_A2R10G10B10,65536,handle<void*>(2))==E_NOTIMPL);
  assert(fp16.prepare_surface(256,64,1024,D3DDDIFMT_X8R8G8B8,65536,handle<void*>(2))==E_NOTIMPL);
  // M15.14 scan-out: the 64-byte v3 record with PRIMARY and SCANOUT, shared still 1, and video present
  // source 0 instead of D3DDDI_ID_UNINITIALIZED. The LB7A description is the composed one, unchanged.
  // Every field of the record and the stand-down decision are allocation-request-test's; the shape on
  // the wire is here.
  AllocationRequest direct;
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
  assert(direct.args.PrivateDriverDataSize==64 && direct.args.pPrivateDriverData==&direct.resource);
  std::memcpy(e,direct.args.pPrivateDriverData,sizeof(e));
  assert(e[0]==0x52363245u && e[1]==3 && e[2]==1 && e[3]==5);
  assert(direct.info.Flags==D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY && direct.info.VidPnSourceId==0);
  assert(direct.info.PrivateDriverDataSize==32);
  {uint32_t d[8];std::memcpy(d,direct.info.pPrivateDriverData,sizeof(d));
   assert(d[0]==0x4137424Cu && d[1]==1 && d[2]==1920 && d[3]==1200 && d[4]==7680 && d[5]==21 && d[6]==7680u*1200u && !d[7]);}
  // Explicit secondary source id passes through; omitting vidpnSourceId on scanout=true fails closed.
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,true,true,false,
                                false,1u)==S_OK && direct.info.VidPnSourceId==1u);
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,true,true)==E_INVALIDARG);
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,true,false,false,
                                false,0u)==E_INVALIDARG);
  // X8 is the other scan-out row of the table and has no DXGI name, so no v3 record can describe it and
  // the compositor could never open it: refused, although the plane itself could read it.
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_X8R8G8B8,7680*1200,handle<void*>(2),false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_NOTIMPL);
  // The composed-only FP16 row cannot be scanned out, which keeps an FP16 primary on the composition
  // path whatever the instance selects. RGB10A2 and RGBA8 are SCANOUT_PRIMARY rows from 0.7.216.20: the
  // wire shape is the same v3 record with their own DXGI format and the LB7A blob with their own
  // D3DDDIFORMAT (scanout_decide asks the caps first; allocation-request-test drives that).
  assert(direct.prepare_surface(1920,1200,15360,D3DDDIFMT_A16B16G16R16F,15360*1200,handle<void*>(2),false,true,true,
                                false,false,BC250_SCANOUT_VIDPN_SOURCE)==E_NOTIMPL);
  for(const auto pair:{std::pair<D3DDDIFORMAT,uint32_t>{D3DDDIFMT_A2B10G10R10,24u},
                       std::pair<D3DDDIFORMAT,uint32_t>{D3DDDIFMT_A8B8G8R8,28u}}){
   assert(direct.prepare_surface(1920,1200,7680,pair.first,7680*1200,handle<void*>(2),false,true,true,false,false,
                                 BC250_SCANOUT_VIDPN_SOURCE)==S_OK);
   uint32_t r[16];std::memcpy(r,direct.args.pPrivateDriverData,sizeof(r));
   assert(direct.args.PrivateDriverDataSize==64 && r[1]==3 && r[3]==5 && r[8]==pair.second);
   uint32_t d[8];std::memcpy(d,direct.info.pPrivateDriverData,sizeof(d));
   assert(d[4]==7680 && d[5]==uint32_t(pair.first) && direct.info.VidPnSourceId==0);
  }
  // Scan-out contradicts both of the other two intents and is refused rather than silently reduced.
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),true,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,false,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
  // The geometry rules are the same ones: a pitch that does not hold the row, and a size that does not
  // hold the rows, are refused before any record is built.
  assert(direct.prepare_surface(1920,1200,7676,D3DDDIFMT_A8R8G8B8,7680*1200,handle<void*>(2),false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
  assert(direct.prepare_surface(1920,1200,7680,D3DDDIFMT_A8R8G8B8,4096,handle<void*>(2),false,true,true,false,false,
                                BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
  // The pitch pin: a wider pitch is a valid composed primary and not a scan-out one.
  assert(direct.prepare_surface(1920,1200,7936,D3DDDIFMT_A8R8G8B8,7936ull*1200u,handle<void*>(2),false,true,true,false,
                                false,BC250_SCANOUT_VIDPN_SOURCE)==E_INVALIDARG);
  assert(direct.prepare_surface(1920,1200,7936,D3DDDIFMT_A8R8G8B8,7936ull*1200u,handle<void*>(2))==S_OK);
  // M15.14 increment 3: the trailer is read for every primary, so the geometry clause follows the source
  // mode of the moment of the create. A device with no adapter - every other owner of this suite - has no
  // trailer, so no other allocation here asks for scan-out whatever the machine's registry says.
  {
   RuntimeHeapImports closed(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
       handle<VkInstance>(5),gipa,identity,ImportReleasePolicy::off());
   assert(!device.adapter && !closed.scanout_caps_now().flags && !closed.scanout_caps_now().post_width);
   Adapter probe{};probe.runtime.handle=handle<HANDLE>(0x4321);probe.callbacks.pfnQueryAdapterInfoCb=trailer_query;
   // The copy taken at the adapter's open says 1920x1200; the allocation path must not read it.
   probe.contract.scanout={BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,sizeof(bc250_scanout_caps),
       BC250_SCANOUT_CAPS_DIRECT_FLIP,1920,1200};
   Device published{};published.runtime=device.runtime;published.callbacks=device.callbacks;
   published.kernel_callbacks=device.kernel_callbacks;published.adapter=&probe;
   RuntimeHeapImports carried(published,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),
       handle<VkInstance>(5),gipa,identity,ImportReleasePolicy::off());
   assert(carried.force_cpu()==native12::scanout_force_cpu_state().value);
   trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP;trailer_width=1280;trailer_height=720;trailer_queries=0;
   assert(carried.scanout_caps_now().post_width==1280 && carried.scanout_caps_now().post_height==720);
   trailer_width=1920;trailer_height=1080;
   assert(carried.scanout_caps_now().post_width==1920 && carried.scanout_caps_now().post_height==1080);
   assert(carried.scanout_caps_now().flags==BC250_SCANOUT_CAPS_DIRECT_FLIP && trailer_queries==5);
   // A failed query is no trailer, never the copy from the open.
   trailer_fail=true;assert(!carried.scanout_caps_now().flags && !carried.scanout_caps_now().post_width);
   trailer_fail=false;
   // Through allocate(): a 256x64 chain on a committed 256x64 mode, with the compositor on the GPU route, is a
   // scan-out primary (unless the machine that runs the test has DwmForceCpu set, or a D3D12 experiment list
   // that turns scan-out off; then the shell's own answer must be the composed primary, and that is what is
   // asserted). The compositor's record comes from the double: the session's own record, which only dwm.exe
   // writes, is the production reader, and this machine's compositor runs no router.
   {bc250_desktop_route r{};const unsigned status=carried.desktop_route_now(&r);
    assert(status<=BC250_DESKTOP_ROUTE_READ_SHAPE && (status==BC250_DESKTOP_ROUTE_READ_OK || (!r.magic && !r.route)));}
   carried.read_desktop_route_with(&desktop_double);
   assert(carried.initialize()==S_OK);
   constexpr uint32_t primary=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
   D3D12DDIARG_CREATERESOURCE_0088 target{};target.ResourceType=D3D12DDI_RT_TEXTURE2D;target.Width=256;target.Height=64;
   target.DepthOrArraySize=1;target.MipLevels=1;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.SampleDesc={1,0};
   heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
   heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
   engine_ddi::MemoryRequest s=req;s.resource=&target;s.flags=primary;s.byte_size=65536;s.alignment=128;
   s.memory_type_bits=1;s.surface_row_pitch=1024;s.surface_layout_size=65536;expected_type=0;
   surface_width=256;surface_format=D3DDDIFMT_A8R8G8B8;
   const bool env_on=scanout_switch(ddi_experiment_name())!=ScanoutSwitch::Off &&
       !ddi_experiment("present-cached") && !ddi_experiment("present-noprimary");
   const bool shell_on=env_on && !carried.force_cpu();
   auto create=[&](bool scanout){
    const unsigned before_scanout=scanout_surfaces,before_composed=surfaces,before_queries=trailer_queries;
    const unsigned before_reads=desktop_reads;
    engine_ddi::ImportedMemory surface{};events.clear();
    {OwnerScope scope(&carried,0);assert(carried.allocate(&s,&surface)==S_OK && events=="AMZIE");}
    {OwnerScope scope(&carried,surface.allocation);assert(carried.free(&surface)==S_OK && events=="AMZIEVUR");}
    assert(scanout_surfaces==before_scanout+(scanout?1u:0u) && surfaces==before_composed+(scanout?0u:1u));
    // One query and one read of the compositor's record per primary, and none at all when the off switch
    // is listed.
    const unsigned per=scanout_switch(ddi_experiment_name())==ScanoutSwitch::Off?0u:1u;
    assert(trailer_queries==before_queries+per && desktop_reads==before_reads+per);
   };
   const unsigned composed_before=surfaces;
   trailer_width=256;trailer_height=64;create(shell_on);
   // The game changes the mode: the same chain is now the wrong geometry, and the next primary is composed.
   trailer_width=1920;trailer_height=1080;create(false);
   // The mode comes back: scan-out again, without a new device.
   trailer_width=256;trailer_height=64;create(shell_on);
   // The kernel driver's switch closes (DIRECT_FLIP clear), and a failed query: composed both times.
   trailer_flags=0;create(false);trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
   trailer_fail=true;create(false);trailer_fail=false;
   // The compositor falls back to the CPU UMD (the router's fallback=1), and then has no record at all (a
   // restart in progress, an older router): composed both times on the mode and the trailer that admit the
   // chain. The GPU route comes back: scan-out again, without a new device.
   trailer_width=256;trailer_height=64;
   desktop_route=BC250_DESKTOP_ROUTE_FALLBACK;create(false);
   desktop_route=BC250_DESKTOP_ROUTE_GPU;desktop_status=BC250_DESKTOP_ROUTE_READ_ABSENT;create(false);
   // BD-223: AppContainer unreadable section + access-denied DwmForceCpu with BC250_SCANOUT_CAPS_DESKTOP_GPU.
   {
    const unsigned long saved_force=carried.force_cpu();
    const bool saved_denied=carried.force_cpu_denied();
    trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_DESKTOP_GPU;
    desktop_status=BC250_DESKTOP_ROUTE_READ_ABSENT;
    carried.set_force_cpu_for_test(1,true);
    create(env_on);
    desktop_status=BC250_DESKTOP_ROUTE_READ_DENIED;
    create(env_on);
    // Explicitly readable DwmForceCpu != 0 or readable CPU desktop route still stands down.
    carried.set_force_cpu_for_test(1,false);
    create(false);
    carried.set_force_cpu_for_test(1,true);
    desktop_status=BC250_DESKTOP_ROUTE_READ_OK;desktop_route=BC250_DESKTOP_ROUTE_FALLBACK;
    create(false);
    // Older KMD without DESKTOP_GPU still stands down on access-denied DwmForceCpu.
    trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP;
    desktop_route=BC250_DESKTOP_ROUTE_GPU;
    create(false);
    carried.set_force_cpu_for_test(saved_force,saved_denied);
   }
   desktop_status=BC250_DESKTOP_ROUTE_READ_OK;create(shell_on);
   // C71 (session 480): the game makes its chain before the mode commit, so the trailer still says the old mode.
   // Through the shell's reader a device whose adapter has no LUID asks no list and reads Failed. Through the
   // double: the kernel driver offers the chain's geometry, so it is a scan-out primary after one list read; it
   // offers another one, so the chain is composed. A chain that is the committed mode reads no list, and nor
   // does a chain that an earlier clause stands down: an offered geometry turns the geometry clause only.
   assert(carried.mode_list_now(BC250_SCANOUT_VIDPN_SOURCE,256,64)==ScanoutModeList::Failed);
   carried.read_mode_list_with(&mode_double);probe.contract.luid=0x1234;
   const unsigned list_reads=shell_on?1u:0u;
   trailer_width=1920;trailer_height=1080;offered_width=256;offered_height=64;
   mode_source=D3DDDI_ID_UNINITIALIZED;
   unsigned reads=mode_reads;create(shell_on);assert(mode_reads==reads+list_reads);
   assert(!shell_on || (mode_luid==0x1234 && mode_source==BC250_SCANOUT_VIDPN_SOURCE));
   assert(carried.mode_list_now(1u,256,64)==ScanoutModeList::Offered && mode_source==1u);
   mode_reads=reads+list_reads;
   offered_width=1280;offered_height=720;reads=mode_reads;create(false);assert(mode_reads==reads+list_reads);
   trailer_width=256;trailer_height=64;reads=mode_reads;create(shell_on);assert(mode_reads==reads);
   trailer_width=1920;trailer_height=1080;offered_width=256;offered_height=64;
   desktop_route=BC250_DESKTOP_ROUTE_FALLBACK;reads=mode_reads;create(false);assert(mode_reads==reads);
   desktop_route=BC250_DESKTOP_ROUTE_GPU;trailer_width=256;trailer_height=64;
   // A format with no scan-out row on a matching mode stays composed: FP16 is eight bytes a pixel, so 128
   // pixels fill the same 1024-byte pitch.
   target.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;target.Width=128;surface_width=128;
   surface_format=D3DDDIFMT_A16B16G16R16F;trailer_width=128;create(false);
   // An offered geometry does not admit a format with no scan-out row either: one list read, then the format.
   trailer_width=1920;trailer_height=1080;offered_width=128;offered_height=64;
   reads=mode_reads;create(false);assert(mode_reads==reads+list_reads);
   target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.Width=256;surface_width=256;surface_format=D3DDDIFMT_A8R8G8B8;
   // Multi-source adapter (BC250_SCANOUT_CAPS_MULTI_SOURCE): D3D12 create-resource has no VidPnSourceId,
   // so both identical-mode and different-mode creates stand down to composed primaries (D3DDDI_ID_UNINITIALIZED)
   // without calling mode_list_now with a guessed source 0.
   trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,2u,0u);
   trailer_width=256;trailer_height=64;offered_width=256;offered_height=64;
   reads=mode_reads;create(false);assert(mode_reads==reads);
   trailer_width=1920;trailer_height=1080;offered_width=256;offered_height=64;
   reads=mode_reads;create(false);assert(mode_reads==reads);
   // Zero active sources (active_sources == 0) also stands down cleanly.
   trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,0u,0u);
   trailer_width=256;trailer_height=64;
   reads=mode_reads;create(false);assert(mode_reads==reads);
   // SourceCount = 4, active_sources = 1, single_active_source = 1 (external monitor alone on source 1):
   // both matching mode and offered mode (mode_list_now queried on source 1!) admit scan-out on source 1.
   trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP|bc250_scanout_pack_source_topology(4u,1u,1u);
   expected_scanout_source=1u;
   trailer_width=256;trailer_height=64;
   reads=mode_reads;create(shell_on);assert(mode_reads==reads);
   trailer_width=1920;trailer_height=1080;offered_width=256;offered_height=64;
   mode_source=D3DDDI_ID_UNINITIALIZED;
   reads=mode_reads;create(shell_on);assert(mode_reads==reads+list_reads);
   assert(!shell_on || mode_source==1u);
   expected_scanout_source=BC250_SCANOUT_VIDPN_SOURCE;
   trailer_flags=BC250_SCANOUT_CAPS_DIRECT_FLIP;trailer_width=256;trailer_height=64;
   assert(carried.close_after_engine_retirement()==S_OK && carried.discard_metadata()==0);
   heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
   scanout_block_composed=surfaces-composed_before;
   const unsigned appcontainer_scanout=env_on?2u:0u;
   assert(scanout_block_composed==(shell_on?12u:19u)+(5u-appcontainer_scanout) &&
          scanout_surfaces==(shell_on?7u:0u)+appcontainer_scanout);
   std::printf("scan-out primaries %u (shell %s), trailer queries %u, desktop-route reads %u, mode-list reads %u\n",
               scanout_surfaces,shell_on?"on":"off",trailer_queries,desktop_reads,mode_reads);
  }
 }
 // The release gate (M15.8, fixes F2 and F3 of the trial 245 report). One owner per policy, because a
 // policy is fixed for the owner's life. The event letters are the callbacks: A allocate, M map, Z the
 // residency reference, I the Vulkan import, V the Vulkan free, E evict, U free the VA, D deallocate.
 // BD-052: E follows I when the import hands its residency reference back, which is as soon as the device's
 // progress at the import admits it; a policy with the progress gate on and the progress unretired keeps the
 // reference until the release, and then E is the unmap's, before U.
 // A quarantined release stops after V and the rest follows when the policy admits it.
 {
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;expected_type=0;
  engine_ddi::ImportedMemory a{},b{},c{};
  // 1. The depth alone: the release of an import leaves after two further releases have reached the shell.
  {
   ImportReleasePolicy policy{};policy.quarantine_depth=2;policy.quarantine_count_cap=4;
   RuntimeHeapImports gate(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   assert(gate.initialize()==S_OK);
   events.clear();
   assert(gate.allocate(&req,&a)==S_OK && gate.allocate(&req,&b)==S_OK && gate.allocate(&req,&c)==S_OK &&
          events=="AMZIEAMZIEAMZIE");
   events.clear();assert(gate.free(&a)==S_OK && events=="V" && gate.held_count()==1 && gate.held_bytes()==65536);
   assert(gate.last_free_report().stage==FreeStage::Quarantined && gate.last_free_report().gpu_va==a.gpu_va &&
          gate.last_free_report().byte_size==65536 && !gate.last_free_report().released);
   events.clear();assert(gate.free(&b)==S_OK && events=="V" && gate.held_count()==2);
   events.clear();assert(gate.free(&c)==S_OK && events=="VUD" && gate.held_count()==2 &&
                         gate.last_free_report().released==1);
   // The device's teardown drains the rest, and the paging queue closes after it ('P').
   events.clear();assert(gate.close_after_engine_retirement()==S_OK && events=="UDUDP" && !gate.held_count() &&
                         !gate.forced_releases());
   assert(gate.discard_metadata()==0);
  }
  // 2. The caps bound what the delay holds: over the count cap the oldest leaves whatever the depth says.
  {
   ImportReleasePolicy policy{};policy.quarantine_depth=1000;policy.quarantine_count_cap=1;
   RuntimeHeapImports caps(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   assert(caps.initialize()==S_OK);
   assert(caps.allocate(&req,&a)==S_OK && caps.allocate(&req,&b)==S_OK);
   events.clear();assert(caps.free(&a)==S_OK && events=="V" && caps.held_count()==1);
   events.clear();assert(caps.free(&b)==S_OK && events=="VUD" && caps.held_count()==1);
   events.clear();assert(caps.close_after_engine_retirement()==S_OK && events=="UDP");
   assert(caps.discard_metadata()==0);
  }
  // 3. The byte cap, smaller than one import: every release is over it and leaves at once.
  {
   ImportReleasePolicy policy{};policy.quarantine_depth=1000;policy.quarantine_byte_cap=65535;
   RuntimeHeapImports bytes(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   assert(bytes.initialize()==S_OK);
   assert(bytes.allocate(&req,&a)==S_OK);
   events.clear();assert(bytes.free(&a)==S_OK && events=="VUD" && !bytes.held_count());
   events.clear();assert(bytes.close_after_engine_retirement()==S_OK && events=="P");
   assert(bytes.discard_metadata()==0);
  }
  // 4. The age bound: an import the application never follows with another release still leaves.
  {
   ImportReleasePolicy policy{};policy.quarantine_depth=1000;policy.quarantine_age_ms=1;
   RuntimeHeapImports aged(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   assert(aged.initialize()==S_OK);
   assert(aged.allocate(&req,&a)==S_OK && aged.allocate(&req,&b)==S_OK);
   events.clear();assert(aged.free(&a)==S_OK && events=="V" && aged.held_count()==1);
   Sleep(32);                                   // GetTickCount64's step is about 16 ms
   events.clear();assert(aged.free(&b)==S_OK && events=="VUD" && aged.held_count()==1);
   assert(aged.close_after_engine_retirement()==S_OK && aged.discard_metadata()==0);
  }
  // 5. The progress gate: the device-wide progress of the release decides, and a linear primary is never
  // quarantined (only its own runtime resource may release it, inside the destroy that ends it).
  {
   ImportReleasePolicy policy{};policy.progress_gate=true;
   RuntimeHeapImports gated(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   gated.bind_progress({&gated,progress_snapshot_cb,progress_retired_cb});
   assert(gated.initialize()==S_OK);
   assert(gated.allocate(&req,&a)==S_OK);
   progress_retired_flag=false;snapshots=0;
   events.clear();assert(gated.free(&a)==S_OK && events=="V" && gated.held_count()==1 && snapshots==1);
   events.clear();gated.retire_held();assert(events.empty() && gated.held_count()==1);
   progress_retired_flag=true;
   gated.retire_held();assert(events=="UD" && !gated.held_count() && !gated.forced_releases());
   // The primary: allocated and released inside its resource's DDI, with the progress unretired.
   progress_retired_flag=false;
   constexpr uint32_t primary=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
   D3D12DDIARG_CREATERESOURCE_0088 target{};target.ResourceType=D3D12DDI_RT_TEXTURE2D;target.Width=256;target.Height=64;
   target.DepthOrArraySize=1;target.MipLevels=1;target.Format=DXGI_FORMAT_B8G8R8A8_UNORM;target.SampleDesc={1,0};
   heap.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
   engine_ddi::MemoryRequest s=req;s.resource=&target;s.flags=primary;s.byte_size=65536;s.alignment=128;
   s.memory_type_bits=1;s.surface_row_pitch=1024;s.surface_layout_size=65536;surface_format=D3DDDIFMT_A8R8G8B8;
   engine_ddi::ImportedMemory surface{};
   events.clear();{OwnerScope create(&gated,0);assert(gated.allocate(&s,&surface)==S_OK);}
   // BD-052: the Evict is inside allocate() even here, with the progress gate on and the device-wide
   // progress unretired. That gate belongs to the release quarantine and never to the residency reference:
   // before the fix of finding 1 this read "AMZIVEUR", which is a heap that left its creation DDI resident
   // under the policy the driver ships.
   {OwnerScope destroy(&gated,surface.allocation);
    assert(gated.free(&surface)==S_OK && events=="AMZIEVUR" && !gated.held_count());}
   heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
   // BD-201 R v2: an import whose progress never retires is still released at the device's teardown, and
   // counted, but THROUGH THE OS: no Evict (no 'E') and no FreeGpuVirtualAddress (no 'U'), because both take
   // effect at once, and the deallocate carries flags NONE ('O', not 'D'), which the video memory manager
   // defers behind the work queued before the request. Its mapping is an ordinary one, whose range the map
   // call allocated and the destroy frees, so nothing of it is kept: no reservation is counted.
   // BD-052: the creation has already returned the residency reference.
   events.clear();assert(gated.allocate(&req,&b)==S_OK && events=="AMZIE");
   events.clear();assert(gated.free(&b)==S_OK && events=="V" && gated.held_count()==1);
   events.clear();assert(gated.close_after_engine_retirement()==S_OK && events=="OP" &&
                         gated.forced_releases()==1 && !gated.held_count());
   assert(!gated.leaked_reservations() && !gated.leaked_reservation_bytes());
   assert(gated.discard_metadata()==0);
  }
  // 5b. BD-201 R v2, the failed release without proof. The teardown drain releases an import whose progress
  // never retired with flags NONE ('O'), and that deallocate fails once. The record goes back to records_, and
  // the teardown walk that follows releases it again. That second release has no more proof than the first,
  // so it must also be 'O'. Before Record::unproved the walk asked for the retired form 'D' (ASSUME_NOT_IN_USE
  // and SYNCHRONOUS_DESTROY) and the GPU could still read the destroyed memory: events "ODP", not "OOP".
  {
   ImportReleasePolicy policy{};policy.progress_gate=true;
   RuntimeHeapImports unproven(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,policy);
   unproven.bind_progress({&unproven,progress_snapshot_cb,progress_retired_cb});
   assert(unproven.initialize()==S_OK);
   progress_retired_flag=false;
   events.clear();assert(unproven.allocate(&req,&b)==S_OK && events=="AMZIE");
   events.clear();assert(unproven.free(&b)==S_OK && events=="V" && unproven.held_count()==1);
   fail_deallocate_count=1;events.clear();
   const HRESULT closed=unproven.close_after_engine_retirement();
   std::printf("heap-import unproven teardown: events=%s close=%08lx\n",events.c_str(),static_cast<unsigned long>(closed));
   std::fflush(stdout);                         // the line stays visible when an assertion below ends the run
   assert(!fail_deallocate_count);
   assert(events.find('D')==std::string::npos);
   assert(closed==S_OK && events=="OOP" && unproven.forced_releases()==1 && !unproven.held_count());
   assert(!unproven.leaked_reservations() && !unproven.leaked_reservation_bytes());
   assert(unproven.discard_metadata()==0);
   progress_retired_flag=true;
  }
  // 6. The driver's defaults, as the switches leave them: the gate is on and holds three releases.
  {
   const auto defaults=ImportReleasePolicy::from_switches();
   assert(defaults.progress_gate && defaults.quarantine_depth==3 && defaults.quarantine_count_cap==64 &&
          defaults.quarantine_age_ms==250 && defaults.quarantine_byte_cap==(64ull<<20) && defaults.holds());
   // tester.36: the shipped default keeps the lifetime residency hold (3DMark CPG fault on an evicted import).
   assert(defaults.residency_hold);
   assert(!ImportReleasePolicy::off().holds());
  }
  assert(surfaces==15+scanout_block_composed);  // 13, and the two primary forms of BD-133's X8 copy surface
 }
 // ---- BD-101: a heap that asks for the 4 MiB MSAA placement alignment -----------------------------------------
 // The request DXRPathTracer makes for a 4x MSAA 1536x864 R16G16B16A16_FLOAT render target: the runtime's heap
 // carries D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT, and the address the runtime picks by itself is
 // 64 KiB aligned, so the import was refused and the application read E_OUTOFMEMORY with 8 GB free.
 {
  expected_type=0;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
  // Every mock back to its plain answer, whatever the suite above left set.
  pending=false;fail_free=false;fail_import=false;unlock_on_free=false;fail_deallocate=false;
  resident_pending=false;fail_wait=false;fail_evict=false;fail_lock=false;fail_unlock=false;
  refuse_shareable_create=false;resident_result=S_OK;memory_va_bias=0;map_answer=0;completed=10;
  RuntimeHeapImports msaa(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                          identity,ImportReleasePolicy::off());
  assert(msaa.initialize()==S_OK);
  engine_ddi::MemoryRequest m=req;m.alignment=UINT64_C(4)<<20;
  msaa_alignment=m.alignment;
  engine_ddi::ImportedMemory big{};
  events.clear();reserves=0;
  assert(msaa.allocate(&m,&big)==S_OK && events=="ASMZIE" && reserves==1);
  // One reservation of held + alignment, and the import's address is the first aligned one inside it.
  assert(reserved_span==held_bytes()+m.alignment && aligned_va>reserve_base);
  assert(big.gpu_va==aligned_va && !(big.gpu_va&(m.alignment-1)) && big.byte_size==held_bytes());
  assert(msaa.last_report().stage==ImportStage::Done && !msaa.last_report().refusal);
  assert(msaa.last_report().alignment==m.alignment && msaa.last_report().address==aligned_va);
  // The release frees the whole reservation (checked in unmap_cb) and deallocates.
  events.clear();assert(msaa.free(&big)==S_OK && events=="VUD");
  // Negative control 1: the runtime refuses the reservation. The request fails with the runtime's own code,
  // no map is attempted, and the record is released.
  reserve_result=E_OUTOFMEMORY;events.clear();reserves=0;
  assert(msaa.allocate(&m,&big)==E_OUTOFMEMORY && events=="ASD" && reserves==1);
  assert(msaa.last_report().stage==ImportStage::Map && !msaa.last_report().refusal);
  reserve_result=S_OK;
  // Negative control 2: the runtime answers an address other than the base of the reservation. The mapping is
  // not the one that was asked for, the reservation goes straight back, and nothing is imported.
  map_answer=reserve_base;events.clear();reserves=0;
  assert(msaa.allocate(&m,&big)==E_UNEXPECTED && events=="ASMUD" && reserves==1);
  map_answer=0;
  assert(msaa.close_after_engine_retirement()==S_OK && msaa.discard_metadata()==0);
  // BD-201 R v2, the other half of the release through the OS: the same teardown release of an import whose
  // mapping lives inside a reservation. The reservation is this driver's own range and no allocation destroy
  // frees it, so it is KEPT and counted instead of freed without the proof ('U' never appears), while the
  // allocation itself is destroyed with flags NONE ('O').
  {
   ImportReleasePolicy gate{};gate.progress_gate=true;
   RuntimeHeapImports kept(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                           identity,gate);
   kept.bind_progress({&kept,progress_snapshot_cb,progress_retired_cb});
   assert(kept.initialize()==S_OK);
   engine_ddi::ImportedMemory inside{};
   events.clear();reserves=0;
   assert(kept.allocate(&m,&inside)==S_OK && events=="ASMZIE" && reserves==1);
   progress_retired_flag=false;
   events.clear();assert(kept.free(&inside)==S_OK && events=="V" && kept.held_count()==1);
   events.clear();assert(kept.close_after_engine_retirement()==S_OK && events=="OP" &&
                         kept.forced_releases()==1 && !kept.held_count());
   assert(kept.leaked_reservations()==1 && kept.leaked_reservation_bytes()==reserved_span);
   assert(kept.discard_metadata()==0);
   progress_retired_flag=true;
  }
  // Negative control 3, the diagnosability half of BD-101: a 64 KiB request whose address the runtime places
  // on a 4 KiB boundary. No reservation is taken for that alignment, so the check in the import names it -
  // and before this fix that site returned E_INVALIDARG with report_.refusal empty and no line at all.
  msaa_alignment=0;
  RuntimeHeapImports odd(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                         identity,ImportReleasePolicy::off());
  assert(odd.initialize()==S_OK);
  map_answer=gpu_address+4096;memory_va_bias=4096;
  engine_ddi::ImportedMemory bad{};events.clear();reserves=0;
  assert(odd.allocate(&req,&bad)==E_INVALIDARG && !reserves && events=="AMZEUD");
  assert(odd.last_report().stage==ImportStage::AddressAlignment);
  assert(odd.last_report().refusal && !std::strcmp(odd.last_report().refusal,"address alignment"));
  assert(odd.last_report().address==gpu_address+4096 && odd.last_report().alignment==65536);
  map_answer=0;memory_va_bias=0;
  assert(odd.close_after_engine_retirement()==S_OK && odd.discard_metadata()==0);
  // BD-436: if VidMm answers the measured bit-46 address (0x40020b600000) despite the requested
  // [BC250_HOSTED_VA_MIN, BC250_HOSTED_VA_MAX) bounds, PagingDomain refuses it at ImportStage::Map before
  // vkAllocateMemory is called.
  {
   RuntimeHeapImports high(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                           identity,ImportReleasePolicy::off());
   assert(high.initialize()==S_OK);
   map_answer=UINT64_C(0x40020b600000);mark_lines();events.clear();
   engine_ddi::ImportedMemory bad_va{};
   assert(high.allocate(&req,&bad_va)==E_UNEXPECTED && !bad_va.memory && events=="AM");
   assert(high.last_report().stage==ImportStage::Map && high.last_report().line_written && lines_since_mark()==1);
   map_answer=0;
   // Retained: the open paging queue and the allocation whose malformed direct mapping cannot be unmapped safely.
   assert(high.discard_metadata()==2);
  }
  // On the reservation route (alignment > 64 KiB), an out-of-window reservation (bit 46 set) is freed and
  // the allocation is deallocated cleanly with nothing retained.
  {
   RuntimeHeapImports high(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                           identity,ImportReleasePolicy::off());
   assert(high.initialize()==S_OK);
   const UINT64 saved_base=reserve_base;reserve_base=UINT64_C(0x40020b600000);
   msaa_alignment=m.alignment;mark_lines();events.clear();reserves=0;
   engine_ddi::ImportedMemory bad_va{};
   assert(high.allocate(&m,&bad_va)==E_UNEXPECTED && !bad_va.memory && reserves==1 && events=="ASUD");
   assert(high.last_report().stage==ImportStage::Map && high.last_report().line_written && lines_since_mark()==1);
   msaa_alignment=0;reserve_base=saved_base;
   assert(high.close_after_engine_retirement()==S_OK && high.discard_metadata()==0);
  }
 }
 // ---- BD-052: the residency of an imported heap belongs to the runtime ---------------------------------------
 // The import takes the paging domain's residency reference for the window the mapping is not committed in
 // (trial 153) and gives it back before the creation DDI returns. DirectX-Specs ResourceHeaps.md @ 5a4139b,
 // Residency DDIs, line 1011: with these DDI entry points the driver "must no longer create allocations
 // associated with any d3d12 driver handle creation DDIs as resident during creation".
 {
  heap.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
  heap.MemoryPool=D3D12DDI_MEMORY_POOL_L1;expected_type=0;
  pending=false;resident_pending=false;completed=20;
  // The quarantine of the policy the driver ships (progress_gate on, quarantine depth 3) with the hand-back at
  // creation, which is the import-residency-release-on arm since tester.36; the shipped hold is the BD-313 block
  // above. With a progress source bound and the device-wide progress unretired, which is the normal in-game state.
  // The first version of this fix gated the hand-back on that progress and therefore left the heap resident
  // in exactly this configuration, while its own test ran with ImportReleasePolicy::off(); the gate belongs
  // to the release quarantine, and no gate may postpone this hand-back.
  // ---- BD-313: under the shipped hold, the first runtime residency operation of a heap ends the import's hold ----
  // The policy is the real one (from_switches: residency_hold since tester.36). VidMm's count of an allocation is
  // the import's (makes - evictions of ours) plus the runtime's MakeResident minus the runtime's Evict, both of which
  // native-residency-ddi.cpp makes before its notice. HLK VerifyStandard needs 0 after the application's Evict.
  {
   const ImportReleasePolicy real=ImportReleasePolicy::from_switches();
   assert(real.residency_hold);
   RuntimeHeapImports r(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,real);
   assert(r.initialize()==S_OK);
   // (a) The repro and its fix. The creation keeps the hold (AMZI); the runtime's MakeResident ends it with one
   //     Evict of ours (E); the application's Evict leaves nothing; the release makes no second Evict.
   engine_ddi::ImportedMemory a{};
   unsigned made=makes_resident,evicted=evictions;
   events.clear();assert(r.allocate(&req,&a)==S_OK && events=="AMZI" && evictions==evicted);
   D3DKMT_HANDLE ha[]={a.allocation};
   events.clear();r.note_runtime_residency(ha,1);
   assert(events=="E" && evictions==evicted+1 && r.hold_handbacks()==1 && !r.hold_failures());
   events.clear();r.note_runtime_eviction(ha,1);
   assert(events.empty() && !r.hold_forgotten());
   // Ours: one make, one Evict. The runtime's: one MakeResident, one Evict. VidMm's count is 0.
   assert(makes_resident-made==1 && evictions-evicted==1);
   // (b) A second MakeResident and an allocation of nobody change nothing.
   events.clear();r.note_runtime_residency(ha,1);
   D3DKMT_HANDLE alien[]={a.allocation+1000};r.note_runtime_residency(alien,1);r.note_runtime_eviction(alien,1);
   assert(events.empty() && r.hold_handbacks()==1);
   // (c) The runtime evicts before any MakeResident of its own (a heap created non-resident, or a runtime that does
   //     not make a new heap resident): its Evict took the import's reference, the one there was. The mapping
   //     forgets it, and no Evict of ours follows, not even at the release.
   engine_ddi::ImportedMemory c{};
   made=makes_resident;evicted=evictions;
   events.clear();assert(r.allocate(&req,&c)==S_OK && events=="AMZI");
   D3DKMT_HANDLE hc[]={c.allocation};
   events.clear();r.note_runtime_eviction(hc,1);
   assert(events.empty() && r.hold_forgotten()==1 && evictions==evicted);
   // Ours: one make, no Evict. The runtime's: one Evict. VidMm's count is 0.
   assert(makes_resident-made==1 && evictions==evicted);
   events.clear();r.note_runtime_residency(hc,1);  // the application makes it resident again: the runtime's alone
   assert(events.empty() && r.hold_handbacks()==1);
   // (d) A refused hand-back keeps the hold and the device; the next notice gives it back. A refusal followed by the
   //     application's Evict gives it back too, so nothing of ours is left after that Evict.
   engine_ddi::ImportedMemory d{};
   evicted=evictions;
   events.clear();assert(r.allocate(&req,&d)==S_OK && events=="AMZI");
   D3DKMT_HANDLE hd[]={d.allocation};
   fail_evict=true;events.clear();r.note_runtime_residency(hd,1);
   assert(events=="E" && r.hold_failures()==1 && evictions==evicted);
   fail_evict=false;events.clear();r.note_runtime_eviction(hd,1);
   assert(events=="E" && evictions==evicted+1 && r.hold_handbacks()==2 && r.hold_forgotten()==1 && r.hold_failures()==1);
   events.clear();r.note_runtime_eviction(hd,1);
   assert(events.empty());
   // (e) Engine memory, which no runtime object names: the hold stays for its life, and the release's unmap gives it.
   engine_ddi::ImportedMemory e{};
   evicted=evictions;
   events.clear();assert(r.allocate(&req,&e)==S_OK && events=="AMZI");
   const auto handbacks=r.hold_handbacks();
   // (f) Several allocations in one notice, one of them twice and one unknown: each record once.
   engine_ddi::ImportedMemory f1{},f2{};
   assert(r.allocate(&req,&f1)==S_OK && r.allocate(&req,&f2)==S_OK);
   D3DKMT_HANDLE hf[]={f1.allocation,a.allocation+2000,f2.allocation,f1.allocation};
   const auto before_f=evictions;
   events.clear();r.note_runtime_residency(hf,4);
   assert(events=="EE" && evictions==before_f+2 && r.hold_handbacks()==handbacks+2);
   // (g) A notice after the release names no record any more.
   const auto before_g=evictions;
   assert(r.free(&a)==S_OK && r.free(&c)==S_OK && r.free(&d)==S_OK && r.free(&f1)==S_OK && r.free(&f2)==S_OK);
   assert(r.free(&e)==S_OK);
   events.clear();r.note_runtime_residency(ha,1);r.note_runtime_eviction(hc,1);
   assert(r.hold_handbacks()==handbacks+2);
   assert(r.close_after_engine_retirement()==S_OK && r.discard_metadata()==0);
   // Of the six imports only (e) still held a reference at its release: exactly one Evict from the unmaps.
   assert(evictions==before_g+1);
  }
  // ---- BD-313 edge (M3): one notice naming more than 16 allocations, one record named twice ----------------
  // The scan takes at most 16 records per round (heap-import.cpp, take[16]); the second round meets the
  // repeated handle with its residency_turn already cleared. Only hold_seen==epoch keeps it out, so the
  // hand-backs are 17, one per record, not 18.
  {
   const ImportReleasePolicy real=ImportReleasePolicy::from_switches();
   RuntimeHeapImports r(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,real);
   assert(r.initialize()==S_OK);
   engine_ddi::ImportedMemory many[17]{};
   D3DKMT_HANDLE list[18];
   for(unsigned i=0;i<17;++i){
      events.clear();assert(r.allocate(&req,&many[i])==S_OK && events=="AMZI");
      list[i]=many[i].allocation;
   }
   list[17]=many[0].allocation;   // named again: with a refused round it is still held, and only
                                  // hold_seen==epoch keeps it out of the second round of one notice
   const unsigned before_m3=evictions;
   fail_evict=true;
   events.clear();r.note_runtime_residency(list,18);
   assert(events.size()==17u && r.hold_failures()==17u && evictions==before_m3);
   fail_evict=false;
   events.clear();r.note_runtime_residency(list,18);
   assert(events.size()==17u && evictions==before_m3+17u && r.hold_handbacks()==17u);
   for(unsigned i=0;i<17;++i) assert(r.free(&many[i])==S_OK);
   assert(r.close_after_engine_retirement()==S_OK && r.discard_metadata()==0);
  }
  // ---- BD-313 edge (M4): free() of a record while its hand-back runs ---------------------------------------
  // The end_residency_hold loop borrows the record (heap-import.cpp: ++r->borrowed) so free() answers
  // E_PENDING while the release callback runs. The fake Evict callback re-enters on the same thread, after
  // the notice dropped lock_; the release is clean once the notice has ended.
  {
   const ImportReleasePolicy real=ImportReleasePolicy::from_switches();
   RuntimeHeapImports r(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,real);
   assert(r.initialize()==S_OK);
   engine_ddi::ImportedMemory x{};
   events.clear();assert(r.allocate(&req,&x)==S_OK && events=="AMZI");
   D3DKMT_HANDLE hx[]={x.allocation};
   const unsigned before_m4=evictions;
   evict_free_owner=&r;evict_free_target=&x;evict_free_done=false;
   events.clear();r.note_runtime_residency(hx,1);
   evict_free_owner=nullptr;evict_free_target=nullptr;
   assert(evict_free_done && evict_free_result==E_PENDING);
   assert(events=="E" && evictions==before_m4+1u && r.hold_handbacks()==1u);
   assert(r.free(&x)==S_OK);
   assert(r.close_after_engine_retirement()==S_OK && r.discard_metadata()==0);
  }
  // The hand-back at creation (import-residency-release-on): the notices find nothing to end.
  {
   RuntimeHeapImports o(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,identity,
                        ImportReleasePolicy::off());
   assert(o.initialize()==S_OK);
   engine_ddi::ImportedMemory m{};
   events.clear();assert(o.allocate(&req,&m)==S_OK && events=="AMZIE");
   D3DKMT_HANDLE hm[]={m.allocation};
   events.clear();o.note_runtime_residency(hm,1);o.note_runtime_eviction(hm,1);
   assert(events.empty() && !o.hold_handbacks() && !o.hold_forgotten());
   assert(o.free(&m)==S_OK && o.close_after_engine_retirement()==S_OK && o.discard_metadata()==0);
  }  ImportReleasePolicy shipped{};shipped.quarantine_depth=3;shipped.quarantine_count_cap=64;
  shipped.quarantine_age_ms=250;shipped.quarantine_byte_cap=64ull<<20;shipped.progress_gate=true;
  RuntimeHeapImports own(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                         identity,shipped);
  own.bind_progress({&own,progress_snapshot_cb,progress_retired_cb});
  progress_retired_flag=false;
  assert(own.initialize()==S_OK);
  engine_ddi::ImportedMemory h{};
  const auto made=makes_resident,evicted=evictions;
  // (a) and (b), and the negative control of this whole fix: the Evict callback is made inside allocate(),
  // so the heap is not resident when the creation DDI returns and nothing of ours is left for an application
  // Evict to find. Before the fix the import held the reference for the heap's whole life: allocate() ended
  // at 'I', evictions stayed where it was until the release, and a heap the application asked to create with
  // D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT was resident anyway. That flag never reaches the driver
  // (D3D12DDI_HEAP_FLAGS, WDK 10.0.26100 d3d12umddi.h lines 307-317, has no such bit), so leaving no
  // reference behind is the only way to honour it.
  events.clear();assert(own.allocate(&req,&h)==S_OK && events=="AMZIE");
  assert(makes_resident==made+1 && evictions==evicted+1 && own.residency_releases()==1);
  // The runtime's own MakeResident on that heap is the runtime's residency operation and the only one. The
  // driver makes no residency callback of its own for it: a second VidMm reference is one the application's
  // Evict cannot drop, which is the defect, and it would cost two kernel transitions per allocation on the
  // path a budget-managed game walks every frame. The notice is counted and nothing else.
  D3DKMT_HANDLE ours[]={h.allocation};
  own.note_runtime_residency(ours,1);
  assert(makes_resident==made+1 && evictions==evicted+1 && own.residency_releases()==1);
  assert(own.runtime_residencies()==1);
  // An allocation that is not an import of this device changes nothing either way.
  D3DKMT_HANDLE alien[]={h.allocation+1000};
  own.note_runtime_residency(alien,1);
  assert(makes_resident==made+1 && evictions==evicted+1 && own.runtime_residencies()==2);
  own.note_runtime_eviction(ours,1);
  assert(own.runtime_evictions()==1 && makes_resident==made+1 && evictions==evicted+1);
  // An empty or absent list is not counted at all.
  own.note_runtime_residency(nullptr,1);own.note_runtime_residency(ours,0);own.note_runtime_eviction(ours,0);
  assert(own.runtime_residencies()==2 && own.runtime_evictions()==1);
  // The release of the import makes no second eviction: the reference was given back inside the creation
  // DDI. The quarantine holds the entry because the progress is unretired, and the drain unmaps it with no
  // Evict of its own.
  events.clear();assert(own.free(&h)==S_OK && events=="V" && own.held_count()==1);
  progress_retired_flag=true;Sleep(270);        // past the quarantine's 250 ms age bound, so the depth
  events.clear();own.retire_held();             // of 3 does not have to be reached for this one entry
  assert(events=="UD" && evictions==evicted+1 && !own.held_count());
  progress_retired_flag=false;
  // (c) An internal submission is ordered after the paging work of this driver, on the paging queue's own
  // monitored fence, because the fence of the runtime's paging queue has no synchronization object the
  // driver may name (ResourceHeaps.md line 1017). A pending import leaves the largest value it queued;
  // while the queue is behind, one GPU wait for that value is inserted on the submitting context. It is an
  // ordering of this driver's paging work and says nothing about residency.
  pending=true;resident_pending=true;completed=10;
  engine_ddi::ImportedMemory late{};events.clear();
  assert(own.allocate(&req,&late)==S_OK && events=="AMZIWE" && completed==30);
  order_waits=0;order_value=0;
  assert(own.order_internal_submission(order_context)==S_FALSE && !order_waits);   // caught up
  completed=20;                                  // the paging queue is behind the largest queued value
  assert(own.order_internal_submission(order_context)==S_OK && order_waits==1 && order_value==30);
  assert(own.residency_orders()==1);
  order_result=E_FAIL;
  assert(own.order_internal_submission(order_context)==E_FAIL && order_waits==2 && own.residency_orders()==1);
  order_result=S_OK;
  assert(own.order_internal_submission(nullptr)==E_INVALIDARG && order_waits==2);
  completed=30;progress_retired_flag=true;events.clear();
  assert(own.free(&late)==S_OK && events=="V" && own.held_count()==1);
  // The teardown drains the quarantine: the unmap and the deallocation, and no Evict anywhere, because the
  // one residency reference of this import went back inside its creation DDI. completed stays at 30 until
  // the unmap has run, because the unmap needs the mapping's own fence to have completed.
  events.clear();const auto evicted_before_close=evictions;
  assert(own.close_after_engine_retirement()==S_OK && events=="UDP" && evictions==evicted_before_close);
  pending=false;resident_pending=false;completed=20;
  // The paging queue is gone, so no internal submission may read its fence page any more: the flag is
  // cleared before pfnDestroyPagingQueueCb runs and the shared hold of paging_life_lock_ waits for the
  // readers already inside (order_internal_submission).
  order_waits=0;
  assert(own.order_internal_submission(order_context)==S_FALSE && !order_waits);
  assert(own.discard_metadata()==0);
  // Closing must reject new readers before waiting for an in-flight GPU wait.
  // The observer uses an invalid context, so it cannot itself enter the wait callback.
  // S_FALSE proves close has cleared admission; the blocked reader must still keep
  // DestroyPagingQueue away from its mapped fence page at that point.
  {
   RuntimeHeapImports raced(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                            identity,ImportReleasePolicy::off());
   assert(raced.initialize()==S_OK);pending=true;resident_pending=true;completed=10;
   engine_ddi::ImportedMemory raced_heap{};assert(raced.allocate(&req,&raced_heap)==S_OK);
   assert(raced.free(&raced_heap)==S_OK);completed=20;events.clear();
   order_entered=CreateEventW(nullptr,TRUE,FALSE,nullptr);order_resume=CreateEventW(nullptr,TRUE,FALSE,nullptr);
   assert(order_entered && order_resume);
   HRESULT ordered=E_FAIL;
   std::thread reader([&]{ordered=raced.order_internal_submission(order_context);});
   assert(WaitForSingleObject(order_entered,5000)==WAIT_OBJECT_0);
   std::thread observer([&]{
    const auto deadline=GetTickCount64()+4000;HRESULT admission=E_INVALIDARG;
    while((admission=raced.order_internal_submission(nullptr))==E_INVALIDARG && GetTickCount64()<deadline)Sleep(0);
    assert(admission==S_FALSE && events.empty());
    SetEvent(order_resume);
   });
   assert(raced.close_after_engine_retirement()==S_OK);
   observer.join();reader.join();assert(ordered==S_OK && events=="P");
   CloseHandle(order_entered);CloseHandle(order_resume);order_entered=nullptr;order_resume=nullptr;
   assert(raced.discard_metadata()==0);pending=false;resident_pending=false;
  }
  // The ICD can lock memory inside vkAllocateMemory. If hand-back and Unlock2
  // both fail, free the Vulkan import exactly once and retain the locked record.
  {
   RuntimeHeapImports refused(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                              identity,ImportReleasePolicy::off());
   assert(refused.initialize()==S_OK);
   const auto saved_type=expected_type;const auto saved_page=heap.CPUPageProperty;
   const auto saved_pool=heap.MemoryPool;
   auto* saved_imports=imports;imports=&refused;
   expected_type=1;heap.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   heap.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
   engine_ddi::ImportedMemory failed{};
   lock_on_import=true;fail_unlock=true;fail_evict=true;events.clear();
   assert(refused.allocate(&req,&failed)==E_FAIL && !failed.memory && !failed.cookie && events=="AMZILEVNN");
   assert(refused.owns_allocation(next_allocation) && !refused.residency_releases());
   lock_on_import=false;events.clear();
   assert(refused.close_after_engine_retirement()==E_FAIL && events=="N" && refused.owns_allocation(next_allocation));
   fail_unlock=false;fail_evict=false;events.clear();
   assert(refused.close_after_engine_retirement()==S_OK && events=="NEUDP");
   assert(!refused.owns_allocation(next_allocation) && refused.discard_metadata()==0);
   expected_type=saved_type;heap.CPUPageProperty=saved_page;heap.MemoryPool=saved_pool;imports=saved_imports;
  }
  // A failed hand-back never publishes a heap. If its deallocation also fails,
  // the driver retains the owned record and retries that cleanup at close.
  {
   RuntimeHeapImports refused(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                              identity,ImportReleasePolicy::off());
   assert(refused.initialize()==S_OK);
   engine_ddi::ImportedMemory failed{};
   fail_evict=true;fail_deallocate=true;events.clear();
   assert(refused.allocate(&req,&failed)==E_FAIL && !failed.memory && !failed.cookie && events=="AMZIEVEUD");
   assert(refused.owns_allocation(next_allocation) && !refused.residency_releases());
   const auto refused_evictions=evictions;
   fail_evict=false;fail_deallocate=false;events.clear();
   assert(refused.close_after_engine_retirement()==S_OK && events=="DP" && evictions==refused_evictions);
   assert(!refused.owns_allocation(next_allocation) && refused.discard_metadata()==0);
  }
  // A failed open also publishes nothing. Its runtime-owned handle can be gone
  // before deferred cleanup, so a failed VA free must never cause a later Evict
  // or deallocation callback on that borrowed handle (BD-075).
  {
   RuntimeHeapImports refused(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                              identity,ImportReleasePolicy::off());
   assert(refused.initialize()==S_OK);
   engine_ddi::AdoptRequest open{};open.size=sizeof(open);
   open.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryLinearSurface;
   open.rt_owner={handle<void*>(2)};open.allocation=++next_allocation;
   open.byte_size=65536;open.alignment=128;open.memory_type_bits=1;
   engine_ddi::ImportedMemory failed{};
   fail_evict=true;fail_free=true;events.clear();mark_lines();
   assert(refused.adopt(&open,&failed)==E_FAIL && !failed.memory && !failed.cookie && events=="MZIEVU");
   assert(refused.last_report().stage==ImportStage::Resident && refused.last_report().line_written &&
          lines_since_mark()==1);
   assert(refused.owns_allocation(open.allocation) && !refused.residency_releases());
   const auto refused_evictions=evictions;
   fail_evict=false;fail_free=false;events.clear();
   assert(refused.close_after_engine_retirement()==S_OK && events=="UP" && evictions==refused_evictions);
   assert(!refused.owns_allocation(open.allocation) && refused.discard_metadata()==0);
  }
  // A failed open in the accept-then-fail window of make_resident. The callback has accepted, so the video memory
  // manager holds a residency reference for the opened allocation, but the wrapper refuses the answer and the open
  // fails at its Resident stage, before release_import_residency gives the reference back. The opened handle is
  // still live on this thread (the runtime has not returned it to the application yet), so the teardown of the
  // open must make the Evict. A guard that treats every Resident-stage failure as "Evict already attempted" skips
  // it, and the reference then outlives the runtime's destruction of the allocation.
  for(const ResidentAnswer answer:{ResidentAnswer::CountChanged,ResidentAnswer::PendingWithoutFence}){
   RuntimeHeapImports refused(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                              identity,ImportReleasePolicy::off());
   assert(refused.initialize()==S_OK);
   engine_ddi::AdoptRequest open{};open.size=sizeof(open);
   open.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryLinearSurface;
   open.rt_owner={handle<void*>(2)};open.allocation=++next_allocation;
   open.byte_size=65536;open.alignment=128;open.memory_type_bits=1;
   engine_ddi::ImportedMemory failed{};
   const auto calls_before=makes_resident,evicts_before=evictions;
   resident_answer=answer;events.clear();
   const HRESULT opened=refused.adopt(&open,&failed);
   resident_answer=ResidentAnswer::Normal;
   if(events!="MZEU")std::fprintf(stderr,"accept-then-fail open (%s): events %s, wanted MZEU\n",
       answer==ResidentAnswer::CountChanged?"count changed":"pending without fence",events.c_str());
   assert(opened==E_UNEXPECTED && !failed.memory && !failed.cookie);
   assert(refused.last_report().stage==ImportStage::Resident && makes_resident==calls_before+1);
   // Map, the accepted make-resident, then the teardown: the Evict of that reference and the VA free. No import.
   assert(events=="MZEU" && evictions==evicts_before+1);
   assert(!refused.owns_allocation(open.allocation) && !refused.residency_releases());
   events.clear();
   assert(refused.close_after_engine_retirement()==S_OK && evictions==evicts_before+1);
   assert(refused.discard_metadata()==0);
  }
  // The hold (the default, ImportReleasePolicy::residency_hold) with no runtime residency operation: the import
  // keeps the reference for the heap's whole life, and the Evict comes from the unmap of the release.
  {
   ImportReleasePolicy hold=ImportReleasePolicy::off();hold.residency_hold=true;
   RuntimeHeapImports kept(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                           identity,hold);
   assert(kept.initialize()==S_OK);
   engine_ddi::ImportedMemory old{};
   const auto before=evictions;
   events.clear();assert(kept.allocate(&req,&old)==S_OK && events=="AMZI" && evictions==before);
   assert(!kept.residency_releases());
   events.clear();assert(kept.free(&old)==S_OK && events=="VEUD" && evictions==before+1);
   assert(!kept.residency_releases());          // the unmap's Evict is not a hand-back
   // Adopted imports NEVER hold residency past adopt_import, even under residency_hold == true:
   // teardown skips Evict on borrowed handles, so holding residency would leak a VidMm ref past
   // D3DKMTDestroyAllocation2 (e.g. OpenExistingHeapFromAddress VirtualFree).
   {
    const auto saved_probe_size=probe_size,saved_probe_need=probe_need,saved_held=held_override;
    const auto saved_expected=expected_type;
    const auto saved_msaa=msaa_alignment;
    probe_size=4096;probe_need=4096;held_override=4096;msaa_alignment=65536;expected_type=2;
    engine_ddi::AdoptRequest open_cpu{};open_cpu.size=sizeof(open_cpu);
    open_cpu.flags=engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;
    open_cpu.rt_owner={handle<void*>(2)};open_cpu.allocation=++next_allocation;
    open_cpu.byte_size=4096;open_cpu.alignment=65536;
    engine_ddi::ImportedMemory mem_cpu{};
    const auto m0=makes_resident,e0=evictions;
    events.clear();
    assert(kept.adopt(&open_cpu,&mem_cpu)==S_OK && events=="SMZIE" &&
           makes_resident==m0+1 && evictions==e0+1 && kept.residency_releases()==1);
    // Teardown inside destroy owner scope releases mapping and calls pfnDeallocateCb with zero leaked residency refs.
    events.clear();
    {OwnerScope destroy(&kept,mem_cpu.allocation,mem_cpu.cookie);
     assert(kept.free(&mem_cpu)==S_OK && events=="VUR" && evictions==e0+1);}
    // Failed adopt after make_resident/wait_ready (e.g. vkAllocateMemory failure) must also evict
    // the live adopted handle inside adopt_import so zero residency refs leak, without calling pfnDeallocateCb.
    open_cpu.allocation=++next_allocation;
    engine_ddi::ImportedMemory failed_import{};
    fail_import=true;events.clear();
    assert(kept.adopt(&open_cpu,&failed_import)==E_OUTOFMEMORY && !failed_import.memory &&
           events=="SMZIEU" && makes_resident==m0+2 && evictions==e0+2);
    fail_import=false;
    assert(!kept.owns_allocation(open_cpu.allocation));
    // Surface adopt under residency_hold == true also releases residency before adopt returns.
    probe_size=saved_probe_size;probe_need=saved_probe_need;held_override=saved_held;
    expected_type=0;msaa_alignment=0;
    engine_ddi::AdoptRequest open_surf{};open_surf.size=sizeof(open_surf);
    open_surf.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryLinearSurface;
    open_surf.rt_owner={handle<void*>(2)};open_surf.allocation=++next_allocation;
    open_surf.byte_size=65536;open_surf.alignment=128;open_surf.memory_type_bits=1;
    engine_ddi::ImportedMemory mem_surf{};
    events.clear();
    assert(kept.adopt(&open_surf,&mem_surf)==S_OK && events=="MZIE" &&
           makes_resident==m0+3 && evictions==e0+3 && kept.residency_releases()==2);
    events.clear();
    {OwnerScope destroy(&kept,mem_surf.allocation,mem_surf.cookie);
     assert(kept.free(&mem_surf)==S_OK && events=="VUR" && evictions==e0+3);}
    expected_type=saved_expected;msaa_alignment=saved_msaa;
   }
   assert(kept.close_after_engine_retirement()==S_OK && kept.discard_metadata()==0);
  }
  // BD-454 / BD-453: adopt CPU-visible ExistingHeap / cross-adapter heap (kMemoryShareable|kMemoryCpuVisible)
  // and GPU-only cross-adapter heap (kMemoryShareable), plus cross-adapter texture-only heap and committed
  // cross-adapter ROW_MAJOR 2D texture (displayable LB7A+E26R and non-displayable BC2A).
  {
   RuntimeHeapImports xa(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                         identity,ImportReleasePolicy::off());
   assert(xa.initialize()==S_OK);
   const auto saved_probe_size=probe_size,saved_probe_need=probe_need,saved_held=held_override;
   const auto saved_expected=expected_type;
   const auto saved_msaa=msaa_alignment;
   probe_size=4096;probe_need=4096;held_override=4096;msaa_alignment=65536;
   engine_ddi::AdoptRequest open_cpu{};open_cpu.size=sizeof(open_cpu);
   open_cpu.flags=engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;
   open_cpu.rt_owner={handle<void*>(2)};open_cpu.allocation=++next_allocation;
   open_cpu.byte_size=4096;open_cpu.alignment=65536;
   engine_ddi::ImportedMemory mem_cpu{};
   expected_type=2;events.clear();
   assert(xa.adopt(&open_cpu,&mem_cpu)==S_OK && mem_cpu.memory_type_index==2 && mem_cpu.byte_size==4096 &&
          events=="SMZIE");
   // BD-576: placeable adopted CPU-visible heap admits borrow_backing and blocks free() until return_backing.
   assert(xa.borrow_backing(mem_cpu.allocation));
   assert(xa.free(&mem_cpu)==E_PENDING);
   xa.return_backing(mem_cpu.allocation);
   events.clear();
   {OwnerScope destroy(&xa,mem_cpu.allocation,mem_cpu.cookie);assert(xa.free(&mem_cpu)==S_OK && events=="VUR");}

   probe_size=65536;probe_need=65536;held_override=65536;msaa_alignment=65536;
   engine_ddi::AdoptRequest open_gpu{};open_gpu.size=sizeof(open_gpu);
   open_gpu.flags=engine_ddi::kMemoryShareable;
   open_gpu.rt_owner={handle<void*>(2)};open_gpu.allocation=++next_allocation;
   open_gpu.byte_size=65536;open_gpu.alignment=65536;
   engine_ddi::ImportedMemory mem_gpu{};
   expected_type=0;events.clear();
   assert(xa.adopt(&open_gpu,&mem_gpu)==S_OK && mem_gpu.memory_type_index==0 && mem_gpu.byte_size==65536 &&
          events=="SMZIE");
   // BD-576: placeable adopted GPU-only shared heap admits borrow_backing for UpdateTileMappings / vkQueueBindSparse.
   assert(xa.borrow_backing(mem_gpu.allocation));
   assert(xa.free(&mem_gpu)==E_PENDING);
   xa.return_backing(mem_gpu.allocation);
   events.clear();
   {OwnerScope destroy(&xa,mem_gpu.allocation,mem_gpu.cookie);assert(xa.free(&mem_gpu)==S_OK && events=="VUR");}

   // BD-576: dedicated CPU-visible cross-adapter texture (kMemoryDedicated|kMemoryShareable|kMemoryCpuVisible)
   // adopts as CPU-visible but stays non-placeable (borrow_backing refused).
   {
    engine_ddi::AdoptRequest open_ded_cpu=open_gpu;
    open_ded_cpu.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable|engine_ddi::kMemoryCpuVisible;
    open_ded_cpu.allocation=++next_allocation;
    engine_ddi::ImportedMemory mem_ded_cpu{};
    expected_type=2;events.clear();
    assert(xa.adopt(&open_ded_cpu,&mem_ded_cpu)==S_OK && mem_ded_cpu.memory_type_index==2 && events=="SMZIE");
    assert(!xa.borrow_backing(mem_ded_cpu.allocation));
    events.clear();
    {OwnerScope destroy(&xa,mem_ded_cpu.allocation,mem_ded_cpu.cookie);
     assert(xa.free(&mem_ded_cpu)==S_OK && events=="VUR");}
   }

   // BD-576: dual-open of one borrowed handle - backing_borrowed protects every record sharing the handle,
   // coalesces overlapping borrows onto one record, and scans past non-placeable or unborrowed records.
   {
    // Case 1: adopt(r1) -> adopt(r2) -> borrow(H) must protect BOTH m1 and m2 against premature free().
    const D3DKMT_HANDLE shared_h=++next_allocation;
    engine_ddi::AdoptRequest r1=open_gpu;r1.allocation=shared_h;r1.rt_owner={handle<void*>(10)};
    engine_ddi::AdoptRequest r2=open_gpu;r2.allocation=shared_h;r2.rt_owner={handle<void*>(11)};
    engine_ddi::ImportedMemory m1{},m2{};
    expected_type=0;
    assert(xa.adopt(&r1,&m1)==S_OK && xa.adopt(&r2,&m2)==S_OK);
    assert(xa.borrow_backing(shared_h));
    assert(xa.free(&m1)==E_PENDING && xa.free(&m2)==E_PENDING);
    xa.return_backing(shared_h);
    expected_rt_owner=r1.rt_owner.handle;
    {OwnerScope d1(&xa,m1.allocation,m1.cookie);assert(xa.free(&m1)==S_OK);}
    expected_rt_owner=r2.rt_owner.handle;
    {OwnerScope d2(&xa,m2.allocation,m2.cookie);assert(xa.free(&m2)==S_OK);}

    // Case 2: interleaved overlapping borrows stay coalesced on one record across return_backing().
    const D3DKMT_HANDLE overlap_h=++next_allocation;
    engine_ddi::AdoptRequest o1=open_gpu;o1.allocation=overlap_h;o1.rt_owner={handle<void*>(14)};
    engine_ddi::AdoptRequest o2=open_gpu;o2.allocation=overlap_h;o2.rt_owner={handle<void*>(15)};
    engine_ddi::ImportedMemory om1{},om2{};
    assert(xa.adopt(&o1,&om1)==S_OK && xa.borrow_backing(overlap_h));
    assert(xa.adopt(&o2,&om2)==S_OK && xa.borrow_backing(overlap_h));
    xa.return_backing(overlap_h);
    assert(xa.free(&om1)==E_PENDING && xa.free(&om2)==E_PENDING);
    xa.return_backing(overlap_h);
    expected_rt_owner=o1.rt_owner.handle;
    {OwnerScope d1(&xa,om1.allocation,om1.cookie);assert(xa.free(&om1)==S_OK);}
    expected_rt_owner=o2.rt_owner.handle;
    {OwnerScope d2(&xa,om2.allocation,om2.cookie);assert(xa.free(&om2)==S_OK);}

    // Case 3: mixed dual-open - placeable m3 older, non-placeable dedicated buffer m4 newer (at records_ head).
    const D3DKMT_HANDLE mixed_h=++next_allocation;
    engine_ddi::AdoptRequest r3=open_gpu;r3.allocation=mixed_h;r3.rt_owner={handle<void*>(12)};
    engine_ddi::AdoptRequest r4=open_gpu;
    r4.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryShareable;
    r4.allocation=mixed_h;r4.rt_owner={handle<void*>(13)};
    engine_ddi::ImportedMemory m3{},m4{};
    assert(xa.adopt(&r3,&m3)==S_OK && xa.adopt(&r4,&m4)==S_OK);
    assert(xa.borrow_backing(mixed_h));
    assert(xa.free(&m3)==E_PENDING && xa.free(&m4)==E_PENDING);
    xa.return_backing(mixed_h);
    expected_rt_owner=r3.rt_owner.handle;
    {OwnerScope d3(&xa,m3.allocation,m3.cookie);assert(xa.free(&m3)==S_OK);}
    expected_rt_owner=r4.rt_owner.handle;
    {OwnerScope d4(&xa,m4.allocation,m4.cookie);assert(xa.free(&m4)==S_OK);}
    expected_rt_owner=handle<void*>(2);
   }

   // Cross-adapter texture-only heap (COHERENT_SYSTEMWIDE + NON_RT_DS_TEXTURES, no resource).
   msaa_alignment=0;probe_size=65536;probe_need=65536;held_override=65536;
   D3D12DDIARG_CREATEHEAP_0001 xh{};
   xh.ByteSize=65536;xh.Alignment=65536;
   xh.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   xh.MemoryPool=D3D12DDI_MEMORY_POOL_L0;
   xh.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE);
   engine_ddi::MemoryRequest xr{};xr.size=sizeof(xr);xr.flags=0;xr.rt_owner={handle<void*>(2)};
   xr.heap=&xh;xr.byte_size=65536;xr.alignment=65536;
   engine_ddi::ImportedMemory xm{};
   expected_type=0;events.clear();
   assert(xa.allocate(&xr,&xm)==S_OK && events=="AMZIE");
   events.clear();assert(xa.free(&xm)==S_OK && events=="VUD");

   // Committed cross-adapter ROW_MAJOR 2D texture (displayable format -> LB7A+E26R with 64 KiB VA reservation
   // because KMD aligns LB7A to 4 KiB; non-displayable -> BC2A with native 64 KiB placement).
   D3D12DDIARG_CREATERESOURCE_0088 xres{};
   xres.ResourceType=D3D12DDI_RT_TEXTURE2D;xres.Width=64;xres.Height=64;xres.DepthOrArraySize=1;xres.MipLevels=1;
   xres.Format=DXGI_FORMAT_B8G8R8A8_UNORM;xres.SampleDesc={1,0};xres.Layout=D3D12DDI_TL_ROW_MAJOR;
   xres.Flags=D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER;
   xr.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryCrossAdapter;
   xr.resource=&xres;xr.surface_row_pitch=256;xr.surface_layout_size=65536;
   msaa_alignment=65536;
   events.clear();assert(xa.allocate(&xr,&xm)==S_OK && events=="ASMZIE");
   events.clear();assert(xa.free(&xm)==S_OK && events=="VUD");
   msaa_alignment=0;
   xres.Format=DXGI_FORMAT_R32_FLOAT;
   events.clear();assert(xa.allocate(&xr,&xm)==S_OK && events=="AMZIE");
   events.clear();assert(xa.free(&xm)==S_OK && events=="VUD");
   // Wave 4A: hash-indexed records_ (>1024 allocations -> guaranteed collisions across 1024 handle/cookie buckets)
   // and authority_active_ O(1) owner-scope fast path.
   {
    constexpr uint32_t kCount = 1100;
    std::vector<engine_ddi::ImportedMemory> bulk(kCount);
    D3D12DDIARG_CREATEHEAP_0001 bh{};
    bh.ByteSize=65536;bh.Alignment=65536;
    bh.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    bh.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
    bh.Flags=D3D12DDI_HEAP_FLAG_BUFFERS;
    engine_ddi::MemoryRequest br{};br.size=sizeof(br);br.rt_owner={handle<void*>(2)};
    br.heap=&bh;br.byte_size=65536;br.alignment=65536;
    expected_type=0;
    for(uint32_t idx=0;idx<kCount;++idx){
     events.clear();
     assert(xa.allocate(&br,&bulk[idx])==S_OK && bulk[idx].allocation!=0 && bulk[idx].cookie!=0);
     assert(xa.owns_allocation(bulk[idx].allocation));
    }
    // Borrow/return and interleaved free across colliding buckets (even indices first, then odd).
    for(uint32_t idx=0;idx<kCount;idx+=17){
     assert(xa.borrow_backing(bulk[idx].allocation));
     assert(xa.free(&bulk[idx])==E_PENDING);
     xa.return_backing(bulk[idx].allocation);
    }
    for(uint32_t idx=0;idx<kCount;idx+=2){
     assert(xa.owns_allocation(bulk[idx].allocation));
     assert(xa.free(&bulk[idx])==S_OK);
     assert(!xa.owns_allocation(bulk[idx].allocation));
    }
    for(uint32_t idx=1;idx<kCount;idx+=2){
     assert(xa.owns_allocation(bulk[idx].allocation));
     assert(xa.free(&bulk[idx])==S_OK);
     assert(!xa.owns_allocation(bulk[idx].allocation));
    }
    // Untouched owner-scope fast path (authority_active_ == 0 on plain buffer) and real surface authority
    // 0 -> 1 -> 0 transitions (non-freeing OwnerScope walk + authorized OwnerScope ReleaseForm::Owner "VUR").
    {OwnerScope empty_scope(&xa,0);}
    assert(xa.allocate(&br,&bulk[0])==S_OK);
    {OwnerScope plain_scope(&xa,bulk[0].allocation,bulk[0].cookie);}
    assert(xa.free(&bulk[0])==S_OK);
    D3D12DDIARG_CREATEHEAP_0001 ph{};
    ph.ByteSize=65536;ph.Alignment=65536;
    ph.CPUPageProperty=D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    ph.MemoryPool=D3D12DDI_MEMORY_POOL_L1;
    ph.Flags=D3D12DDI_HEAP_FLAGS(D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES|D3D12DDI_HEAP_FLAG_PRIMARY);
    D3D12DDIARG_CREATERESOURCE_0088 pres{};
    pres.ResourceType=D3D12DDI_RT_TEXTURE2D;pres.Width=256;pres.Height=64;pres.DepthOrArraySize=1;pres.MipLevels=1;
    pres.Format=DXGI_FORMAT_B8G8R8A8_UNORM;pres.SampleDesc={1,0};
    engine_ddi::MemoryRequest pr{};pr.size=sizeof(pr);pr.rt_owner={handle<void*>(2)};
    pr.heap=&ph;pr.resource=&pres;
    pr.flags=engine_ddi::kMemoryDedicated|engine_ddi::kMemoryPrimary|engine_ddi::kMemoryLinearSurface;
    pr.byte_size=65536;pr.alignment=128;pr.memory_type_bits=1;
    pr.surface_row_pitch=1024;pr.surface_layout_size=65536;
    const auto saved_surface_format=surface_format;
    surface_format=D3DDDIFMT_A8R8G8B8;
    engine_ddi::ImportedMemory surf_m{};
    events.clear();
    // Allocate inside OwnerScope(0): allocate sets authority (authority_active_ 0 -> 1), and leaving create_scope
    // without freeing exercises end_owner_scope's non-zero authority_active_ walk (1 -> 0) while preserving owner.
    {
     OwnerScope create_scope(&xa,0);
     assert(xa.allocate(&pr,&surf_m)==S_OK && events=="AMZIE");
    }
    // Authorized OwnerScope destroy exercises begin_owner_scope (0 -> 1) and ReleaseForm::Owner ("VUR") (1 -> 0).
    {
     OwnerScope surface_scope(&xa,surf_m.allocation,surf_m.cookie);
     events.clear();
     assert(xa.free(&surf_m)==S_OK && events=="VUR");
     assert(!xa.last_free_report().owner_expired && xa.last_free_report().surface);
    }
    surface_format=saved_surface_format;
   }
   probe_size=saved_probe_size;probe_need=saved_probe_need;held_override=saved_held;expected_type=saved_expected;
   msaa_alignment=saved_msaa;
   assert(xa.close_after_engine_retirement()==S_OK && xa.discard_metadata()==0);
  }
  // A device whose imports never opened a paging queue has no paging work to order against.
  RuntimeHeapImports idle(device,domain,handle<VkPhysicalDevice>(3),handle<VkDevice>(4),handle<VkInstance>(5),gipa,
                          identity,ImportReleasePolicy::off());
  assert(idle.initialize()==S_OK && idle.order_internal_submission(order_context)==S_FALSE);
  assert(idle.close_after_engine_retirement()==S_OK && idle.discard_metadata()==0);
 }
 std::printf("import calls=%u lookups=%u off=%d\n",import_calls,import_lookups,int(off));
 assert(import_calls && !import_lookups);
 std::puts("PASS heap import: DEFAULT/UPLOAD/READBACK, coherent L0 policy and rejection, exact private import, borrowed map, a CPU lock the ICD left unlocked by the release (retried at close after a failure), ordered cleanup, own residency reference and one CPU wait before the VA leaves, evicted before unmap, linear primary as an LB7A surface under E26R (8-, 10-bit and FP16 storage, pitch by the table's bytes), "
  "released by its runtime resource inside that resource's DDI only, present-cached v2 CPU_READ record, present-noprimary ordinary allocation, "
  "release gate off reproducing adapter106 and on in all five shapes (depth, count cap, byte cap, age bound, device progress whose unproved teardown release goes through the OS: no evict, no VA free, deallocate flags 0, an ordinary mapping's range left to the destroy and a reservation kept and counted; after its deallocate fails, the teardown walk releases it with flags 0 again), "
  "BD-075/BD-217 shared resources (the shareable envelope unchanged, positive LB7A selection before an ordinary allocation, "
  "private-tiled: the probe with a CPU view, a tiled texture when the runtime accepts it and kShareRequired for E_INVALIDARG alone, the shared surface's "
  "LB7A and E26R v3 records with the three view flags and every refusal by name, and an adopted allocation: no allocate "
  "callback, pfnDeallocateCb via rt_owner inside destroy_in_owner_scope (flags 3 when retired, 0 when unproved, HandleList fallback on null rt_owner), none on failed-open rollback or DestroyDevice teardown, no quarantine, no backing to lend, cookie-scoped records per handle; BD-373 the adopted buffer of the "
  "ENGINE LAYOUT form with the memory types of a probe buffer, and an allocation too small for it refused by name), "
  "BD-101 (the 4 MiB MSAA placement alignment: one reservation of held+alignment, the map at its aligned offset, "
  "the whole reservation freed with the import, a refused reservation and a wrong answer both giving it back, and "
  "an address that does not satisfy the request refused by name at ImportStage::AddressAlignment), "
  "M15.14 scan-out primary from the trailer of the moment (one query per primary, a mode change both ways, "
  "the kernel driver's switch closed, a failed query and a format without a scan-out row all composed; a chain "
  "made before the mode commit admitted only on a geometry the mode list offers), "
  "BD-052 (in the arm import-residency-release-on, with the device-wide progress unretired, the import gives its "
  "residency reference back inside the creation DDI; the runtime's MakeResident and Evict make no residency "
  "callback of ours at all and are only counted; the release makes no second eviction; an internal submission "
  "is ordered on the paging queue's own fence only while that queue is behind and never after the queue is "
  "closed; and the hold with no runtime notice lasts until the unmap), "
  "BD-313 (under the shipped hold, the first runtime MakeResident gives the import's reference back with one Evict, "
  "an Evict before any MakeResident forgets it with none, a refused hand-back is counted and retried at the next "
  "notice, each record once per notice, nothing for an alien or released handle, and engine memory keeps the hold)");
}
