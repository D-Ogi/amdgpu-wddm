/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The SMU metrics table (0.7.215, docs/design/dpm.md "Power reading"): the package power, the two rails, and the
// table's own clock and temperatures, read once a second by the DPM governor thread and published for RUN_DPM ABI 3.
//
// What lives where:
//   driver/shim/bc250_smu_metrics.c   the message list, the decode and the reader's rules (host-tested)
//   driver/kmd/smu.c                  SmuReadMetrics: the three messages, under the one SMU owner's lock
//   this file                         the page, the registry gate, the cadence, the snapshot and the log
//
// Settings, REG_DWORD under Services\bc250kmd\Parameters:
//   EnableSmuMetrics   1 (the default, and what the INF and the release installer write) reads the table. 0 sends
//                      no metrics message at all and maps nothing: the driver then behaves as 0.7.214.1 did, and
//                      RUN_DPM ABI 3 reports state OFF. Read once per start.
//   SmuMetricsLayout   diagnostic, not in the GUI or the INF. 0 (absent, the default) detects the table's layout from
//                      the firmware's DMA length and latches it after three good tables; 1 forces the stock six-core
//                      decode and 2 the eight-core one, both without the tail check. Any other value detects. Read
//                      once per start.
//
// The safety rules, each one in code:
//   - Bounded. Every message is the transport's bounded poll (20 ms, smu.c). A refusal comes back at once.
//   - Rate-limited. At most one read per BC250_SMU_METRICS_PERIOD_MS (1 s), from the governor thread only, and none
//     while a power transition holds the governor (DpmTick returns before this file is called). The escape reads
//     the published copy and sends nothing.
//   - Never a retry loop. A refusal or a timeout ends the reader for the rest of this adapter object's life, which is
//     this boot unless the device is removed (Device->SmuMetrics.Refused); three tables in a row that fail the
//     checks end it for this start. Either way the governor runs on as before, and the reading is "no reading".
//   - No new SMU writer. The messages go through the existing owner and its lock (smu.c), on their own allowlist,
//     with the arguments fixed by this page. The address messages go out once per owner start.
//   - The page. One page of the carve-out's top 2 MB (BC250_VRAM_SMU_TABLE_BELOW), outside Windows' memory segment
//     and clear of the GART table, the PSP's pages and the IP discovery table, mapped uncached for the start.
#include "bc250kmd.h"

#define SMU_METRICS_SETTING L"EnableSmuMetrics"
#define SMU_METRICS_LAYOUT_SETTING L"SmuMetricsLayout"

static const char* const g_SmuMetricsState[] = { "off", "waiting", "ok", "refused", "no table", "bad table" };
C_ASSERT(ARRAYSIZE(g_SmuMetricsState) == BC250_SMU_METRICS_STATE_COUNT);

static const char* const g_SmuMetricsLayout[] = { "auto", "stock", "8-core" };
C_ASSERT(ARRAYSIZE(g_SmuMetricsLayout) == BC250_SMU_METRICS_LAYOUT_COUNT);

static const char* StateText(ULONG State)
{
    return State < ARRAYSIZE(g_SmuMetricsState) ? g_SmuMetricsState[State] : "?";
}

static const char* LayoutText(ULONG Layout)
{
    return Layout < ARRAYSIZE(g_SmuMetricsLayout) ? g_SmuMetricsLayout[Layout] : "?";
}

static ULONGLONG NowMs(void)
{
    return KeQueryInterruptTime() / 10000ull;
}

static void Publish(BC250_SMU_METRICS* M)
{
    BC250_SMU_METRICS_SNAP snap;
    KIRQL irql;
    RtlZeroMemory(&snap, sizeof(snap));
    snap.State = M->Reader.state;
    snap.Layout = M->Reader.layout;
    snap.Reads = M->Reader.reads;
    snap.Failures = M->Reader.failures;
    snap.LastStatus = M->Reader.last_status;
    snap.LastParse = M->Reader.last_parse;
    snap.RejectedTables = M->Reader.rejected_tables;
    snap.LastReject = M->Reader.last_reject;
    snap.MarkerMask = M->Reader.marker_mask;
    snap.SpareBytes = M->Reader.spare_bytes;
    snap.HasTable = M->Reader.has_last ? TRUE : FALSE;
    // The reader's clock is NowMs; the snapshot keeps interrupt time so the escape can age it without the reader.
    snap.TableAt = M->Reader.has_last ? M->Reader.last_ok_ms * 10000ull : 0;
    snap.Table = M->Reader.last;
    KeAcquireSpinLock(&M->SnapLock, &irql);
    M->Snap = snap;
    KeReleaseSpinLock(&M->SnapLock, irql);
}

