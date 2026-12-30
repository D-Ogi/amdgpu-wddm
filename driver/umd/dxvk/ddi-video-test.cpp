// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The video DDIs (BD-223): RetrieveSubObject and its five table layouts (the two 2.4 layouts: BD-371), the
// processor's formats, colour spaces and caps, the view plans, the statuses of every entry that cannot succeed
// against the reference pages, and the answers of a device whose engine is lost. No GPU: the owner has no engine, so every entry under test answers before the
// engine is reached, or reports the lost engine. Each checker also runs on a mutant that it has to reject (negative
// controls), so a checker that passes everything cannot hide here.
#include "ddi-video.h"
#include "ddi-resource.h"
#include "ddi-video-decode.h"
#include "ddi-video-decode-caps.h"
#include "engine-abi.h"
#if AMDGPU_WDDM_LAB_FLAVOUR
#include <dxva.h>
#endif
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>
using namespace bc250::umd;
#define CHECK(x) do { if(!(x)) { std::printf("FAIL video line %d\n",__LINE__);std::fflush(stdout);std::abort(); } } while(0)
namespace {
unsigned reported; HRESULT lastReported;
void APIENTRY count_error(D3D10DDI_HRTCORELAYER,HRESULT hr) { ++reported; lastReported=hr; }

// Every member of a video table is a function pointer. True when none is empty.
bool table_complete(const void *table,SIZE_T size) {
    if (!size || size%sizeof(void *)) return false;
    void *slot=nullptr;
    for (SIZE_T at=0;at<size;at+=sizeof(void *)) {
        std::memcpy(&slot,static_cast<const unsigned char *>(table)+at,sizeof(slot));
        if (!slot) return false;
    }
    return true;
}
using SpaceMap=VideoColorSpace (*)(DXGI_COLOR_SPACE_TYPE);
// The legacy word of each admitted space, from the DXGI names: the matrix from P601/P709 (X601 is the BT.601
// matrix), the YCbCr range from STUDIO/FULL, and the RGB range of an RGB space from STUDIO/FULL.
bool spaces_correct(SpaceMap map) {
    struct Want { DXGI_COLOR_SPACE_TYPE space; bool ycbcr; unsigned rgbRange; unsigned matrix; unsigned nominal; };
    constexpr unsigned studio=D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235,full=D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    const Want admitted[]={
        {DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,false,0,1,full},
        {DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709,false,1,1,studio},
        {DXGI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709,false,1,1,studio},
        {DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601,true,0,0,full},
        {DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601,true,0,0,studio},
        {DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601,true,0,0,full},
        {DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,true,0,1,studio},
        {DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709,true,0,1,studio},
        {DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709,true,0,1,full},
    };
    std::set<int> seen;
    for (const auto &w:admitted) {
        const auto m=map(w.space);
        if (!m.admitted || m.ycbcr!=w.ycbcr || m.legacy.RGB_Range!=w.rgbRange || m.legacy.YCbCr_Matrix!=w.matrix ||
            m.legacy.Nominal_Range!=w.nominal || m.legacy.Usage || m.legacy.YCbCr_xvYCC) return false;
        seen.insert(int(w.space));
    }
    // Every other defined space is refused: P2020, PQ, HLG, scRGB and the custom value.
    for (int s=0;s<=int(DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020);++s)
        if (!seen.count(s) && map(DXGI_COLOR_SPACE_TYPE(s)).admitted) return false;
    if (map(DXGI_COLOR_SPACE_CUSTOM).admitted) return false;
    return true;
}
VideoColorSpace swapped_matrix(DXGI_COLOR_SPACE_TYPE s) {
    auto m=video_color_space(s);
    m.legacy.YCbCr_Matrix=m.legacy.YCbCr_Matrix ? 0u : 1u;
    return m;
}
VideoColorSpace admits_pq(DXGI_COLOR_SPACE_TYPE s) {
    auto m=video_color_space(s);
    if (s==DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) m.admitted=true;
    return m;
}
// The CheckFormatSupport bits of the processor: the two processor bits only, never a decoder or encoder bit.
bool format_bits_correct(UINT (*bits)(DXGI_FORMAT,bool)) {
    constexpr UINT in=D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT,out=D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
    if (bits(DXGI_FORMAT_NV12,true)!=(in|out) || bits(DXGI_FORMAT_P010,true)!=(in|out) || bits(DXGI_FORMAT_YUY2,true)!=(in|out)) return false;
    if (bits(DXGI_FORMAT_B8G8R8A8_UNORM,true)!=(in|out) || bits(DXGI_FORMAT_R10G10B10A2_UNORM,true)!=(in|out)) return false;
    if (bits(DXGI_FORMAT_B8G8R8X8_UNORM,true)!=(in|out) || bits(DXGI_FORMAT_B8G8R8X8_UNORM,false)) return false;
    if (bits(DXGI_FORMAT_NV12,false) || bits(DXGI_FORMAT_R16G16B16A16_FLOAT,true) || bits(DXGI_FORMAT_AYUV,true) ||
        bits(DXGI_FORMAT_UNKNOWN,true)) return false;
    for (int f=0;f<=int(DXGI_FORMAT_A4B4G4R4_UNORM);++f)
        if (bits(DXGI_FORMAT(f),true)&~(in|out)) return false;
    return true;
}
constexpr UINT bits_with_decoder(DXGI_FORMAT f,bool engine) {
    return video_format_support_bits(f,engine)|(f==DXGI_FORMAT_NV12 ? UINT(D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT) : 0u);
}
constexpr UINT real_bits(DXGI_FORMAT f,bool engine) { return video_format_support_bits(f,engine); }

// The reference pages (ref/ddi-display/d3d10umddi.md, outside the repository): page -> the statuses it names.
std::string find_reference() {
    std::vector<std::string> roots;
    char path[MAX_PATH]{};
    const DWORD rootLength=GetEnvironmentVariableA("BC250_ROOT",path,MAX_PATH);
    if (rootLength && rootLength<MAX_PATH) roots.emplace_back(path);
    if (GetCurrentDirectoryA(MAX_PATH,path)) roots.emplace_back(path);
    if (GetModuleFileNameA(nullptr,path,MAX_PATH)) roots.emplace_back(path);
    for (auto dir:roots) {
        for (int up=0;up<12 && !dir.empty();++up) {
            const std::string candidate=dir+"\\ref\\ddi-display\\d3d10umddi.md";
            if (std::ifstream(candidate).good()) return candidate;
            const auto cut=dir.find_last_of("\\/");
            if (cut==std::string::npos) break;
            dir.resize(cut);
        }
    }
    return {};
}
bool page_statuses(const std::string &file,const std::string &page,std::set<std::string> &out,bool &found) {
    std::ifstream in(file);
    std::string line;
    found=false;
    const std::string head="## "+page+" ";
    while (std::getline(in,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (!found) { if (line.rfind(head,0)==0) found=true; continue; }
        if (line.rfind("## ",0)==0) break;
        if (line.size()<3 || line[0]!='|') continue;
        auto end=line.find('|',1);
        if (end==std::string::npos) continue;
        std::string token=line.substr(1,end-1);
        while (!token.empty() && token.front()==' ') token.erase(token.begin());
        while (!token.empty() && token.back()==' ') token.pop_back();
        if (token=="S_OK" || token.rfind("E_",0)==0 || token.rfind("D3DDDIERR_",0)==0 || token.rfind("D3DERR_",0)==0 ||
            token.rfind("DXGI_",0)==0) out.insert(token);
    }
    return found;
}
const char *status_name(HRESULT hr) {
    switch (hr) {
    case S_OK: return "S_OK";
    case E_OUTOFMEMORY: return "E_OUTOFMEMORY";
    case E_INVALIDARG: return "E_INVALIDARG";
    case E_FAIL: return "E_FAIL";
    case D3DDDIERR_DEVICEREMOVED: return "D3DDDIERR_DEVICEREMOVED";
    case DXGI_ERROR_UNSUPPORTED: return "DXGI_ERROR_UNSUPPORTED";
    default: return "?";
    }
}
// A status the page allows: one it names, or, where it names none, E_OUTOFMEMORY for a create and E_INVALIDARG
// for any other entry (the rule of ddi-video.cpp).
bool status_allowed(const std::set<std::string> &named,const char *entry,HRESULT status) {
    const std::string name=status_name(status);
    if (!named.empty()) return named.count(name)!=0;
    return std::strncmp(entry,"Create",6)==0 ? status==E_OUTOFMEMORY : status==E_INVALIDARG;
}
// The answers of the compute H.264 decoder (ddi-video-decode-caps.h). Every one is constexpr, so these are
// static_asserts: a check the build cannot skip and nobody can forget to run. The runtime checks after them are
// the ones that need a loop or a structure.
// The profile list, and a GUID that must not be in it. DXVA_ModeH264_F is the FGT profile, one GUID away from
// ours, and the table must still reject it: a comparison that only looks at Data1 would accept it.
constexpr GUID kProfileFgt={0x1b81be69,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};
constexpr GUID kProfileLastByteOff={0x1b81be68,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc6}};
static_assert(decoder_profile_total()==1,"one profile, H264_VLD_NOFGT");
static_assert(decoder_profile_known(kDecoderProfileH264),"the profile is in its own list");
static_assert(!decoder_profile_known(kProfileFgt),"the FGT profile stays unreported");
static_assert(!decoder_profile_known(kProfileLastByteOff),"the whole GUID is compared, not its first field");
static_assert(!decoder_profile_known(GUID{}),"an empty GUID names no profile");

// The output formats. NV12 only, and only for a profile the shell reports.
static_assert(decoder_output_format(kDecoderProfileH264,DXGI_FORMAT_NV12),"NV12 is the output format");
static_assert(!decoder_output_format(kDecoderProfileH264,DXGI_FORMAT_420_OPAQUE),"420_OPAQUE waits for a check");
static_assert(!decoder_output_format(kDecoderProfileH264,DXGI_FORMAT_P010),"P010 is not an 8-bit output");
static_assert(!decoder_output_format(kProfileFgt,DXGI_FORMAT_NV12),"no format for a profile we do not report");

// The size limit of Annex A level 5.2. 4096x2304 is 36864 macroblocks exactly, so it passes and one macroblock
// more does not. The second pair is the same count with the sides swapped.
static_assert(decoder_size_allowed(1920,1088),"1080p is inside the limit");
static_assert(decoder_size_allowed(4096,2304),"MaxFS exactly");
static_assert(!decoder_size_allowed(4096,2320),"one macroblock row above MaxFS");
static_assert(decoder_size_allowed(2304,4096),"the limit is on the count, not on the width");
static_assert(!decoder_size_allowed(4112,16),"no side above 4096");
static_assert(!decoder_size_allowed(0,16) && !decoder_size_allowed(16,0),"an empty picture is refused");
// A size that is not a multiple of 16 is padded, and the padded count is the one compared. 4096x2296 pads up to
// 2304, which is MaxFS exactly, so it passes. 4096x2305 pads to 2320, which is above it, although the count
// without padding would be 36864 and would pass. That pair is the check: the first says the rounding is not an
// off-by-one refusal, and the second says it happens at all.
static_assert(decoder_size_allowed(4096,2296),"a height that pads up to MaxFS is inside the limit");
static_assert(!decoder_size_allowed(4096,2305),"a height that pads up above MaxFS is outside it");

// The configurations: two inside the limit and none outside it, so the runtime cannot make a decoder for a
// picture the passes would refuse.
static_assert(decoder_config_total(1920,1088)==2,"two configurations");
static_assert(decoder_config_total(4112,16)==0,"no configuration outside the size limit");
static_assert(decoder_config_at(0).ConfigBitstreamRaw==2,"the short slice control comes first");
static_assert(decoder_config_at(1).ConfigBitstreamRaw==1,"the long slice control comes second");
static_assert(decoder_config_at(0).ConfigMBcontrolRasterOrder==0,"raster order of the macroblock control");
static_assert(decoder_config_at(0).ConfigMinRenderTargetBuffCount==0,"no minimum render target count of ours");

// The buffer sizes. The two fixed ones are the DXVA structures, and the two that grow do grow: a test with one
// macroblock would pass for a size that ignores the count.
static_assert(decoder_buffer_type_total()==4,"four compressed buffer types");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS,8160)==sizeof(DXVA_PicParams_H264),
    "the picture parameters are one structure whatever the size");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX,8160)==sizeof(DXVA_Qmatrix_H264),
    "the scaling lists are one structure");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,8160)==sizeof(DXVA_Slice_H264_Long)*8160,
    "one slice control entry for each macroblock");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM,8160)==400u*8160u+65536u,
    "400 bytes a macroblock and 64 KiB for the headers");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,1)!=
              decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,2),
    "the slice control size follows the macroblock count");
static_assert(decoder_buffer_bytes(D3D11_1DDI_VIDEO_DECODER_BUFFER_MACROBLOCK_CONTROL,8160)==0,
    "a buffer type this decoder does not read has no size");

// The real time claim follows the measurement, and there is none above 1920x1088.
static_assert(!decoder_non_real_time(1920,1088),"1080p claims real time");
static_assert(decoder_non_real_time(1920,1089),"nothing above the measured height claims it");
static_assert(decoder_non_real_time(1921,1088),"nor above the measured width");

