/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The CPU surface: a clock limit, an undervolt in firmware curve-scale steps, the firmware's own temperature cap
// and the core-enable mask (docs/design/tuner.md, ADR 0020, docs/hardware.md). The policy is driver/shim/bc250_cpu.c
// and is host-tested; this file is the miniport around it:
//
//   driver/shim/bc250_cpu.c     the allowlists, the ranges, the order of a change, the failure signs, the search
//   driver/kmd/smu.c            the one serialized mailbox owner, with queue 3's transport beside queue 0's
//   this file                   the opt-in setting, the boot guard, the worker thread, the trial, the escape
//
// Three rules it enforces, in this order:
//   1. CpuTune must be 1. Without it the whole surface is read-only: no mailbox message is ever sent, and every
//      write is refused with STATUS_INVALID_DEVICE_STATE. A machine that nobody opted in does not even get a thread.
//   2. No setter runs before this start's read stage has answered (START_PROVEN). Queue 3 has never been spoken to on
//      this part, and every range in the shim's header is REPORTED and not measured, so the first thing that
//      happens is a read.
//   3. A SET is a trial. The kernel owns the deadline, so a killed tool, a hung tool, a lost remote session and a
//      bugcheck all end at the settings that were in force before it. Only a KEEP writes the registry.
//
// One more caller since 0.7.216.7: the DPM governor's joint power arm (DpmJointGovernor, default on) asks for a
// lower clock limit while the GPU is bound and held by heat, and the worker sends it under the same rules, with the
// busy gate lifted for that one setter and its voltage readback ("the joint power arm" below).
//
// Why a thread of its own: a trial's revert and the start's read stage both need PASSIVE_LEVEL and both send
// several messages BC250_CPU_MESSAGE_GAP_MS apart, which is not something to do in a timer callback and not
// something to hang on the DPM governor's 25 ms tick. The thread exists only while CpuTune is 1.
//
// Settings, all REG_DWORD under Services\bc250kmd\Parameters:
//   CpuTune           1 (written by the INF from 0.7.216) opens the surface; absent or 0, read-only
//   CpuLab            1 admits BC250_CPU_MAX_MHZ_LAB with an undervolt in force (the lab's own bound)
//   CpuMaxMHz         the stored clock limit, absent for none. The overclock tier of this start (oc_tier.c)
//                     admits up to 3900 MHz (air) or 4100 MHz (liquid), with the undervolt
//                     bc250_oc_cpu_min_uv_steps asks for (bc250_cpu_settings_check_ex)
//   CpuUvSteps        the stored undervolt, in curve-scale steps
//   CpuTempC          the stored temperature cap; absent, a start applies BC250_CPU_TEMP_DEFAULT_C (87 C)
//   CpuTrialMs        the default trial window of a SET
//   CpuPending        the mark of a start that applied the stored values and never became healthy
//   CpuConfirmed      the mark a healthy start wrote
//   CpuLastReason     what this start did with the stored values
//   CoreMask          119 (stock, 6 cores) or 255 (all 8); applied at start, visible after the next restart
//   CoreMaskPending, CoreMaskConfirmed   the same two marks for the mask
//
// Two records of the volatile store (guard.c GuardVolatileStore: a REG_OPTION_VOLATILE key under the state root's
// Volatile key, gone at the next boot, kernel-only and outside the state catalog), BD-295:
//   CpuBoot       the boot baseline: what the read stage of the first start of this boot answered, before any
//                 driver load of the boot had sent a setter. Version, MaxMHz (0 for none), CapC, TableMHz, BoostMHz;
//                 Valid is written last and read first. Every later start of the boot, and the D0 after a power
//                 transition, takes its baseline from this record and not from the chip, because the chip may
//                 still hold a kept clock limit or a leftover, and a read of that is not the firmware's own value.
//   CpuLeftover   the mark of a stop that left settings in the chip that the next start would not name: a revert
//                 still owed, the joint arm's cap, or an earlier leftover not yet restored. What (bits), MaxMHz,
//                 UvSteps, TempC (what Applied named at the stop, for the log), and Owed, written last. The next
//                 start sends the boot baseline back before its stored settings and keeps every setter refused
//                 until that restore goes through.
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "state_kernel.h"
#include "marked_store.h"

#define CPU_SETTING_TUNE L"CpuTune"
#define CPU_SETTING_LAB L"CpuLab"
#define CPU_SETTING_WIDE_UV L"CpuWideUv"
#define CPU_SETTING_MAX L"CpuMaxMHz"
#define CPU_SETTING_UV L"CpuUvSteps"
#define CPU_SETTING_TEMP L"CpuTempC"
#define CPU_SETTING_TRIAL L"CpuTrialMs"
#define CPU_SETTING_PENDING L"CpuPending"
#define CPU_SETTING_CONFIRMED L"CpuConfirmed"
#define CPU_SETTING_REASON L"CpuLastReason"
#define CPU_SETTING_CORE_MASK L"CoreMask"
#define CPU_SETTING_CORE_PENDING L"CoreMaskPending"
#define CPU_SETTING_CORE_CONFIRMED L"CoreMaskConfirmed"

// CpuLastReason, for the tools when the adapter is gone (docs/design/tuner.md).
#define CPU_REASON_NONE 0u              // nothing stored: the shipped settings (the default cap)
#define CPU_REASON_OK 1u                // the stored values are applied
#define CPU_REASON_REFUSED 2u           // the stored values are outside the admitted ranges
#define CPU_REASON_UNCONFIRMED 3u       // an earlier start applied them and never became healthy
#define CPU_REASON_REGISTRY 4u          // the pending mark would not reach the disk
#define CPU_REASON_OFF 5u               // CpuTune is 0
#define CPU_REASON_NOT_PROVEN 6u        // queue 3 did not answer: nothing was sent
#define CPU_REASON_HARDWARE 7u          // the firmware refused a message, or the voltage readback did

// The two volatile records of BD-295 (the head of this file).
#define CPU_BOOT_KEY L"CpuBoot"
#define CPU_BOOT_VERSION 1u             // the layout of CpuBoot; a record of another version is ignored
#define CPU_LEFTOVER_KEY L"CpuLeftover"
#define CPU_LEFTOVER_REVERT 1u          // What: a revert was still owed at the stop
#define CPU_LEFTOVER_JOINT 2u           // What: the joint arm's cap stayed in the chip
#define CPU_LEFTOVER_EARLIER 4u         // What: an earlier leftover was still not restored (or dropped settings)

// What this start knows about the CpuBoot record (BC250_CPU_STATE.BootRecord).
#define CPU_BOOT_RECORD_UNREAD 0u       // the full read stage has not looked yet
#define CPU_BOOT_RECORD_ABSENT 1u       // no record: this start is the first of the boot to record one
#define CPU_BOOT_RECORD_IGNORED 2u      // a record of another version, a partial one or one out of range
#define CPU_BOOT_RECORD_WRITTEN 3u      // this start wrote it from its own read
#define CPU_BOOT_RECORD_ADOPTED 4u      // this start took its baseline from it

// The worker waits this long before its first mailbox message, so that the read stage never shares the start
// window with the clock transaction and the first frames.
#define CPU_START_DELAY_MS 2000u

C_ASSERT(sizeof(BC250_ESCAPE_CPU) == 296);        // ABI 1; 272 up to 0.7.210, before the sample's three inputs
C_ASSERT(sizeof(ULONG) == sizeof(unsigned int));  // the read stage's ULONG arrays go to bc250_cpu_baseline_read
// The escape header carries three of the shim's numbers for callers that cannot include the shim
// (tools/win/bc250kmd_cli, bc250control.dll). They are the same numbers or this does not build.
C_ASSERT(BC250_CPU_REQUEST_MASK_STOCK == BC250_CPU_MASK_STOCK);
C_ASSERT(BC250_CPU_REQUEST_MASK_FULL == BC250_CPU_MASK_FULL);
C_ASSERT(BC250_CPU_REQUEST_SEARCH_STEPS == BC250_CPU_SEARCH_MAX_STEPS);
C_ASSERT(BC250_CPU_REQUEST_ERROR_COUNT == BC250_CPU_ERROR_COUNT);
C_ASSERT(BC250_CPU_REQUEST_ERROR_NO_CEILING == BC250_CPU_ERROR_NO_CEILING);
C_ASSERT(BC250_CPU_REQUEST_ERROR_LEFTOVER == BC250_CPU_ERROR_LEFTOVER);
C_ASSERT(BC250_CPU_CORE_SLOTS == BC250_CPU_CORES);
C_ASSERT(BC250_CPU_CORE_SLOTS == BC250_CPU_PSTATES);
C_ASSERT(BC250_CPU_ERROR_COUNT == 8);
C_ASSERT(BC250_CPU_FAIL_COUNT == 6);
C_ASSERT(FIELD_OFFSET(BC250_ESCAPE_CPU, Status) == FIELD_OFFSET(BC250_ESCAPE, Status) &&
         FIELD_OFFSET(BC250_ESCAPE_CPU, Version) == FIELD_OFFSET(BC250_ESCAPE, Version));

static void CpuLock(BC250_CPU_STATE* S)
{
    KeWaitForSingleObject(&S->Lock, Executive, KernelMode, FALSE, NULL);
}

static void CpuUnlock(BC250_CPU_STATE* S)
{
    KeReleaseMutex(&S->Lock, FALSE);
}

static void CpuWait(ULONG Ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000ll * (LONGLONG)Ms;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

// The same wait, spent busy on this processor instead of asleep: the boost probe alone uses it (0.7.216.24,
// BD-094). The firmware answers the clock of the moment on message 0x43, so a sleeping thread reads an idle core
// and the probe would measure nothing. KeStallExecutionProcessor takes 50 us at a time, which is the documented
// bound for one call; the thread stays at PASSIVE_LEVEL and preemptible, so this costs one core's time and
// delays nothing else. Nothing but the probe may wait this way: every other wait of this file is a wait for the
// firmware and belongs asleep.
#define CPU_BUSY_SLICE_US 50u
static void CpuBusyWait(ULONG Ms)
{
    ULONG slices = Ms * (1000u / CPU_BUSY_SLICE_US), i;
    for (i = 0; i < slices; i++) KeStallExecutionProcessor(CPU_BUSY_SLICE_US);
}

static BOOLEAN CpuQueryPresent(PCWSTR Name, ULONG* Value)
{
    ULONG value = 0;
    NTSTATUS status = GuardQuerySetting(Name, &value);
    *Value = NT_SUCCESS(status) ? value : 0;
    if (NT_SUCCESS(status)) return TRUE;
    if (status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("cpu: reading %ws failed 0x%08X, the CPU state group is refused", Name, status);
    return FALSE;
}

static void CpuStoreLogged(PCWSTR Name, ULONG Value)
{
    NTSTATUS status = GuardStoreSetting(Name, Value);
    if (!NT_SUCCESS(status)) GuardLog("cpu: writing %ws = %lu failed 0x%08X", Name, Value, status);
}

static void CpuDeleteLogged(PCWSTR Name)
{
    NTSTATUS status = GuardDeleteSetting(Name);
    if (!NT_SUCCESS(status) && status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("cpu: deleting %ws failed 0x%08X", Name, status);
}

// One number that names a set of settings, for the guard's marks and the log. Not a checksum of anything the
// firmware holds: the chip has no "what is set now" to compare it with.
static ULONG CpuMark(const struct bc250_cpu_settings* S)
{
    return ((S->max_given ? S->max_mhz : 0u) & 0xFFFFu) | ((S->uv_given ? S->uv_steps : 0u) & 0xFFu) << 16 |
           ((S->temp_given ? S->temp_c : 0u) & 0xFFu) << 24;
}

static void CpuReadStored(struct bc250_cpu_settings* Set)
{
    ULONG value;
    Set->max_given = CpuQueryPresent(CPU_SETTING_MAX, &value) ? 1 : 0;
    Set->max_mhz = value;
    Set->uv_given = CpuQueryPresent(CPU_SETTING_UV, &value) ? 1 : 0;
    Set->uv_steps = value;
    Set->temp_given = CpuQueryPresent(CPU_SETTING_TEMP, &value) ? 1 : 0;
    Set->temp_c = value;
}

// Writes the settings, or deletes them all when Set names none. After it Stored is what the store left for the next
// start, also after an error, and no mark is this start's own: a mark that a failed store left must stay for that start.
static NTSTATUS CpuStoreSettings(BC250_CPU_STATE* S, const struct bc250_cpu_settings* Set)
{
    const BOOLEAN any = Set->max_given || Set->uv_given || Set->temp_given;
    const BC250_STORED_VALUE values[] = {
        { CPU_SETTING_MAX, Set->max_mhz, Set->max_given != 0 },
        { CPU_SETTING_UV, Set->uv_steps, Set->uv_given != 0 },
        { CPU_SETTING_TEMP, Set->temp_c, Set->temp_given != 0 },
        { CPU_SETTING_CONFIRMED, CpuMark(Set), any },
    };
    BC250_STORE_LEFT left;
    NTSTATUS status = MarkedStore(CPU_SETTING_PENDING, CpuMark(Set), values, ARRAYSIZE(values), &left);
    S->Mark = BC250_CPU_MARK_NONE;
    if (left == StoreLeftNothing) RtlZeroMemory(&S->Stored, sizeof(S->Stored));
    if (left == StoreLeftNew) S->Stored = *Set;
    if (left != StoreLeftOld) S->Confirmed = left == StoreLeftNew && any;
    if (!NT_SUCCESS(status))
        GuardLog("cpu: the store of the settings stopped 0x%08X: the next start %s", status, StoreLeftName(left));
    return status;
}

// The stock core mask on the disk, and nothing left of another one. The rules of CpuStoreSettings.
static NTSTATUS CpuStoreStockMask(BC250_CPU_STATE* S)
{
    static const BC250_STORED_VALUE values[] = {
        { CPU_SETTING_CORE_MASK, BC250_CPU_MASK_STOCK, TRUE },
        { CPU_SETTING_CORE_CONFIRMED, 0, FALSE },
    };
    BC250_STORE_LEFT left;
    NTSTATUS status = MarkedStore(CPU_SETTING_CORE_PENDING, BC250_CPU_MASK_STOCK, values, ARRAYSIZE(values), &left);
    S->CoreMark = BC250_CPU_MARK_NONE;
    if (left != StoreLeftOld) {                 // a start that drops the mask runs the stock one
        S->CoreMaskStored = BC250_CPU_MASK_STOCK;
        S->CoreConfirmed = FALSE;
    }
    if (!NT_SUCCESS(status))
        GuardLog("cpu: the store of the stock core mask stopped 0x%08X: the next start runs 0x%02X", status,
                 S->CoreMaskStored);
    return status;
}

static void CpuLogSettings(const char* What, const struct bc250_cpu_settings* S)
{
    // A pair of lines, by the rule of the guardlog-width gate: the three "(not given)" markers make one line
    // 200 characters at its widest and a log line holds 159, so the cap would be cut off (BD-070).
    GuardLog("cpu: %s clock %s%lu MHz", What,
             S->max_given ? "" : "(not given) ", S->max_given ? S->max_mhz : 0u);
    GuardLog("cpu: %s undervolt %s%lu steps, cap %s%lu C", What,
             S->uv_given ? "" : "(not given) ", S->uv_given ? S->uv_steps : 0u,
             S->temp_given ? "" : "(not given) ", S->temp_given ? S->temp_c : 0u);
}

// The governor's own last busy share, which SmuCpuMessage refuses a CPU message above. Reading the published
// snapshot costs one spin lock and never a mailbox message.
static ULONG CpuBusyPermille(BC250_DEVICE* Device)
{
    ULONG permille;
    KIRQL irql;
    KeAcquireSpinLock(&Device->Dpm.SnapLock, &irql);
    permille = Device->Dpm.Snap.BusyPermille;
    KeReleaseSpinLock(&Device->Dpm.SnapLock, irql);
    return permille;
}

// No mailbox traffic while the adapter is on its way out of D0 or already there, and none without the owner: the
// governor's own paused flag is the one the power path sets first (pnp.c, DpmPause), and this surface honours it.
// BD-293: a failed power transaction (BC250_POWER_FAILED) keeps the governor paused until the next start. After its
// D0 the power path starts the owner again for this surface alone (PowerFailedThermal), and the owner is then the
// only gate. Every way down stops that owner before the power goes (power.c, the refusal in GpuSetPowerRetained).
static BOOLEAN CpuAdapterDown(BC250_DEVICE* Device)
{
    if (!Device->Smu.Online || !Device->Smu.CpuOnline) return TRUE;
    if (!InterlockedCompareExchange(&Device->Dpm.Paused, 0, 0)) return FALSE;
    return InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) != BC250_POWER_FAILED ? TRUE : FALSE;
}

// One message of an open sequence (the caller holds SmuCpuBegin). Everything the support report wants about it is
// recorded, including a refusal: "what did the driver last send and what came back" is the first question of every
// report about this surface.
// AllowHot is passed on to the owner (smu.h): TRUE for every getter, for a step bc250_cpu_plan_ex marked cools,
// and for every restore, so the part can always be brought back to the settings it is known to run at.
// Joint (0.7.216.7) marks a message of the joint power arm's own change: it goes through SmuCpuJointMessage, which
// lifts the busy gate for the clock limit and the voltage readback alone and refuses every other message.
static NTSTATUS CpuMessageEx(BC250_DEVICE* Device, ULONG Queue, ULONG Message, ULONG Parameter, BOOLEAN Write,
                             BOOLEAN AllowHot, BOOLEAN Joint, _Out_opt_ ULONG* Value)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    ULONG value = 0, firmware = 0;
    LONG temperature = 0;
    BOOLEAN temperatureValid = FALSE;
    NTSTATUS status;
    KIRQL irql;

    if (Value != NULL) *Value = 0;
    if (Joint)
        status = SmuCpuJointMessage(&Device->Smu, Queue, Message, Parameter, Write, AllowHot,
                                    CpuBusyPermille(Device), &value, &temperature, &firmware, &temperatureValid);
    else
        status = SmuCpuMessage(&Device->Smu, Queue, Message, Parameter, Write, AllowHot, CpuBusyPermille(Device),
                               &value, &temperature, &firmware, &temperatureValid);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->Snap.LastQueue = Queue;
    s->Snap.LastMessage = Message;
    s->Snap.LastParameter = Parameter;
    s->Snap.LastStatus = NT_SUCCESS(status) ? firmware : (ULONG)status;
    // A temperature the owner could not read leaves the old reading alone and clears the validity bit, so
    // that nothing downstream judges an unreadable part as cold (BC250_CPU_FAIL_HOT).
    s->Snap.TemperatureValid = temperatureValid;
    if (temperatureValid) s->Snap.TemperatureMc = temperature;
    if (NT_SUCCESS(status)) {
        if (Write) s->Snap.Writes++;
        else s->Snap.Reads++;
    } else s->Snap.Refusals++;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!NT_SUCCESS(status))
        GuardLog("cpu: queue %lu message 0x%02X argument 0x%08X %s refused 0x%08X (firmware 0x%08X)", Queue,
                 Message, Parameter, Write ? "set" : "get", status, firmware);
    if (NT_SUCCESS(status) && Value != NULL) *Value = value;
    return status;
}

