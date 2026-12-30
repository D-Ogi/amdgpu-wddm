// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The decoder entries of the lab flavour: the compute H.264 decoder of driver/umd/h264-decode behind the D3D11
// video DDI. The release flavour compiles ddi-video-decode.cpp's answers instead, which name no profile, so the
// release shell does not contain the code that claims one. When the decoder passes its gates it becomes an ordinary
// default with an h264-decode-off switch (ddi-experiment.h), and this split goes away.
//
// The entries only translate handles and statuses. Everything with substance is dxva::FrameDecoder, where the host
// gate of h264dec_host reaches it: the DXVA conversion, the syntax library, the passes, the export and the
// submission with RestoreContextState TRUE.
//
// Ownership: the runtime gives each object a block of decoder_size or decoder_view_size bytes, and the block holds
// one pointer to an object of this unit. The decoder holds a reference to the engine device through its
// FrameDecoder, which DestroyVideoDecoder releases. The DDI destroys the decoder before the device.
#include "ddi-video-decode-compute.h"
#if AMDGPU_WDDM_LAB_FLAVOUR
#include "ddi-entry.h"
#include "ddi-resource.h"
#include "ddi-status-note.h"
#include "ddi-video-decode-caps.h"
#include "../h264-decode/dxva/frame_decoder.h"
#include <cstring>
#include <memory>
#include <new>
#include <string>
namespace bc250::umd {
namespace {
using h264dec::dxva::BufferKind;
using h264dec::dxva::FrameDecoder;
using h264dec::dxva::SliceForm;

// One decoder output view: one array slice of an NV12 texture, and the two plane views the export writes.
struct OutputView {
    uint64_t textureId=0;          // non-owning DdiResource::identity captured at view creation
    UINT width=0;                  // texture luma width (mip 0)
    UINT height=0;                 // texture luma height (mip 0)
    UINT slice=0;
    UINT arraySize=0;              // of the whole texture, which sizes the decoder's store
    ID3D11UnorderedAccessView1 *luma=nullptr;   // plane 0, R8_UINT
    ID3D11UnorderedAccessView1 *chroma=nullptr; // plane 1, R8G8_UINT
    ~OutputView() {
        if (luma) luma->Release();
        if (chroma) chroma->Release();
    }
};
struct ViewBlock { OutputView *view; };

struct VideoDecoder {
    DeviceOwner *owner=nullptr;
    D3D11_1DDI_VIDEO_DECODER_DESC desc{};
    SliceForm form=SliceForm::shortForm;
    // Made at the first BeginFrame. CreateVideoDecoder does not name the output texture, and the store holds one
    // picture for each slice of it, so the first output view is the first moment the size of the store is known.
    std::unique_ptr<FrameDecoder> frames;
    // Non-owning texture identity bound at the first BeginFrame. Do not retain ID3D11Resource here: RuntimeSurface
    // teardown requires COM refcount 0 on DestroyResource or DeviceOwner quarantines itself.
    uint64_t textureId=0;
    // Active output plane UAV references held only between BeginFrame and EndFrame so destroying the OutputView
    // before EndFrame (or failing a second BeginFrame) cannot leave a dangling pointer.
    ID3D11UnorderedAccessView *activeLuma=nullptr;
    ID3D11UnorderedAccessView *activeChroma=nullptr;
    void release_active_views() noexcept {
        if (activeLuma) { activeLuma->Release(); activeLuma=nullptr; }
        if (activeChroma) { activeChroma->Release(); activeChroma=nullptr; }
    }
    ~VideoDecoder() { release_active_views(); }
};
struct DecoderBlock { VideoDecoder *decoder; };

DeviceOwner *owner_of(D3D10DDI_HDEVICE h) {
    auto *storage=static_cast<DdiDeviceHandle *>(h.pDrvPrivate);
    return storage ? storage->owner : nullptr;
}
VideoDecoder *decoder_of(D3D11_1DDI_HDECODE h) {
    auto *block=static_cast<DecoderBlock *>(h.pDrvPrivate);
    return block ? block->decoder : nullptr;
}
OutputView *view_of(D3D11_1DDI_HVIDEODECODEROUTPUTVIEW h) {
    auto *block=static_cast<ViewBlock *>(h.pDrvPrivate);
    return block ? block->view : nullptr;
}
bool desc_decodable(const D3D11_1DDI_VIDEO_DECODER_DESC *desc) {
    return desc && decoder_output_format(desc->Guid,desc->OutputFormat) &&
        decoder_size_allowed(desc->SampleWidth,desc->SampleHeight);
}
// A frame entry that returns VOID has no status to carry a failure, so the reason goes to the log only.
void frame_note(const char *entry,const char *why) noexcept {
    static std::atomic_uint left{32};
    unsigned count=left.load(std::memory_order_relaxed);
    while (count && !left.compare_exchange_weak(count,count-1,std::memory_order_relaxed)) {}
    if (!count) return;
    char line[448];
    std::snprintf(line,sizeof(line),"BC250_H264_COMPUTE_DECODE: %s: %s\n",entry,why ? why : "?");
    OutputDebugStringA(line);
    amdgpu_wddm_log::print("%s",line);
}
bool buffer_kind(D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE type,BufferKind &kind) {
    switch (type) {
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS: kind=BufferKind::pictureParams; return true;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX: kind=BufferKind::qmatrix; return true;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL: kind=BufferKind::sliceControl; return true;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM: kind=BufferKind::bitstream; return true;
    default: return false;
    }
}
// One compressed buffer of the frame, from the host memory of a decoder buffer (DdiResource::decoder_bytes).
HRESULT submit_one(const char *entry,VideoDecoder &d,UINT index,D3D10DDI_HRESOURCE hResource,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE type,UINT offset,UINT size,bool encrypted) {
    BufferKind kind{};
    if (encrypted) return ddi_status_note(entry,video_refusal(entry),DdiInputs("buffer=%u encrypted crypto-types=0",index));
    if (!buffer_kind(type,kind)) return ddi_status_note(entry,video_refusal(entry),DdiInputs("buffer=%u type=%u",index,UINT(type)));
    const auto *resource=static_cast<const DdiResource *>(hResource.pDrvPrivate);
    if (!resource || !resource->decoder_bytes || uint64_t(offset)+size>resource->decoder_bytes_size)
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("buffer=%u offset=%u size=%u held=%u",index,offset,size,
            resource ? resource->decoder_bytes_size : 0u));
    std::string error;
    if (!d.frames || !d.frames->Submit(kind,resource->decoder_bytes+offset,size,error))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("buffer=%u %.160s",index,d.frames ? error.c_str() : "no frame"));
    return S_OK;
}
template <typename Desc,typename Encrypted>
HRESULT submit_buffers(const char *entry,D3D11_1DDI_HDECODE hDecode,UINT count,const Desc *buffers,Encrypted encrypted) {
    VideoDecoder *d=decoder_of(hDecode);
    // EndFrame must not decode a prefix if a later batch failed.
    const auto reject = [d](HRESULT hr) {
        if (d && d->frames) d->frames->Cancel();
        return hr;
    };
    if (!d || (count && !buffers))
        return reject(ddi_status_note(entry,video_refusal(entry),DdiInputs("buffers=%u",count)));
    try {
        for (UINT i=0;i<count;++i) {
            const auto &b=buffers[i];
            const HRESULT hr=submit_one(entry,*d,i,b.hResource,b.BufferType,b.DataOffset,b.DataSize,encrypted(b));
            if (FAILED(hr)) return reject(hr);
        }
        return S_OK;
    }
    catch (const std::bad_alloc &) { return reject(ddi_status_note(entry,E_OUTOFMEMORY,DdiInputs("buffers=%u",count))); }
}
}

