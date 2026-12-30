/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_kmd.h - internal KMD header for the Phoenix (GC 11.0.1 /
 * DCN 3.1.4 / MMHUB 3.0.1 / NBIO 7.7.0) lab bring-up path (ADR 0022).
 *
 * Active only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 */
#ifndef BC250_PHOENIX_KMD_H
#define BC250_PHOENIX_KMD_H

#if defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "bc250kmd.h"
#include "phoenix_dcn314_scanout.h"
#include "phoenix_dcn314.h"
#include "atom_firmware.h"
#include "phoenix_ports.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_irq_bridge.h"
#include "phoenix_hip.h"
#include "phoenix_power_bridge.h"
#include "phoenix_sensors.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define PHOENIX_KMD_TAG 'XHPB'
#define PHOENIX_WORK_SLOTS 32u

struct _PHOENIX_KMD_STATE;

typedef struct _PHOENIX_WORK_SLOT {
    struct _PHOENIX_KMD_STATE *State;
    PIO_WORKITEM Item;
    void (*Fn)(void *);
    void *Arg;
    ULONG DelayMs;
    ULONG Waiters;
    KEVENT DoneEvent;
    KEVENT CancelEvent;
    BOOLEAN InUse;
    BOOLEAN Done;
} PHOENIX_WORK_SLOT;

typedef enum PHOENIX_KMD_PHASE {
    PHOENIX_PHASE_IDLE     = 0,
    PHOENIX_PHASE_CAPTURED = 1,
    PHOENIX_PHASE_STARTED  = 2,
    PHOENIX_PHASE_STOPPED  = 3,
    PHOENIX_PHASE_FAILED   = 4,
    PHOENIX_PHASE_STOPPING = 5
} PHOENIX_KMD_PHASE;

