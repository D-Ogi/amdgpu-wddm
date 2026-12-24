/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Board identity gates platform accesses; chip discovery remains independent.
#include "bc250kmd.h"
#include "bc250_board_envelope.h"
#include "bc250_oc.h"

C_ASSERT(sizeof(BC250_ESCAPE_BOARD_CAPS) == 1312);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, GpuPoints) == 152);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, FanPresetCounts) == 344);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, FanPresets) == 356);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, OcTier) == 556);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, OcTiers) == 576);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, OcPoints) == 624);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, OcCpuMinUvSteps) == 660);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, CpuDefaultTempC) == 684);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, Reserved) == 688);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, FineGpuStepMHz) == BC250_BOARD_CAPS_ABI3_SIZE);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, FineGpuPoints) == 784);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, FineOcPoints) == 1168);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, ReservedV4) == 1264);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, GpuWideMinMv) == BC250_BOARD_CAPS_ABI4_SIZE);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_BOARD_CAPS, ReservedV5) == 1308);
C_ASSERT(BC250_CPU_TEMP_DEFAULT_C >= BC250_CPU_TEMP_MIN_C && BC250_CPU_TEMP_DEFAULT_C <= BC250_CPU_TEMP_MAX_C);
C_ASSERT(BC250_OC_TIER_COUNT == 3 && BC250_CLOCK_OC_LEVELS == 6);
C_ASSERT(BC250_CLOCK_LEVELS <= BC250_BOARD_CAPS_FINE_GPU_MAX);
C_ASSERT(BC250_CLOCK_OC_LEVELS <= BC250_BOARD_CAPS_FINE_OC_MAX);
C_ASSERT(BC250_CURVE_STRIDE == 2u);
C_ASSERT((BC250_CLOCK_LEVELS - 1u) / BC250_CURVE_STRIDE + 1u == 16u);
C_ASSERT(BC250_CLOCK_OC_LEVELS / BC250_CURVE_STRIDE == 3u);