namespace compute {
void APIENTRY lab_decoder_profile_count(D3D10DDI_HDEVICE,UINT *count) { if (count) *count=decoder_profile_total(); }
void APIENTRY lab_decoder_profile(D3D10DDI_HDEVICE,UINT index,GUID *profile) {
    if (profile) *profile=index<decoder_profile_total() ? kDecoderProfiles[index] : GUID{};
}
void APIENTRY lab_check_decoder_format(D3D10DDI_HDEVICE,const GUID *profile,DXGI_FORMAT format,BOOL *supported) {
    if (supported) *supported=profile && decoder_output_format(*profile,format);
}
void APIENTRY lab_decoder_config_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT *count) {
    if (count) *count=desc_decodable(desc) ? decoder_config_total(desc->SampleWidth,desc->SampleHeight) : 0u;
}
void APIENTRY lab_decoder_config(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT index,
    D3D11_1DDI_VIDEO_DECODER_CONFIG *config) {
    if (!config) return;
    *config=desc_decodable(desc) && index<decoder_config_total(desc->SampleWidth,desc->SampleHeight) ?
        decoder_config_at(index) : D3D11_1DDI_VIDEO_DECODER_CONFIG{};
}
void APIENTRY lab_decoder_buffer_type_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT *count) {
    if (count) *count=desc_decodable(desc) ? decoder_buffer_type_total() : 0u;
}
void APIENTRY lab_decoder_buffer_info(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *desc,UINT index,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *info) {
    if (!info) return;
    *info=D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO{};
    if (!desc_decodable(desc) || index>=decoder_buffer_type_total()) return;
    const UINT mbs=((desc->SampleWidth+15u)/16u)*((desc->SampleHeight+15u)/16u);
    info->Type=kDecoderBufferTypes[index];
    info->Size=decoder_buffer_bytes(info->Type,mbs);
    // Usage is the resource usage of the buffer that the D3D11 runtime makes for this type, not a video usage. The
    // runtime accepts DYNAMIC and STAGING only. For another value it fails CreateVideoDecoder with E_UNEXPECTED before
    // it calls the entry of the driver. A DYNAMIC decoder buffer is the one that the map entry of the shell serves.
    info->Usage=D3D10_DDI_USAGE_DYNAMIC;
}