static NTSTATUS CpuMessage(BC250_DEVICE* Device, ULONG Queue, ULONG Message, ULONG Parameter, BOOLEAN Write,
                           BOOLEAN AllowHot, _Out_opt_ ULONG* Value)
{
    return CpuMessageEx(Device, Queue, Message, Parameter, Write, AllowHot, FALSE, Value);
}

// The full core mask into the chip, inside the caller's SmuCpuBegin bracket (BD-368): queue 3's store of 0xFF at the
// core-enable mask register. SetCoreEnableMask 0x2C is accepted with 0xFF and with 0x77 and moves the core count in
// neither direction (unit A), so nothing sends it. The store takes no value: no message gives the stock mask back.
// The stored stock mask and a power-off do, because a cold boot starts from the stock mask and this driver then
// sends nothing.
static NTSTATUS CpuSendFullCoreMask(BC250_DEVICE* Device)
{
    return CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_STORE_FF, BC250_CPU_SMN_CORE_ENABLE_MASK, TRUE, FALSE,
                      NULL);
}

// ---- the boot record and the leftover mark (BD-295) -------------------------------------------------------------
// A driver stop and start inside one boot (a device disable and enable, a driver update) zeroes everything this
// surface knows, and the chip keeps what it had: a kept clock limit, or the settings of a revert that the firmware
// refused at the stop. Up to BD-295 the next start then recorded that leftover as the firmware baseline, so a reset
// and a revert went back to the leftover and not to the firmware's own values. The record keeps the first answer of
// the boot. The mark says that the chip holds something that this start must take back first. Everything here runs
// at PASSIVE_LEVEL under Lock, and a store failure costs the record, never the start.

static NTSTATUS CpuBootQuery(PCWSTR Name, ULONG* Value)
{
    return GuardVolatileQuery(CPU_BOOT_KEY, Name, Value);
}

// A clock of the record: 0 for none, or inside the release band, because bc250_cpu_baseline_read clamps every top.
static BOOLEAN CpuBootClockValid(ULONG Mhz)
{
    return (Mhz == 0 || (Mhz >= BC250_CPU_MIN_MHZ && Mhz <= BC250_CPU_MAX_MHZ)) ? TRUE : FALSE;
}

// The record as a baseline: CPU_BOOT_RECORD_ABSENT, _IGNORED (with one line that says why) or _ADOPTED, and only
// the last fills *Baseline and *Read. Valid is read first, because a writer stores it last.
static ULONG CpuBootRecordRead(struct bc250_cpu_settings* Baseline, struct bc250_cpu_baseline* Read)
{
    ULONG valid = 0, version = 0, maxMhz = 0, cap = 0, table = 0, boost = 0;
    NTSTATUS status = CpuBootQuery(L"Valid", &valid);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return CPU_BOOT_RECORD_ABSENT;
    if (!NT_SUCCESS(status)) {
        GuardLog("cpu: the boot record is not readable 0x%08X: this start keeps its own read", status);
        return CPU_BOOT_RECORD_IGNORED;
    }
    if (valid != 1) {
        GuardLog("cpu: the boot record is partial (Valid %lu): it is ignored, this start keeps its own read", valid);
        return CPU_BOOT_RECORD_IGNORED;
    }
    status = CpuBootQuery(L"Version", &version);
    if (NT_SUCCESS(status) && version != CPU_BOOT_VERSION) {
        GuardLog("cpu: the boot record is version %lu, not %lu: it is ignored, this start keeps its own read",
                 version, (ULONG)CPU_BOOT_VERSION);
        return CPU_BOOT_RECORD_IGNORED;
    }
    if (NT_SUCCESS(status)) status = CpuBootQuery(L"MaxMHz", &maxMhz);
    if (NT_SUCCESS(status)) status = CpuBootQuery(L"CapC", &cap);
    if (NT_SUCCESS(status)) status = CpuBootQuery(L"TableMHz", &table);
    if (NT_SUCCESS(status)) status = CpuBootQuery(L"BoostMHz", &boost);
    if (!NT_SUCCESS(status) || cap < BC250_CPU_TEMP_MIN_C || cap > BC250_CPU_TEMP_MAX_C || !CpuBootClockValid(maxMhz) ||
        !CpuBootClockValid(table) || !CpuBootClockValid(boost) || maxMhz != (boost > table ? boost : table)) {
        GuardLog("cpu: the boot record is not usable 0x%08X (clock %lu, cap %lu, table %lu, boost %lu): ignored",
                 status, maxMhz, cap, table, boost);
        return CPU_BOOT_RECORD_IGNORED;
    }
    RtlZeroMemory(Baseline, sizeof(*Baseline));
    Baseline->temp_given = 1;
    Baseline->temp_c = cap;
    Baseline->uv_given = 1;
    Baseline->uv_steps = 0;
    if (maxMhz) { Baseline->max_given = 1; Baseline->max_mhz = maxMhz; }
    RtlZeroMemory(Read, sizeof(*Read));
    Read->mhz = maxMhz;
    Read->table_mhz = table;
    Read->boost_mhz = boost;
    Read->boost_given = boost ? 1 : 0;
    return CPU_BOOT_RECORD_ADOPTED;
}

// TRUE when a usable record of this layout is there: an earlier start of this boot recorded one. CpuStart asks.
static BOOLEAN CpuBootRecordPresent(void)
{
    struct bc250_cpu_settings b;
    struct bc250_cpu_baseline read;
    return CpuBootRecordRead(&b, &read) == CPU_BOOT_RECORD_ADOPTED ? TRUE : FALSE;
}

// The baseline of this start into the record. An update clears Valid first, so that a reader never takes one half
// of the old record and one half of the new one.
static void CpuBootRecordWrite(BC250_CPU_STATE* s)
{
    const BOOLEAN first = s->BootRecord == CPU_BOOT_RECORD_ABSENT ? TRUE : FALSE;
    const ULONG maxMhz = s->Baseline.max_given ? s->Baseline.max_mhz : 0u;
    NTSTATUS status = STATUS_SUCCESS;
    if (!first) status = GuardVolatileStore(CPU_BOOT_KEY, L"Valid", 0);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"Version", CPU_BOOT_VERSION);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"MaxMHz", maxMhz);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"CapC", s->Baseline.temp_c);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"TableMHz", s->BaselineRead.table_mhz);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"BoostMHz", s->BaselineRead.boost_mhz);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_BOOT_KEY, L"Valid", 1);
    if (!NT_SUCCESS(status)) {
        GuardLog("cpu: the boot record did NOT reach the volatile store 0x%08X: later starts read the chip", status);
        s->BootRecord = CPU_BOOT_RECORD_IGNORED;
        return;
    }
    if (first) s->BootRecord = CPU_BOOT_RECORD_WRITTEN;
    GuardLog("cpu: the boot record is %s: clock %lu MHz, cap %lu C, table %lu MHz, boost %lu MHz",
             first ? "written" : "raised", maxMhz, s->Baseline.temp_c, s->BaselineRead.table_mhz,
             s->BaselineRead.boost_mhz);
}

// The first full read stage of a start looks at the record before the boost probe decides (BD-295): an adopted
// record has the boost answer of the boot already, and the probe then makes no heat for it. Under Lock.
static void CpuAdoptBootRecord(BC250_CPU_STATE* s)
{
    struct bc250_cpu_settings b;
    struct bc250_cpu_baseline read;
    if (s->BaselineValid || s->Applied.max_given || s->Applied.uv_given || s->Applied.temp_given) return;
    s->BootRecord = CpuBootRecordRead(&b, &read);
    if (s->BootRecord != CPU_BOOT_RECORD_ADOPTED) return;
    s->Baseline = b;
    s->BaselineRead = read;
    s->BaselineValid = TRUE;
    GuardLog("cpu: this start adopts the boot record as its baseline: clock %s%lu MHz, undervolt 0 steps, cap %lu C",
             b.max_given ? "" : "(not answered) ", b.max_mhz, b.temp_c);
    GuardLog("cpu: the boot record's answers: P-state table top %lu MHz, per-core (boost) top %s%lu MHz",
             read.table_mhz, read.boost_given ? "" : "(not answered) ", read.boost_mhz);
}

// The leftover mark of a stop: what the stop leaves in the chip, for the log of the next start. Owed goes last.
static void CpuLeftoverWrite(BC250_CPU_STATE* s, ULONG What)
{
    const struct bc250_cpu_settings* a = &s->Applied;
    NTSTATUS status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"What", What);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"MaxMHz", a->max_given ? a->max_mhz : 0u);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"UvSteps", a->uv_given ? a->uv_steps : 0u);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"TempC", a->temp_given ? a->temp_c : 0u);
    if (NT_SUCCESS(status)) status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"Owed", 1);
    if (NT_SUCCESS(status))
        GuardLog("cpu: the leftover mark is written (what 0x%lX): the next start of this boot restores the boot "
                 "baseline first", What);
    else
        GuardLog("cpu: the leftover mark did NOT reach the volatile store 0x%08X (what 0x%lX)", status, What);
}

// TRUE when an earlier stop of this boot left its mark. CpuStart asks, before the worker exists.
static BOOLEAN CpuLeftoverRead(void)
{
    ULONG owed = 0, what = 0, maxMhz = 0, uv = 0, temp = 0;
    if (!NT_SUCCESS(GuardVolatileQuery(CPU_LEFTOVER_KEY, L"Owed", &owed)) || owed != 1) return FALSE;
    (void)GuardVolatileQuery(CPU_LEFTOVER_KEY, L"What", &what);
    (void)GuardVolatileQuery(CPU_LEFTOVER_KEY, L"MaxMHz", &maxMhz);
    (void)GuardVolatileQuery(CPU_LEFTOVER_KEY, L"UvSteps", &uv);
    (void)GuardVolatileQuery(CPU_LEFTOVER_KEY, L"TempC", &temp);
    GuardLog("cpu: an earlier stop of this boot left settings in the chip (what 0x%lX): clock %lu MHz, undervolt "
             "%lu steps, cap %lu C", what, maxMhz, uv, temp);
    return TRUE;
}

static void CpuLeftoverClear(void)
{
    NTSTATUS status = GuardVolatileStore(CPU_LEFTOVER_KEY, L"Owed", 0);
    if (!NT_SUCCESS(status))
        GuardLog("cpu: the leftover mark was not cleared 0x%08X: the next start restores once more", status);
}

// The baseline this start restores to, from what the firmware has just answered (0.7.211). Until this exists no
// revert and no reset can name the clock limit, and 0.7.210 invented BC250_CPU_MAX_MHZ in its place, which is a
// raise sold as a restore. Recorded only while this driver has sent nothing in this start:
//   the cap        message 0x40 when it is inside the admitted range, the firmware's own default otherwise
//   the undervolt  always 0 steps: nothing of the curve scale persists in the chip across a boot
//   the clock      the highest clock the firmware itself answered (bc250_cpu_baseline_read): the P-state table of
//                  message 0x3B and the per-core clocks of message 0x43, each inside the admitted band, the result
//                  clamped to the release bound BC250_CPU_MAX_MHZ. With no plausible answer max_given stays 0, and
//                  a restore then says the limit stays.
// Why 0x43 counts (0.7.216.15, K137): it is the firmware's own answer of the boost it gives. On unit A the P-state
// table tops out at 3200 MHz while the per-core clocks read 3500 MHz after a cold boot, so a baseline of the table
// alone made every revert, reset and joint-arm release a 0x8F 3200 that held the processor near 3180 MHz until a
// restart. That is a cut sold as a restore, the mirror image of the 0.7.210 defect. The number is still an answer
// and not a constant this driver chose: the release bound only clamps it.
// Why the table alone is not enough either (0.7.216.24, BD-094): message 0x43 answers the clock of the moment, so
// an idle start reads 900 to 1400 MHz, the band refuses those, and the baseline falls back to the table's 3200 MHz
// - the very cut K137 removed. The lab met exactly that in the b23 validation (arm A of the BD-094 test: a revert
// on an idle machine capped the processor at 3200 MHz until a restart; arm B, with one busy thread during the read
// stage, recorded 3500 MHz and restored it). The read stage therefore makes the firmware answer the ceiling
// itself, with a short busy window (CpuBoostProbe), and a clock limit the start could not give back is refused
// (BC250_CPU_ERROR_NO_CEILING) instead of taken and then cut back to the table.
// The full read stage records the cap and the clock; a later read stage of the same start (READBACK, a search step)
// may raise the clock while the driver has still sent nothing, so the baseline is the highest boost the firmware
// showed before the first setter. Pstate is NULL for a stage that did not read the P-state table.
static void CpuRecordBaseline(BC250_CPU_STATE* s, ULONG Cap, _In_opt_ const ULONG* Pstate, const ULONG* CoreMHz)
{
    struct bc250_cpu_settings b;
    struct bc250_cpu_baseline read;
    ULONG previous;
    if (s->Applied.max_given || s->Applied.uv_given || s->Applied.temp_given) return;
    if (!s->BaselineValid && Pstate == NULL) return;    // the full stage records first: it has the cap and the table
    // BD-295: a chip that holds an earlier start's settings answers those and not the firmware's own values, so
    // nothing it answers raises the baseline. An adopted record with a boost answer is final for the same reason: a
    // kept clock limit above it would read as a higher boost, and no reading tells the two apart.
    if (s->BaselineValid && s->LeftoverOwed) return;
    if (s->BaselineValid && s->BootRecord == CPU_BOOT_RECORD_ADOPTED && s->BaselineRead.boost_given) return;
    previous = (s->BaselineValid && s->Baseline.max_given) ? s->Baseline.max_mhz : 0u;
    bc250_cpu_baseline_read((const unsigned int*)Pstate, Pstate != NULL ? BC250_CPU_PSTATES : 0u,
                            (const unsigned int*)CoreMHz, BC250_CPU_CORES, &s->BaselineRead, &read);
    s->BaselineRead = read;
    if (s->BaselineValid) {
        if (read.mhz <= previous) return;
        s->Baseline.max_given = 1;
        s->Baseline.max_mhz = read.mhz;
        GuardLog("cpu: the baseline clock of this start rises to %lu MHz (was %lu): observed under load",
                 read.mhz, previous);
        // The record follows while the chip has had nothing of any start of this boot (the start that wrote it),
        // or while the record itself has no boost answer (the line above).
        if (s->BootRecord == CPU_BOOT_RECORD_WRITTEN || s->BootRecord == CPU_BOOT_RECORD_ADOPTED)
            CpuBootRecordWrite(s);
        return;
    }
    RtlZeroMemory(&b, sizeof(b));
    b.temp_given = 1;
    b.temp_c = (Cap >= BC250_CPU_TEMP_MIN_C && Cap <= BC250_CPU_TEMP_MAX_C) ? Cap : BC250_CPU_TEMP_MAX_C;
    b.uv_given = 1;
    b.uv_steps = 0;
    if (read.mhz) { b.max_given = 1; b.max_mhz = read.mhz; }
    s->Baseline = b;
    s->BaselineValid = TRUE;
    // The clock a loaded core is judged against when no limit is applied stays the P-state table's top
    // (BaselineRead.table_mhz), as up to 0.7.216.14: the boost of one busy core is not what every core reaches
    // under the search's load, and judging stretching against 3500 MHz would fail the first step of every
    // undervolt search on an all-core clock.
    GuardLog("cpu: the baseline of this start is clock %s%lu MHz, undervolt 0 steps, cap %lu C",
             b.max_given ? "" : "(not answered) ", b.max_mhz, b.temp_c);
    GuardLog("cpu: the baseline's answers: P-state table top %lu MHz, per-core (boost) top %s%lu MHz",
             read.table_mhz, read.boost_given ? "" : "(not answered) ", read.boost_mhz);
    // BD-295: the first start of the boot keeps its read for every later start of the boot. A chip that holds the
    // settings of an earlier start is not the firmware's own, so that read is not kept.
    if (s->BootRecord == CPU_BOOT_RECORD_ABSENT) {
        if (s->LeftoverOwed)
            GuardLog("cpu: no boot record, and the chip holds an earlier start's settings: this read is not kept");
        else CpuBootRecordWrite(s);
    }
}

