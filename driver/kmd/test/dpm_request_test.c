/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the two requests that read and tune the governor (BC250_ESCAPE_RUN_DPM and RUN_DPM_TUNE).
 * run_dpm_request.ps1 takes the requests out of dpm.c and the snapshot out of dpm.h.
 *
 * Tools of four generations send these requests, each with its own layout, and the driver gets a buffer of exactly
 * that many bytes. So every request here lies in front of bytes that are not the caller's, and Ask() sends it twice
 * with other bytes there. The answer must be the same, and those bytes must stay as they were.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "bc250_clock.h"
#include "bc250_dpm.h"
#include "bc250kmd_escape.h"
#include "start_mark.h"

typedef LONG NTSTATUS;
typedef ULONG KIRQL;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#pragma warning(disable : 4201)     /* the unnamed bit fields of the display header */
typedef union { struct { UINT HardwareAccess : 1, DeviceStatusQuery : 1, ChangeFrameLatency : 1, NoAdapterSynchronization : 1; }; UINT Value; } D3DDDI_ESCAPEFLAGS;
#include "dpm-snapshot.inc"

typedef struct {
    struct bc250_dpm_tune Tune;
    ULONG TuneSerial;
    struct { ULONG mode, max_level; } Decision;
    BC250_DPM_SNAP Snap;
    BOOLEAN Created, GaveUp;
    BC250_START_MARK Mark;
    ULONGLONG Generation;
    int SnapLock;
} BC250_DPM_STATE;
typedef struct {
    BC250_DPM_STATE Dpm;
    struct { int Readers; } StartHealth;
    ULONGLONG Ready;                /* the start that health calls ready, 0 for none */
    BC250_DPM_METRICS Metrics;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* The locks count, and each one may be taken only when it is free. */
static struct { int Lock, Spin, Readers; BOOLEAN Removed; ULONG Taken, Lines; } host;
static void Take(int *lock) { CHECK((*lock)++ == 0); host.Taken++; }
static void Give(int *lock) { CHECK(--*lock == 0); }
static void Line(void) { CHECK(host.Spin == 0); host.Lines++; }
static BOOLEAN Enter(void) { if (host.Removed) return FALSE; Take(&host.Readers); return TRUE; }
#define DpmLock(s) ((void)(s), Take(&host.Lock))
#define DpmUnlock(s) ((void)(s), Give(&host.Lock))
#define KeAcquireSpinLock(lock, irql) ((void)(lock), *(irql) = 0, Take(&host.Spin))
#define KeReleaseSpinLock(lock, irql) ((void)(lock), (void)(irql), Give(&host.Spin))
#define ExAcquireRundownProtection(rundown) ((void)(rundown), Enter())
#define ExReleaseRundownProtection(rundown) ((void)(rundown), Give(&host.Readers))
#define GuardLog(...) (Line(), (void)(0, __VA_ARGS__))

static BOOLEAN StartHealthIsReady(const BC250_DEVICE *d, ULONGLONG *ready)
{
    CHECK(host.Readers == 1 && host.Spin == 0);
    *ready = d->Ready;
    return d->Ready != 0;
}

static NTSTATUS DpmConfirm(BC250_DEVICE *d, const char *why)
{
    CHECK(host.Readers == 1 && host.Spin == 0 && strcmp(why, "escape") == 0);
    d->Dpm.Mark = BC250_START_MARK_CONFIRMED;
    return STATUS_SUCCESS;
}

static BOOLEAN SmuMetricsFill(const BC250_DEVICE *d, BC250_DPM_METRICS *out)
{
    CHECK(host.Readers == 1 && host.Spin == 0);
    *out = d->Metrics;
    return d->Metrics.MetricsState == BC250_DPM_METRICS_OK;
}

#include "dpm-request.inc"

#define SOFTWARE 8u                 /* {NoAdapterSynchronization} */
#define GENERATION 7u
static BC250_DEVICE device;
union request { BC250_ESCAPE_DPM_V4 State; BC250_ESCAPE_DPM_TUNE Tune; ULONG Word[96]; };
C_ASSERT(sizeof(BC250_ESCAPE_DPM_V4) + 64 <= sizeof(union request));

/* Sends the request, which the reply then replaces. */
static void Ask(union request *r, ULONG size, BOOLEAN admin, ULONG flags)
{
    const BC250_DEVICE before = device;
    const ULONG first = size / sizeof(ULONG);
    BC250_DEVICE after[2];
    union request answer[2];
    ULONG pass, i, moved = 0;

    for (pass = 0; pass < 2; pass++) {
        const ULONG foreign = pass == 0 ? 0xA5A5A5A5u : 1u;

        device = before;
        host.Taken = host.Lines = 0;
        answer[pass] = *r;
        for (i = first; i < ARRAYSIZE(r->Word); i++) answer[pass].Word[i] = foreign;
        if (r->Tune.Command == BC250_ESCAPE_RUN_DPM_TUNE) DpmTuneRequest(&device, &answer[pass].Tune, size, admin, flags);
        else DpmRequest(&device, &answer[pass].State.Ex.Dpm, size, admin, flags);
        for (i = first; i < ARRAYSIZE(r->Word); i++) moved += answer[pass].Word[i] != foreign;
        after[pass] = device;
        CHECK(host.Lock == 0 && host.Spin == 0 && host.Readers == 0);
    }
    CHECK(moved == 0);
    CHECK(memcmp(&answer[0], &answer[1], size) == 0);
    CHECK(memcmp(&after[0], &after[1], sizeof(device)) == 0);
    memset(r, 0, sizeof(*r));
    memcpy(r, &answer[0], size);
}

/* A running start with another value in every field of the snapshot. */
static void Prepare(void)
{
    ULONG i;

    memset(&device, 0, sizeof(device));
    for (i = 0; i < sizeof(device.Dpm.Snap) / sizeof(ULONG); i++) ((ULONG*)&device.Dpm.Snap)[i] = 0x10000 + i;
    for (i = 0; i < sizeof(device.Metrics) / sizeof(ULONG); i++) ((ULONG*)&device.Metrics)[i] = 0x20000 + i;
    device.Metrics.MetricsState = BC250_DPM_METRICS_OK;
    device.Dpm.Snap.Flags = BC250_DPM_FLAG_RUNNING | BC250_DPM_FLAG_GOVERNING | BC250_DPM_FLAG_PENDING;
    device.Dpm.Mark = BC250_START_MARK_PENDING;
    device.Dpm.Created = TRUE;
    device.Dpm.Decision.mode = BC250_DPM_MODE_DPM;
    device.Dpm.Decision.max_level = BC250_DPM_TOP_LEVEL;
    device.Dpm.Generation = device.Ready = GENERATION;
    bc250_dpm_tune_default(&device.Dpm.Tune);
    device.Dpm.TuneSerial = device.Dpm.Snap.TuneApplied = 41;
}

/* ---- RUN_DPM */

static const ULONG stateSize[] = { 0, 160, 192, 248, 264 }, tuneSize[] = { 0, 120, 152, 184, 200 };
static const ULONG versions[] = { 0, 1, 2, 3, 4, 5, 0xFFFFFFFFu };
#define STATE_1(X) X(Flags) X(Mode) X(Requested) X(Reason) X(Throttle) X(MaxMHz) X(CapMHz) X(TargetMHz) X(WantMHz) \
    X(CurrentMHz) X(CurrentMv) X(ObservedMHz) X(ObservedVid) X(TemperatureMc) X(BusyPermille) X(BusyAvgPermille) \
    X(SubmitBusyPermille) X(SdmaBusyPermille) X(Raises) X(Lowers) X(ThermalEvents) X(Errors) X(Resyncs) X(Ticks) \
    X(BusyTime100ns) X(UptimeMs)
#define STATE_2(X) X(IdleMHz) X(IdleHoldMs) X(IdleBusyPermille) X(IdleEntries) X(IdleExits) X(IdleRefusals) X(IdleMs)
#define STATE_4(X) X(PowerCapW) X(PowerCapMHz) X(PowerSteps) X(PowerReleases)

static union request StateRequest(ULONG version, ULONG op)
{
    union request r;

    memset(&r, 0x5A, sizeof(r));    /* the driver replaces every output, whatever the caller had there */
    r.State.Ex.Dpm.Magic = BC250_ESCAPE_MAGIC;
    r.State.Ex.Dpm.Command = BC250_ESCAPE_RUN_DPM;
    r.State.Ex.Dpm.AbiVersion = version;
    r.State.Ex.Dpm.Op = op;
    r.State.Ex.Dpm.ExpectedGeneration = GENERATION;
    r.State.Ex.Dpm.SubmitBusyPermille = r.State.Ex.Dpm.SdmaBusyPermille = 0;
    return r;
}

/* The whole reply, byte for byte: the request's own words, the verdict, and the snapshot unless it was refused at once. */
static void CheckState(union request r, ULONG size, BOOLEAN admin, ULONG flags, ULONG status, NTSTATUS verdict, BOOLEAN answered)
{
    const BC250_ESCAPE_DPM in = r.State.Ex.Dpm;
    const BC250_DPM_SNAP *snap = &device.Dpm.Snap;
    union request want;
    BC250_ESCAPE_DPM *w = &want.State.Ex.Dpm;

    Ask(&r, size, admin, flags);
    memset(&want, 0, sizeof(want));
#define COPY(f) w->f = snap->f;
#define COPY4(f) want.State.f = snap->f;
    if (answered) {
        STATE_1(COPY) STATE_2(COPY) STATE_4(COPY4)
        w->Generation = device.Dpm.Generation;      /* the start that the gates compare with */
        want.State.Ex.Metrics = device.Metrics;
        if (size >= 248 && device.Metrics.MetricsState == BC250_DPM_METRICS_OK) w->Flags |= BC250_DPM_FLAG_POWER;
    } else {
        w->SubmitBusyPermille = in.SubmitBusyPermille;
        w->SdmaBusyPermille = in.SdmaBusyPermille;
    }
    w->Magic = in.Magic;
    w->Command = in.Command;
    w->Status = status;
    w->Version = BC250_KMD_VERSION;
    w->NtStatus = (ULONG)verdict;
    w->AbiVersion = in.AbiVersion;
    w->Op = in.Op;
    w->ExpectedGeneration = in.ExpectedGeneration;
    if (!answered) CHECK(host.Taken == 0);
    /* A pair of version and size that nobody has gets the first layout's part of the reply. */
    if (in.AbiVersion < 1 || in.AbiVersion > 4 || stateSize[in.AbiVersion] != size) size = 160;
    CHECK(memcmp(&r, &want, size) == 0);
}

static void TestState(void)
{
    const ULONG done = BC250_ESCAPE_STATUS_DONE, refused = BC250_ESCAPE_STATUS_REFUSED;
    union request r;
    ULONG v, s, flags;

    for (v = 0; v < ARRAYSIZE(versions); v++)
        for (s = 1; s < ARRAYSIZE(stateSize); s++) {
            const BOOLEAN own = v == s;

            for (flags = 0; flags < 32; flags++) {
                const BOOLEAN ok = own && flags == SOFTWARE;

                Prepare();
                CheckState(StateRequest(versions[v], BC250_DPM_OP_READ), stateSize[s], FALSE, flags,
                           ok ? done : refused, ok ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER, ok);
            }
            if (!own) continue;
            Prepare();
            CheckState(StateRequest(v, 2), stateSize[s], TRUE, SOFTWARE, refused, STATUS_INVALID_PARAMETER, FALSE);
            r = StateRequest(v, BC250_DPM_OP_READ);
            r.State.Ex.Dpm.SubmitBusyPermille = 1;
            CheckState(r, stateSize[s], TRUE, SOFTWARE, refused, STATUS_INVALID_PARAMETER, FALSE);
            r = StateRequest(v, BC250_DPM_OP_READ);
            r.State.Ex.Dpm.SdmaBusyPermille = 1;
            CheckState(r, stateSize[s], TRUE, SOFTWARE, refused, STATUS_INVALID_PARAMETER, FALSE);
            host.Removed = TRUE;
            CheckState(StateRequest(v, BC250_DPM_OP_READ), stateSize[s], TRUE, SOFTWARE, refused, STATUS_DELETE_PENDING, FALSE);
            host.Removed = FALSE;
            device.Metrics.MetricsState = BC250_DPM_METRICS_WAITING;
            CheckState(StateRequest(v, BC250_DPM_OP_READ), stateSize[s], FALSE, SOFTWARE, done, STATUS_SUCCESS, TRUE);
        }
}

static void TestConfirm(void)
{
    const ULONG refused = BC250_ESCAPE_STATUS_REFUSED;
    union request r;
    ULONG v;

    for (v = 1; v <= 4; v++) {
        Prepare();
        CheckState(StateRequest(v, BC250_DPM_OP_CONFIRM), stateSize[v], FALSE, SOFTWARE, BC250_ESCAPE_STATUS_NOT_ADMIN,
                   STATUS_ACCESS_DENIED, FALSE);
        r = StateRequest(v, BC250_DPM_OP_CONFIRM);
        r.State.Ex.Dpm.ExpectedGeneration = GENERATION - 1;     /* a restart came between the read and the confirmation */
        CheckState(r, stateSize[v], TRUE, SOFTWARE, refused, STATUS_RETRY, TRUE);
        device.Ready = 0;
        CheckState(StateRequest(v, BC250_DPM_OP_CONFIRM), stateSize[v], TRUE, SOFTWARE, refused, STATUS_DEVICE_NOT_READY, TRUE);
        device.Ready = GENERATION - 1;                          /* the start before this one was healthy */
        CheckState(StateRequest(v, BC250_DPM_OP_CONFIRM), stateSize[v], TRUE, SOFTWARE, refused, STATUS_DEVICE_NOT_READY, TRUE);
        CHECK(device.Dpm.Mark == BC250_START_MARK_PENDING);
        device.Ready = GENERATION;
        CheckState(StateRequest(v, BC250_DPM_OP_CONFIRM), stateSize[v], TRUE, SOFTWARE, BC250_ESCAPE_STATUS_DONE,
                   STATUS_SUCCESS, TRUE);
        /* The reply already says it, without a tick of the governor. */
        CHECK((device.Dpm.Snap.Flags & (BC250_DPM_FLAG_PENDING | BC250_DPM_FLAG_CONFIRMED)) == BC250_DPM_FLAG_CONFIRMED);
    }
}

/* ---- RUN_DPM_TUNE */

static union request TuneRequest(ULONG version, ULONG op)
{
    union request r;

    memset(&r, 0x5A, sizeof(r));
    r.Tune.Magic = BC250_ESCAPE_MAGIC;
    r.Tune.Command = BC250_ESCAPE_RUN_DPM_TUNE;
    r.Tune.AbiVersion = version;
    r.Tune.Op = op;
    r.Tune.ExpectedGeneration = GENERATION;
    r.Tune.UpPermille = 950;        /* every value here differs from its default */
    r.Tune.TargetPermille = 750;
    r.Tune.DownPermille = 500;
    r.Tune.DownHoldMs = 500;
    r.Tune.FloorMHz = 1500;
    r.Tune.HotStepMs = 500;
    r.Tune.SoftReleaseDeltaMc = 3500;
    r.Tune.SoftReleaseStepMs = 4000;
    r.Tune.ZoneDeltaMc = 0;         /* no soft zone */
    r.Tune.ZoneStepMs = 500;
    r.Tune.ZoneLeadMs = 5000;
    r.Tune.PowerCapW = 90;
    memset(r.Tune.Reserved, 0, sizeof(r.Tune.Reserved));
    memset(r.Tune.Reserved2, 0, sizeof(r.Tune.Reserved2));
    r.Tune.Reserved3 = r.Tune.Reserved4 = 0;
    return r;
}

/* What the driver stores when it takes the operation of TuneRequest. */
static void Asked(struct bc250_dpm_tune *t, ULONG version, ULONG op)
{
    if (op == BC250_DPM_TUNE_OP_THRESHOLDS) {
        t->up_permille = 950; t->target_permille = 750; t->down_permille = 500; t->down_hold_ms = 500;
    } else if (op == BC250_DPM_TUNE_OP_FLOOR) {
        t->floor_level = (unsigned int)bc250_dpm_level_of(1500);
    } else if (op == BC250_DPM_TUNE_OP_THERMAL) {
        t->hot_step_ms = 500; t->soft_delta_mc = 3500; t->soft_step_ms = 4000;
        /* A tool from before the soft zone does not know it, so it must not switch it off. */
        if (version >= 3) { t->zone_delta_mc = 0; t->zone_step_ms = 500; t->zone_lead_ms = 5000; }
    } else if (op == BC250_DPM_TUNE_OP_POWER_CAP) {
        t->power_cap_w = 90;
    } else if (op == BC250_DPM_TUNE_OP_RESET) {
        bc250_dpm_tune_default(t);
    }
}

static BOOLEAN Same(const struct bc250_dpm_tune *a, const struct bc250_dpm_tune *b) { return memcmp(a, b, sizeof(*a)) == 0; }

/* The words of the request that the reply repeats, and its verdict. */
static void CheckVerdict(const union request *in, const union request *out, ULONG status, NTSTATUS verdict, ULONG error)
{
    CHECK(out->Tune.Magic == in->Tune.Magic && out->Tune.Command == in->Tune.Command && out->Tune.Op == in->Tune.Op);
    CHECK(out->Tune.AbiVersion == in->Tune.AbiVersion && out->Tune.ExpectedGeneration == in->Tune.ExpectedGeneration);
    CHECK(out->Tune.Version == BC250_KMD_VERSION);
    CHECK(out->Tune.Status == status && out->Tune.NtStatus == (ULONG)verdict && out->Tune.Error == error);
}

/* The rest of an answer: what is stored now, the defaults, and this start. The fields that the caller does not have are
 * zero after Ask(), and so they are here. */
static void CheckAnswer(const BC250_ESCAPE_DPM_TUNE *r, ULONG version)
{
    static const ULONG known[] = { 0, 15, 31, 127, 255 };       /* the flags of each layout */
    const struct bc250_dpm_tune *t = &device.Dpm.Tune;
    const BC250_DPM_SNAP *snap = &device.Dpm.Snap;
    struct bc250_dpm_tune d;
    ULONG flags = 0;

    bc250_dpm_tune_default(&d);
    if (snap->Flags & BC250_DPM_FLAG_GOVERNING) flags |= 1;
    if (t->up_permille != d.up_permille || t->target_permille != d.target_permille ||
        t->down_permille != d.down_permille || t->down_hold_ms != d.down_hold_ms) flags |= 2;
    if (t->floor_level != d.floor_level) flags |= 4;
    if (snap->TuneApplied == device.Dpm.TuneSerial) flags |= 8;
    if (t->hot_step_ms != d.hot_step_ms || t->soft_delta_mc != d.soft_delta_mc || t->soft_step_ms != d.soft_step_ms) flags |= 16;
    if (t->zone_delta_mc != d.zone_delta_mc || t->zone_step_ms != d.zone_step_ms || t->zone_lead_ms != d.zone_lead_ms) flags |= 32;
    if (t->zone_delta_mc == 0) flags |= 64;
    if (t->power_cap_w != 0) flags |= 128;
    CHECK(r->Flags == (flags & known[version]));
    CHECK(r->UpPermille == t->up_permille && r->TargetPermille == t->target_permille);
    CHECK(r->DownPermille == t->down_permille && r->DownHoldMs == t->down_hold_ms);
    CHECK(r->FloorMHz == (t->floor_level == d.floor_level ? 0u : 1500u));
    CHECK(r->DefaultUpPermille == d.up_permille && r->DefaultTargetPermille == d.target_permille);
    CHECK(r->DefaultDownPermille == d.down_permille && r->DefaultDownHoldMs == d.down_hold_ms);
    CHECK(r->Serial == device.Dpm.TuneSerial && r->Applied == snap->TuneApplied && r->FloorTicks == snap->FloorTicks);
    CHECK(r->Mode == snap->Mode && r->MaxMHz == snap->MaxMHz && r->Generation == device.Dpm.Generation);
#define HAS(abi, value) (version >= (abi) ? (ULONG)(value) : 0)
    CHECK(r->HotStepMs == HAS(2, t->hot_step_ms) && r->DefaultHotStepMs == HAS(2, d.hot_step_ms));
    CHECK(r->SoftReleaseDeltaMc == HAS(2, t->soft_delta_mc) && r->DefaultSoftReleaseDeltaMc == HAS(2, d.soft_delta_mc));
    CHECK(r->SoftReleaseStepMs == HAS(2, t->soft_step_ms) && r->DefaultSoftReleaseStepMs == HAS(2, d.soft_step_ms));
    CHECK(r->ZoneDeltaMc == HAS(3, t->zone_delta_mc) && r->DefaultZoneDeltaMc == HAS(3, d.zone_delta_mc));
    CHECK(r->ZoneStepMs == HAS(3, t->zone_step_ms) && r->DefaultZoneStepMs == HAS(3, d.zone_step_ms));
    CHECK(r->ZoneLeadMs == HAS(3, t->zone_lead_ms) && r->DefaultZoneLeadMs == HAS(3, d.zone_lead_ms));
    CHECK(r->ZoneSlopeMs == HAS(3, BC250_DPM_ZONE_SLOPE_MS));
    CHECK(r->PowerCapW == HAS(4, t->power_cap_w) && r->DefaultPowerCapW == HAS(4, d.power_cap_w));
    CHECK(r->PowerCapMHz == HAS(4, snap->PowerCapMHz));
}

/* A request that the driver refuses before it looks at the governor: no lock, no change, and a reply that holds the
 * words of the request and the verdict, and zeros in every other word. */
static void CheckRefused(union request r, ULONG size, BOOLEAN admin, ULONG flags, ULONG status, NTSTATUS verdict)
{
    const BC250_DEVICE before = device;
    const union request in = r;
    union request want;

    Ask(&r, size, admin, flags);
    memset(&want, 0, sizeof(want));
#define WORD(f) want.Tune.f = in.Tune.f;
    WORD(Magic) WORD(Command) WORD(AbiVersion) WORD(Op) WORD(ExpectedGeneration) WORD(Reserved[0]) WORD(Reserved[1])
    WORD(Reserved2[0]) WORD(Reserved2[1]) WORD(Reserved3) WORD(Reserved4)
#undef WORD
    want.Tune.Status = status;
    want.Tune.Version = BC250_KMD_VERSION;
    want.Tune.NtStatus = (ULONG)verdict;
    CHECK(host.Taken == 0 && host.Lines == 0 && memcmp(&before, &device, sizeof(device)) == 0);
    /* A pair of version and size that nobody has gets the first layout's part of the reply. */
    if (in.Tune.AbiVersion < 1 || in.Tune.AbiVersion > 4 || tuneSize[in.Tune.AbiVersion] != size) size = tuneSize[1];
    CHECK(memcmp(&r, &want, size) == 0);
}

/* One operation on a stored tune. The driver takes it, or it leaves everything as it was and says why. */
static void CheckWrite(union request r, BOOLEAN admin, NTSTATUS verdict, ULONG error)
{
    const ULONG version = r.Tune.AbiVersion, op = r.Tune.Op, serial = device.Dpm.TuneSerial;
    const union request in = r;
    struct bc250_dpm_tune want = device.Dpm.Tune;
    BOOLEAN change;

    if (NT_SUCCESS(verdict)) Asked(&want, version, op);
    change = !Same(&want, &device.Dpm.Tune);
    Ask(&r, tuneSize[version], admin, SOFTWARE);
    CheckVerdict(&in, &r, NT_SUCCESS(verdict) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED, verdict, error);
    CHECK(Same(&want, &device.Dpm.Tune) && device.Dpm.TuneSerial == serial + change);
    CHECK((host.Lines != 0) == (change || !NT_SUCCESS(verdict)));       /* the log has every change and every refusal */
    CheckAnswer(&r.Tune, version);
}

static void TestTuneAdmission(void)
{
    const ULONG refused = BC250_ESCAPE_STATUS_REFUSED;
    ULONG v, s, op, flags, i;

    for (v = 0; v < ARRAYSIZE(versions); v++)
        for (s = 1; s < ARRAYSIZE(tuneSize); s++)
            for (op = 0; op < 7; op++)
                for (flags = 0; flags < 32; flags++) {
                    static const ULONG last[] = { 0, 3, 4, 4, 5 };      /* the last operation of each layout */

                    Prepare();
                    if (v != s || op > last[s] || flags != SOFTWARE)
                        CheckRefused(TuneRequest(versions[v], op), tuneSize[s], TRUE, flags, refused, STATUS_INVALID_PARAMETER);
                    else if (op != BC250_DPM_TUNE_OP_READ)
                        CheckRefused(TuneRequest(v, op), tuneSize[s], FALSE, flags, BC250_ESCAPE_STATUS_NOT_ADMIN, STATUS_ACCESS_DENIED);
                }
    for (v = 1; v <= 4; v++) {
        static const size_t reserved[] = { offsetof(BC250_ESCAPE_DPM_TUNE, Reserved[0]), offsetof(BC250_ESCAPE_DPM_TUNE, Reserved[1]),
            offsetof(BC250_ESCAPE_DPM_TUNE, Reserved2[0]), offsetof(BC250_ESCAPE_DPM_TUNE, Reserved2[1]),
            offsetof(BC250_ESCAPE_DPM_TUNE, Reserved3), offsetof(BC250_ESCAPE_DPM_TUNE, Reserved4) };

        Prepare();
        for (i = 0; i < ARRAYSIZE(reserved); i++) {
            union request r = TuneRequest(v, BC250_DPM_TUNE_OP_READ);

            if (reserved[i] >= tuneSize[v]) continue;
            r.Word[reserved[i] / sizeof(ULONG)] = 1;
            CheckRefused(r, tuneSize[v], TRUE, SOFTWARE, refused, STATUS_INVALID_PARAMETER);
        }
        host.Removed = TRUE;
        CheckRefused(TuneRequest(v, BC250_DPM_TUNE_OP_READ), tuneSize[v], TRUE, SOFTWARE, refused, STATUS_DELETE_PENDING);
        host.Removed = FALSE;
    }
}

static void TestTuneWrites(void)
{
    ULONG v, op, first;
    union request r;

    for (v = 1; v <= 4; v++) {
        Prepare();
        CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_READ), FALSE, STATUS_SUCCESS, 0);
        /* Each operation after each other one: it changes its own part, and a second time it changes nothing. */
        for (first = 1; first <= 5; first++)
            for (op = 1; op <= (v == 1 ? 3u : v == 4 ? 5u : 4u); op++) {
                Prepare();
                CheckWrite(TuneRequest(4, first), TRUE, STATUS_SUCCESS, 0);
                CheckWrite(TuneRequest(v, op), TRUE, STATUS_SUCCESS, 0);
                CheckWrite(TuneRequest(v, op), TRUE, STATUS_SUCCESS, 0);
                CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_READ), FALSE, STATUS_SUCCESS, 0);
            }
        /* The values of an earlier start, and a governor that does not run. Only a reset is possible then. */
        r = TuneRequest(v, BC250_DPM_TUNE_OP_RESET);
        r.Tune.ExpectedGeneration = GENERATION - 1;
        CheckWrite(r, TRUE, STATUS_RETRY, 0);
        for (first = 0; first < 3; first++) {
            Prepare();
            CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_THRESHOLDS), TRUE, STATUS_SUCCESS, 0);
            if (first == 0) device.Dpm.GaveUp = TRUE;
            else if (first == 1) device.Dpm.Created = FALSE;
            else device.Dpm.Decision.mode = BC250_DPM_MODE_DPM + 1;
            CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_FLOOR), TRUE, STATUS_INVALID_DEVICE_STATE, 0);
            CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_RESET), TRUE, STATUS_SUCCESS, 0);
        }
        /* A value outside the rules is refused with its reason. */
        Prepare();
        r = TuneRequest(v, BC250_DPM_TUNE_OP_FLOOR);
        r.Tune.FloorMHz = 1501;     /* no clock of the table */
        CheckWrite(r, TRUE, STATUS_INVALID_PARAMETER, BC250_DPM_TUNE_FLOOR);
        r.Tune.FloorMHz = 800;      /* a clock that is for the thermal limit only */
        CheckWrite(r, TRUE, STATUS_INVALID_PARAMETER, BC250_DPM_TUNE_FLOOR);
        r = TuneRequest(v, BC250_DPM_TUNE_OP_THRESHOLDS);
        r.Tune.DownPermille = r.Tune.UpPermille;
        CheckWrite(r, TRUE, STATUS_INVALID_PARAMETER, BC250_DPM_TUNE_ORDER);
        /* Zero is the way to take the floor away. */
        CheckWrite(TuneRequest(v, BC250_DPM_TUNE_OP_FLOOR), TRUE, STATUS_SUCCESS, 0);
        r = TuneRequest(v, BC250_DPM_TUNE_OP_FLOOR);
        r.Tune.FloorMHz = 0;
        Ask(&r, tuneSize[v], TRUE, SOFTWARE);
        CHECK(r.Tune.Status == BC250_ESCAPE_STATUS_DONE && r.Tune.FloorMHz == 0 && !(r.Tune.Flags & BC250_DPM_TUNE_FLAG_FLOOR));
        CHECK(device.Dpm.Tune.floor_level == BC250_DPM_FLOOR_LEVEL);
    }
}

int main(void)
{
    TestState();
    TestConfirm();
    TestTuneAdmission();
    TestTuneWrites();
    printf("dpm_request_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