void BoardProviderBind(BC250_DEVICE* device)
{
    BOOLEAN allowed = (BOOLEAN)bc250_board_supported((unsigned)InterlockedCompareExchange(
        &device->BoardMemoryProviderId, 0, 0));
    device->Hwmon.BoardAllowed = allowed;
    device->Smu.BoardAllowed = allowed;
    DriverStateSetBoardAllowed(allowed);
}
void BoardProviderUnbind(BC250_DEVICE* device)
{
    // Only after every fan hand-back and mailbox teardown has completed.
    device->Hwmon.BoardAllowed = FALSE;
    device->Smu.BoardAllowed = FALSE;
    DriverStateSetBoardAllowed(FALSE);
    // A stopped device runs no overclock tier or wide-UV gate; the next start decides them again.
    InterlockedExchange(&device->Smu.OcTier, 0);
    InterlockedExchange(&device->Smu.WideUv, 0);
    InterlockedExchange(&device->Smu.PassiveClock, 0);
    device->OcTier = 0;
}
void BoardProviderCaps(BC250_DEVICE* device, void* raw, ULONG bytes, ULONG flags)
{
    BC250_ESCAPE_BOARD_CAPS* data = (BC250_ESCAPE_BOARD_CAPS*)raw;
    const ULONG* words = (const ULONG*)raw;
    D3DDDI_ESCAPEFLAGS wanted = {0};
    ULONG reqMagic, reqCommand, reqStatus, reqNtStatus, reqAbi, expectedAbi, wordCount, i, j;
    BOOLEAN clean = TRUE;

    if (bytes != sizeof(BC250_ESCAPE_BOARD_CAPS) && bytes != BC250_BOARD_CAPS_ABI4_SIZE &&
        bytes != BC250_BOARD_CAPS_ABI3_SIZE) return;
    wordCount = bytes / sizeof(ULONG);
    reqMagic = words[0];
    reqCommand = words[1];
    reqStatus = words[2];
    reqNtStatus = words[3];
    reqAbi = words[4];
    // ABI 1..3 send 768 bytes, ABI 4 sends 1280 bytes, ABI 5 sends 1312 bytes.
    if (bytes == sizeof(BC250_ESCAPE_BOARD_CAPS)) {
        expectedAbi = BC250_BOARD_CAPS_ABI;
    } else if (bytes == BC250_BOARD_CAPS_ABI4_SIZE) {
        expectedAbi = BC250_BOARD_CAPS_ABI_V4;
    } else {
        expectedAbi = (reqAbi == BC250_BOARD_CAPS_ABI_V1 || reqAbi == BC250_BOARD_CAPS_ABI_V2 ||
                       reqAbi == BC250_BOARD_CAPS_ABI_V3) ? reqAbi : BC250_BOARD_CAPS_ABI_V3;
    }
    wanted.NoAdapterSynchronization = 1;
    if (flags != wanted.Value || reqMagic != BC250_ESCAPE_MAGIC || reqCommand != BC250_ESCAPE_RUN_BOARD_CAPS ||
        reqStatus != BC250_ESCAPE_STATUS_UNKNOWN_COMMAND || reqNtStatus != 0 || reqAbi != expectedAbi) {
        clean = FALSE;
    }
    for (i = 5; clean && i < wordCount; ++i) {
        if (words[i] != 0) clean = FALSE;
    }
    RtlZeroMemory(raw, bytes);
    data->Magic = BC250_ESCAPE_MAGIC;
    data->Command = BC250_ESCAPE_RUN_BOARD_CAPS;
    data->AbiVersion = expectedAbi;
    if (!clean) {
        data->Status = BC250_ESCAPE_STATUS_REFUSED;
        data->NtStatus = (ULONG)STATUS_INVALID_PARAMETER;
        return;
    }
    data->Status = BC250_ESCAPE_STATUS_DONE;
    data->NtStatus = STATUS_SUCCESS;
    data->Reason = BC250_BOARD_CAPS_REASON_BOARD;
    if (!bc250_board_supported((unsigned)InterlockedCompareExchange(&device->BoardMemoryProviderId, 0, 0))) return;
    data->ProviderId = BC250_BOARD_MEMORY_PROVIDER_BC250_ABL;
    data->Flags = BC250_BOARD_CAPS_SUPPORTED;
    data->Reason = BC250_BOARD_CAPS_REASON_INACTIVE;
    if (device->Started && !InterlockedCompareExchange(&device->RetainedPowerPhase, 0, 0)) {
        data->Flags |= BC250_BOARD_CAPS_MEMORY;
        // Board support is independent of module readiness and enable settings.
        // Existing feature status queries govern operations on an offline module.
        data->Flags |= BC250_BOARD_CAPS_FAN | BC250_BOARD_CAPS_GPU | BC250_BOARD_CAPS_CPU;
        data->Reason = BC250_BOARD_CAPS_REASON_NONE;
    }
    // The 768-byte prefix keeps the 100 MHz anchor grid (16 qualified + 3 OC points) so ABI 1..3 readers and
    // the 11-point V/F curve contract remain bit-identical.
    data->GpuMinMHz=BC250_CLOCK_MIN_MHZ; data->GpuFloorMHz=BC250_CLOCK_FLOOR_MHZ;
    data->GpuMaxMHz=BC250_CLOCK_CEILING_MHZ; data->GpuStepMHz=BC250_CURVE_STEP_MHZ;
    data->GpuPointCount=16u; data->GpuMinMv=BC250_CLOCK_FLOOR_MV;
    data->GpuMaxMv=BC250_CLOCK_CEILING_MV; data->GpuUndervoltMv=BC250_CURVE_UNDERVOLT_MV;
    data->GpuHotMc=BC250_CLOCK_HOT_MC;
    data->GpuDefaultMaxMHz=BC250_DPM_DEFAULT_MAX_MHZ; data->CpuStockCoreCount=BC250_BOARD_CPU_STOCK_CORES;
    data->CpuMinMHz=BC250_CPU_MIN_MHZ; data->CpuMaxMHz=BC250_CPU_MAX_MHZ;
    data->CpuLabMaxMHz=BC250_CPU_MAX_MHZ_LAB; data->CpuStepMHz=1;
    data->CpuUvMaxSteps=BC250_CPU_UV_MAX_STEPS; data->CpuTempMinC=BC250_CPU_TEMP_MIN_C;
    data->CpuTempMaxC=BC250_CPU_TEMP_MAX_C; data->CpuRefuseMv=BC250_CPU_REFUSE_MV;
    data->CpuStockMask=BC250_CPU_MASK_STOCK; data->CpuFullMask=BC250_CPU_MASK_FULL; data->CpuCoreCount=BC250_CPU_CORES;
    data->FanMinC=BC250_FAN_TEMP_MIN_C; data->FanMaxC=BC250_FAN_TEMP_MAX_C;
    data->FanFloorPct=BC250_FAN_FLOOR_PCT; data->FanFullPct=BC250_FAN_FULL_PCT;
    data->FanEmergencyMc=BC250_FAN_EMERGENCY_ON_MC;
    data->FanPointMin=BC250_FAN_POINTS_MIN; data->FanPointMax=BC250_FAN_POINTS_MAX;
    data->FanLeaseMinMs=BC250_FAN_LEASE_MIN_MS; data->FanLeaseMaxMs=BC250_FAN_LEASE_MAX_MS;
    data->FanLeaseDefaultMs=BC250_FAN_LEASE_DEFAULT_MS;
    for(i=0;i<16u;++i) {
        ULONG idx = i * BC250_CURVE_STRIDE;
        data->GpuPoints[i].MHz=bc250_clock_points[idx].mhz;
        data->GpuPoints[i].Mv=bc250_clock_points[idx].mv;
        data->GpuPoints[i].Vid=bc250_clock_points[idx].vid;
    }
    if (expectedAbi >= BC250_BOARD_CAPS_ABI_V3) data->CpuDefaultTempC=BC250_CPU_TEMP_DEFAULT_C;
    if (expectedAbi != BC250_BOARD_CAPS_ABI_V1) {
        data->OcTier=device->OcTier; data->OcStoredTier=device->OcStoredTier;
        data->OcReason=device->OcReason; data->OcBoard=device->OcBoard;
        data->OcTierCount=BC250_OC_TIER_COUNT;
        for(i=0;i<BC250_OC_TIER_COUNT;++i) {
            struct bc250_oc_envelope e;
            (void)bc250_oc_envelope_of(i,&e);
            data->OcTiers[i].GpuMaxMHz=e.gpu_max_mhz; data->OcTiers[i].GpuMaxMv=e.gpu_max_mv;
            data->OcTiers[i].CpuMaxMHz=e.cpu_max_mhz; data->OcTiers[i].CpuUvMaxSteps=e.cpu_uv_max_steps;
        }
        for(i=0;i<3u;++i) {
            ULONG idx = BC250_CLOCK_LEVELS + (i + 1u) * BC250_CURVE_STRIDE - 1u;
            data->OcPoints[i].MHz=bc250_clock_points[idx].mhz;
            data->OcPoints[i].Mv=bc250_clock_points[idx].mv;
            data->OcPoints[i].Vid=bc250_clock_points[idx].vid;
        }
        for(i=0;i<ARRAYSIZE(data->OcCpuMinUvSteps);++i)
            data->OcCpuMinUvSteps[i]=bc250_oc_cpu_min_uv_steps(BC250_OC_TIER_AIO,3600u+100u*i);
    }
    for(i=0;i<3;++i) {
        struct bc250_fan_curve curve;
        if (bc250_fan_profile_curve(i+1,&curve) != BC250_FAN_ERROR_OK) continue;
        data->FanPresetCounts[i]=curve.points;
        for(j=0;j<curve.points;++j) {
            data->FanPresets[i][j].TempC=curve.p[j].c;
            data->FanPresets[i][j].DutyPct=curve.p[j].pct;
        }
    }
    if (expectedAbi >= BC250_BOARD_CAPS_ABI_V4) {
        data->FineGpuStepMHz = BC250_CLOCK_STEP_MHZ;
        data->FineGpuPointCount = BC250_CLOCK_LEVELS;
        data->FineOcPointCount = BC250_CLOCK_OC_LEVELS;
        for (i = 0; i < BC250_CLOCK_LEVELS; ++i) {
            data->FineGpuPoints[i].MHz = bc250_clock_points[i].mhz;
            data->FineGpuPoints[i].Mv = bc250_clock_points[i].mv;
            data->FineGpuPoints[i].Vid = bc250_clock_points[i].vid;
        }
        for (i = 0; i < BC250_CLOCK_OC_LEVELS; ++i) {
            data->FineOcPoints[i].MHz = bc250_clock_points[BC250_CLOCK_LEVELS + i].mhz;
            data->FineOcPoints[i].Mv = bc250_clock_points[BC250_CLOCK_LEVELS + i].mv;
            data->FineOcPoints[i].Vid = bc250_clock_points[BC250_CLOCK_LEVELS + i].vid;
        }
    }
    if (expectedAbi == BC250_BOARD_CAPS_ABI) {
        ULONG wideFlags = 0;
        if (InterlockedCompareExchange(&device->Smu.WideUv, 0, 0)) wideFlags |= BC250_BOARD_CAPS_WIDE_GPU;
        if (InterlockedCompareExchange(&device->Cpu.WideUvActive, 0, 0)) wideFlags |= BC250_BOARD_CAPS_WIDE_CPU;
        if (InterlockedCompareExchange(&device->Dpm.PowerCapActiveW, 0, 0)) wideFlags |= BC250_BOARD_CAPS_WIDE_POWER_CAP;
        data->GpuWideMinMv = BC250_CLOCK_WIDE_FLOOR_MV;
        data->GpuWideUndervoltMv = BC250_CURVE_WIDE_UNDERVOLT_MV;
        data->CpuWideUvMaxSteps = BC250_CPU_WIDE_UV_MAX_STEPS;
        data->PowerCapMinW = BC250_DPM_POWER_CAP_MIN_W;
        data->PowerCapMaxW = BC250_DPM_POWER_CAP_MAX_W;
        data->PowerCapStepW = BC250_DPM_POWER_CAP_STEP_W;
        data->WideFlags = wideFlags;
        data->ReservedV5 = 0;
    }
}
