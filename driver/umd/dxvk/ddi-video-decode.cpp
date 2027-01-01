// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ddi-video-decode.h"
#include "ddi-status-note.h"
#if AMDGPU_WDDM_LAB_FLAVOUR
#include "ddi-video-decode-compute.h"
#endif
#include <cstring>
#include <vector>
namespace bc250::umd {

// ---- The entries both flavours refuse: no extension, no handle and no downsampling.
HRESULT APIENTRY decoder_extension(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,const D3D11_1DDIARG_VIDEODECODEREXTENSION *) {
    return ddi_status_note("VideoDecoderExtension",video_refusal("VideoDecoderExtension"),DdiInputs("profiles=0"));
}
HRESULT APIENTRY decoder_handle(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,HANDLE *handle) {
    if (handle) *handle=nullptr;
    return ddi_status_note("VideoDecoderGetHandle",video_refusal("VideoDecoderGetHandle"),DdiInputs("profiles=0"));
}
HRESULT APIENTRY decoder_enable_downsampling(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,D3DDDI_COLOR_SPACE_TYPE,
    const D3D11_1DDI_VIDEO_DECODER_DESC *,D3DDDI_COLOR_SPACE_TYPE,UINT) {
    return ddi_status_note("VideoDecoderEnableDownsampling",video_refusal("VideoDecoderEnableDownsampling"),DdiInputs("profiles=0"));
}
HRESULT APIENTRY decoder_update_downsampling(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,const D3D11_1DDI_VIDEO_DECODER_DESC *,
    D3DDDI_COLOR_SPACE_TYPE) {
    return ddi_status_note("VideoDecoderUpdateDownsampling",video_refusal("VideoDecoderUpdateDownsampling"),DdiInputs("profiles=0"));
}

// ---- The decoder. The release flavour has none, and the answers say so before any create. The lab flavour answers
// with the compute decoder (ddi-video-decode-compute.cpp). Each entry has one definition here, so that the error
// policy gate finds its class in one place; the lab branch hands the same arguments to the compute decoder.
#if AMDGPU_WDDM_LAB_FLAVOUR
#define BC250_COMPUTE_DECODE(call) return compute::lab_##call
#else
#define BC250_COMPUTE_DECODE(call) (void)0
// The release entries name their parameters for the lab branch and use few of them.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#else
#pragma warning(push)
#pragma warning(disable : 4100)
#endif
#endif
void APIENTRY decoder_profile_count(D3D10DDI_HDEVICE h,UINT *count) {
    BC250_COMPUTE_DECODE(decoder_profile_count(h,count));
    if (count) *count=0;
}
void APIENTRY decoder_profile(D3D10DDI_HDEVICE h,UINT index,GUID *profile) {
    BC250_COMPUTE_DECODE(decoder_profile(h,index,profile));
    if (profile) *profile=GUID{};
}
void APIENTRY check_decoder_format(D3D10DDI_HDEVICE h,const GUID *profile,DXGI_FORMAT format,BOOL *supported) {
    BC250_COMPUTE_DECODE(check_decoder_format(h,profile,format,supported));
    if (supported) *supported=FALSE;
}
void APIENTRY decoder_config_count(D3D10DDI_HDEVICE h,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT *count) {
    BC250_COMPUTE_DECODE(decoder_config_count(h,desc,count));
    if (count) *count=0;
}
void APIENTRY decoder_config(D3D10DDI_HDEVICE h,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT index,
    D3D11_1DDI_VIDEO_DECODER_CONFIG *config) {
    BC250_COMPUTE_DECODE(decoder_config(h,desc,index,config));
    if (config) *config=D3D11_1DDI_VIDEO_DECODER_CONFIG{};
}
void APIENTRY decoder_buffer_type_count(D3D10DDI_HDEVICE h,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT *count) {
    BC250_COMPUTE_DECODE(decoder_buffer_type_count(h,desc,count));
    if (count) *count=0;
}
void APIENTRY decoder_buffer_info(D3D10DDI_HDEVICE h,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT index,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *info) {
    BC250_COMPUTE_DECODE(decoder_buffer_info(h,desc,index,info));
    if (info) *info=D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO{};
}
SIZE_T APIENTRY decoder_size(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODER *args) {
    BC250_COMPUTE_DECODE(decoder_size(h,args));
    return sizeof(void *);
}
HRESULT APIENTRY decoder_create(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODER *args,D3D11_1DDI_HDECODE decode,
    D3D11_1DDI_HRTDECODE runtime) {
    BC250_COMPUTE_DECODE(decoder_create(h,args,decode,runtime));
    return ddi_status_note("CreateVideoDecoder",video_refusal("CreateVideoDecoder"),DdiInputs("profiles=0"));
}
void APIENTRY decoder_destroy(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode) {
    BC250_COMPUTE_DECODE(decoder_destroy(h,decode));
}
HRESULT APIENTRY decoder_begin(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *begin) {
    BC250_COMPUTE_DECODE(decoder_begin(h,decode,begin));
    return ddi_status_note("VideoDecoderBeginFrame",video_refusal("VideoDecoderBeginFrame"),DdiInputs("profiles=0"));
}
void APIENTRY decoder_end(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode) {
    BC250_COMPUTE_DECODE(decoder_end(h,decode));
}
HRESULT APIENTRY decoder_submit(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,UINT count,
    const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *buffers) {
    BC250_COMPUTE_DECODE(decoder_submit(h,decode,count,buffers));
    return ddi_status_note("VideoDecoderSubmitBuffers",video_refusal("VideoDecoderSubmitBuffers"),DdiInputs("profiles=0"));
}
HRESULT APIENTRY decoder_submit1(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,UINT count,
    const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *buffers) {
    BC250_COMPUTE_DECODE(decoder_submit1(h,decode,count,buffers));
    return ddi_status_note("VideoDecoderSubmitBuffers1",video_refusal("VideoDecoderSubmitBuffers1"),DdiInputs("profiles=0"));
}
SIZE_T APIENTRY decoder_view_size(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *args) {
    BC250_COMPUTE_DECODE(decoder_view_size(h,args));
    return sizeof(void *);
}
HRESULT APIENTRY decoder_view_create(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *args,
    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW view,D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW runtime) {
    BC250_COMPUTE_DECODE(decoder_view_create(h,args,view,runtime));
    return ddi_status_note("CreateVideoDecoderOutputView",video_refusal("CreateVideoDecoderOutputView"),DdiInputs("profiles=0"));
}
void APIENTRY decoder_view_destroy(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW view) {
    BC250_COMPUTE_DECODE(decoder_view_destroy(h,view));
}
// The capability queries of WDDM 2.0 are all decoder queries (downsampling, decoder caps, histogram). The release
// answer is the empty one: zero bytes of every kind.
void APIENTRY query_video_capabilities(D3D10DDI_HDEVICE h,D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY query,UINT size,VOID *data) {
    BC250_COMPUTE_DECODE(query_video_capabilities(h,query,size,data));
    if (data && size) std::memset(data,0,size);
}
#undef BC250_COMPUTE_DECODE
#if !AMDGPU_WDDM_LAB_FLAVOUR
#if defined(__clang__)
#pragma clang diagnostic pop
#else
#pragma warning(pop)
#endif
#endif

// ---- The decoder entries of the two 2.4 layouts (sub IDs 6 and 7, BD-371).
//
// BeginFrame carries up to four histogram requests. The decoder has no histogram component: QueryVideoCapabilities
// answers zero bytes, so D3DWDDM2_4DDI_VIDEO_CAPABILITY_QUERY_DECODER_HISTOGRAM reports no component. A request for
// one is refused with the status the page names; the rest of the frame goes to the 2.1 entry.
namespace {
template<typename Begin> unsigned histogram_requests(const Begin &begin) {
    unsigned count=0;
    for (const auto &histogram:begin.Histograms) count+=histogram.hBuffer.pDrvPrivate!=nullptr;
    return count;
}
template<typename Begin> HRESULT begin_frame_with_histograms(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,
    const char *entry,const Begin *begin) {
    if (!begin) return decoder_begin(h,decode,nullptr);
    if (const unsigned requests=histogram_requests(*begin))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("histogram-requests=%u histogram-components=0",requests));
    D3D11_1DDIARG_VIDEODECODERBEGINFRAME older{};
    older.hOutputView=begin->hOutputView;
    older.pContentKey=begin->pContentKey;
    older.ContentKeySize=begin->ContentKeySize;
    return decoder_begin(h,decode,&older);
}
}
HRESULT APIENTRY decoder_begin_rs4_0(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,
    const D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME_RS4_0 *begin) {
    return begin_frame_with_histograms(h,decode,"VideoDecoderBeginFrameRS4_0",begin);
}
HRESULT APIENTRY decoder_begin_2_4(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,
    const D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME *begin) {
    return begin_frame_with_histograms(h,decode,"VideoDecoderBeginFrame2_4",begin);
}
// The 2.4 buffer descriptor is the 2.0 descriptor and the two stripe counts of pattern encryption. This shell has no
// crypto type, so a stripe pattern is refused; every other descriptor goes to the 2.0 entry unchanged.
HRESULT APIENTRY decoder_submit2(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE decode,UINT count,
    const D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC *buffers) {
    if (!buffers || !count) return decoder_submit1(h,decode,count,nullptr);
    std::vector<D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1> older;
    try { older.resize(count); }
    catch (...) { return ddi_status_note("VideoDecoderSubmitBuffers2",E_OUTOFMEMORY,DdiInputs("buffers=%u",count)); }
    for (UINT i=0;i<count;++i) {
        const auto &b=buffers[i];
        if (b.cBlocksStripeEncrypted || b.cBlocksStripeClear)
            return ddi_status_note("VideoDecoderSubmitBuffers2",video_refusal("VideoDecoderSubmitBuffers2"),
                DdiInputs("buffer=%u stripe-encrypted=%u stripe-clear=%u crypto-types=0",i,b.cBlocksStripeEncrypted,
                    b.cBlocksStripeClear));
        auto &o=older[i];
        o.hResource=b.hResource; o.BufferType=b.BufferType; o.DataOffset=b.DataOffset; o.DataSize=b.DataSize;
        o.pIV=b.pIV; o.IVSize=b.IVSize; o.pSubSampleMappingBlock=b.pSubSampleMappingBlock;
        o.SubSampleMappingCount=b.SubSampleMappingCount;
    }
    return decoder_submit1(h,decode,count,older.data());
}

}
