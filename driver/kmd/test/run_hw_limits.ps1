# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of hardware-format limits and family guards (ADR 0022):
#   - BAR5 register range (mmio.c HasRegisterRange + MmioFindRegisterBarEx)
#   - BAR2 doorbell range (gpumem.c FindDoorbellBar)
#   - RLC v2.0..v2.3 multi-part parser + checked PSP staging bytes (driver/shim/bc250_psp.c)
#   - PSP >16 internal command list with 16-slot escape mirror (driver/kmd/psp.c LayOut)
#   - KMD GFX-family submit guards (driver/kmd/umd_submit_guard.h + spliced driver/kmd/wddm.c call sites)
#
#   pwsh -NoProfile -File driver\kmd\test\run_hw_limits.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Out,
    [ValidateSet('none', 'bar2', 'rlc-v24', 'staging-overflow', 'submit-family', 'wddm-guard', 'vram-cap', 'iommu-limit', 'caps-family', 'dma-bits-44', 'remapped-skip-syslimit', 'native-virtual-iommu', 'phys-transfer-iommu', 'iommu-caps-gate', 'map-aperture2-refuse', 'vram-top-reserved', 'vram-tail-covers', 'clock-tsc-spread', 'clock-tsc-bounds', 'calibrate-clock-valid', 'mmio-cyan-start-gate', 'mmio-cyan-accessor', 'vram-cyan-guard', 'dcn201-direct-mmio-guard', 'aperture-addr-mask-44', 'vidmm-aperture-mask', 'gfx-aperture-guard', 'wddm-timeout-snapshot-guard', 'wddm-paging-timeout-guard', 'wddm-submit-progress-guard', 'wddm-adapter-sample-guard', 'gfx-trace-rlc-guard', 'ih-fault-report-guard', 'connector-interrupt-guard', 'opm-query-render-only-guard', 'opm-create-render-only-guard', 'present-displayonly-render-only-guard', 'vidpn-hwcap-render-only-guard')]
    [string]$Mutation = 'none'
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$env:TEMP = $Out; $env:TMP = $Out

function Body([string]$File, [string[]]$Names) {
    $source = (Get-Content -Raw $File).Replace("`r`n", "`n")
    foreach ($name in $Names) {
        $found = [regex]::Matches($source, '(?m)^[A-Za-z][^\r\n;{}]*\b' + $name + '\([^;{}]*\)\s*\{')
        if ($found.Count -ne 1) { throw "$File has $($found.Count) definitions of $name" }
        $end = $found[0].Index + $found[0].Length; $level = 1
        while ($level -gt 0 -and $end -lt $source.Length) {
            if ($source[$end] -eq '{') { $level++ } elseif ($source[$end] -eq '}') { $level-- }
            $end++
        }
        if ($level) { throw "$name does not end" }
        $source.Substring($found[0].Index, $end - $found[0].Index)
    }
}

function SliceBetween([string]$Text, [string]$StartMarker, [string]$EndMarker) {
    $a = $Text.IndexOf($StartMarker)
    if ($a -lt 0) { throw "Start marker not found: $StartMarker" }
    $b = $Text.IndexOf($EndMarker, $a)
    if ($b -lt 0) { throw "End marker not found: $EndMarker" }
    return $Text.Substring($a, $b - $a)
}

function Edit([string]$Text, [string]$Old, [string]$New) {
    if ($Text.Split(@($Old), [StringSplitOptions]::None).Count -ne 2) {
        throw "The mutation '$Mutation' does not find its line one time"
    }
    return $Text.Replace($Old, $New)
}

$mmioBar = (Body "$repo/driver/kmd/mmio.c" 'HasRegisterRange', 'MmioFindRegisterBarEx') -join "`n"
$clockTscProd = ((Body "$repo/driver/kmd/mmio.c" 'MmioReadClockTsc') + (Body "$repo/driver/kmd/wddm.c" 'Bc250WddmCalibrateGpuClock')) -join "`n"
$mmioAccessors = (Body "$repo/driver/kmd/mmio.c" 'InTable', 'MmioRead', 'MmioWrite', 'MmioGartRead', 'MmioGartWrite', 'MmioPspRead', 'MmioPspWrite', 'MmioGfxRead', 'MmioGfxWrite', 'MmioIhRead', 'MmioIhWrite', 'MmioDcnRead', 'DcnWriteAllowed', 'MmioDcnWriteEx') -join "`n"
$dcnDirectAccessors = @(
    (Body "$repo/driver/kmd/modeset.c" 'ModesetRead', 'ModesetWrite')
    (Body "$repo/driver/kmd/connector.c" 'ConnectorRead', 'ConnectorWrite')
    (Body "$repo/driver/kmd/dpaudio.c" 'MmioAzRead', 'MmioAzWrite')
    (Body "$repo/driver/kmd/dcn.c" 'RuntimeRead', 'RuntimeWrite')
) -join "`n"
$mmioStartFn = @(Body "$repo/driver/kmd/mmio.c" 'MmioStart')[0]
$mmioStartGateBlock = SliceBetween $mmioStartFn '        const BOOLEAN cyanMmio = Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)' '    // Independent of the Gart/Psp/Gfx/Ih chain above'
$vramStartFn = @(Body "$repo/driver/kmd/vram.c" 'VramStart')[0]
$vramCyanGuardBlock = SliceBetween $vramStartFn '    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile))' '    status = MmioRead(Device, BC250_REG_GC_GCMC_VM_FB_OFFSET, &offset);'
$cyanMmioProd = @"
$mmioAccessors
$dcnDirectAccessors