SIZE_T APIENTRY lab_decoder_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODER *) { return sizeof(DecoderBlock); }
HRESULT APIENTRY lab_decoder_create(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODER *args,D3D11_1DDI_HDECODE hDecode,
    D3D11_1DDI_HRTDECODE) {
    constexpr const char *entry="CreateVideoDecoder";
    auto *block=static_cast<DecoderBlock *>(hDecode.pDrvPrivate);
    if (block) block->decoder=nullptr;
    DeviceOwner *owner=owner_of(h);
    if (!block || !owner || !owner->device() || !args) return ddi_status_note(entry,video_refusal(entry),DdiInputs("no device"));
    const auto &c=args->Config;
    SliceForm form{};
    if (!desc_decodable(&args->Desc) || !SliceFormFromConfig(c.ConfigBitstreamRaw,form) ||
        !same_guid(c.guidConfigBitstreamEncryption,kDecoderNoEncrypt))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("size=%ux%u format=%u raw=%u",args->Desc.SampleWidth,
            args->Desc.SampleHeight,UINT(args->Desc.OutputFormat),UINT(c.ConfigBitstreamRaw)));
    auto *decoder=new (std::nothrow) VideoDecoder;
    if (!decoder) return ddi_status_note(entry,E_OUTOFMEMORY,DdiInputs("decoder"));
    decoder->owner=owner;
    decoder->desc=args->Desc;
    decoder->form=form;
    block->decoder=decoder;
    return S_OK;
}
void APIENTRY lab_decoder_destroy(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE hDecode) {
    auto *block=static_cast<DecoderBlock *>(hDecode.pDrvPrivate);
    if (!block || !block->decoder) return;
    DeviceOwner *owner=block->decoder->owner;
    if (owner) {
        RuntimeDomain::Scope scope(owner->runtime().domain);
        delete block->decoder;
    } else {
        delete block->decoder;
    }
    block->decoder=nullptr;
}

