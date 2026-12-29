// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host-only entry test. Include the two production function bodies.
#include "present-outputs.h"
#include "ddi-trace.h"
#include "../app-settings/app-settings.h"
#include <cassert>
namespace native12 {
namespace {
static int done, failed;
static bool copy_path;
struct Device {
    struct {void frame(unsigned){}} frame_limiter;
    amdgpu_wddm::app_settings::Settings values{};
    const auto& settings() const { return values; }
} device_stub;
struct QueueDomainScope {explicit QueueDomainScope(Device*){} bool ok() const {return true;}};
struct EntryPolicy { static Device* resolve(D3D12DDI_HCOMMANDLIST) {return &device_stub;} };
void* engine_context(Device& d){return &d;}
void engine_frame_gate(Device&,unsigned){}
void report_device_error(Device&,HRESULT){++failed;}
template<class T> bool trace_input(const T* ptr,T& out){if(!ptr)return false; out=*ptr; return true;}
namespace engine_ddi {
void entry_frame(){}
void present_frame(void*){++done;}
HRESULT present_destination_allocation(void*,D3D12DDI_HRESOURCE,D3DKMT_HANDLE* h){*h=77;return S_OK;}
}
struct PresentSourceCall {void* engine;D3D12DDI_HCOMMANDLIST list;D3D12DDI_HRESOURCE surface;Device* device;unsigned* stage;bool windowed_blt;bool has_destination;HANDLE present_context;};
HRESULT queue_present_context(D3D12DDI_HCOMMANDQUEUE,Device& d,HANDLE* out){*out=&d;return S_OK;}
bool asked_windowed_blt=false;
bool asked_has_destination=false;
bool direct_work=false;
HRESULT present_source_direct(void* data,D3DKMT_HANDLE* out,bool* added_gpu_work){
    auto& call=*static_cast<PresentSourceCall*>(data);
    asked_windowed_blt=call.windowed_blt;
    asked_has_destination=call.has_destination;
    if(copy_path)return E_NOTIMPL;*out=7;if(added_gpu_work)*added_gpu_work=direct_work;return S_OK;
}
HRESULT present_source_copy(void* data,D3DKMT_HANDLE* out){
    *out=8;static_cast<PresentSourceCall*>(data)->present_context=data;return S_OK;
}
void present_copy_flags_refused(unsigned){}
void present_copy_destination_check(void*,D3D12DDI_HRESOURCE,D3D12DDI_HRESOURCE){}
#include <present-body.inc>
}
}
int main(){
    using namespace native12;
    test_experiments();
    ddi_lookup_count=0;
    (void)ddi_experiment("present-cached");
    assert(ddi_lookup_count==1);
    ddi_lookup_count=0;
    D3D12DDI_ARG_PRESENTSURFACE surface{{&device_stub},0};
    D3D12DDIARG_PRESENT_0001 args{};
    args.phSurfacesToPresent=&surface;
    args.SurfacesToPresent=1;
    args.Flags.Blt=1;
    D3D12DDI_PRESENT_0051 out{};
    D3D12DDI_PRESENT_CONTEXTS_0051 contexts{};
    D3D12DDI_PRESENT_HWQUEUES_0051 queues{};
    for(int i=0;i<1024;++i){
        copy_path=(i&1)!=0;
        present({}, {}, &args, &out, &contexts, &queues);
        assert(out.BroadcastSrcAllocation[0]==(copy_path?8u:7u));
        assert(bool(out.AddedGpuWork)==copy_path);
        assert(asked_windowed_blt);
        present({}, {}, nullptr, &out, &contexts, &queues);
        assert(!out.BroadcastSrcAllocation[0]);
    }
    // A flip names the surface itself, so the source must not be asked the stricter question of a blt.
    copy_path=false;direct_work=false;args.Flags.Blt=0;args.Flags.Flip=1;
    present({}, {}, &args, &out, &contexts, &queues);
    assert(out.BroadcastSrcAllocation[0]==7u&&!asked_windowed_blt&&!out.AddedGpuWork&&contexts.hContext==&device_stub);
    // A shadow primary flip adds GPU work on the queue's own context (present_context stays null).
    direct_work=true;
    present({}, {}, &args, &out, &contexts, &queues);
    assert(out.BroadcastSrcAllocation[0]==7u&&!asked_windowed_blt&&!asked_has_destination&&out.AddedGpuWork&&contexts.hContext==&device_stub);
    // DWM redirected Flip (Blt=1, Flip=0, hDstResource=nullptr) keeps queue context and reports AddedGpuWork.
    args.Flags.Flip=0;args.Flags.Blt=1;args.hDstResource={};
    present({}, {}, &args, &out, &contexts, &queues);
    assert(out.BroadcastSrcAllocation[0]==7u&&asked_windowed_blt&&!asked_has_destination&&out.AddedGpuWork&&contexts.hContext==&device_stub);
    // Real destination Blt (Blt=1, Flip=0, hDstResource!=nullptr) passes has_destination=true and uses present_context.
    copy_path=true;direct_work=false;args.hDstResource={&device_stub};
    present({}, {}, &args, &out, &contexts, &queues);
    assert(out.BroadcastSrcAllocation[0]==8u&&out.BroadcastDstAllocation[0]==77u&&asked_windowed_blt&&asked_has_destination&&out.AddedGpuWork&&contexts.hContext!=&device_stub);
    copy_path=false;args.hDstResource={};
    assert(done==1028 && failed==1024);
    printf("accepted=%d refused=%d lookups=%u\n",done,failed,ddi_lookup_count);
    return ddi_lookup_count?1:0;
}