static void ProductionMmioStartCyanGates(BC250_DEVICE* Device, ULONG regVal)
{
    #define GuardReadSetting(name, defVal) ((void)(name), (void)(defVal), regVal)
    {
$mmioStartGateBlock
    #undef GuardReadSetting
}

static int ProductionVramStartAllowsCyanProbe(const BC250_DEVICE* Device)
{
$vramCyanGuardBlock
    return 1;
}
"@
$cyanMmioProd = $cyanMmioProd.Replace("        return STATUS_SUCCESS;`n    }", "        return 0;`n    }")
$doorbellBar = (Body "$repo/driver/kmd/gpumem.c" 'FindDoorbellBar') -join "`n"
$pspLayout = (Body "$repo/driver/kmd/psp.c" 'LayOut') -join "`n"
# Adapt LayOut for the 20-image synthetic test fixture without altering its logic.
$pspLayout = $pspLayout.Replace('BC250_PSP_FILES', 'SYNTH_PSP_FILES')
$pspLayout = $pspLayout.Replace('BC250_FW_COUNT', 'SYNTH_FW_COUNT')
$pspLayout = $pspLayout.Replace('BC250_FILE_COUNT', 'SYNTH_FW_COUNT')
$pspLayout = $pspLayout.Replace('bc250_fw_file_of(', 'SynthFileOf(')
$pspLayout = $pspLayout.Replace('bc250_fw_locate(', 'SynthFwLocate(')
$pspLayout = $pspLayout.Replace('bc250_fw_name(', 'SynthFwName(')
$pspLayout = $pspLayout.Replace('bc250_fw_file_name(', 'SynthFileName(')

# Splice the actual GC-family admission guard blocks from driver/kmd/wddm.c.
$createFn = @(Body "$repo/driver/kmd/wddm.c" 'Bc250WddmCreateContext')[0]
$submitFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmSubmitUmdImpl')[0]
$virtFn = @(Body "$repo/driver/kmd/wddm.c" 'Bc250WddmSubmitCommandVirtualImpl')[0]

$createGuardBlock = SliceBetween $createFn '        ULONG gcVersion = (parent->Device->Profile != NULL)' '        umdStatus = UmdBlobParseContext('
$submitGuardBlock = SliceBetween $submitFn '    if (Device == NULL || Device->Profile == NULL || !Bc250UmdSubmitFamilySupported(' '    RtlZeroMemory(&ib, sizeof(ib));'
$stageCGateExpr = SliceBetween $virtFn '        device->Wddm != NULL && device->Profile != NULL &&' ' && KeGetCurrentIrql() <= APC_LEVEL'
$stageCGateExpr = $stageCGateExpr.Replace('device->Wddm != NULL && ', '')

$wddmGuards = @"
static NTSTATUS ProductionCreateContextGuard(const BC250_DEVICE* devIn, ULONG nodeOrdinal)
{
    struct parent_box { const BC250_DEVICE* Device; } parentBox = { devIn };
    struct parent_box* parent = &parentBox;
    struct ctx_box { ULONG NodeOrdinal; } ctxBox = { nodeOrdinal };
    struct ctx_box* pCreateContext = &ctxBox;
    BOOLEAN umd = FALSE;
    (void)umd; (void)pCreateContext;
$createGuardBlock
    return STATUS_SUCCESS;
}

static NTSTATUS ProductionSubmitUmdGuard(const BC250_DEVICE* Device, ULONG fenceId)
{
    struct sub_box { ULONG SubmissionFenceId; } subBox = { fenceId };
    struct sub_box* Submit = &subBox;
    (void)Submit;
$submitGuardBlock
    return STATUS_SUCCESS;
}

static int ProductionStageCFamilyGate(const BC250_DEVICE* device)
{
    return ($stageCGateExpr) ? 1 : 0;
}
"@

$pspShim = (Get-Content -Raw "$repo/driver/shim/bc250_psp.c").Replace("`r`n", "`n")
$pteShim = (Get-Content -Raw "$repo/driver/shim/bc250_pte.c").Replace("`r`n", "`n")
$guardHdr = (Get-Content -Raw "$repo/driver/kmd/umd_submit_guard.h").Replace("`r`n", "`n")
$memLimitsHdr = (Get-Content -Raw "$repo/driver/kmd/memory_limits.h").Replace("`r`n", "`n")
$gpuClockHdr = (Get-Content -Raw "$repo/driver/kmd/gpu_clock.h").Replace("`r`n", "`n")
$capsDispatchHdr = (Get-Content -Raw "$repo/driver/kmd/umd_caps_dispatch.h").Replace("`r`n", "`n")

# Splice the actual VidMm IOMMU PTE setup from driver/kmd/vidmm.c, and WDDM IOMMU guards/caps from driver/kmd/wddm.c.
$vidmmFn = @(Body "$repo/driver/kmd/vidmm.c" 'VidMmStartLayout')[0]
$vidmmSysLimitLine = SliceBetween $vidmmFn '    vm->Pte.dma_remapped = Device->DmaRemappingActive' '    // 64 KiB host pages'
$nativeVirtFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmBuildNativeVirtual')[0]
$nativeVirtGuard = SliceBetween $nativeVirtFn '    if(!Device || !Bc250NativeVirtualAllowed(' '    if(!Root || !Build->DmaBufferGpuVirtualAddress'
$physXferFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmPreparePhysicalTransfer')[0]
$physXferGuard = SliceBetween $physXferFn '    if (!Bc250PhysicalTransferAllowed(' '    bytes=Build->Transfer.TransferSize;'
$driverCapsFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmDriverCaps')[0]
$driverCapsIommuBlock = SliceBetween $driverCapsFn '    caps->MemoryManagementCaps.VirtualAddressingSupported = 1;' '    // Tier 1 of the cross-adapter resources'
$preStartIommuFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmResolvePreStartIommuPolicy')[0]
$queryInfoFn = @(Body "$repo/driver/kmd/wddm.c" 'Bc250WddmQueryAdapterInfo')[0]
$queryInfoIommuCases = SliceBetween $queryInfoFn '    case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:' '    case DXGKQAITYPE_QUERYSEGMENT4:'
$pagingImplFn = @(Body "$repo/driver/kmd/wddm.c" 'WddmBuildPagingBufferImpl')[0]
$mapAperture2Guard = SliceBetween $pagingImplFn '    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT2) {' '    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_FILL) {'

$vidmmSysLimitFn = @"
static void ProductionVidMmConfigurePte(int dmaRemappingActive, const BC250_DEVICE_PROFILE* profile,
                                        unsigned long long osLimit, struct bc250_pte_context* outPte)
{
    struct { struct bc250_pte_context Pte; } vmBox, *vm = &vmBox;
    struct { int DmaRemappingActive; const BC250_DEVICE_PROFILE* Profile; } devBox = { dmaRemappingActive, profile }, *Device = &devBox;
    vmBox.Pte = *outPte;
    #define VidMmSystemLimit() (osLimit)
$vidmmSysLimitLine
    #undef VidMmSystemLimit
    *outPte = vm->Pte;
}

static unsigned long long ProductionVidMmSystemLimit(int dmaRemappingActive, unsigned long long osLimit)
{
    struct bc250_pte_context pte;
    memset(&pte, 0, sizeof(pte));
    ProductionVidMmConfigurePte(dmaRemappingActive, NULL, osLimit, &pte);
    return pte.system_limit;
}

static NTSTATUS ProductionNativeVirtualGuard(int hasDevice, int dmaRemappingActive)
{
    struct { int DmaRemappingActive; } devBox = { dmaRemappingActive }, *Device = hasDevice ? &devBox : NULL;
$nativeVirtGuard
    return STATUS_SUCCESS;
}

static int ProductionPhysicalTransferGuard(int dmaRemappingActive, unsigned srcSeg, unsigned dstSeg)
{
    struct { int DmaRemappingActive; } devBox = { dmaRemappingActive }, *Device = &devBox;
    struct { struct { struct { unsigned SegmentId; } Source, Destination; } Transfer; } buildBox = { { { srcSeg }, { dstSeg } } }, *Build = &buildBox;
$physXferGuard
    return 1;
}

static NTSTATUS ProductionMapAperture2Guard(int hasWddm, int operation)
{
    struct { LONG PagingInnerFailures; } wddmBox = { 0 }, *wddm = hasWddm ? &wddmBox : NULL;
    struct { int Operation; } pbBox = { operation }, *pBuildPagingBuffer = &pbBox;
    #define DXGK_OPERATION_MAP_APERTURE_SEGMENT2 17
$mapAperture2Guard
    #undef DXGK_OPERATION_MAP_APERTURE_SEGMENT2
    return STATUS_SUCCESS;
}

static void ProductionDriverCapsIommuBits(int dmaRemappingCapable, unsigned wddmLevel,
                                          int exclusiveAccessImpl, int mapAperture2Impl,
                                          unsigned* outSecureMode, unsigned* outMapAperture2,
                                          unsigned* outIoMmu, unsigned* outGpuMmu)
{
    struct { int DmaRemappingCapable; unsigned WddmLevel; } devBox = { dmaRemappingCapable, wddmLevel }, *Device = &devBox;
    struct { struct { unsigned VirtualAddressingSupported, GpuMmuSupported, IoMmuSupported, IoMmuSecureModeSupported, MapAperture2Supported; } MemoryManagementCaps; } capsBox, *caps = &capsBox;
    memset(&capsBox, 0, sizeof(capsBox));
    #define BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED exclusiveAccessImpl
    #define BC250_WDDM_MAP_APERTURE2_IMPLEMENTED    mapAperture2Impl
$driverCapsIommuBlock
    #undef BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED
    #undef BC250_WDDM_MAP_APERTURE2_IMPLEMENTED
    *outSecureMode = caps->MemoryManagementCaps.IoMmuSecureModeSupported;
    *outMapAperture2 = caps->MemoryManagementCaps.MapAperture2Supported;
    *outIoMmu = caps->MemoryManagementCaps.IoMmuSupported;
    *outGpuMmu = caps->MemoryManagementCaps.GpuMmuSupported;
}

typedef struct _MOCK_PHYSICAL_MEMORY_CAPS { PHYSICAL_ADDRESS HighestVisibleAddress; } MOCK_PHYSICAL_MEMORY_CAPS;
typedef struct _MOCK_IOMMU_CAPS {
    UINT32 IommuIsolationSupported : 1;
    UINT32 IommuIsolationRequired : 1;
    UINT32 DmaRemappingSupported : 1;
    UINT32 GpuVaIommuRequired : 1;
    UINT32 GpuVaIommuGlobalRequired : 1;
    UINT32 Reserved : 27;
} MOCK_IOMMU_CAPS;
typedef struct _MOCK_FRAMEBUFFERSAVEAREA { SIZE_T MaximumSize; } MOCK_FRAMEBUFFERSAVEAREA;
typedef struct _MOCK_HARDWARERESERVEDRANGES { UINT32 NumRanges; void* pPhysicalRanges; } MOCK_HARDWARERESERVEDRANGES;

enum {
    MOCK_QAI_FRAMEBUFFERSAVESIZE = 21,
    MOCK_QAI_HARDWARERESERVEDRANGES = 22,
    MOCK_QAI_PHYSICAL_MEMORY_CAPS = 34,
    MOCK_QAI_IOMMU_CAPS = 35
};

#define BC250_WDDM_LEVEL_DEFAULT 0x2900u
$preStartIommuFn
#undef BC250_WDDM_LEVEL_DEFAULT

typedef struct { int Type; const void* pInputData; unsigned InputDataSize; void* pOutputData; unsigned OutputDataSize; } DXGKARG_QUERYADAPTERINFO;
#include "query_output.h"

static NTSTATUS ProductionPreStartIommuQuery(int dmaRemappingCapable, const BC250_DEVICE_PROFILE* profile,
                                             unsigned wddmLevel, int exclusiveAccessImpl, int mapAperture2Impl,
                                             int type, const void* inData, unsigned inSize,
                                             void* outData, unsigned outSize)
{
    struct { int DmaRemappingCapable; const BC250_DEVICE_PROFILE* Profile; void* Wddm; ULONG WddmLevel; } devBox = { dmaRemappingCapable, profile, NULL, wddmLevel }, *device = &devBox;
    DXGKARG_QUERYADAPTERINFO qBox = { type, inData, inSize, outData, outSize }, *QueryAdapterInfo = &qBox;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    (void)device->Wddm;
    #define BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED exclusiveAccessImpl
    #define BC250_WDDM_MAP_APERTURE2_IMPLEMENTED    mapAperture2Impl
    #define DXGKQAITYPE_PHYSICAL_MEMORY_CAPS MOCK_QAI_PHYSICAL_MEMORY_CAPS
    #define DXGKQAITYPE_IOMMU_CAPS MOCK_QAI_IOMMU_CAPS
    #define DXGKQAITYPE_FRAMEBUFFERSAVESIZE MOCK_QAI_FRAMEBUFFERSAVESIZE
    #define DXGKQAITYPE_HARDWARERESERVEDRANGES MOCK_QAI_HARDWARERESERVEDRANGES
    #define DXGK_PHYSICAL_MEMORY_CAPS MOCK_PHYSICAL_MEMORY_CAPS
    #define DXGK_IOMMU_CAPS MOCK_IOMMU_CAPS
    #define DXGK_FRAMEBUFFERSAVEAREA MOCK_FRAMEBUFFERSAVEAREA
    #define DXGK_HARDWARERESERVEDRANGES MOCK_HARDWARERESERVEDRANGES
    switch (QueryAdapterInfo->Type) {
$queryInfoIommuCases
    default: status = STATUS_NOT_SUPPORTED; break;
    }
    #undef BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED
    #undef BC250_WDDM_MAP_APERTURE2_IMPLEMENTED
    #undef DXGKQAITYPE_PHYSICAL_MEMORY_CAPS
    #undef DXGKQAITYPE_IOMMU_CAPS
    #undef DXGKQAITYPE_FRAMEBUFFERSAVESIZE
    #undef DXGKQAITYPE_HARDWARERESERVEDRANGES
    #undef DXGK_PHYSICAL_MEMORY_CAPS
    #undef DXGK_IOMMU_CAPS
    #undef DXGK_FRAMEBUFFERSAVEAREA
    #undef DXGK_HARDWARERESERVEDRANGES
    return status;
}
"@

# Splice real VidMmCommitPagingAperture (vidmm.c), WddmBuildAperture unmap DummyPage check (wddm.c),
# WddmPublishPagingRecordCore aperture Graph guard + commit check (wddm.c), and GfxPagingBuildAperture
# Cyan Skillfish + addrMask guards (gfx.c).
$vidmmCommitAp = @(Body "$repo/driver/kmd/vidmm.c" 'VidMmCommitPagingAperture')[0]
$wddmBuildAp = @(Body "$repo/driver/kmd/wddm.c" 'WddmBuildAperture')[0]
$wddmUnmapBlock = SliceBetween $wddmBuildAp '    if (!Device) return STATUS_INVALID_PARAMETER;' '    } else {'
$wddmPublishCore = @(Body "$repo/driver/kmd/wddm.c" 'WddmPublishPagingRecordCore')[0]
$wddmGraphGuardBlock = SliceBetween $wddmPublishCore '    if(Graph && (Update' '    record=(ULONG*)Build->pDmaBufferPrivateData;'
$wddmCommitApBlock = SliceBetween $wddmPublishCore '    if (Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT ||' '    if(Graph) {'
$gfxBuildAp = @(Body "$repo/driver/kmd/gfx.c" 'GfxPagingBuildAperture')[0]
$gfxApPreamble = SliceBetween $gfxBuildAp '    if (!Device || !Operation || !Buffer' '    if (StartPage==Operation->PageCount) return STATUS_SUCCESS;'
$gfxApMdlCheck = SliceBetween $gfxBuildAp '                 (physical&~addrMask)!=0)' '        entries[i]=bc250_gart_pte(physical,flags);'

$apertureIommuProd = @"
#define PAGE_SHIFT 12u
#ifndef MAXULONGLONG
#define MAXULONGLONG (~0ull)
#endif
#define DXGKDDI_INTERFACE_VERSION_WDDM2_9 0xE003u
#define DXGKDDI_INTERFACE_VERSION 0xE003u
#define MOCK_OP_MAP_APERTURE_SEGMENT 5
#define MOCK_OP_UNMAP_APERTURE_SEGMENT 6
#define MOCK_OP_MAP_APERTURE_SEGMENT2 17
#define DXGK_OPERATION_MAP_APERTURE_SEGMENT MOCK_OP_MAP_APERTURE_SEGMENT
#define DXGK_OPERATION_UNMAP_APERTURE_SEGMENT MOCK_OP_UNMAP_APERTURE_SEGMENT
#define DXGK_OPERATION_MAP_APERTURE_SEGMENT2 MOCK_OP_MAP_APERTURE_SEGMENT2
#define BC250_WDDM_SEGMENT_APERTURE 2u

typedef struct _MOCK_MDL {
    ULONG ByteCount;
    ULONG ByteOffset;
    unsigned long long* Pfns;
} MOCK_MDL, *PMDL;
static ULONG MmGetMdlByteCount(PMDL m) { return m->ByteCount; }
static ULONG MmGetMdlByteOffset(PMDL m) { return m->ByteOffset; }
static unsigned long long* MmGetMdlPfnArray(PMDL m) { return m->Pfns; }

typedef struct _MOCK_ADL_FLAGS {
    union {
        struct { UINT32 Contiguous : 1; UINT32 Reserved : 31; };
        UINT32 Value;
    };
} MOCK_ADL_FLAGS;
typedef struct _MOCK_ADL {
    UINT32 PageCount;
    MOCK_ADL_FLAGS Flags;
    union {
        unsigned long long BasePageNumber;
        const unsigned long long* Pages;
    };
} MOCK_ADL;
typedef struct _MOCK_MAP_AP_FLAGS {
    UINT32 CacheCoherent : 1;
    UINT32 Reserved : 31;
} MOCK_MAP_AP_FLAGS;
typedef struct _MOCK_BUILDPAGING {
    int Operation;
    struct {
        UINT SegmentId;
        SIZE_T OffsetInPages;
        SIZE_T NumberOfPages;
        PMDL pMdl;
        MOCK_MAP_AP_FLAGS Flags;
        ULONG MdlOffset;
    } MapApertureSegment;
    struct {
        UINT SegmentId;
        SIZE_T OffsetInPages;
        SIZE_T NumberOfPages;
        MOCK_ADL Adl;
        MOCK_MAP_AP_FLAGS Flags;
        ULONG AdlOffset;
    } MapApertureSegment2;
    struct {
        UINT SegmentId;
        SIZE_T OffsetInPages;
        SIZE_T NumberOfPages;
        PHYSICAL_ADDRESS DummyPage;
    } UnmapApertureSegment;
} MOCK_BUILDPAGING;
typedef MOCK_BUILDPAGING DXGKARG_BUILDPAGINGBUFFER;

typedef struct _MOCK_VIDMM {
    int CpuUpdateLock;
    BOOLEAN Ready;
    BOOLEAN Write;
    PAGING_APERTURE_STATE Aperture;
} MOCK_VIDMM;
typedef MOCK_VIDMM BC250_VIDMM;

static void KeEnterCriticalRegion(void) {}
static void KeLeaveCriticalRegion(void) {}
static void ExAcquirePushLockExclusive(int* l) { *l = 1; }
static void ExReleasePushLockExclusive(int* l) { *l = 0; }

$vidmmCommitAp

static NTSTATUS ProductionWddmUnmapDummyCheck(const BC250_DEVICE* Device, const DXGKARG_BUILDPAGINGBUFFER* Build)
{
    struct { ULONGLONG FirstPage, PageCount, DummyPhysical; } operation;
    const BOOLEAN Unmap = TRUE;
    memset(&operation, 0, sizeof(operation));
$wddmUnmapBlock
    }
    (void)operation;
    return STATUS_SUCCESS;
}

