/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// bc250kmd: WDDM miniport for the ASRock BC-250 (AMD Cyan Skillfish, PCI 1002:13FE).
// Milestone M3 (ADR 0006): display-only, keeps the firmware's framebuffer. MMIO is a separate, gated part
// (ADR 0007, mmio.c) that the display path never uses.
//
// Layout: entry.c (DriverEntry, the gate and the two DDI tables), pnp.c (device life cycle, children, power),
// display.c (VidPN, present, pointer, system display), guard.c (boot-loop guard, breadcrumbs, log),
// mmio.c (gated register access for the bring-up experiments), vram.c (the VRAM carve-out),
// sequence.c (kernel backend of driver/shim), gart.c (M4), psp.c (M5: firmware through the PSP),
// wddm.c (M7 stage A: the full WDDM table behind the EnableFullWddm gate, ADR 0008).
#pragma once

// ADR 0019 stage B1 (was M7, ADR 0008 point 2 at WDDM 2.0): the whole binary is compiled at the WDDM 2.9 DDI
// interface version (0xE003), which is the version the full table is declared with. B1 moved the interface version
// only; stage B4 (BD-307) moved DXGK_DRIVERCAPS.WDDMVersion to DXGKDDI_WDDMv2_9 (wddm.c WddmDriverCaps). Every DDI
// and optional cap the 2.1-2.9 headers add stays NULL or zero. The display-only table keeps telling dxgkrnl DXGKDDI_INTERFACE_VERSION_WIN8, exactly as it
// does today; that value is a run-time field, not this macro.
//
// Why 0xE003 and not 3.1 (0x10004, KMD 186-189): from DRIVER_INITIALIZATION_DATA.Version 0xF002 (WDDM 3.0) on, the
// lab's VidMm (dxgmms2 22621.6199, VIDMM_GLOBAL::CreateOneAllocation, RVA 0xa9015) refuses a CpuVisible allocation
// whose supported segment set has no aperture segment unless dxgkrnl tagged it primary ("CPUVisible allocations
// must include an aperture segment in the supported segment set"). The CDD shadow (standard allocation type 2) is
// CpuVisible in VRAM only, so dxgkrnl destroyed shadow and primary after every commit and the desktop stayed
// blank (186, 189; static decode <BC250_ROOT>\scratch\m15\offgpu\wddm-uplift\b1\primary-shadow-decode.md).
// 0xE003 is the newest public version below that rule; going to 3.x needs the aperture segment in every CpuVisible
// non-primary allocation first (ADR 0019 B1 option A). At 0xE003 the lab's dxgkrnl copies 0x4F0 bytes of the
// table (DpiGetDriverDataSizeFromVersion), DXGK_DRIVERCAPS is 0x250 (GetDriverCapsSizeFromDdiVersion, >= 0xE003)
// and DXGKRNL_INTERFACE.Size 0x240 (>= 0xD001, DpiFdoStartAdapter RVA 0x2009ee). The first two equal our sizeof
// below; our DXGKRNL_INTERFACE is 0x238 (the 3.1 DxgkCbDisconnectDoorbell is not compiled), and pnp.c copies
// min(Size, sizeof), so the tail dxgkrnl offers is not read.
// 2.9 keeps what B1 is for: target-mode wire formats (>= 2.2) and the colorimetry paths for HDR and 10-bit.
//
// History, kept because the arguments still hold:
//
// One version for one binary, not one per translation unit: this macro changes the shape of DXGKRNL_INTERFACE and
// of most DXGKARG_* structures, and BC250_DEVICE carries a DXGKRNL_INTERFACE, so two translation units compiled at
// two versions would disagree about the layout of our own device structure.
//
// That this costs the display-only path nothing was measured, not assumed (<BC250_ROOT>\scratch\m7-stagea\probe.c,
// which emits every size and member offset the display path touches and compares the compilations): of 99 values,
// 94 are identical between the header's default (WDDM 3.2) and 2.0. The five that differ are the total sizes of
// DXGKRNL_INTERFACE, DXGK_DRIVERCAPS, DXGKARG_QUERYADAPTERINFO, DXGKARG_ESCAPE and D3DKMDT_VIDPN_TARGET_MODE; in
// each of them every member this driver reads or writes keeps its offset, and every member that disappears was
// added at WDDM 2.2 or later, which dxgkrnl never hands to a driver declaring WIN8.
//
// KMDDOD_INITIALIZATION_DATA is **not** version-independent, and it matters that the reason it is safe is written
// down rather than the size being quoted. Its one guard is at >= WDDM2_0 (dispmprt.h:3118-3120, which appends
// DxgkDdiPowerRuntimeSetDeviceHandle: measured 0x148 bytes below that version and 0x150 at it and above), so the
// move from 3.2 to 2.0 happens to leave it alone - both sides are >= 2.0. The argument that survives the next
// version bump is a different one: the member is **appended**, the buffer is ours and zeroed before use, and
// dxgkrnl dispatches on the run-time data.Version field, which this driver still sets to WIN8; it therefore reads
// only the prefix that WIN8 defines and never the tail. A member inserted in the middle would break that, which
// is why probe.ps1 now reports this structure's size at three versions and not only at two.
//
// The same probe names the other six that move with the version, and each has its own argument. Two are buffers
// **dxgkrnl** owns and sizes for the version the driver declared, so the rule there is the opposite one - write
// only inside the WIN8 prefix and never assign the whole structure: DXGK_CHILD_STATUS (0x0C at WIN8, 0x10 from
// WDDM 1.3 on; see pnp.c's Bc250QueryChildStatus) and DXGKRNL_INTERFACE (0x100 at WIN8, 0x138 at 2.0), which
// pnp.c already copies with min(DxgkInterface->Size, sizeof(device->Dxgk)) for exactly this reason.
// At 2.9 the same argument holds with new numbers: DXGK_CHILD_STATUS stays 0x10, DXGKRNL_INTERFACE is 0x238
// and dxgkrnl hands 0x240 (the min() copy reads our 0x238); the asserts after the includes pin both.
// The literal is what the preprocessor needs here; the assert below binds it to the header's own constant.
#define DXGKDDI_INTERFACE_VERSION 0xE003

#include <ntifs.h>        // superset of ntddk.h; the token checks of the escape need it
#include <windef.h>
#include <dispmprt.h>
#include "paging_window.h"
#include "paging_graph_batch.h"
#include "paging_capture.h"
#include "smu.h"
#include "start_health.h"
#include "progress.h"
#include "power_phase.h"
#include "power_notify.h"
#include "cumode.h"
#include "dpm.h"
#include "hwmon.h"
#include "fan.h"
#include "hang_lifecycle.h"
#include "log_rate.h"
#include "smu_metrics.h"
#include "cpu.h"
#include "interop.h"
#include "dpaudio.h"
#include "display_start.h"   // BD-341: the display-start state
#include "start_record.h"    // the start record and the AddDevice record in memory (DxgkDdiCollectDiagnosticInfo)
#include "modeset.h"
#include "connector.h"
#include "connection_change.h"
#include "display_path.h"    // the types of the commit interface of the display path
#include "board_memory_service.h"
#include "gpu_capabilities.h"
#include "gpu_clock.h"
#include "memory_limits.h"
#include "wddm29_iommu_bridge.h"
#include "device_profile.h"
#include "display_backend.h"
#include "display_bridge.h"
#include "ps5_platform.h"
#include "blit_map_cache.h"     // BD-289: the CPU present blit's kept source and destination mappings
#include "opm.h"                // BD-410: the OPM interface and the DxgkDdiQueryInterface log

struct bc250_phoenix_caps_input; // ADR 0022: forward-declared Phoenix/Hawk Point v3 UMD caps input

C_ASSERT(DXGKDDI_INTERFACE_VERSION == DXGKDDI_INTERFACE_VERSION_WDDM2_9);

// ADR 0019 B1 ABI gate. Sizes are the ones the lab's dxgkrnl (22621.6199) copies or allocates for a 0xE003
// table, read statically (see above); offsets are the members this driver fills or reads, and each equals its
// value at 0x5023 (WDK 10.0.26100 record layouts, <BC250_ROOT>\scratch\m15\offgpu\wddm-uplift\b1\abi). A WDK
// update or a version change that moves any of them stops the build here instead of at the lab.
C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 0x4F0);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, Version) == 0);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryAdapterInfo) == 136);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVidPnSourceAddress) == 320);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetScanLine) == 368);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiControlInterrupt) == 384);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiPresent) == 432);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetNodeMetadata) == 664);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCalibrateGpuClock) == 696);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSubmitCommandVirtual) == 720);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetStablePowerState) == 816);
C_ASSERT(sizeof(DXGK_DRIVERCAPS) == 0x250);
C_ASSERT(FIELD_OFFSET(DXGK_DRIVERCAPS, SchedulingCaps) == 64);
C_ASSERT(FIELD_OFFSET(DXGK_DRIVERCAPS, WDDMVersion) == 0x150);
C_ASSERT(sizeof(DXGKRNL_INTERFACE) == 0x238);
C_ASSERT(sizeof(DXGK_CHILD_STATUS) == 0x10);
C_ASSERT(sizeof(KMDDOD_INITIALIZATION_DATA) == 0x150);
C_ASSERT(sizeof(D3DKMDT_VIDPN_TARGET_MODE) == 80);
C_ASSERT(FIELD_OFFSET(D3DKMDT_VIDPN_TARGET_MODE, WireFormatAndPreference) == 64);   // was Preference at 2.0
// sizeof(D3DKMDT_VIDPN_TARGET_MODE) is the 2.9 layout. display.c uses the VidPN interface V1, and a mode info of V1
// ends before MinimumVSyncFreq (68). So display.c neither reads nor writes this field, and it copies no target mode as
// a whole. 188 wrote the field, and dxgkrnl bugchecked 0x113 in AddMode.
C_ASSERT(FIELD_OFFSET(D3DKMDT_VIDPN_TARGET_MODE, MinimumVSyncFreq) == 68);
C_ASSERT(FIELD_OFFSET(DXGK_NODEMETADATA, GpuMmuSupported) == 72);

#define BC250_TAG 'dK52'
#define BC250_CHILD_UID BC250_DISPLAY_FIRST_UID
#define BC250_MAX_UNCONFIRMED_STARTS 2  // guard.c: refuse to start after this many starts nobody confirmed

// ---- VRAM reservations ---------------------------------------------------------------------------------------
// The one table of what the top of the VRAM carve-out (facts M31) is already used for. Every bring-up file places
// its buffers this far below the end of VRAM and takes the distance from here, so that the numbers exist once:
// M7's memory segment (wddm.c) is the part of VRAM that is left over, between the firmware's framebuffer at the
// bottom and BC250_VRAM_TOP_RESERVED at the top.
#define BC250_VRAM_GART_BELOW   0x200000ull     // gart.c: page table (1 MB) and scratch page, MC 0xF5FFE00000 (M33)
#define BC250_VRAM_PSP_BELOW    0x800000ull     // psp.c: TMR (4 MB, MC 0xF5FF800000, M34), staging, the ring pages
#define BC250_VRAM_POOL_BELOW  0x2000000ull     // gpumem.c: the 24 MB pool for rings, MQDs and write-back slots
#define BC250_VRAM_TOP_RESERVED BC250_VRAM_POOL_BELOW       // the whole reserved tail: the largest of the three
// Inside the GART window above, between psp.c's three pages (end - 0x19000 .. end - 0x16000) and the last 64 KB
// (the IP discovery table): one page the SMU writes its metrics table into (smu_metrics.c, 0.7.215).
#define BC250_VRAM_SMU_TABLE_BELOW 0x14000ull

// Breadcrumbs: the last value written survives a hang and a power cycle (guard.c). Append only: tools that
// read them from the registry rely on the numbers. The list is mirrored in KmdStages.All
// (tools/win/bc250mon/src/KmdProvider.cs), which names the stages on the overlay; the two must stay in sync
// and tools/win/bc250mon/test_stages.py fails the monitor's build when they do not.
typedef enum _BC250_STAGE {
    StageNone = 0,
    StageDriverEntry = 10,
    StageAddDevice = 20,
    StageStartEnter = 30,
    StageStartGuardPassed = 31,
    StageStartDeviceInfo = 32,
    StageStartPostDisplayAcquired = 33,
    StageStartFramebufferMapped = 34,
    StageStartMmioDone = 35,
    StageStartDone = 39,
    StageFirstCommitVidPn = 50,
    StageFirstPresent = 60,
    StageFirstPresentDone = 61,
    StageStopEnter = 70,
    StageStopDone = 79,
    StageRefusedByGuard = 90,
    StageStartFailed = 91,
} BC250_STAGE;

// BD-170: the last immediate flips, one record each (dcn.c's DcnImmediateObserve). Written lock-free at any IRQL
// under a sequence lock of its own: Version is odd while the writer fills the slot and even after it. The summary
// copies a slot, compares Version before and after the copy, tries again up to BC250_DCN_IMMEDIATE_READS times and
// prints a slot that kept changing as unavailable, never a mixture of two flips. One writer at a time: the records
// are written inside the flip transaction, under the interrupt lock L (wddm.c's WddmFlipLocked). Evidence, not
// control. Times are microseconds from the QPC sample taken just before the programming sequence; -1 is "not seen".
#define BC250_DCN_IMMEDIATE_RECORDS 8u
#define BC250_DCN_IMMEDIATE_READS 3u
#define BC250_DCN_IMMEDIATE_OBSERVE_US 50u  // the observation bound after the programming: a few lines, not a refresh
// The outcome of one observation. Only the first two are P' (docs/design/vidpn-flip.md section 7.2): SURFACE_FLIP_PENDING
// first observed clear and DCSURF_PRIMARY_SURFACE_ADDRESS read back as the request at one sample, with the primary
// generation unchanged across the observation. The others are the open edge U, which wddm.c answers.
#define BC250_DCN_IMMEDIATE_DONE 1u         // inside the bound
#define BC250_DCN_IMMEDIATE_DONE_LATE 2u    // at a first sample already past the bound: complete, the time an upper bound
#define BC250_DCN_IMMEDIATE_PENDING 3u      // SURFACE_FLIP_PENDING still set at the bound
#define BC250_DCN_IMMEDIATE_PRIMARY_OTHER 4u // pending clear, PRIMARY_SURFACE_ADDRESS on another address at the bound
#define BC250_DCN_IMMEDIATE_READ_FAILED 5u  // the last sample could not read FLIP_CONTROL or PRIMARY_SURFACE_ADDRESS
#define BC250_DCN_IMMEDIATE_SUPERSEDED 6u   // the primary generation moved during the observation (facts M904: cannot)
#define BC250_DCN_IMMEDIATE_OUTCOMES 7u
typedef struct _BC250_DCN_IMMEDIATE_RECORD {
    volatile LONG Version;      // the slot's sequence lock, see above
    LONG Sequence;              // 1 for the first immediate flip of this start
    ULONG Generation;           // the primary generation (wddm.c's PrimarySequence) the request was published under
    ULONG Outcome;              // BC250_DCN_IMMEDIATE_*
    ULONG Flags;                // the request's DXGK_SETVIDPNSOURCEADDRESS_FLAGS.Value (IndependentFlipExclusive 0x80)
    ULONGLONG CardAddress;      // the request
    ULONGLONG Physical;         // the request as PRIMARY_SURFACE_ADDRESS holds it (physical, each word in its field)
    ULONGLONG Observed;         // the last PRIMARY_SURFACE_ADDRESS sample (physical), 0 when it did not read
    LONG ReadStatus;            // NTSTATUS of the last sample's reads
    ULONG Samples;              // FLIP_CONTROL samples taken
    ULONG Frame;                // OTG0_OTG_STATUS_FRAME_COUNT when the observation started
    ULONG PositionBefore;       // OTG0_OTG_STATUS_POSITION when the observation started
    ULONG PositionAfter;        // and when it ended
    ULONG Control;              // the first HUBPREQ0_DCSURF_FLIP_CONTROL sample after the write sequence
    LONG ProgramUs;             // the programming sequence: from the sample before it to the one after it returned
    LONG FirstUs;               // the first observation sample
    LONG ClearUs;               // the first sample with SURFACE_FLIP_PENDING clear
    LONG DoneUs;                // the first sample with the full predicate
    LONG EndUs;                 // the last sample
} BC250_DCN_IMMEDIATE_RECORD;

#include "otg_vsync.h"
#include "display_lifecycle.h"

typedef struct _BC250_CONNECTION_CHANGE_STATE {
    KSPIN_LOCK Lock;               // leaf lock: protects Queue, Reporting and PathState
    volatile LONG ModelActive;     // latched 1 by first ENABLEHPD of this start; cleared at start
    BOOLEAN Reporting;             // 1 between ENABLEHPD and DISABLEHPD
    ULONG PathState[BC250_DISPLAY_MAX_TARGETS]; // 0 unknown, 1 inactive, 2 active per target slot
    volatile LONG FirstSetTimingsLogged;
    volatile LONG CallsSetTimings;
    volatile LONG CallsDetectControl;
    volatile LONG CallsQueryChange;
    WDDM_CONNECTION_QUEUE Queue;
} BC250_CONNECTION_CHANGE_STATE;

#define BC250_VISIBILITY_HISTORY_COUNT 16u
typedef struct _BC250_VISIBILITY_EVENT {
    ULONG Call, Source, Requested;
    NTSTATUS Status;
    ULONG SourceVisible, Blanked;
    LONGLONG BeginQpc, EndQpc;
} BC250_VISIBILITY_EVENT;

typedef struct _BC250_TARGET_COLOR {
    DXGK_COLORIMETRY AdjustedColorimetry; // last DxgkDdiSetTargetAdjustedColorimetry2 payload
    UINT SdrWhiteLevel;                   // last SDR white level in integer nits (0 = unset)
} BC250_TARGET_COLOR;

typedef struct _BC250_VIDMM BC250_VIDMM;

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "sensor_cache.h"
#endif