void SmuMetricsInitialize(BC250_DEVICE* Device)
{
    BC250_SMU_METRICS* m = &Device->SmuMetrics;
    RtlZeroMemory(m, sizeof(*m));
    KeInitializeSpinLock(&m->SnapLock);
    bc250_smu_metrics_reader_init(&m->Reader, 0, 0, 0, BC250_SMU_METRICS_LAYOUT_AUTO);
    m->Snap.State = BC250_SMU_METRICS_STATE_OFF;
}

void SmuMetricsStart(BC250_DEVICE* Device)
{
    BC250_SMU_METRICS* m = &Device->SmuMetrics;
    BOOLEAN refused = InterlockedCompareExchange(&m->Refused, 0, 0) != 0;
    const ULONGLONG topReserved = Bc250ResolveVramTopReserved(Device->VramTopReserved, BC250_VRAM_TOP_RESERVED);
    BOOLEAN tableOk = FALSE;
    ULONGLONG offset = 0;

    SmuMetricsStop(Device);             // a start after a start that never stopped: no mapping leaks
    m->Enabled = Device->Smu.BoardAllowed && GuardReadSetting(SMU_METRICS_SETTING, 1) != 0;
    m->LayoutSetting = Device->Smu.BoardAllowed ? GuardReadSetting(SMU_METRICS_LAYOUT_SETTING, 0) : 0;
    m->LoggedEnd = FALSE;
    m->TableMc = 0;
    m->Physical.QuadPart = 0;
    if (m->Enabled && !refused && Device->FullWddm && Device->Smu.Online && Device->VramEnabled &&
        Bc250VramTailCovers(Device->VramTopReserved, BC250_VRAM_TOP_RESERVED, BC250_VRAM_GART_BELOW) &&
        Device->VramLength > topReserved) {
        offset = Device->VramLength - BC250_VRAM_SMU_TABLE_BELOW;
        m->TableMc = Device->VramMcBase + offset;
        if (bc250_smu_metrics_table_allowed(m->TableMc, Device->VramMcBase, Device->VramLength)) {
            m->Physical.QuadPart = Device->VramPhysical.QuadPart + (LONGLONG)offset;
            m->Page = (volatile ULONG*)MmMapIoSpaceEx(m->Physical, BC250_SMU_METRICS_PAGE, PAGE_READWRITE | PAGE_NOCACHE);
            tableOk = m->Page != NULL;
        }
    }
    bc250_smu_metrics_reader_init(&m->Reader, m->Enabled, tableOk, refused, m->LayoutSetting);
    {
        ULONG logical = (ULONG)KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
        ULONG mask = bc250_cpu_mask_in_force(logical);
        ULONG activeCores = mask != 0u ? bc250_cpu_mask_cores(mask) : 0u;
        bc250_smu_metrics_reader_set_cores(&m->Reader, activeCores);
    }
    // The first read waits one period, so the start transaction and the governor's first ticks go out alone.
    m->Reader.next_ms = NowMs() + BC250_SMU_METRICS_PERIOD_MS;
    Publish(m);
    if (!Device->Smu.BoardAllowed)
        GuardLog("smu metrics: off (board provider not admitted): no metrics message is sent");
    else if (!m->Enabled)
        GuardLog("smu metrics: off (EnableSmuMetrics 0): no metrics message is sent");
    else if (refused)
        GuardLog("smu metrics: off: the firmware refused the table earlier in this boot");
    else if (!tableOk)
        GuardLog("smu metrics: no table page (full %u smu %u vram %u, mc 0x%llX): no reading", Device->FullWddm,
                 Device->Smu.Online, Device->VramEnabled, m->TableMc);
    else
        GuardLog("smu metrics: table page MC 0x%llX, physical 0x%llX, one read every %lu ms", m->TableMc,
                 (ULONGLONG)m->Physical.QuadPart, (ULONG)BC250_SMU_METRICS_PERIOD_MS);
    if (m->Enabled && m->Reader.layout_forced)
        GuardLog("smu metrics: SmuMetricsLayout %lu: %s layout forced, no tail check", m->LayoutSetting,
                 LayoutText(m->Reader.layout));
    else if (m->Enabled && m->LayoutSetting != BC250_SMU_METRICS_LAYOUT_AUTO)
        GuardLog("smu metrics: SmuMetricsLayout %lu is not 0, 1 or 2: the layout is detected", m->LayoutSetting);
}

