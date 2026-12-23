// SPDX-License-Identifier: MIT
#include "hosted-dispatch.h"
#include <d3dkmthk.h>
#include "../dxvk/adapter-presence.h"
#include <new>
#include <cstring>
#include <cstdio>
#include "ddi-trace.h"

namespace native12 {
namespace {
constexpr UINT64 kPage=4096,kGranule=65536;
bool extent(UINT64 base,UINT64 bytes) noexcept {
    return base && bytes && !(base&(kPage-1)) && !(bytes&(kPage-1)) && base<=UINT64_MAX-bytes;
}
bool overlap(UINT64 a,UINT64 a_bytes,UINT64 b,UINT64 b_bytes) noexcept {return a<b+b_bytes && b<a+a_bytes;}
// A backed page is readable, or readable and writable: nothing else may be asked for it.
bool backed_protection(const D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE& p) noexcept {
    return !p.Zero && !p.NoAccess && !p.SystemUseOnly && !p.Reserved;
}
bool unbacked_protection(const D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE& p) noexcept {
    D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE zero{},none{};zero.Zero=1;none.NoAccess=1;
    return p.Value==zero.Value || p.Value==none.Value;
}
// Exclusive hold of a component lock that the owner can drop around a callback and take again.
class Held final {
    SRWLOCK& lock_;
    bool held_{};
public:
    explicit Held(SRWLOCK& lock) noexcept:lock_(lock) {AcquireSRWLockExclusive(&lock_);held_=true;}
    ~Held() {if(held_)ReleaseSRWLockExclusive(&lock_);}
    Held(const Held&)=delete;
    Held& operator=(const Held&)=delete;
    void release() noexcept {if(held_){held_=false;ReleaseSRWLockExclusive(&lock_);}}
    void acquire() noexcept {if(!held_){AcquireSRWLockExclusive(&lock_);held_=true;}}
};
template<class Record> void link_dlist(Record*& head,Record* record) noexcept {
    record->prev=nullptr;
    record->next=head;
    if(head)head->prev=record;
    head=record;
}
template<class Record> void unlink_dlist(Record*& head,Record* record) noexcept {
    if(record->prev)record->prev->next=record->next;
    else if(head==record)head=record->next;
    if(record->next)record->next->prev=record->prev;
    record->prev=record->next=nullptr;
}
uint32_t hash_handle(D3DKMT_HANDLE h,uint32_t mask) noexcept {
    const uint32_t x=static_cast<uint32_t>(h);
    return (x ^ (x >> 8) ^ (x >> 16)) & mask;
}
// Only one thread at a time may work against an HCONTEXT (WDK, display/changes-from-direct3d-10.md).
// Each internal context belongs to one RADV queue, whose submissions and bindings RADV makes under that
// queue's lock, so the borrows of one context never overlap across threads. Such an overlap is noted
// (trace mode 2, name hcontext-shared) and not refused: the lab checks the claim, the game does not
// lose its device over it. Under lock_; true when another thread's borrow is in flight.
template<class Context> bool lend(Context& ctx) noexcept {
    const DWORD self=GetCurrentThreadId();
    const bool shared=ctx.borrowed && ctx.user!=self;
    if(!ctx.borrowed)ctx.user=self;
    ++ctx.borrowed;return shared;
}
template<class Context> void give(Context& ctx) noexcept {if(!--ctx.borrowed)ctx.user=0;}
// Once per process: a false per-queue-lock claim would otherwise spend the failure-note budget within a
// few frames and hide the later device-remove note.
void note_shared(bool shared) noexcept {
    static std::atomic<bool> noted{};
    if(shared && !noted.exchange(true))ddi_failure_note("hcontext-shared",S_OK);
}
}
struct HostedDispatch::Reservation {
    Reservation* prev{};
    Reservation* next{};
    Reservation* va_parent{};
    Reservation* va_left{};
    Reservation* va_right{};
    UINT64 va_max_end{};
    UINT64 va{},bytes{};                        // va 0: the reserve callback has not answered
    unsigned borrowed{};                        // runtime callbacks in flight inside this range
    int8_t va_height{};
    bool va_indexed{};
    bool busy{};                                // its own reserve or free callback is in flight
    bool freeing{};                             // its free callback is in flight: no longer owned (owned())
    // BD-201: its own free was refused. The runtime may have released the range inside that callback, so the
    // bridge claims neither the range nor anything the ICD placed in it (owned(), containing()) and never
    // asks for that address itself (lost_range()). One flag is enough: no destroy takes a reservation, so
    // the retry of this same free is the only way back, and it is always admitted.
    bool lost{};
};
struct HostedDispatch::Allocation {
    RuntimeAllocation owner;
    Allocation* prev{};
    Allocation* next{};
    Allocation* hash_next{};
    Allocation* va_parent{};
    Allocation* va_left{};
    Allocation* va_right{};
    UINT64 va_max_end{};
    D3DKMT_HANDLE handle{};                     // owner's handle, published under the lock once created
    UINT64 va{},bytes{};
    uint32_t owner_tag{};                       // BD-455: nonzero when owned by a tagged D3D12 object (e.g. CommandPool)
    unsigned borrowed{};                        // runtime callbacks in flight that name it
    int8_t va_height{};
    bool va_indexed{};
    bool hash_indexed{};
    bool busy{},locked{};
    bool freeing{};                             // the free callback of va, or this record's own destroy callback,
                                                // is in flight: va is no longer owned (owned())
    // BD-201: a release of va was refused, by the destroy callback with the mapping live or by va's own free
    // callback. The runtime may already have released that range inside the callback and handed it to
    // another thread, so the bridge never claims it again (owned() ignores it) and never asks the runtime to
    // place anything there itself (lost_range()). The handle stays, so the release can be retried and
    // teardown counts the record.
    bool lost{};
    // The release that lost it was this record's own FreeGpuVirtualAddress, whose retry is a free of that
    // same extent. Such a record therefore still answers a free of exactly its base and size, and no other
    // lost record does: a range lost by a destroy has no free to retry, because the destroy takes the range.
    bool lost_by_free{};
    Allocation(D3D12DDI_HRTDEVICE runtime,const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& cb)
        :owner(runtime,cb) {}
};
struct HostedDispatch::Sync {
    Sync* prev{};
    Sync* next{};
    Sync* hash_next{};
    D3DKMT_HANDLE handle{};
    uint64_t id{};                              // identity inside the device: a KMT handle may be reissued
    D3DDDI_SYNCHRONIZATIONOBJECT_TYPE type{};
    const volatile UINT64* cpu{};
    std::atomic<UINT64> published{0};           // the largest progress value published on it (any context)
    std::atomic<unsigned> borrowed{0};          // progress publications in flight that name it
    bool hash_indexed{};
    bool busy{};
};
HostedDispatch::HostedDispatch(bc250::umd::RuntimeDomain& domain,D3D12DDI_HRTDEVICE runtime,
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& user,const D3DDDI_DEVICECALLBACKS& kernel,
    HostedDispatchHooks hooks) noexcept:domain_(domain),runtime_(runtime),user_(user),kernel_(kernel),hooks_(hooks) {}
HostedDispatch::~HostedDispatch(){discard_metadata();}
unsigned HostedDispatch::discard_metadata() noexcept {
    active_.store(false);unsigned unresolved=0;
    Held held(lock_);
    while(allocations_){auto record=allocations_;allocations_=record->next;
        if(record->owner.handle())++unresolved;
        record->owner.invalidate_runtime();delete record;}
    std::memset(alloc_buckets_,0,sizeof(alloc_buckets_));
    va_root_=nullptr;lost_alloc_count_=0;
    while(reservations_){auto range=reservations_;reservations_=range->next;++unresolved;delete range;}
    res_root_=nullptr;lost_res_count_=0;
    for(auto& ctx:contexts_){if(ctx.handle)++unresolved;ctx.reset();}
    while(syncs_){auto sync=syncs_;syncs_=sync->next;if(sync->handle)++unresolved;delete sync;}
    std::memset(sync_buckets_,0,sizeof(sync_buckets_));
    if(paging_.queue)++unresolved;paging_={};paging_busy_=false;
    user_={};kernel_={};hooks_={};runtime_={};return unresolved;
}
void HostedDispatch::index_alloc(Allocation* record) noexcept {
    if(!record->handle || record->hash_indexed)return;
    const uint32_t b=hash_handle(record->handle,kAllocBuckets-1u);
    record->hash_next=alloc_buckets_[b];
    alloc_buckets_[b]=record;
    record->hash_indexed=true;
}
void HostedDispatch::index_sync(Sync* sync) noexcept {
    if(!sync->handle || sync->hash_indexed)return;
    const uint32_t b=hash_handle(sync->handle,kSyncBuckets-1u);
    sync->hash_next=sync_buckets_[b];
    sync_buckets_[b]=sync;
    sync->hash_indexed=true;
}
void HostedDispatch::unlink(Allocation* record) noexcept {
    va_remove(record);
    if(record->lost && lost_alloc_count_)--lost_alloc_count_;
    if(record->hash_indexed){
        auto link=&alloc_buckets_[hash_handle(record->handle,kAllocBuckets-1u)];
        while(*link && *link!=record)link=&(*link)->hash_next;
        if(*link)*link=record->hash_next;
        record->hash_next=nullptr;
        record->hash_indexed=false;
    }
    unlink_dlist(allocations_,record);
}
namespace {
template<class Node> inline int8_t avl_height(const Node* n) noexcept {return n?n->va_height:0;}
template<class Node> inline int avl_balance(const Node* n) noexcept {
    return n?int(avl_height(n->va_left))-int(avl_height(n->va_right)):0;
}
template<class Node> inline void avl_update(Node* n) noexcept {
    UINT64 max_end=n->va+n->bytes;
    int8_t hl=0,hr=0;
    if(n->va_left){hl=n->va_left->va_height;if(n->va_left->va_max_end>max_end)max_end=n->va_left->va_max_end;}
    if(n->va_right){hr=n->va_right->va_height;if(n->va_right->va_max_end>max_end)max_end=n->va_right->va_max_end;}
    n->va_max_end=max_end;
    n->va_height=static_cast<int8_t>((hl>hr?hl:hr)+1);
}
template<class Node> inline void avl_replace_child(Node*& root,Node* old_node,Node* new_node) noexcept {
    Node* parent=old_node->va_parent;
    if(!parent)root=new_node;
    else if(parent->va_left==old_node)parent->va_left=new_node;
    else parent->va_right=new_node;
    if(new_node)new_node->va_parent=parent;
}
template<class Node> inline Node* avl_rotate_left(Node*& root,Node* x) noexcept {
    Node* y=x->va_right;
    Node* b=y->va_left;
    avl_replace_child(root,x,y);
    y->va_left=x;x->va_parent=y;
    x->va_right=b;if(b)b->va_parent=x;
    avl_update(x);avl_update(y);
    return y;
}
template<class Node> inline Node* avl_rotate_right(Node*& root,Node* y) noexcept {
    Node* x=y->va_left;
    Node* b=x->va_right;
    avl_replace_child(root,y,x);
    x->va_right=y;y->va_parent=x;
    y->va_left=b;if(b)b->va_parent=y;
    avl_update(y);avl_update(x);
    return x;
}
template<class Node> inline void avl_rebalance_up(Node*& root,Node* n) noexcept {
    while(n){
        avl_update(n);
        const int bf=avl_balance(n);
        if(bf>1){
            if(avl_balance(n->va_left)<0)avl_rotate_left(root,n->va_left);
            n=avl_rotate_right(root,n);
        }else if(bf<-1){
            if(avl_balance(n->va_right)>0)avl_rotate_right(root,n->va_right);
            n=avl_rotate_left(root,n);
        }
        n=n->va_parent;
    }
}
template<class Node> inline bool avl_less(const Node* a,const Node* b) noexcept {
    return a->va<b->va || (a->va==b->va && reinterpret_cast<uintptr_t>(a)<reinterpret_cast<uintptr_t>(b));
}
template<class Node> void avl_insert(Node*& root,Node* record) noexcept {
    if(!record || record->va_indexed || !extent(record->va,record->bytes) || record->freeing || record->lost)return;
    record->va_parent=record->va_left=record->va_right=nullptr;
    record->va_max_end=record->va+record->bytes;
    record->va_height=1;
    record->va_indexed=true;
    if(!root){root=record;return;}
    Node* cur=root;
    Node* parent=nullptr;
    while(cur){
        parent=cur;
        cur=avl_less(record,cur)?cur->va_left:cur->va_right;
    }
    record->va_parent=parent;
    if(avl_less(record,parent))parent->va_left=record;
    else parent->va_right=record;
    avl_rebalance_up(root,parent);
}
template<class Node> void avl_remove(Node*& root,Node* record) noexcept {
    if(!record || !record->va_indexed)return;
    if(record->va_left && record->va_right){
        Node* s=record->va_right;
        while(s->va_left)s=s->va_left;
        if(s->va_parent==record){
            Node* rl=record->va_left;
            Node* sr=s->va_right;
            avl_replace_child(root,record,s);
            s->va_left=rl;rl->va_parent=s;
            s->va_right=record;record->va_parent=s;
            record->va_left=nullptr;
            record->va_right=sr;if(sr)sr->va_parent=record;
        }else{
            Node* rl=record->va_left;
            Node* rr=record->va_right;
            Node* sp=s->va_parent;
            Node* sr=s->va_right;
            avl_replace_child(root,record,s);
            s->va_left=rl;rl->va_parent=s;
            s->va_right=rr;rr->va_parent=s;
            sp->va_left=record;record->va_parent=sp;
            record->va_left=nullptr;
            record->va_right=sr;if(sr)sr->va_parent=record;
        }
        s->va_height=record->va_height;
        s->va_max_end=record->va_max_end;
    }
    Node* child=record->va_left?record->va_left:record->va_right;
    Node* start=record->va_parent;
    avl_replace_child(root,record,child);
    record->va_parent=record->va_left=record->va_right=nullptr;
    record->va_max_end=0;
    record->va_height=0;
    record->va_indexed=false;
    avl_rebalance_up(root,start);
}
template<class Node> Node* avl_find_exact(Node* root,UINT64 base,UINT64 bytes) noexcept {
    if(!root || !base || !bytes)return nullptr;
    // AVL height is strictly <= 92 for any count < 2^64 (Fibonacci bound F_94 > 2^64).
    const Node* stack[96];
    uint32_t sp=0;
    stack[sp++]=root;
    while(sp){
        const Node* cur=stack[--sp];
        if(base<cur->va){
            if(cur->va_left && sp<96)stack[sp++]=cur->va_left;
        }else if(base>cur->va){
            if(cur->va_right && sp<96)stack[sp++]=cur->va_right;
        }else{
            if(cur->bytes==bytes)return const_cast<Node*>(cur);
            if(cur->va_right && sp<96)stack[sp++]=cur->va_right;
            if(cur->va_left && sp<96)stack[sp++]=cur->va_left;
        }
    }
    return nullptr;
}
}
void HostedDispatch::va_insert(Allocation* record) noexcept {avl_insert(va_root_,record);}
void HostedDispatch::va_remove(Allocation* record) noexcept {avl_remove(va_root_,record);}
HostedDispatch::Allocation* HostedDispatch::va_find_exact(UINT64 base,UINT64 bytes) const noexcept {
    return avl_find_exact(va_root_,base,bytes);
}
bool HostedDispatch::va_overlaps(UINT64 base,UINT64 bytes,const void* except) const noexcept {
    if(!va_root_ || !bytes)return false;
    const UINT64 end=base<=UINT64_MAX-bytes?base+bytes:UINT64_MAX;
    const Allocation* stack[96];
    uint32_t sp=0;
    stack[sp++]=va_root_;
    while(sp){
        const Allocation* n=stack[--sp];
        if(n->va_max_end<=base)continue;
        if(n!=except && overlap(base,bytes,n->va,n->bytes) && !lost_reservation(n->va,n->bytes))return true;
        if(n->va_right && n->va<end && n->va_right->va_max_end>base && sp<96)stack[sp++]=n->va_right;
        if(n->va_left && n->va_left->va_max_end>base && sp<96)stack[sp++]=n->va_left;
    }
    return false;
}
void HostedDispatch::res_insert(Reservation* range) noexcept {avl_insert(res_root_,range);}
void HostedDispatch::res_remove(Reservation* range) noexcept {avl_remove(res_root_,range);}
HostedDispatch::Reservation* HostedDispatch::res_find_exact(UINT64 base,UINT64 bytes) const noexcept {
    return avl_find_exact(res_root_,base,bytes);
}
HostedDispatch::Reservation* HostedDispatch::res_containing(UINT64 base,UINT64 bytes) const noexcept {
    if(!res_root_ || !base || !bytes || base>UINT64_MAX-bytes)return nullptr;
    const UINT64 end=base+bytes;
    const Reservation* stack[96];
    uint32_t sp=0;
    stack[sp++]=res_root_;
    while(sp){
        const Reservation* cur=stack[--sp];
        if(cur->va_max_end<end)continue;
        if(base<cur->va){
            if(cur->va_left && cur->va_left->va_max_end>=end && sp<96)stack[sp++]=cur->va_left;
        }else{
            if(bytes<=cur->bytes && base-cur->va<=cur->bytes-bytes)return const_cast<Reservation*>(cur);
            if(cur->va_right && cur->va_right->va_max_end>=end && sp<96)stack[sp++]=cur->va_right;
            if(cur->va_left && cur->va_left->va_max_end>=end && sp<96)stack[sp++]=cur->va_left;
        }
    }
    return nullptr;
}
bool HostedDispatch::res_overlaps(UINT64 base,UINT64 bytes,const void* except) const noexcept {
    if(!res_root_ || !bytes)return false;
    const UINT64 end=base<=UINT64_MAX-bytes?base+bytes:UINT64_MAX;
    const Reservation* stack[96];
    uint32_t sp=0;
    stack[sp++]=res_root_;
    while(sp){
        const Reservation* n=stack[--sp];
        if(n->va_max_end<=base)continue;
        if(n!=except && base<n->va+n->bytes && n->va<end)return true;
        if(n->va_right && n->va<end && n->va_right->va_max_end>base && sp<96)stack[sp++]=n->va_right;
        if(n->va_left && n->va_left->va_max_end>base && sp<96)stack[sp++]=n->va_left;
    }
    return false;
}
void HostedDispatch::unlink(Reservation* range) noexcept {
    res_remove(range);
    if(range->lost && lost_res_count_)--lost_res_count_;
    unlink_dlist(reservations_,range);
}
void HostedDispatch::unlink(Sync* sync) noexcept {
    if(sync->hash_indexed){
        auto link=&sync_buckets_[hash_handle(sync->handle,kSyncBuckets-1u)];
        while(*link && *link!=sync)link=&(*link)->hash_next;
        if(*link)*link=sync->hash_next;
        sync->hash_next=nullptr;
        sync->hash_indexed=false;
    }
    unlink_dlist(syncs_,sync);
}
void HostedDispatch::capture_created(D3DKMT_HANDLE handle) noexcept {
    if(!handle || !capture_ || capture_->target!=this || capture_->count>=capture_->capacity)return;
    capture_->entries[capture_->count++]={handle,0,0};
}
void HostedDispatch::capture_mapped(D3DKMT_HANDLE handle,UINT64 va,UINT64 bytes) noexcept {
    if(!handle || !capture_ || capture_->target!=this)return;
    for(uint32_t i=0;i<capture_->count;++i){
        if(capture_->entries[i].handle==handle){
            capture_->entries[i].va=va;
            capture_->entries[i].bytes=bytes;
            return;
        }
    }
}
void HostedDispatch::capture_unmapped(D3DKMT_HANDLE handle) noexcept {
    if(!handle || !capture_ || capture_->target!=this)return;
    for(uint32_t i=0;i<capture_->count;++i){
        if(capture_->entries[i].handle==handle){
            capture_->entries[i].va=0;
            capture_->entries[i].bytes=0;
            return;
        }
    }
}
void HostedDispatch::capture_destroyed(D3DKMT_HANDLE handle) noexcept {
    if(!handle || !capture_ || capture_->target!=this)return;
    for(uint32_t i=0;i<capture_->count;++i){
        if(capture_->entries[i].handle==handle){
            for(uint32_t j=i+1;j<capture_->count;++j)
                capture_->entries[j-1]=capture_->entries[j];
            --capture_->count;
            capture_->entries[capture_->count]={};
            return;
        }
    }
}
void HostedDispatch::capture_reserved(UINT64 va,UINT64 bytes) noexcept {
    if(!va || !bytes || !capture_ || capture_->target!=this || capture_->count>=capture_->capacity)return;
    capture_->entries[capture_->count++]={0,va,bytes};
}
void HostedDispatch::capture_freed_reservation(UINT64 va,UINT64 bytes) noexcept {
    if(!va || !capture_ || capture_->target!=this)return;
    for(uint32_t i=0;i<capture_->count;++i){
        if(capture_->entries[i].handle==0 && capture_->entries[i].va==va && capture_->entries[i].bytes==bytes){
            for(uint32_t j=i+1;j<capture_->count;++j)
                capture_->entries[j-1]=capture_->entries[j];
            --capture_->count;
            capture_->entries[capture_->count]={};
            return;
        }
    }
}
uint32_t HostedDispatch::query_tagged_allocations(uint32_t tag,CapturedAllocation* out,uint32_t capacity) noexcept {
    if(!tag)return 0;
    Held held(lock_);
    uint32_t total=0;
    for(const Allocation* r=allocations_;r;r=r->next){
        if(r->owner_tag!=tag || !r->handle || r->busy || r->freeing || r->lost)continue;
        if(out && total<capacity)out[total]={r->handle,r->va,r->bytes};
        ++total;
    }
    return total;
}
HostedDispatch::Allocation* HostedDispatch::find(D3DKMT_HANDLE handle) noexcept {
    if(!handle)return nullptr;
    for(auto record=alloc_buckets_[hash_handle(handle,kAllocBuckets-1u)];record;record=record->hash_next)
        if(record->handle==handle)return record;
    return nullptr;
}
// A freeing or lost reservation is not in res_root_: it is no longer the bridge's range, so no view and no
// update may be placed inside it (BD-201). The view route and update() both refuse what this does not find.
HostedDispatch::Reservation* HostedDispatch::containing(UINT64 base,UINT64 bytes) noexcept {
    return res_containing(base,bytes);
}
// BD-201: the reservation that lost this extent in its own refused free, if there is one.
const HostedDispatch::Reservation* HostedDispatch::lost_reservation(UINT64 base,UINT64 bytes) const noexcept {
    if(!lost_res_count_)return nullptr;
    for(auto range=reservations_;range;range=range->next)
        if(range->lost && range->va && overlap(base,bytes,range->va,range->bytes))return range;
    return nullptr;
}
// An extent whose release is in flight is not owned any more: its own free callback, or (for an
// allocation's ordinary mapping) the destroy callback that the API-allocated range goes with. The runtime
// releases it somewhere inside that callback and may hand it out again at once, to a map or reservation on
// another thread, before the freeing thread takes lock_ again (trial 172 removed the device at the map check
// below). A release that fails tells us nothing about the range: the runtime may have released it before the
// failure, so an allocation whose destroy was refused keeps lost set and is ignored here for good (BD-201).
bool HostedDispatch::owned(UINT64 base,UINT64 bytes,const void* except) const noexcept {
    return res_overlaps(base,bytes,except) || va_overlaps(base,bytes,except);
}
// The bridge asks for nothing at a fixed address that a lost range covers: it does not own the range, so it
// cannot know that the runtime is free to place anything there. Non-fixed requests are the runtime's choice
// and are admitted (owned() ignores a lost range), which is how a lost range comes back into use.
bool HostedDispatch::lost_range(UINT64 base,UINT64 bytes) const noexcept {
    if(lost_reservation(base,bytes))return true;
    if(!lost_alloc_count_)return false;
    for(auto record=allocations_;record;record=record->next)
        if(record->lost && record->va && overlap(base,bytes,record->va,record->bytes))return true;
    return false;
}
bool HostedDispatch::borrow(D3DKMT_HANDLE handle) noexcept {
    if(auto record=find(handle)){if(record->busy)return false;++record->borrowed;return true;}
    return handle && hooks_.borrow && hooks_.give_back && hooks_.borrow(hooks_.userdata,handle);
}
void HostedDispatch::give_back(D3DKMT_HANDLE handle) noexcept {
    // A borrowed record cannot be destroyed, so the owner found here is the one that lent it.
    if(auto record=find(handle)){if(record->borrowed)--record->borrowed;return;}
    if(hooks_.give_back)hooks_.give_back(hooks_.userdata,handle);
}
HRESULT HostedDispatch::update(void* argument) noexcept {
    const auto& a=*static_cast<const D3DKMT_UPDATEGPUVIRTUALADDRESS*>(argument);
    // The runtime queues wait(FenceValue), the updates and signal(FenceValue+1).
    if(!a.NumOperations || !a.Operations || a.Reserved0 || a.Reserved1 || !a.FenceValue ||
       a.FenceValue>=UINT64_MAX-1)return E_INVALIDARG;
    if(a.Flags.Value)return E_NOTIMPL;
    Held held(lock_);
    auto sync=find_sync(a.hFenceObject);
    if(!sync || sync->busy || sync->type!=D3DDDI_MONITORED_FENCE)return E_INVALIDARG;
    auto ctx=context(a.hContext);
    if(ctx && ctx->busy)return E_INVALIDARG;
    if(!ctx && !hooks_.queue)return E_NOTIMPL;
    Reservation* range=nullptr;
    auto backing=[&](const D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION& op) noexcept ->D3DKMT_HANDLE {
        return op.OperationType==D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP?op.Map.hAllocation:
            op.OperationType==D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP_PROTECT?op.MapProtect.hAllocation:0;
    };
    for(UINT i=0;i<a.NumOperations;++i){
        const auto& op=a.Operations[i];UINT64 base=0,bytes=0,offset=0,part=0;bool backed=true;
        switch(op.OperationType){
        case D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP:
            base=op.Map.BaseAddress;bytes=op.Map.SizeInBytes;
            offset=op.Map.AllocationOffsetInBytes;part=op.Map.AllocationSizeInBytes;break;
        case D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP_PROTECT:
            base=op.MapProtect.BaseAddress;bytes=op.MapProtect.SizeInBytes;
            offset=op.MapProtect.AllocationOffsetInBytes;part=op.MapProtect.AllocationSizeInBytes;
            if(!backed_protection(op.MapProtect.Protection))return E_INVALIDARG;
            break;
        case D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP:
            base=op.Unmap.BaseAddress;bytes=op.Unmap.SizeInBytes;backed=false;
            if(!unbacked_protection(op.Unmap.Protection))return E_INVALIDARG;
            break;
        default:return E_NOTIMPL;
        }
        if(!extent(base,bytes))return E_INVALIDARG;
        auto found=containing(base,bytes);
        if(!found || found->busy || (range && found!=range))return E_INVALIDARG;
        range=found;
        // A part of 0 stands for the whole extent; a smaller part repeats over it.
        if(backed && (!backing(op) || (offset&(kPage-1)) || (part&(kPage-1)) || part>bytes ||
           (part && bytes%part) || offset>UINT64_MAX-(part?part:bytes)))return E_INVALIDARG;
    }
    // Everything the callback names is held until it returns: a call that re-enters the bridge, or
    // one on another thread, cannot release the backing, the range, the fence or the context under it.
    for(UINT i=0;i<a.NumOperations;++i){
        const auto handle=backing(a.Operations[i]);
        if(handle && !borrow(handle)){
            for(UINT j=0;j<i;++j)if(const auto taken=backing(a.Operations[j]))give_back(taken);
            return E_INVALIDARG;
        }
    }
    ++range->borrowed;sync->busy=true;
    HANDLE context_handle=nullptr;
    if(ctx){ctx->busy=true;context_handle=ctx->handle;}
    held.release();
    HRESULT hr;
    if(ctx){
        // The callback's request is not the kernel's: full context handle, other field widths.
        D3DDDICB_UPDATEGPUVIRTUALADDRESS b{};b.hContext=context_handle;b.hFenceObject=a.hFenceObject;
        b.NumOperations=a.NumOperations;b.Operations=a.Operations;b.FenceValue=a.FenceValue;
        hr=kernel_.pfnUpdateGpuVirtualAddressCb?kernel_.pfnUpdateGpuVirtualAddressCb(runtime_.handle,&b):E_NOTIMPL;
    }else hr=hooks_.queue(hooks_.userdata,BC250_HOST_UpdateGpuVirtualAddress,argument);
    held.acquire();
    if(ctx)ctx->busy=false;
    sync->busy=false;--range->borrowed;
    for(UINT i=0;i<a.NumOperations;++i)if(const auto taken=backing(a.Operations[i]))give_back(taken);
    held.release();
    // S_OK is admission to the queue, not completion. Any other success is not a defined answer.
    if(SUCCEEDED(hr) && hr!=S_OK)return remove_device();
    return hr;
}
HostedDispatch::Sync* HostedDispatch::find_sync(D3DKMT_HANDLE handle) noexcept {
    if(!handle)return nullptr;
    for(auto sync=sync_buckets_[hash_handle(handle,kSyncBuckets-1u)];sync;sync=sync->hash_next)
        if(sync->handle==handle)return sync;
    return nullptr;
}
HostedDispatch::Sync* HostedDispatch::find_sync_id(uint64_t id) noexcept {
    if(!id)return nullptr;
    for(auto sync=syncs_;sync;sync=sync->next)if(sync->id==id)return sync;
    return nullptr;
}
// The marks of device-progress.h: one per monitored fence whose published value it has not reached. A fence
// whose destroy is in flight gets a mark with no value read (its CPU page may already be unmapped); the mark
// is satisfied when the fence is gone, which the ICD does only after waiting for it (radv_wddm2_cs.c:198).
void HostedDispatch::progress_snapshot(ProgressSnapshot* out) noexcept {
    if(!out)return;
    *out={};
    AcquireSRWLockShared(&lock_);
    for(auto sync=syncs_;sync;sync=sync->next){
        const UINT64 published=sync->published.load(std::memory_order_acquire);
        if(sync->type!=D3DDDI_MONITORED_FENCE || !published || !sync->id)continue;
        if(!sync->busy && sync->cpu){
            const UINT64 value=*sync->cpu;MemoryBarrier();
            // A fence that caught up needs no mark. A fence reading UINT64_MAX keeps one (BD-201 R4): this
            // proof releases memory (heap-import.cpp:253 gates the quarantine release on it), UINT64_MAX in
            // a fence value is our own loss convention and no documented value (the documented UINT64_MAX
            // is a MonitoredValue with no waiters, native-gpu-fence-objects.md:46, another field), and a
            // device on its way to removal has not promised that the GPU stopped reading. The reading
            // removes the device through CHECK_STATUS; it never stands for retirement.
            if(value!=UINT64_MAX && value>=published)continue;
        }
        if(out->count==kMaxProgressMarks){out->complete=false;break;}
        out->marks[out->count++]={sync->id,published};
    }
    ReleaseSRWLockShared(&lock_);
}
bool HostedDispatch::progress_retired(const ProgressSnapshot* snapshot) noexcept {
    if(!snapshot || !snapshot->complete)return false;
    bool retired=true;
    AcquireSRWLockShared(&lock_);
    for(unsigned i=0;i<snapshot->count && retired;++i){
        auto sync=find_sync_id(snapshot->marks[i].sync);
        if(!sync)continue;                       // destroyed after the snapshot: its work retired with it
        if(sync->busy || !sync->cpu){retired=false;continue;}
        const UINT64 value=*sync->cpu;MemoryBarrier();
        // UINT64_MAX proves nothing (progress_snapshot above), so the mark is not reached.
        if(value==UINT64_MAX || value<snapshot->marks[i].value)retired=false;
    }
    ReleaseSRWLockShared(&lock_);
    return retired;
}
ProgressSource HostedDispatch::progress_source() noexcept {
    return {this,
        [](void* owner,ProgressSnapshot* out) noexcept {static_cast<HostedDispatch*>(owner)->progress_snapshot(out);},
        [](void* owner,const ProgressSnapshot* snapshot) noexcept {
            return static_cast<HostedDispatch*>(owner)->progress_retired(snapshot);}};
}
// Never under lock_: the runtime's error callback is a callback like any other. A replay worker leaves the callback
// to report_deferred_removal.
HRESULT HostedDispatch::remove_device(int site) noexcept {
    char name[48];std::snprintf(name,sizeof(name),"hosted-remove-device:%d",site);
    ddi_failure_note(name,D3DDDIERR_DEVICEREMOVED);
    ddi_chain_failure(name,D3DDDIERR_DEVICEREMOVED);
    if(worker_==this){
        if(!lost_.exchange(true))removal_deferred_.store(true,std::memory_order_release);
        return D3DDDIERR_DEVICEREMOVED;
    }
    if(!lost_.exchange(true) && user_.pfnSetErrorCb){
        ddi_chain_failure("hosted-remove-callback",D3DDDIERR_DEVICEREMOVED);
        user_.pfnSetErrorCb(runtime_,D3DDDIERR_DEVICEREMOVED);
    }
    return D3DDDIERR_DEVICEREMOVED;
}
void HostedDispatch::report_deferred_removal() noexcept {
    if(!removal_deferred_.load(std::memory_order_acquire) || worker_==this || !removal_deferred_.exchange(false))return;
    ddi_failure_note("hosted-remove-device:deferred",D3DDDIERR_DEVICEREMOVED);
    if(user_.pfnSetErrorCb){
        ddi_chain_failure("hosted-deferred-callback",D3DDDIERR_DEVICEREMOVED);
        user_.pfnSetErrorCb(runtime_,D3DDDIERR_DEVICEREMOVED);
    }
}
// What a recording call of the engine may need on a replay worker: device-level memory and CPU-side sync work. No
// context, submission, GPU wait or signal, progress publication or queue operation (engine-ddi replay.h, R4).
bool HostedDispatch::worker_admits(uint32_t op) noexcept {
    switch(op){
    case BC250_HOST_CREATE_PAGING:case BC250_HOST_DESTROY_PAGING:case BC250_HOST_CHECK_STATUS:
    case BC250_HOST_REPORT_LOST:
#ifdef BC250_HOST_RETAG_ALLOCATION
    case BC250_HOST_RETAG_ALLOCATION:
#endif
    case BC250_HOST_CreateAllocation2:case BC250_HOST_DestroyAllocation2:case BC250_HOST_ReserveGpuVirtualAddress:
    case BC250_HOST_MapGpuVirtualAddress:case BC250_HOST_FreeGpuVirtualAddress:case BC250_HOST_MakeResident:
    case BC250_HOST_Evict:case BC250_HOST_Lock2:case BC250_HOST_Unlock2:
    case BC250_HOST_CreateSynchronizationObject2:case BC250_HOST_DestroySynchronizationObject:
    case BC250_HOST_WaitForSynchronizationObjectFromCpu:case BC250_HOST_SignalSynchronizationObjectFromCpu:
    case BC250_HOST_GetDeviceState:return true;
    default:return false;
    }
}
// BD-179: true when the adapter of this device left the system after the check had seen it there. One thread reads
// the adapter list at most once in kAdapterCheckMs; every other call reads only the state. A gone adapter was
// stopped, and the stop resets it (DxgkDdiStopDevice, nc-dispmprt-dxgkddi_stop_device.md at windows-driver-docs-ddi
// 7515063), so no work of this device runs any more and none of its fences will move.
bool HostedDispatch::adapter_left() noexcept {
    const UINT64 luid=adapter_luid_.load(std::memory_order_relaxed);
    if(!luid)return false;
    const unsigned before=adapter_state_.load(std::memory_order_acquire);
    if(before==kAdapterLeft)return true;
    const ULONGLONG now=GetTickCount64();
    ULONGLONG due=adapter_next_check_ms_.load(std::memory_order_relaxed);
    if(now<due || !adapter_next_check_ms_.compare_exchange_strong(due,now+kAdapterCheckMs,std::memory_order_relaxed))
        return false;
    using bc250::umd::AdapterPresence;
    const AdapterPresence presence=bc250::umd::probe_adapter_presence(luid,
        adapter_kmt_?*adapter_kmt_:bc250::umd::system_adapter_presence_kmt());
    if(presence==AdapterPresence::present){
        unsigned unchecked=kAdapterUnchecked;
        (void)adapter_state_.compare_exchange_strong(unchecked,kAdapterSeen,std::memory_order_acq_rel);
        return false;
    }
    if(presence!=AdapterPresence::gone || before!=kAdapterSeen)return false;
    adapter_state_.store(kAdapterLeft,std::memory_order_release);
    // One line in both flavours, as the D3D11 shell writes (BD-179): the loss has no other trace in a release build.
    static std::atomic<unsigned> notes{16};
    if(notes.fetch_sub(1,std::memory_order_relaxed)>0){
        char line[160];
        std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 BD-179: the adapter of this device left the system: luid=%llx "
            "thread=%lu\n",static_cast<unsigned long long>(luid),static_cast<unsigned long>(GetCurrentThreadId()));
        OutputDebugStringA(line);
    }
    return true;
}
bc250_host HostedDispatch::descriptor(uint64_t luid,void* identity) noexcept {
    adapter_luid_.store(luid,std::memory_order_relaxed);
    bc250_host host{};host.sType=BC250_HOST_STYPE;host.version=BC250_HOST_VERSION;
    host.size=sizeof(host);host.adapter_luid=luid;host.identity=identity;
    host.userdata=this;host.dispatch=dispatch;return host;
}
HostedDispatch::Context* HostedDispatch::context(uint32_t token) noexcept {
    for(auto& ctx:contexts_)if(ctx.handle && ctx.token==token)return &ctx;
    return nullptr;
}
UINT32 HostedDispatch::next_render_cb_sequence() noexcept {
    if(hooks_.next_sequence)return hooks_.next_sequence(hooks_.userdata);
    UINT32 current=fallback_sequence_.load(std::memory_order_relaxed);
    for(;;){
        const UINT32 next=(current==0xFFFFFFFFu)?0x80000001u:(current+1u);
        if(fallback_sequence_.compare_exchange_weak(current,next,std::memory_order_relaxed))return current;
    }
}
HRESULT HostedDispatch::internal_queue(uint32_t op,void* argument) noexcept {
    auto delegate=[&]() noexcept {return hooks_.queue?hooks_.queue(hooks_.userdata,op,argument):E_NOTIMPL;};
#define KT_QUEUE(name,args) (kernel_.pfn##name##Cb?kernel_.pfn##name##Cb(runtime_.handle,args):E_NOTIMPL)
    if(op==BC250_HOST_CREATE_QUEUE_CONTEXT || op==BC250_HOST_DESTROY_QUEUE_CONTEXT){
        auto& wrapper=*static_cast<bc250_host_queue_context*>(argument);
        if(wrapper.queue)return delegate();
        if(!wrapper.arguments)return E_INVALIDARG;
        if(op==BC250_HOST_CREATE_QUEUE_CONTEXT){
            auto& a=*static_cast<D3DKMT_CREATECONTEXTVIRTUAL*>(wrapper.arguments);
            Held held(lock_);
            if(a.hContext || next_context_==0x7fffffffu)return E_INVALIDARG;
            Context* ctx=nullptr;for(auto& entry:contexts_)if(!entry.handle && !entry.busy && !entry.borrowed){ctx=&entry;break;}
            if(!ctx)return E_OUTOFMEMORY;
            ctx->busy=true;held.release();
            D3DDDICB_CREATECONTEXTVIRTUAL b{};b.NodeOrdinal=a.NodeOrdinal;b.EngineAffinity=a.EngineAffinity;b.Flags=a.Flags;
            b.pPrivateDriverData=a.pPrivateDriverData;b.PrivateDriverDataSize=a.PrivateDriverDataSize;
            HRESULT hr=KT_QUEUE(CreateContextVirtual,&b);
            held.acquire();ctx->busy=false;
            if(SUCCEEDED(hr)){
                ctx->handle=b.hContext;ctx->token=0x80000000u|++next_context_;
                const bool created=ctx->handle!=nullptr;const uint32_t token=ctx->token;
                held.release();
                if(!created)return remove_device();a.hContext=token;
            }
            return hr;
        }
        auto& a=*static_cast<D3DKMT_DESTROYCONTEXT*>(wrapper.arguments);
        Held held(lock_);
        auto ctx=context(a.hContext);
        if(!ctx || ctx->busy || ctx->borrowed)return E_INVALIDARG;
        D3DDDICB_DESTROYCONTEXT b{};b.hContext=ctx->handle;
        ctx->busy=true;held.release();
        HRESULT hr=KT_QUEUE(DestroyContext,&b);
        held.acquire();ctx->busy=false;
        if(hr==S_OK)ctx->reset();return hr;
    }
    if(op==BC250_HOST_WaitForSynchronizationObjectFromGpu){
        auto& a=*static_cast<D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*>(argument);
        // Internal context tokens always have bit 31 set; application queue tokens (HostedQueue) have bit 31 clear.
        // Delegate application queues directly without acquiring HostedDispatch::lock_.
        if(!(a.hContext&0x80000000u))return delegate();
        Held held(lock_);
        auto ctx=context(a.hContext);
        if(!ctx){held.release();return delegate();}
        if(ctx->busy || !a.ObjectCount || !a.ObjectHandleArray || !a.MonitoredFenceValueArray)return E_INVALIDARG;
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU b{};b.hContext=ctx->handle;
        b.ObjectCount=a.ObjectCount;b.ObjectHandleArray=a.ObjectHandleArray;b.MonitoredFenceValueArray=a.MonitoredFenceValueArray;
        const bool shared=lend(*ctx);held.release();note_shared(shared);
        HRESULT hr=KT_QUEUE(WaitForSynchronizationObjectFromGpu,&b);
        held.acquire();give(*ctx);return hr;
    }
    if(op==BC250_HOST_SignalSynchronizationObjectFromGpu2){
        auto& a=*static_cast<D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2*>(argument);
        // The hosted ICD sets AllowFenceRewind on every GPU signal: a Vulkan timeline lets a queue that waits for N
        // and signals N+1 be submitted before the queue that signals N (wait-before-signal). The flag lets the
        // kernel queue a value behind one already queued (d3dukmdt.h, D3DDDICB_SIGNALFLAGS). It goes to the
        // runtime callback unchanged; every other flag is refused.
        D3DDDICB_SIGNALFLAGS rewind{};rewind.AllowFenceRewind=1;
        if(!a.BroadcastContextCount || a.BroadcastContextCount>D3DDDI_MAX_BROADCAST_CONTEXT ||
           (a.Flags.Value&~rewind.Value) || !a.ObjectCount || !a.ObjectHandleArray || !a.MonitoredFenceValueArray)
            return E_INVALIDARG;
        if(!a.BroadcastContextArray)return E_INVALIDARG;
        if(!(a.BroadcastContextArray[0]&0x80000000u))return delegate();
        HANDLE handles[D3DDDI_MAX_BROADCAST_CONTEXT]{};Context* named[D3DDDI_MAX_BROADCAST_CONTEXT]{};
        Held held(lock_);
        for(UINT i=0;i<a.BroadcastContextCount;++i){
            auto ctx=context(a.BroadcastContextArray[i]);if(!ctx){held.release();return delegate();}
            if(ctx->busy)return E_INVALIDARG;
            named[i]=ctx;handles[i]=ctx->handle;
        }
        bool shared=false;for(UINT i=0;i<a.BroadcastContextCount;++i)shared|=lend(*named[i]);
        held.release();note_shared(shared);
        D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 b{};b.ObjectCount=a.ObjectCount;b.ObjectHandleArray=a.ObjectHandleArray;
        b.BroadcastContextCount=a.BroadcastContextCount;b.BroadcastContextArray=handles;b.MonitoredFenceValueArray=a.MonitoredFenceValueArray;
        b.Flags.AllowFenceRewind=a.Flags.AllowFenceRewind;
        HRESULT hr=KT_QUEUE(SignalSynchronizationObjectFromGpu2,&b);
        held.acquire();for(UINT i=0;i<a.BroadcastContextCount;++i)give(*named[i]);
        return hr;
    }
    if(op==BC250_HOST_SubmitCommand){
        auto& a=*static_cast<D3DKMT_SUBMITCOMMAND*>(argument);
        if(!a.BroadcastContextCount || a.BroadcastContextCount>D3DDDI_MAX_BROADCAST_CONTEXT || a.NumPrimaries>D3DDDI_MAX_WRITTEN_PRIMARIES ||
           a.Flags.NullRendering || a.Flags.PresentRedirected || a.Flags.NoKmdAccess || a.Flags.Reserved || a.PresentHistoryToken || a.NumHistoryBuffers)return E_NOTIMPL;
        if(!(a.BroadcastContext[0]&0x80000000u))return delegate();
        D3DDDICB_SUBMITCOMMAND b{};b.Commands=a.Commands;b.CommandLength=a.CommandLength;
        b.pPrivateDriverData=a.pPrivateDriverData;b.PrivateDriverDataSize=a.PrivateDriverDataSize;b.BroadcastContextCount=a.BroadcastContextCount;
        Context* named[D3DDDI_MAX_BROADCAST_CONTEXT]{};
        Held held(lock_);
        for(UINT i=0;i<a.BroadcastContextCount;++i){
            auto ctx=context(a.BroadcastContext[i]);if(!ctx){held.release();return delegate();}
            if(ctx->busy)return E_INVALIDARG;
            named[i]=ctx;b.BroadcastContext[i]=ctx->handle;
        }
        bool shared=false;for(UINT i=0;i<a.BroadcastContextCount;++i)shared|=lend(*named[i]);
        held.release();note_shared(shared);
        b.NumPrimaries=a.NumPrimaries;for(UINT i=0;i<a.NumPrimaries;++i)b.WrittenPrimaries[i]=a.WrittenPrimaries[i];
        // BD-052: this is a submission on an internal context of the engine or the ICD, which the runtime
        // never sees and never makes wait for a paging operation of this driver. Order it behind the
        // driver's own paging work before it reaches the kernel; trial 153 is the fault this prevents (a GPU
        // job wrote a mapped range 2 ms after its map fence). The hook is outside the lock, because it takes
        // the heap imports' lock and may make a runtime callback, and nothing is submitted if it fails.
        HRESULT hr=S_OK;
        if(hooks_.order)
            for(UINT i=0;i<a.BroadcastContextCount && SUCCEEDED(hr);++i){
                UINT64 synced=named[i]->synced_paging_fence.load(std::memory_order_acquire);
                const UINT64 before=synced;
                hr=hooks_.order(hooks_.userdata,b.BroadcastContext[i],&synced);
                if(SUCCEEDED(hr) && synced>before){
                    UINT64 seen=named[i]->synced_paging_fence.load(std::memory_order_relaxed);
                    while(synced>seen && !named[i]->synced_paging_fence.compare_exchange_weak(
                        seen,synced,std::memory_order_release,std::memory_order_relaxed)){}
                }
            }
        if(FAILED(hr)){
            held.acquire();for(UINT i=0;i<a.BroadcastContextCount;++i)give(*named[i]);
            return hr;
        }
        b.RenderCBSequence=next_render_cb_sequence();
        hr=KT_QUEUE(SubmitCommand,&b);
        held.acquire();for(UINT i=0;i<a.BroadcastContextCount;++i)give(*named[i]);
        return hr;
    }
    return delegate();
#undef KT_QUEUE
}
HRESULT HostedDispatch::operation(uint32_t op,void* argument) noexcept {
    if(op==BC250_HOST_CHECK_STATUS){
#ifdef BC250_HOST_STATUS_QUERY_STYPE
        if(argument){
            const auto& q=*static_cast<const bc250_host_status_query*>(argument);
            if(q.sType==BC250_HOST_STATUS_QUERY_STYPE && q.size==sizeof(bc250_host_status_query) &&
               q.flags==BC250_HOST_STATUS_FAST && q.reserved==0){
                if(lost())return D3DDDIERR_DEVICEREMOVED;
                if(adapter_left())return remove_device();
                return S_OK;
            }
        }
#endif
        // Full status check (argument == nullptr or non-fast query): shared hold, sync/paging UINT64_MAX scan,
        // and BD-179 adapter-presence check.
        bool removed=false;
        AcquireSRWLockShared(&lock_);
        // Not while the paging queue's destroy is in flight: the kernel may have unmapped its fence page.
        if(!paging_busy_ && paging_.cpu_address && *static_cast<const volatile UINT64*>(paging_.cpu_address)==UINT64_MAX)removed=true;
        for(auto sync=syncs_;sync && !removed;sync=sync->next)if(!sync->busy && sync->cpu && *sync->cpu==UINT64_MAX)removed=true;
        ReleaseSRWLockShared(&lock_);
        if(removed)return remove_device();
        if(lost())return D3DDDIERR_DEVICEREMOVED;
        // BD-179: the fences of a stopped adapter never read the lost-device value, so the fence reads above never
        // see that loss. The hosted ICD asks this status between the slices of its CPU fence wait.
        if(adapter_left())return remove_device();
        return S_OK;
    }
    if(op==BC250_HOST_REPORT_LOST)return remove_device();
    if(!argument)return E_INVALIDARG;
    if(lost())return D3DDDIERR_DEVICEREMOVED;
    // Validate both internal and application queue progress before delegation. The fence stays
    // named (borrowed) until the publication returns, so that its CPU mapping outlives the call.
    // Queue hooks must not retain the borrowed CPU mapping after this call.
    if(op==BC250_HOST_PUBLISH_PROGRESS){
        const auto& a=*static_cast<const bc250_host_progress*>(argument);
        auto publish_max=[](std::atomic<UINT64>& dst,UINT64 val) noexcept {
            UINT64 cur=dst.load(std::memory_order_relaxed);
            while(val>cur && !dst.compare_exchange_weak(
                cur,val,std::memory_order_acq_rel,std::memory_order_relaxed)){}
        };
        if(!(a.context&0x80000000u)){
            // Application queue hot path: shared lock_ + atomic Sync::borrowed/published removes both
            // exclusive device-wide SRWLock acquisitions on every submit.
            AcquireSRWLockShared(&lock_);
            Sync* sync=find_sync(a.sync);
            if(!sync || sync->busy || sync->type!=D3DDDI_MONITORED_FENCE || !sync->cpu ||
               sync->cpu!=a.cpu_address || !a.value || a.value==UINT64_MAX){
                ReleaseSRWLockShared(&lock_);
                return E_INVALIDARG;
            }
            sync->borrowed.fetch_add(1u,std::memory_order_acq_rel);
            ReleaseSRWLockShared(&lock_);
            const HRESULT hr=hooks_.queue?hooks_.queue(hooks_.userdata,op,argument):E_NOTIMPL;
            // Device-wide progress (device-progress.h): sync stays live while borrowed > 0. Update
            // published before decrementing borrowed so DestroySynchronizationObject observes borrowed == 0
            // strictly after our final touch of sync.
            if(hr==S_OK)publish_max(sync->published,a.value);
            sync->borrowed.fetch_sub(1u,std::memory_order_release);
            return hr;
        }
        Sync* sync=nullptr;
        {
            Held held(lock_);
            sync=find_sync(a.sync);
            if(!sync || sync->busy || sync->type!=D3DDDI_MONITORED_FENCE || !sync->cpu ||
               sync->cpu!=a.cpu_address || !a.value || a.value==UINT64_MAX)return E_INVALIDARG;
            if(auto ctx=context(a.context)){
                if(ctx->busy ||
                   (ctx->progress.sync && (ctx->progress.sync!=a.sync || ctx->progress.value>=a.value)))
                    return E_INVALIDARG;
                ctx->progress=a;
                publish_max(sync->published,a.value);
                return S_OK;
            }
            sync->borrowed.fetch_add(1u,std::memory_order_acq_rel);
        }
        const HRESULT hr=hooks_.queue?hooks_.queue(hooks_.userdata,op,argument):E_NOTIMPL;
        if(hr==S_OK)publish_max(sync->published,a.value);
        sync->borrowed.fetch_sub(1u,std::memory_order_release);
        return hr;
    }
#define KT_CALL(name,args) (kernel_.pfn##name##Cb?kernel_.pfn##name##Cb(runtime_.handle,args):E_NOTIMPL)
    switch(op){
    case BC250_HOST_CREATE_PAGING:{
        if(hooks_.paging)return hooks_.paging(hooks_.userdata,op,argument);
        {Held held(lock_);if(paging_.queue || paging_busy_)return E_UNEXPECTED;paging_busy_=true;}
        D3DDDICB_CREATEPAGINGQUEUE b{};b.Priority=D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        HRESULT hr=KT_CALL(CreatePagingQueue,&b);
        bc250_host_paging created{};
        {Held held(lock_);paging_busy_=false;
         if(hr==S_OK){paging_={b.hPagingQueue,b.hSyncObject,b.FenceValueCPUVirtualAddress};created=paging_;}}
        if(hr==S_OK){*static_cast<bc250_host_paging*>(argument)=created;
            if(!created.queue || !created.sync || !created.cpu_address)return remove_device();}
        return hr;
    }
    case BC250_HOST_DESTROY_PAGING:{
        if(hooks_.paging)return hooks_.paging(hooks_.userdata,op,argument);
        const auto queue=static_cast<bc250_host_paging*>(argument)->queue;
        {Held held(lock_);
         if(!paging_.queue || paging_busy_ || queue!=paging_.queue || allocations_ || reservations_)return E_INVALIDARG;
         paging_busy_=true;}
        D3DDDI_DESTROYPAGINGQUEUE b{};b.hPagingQueue=queue;
        HRESULT hr=KT_CALL(DestroyPagingQueue,&b);
        Held held(lock_);paging_busy_=false;if(hr==S_OK)paging_={};return hr;
    }
    case BC250_HOST_MakeResident:{
        if(hooks_.paging)return hooks_.paging(hooks_.userdata,op,argument);
        auto& a=*static_cast<D3DDDI_MAKERESIDENT*>(argument);
        if(!a.NumAllocations || !a.AllocationList || a.Flags.Reserved)return E_INVALIDARG;
        const UINT count=a.NumAllocations;
        // The allocations named stay (borrowed) until the call returns.
        {Held held(lock_);
         if(!paging_.queue || paging_busy_ || a.hPagingQueue!=paging_.queue)return E_INVALIDARG;
         // A record whose own create or destroy is in flight is refused, as borrow() refuses it: a destroy
         // that already passed its borrowed check must not find a new borrower when it retakes the lock.
         for(UINT i=0;i<count;++i){const auto r=find(a.AllocationList[i]);if(!r || r->busy)return E_INVALIDARG;}
         for(UINT i=0;i<count;++i)++find(a.AllocationList[i])->borrowed;}
        HRESULT hr=KT_CALL(MakeResident,&a);
        {Held held(lock_);for(UINT i=0;i<count;++i)if(const auto r=find(a.AllocationList[i]))--r->borrowed;}
        if((hr==S_OK || hr==E_PENDING) && (a.NumAllocations!=count ||
           (hr==E_PENDING && (!a.PagingFenceValue || a.PagingFenceValue==UINT64_MAX))))return remove_device();
        // S_OK is immediately resident; only E_PENDING defines this output.
        // RADV combines it with the mapping fence for every success.
        if(hr==S_OK)a.PagingFenceValue=0;
        return hr;
    }
    case BC250_HOST_Evict:{
        if(hooks_.paging)return hooks_.paging(hooks_.userdata,op,argument);
        auto& a=*static_cast<D3DKMT_EVICT*>(argument);
        if(!a.NumAllocations || !a.AllocationList || a.Flags.Reserved)return E_INVALIDARG;
        const UINT count=a.NumAllocations;
        {Held held(lock_);
         for(UINT i=0;i<count;++i){const auto r=find(a.AllocationList[i]);if(!r || r->busy)return E_INVALIDARG;}
         for(UINT i=0;i<count;++i)++find(a.AllocationList[i])->borrowed;}
        D3DDDICB_EVICT b{};b.NumAllocations=count;b.AllocationList=a.AllocationList;b.Flags=a.Flags;
        HRESULT hr=KT_CALL(Evict,&b);
        {Held held(lock_);for(UINT i=0;i<count;++i)if(const auto r=find(a.AllocationList[i]))--r->borrowed;}
        a.NumBytesToTrim=b.NumBytesToTrim;return hr;
    }
    case BC250_HOST_CREATE_QUEUE_CONTEXT:case BC250_HOST_DESTROY_QUEUE_CONTEXT:
    case BC250_HOST_CreateContextVirtual:case BC250_HOST_DestroyContext:
    case BC250_HOST_WaitForSynchronizationObjectFromGpu:case BC250_HOST_SignalSynchronizationObjectFromGpu:
    case BC250_HOST_SignalSynchronizationObjectFromGpu2:case BC250_HOST_SubmitCommand:
    case BC250_HOST_SubmitCommandEx:
    case BC250_HOST_CreateHwQueue:case BC250_HOST_DestroyHwQueue:case BC250_HOST_SubmitCommandToHwQueue:
    case BC250_HOST_SubmitWaitForSyncObjectsToHwQueue:case BC250_HOST_SubmitSignalSyncObjectsToHwQueue:
        return internal_queue(op,argument);
    case BC250_HOST_UpdateGpuVirtualAddress:return update(argument);
    case BC250_HOST_ReserveGpuVirtualAddress:{
        auto& a=*static_cast<D3DDDI_RESERVEGPUVIRTUALADDRESS*>(argument);
        const bool fixed=a.BaseAddress!=0;
        // Reserved0, Reserved1 and Reserved2 are the obsolete reservation type, driver protection
        // and paging fence.
        if(!a.Size || (a.Size&(kGranule-1)) || (a.BaseAddress&(kGranule-1)) || a.Reserved0 || a.Reserved1 ||
           a.Reserved2)return E_INVALIDARG;
        if(fixed){
            if(a.BaseAddress>UINT64_MAX-a.Size)return E_INVALIDARG;
        }else if((a.MinimumAddress&(kGranule-1)) || (a.MaximumAddress&(kGranule-1)) ||
                 (a.MaximumAddress && (a.MaximumAddress<=a.MinimumAddress ||
                  a.MaximumAddress-a.MinimumAddress<a.Size)))return E_INVALIDARG;
        auto range=new(std::nothrow) Reservation;if(!range)return E_OUTOFMEMORY;
        {Held held(lock_);
         // A lost range is refused as well: the bridge does not own it, so it never reserves it (BD-201).
         if(fixed && (owned(a.BaseAddress,a.Size,nullptr) || lost_range(a.BaseAddress,a.Size))){
             held.release();delete range;return E_INVALIDARG;}
         // Tracking storage exists before the runtime may reserve anything.
         range->busy=true;link_dlist(reservations_,range);}
        D3DDDI_RESERVEGPUVIRTUALADDRESS b{};b.BaseAddress=a.BaseAddress;b.MinimumAddress=a.MinimumAddress;
        b.MaximumAddress=a.MaximumAddress;b.Size=a.Size;
        HRESULT hr=KT_CALL(ReserveGpuVirtualAddress,&b);
        Held held(lock_);range->busy=false;
        if(FAILED(hr)){unlink(range);held.release();delete range;return hr;}
        // The runtime holds a reservation now, whatever it answered: the record stays.
        const UINT64 va=b.VirtualAddress;
        const bool placed=va && !(va&(kGranule-1)) && va<=UINT64_MAX-a.Size &&
            (fixed?va==a.BaseAddress:(va>=a.MinimumAddress && (!a.MaximumAddress || va+a.Size<=a.MaximumAddress)));
        const bool free_extent=placed && !owned(va,a.Size,range);
        range->va=va;range->bytes=a.Size;
        if(hr==S_OK && free_extent)res_insert(range);
        held.release();
        if(hr!=S_OK || !free_extent)return remove_device();
        a.VirtualAddress=va;a.PagingFenceValue=b.PagingFenceValue;
        capture_reserved(va,a.Size);
        return S_OK;
    }
    case BC250_HOST_CreateAllocation2:{
        auto& a=*static_cast<D3DKMT_CREATEALLOCATION*>(argument);
        auto flags=a.Flags;flags.CreateResource=0;flags.NonSecure=0;
        D3DKMT_CREATEALLOCATIONFLAGS zero_flags{};
        if(a.hResource || a.hGlobalShare || a.NumAllocations!=1 || !a.pAllocationInfo2 ||
           std::memcmp(&flags,&zero_flags,sizeof(flags)) || (a.PrivateDriverDataSize&&!a.pPrivateDriverData))return E_INVALIDARG;
        const auto& input=*a.pAllocationInfo2;
        if(input.hAllocation || input.Flags.Value || (input.PrivateDriverDataSize&&!input.pPrivateDriverData))return E_INVALIDARG;
        auto record=new(std::nothrow) Allocation(runtime_,user_);if(!record)return E_OUTOFMEMORY;
        // Tracking storage exists before the runtime may allocate anything.
        {Held held(lock_);record->busy=true;link_dlist(allocations_,record);}
        D3D12DDI_ALLOCATION_INFO_0022 info{};
        info.pSystemMem=input.pSystemMem;info.pPrivateDriverData=input.pPrivateDriverData;
        info.PrivateDriverDataSize=input.PrivateDriverDataSize;info.VidPnSourceId=input.VidPnSourceId;info.Priority=input.Priority;
        D3D12DDICB_ALLOCATE_0022 request{};request.pPrivateDriverData=a.pPrivateDriverData;
        request.PrivateDriverDataSize=a.PrivateDriverDataSize;request.NumAllocations=1;request.pAllocationInfo=&info;
        HRESULT hr=record->owner.open(request);
        Held held(lock_);record->busy=false;
        if(FAILED(hr)){unlink(record);held.release();delete record;return hr;}
        record->handle=record->owner.handle();
        index_alloc(record);
        if(tag_target_==this && tag_value_!=0)record->owner_tag=tag_value_;
        const D3DKMT_HANDLE handle=record->handle;const auto address=record->owner.address();
        held.release();
        a.pAllocationInfo2->hAllocation=handle;a.pAllocationInfo2->GpuVirtualAddress=address;
        // Native hKMResource is reserved. Internal allocations are released by handle list.
        a.hResource=0;
        capture_created(handle);
        return S_OK;
    }
    case BC250_HOST_DestroyAllocation2:{
        auto& a=*static_cast<D3DKMT_DESTROYALLOCATION2*>(argument);
        // BD-200: AssumeNotInUse is the one flag admitted (D3DDDICB_DESTROYALLOCATION2FLAGS, d3dukmdt.h line
        // 579, WDK 10.0.26100: AssumeNotInUse 0x1, SynchronousDestroy 0x2, Reserved, SystemUseOnly). The ICD
        // sets it only for a BO it held until the progress values captured at its destroy retired
        // (radv_wddm2_bo.c, buffer_destroy_queued), and it goes to the runtime as ASSUME_NOT_IN_USE alone.
        // Every other bit stays refused.
        D3DDDICB_DESTROYALLOCATION2FLAGS assume{};assume.AssumeNotInUse=1;
        if(a.hResource || (a.Flags.Value&~assume.Value) || a.AllocationCount!=1 || !a.phAllocationList)return E_INVALIDARG;
        const bool not_in_use=a.Flags.AssumeNotInUse;
        Held held(lock_);
        auto record=find(a.phAllocationList[0]);
        if(!record || record->busy || record->borrowed || record->locked)return E_INVALIDARG;
        // BD-201: a live mapping no longer refuses the destroy. An ordinary allocation's range is
        // "allocated by the API" and "is freed when the allocation ... is destroyed" (d3dkmthk.md:13809-13810,
        // MapGpuVirtualAddress remarks), so the ICD hands the range to the deferred destruction instead of
        // freeing it first. freeing takes the extent out of owned() before the lock goes, because the runtime
        // releases the range somewhere inside the callback and may hand it to a map or a reservation on
        // another thread before this thread takes lock_ again (trial 172 removed the device at the map check).
        // With flags 0 VidMm keeps deferring the destruction until the commands queued on this device before
        // the request have finished (d3dukmdt.md:3398-3402). With AssumeNotInUse it does not wait for them
        // (d3dukmdt.md:3403): the ICD has proven that none of them uses the allocation.
        // What the destroy does not do: unmap a reservation's MAP_PROTECT views of this allocation. Those PTEs
        // live in a UMD reservation, which no allocation destroy frees; Vulkan requires the application to
        // unbind sparse memory before it frees the memory.
        record->busy=record->freeing=true;va_remove(record);held.release();
        HRESULT hr=record->owner.close(native12::ReleaseForm::Handle,
                                       not_in_use?native12::Retirement::NotInUse:native12::Retirement::Unknown);
        held.acquire();record->busy=false;
        // Success means the request was accepted, not that the memory came back.
        const D3DKMT_HANDLE handle=record->handle;
        if(SUCCEEDED(hr)){unlink(record);held.release();delete record;capture_destroyed(handle);return hr;}
        // Refused: the record keeps its handle, so a later destroy can retry it and teardown counts it. Its
        // range is lost, not owned again (review of design R v2): the runtime may have released the range
        // before it failed, and handed it to a map on another thread while this thread was outside the lock,
        // so the bridge cannot claim it back. lost keeps it out of owned() and out of the free below for good,
        // and counts it. The device is never removed over this.
        if(!record->lost){record->lost=true;++lost_alloc_count_;}
        record->freeing=false;
        const UINT64 lost=record->bytes;held.release();
        // Caller disowned this allocation when invoking DestroyAllocation2; remove it from capture so a
        // VRAM->GTT retry does not report a disowned zero-size entry alongside the surviving fallback BO.
        capture_destroyed(handle);
        lost_ranges_.fetch_add(1,std::memory_order_relaxed);
        lost_bytes_.fetch_add(lost,std::memory_order_relaxed);
        ddi_chain_failure("hosted-destroy-lost-va",hr,BC250_HOST_DestroyAllocation2);
        return hr;
    }
    case BC250_HOST_MapGpuVirtualAddress:{
        auto& a=*static_cast<D3DDDI_MAPGPUVIRTUALADDRESS*>(argument);
        if(!a.SizeInPages || a.SizeInPages>UINT64_MAX/kPage)return E_INVALIDARG;
        const UINT64 bytes=a.SizeInPages*kPage;
        Held held(lock_);
        if(!hooks_.paging && (!paging_.queue || paging_busy_ || a.hPagingQueue!=paging_.queue))return E_INVALIDARG;
        Reservation* range=nullptr;
        if(a.BaseAddress){
            if(!extent(a.BaseAddress,bytes))return E_INVALIDARG;
            range=containing(a.BaseAddress,bytes);
            // An extent that leaves its reservation, or enters one from outside, has no owner. A lost range
            // is refused here too: it is not ours to place anything in (lost_range()).
            if(!range && (owned(a.BaseAddress,bytes,nullptr) || lost_range(a.BaseAddress,bytes)))return E_INVALIDARG;
        }
        if(range){
            // A view inside a reservation: zero pages, or an allocation whose own ordinary
            // mapping, if it has one, is not touched. One allocation may have many such views.
            if(range->busy)return E_INVALIDARG;
            const bool zero=!a.hAllocation;
            if(zero){
                D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE only{};only.Zero=1;
                if(a.Protection.Value!=only.Value || a.OffsetInPages || a.DriverProtection)return E_INVALIDARG;
            }else if(!backed_protection(a.Protection) || a.OffsetInPages>UINT64_MAX/kPage-a.SizeInPages ||
                     !borrow(a.hAllocation))return E_INVALIDARG;
            ++range->borrowed;held.release();
            HRESULT hr=KT_CALL(MapGpuVirtualAddress,&a);
            held.acquire();--range->borrowed;if(!zero)give_back(a.hAllocation);held.release();
            if((hr==S_OK || hr==E_PENDING) && (a.VirtualAddress!=a.BaseAddress ||
               (hr==E_PENDING && (!a.PagingFenceValue || a.PagingFenceValue==UINT64_MAX))))return remove_device();
            return hr;
        }
        auto record=find(a.hAllocation);
        if(!record || record->busy || record->va)return E_INVALIDARG;
        record->busy=true;held.release();
        HRESULT hr=KT_CALL(MapGpuVirtualAddress,&a);
        held.acquire();record->busy=false;
        bool malformed=false;
        if(hr==S_OK || hr==E_PENDING){record->va=a.VirtualAddress;record->bytes=bytes;
            // Without a fixed base the answer lies inside the limits that were asked for.
            const bool outside=!a.BaseAddress && extent(record->va,bytes) && (record->va<a.MinimumAddress ||
                (a.MaximumAddress && (a.MaximumAddress<bytes || record->va>a.MaximumAddress-bytes)));
            malformed=!extent(record->va,bytes) || (a.BaseAddress && record->va!=a.BaseAddress) || outside ||
               owned(record->va,bytes,record) ||
               (hr==E_PENDING && (!a.PagingFenceValue || a.PagingFenceValue==UINT64_MAX));
            if(!malformed)va_insert(record);}
        held.release();
        if(malformed)return remove_device();
        if(hr==S_OK || hr==E_PENDING)capture_mapped(a.hAllocation,a.VirtualAddress,bytes);
        return hr;
    }
    case BC250_HOST_FreeGpuVirtualAddress:{
        auto& a=*static_cast<D3DKMT_FREEGPUVIRTUALADDRESS*>(argument);Allocation* record=nullptr;
        D3DDDICB_FREEGPUVIRTUALADDRESS b{};b.BaseAddress=a.BaseAddress;b.Size=a.Size;
        Held held(lock_);
        // An extent being freed is skipped: its address may already belong to a newer record (owned()). A
        // reservation the bridge still owns comes first, and one that lost its range in its own refused free
        // answers the retry of exactly that extent, as an allocation's mapping does below. A reservation
        // needs no second flag for that: no destroy takes a reservation, so its only loss is its own free
        // and its only way back is that same free.
        Reservation* reservation=res_find_exact(a.BaseAddress,a.Size);
        if(!reservation && lost_res_count_)
            for(auto r=reservations_;r;r=r->next)
                if(r->va && !r->freeing && r->lost && r->va==a.BaseAddress && r->bytes==a.Size){reservation=r;break;}
        if(reservation){
            if(reservation->busy || reservation->borrowed)return E_INVALIDARG;
            // Frees the range and every view inside it; updates still queued for it are ignored.
            reservation->busy=reservation->freeing=true;res_remove(reservation);held.release();
            HRESULT hr=KT_CALL(FreeGpuVirtualAddress,&b);
            held.acquire();reservation->busy=reservation->freeing=false;
            const UINT64 res_base=reservation->va;
            const UINT64 res_bytes=reservation->bytes;
            if(hr==S_OK){unlink(reservation);held.release();delete reservation;capture_freed_reservation(res_base,res_bytes);return hr;}
            // Refused: the runtime may have freed the range inside the callback. The bridge stops claiming
            // it and everything the ICD placed in it - owned() ignores the reservation and every mapping
            // inside it, containing() no longer finds it, so a view or an update in that range is refused,
            // and lost_range() refuses every fixed request over it. The retry above is the way back.
            if(!reservation->lost){
                reservation->lost=true;++lost_res_count_;held.release();
                capture_freed_reservation(res_base,res_bytes);
                lost_ranges_.fetch_add(1,std::memory_order_relaxed);
                lost_bytes_.fetch_add(res_bytes,std::memory_order_relaxed);
                ddi_chain_failure("hosted-free-lost-reservation",hr,BC250_HOST_FreeGpuVirtualAddress);
            }
            return hr;
        }
        // A record the bridge still owns comes first. A record that lost its range in its OWN free is
        // accepted after it, and only for the retry of exactly that extent (BD-201): the ICD's answer to a
        // failed free is that same free again. A range lost by a destroy is never freed here, because the
        // destroy takes the range with the allocation. The live record wins when both match, because after a
        // loss the live one is the extent's real owner.
        record=va_find_exact(a.BaseAddress,a.Size);
        if(!record && lost_alloc_count_)
            for(auto r=allocations_;r;r=r->next)
                if(r->va && !r->freeing && r->lost && r->lost_by_free &&
                   r->va==a.BaseAddress && r->bytes==a.Size){record=r;break;}
        if(!record || record->busy || record->borrowed || record->locked)return E_INVALIDARG;
        record->busy=record->freeing=true;va_remove(record);held.release();
        HRESULT hr=KT_CALL(FreeGpuVirtualAddress,&b);
        held.acquire();record->busy=record->freeing=false;
        // A failed free loses the extent, exactly as a failed destroy does: the runtime may have freed the
        // range before it reported the failure, and handed it to a map on another thread while this thread
        // was outside the lock, so the bridge stops claiming it (owned() ignores it, lost_range() refuses
        // every fixed request over it) and counts it. What a lost range keeps, and a destroy-lost one does
        // not need, is this one way out: the match above accepts it for the retry of exactly its own extent,
        // which is the ICD's answer to a failed free. The retry clears the loss with the range.
        const D3DKMT_HANDLE handle=record->handle;
        if(hr==S_OK){
            if(record->lost && lost_alloc_count_)--lost_alloc_count_;
            record->va=record->bytes=0;record->lost=record->lost_by_free=false;held.release();capture_unmapped(handle);return hr;
        }
        if(!record->lost){
            record->lost=record->lost_by_free=true;++lost_alloc_count_;const UINT64 lost=record->bytes;held.release();
            capture_unmapped(handle);
            lost_ranges_.fetch_add(1,std::memory_order_relaxed);
            lost_bytes_.fetch_add(lost,std::memory_order_relaxed);
            ddi_chain_failure("hosted-free-lost-va",hr,BC250_HOST_FreeGpuVirtualAddress);
        }
        return hr;
    }
    case BC250_HOST_Lock2:{
        auto& a=*static_cast<D3DKMT_LOCK2*>(argument);
        Held held(lock_);
        auto record=find(a.hAllocation);
        if(!record || record->busy || record->locked)return E_INVALIDARG;
        D3DDDICB_LOCK2 b{};b.hAllocation=a.hAllocation;b.Flags.Value=a.Flags.Value;
        record->busy=true;held.release();
        HRESULT hr=KT_CALL(Lock2,&b);
        held.acquire();record->busy=false;
        if(hr==S_OK){record->locked=true;held.release();a.pData=b.pData;if(!b.pData)return remove_device();}
        return hr;
    }
    case BC250_HOST_Unlock2:{
        auto& a=*static_cast<D3DKMT_UNLOCK2*>(argument);
        Held held(lock_);
        auto record=find(a.hAllocation);
        if(!record || record->busy || !record->locked)return E_INVALIDARG;
        D3DDDICB_UNLOCK2 b{};b.hAllocation=a.hAllocation;
        record->busy=true;held.release();
        HRESULT hr=KT_CALL(Unlock2,&b);
        held.acquire();record->busy=false;
        if(hr==S_OK)record->locked=false;return hr;
    }
#ifdef BC250_HOST_RETAG_ALLOCATION
    case BC250_HOST_RETAG_ALLOCATION:{
        const auto& a=*static_cast<const bc250_host_retag*>(argument);
        if(a.sType!=BC250_HOST_RETAG_STYPE || a.size!=sizeof(bc250_host_retag))
            return E_INVALIDARG;
        if(a.action==BC250_HOST_RETAG_PROBE)return a.handle==0?S_OK:E_INVALIDARG;
        if(!a.handle || (a.action!=BC250_HOST_RETAG_RELEASE && a.action!=BC250_HOST_RETAG_ACQUIRE))
            return E_INVALIDARG;
        UINT64 va=0,bytes=0;
        {
            Held held(lock_);
            auto record=find(a.handle);
            if(!record || record->busy || record->freeing || record->lost)return E_INVALIDARG;
            if(a.action==BC250_HOST_RETAG_RELEASE){
                record->owner_tag=0;
            }else{
                record->owner_tag=(tag_target_==this && tag_value_!=0)?tag_value_:0u;
                va=record->va;bytes=record->bytes;
            }
        }
        if(a.action==BC250_HOST_RETAG_RELEASE){
            capture_destroyed(a.handle);
        }else{
            capture_destroyed(a.handle);
            capture_created(a.handle);
            if(va && bytes)capture_mapped(a.handle,va,bytes);
        }
        return S_OK;
    }
#endif
    case BC250_HOST_CreateSynchronizationObject2:{
        auto& a=*static_cast<D3DKMT_CREATESYNCHRONIZATIONOBJECT2*>(argument);
        if(a.Info.Flags.Shared || a.Info.Flags.NtSecuritySharing)return E_NOTIMPL;
        if(a.hSyncObject)return E_INVALIDARG;
        auto sync=new(std::nothrow) Sync;if(!sync)return E_OUTOFMEMORY;
        {Held held(lock_);sync->busy=true;link_dlist(syncs_,sync);}
        D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 b{};b.Info=a.Info;
        HRESULT hr=KT_CALL(CreateSynchronizationObject2,&b);
        Held held(lock_);sync->busy=false;
        if(hr!=S_OK){unlink(sync);held.release();delete sync;return hr;}
        const bool duplicate=find_sync(b.hSyncObject)!=nullptr;
        sync->handle=b.hSyncObject;sync->type=b.Info.Type;sync->id=++next_sync_;
        if(!duplicate)index_sync(sync);
        if(sync->type==D3DDDI_MONITORED_FENCE)sync->cpu=static_cast<const volatile UINT64*>(b.Info.MonitoredFence.FenceValueCPUVirtualAddress);
        const bool malformed=!sync->handle || duplicate || (sync->type==D3DDDI_MONITORED_FENCE && !sync->cpu);
        held.release();
        if(malformed)return remove_device();
        a.Info=b.Info;a.hSyncObject=b.hSyncObject;return S_OK;
    }
    case BC250_HOST_DestroySynchronizationObject:{
        D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT b{};
        b.hSyncObject=static_cast<D3DKMT_DESTROYSYNCHRONIZATIONOBJECT*>(argument)->hSyncObject;
        Held held(lock_);
        auto sync=find_sync(b.hSyncObject);if(!sync || sync->busy || sync->borrowed.load(std::memory_order_acquire))return E_INVALIDARG;
        sync->busy=true;held.release();
        HRESULT hr=KT_CALL(DestroySynchronizationObject,&b);
        held.acquire();sync->busy=false;
        if(hr==S_OK){
            for(auto& ctx:contexts_)if(ctx.progress.sync==b.hSyncObject)ctx.progress={};
            unlink(sync);held.release();delete sync;
        }
        return hr;
    }
    case BC250_HOST_WaitForSynchronizationObjectFromCpu:{
        auto& a=*static_cast<D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU*>(argument);
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU b{};
        b.ObjectCount=a.ObjectCount;b.ObjectHandleArray=a.ObjectHandleArray;b.FenceValueArray=a.FenceValueArray;
        b.hAsyncEvent=a.hAsyncEvent;b.Flags=a.Flags;return KT_CALL(WaitForSynchronizationObjectFromCpu,&b);
    }
    case BC250_HOST_SignalSynchronizationObjectFromCpu:{
        auto& a=*static_cast<D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU*>(argument);
        // The hosted ICD sets AllowFenceRewind on every CPU signal (vkSignalSemaphore), as on its GPU signals.
        // The callback's D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU has no flags member, and needs none here:
        // the ICD signals only a value above the fence's current one (VUID-VkSemaphoreSignalInfo-value-03258),
        // which rewinds nothing ("the fence can be rewound to a queued fence that is behind the current one",
        // D3DDDICB_SIGNALFLAGS). Every other flag is refused.
        D3DDDICB_SIGNALFLAGS rewind{};rewind.AllowFenceRewind=1;
        if(a.Flags.Value&~rewind.Value)return E_NOTIMPL;
        D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU b{};b.ObjectCount=a.ObjectCount;
        b.ObjectHandleArray=a.ObjectHandleArray;b.FenceValueArray=a.FenceValueArray;return KT_CALL(SignalSynchronizationObjectFromCpu,&b);
    }
    default:return E_NOTIMPL;
    }
#undef KT_CALL
}
int32_t HostedDispatch::dispatch(void* userdata,uint32_t op,void* argument) noexcept {
    auto self=static_cast<HostedDispatch*>(userdata);
    if(!self || !self->active_.load(std::memory_order_acquire) || !self->runtime_.handle || !self->domain_.entered())
        return static_cast<int32_t>(0xc000000du);
    if(worker_==self && !worker_admits(op)){
        char name[40];std::snprintf(name,sizeof(name),"replay-worker-op:%u",op);
        ddi_failure_note(name,E_INVALIDARG);return static_cast<int32_t>(0xc000000du);
    }
    return self->complete_operation(op,self->operation(op,argument));
}
int32_t HostedDispatch::complete_operation(uint32_t op,HRESULT hr) noexcept {
    if(!active_.load(std::memory_order_acquire) || !runtime_.handle || !domain_.entered())
        return static_cast<int32_t>(0xc000000du);
    if(FAILED(hr) && hr!=E_PENDING)ddi_chain_failure("hosted-hresult",hr,op);
    if(hr==D3DDDIERR_DEVICEREMOVED || hr==DXGI_ERROR_DEVICE_REMOVED || hr==DXGI_ERROR_DEVICE_RESET || hr==DXGI_ERROR_DEVICE_HUNG){
        remove_device();return static_cast<int32_t>(0xc00002b6u);}
    if(hr==E_PENDING && (op==BC250_HOST_MapGpuVirtualAddress || op==BC250_HOST_MakeResident))return 0x103;
    if(hr==S_OK)return 0;
    return static_cast<int32_t>(hr==E_NOTIMPL?0xc00000bbu:hr==E_INVALIDARG?0xc000000du:hr==E_OUTOFMEMORY?0xc0000017u:0xc0000001u);
}
}