typedef struct _BC250_DEVICE {
    BC250_START_HEALTH_STATE StartHealth;
    BC250_CU_MODE_STATE CuMode;        // cumode.c: 24 or 40 CUs, the boot guard, what the caps report
    BC250_DPM_STATE Dpm;               // dpm.c: the load-driven clock governor, its guard and telemetry
    BC250_CPU_STATE Cpu;               // cpu.c: the CPU clock limit, undervolt, temperature cap and core mask
    BC250_INTEROP_STATE Interop;       // interop.c: the GPU DWM interop switches, their session marker
    BC250_HWMON_OWNER Hwmon;           // hwmon.c: the board's own hardware monitor, read only, gated
    BC250_FAN_OWNER Fan;               // fan.c: the case fan control, the one writer of the board's monitor chip
    BC250_SMU_METRICS SmuMetrics;      // smu_metrics.c: the SMU metrics table, its page and its reader
    volatile LONG64 TelemetrySequence; // telemetry.c: monotonic per-adapter Escape 41 sequence counter
    BC250_DPAUDIO DpAudio;             // dpaudio.c: the DP stream's Azalia endpoint, its switches and record
    BC250_MODESET Modeset;             // modeset.c: the EDID, the source modes, pipe 0's scaler and viewport
    BC250_CONNECTOR Connector;         // ISR/DPC/passive owner of the single physical connector
    BC250_CONNECTION_CHANGE_STATE ConnectionChange; // connection_change.c: WDDM 2.2 queue and latch
    PVOID ConnectorLink;               // PASSIVE-only clock/PHY/timing transaction, connector_link.c
    PVOID Cursor;                      // dcn_cursor.c, NULL unless this start reserved the hardware pointer
    // BD-169: the result of a terminal release that connector_link.c performed itself, which nobody else can
    // ask for afterwards: the context is freed and ConnectorLink is NULL, so a second release answers SUCCESS.
    // A caller that has to know whether the hardware is still as the firmware left it reads this as well.
    NTSTATUS ConnectorLinkCleanup;
    volatile LONG RetainedPowerPhase; // BC250_POWER_* (power_phase.h): ACTIVE, SUSPENDING, SUSPENDED, RESTORING, FAILED,
                                      // SUSPENDED_UNSAVED
    DEVICE_POWER_STATE RetainedDownState;
    POWER_ACTION RetainedDownAction;
    // BD-188 D-2 (power.c, power_loss.h): the steps of the last way down that failed (bit k-1 for step k), and the
    // power-loss witness of this device. PciId is configuration dword 0. pnp.c reads it one time in a start and compares
    // it with Profile. A start that cannot read it, or that finds another device, ends there, before anything uses it.
    ULONG RetainedDownFailed;
    ULONG PciId;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    BC250_PCI_IDENTITY PciIdentity;      // the complete checked identity for this start's inventory report
#endif
    const BC250_DEVICE_PROFILE* Profile; // the admitted row, set in Bc250AddDevice before Windows has the device; never NULL
    BC250_DISPLAY_BACKEND DisplayBackend; // latched in StartDevice after identity/inventory; NONE is fail-closed render-only
    const BC250_DCN_CAPS* DcnCaps;        // latched per-IP display caps for this adapter (NULL when unknown/none)
    BC250_VIDMM* VidMm;                 // per-adapter VidMm page-table and aperture state (vidmm.c)
    volatile LONG64 VidMmPteGen;        // per-adapter monotonic PTE/TLB generation (lock-free, DISPATCH-safe)
    volatile LONG ApertureOffered;      // QUERYSEGMENT4 offered segment 2 (lock-free for NoAdapterSynchronization escapes)
    const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps; // NULL on BC250_DISPLAY_DIRECT_DCN (BC-250)
    PVOID DisplayBridgeContext;         // per-device non-paged bridge context (NULL when unused)
    ULONG PowerWitness;                 // BC250_POWER_WITNESS_*, from the per-IP data of PciId
    BOOLEAN PowerWitnessArmed;          // the last way down wrote the pattern and read it back
    // BD-404: the VBIOS part number of this start (hwinfo.c), terminated, empty when the image has none. Written once
    // in StartDevice before dxgkrnl's DXGKQAITYPE_GPUVERSION query, which reads it (perf_data.c). 32 is
    // DXGK_MAX_GPUVERSION_NAME_LENGTH (perf_data.c asserts it).
    WCHAR VbiosPartNumber[32];
    PDEVICE_OBJECT PhysicalDeviceObject;
    DXGKRNL_INTERFACE Dxgk;
    DXGK_START_INFO StartInfo;
    DXGK_DEVICE_INFO DeviceInfo;
    // ADR 0019 stage B4: the DXGK_DRIVERCAPS.WDDMVersion of this start and where it came from (wddm_level.h), set by
    // WddmLevelStart once per start.
    ULONG WddmLevel;
    ULONG WddmLevelSource;

    BOOLEAN Started;
    // >= 0 counts watchdog MMIO samplers; -1 owns the wave selectors or retains
    // failed-restore quarantine until a new device start.
    volatile LONG WaveRegisterAccess;
    BOOLEAN SourceVisible;
    // StartDevice owns black output until the OS explicitly requests visible.
    // Internal surface/mode restoration must not lift this startup hold.
    volatile LONG StartVisibilityPending;
    // Set by a commit with BC250_PATH_BLANK_UNTIL_PLANE: OTG stays blank until
    // the OS flips a plane (DcnFlipSourceAddressShaped) or sets source visibility.
    volatile LONG CommitBlankPending;
    BOOLEAN ModeActive;         // a commit has validated that the source surface is exactly the firmware's mode
    BOOLEAN PresentSeen;
    BOOLEAN CommitSeen;
    // Retained normal-DDI diagnostics, independent of the wrapping guard log.
    // Level Two visibility/commit/summary exclusion protects each last-request tuple.
    volatile LONG VisibilityCalls;
    ULONG VisibilityLastSource;
    BOOLEAN VisibilityLastRequested;
    NTSTATUS VisibilityLastStatus;
    ULONG VisibilityTrueCalls, VisibilityFalseCalls, VisibilityFailures;
    NTSTATUS VisibilityFirstTrueStatus, VisibilityLastTrueStatus;
    BC250_VISIBILITY_EVENT VisibilityHistory[BC250_VISIBILITY_HISTORY_COUNT];
    volatile LONG CommitPowerCalls;
    BOOLEAN CommitLastPowerTransition, CommitLastPoweredOff;
    // BD-195: path power transitions answered without programming, and visible-1 calls that found a connected sink
    // with its link off. The first 16 of each are logged.
    volatile LONG CommitPowerOnly, VisibilityLinkOff;

    // The mode the firmware left. M3 offers exactly this one.
    DXGK_DISPLAY_INFORMATION Post;
    // BD-341: the display-start state of this start (display_start.h, BC250_DISPLAY_START_*). NO_POST: the firmware
    // handed over no display, for example a monitor in standby at power-on or a unit with no monitor. Post is then
    // all zero, nothing is mapped, no inherited timing exists and the child reports no monitor. Set by
    // StartDevice, constant until stop.
    ULONG DisplayStart;
    // BD-341, NO_POST only: the bytes at VRAM offset 0 that the firmware can still scan out of, by amdgpu's rule
    // (modeset.c ModesetReadColdPipe). VramFramebufferExtent gives them as the firmware range. 0 otherwise.
    ULONG ColdScanoutBytes;
    // BD-341, NO_POST only: the D0 transitions that found a pipe lit by the firmware and held it black (power.c).
    volatile LONG FirmwarePipesHeld;
    D3DKMDT_VIDEO_SIGNAL_INFO InheritedSignal;
    BOOLEAN InheritedSignalValid;     // immutable from successful start until stop
    BOOLEAN InheritedTmds;            // validated OTG0 TMDS route; DP operations stay off on this start
    PVOID HdmiLinkContext;            // PnP-owned saved inherited encoder state, hdmi_link.c
    PVOID Framebuffer;                  // mapping of Post.PhysicAddress
    SIZE_T FramebufferLength;
    // Reserved before VidMm sees its segments. Never an application allocation.
    ULONGLONG DisplayReservationEnd;
    PHYSICAL_ADDRESS RuntimeFramebufferPhysical;
    PUCHAR RuntimeFramebuffer;
    SIZE_T RuntimeFramebufferLength;
    DXGK_DISPLAY_INFORMATION RuntimePost;
    volatile LONG RuntimePostValid;
    volatile LONG RuntimeDisplayChanged;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    BOOLEAN SystemDisplayReady;        // bugcheck CPU writes only after verified scanout restore
    BOOLEAN PostDisplayStopAttempted;  // WddmStop restores before freeing scanout objects
    NTSTATUS PostDisplayStopStatus;    // separate from the ordinary StopDevice completion result
    BOOLEAN StopDone;                  // the teardown ran; a StopDevice after a refused release is a no-op (BD-090)
    ULONG StartBudgetEpoch;            // guard.c: nonzero confirmation epoch when this start flushed one count; 0 = none
    BOOLEAN StartsConfirmed;           // guard.c: this start counted from zero: no start before it waits for a confirmation
    // Per-adapter start record state (guard.c StartRecord & DxgkDdiCollectDiagnosticInfo). Zeroed at AddDevice.
    struct {
        PCWSTR volatile Step;
        PCWSTR volatile SubStep;
        BC250_START_RESULT_STATE volatile Result;
        NTSTATUS volatile Status;
        ULONG volatile DisplayStart;
        ULONG volatile LogMark;
        UCHAR volatile LogMarked;
        WCHAR Detail[BC250_START_DETAIL_CHARS];
    } StartRecord;
    ULONG FramebufferCacheProtect;     // actual successful POST mapping cache attribute
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;

    // BAR5, NULL unless the EnableMmio gate was open at start (mmio.c).
    BC250_SMU_OWNER Smu;               // initialized at AddDevice; online only after explicit writer handover
    volatile ULONG* Mmio;
    PHYSICAL_ADDRESS MmioPhysical;
    ULONG MmioLength;
    BOOLEAN MmioWriteEnabled;
    BOOLEAN MmioGartEnabled;
    BOOLEAN MmioPspEnabled;
    BOOLEAN MmioGfxEnabled;

    // dcn.c's gated flip (0.7.20, ADR 0011 point 3 step 2). DcnWriteEnabled is EnableMmio && EnableDcnWrite
    // (mmio.c's MmioStart). The other four are the flip's own memory: the firmware's own HUBP0 address, captured
    // once per device start on the first DcnFlip call of any kind (flip, fill or restore) before anything is
    // written; the address the most recent successful flip left HUBP0 at; and whether that address is still the
    // firmware's - which is what the stop path (pnp.c) asks before it calls DcnRestore.
    BOOLEAN DcnWriteEnabled;
    volatile LONG DcnSurfaceSequence; // coherent address/pitch snapshot for CPU mapping
    ULONG DcnFirmwarePitch;
    ULONG DcnCurrentPitch;
    BOOLEAN DcnFirmwareKnown;
    ULONGLONG DcnFirmwareAddress;
    ULONGLONG DcnCurrentAddress;
    BOOLEAN DcnDiverged;
    BOOLEAN DcnBlanked;                // this driver requested blank; restore must unblank
    // BD-223 (lab flavour, LabScaledPlane): a flip of a multiplane-overlay plane 0 left pipe 0 in a scaled shape
    // (DcnPlaneShape) and not in the 1:1 shape of the source mode (DcnPlaneNative). Every other write of the flip
    // sequence puts DcnPlaneNative back in the same update (dcn.c DcnFlipWriteSequence). Published under
    // DcnSurfaceSequence; the CPU copy of the present path refuses a scaled plane (DcnScanoutMapping).
    BOOLEAN DcnPlaneScaled;
    BC250_SCALER_PLAN DcnPlaneShape;
    BC250_SCALER_PLAN DcnPlaneNative;
    volatile LONG DcnPlaneShapeWrites;      // flips that wrote a scaled shape
    volatile LONG DcnPlaneShapeRestores;    // writes of the native shape after a scaled one
    volatile LONG DcnPlaneShapeFailures;    // shape writes refused or failed (the lock not held, an MMIO failure)
    // Incremented by DcnPlaneShapeModeset at every program of the pipe by a mode: a plane that DML approved for one
    // mode is not flipped under the next one (dcn.c DcnPlaneApproved).
    volatile LONG DcnPlaneModeStamp;
    // BD-223 stage S2 (dcn.c DCN_PLANE_STATE): Check's approvals with their DML plans, the flip's copy of one, and the
    // requestor and global sync of the mode while a plane's own are on the pipe. Opaque here, because the DML types
    // do not compile with every unit that includes this header (their bool is not the one of amdgpu.h). dcn.c has a
    // C_ASSERT that the state fits.
#define BC250_DCN_PLANE_STATE_BYTES 6144u
    ULONGLONG DcnPlaneState[BC250_DCN_PLANE_STATE_BYTES / sizeof(ULONGLONG)];   // 8-byte aligned, as the state needs
    volatile LONG DcnPlaneRequestorWrites;  // flips that wrote a plane's requestor
    volatile LONG DcnPlaneRequestorRestores; // writes of the mode's requestor after a plane's
    volatile LONG DcnPlaneRequestorDropped;  // mode programs that found a plane's requestor on the pipe
    // M15.14 plane format (0.7.216.20, plane_format.h). The firmware's three format registers, read once per start
    // by DcnCaptureFirmwareFormat (WddmStart). DcnPlaneFormats is TRUE only when they decode to ARGB8888, and
    // only then may a flip program another format or restore check one. DcnPlaneFormat is the plane format the
    // plane was last programmed with, published with the address and pitch under DcnSurfaceSequence.
    ULONG DcnFirmwareSurfaceConfig, DcnFirmwareHubpretControl, DcnFirmwareCnvcFormat;
    BOOLEAN DcnPlaneFormats;
    // BD-407: TRUE when the owner of the pipe plans a primary of 8 bytes a pixel on this start: DcnPlaneFormats,
    // and the row of the display IP has the 64-bit plan class (dcn_caps.h Bc250DcnCapsPrimaryPlanned). The
    // connector link then plans the class for each target of a sink (connector_link.c). No row has the class
    // yet, so no start sets it.
    BOOLEAN DcnPrimary64;
    ULONG DcnPlaneFormat;
    volatile LONG DcnFormatChanges, DcnFormatRefused;
    // BD-197: HUBPRET0_HUBPRET_CONTROL.DET_BUF_PLANE1_BASE_ADDRESS as the pipe's current owner programmed it. Of the
    // fields of the three format registers other than the format fields, it is the only one a connector commit
    // writes (Bc250Dcn201PipeApply, hubp201_program_requestor, from the commit's DML plan). DcnPipeConnector is FALSE
    // until the first such commit of a start; until then the firmware's capture holds the owner's value.
    BOOLEAN DcnPipeConnector;
    ULONG DcnPipeDetPlane1;

    // dcn.c's VidPn flip (0.7.24, ADR 0011 point 3 step 3): Device->DcnWriteEnabled && EnableVidPnFlip together
    // (mmio.c's MmioStart), i.e. EnableMmio && EnableDcnWrite && EnableVidPnFlip. Meaningful only under the full
    // table: the display-only DDI table never calls DxgkDdiSetVidPnSourceAddress or DxgkDdiControlInterrupt.
    BOOLEAN VidPnFlipEnabled;
    // The hardware vsync (OTG VUPDATE_NO_LOCK, facts M88): armed by wddm.c's WddmVSyncArm in place of the
    // software timer while VidPnFlipEnabled is open. DcnVsyncArmed is read lock-free by the ISR (DIRQL,
    // dcn.c's DcnVsyncInterrupt), the same acceptable race as ih.c's own Active; Otg[k].PendingAckGen is what
    // the ISR hands the vsync DPC (WddmDcnVsync, wddm.c) once per real event it found and acknowledged.
    // Diagnostic samples, not one atomic snapshot. Times are KeQueryInterruptTime
    // (100 ns, clock-tick resolution); zero means no sample since device start.
    volatile LONG64 InterruptLastTime;
    volatile LONG64 DcnVsyncEntryTime; // latest ISR or synchronized vector poll
    volatile LONG64 DcnVsyncAckTime;
    volatile LONG64 DcnVsyncNotifyTime; // NotifyInterrupt returned, not OS acceptance
    volatile LONG DcnVsyncNoMmio, DcnVsyncFlipDisabled, DcnVsyncUnarmed;
    volatile LONG DcnVsyncNoEvent, DcnVsyncReadFailed, DcnVsyncAckFailed;
    volatile LONG DcnVsyncLastStatus; // raw OTG_GLOBAL_SYNC_STATUS, valid after a successful read
    volatile LONG DcnVsyncArmed;
    volatile LONG DcnVsyncStaleEpoch;   // dropped ISR ACKs whose token no longer matches RouteGen
    volatile LONG OtgActiveMask;        // bitmask of currently bound OTGs (0..BC250_OTG_COUNT-1)
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    volatile LONG DcnVsyncDpcPolls, DcnVsyncDpcAcked, DcnVsyncDpcSyncFailures;
    volatile LONG DcnVsyncTicks;         // every VUPDATE_NO_LOCK event the ISR acknowledged, armed or not
    volatile LONG DcnVsyncRefused;       // MmioDcnRead/MmioDcnWriteEx failed inside the ISR (should not happen:
                                         // BAR5 stays mapped for the whole device start; counted, not assumed impossible)
    volatile LONG DcnVsyncDeferred;      // completion observation deferred (may report the old buffer)
    volatile LONG DcnVsyncOldBufferReports; // vblanks preserved with a distinct observed scanout
    // Diagnostic-only exits after consuming a VSync ACK; last times use interrupt100ns.
    volatile LONG DcnVsyncSkipOddGeneration;
    volatile LONG DcnVsyncSkipReadFailure;
    volatile LONG DcnVsyncSkipSameAddress;
    volatile LONG DcnVsyncSkipChangedGeneration;
    volatile LONG64 DcnVsyncSkipOddGenerationTime;
    volatile LONG64 DcnVsyncSkipReadFailureTime;
    volatile LONG64 DcnVsyncSkipSameAddressTime;
    volatile LONG64 DcnVsyncSkipChangedGenerationTime;
    volatile LONG DcnFlipsHardware;      // SetVidPnSourceAddress flips that reached the M87 write sequence
    volatile LONG DcnLockTimeouts;      // bounded OTG update-lock acknowledgement expired
    volatile LONG DcnFlipRefused;        // SetVidPnSourceAddress translation/range or programming refused
    // BD-170: flips with DXGK_SETVIDPNSOURCEADDRESS_FLAGS.FlipImmediate (dcn.c's DcnImmediateObserve). Flips counts
    // the immediate programmings, Outcomes each observation by its BC250_DCN_IMMEDIATE_* (index 0 unused). SameFrame
    // counts those programmed in the same OTG frame as the immediate flip before them (several requests in one
    // refresh). DoneMaxUs and DoneSumUs are DoneUs of the observations done inside the bound; ObserveMaxUs is the
    // longest observation (EndUs, after the last sample's reads). Overruns counts the observations that ended past
    // the bound. The whole transaction at the DDI's IRQL is wddm.c's FlipLockedMaxUs.
    volatile LONG DcnImmediateFlips, DcnImmediateSameFrame;
    volatile LONG DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_OUTCOMES];
    volatile LONG DcnImmediateDoneMaxUs, DcnImmediateObserveMaxUs, DcnImmediateOverruns;
    volatile LONG64 DcnImmediateDoneSumUs;
    volatile LONG DcnImmediateLastFrame;
    volatile LONG DcnImmediateRecordNext;    // records written so far; slot = (n - 1) % BC250_DCN_IMMEDIATE_RECORDS
    LONGLONG DcnQpcFrequency;               // KeQueryPerformanceCounter's frequency, read once by MmioStart
    BC250_DCN_IMMEDIATE_RECORD DcnImmediateRecords[BC250_DCN_IMMEDIATE_RECORDS];

    // 2026-09-22 (ADR 0011 consequences, facts M97/M100): the present path's own destination once the flip is
    // live - a CPU mapping of whatever DcnCurrentAddress currently names, next to that field for the same
    // reason DcnDiverged sits next to it. Owned by dcn.c's DcnScanoutMapping/DcnUnmapScanout and consulted only
    // by wddm.c's WddmPresentBlit, PASSIVE_LEVEL only - never DcnFlipSourceAddress itself, which may run above
    // DISPATCH_LEVEL and must never call MmMapIoSpaceEx/MmUnmapIoSpace (see dcn.c). NULL/0 whenever nothing is
    // mapped: gate closed, no flip yet, DcnDiverged clear, or the last mapping attempt failed.
    // BD-289: the four fields below and the mapping belong to the holder of DcnScanoutLock (dcn.c, scanout_map.h).
    // WddmPresentBlit holds it for the whole CPU blit, DcnUnmapScanout for the release. Initialised at AddDevice.
    KMUTEX DcnScanoutLock;
    PVOID DcnScanoutMap;
    ULONGLONG DcnScanoutMapAddress;      // the physical address DcnScanoutMap corresponds to
    SIZE_T DcnScanoutMapLength;
    ULONGLONG DcnScanoutSeedAddress;     // firmware framebuffer copied here once; 0 until then, cleared on unmap
    volatile LONG DcnScanoutRemaps;      // DcnScanoutMapping: successful (re)maps of the flip target
    volatile LONG DcnScanoutMapFailed;   // DcnScanoutMapping: AddressAllowed or MmMapIoSpaceEx refused it
    // BD-289 second form: the CPU present blit's source and destination mappings, kept from one present to the next
    // (blit_map_cache.h), so that the blit does not map and release VRAM on every present. Same owner as the four
    // fields above (DcnScanoutLock); released by DcnUnmapScanout.
    BC250_BLIT_MAP_CACHE DcnBlitMaps;

    // The VRAM carve-out, all zero unless the EnableVram gate was open at start (vram.c).
    BOOLEAN VramEnabled;
    BOOLEAN VramWriteEnabled;
    BOOLEAN DmaRemappingCapable;        // latched in Bc250AddDevice from Device->Profile for pre-start IOMMU queries
    BOOLEAN DmaRemappingActive;         // TRUE only when an IOMMU DMA-remapping domain is active
    FAST_MUTEX IommuLock;               // PASSIVE_LEVEL: serializes Iommu exclusive-access & start/stop transitions
    BC250_WDDM29_IOMMU_STATE Iommu;     // per-adapter WDDM 2.9 IOMMU exclusive-access state (wddm29_iommu_bridge.h)
    volatile LONG IommuExclusiveBlocking; // atomic snapshot of Bc250Wddm29ExclusiveBlocking(&Iommu) for DIRQL/DISPATCH guards
    PHYSICAL_ADDRESS VramPhysical;      // system physical address of VRAM byte 0
    ULONGLONG VramLength;
    // Per-adapter top-of-VRAM tail reserve; written solely by VramStart (or a future family VRAM start),
    // cleared by VramStop / Bc250StopDevice. 0 resolves to BC250_VRAM_TOP_RESERVED.
    ULONGLONG VramTopReserved;
    // Phoenix / Hawk Point (GC 11.0.x) UMD caps input snapshot populated by a Phoenix start procedure.
    // Must be allocated from POOL_FLAG_NON_PAGED with tag BC250_TAG, immutable from start until stop
    // (freed in Bc250StopDevice after WddmStop/IhStop). Stays NULL on BC-250 (GC 10.1.3 uses umd_caps_blob).
    struct bc250_phoenix_caps_input* PhoenixCaps;
    // Live GPU timestamp counter frequency in kHz (0 -> family baseline).
    // Stored as a scalar in non-paged BC250_DEVICE so DIRQL/DISPATCH_LEVEL clock reads need no pointer dereference.
    ULONG GpuCounterFreqKhz;
    // Start-latched golden TSC descriptor (frequency + BAR5 offsets + valid flag) for both
    // PASSIVE CalibrateGpuClock and DIRQL VSync timestamps. Cleared on stop.
    BC250_CLOCK_TSC_DESC ClockTsc;
    volatile LONG BoardMemoryProviderId; // immutable after start capture until stop
    ULONG BoardClass;                   // BC250_BOARD_CLASS, captured by BoardMemoryIdentityCapture
    ULONG BoardMemoryReason;
    volatile LONG64 UmaActiveBytes; // atomic software view; zero outside a successful VRAM start
    UCHAR BoardMemoryMachineId[16];
    ULONG BoardMemoryBiosId;
    // The part's row of gpu_capabilities.h, captured at start from PCI configuration dword 0 (the same read that
    // gives the queue reset table) and immutable after it. Valid 0: the part is not in the table, so the FSR 4
    // identity answer gives no claim (BD-332).
    BC250_GPU_CAPABILITY GpuCapability;
    BOOLEAN GpuCapabilityValid;
    // The overclock tier of this start (oc_tier.c). OcTier is the effective tier (BC250_OC_TIER_*), OcStoredTier the
    // tier the settings still hold after the start (0 when it deleted them), OcReason an enum bc250_oc_reason, OcBoard
    // this board's fingerprint (0 when the board is not a positively identified BC-250). Written once by OcTierStart
    // before the governor starts, reset by BoardProviderUnbind; the board capability query reports them.
    ULONG OcTier;
    ULONG OcStoredTier;
    ULONG OcReason;
    ULONG OcBoard;
    ULONG BoardMemoryMapping;
    BOOLEAN BoardMemoryStarted;
    KSPIN_LOCK BoardMemorySnapshotLock;
    struct board_memory_state BoardMemoryState;
    ULONGLONG VramMcBase;               // GPU physical (MC) address of VRAM byte 0
    PHYSICAL_ADDRESS Bar0Physical;
    ULONGLONG Bar0Length;

    PVOID Gart;                         // gart.c, NULL unless the EnableGart gate was open at start
    PVOID Psp;                          // psp.c, NULL unless the EnablePsp gate was open at start
    PVOID GpuMem;                       // gpumem.c, NULL unless the EnableGfx gate was open at start
    KSPIN_LOCK GfxAccessLock;           // protects DPC reader admission and reference count
    KEVENT GfxAccessDrained;
    ULONG GfxAccessUsers;
    BOOLEAN GfxAccessClosed;
    EX_PUSH_LOCK GfxPagingLock;         // builder shared, GfxEscape/Stop exclusive; acquired before GartLock
    PVOID Gfx;                          // gfx.c, the same
    PVOID Ih;                           // ih.c, NULL unless the EnableIh gate was open at start
    BOOLEAN FullWddm;                   // DriverEntry found EnableFullWddm open and gave dxgkrnl the full table
    BOOLEAN ComposedSourceModes;        // display_modes.h: offer the composed formats' source modes too (full table,
                                        // OfferComposedSourceModes not 0; read at WddmStart)
    ULONG CommittedSourceFormat;        // D3DDDIFORMAT of the last committed source mode, for the commit log
    ULONG CommittedSourceWidth, CommittedSourceHeight;  // its size, for the same log (modeset.c owns the scan-out size)
    volatile LONG CommittedWireBpc;     // 8 or 10: committed wire bit depth (0/8 = default 8 bpc)
    volatile LONG CommittedHdr10;       // 1 when committed wire carries BT.2020 + ST 2084 PQ HDR10
    volatile LONG CommittedVrrActive;   // 1 when committed mode has OPTC DRR armed (VRR capable)
    volatile LONG CommittedVrrMinVTotal; // OPTC DRR VTotalMin (lines, 1-based) when CommittedVrrActive == 1
    volatile LONG CommittedVrrMaxVTotal; // OPTC DRR VTotalMax (lines, 1-based) when CommittedVrrActive == 1
    volatile LONG LastProgrammedVTotalMin; // last VTotalMin (1-based) programmed inside DcnFlipWriteSequence
    volatile LONG LastProgrammedVTotalMax; // last VTotalMax (1-based) programmed inside DcnFlipWriteSequence
    ULONG PendingVrrVTotalMin;          // DIRQL-only inside interrupt lock: non-zero programs OTG_V_TOTAL_MIN
    ULONG PendingVrrVTotalMax;          // DIRQL-only inside interrupt lock: non-zero programs OTG_V_TOTAL_MAX
    BC250_VRR_RANGE CommittedVrrRange;  // immutable while CommittedVrrActive == 1 (written before Active=1)
    BC250_TARGET_TIMING CommittedVrrTiming; // immutable while CommittedVrrActive == 1 (written before Active=1)
    BC250_TARGET_COLOR TargetColor[BC250_DISPLAY_MAX_TARGETS];
    PAGING_APERTURE WddmAperture;        // immutable geometry for this device start; no owned pointer
    ULONGLONG WddmApertureRequest;       // the aperture size GartCaptureAperture asks for (wddm.c WddmStart,
                                         // ApertureSegmentMegabytes); 0 until WddmStart sets it
    // Both from the LargePages setting (wddm.c WddmStart), settled by WddmSettleLargePageLayout before any DDI of
    // the start reads the memory layout and not changed until stop. LargePageLayout is a BC250_LARGE_PAGE_LAYOUT_*
    // value. Nonzero: the VRAM segment starts on an aligned physical address and a VRAM allocation of 2 MiB or
    // more is placed on 2 MiB (LargePages 1 and 2). GIANT is the base on a 1 GiB boundary. HUGE is the base on a
    // 2 MiB boundary, for a carve-out that holds no 1 GiB boundary, and only with LargePagesSmallCarveout 1.
    // LargePages: the GpuMmu caps report large pages and vidmm.c maps them, 2 MiB at level 1 and, on the GIANT
    // layout only, 1 GiB at level 2 (LargePages 1 only, which needs a layout).
    UCHAR LargePageLayout;
    BOOLEAN LargePages;
    // SystemPages64K (REG_DWORD under Parameters, guard.c), latched by WddmStart and not changed until stop.
    // The GpuMmu caps report SysMem64KBPageSupported and a 64 KiB leaf table size, and vidmm.c maps an entry
    // of a 64 KiB page table as 16 leaf entries with fragment 4. It does not use the large page layout, and
    // alone it changes no allocation.
    BOOLEAN SystemPages64K;
    // SystemSizes64K (REG_DWORD under Parameters, guard.c): an allocation that may live in the aperture
    // segment is also sized and aligned to 64 KiB (wddm.c WddmCreateAdmit). Never TRUE without SystemPages64K.
    BOOLEAN SystemSizes64K;
    PVOID Wddm;                         // wddm.c, NULL unless FullWddm
    BOOLEAN MmioIhEnabled;
    BOOLEAN GfxStopPrepared;            // hardware retirement attempted in this device generation
    BOOLEAN GartStopPrepared;
    BOOLEAN GfxTlbBootstrap;            // unpublished startup owes GFX visibility before CP
    BOOLEAN GartStopQuiet;              // contexts/caches disabled, owner retained for final cleanup
    BOOLEAN GfxStopQuiet;               // stop verdict, not a runtime readiness flag
    BOOLEAN PspStopQuiet;               // PSP has released ring/TMR at stop
    BOOLEAN GpuStopUnconfirmed;         // sticky for this device object; prevents unsafe restart
    BOOLEAN IhQuiet;                    // ih.c's stop: the IH ring reads disabled (or never was enabled); for gpumem.c's stop
    volatile LONG InterruptCount;       // every call of the interrupt routine since start, ours or not
    volatile LONG LastMessageNumber;
    BOOLEAN InterruptIsMessage;         // what Windows assigned (pnp.c, from the translated resources)
    ULONG InterruptVector;
    KMUTEX PspSessionLock;             // PASSIVE owner: Connector.Operation -> this -> GartLock
    FAST_MUTEX GartLock;                // serializes every bring-up sequence (gart.c, psp.c, gfx.c) and the stop;
                                        // initialized in AddDevice
    // KMD196: the wake of a held submission. gfx.c never changes the root of a VMID whose job is still running
    // (the root is changed by CPU MMIO, which must not redirect a job). With EnableVmidPool 0 every job runs at
    // VMID 1, so a submission that arrives while another process's job is on the ring is refused with
    // STATUS_DEVICE_BUSY and has to wait; with the pool (KMD214) it waits only when no VMID is free. It used to wait
    // by sleeping 1 ms at a time, which the clock tick rounds up: session 313 measured the game's packet
    // reaching the ring 1-2 ms after the DWM packet retired in 465 cases and 14-16 ms (the 15.6 ms default
    // tick) in 108, 3.1 ms of GFX idle per frame. Retirement signals this event instead, so the waiter wakes on
    // the fence rather than on the tick; the timed wait that remains is only the fallback for a lost end-of-pipe
    // interrupt. Both fields are initialized in AddDevice and live as long as the device object, so a waiter
    // inside a DDI can never outlive them (the Level Three guarantee WddmSummary's comment names).
    KEVENT GfxRetireEvent;              // NotificationEvent, set by GfxRetireSignal, cleared by the waiter
    volatile LONG GfxRetireGeneration;  // bumped by every signal; snapshot closes the test/wait window
    // BD-296 part (b): the compositor that the router in dwm.exe reported (BC250_ESCAPE_SET_DESKTOP_COMPOSITOR).
    // In the device, not in the WDDM block, so that the escape never reads a block that a stop frees. WddmStart sets
    // all five to 0: each start begins with the GPU placement until the router reports, and BD-223 publishes
    // BC250_SCANOUT_CAPS_DESKTOP_GPU only after DesktopCompositorReported is 1 with DesktopCpuCompositor 0.
    // Interlocked reads and writes, any IRQL.
    volatile LONG DesktopCpuCompositor;      // 1: new standard GDI textures get the type 2 placement
    volatile LONG DesktopCompositorReported; // 1: dwm.exe's authenticated escape reported a route in this start
    volatile LONG DesktopCompositorChanges;  // accepted changes of that word in this start
    volatile LONG DesktopCompositorRefused;  // refused escapes of this kind in this start
    volatile LONG GdiCpuCompositorPlaced;    // standard GDI textures placed with a CPU view in this start
    volatile LONG GdiLocalWindowPlaced;      // GPU-only shared surfaces placed in the local segment in this start
    // BD-410: the OPM protected outputs (opm.c) and the log of DxgkDdiQueryInterface (query_interface.c). In the
    // device, not in a start: dxgkrnl may query and hold an interface across a stop and a start.
    BC250_OPM Opm;
    BC250_QUERY_LOG QueryLog;
    // Per-adapter lifecycle and diagnostic state (never shared across adapters).
    BC250_HANG_ADAPTER_CLAIM HangClaim;
    volatile LONG DisplayOnlyPresents;
    BC250_LOG_RATE SummaryNoteRate;
    volatile LONG CalibrateFallbackLogged;
    volatile LONG MpoCapsCalls;
    volatile LONG TracedCalls[18];      // C_ASSERTed against TracedCount in wddm.c
    volatile LONG AmdIdentityLogLines;  // amd_identity.c: per-adapter lab log line cap
    BOOLEAN StopRecordPending;          // guard.c: per-adapter unconfirmed-stop record in flight
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    ULONGLONG LabSdmaRingStart;         // per-adapter lab paging ring start seed, consumed at SDMA0 bring-up
#endif
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    /* Keep the epoch and counter across replacement of PhoenixKmd. */
    KSPIN_LOCK SensorLock;
    BC250_PHX_SENSOR_SESSION Sensors;
    EX_RUNDOWN_REF PhoenixKmdRundown;   // guards NoAdapterSynchronization readers of PhoenixKmd across Stop->Start replacement
    PVOID PhoenixKmd;                   // PHOENIX_KMD_STATE* (phoenix_kmd.h), NULL on all non-Phoenix adapters
    volatile LONG PhxExtFaultTeardownLogged; // per-adapter log-once latch for tolerated faulted unbound external teardown