void SmuMetricsStop(BC250_DEVICE* Device)
{
    BC250_SMU_METRICS* m = &Device->SmuMetrics;
    if (m->Page != NULL) {
        MmUnmapIoSpace((PVOID)m->Page, BC250_SMU_METRICS_PAGE);
        m->Page = NULL;
        GuardLog("smu metrics: stop after %lu tables, %lu failures, state %s, layout %s", m->Reader.reads,
                 m->Reader.failures, StateText(m->Reader.state), LayoutText(m->Reader.layout));
        if (m->Reader.clock_lost_tables != 0)
            GuardLog("smu metrics: %lu of the tables had no clock (stock table, eight cores)",
                     m->Reader.clock_lost_tables);
    }
}

void SmuMetricsSample(BC250_DEVICE* Device)
{
    BC250_SMU_METRICS* m = &Device->SmuMetrics;
    // The poison window is the larger table (bc250_smu_metrics.h): the stock firmware leaves its tail poisoned.
    UCHAR copy[BC250_SMU_METRICS_COPY_BYTES];
    ULONGLONG now = NowMs();
    ULONG layout = m->Reader.layout;
    int status, ended;

    C_ASSERT(BC250_SMU_METRICS_COPY_BYTES % 4u == 0 && BC250_SMU_METRICS_COPY_BYTES >= BC250_SMU_METRICS_BYTES);
    if (m->Page == NULL || !bc250_smu_metrics_due(&m->Reader, now)) return;
    RtlZeroMemory(copy, sizeof(copy));
    status = SmuReadMetrics(&Device->Smu, m->TableMc, m->Page, copy, sizeof(copy));
    ended = bc250_smu_metrics_record(&m->Reader, NowMs(), status, copy, sizeof(copy));
    if (ended) InterlockedExchange(&m->Refused, 1);
    Publish(m);
    if (layout != m->Reader.layout)
        GuardLog("smu metrics: %s layout latched after %lu tables in a row", LayoutText(m->Reader.layout),
                 (ULONG)BC250_SMU_METRICS_LATCH_TABLES);
    if (!m->LoggedEnd && m->Reader.state != BC250_SMU_METRICS_STATE_OK &&
        m->Reader.state != BC250_SMU_METRICS_STATE_WAITING) {
        m->LoggedEnd = TRUE;
        GuardLog("smu metrics: %s, status %d parse %lu, %lu tables: off until next %s", StateText(m->Reader.state),
                 m->Reader.last_status, m->Reader.last_parse, m->Reader.reads, ended ? "boot" : "start");
        GuardLog("smu metrics: layout %s, last tail %s, run %lu", LayoutText(m->Reader.layout),
                 LayoutText(m->Reader.last_tail), m->Reader.layout_run);
    }
}

static BC250_SMU_METRICS_SNAP Snapshot(BC250_DEVICE* Device)
{
    BC250_SMU_METRICS* m = &Device->SmuMetrics;
    BC250_SMU_METRICS_SNAP snap;
    KIRQL irql;
    KeAcquireSpinLock(&m->SnapLock, &irql);
    snap = m->Snap;
    KeReleaseSpinLock(&m->SnapLock, irql);
    return snap;
}