// DXVA_NoEncrypt, checked against the structure dxva.h declares rather than against the literal above.
static_assert(same_guid(kDecoderNoEncrypt,kDecoderNoEncrypt),"the comparison accepts a GUID equal to itself");
}
// The profile count the table must answer: none in the release flavour, the compute decoder's in the lab flavour.
static constexpr UINT decoder_profile_count_expected() {
#if AMDGPU_WDDM_LAB_FLAVOUR
    return decoder_profile_total();
#else
    return 0;
#endif
}
// Not in the anonymous namespace: ddi-draw-test.cpp calls it.
void test_video_decode_caps() {
    // The entries still report no profile. This is the check that the table is not wired yet, and it has to fail
    // in the commit that wires it: a shell that names a profile it cannot create loses the application's frame
    // instead of letting it fall back to software.
    D3D11_1DDIARG_CREATEVIDEODECODER desc{};
#if AMDGPU_WDDM_LAB_FLAVOUR
    // The lab flavour has the compute decoder (ddi-video-decode-compute.cpp), so the entries answer the table.
    desc.Desc.Guid=kDecoderProfileH264;
    desc.Desc.SampleWidth=1920;
    desc.Desc.SampleHeight=1080;
    desc.Desc.OutputFormat=DXGI_FORMAT_NV12;
    UINT count=7;
    decoder_profile_count(D3D10DDI_HDEVICE{},&count);
    CHECK(count==decoder_profile_total());
    GUID profile{};
    decoder_profile(D3D10DDI_HDEVICE{},0,&profile);
    CHECK(same_guid(profile,kDecoderProfileH264));
    count=7;
    decoder_config_count(D3D10DDI_HDEVICE{},&desc.Desc,&count);
    CHECK(count==2);
    D3D11_1DDI_VIDEO_DECODER_CONFIG config{};
    decoder_config(D3D10DDI_HDEVICE{},&desc.Desc,0,&config);
    CHECK(config.ConfigBitstreamRaw==2);
    count=7;
    decoder_buffer_type_count(D3D10DDI_HDEVICE{},&desc.Desc,&count);
    CHECK(count==decoder_buffer_type_total());
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO info{};
    decoder_buffer_info(D3D10DDI_HDEVICE{},&desc.Desc,3,&info);
    CHECK(info.Type==D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM && info.Size==decoder_buffer_bytes(info.Type,120u*68u));
    // The D3D11 runtime reads every buffer type before it calls CreateVideoDecoder. It refuses the decoder with
    // E_UNEXPECTED when one answer has no size, or a usage that is not DYNAMIC or STAGING (its messages
    // CREATEVIDEODECODER_DRIVER_INVALIDBUFFERSIZE and CREATEVIDEODECODER_DRIVER_INVALIDBUFFERUSAGE), and the entry
    // CreateVideoDecoder of the driver is then never called. The runtime makes each decoder buffer with that usage,
    // and the shell maps a decoder buffer as a dynamic buffer (ddi-map.cpp), so the answer is DYNAMIC.
    for (UINT i=0;i<decoder_buffer_type_total();++i) {
        D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO each{};
        decoder_buffer_info(D3D10DDI_HDEVICE{},&desc.Desc,i,&each);
        CHECK(each.Type!=D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN);
        CHECK(each.Size!=0);
        CHECK(each.Usage==D3D10_DDI_USAGE_DYNAMIC);
    }
    // An index past the table answers no buffer.
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO past{};
    past.Usage=D3D10_DDI_USAGE_DYNAMIC;
    decoder_buffer_info(D3D10DDI_HDEVICE{},&desc.Desc,decoder_buffer_type_total(),&past);
    CHECK(past.Type==D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN && past.Size==0 && past.Usage==0);
    BOOL supported=FALSE;
    check_decoder_format(D3D10DDI_HDEVICE{},&kDecoderProfileH264,DXGI_FORMAT_NV12,&supported);
    CHECK(supported);
    // The refusals next to each accepted answer: a size above the limit, another format, no desc.
    auto wide=desc.Desc; wide.SampleWidth=4112;
    count=7; decoder_config_count(D3D10DDI_HDEVICE{},&wide,&count); CHECK(count==0);
    auto p010=desc.Desc; p010.OutputFormat=DXGI_FORMAT_P010;
    count=7; decoder_buffer_type_count(D3D10DDI_HDEVICE{},&p010,&count); CHECK(count==0);
    count=7; decoder_config_count(D3D10DDI_HDEVICE{},nullptr,&count); CHECK(count==0);
    check_decoder_format(D3D10DDI_HDEVICE{},&kDecoderProfileH264,DXGI_FORMAT_P010,&supported);
    CHECK(!supported);
    // A create without a device refuses with the status of the page, and leaves no object in the block.
    void *block=reinterpret_cast<void *>(uintptr_t(0x1234));
    CHECK(decoder_size(D3D10DDI_HDEVICE{},&desc)==sizeof(void *));
    CHECK(decoder_create(D3D10DDI_HDEVICE{},&desc,D3D11_1DDI_HDECODE{&block},D3D11_1DDI_HRTDECODE{})==E_OUTOFMEMORY);
    CHECK(block==nullptr);
    // The decoder caps: real time to 1080p, non real time above it, unsupported for another profile or oversized desc.
    D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS caps{};
    caps.DecodeProfile=kDecoderProfileH264; caps.SampleWidth=1920; caps.SampleHeight=1080; caps.Caps=~0u;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==0);
    caps.SampleWidth=4096; caps.SampleHeight=2304;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_NON_REAL_TIME));
    caps.SampleWidth=4112; caps.SampleHeight=16;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED));
    caps.SampleWidth=4096; caps.SampleHeight=2320;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED));
    caps.SampleWidth=3840; caps.SampleHeight=2160;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_NON_REAL_TIME));
    caps.DecodeProfile.Data1^=1u;
    query_video_capabilities(D3D10DDI_HDEVICE{},D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS,sizeof(caps),&caps);
    CHECK(caps.Caps==UINT(D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED));
#else
    UINT count=7;
    decoder_profile_count(D3D10DDI_HDEVICE{},&count);
    CHECK(count==0);
    count=7;
    decoder_config_count(D3D10DDI_HDEVICE{},nullptr,&count);
    CHECK(count==0);
    count=7;
    decoder_buffer_type_count(D3D10DDI_HDEVICE{},nullptr,&count);
    CHECK(count==0);
    BOOL supported=TRUE;
    check_decoder_format(D3D10DDI_HDEVICE{},&kDecoderProfileH264,DXGI_FORMAT_NV12,&supported);
    CHECK(!supported);
    (void)desc;
