/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
// The answers of the compute H.264 decoder: the profile it decodes, the output formats, the configurations and the
// sizes of the compressed buffers. Pure functions, no engine and no device, so ddi-video-test.cpp checks
// every row on the host. docs/design/h264-compute-decoder.md fixes each answer and says why.
//
// The lab flavour's entries read this table (ddi-video-decode-compute.cpp), together with the frame path that makes
// the claim true. The release flavour still reports zero profiles (ddi-video-decode.cpp), and it must until the
// decoder passes its gates on the unit, because a shell that names a profile it cannot then decode is worse than one
// that names none: the application asks for DXVA and loses the frame instead of going to the software decoder.
//
// The decoder is for every H.264 stream of the profile, not for this board alone, so no row depends on the
// hardware. The size limit is the one of Annex A, not a limit of the part.
#include <d3d10umddi.h>
#include <d3d11.h>
#include <dxva.h>
namespace bc250::umd {

// DXVA_ModeH264_E, which d3d11.h names D3D11_DECODER_PROFILE_H264_VLD_NOFGT. The profile without film grain
// synthesis and without FMO or ASO. WHCP accepts it alone, and the other H.264 GUIDs stay unreported because
// their streams are concealed rather than decoded (docs/design/h264-compute-decoder.md).
//
// The value is written out rather than taken from the DEFINE_GUID of dxva.h, because that one needs initguid.h to
// become a definition and a header that does so defines every DXVA GUID in each translation unit that reads it.
// The GUIDs of the H.264 modes differ in the last digit of Data1 alone, so the comparison below reads the whole
// structure and ddi-video-test.cpp checks that it rejects the next mode along.
inline constexpr GUID kDecoderProfileH264={0x1b81be68,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};

// The profiles this shell decodes, in the order the runtime reads them.
inline constexpr GUID kDecoderProfiles[]={kDecoderProfileH264};
constexpr UINT decoder_profile_total() { return UINT(sizeof(kDecoderProfiles)/sizeof(kDecoderProfiles[0])); }

constexpr bool same_guid(const GUID &a,const GUID &b) {
    if (a.Data1!=b.Data1 || a.Data2!=b.Data2 || a.Data3!=b.Data3) return false;
    for (unsigned i=0;i<8;++i) if (a.Data4[i]!=b.Data4[i]) return false;
    return true;
}
constexpr bool decoder_profile_known(const GUID &profile) {
    for (const auto &p:kDecoderProfiles) if (same_guid(p,profile)) return true;
    return false;
}

// The output formats of the profile. NV12 only: DXGI_FORMAT_420_OPAQUE waits for a host and a lab check of the
// engine, and WHCP asks for both, so that check is work of its own and not an assumption here.
constexpr bool decoder_output_format(const GUID &profile,DXGI_FORMAT format) {
    return decoder_profile_known(profile) && format==DXGI_FORMAT_NV12;
}

// The size limit. Annex A level 5.2: MaxFS is 36864 macroblocks, and no side is above 4096 samples. A desc outside
// it gets no configuration, so the runtime cannot make the decoder for a picture the passes would refuse.
inline constexpr UINT kDecoderMaxSide=4096;
inline constexpr UINT kDecoderMaxMbs=36864;
constexpr bool decoder_size_allowed(UINT width,UINT height) {
    if (!width || !height || width>kDecoderMaxSide || height>kDecoderMaxSide) return false;
    // The macroblock count of the padded picture, which is what the passes work on.
    return ((width+15u)/16u)*((height+15u)/16u)<=kDecoderMaxMbs;
}

// Allowed NV12 output view dimensions for a decoder of `sampleWidth x sampleHeight`:
// the view must cover the declared sample area and not exceed the macroblock-aligned coded
// picture size (for example 1920x1080 and 1920x1088 both pass for a 1080p decoder, while
// smaller views truncate output and larger views leave trailing samples unwritten).
constexpr bool decoder_output_view_size_allowed(UINT sampleWidth,UINT sampleHeight,UINT viewWidth,UINT viewHeight) {
    if (!decoder_size_allowed(sampleWidth,sampleHeight) || !viewWidth || !viewHeight) return false;
    const UINT codedWidth=((sampleWidth+15u)/16u)*16u;
    const UINT codedHeight=((sampleHeight+15u)/16u)*16u;
    return viewWidth>=sampleWidth && viewWidth<=codedWidth &&
        viewHeight>=sampleHeight && viewHeight<=codedHeight;
}

// The configurations. Two, and the order is the shell's preference: ConfigBitstreamRaw 2 is the short slice
// control (DXVA_Slice_H264_Short) and 1 is the long one (DXVA_Slice_H264_Long). Both go through the same parser,
// because the long format still carries the slice NAL unit in the bitstream buffer and the decoder parses the
// header itself either way. The short one comes first because hosts prefer it.
inline constexpr UCHAR kDecoderConfigsRaw[]={2,1};
constexpr UINT decoder_config_total(UINT width,UINT height) {
    return decoder_size_allowed(width,height) ? UINT(sizeof(kDecoderConfigsRaw)/sizeof(kDecoderConfigsRaw[0])) : 0u;
}

// DXVA_NoEncrypt, the GUID of no encryption, in all three encryption fields: this shell has no crypto session.
inline constexpr GUID kDecoderNoEncrypt={0x1b81beD0,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};

// One configuration by index. The index must be below decoder_config_total of the same size.
constexpr D3D11_1DDI_VIDEO_DECODER_CONFIG decoder_config_at(UINT index) {
    D3D11_1DDI_VIDEO_DECODER_CONFIG c{};
    c.guidConfigBitstreamEncryption=kDecoderNoEncrypt;
    c.guidConfigMBcontrolEncryption=kDecoderNoEncrypt;
    c.guidConfigResidDiffEncryption=kDecoderNoEncrypt;
    c.ConfigBitstreamRaw=index<sizeof(kDecoderConfigsRaw)/sizeof(kDecoderConfigsRaw[0]) ? kDecoderConfigsRaw[index] : 0;
    // Every other field stays 0: raster order of the macroblock control, no residual difference path and no
    // minimum render target count of our own.
    return c;
}

// The compressed buffers the decoder reads, and the size of each one for a picture of `mbs` macroblocks. The
// runtime asks for a type by index, so the order is fixed here.
inline constexpr D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE kDecoderBufferTypes[]={
    D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM,
};
constexpr UINT decoder_buffer_type_total() {
    return UINT(sizeof(kDecoderBufferTypes)/sizeof(kDecoderBufferTypes[0]));
}

// Annex A limits a macroblock of an 8-bit 4:2:0 picture to 3200 bits, which is 400 bytes, and the slice headers
// of a picture fit in 64 KiB. So this is an upper bound on the compressed picture and not a measurement.
inline constexpr UINT kDecoderBytesPerMb=400;
inline constexpr UINT kDecoderBitstreamSlack=64u*1024u;
constexpr UINT decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE type,UINT mbs) {
    switch (type) {
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS: return UINT(sizeof(DXVA_PicParams_H264));
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX: return UINT(sizeof(DXVA_Qmatrix_H264));
    // One entry for each slice, and a picture has at most one slice for each macroblock. The long structure is
    // the larger of the two, so this size holds either format.
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL: return UINT(sizeof(DXVA_Slice_H264_Long))*mbs;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM: return kDecoderBytesPerMb*mbs+kDecoderBitstreamSlack;
    default: return 0;
    }
}

// The real time claim. No measurement of this part exists above 1920x1088, so above that the answer says non real
// time rather than claiming a rate nobody measured.
inline constexpr UINT kDecoderRealTimeWidth=1920;
inline constexpr UINT kDecoderRealTimeHeight=1088;
constexpr bool decoder_non_real_time(UINT width,UINT height) {
    return width>kDecoderRealTimeWidth || height>kDecoderRealTimeHeight;
}

}