#endif
} BC250_DEVICE;

// The committed source size (modeset.c): the size of the surface the plane reads. Post's until a commit changes it;
// the OTG timing is always Post's. Read at any IRQL: the pair changes only inside wddm.c's primary transaction.
static __inline ULONG DisplaySourceWidth(_In_ const BC250_DEVICE* Device)
{
    LONG width = Device->Modeset.SourceWidth;
    return width > 0 ? (ULONG)width : Device->Post.Width;
}
static __inline ULONG DisplaySourceHeight(_In_ const BC250_DEVICE* Device)
{
    LONG height = Device->Modeset.SourceHeight;
    return height > 0 ? (ULONG)height : Device->Post.Height;
}

// Something a held submission is waiting for has happened: the gfx fence arrived, a completion-queue slot was
// freed, or the path was closed by a failure, a TDR DDI or the stop. <= DISPATCH_LEVEL, callable with a spin
// lock held, and never a decision of its own: it only wakes waiters, which retest their own condition.
void GfxRetireSignal(_Inout_ BC250_DEVICE* Device);

void StartHealthInitialize(BC250_DEVICE* Device);
void StartHealthBegin(BC250_DEVICE* Device, BOOLEAN Full);
void StartHealthReady(BC250_DEVICE* Device, BOOLEAN Ready);
// BD-343: the output state of the start (start_health.c). The spin lock only; any IRQL up to DISPATCH_LEVEL.
void StartHealthOutput(BC250_DEVICE* Device, ULONG DisplayStart, BOOLEAN Connected);
void StartHealthResumeReady(BC250_DEVICE* Device, BOOLEAN Mode);
void StartHealthClose(BC250_DEVICE* Device);
void StartHealthStop(BC250_DEVICE* Device, BC250_ESCAPE_START_HEALTH* Snapshot);
void StartHealthFault(BC250_DEVICE* Device);
// BD-120. The two halves of a node-0 hardware fence timeout that the OS TDR is about to answer with an engine
// reset: the close the reset owns, and the re-arm a recovered reset performs. Both take only the StartHealth
// spin lock, so wddm->Lock may be held over them, as it is for StartHealthFault; never the reverse.
void StartHealthFaultPendingReset(BC250_DEVICE* Device);
BC250_START_HEALTH_RECOVERY StartHealthRecovered(BC250_DEVICE* Device, _Out_ ULONGLONG* Epoch);
// BD-120. The close of a ResetEngine refusal on node 1 or node 2, and on node 0 with AdapterRecoveryMode on
// (TDR recovery S1): it leaves the answer node 0's own
// reset is owed. Takes the Lifecycle mutex, like StartHealthClose, so PASSIVE_LEVEL and no wddm->Lock.
void StartHealthCloseKeepPendingReset(BC250_DEVICE* Device);
void StartHealthRemove(BC250_DEVICE* Device);
void StartHealthEnter(BC250_DEVICE* Device);
void StartHealthLeave(BC250_DEVICE* Device);
void StartHealthDisplayLocked(BC250_DEVICE* Device, BOOLEAN Visible, BOOLEAN Mode);
void StartHealthVisibilityLocked(BC250_DEVICE* Device, BOOLEAN Visible);
void StartHealthCompleted(BC250_DEVICE* Device, ULONG Sequence);
void StartHealthRequest(BC250_DEVICE* Device, BC250_ESCAPE_START_HEALTH* Data, BOOLEAN Admin, ULONG EscapeFlags);
BOOLEAN StartHealthIsReady(BC250_DEVICE* Device, _Out_ ULONGLONG* Generation);
BOOLEAN StartHealthUnfaulted(BC250_DEVICE* Device);     // BD-369: no fault closed the witness, no engine reset

// cumode.c
struct _BC250_ESCAPE_CU_MODE;
void CuModeInitialize(BC250_DEVICE* Device);
void CuModeBegin(BC250_DEVICE* Device);
void CuModePrepare(BC250_DEVICE* Device);
void CuModeFinish(BC250_DEVICE* Device);
NTSTATUS CuModeConfirm(BC250_DEVICE* Device, _In_z_ const char* Why);
void CuModeRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_CU_MODE* Data, BOOLEAN Admin, ULONG EscapeFlags);
void CuModePatchCaps(BC250_DEVICE* Device, _Inout_updates_bytes_(Bytes) PVOID Caps, ULONG Bytes);

// dpm.c
struct _BC250_ESCAPE_DPM;
struct _BC250_ESCAPE_DPM_TUNE;
struct _BC250_ESCAPE_DPM_CURVE;
void DpmInitialize(BC250_DEVICE* Device);
BOOLEAN DpmIsPassiveRequested(void);
BOOLEAN DpmIsPassive(const BC250_DEVICE* Device);
void DpmStart(BC250_DEVICE* Device);
void DpmStop(BC250_DEVICE* Device);
void DpmPause(BC250_DEVICE* Device, POWER_ACTION Action);
void DpmResume(BC250_DEVICE* Device);
void DpmSetStable(BC250_DEVICE* Device, BOOLEAN Enabled);
// BD-127: one more, or one fewer, live compute context of this adapter (a BC2C blob with
// BC250_UMD_C_COMPUTE; wddm.c CreateContext and DestroyContext). Interlocked, any IRQL, no lock: the
// governor thread reads the count at its next tick and selects the compute threshold set while it is above
// zero and one of the contexts has recent work (DpmComputeWork). Delta is +1 or -1 and the count never goes under zero.
void DpmComputeContextAdd(BC250_DEVICE* Device, LONG Delta);
NTSTATUS DpmConfirm(BC250_DEVICE* Device, _In_z_ const char* Why);
// BD-343: the curve half of a confirmation by the rule without output; clears only a curve a display start confirmed.
NTSTATUS DpmConfirmKnownCurve(BC250_DEVICE* Device, _In_z_ const char* Why);
void DpmLogSummary(BC250_DEVICE* Device);
// A copy of the governor's published snapshot, as the last tick left it (zero before the first). Software state only,
// no SMU traffic. Any IRQL up to DISPATCH_LEVEL.
void DpmReadSnapshot(BC250_DEVICE* Device, BC250_DPM_SNAP* Snapshot);
void DpmRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_DPM* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags);
void DpmTuneRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_DPM_TUNE* Data, ULONG Size, BOOLEAN Admin,
                    ULONG EscapeFlags);
// The operator's V/F curve and its trial (0.7.213.1, docs/design/tuner.md, ADR 0020).
void DpmCurveRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_DPM_CURVE* Data, ULONG Size, BOOLEAN Admin,
                     ULONG EscapeFlags);

// cpu.c: the CPU surface (0.7.213.1), the firmware's queue 3 and the core-enable mask
struct _BC250_ESCAPE_CPU;
void CpuInitialize(BC250_DEVICE* Device);
void CpuStart(BC250_DEVICE* Device);
void CpuStop(BC250_DEVICE* Device);
void CpuPause(BC250_DEVICE* Device);
void CpuResume(BC250_DEVICE* Device);
void CpuResumeAlone(BC250_DEVICE* Device);     // BD-293: CpuResume with the joint arm kept off
NTSTATUS CpuConfirm(BC250_DEVICE* Device, _In_z_ const char* Why);
void CpuLogSummary(BC250_DEVICE* Device);
void CpuRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_CPU* Data, ULONG Size, BOOLEAN Admin, ULONG EscapeFlags);


typedef struct BC250_BOARD_MEMORY_PROVIDER {
    void (*Query)(BC250_DEVICE*, BC250_ESCAPE_BOARD_MEMORY*);
    NTSTATUS (*Set)(BC250_DEVICE*, const BC250_ESCAPE_BOARD_MEMORY*);
    NTSTATUS (*Restore)(BC250_DEVICE*, const BC250_ESCAPE_BOARD_MEMORY*);
    void (*Probe)(BC250_DEVICE*, BC250_ESCAPE_BOARD_MEMORY_PROBE*, BOOLEAN, ULONG);
} BC250_BOARD_MEMORY_PROVIDER;
const BC250_BOARD_MEMORY_PROVIDER* BoardMemoryProvider(BC250_DEVICE* Device);
void HardwareInfoWrite(BC250_DEVICE* Device, const UCHAR* VbiosBytes, ULONG VbiosLength);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void HardwareInfoWriteExplicit(BC250_DEVICE* Device,
                               PCWSTR AdapterString,
                               PCWSTR ChipType,
                               PCWSTR BiosString);
#endif
// device_admission.c: the row that admits this device object, from the hardware IDs of Windows. Any other answer than
// success is a refusal with nothing accessed, and Refusal names the failed step. PASSIVE_LEVEL.
NTSTATUS DeviceAdmit(PDEVICE_OBJECT PhysicalDeviceObject, const BC250_DEVICE_PROFILE** Row, PCWSTR* Refusal);
void BoardMemoryIdentityClear(BC250_DEVICE* Device);
void BoardMemoryIdentityCapture(BC250_DEVICE* Device);
void BoardMemoryInitialize(BC250_DEVICE* Device);
void BoardMemoryStart(BC250_DEVICE* Device);
void BoardMemoryStop(BC250_DEVICE* Device);
void BoardMemoryWriteQuery(BC250_DEVICE* Device, BC250_ESCAPE_BOARD_MEMORY* Data);
NTSTATUS AblBoardMemorySet(BC250_DEVICE* Device, const BC250_ESCAPE_BOARD_MEMORY* Data);
NTSTATUS AblBoardMemoryRestore(BC250_DEVICE* Device, const BC250_ESCAPE_BOARD_MEMORY* Data);
void AblBoardMemoryProbeRequest(BC250_DEVICE*, BC250_ESCAPE_BOARD_MEMORY_PROBE*, BOOLEAN, ULONG);
// uma.c: capability query only until a supported CMOS transport is established.
void BoardMemoryRequest(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_BOARD_MEMORY* Data,
                _In_ BOOLEAN Admin, _In_ ULONG EscapeFlags);
void BoardMemoryProbeRequest(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_BOARD_MEMORY_PROBE* Data,
                    _In_ BOOLEAN Admin, _In_ ULONG EscapeFlags);

// hwmon.c
struct _BC250_ESCAPE_HWMON;
void HwmonInitialize(BC250_HWMON_OWNER* Owner);
void HwmonStart(BC250_DEVICE* Device);
void HwmonStop(BC250_HWMON_OWNER* Owner);
void HwmonSample(BC250_DEVICE* Device);                 // the governor thread, PASSIVE_LEVEL, once a second
void HwmonLogLine(BC250_DEVICE* Device, _In_z_ const char* What);
void HwmonRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_HWMON* Data, ULONG EscapeFlags);
// A copy of the published sample. TRUE only when it is a reading: VALID and at most BC250_HWMON_FRESH_MS old, the
// rule of HwmonRequest's FRESH flag. No port access. Any IRQL up to DISPATCH_LEVEL.
BOOLEAN HwmonReadFresh(BC250_DEVICE* Device, BC250_HWMON_SNAP* Snapshot);

// fan.c
struct _BC250_ESCAPE_FAN;
void FanInitialize(BC250_DEVICE* Device);
void FanStart(BC250_DEVICE* Device);
void FanStop(BC250_DEVICE* Device, ULONG Reason);      // enum bc250_fan_reason; idempotent
void FanPause(BC250_DEVICE* Device);
void FanResume(BC250_DEVICE* Device);
void FanResetDevice(BC250_DEVICE* Device);             // HIGH_LEVEL: port writes only
void FanDriverInit(void);
void FanDriverUnload(void);
// The governor thread, after HwmonSample. Load is that step's load feed (fan.h) and may be null.
void FanStep(BC250_DEVICE* Device, LONG TctlMc, BOOLEAN TctlValid, const BC250_FAN_LOAD* Load);
void FanLogLine(BC250_DEVICE* Device, _In_z_ const char* What);
void FanRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_FAN* Data, BOOLEAN Admin, ULONG EscapeFlags);

// perf_data.c (BD-404): DXGKQAITYPE_NODEPERFDATA, ADAPTERPERFDATA, ADAPTERPERFDATA_CAPS and GPUVERSION. NodeCount is
// this start's node count, GfxNodeMask the nodes on the GFX clock (bit n: node ordinal n). Copies published snapshots
// only: no SMU message, no port access. PASSIVE_LEVEL.
NTSTATUS PerfDataQuery(BC250_DEVICE* Device, const DXGKARG_QUERYADAPTERINFO* Query, ULONG NodeCount, ULONG GfxNodeMask);

// smu_metrics.c: the SMU metrics table (0.7.215, docs/design/dpm.md "Power reading")
void SmuMetricsInitialize(BC250_DEVICE* Device);        // AddDevice
// StartDevice, after the SMU owner and VRAM are up and before DpmStart: reads EnableSmuMetrics and maps the page.
// PASSIVE_LEVEL. Never fails the start and sends no message.
void SmuMetricsStart(BC250_DEVICE* Device);
// After DpmStop has joined the governor thread: unmaps the page. PASSIVE_LEVEL, idempotent.
void SmuMetricsStop(BC250_DEVICE* Device);
void SmuMetricsSample(BC250_DEVICE* Device);            // the governor thread, at most once a period
// The ABI 3 tail of RUN_DPM from the published snapshot; TRUE when the reading is fresh (BC250_DPM_FLAG_POWER).
BOOLEAN SmuMetricsFill(BC250_DEVICE* Device, BC250_DPM_METRICS* Out);
// Same single-lock snapshot plus decoded mean core C0 residency (permille) for coupled DPM/CPU governing.
BOOLEAN SmuMetricsFillEx(BC250_DEVICE* Device, BC250_DPM_METRICS* Out,
                         _Out_opt_ ULONG* CpuC0Permille, _Out_opt_ BOOLEAN* CpuC0Valid);
// Read-only copy of the full published SMU metrics snapshot under SnapLock (zero SMU I/O).
void SmuMetricsReadSnap(BC250_DEVICE* Device, _Out_ BC250_SMU_METRICS_SNAP* Out);
void SmuMetricsLogLine(BC250_DEVICE* Device, _In_z_ const char* What);

// telemetry.c: Escape 41 card-neutral telemetry snapshot dispatch (zero hardware I/O).
NTSTATUS TelemetryEscapeDispatch(_In_ BC250_DEVICE* Device, _In_ const DXGKARG_ESCAPE* Escape);

// interop.c
struct _BC250_ESCAPE_INTEROP;
void InteropInitialize(BC250_DEVICE* Device);
void InteropStart(BC250_DEVICE* Device, _Out_opt_ BOOLEAN* GpuPresent, _Out_opt_ BOOLEAN* CddInterop);
BOOLEAN InteropUserBegin(BC250_DEVICE* Device);
void InteropUserEnd(BC250_DEVICE* Device);
void InteropStop(BC250_DEVICE* Device);
void InteropRemove(BC250_DEVICE* Device);
void InteropAdapterPower(BC250_DEVICE* Device, DEVICE_POWER_STATE State, POWER_ACTION Action);
void InteropDriverInit(void);
void InteropDriverUnload(void);
void InteropLogSummary(BC250_DEVICE* Device);
void InteropRequest(BC250_DEVICE* Device, struct _BC250_ESCAPE_INTEROP* Data, ULONG EscapeFlags);
NTSTATUS GuardConfirmStartDurable(void);