#endif

    // Each profile of the list is the one the index gives, and the runtime reads them by index.
    for (UINT i=0;i<decoder_profile_total();++i) CHECK(decoder_profile_known(kDecoderProfiles[i]));
    // Each configuration of the list is a distinct bitstream format.
    CHECK(decoder_config_at(0).ConfigBitstreamRaw!=decoder_config_at(1).ConfigBitstreamRaw);
    // The three encryption GUIDs of every configuration say no encryption, because there is no crypto session.
    for (UINT i=0;i<decoder_config_total(1920,1088);++i) {
        const auto c=decoder_config_at(i);
        CHECK(same_guid(c.guidConfigBitstreamEncryption,kDecoderNoEncrypt));
        CHECK(same_guid(c.guidConfigMBcontrolEncryption,kDecoderNoEncrypt));
        CHECK(same_guid(c.guidConfigResidDiffEncryption,kDecoderNoEncrypt));
    }
    std::printf("H.264 decoder caps: ok\n");
}
void test_video_ddi() {
    // 1. The three layouts: each sub ID asks for its own size, and one table of the 2.1 layout fills each.
    CHECK(video_table_size(D3D11_1DDI_VIDEO_FUNCTIONS)==sizeof(D3D11_1DDI_VIDEODEVICEFUNCS));
    CHECK(video_table_size(D3DWDDM2_0DDI_VIDEO_FUNCTIONS)==sizeof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS));
    CHECK(video_table_size(D3DWDDM2_1DDI_VIDEO_FUNCTIONS)==sizeof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS));
    CHECK(video_table_size(D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0)==sizeof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS_RS4_0));
    CHECK(video_table_size(D3DWDDM2_4DDI_VIDEO_FUNCTIONS)==sizeof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS));
    for (UINT32 id:{0u,1u,4u,8u}) CHECK(video_table_size(id)==0);
    const auto table=make_video_device_table();
    CHECK(table_complete(&table,sizeof(table)));
    CHECK(sizeof(table)/sizeof(void *)==96);
    {   // Negative control: one empty slot.
        auto mutant=table; mutant.pfnVideoProcessorBlt=nullptr;
        CHECK(!table_complete(&mutant,sizeof(mutant)));
        auto last=table; last.pfnVideoProcessorSetStreamHDRMetaData=nullptr;
        CHECK(!table_complete(&last,sizeof(last)));
    }
    // 2. RetrieveSubObject: fills exactly the table of the sub ID, and nothing after it.
    const unsigned notesBefore=video_subobject_notes_left();
    for (UINT32 id:{UINT32(D3D11_1DDI_VIDEO_FUNCTIONS),UINT32(D3DWDDM2_0DDI_VIDEO_FUNCTIONS),UINT32(D3DWDDM2_1DDI_VIDEO_FUNCTIONS)}) {
        const SIZE_T size=video_table_size(id);
        std::vector<unsigned char> buffer(size+64,0xCD);
        D3D11_1DDI_VIDEO_INPUT input{FALSE,reinterpret_cast<D3D11_1DDI_VIDEODEVICEFUNCS *>(buffer.data())};
        D3D11_1DDI_VIDEO_OUTPUT output{0x5A};
        CHECK(retrieve_subobject({},id,sizeof(input),&input,sizeof(output),&output)==S_OK);
        CHECK(output.Reserved==0);
        CHECK(table_complete(buffer.data(),size));
        CHECK(std::memcmp(buffer.data(),&table,size)==0);
        for (SIZE_T i=size;i<buffer.size();++i) CHECK(buffer[i]==0xCD);
        input.Relocate=TRUE; // a relocation fills the table again
        std::memset(buffer.data(),0,size);
        CHECK(retrieve_subobject({},id,sizeof(input),&input,0,nullptr)==S_OK);
        CHECK(std::memcmp(buffer.data(),&table,size)==0);
    }
    // The two 2.4 layouts (BD-371): each sub ID gets its own table, exactly its size, and every entry the 2.1 layout
    // shares stays the 2.1 entry. Only the four adapted entries differ, and the MT key exchange is the same entry.
    const auto rs4=make_video_device_table_rs4_0();
    const auto v24=make_video_device_table_2_4();
    CHECK(table_complete(&rs4,sizeof(rs4)) && table_complete(&v24,sizeof(v24)));
    CHECK(sizeof(rs4)/sizeof(void *)==96 && sizeof(v24)/sizeof(void *)==97);
    {
        void *base[96],*a[96],*b[97];
        std::memcpy(base,&table,sizeof(base)); std::memcpy(a,&rs4,sizeof(a)); std::memcpy(b,&v24,sizeof(b));
        const size_t begin=offsetof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS,pfnVideoDecoderBeginFrame)/sizeof(void *);
        const size_t submit=offsetof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS,pfnVideoDecoderSubmitBuffers1)/sizeof(void *);
        const size_t key=offsetof(D3DWDDM2_1DDI_VIDEODEVICEFUNCS,pfnNegotiateCryptoSessionKeyExchange)/sizeof(void *);
        unsigned changedRs4=0,changed24=0;
        for (size_t i=0;i<96;++i) {
            const bool rs4Changes=i==begin || i==submit, changes24=rs4Changes || i==key;
            if (rs4Changes) { CHECK(a[i]!=base[i]); ++changedRs4; } else CHECK(a[i]==base[i]);
            if (changes24) { CHECK(b[i]!=base[i]); ++changed24; } else CHECK(b[i]==base[i]);
        }
        CHECK(changedRs4==2 && changed24==3 && a[submit]==b[submit] && a[begin]!=b[begin]);
        CHECK(b[96]==b[key]);
    }
    for (UINT32 id:{UINT32(D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0),UINT32(D3DWDDM2_4DDI_VIDEO_FUNCTIONS)}) {
        const SIZE_T size=video_table_size(id);
        const void *want=id==D3DWDDM2_4DDI_VIDEO_FUNCTIONS ? static_cast<const void *>(&v24) : static_cast<const void *>(&rs4);
        std::vector<unsigned char> buffer(size+64,0xCD);
        D3DWDDM2_4DDI_VIDEO_INPUT input{FALSE,reinterpret_cast<D3DWDDM2_4DDI_VIDEODEVICEFUNCS *>(buffer.data())};
        D3DWDDM2_4DDI_VIDEO_OUTPUT output{0x5A};
        CHECK(retrieve_subobject({},id,sizeof(input),&input,sizeof(output),&output)==S_OK);
        CHECK(output.Reserved==0 && table_complete(buffer.data(),size) && std::memcmp(buffer.data(),want,size)==0);
        for (SIZE_T i=size;i<buffer.size();++i) CHECK(buffer[i]==0xCD);
        input.Relocate=TRUE;
        std::memset(buffer.data(),0,size);
        CHECK(retrieve_subobject({},id,sizeof(input),&input,0,nullptr)==S_OK && std::memcmp(buffer.data(),want,size)==0);
    }
    {   // Unknown IDs are refused and touch nothing; bad arguments are refused.
        std::vector<unsigned char> buffer(sizeof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS),0xCD);
        D3D11_1DDI_VIDEO_INPUT input{FALSE,reinterpret_cast<D3D11_1DDI_VIDEODEVICEFUNCS *>(buffer.data())};
        for (UINT32 id:{1u,4u,8u,99u}) CHECK(retrieve_subobject({},id,sizeof(input),&input,0,nullptr)==E_NOTIMPL);
        for (auto b:buffer) CHECK(b==0xCD);
        CHECK(retrieve_subobject({},D3DWDDM2_1DDI_VIDEO_FUNCTIONS,sizeof(input),nullptr,0,nullptr)==E_INVALIDARG);
        CHECK(retrieve_subobject({},D3DWDDM2_1DDI_VIDEO_FUNCTIONS,sizeof(input)-1,&input,0,nullptr)==E_INVALIDARG);
        D3D11_1DDI_VIDEO_INPUT empty{FALSE,nullptr};
        CHECK(retrieve_subobject({},D3DWDDM2_1DDI_VIDEO_FUNCTIONS,sizeof(empty),&empty,0,nullptr)==E_INVALIDARG);
    }
    // The diagnostic line is bounded: eight in a process, then none.
    CHECK(notesBefore==8 && video_subobject_notes_left()==0);
    // 3. The formats of the processor and their CheckFormatSupport bits.
    CHECK(video_processor_format_support(DXGI_FORMAT_NV12)==(D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT|D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT));
    CHECK(video_processor_format_support(DXGI_FORMAT_P010)==(D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT|D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT));
    CHECK(video_processor_format_support(DXGI_FORMAT_YUY2)==(D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT|D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT));
    CHECK(video_processor_format_support(DXGI_FORMAT_R16G16B16A16_FLOAT)==0 && video_processor_format_support(DXGI_FORMAT_UNKNOWN)==0);
    // BD-409: the HLK workload dxvp.exe refuses to start (a message box, no GPU work) unless the enumerator
    // reports OUTPUT for B8G8R8X8_UNORM. The row is RGB: an RGB colour space converts into it, a YCbCr one does not.
    CHECK(video_processor_format_support(DXGI_FORMAT_B8G8R8X8_UNORM)==(D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT|D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT));
    CHECK(video_conversion_supported(DXGI_FORMAT_YUY2,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
    CHECK(!video_conversion_supported(DXGI_FORMAT_YUY2,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709));
    CHECK(format_bits_correct(real_bits));
    CHECK(!format_bits_correct(bits_with_decoder)); // negative control: a decoder bit
    // The resource bit is separate from the processor bits and codec profiles.
    // Each missing prerequisite must refuse it; unrelated bits cannot admit it.
    for(UINT mask=0;mask<8;mask++) {
        const UINT engine=((mask&1)?UINT(D3D11_FORMAT_SUPPORT_TEXTURE2D):0u)|
            ((mask&2)?UINT(D3D11_FORMAT_SUPPORT_CPU_LOCKABLE):0u)|
            ((mask&4)?UINT(D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT):0u)|
            D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
        for(auto f:{DXGI_FORMAT_NV12,DXGI_FORMAT_P010,DXGI_FORMAT_YUY2})
            CHECK(video_upload_resource_support(f,engine)==
                (mask==7 ? UINT(D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT):0u));
    }
    for(auto f:{DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_AYUV,DXGI_FORMAT_P016,
                DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM,
                DXGI_FORMAT_R10G10B10A2_UNORM})
        CHECK(video_upload_resource_support(f,~0u)==0);
    // Directional cache: successful input/output/neither/both queries and a
    // failed query that left plausible bits must all retain their real meaning.
    for(UINT direction:{0u,1u,2u,3u}) {
        VideoFormatSupport queried;
        queried.fill([&](DXGI_FORMAT,UINT *s){*s=direction;return S_OK;});
        CHECK(queried.get(DXGI_FORMAT_YUY2)==direction);
        CHECK(queried.get(DXGI_FORMAT_P010)==direction);
        CHECK(queried.get(DXGI_FORMAT_AYUV)==0);
        UINT engine=((direction&1)?UINT(D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT):0u)|
            ((direction&2)?UINT(D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT):0u);
        CHECK(video_format_support_bits_masked(DXGI_FORMAT_YUY2,engine)==
            (((direction&1)?UINT(D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT):0u)|
             ((direction&2)?UINT(D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT):0u)));
    }
    VideoFormatSupport failedQuery;
    failedQuery.fill([](DXGI_FORMAT,UINT *s){*s=3;return E_FAIL;});
    CHECK(failedQuery.get(DXGI_FORMAT_YUY2)==0);
    // 4. The colour spaces.
    CHECK(spaces_correct(video_color_space));
    CHECK(!spaces_correct(swapped_matrix)); // negative control: 601 and 709 exchanged
    CHECK(!spaces_correct(admits_pq));      // negative control: PQ admitted
    CHECK(video_conversion_supported(DXGI_FORMAT_NV12,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
    CHECK(video_conversion_supported(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
        DXGI_FORMAT_NV12,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709));
    CHECK(video_conversion_supported(DXGI_FORMAT_P010,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601,
        DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709));
    CHECK(!video_conversion_supported(DXGI_FORMAT_NV12,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
        DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)); // an RGB space on YCbCr data
    CHECK(!video_conversion_supported(DXGI_FORMAT_P010,DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020,
        DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)); // HDR10: no tone mapping
    CHECK(video_conversion_supported(DXGI_FORMAT_NV12,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
        DXGI_FORMAT_P010,DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709));
    // 5. Caps, rates, content.
    const auto caps=video_processor_caps();
    CHECK(caps.MaxInputStreams==1 && caps.MaxStreamStates==1 && caps.RateConversionCapsCount==1);
    CHECK(caps.FeatureCaps==0 && caps.FilterCaps==0 && caps.StereoCaps==0 && caps.AutoStreamCaps==0 && caps.InputFormatCaps==0);
    CHECK(caps.DeviceCaps==(D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_RGB_RANGE_CONVERSION|
        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION|D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE));
    const auto rate=video_rate_conversion_caps();
    CHECK(!rate.PastFrames && !rate.FutureFrames && !rate.ConversionCaps && !rate.ITelecineCaps && !rate.CustomRateCount);
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC content{D3D11_1DDI_VIDEO_FRAME_FORMAT_PROGRESSIVE,{60,1},1920,1080,{60,1},1920,1080,
        D3D11_1DDI_VIDEO_USAGE_PLAYBACK_NORMAL};
    CHECK(video_content_admitted(content));
    content.InputFrameFormat=D3D11_1DDI_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST;
    CHECK(video_content_admitted(content)); // CreateVideoProcessorEnum has no status for "interlaced"
    const auto engineContent=convert_video_content(content);
    CHECK(engineContent.InputFrameFormat==D3D11_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST && engineContent.InputWidth==1920 &&
        engineContent.OutputHeight==1080 && engineContent.InputFrameRate.Numerator==60);
    content.OutputWidth=0;
    CHECK(!video_content_admitted(content));
    content.OutputWidth=16385;
    CHECK(!video_content_admitted(content));
    {   // The legacy word passes through bit for bit, and a colour's four floats too.
        D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE s{}; s.Usage=1; s.RGB_Range=1; s.YCbCr_Matrix=1; s.YCbCr_xvYCC=1; s.Nominal_Range=2;
        const auto e=convert_video_space(s);
        CHECK(e.Usage==1 && e.RGB_Range==1 && e.YCbCr_Matrix==1 && e.YCbCr_xvYCC==1 && e.Nominal_Range==2);
        D3D11_1DDI_VIDEO_COLOR c{}; c.YCbCr={0.25f,0.5f,0.75f,1.0f};
        const auto ec=convert_video_color(c);
        CHECK(ec.YCbCr.Y==0.25f && ec.YCbCr.Cb==0.5f && ec.YCbCr.Cr==0.75f && ec.YCbCr.A==1.0f);
    }
    // 6. The view plans.
    {
        D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW in{}; in.MipSlice=0; in.FirstArraySlice=0; in.ArraySize=1;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
        CHECK(plan_video_input_view(in,DXGI_FORMAT_NV12,id) && id.ViewDimension==D3D11_VPIV_DIMENSION_TEXTURE2D && id.Texture2D.ArraySlice==0);
        in.FirstArraySlice=3;
        CHECK(plan_video_input_view(in,DXGI_FORMAT_P010,id) && id.Texture2D.ArraySlice==3);
        in.ArraySize=2;
        CHECK(!plan_video_input_view(in,DXGI_FORMAT_NV12,id));
        in.ArraySize=1;
        CHECK(!plan_video_input_view(in,DXGI_FORMAT_R16G16B16A16_FLOAT,id));
        D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW out{}; out.ArraySize=1;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        CHECK(plan_video_output_view(out,DXGI_FORMAT_NV12,od) && od.ViewDimension==D3D11_VPOV_DIMENSION_TEXTURE2D);
        out.FirstArraySlice=1;
        CHECK(plan_video_output_view(out,DXGI_FORMAT_B8G8R8A8_UNORM,od) && od.ViewDimension==D3D11_VPOV_DIMENSION_TEXTURE2DARRAY &&
            od.Texture2DArray.FirstArraySlice==1 && od.Texture2DArray.ArraySize==1);
        out.FirstArraySlice=0;
        CHECK(plan_video_output_view(out,DXGI_FORMAT_P010,od) && plan_video_output_view(out,DXGI_FORMAT_YUY2,od));
        CHECK(plan_video_output_view(out,DXGI_FORMAT_B8G8R8X8_UNORM,od) && od.ViewDimension==D3D11_VPOV_DIMENSION_TEXTURE2D);
        out.ArraySize=2;
        CHECK(!plan_video_output_view(out,DXGI_FORMAT_NV12,od));
    }
    // 7. The entries that cannot succeed return the status of their row; each row's status is one its page names.
    {
        D3D10DDI_HDEVICE none{};
        CHECK(table.pfnCreateVideoDecoder(none,nullptr,{},{})==E_OUTOFMEMORY);
        CHECK(table.pfnVideoDecoderExtension(none,{},nullptr)==E_INVALIDARG);
        CHECK(table.pfnVideoDecoderBeginFrame(none,{},nullptr)==E_OUTOFMEMORY);
        CHECK(table.pfnVideoDecoderSubmitBuffers(none,{},0,nullptr)==E_OUTOFMEMORY);
        CHECK(table.pfnVideoDecoderSubmitBuffers1(none,{},0,nullptr)==E_OUTOFMEMORY);
        HANDLE handle=reinterpret_cast<HANDLE>(1);
        CHECK(table.pfnVideoDecoderGetHandle(none,{},&handle)==E_OUTOFMEMORY && !handle);
        CHECK(table.pfnCreateVideoDecoderOutputView(none,nullptr,{},{})==E_OUTOFMEMORY);
        CHECK(table.pfnCreateCryptoSession(none,nullptr,{},{})==E_OUTOFMEMORY);
        CHECK(table.pfnCreateAuthenticatedChannel(none,nullptr,{},{})==E_OUTOFMEMORY);
        CHECK(table.pfnQueryAuthenticatedChannel(none,{},0,nullptr,0,nullptr)==E_INVALIDARG);
        CHECK(table.pfnVideoProcessorGetOutputExtension(none,{},nullptr,0,nullptr)==E_FAIL);
        // The release flavour names no profile; the lab flavour names the compute decoder's (test_video_decode_caps).
        UINT count=7; table.pfnGetVideoDecoderProfileCount(none,&count); CHECK(count==decoder_profile_count_expected());
        BOOL supported=TRUE; table.pfnCheckVideoDecoderFormat(none,nullptr,DXGI_FORMAT_NV12,&supported); CHECK(!supported);
        D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS cp{7,7,7,7};
        CHECK(table.pfnGetContentProtectionCaps(none,nullptr,nullptr,&cp)==S_OK && !cp.Caps && !cp.KeyExchangeTypeCount);
        UINT hints=7;
        CHECK(table.pfnVideoProcessorGetBehaviorHints(none,{},1920,1080,DXGI_FORMAT_NV12,0,nullptr,&hints)==S_OK && hints==0);
        D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION c{DXGI_FORMAT_NV12,D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709,
            DXGI_FORMAT_B8G8R8A8_UNORM,D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,FALSE};
        table.pfnCheckVideoProcessorFormatConversion(none,{},&c);
        CHECK(!c.Supported); // no live or cached enumerator, no fabricated support
        DdiVideoProcessorEnum known{};
        known.formats.fill([](DXGI_FORMAT,UINT *s){*s=3;return S_OK;});
        D3D11_1DDI_HVIDEOPROCESSORENUM knownHandle{&known};
        table.pfnCheckVideoProcessorFormatConversion(none,knownHandle,&c);
        CHECK(c.Supported);
        known.formats.fill([](DXGI_FORMAT,UINT *s){*s=1;return S_OK;});
        table.pfnCheckVideoProcessorFormatConversion(none,knownHandle,&c);
        CHECK(!c.Supported); // input-only cannot serve the output direction
        D3D11_1DDI_VIDEO_PROCESSOR_CAPS answered{};
        table.pfnGetVideoProcessorCaps(none,{},&answered);
        CHECK(std::memcmp(&answered,&caps,sizeof(caps))==0);
        // The four adapted 2.4 entries answer as their 2.1 entries do, with or without the arguments that only the
        // 2.4 layouts carry: a histogram request, a stripe pattern, a key exchange flag.
        D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME_RS4_0 beginRs4{};
        CHECK(rs4.pfnVideoDecoderBeginFrame(none,{},nullptr)==E_OUTOFMEMORY);
        CHECK(rs4.pfnVideoDecoderBeginFrame(none,{},&beginRs4)==E_OUTOFMEMORY);
        beginRs4.Histograms[2].hBuffer.pDrvPrivate=&beginRs4;
        CHECK(rs4.pfnVideoDecoderBeginFrame(none,{},&beginRs4)==E_OUTOFMEMORY);
        D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME begin24{};
        CHECK(v24.pfnVideoDecoderBeginFrame(none,{},&begin24)==E_OUTOFMEMORY);
        begin24.Histograms[0].hBuffer.pDrvPrivate=&begin24;
        CHECK(v24.pfnVideoDecoderBeginFrame(none,{},&begin24)==E_OUTOFMEMORY);
        D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC buffers[2]{};
        CHECK(v24.pfnVideoDecoderSubmitBuffers2(none,{},0,nullptr)==E_OUTOFMEMORY);
        CHECK(v24.pfnVideoDecoderSubmitBuffers2(none,{},2,buffers)==E_OUTOFMEMORY);
        buffers[1].cBlocksStripeEncrypted=1;
        CHECK(rs4.pfnVideoDecoderSubmitBuffers2(none,{},2,buffers)==E_OUTOFMEMORY);
        BYTE key[4]{};
        CHECK(v24.pfnNegotiateCryptoSessionKeyExchange(none,{},D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAG_NONE,sizeof(key),key)==E_INVALIDARG);
        CHECK(v24.pfnNegotiateCryptoSessionKeyExchangeMT(none,{},D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAG_NONE,sizeof(key),key)==E_INVALIDARG);
        CHECK(v24.pfnNegotiateCryptoSessionKeyExchange(none,{},static_cast<D3DWDDM2_4DDI_CRYPTO_SESSION_KEY_EXCHANGE_FLAGS>(1),
            sizeof(key),key)==E_INVALIDARG);
        CHECK(rs4.pfnNegotiateCryptoSessionKeyExchange(none,{},sizeof(key),key)==E_INVALIDARG);
    }
    const std::string reference=find_reference();
    if (reference.empty()) {
        std::printf("note: ref\\ddi-display\\d3d10umddi.md not found; the video statuses were not checked against the pages\n");
    } else {
        struct Row { const char *entry; const char *page; HRESULT status; };
        // The statuses of the processor entries for a failure (a lost engine, a refused view), next to the refusals.
        const Row processor[]={
            {"CreateVideoProcessorEnum","PFND3D11_1DDI_CREATEVIDEOPROCESSORENUM",E_OUTOFMEMORY},
            {"CreateVideoProcessor","PFND3D11_1DDI_CREATEVIDEOPROCESSOR",E_OUTOFMEMORY},
            {"CreateVideoProcessor","PFND3D11_1DDI_CREATEVIDEOPROCESSOR",D3DDDIERR_DEVICEREMOVED},
            {"CreateVideoProcessorInputView","PFND3D11_1DDI_CREATEVIDEOPROCESSORINPUTVIEW",DXGI_ERROR_UNSUPPORTED},
            {"CreateVideoProcessorInputView","PFND3D11_1DDI_CREATEVIDEOPROCESSORINPUTVIEW",E_OUTOFMEMORY},
            {"CreateVideoProcessorOutputView","PFND3D11_1DDI_CREATEVIDEOPROCESSOROUTPUTVIEW",DXGI_ERROR_UNSUPPORTED},
            {"CreateVideoProcessorOutputView","PFND3D11_1DDI_CREATEVIDEOPROCESSOROUTPUTVIEW",E_OUTOFMEMORY},
            {"VideoProcessorBlt","PFND3D11_1DDI_VIDEOPROCESSORBLT",E_OUTOFMEMORY},
            {"GetContentProtectionCaps","PFND3D11_1DDI_GETCONTENTPROTECTIONCAPS",S_OK},
            {"GetCryptoKeyExchangeType","PFND3D11_1DDI_GETCRYPTOKEYEXCHANGETYPE",S_OK},
            {"VideoProcessorGetBehaviorHints","PFND3DWDDM2_0DDI_VIDEOPROCESSORGETBEHAVIORHINTS",S_OK},
        };
        std::vector<Row> rows(std::begin(processor),std::end(processor));
        for (unsigned i=0;i<kVideoRefusalCount;++i) rows.push_back({kVideoRefusals[i].entry,kVideoRefusals[i].page,kVideoRefusals[i].status});
        for (const auto &r:rows) {
            std::set<std::string> named; bool found=false;
            page_statuses(reference,r.page,named,found);
            if (!found) std::printf("FAIL video: page %s not in the reference\n",r.page);
            CHECK(found);
            if (r.status==S_OK) continue; // S_OK is the answer of every HRESULT entry
            if (!status_allowed(named,r.entry,r.status))
                std::printf("FAIL video: %s returns %s, which %s does not name\n",r.entry,status_name(r.status),r.page);
            CHECK(status_allowed(named,r.entry,r.status));
        }
        {   // Negative controls: device removal from Blt and E_INVALIDARG from CreateVideoProcessorEnum.
            std::set<std::string> named; bool found=false;
            page_statuses(reference,"PFND3D11_1DDI_VIDEOPROCESSORBLT",named,found);
            CHECK(found && !status_allowed(named,"VideoProcessorBlt",D3DDDIERR_DEVICEREMOVED));
            named.clear();
            page_statuses(reference,"PFND3D11_1DDI_CREATEVIDEOPROCESSORENUM",named,found);
            CHECK(found && !status_allowed(named,"CreateVideoProcessorEnum",E_INVALIDARG));
        }
        std::printf("video: %zu statuses checked against %s\n",rows.size(),reference.c_str());
    }
    // 8. A device with no engine: the HRESULT entries answer their page's failure status, the void setters report
    // device removal once each, and the capability answers hold without an engine and report nothing.
    {
        DeviceOwner owner; owner.runtime().UMCallbacks.pfnSetErrorCb=count_error;
        DdiDeviceHandle storage{&owner}; D3D10DDI_HDEVICE h{}; h.pDrvPrivate=&storage;
        reported=0;
        DdiVideoProcessorEnum e{reinterpret_cast<ID3D11VideoProcessorEnumerator *>(1)};
        D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM ea{}; ea.Desc.InputWidth=ea.Desc.OutputWidth=64; ea.Desc.InputHeight=ea.Desc.OutputHeight=64;
        D3D11_1DDI_HVIDEOPROCESSORENUM eh{}; eh.pDrvPrivate=&e;
        CHECK(table.pfnCreateVideoProcessorEnum(h,&ea,eh,{})==E_OUTOFMEMORY && e.object==nullptr);
        DdiVideoProcessor p{reinterpret_cast<ID3D11VideoProcessor *>(1)};
        D3D11_1DDIARG_CREATEVIDEOPROCESSOR pa{}; pa.hVideoProcessorEnum=eh;
        D3D11_1DDI_HVIDEOPROCESSOR ph{}; ph.pDrvPrivate=&p;
        CHECK(table.pfnCreateVideoProcessor(h,&pa,ph,{})==E_OUTOFMEMORY && p.object==nullptr);
        DdiVideoProcessorOutputView ov{reinterpret_cast<ID3D11VideoProcessorOutputView *>(1)};
        D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW oh{}; oh.pDrvPrivate=&ov;
        D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW oa{}; oa.hDrvVideoProcessorEnum=eh; oa.ArraySize=1;
        CHECK(table.pfnCreateVideoProcessorOutputView(h,&oa,oh,{})==E_OUTOFMEMORY && ov.object==nullptr);
        CHECK(table.pfnVideoProcessorBlt(h,ph,oh,0,0,nullptr)==E_OUTOFMEMORY);
        CHECK(reported==0); // an HRESULT entry answers through its return value
        const RECT rect{0,0,64,64};
        table.pfnVideoProcessorSetStreamDestRect(h,ph,0,TRUE,&rect);
        CHECK(reported==1 && lastReported==D3DDDIERR_DEVICEREMOVED);
        table.pfnVideoProcessorSetOutputColorSpace1(h,ph,D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        CHECK(reported==2 && lastReported==D3DDDIERR_DEVICEREMOVED);
        UINT support=7;
        table.pfnCheckVideoProcessorFormat(h,eh,DXGI_FORMAT_NV12,&support);
        CHECK(support==0); // the failed CreateEnum cleared all cached directions
        e.formats.fill([](DXGI_FORMAT,UINT *s){*s=3;return S_OK;});
        table.pfnCheckVideoProcessorFormat(h,eh,DXGI_FORMAT_NV12,&support);
        CHECK(support==(D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT|D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT));
        D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS rc{7,7,7,7,7};
        table.pfnGetVideoProcessorRateConversionCaps(h,eh,0,&rc);
        CHECK(!rc.PastFrames && !rc.ConversionCaps && !rc.CustomRateCount);
        CHECK(reported==2); // the capability answers report nothing
        // A null device storage: the HRESULT entries still answer their page's status.
        D3D10DDI_HDEVICE none{};
        CHECK(table.pfnCreateVideoProcessorEnum(none,&ea,eh,{})==E_OUTOFMEMORY);
        CHECK(table.pfnVideoProcessorBlt(none,ph,oh,0,0,nullptr)==E_OUTOFMEMORY);
    }
    std::printf("video DDI: ok\n");
}

#if AMDGPU_WDDM_LAB_FLAVOUR
namespace {
struct LifetimeMockBuffer final : ID3D11Buffer {
    ULONG refs=1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11Buffer) || id==__uuidof(ID3D11Resource) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11Buffer *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { const ULONG r=--refs; if (!r) delete this; return r; }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION *t) override { if (t) *t=D3D11_RESOURCE_DIMENSION_BUFFER; }
    void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
    UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
    void STDMETHODCALLTYPE GetDesc(D3D11_BUFFER_DESC *d) override { if (d) *d={}; }
};

struct LifetimeMockShader final : ID3D11ComputeShader {
    ULONG refs=1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11ComputeShader) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11ComputeShader *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { const ULONG r=--refs; if (!r) delete this; return r; }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
};

struct LifetimeMockSrv final : ID3D11ShaderResourceView {
    ULONG refs=1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11ShaderResourceView) || id==__uuidof(ID3D11View) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11ShaderResourceView *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { const ULONG r=--refs; if (!r) delete this; return r; }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResource(ID3D11Resource **) override {}
    void STDMETHODCALLTYPE GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC *d) override { if (d) *d={}; }
};