// The boost probe (0.7.216.24, BD-094). The read allowlist of docs/hardware.md carries no message that answers the
// firmware's boost ceiling: 0x3B answers the named P-states (3200 MHz on unit A, under the boost) and 0x43 answers
// the clock of the moment, which on an idle machine is 900 to 1400 MHz. So the stage makes the firmware answer under
// load: it keeps one core busy for BC250_CPU_BOOST_PROBE_MS and reads the per-core clocks again. One busy thread is
// enough - the lab measured 3500 MHz on every core of arm B of the b23 BD-094 test with a single busy thread.
//
// WHAT THIS QUANTITY IS (0.7.216.26, audit finding F3): the highest per-core clock this probe observed, and not the
// firmware's maximum. Message 0x43 answers "core frequency in MHz for core_id 0-7"
// (ref/bc250_smu_oc__WARN-MIT-facts-only/bc250_smu/api_q3.py:135-137, revision 327014d6) and promises no limit, so
// no reading of it can establish a ceiling. The probe therefore reads the whole bounded sweep and keeps the highest
// reply instead of stopping at the first one inside the band: a ramp that answers 2800 MHz in the first window and
// 3500 MHz in the second would otherwise record 2800 MHz as "the boost" and give that back at a restore, which is
// the BD-094 lesson (do not confuse a reported operating point with the restoration ceiling). The worst-case cost
// is what it always was, because the sweep's bound is what it always was: rounds * (window + cores * getter gap).
// Cost and bounds: one core of six busy for about a fifth of a second at worst, once per start, and only on a start
// whose cores all read under the band. The thread holds this processor (KeSetSystemAffinityThreadEx, which the user
// thread of a READBACK escape also admits) so the load cannot wander between cores. It stays at PASSIVE_LEVEL and
// preemptible, and it sends nothing: every message here is the
// getter 0x43, which changes nothing in the chip and passes the hot gate. The caller holds the SMU owner lock, so
// the probe adds no mailbox traffic of any other kind and keeps the documented one-getter-per-10-ms rate. The
// stage's slow 100 ms rate is for the FIRST traffic of a start, which has answered 11 messages by now.
// CoreMHz carries the stage's own answers in and the highest of both out: a probe that measures less than the
// stage did changes nothing.
static void CpuBoostProbe(BC250_DEVICE* Device, ULONG* CoreMHz)
{
    ULONG round, i, value, answered = 0, probed = 0, top = 0;
    KAFFINITY affinity = (KAFFINITY)1 << KeGetCurrentProcessorNumber(), previous;

    previous = KeSetSystemAffinityThreadEx(affinity);
    for (round = 0; round < BC250_CPU_BOOST_PROBE_ROUNDS; round++) {
        if (round != 0 && !bc250_cpu_boost_probe_more(round - 1, answered)) break;
        CpuBusyWait(BC250_CPU_BOOST_PROBE_MS);
        for (i = 0; i < BC250_CPU_CORES; i++) {
            value = 0;
            if (NT_SUCCESS(CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CORE_MHZ, i, FALSE, TRUE,
                                      &value))) {
                probed++;
                if (value > CoreMHz[i]) CoreMHz[i] = value;
                if (value >= BC250_CPU_MIN_MHZ && value <= BC250_CPU_MAX_MHZ_LAB && value > answered)
                    answered = value;
            }
            CpuBusyWait(BC250_CPU_GETTER_GAP_MS);
        }
    }
    KeRevertToUserAffinityThreadEx(previous);
    for (i = 0; i < BC250_CPU_CORES; i++) if (CoreMHz[i] > top) top = CoreMHz[i];
    GuardLog("cpu: the boost probe kept one core busy and read %lu core clocks: %s%lu MHz", probed,
             answered ? "the highest observed core clock is " : "still no clock inside the band, highest ", top);
}

// Whether the stage owes a probe: the firmware's ceiling is still unknown and this driver has sent nothing, so a
// clock limit taken now could only be given back from the P-state table, which is the BD-094 cut. A hot part owes
// nothing either: the probe makes heat, and the only thing it would buy is the clock control, which the start can
// refuse. The next read stage of the same start probes again when the part is cool. Under Lock.
static BOOLEAN CpuBoostUnknown(BC250_CPU_STATE* s, _In_opt_ const ULONG* Pstate, const ULONG* CoreMHz)
{
    struct bc250_cpu_baseline read;
    KIRQL irql;
    LONG temperature;
    BOOLEAN hot;
    if (s->Applied.max_given || s->Applied.uv_given || s->Applied.temp_given) return FALSE;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    temperature = s->Snap.TemperatureMc;
    hot = (s->Snap.TemperatureValid && temperature >= BC250_CLOCK_HOT_MC) ? TRUE : FALSE;
    KeReleaseSpinLock(&s->SnapLock, irql);
    bc250_cpu_baseline_read((const unsigned int*)Pstate, Pstate != NULL ? BC250_CPU_PSTATES : 0u,
                            (const unsigned int*)CoreMHz, BC250_CPU_CORES, &s->BaselineRead, &read);
    if (!bc250_cpu_boost_probe_needed(&read)) return FALSE;
    if (hot) {
        GuardLog("cpu: the boost probe is not run at %ld.%ld C (gate %lu C): the clock control stays refused",
                 temperature / 1000, (temperature < 0 ? -temperature : temperature) % 1000 / 100,
                 (ULONG)(BC250_CLOCK_HOT_MC / 1000));
        return FALSE;
    }
    return TRUE;
}

// The read stage: everything the surface can answer without changing anything. It is also the gate: until it has
// answered, no setter is admitted (rule 2 at the head of this file), and the Full form is what records the
// baseline. GapMs is BC250_CPU_MESSAGE_GAP_MS for the first stage of a start, so that the first traffic this
// project has ever sent on queue 3 keeps the documented one-message-per-100-ms rate, and the getter gap after
// that. Every message here is a getter, so all of them pass the hot gate: a read changes nothing.
static NTSTATUS CpuReadStage(BC250_DEVICE* Device, BOOLEAN Full, ULONG GapMs)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    ULONG mv = 0, gpuMv = 0, cap = 0, features = 0, i;
    ULONG coreMHz[BC250_CPU_CORES], pstate[BC250_CPU_PSTATES];
    NTSTATUS status;
    KIRQL irql;

    RtlZeroMemory(coreMHz, sizeof(coreMHz));
    RtlZeroMemory(pstate, sizeof(pstate));
    if (!SmuCpuBegin(&Device->Smu)) return STATUS_DEVICE_BUSY;
    status = CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CPU_MV, 0, FALSE, TRUE, &mv);
    if (NT_SUCCESS(status)) {
        CpuWait(GapMs);
        (void)CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_GPU_MV, 0, FALSE, TRUE, &gpuMv);
        CpuWait(GapMs);
        (void)CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CAP_C, 0, FALSE, TRUE, &cap);
        for (i = 0; i < BC250_CPU_CORES; i++) {
            CpuWait(GapMs);
            (void)CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CORE_MHZ, i, FALSE, TRUE,
                             &coreMHz[i]);
        }
        if (Full) {
            for (i = 0; i < BC250_CPU_PSTATES; i++) {
                CpuWait(GapMs);
                (void)CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_PSTATE_MHZ, i, FALSE, TRUE,
                                 &pstate[i]);
            }
            CpuWait(GapMs);
            (void)CpuMessage(Device, BC250_CPU_QUEUE_GFX, BC250_CPU_MSG_GET_ENABLED_FEATURES, 0, FALSE, TRUE,
                             &features);
            // BD-295: a later start of the boot takes the boot record as its baseline, before the probe decides.
            CpuAdoptBootRecord(s);
            // The P-state table has answered, so the two tops of this stage are known: with no boost answer among
            // them the stage owes the probe (BD-094), and it runs inside this same sequence.
            if (CpuBoostUnknown(s, pstate, coreMHz)) CpuBoostProbe(Device, coreMHz);
        }
    }
    SmuCpuEnd(&Device->Smu);
    if (!NT_SUCCESS(status)) return status;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->Snap.VoltageMv = mv;
    s->Snap.GpuVoltageMv = gpuMv;
    s->Snap.CapC = cap;
    for (i = 0; i < BC250_CPU_CORES; i++) s->Snap.CoreMHz[i] = coreMHz[i];
    if (Full) {
        for (i = 0; i < BC250_CPU_PSTATES; i++) s->Snap.PstateMHz[i] = pstate[i];
        s->Snap.Features = features;
    }
    KeReleaseSpinLock(&s->SnapLock, irql);
    // The caller holds Lock, so this is the one place the baseline can be recorded from a complete answer. A stage
    // without the P-state table may only raise the clock of a baseline the full stage recorded (CpuRecordBaseline).
    CpuRecordBaseline(s, cap, Full ? pstate : NULL, coreMHz);
    return STATUS_SUCCESS;
}

// What the shim judges a trial by. WHEA events and the load's own wrong answers are not visible from here: the
// caller that drives the load counts them and passes them in on the escape (0.7.211), and it also says whether
// it was loading the part at all, because an idle core sits a gigahertz under any limit and clock stretching is
// judged over a loaded sample alone. Target names the clock the cores should reach: the applied limit, or, with
// no limit applied, the baseline the read stage recorded - the firmware's own ceiling is what stretching is
// measured against, and 0.7.210 passed 0 there, which turned the sign off in every undervolt-only search.
static void CpuSample(BC250_DEVICE* Device, const struct bc250_cpu_settings* Target, BOOLEAN Loaded,
                      ULONG Whea, ULONG Checksum, struct bc250_cpu_sample* Sample)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    ULONG i;
    KIRQL irql;
    RtlZeroMemory(Sample, sizeof(*Sample));
    KeAcquireSpinLock(&s->SnapLock, &irql);
    Sample->voltage_mv = s->Snap.VoltageMv;
    for (i = 0; i < BC250_CPU_CORES; i++) Sample->core_mhz[i] = s->Snap.CoreMHz[i];
    Sample->temperature_mc = s->Snap.TemperatureMc;
    Sample->temperature_valid = s->Snap.TemperatureValid ? 1 : 0;
    KeReleaseSpinLock(&s->SnapLock, irql);
    Sample->cores = BC250_CPU_CORES;
    Sample->target_mhz = Target->max_given ? Target->max_mhz : (s->BaselineValid ? s->BaselineRead.table_mhz : 0u);
    Sample->loaded = Loaded ? 1 : 0;
    Sample->whea_events = Whea;
    Sample->checksum_errors = Checksum;
}

// The one place a change reaches the chip: the shim's plan, in the shim's order, one message per gap, with the
// voltage read back after it. A refusal in the middle leaves what the earlier steps did in place and says so;
// Applied then names exactly the steps that went through, because that is what the chip has.
//
// Restore (0.7.211) marks the way back: every step then passes the hot gate, and the owner sends it even when
// the part's temperature cannot be read, because a trial left in the chip with nothing watching it is the worse
// of the two states. An ordinary request passes the gate only for the steps bc250_cpu_plan_ex marked cools.
//
// The voltage is also read between the steps whenever a step that lowers it is followed by one that raises it
// (the undervolt before a lab clock): the reading that matters there is the one taken BEFORE the clock goes up.
// Joint (0.7.216.7): the joint power arm's own change. Its plan must be the clock limit alone, one step, or nothing
// is sent; its two messages go through SmuCpuJointMessage (CpuMessageEx).
static NTSTATUS CpuApplyEx(BC250_DEVICE* Device, const struct bc250_cpu_settings* To, const char* Why,
                           enum bc250_cpu_error* Error, BOOLEAN Restore, BOOLEAN Joint)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_plan plan;
    struct bc250_cpu_settings applied;
    NTSTATUS status = STATUS_SUCCESS;
    NTSTATUS capRead = STATUS_PENDING;      // BD-321: STATUS_PENDING = the cap was not read back
    ULONG i, mv = 0, capNow = 0;
    BOOLEAN capSent = FALSE;
    enum bc250_cpu_error error;

    RtlZeroMemory(&plan, sizeof(plan));
    applied = s->Applied;
    error = bc250_cpu_plan_ex(&applied, To, s->Lab ? 1 : 0, s->OcTier, s->WideUv ? 1 : 0, &plan);
    if (Error != NULL) *Error = error;
    if (error == BC250_CPU_ERROR_NOTHING) {
        // Nothing to send is not a failure, and it is never silent: a revert whose target is already in force
        // must say so, or a receipt records a change that did not happen (0.7.210 reverted this way on the
        // first trial of every start, and the undervolt stayed in the chip).
        GuardLog("cpu: %s sends nothing: the chip already has what it asks for", Why);
        return STATUS_SUCCESS;
    }
    if (error != BC250_CPU_OK) return STATUS_INVALID_PARAMETER;
    // Never take a control this start could not give back (0.7.216.24, BD-094). A clock limit is given back from
    // the baseline, and a baseline without a per-core answer names the P-state table's top alone, which is UNDER
    // the firmware's own boost: sending it back is the cut that held unit A at 3200 MHz until a restart. The read
    // stage makes the firmware answer the ceiling (CpuBoostProbe); when even that failed, the limit is refused
    // here instead, and the processor keeps the clocks its own firmware chooses. A restore always goes out: it is
    // the way back out of the chip, and nothing else would take a change out of it.
    if (!Restore) {
        for (i = 0; i < plan.count; i++) {
            if (plan.step[i].kind != BC250_CPU_STEP_CLOCK) continue;
            if (s->BaselineValid && s->BaselineRead.boost_given) break;
            if (Error != NULL) *Error = BC250_CPU_ERROR_NO_CEILING;
            GuardLog("cpu: %s asks for a clock limit of %lu MHz and this start does not know the firmware's own "
                     "ceiling", Why, To->max_given ? To->max_mhz : 0u);
            GuardLog("cpu: %s is refused: the way back could only be the P-state top %lu MHz, under the boost "
                     "(BD-094)", Why, s->BaselineValid ? s->BaselineRead.table_mhz : 0u);
            return STATUS_INVALID_DEVICE_STATE;
        }
    }
    if (Joint && (plan.count != 1 || plan.step[0].kind != BC250_CPU_STEP_CLOCK)) {
        GuardLog("cpu: %s is not the clock limit alone (%lu steps): nothing is sent", Why, plan.count);
        return STATUS_INVALID_PARAMETER;
    }
    if (!SmuCpuBegin(&Device->Smu)) return STATUS_DEVICE_BUSY;
    for (i = 0; i < plan.count; i++) {
        if (i) CpuWait(BC250_CPU_MESSAGE_GAP_MS);
        status = CpuMessageEx(Device, plan.step[i].queue, plan.step[i].message, plan.step[i].parameter, TRUE,
                              Restore || plan.step[i].cools ? TRUE : FALSE, Joint, NULL);
        if (!NT_SUCCESS(status)) break;
        // The chip has this step now, whatever happens to the next one.
        if (plan.step[i].kind == BC250_CPU_STEP_CLOCK) { applied.max_given = 1; applied.max_mhz = To->max_mhz; }
        else if (plan.step[i].kind == BC250_CPU_STEP_UV) { applied.uv_given = 1; applied.uv_steps = To->uv_steps; }
        else if (plan.step[i].kind == BC250_CPU_STEP_TEMP) {
            applied.temp_given = 1;
            applied.temp_c = To->temp_c;
            capSent = TRUE;
        }
        // The undervolt is in place and another step follows: read the voltage now and stop here if it is not a
        // voltage this driver understands, so that a raise never goes out over an operating point nobody knows.
        // The plan puts the undervolt step before a clock raise exactly so that this reading comes first.
        if (plan.step[i].kind == BC250_CPU_STEP_UV && i + 1 < plan.count) {
            CpuWait(BC250_CPU_MESSAGE_GAP_MS);
            status = CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CPU_MV, 0, FALSE, TRUE, &mv);
            if (!NT_SUCCESS(status)) break;
            if (mv > BC250_CPU_REFUSE_MV || mv < BC250_CPU_PLAUSIBLE_MIN_MV || mv > BC250_CPU_PLAUSIBLE_MAX_MV) {
                GuardLog("cpu: %s read %lu mV back after the undervolt, outside %lu..%lu (refusal line %lu)",
                         Why, mv, (ULONG)BC250_CPU_PLAUSIBLE_MIN_MV, (ULONG)BC250_CPU_PLAUSIBLE_MAX_MV,
                         (ULONG)BC250_CPU_REFUSE_MV);
                GuardLog("cpu: %s the steps that raise the voltage are NOT sent", Why);
                status = STATUS_DEVICE_CONFIGURATION_ERROR;
                break;
            }
        }
    }
    // BD-321: the cap that the chip holds after the cap step. Without this read the surface shows the 0x40 answer of
    // the last read stage, which is the value from BEFORE the write (100 C after a cold boot, while 87 C is in force).
    // A joint plan is the clock limit alone, so it never gets here. The voltage read below stays the last message.
    if (NT_SUCCESS(status) && capSent) {
        CpuWait(BC250_CPU_MESSAGE_GAP_MS);
        capRead = CpuMessage(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CAP_C, 0, FALSE, TRUE, &capNow);
    }
    if (NT_SUCCESS(status)) {
        CpuWait(BC250_CPU_MESSAGE_GAP_MS);
        status = CpuMessageEx(Device, BC250_CPU_QUEUE_CPU, BC250_CPU_MSG_READ_CPU_MV, 0, FALSE, TRUE, Joint, &mv);
    }
    SmuCpuEnd(&Device->Smu);
    s->Applied = applied;
    if (capSent && capRead != STATUS_PENDING) {
        KIRQL irql;
        // 0 when the read was refused, as the read stage leaves it: "no answer", never the stale value.
        KeAcquireSpinLock(&s->SnapLock, &irql);
        s->Snap.CapC = NT_SUCCESS(capRead) ? capNow : 0;
        KeReleaseSpinLock(&s->SnapLock, irql);
        if (!NT_SUCCESS(capRead))
            GuardLog("cpu: %s sent the cap of %lu C and the read back of the cap was refused 0x%08X: the cap in force "
                     "is not known", Why, applied.temp_c, capRead);
        else if (capNow != applied.temp_c)
            GuardLog("cpu: %s sent the cap of %lu C and the chip answers %lu C: the cap is NOT in force", Why,
                     applied.temp_c, capNow);
        else
            GuardLog("cpu: %s cap %lu C in force (read back)", Why, capNow);
    }
    if (NT_SUCCESS(status)) {
        KIRQL irql;
        KeAcquireSpinLock(&s->SnapLock, &irql);
        s->Snap.VoltageMv = mv;
        KeReleaseSpinLock(&s->SnapLock, irql);
        // The hard rule of this surface: a voltage above the refusal line, or one that is not a voltage at all,
        // fails the change, and the caller's own way back undoes it (every caller of a setter has one). The
        // reported bricking ceiling is 1325 mV and nothing here goes near it. A restore has no further way back,
        // so it says that instead of claiming an undo it cannot do.
        if (mv > BC250_CPU_REFUSE_MV || mv < BC250_CPU_PLAUSIBLE_MIN_MV || mv > BC250_CPU_PLAUSIBLE_MAX_MV) {
            GuardLog("cpu: %s read %lu mV back, outside %lu..%lu (refusal line %lu)", Why, mv,
                     (ULONG)BC250_CPU_PLAUSIBLE_MIN_MV, (ULONG)BC250_CPU_PLAUSIBLE_MAX_MV,
                     (ULONG)BC250_CPU_REFUSE_MV);
            GuardLog("cpu: %s voltage refusal: %s", Why,
                     Restore ? "this WAS the way back, and the next cold boot is the last one"
                             : "the settings before it come back now");
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }
    CpuLogSettings(Why, &applied);
    GuardLog("cpu: %s sent %lu of %lu steps, %lu mV back: 0x%08X", Why, i, plan.count, mv, status);
    return status;
}

