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

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "bc250kmd.h"
#include "phoenix_dcn314_scanout.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_irq_bridge.h"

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
    PHOENIX_PHASE_FAILED   = 4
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

    NagiPhxDmaBo DummyBo;
    NagiPhxDmaBo GartPdBo;
    NagiPhxDmaBo ScratchBo;
    NagiPhxDmaBo SdmaSrcBo;
    NagiPhxDmaBo SdmaDstBo;
    NagiPhxDmaBo SdmaIbBo;

    ULONG UmaVerdict;
    ULONGLONG UmaCpuVisibleBytes;
    ULONGLONG UmaTopReserved;

    ULONG ActivePlaneCount;
    BOOLEAN VcnPresent;
    BOOLEAN HwProgrammed;
} PHOENIX_KMD_STATE;

BOOLEAN PhoenixKmdIsTargetProfile(_In_ const BC250_DEVICE *Device);
BOOLEAN PhoenixKmdIsActive(_In_ const BC250_DEVICE *Device);
NTSTATUS PhoenixKmdCaptureInventory(_Inout_ BC250_DEVICE *Device,
                                    _In_ const BC250_IP_TABLE *Table,
                                    ULONG MiB);
NTSTATUS PhoenixKmdStart(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixKmdStop(_Inout_ BC250_DEVICE *Device);
void PhoenixKmdRemove(_Inout_ BC250_DEVICE *Device);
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
int PhoenixHostFlushGartTlb(_Inout_ PHOENIX_KMD_STATE *State);

#if defined(__cplusplus)
}
#endif

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */

#endif /* BC250_PHOENIX_KMD_H */
