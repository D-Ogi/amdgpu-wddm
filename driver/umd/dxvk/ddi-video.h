/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
// The D3D11 video DDIs of this shell (tester.38, BD-223). The runtime asks for them through RetrieveSubObject
// (D3D10DDIARG_CREATEDEVICE::ppfnRetrieveSubObject), one sub ID for each table layout. Without that entry the
// runtime has no video table, ID3D11Device::QueryInterface(ID3D11VideoDevice) fails, and a browser reports no
// overlay support at all.
//
// The video processor is the engine's (DXVK ID3D11VideoDevice and ID3D11VideoContext). Each DDI object holds the
// engine COM object of the same kind; a view is made from the engine resource of the DDI resource
// (DdiResource::object). The caps, the formats and the colour spaces are this shell's own answers
// (ddi-video-caps.h) intersected with the engine's actual directional format support.
//
// There is no decoder: this GPU's VCN block is not driven by this driver. The decoder answers say so: no profile,
// no config, no content protection, and a create that the runtime should never send fails with a status its page
// allows.
#include "ddi-entry.h"
#include "ddi-video-caps.h"
#include <d3d11.h>
namespace bc250::umd {
struct DdiVideoProcessorEnum {
    ID3D11VideoProcessorEnumerator *object=nullptr;
    VideoFormatSupport formats{};
};
struct DdiVideoProcessor {
    ID3D11VideoProcessor *object=nullptr;
};
struct DdiVideoProcessorInputView {
    ID3D11VideoProcessorInputView *object=nullptr;
};
struct DdiVideoProcessorOutputView {
    ID3D11VideoProcessorOutputView *object=nullptr;
};
// The sub IDs this shell answers and the size of the table each one asks for. The 11.1, 2.0 and 2.1 layouts begin
// with the same members in the same order, so one table of the 2.1 layout fills each of them (static checks in
// ddi-video.cpp). The two 2.4 layouts (sub IDs 6 and 7, BD-371) retype entries in place, so each has its own table,
// built from the 2.1 table with the changed entries adapted to the 2.1 ones.
SIZE_T video_table_size(UINT32 subId);
// The video table in the WDDM 2.1 layout. Every member is set.
D3DWDDM2_1DDI_VIDEODEVICEFUNCS make_video_device_table();
// The tables of the two 2.4 layouts: the 2.1 table, with BeginFrame (histogram requests) and SubmitBuffers2 (stripe
// counts) in the RS4_0 layout, and also the key exchange with flags and its MT entry in the final layout.
D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0 make_video_device_table_rs4_0();
D3DWDDM2_4DDI_VIDEODEVICEFUNCS make_video_device_table_2_4();
HRESULT APIENTRY retrieve_subobject(D3D10DDI_HDEVICE,UINT32 subId,SIZE_T paramSize,void *params,
    SIZE_T outputSize,void *output);
// The conversions of the DDI arguments into the engine's API arguments. Pure, so the host test checks them.
D3D11_VIDEO_PROCESSOR_CONTENT_DESC convert_video_content(const D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC &);
D3D11_VIDEO_PROCESSOR_COLOR_SPACE convert_video_space(const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE &);
D3D11_VIDEO_COLOR convert_video_color(const D3D11_1DDI_VIDEO_COLOR &);
// A video processor view of a 2D texture of `format`: false when the format is not one this processor reads (input)
// or writes (output), or the slice range is more than one slice (no stereo). The create entries answer
// DXGI_ERROR_UNSUPPORTED for false, the status their pages name for a view the driver cannot make.
bool plan_video_input_view(const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW &,DXGI_FORMAT format,
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC &);
bool plan_video_output_view(const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW &,DXGI_FORMAT format,
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC &);
// The statuses of the HRESULT entries that cannot succeed here, one per entry, each one named on the entry's
// reference page (ref/ddi-display/d3d10umddi.md). Where a page names no status, the create-type entries answer
// E_OUTOFMEMORY, the status every sibling create page names. ddi-video-test.cpp checks the table against the pages.
struct VideoRefusal { const char *entry; const char *page; HRESULT status; };
extern const VideoRefusal kVideoRefusals[];
extern const unsigned kVideoRefusalCount;
// The status of `entry` in the table above, or E_FAIL for a name that is not in it. Both video units refuse
// through it, so one table answers for the processor, the decoder and the content protection.
HRESULT video_refusal(const char *entry);
// The bounded diagnostic line of RetrieveSubObject (both flavours): which sub ID the runtime asked for, and whether
// this shell answered it. Lab arm A reads it to learn the layout the runtime takes at our interface.
unsigned video_subobject_notes_left();
}