static BOOLEAN FillSnapshot(BC250_SMU_METRICS_SNAP snap, BC250_DPM_METRICS* Out)
{
    ULONGLONG now = KeQueryInterruptTime(), age;
    RtlZeroMemory(Out, sizeof(*Out));
    Out->MetricsState = snap.State;
    Out->MetricsReads = snap.Reads;
    Out->MetricsFailures = snap.Failures;
    if (!snap.HasTable) return FALSE;
    age = now > snap.TableAt ? (now - snap.TableAt) / 10000ull : 0;
    Out->MetricsAgeMs = age > MAXULONG ? MAXULONG : (ULONG)age;
    Out->SocketPowerMw = snap.Table.socket_mw;
    Out->SocketPowerAvgMw = snap.Table.socket_avg_mw;
    Out->GfxPowerMw = snap.Table.gfx_mw;
    Out->SocPowerMw = snap.Table.soc_mw;
    Out->GfxMv = snap.Table.gfx_mv;
    Out->SocMv = snap.Table.soc_mv;
    Out->GfxMHz = snap.Table.gfx_mhz;
    Out->GfxTemperatureCc = snap.Table.gfx_cc;
    Out->SocTemperatureCc = snap.Table.soc_cc;
    Out->ThrottlerStatus = snap.Table.throttler;
    return snap.State == BC250_SMU_METRICS_STATE_OK && now >= snap.TableAt && age <= BC250_SMU_METRICS_FRESH_MS;
}

BOOLEAN SmuMetricsFill(BC250_DEVICE* Device, BC250_DPM_METRICS* Out)
{
    return FillSnapshot(Snapshot(Device), Out);
}

void SmuMetricsReadSnap(BC250_DEVICE* Device, _Out_ BC250_SMU_METRICS_SNAP* Out)
{
    *Out = Snapshot(Device);
}

BOOLEAN SmuMetricsFillEx(BC250_DEVICE* Device, BC250_DPM_METRICS* Out,
                         _Out_opt_ ULONG* CpuC0Permille, _Out_opt_ BOOLEAN* CpuC0Valid)
{
    BC250_SMU_METRICS_SNAP snap = Snapshot(Device);
    BOOLEAN fresh = FillSnapshot(snap, Out);
    if (CpuC0Permille != NULL) *CpuC0Permille = (fresh && snap.Table.cpu_c0_valid) ? snap.Table.cpu_c0_permille : 0u;
    if (CpuC0Valid != NULL) *CpuC0Valid = (fresh && snap.Table.cpu_c0_valid) ? TRUE : FALSE;
    return fresh;
}

void SmuMetricsLogLine(BC250_DEVICE* Device, _In_z_ const char* What)
{
    BC250_DPM_METRICS x;
    BC250_SMU_METRICS_SNAP snap = Snapshot(Device);
    BOOLEAN fresh = FillSnapshot(snap, &x);
    if (x.MetricsState == BC250_SMU_METRICS_STATE_OFF) return;
    if (!fresh) {
        GuardLog("smu metrics: %s no fresh table s%lu fail%lu reject %lu why %lu sp%08X m67 %X", What,
                 x.MetricsState, x.MetricsFailures, snap.RejectedTables,
                 snap.LastReject, snap.SpareBytes, snap.MarkerMask);
        return;
    }
    // Two lines: one would pass the log ring's 160 bytes at its worst case (tools/quality/guardlog_width.py).
    // Raw mW leaves room for quality diagnostics without adding a periodic line (BD-097).
    GuardLog("smu metrics: %s mW p%lu a%lu g%lu s%lu reject %lu why %lu sp%08X m67 %X", What,
             x.SocketPowerMw, x.SocketPowerAvgMw, x.GfxPowerMw, x.SocPowerMw,
             snap.RejectedTables, snap.LastReject, snap.SpareBytes, snap.MarkerMask);
    GuardLog("smu metrics: %s gfx %lu mV %lu MHz %lu.%lu C soc %lu mV %lu.%lu C thr %lX", What, x.GfxMv, x.GfxMHz,
             x.GfxTemperatureCc / 100, x.GfxTemperatureCc % 100 / 10, x.SocMv, x.SocTemperatureCc / 100,
             x.SocTemperatureCc % 100 / 10, x.ThrottlerStatus);
}