// One run of a bring-up sequence through the shim: what adev->backend points at (sequence.c).
typedef struct _BC250_ESCAPE_WRITE BC250_SEQUENCE_WRITE;
typedef struct _BC250_SEQUENCE {
    const char* Name;                   // for the log
    NTSTATUS (*Read)(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);     // the sequence's own table
    NTSTATUS (*Write)(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
    // Optional. PLAN: answer a read instead of performing it (registers whose read has a side effect).
    BOOLEAN (*PlanAnswers)(_In_ struct _BC250_SEQUENCE* Sequence, ULONG DwordIndex, _Out_ ULONG* Value);
    // Optional. A write that must reach the hardware even after the sequence was stopped by a fault.
    BOOLEAN (*PassesFault)(_In_ struct _BC250_SEQUENCE* Sequence, ULONG DwordIndex, ULONG Value);
    PVOID Owner;
    BOOLEAN Dpc;                        // the sequence of ih.c's DPC: no log, no list, nothing shared with the escapes

    BC250_DEVICE* Device;               // set by SequenceBegin
    BOOLEAN Plan;
    BOOLEAN TraceRlcRetirement;         // scoped passive GFX teardown diagnostics, never a quiet predicate
    BOOLEAN TraceBootstrapTlb;          // only inside the PASSIVE-safe unpublished RLC stage scope
    NTSTATUS Fault;                     // first refused register access of the running sequence
    ULONG FaultOffset;
    ULONG WriteCount;
    BC250_SEQUENCE_WRITE* Writes;       // where the writes are listed, may be NULL
    ULONG MaxWrites;
} BC250_SEQUENCE;

// guard.c
NTSTATUS GuardInit(_In_ PDRIVER_OBJECT DriverObject);
void GuardCleanup(void);
void GuardStage(BC250_STAGE Stage);
BC250_STAGE GuardLastStage(void);
NTSTATUS GuardCheckAndCountStart(_In_opt_ BC250_DEVICE* Device, BOOLEAN RequireDurable); // full table needs a durably recorded start
void GuardMarkStopUnconfirmed(void);        // a remove after an unconfirmed GPU stop: refuse starts until reboot
BOOLEAN GuardStopUnconfirmedThisBoot(void);  // TRUE when an earlier image of this boot left that mark
BOOLEAN GuardBootConfirmed(void);           // TRUE when a start of this boot was confirmed (gone at reboot)
void GuardReleaseStart(_In_opt_ BC250_DEVICE* Device); // orderly stop of a started device: give the count back in a confirmed boot (BD-090)
void GuardLog(_In_z_ const char* Format, ...);                  // DbgPrintEx and the log ring; IRQL <= DISPATCH_LEVEL
ULONG GuardReadSetting(_In_z_ PCWSTR Name, ULONG Default);     // REG_DWORD under Parameters, PASSIVE_LEVEL
ULONG GuardConsumeSetting(_In_z_ PCWSTR Name, ULONG Default);  // the same, and a value of 1 is written back as 0
void DriverStateSetBoardAllowed(BOOLEAN allowed);              // positive board gate for BC-250 defaults (ADR 0022)
// EnableHardwarePointer (REG_DWORD under Parameters, read only in DriverEntry, both flavours, absent = 1): the
// BC250_CURSOR_SETTING_* bits that dcn_cursor.c takes at the start. Not a catalog setting (guard.c says why).
void GuardReadHardwarePointer(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardHardwarePointerSetting(void);
// BD-296: DwmForceCpu (REG_DWORD under Parameters, the copy of the router's kill switch, read only in DriverEntry,
// both flavours, absent = off): nonzero when this start is on the CPU desktop route by the kill switch.
void GuardReadDesktopKillSwitch(_In_ PDRIVER_OBJECT DriverObject);
int GuardDesktopKillSwitch(void);
// BD-223: DwmUseDxvk (REG_DWORD under Parameters, the copy of the router's DXVK compositor switch, read only in
// DriverEntry, both flavours, absent = on): nonzero when DXVK WDDM 2.9 is admitted; 0, another type/size or read
// failure suppresses KMD SupportMultiPlaneOverlay so legacy WDDM 1.3 Zink does not black-screen.
void GuardReadDesktopDxvk(_In_ PDRIVER_OBJECT DriverObject);
int GuardDesktopDxvk(void);
// LargePagesSmallCarveout (REG_DWORD under Parameters, read only in DriverEntry, both flavours, absent = 0): 1 lets
// a start with LargePages 1 or 2 use the 2 MiB layout when the carve-out holds no 1 GiB boundary (wddm.c
// WddmSettleLargePageLayout). Every other value is 0. Not a catalog setting (guard.c says why).
void GuardReadLargePagesSmallCarveout(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardLargePagesSmallCarveout(void);
ULONG GuardLargePagesSmallCarveoutForPhoenix(void);
// SystemPages64K and SystemSizes64K (REG_DWORD under Parameters, read only in DriverEntry, both flavours,
// absent = 0): only value 1 enables, and SystemSizes64K is honoured only when SystemPages64K == 1.
void GuardReadSystemPages64K(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardSystemPages64K(void);
ULONG GuardSystemSizes64K(void);
// DpmGovernorMode (REG_DWORD under Parameters, read only in DriverEntry, both flavours, absent = 0):
// 1 enables the coupled pure-integer Q10 state-space DPM/CPU governor on positively identified BC-250 boards.
void GuardReadDpmGovernorMode(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardDpmGovernorMode(void);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab flavour only: EnableVcn (REG_DWORD under Parameters, read only in DriverEntry, absent = 0):
// 1 enables Phoenix VCN 4.0.2 bring-up (non-DPG, P013 Milestone V1a) when VCN 4.0.2 IP is discovered.
void GuardLabReadPhoenixVcn(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardLabPhoenixVcn(void);
// BD-235 lab experiment, lab flavour only: PagingRingStartBytes and PagingRingStartNonce (REG_QWORDs under the
// driver's Parameters key) and PagingBoundaryMode (REG_DWORD), read only in DriverEntry (PASSIVE_LEVEL); the seed is
// consumed once per nonce at StartDevice
// through LabPagingRingStartNonce in the internal persistent state, written and flushed before the seed is used.
void GuardLabReadPagingRingStart(_In_ PDRIVER_OBJECT DriverObject);
// Lab flavour only: LabGdiHwAccel (REG_DWORD under Parameters, read only in DriverEntry), 1 opens the GDI gate, 2
// opens it with the engine path only.
void GuardLabReadGdiHwAccel(_In_ PDRIVER_OBJECT DriverObject);
// Lab flavour only (BD-223): LabScaledPlane (REG_DWORD under Parameters, read only in DriverEntry), the scaled plane
// bits that WddmStart latches (wddm.c BC250_WDDM_SCALED_PLANE_*).
void GuardLabReadScaledPlane(_In_ PDRIVER_OBJECT DriverObject);
// Lab flavour only (BD-293 arm): LabPowerDownFault (REG_DWORD under Parameters, read only in DriverEntry), the step
// 1-5 of the next retained way down that fails (guard.c). GuardLabPowerDownFault(Step) logs and returns TRUE once
// when Step is the named step, else FALSE (BC250_POWER_DOWN_STEP, power_phase.h). PASSIVE_LEVEL, like the way down.
void GuardLabReadPowerDownFault(_In_ PDRIVER_OBJECT DriverObject);
BOOLEAN GuardLabPowerDownFault(ULONG Step);
// Lab flavour only (BD-295 arm): LabCpuRevertFault (REG_DWORD under Parameters, read only in DriverEntry), the bit
// mask of cpu.h BC250_CPU_LAB_FAULT_*. GuardLabCpuFault (declared in cpu.h) clears one bit and returns TRUE once.
void GuardLabReadCpuRevertFault(_In_ PDRIVER_OBJECT DriverObject);
// Lab flavour only (queue-reset.md rows Q3, Q5, Q6): LabGfxHang (node 0) and LabPagingHang (node 1) (REG_DWORD under
// Parameters, read only in DriverEntry), each a delay of 5 to 600 s. GuardLabTakeEngineHang(Node) returns TRUE once
// per node, at the first call after its delay. Any IRQL.
void GuardLabReadEngineHang(_In_ PDRIVER_OBJECT DriverObject);
BOOLEAN GuardLabTakeEngineHang(ULONG Node);
// Lab flavour only (BD-210 G1): LabCpuVisibleOnDemand (REG_DWORD under Parameters, read only in DriverEntry). 0 turns
// off DXGK_ALLOCATIONINFOFLAGS_WDDM2_0.CpuVisibleOnDemand for the UMD and the type-0 LB7A allocations (BD-352);
// absent or any other value keeps it.
void GuardLabReadCpuVisibleOnDemand(_In_ PDRIVER_OBJECT DriverObject);
void GuardLabReadComposeWindows(_In_ PDRIVER_OBJECT DriverObject);
BOOLEAN GuardLabComposeWindows(void);
void GuardLabReadSharedV1Local(_In_ PDRIVER_OBJECT DriverObject);
BOOLEAN GuardLabSharedV1Local(void);
// Lab flavour only (BD-352): LabAllocLogMiB (REG_DWORD under Parameters, read only in DriverEntry), 1 to 4096. Each UMD
// and type-0 LB7A allocation create of at least that many MiB writes one guard-log line (wddm.c). GuardLabAllocLogMiB
// returns the value, 0 for no line. Any IRQL: a value fixed at DriverEntry. The release flavour has neither function.
void GuardLabReadAllocLog(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardLabAllocLogMiB(void);
// Lab flavour only (access_record.h): LabAccessRecord (REG_DWORD under Parameters, read only in DriverEntry), 1 = each
// PnP entry leaves a file with its hardware accesses, or a line in the log that says why there is none.
void GuardLabReadAccessRecord(_In_ PDRIVER_OBJECT DriverObject);
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
// Lab Phoenix KMD non-catalog gate: LabPhoenixWddm (REG_DWORD under Parameters or Parameters\DefaultsV2).
// 1 enables live WDDM 2.9 runtime start on Phoenix; 0 / absent keeps M4 planned-stop proof.
void GuardLabReadPhoenixWddm(_In_ PDRIVER_OBJECT DriverObject);
#endif
// Keep the final result of a recorded Start with its file status, including when KeepLog is off.
void GuardLogKeepRecording(void);
// Lab flavour only: one file <Kind>-<UTC>-<Entry>.bin in the Logs folder of the driver, the header and then the body.
// Success only when all the bytes are written. Where the end of a write cannot come, above PASSIVE_LEVEL or with all
// APCs disabled, it writes nothing and returns STATUS_INVALID_DEVICE_STATE.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS GuardKeepBinary(_In_z_ const char* Kind, _In_z_ const char* Entry,
                         _In_reads_bytes_(HeaderBytes) const void* Header, ULONG HeaderBytes,
                         _In_reads_bytes_opt_(BodyBytes) const void* Body, ULONG BodyBytes);
// Lab flavour only (access_record.c): the build of the running image, TimeDateStamp and SizeOfImage of its PE header.
// The stamp comes from the content of the image (/Brepro), and a signature changes neither of the two. PASSIVE_LEVEL.
void AccessImage(_Out_ ULONG* Stamp, _Out_ ULONG* Bytes);
// At PASSIVE_LEVEL, the recording's Begin for the start that opened it. Zero otherwise.
ULONGLONG AccessAttempt(void);
// Mark a completed report in the start recording that owns this attempt.
BOOLEAN AccessInventorySaved(ULONGLONG Attempt);
ULONGLONG GuardLabCommitPagingRingStart(void);
#endif
// BD-235: no ring reservation straddles ring byte 2^32 (bc250_ring.c; the paging submit pads and publishes first,
// gfx.c GfxSdmaBoundaryLocked). 1 pad with NOPs up to the boundary, proven on unit A (arm-ringstart3 boot a1); 0 no
// pad, a lab control only. The lab flavour reads PagingBoundaryMode (REG_DWORD, Parameters, read only in
// DriverEntry; absent is 1); the release flavour uses this constant.
#define BC250_PAGING_BOUNDARY_RELEASE_MODE 1u
ULONG GuardPagingBoundaryMode(void);    // any IRQL: a value fixed at DriverEntry
// GDI hardware acceleration (docs/design/gdi-hw-accel.md): TRUE only in the lab flavour with LabGdiHwAccel 1;
// the release flavour always returns FALSE. Any IRQL: a value fixed at DriverEntry.
BOOLEAN GuardLabGdiHwAccel(void);
// TRUE only in the lab flavour with LabGdiHwAccel 2: RenderGdi submits no compute dispatch. Any IRQL.
BOOLEAN GuardLabGdiEngineOnly(void);
// BD-223: the LabScaledPlane bits read at DriverEntry in the lab flavour; 0 in the release flavour.
// GuardLabScaledPlaneSet is TRUE only in the lab flavour when LabScaledPlane was present as a REG_DWORD
// (so explicit LabScaledPlane = 0 overrides the release default to 0, while absent uses the release default). Any IRQL.
ULONG GuardLabScaledPlane(void);
BOOLEAN GuardLabScaledPlaneSet(void);
// Stage 2 of the hang recovery: 1 when the lab flavour read LabQueueReset 1 at DriverEntry; 0 in the release
// flavour. Any IRQL. BC250_LAB_QRESET_ENGINE_OFF (LabQueueReset 2, lab flavour, queue-reset.md row Q6): ResetEngine
// runs no stage 2 on any node, so the hang goes on to ResetFromTimeout.
#define BC250_LAB_QRESET_ENGINE_OFF 2u
void GuardLabReadQueueReset(_In_ PDRIVER_OBJECT DriverObject);
ULONG GuardLabQueueReset(void);
// BD-210 G1 and BD-352: TRUE when WddmStart gives the UMD and the type-0 LB7A allocations CpuVisibleOnDemand
// (cpu_view_policy.h Bc250CpuViewOnDemandAllowed). Always TRUE in the release flavour; in the lab flavour FALSE only with
// LabCpuVisibleOnDemand 0. Any IRQL: a value fixed at DriverEntry.
BOOLEAN GuardCpuVisibleOnDemand(void);
// Non-catalog lab Phoenix WDDM 2.9 runtime gate (guard.c): TRUE only in lab Phoenix builds when LabPhoenixWddm == 1.
BOOLEAN GuardLabPhoenixWddm(void);
// BD-114: a REG_DWORD under Windows' own HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers, read only. The
// one value this driver reads there is TdrDelay, the OS's own timeout budget, which our private submit watchdog
// must never undercut (submit_watchdog.h). Read-only: nothing in this driver writes that key - the installer
// does (tools/release/installer/install.ps1, BD-079).
NTSTATUS GuardQuerySetting(_In_z_ PCWSTR Name, _Out_ ULONG* Value); // absent is STATUS_OBJECT_NAME_NOT_FOUND
NTSTATUS GuardStoreSetting(_In_z_ PCWSTR Name, ULONG Value);        // written and flushed
NTSTATUS GuardDeleteSetting(_In_z_ PCWSTR Name);                    // deleted and flushed; absent is success
NTSTATUS GuardVolatileQuery(_In_z_ PCWSTR Subkey, _In_z_ PCWSTR Name, _Out_ ULONG* Value); // gone at reboot
NTSTATUS GuardVolatileStore(_In_z_ PCWSTR Subkey, _In_z_ PCWSTR Name, ULONG Value);
// BD-122: why a start failed, in the StartRecord subkey of the state store's Data key (guard.c), with no gate at
// all - a device with Code 43 answers no escape, so the log ring is unreadable exactly when the reason is wanted.
// GuardStartStep names the step of Bc250StartDevice that is about to run and GuardStartSubStep the step inside
// WddmStart / GpuStartupInitialize (both take a literal of this image). GuardStartStep, GuardStartSubStep, and
// GuardStartDisplay update Device->StartRecord directly at any IRQL and publish to the PDO mirror under
// g_StartMirrorLock when IRQL <= DISPATCH_LEVEL (calls above DISPATCH_LEVEL update Device->StartRecord only).
// GuardStartFailureMark and GuardStartDetail touch Device->StartRecord with no lock (any IRQL). The four recorders
// publish to the mirror (<= DISPATCH_LEVEL) and serialize registry writes at PASSIVE_LEVEL under g_StartRecordLock,
// never returning a failure. Call order of one start: Attempt, then Refused or Failed or Started.
void GuardStartStep(_Inout_opt_ BC250_DEVICE* Device, _In_opt_z_ PCWSTR Step);
void GuardStartSubStep(_Inout_opt_ BC250_DEVICE* Device, _In_opt_z_ PCWSTR SubStep);
// The earliest point of a failure path, before its cleanup runs: the ring lines the record keeps end there, so the
// teardown's own lines cannot push the refusing step's out. The first call of a start wins; any IRQL.
void GuardStartFailureMark(_Inout_opt_ BC250_DEVICE* Device);
// GitHub #38: one line of measured values kept as Detail with a failure (integer conversions only, any IRQL).
void GuardStartDetail(_Inout_opt_ BC250_DEVICE* Device, _In_z_ _Printf_format_string_ PCWSTR Format, ...);
void GuardRecordStartAttempt(_Inout_opt_ BC250_DEVICE* Device);
void GuardRecordStartRefused(_Inout_opt_ BC250_DEVICE* Device, NTSTATUS Status);
void GuardRecordStartFailed(_Inout_opt_ BC250_DEVICE* Device, NTSTATUS Status);
void GuardRecordStartStarted(_Inout_opt_ BC250_DEVICE* Device);
// BD-341: the display-start state of this start (display_start.h), written into every start record as DisplayStart.
void GuardStartDisplay(_Inout_opt_ BC250_DEVICE* Device, ULONG State);
// WDDM 2.6, DxgkDdiCollectDiagnosticInfo (diag_collect.c): the start record in memory, and the AddDevice record that
// Bc250AddDevice writes at each exit. GuardStartRecordView and GuardAddRecordView take no lock and are safe at any
// IRQL; each view names a record only when the record belongs to PhysicalDeviceObject (start_record.h).
// GuardReleaseStartRecord clears and releases a PDO's mirror slot under g_StartMirrorLock (IRQL <= DISPATCH_LEVEL).
void GuardStartRecordView(_In_opt_ PVOID PhysicalDeviceObject, _Out_ BC250_START_RECORD_VIEW* View);
void GuardReleaseStartRecord(_In_opt_ PVOID PhysicalDeviceObject);
void GuardRecordAddDevice(_In_opt_ PVOID PhysicalDeviceObject, _In_opt_z_ PCWSTR Step, NTSTATUS Status);
void GuardAddRecordView(_In_opt_ PVOID PhysicalDeviceObject, _Out_ BC250_ADD_RECORD_VIEW* View);
void GuardRecordStopBegin(BC250_DEVICE* Device);
void GuardRecordStopDone(BC250_DEVICE* Device);
// M15.12: one ResetEngine verdict (hang_recovery.h) into the HangRecovery state records, counters and Last*, flushed
// so it outlives a 0x116 and the reboot. PASSIVE_LEVEL; failures are logged, never returned.
void GuardRecordHangRecovery(ULONG Verdict, ULONG Seq, ULONG Fence, ULONG Kills, ULONG Micros, BOOLEAN WavesPending);
// TDR recovery S1: the same record with LastPath (BC250_HANG_PATH_*; GuardRecordHangRecovery writes the engine path),
// and AdapterRestarts plus one. PASSIVE_LEVEL, flushed, failures logged.
void GuardRecordHangRecoveryPath(ULONG Path, ULONG Verdict, ULONG Seq, ULONG Fence, ULONG Kills, ULONG Micros,
                                 BOOLEAN WavesPending);
void GuardRecordAdapterRestart(void);
struct BC250_WAVE_HEADER;
struct BC250_WAVE_SNAPSHOT;
NTSTATUS GuardRecordWaveSnapshot(const struct BC250_WAVE_HEADER* Header);
NTSTATUS GfxCaptureWaves(BC250_DEVICE* Device, struct BC250_WAVE_SNAPSHOT* Snapshot);
BOOLEAN GfxWaveSampleBegin(BC250_DEVICE* Device);
void GfxWaveSampleEnd(BC250_DEVICE* Device);
BOOLEAN GfxWaveCaptureActive(const BC250_DEVICE* Device);
void GfxRecordWavesBeforeKill(BC250_DEVICE* Device, ULONG Seq, ULONG Fence, ULONG Vmid);

// The log ring, read back through BC250_ESCAPE_GET_LOG. BC250_LOG_LINE comes from bc250kmd_escape.h, which only
// the two files that touch the ring include; a forward declaration keeps it out of everybody else's way.
struct _BC250_LOG_LINE;
ULONG GuardLogSequence(void);                                   // the sequence number the next line will get
ULONGLONG GuardLogMilliseconds(void);                           // the stamp a line written now would get; any IRQL
// BD-097: the log summary's own lines, beside the ring. Between Begin (TRUE) and End every GuardLog of THIS
// thread, outside a DPC, goes into that storage instead of the ring, and End says which sequence number
// GuardLogRead reads the block from. FALSE from Begin means another thread holds it and the lines go into the
// ring, as they always did. GuardLogSummaryBase is the block held now, for a page read of that space.
BOOLEAN GuardLogSummaryBegin(void);
void GuardLogSummaryEnd(_Out_ ULONG* First, _Out_ ULONG* Lines, _Out_ ULONG* Dropped, _Out_ ULONG* RingSeq);
ULONG GuardLogSummaryBase(void);
ULONG GuardLogSummaryDropped(ULONG From);
void GuardLogStats(_Out_ ULONG* Total, _Out_ ULONG* Lost, _Out_ ULONG* Above);
ULONG GuardLogRead(ULONG From, _Out_writes_to_(Max, return) struct _BC250_LOG_LINE* Lines, ULONG Max,
                   _Out_ ULONG* Next);
void GuardLogKeep(void);                                        // the ring into a file under the shared Logs directory; PASSIVE_LEVEL
void GuardLogKeepEpisode(_In_z_ PCWSTR Label);                  // one kept file per device start and per stop; PASSIVE_LEVEL
BOOLEAN GuardKeepActive(void);  // BD-195: KeepLog set, PASSIVE_LEVEL and special APCs on, so a GuardLogKeep here is safe
// Where the ring and its cursor live, for hang.c's dump pages. Static storage: no lock, any IRQL.
void GuardLogDumpRegion(_Outptr_ const void** Ring, _Out_ SIZE_T* RingBytes, _Outptr_ const void** Cursor);

// hang.c: progress records and the test-only hang detector. The recorders take no
// lock, allocate nothing, touch no register and never log: callable at any IRQL, the interrupt routine's included.
extern BC250_PROGRESS g_Bc250Progress;
void ProgressEnter(BC250_PROGRESS_SITE_ID Site);
void ProgressEnterInput(BC250_PROGRESS_SITE_ID Site, LONG Input);
void ProgressExit(BC250_PROGRESS_SITE_ID Site, LONG Value);
void ProgressIhVector(ULONG ClientId, ULONG SourceId);
void ProgressIhDone(ULONG Passes, BOOLEAN Requeued);
void ProgressDrainDone(ULONG Iterations, ULONG Retired, ULONG Exit);   // Exit: PAGING_DRAIN_EXIT
// PASSIVE_LEVEL, serialized by dxgkrnl's PnP and power calls (Level Three). Start after the WDDM state exists and
// the device is marked started; Stop before any of it goes. Stop is idempotent. Pause/Resume bracket power changes.
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorDriverInit(void);
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorStart(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorStop(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorPause(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorResume(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) void HangDetectorDriverUnload(void);

// mmio.c
NTSTATUS MmioCheckResources(_In_ const BC250_DEVICE* Device);   // before the first access to the function
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS MmioStart(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) void MmioStop(_Inout_ BC250_DEVICE* Device);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS MmioFindRegisterBar(_In_ const BC250_DEVICE* Device, _Out_ PHYSICAL_ADDRESS* Start);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS MmioFindRegisterBarEx(_In_ const BC250_DEVICE* Device, _Out_ PHYSICAL_ADDRESS* Start,
                                                              _Out_opt_ ULONG* Length);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS MmioMap(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Address, ULONG Bytes,
                                                _Out_ volatile ULONG** Registers);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS MmioUnmap(_In_ const BC250_DEVICE* Device, _In_ volatile ULONG* Registers);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS InventoryAdmit(_Inout_ BC250_DEVICE* Device);    // inventory.c
NTSTATUS MmioRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioReadClockTsc(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
NTSTATUS MmioGartRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioGartWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
ULONG MmioGartTable(_Outptr_ const unsigned long** Table);
NTSTATUS MmioPspRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioPspWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
NTSTATUS MmioGfxRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioGfxWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
NTSTATUS MmioIhRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
NTSTATUS MmioIhWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value);
// ADR 0011 point 3: the DCN dump's own registers (dcn.c), read-only, no write side of this pair. What
// MmioDcnTable() hands back is generated by gen_regs.py (regs.generated.h: g_DcnRegisters, BC250_DCN_REG_INFO_COUNT).
typedef struct _BC250_DCN_REG_INFO {
    const char* Name;                   // the mm* name (third_party/linux-amdgpu/dcn_2_0_1_offset.h), "mm" dropped
    unsigned long Offset;               // BAR5 byte offset (tools/regcalc, ip DMU)
} BC250_DCN_REG_INFO;
NTSTATUS MmioDcnRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
ULONG MmioDcnTable(_Outptr_ const BC250_DCN_REG_INFO** Table);
// 0.7.20 (ADR 0011 point 3 step 2): the write side, g_MmioDcnWriteAllow's HUBP0/OTG0 registers only (from 0.7.216.20
// also the three plane format registers, gen_regs.py's DCN_WRITE_REGISTERS), gated
// by Device->DcnWriteEnabled.
// 0.7.24 (ADR 0011 point 3 step 3, review 16 section 24): Quiet skips the per-write
// GuardLog. For the two hot paths this step adds - DcnVsyncInterrupt's ack, once every vblank at DIRQL for as
// long as the hardware vsync stays armed, and DcnFlipWriteSequence when called from the DDI's own
// DcnFlipSourceAddress (already summarized by its own capped GuardLog) - so a live desktop does not call
// DbgPrintEx from the ISR on every frame forever.
NTSTATUS MmioDcnWriteEx(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value, BOOLEAN Quiet);

// ih.c
struct _BC250_ESCAPE_IH;
NTSTATUS IhStart(_Inout_ BC250_DEVICE* Device);
void IhStop(_Inout_ BC250_DEVICE* Device);
// PASSIVE retained power transition; same GART mappings required before resume.
NTSTATUS IhSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume);
void IhPowerLost(BC250_DEVICE* Device);     // BD-188 D-2: see GfxPowerLost
void IhRemove(_Inout_ BC250_DEVICE* Device);
BOOLEAN IhInterrupt(_Inout_ BC250_DEVICE* Device);
void IhDpc(_Inout_ BC250_DEVICE* Device);
BOOLEAN IhTakeVsync(_Inout_ BC250_DEVICE* Device);
BOOLEAN IhIsActive(_In_ const BC250_DEVICE* Device);
void IhEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_IH* Data);
// PASSIVE_LEVEL; caller supplies nonpaged report storage, retained through completion.
NTSTATUS IhInitializeHardware(BC250_DEVICE* Device, struct _BC250_ESCAPE_IH* Report);

// dcn.c (ADR 0011 point 3): a read-only dump, no gate of its own beyond BAR5 being mapped, no sequence, no
// Device state - so, unlike gart.c/psp.c/gfx.c/ih.c, no Start/Stop and no GartLock.
struct _BC250_ESCAPE_DCN_OBSERVE;
void DcnObserve(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_DCN_OBSERVE* Data,
    _In_ BOOLEAN Admin, _In_ ULONG EscapeFlags);
struct _BC250_ESCAPE_DCN;
void DcnEscape(_In_ const BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_DCN* Data);

// dcn.c (BC250_ESCAPE_RUN_FBDUMP, 2026-09-22): a read-only band of the scanned-out surface's pixels, for
// bc250kmd_cli fbdump / mon.py scanout. PASSIVE_LEVEL only (MmMapIoSpaceEx); no register write; no gate beyond
// EnableMmio, the same condition DcnEscape answers to.
struct _BC250_ESCAPE_FBDUMP;
void FbdumpEscape(_In_ const BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_FBDUMP* Data);

// dcn.c (0.7.20, ADR 0011 point 3 step 2): the gated flip. PASSIVE_LEVEL only (KeStallExecutionProcessor's poll,
// MmMapIoSpaceEx for the optional fill). Physical is a system physical address (M31); ignored when Restore is
// set, when the target is instead Device->DcnFirmwareAddress. No GartLock: DMU is not on the register set any
// GART/PSP/GFX/IH sequence touches, so nothing here can race a bring-up sequence, only a second flip escape -
// which dxgkrnl already serializes through Escape->Flags.HardwareAccess like every write escape in this driver.
struct _BC250_ESCAPE_DCNFLIP;
void DcnFlipEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_DCNFLIP* Data);
// The stop path's undo (pnp.c, ADR 0011 consequences): flips back to the firmware's address when Device->DcnDiverged
// says the most recent flip left it somewhere else. A no-op, logged as one, when it does not - so pnp.c can call
// it unconditionally rather than reach into dcn.c's state.
NTSTATUS DcnStop(_Inout_ BC250_DEVICE* Device);
NTSTATUS DcnSetVisibility(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible);
NTSTATUS DcnSetSourceVisibility(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible);
NTSTATUS DcnBeginStartVisibility(_Inout_ BC250_DEVICE* Device, _Out_ BOOLEAN* Touched);
NTSTATUS DcnRestorePostDisplay(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WRITER_CLAIM* Claim);
NTSTATUS DcnRuntimeSurface(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible, _In_ const BC250_WRITER_CLAIM* Claim);
NTSTATUS DcnRestorePostDisplaySerialized(_Inout_ BC250_DEVICE* Device);
NTSTATUS DcnFlipToFirmwareSurface(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WRITER_CLAIM* Claim);   // the same without the unblank (modeset.c)

// dcn.c (0.7.24, ADR 0011 point 3 step 3): SetVidPnSourceAddress's own path - the same M87 write sequence
// DcnFlipEscape uses (step 2), never PollFlipPending's blocking poll (this may run above DISPATCH_LEVEL, per
// d3dkmddi.h's own annotation of DXGKDDI_SETVIDPNSOURCEADDRESS: PASSIVE_LEVEL..PROFILE_LEVEL-1). CardAddress is
// what dxgkrnl's DXGKARG_SETVIDPNSOURCEADDRESS.PrimaryAddress carries (wddm.c's segment BaseAddress numbers,
// Device->VramMcBase + an offset), not the physical address DCN wants; PhysicalOut, if not NULL, gets the
// translated address for the caller's own log line. STATUS_DEVICE_NOT_READY with the gate closed,
// STATUS_ACCESS_DENIED when the address does not translate inside the carve-out or fails the escape's own 4
// KiB/range rule. PlaneFormat (plane_format.h, 0.7.216.20) is the surface's plane format: its bytes a pixel are the
// pitch's unit, and a format other than the plane's current one is programmed in the same locked update as the
// address. STATUS_NOT_SUPPORTED for a format other than ARGB8888 when the firmware's format did not decode.
// Immediate (BD-170) is DXGK_SETVIDPNSOURCEADDRESS_FLAGS.FlipImmediate: SURFACE_FLIP_TYPE 1 for this flip only,
// 0 (the next VUPDATE) otherwise. DcnImmediateObserve below is the caller's bounded completion check. Wrote (BD-170
// r6) is TRUE once the write sequence started: a failure with Wrote FALSE wrote nothing (the admission refused it),
// and a failure with Wrote TRUE is unknown, never proof that nothing was written.
NTSTATUS DcnFlipSourceAddress(_Inout_ BC250_DEVICE* Device, ULONGLONG CardAddress, ULONG Pitch, ULONG PlaneFormat,
    ULONGLONG AllocationBytes, BOOLEAN Immediate, _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote);
// BD-223: the same flip for a multiplane-overlay plane 0 of its own size. Shape is the plane's scaler plan
// (dcn_plane.c Bc250PlanePrepare), whose source size is the surface's; NULL is DcnFlipSourceAddress. The shape is
// written inside the same OTG lock as the address, and only when it differs from the one on the pipe.
NTSTATUS DcnFlipSourceAddressShaped(_Inout_ BC250_DEVICE* Device, ULONGLONG CardAddress, ULONG Pitch,
    ULONG PlaneFormat, ULONGLONG AllocationBytes, BOOLEAN Immediate, _In_opt_ const BC250_SCALER_PLAN* Shape,
    _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote);
typedef struct _BC250_FLIP_REQ {
    ULONGLONG CardAddress;
    ULONGLONG AllocationBytes;
    const BC250_SCALER_PLAN* Shape;
    ULONG Pitch;
    ULONG PlaneFormat;
    BOOLEAN Immediate;
} BC250_FLIP_REQ;
// Multi-source flip dispatch: routes SourceId to every bound OTG/pipe (single-pipe Pipe 0, Pipe 1, or clone).
NTSTATUS DcnFlipSourceAddressForSource(_Inout_ BC250_DEVICE* Device, ULONG SourceId, _In_ const BC250_FLIP_REQ* Req,
    _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote);
// Lift a commit-time blank (BC250_PATH_BLANK_UNTIL_PLANE) from inside L after an OS plane flip succeeds.
void DcnCommitBlankLift(_Inout_ BC250_DEVICE* Device);
// BD-223: the pitch a full-size flip must have on the pipe as it is committed (DcnFlipSourceAddress's own rule).
ULONG DcnPlanePitch(_In_ BC250_DEVICE* Device);
// BD-223 stage S2: what Check's DML step answered, for its log line. Status is ConnectorLinkPlaneDml's; the rest is
// that call's summary (connector.h) and the global sync of the plan and of OTG0.
typedef struct _BC250_DCN_PLANE_CHECK {
    NTSTATUS Status;
    int Result;
    ULONG Valid, DispClockKhz, DppClockKhz, BudgetDispKhz, BudgetDppKhz;
    ULONG VStartup, VReady, VUpdateOffset, VUpdateWidth;
    ULONG OtgVStartup, OtgVUpdateOffset;
} BC250_DCN_PLANE_CHECK;
struct _BC250_PLANE_PLAN;
// PASSIVE_LEVEL (CheckMultiPlaneOverlaySupport2). DML for the plane at Pitch (bytes, BytesPerPixel its unit), the
// clock budget, the global sync against OTG0 and the requestor's own range checks. An approved plane is kept with
// its whole plan under the mode stamp read before DML ran, so that a flip can program the plan (DcnPlaneShapeLocked)
// without DML. Returns the verdict (dcn_plane.h enum bc250_plane_verdict).
ULONG DcnPlaneCheck(_Inout_ BC250_DEVICE* Device, _In_ const struct _BC250_PLANE_PLAN* Plan, ULONG Pitch,
    ULONG BytesPerPixel, _Out_ BC250_DCN_PLANE_CHECK* Out);
// Any level, no lock: TRUE when Check approved Shape at Pitch under the mode on the screen now, or when the pipe
// shows that plane already.
BOOLEAN DcnPlaneApproved(_In_ BC250_DEVICE* Device, _In_ const BC250_SCALER_PLAN* Shape, ULONG Pitch);
// MmioStart: an empty approval table and no plane requestor on the pipe.
void DcnPlaneStateReset(_Inout_ BC250_DEVICE* Device);
// Every mode program of the pipe. PipeProgrammed: the caller writes the mode's requestor and global sync too.
void DcnPlaneShapeModeset(_Inout_ BC250_DEVICE* Device, BOOLEAN PipeProgrammed);
BOOLEAN DcnPlaneShapeIs(_In_ const BC250_DEVICE* Device, _In_opt_ const BC250_SCALER_PLAN* Shape);
BOOLEAN DcnPlaneShapeCurrent(_In_ const BC250_DEVICE* Device, _Out_ BC250_SCALER_PLAN* Shape);
// BD-223 / WDK SupportMultiPlaneOverlayImmediateFlip: TRUE iff programming (Shape, Pitch, PlaneFormat) on
// the hardware plane right now changes only the physical surface address (no scaler, requestor, global sync,
// pitch, or pixel-format reprogram). Single authoritative predicate shared by WddmFlipTransaction and
// DcnFlipSourceAddressShaped inside L.
BOOLEAN DcnFlipIsAddressOnly(_In_ const BC250_DEVICE* Device, _In_opt_ const BC250_SCALER_PLAN* Shape,
                             ULONG Pitch, ULONG PlaneFormat);
// DIRQL-safe OPTC DRR VTotalMin/Max update inside OTG_MASTER_UPDATE_LOCK for keep-surface MPO3 Duration changes.
NTSTATUS DcnUpdateVrrDrr(_Inout_ BC250_DEVICE* Device, ULONG VTotalMin, ULONG VTotalMax);

// dcn_cursor.c: the hardware pointer of pipe 0. Lock order: the connector's
// transaction, then the cursor's shape mutex, then its spin lock.
// BC250_CURSOR_PIPE, what a pipe gives the cursor, is in the plain header.
#include "dcn_cursor_shape.h"
NTSTATUS DcnCursorPrepare(_Inout_ BC250_DEVICE* Device);       // StartDevice, after ConnectorBufferPrepare
void DcnCursorRelease(_Inout_ BC250_DEVICE* Device);           // StopDevice, with ConnectorBufferRelease
ULONG DcnCursorPlanWidth(_In_ const BC250_DEVICE* Device);     // the DML CursorWidth: 256, or 0 without the pointer
BOOLEAN DcnCursorCaps(_In_ BC250_DEVICE* Device);              // DXGK_DRIVERCAPS: report a hardware pointer
void DcnCursorStop(_Inout_ BC250_DEVICE* Device);              // every exit path: off for the rest of this start
void DcnCursorOffQuiet(_Inout_ BC250_DEVICE* Device);          // bugcheck and reset: any IRQL, no lock, no log
void DcnCursorPipeGone(_Inout_ BC250_DEVICE* Device);          // the pipe is about to change: off, spin lock only
void DcnCursorPipeReady(_Inout_ BC250_DEVICE* Device, _In_ const BC250_CURSOR_PIPE* Pipe);  // PASSIVE
void DcnCursorRefresh(_Inout_ BC250_DEVICE* Device);           // rotation or source size changed; PASSIVE
void DcnCursorPlaneChanged(_Inout_ BC250_DEVICE* Device);      // after a plane geometry publication; any IRQL
void DcnCursorPlaneDpc(_Inout_ BC250_DEVICE* Device);          // remap the stored pointer position; <= DISPATCH
NTSTATUS DcnCursorSetShape(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_SETPOINTERSHAPE* Arg);
NTSTATUS DcnCursorSetPosition(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_SETPOINTERPOSITION* Arg);
// BD-170: after an immediate flip, sample P' (SURFACE_FLIP_PENDING clear and PRIMARY_SURFACE_ADDRESS read back as
// Physical) for at most BC250_DCN_IMMEDIATE_OBSERVE_US after the programming and record the result (dcn.c says why).
// ProgramStartQpc and ProgramEndQpc are KeQueryPerformanceCounter just before DcnFlipSourceAddress and just after it
// returned; Physical is that call's PhysicalOut. Generation is wddm.c's PrimarySequence and ExpectedGeneration the odd
// value the transaction holds it at: another value at the start or the end of the observation is
// BC250_DCN_IMMEDIATE_SUPERSEDED. Called inside L only (wddm.c's WddmFlipLocked); no lock, no log line.
// Flags is the request's DXGK_SETVIDPNSOURCEADDRESS_FLAGS.Value, kept in the record as it came.
// Returns the BC250_DCN_IMMEDIATE_* outcome; only DONE and DONE_LATE are P'.
ULONG DcnImmediateObserve(_Inout_ BC250_DEVICE* Device, ULONGLONG CardAddress, ULONGLONG Physical,
    LONGLONG ProgramStartQpc, LONGLONG ProgramEndQpc, _In_ volatile LONG* Generation, ULONG ExpectedGeneration,
    ULONG Flags);
// BD-170 r6 (docs/design/vidpn-flip.md section 7.2): the facts that wddm.c reads inside L, and E5's blank request. No
// wait, no log line, any IRQL. DcnHubpDrained: 1 when HUBP0_DCHUBP_CNTL has HUBP_BLANK_EN, HUBP_TTU_DISABLE and
// HUBP_NO_OUTSTANDING_REQ all set, 0 when not, -1 when the read failed. DcnOtgRunning: OTG0_OTG_CONTROL.OTG_MASTER_EN,
// 1 or 0, and -1 when the read failed. DcnFaultBlank: one read-modify-write of HUBP0_DCHUBP_CNTL that sets HUBP_BLANK_EN and
// HUBP_TTU_DISABLE.
int DcnHubpDrained(_In_ const BC250_DEVICE* Device);
#define BC250_DCN_WRITER_RETIRE_US 45000u
typedef struct _BC250_DCN_WRITER_BRIDGE {
    ULONGLONG Physical;
    ULONG Pitch;
    LONGLONG ProgramEndQpc;
    BOOLEAN Retired;
    // BD-195: Retired without a proof of the plane's address, because no runtime mode is applied after a link change
    // (RuntimeDisplayChanged 1, RuntimePostValid 0): no application allocation can be the source (DcnWriterBridge).
    BOOLEAN NoApplicationSource;
} BC250_DCN_WRITER_BRIDGE;
// WriterActive and its odd Generation already belong to the caller under L. Validate and program the owned
// bridge only; no frame-length wait inside L. Retired names a stable already-owned surface proved without a write.
NTSTATUS DcnWriterBridge(_Inout_ BC250_DEVICE* Device, _In_ volatile LONG* Generation,
    ULONG ExpectedGeneration, _Out_ BOOLEAN* Wrote, _Out_ BC250_DCN_WRITER_BRIDGE* Bridge);
// PASSIVE_LEVEL and outside L, with WriterActive/BUSY retained. The 45 ms budget (BD-575: covers one frame at
// 24/30/60 Hz) begins at ProgramEndQpc, including time spent leaving L. No caller may release the old allocation
// or begin long display writes until this succeeds.
NTSTATUS DcnWriterBridgeRetire(_Inout_ BC250_DEVICE* Device, _In_ volatile LONG* Generation,
    ULONG ExpectedGeneration, _In_ const BC250_DCN_WRITER_BRIDGE* Bridge);
int DcnOtgRunning(_In_ const BC250_DEVICE* Device);
// BD-407: HUBP0_DCHUBP_CNTL.HUBP_BLANK_EN, 1 or 0, and -1 when the read failed. No wait, no log line, any IRQL.
int DcnPlaneBlanked(_In_ const BC250_DEVICE* Device);
// Per-OTG plane blank state: 1 blanked, 0 not, -1 read failed or unmapped OTG.
int DcnPlaneBlankedForOtg(_In_ const BC250_DEVICE* Device, ULONG OtgIndex);
NTSTATUS DcnFaultBlank(_Inout_ BC250_DEVICE* Device);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-170 r6, the lab flavour's witnesses (docs/design/vidpn-flip.md section 7.2), never in the release flavour. For an
// immediate request that edge E programs: DcnWitnessArm, before the programming, clears the HUBP0 flip event so that
// an event read later belongs to this flip (Fresh); DcnWitnessRead, after the shipping decision, reads the event (E)
// and SURFACE_EARLIEST_INUSE in both word orders (R). Each pair is masked to its fields, as PRIMARY_SURFACE_ADDRESS is
// for P'. Inside L, no wait, no log line. Arm does nothing for a request that is not immediate.
typedef struct _BC250_DCN_WITNESS_ARM {
    NTSTATUS Status;            // the clear's reads and writes; STATUS_NOT_SUPPORTED when not armed
    ULONG InterruptBefore;      // HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT before the clear
    ULONG InterruptCleared;     // and after it
    ULONG PendingBefore, PendingAfter; // FLIP_CONTROL around the event clear
    BOOLEAN Fresh;              // clear succeeded with no pending flip on either side
} BC250_DCN_WITNESS_ARM;
typedef struct _BC250_DCN_WITNESS_READ {
    ULONG Interrupt;            // SURFACE_FLIP_INTERRUPT after the decision
    BOOLEAN Event;              // its SURFACE_FLIP_OCCURRED
    ULONG Low1, High1;          // EARLIEST_INUSE, low word first (AMD hubp1_is_flip_pending's order)
    ULONG High2, Low2;          // then high word first (AMD hubp1_read_state's order)
    ULONGLONG Earliest1;        // the first pair, masked
    ULONGLONG Earliest2;        // the second pair, masked
} BC250_DCN_WITNESS_READ;
void DcnWitnessArm(_In_ const BC250_DEVICE* Device, BOOLEAN Immediate, _Out_ BC250_DCN_WITNESS_ARM* Arm);
NTSTATUS DcnWitnessRead(_In_ const BC250_DEVICE* Device, _Out_ BC250_DCN_WITNESS_READ* Read);
#endif
// M15.14 (0.7.216.20): read the firmware's plane format registers once per start, before any flip can change them
// (WddmStart). Read-only. Afterwards Device->DcnPlaneFormats says whether a flip may program another format.
void DcnCaptureFirmwareFormat(_Inout_ BC250_DEVICE* Device);
// BD-197: whether a flip may program another format now (dcn.c), which the scan-out caps trailer publishes.
BOOLEAN DcnPlaneFormatsOpen(_In_ BC250_DEVICE* Device);
// BD-197: a connector commit programmed the pipe with this DET plane-1 base (connector_link.c Apply, right after
// Bc250Dcn201PipeApply). From then on the format registers keep it (DcnPlaneFormatRegisters). State only.
void DcnPipeConnectorPlan(_Inout_ BC250_DEVICE* Device, ULONG DetPlane1);
// Non-blocking hardware observations: pending includes EARLIEST_INUSE mismatch.
// Scanout returns the actual card address, independently of request publication.
BOOLEAN DcnFlipPending(_In_ const BC250_DEVICE* Device, ULONGLONG RequestedAddress);
BOOLEAN DcnFlipPendingForOtg(_In_ const BC250_DEVICE* Device, ULONG OtgIndex, ULONGLONG RequestedAddress);
NTSTATUS DcnReadScanoutAddress(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* CardAddress);
NTSTATUS DcnReadScanoutAddressForOtg(_In_ const BC250_DEVICE* Device, ULONG OtgIndex, _Out_ ULONGLONG* CardAddress);
NTSTATUS DcnReadScanLineForOtg(_In_ const BC250_DEVICE* Device, ULONG OtgIndex, _Out_ BOOLEAN* InBlank, _Out_ UINT* ScanLine);
NTSTATUS DcnReadScanLine(_In_ const BC250_DEVICE* Device, _Out_ BOOLEAN* InBlank, _Out_ UINT* ScanLine);
// The hardware vsync interrupt's own enable/ack (0.7.24, ADR 0011 point 3 step 3). DcnVsyncEnable is
// wddm.c's WddmVSyncArm's hardware branch: a read-modify-write of OTG0_OTG_GLOBAL_SYNC_STATUS that sets or
// clears VUPDATE_NO_LOCK_INT_EN and always acks whatever VUPDATE_NO_LOCK_EVENT_CLEAR finds pending, so neither
// turning the source on nor off can leave a stale event behind. DcnVsyncInterrupt is pnp.c's
// Bc250InterruptRoutine's own call, at DIRQL: a no-op unless Device->VidPnFlipEnabled and Device->DcnVsyncArmed
// are both true, otherwise one MmioDcnRead and, only when VUPDATE_NO_LOCK_EVENT_OCCURRED is set, one quiet
// MmioDcnWriteEx that acks it and queues the DPC. Neither takes a lock (mmio.c's MmioDcnRead/MmioDcnWriteEx
// take none), which is what makes the second one legal at DIRQL - Quiet=TRUE is what keeps it fast (review 16
// section 24: no DbgPrintEx from here on every vblank).
NTSTATUS DcnVsyncEnable(_Inout_ BC250_DEVICE* Device, BOOLEAN On);
void DcnLogVsyncSnapshot(_In_ const BC250_DEVICE* Device);
// BD-422: the output path of pipe 0 as the hardware holds it now (timing, DIG FIFO, pipe geometry), three lines
// for `log summary only`. Same caller and rules as DcnLogVsyncSnapshot: reads only, no wait, no write.
void DcnLogOutputSnapshot(_In_ const BC250_DEVICE* Device);
BOOLEAN DcnVsyncInterrupt(_Inout_ BC250_DEVICE* Device);
void DcnVsyncFromVector(_Inout_ BC250_DEVICE* Device);

// 2026-09-22 (ADR 0011 consequences, facts M97/M100): the present path's own destination once the flip has
// moved the scanout away from the firmware's framebuffer. PASSIVE_LEVEL only (MmMapIoSpaceEx/MmUnmapIoSpace);
// the only caller is wddm.c's WddmPresentBlit, which already requires PASSIVE_LEVEL for its own source
// mapping. DcnScanoutMapping remaps only when Device->DcnCurrentAddress changed since the last call - once a
// flip, not once a present (M97: one flip served 60 presents) - and re-validates the address with the same
// AddressAllowed/DcnAddressFits rule DcnFlipSourceAddress itself refused it against, never trusting that a
// past check still holds. FALSE (*Mapping left NULL) whenever the flip is not live (Device->DcnDiverged
// clear) or the mapping could not be made, either way leaving the POST framebuffer as the caller's own
// fallback - this function never decides that, it only reports what it could map.
// DcnUnmapScanout tears the mapping down; called from WddmStop and, idempotently, from DcnStop
// (docs/design/vidpn-flip.md section 8's stop order has WddmStop run first, so DcnStop's own call finds it
// already NULL in the ordinary case).
// BD-289: DcnScanoutMapping requires the caller to hold the scan-out mutex (DcnScanoutLock) and to keep it while it
// uses *Mapping. DcnUnmapScanout takes the mutex itself. PASSIVE_LEVEL (APC_LEVEL at most for the mutex).
BOOLEAN DcnScanoutMapping(_Inout_ BC250_DEVICE* Device, _Out_ PVOID* Mapping, _Out_ SIZE_T* Length, _Out_ ULONG* Pitch);
void DcnUnmapScanout(_Inout_ BC250_DEVICE* Device);
// BD-289 second form: a kept CPU mapping of VRAM for the CPU present blit (blit_map_cache.h). The caller holds the
// scan-out mutex for the call and while it uses the mapping, and never releases it. NULL when it cannot be mapped.
PVOID DcnBlitMap(_Inout_ BC250_DEVICE* Device, PHYSICAL_ADDRESS Physical, SIZE_T Length, ULONG Access);
void DcnBlitForget(_Inout_ BC250_DEVICE* Device, _In_ const void* Mapping);
void DcnScanoutLock(_Inout_ BC250_DEVICE* Device);
void DcnScanoutUnlock(_Inout_ BC250_DEVICE* Device);
BOOLEAN DcnScanoutLockHeld(_In_ const BC250_DEVICE* Device);

// sequence.c
void SequenceBegin(_Out_ BC250_SEQUENCE* Sequence, _In_ BC250_DEVICE* Device, BOOLEAN Plan,
                   _Out_writes_opt_(MaxWrites) BC250_SEQUENCE_WRITE* Writes, ULONG MaxWrites);

// vram.c
struct _BC250_ESCAPE_MEMORY;
NTSTATUS VramStart(_Inout_ BC250_DEVICE* Device);
void VramStop(_Inout_ BC250_DEVICE* Device);
void VramEscape(_In_ const BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_MEMORY* Data);
// Where in VRAM the firmware's framebuffer is, if its address is inside one of the two views we know. Needs the
// VRAM carve-out to have been identified (EnableVram); wddm.c carves its segment clear of the answer.
PVOID VramMapCpuRange(_In_ const BC250_DEVICE* Device, PHYSICAL_ADDRESS Physical, SIZE_T Length, ULONG Access);
ULONG VramMappingProtection(_In_ const BC250_DEVICE* Device, ULONGLONG Physical, SIZE_T Length, ULONG Access);
BOOLEAN VramFramebufferOffset(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset);
// The VRAM range the firmware framebuffer occupies: its offset and its byte count (Post.Pitch * Post.Height).
// BD-341: a start without a firmware display has an empty range at offset 0. FALSE when the offset is unknown or a
// present display has a zero size; every placement above the framebuffer (wddm.c, connector_buffer.c) uses this.
BOOLEAN VramFramebufferExtent(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset, _Out_ ULONGLONG* Bytes);
// The one check of the top of VRAM against that range: STATUS_SUCCESS when the range ends at or below
// VramLength - TopBytes, STATUS_CONFLICTING_ADDRESSES when it reaches into the window, and
// STATUS_DEVICE_CONFIGURATION_ERROR when the range is unknown. gart.c, psp.c, gpumem.c and the start use it.
NTSTATUS VramFirmwareRangeBelowTop(_In_ const BC250_DEVICE* Device, ULONGLONG TopBytes);

// gart.c
struct _BC250_ESCAPE_GART;
NTSTATUS GartStart(_Inout_ BC250_DEVICE* Device);
void GartPrepareStop(_Inout_ BC250_DEVICE* Device);
void GartStop(_Inout_ BC250_DEVICE* Device);
void GartEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_GART* Data);
// PASSIVE_LEVEL; caller supplies nonpaged report storage, retained through completion.
// Retained-power ownership predicates require GartLock; they do not touch MMIO.
BOOLEAN GfxPowerIsSuspended(const BC250_DEVICE* Device);
NTSTATUS GpuSetPowerRetained(BC250_DEVICE* Device, DEVICE_POWER_STATE State, POWER_ACTION Action);
// The way down: display half, then GpuSetPowerRetained, which runs whatever the display half answers (BD-188).
NTSTATUS PowerAdapterDown(BC250_DEVICE* Device, DEVICE_POWER_STATE State, POWER_ACTION Action);
// BD-293: after a D0 that ends in BC250_POWER_FAILED, the SMU owner again for the CPU surface alone.
void PowerFailedThermal(BC250_DEVICE* Device);
NTSTATUS GfxSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume);
// BD-188 D-2. The witness register of power_loss.h (Id BC250_POWER_WITNESS_*), through
// the GFX sequence's register table. PASSIVE_LEVEL, takes GartLock.
NTSTATUS GfxPowerWitnessWrite(BC250_DEVICE* Device, ULONG Id, ULONG Value);
NTSTATUS GfxPowerWitnessRead(BC250_DEVICE* Device, ULONG Id, _Out_ ULONG* Value);
// After the witness proved that the power was lost: each block takes the software state of its hardware at power-on
// (suspended, nothing loaded, nothing enabled), so that the normal retained restore runs. Each logs what it
// changed. PASSIVE_LEVEL, before the first restore step.
void GfxPowerLost(BC250_DEVICE* Device);
void PspPowerLost(BC250_DEVICE* Device);
void GartPowerLost(BC250_DEVICE* Device);
// WddmResumeRetained with work lost to the power: the engines are restored and only that work stops the normal
// readiness answer.
BOOLEAN GfxSubmitRestoredWithLostWork(_In_ const BC250_DEVICE* Device);
BOOLEAN PspPowerIsSuspended(const BC250_DEVICE* Device);
NTSTATUS GartSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume);
NTSTATUS PspSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume, struct _BC250_ESCAPE_PSP* Report);
NTSTATUS GartInitializeHardware(BC250_DEVICE* Device, struct _BC250_ESCAPE_GART* Report);
struct amdgpu_device;
// With GartLock held: the shim's device (register bases, VRAM window), set up if it was not yet, and whether the
// GART sequence is enabled.
NTSTATUS GartDevice(_In_ BC250_DEVICE* Device, _Outptr_ struct amdgpu_device** Adev, _Out_ BOOLEAN* Enabled);
// PASSIVE_LEVEL: captures geometry under GartLock, no hardware enable or PTE write.
NTSTATUS GartCaptureAperture(BC250_DEVICE* Device, PAGING_APERTURE* Aperture);


// psp.c
struct _BC250_ESCAPE_PSP;
NTSTATUS PspDriverInit(_In_ PDRIVER_OBJECT DriverObject);
void PspDriverCleanup(void);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
HANDLE PspFirmwareDirectory(void);
#endif
NTSTATUS PspStart(_Inout_ BC250_DEVICE* Device);
void PspStop(_Inout_ BC250_DEVICE* Device);
// PASSIVE session excludes display clock firmware from PSP commands and teardown.
// TimeoutUs=0 is reserved for ordinary PSP lifecycle owners; display uses its deadline.
NTSTATUS PspSessionAcquire(BC250_DEVICE* Device,ULONG TimeoutUs);
void PspSessionRelease(BC250_DEVICE* Device);
void PspEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_PSP* Data);
struct _BC250_PSP_FIRMWARE;
// PASSIVE_LEVEL; prepare has no hardware writes. Caller owns/release on every path.
NTSTATUS PspPrepareFirmware(BC250_DEVICE* Device, struct _BC250_ESCAPE_PSP* Report,
                           struct _BC250_PSP_FIRMWARE** Firmware);
NTSTATUS PspInitializePrepared(BC250_DEVICE* Device, const struct _BC250_PSP_FIRMWARE* Firmware,
                              struct _BC250_ESCAPE_PSP* Report);
void PspReleaseFirmware(struct _BC250_PSP_FIRMWARE* Firmware);

BOOLEAN PspIsLoaded(_In_ const BC250_DEVICE* Device);

// gpumem.c: GPU-visible memory and doorbells for the sequences. All with GartLock held.
struct _BC250_ESCAPE_DOORBELL;
NTSTATUS GpuMemStart(_Inout_ BC250_DEVICE* Device);
void GpuMemStop(_Inout_ BC250_DEVICE* Device, BOOLEAN GpuQuiet);
void GpuMemRelease(_Inout_ BC250_DEVICE* Device, _In_ const VOID* Owner, BOOLEAN GpuQuiet);
// Retire current sequence GTT mappings after CP/SDMA drain, retaining backing.
int GpuMemRetireGttMappings(struct amdgpu_device* Adev);
// All consumers halted, GartLock held; rebuild private prefix only, no TLB flush.
int GpuMemRebuildRetainedGtt(struct amdgpu_device* adev);
int GpuMemCompleteGfxBootstrap(struct amdgpu_device* Adev);
NTSTATUS GfxBeginTranslationBootstrap(BC250_DEVICE* Device);
ULONGLONG GpuMemDoorbellBase(_In_ const BC250_DEVICE* Device);
void GpuMemBeginSequence(_Inout_ BC250_DEVICE* Device, _Out_writes_opt_(MaxDoorbells) struct _BC250_ESCAPE_DOORBELL* Doorbells,
                         ULONG MaxDoorbells);
ULONG GpuMemEndSequence(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* VramBytes, _Out_ ULONG* GttBytes);

// gfx.c
struct _BC250_ESCAPE_GFX;
NTSTATUS GfxStart(_Inout_ BC250_DEVICE* Device);
void GfxTraceRlcState(_In_ const BC250_DEVICE* Device, _In_ const char* Phase);
NTSTATUS GfxPreparePspReload(_Inout_ BC250_DEVICE* Device);
void GfxPrepareStop(_Inout_ BC250_DEVICE* Device);
void GfxStop(_Inout_ BC250_DEVICE* Device);
void GfxEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_GFX* Data);
// PASSIVE_LEVEL; caller supplies nonpaged report storage, retained through completion.
NTSTATUS GfxInitializeHardware(BC250_DEVICE* Device, struct _BC250_ESCAPE_GFX* Report);
BOOLEAN GfxIsActive(_In_ const BC250_DEVICE* Device);
// Unpublished, exclusively owned startup lifecycle; PASSIVE_LEVEL only.
BOOLEAN GfxStartupResources(BC250_DEVICE* Device, BOOLEAN Initialized);
struct _BC250_ESCAPE_FENCE;
void GfxFenceEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_FENCE* Data);
// ADR 0013: the SDMA copy/fill positive control, gated the same way the SDMA ring test is (EnableGfx and stage 7)
// plus EnableVramWrite. PASSIVE_LEVEL only (KeStallExecutionProcessor's poll, the CPU seed and read-back).
struct _BC250_ESCAPE_SDMACOPY;
void SdmaCopyEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_SDMACOPY* Data);
// ADR 0008 stage C: the 1 to 16 indirect buffers of one job on the gfx ring. The ring side of a submission lives here so that wddm.c
// stays free of shim types, exactly as it is today.
//   GfxSubmitIbs     PASSIVE_LEVEL only; fast path uses GfxAccessAcquire + GfxRingLock (off GartLock), fallback uses
//                    Device->GartLock + GfxRingLock. Vmid is BC250_VMID_AUTO (vmid_pool.h) from the
//                    WDDM path: gfx.c chooses the VMID, VMID 1 with EnableVmidPool 0, else one from the pool. An
//                    explicit 0..15 is the IB_AT escape's. It programs the VMID's page directory root and invalidates
//                    it (Vmid 0 has no root of its own and never programs one), then submits the IBs with an
//                    interrupting fence and rings the doorbell, and returns the VMID used in *VmidUsed. It does NOT
//                    wait. It never changes the root of a VMID whose last job has not retired: when no VMID can take
//                    RootPhysical now it answers STATUS_DEVICE_BUSY and writes nothing.
//   GfxFenceArrived  DISPATCH_LEVEL: one read of the fence slot in GTT memory, no lock, no register. It also clears
//                    the in-flight mark, so it is what lets the next submission through.
//   GfxSubmitReady   whether a submission would be taken: stage 8 done, nothing failed, nothing in flight and the
//                    EnableGpuSubmit gate open. Advisory - GfxSubmitIbs checks the same things under the lock.
//   GfxSubmitBusy    the same gates, but the one in-flight IB has not arrived. Advisory, same as Ready.
//   GfxSubmitClose   closes ring admission at DISPATCH_LEVEL until a validated engine recovery commits.
//                    Does not fault StartHealth. Used when preparing an OS-requested reset.
//   GfxSubmitFail    closes admission and faults StartHealth for the rest of this device start.
//                    A later successful engine recovery never clears that health fault.
// KMD193 (bsod-245 item 4): who the submission belongs to, as values. gfx.c does not know what a WDDM context
// is and must not learn; it copies these three words into the journal's BC250_PJ_GFX_SUBMIT record and into its
// own job-frame log line, and dereferences nothing. NULL from a caller with no context (the IB_AT escape).
typedef struct _BC250_GFX_SUBMIT_IDENTITY {
    ULONGLONG Context;          // the submitting KMD context object, as a value
    ULONGLONG ContextSerial;    // adapter-unique monotonic context serial (ABA-free across pool reuse; 0 = anonymous)
    ULONG ProcessId;            // the process that created that context
    ULONG ContextFlags;         // BC250_PJ_CTX_* (bc250kmd_escape.h)
    ULONG Fence;                // the OS SubmissionFenceId this IB carries
    ULONG Node;                 // the scheduler node it was submitted on
} BC250_GFX_SUBMIT_IDENTITY;
#define BC250_GFX_SUBMIT_MAX_IBS 16u
typedef struct _BC250_GFX_IB_DESC {
    ULONGLONG GpuAddress;
    ULONG SizeBytes;
} BC250_GFX_IB_DESC;
NTSTATUS GfxSubmitIbs(_Inout_ BC250_DEVICE* Device, ULONG Vmid, ULONGLONG RootPhysical,
                      _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                      _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, _Out_ ULONG* Seq,
                      _Out_opt_ ULONG* VmidUsed);