HRESULT APIENTRY lab_decoder_begin(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE hDecode,const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *begin) {
    constexpr const char *entry="VideoDecoderBeginFrame";
    VideoDecoder *d=decoder_of(hDecode);
    if (!d || !d->owner || !begin) return ddi_status_note(entry,video_refusal(entry),DdiInputs("no decoder"));
    RuntimeDomain::Scope scope(d->owner->runtime().domain);
    // Release any prior active UAVs and drop any unfinished frame state before checking new inputs.
    d->release_active_views();
    if (d->frames) d->frames->Cancel();
    if (d->owner->device_lost_fast() || !d->owner->device())
        return ddi_status_note(entry,D3DDDIERR_DEVICEREMOVED,DdiInputs("device lost"));
    // No crypto session exists, so a content key has nothing to decrypt with.
    if (begin->pContentKey || begin->ContentKeySize)
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("content-key=%u crypto-types=0",begin->ContentKeySize));
    OutputView *view=view_of(begin->hOutputView);
    if (!view || !view->textureId || !view->luma || !view->chroma)
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("no output view"));
    if (!decoder_output_view_size_allowed(d->desc.SampleWidth,d->desc.SampleHeight,view->width,view->height))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("view=%ux%u decoder=%ux%u",
            view->width,view->height,d->desc.SampleWidth,d->desc.SampleHeight));
    try {
        std::string error;
        if (!d->frames) {
            auto frames=std::make_unique<FrameDecoder>();
            const auto widthMbs=uint16_t((d->desc.SampleWidth+15u)/16u),heightMbs=uint16_t((d->desc.SampleHeight+15u)/16u);
            if (!frames->Initialize(d->owner->device(),widthMbs,heightMbs,view->arraySize,d->form,error))
                return ddi_status_note(entry,video_refusal(entry),DdiInputs("store of %u surfaces: %.160s",view->arraySize,
                    error.c_str()));
            d->frames=std::move(frames);
            d->textureId=view->textureId;
        }
        // A surface index is a slice of one texture. A view of another texture would put its picture in the slot of
        // a picture of the first one.
        if (view->textureId!=d->textureId)
            return ddi_status_note(entry,video_refusal(entry),DdiInputs("output view of a second texture"));
        if (!d->frames->Begin(view->slice,error))
            return ddi_status_note(entry,video_refusal(entry),DdiInputs("slice=%u %.160s",view->slice,error.c_str()));
        d->activeLuma=view->luma;
        d->activeLuma->AddRef();
        d->activeChroma=view->chroma;
        d->activeChroma->AddRef();
        return S_OK;
    }
    catch (const std::bad_alloc &) { return ddi_status_note(entry,E_OUTOFMEMORY,DdiInputs("frame")); }
}
void APIENTRY lab_decoder_end(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE hDecode) {
    VideoDecoder *d=decoder_of(hDecode);
    if (!d || !d->frames || !d->activeLuma || !d->activeChroma) {
        if (d) {
            if (d->frames) d->frames->Cancel();
            if (d->activeLuma || d->activeChroma) {
                if (d->owner) {
                    RuntimeDomain::Scope scope(d->owner->runtime().domain);
                    d->release_active_views();
                } else {
                    d->release_active_views();
                }
            }
        }
        frame_note("VideoDecoderEndFrame","no frame");
        return;
    }
    ID3D11UnorderedAccessView *luma=d->activeLuma;
    ID3D11UnorderedAccessView *chroma=d->activeChroma;
    d->activeLuma=nullptr;
    d->activeChroma=nullptr;
    auto releaseViews=[&]() noexcept {
        if (luma) { luma->Release(); luma=nullptr; }
        if (chroma) { chroma->Release(); chroma=nullptr; }
    };
    bool ran=false;
    enter_context(h,[&](ID3D11DeviceContext4 &immediate) {
        ran=true;
        h264dec::gpu::Nv12Planes planes;
        planes.luma=luma;
        planes.chroma=chroma;
        h264dec::dxva::FrameResult result;
        std::string error;
        const bool ok=d->frames->End(&immediate,planes,result,error);
        releaseViews();
        if (!ok) { frame_note("VideoDecoderEndFrame",error.c_str()); return; }
        if (result.status!=h264dec::PictureStatus::ok) {
            char why[256];
            std::snprintf(why,sizeof(why),"picture %s, %u macroblocks concealed, %u slices refused (%s)",
                h264dec::PictureStatusName(result.status),result.concealedMbs,result.badSlices,result.reason);
            frame_note("VideoDecoderEndFrame",why);
        }
    });
    if (!ran) d->frames->Cancel();
    if (luma || chroma) {
        if (d->owner) {
            RuntimeDomain::Scope scope(d->owner->runtime().domain);
            releaseViews();
        } else {
            releaseViews();
        }
    }
}
HRESULT APIENTRY lab_decoder_submit(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE hDecode,UINT count,
    const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *buffers) {
    return submit_buffers("VideoDecoderSubmitBuffers",hDecode,count,buffers,
        [](const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC &b) { return b.pIV || b.PartialEncryption; });
}
HRESULT APIENTRY lab_decoder_submit1(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE hDecode,UINT count,
    const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *buffers) {
    return submit_buffers("VideoDecoderSubmitBuffers1",hDecode,count,buffers,
        [](const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 &b) { return b.pIV || b.pSubSampleMappingBlock; });
}

