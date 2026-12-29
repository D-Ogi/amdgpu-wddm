/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
// The decoder entries of the D3D11 video tables (tester.38, BD-223). The video processor, the content protection
// and the table builders are in ddi-video.{h,cpp}; this unit holds only the entries of the decoder, the decoder
// output view and the WDDM 2.0 capability queries, which are all decoder queries.
//
// The release flavour has no decoder: this GPU's VCN block is not driven by this driver, and the compute decoder is
// in the lab flavour only (ddi-video-decode-compute.cpp, the same entries). The release answers say so before any
// create: no profile, no config, no buffer type and no content
// protection, and an entry the runtime should never reach refuses with a status its reference page names
// (ddi-video.h, kVideoRefusals). The statuses come from the pages of WDK 10.0.26100: the create entries, both
// BeginFrame flavours and every SubmitBuffers flavour name only S_OK, D3DDDIERR_DEVICEREMOVED and E_OUTOFMEMORY,
// so they answer E_OUTOFMEMORY; VideoDecoderExtension also names E_INVALIDARG, and the two downsampling entries
// name "an HRESULT error code", so those three answer E_INVALIDARG. The entries that return VOID or SIZE_T have no
// error channel at all, so they answer the empty value: count 0, a zeroed structure, or the private byte count.
#include "ddi-video.h"
#include <d3d11.h>
namespace bc250::umd {

// Profiles, configurations and buffer types: none, so the runtime has no index to ask for.
void APIENTRY decoder_profile_count(D3D10DDI_HDEVICE,UINT *count);
void APIENTRY decoder_profile(D3D10DDI_HDEVICE,UINT,GUID *profile);
void APIENTRY check_decoder_format(D3D10DDI_HDEVICE,const GUID *,DXGI_FORMAT,BOOL *supported);
void APIENTRY decoder_config_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT *count);
void APIENTRY decoder_config(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT,
    D3D11_1DDI_VIDEO_DECODER_CONFIG *config);
void APIENTRY decoder_buffer_type_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT *count);
void APIENTRY decoder_buffer_info(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *info);

// The decoder object and the frame entries of the 11.1, 2.0 and 2.1 layouts.
SIZE_T APIENTRY decoder_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODER *);
HRESULT APIENTRY decoder_create(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODER *,D3D11_1DDI_HDECODE,
    D3D11_1DDI_HRTDECODE);
void APIENTRY decoder_destroy(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE);
HRESULT APIENTRY decoder_extension(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,const D3D11_1DDIARG_VIDEODECODEREXTENSION *);
HRESULT APIENTRY decoder_begin(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *);
void APIENTRY decoder_end(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE);
HRESULT APIENTRY decoder_submit(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,UINT,
    const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *);
HRESULT APIENTRY decoder_submit1(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,UINT,
    const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *);
HRESULT APIENTRY decoder_handle(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,HANDLE *handle);
HRESULT APIENTRY decoder_enable_downsampling(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,D3DDDI_COLOR_SPACE_TYPE,
    const D3D11_1DDI_VIDEO_DECODER_DESC *,D3DDDI_COLOR_SPACE_TYPE,UINT);
HRESULT APIENTRY decoder_update_downsampling(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,
    const D3D11_1DDI_VIDEO_DECODER_DESC *,D3DDDI_COLOR_SPACE_TYPE);

// The decoder output view.
SIZE_T APIENTRY decoder_view_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *);
HRESULT APIENTRY decoder_view_create(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *,
    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW,D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW);
void APIENTRY decoder_view_destroy(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW);

// The capability queries of WDDM 2.0 are all decoder queries (downsampling, decoder caps, histogram).
void APIENTRY query_video_capabilities(D3D10DDI_HDEVICE,D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY,UINT size,VOID *data);

// The decoder entries that the two WDDM 2.4 layouts retype (sub IDs 6 and 7, BD-371). Each one adapts its
// arguments to the 2.1 entry it replaces, so the three layouts give the same answers.
HRESULT APIENTRY decoder_begin_rs4_0(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,
    const D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME_RS4_0 *);
HRESULT APIENTRY decoder_begin_2_4(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,
    const D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME *);
HRESULT APIENTRY decoder_submit2(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,UINT,
    const D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC *);

}
