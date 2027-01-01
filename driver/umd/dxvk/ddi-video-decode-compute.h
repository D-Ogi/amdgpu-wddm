/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
// The decoder entries of the lab flavour (ddi-video-decode-compute.cpp). ddi-video-decode.cpp defines each table entry
// once and, in the lab flavour, hands its arguments to the function of the same name here.
#include "ddi-video-decode.h"
#if AMDGPU_WDDM_LAB_FLAVOUR
namespace bc250::umd::compute {
void APIENTRY lab_decoder_profile_count(D3D10DDI_HDEVICE,UINT *count);
void APIENTRY lab_decoder_profile(D3D10DDI_HDEVICE,UINT,GUID *profile);
void APIENTRY lab_check_decoder_format(D3D10DDI_HDEVICE,const GUID *,DXGI_FORMAT,BOOL *supported);
void APIENTRY lab_decoder_config_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT *count);
void APIENTRY lab_decoder_config(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT,
    D3D11_1DDI_VIDEO_DECODER_CONFIG *config);
void APIENTRY lab_decoder_buffer_type_count(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT *count);
void APIENTRY lab_decoder_buffer_info(D3D10DDI_HDEVICE,const D3D11_1DDI_VIDEO_DECODER_DESC *,UINT,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *info);
SIZE_T APIENTRY lab_decoder_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODER *);
HRESULT APIENTRY lab_decoder_create(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODER *,D3D11_1DDI_HDECODE,
    D3D11_1DDI_HRTDECODE);
void APIENTRY lab_decoder_destroy(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE);
HRESULT APIENTRY lab_decoder_begin(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *);
void APIENTRY lab_decoder_end(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE);
HRESULT APIENTRY lab_decoder_submit(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,UINT,
    const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *);
HRESULT APIENTRY lab_decoder_submit1(D3D10DDI_HDEVICE,D3D11_1DDI_HDECODE,UINT,
    const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *);
SIZE_T APIENTRY lab_decoder_view_size(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *);
HRESULT APIENTRY lab_decoder_view_create(D3D10DDI_HDEVICE,const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *,
    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW,D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW);
void APIENTRY lab_decoder_view_destroy(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW);
void APIENTRY lab_query_video_capabilities(D3D10DDI_HDEVICE,D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY,UINT size,VOID *data);
}
#endif