static NTSTATUS CpuApply(BC250_DEVICE* Device, const struct bc250_cpu_settings* To, const char* Why,
                         enum bc250_cpu_error* Error, BOOLEAN Restore)
{
    return CpuApplyEx(Device, To, Why, Error, Restore, FALSE);
}

// The way back to a named state (0.7.211). *Before is what the caller wants back - the state before a trial, or
// nothing given at all for a reset - and bc250_cpu_restore_target names every control this driver has sent, out
// of *Before, the recorded baseline or the firmware's own default. Without that step a target that gives nothing
// inherits what is applied (bc250_cpu_plan_ex), the plan is empty, and the chip keeps the trial while the log says
// it came back: that was the defect of 0.7.210, and it is the reason this function exists.
static NTSTATUS CpuRestoreTo(BC250_DEVICE* Device, const struct bc250_cpu_settings* Before, const char* Why)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings back;
    RtlZeroMemory(&back, sizeof(back));
    if (!bc250_cpu_restore_target(&s->Applied, Before, s->BaselineValid ? &s->Baseline : NULL, &back)) {
        GuardLog("cpu: %s cannot name the clock limit to go back to - no clock answered this start", Why);
        GuardLog("cpu: %s the applied limit of %lu MHz STAYS in the chip until a restart", Why,
                 s->Applied.max_mhz);
    }
    return CpuApply(Device, &back, Why, NULL, TRUE);
}

// The next serial of the trial. It steps over 0, because 0 is the serial of a start that has had no trial and the
// answer a caller sends when it names no trial, so a wrap must not make a running trial look unnamed (CpuKeepLocked).
static ULONG CpuNextSerial(ULONG Serial)
{
    return Serial + 1u != 0u ? Serial + 1u : 1u;
}

// A trial is over: taken back, kept, or refused at the stop. The guided search walks inside one trial, so it is over
// too. A search step after this would judge settings that the chip no longer has, and would send the next undervolt
// with no deadline over it. What the search found stays for the reply. Under Lock and SnapLock.
static void CpuTrialOver(BC250_CPU_STATE* S)
{
    S->OnTrial = FALSE;
    S->TrialDeadline = 0;
    S->TrialSerial = CpuNextSerial(S->TrialSerial);
    S->Search.running = 0;
}

// A revert does not fail halfway: it sends the plan back to the state before the trial and, when a step is
// refused, says so loudly and stays owed. RevertOwed keeps the worker trying every BC250_CPU_REVERT_RETRY_MS,
// because the one thing that must not happen is a trial nobody takes back: a hot part, a busy GPU and a mailbox
// timeout are all states that pass by themselves, and 0.7.210 cleared the trial at the first refusal and never
// looked again.
static void CpuRevert(BC250_DEVICE* Device, const char* Why)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    KIRQL irql;
    NTSTATUS status = CpuRestoreTo(Device, &s->TrialBefore, Why);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->Snap.Reverts++;
    CpuTrialOver(s);
    s->RevertOwed = NT_SUCCESS(status) ? FALSE : TRUE;
    if (!NT_SUCCESS(status)) s->Snap.RevertFailures++;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!NT_SUCCESS(status)) {
        GuardLog("cpu: the revert (%s) did NOT go through 0x%08X; it stays owed and runs again every %lu ms",
                 Why, status, (ULONG)BC250_CPU_REVERT_RETRY_MS);
        KeSetEvent(&s->Wake, IO_NO_INCREMENT, FALSE);
    }
}

// One attempt at an owed revert, from the worker alone and under Lock. The target cannot drift: Applied names
// what the chip has and TrialBefore what it must go back to, both unchanged until a revert succeeds.
static void CpuRevertRetry(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    KIRQL irql;
    NTSTATUS status;
    ULONG attempts;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    attempts = ++s->Snap.RevertRetries;
    KeReleaseSpinLock(&s->SnapLock, irql);
    status = CpuRestoreTo(Device, &s->TrialBefore, "the owed revert");
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->RevertOwed = NT_SUCCESS(status) ? FALSE : TRUE;
    if (!NT_SUCCESS(status)) s->Snap.RevertFailures++;
    KeReleaseSpinLock(&s->SnapLock, irql);
    // One line for the first attempt and then one in ten: a part that stays hot must not fill the log ring.
    if (NT_SUCCESS(status)) GuardLog("cpu: the owed revert went through at attempt %lu", attempts);
    else if (attempts == 1 || attempts % 10 == 0)
        GuardLog("cpu: the owed revert is still refused 0x%08X at attempt %lu", status, attempts);
}

// ---- the joint power arm (0.7.216.7) ----------------------------------------------------------------------------
// The DPM governor's thread decides (bc250_joint_step, behind DpmJointGovernor, default on) and writes the cap it
// wants into JointWantMHz; the worker alone sends it, under Lock, through CpuApplyEx with Joint set. The arm therefore
// has every rule any other change has - the plan's order, the voltage readback with its refusal line, the hot gate,
// the sequence flag, the allowlist and the argument range - and one rule lifted: the busy gate, for its two messages
// alone (smu.h, SmuCpuJointMessage). Applied names the arm's cap while it is in force, because that is what the chip
// has; JointBefore names what was applied before it, and the release restores exactly that through
// bc250_cpu_restore_target, as a revert does. The operator comes first: a SET, a RESET and a search release the cap
// before they run, and the arm takes no cap while a trial, a search or an owed revert is open.

C_ASSERT(BC250_JOINT_MIN_MHZ == BC250_CPU_MIN_MHZ);

// What the governor reads each tick: whether the surface can take a cap now, and the limit the cap is measured from.
// Under Lock.
static void CpuJointPublish(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    const struct bc250_cpu_settings* from =
        InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0) ? &s->JointBefore : &s->Applied;
    ULONG base = 0;
    BOOLEAN ready;
    KIRQL irql;
    if (from->max_given) base = from->max_mhz;
    else if (s->BaselineValid && s->Baseline.max_given) base = s->Baseline.max_mhz;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    ready = s->Enabled && s->Created && s->Start == BC250_CPU_START_PROVEN && !s->OnTrial && !s->RevertOwed &&
            !s->LeftoverOwed && !s->Search.running;
    KeReleaseSpinLock(&s->SnapLock, irql);
    // The arm takes no cap it could only release as the P-state table's top (0.7.216.24, BD-094): with no limit
    // applied the release goes back to the baseline, and a baseline without a per-core answer is under the
    // firmware's own boost. CpuApplyEx refuses such a cap as well; this keeps the governor from asking.
    if (!from->max_given && !(s->BaselineValid && s->BaselineRead.boost_given)) ready = FALSE;
    if (s->JointFault || s->JointPaused || CpuAdapterDown(Device) || base < BC250_CPU_MIN_MHZ) ready = FALSE;
    InterlockedExchange(&s->JointBaseMHz, (LONG)base);
    InterlockedExchange(&s->JointReady, ready ? 1 : 0);
}

// The cap out of the chip: back to JointBefore, as a restore (every step passes the hot gate). JointAppliedMHz is
// cleared once the chip has the limit back, whatever the readback after it said. Under Lock.
static NTSTATUS CpuJointRelease(BC250_DEVICE* Device, const char* Why)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings back;
    NTSTATUS status;
    if (!InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0)) return STATUS_SUCCESS;
    RtlZeroMemory(&back, sizeof(back));
    if (!bc250_cpu_restore_target(&s->Applied, &s->JointBefore, s->BaselineValid ? &s->Baseline : NULL, &back)) {
        // Not reachable: the arm takes no cap without a base it can name (CpuJointPublish).
        GuardLog("cpu: %s cannot name the limit to go back to; the cap of %lu MHz stays", Why, s->Applied.max_mhz);
        return STATUS_INVALID_DEVICE_STATE;
    }
    status = CpuApplyEx(Device, &back, Why, NULL, TRUE, TRUE);
    if (s->Applied.max_given == back.max_given && s->Applied.max_mhz == back.max_mhz) {
        InterlockedExchange(&s->JointAppliedMHz, 0);
        RtlZeroMemory(&s->JointBefore, sizeof(s->JointBefore));
    }
    return status;
}

// One piece of the arm's work, from the worker alone, under Lock: the cap the governor wants into the chip, or out of
// it. A refusal is tried again after BC250_CPU_JOINT_RETRY_MS (the hot gate refuses a step up on a hot part, a
// timeout passes); a cap whose voltage readback fails turns the arm off for this start and goes out again.
static void CpuJointService(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    ULONG want, applied, base, refusals;
    ULONGLONG now = KeQueryInterruptTime();
    NTSTATUS status;

    CpuJointPublish(Device);
    if (CpuAdapterDown(Device)) return;
    want = (ULONG)InterlockedCompareExchange(&s->JointWantMHz, 0, 0);
    applied = (ULONG)InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0);
    base = (ULONG)InterlockedCompareExchange(&s->JointBaseMHz, 0, 0);
    if (!InterlockedCompareExchange(&s->JointReady, 0, 0)) want = 0;        // not ready: a release, or nothing
    if (want && (want < BC250_CPU_MIN_MHZ || want >= base)) want = 0;      // the policy never asks for this
    if (want == applied || now < s->JointNextTry) return;
    if (!want) status = CpuJointRelease(Device, "the joint arm's release");
    else {
        struct bc250_cpu_settings to;
        if (!applied) s->JointBefore = s->Applied;
        RtlZeroMemory(&to, sizeof(to));
        to.max_given = 1;
        to.max_mhz = want;
        // A lower limit cools and passes the hot gate (bc250_cpu_plan_ex marks it); a step back up waits for a cool part.
        status = CpuApplyEx(Device, &to, applied && want > applied ? "the joint arm's step up" : "the joint arm's cap",
                            NULL, FALSE, TRUE);
        if (s->Applied.max_given && s->Applied.max_mhz == want) {
            InterlockedExchange(&s->JointAppliedMHz, (LONG)want);
            if (!NT_SUCCESS(status)) {
                s->JointFault = TRUE;
                GuardLog("cpu: the joint arm's cap of %lu MHz failed its readback 0x%08X: the arm is off for this start",
                         want, status);
                (void)CpuJointRelease(Device, "the joint arm's fault");
            }
        } else if (!applied) RtlZeroMemory(&s->JointBefore, sizeof(s->JointBefore));
    }
    if (NT_SUCCESS(status)) {
        InterlockedIncrement(&s->JointSends);
        s->JointNextTry = 0;
    } else {
        refusals = (ULONG)InterlockedIncrement(&s->JointRefusals);
        s->JointNextTry = now + 10000ull * BC250_CPU_JOINT_RETRY_MS;
        if (refusals == 1 || refusals % 10 == 0)
            GuardLog("cpu: the joint arm's change to %lu MHz is refused 0x%08X (refusal %lu), again in %lu ms", want,
                     status, refusals, (ULONG)BC250_CPU_JOINT_RETRY_MS);
    }
    CpuJointPublish(Device);
}

// TRUE while the worker owes the arm a change it can make: the poll keeps running until it is made.
static BOOLEAN CpuJointOwed(BC250_CPU_STATE* S)
{
    ULONG want = (ULONG)InterlockedCompareExchange(&S->JointWantMHz, 0, 0);
    if (S->JointPaused) return FALSE;       // the power path owns the mailbox; CpuResume clears the cap's record
    if (!InterlockedCompareExchange(&S->JointReady, 0, 0)) want = 0;
    return want != (ULONG)InterlockedCompareExchange(&S->JointAppliedMHz, 0, 0) ? TRUE : FALSE;
}

// The operator's SET, RESET and SEARCH_BEGIN take the cap out first, so that what they record as "before" is the
// operator's own state and never the arm's. Under Lock. FALSE when the cap could not go: the operation is refused.
static BOOLEAN CpuJointYield(BC250_DEVICE* Device, ULONG Op)
{
    NTSTATUS status;
    if (Op != BC250_CPU_OP_SET && Op != BC250_CPU_OP_RESET && Op != BC250_CPU_OP_SEARCH_BEGIN) return TRUE;
    if (!InterlockedCompareExchange(&Device->Cpu.JointAppliedMHz, 0, 0)) return TRUE;
    status = CpuJointRelease(Device, "the operator's request");
    if (InterlockedCompareExchange(&Device->Cpu.JointAppliedMHz, 0, 0)) {
        GuardLog("cpu: the joint arm's cap did not go 0x%08X: the operator's op %lu is refused", status, Op);
        return FALSE;
    }
    return TRUE;
}

// The settings of a start into the chip, from the worker alone, under Lock, after a read stage that answered. They
// are the stored settings and, when no cap is stored, the default temperature cap BC250_CPU_TEMP_DEFAULT_C
// (bc250_cpu_start_target, 2026-11-04, BD-180). The default is not a stored value: s->Stored keeps saying what is on
// disk, the guard's marks name the stored values alone, and CpuLastReason is written only for a start that had
// stored values, as before. The default cap tightens the firmware's own 100 C, so its one step cools and passes the
// hot gate. On a board that is not a BC-250 nothing here runs: the SMU owner admits no message there (BoardAllowed).
static void CpuApplyStart(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    const BOOLEAN stored = (s->Stored.max_given || s->Stored.uv_given || s->Stored.temp_given) ? TRUE : FALSE;
    const char* why = stored ? "the stored settings" : "the default cap";
    enum bc250_cpu_error error = BC250_CPU_OK;
    struct bc250_cpu_settings start;
    NTSTATUS status;

    bc250_cpu_start_target(&s->Stored, &start);
    if (!s->Stored.temp_given)
        GuardLog("cpu: no temperature cap is stored: the default of %lu C goes in", (ULONG)BC250_CPU_TEMP_DEFAULT_C);
    // A clock limit this start could not give back is left OUT of the plan, and the rest of the settings still go
    // in (0.7.216.24, BD-094). CpuApplyEx refuses a whole plan that carries such a step, which is right for a
    // request an operator sent and wrong here: the undervolt and the temperature cap have nothing to do with the
    // ceiling, and losing them would turn one refused control into three. s->Stored itself does not move, so the
    // surface still reports what is on disk.
    if (start.max_given && !(s->BaselineValid && s->BaselineRead.boost_given)) {
        GuardLog("cpu: the stored clock limit of %lu MHz is left out: this start does not know "
                 "the firmware's own ceiling (BD-094); the rest of the settings go in", start.max_mhz);
        start.max_given = 0;
        start.max_mhz = 0;
    }
    status = CpuApply(Device, &start, why, &error, FALSE);
    if (stored) CpuStoreLogged(CPU_SETTING_REASON, NT_SUCCESS(status) ? CPU_REASON_OK : CPU_REASON_HARDWARE);
    if (!NT_SUCCESS(status)) {
        struct bc250_cpu_settings none;
        // CpuApply stops in the middle of its plan, so the steps before the refusal ARE in the chip. This undoes
        // them, and the log then names what is left if even that does not go through.
        GuardLog("cpu: %s did not go through 0x%08X (error %d); the steps that did are undone now", why, status,
                 (int)error);
        RtlZeroMemory(&none, sizeof(none));
        (void)CpuRestoreTo(Device, &none, "the start settings failed");
    }
}

