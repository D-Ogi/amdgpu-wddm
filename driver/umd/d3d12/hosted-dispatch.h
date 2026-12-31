/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "allocation.h"
#include "device-progress.h"
#include "../dxvk/runtime-domain.h"
#include <bc250_host_bootstrap.h>
#include <atomic>

namespace bc250::umd {struct AdapterPresenceKmt;}
namespace native12 {
// Exact operation/argument ABI comes from the Mesa header used by this build.
// Hooks return HRESULT (not NTSTATUS), synchronously in the entered DDI scope.
// Optional paging override: 1/2/21/22. Queue fallback: 3/6/7/25/26/31..35/40..44.
// Device-owned internal paging and null-cookie contexts use KT callbacks directly.
// Non-null queue cookies require the root's validated queue-registry hook.
using HostedOperation = HRESULT (*)(void*,uint32_t,void*) noexcept;
// Backing of another owner on this device (an imported heap). borrow admits only an allocation that
// is complete, not retired and not in a callback, and holds it against release until give_back.
// One give_back per admitted borrow; the same handle may be borrowed more than once.
using HostedBorrow = bool (*)(void*,D3DKMT_HANDLE) noexcept;
using HostedReturn = void (*)(void*,D3DKMT_HANDLE) noexcept;
// BD-052: orders one internal submission after the driver's own paging work, for a context the runtime
// never sees and therefore never makes wait (trial 153). It receives the kernel context handle and an optional
// per-context synced paging fence value, is called once per named context before the submission reaches the
// kernel, and answers S_FALSE when nothing was needed. A failure fails the submission: the ICD must not submit
// work this driver could not order.
using HostedOrder = HRESULT (*)(void*,HANDLE,UINT64*) noexcept;
// BD-506: device-wide monotonic non-zero RenderCBSequence allocator (0x80000001u..0xFFFFFFFFu).
using HostedNextSequence = UINT32 (*)(void*) noexcept;
// BD-455 / Fast-Path 1D: optional zero-call TLS query for the current thread's command-pool allocation tag,
// read only on rare WDDM CreateAllocation2 / RETAG syscalls instead of invoking a setter on every draw.
using HostedCurrentAllocTag = uint32_t (*)(void*) noexcept;
struct HostedDispatchHooks {
    void* userdata{};
    HostedOperation paging{};
    HostedOperation queue{};
    HostedBorrow borrow{};
    HostedReturn give_back{};
    HostedOrder order{};
    HostedNextSequence next_sequence{};
    HostedCurrentAllocTag current_alloc_tag{};
};

// Device-lifetime owner for internal ICD allocations. Callbacks arrive on every DDI thread of the
// device at once; each one runs in its own thread's entered domain (permission, not a lock). lock_
// guards the lists, their records and the contexts, and is a leaf: it is never held across a runtime
// callback, a hook or the error report. A record that a callback names is marked (busy, borrowed)
// under the lock before the callback and released under it afterwards. A busy record (its own create
// or destroy in flight) refuses every other call, as a re-entrant one always was; a borrowed record
// admits further borrows and refuses its destruction, and the release of an allocation's address,
// until they return. The one lock taken under lock_ is the heap
// imports' own leaf lock, through hooks_.borrow and hooks_.give_back. The owner stops engine workers
// before destruction and calls discard_metadata only after every call has returned.
// No destructor callback, KMT fallback, fabricated runtime queue, or successful
// response for an unsupported operation. Internal KT callbacks take hRTDevice;
// application queue hooks must use their real runtime queue ownership.
// Address ranges have two owners: an allocation's ordinary mapping and a reservation. No extent
// belongs to both. An extent stops being owned when its release starts, because the runtime may hand it
// out again before that callback returns: its own free callback, or, for an allocation's ordinary mapping,
// the destroy callback the API-allocated range goes with (BD-201; d3dkmthk.md:13809-13810). A destroy
// therefore admits a record whose mapping is still live. A refused destroy keeps the record and its handle,
// so the destroy can be retried, but its range stays lost: the runtime may have released and handed it out
// before the failure, so the bridge never owns, frees or asks for that range again, and counts it
// (lost_va_ranges). What is mapped inside a reservation is not
// recorded: the bridge checks extents and handles when a call is admitted and holds them only for the length of the runtime callback.
// Update admits MAP, MAP_PROTECT and UNMAP of one reservation per call; COPY and DoNotWait refuse.
class HostedDispatch final {
    struct Allocation;
    struct Reservation;
    struct Sync;
    bc250::umd::RuntimeDomain& domain_;
    D3D12DDI_HRTDEVICE runtime_{};
    D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 user_{};
    D3DDDI_DEVICECALLBACKS kernel_{};
    HostedDispatchHooks hooks_{};
    SRWLOCK lock_=SRWLOCK_INIT;
    // Under lock_ from here to paging_busy_.
    static constexpr uint32_t kAllocBuckets=256u;
    static constexpr uint32_t kTagBuckets=256u;
    static constexpr uint32_t kSyncBuckets=64u;
    Allocation* allocations_{};
    Allocation* alloc_buckets_[kAllocBuckets]{};
    Allocation* tag_buckets_[kTagBuckets]{};    // intrusive hash buckets for allocations with owner_tag != 0
    Allocation* va_root_{};                     // augmented AVL interval tree of live (va && !freeing && !lost) allocations
    uint32_t lost_alloc_count_{};               // count of Allocation records with lost == true
    Reservation* reservations_{};
    Sync* syncs_{};
    Sync* sync_buckets_[kSyncBuckets]{};
    uint64_t next_sync_{};                      // identity of each monitored fence (ProgressMark::sync)
    void index_alloc(Allocation* record) noexcept;
    void set_alloc_tag(Allocation* record,uint32_t new_tag) noexcept;
    void index_sync(Sync* sync) noexcept;
    void va_insert(Allocation* record) noexcept;
    void va_remove(Allocation* record) noexcept;
    Allocation* va_find_exact(UINT64 base,UINT64 bytes) const noexcept;
    bool va_overlaps(UINT64 base,UINT64 bytes,const void* except) const noexcept;
    Sync* find_sync(D3DKMT_HANDLE handle) noexcept;
    Sync* find_sync_id(uint64_t id) noexcept;
    // busy: its own create or destroy callback is in flight. borrowed: callbacks that name it, made by
    // user, the thread of the first one still in flight (for the HCONTEXT note in hosted-dispatch.cpp).
    struct Context {
        HANDLE handle{};uint32_t token{};bool busy{};unsigned borrowed{};DWORD user{};
        bc250_host_progress progress{};
        std::atomic<UINT64> synced_paging_fence{0};
        void reset() noexcept {
            handle=nullptr;token=0;busy=false;borrowed=0;user=0;progress={};
            synced_paging_fence.store(0,std::memory_order_relaxed);
        }
    };
    Context contexts_[16]{};
    uint32_t next_context_{};
    bc250_host_paging paging_{};
    bool paging_busy_{};                        // the paging queue's create or destroy is in flight
    Context* context(uint32_t token) noexcept;
    HRESULT internal_queue(uint32_t op,void* argument) noexcept;
    std::atomic<UINT32> fallback_sequence_{0x80000001u};
    UINT32 next_render_cb_sequence() noexcept;
    std::atomic<bool> lost_{false};
    std::atomic<bool> active_{true};
    // BD-179: the check that the adapter of this device is still in the system (../dxvk/adapter-presence.h). A PnP
    // restart of the display device stops the adapter and starts a new one with a new LUID, and the kernel ends no
    // wait on a fence of the old adapter. The host status reads the kernel's adapter list
    // at most once in kAdapterCheckMs; the check arms only when it first finds the adapter, so a LUID that the list
    // never had reports no loss. adapter_state_ is one of AdapterCheck.
    enum AdapterCheck : unsigned {kAdapterUnchecked=0,kAdapterSeen=1,kAdapterLeft=2};
    static constexpr ULONGLONG kAdapterCheckMs=500;
    const UINT64 adapter_luid_;
    std::atomic<ULONGLONG> adapter_next_check_ms_{0};
    std::atomic<unsigned> adapter_state_{kAdapterUnchecked};
    const bc250::umd::AdapterPresenceKmt* adapter_kmt_{};  // null: the entries of gdi32.dll
    bool adapter_left() noexcept;
    // BD-201: VA ranges a refused DestroyAllocation2 left behind, written under lock_ and read without it.
    // Cumulative, never decremented: once the runtime may have handed a range out, the bridge cannot know
    // it back, and a later successful retry of that destroy does not undo the event.
    std::atomic<unsigned> lost_ranges_{0};
    std::atomic<UINT64> lost_bytes_{0};
    std::atomic<uint64_t> last_tag_query_visited_{0};
    // The replay worker of this thread (WorkerScope), and a removal it found, which a DDI thread reports.
    inline static thread_local const HostedDispatch* worker_{};
    std::atomic<bool> removal_deferred_{false};
    struct CaptureSink;
    inline static thread_local CaptureSink* capture_{};
    inline static thread_local const HostedDispatch* tag_target_{};
    inline static thread_local uint32_t tag_value_{};
    uint32_t active_allocation_tag() const noexcept {
        if(tag_target_==this && tag_value_!=0)return tag_value_;
        return hooks_.current_alloc_tag?hooks_.current_alloc_tag(hooks_.userdata):0u;
    }
    void capture_created(D3DKMT_HANDLE handle) noexcept;
    void capture_mapped(D3DKMT_HANDLE handle,UINT64 va,UINT64 bytes) noexcept;
    void capture_unmapped(D3DKMT_HANDLE handle) noexcept;
    void capture_destroyed(D3DKMT_HANDLE handle) noexcept;
    void capture_reserved(UINT64 va,UINT64 bytes) noexcept;
    void capture_freed_reservation(UINT64 va,UINT64 bytes) noexcept;
    Allocation* find(D3DKMT_HANDLE handle) noexcept;
    Reservation* containing(UINT64 base,UINT64 bytes) noexcept;
    // BD-201: a reservation whose own free was refused, which overlaps this extent. Such a range and
    // everything inside it is no longer the bridge's (owned(), containing(), lost_range()).
    const Reservation* lost_reservation(UINT64 base,UINT64 bytes) const noexcept;
    bool owned(UINT64 base,UINT64 bytes,const void* except) const noexcept;
    bool lost_range(UINT64 base,UINT64 bytes) const noexcept;
    // Under lock_. An internal allocation is held by its record; another owner's by hooks_.
    bool borrow(D3DKMT_HANDLE handle) noexcept;
    void give_back(D3DKMT_HANDLE handle) noexcept;
    void unlink(Allocation*) noexcept;
    void unlink(Reservation*) noexcept;
    void unlink(Sync*) noexcept;
    HRESULT update(void* argument) noexcept;
    HRESULT operation(uint32_t op,void* argument) noexcept;
    HRESULT remove_device(int site=__builtin_LINE()) noexcept;
public:
    // adapter_luid is the adapter of the device. 0 makes no adapter check (BD-179), and only a test gives it.
    HostedDispatch(bc250::umd::RuntimeDomain& domain,UINT64 adapter_luid,D3D12DDI_HRTDEVICE runtime,
                   const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062& user,
                   const D3DDDI_DEVICECALLBACKS& kernel,HostedDispatchHooks hooks={}) noexcept;
    ~HostedDispatch();
    HostedDispatch(const HostedDispatch&)=delete;
    HostedDispatch& operator=(const HostedDispatch&)=delete;
    static int32_t dispatch(void* userdata,uint32_t op,void* argument) noexcept;
    // The HRESULT of an owned heap's Lock2/Unlock2 has the same loss, worker-callback and NTSTATUS rules
    // as an operation above. Call while entered; this does not grant callback authority of its own.
    int32_t complete_operation(uint32_t op,HRESULT hr) noexcept;
    // The device-wide progress of every context of this device (device-progress.h): the published value of
    // each monitored fence the ICD has not reached yet. Both take lock_ alone, never a hook, so a caller
    // outside this module may hold no lock of its own (the heap imports' lock is a leaf).
    void progress_snapshot(ProgressSnapshot* out) noexcept;
    bool progress_retired(const ProgressSnapshot* snapshot) noexcept;
    ProgressSource progress_source() noexcept;
    // Terminal metadata release only, after all calls/workers stop. Returns the
    // unresolved allocation/reservation/context/paging/sync count; does not claim OS allocation reclamation.
    unsigned discard_metadata() noexcept;
    bool lost() const noexcept {return lost_.load();}
    // BD-179: the adapter of this device left the system after the check had seen it there.
    bool adapter_gone() const noexcept {return adapter_state_.load(std::memory_order_acquire)==kAdapterLeft;}
    // BD-179: the kernel entries of the adapter check. Only the tests set them, before the first host call.
    void set_adapter_presence_kmt(const bc250::umd::AdapterPresenceKmt* kmt) noexcept {adapter_kmt_=kmt;}
    // BD-179, tests only: the next host status reads the adapter list, without the wait of kAdapterCheckMs.
    void adapter_check_due() noexcept {adapter_next_check_ms_.store(0,std::memory_order_relaxed);}
    // BD-201 accounting of the VA the bridge stopped owning because a DestroyAllocation2 was refused. The
    // allocation handles behind them are still counted by discard_metadata at teardown.
    unsigned lost_va_ranges() const noexcept {return lost_ranges_.load(std::memory_order_relaxed);}
    UINT64 lost_va_bytes() const noexcept {return lost_bytes_.load(std::memory_order_relaxed);}
    // A deferred-replay worker of engine-ddi (set_replay_policy) on this thread, inside its device's runtime domain:
    // the engine's recording may allocate, map, lock and wait on the CPU through this dispatch, as a DDI thread's
    // does, while every context, submission, GPU-side sync and queue operation refuses with a failure note
    // (replay-worker-op:<op>). A removal the worker finds marks the device lost at once and is reported to the
    // runtime by report_deferred_removal on a DDI thread: the worker makes no runtime error callback.
    class WorkerScope final {
        const HostedDispatch* previous_;
    public:
        explicit WorkerScope(const HostedDispatch& dispatch) noexcept:previous_(worker_) {worker_=&dispatch;}
        ~WorkerScope() {worker_=previous_;}
        WorkerScope(const WorkerScope&)=delete;
        WorkerScope& operator=(const WorkerScope&)=delete;
    };
    static bool worker_admits(uint32_t op) noexcept;
    // On a DDI thread of the device: the runtime's error callback for a removal a worker found, once.
    void report_deferred_removal() noexcept;
    // BD-455: synchronous thread-scoped capture of internal WDDM allocations created and mapped on this
    // HostedDispatch during an engine object creation (shader-visible descriptor heaps and query heaps).
    // Fixed-capacity caller-owned storage, zero heap allocation, and save/restore nesting like WorkerScope.
    static constexpr uint32_t kMaxCapturedAllocations=4;
    struct CapturedAllocation {
        D3DKMT_HANDLE handle{};
        UINT64 va{};
        UINT64 bytes{};
    };
private:
    struct CaptureSink {
        const HostedDispatch* target{};
        CapturedAllocation* entries{};
        uint32_t capacity{};
        uint32_t count{};
    };
public:
    class AllocationCaptureScope final {
        CaptureSink sink_{};
        CaptureSink* previous_{};
        uint32_t* out_count_{};
    public:
        AllocationCaptureScope(const HostedDispatch& dispatch,CapturedAllocation* entries,
                               uint32_t capacity,uint32_t* out_count=nullptr) noexcept
            :sink_{&dispatch,entries,entries?capacity:0u,0u},previous_(capture_),out_count_(out_count) {
            if(out_count_)*out_count_=0;
            capture_=&sink_;
        }
        ~AllocationCaptureScope() {
            capture_=previous_;
            if(out_count_)*out_count_=sink_.count;
        }
        AllocationCaptureScope(const AllocationCaptureScope&)=delete;
        AllocationCaptureScope& operator=(const AllocationCaptureScope&)=delete;
        uint32_t count() const noexcept {return sink_.count;}
    };
    // BD-455: thread-scoped owner tagging on live HostedDispatch::Allocation records for objects whose
    // internal allocations grow and shrink across calls (command pools / command allocators). Tags attach at
    // CreateAllocation2 and follow the live allocation table automatically across Map/Free/Destroy on any
    // thread, so destroyed or disowned handles can never be reported stale.
    uint32_t set_thread_allocation_tag(uint32_t tag) noexcept {
        const uint32_t previous=(tag_target_==this)?tag_value_:0u;
        if(tag){
            tag_target_=this;
            tag_value_=tag;
        }else if(tag_target_==this){
            tag_target_=nullptr;
            tag_value_=0u;
        }
        return previous;
    }
    class AllocationTagScope final {
        const HostedDispatch* previous_target_{};
        uint32_t previous_tag_{};
    public:
        AllocationTagScope(const HostedDispatch& dispatch,uint32_t tag) noexcept
            :previous_target_(tag_target_),previous_tag_(tag_value_) {
            tag_target_=tag?&dispatch:nullptr;
            tag_value_=tag;
        }
        ~AllocationTagScope() {
            tag_target_=previous_target_;
            tag_value_=previous_tag_;
        }
        AllocationTagScope(const AllocationTagScope&)=delete;
        AllocationTagScope& operator=(const AllocationTagScope&)=delete;
    };
    uint32_t query_tagged_allocations(uint32_t tag,CapturedAllocation* out,uint32_t capacity) noexcept;
    uint64_t last_tagged_query_visited() const noexcept {return last_tag_query_visited_.load(std::memory_order_relaxed);}
};
}
