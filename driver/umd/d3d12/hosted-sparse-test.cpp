// SPDX-License-Identifier: MIT
// Reserved address ranges through the hosted bridge: reserve, views inside a reservation, free by
// exact extent, and the queued update with everything it names held for the length of its callback.
#include "hosted-dispatch.h"
#include <d3dkmthk.h>
#include <cassert>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <thread>
#include <utility>
#include <vector>
using native12::HostedDispatch;
namespace {
HANDLE const device_handle=reinterpret_cast<HANDLE>(UINT64_C(0x1234567887654321));
HANDLE const context_handle=reinterpret_cast<HANDLE>(UINT64_C(0x34567890abcdef12));
constexpr UINT64 kLow=UINT64_C(0x200000000),kHigh=UINT64_C(0x200000000000);
constexpr D3DKMT_HANDLE kImported=500,kRetired=501;
UINT64 paging_fence=10,sync_fence=0;
D3DKMT_HANDLE next_allocation=100;
unsigned reserves=0,maps=0,frees=0,updates=0,queue_updates=0,deallocations=0,errors=0,lent=0,refused_inside=0;
UINT64 reserve_answer=0,map_answer=0;
HRESULT reserve_result=S_OK,free_result=S_OK,update_result=S_OK;
D3DDDI_MAPGPUVIRTUALADDRESS last_map{};
D3DDDICB_UPDATEGPUVIRTUALADDRESS last_update{};
void (*inside)()=nullptr;
std::function<void()> during_free;

HRESULT APIENTRY allocate(D3D12DDI_HRTDEVICE device,D3D12DDICB_ALLOCATE_0022* a){
 assert(device.handle==device_handle && a->NumAllocations==1);a->pAllocationInfo->hAllocation=next_allocation++;return S_OK;
}
HRESULT APIENTRY deallocate(D3D12DDI_HRTDEVICE,const D3D12DDICB_DEALLOCATE_0022* a){
 assert(a->NumAllocations==1 && !a->Flags);++deallocations;return S_OK;
}
VOID APIENTRY removed(D3D12DDI_HRTDEVICE,HRESULT result){assert(result==D3DDDIERR_DEVICEREMOVED);++errors;}
HRESULT APIENTRY paging_create(HANDLE,D3DDDICB_CREATEPAGINGQUEUE* a){a->hPagingQueue=9;a->hSyncObject=10;a->FenceValueCPUVirtualAddress=&paging_fence;return S_OK;}
HRESULT APIENTRY paging_destroy(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE*){return S_OK;}
HRESULT APIENTRY reserve(HANDLE device,D3DDDI_RESERVEGPUVIRTUALADDRESS* a){
 assert(device==device_handle && !a->hAdapter && !a->Reserved0 && !a->Reserved1 && a->Size && !(a->Size&65535));
 ++reserves;if(reserve_result!=S_OK)return reserve_result;
 a->VirtualAddress=reserve_answer?reserve_answer:a->BaseAddress;return S_OK;
}
HRESULT APIENTRY map_va(HANDLE device,D3DDDI_MAPGPUVIRTUALADDRESS* a){
 assert(device==device_handle && a->hPagingQueue==9);++maps;last_map=*a;
 a->VirtualAddress=map_answer?map_answer:a->BaseAddress;a->PagingFenceValue=4;return E_PENDING;
}
HRESULT APIENTRY free_va(HANDLE device,const D3DDDICB_FREEGPUVIRTUALADDRESS*){
 assert(device==device_handle);++frees;
 if(auto hook=std::exchange(during_free,nullptr)){std::thread worker(hook);worker.join();}
 return free_result;
}
HRESULT APIENTRY create_context(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL* a){a->hContext=context_handle;return S_OK;}
HRESULT APIENTRY destroy_context(HANDLE,const D3DDDICB_DESTROYCONTEXT* a){assert(a->hContext==context_handle);return S_OK;}
HRESULT APIENTRY create_sync(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2* a){
 a->hSyncObject=45;a->Info.MonitoredFence.FenceValueCPUVirtualAddress=&sync_fence;return S_OK;
}
HRESULT APIENTRY destroy_sync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT*){return S_OK;}
HRESULT APIENTRY update(HANDLE device,const D3DDDICB_UPDATEGPUVIRTUALADDRESS* a){
 // The callback's own request: the full context handle, never the bridge's 32-bit token.
 assert(device==device_handle && a->hContext==context_handle && a->hFenceObject==45 && a->NumOperations && a->Operations);
 assert(!a->Reserved0 && !a->Reserved1 && !a->Flags.Value);
 ++updates;last_update=*a;if(inside)inside();return update_result;
}
bool borrow(void*,D3DKMT_HANDLE handle) noexcept {if(handle!=kImported)return false;++lent;return true;}
void give_back(void*,D3DKMT_HANDLE handle) noexcept {assert(handle==kImported && lent);--lent;}
// An application queue's context: the bridge hands the whole request to the queue's owner.
HRESULT queue(void*,uint32_t op,void* argument) noexcept {
 assert(op==BC250_HOST_UpdateGpuVirtualAddress);
 assert(lent==1);
 // A token that is no queue of the owner's, as HostedQueue answers it.
 if(static_cast<D3DKMT_UPDATEGPUVIRTUALADDRESS*>(argument)->hContext!=7u)return E_INVALIDARG;
 ++queue_updates;return S_OK;
}
D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION map_op(UINT64 base,UINT64 bytes,D3DKMT_HANDLE handle,UINT64 part=0){
 D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION op{};op.OperationType=D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP_PROTECT;
 op.MapProtect.BaseAddress=base;op.MapProtect.SizeInBytes=bytes;op.MapProtect.hAllocation=handle;
 op.MapProtect.AllocationSizeInBytes=part;op.MapProtect.Protection.Write=1;op.MapProtect.DriverProtection=1;return op;
}
D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION unmap_op(UINT64 base,UINT64 bytes){
 D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION op{};op.OperationType=D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP;
 op.Unmap.BaseAddress=base;op.Unmap.SizeInBytes=bytes;op.Unmap.Protection.Zero=1;return op;
}
HostedDispatch* reentered=nullptr;
D3DKMT_HANDLE reentered_backing=0,reentered_token=0;
UINT64 reentered_base=0,reentered_bytes=0;
void reenter(){
 auto call=[&](uint32_t op,void* a){return HostedDispatch::dispatch(reentered,op,a);};
 D3DKMT_FREEGPUVIRTUALADDRESS release{};release.BaseAddress=reentered_base;release.Size=reentered_bytes;
 const unsigned before=frees;
 if(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && frees==before)++refused_inside;
 D3DKMT_DESTROYSYNCHRONIZATIONOBJECT sync{};sync.hSyncObject=45;
 if(call(BC250_HOST_DestroySynchronizationObject,&sync)<0)++refused_inside;
 D3DKMT_DESTROYCONTEXT context{};context.hContext=reentered_token;bc250_host_queue_context wrapper{nullptr,&context};
 if(call(BC250_HOST_DESTROY_QUEUE_CONTEXT,&wrapper)<0)++refused_inside;
 D3DKMT_DESTROYALLOCATION2 destroy{};destroy.AllocationCount=1;destroy.phAllocationList=&reentered_backing;
 const unsigned released=deallocations;
 if(call(BC250_HOST_DestroyAllocation2,&destroy)<0 && deallocations==released)++refused_inside;
 assert(lent==1); // the imported backing of this batch is held as well
}
void test_avl_reservation_stress(bc250::umd::RuntimeDomain& domain,
                                 const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& um,
                                 const D3DDDI_DEVICECALLBACKS& kt,
                                 const native12::HostedDispatchHooks& hooks){
 // GFX11-scale augmented AVL reservation tree stress: 4,096 distinct 256 KiB / 320 KiB reservations in
 // pseudo-random insert/delete order, interior/boundary containing() lookups, overlap refusal, gap reuse,
 // high-address uint64 non-overflow, in-flight freeing concurrency, and BD-201 lost_res_count_ lifecycle.
 HostedDispatch stress(domain,{device_handle},um,kt,hooks);
 auto on=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&stress,op,a);};
 bc250_host_paging sp{};assert(on(BC250_HOST_CREATE_PAGING,&sp)==0);
 D3DDDI_ALLOCATIONINFO2 ai{};unsigned payload_s=2;ai.pPrivateDriverData=&payload_s;ai.PrivateDriverDataSize=sizeof(payload_s);
 D3DKMT_CREATEALLOCATION ca{};ca.NumAllocations=1;ca.pAllocationInfo2=&ai;
 assert(on(BC250_HOST_CreateAllocation2,&ca)==0);const D3DKMT_HANDLE backing=ai.hAllocation;
 constexpr uint32_t kResCount=4096u;
 constexpr UINT64 kStride=UINT64_C(0x80000); // 512 KiB stride leaves >= 192 KiB gap after each 256/320 KiB range
 constexpr UINT64 kStart=UINT64_C(0x1000000000);
 std::vector<UINT64> res_bases(kResCount),res_sizes(kResCount);
 reserve_answer=0;map_answer=0;reserve_result=S_OK;free_result=S_OK;
 for(uint32_t idx=0;idx<kResCount;++idx){
  const uint32_t perm=(idx*2503u)%kResCount;
  const UINT64 base=kStart+UINT64(perm)*kStride;
  const UINT64 size=(perm&1u)?UINT64_C(0x50000):UINT64_C(0x40000); // 320 KiB / 256 KiB
  D3DDDI_RESERVEGPUVIRTUALADDRESS req{};req.BaseAddress=base;req.Size=size;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&req)==0 && req.VirtualAddress==base);
  res_bases[idx]=base;res_sizes[idx]=size;
 }
 // Verify containing() at start, interior, and exact end page, plus boundary/gap refusals on sampled nodes.
 for(uint32_t idx=0;idx<kResCount;idx+=64u){
  const UINT64 base=res_bases[idx],size=res_sizes[idx];
  D3DDDI_MAPGPUVIRTUALADDRESS mv{};mv.hPagingQueue=sp.queue;mv.hAllocation=backing;mv.Protection.Write=1;
  mv.BaseAddress=base;mv.SizeInPages=1;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&mv)==0x103 && mv.VirtualAddress==base);
  mv.BaseAddress=base+size/2;mv.SizeInPages=4;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&mv)==0x103 && mv.VirtualAddress==base+size/2);
  mv.BaseAddress=base+size-4096ull;mv.SizeInPages=1;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&mv)==0x103 && mv.VirtualAddress==base+size-4096ull);
  // Straddling end boundary and straddling start boundary must be refused without reaching runtime.
  const unsigned maps_before=maps;
  mv.BaseAddress=base+size-4096ull;mv.SizeInPages=2;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&mv)<0 && maps==maps_before);
  mv.BaseAddress=base-4096ull;mv.SizeInPages=2;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&mv)<0 && maps==maps_before);
  // Overlapping fixed reservation refused (owned); exact adjacent gap [base+size, base+size+64K) admitted.
  const unsigned res_before=reserves;
  D3DDDI_RESERVEGPUVIRTUALADDRESS ov{};ov.BaseAddress=base+65536ull;ov.Size=65536ull;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&ov)<0 && reserves==res_before);
  D3DDDI_RESERVEGPUVIRTUALADDRESS gap{};gap.BaseAddress=base+size;gap.Size=65536ull;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&gap)==0 && gap.VirtualAddress==base+size);
  D3DKMT_FREEGPUVIRTUALADDRESS fgap{};fgap.BaseAddress=gap.BaseAddress;fgap.Size=gap.Size;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&fgap)==0);
 }
 // High-address uint64 non-overflow edge case near UINT64_MAX.
 {
  constexpr UINT64 kTopBase=UINT64_C(0xFFFFFFFFFFFC0000);
  constexpr UINT64 kTopSize=UINT64_C(0x30000); // ends at 0xFFFFFFFFFFFf0000 (largest granule-aligned end)
  D3DDDI_RESERVEGPUVIRTUALADDRESS top{};top.BaseAddress=kTopBase;top.Size=kTopSize;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&top)==0 && top.VirtualAddress==kTopBase);
  // Wrapping fixed request past UINT64_MAX is refused before hitting runtime.
  const unsigned res_before=reserves;
  D3DDDI_RESERVEGPUVIRTUALADDRESS wrap{};wrap.BaseAddress=UINT64_C(0xFFFFFFFFFFFE0000);wrap.Size=UINT64_C(0x30000);
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&wrap)<0 && reserves==res_before);
  // Exact top-page view inside top reservation succeeds; one page past top fails.
  D3DDDI_MAPGPUVIRTUALADDRESS tv{};tv.hPagingQueue=sp.queue;tv.BaseAddress=kTopBase+kTopSize-4096ull;
  tv.SizeInPages=1;tv.Protection.Zero=1;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&tv)==0x103 && tv.VirtualAddress==kTopBase+kTopSize-4096ull);
  const unsigned maps_before=maps;
  tv.BaseAddress=kTopBase+kTopSize;tv.SizeInPages=1;
  assert(on(BC250_HOST_MapGpuVirtualAddress,&tv)<0 && maps==maps_before);
  // Adjacent reservation touching kTopBase from below succeeds cleanly.
  D3DDDI_RESERVEGPUVIRTUALADDRESS below{};below.BaseAddress=kTopBase-UINT64_C(0x40000);below.Size=UINT64_C(0x40000);
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&below)==0 && below.VirtualAddress==below.BaseAddress);
  D3DKMT_FREEGPUVIRTUALADDRESS fb{};fb.BaseAddress=below.BaseAddress;fb.Size=below.Size;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&fb)==0);
  D3DKMT_FREEGPUVIRTUALADDRESS ft{};ft.BaseAddress=kTopBase;ft.Size=kTopSize;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&ft)==0);
 }
 // Free all 4,096 reservations in a different pseudo-random permutation; wrong size must fail closed.
 for(uint32_t step=0;step<kResCount;++step){
  const uint32_t idx=(step*1571u)%kResCount;
  if(step<16u){
   const unsigned f_before=frees;
   D3DKMT_FREEGPUVIRTUALADDRESS wrong{};wrong.BaseAddress=res_bases[idx];wrong.Size=res_sizes[idx]-65536ull;
   assert(on(BC250_HOST_FreeGpuVirtualAddress,&wrong)<0 && frees==f_before);
  }
  D3DKMT_FREEGPUVIRTUALADDRESS fr{};fr.BaseAddress=res_bases[idx];fr.Size=res_sizes[idx];
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&fr)==0);
 }
 // In-flight freeing concurrency: while R1's FreeGpuVirtualAddress runs unlocked, R1 is removed from res_root_,
 // so a view into R1 is refused, another thread can reserve R2 at R1's exact address, and a view into R2
 // immediately succeeds without being shadowed by freeing R1.
 {
  constexpr UINT64 kRaceBase=UINT64_C(0x800000000);
  constexpr UINT64 kRaceSize=UINT64_C(0x40000);
  D3DDDI_RESERVEGPUVIRTUALADDRESS r1{};r1.BaseAddress=kRaceBase;r1.Size=kRaceSize;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&r1)==0 && r1.VirtualAddress==kRaceBase);
  bool pre_view_refused=false,r2_reserved=false,r2_view_ok=false;
  during_free=[&]{
   bc250::umd::RuntimeDomain::Scope worker_scope(domain);
   D3DDDI_MAPGPUVIRTUALADDRESS zv{};zv.hPagingQueue=sp.queue;zv.BaseAddress=kRaceBase;
   zv.SizeInPages=1;zv.Protection.Zero=1;
   pre_view_refused=(on(BC250_HOST_MapGpuVirtualAddress,&zv)<0);
   D3DDDI_RESERVEGPUVIRTUALADDRESS r2{};r2.BaseAddress=kRaceBase;r2.Size=kRaceSize;
   r2_reserved=(on(BC250_HOST_ReserveGpuVirtualAddress,&r2)==0 && r2.VirtualAddress==kRaceBase);
   zv.VirtualAddress=0;
   r2_view_ok=(on(BC250_HOST_MapGpuVirtualAddress,&zv)==0x103 && zv.VirtualAddress==kRaceBase);
  };
  D3DKMT_FREEGPUVIRTUALADDRESS fr{};fr.BaseAddress=kRaceBase;fr.Size=kRaceSize;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&fr)==0);
  assert(pre_view_refused && r2_reserved && r2_view_ok && !stress.lost());
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&fr)==0);
 }
 // BD-201 refused-free lost_res_count_ lifecycle: double refusal does not double-count, lost_range() blocks
 // fixed requests, owned() allows non-fixed runtime reuse, and successful retry decrements lost_res_count_ to 0.
 {
  constexpr UINT64 kLostBase=UINT64_C(0x900000000);
  constexpr UINT64 kLostSize=UINT64_C(0x40000);
  D3DDDI_RESERVEGPUVIRTUALADDRESS lr{};lr.BaseAddress=kLostBase;lr.Size=kLostSize;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&lr)==0);
  D3DKMT_FREEGPUVIRTUALADDRESS lfr{};lfr.BaseAddress=kLostBase;lfr.Size=kLostSize;
  free_result=E_FAIL;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&lfr)<0);
  assert(stress.lost_va_ranges()==1 && stress.lost_va_bytes()==kLostSize);
  // Second refused retry keeps lost_res_count_ intact and does not increment cumulative lost_va_ranges.
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&lfr)<0);
  assert(stress.lost_va_ranges()==1 && stress.lost_va_bytes()==kLostSize);
  // Non-fixed reserve handed kLostBase by runtime is admitted (owned() ignores lost reservation).
  D3DDDI_RESERVEGPUVIRTUALADDRESS reused{};reused.Size=kLostSize;
  reserve_answer=kLostBase;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&reused)==0 && reused.VirtualAddress==kLostBase && !stress.lost());
  reserve_answer=0;
  // Freeing kLostBase frees the LIVE reservation first, then the second free retries and retires the LOST one.
  free_result=S_OK;
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&lfr)==0);
  // Lost reservation is still present so fixed reserve is still refused.
  const unsigned res_before=reserves;
  D3DDDI_RESERVEGPUVIRTUALADDRESS fixed_again{};fixed_again.BaseAddress=kLostBase;fixed_again.Size=kLostSize;
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&fixed_again)<0 && reserves==res_before);
  // Retrying free retires the lost reservation and restores lost_res_count_ to 0.
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&lfr)==0);
  assert(on(BC250_HOST_ReserveGpuVirtualAddress,&fixed_again)==0 && fixed_again.VirtualAddress==kLostBase);
  assert(on(BC250_HOST_FreeGpuVirtualAddress,&lfr)==0);
 }
 D3DKMT_DESTROYALLOCATION2 db{};db.AllocationCount=1;db.phAllocationList=&backing;
 assert(on(BC250_HOST_DestroyAllocation2,&db)==0);
 assert(on(BC250_HOST_DESTROY_PAGING,&sp)==0);
 assert(!stress.lost() && stress.discard_metadata()==0);
}
}
int main(){
 D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 um{};um.pfnAllocateCb=allocate;um.pfnDeallocateCb=deallocate;um.pfnSetErrorCb=removed;
 D3DDDI_DEVICECALLBACKS kt{};kt.pfnCreatePagingQueueCb=paging_create;kt.pfnDestroyPagingQueueCb=paging_destroy;
 kt.pfnReserveGpuVirtualAddressCb=reserve;kt.pfnMapGpuVirtualAddressCb=map_va;kt.pfnFreeGpuVirtualAddressCb=free_va;
 kt.pfnCreateContextVirtualCb=create_context;kt.pfnDestroyContextCb=destroy_context;
 kt.pfnCreateSynchronizationObject2Cb=create_sync;kt.pfnDestroySynchronizationObjectCb=destroy_sync;
 kt.pfnUpdateGpuVirtualAddressCb=update;
 bc250::umd::RuntimeDomain domain;bc250::umd::RuntimeDomain::Scope scope(domain);
 native12::HostedDispatchHooks hooks{nullptr,nullptr,queue,borrow,give_back};
 HostedDispatch bridge(domain,{device_handle},um,kt,hooks);
 auto call=[&](uint32_t op,void* a){return HostedDispatch::dispatch(&bridge,op,a);};
 bc250_host_paging paging{};assert(call(BC250_HOST_CREATE_PAGING,&paging)==0);

 // Reserve: what is refused never reaches the runtime.
 D3DDDI_RESERVEGPUVIRTUALADDRESS r{};r.hAdapter=77;r.MinimumAddress=kLow;r.MaximumAddress=kHigh;
 assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.Size=65536+4096;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.Size=0x100000;r.BaseAddress=kLow+4096;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.BaseAddress=0;r.Reserved0=1;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.Reserved0=0;r.Reserved1=1;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.Reserved1=0;r.Reserved2=1;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0);
 r.Reserved2=0;r.MaximumAddress=kLow+65536;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0 && !reserves);
 r.MaximumAddress=kHigh;
 // A failed callback leaves no record: the extent it might have named cannot be freed.
 reserve_result=E_FAIL;reserve_answer=kLow;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)<0 && reserves==1);
 D3DKMT_FREEGPUVIRTUALADDRESS release{};release.BaseAddress=kLow;release.Size=r.Size;
 assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && !frees);
 reserve_result=S_OK;assert(call(BC250_HOST_ReserveGpuVirtualAddress,&r)==0 && r.VirtualAddress==kLow && reserves==2);
 // A fixed base: the second range of the ICD's residency emulation.
 D3DDDI_RESERVEGPUVIRTUALADDRESS high{};high.BaseAddress=kLow+0x10000000;high.Size=0x100000;reserve_answer=0;
 assert(call(BC250_HOST_ReserveGpuVirtualAddress,&high)==0 && high.VirtualAddress==high.BaseAddress && reserves==3);
 D3DDDI_RESERVEGPUVIRTUALADDRESS again=high;again.VirtualAddress=0;
 assert(call(BC250_HOST_ReserveGpuVirtualAddress,&again)<0 && reserves==3);

 // Zero pages inside a reservation, and nowhere else.
 D3DDDI_MAPGPUVIRTUALADDRESS zero{};zero.hPagingQueue=9;zero.BaseAddress=kLow+65536;zero.SizeInPages=16;zero.Protection.Zero=1;
 assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)==0x103 && maps==1 && zero.PagingFenceValue==4 && !last_map.hAllocation);
 zero.Protection.Write=1;assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0);zero.Protection.Write=0;
 zero.BaseAddress=kLow+0x100000-4096;assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0);
 zero.BaseAddress=kLow-4096;assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0);
 zero.BaseAddress=kLow+0x40000000;assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0 && maps==1);

 // The shared backing as the ICD makes it: an ordinary allocation with its own mapping, then
 // viewed twice inside reservations. Its own mapping survives and is still owed a Free.
 D3DDDI_ALLOCATIONINFO2 info{};unsigned payload=1;info.pPrivateDriverData=&payload;info.PrivateDriverDataSize=sizeof(payload);
 D3DKMT_CREATEALLOCATION create{};create.NumAllocations=1;create.pAllocationInfo2=&info;create.Flags.CreateResource=1;create.Flags.NonSecure=1;
 assert(call(BC250_HOST_CreateAllocation2,&create)==0);const D3DKMT_HANDLE shared=info.hAllocation;
 D3DDDI_MAPGPUVIRTUALADDRESS own{};own.hPagingQueue=9;own.hAllocation=shared;own.SizeInPages=8;
 const UINT64 own_va=UINT64_C(0x400000000);
 map_answer=own_va;assert(call(BC250_HOST_MapGpuVirtualAddress,&own)==0x103 && own.VirtualAddress==own_va && maps==2);
 map_answer=0;
 D3DDDI_MAPGPUVIRTUALADDRESS view{};view.hPagingQueue=9;view.hAllocation=shared;view.SizeInPages=8;view.BaseAddress=kLow;
 assert(call(BC250_HOST_MapGpuVirtualAddress,&view)==0x103 && view.VirtualAddress==kLow);
 view.BaseAddress=high.BaseAddress;view.VirtualAddress=0;
 assert(call(BC250_HOST_MapGpuVirtualAddress,&view)==0x103 && maps==4 && last_map.hAllocation==shared);
 view.Protection.Zero=1;assert(call(BC250_HOST_MapGpuVirtualAddress,&view)<0 && maps==4);view.Protection.Zero=0;
 // An ordinary mapping may not be placed over a reservation's edge or over another mapping.
 D3DDDI_MAPGPUVIRTUALADDRESS second{};second.hPagingQueue=9;second.SizeInPages=8;
 info.hAllocation=0;assert(call(BC250_HOST_CreateAllocation2,&create)==0);const D3DKMT_HANDLE plain=info.hAllocation;
 second.hAllocation=plain;second.BaseAddress=kLow+0x100000-4096;assert(call(BC250_HOST_MapGpuVirtualAddress,&second)<0);
 second.BaseAddress=own_va+4096;assert(call(BC250_HOST_MapGpuVirtualAddress,&second)<0 && maps==4);
 // A backing without a mapping of its own is viewed and then destroyed without any Free.
 second.BaseAddress=kLow+0x80000;assert(call(BC250_HOST_MapGpuVirtualAddress,&second)==0x103 && maps==5);
 D3DKMT_DESTROYALLOCATION2 destroy{};destroy.AllocationCount=1;destroy.phAllocationList=&info.hAllocation;
 assert(call(BC250_HOST_DestroyAllocation2,&destroy)==0 && deallocations==1);
 info.hAllocation=0;assert(call(BC250_HOST_CreateAllocation2,&create)==0);const D3DKMT_HANDLE loose=info.hAllocation;

 // Update on a context of the bridge's own.
 D3DKMT_CREATECONTEXTVIRTUAL context{};bc250_host_queue_context wrapper{nullptr,&context};
 assert(call(BC250_HOST_CREATE_QUEUE_CONTEXT,&wrapper)==0 && (context.hContext&0x80000000u));
 D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync{};sync.Info.Type=D3DDDI_MONITORED_FENCE;
 assert(call(BC250_HOST_CreateSynchronizationObject2,&sync)==0 && sync.hSyncObject==45);
 D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ops[3]{map_op(kLow,0x10000,shared,0x10000),unmap_op(kLow+0x10000,0x10000),
     map_op(kLow+0x20000,0x20000,kImported,0x10000)};
 D3DKMT_UPDATEGPUVIRTUALADDRESS u{};u.hDevice=1;u.hContext=context.hContext;u.hFenceObject=45;u.NumOperations=3;
 u.Operations=ops;u.FenceValue=5;
 assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && updates==1 && !lent);
 assert(last_update.NumOperations==3 && last_update.Operations==ops && last_update.FenceValue==5);
 assert(ops[0].MapProtect.DriverProtection==1); // the ICD's value reaches the runtime as written
 // Every refusal is made before the callback and leaves nothing held.
 auto refused=[&]{const int32_t status=call(BC250_HOST_UpdateGpuVirtualAddress,&u);return status<0 && updates==1 && !lent;};
 u.NumOperations=0;assert(refused());u.NumOperations=3;
 u.Operations=nullptr;assert(refused());u.Operations=ops;
 u.Reserved0=1;assert(refused());u.Reserved0=0;
 u.Reserved1=1;assert(refused());u.Reserved1=0;
 u.FenceValue=0;assert(refused());u.FenceValue=UINT64_MAX-1;assert(refused());u.FenceValue=6;
 u.Flags.DoNotWait=1;assert(refused());u.Flags.Value=0;
 u.hFenceObject=46;assert(refused());u.hFenceObject=45;
 u.hContext=0x80000077u;assert(refused());u.hContext=context.hContext;
 auto with=[&](const D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION& op){const auto saved=ops[1];ops[1]=op;const bool r=refused();ops[1]=saved;return r;};
 D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION copy{};copy.OperationType=D3DDDI_UPDATEGPUVIRTUALADDRESS_COPY;assert(with(copy));
 assert(with(unmap_op(kLow+0x10001,0x10000)) && with(unmap_op(kLow+0x10000,0)) && with(unmap_op(kLow+0xff000,0x2000)));
 assert(with(unmap_op(high.BaseAddress,0x10000)));               // another reservation in the same call
 assert(with(unmap_op(own_va,0x1000)));                          // an ordinary mapping is not a reservation
 assert(with(map_op(kLow+0x10000,0x10000,0)) && with(map_op(kLow+0x10000,0x10000,999)) && with(map_op(kLow+0x10000,0x10000,kRetired)));
 assert(with(map_op(kLow+0x10000,0x3000,shared,0x2000)) && with(map_op(kLow+0x10000,0x2000,shared,0x3000)));
 auto bad=map_op(kLow+0x10000,0x10000,shared);bad.MapProtect.Protection.Zero=1;assert(with(bad));
 bad=map_op(kLow+0x10000,0x10000,shared);bad.MapProtect.AllocationOffsetInBytes=1;assert(with(bad));
 bad=unmap_op(kLow+0x10000,0x10000);bad.Unmap.Protection.Write=1;assert(with(bad));
 bad=unmap_op(kLow+0x10000,0x10000);bad.Unmap.Protection.Zero=0;bad.Unmap.Protection.NoAccess=1;
 ops[1]=bad;assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && updates==2 && !lent);
 // A part of 0 is the whole extent; a plain MAP carries no protection.
 ops[0]=map_op(kLow,0x10000,loose);ops[0].OperationType=D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP;
 ops[0].Map={kLow,0x10000,loose,0,0};
 assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && updates==3);

 // A call that re-enters the bridge from inside the callback cannot take away what it names.
 reentered=&bridge;reentered_backing=loose;reentered_token=context.hContext;reentered_base=kLow;reentered_bytes=r.Size;
 inside=reenter;assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && updates==4 && refused_inside==4 && !lent);
 // A failed callback returns everything it held and erases nothing.
 refused_inside=0;update_result=E_FAIL;
 assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)<0 && updates==5 && refused_inside==4 && !lent && !bridge.lost());
 inside=nullptr;update_result=S_OK;assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && updates==6);

 // An application queue's context goes to the queue's owner with the same holds.
 D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION one=map_op(kLow,0x10000,kImported);
 u.hContext=7;u.NumOperations=1;u.Operations=&one;
 assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)==0 && queue_updates==1 && updates==6 && !lent);

 // Free: by the exact extent of its owner. A failed callback keeps the record for the retry.
 assert(call(BC250_HOST_DESTROY_PAGING,&paging)<0);
 release.BaseAddress=kLow;release.Size=r.Size-65536;assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && !frees);
 release.Size=r.Size;free_result=E_FAIL;assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && frees==1);
 // BD-201: a refused free loses the reservation as it loses an allocation's mapping, and the loss covers
 // everything the ICD placed inside it. The range is counted once; no view and no update may be placed in it
 // any more, and neither reaches the runtime; the bridge never reserves that fixed range again either.
 assert(bridge.lost_va_ranges()==1 && bridge.lost_va_bytes()==r.Size);
 {const unsigned before=maps;zero.BaseAddress=kLow+65536;
  assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0 && maps==before);}
 {const unsigned before=updates;u.hContext=context.hContext;u.NumOperations=1;u.Operations=&one;
  assert(call(BC250_HOST_UpdateGpuVirtualAddress,&u)<0 && updates==before);}
 {const unsigned before=reserves;D3DDDI_RESERVEGPUVIRTUALADDRESS same{};
  same.BaseAddress=kLow;same.Size=r.Size;
  assert(call(BC250_HOST_ReserveGpuVirtualAddress,&same)<0 && reserves==before);}
 // The retry of exactly that extent is the one way back, and it takes the loss with the range: no destroy
 // takes a reservation, so that retry is always admitted.
 free_result=S_OK;assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)==0 && frees==2);
 assert(bridge.lost_va_ranges()==1 && bridge.lost_va_bytes()==r.Size);   // the event stays counted
 assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && frees==2);
 zero.BaseAddress=kLow+65536;assert(call(BC250_HOST_MapGpuVirtualAddress,&zero)<0); // the range is gone
 // BD-201: the shared backing still has its own mapping, and the destroy takes it. The API-allocated range
 // goes with the deferred destruction, so the ICD no longer frees it first; the free-then-destroy order of
 // a reserved range stays admitted and is checked in hosted-dispatch-test.cpp.
 destroy.phAllocationList=&shared;assert(call(BC250_HOST_DestroyAllocation2,&destroy)==0 && deallocations==2);
 // That range is not the bridge's to free any more. The views of this backing inside the surviving
 // reservation are not unmapped by the destroy either: those PTEs live in a range the ICD reserved, which no
 // allocation destroy frees, and Vulkan requires the application to unbind sparse memory first.
 release.BaseAddress=own_va;release.Size=8*4096;assert(call(BC250_HOST_FreeGpuVirtualAddress,&release)<0 && frees==2);
 destroy.phAllocationList=&loose;assert(call(BC250_HOST_DestroyAllocation2,&destroy)==0 && deallocations==3);
 // One reservation is left: it is counted at the end.
 assert(call(BC250_HOST_DESTROY_PAGING,&paging)<0 && !bridge.lost() && !errors);
 assert(bridge.discard_metadata()==4); // reservation, context, fence, paging queue

 // An ordinary mapping placed by the runtime outside the limits that were asked for: past the maximum,
 // below the minimum, and with its end past the maximum.
 auto removed_by_map=[&](UINT64 answer){
  HostedDispatch other(domain,{device_handle},um,kt,hooks);const unsigned before=errors;
  bc250_host_paging p{};assert(HostedDispatch::dispatch(&other,BC250_HOST_CREATE_PAGING,&p)==0);
  D3DDDI_ALLOCATIONINFO2 i{};unsigned data=1;i.pPrivateDriverData=&data;i.PrivateDriverDataSize=sizeof(data);
  D3DKMT_CREATEALLOCATION c{};c.NumAllocations=1;c.pAllocationInfo2=&i;
  assert(HostedDispatch::dispatch(&other,BC250_HOST_CreateAllocation2,&c)==0);
  D3DDDI_MAPGPUVIRTUALADDRESS a{};a.hPagingQueue=9;a.hAllocation=i.hAllocation;a.SizeInPages=2;
  a.MinimumAddress=UINT64_C(0x400000000);a.MaximumAddress=UINT64_C(0x400010000);map_answer=answer;
  const bool refused=HostedDispatch::dispatch(&other,BC250_HOST_MapGpuVirtualAddress,&a)<0;map_answer=0;
  const bool lost=refused && other.lost() && errors==before+1;other.discard_metadata();return lost;
 };
 {   // the same request answered inside its limits is an ordinary mapping
  HostedDispatch other(domain,{device_handle},um,kt,hooks);
  bc250_host_paging p{};assert(HostedDispatch::dispatch(&other,BC250_HOST_CREATE_PAGING,&p)==0);
  D3DDDI_ALLOCATIONINFO2 i{};unsigned data=1;i.pPrivateDriverData=&data;i.PrivateDriverDataSize=sizeof(data);
  D3DKMT_CREATEALLOCATION c{};c.NumAllocations=1;c.pAllocationInfo2=&i;
  assert(HostedDispatch::dispatch(&other,BC250_HOST_CreateAllocation2,&c)==0);
  D3DDDI_MAPGPUVIRTUALADDRESS a{};a.hPagingQueue=9;a.hAllocation=i.hAllocation;a.SizeInPages=2;
  a.MinimumAddress=UINT64_C(0x400000000);a.MaximumAddress=UINT64_C(0x400010000);map_answer=UINT64_C(0x40000e000);
  assert(HostedDispatch::dispatch(&other,BC250_HOST_MapGpuVirtualAddress,&a)==0x103 && !other.lost());map_answer=0;
  other.discard_metadata();
 }
 // Answers of the runtime that would give one extent two owners remove the device.
 auto removed_by=[&](void (*arrange)(HostedDispatch&)){
  HostedDispatch other(domain,{device_handle},um,kt,hooks);const unsigned before=errors;
  bc250_host_paging p{};assert(HostedDispatch::dispatch(&other,BC250_HOST_CREATE_PAGING,&p)==0);
  D3DDDI_RESERVEGPUVIRTUALADDRESS first{};first.Size=0x100000;first.MinimumAddress=kLow;first.MaximumAddress=kHigh;
  reserve_answer=kLow;assert(HostedDispatch::dispatch(&other,BC250_HOST_ReserveGpuVirtualAddress,&first)==0);
  arrange(other);reserve_answer=0;map_answer=0;
  const bool lost=other.lost() && errors==before+1;other.discard_metadata();return lost;
 };
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_RESERVEGPUVIRTUALADDRESS a{};a.Size=0x100000;reserve_answer=kLow+0x80000; // not on the granule, inside the first
  assert(HostedDispatch::dispatch(&b,BC250_HOST_ReserveGpuVirtualAddress,&a)<0);}));
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_RESERVEGPUVIRTUALADDRESS a{};a.Size=0x100000;reserve_answer=kLow+0x10000; // overlaps the first
  assert(HostedDispatch::dispatch(&b,BC250_HOST_ReserveGpuVirtualAddress,&a)<0);}));
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_RESERVEGPUVIRTUALADDRESS a{};a.Size=0x100000;a.MinimumAddress=kLow;a.MaximumAddress=kLow+0x200000;
  reserve_answer=kLow+0x200000; // ends past the maximum
  assert(HostedDispatch::dispatch(&b,BC250_HOST_ReserveGpuVirtualAddress,&a)<0);}));
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_RESERVEGPUVIRTUALADDRESS a{};a.Size=0x100000;a.BaseAddress=kLow+0x1000000;reserve_answer=kLow+0x2000000;
  assert(HostedDispatch::dispatch(&b,BC250_HOST_ReserveGpuVirtualAddress,&a)<0);})); // a fixed base moved
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_MAPGPUVIRTUALADDRESS a{};a.hPagingQueue=9;a.BaseAddress=kLow;a.SizeInPages=1;a.Protection.Zero=1;map_answer=kLow+4096;
  assert(HostedDispatch::dispatch(&b,BC250_HOST_MapGpuVirtualAddress,&a)<0);})); // a view moved
 assert(removed_by([](HostedDispatch& b){
  D3DDDI_ALLOCATIONINFO2 i{};unsigned data=1;i.pPrivateDriverData=&data;i.PrivateDriverDataSize=sizeof(data);
  D3DKMT_CREATEALLOCATION c{};c.NumAllocations=1;c.pAllocationInfo2=&i;
  assert(HostedDispatch::dispatch(&b,BC250_HOST_CreateAllocation2,&c)==0);
  D3DDDI_MAPGPUVIRTUALADDRESS a{};a.hPagingQueue=9;a.hAllocation=i.hAllocation;a.SizeInPages=1;map_answer=kLow+0x1000;
  assert(HostedDispatch::dispatch(&b,BC250_HOST_MapGpuVirtualAddress,&a)<0);})); // placed inside a reservation
 for(const UINT64 answer:{UINT64_C(0x500000000),UINT64_C(0x3ffff0000),UINT64_C(0x40000f000)})assert(removed_by_map(answer));
 test_avl_reservation_stress(domain,um,kt,hooks);
 std::puts("PASS hosted sparse: reserve and its answers, zero and backed views, shared backing with its own mapping, "
           "free by exact extent with the retry of a lost reservation (no view, update or fixed reserve inside it), "
           "update admission, holds across reentry and failure, queue route, closure count, 4096-node AVL stress");
}
