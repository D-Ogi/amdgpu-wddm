// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "hosted-dispatch.h"
#include <d3dkmthk.h>
#include "../dxvk/adapter-presence.h"
#include <cassert>
#include <cstring>
#include <functional>
#include <thread>
#include <utility>
#include <cstdio>
using native12::HostedDispatch;
static HANDLE const device_handle=reinterpret_cast<HANDLE>(UINT64_C(0x1234567887654321));
static HANDLE const context_handle=reinterpret_cast<HANDLE>(UINT64_C(0x34567890abcdef12));
static UINT64 fence=10;
static char mapped[4096];
static unsigned allocations=0,deallocations=0,context_creates=0,context_destroys=0,native_queue_calls=0,submitted=0,errors=0,
    signalled=0,rewinds=0;
static unsigned frees=0,evictions=0;
static bool fail_destroy=false,fail_free=false,bad_fence=false;
static bool immediate_resident=false,fail_sync_create=false,fail_sync_destroy=false;
static unsigned sync_destroys=0;
static UINT64 sync_fence=0;
static HRESULT APIENTRY create_sync(HANDLE device,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* a){
 assert(device==device_handle);if(fail_sync_create)return E_FAIL;
 a->hSyncObject=45;a->Info.MonitoredFence.FenceValueCPUVirtualAddress=&sync_fence;return S_OK;
}
static HRESULT APIENTRY destroy_sync(HANDLE device,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT* a){
 assert(device==device_handle && a->hSyncObject==45);++sync_destroys;return fail_sync_destroy?E_FAIL:S_OK;
}
static HRESULT APIENTRY allocate(D3D12DDI_HRTDEVICE device,D3D12DDICB_ALLOCATE_0022* a){
 assert(device.handle==device_handle && !a->hResource && !a->hKMResource && a->NumAllocations==1);
 assert(a->pAllocationInfo->PrivateDriverDataSize==4 && a->pAllocationInfo->pPrivateDriverData);
 ++allocations;a->pAllocationInfo->hAllocation=77;return S_OK;
}
// BD-200: the flags of the last deallocate. A destroy with flags 0 gives NONE, one with AssumeNotInUse gives
// ASSUME_NOT_IN_USE alone (never SYNCHRONOUS_DESTROY).
static unsigned last_deallocate_flags=~0u;
static HRESULT APIENTRY deallocate(D3D12DDI_HRTDEVICE device,const D3D12DDICB_DEALLOCATE_0022* a){
 assert(device.handle==device_handle && !a->hResource && a->NumAllocations==1 && a->HandleList[0]==77);
 assert(a->Flags==D3D12DDI_DEALLOCATE_FLAGS_0022_NONE || a->Flags==D3D12DDI_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE);
 last_deallocate_flags=unsigned(a->Flags);
 ++deallocations;return fail_destroy?E_FAIL:S_OK;
}
static HRESULT APIENTRY paging_create(HANDLE device,D3DDDICB_CREATEPAGINGQUEUE* a){assert(device==device_handle);a->hPagingQueue=9;a->hSyncObject=10;a->FenceValueCPUVirtualAddress=&fence;return S_OK;}
static HRESULT APIENTRY paging_destroy(HANDLE device,const D3DDDI_DESTROYPAGINGQUEUE* a){assert(device==device_handle && a->hPagingQueue==9);return S_OK;}
static HRESULT APIENTRY map_va(HANDLE device,D3DDDI_MAPGPUVIRTUALADDRESS* a){assert(device==device_handle && a->hPagingQueue==9 && a->hAllocation==77);a->VirtualAddress=UINT64_C(0x400000000);a->PagingFenceValue=bad_fence?0:4;return E_PENDING;}
static HRESULT APIENTRY free_va(HANDLE device,const D3DDDICB_FREEGPUVIRTUALADDRESS* a){assert(device==device_handle && a->BaseAddress==UINT64_C(0x400000000) && a->Size==4096);++frees;return fail_free?E_FAIL:S_OK;}
// Counted only to show that the R1 destroy path makes neither call (BD-201): the ICD asks for an Evict.
static HRESULT APIENTRY evict(HANDLE device,D3DDDICB_EVICT* a){assert(device==device_handle && a->NumAllocations);++evictions;return S_OK;}
static HRESULT APIENTRY resident(HANDLE device,D3DDDI_MAKERESIDENT* a){assert(device==device_handle && a->hPagingQueue==9 && a->AllocationList[0]==77);a->PagingFenceValue=immediate_resident?UINT64_MAX:6;return immediate_resident?S_OK:E_PENDING;}
static HRESULT APIENTRY lock_memory(HANDLE device,D3DDDICB_LOCK2* a){assert(device==device_handle && a->hAllocation==77);a->pData=mapped;return S_OK;}
static HRESULT APIENTRY unlock_memory(HANDLE device,const D3DDDICB_UNLOCK2* a){assert(device==device_handle && a->hAllocation==77);return S_OK;}
static HRESULT APIENTRY create_context(HANDLE device,D3DDDICB_CREATECONTEXTVIRTUAL* a){assert(device==device_handle);++context_creates;a->hContext=context_handle;return S_OK;}
static std::function<void()> during_context_destroy;
static HRESULT APIENTRY destroy_context(HANDLE device,const D3DDDICB_DESTROYCONTEXT* a){
 assert(device==device_handle && a->hContext==context_handle);++context_destroys;
 if(auto other=std::exchange(during_context_destroy,nullptr)){std::thread worker(other);worker.join();}
 return fail_destroy?E_FAIL:S_OK;
}
static HRESULT APIENTRY wrong_native_queue(D3D12DDI_HRTCOMMANDQUEUE,D3DDDICB_CREATECONTEXTVIRTUAL*){++native_queue_calls;return E_FAIL;}
static unsigned cpu_signals=0;
static HRESULT APIENTRY signal_cpu(HANDLE device,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU* a){
 assert(device==device_handle && a->ObjectCount==1 && a->ObjectHandleArray[0]==71 && a->FenceValueArray[0]==9);++cpu_signals;return S_OK;
}
static HRESULT APIENTRY wait_gpu(HANDLE device,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU* a){assert(device==device_handle && a->hContext==context_handle && a->ObjectCount==1 && a->MonitoredFenceValueArray[0]==6);return S_OK;}
static HRESULT APIENTRY submit(HANDLE device,const D3DDDICB_SUBMITCOMMAND* a){assert(device==device_handle && a->BroadcastContextCount==1 && a->BroadcastContext[0]==context_handle);++submitted;return S_OK;}
static HRESULT APIENTRY signal_gpu(HANDLE device,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2* a){
    assert(device==device_handle && a->BroadcastContextCount==1 && a->BroadcastContextArray[0]==context_handle);
    assert(a->ObjectCount==1 && a->MonitoredFenceValueArray[0]==6 && !(a->Flags.Value&~4u));
    ++signalled;rewinds+=a->Flags.AllowFenceRewind;return S_OK;}