static NTSTATUS ProductionPublishApertureGraphGuard(int op, int hasGraph)
{
    MOCK_BUILDPAGING b;
    const MOCK_BUILDPAGING* Build = &b;
    int Graph = hasGraph, Update = 0, CopyCount = 0, FillBytes = 0, Transfer = 0;
    memset(&b, 0, sizeof(b));
    b.Operation = op;
$wddmGraphGuardBlock
    return STATUS_SUCCESS;
}

static int mockPublishCommitCalled;
static NTSTATUS MockCommitApertureCapture(BC250_DEVICE* d, const DXGKARG_BUILDPAGINGBUFFER* b, ULONG s, ULONG n)
{
    (void)d; (void)b; (void)s; (void)n;
    mockPublishCommitCalled = 1;
    return STATUS_SUCCESS;
}

static int ProductionPublishApertureCommitOp(int op)
{
    MOCK_BUILDPAGING b;
    const MOCK_BUILDPAGING* Build = &b;
    BC250_DEVICE* Device = NULL;
    ULONG recordBuf[1] = { 1u };
    ULONG* record = recordBuf;
    ULONG Start = 0u, Next = 1u;
    NTSTATUS status = STATUS_SUCCESS;
    mockPublishCommitCalled = 0;
    memset(&b, 0, sizeof(b));
    b.Operation = op;
    #define VidMmCommitPagingAperture MockCommitApertureCapture
$wddmCommitApBlock
    #undef VidMmCommitPagingAperture
    (void)status; (void)record;
    return mockPublishCommitCalled;
}