BOOLEAN GfxFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq);
BOOLEAN GfxSubmitReady(_In_ const BC250_DEVICE* Device);
BOOLEAN GfxSubmitBusy(_In_ const BC250_DEVICE* Device);
void GfxSubmitClose(_Inout_ BC250_DEVICE* Device);
void GfxSubmitFail(_Inout_ BC250_DEVICE* Device);
//   GfxSoftRecover   M15.12 stage 1 (docs/archive/design/hang-recovery.md). PASSIVE_LEVEL, from DxgkDdiResetEngine
//                    only, under the HangRecoveryMode switch: kill the waves on Vmid (amdgpu's
//                    gfx_v10_0_ring_soft_recovery) until the newest sequence on the ring retires, for at most 10 ms.
//                    Vmid is the hung job's own VMID, which the caller reads out of the completion-queue entry
//                    (since the VMID pool of 0.7.214 there is no single application VMID to assume).
//                    Returns a BC250_HANG_VERDICT_* (hang_recovery.h): ALREADY_RETIRED or DRAINED = the ring is idle
//                    but gates remain closed until the WDDM reset commit; NOT_DRAINED = nothing changed,
//                    the caller keeps today's refusal. *Seq is the sequence waited for, *Kills the SQ_CMD writes
//                    issued, *Micros the time spent.
ULONG GfxSoftRecover(_Inout_ BC250_DEVICE* Device, ULONG Vmid, _Out_ ULONG* Seq, _Out_ ULONG* Kills,
                     _Out_ ULONG* Micros);