// One attempt at the leftover of an earlier start (BD-295), from the worker alone, under Lock, after a read stage
// that answered. The target names every control, as `cpu reset` does: the baseline's clock limit (the boot record's,
// when this start adopted one), no undervolt and the default cap. Nobody knows what the chip holds - CpuStart zeroed
// Applied, and the earlier start's settings are still in the chip - so Applied is cleared before each attempt, and
// the plan then sends every step, as a restore: each one passes the hot gate. A refusal keeps every setter refused
// (BC250_CPU_ERROR_LEFTOVER), and the worker tries again every BC250_CPU_REVERT_RETRY_MS, as for an owed revert. On
// success the mark goes, and the stored settings of this start follow: a leftover is owed only from CpuStart (and
// across CpuResumeEx), and the start sequence of the worker sends the restore in place of CpuApplyStart, so the
// start settings are always still owed when the restore goes through.
static void CpuLeftoverService(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings every, none, back;
    NTSTATUS status;
    ULONG attempts;
    KIRQL irql;

    RtlZeroMemory(&every, sizeof(every));
    RtlZeroMemory(&none, sizeof(none));
    RtlZeroMemory(&back, sizeof(back));
    every.max_given = every.uv_given = every.temp_given = 1;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    attempts = ++s->Snap.RevertRetries;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!bc250_cpu_restore_target(&every, &none, s->BaselineValid ? &s->Baseline : NULL, &back)) {
        // No clock answered in this boot: the leftover clock limit cannot be named, so the surface stays shut.
        status = STATUS_INVALID_DEVICE_STATE;
    } else {
        RtlZeroMemory(&s->Applied, sizeof(s->Applied));
        status = BC250_CPU_LAB_FAULT(BC250_CPU_LAB_FAULT_LEFTOVER)
                     ? STATUS_IO_DEVICE_ERROR : CpuApply(Device, &back, "the leftover restore", NULL, TRUE);
    }
    KeAcquireSpinLock(&s->SnapLock, &irql);
    if (NT_SUCCESS(status)) s->LeftoverOwed = FALSE;
    else s->Snap.RevertFailures++;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!NT_SUCCESS(status)) {
        if (attempts == 1 || attempts % 10 == 0)
            GuardLog("cpu: the leftover restore is refused 0x%08X at attempt %lu: every setter stays refused, again "
                     "in %lu ms", status, attempts, (ULONG)BC250_CPU_REVERT_RETRY_MS);
        return;
    }
    CpuLeftoverClear();
    GuardLog("cpu: the leftover of an earlier start is back at the boot baseline (attempt %lu): clock %lu MHz, "
             "cap %lu C", attempts, back.max_mhz, back.temp_c);
    CpuApplyStart(Device);
}

// ---- the worker thread ------------------------------------------------------------------------------------------
// It owns the start sequence (the read stage, the stored values, the core mask) and every trial's deadline. Nothing
// else in this file sends a message without holding Lock, and the thread holds it for one piece of work at a time.

static KSTART_ROUTINE CpuThread;
static void CpuThread(_In_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_CPU_STATE* s = &device->Cpu;
    PVOID objects[2];
    LARGE_INTEGER timeout;
    ULONGLONG nextRetry = 0;        // when an owed revert may be tried again
    ULONGLONG nextStart = 0;        // BD-297: when a start read stage that did not answer may be tried again
    ULONG startTries = 0;           // BD-297: read stage attempts of the pending start work

    objects[0] = &s->StopEvent;
    objects[1] = &s->Wake;
    timeout.QuadPart = -10000ll * (LONGLONG)CPU_START_DELAY_MS;
    if (KeWaitForSingleObject(&s->StopEvent, Executive, KernelMode, FALSE, &timeout) != STATUS_TIMEOUT) {
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }
    for (;;) {
        BOOLEAN work, onTrial, over = FALSE, owed, joint, leftover, starting;
        KIRQL irql;
        CpuLock(s);
        // While the adapter is paused or the owner is gone, the worker does nothing at all: the start work stays
        // owed and a deadline that passes is served at the next wake-up with the mailbox back.
        work = s->Start == BC250_CPU_START_OWED && !CpuAdapterDown(device) && KeQueryInterruptTime() >= nextStart;
        if (work) {
            // The read stage first, always: it is what admits every setter of this start, and it is also what
            // records the baseline. The first queue 3 traffic of a start keeps the slow rate.
            // The BD-297 lab arm (LabCpuRevertFault bit 4, lab flavour only) refuses the first one. FALSE in the
            // release flavour.
            NTSTATUS status = BC250_CPU_LAB_FAULT(BC250_CPU_LAB_FAULT_START_READ)
                ? STATUS_IO_DEVICE_ERROR : CpuReadStage(device, TRUE, BC250_CPU_MESSAGE_GAP_MS);
            BOOLEAN answered = NT_SUCCESS(status) ? TRUE : FALSE;
            startTries++;
            // BD-297: the start work stays owed until the read stage answers or the attempts run out. Up to
            // 0.7.216.109 one refusal ended the start, and the default cap and the stored settings never went in.
            if (answered) s->Start = BC250_CPU_START_PROVEN;
            else if (startTries >= BC250_CPU_START_TRIES) s->Start = BC250_CPU_START_MISSED;
            if (answered || startTries == 1u || s->Start != BC250_CPU_START_OWED)
                GuardLog("cpu: the read stage %s (0x%08X, attempt %lu of %lu): %lu mV, GPU %lu mV, cap %lu C",
                         answered ? "answered" : "did NOT answer", status, startTries,
                         (ULONG)BC250_CPU_START_TRIES, device->Cpu.Snap.VoltageMv, device->Cpu.Snap.GpuVoltageMv,
                         device->Cpu.Snap.CapC);
            if (s->Start == BC250_CPU_START_OWED) {
                nextStart = KeQueryInterruptTime() + 10000ull * BC250_CPU_REVERT_RETRY_MS;
                if (startTries == 1u)
                    GuardLog("cpu: the start read stage is tried again every %lu ms; the start settings wait for it",
                             (ULONG)BC250_CPU_REVERT_RETRY_MS);
            } else {
                startTries = 0;
                nextStart = 0;
            }
            if (s->Start == BC250_CPU_START_MISSED) {
                GuardLog("cpu: the start read stage did not answer in %lu attempts: start settings and default cap "
                         "NOT applied; a readback that answers runs the start", (ULONG)BC250_CPU_START_TRIES);
                CpuStoreLogged(CPU_SETTING_REASON, CPU_REASON_NOT_PROVEN);
            } else if (answered) {
                // CpuReadStage has recorded the baseline from what the firmware answered, or adopted the boot
                // record. Applied was empty up to here: this start had sent nothing yet. When an earlier start of
                // this boot left settings in the chip, the boot baseline goes back first (BD-295), and the stored
                // settings and the default cap follow it. Otherwise they go in now.
                if (s->LeftoverOwed) {
                    CpuLeftoverService(device);
                    nextRetry = KeQueryInterruptTime() + 10000ull * BC250_CPU_REVERT_RETRY_MS;
                } else CpuApplyStart(device);
                // The core mask is the CU mode's shape: sent now, visible after the next restart.
                if (s->CoreMask == BC250_CPU_MASK_FULL) {
                    if (SmuCpuBegin(&device->Smu)) {
                        status = CpuSendFullCoreMask(device);
                        SmuCpuEnd(&device->Smu);
                        GuardLog("cpu: core mask 0x%02X (%lu cores) sent: 0x%08X; the count changes at the next "
                                 "restart", s->CoreMask, bc250_cpu_mask_cores(s->CoreMask), status);
                    }
                }
            }
        }
        KeAcquireSpinLock(&s->SnapLock, &irql);
        onTrial = s->OnTrial;
        owed = s->RevertOwed;
        leftover = s->LeftoverOwed;
        if (onTrial && KeQueryInterruptTime() >= s->TrialDeadline) over = TRUE;
        KeReleaseSpinLock(&s->SnapLock, irql);
        if (over && !CpuAdapterDown(device)) {
            GuardLog("cpu: the trial window is over; the settings before it come back");
            CpuRevert(device, "trial over");
            nextRetry = KeQueryInterruptTime() + 10000ull * BC250_CPU_REVERT_RETRY_MS;
        } else if (owed && !CpuAdapterDown(device) && KeQueryInterruptTime() >= nextRetry) {
            // The one state this surface must not settle in: a change in the chip that the driver has said it
            // took back. The part cools, the GPU goes quiet, and then this goes through (0.7.211).
            CpuRevertRetry(device);
            nextRetry = KeQueryInterruptTime() + 10000ull * BC250_CPU_REVERT_RETRY_MS;
        } else if (leftover && s->Start == BC250_CPU_START_PROVEN && !CpuAdapterDown(device) && KeQueryInterruptTime() >= nextRetry) {
            // BD-295: the leftover of an earlier start is owed the same way, and nothing else of this surface
            // runs until it goes through.
            CpuLeftoverService(device);
            nextRetry = KeQueryInterruptTime() + 10000ull * BC250_CPU_REVERT_RETRY_MS;
        }
        // The joint power arm (0.7.216.7) after the operator's own work: a trial's deadline and an owed revert come
        // first, and the arm takes no cap while either is open (CpuJointPublish). With DpmJointGovernor 0 nothing
        // ever writes JointWantMHz, so this publishes the readiness and sends nothing.
        CpuJointService(device);
        KeAcquireSpinLock(&s->SnapLock, &irql);
        owed = s->RevertOwed;
        leftover = s->LeftoverOwed && s->Start == BC250_CPU_START_PROVEN;
        KeReleaseSpinLock(&s->SnapLock, irql);
        joint = CpuJointOwed(s);
        starting = s->Start == BC250_CPU_START_OWED && startTries > 0u && !CpuAdapterDown(device);
        CpuUnlock(s);
        timeout.QuadPart = -10000ll * (LONGLONG)BC250_CPU_POLL_MS;
        if (KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE,
                                     onTrial || over || owed || joint || leftover || starting ? &timeout : NULL,
                                     NULL) ==
            STATUS_WAIT_0)
            break;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// ---- the start, the stop and the confirmation -------------------------------------------------------------------

void CpuInitialize(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    RtlZeroMemory(s, sizeof(*s));
    KeInitializeMutex(&s->Lock, 0);
    KeInitializeSpinLock(&s->SnapLock);
    KeInitializeEvent(&s->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&s->Wake, SynchronizationEvent, FALSE);
    s->TrialMs = BC250_CPU_TRIAL_MS;
    s->CoreMask = BC250_CPU_MASK_STOCK;
}

static VOID CpuPowerCallback(PVOID Context, PVOID Argument1, PVOID Argument2);

// StartDevice, after DpmStart: the registry, the guard's marks and, if this machine opted in, the worker thread.
// No mailbox message runs here; the thread sends the first one CPU_START_DELAY_MS later. PASSIVE_LEVEL.
void CpuStart(BC250_DEVICE* Device)
{
    static const struct bc250_cpu_settings none = {0};
    BC250_CPU_STATE* s = &Device->Cpu;
    OBJECT_ATTRIBUTES attributes;
    HANDLE handle;
    NTSTATUS status;
    ULONG tune = 0, lab = 0, value = 0, pending = 0, confirmed = 0, mask = 0, corePending = 0, coreConfirmed = 0;
    BOOLEAN pendingPresent, corePendingPresent, maskPresent, dropped = FALSE;

    CpuLock(s);
    if (s->Created) { CpuUnlock(s); return; }
    RtlZeroMemory(&s->Applied, sizeof(s->Applied));
    RtlZeroMemory(&s->Stored, sizeof(s->Stored));
    RtlZeroMemory(&s->Baseline, sizeof(s->Baseline));
    RtlZeroMemory(&s->BaselineRead, sizeof(s->BaselineRead));
    RtlZeroMemory(&s->Search, sizeof(s->Search));
    s->BaselineValid = s->OnTrial = s->RevertOwed = FALSE;
    s->Start = BC250_CPU_START_NONE;
    s->LeftoverOwed = FALSE;
    s->BootRecord = CPU_BOOT_RECORD_UNREAD;
    s->Confirmed = s->CoreConfirmed = FALSE;
    s->Mark = s->CoreMark = BC250_CPU_MARK_NONE;
    s->TrialDeadline = 0;
    s->Generation = Device->StartHealth.Generation;
    s->CoreMask = BC250_CPU_MASK_STOCK;
    s->CoreMaskStored = 0;
    // The joint power arm starts with no cap and no fault; the governor's thread may already run (DpmStart is first)
    // and reads JointReady 0 until this start's read stage has answered.
    InterlockedExchange(&s->JointWantMHz, 0);
    InterlockedExchange(&s->JointAppliedMHz, 0);
    InterlockedExchange(&s->JointReady, 0);
    InterlockedExchange(&s->JointBaseMHz, 0);
    InterlockedExchange(&s->JointSends, 0);
    InterlockedExchange(&s->JointRefusals, 0);
    s->JointFault = s->JointPaused = FALSE;
    RtlZeroMemory(&s->JointBefore, sizeof(s->JointBefore));
    s->JointNextTry = 0;
    KeClearEvent(&s->StopEvent);
    s->WideUv = FALSE;
    InterlockedExchange(&s->WideUvActive, 0);
    if (!Device->Smu.BoardAllowed) {
        s->Enabled = FALSE;
        s->Lab = FALSE;
        s->OcTier = 0;
        s->TrialMs = BC250_CPU_TRIAL_MS;
        GuardLog("cpu: board provider not admitted: read-only, no thread, no message");
        CpuUnlock(s);
        return;
    }
    (void)CpuQueryPresent(CPU_SETTING_TUNE, &tune);
    (void)CpuQueryPresent(CPU_SETTING_LAB, &lab);
    s->Enabled = (tune == 1) && Device->FullWddm && Device->Smu.Online && Device->Smu.CpuOnline;
    s->Lab = lab == 1;
    s->OcTier = Device->OcTier;     // OcTierStart ran before this start of the CPU surface
    {
        ULONG wideUv = 0;
        (void)CpuQueryPresent(CPU_SETTING_WIDE_UV, &wideUv);
        s->WideUv = (s->Enabled && wideUv == 1u) ? TRUE : FALSE;
    }
    InterlockedExchange(&s->WideUvActive, s->WideUv ? 1 : 0);
    if (CpuQueryPresent(CPU_SETTING_TRIAL, &value) && value) {
        if (value < BC250_CPU_TRIAL_MIN_MS) value = BC250_CPU_TRIAL_MIN_MS;
        if (value > BC250_CPU_TRIAL_MAX_MS) value = BC250_CPU_TRIAL_MAX_MS;
        s->TrialMs = value;
    } else s->TrialMs = BC250_CPU_TRIAL_MS;
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_CPU)) {
        s->Enabled = FALSE;
        s->WideUv = FALSE;
        InterlockedExchange(&s->WideUvActive, 0);
    }
    if (!s->Enabled) {
        GuardLog("cpu: the CPU surface is off (CpuTune %lu, WDDM %u, SMU %u, queue 3 %u): read-only, no thread, "
                 "no message", tune, Device->FullWddm ? 1u : 0u, Device->Smu.Online ? 1u : 0u,
                 Device->Smu.CpuOnline ? 1u : 0u);
        if (tune == 1) CpuStoreLogged(CPU_SETTING_REASON, CPU_REASON_OFF);
        CpuUnlock(s);
        return;
    }
    // The stored settings, all or nothing: a value outside its range refuses the whole set, because a half-applied
    // set is a state nobody chose.
    CpuReadStored(&s->Stored);
    pendingPresent = CpuQueryPresent(CPU_SETTING_PENDING, &pending);
    (void)CpuQueryPresent(CPU_SETTING_CONFIRMED, &confirmed);
    maskPresent = CpuQueryPresent(CPU_SETTING_CORE_MASK, &mask);
    corePendingPresent = CpuQueryPresent(CPU_SETTING_CORE_PENDING, &corePending);
    (void)CpuQueryPresent(CPU_SETTING_CORE_CONFIRMED, &coreConfirmed);
    // A failed safety-record read is not a missing pending marker. All startup
    // inputs are read before any fallback edits or CPU worker can run.
    if (!DriverStateGroupEnabled(AMDGPU_STATE_GROUP_CPU)) {
        s->Enabled = FALSE;
        s->WideUv = FALSE;
        InterlockedExchange(&s->WideUvActive, 0);
        RtlZeroMemory(&s->Stored, sizeof(s->Stored));
        GuardLog("cpu: state read refused, no settings changed and no worker started");
        CpuUnlock(s);
        return;
    }
    if (s->Stored.max_given || s->Stored.uv_given || s->Stored.temp_given) {
        enum bc250_cpu_error error = bc250_cpu_settings_check_ex(&s->Stored, s->Lab ? 1 : 0, s->OcTier, s->WideUv ? 1 : 0);
        if (pendingPresent) {
            GuardLog("cpu: the stored settings (mark 0x%08X) ran a start that never became healthy: they are "
                     "deleted and the shipped settings stand", pending);
            (void)CpuStoreSettings(s, &none);
            CpuStoreLogged(CPU_SETTING_REASON, CPU_REASON_UNCONFIRMED);
            dropped = TRUE;
        } else if (error != BC250_CPU_OK) {
            GuardLog("cpu: the stored settings are refused (error %d): the shipped settings stand", (int)error);
            CpuStoreLogged(CPU_SETTING_REASON, CPU_REASON_REFUSED);
            RtlZeroMemory(&s->Stored, sizeof(s->Stored));
            dropped = TRUE;
        } else if (!NT_SUCCESS(GuardStoreSetting(CPU_SETTING_PENDING, CpuMark(&s->Stored)))) {
            GuardLog("cpu: the pending mark is not durable: the stored settings are not applied this start");
            CpuStoreLogged(CPU_SETTING_REASON, CPU_REASON_REGISTRY);
            RtlZeroMemory(&s->Stored, sizeof(s->Stored));
            dropped = TRUE;
        } else {
            s->Mark = BC250_CPU_MARK_PENDING;
            s->Confirmed = confirmed == CpuMark(&s->Stored);
            CpuLogSettings("stored", &s->Stored);
        }
    } else if (pendingPresent) {
        CpuDeleteLogged(CPU_SETTING_PENDING);
    }
    // The core mask, with its own two marks: a mask that the firmware took and the machine then did not survive
    // comes back as the stock mask.
    s->CoreMaskStored = maskPresent ? mask : 0;
    if (maskPresent && bc250_cpu_mask_allowed(mask) && mask != BC250_CPU_MASK_STOCK) {
        if (corePendingPresent) {
            GuardLog("cpu: core mask 0x%02X ran a start that never became healthy: the stock mask comes back", mask);
            // The readback reports the store as it is now, not the mask that this start dropped (BD-368: unit A
            // read "0xFF stored" for one start after the drop).
            (void)CpuStoreStockMask(s);
            s->CoreMask = BC250_CPU_MASK_STOCK;
        } else if (!NT_SUCCESS(GuardStoreSetting(CPU_SETTING_CORE_PENDING, mask))) {
            GuardLog("cpu: the core mask's pending mark is not durable: the stock mask runs");
            s->CoreMask = BC250_CPU_MASK_STOCK;
        } else {
            s->CoreMark = BC250_CPU_MARK_PENDING;
            s->CoreConfirmed = coreConfirmed == mask;
            s->CoreMask = mask;
        }
    } else if (corePendingPresent) {
        CpuDeleteLogged(CPU_SETTING_CORE_PENDING);
    }
    // BD-295: what an earlier start of this boot left in the chip. Its stop wrote a mark; and stored settings that
    // this start dropped may be in the chip when an earlier start of the boot sent them (the boot record says one
    // ran). Either way the worker sends the boot baseline back before anything else, and every setter waits for it.
    if (CpuLeftoverRead()) s->LeftoverOwed = TRUE;
    if (dropped && !s->LeftoverOwed && CpuBootRecordPresent()) {
        GuardLog("cpu: an earlier start of this boot may have sent the dropped settings: the boot baseline goes "
                 "back first");
        s->LeftoverOwed = TRUE;
    }
    s->Cores = (ULONG)KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    s->CoreMaskInForce = bc250_cpu_mask_in_force(s->Cores);
    s->Threads = s->Cores;
    s->Start = BC250_CPU_START_OWED;
    // BD-369: without the registration a restart before the healthy milestone drops the stored values, as a start
    // that ends without a word does. A notification waits on the lock that this start holds.
    status = PowerNotifyRegister(&s->Power, CpuPowerCallback, Device);
    if (!NT_SUCCESS(status))
        GuardLog("cpu: \\Callback\\PowerState registration 0x%08X: an early restart drops the stored values", status);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&handle, THREAD_ALL_ACCESS, &attributes, NULL, NULL, CpuThread, Device);
    if (NT_SUCCESS(status)) {
        status = ObReferenceObjectByHandle(handle, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID*)&s->Thread, NULL);
        if (!NT_SUCCESS(status)) {
            KeSetEvent(&s->StopEvent, IO_NO_INCREMENT, FALSE);
            (void)ZwWaitForSingleObject(handle, FALSE, NULL);
            s->Thread = NULL;
        }
        ZwClose(handle);
    }
    if (NT_SUCCESS(status)) s->Created = TRUE;
    else {
        s->WideUv = FALSE;
        InterlockedExchange(&s->WideUvActive, 0);
        GuardLog("cpu: the worker thread did NOT start 0x%08X: the surface stays read-only", status);
    }
    // A pair of lines: one is 171 characters at its widest, over the 159 a log line holds (guardlog-width).
    GuardLog("cpu: the surface is on (CpuTune 1%s%s), trial window %lu ms",
             s->Lab ? ", CpuLab 1" : "", s->WideUv ? ", CpuWideUv 1" : "", s->TrialMs);
    GuardLog("cpu: the surface sees %lu processors (mask 0x%02X in force), stored core mask 0x%02X%s", s->Cores,
             s->CoreMaskInForce, s->CoreMask, s->Created ? "" : " - without a worker thread");
    CpuUnlock(s);
}

