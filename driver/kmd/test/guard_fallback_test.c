/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the automatic fallbacks on a disk that fails. A start of a mode that never became healthy (40 compute
 * units, or the clock governor) leaves its pending mark. The next start stores the safe mode and removes the mark.
 * run_guard_fallback.ps1 takes both PersistFallback functions out of cumode.c and dpm.c (guard-fallback.inc), and the
 * start after them is decided by the real policies of the shim. The rule under test: whichever write fails, that start
 * does not try the mode again unasked.
 *
 * A start that runs can fall back too: 40 compute units that did not hold (CuModeFinish), or a clock that the SMU
 * refuses again and again (DpmGiveUp). It goes on afterwards, so it can become healthy and it can end clean. Neither
 * may take away the mark that the fallback left for the next start.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bc250_cu_mode.h"
#include "bc250_dpm.h"
#include "bc250kmd_escape.h"
#include "dpm_curve_mark.h"
#include "start_mark.h"

typedef LONG NTSTATUS;
typedef ULONG KIRQL;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define GuardLog(...) ((void)(0, __VA_ARGS__))
#define KeAcquireSpinLock(lock, irql) ((void)(lock), *(irql) = 0)
#define KeReleaseSpinLock(lock, irql) ((void)(lock), (void)(irql))
#define KeWaitForSingleObject(object, reason, mode, alertable, timeout) ((void)(object))
#define KeReleaseMutex(mutex, wait) ((void)(mutex))
#define ExAcquireFastMutex(mutex) ((void)(mutex))
#define ExReleaseFastMutex(mutex) ((void)(mutex))
#define DpmLock(s) ((void)(s))
#define DpmUnlock(s) ((void)(s))
#define CuLock(s) ((void)(s))
#define CuUnlock(s) ((void)(s))
#define StoreStockRecord(hw) ((void)(hw))
#define bc250_board_supported(provider) ((void)(provider), 1)
#define bc250_dpm_ss_reset_cpu_cap(ss) ((void)(ss))
#define BC250_CU_UNLOCK_NONE 0
#define BC250_DPM_ERROR_LIMIT 5     /* only the log names it here */

/* The state of a start, as far as these functions use it. */
typedef struct { ULONG Unused; } DPM_TICK;
typedef struct {
    struct bc250_dpm_curve_state Curve;
    struct bc250_dpm_decision Decision;
    struct bc250_dpm_governor Gov;
    struct bc250_dpm_session Session;
    struct { ULONG Flags; } Snap;
    BC250_START_MARK Mark, CurveMark;
    BOOLEAN WideUv, SsOn, GaveUp;
    ULONG ErrorsInRow;
    volatile LONG PowerCapActiveW;
    int Ss, TickLock;
    KSPIN_LOCK SnapLock;
} BC250_DPM_STATE;
typedef struct {
    struct bc250_cu_mode_hw Hw;
    struct bc250_cu_decision Decision;
    struct bc250_cu_info Info;
    BC250_START_MARK Mark;
    BOOLEAN Installed, Valid;
    ULONG Applied, Reason;
    KSPIN_LOCK SnapLock;
} BC250_CU_MODE_STATE;
typedef struct {
    BC250_DPM_STATE Dpm;
    BC250_CU_MODE_STATE CuMode;
    struct { volatile LONG WideUv, GovernorActive; } Smu;
    const struct { int CuUnlockPolicy; } *Profile;
    volatile LONG BoardMemoryProviderId;
    int GartLock;
} BC250_DEVICE;

static BOOLEAN DpmApply(BC250_DEVICE *device, BC250_DPM_STATE *s, DPM_TICK *t, ULONG level, const char *why)
{
    (void)device; (void)t; (void)why;
    s->Gov.level = level;
    return TRUE;
}

/* The state store. The writes From..Until fail, counted from 1. Applies: the value changes all the same, as when only
 * the flush to the disk fails. A power cut is a fault that the driver does not see: success, and nothing applies. */