typedef unsigned long long PAGING_U64;
typedef unsigned long long PFN_NUMBER;
#define BC250_GFX_PAGING_BUFFER_BYTES 65536u
typedef struct _MOCK_GFX_AP_OP {
    PMDL Mdl;
    ULONGLONG FirstPage, PageCount, DummyPhysical;
    ULONG MdlOffset;
    BOOLEAN Unmap;
} MOCK_GFX_AP_OP;

static NTSTATUS ProductionGfxAperturePreamble(const BC250_DEVICE* Device, BOOLEAN unmap,
                                              ULONGLONG dummyPhysical, PMDL mdl)
{
    MOCK_GFX_AP_OP opBox;
    const MOCK_GFX_AP_OP* Operation = &opBox;
    UCHAR buf[16];
    PVOID Buffer = buf;
    ULONG Offset = 0u, StartPage = 0u;
    ULONGLONG mc = 0ull, table = 0ull, pages = 0ull, addrMask = 0ull;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    memset(&opBox, 0, sizeof(opBox));
    opBox.Unmap = unmap;
    opBox.FirstPage = 0ull;
    opBox.PageCount = 1ull;
    opBox.DummyPhysical = dummyPhysical;
    opBox.Mdl = mdl;
$gfxApPreamble
    (void)mc; (void)table; (void)pages; (void)addrMask;
    return STATUS_SUCCESS;
}

