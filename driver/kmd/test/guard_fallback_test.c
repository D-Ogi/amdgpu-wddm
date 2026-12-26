/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the automatic fallbacks on a disk that fails. A start of a mode that never became healthy (40 compute
 * units, or the clock governor) leaves its pending mark. The next start stores the safe mode and removes the mark.
 * run_guard_fallback.ps1 takes both PersistFallback functions out of cumode.c and dpm.c (guard-fallback.inc), and the
 * start after them is decided by the real policies of the shim. The rule under test: whichever write fails, that start
 * does not try the mode again unasked.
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

typedef LONG NTSTATUS;
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define GuardLog(...) ((void)(0, __VA_ARGS__))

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

int main(void)
{
    static const struct { const char *name; NTSTATUS status; BOOLEAN applies, lasts; } faults[] = {
        { "no fault", STATUS_SUCCESS, TRUE, FALSE },
        { "power cut", STATUS_SUCCESS, FALSE, TRUE },
        { "one write refused", STATUS_ACCESS_DENIED, FALSE, FALSE },
        { "one write not flushed", STATUS_ACCESS_DENIED, TRUE, FALSE },
        { "every write refused", STATUS_ACCESS_DENIED, FALSE, TRUE },
        { "every write not flushed", STATUS_ACCESS_DENIED, TRUE, TRUE },
    };
    unsigned int checks = 0, failures = 0, closed, reason, k;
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
                memset(&fault, 0, sizeof(fault));
                fault.From = n;
                fault.Until = faults[k].lasts ? 0xFFFFFFFFul : n;
                fault.Applies = faults[k].applies;
                fault.Status = faults[k].status;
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
    printf("guard fallback: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}