SIZE_T APIENTRY lab_decoder_view_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *) { return sizeof(ViewBlock); }
HRESULT APIENTRY lab_decoder_view_create(D3D10DDI_HDEVICE h,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *args,
    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView,D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW) {
    constexpr const char *entry="CreateVideoDecoderOutputView";
    auto *block=static_cast<ViewBlock *>(hView.pDrvPrivate);
    if (block) block->view=nullptr;
    DeviceOwner *owner=owner_of(h);
    if (!block || !owner || !owner->device() || !args) return ddi_status_note(entry,video_refusal(entry),DdiInputs("no device"));
    auto *resource=static_cast<DdiResource *>(args->hDrvResource.pDrvPrivate);
    if (!resource || !resource->object || !resource->identity || !decoder_profile_known(args->DecodeProfile) || args->MipSlice || args->ArraySize!=1)
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("mip=%u slices=%u id=%llu",args->MipSlice,args->ArraySize,
            (unsigned long long)(resource ? resource->identity : 0ull)));
    RuntimeDomain::Scope scope(owner->runtime().domain);
    ID3D11Texture2D *texture=nullptr;
    if (FAILED(resource->object->QueryInterface(__uuidof(ID3D11Texture2D),reinterpret_cast<void **>(&texture))))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("not a 2D texture"));
    D3D11_TEXTURE2D_DESC td{};
    texture->GetDesc(&td);
    texture->Release();
    if (td.Format!=DXGI_FORMAT_NV12 || !td.Width || !td.Height || args->FirstArraySlice>=td.ArraySize)
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("format=%u size=%ux%u slice=%u of %u",UINT(td.Format),
            td.Width,td.Height,args->FirstArraySlice,td.ArraySize));
    auto view=std::unique_ptr<OutputView>(new (std::nothrow) OutputView);
    if (!view) return ddi_status_note(entry,E_OUTOFMEMORY,DdiInputs("view"));
    view->textureId=resource->identity;
    view->width=td.Width;
    view->height=td.Height;
    view->slice=args->FirstArraySlice;
    view->arraySize=td.ArraySize;
    // The UINT views of the two planes: gpu/shaders/cs_export.hlsl writes the samples as integers.
    const auto plane=[&](UINT index,DXGI_FORMAT format,ID3D11UnorderedAccessView1 **out) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud{};
        ud.Format=format;
        ud.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        ud.Texture2DArray.MipSlice=0;
        ud.Texture2DArray.FirstArraySlice=args->FirstArraySlice;
        ud.Texture2DArray.ArraySize=1;
        ud.Texture2DArray.PlaneSlice=index;
        return owner->device()->CreateUnorderedAccessView1(resource->object,&ud,out);
    };
    const HRESULT luma=plane(0,DXGI_FORMAT_R8_UINT,&view->luma);
    const HRESULT chroma=SUCCEEDED(luma) ? plane(1,DXGI_FORMAT_R8G8_UINT,&view->chroma) : luma;
    if (FAILED(chroma))
        return ddi_status_note(entry,video_refusal(entry),DdiInputs("plane view hr=%08X (luma %08X) bind=%u",
            unsigned(chroma),unsigned(luma),td.BindFlags));
    block->view=view.release();
    return S_OK;
}
void APIENTRY lab_decoder_view_destroy(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView) {
    auto *block=static_cast<ViewBlock *>(hView.pDrvPrivate);
    if (!block || !block->view) return;
    DeviceOwner *owner=owner_of(h);
    if (owner) {
        RuntimeDomain::Scope scope(owner->runtime().domain);
        delete block->view;
    } else {
        delete block->view;
    }
    block->view=nullptr;
}

// D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS answers for the profile and size the caller names. Every other
// query keeps the empty answer: no downsampling and no histogram.
void APIENTRY lab_query_video_capabilities(D3D10DDI_HDEVICE,D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY query,UINT size,VOID *data) {
    if (!data || !size) return;
    if (query!=D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS || size<sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
        std::memset(data,0,size);
        return;
    }
    auto &caps=*static_cast<D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *>(data);
    const bool known=decoder_profile_known(caps.DecodeProfile) && decoder_size_allowed(caps.SampleWidth,caps.SampleHeight) &&
        (!caps.pCryptoType || same_guid(*caps.pCryptoType,kDecoderNoEncrypt));
    caps.Caps=!known ? UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED) :
        decoder_non_real_time(caps.SampleWidth,caps.SampleHeight) ? UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_NON_REAL_TIME) : 0u;
}

} // namespace compute
}
#endif