//   GfxFenceObserved BD-114: the raw submission fence slot for the submit watchdog's progress token
//                    (submit_watchdog.h). DISPATCH_LEVEL, read-only, no side effect at all - unlike
//                    GfxFenceArrived it retires nothing and wakes nobody. FALSE: there was nothing to read.
//   GfxReopenAfterAbort
//                    BD-114: final reset commit, at DISPATCH_LEVEL under WDDM Lock.
//                    Proves the ring idle and clears SubmitInFlight/SubmitFailed; no wake.
//                    FALSE if work remains in flight. The caller opens its WDDM gate
//                    in the same critical section, then signals after releasing the lock.
BOOLEAN GfxFenceObserved(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Value);
BOOLEAN GfxReopenAfterAbort(_Inout_ BC250_DEVICE* Device);
// WDDM node 2, the compute ring (docs/design/compute-node.md). Each function is its node 0 counterpart above, on
// compute ring 1 and fence slot 11, with the same IRQL and lock rules:
//   GfxSubmitComputeIbs         GfxSubmitIbs with the VMID always chosen by the pool and the flush always on the ring.
//   GfxComputeFenceArrived      GfxFenceArrived. The DPM busy share ends only when both rings are idle.
//   GfxComputeClose             GfxSubmitClose, without a StartHealth fault: node 2 does not witness the start.
//   GfxComputeSoftRecover       GfxSoftRecover on the compute ring's newest sequence.
//   GfxComputeReopenAfterAbort  GfxReopenAfterAbort for node 2.
//   GfxComputeNodeGate          EnableComputeQueue and its gates, latched at GfxStart: whether node 2 exists.
//   GfxComputeNodeOffBySetting  EnableComputeQueue 0 is the only closed gate of node 2 (GfxStart).
NTSTATUS GfxSubmitComputeIbs(_Inout_ BC250_DEVICE* Device, ULONGLONG RootPhysical,
                             _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                             _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, _Out_ ULONG* Seq,
                             _Out_opt_ ULONG* VmidUsed);
BOOLEAN GfxComputeFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq);
void GfxComputeClose(_Inout_ BC250_DEVICE* Device);
ULONG GfxComputeSoftRecover(_Inout_ BC250_DEVICE* Device, ULONG Vmid, _Out_ ULONG* Seq, _Out_ ULONG* Kills,
                            _Out_ ULONG* Micros);// Stage 2 of the hang recovery (docs/design/queue-reset.md): after a stage-1 kill loop that did not drain, reset
// the queue of node 0 (Compute FALSE) or node 2 (Compute TRUE) through the KIQ, prove it, and advance the ring's
// fence slot to its newest sequence. PASSIVE_LEVEL, from DxgkDdiResetEngine with both gates closed. Returns
// BC250_HANG_VERDICT_QUEUE_RESET, or BC250_HANG_VERDICT_QUEUE_RESET_FAILED with *Step set. Opens no gate.
ULONG GfxQueueReset(_Inout_ BC250_DEVICE* Device, ULONG Vmid, BOOLEAN Compute, _Out_ ULONG* Step,
                    _Out_ ULONG* Micros);