// StopDevice (before SmuOwnerStop) and RemoveDevice. A trial never outlives the driver that watches it: the
// settings before it come back here, while the mailbox is still ours. Settings somebody kept stay in the chip and
// on disk: the next start reads them back. What stays in the chip and the next start would not name - a revert the
// firmware refused, the joint arm's cap - leaves the leftover mark (BD-295). PASSIVE_LEVEL, idempotent.
void CpuStop(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    BOOLEAN onTrial, owed, labFault;
    ULONG what = 0;
    KIRQL irql;

    // Before the lock: the unregistration waits for a notification in progress, and that notification takes the lock.
    PowerNotifyUnregister(&s->Power);
    CpuLock(s);
    if (!s->Created) {
        s->WideUv = FALSE;
        InterlockedExchange(&s->WideUvActive, 0);
        CpuUnlock(s);
        CpuLogSummary(Device);
        return;
    }
    CpuUnlock(s);
    KeSetEvent(&s->StopEvent, IO_NO_INCREMENT, FALSE);
    (void)KeWaitForSingleObject(s->Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(s->Thread);
    CpuLock(s);
    s->Thread = NULL;
    s->Created = FALSE;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    onTrial = s->OnTrial;
    owed = s->RevertOwed;
    KeReleaseSpinLock(&s->SnapLock, irql);
    // The BD-295 lab arm (LabCpuRevertFault bit 1, lab flavour only): this revert is refused before any message
    // goes out, the way a hot part or a busy GPU refuses it. FALSE in the release flavour.
    labFault = FALSE;
    if (onTrial || owed) labFault = BC250_CPU_LAB_FAULT(BC250_CPU_LAB_FAULT_STOP_REVERT);
    if (labFault) {
        KeAcquireSpinLock(&s->SnapLock, &irql);
        if (onTrial) s->Snap.Reverts++;
        CpuTrialOver(s);
        s->RevertOwed = TRUE;
        s->Snap.RevertFailures++;
        KeReleaseSpinLock(&s->SnapLock, irql);
    } else if (onTrial) CpuRevert(Device, "stop");
    else if (owed) CpuRevertRetry(Device);          // the thread is gone: this is the last attempt there is
    KeAcquireSpinLock(&s->SnapLock, &irql);
    owed = s->RevertOwed;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (owed)
        GuardLog("cpu: a revert is still owed at the stop; the applied settings stay in the chip until the "
                 "next cold boot or the next start of this boot");
    // The joint arm's cap does not outlive the driver that set it (0.7.216.7). A trial cannot be open at the same
    // time (the arm takes no cap during one), so this is the only change left to take back.
    if (InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0) && !CpuAdapterDown(Device)) {
        NTSTATUS status = CpuJointRelease(Device, "stop");
        if (InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0))
            GuardLog("cpu: the joint arm's cap of %lu MHz stays in the chip after the stop 0x%08X; a lower limit "
                     "is the safe side", (ULONG)InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0), status);
    }
    // BD-295: what stays in the chip and the next start of this boot would not name. Kept settings are not on this
    // list: the next start reads them from the disk and sends them again.
    if (owed) what |= CPU_LEFTOVER_REVERT;
    if (InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0)) what |= CPU_LEFTOVER_JOINT;
    if (s->LeftoverOwed) what |= CPU_LEFTOVER_EARLIER;
    if (what) CpuLeftoverWrite(s, what);
    s->Start = BC250_CPU_START_NONE;
    s->WideUv = FALSE;
    InterlockedExchange(&s->WideUvActive, 0);
    CpuJointPublish(Device);
    CpuUnlock(s);
    CpuLogSummary(Device);
}

// Before a transition out of D0 (pnp.c, before DpmPause): a trial does not cross a power transition. The revert
// runs here, while the mailbox is still ours; the worker then sends nothing until the adapter is back, because
// every one of its messages goes through the governor's paused flag below. PASSIVE_LEVEL.
void CpuPause(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    BOOLEAN onTrial, owed;
    KIRQL irql;
    if (!s->Created) return;
    CpuLock(s);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    onTrial = s->OnTrial;
    owed = s->RevertOwed;
    RtlZeroMemory(&s->Search, sizeof(s->Search));
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (onTrial) {
        GuardLog("cpu: the trial ends with the power transition; the settings before it come back");
        CpuRevert(Device, "power down");
    } else if (owed) CpuRevertRetry(Device);        // the worker sends nothing in D3: try while the mailbox is ours
    // The joint arm's cap goes too, while the mailbox is ours, and no new one is taken until CpuResume (0.7.216.7).
    s->JointPaused = TRUE;
    if (InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0)) (void)CpuJointRelease(Device, "power down");
    CpuJointPublish(Device);
    CpuUnlock(s);
}

// After a successful return to D0 (pnp.c, beside DpmResume). Nothing of this surface survives the transition in
// the chip: the firmware is back at its own values, so the cached Applied, the proven mark and the recorded
// baseline all describe a state that is gone (0.7.211; without this the driver reported an undervolt the chip
// did not have, and re-applying it was refused as "this setting is in use already"). The worker therefore owes
// the whole start sequence again: the read stage, the new baseline and the stored settings. PASSIVE_LEVEL.
static void CpuResumeEx(BC250_DEVICE* Device, BOOLEAN Joint)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    KIRQL irql;
    if (!s->Created) return;
    CpuLock(s);
    RtlZeroMemory(&s->Applied, sizeof(s->Applied));
    RtlZeroMemory(&s->Baseline, sizeof(s->Baseline));
    RtlZeroMemory(&s->BaselineRead, sizeof(s->BaselineRead));
    s->BaselineValid = FALSE;
    // BD-295: the next full read stage adopts the boot record again. A leftover of an earlier start stays owed: the
    // restore costs three messages, and nothing here proves that the transition took it out of the chip.
    s->BootRecord = CPU_BOOT_RECORD_UNREAD;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->OnTrial = FALSE;
    s->TrialDeadline = 0;
    s->RevertOwed = FALSE;          // what it would have put back is gone from the chip with the power
    RtlZeroMemory(&s->TrialBefore, sizeof(s->TrialBefore));
    RtlZeroMemory(&s->Search, sizeof(s->Search));
    KeReleaseSpinLock(&s->SnapLock, irql);
    s->Start = BC250_CPU_START_OWED;
    // The joint arm's cap is gone from the chip with the rest; the arm waits for the read stage again (0.7.216.7).
    InterlockedExchange(&s->JointAppliedMHz, 0);
    RtlZeroMemory(&s->JointBefore, sizeof(s->JointBefore));
    s->JointNextTry = 0;
    s->JointPaused = Joint ? FALSE : TRUE;
    CpuJointPublish(Device);
    CpuUnlock(s);
    KeSetEvent(&s->Wake, IO_NO_INCREMENT, FALSE);
    GuardLog("cpu: the power transition is over; the read stage and the stored settings run again%s",
             Joint ? "" : " (the joint arm stays off: the governor is paused)");
}

void CpuResume(BC250_DEVICE* Device)
{
    CpuResumeEx(Device, TRUE);
}

// BD-293: after a failed power transaction the governor stays paused, so the joint arm has no governor to follow.
// The read stage, the stored settings and the temperature cap go in all the same. PASSIVE_LEVEL.
void CpuResumeAlone(BC250_DEVICE* Device)
{
    CpuResumeEx(Device, FALSE);
}

// The core mask's half of a confirmation, with the surface lock held: the pending mark away first, the confirmed
// mark second. Two callers: CpuConfirm for the mask that this start sent, and the CORES request for a mask that is
// set when the start is already at its healthy milestone (BD-368).
static void CpuConfirmCoreLocked(BC250_CPU_STATE* s, _In_z_ const char* Why)
{
    NTSTATUS core = STATUS_SUCCESS;
    if (s->CoreMark == BC250_CPU_MARK_NONE) return;
    // A mark that a system transition took back (CpuSystemPower) is off the disk already.
    if (s->CoreMark == BC250_CPU_MARK_PENDING) core = GuardDeleteSetting(CPU_SETTING_CORE_PENDING);
    if (NT_SUCCESS(core)) {
        s->CoreMark = BC250_CPU_MARK_NONE;
        core = GuardStoreSetting(CPU_SETTING_CORE_CONFIRMED, s->CoreMask);
        if (NT_SUCCESS(core)) s->CoreConfirmed = TRUE;
    }
    GuardLog("cpu: core mask 0x%02X confirmed by %s: 0x%08X", s->CoreMask, Why, core);
}

// A durably confirmed start confirms this surface's two guards, in the guard's order: the pending mark away first,
// the confirmed mark second. Its own failure costs a reconfirmation at the next start, never this confirmation.
// BD-368: start_health.c calls it in the confirmation tail of StartHealthRequest, after the CU mode and the DPM
// confirmation. Until then it had no caller, so each pending mark stayed and the next start dropped the stored values.
NTSTATUS CpuConfirm(BC250_DEVICE* Device, _In_z_ const char* Why)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    NTSTATUS status = STATUS_SUCCESS;
    CpuLock(s);
    if (s->Mark != BC250_CPU_MARK_NONE) {
        ULONG mark = CpuMark(&s->Stored);
        if (s->Mark == BC250_CPU_MARK_PENDING) status = GuardDeleteSetting(CPU_SETTING_PENDING);
        if (NT_SUCCESS(status)) {
            s->Mark = BC250_CPU_MARK_NONE;
            status = GuardStoreSetting(CPU_SETTING_CONFIRMED, mark);
            if (NT_SUCCESS(status)) s->Confirmed = TRUE;
        }
        GuardLog("cpu: the stored settings (mark 0x%08X) confirmed by %s: 0x%08X", mark, Why, status);
    }
    CpuConfirmCoreLocked(s, Why);
    CpuUnlock(s);
    return status;
}

// BD-369. The start of a system power transition on a start with no fault takes the two pending marks of this start
// back, and the return to S0 writes them again. No confirmed mark is written. A mark is for a start that ends without
// a word: a hang, a bugcheck, a power cut. A Windows that shuts down or restarts in order is none of these, however
// short the start was, and nothing is confirmed by it: the next start writes its marks again and needs its own
// milestone or its own orderly end. A sleep takes the marks back in the same way, and the return to S0 gives them
// back, so a machine that dies after the resume is still a start that never became healthy. A shutdown that Windows
// begins and the machine does not finish loses this start's guard: the same exposure as each start that passed its
// milestone has.
// Unit A lost a kept core mask twice to a restart inside the first minute of a start, which is also the restart
// that eight cores need after each cold boot. The first fix called this from the adapter's DxgkDdiSetPowerState,
// and unit A did not run it at a restart (power_notify.h). PASSIVE_LEVEL, idempotent in each direction.
static void CpuSystemPower(BC250_DEVICE* Device, BOOLEAN Down)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    NTSTATUS status;
    CpuLock(s);
    if (Down) {
        if (s->Mark != BC250_CPU_MARK_PENDING && s->CoreMark != BC250_CPU_MARK_PENDING) {
            // Nothing to take back.
        } else if (!StartHealthUnfaulted(Device)) {
            GuardLog("cpu: system power transition on a start with a fault: the pending marks stay");
        } else {
            if (s->Mark == BC250_CPU_MARK_PENDING) {
                status = GuardDeleteSetting(CPU_SETTING_PENDING);
                if (NT_SUCCESS(status)) s->Mark = BC250_CPU_MARK_WITHDRAWN;
                GuardLog("cpu: system power transition, the pending mark of the settings is taken back: 0x%08X",
                         status);
            }
            if (s->CoreMark == BC250_CPU_MARK_PENDING) {
                status = GuardDeleteSetting(CPU_SETTING_CORE_PENDING);
                if (NT_SUCCESS(status)) s->CoreMark = BC250_CPU_MARK_WITHDRAWN;
                GuardLog("cpu: system power transition, the pending mark of the core mask is taken back: 0x%08X",
                         status);
            }
        }
    } else {
        if (s->Mark == BC250_CPU_MARK_WITHDRAWN) {
            status = GuardStoreSetting(CPU_SETTING_PENDING, CpuMark(&s->Stored));
            s->Mark = NT_SUCCESS(status) ? BC250_CPU_MARK_PENDING : BC250_CPU_MARK_NONE;
            GuardLog("cpu: back in S0, the pending mark of the settings is written again: 0x%08X", status);
        }
        if (s->CoreMark == BC250_CPU_MARK_WITHDRAWN) {
            status = GuardStoreSetting(CPU_SETTING_CORE_PENDING, s->CoreMaskStored);
            s->CoreMark = NT_SUCCESS(status) ? BC250_CPU_MARK_PENDING : BC250_CPU_MARK_NONE;
            GuardLog("cpu: back in S0, the pending mark of the core mask is written again: 0x%08X", status);
        }
    }
    CpuUnlock(s);
}

