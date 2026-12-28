/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_submit_ib_bridge.h - pure-C, WDK-free bridge from KMD
 * WDDM2 submission inputs (BC2S struct umd_submit_view from umd_blob.c and
 * kernel SDMA paging IBs) into Phoenix M5 queue submission plans
 * (NagiPhxIbDesc[] + NAGI_PHX_QUEUE_* + MES-isolated VMID + GFX11 PDE-encoded
 * DMA-bounded VM page directory) and post-commit sequence verification against
 * BC250_PHX_SUBMIT_TICKET.
 *
 * Key invariants enforced fail-closed:
 *   - Explicit bijective WDDM node <-> Phoenix queue mapping:
 *       WDDM node 0 (GFX)     <-> NAGI_PHX_QUEUE_GFX     (0)
 *       WDDM node 1 (PAGING)  <-> NAGI_PHX_QUEUE_SDMA    (2)
 *       WDDM node 2 (COMPUTE) <-> NAGI_PHX_QUEUE_COMPUTE (1)
 *     (Node 1 and node 2 are swapped between WDDM and nagi_phoenix_api.h.)
 *   - User UMD BC2S submissions run only on GFX (node 0) or COMPUTE (node 2,
 *     only when NodeCount > 2) matching UmdBlobIpRunsOnNode(); paging node 1
 *     is strictly rejected for UMD submits.
 *   - Driver VMIDs strictly stay inside the non-MES, non-GART driver mask
 *     (subset of bits 1..7, e.g. 0x00FAu = VMIDs 1, 3..7 on Phoenix; VMID 0
 *     is GART-only and VMIDs 8..15 are reserved exclusively for MES).
 *   - Every IB length is validated 4-byte aligned, non-zero, non-wrapping,
 *     and <= 0xFFFFF dwords (20-bit IB_SIZE), and converted from bytes to
 *     dwords; SDMA IBs additionally enforce 32-byte GPU MC address alignment.
 *   - Page directory physical/DMA addresses are validated 4 KiB-aligned and
 *     bounded to DmaAddrBits (16..48; 44-bit on Phoenix DMA remapping), then
 *     GFX11 PDE-encoded with AMDGPU_PTE_VALID (VRAM) or
 *     AMDGPU_PTE_VALID | AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED (system),
 *     because nagi_phx_queue_submit_ibs() forwards vm_pd_addr verbatim to
 *     gmc_v11_0_emit_flush_gpu_tlb() / sdma_v6_0_ring_emit_vm_flush().
 */
#ifndef BC250_PHOENIX_SUBMIT_IB_BRIDGE_H
#define BC250_PHOENIX_SUBMIT_IB_BRIDGE_H

#include <stddef.h>

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte bool ABI and zero C2371/C4005/
 * -Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_SUBIB_BRIDGE_RESTORE_BOOL_MACRO 1
#pragma push_macro("bool")
#pragma push_macro("true")
#pragma push_macro("false")
#undef bool
#undef true
#undef false
#endif
#endif

#include "../phoenix/include/nagi_phoenix_api.h"

#if !defined(__cplusplus)
#if defined(BC250_PHX_SUBIB_BRIDGE_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_SUBIB_BRIDGE_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#include "memory_limits.h"
#include "phoenix_submit_bridge.h"