typedef struct _PHOENIX_KMD_STATE {
    BC250_DEVICE *Device;

    volatile ULONG *Bar5Regs;
    volatile ULONG *Bar2Doorbell;
    PHYSICAL_ADDRESS Bar0Phys;
    ULONGLONG Bar0Len;
    PHYSICAL_ADDRESS Bar2Phys;
    ULONGLONG Bar2Len;
    PHYSICAL_ADDRESS Bar5Phys;
    ULONGLONG Bar5Len;

    ULONG NbioSeg0Dw;
    ULONG NbioSeg1Dw;
    ULONG NbioSeg2Dw;
    ULONG MmhubSeg1Dw;
    ULONG DmuSeg2Dw;
    ULONG VramMib;

    BC250_IP_TABLE CapturedTable;
    /* Set once before the adapter starts. The host callback borrows the image. */
    BC250_ATOM_FIRMWARE DisplayRom;
    PHX_PORTS DisplayPorts;
    BC250_ATOM_STATUS DisplayPortsStatus;
    NagiPhxInventory Inventory;
    NagiPhxAdapter *Adapter;
    NagiPhxHostOps Ops;

    BC250_PHX_HOST_BO_LEDGER BoLedger;
    KSPIN_LOCK BoLock;
    KSPIN_LOCK PcieIndirectLock;
    KSPIN_LOCK IhDrainLock;

    KSPIN_LOCK WorkLock;
    volatile LONG WorkPendingCount;
    KEVENT WorkDrainedEvent;
    PHOENIX_WORK_SLOT WorkSlots[PHOENIX_WORK_SLOTS];

    volatile LONG Phase;
    volatile LONG HostFaultCode;

    KIRQL DeviceDirql;
    volatile LONG IrqSeenCount;
    volatile LONG DpcDrainedCount;
    volatile LONG SdmaTrapCount;
    volatile LONG64 LastSdmaTrapGen;
    volatile LONG64 LastIvTimestamp;
    KEVENT SdmaTrapEvent;
    volatile LONG CpEopCount;
    KEVENT CpEopEvent;

    NagiPhxDmaBo DummyBo;
    NagiPhxDmaBo GartPdBo;
    NagiPhxDmaBo ScratchBo;
    NagiPhxDmaBo SdmaSrcBo;
    NagiPhxDmaBo SdmaDstBo;
    NagiPhxDmaBo SdmaIbBo;
    NagiPhxDmaBo GfxTestIbBo;

    ULONG UmaVerdict;
    ULONGLONG UmaCpuVisibleBytes;
    ULONGLONG UmaTopReserved;

    ULONG ActivePlaneCount;
    NagiPhxRange InitialScanout[2]; /* Only pipe 0 data or the low GOP reserve. */
    BOOLEAN VcnPresent;
    BOOLEAN HwProgrammed;

    /* Live WDDM 2.9 runtime state (TRUE once start finishes, cleared on stop/TDR). */
    BOOLEAN LiveWddmActive;
    BOOLEAN TdrResetPendingRestart;
    BOOLEAN RuntimeGfxOffAllowed;
    BOOLEAN SmuWorkload3dActive;
    BOOLEAN SmuWorkload3dUnsupported;
    BOOLEAN SmuTableReady;
    /* Outside Dcn314. Start clears the display state before each admission. */
    KDPC PanelWakeDpc;
    PIO_WORKITEM PanelWakeItem;
    EX_RUNDOWN_REF PanelWakeRundown;
    BOOLEAN PanelWakeOpen; /* Owned by the serialized passive lifecycle calls. */
    volatile LONG PanelWakeGate;
    volatile LONG PendingSerializedPwmError; /* Last failed restore, until a passive report. */
    volatile LONG PanelWakeQueued;
    volatile LONG64 PanelWakeRequested;
    volatile LONG64 PanelWakeHandled;

    BOOLEAN SmuSampleRundownActive;
    EX_RUNDOWN_REF SmuSampleRundown;
    PIO_WORKITEM SmuSampleWorkItem;
    volatile LONG SmuSampleWorkQueued;
    volatile LONG StablePowerActive;
    volatile LONG64 SmuLastSampleTicks;
    volatile LONG SmuSamplingActive;
    ULONG SmuSampleCount;
    ULONG SmuBootGfxclkMhz;
    ULONG SmuBootFclkMhz;
    ULONG SmuLastGfxclkMhz;
    ULONG SmuLastFclkMhz;
    ULONG SmuPeakGfxclkMhz;
    ULONG SmuPeakFclkMhz;
    ULONG SmuMinGfxclkMhz;
    ULONG SmuMinFclkMhz;
    ULONG SmuMetricsSampleCount;
    ULONG SmuThrottlerOrMask;
    ULONG SmuLastThrottlerMask;
    ULONG SmuPeakSocketPowerMw;
    ULONG SmuPeakApuPowerMw;
    ULONG SmuMinStapmLimitW;
    ULONG SmuLastStapmLimitW;
    ULONG SmuStapmOpnLimitW;
    ULONG SmuPeakGfxTempCentiC;
    ULONG SmuLastGfxTempCentiC;
    ULONG SmuPeakGfxActivityCenti;
    ULONG SmuLastInfraGfxMaxMhz;
    ULONG SmuMinInfraGfxMaxMhz;
    BC250_PHX_SMU_CLOCK_STATS SmuClockStats;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    BC250_PHX_SMU_TRACE SmuTrace;
#endif
    ULONGLONG AdapterId;
    ULONG SmuioSeg1Dw;
    ULONG FlushInvEng;
    BOOLEAN FlushInvEngAllocated;
    ULONG MmhubFlushInvEng;
    BOOLEAN MmhubFlushInvEngAllocated;
    BOOLEAN VcnLive;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    ULONG VcnContextRefCount;
#endif
    ULONGLONG OsApertureGartOffset;
    ULONGLONG OsApertureBytes;
    ULONGLONG MaxKernelVramEnd;
    KSPIN_LOCK BridgeLock;
    BC250_PHX_QUEUE_BRIDGE NodeBridges[BC250_PHX_IRQ_QUEUE_COUNT];
    PHOENIX_HIP_RECOVERY HipRecovery[BC250_PHX_IRQ_QUEUE_COUNT];
    /* Count of completions popped from NodeBridges[n] (or accepted as immediate software fences)
     * that have not yet been recorded into WDDM's CompletionPending[n]. Protected by BridgeLock;
     * PhoenixKmdNodeBusy() treats nonzero as busy so WddmPublishReports() can never emit
     * DMA_PREEMPTED(N-1) before a retired fence N lands in CompletionPending[n] (prevents 0x119). */
    ULONG UnreportedCompletions[BC250_PHX_IRQ_QUEUE_COUNT];
    /* Per-node freeze flag set while PhoenixWddmResetEngine owns the node between
     * WddmPhoenixResetBegin and Bc250PhxBridgeResetEpoch/Abort. Protected by BridgeLock;
     * PhoenixKmdDpc skips frozen nodes so late completions cannot be popped and silently dropped. */
    BOOLEAN BridgeResetFrozen[BC250_PHX_IRQ_QUEUE_COUNT];
    KMUTEX GfxSubmitMutex;
    KMUTEX ComputeSubmitMutex;
    KMUTEX SdmaSubmitMutex;
    KMUTEX VcnSubmitMutex;
    KMUTEX VcnPowerMutex;
    KMUTEX StablePowerMutex;
    KMUTEX GfxOffHysteresisMutex;
    KTIMER GfxOffHysteresisTimer;
    KDPC GfxOffHysteresisDpc;
    PIO_WORKITEM GfxOffHysteresisWorkItem;
    EX_RUNDOWN_REF GfxOffHysteresisRundown;
    BOOLEAN GfxOffHysteresisRundownActive;
    volatile LONG GfxOffHysteresisWorkQueued;
    ULONG GfxOffHysteresisRetryCount;
    BC250_PHX_GFXOFF_HYST GfxOffHyst;
    void *PagingState;
    NagiPhxDmaBo DeferredPagingBos[17];
    ULONG DeferredPagingBoCount;

    /* M6a native DCN 3.1.4 eDP display state (zero file-scope globals). */
    PHOENIX_DCN314_STATE Dcn314;
} PHOENIX_KMD_STATE;