static int ProductionGfxApertureMdlAddrCheck(const BC250_DEVICE* Device, ULONGLONG physical)
{
    const ULONGLONG addrMask = Bc250ApertureValidAddrMask(Bc250DeviceProfileDmaAddressBits(Device->Profile));
    if (
$gfxApMdlCheck
    return 1;
Done:
    return 0;
}
"@

$wddmDiagRaw = (Get-Content -Raw "$repo/driver/kmd/wddm.c").Replace("`r`n", "`n")
$wddmTimeoutSlice = SliceBetween $wddmDiagRaw 'static void WddmTimeoutSnapshot(' 'static BOOLEAN WddmSubmitProgress('
$wddmProgressFn = (Body "$repo/driver/kmd/wddm.c" 'WddmSubmitProgress') -join "`n"
$wddmPagingTimeoutFn = (Body "$repo/driver/kmd/wddm.c" 'WddmPagingTimeoutSnapshot') -join "`n"
$wddmAdapterSampleSlice = SliceBetween $wddmDiagRaw 'static const ULONG g_AdapterWitnessRegisters[BC250_ADAPTER_SAMPLE_REGISTERS] = {' 'static ULONG WddmAdapterKill('
$wddmDiagProd = "$wddmTimeoutSlice`n$wddmProgressFn`n$wddmPagingTimeoutFn`n$wddmAdapterSampleSlice"

$gfxTraceRlcFn = (Body "$repo/driver/kmd/gfx.c" 'GfxTraceRlcState') -join "`n"
$ihFaultReportFn = (Body "$repo/driver/kmd/ih.c" 'IhFaultReport') -join "`n"
$connectorInterruptFn = (Body "$repo/driver/kmd/connector.c" 'ConnectorInterrupt') -join "`n"
$escapeIsrProd = "$gfxTraceRlcFn`n$ihFaultReportFn`n$connectorInterruptFn"

$opmRaw = (Get-Content -Raw "$repo/driver/kmd/opm.c").Replace("`r`n", "`n")
$opmStart = $opmRaw.IndexOf("enum {")
if ($opmStart -lt 0) { throw 'opm.c enum start not found' }
$opmSlice = $opmRaw.Substring($opmStart)
$dispRenderOnlyFns = (Body "$repo/driver/kmd/display.c" 'Bc250QueryVidPnHWCapability', 'Bc250PresentDisplayOnly') -join "`n"
$renderOnlyDisplayProd = "$opmSlice`n$dispRenderOnlyFns"

switch ($Mutation) {
    'bar2' { $doorbellBar = Edit $doorbellBar 'Bc250DoorbellLengthValid(d->u.Memory.Length)' '(d->u.Memory.Length == BC250_DOORBELL_LENGTH)' }
    'rlc-v24' {
        $pspShim = Edit $pspShim 'if (major != 2u || minor > 3u)' 'if (major != 2u || minor > 4u)'
        $pspShim = Edit $pspShim 'default: return -EINVAL;' 'default: min_header = (u32)sizeof(struct rlc_firmware_header_v2_3); break;'
    }
    'staging-overflow' { $pspShim = Edit $pspShim 'if (sz == 0u || sz > 0xFFFFF000u)' 'if (sz == 0u)' }
    'submit-family' { $guardHdr = Edit $guardHdr 'if (gcVersion == BC250_IP_VERSION(10, 1, 3)) return 1;' 'if (gcVersion != 0u) return 1;' }
    'wddm-guard' {
        $wddmGuards = Edit $wddmGuards 'if (!Bc250UmdContextAdmitted(gcVersion, 1))' 'if (0)'
        $wddmGuards = Edit $wddmGuards '!Bc250UmdSubmitFamilySupported(Device->Profile->GcVersion)' '0'
        $wddmGuards = Edit $wddmGuards 'Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile)' '1'
    }
    'vram-cap' { $memLimitsHdr = Edit $memLimitsHdr '#define BC250_VRAM_HW_ADDR_LIMIT  (1ull << 44)' '#define BC250_VRAM_HW_ADDR_LIMIT  (16ull << 30)' }
    'iommu-limit' {
        $memLimitsHdr = Edit $memLimitsHdr 'return dmaRemappingActive != 0 ? 0ull : osPhysicalLimit;' '(void)dmaRemappingActive; return osPhysicalLimit;'
        $vidmmSysLimitFn = Edit $vidmmSysLimitFn 'vm->Pte.system_limit = Device->DmaRemappingActive' 'vm->Pte.system_limit = 0'
    }
    'caps-family' { $capsDispatchHdr = Edit $capsDispatchHdr 'return BC250_UMD_CAPS_FAMILY_NONE;' 'return BC250_UMD_CAPS_FAMILY_GC_10_1_3;' }
    'dma-bits-44' { $pteShim = Edit $pteShim 'u32 addr_bits = ctx->dma_addr_bits ? ctx->dma_addr_bits : 48u;' 'u32 addr_bits = 48u;' }
    'remapped-skip-syslimit' { $pteShim = Edit $pteShim 'if (!ctx->dma_remapped && ctx->system_limit != 0 && offset >= ctx->system_limit)' 'if (ctx->system_limit != 0 && offset >= ctx->system_limit)' }
    'native-virtual-iommu' { $vidmmSysLimitFn = Edit $vidmmSysLimitFn '!Bc250NativeVirtualAllowed(Device->DmaRemappingActive ? 1 : 0)' '0' }
    'phys-transfer-iommu' { $vidmmSysLimitFn = Edit $vidmmSysLimitFn '!Bc250PhysicalTransferAllowed(Device->DmaRemappingActive ? 1 : 0,' '!Bc250PhysicalTransferAllowed(0,' }
    'iommu-caps-gate' {
        $memLimitsHdr = Edit $memLimitsHdr 'if (dmaRemappingCapable != 0 && exclusiveAccessImplemented != 0 && wddmLevel >= 0x2400u)' 'if (dmaRemappingCapable != 0 || exclusiveAccessImplemented != 0 || wddmLevel >= 0x2400u)'
        $vidmmSysLimitFn = Edit $vidmmSysLimitFn 'if (!device->DmaRemappingCapable) { status = STATUS_NOT_SUPPORTED; break; }' 'if (device == NULL) { status = STATUS_NOT_SUPPORTED; break; }'
    }
    'map-aperture2-refuse' {
        $vidmmSysLimitFn = Edit $vidmmSysLimitFn "        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);`n        return STATUS_NOT_SUPPORTED;" "        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);`n        return STATUS_SUCCESS;"
    }
    'vram-top-reserved' {
        $memLimitsHdr = Edit $memLimitsHdr 'return deviceTopReserved != 0ull ? deviceTopReserved : defaultTopReserved;' '(void)deviceTopReserved; return defaultTopReserved;'
    }
    'vram-tail-covers' {
        $memLimitsHdr = Edit $memLimitsHdr 'return Bc250ResolveVramTopReserved(deviceTopReserved, defaultTopReserved) >= requiredTailBytes ? 1 : 0;' '(void)deviceTopReserved; (void)defaultTopReserved; (void)requiredTailBytes; return 1;'
    }
    'clock-tsc-spread' {
        $gpuClockHdr = Edit $gpuClockHdr 'if (Refclk10Khz == 0u || Refclk10Khz == 10000u)' 'if (Refclk10Khz == 0u)'
    }
    'clock-tsc-bounds' {
        $gpuClockHdr = Edit $gpuClockHdr 'return ByteOffset <= BarBytes - 4ul ? 1 : 0;' '(void)BarBytes; return 1;'
    }
    'calibrate-clock-valid' {
        $clockTscProd = Edit $clockTscProd 'canReadTsc = (device != NULL && device->Mmio != NULL && device->ClockTsc.MmioValid != 0);' 'canReadTsc = (device != NULL && device->Mmio != NULL);'
    }
    'mmio-cyan-start-gate' {
        $cyanMmioProd = Edit $cyanMmioProd 'const BOOLEAN cyanMmio = Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile) ? TRUE : FALSE;' 'const BOOLEAN cyanMmio = TRUE;'
    }
    'mmio-cyan-accessor' {
        $cyanMmioProd = Edit $cyanMmioProd "*Value = 0;`n    if (Device == NULL) return STATUS_DEVICE_NOT_READY;`n    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return STATUS_NOT_SUPPORTED;`n    if (Device->Mmio == NULL) return STATUS_DEVICE_NOT_READY;" "*Value = 0;`n    if (Device == NULL) return STATUS_DEVICE_NOT_READY;`n    if (Device->Mmio == NULL) return STATUS_DEVICE_NOT_READY;"
    }
    'vram-cyan-guard' {
        $cyanMmioProd = Edit $cyanMmioProd "    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile))`n    {`n        GuardLog(`"vram: Cyan Skillfish probe skipped on non-GC10.1.3 profile`");`n        return 0;`n    }" "    (void)Device;"
    }
    'dcn201-direct-mmio-guard' {
        $cyanMmioProd = Edit $cyanMmioProd "    if (device == NULL) return STATUS_DEVICE_NOT_READY;`n    if (!Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;`n    if (device->Mmio == NULL) return STATUS_DEVICE_NOT_READY;`n    if ((Offset & 3ul) != 0ul || Offset >= device->MmioLength || !Bc250AzWriteAllowed(Offset)) return STATUS_ACCESS_DENIED;" "    if (device == NULL) return STATUS_DEVICE_NOT_READY;`n    if (device->Mmio == NULL) return STATUS_DEVICE_NOT_READY;`n    if ((Offset & 3ul) != 0ul || Offset >= device->MmioLength || !Bc250AzWriteAllowed(Offset)) return STATUS_ACCESS_DENIED;"
    }
    'aperture-addr-mask-44' {
        $memLimitsHdr = Edit $memLimitsHdr 'return Bc250DmaAddressMask(dmaAddressBits) & ~4095ull;' '(void)dmaAddressBits; return ~4095ull;'
    }
    'vidmm-aperture-mask' {
        $apertureIommuProd = Edit $apertureIommuProd 'PagingApertureStateMap(&vm->Aperture,(unsigned)(first+Start),count,pages,addrMask))' 'PagingApertureStateMap(&vm->Aperture,(unsigned)(first+Start),count,pages,~4095ull))'
    }
    'gfx-aperture-guard' {
        $apertureIommuProd = Edit $apertureIommuProd 'if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return STATUS_NOT_SUPPORTED;' '(void)Device;'
        $apertureIommuProd = Edit $apertureIommuProd 'addrMask=Bc250ApertureValidAddrMask(Bc250DeviceProfileDmaAddressBits(Device->Profile));' 'addrMask=0x0000FFFFFFFFF000ull;'
    }
    'wddm-timeout-snapshot-guard' {
        $wddmDiagProd = Edit $wddmDiagProd "if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {`n        GuardLog(`"wddm: timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)`", Seq);" "if (!Device) {`n        GuardLog(`"wddm: timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)`", Seq);"
    }
    'wddm-paging-timeout-guard' {
        $wddmDiagProd = Edit $wddmDiagProd "if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {`n        GuardLog(`"wddm: paging timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)`", Seq);" "if (!Device) {`n        GuardLog(`"wddm: paging timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)`", Seq);"
    }
    'wddm-submit-progress-guard' {
        $wddmDiagProd = Edit $wddmDiagProd 'if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile))' 'if (Device == NULL)'
    }
    'wddm-adapter-sample-guard' {
        $wddmDiagProd = Edit $wddmDiagProd 'if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return;' 'if (!Device) return;'
    }
    'gfx-trace-rlc-guard' {
        $escapeIsrProd = Edit $escapeIsrProd 'if (Device == NULL || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return;' 'if (Device == NULL) return;'
    }
    'ih-fault-report-guard' {
        $escapeIsrProd = Edit $escapeIsrProd 'if (Device != NULL && Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {' 'if (Device != NULL) {'
    }
    'connector-interrupt-guard' {
        $escapeIsrProd = Edit $escapeIsrProd 'if (Device == NULL || !Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) return FALSE;' 'if (Device == NULL) return FALSE;'
    }
    'opm-query-render-only-guard' {
        $renderOnlyDisplayProd = Edit $renderOnlyDisplayProd 'if (!Bc250DisplayBackendHasDisplay(Device->DisplayBackend)) return STATUS_NOT_SUPPORTED;' 'if (Device == NULL) return STATUS_NOT_SUPPORTED;'
    }
    'opm-create-render-only-guard' {
        $renderOnlyDisplayProd = Edit $renderOnlyDisplayProd 'if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_GRAPHICS_OPM_NOT_SUPPORTED;' 'if (device == NULL) return STATUS_GRAPHICS_OPM_NOT_SUPPORTED;'
    }
    'present-displayonly-render-only-guard' {
        $renderOnlyDisplayProd = Edit $renderOnlyDisplayProd "    if (device == NULL || Present == NULL) return STATUS_INVALID_PARAMETER;`n    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;" "    if (device == NULL || Present == NULL) return STATUS_INVALID_PARAMETER;"
    }
    'vidpn-hwcap-render-only-guard' {
        $renderOnlyDisplayProd = Edit $renderOnlyDisplayProd "    RtlZeroMemory(&Capability->VidPnHWCaps, sizeof(Capability->VidPnHWCaps));`n    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;" "    RtlZeroMemory(&Capability->VidPnHWCaps, sizeof(Capability->VidPnHWCaps));"
    }
}

$template = (Get-Content -Raw "$PSScriptRoot/hw_limits_test.c").Replace("`r`n", "`n")
$template = Edit $template '/* ACTUAL_MMIO_BAR */' $mmioBar
$template = Edit $template '/* ACTUAL_DOORBELL_BAR */' $doorbellBar
$template = Edit $template '/* ACTUAL_PSP_LAYOUT */' $pspLayout
$template = Edit $template '/* ACTUAL_WDDM_GUARDS */' $wddmGuards
$template = Edit $template '/* ACTUAL_VIDMM_SYSTEM_LIMIT */' $vidmmSysLimitFn
$template = Edit $template '/* ACTUAL_CLOCK_TSC */' $clockTscProd
$template = Edit $template '/* ACTUAL_CYAN_MMIO */' $cyanMmioProd
$template = Edit $template '/* ACTUAL_APERTURE_IOMMU */' $apertureIommuProd
$template = Edit $template '/* ACTUAL_WDDM_DIAG_GUARDS */' $wddmDiagProd
$template = Edit $template '/* ACTUAL_ESCAPE_ISR_GUARDS */' $escapeIsrProd
$template = Edit $template '/* ACTUAL_RENDER_ONLY_DISPLAY_GUARDS */' $renderOnlyDisplayProd

[IO.File]::WriteAllText("$Out/actual.c", $template)
[IO.File]::WriteAllText("$Out/bc250_psp.c", $pspShim)
[IO.File]::WriteAllText("$Out/bc250_pte.c", $pteShim)
[IO.File]::WriteAllText("$Out/umd_submit_guard.h", $guardHdr)
[IO.File]::WriteAllText("$Out/memory_limits.h", $memLimitsHdr)
[IO.File]::WriteAllText("$Out/gpu_clock.h", $gpuClockHdr)
[IO.File]::WriteAllText("$Out/umd_caps_dispatch.h", $capsDispatchHdr)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE = ''; $env:LIB = ''

$flags = '/nologo', '/TC', '/W4', '/WX', '/O2', '/MT', '/wd4201', '/wd4214'
if ($Mutation -ne 'none') { $flags += '/wd4189', '/wd4702', '/wd4101', '/wd4505' }
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $flags `
    "/I$Out" "/I$repo\driver\kmd" "/I$repo\driver\contract" "/I$repo\driver\contract\third_party" "/I$repo\driver\contract\uapi-shim" "/I$repo\driver\shim\include" "/I$repo\driver\amdgpu-import" "/I$repo\third_party\linux-amdgpu" `
    "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" `
    "/Fo$Out\" "/Fe$Out\hw_limits_test.exe" `
    "$Out\actual.c" "$Out\bc250_psp.c" "$Out\bc250_pte.c" "$repo\driver\shim\bc250_gart.c" "$repo\driver\kmd\umd_caps.c" "$repo\driver\kmd\paging_aperture_state.c" "$repo\driver\kmd\paging_window.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if ($LASTEXITCODE -ne 0) { throw 'hw_limits_test compile failed' }

$lines = @(& "$Out/hw_limits_test.exe")
$code = $LASTEXITCODE
$lines | Tee-Object "$Out/test.log"
if ($Mutation -eq 'none') { exit $code }
if ($code -eq 0 -or -not ($lines -match '^FAIL line')) { throw "The test passes without the rule '$Mutation'" }
"mutation ${Mutation}: caught"
exit 0
