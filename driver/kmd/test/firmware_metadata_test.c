/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual PSP metadata/cache and UMDRIVERPRIVATE branch with kernel lifetime mocks.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bc250_psp.h"
#include "../umd_caps.h"
#include "../umd_caps_dispatch.h"
#include "../../contract/bc250_umd_firmware.h"
// M15.14 increment 2: the branch now writes a second optional trailer, so the extracted case block needs
// its contract as well. BOOLEAN is the driver's; here it is the one field of the wddm stub below.
#include "../../contract/bc250_scanout_caps.h"
// BD-247: the trailer closes DirectFlip while the path is rotated.
#include "../display_rotation.h"
// BD-407: dcn.c's DcnPlaneFormatsOpen, extracted below, reads the plane format rule of this header.
#include "../plane_format.h"
#include "../dcn_caps.h"
typedef long NTSTATUS;
typedef unsigned long ULONG;
typedef long LONG;
typedef unsigned char* PUCHAR;
typedef unsigned char BOOLEAN;
typedef unsigned D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef long long LONG64;
#define FALSE 0
#define TRUE 1
static long InterlockedCompareExchange(volatile long* p,long v,long c){long old=*p;if(old==c)*p=v;return old;}
static long InterlockedExchange(volatile long* p,long v){long old=*p;*p=v;return old;}
#include "../otg_vsync.h"
// The trailer publishes the committed mode of the one active source, so the branch reads the real per-source
// scan-out records. The test takes the driver's own definition, as the flip and synthetic adapter tests do.
#include "../source_scanout.h"
// BD-223 step R3: the record parser's version answer rides along with every DirectFlip flag, in both flavours.
#define FLIP_SHOWN (BC250_SCANOUT_CAPS_DIRECT_FLIP|BC250_SCANOUT_CAPS_DISPLAYABLE)
#define FLIP_SINGLE_1 (FLIP_SHOWN|(1u<<BC250_SCANOUT_CAPS_SOURCE_COUNT_SHIFT))
#define STATUS_SUCCESS 0L
#define STATUS_DEVICE_NOT_READY (-1L)
#define STATUS_INVALID_DEVICE_STATE (-2L)
#define STATUS_INVALID_IMAGE_FORMAT (-3L)
#define STATUS_INVALID_PARAMETER (-4L)
#define STATUS_BUFFER_TOO_SMALL (-5L)
#define STATUS_NOT_SUPPORTED (-6L)
#define STATUS_DEVICE_DATA_ERROR (-7L)
#define STATUS_INSUFFICIENT_RESOURCES (-8L)
#define POOL_FLAG_PAGED 1u
#define BC250_TAG 'dK52'
static unsigned poolAllocs, poolFrees;
static int failPoolAlloc;
static void* ExAllocatePool2(unsigned long flags, size_t bytes, unsigned long tag)
{(void)flags;(void)tag;if(failPoolAlloc)return NULL;poolAllocs++;return calloc(1,bytes);}
static void ExFreePoolWithTag(void* p, unsigned long tag)
{(void)tag;if(p){poolFrees++;free(p);}}
typedef struct { unsigned GcVersion; } BC250_DEVICE_PROFILE;
#define NT_SUCCESS(s) ((s)>=0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define BC250_WDDM_REPORTED_LEVEL 0x2900
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory(p,s,n) memcpy(p,s,n)
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define PASSIVE_LEVEL 0
#define DXGKQAITYPE_UMDRIVERPRIVATE 1
static unsigned checks,failures,locks,smuReads;
static int currentIrql,smuReady=1;
static ULONG testSmuVersion=0x00580600u;
#define CHECK(x) do {checks++;if(!(x)){failures++;printf("FAIL line %u: %s\n",__LINE__,#x);}} while(0)
static int KeGetCurrentIrql(void){return currentIrql;}
static void ExAcquireFastMutex(int* lock){CHECK(!*lock);*lock=1;locks++;}
static void ExReleaseFastMutex(int* lock){CHECK(*lock==1);*lock=0;}
typedef struct {int Loaded,PowerSuspended;unsigned CommandCount;struct bc250_umd_firmware Firmware;struct {NTSTATUS Fault;} Sequence;} BC250_PSP;
typedef struct {PUCHAR Data[BC250_FILE_COUNT];ULONG Size[BC250_FILE_COUNT];} BC250_PSP_FILES;
typedef struct {void* Psp;int GartLock,GpuStopUnconfirmed,Smu;
    struct {struct {unsigned int LowPart; int HighPart;} AdapterLuid;} StartInfo;
    // M15.14 increment 2: the POST mode the scan-out caps trailer publishes. The real member is
    // DXGK_DISPLAY_INFORMATION, of which this branch reads the two geometry fields.
    struct {ULONG Width,Height;} Post;
    // Display modes: the committed source size, 0 for none (the real one is BC250_MODESET.SourceWidth/Height).
    ULONG SourceWidth,SourceHeight;
    // M15.14 (0.7.216.20): whether this start captured the firmware's plane format (dcn.c), which the
    // trailer publishes as BC250_SCANOUT_CAPS_PLANE_FORMATS.
    BOOLEAN DcnPlaneFormats;
    // BD-197: a runtime mode of the connector is on screen, and its surface is valid (the real ones are volatile
    // LONGs of bc250kmd.h).
    volatile long RuntimeDisplayChanged,RuntimePostValid;
    struct {BOOLEAN InheritedFixed;} Modeset;
    ULONG Rotation;     // BD-247: the committed path rotation value (D3DKMDT_VIDPN_PRESENT_PATH_ROTATION)
    // BD-332: the per-IP row this start looked up (gpu_capabilities.h), which the identity query hands on. The stub
    // only has to give the address; the row's fields are not read here.
    BOOLEAN GpuCapabilityValid;
    unsigned long GpuCapability;
    volatile long AmdIdentityLogLines;
    ULONG WddmLevel;    // BD-223 Part S: WDDMVersion of the start, passed to WddmMpoFlags
    // BD-223: compositor escape state checked for BC250_SCANOUT_CAPS_DESKTOP_GPU
    volatile long DesktopCompositorReported,DesktopCpuCompositor;
    // The three fields the 10-bit source mode of the trailer reads. PciId is PCI configuration dword 0, read one time
    // in a start (pnp.c). 0 is no device, so it matches no display IP row. The two committed values are the
    // wire bit depth (8 or 10; 0 is the 8 bpc default) and the source format of the path that is on screen.
    ULONG PciId;
    const BC250_DCN_CAPS* DcnCaps;
    const BC250_DEVICE_PROFILE* Profile;
    struct bc250_phoenix_caps_input* PhoenixCaps;
    volatile long CommittedWireBpc;
    ULONG CommittedSourceFormat;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    volatile long OtgActiveMask;
} BC250_DEVICE;
static int testDesktopKillSwitch;
static int GuardDesktopKillSwitch(void){return testDesktopKillSwitch;}
/* BD-197 step 2: dcn.c's own DcnPlaneFormatsOpen, extracted as DcnPlaneFormatsOpenActual by the generator;
   dcn_flip_test.c holds the same function to the flip path. This wrapper counts the branch's questions. */