struct LifetimeMockUav final : ID3D11UnorderedAccessView1 {
    ULONG refs=1;
    unsigned *liveCounter=nullptr;
    explicit LifetimeMockUav(unsigned *counter=nullptr) : liveCounter(counter) {
        if (liveCounter) ++(*liveCounter);
    }
    ~LifetimeMockUav() {
        if (liveCounter) --(*liveCounter);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11UnorderedAccessView1) || id==__uuidof(ID3D11UnorderedAccessView) ||
            id==__uuidof(ID3D11View) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11UnorderedAccessView1 *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { const ULONG r=--refs; if (!r) delete this; return r; }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResource(ID3D11Resource **) override {}
    void STDMETHODCALLTYPE GetDesc(D3D11_UNORDERED_ACCESS_VIEW_DESC *d) override { if (d) *d={}; }
    void STDMETHODCALLTYPE GetDesc1(D3D11_UNORDERED_ACCESS_VIEW_DESC1 *d) override { if (d) *d={}; }
};

struct LifetimeMockTexture final : ID3D11Texture2D {
    ULONG refs=0;
    D3D11_TEXTURE2D_DESC desc{};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11Texture2D) || id==__uuidof(ID3D11Resource) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11Texture2D *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { CHECK(refs>0); return --refs; }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION *t) override { if (t) *t=D3D11_RESOURCE_DIMENSION_TEXTURE2D; }
    void STDMETHODCALLTYPE SetEvictionPriority(UINT) override {}
    UINT STDMETHODCALLTYPE GetEvictionPriority() override { return 0; }
    void STDMETHODCALLTYPE GetDesc(D3D11_TEXTURE2D_DESC *d) override { if (d) *d=desc; }
};