// \Callback\PowerState, one registration per start with the device as the context (power_notify.h). The registry
// needs PASSIVE_LEVEL: a notification above it changes nothing, and the marks stay as the guard wrote them.
static VOID CpuPowerCallback(PVOID Context, PVOID Argument1, PVOID Argument2)
{
    if ((ULONG_PTR)Argument1 != PO_CB_SYSTEM_STATE_LOCK || Context == NULL) return;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    CpuSystemPower((BC250_DEVICE*)Context, Argument2 == NULL);
}

void CpuLogSummary(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    BC250_CPU_SNAP snap;
    KIRQL irql;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    snap = s->Snap;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!s->Enabled && !snap.Reads && !snap.Writes) return;     // nothing to say on a machine that opted out
    // Four lines, by the rule of the guardlog-width gate: the state and voltages line is 207 characters at its
    // widest and the counter line 166, and a log line holds 159 (BD-070). Every line begins "cpu: summary", so
    // a reader takes the block and not one line of it.
    GuardLog("cpu: summary %s%s%s %lu mV (GPU %lu mV)",
             s->Enabled ? "on" : "off", s->Start == BC250_CPU_START_PROVEN ? ", queue 3 proven" : ", queue 3 silent",
             s->OnTrial ? ", on trial" : "", snap.VoltageMv, snap.GpuVoltageMv);
    if (s->LeftoverOwed) GuardLog("cpu: summary the leftover of an earlier start is still owed (BD-295)");
    GuardLog("cpu: summary cap %lu C, cores %lu/%lu, mask 0x%02X in force, 0x%02X asked", snap.CapC,
             bc250_cpu_mask_cores(s->CoreMaskInForce), (ULONG)BC250_CPU_CORES, s->CoreMaskInForce, s->CoreMask);
    CpuLogSettings("summary applied", &s->Applied);
    GuardLog("cpu: summary reads %lu writes %lu refusals %lu reverts %lu",
             snap.Reads, snap.Writes, snap.Refusals, snap.Reverts);
    GuardLog("cpu: summary last queue %lu message 0x%02X argument 0x%08X status 0x%08X",
             snap.LastQueue, snap.LastMessage, snap.LastParameter, snap.LastStatus);
    // The joint power arm (0.7.216.7), only when it ever acted: a start with DpmJointGovernor 0 logs what 0.7.216.6 did.
    if (InterlockedCompareExchange(&s->JointSends, 0, 0) || InterlockedCompareExchange(&s->JointRefusals, 0, 0) ||
        InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0) || s->JointFault)
        GuardLog("cpu: summary joint cap %lu MHz (base %lu), %lu changes, %lu refused%s",
                 (ULONG)InterlockedCompareExchange(&s->JointAppliedMHz, 0, 0),
                 (ULONG)InterlockedCompareExchange(&s->JointBaseMHz, 0, 0),
                 (ULONG)InterlockedCompareExchange(&s->JointSends, 0, 0),
                 (ULONG)InterlockedCompareExchange(&s->JointRefusals, 0, 0),
                 s->JointFault ? ", off after a failed readback" : "");
}

// The three requests that change what is stored, each with the surface lock held (CpuRequest).

// KEEP. A disk that refuses the store changes nothing in this start: the trial goes on and ends at its deadline.
//
// Asked is the serial of the trial the caller shows a person, or 0 when it names none. The trial that a person sees
// is the trial that the keep stores: a second writer, or a step of the guided search, can replace the settings in the
// chip between the caller's read and this request, and the store would then put settings nobody confirmed on the
// disk. The comparison is inside the same acquisition that reads OnTrial, so no change can cross between the two.
static NTSTATUS CpuKeepLocked(BC250_CPU_STATE* s, ULONG Asked)
{
    NTSTATUS status;
    BOOLEAN onTrial, other;
    KIRQL irql;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    onTrial = s->OnTrial;
    other = (Asked != 0u && Asked != s->TrialSerial) ? TRUE : FALSE;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!onTrial) return STATUS_INVALID_DEVICE_STATE;
    if (other) {
        GuardLog("cpu: the KEEP is refused: it names trial %lu and another one runs", Asked);
        return STATUS_RETRY;
    }
    status = CpuStoreSettings(s, &s->Applied);
    CpuStoreLogged(CPU_SETTING_REASON, NT_SUCCESS(status) ? CPU_REASON_OK : CPU_REASON_REGISTRY);
    if (!NT_SUCCESS(status)) return status;
    KeAcquireSpinLock(&s->SnapLock, &irql);
    CpuTrialOver(s);
    KeReleaseSpinLock(&s->SnapLock, irql);
    CpuLogSettings("kept", &s->Stored);
    GuardLog("cpu: the settings are kept, mark 0x%08X; the next start applies them again and marks them pending until "
             "it is healthy", CpuMark(&s->Stored));
    return status;
}

// RESET. The shipped settings back into the chip, and the stored values off the disk. Every control this driver has
// sent is named by bc250_cpu_restore_target: the clock limit out of the baseline, no undervolt, and the cap at
// BC250_CPU_TEMP_DEFAULT_C (2026-11-04), which is also what the next start applies with nothing stored. A clock limit
// the baseline cannot name is reported and left: 0.7.210 substituted BC250_CPU_MAX_MHZ here, which raised the ceiling
// to 3600 MHz and called it a restore.
static NTSTATUS CpuResetLocked(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings none;
    NTSTATUS status, stored;
    KIRQL irql;
    RtlZeroMemory(&none, sizeof(none));
    status = CpuRestoreTo(Device, &none, "reset");
    stored = CpuStoreSettings(s, &none);
    CpuStoreLogged(CPU_SETTING_REASON, NT_SUCCESS(stored) ? CPU_REASON_NONE : CPU_REASON_REGISTRY);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->OnTrial = FALSE;
    s->TrialDeadline = 0;
    RtlZeroMemory(&s->Search, sizeof(s->Search));
    KeReleaseSpinLock(&s->SnapLock, irql);
    GuardLog("cpu: reset to the recorded baseline clock and the default cap of %lu C: 0x%08X, stored values 0x%08X",
             (ULONG)BC250_CPU_TEMP_DEFAULT_C, status, stored);
    return NT_SUCCESS(status) ? stored : status;
}

// CORES. The mask is a restart's business: it is written to the disk, and the processor count moves only at a reset.
// The full mask is sent now and the cores come up at the next Windows restart. The stock mask has no message (BD-368):
// it is stored, this driver stops sending the full mask, and the six-core count comes back at the next power-off,
// where the firmware starts from 0x77. The mark goes to the disk before the mask, and a mask that is not on the disk
// is not sent. A full mask that the firmware does not take goes off the disk again, so a request that reports an error
// does not bring eight cores at the next start. A mask that this start runs already is only sent again: the disk has it,
// and an error leaves it there.
static NTSTATUS CpuCoresLocked(BC250_DEVICE* Device, ULONG Mask)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    const BOOLEAN again = s->CoreMask == Mask && s->CoreMaskStored == Mask;
    NTSTATUS status = STATUS_SUCCESS;
    if (!bc250_cpu_mask_allowed(Mask)) return STATUS_INVALID_PARAMETER;
    if (Mask == BC250_CPU_MASK_STOCK) {
        status = CpuStoreStockMask(s);
        if (!NT_SUCCESS(status)) return status;
        s->CoreMask = Mask;
        GuardLog("cpu: core mask 0x%02X (%lu cores) stored on request, no message: the count changes at the next "
                 "power-off", Mask, bc250_cpu_mask_cores(Mask));
        return status;
    }
    if (!again) status = GuardStoreSetting(CPU_SETTING_CORE_PENDING, Mask);
    if (!again && NT_SUCCESS(status)) status = GuardStoreSetting(CPU_SETTING_CORE_MASK, Mask);
    if (NT_SUCCESS(status)) {
        if (SmuCpuBegin(&Device->Smu)) {
            status = CpuSendFullCoreMask(Device);
            SmuCpuEnd(&Device->Smu);
        } else status = STATUS_DEVICE_BUSY;
        GuardLog("cpu: core mask 0x%02X (%lu cores) sent on request: 0x%08X; the count changes at the next restart",
                 Mask, bc250_cpu_mask_cores(Mask), status);
    } else GuardLog("cpu: core mask 0x%02X is not on the disk 0x%08X: nothing is sent", Mask, status);
    if (!NT_SUCCESS(status)) {
        if (!again) (void)CpuStoreStockMask(s);
        return status;
    }
    if (!again) s->CoreMark = BC250_CPU_MARK_PENDING;       // the request owns the mark from here
    s->CoreMaskStored = s->CoreMask = Mask;
    // BD-368: the mark was written before the send, so a send that the machine does not survive gives the stock mask
    // back. The firmware took the mask and this start is at its healthy milestone (the rule of the CU mode's and the
    // DPM's own confirmation): the mark goes now, because the start's confirmation has run already and nothing else
    // would take it. Before the milestone the mark stays, and CpuConfirm takes it. The next start writes its own mark
    // before it sends the mask.
    {
        ULONGLONG ready = 0;
        if (StartHealthIsReady(Device, &ready) && ready == s->Generation)
            CpuConfirmCoreLocked(s, "the request, start healthy");
    }
    return status;
}

// ---- the escape ------------------------------------------------------------------------------------------------
// BC250_ESCAPE_RUN_CPU. Unlike every other escape of this driver, the write operations send mailbox messages, so
// display.c admits them only with HardwareAccess=1 (the Level Two exclusion) and an administrator, exactly as
// RUN_CLOCK's SET. READ is software state and takes NoAdapterSynchronization=1 alone.
//
// KEEP is the one write that sends nothing (0.7.213), so it takes NoAdapterSynchronization=1 as well, and that is
// what the CLI and the DLL now send for it: it copies Applied into Stored, writes seven values of the Parameters
// key - each one flushed to the disk (GuardStoreSetting) - and ends the trial under SnapLock. Seven registry
// flushes with the GPU scheduler suspended is what HardwareAccess asked the OS for, and this operation never
// needed it. The old flag word stays admitted for one release, for a CLI or DLL of 0.7.212 or older.
//
// Lock order: Readers (no wait) -> Lock -> SnapLock, with GuardLog and every registry write outside SnapLock. The
// worker thread takes Lock -> SnapLock and nothing else, so there is no cycle. A sequence of messages holds Lock
// but not the SMU owner lock, which SmuCpuMessage takes and releases per message, so the DPM governor's tick is
// never blocked for a whole sequence.
//
// The shape of a request: everything it asks for is read once into CPU_REQUEST_IN, two gates answer from that
// alone (CpuRequestAdmitted before the lock, CpuWriteRefused under it), one function serves each operation that
// needs one, and CpuReply writes the whole reply. Which lock owns each field of the reply is at CpuReplyState and
// CpuReplySnapshot.

// What a request asks for. The buffer is the caller's and a user thread may change it at any time, so every input
// is read once, here, and nothing after this reads Data again.
typedef struct _CPU_REQUEST_IN {
    ULONG Abi, Op, Given, Reserved0, Reserved1;
    ULONG TrialMs;                          // the trial window asked for; 0 takes the surface's own
    ULONG SearchSteps;                      // SEARCH_BEGIN: how many steps at most
    ULONG Serial;                           // KEEP: the trial the caller shows; 0 names none
    ULONG CoreMask;                         // CORES
    ULONG Whea, Checksum;                   // SET and SEARCH_STEP: the caller's own counters over the sample
    BOOLEAN Loaded;                         // the caller was loading the part over the sample
    ULONGLONG Generation;                   // the start the caller means
    struct bc250_cpu_settings Settings;     // SET: the three values, and which of them are given
} CPU_REQUEST_IN;

static void CpuRequestIn(const BC250_ESCAPE_CPU* Data, CPU_REQUEST_IN* In)
{
    RtlZeroMemory(In, sizeof(*In));
    In->Abi = Data->AbiVersion;
    In->Op = Data->Op;
    In->Given = Data->Given;
    In->Reserved0 = Data->Reserved[0];
    In->Reserved1 = Data->Reserved[1];
    In->TrialMs = Data->TrialMs;
    In->Serial = Data->Serial;
    In->CoreMask = Data->CoreMask;
    In->Whea = Data->WheaEvents;
    In->Checksum = Data->ChecksumErrors;
    In->Loaded = Data->Loaded ? TRUE : FALSE;
    In->Generation = Data->ExpectedGeneration;
    In->Settings.max_given = (In->Given & BC250_CPU_GIVEN_MAX) ? 1 : 0;
    In->Settings.max_mhz = Data->MaxMHz;
    In->Settings.uv_given = (In->Given & BC250_CPU_GIVEN_UV) ? 1 : 0;
    In->Settings.uv_steps = Data->UvSteps;
    In->SearchSteps = In->Settings.uv_steps ? In->Settings.uv_steps : BC250_CPU_SEARCH_MAX_STEPS;
    In->Settings.temp_given = (In->Given & BC250_CPU_GIVEN_TEMP) ? 1 : 0;
    In->Settings.temp_c = Data->TempC;
}

// READ: NoAdapterSynchronization alone. KEEP: that, or HardwareAccess for one release. Every other operation:
// HardwareAccess alone. Any other flag word is refused, per operation, and so is any other ABI, operation number or
// reserved word. CpuRequest has checked the size.
static BOOLEAN CpuRequestAdmitted(const CPU_REQUEST_IN* In, ULONG EscapeFlags)
{
    D3DDDI_ESCAPEFLAGS expectedRead = {0}, expectedWrite = {0};

    expectedRead.NoAdapterSynchronization = 1;
    expectedWrite.HardwareAccess = 1;
    if (In->Abi != BC250_CPU_ABI || In->Op > BC250_CPU_OP_SEARCH_STEP || In->Reserved0 || In->Reserved1) return FALSE;
    if (In->Op == BC250_CPU_OP_READ) return EscapeFlags == expectedRead.Value ? TRUE : FALSE;
    if (In->Op == BC250_CPU_OP_KEEP)
        return (EscapeFlags == expectedRead.Value || EscapeFlags == expectedWrite.Value) ? TRUE : FALSE;
    return EscapeFlags == expectedWrite.Value ? TRUE : FALSE;
}

// The window a trial gets: what the request asked for, or the surface's own, inside the bounds of the trial
// (docs/design/tuner.md). A SET and a search ask the same way.
static ULONG CpuTrialWindow(const BC250_CPU_STATE* S, ULONG Asked)
{
    ULONG window = Asked ? Asked : S->TrialMs;

    if (window < BC250_CPU_TRIAL_MIN_MS) window = BC250_CPU_TRIAL_MIN_MS;
    if (window > BC250_CPU_TRIAL_MAX_MS) window = BC250_CPU_TRIAL_MAX_MS;
    return window;
}

// A trial is in the chip: the deadline the kernel owns, a new serial, and the worker woken to watch it. A SET and
// the first step of a search both end here. Neither names the revert target: the caller recorded TrialBefore
// before it sent anything, because a trial that is already running keeps the target of the first one. Under Lock.
static void CpuTrialStart(BC250_CPU_STATE* S, ULONG Window)
{
    KIRQL irql;

    KeAcquireSpinLock(&S->SnapLock, &irql);
    S->OnTrial = TRUE;
    S->TrialDeadline = KeQueryInterruptTime() + 10000ull * Window;
    S->TrialSerial = CpuNextSerial(S->TrialSerial);
    KeReleaseSpinLock(&S->SnapLock, irql);
    KeSetEvent(&S->Wake, IO_NO_INCREMENT, FALSE);
}

// One step of the guided search into the chip: what is applied, with this step's undervolt. A refused step takes
// the trial back at once, as every other refused setter of this surface does. SEARCH_BEGIN sends the first step
// and SEARCH_STEP every later one, by this one rule. Under Lock.
//
// A step that went through is a new trial: the chip holds settings that nobody has shown a person yet, so the serial
// moves here too. Without it a search that walked from step 1 to step 2 kept the serial of step 1, and a KEEP that
// named step 1 stored step 2 (the whole reason a KEEP carries a serial at all). SEARCH_BEGIN moves it twice, once
// here and once in CpuTrialStart; nothing counts the serial, so two steps at one instant cost nothing.
static NTSTATUS CpuSearchStepApply(BC250_DEVICE* Device, enum bc250_cpu_error* Error)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings to;
    NTSTATUS status;
    KIRQL irql;

    to = s->Applied;
    to.uv_given = 1;
    to.uv_steps = s->Search.step;
    status = CpuApply(Device, &to, "search step", Error, FALSE);
    if (!NT_SUCCESS(status)) {
        CpuRevert(Device, "the search step did not go through");
        return status;
    }
    KeAcquireSpinLock(&s->SnapLock, &irql);
    s->TrialSerial = CpuNextSerial(s->TrialSerial);
    KeReleaseSpinLock(&s->SnapLock, irql);
    return status;
}

