/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Escape 41 (NAGI_ESCAPE_GET_TELEMETRY) KMD dispatch.
// Reads spin-lock-protected snapshots only (zero hardware I/O, zero SMU calls) and serializes
// them into the caller's card-neutral telemetry buffer. Open to non-admin callers in both
// Release and Lab flavours with NoAdapterSynchronization alone.
#include "bc250kmd.h"
#include "nagi_telemetry_bc250.h"
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_kmd.h"
#include "nagi_telemetry_phoenix.h"
#endif

C_ASSERT(NAGI_BC250_TELEM_FAN_SLOTS == BC250_HWMON_FAN_MAX);
C_ASSERT(NAGI_BC250_TELEM_TEMP_SLOTS == BC250_HWMON_TEMP_MAX);
C_ASSERT(NAGI_BC250_TELEM_HWMON_FRESH_MS == BC250_HWMON_FRESH_MS);
C_ASSERT(NAGI_BC250_DPM_FLAG_RUNNING == BC250_DPM_FLAG_RUNNING);
C_ASSERT(NAGI_BC250_DPM_FLAG_PAUSED == BC250_DPM_FLAG_PAUSED);
C_ASSERT(NAGI_BC250_DPM_FLAG_TEMPERATURE == BC250_DPM_FLAG_TEMPERATURE);
C_ASSERT(NAGI_BC250_DPM_FLAG_CLOCK == BC250_DPM_FLAG_CLOCK);
C_ASSERT(NAGI_BC250_DPM_FLAG_HW_BUSY == BC250_DPM_FLAG_HW_BUSY);
C_ASSERT(NAGI_BC250_HWMON_FLAG_VALID == BC250_HWMON_FLAG_VALID);
C_ASSERT(NAGI_BC250_HWMON_FLAG_DUTY_PROVEN == BC250_HWMON_FLAG_DUTY_PROVEN);
C_ASSERT(NAGI_BC250_ESCAPE_STATUS_DONE == BC250_ESCAPE_STATUS_DONE);

static void TelemetryWriteRefused(PVOID Buffer, ULONG ByteSize, ULONG Capacity, NTSTATUS Reason)
{
    struct nagi_telemetry_header* h = (struct nagi_telemetry_header*)Buffer;
    RtlZeroMemory(Buffer, ByteSize);
    h->magic = BC250_ESCAPE_MAGIC;
    h->command = NAGI_ESCAPE_GET_TELEMETRY;
    h->status = BC250_ESCAPE_STATUS_REFUSED;
    h->nt_status = (ULONG)Reason;
    h->abi_version = NAGI_TELEMETRY_ABI_VERSION;
    h->header_bytes = NAGI_TELEMETRY_HEADER_BYTES;
    h->entry_bytes = NAGI_TELEMETRY_ENTRY_BYTES;
    h->capacity = Capacity;
}

static void TelemetryCollectSmu(BC250_DEVICE* Device, struct nagi_bc250_telemetry_input* In)
{
    BC250_SMU_METRICS_SNAP snap;
    SmuMetricsReadSnap(Device, &snap);
    In->smu_state = snap.State;
    In->smu_layout = snap.Layout;
    In->smu_has_table = snap.HasTable ? 1 : 0;
    In->smu_table_at_100ns = snap.TableAt;
    In->smu = snap.Table;
}

static void TelemetryCollectDpm(BC250_DEVICE* Device, struct nagi_bc250_telemetry_input* In)
{
    BC250_DPM_SNAP snap;
    DpmReadSnapshot(Device, &snap);
    In->dpm_flags = snap.Flags;
    In->dpm_observed_mhz = snap.ObservedMHz;
    In->dpm_temperature_mc = (int)snap.TemperatureMc;
    In->dpm_busy_avg_permille = snap.BusyAvgPermille;
    In->dpm_sdma_busy_permille = snap.SdmaBusyPermille;
    In->dpm_submit_busy_permille = snap.SubmitBusyPermille;
    In->dpm_snap_at_100ns = snap.SnapAt;
}

static void TelemetryCollectHwmon(BC250_DEVICE* Device, struct nagi_bc250_telemetry_input* In)
{
    BC250_HWMON_SNAP snap;
    ULONG i;
    (void)HwmonReadFresh(Device, &snap);
    In->hwmon_flags = snap.Flags;
    In->hwmon_fan_present_mask = snap.FanPresentMask;
    In->hwmon_duty_present_mask = snap.DutyPresentMask;
    In->hwmon_rpm_valid_mask = snap.RpmValidMask;
    In->hwmon_duty_valid_mask = snap.DutyValidMask;
    In->hwmon_sample_at_100ns = snap.SampleAt;
    for (i = 0u; i < NAGI_BC250_TELEM_FAN_SLOTS; i++) {
        In->hwmon_rpm[i] = snap.Rpm[i];
        In->hwmon_duty_permille[i] = snap.DutyPermille[i];
    }
    for (i = 0u; i < NAGI_BC250_TELEM_TEMP_SLOTS; i++) {
        In->hwmon_temp_mc[i] = (int)snap.TemperatureMc[i];
        In->hwmon_temp_source[i] = snap.TemperatureSource[i];
    }
}