/* ntintsafe.h's plain read without a fence, which the trailer uses for the committed source format. */
static ULONG ReadULongNoFence(const ULONG* p){return *p;}
/* The WDK name of the format the trailer compares against. wddm.c holds the two equal with a C_ASSERT against
   the WDK header, which this harness does not have. */
#ifndef D3DDDIFMT_A2B10G10R10
#define D3DDDIFMT_A2B10G10R10 AMDGPU_WDDM_D3DDDI_A2B10G10R10
#endif
static BOOLEAN DcnPlaneFormatsOpenActual(BC250_DEVICE* Device);
static unsigned planeFormatQuestions;
static BOOLEAN DcnPlaneFormatsOpen(BC250_DEVICE* d){planeFormatQuestions++;return DcnPlaneFormatsOpenActual(d);}
/* bc250kmd.h: the committed source size, else the POST size. */
static ULONG DisplaySourceWidth(const BC250_DEVICE* d){return d->SourceWidth?d->SourceWidth:d->Post.Width;}
static ULONG DisplaySourceHeight(const BC250_DEVICE* d){return d->SourceHeight?d->SourceHeight:d->Post.Height;}
typedef struct {void* pOutputData;ULONG OutputDataSize;void* hKmdProcessHandle;} QUERY;
/* query_output.h is the driver's own; these are the WDK names that it needs. */
typedef QUERY DXGKARG_QUERYADAPTERINFO;
typedef void* PVOID;
typedef size_t SIZE_T;
#ifndef _In_
#define _In_
#endif
#include "../query_output.h"
// The 608-byte identity block goes to amd_identity.c (its own gate is amd-identity). Here only the route counts:
// that size reaches the identity answer with the query's process, and no firmware or SMU read runs for it.
static unsigned identityQueries;
static void* identityProcess;
static void* WddmProcessIdentity(void* process){return process;}
static NTSTATUS AmdIdentityQuery(void* process,const void* capability,volatile long* logLines,void* out,ULONG bytes)
{(void)capability;(void)logLines;identityQueries++;identityProcess=process;CHECK(out!=NULL && bytes==BC250_AMD_IDENTITY_BYTES);return STATUS_SUCCESS;}
// The adapter's WDDM table, of which the extracted branch reads one start-latched byte: whether this
// start publishes the DirectFlip handshake. WddmStart computes it from the operator's switch ANDed with
// every start-latched fact the flip path needs; here it is set directly, which is what lets the test
// drive both answers of the branch.
// NodeCount is latched at WddmStart; with three nodes the branch opens node 2 in submittable_node_mask.
#define BC250_WDDM_NODE_COMPUTE 2u
// BD-247: ScanoutCapsLogged holds the trailer flags last logged, plus 1, so a line is written only on a change.
// BD-223 Part S: ScaledPlane holds the start-latched scaled-plane flags passed to WddmMpoFlags.
// Source holds the per-source scan-out records the trailer reads for the committed mode of the one active source.
typedef struct {BOOLEAN DirectFlipHandshake;unsigned NodeCount;volatile long ScanoutCapsLogged;ULONG ScaledPlane;ULONG SourceCount;
                BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES];} BC250_WDDM;