// The node-1 half (queue-reset.md section 13): reset the SDMA0 queue that carries the paging ring, with amdgpu's
// sdma_v5_0 stop, soft reset and restore (bc250_sdma_reset_retained_instance), prove it with one ring test, and
// advance the paging fence slot to PagingSubmitSeq. PASSIVE_LEVEL, from DxgkDdiResetFromTimeout with node 1 closed.
// Same return values as GfxQueueReset; *Step is a BC250_SDMA_QRESET_STEP_* value (queue_reset.h). Opens no gate.
ULONG GfxPagingQueueReset(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Step, _Out_ ULONG* Micros);
BOOLEAN GfxComputeReopenAfterAbort(_Inout_ BC250_DEVICE* Device);
BOOLEAN GfxComputeNodeGate(_In_ const BC250_DEVICE* Device);
BOOLEAN GfxComputeNodeOffBySetting(_In_ const BC250_DEVICE* Device);
// TDR recovery S1, for DxgkDdiResetFromTimeout and DxgkDdiRestartFromTimeout:
//   GfxRingsRetired            the software witnesses (adapter_reset.h): the newest sequence of each ring retired.
//                              Fence memory reads only.
//   GfxPagingSubmitClose       GfxPagingSubmitFail without a StartHealth fault: the temporary close of the reset.
//   GfxPagingReopenAfterReset  GfxReopenAfterAbort for node 1. Writes no register. FALSE: work is still in flight.
struct bc250_adapter_rings;
void GfxRingsRetired(_Inout_ BC250_DEVICE* Device, _Out_ struct bc250_adapter_rings* Rings, _Out_ BOOLEAN* SdmaRingInUse);
void GfxPagingSubmitClose(_Inout_ BC250_DEVICE* Device);
BOOLEAN GfxPagingReopenAfterReset(_Inout_ BC250_DEVICE* Device);
// D5: how many per-submit guard-log lines HotSubmitLog left out, so that the wddm summary can say it and a quiet
// log is never read as a quiet ring. 0 with the gate open, and 0 before anything submitted.
ULONG GfxHotSubmitLinesSkipped(_In_ const BC250_DEVICE* Device);
// BD-097: the paging submit line's tally - submits, the ones that wrote no line, and the summary lines that
// stand for them (log_rate.h). One moment of the three, under the rate limit's own lock.
void GfxPagingLogCounts(_In_ const BC250_DEVICE* Device, _Out_ ULONG* Submits, _Out_ ULONG* Skipped,
                        _Out_ ULONG* Summaries);
// KMD214, the VMID pool. GfxVmidReport logs who ran at Vmid now and
// before it, with Who as the line's prefix: for a fault latch (ih.c) or a timeout (wddm.c). GfxVmidCounters is
// the pool's state for the wddm summary. Both <= DISPATCH_LEVEL.
typedef struct _BC250_GFX_VMID_COUNTERS {
    BOOLEAN Gate;               // EnableVmidPool
    ULONG Claims, Reuses, Busy, RuleRefusals, Flushes, FlushVmids;
    BOOLEAN RingFlushGate;      // EnableRingVmFlush, absent = on, 0 = off (the ring VM flush, bc250_gfx.h)
    ULONG RingFlushes;          // jobs whose root write and invalidation were packets, not MMIO
    ULONG RingFlushSame;        // of those, the jobs whose VMID already held the root
    BOOLEAN RingFlushElideGate; // EnableVmFlushElide, absent = on, 0 = off (per-ring VM flush elision)
    ULONG RingFlushesElided;    // ring submits whose VM flush was elided (same VMID, root, VidMmPteGen, no paging)
} BC250_GFX_VMID_COUNTERS;
void GfxVmidReport(_In_ const BC250_DEVICE* Device, _In_z_ const char* Who, ULONG Vmid);
void GfxVmidCounters(_In_ const BC250_DEVICE* Device, _Out_ BC250_GFX_VMID_COUNTERS* Counters);

// ADR 0008 stage D: node 1, DXGK_ENGINE_TYPE_COPY on SDMA0, the paging node. A
// second, parallel channel to the four above, not a generalization of them: SubmitCommand (the paging buffer's
// DDI) is _IRQL_requires_(DISPATCH_LEVEL), exactly, so this path may never take Device->GartLock and never
// touches the shim's register-sequence machinery. It writes straight into the live SDMA0 ring (adev captured
// once, under GartLock, the same way ih.c's DpcAdev is) under its own spinlock (BC250_GFX::Sdma0RingLock),
// which every other writer of that ring (the ring test, GfxFenceEscape's SDMA arm, SdmaCopyEscape) also takes,
// narrowly, around their own ring push. VidMmTranslate returns a system physical address; paging_mc.c turns
// that into the MC address the packet wants (the number M95 ran) before anything is emitted. No VMID is
// pointed at anything for this path (design note section 2).
// GfxPagingBuildPhysical emits page-wise AMD packets into a caller-owned private payload.
// It returns both command DWORD count and cumulative data-byte progress. A partial
// prefix may accompany STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER.
// Reasons a TRANSFER_VIRTUAL/FILL_VIRTUAL is not built, for the caller's own counters:
typedef enum _BC250_WDDM_PAGING_UNSUPPORTED
{
    BC250PagingSupported = 0,           // built; not a reason
    BC250PagingNotReady,                // the gate is open but RUN has not yet reached stage 8: no live ring
    BC250PagingNoRoot,                  // hSystemContext named no context with a recorded root
    BC250PagingNoTranslation,           // VidMmTranslate refused (not ready, or the address does not resolve)
    BC250PagingSystemMemory,            // resolved to system memory: no MC mapping for a dxgkrnl-owned page (note section 2)
    BC250PagingNotContiguous,           // historical counter retained; page-wise builder now splits these ranges
} BC250_WDDM_PAGING_UNSUPPORTED;
// Mdl != NULL selects OS PFNs; otherwise Address is already an MC address.
// Length bounds bytes from this endpoint's start; FirstPage applies only to MDLs.
typedef struct _BC250_PAGING_ENDPOINT {
    PMDL Mdl;
    ULONGLONG Address,Length;
    ULONG FirstPage;
    BOOLEAN Aperture; // Address is permanent aperture MC; resolve through planned physical pages.
} BC250_PAGING_ENDPOINT;
typedef struct _BC250_PAGING_COPY_SLICE {
    ULONGLONG SourcePhysical,DestinationPhysical;
    ULONG Bytes;
    BOOLEAN SourceSystem,DestinationSystem;
} BC250_PAGING_COPY_SLICE;
NTSTATUS GfxPagingBuildCopyPageEx(BC250_DEVICE* Device, const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination, ULONGLONG Progress, ULONG Bytes, BOOLEAN ForceSnapshot,
    PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, BC250_PAGING_COPY_SLICE* Slice);
NTSTATUS GfxPagingBuildVirtualCopyPage(BC250_DEVICE* Device, ULONGLONG Root,
    ULONGLONG SourceVa, ULONGLONG DestinationVa, ULONG Bytes, BOOLEAN ForceSnapshot,
    PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, BC250_PAGING_COPY_SLICE* Slice);
BOOLEAN VidMmResolveAperture(_In_ const BC250_DEVICE* Device, ULONGLONG Mc, ULONG Bytes, ULONGLONG* Physical);
BOOLEAN VidMmApertureRangeValid(_In_ const BC250_DEVICE* Device, ULONGLONG Mc, ULONGLONG Bytes);
#ifndef BC250_WDDM_SEGMENT_APERTURE
#define BC250_WDDM_SEGMENT_APERTURE 2u
#endif
NTSTATUS VidMmCommitPagingAperture(_Inout_ BC250_DEVICE* Device, const DXGKARG_BUILDPAGINGBUFFER* Build, ULONG Start, ULONG Next);
NTSTATUS VidMmCommitPagingTransfer(_Inout_ BC250_DEVICE* Device, const BC250_PAGING_COPY_SLICE* Slice);
NTSTATUS VidMmCommitPagingGraph(_Inout_ BC250_DEVICE* Device, const PAGING_GRAPH_BATCH* Graph);
NTSTATUS GfxPagingBuildPageGraph(BC250_DEVICE* Device,const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination,ULONGLONG Bytes,PVOID Buffer,
    ULONG Offset,ULONG Free,ULONG FreshBytes,unsigned Resume,ULONG* Written,unsigned* NextResume);
// STATUS_NOT_SUPPORTED classifies local/mixed endpoints before packet emission;
// those need the table-shadow-aware virtual path. Other failures are not fallback.
NTSTATUS GfxPagingBuildVirtualPageGraph(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,PVOID Buffer,
    ULONG Offset,ULONG Free,ULONG FreshBytes,unsigned Resume,ULONG* Written,unsigned* NextResume);
SIZE_T GfxPagingCaptureStorageSize(ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes);
// Does not allocate/free. Storage remains caller-owned even after failure;
// caller must not reuse it until the capture is detached and its builders drain.
NTSTATUS GfxPagingCaptureVirtualGraphInPlace(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,ULONG FreshBytes,PVOID Storage,SIZE_T StorageBytes,
    PAGING_GRAPH_CAPTURE** Capture);
NTSTATUS GfxPagingCaptureVirtualGraph(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,ULONG FreshBytes,PAGING_GRAPH_CAPTURE** Capture);
BOOLEAN GfxPagingCapturedLinearSlice(const PAGING_GRAPH_CAPTURE* Capture,ULONGLONG Progress,
    BC250_PAGING_COPY_SLICE* Slice,ULONGLONG* NextProgress);
NTSTATUS GfxPagingEmitCapturedLinear(BC250_DEVICE* Device,const PAGING_GRAPH_CAPTURE* Capture,
    PVOID Buffer,ULONG Offset,ULONG Free,ULONG* Written,BC250_PAGING_COPY_SLICE* Slice,ULONGLONG* NextProgress);
// Plan one band from immutable captured identities. Returns the batch selector's
// Done/More/NeedCycle/Invalid, without advancing the caller-owned cursor.
int GfxPagingPlanCapturedGraph(PAGING_GRAPH_CAPTURE* Capture,unsigned Band,unsigned Action,
    unsigned MaxMoves,PAGING_GRAPH_BATCH* Batch,unsigned* NextBand,unsigned* NextAction);
NTSTATUS GfxPagingEmitCapturedGraph(BC250_DEVICE* Device,PAGING_GRAPH_CAPTURE* Capture,
    unsigned Band,unsigned Action,PVOID Buffer,ULONG Offset,ULONG Free,ULONG FreshBytes,ULONG* Written,
    PAGING_GRAPH_BATCH* Batch,unsigned* NextBand,unsigned* NextAction);
NTSTATUS GfxPagingCheckDisjoint(BC250_DEVICE* Device,const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination,ULONGLONG Bytes,BOOLEAN* Disjoint);
BOOLEAN GfxPagingEndpointValid(const BC250_DEVICE* Device,
    const BC250_PAGING_ENDPOINT* Endpoint, ULONGLONG Bytes);
BOOLEAN WddmPreparePhysicalTransfer(const BC250_DEVICE* Device,
    const DXGKARG_BUILDPAGINGBUFFER* Build, BC250_PAGING_ENDPOINT* Source,
    BC250_PAGING_ENDPOINT* Destination, ULONGLONG* Progress);
typedef struct _BC250_PAGING_APERTURE_OP {
    PMDL Mdl;
    ULONGLONG FirstPage,PageCount,DummyPhysical;
    ULONG MdlOffset;
    BOOLEAN Unmap,CacheCoherent;
} BC250_PAGING_APERTURE_OP;
NTSTATUS GfxPagingBuildAperture(BC250_DEVICE* Device, const BC250_PAGING_APERTURE_OP* Operation,
    ULONG StartPage, PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, ULONG* NextPage);
struct PAGING_NATIVE_RESULT;
NTSTATUS GfxPagingBuildNative(BC250_DEVICE* Device, BOOLEAN Fill, ULONGLONG Source,
    ULONGLONG Destination, ULONGLONG Total, ULONG Pattern, PVOID Buffer,
    ULONGLONG DmaBase, ULONG Offset, ULONG Free, ULONG Token, struct PAGING_NATIVE_RESULT* Built);
NTSTATUS GfxPagingBuildFillPage(BC250_DEVICE* Device, ULONGLONG Root, ULONGLONG Va,
    ULONG Bytes, ULONG Pattern, PVOID Buffer, ULONG Offset, ULONG Free,
    ULONG* Written, ULONGLONG* Physical, BOOLEAN* System);
NTSTATUS GfxPagingBuildPhysical(_Inout_ BC250_DEVICE* Device,
    _In_opt_ const BC250_PAGING_ENDPOINT* Source, _In_ const BC250_PAGING_ENDPOINT* Destination,
    BOOLEAN Fill, ULONGLONG Bytes, ULONG Pattern, _Inout_ PVOID DmaBuffer,
    ULONG DmaBufferOffset, ULONG DmaBufferFree, ULONGLONG StartByte,
    _Out_ ULONG* DwordsWritten, _Out_ ULONGLONG* NextByte);
BOOLEAN GfxPagingMdlAddress(_In_ PMDL Mdl, ULONG FirstPage, ULONGLONG ByteOffset, ULONG Bytes, _Out_ ULONGLONG* Address);
NTSTATUS GfxPagingBuildCopyRange(_Inout_ BC250_DEVICE* Device, ULONGLONG Root,
    _In_ const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* Range, _Inout_ PVOID DmaBuffer,
    ULONG DmaBufferOffset, ULONG DmaBufferFree, _Out_ ULONG* DwordsWritten,
    _Out_ ULONGLONG* SourcePhysical, _Out_ ULONGLONG* DestinationPhysical,
    _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported);
NTSTATUS GfxPagingBuildUpdate(_Inout_ BC250_DEVICE* Device,
                             _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                             _Inout_ PVOID DmaBuffer, ULONG DmaBufferOffset, ULONG DmaBufferFree,
                             ULONG StartEntry, _Out_ ULONG* DwordsWritten, _Out_ ULONG* NextEntry,
                             _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported);
// Root: the root page table FLUSH_TLB names, resolved by VidMmRootPhysical, 0 when it does not resolve.
NTSTATUS GfxPagingBuildFlush(_Inout_ BC250_DEVICE* Device, ULONGLONG Root,
                            _Inout_ PVOID DmaBuffer, ULONG DmaBufferOffset, ULONG DmaBufferFree,
                            _Out_ ULONG* DwordsWritten,
                            _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported);
// GfxSubmitPaging copies an exact validated range from OS-owned private records
// into the ring at DISPATCH_LEVEL. It never retains those CPU pointers.
NTSTATUS GfxSubmitPaging(_Inout_ BC250_DEVICE* Device, const void* PrivateData, ULONG PrivateBytes,
                          ULONGLONG Start, ULONG ByteCount, BOOLEAN VirtualAddress, _Out_ ULONG* Seq);
//   GfxPagingFenceArrived, GfxPagingSubmitReady, GfxPagingSubmitFail: node 1's own answers to GfxFenceArrived/
//   GfxSubmitReady/GfxSubmitFail above, same contracts, independent state (node 0 failing does not fail node 1
//   and vice versa - the two nodes fail on their own hardware).
BOOLEAN GfxPagingFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-235, lab flavour only: the paging fence and marker slots, for the paging timeout snapshot. FALSE without a device.
BOOLEAN GfxPagingSlots(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Fence, _Out_ ULONG* Marker);
// BD-235, lab flavour only: two log lines with SDMA0's ring pointers now (registers, poll and rptr write-back slots,
// the software wptr), the last retired paging sequence and Pending. IRQL <= DISPATCH_LEVEL.
void GfxLabSdmaReceipt(_Inout_ BC250_DEVICE* Device, _In_z_ const char* When, ULONG Pending);
#endif
BOOLEAN GfxPagingSubmitReady(_In_ const BC250_DEVICE* Device);
void GfxPagingSubmitFail(_Inout_ BC250_DEVICE* Device);
// gpumem.c: one doorbell write reached directly from Device, with no amdgpu_device/backend involved - what
// GfxSubmitPaging needs at DISPATCH_LEVEL, where bc250_shim_wdoorbell64's adev->backend dependency (gpumem.c,
// MemOf()) cannot be used. Same store bc250_shim_wdoorbell64 makes,
// same bounds; DoorbellCount is not touched, this path is not one of the sequences' own doorbell budgets.
void GpuMemDoorbellWrite(_In_ const BC250_DEVICE* Device, ULONG Index, ULONGLONG Value);

// pnp.c
DXGKDDI_ADD_DEVICE Bc250AddDevice;
DXGKDDI_START_DEVICE Bc250StartDevice;
DXGKDDI_STOP_DEVICE Bc250StopDevice;
DXGKDDI_REMOVE_DEVICE Bc250RemoveDevice;
DXGKDDI_RESET_DEVICE Bc250ResetDevice;
DXGKDDI_DISPATCH_IO_REQUEST Bc250DispatchIoRequest;
DXGKDDI_INTERRUPT_ROUTINE Bc250InterruptRoutine;
DXGKDDI_DPC_ROUTINE Bc250DpcRoutine;
DXGKDDI_QUERY_CHILD_RELATIONS Bc250QueryChildRelations;
DXGKDDI_QUERY_CHILD_STATUS Bc250QueryChildStatus;
DXGKDDI_QUERY_DEVICE_DESCRIPTOR Bc250QueryDeviceDescriptor;
DXGKDDI_GET_CHILD_CONTAINER_ID Bc250GetChildContainerId;
DXGKDDI_SET_POWER_STATE Bc250SetPowerState;
DXGKDDI_UNLOAD Bc250Unload;
DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP Bc250StopDeviceAndReleasePostDisplayOwnership;

// query_interface.c (BD-410): DxgkDdiQueryInterface of the full table, and its log. opm.c: the OPM interface.
DXGKDDI_QUERY_INTERFACE Bc250QueryInterface;
void QueryInterfaceInitialize(BC250_DEVICE* Device);                     // AddDevice
void OpmInitialize(BC250_DEVICE* Device);                                // AddDevice
// STATUS_SUCCESS with the DXGK_OPM_INTERFACE filled for GUID_DEVINTERFACE_OPM version 1, else STATUS_NOT_SUPPORTED
// and nothing written. PASSIVE_LEVEL.
NTSTATUS OpmQueryInterface(BC250_DEVICE* Device, PQUERY_INTERFACE QueryInterface);

// paging_journal.c: the ring of VidMm's paging operations (paging_journal.h, record kinds in bc250kmd_escape.h)
struct _BC250_PAGING_JOURNAL_RECORD;
void PagingJournalInit(void);
void PagingJournalUpdate(_In_opt_ const void* Adapter, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                         ULONG SliceStart, ULONG SliceCount, ULONGLONG Dma, BOOLEAN Cpu);
void PagingJournalNote(_In_opt_ const void* Adapter, ULONG Kind, ULONGLONG Va, _In_opt_ HANDLE Allocation,
                       ULONGLONG Bytes, ULONGLONG Dma, ULONG Flags, ULONG Failure);
// KMD193 (bsod-245 items 3 and 4): the destroy's own caller and the allocation's creator, and one record per
// GFX IB that reached the ring. Same record layout; paging_identity.h packs the fields each kind left unused.
void PagingJournalDestroy(_In_opt_ const void* Adapter, ULONGLONG Va, _In_opt_ HANDLE Allocation, ULONGLONG Bytes,
                          ULONG Flags, ULONG Creator, ULONG BlobVersion, ULONGLONG GemFlags);
void PagingJournalGfxSubmit(_In_opt_ const void* Adapter, ULONG Seq, ULONG Fence, ULONGLONG Ib1, ULONGLONG Root,
                            ULONGLONG Context, ULONG Node, ULONG Process, ULONG ContextFlags, ULONG Vmid);
void PagingJournalStampFence(_In_opt_ const void* Adapter, ULONGLONG DmaStart, ULONG DmaBytes, ULONG Fence);
void PagingJournalStampSeq(_In_opt_ const void* Adapter, ULONG Fence, ULONG Seq);
void PagingJournalDetachAdapter(_In_opt_ const void* Adapter);
ULONG PagingJournalRead(ULONGLONG From, _Out_writes_to_(Max, return) struct _BC250_PAGING_JOURNAL_RECORD* Page, ULONG Max,
                        _Out_ ULONGLONG* Next, _Out_ ULONGLONG* Total, _Out_ ULONGLONG* Lost);

// display.c
DXGKDDI_QUERYADAPTERINFO Bc250QueryAdapterInfo;
DXGKDDI_SETPOINTERPOSITION Bc250SetPointerPosition;
DXGKDDI_SETPOINTERSHAPE Bc250SetPointerShape;
DXGKDDI_ESCAPE Bc250Escape;
DXGKDDI_ISSUPPORTEDVIDPN Bc250IsSupportedVidPn;
DXGKDDI_RECOMMENDFUNCTIONALVIDPN Bc250RecommendFunctionalVidPn;
DXGKDDI_ENUMVIDPNCOFUNCMODALITY Bc250EnumVidPnCofuncModality;
DXGKDDI_SETVIDPNSOURCEVISIBILITY Bc250SetVidPnSourceVisibility;
DXGKDDI_COMMITVIDPN Bc250CommitVidPn;
DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH Bc250UpdateActiveVidPnPresentPath;
DXGKDDI_RECOMMENDMONITORMODES Bc250RecommendMonitorModes;
DXGKDDI_QUERYVIDPNHWCAPABILITY Bc250QueryVidPnHWCapability;
DXGKDDI_PRESENTDISPLAYONLY Bc250PresentDisplayOnly;
DXGKDDI_SYSTEM_DISPLAY_ENABLE Bc250SystemDisplayEnable;
DXGKDDI_SYSTEM_DISPLAY_WRITE Bc250SystemDisplayWrite;

// The commit of the display path. Each DDI entry that commits a VidPN is an adapter of it (display_path.h).
NTSTATUS DisplayPathCommit(_Inout_ BC250_DEVICE* Device, D3DKMDT_HVIDPN VidPnHandle,
    _In_reads_(Count) const BC250_PATH_INPUT* Paths, ULONG Count, _Out_writes_(Count) BC250_PATH_RESULT* Results);
// WDDM 2.2 connection change queue and SetTimingsFromVidPn adapter (connection_change.c, set_timings.c).
struct _WDDM_TIMING_OUTCOME;
void ConnectionChangeInitialize(_Inout_ BC250_DEVICE* Device);
void ConnectionChangeStartReset(_Inout_ BC250_DEVICE* Device);
BOOLEAN ConnectionChangeModelActive(_In_ const BC250_DEVICE* Device);
NTSTATUS ConnectionChangeReportMonitor(_Inout_ BC250_DEVICE* Device, ULONG TargetId, BOOLEAN Connected,
                                       ULONG LinkTargetType);
ULONG ConnectionChangeMonitorCount(_In_ BC250_DEVICE* Device);
int ConnectionChangeApplyTargetState(_Inout_ BC250_DEVICE* Device, ULONG TargetId, ULONG Request,
                                     _In_ const struct _WDDM_TIMING_OUTCOME* Outcome,
                                     _Out_ WDDM_CONNECTION_CHANGE* State);
BOOLEAN ConnectionChangePathActiveForTarget(_In_ BC250_DEVICE* Device, ULONG TargetId);
void ConnectionChangePathSetActiveForTarget(_Inout_ BC250_DEVICE* Device, ULONG TargetId, BOOLEAN Active);
void ConnectionChangePathForgetForTarget(_Inout_ BC250_DEVICE* Device, ULONG TargetId);
BOOLEAN ConnectionChangePathActive(_In_ BC250_DEVICE* Device);
void ConnectionChangePathSetActive(_Inout_ BC250_DEVICE* Device, BOOLEAN Active);
void ConnectionChangePathForget(_Inout_ BC250_DEVICE* Device);
void DisplayLifecycleStartReset(_Inout_ BC250_DEVICE* Device);
NTSTATUS Bc250DisplayDetectControl(_In_ const HANDLE hAdapter,
                                   _In_ CONST DXGKARG_DISPLAYDETECTCONTROL* Control);