static struct { const WCHAR *Name; ULONG Value; } disk[16];
static struct { ULONG Count, From, Until; BOOLEAN Applies; NTSTATUS Status; } fault;

static NTSTATUS Write(const WCHAR *name, const ULONG *value)
{
    const ULONG n = ++fault.Count;
    const BOOLEAN faulty = n >= fault.From && n <= fault.Until;
    int i;

    if (!faulty || fault.Applies) {
        for (i = 0; i < ARRAYSIZE(disk) && (disk[i].Name == NULL || wcscmp(disk[i].Name, name) != 0); i++) ;
        if (i == ARRAYSIZE(disk) && value != NULL)
            for (i = 0; i < ARRAYSIZE(disk) - 1 && disk[i].Name != NULL; i++) ;
        if (i < ARRAYSIZE(disk)) {
            disk[i].Name = value != NULL ? name : NULL;
            disk[i].Value = value != NULL ? *value : 0;
        }
    }
    return faulty ? fault.Status : STATUS_SUCCESS;
}

static NTSTATUS GuardStoreSetting(const WCHAR *name, ULONG value) { return Write(name, &value); }
static NTSTATUS GuardDeleteSetting(const WCHAR *name) { return Write(name, NULL); }

static int Read(const WCHAR *name, unsigned int *value)
{
    int i;

    for (i = 0; i < ARRAYSIZE(disk); i++)
        if (disk[i].Name != NULL && wcscmp(disk[i].Name, name) == 0) {
            *value = disk[i].Value;
            return 1;
        }
    *value = 0;
    return 0;
}

#include "guard-fallback.inc"

/* The CU policy shares its file with the register sequence. No start in this test gets that far. */
struct amdgpu_device;
unsigned int bc250_shim_rreg(struct amdgpu_device *adev, unsigned int reg);
void bc250_shim_wreg(struct amdgpu_device *adev, unsigned int reg, unsigned int value);
unsigned int bc250_shim_rreg(struct amdgpu_device *adev, unsigned int reg) { (void)adev; (void)reg; abort(); }
void bc250_shim_wreg(struct amdgpu_device *adev, unsigned int reg, unsigned int value) { (void)adev; (void)reg; (void)value; abort(); }

enum { CU_PENDING, DPM_PENDING, DPM_SESSION, GUARDS };
static const char *const guards[GUARDS] = { "40 compute units", "clock governor", "clock governor, unclean stop" };

/* What a start that died in the mode leaves on the disk. */
static void Died(int guard)
{
    memset(disk, 0, sizeof(disk));
    memset(&fault, 0, sizeof(fault));
    if (guard == CU_PENDING) {
        (void)GuardStoreSetting(CU_SETTING_MODE, BC250_CU_MODE_FULL);
        (void)GuardStoreSetting(CU_SETTING_PENDING, bc250_cu_encode(BC250_CU_MODE_FULL, 0));
        return;
    }
    (void)GuardStoreSetting(DPM_SETTING_MODE, BC250_DPM_MODE_DPM);
    if (guard == DPM_PENDING) (void)GuardStoreSetting(DPM_SETTING_PENDING, bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ));
    else {
        (void)GuardStoreSetting(DPM_SETTING_CONFIRMED, bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ));
        (void)GuardStoreSetting(DPM_SETTING_SESSION, 1);
    }
}