static unsigned trailerLines;
static void GuardLog(const char* format,...){(void)format;trailerLines++;}
static BC250_WDDM wddmStorage;
static BC250_WDDM* wddm=&wddmStorage;
static NTSTATUS SmuReadFirmwareVersion(int* smu,ULONG* version)
{(void)smu;smuReads++;*version=smuReady?testSmuVersion:0;return smuReady?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;}
// cumode.c: the CU fields follow this start's registers. The branch must hand it the whole template,
// after the template and the firmware section are in place.
static unsigned cuPatches,cuActive,vramPatches;
// GC 11.0.x: the serializer writes the CU fields of the live adapter, so only the VRAM totals are patched, after it.
static unsigned phoenixVramPatches;
static unsigned long long phoenixVramBytes;
static void CuModePatchCaps(BC250_DEVICE* d,void* caps,ULONG bytes)
{(void)d;CHECK(bytes==UMD_CAPS_BYTES);CHECK(cuPatches==vramPatches);cuPatches++;if(cuActive)memcpy((PUCHAR)caps+UMD_CAPS_CU_ACTIVE_OFFSET,&cuActive,4);}
static void VramPatchCaps(const BC250_DEVICE* d,void* caps,ULONG bytes)
{
 ULONG observed=0;(void)d;CHECK(bytes==UMD_CAPS_BYTES);
 if(phoenixVramBytes){
  unsigned long long total;
  memcpy(&total,(PUCHAR)caps+UMD_CAPS_VRAM_TOTAL_OFFSET,sizeof(total));
  CHECK(total==phoenixVramBytes);phoenixVramPatches++;
  return;
 }
 CHECK(cuPatches==vramPatches+1);vramPatches++;
 memcpy(&observed,(PUCHAR)caps+UMD_CAPS_CU_ACTIVE_OFFSET,4);
 if(cuActive)CHECK(observed==cuActive);
 CHECK(memcmp((PUCHAR)caps+UMD_CAPS_VRAM_TOTAL_OFFSET,
              umd_caps_blob+UMD_CAPS_VRAM_TOTAL_OFFSET,8)==0);
}
#include "firmware_metadata_actual.inc"
// Linking the real parser also links other shim functions. None may reach hardware.
unsigned int bc250_shim_rreg(struct amdgpu_device* adev,unsigned int index)
{(void)adev;(void)index;CHECK(0);return 0;}
void bc250_shim_wreg(struct amdgpu_device* adev,unsigned int index,unsigned int value)
{(void)adev;(void)index;(void)value;CHECK(0);}
void bc250_shim_udelay(unsigned int usec){(void)usec;CHECK(0);}
void bc250_shim_log(int level,void*dev,const char*format,...)
{(void)level;(void)dev;(void)format;CHECK(0);}
static int ReadFiles(const char* dir,BC250_PSP_FILES* files)
{
    unsigned i;
    for(i=0;i<BC250_FILE_COUNT;i++) {
        char name[1024];FILE* f;long size;
        snprintf(name,sizeof(name),"%s/%s",dir,bc250_fw_file_name((enum bc250_fw_file)i));
        f=fopen(name,"rb");if(!f)return 0;
        if(fseek(f,0,SEEK_END)||(size=ftell(f))<=0||size>1048576||fseek(f,0,SEEK_SET)){fclose(f);return 0;}
        files->Data[i]=malloc((size_t)size);files->Size[i]=(ULONG)size;
        if(!files->Data[i]||fread(files->Data[i],1,(size_t)size,f)!=(size_t)size){fclose(f);return 0;}
        fclose(f);
    }
    return 1;
}
int main(int argc,char**argv)
{
    BC250_PSP_FILES files={0};BC250_PSP psp={0};BC250_DEVICE d={0};
    static const BC250_DEVICE_PROFILE gc1013Profile = { BC250_IP_VERSION(10, 1, 3) };
    static const BC250_DEVICE_PROFILE gc1101Profile = { BC250_IP_VERSION(11, 0, 1) };
    static const BC250_DEVICE_PROFILE gc1200Profile = { BC250_IP_VERSION(12, 0, 0) };
    struct bc250_umd_firmware fw,historical;
    unsigned char out[UMD_CAPS_BYTES],expected[UMD_CAPS_BYTES];
    QUERY q={out,sizeof(out)};unsigned i,before;
    struct gfx_firmware_header_v1_0* me;
    struct gfx_firmware_header_v1_0* mec2;
    if(argc!=2||!ReadFiles(argv[1],&files)){puts("cannot read firmware inputs");return 2;}
    memcpy(&historical,umd_caps_blob+UMD_CAPS_FIRMWARE_OFFSET,sizeof(historical));
    historical.smc_version=0;
    CHECK(ReadFirmwareMetadata(&files,&fw)==STATUS_SUCCESS);
    CHECK(!memcmp(&historical,&fw,sizeof(fw))); // real known firmware, all seven pairs
    me=(struct gfx_firmware_header_v1_0*)files.Data[BC250_FILE_ME];
    mec2=(struct gfx_firmware_header_v1_0*)files.Data[BC250_FILE_MEC2];
    me->header.ucode_version+=17;mec2->ucode_feature_version+=3;
    CHECK(ReadFirmwareMetadata(&files,&fw)==STATUS_SUCCESS);
    CHECK(fw.me_version==historical.me_version+17 && fw.mec2_feature==historical.mec2_feature+3);
    CHECK(fw.mec_feature==historical.mec_feature && !fw.smc_version && !fw.reserved);
    d.Psp=&psp;
    d.Profile=&gc1013Profile;
    CompleteLoad(&psp,-1,10,11,fw);
    CHECK(!psp.Loaded && !psp.Firmware.me_version);
    memset(out,0xA5,sizeof(out));memcpy(expected,out,sizeof(out));
    {
        // Before the firmware is loaded, as a game can ask: the identity answer does not wait for the PSP.
        QUERY identity={out,BC250_AMD_IDENTITY_BYTES,(void*)&identity};
        CHECK(QueryCaps(&d,&identity)==STATUS_SUCCESS && identityQueries==1 && identityProcess==(void*)&identity);
        CHECK(!smuReads && !memcmp(out,expected,sizeof(out)));
    }
    CHECK(QueryCaps(&d,&q)==STATUS_DEVICE_NOT_READY && !memcmp(out,expected,sizeof(out)) && !smuReads);
    CompleteLoad(&psp,0,11,11,fw);
    CHECK(psp.Loaded && !memcmp(&psp.Firmware,&fw,sizeof(fw)));
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS);
    memcpy(expected,umd_caps_blob,sizeof(expected));fw.smc_version=testSmuVersion;
    memcpy(expected+UMD_CAPS_FIRMWARE_OFFSET,&fw,sizeof(fw));
    UmdCapsSetFlags(expected,sizeof(expected),UMD_CAPS_F_MULTI_IB_SUBMIT);
    CHECK(!memcmp(out,expected,sizeof(out)) && smuReads==1);
    testSmuVersion=0x00580701u;
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS);
    fw.smc_version=testSmuVersion;memcpy(expected+UMD_CAPS_FIRMWARE_OFFSET,&fw,sizeof(fw));
    CHECK(!memcmp(out,expected,sizeof(out)) && smuReads==2);
    before=cuPatches;cuActive=40;
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS && cuPatches==before+1 && vramPatches==cuPatches);
    CHECK(!memcmp(out+UMD_CAPS_CU_ACTIVE_OFFSET,&cuActive,4));
    CHECK(!memcmp(out+UMD_CAPS_FIRMWARE_OFFSET,expected+UMD_CAPS_FIRMWARE_OFFSET,sizeof(fw)));
    cuActive=0;CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS && !memcmp(out,expected,sizeof(out)));
    // Node 2 (compute-node.md section 8): with three nodes the mask gets bit 2 and no other byte changes. With two
    // nodes the answer is the template, as above.
    wddm->NodeCount=3;
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS);
    CHECK(out[UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET]==(unsigned char)(expected[UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET]|4u));
    for(i=0;i<sizeof(out);i++) if(i!=UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET) CHECK(out[i]==expected[i]);
    wddm->NodeCount=2;
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS && !memcmp(out,expected,sizeof(out)));
    // The actual QueryAdapterInfo branch preserves the old prefix, writes no
    // partial identity, and does not overwrite caller-owned bytes after it.
    {
        unsigned char extended[BC250_ADAPTER_CAPS_BYTES+8];
        struct bc250_adapter_identity identity;
        QUERY extendedQuery={extended,BC250_ADAPTER_CAPS_BYTES};
        d.StartInfo.AdapterLuid.LowPart=0x12345678u;
        d.StartInfo.AdapterLuid.HighPart=-123;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        CHECK(!memcmp(extended,expected,UMD_CAPS_BYTES));
        memcpy(&identity,extended+BC250_ADAPTER_IDENTITY_OFFSET,sizeof(identity));
        CHECK(identity.magic==BC250_ADAPTER_IDENTITY_MAGIC && identity.version==1 &&
              identity.size==sizeof(identity) && identity.reserved==0);
        CHECK(identity.luid_low==0x12345678u && identity.luid_high==(unsigned int)-123);
        for(i=BC250_ADAPTER_CAPS_BYTES;i<sizeof(extended);i++) CHECK(extended[i]==0xA5);
        for(unsigned int length=UMD_CAPS_BYTES;length<BC250_ADAPTER_CAPS_BYTES;length++) {
            memset(extended,0xA5,sizeof(extended));extendedQuery.OutputDataSize=length;
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            CHECK(!memcmp(extended,expected,UMD_CAPS_BYTES));
            for(i=UMD_CAPS_BYTES;i<sizeof(extended);i++) CHECK(extended[i]==0xA5);
        }
        // Exact-size request and a new StartDevice identity must not return
        // a cached identity from the preceding adapter session.
        extendedQuery.OutputDataSize=BC250_ADAPTER_CAPS_BYTES;
        d.StartInfo.AdapterLuid.LowPart=99;d.StartInfo.AdapterLuid.HighPart=12;
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&identity,extended+BC250_ADAPTER_IDENTITY_OFFSET,sizeof(identity));
        CHECK(identity.magic==BC250_ADAPTER_IDENTITY_MAGIC && identity.luid_low==99 && identity.luid_high==12);
        smuReady=0;memset(extended,0xA5,sizeof(extended));
        extendedQuery.OutputDataSize=sizeof(extended);
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_DEVICE_NOT_READY);
        for(i=0;i<sizeof(extended);i++) CHECK(extended[i]==0xA5);
        smuReady=1;
    }
    // M15.14 increment 2: the scan-out caps trailer, in the order its three rules can go wrong. This is
    // the only host coverage of the branch, and the first two of these were real defects: the trailer was
    // written with flags 0 while the switch was off, and it needed 1520 bytes while both shells queried
    // 1496, so nothing could ever read it.
    {
        unsigned char extended[BC250_SCANOUT_CAPS_TOTAL+8];
        struct bc250_scanout_caps scanout;
        struct bc250_adapter_identity identity;
        QUERY extendedQuery={extended,BC250_SCANOUT_CAPS_TOTAL};
        unsigned int length,j;
        d.Post.Width=1920;d.Post.Height=1200;
        // (1) With the switch off nothing is written here at all, at any buffer size: a start with the
        // handshake closed is byte for byte the revision before it, and a reader that keys on the magic
        // and forgets the flag has nothing to act on.
        wddm->DirectFlipHandshake=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        CHECK(!memcmp(extended,expected,UMD_CAPS_BYTES));
        for(j=BC250_ADAPTER_CAPS_BYTES;j<sizeof(extended);j++) CHECK(extended[j]==0xA5);
        // (2) With it on, and a buffer that holds the whole trailer: every header field, the flag, the
        // POST geometry, the identity trailer before it untouched, the caller's bytes after it untouched.
        wddm->DirectFlipHandshake=1;
        wddm->SourceCount=1u;
        Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0x250001u,0u);
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.magic==BC250_SCANOUT_CAPS_MAGIC && scanout.version==BC250_SCANOUT_CAPS_VERSION &&
              scanout.size==sizeof(scanout) && scanout.flags==FLIP_SINGLE_1);
        CHECK(scanout.post_width==1920 && scanout.post_height==1200);
        // BD-247: a rotated path clears the DirectFlip flag, so the shells compose; the identity and the values
        // that pin no rotation keep it.
        // The guard log gets one line when the answer changes and none for a repeated answer.
        trailerLines=0;
        for(j=2;j<=4;j++){
            d.Rotation=(ULONG)j;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.magic==BC250_SCANOUT_CAPS_MAGIC && !(scanout.flags&BC250_SCANOUT_CAPS_DIRECT_FLIP) &&
                  !(scanout.flags&BC250_SCANOUT_CAPS_DISPLAYABLE));
        }
        CHECK(trailerLines==1);
        d.Rotation=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1);
        CHECK(trailerLines==2);
        d.Rotation=0;
        // BD-223 Part S: release default gates MPO on WDDM 2.1+ (CHECK) and STRETCH_CAPS on WDDM 2.2+,
        // never enabling MPO at WDDM 2.0 where release has no MPO DDIs. MPO rides with DIRECT_FLIP, clears on
        // BD-247 rotation, is absent when ScaledPlane == 0, and release never emits MPO_PLANE1.
        CHECK(WddmScaledPlaneReleaseDefault(0x2000u)==0u);
        CHECK(WddmScaledPlaneReleaseDefault(0x2100u)==BC250_WDDM_SCALED_PLANE_CHECK);
        CHECK(WddmScaledPlaneReleaseDefault(0x2200u)==BC250_WDDM_SCALED_PLANE_RELEASE);
        CHECK(WddmScaledPlaneReleaseDefault(0x2900u)==BC250_WDDM_SCALED_PLANE_RELEASE);
        d.WddmLevel=0x2000u;wddm->ScaledPlane=WddmScaledPlaneReleaseDefault(d.WddmLevel);
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1 && !(scanout.flags&BC250_SCANOUT_CAPS_MPO) &&
              !bc250_scanout_displayable_open(&scanout));
        d.WddmLevel=0x2100u;wddm->ScaledPlane=WddmScaledPlaneReleaseDefault(d.WddmLevel);
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_MPO) && bc250_scanout_displayable_open(&scanout)==1);
        d.WddmLevel=0x2900u;wddm->ScaledPlane=WddmScaledPlaneReleaseDefault(d.WddmLevel);
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_MPO));
        CHECK(bc250_scanout_displayable_open(&scanout)==1);
        CHECK(bc250_scanout_mpo_planes(scanout.flags)==1u);
        // Hostile bits (TWO_PLANES at level 2.0) never emit MPO_PLANE1 in release.
        wddm->ScaledPlane=0xFul;d.WddmLevel=0x2000u;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_MPO) &&
              !(scanout.flags&BC250_SCANOUT_CAPS_MPO_PLANE1) &&
              bc250_scanout_mpo_planes(scanout.flags)==1u);
        // BD-247 rotation clears DIRECT_FLIP, DISPLAYABLE and MPO together.
        for(j=2;j<=4;j++){
            d.Rotation=(ULONG)j;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.magic==BC250_SCANOUT_CAPS_MAGIC && !(scanout.flags&BC250_SCANOUT_CAPS_DIRECT_FLIP) &&
                  !(scanout.flags&BC250_SCANOUT_CAPS_DISPLAYABLE) && !(scanout.flags&BC250_SCANOUT_CAPS_MPO) &&
                  !bc250_scanout_displayable_open(&scanout));
        }
        d.Rotation=0;wddm->ScaledPlane=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1 && !(scanout.flags&BC250_SCANOUT_CAPS_MPO) &&
              !bc250_scanout_displayable_open(&scanout));
        // Display modes: with a smaller source mode committed, the trailer carries that mode, the geometry
        // the kernel's admission uses now. Back at the native mode it carries the POST geometry again.
        d.SourceWidth=1920;d.SourceHeight=1080;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.post_width==1920 && scanout.post_height==1080);
        d.SourceWidth=0;d.SourceHeight=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.post_width==1920 && scanout.post_height==1200);
        // (2b) M15.14: the plane formats flag rides along only when the start captured the firmware's
        // plane format, and never without the DirectFlip flag (the branch writes nothing with that off).
        d.DcnPlaneFormats=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS));
        {
            /* (2b1) The 10-bit source mode of the trailer. Four conditions hold it, and each one alone closes it:
               the HDR10 state of the display IP row, the plane formats flag, a committed wire of 10 bpc, and a
               committed source format of A2B10G10R10. The row comes from the device identity and the decision is
               the production one, so a build that admits no HDR10 publishes the flag for no state at all. */
            const unsigned int tenBit=BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
            const unsigned int planes=FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS;
            const int capable=Bc250DcnCapsHdr10(Bc250DcnCapsForPciId(0x13FE1002ul));
            const unsigned int full=capable?(planes|tenBit):planes;
            /* The queries of this block are not the ones the branch below counts. */
            const unsigned questionsBefore=planeFormatQuestions;
            d.PciId=0x13FE1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);d.CommittedWireBpc=10;d.CommittedSourceFormat=AMDGPU_WDDM_D3DDDI_A2B10G10R10;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==full);
            /* An identity that matches no row has no HDR10 and therefore no 10-bit source mode. */
            d.PciId=0;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==planes);
            /* An 8 bpc wire, whatever the source format says. */
            d.PciId=0x13FE1002ul;d.DcnCaps=Bc250DcnCapsForPciId(d.PciId);d.CommittedWireBpc=8;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==planes);
            /* An 8-bit source format on a 10 bpc wire. */
            d.CommittedWireBpc=10;d.CommittedSourceFormat=AMDGPU_WDDM_D3DDDI_A8B8G8R8;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==planes);
            /* And a start that did not capture the plane format: no plane formats, so no 10-bit source mode. */
            d.CommittedSourceFormat=AMDGPU_WDDM_D3DDDI_A2B10G10R10;d.DcnPlaneFormats=0;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==FLIP_SINGLE_1);
            d.DcnPlaneFormats=1;d.CommittedWireBpc=0;d.CommittedSourceFormat=0;d.PciId=0;d.DcnCaps=NULL;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==planes);
            planeFormatQuestions=questionsBefore;
        }
        // BD-197: the branch asks DcnPlaneFormatsOpen, the flip path's own rule (dcn.c's, extracted), once per
        // query. Whether the connector is enabled is not a question here: one that still shows its inherited mode
        // takes the extended formats (0.7.216.62 to 0.7.216.103 withheld them for every enabled connector, so DWM
        // composed every RGBA8 chain on DP). Step 2: a runtime mode of the connector with a valid surface is the
        // commit's own pipe and takes them too, over a fixed inherited pipe as well; a runtime mode without a valid
        // surface (a commit in progress, a detach) flips nothing and withholds them.
        planeFormatQuestions=0;
        d.RuntimeDisplayChanged=1;d.RuntimePostValid=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
              planeFormatQuestions==1);
        d.Modeset.InheritedFixed=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
              planeFormatQuestions==2);
        d.RuntimePostValid=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1 && planeFormatQuestions==3);
        d.Modeset.InheritedFixed=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1);
        d.RuntimeDisplayChanged=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
              planeFormatQuestions==5);
        // The fixed inherited pipe alone (a scaled source mode on the inherited timing) is ARGB8888 only.
        d.Modeset.InheritedFixed=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1);
        d.Modeset.InheritedFixed=0;
        wddm->DirectFlipHandshake=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        for(j=BC250_ADAPTER_CAPS_BYTES;j<sizeof(extended);j++) CHECK(extended[j]==0xA5);
        wddm->DirectFlipHandshake=1;
        wddm->SourceCount=1u;d.DcnPlaneFormats=0;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==FLIP_SINGLE_1);
        // Both together: a committed mode and the captured format.
        d.SourceWidth=1920;d.SourceHeight=1080;d.DcnPlaneFormats=1;
        memset(extended,0xA5,sizeof(extended));
        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
        CHECK(scanout.flags==(FLIP_SINGLE_1|BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
              scanout.post_width==1920 && scanout.post_height==1080);
        d.SourceWidth=0;d.SourceHeight=0;d.DcnPlaneFormats=0;
        // (2c) BD-223: BC250_SCANOUT_CAPS_DESKTOP_GPU is set iff DesktopCompositorReported != 0 &&
        // DesktopCpuCompositor == 0 && !GuardDesktopKillSwitch(). Check all 8 combinations.
        {
            unsigned reported,cpu,kill;
            for(reported=0;reported<2;reported++)
                for(cpu=0;cpu<2;cpu++)
                    for(kill=0;kill<2;kill++) {
                        const unsigned int expect=(reported && !cpu && !kill) ? BC250_SCANOUT_CAPS_DESKTOP_GPU : 0u;
                        d.DesktopCompositorReported=(long)reported;
                        d.DesktopCpuCompositor=(long)cpu;
                        testDesktopKillSwitch=(int)kill;
                        memset(extended,0xA5,sizeof(extended));
                        CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
                        memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
                        CHECK(scanout.flags==(FLIP_SINGLE_1|expect));
                        CHECK(bc250_scanout_caps_desktop_gpu(&scanout)==(expect!=0u));
                    }
            d.DesktopCompositorReported=0;d.DesktopCpuCompositor=0;testDesktopKillSwitch=0;
        }
        // (2d) P019.6 Pre (6c): live active_sources topology in 24-byte v1 trailer:
        // - MULTI_SOURCE is set iff active_sources != 1 (0 active or >= 2 distinct active sources).
        // - 1-source clone on 2 OTGs counts as active_sources == 1.
        // - SourceCount = 4 with active_sources = 1 publishes single_active_source (0 or 1) and source_count = 4.
        // - Legacy v1 trailer with bits 9..16 == 0 decodes to source_count = 1u, single_active_source = 0u.
        {
            struct bc250_scanout_caps legacy={BC250_SCANOUT_CAPS_MAGIC,BC250_SCANOUT_CAPS_VERSION,sizeof(legacy),FLIP_SHOWN,1920,1200};
            CHECK(bc250_scanout_single_source(&legacy)==1 &&
                  bc250_scanout_source_count(&legacy)==1u &&
                  bc250_scanout_single_active_source(&legacy)==0u);

            // Render-only (SourceCount == 0): DIRECT_FLIP clear, MULTI_SOURCE set, single_source == 0.
            wddm->SourceCount=0u;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.flags==BC250_SCANOUT_CAPS_MULTI_SOURCE && bc250_scanout_single_source(&scanout)==0);

            // SourceCount = 4, active_sources = 1 on source 0.
            wddm->SourceCount=4u;
            Bc250OtgUnbind(d.Otg,&d.OtgActiveMask,1u);
            Bc250OtgBind(d.Otg,&d.OtgActiveMask,0u,0x250001u,0u);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_source(&scanout)==1 &&
                  (scanout.flags&BC250_SCANOUT_CAPS_MULTI_SOURCE)==0u &&
                  bc250_scanout_source_count(&scanout)==4u &&
                  bc250_scanout_single_active_source(&scanout)==0u);

            // 1-source clone on 2 OTGs (OTG 0 + OTG 1 both on source 0): still active_sources == 1!
            Bc250OtgBind(d.Otg,&d.OtgActiveMask,1u,0x250002u,0u);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_source(&scanout)==1 &&
                  (scanout.flags&BC250_SCANOUT_CAPS_MULTI_SOURCE)==0u &&
                  bc250_scanout_source_count(&scanout)==4u &&
                  bc250_scanout_single_active_source(&scanout)==0u);

            // SourceCount = 4, active_sources = 1 on source 1 (panel OTG 0 stopped, external OTG 1 on source 1).
            Bc250OtgSetRunning(d.Otg,0u,FALSE);
            Bc250OtgBind(d.Otg,&d.OtgActiveMask,1u,0x250002u,1u);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_source(&scanout)==1 &&
                  (scanout.flags&BC250_SCANOUT_CAPS_MULTI_SOURCE)==0u &&
                  bc250_scanout_source_count(&scanout)==4u &&
                  bc250_scanout_single_active_source(&scanout)==1u);

            // The one active source carries its own committed mode, so the trailer publishes that mode and
            // not the adapter fallback. Source 0 keeps a different mode, which the trailer must not read.
            wddm->Source[0].ModeWidth=800u;wddm->Source[0].ModeHeight=600u;
            wddm->Source[1].ModeWidth=2560u;wddm->Source[1].ModeHeight=1440u;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_active_source(&scanout)==1u &&
                  scanout.post_width==2560 && scanout.post_height==1440);

            // A source with no committed mode falls back to the adapter dimensions.
            wddm->Source[1].ModeWidth=0u;wddm->Source[1].ModeHeight=0u;
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(scanout.post_width==DisplaySourceWidth(&d) &&
                  scanout.post_height==DisplaySourceHeight(&d));
            wddm->Source[0].ModeWidth=0u;wddm->Source[0].ModeHeight=0u;

            // SourceCount = 4, active_sources = 0 (all OTGs stopped) -> MULTI_SOURCE set.
            Bc250OtgSetRunning(d.Otg,1u,FALSE);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_source(&scanout)==0 &&
                  (scanout.flags&BC250_SCANOUT_CAPS_MULTI_SOURCE)!=0u &&
                  bc250_scanout_source_count(&scanout)==4u);

            // SourceCount = 4, active_sources = 2 (OTG 0 on source 0 + OTG 1 on source 1) -> MULTI_SOURCE set.
            Bc250OtgSetRunning(d.Otg,0u,TRUE);
            Bc250OtgSetRunning(d.Otg,1u,TRUE);
            memset(extended,0xA5,sizeof(extended));
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            memcpy(&scanout,extended+BC250_SCANOUT_CAPS_OFFSET,sizeof(scanout));
            CHECK(bc250_scanout_single_source(&scanout)==0 &&
                  (scanout.flags&BC250_SCANOUT_CAPS_MULTI_SOURCE)!=0u &&
                  bc250_scanout_source_count(&scanout)==4u);

            // Restore 1-source state for trailing assertions.
            Bc250OtgUnbind(d.Otg,&d.OtgActiveMask,1u);
            wddm->SourceCount=1u;
        }
        memcpy(&identity,extended+BC250_ADAPTER_IDENTITY_OFFSET,sizeof(identity));
        CHECK(identity.magic==BC250_ADAPTER_IDENTITY_MAGIC && identity.size==sizeof(identity));
        CHECK(!memcmp(extended,expected,UMD_CAPS_BYTES));
        for(j=BC250_SCANOUT_CAPS_TOTAL;j<sizeof(extended);j++) CHECK(extended[j]==0xA5);
        // (3) Never a partial trailer. One byte short of the whole of it writes none of it, so the
        // 1496-byte query both shells make today sees nothing - which is exactly how the trailer came to
        // be unreachable. Asserted for every length from the identity trailer's end up to the scan-out
        // trailer's, with the switch still on.
        for(length=BC250_ADAPTER_CAPS_BYTES;length<BC250_SCANOUT_CAPS_TOTAL;length++) {
            memset(extended,0xA5,sizeof(extended));
            extendedQuery.OutputDataSize=length;
            CHECK(QueryCaps(&d,&extendedQuery)==STATUS_SUCCESS);
            CHECK(!memcmp(extended,expected,UMD_CAPS_BYTES));
            for(j=BC250_ADAPTER_CAPS_BYTES;j<sizeof(extended);j++) CHECK(extended[j]==0xA5);
        }
        // A geometry of zero never reaches a reader: WddmStart refuses to publish the flag without a POST
        // mode, so the branch is asked only with one. Kept here as the state the rest of the test wants.
        extendedQuery.OutputDataSize=BC250_SCANOUT_CAPS_TOTAL;
        wddm->DirectFlipHandshake=0;
        d.Post.Width=0;d.Post.Height=0;
    }
    // A failed/absent owner never substitutes the historic firmware value.
    smuReady=0;memset(out,0xA5,sizeof(out));memcpy(expected,out,sizeof(out));
    CHECK(QueryCaps(&d,&q)==STATUS_DEVICE_NOT_READY && !memcmp(out,expected,sizeof(out)));
    smuReady=1;psp.Loaded=0;psp.PowerSuspended=1;
    CHECK(QueryCaps(&d,&q)==STATUS_SUCCESS); // retained image identity survives hardware suspension
    psp.PowerSuspended=0;memset(out,0xA5,sizeof(out));memcpy(expected,out,sizeof(out));
    before=smuReads;psp.Loaded=0;
    CHECK(QueryCaps(&d,&q)==STATUS_DEVICE_NOT_READY && smuReads==before);
    psp.Loaded=1;d.GpuStopUnconfirmed=1;
    CHECK(QueryCaps(&d,&q)==STATUS_DEVICE_NOT_READY && smuReads==before);
    d.GpuStopUnconfirmed=0;d.Psp=NULL;
    CHECK(QueryCaps(&d,&q)==STATUS_DEVICE_NOT_READY && smuReads==before);
    CHECK(!memcmp(out,expected,sizeof(out)));
    d.Psp=&psp;currentIrql=1;before=locks;
    CHECK(QueryCaps(&d,&q)==STATUS_INVALID_DEVICE_STATE && locks==before);
    currentIrql=0;q.OutputDataSize=sizeof(out)-1;
    CHECK(QueryCaps(&d,&q)==STATUS_BUFFER_TOO_SMALL && locks==before);
    q.OutputDataSize=sizeof(out);q.pOutputData=NULL;
    CHECK(QueryCaps(&d,&q)==STATUS_INVALID_PARAMETER && locks==before);
    // Foreign private protocols must receive no BC25 bytes or backend work.
    // In AGS, offset 8 of a successful response is an adapter count, not our size.
    {
        static const unsigned int foreign[]={1521,1528,3008,0x4360,0x5c0*0x3a00+0x960,0xffffffffu};
        unsigned int k;
        q.pOutputData=out;
        for(k=0;k<sizeof(foreign)/sizeof(foreign[0]);k++) {
            memset(out,0xA5,sizeof(out));memcpy(expected,out,sizeof(out));
            q.OutputDataSize=foreign[k];before=smuReads;
            CHECK(QueryCaps(&d,&q)==STATUS_INVALID_PARAMETER);
            CHECK(smuReads==before && !memcmp(out,expected,sizeof(out)));
        }
    }
    CHECK(identityQueries==1); // no caps size and no refused size reached the identity answer
    // Multi-GPU UMDRIVERPRIVATE capability dispatch (ADR 0022):
    // 1. Phoenix (GC 11.0.1) without populated caps fails closed (STATUS_DEVICE_NOT_READY), zero SMU reads, untouched output.
    {
        unsigned char ext[BC250_ADAPTER_CAPS_BYTES];
        struct bc250_umd_private phxOut;
        struct bc250_adapter_identity phxId;
        QUERY extQ = { ext, sizeof(ext), NULL };
        struct bc250_phoenix_caps_input phx = {0};

        d.Profile = &gc1101Profile;
        d.PhoenixCaps = NULL;
        d.StartInfo.AdapterLuid.LowPart = 0x55AA15BFu;
        d.StartInfo.AdapterLuid.HighPart = 7;
        memset(out, 0xA5, sizeof(out)); memcpy(expected, out, sizeof(out));
        before = smuReads;
        q.pOutputData = out; q.OutputDataSize = sizeof(out);
        CHECK(QueryCaps(&d, &q) == STATUS_DEVICE_NOT_READY);
        CHECK(smuReads == before && !memcmp(out, expected, sizeof(out)));

        // 2. Phoenix (GC 11.0.1) with valid live caps builds a v3 1472-byte Phoenix blob + LUID trailer, zero SMU reads.
        phx.pci_device_id = 0x15BFu;
        phx.pci_rev = 0xC1u;
        phx.chip_rev = 0u;
        phx.external_rev = 0x01u;
        phx.gfx_ip_ver_32 = BC250_IP_VERSION(11, 0, 1);
        phx.sdma_ip_ver_32 = BC250_IP_VERSION(6, 0, 1);
        phx.num_se = 1u;
        phx.num_sa_per_se = 2u;
        phx.num_cu_per_sa = 6u;
        phx.cu_bitmap[0][0] = 0x3Fu;
        phx.cu_bitmap[0][1] = 0x3Fu;
        phx.num_rb_pipes = 4u;
        phx.enabled_rb_pipes_mask = 0xFu;
        phx.num_tcc_blocks = 4u;
        phx.tcc_disabled_mask = 0u;
        phx.gb_addr_config = 0x00000044u;
        phx.gl2c_cache_size_kb = 2048u;
        phx.vram_bytes = 4ull << 30;
        phx.gtt_bytes = 8ull << 30;
        phx.gpu_counter_freq_khz = 100000u;
        phx.min_engine_clock_khz = 800000u;
        phx.max_engine_clock_khz = 2700000u;
        phx.min_memory_clock_khz = 400000u;
        phx.max_memory_clock_khz = 3750000u;
        phx.fw.me_version = 1u;
        phx.fw.pfp_version = 2u;
        phx.fw.mec_version = 3u;
        phx.submittable_node_mask = 0x1u;
        d.PhoenixCaps = &phx;
        phoenixVramBytes = phx.vram_bytes;
        wddm->NodeCount = 2;
        memset(ext, 0xA5, sizeof(ext));
        before = smuReads;
        CHECK(QueryCaps(&d, &extQ) == STATUS_SUCCESS && phoenixVramPatches == 1u);
        CHECK(smuReads == before);
        memcpy(&phxOut, ext, sizeof(phxOut));
        memcpy(&phxId, ext + BC250_ADAPTER_IDENTITY_OFFSET, sizeof(phxId));
        CHECK(phxOut.magic == BC250_UMD_PRIVATE_MAGIC && phxOut.version == BC250_UMD_PRIVATE_VERSION);
        CHECK(phxOut.size == UMD_CAPS_BYTES && phxOut.device.family == BC250_PHX_FAMILY_ID);
        CHECK(phxOut.device.device_id == 0x15BFu && phxOut.device.cu_active_number == 12u);
        CHECK(phxOut.hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version == 0x000B0001u);
        CHECK((phxOut.flags & BC250_UMD_F_MULTI_IB_SUBMIT) != 0u);
        CHECK(phxOut.submittable_node_mask == 0x1u);
        CHECK(phxId.magic == BC250_ADAPTER_IDENTITY_MAGIC && phxId.luid_low == 0x55AA15BFu && phxId.luid_high == 7);

        // NodeCount == 3 opens compute node bit 2 on Phoenix too.
        wddm->NodeCount = 3;
        CHECK(QueryCaps(&d, &q) == STATUS_SUCCESS);
        memcpy(&phxOut, out, sizeof(phxOut));
        CHECK(phxOut.submittable_node_mask == 0x5u && phxOut.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 1u);

        // NodeCount == 2 refuses a Phoenix input that tries to advertise compute node bit 2, leaving out untouched.
        wddm->NodeCount = 2;
        phx.submittable_node_mask = 0x5u;
        memset(out, 0xA5, sizeof(out)); memcpy(expected, out, sizeof(out));
        CHECK(QueryCaps(&d, &q) == STATUS_DEVICE_DATA_ERROR && !memcmp(out, expected, sizeof(out)));

        // Invalid Phoenix caps fields fail closed without overwriting caller output.
        phx.submittable_node_mask = 0x1u;
        phx.gb_addr_config = 0u;
        memset(out, 0xA5, sizeof(out)); memcpy(expected, out, sizeof(out));
        CHECK(QueryCaps(&d, &q) == STATUS_DEVICE_DATA_ERROR && !memcmp(out, expected, sizeof(out)));

        // OOM during Phoenix scratch allocation fails closed with STATUS_INSUFFICIENT_RESOURCES and untouched output.
        phx.gb_addr_config = 0x00000044u;
        failPoolAlloc = 1;
        memset(out, 0xA5, sizeof(out)); memcpy(expected, out, sizeof(out));
        CHECK(QueryCaps(&d, &q) == STATUS_INSUFFICIENT_RESOURCES && !memcmp(out, expected, sizeof(out)));
        failPoolAlloc = 0;
        phoenixVramBytes = 0;

        // 3. Unknown GC family (12.0.0) and NULL profile fail closed with STATUS_NOT_SUPPORTED, never leaking BC-250 bytes.
        d.Profile = &gc1200Profile;
        memset(out, 0xA5, sizeof(out)); memcpy(expected, out, sizeof(out));
        before = smuReads;
        CHECK(QueryCaps(&d, &q) == STATUS_NOT_SUPPORTED && smuReads == before && !memcmp(out, expected, sizeof(out)));

        d.Profile = NULL;
        CHECK(QueryCaps(&d, &q) == STATUS_NOT_SUPPORTED && smuReads == before && !memcmp(out, expected, sizeof(out)));
        CHECK(poolAllocs > 0u && poolAllocs == poolFrees);
        d.Profile = &gc1013Profile;
    }
    for(i=0;i<BC250_FILE_COUNT;i++)free(files.Data[i]);
    printf("firmware metadata/query: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