NTSTATUS Bc250QueryConnectionChange(_In_ const HANDLE hAdapter,
                                    _Inout_ DXGKARG_QUERYCONNECTIONCHANGE* Query);
NTSTATUS Bc250SetTimingsFromVidPn(_In_ const HANDLE hAdapter,
                                   _Inout_ DXGKARG_SETTIMINGSFROMVIDPN* SetTimings);
NTSTATUS DisplayPrepareInheritedTiming(_Inout_ BC250_DEVICE* Device);
NTSTATUS DisplayValidateInheritedSignal(BC250_DEVICE* Device);
NTSTATUS DisplayMapFramebuffer(_Inout_ BC250_DEVICE* Device);
void DisplayLogFramebufferSample(_In_ BC250_DEVICE* Device);
void DisplayDrawBootLogo(_In_ BC250_DEVICE* Device);    // the boot-screen mascot (boot_logo.h), start only
void DisplayUnmapFramebuffer(_Inout_ BC250_DEVICE* Device);
// BD-139: OTG0's pixel rate in Hz and refresh in mHz over 8 to 18 frames (display_tmds.h DisplayMeasureFast), 23 to
// BC250_REFRESH_MEASURE_MAX_HZ. PixelKhz is the mode's clock; it sets the frame count. PASSIVE_LEVEL, up to 0.5 s.
NTSTATUS DisplayMeasureRefresh(_In_ const BC250_DEVICE* Device, ULONG HTotal, ULONG VTotal, ULONG PixelKhz,
                               _Out_ ULONG* PixelHz, _Out_ ULONG* RefreshMilliHz);

// wddm.c (M7 stage A, ADR 0008). Everything here is inert while the EnableFullWddm gate is closed.
BOOLEAN WddmFullTableSelected(void);            // pure getter, never consumes a gate
BOOLEAN WddmGateOpen(void);                     // EnableFullWddm, read once in DriverEntry
void WddmGateConsume(void);                     // BD-185: one-shot closure, after state activation
void WddmBuildTable(_Out_ DRIVER_INITIALIZATION_DATA* Data);
void WddmLevelStart(_Inout_ BC250_DEVICE* Device);  // StartDevice: the WDDMVersion of this start (WddmVersionCap)
NTSTATUS WddmStart(_Inout_ BC250_DEVICE* Device);   // required resources fail before paging DDIs begin
void WddmSourceVisibility(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible);   // display.c's SetVidPnSourceVisibility
void WddmSourceSetMode(_Inout_ BC250_DEVICE* Device, ULONG SourceId, ULONG Width, ULONG Height);
void WddmStop(_Inout_ BC250_DEVICE* Device);
// BD-296 part (b): display.c's BC250_ESCAPE_SET_DESKTOP_COMPOSITOR. Compositor: the caller's token user is a Window
// Manager account (display.c checks it). Software state of the device only, any escape flags, PASSIVE_LEVEL.
struct _BC250_ESCAPE_DESKTOP_COMPOSITOR;
void WddmDesktopCompositorEscape(_Inout_ BC250_DEVICE* Device, _Inout_ struct _BC250_ESCAPE_DESKTOP_COMPOSITOR* Data,
                                 BOOLEAN Compositor);
// BD-167 (G3): CP fault -> close the node of the faulting ring (Compute: a MEC queue, node 2 when it exists).
void WddmReportEngineFault(_In_ const BC250_DEVICE* Device, _In_z_ const char* Why, BOOLEAN Compute);
// The writers' primary transaction (the flip DDI's PrimarySequence) at PASSIVE_LEVEL: modeset.c, connector_link.c,
// hdmi_link.c and wddm.c's destroy restore. Begin publishes WriterActive under L, then proves retirement onto
// reserved storage at PASSIVE_LEVEL before it sets WriterReady. Long work may use only driver-owned storage.
// Hardware flip requests remain unacknowledged while
// that writer runs. End selects the retained Desired under L and programs it before releasing ownership. A failed
// section never runs its operation: the caller receives failure and recovery is queued for a later legal section.
// Invalidate keeps the reserved surface unless a new deposit must be programmed. No application address escapes L.
#include "flip_state.h"
#include "source_scanout.h"
// After a successful BeginClaim, a caller must execute either EndClaim with the same claim or
// WddmWriterSectionFailure handoff, never both and never neither.
BOOLEAN WddmPrimaryExclusiveBeginClaim(_Inout_ BC250_DEVICE* Device, ULONG SourceId, ULONG Kind,
                                       _Out_ BC250_WRITER_CLAIM* Claim, _Out_opt_ BOOLEAN* Untouched);
NTSTATUS WddmWriterResumeClaim(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WRITER_CLAIM* Claim);
NTSTATUS WddmPrimaryExclusiveEndClaim(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WRITER_CLAIM* Claim,
                                      BOOLEAN Invalidate);
BOOLEAN WddmPrimaryExclusiveBeginSources(_Inout_ BC250_DEVICE* Device, ULONG SourceMask, ULONG Kind,
                                         _Out_ BC250_WDDM_MULTI_CLAIM* Claim);
NTSTATUS WddmPrimaryExclusiveEndSources(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM_MULTI_CLAIM* Claim,
                                        BOOLEAN Invalidate);
BOOLEAN WddmWriterGatePause(_Inout_ BC250_DEVICE* Device, ULONG BarrierBits, ULONG ExemptKindMask,
                            BOOLEAN AdvanceEpoch, _Out_opt_ BOOLEAN* CallbackRan);
BOOLEAN WddmWriterGatePauseEx(_Inout_ BC250_DEVICE* Device, ULONG BarrierBits, ULONG ExemptKindMask,
                              BOOLEAN AdvanceEpoch, _Out_opt_ BOOLEAN* CallbackRan,
                              _Out_opt_ BOOLEAN* AlreadyClosed);
BOOLEAN WddmWriterGateResume(_Inout_ BC250_DEVICE* Device, ULONG BarrierBits, _Out_opt_ BOOLEAN* CallbackRan);
// WddmWriterResumeClaim authorizes only reserved-buffer writes for the active epoch claim. Bugcheck/stop callbacks
// use a distinct, explicitly OS-serialized entry; IRQL or a failed section never selects that entry implicitly.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
// Probe calls remain inside one OS-synchronized escape. A failure requests
// display recovery before End, so failed cleanup cannot restore an app buffer.
NTSTATUS WddmLatchProbeCheck(BC250_DEVICE* Device, _In_ const BC250_WRITER_CLAIM* Claim, BOOLEAN Fail);
#endif
// Adapter-wide flip flush for Stop/D3/TDR, plus per-source and per-OTG hot-unplug flush helpers.
void WddmFlipFlushed(_Inout_ BC250_DEVICE* Device);
NTSTATUS WddmFlipFlushedChecked(_Inout_ BC250_DEVICE* Device, ULONG SourceMask, _Out_opt_ BOOLEAN* CallbackRan);
NTSTATUS WddmFlipFlushedSourceChecked(_Inout_ BC250_DEVICE* Device, ULONG SourceId, _Out_opt_ BOOLEAN* CallbackRan);
NTSTATUS WddmDetachOtgMaskChecked(_Inout_ BC250_DEVICE* Device, ULONG OtgMask,
                                  _Out_opt_ BOOLEAN* CallbackRan, _Out_opt_ ULONG* RetiredSourceMask);
NTSTATUS WddmDetachOtgChecked(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex,
                              _Out_opt_ BOOLEAN* CallbackRan, _Out_opt_ BOOLEAN* SourceRetired);
// Clear CommitBlankPending inside L before PASSIVE_LEVEL source-visibility writes to OTG_BLANK_CONTROL.
void WddmCommitBlankClear(_Inout_ BC250_DEVICE* Device);
// Shared transient sync-uncertainty recovery and one-shot ready-picture gate hold logger (PASSIVE_LEVEL).
BOOLEAN WddmRecoverTransientSync(_Inout_ BC250_DEVICE* Device);
void WddmLogReadyPictureBlockedOnce(_Inout_ BC250_DEVICE* Device, _In_z_ const char* Where);
// TDR writer admission barrier and multi-source display state preservation (PASSIVE_LEVEL).
BOOLEAN WddmTdrWriterBarrierEnter(_Inout_ BC250_DEVICE* Device, _Out_opt_ BOOLEAN* AlreadyClosed);
BOOLEAN WddmTdrWriterBarrierRelease(_Inout_ BC250_DEVICE* Device);
void WddmTdrPreserveDisplayState(_Inout_ BC250_DEVICE* Device);
// pnp.c's Bc250DpcRoutine: E5's notification (DMA_PAGE_FAULTED) and drain record, a no-op unless E5 queued it.
void WddmFlipFaultDpc(_Inout_ BC250_DEVICE* Device);
// PASSIVE/Level Three, software-owner retention only. Not wired to power DDIs
// until the separate hardware suspend/restore coordinator is implemented.
NTSTATUS WddmSuspendRetained(_Inout_ BC250_DEVICE* Device);
NTSTATUS WddmResumeRetained(_Inout_ BC250_DEVICE* Device);
// BD-188 D-2: the pause of WddmSuspendRetained after it refused, for a way down whose power goes all the same. The
// pending records stay as they are; nothing completes and nothing is freed. The jobs on the rings are recorded as lost
// work, which only the adapter reset after D0 ends. PASSIVE_LEVEL.
void WddmPauseForPowerLoss(_Inout_ BC250_DEVICE* Device);
void WddmDpc(_Inout_ BC250_DEVICE* Device);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void WddmRecordPhoenixCompletion(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal, UINT FenceId, BOOLEAN QueueReportDpc);
void WddmKickPhoenixPendingReports(_Inout_ BC250_DEVICE *Device, ULONG NodeMask);
void WddmPhoenixFailSubmission(_Inout_ BC250_DEVICE *Device, UINT FenceId, UINT Node);
void WddmReportPhoenixNodeFault(_Inout_ BC250_DEVICE *Device, ULONG NodeMask, _In_z_ const char *Why);
BOOLEAN WddmPhoenixResetBegin(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal);
BOOLEAN WddmPhoenixResetCommit(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal, UINT CandidateAbortedFence,
                               BOOLEAN HasCandidate, _Out_ UINT *OutLastAbortedFenceId);
void WddmPhoenixResetAbort(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal);
#endif
void WddmGpuFencesFromDpc(_Inout_ BC250_DEVICE* Device); // Wave 7A: poll all 3 rings inside Bc250DpcRoutine without queueing ReportDpc
// ADR 0011 point 3 step 3 (0.7.24): the hardware vsync's own DPC-side report - CRTC_VSYNC once per DPC run that
// found at least one VUPDATE_NO_LOCK event acknowledged (Device->Otg[k].PendingAckGen).
// A pending flip reports the distinct scanned buffer when the generation is stable;
// ambiguous observations remain deferred rather than retiring an unlatched flip. A no-op with Device->VidPnFlipEnabled closed. See pnp.c's
// Bc250DpcRoutine and docs/design/vidpn-flip.md.
void WddmDcnVsync(_Inout_ BC250_DEVICE* Device);
// Synchronize OTG epoch invalidation under the interrupt lock (L).
// WddmOtgInvalidateEpoch marks EpochInvalidationPending before synchronizing so a failed sync fails closed
// (blocking ISR ACKs and DPC/notify/timer reports without mutating other OTG or sibling latch fields outside L).
// WddmOtgFlushPendingInvalidations flushes any pending epoch invalidations under L before re-arming VSync.
// Direct Bc250OtgInvalidateEpoch / Bc250OtgFlushPendingLocked / Bc250OtgSetRunning calls are permitted only
// while holding L (or strictly before interrupts / after KeFlushQueuedDpcs teardown).
void WddmOtgBind(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId);
void WddmOtgBindStopped(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId);
NTSTATUS WddmRunSection(_Inout_ BC250_DEVICE* Device, _In_ PKSYNCHRONIZE_ROUTINE Routine, _In_ PVOID Context);
NTSTATUS WddmOtgSetRunningChecked(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex, BOOLEAN Running, _Out_opt_ BOOLEAN* CallbackRan);
NTSTATUS WddmOtgPauseForRecommitChecked(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex, _Out_opt_ BOOLEAN* CallbackRan);
NTSTATUS WddmOtgResumeAfterRecommitChecked(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex, _Out_opt_ BOOLEAN* CallbackRan);
BOOLEAN WddmOtgInvalidateEpoch(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex);
void WddmOtgInvalidateAllEpochs(_Inout_ BC250_DEVICE* Device);
BOOLEAN WddmOtgFlushPendingInvalidations(_Inout_ BC250_DEVICE* Device);
void WddmGpuFence(_Inout_ BC250_DEVICE* Device);    // stage C: has the packet in flight finished? <= DISPATCH_LEVEL
// ADR 0008 stage D: node 1's own twin of WddmGpuFence above, same call sites, same IRQL bound - see pnp.c's
// Bc250DpcRoutine.
void WddmGpuFencePaging(_Inout_ BC250_DEVICE* Device);
void WddmGpuFenceCompute(_Inout_ BC250_DEVICE* Device);  // node 2's WddmGpuFence, from the same DPC
// vidmm.c: VidMm's page tables (ADR 0008 stage B). EnableGpuVa 0 = plan and log, 1 = write the entries.
// The VRAM pages above the leaf that a start with Device->LargePages maps: 2 MiB at level 1, 1 GiB at level 2.
// vidmm.c checks both against bc250_pte.h, which wddm.c does not include.
#define BC250_VIDMM_HUGE_PAGE_BYTES (2ull*1024*1024)
#define BC250_VIDMM_GIANT_PAGE_BYTES (1024ull*1024*1024)
// The most VRAM that the page table segment takes (WddmMemoryLayout). The share is 1/32 of the usable VRAM below that.
#define BC250_TABLE_BUDGET_CAP (64ull*1024*1024)
// Device->LargePageLayout: what the physical address of the VRAM segment base is aligned to. The alignment decides
// which large pages a start can map: an aligned segment offset is an aligned physical address only for a page size
// that divides the alignment of the base.
#define BC250_LARGE_PAGE_LAYOUT_NONE 0u     // the base follows the display reservation: 4 KB mappings only
#define BC250_LARGE_PAGE_LAYOUT_GIANT 1u    // the base is on 1 GiB: 2 MiB pages at level 1, 1 GiB pages at level 2
#define BC250_LARGE_PAGE_LAYOUT_HUGE 2u     // the base is on 2 MiB, the segment below 1 GiB: 2 MiB pages at level 1,
                                            // level 2 refused
// The host page of a start with Device->SystemPages64K, and what one entry of a 64 KiB page table becomes:
// VidMmPageTableEntrySlots is 16 for an update of such a table (Use64KBPages, level 0) on that start, else 1.
// VidMmEncodePageTable writes Count * slots hardware entries, and its Physical is the first of them.
#define BC250_VIDMM_PAGE_64K_BYTES (64ull*1024)
#define BC250_VIDMM_PAGE_64K_SLOTS 16u
ULONG VidMmPageTableEntrySlots(_In_ const BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update);
BOOLEAN VidMmCopyPageTableSlots(_Inout_ BC250_DEVICE* Device, ULONGLONG SourceTable, ULONGLONG DestinationTable, _Out_ ULONG* Slots);
NTSTATUS VidMmStartLayout(_Inout_ BC250_DEVICE* Device, ULONGLONG SegmentOffset, ULONGLONG SegmentLength, ULONG VramSegmentId,
                          ULONGLONG TableOffset, ULONGLONG TableLength, ULONG TableSegmentId);
void VidMmStop(_Inout_ BC250_DEVICE* Device);
BOOLEAN VidMmEncodePageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                            ULONG Start, ULONG Count, _Out_ ULONGLONG* Physical,
                            _Out_ ULONGLONG* Entries);   // Count * VidMmPageTableEntrySlots(Device, Update) values
NTSTATUS VidMmCommitPagingFill(_Inout_ BC250_DEVICE* Device, ULONGLONG Physical, ULONGLONG Bytes, ULONG Pattern);
NTSTATUS VidMmCommitPagingCopy(_Inout_ BC250_DEVICE* Device, ULONGLONG Source, ULONGLONG Destination, ULONG Count);
NTSTATUS VidMmCommitPagingUpdate(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update, ULONG Start, ULONG Count);
BOOLEAN VidMmTranslatePagingAccess(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, BOOLEAN Write, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System);
BOOLEAN VidMmTranslatePagingAccessSpan(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, ULONGLONG MaxBytes, BOOLEAN Write,
                                       _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System, _Out_ ULONGLONG* SpanBytes);
BOOLEAN VidMmTranslatePaging(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System);
NTSTATUS VidMmUpdatePageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
NTSTATUS VidMmCopyPageTableCpu(_Inout_ BC250_DEVICE *Device, _In_ const DXGKARG_BUILDPAGINGBUFFER *Args);
NTSTATUS VidMmFillTablesCpu(_In_ BC250_DEVICE *Device, _In_ ULONGLONG OffsetInBytes, _In_ ULONGLONG SizeInBytes, _In_ ULONG FillPattern);
void VidMmForgetContextRoot(_Inout_ BC250_DEVICE* Device, _In_opt_ HANDLE Context);
#endif
// The paging writer publishes each mutation with a full interlocked increment.
// Readers sample PagingSubmitInFlight first, then acquire the aligned generation.
C_ASSERT((FIELD_OFFSET(BC250_DEVICE, VidMmPteGen) & 7) == 0);
static FORCEINLINE LONG64 VidMmBumpPteGen(_Inout_ BC250_DEVICE* Device)
{
    if (Device == NULL) return 0;
    return InterlockedIncrement64(&Device->VidMmPteGen);
}

static FORCEINLINE LONG64 VidMmReadPteGen(_Inout_ BC250_DEVICE* Device)
{
    if (Device == NULL) return 0;
    return ReadAcquire64(&Device->VidMmPteGen);
}

BOOLEAN VidMmSystemMtypeUc(_In_ const BC250_DEVICE* Device);
void VidMmSetRootPageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_SETROOTPAGETABLE* Root);
BOOLEAN VidMmRootPhysical(_In_ const BC250_DEVICE* Device, _In_ const D3DGPU_PHYSICAL_ADDRESS* Address, _Out_ ULONGLONG* Physical);
BOOLEAN VidMmTranslate(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System);
// How many dwords VidMmProbeIb copies, starting at Va rather than at the base of the page.
// 240 is the whole unclamped fill_g1 IB (960 bytes) and stays inside one 4K page when Va
// is page-aligned, which every UMD IB so far has been.
#define BC250_IB_PROBE_DWORDS 240u
// The leaf entry VidMmTranslate decoded, plus up to BC250_IB_PROBE_DWORDS dwords at Va.
// Dwords stay 0 when the page is not system memory, the address is not one this driver may map,
// or the dword would cross into the next page. PASSIVE_LEVEL. The walk is VidMmTranslate's.
BOOLEAN VidMmProbeIb(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Leaf, _Out_ ULONGLONG* Physical,
                     _Out_ BOOLEAN* System, _Out_writes_(BC250_IB_PROBE_DWORDS) ULONG* Dwords);
void ConnectorLogChildSummaryHeader(BC250_DEVICE* Device);
void ConnectorLogChildEvents(BC250_DEVICE* Device);
void VidMmSummary(_In_ const BC250_DEVICE* Device);
void WddmSummary(_In_ BC250_DEVICE* Device);        // writes the DDI counter tables into the log ring, or beside
                                                    // it under GuardLogSummaryBegin (BD-097). It does nothing
                                                    // when the gate is closed, so the escape can call it either way
void WddmCounters(_In_ const BC250_DEVICE* Device, _Out_ LONG* Blits, _Out_ LONG* Flips);    // 0/0 when closed
// The last primary generation whose programming succeeded (start_health.c's QUIET); FALSE with no WDDM state or
// while a writer is programming. The caller holds StartHealth.Lock over an open witness (start_health.c).
BOOLEAN WddmPrimaryProgrammed(_In_ const BC250_DEVICE* Device, _Out_ ULONG* Sequence);

BOOLEAN VidMmPagingRootTracked(_In_ const BC250_DEVICE* Device, ULONGLONG Root);
NTSTATUS GfxPagingBuildVirtualPtes(BC250_DEVICE* Device, ULONGLONG Source,
    ULONGLONG Destination, ULONG Entries, PVOID Buffer, ULONGLONG DmaBase,
    ULONG Offset, ULONG Free, struct PAGING_NATIVE_RESULT* Built);

void BoardProviderBind(BC250_DEVICE* Device);
void BoardProviderUnbind(BC250_DEVICE* Device);
// oc_tier.c: the overclock tier of this start, after BoardProviderBind and before DpmStart. Never fails the start.
void OcTierStart(BC250_DEVICE* Device);
ULONG OcTierCurrentBoard(BC250_DEVICE* Device);
void BoardProviderCaps(BC250_DEVICE* Device, void* Data, ULONG Bytes, ULONG Flags);

// access_record.c, lab flavour only: the PnP entries with a recording of their hardware accesses around them, and the
// unload, which frees what a recording left. The two tables (entry.c, wddm.c) name the entries of pnp.c;
// ACCESS_HOOK_ENTRIES then puts these in their place.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void AccessRecordInit(void);                                             // the first call of DriverEntry
void AccessRecordEnable(ULONG Value);                                    // once, in DriverEntry
DXGKDDI_ADD_DEVICE AccessAddDevice;
DXGKDDI_START_DEVICE AccessStartDevice;
DXGKDDI_STOP_DEVICE AccessStopDevice;
DXGKDDI_REMOVE_DEVICE AccessRemoveDevice;
DXGKDDI_UNLOAD AccessUnload;
DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP AccessStopDeviceAndReleasePostDisplayOwnership;
#define ACCESS_HOOK_ENTRIES(Table) \
    ((Table).DxgkDdiAddDevice = AccessAddDevice, (Table).DxgkDdiStartDevice = AccessStartDevice, \
     (Table).DxgkDdiStopDevice = AccessStopDevice, (Table).DxgkDdiRemoveDevice = AccessRemoveDevice, \
     (Table).DxgkDdiUnload = AccessUnload, \
     (void)((Table).DxgkDdiStopDeviceAndReleasePostDisplayOwnership = AccessStopDeviceAndReleasePostDisplayOwnership))
#else
#define ACCESS_HOOK_ENTRIES(Table) ((void)0)
#endif
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
BOOLEAN PhoenixKmdIsLiveWddm(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixHostReadClockTsc(_Inout_ BC250_DEVICE *Device, _Out_ ULONGLONG *OutTsc);
BOOLEAN PhoenixWddmResetFromTimeout(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixWddmRestartFromTimeout(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixKmdIsResponsive(_In_ const BC250_DEVICE *Device);
void PhoenixKmdSetStablePowerState(_Inout_ BC250_DEVICE *Device, BOOLEAN Enabled);
#endif
#include "access_hook.h"        // the last include: behind it each access function goes through the recorder