/* Reads the disk as a start does and asks the policy. 1: this start runs the guarded mode. */
static int Tries(int guard, unsigned int *closed, int *falls_back)
{
    if (guard == CU_PENDING) {
        struct bc250_cu_request r;
        struct bc250_cu_decision d;

        memset(&r, 0, sizeof(r));
        r.mode_present = Read(CU_SETTING_MODE, &r.mode);
        (void)Read(CU_SETTING_PENDING, &r.pending);
        (void)Read(CU_SETTING_CONFIRMED, &r.confirmed);
        r.closed_present = Read(CU_SETTING_CLOSED, &r.closed);
        r.sa_count = 4;
        r.wgps_per_sa = 5;
        bc250_cu_decide(&r, &d);
        *closed = d.closed_reason;
        *falls_back = d.force_stock;
        return d.mode == BC250_CU_MODE_FULL;
    } else {
        struct bc250_dpm_request r;
        struct bc250_dpm_decision d;

        memset(&r, 0, sizeof(r));
        r.smu_online = 1;
        r.mode_present = Read(DPM_SETTING_MODE, &r.mode);
        r.pending_present = Read(DPM_SETTING_PENDING, &r.pending);
        r.confirmed_present = Read(DPM_SETTING_CONFIRMED, &r.confirmed);
        r.session_present = Read(DPM_SETTING_SESSION, &r.session);
        r.closed_present = Read(DPM_SETTING_CLOSED, &r.closed);
        bc250_dpm_decide(&r, &d);
        *closed = d.closed_reason;
        *falls_back = d.force_fixed;
        return d.mode == BC250_DPM_MODE_DPM;
    }
}