BOOLEAN PhoenixKmdIsTargetProfile(_In_ const BC250_DEVICE *Device);
BOOLEAN PhoenixKmdIsActive(_In_ const BC250_DEVICE *Device);
BOOLEAN PhoenixKmdIsLiveWddm(_In_ const BC250_DEVICE *Device);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
BOOLEAN PhoenixKmdHasVcn(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixKmdVcnContextAcquire(_Inout_ BC250_DEVICE *Device);
void PhoenixKmdVcnContextRelease(_Inout_ BC250_DEVICE *Device);
#endif
NTSTATUS PhoenixKmdCaptureInventory(_Inout_ BC250_DEVICE *Device,
                                    _In_ const BC250_IP_TABLE *Table,
                                    ULONG MiB);
NTSTATUS PhoenixKmdStart(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixKmdStop(_Inout_ BC250_DEVICE *Device);
void PhoenixKmdRemove(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixPanelBeginStartup(_Inout_ BC250_DEVICE *Device, _Out_ BOOLEAN *Touched);
void PhoenixPanelDrainDevice(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixPanelQueueOpen(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixPanelQueueRequest(_Inout_ PHOENIX_KMD_STATE *State);
BOOLEAN PhoenixPanelQueueClose(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixPanelQueueDrain(_Inout_ PHOENIX_KMD_STATE *State);
BOOLEAN PhoenixKmdInterrupt(_Inout_ BC250_DEVICE *Device, ULONG MessageNumber);
void PhoenixKmdDpc(_Inout_ BC250_DEVICE *Device);

void PhoenixHostInitOps(_Inout_ PHOENIX_KMD_STATE *State);
int PhoenixHostAllocDmaBo(_Inout_ PHOENIX_KMD_STATE *State,
                          uint64_t Size,
                          uint32_t Align,
                          uint32_t Domain,
                          _Out_ NagiPhxDmaBo *OutBo);
void PhoenixHostFreeDmaBo(_Inout_ PHOENIX_KMD_STATE *State,
                          _In_ const NagiPhxDmaBo *Bo);
void PhoenixHostDrainWork(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixHostReleaseTrackedBos(_Inout_ PHOENIX_KMD_STATE *State,
                                  BOOLEAN GpuHaltConfirmed);
NTSTATUS PhoenixHostReadMmio32(_Inout_ PHOENIX_KMD_STATE *State,
                               ULONG DwordOffset,
                               _Out_ ULONG *OutVal);
NTSTATUS PhoenixHostWriteMmio32(_Inout_ PHOENIX_KMD_STATE *State,
                                ULONG DwordOffset,
                                ULONG Val);
void PhoenixHostFlushCacheLines(_In_reads_bytes_(Bytes) const void *Base,
                                SIZE_T Bytes);
NTSTATUS PhoenixHostMapOsAperture(_Inout_ PHOENIX_KMD_STATE *State,
                                  SIZE_T OffsetInPages,
                                  SIZE_T NumberOfPages,
                                  _In_opt_ const MDL *Mdl,
                                  SIZE_T MdlOffsetInPages,
                                  BOOLEAN Unmap);
NTSTATUS PhoenixHostProgramOsAperturePages(_Inout_ PHOENIX_KMD_STATE *State,
                                           SIZE_T OffsetInPages,
                                           SIZE_T NumberOfPages,
                                           _In_reads_opt_(NumberOfPages) const uint64_t *PagePas,
                                           ULONGLONG DummyPagePa,
                                           BOOLEAN CacheCoherent,
                                           BOOLEAN IsUnmap);
NTSTATUS PhoenixHostReadClockTsc(_Inout_ BC250_DEVICE *Device,
                                 _Out_ ULONGLONG *OutTsc);
void PhoenixGfxOffHysteresisInit(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixGfxOffHysteresisFree(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixGfxOffHysteresisOpen(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixGfxOffHysteresisFlushAndRelease(_Inout_ PHOENIX_KMD_STATE *State,
                                            BOOLEAN ReleaseHold);
int PhoenixHostFlushGartTlb(_Inout_ PHOENIX_KMD_STATE *State);

#define PHOENIX_RETIRE_GFX     0x1u
#define PHOENIX_RETIRE_SDMA    0x2u
#define PHOENIX_RETIRE_COMPUTE 0x4u
#define PHOENIX_RETIRE_VCN     0x8u
#define PHOENIX_RETIRE_ALL     (PHOENIX_RETIRE_GFX | PHOENIX_RETIRE_SDMA | PHOENIX_RETIRE_COMPUTE | PHOENIX_RETIRE_VCN)

BOOLEAN PhoenixWddmCompleteSoftware(_Inout_ BC250_DEVICE *Device,
                                    UINT NodeOrdinal,
                                    UINT FenceId);
BOOLEAN PhoenixWddmResetFromTimeout(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixWddmRestartFromTimeout(_Inout_ BC250_DEVICE *Device);
BOOLEAN PhoenixKmdIsResponsive(_In_ const BC250_DEVICE *Device);
void PhoenixKmdSetStablePowerState(_Inout_ BC250_DEVICE *Device, BOOLEAN Enabled);
void PhoenixKmdSampleSmuClocksThrottled(_Inout_ PHOENIX_KMD_STATE *State, BOOLEAN Force);
void PhoenixKmdQueueSmuSampleAsync(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixKmdSensorsStart(_Inout_ BC250_DEVICE *Device);
void PhoenixKmdSensorsStop(_Inout_ BC250_DEVICE *Device);
uint64_t PhoenixKmdSensorsPause(_Inout_ PHOENIX_KMD_STATE *State);
void PhoenixKmdSensorsResume(_Inout_ PHOENIX_KMD_STATE *State, uint64_t Token);
void PhoenixPagingSignalRetire(_Inout_ PHOENIX_KMD_STATE *State, ULONG NodeMask);
BOOLEAN PhoenixPagingIsStopping(_Inout_ PHOENIX_KMD_STATE *State);
BOOLEAN PhoenixKmdNodeUnreported(_In_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal);
BOOLEAN PhoenixKmdTryFreezeForReset(_Inout_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal);
void PhoenixKmdUnfreezeReset(_Inout_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal);
void PhoenixBridgeHoldCompletionsLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                        _In_reads_(Count) const BC250_PHX_COMPLETION_EVENT *Events,
                                        ULONG Count);
void PhoenixBridgeHoldNodeCompletionLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                           UINT NodeOrdinal,
                                           ULONG Count);
void PhoenixBridgeReleaseCompletions(_Inout_ BC250_DEVICE *Device,
                                     _Inout_ PHOENIX_KMD_STATE *State,
                                     _In_reads_(Count) const BC250_PHX_COMPLETION_EVENT *Events,
                                     ULONG Count);
void PhoenixBridgeReleaseNodeCompletion(_Inout_ BC250_DEVICE *Device,
                                        _Inout_ PHOENIX_KMD_STATE *State,
                                        UINT NodeOrdinal,
                                        ULONG Count);
void PhoenixKmdDeferPagingBo(_Inout_ PHOENIX_KMD_STATE *State,
                             _In_ const NagiPhxDmaBo *Bo);
void PhoenixKmdDrainDeferredPagingBos(_Inout_ PHOENIX_KMD_STATE *State);

#if defined(__cplusplus)
}
#endif

#endif /* defined(AMDGPU_WDDM_PHOENIX_KMD) */

#endif /* BC250_PHOENIX_KMD_H */