#if defined(__cplusplus)
extern "C" {
#endif

#include "umd_blob.h"

#if defined(_MSC_VER)
#define BC250_PHX_SUBIB_INLINE static __inline
#else
#define BC250_PHX_SUBIB_INLINE static inline
#endif

/* Default Phoenix driver VMID mask (VMIDs 1, 3..7; 0=GART, 2=reserved, 8..15=MES). */
#define BC250_PHX_DRIVER_VMID_MASK_DEFAULT 0x00FAu
#define BC250_PHX_DRIVER_VMID_ALLOWED_BITS 0x00FEu
#define BC250_PHX_SUBIB_MAX_NODES          4u

/* GFX11 root PDE flags matching AMDGPU_PTE_VALID/SYSTEM/SNOOPED and amdgpu_gmc_pd_addr(). */
#define BC250_PHX_PDE_VALID                0x0000000000000001ull
#define BC250_PHX_PDE_SYSTEM               0x0000000000000002ull
#define BC250_PHX_PDE_SNOOPED              0x0000000000000004ull

/* Explicit page-directory memory residency domain. */
#define BC250_PHX_PD_DOMAIN_NONE           0u /* Kernel GART VMID 0 (no VM PD flush) */
#define BC250_PHX_PD_DOMAIN_VRAM           1u /* VRAM PA -> pa | VALID */
#define BC250_PHX_PD_DOMAIN_SYSTEM         2u /* System/DMA PA -> pa | VALID | SYSTEM | SNOOPED */

typedef char Bc250PhxSubIbMaxCountParity[
    (NAGI_PHX_MAX_SUBMIT_IBS == UMD_BLOB_SUBMIT_MAX_IBS) ? 1 : -1];
typedef char Bc250PhxSubIbNodeCountParity[
    (BC250_PHX_NODE_VCN + 1u == BC250_PHX_SUBIB_MAX_NODES) ? 1 : -1];
typedef char Bc250PhxSubIbGfxNodeParity[
    (BC250_PHX_NODE_GFX == UMD_BLOB_NODE_3D) ? 1 : -1];
typedef char Bc250PhxSubIbComputeNodeParity[
    (BC250_PHX_NODE_COMPUTE == UMD_BLOB_NODE_COMPUTE) ? 1 : -1];
typedef char Bc250PhxSubIbVcnNodeParity[
    (BC250_PHX_NODE_VCN == UMD_BLOB_NODE_VCN) ? 1 : -1];

/* Return codes (0 on success, negative on fail-closed refusal). */
#define BC250_PHX_SUBIB_OK             0
#define BC250_PHX_SUBIB_ERR_NULL      -1
#define BC250_PHX_SUBIB_ERR_NODE      -2
#define BC250_PHX_SUBIB_ERR_IP        -3
#define BC250_PHX_SUBIB_ERR_VMID      -4
#define BC250_PHX_SUBIB_ERR_PD_ADDR   -5
#define BC250_PHX_SUBIB_ERR_IB_COUNT  -6
#define BC250_PHX_SUBIB_ERR_IB_DESC   -7
#define BC250_PHX_SUBIB_ERR_SEQ       -8

typedef struct _BC250_PHX_SUBMIT_PLAN {
    uint32_t      QueueType; /* NAGI_PHX_QUEUE_GFX (0), COMPUTE (1), or SDMA (2) */
    uint32_t      WddmNode;  /* BC250_PHX_NODE_GFX (0), PAGING (1), or COMPUTE (2) */
    uint32_t      Vmid;      /* 0 for kernel GART SDMA; 1..7 in driver mask for VMID submits */
    uint32_t      IbCount;   /* 1..NAGI_PHX_MAX_SUBMIT_IBS */
    uint64_t      VmPdAddr;  /* 0 for GART SDMA; GFX11 PDE-encoded PD address for VMID 1..7 */
    NagiPhxIbDesc Ibs[NAGI_PHX_MAX_SUBMIT_IBS];
} BC250_PHX_SUBMIT_PLAN;

BC250_PHX_SUBIB_INLINE void
Bc250PhxSubIbZeroBytes(void *Dst, unsigned long Bytes)
{
    unsigned char *p = (unsigned char *)Dst;
    unsigned long i;
    if (p == 0) {
        return;
    }
    for (i = 0u; i < Bytes; i++) {
        p[i] = 0u;
    }
}

BC250_PHX_SUBIB_INLINE int
Bc250PhxSubIbRangesOverlap(const void *A, size_t ABytes, const void *B, size_t BBytes)
{
    size_t aStart = (size_t)A;
    size_t bStart = (size_t)B;
    size_t aEnd = aStart + ABytes;
    size_t bEnd = bStart + BBytes;
    if (ABytes == 0u || BBytes == 0u) {
        return 0;
    }
    if (aEnd < aStart || bEnd < bStart) {
        return 1;
    }
    return (aStart < bEnd && bStart < aEnd) ? 1 : 0;
}

/* Explicit WDDM node ordinal -> nagi_phoenix_api.h queue_type mapping.
 * WDDM: 0=GFX, 1=PAGING, 2=COMPUTE, 3=VCN. Phoenix API: 0=GFX, 1=COMPUTE, 2=SDMA, 3=VCN. */
BC250_PHX_SUBIB_INLINE int
Bc250PhxWddmNodeToQueueType(uint32_t WddmNode, uint32_t *OutQueueType)
{
    if (OutQueueType == 0) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    *OutQueueType = 0u;
    switch (WddmNode) {
    case BC250_PHX_NODE_GFX:
        *OutQueueType = NAGI_PHX_QUEUE_GFX;
        return BC250_PHX_SUBIB_OK;
    case BC250_PHX_NODE_PAGING:
        *OutQueueType = NAGI_PHX_QUEUE_SDMA;
        return BC250_PHX_SUBIB_OK;
    case BC250_PHX_NODE_COMPUTE:
        *OutQueueType = NAGI_PHX_QUEUE_COMPUTE;
        return BC250_PHX_SUBIB_OK;
    case BC250_PHX_NODE_VCN:
        *OutQueueType = NAGI_PHX_QUEUE_VCN;
        return BC250_PHX_SUBIB_OK;
    default:
        return BC250_PHX_SUBIB_ERR_NODE;
    }
}

/* Inverse mapping: nagi_phoenix_api.h queue_type -> WDDM node ordinal. */
BC250_PHX_SUBIB_INLINE int
Bc250PhxQueueTypeToWddmNode(uint32_t QueueType, uint32_t *OutWddmNode)
{
    if (OutWddmNode == 0) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    *OutWddmNode = 0u;
    switch (QueueType) {
    case NAGI_PHX_QUEUE_GFX:
        *OutWddmNode = BC250_PHX_NODE_GFX;
        return BC250_PHX_SUBIB_OK;
    case NAGI_PHX_QUEUE_COMPUTE:
        *OutWddmNode = BC250_PHX_NODE_COMPUTE;
        return BC250_PHX_SUBIB_OK;
    case NAGI_PHX_QUEUE_SDMA:
        *OutWddmNode = BC250_PHX_NODE_PAGING;
        return BC250_PHX_SUBIB_OK;
    case NAGI_PHX_QUEUE_VCN:
        *OutWddmNode = BC250_PHX_NODE_VCN;
        return BC250_PHX_SUBIB_OK;
    default:
        return BC250_PHX_SUBIB_ERR_NODE;
    }
}

/* Return 1 iff Vmid is a valid driver-owned user VMID (1..7) permitted by DriverVmidMask
 * (which itself must be a non-zero subset of bits 1..7 so GART VMID 0 and MES VMIDs 8..15
 * are never admitted). */
BC250_PHX_SUBIB_INLINE int
Bc250PhxVmidAllowedForUmd(uint32_t Vmid, uint32_t DriverVmidMask)
{
    if (DriverVmidMask == 0u || (DriverVmidMask & ~BC250_PHX_DRIVER_VMID_ALLOWED_BITS) != 0u) {
        return 0;
    }
    if (Vmid < 1u || Vmid > 7u) {
        return 0;
    }
    return ((DriverVmidMask & (1u << Vmid)) != 0u) ? 1 : 0;
}

/* Validate a raw non-zero 4 KiB-aligned VM page directory physical/DMA address against
 * explicit DmaAddrBits (16..48). */
BC250_PHX_SUBIB_INLINE int
Bc250PhxVmPdAddrValid(uint64_t VmPdPhysAddr, uint32_t DmaAddrBits)
{
    if (DmaAddrBits < 16u || DmaAddrBits > 48u || VmPdPhysAddr == 0ull) {
        return 0;
    }
    return Bc250DmaPageAddressValid(VmPdPhysAddr, DmaAddrBits);
}

/* Validate a raw 4 KiB-aligned VM page directory physical/DMA address and encode the
 * GFX11 root PDE flags expected verbatim by nagi_phx_queue_submit_ibs() / emit_vm_flush():
 *   BC250_PHX_PD_DOMAIN_VRAM   -> VmPdPhysAddr | VALID
 *   BC250_PHX_PD_DOMAIN_SYSTEM -> VmPdPhysAddr | VALID | SYSTEM | SNOOPED */
BC250_PHX_SUBIB_INLINE int
Bc250PhxEncodeVmPdAddr(uint64_t VmPdPhysAddr,
                       uint32_t PdDomain,
                       uint32_t DmaAddrBits,
                       uint64_t *OutEncodedPd)
{
    if (OutEncodedPd == 0) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    *OutEncodedPd = 0ull;
    if (!Bc250PhxVmPdAddrValid(VmPdPhysAddr, DmaAddrBits)) {
        return BC250_PHX_SUBIB_ERR_PD_ADDR;
    }
    if (PdDomain == BC250_PHX_PD_DOMAIN_VRAM) {
        *OutEncodedPd = VmPdPhysAddr | BC250_PHX_PDE_VALID;
        return BC250_PHX_SUBIB_OK;
    }
    if (PdDomain == BC250_PHX_PD_DOMAIN_SYSTEM) {
        *OutEncodedPd = VmPdPhysAddr | BC250_PHX_PDE_VALID |
                        BC250_PHX_PDE_SYSTEM | BC250_PHX_PDE_SNOOPED;
        return BC250_PHX_SUBIB_OK;
    }
    return BC250_PHX_SUBIB_ERR_PD_ADDR;
}

/* Translate a parsed BC2S UMD submission (from UmdBlobParseSubmit) into a Phoenix queue
 * submit plan ready for nagi_phx_queue_submit_ibs(). Zeroes *Out on entry and on failure,
 * except when View and Out overlap (returns ERR_NULL without clobbering *View). */
BC250_PHX_SUBIB_INLINE int
Bc250PhxTranslateUmdSubmit(const struct umd_submit_view *View,
                           uint32_t WddmNode,
                           uint32_t NodeCount,
                           uint32_t Vmid,
                           uint32_t DriverVmidMask,
                           uint64_t VmPdPhysAddr,
                           uint32_t PdDomain,
                           uint32_t DmaAddrBits,
                           BC250_PHX_SUBMIT_PLAN *Out)
{
    uint32_t queueType = 0u;
    uint64_t encodedPd = 0ull;
    uint32_t i;
    int rc;

    if (View == 0 || Out == 0) {
        if (Out != 0) {
            Bc250PhxSubIbZeroBytes(Out, (unsigned long)sizeof(*Out));
        }
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    if (Bc250PhxSubIbRangesOverlap(View, sizeof(*View), Out, sizeof(*Out))) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }

    Bc250PhxSubIbZeroBytes(Out, (unsigned long)sizeof(*Out));

    /* UMD BC2S runs strictly on GFX (node 0), COMPUTE (node 2, when NodeCount > 2),
     * or VCN (node 3, when NodeCount > 3). */
    if (NodeCount == 0u || NodeCount > BC250_PHX_SUBIB_MAX_NODES || WddmNode >= NodeCount) {
        return BC250_PHX_SUBIB_ERR_NODE;
    }
    if (WddmNode != BC250_PHX_NODE_GFX &&
        WddmNode != BC250_PHX_NODE_COMPUTE &&
        WddmNode != BC250_PHX_NODE_VCN) {
        return BC250_PHX_SUBIB_ERR_NODE;
    }
    if (!UmdBlobIpRunsOnNode(View->ip_type, WddmNode)) {
        return BC250_PHX_SUBIB_ERR_IP;
    }
    (void)Bc250PhxWddmNodeToQueueType(WddmNode, &queueType);
    if (!Bc250PhxVmidAllowedForUmd(Vmid, DriverVmidMask)) {
        return BC250_PHX_SUBIB_ERR_VMID;
    }
    rc = Bc250PhxEncodeVmPdAddr(VmPdPhysAddr, PdDomain, DmaAddrBits, &encodedPd);
    if (rc != BC250_PHX_SUBIB_OK) {
        return rc;
    }
    if (View->num_ibs == 0u || View->num_ibs > NAGI_PHX_MAX_SUBMIT_IBS) {
        return BC250_PHX_SUBIB_ERR_IB_COUNT;
    }

    for (i = 0u; i < View->num_ibs; i++) {
        uint64_t va = View->ibs[i].va;
        unsigned long rawBytes = View->ibs[i].bytes;
        uint32_t bytes;
        uint32_t lengthDw;
        if (va == 0ull || (va & 3ull) != 0ull) {
            rc = BC250_PHX_SUBIB_ERR_IB_DESC;
            goto fail;
        }
        if (rawBytes == 0ul || (rawBytes & 3ul) != 0ul ||
            rawBytes > (unsigned long)(UMD_BLOB_IB_MAX_DWORDS * 4ul)) {
            rc = BC250_PHX_SUBIB_ERR_IB_DESC;
            goto fail;
        }
        bytes = (uint32_t)rawBytes;
        if (va > (~0ull - (uint64_t)bytes)) {
            rc = BC250_PHX_SUBIB_ERR_IB_DESC;
            goto fail;
        }
        lengthDw = bytes / 4u;
        Out->Ibs[i].gpu_mc_addr = va;
        Out->Ibs[i].length_dw = lengthDw;
        Out->Ibs[i].flags = 0u;
    }

    Out->QueueType = queueType;
    Out->WddmNode = WddmNode;
    Out->Vmid = Vmid;
    Out->IbCount = View->num_ibs;
    Out->VmPdAddr = encodedPd;
    return BC250_PHX_SUBIB_OK;

fail:
    Bc250PhxSubIbZeroBytes(Out, (unsigned long)sizeof(*Out));
    return rc;
}

/* Prepare a single-IB kernel SDMA submission on WDDM paging node 1 -> NAGI_PHX_QUEUE_SDMA (2).
 * Enforces 32-byte GPU MC alignment (nagi_phx_queue_submit_ibs contract) and either
 * Vmid == 0 with VmPdPhysAddr == 0 and PdDomain == NONE (GART) or a driver-allowed VMID 1..7
 * with a valid VRAM/system PD encoded for GFX11. Always zeroes *Out on entry and on failure. */
BC250_PHX_SUBIB_INLINE int
Bc250PhxPrepareKernelSdmaIb(uint64_t IbGpuMcAddr,
                            uint32_t IbBytes,
                            uint32_t Vmid,
                            uint32_t DriverVmidMask,
                            uint64_t VmPdPhysAddr,
                            uint32_t PdDomain,
                            uint32_t DmaAddrBits,
                            BC250_PHX_SUBMIT_PLAN *Out)
{
    uint32_t queueType = 0u;
    uint64_t encodedPd = 0ull;
    uint32_t lengthDw;
    int rc;

    if (Out == 0) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    Bc250PhxSubIbZeroBytes(Out, (unsigned long)sizeof(*Out));

    (void)Bc250PhxWddmNodeToQueueType(BC250_PHX_NODE_PAGING, &queueType);

    if (Vmid == 0u) {
        if (VmPdPhysAddr != 0ull || PdDomain != BC250_PHX_PD_DOMAIN_NONE) {
            return BC250_PHX_SUBIB_ERR_PD_ADDR;
        }
    } else {
        if (!Bc250PhxVmidAllowedForUmd(Vmid, DriverVmidMask)) {
            return BC250_PHX_SUBIB_ERR_VMID;
        }
        rc = Bc250PhxEncodeVmPdAddr(VmPdPhysAddr, PdDomain, DmaAddrBits, &encodedPd);
        if (rc != BC250_PHX_SUBIB_OK) {
            return rc;
        }
    }

    /* SDMA 6.0.1 requires 32-byte IB GPU MC address alignment, non-wrapping range,
     * and a 4-byte-aligned 20-bit dword count. */
    if (IbGpuMcAddr == 0ull || (IbGpuMcAddr & 31ull) != 0ull) {
        return BC250_PHX_SUBIB_ERR_IB_DESC;
    }
    if (IbBytes == 0u || (IbBytes & 3u) != 0u) {
        return BC250_PHX_SUBIB_ERR_IB_DESC;
    }
    if (IbGpuMcAddr > (~0ull - (uint64_t)IbBytes)) {
        return BC250_PHX_SUBIB_ERR_IB_DESC;
    }
    lengthDw = IbBytes / 4u;
    if (lengthDw > UMD_BLOB_IB_MAX_DWORDS) {
        return BC250_PHX_SUBIB_ERR_IB_DESC;
    }

    Out->QueueType = queueType;
    Out->WddmNode = BC250_PHX_NODE_PAGING;
    Out->Vmid = Vmid;
    Out->IbCount = 1u;
    Out->VmPdAddr = encodedPd;
    Out->Ibs[0].gpu_mc_addr = IbGpuMcAddr;
    Out->Ibs[0].length_dw = lengthDw;
    Out->Ibs[0].flags = 0u;
    return BC250_PHX_SUBIB_OK;
}

/* Verify that the hardware fence sequence returned by a committed nagi_phx_queue_submit_ibs()
 * call matches the active ticket staged in BC250_PHX_QUEUE_BRIDGE before publishing.
 * Caller contract (serialized per queue):
 *   - Pre-commit submit refusal (e.g. NAGI_PHX_ERR_NOSPC): call Bc250PhxBridgeAbort(), which
 *     rolls Bridge->NextSeq back by one step to stay in lockstep with ring->fence_drv.sync_seq.
 *   - Post-commit mismatch (BC250_PHX_SUBIB_ERR_SEQ after NAGI_PHX_OK): the doorbell was already
 *     rung on a desynchronized sequence; do NOT call Bc250PhxBridgeAbort() - trigger engine reset,
 *     Bc250PhxBridgeResetEpoch(), and Bc250PhxBridgeSyncIdleSeq() from nagi_phx_queue_read_fence(). */
BC250_PHX_SUBIB_INLINE int
Bc250PhxVerifySubmittedSeq(const BC250_PHX_SUBMIT_TICKET *Ticket, uint32_t ReturnedHwSeq)
{
    if (Ticket == 0) {
        return BC250_PHX_SUBIB_ERR_NULL;
    }
    if (!Ticket->Active || Ticket->Seq == 0u || ReturnedHwSeq == 0u || ReturnedHwSeq != Ticket->Seq) {
        return BC250_PHX_SUBIB_ERR_SEQ;
    }
    return BC250_PHX_SUBIB_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_SUBMIT_IB_BRIDGE_H */