static const struct { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
    { "no fault", STATUS_SUCCESS, TRUE, FALSE },
    { "power cut", STATUS_SUCCESS, FALSE, TRUE },
    { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
    { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
    { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
    { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
};
static unsigned int checks, failures;

static void Break(unsigned int k, ULONG n)
{
    memset(&fault, 0, sizeof(fault));
    fault.From = n;
    fault.Until = faults[k].lasts ? 0xFFFFFFFFul : n;
    fault.Applies = faults[k].applies;
    fault.Status = faults[k].status;
}

/* The start that runs the mode, and the marks that it has on the disk when it falls back. */
enum { CU_CONFIRMED, CU_UNCONFIRMED, DPM_CONFIRMED_AT_FLOOR, DPM_CONFIRMED_RAISED, DPM_UNCONFIRMED, RUNS };
static const char *const runs[RUNS] = { "confirmed 40", "unconfirmed 40", "confirmed clock at the floor",
                                        "confirmed clock above the floor", "unconfirmed clock" };

static void Running(BC250_DEVICE *device, int run)
{
    static const struct { int CuUnlockPolicy; } profile = { 1 };
    const unsigned int cu = bc250_cu_encode(BC250_CU_MODE_FULL, 0), dpm = bc250_dpm_encode(BC250_DPM_DEFAULT_MAX_MHZ);

    memset(device, 0, sizeof(*device));
    memset(disk, 0, sizeof(disk));
    memset(&fault, 0, sizeof(fault));
    device->Profile = (const void *)&profile;
    if (run <= CU_UNCONFIRMED) {
        device->CuMode.Decision.mode = BC250_CU_MODE_FULL;
        device->CuMode.Decision.encoded = cu;
        device->CuMode.Installed = TRUE;
        device->CuMode.Mark = run == CU_CONFIRMED ? BC250_START_MARK_CONFIRMED : BC250_START_MARK_PENDING;
        device->CuMode.Hw.ran = 1;                      /* the hook ran, and 40 did not hold */
        device->CuMode.Hw.have_stock = 1;
        device->CuMode.Hw.applied = BC250_CU_MODE_STOCK;
        device->CuMode.Hw.reason = BC250_CU_REASON_READBACK;
        (void)GuardStoreSetting(CU_SETTING_MODE, BC250_CU_MODE_FULL);
        (void)GuardStoreSetting(run == CU_CONFIRMED ? CU_SETTING_CONFIRMED : CU_SETTING_PENDING, cu);
        return;
    }
    device->Dpm.Decision.mode = BC250_DPM_MODE_DPM;
    device->Dpm.Decision.encoded = dpm;
    device->Dpm.Mark = run == DPM_UNCONFIRMED ? BC250_START_MARK_PENDING : BC250_START_MARK_CONFIRMED;
    device->Dpm.Gov.level = BC250_DPM_FLOOR_LEVEL + (run == DPM_CONFIRMED_AT_FLOOR ? 0 : 1);
    device->Dpm.Session.marked = run != DPM_CONFIRMED_AT_FLOOR;
    bc250_dpm_curve_init(&device->Dpm.Curve, NULL);
    (void)GuardStoreSetting(DPM_SETTING_MODE, BC250_DPM_MODE_DPM);
    (void)GuardStoreSetting(run == DPM_UNCONFIRMED ? DPM_SETTING_PENDING : DPM_SETTING_CONFIRMED, dpm);
    if (device->Dpm.Session.marked) (void)GuardStoreSetting(DPM_SETTING_SESSION, dpm);
}

/* The fallback of a start that runs, then what else that start does, then the decision of the next one. Only a disk that
 * takes nothing at all from a start without a mark can let the mode come back. */
static void TestTheFallbackOfARunningStart(void)
{
    static const char *const ends[] = { "none", "healthy", "clean stop", "healthy and clean stop" };
    static BC250_DEVICE device;
    int run, end, falls_back;
    unsigned int k, closed;
    ULONG n;

    for (run = 0; run < RUNS; run++)
        for (k = 0; k < ARRAYSIZE(faults); k++)
            for (end = 0; end < (faults[k].status == STATUS_SUCCESS && k != 0 ? 1 : (int)ARRAYSIZE(ends)); end++)
                for (n = 1;; n++) {
                    const int guard = run <= CU_UNCONFIRMED ? CU_PENDING : DPM_PENDING;
                    const BOOLEAN dead_disk = faults[k].lasts && !faults[k].applies && n == 1;
                    ULONG writes;
                    DPM_TICK tick = { 0 };

                    Running(&device, run);
                    Break(k, n);
                    if (guard == CU_PENDING) CuModeFinish(&device);
                    else DpmGiveUp(&device, &device.Dpm, &tick);
                    writes = fault.Count;
                    if (n > writes) break;
                    memset(&fault, 0, sizeof(fault));
                    if (end & 1) (void)(guard == CU_PENDING ? CuModeConfirm(&device, "test") : DpmConfirm(&device, "test"));
                    if ((end & 2) && guard != CU_PENDING) DpmSessionEndClean(&device.Dpm, "stop");
                    checks++;
                    if (Tries(guard, &closed, &falls_back) &&
                        !(dead_disk && (run == CU_CONFIRMED || run == DPM_CONFIRMED_AT_FLOOR))) {
                        failures++;
                        printf("FAIL %s: tried again unasked after: %s, write %lu of %lu, end %s\n", runs[run],
                               faults[k].name, n, writes, ends[end]);
                    }
                    if (k != 0) continue;
                    checks++;
                    if (falls_back || closed == 0) {
                        failures++;
                        printf("FAIL %s: the fallback is not complete, record %u, end %s\n", runs[run], closed, ends[end]);
                    }
                }
}

int main(void)
{
    unsigned int closed, reason, k;
    int guard, falls_back;
    ULONG n;

    for (guard = 0; guard < GUARDS; guard++)
        for (k = 0; k < ARRAYSIZE(faults); k++)
            for (n = 1;; n++) {
                Died(guard);
                checks++;
                if (Tries(guard, &reason, &falls_back) || !falls_back) {
                    failures++;
                    printf("FAIL %s: the start after the dead one does not fall back\n", guards[guard]);
                }
                Break(k, n);
                if (guard == CU_PENDING) CuPersistFallback(reason);
                else DpmPersistFallback(reason);
                if (n > fault.Count) break;
                checks++;
                if (Tries(guard, &closed, &falls_back)) {
                    failures++;
                    printf("FAIL %s: tried again unasked after: %s, write %lu\n", guards[guard], faults[k].name, n);
                }
                if (k != 0) continue;
                checks++;
                if (falls_back || closed != reason) {
                    failures++;
                    printf("FAIL %s: the fallback is not complete, record %u\n", guards[guard], closed);
                }
            }
    TestTheFallbackOfARunningStart();
    printf("guard fallback: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}