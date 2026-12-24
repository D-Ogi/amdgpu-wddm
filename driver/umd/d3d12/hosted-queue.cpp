// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "hosted-queue.h"
#include <d3dkmthk.h>
#include <memory>
#include <new>

namespace native12 {
struct HostedQueue::Call {HostedQueue* self;Alias* alias;uint32_t op;void* argument;};
HostedQueue::HostedQueue(bc250::umd::RuntimeDomain& domain,QueueEngineRegistry& registry,Device& device,
                         OrderSubmission order,void* order_user) noexcept
    :domain_(domain),registry_(registry),device_(device),runtime_device_(device.runtime.handle),
    submit_(device.kernel_callbacks.pfnSubmitCommandCb),wait_(device.kernel_callbacks.pfnWaitForSynchronizationObjectFromGpuCb),
    signal_(device.kernel_callbacks.pfnSignalSynchronizationObjectFromGpu2Cb),
    update_(device.kernel_callbacks.pfnUpdateGpuVirtualAddressCb),
    order_(order),order_user_(order_user) {}
HostedQueue::Alias* HostedQueue::find(uint32_t token) noexcept {
    if(!token || (token&0x80000000u))return nullptr;
    for(auto& alias:aliases_)if(alias.cookie && alias.token==token)return &alias;
    return nullptr;
}
unsigned HostedQueue::discard_metadata() noexcept {
    // The caller has already excluded all callers. No callback runs here.
    AcquireSRWLockExclusive(&lock_);active_=false;unsigned count=0;
    for(auto& alias:aliases_){if(alias.cookie)++count;alias.reset();}
    ReleaseSRWLockExclusive(&lock_);return count;
}
HRESULT HostedQueue::dispatch(void* user,uint32_t op,void* argument) noexcept {
    auto self=static_cast<HostedQueue*>(user);
    if(!self || !self->domain_.entered() || !argument || !self->runtime_device_)return E_INVALIDARG;
    if(self->device_.lost.load())return D3DDDIERR_DEVICEREMOVED;
    return self->invoke(op,argument);
}
HRESULT HostedQueue::invoke(uint32_t op,void* argument) noexcept {
    bool create=op==BC250_HOST_CREATE_QUEUE_CONTEXT;
    bool destroy=op==BC250_HOST_DESTROY_QUEUE_CONTEXT;
    void* cookie=nullptr;uint32_t token=0;void* payload=argument;
    if(create || destroy){
        auto& wrapper=*static_cast<bc250_host_queue_context*>(argument);
        if(!wrapper.queue || !wrapper.arguments)return E_INVALIDARG;
        cookie=wrapper.queue;payload=wrapper.arguments;
        if(create){
            // The exact BC2C request of the queue's context, or for a COMPUTE or COPY queue inside its
            // create the GFX/node 0 or COMPUTE/node 2 request that opens it (QueueEngineRegistry::bind_context).
            // Aliasing cannot silently change node/engine/context policy.
            const HRESULT admitted=registry_.bind_context(cookie,device_,*static_cast<D3DKMT_CREATECONTEXTVIRTUAL*>(payload));
            if(admitted!=S_OK)return admitted;
        }else token=static_cast<D3DKMT_DESTROYCONTEXT*>(payload)->hContext;
    }else if(op==BC250_HOST_PUBLISH_PROGRESS)token=static_cast<bc250_host_progress*>(payload)->context;
    else if(op==BC250_HOST_WaitForSynchronizationObjectFromGpu)token=static_cast<D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*>(payload)->hContext;
    else if(op==BC250_HOST_SignalSynchronizationObjectFromGpu2){
        const auto& a=*static_cast<D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2*>(payload);
        if(a.BroadcastContextCount!=1 || !a.BroadcastContextArray)return E_NOTIMPL;
        token=a.BroadcastContextArray[0];
    }else if(op==BC250_HOST_SubmitCommand){
        const auto& a=*static_cast<D3DKMT_SUBMITCOMMAND*>(payload);
        if(a.BroadcastContextCount!=1)return E_NOTIMPL;token=a.BroadcastContext[0];
    }else if(op==BC250_HOST_SubmitCommandEx){
        const auto& ex=*static_cast<const bc250_host_submit_ex*>(payload);
        if(ex.version!=BC250_HOST_SUBMIT_EX_VERSION || ex.size!=sizeof(bc250_host_submit_ex) ||
           !ex.submit || ex.reserved!=0)return E_INVALIDARG;
        const auto& a=*static_cast<const D3DKMT_SUBMITCOMMAND*>(ex.submit);
        if(a.BroadcastContextCount!=1)return E_NOTIMPL;
        token=a.BroadcastContext[0];
    }else if(op==BC250_HOST_UpdateGpuVirtualAddress)token=static_cast<D3DKMT_UPDATEGPUVIRTUALADDRESS*>(payload)->hContext;
    else return E_NOTIMPL;

    Alias* alias=nullptr;
    if(create || destroy){
        AcquireSRWLockExclusive(&lock_);
        if(!active_){ReleaseSRWLockExclusive(&lock_);return E_UNEXPECTED;}
        if(create){
            for(auto& entry:aliases_)if(entry.cookie==cookie){ReleaseSRWLockExclusive(&lock_);return E_UNEXPECTED;}
            if(next_token_==0x7fffffffu){ReleaseSRWLockExclusive(&lock_);return E_OUTOFMEMORY;}
            for(auto& entry:aliases_)if(!entry.cookie){alias=&entry;break;}
            if(!alias){ReleaseSRWLockExclusive(&lock_);return E_OUTOFMEMORY;}
            alias->cookie=cookie;alias->token=++next_token_;alias->busy.store(true,std::memory_order_release);
        }else{
            alias=find(token);
            if(!alias || alias->cookie!=cookie){ReleaseSRWLockExclusive(&lock_);return E_INVALIDARG;}
            if(alias->busy.load(std::memory_order_acquire)){ReleaseSRWLockExclusive(&lock_);return E_PENDING;}
            alias->busy.store(true,std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&lock_);
        Call call{this,alias,op,payload};
        HRESULT hr=registry_.with_binding(alias->cookie,device_,pinned,&call);
        AcquireSRWLockExclusive(&lock_);
        if(create && hr==S_OK)static_cast<D3DKMT_CREATECONTEXTVIRTUAL*>(payload)->hContext=alias->token;
        if((create && hr!=S_OK) || (destroy && hr==S_OK))alias->reset();
        else alias->busy.store(false,std::memory_order_release);
        ReleaseSRWLockExclusive(&lock_);return hr;
    }

    // Hot path (SubmitCommand, SubmitCommandEx, Wait, Signal, PublishProgress, UpdateGpuVirtualAddress):
    // Shared lock_ + per-alias atomic busy avoids device-wide exclusive SRWLock contention across queues
    // and eliminates the post-callback lock acquisition entirely.
    AcquireSRWLockShared(&lock_);
    if(!active_){ReleaseSRWLockShared(&lock_);return E_UNEXPECTED;}
    alias=find(token);
    if(!alias){ReleaseSRWLockShared(&lock_);return E_INVALIDARG;}
    bool expected=false;
    if(!alias->busy.compare_exchange_strong(expected,true,std::memory_order_acq_rel,std::memory_order_acquire)){
        ReleaseSRWLockShared(&lock_);return E_PENDING;
    }
    void* const alias_cookie=alias->cookie;
    ReleaseSRWLockShared(&lock_);
    // Neither alias metadata lock nor registry lock is held over a callback.
    // busy excludes overlapping operations/retirement on this alias; different
    // aliases remain independent. Registry pin excludes physical queue teardown.
    Call call{this,alias,op,payload};
    const HRESULT hr=registry_.with_binding(alias_cookie,device_,pinned,&call);
    alias->busy.store(false,std::memory_order_release);
    return hr;
}
HRESULT APIENTRY HostedQueue::pinned(void* user,const QueueBindingView* view){
    auto& call=*static_cast<Call*>(user);auto& self=*call.self;auto& alias=*call.alias;
    if(!view || !view->context || !view->runtime_queue.handle)return E_INVALIDARG;
    if(call.op==BC250_HOST_CREATE_QUEUE_CONTEXT){
        // No new runtime/KMD context is created. Keep identity for subsequent
        // pinned validation; the view itself is never retained.
        alias.context=view->context;alias.runtime_queue=view->runtime_queue;return S_OK;
    }
    if(alias.context!=view->context || alias.runtime_queue.handle!=view->runtime_queue.handle)return E_INVALIDARG;
    if(call.op==BC250_HOST_DESTROY_QUEUE_CONTEXT)return S_OK; // Alias only.
    if(call.op==BC250_HOST_PUBLISH_PROGRESS){
        const auto& a=*static_cast<bc250_host_progress*>(call.argument);
        if(!a.sync || !a.cpu_address || !a.value || a.value==UINT64_MAX ||
           (alias.progress_sync && (alias.progress_sync!=a.sync || a.value<=alias.progress_value)))return E_INVALIDARG;
        if(*static_cast<const volatile UINT64*>(a.cpu_address)==UINT64_MAX)return D3DDDIERR_DEVICEREMOVED;
        alias.progress_sync=a.sync;alias.progress_value=a.value;
        // Never retain/dereference the borrowed CPU pointer after this call.
        return S_OK;
    }
    if(call.op==BC250_HOST_WaitForSynchronizationObjectFromGpu){
        const auto& a=*static_cast<D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*>(call.argument);
        if(!a.ObjectCount || !a.ObjectHandleArray || !a.MonitoredFenceValueArray)return E_INVALIDARG;
        D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU b{};b.hContext=view->context;b.ObjectCount=a.ObjectCount;
        b.ObjectHandleArray=a.ObjectHandleArray;b.MonitoredFenceValueArray=a.MonitoredFenceValueArray;
        return self.wait_?self.wait_(self.runtime_device_,&b):E_NOTIMPL;
    }
    if(call.op==BC250_HOST_SignalSynchronizationObjectFromGpu2){
        const auto& a=*static_cast<D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2*>(call.argument);
        // AllowFenceRewind only, passed through (wait-before-signal of the hosted ICD; hosted-dispatch.cpp).
        D3DDDICB_SIGNALFLAGS rewind{};rewind.AllowFenceRewind=1;
        if((a.Flags.Value&~rewind.Value) || !a.ObjectCount || !a.ObjectHandleArray || !a.MonitoredFenceValueArray)
            return E_INVALIDARG;
        HANDLE context=view->context;D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 b{};
        b.BroadcastContextCount=1;b.BroadcastContextArray=&context;b.ObjectCount=a.ObjectCount;
        b.ObjectHandleArray=a.ObjectHandleArray;b.MonitoredFenceValueArray=a.MonitoredFenceValueArray;
        b.Flags.AllowFenceRewind=a.Flags.AllowFenceRewind;
        return self.signal_?self.signal_(self.runtime_device_,&b):E_NOTIMPL;
    }
    if(call.op==BC250_HOST_SubmitCommand){
        const auto& a=*static_cast<D3DKMT_SUBMITCOMMAND*>(call.argument);
        if(a.NumPrimaries>D3DDDI_MAX_WRITTEN_PRIMARIES || a.Flags.NullRendering || a.Flags.PresentRedirected ||
           a.Flags.NoKmdAccess || a.Flags.Reserved || a.PresentHistoryToken || a.NumHistoryBuffers)return E_NOTIMPL;
        if((a.PrivateDriverDataSize&&!a.pPrivateDriverData) || !a.Commands || !a.CommandLength)return E_INVALIDARG;
        if(!self.submit_)return E_NOTIMPL;
        if(self.order_){
            const HRESULT order_hr=self.order_(self.order_user_,view->context,&alias.synced_paging_fence);
            if(FAILED(order_hr))return order_hr;
        }
        D3DDDICB_SUBMITCOMMAND b{};b.Commands=a.Commands;b.CommandLength=a.CommandLength;
        b.pPrivateDriverData=a.pPrivateDriverData;b.PrivateDriverDataSize=a.PrivateDriverDataSize;
        b.BroadcastContextCount=1;b.BroadcastContext[0]=view->context;b.NumPrimaries=a.NumPrimaries;
        for(UINT i=0;i<a.NumPrimaries;++i)b.WrittenPrimaries[i]=a.WrittenPrimaries[i];
        b.RenderCBSequence=self.device_.next_render_cb_sequence();
        return self.submit_(self.runtime_device_,&b);
    }
    if(call.op==BC250_HOST_SubmitCommandEx){
        const auto& ex=*static_cast<const bc250_host_submit_ex*>(call.argument);
        const auto& a=*static_cast<const D3DKMT_SUBMITCOMMAND*>(ex.submit);
        if(a.NumPrimaries>D3DDDI_MAX_WRITTEN_PRIMARIES || a.Flags.NullRendering || a.Flags.PresentRedirected ||
           a.Flags.NoKmdAccess || a.Flags.Reserved || a.PresentHistoryToken || a.NumHistoryBuffers)return E_NOTIMPL;
        if((a.PrivateDriverDataSize&&!a.pPrivateDriverData) || !a.Commands || !a.CommandLength)return E_INVALIDARG;
        if(ex.marker_log_type!=D3DDDIMLT_NONE && ex.marker_log_type!=D3DDDIMLT_BATCHED)return E_INVALIDARG;
        if(ex.marker_log_type==D3DDDIMLT_NONE && (ex.batched_marker_count!=0 || ex.batched_markers!=nullptr))
            return E_INVALIDARG;
        if(ex.marker_log_type==D3DDDIMLT_BATCHED && (!ex.batched_marker_count || !ex.batched_markers))
            return E_INVALIDARG;
        constexpr UINT kMaxHistoryBuffers=64u;
        if(ex.history_buffer_count>kMaxHistoryBuffers ||
           (ex.history_buffer_count && !ex.history_buffers))
            return E_INVALIDARG;
        D3DKMT_HANDLE history_handles[kMaxHistoryBuffers]{};
        for(UINT i=0;i<ex.history_buffer_count;++i){
            if(!ex.history_buffers[i])return E_INVALIDARG;
            history_handles[i]=ex.history_buffers[i];
        }
        constexpr UINT kInlineMarkers=16u;
        D3DDDI_BATCHEDMARKERDATA inline_markers[kInlineMarkers]{};
        std::unique_ptr<D3DDDI_BATCHEDMARKERDATA[]> heap_markers;
        D3DDDI_BATCHEDMARKERDATA* marker_data=nullptr;
        if(ex.marker_log_type==D3DDDIMLT_BATCHED){
            if(ex.batched_marker_count<=kInlineMarkers){
                marker_data=inline_markers;
            }else{
                heap_markers.reset(new(std::nothrow) D3DDDI_BATCHEDMARKERDATA[ex.batched_marker_count]);
                if(!heap_markers)return E_OUTOFMEMORY;
                marker_data=heap_markers.get();
            }
            for(UINT i=0;i<ex.batched_marker_count;++i){
                const auto& src=ex.batched_markers[i];
                if(!src.rt_command_list || !src.completed_seq_low || !src.completed_seq_low_size ||
                   (src.completed_seq_low_size%sizeof(UINT))!=0)
                    return E_INVALIDARG;
                marker_data[i].hRTCommandListHandle=src.rt_command_list;
                marker_data[i].FirstAPISequenceNumberHigh=src.first_api_seq_high;
                // WDK D3DDDI_BATCHEDMARKERDATA::CompletedAPISequenceNumberLowSize is an element count (UINT32s), not bytes.
                marker_data[i].CompletedAPISequenceNumberLowSize=src.completed_seq_low_size/sizeof(UINT);
                marker_data[i].pCompletedAPISequenceNumberLow=src.completed_seq_low;
            }
        }
        if(!self.submit_)return E_NOTIMPL;
        if(self.order_){
            const HRESULT order_hr=self.order_(self.order_user_,view->context,&alias.synced_paging_fence);
            if(FAILED(order_hr))return order_hr;
        }
        D3DDDICB_SUBMITCOMMAND b{};b.Commands=a.Commands;b.CommandLength=a.CommandLength;
        b.pPrivateDriverData=a.pPrivateDriverData;b.PrivateDriverDataSize=a.PrivateDriverDataSize;
        b.BroadcastContextCount=1;b.BroadcastContext[0]=view->context;b.NumPrimaries=a.NumPrimaries;
        for(UINT i=0;i<a.NumPrimaries;++i)b.WrittenPrimaries[i]=a.WrittenPrimaries[i];
        b.MarkerLogType=static_cast<D3DDDI_MARKERLOGTYPE>(ex.marker_log_type);
        b.RenderCBSequence=self.device_.next_render_cb_sequence();
        if(ex.marker_log_type==D3DDDIMLT_BATCHED){
            b.BatchedMarkerDataCount=ex.batched_marker_count;
            b.pBatchedMarkerData=marker_data;
        }
        if(ex.history_buffer_count){
            b.NumHistoryBuffers=ex.history_buffer_count;
            b.HistoryBufferArray=history_handles;
        }
        if(ex.history_header_seq){
            InterlockedExchange(reinterpret_cast<volatile LONG*>(ex.history_header_seq),
                                static_cast<LONG>(b.RenderCBSequence));
        }
        return self.submit_(self.runtime_device_,&b);
    }
    if(call.op==BC250_HOST_UpdateGpuVirtualAddress){
        // HostedDispatch has admitted the extents, the backing and the fence, and holds them.
        const auto& a=*static_cast<D3DKMT_UPDATEGPUVIRTUALADDRESS*>(call.argument);
        if(a.Flags.Value)return E_NOTIMPL;
        if(!a.NumOperations || !a.Operations || !a.hFenceObject || a.Reserved0 || a.Reserved1)return E_INVALIDARG;
        D3DDDICB_UPDATEGPUVIRTUALADDRESS b{};b.hContext=view->context;b.hFenceObject=a.hFenceObject;
        b.NumOperations=a.NumOperations;b.Operations=a.Operations;b.FenceValue=a.FenceValue;
        return self.update_?self.update_(self.runtime_device_,&b):E_NOTIMPL;
    }
    return E_NOTIMPL;
}
}