// READBACK: the getters of both queues and no setter. It is admitted before the start's own read stage has
// answered, because it is the same traffic, so it also hands an unproven start back to the worker. Under Lock.
static NTSTATUS CpuReadbackLocked(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    NTSTATUS status;

    // The first full stage of a start keeps the slow rate, whether the worker's own stage answered or not: it is
    // what records the baseline, and it is the first queue 3 traffic this part ever sees.
    status = CpuReadStage(Device, TRUE, s->BaselineValid ? BC250_CPU_GETTER_GAP_MS : BC250_CPU_MESSAGE_GAP_MS);
    if (!NT_SUCCESS(status)) return status;
    if (s->Start == BC250_CPU_START_MISSED) {
        // BD-297: the worker gave up on this start's read stage, so the start apply never ran. The mailbox
        // answers now: the worker runs the whole start, with the default cap, at once.
        s->Start = BC250_CPU_START_OWED;
        KeSetEvent(&s->Wake, IO_NO_INCREMENT, FALSE);
        GuardLog("cpu: the readback answered after a start without proof: the start apply runs now");
    } else if (s->Start == BC250_CPU_START_OWED) KeSetEvent(&s->Wake, IO_NO_INCREMENT, FALSE);
    return status;
}

// SET: the request into the chip as a trial. Under Lock.
static NTSTATUS CpuSetLocked(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, enum bc250_cpu_error* Error)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    const ULONG window = CpuTrialWindow(s, In->TrialMs);
    NTSTATUS status;
    KIRQL irql;

    *Error = bc250_cpu_settings_check_ex(&In->Settings, s->Lab ? 1 : 0, s->OcTier, s->WideUv ? 1 : 0);
    if (*Error != BC250_CPU_OK) return STATUS_INVALID_PARAMETER;
    // A second SET inside a window keeps the first window's revert target: a chain of trials never leaves a
    // candidate behind as the thing the deadline falls back to.
    KeAcquireSpinLock(&s->SnapLock, &irql);
    if (!s->OnTrial) s->TrialBefore = s->Applied;
    KeReleaseSpinLock(&s->SnapLock, irql);
    status = CpuApply(Device, &In->Settings, "on trial", Error, FALSE);
    if (!NT_SUCCESS(status)) {
        CpuRevert(Device, "the trial did not go through");
        return status;
    }
    CpuTrialStart(s, window);
    GuardLog("cpu: the trial runs for %lu ms; the settings before it come back by themselves", window);
    return status;
}

// CANCEL: the settings before the trial back now instead of at the deadline. Under Lock.
static NTSTATUS CpuCancelLocked(BC250_DEVICE* Device)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    BOOLEAN onTrial;
    KIRQL irql;

    KeAcquireSpinLock(&s->SnapLock, &irql);
    onTrial = s->OnTrial;
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (!onTrial) return STATUS_INVALID_DEVICE_STATE;
    CpuRevert(Device, "cancelled");
    return STATUS_SUCCESS;
}

// SEARCH_BEGIN: the guided undervolt search records what it measures against and applies its first step as a
// trial. Under Lock.
static NTSTATUS CpuSearchBeginLocked(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, enum bc250_cpu_error* Error)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    ULONG window;
    NTSTATUS status;
    KIRQL irql;

    if (In->SearchSteps > BC250_CPU_SEARCH_MAX_STEPS) return STATUS_INVALID_PARAMETER;
    window = CpuTrialWindow(s, In->TrialMs);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    // The baseline clock is what a stretched core is judged against, so with no limit applied it is the
    // firmware's own ceiling from the read stage and not 0 (0.7.210 passed 0 and the sign died).
    bc250_cpu_search_begin(&s->Search, In->SearchSteps, BC250_CPU_SEARCH_LOAD_MS, s->Snap.VoltageMv,
                           s->Applied.max_given ? s->Applied.max_mhz
                           : (s->BaselineValid ? s->BaselineRead.table_mhz : 0u));
    (void)bc250_cpu_search_next(&s->Search, NULL);       // asks for step 1
    if (!s->OnTrial) s->TrialBefore = s->Applied;
    KeReleaseSpinLock(&s->SnapLock, irql);
    status = CpuSearchStepApply(Device, Error);
    if (!NT_SUCCESS(status)) return status;
    CpuTrialStart(s, window);
    GuardLog("cpu: the undervolt search begins at step %lu of at most %lu, %lu ms of load a step", s->Search.step,
             In->SearchSteps, (ULONG)BC250_CPU_SEARCH_LOAD_MS);
    return status;
}

// SEARCH_STEP: judge the step the caller has just loaded, then the next one or the baseline back. Under Lock.
static NTSTATUS CpuSearchStepLocked(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, enum bc250_cpu_error* Error)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_sample sample;
    enum bc250_cpu_search_action next;
    NTSTATUS status;
    KIRQL irql;

    if (!s->Search.running) return STATUS_INVALID_DEVICE_STATE;
    status = CpuReadStage(Device, FALSE, BC250_CPU_GETTER_GAP_MS);
    if (!NT_SUCCESS(status)) return status;
    CpuSample(Device, &s->Applied, In->Loaded, In->Whea, In->Checksum, &sample);
    KeAcquireSpinLock(&s->SnapLock, &irql);
    next = bc250_cpu_search_next(&s->Search, &sample);
    KeReleaseSpinLock(&s->SnapLock, irql);
    if (next == BC250_CPU_SEARCH_APPLY) return CpuSearchStepApply(Device, Error);
    CpuRevert(Device, "search done");
    GuardLog("cpu: the undervolt search stops: %lu steps tested, the deepest that passed is %lu, the one that "
             "failed did so with sign %lu", s->Search.tested, s->Search.best, s->Search.fail);
    return status;
}

// What refuses a write before anything is planned, in the order of the three rules at the head of this file.
// STATUS_SUCCESS admits the operation. Under Lock.
static NTSTATUS CpuWriteRefused(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, enum bc250_cpu_error* Error)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    const BOOLEAN setter = In->Op != BC250_CPU_OP_READBACK;     // a readback changes nothing in the chip

    if (In->Generation != s->Generation) return STATUS_RETRY;
    if (!s->Enabled || !s->Created) return STATUS_INVALID_DEVICE_STATE;
    if (CpuAdapterDown(Device)) return STATUS_DEVICE_NOT_READY;
    // The start's read stage and the start apply come before any setter (BD-297: a readback that answers proves
    // queue 3, but the default cap is not in the chip until the worker has sent it).
    if (setter && s->Start != BC250_CPU_START_PROVEN) return STATUS_DEVICE_NOT_READY;
    if (setter && s->LeftoverOwed) {
        // BD-295: the chip holds an earlier start's settings and the worker has not taken them back yet. A setter
        // planned from the zeroed Applied would be a plan over a state nobody knows, and a reset would send
        // nothing. A readback changes nothing, so it stays open.
        *Error = BC250_CPU_ERROR_LEFTOVER;
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!CpuJointYield(Device, In->Op)) return STATUS_DEVICE_BUSY;
    return STATUS_SUCCESS;
}

// The operation itself, once the gates have admitted it. Under Lock.
static NTSTATUS CpuOperationLocked(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, enum bc250_cpu_error* Error)
{
    switch (In->Op) {
    case BC250_CPU_OP_READBACK: return CpuReadbackLocked(Device);
    case BC250_CPU_OP_SET: return CpuSetLocked(Device, In, Error);
    case BC250_CPU_OP_KEEP: return CpuKeepLocked(&Device->Cpu, In->Serial);
    case BC250_CPU_OP_CANCEL: return CpuCancelLocked(Device);
    case BC250_CPU_OP_RESET: return CpuResetLocked(Device);
    case BC250_CPU_OP_CORES: return CpuCoresLocked(Device, In->CoreMask);
    case BC250_CPU_OP_SEARCH_BEGIN: return CpuSearchBeginLocked(Device, In, Error);
    default: return CpuSearchStepLocked(Device, In, Error);      // READ never reaches this: it is not a write
    }
}

// The half of the reply that the surface lock owns: what this driver has sent, what the disk holds, what the
// firmware answered before the first write, the processor count and the two guard marks. Returns its bits of the
// flag word.
//
// These fields are written under Lock alone and read here without taking it, so the reply of a write operation
// is built while CpuRequest still holds that lock: both halves then name one moment of the surface.
//
// READ holds no lock, and must not: the worker holds Lock for a whole sequence of mailbox messages, which is
// seconds, and READ is the cheap unprivileged reader that sends nothing. So a READ reply can carry one half from
// before a change of the worker's and the other half from after it. Nothing a caller decides rests on the two
// halves agreeing: a write carries ExpectedGeneration and is judged again under Lock (CpuWriteRefused), and the
// flags a tool acts on - a trial, a search, an owed revert - all come from the snapshot below, each one written
// under SnapLock.
static ULONG CpuReplyState(BC250_DEVICE* Device, BC250_ESCAPE_CPU* Reply)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    struct bc250_cpu_settings applied, stored, baseline;

    applied = s->Applied;
    stored = s->Stored;
    baseline = s->Baseline;
    Reply->TrialMs = s->TrialMs;
    Reply->MaxMHz = applied.max_given ? applied.max_mhz : 0;
    Reply->UvSteps = applied.uv_given ? applied.uv_steps : 0;
    Reply->TempC = applied.temp_given ? applied.temp_c : 0;
    Reply->AppliedMaxMHz = Reply->MaxMHz;
    Reply->AppliedUvSteps = Reply->UvSteps;
    Reply->AppliedTempC = Reply->TempC;
    Reply->StoredMaxMHz = stored.max_given ? stored.max_mhz : 0;
    Reply->StoredUvSteps = stored.uv_given ? stored.uv_steps : 0;
    Reply->StoredTempC = stored.temp_given ? stored.temp_c : 0;
    Reply->BaselineMaxMHz = baseline.max_given ? baseline.max_mhz : 0;
    Reply->BaselineUvSteps = baseline.uv_given ? baseline.uv_steps : 0;
    Reply->BaselineTempC = baseline.temp_given ? baseline.temp_c : 0;
    Reply->Cores = s->Cores;
    Reply->Threads = s->Threads;
    Reply->CoreMask = s->CoreMaskInForce;
    Reply->CoreMaskStored = s->CoreMaskStored;
    Reply->Generation = s->Generation;
    return (Device->FullWddm ? BC250_CPU_FLAG_VALID : 0) |
           ((stored.max_given || stored.uv_given || stored.temp_given) ? BC250_CPU_FLAG_STORED : 0) |
           (s->Mark == BC250_CPU_MARK_PENDING ? BC250_CPU_FLAG_PENDING : 0) |
           (s->Confirmed ? BC250_CPU_FLAG_CONFIRMED : 0) |
           (s->Start == BC250_CPU_START_PROVEN ? BC250_CPU_FLAG_QUEUE3_PROVEN : 0) |
           (s->Enabled ? BC250_CPU_FLAG_TUNE_ON : 0) |
           (s->CoreMark == BC250_CPU_MARK_PENDING ? BC250_CPU_FLAG_CORE_PENDING : 0) |
           (s->CoreConfirmed ? BC250_CPU_FLAG_CORE_CONFIRMED : 0) |
           ((s->BaselineValid && s->BaselineRead.boost_given) ? BC250_CPU_FLAG_BOOST_KNOWN : 0) |
           (InterlockedCompareExchange(&s->WideUvActive, 0, 0) ? BC250_CPU_FLAG_WIDE_UV : 0);
}

// The half of the reply that SnapLock owns: what the chip answered, the counters of the trail, and where a trial
// or a search is. Returns its bits of the flag word. Status is the operation's own result, because a request that
// another sequence refused says so with BC250_CPU_FLAG_BUSY. Everything is read into locals inside the lock and
// written to the caller's buffer outside it: nothing of this file writes that buffer above PASSIVE_LEVEL.
static ULONG CpuReplySnapshot(BC250_CPU_STATE* S, BC250_ESCAPE_CPU* Reply, NTSTATUS Status)
{
    BC250_CPU_SNAP snap;
    ULONG serial, remaining = 0, i;
    ULONG searchStep, searchBest, searchFail, searchTested;
    BOOLEAN onTrial, searching, revertOwed;
    KIRQL irql;

    KeAcquireSpinLock(&S->SnapLock, &irql);
    snap = S->Snap;
    searchStep = S->Search.step;
    searchBest = S->Search.best;
    searchFail = S->Search.fail;
    searchTested = S->Search.tested;
    searching = S->Search.running ? TRUE : FALSE;
    serial = S->TrialSerial;
    onTrial = S->OnTrial;
    revertOwed = (S->RevertOwed || S->LeftoverOwed) ? TRUE : FALSE;     // BD-295: a leftover is a way back owed
    if (onTrial) {
        ULONGLONG now = KeQueryInterruptTime();
        remaining = now >= S->TrialDeadline ? 0u : (ULONG)((S->TrialDeadline - now) / 10000ull);
    }
    KeReleaseSpinLock(&S->SnapLock, irql);
    Reply->TrialRemainingMs = remaining;
    Reply->Serial = serial;
    Reply->VoltageMv = snap.VoltageMv;
    Reply->GpuVoltageMv = snap.GpuVoltageMv;
    Reply->CapC = snap.CapC;
    Reply->Features = snap.Features;
    for (i = 0; i < BC250_CPU_CORE_SLOTS; i++) {
        Reply->CoreMHz[i] = snap.CoreMHz[i];
        Reply->PstateMHz[i] = snap.PstateMHz[i];
    }
    Reply->LastQueue = snap.LastQueue;
    Reply->LastMessage = snap.LastMessage;
    Reply->LastStatus = snap.LastStatus;
    Reply->LastParameter = snap.LastParameter;
    Reply->TemperatureMc = snap.TemperatureMc;
    Reply->SearchStep = searchStep;
    Reply->SearchBest = searchBest;
    Reply->SearchFail = searchFail;
    Reply->SearchTested = searchTested;
    Reply->Reads = snap.Reads;
    Reply->Writes = snap.Writes;
    Reply->Refusals = snap.Refusals;
    Reply->Reverts = snap.Reverts;
    Reply->RevertRetries = snap.RevertRetries;
    Reply->RevertFailures = snap.RevertFailures;
    return (onTrial ? BC250_CPU_FLAG_ON_TRIAL : 0) |
           (searching ? BC250_CPU_FLAG_SEARCHING : 0) |
           (Status == STATUS_DEVICE_BUSY ? BC250_CPU_FLAG_BUSY : 0) |
           (revertOwed ? BC250_CPU_FLAG_REVERT_OWED : 0) |
           (snap.TemperatureValid ? BC250_CPU_FLAG_TEMP_VALID : 0);
}

// The reply: what is applied, stored and recorded, what the chip answered, and where a trial or a search is.
static void CpuReply(BC250_DEVICE* Device, const CPU_REQUEST_IN* In, BC250_ESCAPE_CPU* Reply, NTSTATUS Status,
                     enum bc250_cpu_error Error)
{
    ULONG flags;

    Reply->Given = In->Given;
    Reply->Error = (ULONG)Error;
    flags = CpuReplyState(Device, Reply);
    flags |= CpuReplySnapshot(&Device->Cpu, Reply, Status);
    Reply->Flags = flags;
    Reply->NtStatus = (ULONG)Status;
    Reply->Status = NT_SUCCESS(Status) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}

void CpuRequest(BC250_DEVICE* Device, BC250_ESCAPE_CPU* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags)
{
    BC250_CPU_STATE* s = &Device->Cpu;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    enum bc250_cpu_error error = BC250_CPU_OK;
    CPU_REQUEST_IN in;
    BOOLEAN write;

    if (Size != sizeof(*Data)) return;          // the dispatcher admits this size only; no byte is read or written before
    CpuRequestIn(Data, &in);
    write = in.Op != BC250_CPU_OP_READ ? TRUE : FALSE;
    Data->Version = BC250_KMD_VERSION;
    Data->Status = BC250_ESCAPE_STATUS_REFUSED;
    Data->NtStatus = (ULONG)status;
    Data->Flags = Data->Error = 0;
    if (!CpuRequestAdmitted(&in, EscapeFlags)) return;
    // Every operation that sends a mailbox message needs an administrator, READBACK included (0.7.211). Reading
    // a voltage is not a privilege, but holding CpuLock and the SMU owner lock for 19 messages is: an
    // unprivileged loop of readbacks would delay the worker's revert and put mailbox traffic under a compute
    // load, against ADR 0014's single privileged owner. The cached values stay open to every caller through
    // READ, which sends nothing.
    if (write && !Admin) {
        Data->Status = BC250_ESCAPE_STATUS_NOT_ADMIN;
        Data->NtStatus = (ULONG)STATUS_ACCESS_DENIED;
        return;
    }
    if (!ExAcquireRundownProtection(&Device->StartHealth.Readers)) {
        Data->NtStatus = (ULONG)STATUS_DELETE_PENDING;
        return;
    }
    status = STATUS_SUCCESS;
    if (write) {
        CpuLock(s);
        status = CpuWriteRefused(Device, &in, &error);
        if (NT_SUCCESS(status)) status = CpuOperationLocked(Device, &in, &error);
        if (!NT_SUCCESS(status))
            GuardLog("cpu: op %lu refused 0x%08X (error %d)", in.Op, status, (int)error);
        // A trial, a search or a reset changes what the joint arm may do: the governor reads it at its next tick,
        // and the worker looks at the arm again now.
        CpuJointPublish(Device);
        KeSetEvent(&s->Wake, IO_NO_INCREMENT, FALSE);
        // The reply of a write is built while the lock is still held, so it names one moment of the surface and
        // not two. The worker takes the lock as soon as this releases it, and a trial of its own that ended in
        // that window would otherwise stand in the same reply as the settings from before it.
        CpuReply(Device, &in, Data, status, error);
        CpuUnlock(s);
    } else {
        // READ holds no lock at all, and may not: see CpuReplyState.
        CpuReply(Device, &in, Data, status, error);
    }
    ExReleaseRundownProtection(&Device->StartHealth.Readers);
}
