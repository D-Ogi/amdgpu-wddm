/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit and adversarial contract test for driver/kmd/phoenix_submit_ib_bridge.h:
 * parses real BC2S wire blobs via production driver/kmd/umd_blob.c (UmdBlobParseSubmit /
 * UmdBlobIpRunsOnNode), translates them into NagiPhxIbDesc[] submit plans across GFX,
 * COMPUTE, and kernel SDMA queues, verifies WDDM-node vs Phoenix-queue swap, MES VMID
 * isolation (0x00FA), 44/48-bit DMA page-directory bounds with GFX11 PDE flag encoding
 * (VRAM VALID vs System VALID|SYSTEM|SNOOPED), and end-to-end sequence staging, pre-commit
 * zero-drift abort rollback, publish/IRQ completion, and post-commit desync reset recovery
 * with phoenix_submit_bridge.h.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../contract/bc250_umd_submit.h"
#include "phoenix_submit_ib_bridge.h"

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        g_checks++;                                                               \
        if (!(expr)) {                                                            \
            g_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                         \
    } while (0)

static int
IsAllZero(const void *buf, size_t n)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t i;
    for (i = 0u; i < n; i++) {
        if (p[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static unsigned
BuildBc2sBlob(struct bc250_umd_submit_private *blob, uint32_t ipType, uint32_t numIbs)
{
    uint32_t i;
    unsigned wireSize = (unsigned)(offsetof(struct bc250_umd_submit_private, ib) +
                                   numIbs * sizeof(struct bc250_umd_ib));
    memset(blob, 0, sizeof(*blob));
    blob->magic = BC250_UMD_SUBMIT_MAGIC;
    blob->version = BC250_UMD_SUBMIT_VERSION;
    blob->size = wireSize;
    blob->ip_type = ipType;
    blob->num_ibs = numIbs;
    blob->fence_va = 0x0000000200000000ull;
    blob->fence_value = 42ull;
    for (i = 0u; i < numIbs; i++) {
        blob->ib[i].va_start = 0x0000000100000000ull + (uint64_t)i * 0x1000ull + 4ull;
        blob->ib[i].ib_bytes = (16u + i * 4u) * 4u; /* 16, 20, 24, ... dwords */
        blob->ib[i].ip_type = ipType;
        blob->ib[i].ip_instance = 0u;
        blob->ib[i].ring = 0u;
    }
    return wireSize;
}

static void
TestNodeQueueBijectionAndVmidRules(void)
{
    uint32_t q = 99u;
    uint32_t n = 99u;
    uint64_t enc = 0xDEADBEEFull;
    uint32_t vmid;

    /* Exact bijection fixing the WDDM (0=GFX, 1=PAGING, 2=COMPUTE, 3=VCN) vs Phoenix (0=GFX, 1=COMPUTE, 2=SDMA, 3=VCN) swap. */
    CHECK(Bc250PhxWddmNodeToQueueType(BC250_PHX_NODE_GFX, &q) == BC250_PHX_SUBIB_OK && q == NAGI_PHX_QUEUE_GFX);
    CHECK(Bc250PhxWddmNodeToQueueType(BC250_PHX_NODE_PAGING, &q) == BC250_PHX_SUBIB_OK && q == NAGI_PHX_QUEUE_SDMA);
    CHECK(Bc250PhxWddmNodeToQueueType(BC250_PHX_NODE_COMPUTE, &q) == BC250_PHX_SUBIB_OK && q == NAGI_PHX_QUEUE_COMPUTE);
    CHECK(Bc250PhxWddmNodeToQueueType(BC250_PHX_NODE_VCN, &q) == BC250_PHX_SUBIB_OK && q == NAGI_PHX_QUEUE_VCN);
    CHECK(Bc250PhxWddmNodeToQueueType(4u, &q) == BC250_PHX_SUBIB_ERR_NODE && q == 0u);
    CHECK(Bc250PhxWddmNodeToQueueType(0u, NULL) == BC250_PHX_SUBIB_ERR_NULL);

    CHECK(Bc250PhxQueueTypeToWddmNode(NAGI_PHX_QUEUE_GFX, &n) == BC250_PHX_SUBIB_OK && n == BC250_PHX_NODE_GFX);
    CHECK(Bc250PhxQueueTypeToWddmNode(NAGI_PHX_QUEUE_COMPUTE, &n) == BC250_PHX_SUBIB_OK && n == BC250_PHX_NODE_COMPUTE);
    CHECK(Bc250PhxQueueTypeToWddmNode(NAGI_PHX_QUEUE_SDMA, &n) == BC250_PHX_SUBIB_OK && n == BC250_PHX_NODE_PAGING);
    CHECK(Bc250PhxQueueTypeToWddmNode(NAGI_PHX_QUEUE_VCN, &n) == BC250_PHX_SUBIB_OK && n == BC250_PHX_NODE_VCN);
    CHECK(Bc250PhxQueueTypeToWddmNode(4u, &n) == BC250_PHX_SUBIB_ERR_NODE && n == 0u);
    CHECK(Bc250PhxQueueTypeToWddmNode(0u, NULL) == BC250_PHX_SUBIB_ERR_NULL);

    /* Default Phoenix driver VMID mask 0x00FA: admits ONLY 1, 3, 4, 5, 6, 7; refuses 0, 2, 8..15! */
    for (vmid = 0u; vmid < 16u; vmid++) {
        int expected = (vmid == 1u || (vmid >= 3u && vmid <= 7u)) ? 1 : 0;
        CHECK(Bc250PhxVmidAllowedForUmd(vmid, BC250_PHX_DRIVER_VMID_MASK_DEFAULT) == expected);
    }
    /* Corrupt driver masks admitting bit 0 (GART), bit 8..15 (MES), or 0 fail closed for every VMID. */
    CHECK(Bc250PhxVmidAllowedForUmd(1u, 0u) == 0);
    CHECK(Bc250PhxVmidAllowedForUmd(1u, 0x00FBu) == 0); /* bit 0 set */
    CHECK(Bc250PhxVmidAllowedForUmd(1u, 0x01FAu) == 0); /* bit 8 (MES) set */
    CHECK(Bc250PhxVmidAllowedForUmd(8u, 0x01FAu) == 0);
    CHECK(Bc250PhxVmidAllowedForUmd(2u, 0x00FEu) == 1); /* explicit 1..7 mask permits VMID 2 */

    /* Raw PD address validation: 44-bit Phoenix vs 48-bit physical, 4 KiB alignment, non-zero, bit-width bounds. */
    CHECK(Bc250PhxVmPdAddrValid(0x00000FFFFFFFF000ull, 44u) == 1);
    CHECK(Bc250PhxVmPdAddrValid(0x0000100000000000ull, 44u) == 0); /* >= 1ULL << 44 */
    CHECK(Bc250PhxVmPdAddrValid(0x0000100000000000ull, 48u) == 1);
    CHECK(Bc250PhxVmPdAddrValid(0x0001000000000000ull, 48u) == 0); /* >= 1ULL << 48 */
    CHECK(Bc250PhxVmPdAddrValid(0x0000000100000800ull, 44u) == 0); /* unaligned */
    CHECK(Bc250PhxVmPdAddrValid(0x0000000100000001ull, 44u) == 0); /* pre-encoded low bit rejected */
    CHECK(Bc250PhxVmPdAddrValid(0ull, 44u) == 0);
    CHECK(Bc250PhxVmPdAddrValid(0x1000ull, 0u) == 0);
    CHECK(Bc250PhxVmPdAddrValid(0x1000ull, 15u) == 0);
    CHECK(Bc250PhxVmPdAddrValid(0x1000ull, 49u) == 0);

    /* GFX11 PDE encoding: VRAM -> pa|1, System -> pa|7; NONE/unknown/NULL fail closed. */
    CHECK(Bc250PhxEncodeVmPdAddr(0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &enc) ==
          BC250_PHX_SUBIB_OK && enc == (0x0000000800400000ull | BC250_PHX_PDE_VALID));
    CHECK(Bc250PhxEncodeVmPdAddr(0x0000000800400000ull, BC250_PHX_PD_DOMAIN_SYSTEM, 44u, &enc) ==
          BC250_PHX_SUBIB_OK &&
          enc == (0x0000000800400000ull | BC250_PHX_PDE_VALID | BC250_PHX_PDE_SYSTEM | BC250_PHX_PDE_SNOOPED));
    CHECK(Bc250PhxEncodeVmPdAddr(0x0000000800400000ull, BC250_PHX_PD_DOMAIN_NONE, 44u, &enc) ==
          BC250_PHX_SUBIB_ERR_PD_ADDR && enc == 0ull);
    CHECK(Bc250PhxEncodeVmPdAddr(0x0000000800400000ull, 3u, 44u, &enc) ==
          BC250_PHX_SUBIB_ERR_PD_ADDR && enc == 0ull);
    CHECK(Bc250PhxEncodeVmPdAddr(0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, NULL) ==
          BC250_PHX_SUBIB_ERR_NULL);
}

static void
TestRealBc2sParseAndBridgeLifecycle(void)
{
    struct bc250_umd_submit_private blob;
    struct umd_submit_view view;
    BC250_PHX_SUBMIT_PLAN plan;
    BC250_PHX_QUEUE_BRIDGE bridge;
    BC250_PHX_SUBMIT_TICKET ticket;
    BC250_PHX_COMPLETION_EVENT events[4];
    BC250_PHX_RESUBMIT_ITEM resub[4];
    unsigned evCount = 0u, nComp = 0u, nResub = 0u;
    unsigned wireSize;
    uint32_t i;

    /* Case 1: Real 16-IB GFX BC2S blob parsed by UmdBlobParseSubmit -> NAGI_PHX_QUEUE_GFX (0) with VRAM PD. */
    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_GFX, 16u);
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &view) == UMD_BLOB_OK);
    CHECK(view.num_ibs == 16u && view.ip_type == UMD_BLOB_IP_GFX);

    memset(&plan, 0xCC, sizeof(plan));
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_GFX, 3u, 3u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_GFX);
    CHECK(plan.WddmNode == BC250_PHX_NODE_GFX);
    CHECK(plan.Vmid == 3u);
    CHECK(plan.IbCount == 16u);
    CHECK(plan.VmPdAddr == (0x0000000800400000ull | BC250_PHX_PDE_VALID));
    for (i = 0u; i < 16u; i++) {
        CHECK(plan.Ibs[i].gpu_mc_addr == blob.ib[i].va_start);
        CHECK(plan.Ibs[i].length_dw == (16u + i * 4u));
        CHECK(plan.Ibs[i].flags == 0u);
    }

    /* Case 1b: Positive NodeCount == 1 (GFX-only) and max-IB boundary (UMD_BLOB_IB_MAX_DWORDS * 4u). */
    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_GFX, 1u);
    blob.ib[0].ib_bytes = UMD_BLOB_IB_MAX_DWORDS * 4u;
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &view) == UMD_BLOB_OK);
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_GFX, 1u, 1u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_GFX && plan.IbCount == 1u &&
          plan.Ibs[0].length_dw == UMD_BLOB_IB_MAX_DWORDS);

    /* Case 2: Real 4-IB COMPUTE BC2S blob on WDDM node 2 -> NAGI_PHX_QUEUE_COMPUTE (1) with System PD! */
    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_COMPUTE, 4u);
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &view) == UMD_BLOB_OK);
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_COMPUTE, 3u, 7u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800800000ull, BC250_PHX_PD_DOMAIN_SYSTEM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_COMPUTE);
    CHECK(plan.WddmNode == BC250_PHX_NODE_COMPUTE);
    CHECK(plan.Vmid == 7u && plan.IbCount == 4u);
    CHECK(plan.VmPdAddr == (0x0000000800800000ull | BC250_PHX_PDE_VALID |
                            BC250_PHX_PDE_SYSTEM | BC250_PHX_PDE_SNOOPED));
    CHECK(plan.Ibs[3].length_dw == 28u);

    /* Case 2b: Real VCN_ENC (IP 7) BC2S blob on WDDM node 3 (NodeCount == 4) -> NAGI_PHX_QUEUE_VCN (3). */
    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_VCN_ENC, 2u);
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &view) == UMD_BLOB_OK);
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_VCN, 4u, 5u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_VCN);
    CHECK(plan.WddmNode == BC250_PHX_NODE_VCN);
    CHECK(plan.Vmid == 5u && plan.IbCount == 2u);
    CHECK(plan.VmPdAddr == (0x0000000800400000ull | BC250_PHX_PDE_VALID));
    /* Node 3 closed when NodeCount == 3; IP 7 rejected on GFX; GFX IP rejected on Node 3. */
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_VCN, 3u, 5u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_ERR_NODE);
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_GFX, 4u, 5u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_ERR_IP);
    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_GFX, 1u);
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &view) == UMD_BLOB_OK);
    CHECK(Bc250PhxTranslateUmdSubmit(&view, BC250_PHX_NODE_VCN, 4u, 5u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0x0000000800400000ull, BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_ERR_IP);

    /* Case 3: End-to-end phoenix_submit_bridge Reserve -> pre-commit Abort (zero drift) ->
     * Reserve -> VerifySubmittedSeq -> Publish -> ObserveIrq, plus post-commit desync -> ResetEpoch. */
    CHECK(Bc250PhxBridgeInit(&bridge, 1ull, plan.WddmNode, 0xFFFFFFFEu) == BC250_PHX_BRIDGE_OK);

    /* 3a. Pre-commit ring-full refusal on first submit of epoch: Abort rolls NextSeq back cleanly. */
    CHECK(Bc250PhxBridgeReserve(&bridge, 0, &ticket) == BC250_PHX_BRIDGE_OK && ticket.Seq == 0xFFFFFFFFu);
    CHECK(Bc250PhxBridgeAbort(&bridge, &ticket, events, 4u, &evCount) == BC250_PHX_BRIDGE_OK && evCount == 0u);
    CHECK(bridge.ReservedCount == 0u && bridge.IssuedInEpoch == 0);

    /* Retry succeeds with exact matching hardware seq 0xFFFFFFFFu (zero drift!). */
    CHECK(Bc250PhxBridgeReserve(&bridge, 0, &ticket) == BC250_PHX_BRIDGE_OK && ticket.Seq == 0xFFFFFFFFu);
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 0xFFFFFFFFu) == BC250_PHX_SUBIB_OK);
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 1u) == BC250_PHX_SUBIB_ERR_SEQ);
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 0u) == BC250_PHX_SUBIB_ERR_SEQ);
    CHECK(Bc250PhxVerifySubmittedSeq(NULL, 1u) == BC250_PHX_SUBIB_ERR_NULL);

    CHECK(Bc250PhxBridgePublish(&bridge, &ticket, 501u, events, 4u, &evCount) == BC250_PHX_BRIDGE_OK);
    CHECK(evCount == 0u);
    /* Published ticket is now inactive -> VerifySubmittedSeq must reject reuse. */
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 0xFFFFFFFFu) == BC250_PHX_SUBIB_ERR_SEQ);

    CHECK(Bc250PhxBridgeObserveIrq(&bridge, 1ull, plan.WddmNode, bridge.ResetEpoch, 0xFFFFFFFFu,
                                   events, 4u, &evCount) == BC250_PHX_BRIDGE_OK);
    CHECK(evCount == 1u && events[0].SubmissionFenceId == 501u && events[0].HardwareSeq == 0xFFFFFFFFu);

    /* Corrupt active ticket with Seq == 0 must fail closed even if hwSeq == 0. */
    {
        BC250_PHX_SUBMIT_TICKET badTicket;
        memset(&badTicket, 0, sizeof(badTicket));
        badTicket.Active = 1;
        badTicket.Seq = 0u;
        CHECK(Bc250PhxVerifySubmittedSeq(&badTicket, 0u) == BC250_PHX_SUBIB_ERR_SEQ);
        CHECK(Bc250PhxVerifySubmittedSeq(&badTicket, 1u) == BC250_PHX_SUBIB_ERR_SEQ);
    }

    /* 3b. Pre-commit refusal across 0xFFFFFFFF -> 1 wrap: Abort rolls back to 0xFFFFFFFF, retry mints 1! */
    CHECK(Bc250PhxBridgeReserve(&bridge, 0, &ticket) == BC250_PHX_BRIDGE_OK && ticket.Seq == 1u);
    CHECK(Bc250PhxBridgeAbort(&bridge, &ticket, events, 4u, &evCount) == BC250_PHX_BRIDGE_OK && evCount == 0u);
    CHECK(bridge.ReservedCount == 0u && bridge.NextSeq == 0xFFFFFFFFu);

    /* 3c. Post-commit desync (doorbell already rung with hwSeq=2 != ticket.Seq=1):
     * MUST NOT Abort; trigger ResetEpoch + SyncIdleSeq to recover lockstep cleanly. */
    CHECK(Bc250PhxBridgeReserve(&bridge, 0, &ticket) == BC250_PHX_BRIDGE_OK && ticket.Seq == 1u);
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 2u) == BC250_PHX_SUBIB_ERR_SEQ);
    CHECK(Bc250PhxBridgeResetEpoch(&bridge, 0u, events, 4u, &nComp, resub, 4u, &nResub) == BC250_PHX_BRIDGE_OK);
    CHECK(nComp == 0u && nResub == 0u && bridge.ResetEpoch == 2ull && bridge.ReservedCount == 0u);
    CHECK(Bc250PhxBridgeSyncIdleSeq(&bridge, 2u) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeReserve(&bridge, 0, &ticket) == BC250_PHX_BRIDGE_OK && ticket.Seq == 3u);
    CHECK(Bc250PhxVerifySubmittedSeq(&ticket, 3u) == BC250_PHX_SUBIB_OK);
    CHECK(Bc250PhxBridgePublish(&bridge, &ticket, 502u, events, 4u, &evCount) == BC250_PHX_BRIDGE_OK);
    CHECK(Bc250PhxBridgeObserveIrq(&bridge, 1ull, plan.WddmNode, 2ull, 3u, events, 4u, &evCount) ==
          BC250_PHX_BRIDGE_OK && evCount == 1u && events[0].SubmissionFenceId == 502u);

    /* Case 4: Kernel SDMA paging IB on WDDM node 1 -> NAGI_PHX_QUEUE_SDMA (2), GART VMID 0 and user VMID 5. */
    memset(&plan, 0xAA, sizeof(plan));
    CHECK(Bc250PhxPrepareKernelSdmaIb(0x0000008100000020ull, 64u, 0u,
                                      0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_SDMA);
    CHECK(plan.WddmNode == BC250_PHX_NODE_PAGING);
    CHECK(plan.Vmid == 0u && plan.VmPdAddr == 0ull && plan.IbCount == 1u);
    CHECK(plan.Ibs[0].gpu_mc_addr == 0x0000008100000020ull && plan.Ibs[0].length_dw == 16u &&
          plan.Ibs[0].flags == 0u);

    CHECK(Bc250PhxPrepareKernelSdmaIb(0x0000008100000040ull, UMD_BLOB_IB_MAX_DWORDS * 4u, 5u,
                                      BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 0x0000000800400000ull,
                                      BC250_PHX_PD_DOMAIN_VRAM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_SDMA && plan.Vmid == 5u &&
          plan.VmPdAddr == (0x0000000800400000ull | BC250_PHX_PDE_VALID) &&
          plan.Ibs[0].length_dw == UMD_BLOB_IB_MAX_DWORDS);

    CHECK(Bc250PhxPrepareKernelSdmaIb(0x0000008100000060ull, 64u, 6u,
                                      BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 0x0000000800800000ull,
                                      BC250_PHX_PD_DOMAIN_SYSTEM, 44u, &plan) ==
          BC250_PHX_SUBIB_OK);
    CHECK(plan.QueueType == NAGI_PHX_QUEUE_SDMA && plan.Vmid == 6u &&
          plan.VmPdAddr == (0x0000000800800000ull | BC250_PHX_PDE_VALID |
                            BC250_PHX_PDE_SYSTEM | BC250_PHX_PDE_SNOOPED));
}

static void
CheckUmdFailsClosed(const struct umd_submit_view *view,
                    uint32_t wddmNode,
                    uint32_t nodeCount,
                    uint32_t vmid,
                    uint32_t vmidMask,
                    uint64_t pdPhysAddr,
                    uint32_t pdDomain,
                    uint32_t dmaBits,
                    int expectedRc)
{
    BC250_PHX_SUBMIT_PLAN plan;
    memset(&plan, 0x5A, sizeof(plan));
    CHECK(Bc250PhxTranslateUmdSubmit(view, wddmNode, nodeCount, vmid, vmidMask,
                                     pdPhysAddr, pdDomain, dmaBits, &plan) == expectedRc);
    CHECK(IsAllZero(&plan, sizeof(plan)));
}

static void
CheckSdmaFailsClosed(uint64_t ibMcAddr,
                     uint32_t ibBytes,
                     uint32_t vmid,
                     uint32_t vmidMask,
                     uint64_t pdPhysAddr,
                     uint32_t pdDomain,
                     uint32_t dmaBits,
                     int expectedRc)
{
    BC250_PHX_SUBMIT_PLAN plan;
    memset(&plan, 0x77, sizeof(plan));
    CHECK(Bc250PhxPrepareKernelSdmaIb(ibMcAddr, ibBytes, vmid, vmidMask,
                                      pdPhysAddr, pdDomain, dmaBits, &plan) == expectedRc);
    CHECK(IsAllZero(&plan, sizeof(plan)));
}

static void
TestFailClosedContracts(void)
{
    struct bc250_umd_submit_private blob;
    struct umd_submit_view baseView, badView;
    unsigned wireSize;
    const uint64_t validPd = 0x0000000800400000ull;

    wireSize = BuildBc2sBlob(&blob, UMD_BLOB_IP_GFX, 2u);
    CHECK(UmdBlobParseSubmit(&blob, wireSize, &baseView) == UMD_BLOB_OK);

    /* NULL & overlap guards (exact aliasing + aligned forward/backward partial overlap; *View intact) */
    CheckUmdFailsClosed(NULL, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_NULL);
    CHECK(Bc250PhxTranslateUmdSubmit(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                                     BC250_PHX_PD_DOMAIN_VRAM, 44u, NULL) == BC250_PHX_SUBIB_ERR_NULL);
    {
        union {
            uint64_t align_words[(sizeof(struct umd_submit_view) + sizeof(BC250_PHX_SUBMIT_PLAN)) / 8u + 8u];
            unsigned char bytes[sizeof(struct umd_submit_view) + sizeof(BC250_PHX_SUBMIT_PLAN) + 64u];
        } arena;
        struct umd_submit_view *vPtr = (struct umd_submit_view *)(void *)(arena.bytes + 32u);
        memset(&arena, 0x33, sizeof(arena));
        memcpy(vPtr, &baseView, sizeof(baseView));

        /* Exact aliasing */
        CHECK(Bc250PhxTranslateUmdSubmit(vPtr, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                                         BC250_PHX_PD_DOMAIN_VRAM, 44u,
                                         (BC250_PHX_SUBMIT_PLAN *)(void *)vPtr) == BC250_PHX_SUBIB_ERR_NULL);
        CHECK(memcmp(vPtr, &baseView, sizeof(baseView)) == 0);

        /* Out starts inside View (forward partial overlap, 16-byte offset preserves 8-byte alignment) */
        CHECK(Bc250PhxTranslateUmdSubmit(vPtr, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                                         BC250_PHX_PD_DOMAIN_VRAM, 44u,
                                         (BC250_PHX_SUBMIT_PLAN *)(void *)(arena.bytes + 48u)) ==
              BC250_PHX_SUBIB_ERR_NULL);
        CHECK(memcmp(vPtr, &baseView, sizeof(baseView)) == 0);

        /* View starts inside Out (backward partial overlap, 16-byte offset preserves 8-byte alignment) */
        CHECK(Bc250PhxTranslateUmdSubmit(vPtr, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                                         BC250_PHX_PD_DOMAIN_VRAM, 44u,
                                         (BC250_PHX_SUBMIT_PLAN *)(void *)(arena.bytes + 16u)) ==
              BC250_PHX_SUBIB_ERR_NULL);
        CHECK(memcmp(vPtr, &baseView, sizeof(baseView)) == 0);
    }
    CHECK(Bc250PhxPrepareKernelSdmaIb(0x1000ull, 16u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u, NULL) ==
          BC250_PHX_SUBIB_ERR_NULL);

    /* Node & IP mismatches: paging node 1 forbidden for UMD, compute closed when NodeCount == 2,
     * NodeCount > MAX_NODES, IP/node swap, DMA IP on GFX node */
    CheckUmdFailsClosed(&baseView, 0u, 0u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_NODE);
    CheckUmdFailsClosed(&baseView, 0u, BC250_PHX_SUBIB_MAX_NODES + 1u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_NODE);
    CheckUmdFailsClosed(&baseView, BC250_PHX_NODE_PAGING, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_NODE);
    CheckUmdFailsClosed(&baseView, BC250_PHX_NODE_COMPUTE, 2u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_NODE);
    CheckUmdFailsClosed(&baseView, BC250_PHX_NODE_COMPUTE, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IP); /* GFX IP on COMPUTE node */

    badView = baseView;
    badView.ip_type = UMD_BLOB_IP_COMPUTE;
    CheckUmdFailsClosed(&badView, BC250_PHX_NODE_GFX, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IP); /* COMPUTE IP on GFX node */

    badView = baseView;
    badView.ip_type = UMD_BLOB_IP_DMA;
    CheckUmdFailsClosed(&badView, BC250_PHX_NODE_GFX, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IP); /* DMA IP on GFX node */

    /* VMID isolation: GART 0, reserved 2, MES 8..15, invalid mask */
    CheckUmdFailsClosed(&baseView, 0u, 3u, 0u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 2u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 8u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 15u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 8u, 0x01FAu, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);

    /* PD address bounds, alignment, and domain */
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 0ull,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd + 4u,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd | 1ull,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 1ull << 44,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_NONE, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckUmdFailsClosed(&baseView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        99u, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);

    /* IB count and per-IB descriptor validation (including failure on 2nd IB zeroing prior slots!) */
    badView = baseView;
    badView.num_ibs = 0u;
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_COUNT);

    badView = baseView;
    badView.num_ibs = NAGI_PHX_MAX_SUBMIT_IBS + 1u;
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_COUNT);

    badView = baseView;
    badView.ibs[1].va = 0ull;
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    badView = baseView;
    badView.ibs[1].va |= 2ull; /* not 4-byte aligned */
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    badView = baseView;
    badView.ibs[1].bytes = 0u;
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    badView = baseView;
    badView.ibs[1].bytes = 6u; /* not 4-byte aligned */
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    badView = baseView;
    badView.ibs[1].bytes = (UMD_BLOB_IB_MAX_DWORDS + 1u) * 4u; /* > 20-bit IB_SIZE */
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    badView = baseView;
    badView.ibs[1].va = 0xFFFFFFFFFFFFFFFCull;
    badView.ibs[1].bytes = 8u; /* 64-bit VA + bytes wrap */
    CheckUmdFailsClosed(&badView, 0u, 3u, 1u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                        BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_IB_DESC);

    /* Kernel SDMA fail-closed checks: every call dirties *Out to 0x77 first via CheckSdmaFailsClosed. */
    CheckSdmaFailsClosed(0x0000008100000004ull, 64u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u,
                         BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0xFFFFFFFFFFFFFFE0ull, 64u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u,
                         BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0ull, 64u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u,
                         BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0x1000ull, 0u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u,
                         BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0x1000ull, 6u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u,
                         BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0x1000ull, (UMD_BLOB_IB_MAX_DWORDS + 1u) * 4u, 0u, 0u, 0ull,
                         BC250_PHX_PD_DOMAIN_NONE, 0u, BC250_PHX_SUBIB_ERR_IB_DESC);
    CheckSdmaFailsClosed(0x1000ull, 64u, 0u, 0u, validPd, BC250_PHX_PD_DOMAIN_NONE, 44u,
                         BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_VRAM, 44u,
                         BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 8u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                         BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_VMID);
    CheckSdmaFailsClosed(0x1000ull, 64u, 5u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 0ull,
                         BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 5u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                         BC250_PHX_PD_DOMAIN_NONE, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 5u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 1ull << 44,
                         BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 5u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd + 4u,
                         BC250_PHX_PD_DOMAIN_VRAM, 44u, BC250_PHX_SUBIB_ERR_PD_ADDR);
    CheckSdmaFailsClosed(0x1000ull, 64u, 5u, BC250_PHX_DRIVER_VMID_MASK_DEFAULT, validPd,
                         BC250_PHX_PD_DOMAIN_VRAM, 0u, BC250_PHX_SUBIB_ERR_PD_ADDR);
}

int
main(void)
{
    TestNodeQueueBijectionAndVmidRules();
    TestRealBc2sParseAndBridgeLifecycle();
    TestFailClosedContracts();
    printf("phoenix_submit_ib_bridge: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