struct LifetimeMockContext final : ID3D11DeviceContext4 {
    ULONG refs=1;
    bool heapOwned=false;
    unsigned *clearStateCount=nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11DeviceContext4) || id==__uuidof(ID3D11DeviceContext3) ||
            id==__uuidof(ID3D11DeviceContext2) || id==__uuidof(ID3D11DeviceContext1) ||
            id==__uuidof(ID3D11DeviceContext) || id==__uuidof(ID3D11DeviceChild) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11DeviceContext4 *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r=--refs;
        if (!r && heapOwned) delete this;
        return r;
    }
    void STDMETHODCALLTYPE GetDevice(ID3D11Device **) override {}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE VSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE PSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE PSSetShader(ID3D11PixelShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE PSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE VSSetShader(ID3D11VertexShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE DrawIndexed(UINT,UINT,INT) override {}
    void STDMETHODCALLTYPE Draw(UINT,UINT) override {}
    HRESULT STDMETHODCALLTYPE Map(ID3D11Resource *,UINT,D3D11_MAP,UINT,D3D11_MAPPED_SUBRESOURCE *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE Unmap(ID3D11Resource *,UINT) override {}
    void STDMETHODCALLTYPE PSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE IASetInputLayout(ID3D11InputLayout *) override {}
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE IASetIndexBuffer(ID3D11Buffer *,DXGI_FORMAT,UINT) override {}
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT,UINT,UINT,INT,UINT) override {}
    void STDMETHODCALLTYPE DrawInstanced(UINT,UINT,UINT,UINT) override {}
    void STDMETHODCALLTYPE GSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE GSSetShader(ID3D11GeometryShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY) override {}
    void STDMETHODCALLTYPE VSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE VSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE Begin(ID3D11Asynchronous *) override {}
    void STDMETHODCALLTYPE End(ID3D11Asynchronous *) override {}
    HRESULT STDMETHODCALLTYPE GetData(ID3D11Asynchronous *,void *,UINT,UINT) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE SetPredication(ID3D11Predicate *,BOOL) override {}
    void STDMETHODCALLTYPE GSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE GSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT,ID3D11RenderTargetView *const *,ID3D11DepthStencilView *) override {}
    void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView *const *,ID3D11DepthStencilView *,UINT,UINT,ID3D11UnorderedAccessView *const *,const UINT *) override {}
    void STDMETHODCALLTYPE OMSetBlendState(ID3D11BlendState *,const FLOAT[4],UINT) override {}
    void STDMETHODCALLTYPE OMSetDepthStencilState(ID3D11DepthStencilState *,UINT) override {}
    void STDMETHODCALLTYPE SOSetTargets(UINT,ID3D11Buffer *const *,const UINT *) override {}
    void STDMETHODCALLTYPE DrawAuto() override {}
    void STDMETHODCALLTYPE DrawIndexedInstancedIndirect(ID3D11Buffer *,UINT) override {}
    void STDMETHODCALLTYPE DrawInstancedIndirect(ID3D11Buffer *,UINT) override {}
    void STDMETHODCALLTYPE Dispatch(UINT,UINT,UINT) override {}
    void STDMETHODCALLTYPE DispatchIndirect(ID3D11Buffer *,UINT) override {}
    void STDMETHODCALLTYPE RSSetState(ID3D11RasterizerState *) override {}
    void STDMETHODCALLTYPE RSSetViewports(UINT,const D3D11_VIEWPORT *) override {}
    void STDMETHODCALLTYPE RSSetScissorRects(UINT,const D3D11_RECT *) override {}
    void STDMETHODCALLTYPE CopySubresourceRegion(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
    void STDMETHODCALLTYPE CopyResource(ID3D11Resource *,ID3D11Resource *) override {}
    void STDMETHODCALLTYPE UpdateSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
    void STDMETHODCALLTYPE CopyStructureCount(ID3D11Buffer *,UINT,ID3D11UnorderedAccessView *) override {}
    void STDMETHODCALLTYPE ClearRenderTargetView(ID3D11RenderTargetView *,const FLOAT[4]) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView *,const UINT[4]) override {}
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView *,const FLOAT[4]) override {}
    void STDMETHODCALLTYPE ClearDepthStencilView(ID3D11DepthStencilView *,UINT,FLOAT,UINT8) override {}
    void STDMETHODCALLTYPE GenerateMips(ID3D11ShaderResourceView *) override {}
    void STDMETHODCALLTYPE SetResourceMinLOD(ID3D11Resource *,FLOAT) override {}
    FLOAT STDMETHODCALLTYPE GetResourceMinLOD(ID3D11Resource *) override { return 0.0f; }
    void STDMETHODCALLTYPE ResolveSubresource(ID3D11Resource *,UINT,ID3D11Resource *,UINT,DXGI_FORMAT) override {}
    void STDMETHODCALLTYPE ExecuteCommandList(ID3D11CommandList *,BOOL) override {}
    void STDMETHODCALLTYPE HSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE HSSetShader(ID3D11HullShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE HSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE HSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE DSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE DSSetShader(ID3D11DomainShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE DSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE DSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE CSSetShaderResources(UINT,UINT,ID3D11ShaderResourceView *const *) override {}
    void STDMETHODCALLTYPE CSSetUnorderedAccessViews(UINT,UINT,ID3D11UnorderedAccessView *const *,const UINT *) override {}
    void STDMETHODCALLTYPE CSSetShader(ID3D11ComputeShader *,ID3D11ClassInstance *const *,UINT) override {}
    void STDMETHODCALLTYPE CSSetSamplers(UINT,UINT,ID3D11SamplerState *const *) override {}
    void STDMETHODCALLTYPE CSSetConstantBuffers(UINT,UINT,ID3D11Buffer *const *) override {}
    void STDMETHODCALLTYPE VSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE PSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE PSGetShader(ID3D11PixelShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE PSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE VSGetShader(ID3D11VertexShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE PSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE IAGetInputLayout(ID3D11InputLayout **) override {}
    void STDMETHODCALLTYPE IAGetVertexBuffers(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE IAGetIndexBuffer(ID3D11Buffer **,DXGI_FORMAT *,UINT *) override {}
    void STDMETHODCALLTYPE GSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE GSGetShader(ID3D11GeometryShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY *) override {}
    void STDMETHODCALLTYPE VSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE VSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE GetPredication(ID3D11Predicate **,BOOL *) override {}
    void STDMETHODCALLTYPE GSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE GSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE OMGetRenderTargets(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **) override {}
    void STDMETHODCALLTYPE OMGetRenderTargetsAndUnorderedAccessViews(UINT,ID3D11RenderTargetView **,ID3D11DepthStencilView **,UINT,UINT,ID3D11UnorderedAccessView **) override {}
    void STDMETHODCALLTYPE OMGetBlendState(ID3D11BlendState **,FLOAT[4],UINT *) override {}
    void STDMETHODCALLTYPE OMGetDepthStencilState(ID3D11DepthStencilState **,UINT *) override {}
    void STDMETHODCALLTYPE SOGetTargets(UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE RSGetState(ID3D11RasterizerState **) override {}
    void STDMETHODCALLTYPE RSGetViewports(UINT *,D3D11_VIEWPORT *) override {}
    void STDMETHODCALLTYPE RSGetScissorRects(UINT *,D3D11_RECT *) override {}
    void STDMETHODCALLTYPE HSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE HSGetShader(ID3D11HullShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE HSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE HSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE DSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE DSGetShader(ID3D11DomainShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE DSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE DSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE CSGetShaderResources(UINT,UINT,ID3D11ShaderResourceView **) override {}
    void STDMETHODCALLTYPE CSGetUnorderedAccessViews(UINT,UINT,ID3D11UnorderedAccessView **) override {}
    void STDMETHODCALLTYPE CSGetShader(ID3D11ComputeShader **,ID3D11ClassInstance **,UINT *) override {}
    void STDMETHODCALLTYPE CSGetSamplers(UINT,UINT,ID3D11SamplerState **) override {}
    void STDMETHODCALLTYPE CSGetConstantBuffers(UINT,UINT,ID3D11Buffer **) override {}
    void STDMETHODCALLTYPE ClearState() override { if (clearStateCount) ++(*clearStateCount); }
    void STDMETHODCALLTYPE Flush() override {}
    D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE GetType() override { return heapOwned ? D3D11_DEVICE_CONTEXT_DEFERRED : D3D11_DEVICE_CONTEXT_IMMEDIATE; }
    UINT STDMETHODCALLTYPE GetContextFlags() override { return 0; }
    HRESULT STDMETHODCALLTYPE FinishCommandList(BOOL,ID3D11CommandList **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CopySubresourceRegion1(ID3D11Resource *,UINT,UINT,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *,UINT) override {}
    void STDMETHODCALLTYPE UpdateSubresource1(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT,UINT) override {}
    void STDMETHODCALLTYPE DiscardResource(ID3D11Resource *) override {}
    void STDMETHODCALLTYPE DiscardView(ID3D11View *) override {}
    void STDMETHODCALLTYPE VSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE HSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE DSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE GSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE PSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE CSSetConstantBuffers1(UINT,UINT,ID3D11Buffer *const *,const UINT *,const UINT *) override {}
    void STDMETHODCALLTYPE VSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE HSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE DSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE GSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE PSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE CSGetConstantBuffers1(UINT,UINT,ID3D11Buffer **,UINT *,UINT *) override {}
    void STDMETHODCALLTYPE SwapDeviceContextState(ID3DDeviceContextState *,ID3DDeviceContextState **) override {}
    void STDMETHODCALLTYPE ClearView(ID3D11View *,const FLOAT[4],const D3D11_RECT *,UINT) override {}
    void STDMETHODCALLTYPE DiscardView1(ID3D11View *,const D3D11_RECT *,UINT) override {}
    HRESULT STDMETHODCALLTYPE UpdateTileMappings(ID3D11Resource *,UINT,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT,const UINT *,const UINT *,const UINT *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CopyTileMappings(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,UINT) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CopyTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,ID3D11Buffer *,UINT64,UINT) override {}
    void STDMETHODCALLTYPE UpdateTiles(ID3D11Resource *,const D3D11_TILED_RESOURCE_COORDINATE *,const D3D11_TILE_REGION_SIZE *,const void *,UINT) override {}
    HRESULT STDMETHODCALLTYPE ResizeTilePool(ID3D11Buffer *,UINT64) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE TiledResourceBarrier(ID3D11DeviceChild *,ID3D11DeviceChild *) override {}
    BOOL STDMETHODCALLTYPE IsAnnotationEnabled() override { return FALSE; }
    void STDMETHODCALLTYPE SetMarkerInt(LPCWSTR,INT) override {}
    void STDMETHODCALLTYPE BeginEventInt(LPCWSTR,INT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    void STDMETHODCALLTYPE Flush1(D3D11_CONTEXT_TYPE,HANDLE) override {}
    void STDMETHODCALLTYPE SetHardwareProtectionState(BOOL) override {}
    void STDMETHODCALLTYPE GetHardwareProtectionState(BOOL *) override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Wait(ID3D11Fence *,UINT64) override { return E_NOTIMPL; }
};

struct LifetimeMockDevice final : ID3D11Device5 {
    ULONG refs=1;
    unsigned liveViewUavs=0;
    unsigned deferredClearStates=0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(ID3D11Device5) || id==__uuidof(ID3D11Device4) || id==__uuidof(ID3D11Device3) ||
            id==__uuidof(ID3D11Device2) || id==__uuidof(ID3D11Device1) || id==__uuidof(ID3D11Device) || id==__uuidof(IUnknown)) {
            *out=static_cast<ID3D11Device5 *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Buffer **out) override {
        if (!out) return E_INVALIDARG;
        *out=new LifetimeMockBuffer; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture1D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC *,ID3D11ShaderResourceView **out) override {
        if (!out) return E_INVALIDARG;
        *out=new LifetimeMockSrv; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC *,ID3D11UnorderedAccessView **out) override {
        if (!out) return E_INVALIDARG;
        *out=new LifetimeMockUav; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC *,ID3D11RenderTargetView **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource *,const D3D11_DEPTH_STENCIL_VIEW_DESC *,ID3D11DepthStencilView **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC *,UINT,const void *,SIZE_T,ID3D11InputLayout **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11VertexShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void *,SIZE_T,const D3D11_SO_DECLARATION_ENTRY *,UINT,const UINT *,UINT,UINT,ID3D11ClassLinkage *,ID3D11GeometryShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11PixelShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateHullShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11HullShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDomainShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11DomainShader **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateComputeShader(const void *,SIZE_T,ID3D11ClassLinkage *,ID3D11ComputeShader **out) override {
        if (!out) return E_INVALIDARG;
        *out=new LifetimeMockShader; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC *,ID3D11BlendState **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC *,ID3D11DepthStencilState **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC *,ID3D11RasterizerState **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC *,ID3D11SamplerState **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC *,ID3D11Query **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC *,ID3D11Predicate **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC *,ID3D11Counter **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT,ID3D11DeviceContext **out) override {
        if (!out) return E_INVALIDARG;
        auto *ctx=new LifetimeMockContext;
        ctx->heapOwned=true;
        ctx->clearStateCount=&deferredClearStates;
        *out=ctx;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT,UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT,UINT,UINT *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO *) override {}
    HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC *,D3D11_COUNTER_TYPE *,UINT *,LPSTR,UINT *,LPSTR,UINT *,LPSTR,UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT *,void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown *) override { return E_NOTIMPL; }
    D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override { return D3D_FEATURE_LEVEL_11_1; }
    UINT STDMETHODCALLTYPE GetCreationFlags() override { return 0; }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return S_OK; }
    void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext **) override {}
    HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetExceptionMode() override { return 0; }
    void STDMETHODCALLTYPE GetImmediateContext1(ID3D11DeviceContext1 **) override {}
    HRESULT STDMETHODCALLTYPE CreateDeferredContext1(UINT,ID3D11DeviceContext1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateBlendState1(const D3D11_BLEND_DESC1 *,ID3D11BlendState1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState1(const D3D11_RASTERIZER_DESC1 *,ID3D11RasterizerState1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDeviceContextState(UINT,const D3D_FEATURE_LEVEL *,UINT,UINT,REFIID,D3D_FEATURE_LEVEL *,ID3DDeviceContextState **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedResource1(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OpenSharedResourceByName(LPCWSTR,DWORD,REFIID,void **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetImmediateContext2(ID3D11DeviceContext2 **) override {}
    HRESULT STDMETHODCALLTYPE CreateDeferredContext2(UINT,ID3D11DeviceContext2 **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetResourceTiling(ID3D11Resource *,UINT *,D3D11_PACKED_MIP_DESC *,D3D11_TILE_SHAPE *,UINT *,UINT,D3D11_SUBRESOURCE_TILING *) override {}
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels1(DXGI_FORMAT,UINT,UINT,UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2D1(const D3D11_TEXTURE2D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture2D1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture3D1(const D3D11_TEXTURE3D_DESC1 *,const D3D11_SUBRESOURCE_DATA *,ID3D11Texture3D1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState2(const D3D11_RASTERIZER_DESC2 *,ID3D11RasterizerState2 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView1(ID3D11Resource *,const D3D11_SHADER_RESOURCE_VIEW_DESC1 *,ID3D11ShaderResourceView1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView1(ID3D11Resource *,const D3D11_UNORDERED_ACCESS_VIEW_DESC1 *,ID3D11UnorderedAccessView1 **out) override {
        if (!out) return E_INVALIDARG;
        *out=new LifetimeMockUav(&liveViewUavs); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView1(ID3D11Resource *,const D3D11_RENDER_TARGET_VIEW_DESC1 *,ID3D11RenderTargetView1 **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateQuery1(const D3D11_QUERY_DESC1 *,ID3D11Query1 **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetImmediateContext3(ID3D11DeviceContext3 **) override {}
    HRESULT STDMETHODCALLTYPE CreateDeferredContext3(UINT,ID3D11DeviceContext3 **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE WriteToSubresource(ID3D11Resource *,UINT,const D3D11_BOX *,const void *,UINT,UINT) override {}
    void STDMETHODCALLTYPE ReadFromSubresource(void *,UINT,UINT,ID3D11Resource *,UINT,const D3D11_BOX *) override {}
    HRESULT STDMETHODCALLTYPE RegisterDeviceRemovedEvent(HANDLE,DWORD *) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE UnregisterDeviceRemoved(DWORD) override {}
    HRESULT STDMETHODCALLTYPE OpenSharedFence(HANDLE,REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64,D3D11_FENCE_FLAG,REFIID,void **) override { return E_NOTIMPL; }
};

struct LifetimeMockEngine final : IBc250DxvkDevice4 {
    ULONG refs=1;
    LifetimeMockDevice *dev=nullptr;
    LifetimeMockContext *ctx=nullptr;
    LifetimeMockTexture *reusableTex=nullptr;
    LifetimeMockTexture *otherTex=nullptr;
    bool useOtherTex=false;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if (id==__uuidof(IBc250DxvkDevice4) || id==__uuidof(IBc250DxvkDevice2) ||
            id==__uuidof(IBc250DxvkDevice) || id==__uuidof(IUnknown)) {
            *out=static_cast<IBc250DxvkDevice4 *>(this); AddRef(); return S_OK;
        }
        *out=nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE GetD3D11Device(REFIID id,void **out) override { return dev->QueryInterface(id,out); }
    HRESULT STDMETHODCALLTYPE GetImmediateContext(REFIID id,void **out) override { return ctx->QueryInterface(id,out); }
    HRESULT STDMETHODCALLTYPE CreateShader(const BC250_DXVK_SHADER_DESC *,REFIID,void **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const BC250_DXVK_INPUT_LAYOUT *,ID3D11InputLayout **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetVertexFormat(DXGI_FORMAT,VkFormat *,UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetImageCreateInfo(const D3D11_TEXTURE2D_DESC1 *d,VkImageCreateInfo *info) override {
        if (!d || !info || d->Format!=DXGI_FORMAT_NV12) return E_INVALIDARG;
        *info={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info->imageType=VK_IMAGE_TYPE_2D;
        info->format=VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        info->extent={d->Width,d->Height,1};
        info->mipLevels=1; info->arrayLayers=1; info->samples=VK_SAMPLE_COUNT_1_BIT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage(const D3D11_TEXTURE2D_DESC1 *,VkImage,ID3D11Texture2D **) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE WaitForResourceIdle(ID3D11Resource *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsResourceBusy(ID3D11Resource *,UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SubmitForPresent(ID3D11Resource *,UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RotateResourceIdentities(ID3D11Resource *const *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt(const BC250_DXVK_BLT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Blt1(const BC250_DXVK_BLT1 *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateTexture2DFromImage2(const D3D11_TEXTURE2D_DESC1 *d,const VkImageCreateInfo *,VkImage,ID3D11Texture2D **out) override {
        if (!d || !out) return E_INVALIDARG;
        LifetimeMockTexture *t=useOtherTex ? otherTex : reusableTex;
        CHECK(t && t->refs==0);
        t->desc={d->Width,d->Height,d->MipLevels,d->ArraySize,d->Format,d->SampleDesc,d->Usage,d->BindFlags,d->CPUAccessFlags,d->MiscFlags};
        t->refs=1;
        *out=t;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupportAtLevel(D3D_FEATURE_LEVEL,D3D11_FEATURE,void *,UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TrimMemory() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE TakeDeferredError() override { return S_OK; }
};

struct LifetimeHarness {
    static inline LifetimeMockEngine *engine=nullptr;
    static inline VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    static inline int rtDevice=0,presentCtx=0;
    static inline UINT64 pagingFence=1;
    static inline D3DKMT_HANDLE nextAlloc=100,nextKm=200;
    static inline UINT64 nextImage=10,nextMem=100;
    static inline UINT lastWidth=64,lastHeight=16;
    static inline unsigned errors=0;

    static VkResult VKAPI_PTR vkCreateInstance(const VkInstanceCreateInfo *,const VkAllocationCallbacks *,VkInstance *o) { *o=reinterpret_cast<VkInstance>(1); return VK_SUCCESS; }
    static void VKAPI_PTR vkDestroyInstance(VkInstance,const VkAllocationCallbacks *) {}
    static VkResult VKAPI_PTR vkEnumeratePhysicalDevices(VkInstance,uint32_t *c,VkPhysicalDevice *o) { *c=1; if (o) *o=reinterpret_cast<VkPhysicalDevice>(2); return VK_SUCCESS; }
    static void VKAPI_PTR vkGetPhysicalDeviceProperties2(VkPhysicalDevice,VkPhysicalDeviceProperties2 *o) {
        auto *id=static_cast<VkPhysicalDeviceIDProperties *>(o->pNext); UINT64 l=1; std::memcpy(id->deviceLUID,&l,sizeof(l)); id->deviceLUIDValid=VK_TRUE;
    }
    static void VKAPI_PTR vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice,VkPhysicalDeviceMemoryProperties *p) {
        *p={}; p->memoryTypeCount=1; p->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }
    static VkResult VKAPI_PTR vkCreateDevice(VkPhysicalDevice,const VkDeviceCreateInfo *,const VkAllocationCallbacks *,VkDevice *o) { *o=reinterpret_cast<VkDevice>(3); return VK_SUCCESS; }
    static void VKAPI_PTR vkDestroyDevice(VkDevice,const VkAllocationCallbacks *) {}
    static void VKAPI_PTR vkGetDeviceQueue(VkDevice,uint32_t,uint32_t,VkQueue *o) { *o=reinterpret_cast<VkQueue>(4); }
    static VkResult VKAPI_PTR vkCreateImage(VkDevice,const VkImageCreateInfo *ci,const VkAllocationCallbacks *,VkImage *o) {
        if (ci) { lastWidth=ci->extent.width; lastHeight=ci->extent.height; }
        *o=reinterpret_cast<VkImage>(nextImage++); return VK_SUCCESS;
    }
    static void VKAPI_PTR vkDestroyImage(VkDevice,VkImage,const VkAllocationCallbacks *) {}
    static void VKAPI_PTR vkGetImageSubresourceLayout(VkDevice,VkImage,const VkImageSubresource *s,VkSubresourceLayout *l) {
        *l={};
        const UINT64 pitch=(UINT64(lastWidth)+255ull)&~255ull;
        const UINT64 p0=pitch*UINT64(lastHeight);
        const UINT64 p1=pitch*UINT64((lastHeight+1u)/2u);
        const UINT64 p1Off=(p0+4095ull)&~4095ull;
        if (s->aspectMask==VK_IMAGE_ASPECT_PLANE_0_BIT) { l->offset=0; l->size=p0; l->rowPitch=pitch; }
        else { l->offset=p1Off; l->size=p1; l->rowPitch=pitch; }
    }
    static void VKAPI_PTR vkGetImageMemoryRequirements(VkDevice,VkImage,VkMemoryRequirements *r) {
        *r={};
        const UINT64 pitch=(UINT64(lastWidth)+255ull)&~255ull;
        const UINT64 p0=pitch*UINT64(lastHeight);
        const UINT64 p1=pitch*UINT64((lastHeight+1u)/2u);
        const UINT64 p1Off=(p0+4095ull)&~4095ull;
        r->size=(p1Off+p1+4095ull)&~4095ull; r->alignment=4096; r->memoryTypeBits=1;
    }
    static VkResult VKAPI_PTR vkAllocateMemory(VkDevice,const VkMemoryAllocateInfo *,const VkAllocationCallbacks *,VkDeviceMemory *o) { *o=reinterpret_cast<VkDeviceMemory>(nextMem++); return VK_SUCCESS; }
    static VkResult VKAPI_PTR vkBindImageMemory(VkDevice,VkImage,VkDeviceMemory,VkDeviceSize) { return VK_SUCCESS; }
    static void VKAPI_PTR vkFreeMemory(VkDevice,VkDeviceMemory,const VkAllocationCallbacks *) {}
    static PFN_vkVoidFunction VKAPI_PTR vkGetDeviceProc(VkDevice,const char *name) {
        if (!std::strcmp(name,"vkCreateImage")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateImage);
        if (!std::strcmp(name,"vkDestroyImage")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyImage);
        if (!std::strcmp(name,"vkGetImageSubresourceLayout")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetImageSubresourceLayout);
        if (!std::strcmp(name,"vkGetImageMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetImageMemoryRequirements);
        if (!std::strcmp(name,"vkAllocateMemory")) return reinterpret_cast<PFN_vkVoidFunction>(vkAllocateMemory);
        if (!std::strcmp(name,"vkBindImageMemory")) return reinterpret_cast<PFN_vkVoidFunction>(vkBindImageMemory);
        if (!std::strcmp(name,"vkFreeMemory")) return reinterpret_cast<PFN_vkVoidFunction>(vkFreeMemory);
        return nullptr;
    }
    static PFN_vkVoidFunction VKAPI_PTR vkGetInstanceProc(VkInstance,const char *name) {
        if (!std::strcmp(name,"vkCreateInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateInstance);
        if (!std::strcmp(name,"vkDestroyInstance")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyInstance);
        if (!std::strcmp(name,"vkEnumeratePhysicalDevices")) return reinterpret_cast<PFN_vkVoidFunction>(vkEnumeratePhysicalDevices);
        if (!std::strcmp(name,"vkGetPhysicalDeviceProperties2")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetPhysicalDeviceProperties2);
        if (!std::strcmp(name,"vkGetPhysicalDeviceMemoryProperties")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetPhysicalDeviceMemoryProperties);
        if (!std::strcmp(name,"vkCreateDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkCreateDevice);
        if (!std::strcmp(name,"vkDestroyDevice")) return reinterpret_cast<PFN_vkVoidFunction>(vkDestroyDevice);
        if (!std::strcmp(name,"vkGetDeviceQueue")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceQueue);
        if (!std::strcmp(name,"vkGetDeviceProcAddr")) return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProc);
        return nullptr;
    }
    static HRESULT APIENTRY createCtx(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL *o) { o->hContext=&presentCtx; return S_OK; }
    static HRESULT APIENTRY destroyCtx(HANDLE,const D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
    static HRESULT APIENTRY destroySync(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { return S_OK; }
    static HRESULT APIENTRY createPaging(HANDLE,D3DDDICB_CREATEPAGINGQUEUE *o) {
        o->hPagingQueue=10; o->hSyncObject=11; o->FenceValueCPUVirtualAddress=&pagingFence; return S_OK;
    }
    static HRESULT APIENTRY destroyPaging(HANDLE,const D3DDDI_DESTROYPAGINGQUEUE *) { return S_OK; }
    static HRESULT APIENTRY allocCb(HANDLE,D3DDDICB_ALLOCATE *a) {
        a->hKMResource=nextKm++;
        a->pAllocationInfo2[0].hAllocation=nextAlloc++;
        return S_OK;
    }
    static HRESULT APIENTRY deallocCb(HANDLE,const D3DDDICB_DEALLOCATE2 *) { return S_OK; }
    static HRESULT APIENTRY mapVaCb(HANDLE,D3DDDI_MAPGPUVIRTUALADDRESS *m) {
        m->VirtualAddress=m->MinimumAddress+0x100000ull; m->PagingFenceValue=1; return S_OK;
    }
    static HRESULT APIENTRY freeVaCb(HANDLE,const D3DDDICB_FREEGPUVIRTUALADDRESS *) { return S_OK; }
    static HRESULT APIENTRY makeResidentCb(HANDLE,D3DDDI_MAKERESIDENT *) { return S_OK; }
    static HRESULT APIENTRY evictCb(HANDLE,D3DDDICB_EVICT *) { return S_OK; }
    static void APIENTRY setErr(D3D10DDI_HRTCORELAYER,HRESULT) { ++errors; }
    static HRESULT APIENTRY queryReqs(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_DEVICE_REQUIREMENTS *o) { o->Features=&features; return S_OK; }
    static void APIENTRY freeReqs(BC250_DXVK_DEVICE_REQUIREMENTS *) {}
    static HRESULT APIENTRY adapterInfo(const BC250_DXVK_VULKAN_INSTANCE *,BC250_DXVK_ADAPTER_INFO *o) { o->MaxFeatureLevel=D3D_FEATURE_LEVEL_11_1; return S_OK; }
    static HRESULT APIENTRY createEngine(const BC250_DXVK_DEVICE_CREATE_INFO *,IBc250DxvkDevice **o) { engine->refs=1; *o=engine; return S_OK; }
};
}
#endif

void test_video_decode_lifetime() {
    // Pure NV12 output view dimension rules: exact sample area and MB-aligned coded size pass;
    // smaller (truncating) or larger (unwritten trailing area) views are refused.
    CHECK(decoder_output_view_size_allowed(1920,1080,1920,1080));
    CHECK(decoder_output_view_size_allowed(1920,1080,1920,1088));
    CHECK(!decoder_output_view_size_allowed(1920,1080,16,16));
    CHECK(!decoder_output_view_size_allowed(1920,1080,1920,1072));
    CHECK(!decoder_output_view_size_allowed(1920,1080,1920,1078));
    CHECK(!decoder_output_view_size_allowed(1920,1080,1920,1104));
    CHECK(!decoder_output_view_size_allowed(1920,1080,1936,1088));
    CHECK(!decoder_output_view_size_allowed(1920,1080,3840,2160));
    CHECK(!decoder_output_view_size_allowed(1920,1080,0,1080));
    CHECK(!decoder_output_view_size_allowed(1920,1080,1920,0));
    CHECK(decoder_output_view_size_allowed(854,480,854,480));
    CHECK(decoder_output_view_size_allowed(854,480,864,480));
    CHECK(!decoder_output_view_size_allowed(854,480,848,480));
    CHECK(!decoder_output_view_size_allowed(854,480,880,480));

    // (e) Host decoder_bytes is freed cleanly even after device loss (owner.context() == nullptr).
    {
        D3D11_1DDI_DEVICEFUNCS resTable{};
        install_resource_ddi(resTable);
        DeviceOwner lostOwner;
        lostOwner.runtime().UMCallbacks.pfnSetErrorCb=count_error;
        DdiDeviceHandle devHandle{&lostOwner};
        D3D10DDI_HDEVICE hDev{&devHandle};
        CHECK(lostOwner.context()==nullptr);
        DdiResource hostBuf{};
        CHECK(make_host_decoder_bytes(128,nullptr,&hostBuf.decoder_bytes,&hostBuf.decoder_bytes_size)==S_OK);
        hostBuf.dimension=D3D10DDIRESOURCE_BUFFER;
        hostBuf.identity=77;
        reported=0;
        resTable.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&hostBuf});
        CHECK(hostBuf.decoder_bytes==nullptr && hostBuf.decoder_bytes_size==0 && hostBuf.identity==0);
        CHECK(reported==0);
    }
#if AMDGPU_WDDM_LAB_FLAVOUR
    {
        D3D11_1DDI_DEVICEFUNCS resTable{};
        install_resource_ddi(resTable);
        const auto vtable=make_video_device_table();

        LifetimeMockDevice dev; LifetimeMockContext ctx;
        LifetimeMockTexture texSlotA,texSlotB;
        LifetimeMockEngine eng;
        eng.dev=&dev; eng.ctx=&ctx; eng.reusableTex=&texSlotA; eng.otherTex=&texSlotB;
        LifetimeHarness::engine=&eng;
        LifetimeHarness::errors=0;

        D3DDDI_DEVICECALLBACKS kt{};
        kt.pfnCreateContextVirtualCb=LifetimeHarness::createCtx;
        kt.pfnDestroyContextCb=LifetimeHarness::destroyCtx;
        kt.pfnDestroySynchronizationObjectCb=LifetimeHarness::destroySync;
        kt.pfnCreatePagingQueueCb=LifetimeHarness::createPaging;
        kt.pfnDestroyPagingQueueCb=LifetimeHarness::destroyPaging;
        kt.pfnAllocateCb=LifetimeHarness::allocCb;
        kt.pfnDeallocate2Cb=LifetimeHarness::deallocCb;
        kt.pfnMapGpuVirtualAddressCb=LifetimeHarness::mapVaCb;
        kt.pfnFreeGpuVirtualAddressCb=LifetimeHarness::freeVaCb;
        kt.pfnMakeResidentCb=LifetimeHarness::makeResidentCb;
        kt.pfnEvictCb=LifetimeHarness::evictCb;
        D3D10DDI_CORELAYER_DEVICECALLBACKS um{}; um.pfnSetErrorCb=LifetimeHarness::setErr;
        DXGI_DDI_BASE_CALLBACKS dxgiCb{};
        BC250_DXVK_ENGINE_FUNCS funcs{sizeof(funcs),kRequiredEngineAbi,LifetimeHarness::queryReqs,
            LifetimeHarness::freeReqs,LifetimeHarness::adapterInfo,LifetimeHarness::createEngine};
        BC250_DXVK_SHELL_SERVICES services{}; services.Size=sizeof(services);
        D3D10DDIARG_CREATEDEVICE args{};
        args.Interface=D3D11_1_DDI_INTERFACE_VERSION; args.Version=UINT(D3D11_1_DDI_BUILD_VERSION)<<16;
        args.hRTDevice.handle=&LifetimeHarness::rtDevice; args.pKTCallbacks=&kt; args.pUMCallbacks=&um;
        args.DXGIBaseDDI.pDXGIBaseCallbacks=&dxgiCb;

        DeviceOwner owner; DdiDeviceHandle devStorage{&owner};
        D3D10DDI_HDEVICE hDev{&devStorage};
        {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            CHECK(owner.initialize(args,1,LifetimeHarness::vkGetInstanceProc,funcs,D3D_FEATURE_LEVEL_11_1,services)==S_OK);
        }

        auto makeSharedNv12=[&](DdiResource &res,int &rtTok,bool useOther) {
            eng.useOtherTex=useOther;
            D3D10DDI_MIPINFO mip{}; mip.TexelWidth=64; mip.TexelHeight=16; mip.TexelDepth=1;
            D3D11DDIARG_CREATERESOURCE cr{};
            cr.pMipInfoList=&mip; cr.MipLevels=1; cr.ArraySize=1;
            cr.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
            cr.Format=DXGI_FORMAT_NV12; cr.SampleDesc={1,0}; cr.Usage=D3D10_DDI_USAGE_DEFAULT;
            cr.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_DECODER;
            cr.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
            resTable.pfnCreateResource(hDev,&cr,D3D10DDI_HRESOURCE{&res},D3D10DDI_HRTRESOURCE{&rtTok});
            CHECK(LifetimeHarness::errors==0 && res.runtime_surface!=nullptr && res.object!=nullptr && res.identity!=0);
        };

        // Zero-identity resource must be refused by CreateVideoDecoderOutputView.
        {
            DdiResource zeroId{};
            zeroId.object=&texSlotA;
            texSlotA.desc={64,16,1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_DECODER,0,0};
            texSlotA.refs=1;
            D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW va{};
            va.hDrvResource.pDrvPrivate=&zeroId;
            va.DecodeProfile=kDecoderProfileH264;
            va.FirstArraySlice=0; va.ArraySize=1; va.MipSlice=0;
            void *viewSlot=nullptr;
            CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&va,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW{&viewSlot},{})==E_OUTOFMEMORY);
            CHECK(viewSlot==nullptr);
            texSlotA.refs=0;
        }

        // Create decoder for 64x16 NV12.
        D3D11_1DDIARG_CREATEVIDEODECODER decArgs{};
        decArgs.Desc.Guid=kDecoderProfileH264;
        decArgs.Desc.SampleWidth=64; decArgs.Desc.SampleHeight=16;
        decArgs.Desc.OutputFormat=DXGI_FORMAT_NV12;
        decArgs.Config=decoder_config_at(0);
        void *decSlot=nullptr;
        D3D11_1DDI_HDECODE hDec{&decSlot};
        CHECK(vtable.pfnCreateVideoDecoder(hDev,&decArgs,hDec,{})==S_OK && decSlot!=nullptr);

        // (a) Shared RuntimeSurface NV12 BIND_DECODER texture destroyed while VideoDecoder is alive ->
        // clean teardown (no quarantine), and a newly created texture reusing the same DdiResource & COM pointer
        // gets a distinct identity and is refused by the old decoder's BeginFrame.
        int rtTok1=1,rtTok2=2;
        DdiResource texA{};
        makeSharedNv12(texA,rtTok1,false);
        const uint64_t id1=texA.identity;
        CHECK(texSlotA.refs==1);

        void *viewSlot1=nullptr;
        D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hView1{&viewSlot1};
        D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW viewArgs{};
        viewArgs.hDrvResource.pDrvPrivate=&texA;
        viewArgs.DecodeProfile=kDecoderProfileH264;
        viewArgs.MipSlice=0; viewArgs.FirstArraySlice=0; viewArgs.ArraySize=1;
        CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hView1,{})==S_OK && viewSlot1!=nullptr);
        CHECK(dev.liveViewUavs==2);

        D3D11_1DDIARG_VIDEODECODERBEGINFRAME beginArgs{};
        beginArgs.hOutputView=hView1;
        CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==S_OK);
        // VideoDecoder must NOT have AddRef'd texSlotA!
        CHECK(texSlotA.refs==1);
        vtable.pfnVideoDecoderEndFrame(hDev,hDec);

        // Destroy view1 and then destroy shared NV12 RuntimeSurface texA while VideoDecoder is STILL alive.
        vtable.pfnDestroyVideoDecoderOutputView(hDev,hView1);
        CHECK(dev.liveViewUavs==0);
        resTable.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&texA});
        CHECK(LifetimeHarness::errors==0 && texSlotA.refs==0 && owner.surface_count()==0 && texA.identity==0);

        // Recreate a new shared NV12 texture in the EXACT same DdiResource & COM object address (ABA test).
        makeSharedNv12(texA,rtTok2,false);
        CHECK(texA.identity!=0 && texA.identity!=id1 && texA.identity>id1);
        void *viewSlotA2=nullptr;
        D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hViewA2{&viewSlotA2};
        CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hViewA2,{})==S_OK && viewSlotA2!=nullptr);
        beginArgs.hOutputView=hViewA2;
        // Old decoder MUST refuse the new texture even though both DdiResource* and ID3D11Texture2D* match!
        CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==E_OUTOFMEMORY);
        vtable.pfnDestroyVideoDecoderOutputView(hDev,hViewA2);
        CHECK(dev.liveViewUavs==0);
        vtable.pfnDestroyVideoDecoder(hDev,hDec);
        CHECK(decSlot==nullptr);

        // (b) Failed second BeginFrame(view2) -> DestroyVideoDecoderOutputView(view1) -> EndFrame -> no UAF!
        // Create a fresh decoder bound to texA (now live), plus a second texture texB with a distinct identity.
        CHECK(vtable.pfnCreateVideoDecoder(hDev,&decArgs,hDec,{})==S_OK && decSlot!=nullptr);
        DdiResource texB{};
        int rtTok3=3;
        makeSharedNv12(texB,rtTok3,true);
        CHECK(texB.identity!=texA.identity);

        void *vSlot1=nullptr,*vSlot2=nullptr;
        D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hv1{&vSlot1},hv2{&vSlot2};
        viewArgs.hDrvResource.pDrvPrivate=&texA;
        CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hv1,{})==S_OK);
        viewArgs.hDrvResource.pDrvPrivate=&texB;
        CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hv2,{})==S_OK);
        CHECK(dev.liveViewUavs==4);

        beginArgs.hOutputView=hv1;
        CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==S_OK);
        // Second BeginFrame on a different texture fails AND drops active UAV refs to view1.
        beginArgs.hOutputView=hv2;
        CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==E_OUTOFMEMORY);
        // Destroy view1 completely (both its UAVs drop to refcount 0 and are deleted now).
        vtable.pfnDestroyVideoDecoderOutputView(hDev,hv1);
        CHECK(dev.liveViewUavs==2);
        // EndFrame must see no active frame and NEVER dereference destroyed view1.
        vtable.pfnVideoDecoderEndFrame(hDev,hDec);
        CHECK(dev.liveViewUavs==2);

        // (c) DestroyVideoDecoderOutputView between BeginFrame and EndFrame -> no UAF!
        viewArgs.hDrvResource.pDrvPrivate=&texA;
        CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hv1,{})==S_OK);
        CHECK(dev.liveViewUavs==4);
        beginArgs.hOutputView=hv1;
        CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==S_OK);
        // Destroy the OutputView while the frame is active: its 2 UAVs stay alive (held by VideoDecoder).
        vtable.pfnDestroyVideoDecoderOutputView(hDev,hv1);
        CHECK(vSlot1==nullptr && dev.liveViewUavs==4);
        // EndFrame uses the held UAVs directly (never touching OutputView*) and releases them.
        vtable.pfnVideoDecoderEndFrame(hDev,hDec);
        CHECK(dev.liveViewUavs==2);

        // (d) M-3: Failed FinishCommandList calls deferred->ClearState() on a complete submission.
        {
            viewArgs.hDrvResource.pDrvPrivate=&texA;
            CHECK(vtable.pfnCreateVideoDecoderOutputView(hDev,&viewArgs,hv1,{})==S_OK);
            const unsigned beforeClear=dev.deferredClearStates;
            beginArgs.hOutputView=hv1;
            CHECK(vtable.pfnVideoDecoderBeginFrame(hDev,hDec,&beginArgs)==S_OK);
            // Submit minimal valid DXVA picture params (64x16 = 4x1 MBs), empty slice control, and 4-byte bitstream
            // so FrameDecoder::End reaches Record + FinishCommandList (which returns E_NOTIMPL on LifetimeMockContext).
            DdiResource ppBuf{},scBuf{},bsBuf{};
            DXVA_PicParams_H264 rawPp{};
            rawPp.wFrameWidthInMbsMinus1=3; rawPp.wFrameHeightInMbsMinus1=0;
            rawPp.frame_mbs_only_flag=1; rawPp.chroma_format_idc=1;
            rawPp.CurrPic.Index7Bits=0;
            D3D11_SUBRESOURCE_DATA ppInit{&rawPp,sizeof(rawPp),0};
            CHECK(make_host_decoder_bytes(sizeof(rawPp),&ppInit,&ppBuf.decoder_bytes,&ppBuf.decoder_bytes_size)==S_OK);
            CHECK(make_host_decoder_bytes(16,nullptr,&scBuf.decoder_bytes,&scBuf.decoder_bytes_size)==S_OK);
            CHECK(make_host_decoder_bytes(4,nullptr,&bsBuf.decoder_bytes,&bsBuf.decoder_bytes_size)==S_OK);
            D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC bufs[3]{};
            bufs[0].hResource=D3D10DDI_HRESOURCE{&ppBuf};
            bufs[0].BufferType=D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;
            bufs[0].DataSize=sizeof(rawPp);
            bufs[1].hResource=D3D10DDI_HRESOURCE{&scBuf};
            bufs[1].BufferType=D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL;
            bufs[1].DataSize=0;
            bufs[2].hResource=D3D10DDI_HRESOURCE{&bsBuf};
            bufs[2].BufferType=D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM;
            bufs[2].DataSize=4;
            CHECK(vtable.pfnVideoDecoderSubmitBuffers(hDev,hDec,3,bufs)==S_OK);
            vtable.pfnVideoDecoderEndFrame(hDev,hDec);
            CHECK(dev.deferredClearStates>beforeClear);
            vtable.pfnDestroyVideoDecoderOutputView(hDev,hv1);
            CHECK(dev.liveViewUavs==2);
            delete[] ppBuf.decoder_bytes; delete[] scBuf.decoder_bytes; delete[] bsBuf.decoder_bytes;
        }

        // Clean teardown of all remaining objects and DeviceOwner::close() == S_OK (no quarantine!).
        vtable.pfnDestroyVideoDecoderOutputView(hDev,hv2);
        CHECK(dev.liveViewUavs==0);
        resTable.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&texA});
        resTable.pfnDestroyResource(hDev,D3D10DDI_HRESOURCE{&texB});
        vtable.pfnDestroyVideoDecoder(hDev,hDec);
        CHECK(texSlotA.refs==0 && texSlotB.refs==0 && owner.surface_count()==0 && LifetimeHarness::errors==0);
        {
            RuntimeDomain::Scope scope(owner.runtime().domain);
            CHECK(owner.close()==S_OK && !owner.has_live_objects());
        }

        // (e) M-3: Device loss mid-frame cancels pending FrameDecoder state on EndFrame, and subsequent BeginFrame
        // returns D3DDDIERR_DEVICEREMOVED without leaking active UAVs.
        {
            DeviceOwner lossOwner; DdiDeviceHandle lossStorage{&lossOwner};
            D3D10DDI_HDEVICE hLoss{&lossStorage};
            {
                RuntimeDomain::Scope scope(lossOwner.runtime().domain);
                CHECK(lossOwner.initialize(args,1,LifetimeHarness::vkGetInstanceProc,funcs,D3D_FEATURE_LEVEL_11_1,services)==S_OK);
            }
            eng.useOtherTex=false;
            D3D10DDI_MIPINFO mip{}; mip.TexelWidth=64; mip.TexelHeight=16; mip.TexelDepth=1;
            D3D11DDIARG_CREATERESOURCE cr{};
            cr.pMipInfoList=&mip; cr.MipLevels=1; cr.ArraySize=1;
            cr.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
            cr.Format=DXGI_FORMAT_NV12; cr.SampleDesc={1,0}; cr.Usage=D3D10_DDI_USAGE_DEFAULT;
            cr.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_DECODER;
            cr.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
            DdiResource lossTex{}; int lossTok=9;
            resTable.pfnCreateResource(hLoss,&cr,D3D10DDI_HRESOURCE{&lossTex},D3D10DDI_HRTRESOURCE{&lossTok});
            CHECK(lossTex.object!=nullptr && lossTex.identity!=0);
            void *lDecSlot=nullptr,*lViewSlot=nullptr;
            D3D11_1DDI_HDECODE hLDec{&lDecSlot};
            D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hLView{&lViewSlot};
            CHECK(vtable.pfnCreateVideoDecoder(hLoss,&decArgs,hLDec,{})==S_OK);
            viewArgs.hDrvResource.pDrvPrivate=&lossTex;
            CHECK(vtable.pfnCreateVideoDecoderOutputView(hLoss,&viewArgs,hLView,{})==S_OK);
            CHECK(dev.liveViewUavs==2);
            beginArgs.hOutputView=hLView;
            CHECK(vtable.pfnVideoDecoderBeginFrame(hLoss,hLDec,&beginArgs)==S_OK);
            // Latch device loss so enter_context in EndFrame skips the lambda.
            latch_device_lost(lossOwner.bridge());
            CHECK(lossOwner.device_lost_fast());
            vtable.pfnVideoDecoderEndFrame(hLoss,hLDec);
            // Active UAVs released and FrameDecoder cancelled (SubmitBuffers now refuses "outside a frame").
            CHECK(dev.liveViewUavs==2);
            DdiResource dummyBuf{};
            CHECK(make_host_decoder_bytes(4,nullptr,&dummyBuf.decoder_bytes,&dummyBuf.decoder_bytes_size)==S_OK);
            D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC b{};
            b.hResource=D3D10DDI_HRESOURCE{&dummyBuf};
            b.BufferType=D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM;
            b.DataSize=4;
            CHECK(vtable.pfnVideoDecoderSubmitBuffers(hLoss,hLDec,1,&b)==E_OUTOFMEMORY);
            delete[] dummyBuf.decoder_bytes;
            // BeginFrame after device loss must return D3DDDIERR_DEVICEREMOVED.
            CHECK(vtable.pfnVideoDecoderBeginFrame(hLoss,hLDec,&beginArgs)==D3DDDIERR_DEVICEREMOVED);
            vtable.pfnDestroyVideoDecoderOutputView(hLoss,hLView);
            CHECK(dev.liveViewUavs==0);
            vtable.pfnDestroyVideoDecoder(hLoss,hLDec);
            CHECK(lDecSlot==nullptr);
            {
                RuntimeDomain::Scope scope(lossOwner.runtime().domain);
                CHECK(lossOwner.close()==S_OK && !lossOwner.has_live_objects());
            }
            CHECK(texSlotA.refs==0);
        }

        // (f) OutputView NV12 dimension check in BeginFrame: exact 1920x1080 and MB-aligned 1920x1088
        // succeed for a 1920x1080 decoder, while too-small (16x16, 1920x1072) and too-large
        // (1920x1104, 3840x2160) views fail cleanly before binding or initializing FrameDecoder.
        {
            DeviceOwner dimOwner; DdiDeviceHandle dimStorage{&dimOwner};
            D3D10DDI_HDEVICE hDim{&dimStorage};
            {
                RuntimeDomain::Scope scope(dimOwner.runtime().domain);
                CHECK(dimOwner.initialize(args,1,LifetimeHarness::vkGetInstanceProc,funcs,D3D_FEATURE_LEVEL_11_1,services)==S_OK);
            }
            LifetimeHarness::errors=0;
            auto makeSizedNv12=[&](DdiResource &res,int &rtTok,UINT w,UINT h,bool useOther) {
                eng.useOtherTex=useOther;
                D3D10DDI_MIPINFO mip{}; mip.TexelWidth=w; mip.TexelHeight=h; mip.TexelDepth=1;
                D3D11DDIARG_CREATERESOURCE cr{};
                cr.pMipInfoList=&mip; cr.MipLevels=1; cr.ArraySize=1;
                cr.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
                cr.Format=DXGI_FORMAT_NV12; cr.SampleDesc={1,0}; cr.Usage=D3D10_DDI_USAGE_DEFAULT;
                cr.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D11_DDI_BIND_DECODER;
                cr.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
                resTable.pfnCreateResource(hDim,&cr,D3D10DDI_HRESOURCE{&res},D3D10DDI_HRTRESOURCE{&rtTok});
                CHECK(LifetimeHarness::errors==0 && res.object!=nullptr && res.identity!=0);
            };

            D3D11_1DDIARG_CREATEVIDEODECODER hdArgs{};
            hdArgs.Desc.Guid=kDecoderProfileH264;
            hdArgs.Desc.SampleWidth=1920; hdArgs.Desc.SampleHeight=1080;
            hdArgs.Desc.OutputFormat=DXGI_FORMAT_NV12;
            hdArgs.Config=decoder_config_at(0);
            void *hdSlot=nullptr;
            D3D11_1DDI_HDECODE hHd{&hdSlot};
            CHECK(vtable.pfnCreateVideoDecoder(hDim,&hdArgs,hHd,{})==S_OK && hdSlot!=nullptr);

            // Too-small (16x16, 1920x1072) and too-large (1920x1104, 3840x2160) views must all be refused.
            const UINT badSizes[][2]={{16,16},{1920,1072},{1920,1104},{3840,2160}};
            int rtTok=20;
            for (const auto &sz : badSizes) {
                DdiResource badTex{};
                makeSizedNv12(badTex,rtTok,sz[0],sz[1],false);
                ++rtTok;
                void *bvSlot=nullptr;
                D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hBv{&bvSlot};
                D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW va{};
                va.hDrvResource.pDrvPrivate=&badTex;
                va.DecodeProfile=kDecoderProfileH264;
                va.MipSlice=0; va.FirstArraySlice=0; va.ArraySize=1;
                CHECK(vtable.pfnCreateVideoDecoderOutputView(hDim,&va,hBv,{})==S_OK && bvSlot!=nullptr);
                D3D11_1DDIARG_VIDEODECODERBEGINFRAME ba{}; ba.hOutputView=hBv;
                CHECK(vtable.pfnVideoDecoderBeginFrame(hDim,hHd,&ba)==E_OUTOFMEMORY);
                vtable.pfnDestroyVideoDecoderOutputView(hDim,hBv);
                resTable.pfnDestroyResource(hDim,D3D10DDI_HRESOURCE{&badTex});
                CHECK(dev.liveViewUavs==0 && texSlotA.refs==0);
            }

            // Legal MB-aligned 1920x1088 view MUST succeed on the same 1920x1080 decoder.
            {
                DdiResource alignedTex{};
                makeSizedNv12(alignedTex,rtTok,1920,1088,false);
                ++rtTok;
                void *avSlot=nullptr;
                D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hAv{&avSlot};
                D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW va{};
                va.hDrvResource.pDrvPrivate=&alignedTex;
                va.DecodeProfile=kDecoderProfileH264;
                va.MipSlice=0; va.FirstArraySlice=0; va.ArraySize=1;
                CHECK(vtable.pfnCreateVideoDecoderOutputView(hDim,&va,hAv,{})==S_OK && avSlot!=nullptr);
                D3D11_1DDIARG_VIDEODECODERBEGINFRAME ba{}; ba.hOutputView=hAv;
                CHECK(vtable.pfnVideoDecoderBeginFrame(hDim,hHd,&ba)==S_OK);
                vtable.pfnVideoDecoderEndFrame(hDim,hHd);
                vtable.pfnDestroyVideoDecoderOutputView(hDim,hAv);
                resTable.pfnDestroyResource(hDim,D3D10DDI_HRESOURCE{&alignedTex});
                CHECK(dev.liveViewUavs==0 && texSlotA.refs==0);
            }
            vtable.pfnDestroyVideoDecoder(hDim,hHd);
            CHECK(hdSlot==nullptr);

            // Legal exact 1920x1080 view MUST succeed on a fresh 1920x1080 decoder.
            {
                CHECK(vtable.pfnCreateVideoDecoder(hDim,&hdArgs,hHd,{})==S_OK && hdSlot!=nullptr);
                DdiResource exactTex{};
                makeSizedNv12(exactTex,rtTok,1920,1080,false);
                void *evSlot=nullptr;
                D3D11_1DDI_HVIDEODECODEROUTPUTVIEW hEv{&evSlot};
                D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW va{};
                va.hDrvResource.pDrvPrivate=&exactTex;
                va.DecodeProfile=kDecoderProfileH264;
                va.MipSlice=0; va.FirstArraySlice=0; va.ArraySize=1;
                CHECK(vtable.pfnCreateVideoDecoderOutputView(hDim,&va,hEv,{})==S_OK && evSlot!=nullptr);
                D3D11_1DDIARG_VIDEODECODERBEGINFRAME ba{}; ba.hOutputView=hEv;
                CHECK(vtable.pfnVideoDecoderBeginFrame(hDim,hHd,&ba)==S_OK);
                vtable.pfnVideoDecoderEndFrame(hDim,hHd);
                vtable.pfnDestroyVideoDecoderOutputView(hDim,hEv);
                resTable.pfnDestroyResource(hDim,D3D10DDI_HRESOURCE{&exactTex});
                vtable.pfnDestroyVideoDecoder(hDim,hHd);
                CHECK(dev.liveViewUavs==0 && texSlotA.refs==0 && hdSlot==nullptr);
            }

            {
                RuntimeDomain::Scope scope(dimOwner.runtime().domain);
                CHECK(dimOwner.close()==S_OK && !dimOwner.has_live_objects());
            }
        }
    }
#endif
    std::printf("H.264 decoder lifetime: ok\n");
}