static VOID APIENTRY removed(D3D12DDI_HRTDEVICE device,HRESULT result){assert(device.handle==device_handle && result==D3DDDIERR_DEVICEREMOVED);++errors;}
// Address reuse across threads (trial 172). The runtime releases an address inside its free callback and
// may hand it out again at once to another thread, before the freeing thread takes the bridge's lock again.
// during_free runs on a thread of its own inside that window, as a second recording thread of the game does.
static constexpr UINT64 reused_va=UINT64_C(0x500000000);
static D3DKMT_HANDLE next_reused_handle=200;
static unsigned reuse_errors=0,reuse_frees=0,reuse_reserves=0,reuse_deallocations=0;
static std::function<void()> during_free,during_deallocate;
static bool fail_reuse_deallocate=false,fail_reuse_free=false;
static HRESULT APIENTRY reuse_allocate(D3D12DDI_HRTDEVICE device,D3D12DDICB_ALLOCATE_0022* a){
 assert(device.handle==device_handle && a->NumAllocations==1);a->pAllocationInfo->hAllocation=next_reused_handle++;return S_OK;
}
// BD-201: the API-allocated range of an ordinary allocation is freed by the destruction, so the runtime
// releases it somewhere inside this callback. during_deallocate runs in that window on a thread of its own.
static HRESULT APIENTRY reuse_deallocate(D3D12DDI_HRTDEVICE device,const D3D12DDICB_DEALLOCATE_0022* a){
 assert(device.handle==device_handle && !a->hResource && a->NumAllocations==1 && !a->Flags);
 ++reuse_deallocations;if(fail_reuse_deallocate)return E_FAIL;
 if(auto other=std::exchange(during_deallocate,nullptr)){std::thread worker(other);worker.join();}
 return S_OK;
}
static HRESULT APIENTRY reuse_map(HANDLE device,D3DDDI_MAPGPUVIRTUALADDRESS* a){
 assert(device==device_handle);a->VirtualAddress=a->BaseAddress?a->BaseAddress:reused_va;a->PagingFenceValue=4;return E_PENDING;
}
static HRESULT APIENTRY reuse_reserve(HANDLE device,D3DDDI_RESERVEGPUVIRTUALADDRESS* a){
 assert(device==device_handle);++reuse_reserves;a->VirtualAddress=a->BaseAddress?a->BaseAddress:reused_va;a->PagingFenceValue=0;return S_OK;
}
static HRESULT APIENTRY reuse_free(HANDLE device,const D3DDDICB_FREEGPUVIRTUALADDRESS* a){
 assert(device==device_handle && a->BaseAddress==reused_va);++reuse_frees;
 if(fail_reuse_free)return E_FAIL;
 // From here on the address is free: the other thread's call receives it before this callback returns.
 if(auto other=std::exchange(during_free,nullptr)){std::thread worker(other);worker.join();}
 return S_OK;
}
// BD-455: AllocationCaptureScope captures real WDDM internal allocations created and mapped on the
// calling thread for a specific HostedDispatch, drops allocations destroyed during VRAM->GTT retry,
// clears VA on FreeGpuVirtualAddress, isolates concurrent threads and mismatched targets, clamps at
// capacity without overrun, and saves/restores across nested scopes.
static std::atomic<D3DKMT_HANDLE> cap_next_handle{500};
static std::atomic<UINT64> cap_next_va{UINT64_C(0x600000000)};
static bool cap_fail_alloc=false,cap_fail_dealloc=false,cap_fail_reserve=false,cap_fail_free=false;
static void test_allocation_capture(bc250::umd::RuntimeDomain& domain){
 struct FakeRuntime {
  static HRESULT APIENTRY alloc(D3D12DDI_HRTDEVICE device,D3D12DDICB_ALLOCATE_0022* a){
   assert(device.handle==device_handle && a->NumAllocations==1);
   if(cap_fail_alloc)return E_OUTOFMEMORY;
   a->pAllocationInfo->hAllocation=cap_next_handle.fetch_add(1);
   return S_OK;
  }
  static HRESULT APIENTRY dealloc(D3D12DDI_HRTDEVICE device,const D3D12DDICB_DEALLOCATE_0022* a){
   assert(device.handle==device_handle && a->NumAllocations==1 && a->HandleList && a->HandleList[0]);
   return cap_fail_dealloc?E_FAIL:S_OK;
  }
  static HRESULT APIENTRY reserve(HANDLE device,D3DDDI_RESERVEGPUVIRTUALADDRESS* a){
   assert(device==device_handle && a->Size);
   if(cap_fail_reserve)return E_OUTOFMEMORY;
   a->VirtualAddress=a->BaseAddress?a->BaseAddress:cap_next_va.fetch_add(UINT64_C(0x100000));
   a->PagingFenceValue=0;
   return S_OK;
  }
  static HRESULT APIENTRY map(HANDLE device,D3DDDI_MAPGPUVIRTUALADDRESS* a){
   assert(device==device_handle && a->hPagingQueue==9 && a->hAllocation);
   a->VirtualAddress=a->BaseAddress?a->BaseAddress:cap_next_va.fetch_add(UINT64_C(0x100000));
   a->PagingFenceValue=7;
   return E_PENDING;
  }
  static HRESULT APIENTRY unmap(HANDLE device,const D3DDDICB_FREEGPUVIRTUALADDRESS* a){
   assert(device==device_handle && a->BaseAddress && a->Size);
   return cap_fail_free?E_FAIL:S_OK;
  }
 };
 D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 cap_um{};
 cap_um.pfnAllocateCb=FakeRuntime::alloc;
 cap_um.pfnDeallocateCb=FakeRuntime::dealloc;
 cap_um.pfnSetErrorCb=removed;
 D3DDDI_DEVICECALLBACKS cap_kt{};
 cap_kt.pfnCreatePagingQueueCb=paging_create;
 cap_kt.pfnDestroyPagingQueueCb=paging_destroy;
 cap_kt.pfnReserveGpuVirtualAddressCb=FakeRuntime::reserve;
 cap_kt.pfnMapGpuVirtualAddressCb=FakeRuntime::map;
 cap_kt.pfnFreeGpuVirtualAddressCb=FakeRuntime::unmap;

 HostedDispatch d1(domain,0,{device_handle},cap_um,cap_kt);
 HostedDispatch d2(domain,0,{device_handle},cap_um,cap_kt);
 bc250_host_paging pg1{},pg2{};
 assert(HostedDispatch::dispatch(&d1,BC250_HOST_CREATE_PAGING,&pg1)==0);
 assert(HostedDispatch::dispatch(&d2,BC250_HOST_CREATE_PAGING,&pg2)==0);

 auto create_and_map=[&](HostedDispatch& d,UINT64 pages,D3DKMT_HANDLE& out_h,UINT64& out_va) {
  uint32_t priv=1;
  D3DDDI_ALLOCATIONINFO2 info{};info.pPrivateDriverData=&priv;info.PrivateDriverDataSize=sizeof(priv);
  D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&info;
  assert(HostedDispatch::dispatch(&d,BC250_HOST_CreateAllocation2,&ca)==0);
  out_h=info.hAllocation;assert(out_h!=0);
  D3DDDI_MAPGPUVIRTUALADDRESS map{};map.hPagingQueue=9;map.hAllocation=out_h;map.SizeInPages=pages;
  assert(HostedDispatch::dispatch(&d,BC250_HOST_MapGpuVirtualAddress,&map)==0x103);
  out_va=map.VirtualAddress;assert(out_va!=0);
 };
 auto destroy_bo=[&](HostedDispatch& d,D3DKMT_HANDLE h) {
  D3DKMT_DESTROYALLOCATION2 da{};da.AllocationCount=1;da.phAllocationList=&h;
  assert(HostedDispatch::dispatch(&d,BC250_HOST_DestroyAllocation2,&da)==0);
 };

 // (a) Single BO create + map.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=99;
  D3DKMT_HANDLE h=0;UINT64 va=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   assert(count==0);
   create_and_map(d1,4,h,va);
   assert(cap_scope.count()==1);
  }
  assert(count==1 && buf[0].handle==h && buf[0].va==va && buf[0].bytes==4*4096ULL);
  destroy_bo(d1,h);
 }

 // (b) Multi-BO capture (2 BOs) in creation order.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h1=0,h2=0;UINT64 va1=0,va2=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d1,8,h1,va1);
   create_and_map(d1,16,h2,va2);
  }
  assert(count==2 && buf[0].handle==h1 && buf[0].va==va1 && buf[0].bytes==8*4096ULL);
  assert(buf[1].handle==h2 && buf[1].va==va2 && buf[1].bytes==16*4096ULL);
  destroy_bo(d1,h1);destroy_bo(d1,h2);
 }

 // (c) VRAM->GTT OOM retry: BO1 created + mapped + destroyed, BO2 created + mapped -> only BO2 remains.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h1=0,h2=0;UINT64 va1=0,va2=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d1,2,h1,va1);
   destroy_bo(d1,h1);
   create_and_map(d1,6,h2,va2);
  }
  assert(count==1 && buf[0].handle==h2 && buf[0].va==va2 && buf[0].bytes==6*4096ULL && buf[1].handle==0);
  destroy_bo(d1,h2);
 }

 // (d) FreeGpuVirtualAddress clears VA/bytes of a captured BO while keeping the handle until destroy.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h=0;UINT64 va=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d1,3,h,va);
   D3DKMT_FREEGPUVIRTUALADDRESS fa{};fa.BaseAddress=va;fa.Size=3*4096ULL;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&fa)==0);
  }
  assert(count==1 && buf[0].handle==h && buf[0].va==0 && buf[0].bytes==0);
  destroy_bo(d1,h);
 }

 // (e) Concurrent thread isolation: another thread's allocation on the SAME HostedDispatch is NOT captured.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h_main=0,h_other=0;UINT64 va_main=0,va_other=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   std::thread other([&] {
    bc250::umd::RuntimeDomain::Scope other_entered(domain);
    create_and_map(d1,5,h_other,va_other);
   });
   other.join();
   create_and_map(d1,7,h_main,va_main);
  }
  assert(count==1 && buf[0].handle==h_main && buf[0].va==va_main && buf[0].bytes==7*4096ULL);
  destroy_bo(d1,h_other);destroy_bo(d1,h_main);
 }

 // (f) Target mismatch isolation: allocation on d2 on the SAME thread is NOT captured by d1's scope.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h1=0,h2=0;UINT64 va1=0,va2=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d2,10,h2,va2);
   create_and_map(d1,2,h1,va1);
  }
  assert(count==1 && buf[0].handle==h1 && buf[0].va==va1 && buf[0].bytes==2*4096ULL);
  destroy_bo(d1,h1);destroy_bo(d2,h2);
 }

 // (g) Capacity clamp (>4 allocations) does not overrun sentinel past capacity.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations+1]{};
  buf[HostedDispatch::kMaxCapturedAllocations]={0xCAFEBABEu,0x1111,0x2222};
  uint32_t count=0;
  D3DKMT_HANDLE hs[5]{};UINT64 vas[5]{};
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   for(int i=0;i<5;++i)create_and_map(d1,1,hs[i],vas[i]);
  }
  assert(count==HostedDispatch::kMaxCapturedAllocations);
  for(uint32_t i=0;i<HostedDispatch::kMaxCapturedAllocations;++i)
   assert(buf[i].handle==hs[i] && buf[i].va==vas[i] && buf[i].bytes==4096ULL);
  assert(buf[HostedDispatch::kMaxCapturedAllocations].handle==0xCAFEBABEu &&
         buf[HostedDispatch::kMaxCapturedAllocations].va==0x1111 &&
         buf[HostedDispatch::kMaxCapturedAllocations].bytes==0x2222);
  for(int i=0;i<5;++i)destroy_bo(d1,hs[i]);
 }

 // (h) Nested scopes save and restore outer sink cleanly; null/zero-capacity scope is safe.
 {
  HostedDispatch::CapturedAllocation outer[HostedDispatch::kMaxCapturedAllocations]{};
  HostedDispatch::CapturedAllocation inner[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t outer_n=0,inner_n=0,null_n=77;
  D3DKMT_HANDLE h1=0,h2=0,h3=0,h4=0;UINT64 va1=0,va2=0,va3=0,va4=0;
  {
   HostedDispatch::AllocationCaptureScope s_outer(d1,outer,HostedDispatch::kMaxCapturedAllocations,&outer_n);
   create_and_map(d1,1,h1,va1);
   {
    HostedDispatch::AllocationCaptureScope s_inner(d1,inner,HostedDispatch::kMaxCapturedAllocations,&inner_n);
    create_and_map(d1,2,h2,va2);
   }
   {
    HostedDispatch::AllocationCaptureScope s_null(d1,nullptr,4,&null_n);
    create_and_map(d1,3,h4,va4);
   }
   create_and_map(d1,4,h3,va3);
  }
  assert(inner_n==1 && inner[0].handle==h2 && inner[0].bytes==2*4096ULL);
  assert(null_n==0);
  assert(outer_n==2 && outer[0].handle==h1 && outer[1].handle==h3 && outer[1].bytes==4*4096ULL);
  destroy_bo(d1,h1);destroy_bo(d1,h2);destroy_bo(d1,h3);destroy_bo(d1,h4);
 }

 // (i) Out-of-order destroy compaction: create BO1, create BO2, destroy BO1 -> BO2 shifts to slot 0 cleanly.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h1=0,h2=0;UINT64 va1=0,va2=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d1,4,h1,va1);
   create_and_map(d1,9,h2,va2);
   destroy_bo(d1,h1);
  }
  assert(count==1 && buf[0].handle==h2 && buf[0].va==va2 && buf[0].bytes==9*4096ULL);
  assert(buf[1].handle==0 && buf[1].va==0 && buf[1].bytes==0);
  destroy_bo(d1,h2);
 }

 // (j) Refused DestroyAllocation2 removes the disowned entry from capture so retry leaves only surviving BO2.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h1=0,h2=0;UINT64 va1=0,va2=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   create_and_map(d1,3,h1,va1);
   cap_fail_dealloc=true;
   D3DKMT_DESTROYALLOCATION2 da{};da.AllocationCount=1;da.phAllocationList=&h1;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_DestroyAllocation2,&da)<0);
   cap_fail_dealloc=false;
   assert(cap_scope.count()==0);
   create_and_map(d1,5,h2,va2);
  }
  assert(count==1 && buf[0].handle==h2 && buf[0].va==va2 && buf[0].bytes==5*4096ULL);
  assert(buf[1].handle==0 && buf[1].va==0 && buf[1].bytes==0);
  destroy_bo(d1,h1);destroy_bo(d1,h2);
 }

 // (k) Negative controls: failed CreateAllocation2, reservation-view MapGpuVirtualAddress, and mapping an
 //     unrelated pre-existing handle are all cleanly ignored by AllocationCaptureScope.
 {
  // Pre-existing BO0 created before the scope opens (unmapped so we can map it inside the scope).
  uint32_t priv=1;
  D3DDDI_ALLOCATIONINFO2 pre_info{};pre_info.pPrivateDriverData=&priv;pre_info.PrivateDriverDataSize=sizeof(priv);
  D3DKMT_CREATEALLOCATION pre_ca{};pre_ca.NumAllocations=1;pre_ca.pAllocationInfo2=&pre_info;
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_CreateAllocation2,&pre_ca)==0);
  const D3DKMT_HANDLE h_pre=pre_info.hAllocation;assert(h_pre!=0);

  // Reserve a 64 KiB VA range to test a reservation-view MapGpuVirtualAddress.
  D3DDDI_RESERVEGPUVIRTUALADDRESS res{};res.Size=65536;
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_ReserveGpuVirtualAddress,&res)==0 && res.VirtualAddress!=0);

  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  D3DKMT_HANDLE h_live=0;UINT64 va_live=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   // 1. Failed CreateAllocation2 records nothing.
   cap_fail_alloc=true;
   D3DDDI_ALLOCATIONINFO2 fail_info{};fail_info.pPrivateDriverData=&priv;fail_info.PrivateDriverDataSize=sizeof(priv);
   D3DKMT_CREATEALLOCATION fail_ca{};fail_ca.NumAllocations=1;fail_ca.pAllocationInfo2=&fail_info;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_CreateAllocation2,&fail_ca)<0);
   cap_fail_alloc=false;
   assert(cap_scope.count()==0);

   // 2. Ordinary mapping of unrelated pre-existing handle h_pre is ignored.
   D3DDDI_MAPGPUVIRTUALADDRESS map_pre{};map_pre.hPagingQueue=9;map_pre.hAllocation=h_pre;map_pre.SizeInPages=2;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_MapGpuVirtualAddress,&map_pre)==0x103);
   assert(cap_scope.count()==0);

   // 3. Create + map a live BO inside the scope, then also map a reservation view of it: the reservation view
   //    must not overwrite the ordinary VA/bytes or add a duplicate entry.
   create_and_map(d1,6,h_live,va_live);
   D3DDDI_MAPGPUVIRTUALADDRESS view{};view.hPagingQueue=9;view.BaseAddress=res.VirtualAddress;
   view.hAllocation=h_live;view.SizeInPages=2;view.Protection.Write=1;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_MapGpuVirtualAddress,&view)==0x103);
   assert(cap_scope.count()==1);
  }
  assert(count==1 && buf[0].handle==h_live && buf[0].va==va_live && buf[0].bytes==6*4096ULL);
  D3DKMT_FREEGPUVIRTUALADDRESS free_res{};free_res.BaseAddress=res.VirtualAddress;free_res.Size=res.Size;
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&free_res)==0);
  destroy_bo(d1,h_live);destroy_bo(d1,h_pre);
 }

 // (l) BD-455 reserved resource VA capture: ReserveGpuVirtualAddress records {handle=0, va, size},
 //     FreeGpuVirtualAddress (both S_OK and refused free) compacts it out, failed ReserveGpuVirtualAddress
 //     is ignored, and reservations do not interfere with ordinary BO entries.
 {
  HostedDispatch::CapturedAllocation buf[HostedDispatch::kMaxCapturedAllocations]{};
  uint32_t count=0;
  UINT64 r1=0,r2=0,r3=0;
  D3DKMT_HANDLE h_bo=0;UINT64 va_bo=0;
  {
   HostedDispatch::AllocationCaptureScope cap_scope(d1,buf,HostedDispatch::kMaxCapturedAllocations,&count);
   // 1. Failed ReserveGpuVirtualAddress is ignored.
   cap_fail_reserve=true;
   D3DDDI_RESERVEGPUVIRTUALADDRESS fail_r{};fail_r.Size=65536;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_ReserveGpuVirtualAddress,&fail_r)<0);
   cap_fail_reserve=false;
   assert(cap_scope.count()==0);

   // 2. Two reservations (e.g. low VA + high PRT alias) + one ordinary BO (e.g. null_prt.bo).
   D3DDDI_RESERVEGPUVIRTUALADDRESS res1{};res1.Size=65536;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_ReserveGpuVirtualAddress,&res1)==0 && res1.VirtualAddress);
   r1=res1.VirtualAddress;
   create_and_map(d1,4,h_bo,va_bo);
   D3DDDI_RESERVEGPUVIRTUALADDRESS res2{};res2.Size=131072;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_ReserveGpuVirtualAddress,&res2)==0 && res2.VirtualAddress);
   r2=res2.VirtualAddress;
   assert(cap_scope.count()==3);

   // 3. Free first reservation (S_OK): compacts out ONLY r1, keeping h_bo and r2 intact.
   D3DKMT_FREEGPUVIRTUALADDRESS fr1{};fr1.BaseAddress=r1;fr1.Size=65536;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&fr1)==0);
   assert(cap_scope.count()==2);

   // 4. Reserve r3, then refuse FreeGpuVirtualAddress(r3): disowned lost reservation is removed cleanly.
   D3DDDI_RESERVEGPUVIRTUALADDRESS res3{};res3.Size=65536;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_ReserveGpuVirtualAddress,&res3)==0 && res3.VirtualAddress);
   r3=res3.VirtualAddress;
   assert(cap_scope.count()==3);
   cap_fail_free=true;
   D3DKMT_FREEGPUVIRTUALADDRESS fr3{};fr3.BaseAddress=r3;fr3.Size=65536;
   assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&fr3)<0);
   cap_fail_free=false;
   assert(cap_scope.count()==2);
  }
  assert(count==2);
  assert(buf[0].handle==h_bo && buf[0].va==va_bo && buf[0].bytes==4*4096ULL);
  assert(buf[1].handle==0 && buf[1].va==r2 && buf[1].bytes==131072ULL);
  assert(buf[2].handle==0 && buf[2].va==0 && buf[2].bytes==0);
  D3DKMT_FREEGPUVIRTUALADDRESS fr2{};fr2.BaseAddress=r2;fr2.Size=131072;
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&fr2)==0);
  D3DKMT_FREEGPUVIRTUALADDRESS fr3_retry{};fr3_retry.BaseAddress=r3;fr3_retry.Size=65536;
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_FreeGpuVirtualAddress,&fr3_retry)==0);
  destroy_bo(d1,h_bo);
 }

 // (m) BD-455 owner-tag tracking: >4 BOs per tag (6 x 80 KiB), cross-tag isolation, partial query capacity,
 //     automatic removal on DestroyAllocation2 (both S_OK and refused destroy), and tag 0 returns 0.
 {
  D3DKMT_HANDLE t1_h[6]{};UINT64 t1_va[6]{};
  D3DKMT_HANDLE t2_h[2]{};UINT64 t2_va[2]{};
  D3DKMT_HANDLE untagged_h=0;UINT64 untagged_va=0;
  {
   HostedDispatch::AllocationTagScope s1(d1,101u);
   for(int i=0;i<6;++i)create_and_map(d1,20,t1_h[i],t1_va[i]);
   {
    HostedDispatch::AllocationTagScope s2(d1,202u);
    create_and_map(d1,16,t2_h[0],t2_va[0]);
    create_and_map(d1,16,t2_h[1],t2_va[1]);
   }
  }
  create_and_map(d1,8,untagged_h,untagged_va);

  // Full query for tag 101 sees all 6 BOs (480 KiB total), tag 202 sees 2, tag 0 sees 0.
  HostedDispatch::CapturedAllocation out[8]{};
  assert(d1.query_tagged_allocations(0u,out,8)==0);
  const uint32_t n1=d1.query_tagged_allocations(101u,out,8);
  assert(n1==6);
  UINT64 sum_bytes=0;
  for(uint32_t i=0;i<n1;++i){
   assert(out[i].handle!=0 && out[i].va!=0 && out[i].bytes==20*4096ULL);
   sum_bytes+=out[i].bytes;
  }
  assert(sum_bytes==6*20*4096ULL);
  assert(d1.query_tagged_allocations(202u,out,8)==2);

  // Partial capacity query writes at most capacity entries, leaves sentinel untouched, returns full count 6.
  HostedDispatch::CapturedAllocation part[4]{};
  part[3]={0xDEADBEEFu,0x1234,0x5678};
  assert(d1.query_tagged_allocations(101u,part,3)==6);
  assert(part[3].handle==0xDEADBEEFu && part[3].va==0x1234 && part[3].bytes==0x5678);

  // Destroying 4 of tag 101's BOs immediately removes them (no stale handles reported).
  for(int i=0;i<4;++i)destroy_bo(d1,t1_h[i]);
  const uint32_t n1_after=d1.query_tagged_allocations(101u,out,8);
  assert(n1_after==2);
  for(uint32_t i=0;i<n1_after;++i)
   assert(out[i].handle==t1_h[4] || out[i].handle==t1_h[5]);

  // Refused DestroyAllocation2 marks record lost -> immediately excluded from query_tagged_allocations.
  cap_fail_dealloc=true;
  D3DKMT_DESTROYALLOCATION2 da_ref{};da_ref.AllocationCount=1;da_ref.phAllocationList=&t1_h[4];
  assert(HostedDispatch::dispatch(&d1,BC250_HOST_DestroyAllocation2,&da_ref)<0);
  cap_fail_dealloc=false;
  const uint32_t n1_ref=d1.query_tagged_allocations(101u,out,8);
  assert(n1_ref==1 && out[0].handle==t1_h[5] && out[0].va==t1_va[5] && out[0].bytes==20*4096ULL);

  destroy_bo(d1,t1_h[4]);destroy_bo(d1,t1_h[5]);
  assert(d1.query_tagged_allocations(101u,out,8)==0);
  destroy_bo(d1,t2_h[0]);destroy_bo(d1,t2_h[1]);
  destroy_bo(d1,untagged_h);
 }

 // (n) BD-455 owner-tag thread isolation and target-dispatch isolation.
 {
  D3DKMT_HANDLE h_main=0,h_other=0,h_d2=0;
  UINT64 va_main=0,va_other=0,va_d2=0;
  std::atomic<bool> ready{false},go{false};
  std::thread worker([&]{
   bc250::umd::RuntimeDomain::Scope worker_scope(domain);
   HostedDispatch::AllocationTagScope ws(d1,404u);
   ready.store(true,std::memory_order_release);
   while(!go.load(std::memory_order_acquire))SwitchToThread();
   create_and_map(d1,10,h_other,va_other);
  });
  while(!ready.load(std::memory_order_acquire))SwitchToThread();
  {
   HostedDispatch::AllocationTagScope ms(d1,303u);
   go.store(true,std::memory_order_release);
   create_and_map(d1,12,h_main,va_main);
   // Target dispatch mismatch: d1 tag scope must not tag BOs created on d2.
   create_and_map(d2,6,h_d2,va_d2);
  }
  worker.join();
  HostedDispatch::CapturedAllocation out[4]{};
  assert(d1.query_tagged_allocations(303u,out,4)==1 && out[0].handle==h_main && out[0].bytes==12*4096ULL);
  assert(d1.query_tagged_allocations(404u,out,4)==1 && out[0].handle==h_other && out[0].bytes==10*4096ULL);
  assert(d2.query_tagged_allocations(303u,out,4)==0);
  destroy_bo(d1,h_main);destroy_bo(d1,h_other);destroy_bo(d2,h_d2);
 }

 // (o) BD-455 set_thread_allocation_tag save/restore and cross-dispatch non-clobber on clear.
 {
  assert(d1.set_thread_allocation_tag(701u)==0u);
  assert(d1.set_thread_allocation_tag(702u)==701u);
  assert(d2.set_thread_allocation_tag(0u)==0u);
  D3DKMT_HANDLE h=0;UINT64 va=0;
  create_and_map(d1,4,h,va);
  HostedDispatch::CapturedAllocation out[2]{};
  assert(d1.query_tagged_allocations(702u,out,2)==1 && out[0].handle==h);
  assert(d1.set_thread_allocation_tag(701u)==702u);
  assert(d1.set_thread_allocation_tag(0u)==701u);
  destroy_bo(d1,h);
 }

 assert(HostedDispatch::dispatch(&d1,BC250_HOST_DESTROY_PAGING,&pg1)==0);
 assert(HostedDispatch::dispatch(&d2,BC250_HOST_DESTROY_PAGING,&pg2)==0);
 assert(d1.discard_metadata()==0 && d2.discard_metadata()==0);
}
// What the shell gives the ICD for this dispatch (hosted-instance.h). The LUID in it is for the ICD alone.
static bc250_host host_of(HostedDispatch& d){
 bc250_host host{};host.sType=BC250_HOST_STYPE;host.version=BC250_HOST_VERSION;host.size=sizeof(host);
 host.adapter_luid=42;host.identity=&d;host.userdata=&d;host.dispatch=HostedDispatch::dispatch;return host;
}
static VOID APIENTRY reuse_removed(D3D12DDI_HRTDEVICE device,HRESULT result){assert(device.handle==device_handle && result==D3DDDIERR_DEVICEREMOVED);++reuse_errors;}
// BD-179: the adapter check of the host status. A scripted adapter list: the LUIDs it has, whether the enumeration
// fails, and the handles it opened and the test closed. The case of the dump: the devices of the old adapter had LUID
// 0x8582, the devices made after the restart 0x3a8fa1.
static UINT64 adapter_list[2];static unsigned adapter_count;static bool adapter_enum_fails;
static unsigned adapter_enums,adapter_opened,adapter_closed;
// The entry takes a pointer to const and writes NumAdapters all the same (d3dkmthk.h, 10.0.26100).
static NTSTATUS APIENTRY enum_adapters(const D3DKMT_ENUMADAPTERS2* in){
 auto e=const_cast<D3DKMT_ENUMADAPTERS2*>(in);++adapter_enums;
 if(adapter_enum_fails)return static_cast<NTSTATUS>(0xc0000001u);
 assert(e->pAdapters && e->NumAdapters>=adapter_count);
 for(unsigned i=0;i<adapter_count;++i){
  e->pAdapters[i]={};e->pAdapters[i].hAdapter=0x100+i;++adapter_opened;
  std::memcpy(&e->pAdapters[i].AdapterLuid,&adapter_list[i],sizeof(UINT64));
 }
 e->NumAdapters=adapter_count;return 0;
}
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER* c){
 assert(c->hAdapter>=0x100 && c->hAdapter<0x100+adapter_count);++adapter_closed;return 0;
}
static void test_adapter_presence(bc250::umd::RuntimeDomain& domain,const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& um,
                                  const D3DDDI_DEVICECALLBACKS& kt){
 static const bc250::umd::AdapterPresenceKmt kmt{enum_adapters,close_adapter};
 const UINT64 luid=0x8582,restarted=0x3a8fa1;const auto removed_status=static_cast<int32_t>(0xc00002b6u);
 auto status=[](HostedDispatch& d){return HostedDispatch::dispatch(&d,BC250_HOST_CHECK_STATUS,nullptr);};
 bc250::umd::RuntimeDomain::Scope scope(domain);
 {
  // The case of the dump: the check sees the adapter, a restart replaces it by one with a new LUID, and the next check
  // removes the device, with one error callback.
  HostedDispatch b(domain,luid,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  adapter_list[0]=luid;adapter_count=1;adapter_enum_fails=false;adapter_enums=adapter_opened=adapter_closed=0;
  const unsigned reported=errors;
  assert(status(b)==0 && adapter_enums==1 && !b.adapter_gone());
  // Within kAdapterCheckMs the list is not read again.
  adapter_list[0]=restarted;
  assert(status(b)==0 && adapter_enums==1 && !b.lost());
  // A failed enumeration is no evidence.
  b.adapter_check_due();adapter_enum_fails=true;
  assert(status(b)==0 && adapter_enums==2 && !b.adapter_gone() && !b.lost());
  b.adapter_check_due();adapter_enum_fails=false;
  assert(status(b)==removed_status && adapter_enums==3 && b.lost() && b.adapter_gone() && errors==reported+1);
  // The loss stays: the list is not read again, every status reports it, and no second callback.
  b.adapter_check_due();
  assert(status(b)==removed_status && adapter_enums==3 && errors==reported+1);
  assert(adapter_opened==adapter_closed && adapter_opened==2); // the failed enumeration opened none
  assert(b.discard_metadata()==0);
 }
 {
  // A LUID that the list never had (a wrong LUID, a list that this process cannot read) never arms the check.
  HostedDispatch b(domain,luid,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  adapter_list[0]=restarted;adapter_count=1;adapter_enums=0;
  for(int i=0;i<3;++i){b.adapter_check_due();assert(status(b)==0);}
  assert(adapter_enums==3 && !b.adapter_gone() && !b.lost());
 }
 {
  // An adapter that stays: no loss, ever; two adapters in the list, both handles closed.
  HostedDispatch b(domain,luid,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  adapter_list[0]=restarted;adapter_list[1]=luid;adapter_count=2;adapter_enums=adapter_opened=adapter_closed=0;
  for(int i=0;i<3;++i){b.adapter_check_due();assert(status(b)==0);}
  assert(adapter_enums==3 && !b.lost() && adapter_opened==adapter_closed && adapter_opened==6);
 }
 {
  // A dispatch without a LUID makes no kernel call.
  HostedDispatch b(domain,0,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  adapter_enums=0;
  assert(status(b)==0 && adapter_enums==0);
 }
 {
  // A deferred-replay worker that finds the gone adapter: lost at once, the error callback comes from the DDI thread.
  HostedDispatch b(domain,luid,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  adapter_list[0]=luid;adapter_count=1;adapter_enums=0;
  const unsigned reported=errors;
  assert(status(b)==0 && adapter_enums==1);
  adapter_list[0]=restarted;b.adapter_check_due();
  {HostedDispatch::WorkerScope worker(b);assert(status(b)==removed_status && b.lost() && b.adapter_gone() && errors==reported);}
  b.report_deferred_removal();assert(errors==reported+1);
 }
 {
  // The fast query of the ICD (BC250_HOST_STATUS_FAST) skips the fences, but not the adapter.
  HostedDispatch b(domain,luid,{device_handle},um,kt);b.set_adapter_presence_kmt(&kmt);
  const auto host=host_of(b);
  adapter_list[0]=luid;adapter_count=1;adapter_enums=0;
  const unsigned reported=errors;
  assert(bc250_host_check_status_fast(&host)==0 && adapter_enums==1);
  adapter_list[0]=restarted;b.adapter_check_due();
  assert(bc250_host_check_status_fast(&host)==removed_status && adapter_enums==2 && b.adapter_gone() && errors==reported+1);
  assert(bc250_host_check_status_fast(&host)==removed_status && adapter_enums==2 && errors==reported+1);
 }
}
int main(){
 static_assert(BC250_HOST_VERSION==5 && sizeof(bc250_host)==(sizeof(void*)==8?56:40));
 D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 um{};um.pfnAllocateCb=allocate;um.pfnDeallocateCb=deallocate;um.pfnCreateContextVirtualCb=wrong_native_queue;um.pfnSetErrorCb=removed;
 D3DDDI_DEVICECALLBACKS kt{};kt.pfnCreatePagingQueueCb=paging_create;kt.pfnDestroyPagingQueueCb=paging_destroy;kt.pfnMapGpuVirtualAddressCb=map_va;kt.pfnFreeGpuVirtualAddressCb=free_va;
 kt.pfnMakeResidentCb=resident;kt.pfnEvictCb=evict;kt.pfnLock2Cb=lock_memory;kt.pfnUnlock2Cb=unlock_memory;kt.pfnCreateContextVirtualCb=create_context;kt.pfnDestroyContextCb=destroy_context;
 kt.pfnCreateSynchronizationObject2Cb=create_sync;kt.pfnDestroySynchronizationObjectCb=destroy_sync;
 kt.pfnWaitForSynchronizationObjectFromGpuCb=wait_gpu;kt.pfnSubmitCommandCb=submit;kt.pfnSignalSynchronizationObjectFromGpu2Cb=signal_gpu;
 kt.pfnSignalSynchronizationObjectFromCpuCb=signal_cpu;
 bc250::umd::RuntimeDomain domain;HostedDispatch bridge(domain,0,{device_handle},um,kt);
 const auto host=host_of(bridge);
 auto call=[&](uint32_t op,void* a=nullptr){return host.dispatch(host.userdata,op,a);};
 assert(call(BC250_HOST_CHECK_STATUS)<0);
 bc250::umd::RuntimeDomain::Scope scope(domain);
 assert(call(BC250_HOST_CHECK_STATUS)==0);
 std::thread worker([&]{assert(call(BC250_HOST_CHECK_STATUS)<0);});worker.join();
 int dummy=0;assert(call(63,&dummy)<0 && call(BC250_HOST_CreateAllocation2)<0);
 bc250_host_paging paging{};assert(call(BC250_HOST_CREATE_PAGING,&paging)==0 && paging.queue==9);
 D3DDDI_ALLOCATIONINFO2 info{};unsigned private_data=123;info.pPrivateDriverData=&private_data;info.PrivateDriverDataSize=sizeof(private_data);
 D3DKMT_CREATEALLOCATION create{};create.NumAllocations=1;create.pAllocationInfo2=&info;create.Flags.CreateResource=1;create.Flags.NonSecure=1;
 create.Flags.CreateShared=1;assert(call(BC250_HOST_CreateAllocation2,&create)<0 && !allocations);create.Flags.CreateShared=0;
 assert(call(BC250_HOST_CreateAllocation2,&create)==0 && info.hAllocation==77 && !create.hResource && allocations==1);
 D3DDDI_MAPGPUVIRTUALADDRESS mapping{};mapping.hPagingQueue=9;mapping.hAllocation=77;mapping.SizeInPages=1;
 assert(call(BC250_HOST_MapGpuVirtualAddress,&mapping)==0x103 && mapping.PagingFenceValue==4);
 D3DDDI_MAKERESIDENT make{};make.hPagingQueue=9;make.NumAllocations=1;make.AllocationList=&info.hAllocation;
 assert(call(BC250_HOST_MakeResident,&make)==0x103 && make.PagingFenceValue==6);
 immediate_resident=true;assert(call(BC250_HOST_MakeResident,&make)==0 && make.PagingFenceValue==0);
 immediate_resident=false;make.PagingFenceValue=6;
 D3DKMT_LOCK2 lock{};lock.hAllocation=77;assert(call(BC250_HOST_Lock2,&lock)==0 && lock.pData==mapped);
 D3DKMT_UNLOCK2 unlock{};unlock.hAllocation=77;assert(call(BC250_HOST_Unlock2,&unlock)==0);
 D3DKMT_CREATECONTEXTVIRTUAL context{};bc250_host_queue_context wrapper{nullptr,&context};
 assert(call(BC250_HOST_CREATE_QUEUE_CONTEXT,&wrapper)==0 && context.hContext && !native_queue_calls && context_creates==1);
 const auto old_token=context.hContext;
 D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync{};sync.Info.Type=D3DDDI_MONITORED_FENCE;
 fail_sync_create=true;assert(call(BC250_HOST_CreateSynchronizationObject2,&sync)<0 && !sync.hSyncObject);fail_sync_create=false;
 assert(call(BC250_HOST_CreateSynchronizationObject2,&sync)==0 && sync.hSyncObject==45);
 D3DKMT_DESTROYSYNCHRONIZATIONOBJECT sync_release{};sync_release.hSyncObject=46;
 assert(call(BC250_HOST_DestroySynchronizationObject,&sync_release)<0 && sync_destroys==0);
 bc250_host_progress progress{context.hContext,45,1,&fence};
 assert(call(BC250_HOST_PUBLISH_PROGRESS,&progress)<0);
 progress.cpu_address=&sync_fence;assert(call(BC250_HOST_PUBLISH_PROGRESS,&progress)==0);
 sync_release.hSyncObject=45;fail_sync_destroy=true;
 assert(call(BC250_HOST_DestroySynchronizationObject,&sync_release)<0 && sync_destroys==1);
 ++progress.value;assert(call(BC250_HOST_PUBLISH_PROGRESS,&progress)==0);
 fail_sync_destroy=false;assert(call(BC250_HOST_DestroySynchronizationObject,&sync_release)==0 && sync_destroys==2);
 assert(call(BC250_HOST_DestroySynchronizationObject,&sync_release)<0 && sync_destroys==2);
 assert(call(BC250_HOST_PUBLISH_PROGRESS,&progress)<0);
 // Removed mappings must never participate in later status scans.
 sync_fence=UINT64_MAX;assert(call(BC250_HOST_CHECK_STATUS)==0);sync_fence=0;
 // BD-201 R4: the device-wide retirement proof gates a release (heap-import.cpp:253 releases a quarantined
 // import only once it holds), so a fence value it cannot trust must prove nothing. A reading of UINT64_MAX
 // keeps its mark and fails the proof, instead of reporting everything retired.
 sync.hSyncObject=0;assert(call(BC250_HOST_CreateSynchronizationObject2,&sync)==0 && sync.hSyncObject==45);
 progress.sync=45;progress.value=5;progress.cpu_address=&sync_fence;
 sync_fence=1;assert(call(BC250_HOST_PUBLISH_PROGRESS,&progress)==0);
 native12::ProgressSnapshot running{};bridge.progress_snapshot(&running);
 assert(running.complete && running.count==1 && running.marks[0].value==5 && !bridge.progress_retired(&running));
 sync_fence=UINT64_MAX;
 native12::ProgressSnapshot removed{};bridge.progress_snapshot(&removed);
 assert(removed.complete && removed.count==1 && !bridge.progress_retired(&removed));
 // And it ends the proof of a snapshot taken while the fence was still running.
 assert(!bridge.progress_retired(&running));
 // A fence that truly caught up needs no mark and is retired at once.
 sync_fence=5;native12::ProgressSnapshot caught{};bridge.progress_snapshot(&caught);
 assert(caught.complete && !caught.count && bridge.progress_retired(&caught));
 sync_release.hSyncObject=45;
 assert(call(BC250_HOST_DestroySynchronizationObject,&sync_release)==0 && sync_destroys==3);
 // ctx->busy guard on BC250_HOST_PUBLISH_PROGRESS: a concurrent publish while DestroyContext is in flight
 // is refused without corrupting progress or published fence values.
 {
  D3DKMT_CREATESYNCHRONIZATIONOBJECT2 busy_sync{};busy_sync.Info.Type=D3DDDI_MONITORED_FENCE;
  assert(call(BC250_HOST_CreateSynchronizationObject2,&busy_sync)==0 && busy_sync.hSyncObject==45);
  bc250_host_progress busy_progress{context.hContext,45,10,&sync_fence};
  sync_fence=0;
  int32_t busy_publish_status=0;
  during_context_destroy=[&] {
   bc250::umd::RuntimeDomain::Scope worker_entered(domain);
   busy_publish_status=HostedDispatch::dispatch(&bridge,BC250_HOST_PUBLISH_PROGRESS,&busy_progress);
  };
  D3DKMT_DESTROYCONTEXT destroy_ctx{};destroy_ctx.hContext=context.hContext;
  bc250_host_queue_context end_ctx{nullptr,&destroy_ctx};
  fail_destroy=true;
  assert(call(BC250_HOST_DESTROY_QUEUE_CONTEXT,&end_ctx)<0 && busy_publish_status<0);
  fail_destroy=false;
  native12::ProgressSnapshot after_busy{};bridge.progress_snapshot(&after_busy);
  assert(after_busy.complete && after_busy.count==0);
  D3DKMT_DESTROYSYNCHRONIZATIONOBJECT busy_rel{};busy_rel.hSyncObject=45;
  assert(call(BC250_HOST_DestroySynchronizationObject,&busy_rel)==0);
 }
 sync_fence=0;
 D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait{};wait.hContext=context.hContext;wait.ObjectCount=1;wait.ObjectHandleArray=&paging.sync;wait.MonitoredFenceValueArray=&make.PagingFenceValue;
 assert(call(BC250_HOST_WaitForSynchronizationObjectFromGpu,&wait)==0);
 // The hosted ICD signals with AllowFenceRewind (wait-before-signal); the flag reaches the runtime, any other
 // flag is refused before it.
 D3DKMT_HANDLE signal_context=context.hContext;
 D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal{};signal.ObjectCount=1;signal.ObjectHandleArray=&paging.sync;
 signal.BroadcastContextCount=1;signal.BroadcastContextArray=&signal_context;signal.MonitoredFenceValueArray=&make.PagingFenceValue;
 assert(call(BC250_HOST_SignalSynchronizationObjectFromGpu2,&signal)==0 && signalled==1 && !rewinds);
 signal.Flags.AllowFenceRewind=1;
 assert(call(BC250_HOST_SignalSynchronizationObjectFromGpu2,&signal)==0 && signalled==2 && rewinds==1);
 signal.Flags.EnqueueCpuEvent=1;
 assert(call(BC250_HOST_SignalSynchronizationObjectFromGpu2,&signal)<0 && signalled==2);
 D3DKMT_SUBMITCOMMAND command{};command.BroadcastContextCount=1;command.BroadcastContext[0]=context.hContext;
 assert(call(BC250_HOST_SubmitCommand,&command)==0 && submitted==1);
 D3DKMT_DESTROYCONTEXT destroy{};destroy.hContext=context.hContext;wrapper.arguments=&destroy;
 fail_destroy=true;assert(call(BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)<0);assert(call(BC250_HOST_SubmitCommand,&command)==0 && submitted==2);
 fail_destroy=false;assert(call(BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)==0);assert(call(BC250_HOST_SubmitCommand,&command)<0 && submitted==2);
 context={};wrapper.arguments=&context;assert(call(BC250_HOST_CREATE_QUEUE_CONTEXT,&wrapper)==0 && context.hContext!=old_token);
 destroy.hContext=context.hContext;wrapper.arguments=&destroy;assert(call(BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)==0);
 D3DKMT_DESTROYALLOCATION2 release{};release.AllocationCount=1;release.phAllocationList=&info.hAllocation;
 D3DKMT_FREEGPUVIRTUALADDRESS free{};free.BaseAddress=mapping.VirtualAddress;free.Size=4096;
 // Every flag but AssumeNotInUse, the resource and the count stay refused whatever the mapping is (BD-201
 // keeps them; BD-200 admits AssumeNotInUse alone, proved after the flags-0 destroys below).
 release.Flags.SynchronousDestroy=1;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.Flags.AssumeNotInUse=1;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.Flags.Value=0;release.Flags.SystemUseOnly=1;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.Flags.Value=0;release.Flags.Reserved=1;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.Flags.Value=0;release.AllocationCount=2;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.AllocationCount=1;release.hResource=5;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 release.hResource=0;
 // BD-045: a locked record refuses its destroy and stays whole, its mapping included.
 assert(call(BC250_HOST_Lock2,&lock)==0 && lock.pData==mapped);
 assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && !deallocations);
 assert(call(BC250_HOST_Unlock2,&unlock)==0);
 // BD-201: a refused deallocate keeps the record and its handle, so the retry succeeds, but its range is
 // lost and counted: the bridge never frees it or asks for it again. Nothing else releases the range on
 // the way: no Evict, no FreeGpuVirtualAddress.
 const unsigned freed=frees;
 fail_destroy=true;assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && deallocations==1);
 assert(bridge.lost_va_ranges()==1 && bridge.lost_va_bytes()==4096);
 assert(call(BC250_HOST_Lock2,&lock)==0 && call(BC250_HOST_Unlock2,&unlock)==0);
 // A range lost by a destroy is not the bridge's to free at all: the destroy takes it. (What the bridge
 // asks the runtime for at that address is proved in the reuse block below, where the reservation callback
 // counts its calls, and the free its own range keeps is case D there.)
 assert(call(BC250_HOST_FreeGpuVirtualAddress,&free)<0 && frees==freed);
 fail_destroy=false;assert(call(BC250_HOST_DestroyAllocation2,&release)==0 && deallocations==2);
 // Once the destroy is accepted the range goes with it; the count of the loss stays.
 assert(frees==freed && !evictions && bridge.lost_va_ranges()==1);
 assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && deallocations==2);
 // The range went with the deferred destruction: it is no longer the bridge's to free.
 assert(call(BC250_HOST_FreeGpuVirtualAddress,&free)<0 && frees==freed);
 // The order of the explicit free then the destroy stays admitted: an R2 or replayable BO uses it.
 info.hAllocation=0;assert(call(BC250_HOST_CreateAllocation2,&create)==0 && info.hAllocation==77);
 assert(call(BC250_HOST_MapGpuVirtualAddress,&mapping)==0x103 && mapping.VirtualAddress==UINT64_C(0x400000000));
 // A refused free loses the range as well, and counts it, but its own retry of that exact extent is the one
 // request a lost range still answers (case D of the reuse block proves the rest of that rule).
 fail_free=true;assert(call(BC250_HOST_FreeGpuVirtualAddress,&free)<0 && frees==freed+1);
 assert(bridge.lost_va_ranges()==2 && bridge.lost_va_bytes()==8192);
 fail_free=false;assert(call(BC250_HOST_FreeGpuVirtualAddress,&free)==0 && frees==freed+2);
 assert(call(BC250_HOST_FreeGpuVirtualAddress,&free)<0 && frees==freed+2);
 assert(bridge.lost_va_ranges()==2 && bridge.lost_va_bytes()==8192);
 assert(call(BC250_HOST_DestroyAllocation2,&release)==0 && deallocations==3 && !evictions);
 assert(last_deallocate_flags==D3D12DDI_DEALLOCATE_FLAGS_0022_NONE);
 // BD-200: a destroy with AssumeNotInUse (the ICD held the BO until its values retired) reaches the runtime as
 // ASSUME_NOT_IN_USE alone; with another bit next to it, it is still refused and the record stays.
 info.hAllocation=0;assert(call(BC250_HOST_CreateAllocation2,&create)==0 && info.hAllocation==77);
 assert(call(BC250_HOST_MapGpuVirtualAddress,&mapping)==0x103 && mapping.VirtualAddress==UINT64_C(0x400000000));
 release.Flags.AssumeNotInUse=1;release.Flags.SynchronousDestroy=1;
 assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && deallocations==3);
 release.Flags.SynchronousDestroy=0;
 assert(call(BC250_HOST_DestroyAllocation2,&release)==0 && deallocations==4 && !evictions && frees==freed+2);
 assert(last_deallocate_flags==D3D12DDI_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE);
 assert(call(BC250_HOST_DestroyAllocation2,&release)<0 && deallocations==4);
 release.Flags.Value=0;
 // BD-201 R4: no hosted shell answers BC250_HOST_GetDeviceState yet, although worker_admits lists the
 // opcode. This pins the rule of the class comment, that an unsupported operation gets a refusal and never
 // a fabricated success, and it marks the gap: a device-state answer is what a loss test that does not read
 // UINT64_MAX out of a fence value would need (D3DKMT_DEVICEEXECUTION, d3dkmthk.md:39800-39815; the only
 // documented UINT64_MAX is a MonitoredValue with no waiters, native-gpu-fence-objects.md:46).
 // (An argument is needed to pass the common null check and reach the switch itself.)
 UINT64 state=0;assert(call(BC250_HOST_GetDeviceState,&state)==static_cast<int32_t>(0xc00000bbu) && !state);
 assert(call(BC250_HOST_DESTROY_PAGING,&paging)==0);
 assert(bridge.discard_metadata()==0 && call(BC250_HOST_CHECK_STATUS)<0);
 HostedDispatch lost(domain,0,{device_handle},um,kt);assert(HostedDispatch::dispatch(&lost,BC250_HOST_REPORT_LOST,nullptr)<0);
 assert(HostedDispatch::dispatch(&lost,BC250_HOST_CHECK_STATUS,nullptr)<0 && errors==1);
 assert(HostedDispatch::dispatch(&lost,BC250_HOST_REPORT_LOST,nullptr)<0 && errors==1);
 HostedDispatch malformed(domain,0,{device_handle},um,kt);auto malformed_call=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&malformed,op,a);};
 paging={};assert(malformed_call(BC250_HOST_CREATE_PAGING,&paging)==0);
 info.hAllocation=0;assert(malformed_call(BC250_HOST_CreateAllocation2,&create)==0);
 mapping.VirtualAddress=0;mapping.PagingFenceValue=0;bad_fence=true;
 assert(malformed_call(BC250_HOST_MapGpuVirtualAddress,&mapping)<0 && malformed.lost());
 assert(malformed.discard_metadata()==2);
 HostedDispatch retained(domain,0,{device_handle},um,kt);
 sync.hSyncObject=0;assert(HostedDispatch::dispatch(&retained,BC250_HOST_CreateSynchronizationObject2,&sync)==0);
 fail_sync_destroy=true;assert(HostedDispatch::dispatch(&retained,BC250_HOST_DestroySynchronizationObject,&sync_release)<0);
 assert(retained.discard_metadata()==1);fail_sync_destroy=false;
 HostedDispatch sentinel(domain,0,{device_handle},um,kt);
 sync.hSyncObject=0;assert(HostedDispatch::dispatch(&sentinel,BC250_HOST_CreateSynchronizationObject2,&sync)==0);
 sync_fence=UINT64_MAX;assert(HostedDispatch::dispatch(&sentinel,BC250_HOST_CHECK_STATUS,nullptr)<0 && sentinel.lost());
 assert(sentinel.discard_metadata()==1);sync_fence=0;
 {
  auto rum=um;rum.pfnAllocateCb=reuse_allocate;rum.pfnDeallocateCb=reuse_deallocate;rum.pfnSetErrorCb=reuse_removed;
  auto rkt=kt;rkt.pfnMapGpuVirtualAddressCb=reuse_map;rkt.pfnReserveGpuVirtualAddressCb=reuse_reserve;rkt.pfnFreeGpuVirtualAddressCb=reuse_free;
  HostedDispatch reuse(domain,0,{device_handle},rum,rkt);
  auto on=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&reuse,op,a);};
  bc250_host_paging reuse_paging{};assert(on(BC250_HOST_CREATE_PAGING,&reuse_paging)==0);
  constexpr UINT64 bytes=65536;
  auto allocate_one=[&](D3DDDI_ALLOCATIONINFO2& out){
   D3DKMT_CREATEALLOCATION request{};request.NumAllocations=1;request.pAllocationInfo2=&out;
   return on(BC250_HOST_CreateAllocation2,&request);};
  auto map_one=[&](D3DKMT_HANDLE handle,D3DDDI_MAPGPUVIRTUALADDRESS& out){
   out={};out.hPagingQueue=reuse_paging.queue;out.hAllocation=handle;out.SizeInPages=bytes/4096;
   return on(BC250_HOST_MapGpuVirtualAddress,&out);};
  D3DKMT_FREEGPUVIRTUALADDRESS release_va{};release_va.BaseAddress=reused_va;release_va.Size=bytes;
  D3DDDI_ALLOCATIONINFO2 x{},y{};assert(allocate_one(x)==0 && allocate_one(y)==0 && x.hAllocation!=y.hAllocation);
  D3DDDI_MAPGPUVIRTUALADDRESS x_map{},y_map{};
  assert(map_one(x.hAllocation,x_map)==0x103 && x_map.VirtualAddress==reused_va);
  // 1. The trial 172 removal (MapGpuVirtualAddress, malformed answer): Y is mapped at X's address while
  //    the free of X's address is inside the runtime.
  int32_t y_status=-1;
  during_free=[&]{bc250::umd::RuntimeDomain::Scope entered(domain);y_status=map_one(y.hAllocation,y_map);};
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&release_va)==0 && reuse_frees==1);
  assert(y_status==0x103 && y_map.VirtualAddress==reused_va && !reuse.lost() && !reuse_errors);
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&release_va)==0 && reuse_frees==2);
  // 2. A reservation receives the address of a reservation whose free is inside the runtime.
  D3DDDI_RESERVEGPUVIRTUALADDRESS first{},second{};first.Size=second.Size=bytes;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&first)==0 && first.VirtualAddress==reused_va);
  int32_t second_status=-1;
  during_free=[&]{bc250::umd::RuntimeDomain::Scope entered(domain);second_status=on(BC250_HOST_ReserveGpuVirtualAddress,&second);};
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&release_va)==0 && reuse_frees==3);
  assert(second_status==0 && second.VirtualAddress==reused_va && !reuse.lost() && !reuse_errors);
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&release_va)==0 && reuse_frees==4);
  // 3. A fixed reservation over an address whose free is in flight is the runtime's to judge.
  assert(map_one(x.hAllocation,x_map)==0x103 && x_map.VirtualAddress==reused_va);
  D3DDDI_RESERVEGPUVIRTUALADDRESS fixed{};fixed.BaseAddress=reused_va;fixed.Size=bytes;int32_t fixed_status=-1;
  during_free=[&]{bc250::umd::RuntimeDomain::Scope entered(domain);fixed_status=on(BC250_HOST_ReserveGpuVirtualAddress,&fixed);};
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&release_va)==0 && reuse_frees==5);
  assert(fixed_status==0 && fixed.VirtualAddress==reused_va && !reuse.lost() && !reuse_errors);
  // The check itself stays: an answer inside a live extent (the fixed reservation) still removes the device.
  assert(map_one(y.hAllocation,y_map)<0 && reuse.lost() && reuse_errors==1);
  assert(reuse.discard_metadata()==4);
 }
 {
  // BD-201: the same window on the destroy path. A mapped, unlocked internal allocation is destroyed with
  // its mapping live; the runtime releases the API-allocated range inside the deallocate callback and hands
  // it to another thread's map (A) or reservation (B) before that callback returns. A refused deallocate
  // keeps the record and its handle, but loses its range for good (C).
  auto rum=um;rum.pfnAllocateCb=reuse_allocate;rum.pfnDeallocateCb=reuse_deallocate;rum.pfnSetErrorCb=reuse_removed;
  auto rkt=kt;rkt.pfnMapGpuVirtualAddressCb=reuse_map;rkt.pfnReserveGpuVirtualAddressCb=reuse_reserve;rkt.pfnFreeGpuVirtualAddressCb=reuse_free;
  HostedDispatch destroying(domain,0,{device_handle},rum,rkt);
  auto on=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&destroying,op,a);};
  const unsigned noted=reuse_errors;   // the block above removed one device on purpose
  bc250_host_paging pages{};assert(on(BC250_HOST_CREATE_PAGING,&pages)==0);
  constexpr UINT64 bytes=65536;
  // One internal allocation with its own ordinary mapping at the shared address.
  // page_count 0 is the whole extent; a smaller map is used to overlap a lost range with one page.
  auto mapped_one=[&](D3DDDI_ALLOCATIONINFO2& out,D3DDDI_MAPGPUVIRTUALADDRESS& view,UINT64 page_count=0){
   out={};D3DKMT_CREATEALLOCATION request{};request.NumAllocations=1;request.pAllocationInfo2=&out;
   const bool made=on(BC250_HOST_CreateAllocation2,&request)==0;
   view={};view.hPagingQueue=pages.queue;view.hAllocation=out.hAllocation;
   view.SizeInPages=page_count?page_count:bytes/4096;
   return made && on(BC250_HOST_MapGpuVirtualAddress,&view)==0x103 && view.VirtualAddress==reused_va;};
  D3DDDI_ALLOCATIONINFO2 a{},b{},c{};D3DDDI_MAPGPUVIRTUALADDRESS a_map{},b_map{},c_map{};
  D3DKMT_DESTROYALLOCATION2 gone{};gone.AllocationCount=1;
  D3DKMT_FREEGPUVIRTUALADDRESS range{};range.BaseAddress=reused_va;range.Size=bytes;
  // A. The map of another allocation inside the callback: no false overlap, no removal.
  assert(mapped_one(a,a_map));
  gone.phAllocationList=&a.hAllocation;
  int32_t taken=-1;
  during_deallocate=[&]{bc250::umd::RuntimeDomain::Scope entered(domain);taken=mapped_one(b,b_map)?0:-1;};
  unsigned released=reuse_deallocations;
  assert(on(BC250_HOST_DestroyAllocation2,&gone)==0 && reuse_deallocations==released+1);
  assert(!taken && !destroying.lost() && reuse_errors==noted);
  // The record went with its mapping: neither a second destroy nor a free of its range finds it.
  assert(on(BC250_HOST_DestroyAllocation2,&gone)<0);
  // B. A reservation inside the callback takes the address of the allocation being destroyed.
  gone.phAllocationList=&b.hAllocation;
  D3DDDI_RESERVEGPUVIRTUALADDRESS held{};held.BaseAddress=reused_va;held.Size=bytes;int32_t reserved=-1;
  during_deallocate=[&]{bc250::umd::RuntimeDomain::Scope entered(domain);reserved=on(BC250_HOST_ReserveGpuVirtualAddress,&held);};
  released=reuse_deallocations;
  assert(on(BC250_HOST_DestroyAllocation2,&gone)==0 && reuse_deallocations==released+1);
  assert(!reserved && held.VirtualAddress==reused_va && !destroying.lost() && reuse_errors==noted);
  unsigned va_frees=reuse_frees;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&range)==0 && reuse_frees==va_frees+1);
  // C. A refused deallocate: the handle stays findable and destroyable, but the range is lost, not owned
  //    again. The runtime may have released it inside the callback that then failed, so the bridge asks for
  //    nothing at that address itself (the fixed reservation is refused before the runtime sees it), while
  //    owned() ignores the range, so another thread's map of it is admitted with no false overlap. The
  //    retried destroy succeeds, and the refusal goes with the record, not with the address.
  assert(mapped_one(c,c_map));
  gone.phAllocationList=&c.hAllocation;
  fail_reuse_deallocate=true;released=reuse_deallocations;
  const unsigned asked=reuse_reserves;
  assert(on(BC250_HOST_DestroyAllocation2,&gone)<0 && reuse_deallocations==released+1);
  assert(destroying.lost_va_ranges()==1 && destroying.lost_va_bytes()==bytes);
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&held)<0 && reuse_reserves==asked && !destroying.lost());
  // The lost range is free for the runtime to hand out: a map of it from another thread is admitted.
  D3DDDI_ALLOCATIONINFO2 d{};D3DDDI_MAPGPUVIRTUALADDRESS d_map{};int32_t again=-1;
  std::thread elsewhere([&]{bc250::umd::RuntimeDomain::Scope entered(domain);again=mapped_one(d,d_map)?0:-1;});
  elsewhere.join();
  assert(!again && d_map.VirtualAddress==reused_va && !destroying.lost() && reuse_errors==noted);
  fail_reuse_deallocate=false;
  assert(on(BC250_HOST_DestroyAllocation2,&gone)==0 && reuse_deallocations==released+2);
  assert(destroying.lost_va_ranges()==1 && destroying.lost_va_bytes()==bytes);
  // With both records gone the address is the runtime's to give again, which is what proves the refusal
  // above belonged to the lost record.
  gone.phAllocationList=&d.hAllocation;
  assert(on(BC250_HOST_DestroyAllocation2,&gone)==0 && reuse_deallocations==released+3);
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&held)==0 && held.VirtualAddress==reused_va && reuse_reserves==asked+1);
  va_frees=reuse_frees;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&range)==0 && reuse_frees==va_frees+1);
  // D. The explicit free follows the same rule: a refused free loses the extent as a refused destroy does,
  //    and a lost record keeps exactly one way out, the retry of its own extent. Nothing else frees it.
  D3DDDI_ALLOCATIONINFO2 e{};D3DDDI_MAPGPUVIRTUALADDRESS e_map{};
  assert(mapped_one(e,e_map));
  va_frees=reuse_frees;fail_reuse_free=true;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&range)<0 && reuse_frees==va_frees+1);
  assert(destroying.lost_va_ranges()==2 && destroying.lost_va_bytes()==2*bytes);
  // owned() ignores the lost extent, so an overlapping map from another thread is no false overlap and
  // removes nothing. One page inside the lost range, so that the retry below can name only the lost record.
  D3DDDI_ALLOCATIONINFO2 f{};D3DDDI_MAPGPUVIRTUALADDRESS f_map{};int32_t overlapping=-1;
  std::thread beside([&]{bc250::umd::RuntimeDomain::Scope entered(domain);overlapping=mapped_one(f,f_map,1)?0:-1;});
  beside.join();
  assert(!overlapping && f_map.VirtualAddress==reused_va && !destroying.lost() && reuse_errors==noted);
  // A different extent is refused without reaching the runtime, the lost record's own is accepted, and the
  // retry clears the loss with the range (the count of the event stays).
  fail_reuse_free=false;va_frees=reuse_frees;
  D3DKMT_FREEGPUVIRTUALADDRESS other{};other.BaseAddress=reused_va;other.Size=2*bytes;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&other)<0 && reuse_frees==va_frees);
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&range)==0 && reuse_frees==va_frees+1);
  assert(destroying.lost_va_ranges()==2 && destroying.lost_va_bytes()==2*bytes);
  gone.phAllocationList=&e.hAllocation;assert(on(BC250_HOST_DestroyAllocation2,&gone)==0);
  gone.phAllocationList=&f.hAllocation;assert(on(BC250_HOST_DestroyAllocation2,&gone)==0);
  assert(on(BC250_HOST_DESTROY_PAGING,&pages)==0);
  assert(!destroying.lost() && reuse_errors==noted && destroying.discard_metadata()==0);
 }
 // 4. A deferred-replay worker of engine-ddi (WorkerScope inside the device's domain) reaches the memory and CPU-side
 //    sync operations only; a removal it finds marks the device lost at once and reaches the runtime's error callback
 //    from report_deferred_removal on a DDI thread, once. The scope names one device and ends with its thread's scope.
 {
  constexpr int32_t refused=static_cast<int32_t>(0xc000000du);
  HostedDispatch work(domain,0,{device_handle},um,kt),other(domain,0,{device_handle},um,kt);
  auto on=[](HostedDispatch& d,uint32_t op,void* a){return HostedDispatch::dispatch(&d,op,a);};
  assert(HostedDispatch::worker_admits(BC250_HOST_Lock2) && HostedDispatch::worker_admits(BC250_HOST_REPORT_LOST));
  assert(!HostedDispatch::worker_admits(BC250_HOST_SubmitCommand) && !HostedDispatch::worker_admits(BC250_HOST_SubmitCommandEx) && !HostedDispatch::worker_admits(BC250_HOST_CREATE_QUEUE_CONTEXT));
  const unsigned creates=context_creates,submits=submitted,reported=errors;
  std::thread([&]{
   bc250::umd::RuntimeDomain::Scope entered(domain);
   D3DKMT_CREATECONTEXTVIRTUAL created{};bc250_host_queue_context queue{nullptr,&created};
   bc250_host_paging pages{};
   {
    HostedDispatch::WorkerScope scope(work);
    assert(on(work,BC250_HOST_CHECK_STATUS,nullptr)==0);
    assert(on(work,BC250_HOST_CREATE_PAGING,&pages)==0 && pages.queue==9 && on(work,BC250_HOST_DESTROY_PAGING,&pages)==0);
    assert(on(work,BC250_HOST_CREATE_QUEUE_CONTEXT,&queue)==refused && !created.hContext && context_creates==creates);
    D3DKMT_SUBMITCOMMAND command{};assert(on(work,BC250_HOST_SubmitCommand,&command)==refused && submitted==submits);
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU gpu_wait{};
    assert(on(work,BC250_HOST_WaitForSynchronizationObjectFromGpu,&gpu_wait)==refused);
    bc250_host_progress published{};assert(on(work,BC250_HOST_PUBLISH_PROGRESS,&published)==refused);
    // Another device on the same thread is not restricted.
    assert(on(other,BC250_HOST_CREATE_QUEUE_CONTEXT,&queue)==0 && created.hContext && context_creates==creates+1);
    D3DKMT_DESTROYCONTEXT gone{};gone.hContext=created.hContext;bc250_host_queue_context end{nullptr,&gone};
    assert(on(other,BC250_HOST_DESTROY_QUEUE_CONTEXT,&end)==0);
    // A removal on the worker: lost at once, no callback from this thread, also not from a report made here.
    assert(on(work,BC250_HOST_REPORT_LOST,nullptr)<0 && work.lost() && errors==reported);
    work.report_deferred_removal();assert(errors==reported && on(work,BC250_HOST_CHECK_STATUS,nullptr)<0);
   }
   // The scope has ended: this thread is a DDI thread of the device again.
   created={};assert(on(other,BC250_HOST_CREATE_QUEUE_CONTEXT,&queue)==0 && context_creates==creates+2);
   D3DKMT_DESTROYCONTEXT gone{};gone.hContext=created.hContext;bc250_host_queue_context end{nullptr,&gone};
   assert(on(other,BC250_HOST_DESTROY_QUEUE_CONTEXT,&end)==0);
  }).join();
  assert(errors==reported);
  work.report_deferred_removal();assert(errors==reported+1);
  work.report_deferred_removal();assert(errors==reported+1);
  assert(work.discard_metadata()==0 && other.discard_metadata()==0);
 }
 // An imported heap routes its callback HRESULT through the same boundary as internal allocations.
 // Device loss must not turn into STATUS_UNSUCCESSFUL, nor may a replay worker make the runtime callback.
 for(const HRESULT hr:{D3DDDIERR_DEVICEREMOVED,DXGI_ERROR_DEVICE_REMOVED,DXGI_ERROR_DEVICE_HUNG,DXGI_ERROR_DEVICE_RESET}){
  HostedDispatch imported(domain,0,{device_handle},um,kt);
  const unsigned reported=errors;
  {
   HostedDispatch::WorkerScope loss_worker(imported);
   assert(imported.complete_operation(BC250_HOST_Unlock2,hr)==static_cast<int32_t>(0xc00002b6u));
   assert(imported.lost() && errors==reported);
  }
  imported.report_deferred_removal();assert(errors==reported+1);
  assert(imported.complete_operation(BC250_HOST_Unlock2,hr)==static_cast<int32_t>(0xc00002b6u));
  imported.report_deferred_removal();assert(errors==reported+1);
 }
 {
  HostedDispatch healthy(domain,0,{device_handle},um,kt);
  const unsigned reported=errors;
  assert(healthy.complete_operation(BC250_HOST_Lock2,S_OK)==0);
  assert(healthy.complete_operation(BC250_HOST_Lock2,E_OUTOFMEMORY)==static_cast<int32_t>(0xc0000017u));
  assert(healthy.complete_operation(BC250_HOST_Unlock2,E_FAIL)==static_cast<int32_t>(0xc0000001u));
  assert(!healthy.lost() && errors==reported);
 }
 {
  // The CPU signal of the hosted ICD carries AllowFenceRewind (vkSignalSemaphore); the callback has no flags
  // member, so the signal reaches it plainly. Any other flag is refused before it.
  HostedDispatch cpu(domain,0,{device_handle},um,kt);
  const auto chost=host_of(cpu);
  D3DKMT_HANDLE cpu_object=71;UINT64 cpu_value=9;D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU cpu_signal{};
  cpu_signal.ObjectCount=1;cpu_signal.ObjectHandleArray=&cpu_object;cpu_signal.FenceValueArray=&cpu_value;
  assert(chost.dispatch(chost.userdata,BC250_HOST_SignalSynchronizationObjectFromCpu,&cpu_signal)==0 && cpu_signals==1);
  cpu_signal.Flags.AllowFenceRewind=1;
  assert(chost.dispatch(chost.userdata,BC250_HOST_SignalSynchronizationObjectFromCpu,&cpu_signal)==0 && cpu_signals==2);
  cpu_signal.Flags.EnqueueCpuEvent=1;
  assert(chost.dispatch(chost.userdata,BC250_HOST_SignalSynchronizationObjectFromCpu,&cpu_signal)<0 && cpu_signals==2);
 }
 // 5. BD-052: every internal submission is ordered after the driver's own paging work before it reaches the
 //    kernel. The hook receives the kernel context handle of each broadcast context, once per submission;
 //    S_FALSE is "nothing was needed", and a failure fails the submission with no kernel submit at all.
 {
  static unsigned ordered=0;static HANDLE ordered_context=nullptr;static HRESULT order_status=S_FALSE;
  static UINT64 ordered_synced_in=99;static UINT64 ordered_synced_out=0;
  native12::HostedDispatchHooks hooks{};
  hooks.userdata=&ordered;
  hooks.order=[](void* user,HANDLE context,UINT64* synced) noexcept {
   assert(user==&ordered);++ordered;ordered_context=context;
   if(synced){
    ordered_synced_in=*synced;
    if(SUCCEEDED(order_status) && ordered_synced_out>*synced)*synced=ordered_synced_out;
   }
   return order_status;
  };
  HostedDispatch ordering(domain,0,{device_handle},um,kt,hooks);
  auto on=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&ordering,op,a);};
  D3DKMT_CREATECONTEXTVIRTUAL created{};bc250_host_queue_context queue{nullptr,&created};
  assert(on(BC250_HOST_CREATE_QUEUE_CONTEXT,&queue)==0 && created.hContext);
  const unsigned submits=submitted;
  D3DKMT_SUBMITCOMMAND one{};one.BroadcastContextCount=1;one.BroadcastContext[0]=created.hContext;
  ordered_synced_out=17;
  assert(on(BC250_HOST_SubmitCommand,&one)==0 && submitted==submits+1 && ordered==1 && ordered_synced_in==0);
  // The handle the hook sees is the kernel's, not the shell's token for it.
  assert(ordered_context==context_handle && ordered_context!=reinterpret_cast<HANDLE>(UINT_PTR(created.hContext)));
  order_status=E_FAIL;ordered_synced_out=99;
  assert(on(BC250_HOST_SubmitCommand,&one)<0 && submitted==submits+1 && ordered==2 && ordered_synced_in==17);
  order_status=S_OK;ordered_synced_out=25;
  assert(on(BC250_HOST_SubmitCommand,&one)==0 && submitted==submits+2 && ordered==3 && ordered_synced_in==17);
  assert(on(BC250_HOST_SubmitCommand,&one)==0 && submitted==submits+3 && ordered==4 && ordered_synced_in==25);
  D3DKMT_DESTROYCONTEXT gone{};gone.hContext=created.hContext;bc250_host_queue_context end{nullptr,&gone};
  const unsigned destroyed=context_destroys;
  assert(on(BC250_HOST_DESTROY_QUEUE_CONTEXT,&end)==0 && context_destroys==destroyed+1);
  // Recreated context slot starts with synced_paging_fence reset to 0.
  D3DKMT_CREATECONTEXTVIRTUAL created2{};bc250_host_queue_context queue2{nullptr,&created2};
  assert(on(BC250_HOST_CREATE_QUEUE_CONTEXT,&queue2)==0 && created2.hContext);
  one.BroadcastContext[0]=created2.hContext;ordered_synced_out=0;
  assert(on(BC250_HOST_SubmitCommand,&one)==0 && ordered==5 && ordered_synced_in==0);
  D3DKMT_DESTROYCONTEXT gone2{};gone2.hContext=created2.hContext;bc250_host_queue_context end2{nullptr,&gone2};
  assert(on(BC250_HOST_DESTROY_QUEUE_CONTEXT,&end2)==0 && context_destroys==destroyed+2);
  assert(ordering.discard_metadata()==0);
 }
 test_allocation_capture(domain);
 test_adapter_presence(domain,um,kt);
 // Wave 4A: fast CHECK_STATUS, BC250_HOST_RETAG_ALLOCATION, and 256-allocation AVL VA interval tree stress.
 {
  static std::atomic<D3DKMT_HANDLE> w4_next_handle{9000};
  struct W4Runtime {
   static HRESULT APIENTRY alloc(D3D12DDI_HRTDEVICE device,D3D12DDICB_ALLOCATE_0022* a){
    assert(device.handle==device_handle && a->NumAllocations==1);
    a->pAllocationInfo->hAllocation=w4_next_handle.fetch_add(1);
    return S_OK;
   }
   static HRESULT APIENTRY dealloc(D3D12DDI_HRTDEVICE device,const D3D12DDICB_DEALLOCATE_0022* a){
    assert(device.handle==device_handle && a->NumAllocations==1 && a->HandleList && a->HandleList[0]);
    return S_OK;
   }
   static HRESULT APIENTRY map(HANDLE device,D3DDDI_MAPGPUVIRTUALADDRESS* a){
    assert(device==device_handle && a->hPagingQueue==9 && a->hAllocation && a->BaseAddress);
    a->VirtualAddress=a->BaseAddress;
    a->PagingFenceValue=0;
    return S_OK;
   }
   static HRESULT APIENTRY unmap(HANDLE device,const D3DDDICB_FREEGPUVIRTUALADDRESS* a){
    assert(device==device_handle && a->BaseAddress && a->Size);
    return S_OK;
   }
  };
  D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 w4_um=um;
  w4_um.pfnAllocateCb=W4Runtime::alloc;
  w4_um.pfnDeallocateCb=W4Runtime::dealloc;
  D3DDDI_DEVICECALLBACKS w4_kt=kt;
  w4_kt.pfnMapGpuVirtualAddressCb=W4Runtime::map;
  w4_kt.pfnFreeGpuVirtualAddressCb=W4Runtime::unmap;
  HostedDispatch w4(domain,0,{device_handle},w4_um,w4_kt);
  const auto w4host=host_of(w4);
  auto on=[&](uint32_t op,void* a){return w4host.dispatch(w4host.userdata,op,a);};
  assert(HostedDispatch::worker_admits(BC250_HOST_RETAG_ALLOCATION));
  // Fast status check: healthy returns 0; malformed falls back to full check; after REPORT_LOST returns removed.
  assert(bc250_host_check_status_fast(&w4host)==0);
  bc250_host_status_query bad_q{BC250_HOST_STATUS_QUERY_STYPE,sizeof(bad_q),BC250_HOST_STATUS_FAST,1u};
  assert(on(BC250_HOST_CHECK_STATUS,&bad_q)==0);
  bc250_host_paging w4_pages{};
  assert(on(BC250_HOST_CREATE_PAGING,&w4_pages)==0 && w4_pages.queue);
  // Create, map, retag RELEASE -> ACQUIRE (owner_tag + AllocationCaptureScope + idempotency + validation).
  D3DDDI_ALLOCATIONINFO2 w4_info{};D3DKMT_CREATEALLOCATION w4_create{};
  w4_create.NumAllocations=1;w4_create.pAllocationInfo2=&w4_info;
  {
   HostedDispatch::AllocationTagScope tag1(w4,101u);
   assert(on(BC250_HOST_CreateAllocation2,&w4_create)==0 && w4_info.hAllocation);
  }
  D3DDDI_MAPGPUVIRTUALADDRESS w4_map{};w4_map.hPagingQueue=w4_pages.queue;w4_map.hAllocation=w4_info.hAllocation;
  w4_map.BaseAddress=0x20000000ull;w4_map.SizeInPages=16;w4_map.Protection.Write=1;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&w4_map)==0 && w4_map.VirtualAddress==0x20000000ull);
  HostedDispatch::CapturedAllocation tagged[4]{};
  assert(w4.query_tagged_allocations(101u,tagged,4)==1 && tagged[0].handle==w4_info.hAllocation && tagged[0].va==0x20000000ull);
  // PROBE (handle == 0) succeeds; PROBE with non-zero handle is refused.
  bc250_host_retag pr{BC250_HOST_RETAG_STYPE,sizeof(pr),0u,BC250_HOST_RETAG_PROBE};
  assert(on(BC250_HOST_RETAG_ALLOCATION,&pr)==0);
  pr.handle=w4_info.hAllocation;assert(on(BC250_HOST_RETAG_ALLOCATION,&pr)<0);
  // Invalid retag arguments refused with E_INVALIDARG (NTSTATUS < 0).
  bc250_host_retag rt{BC250_HOST_RETAG_STYPE,sizeof(rt),w4_info.hAllocation,BC250_HOST_RETAG_RELEASE};
  bc250_host_retag bad=rt;bad.sType=0;assert(on(BC250_HOST_RETAG_ALLOCATION,&bad)<0);
  bad=rt;bad.size=4;assert(on(BC250_HOST_RETAG_ALLOCATION,&bad)<0);
  bad=rt;bad.handle=0;assert(on(BC250_HOST_RETAG_ALLOCATION,&bad)<0);
  bad=rt;bad.handle=0x77777777u;assert(on(BC250_HOST_RETAG_ALLOCATION,&bad)<0);
  bad=rt;bad.action=99u;assert(on(BC250_HOST_RETAG_ALLOCATION,&bad)<0);
  // RELEASE clears tag 101; ACQUIRE under tag 202 + capture scope records handle/VA/bytes (and double ACQUIRE deduplicates).
  assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0);
  assert(w4.query_tagged_allocations(101u,tagged,4)==0);
  HostedDispatch::CapturedAllocation cap_buf[4]{};
  {
   HostedDispatch::AllocationTagScope tag2(w4,202u);
   HostedDispatch::AllocationCaptureScope cap(w4,cap_buf,4);
   rt.action=BC250_HOST_RETAG_ACQUIRE;
   assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0);
   assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0); // idempotent in capture
   assert(cap.count()==1 && cap_buf[0].handle==w4_info.hAllocation && cap_buf[0].va==0x20000000ull && cap_buf[0].bytes==16ull*4096ull);
   rt.action=BC250_HOST_RETAG_RELEASE;
   assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0);
   assert(cap.count()==0);
   rt.action=BC250_HOST_RETAG_ACQUIRE;
   assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0);
   assert(cap.count()==1);
  }
  assert(w4.query_tagged_allocations(202u,tagged,4)==1 && tagged[0].handle==w4_info.hAllocation);
  // Untag via ACQUIRE outside any AllocationTagScope sets owner_tag to 0.
  rt.action=BC250_HOST_RETAG_ACQUIRE;
  assert(on(BC250_HOST_RETAG_ALLOCATION,&rt)==0);
  assert(w4.query_tagged_allocations(202u,tagged,4)==0);
  D3DKMT_DESTROYALLOCATION2 w4_gone{};w4_gone.AllocationCount=1;w4_gone.phAllocationList=&w4_info.hAllocation;
  assert(on(BC250_HOST_DestroyAllocation2,&w4_gone)==0);

  // 256-allocation AVL VA interval tree stress (ascending, descending, interleaved, boundary touch, overlap refusal, free & remap).
  constexpr uint32_t kN = 256;
  D3DKMT_HANDLE handles[kN]{};
  UINT64 bases[kN]{};
  for(uint32_t idx=0;idx<kN;++idx){
   const uint32_t perm=(idx*197u)%kN;
   const UINT64 base=0x40000000ull+UINT64(perm)*0x20000ull; // 128 KiB stride, 64 KiB allocation
   D3DDDI_ALLOCATIONINFO2 ai{};D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&ai;
   assert(on(BC250_HOST_CreateAllocation2,&ca)==0 && ai.hAllocation);
   D3DDDI_MAPGPUVIRTUALADDRESS ma{};ma.hPagingQueue=w4_pages.queue;ma.hAllocation=ai.hAllocation;
   ma.BaseAddress=base;ma.SizeInPages=16;ma.Protection.Write=1;
   assert(on(BC250_HOST_MapGpuVirtualAddress,&ma)==0 && ma.VirtualAddress==base);
   handles[idx]=ai.hAllocation;bases[idx]=base;
  }
  // Exact overlap and partial overlap must be refused; adjacent non-overlapping gap at base+64 KiB must succeed.
  {
   D3DDDI_ALLOCATIONINFO2 probe{};D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&probe;
   assert(on(BC250_HOST_CreateAllocation2,&ca)==0 && probe.hAllocation);
   D3DDDI_MAPGPUVIRTUALADDRESS ma{};ma.hPagingQueue=w4_pages.queue;ma.hAllocation=probe.hAllocation;
   ma.BaseAddress=bases[127]+4096ull;ma.SizeInPages=2;ma.Protection.Write=1;
   assert(on(BC250_HOST_MapGpuVirtualAddress,&ma)<0); // interior overlap refused
   ma.BaseAddress=bases[127]-4096ull;ma.SizeInPages=2;
   assert(on(BC250_HOST_MapGpuVirtualAddress,&ma)<0); // boundary-crossing overlap refused
   ma.BaseAddress=bases[127]+16ull*4096ull;ma.SizeInPages=16; // exact 64 KiB adjacent gap
   assert(on(BC250_HOST_MapGpuVirtualAddress,&ma)==0 && ma.VirtualAddress==bases[127]+16ull*4096ull);
   D3DKMT_FREEGPUVIRTUALADDRESS fr{};fr.BaseAddress=ma.VirtualAddress;fr.Size=16ull*4096ull;
   assert(on(BC250_HOST_FreeGpuVirtualAddress,&fr)==0);
   // Remap into the just-freed adjacent gap succeeds cleanly.
   assert(on(BC250_HOST_MapGpuVirtualAddress,&ma)==0 && ma.VirtualAddress==bases[127]+16ull*4096ull);
   D3DKMT_DESTROYALLOCATION2 d{};d.AllocationCount=1;d.phAllocationList=&probe.hAllocation;
   assert(on(BC250_HOST_DestroyAllocation2,&d)==0);
  }
  // Free half via FreeGpuVirtualAddress + DestroyAllocation2, half directly via DestroyAllocation2 (triggers AVL rotations).
  for(uint32_t idx=0;idx<kN;++idx){
   if(idx&1){
    D3DKMT_FREEGPUVIRTUALADDRESS fr{};fr.BaseAddress=bases[idx];fr.Size=16ull*4096ull;
    assert(on(BC250_HOST_FreeGpuVirtualAddress,&fr)==0);
   }
   D3DKMT_DESTROYALLOCATION2 d{};d.AllocationCount=1;d.phAllocationList=&handles[idx];
   assert(on(BC250_HOST_DestroyAllocation2,&d)==0);
  }
  assert(on(BC250_HOST_DESTROY_PAGING,&w4_pages)==0);
  // Fast status reflects sticky device removal after REPORT_LOST.
  assert(on(BC250_HOST_REPORT_LOST,nullptr)==static_cast<int32_t>(0xc00002b6u));
  assert(bc250_host_check_status_fast(&w4host)==static_cast<int32_t>(0xc00002b6u));
  assert(w4.discard_metadata()==0);
 }
 // Wave 8C: concurrent application-queue (bit 31 clear) PUBLISH_PROGRESS under Shared lock_ + atomic
 // Sync::borrowed/published, DestroySynchronizationObject refusal while borrowed, and bit-31-clear
 // lockless delegation for Wait/Signal/SubmitCommand.
 {
  struct W8State {
   std::atomic<unsigned> delegated_waits{0},delegated_signals{0},delegated_submits{0},delegated_progress{0};
   std::atomic<bool> block_progress{false},in_progress{false};
  } st;
  UINT64 fence_cpu=0;
  D3DDDI_DEVICECALLBACKS w8kt{};
  w8kt.pfnCreateSynchronizationObject2Cb=[](HANDLE h,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* a)->HRESULT{
   a->hSyncObject=0x881u;a->Info.MonitoredFence.FenceValueCPUVirtualAddress=h;return S_OK;
  };
  w8kt.pfnDestroySynchronizationObjectCb=[](HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT*)->HRESULT{return S_OK;};
  native12::HostedDispatchHooks hooks{};
  hooks.userdata=&st;
  hooks.queue=[](void* u,uint32_t op,void*) noexcept -> HRESULT {
   auto* s=static_cast<W8State*>(u);
   if(op==BC250_HOST_WaitForSynchronizationObjectFromGpu){s->delegated_waits.fetch_add(1,std::memory_order_relaxed);return S_OK;}
   if(op==BC250_HOST_SignalSynchronizationObjectFromGpu2){s->delegated_signals.fetch_add(1,std::memory_order_relaxed);return S_OK;}
   if(op==BC250_HOST_SubmitCommand){s->delegated_submits.fetch_add(1,std::memory_order_relaxed);return S_OK;}
   if(op==BC250_HOST_PUBLISH_PROGRESS){
    if(s->block_progress.load(std::memory_order_acquire)){
     s->in_progress.store(true,std::memory_order_release);
     while(s->block_progress.load(std::memory_order_acquire))SwitchToThread();
    }
    s->delegated_progress.fetch_add(1,std::memory_order_relaxed);
    return S_OK;
   }
   return E_NOTIMPL;
  };
  D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 user{};
  D3D12DDI_HRTDEVICE rt{&fence_cpu};
  bc250::umd::RuntimeDomain dom;
  native12::HostedDispatch hd(dom,0,rt,user,w8kt,hooks);
  auto w8host=host_of(hd);
  auto w8call=[&](uint32_t op,void* a){return w8host.dispatch(w8host.userdata,op,a);};
  {
   bc250::umd::RuntimeDomain::Scope w8scope(dom);
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cs{};cs.Info.Type=D3DDDI_MONITORED_FENCE;
   assert(w8call(BC250_HOST_CreateSynchronizationObject2,&cs)==0 && cs.hSyncObject==0x881u);
   // Fast-path bit-31-clear delegation for Wait, Signal, SubmitCommand.
   D3DKMT_HANDLE sh=0x881u;UINT64 fv=1;
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wt{};wt.hContext=1u;wt.ObjectCount=1;wt.ObjectHandleArray=&sh;wt.MonitoredFenceValueArray=&fv;
   assert(w8call(BC250_HOST_WaitForSynchronizationObjectFromGpu,&wt)==0);
   D3DKMT_HANDLE bc=1u;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg{};sg.BroadcastContextCount=1;sg.BroadcastContextArray=&bc;sg.ObjectCount=1;sg.ObjectHandleArray=&sh;sg.MonitoredFenceValueArray=&fv;
   assert(w8call(BC250_HOST_SignalSynchronizationObjectFromGpu2,&sg)==0);
   D3DKMT_SUBMITCOMMAND sb{};sb.BroadcastContextCount=1;sb.BroadcastContext[0]=1u;
   assert(w8call(BC250_HOST_SubmitCommand,&sb)==0);
   assert(st.delegated_waits.load()==1u && st.delegated_signals.load()==1u && st.delegated_submits.load()==1u);
   // Concurrent PUBLISH_PROGRESS from 4 threads + progress_snapshot reader.
   constexpr unsigned kPerThread=1000u;
   std::atomic<unsigned> ready{0},go{0};
   auto pwork=[&](unsigned tid){
    bc250::umd::RuntimeDomain::Scope ts(dom);
    ready.fetch_add(1,std::memory_order_acq_rel);
    while(!go.load(std::memory_order_acquire)){}
    for(unsigned k=1;k<=kPerThread;++k){
     bc250_host_progress p{tid+1u,0x881u,static_cast<UINT64>(tid)*kPerThread+k,&fence_cpu};
     assert(w8call(BC250_HOST_PUBLISH_PROGRESS,&p)==0);
    }
   };
   std::thread pt[4]={std::thread(pwork,0),std::thread(pwork,1),std::thread(pwork,2),std::thread(pwork,3)};
   while(ready.load(std::memory_order_acquire)<4){}
   go.store(1,std::memory_order_release);
   for(unsigned r=0;r<100;++r){native12::ProgressSnapshot snap{};hd.progress_snapshot(&snap);}
   for(auto& t:pt)t.join();
   assert(st.delegated_progress.load()==4u*kPerThread);
   native12::ProgressSnapshot snap{};hd.progress_snapshot(&snap);
   assert(snap.complete && snap.count==1u && snap.marks[0].value==4u*kPerThread);
   // Verify DestroySynchronizationObject refuses while an app-queue PUBLISH_PROGRESS holds borrowed.
   st.block_progress.store(true,std::memory_order_release);
   std::thread holder([&]{
    bc250::umd::RuntimeDomain::Scope ts(dom);
    bc250_host_progress p{1u,0x881u,4u*kPerThread+1u,&fence_cpu};
    assert(w8call(BC250_HOST_PUBLISH_PROGRESS,&p)==0);
   });
   while(!st.in_progress.load(std::memory_order_acquire))SwitchToThread();
   D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds{};ds.hSyncObject=0x881u;
   assert(w8call(BC250_HOST_DestroySynchronizationObject,&ds)<0);
   st.block_progress.store(false,std::memory_order_release);
   holder.join();
   assert(w8call(BC250_HOST_DestroySynchronizationObject,&ds)==0);
   assert(hd.discard_metadata()==0);
  }
 }
 // Private internal queue context (queue == nullptr, bit-31 token): SubmitCommand invokes hooks_.order
 // strictly before pfnSubmitCommandCb and aborts without calling pfnSubmitCommandCb if hooks_.order fails.
 {
  struct IqState {
   std::vector<int> events; // 1 = hooks_.order, 2 = pfnSubmitCommandCb
   HANDLE created_ctx{};
   HANDLE ordered_ctx{};
   HANDLE submitted_ctx{};
   HRESULT order_hr{S_OK};
   UINT64 next_fence{41};
  } st;
  struct IqCb {
   static HRESULT APIENTRY create_ctx(HANDLE h,D3DDDICB_CREATECONTEXTVIRTUAL* a){
    auto* s=static_cast<IqState*>(h);
    s->created_ctx=reinterpret_cast<HANDLE>(uintptr_t{0x7701});
    a->hContext=s->created_ctx;
    return S_OK;
   }
   static HRESULT APIENTRY destroy_ctx(HANDLE,const D3DDDICB_DESTROYCONTEXT*){return S_OK;}
   static HRESULT APIENTRY submit_cmd(HANDLE h,const D3DDDICB_SUBMITCOMMAND* a){
    auto* s=static_cast<IqState*>(h);
    s->events.push_back(2);
    s->submitted_ctx=a->BroadcastContext[0];
    return S_OK;
   }
  };
  D3DDDI_DEVICECALLBACKS iqkt{};
  iqkt.pfnCreateContextVirtualCb=&IqCb::create_ctx;
  iqkt.pfnDestroyContextCb=&IqCb::destroy_ctx;
  iqkt.pfnSubmitCommandCb=&IqCb::submit_cmd;
  native12::HostedDispatchHooks hooks{};
  hooks.userdata=&st;
  hooks.order=[](void* u,HANDLE ctx,UINT64* synced) noexcept -> HRESULT {
   auto* s=static_cast<IqState*>(u);
   s->events.push_back(1);
   s->ordered_ctx=ctx;
   if(SUCCEEDED(s->order_hr) && synced)*synced=++s->next_fence;
   return s->order_hr;
  };
  D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 user{};
  D3D12DDI_HRTDEVICE rt{&st};
  bc250::umd::RuntimeDomain dom;
  native12::HostedDispatch hd(dom,0,rt,user,iqkt,hooks);
  auto iqhost=host_of(hd);
  auto iqcall=[&](uint32_t op,void* a){return iqhost.dispatch(iqhost.userdata,op,a);};
  {
   bc250::umd::RuntimeDomain::Scope iqscope(dom);
   D3DKMT_CREATECONTEXTVIRTUAL cc{};
   bc250_host_queue_context create_wrap{nullptr,&cc};
   assert(iqcall(BC250_HOST_CREATE_QUEUE_CONTEXT,&create_wrap)==0);
   assert((cc.hContext & 0x80000000u)!=0u);
   D3DKMT_SUBMITCOMMAND sb{};sb.BroadcastContextCount=1;sb.BroadcastContext[0]=cc.hContext;
   assert(iqcall(BC250_HOST_SubmitCommand,&sb)==0);
   assert(st.events.size()==2 && st.events[0]==1 && st.events[1]==2);
   assert(st.ordered_ctx==st.created_ctx && st.submitted_ctx==st.created_ctx);
   // Failing hooks_.order must abort before pfnSubmitCommandCb.
   st.events.clear();
   st.order_hr=E_OUTOFMEMORY;
   assert(iqcall(BC250_HOST_SubmitCommand,&sb)<0);
   assert(st.events.size()==1 && st.events[0]==1);
   D3DKMT_DESTROYCONTEXT dc{};dc.hContext=cc.hContext;
   bc250_host_queue_context destroy_wrap{nullptr,&dc};
   assert(iqcall(BC250_HOST_DESTROY_QUEUE_CONTEXT,&destroy_wrap)==0);
   assert(hd.discard_metadata()==0);
  }
 }
 // Tagged allocation hash-bucket index: O(bucket) queries across 512+ untagged allocations, hash collisions,
 // direct tag-to-tag retag, idempotency, in-flight busy/freeing exclusion, lost retry, and discard_metadata cleanup.
 {
  struct TagState {
   std::atomic<uint32_t> next_handle{0x50000u};
   std::atomic<UINT64> next_va{UINT64_C(0x40000000)};
   std::atomic<bool> fail_dealloc{false};
   std::atomic<bool> block_free{false};
   std::atomic<bool> in_free{false};
  } st;
  struct TagCb {
   static HRESULT APIENTRY alloc(D3D12DDI_HRTDEVICE rt,D3D12DDICB_ALLOCATE_0022* a){
    auto* s=static_cast<TagState*>(rt.handle);
    a->pAllocationInfo->hAllocation=s->next_handle.fetch_add(1u,std::memory_order_relaxed);
    return S_OK;
   }
   static HRESULT APIENTRY dealloc(D3D12DDI_HRTDEVICE rt,const D3D12DDICB_DEALLOCATE_0022*){
    auto* s=static_cast<TagState*>(rt.handle);
    return s->fail_dealloc.load(std::memory_order_acquire)?E_FAIL:S_OK;
   }
   static HRESULT APIENTRY create_paging(HANDLE,D3DDDICB_CREATEPAGINGQUEUE* a){
    a->hPagingQueue=0x6001u;a->hSyncObject=0x6002u;
    static UINT64 pfence=0;a->FenceValueCPUVirtualAddress=&pfence;return S_OK;
   }
   static HRESULT APIENTRY destroy_paging(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE*){return S_OK;}
   static HRESULT APIENTRY map_va(HANDLE h,D3DDDI_MAPGPUVIRTUALADDRESS* a){
    auto* s=static_cast<TagState*>(h);
    const UINT64 bytes=a->SizeInPages*4096ULL;
    a->VirtualAddress=s->next_va.fetch_add((bytes+65535ULL)&~65535ULL,std::memory_order_relaxed);
    return S_OK;
   }
   static HRESULT APIENTRY free_va(HANDLE h,const D3DDDICB_FREEGPUVIRTUALADDRESS*){
    auto* s=static_cast<TagState*>(h);
    if(s->block_free.load(std::memory_order_acquire)){
     s->in_free.store(true,std::memory_order_release);
     while(s->block_free.load(std::memory_order_acquire))SwitchToThread();
    }
    return S_OK;
   }
  };
  D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 user{};
  user.pfnAllocateCb=&TagCb::alloc;
  user.pfnDeallocateCb=&TagCb::dealloc;
  D3DDDI_DEVICECALLBACKS tkt{};
  tkt.pfnCreatePagingQueueCb=&TagCb::create_paging;
  tkt.pfnDestroyPagingQueueCb=&TagCb::destroy_paging;
  tkt.pfnMapGpuVirtualAddressCb=&TagCb::map_va;
  tkt.pfnFreeGpuVirtualAddressCb=&TagCb::free_va;
  D3D12DDI_HRTDEVICE rt{&st};
  bc250::umd::RuntimeDomain dom;
  native12::HostedDispatch hd(dom,0,rt,user,tkt);
  auto thost=host_of(hd);
  auto tcall=[&](uint32_t op,void* a){return thost.dispatch(thost.userdata,op,a);};
  auto make_bo=[&](UINT64 pages,D3DKMT_HANDLE& h,UINT64& va){
   D3DDDI_ALLOCATIONINFO2 ainfo{};
   D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&ainfo;
   assert(tcall(BC250_HOST_CreateAllocation2,&ca)==0 && ainfo.hAllocation!=0);
   D3DDDI_MAPGPUVIRTUALADDRESS mv{};mv.hPagingQueue=0x6001u;mv.hAllocation=ainfo.hAllocation;mv.SizeInPages=pages;
   assert(tcall(BC250_HOST_MapGpuVirtualAddress,&mv)==0 && mv.VirtualAddress!=0);
   h=ainfo.hAllocation;va=mv.VirtualAddress;
  };
  auto free_bo=[&](D3DKMT_HANDLE h){
   D3DKMT_DESTROYALLOCATION2 da{};da.AllocationCount=1;da.phAllocationList=&h;
   assert(tcall(BC250_HOST_DestroyAllocation2,&da)==0);
  };
  {
   bc250::umd::RuntimeDomain::Scope sc(dom);
   bc250_host_paging pg{};
   assert(tcall(BC250_HOST_CREATE_PAGING,&pg)==0);

   // 512 untagged allocations + 32 unrelated tagged allocations + 3 target tag + 2 same-bucket colliding tags.
   constexpr uint32_t kUntagged=512u;
   std::vector<D3DKMT_HANDLE> untagged(kUntagged,0u);
   for(uint32_t i=0;i<kUntagged;++i){UINT64 va=0;make_bo(1,untagged[i],va);}
   std::vector<D3DKMT_HANDLE> other(32u,0u);
   for(uint32_t i=0;i<32u;++i){
    native12::HostedDispatch::AllocationTagScope ts(hd,i+1u);
    UINT64 va=0;make_bo(1,other[i],va);
   }
   constexpr uint32_t kTarget=101u;
   constexpr uint32_t kCollide1=0x00000164u;   // (0x64 ^ 0x01) & 0xFF == 101
   constexpr uint32_t kCollide2=0x00010165u;   // (0x65 ^ 0x01 ^ 0x01) & 0xFF == 101
   D3DKMT_HANDLE t_h[3]{};UINT64 t_va[3]{};
   {
    native12::HostedDispatch::AllocationTagScope ts(hd,kTarget);
    for(int i=0;i<3;++i)make_bo(4,t_h[i],t_va[i]);
   }
   D3DKMT_HANDLE c1_h=0,c2_h=0;UINT64 c1_va=0,c2_va=0;
   {native12::HostedDispatch::AllocationTagScope ts(hd,kCollide1);make_bo(2,c1_h,c1_va);}
   {native12::HostedDispatch::AllocationTagScope ts(hd,kCollide2);make_bo(2,c2_h,c2_va);}

   native12::HostedDispatch::CapturedAllocation out[8]{};
   const uint32_t n_target=hd.query_tagged_allocations(kTarget,out,8);
   const uint64_t visited_target=hd.last_tagged_query_visited();
   std::printf("tagged-index probe: target_count=%u visited=%llu untagged=%u\n",
               n_target,static_cast<unsigned long long>(visited_target),kUntagged);
   std::fflush(stdout);
   assert(n_target==3);
   assert(visited_target<=8u); // O(bucket_size): 3 target + 2 colliding == 5; never scans 512 untagged.
   assert(hd.query_tagged_allocations(kCollide1,out,8)==1 && out[0].handle==c1_h && hd.last_tagged_query_visited()<=8u);
   assert(hd.query_tagged_allocations(kCollide2,out,8)==1 && out[0].handle==c2_h && hd.last_tagged_query_visited()<=8u);
   assert(hd.query_tagged_allocations(999u,out,8)==0 && hd.last_tagged_query_visited()==0u);
   assert(hd.query_tagged_allocations(0u,out,8)==0 && hd.last_tagged_query_visited()==0u);

#ifdef BC250_HOST_RETAG_ALLOCATION
   // Direct tag-to-tag RETAG_ACQUIRE (kTarget -> 555u), idempotent same-tag retag, and RETAG_RELEASE -> 0.
   {
    native12::HostedDispatch::AllocationTagScope ts(hd,555u);
    bc250_host_retag req{BC250_HOST_RETAG_STYPE,sizeof(req),t_h[0],BC250_HOST_RETAG_ACQUIRE};
    assert(tcall(BC250_HOST_RETAG_ALLOCATION,&req)==0);
    assert(tcall(BC250_HOST_RETAG_ALLOCATION,&req)==0); // idempotent
   }
   assert(hd.query_tagged_allocations(kTarget,out,8)==2);
   assert(hd.query_tagged_allocations(555u,out,8)==1 && out[0].handle==t_h[0] && hd.last_tagged_query_visited()==1u);
   {
    bc250_host_retag rel{BC250_HOST_RETAG_STYPE,sizeof(rel),t_h[0],BC250_HOST_RETAG_RELEASE};
    assert(tcall(BC250_HOST_RETAG_ALLOCATION,&rel)==0);
    assert(tcall(BC250_HOST_RETAG_ALLOCATION,&rel)==0); // idempotent on untagged
   }
   assert(hd.query_tagged_allocations(555u,out,8)==0 && hd.last_tagged_query_visited()==0u);
   // Promote an untagged BO into kTarget via RETAG_ACQUIRE.
   {
    native12::HostedDispatch::AllocationTagScope ts(hd,kTarget);
    bc250_host_retag acq{BC250_HOST_RETAG_STYPE,sizeof(acq),t_h[0],BC250_HOST_RETAG_ACQUIRE};
    assert(tcall(BC250_HOST_RETAG_ALLOCATION,&acq)==0);
   }
   assert(hd.query_tagged_allocations(kTarget,out,8)==3);
#endif

   // Unlinking a colliding record must preserve the other records in the shared hash bucket.
   free_bo(c1_h);c1_h=0;
   assert(hd.query_tagged_allocations(kCollide1,out,8)==0);
   assert(hd.query_tagged_allocations(kCollide2,out,8)==1 && out[0].handle==c2_h);
   assert(hd.query_tagged_allocations(kTarget,out,8)==3);

   // Refused DestroyAllocation2 sets lost=true -> excluded; retry succeeds and unlinks cleanly.
   st.fail_dealloc.store(true,std::memory_order_release);
   {
    D3DKMT_DESTROYALLOCATION2 da{};da.AllocationCount=1;da.phAllocationList=&t_h[2];
    assert(tcall(BC250_HOST_DestroyAllocation2,&da)<0);
   }
   st.fail_dealloc.store(false,std::memory_order_release);
   assert(hd.query_tagged_allocations(kTarget,out,8)==2);
   free_bo(t_h[2]);t_h[2]=0;
   assert(hd.query_tagged_allocations(kTarget,out,8)==2);

   // In-flight FreeGpuVirtualAddress sets busy=freeing=true -> excluded while callback runs, restored afterwards.
   st.block_free.store(true,std::memory_order_release);
   std::thread freezer([&]{
    bc250::umd::RuntimeDomain::Scope ws(dom);
    D3DKMT_FREEGPUVIRTUALADDRESS fg{};fg.BaseAddress=t_va[1];fg.Size=4*4096ULL;
    assert(tcall(BC250_HOST_FreeGpuVirtualAddress,&fg)==0);
   });
   while(!st.in_free.load(std::memory_order_acquire))SwitchToThread();
   assert(hd.query_tagged_allocations(kTarget,out,8)==1 && out[0].handle==t_h[0]);
   st.block_free.store(false,std::memory_order_release);
   freezer.join();
   assert(hd.query_tagged_allocations(kTarget,out,8)==2);

   // Concurrent SrwShared readers alongside a create/retag/destroy writer on the same tag bucket.
   {
    std::atomic<bool> stop{false};
    auto reader=[&]{
     native12::HostedDispatch::CapturedAllocation rbuf[8]{};
     while(!stop.load(std::memory_order_acquire)){
      const uint32_t c=hd.query_tagged_allocations(kTarget,rbuf,8);
      assert(c>=2u && c<=4u);
     }
    };
    std::thread r1(reader),r2(reader);
    for(int iter=0;iter<200;++iter){
     D3DKMT_HANDLE th=0;UINT64 tva=0;
     {native12::HostedDispatch::AllocationTagScope ts(hd,kTarget);make_bo(1,th,tva);}
#ifdef BC250_HOST_RETAG_ALLOCATION
     bc250_host_retag rel{BC250_HOST_RETAG_STYPE,sizeof(rel),th,BC250_HOST_RETAG_RELEASE};
     assert(tcall(BC250_HOST_RETAG_ALLOCATION,&rel)==0);
     {
      native12::HostedDispatch::AllocationTagScope ts(hd,kTarget);
      bc250_host_retag acq{BC250_HOST_RETAG_STYPE,sizeof(acq),th,BC250_HOST_RETAG_ACQUIRE};
      assert(tcall(BC250_HOST_RETAG_ALLOCATION,&acq)==0);
     }
#endif
     free_bo(th);
    }
    stop.store(true,std::memory_order_release);
    r1.join();r2.join();
    assert(hd.query_tagged_allocations(kTarget,out,8)==2);
   }

   free_bo(t_h[0]);free_bo(t_h[1]);free_bo(c2_h);
   for(auto h:other)free_bo(h);
   for(auto h:untagged)free_bo(h);
   assert(hd.query_tagged_allocations(kTarget,out,8)==0 && hd.last_tagged_query_visited()==0u);
   assert(tcall(BC250_HOST_DESTROY_PAGING,&pg)==0);
   assert(hd.discard_metadata()==0);
  }
  // discard_metadata zeroes tag_buckets_ even when tagged allocations remain unresolved.
  {
   native12::HostedDispatch hd2(dom,0,rt,user,tkt);
   auto host2=host_of(hd2);
   bc250::umd::RuntimeDomain::Scope sc(dom);
   native12::HostedDispatch::AllocationTagScope ts(hd2,777u);
   D3DDDI_ALLOCATIONINFO2 ainfo2{};
   D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&ainfo2;
   assert(host2.dispatch(host2.userdata,BC250_HOST_CreateAllocation2,&ca)==0);
   native12::HostedDispatch::CapturedAllocation out[2]{};
   assert(hd2.query_tagged_allocations(777u,out,2)==1);
   assert(hd2.discard_metadata()==1);
   assert(hd2.query_tagged_allocations(777u,out,2)==0 && hd2.last_tagged_query_visited()==0u);
  }
 }
 std::puts("PASS hosted dispatch: BD-179 adapter check, native allocation/paging/VA/lock, pending residency, internal full-width context token, "
           "cleanup retries, destroy of a mapped allocation with its retry and the lost range of a refused one, scope, "
           "loss, a fence at UINT64_MAX that proves no retirement, address reuse inside a free and inside a destroy, "
           "replay worker scope, imported-heap error propagation, CPU signal with AllowFenceRewind, "
           "BD-052 internal submissions ordered through the hook before the kernel submit, "
           "BD-455 AllocationCaptureScope (single, multi-BO, retry destroy, unmap, thread/target isolation, clamp, nesting)");
}