static BOOLEAN TelemetryEnterReader(BC250_DEVICE* Device, const DXGKARG_ESCAPE* Escape, unsigned int Cap)
{
    if (!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_DELETE_PENDING);
        return FALSE;
    }
    if (!Device->Started || InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) != 0) {
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_DEVICE_NOT_READY);
        return FALSE;
    }
    return TRUE;
}

static __declspec(noinline) NTSTATUS TelemetryDispatchBc250(_In_ BC250_DEVICE* Device,
                                                            _In_ const DXGKARG_ESCAPE* Escape,
                                                            unsigned int Cap)
{
    struct nagi_bc250_telemetry_input in;

    if (!TelemetryEnterReader(Device, Escape, Cap))
        return STATUS_SUCCESS;

    RtlZeroMemory(&in, sizeof(in));
    in.escape_magic = BC250_ESCAPE_MAGIC;
    in.adapter_luid = ((ULONGLONG)(ULONG)Device->StartInfo.AdapterLuid.HighPart << 32) |
                      (ULONG)Device->StartInfo.AdapterLuid.LowPart;
    in.epoch = Device->StartHealth.Generation;
    in.sequence = (ULONGLONG)InterlockedIncrement64(&Device->TelemetrySequence);
    in.vram_enabled = Device->VramEnabled ? 1 : 0;
    in.vram_length = Device->VramLength;
    TelemetryCollectSmu(Device, &in);
    TelemetryCollectDpm(Device, &in);
    TelemetryCollectHwmon(Device, &in);
    in.now_100ns = KeQueryInterruptTime();
    ExReleaseRundownProtection(&Device->StartHealth.Readers);

    if (!nagi_bc250_telemetry_serialize(&in, Escape->pPrivateDriverData, Escape->PrivateDriverDataSize)) {
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
C_ASSERT(NAGI_PHX_TELEM_TTL_100NS == BC250_SENSOR_TTL_100NS);
C_ASSERT(NAGI_PHX_ESCAPE_STATUS_DONE == BC250_ESCAPE_STATUS_DONE);
C_ASSERT(sizeof(NagiPhxSmuMetricsFull) == sizeof(struct nagi_phx_telemetry_table));

static void TelemetryPopulatePhoenixInput(BC250_DEVICE* Device,
                                          ULONGLONG Luid,
                                          ULONGLONG Now,
                                          const BC250_SENSOR_SNAPSHOT* Snap,
                                          const struct nagi_phx_telemetry_table* FullTable,
                                          ULONG HasFullTable,
                                          struct nagi_phx_telemetry_input* In)
{
    RtlZeroMemory(In, sizeof(*In));
    In->escape_magic = BC250_ESCAPE_MAGIC;
    In->adapter_luid = Luid;
    In->epoch = Device->StartHealth.Generation;
    In->sequence = (ULONGLONG)InterlockedIncrement64(&Device->TelemetrySequence);
    In->now_100ns = Now;
    In->vram_enabled = Device->VramEnabled ? 1 : 0;
    In->vram_length = Device->VramLength;
    In->verified_features = NAGI_PHX_FEAT_LEGION_GO_PHASE1;
    In->clock_time_100ns = Snap->ClockTime;
    if ((Snap->Valid & BC250_SENSOR_BIT(GfxMHz)) != 0u) {
        In->clock_valid_mask |= NAGI_PHX_TELEM_CLK_GFX_VALID;
        In->gfxclk_direct_mhz = Snap->GfxMHz;
    }
    if ((Snap->Valid & BC250_SENSOR_BIT(FclkMHz)) != 0u) {
        In->clock_valid_mask |= NAGI_PHX_TELEM_CLK_FCLK_VALID;
        In->fclk_direct_mhz = Snap->FclkMHz;
    }
    In->table_time_100ns = Snap->TableTime;
    In->table_stale = Snap->TableStale ? 1 : 0;
    if (HasFullTable &&
        (Snap->Valid & BC250_SENSOR_BIT(MetricsCounter)) != 0u &&
        Snap->TableTime != 0ULL &&
        !Snap->TableStale)
    {
        In->has_table = 1;
        In->table = *FullTable;
    }
}

static __declspec(noinline) NTSTATUS TelemetryDispatchPhoenix(_In_ BC250_DEVICE* Device,
                                                              _In_ const DXGKARG_ESCAPE* Escape,
                                                              unsigned int Cap)
{
    struct nagi_phx_telemetry_input in;
    BC250_SENSOR_CACHE cacheCopy;
    BC250_SENSOR_SNAPSHOT snap;
    struct nagi_phx_telemetry_table fullCopy;
    PHOENIX_KMD_STATE* state;
    ULONGLONG luid;
    ULONGLONG now;
    ULONGLONG lastAttempt = 0ULL;
    ULONG hasFullCopy = 0u;
    KIRQL irql;
    int active;

    if (!TelemetryEnterReader(Device, Escape, Cap))
        return STATUS_SUCCESS;

    if (!ExAcquireRundownProtection(&Device->PhoenixKmdRundown)) {
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_DEVICE_NOT_READY);
        return STATUS_SUCCESS;
    }

    luid = ((ULONGLONG)(ULONG)Device->StartInfo.AdapterLuid.HighPart << 32) |
           (ULONG)Device->StartInfo.AdapterLuid.LowPart;
    state = (PHOENIX_KMD_STATE*)Device->PhoenixKmd;
    if (state != NULL) {
        LONGLONG prevTicks = InterlockedCompareExchange64(&state->SmuLastSampleTicks, 0LL, 0LL);
        if (prevTicks > 0LL)
            lastAttempt = (ULONGLONG)prevTicks;
    }

    RtlZeroMemory(&cacheCopy, sizeof(cacheCopy));
    RtlZeroMemory(&fullCopy, sizeof(fullCopy));
    hasFullCopy = 0;
    if (Device->PhoenixSensors != NULL) {
        KeAcquireSpinLock(&Device->SensorLock, &irql);
        cacheCopy = Device->PhoenixSensors->Cache;
        hasFullCopy = Device->PhoenixSensors->HasFullTable;
        if (hasFullCopy)
            fullCopy = Device->PhoenixSensors->FullTable;
        KeReleaseSpinLock(&Device->SensorLock, irql);
    }

    now = KeQueryInterruptTime();
    active = Bc250SensorCopy(&cacheCopy, luid, now, &snap);
    if (!active) {
        ExReleaseRundownProtection(&Device->PhoenixKmdRundown);
        ExReleaseRundownProtection(&Device->StartHealth.Readers);
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_DEVICE_NOT_READY);
        return STATUS_SUCCESS;
    }

    if (state != NULL && Bc250PhxSensorRefreshDue(&cacheCopy, luid, 1, now, lastAttempt))
        PhoenixKmdQueueSmuSampleAsync(state);

    ExReleaseRundownProtection(&Device->PhoenixKmdRundown);
    TelemetryPopulatePhoenixInput(Device, luid, now, &snap, &fullCopy, hasFullCopy, &in);
    ExReleaseRundownProtection(&Device->StartHealth.Readers);

    if (!nagi_phx_telemetry_serialize(&in, Escape->pPrivateDriverData, Escape->PrivateDriverDataSize)) {
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, Cap, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}
#endif

NTSTATUS TelemetryEscapeDispatch(_In_ BC250_DEVICE* Device, _In_ const DXGKARG_ESCAPE* Escape)
{
    D3DDDI_ESCAPEFLAGS expectedFlags = {0};
    unsigned int cap = 0u;
    BC250_START_PROCEDURE proc;

    if (Device == NULL || Escape == NULL || Escape->pPrivateDriverData == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!nagi_telemetry_buffer_capacity(Escape->PrivateDriverDataSize, &cap))
        return STATUS_INVALID_PARAMETER;

    expectedFlags.NoAdapterSynchronization = 1;
    if (Escape->Flags.Value != expectedFlags.Value) {
        TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, cap, STATUS_INVALID_PARAMETER);
        return STATUS_SUCCESS;
    }

    proc = Bc250StartProcedureOf(Device->Profile);
    if (proc == BC250_PROCEDURE_GC_10_1_3)
        return TelemetryDispatchBc250(Device, Escape, cap);
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (proc == BC250_PROCEDURE_GC_11_0_1)
        return TelemetryDispatchPhoenix(Device, Escape, cap);
#endif

    TelemetryWriteRefused(Escape->pPrivateDriverData, Escape->PrivateDriverDataSize, cap, STATUS_NOT_SUPPORTED);
    return STATUS_NOT_SUPPORTED;
}
