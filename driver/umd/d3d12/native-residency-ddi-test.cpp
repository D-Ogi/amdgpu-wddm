// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "native-residency-ddi.h"
#include "device-state.h"
#include "engine-ddi/engine-ddi.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
// BD-312: allocation failures inside the offer and reclaim slots. While fail_after is not negative, the allocation
// after fail_after more allocations throws std::bad_alloc, once. news counts every allocation of this test program.
namespace alloc_fault {std::atomic<long> fail_after{-1};std::atomic<unsigned> news{0};}
_Ret_notnull_ _Post_writable_byte_size_(size) void* operator new(std::size_t size){
 alloc_fault::news.fetch_add(1);
 const long left=alloc_fault::fail_after.load();
 if(left==0){alloc_fault::fail_after.store(-1);throw std::bad_alloc();}
 if(left>0)alloc_fault::fail_after.store(left-1);
 if(void* p=std::malloc(size?size:1))return p;
 throw std::bad_alloc();
}
void operator delete(void* p) noexcept{std::free(p);}
void operator delete(void* p,std::size_t) noexcept{std::free(p);}
namespace {
struct Fixture {native12::Device device;unsigned resolved{},makes{},evicts{},errors{};unsigned expected_resolved{};HRESULT status{S_OK};UINT64 fence{42};
 // BD-052: what the heap imports were told, and the allocation list of the last notice.
 unsigned noted_resident{},noted_evicted{},noted_count{};D3DKMT_HANDLE noted[4]{};};
Fixture* fixture=nullptr;
HRESULT resolve(void* user,D3D12DDI_HANDLE_AND_TYPE object,D3DKMT_HANDLE* allocation) noexcept{
 auto f=static_cast<Fixture*>(user);++f->resolved;*allocation=0;
 switch(reinterpret_cast<UINT_PTR>(object.Handle)){
 case 1:case 2:*allocation=7;return S_OK;
 case 3:*allocation=9;return S_OK;
 case 4:return S_FALSE;
 case 6:return S_OK;
 default:return E_INVALIDARG;
 }
}
HRESULT APIENTRY make(D3D12DDI_HRTDEVICE rt,D3D12DDI_HRTPAGINGQUEUE paging,D3DDDI_MAKERESIDENT* args){
 auto f=static_cast<Fixture*>(rt.handle);assert(f->resolved==f->expected_resolved);
 assert(paging.handle==reinterpret_cast<HANDLE>(UINT64_C(0x100009876)) && args->hPagingQueue==0);
 assert(args->NumAllocations==2 && args->AllocationList[0]==7 && args->AllocationList[1]==9 && args->Flags.CantTrimFurther);
 ++f->makes;args->PagingFenceValue=f->fence;return f->status;
}
HRESULT APIENTRY evict(D3D12DDI_HRTDEVICE rt,const D3DDDICB_EVICT* args){
 auto f=static_cast<Fixture*>(rt.handle);assert(f->resolved==f->expected_resolved);
 assert(args->NumAllocations==2 && args->AllocationList[0]==7 && args->AllocationList[1]==9 && args->Flags.NotWrittenTo);
 ++f->evicts;return f->status;
}
void initialize(Fixture& f){
 f.device.runtime.handle=&f;f.device.callbacks.pfnMakeResidentCb=make;f.device.callbacks.pfnEvictCb=evict;
 f.device.callbacks.pfnSetErrorCb=[](D3D12DDI_HRTDEVICE rt,HRESULT hr){auto p=static_cast<Fixture*>(rt.handle);assert(hr==D3DDDIERR_DEVICEREMOVED);++p->errors;};
}
D3D12DDI_HANDLE_AND_TYPE object(UINT_PTR id){return {reinterpret_cast<void*>(id),D3D12DDI_HT_HEAP};}
}
// Link-only substitutes: exercise the production typed wrapper with the same
// controlled resolver; no engine objects or GPU driver are loaded by this test.
namespace native12 {engine_ddi::DeviceContext* engine_context(Device& d) noexcept{return reinterpret_cast<engine_ddi::DeviceContext*>(d.runtime.handle);}
// BD-052: the seam the residency DDIs use to tell this device's heap imports what the runtime has just
// done. Here it only records the notice and the handles it carried.
void note(const D3DKMT_HANDLE* allocations,unsigned count) noexcept {
 fixture->noted_count=count;
 for(unsigned i=0;i<count && i<4;++i)fixture->noted[i]=allocations[i];
}
void engine_note_runtime_residency(Device&,const D3DKMT_HANDLE* a,unsigned c) noexcept{++fixture->noted_resident;note(a,c);}
void engine_note_runtime_eviction(Device&,const D3DKMT_HANDLE* a,unsigned c) noexcept{++fixture->noted_evicted;note(a,c);}}
// BD-312: OfferResources and ReclaimResources against a model of the kernel's offer list. The model refuses the offer
// of allocation 11 (a heap locked for a CPU mapping) and of any list that holds it, discards what discard names, and
// fails every reclaim of an allocation it does not hold offered: a reclaim the driver must not make.
namespace bd312 {
struct Kernel {
 native12::Device device;
 std::vector<D3DKMT_HANDLE> held;                         // offered in the kernel
 std::vector<D3DKMT_HANDLE> discard;                      // discarded on reclaim
 std::vector<D3DKMT_HANDLE> last;                         // the list of the last callback
 unsigned offers{},reclaims{},errors{},bad{};
 unsigned remove_at{0};                                   // the offer callback with this number reports a removed device
 D3DDDI_OFFER_PRIORITY priority{};
 HRESULT offer_status{S_OK},reclaim_status{S_OK};UINT64 reclaim_fence{0};
 // Allocations of a measured DDI call: inside the kernel callbacks, and the count when the first callback started.
 unsigned in_callbacks{};long first_callback{-1};
 bool contains(D3DKMT_HANDLE a) const {return std::find(held.begin(),held.end(),a)!=held.end();}
};
// The model's own allocations are no failure point of the driver: a callback turns the fault off and counts them apart.
class InCallback final {
 Kernel& k_;unsigned start_;
public:
 explicit InCallback(Kernel& k):k_(k),start_(alloc_fault::news.load()){
  alloc_fault::fail_after.store(-1);if(k_.first_callback<0)k_.first_callback=static_cast<long>(start_);}
 ~InCallback(){k_.in_callbacks+=alloc_fault::news.load()-start_;}
 InCallback(const InCallback&)=delete;InCallback& operator=(const InCallback&)=delete;
};
void measure(Kernel& k,long fail_after=-1){k.in_callbacks=0;k.first_callback=-1;alloc_fault::news.store(0);alloc_fault::fail_after.store(fail_after);}
// The driver's allocations of the measured call after its first kernel callback. An allocation there could fail
// after the kernel took an offer, and the driver would lose the record of it.
long after_first_callback(const Kernel& k){
 alloc_fault::fail_after.store(-1);
 const long driver=static_cast<long>(alloc_fault::news.load()-k.in_callbacks);
 return k.first_callback<0 ? 0 : driver-k.first_callback;
}
Kernel* kernel=nullptr;
constexpr D3DKMT_HANDLE kLocked=11;
const D3D12DDI_HRTPAGINGQUEUE kQueue{reinterpret_cast<HANDLE>(UINT64_C(0x100004321))};
HRESULT resolve(void*,D3D12DDI_HANDLE_AND_TYPE object,D3DKMT_HANDLE* allocation) noexcept{
 *allocation=0;
 switch(reinterpret_cast<UINT_PTR>(object.Handle)){
 case 1:case 2:*allocation=7;return S_OK;                // a placed resource and its heap share one allocation
 case 3:*allocation=9;return S_OK;
 case 4:return S_FALSE;                                   // descriptor heap, query heap, reserved resource
 case 10:*allocation=kLocked;return S_OK;
 case 12:*allocation=13;return S_OK;
 default:return E_INVALIDARG;
 }
}
HRESULT APIENTRY offer(D3D12DDI_HRTDEVICE rt,const D3D12DDICB_OFFERALLOCATIONS* args){
 auto k=static_cast<Kernel*>(rt.handle);InCallback counted(*k);++k->offers;k->priority=args->Priority;
 k->last.assign(args->HandleList,args->HandleList+args->NumAllocations);
 if(k->remove_at && k->offers==k->remove_at)return D3DDDIERR_DEVICEREMOVED;
 if(k->offer_status!=S_OK)return k->offer_status;
 for(UINT i=0;i<args->NumAllocations;++i){
  if(args->HandleList[i]==kLocked)return E_INVALIDARG;
  if(!args->HandleList[i] || k->contains(args->HandleList[i]))++k->bad;  // zero or offered twice
 }
 k->held.insert(k->held.end(),args->HandleList,args->HandleList+args->NumAllocations);
 return S_OK;
}
HRESULT APIENTRY reclaim(D3D12DDI_HRTDEVICE rt,D3D12DDI_HRTPAGINGQUEUE queue,D3D12DDICB_RECLAIMALLOCATIONS2* args){
 auto k=static_cast<Kernel*>(rt.handle);InCallback counted(*k);++k->reclaims;
 k->last.assign(args->HandleList,args->HandleList+args->NumAllocations);
 if(!args->pDiscarded){++k->bad;return E_INVALIDARG;}
 if(queue.handle!=kQueue.handle)++k->bad;
 for(UINT i=0;i<args->NumAllocations;++i)if(!k->contains(args->HandleList[i]))++k->bad;
 args->PagingFenceValue=k->reclaim_fence;
 if(k->reclaim_status!=S_OK && k->reclaim_status!=E_PENDING)return k->reclaim_status;
 for(UINT i=0;i<args->NumAllocations;++i){
  const auto a=args->HandleList[i];
  args->pDiscarded[i]=std::find(k->discard.begin(),k->discard.end(),a)!=k->discard.end();
  k->held.erase(std::remove(k->held.begin(),k->held.end(),a),k->held.end());
 }
 return k->reclaim_status;
}
void initialize(Kernel& k){
 k.device.runtime.handle=&k;
 k.device.callbacks.pfnOfferAllocationsCb=offer;k.device.callbacks.pfnReclaimAllocations2Cb=reclaim;
 k.device.callbacks.pfnSetErrorCb=[](D3D12DDI_HRTDEVICE rt,HRESULT hr){
  auto p=static_cast<Kernel*>(rt.handle);assert(p->device.lost.load() && hr==D3DDDIERR_DEVICEREMOVED);++p->errors;};
}
struct Reclaim {
 D3D12DDI_HRTPAGINGQUEUE queue=kQueue;UINT64 fence=777;std::vector<BOOL> discarded;D3D12DDIARG_RECLAIMRESOURCES_0001 args{};
 explicit Reclaim(std::vector<D3D12DDI_HANDLE_AND_TYPE>& objects):discarded(objects.size(),TRUE){
  args.NumAdapters=1;args.pRTPagingQueue=&queue;args.NumObjects=static_cast<UINT>(objects.size());
  args.pObjects=objects.data();args.pDiscarded=discarded.data();args.pPagingFenceValue=&fence;args.WaitMask=5;
 }
};
HRESULT offer_objects(Kernel& k,std::vector<D3D12DDI_HANDLE_AND_TYPE> objects,D3DDDI_OFFER_PRIORITY priority=D3DDDI_OFFER_PRIORITY_NORMAL){
 D3D12DDIARG_OFFERRESOURCES args{};args.NumObjects=static_cast<UINT>(objects.size());args.pObjects=objects.data();args.Priority=priority;
 return native12::native_residency_offer(k.device,&args,resolve,nullptr);
}
std::vector<D3DKMT_HANDLE> offered(Kernel& k){return k.device.offered;}
// The cases below have functions of their own: each Kernel model holds a Device, and in run() they pass the
// /analyze stack limit (C6262).
void removal_in_retry(){
 using V=std::vector<D3DKMT_HANDLE>;
 // A removed device in the middle of the per-allocation retry: the batch {7,9,11} is refused (11 is locked), 7 alone
 // is taken, the offer of 9 alone reports a removed device. The slot answers D3DDDIERR_DEVICEREMOVED and asks for
 // nothing more (11 is never offered). What the kernel took stays on the sorted offered list, so the driver's list is
 // the kernel's, and a later reclaim gives back exactly that.
 Kernel k;initialize(k);
 assert(offer_objects(k,{object(12)})==S_OK && offered(k)==V({13}) && k.offers==1);
 k.remove_at=4;
 assert(offer_objects(k,{object(10),object(3),object(1)})==D3DDDIERR_DEVICEREMOVED);
 assert(k.offers==4 && k.last==V({9}) && offered(k)==V({7,13}));
 auto held=k.held;std::sort(held.begin(),held.end());assert(held==offered(k));
 std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1),object(3),object(10),object(12)};Reclaim r(objects);
 assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==S_OK);
 assert(k.last==V({7,13}) && offered(k).empty() && k.held.empty() && !k.bad);
}
void reclaim_allocation_failures(){
 using V=std::vector<D3DKMT_HANDLE>;
 // Allocation failures. Each allocation that ReclaimResources makes before its kernel callback is a failure point;
 // a failure there (std::bad_alloc) reclaims nothing and answers E_OUTOFMEMORY, as a kernel E_OUTOFMEMORY does:
 // the allocations stay offered, the device stays, no wait and no discard go to the runtime, the kernel is not
 // called. After the callback the slot allocates nothing. A later reclaim takes the allocations.
 std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1),object(3)};
 long points=0;
 {
  Kernel c;initialize(c);
  assert(offer_objects(c,{object(1),object(3)})==S_OK);
  Reclaim r(objects);
  measure(c);
  assert(native12::native_residency_reclaim(c.device,&r.args,resolve,nullptr)==S_OK);
  points=c.first_callback;
  assert(after_first_callback(c)==0 && c.reclaims==1 && offered(c).empty());
 }
 assert(points>=3);                                     // the object map, the reclaim list, the discarded flags
 Kernel k;initialize(k);
 assert(offer_objects(k,{object(1),object(3)})==S_OK);
 for(long n=0;n<points;++n){
  Reclaim r(objects);
  measure(k,n);
  const HRESULT hr=native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr);
  alloc_fault::fail_after.store(-1);
  assert(hr==E_OUTOFMEMORY && !k.reclaims && offered(k)==V({7,9}) && !k.device.lost && !k.errors);
  assert(!r.args.WaitMask && !r.fence && r.discarded==std::vector<BOOL>({FALSE,FALSE}));
 }
 Reclaim s(objects);
 assert(native12::native_residency_reclaim(k.device,&s.args,resolve,nullptr)==S_OK && k.reclaims==1 && offered(k).empty());
 assert(!k.bad);
}
void offer_allocation_failures(){
 using V=std::vector<D3DKMT_HANDLE>;
 // The same for OfferResources: a failure before the kernel callback offers nothing and still answers S_OK (an offer
 // is a permission, never an obligation). On the per-allocation retry the slot allocates nothing after its first
 // callback, so an allocation the kernel took cannot miss the offered list.
 long points=0;
 std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1),object(3)};
 {
  Kernel c;initialize(c);
  D3D12DDIARG_OFFERRESOURCES args{};args.NumObjects=2;args.pObjects=objects.data();args.Priority=D3DDDI_OFFER_PRIORITY_NORMAL;
  measure(c);
  assert(native12::native_residency_offer(c.device,&args,resolve,nullptr)==S_OK);
  points=c.first_callback;
  assert(after_first_callback(c)==0 && c.offers==1 && offered(c)==V({7,9}));
 }
 assert(points>=2);                                     // the object map, the room on the offered list
 Kernel k;initialize(k);
 for(long n=0;n<points;++n){
  D3D12DDIARG_OFFERRESOURCES args{};args.NumObjects=2;args.pObjects=objects.data();args.Priority=D3DDDI_OFFER_PRIORITY_NORMAL;
  measure(k,n);
  const HRESULT hr=native12::native_residency_offer(k.device,&args,resolve,nullptr);
  alloc_fault::fail_after.store(-1);
  assert(hr==S_OK && !k.offers && offered(k).empty() && k.held.empty() && !k.device.lost && !k.errors);
 }
 Kernel j;initialize(j);
 std::vector<D3D12DDI_HANDLE_AND_TYPE> locked{object(10),object(1),object(12)};
 D3D12DDIARG_OFFERRESOURCES args{};args.NumObjects=3;args.pObjects=locked.data();args.Priority=D3DDDI_OFFER_PRIORITY_NORMAL;
 measure(j);
 assert(native12::native_residency_offer(j.device,&args,resolve,nullptr)==S_OK);
 assert(after_first_callback(j)==0 && j.offers==4 && offered(j)==V({7,13}) && !j.bad);
}
void run(){
 using V=std::vector<D3DKMT_HANDLE>;
 removal_in_retry();reclaim_allocation_failures();offer_allocation_failures();
 {
  // Offer: one callback for the deduplicated, sorted allocations; S_FALSE and refused objects are left out.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(3),object(1),object(4),object(2),object(3),object(5)},D3DDDI_OFFER_PRIORITY_HIGH)==S_OK);
  assert(k.offers==1 && k.last==V({7,9}) && k.priority==D3DDDI_OFFER_PRIORITY_HIGH && offered(k)==V({7,9}));
  // Offered again before a reclaim: the kernel takes each offer once, so no callback.
  assert(offer_objects(k,{object(1),object(3)})==S_OK && k.offers==1);
  // Reclaim: one callback on the runtime's paging queue, discarded mapped back to every object of that allocation.
  k.discard={9};
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(3),object(1),object(4),object(2),object(5)};Reclaim r(objects);
  assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==S_OK);
  assert(k.reclaims==1 && k.last==V({7,9}) && offered(k).empty() && k.held.empty());
  assert(r.discarded==std::vector<BOOL>({TRUE,FALSE,FALSE,FALSE,FALSE}) && !r.fence && !r.args.WaitMask);
  // Reclaimed already: nothing to give back, nothing discarded, no callback.
  Reclaim again(objects);
  assert(native12::native_residency_reclaim(k.device,&again.args,resolve,nullptr)==S_OK && k.reclaims==1);
  assert(again.discarded==std::vector<BOOL>(5,FALSE) && !again.fence && !again.args.WaitMask);
  assert(!k.device.lost && !k.errors && !k.bad);
 }
 {
  // A locked allocation: the batch is refused, each allocation is offered alone, the locked one stays the
  // application's. Its object reclaims as not discarded, and the kernel is never asked for it.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(10),object(1),object(12)})==S_OK);
  assert(k.offers==4 && offered(k)==V({7,13}) && k.held==V({7,13}));
  k.discard={7,kLocked};
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(10),object(2),object(12)};Reclaim r(objects);
  assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==S_OK);
  assert(k.last==V({7,13}) && r.discarded==std::vector<BOOL>({FALSE,TRUE,FALSE}) && offered(k).empty());
  assert(!k.device.lost && !k.errors && !k.bad);
 }
 {
  // A pending page-in: E_PENDING with the paging fence of adapter 0 and its bit in WaitMask.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(1)})==S_OK);
  k.reclaim_status=E_PENDING;k.reclaim_fence=55;
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1)};Reclaim r(objects);
  assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==E_PENDING);
  assert(r.fence==55 && r.args.WaitMask==1 && r.discarded[0]==FALSE && offered(k).empty());
  // S_OK with a fence value carries no wait: WaitMask is valid only with E_PENDING.
  assert(offer_objects(k,{object(1)})==S_OK);
  k.reclaim_status=S_OK;k.reclaim_fence=66;Reclaim s(objects);
  assert(native12::native_residency_reclaim(k.device,&s.args,resolve,nullptr)==S_OK && !s.fence && !s.args.WaitMask);
  assert(!k.device.lost && !k.errors && !k.bad);
 }
 {
  // E_OUTOFMEMORY reclaims nothing: the allocation stays offered, the device stays, and a later reclaim takes it.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(1)})==S_OK);
  k.reclaim_status=E_OUTOFMEMORY;
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1)};Reclaim r(objects);
  assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==E_OUTOFMEMORY);
  assert(offered(k)==V({7}) && !k.device.lost && !k.errors && !r.args.WaitMask);
  k.reclaim_status=S_OK;Reclaim s(objects);
  assert(native12::native_residency_reclaim(k.device,&s.args,resolve,nullptr)==S_OK && offered(k).empty() && k.reclaims==2);
  assert(!k.bad);
 }
 {
  // Negative control: any other reclaim failure, and E_PENDING without a valid fence (0, or UINT64_MAX, which no
  // paging fence reaches), leave allocations the application now uses in an unknown state. The device is removed
  // and the DDI answers D3DDDIERR_DEVICEREMOVED; no wait goes to the runtime.
  for(const auto mode:{0,1,2}){
   Kernel k;initialize(k);
   assert(offer_objects(k,{object(1)})==S_OK);
   k.reclaim_status=mode?E_PENDING:E_FAIL;k.reclaim_fence=mode==2?UINT64_MAX:0;
   std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1)};Reclaim r(objects);
   assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==D3DDDIERR_DEVICEREMOVED);
   assert(k.device.lost && k.errors==1 && !r.args.WaitMask && !r.fence && r.discarded[0]==FALSE);
   // Removed: both slots answer D3DDDIERR_DEVICEREMOVED and call nothing.
   const auto offers=k.offers,reclaims=k.reclaims;
   assert(offer_objects(k,{object(3)})==D3DDDIERR_DEVICEREMOVED && k.offers==offers);
   Reclaim s(objects);
   assert(native12::native_residency_reclaim(k.device,&s.args,resolve,nullptr)==D3DDDIERR_DEVICEREMOVED);
   assert(k.reclaims==reclaims && s.discarded[0]==FALSE && !s.args.WaitMask && k.errors==1);
  }
 }
 {
  // Negative control: an offer the kernel answers with a removed device returns D3DDDIERR_DEVICEREMOVED; an offer
  // refused for every allocation is still S_OK, with nothing offered.
  Kernel k;initialize(k);
  k.offer_status=D3DDDIERR_DEVICEREMOVED;
  assert(offer_objects(k,{object(1),object(3)})==D3DDDIERR_DEVICEREMOVED && k.offers==1 && offered(k).empty());
  Kernel j;initialize(j);
  j.offer_status=E_INVALIDARG;
  assert(offer_objects(j,{object(1),object(3)})==S_OK && j.offers==3 && offered(j).empty() && !j.device.lost && !j.errors);
 }
 {
  // Negative control: without either kernel callback nothing is offered, and the slot still succeeds.
  for(const auto which:{0,1}){
   Kernel k;initialize(k);
   if(which)k.device.callbacks.pfnReclaimAllocations2Cb=nullptr;else k.device.callbacks.pfnOfferAllocationsCb=nullptr;
   assert(offer_objects(k,{object(1),object(3)})==S_OK && !k.offers && offered(k).empty() && !k.device.lost);
  }
 }
 {
  // Negative control: a malformed reclaim touches no array it was not given and calls nothing.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(1)})==S_OK);
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1)};
  Reclaim two(objects);two.args.NumAdapters=2;
  assert(native12::native_residency_reclaim(k.device,&two.args,resolve,nullptr)==E_INVALIDARG && !two.args.WaitMask);
  assert(two.fence==777 && two.discarded[0]==TRUE);
  Reclaim no_queue(objects);no_queue.args.pRTPagingQueue=nullptr;
  assert(native12::native_residency_reclaim(k.device,&no_queue.args,resolve,nullptr)==E_INVALIDARG);
  Reclaim no_out(objects);no_out.args.pDiscarded=nullptr;
  assert(native12::native_residency_reclaim(k.device,&no_out.args,resolve,nullptr)==E_INVALIDARG);
  assert(native12::native_residency_reclaim(k.device,nullptr,resolve,nullptr)==E_INVALIDARG);
  assert(native12::native_residency_offer(k.device,nullptr,resolve,nullptr)==E_INVALIDARG);
  assert(!k.reclaims && offered(k)==V({7}) && !k.device.lost && !k.errors);
 }
 {
  // A released allocation leaves the offered list (heap-import.cpp, release_owned): a later allocation with the same
  // handle value is not reclaimed as offered.
  Kernel k;initialize(k);
  assert(offer_objects(k,{object(1),object(3)})==S_OK && offered(k)==V({7,9}));
  native12::forget_offered(k.device,7);native12::forget_offered(k.device,0);native12::forget_offered(k.device,1234);
  assert(offered(k)==V({9}));
  k.held={9};
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(1),object(3)};Reclaim r(objects);
  assert(native12::native_residency_reclaim(k.device,&r.args,resolve,nullptr)==S_OK && k.last==V({9}) && !k.bad);
 }
 {
  // The installed table slots, through the production wrappers.
  D3D12DDI_DEVICE_FUNCS_CORE_0088 table{};native12::install_native_residency_entries(table);
  if(table.pfnOfferResources!=native12::native_offer_resources || table.pfnReclaimResources!=native12::native_reclaim_resources ||
     !table.pfnOfferResources || !table.pfnReclaimResources){std::puts("FAIL: offer/reclaim slots not installed");std::exit(1);}
  Kernel k;initialize(k);kernel=&k;
  std::vector<D3D12DDI_HANDLE_AND_TYPE> objects{object(3)};
  D3D12DDIARG_OFFERRESOURCES args{};args.NumObjects=1;args.pObjects=objects.data();args.Priority=D3DDDI_OFFER_PRIORITY_LOW;
  assert(table.pfnOfferResources({&k.device},&args)==S_OK && offered(k)==V({9}) && k.priority==D3DDDI_OFFER_PRIORITY_LOW);
  Reclaim r(objects);
  assert(table.pfnReclaimResources({&k.device},&r.args)==S_OK && offered(k).empty() && r.discarded[0]==FALSE);
  assert(table.pfnOfferResources({},&args)==E_INVALIDARG);
  Reclaim null_device(objects);
  assert(table.pfnReclaimResources({},&null_device.args)==E_INVALIDARG && !null_device.args.WaitMask && !null_device.fence);
  assert(!k.device.lost && !k.errors && !k.bad);
  kernel=nullptr;
 }
}
}
namespace d91 {
struct State {
 native12::Device device;
 unsigned calls{},errors{};
 HRESULT hr{S_OK};
 engine_ddi::ObjectDebugAllocationInfo info{};
};
State* active=nullptr;
void init(State& s){
 s.device.runtime.handle=&s;
 s.device.callbacks.pfnSetErrorCb=[](D3D10DDI_HRTDEVICE rt,HRESULT){++static_cast<State*>(rt.handle)->errors;};
}
HRESULT resolve(void* cookie,D3D12DDI_HANDLE_AND_TYPE object,engine_ddi::ObjectDebugAllocationInfo* out) noexcept {
 auto* s=static_cast<State*>(cookie);
 if(!s || !out)return E_INVALIDARG;
 ++s->calls;
 (void)object;
 *out=s->info;
 return s->hr;
}
template<class T> bool bytes_equal(const T& a,const T& b){return std::memcmp(&a,&b,sizeof(T))==0;}
void run(){
 D3D12DDI_DEVICE_FUNCS_CORE_0088 table{};native12::install_native_residency_entries(table);
 if(table.pfnGetDebugAllocationInfo!=native12::native_get_debug_allocation_info || !table.pfnGetDebugAllocationInfo){
  std::puts("FAIL: GetDebugAllocationInfo slot not installed");std::exit(1);
 }
 {
  // Two-pass query for an object with both VA and KMT, plus capacity 0 vs >= 1 and sentinel preservation.
  std::vector<State> st(1);State& s=st[0];init(s);
  s.info.va_count=1;s.info.va[0]={UINT64_C(0x100000000),UINT64_C(0x100040000)};
  s.info.kmt_count=1;s.info.kmt[0]={0x40000077u,0u,0,0x40000};
  const D3D12DDI_HANDLE_AND_TYPE obj{reinterpret_cast<void*>(UINT_PTR{1}),D3D12DDI_HT_0012_RESOURCE};
  const unsigned allocs_before=alloc_fault::news.load();
  // Pass 1: count query (null arrays).
  UINT va_n=0,kmt_n=0;
  native12::native_debug_allocation_info(s.device,obj,&va_n,nullptr,&kmt_n,nullptr,resolve,&s);
  assert(va_n==1 && kmt_n==1 && s.calls==1 && !s.errors && !s.device.lost);
  // Capacity 0 with non-null arrays: reports required count 1 without touching buffers.
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va[2]{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt[2]{};
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  const auto va_sentinel=va[0];const auto kmt_sentinel=kmt[0];
  va_n=0;kmt_n=0;
  native12::native_debug_allocation_info(s.device,obj,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==1 && kmt_n==1 && bytes_equal(va[0],va_sentinel) && bytes_equal(kmt[0],kmt_sentinel));
  // Pass 2: capacity >= 1 writes slot 0 only and leaves slot 1 untouched.
  va_n=2;kmt_n=2;
  native12::native_debug_allocation_info(s.device,obj,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==1 && kmt_n==1);
  assert(va[0].PhysicalAdapterIndex==0 && va[0].StartAddress==s.info.va[0].start && va[0].EndAddress==s.info.va[0].end);
  assert(kmt[0].PhysicalAdapterIndex==0 && kmt[0].hAllocation==s.info.kmt[0].allocation &&
         kmt[0].Offset==0 && kmt[0].Size==0x40000);
  assert(bytes_equal(va[1],va_sentinel) && bytes_equal(kmt[1],kmt_sentinel));
  // Mixed capacity: VA capacity 0, KMT capacity 1.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=0;kmt_n=1;
  native12::native_debug_allocation_info(s.device,obj,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==1 && kmt_n==1 && bytes_equal(va[0],va_sentinel) && kmt[0].hAllocation==s.info.kmt[0].allocation);
  // Mixed capacity: VA capacity 1, KMT capacity 0.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=1;kmt_n=0;
  native12::native_debug_allocation_info(s.device,obj,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==1 && kmt_n==1 && va[0].StartAddress==s.info.va[0].start && bytes_equal(kmt[0],kmt_sentinel));
  // Null count combinations: never dereferences the paired array.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  kmt_n=1;
  native12::native_debug_allocation_info(s.device,obj,nullptr,va,&kmt_n,kmt,resolve,&s);
  assert(kmt_n==1 && bytes_equal(va[0],va_sentinel) && kmt[0].hAllocation==s.info.kmt[0].allocation);
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=1;
  native12::native_debug_allocation_info(s.device,obj,&va_n,va,nullptr,kmt,resolve,&s);
  assert(va_n==1 && va[0].StartAddress==s.info.va[0].start && bytes_equal(kmt[0],kmt_sentinel));
  native12::native_debug_allocation_info(s.device,obj,nullptr,nullptr,nullptr,nullptr,resolve,&s);
  // Zero heap allocations in D91.
  assert(alloc_fault::news.load()==allocs_before && !s.errors && !s.device.lost);
 }
 {
  // BD-455: multi-entry objects (0, 2 entries, partial capacity, asymmetric VA/KMT, count clamp).
  std::vector<State> st(1);State& s=st[0];init(s);
  const D3D12DDI_HANDLE_AND_TYPE dh{reinterpret_cast<void*>(UINT_PTR{10}),D3D12DDI_HT_DESCRIPTOR_HEAP};
  const D3D12DDI_HANDLE_AND_TYPE qh{reinterpret_cast<void*>(UINT_PTR{11}),D3D12DDI_HT_QUERY_HEAP};
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va[5]{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt[5]{};
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  const auto va_sentinel=va[0];const auto kmt_sentinel=kmt[0];

  // 0 entries with S_OK -> 0 counts, buffers untouched.
  s.info={};
  UINT va_n=3,kmt_n=3;
  native12::native_debug_allocation_info(s.device,dh,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==0 && kmt_n==0 && bytes_equal(va[0],va_sentinel) && bytes_equal(kmt[0],kmt_sentinel));

  // 2 entries on DescriptorHeap: pass-1 null query, pass-2 partial capacity (1 of 2), pass-2 full capacity (3 >= 2).
  s.info={};
  s.info.va_count=2;
  s.info.va[0]={UINT64_C(0x300000000),UINT64_C(0x300020000)};
  s.info.va[1]={UINT64_C(0x300100000),UINT64_C(0x300140000)};
  s.info.kmt_count=2;
  s.info.kmt[0]={0x40001001u,0u,0,0x20000};
  s.info.kmt[1]={0x40001002u,0u,0,0x40000};

  va_n=0;kmt_n=0;
  native12::native_debug_allocation_info(s.device,dh,&va_n,nullptr,&kmt_n,nullptr,resolve,&s);
  assert(va_n==2 && kmt_n==2);

  // Partial capacity 1: copies only entry 0, preserves entry 1 and 2, reports full required count 2.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=1;kmt_n=1;
  native12::native_debug_allocation_info(s.device,dh,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==2 && kmt_n==2);
  assert(va[0].PhysicalAdapterIndex==0 && va[0].StartAddress==UINT64_C(0x300000000) && va[0].EndAddress==UINT64_C(0x300020000));
  assert(kmt[0].PhysicalAdapterIndex==0 && kmt[0].hAllocation==0x40001001u && kmt[0].Offset==0 && kmt[0].Size==0x20000);
  assert(bytes_equal(va[1],va_sentinel) && bytes_equal(kmt[1],kmt_sentinel));
  assert(bytes_equal(va[2],va_sentinel) && bytes_equal(kmt[2],kmt_sentinel));

  // Full capacity 3: copies both entries, leaves entry 2 untouched, reports exact count 2.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=3;kmt_n=3;
  native12::native_debug_allocation_info(s.device,dh,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==2 && kmt_n==2);
  assert(va[0].StartAddress==UINT64_C(0x300000000) && va[0].EndAddress==UINT64_C(0x300020000));
  assert(va[1].StartAddress==UINT64_C(0x300100000) && va[1].EndAddress==UINT64_C(0x300140000));
  assert(kmt[0].hAllocation==0x40001001u && kmt[0].Size==0x20000);
  assert(kmt[1].hAllocation==0x40001002u && kmt[1].Size==0x40000);
  assert(bytes_equal(va[2],va_sentinel) && bytes_equal(kmt[2],kmt_sentinel));

  // Out-of-range counts from resolver are clamped to kMaxDebugAllocations without buffer overrun.
  s.info={};
  s.info.va_count=99;
  s.info.kmt_count=99;
  for(UINT i=0;i<engine_ddi::kMaxDebugAllocations;++i){
   s.info.va[i]={UINT64_C(0x400000000)+uint64_t{i}*0x10000,UINT64_C(0x400010000)+uint64_t{i}*0x10000};
   s.info.kmt[i]={0x40002000u+i,0u,0,0x10000};
  }
  // Partial capacity (5 < 64): copies first 5 entries, reports clamped required count 64.
  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  va_n=5;kmt_n=5;
  native12::native_debug_allocation_info(s.device,qh,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==engine_ddi::kMaxDebugAllocations && kmt_n==engine_ddi::kMaxDebugAllocations);
  assert(va[4].StartAddress==UINT64_C(0x400040000) && kmt[4].hAllocation==0x40002004u);

  // Full capacity (kMaxDebugAllocations + 1): copies all 64 entries and preserves trailing sentinel.
  std::vector<D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012> big_va(engine_ddi::kMaxDebugAllocations+1);
  std::vector<D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014> big_kmt(engine_ddi::kMaxDebugAllocations+1);
  std::memset(big_va.data(),0x5a,big_va.size()*sizeof(big_va[0]));
  std::memset(big_kmt.data(),0x6b,big_kmt.size()*sizeof(big_kmt[0]));
  va_n=engine_ddi::kMaxDebugAllocations+1;kmt_n=engine_ddi::kMaxDebugAllocations+1;
  native12::native_debug_allocation_info(s.device,qh,&va_n,big_va.data(),&kmt_n,big_kmt.data(),resolve,&s);
  assert(va_n==engine_ddi::kMaxDebugAllocations && kmt_n==engine_ddi::kMaxDebugAllocations);
  assert(big_va[engine_ddi::kMaxDebugAllocations-1].StartAddress==
         UINT64_C(0x400000000)+uint64_t{engine_ddi::kMaxDebugAllocations-1}*0x10000);
  assert(big_kmt[engine_ddi::kMaxDebugAllocations-1].hAllocation==
         0x40002000u+(engine_ddi::kMaxDebugAllocations-1));
  assert(bytes_equal(big_va[engine_ddi::kMaxDebugAllocations],va_sentinel) &&
         bytes_equal(big_kmt[engine_ddi::kMaxDebugAllocations],kmt_sentinel));
  assert(!s.errors && !s.device.lost);
 }
 {
  // Multi-entry CommandPool / CommandAllocator (>4 entries, e.g. 6 CS IB chunks >= 64 KiB).
  std::vector<State> st(1);State& s=st[0];init(s);
  const D3D12DDI_HANDLE_AND_TYPE cp{reinterpret_cast<void*>(UINT_PTR{7}),D3D12DDI_HT_0040_COMMAND_POOL};
  const D3D12DDI_HANDLE_AND_TYPE ca{reinterpret_cast<void*>(UINT_PTR{7}),D3D12DDI_HT_COMMAND_ALLOCATOR};
  s.info={};
  s.info.va_count=6;s.info.kmt_count=6;
  for(UINT i=0;i<6;++i){
   s.info.va[i]={UINT64_C(0x600000000)+uint64_t{i}*0x20000,UINT64_C(0x600014000)+uint64_t{i}*0x20000};
   s.info.kmt[i]={0x40006000u+i,0u,0,0x14000};
  }
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va[8]{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt[8]{};
  UINT va_n=0,kmt_n=0;
  native12::native_debug_allocation_info(s.device,cp,&va_n,nullptr,&kmt_n,nullptr,resolve,&s);
  assert(va_n==6 && kmt_n==6);
  va_n=8;kmt_n=8;
  native12::native_debug_allocation_info(s.device,ca,&va_n,va,&kmt_n,kmt,resolve,&s);
  assert(va_n==6 && kmt_n==6);
  UINT64 total_kmt=0;
  for(UINT i=0;i<6;++i){
   assert(kmt[i].hAllocation==0x40006000u+i && kmt[i].Size==0x14000);
   assert(va[i].EndAddress-va[i].StartAddress==0x14000);
   total_kmt+=kmt[i].Size;
  }
  assert(total_kmt>=65536ULL && !s.errors && !s.device.lost);
 }
 {
  // VA-only (Placed / Reserved buffer) and KMT-only objects.
  std::vector<State> st(1);State& s=st[0];init(s);
  const D3D12DDI_HANDLE_AND_TYPE obj{reinterpret_cast<void*>(UINT_PTR{2}),D3D12DDI_HT_0012_RESOURCE};
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt{};
  std::memset(&va,0x5a,sizeof(va));std::memset(&kmt,0x6b,sizeof(kmt));
  const auto va_sentinel=va;const auto kmt_sentinel=kmt;
  s.info={};s.info.va_count=1;s.info.va[0]={UINT64_C(0x200010000),UINT64_C(0x200020000)};
  UINT va_n=1,kmt_n=1;
  native12::native_debug_allocation_info(s.device,obj,&va_n,&va,&kmt_n,&kmt,resolve,&s);
  assert(va_n==1 && kmt_n==0 && va.StartAddress==UINT64_C(0x200010000) && va.EndAddress==UINT64_C(0x200020000));
  assert(bytes_equal(kmt,kmt_sentinel));

  std::memset(&va,0x5a,sizeof(va));std::memset(&kmt,0x6b,sizeof(kmt));
  s.info={};s.info.kmt_count=1;s.info.kmt[0]={0x99u,0u,0,0x10000};
  va_n=1;kmt_n=1;
  native12::native_debug_allocation_info(s.device,obj,&va_n,&va,&kmt_n,&kmt,resolve,&s);
  assert(va_n==0 && kmt_n==1 && bytes_equal(va,va_sentinel) && kmt.hAllocation==0x99u && kmt.Size==0x10000);
  assert(!s.errors && !s.device.lost);
 }
 {
  // Non-S_OK from resolver (S_FALSE, E_INVALIDARG) even with populated struct -> zero counts, no error, no loss.
  std::vector<State> st(1);State& s=st[0];init(s);
  s.info={};
  s.info.va_count=1;s.info.va[0]={0x1000,0x2000};
  s.info.kmt_count=1;s.info.kmt[0]={0x55u,0u,0,0x1000};
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt{};
  std::memset(&va,0x5a,sizeof(va));std::memset(&kmt,0x6b,sizeof(kmt));
  const auto va_sentinel=va;const auto kmt_sentinel=kmt;
  for(HRESULT hr:{S_FALSE,E_INVALIDARG,E_UNEXPECTED}){
   s.hr=hr;UINT va_n=1,kmt_n=1;
   native12::native_debug_allocation_info(s.device,{},&va_n,&va,&kmt_n,&kmt,resolve,&s);
   assert(va_n==0 && kmt_n==0 && bytes_equal(va,va_sentinel) && bytes_equal(kmt,kmt_sentinel));
  }
  // Null resolver -> zero counts, no error.
  UINT va_n=3,kmt_n=4;
  native12::native_debug_allocation_info(s.device,{},&va_n,&va,&kmt_n,&kmt,nullptr,nullptr);
  assert(va_n==0 && kmt_n==0 && bytes_equal(va,va_sentinel) && bytes_equal(kmt,kmt_sentinel));
  // Lost device -> resolver not called, zero counts, no SetErrorCb.
  s.hr=S_OK;s.device.lost.store(true);
  const unsigned before_lost=s.calls;
  va_n=1;kmt_n=1;
  native12::native_debug_allocation_info(s.device,{},&va_n,&va,&kmt_n,&kmt,resolve,&s);
  assert(va_n==0 && kmt_n==0 && s.calls==before_lost && !s.errors);
  assert(bytes_equal(va,va_sentinel) && bytes_equal(kmt,kmt_sentinel));
 }
 {
  // Installed wrapper through table slot: Heap, DescriptorHeap, QueryHeap, null device, and null counts.
  std::vector<State> st(1);State& s=st[0];init(s);active=&s;
  s.info={};
  s.info.va_count=1;s.info.va[0]={UINT64_C(0x500000000),UINT64_C(0x500100000)};
  s.info.kmt_count=1;s.info.kmt[0]={0x1234u,0u,0,0x100000};
  D3D12DDI_DEBUG_VIRTUAL_ADDRESS_ALLOCATION_INFO_0012 va[2]{};
  D3D12DDI_DEBUG_KMT_ALLOCATION_INFO_0014 kmt[2]{};
  UINT va_n=1,kmt_n=1;
  table.pfnGetDebugAllocationInfo({&s.device},{reinterpret_cast<void*>(UINT_PTR{1}),D3D12DDI_HT_HEAP},&va_n,va,&kmt_n,kmt);
  assert(va_n==1 && kmt_n==1 && va[0].StartAddress==UINT64_C(0x500000000) && va[0].EndAddress==UINT64_C(0x500100000));
  assert(kmt[0].hAllocation==0x1234u && kmt[0].Offset==0 && kmt[0].Size==0x100000 && !s.errors && !s.device.lost);

  s.info.va_count=2;s.info.va[1]={UINT64_C(0x500200000),UINT64_C(0x500240000)};
  s.info.kmt_count=2;s.info.kmt[1]={0x1235u,0u,0,0x40000};
  va_n=2;kmt_n=2;
  table.pfnGetDebugAllocationInfo({&s.device},{reinterpret_cast<void*>(UINT_PTR{2}),D3D12DDI_HT_DESCRIPTOR_HEAP},&va_n,va,&kmt_n,kmt);
  assert(va_n==2 && kmt_n==2 && va[1].StartAddress==UINT64_C(0x500200000) && kmt[1].hAllocation==0x1235u);

  s.info.va_count=1;s.info.kmt_count=1;
  va_n=2;kmt_n=2;
  table.pfnGetDebugAllocationInfo({&s.device},{reinterpret_cast<void*>(UINT_PTR{3}),D3D12DDI_HT_QUERY_HEAP},&va_n,va,&kmt_n,kmt);
  assert(va_n==1 && kmt_n==1 && va[0].StartAddress==UINT64_C(0x500000000) && kmt[0].hAllocation==0x1234u);

  std::memset(va,0x5a,sizeof(va));std::memset(kmt,0x6b,sizeof(kmt));
  const auto va_sentinel=va[0];const auto kmt_sentinel=kmt[0];
  va_n=1;kmt_n=1;
  table.pfnGetDebugAllocationInfo({},{},&va_n,va,&kmt_n,kmt);
  assert(va_n==0 && kmt_n==0 && bytes_equal(va[0],va_sentinel) && bytes_equal(kmt[0],kmt_sentinel));
  native12::native_get_debug_allocation_info({},{},nullptr,nullptr,nullptr,nullptr);
  active=nullptr;
 }
}
}
namespace engine_ddi {HRESULT object_allocation(DeviceContext* c,D3D12DDI_HANDLE_AND_TYPE o,D3DKMT_HANDLE* a) noexcept{
 if(bd312::kernel && c==reinterpret_cast<DeviceContext*>(bd312::kernel))return bd312::resolve(c,o,a);
 return resolve(c,o,a);}
HRESULT object_offer_allocation(DeviceContext* c,D3D12DDI_HANDLE_AND_TYPE o,D3DKMT_HANDLE* a) noexcept{
 return object_allocation(c,o,a);}
HRESULT prepare_residency_make(DeviceContext* c,UINT count,const D3D12DDI_HANDLE_AND_TYPE* objects,
 D3D12DDI_HRTPAGINGQUEUE,D3DKMT_HANDLE* out_allocations,UINT out_capacity,ResidencyPlan* out_plan) noexcept{
 if(!out_plan)return E_INVALIDARG;
 *out_plan={};
 if(count && (!objects || !out_allocations))return E_INVALIDARG;
 uint32_t n=0;
 for(UINT i=0;i<count;++i){
  D3DKMT_HANDLE a=0;const HRESULT hr=object_allocation(c,objects[i],&a);
  if(hr==S_FALSE){if(a)return E_UNEXPECTED;continue;}
  if(hr!=S_OK)return FAILED(hr)?hr:E_UNEXPECTED;
  if(!a)return E_UNEXPECTED;
  bool dup=false;for(uint32_t j=0;j<n;++j)if(out_allocations[j]==a){dup=true;break;}
  if(!dup){if(n>=out_capacity)return E_INVALIDARG;out_allocations[n++]=a;}
 }
 std::sort(out_allocations,out_allocations+n);out_plan->kernel_count=n;return S_OK;}
void finish_residency_make(DeviceContext*,void*,HRESULT,D3D12DDI_HRTPAGINGQUEUE,uint64_t) noexcept{}
HRESULT prepare_residency_evict(DeviceContext* c,UINT count,const D3D12DDI_HANDLE_AND_TYPE* objects,
 D3DKMT_HANDLE* out_allocations,UINT out_capacity,ResidencyPlan* out_plan) noexcept{
 return prepare_residency_make(c,count,objects,{},out_allocations,out_capacity,out_plan);}
void finish_residency_evict(DeviceContext*,void*,HRESULT) noexcept{}
HRESULT object_debug_allocation_info(DeviceContext* c,D3D12DDI_HANDLE_AND_TYPE o,ObjectDebugAllocationInfo* out) noexcept{
 if(d91::active && c==reinterpret_cast<DeviceContext*>(d91::active))return d91::resolve(c,o,out);
 if(out)*out={};
 return S_FALSE;}}
int main(){
 // A failed assert ends the test with its message and exit code 3, without a crash report (and its window) per failure.
 _set_abort_behavior(0,_CALL_REPORTFAULT);
 bd312::run();
 d91::run();
 Fixture f;initialize(f);fixture=&f;
 D3D12DDI_HANDLE_AND_TYPE objects[]={object(3),object(1),object(4),object(2),object(3)};
 D3D12DDI_HRTPAGINGQUEUE queue{reinterpret_cast<HANDLE>(UINT64_C(0x100009876))};UINT64 fence=99;
 D3D12DDIARG_MAKERESIDENT_0001 args{};args.NumAdapters=1;args.pRTPagingQueue=&queue;args.NumObjects=5;args.pObjects=objects;args.pPagingFenceValue=&fence;args.WaitMask=99;args.Flags.CantTrimFurther=1;
 f.expected_resolved=5;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==S_OK && f.makes==1 && !fence && !args.WaitMask);
 f.expected_resolved+=5;f.status=E_PENDING;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==E_PENDING && f.makes==2 && fence==42 && args.WaitMask==1);
 f.expected_resolved+=5;f.status=E_OUTOFMEMORY;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==E_OUTOFMEMORY && f.makes==3 && !fence && !args.WaitMask && !f.evicts);
 f.status=S_OK;f.expected_resolved+=5;
 D3D12DDIARG_EVICT ev{};ev.NumObjects=5;ev.pObjects=objects;ev.Flags.NotWrittenTo=1;
 assert(native12::native_residency_evict(f.device,&ev,resolve,&f)==S_OK && f.evicts==1);
 // BD-052: every accepted residency operation of the runtime reaches the heap imports, with the resolved
 // and deduplicated allocation list of that one callback. A pending MakeResident counts as accepted, an
 // E_OUTOFMEMORY refusal does not, and the Evict is told only when the kernel took it.
 assert(f.noted_resident==2 && f.noted_evicted==1 && f.noted_count==2 && f.noted[0]==7 && f.noted[1]==9);
 const auto makes=f.makes,evicts=f.evicts;
 const auto noted_resident=f.noted_resident,noted_evicted=f.noted_evicted;
 args.NumObjects=0;args.pObjects=nullptr;fence=88;args.WaitMask=7;
 assert(native12::native_residency_make(f.device,&args,nullptr,nullptr)==S_OK && !fence && !args.WaitMask && f.makes==makes);
 assert(f.noted_resident==noted_resident);              // an empty list is no residency operation at all
 ev.NumObjects=0;ev.pObjects=nullptr;assert(native12::native_residency_evict(f.device,&ev,nullptr,nullptr)==S_OK && f.evicts==evicts);
 assert(f.noted_evicted==noted_evicted);
 auto internal=object(4);args.NumObjects=1;args.pObjects=&internal;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==S_OK && !fence && !args.WaitMask && f.makes==makes);
 D3D12DDI_HANDLE_AND_TYPE unknown[]={object(1),object(5),object(3)};args.NumObjects=3;args.pObjects=unknown;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==E_INVALIDARG && f.makes==makes);
 auto malformed=object(6);args.NumObjects=1;args.pObjects=&malformed;
 assert(native12::native_residency_make(f.device,&args,resolve,&f)==E_UNEXPECTED && f.makes==makes);
 args.NumAdapters=2;assert(native12::native_residency_make(f.device,&args,resolve,&f)==E_NOTIMPL && !args.WaitMask && f.makes==makes);args.NumAdapters=1;
 args.NumObjects=5;args.pObjects=objects;f.expected_resolved=f.resolved+5;
 D3D12DDI_DEVICE_FUNCS_CORE_0088 table{};native12::install_native_residency_entries(table);
 assert(table.pfnMakeResident==native12::native_make_resident && table.pfnEvict==native12::native_evict);
 assert(table.pfnMakeResident({&f.device},&args)==S_OK && f.makes==makes+1 && !fence && !args.WaitMask);
 f.expected_resolved=f.resolved+5;f.status=E_PENDING;f.fence=0;
 assert(table.pfnMakeResident({&f.device},&args)==E_UNEXPECTED && f.device.lost && f.errors==1 && !fence && !args.WaitMask);
 auto calls=f.makes;assert(table.pfnMakeResident({&f.device},&args)==D3DDDIERR_DEVICEREMOVED && f.makes==calls);
 puts("PASS native residency DDI: pre-resolve/deduplicate single callback, real paging token, pending fence/wait mask, empty/internal skips, unknown refusal, typed installer, malformed acceptance removal, BD-052 residency and eviction notices to the heap imports, BD-312 offer/reclaim (batch, per-allocation retry of a locked heap, discarded map, pending fence, OOM keeps the offer, removal on any other failure or a pending fence 0/UINT64_MAX, removal in the middle of the retry, std::bad_alloc at each allocation of both slots, no allocation after the first kernel callback, missing callbacks, malformed arguments, released allocations), D91 GetDebugAllocationInfo (two-pass counts, capacity 0 vs >= 1, VA-only/KMT-only, null pointers, non-S_OK/lost/null device without device loss, zero heap allocations)");
}
