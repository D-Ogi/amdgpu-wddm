/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "paging_capture.h"
#include "paging_stream.h"
#include "paging_permutation.h"
// Full WDDM miniport, enabled through EnableFullWddm. Started as M7 stage A;
// current paths include hardware UMD submission, SDMA paging and CPU Present.
// Completion must follow actual work. Malformed virtual submission may return
// INVALID_PARAMETER; physical submission has a different error contract.
// ResetFromTimeout currently fails because hardware quiescence is not proven.
// See docs/archive/research/m9-dma-contract-audit.md for remaining contract gaps.
#include "bc250kmd.h"
#include "state_kernel.h"
#include "vmid_pool.h"
#include "startup.h"
#include "bc250_gfx.h"
#include "dcn_translate.h"
#include "umd_blob.h"
#include "hip_journal.h"
#include "umd_caps.h"
#include "gpu_clock.h"            // BD-056: the SMUIO TSC read and its pairing with the QPC
#include "history_buffer.h"       // BD-506: WDDM history buffer precision & formatting
#include "query_output.h"         // the output buffer of QueryAdapterInfo

C_ASSERT(sizeof(DXGK_HISTORY_BUFFER_HEADER) == BC250_HISTORY_HEADER_BYTES);
C_ASSERT(FIELD_OFFSET(DXGK_HISTORY_BUFFER_HEADER, NumTimestamps) == 4u);
C_ASSERT(FIELD_OFFSET(DXGK_HISTORY_BUFFER_HEADER, PrivateDataSize) == 8u);
C_ASSERT(FIELD_OFFSET(DXGK_HISTORY_BUFFER, DriverPrivateData) == BC250_HISTORY_HEADER_BYTES);
C_ASSERT(sizeof(DXGKARG_HISTORYBUFFERPRECISION) == 4u);
#include "firmware_metadata.h"
#include "gfx_completion_queue.h"
#include "gfx_blt.h"
#include "hang_recovery.h"
#include "adapter_reset.h"        // TDR recovery S1: DxgkDdiResetFromTimeout
#include "submit_watchdog.h"     // BD-114: the private submit watchdog's budget, its progress window and its stamps
#include "gfx_copy.h"
#include "paging_private.h"
#include "paging_ddi_status.h"   // BD-235: the statuses that BuildPagingBuffer may give to the OS
#include "paging_drain.h"
#include "power_drain.h"         // BD-188: the bounded wait of the retained way down and its busy reasons
#include "power_loss.h"          // BD-188 D-2: the ResetEngine rule for a job that the power took
#include "object_index.h"
#include "wddm_mpo_storage.h"
#include "dcn_overlay_input.h"
#include "dcn_cnvc_color.h"
#include "ring_gap.h"            // C48/C49: the node's own idle-gap accounting, the same object the ETW analysis used
#include "log_rate.h"            // BD-097: rate-limit normal per-frame preemption lines so the KMD log ring stays intact
#include "notify_pairing.h"      // C50: which pass pairs a completion report with DxgkCbNotifyDpc
#include "flip_state.h"          // BD-170 r6: the decisions of the flip state machine
#include "mpo3_track.h"          // BD-307: plane 0 of the WDDM 2.1 MPO3 DDIs, its PresentId and its plane rule
#include "source_scanout.h"      // the published primary, the writer and the owed reports of one source
#include "amd_identity.h"        // the 608-byte AMD identity answer per process (FSR 4)
#include "umd_submit_guard.h"    // ADR 0022: KMD graphics-family admission guard for UMD contexts and submits
#include "umd_caps_dispatch.h"   // ADR 0022: GC-family UMDRIVERPRIVATE capability dispatch
#include "memory_limits.h"       // ADR 0022: hardware-format DMA/IOMMU bounds and paging guards
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_kmd.h"
#include "phoenix_paging.h"
#endif

// WDDM 2.4/2.9 IOMMU DDI readiness flags: stay 0 until DxgkDdiBegin/EndExclusiveAccess
// (hardware quiesce) and DXGK_OPERATION_MAP_APERTURE_SEGMENT2 (ADL GART writer) are wired.
#define BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED 0
#define BC250_WDDM_MAP_APERTURE2_IMPLEMENTED    0
#include <limits.h>               // UINT_MAX, ULLONG_MAX: the UNKNOWN values of shared/d3dkmdt.h (BD-170 E5)
// shared/d3dkmdt.h writes DXGK_PRIMITIVE_API_SEQUENCE_NUMBER_UNKNOWN as ULONGLONG_MAX, a name of ntintsafe.h. That
// header redefines stdint.h's UINT32_MAX in this file, so the name gets limits.h's value of the same type instead.
#ifndef ULONGLONG_MAX
#define ULONGLONG_MAX ULLONG_MAX
#endif

// ADR 0019 stage B4: a lab bisection compiles fixed images with /DBC250_WDDM_LEVEL=0x2100 and similar values. Such an
// image does not read the WddmVersionCap setting (WddmLevelStart). The level must be one of the set of that setting
// (wddm_level.h Bc250WddmLevels, without 2.3), so that a fixed image and a stored value of the same level answer the
// same. Without the define the image takes the level of each start, which tools/wddm_contract_check reads.
#ifdef BC250_WDDM_LEVEL
C_ASSERT(BC250_WDDM_LEVEL == DXGKDDI_WDDMv2 || BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_1 ||
         BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_2 ||
         BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_4 || BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_5 ||
         BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_6 || BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_7 ||
         BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_8 || BC250_WDDM_LEVEL == DXGKDDI_WDDMv2_9);
#endif
// The level as a number the preprocessor can compare: the table fills the DDIs a level obliges under #if, and the
// DXGKDDI_WDDMv2_x names are enum constants, which #if cannot read. The asserts keep the numbers equal to the names.
#ifdef BC250_WDDM_LEVEL
#define BC250_WDDM_REPORTED_LEVEL BC250_WDDM_LEVEL
#else
#define BC250_WDDM_REPORTED_LEVEL 0x2900
#endif
C_ASSERT(DXGKDDI_WDDMv2_1 == 0x2100);
C_ASSERT(DXGKDDI_WDDMv2_9 == 0x2900);
// Prove Bc250DmaAdlPage (bc250_dma.h) raw-offset decoding matches the compiled WDK DXGK_ADL layout.
C_ASSERT(FIELD_OFFSET(DXGK_ADL, PageCount) == 0);
C_ASSERT(sizeof(((DXGK_ADL*)0)->PageCount) == 4);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, Flags) == 4);
C_ASSERT(sizeof(DXGK_ADL_FLAGS) == 4);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, BasePageNumber) == 8);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, Pages) == 8);
C_ASSERT(sizeof(DXGK_PAGE_NUMBER) == 8);
C_ASSERT(sizeof(DXGK_ADL) == 16);
// BD-307: the MPO3 plane rule (mpo3_track.h) holds the values of these three names.
C_ASSERT(D3DDDI_ROTATION_IDENTITY == BC250_MPO3_ROTATION_IDENTITY);
C_ASSERT(D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 == BC250_MPO3_COLOR_SRGB);
C_ASSERT(D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 == BC250_MPO3_COLOR_HDR10);

#include "bc250kmd_escape.h"     // BC250_PJ_* record kinds of the paging journal
#include "regs.generated.h"      // the CP/GRBM/GCVM offsets of the timeout snapshot (tools/regcalc)
#include "ih_fault.h"            // GCVM_L2_PROTECTION_FAULT_STATUS field decode and the gfxhub CID names
#include <ntstrsafe.h>
#include "wddm_level.h"          // ADR 0019 stage B4: the WDDMVersion of this start (WddmVersionCap)
#include "dcn_caps.h"            // display IP row: SetTimings / Hdr10 promotion gates
#include "hdr10_policy.h"        // HDR10 sink admission and metadata conversion (Wave D1c)
#include "diag_collect.h"        // WDDM 2.6: DxgkDdiCollectDiagnosticInfo, the black box

// wddm_level.h keeps the numbers without the WDK, for its host test. They must be the numbers of the WDK.
C_ASSERT(BC250_WDDM_LEVEL_2_0 == DXGKDDI_WDDMv2 && BC250_WDDM_LEVEL_2_1 == DXGKDDI_WDDMv2_1);
C_ASSERT(BC250_WDDM_LEVEL_2_2 == DXGKDDI_WDDMv2_2 && BC250_WDDM_LEVEL_2_3 == DXGKDDI_WDDMv2_3);
C_ASSERT(BC250_WDDM_LEVEL_2_4 == DXGKDDI_WDDMv2_4 && BC250_WDDM_LEVEL_2_5 == DXGKDDI_WDDMv2_5);
C_ASSERT(BC250_WDDM_LEVEL_2_6 == DXGKDDI_WDDMv2_6 && BC250_WDDM_LEVEL_2_7 == DXGKDDI_WDDMv2_7);
C_ASSERT(BC250_WDDM_LEVEL_2_8 == DXGKDDI_WDDMv2_8 && BC250_WDDM_LEVEL_2_9 == DXGKDDI_WDDMv2_9);
C_ASSERT(BC250_WDDM_INTERFACE_2_0 == DXGKDDI_INTERFACE_VERSION_WDDM2_0);
C_ASSERT(BC250_WDDM_INTERFACE_2_1 == DXGKDDI_INTERFACE_VERSION_WDDM2_1);
C_ASSERT(BC250_WDDM_INTERFACE_2_2 == DXGKDDI_INTERFACE_VERSION_WDDM2_2);
C_ASSERT(BC250_WDDM_INTERFACE_2_3 == DXGKDDI_INTERFACE_VERSION_WDDM2_3);
C_ASSERT(BC250_WDDM_INTERFACE_2_4 == DXGKDDI_INTERFACE_VERSION_WDDM2_4);
C_ASSERT(BC250_WDDM_INTERFACE_2_5 == DXGKDDI_INTERFACE_VERSION_WDDM2_5);
C_ASSERT(BC250_WDDM_INTERFACE_2_6 == DXGKDDI_INTERFACE_VERSION_WDDM2_6);
C_ASSERT(BC250_WDDM_INTERFACE_2_7 == DXGKDDI_INTERFACE_VERSION_WDDM2_7);
C_ASSERT(BC250_WDDM_INTERFACE_2_8 == DXGKDDI_INTERFACE_VERSION_WDDM2_8);
C_ASSERT(BC250_WDDM_INTERFACE_2_9 == DXGKDDI_INTERFACE_VERSION_WDDM2_9);
// The top level is the level of the interface this binary is compiled at, never above it.
C_ASSERT(DXGKDDI_INTERFACE_VERSION == DXGKDDI_INTERFACE_VERSION_WDDM2_9 && BC250_WDDM_LEVEL_MAX == DXGKDDI_WDDMv2_9);
// vrr_policy.h also keeps its number without the WDK.
C_ASSERT(BC250_VRR_DURATION_MAX == DXGK_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3_DURATION_MAX);

#define BC250_WDDM_TAG 'wW2B'
#define BC250_WDDM_LOG_CALLS 8              // how many first calls of each DDI reach the guard log
#define BC250_WDDM_PRESENT_LIST_QWORDS 12u  // how much of a present's allocation list is read: 3 entries of either arm
#define WDDM_GDI_ORDER_STACK 16u            // BD-306: sub-rectangles a RenderGdi command orders on the stack
// KMD196: buckets of the held-submission histogram, microseconds. The edges are chosen so that the regimes this
// change is about fall in different buckets and cannot be confused in a summary: the spin catch (<100, 100-199),
// the plain submit cost of about 550 us plus the ~130 us the blocking job still had to run (500-999), the 4.7 ms
// hold being removed (2000-4999), and the 14-16 ms clock-tick mode of the LOW session (10000-19999). The edges
// themselves are in WddmHoldBucket, next to the names.
#define BC250_WDDM_HOLD_BUCKETS 9

// Segment ids are one-based: DXGK_QUERYSEGMENTOUT4.PagingBufferSegmentId is "the index (starting from 1)".
#define BC250_WDDM_SEGMENT_VRAM 1u
#define BC250_WDDM_SEGMENT_TABLES 3u
// An aperture segment, as Microsoft's RosKmd has one: VidMm backs it with system pages and asks for them to be mapped
// with BuildPagingBuffer (MapApertureSegment), which stage A answers inertly like every other operation. It exists
// because a GPU-VA context's DMA buffers must be VidMm allocations in an aperture segment: with "system memory"
// (segment set 0) dxgmms2 maps a NULL allocation into the context's address space and the machine goes down
// (E16 run 008, VIDMM_DMA_POOL::AddDmaBufferToPool). Stage B gives it the real GART behind it.
#ifndef BC250_WDDM_SEGMENT_APERTURE
#define BC250_WDDM_SEGMENT_APERTURE 2u
#endif
// Its size is no longer a constant (0.7.216.8): WddmStart latches ApertureSegmentMegabytes into
// Device->WddmApertureRequest, and Device->WddmAperture.bytes is what the GART capture granted.
#define BC250_WDDM_SEGMENT_SET(id) (1u << ((id) - 1))
#define BC250_WDDM_NODE_3D 0u
// ADR 0008 stage D: node 1, DXGK_ENGINE_TYPE_COPY on SDMA0, the paging node,
// behind EnablePagingNode. BC250_WDDM_NODE_COUNT is no longer a compile-time fact - wddm->NodeCount (1 or 2,
// WddmStart) is what every bound check and caps answer below now reads; the macro stays only as the value that
// field is initialized to with the gate closed, so that a grep for "how many nodes" still finds one definition.
#define BC250_WDDM_NODE_COPY 1u
#define BC250_WDDM_NODE_COUNT 1u            // gate closed: the value wddm->NodeCount starts at, and the only one C_ASSERT still checks
// WDDM node 2 (docs/design/compute-node.md): DXGK_ENGINE_TYPE_OTHER on MEC compute ring 1, behind
// the node 2 selector (open in the release flavour) and the paging node: wddm->NodeCount is 3 only when node 1 exists too, so the
// compute node's ordinal is always 2, the ordinal the RADV winsys names (RADV_DXGI_COMPUTE_NODE).
#define BC250_WDDM_NODE_COMPUTE 2u
#define BC250_WDDM_NODE_COUNT_MAX 3u        // sizes every per-node array below, gates open or closed
#define BC250_WDDM_REPORT_RETRY_MAX 4L      // passes a completion report may be retried before it is dropped

// The GPU virtual address space stage A declares. Four levels of nine index bits over 4 KB pages is what GFX10's
// GPUVM does and what M4's page table format (facts M37) is built for, so stage B can keep the numbers; the root
// table is one 4 KB page either way. ASSUMPTION until stage B drives a real allocation through it: nothing in
// stage A creates a page table, so nothing here has been tested against VidMm.
#define BC250_WDDM_PAGE_SHIFT 12u
#define BC250_WDDM_LEVEL_BITS 9u
#define BC250_WDDM_LEVEL_COUNT 4u
#define BC250_WDDM_VA_BITS (BC250_WDDM_PAGE_SHIFT + BC250_WDDM_LEVEL_BITS * BC250_WDDM_LEVEL_COUNT)
#define BC250_WDDM_PTES_PER_LEVEL (1u << BC250_WDDM_LEVEL_BITS)
#define BC250_WDDM_PTE_BYTES 8u
#define BC250_WDDM_PAGE_TABLE_BYTES (BC250_WDDM_PTES_PER_LEVEL * BC250_WDDM_PTE_BYTES)

// OS-owned paging DMA storage. Use the prepared aperture so VidMm can assign
// GPU virtual addresses; the private command copy remains until native IB admission.
#define BC250_WDDM_PAGING_BUFFER_BYTES 0x10000ul

// One object kind per magic, so that a handle that is not ours is caught before it is dereferenced.
#define BC250_WDDM_MAGIC_DEVICE     'vD7M'
#define BC250_WDDM_MAGIC_CONTEXT    'xC7M'
#define BC250_WDDM_MAGIC_PROCESS    'cP7M'
#define BC250_WDDM_MAGIC_RESOURCE   'sR7M'
#define BC250_WDDM_MAGIC_ALLOCATION 'lA7M'
#define BC250_WDDM_MAGIC_OPENED     'pO7M'  // an allocation opened on a device: what a DXGK_ALLOCATIONLIST entry names

// KMD183: the index of BC250_WDDM.PagingXferCount/PagingXferBytes. Virtual transfers are sorted by
// TransferVirtual.TransferDirection (d3dkmddi.h DXGK_MEMORY_TRANSFER_DIRECTION), physical ones by which end is
// segment 0 (system memory). WddmCountTransfer is the only writer.
typedef enum _BC250_WDDM_XFER {
    BC250WddmXferVirtualToSystem = 0,   // DXGK_MEMORY_TRANSFER_LOCAL_TO_SYSTEM
    BC250WddmXferVirtualFromSystem,     // DXGK_MEMORY_TRANSFER_SYSTEM_TO_LOCAL
    BC250WddmXferVirtualOther,          // DXGK_MEMORY_TRANSFER_LOCAL_TO_LOCAL and anything newer
    BC250WddmXferPhysicalToSystem,      // Transfer.Destination.SegmentId == 0
    BC250WddmXferPhysicalFromSystem,    // Transfer.Source.SegmentId == 0
    BC250WddmXferPhysicalOther,         // segment to segment
    BC250WddmXferKinds
} BC250_WDDM_XFER;

// The DDIs this file adds, in the order the table declares them. Only used to count calls for the log.
typedef enum _BC250_WDDM_DDI {
    WddmDdiQueryAdapterInfo = 0,
    WddmDdiGetNodeMetadata,
    WddmDdiCreateDevice,
    WddmDdiDestroyDevice,
    WddmDdiCreateContext,
    WddmDdiDestroyContext,
    WddmDdiCreateProcess,
    WddmDdiDestroyProcess,
    WddmDdiGetRootPageTableSize,
    WddmDdiSetRootPageTable,
    WddmDdiCreateAllocation,
    WddmDdiDestroyAllocation,
    WddmDdiDescribeAllocation,
    WddmDdiGetStandardAllocationDriverData,
    WddmDdiOpenAllocation,
    WddmDdiCloseAllocation,
    WddmDdiBuildPagingBuffer,
    WddmDdiSubmitCommand,
    WddmDdiSubmitCommandVirtual,
    WddmDdiPreemptCommand,
    WddmDdiResetFromTimeout,
    WddmDdiRestartFromTimeout,
    WddmDdiQueryDependentEngineGroup,
    WddmDdiQueryEngineStatus,
    WddmDdiResetEngine,
    WddmDdiSetStablePowerState,
    WddmDdiCalibrateGpuClock,
    WddmDdiFormatHistoryBuffer,
    WddmDdiPresent,
    WddmDdiSetVidPnSourceAddress,
    WddmDdiControlInterrupt,
    WddmDdiControlInterrupt2,
    WddmDdiGetScanLine,
    WddmDdiCount
} BC250_WDDM_DDI;

static const char* const g_DdiNames[] = {
    "QueryAdapterInfo", "GetNodeMetadata", "CreateDevice", "DestroyDevice", "CreateContext", "DestroyContext",
    "CreateProcess", "DestroyProcess", "GetRootPageTableSize", "SetRootPageTable", "CreateAllocation",
    "DestroyAllocation", "DescribeAllocation", "GetStandardAllocationDriverData", "OpenAllocation",
    "CloseAllocation", "BuildPagingBuffer", "SubmitCommand", "SubmitCommandVirtual", "PreemptCommand",
    "ResetFromTimeout", "RestartFromTimeout", "QueryDependentEngineGroup", "QueryEngineStatus", "ResetEngine",
    "SetStablePowerState", "CalibrateGpuClock", "FormatHistoryBuffer", "Present", "SetVidPnSourceAddress", "ControlInterrupt",
    "ControlInterrupt2", "GetScanLine",
};
C_ASSERT(RTL_NUMBER_OF(g_DdiNames) == WddmDdiCount);

// CollectDbgInfo is a Level Zero DDI and may not touch BC250_WDDM (see the function): its counter lives here.
static volatile LONG g_CollectDbgInfoCalls;

// BD-403: a DxgkDdiPresent call without a context names no adapter (DXGKARG_PRESENT has no adapter handle), and
// the allocation handles in it are not read before the adapter's index admits them (review 16). So these counts
// are of the driver, not of one adapter, and the summary says so. [0] every call, [1] those with
// Flags.RedirectedFlip, [2] the refused ones (a copy, a fill or a DMA buffer without a context).
static volatile LONG g_ContextlessPresents[3];

// A counter is only half the evidence: "QueryAdapterInfo was called 31 times" does not say which 31 things
// dxgkrnl wanted. These tables hold the distinct argument values a DDI was called with - QueryAdapterInfo's
// information type, BuildPagingBuffer's operation - with the count and the log sequence number of the first
// call for each. 24 slots is more than either enum has values that stage A can meet.
#define BC250_WDDM_KINDS 24

typedef struct _BC250_WDDM_KIND {
    volatile LONG Value;                // the argument plus one, so that 0 means "this slot is free"
    volatile LONG Count;
    volatile LONG FirstSequence;
} BC250_WDDM_KIND;

#include "gdi_private.h"
#define BC250_ADMISSION_COUNT(p) ((void)InterlockedIncrement(p))
#include "gdi_admission.h"
#include "surface_resource_private.h"
#include "cpu_view_policy.h"         // BD-352: the one CpuVisibleOnDemand rule of the UMD and the type-0 allocations
#include "present_range.h"
#include "present_snapshot.h"        // BD-065: the refusal reasons of the GPU Present allocation snapshot
#include "present_contextless.h"     // BD-403: SupportContextlessPresent and a Present without a context
#include "cross_adapter.h"           // CrossAdapterResource (tier 1) and the DescribeAllocation answer of a buffer
#include "scanout_admit.h"           // M15.14: which allocation SetVidPnSourceAddress may scan out
#include "display_rotation.h"        // BD-247: no DirectFlip while the path is rotated
#include "dcn_plane.h"               // BD-223: the multiplane-overlay plane 0 and its verdicts
#include "connector.h"               // BD-223: ConnectorLinkPlaneDml
#include "gdi_emit.h"                // HLK gap G1: the GDI contract layer and its DMA_DATA stream
#include "gdi_dispatch.h"            // HLK gap G1 increment 2: the compute dispatch of the seven kernels
#include "gdi_batch.h"               // HLK gap G1 increment 2: the capacity contract of one call
#include "gdi_walk.h"                // HLK gap G1: the bounded walk of the OS command buffer
#include "dcn_cursor_shape.h"        // the hardware pointer's size and kinds in the caps

#define BC250_GDI_BIND_SLOTS 4u                  // the most allocation-list entries one command names
// One pass must hold the whole command buffer, because the guaranteed contract DMA buffer model
// gives no second one (display/using-the-guaranteed-contract-dma-buffer-model.md; the whole rule is
// quoted at gdi_batch.h). So the DMA buffer is not a round number chosen here: it is computed from
// the largest command buffer this driver undertakes to translate, by the arithmetic of the capacity
// induction itself (Bc250GdiContextDmaBytes). The sub-rectangles of a command live inside the
// command, so a command buffer of L bytes holds at most (L - 8) / 16 of them, each costing at most
// one bounded dispatch; the 192 KiB bound therefore comes to 3.8 MB of DMA buffer and 12287
// guaranteed sub-rectangles in one call, and the 96 KiB floor to 1.9 MB and 6143. The bound stops
// there because the whole buffer is submitted as one indirect buffer, whose length field settles
// what any translation may emit (rule 3 of gdi_batch.h, BC250_GDI_IB_DWORDS_MAX): the capacity of
// each call is computed from that length as well, so neither a large DMA buffer nor a sequence of
// calls into one buffer can produce a stream the submitter would have to refuse. Below the bound a
// context was created with, Bc250GdiBatchBegin cannot refuse; above it a call is counted in
// GdiRenderCapacityShort, its loss in GdiRenderOmittedSubRects, and every GDI context created
// afterwards asks for a buffer that fits it. GdiRenderPeakCommandLength says what the field
// actually produces. The bound itself is BC250_GDI_CMDBUF_BOUND, in gdi_batch.h with the proof and
// the host test that checks it.
// The command buffer of the ordinary producer, which is the input scope the design establishes:
// cdd.dll allocates 65536 bytes and submits what it has written of it, on every build that was read
// (docs/design/gdi-hw-accel.md names them). Nothing in the DDI enforces it and no translation
// decision is taken on it. It is here so that the field can say whether that scope was right: a
// longer call is counted in GdiRenderAboveProducer, and a refusal at or below it in
// GdiRenderScopeRefused, which is the number that would mean this design's input bound is wrong.
#define BC250_GDI_PRODUCER_BYTES 65536u
// The smallest DMA buffer that can hold one row pair beside the cache operation, as a multiple of
// the ring's eight-dword IB granule. A buffer below it is not translated at all.
#define BC250_GDI_MIN_DWORDS 16u
#include "../contract/bc250_scanout_caps.h"  // the trailer that publishes this start's scan-out answer
#include "bd289_probe.h"             // BD-289: the lab-flavour probes of the present blit's source mapping
// The two numbers gdi_batch.h's input bound is written with. sizeof(RECT) is the stride of the
// sub-rectangle array, and ColorFill is the smallest command that can carry one at all - the other
// five arguments are larger, and the one smaller command, Escape, carries no sub-rectangle ("Driver
// ignores this command"). If a future WDK changes either, the build stops here instead of inflating
// a bound that no longer follows from the headers.
C_ASSERT(sizeof(RECT) == BC250_GDI_SUBRECT_BYTES);
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command) + sizeof(DXGK_GDIARG_COLORFILL) ==
         BC250_GDI_MIN_COMMAND_BYTES);
// The floor of the count bound is the command header, because a sub-rectangle array may overlap its
// own command's fixed part (gdi_batch.h, BC250_GDI_RECT_FLOOR_BYTES).
C_ASSERT(FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command) == BC250_GDI_RECT_FLOOR_BYTES);
C_ASSERT(sizeof(DXGK_GDIARG_COLORFILL) <= sizeof(DXGK_GDIARG_BITBLT));
C_ASSERT(sizeof(DXGK_GDIARG_COLORFILL) <= sizeof(DXGK_GDIARG_ALPHABLEND));
C_ASSERT(sizeof(DXGK_GDIARG_COLORFILL) <= sizeof(DXGK_GDIARG_STRETCHBLT));
C_ASSERT(sizeof(DXGK_GDIARG_COLORFILL) <= sizeof(DXGK_GDIARG_TRANSPARENTBLT));
C_ASSERT(sizeof(DXGK_GDIARG_COLORFILL) <= sizeof(DXGK_GDIARG_CLEARTYPEBLEND));
C_ASSERT(sizeof(BC250_WDDM_ALLOCATION_PRIVATE)==32);
C_ASSERT(sizeof(BC250_WDDM_NV12_PRIVATE)==64);
// NV12 is a FOURCC in D3DDDIFORMAT, not a named enum member in WDK 26100.
C_ASSERT(BC250_NV12_D3DDDI_FORMAT==('N' | ('V' << 8) | ('1' << 16) | ('2' << 24)));
C_ASSERT(sizeof(BC250_GDI_PRIVATE)==48);

// E26: Present constructs a packet; SubmitCommandVirtual executes it after
// SetRootPageTable. Never dereference a transient Present rectangle pointer later.
#define BC250_PRESENT_PACKET_MAGIC 0x50363245ul // "E26P", software command, not a GPU opcode
#define BC250_PRESENT_PACKET_RECTS 128u
typedef struct _BC250_PRESENT_PACKET {
    ULONG Magic;
    ULONG RectCount;
    ULONGLONG Cookie;
    DXGK_PRESENTALLOCATIONINFO Allocations[3];
    RECT SrcRect, DstRect;
    RECT Rects[BC250_PRESENT_PACKET_RECTS];
} BC250_PRESENT_PACKET;

typedef struct _BC250_WDDM_OBJECT {
    LIST_ENTRY Link;                    // BC250_WDDM::Objects: the stop frees whatever is still on this list
    void* HashNext;                     // BC250_WDDM::ObjectIndex chain (object_index.h), under BC250_WDDM::Lock
    ULONGLONG Serial;                   // adapter-unique, nonzero, never reused: given under the lock at insertion
    ULONG Magic;
    BC250_DEVICE* Device;
    UINT NodeOrdinal;                   // contexts
    ULONGLONG RootPhysical;             // contexts: the root page table VidMm last set, as a physical address; 0 = none
    PAGING_CAPTURE_OWNER Captures;     // contexts: CPU-only plans, released on completion or object teardown
    HANDLE OwnerDevice;                 // contexts/opened allocations: DDI device identity
    HANDLE BackingAllocation;           // opened: verified CreateAllocation object, never guessed. A value only:
    ULONGLONG BackingSerial;            // valid while an indexed ALLOCATION at that address has this Serial
                                        // (WddmBackingAllocationLocked); nothing clears it when the allocation goes
    UINT AllocationListSize;            // contexts: what CreateContext answered, i.e. how long a list dxgkrnl keeps for it
    BC250_WDDM_ALLOCATION_PRIVATE Allocation;
    BC250_WDDM_NV12_PRIVATE Nv12;       // valid only for an admitted LB7A v2, immutable until object removal
    ULONG GdiType;                      // retained standard-surface contract, zero for legacy LB7A
    // M8: a context or allocation that arrived as a contract blob (umd_blob.c), not the GDI one above.
    // ExAllocatePool2 zeroes these, so a GDI object stays "not UMD" without a store. UmdRequestedVa is
    // recorded and not applied: VidMm places the pages, and the winsys maps the GPU VA itself.
    BOOLEAN UmdAlloc;
    BOOLEAN UmdContext;
    BOOLEAN SystemContext;
    // BD-167 (V2): dxgkrnl's DXGK_CREATECONTEXTFLAGS.GdiContext, kept so the non-UMD submit arms admit a context
    // by the class dxgkrnl assigned it (SystemContext for VidMm/DWM, GdiContext for the CDD) rather than only by
    // "has no UMD private data". A UMD context is never a GDI context (CreateContext refuses that combination).
    // HLK gap G1: it is also "the context that is used for GDI Hardware Acceleration"
    // (display/initialization-and-dma-buffer-creation.md), and DxgkDdiRenderGdi admits no other context.
    BOOLEAN GdiContext;
    // Rule 3 of gdi_batch.h, per GDI context. GdiDmaBytes is the DMA buffer size this context asked
    // dxgkrnl for, which the DDI says is a floor the operating system keeps, so a call at the start
    // of a buffer can check that sentence. GdiDma holds the DMA buffers this context has written
    // into and not submitted since, which is where the dwords ahead of a call come from: dxgkrnl
    // may fill one buffer with several calls before it submits it, and the whole buffer leaves as
    // one indirect buffer. The DDI promises neither one call per buffer nor an order of calls and
    // submissions, so nothing here is inferred from the order of addresses: a call this map cannot
    // place is refused as a whole and counted. GdiDmaLock serialises the map alone, and is never
    // held across the translation itself.
    ULONG GdiDmaBytes;
    BC250_GDI_DMA_MAP GdiDma;
    KSPIN_LOCK GdiDmaLock;
    // BD-127: this context's BC2C blob carried BC250_UMD_C_COMPUTE and it was counted into the adapter's live
    // compute-context count. The flag is what DestroyContext counts out again, so a context that was never
    // counted (a GDI context, a refused blob, a version 2 blob) cannot lower the count.
    BOOLEAN ComputeContext;
    unsigned long UmdIpType;
    unsigned long UmdHeap;
    ULONGLONG UmdBytes;
    // The bound of a fill or a transfer of a UMD allocation (WddmNativeAllocation). For an allocation that
    // WddmCreateAdmit sized for 64 KiB host pages it is the size VidMm was given (DXGK_ALLOCATIONINFO::Size),
    // because VidMm fills and transfers in its own size. For every other allocation it is UmdBytes, as before:
    // a start without the 64 KiB sizes is unchanged. (A request that is not a multiple of a page has the same
    // difference to VidMm's size. Both producers ask for whole pages; noted, not changed here.)
    // UmdBytes stays what the user-mode driver asked for: the journal and the scan-out checks use that.
    ULONGLONG UmdVidMmBytes;
    ULONGLONG UmdRequestedVa;
    // KMD193 (bsod-245 items 3 and 4): identity the journal records of this object's destroy and of every job
    // submitted on it would otherwise not have. Values only, taken at CreateAllocation/CreateContext; a dump
    // reader reads them out of the journal, never out of the object, which may be freed by then.
    // M15.14: the scan-out request its creator made, recorded at CreateAllocation and re-derived at
    // every flip by Bc250ScanoutAdmit. Scanout* describe the surface for a BC2A allocation, which has
    // no LB7A description of its own; an LB7A one keeps describing itself in Allocation above and these
    // stay zero. ExAllocatePool2 zeroes them, so an allocation that asked for nothing asks for nothing.
    BOOLEAN ScanoutRequested;
    // BD-223: TRUE iff CreateAllocation placed this allocation in display-readable contiguous VRAM
    // (type-0 LB7A with WddmGdiScannable(&policy), or BC2A with ScanoutRequested in VRAM).
    BOOLEAN Scannable;
    BOOLEAN CrossAdapter;
    ULONG ScanoutWidth, ScanoutHeight, ScanoutPitch, ScanoutFormat;
    unsigned long UmdBlobVersion;       // allocations: the BC2A version word (0 = not a UMD allocation)
    ULONGLONG UmdGemFlags;              // allocations: the BC2A gem_flags
    unsigned long CreatorProcessId;     // allocations and contexts: PsGetCurrentProcessId at creation
    volatile LONG InteropUser;          // devices: 1 once an interop Blt present of it was counted (interop.c)
    BC250_HIP_JOURNAL_OWNER HipJournalOwner;
    BC250_AMD_IDENTITY_PROCESS AmdIdentity; // processes: the FSR 4 identity record (amd_identity.c)
} BC250_WDDM_OBJECT;

#define BC250_PRESENT_OBSERVATIONS 16
#define BC250_GPU_PRESENT_REFUSAL_LOGS 16     // detailed lines for the first snapshot refusals of a start
// One writer per slot; immutable after Published. Handles are values only.
// Retained per adapter start, independently of the rolling GuardLog.
typedef struct _BC250_PRESENT_OBSERVATION {
    volatile LONG Published;
    HANDLE Context, OwnerDevice, Handles[2];
    UINT Flags, Node, ListSize, DmaBytes, PrivateBytes, Offset, SubRects;
    UINT PhysicalAdapter[2];
    BOOLEAN UmdContext, SystemContext, ListValid, SnapshotValid;
    ULONGLONG InterruptTime, Qpc, Va[2];
    RECT Src, Dst;
    BC250_WDDM_ALLOCATION_PRIVATE Allocations[2];
} BC250_PRESENT_OBSERVATION;

// The software VSync. FlipOnVSyncMmIo means dxgkrnl retires a queued flip when the driver reports
// DXGK_INTERRUPT_CRTC_VSYNC, and nothing else retires it: with MaxQueuedFlipOnVSync = 1 and no report at all, the
// second flip never leaves the queue and DWM stops. Stage A may not read the display core (ADR 0006 point 2), so
// there is no real VSync to report - a periodic timer stands in for it. The firmware's mode carries no refresh
// rate (display.c reports D3DKMDT_FREQUENCY_NOTSPECIFIED for exactly that reason), so 60 Hz is the assumption.
// KeSetTimerEx takes whole milliseconds, so the period is 16 ms and the real rate is about 62.5 Hz; the system
// clock's own granularity is coarser than that error, and nothing in stage A depends on the exact number.
#define BC250_WDDM_VSYNC_HZ 60
#define BC250_WDDM_VSYNC_MS (1000 / BC250_WDDM_VSYNC_HZ)

// BD-170: one call of ControlInterrupt for DXGK_INTERRUPT_CRTC_VSYNC (WddmVSyncControlNote). Call is 1 for the first
// call of this start, Qpc its KeQueryPerformanceCounter, Owed the address of a next-VSync success that no report
// carried yet at the time (0: none).
#define BC250_WDDM_VSYNC_CONTROL_EVENTS 16u
typedef struct _BC250_WDDM_VSYNC_CONTROL {
    LONG Call;
    BOOLEAN On;
    LONGLONG Qpc;
    LONGLONG Owed;
} BC250_WDDM_VSYNC_CONTROL;

// BD-170 r6: the record of one W-u deposit (flip_state.h, docs/design/vidpn-flip.md section 7.2), written inside L by
// the flip transaction and closed by the writer's End. The last BC250_WDDM_WU_RECORDS are kept.
#define BC250_WDDM_WU_RECORDS 8u
typedef struct _BC250_WDDM_WU_RECORD {
    LONG Record;                // 1, 2, ... in the order of the deposits; 0 for a slot never written
    ULONG Code;                 // BC250_FLIP_RECORD_WRITER_UNPROVEN
    ULONGLONG Request;          // the request's card address
    ULONG Flags;                // its DXGK_SETVIDPNSOURCEADDRESS_FLAGS
    ULONG SourceId;             // the video present source that owned this writer
    ULONG Generation;           // the primary generation at the deposit (odd: the writer's)
    ULONG Writer;               // the writer's BC250_WRITER_*
    ULONG Deposit;              // DepositSequence of this deposit
    BOOLEAN Unblank;            // the writer's unblank programmed this deposit
    ULONG End;                  // BC250_WU_*, BC250_WU_OPEN until the writer's End
    LONGLONG DepositQpc;
    LONG ToEndUs;               // from the deposit to the writer's End; -1 until then
} BC250_WDDM_WU_RECORD;
// The summary's copy of them, taken in one section (wddm.c's WddmWuCopy).
typedef struct _BC250_WDDM_WU_COPY {
    LONG Next;
    LONG ToEndMaxUs;
    BC250_WDDM_WU_RECORD Records[BC250_WDDM_WU_RECORDS];
} BC250_WDDM_WU_COPY;

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-170 r6, the lab flavour's witnesses (section 7.2), never in the release flavour: one immediate request that edge E
// programmed, with the shipping decision first (Outcome, Result, Q) and the witnesses read after it (E, R).
#define BC250_WDDM_WITNESS_RECORDS 16u
typedef struct _BC250_WDDM_WITNESS_RECORD {
    LONG Request;               // 1, 2, ... for the immediate requests edge E programmed
    ULONG Generation;           // the transaction's (odd) primary generation
    ULONG Flags;                // DXGK_SETVIDPNSOURCEADDRESS_FLAGS
    ULONG Outcome;              // DcnImmediateObserve's BC250_DCN_IMMEDIATE_*, the shipping reader's
    ULONG Result;               // Bc250FlipResult: the shipping decision, made before any witness read
    BOOLEAN Q;                  // P' (DONE or DONE_LATE)
    BOOLEAN Fresh;              // the flip event was cleared before the programming (DcnWitnessArm)
    BOOLEAN E;                  // SURFACE_FLIP_OCCURRED after the decision
    BOOLEAN R1, R2;             // EARLIEST_INUSE names the request: low word first, high word first
    NTSTATUS ArmStatus, ReadStatus;
    ULONGLONG Card, Physical;   // the request, and as the plane holds it
    ULONGLONG Earliest1, Earliest2;     // EARLIEST_INUSE, masked, in the two orders
    ULONG InterruptBefore, InterruptCleared, Interrupt;
    ULONG PendingBefore, PendingAfter;
    ULONG Low1, High1, High2, Low2;     // EARLIEST_INUSE raw words in read order
} BC250_WDDM_WITNESS_RECORD;
typedef struct _BC250_WDDM_WITNESS_COPY {
    LONG Requests, ReadFailed, Stale, Qe, Qr, Er, Order, Lost, Kept;
    BC250_WDDM_WITNESS_RECORD Records[BC250_WDDM_WITNESS_RECORDS];
    BC250_WDDM_WITNESS_RECORD Last;
} BC250_WDDM_WITNESS_COPY;
#endif

// Every paging builder reserves this OS-private slot before submission.
// Storage belongs to the DMA buffer and is retained until its real fence.
typedef struct _BC250_PAGING_JOB {
    struct _BC250_PAGING_JOB* Next;
    ULONGLONG Start;
    ULONG ByteCount, PrivateBytes;
    UINT Fence;
    BOOLEAN VirtualAddress, Borrowed;
    const UCHAR* Data;
} BC250_PAGING_JOB;
C_ASSERT(sizeof(BC250_PAGING_JOB)<=PAGING_PRIVATE_JOB_BYTES);

// The channel of one WDDM node that runs indirect buffers: node 0 (gfx) and node 2 (compute,
// docs/design/compute-node.md). The two nodes keep the same rules - a completion queue in submit order, a
// completion of fence N retires every fence up to N, and a software completion that arrives while a job is on the
// ring waits for it - so they share this structure and the functions below take the node number and select the
// instance (WddmRing). Node 1 (paging) is a different mechanism and keeps its own fields.
//
// Lock: Pending, HeadSeq, DeferredValid, DeferredFence and TimerArmed are written under BC250_WDDM::Lock, and
// SubmitMutex is held across a submission (submit mutex first, then Lock). The three counters are interlocked.
typedef struct _BC250_WDDM_RING {
    FAST_MUTEX SubmitMutex;
    BC250_GFX_COMPLETION_QUEUE Pending;
    volatile LONG HeadSeq;              // 0 when Pending is empty, else head->Seq. The lockless fence peek
                                        // reads it; valid in-flight sequences are never 0 (gfx.c).
    BOOLEAN DeferredValid;              // a software fence held back while a job is on this ring
    UINT DeferredFence;
    BOOLEAN TimerArmed;                 // avoids a redundant KeSetTimer/KeCancelTimer spinlock on every submit
    KTIMER Timer;                       // there is no GPU reset on this part (facts M53): a fence that does not
    KDPC Dpc;                           // arrive is completed in software and the ring is left alone from then on
    volatile LONG Submitted;
    volatile LONG Completed;
    volatile LONG Refused;
} BC250_WDDM_RING;

// M15.14 increment 2: the E26R resource record a CreateAllocation arrived with, as a counter index.
// Version 0 is a call with no record, including standard allocations and the compositor's own primary.
// Versions 1 to 3 keep their original buckets. The v4 private GPU-only group uses OTHER; the separate
// lb7a cpu view summary counts that explicit intent without changing the scan-out table's shape.
#define BC250_WDDM_RECORD_NONE 0u
#define BC250_WDDM_RECORD_V3 3u
#define BC250_WDDM_RECORD_OTHER 4u
#define BC250_WDDM_RECORD_KINDS 5u
static __inline ULONG WddmRecordKind(unsigned long Version)
{
    return Version <= BC250_WDDM_RECORD_V3 ? (ULONG)Version : BC250_WDDM_RECORD_OTHER;
}

// BD-223: the shared plane-0 path is compiled in both flavours. WddmScaledPlaneStart enables single-plane scaled
// MPO3 by default once the display IP row reaches BC250_DCN_SCALED_PLANE0_PROVEN (dcn_caps.h
// Bc250DcnCapsScaledPlane0State), the DirectFlip handshake is open, and the start's WDDM level has the MPO3 DDIs
// (2.1+, stretch caps from 2.2+). WITNESS stays 0 by default and admits explicit LabScaledPlane opt-in in lab.
#define BC250_WDDM_SCALED_PLANE_CHECK 0x1ul
// BD-223: asks the caps DDI for the stretch caps of the contract header (StretchRGB and the two filters, 16.0 and
// 4.0). It has an effect only with CHECK, because WddmStart keeps ScaledPlane at 0 without bit 0.
#define BC250_WDDM_SCALED_PLANE_STRETCH_CAPS 0x8ul
#define BC250_WDDM_SCALED_PLANE_RELEASE (BC250_WDDM_SCALED_PLANE_CHECK | BC250_WDDM_SCALED_PLANE_STRETCH_CAPS)
#define BC250_WDDM_MPO3_DDI_LEVEL 0x2100ul
#define BC250_WDDM_MPO_CAPS_DDI_LEVEL 0x2200ul
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-223 (lab flavour): the extra bits of LabScaledPlane. MPO_VSYNC reports a VSync as
// DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY; TWO_PLANES says MaxOverlayPlanes 2 in place of 1 (a lab
// question: Check still refuses a second plane).
#define BC250_WDDM_SCALED_PLANE_MPO_VSYNC 0x2ul
#define BC250_WDDM_SCALED_PLANE_TWO_PLANES 0x4ul
#define BC250_WDDM_SCALED_PLANE_MASK 0xful

// The ScaledPlane value that WddmStart stores for an explicit raw LabScaledPlane value: the known bits only (MASK),
// and 0 unless bit 0 (CHECK) is set and the DirectFlip handshake is on, because the plane needs the flip path and
// the scan-out rule. A pure function, so that the host test runs this step itself (vidpn_flip_test.c ScaledPlaneLatch).
static __inline ULONG WddmScaledPlaneLatch(ULONG Raw, BOOLEAN Handshake)
{
    const ULONG scaled = Raw & BC250_WDDM_SCALED_PLANE_MASK;
    return ((scaled & BC250_WDDM_SCALED_PLANE_CHECK) && Handshake) ? scaled : 0;
}
#endif

// The multiplane-overlay bits of the caps trailer for these ScaledPlane bits. DRIVERCAPS MaxOverlayPlanes is
// bc250_scanout_mpo_planes of the same word, so the kernel and the compositor's front report one plane count.
// Release never emits MPO_PLANE1 (MaxOverlayPlanes <= 1). In the lab flavour, TWO_PLANES sets MPO_PLANE1 only on a
// start below 2.2: from WDDMVersion 2.2 the graphics kernel also reads the plane count of the caps DDI
// (Bc250WddmGetMultiplaneOverlayCaps, MaxPlanes 1). Level is the WDDMVersion of the start (WddmLevelStart).
static unsigned int WddmMpoFlags(ULONG ScaledPlane, ULONG Level)
{
    unsigned int flags = 0;
#if !defined(AMDGPU_WDDM_LAB_FLAVOUR)
    UNREFERENCED_PARAMETER(Level);
#endif
    if (ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK) {
        flags |= BC250_SCANOUT_CAPS_MPO;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if ((ScaledPlane & BC250_WDDM_SCALED_PLANE_TWO_PLANES) && Level < BC250_WDDM_MPO_CAPS_DDI_LEVEL)
            flags |= BC250_SCANOUT_CAPS_MPO_PLANE1;
#endif
    }
    return flags;
}

// Release default for a start with DirectFlip handshake and display IP proof: 0 below WDDM 2.1 (where release has no
// MPO1/MPO2/MPO3 DDIs in the table), CHECK alone at WDDM 2.1 (MPO3 DDIs live, caps DDI absent), and CHECK |
// STRETCH_CAPS from WDDM 2.2+ (where GetMultiPlaneOverlayCaps is live).
static ULONG WddmScaledPlaneReleaseDefault(ULONG Level)
{
    ULONG flags = 0;
#if BC250_WDDM_REPORTED_LEVEL >= 0x2100
    if (Level >= BC250_WDDM_MPO3_DDI_LEVEL) {
        flags |= BC250_WDDM_SCALED_PLANE_CHECK;
#if BC250_WDDM_REPORTED_LEVEL >= 0x2200
        if (Level >= BC250_WDDM_MPO_CAPS_DDI_LEVEL)
            flags |= BC250_WDDM_SCALED_PLANE_STRETCH_CAPS;
#endif
    }
#else
    UNREFERENCED_PARAMETER(Level);
#endif
    return flags;
}

static ULONG WddmScaledPlaneStart(ULONG Raw, BOOLEAN RawSet, BOOLEAN Handshake, BOOLEAN DesktopMpoAdmitted,
                                  ULONG IpState, ULONG Level)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (GuardLabComposeWindows()) return 0;
#endif
    if (!Handshake || !DesktopMpoAdmitted) return 0;
    if (IpState == BC250_DCN_SCALED_PLANE0_PROVEN) {
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if (RawSet) return WddmScaledPlaneLatch(Raw, TRUE);
        return WddmScaledPlaneReleaseDefault(Level);
#else
        // Release flavour ignores any raw selector and offers single-plane scaled MPO3 only when the
        // DirectFlip handshake is open, the display IP table proves scaled plane 0, and WDDM 2.1+
        // wires the MPO3 DDIs (with stretch caps from WDDM 2.2+).
        UNREFERENCED_PARAMETER(Raw);
        UNREFERENCED_PARAMETER(RawSet);
        return WddmScaledPlaneReleaseDefault(Level);
#endif
    }
    if (IpState == BC250_DCN_SCALED_PLANE0_WITNESS) {
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        // WITNESS keeps scaled plane 0 off by default in both flavours and admits it in the lab flavour
        // only when an explicit LabScaledPlane REG_DWORD opts in (BD-223).
        return RawSet ? WddmScaledPlaneLatch(Raw, TRUE) : 0;
#else
        UNREFERENCED_PARAMETER(Raw);
        UNREFERENCED_PARAMETER(RawSet);
        UNREFERENCED_PARAMETER(Level);
        return 0;
#endif
    }
    return 0;
}

// BD-223: WDDM 2.1+ DXGK_DRIVERCAPS.SupportMultiPlaneOverlayImmediateFlip and WDDM 2.2+
// DXGK_MULTIPLANEOVERLAYCAPS.Immediate. True iff MPO is active on this start, FlipImmediateMmIo is
// advertised, and the start runs at WDDM 2.1 or later (where MPO3 and the cap exist). Derives from
// per-IP display capabilities and WDDM level across all AMD GPUs without board literals.
#define BC250_WDDM_FLIP_IMMEDIATE_MMIO 1u
static BOOLEAN WddmMpoImmediateFlipSupported(BOOLEAN SupportMpo, ULONG FlipImmediateMmIo, ULONG Level)
{
    return (SupportMpo && FlipImmediateMmIo != 0u && Level >= BC250_WDDM_MPO3_DDI_LEVEL) ? TRUE : FALSE;
}

typedef struct _BC250_WDDM {
    BC250_DEVICE* Device;
    volatile LONG Calls[WddmDdiCount];
    volatile LONG FirstSequence[WddmDdiCount];      // the log sequence number of each DDI's first call

    // What dxgkrnl asked for, not only how often. Both are written lock-free from paths that may run at
    // DISPATCH_LEVEL; WddmSummary prints them at the stop or on demand.
    BC250_WDDM_KIND AdapterInfo[BC250_WDDM_KINDS];  // DXGKARG_QUERYADAPTERINFO.Type
    BC250_WDDM_KIND PagingOps[BC250_WDDM_KINDS];    // DXGK_BUILDPAGINGBUFFER_OPERATION
    volatile LONG AdapterInfoOverflow;              // distinct values that found no free slot
    volatile LONG PagingOpsOverflow;
    // Adapter-lifetime totals survive context release and diagnostic ring wrap.
    volatile LONG64 CaptureReservedTotal, CaptureHeapTotal;
    volatile LONG64 CaptureContextPeakPlans, CaptureContextPeakReservedBytes;
    volatile LONG ReportFailures;                   // DxgkCbSynchronizeExecution refusals in WddmReport

    // Everything that can add work - an object, a timer, a DPC - is decided and done inside this lock, and
    // Stopping is what makes the stop final: it is set first, under the lock, so that a timer or a DPC cannot
    // re-arm or re-queue itself behind the cancel and the flush that follow. It does not remove the need for
    // dxgkrnl's own guarantee that no DDI arrives during StopDevice; it removes every race this file could
    // cause itself, which is the part we control.
    EX_PUSH_LOCK PagingBuildLock; // serializes logical mappings across each paging DDI batch
    KSPIN_LOCK Lock;                    // taken at <= DISPATCH_LEVEL, never held across a call into dxgkrnl
    BOOLEAN Stopping;
    BOOLEAN RetainedPowerPause; // Stopping also closes private work during retained suspend
    // BD-188 D-2: per IB node, the newest ring sequence that was on the ring when a forced
    // pause let the power go (WddmPauseForPowerLoss), 0 for none. ResetEngine refuses a head job at or below it
    // (Bc250HangPowerLost); the adapter-reset commit clears it. PowerLostWork: the busy mask of that pause, which
    // WddmResumeRetained accepts in place of idle, and then clears.
    ULONG PowerLostSeq[BC250_WDDM_NODE_COUNT_MAX];
    ULONG PowerLostWork;
    LIST_ENTRY Objects;                 // devices, contexts, processes and allocations alive
    LONG ObjectCount;
    // The same objects by address, for membership tests without a scan (object_index.h). Joined and left in the
    // critical sections that join and leave Objects; the stop drains Objects and frees the buckets.
    BC250_OBJECT_INDEX ObjectIndex;
    ULONGLONG ObjectSerial;             // last BC250_WDDM_OBJECT::Serial given, under Lock

    // Submission. The DDI records the fence and queues ReportDpc; the report happens there, after the DDI has
    // returned, so that nothing calls back into dxgkrnl from inside a submit. A completion of fence N retires
    // every fence up to N, which is what real hardware reports out of a write-back slot, so one pair of values
    // per node is enough and the order is preserved by construction. ADR 0008 stage D: with node 1 real, both
    // nodes can have an outstanding completion at once, so this is a pair of values PER NODE
    // ([BC250_WDDM_NODE_3D]/[BC250_WDDM_NODE_COPY]), not the single shared pair the C_ASSERT below used to bind -
    // that assert now only pins wddm->NodeCount's gate-closed starting value, not the array width.
    volatile LONG SubmittedFence[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG SubmittedNode[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG ActiveSubmissions[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG LastReportedFence[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN LastReportedValid[BC250_WDDM_NODE_COUNT_MAX];
    BC250_HANG_NODE_STATE Recovery[BC250_WDDM_NODE_COUNT_MAX]; // under Lock, per-node completion/publication/reset
    // BD-114: the newest fence id dxgkrnl has submitted on this node, in the wrap-aware order
    // bc250_fence_reached uses. SubmittedFence above is NOT this value - it carries the fence of a completion
    // waiting to be reported - and the engine-reset contract's upper bound (hang_recovery.h,
    // Bc250AbortedFenceValid) needs the real last submitted one. Written in the SubmitCommandVirtual wrapper,
    // the one place every submission of either node passes through, whether or not it reaches the ring.
    volatile LONG LastSubmittedFence[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN LastSubmittedValid[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN RefusalPending[BC250_WDDM_NODE_COUNT_MAX]; // valid DMA never dispatched; cannot retire in software
    BOOLEAN RejectedPending[BC250_WDDM_NODE_COUNT_MAX];
    UINT RejectedFence[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN WatchdogFaulted[BC250_WDDM_NODE_COUNT_MAX]; // sticky until adapter state is rebuilt
    volatile LONG CompletionPending[BC250_WDDM_NODE_COUNT_MAX];    // set by the submit, cleared by the DPC
    // A completion report that did not reach dxgkrnl must not advance LastReportedFence: that value is what a
    // later preemption report hands back as "the fence you were told about", so advancing it there would name a
    // fence dxgkrnl never saw completed. The pending flag goes back instead and the pass runs again, at most
    // BC250_WDDM_REPORT_RETRY_MAX times a node, so a callback that keeps failing cannot spin this DPC for ever.
    volatile LONG CompletionRetries[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG CompletionsDropped[BC250_WDDM_NODE_COUNT_MAX];
    // The preemption ack is not retried: its locked part has already released the preempted paging ownership,
    // and running that release twice is a worse failure than the lost ack, which the watchdog still sees. It is
    // counted and logged, so "the scheduler waits for a preemption that never came" has a line of its own.
    volatile LONG PreemptionReportsLost;
    BC250_LOG_RATE PreemptQueuedRate[BC250_WDDM_NODE_COUNT_MAX]; // under Lock: per-node rate limit for queued lines
    BC250_LOG_RATE PreemptReportRate[BC250_WDDM_NODE_COUNT_MAX]; // under Lock: per-node rate limit in WddmPublishReports
    volatile LONG LastCompletedFence;   // the fence of the newest completion report on EITHER node, for the two log
                                         // lines that print it (summary, stop; tools/runcompare reads the stop line).
                                         // Diagnostics only: fence ids are per node, so this is never a bound for
                                         // one node's fences. "The last completed fence ID" dxgkrnl checks against
                                         // is per node: LastReportedFence[node] (hang-recovery.md, 0.7.216.16)
    UINT NodeCount;                     // 1 with EnablePagingNode closed, 2 open, 3 with node 2 too; WddmStart
    // M15.12 (docs/archive/design/hang-recovery.md): the hang-recovery switch, read once. 0 = refusal
    // (ResetEngine refuses, ResetFromTimeout fails, 0x116). 1 or absent = a node-0 soft
    // recovery (kill the hung job's VMID waves, wait for the fence). Start-latched like EnablePagingNode.
    BOOLEAN HangRecoveryMode;
    BOOLEAN HangRecoveryWaves;          // independent start-latched diagnostic capture; absent = on
    // The per-queue resets this device has (queue_reset_caps.h, BC250_QRESET_CAP_*), from its PCI id at WDDM start.
    // 0 for a device the table does not know: stage 2 and the queue resets of ResetFromTimeout do not run there.
    ULONG QueueResetCaps;
    ULONG ApertureNonLocalBudgetGroup; // 1 = split (BC-250 default), 0 = unified UMA (PS5 default)
    volatile LONG SoftRecoveries;      // ResetEngine soft recoveries that drained the ring (reported as aborted)
    // TDR recovery S1 (adapter_reset.h). AdapterRecovery is BC250_ADAPTER_RECOVERY_*,
    // start-latched from AdapterRecoveryMode. AdapterResetWindow is 1 from a successful DxgkDdiResetFromTimeout to
    // its DxgkDdiRestartFromTimeout; written under Lock, read without it by the window diagnostics. What dxgkrnl
    // does in that window is not measured on this part, so it is counted: DDI calls (WindowDdiCalls) and, per
    // render node, the submissions that the closed node held back (WindowSubmits, WindowNonEmpty, WindowFence:
    // the newest of them). Under Lock, except the interlocked counters.
    ULONG AdapterRecovery;
    volatile LONG AdapterResetWindow;
    volatile LONG AdapterResets;        // ResetFromTimeout calls that returned success
    volatile LONG AdapterRefusals;      // ResetFromTimeout calls that S1 refused (the 0x116 path)
    volatile LONG AdapterRestarts;      // RestartFromTimeout calls that reopened the render nodes after a success
    volatile LONG WindowDdiCalls;
    volatile LONG PagingEvictionNotices; // BuildPagingBuffer TRANSFER of size 0 (eviction after a reset)
    ULONG WindowSubmits[BC250_WDDM_NODE_COUNT_MAX];
    ULONG WindowNonEmpty[BC250_WDDM_NODE_COUNT_MAX];
    ULONG WindowFence[BC250_WDDM_NODE_COUNT_MAX];

    // Preemption goes through the same DPC, and after the completion, so that the fence it reports as last
    // completed is the one the completion just published rather than the one before it. Per node, same reason
    // as the completion pair above.
    volatile LONG PreemptionFence[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PreemptionNode[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PreemptionPending[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN ReportActive;
    BOOLEAN ReportAgain;
    KDPC ReportDpc;

    // ADR 0008 stage D: node 1's own hardware channel, parallel to stage
    // C's node-0 one below and never touching it - the two nodes fail independently, on their own hardware.
    BC250_PAGING_JOB* PagingHead;
    BC250_PAGING_JOB* PagingTail;
    ULONGLONG PagingDeadline;
    BOOLEAN PagingHwPending;
    ULONG PagingHwSeq;                  // gfx.c's PagingSubmitSeq of the submission in flight
    UINT PagingHwFence;
    KTIMER PagingSubmitTimer;
    KDPC PagingSubmitDpc;
    KTIMER PagingDrainTimer;            // KMD172: the drain's quota requeue (WddmRequeuePagingDrain)
    KDPC PagingDrainDpc;
    volatile LONG PagingQueueBorrowed;
    volatile LONG PagingHwSubmitted;
    volatile LONG PagingHwCompleted;
    volatile LONG PagingHwTimeouts;
    volatile LONG PagingHwRefused;
    // BuildPagingBuffer's own counters (design note section 7): built vs. answered inertly, by reason.
    volatile LONG PagingTransfersBuilt;
    volatile LONG PagingFillsBuilt;
    volatile LONG PagingFlushesBuilt;
    volatile LONG PagingUpdatesBuilt;
    volatile LONG PagingMapsBuilt;
    volatile LONG PagingUnmapsBuilt;
    volatile LONG64 PagingBytesMoved;
    // Memory manager stage 1d (0.7.216.8): the halves PagingXferBytes does not carry. Fill bytes (FILL and
    // VIRTUAL_FILL; PagingBytesMoved sums them with the transfers) and aperture pages mapped and unmapped, so
    // two summaries give a session's paging volume without the journal ring and its loss.
    volatile LONG64 PagingFillBytes;
    volatile LONG64 PagingMapPages;
    volatile LONG64 PagingUnmapPages;
    // KMD183: built transfers by kind and direction, count and bytes, indexed by BC250_WDDM_XFER (trial 211 could
    // not tell evictions to system memory from restores without the journal, which wrapped).
    volatile LONG PagingXferCount[BC250WddmXferKinds];
    volatile LONG64 PagingXferBytes[BC250WddmXferKinds];
    volatile LONG PagingInsufficientBuffer;
    volatile LONG PagingUnsupported[BC250PagingNotContiguous + 1]; // indexed by BC250_WDDM_PAGING_UNSUPPORTED
    // BD-235: builds whose status the DDI does not permit (never reported to the OS as success), and page table
    // updates or TLB flushes whose builder failed (each of them goes to the OS as that failure; a failure with a
    // BC250_WDDM_PAGING_UNSUPPORTED reason is also counted in PagingUnsupported).
    volatile LONG PagingContractRefusals;
    volatile LONG PagingContractLastStatus, PagingContractLastOperation;
    volatile LONG PagingInnerFailures;
    // Per-buffer private data owns commands; these counters track node routing only.
    volatile LONG PagingVirtualSubmits[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PagingVirtualUnmapped;
    volatile LONG64 PagingDmaVaBuilds, PagingDmaZeroVaBuilds;
    volatile LONG PagingDmaVaObserved, PagingDmaVaMatched;
    ULONGLONG PagingDmaLastVa, PagingDmaLastRoot, PagingDmaLastPa, PagingDmaLastCpu;
    BOOLEAN NativePteCopies;
    volatile LONG64 PagingNativePtes;
    volatile LONG64 PagingNativeTransfers, PagingNativeFills, PagingNativeBytes, PagingDmaGapProofs;

    // Stage C: a DMA buffer with bytes in it goes down the ring of its node (gfx.c, one in flight at most) and its
    // fence is reported when the hardware's arrives - from the IH DPC, from the submit itself if the interrupt won
    // the race, or from the node's timer. The two rings of the IB nodes, both as BC250_WDDM_RING above.
    //
    // Everything that belongs to node 0 alone follows them: the diagnostic watchdog and its numbers. Node 2 has no
    // watchdog at all; its Timer only polls the fence while a job is at the head, so that a lost end-of-pipe
    // interrupt cannot leave a finished job unreported.
    BC250_WDDM_RING Gfx;
    BC250_WDDM_RING Compute;
    ULONG HwSeq;                        // gfx.c's sequence number of the submission in flight
    UINT HwFence;
    UINT HwNode;
    // BD-114, latched at WddmStart and read everywhere the watchdog's budget is needed. SubmitBudgetMs is the
    // budget of one head job, SubmitTickMs how often the DPC looks for progress inside it, SubmitWatchdog the
    // staleness window of node 0 (under Lock, like the queue it watches).
    ULONG SubmitBudgetMs;
    ULONG SubmitTickMs;
    BOOLEAN PagingDiagnosticTaken;     // reset for each node-1 hardware head
    BC250_SUBMIT_WATCHDOG SubmitWatchdog;
    volatile LONG SubmitRearms;         // timer rearms, independent of activity observations
    volatile LONG SubmitActivityChanges;
    volatile LONG SubmitPrimes;
    volatile LONG SubmitGapResets;
    volatile LONG SubmitChecks;         // checks the DPC made at all
    volatile LONG SubmitHeadMaxMs;      // sampled software-head age high water, not GPU execution time
    volatile LONG SubmitQueueMaxMs;     // the longest a job waited in the queue before it became the head
    volatile LONG HwTimeouts;
    volatile LONG ComputePolls;         // node 2's poll timer, the only counter of node 2 that node 0 has not got
    // M8: contract blobs (umd_blob.c). Alloc refusals and submits that did not reach the ring are counted
    // separately from the GDI path, so a desktop present cannot spend the evidence.
    volatile LONG UmdAllocs;
    volatile LONG UmdAllocRefused;
    volatile LONG UmdOpenRefused;          // BD-205: OpenAllocation of a BC2A blob that does not parse (call failed)
    // Cross-adapter tier 1 (cross_adapter.h): the DescribeAllocation answers by route. dxgkrnl describes a BC2A
    // allocation only when it is cross-adapter, so buffer is the count of cross-adapter allocations of this start
    // (0 on a desktop and in games), and refused the ones of more than 4 GiB - 1 bytes.
    volatile LONG DescribeSurface;
    volatile LONG DescribeBuffer;
    volatile LONG DescribeRefused;
    // Memory manager stage 1c (0.7.216.8): EnableSharedResidency, latched at WddmStart, and the UMD
    // allocations by the segment sets they got (umd_blob.c UmdBlobPlacement): local or aperture alone, or
    // local first with the aperture as VidMm's demotion target.
    BOOLEAN SharedResidency;
    volatile LONG UmdAllocsLocalOnly;
    volatile LONG UmdAllocsShared;
    volatile LONG UmdAllocsAperture;
    // 64 KiB sizes (Device->SystemSizes64K): the UMD allocations of 64 KiB or more that may live in the aperture,
    // how many of them grew and by how many bytes in all, and how many had their alignment raised. Only a grown
    // one has a VidMm size that is not the size its creator asked for.
    volatile LONG UmdAllocs64K, UmdAllocs64KGrown, UmdAllocs64KAligned;
    volatile LONG64 UmdAllocs64KGrownBytes;
    // VIRTUAL_FILL and VIRTUAL_TRANSFER calls that the native SDMA path did not take and that went to the page by
    // page path (WddmBuildVirtualFill, WddmBuildCapturedVirtualTransfer), the bytes those calls moved, and the
    // calls whose range was outside the bound of their allocation (WddmNativeAllocation), which is one reason for
    // the first two. The page by page path maps each host page through the two-page GART window, with a window
    // update and a packet for each page (gfx.c PagingEmit), where the native path moves up to 4 MiB in one packet.
    // A run in which every fill and transfer is native has 0 in all four; its speed against the native path is
    // not measured.
    volatile LONG64 PagingPerPageFillCalls, PagingPerPageTransferCalls, PagingPerPageBytes, PagingOutsideBound;
    // BD-210: the UMD allocations created without a CPU view (UmdBlobAllocCpuVisible 0), and the bytes
    // created on each side. Created, not live: the summary says how much a session asked for of each.
    volatile LONG UmdAllocsGpuOnly;
    volatile LONG64 UmdGpuOnlyBytes;
    volatile LONG64 UmdCpuVisibleBytes;
    // BD-210 G1 and BD-352: CpuVisibleOnDemand for the UMD and the type-0 LB7A allocations (GuardCpuVisibleOnDemand,
    // latched at WddmStart, cpu_view_policy.h), and the CPU-visible allocations created with it, a part of the
    // cpu-visible counts.
    BOOLEAN CpuVisibleOnDemand;
    volatile LONG UmdAllocsOnDemand;
    volatile LONG64 UmdOnDemandBytes;
    volatile LONG Lb7aAllocsOnDemand;
    volatile LONG64 Lb7aOnDemandBytes;
    // BD-210: cumulative type-0 create-step counters, separate from BC2A and standard GDI types.
    volatile LONG Lb7aAllocs, Lb7aAllocsGpuOnly, Lb7aNoCpuAccess;
    volatile LONG64 Lb7aGpuOnlyBytes, Lb7aCpuVisibleBytes;
    volatile LONG UmdContexts;
    volatile LONG ContextsLogged;       // KMD193: the capped "context %p pid ..." identity line, every kind
    volatile LONG FaultSnapshots;       // KMD193: HARDWARE FENCE TIMEOUT register snapshots taken
    volatile LONG UmdSubmitHw;
    volatile LONG UmdSubmitSoft;
    BOOLEAN TraceUmdProbes;             // diagnostic reads only; no synchronization policy
    volatile LONG UmdProfileCalls;
    volatile LONG UmdProbeCalls;
    volatile LONG64 UmdSubmitTicks;     // QPC elapsed time inside WddmSubmitUmd, including waits
    volatile LONG64 UmdProbeTicks;      // subset spent reading/logging IB and shader contents
    LARGE_INTEGER UmdProfileFrequency;
    // KMD196: the cost of a submission the gfx ring would not take at once, so that one lab session can price
    // the spin-then-event wait against the 1 ms sleep it replaced. Held time is wall clock from the first
    // refusal to the submit that succeeded or to the refusal that gave up - the GFX pipe is idle for part of
    // it, which is what sessions 313/314 measured as 2.9-4.0 ms a frame. The three wake sources are counted
    // apart on purpose: Spins says the bounded spin was enough, Event says a retirement reached a real wait,
    // and a Timeout share that is not small means end-of-pipe interrupts are being missed - a correctness
    // signal, not a slow wake.
    volatile LONG SubmitHolds;          // submissions held at least once (node 0, UMD and GPU Present together)
    volatile LONG64 SubmitHeldUs;       // sum of their held times, microseconds from QPC
    volatile LONG64 SubmitHeldMaxUs;    // the longest single hold
    volatile LONG64 SubmitHoldSpins;    // phase 1 stalls over all holds
    volatile LONG SubmitHoldSpinOnly;   // of SubmitHolds, those the spin resolved without any wait
    volatile LONG64 SubmitHoldEventWakes;
    volatile LONG64 SubmitHoldTimeoutWakes;
    volatile LONG SubmitHeldHistogram[BC250_WDDM_HOLD_BUCKETS];  // held time by bucket, g_WddmHoldBucketNames

    // C48/C49 (ring_gap.h), always on, no gate: how long each node's ring stood idle, and how much of that idle
    // ended at a display VSync. Sessions 418-420 needed a 3 GB xperf dump per session to read this; here it costs
    // two QueryPerformanceCounter reads per packet boundary (about 374 a second at the 187 completions a second
    // session 418 measured) and four lines a node in the summary. Written under Lock, where both edges already
    // are, so the gap of a node is never half updated. The VSync time is adapter-wide (one display, one OTG) and
    // is kept interlocked instead, because the VSync path does not hold Lock. The two stamp counters say which
    // grid it came from: a hardware vblank or the 16 ms software timer, which are different phase grids, so an
    // idle-desktop baseline and a game window must not be read against each other without checking them.
    BC250_RING_GAP RingGap[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG64 RingGapLastVsyncQpc;
    volatile LONG RingGapVsyncStampsHw;     // vblank times taken from DcnVsyncInterrupt's acknowledged vblank
    volatile LONG RingGapVsyncStampsTimer;  // vblank times taken from the software timer tick
    LARGE_INTEGER RingGapFrequency;     // read once in WddmStart, with the counter
    // C50 (notify_pairing.h): the report and the DPC-level notification dxgkrnl waits for. With NotifyDpcInReport
    // closed the pairing waits for the next dxgkrnl DPC, a 12 to 20 us hop at 187 completions a second (0.03 to
    // 0.05 ms of a 70 Hz frame); with it open the report pass makes the call itself, which is what the DDI text
    // asks for, and the otherwise empty dxgkrnl DPC is not asked for at all. The counters price both shapes in the
    // same run. The 8 ms VSync-ended stalls are NOT this (C48 died on its own clause 1): notify_pairing.h says so
    // at the top, next to the evidence.
    BOOLEAN NotifyDpcInReport;
    BC250_NOTIFY_PAIRING NotifyPairing;
    // Two DPCs can reach DxgkCbNotifyDpc once the report pass makes the call itself: ours and dxgkrnl's device
    // DPC, on two processors. Nothing in the DDI text describes that call as re-entrant across processors, so one
    // of them makes it and the other hands its work to DxgkCbQueueDpc - which is exactly the shape the gate-closed
    // driver always had, so a contended notification is never a lost one.
    volatile LONG NotifyDpcBusy;

    KTIMER VSyncTimer;
    KDPC VSyncDpc;
    BOOLEAN VSyncArmed;                 // the timer is running (a source is visible)
    volatile LONG VSyncEnabled;         // ControlInterrupt/ControlInterrupt2 turned CRTC_VSYNC on (0/1, atomic)
    D3DDDI_VIDEO_PRESENT_TARGET_ID VSyncTargetId;
    volatile LONG VSyncTicks;           // timer ticks, whether or not anybody was listening
    volatile LONG VSyncReports;         // of those, the ones reported to dxgkrnl as DXGK_INTERRUPT_CRTC_VSYNC
    volatile LONG VSyncOwedWhileDisabled; // BD-439: vblanks that drained an owed flip while VSyncEnabled was 0
    LARGE_INTEGER VSyncLast;            // the performance counter at the last tick, for GetScanLine's phase
    LARGE_INTEGER VSyncFrequency;

    ULONG SourceCount;                                  // active video present sources (0..BC250_SCANOUT_SOURCES)
    BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES]; // by VidPnSourceId

    // E20 (ADR 0011): the diagnostic CPU blit of a Blt present into the firmware framebuffer, behind EnablePresentBlit.
    volatile LONG GdiSurfaceTypesLogged;       // first size/fill request per GDI type, bounded to20 lines
    BC250_STDALLOC_COUNTERS StdAlloc;          // BD-060: standard allocation requests/answers, LB7A create/open
    ULONG OsBuildNumber;                     // BD-135: standard-shadow placement on 24H2 and later
    BOOLEAN BlitGate;
    ULONGLONG PresentPacketCookie;           // per-adapter kernel cookie authenticating driver-built E26P packets
    BOOLEAN HandleIdentityProbe;
    volatile LONG HandleIdentityProbeCalls[2]; // at most16 non-BC2A and16 BC2A opens per start
    BOOLEAN GpuPresentGate; // EnableGpuPresentBlit: producer/consumer gate, no interop cap implied (interop.c)
    BOOLEAN CddDwmInterop; // EnableCddDwmInterop: DRIVERCAPS interop cap; both default on since 0.7.181, start-latched
    volatile LONG64 GpuPresentCalls, GpuPresentRecords, GpuPresentRotates, GpuPresentRefused;
    volatile LONG64 GpuPresentSubmits, GpuPresentSubmitRejected, GpuPresentSubmitFailed;
    volatile LONG64 GpuPresentStatuses[4]; // invalid parameter/handle/color/other failures
    volatile LONG64 GpuPresentSnapshotRefusals[Bc250SnapshotRefusalCount]; // BD-065, by first failing check
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    volatile LONG64 GpuPresentParameterRefusals[Bc250GpuPresentStepCount]; // by the check of WddmBuildGpuPresent that returned
#endif
    volatile LONG64 GpuPresentScaled, GpuPresentClipped; // built Presents whose DstRect differs from SrcRect in size or leaves the surface
    volatile LONG64 PresentObservationCalls;
    BC250_PRESENT_OBSERVATION PresentObservations[BC250_PRESENT_OBSERVATIONS];
    volatile LONG64 DriverCapsInteropReturned[2]; // successful replies, not registry state
    volatile LONG64 DriverCapsFirstTime[2], DriverCapsLastTime[2]; // interrupt time, 100 ns
    // BD-324: the first successful DRIVERCAPS reply, for the summary. The log ring keeps the first 256 lines of a
    // start and wraps after them; the reply line comes at about line 285, so a busy start can lose it. Kept: 0 none,
    // 1 the first reply writes the fields, 2 the fields are complete (the summary reads them only then).
    volatile LONG DriverCapsKept;
    ULONG DriverCapsKeptSize, DriverCapsKeptVersion, DriverCapsKeptSched, DriverCapsKeptMm, DriverCapsKeptFlip;
    ULONG DriverCapsKeptSlots, DriverCapsKeptPlanes;
    char DriverCapsKeptSource;              // the first letter of the level source (d default, s state, c clamp)
    UCHAR DriverCapsKeptFlags;              // 1 per-engine TDR, 2 direct flip, 4 smooth rotation, 8 multiplane overlay

    volatile LONG Blits;                        // presents copied
    volatile LONG BlitSkips;                    // presents that named no usable source (reason in the log)
    volatile LONG BlitTranslations;             // sources whose complete page range translated contiguously
    // 2026-09-22 (ADR 0011 consequences, facts M100): of Blits, the breakdown by destination. BlitsToFlip +
    // BlitsToFirmware == Blits always; BlitsMapFailed is the subset of BlitsToFirmware that landed there only
    // because the flip surface would not map (a fallback, never a skip - see WddmPresentBlit).
    volatile LONG BlitsToFlip;                  // copied to the surface the scanout has actually flipped to
    volatile LONG BlitsToFirmware;              // copied to the POST framebuffer (flip not live, or the fallback below)
    volatile LONG BlitsMapFailed;                // of BlitsToFirmware, a fallback because DcnScanoutMapping refused
    volatile LONG BlitRowsLast;                 // rows the last blit actually copied; 0 with BlitsToFlip climbing was M115
    volatile LONG BlitRowsMax;                  // the most rows any one blit copied; 1200 would be a full frame
    volatile LONG BlitSeeds;                    // flip targets that got one copy of the firmware framebuffer (M116)
    volatile LONG BlitReadingLast;              // which present-list slot the last blit took (1 entry 0, 2 the 24-byte misread, 3 entry 1)
    volatile LONG BlitWidthLast;
    volatile LONG BlitHeightLast;
    volatile LONG BlitPitchLast;
    volatile LONG BlitSubRectsLast;
    volatile LONGLONG BlitSourceLast;           // system physical of the last blit source, 0 if none translated
    volatile LONG Flips;                        // SetVidPnSourceAddress calls that changed the scanout address
    volatile LONG FlipsAboveDispatch;           // of all SetVidPnSourceAddress calls, those that arrived at DIRQL
    volatile LONG ImmediatePromotions;          // BD-170: a pending flip reprogrammed for an immediate request
    volatile LONG DmaFlipsRefused;              // BD-170: Present calls for a flip with a DMA buffer, refused
    // Admission refusals remain failures, including independent immediate flips.
    // Counters distinguish immediate and next-VSync exclusive requests.
    volatile LONG ExclusiveRefused;
    volatile LONG ExclusiveFailed;
    // BD-170 r7, the flip state machine (flip_state.h, docs/design/vidpn-flip.md section 7.2). Every field of this
    // block is written inside L, except the atomic WriterRecovery request. L is the interrupt lock of message 0: the flip transaction (WddmFlipLocked), the writer
    // sections (WddmPrimaryExclusiveBegin, WddmWriterResume, WddmPrimaryExclusiveEnd,
    // WddmFlipFlushed), E5 (WddmFlipFault) and WddmNotifyRoutine. The summary and the E5 DPC read them without L.
    // Desired is the published primary of the source (Source above).
    volatile LONG WriterBusy;           // hardware flips refused while a long writer owns the pipe
    volatile LONG WriterBusyByKind[BC250_WRITER_KINDS];
    // BD-195: every FALSE of WddmPrimaryExclusiveBegin, by writer kind, and the last one's kind, site
    // (BC250_WRITER_REFUSED_*), answer and status. Written outside L: diagnostics, read without L by the summary.
    volatile LONG WriterRefused;
    volatile LONG WriterRefusedByKind[BC250_WRITER_KINDS];
    ULONG WriterRefusedKind, WriterRefusedSite, WriterRefusedAnswer;
    NTSTATUS WriterRefusedStatus;
    volatile LONG WriterBridgePrograms, WriterBridgeRetired, WriterBridgeFailures;
    volatile LONG WriterRecovery;       // queued section failure; consumed only inside L
    volatile LONG OwedRetired;          // owed flips that End could not program and a software report completed
    volatile LONG Faulting;            // E5 was entered on this start (F0); this block is freed at the stop
    ULONG FaultCode;                    // the first fault's BC250_FLIP_FAULT_* code
    UINT FaultNode;                     // and its node ordinal
    NTSTATUS FaultBlank;                // DcnFaultBlank's status
    volatile LONG FaultNotify;          // 1: the E5 DPC owes the DMA_PAGE_FAULTED notification
    volatile LONG FaultDrain;           // the E5 DPC's drain record, BC250_FLIP_DRAIN_*
    volatile LONG FaultDrainReads;      // and its reads of HUBP0_DCHUBP_CNTL
    // Counts. Edges: each request by its edge (BC250_FLIP_EDGE_*). Results: the requests edge E programmed, by
    // Bc250FlipResult. Faults: E5 entries, a repeat in FAULTING included. Notified and NotifyFailed: the
    // DMA_PAGE_FAULTED notifications made and those that could not be made. WriterFaulting: Begin refused in
    // FAULTING. WriterHigh: a writer section refused above DISPATCH_LEVEL.
    // WriterSyncFailed and LowSyncFailed: DxgkCbSynchronizeExecution failed for a writer section or for the flip
    // DDI's low entry. Deposits by Resume, End's programs, End's refusals (OwedInvalidated), the reports that carried
    // an owed Desired or an owed RetireAddress, the D3 flushes and the destroy restores whose Begin was refused.
    volatile LONG FlipEdges[BC250_FLIP_EDGES];
    volatile LONG FlipResults[BC250_FLIP_RESULTS];
    volatile LONG FlipFaults;
    volatile LONG FaultNotified;
    volatile LONG FaultNotifyFailed;
    volatile LONG WriterFaulting;
    volatile LONG WriterHigh;
    volatile LONG WriterSyncFailed;
    volatile LONG LowSyncFailed;
    volatile LONG DepositsResumed;
    volatile LONG EndPrograms;
    volatile LONG OwedInvalidated;
    volatile LONG OwedReported;
    volatile LONG FlipFlushes;
    volatile LONG DestroyUnsynchronized;
    volatile LONG FlipLockedMaxUs;      // the longest flip transaction inside L, programming and E5 included
    // W-u: the active writer's BC250_WRITER_* (Begin), the deposits' records and the longest time from a W-u deposit
    // to its writer's End. FlipEdges[BC250_FLIP_EDGE_DEPOSIT_UNPROVEN] counts them.
    volatile LONG WuRecordNext;
    volatile LONG WuToEndMaxUs;
    BC250_WDDM_WU_RECORD WuRecords[BC250_WDDM_WU_RECORDS];
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // BD-170 r6, lab flavour only (WddmWitness): per immediate request that edge E programmed, the disagreements of
    // the shipping decision Q with the witnesses E and R read after it. ReadFailed: the witness reads failed. Stale: the
    // event clear before the programming failed, so E is not compared. Qe, Qr, Er: Q against E, Q against R (low word
    // first), E against R. Order: R low word first against R high word first. The first BC250_WDDM_WITNESS_RECORDS
    // requests with any of these are kept, later ones counted (WitnessLost); WitnessLast is the last request whatever
    // it showed.
    volatile LONG WitnessRequests, WitnessReadFailed, WitnessStale, WitnessQe, WitnessQr, WitnessEr, WitnessOrder;
    volatile LONG WitnessLost, WitnessKept;
    BC250_WDDM_WITNESS_RECORD WitnessRecords[BC250_WDDM_WITNESS_RECORDS];
    BC250_WDDM_WITNESS_RECORD WitnessLast;
#endif
    // BD-170: the CRTC_VSYNC switch of ControlInterrupt. Calls, On and Off count the calls. The last
    // BC250_WDDM_VSYNC_CONTROL_EVENTS calls are kept, with their time and the address owed then.
    volatile LONG VSyncControlCalls;
    volatile LONG VSyncControlOn;
    volatile LONG VSyncControlOff;
    BC250_WDDM_VSYNC_CONTROL VSyncControl[BC250_WDDM_VSYNC_CONTROL_EVENTS];
    // M15.14. ScanoutFlips is the measurement the lab trial reads: of the flips above, those whose
    // allocation was an application's own scan-out surface rather than dxgkrnl's shared primary.
    // ScanoutAdmits counts every candidate by Bc250ScanoutAdmit's answer, so a trial that sees no
    // scan-out flip says which clause refused it instead of only that nothing happened.
    // ScanoutFlips counts only the flips the display hardware was actually programmed with, so a run
    // with the flip gate closed (EnableVidPnFlip, mmio.c) reports zero rather than one per present.
    volatile LONG ScanoutFlips;
    volatile LONG ScanoutRequests;              // candidates whose creator had asked for scan-out
    volatile LONG ScanoutAdmits[BC250_SCANOUT_STATUSES];
    volatile LONG ScanoutNotes;                 // guard-log budget of the scan-out flip lines, its own
    volatile LONG ScanoutTeardowns;             // and of the teardown lines, which a flip must not crowd out
    // M15.14 increment 2. ScanoutRequests is a SetVidPnSourceAddress-time counter, so a zero there cannot
    // tell "user mode never marked its buffers" from "the request never reached this DDI". This is the
    // create-time answer: every type-0 allocation this driver placed, by the resource record it arrived
    // with and by whether that record asked for scan-out ([...][0] asked, [...][1] did not).
    //   The record kind is the first index because the one input of the handshake that no document
    // establishes is what record the compositor's own output primaries carry, and a standard primary
    // (D3DKMDT_STANDARDALLOCATION_PRIMARY) carries none at all: it reaches CreateAllocation as a 32-byte
    // LB7A blob with no resource private data, so a counter kept only for records with the PRIMARY bit
    // would be silent for exactly the surface DWM flips today. BC250_WDDM_RECORD_NONE is therefore a
    // bucket of its own, and ScanoutCreatePrimaries says how many of all of them did carry PRIMARY.
    volatile LONG ScanoutCreates[BC250_WDDM_RECORD_KINDS][2];
    volatile LONG ScanoutCreatePrimaries;       // of those, the records that carried the PRIMARY bit
    volatile LONG ScanoutCreateResources;       // and those created as part of a resource group (hResource)
    volatile LONG ScanoutCreateNotes;           // the create-time lines' own guard-log budget
    // DXGK_SETVIDPNSOURCEADDRESS_FLAGS of every address call this DDI accepted, per bit:
    // [0] ModeChange, [1] FlipImmediate, [2] SharedPrimaryTransition, [3] IndependentFlipExclusive.
    // The last two are the kernel-side witness that the OS really entered DirectFlip and then independent
    // flip; they are counted for every accepted call, admitted or refused, because the flags describe the
    // video present source's mode and not the allocation, and because a refusal that arrives after the OS
    // has taken a SharedPrimaryTransition is the one shape that blanks the screen.
    //   Counted by reading the bitfields, never a transcribed mask: the trailing comments of
    // DXGK_SETVIDPNSOURCEADDRESS_FLAGS in d3dkmddi.h give 0x00000010 for both FlipStereoTemporaryMono and
    // FlipStereoPreferRight and are shifted by one bit from there on (Reserved:23 after nine named bits
    // fixes the real layout at SharedPrimaryTransition 0x40 and IndependentFlipExclusive 0x80), so a
    // number copied out of those comments would make a run that did enter independent flip report that it
    // never did. The raw Flags.Value goes into the scan-out flip line for the same reason.
    // They are observed and never obeyed: refusing a flip for a flag is the hazard, because the OS does
    // not fall back to composition seamlessly after a SharedPrimaryTransition.
    volatile LONG ScanoutFlipFlags[4];
    // M15.14 (0.7.216.20): the scan-out flips the hardware was written with, by the plane format of the surface
    // (plane_format.h order: [0] unused, argb8888, abgr8888, abgr2101010). A run that scans out a game's
    // R8G8B8A8 chain shows it here, apart from the compositor's B8G8R8A8 flips.
    volatile LONG ScanoutFlipsByFormat[BC250_PLANE_FORMATS];
    volatile LONG RedirectedPresents;           // DxgkDdiPresent calls carrying Flags.RedirectedFlip
    volatile LONG RotatedPresentsRefused;       // BD-247: Blt presents carrying Flags.Rotate, all refused
    volatile LONG ScanoutCapsLogged;            // BD-247: the trailer flags of the last logged query, plus 1 (0: none)
    // The operator's switch for the handshake, read once at WddmStart (EnableDirectFlipHandshake, absent
    // = on from 0.7.213, and 0 is its bisect switch) and ANDed with ScanoutAdmitGate. It is published to the compositor's user-mode driver in the
    // bc250_scanout_caps trailer and nowhere else: the kernel driver's own admission does not read it, so
    // a closed switch can never leave the shell agreeing to a flip this driver would refuse.
    BOOLEAN DirectFlipHandshake;
    // The operator's switch for M15.14, read once at WddmStart (EnableScanoutAdmit, absent = on). Closed, a
    // candidate that asks for scan-out is refused with BC250_SCANOUT_GATED and every other candidate keeps the
    // four checks it had in 0.7.205.1, so this start behaves as that revision did. It exists because the b18
    // train carries three changes at once and a lab failure must be attributable to one of them without a
    // rebuild (scratch/train/TRAIN-b18.md rule 4).
    BOOLEAN ScanoutAdmitGate;
    // HLK gap G1, kernel-mode GDI hardware acceleration (docs/design/gdi-hw-accel.md). The gate is
    // EnableGdiHwAccel, read once at WddmStart; GdiHwAccel is that gate AND a translator that can
    // perform every operation the OS may then send, which is what the capability bit promises.
    // DxgkDdiRenderGdi cannot report anything (its return table bugchecks on any status but
    // STATUS_SUCCESS), so these counters are the only account of what it did:
    //   Calls/Commands/Items/Dwords  work done: calls, commands walked, sub-rectangles emitted, dwords
    //   Refused[]                    by bc250_gdi_refusal, the admission's own classes
    //   RefusedCall                  a call whose arguments were not translatable at all
    //   Malformed                    a CommandSize the command buffer does not hold
    //   Outside                      a sub-rectangle array outside its own command
    //   Empty                        a command with no sub-rectangle, which paints nothing
    //   Overflow                     a command buffer that did not fit one DMA buffer: dropped work
    //   KernelWanted/Kernels[]       operations that need increment 2's compute kernels
    //   ColorFillRedFirst            the one case where the header and the page disagree about Color
    //   RenderKmCalls                calls of DxgkDdiRenderKm, which no context of this adapter expects
    BOOLEAN GdiHwAccelGate;
    BOOLEAN GdiHwAccel;
    volatile LONG64 GdiRenderCalls, GdiRenderCommands, GdiRenderItems, GdiRenderDwords;
    volatile LONG64 GdiRenderRefused[Bc250GdiRefusals];
    volatile LONG64 GdiRenderKernels[Bc250GdiKernels];
    volatile LONG64 GdiRenderRefusedCall, GdiRenderMalformed, GdiRenderOutside, GdiRenderEmpty;
    volatile LONG64 GdiRenderOverflow, GdiRenderItemRefused, GdiRenderColorFillRedFirst;
    volatile LONG64 GdiRenderKmCalls;
    // BD-306: same-surface BitBlt. SameSkip counts the identity copies that were dropped because they
    // change no pixel; SameOrdered counts the items whose source and destination blocks meet and that
    // were copied in bands (gdi_pixel.h, Bc250GdiBand*). SameReordered counts the commands whose
    // sub-rectangles had to be visited in another order than the given one (Bc250GdiSameSurfaceOrder),
    // SameUnordered the ones no order could make safe (a cycle) or that got no work space for the
    // order (no memory, or more than BC250_GDI_ORDER_LIMIT sub-rectangles, which is over 1 MB of
    // rectangles in one command): a nonzero SameUnordered can mean wrong pixels.
    volatile LONG64 GdiRenderSameSkip, GdiRenderSameOrdered;
    volatile LONG64 GdiRenderSameReordered, GdiRenderSameUnordered;
    // HLK gap G1: the batch capacity contract of gdi_batch.h. BatchRefused counts the calls whose
    // sub-rectangles could not all be guaranteed and that were therefore translated to an empty DMA
    // buffer; Fallback counts the items that gave up the per-row engine path for a dispatch. The two
    // peaks are statistics and are updated without a lock: a lost sample costs a smaller maximum,
    // which is why no decision reads them.
    volatile LONG64 GdiRenderBatchRefused, GdiRenderFallback;
    volatile LONG64 GdiRenderPeakSubRects, GdiRenderPeakDwords;
    // CapacityShort counts the calls whose command buffer was larger than the bound this adapter's
    // DMA buffers were sized for - the only way Begin's refusal can be reached at all. PeakCommandLength
    // is the largest CommandLength seen, which is what turns that bound into a measured number.
    volatile LONG64 GdiRenderCapacityShort, GdiRenderPeakCommandLength;
    // The sub-rectangles this adapter has dropped because a whole call could not be guaranteed.
    // Nonzero means pixels stayed stale, and it is the number the design page's limitation section
    // is read against.
    volatile LONG64 GdiRenderOmittedSubRects;
    // Raised past the bound by such a call, and read by the next CreateContext, so a context created
    // afterwards asks for a buffer that fits it. It cannot repair the call it happened on and it
    // cannot resize a context that already exists. Advisory: nothing refuses a call on it.
    volatile LONG GdiCmdBytesWanted;
    // Rule 3 of gdi_batch.h, and the self-checks of its scope. IbFull counts the calls that found
    // the DMA buffer already filled to the length one indirect buffer can carry, so they had no
    // room at all; IbOverflow counts the ones whose finished stream would have passed that length,
    // which the capacity makes unreachable and which is therefore the counter that says the bound
    // was computed wrongly; DmaShort counts the calls that were given the start of a buffer and
    // reported less space than this context asked dxgkrnl for, which DXGK_CONTEXTINFO says cannot
    // happen. AboveProducer counts the calls longer than the command buffer of the ordinary
    // producer, which is the input scope the design read, and ScopeRefused the drops inside that
    // scope - nonzero means an ordinary paint was dropped, whatever the cause, and it is not a
    // completeness witness while it is zero (docs/design/gdi-hw-accel.md, "What this capability
    // still does not complete").
    //   Every drop of a whole call goes through WddmGdiDropCall, so BatchRefused and
    // OmittedSubRects cover all of them: the five below are which of them it was.
    volatile LONG64 GdiRenderIbFull, GdiRenderIbOverflow, GdiRenderDmaShort;
    volatile LONG64 GdiRenderAboveProducer, GdiRenderScopeRefused;
    // Where a call lay in its DMA buffer (Bc250GdiDmaClaim). DmaAppend counts the calls that
    // continued inside a buffer an earlier call had written into, DmaUnknown the windows this
    // driver could not place in any buffer it holds and DmaFull the calls that found every slot
    // taken. The last two drop the call. DmaSmall counts the calls whose own window was too small
    // for the smallest batch, which is a capacity refusal and not a malformed input, and it drops
    // the call too. DmaLost counts a publication the claim could not make after a successful
    // translation: that call is dropped whole, its pointer does not move and its dwords are never
    // committed. DmaRaced counts the buffers a submission found with a call of ours still in
    // flight, which it leaves alone. DmaSubmitted counts the submissions that released a buffer of
    // this context, and DwordsCommitted the dwords actually handed to the submitter, which is what
    // GdiRenderDwords is read against: that one counts what the batch generated, this one what
    // left.
    volatile LONG64 GdiRenderDmaAppend, GdiRenderDmaSmall, GdiRenderDmaUnknown;
    volatile LONG64 GdiRenderDmaFull, GdiRenderDmaLost, GdiRenderDmaSubmitted;
    volatile LONG64 GdiRenderDmaRaced, GdiRenderDwordsCommitted;
    // BD-223: shared plane-0 implementation, with its own size. WddmScaledPlaneStart admits a lab selector with
    // the DirectFlip handshake and keeps release at 0 until hardware acceptance.
    ULONG ScaledPlane;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    volatile LONG PlaneChecks[BC250_PLANE_VERDICTS];   // CheckMultiPlaneOverlaySupport2 answers, by verdict
    volatile LONG PlaneChecksOff;                       // Check calls with bit 0 off: answered "not supported"
    volatile LONG PlaneSets, PlaneSetsScaled, PlaneSetsRefused, PlaneSetsUnapproved;
    volatile LONG PlaneNotes;                           // the log budget of both DDIs
    // The planes that DML approved, with their display plans, are dcn.c's (DcnPlaneCheck, DcnPlaneApproved).
#endif
    // Check3's scaled planes (WddmMpo3CheckScaled): the scaled-plane rule's answers by its verdict, and the approvals.
    volatile LONG Mpo3PlaneChecks[BC250_PLANE_VERDICTS];
    volatile LONG Mpo3ChecksScaled;
    volatile LONG Mpo3SetsScaled, Mpo3SetsUnapproved;
    // Plane 0 of the WDDM 2.1 MPO3 DDIs, both flavours. The counters: Check answers by verdict, flips handed to the
    // transaction, requests with no new surface (a disabled plane, or none), refusals before the transaction, flips the
    // transaction failed, next-VSync requests answered as immediate, the OVERLAY2 reports with and without a plane, and
    // PostMultiPlaneOverlayPresent calls. Mpo3Notes is the log budget of the three DDIs.
    volatile LONG Mpo3Checks[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3Flips, Mpo3Kept, Mpo3Empty, Mpo3Refused, Mpo3Failed, Mpo3Converted;
    volatile LONG Mpo3Reports, Mpo3ReportsEmpty, Mpo3PostPresents, Mpo3Notes;
    volatile LONG Mpo3Retries;          // flips refused while a writer owned the pipe, answered STATUS_RETRY
    // The frame time of the requests of the MPO3 DDI that the driver took (vrr_policy.h Bc250VrrFlipFrameTime): 0 the rate
    // of the mode, 1 one fixed time (the last one in Mpo3FrameTimeLast, in units of 100 ns), 2 the whole variable range.
    // Mpo3FrameTimeOwn counts the ones of 2 for which Windows gave no time. Mpo3NoTearing counts the flips among them that
    // must start as soon as possible, but only in the blank period (FlipImmediateNoTearing).
    volatile LONG Mpo3FrameTimes[3], Mpo3FrameTimeLast, Mpo3FrameTimeOwn, Mpo3NoTearing;
    // The plane rule's verdict for every enabled plane 0 the flip DDI was given, and the first plane with a verdict
    // other than ok (the flip programs the full surface anyway, Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3).
    volatile LONG Mpo3FlipVerdicts[BC250_MPO3_VERDICTS];
    volatile LONG Mpo3FlipOddTaken;
    BC250_MPO3_PLANE Mpo3FlipOdd;
    // Per-adapter first-call diagnostic counters (isolated per WDDM start, never shared across adapters).
    volatile LONG PagingOpSeen[32];
    volatile LONG SubmitNodeSeen[BC250_WDDM_NODE_COUNT_MAX];
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    volatile LONG LabRetiredOnce;
    volatile LONG64 LabGdiKernelSkips;
    volatile LONG64 LabGdiDispatchDrops;
    volatile LONG LabGdiSubmits;
#endif
} BC250_WDDM;

// The gate-closed starting value of wddm->NodeCount (WddmStart) and of the DXGK_DRIVERCAPS answer before
// EnablePagingNode is read: this build must report exactly one node until the gate says otherwise.
C_ASSERT(BC250_WDDM_NODE_COUNT == 1);
C_ASSERT(BC250_WDDM_NODE_COPY < BC250_WDDM_NODE_COUNT_MAX);

static BOOLEAN g_FullWddm;              // the gate, read once in DriverEntry

// TRUE once WddmStop has begun. Read under the lock, because the whole point of the flag is the ordering.
static BOOLEAN WddmStopping(_In_ BC250_WDDM* Wddm)
{
    BOOLEAN stopping;
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    stopping = Wddm->Stopping;
    KeReleaseSpinLock(&Wddm->Lock, irql);
    return stopping;
}

// ---- the gate --------------------------------------------------------------------------------------------------

BOOLEAN WddmGateOpen(void)
{
    // BD-185: DriverEntry runs before the state is Ready, so the one-shot consume (which writes 0 back for
    // value 1) fails here. Read the cached value that DriverStateInit captured, and defer the consume to
    // StartDevice where the state is Ready (WddmGateConsume, called after DriverStateActivateDevice).
    ULONG gate = DriverStateEntryFullWddm();

    g_FullWddm = (gate == 1 || gate == 2);
    GuardLog("gate: EnableFullWddm %u%s", gate, gate == 1 ? " (one shot: consumed at start)" : "");
    return g_FullWddm;
}

void WddmGateConsume(void)
{
    if (g_FullWddm)
        (void)GuardConsumeSetting(L"EnableFullWddm", 0);
}

// The table selected at DriverEntry is immutable for this driver load. PnP
// must inspect that selection without consuming the diagnostic gate again.
BOOLEAN WddmFullTableSelected(void)
{
    return g_FullWddm;
}

// ---- the log ---------------------------------------------------------------------------------------------------

// TRUE for the first BC250_WDDM_LOG_CALLS calls of this DDI, so that the caller may log. The count itself is
// interlocked and is taken at any IRQL; only the permission to log is withheld above DISPATCH_LEVEL, because the
// ring behind GuardLog needs a spin lock. One DDI in this table is annotated for that height
// (DxgkDdiSetVidPnSourceAddress, _IRQL_requires_max_(PROFILE_LEVEL - 1)), and it is counted there like any other.
#define BC250_WDDM_WINDOW_LOG_CALLS 64

static BOOLEAN WddmFirstCalls(_In_opt_ BC250_WDDM* Wddm, BC250_WDDM_DDI Ddi)
{
    LONG calls;

    if (Wddm == NULL) return FALSE;
    calls = InterlockedIncrement(&Wddm->Calls[Ddi]);
    if (calls == 1) InterlockedExchange(&Wddm->FirstSequence[Ddi], (LONG)GuardLogSequence());
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) return FALSE;
    // TDR recovery S1: every DDI between a successful ResetFromTimeout and its RestartFromTimeout, by name, for the
    // first BC250_WDDM_WINDOW_LOG_CALLS of them. BuildPagingBuffer logs its own line with the operation.
    if (Wddm->AdapterResetWindow && Ddi != WddmDdiRestartFromTimeout && Ddi != WddmDdiBuildPagingBuffer) {
        LONG n = InterlockedIncrement(&Wddm->WindowDdiCalls);
        if (Bc250LogFirst(n, BC250_WDDM_WINDOW_LOG_CALLS)) GuardLog("wddm: tdr window: DDI %s (window call %ld)", g_DdiNames[Ddi], n);
    }
    return Bc250LogFirst(calls, BC250_WDDM_LOG_CALLS);
}

// TRUE while QueryAdapterInfo is still in its first 64 calls, i.e. during adapter initialization. The lines that
// log what a query was answered (not only that it was asked) are behind this, so that a dxgkrnl that asks for
// the caps again at every power transition cannot push the start-up out of the ring's tail. It reads the
// counter WddmFirstCalls keeps and does not count itself. The count grows at the end of a query, so it is 0 in the
// first one; it is read without its sign, because it wraps.
static BOOLEAN WddmAnswersLogged(_In_ const BC250_DEVICE* Device)
{
    const BC250_WDDM* wddm = (const BC250_WDDM*)Device->Wddm;

    return wddm != NULL && (ULONG)wddm->Calls[WddmDdiQueryAdapterInfo] < 64;
}

// Count one argument value in a kind table. Lock-free, because it is called from DDIs that may run at
// DISPATCH_LEVEL and the summary that reads it never runs concurrently with a stop. A slot is claimed with one
// compare-exchange and never released; a value that finds no free slot is counted in the overflow instead of
// being dropped silently. Both callers pass a small enum, so the plus-one that marks a slot as taken cannot wrap.
static void WddmNoteKind(_Inout_updates_(BC250_WDDM_KINDS) BC250_WDDM_KIND* Table, ULONG Value,
                         _Inout_ volatile LONG* Overflow)
{
    const LONG stored = (LONG)(Value + 1);
    ULONG i;

    for (i = 0; i < BC250_WDDM_KINDS; i++)
    {
        LONG seen = Table[i].Value;
        if (seen == 0) seen = InterlockedCompareExchange(&Table[i].Value, stored, 0);
        if (seen == 0)
        {
            InterlockedExchange(&Table[i].FirstSequence, (LONG)GuardLogSequence());
            InterlockedIncrement(&Table[i].Count);
            return;
        }
        if (seen == stored) { InterlockedIncrement(&Table[i].Count); return; }
    }
    InterlockedIncrement(Overflow);
}

static BC250_WDDM* WddmOf(_In_ const HANDLE hAdapter)
{
    const BC250_DEVICE* device = (const BC250_DEVICE*)hAdapter;

    return (device != NULL) ? (BC250_WDDM*)device->Wddm : NULL;
}

// ---- objects ---------------------------------------------------------------------------------------------------

// Every object is on the adapter's list from the moment it exists, so that a process or a device that dxgkrnl
// never tears down is freed by the stop instead of leaked for the life of the boot. It is in the adapter's object
// index for exactly as long, which is what membership tests consult instead of walking the list.
// Captures stays caller-owned on refusal. On success, ownership moves before
// list publication, so StopDevice never sees a partly prepared reservation.
static BC250_WDDM_OBJECT* WddmNewObjectPrepared(_Inout_ BC250_DEVICE* Device, ULONG Magic,
    PAGING_CAPTURE_OWNER* Captures)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BC250_WDDM_OBJECT* object;
    KIRQL irql;

    if (wddm == NULL) return NULL;      // the start found no pool, or the stop has already run: create nothing
    object = (BC250_WDDM_OBJECT*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*object), BC250_WDDM_TAG);
    if (object == NULL) return NULL;
    object->Magic = Magic;
    object->Device = Device;
    if(Captures)object->Captures=*Captures;

    // The Stopping check and the insertion are one critical section: an object that got onto the list after the
    // stop had drained it would never be freed. The list and the index change together, and the serial is given
    // before either publishes the object.
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (wddm->Stopping)
    {
        KeReleaseSpinLock(&wddm->Lock, irql);
        ExFreePoolWithTag(object, BC250_WDDM_TAG);
        return NULL;
    }
    if(Captures)RtlZeroMemory(Captures,sizeof(*Captures));
    object->Serial = ++wddm->ObjectSerial;
    InsertTailList(&wddm->Objects, &object->Link);
    Bc250ObjectIndexInsert(&wddm->ObjectIndex, object);
    wddm->ObjectCount++;
    KeReleaseSpinLock(&wddm->Lock, irql);
    return object;
}

static BC250_WDDM_OBJECT* WddmNewObject(_Inout_ BC250_DEVICE* Device, ULONG Magic)
{
    return WddmNewObjectPrepared(Device,Magic,NULL);
}

static BC250_WDDM_OBJECT* WddmObject(_In_opt_ const HANDLE Handle, ULONG Magic)
{
    BC250_WDDM_OBJECT* object = (BC250_WDDM_OBJECT*)Handle;

    return (object != NULL && object->Magic == Magic) ? object : NULL;
}

BC250_AMD_IDENTITY_PROCESS* WddmProcessIdentity(_In_opt_ HANDLE KmdProcess)
{
    BC250_WDDM_OBJECT* object = WddmObject(KmdProcess, BC250_WDDM_MAGIC_PROCESS);

    return object != NULL ? &object->AmdIdentity : NULL;
}

// Pair with the publication order of WddmDesktopCompositorEscape.
static int WddmDesktopOnGpu(_Inout_ BC250_DEVICE* Device)
{
    return InterlockedCompareExchange(&Device->DesktopCompositorReported, 0, 0) != 0 &&
           InterlockedCompareExchange(&Device->DesktopCpuCompositor, 0, 0) == 0 &&
           !GuardDesktopKillSwitch();
}

// BD-296 part (b): the router in dwm.exe reports the compositor of its desktop decision. Software state of the device
// only (the four Desktop* words, which WddmStart resets), so the escape needs no adapter synchronization and reads no
// WDDM block. Compositor is display.c's check of the caller's token user. Every refusal leaves the placement as it was.
// The log is bounded: each accepted change is logged up to 8 times per start, each refusal up to 4 times.
void WddmDesktopCompositorEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_DESKTOP_COMPOSITOR* Data,
                                 BOOLEAN Compositor)
{
    ULONG reason = BC250_COMPOSITOR_REASON_ACCEPTED;
    const ULONG route = Data->Route;
    const BOOLEAN apertureOffered = InterlockedCompareExchange(&Device->ApertureOffered, 0, 0) != 0;

    if (Data->AbiVersion != BC250_DESKTOP_COMPOSITOR_ABI) reason = BC250_COMPOSITOR_REASON_ABI;
    else if (!Bc250CompositorRouteValid(route)) reason = BC250_COMPOSITOR_REASON_ROUTE;
    else if (!Compositor) reason = BC250_COMPOSITOR_REASON_ACCOUNT;
    if (reason == BC250_COMPOSITOR_REASON_ACCEPTED) {
        const LONG cpu = Bc250CompositorRouteCpu(route) ? 1 : 0;
        const LONG before = InterlockedExchange(&Device->DesktopCpuCompositor, cpu);
        // BD-223: publish Reported after DesktopCpuCompositor so a concurrent caps query never observes
        // Reported == 1 with a stale 0 in DesktopCpuCompositor when the first report of a start is CPU.
        InterlockedExchange(&Device->DesktopCompositorReported, 1);
        if (before != cpu) {
            const LONG changes = InterlockedIncrement(&Device->DesktopCompositorChanges);
            if (Bc250LogFirst(changes, 8))
                GuardLog("wddm: desktop compositor pid %lu is the %s UMD, route %lu, new GDI textures: %s",
                         Data->Pid, cpu ? "CPU" : "GPU", route,
                         cpu ? (apertureOffered ? "aperture, CPU view" : "VRAM, no aperture") : "VRAM");
        }
        Data->Status = BC250_ESCAPE_STATUS_DONE;
        Data->NtStatus = (ULONG)STATUS_SUCCESS;
    } else {
        const LONG refused = InterlockedIncrement(&Device->DesktopCompositorRefused);
        if (Bc250LogFirst(refused, 4))
            GuardLog("wddm: desktop compositor report of pid %lu refused: abi %lu route %lu reason %lu",
                     Data->Pid, Data->AbiVersion, route, reason);
        Data->Status = BC250_ESCAPE_STATUS_REFUSED;
        Data->NtStatus = (ULONG)STATUS_ACCESS_DENIED;
    }
    Data->Version = BC250_DESKTOP_COMPOSITOR_ABI;
    Data->Reason = reason;
    Data->CpuCompositor = (ULONG)InterlockedCompareExchange(&Device->DesktopCpuCompositor, 0, 0);
    Data->ApertureOffered = apertureOffered ? 1u : 0u;
    Data->Changes = (ULONG)InterlockedCompareExchange(&Device->DesktopCompositorChanges, 0, 0);
    Data->Placed = (ULONG)InterlockedCompareExchange(&Device->GdiCpuCompositorPlaced, 0, 0);
    Data->Refused = (ULONG)InterlockedCompareExchange(&Device->DesktopCompositorRefused, 0, 0);
    RtlZeroMemory(Data->Reserved, sizeof(Data->Reserved));
}

// For a handle that did not come back through a DDI's own handle parameter but out of an array dxgkrnl filled - the
// DXGK_ALLOCATIONLIST entries of a Present (review 16). Nothing is read through the value: it is compared against the
// adapter's live objects in the index under the lock, and only a match is dereferenced. <= DISPATCH_LEVEL.
static BC250_WDDM_OBJECT* WddmIndexedObject(_In_ BC250_WDDM* Wddm, _In_opt_ const HANDLE Handle, ULONG Magic)
{
    BC250_WDDM_OBJECT* found;
    KIRQL irql;

    if (Handle == NULL) return NULL;
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    found = (BC250_WDDM_OBJECT*)Bc250ObjectIndexFind(&Wddm->ObjectIndex, Handle);
    if (found != NULL && found->Magic != Magic) found = NULL;
    KeReleaseSpinLock(&Wddm->Lock, irql);
    return found;
}

// Called only after the object is detached from the shared object list, or by
// StopDevice after admission/drain. Never runs while holding the spin lock.
static NTSTATUS WddmReserveCaptures(PAGING_CAPTURE_OWNER* Owner)
{
    // MS system paging process uses a 1 GiB VA window. Reserve once at context
    // admission, where allocation failure is legal, not during normal paging.
    SIZE_T bytes=GfxPagingCaptureStorageSize(0,0,1ull<<30);
    Owner->Storage=ExAllocatePool2(POOL_FLAG_NON_PAGED,bytes,BC250_WDDM_TAG);
    if(!Owner->Storage)return STATUS_INSUFFICIENT_RESOURCES;
    Owner->StorageBytes=bytes;
    GuardLog("wddm: capture reservation ready %llu bytes",(ULONGLONG)bytes);
    return STATUS_SUCCESS;
}

static void WddmReleaseCaptureOwner(PAGING_CAPTURE_OWNER* Owner)
{
    PAGING_CAPTURE* capture=PagingCaptureTakeAll(Owner);
    if(Owner->ReservedCaptures || Owner->HeapCaptures)
        GuardLog("wddm: capture release reserved %u heap %u",Owner->ReservedCaptures,Owner->HeapCaptures);
    while(capture) {
        PAGING_CAPTURE* next=capture->Next;
        if(!capture->ReservationBytes)ExFreePoolWithTag(capture,capture->PoolTag);
        capture=next;
    }
    if(Owner->Storage)ExFreePoolWithTag(Owner->Storage,BC250_WDDM_TAG);
    Owner->Storage=NULL;Owner->StorageBytes=0;
}

static BC250_WDDM_OBJECT* WddmNewContext(BC250_DEVICE* Device,BOOLEAN SystemContext)
{
    PAGING_CAPTURE_OWNER captures={0};
    BC250_WDDM_OBJECT* object;
    if(SystemContext && !NT_SUCCESS(WddmReserveCaptures(&captures)))return NULL;
    object=WddmNewObjectPrepared(Device,BC250_WDDM_MAGIC_CONTEXT,&captures);
    // Successful admission moved the reservation; a refusal leaves it here.
    WddmReleaseCaptureOwner(&captures);
    return object;
}

static void WddmReleaseCaptures(BC250_WDDM_OBJECT* Object)
{
    HipJournalOwnerDestroy(&Object->HipJournalOwner);
    WddmReleaseCaptureOwner(&Object->Captures);
}

static void WddmFreeObject(_In_opt_ BC250_WDDM_OBJECT* Object)
{
    BC250_WDDM* wddm;
    KIRQL irql;

    if (Object == NULL) return;
    wddm = (Object->Device != NULL) ? (BC250_WDDM*)Object->Device->Wddm : NULL;
    if (wddm != NULL)
    {
        // Once the stop has begun, every object on the list belongs to the stop: taking one off here and freeing
        // it would race the drain and free it twice. The removal and the decision are one critical section.
        KeAcquireSpinLock(&wddm->Lock, &irql);
        if (wddm->Stopping) { KeReleaseSpinLock(&wddm->Lock, irql); return; }
        // Leaving the index ends every opened object's binding to this allocation: WddmBackingAllocationLocked
        // finds nothing at this address any more, or, once the pool reuses it, an object with another serial.
        // That replaces the scan that cleared each BackingAllocation here before KMD 0.7.192.
        (void)Bc250ObjectIndexRemove(&wddm->ObjectIndex, Object);
        RemoveEntryList(&Object->Link);
        wddm->ObjectCount--;
        KeReleaseSpinLock(&wddm->Lock, irql);
    }
    WddmReleaseCaptures(Object);
    Object->Magic = 0;
    ExFreePoolWithTag(Object, BC250_WDDM_TAG);
}

// ---- reporting a packet as finished ----------------------------------------------------------------------------

// The call of DxgkCbNotifyInterrupt, inside L at DIRQL. BD-223, lab flavour: with LabScaledPlane bit 1, a VSync
// goes to the OS as DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY, with plane 0 as its one layer and the shape
// the pipe has (DcnPlaneShapeCurrent) as its rectangles. The caller keeps its own copy of the data, so DesiredOwed
// is decided on the CRTC_VSYNC address either way.
static void WddmNotifyCall(_In_ BC250_DEVICE* Device, _In_ DXGKARGCB_NOTIFY_INTERRUPT_DATA* Data)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    const BC250_WDDM* wddm = (const BC250_WDDM*)Device->Wddm;
    if (wddm != NULL && (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_MPO_VSYNC) != 0 &&
        Data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC)
    {
        DXGKARGCB_NOTIFY_INTERRUPT_DATA mpo;
        DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO layer;
        BC250_SCALER_PLAN shape;
        RtlZeroMemory(&mpo, sizeof(mpo));
        RtlZeroMemory(&layer, sizeof(layer));
        layer.LayerIndex = 0;
        layer.Enabled = TRUE;
        layer.PhysicalAddress = Data->CrtcVsync.PhysicalAddress;
        if (DcnPlaneShapeCurrent(Device, &shape)) {
            layer.PlaneAttributes.SrcRect.right = (LONG)shape.SourceWidth;
            layer.PlaneAttributes.SrcRect.bottom = (LONG)shape.SourceHeight;
            layer.PlaneAttributes.DstRect.left = (LONG)shape.Recout.X;
            layer.PlaneAttributes.DstRect.top = (LONG)shape.Recout.Y;
            layer.PlaneAttributes.DstRect.right = (LONG)(shape.Recout.X + shape.Recout.Width);
            layer.PlaneAttributes.DstRect.bottom = (LONG)(shape.Recout.Y + shape.Recout.Height);
        } else {
            layer.PlaneAttributes.SrcRect.right = layer.PlaneAttributes.DstRect.right = (LONG)DisplaySourceWidth(Device);
            layer.PlaneAttributes.SrcRect.bottom = layer.PlaneAttributes.DstRect.bottom =
                (LONG)DisplaySourceHeight(Device);
        }
        layer.PlaneAttributes.ClipRect = layer.PlaneAttributes.DstRect;
        layer.PlaneAttributes.Rotation = D3DDDI_ROTATION_IDENTITY;
        layer.PlaneAttributes.StretchQuality = DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR;
        mpo.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY;
        mpo.Flags = Data->Flags;
        mpo.CrtcVsyncWithMultiPlaneOverlay.VidPnTargetId = Data->CrtcVsync.VidPnTargetId;
        mpo.CrtcVsyncWithMultiPlaneOverlay.PhysicalAdapterMask = Data->CrtcVsync.PhysicalAdapterMask;
        mpo.CrtcVsyncWithMultiPlaneOverlay.MultiPlaneOverlayVsyncInfoCount = 1;
        mpo.CrtcVsyncWithMultiPlaneOverlay.pMultiPlaneOverlayVsyncInfo = &layer;
        Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &mpo);
        return;
    }
#endif
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, Data);
}

typedef struct _BC250_WDDM_NOTIFY {
    BC250_DEVICE* Device;
    BC250_SOURCE_SCANOUT* Source;
    BC250_OTG_VSYNC* Otg;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    ULONG Sequence;
    LONG RouteGen;
    ULONG Flags;
    BOOLEAN CheckSequence;
    BOOLEAN CheckHardwareActive;
    BOOLEAN Suppressed;
} BC250_WDDM_NOTIFY;

#define BC250_WDDM_NOTIFY_CHECK_SEQ 1u
#define BC250_WDDM_NOTIFY_CHECK_HW  2u
#define BC250_WDDM_NOTIFY_PAIR_PASS 4u
#define BC250_WDDM_NOTIFY_SOFTWARE  8u

static BOOLEAN WddmOtgHardwareActive(_In_ const BC250_DEVICE* Device)
{
#if defined(WDDM_OTG_HW_ACTIVE_TEST_HOOK)
    return WDDM_OTG_HW_ACTIVE_TEST_HOOK(Device);
#elif defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Device != NULL && Device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4)
        return PhoenixDcn314IsActive(Device);
    return TRUE;
#else
    UNREFERENCED_PARAMETER(Device);
    return TRUE;
#endif
}

static ULONG WddmActiveSources(_In_ const BC250_WDDM* Wddm)
{
    return Wddm->SourceCount < BC250_SCANOUT_SOURCES ? Wddm->SourceCount : BC250_SCANOUT_SOURCES;
}

static BC250_SOURCE_SCANOUT* WddmSource(_Inout_opt_ BC250_WDDM* Wddm, ULONG SourceId)
{
    if (Wddm == NULL || SourceId >= Wddm->SourceCount || SourceId >= BC250_SCANOUT_SOURCES) return NULL;
    return &Wddm->Source[SourceId];
}

// Writers keep running on a render-only start (SourceCount == 0) on slot 0 for the unbound source id,
// preserving mutual exclusion and the full writer state machine without changing behaviour.
static BC250_SOURCE_SCANOUT* WddmWriterSource(_Inout_opt_ BC250_WDDM* Wddm, ULONG SourceId)
{
    if (Wddm == NULL) return NULL;
    if (SourceId < Wddm->SourceCount && SourceId < BC250_SCANOUT_SOURCES) return &Wddm->Source[SourceId];
    if (Wddm->SourceCount == 0u && SourceId == BC250_SCANOUT_SOURCE_UNBOUND) return &Wddm->Source[0];
    return NULL;
}

static ULONG WddmSourceId(_In_ const BC250_WDDM* Wddm, _In_ const BC250_SOURCE_SCANOUT* Source)
{
    return (ULONG)(Source - Wddm->Source);
}

// BD-439: true while any next-VSync flip on this source awaits a CRTC_VSYNC (or MPO2) report to retire it.
// Authoritative inside L (WddmNotifyRoutine); lock-free fast-path hint at DISPATCH_LEVEL
// (WddmDcnVsync, WddmVSyncDpcTick) so idle vblanks with VSyncEnabled == 0 skip DxgkCbSynchronizeExecution.
static BOOLEAN WddmHasOwedFlip(_In_ const BC250_SOURCE_SCANOUT* Source)
{
    return (*(const volatile BOOLEAN*)&Source->DesiredOwed ||
            *(const volatile BOOLEAN*)&Source->RetireOwed ||
            *(const volatile unsigned*)&Source->Mpo3.PendingValid != 0u) ? TRUE : FALSE;
}

static BOOLEAN WddmAllocationScanned(_In_ const BC250_WDDM* Wddm, ULONGLONG Serial)
{
    ULONG s, count = WddmActiveSources(Wddm);
    for (s = 0; s < count; s++)
        if (InterlockedCompareExchange64((volatile LONG64*)&Wddm->Source[s].ScanoutObject, 0, 0) == (LONG64)Serial)
            return TRUE;
    return FALSE;
}

static int CalibrateRead(void* Context, unsigned long Offset, unsigned long* Value)
{
    ULONG value = 0;
    NTSTATUS status = MmioReadClockTsc((const BC250_DEVICE*)Context, Offset, &value);
    *Value = value;
    return NT_SUCCESS(status) ? 0 : 1;
}

// BD-412 / BD-439: DIRQL-safe GPU clock timestamp for DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2.
// Reads the start-latched SMUIO golden TSC descriptor (Device->ClockTsc) when MMIO is mapped and valid;
// live non-zero Device->GpuCounterFreqKhz takes precedence over the start-latched baseline frequency.
static void WddmReadGpuClockDirql(_In_ BC250_DEVICE* Device, _Out_ ULONGLONG* Frequency, _Out_ ULONGLONG* Counter)
{
    const unsigned long long gpuHz = GpuClockEffectiveHz(
        Device != NULL ? &Device->ClockTsc : NULL,
        Device != NULL ? Device->GpuCounterFreqKhz : 0u);
    unsigned long hi = 0, lo = 0;

    *Frequency = gpuHz;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Device != NULL && (Device->Mmio != NULL || PhoenixKmdIsLiveWddm(Device)) &&
        Device->ClockTsc.MmioValid != 0 &&
#else
    if (Device != NULL && Device->Mmio != NULL && Device->ClockTsc.MmioValid != 0 &&
#endif
        GpuClockRead(Device, CalibrateRead, Device->ClockTsc.UpperByteOffset,
                     Device->ClockTsc.LowerByteOffset, &hi, &lo) == 0)
    {
        *Counter = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
        return;
    }
    {
        LARGE_INTEGER qpcHz;
        LARGE_INTEGER qpc = KeQueryPerformanceCounter(&qpcHz);
        *Counter = (qpcHz.QuadPart > 0)
            ? GpuClockScale((ULONGLONG)qpc.QuadPart, (ULONGLONG)qpcHz.QuadPart, gpuHz)
            : (ULONGLONG)qpc.QuadPart;
    }
}

// BD-307, inside L at DIRQL: while plane 0 is in the MPO3 mode (mpo3_track.h), a VSync goes to the OS as
// DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2, with layer 0 and the newest PresentId the plane shows, or with no
// layer before the first one is shown. That report, not the address, retires an MPO3 flip (d3dkmddi.h 10.0.26100,
// DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2). Type 18, CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY3, is the hardware flip queue's
// report (hardware-flip-queue.md:242), and this driver has no flip queue. Returns FALSE when the report stays the
// CRTC_VSYNC one. The caller keeps its own copy of the data, so DesiredOwed is decided on the CRTC_VSYNC address.
static BOOLEAN WddmMpo3Notify(_In_ BC250_DEVICE* Device, _Inout_opt_ BC250_SOURCE_SCANOUT* Source,
                              _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA* Data)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA mpo;
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 layer;
    unsigned count = 0;
    unsigned long long presentId = 0;

    if (wddm == NULL || Source == NULL || Data->InterruptType != DXGK_INTERRUPT_CRTC_VSYNC) return FALSE;
    if (!Bc250Mpo3Report(&Source->Mpo3, Data->CrtcVsync.PhysicalAddress.QuadPart, &count, &presentId)) return FALSE;
    RtlZeroMemory(&mpo, sizeof(mpo));
    RtlZeroMemory(&layer, sizeof(layer));
    layer.LayerIndex = 0;
    layer.PresentId = presentId;
    mpo.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
    mpo.Flags = Data->Flags;
    mpo.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = Data->CrtcVsync.VidPnTargetId;
    mpo.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = Data->CrtcVsync.PhysicalAdapterMask;
    mpo.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = count;
    mpo.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = count ? &layer : NULL;
    WddmReadGpuClockDirql(Device, &mpo.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency,
                          &mpo.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter);
    InterlockedIncrement(count ? &wddm->Mpo3Reports : &wddm->Mpo3ReportsEmpty);
    Device->Dxgk.DxgkCbNotifyInterrupt(Device->Dxgk.DeviceHandle, &mpo);
    return TRUE;
}

static BOOLEAN WddmNotifyOtgStaleLocked(_In_ const BC250_WDDM_NOTIFY* notify)
{
    if (notify->Otg == NULL) return FALSE;
    return (!Bc250OtgIsRunning(notify->Otg) ||
            Bc250OtgInvalidationPending(notify->Otg) ||
            notify->Otg->RouteGen != notify->RouteGen ||
            notify->Otg->TargetId != notify->Data.CrtcVsync.VidPnTargetId ||
            (notify->CheckHardwareActive && !WddmOtgHardwareActive(notify->Device))) ? TRUE : FALSE;
}

static BOOLEAN WddmNotifySequenceStaleLocked(_In_ const BC250_WDDM_NOTIFY* notify,
                                             _In_ const BC250_SOURCE_SCANOUT* source)
{
    if (notify->CheckSequence && (ULONG)source->PrimarySequence != notify->Sequence &&
        ((source->DesiredOwed &&
          notify->Data.CrtcVsync.PhysicalAddress.QuadPart == source->PrimaryAddress.QuadPart) ||
         (source->RetireOwed &&
          notify->Data.CrtcVsync.PhysicalAddress.QuadPart == source->RetireAddress.QuadPart) ||
         source->Mpo3.PendingValid != 0u))
        return TRUE;
    return FALSE;
}

static BOOLEAN WddmNotifyCloneGateLocked(_Inout_ BC250_WDDM_NOTIFY* notify,
                                         _In_ const BC250_SOURCE_SCANOUT* source, BOOLEAN VsyncEnabled,
                                         _Out_ BOOLEAN* HeldBack)
{
    const LONGLONG addr = notify->Data.CrtcVsync.PhysicalAddress.QuadPart;
    const BOOLEAN retiringDesired =
        (source->DesiredOwed && addr == source->PrimaryAddress.QuadPart) ? TRUE : FALSE;
    const BOOLEAN retiringMpo3 =
        (source->Mpo3.Active != 0u && source->Mpo3.PendingValid != 0u &&
         addr == source->Mpo3.PendingAddress) ? TRUE : FALSE;
    const ULONG seq = (ULONG)source->PrimarySequence;

    *HeldBack = FALSE;
    if (notify->Otg == NULL || (!retiringDesired && !retiringMpo3)) return FALSE;
    if (Bc250OtgRunningCloneCount(notify->Device->Otg, notify->Otg->SourceId) <= 1u) return FALSE;
    if ((seq & 1u) != 0u) return TRUE;
    Bc250OtgRecordLatch(notify->Otg, seq);
    if (Bc250OtgAllRunningLatched(notify->Device->Otg, notify->Otg->SourceId, seq)) return FALSE;
    if (!VsyncEnabled) return TRUE;
    if (source->Mpo3.Active != 0u)
    {
        notify->Data.CrtcVsync.PhysicalAddress.QuadPart =
            (source->Mpo3.PendingValid != 0u ? source->Mpo3.PendingAddress : addr) ^ 1LL;
        *HeldBack = TRUE;
        return FALSE;
    }
    if (source->PreviousPrimaryAddress.QuadPart != 0 &&
        source->PreviousPrimaryAddress.QuadPart != source->PrimaryAddress.QuadPart)
    {
        notify->Data.CrtcVsync.PhysicalAddress = source->PreviousPrimaryAddress;
        *HeldBack = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void WddmNotifyRetireOwedLocked(_In_ const BC250_WDDM_NOTIFY* notify, _Inout_opt_ BC250_WDDM* wddm,
                                       _Inout_opt_ BC250_SOURCE_SCANOUT* source, BOOLEAN HeldBack)
{
    BOOLEAN retired = FALSE;

    if (wddm != NULL && source != NULL && !HeldBack)
    {
        // BD-170 r6: inside L, like every write of DesiredOwed. The report that carries Desired completes the
        // next-VSync success the OS waits for, so a writer's End no longer owes it (WddmWriterEndLocked).
        if (source->DesiredOwed &&
            notify->Data.CrtcVsync.PhysicalAddress.QuadPart == source->PrimaryAddress.QuadPart)
        {
            source->DesiredOwed = FALSE;
            InterlockedIncrement(&wddm->OwedReported);
            source->PreviousPrimaryAddress.QuadPart = 0;
            retired = TRUE;
        }
        // BD-407: the same for an owed flip that End could not program (WddmWriterEndLocked, WddmDcnVsync).
        if (source->RetireOwed &&
            notify->Data.CrtcVsync.PhysicalAddress.QuadPart == source->RetireAddress.QuadPart)
        {
            source->RetireOwed = FALSE;
            InterlockedIncrement(&wddm->OwedReported);
            retired = TRUE;
        }
        if (retired && notify->Otg != NULL) Bc250OtgClearSourceLatches(notify->Device->Otg, notify->Otg->SourceId);
        if (retired && (notify->Flags & BC250_WDDM_NOTIFY_SOFTWARE) != 0u) InterlockedIncrement(&wddm->OwedRetired);
    }
}

// Runs at the device's interrupt IRQL, under the interrupt's own lock: DxgkCbNotifyInterrupt must be called at
// DIRQL and never reentrantly, and DxgkCbSynchronizeExecution is the documented way to get there from a DDI
// (LEARN nc-d3dkmddi-dxgkcb_notify_interrupt, and the same recipe in the PreemptCommand page). No log here: this
// is above DISPATCH_LEVEL.
static BOOLEAN WddmNotifyRoutine(_In_ PVOID Context)
{
    BC250_WDDM_NOTIFY* notify = (BC250_WDDM_NOTIFY*)Context;
    BC250_WDDM* wddm = (BC250_WDDM*)notify->Device->Wddm;
    BC250_SOURCE_SCANOUT* source = notify->Source;
    BOOLEAN heldBack = FALSE;

    // Detached adapter guard: WddmStop clears Device->Wddm before KeFlushQueuedDpcs joins running VSync DPCs.
    // Suppress any OTG VSync that arrives under L after detach so stale epoch/hardware-revoked reports cannot leak.
    if (notify->Otg != NULL && wddm == NULL)
    {
        notify->Suppressed = TRUE;
        return TRUE;
    }

    // BD-439: authoritative VSyncEnabled/owed-flip check inside L so a 1->0 transition never drops an owed flip
    // and an idle vblank whose flip already retired emits no spurious interrupt.
    if (notify->Data.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC && wddm != NULL && source != NULL)
    {
        const BOOLEAN vsyncEnabled =
            InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0) != 0 ? TRUE : FALSE;
        if (WddmNotifyOtgStaleLocked(notify) ||
            WddmNotifySequenceStaleLocked(notify, source) ||
            WddmNotifyCloneGateLocked(notify, source, vsyncEnabled, &heldBack))
        {
            notify->Suppressed = TRUE;
            return TRUE;
        }
        if (!vsyncEnabled)
        {
            if (!WddmHasOwedFlip(source))
            {
                notify->Suppressed = TRUE;
                return TRUE;
            }
            InterlockedIncrement(&wddm->VSyncOwedWhileDisabled);
        }
    }
    if (!WddmMpo3Notify(notify->Device, source, &notify->Data)) WddmNotifyCall(notify->Device, &notify->Data);
    if (notify->Data.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC)
    {
        InterlockedExchange64(&notify->Device->DcnVsyncNotifyTime, (LONG64)KeQueryInterruptTime());
        WddmNotifyRetireOwedLocked(notify, wddm, source, heldBack);
    }
    return TRUE;
}

// Stage A runs nothing on the GPU, so every packet is finished before this returns. Raise to interrupt level,
// report there, then queue the DPC the contract requires ("after the driver calls DXGKCB_NOTIFY_INTERRUPT but
// before the driver exits its ISR, the driver must queue a DPC"); Bc250DpcRoutine calls DxgkCbNotifyDpc.
//
// C50: PairInThisPass says the caller is itself a DPC and will call DxgkCbNotifyDpc before it returns, so the
// DxgkCbQueueDpc whose only job is to bring that call about is not made - without this the gate would add a
// notification per completion instead of moving one earlier. FALSE is the shape of every revision up to 0.7.208.1.
//
// Returns TRUE only when the report actually reached dxgkrnl. FALSE means the callback table is incomplete,
// DxgkCbSynchronizeExecution failed, or WddmNotifyRoutine suppressed an idle VSync; the caller must then not
// count a report and must not notify for nothing.
static BOOLEAN WddmReportCore(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA* Data,
                              _Inout_opt_ BC250_SOURCE_SCANOUT* Source, _Inout_opt_ BC250_OTG_VSYNC* Otg,
                              LONG RouteGen, ULONG Sequence, ULONG Flags)
{
    BC250_WDDM_NOTIFY notify;
    BOOLEAN returned = FALSE;
    NTSTATUS status;

    if (Device->Dxgk.DxgkCbSynchronizeExecution == NULL || Device->Dxgk.DxgkCbNotifyInterrupt == NULL ||
        Device->Dxgk.DxgkCbQueueDpc == NULL)
        return FALSE;                   // all three are needed: the report is worthless without the DPC that pairs with it
    notify.Device = Device;
    notify.Source = Source;
    notify.Otg = Otg;
    notify.Data = *Data;
    notify.Sequence = Sequence;
    notify.RouteGen = RouteGen;
    notify.Flags = Flags;
    notify.CheckSequence = (Flags & BC250_WDDM_NOTIFY_CHECK_SEQ) != 0u ? TRUE : FALSE;
    notify.CheckHardwareActive = (Flags & BC250_WDDM_NOTIFY_CHECK_HW) != 0u ? TRUE : FALSE;
    notify.Suppressed = FALSE;
    // One message was asked for in the INF and one was granted (facts M38), so the message number is 0.
    status = Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle, WddmNotifyRoutine, &notify, 0, &returned);
    if (!NT_SUCCESS(status))
    {
        // Nothing can be done from here: the DDIs this is called from must not fail. It is logged so that a
        // scheduler timeout in stage A has an explanation in the trail - the first few times and then every
        // 1024th, because the VSync DPC gets here 62 times a second and a failure that persists would push the
        // middle of the run out of the ring within seconds. The summary carries the full count.
        BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
        LONG failures = (wddm != NULL) ? InterlockedIncrement(&wddm->ReportFailures) : 1;

        if (Bc250LogFirst(failures, 8) || (failures & 0x3FF) == 0)
            GuardLog("wddm: synchronize for interrupt type %u failed 0x%08X (failure %ld)",
                     (ULONG)Data->InterruptType, status, failures);
        return FALSE;
    }
    if (notify.Suppressed) return FALSE;
    if ((Flags & BC250_WDDM_NOTIFY_PAIR_PASS) == 0u) Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    return TRUE;
}

static BOOLEAN WddmReport(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA* Data,
                          _Inout_opt_ BC250_SOURCE_SCANOUT* Source, BOOLEAN PairInThisPass)
{
    return WddmReportCore(Device, Data, Source, NULL, 0, 0u,
                          PairInThisPass ? BC250_WDDM_NOTIFY_PAIR_PASS : 0u);
}

static BOOLEAN WddmReportOtgVsync(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA* Data,
                                  _Inout_ BC250_SOURCE_SCANOUT* Source, _Inout_ BC250_OTG_VSYNC* Otg,
                                  LONG RouteGen, ULONG Sequence, BOOLEAN CheckHardwareActive)
{
    return WddmReportCore(Device, Data, Source, Otg, RouteGen, Sequence,
                          BC250_WDDM_NOTIFY_CHECK_SEQ | (CheckHardwareActive ? BC250_WDDM_NOTIFY_CHECK_HW : 0u));
}

// The pairing counters, under Lock. They are read-modify-write on plain counters and two DPCs on two processors
// reach them (ours and dxgkrnl's device DPC), so a lost update would make the summary's "unpaired" line - which
// says a number above 1 is a correctness question - fire on nothing, or hide a real one. The callbacks themselves
// stay outside the lock; only the arithmetic is inside it.
static void WddmPairingReport(_Inout_ BC250_WDDM* Wddm, BOOLEAN Vsync)
{
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (Vsync) Bc250NotifyPairingVsyncReport(&Wddm->NotifyPairing);
    else Bc250NotifyPairingReport(&Wddm->NotifyPairing);
    KeReleaseSpinLock(&Wddm->Lock, irql);
}

// The one place that calls DxgkCbNotifyDpc, which is where dxgkrnl's scheduler looks at what was reported.
// SamePass says whether the reports this call carries were made in this same DPC: that is true of the report
// pass with NotifyDpcInReport open, and false of the completion path with it closed, where the pairing waits for
// the next dxgkrnl DPC (notify_pairing.h has the measured shape and the DDI text behind it).
//
// Single flight. Until 0.7.208.1 this call had exactly one caller, dxgkrnl's own device DPC, which cannot run
// concurrently with itself for one adapter. The report pass is a second KDPC and can run on another processor, and
// the DDI text ("the display miniport driver's DPC callback routine calls DXGKCB_NOTIFY_DPC") never describes the
// call as re-entrant across processors. So the second caller does not wait and does not skip: it asks dxgkrnl for
// its own DPC instead, which is the gate-closed shape, and the pairing arrives one hop later rather than never.
// No lock is held across the callback - a spinlock held into dxgkrnl would invite a lock-order inversion with
// whatever the device DPC path holds.
static void WddmNotifyDpcNow(_Inout_ BC250_DEVICE* Device, BOOLEAN SamePass)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    KIRQL irql;

    if (Device->Dxgk.DxgkCbNotifyDpc == NULL) return;
    if (wddm == NULL) { Device->Dxgk.DxgkCbNotifyDpc(Device->Dxgk.DeviceHandle); return; }
    if (InterlockedCompareExchange(&wddm->NotifyDpcBusy, 1, 0) != 0)
    {
        KeAcquireSpinLock(&wddm->Lock, &irql);
        Bc250NotifyPairingContend(&wddm->NotifyPairing);
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (Device->Dxgk.DxgkCbQueueDpc != NULL) Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
        return;
    }
    KeAcquireSpinLock(&wddm->Lock, &irql);
    Bc250NotifyPairingNotifyDpc(&wddm->NotifyPairing, SamePass ? 1 : 0);
    KeReleaseSpinLock(&wddm->Lock, irql);
    Device->Dxgk.DxgkCbNotifyDpc(Device->Dxgk.DeviceHandle);
    InterlockedExchange(&wddm->NotifyDpcBusy, 0);
}

// Caller holds Lock. TRUE when any node has a pending completion, preemption, or rejection report for ReportDpc.
static BOOLEAN WddmHasPendingReportLocked(_In_ const BC250_WDDM* Wddm)
{
    UINT node;
    for (node = 0; node < BC250_WDDM_NODE_COUNT_MAX; node++)
    {
        if (Wddm->CompletionPending[node] || Wddm->PreemptionPending[node] || Wddm->RejectedPending[node])
            return TRUE;
    }
    return FALSE;
}

// Queue the one DPC that reports, if the stop has not begun. Both callers are DDIs, so this runs at
// <= DISPATCH_LEVEL; the Stopping check and the insertion are one critical section, or a packet queued behind
// KeFlushQueuedDpcs would run against a freed state.
static void WddmQueueReport(_Inout_ BC250_WDDM* Wddm)
{
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (!Wddm->Stopping) KeInsertQueueDpc(&Wddm->ReportDpc, NULL, NULL);    // FALSE only means one is already queued
    KeReleaseSpinLock(&Wddm->Lock, irql);
}

// The submit side. It records and queues; it must not report, because a DDI that calls back into dxgkrnl from
// inside the submit path re-enters the scheduler with the submit still on the stack.
// Caller holds Lock. Publish completion atomically with clearing hardware-pending state:
// otherwise a preemption DPC can observe idle hardware before its completion is queued.
static void WddmRecordCompletionLocked(BC250_WDDM* Wddm, UINT FenceId, UINT NodeOrdinal)
{
    Bc250HangObserveCompleted(&Wddm->Recovery[NodeOrdinal], FenceId);
    Wddm->SubmittedNode[NodeOrdinal] = (LONG)NodeOrdinal;
    Wddm->SubmittedFence[NodeOrdinal] = (LONG)FenceId;
    Wddm->CompletionPending[NodeOrdinal] = 1;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void WddmRecordPhoenixCompletion(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal, UINT FenceId, BOOLEAN QueueReportDpc)
{
    BC250_WDDM* wddm;
    KIRQL irql;
    BOOLEAN queue = FALSE;
    BOOLEAN stale = FALSE;
    UINT boundaryFence = 0;

    if (Device == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX) return;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (wddm->Stopping || wddm->Recovery[NodeOrdinal].ResetActive) {
        KeReleaseSpinLock(&wddm->Lock, irql);
        return;
    }
    if (wddm->CompletionPending[NodeOrdinal] != 0 &&
        (INT)(FenceId - (UINT)wddm->SubmittedFence[NodeOrdinal]) <= 0) {
        stale = TRUE;
    } else if (wddm->Recovery[NodeOrdinal].CompletedKnown &&
               (INT)(FenceId - wddm->Recovery[NodeOrdinal].CompletedFence) <= 0) {
        stale = TRUE;
    } else if (Bc250HangSchedulerBoundary(&wddm->Recovery[NodeOrdinal],
                                          wddm->LastReportedValid[NodeOrdinal] != 0,
                                          (UINT)wddm->LastReportedFence[NodeOrdinal],
                                          &boundaryFence) &&
               (INT)(FenceId - boundaryFence) <= 0) {
        stale = TRUE;
    }
    if (!stale) {
        WddmRecordCompletionLocked(wddm, FenceId, NodeOrdinal);
        queue = (QueueReportDpc || !wddm->NotifyDpcInReport ||
                 wddm->PreemptionPending[NodeOrdinal] != 0 ||
                 wddm->RejectedPending[NodeOrdinal]) ? TRUE : FALSE;
    } else if (wddm->CompletionPending[NodeOrdinal] != 0 ||
               wddm->PreemptionPending[NodeOrdinal] != 0 ||
               wddm->RejectedPending[NodeOrdinal]) {
        queue = (QueueReportDpc || !wddm->NotifyDpcInReport ||
                 wddm->PreemptionPending[NodeOrdinal] != 0 ||
                 wddm->RejectedPending[NodeOrdinal]) ? TRUE : FALSE;
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (queue) WddmQueueReport(wddm);
}

void WddmKickPhoenixPendingReports(_Inout_ BC250_DEVICE *Device, ULONG NodeMask)
{
    BC250_WDDM* wddm;
    KIRQL irql;
    UINT node;
    BOOLEAN kick = FALSE;

    if (Device == NULL || NodeMask == 0u) return;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (!wddm->Stopping) {
        for (node = 0; node < BC250_WDDM_NODE_COUNT_MAX; node++) {
            if ((NodeMask & (1u << node)) == 0u) continue;
            if (wddm->PreemptionPending[node] != 0 || wddm->RejectedPending[node]) {
                kick = TRUE;
                break;
            }
        }
        if (kick) {
            if (wddm->ReportActive) {
                wddm->ReportAgain = TRUE;
            }
            KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);
        }
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
}
#endif

// The ring of an IB node: node 2 (compute) has one, every other node reads node 0's. One selector, so that the
// node number is compared in one place. Callers pass node 0 or node 2; node 1 has its own mechanism.
static const BC250_WDDM_RING* WddmRingRead(_In_ const BC250_WDDM* Wddm, UINT Node)
{
    return Node == BC250_WDDM_NODE_COMPUTE ? &Wddm->Compute : &Wddm->Gfx;
}

// The same ring to write. The cast is the only way C has to share one selector between a reader and a writer;
// the caller's own Wddm is not const, so no constant object is written through it.
static BC250_WDDM_RING* WddmRing(_Inout_ BC250_WDDM* Wddm, UINT Node)
{
    return (BC250_WDDM_RING*)WddmRingRead(Wddm, Node);
}

// Caller owns Lock.
static BC250_GFX_COMPLETION_QUEUE* WddmRingQueue(_Inout_ BC250_WDDM* Wddm, UINT Node)
{
    return &WddmRing(Wddm, Node)->Pending;
}

// Is a job of this IB node (0 or 2) on its ring? The queue is the answer: a job is on the ring from the push that
// follows the ring write until the pop that its fence causes, and WddmRingHeadLocked derives the head state from
// the same count. Until this function read the queue, a BOOLEAN beside it said the same thing and went stale
// between WddmAdapterReset, which empties both queues, and RestartFromTimeout, which calls WddmRingHeadLocked.
//
// Every caller but one holds Lock. The exception is the drain of WddmStop, which read the old BOOLEAN without the
// lock for the same reason: Count is one naturally aligned 32-bit word, and only a holder of Lock writes it, so a
// read returns the value before or after one push or one pop and never a mix of the two. The drain polls the
// fence itself before every read, so a value one step out of date costs one more 10 ms step and no correctness.
static BOOLEAN WddmRingPendingLocked(_In_ const BC250_WDDM* Wddm, UINT Node)
{
    return WddmRingRead(Wddm, Node)->Pending.Count != 0u;
}

// Same for a preemption. The DDI may not report inline either, and the fence it wants to name as last completed
// is only right once any pending completion has been published - which is why both go through one DPC.
static void WddmPreemptFence(_Inout_ BC250_DEVICE* Device, UINT FenceId, UINT NodeOrdinal)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    KIRQL irql;
    BOOLEAN busy;
    LONG active;
    BC250_LOG_RATE_NOTE logNote = { 0 };
    ULONG logOutcome;

    if (wddm == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    wddm->PreemptionNode[NodeOrdinal] = (LONG)NodeOrdinal;
    wddm->PreemptionFence[NodeOrdinal] = (LONG)FenceId;
    wddm->PreemptionPending[NodeOrdinal] = 1;
    busy = NodeOrdinal == BC250_WDDM_NODE_COPY ? (wddm->PagingHead != NULL) : WddmRingPendingLocked(wddm, NodeOrdinal);
    active = wddm->ActiveSubmissions[NodeOrdinal];
    logOutcome = Bc250LogRateDecide(&wddm->PreemptQueuedRate[NodeOrdinal], GuardLogMilliseconds(), &logNote);
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (logOutcome == BC250_LOG_RATE_LINE)
        GuardLog("wddm: preemption queued fence %u node %u hardware pending %u active submits %ld",
                 FenceId, NodeOrdinal, busy, active);
    else if (logOutcome == BC250_LOG_RATE_SUMMARY)
        GuardLog("wddm: preemption queued fence %u node %u: %lu in %llu ms (%lu of %lu silent)",
                 FenceId, NodeOrdinal, logNote.Pending, logNote.ElapsedMs, logNote.Skipped, logNote.Calls);
    WddmQueueReport(wddm);
}

// ---- stage C: the hardware path --------------------------------------------------------------------------------

// KMD214: no fixed VMID any more. WDDM submits at BC250_VMID_AUTO (vmid_pool.h) and gfx.c chooses: VMID 1 with
// EnableVmidPool 0, else a VMID per root from the pool. The VMID a job ran at comes back from GfxSubmitIbs.
// BD-152: elapsed time only authorizes diagnostics; OS TDR owns recovery.
// Two bounds that are NOT the watchdog's budget and keep the old number on purpose:
//   - BC250_WDDM_HOLD_DEADLINE_MS bounds a CPU wait inside SubmitCommandVirtual, on a dxgkrnl worker thread.
//     Letting it grow to a ten-second budget would block that thread for ten seconds, which is a different
//     hazard from the one this change removes. A held submission that runs out still closes the node, so this
//     is a remaining instance of the same class, recorded in docs/archive/design/hang-recovery.md.
//   - BC250_WDDM_STOP_DRAIN_MS bounds the drain of WddmStop. A device stop must not wait out a long budget.
#define BC250_WDDM_HOLD_DEADLINE_MS 500
#define BC250_WDDM_STOP_DRAIN_MS 600

// A completion that did not come from the hardware. While a hardware submission is in flight ON THAT NODE it
// waits for it: the two nodes run on different rings, with different fences and different watchdogs, and node
// 1's completion has no business waiting behind node 0's packet or being published under node 0's ordinal.
static BOOLEAN WddmSubmitPagingHardwareRoot(BC250_DEVICE* Device, BC250_WDDM* Wddm,
    const void* PrivateData, ULONG PrivateBytes, ULONGLONG Start,
    ULONG ByteCount, BOOLEAN VirtualAddress, UINT FenceId, ULONGLONG Root);
static BOOLEAN WddmSubmitPagingHardware(BC250_DEVICE* Device, BC250_WDDM* Wddm,
    const void* PrivateData, ULONG PrivateBytes, ULONGLONG Start,
    ULONG ByteCount, BOOLEAN VirtualAddress, UINT FenceId);
static void WddmFailSubmission(BC250_DEVICE* Device, UINT FenceId, UINT Node);

static void WddmCompleteSoftware(_Inout_ BC250_DEVICE* Device, UINT FenceId, UINT NodeOrdinal)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BOOLEAN paging = NodeOrdinal == BC250_WDDM_NODE_COPY;
    BOOLEAN deferred;
    KIRQL irql;

    if (wddm == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX) return;
    if (paging) {
        BOOLEAN nodeClosed;
        KeAcquireSpinLock(&wddm->Lock,&irql);
        nodeClosed=wddm->Stopping || wddm->WatchdogFaulted[NodeOrdinal];
        KeReleaseSpinLock(&wddm->Lock,irql);
        if (nodeClosed) return;
        if (!WddmSubmitPagingHardware(Device,wddm,NULL,0,0,0,FALSE,FenceId))
            WddmFailSubmission(Device,FenceId,NodeOrdinal);
        return;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsLiveWddm(Device)) {
        BOOLEAN nodeClosed;
        KeAcquireSpinLock(&wddm->Lock, &irql);
        nodeClosed = (wddm->Stopping || wddm->WatchdogFaulted[NodeOrdinal]) ? TRUE : FALSE;
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (nodeClosed) return;
        if (!PhoenixWddmCompleteSoftware(Device, NodeOrdinal, FenceId)) {
            GuardLog("wddm: phoenix software fence %u node %u refused", FenceId, NodeOrdinal);
            WddmFailSubmission(Device, FenceId, NodeOrdinal);
        }
        return;
    }
#endif
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (wddm->WatchdogFaulted[NodeOrdinal]) {
        KeReleaseSpinLock(&wddm->Lock, irql);
        return; // no later software fence may retire uncompleted work on a faulted node
    }
    // Node 1 returned above: its software fence goes through the paging FIFO (WddmSubmitPagingHardware).
    deferred = WddmRingPendingLocked(wddm, NodeOrdinal);
    if (deferred)
    {
        BC250_WDDM_RING* ring = WddmRing(wddm, NodeOrdinal);
        ring->DeferredValid = TRUE;
        ring->DeferredFence = FenceId;
    }
    else WddmRecordCompletionLocked(wddm, FenceId, NodeOrdinal);
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (!deferred) WddmQueueReport(wddm);
}

// Has the fence of the submission in flight arrived? Called from the IH DPC (pnp.c), from the submit and from the
// watchdog, at <= DISPATCH_LEVEL. GfxFenceArrived is a memory read.
// A valid command that never reached hardware remains outstanding to VidSch.
// Do not manufacture DMA_COMPLETED or misuse the OS-reserved DMA_FAULTED event.
// Closing the node also blocks later software retirement and boundary preemption.
static void WddmFailSubmission(_Inout_ BC250_DEVICE* Device, UINT FenceId, UINT Node)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    KIRQL irql;
    BOOLEAN first;
    if (wddm==NULL || Node>=BC250_WDDM_NODE_COUNT_MAX) return;
    KeAcquireSpinLock(&wddm->Lock,&irql);
    first=!wddm->RefusalPending[Node];
    wddm->RefusalPending[Node]=TRUE;
    wddm->WatchdogFaulted[Node]=TRUE;
    if (Node!=BC250_WDDM_NODE_COPY) WddmRing(wddm,Node)->DeferredValid=FALSE;   // node 1 has no ring of its own
    if (Node==BC250_WDDM_NODE_COPY) GfxPagingSubmitFail(Device);
    else if (Node==BC250_WDDM_NODE_COMPUTE) GfxComputeClose(Device);     // node 2 does not witness the start
    else GfxSubmitFail(Device);
    KeReleaseSpinLock(&wddm->Lock,irql);
    // KMD196: node 0's wake is inside GfxSubmitFail; node 1 does not come here on the held path, but the flag
    // this function just set (WatchdogFaulted) closes node 0's submissions too, so waiters are woken either way.
    if (Node==BC250_WDDM_NODE_COPY) GfxRetireSignal(Device);
    if (first) GuardLog("wddm: fence %u node %u NOT dispatched; node closed, no completion, recovery required",FenceId,Node);
}

// BD-167 (G3): close the gfx node after a CP privilege/decode fault. Called from the IH DPC (ih.c) at
// DISPATCH_LEVEL with no submission fence of its own. It marks the node faulted and wakes its waiters the same
// way WddmFailSubmission does, so QueryEngineStatus reports the node unresponsive and dxgkrnl runs recovery and
// removes the faulting context. It does not manufacture a DXGK_INTERRUPT_DMA_FAULTED (see the note above).
// Compute is the vector's ring id decoded (ih_fault.h): a fault of a MEC queue closes node 2 when node 2 exists,
// and node 0 otherwise, because node 0 is then the only node that runs IBs.
void WddmReportEngineFault(_In_ const BC250_DEVICE* Device, _In_z_ const char* Why, BOOLEAN Compute)
{
    BC250_DEVICE* device=(BC250_DEVICE*)Device;   // the IH DPC holds a const device; the node close mutates wddm state
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    UINT node;
    KIRQL irql;
    BOOLEAN first;
    if (wddm==NULL) return;
    node=(Compute && wddm->NodeCount>BC250_WDDM_NODE_COMPUTE) ? BC250_WDDM_NODE_COMPUTE : BC250_WDDM_NODE_3D;
    KeAcquireSpinLock(&wddm->Lock,&irql);
    first=!wddm->WatchdogFaulted[node];
    wddm->RefusalPending[node]=TRUE;
    wddm->WatchdogFaulted[node]=TRUE;
    WddmRing(wddm,node)->DeferredValid=FALSE;
    if (node==BC250_WDDM_NODE_COMPUTE) GfxComputeClose(device);
    else GfxSubmitFail(device);
    KeReleaseSpinLock(&wddm->Lock,irql);
    if (first) GuardLog("wddm: gfx engine fault (%s); node %u closed, QueryEngineStatus unresponsive, recovery required",
                        Why, node);
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void WddmReportPhoenixNodeFault(_Inout_ BC250_DEVICE *Device, ULONG NodeMask, _In_z_ const char *Why)
{
    BC250_WDDM *wddm;
    UINT nodeCount;
    UINT n;
    ULONG firstMask = 0u;
    KIRQL irql;

    if (Device == NULL || NodeMask == 0u) return;
    wddm = (BC250_WDDM *)Device->Wddm;
    if (wddm == NULL) return;
    nodeCount = wddm->NodeCount < BC250_WDDM_NODE_COUNT_MAX
        ? wddm->NodeCount : BC250_WDDM_NODE_COUNT_MAX;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    for (n = 0; n < nodeCount && n < BC250_WDDM_NODE_COUNT_MAX; n++) {
        if ((NodeMask & (1u << n)) != 0u) {
            if (!wddm->WatchdogFaulted[n]) firstMask |= (1u << n);
            wddm->RefusalPending[n] = TRUE;
            wddm->WatchdogFaulted[n] = TRUE;
            if (n != BC250_WDDM_NODE_COPY) WddmRing(wddm, n)->DeferredValid = FALSE;
        }
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (firstMask != 0u) {
        StartHealthFault(Device);
        GuardLog("wddm: phoenix engine fault mask 0x%X (%s); node(s) closed",
                 firstMask, Why ? Why : "unknown");
    }
}
#endif

// KMD193 (bsod-245 item 2): what the CP and the GCVM fault latch held when the 500 ms watchdog gave up. In 245
// the ring, the IB1 address and the fault page all came out of the dump afterwards; none of it was in the live
// log, and there is no dump when the machine survives the TDR. Read-only, at DISPATCH_LEVEL in the watchdog
// DPC, outside wddm->Lock, once per timeout.
//
// Two honest limits of these reads, stated here so that nobody reads the line as more than it is:
//   - GRBM_STATUS_SE0 and the CP_IB*/CP_STAT family are banked by GRBM_GFX_INDEX. Reader admission excludes
//     a wave capture's bank selection; these reads use the bank the shim left behind.
//   - CP_IB1/CP_IB2 are the command processor's live fetch registers, so they describe where the CP is now,
//     not necessarily the timed-out job; the journal's BC250_PJ_GFX_SUBMIT record is what names the job.
static void WddmTimeoutSnapshot(_Inout_ BC250_DEVICE* Device, ULONG Seq, UINT Fence, UINT Node)
{
    static const struct { const char* Name; ULONG Offset; } registers[] = {
        { "CP_RB0_RPTR", BC250_REG_GC_CP_RB0_RPTR }, { "CP_RB0_WPTR", BC250_REG_GC_CP_RB0_WPTR },
        { "CP_IB1_BASE_LO", BC250_REG_GC_CP_IB1_BASE_LO }, { "CP_IB1_BASE_HI", BC250_REG_GC_CP_IB1_BASE_HI },
        { "CP_IB1_BUFSZ", BC250_REG_GC_CP_IB1_BUFSZ },
        { "CP_IB2_BASE_LO", BC250_REG_GC_CP_IB2_BASE_LO }, { "CP_IB2_BASE_HI", BC250_REG_GC_CP_IB2_BASE_HI },
        { "CP_IB2_BUFSZ", BC250_REG_GC_CP_IB2_BUFSZ },
        { "CP_STAT", BC250_REG_GC_CP_STAT }, { "CP_BUSY_STAT", BC250_REG_GC_CP_BUSY_STAT },
        { "CP_STALLED_STAT1", BC250_REG_GC_CP_STALLED_STAT1 },
        { "CP_STALLED_STAT2", BC250_REG_GC_CP_STALLED_STAT2 },
        { "CP_STALLED_STAT3", BC250_REG_GC_CP_STALLED_STAT3 },
        { "CP_CPF_STATUS", BC250_REG_GC_CP_CPF_STATUS }, { "CP_ME_CNTL", BC250_REG_GC_CP_ME_CNTL },
        { "GRBM_STATUS", BC250_REG_GC_GRBM_STATUS }, { "GRBM_STATUS2", BC250_REG_GC_GRBM_STATUS2 },
        { "GRBM_STATUS_SE0", BC250_REG_GC_GRBM_STATUS_SE0 },
        { "GCVM_FAULT_STATUS", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_STATUS },
        { "GCVM_FAULT_ADDR_LO32", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_LO32 },
        { "GCVM_FAULT_ADDR_HI32", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_HI32 },
    };
    // 21 registers, three to a line: seven lines in the ring per timeout, and a timeout already means the
    // device is finished for this start.
    ULONG values[21];
    ULONG i, refused = 0, status;
    ULONGLONG page;

    C_ASSERT(RTL_NUMBER_OF(registers) == RTL_NUMBER_OF(values));
    C_ASSERT(RTL_NUMBER_OF(values) % 3 == 0);
    if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {
        GuardLog("wddm: timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)", Seq);
        return;
    }
    if (!GfxWaveSampleBegin(Device)) {
        GuardLog("wddm: timeout seq %lu register snapshot skipped during wave capture", Seq);
        return;
    }
    for (i = 0; i < RTL_NUMBER_OF(values); i++)
        if (!NT_SUCCESS(MmioRead(Device, registers[i].Offset, &values[i]))) { values[i] = 0; refused++; }
    GfxWaveSampleEnd(Device);
    for (i = 0; i < RTL_NUMBER_OF(values); i += 3)
        GuardLog("wddm: timeout seq %lu fence %u node %u %s 0x%08X %s 0x%08X %s 0x%08X", Seq, Fence, Node,
                 registers[i].Name, values[i], registers[i + 1].Name, values[i + 1],
                 registers[i + 2].Name, values[i + 2]);
    // The latch of the first fault of a burst, decoded. ADDR_LO32/HI32 hold the page frame, not the byte
    // address (amdgpu gmc_v10_0 prints "page starting at"), so the page is the pair shifted by 12.
    status = values[18];
    page = (((ULONGLONG)values[20] << 32) | values[19]) << 12;
    GuardLog("wddm: timeout seq %lu fault cid %lu %s vmid %lu rw %lu perm 0x%lX walker 0x%lX more %lu "
             "mapping %lu page 0x%llX, %lu register(s) refused", Seq, BC250_GCVM_FAULT_CID(status),
             Bc250GfxhubClientName(BC250_GCVM_FAULT_CID(status)), BC250_GCVM_FAULT_VMID(status),
             BC250_GCVM_FAULT_RW(status), BC250_GCVM_FAULT_PERMISSIONS(status),
             BC250_GCVM_FAULT_WALKER_ERROR(status), BC250_GCVM_FAULT_MORE(status),
             BC250_GCVM_FAULT_MAPPING(status), page, refused);
    // KMD214: the latch names a VMID; with the pool that is not always the timed-out job's. Who held it.
    if (status != 0) GfxVmidReport(Device, "wddm: timeout latch", BC250_GCVM_FAULT_VMID(status));
}

// BD-114 (ANALYSIS.md 7.2): the progress token of node 0, one 64-bit value out of the things that move while a
// packet is healthy. Read at DISPATCH_LEVEL in the watchdog DPC, outside wddm->Lock, once per check.
//
// Two sources, and they answer different questions:
//   - the submission fence slot the CP writes. It moves when a packet retires, which is completion progress and
//     the only one of the two whose meaning is beyond doubt.
//   - the command processor's live fetch registers: the ring read pointer and the IB1/IB2 base and size pairs.
//     They move while the CP walks the ring and the indirect buffers. A single long packet alone on the ring -
//     the g12 arm of the two dumps, where SubmitSeq equalled the timed-out head's sequence - retires no fence
//     for hundreds of milliseconds, so the fence slot alone would say nothing about it.
// The honest limits of the second source are the ones WddmTimeoutSnapshot states above: the CP_IB* family is
// banked by GRBM_GFX_INDEX, so the sampler excludes wave capture, and those registers describe where the CP is now
// rather than the head job. Token changes reset our inactivity window without
// proving head progress; A/B/A/B activity can postpone this watchdog indefinitely.
// A healthy long shader can also keep a constant token. Windows' independent
// preemption timeout remains responsible for recovery; no ordering is guaranteed.
//
// A register the path refuses contributes its zero, and a mix collision is read as no progress, which is the
// behaviour of every build before this one.
static BOOLEAN WddmSubmitProgress(_Inout_ BC250_DEVICE* Device, _Out_ ULONGLONG* Token)
{
    static const ULONG registers[] = {
        BC250_REG_GC_CP_RB0_RPTR,
        BC250_REG_GC_CP_IB1_BASE_LO, BC250_REG_GC_CP_IB1_BUFSZ,
        BC250_REG_GC_CP_IB2_BASE_LO, BC250_REG_GC_CP_IB2_BUFSZ,
    };
    ULONGLONG token = BC250_SUBMIT_PROGRESS_SEED;
    ULONG value, i;

    if (!Token) return FALSE;
    *Token = 0;
    if (!Device) return FALSE;
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile))
    {
        if (GfxFenceObserved(Device, &value)) token = Bc250SubmitProgressMix(token, value);
        *Token = token;
        return TRUE;
    }
    // No waiting in the DPC. Leave the previous watchdog observation unchanged
    // if the capture owns the bank; its cleanup restores the bank before release.
    if (!GfxWaveSampleBegin(Device)) return FALSE;
    if (GfxFenceObserved(Device, &value)) token = Bc250SubmitProgressMix(token, value);
    for (i = 0; i < RTL_NUMBER_OF(registers); i++)
    {
        if (!NT_SUCCESS(MmioRead(Device, registers[i], &value))) value = 0;
        token = Bc250SubmitProgressMix(token, value);
    }
    GfxWaveSampleEnd(Device);
    *Token = token;
    return TRUE;
}

// ---- C48/C49: the two edges of a node's busy state ---------------------------------------------------------
//
// The project's goal is that the GPU must not wait. Offline analysis of RotTR sessions 418-420 found the 3D ring
// idle for a median 8 ms, 418 to 605 times per 105 s, with a dispatchable packet already queued and the gap
// ending within 300 us of a display VSync: 0.45 to 0.67 ms of every frame, and 59 to 64 % of all ring idle. It
// took a 3 GB event-trace dump per session to see that. The driver owns both edges of its own ring, so it can
// say the same number itself, in every workload, from the log summary: ring_gap.h holds the arithmetic and the
// 300 us definition, this is where the two edges are.
//
// Each edge exists in exactly one place, and both already run under Lock:
//   node 0: WddmRingHeadLocked below. The gfx completion queue going empty is the ring going idle; a submit
//           pushing onto an empty queue is the ring going busy. A retirement that leaves other jobs queued is
//           neither edge, and a second call while the ring is already idle must not restart the clock, which is
//           what Bc250RingGapOpen refuses.
//   node 1: the two assignments to PagingHwPending in WddmGpuFencePaging.
// The gfx ring is node 0's ring; if a packet of another node ever rode it, it would still occupy this ring, and
// this number is about the ring, not about the bookkeeping node.
static void WddmRingGapEdgeLocked(_Inout_ BC250_WDDM* Wddm, UINT Node, BOOLEAN Busy)
{
    LARGE_INTEGER qpc;

    if (Node >= BC250_WDDM_NODE_COUNT_MAX) return;
    qpc = KeQueryPerformanceCounter(NULL);       // callable at any IRQL, which is why the edges need nothing else
    if (Busy)
        (void)Bc250RingGapClose(&Wddm->RingGap[Node], (ULONGLONG)qpc.QuadPart,
                                (ULONGLONG)Wddm->RingGapFrequency.QuadPart,
                                (ULONGLONG)InterlockedCompareExchange64(&Wddm->RingGapLastVsyncQpc, 0, 0));
    else
        Bc250RingGapOpen(&Wddm->RingGap[Node], (ULONGLONG)qpc.QuadPart);
}

// Every vblank this driver acknowledged, whether or not the report that follows it is deferred: a deferred
// report still means the display reached its blanking interval, and that is what the pacing question is about.
// Interlocked rather than under Lock, because the VSync paths do not hold it.
static void WddmRingGapVsync(_Inout_ BC250_WDDM* Wddm)
{
    LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);

    InterlockedExchange64(&Wddm->RingGapLastVsyncQpc, qpc.QuadPart);
    InterlockedIncrement(&Wddm->RingGapVsyncStampsHw);   // so a vsync-ended count of 0 can be told from no stamp
}

// Caller owns Lock. Arm a ring's one-shot timer for the next look, unless it is already armed or the device is
// stopping. Wave 7A: arming only on idle->active (or after the DPC fired) keeps every submit behind an armed head
// off the global kernel timer wheel.
//
// UNDER THE LOCK, and this is not a style choice. WddmSuspendRetained sets Stopping and cancels this timer in one
// critical section; WddmStop sets Stopping under the lock and cancels after releasing it (step 1 of its own
// comment). Either shape is safe only for an arm that holds the same lock: such an arm is either before the
// Stopping store, and is then taken back by the cancel, the KeRemoveQueueDpc and the KeFlushQueuedDpcs that
// follow it, or after it, and then reads Stopping as TRUE and does not arm at all. An arm outside the lock has
// neither guarantee: it can read Stopping as FALSE and still call KeSetTimer after the cancel, the
// KeRemoveQueueDpc and the KeFlushQueuedDpcs - on a KTIMER and a KDPC that live inside the BC250_WDDM allocation
// WddmStop then frees. KeSetTimer and KeCancelTimer both run at IRQL <= DISPATCH_LEVEL, which is where this lock
// is held, so the invariant costs nothing.
static void WddmRingTimerArmLocked(_Inout_ BC250_WDDM* Wddm, _Inout_ BC250_WDDM_RING* Ring)
{
    LARGE_INTEGER due;
    ULONG tick;

    if (Ring->TimerArmed || Wddm->Stopping) return;
    tick = Wddm->SubmitTickMs != 0ul ? Wddm->SubmitTickMs : 1ul;
    due.QuadPart = -10000ll * (LONGLONG)tick;
    Ring->TimerArmed = TRUE;
    KeSetTimer(&Ring->Timer, due, &Ring->Dpc);
}

// Caller owns Lock. The undo of the arm above: the flag and the timer always move together, so that no path
// leaves the flag set over a cancelled timer and refuses the next arm.
static void WddmRingTimerCancelLocked(_Inout_ BC250_WDDM_RING* Ring)
{
    Ring->TimerArmed = FALSE;
    KeCancelTimer(&Ring->Timer);
}

// Caller owns Lock. Node 0 alone. BD-114 (ANALYSIS.md 7.3): the budget belongs to the job AT THE HEAD and is
// stamped when it gets there, not when it was written to the ring. Until 0.7.216.27 the stamp was the ring write,
// so a packet behind six others on this seven-deep queue could have its whole budget spent queueing - which is the
// half of the defect the q27 dump needed (the g12 dump's queue held exactly one job, so it needed 7.1 and 7.2
// instead).
//
// A job that already carries a deadline keeps it, which is the rule this function has always stated - appending
// work must not extend a hung job's watchdog - and is now also what stops a queued job from being charged for
// its wait. What a push behind a running head MAY move is the moment the watchdog next looks, because the look is
// a fixed cadence and not a fresh budget: the deadline is absolute and the staleness window keeps accumulating
// across a deferred check, so the cost of a deferral is one tick of detection latency, and the queue is
// BC250_GFX_PENDING_MAX deep, so it is bounded. In exchange the head step keeps the property it
// had before BD-114 - it leaves the timer armed whenever a head exists - instead of making the watchdog depend on
// an unbroken chain of DPC self-re-arms.
static void WddmGfxHeadStampLocked(_Inout_ BC250_WDDM* Wddm, _Inout_ BC250_GFX_COMPLETION* Job)
{
    ULONGLONG now;

    Wddm->HwSeq = Job->Seq;
    Wddm->HwFence = Job->Fence;
    Wddm->HwNode = Job->Node;
    now = KeQueryInterruptTime();
    if (Job->Deadline == 0ull)
    {
        // A NEW head. One moment supplies 7.3's stamp, 7.2's window and the queue-wait measurement, so the three
        // can never disagree about when this job started running.
        Job->HeadSince = now;
        Job->Deadline = Bc250SubmitHeadDeadline(Job->Deadline, now, Wddm->SubmitBudgetMs);
        // What the job spent waiting, measured: the term section 4.2 of the analysis could not separate.
        if (Job->Submitted != 0ull && now > Job->Submitted)
        {
            LONG queued = (LONG)Bc250SubmitElapsedMs(Job->Submitted, now);
            if (queued > Wddm->SubmitQueueMaxMs) Wddm->SubmitQueueMaxMs = queued;
        }
        Bc250SubmitWatchdogArm(&Wddm->SubmitWatchdog, now);
    }
}

// Caller owns Lock. The head of a ring's queue decides the ring-gap edge, the head sequence of the lockless fence
// peek and the timer. Node 0 adds the watchdog stamp above; node 2 has no watchdog, only the poll timer, so it
// stamps nothing but the moment the job reached the head (docs/design/compute-node.md).
static void WddmRingHeadLocked(_Inout_ BC250_WDDM* Wddm, UINT Node)
{
    BC250_WDDM_RING* ring = WddmRing(Wddm, Node);
    BC250_GFX_COMPLETION* job = Bc250GfxQueueHead(&ring->Pending);
    const BOOLEAN watchdog = (Node != BC250_WDDM_NODE_COMPUTE);

    WddmRingGapEdgeLocked(Wddm, Node, job != NULL);
    if (!job)
    {
        WriteRelease(&ring->HeadSeq, 0);
        WddmRingTimerCancelLocked(ring);
        if (watchdog) Bc250SubmitWatchdogIdle(&Wddm->SubmitWatchdog);    // no head: no window to judge
        return;
    }
    WriteRelease(&ring->HeadSeq, (LONG)job->Seq);
    if (watchdog) WddmGfxHeadStampLocked(Wddm, job);
    else if (job->HeadSince == 0ull) job->HeadSince = KeQueryInterruptTime();
    WddmRingTimerArmLocked(Wddm, ring);
}

// Has the fence of a ring's head arrived, on its own fence slot? Node 2 reads the compute slot (gfx.c slot 11).
static BOOLEAN WddmRingFenceArrived(_Inout_ BC250_DEVICE* Device, UINT Node, ULONG Seq)
{
    return Node == BC250_WDDM_NODE_COMPUTE ? GfxComputeFenceArrived(Device, Seq) : GfxFenceArrived(Device, Seq);
}

// Retire every job of one ring whose fence has arrived, oldest first, and publish the newest fence they retire.
// Called from the IH DPC (pnp.c), from the submit itself and from the ring's own timer, at <= DISPATCH_LEVEL.
static void WddmRingFenceCore(_Inout_ BC250_DEVICE* Device, UINT Node, BOOLEAN QueueReport)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BC250_WDDM_RING* ring;
    BOOLEAN done = FALSE;
    UINT fence = 0, node = 0;
    KIRQL irql;
    BC250_GFX_COMPLETION* job;
    ULONG headSeq;

    if (wddm == NULL) return;
    // Node 2 exists only where the gates opened it; without it there is no compute ring to read.
    if (Node == BC250_WDDM_NODE_COMPUTE && wddm->NodeCount <= BC250_WDDM_NODE_COMPUTE) return;
    ring = WddmRing(wddm, Node);
    // Wave 8C: skip wddm->Lock when the queue is empty or the head fence has not arrived yet. HeadSeq is written
    // under Lock in WddmRingHeadLocked (and cleared in WddmAdapterReset); valid in-flight sequences are always
    // non-zero (gfx.c).
    headSeq = (ULONG)ReadAcquire(&ring->HeadSeq);
    if (headSeq == 0 || !WddmRingFenceArrived(Device, Node, headSeq)) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    while (!wddm->Recovery[Node].ResetActive &&
           (job = Bc250GfxQueueHead(&ring->Pending)) != NULL &&
           WddmRingFenceArrived(Device, Node, job->Seq))
    {
        done = TRUE;
        node = job->Node;
        fence = job->ReportFence;
        HipJournalComplete(job->HipJournalId);
        Bc250GfxQueuePop(&ring->Pending);
        if (!ring->Pending.Count && ring->DeferredValid) {
            fence = ring->DeferredFence;
            ring->DeferredValid = FALSE;
        }
        WddmRecordCompletionLocked(wddm, fence, node);
    }
    if (done) WddmRingHeadLocked(wddm, Node);
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (!done) return;
    // KMD196: a completion-queue slot was freed, which is the other thing a held submission can be waiting for
    // (BC250_GFX_PENDING_MAX in WddmRingSubmitIbs). gfx.c signals the fence itself; this signals the queue.
    GfxRetireSignal(Device);
    if (Bc250LogFirst(InterlockedIncrement(&ring->Completed), BC250_WDDM_LOG_CALLS))
    {
        if (Node == BC250_WDDM_NODE_COMPUTE)
            GuardLog("wddm: compute fence arrived, reporting fence %u node %u", fence, node);
        else
            GuardLog("wddm: hardware fence arrived, reporting fence %u", fence);
    }
    if (QueueReport) WddmQueueReport(wddm);
}

void WddmGpuFence(_Inout_ BC250_DEVICE* Device)
{
    WddmRingFenceCore(Device, BC250_WDDM_NODE_3D, TRUE);
}

void WddmGpuFenceCompute(_Inout_ BC250_DEVICE* Device)
{
    WddmRingFenceCore(Device, BC250_WDDM_NODE_COMPUTE, TRUE);
}

// The ring channel of a node that runs IBs. Used where the two paths are otherwise one: the UMD submit with its
// hold, ResetEngine and the adapter reset.
static void WddmRingFence(_Inout_ BC250_DEVICE* Device, UINT Node)
{
    WddmRingFenceCore(Device, Node, TRUE);
}

// Caller holds Lock. Latch one observation per head in the current recovery
// epoch. This must not change a fence, admission gate or health witness.
static BOOLEAN WddmLatchSubmitDiagnosticLocked(BC250_WDDM* Wddm, ULONGLONG Epoch)
{
    if (Wddm->Stopping ||
        !Bc250HangTimeoutCurrent(&Wddm->Recovery[BC250_WDDM_NODE_3D], Epoch)) return FALSE;
    if (Wddm->SubmitWatchdog.SnapshotTaken) return FALSE;
    Wddm->SubmitWatchdog.SnapshotTaken = 1;
    return TRUE;
}

static KDEFERRED_ROUTINE WddmSubmitDpcRoutine;
static KDEFERRED_ROUTINE WddmSubmitDpcCheck;
static void WddmSubmitDpcCheck(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_WDDM* wddm;
    BOOLEAN timedOut = FALSE, rearm = FALSE, progressAvailable;
    UINT fence = 0, node = 0;
    ULONG seq = 0, process = 0, contextFlags = 0, vmid = 0;
    ULONG headMs = 0, queuedMs = 0, staleMs = 0, budgetMs = 0;
    ULONGLONG context = 0, now, progress, age = 0, epoch;
    ULONG sampledSeq;
    KIRQL irql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (device == NULL || (wddm = (BC250_WDDM*)device->Wddm) == NULL) return;
    // The one-shot timer of node 0 just fired, so clear its armed flag before polling fences.
    KeAcquireSpinLock(&wddm->Lock, &irql);
    wddm->Gfx.TimerArmed = FALSE;
    KeReleaseSpinLock(&wddm->Lock, irql);
    WddmGpuFence(device);               // late is still arrived
    KeAcquireSpinLock(&wddm->Lock, &irql);
    epoch = wddm->Recovery[BC250_WDDM_NODE_3D].Epoch;
    sampledSeq = wddm->HwSeq;
    if (wddm->Stopping || wddm->Recovery[BC250_WDDM_NODE_3D].ResetActive) {
        KeReleaseSpinLock(&wddm->Lock, irql);
        return;
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
    // BD-114 (ANALYSIS.md 7.2): what the hardware is doing, read BEFORE the lock, because it costs register
    // reads. A watchdog that knows only the wall clock cannot tell a long healthy job from a dead one; this is
    // the only input that can. The token is read as "progress observed" whenever it changes at all, which is the
    // conservative direction. Token activity can belong to other work; it does not
    // prove head-job progress. This clock and Windows' preemption clock differ.
    progressAvailable = WddmSubmitProgress(device, &progress);
    now = KeQueryInterruptTime();
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (wddm->Stopping || sampledSeq != wddm->HwSeq ||
        !Bc250HangTimeoutCurrent(&wddm->Recovery[BC250_WDDM_NODE_3D], epoch)) {
        if (WddmRingPendingLocked(wddm, BC250_WDDM_NODE_3D) &&
            !wddm->Recovery[BC250_WDDM_NODE_3D].ResetActive)
            WddmRingTimerArmLocked(wddm, &wddm->Gfx);
        KeReleaseSpinLock(&wddm->Lock, irql);
        return;
    }
    budgetMs = wddm->SubmitBudgetMs;
    if (WddmRingPendingLocked(wddm, BC250_WDDM_NODE_3D) && !wddm->WatchdogFaulted[wddm->HwNode])
    {
        const BC250_GFX_COMPLETION* head = Bc250GfxQueueHead(&wddm->Gfx.Pending);
        int stale = 0;
        if (progressAvailable) {
            stale = Bc250SubmitWatchdogCheck(&wddm->SubmitWatchdog, progress, now,
                                            10000ull * (ULONGLONG)budgetMs, &age);
            switch (wddm->SubmitWatchdog.LastObservation) {
            case BC250_SUBMIT_OBSERVATION_PRIME: wddm->SubmitPrimes++; break;
            case BC250_SUBMIT_OBSERVATION_ACTIVITY: wddm->SubmitActivityChanges++; break;
            case BC250_SUBMIT_OBSERVATION_GAP_RESET: wddm->SubmitGapResets++; break;
            default: break;
            }
        }

        // Both, not either: the staleness window alone already implies the deadline (the window opens no earlier
        // than the head stamp), and saying so twice means no refactor of one can fault a job before its budget.
        if (stale && head != NULL && now >= head->Deadline)
        {
            timedOut = WddmLatchSubmitDiagnosticLocked(wddm, epoch);
            fence = wddm->HwFence;
            node = wddm->HwNode;
            seq = wddm->HwSeq;
            context = head->Context;            // KMD193: read under the lock, logged outside it
            process = head->ProcessId;
            contextFlags = head->ContextFlags;
            vmid = head->Vmid;
            headMs = Bc250SubmitElapsedMs(head->HeadSince, now);
            queuedMs = head->Submitted != 0ull ? Bc250SubmitElapsedMs(head->Submitted, head->HeadSince) : 0ul;
            staleMs = (ULONG)(age / 10000ull);
            // The job stays on the queue: a timeout is not a hardware completion.
        }
        if (head != NULL)
        {
            LONG held;

            rearm = !wddm->Stopping;
            if (head->HeadSince != 0ull)
            {
                held = (LONG)Bc250SubmitElapsedMs(head->HeadSince, now);
                if (held > wddm->SubmitHeadMaxMs) wddm->SubmitHeadMaxMs = held;
            }
        }
    }
    // The re-arm is INSIDE the critical section, and WddmRingTimerArmLocked says why. The DPC owns its own cadence
    // inside a head's budget: a head change re-arms it from the new stamp (WddmRingHeadLocked), an empty queue
    // cancels it.
    if (rearm && !wddm->Gfx.TimerArmed)
    {
        wddm->SubmitRearms++;                   // under the lock, like the two high-water marks beside it
        WddmRingTimerArmLocked(wddm, &wddm->Gfx);
    }
    wddm->SubmitChecks++;
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (!timedOut) return;
    // Diagnostic only: preserve admission, deferred work and real fence retirement.
    // The scheduler's preemption clock, not this sampled inactivity, owns TDR.
    InterlockedIncrement(&wddm->HwTimeouts);
    // BD-114 (ANALYSIS.md 7.7): the measured numbers, not the constant. Until 0.7.216.27 this line printed the
    // budget itself, so "after 500 ms" meant "after at least 500 ms, by an unknown amount" and the offline
    // analysis of two bugchecks could bound a packet's duration but never measure one. Three numbers now:
    // head is how long the job has been at the head of the ring, queued how long it waited behind others before
    // that, and stale how long the progress token stood still - the quantity the watchdog actually judged.
    GuardLog("wddm: submit diagnostic v2 seq %lu fence %u: observed inactivity, admission unchanged", seq, fence);
    GuardLog("wddm: timeout measured: head %lu ms, queued %lu ms, stale %lu ms, budget %lu ms", headMs, queuedMs,
             staleMs, budgetMs);
    // KMD193: who the job belonged to, then what the hardware held. Both once per timeout; the identity comes
    // out of the queue entry, which keeps it from the submit (bsod-245 items 2 and 4).
    // KMD214: and the VMID it ran at, with that VMID's tenants (the pool may have recycled it since).
    GuardLog("wddm: timeout seq %lu fence %u node %u vmid %lu ctx 0x%llX pid %lu ctxflags 0x%lX", seq, fence, node,
             vmid, context, process, contextFlags);
    if (Bc250LogFirst(InterlockedIncrement(&wddm->FaultSnapshots), BC250_WDDM_LOG_CALLS))
    {
        GfxVmidReport(device, "wddm: timeout job", vmid);
        WddmTimeoutSnapshot(device, seq, fence, node);
    }
    // No DMA_COMPLETED or preemption notification is synthesized here.
}

// Progress record around the check, outside it so that none of its early returns can skip the exit (hang.c).
static void WddmSubmitDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    ProgressEnter(ProgressSiteSubmitWatchdogDpc);
    WddmSubmitDpcCheck(Dpc, Context, Arg1, Arg2);
    ProgressExit(ProgressSiteSubmitWatchdogDpc, 0);
}

// KMD193: values only, copied once here, so that the ring, the journal and the pending queue all name the
// same context without gfx.c ever holding a pointer to a WDDM object.
static BC250_GFX_SUBMIT_IDENTITY WddmSubmitIdentity(_In_ const BC250_WDDM_OBJECT* Context, UINT FenceId, UINT Node)
{
    BC250_GFX_SUBMIT_IDENTITY identity;
    identity.Context = (ULONGLONG)(ULONG_PTR)Context;
    identity.ContextSerial = Context->Serial;
    identity.ProcessId = Context->CreatorProcessId;
    identity.ContextFlags = (Context->UmdContext ? BC250_PJ_CTX_UMD : 0u) |
                            (Context->SystemContext ? BC250_PJ_CTX_SYSTEM : 0u);
    identity.Fence = FenceId;
    identity.Node = Node;
    return identity;
}

// The ring write of one IB node, on its own ring, queue, mutex and fence (gfx.c GfxSubmitIbs for node 0,
// GfxSubmitComputeIbs for node 2, slot 11). PASSIVE_LEVEL (SubmitCommandVirtual). The answers of gfx.c's submit
// functions, and the same for the queue here:
//   STATUS_SUCCESS       the job is on the ring and its completion comes by itself.
//   STATUS_DEVICE_BUSY   work in flight holds the ring, the VMIDs or the completion queue: a later try can succeed.
//   any other status     the ring is closed or the job is wrong: a later try does not help.
//
// Node 0 asks for BC250_VMID_AUTO and lets gfx.c choose (KMD214, vmid_pool.h); node 2's own submit always does.
static NTSTATUS WddmRingSubmitIbs(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm,
                                  _In_ const BC250_WDDM_OBJECT* Context,
                                  _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                                  UINT FenceId, UINT Node, ULONGLONG HipId)
{
    BC250_WDDM_RING* ring = WddmRing(Wddm, Node);
    const BOOLEAN compute = (Node == BC250_WDDM_NODE_COMPUTE);
    ULONG seq = 0, vmid = 0;
    NTSTATUS status;
    KIRQL irql;
    BC250_GFX_SUBMIT_IDENTITY identity;

    if (Ibs == NULL || NumIbs == 0 || NumIbs > BC250_GFX_SUBMIT_MAX_IBS) return STATUS_INVALID_PARAMETER;
    identity = WddmSubmitIdentity(Context, FenceId, Node);
    ExAcquireFastMutex(&ring->SubmitMutex);
    WddmRingFence(Device, Node);
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (Wddm->Stopping || Wddm->WatchdogFaulted[Node]) status = STATUS_DEVICE_NOT_READY;
    else status = ring->Pending.Count < BC250_GFX_PENDING_MAX ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    KeReleaseSpinLock(&Wddm->Lock, irql);
    if (!NT_SUCCESS(status)) { ExReleaseFastMutex(&ring->SubmitMutex); return status; }
    status = compute ? GfxSubmitComputeIbs(Device, Context->RootPhysical, Ibs, NumIbs, &identity, &seq, &vmid)
                     : GfxSubmitIbs(Device, BC250_VMID_AUTO, Context->RootPhysical, Ibs, NumIbs, &identity, &seq,
                                    &vmid);
    if (!NT_SUCCESS(status))
    {
        ExReleaseFastMutex(&ring->SubmitMutex);
        if (status != STATUS_DEVICE_BUSY && Bc250LogFirst(InterlockedIncrement(&ring->Refused), BC250_WDDM_LOG_CALLS))
        {
            if (compute)
                GuardLog("wddm: compute ring refused 0x%08X (fence %u, va 0x%llX, %u bytes, %u ibs): NOT completed",
                         status, FenceId, Ibs[0].GpuAddress, Ibs[0].SizeBytes, NumIbs);
            else
                GuardLog("wddm: ring refused 0x%08X (fence %u, va 0x%llX, %u bytes, %u ibs): NOT completed", status,
                         FenceId, Ibs[0].GpuAddress, Ibs[0].SizeBytes, NumIbs);
        }
        return status;
    }
    HipJournalSubmitted(HipId, seq, vmid, Context->RootPhysical);
    // BD-114 (ANALYSIS.md 7.3): the ring write is recorded, not charged. WddmGfxHeadStampLocked stamps the
    // deadline when this job reaches the head, so the budget pays for execution and not for the queue. Until then
    // Deadline and HeadSince are 0, as each field that this list does not name.
    const BC250_GFX_COMPLETION job = {
        .Seq = seq,
        .Fence = FenceId,
        .ReportFence = FenceId,
        .Node = Node,
        .Context = identity.Context,
        .ProcessId = identity.ProcessId,
        .ContextFlags = identity.ContextFlags,
        .Vmid = vmid,
        .HipJournalId = HipId,
        .Submitted = KeQueryInterruptTime(),
    };
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    // A software-only fence between two HW jobs belongs to the older tail,
    // never to the new job or to the oldest unrelated completion.
    if (ring->DeferredValid && ring->Pending.Count) {
        Bc250GfxQueueTail(&ring->Pending)->ReportFence = ring->DeferredFence;
        ring->DeferredValid = FALSE;
    }
    (void)Bc250GfxQueuePush(&ring->Pending, job);   // reserved by the ring's own submit mutex
    WddmRingHeadLocked(Wddm, Node);
    KeReleaseSpinLock(&Wddm->Lock, irql);
    ExReleaseFastMutex(&ring->SubmitMutex);
    if (Bc250LogFirst(InterlockedIncrement(&ring->Submitted), BC250_WDDM_LOG_CALLS))
    {
        if (compute)
            GuardLog("wddm: fence %u on compute ring: seq %u, vmid %u, root 0x%llX, va 0x%llX, %u B (%u ibs)",
                     FenceId, seq, vmid, Context->RootPhysical, Ibs[0].GpuAddress, Ibs[0].SizeBytes, NumIbs);
        else
            GuardLog("wddm: fence %u on gfx ring: seq %u, vmid %u, root 0x%llX, va 0x%llX, %u B (%u ibs)",
                     FenceId, seq, vmid, Context->RootPhysical, Ibs[0].GpuAddress, Ibs[0].SizeBytes, NumIbs);
    }
    WddmRingFence(Device, Node);
    return STATUS_SUCCESS;
}

// ---- KMD196: the held submission ------------------------------------------------------------------------------
//
// gfx.c SubmitIbsLocked never changes the root of a VMID whose job has not retired. With EnableVmidPool 0 every job
// runs at VMID 1, so a submission that arrives while another process's job is on the ring is refused and has to
// wait for that job's fence; with the pool (KMD214) it is refused only when no VMID of the pool is free. Every
// submission waits in WddmSubmitHeld, so there is one definition of what "held" means, one deadline and one set of
// counters.
//
// The wait has two phases, and the order is what the measurement of sessions 313/314 dictates (both aligned to
// the microsecond against dxgkrnl ETW):
//
//   - DWM's composition job is 0.29 ms long (p10-p90 0.26-0.31).
//   - dxgkrnl's node-0 worker calls SubmitCommand for the game's next packet 0.14 ms after that job started,
//     which is about 0.13 ms BEFORE DWM's completion interrupt. So at the moment of the refusal the blocking
//     job has roughly 0.13 ms left to run.
//   - The KeDelayExecutionThread(1 ms) this replaces actually lasted p50 4.2 ms / p90 5.6 ms in the HIGH
//     session and p50 2.3 / p90 14.2 ms in the LOW one: a relative sleep expires on a clock tick, so the
//     "1 ms" was a tick, not a millisecond. Readied-to-running was only 0.04-0.06 ms, so nothing was starved
//     of CPU - the timer simply fired late.
//   - Cost: 4.7 ms per DWM-to-game handover, 0.6-1.0 holds a frame, 2.9-4.0 ms of GFX idle a frame.
//
// Phase 1 is therefore a bounded spin of BC250_WDDM_HOLD_SPIN_US, which is long enough to cover that 0.13 ms
// several times over and short enough to be cheap: a submission caught here costs no context switch at all and
// no timer at all. Phase 2 is the event wait, for the cases the spin does not catch - a longer blocking job, a
// queue slot, several waiters - with a BC250_WDDM_HOLD_WAIT_MS fallback timeout so that a lost end-of-pipe
// interrupt still ends the wait. A bare KeDelayExecutionThread appears nowhere in either phase.
//
// The spin runs at APC_LEVEL or below, never at DISPATCH_LEVEL, so the fence DPC that ends it can preempt this
// thread on the same core; and every try reads the fence page directly, so the spin does not actually depend on
// that DPC being scheduled at all.
#define BC250_WDDM_HOLD_SPIN_US 500     // phase 1 budget: the blocking job has ~130 us left at the refusal
#define BC250_WDDM_HOLD_SPIN_STEP_US 20 // one stall between retries; 25 retries fill the budget
#define BC250_WDDM_HOLD_WAIT_MS 1       // phase 2 fallback only; the event normally wakes it first

static const char* const g_WddmHoldBucketNames[BC250_WDDM_HOLD_BUCKETS] = {
    "<100", "100", "200", "500", "1k", "2k", "5k", "10k", "20k+"
};

// WddmSummaryOf prints the nine buckets by name in one line, one argument pair each: adding a bucket means
// growing that line, so it is pinned here rather than left to be noticed in a log that silently lost a column.
C_ASSERT(BC250_WDDM_HOLD_BUCKETS == 9);

static ULONG WddmHoldBucket(ULONG HeldUs)
{
    if (HeldUs < 100) return 0;
    if (HeldUs < 200) return 1;
    if (HeldUs < 500) return 2;
    if (HeldUs < 1000) return 3;
    if (HeldUs < 2000) return 4;
    if (HeldUs < 5000) return 5;
    if (HeldUs < 10000) return 6;
    if (HeldUs < 20000) return 7;
    return 8;
}

typedef struct _BC250_WDDM_HOLD {
    ULONGLONG Deadline;                 // interrupt time; BC250_WDDM_HOLD_DEADLINE_MS, which BD-114 left at 500 ms
                                        // on purpose (this bounds a CPU wait, not the GPU's execution)
    LARGE_INTEGER Start;                // QPC at the first refusal, for the held time in microseconds
    LARGE_INTEGER Frequency;            // QPC frequency, read once with Start
    LONG Generation;                    // Device->GfxRetireGeneration as of the last condition test
    ULONG Spins;                        // phase 1 stalls
    ULONG EventWakes;
    ULONG TimeoutWakes;
} BC250_WDDM_HOLD;

// Microseconds since the first refusal. The frequency comes out of the same KeQueryPerformanceCounter call as
// Start, so this needs nothing from the adapter block and works before WddmStart has recorded a frequency.
static ULONG WddmHoldElapsedUs(_In_ const BC250_WDDM_HOLD* Hold)
{
    LONGLONG ticks = KeQueryPerformanceCounter(NULL).QuadPart - Hold->Start.QuadPart;

    if (ticks < 0 || Hold->Frequency.QuadPart <= 0) return 0;
    return (ULONG)((ULONGLONG)ticks * 1000000ull / (ULONGLONG)Hold->Frequency.QuadPart);
}

// Generation: Device->GfxRetireGeneration as of before the refused try.
static void WddmHoldBegin(_Out_ BC250_WDDM_HOLD* Hold, LONG Generation)
{
    Hold->Deadline = KeQueryInterruptTime() + 10000ull * BC250_WDDM_HOLD_DEADLINE_MS;
    Hold->Start = KeQueryPerformanceCounter(&Hold->Frequency);
    Hold->Generation = Generation;
    Hold->Spins = 0;
    Hold->EventWakes = 0;
    Hold->TimeoutWakes = 0;
}

// TRUE: something may have changed, try again. FALSE: the deadline passed, the adapter is stopping, or this thread
// may not wait - the caller makes its last try and gives up.
//
// Phase 2's shape: clear, then re-read the generation, then wait. A retirement after the caller's test has
// already bumped the generation, so this returns at once rather than waiting for a fence that has arrived; and
// a concurrent waiter's clear cannot swallow this one's wake, because the generation it reads has moved too.
// The event is a NotificationEvent on purpose: one retirement releases every held submission, and they then
// compete for the ring's submit mutex exactly as they competed for the ring before.
static BOOLEAN WddmHoldWait(_Inout_ BC250_DEVICE* Device, _In_opt_ BC250_WDDM* Wddm, _Inout_ BC250_WDDM_HOLD* Hold)
{
    LARGE_INTEGER timeout;
    LONG generation;
    NTSTATUS status;

    // A wait with a timeout needs APC_LEVEL or below, which the DDIs already check before they get here;
    // this is the bound restated where the waiting happens, not a new policy. It governs the spin as well: a
    // spin at DISPATCH_LEVEL could outlast the DPC that would end it.
    if (KeGetCurrentIrql() > APC_LEVEL) return FALSE;
    // Teardown: once Stopping is set the ring submits refuse every submission anyway, so waiting out the
    // remaining deadline would only delay the stop. WddmStop signals the event after setting it, so this is
    // observed on the first wake and not on a timeout.
    if (Wddm != NULL && WddmStopping(Wddm)) return FALSE;
    if (KeQueryInterruptTime() >= Hold->Deadline) return FALSE;

    // Phase 1. Measured by QPC, not by counting stalls: KeStallExecutionProcessor is a lower bound on the
    // delay, so a counted budget would be a budget only on paper.
    if (WddmHoldElapsedUs(Hold) < BC250_WDDM_HOLD_SPIN_US)
    {
        KeStallExecutionProcessor(BC250_WDDM_HOLD_SPIN_STEP_US);
        Hold->Spins++;
        // The generation is refreshed so that phase 2, if it is reached, does not treat a retirement the spin
        // already saw as a reason to skip its wait.
        Hold->Generation = InterlockedCompareExchange(&Device->GfxRetireGeneration, 0, 0);
        return TRUE;
    }

    // Phase 2.
    KeClearEvent(&Device->GfxRetireEvent);
    generation = InterlockedCompareExchange(&Device->GfxRetireGeneration, 0, 0);
    if (generation != Hold->Generation)
    {
        Hold->Generation = generation;
        Hold->EventWakes++;
        return TRUE;
    }
    timeout.QuadPart = -10000ll * BC250_WDDM_HOLD_WAIT_MS;
    status = KeWaitForSingleObject(&Device->GfxRetireEvent, Executive, KernelMode, FALSE, &timeout);
    Hold->Generation = InterlockedCompareExchange(&Device->GfxRetireGeneration, 0, 0);
    if (status == STATUS_TIMEOUT) Hold->TimeoutWakes++;
    else Hold->EventWakes++;
    return TRUE;
}

// Once per submission that was held at all, whatever its outcome. Microseconds from QPC: the line this replaced
// printed the loop's iteration count as "1 ms" every time, which is why session 314's 4081 held submits all
// looked identical and none of them could be added up.
static void WddmHoldReport(_In_opt_ BC250_WDDM* Wddm, _In_ const BC250_WDDM_HOLD* Hold, UINT FenceId,
                           _In_z_ const char* What)
{
    ULONG held;
    LONG64 seen;

    if (Wddm == NULL || (Hold->Spins == 0 && Hold->EventWakes == 0 && Hold->TimeoutWakes == 0)) return;
    held = WddmHoldElapsedUs(Hold);
    InterlockedIncrement(&Wddm->SubmitHolds);
    InterlockedAdd64(&Wddm->SubmitHeldUs, (LONG64)held);
    InterlockedAdd64(&Wddm->SubmitHoldSpins, (LONG64)Hold->Spins);
    InterlockedAdd64(&Wddm->SubmitHoldEventWakes, (LONG64)Hold->EventWakes);
    InterlockedAdd64(&Wddm->SubmitHoldTimeoutWakes, (LONG64)Hold->TimeoutWakes);
    InterlockedIncrement(&Wddm->SubmitHeldHistogram[WddmHoldBucket(held)]);
    // A submission the spin caught never reached the event wait: counting those separately is how the lab run
    // tells "the spin was the right call" from "the spin only burned CPU".
    if (Hold->EventWakes == 0 && Hold->TimeoutWakes == 0) InterlockedIncrement(&Wddm->SubmitHoldSpinOnly);
    for (;;)
    {
        seen = InterlockedCompareExchange64(&Wddm->SubmitHeldMaxUs, 0, 0);
        if ((LONG64)held <= seen) break;
        if (InterlockedCompareExchange64(&Wddm->SubmitHeldMaxUs, (LONG64)held, seen) == seen) break;
    }
    // Uncapped, like the line it replaces: 4081 lines in 220 s is 18 a second, and the per-submission
    // distribution is the whole point of the comparison the summary counters only total up.
    GuardLog("wddm: %s submit fence %u held %lu us (%lu spins, %lu event, %lu timeout)",
             What, FenceId, held, Hold->Spins, Hold->EventWakes, Hold->TimeoutWakes);
}

// ---- WDDM node 2: the poll timer of the compute ring (docs/design/compute-node.md) ---------------------------
//
// Node 2 keeps node 0's channel above, on its own ring, queue, mutex and fence, and two things are left out on
// purpose. There is no diagnostic watchdog: a hang is the OS TDR's (BD-152), and ResetEngine node 2 is the
// recovery. Its timer only polls the fence while a job is at the head, so that a lost end-of-pipe interrupt
// cannot leave a finished job unreported.

static KDEFERRED_ROUTINE WddmComputeDpcRoutine;
static void WddmComputeDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_WDDM* wddm;
    KIRQL irql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (device == NULL || (wddm = (BC250_WDDM*)device->Wddm) == NULL) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    wddm->Compute.TimerArmed = FALSE;
    KeReleaseSpinLock(&wddm->Lock, irql);
    WddmGpuFenceCompute(device);
    KeAcquireSpinLock(&wddm->Lock, &irql);
    // A reset in progress ends with WddmRingHeadLocked, which arms the timer again if a head is left.
    if (WddmRingPendingLocked(wddm, BC250_WDDM_NODE_COMPUTE) &&
        !wddm->Recovery[BC250_WDDM_NODE_COMPUTE].ResetActive)
        WddmRingTimerArmLocked(wddm, &wddm->Compute);
    wddm->ComputePolls++;
    KeReleaseSpinLock(&wddm->Lock, irql);
}

// Submits, and waits out pressure up to the hold's deadline. APC_LEVEL or below. What names the caller in the
// held-submission line. Only STATUS_DEVICE_BUSY waits: the status is the answer of the try itself. A separate
// question about the ring can be out of date before the answer is used, and then a good command is refused and stays
// outstanding until the OS resets the engine.
// Each try reads the fence first, so a completion whose interrupt is lost still frees its slot.
static NTSTATUS WddmSubmitHeld(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WDDM_OBJECT* Context,
                               _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs, UINT FenceId,
                               UINT Node, ULONGLONG HipId, _In_z_ const char* What)
{
    // Before the first try, so that a retirement between that try and the first wait is not lost.
    const LONG generation = ReadAcquire(&Device->GfxRetireGeneration);
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BC250_WDDM_HOLD hold;
    BOOLEAN again;
    NTSTATUS status = WddmRingSubmitIbs(Device, wddm, Context, Ibs, NumIbs, FenceId, Node, HipId);

    if (status != STATUS_DEVICE_BUSY) return status;    // no clock is read for a submission that does not wait
    WddmHoldBegin(&hold, generation);
    do
    {
        again = WddmHoldWait(Device, wddm, &hold);
        status = WddmRingSubmitIbs(Device, wddm, Context, Ibs, NumIbs, FenceId, Node, HipId);
    } while (status == STATUS_DEVICE_BUSY && again);
    WddmHoldReport(wddm, &hold, FenceId, What);
    return status;
}

// The DMA buffers that the driver builds, one IB each. BGP1 may arrive in a burst when CDD stops pacing to vblank
// (M659), and a RenderGdi buffer arrives while DWM's job is still on the ring: an idle ring is no condition.
static BOOLEAN WddmSubmitHeldHardware(_Inout_ BC250_DEVICE* Device, _In_ const BC250_WDDM_OBJECT* Context,
                                      ULONGLONG GpuVa, ULONG Bytes, UINT FenceId, UINT Node, _In_z_ const char* What)
{
    BC250_GFX_IB_DESC ib;

    ib.GpuAddress = GpuVa;
    ib.SizeBytes = Bytes;
    return NT_SUCCESS(WddmSubmitHeld(Device, Context, &ib, 1u, FenceId, Node, 0, What));
}

// ---- ADR 0008 stage D: node 1's own hardware channel ------------------------------------------------------------
//
// A parallel channel to stage C's above, not a generalization of it: WddmSubmitPagingHardware runs at
// DISPATCH_LEVEL (Bc250WddmSubmitCommand, exactly, design note section 4), where WddmSubmitHardware runs at
// PASSIVE_LEVEL (SubmitCommandVirtual) and may call GfxSubmitIbs's GartLock-taking path; this one calls
// GfxSubmitPaging instead, which takes no lock beyond gfx.c's own Sdma0RingLock. The two channels fail
// independently: a node-1 timeout calls GfxPagingSubmitFail, never GfxSubmitFail, and vice versa.

// A drain that stopped at its quota may leave the head queued with no packet in flight, so no interrupt will come
// for it: the next invocation has to be arranged here. A timer rather than KeInsertQueueDpc: a DPC
// queued from a DPC can run in the same DPC drain, with no return to PASSIVE_LEVEL in between. A relative due time
// of -1 asks for the earliest expiry; it does not promise that threads run before it, nor any bound on latency
// under load; both are left to measurement. Armed under Lock against Stopping, like every other timer of this
// file, so WddmStop's cancel is final.
static void WddmRequeuePagingDrain(_Inout_ BC250_WDDM* Wddm)
{
    LARGE_INTEGER due;
    KIRQL irql;

    due.QuadPart = -1;
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (!Wddm->Stopping) KeSetTimer(&Wddm->PagingDrainTimer, due, &Wddm->PagingDrainDpc);
    KeReleaseSpinLock(&Wddm->Lock, irql);
}

// Has node 1's in-flight fence arrived? Same shape as WddmGpuFence, called from the same places (the IH DPC,
// the submit itself, the watchdog), at <= DISPATCH_LEVEL.
// One GPU packet at a time preserves the shared temporary mapping window.
// Later OS packets retain their private command storage in FIFO order.
// KMD172: at most PAGING_DRAIN_QUOTA retirements per invocation (paging_drain.h). Until 171 a caller retired for
// as long as other callers kept publishing packets the GPU finished in between, at DISPATCH_LEVEL, with no bound.
static void WddmGpuFencePagingCore(_Inout_ BC250_DEVICE* Device, BOOLEAN QueueReport)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    unsigned retiredCount=0;
    ULONG iterations=0;
    PAGING_DRAIN_EXIT exitReason=PagingDrainExitIdle;
    if (!wddm) return;
    ProgressEnter(ProgressSitePagingDrain);
    for (;;) {
        BC250_PAGING_JOB* retired=NULL;
        BOOLEAN completed=FALSE, failed=FALSE;
        UINT fence=0;
        ULONG seq=0;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        ULONG labSeq=0;
#endif
        NTSTATUS status;
        KIRQL irql;
        LARGE_INTEGER due;
        PAGING_DRAIN_NEXT next;
        iterations++;
        KeAcquireSpinLock(&wddm->Lock,&irql);
        if (wddm->Stopping) {
            KeReleaseSpinLock(&wddm->Lock,irql);
            exitReason=PagingDrainExitStopping;
            break;
        }
        if (wddm->PagingHwPending && GfxPagingFenceArrived(Device,wddm->PagingHwSeq)) {
            retired=wddm->PagingHead;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            labSeq=wddm->PagingHwSeq;       // BD-235: the retired sequence, for the first-retired receipt
#endif
            wddm->PagingHwPending=FALSE;
            WddmRingGapEdgeLocked(wddm, BC250_WDDM_NODE_COPY, FALSE);   // C48: node 1's ring went idle
            KeCancelTimer(&wddm->PagingSubmitTimer);
            completed=TRUE;
        } else if (!wddm->PagingHwPending && wddm->PagingHead &&
                   !wddm->PreemptionPending[BC250_WDDM_NODE_COPY] &&
                   !wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY]) {
            BC250_PAGING_JOB* job=wddm->PagingHead;
            if (!job->ByteCount) {
                retired=job;
                completed=TRUE;
            } else {
                // Lock covers GPU publication and its CPU pending state together.
                // An immediate IH DPC cannot observe a half-published submission.
                status=GfxSubmitPaging(Device,job->Data,job->PrivateBytes,job->Start,
                    job->ByteCount,job->VirtualAddress,&seq);
                if (NT_SUCCESS(status)) {
                    wddm->PagingHwPending=TRUE;
                    WddmRingGapEdgeLocked(wddm, BC250_WDDM_NODE_COPY, TRUE);  // C48: node 1's ring went busy
                    wddm->PagingHwSeq=seq;
                    wddm->PagingHwFence=job->Fence;
                    PagingJournalStampSeq(Device,job->Fence,seq);
                    // BD-114: node 1 gets the same budget as node 0. A paging copy is not the hang class of
                    // the two dumps, but its refusal path is the same one-way door to a 0x116, and the
                    // argument of 7.1 - a private watchdog must not undercut the OS's own - does not care
                    // which ring the packet is on. Node 1 keeps the flat deadline: one copy is in flight at
                    // a time, so there is no queue wait to separate (7.3) and no ring of its own to read for
                    // progress (7.2).
                    wddm->PagingDeadline=KeQueryInterruptTime()+10000ull*wddm->SubmitBudgetMs;
                    wddm->PagingDiagnosticTaken=FALSE;
                    due.QuadPart=-10000ll*(LONGLONG)wddm->SubmitBudgetMs;
                    KeSetTimer(&wddm->PagingSubmitTimer,due,&wddm->PagingSubmitDpc);
                    InterlockedIncrement(&wddm->PagingHwSubmitted);
                } else {
                    failed=TRUE;
                    fence=job->Fence;
                    // Stop another caller from retrying this head before fail publication.
                    wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY]=TRUE;
                    InterlockedIncrement(&wddm->PagingHwRefused);
                    GuardLog("wddm: queued paging dispatch refused 0x%08X fence %u",status,fence);
                }
            }
        }
        if (completed) {
            fence=retired->Fence;
            wddm->PagingHead=retired->Next;
            if (!wddm->PagingHead) wddm->PagingTail=NULL;
            if (retired->ByteCount) InterlockedIncrement(&wddm->PagingHwCompleted);
            // Publishing completion can let another CPU reuse the OS buffer.
            // Clear borrowed ownership first and never touch that slot again.
            RtlZeroMemory(retired,sizeof(*retired));
            retired=NULL;
            WddmRecordCompletionLocked(wddm,fence,BC250_WDDM_NODE_COPY);
        }
        KeReleaseSpinLock(&wddm->Lock,irql);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if (completed && labSeq != 0 && InterlockedCompareExchange(&wddm->LabRetiredOnce, 1, 0) == 0) {
            GuardLog("lab: sdma0 first retired paging fence: seq %lu", labSeq);
            GfxLabSdmaReceipt(Device, "first retired", 0);
        }
#endif
        if (failed) WddmFailSubmission(Device,fence,BC250_WDDM_NODE_COPY);
        if (completed && QueueReport) WddmQueueReport(wddm);
        next=PagingDrainNext(&retiredCount,completed,PAGING_DRAIN_QUOTA);
        if (next==PagingDrainContinue) continue;
        if (next==PagingDrainYield) {
            WddmRequeuePagingDrain(wddm);
            exitReason=PagingDrainExitQuota;
        } else if (failed) exitReason=PagingDrainExitRefused;
        break;                  // no polling loop while the GPU is executing
    }
    ProgressDrainDone(iterations,retiredCount,(ULONG)exitReason);
    ProgressExit(ProgressSitePagingDrain,(LONG)exitReason);
}

void WddmGpuFencePaging(_Inout_ BC250_DEVICE* Device)
{
    WddmGpuFencePagingCore(Device, TRUE);
}

void WddmGpuFencesFromDpc(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    // When NotifyDpcInReport is enabled (default), WddmDpc publishes completions inline in this same DPC pass,
    // so skip queueing a redundant ReportDpc hop; when disabled (rollback switch), preserve ReportDpc queueing.
    BOOLEAN queueReport = (wddm == NULL || !wddm->NotifyDpcInReport);
    WddmRingFenceCore(Device, BC250_WDDM_NODE_3D, queueReport);
    WddmGpuFencePagingCore(Device, queueReport);
    WddmRingFenceCore(Device, BC250_WDDM_NODE_COMPUTE, queueReport);
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-235 (lab flavour only): what the paging SDMA held when the paging deadline passed. In BD-235 the paging fence
// stopped for 12 s and the log had only its number. Read only, at DISPATCH_LEVEL in the paging watchdog DPC,
// outside wddm->Lock, at most once per paging submission: PagingDiagnosticTaken is set when the deadline passes
// and cleared again when the next paging submission goes on the ring (WddmGpuFencePaging). All registers are on the
// READ_REG list, and none of them is banked by GRBM_GFX_INDEX, so no wave capture admission is needed. The reads
// are sequential CPU observations, not one atomic sample of the engine.
//   - The SDMA0 GFX queue carries the paging ring. RB_RPTR/WPTR are the engine's 64-bit byte pointers (the ring
//     offset is the pointer modulo the ring size) and RB_RPTR_FETCH the pointer it has fetched up to; IB_BASE,
//     IB_OFFSET, IB_RPTR and IB_SIZE describe the IB that the engine fetches now, which need not be the stopped
//     submission.
//   - The marker slot is the value of the last fence/poll barrier. A ring stopped on that poll shows a marker that
//     differs from the value the poll waits for.
static void WddmPagingTimeoutSnapshot(_Inout_ BC250_DEVICE* Device, ULONG Seq, UINT Fence)
{
    static const struct { const char* Name; ULONG Offset; } registers[] = {
        { "SDMA0_RB_RPTR", BC250_REG_GC_SDMA0_GFX_RB_RPTR }, { "SDMA0_RB_RPTR_HI", BC250_REG_GC_SDMA0_GFX_RB_RPTR_HI },
        { "SDMA0_RB_WPTR", BC250_REG_GC_SDMA0_GFX_RB_WPTR }, { "SDMA0_RB_WPTR_HI", BC250_REG_GC_SDMA0_GFX_RB_WPTR_HI },
        { "SDMA0_IB_BASE_LO", BC250_REG_GC_SDMA0_GFX_IB_BASE_LO },
        { "SDMA0_IB_BASE_HI", BC250_REG_GC_SDMA0_GFX_IB_BASE_HI },
        { "SDMA0_IB_OFFSET", BC250_REG_GC_SDMA0_GFX_IB_OFFSET }, { "SDMA0_IB_RPTR", BC250_REG_GC_SDMA0_GFX_IB_RPTR },
        { "SDMA0_IB_SIZE", BC250_REG_GC_SDMA0_GFX_IB_SIZE },
        { "SDMA0_CONTEXT_STATUS", BC250_REG_GC_SDMA0_GFX_CONTEXT_STATUS },
        { "SDMA0_STATUS", BC250_REG_GC_SDMA0_STATUS_REG }, { "SDMA0_STATUS1", BC250_REG_GC_SDMA0_STATUS1_REG },
        { "GCVM_FAULT_STATUS", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_STATUS },
        { "GCVM_FAULT_ADDR_LO32", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_LO32 },
        { "GCVM_FAULT_ADDR_HI32", BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_HI32 },
        { "SDMA0_RPTR_FETCH", BC250_REG_GC_SDMA0_RB_RPTR_FETCH },
        { "SDMA0_RPTR_FETCH_HI", BC250_REG_GC_SDMA0_RB_RPTR_FETCH_HI },
        { "SDMA0_RB_CNTL", BC250_REG_GC_SDMA0_GFX_RB_CNTL },
        { "SDMA0_WPTR_POLL_CNTL", BC250_REG_GC_SDMA0_GFX_RB_WPTR_POLL_CNTL },
    };
    // 19 registers: six lines of three and one of one, per timed-out paging submission. A
    // register that MmioRead refuses keeps the value 0 in its line, and its bit is clear in the validity mask
    // (bit n = registers[n] read), so an unread fault latch is never taken for "no fault".
    ULONG values[19];
    ULONG i, valid = 0, status, fenceSlot, markerSlot;
    ULONGLONG page;
    BOOLEAN slots;

    C_ASSERT(RTL_NUMBER_OF(registers) == RTL_NUMBER_OF(values));
    C_ASSERT(RTL_NUMBER_OF(values) < 32);
    if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {
        GuardLog("wddm: paging timeout seq %lu register snapshot skipped (non-GC10.1.3 profile)", Seq);
        return;
    }
    for (i = 0; i < RTL_NUMBER_OF(values); i++) {
        if (NT_SUCCESS(MmioRead(Device, registers[i].Offset, &values[i]))) valid |= 1ul << i;
        else values[i] = 0;
    }
    slots = GfxPagingSlots(Device, &fenceSlot, &markerSlot);
    for (i = 0; i + 3 <= RTL_NUMBER_OF(values); i += 3)
        GuardLog("wddm: paging timeout %s 0x%08X %s 0x%08X %s 0x%08X",
                 registers[i].Name, values[i], registers[i + 1].Name, values[i + 1],
                 registers[i + 2].Name, values[i + 2]);
    for (; i < RTL_NUMBER_OF(values); i++)
        GuardLog("wddm: paging timeout %s 0x%08X", registers[i].Name, values[i]);
    GuardLog("wddm: paging timeout validity mask 0x%05lX (bit n = register n read, %lu registers)", valid,
             (ULONG)RTL_NUMBER_OF(values));
    // The fault latch, decoded as in WddmTimeoutSnapshot: ADDR_LO32/HI32 hold the page frame.
    // Decoded only when all three latch registers were read.
    if ((valid & (7ul << 12)) == (7ul << 12)) {
        status = values[12];
        page = (((ULONGLONG)values[14] << 32) | values[13]) << 12;
        GuardLog("wddm: paging timeout fault cid %lu %s vmid %lu rw %lu page 0x%llX",
                 BC250_GCVM_FAULT_CID(status), Bc250GfxhubClientName(BC250_GCVM_FAULT_CID(status)),
                 BC250_GCVM_FAULT_VMID(status), BC250_GCVM_FAULT_RW(status), page);
    } else GuardLog("wddm: paging timeout fault latch not read (validity mask 0x%05lX)", valid);
    if (slots)
        GuardLog("wddm: paging timeout seq %lu fence %u: fence slot 0x%08X, marker slot 0x%08X",
                 Seq, Fence, fenceSlot, markerSlot);
    else GuardLog("wddm: paging timeout seq %lu: fence and marker slots not readable", Seq);
}
#endif

static KDEFERRED_ROUTINE WddmPagingSubmitDpcRoutine;
static KDEFERRED_ROUTINE WddmPagingSubmitDpcCheck;
static void WddmPagingSubmitDpcCheck(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_WDDM* wddm;
    BOOLEAN timedOut = FALSE;
    UINT fence = 0;
    ULONG seq = 0;
    KIRQL irql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (device == NULL || (wddm = (BC250_WDDM*)device->Wddm) == NULL) return;
    WddmGpuFencePaging(device);         // late is still arrived
    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (!wddm->Stopping && !wddm->Recovery[BC250_WDDM_NODE_COPY].ResetActive &&
        wddm->PagingHwPending && !wddm->PagingDiagnosticTaken &&
        !wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY] &&
        KeQueryInterruptTime()>=wddm->PagingDeadline)
    {
        timedOut = TRUE;
        fence = wddm->PagingHwFence;
        seq = wddm->PagingHwSeq;
        wddm->PagingDiagnosticTaken = TRUE;
        // Preserve PagingHwPending until a real fence or the OS recovery path.
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (!timedOut) return;
    // As on node 0, elapsed time is not evidence of a failed transfer.
    InterlockedIncrement(&wddm->PagingHwTimeouts);
    GuardLog("wddm: paging diagnostic v2 after %lu ms (sequence %u): fence %u pending, admission unchanged",
             wddm->SubmitBudgetMs, seq, fence);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    WddmPagingTimeoutSnapshot(device, seq, fence);   // BD-235: the SDMA state at the deadline
#endif
    // No completion report for a fence that has not arrived.
}

static void WddmPagingSubmitDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    ProgressEnter(ProgressSitePagingWatchdogDpc);
    WddmPagingSubmitDpcCheck(Dpc, Context, Arg1, Arg2);
    ProgressExit(ProgressSitePagingWatchdogDpc, 0);
}

// The quota requeue (WddmRequeuePagingDrain): one more drain invocation, a clock tick after the last one yielded.
static KDEFERRED_ROUTINE WddmPagingDrainDpcRoutine;
static void WddmPagingDrainDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (device == NULL) return;
    ProgressEnter(ProgressSitePagingDrainDpc);
    WddmGpuFencePaging(device);         // reads Device->Wddm itself: NULL once the stop has detached it
    ProgressExit(ProgressSitePagingDrainDpc, 0);
}

// Accept driver-built work independently of whether the preceding GPU packet
// has retired. Every builder reserves queue storage; submission never allocates.
static BOOLEAN WddmSubmitPagingHardwareRoot(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm,
    const void* PrivateData, ULONG PrivateBytes, ULONGLONG Start,
    ULONG ByteCount, BOOLEAN VirtualAddress, UINT FenceId, ULONGLONG Root)
{
    BC250_PAGING_JOB* job;
    KIRQL irql;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Device != NULL && Device->PhoenixKmd != NULL) {
        if (!PhoenixKmdIsLiveWddm(Device)) return FALSE;
        if (Wddm != NULL) {
            BOOLEAN closed;
            KeAcquireSpinLock(&Wddm->Lock, &irql);
            closed = (Wddm->Stopping || Wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY] ||
                      Wddm->AdapterResetWindow != 0 ||
                      Wddm->Recovery[BC250_WDDM_NODE_COPY].ResetActive != 0 ||
                      !PhoenixKmdIsLiveWddm(Device)) ? TRUE : FALSE;
            KeReleaseSpinLock(&Wddm->Lock, irql);
            if (closed) return FALSE;
        }
        return NT_SUCCESS(PhoenixWddmSubmitPaging(Device, PrivateData, (UINT)PrivateBytes, FenceId))
                   ? TRUE : FALSE;
    }
#endif
    if (!ByteCount || PrivateBytes>PAGING_PRIVATE_BUFFER_BYTES) return FALSE;
    job=(BC250_PAGING_JOB*)PagingPrivateQueueSlot((void*)PrivateData,PrivateBytes,
        Start,ByteCount,VirtualAddress);
    if (!job) return FALSE; // malformed or stale legacy records are not built here
    KeAcquireSpinLock(&Wddm->Lock,&irql);
    if (Wddm->Stopping || Wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY] || job->Borrowed) {
        KeReleaseSpinLock(&Wddm->Lock,irql);
        return FALSE;
    }
    if(VirtualAddress && !PagingPrivateBindRoot((void*)PrivateData,PrivateBytes,Start,ByteCount,Root)) {
        KeReleaseSpinLock(&Wddm->Lock,irql);
        return FALSE;
    }
    // All live slot ownership changes are serialized with queue retirement.
    // Replaying a still-owned start cannot overwrite its existing fence/link.
    job->Next=NULL;job->Borrowed=TRUE;
    job->Start=Start;job->ByteCount=ByteCount;job->PrivateBytes=PrivateBytes;
    job->Fence=FenceId;job->VirtualAddress=VirtualAddress;
    job->Data=(const UCHAR*)PrivateData;
    if (Wddm->PagingTail) Wddm->PagingTail->Next=job;
    else Wddm->PagingHead=job;
    Wddm->PagingTail=job;
    InterlockedIncrement(&Wddm->PagingQueueBorrowed);
    KeReleaseSpinLock(&Wddm->Lock,irql);
    WddmGpuFencePaging(Device);
    return TRUE;
}

static BOOLEAN WddmSubmitPagingHardware(BC250_DEVICE* Device, BC250_WDDM* Wddm,
    const void* PrivateData, ULONG PrivateBytes, ULONGLONG Start,
    ULONG ByteCount, BOOLEAN VirtualAddress, UINT FenceId)
{
    return WddmSubmitPagingHardwareRoot(Device,Wddm,PrivateData,PrivateBytes,Start,
        ByteCount,VirtualAddress,FenceId,0);
}

// Caller owns Lock and has observed no hardware packet or active submit. Windows
// resubmits preempted paging packets with their original fence IDs (Microsoft,
// display/gpu-preemption.md). Release only our borrowed queue links, not command
// payloads or OS storage, before reporting preemption. Never complete these jobs
// or restart them autonomously: the scheduler owns replay and its ordering.
static void WddmReleasePreemptedPagingLocked(BC250_WDDM* Wddm)
{
    while (Wddm->PagingHead) {
        BC250_PAGING_JOB* job=Wddm->PagingHead;
        Wddm->PagingHead=job->Next;
        RtlZeroMemory(job,sizeof(*job));
    }
    Wddm->PagingTail=NULL;
}

// The report side, at DISPATCH_LEVEL, with the DDI long returned. Completion first, then preemption: that order
// is what makes DmaPreempted.LastCompletedFenceId the fence dxgkrnl has just been told about, and it means a
// packet is never reported as completed after it has been declared preempted.
static KDEFERRED_ROUTINE WddmReportDpcRoutine;
static BOOLEAN WddmPublishReports(_Inout_opt_ BC250_DEVICE* device, BOOLEAN NotifyInPass)
{
    BC250_WDDM* wddm;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
    LONG fence;
    KIRQL reportIrql;
    UINT node;
    BOOLEAN reported = FALSE;       // C50: did this pass publish anything that now owes a DxgkCbNotifyDpc
    BOOLEAN pairInPass;             // C50: this pass pairs its own reports, so WddmReport need not queue the DPC

    if (device == NULL) return FALSE;
    wddm = (BC250_WDDM*)device->Wddm;
    if (wddm == NULL) return FALSE;
    if (WddmStopping(wddm)) return FALSE;
    // The same KDPC may be requeued from another processor while this invocation
    // reports to dxgkrnl. Keep publication and preemption ordered across invocations.
    KeAcquireSpinLock(&wddm->Lock, &reportIrql);
    if (!WddmHasPendingReportLocked(wddm))
    {
        KeReleaseSpinLock(&wddm->Lock, reportIrql);
        return FALSE;
    }
    if (wddm->ReportActive)
    {
        wddm->ReportAgain = TRUE;
        KeReleaseSpinLock(&wddm->Lock, reportIrql);
        return FALSE;
    }
    wddm->ReportActive = TRUE;
    pairInPass = wddm->NotifyDpcInReport;   // read once, so the whole pass has one shape even across a reload
    KeReleaseSpinLock(&wddm->Lock, reportIrql);

    // ADR 0008 stage D: both nodes' pending completion/preemption are checked, not only node 0's - the array
    // slot a gate-closed device never sets stays 0, so this loop reports nothing new for node 1 until the gate
    // opens and something actually submits to it (design note section 5).
    for (node = 0; node < BC250_WDDM_NODE_COUNT_MAX; node++)
    {
        KIRQL irql;
        BOOLEAN complete, preempt;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        BOOLEAN phoenixBusy = FALSE;
#endif
        UINT preemptFence = 0, lastFence = 0;
        BC250_LOG_RATE_NOTE preemptLogNote = { 0 };
        ULONG preemptLogOutcome = BC250_LOG_RATE_DROP;

        KeAcquireSpinLock(&wddm->Lock, &irql);
        if (wddm->Recovery[node].ResetActive) {
            KeReleaseSpinLock(&wddm->Lock, irql);
            continue;
        }
        complete = wddm->CompletionPending[node] != 0 && Bc250HangReportBegin(&wddm->Recovery[node]);
        fence = wddm->SubmittedFence[node];
        if (complete) wddm->CompletionPending[node] = 0;
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (complete)
        {
            RtlZeroMemory(&data, sizeof(data));
            data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
            data.DmaCompleted.SubmissionFenceId = (UINT)fence;
            data.DmaCompleted.NodeOrdinal = node;
            data.DmaCompleted.EngineOrdinal = 0;
            if (WddmReport(device, &data, NULL, pairInPass))
            {
                WddmPairingReport(wddm, FALSE);
                reported = TRUE;
                KeAcquireSpinLock(&wddm->Lock, &irql);
                InterlockedExchange(&wddm->LastCompletedFence, fence);
                InterlockedExchange(&wddm->LastReportedFence[node], fence);
                wddm->LastReportedValid[node] = TRUE;
                InterlockedExchange(&wddm->CompletionRetries[node], 0);
                Bc250HangReportEnd(&wddm->Recovery[node], (UINT)fence, TRUE, FALSE);
                KeReleaseSpinLock(&wddm->Lock, irql);
            }
            else
            {
                // The report did not reach dxgkrnl, so the fence it carried is not a fence dxgkrnl was told
                // about. Nothing advances here; the pending flag goes back and this pass asks for another one.
                // Bounded, because the failure modes are "the callbacks are gone" and "SynchronizeExecution
                // keeps failing", and a DPC that requeues itself for ever on either would be worse than a
                // dropped completion with a line in the log.
                BOOLEAN retry;

                KeAcquireSpinLock(&wddm->Lock, &irql);
                retry = (InterlockedIncrement(&wddm->CompletionRetries[node]) <= BC250_WDDM_REPORT_RETRY_MAX);
                if (retry)
                {
                    wddm->CompletionPending[node] = 1;
                    wddm->ReportAgain = TRUE;
                }
                else InterlockedIncrement(&wddm->CompletionsDropped[node]);
                Bc250HangReportEnd(&wddm->Recovery[node], (UINT)fence, FALSE, !retry);
                KeReleaseSpinLock(&wddm->Lock, irql);
                GuardLog("wddm: completion report node %u fence %ld not delivered, %s (retry %ld of %ld)",
                         node, fence, retry ? "pending again" : "DROPPED",
                         wddm->CompletionRetries[node], (LONG)BC250_WDDM_REPORT_RETRY_MAX);
            }
        }

        // DMA-buffer-boundary preemption cannot be acknowledged while that buffer is
        // executing or while its completion has yet to reach dxgkrnl. ActiveSubmissions
        // also covers GfxSubmitIbs before the job reaches the completion queue. Completion and submit
        // exit requeue this DPC, so no spinning or timer is needed while we defer.
        KeAcquireSpinLock(&wddm->Lock, &irql);
        if (wddm->Recovery[node].ResetActive) {
            KeReleaseSpinLock(&wddm->Lock, irql);
            continue;
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        phoenixBusy = ((wddm->PreemptionPending[node] != 0 || wddm->RejectedPending[node]) &&
                       PhoenixKmdIsLiveWddm(device))
                          ? PhoenixKmdNodeBusy(device, (ULONG)node)
                          : FALSE;
#endif
        // SubmitCommandVirtual's invalid-parameter contract: the OS retires a
        // rejected fence after prior work. Update our notion without reporting a
        // successful DMA completion for work that was never submitted.
        if (wddm->RejectedPending[node] && !wddm->RefusalPending[node] &&
            wddm->ActiveSubmissions[node] == 0 && wddm->CompletionPending[node] == 0 &&
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
            !phoenixBusy &&
#endif
            !(node == BC250_WDDM_NODE_COPY ? (wddm->PagingHead != NULL) : WddmRingPendingLocked(wddm, node)))
        {
            UINT rejected=wddm->RejectedFence[node];
            if (!wddm->Recovery[node].BoundaryKnown ||
                (LONG)(rejected-wddm->Recovery[node].BoundaryFence) > 0)
            {
                wddm->Recovery[node].BoundaryFence=rejected;
                wddm->Recovery[node].BoundaryKnown=TRUE;
            }
            wddm->RejectedPending[node]=FALSE;
        }
        // A faulted paging engine cannot accept scheduler replay. Keep its queued
        // ownership for recovery even if the last hardware fence arrived late.
        preempt = wddm->PreemptionPending[node] != 0 && !wddm->RefusalPending[node] &&
                  wddm->ActiveSubmissions[node] == 0 && wddm->CompletionPending[node] == 0 &&
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
                  !phoenixBusy &&
#endif
                  !(node == BC250_WDDM_NODE_COPY ? wddm->PagingHwPending : WddmRingPendingLocked(wddm, node)) &&
                  !(node == BC250_WDDM_NODE_COPY && wddm->PagingHead && wddm->WatchdogFaulted[node]);
        if (preempt)
        {
            preempt = Bc250HangReportBegin(&wddm->Recovery[node]) != 0;
        }
        if (preempt)
        {
            preemptFence = (UINT)wddm->PreemptionFence[node];
            lastFence = (UINT)wddm->LastReportedFence[node];
            (void)Bc250HangSchedulerBoundary(&wddm->Recovery[node], wddm->LastReportedValid[node],
                                             lastFence, &lastFence);
            if (node==BC250_WDDM_NODE_COPY) WddmReleasePreemptedPagingLocked(wddm);
            wddm->PreemptionPending[node] = 0;
            preemptLogOutcome = Bc250LogRateDecide(&wddm->PreemptReportRate[node], GuardLogMilliseconds(), &preemptLogNote);
        }
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (preempt)
        {
            RtlZeroMemory(&data, sizeof(data));
            data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
            data.DmaPreempted.PreemptionFenceId = preemptFence;
            data.DmaPreempted.LastCompletedFenceId = lastFence;
            data.DmaPreempted.NodeOrdinal = node;
            data.DmaPreempted.EngineOrdinal = 0;
            if (preemptLogOutcome == BC250_LOG_RATE_LINE)
                GuardLog("wddm: preemption report fence %u node %u last completed %u at DMA boundary",
                         preemptFence, node, lastFence);
            else if (preemptLogOutcome == BC250_LOG_RATE_SUMMARY)
                GuardLog("wddm: preemption report fence %u node %u last %u: %lu in %llu ms (%lu of %lu silent)",
                         preemptFence, node, lastFence, preemptLogNote.Pending, preemptLogNote.ElapsedMs,
                         preemptLogNote.Skipped, preemptLogNote.Calls);
            if (WddmReport(device, &data, NULL, pairInPass))
            {
                WddmPairingReport(wddm, FALSE);
                reported = TRUE;
            }
            else
            {
                InterlockedIncrement(&wddm->PreemptionReportsLost);
                GuardLog("wddm: preemption report fence %u node %u NOT delivered (lost %ld); recovery is the"
                         " watchdog's", preemptFence, node, wddm->PreemptionReportsLost);
            }
            KeAcquireSpinLock(&wddm->Lock, &irql);
            // Preemption is publication, but never a packet completion.
            Bc250HangReportEnd(&wddm->Recovery[node], 0, FALSE, FALSE);
            KeReleaseSpinLock(&wddm->Lock, irql);
        }
    }
    KeAcquireSpinLock(&wddm->Lock, &reportIrql);
    wddm->ReportActive = FALSE;
    if (wddm->ReportAgain)
    {
        wddm->ReportAgain = FALSE;
        if (!wddm->Stopping) KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);
    }
    KeReleaseSpinLock(&wddm->Lock, reportIrql);
    // C50, behind NotifyDpcInReport: pair what this pass published with the DPC-level notification here, which is
    // what the DDI asks for ("The display miniport driver's DPC callback routine calls DXGKCB_NOTIFY_DPC",
    // d3dkmddi.md:2392; NotifyDpc is a DISPATCH_LEVEL call, :2433, and this is a DPC). Without it the pairing
    // waits for the dxgkrnl DPC that the DxgkCbQueueDpc inside WddmReport brings about: a 12 to 20 us hop, worth
    // 0.03 to 0.05 ms of a 70 Hz frame at the 187 completions a second of session 418. It is not what holds the ring
    // for 8 ms - notify_pairing.h carries that correction and the evidence for it.
    //
    // Three things make the call safe here. It is outside wddm->Lock, so a scheduler that re-enters a DDI of ours
    // cannot deadlock on it. It is after ReportActive has been cleared, so a report queued from inside the call
    // runs as an ordinary new pass rather than being folded into this one. And the submit path it can reach runs
    // at PASSIVE_LEVEL from SubmitCommandVirtual (node 0) or takes no fast mutex at all (node 1), so a
    // DISPATCH_LEVEL caller here cannot end up acquiring a ring's submit mutex.
    //
    // WddmReport did not queue the dxgkrnl DPC for these reports, so whenever this pass does not make the call
    // after all - the stop began between the report and here - the DPC is asked for instead. A report that reached
    // dxgkrnl always gets its pairing from somewhere.
    if (reported && pairInPass)
    {
        if (NotifyInPass)
        {
            if (!WddmStopping(wddm)) WddmNotifyDpcNow(device, TRUE);
            else if (device->Dxgk.DxgkCbQueueDpc != NULL) device->Dxgk.DxgkCbQueueDpc(device->Dxgk.DeviceHandle);
        }
        else
        {
            return TRUE;
        }
    }
    return FALSE;
}

static void WddmReportDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    ProgressEnter(ProgressSiteReportDpc);
    (void)WddmPublishReports((BC250_DEVICE*)Context, TRUE);
    ProgressExit(ProgressSiteReportDpc, 0);
}

// Sample one stable programming generation around the hardware pending test.
// A writer starting during the sample invalidates it; retry at the next vblank,
// never wait here (the writer may be the interrupt that preempted this DPC).
static BOOLEAN WddmReadCompletedPrimary(_In_ BC250_DEVICE* Device, _In_ BC250_SOURCE_SCANOUT* Source,
                                       ULONG OtgIndex, _Out_ PHYSICAL_ADDRESS* Address, _Out_opt_ ULONG* Sequence,
                                       _Out_opt_ ULONG* SampledGeneration)
{
    LONG generation;
    LONGLONG address;
    ULONG programmedSequence;
    if (OtgIndex >= BC250_OTG_COUNT) return FALSE;
    generation = InterlockedCompareExchange(&Source->PrimarySequence, 0, 0);
    if (generation & 1) return FALSE;
    address = InterlockedCompareExchange64(&Source->PrimaryAddress.QuadPart, 0, 0);
    if (Device->VidPnFlipEnabled && DcnFlipPendingForOtg(Device, OtgIndex, (ULONGLONG)address)) return FALSE;
    programmedSequence=(ULONG)InterlockedCompareExchange(&Source->PrimaryProgrammedSequence,0,0);
    if (InterlockedCompareExchange(&Source->PrimarySequence, 0, 0) != generation) return FALSE;
    Address->QuadPart = address;
    if (Sequence!=NULL) *Sequence=programmedSequence;
    if (SampledGeneration!=NULL) *SampledGeneration=(ULONG)generation;
    return TRUE;
}

// BD-170: one CRTC_VSYNC call of ControlInterrupt into the history the summary prints. Evidence only: the slot is
// written without a lock, so a summary that meets a call in progress can print a mixed slot.
static void WddmVSyncControlNote(_Inout_ BC250_WDDM* Wddm, BOOLEAN On)
{
    const LONG call = InterlockedIncrement(&Wddm->VSyncControlCalls);
    BC250_WDDM_VSYNC_CONTROL* slot = &Wddm->VSyncControl[(ULONG)(call - 1) % BC250_WDDM_VSYNC_CONTROL_EVENTS];
    BC250_SOURCE_SCANOUT* source = WddmSource(Wddm, 0u);

    InterlockedIncrement(On ? &Wddm->VSyncControlOn : &Wddm->VSyncControlOff);
    slot->Call = call;
    slot->On = On;
    slot->Qpc = KeQueryPerformanceCounter(NULL).QuadPart;
    slot->Owed = (source != NULL && source->DesiredOwed)
        ? InterlockedCompareExchange64(&source->PrimaryAddress.QuadPart, 0, 0) : 0;
}

// ---- the software VSync ------------------------------------------------------------------------------------------

static KDEFERRED_ROUTINE WddmVSyncDpcRoutine;
static KDEFERRED_ROUTINE WddmVSyncDpcTick;
static void WddmVSyncDpcTick(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_WDDM* wddm;
    ULONG active, k;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (device == NULL || (wddm = (BC250_WDDM*)device->Wddm) == NULL) return;
    if (WddmStopping(wddm)) return;

    // The phase is kept whether or not anyone is listening, so that GetScanLine answers the same way either way.
    wddm->VSyncLast = KeQueryPerformanceCounter(&wddm->VSyncFrequency);
    InterlockedExchange64(&wddm->RingGapLastVsyncQpc, wddm->VSyncLast.QuadPart);   // C48: the software source
    InterlockedIncrement(&wddm->RingGapVsyncStampsTimer);   // 62.5 Hz, a different grid from the hardware vblank
    InterlockedIncrement(&wddm->VSyncTicks);
    active = (ULONG)ReadAcquire(&device->OtgActiveMask);
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        BC250_OTG_VSYNC* otg;
        BC250_SOURCE_SCANOUT* source;
        DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
        ULONG sampledGeneration = 0u;
        LONG routeGen;

        if ((active & (1u << k)) == 0u) continue;
        otg = &device->Otg[k];
        if (!Bc250OtgIsRunning(otg)) continue;
        if (Bc250OtgInvalidationPending(otg)) continue;
        otg->SoftwareLastQpc = wddm->VSyncLast;
        routeGen = ReadAcquire(&otg->RouteGen);
        if (routeGen == 0) continue;
        source = WddmSource(wddm, otg->SourceId);
        if (source == NULL) continue;
        // ControlInterrupt/ControlInterrupt2 disabled CRTC_VSYNC; still drain any owed next-VSync flip.
        if (!InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0) && !WddmHasOwedFlip(source)) continue;

        RtlZeroMemory(&data, sizeof(data));
        data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        data.CrtcVsync.VidPnTargetId = otg->TargetId;
        if (!WddmReadCompletedPrimary(device, source, k, &data.CrtcVsync.PhysicalAddress, NULL, &sampledGeneration)) continue;
        data.CrtcVsync.PhysicalAdapterMask = 0;     // not in a link, so Flags.ValidPhysicalAdapterMask stays 0 too
        // C50: a CRTC_VSYNC report is a DxgkCbNotifyInterrupt call too, and it owes the same pairing. This one is made
        // from the timer's own DPC, with no WddmDpc behind it, so WddmReport queues the dxgkrnl DPC that pairs it.
        // Software timer ticks run while hardware flips are off (inherited GOP), so do not require hardware admission.
        if (WddmReportOtgVsync(device, &data, source, otg, routeGen, sampledGeneration, FALSE))
        {
            InterlockedIncrement(&wddm->VSyncReports);
            WddmPairingReport(wddm, TRUE);
        }
    }
}

// Progress record around the tick, outside it so that none of its early returns can skip the exit (hang.c).
static void WddmVSyncDpcRoutine(_In_ KDPC* Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    ProgressEnter(ProgressSiteVSyncDpc);
    WddmVSyncDpcTick(Dpc, Context, Arg1, Arg2);
    ProgressExit(ProgressSiteVSyncDpc, 0);
}

// On while a source is visible, off otherwise. No hardware is touched either way with Device->VidPnFlipEnabled
// closed - the software timer below is byte for byte 0.7.23's. Open, the "source" the flip needs is the DCN
// hardware interrupt instead (ADR 0011 point 3 step 3): the branch just below does the same job the timer code
// does further down, on OTG0_OTG_GLOBAL_SYNC_STATUS in place of a KTIMER.
//
// The decision and the act are one critical section, and that is the whole point of this function. KeSetTimerEx
// and KeCancelTimer are both legal at DISPATCH_LEVEL, which is where this lock puts us, so there is no reason to
// split them - and splitting them was wrong: SetVidPnSourceVisibility(FALSE) racing the arm that every
// SetVidPnSourceAddress does could interleave so that the cancel landed last while VSyncArmed still read TRUE.
// Nothing would ever re-arm after that, no flip would ever be retired again, and nothing would say so. The same
// WDDM lock orders decisions against stop; DcnVsyncEnable then uses the graphics
// interrupt-synchronization callback to serialize MMIO and armed state with ISR.
// The synchronized callback never takes this WDDM lock (one-way lock order).
static void WddmVSyncArmHardware(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, BOOLEAN On)
{
    BOOLEAN changed = FALSE;
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (Wddm->Stopping && On) { KeReleaseSpinLock(&Wddm->Lock, irql); return; }
    if (On != (Device->DcnVsyncArmed != 0) || (On && Bc250OtgAnyInvalidationPending(Device->Otg)))
        changed = NT_SUCCESS(DcnVsyncEnable(Device, On));
    KeReleaseSpinLock(&Wddm->Lock, irql);
    if (changed)
        GuardLog("wddm: hardware vsync %s (OTG0 VUPDATE_NO_LOCK, EnableVidPnFlip)", On ? "on" : "off");
}

static void WddmVSyncArm(_Inout_ BC250_DEVICE* Device, BOOLEAN On)
{
    BC250_WDDM* wddm;
    LARGE_INTEGER due;
    BOOLEAN changed = FALSE;
    KIRQL irql;

    if (Device == NULL) return;
    if (On && !Bc250DisplayBackendHasDisplay(Device->DisplayBackend)) return;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return;

    if (Device->VidPnFlipEnabled)
    {
        WddmVSyncArmHardware(Device, wddm, On);
        return;
    }

    due.QuadPart = -((LONGLONG)BC250_WDDM_VSYNC_MS * 10000);

    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (wddm->Stopping && On)
    {
        KeReleaseSpinLock(&wddm->Lock, irql);   // the stop does the disarm; nothing may arm behind it
        return;
    }
    if (On && !WddmOtgFlushPendingInvalidations(Device))
    {
        KeReleaseSpinLock(&wddm->Lock, irql);
        return;
    }
    if (On != wddm->VSyncArmed)
    {
        wddm->VSyncArmed = On;
        changed = TRUE;
        if (On) KeSetTimerEx(&wddm->VSyncTimer, due, BC250_WDDM_VSYNC_MS, &wddm->VSyncDpc);
        else KeCancelTimer(&wddm->VSyncTimer);
    }
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (!changed) return;                       // logging stays outside the lock

    if (On)
        GuardLog("wddm: software vsync on, %u ms period, target %u", (ULONG)BC250_WDDM_VSYNC_MS,
                 (ULONG)wddm->VSyncTargetId);
    else
        GuardLog("wddm: software vsync off after %ld ticks", wddm->VSyncTicks);
}

// display.c's SetVidPnSourceVisibility calls this; it is the earliest point at which a flip can be queued.
void WddmSourceVisibility(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible)
{
    // Visibility controls pixels, not timing. Keep generating requested vsyncs
    // while hidden (DXGKARG_SETVIDPNSOURCEVISIBILITY); stop disarms at teardown.
    if (Visible) WddmVSyncArm(Device, TRUE);
}

// ---- ADR 0011 point 3 step 3: the hardware vsync's own report ------------------------------------------------
//
// Called from pnp.c's Bc250DpcRoutine on every DPC, the same unconditional shape as WddmGpuFence/
// WddmGpuFencePaging above: a no-op unless Otg[k].PendingAckGen says the ISR (dcn.c's DcnVsyncInterrupt) found
// at least one real VUPDATE_NO_LOCK event since the last time this ran. <= DISPATCH_LEVEL.
// BD-407, the vblank DPC's read, outside L and lock-free like WddmReadCompletedPrimary: the address of an owed flip
// that the plane cannot show, which this vblank must report in software. That is End's unprogrammed debt
// (RetireOwed), or an owed Desired that a blanked plane holds (HUBP_BLANK_EN: the physical detach writer blanks it,
// and a blanked plane latches no flip). FALSE in FAULTING, where E5 recovers, and across a section that writes the
// block (an odd or changed generation).
static BOOLEAN WddmOwedUnshown(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _In_ BC250_SOURCE_SCANOUT* Source,
                               ULONG OtgIndex, _Out_ PHYSICAL_ADDRESS* Address, _Out_opt_ ULONG* SampledGeneration)
{
    LONG generation;
    LONGLONG address;
    if (OtgIndex >= BC250_OTG_COUNT) return FALSE;
    generation = InterlockedCompareExchange(&Source->PrimarySequence, 0, 0);
    if ((generation & 1) || InterlockedCompareExchange(&Wddm->Faulting, 0, 0) != 0) return FALSE;
    if (Source->RetireOwed) address = Source->RetireAddress.QuadPart;
    else if (Source->DesiredOwed && DcnPlaneBlankedForOtg(Device, OtgIndex) == 1)
        address = InterlockedCompareExchange64(&Source->PrimaryAddress.QuadPart, 0, 0);
    else return FALSE;
    if (InterlockedCompareExchange(&Source->PrimarySequence, 0, 0) != generation) return FALSE;
    Address->QuadPart = address;
    if (SampledGeneration != NULL) *SampledGeneration = (ULONG)generation;
    return TRUE;
}

static void WddmDcnVsyncOtg(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* wddm,
                            ULONG OtgIndex, LONG AckGen)
{
    BC250_OTG_VSYNC* otg;
    BC250_SOURCE_SCANOUT* source;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
    ULONG completedSequence;
    ULONG sampledGeneration = 0u;
    BOOLEAN software = FALSE;

    if (OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Device->Otg[OtgIndex];
    if (!Bc250OtgIsRunning(otg) || Bc250OtgInvalidationPending(otg) || ReadAcquire(&otg->RouteGen) != AckGen || !WddmOtgHardwareActive(Device))
    {
        InterlockedIncrement(&Device->DcnVsyncStaleEpoch);
        return;
    }
    WddmRingGapVsync(wddm);             // C48: the vblank happened, whatever this function decides to report
    if (WddmStopping(wddm)) return;
    source = WddmSource(wddm, otg->SourceId);
    if (source == NULL) return;
    // BD-439: fast-path hint; never drop an owed next-VSync flip while VSyncEnabled is 0.
    if (!InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0) && !WddmHasOwedFlip(source)) return;

    RtlZeroMemory(&data, sizeof(data));
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    data.CrtcVsync.VidPnTargetId = otg->TargetId;
    // BD-407: an owed flip that the plane cannot show is retired first, in software. Otherwise a stable completed
    // request may be retired. Otherwise preserve this vblank by reporting the buffer hardware is still reading,
    // never the queued one.
    if (WddmOwedUnshown(Device, wddm, source, OtgIndex, &data.CrtcVsync.PhysicalAddress, &sampledGeneration))
    {
        software = TRUE;
    }
    else if (!WddmReadCompletedPrimary(Device, source, OtgIndex, &data.CrtcVsync.PhysicalAddress, &completedSequence, &sampledGeneration))
    {
        ULONGLONG scanned;
        LONG generation;
        InterlockedIncrement(&Device->DcnVsyncDeferred); // completion deferred, not necessarily the vblank
        // BD-439: while CRTC_VSYNC is disabled, only a retiring flip report wakes dxgkrnl; wait for the next
        // vblank once the pending flip latches instead of emitting a non-retiring old-buffer interrupt.
        if (!InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0)) return;
        generation = InterlockedCompareExchange(&source->PrimarySequence, 0, 0);
        if (generation & 1)
        {
            InterlockedIncrement(&Device->DcnVsyncSkipOddGeneration);
            InterlockedExchange64(&Device->DcnVsyncSkipOddGenerationTime, (LONG64)KeQueryInterruptTime());
            return;
        }
        if (!NT_SUCCESS(DcnReadScanoutAddressForOtg(Device, OtgIndex, &scanned)))
        {
            InterlockedIncrement(&Device->DcnVsyncSkipReadFailure);
            InterlockedExchange64(&Device->DcnVsyncSkipReadFailureTime, (LONG64)KeQueryInterruptTime());
            return;
        }
        // If the pending bit outlives the address latch, reporting the requested
        // address would still retire the flip early. Only the distinct previous
        // buffer is safe here; a matching address needs the completed path above.
        if (scanned == (ULONGLONG)InterlockedCompareExchange64(&source->PrimaryAddress.QuadPart, 0, 0))
        {
            InterlockedIncrement(&Device->DcnVsyncSkipSameAddress);
            InterlockedExchange64(&Device->DcnVsyncSkipSameAddressTime, (LONG64)KeQueryInterruptTime());
            return;
        }
        if (InterlockedCompareExchange(&source->PrimarySequence, 0, 0) != generation)
        {
            InterlockedIncrement(&Device->DcnVsyncSkipChangedGeneration);
            InterlockedExchange64(&Device->DcnVsyncSkipChangedGenerationTime, (LONG64)KeQueryInterruptTime());
            return;
        }
        data.CrtcVsync.PhysicalAddress.QuadPart = (LONGLONG)scanned;
        sampledGeneration = (ULONG)generation;
        InterlockedIncrement(&Device->DcnVsyncOldBufferReports);
    } else {
        StartHealthCompleted(Device,completedSequence);
    }
    data.CrtcVsync.PhysicalAdapterMask = 0;
    // C50: counted like any other report. Bc250DpcRoutine calls WddmDpc right after this, so in practice the
    // pairing happens in this very pass; PairInThisPass stays FALSE because that ordering belongs to pnp.c, not
    // here, and one extra dxgkrnl DPC a vblank is 62 a second.
    if (WddmReportCore(Device, &data, source, otg, AckGen, sampledGeneration,
                       BC250_WDDM_NOTIFY_CHECK_SEQ | BC250_WDDM_NOTIFY_CHECK_HW |
                           (software ? BC250_WDDM_NOTIFY_SOFTWARE : 0u)))
    {
        InterlockedIncrement(&wddm->VSyncReports);
        WddmPairingReport(wddm, TRUE);
    }
}

void WddmDcnVsync(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    ULONG active, k;

    if (wddm == NULL || !Device->VidPnFlipEnabled) return;
    active = (ULONG)ReadAcquire(&Device->OtgActiveMask);
    if (active == 0u) return;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        LONG ackGen;
        if ((active & (1u << k)) == 0u) continue;
        if (Bc250OtgInvalidationPending(&Device->Otg[k])) continue;
        ackGen = InterlockedExchange(&Device->Otg[k].PendingAckGen, 0);
        if (ackGen == 0) continue;
        WddmDcnVsyncOtg(Device, wddm, k, ackGen);
    }
}

// ---- the summary -------------------------------------------------------------------------------------------------

// Everything stage A counted, written into the log ring as ordinary lines so that bc250kmd_cli log carries it off
// the headless machine in one go. Called at the stop, and on demand through BC250_ESCAPE_LOG_SUMMARY - a run that
// ends in a frozen desktop never reaches a stop, and the counters are exactly what the experiment is run for.
//
// Read without the lock: every counter here is interlocked or write-once, the numbers are evidence rather than
// control flow, and a summary that took the lock could not be asked for from a DPC-level path later.
// BD-060: standard allocations by kind, GDI surfaces by type, CreateAllocation calls by outcome (gdi_admission.h).
// Rows with nothing in them are left out; the head, call and mask lines are always there, so a missing row means
// zero. Worst case 148 of the 160 bytes of a line.
static void WddmStdAllocSummary(_In_ BC250_WDDM* Wddm)
{
    static const char* const kinds[BC250_STDALLOC_KINDS] = {
        "other", "primary", "shadow", "staging", "gdi", "vgpu", "fence" };
    const BC250_STDALLOC_COUNTERS* c = &Wddm->StdAlloc;
    BC250_GDI_MASKS m;
    ULONG i;

    GuardLog("wddm summary: ---- standard allocations; refused flags/type/geom/buf/input ----");
    for (i = 0; i < BC250_STDALLOC_KINDS; i++)
        if (c->Requests[i][0] || c->Requests[i][1])
            GuardLog("wddm summary: stdalloc %s size/fill %ld/%ld ok %ld refused %ld/%ld/%ld/%ld/%ld", kinds[i],
                     c->Requests[i][0], c->Requests[i][1], c->Answers[i][BC250_STDALLOC_OK],
                     c->Answers[i][BC250_STDALLOC_FLAGS], c->Answers[i][BC250_STDALLOC_TYPE],
                     c->Answers[i][BC250_STDALLOC_GEOMETRY], c->Answers[i][BC250_STDALLOC_BUFFER],
                     c->Answers[i][BC250_STDALLOC_INPUT]);
    for (i = 0; i < BC250_GDI_SLOTS; i++) {
        if (c->GdiRequests[i][0] || c->GdiRequests[i][1])
            GuardLog("wddm summary: gdi type %lu size/fill %ld/%ld ok %ld refused %ld/%ld/%ld/%ld/%ld", i,
                     c->GdiRequests[i][0], c->GdiRequests[i][1], c->GdiAnswers[i][BC250_STDALLOC_OK],
                     c->GdiAnswers[i][BC250_STDALLOC_FLAGS], c->GdiAnswers[i][BC250_STDALLOC_TYPE],
                     c->GdiAnswers[i][BC250_STDALLOC_GEOMETRY], c->GdiAnswers[i][BC250_STDALLOC_BUFFER],
                     c->GdiAnswers[i][BC250_STDALLOC_INPUT]);
        if (c->GdiCreated[i][0] || c->GdiCreated[i][1] || c->GdiCreated[i][2] || c->GdiOpened[i][0] || c->GdiOpened[i][1])
            GuardLog("wddm summary: lb7a type %lu create ok/refused/rolled-back %ld/%ld/%ld open ok/refused %ld/%ld", i,
                     c->GdiCreated[i][BC250_CREATE_CREATED], c->GdiCreated[i][BC250_CREATE_REFUSED],
                     c->GdiCreated[i][BC250_CREATE_ROLLED_BACK], c->GdiOpened[i][0], c->GdiOpened[i][1]);
    }
    GuardLog("wddm summary: CreateAllocation calls ok %ld resource-data %ld invalid %ld no-memory %ld",
             c->CreateCalls[BC250_CREATE_OK], c->CreateCalls[BC250_CREATE_RESOURCE_DATA],
             c->CreateCalls[BC250_CREATE_INVALID], c->CreateCalls[BC250_CREATE_NO_MEMORY]);
    // One line a deploy-kit gate can assert on after DWM started: refused standard GDI types == 0x000. A zero
    // create mask says nothing about calls that failed before any allocation: read the calls line beside it.
    Bc250GdiMasks(c, &m);
    GuardLog("wddm summary: gdi type masks requested 0x%03lX refused 0x%03lX create-refused 0x%03lX "
             "rolled-back 0x%03lX open-refused 0x%03lX", m.Requested, m.Refused, m.CreateRefused,
             m.CreateRolledBack, m.OpenRefused);
}

// BD-170 r6: the W-u records, copied in one section (the flip state machine's block below).
static BOOLEAN WddmWuCopy(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _Out_ BC250_WDDM_WU_COPY* Copy);
// BD-195: the name of a writer refusal's site, in the order of the BC250_WRITER_REFUSED_* values of the same block.
// It is defined here, outside the block, because only log lines use it.
static const char* WddmWriterRefusedSite(ULONG Site)
{
    static const char* const sites[] = { "irql", "section", "bridge", "faulting", "retry", "retire" };
    return Site < RTL_NUMBER_OF(sites) ? sites[Site] : "none";
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static BOOLEAN WddmWitnessCopy(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _Out_ BC250_WDDM_WITNESS_COPY* Copy);
#endif

// BD-170: a whole copy of one immediate-flip record under its sequence lock (bc250kmd.h): 1 copied, 0 never
// written, 2 the slot kept changing for BC250_DCN_IMMEDIATE_READS tries. Never a mixture of two flips.
static ULONG WddmImmediateRecordCopy(_In_ const BC250_DEVICE* Device, ULONG Slot, _Out_ BC250_DCN_IMMEDIATE_RECORD* Copy)
{
    const BC250_DCN_IMMEDIATE_RECORD* slot = &Device->DcnImmediateRecords[Slot % BC250_DCN_IMMEDIATE_RECORDS];
    ULONG tries;
    LONG before;

    RtlZeroMemory(Copy, sizeof(*Copy));
    for (tries = 0; tries < BC250_DCN_IMMEDIATE_READS; tries++)
    {
        if (tries) KeStallExecutionProcessor(1);    // a writer holds a slot for the copy of one record only
        before = InterlockedCompareExchange((volatile LONG*)&slot->Version, 0, 0);
        if (before == 0) return 0;
        if (before & 1) continue;
        RtlCopyMemory(Copy, (const void*)slot, sizeof(*Copy));
        if (InterlockedCompareExchange((volatile LONG*)&slot->Version, 0, 0) == before) return 1;
    }
    RtlZeroMemory(Copy, sizeof(*Copy));
    return 2;
}

static const char* WddmImmediateOutcomeText(ULONG Outcome)
{
    static const char* const text[BC250_DCN_IMMEDIATE_OUTCOMES] = {
        "unknown", "done", "done-late", "pending", "primary-other", "read-failed", "superseded" };
    return Outcome < BC250_DCN_IMMEDIATE_OUTCOMES ? text[Outcome] : "unknown";
}

// Variable refresh: the frame time of the flips, and the lines of a frame that the display engine has now.
static void WddmSummaryRefresh(_In_ const BC250_WDDM* Wddm)
{
    GuardLog("wddm summary: MPO3 frame time mode %ld fixed %ld (last %lu) variable %ld (none given %ld), no-tearing %ld",
             Wddm->Mpo3FrameTimes[0], Wddm->Mpo3FrameTimes[1], (ULONG)Wddm->Mpo3FrameTimeLast, Wddm->Mpo3FrameTimes[2],
             Wddm->Mpo3FrameTimeOwn, Wddm->Mpo3NoTearing);
    GuardLog("wddm summary: VRR armed %ld lines %ld-%ld now %ld-%ld", Wddm->Device->CommittedVrrActive,
             Wddm->Device->CommittedVrrMinVTotal, Wddm->Device->CommittedVrrMaxVTotal,
             Wddm->Device->LastProgrammedVTotalMin, Wddm->Device->LastProgrammedVTotalMax);
}

// Plane 0 of the MPO3 DDIs, both flavours. What the OS sent, what the reports carried, what Check was
// asked and answered, and the first flip whose plane the rule would not approve.
static void WddmSummaryMpo3(_In_ const BC250_WDDM* Wddm)
{
    LONG check[BC250_MPO3_VERDICTS];
    LONG odd = 0, checks = 0;
    ULONG v;

    for (v = 0; v < BC250_MPO3_VERDICTS; v++) {
        check[v] = Wddm->Mpo3Checks[v];
        checks += check[v];
        if (v != BC250_MPO3_OK) odd += Wddm->Mpo3FlipVerdicts[v];
    }
    GuardLog("wddm summary: MPO3 flips %ld failed %ld kept %ld empty %ld refused %ld converted %ld post-presents %ld",
             Wddm->Mpo3Flips, Wddm->Mpo3Failed, Wddm->Mpo3Kept, Wddm->Mpo3Empty, Wddm->Mpo3Refused,
             Wddm->Mpo3Converted, Wddm->Mpo3PostPresents);
    GuardLog("wddm summary: MPO3 reports %ld without a plane %ld, flips with odd planes %ld retried %ld, checks %ld ok %ld",
             Wddm->Mpo3Reports, Wddm->Mpo3ReportsEmpty, odd, Wddm->Mpo3Retries, checks, check[BC250_MPO3_OK]);
    WddmSummaryRefresh(Wddm);
    // Two lines: one with all eleven refusal counts is wider than BC250_LOG_TEXT (guardlog-width).
    GuardLog("wddm summary: MPO3 check no count/src/layer/geom/rot/flags %ld/%ld/%ld/%ld/%ld/%ld",
             check[BC250_MPO3_COUNT], check[BC250_MPO3_SOURCE], check[BC250_MPO3_LAYER],
             check[BC250_MPO3_GEOMETRY], check[BC250_MPO3_ROTATION], check[BC250_MPO3_FLAGS]);
    GuardLog("wddm summary: MPO3 check no blend/color/post/scanout/gate %ld/%ld/%ld/%ld/%ld",
             check[BC250_MPO3_BLEND], check[BC250_MPO3_COLOR], check[BC250_MPO3_POST], check[BC250_MPO3_SCANOUT],
             check[BC250_MPO3_GATE]);
    if (Wddm->Mpo3FlipOddTaken) {
        const BC250_MPO3_PLANE* p = &Wddm->Mpo3FlipOdd;
        GuardLog("wddm summary: MPO3 first odd flip %s rot %u flags 0x%X color %u",
                 Bc250Mpo3VerdictText(Bc250Mpo3PlaneVerdict(p)), p->Rotation, p->Flags, p->ColorSpace);
        GuardLog("wddm summary: MPO3 first odd flip src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld",
                 p->Src.Left, p->Src.Top, p->Src.Right, p->Src.Bottom, p->Dst.Left, p->Dst.Top, p->Dst.Right,
                 p->Dst.Bottom);
    }
}

static BOOLEAN WddmPrimaryRetireOwed(_In_ const BC250_WDDM* Wddm)
{
    return (BOOLEAN)(Wddm->SourceCount > 0u && Wddm->Source[0].RetireOwed);
}

static void WddmSummaryOf(_In_ BC250_WDDM* Wddm)
{
    ULONG i;

    GuardLog("wddm summary: ---- DDI calls: name, count, first log line ----");
    for (i = 0; i < WddmDdiCount; i++)
        if (Wddm->Calls[i] != 0)
            GuardLog("wddm summary: %-30s %6ld  first at %ld", g_DdiNames[i], Wddm->Calls[i],
                     Wddm->FirstSequence[i]);

    GuardLog("wddm summary: ---- QueryAdapterInfo types: type, count, first log line ----");
    for (i = 0; i < BC250_WDDM_KINDS; i++)
        if (Wddm->AdapterInfo[i].Value != 0)
            GuardLog("wddm summary: adapter info type %3ld  %6ld  first at %ld", Wddm->AdapterInfo[i].Value - 1,
                     Wddm->AdapterInfo[i].Count, Wddm->AdapterInfo[i].FirstSequence);
    if (Wddm->AdapterInfoOverflow != 0)
        GuardLog("wddm summary: %ld adapter info calls with types past the %u slots", Wddm->AdapterInfoOverflow,
                 (ULONG)BC250_WDDM_KINDS);

    GuardLog("wddm summary: capture plans reserved %lld heap %lld",
             InterlockedCompareExchange64(&Wddm->CaptureReservedTotal,0,0),
             InterlockedCompareExchange64(&Wddm->CaptureHeapTotal,0,0));

    GuardLog("wddm summary: capture context peaks plans %lld reserved-bytes %lld",
             InterlockedCompareExchange64(&Wddm->CaptureContextPeakPlans,0,0),
             InterlockedCompareExchange64(&Wddm->CaptureContextPeakReservedBytes,0,0));

    GuardLog("wddm summary: ---- BuildPagingBuffer operations: operation, count, first log line ----");
    for (i = 0; i < BC250_WDDM_KINDS; i++)
        if (Wddm->PagingOps[i].Value != 0)
            GuardLog("wddm summary: paging operation %3ld  %6ld  first at %ld", Wddm->PagingOps[i].Value - 1,
                     Wddm->PagingOps[i].Count, Wddm->PagingOps[i].FirstSequence);
    if (Wddm->PagingOpsOverflow != 0)
        GuardLog("wddm summary: %ld paging buffer calls with operations past the %u slots", Wddm->PagingOpsOverflow,
                 (ULONG)BC250_WDDM_KINDS);

    // Two lines since 0.7.208 (BD-070): the one line this was is 174 characters at its widest, 15
    // more than a log line holds, and the count that fell off the end was the live one. The
    // allocation pair, the one that grows into six digits, has a line to itself, and it goes
    // first on purpose: both lines carry the same name, so a reader that keeps the last line of
    // that name - and several of our own scripts do - still ends up with the pairs and the live
    // count it always had. runcompare reads the two lines as one block, the allocation line
    // first, and stops at the line that ends in "alive".
    //
    // WddmSummary also runs while the adapter runs (the overlay polls it), so the nine counters
    // go into locals first. Read once per GuardLog call they would be two samples, and a reader
    // could no longer add the pairs up against the live count inside one report.
    {
        LONG devMade = Wddm->Calls[WddmDdiCreateDevice], devGone = Wddm->Calls[WddmDdiDestroyDevice];
        LONG ctxMade = Wddm->Calls[WddmDdiCreateContext], ctxGone = Wddm->Calls[WddmDdiDestroyContext];
        LONG procMade = Wddm->Calls[WddmDdiCreateProcess], procGone = Wddm->Calls[WddmDdiDestroyProcess];
        LONG allocMade = Wddm->Calls[WddmDdiCreateAllocation], allocGone = Wddm->Calls[WddmDdiDestroyAllocation];
        LONG live = Wddm->ObjectCount;

        GuardLog("wddm summary: objects created/destroyed: alloc %ld/%ld", allocMade, allocGone);
        GuardLog("wddm summary: objects created/destroyed: dev %ld/%ld ctx %ld/%ld proc %ld/%ld, %ld alive",
                 devMade, devGone, ctxMade, ctxGone, procMade, procGone, live);
    }
    {
        // The three move together under the lock; read apart, a concurrent create would look like a mismatch.
        ULONG indexed, misses;
        LONG alive;
        KIRQL irql;

        KeAcquireSpinLock(&Wddm->Lock, &irql);
        indexed = Wddm->ObjectIndex.Count;
        misses = Wddm->ObjectIndex.Misses;
        alive = Wddm->ObjectCount;
        KeReleaseSpinLock(&Wddm->Lock, irql);
        if (misses != 0 || indexed != (ULONG)alive)
            GuardLog("wddm summary: OBJECT INDEX %lu indexed for %ld alive, %lu removals of unindexed objects",
                     indexed, alive, misses);
    }
    GuardLog("wddm summary: allocations opened/closed: %ld/%ld calls", Wddm->Calls[WddmDdiOpenAllocation], Wddm->Calls[WddmDdiCloseAllocation]);
    WddmStdAllocSummary(Wddm);
    GuardLog("wddm summary: submissions %ld physical + %ld virtual, %ld preemptions, last completed fence %ld",
             Wddm->Calls[WddmDdiSubmitCommand], Wddm->Calls[WddmDdiSubmitCommandVirtual],
             Wddm->Calls[WddmDdiPreemptCommand], Wddm->LastCompletedFence);
    GuardLog("wddm summary: node 0 hardware: %ld submitted, %ld completed, %ld timeouts, %ld refused, %ld soft-recovered",
             Wddm->Gfx.Submitted, Wddm->Gfx.Completed, Wddm->HwTimeouts, Wddm->Gfx.Refused, Wddm->SoftRecoveries);
    // Timer rearming is not activity. Head age is sampled software residence, not
    // a retirement timestamp or GPU execution duration.
    GuardLog("wddm summary: submit diagnostic v2 %lu ms (OS TdrDelay unavailable), %ld checks, %ld re-armed",
             Wddm->SubmitBudgetMs, Wddm->SubmitChecks, Wddm->SubmitRearms);
    GuardLog("wddm summary: submit watchdog observations: activity %ld, primes %ld, gap resets %ld",
             Wddm->SubmitActivityChanges, Wddm->SubmitPrimes, Wddm->SubmitGapResets);
    GuardLog("wddm summary: sampled software-head high water %ld ms, queue wait %ld ms", Wddm->SubmitHeadMaxMs,
             Wddm->SubmitQueueMaxMs);
    GuardLog("wddm summary: umd: %ld allocs (%ld refused), %ld contexts, %ld submits on the ring, %ld not run",
             Wddm->UmdAllocs, Wddm->UmdAllocRefused, Wddm->UmdContexts, Wddm->UmdSubmitHw, Wddm->UmdSubmitSoft);
    // BD-205: the opens that failed their call with STATUS_INVALID_PARAMETER, BC2A and LB7A (all type slots). Both
    // are 0 on a driver that created every blob it is asked to open; the LB7A count per type is on the lb7a lines.
    {
        LONG lb7a = 0;
        ULONG slot;
        for (slot = 0; slot < BC250_GDI_SLOTS; slot++) lb7a += Wddm->StdAlloc.GdiOpened[slot][1];
        GuardLog("wddm summary: OpenAllocation refused (invalid parameter): umd %ld, lb7a %ld", Wddm->UmdOpenRefused, lb7a);
    }
    // Cross-adapter tier 1 (cross_adapter.h): buffer counts the cross-adapter allocations of this start.
    GuardLog("wddm summary: describe allocation: surface %ld, cross-adapter buffer %ld, refused %ld",
             Wddm->DescribeSurface, Wddm->DescribeBuffer, Wddm->DescribeRefused);
    // A line of its own, so that the line above keeps the text its readers parse.
    GuardLog("wddm summary: umd placement (shared residency %s): local %ld, local+aperture %ld, aperture %ld",
             Wddm->SharedResidency ? "on" : "off", Wddm->UmdAllocsLocalOnly, Wddm->UmdAllocsShared,
             Wddm->UmdAllocsAperture);
    // A line of its own again, and only on a start with 64 KiB host pages: the lines above keep their text.
    if (Wddm->UmdAllocs64K != 0)
        GuardLog("wddm summary: 64 KiB sizes: %ld umd allocations eligible, %ld grown by %lld bytes, %ld alignment raised",
                 Wddm->UmdAllocs64K, Wddm->UmdAllocs64KGrown, Wddm->UmdAllocs64KGrownBytes, Wddm->UmdAllocs64KAligned);
    // BD-210, a line of its own for the same reason.
    GuardLog("wddm summary: umd cpu view: gpu-only %ld (%lld MiB), cpu-visible %ld (%lld MiB)",
             Wddm->UmdAllocsGpuOnly, (long long)(Wddm->UmdGpuOnlyBytes >> 20),
             Wddm->UmdAllocs - Wddm->UmdAllocsGpuOnly, (long long)(Wddm->UmdCpuVisibleBytes >> 20));
    // BD-210 G1 and BD-352, a line of its own for the same reason: the part of cpu-visible that VidMm maps at the
    // first Lock2, the UMD (GTT heap) allocations and the type-0 LB7A allocations apart.
    GuardLog("wddm summary: cpu view on demand (%s): gtt %ld (%lld MiB), lb7a %ld (%lld MiB)",
             Wddm->CpuVisibleOnDemand ? "on" : "off",
             Wddm->UmdAllocsOnDemand, (long long)(Wddm->UmdOnDemandBytes >> 20),
             Wddm->Lb7aAllocsOnDemand, (long long)(Wddm->Lb7aOnDemandBytes >> 20));
    GuardLog("wddm summary: lb7a cpu view: gpu-only %ld (%lld MiB), cpu-visible %ld (%lld MiB), private %ld",
             Wddm->Lb7aAllocsGpuOnly, (long long)(Wddm->Lb7aGpuOnlyBytes >> 20),
             Wddm->Lb7aAllocs-Wddm->Lb7aAllocsGpuOnly, (long long)(Wddm->Lb7aCpuVisibleBytes >> 20),
             Wddm->Lb7aNoCpuAccess);
    // ADR 0008 stage D: node 1 exists in this line whether or not the
    // gate is open - every counter stays 0 with it closed, same as every other stage-behind-a-gate counter here.
    GuardLog("wddm profile: umd calls %ld, elapsed ticks %lld, QPC frequency %lld",
             Wddm->UmdProfileCalls, Wddm->UmdSubmitTicks, Wddm->UmdProfileFrequency.QuadPart);
    GuardLog("wddm profile: probe enabled %u, calls %ld, elapsed ticks %lld (included in umd)",
             Wddm->TraceUmdProbes, Wddm->UmdProbeCalls, Wddm->UmdProbeTicks);
    // KMD196. Mean held time is Us/holds. The sleep this replaced measured 4700 us a hold over sessions 313/314;
    // the spin-then-event wait should land near 130 us (what the blocking job still had to run) plus the ~550 us
    // a plain submit costs. SpinOnly/holds is the share the bounded spin resolved with no wait at all. Timeout
    // wakes near zero means the end-of-pipe interrupt is doing the waking; a large share means it is being
    // missed and the fallback is carrying the path, which is a correctness question, not a performance one.
    GuardLog("wddm profile: holds %ld (spin-only %ld), held %lld us worst %lld, %lld spins",
             Wddm->SubmitHolds, Wddm->SubmitHoldSpinOnly, Wddm->SubmitHeldUs, Wddm->SubmitHeldMaxUs,
             Wddm->SubmitHoldSpins);
    GuardLog("wddm profile: hold wakes %lld event, %lld timeout",
             Wddm->SubmitHoldEventWakes, Wddm->SubmitHoldTimeoutWakes);
    // The histogram, one line. Nine counts and nine names, so a reader needs neither this file nor the edges.
    GuardLog("wddm profile: held us %s:%ld %s:%ld %s:%ld %s:%ld %s:%ld %s:%ld %s:%ld %s:%ld %s:%ld",
             g_WddmHoldBucketNames[0], Wddm->SubmitHeldHistogram[0],
             g_WddmHoldBucketNames[1], Wddm->SubmitHeldHistogram[1],
             g_WddmHoldBucketNames[2], Wddm->SubmitHeldHistogram[2],
             g_WddmHoldBucketNames[3], Wddm->SubmitHeldHistogram[3],
             g_WddmHoldBucketNames[4], Wddm->SubmitHeldHistogram[4],
             g_WddmHoldBucketNames[5], Wddm->SubmitHeldHistogram[5],
             g_WddmHoldBucketNames[6], Wddm->SubmitHeldHistogram[6],
             g_WddmHoldBucketNames[7], Wddm->SubmitHeldHistogram[7],
             g_WddmHoldBucketNames[8], Wddm->SubmitHeldHistogram[8]);
    // C48/C49, the number the project's goal is stated in: how long each ring stood idle, and how much of that
    // idle ended at a display VSync. The trace this instrument was built from (RotTR 418-420) counted 682 gaps
    // >= 4 ms per 105 s on node 0, 418 of them VSync-ended, 0.45 ms a frame - near it, NOT the same object:
    // ring_gap.h says why (the driver cannot see a packet dxgkrnl holds queued, so this is a superset of that
    // class mixed with application-starved idle, and its edges sit one DPC later). Every counter here is
    // cumulative since WddmStart, so an A/B is the difference of two reads - except "ns/frame", which is a ratio
    // of two cumulative counters and must be recomputed from the two vsync-ended/VSyncReports pairs, never
    // subtracted. "lost" must stay 0: it counts a close with no open gap and a counter that went backwards,
    // either of which would make the rest of the line fiction.
    {
        UINT gapNode;
        for (gapNode = 0; gapNode < BC250_WDDM_NODE_COUNT_MAX; gapNode++)
        {
            const BC250_RING_GAP* gap = &Wddm->RingGap[gapNode];
            if (gap->Gaps == 0u && gap->Lost == 0u) continue;        // a node that never ran says nothing
            // Four lines, not one: BC250_LOG_TEXT is 160 bytes and RtlStringCchVPrintfA truncates without a
            // word, which is how 0.7.207.1 lost every scan-out refusal count (BD-070). The bucket edges are
            // written into the format instead of passed as %s, so the guardlog-width gate sees the real worst
            // case of each line (149, 155, 114, 99 characters) rather than 32 characters a name.
            GuardLog("wddm profile: node %u ring idle %llu us in %lu gaps, worst %llu us, lost %lu, %lu vsyncs",
                     gapNode, gap->TotalUs, gap->Gaps, gap->MaxUs, gap->Lost, (ULONG)Wddm->VSyncReports);
            GuardLog("wddm profile: node %u ring >=4ms %lu/%llu us, vsync-ended %lu/%llu us, %llu ns/frame",
                     gapNode, gap->LongGaps, gap->LongUs, gap->VsyncEndedGaps, gap->VsyncEndedUs,
                     Bc250RingGapPerFrameNs(gap->VsyncEndedUs, (ULONG)Wddm->VSyncReports));
            GuardLog("wddm profile: node %u ring gap us <16:%lu 16:%lu 32:%lu 64:%lu 128:%lu",
                     gapNode, gap->Histogram[0], gap->Histogram[1], gap->Histogram[2], gap->Histogram[3],
                     gap->Histogram[4]);
            GuardLog("wddm profile: node %u ring gap us 512:%lu 2k:%lu 4k:%lu 8k+:%lu",
                     gapNode, gap->Histogram[5], gap->Histogram[6], gap->Histogram[7], gap->Histogram[8]);
        }
    }
    // Which phase grid the vsync-ended class was measured against, and whether any stamp was taken at all: a
    // vsync-ended count of 0 with no stamp means the instrument saw no vblank, not that no gap ended at one. The
    // hardware vblank and the 16 ms software timer are different grids, so a baseline and a window that do not
    // agree here cannot be read against each other.
    GuardLog("wddm profile: ring gap vblank stamps: %ld hardware, %ld software timer",
             Wddm->RingGapVsyncStampsHw, Wddm->RingGapVsyncStampsTimer);
    // C50: where the completion report's DPC-level notification came from. "same pass" is the contract's shape
    // and is what the gate produces; "deferred" is a report that waited for the next dxgkrnl DPC. "unpaired"
    // must be 0 or 1 at a summary taken mid-run and 0 at the stop; anything larger means reports are piling up
    // without a notification, which is a correctness question, not a latency one.
    GuardLog("wddm profile: notify pairing gate %u, %lu reports: %lu same pass, %lu deferred",
             Wddm->NotifyDpcInReport, Wddm->NotifyPairing.Reports, Wddm->NotifyPairing.SamePass,
             Wddm->NotifyPairing.Deferred);
    GuardLog("wddm profile: notify pairing %lu waiting now (worst %lu), %lu notifications carried no report",
             Wddm->NotifyPairing.Unpaired, Wddm->NotifyPairing.MaxUnpaired, Wddm->NotifyPairing.IdleNotifies);
    // The flip path's own reports, on their own counters: a notification that carries one of these is not idle,
    // and "waiting" above is about the completion path alone. "contended" counts the notifications that found
    // another processor inside DxgkCbNotifyDpc and asked dxgkrnl for its DPC instead - the gate-closed shape, so
    // none of them is a lost pairing. A number that is not small says the two DPCs are racing often.
    GuardLog("wddm profile: notify pairing %lu vsync reports (%lu waiting, worst %lu), %lu contended",
             Wddm->NotifyPairing.VsyncReports, Wddm->NotifyPairing.VsyncPending,
             Wddm->NotifyPairing.MaxVsyncPending, Wddm->NotifyPairing.Contended);
    // Undelivered reports. Every number here should be 0: a dropped completion is a fence dxgkrnl was never told
    // about, which ends as a scheduler timeout, and a lost preemption ack ends the same way. They are printed
    // even at 0 so that a TDR in the trail can be read against them instead of being guessed at.
    GuardLog("wddm profile: reports not delivered: node 0 retried %ld dropped %ld",
             Wddm->CompletionRetries[BC250_WDDM_NODE_3D], Wddm->CompletionsDropped[BC250_WDDM_NODE_3D]);
    GuardLog("wddm profile: reports not delivered: node 1 retried %ld dropped %ld, %ld preemption acks lost",
             Wddm->CompletionRetries[BC250_WDDM_NODE_COPY], Wddm->CompletionsDropped[BC250_WDDM_NODE_COPY],
             Wddm->PreemptionReportsLost);
    // D5: a quiet log must never be read as a quiet ring, so the lines HotSubmitLog left out are counted here.
    GuardLog("wddm profile: hot submit log lines left out: %lu (HotSubmitLog off)",
             GfxHotSubmitLinesSkipped(Wddm->Device));
    // BD-097: and the same for the paging submit line, which is rate limited rather than gated (log_rate.h).
    {
        ULONG submits = 0, skipped = 0, summaries = 0;
        GfxPagingLogCounts(Wddm->Device, &submits, &skipped, &summaries);
        GuardLog("wddm profile: paging submit lines: %lu submits, %lu with no line, %lu summary lines",
                 submits, skipped, summaries);
    }
    // Rate-limited preemption lines: report per-node totals so a quiet log never hides real preemption traffic.
    {
        ULONG qCalls[BC250_WDDM_NODE_COUNT_MAX], qSkipped[BC250_WDDM_NODE_COUNT_MAX], qSums[BC250_WDDM_NODE_COUNT_MAX];
        ULONG rCalls[BC250_WDDM_NODE_COUNT_MAX], rSkipped[BC250_WDDM_NODE_COUNT_MAX], rSums[BC250_WDDM_NODE_COUNT_MAX];
        UINT n;
        KIRQL irql;
        KeAcquireSpinLock(&Wddm->Lock, &irql);
        for (n = 0; n < BC250_WDDM_NODE_COUNT_MAX; n++)
        {
            qCalls[n] = Wddm->PreemptQueuedRate[n].Calls;
            qSkipped[n] = Wddm->PreemptQueuedRate[n].Skipped;
            qSums[n] = Wddm->PreemptQueuedRate[n].Summaries;
            rCalls[n] = Wddm->PreemptReportRate[n].Calls;
            rSkipped[n] = Wddm->PreemptReportRate[n].Skipped;
            rSums[n] = Wddm->PreemptReportRate[n].Summaries;
        }
        KeReleaseSpinLock(&Wddm->Lock, irql);
        for (n = 0; n < BC250_WDDM_NODE_COUNT_MAX; n++)
        {
            if (qCalls[n] || rCalls[n])
                GuardLog("wddm profile: preemption node %u: queued %lu (%lu silent, %lu sum), report %lu (%lu silent, %lu sum)",
                         n, qCalls[n], qSkipped[n], qSums[n], rCalls[n], rSkipped[n], rSums[n]);
        }
    }
    // KMD214: the VMID pool. RuleRefusals must be 0: a refusal is a root change of a VMID with a live job that
    // the rule check caught. Busy is the old wait, now only when no VMID of the pool is free.
    {
        BC250_GFX_VMID_COUNTERS vmid;
        GfxVmidCounters(Wddm->Device, &vmid);
        GuardLog("wddm summary: VMID pool %s", vmid.Gate ? "on" : "off");
        GuardLog("wddm summary: VMID pool: %lu claims, %lu reuses, %lu busy, %lu rule refusals", vmid.Claims,
                 vmid.Reuses, vmid.Busy, vmid.RuleRefusals);
        GuardLog("wddm summary: VMID pool FLUSH_TLB: %lu built, %lu VMID invalidations", vmid.Flushes,
                 vmid.FlushVmids);
        // The ring VM flush: the root write and the invalidation as packets in front of the frame. With the gate off
        // both numbers are 0 and the flush was MMIO ahead of every job, as before.
        GuardLog("wddm summary: ring VM flush %s elide %s: %lu frames, %lu same, %lu elided",
                 vmid.RingFlushGate ? "on" : "off", vmid.RingFlushElideGate ? "on" : "off",
                 vmid.RingFlushes, vmid.RingFlushSame, vmid.RingFlushesElided);
    }
    GuardLog("wddm summary: node 1 (paging, %s): %ld hardware submitted, %ld completed, %ld timeouts, %ld refused",
             Wddm->NodeCount > BC250_WDDM_NODE_COPY ? "open" : "closed", Wddm->PagingHwSubmitted,
             Wddm->PagingHwCompleted, Wddm->PagingHwTimeouts, Wddm->PagingHwRefused);
    GuardLog("wddm summary: node 2 (compute, %s): %ld hardware submitted, %ld completed, %ld refused, %ld polls",
             Wddm->NodeCount > BC250_WDDM_NODE_COMPUTE ? "open" : "closed", Wddm->Compute.Submitted,
             Wddm->Compute.Completed, Wddm->Compute.Refused, Wddm->ComputePolls);
    GuardLog("wddm: paging OS-private queue admissions=%ld (no submit allocation)",Wddm->PagingQueueBorrowed);
    // Which node SubmitCommandVirtual was called on, and how the node-1 ones were resolved against the paging
    // buffers. Run 006 had to infer the node-1 count by subtracting presents from submissions (facts M110);
    // no run after it does.
    GuardLog("wddm summary: SubmitCommandVirtual by node: 0: %ld, 1: %ld, %ld private-buffer refusals",
             Wddm->PagingVirtualSubmits[0],Wddm->PagingVirtualSubmits[1],Wddm->PagingVirtualUnmapped);
    GuardLog("wddm summary: paging DMA VA nonzero %lld zero %lld, mapping observations %ld",
             Wddm->PagingDmaVaBuilds,Wddm->PagingDmaZeroVaBuilds,Wddm->PagingDmaVaObserved);
    GuardLog("wddm summary: native DMA transfers %lld fills %lld bytes %lld",
             Wddm->PagingNativeTransfers,Wddm->PagingNativeFills,Wddm->PagingNativeBytes);
    // The other path of the same two operations. A line of its own: the line above keeps its text.
    GuardLog("wddm summary: per-page path: fill calls %lld, transfer calls %lld, bytes %lld, off bound %lld",
             Wddm->PagingPerPageFillCalls,Wddm->PagingPerPageTransferCalls,Wddm->PagingPerPageBytes,
             Wddm->PagingOutsideBound);
    GuardLog("wddm: native PTE copies gate%u ranges%lld",Wddm->NativePteCopies,Wddm->PagingNativePtes);
    GuardLog("wddm summary: native DMA exact disjoint checks %lld",Wddm->PagingDmaGapProofs);
    GuardLog("wddm summary: DMA mapping matches %ld/%ld last VA0x%llX root0x%llX PA0x%llX CPU_PA0x%llX",
             Wddm->PagingDmaVaMatched,Wddm->PagingDmaVaObserved,Wddm->PagingDmaLastVa,
             Wddm->PagingDmaLastRoot,Wddm->PagingDmaLastPa,Wddm->PagingDmaLastCpu);
    GuardLog("wddm summary: BuildPagingBuffer: %ld transfers, %ld fills, %lld bytes, %ld insufficient-buffer",
             Wddm->PagingTransfersBuilt, Wddm->PagingFillsBuilt, Wddm->PagingBytesMoved, Wddm->PagingInsufficientBuffer);
    GuardLog("wddm summary: BuildPagingBuffer: %ld statuses outside the DDI (last op%ld 0x%08lX), %ld inner failures",
             Wddm->PagingContractRefusals, Wddm->PagingContractLastOperation,
             (ULONG)Wddm->PagingContractLastStatus, Wddm->PagingInnerFailures);
    // BC250_LOG_TEXT is 160 bytes: count/bytes pairs keep realistic values (6-digit counts, 11-digit bytes) in one line.
    GuardLog("wddm summary: virtual transfers (count/bytes) to system %ld/%lld, from system %ld/%lld, other %ld/%lld",
             Wddm->PagingXferCount[BC250WddmXferVirtualToSystem], Wddm->PagingXferBytes[BC250WddmXferVirtualToSystem],
             Wddm->PagingXferCount[BC250WddmXferVirtualFromSystem], Wddm->PagingXferBytes[BC250WddmXferVirtualFromSystem],
             Wddm->PagingXferCount[BC250WddmXferVirtualOther], Wddm->PagingXferBytes[BC250WddmXferVirtualOther]);
    GuardLog("wddm summary: physical transfers (count/bytes) to system %ld/%lld, from system %ld/%lld, other %ld/%lld",
             Wddm->PagingXferCount[BC250WddmXferPhysicalToSystem], Wddm->PagingXferBytes[BC250WddmXferPhysicalToSystem],
             Wddm->PagingXferCount[BC250WddmXferPhysicalFromSystem], Wddm->PagingXferBytes[BC250WddmXferPhysicalFromSystem],
             Wddm->PagingXferCount[BC250WddmXferPhysicalOther], Wddm->PagingXferBytes[BC250WddmXferPhysicalOther]);
    GuardLog("wddm summary: aperture map batches %ld, unmap batches %ld",Wddm->PagingMapsBuilt,Wddm->PagingUnmapsBuilt);
    GuardLog("wddm summary: paging fills %ld/%lld bytes, aperture pages mapped %lld unmapped %lld",
             Wddm->PagingFillsBuilt,Wddm->PagingFillBytes,Wddm->PagingMapPages,Wddm->PagingUnmapPages);
    GuardLog("wddm summary: paging TLB invalidations %ld, PTE update batches %ld",
             Wddm->PagingFlushesBuilt,Wddm->PagingUpdatesBuilt);
    GuardLog("wddm summary: paging unsupported (not ready/no root/no translation/system memory/not contiguous) %ld/%ld/%ld/%ld/%ld",
             Wddm->PagingUnsupported[BC250PagingNotReady], Wddm->PagingUnsupported[BC250PagingNoRoot],
             Wddm->PagingUnsupported[BC250PagingNoTranslation], Wddm->PagingUnsupported[BC250PagingSystemMemory],
             Wddm->PagingUnsupported[BC250PagingNotContiguous]);
    GuardLog("wddm summary: presents %ld, flips %ld of %ld address calls (%ld arrived above DISPATCH_LEVEL)",
             Wddm->Calls[WddmDdiPresent], Wddm->Flips, Wddm->Calls[WddmDdiSetVidPnSourceAddress],
             Wddm->FlipsAboveDispatch);
    // BD-403: the presents without a context are not in the count above (no adapter is named in them).
    GuardLog("wddm summary: contextless presents (driver-wide) %ld, redirected %ld, refused %ld",
             g_ContextlessPresents[0], g_ContextlessPresents[1], g_ContextlessPresents[2]);
    // Two lines since 0.7.208, because one line did not fit: on the lab the single line ended in
    // "format/geometry/pitch/size/segment/alignment/gated 0/0/" and every refusal count was gone
    // (BD-070). The first line keeps the text the scan-out trial parses, word for word. The second
    // line carries the refusals and is 158 of the 159 characters a log line holds, so two reason
    // names are short, "geom" and "align". scanout_admit.h gives all ten status names in full and
    // in the order of this line. The admission function applies the rules in another order: it
    // tests alignment before segment.
    //
    // WddmSummary also runs while the adapter runs (the overlay polls it), so the twelve counters
    // go into locals first. Read once per GuardLog call they would be two samples, and the
    // requested count would no longer have to equal the ten admission counts inside one report.
    {
        LONG admit[BC250_SCANOUT_STATUSES];
        LONG flips = Wddm->ScanoutFlips, requests = Wddm->ScanoutRequests;
        ULONG status;

        for (status = 0; status < BC250_SCANOUT_STATUSES; status++)
            admit[status] = Wddm->ScanoutAdmits[status];
        GuardLog("wddm summary: scan-out flips %ld of %ld requested candidates; admission ok/no-alloc/not-requested %ld/%ld/%ld",
                 flips, requests, admit[BC250_SCANOUT_ADMIT_OK], admit[BC250_SCANOUT_NO_ALLOCATION],
                 admit[BC250_SCANOUT_NOT_REQUESTED]);
        GuardLog("wddm summary: scan-out refusals format/geom/pitch/size/segment/align/gated %ld/%ld/%ld/%ld/%ld/%ld/%ld",
                 admit[BC250_SCANOUT_FORMAT], admit[BC250_SCANOUT_GEOMETRY], admit[BC250_SCANOUT_PITCH],
                 admit[BC250_SCANOUT_SIZE], admit[BC250_SCANOUT_SEGMENT], admit[BC250_SCANOUT_ALIGNMENT],
                 admit[BC250_SCANOUT_GATED]);
    }
    // M15.14 increment 2, the create-time and flip-mode witnesses. They are in the summary and not only in
    // the start-time guard-log lines because the per-create lines have a lifetime budget of
    // BC250_WDDM_LOG_CALLS: the compositor's own primaries spend it at boot, so a client started minutes
    // later writes none and "no line" cannot be told from "budget spent" or from "no such create". A
    // counter the trial cannot read is a counter the trial does not have - that was the unreadable verdict
    // of the first increment - so these are printed where `bc250kmd_cli log summary` returns them.
    //   Three lines, by BD-070's rule: what records arrived, what they were, and what the OS asked for.
    // Each record kind is printed as asked/not-asked, in BC250_WDDM_RECORD_* order.
    {
        LONG kind[BC250_WDDM_RECORD_KINDS][2];
        LONG flipFlags[4];
        ULONG slot;

        for (slot = 0; slot < BC250_WDDM_RECORD_KINDS; slot++) {
            kind[slot][0] = Wddm->ScanoutCreates[slot][0];
            kind[slot][1] = Wddm->ScanoutCreates[slot][1];
        }
        for (slot = 0; slot < 4; slot++) flipFlags[slot] = Wddm->ScanoutFlipFlags[slot];
        GuardLog("wddm summary: type0 creates asked/not by record none %ld/%ld v1 %ld/%ld v2 %ld/%ld v3 %ld/%ld",
                 kind[0][0], kind[0][1], kind[1][0], kind[1][1], kind[2][0], kind[2][1],
                 kind[3][0], kind[3][1]);
        GuardLog("wddm summary: type0 creates other %ld/%ld, PRIMARY records %ld, in a resource group %ld",
                 kind[BC250_WDDM_RECORD_OTHER][0], kind[BC250_WDDM_RECORD_OTHER][1],
                 Wddm->ScanoutCreatePrimaries, Wddm->ScanoutCreateResources);
        GuardLog("wddm summary: flip flags mode/immediate/shared-transition/independent %ld/%ld/%ld/%ld, redirected presents %ld",
                 flipFlags[0], flipFlags[1], flipFlags[2], flipFlags[3], Wddm->RedirectedPresents);
        // M15.14 (0.7.216.20): the plane format half. "plane formats 1" is this start's DcnPlaneFormats (the
        // firmware's format decoded), which is also what the caps trailer publishes as PLANE_FORMATS. The flip
        // counts are by plane format (plane_format.h): every flip the hardware was written with, the
        // compositor's own as well as a client's.
        GuardLog("wddm summary: plane formats %lu, flips argb8888/abgr8888/abgr2101010 %ld/%ld/%ld, changes %ld refused %ld",
                 (ULONG)(Wddm->Device->DcnPlaneFormats ? 1 : 0),
                 Wddm->ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ARGB8888],
                 Wddm->ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR8888],
                 Wddm->ScanoutFlipsByFormat[BC250_PLANE_FORMAT_ABGR2101010],
                 Wddm->Device->DcnFormatChanges, Wddm->Device->DcnFormatRefused);
    }
    // The published answer of this start, in the summary and not only in the start-time line: the log ring
    // holds minutes, and a trial that reads the counters an hour after boot would otherwise have to guess
    // whether the compositor was ever offered the flip at all. Without this, "no candidate reached the
    // driver" cannot be told from "nobody was asked", which is the one distinction the whole handshake is
    // about. It is a state, so it is printed as a word, not as a count.
    GuardLog("wddm summary: DirectFlip handshake %s", Wddm->DirectFlipHandshake ? "on" : "off");
    WddmSummaryMpo3(Wddm);
    // BD-223: the scaled plane, with the shape and requestor writes of dcn.c. Verdicts with no count are left out.
    {
        const BC250_DEVICE* device = Wddm->Device;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        ULONG v;
        GuardLog("wddm summary: scaled plane 0x%lX checks off %ld sets %ld scaled %ld refused %ld unapproved %ld",
                 Wddm->ScaledPlane, Wddm->PlaneChecksOff, Wddm->PlaneSets, Wddm->PlaneSetsScaled,
                 Wddm->PlaneSetsRefused, Wddm->PlaneSetsUnapproved);
        for (v = 0; v < BC250_PLANE_VERDICTS; v++)
            if (Wddm->PlaneChecks[v])
                GuardLog("wddm summary: plane check %s %ld", Bc250PlaneVerdictText(v), Wddm->PlaneChecks[v]);
#else
        GuardLog("wddm summary: scaled plane 0x%lX", Wddm->ScaledPlane);
#endif
        if (device != NULL) {
            GuardLog("wddm summary: plane shape writes %ld restores %ld failures %ld mode stamp %ld",
                     device->DcnPlaneShapeWrites, device->DcnPlaneShapeRestores, device->DcnPlaneShapeFailures,
                     device->DcnPlaneModeStamp);
            GuardLog("wddm summary: plane requestor writes %ld restores %ld dropped %ld",
                     device->DcnPlaneRequestorWrites, device->DcnPlaneRequestorRestores,
                     device->DcnPlaneRequestorDropped);
        }
    }
    {
        ULONG v;
        // Check3's scaled planes: the approvals, the refusals of the scaled-plane rule, and its verdicts.
        GuardLog("wddm summary: MPO3 scaled checks ok %ld scaled-rule %ld", Wddm->Mpo3ChecksScaled,
                 Wddm->Mpo3Checks[BC250_MPO3_SCALED_RULE]);
        GuardLog("wddm summary: MPO3 scaled flips %ld unapproved %ld", Wddm->Mpo3SetsScaled,
                 Wddm->Mpo3SetsUnapproved);
        for (v = 0; v < BC250_PLANE_VERDICTS; v++)
            if (Wddm->Mpo3PlaneChecks[v])
                GuardLog("wddm summary: MPO3 plane check %s %ld", Bc250PlaneVerdictText(v), Wddm->Mpo3PlaneChecks[v]);
    }
    // Cumulative counters are not bounded by the detailed-log budget. Read
    // closure after quiescence; individual atomic reads are not one snapshot.
    GuardLog("wddm: CDD interop%u GPU Present gate%u identity probe%u",
        Wddm->CddDwmInterop,Wddm->GpuPresentGate,Wddm->HandleIdentityProbe);
    GuardLog("wddm: DRIVERCAPS returned interop0 %lld interop1 %lld",
        InterlockedCompareExchange64(&Wddm->DriverCapsInteropReturned[0],0,0),
        InterlockedCompareExchange64(&Wddm->DriverCapsInteropReturned[1],0,0));
    for (i=0;i<2;i++)
        GuardLog("wddm: DRIVERCAPS interop%u first100ns%lld last100ns%lld",
            i,InterlockedCompareExchange64(&Wddm->DriverCapsFirstTime[i],0,0),
            InterlockedCompareExchange64(&Wddm->DriverCapsLastTime[i],0,0));
    // BD-324: the first reply of the start, the fields of the "wddm: DRIVERCAPS into" line, which the ring can lose.
    if (InterlockedCompareExchange(&Wddm->DriverCapsKept,0,0) == 2) {
        UCHAR f = Wddm->DriverCapsKeptFlags;
        GuardLog("wddm summary: DRIVERCAPS first %u bytes: wddm %u/%c sched 0x%X mm 0x%X flip 0x%X slots %u "
                 "tdr %c dflip %c rot %c",
            Wddm->DriverCapsKeptSize, Wddm->DriverCapsKeptVersion, Wddm->DriverCapsKeptSource,
            Wddm->DriverCapsKeptSched, Wddm->DriverCapsKeptMm, Wddm->DriverCapsKeptFlip, Wddm->DriverCapsKeptSlots,
            (f & 1) ? '1' : '0', (f & 2) ? '1' : '0', (f & 4) ? '1' : '0');
        GuardLog("wddm summary: DRIVERCAPS first mpo %u planes %lu", (f & 8) ? 1u : 0u, Wddm->DriverCapsKeptPlanes);
    } else {
        GuardLog("wddm summary: DRIVERCAPS first: no reply in this start yet");
    }
    GuardLog("wddm: Blt observation calls%lld capacity%u",
        InterlockedCompareExchange64(&Wddm->PresentObservationCalls,0,0),BC250_PRESENT_OBSERVATIONS);
    for (i=0;i<BC250_PRESENT_OBSERVATIONS;i++) {
        BC250_PRESENT_OBSERVATION* o=&Wddm->PresentObservations[i];
        UINT j;
        // Acquire the immutable payload, skipping a still-active writer.
        if (!InterlockedCompareExchange(&o->Published,0,0)) continue;
        GuardLog("wddm: Blt obs%u interrupt100ns%llu qpc%llu",i,o->InterruptTime,o->Qpc);
        GuardLog("wddm: Blt obs%u ctx%p dev%p flags%x node%u umd%u system%u",
            i,o->Context,o->OwnerDevice,o->Flags,o->Node,o->UmdContext,o->SystemContext);
        GuardLog("wddm: Blt obs%u dma%u private%u offset%u rects%u list%u valid%u snapshot%u",
            i,o->DmaBytes,o->PrivateBytes,o->Offset,o->SubRects,o->ListSize,o->ListValid,o->SnapshotValid);
        GuardLog("wddm: Blt obs%u src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld",
            i,o->Src.left,o->Src.top,o->Src.right,o->Src.bottom,
            o->Dst.left,o->Dst.top,o->Dst.right,o->Dst.bottom);
        for (j=0;j<2;j++) {
            const BC250_WDDM_ALLOCATION_PRIVATE* a=&o->Allocations[j];
            GuardLog("wddm: Blt obs%u side%u handle%p adapter%u va%llX",
                i,j,o->Handles[j],o->PhysicalAdapter[j],o->Va[j]);
            if (o->SnapshotValid)
                GuardLog("wddm: Blt obs%u side%u %ux%u pitch%u fmt%u bytes%llu",
                    i,j,a->Width,a->Height,a->Pitch,a->Format,a->Size);
        }
    }
    GuardLog("wddm: GPU Present calls%lld records%lld rotate%lld refused%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentCalls,0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentRecords,0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentRotates,0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentRefused,0,0));
    GuardLog("wddm: GPU Present submits%lld rejected%lld failed%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentSubmits,0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSubmitRejected,0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSubmitFailed,0,0));
    GuardLog("wddm: GPU Present errors parameter%lld handle%lld color%lld other%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentStatuses[0],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentStatuses[1],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentStatuses[2],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentStatuses[3],0,0));
    // BD-065: the "handle" errors above, split by the snapshot's first failing check.
    GuardLog("wddm: GPU Present snapshot refused stopping%lld unopened%lld owner%lld umdopen%lld unbound%lld "
        "gone%lld umdbacking%lld descriptor%lld same%lld format%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotStopping],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotNotOpened],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotOtherOwner],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotUmdOpened],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotUnbound],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotBackingGone],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotUmdBacking],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotDescriptor],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotSameBacking],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentSnapshotRefusals[Bc250SnapshotFormat],0,0));
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    // Lab flavour: the "parameter" errors above, split by the check of WddmBuildGpuPresent that returned.
    GuardLog("wddm: GPU Present parameter umd%lld flags%lld node%lld list%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentUmdContext],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentFlags],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentNode],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentAllocationList],0,0));
    GuardLog("wddm: GPU Present parameter subarray%lld dma%lld align%lld record%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentSubRectArray],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentDmaBuffer],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentDmaAlignment],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentRecord],0,0));
    GuardLog("wddm: GPU Present parameter adapter%lld va%lld ib%lld subcount%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentPhysicalAdapter],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentVirtualAddress],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentIbOverlap],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentSubRectCount],0,0));
    GuardLog("wddm: GPU Present parameter emitter%lld written%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentEmitter],0,0),
        InterlockedCompareExchange64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentWritten],0,0));
#endif
    GuardLog("wddm: GPU Present geometry scaled%lld clipped%lld",
        InterlockedCompareExchange64(&Wddm->GpuPresentScaled,0,0),InterlockedCompareExchange64(&Wddm->GpuPresentClipped,0,0));
    GuardLog("wddm summary: blit gate %s, %ld blits, %ld skips, %ld sources translated contiguous", Wddm->BlitGate ? "open" : "closed",
             Wddm->Blits, Wddm->BlitSkips, Wddm->BlitTranslations);
    // 2026-09-22 (ADR 0011 consequences, facts M100): where the copy actually landed. BlitsToFlip should be
    // every blit once a flip is live and stays mappable; BlitsMapFailed says how many of BlitsToFirmware are a
    // fallback rather than the ordinary gate-closed/pre-flip case, and the two scanout-remap counters say how
    // much of that mapping work DcnScanoutMapping actually did (once a flip, not once a present - M97).
    // Two lines since 0.7.208 (BD-070): the text alone is 162 characters, so the one line this was
    // never printed its remap and last-blit numbers at all. Both lines keep the same prefix. They
    // are two samples while the adapter runs, like every other counter in this summary, and no
    // number on one line has to be added to a number on the other.
    GuardLog("wddm summary: blit destination: %ld to the flipped surface, %ld to the POST framebuffer (%ld a "
             "failed-mapping fallback)",
             Wddm->BlitsToFlip, Wddm->BlitsToFirmware, Wddm->BlitsMapFailed);
    GuardLog("wddm summary: blit destination: %ld scanout remaps (%ld failed), last blit %ld rows, %ld seeds",
             Wddm->Device->DcnScanoutRemaps, Wddm->Device->DcnScanoutMapFailed, Wddm->BlitRowsLast, Wddm->BlitSeeds);
    GuardLog("wddm summary: widest blit %ld rows", Wddm->BlitRowsMax);
    GuardLog("wddm summary: last blit reading %ld, %ldx%ld pitch %ld, %ld rectangles, source physical 0x%llX",
             Wddm->BlitReadingLast, Wddm->BlitWidthLast, Wddm->BlitHeightLast, Wddm->BlitPitchLast,
             Wddm->BlitSubRectsLast, (ULONGLONG)Wddm->BlitSourceLast);
    GuardLog("wddm summary: vsync %s, %ld ticks, %ld reported, %ld owed-while-off",
             InterlockedCompareExchange(&Wddm->VSyncEnabled, 0, 0) ? "enabled" : "not enabled by ControlInterrupt",
             Wddm->VSyncTicks, Wddm->VSyncReports, Wddm->VSyncOwedWhileDisabled);
    // ADR 0011 point 3 step 3 (0.7.24): VidPn flip gate. Every counter here stays 0 with EnableVidPnFlip
    // closed, same convention as the node 1 line above.
    GuardLog("wddm summary: visibility calls %ld source 0x%08X requested %u status 0x%08X current %u",
             Wddm->Device->VisibilityCalls,Wddm->Device->VisibilityLastSource,
             Wddm->Device->VisibilityLastRequested,Wddm->Device->VisibilityLastStatus,Wddm->Device->SourceVisible);
    GuardLog("wddm summary: display mode %u blanked %u write %u commit calls %ld power-transition %u powered-off %u",
             Wddm->Device->ModeActive,Wddm->Device->DcnBlanked,Wddm->Device->DcnWriteEnabled,
             Wddm->Device->CommitPowerCalls,Wddm->Device->CommitLastPowerTransition,Wddm->Device->CommitLastPoweredOff);
    GuardLog("wddm summary: display commit power-only %ld visible-link-off %ld",
             Wddm->Device->CommitPowerOnly,Wddm->Device->VisibilityLinkOff);
    {
        LARGE_INTEGER frequency;
        ULONG count=(ULONG)Wddm->Device->VisibilityCalls;
        ULONG n,retained=count<BC250_VISIBILITY_HISTORY_COUNT?count:BC250_VISIBILITY_HISTORY_COUNT;
        (void)KeQueryPerformanceCounter(&frequency);
        GuardLog("wddm visibility: true %lu false %lu failures %lu first-true 0x%08X last-true 0x%08X QPC %lld",
                 Wddm->Device->VisibilityTrueCalls,Wddm->Device->VisibilityFalseCalls,Wddm->Device->VisibilityFailures,
                 Wddm->Device->VisibilityFirstTrueStatus,Wddm->Device->VisibilityLastTrueStatus,frequency.QuadPart);
        for (n=0;n<retained;n++)
        {
            const BC250_VISIBILITY_EVENT* event=&Wddm->Device->VisibilityHistory[
                (count-retained+n)%BC250_VISIBILITY_HISTORY_COUNT];
            GuardLog("wddm visibility event: %lu src %lu req %lu status %08X visible %lu blank %lu qpc %lld..%lld",
                     event->Call,event->Source,event->Requested,event->Status,event->SourceVisible,event->Blanked,
                     event->BeginQpc,event->EndQpc);
        }
    }
    GuardLog("wddm summary: dcn lock acknowledgement timeouts %ld",
             InterlockedCompareExchange(&Wddm->Device->DcnLockTimeouts, 0, 0));
    // Two lines since 0.7.208 (BD-070): the text of the one line this was is 133 characters, so
    // after a long session the five vsync counts fell off the end of it. The first line keeps the text the
    // overlay and the scan-out trial parse. The second line says "vidpn flip vsyncs" and not
    // "vidpn flip <state>:", so that neither parser can take it for the flip line. The two lines
    // are two samples while the adapter runs, and no number on one is added to a number on the
    // other: the vsync counts come from the interrupt, the flip counts from the present path.
    GuardLog("wddm summary: vidpn flip %s: %ld hardware flips, %ld refused",
             Wddm->Device->VidPnFlipEnabled ? "open" : "closed", Wddm->Device->DcnFlipsHardware,
             Wddm->Device->DcnFlipRefused);
    GuardLog("wddm summary: vidpn flip vsyncs %ld armed, %ld acked, %ld refused, %ld completion-deferred, %ld old-buffer-reports",
             Wddm->Device->DcnVsyncArmed, Wddm->Device->DcnVsyncTicks, Wddm->Device->DcnVsyncRefused,
             Wddm->Device->DcnVsyncDeferred, Wddm->Device->DcnVsyncOldBufferReports);
    // BD-170: the immediate flips (dcn.c's DcnImmediateObserve) with their outcomes, the same-address promotions and
    // the DMA flips Present refused; the flip state machine (section 7.2) by edge, result, writer and E5; then the
    // last immediate-flip records, oldest first. The mean time to P' is sum / done. The counters are sampled without
    // a lock like the lines above; each record is a whole copy under its own sequence lock.
    {
        const BC250_DEVICE* device = Wddm->Device;
        const LONG next = device->DcnImmediateRecordNext;
        ULONG n;
        BC250_DCN_IMMEDIATE_RECORD record;
        GuardLog("wddm summary: immediate %ld programmed, %ld same-frame, %ld promoted; Present DMA flips refused %ld",
                 device->DcnImmediateFlips, device->DcnImmediateSameFrame, Wddm->ImmediatePromotions,
                 Wddm->DmaFlipsRefused);
        GuardLog("wddm summary: immediate outcome done %ld late %ld pending %ld primary-other %ld read-failed %ld superseded %ld",
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_DONE],
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_DONE_LATE],
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_PENDING],
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_PRIMARY_OTHER],
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_READ_FAILED],
                 device->DcnImmediateOutcomes[BC250_DCN_IMMEDIATE_SUPERSEDED]);
        GuardLog("wddm summary: immediate done max %ld us sum %lld us, observe max %ld us overruns %ld, flip in L max %ld us",
                 device->DcnImmediateDoneMaxUs, device->DcnImmediateDoneSumUs, device->DcnImmediateObserveMaxUs,
                 device->DcnImmediateOverruns, Wddm->FlipLockedMaxUs);
        // The edges in flip_state.h's order (F0 F1 A W-v W-i W-u E), the results of edge E (refused, success,
        // program fault, U), and the exclusive answers of A.
        GuardLog("wddm summary: flip edges f0 %ld f1 %ld a %ld wv %ld wi %ld wu %ld e %ld",
                 Wddm->FlipEdges[BC250_FLIP_EDGE_FAULTING], Wddm->FlipEdges[BC250_FLIP_EDGE_OVERLAP],
                 Wddm->FlipEdges[BC250_FLIP_EDGE_REFUSED], Wddm->FlipEdges[BC250_FLIP_EDGE_DEPOSIT_VSYNC],
                 Wddm->FlipEdges[BC250_FLIP_EDGE_DEPOSIT_DRAINED], Wddm->FlipEdges[BC250_FLIP_EDGE_DEPOSIT_UNPROVEN],
                 Wddm->FlipEdges[BC250_FLIP_EDGE_PROGRAM]);
        GuardLog("wddm summary: flip results of e refused %ld ok %ld fault %ld u %ld",
                 Wddm->FlipResults[BC250_FLIP_RESULT_REFUSED], Wddm->FlipResults[BC250_FLIP_RESULT_SUCCESS],
                 Wddm->FlipResults[BC250_FLIP_RESULT_FAULT_PROGRAM], Wddm->FlipResults[BC250_FLIP_RESULT_UNPROVEN]);
        GuardLog("wddm summary: flip writers faulting %ld high %ld sync-failed %ld low-sync-failed %ld resumed %ld",
                 Wddm->WriterFaulting, Wddm->WriterHigh, Wddm->WriterSyncFailed, Wddm->LowSyncFailed,
                 Wddm->DepositsResumed);
        GuardLog("wddm summary: flip end-programs %ld owed-invalidated %ld owed-reported %ld flushes %ld destroy-unsync %ld",
                 Wddm->EndPrograms, Wddm->OwedInvalidated, Wddm->OwedReported, Wddm->FlipFlushes,
                 Wddm->DestroyUnsynchronized);
        GuardLog("wddm summary: flip writer-busy %ld recovery-pending %ld owed-retired %ld retire-owed %u",
                 Wddm->WriterBusy, Wddm->WriterRecovery, Wddm->OwedRetired, (unsigned)WddmPrimaryRetireOwed(Wddm));
        {
            ULONG kind;
            for (kind = 0; kind < BC250_WRITER_KINDS; kind++)
                GuardLog("wddm summary: flip writer kind %lu busy %ld refused %ld", kind, Wddm->WriterBusyByKind[kind],
                         Wddm->WriterRefusedByKind[kind]);
        }
        GuardLog("wddm summary: flip writer refused %ld last kind %lu at %s answer %lu status %08lX",
                 Wddm->WriterRefused, Wddm->WriterRefusedKind, WddmWriterRefusedSite(Wddm->WriterRefusedSite),
                 Wddm->WriterRefusedAnswer, (ULONG)Wddm->WriterRefusedStatus);
        GuardLog("wddm summary: bridge programmed %ld retired %ld failed %ld",
                 Wddm->WriterBridgePrograms, Wddm->WriterBridgeRetired, Wddm->WriterBridgeFailures);
        GuardLog("wddm summary: flip e5 %ld faulting %ld code 0x%06lX node %u blank %08lX",
                 Wddm->FlipFaults, Wddm->Faulting, Wddm->FaultCode, Wddm->FaultNode, (ULONG)Wddm->FaultBlank);
        GuardLog("wddm summary: flip e5 notified %ld failed %ld drain %ld/%ld; exclusive refused %ld failed %ld",
                 Wddm->FaultNotified, Wddm->FaultNotifyFailed, Wddm->FaultDrain, Wddm->FaultDrainReads,
                 Wddm->ExclusiveRefused, Wddm->ExclusiveFailed);
        // W-u (section 7.2): the deposits made with the plane not proven drained, each with its record code, writer,
        // generation, request and time to the writer's End; then the longest such time. Oldest first.
        {
            static const char* const ends[BC250_WU_ENDS] = {
                "open", "unblank", "end", "end-refused", "end-fault", "superseded", "dropped" };
            BC250_WDDM_WU_COPY wu;
            ULONG k;
            if (!WddmWuCopy(Wddm->Device, Wddm, &wu))
                GuardLog("wddm summary: flip wu %ld, records unavailable (no section)",
                         Wddm->FlipEdges[BC250_FLIP_EDGE_DEPOSIT_UNPROVEN]);
            else
            {
                GuardLog("wddm summary: flip wu %ld, records %ld, to-end max %ld us",
                         Wddm->FlipEdges[BC250_FLIP_EDGE_DEPOSIT_UNPROVEN], wu.Next, wu.ToEndMaxUs);
                for (k = 0; k < BC250_WDDM_WU_RECORDS; k++)
                {
                    const BC250_WDDM_WU_RECORD* r = &wu.Records[((ULONG)wu.Next + k) % BC250_WDDM_WU_RECORDS];
                    if (r->Record == 0) continue;
                    GuardLog("flip wu %ld: code 0x%06lX writer %lu gen %lu card 0x%llX flags 0x%03lX", r->Record,
                             r->Code, r->Writer, r->Generation, r->Request, r->Flags);
                    GuardLog("flip wu %ld: deposit %lu to-end %ld us %s", r->Record, r->Deposit, r->ToEndUs,
                             r->End < BC250_WU_ENDS ? ends[r->End] : "unknown");
                }
            }
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        // Lab flavour (WddmWitness): Q, the shipping decision, against the witnesses read after it. Three lines a
        // record, each with its slot and request: the decision and the witnesses (q, fresh, e, r1, r2 as 0 or 1), the
        // addresses, the raw words. Slot 16 is the last request, whatever it showed.
        {
            BC250_WDDM_WITNESS_COPY wc;
            ULONG k;
            if (!WddmWitnessCopy(Wddm->Device, Wddm, &wc))
                GuardLog("wddm summary: flip witness (lab) unavailable (no section)");
            else
            {
                GuardLog("wddm summary: flip witness (lab) requests %ld read-failed %ld stale %ld order %ld",
                         wc.Requests, wc.ReadFailed, wc.Stale, wc.Order);
                GuardLog("wddm summary: flip witness (lab) qe %ld qr %ld er %ld kept %ld lost %ld", wc.Qe, wc.Qr,
                         wc.Er, wc.Kept, wc.Lost);
                for (k = 0; k <= BC250_WDDM_WITNESS_RECORDS; k++)
                {
                    const BC250_WDDM_WITNESS_RECORD* r = k < BC250_WDDM_WITNESS_RECORDS ? &wc.Records[k] : &wc.Last;
                    if (r->Request == 0 || (k < BC250_WDDM_WITNESS_RECORDS && k >= (ULONG)wc.Kept)) continue;
                    GuardLog("flip witness %lu req %ld: gen %lu flags 0x%03lX outcome %lu result %lu "
                             "q/fresh/e/r1/r2 %c%c%c%c%c", k, r->Request, r->Generation, r->Flags, r->Outcome,
                             r->Result, r->Q ? '1' : '0', r->Fresh ? '1' : '0', r->E ? '1' : '0', r->R1 ? '1' : '0',
                             r->R2 ? '1' : '0');
                    GuardLog("flip witness %lu req %ld: card 0x%llX phys 0x%llX earliest 0x%llX/0x%llX", k,
                             r->Request, r->Card, r->Physical, r->Earliest1, r->Earliest2);
                    GuardLog("flip witness %lu req %ld: pending before %08lX after %08lX",
                             k, r->Request, r->PendingBefore, r->PendingAfter);
                    GuardLog("flip witness %lu req %ld: arm %08lX read %08lX int %08lX/%08lX/%08lX "
                             "words %08lX %08lX %08lX %08lX", k, r->Request, (ULONG)r->ArmStatus,
                             (ULONG)r->ReadStatus, r->InterruptBefore, r->InterruptCleared, r->Interrupt, r->Low1,
                             r->High1, r->High2, r->Low2);
                }
            }
        }
#endif
        {
            const LONG calls = Wddm->VSyncControlCalls;
            const LONG kept = calls < (LONG)BC250_WDDM_VSYNC_CONTROL_EVENTS ? calls : (LONG)BC250_WDDM_VSYNC_CONTROL_EVENTS;
            LARGE_INTEGER frequency;
            LONG k;
            // The QPC now and its frequency, so that the age of each event below can be read from the log alone.
            const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
            GuardLog("wddm summary: vsync control %ld calls, on %ld off %ld, last %ld, QPC now %lld at %lld/s", calls,
                     Wddm->VSyncControlOn, Wddm->VSyncControlOff, kept, now.QuadPart, frequency.QuadPart);
            for (k = calls - kept; k < calls; k++)
            {
                const BC250_WDDM_VSYNC_CONTROL* event = &Wddm->VSyncControl[(ULONG)k % BC250_WDDM_VSYNC_CONTROL_EVENTS];
                GuardLog("wddm vsync control %ld: %s qpc %lld owed 0x%llX", event->Call, event->On ? "on" : "off",
                         event->Qpc, (ULONGLONG)event->Owed);
            }
        }
        // Three lines a record. On the first, "physical" is the request and "seen" the last PRIMARY_SURFACE_ADDRESS
        // sample, both physical. The second line's times are ProgramUs/FirstUs/ClearUs/DoneUs/EndUs (bc250kmd.h). The
        // third line's "read S/N" is ReadStatus/Samples, and its flags are the request's.
        for (n = 0; n < BC250_DCN_IMMEDIATE_RECORDS; n++)
        {
            const ULONG slot = ((ULONG)next + n) % BC250_DCN_IMMEDIATE_RECORDS;
            const ULONG copied = WddmImmediateRecordCopy(device, slot, &record);
            if (copied == 0) continue;
            if (copied == 2) { GuardLog("immediate flip slot %lu: unavailable (changed during the copy)", slot); continue; }
            GuardLog("immediate flip %ld: %s card 0x%llX physical 0x%llX seen 0x%llX",
                     record.Sequence, WddmImmediateOutcomeText(record.Outcome), record.CardAddress, record.Physical,
                     record.Observed);
            GuardLog("immediate flip %ld: gen %lu frame %08lX pos %08lX..%08lX ctl %08lX us %ld/%ld/%ld/%ld/%ld",
                     record.Sequence, record.Generation, record.Frame, record.PositionBefore, record.PositionAfter,
                     record.Control, record.ProgramUs, record.FirstUs, record.ClearUs, record.DoneUs, record.EndUs);
            GuardLog("immediate flip %ld: read %08lX/%lu flags 0x%03lX", record.Sequence, (ULONG)record.ReadStatus,
                     record.Samples, record.Flags);
        }
    }
    // Independently sampled counters/times: no interrupt lock and no per-frame logging.
    // Counters/times are independently sampled, not an atomic incident record.
    GuardLog("vsync skip: odd %ld read %ld same %ld changed %ld",
             Wddm->Device->DcnVsyncSkipOddGeneration, Wddm->Device->DcnVsyncSkipReadFailure,
             Wddm->Device->DcnVsyncSkipSameAddress, Wddm->Device->DcnVsyncSkipChangedGeneration);
    GuardLog("vsync skip100ns: odd %lld read %lld same %lld changed %lld",
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncSkipOddGenerationTime,0,0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncSkipReadFailureTime,0,0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncSkipSameAddressTime,0,0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncSkipChangedGenerationTime,0,0));
    GuardLog("vsync vector: DPC polls %ld ACKs %ld sync-failures %ld",
             Wddm->Device->DcnVsyncDpcPolls, Wddm->Device->DcnVsyncDpcAcked,
             Wddm->Device->DcnVsyncDpcSyncFailures);
    GuardLog("vsync diagnostic: irq %ld no-mmio %ld flip-off %ld unarmed %ld",
             Wddm->Device->InterruptCount, Wddm->Device->DcnVsyncNoMmio,
             Wddm->Device->DcnVsyncFlipDisabled, Wddm->Device->DcnVsyncUnarmed);
    GuardLog("vsync diagnostic: no-event %ld read-fail %ld ack-fail %ld",
             Wddm->Device->DcnVsyncNoEvent, Wddm->Device->DcnVsyncReadFailed, Wddm->Device->DcnVsyncAckFailed);
    GuardLog("vsync diagnostic: 100ns irq %lld entry %lld ack %lld notify %lld status %08lX",
             InterlockedCompareExchange64(&Wddm->Device->InterruptLastTime, 0, 0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncEntryTime, 0, 0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncAckTime, 0, 0),
             InterlockedCompareExchange64(&Wddm->Device->DcnVsyncNotifyTime, 0, 0),
             (ULONG)Wddm->Device->DcnVsyncLastStatus);
    if (Wddm->ReportFailures != 0)
        GuardLog("wddm summary: *** %ld reports refused by DxgkCbSynchronizeExecution ***", Wddm->ReportFailures);

    // The one result that changes what stage A means: the scheduler declaring this adapter hung. Loud, and
    // repeated here even though every call was logged where it happened, because the summary may be all anybody
    // reads.
    if (Wddm->Calls[WddmDdiResetFromTimeout] != 0 || Wddm->Calls[WddmDdiRestartFromTimeout] != 0 ||
        Wddm->Calls[WddmDdiResetEngine] != 0)
        GuardLog("wddm summary: *** TDR: ResetEngine %ld, ResetFromTimeout %ld, RestartFromTimeout %ld - the "
                 "scheduler timed this adapter out ***", Wddm->Calls[WddmDdiResetEngine],
                 Wddm->Calls[WddmDdiResetFromTimeout], Wddm->Calls[WddmDdiRestartFromTimeout]);
    else
        GuardLog("wddm summary: no TDR (ResetEngine, ResetFromTimeout and RestartFromTimeout were never called)");
    GuardLog("wddm summary: adapter recovery mode %lu: %ld reset(s), %ld refused, %ld restart(s), %ld eviction(s)",
             Wddm->AdapterRecovery, Wddm->AdapterResets, Wddm->AdapterRefusals, Wddm->AdapterRestarts,
             Wddm->PagingEvictionNotices);
    // Counted since the driver image was loaded, not since this start: the counter cannot live in the block.
    GuardLog("wddm summary: CollectDbgInfo called %ld time(s) since the driver was loaded", g_CollectDbgInfoCalls);
}

// Reached from DxgkDdiEscape, and holds the pointer across some 40 GuardLog calls while WddmStop frees the block.
// No lock covers that, and none inside the block could (it would be freed with it). What covers it is dxgkrnl:
// DxgkDdiStopDevice is a Level Three call - "only a single thread (the calling thread) is within the kernel-mode
// driver", the one documented exception being QueryAdapterInfo against SetPowerState and QueryChildRelations - so
// no escape runs while WddmStop does (LEARN display/threading-and-synchronization-third-level). The escape's own
// side of it is enforced, not assumed: display.c refuses BC250_ESCAPE_LOG_SUMMARY unless the caller asked for
// HardwareAccess without NoAdapterSynchronization, which makes this a Level Two call (-second-level).
// The GDI totals so far, for `log summary only` on a running adapter. WddmStop writes the full set once, at
// the stop; this is the part that a lab arm reads between two runs without a device stop (BD-306: the
// same-surface counters show whether the OS sent same-allocation BitBlts to RenderGdi at all). The counters
// keep counting while the lines are written, so two numbers of one line can come from different moments.
static void WddmGdiLiveSummary(_In_ BC250_WDDM* Wddm)
{
    if (Wddm->GdiRenderCalls == 0)
    {
        GuardLog("wddm: gdi live no RenderGdi calls (hardware acceleration %s)",
                 Wddm->GdiHwAccel ? "on" : "off");
        return;
    }
    GuardLog("wddm: gdi live totals calls%lld commands%lld items%lld dwords%lld",
             Wddm->GdiRenderCalls, Wddm->GdiRenderCommands, Wddm->GdiRenderItems, Wddm->GdiRenderDwords);
    GuardLog("wddm: gdi live drops call%lld malformed%lld outside%lld empty%lld",
             Wddm->GdiRenderRefusedCall, Wddm->GdiRenderMalformed, Wddm->GdiRenderOutside,
             Wddm->GdiRenderEmpty);
    GuardLog("wddm: gdi live overflow%lld item-refused%lld scope-refused%lld",
             Wddm->GdiRenderOverflow, Wddm->GdiRenderItemRefused, Wddm->GdiRenderScopeRefused);
    GuardLog("wddm: gdi live same-skip%lld ordered%lld reordered%lld unordered%lld",
             Wddm->GdiRenderSameSkip, Wddm->GdiRenderSameOrdered,
             Wddm->GdiRenderSameReordered, Wddm->GdiRenderSameUnordered);
}

void WddmSummary(_In_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;

    if (wddm == NULL)
    {
        GuardLog("wddm summary: the full table is not running (EnableFullWddm closed, or no pool at the start)");
        return;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bd289ProbeSummary();            // BD-289: the counters and the bd289 ring first, before the block fills
#endif
    ConnectorLinkLogOpen(Device);
    ConnectorLogChildSummary(Device);   // BD-341: what Windows was told about the child, after the ring wrapped
    DcnLogVsyncSnapshot(Device);
    DcnLogOutputSnapshot(Device);       // BD-422: the wire timing, DIG FIFO and pipe geometry of pipe 0 now
    DpmLogSummary(Device);
    InteropLogSummary(Device);
    WddmSummaryOf(wddm);
    WddmGdiLiveSummary(wddm);
    VidMmSummary(Device);
}

// BC250_ESCAPE_GET_INFO (2026-09-22, the overlay's live panel): the two counters worth a glance from outside
// stage A, without handing the whole BC250_WDDM struct across translation units the way WddmSummary's caller
// never needs to. Both 0 when the gate is closed (Device->Wddm is NULL then), same as WddmSummary answers either way.
void WddmCounters(_In_ const BC250_DEVICE* Device, _Out_ LONG* Blits, _Out_ LONG* Flips)
{
    const BC250_WDDM* wddm = (const BC250_WDDM*)Device->Wddm;

    *Blits = (wddm != NULL) ? wddm->Blits : 0;
    *Flips = (wddm != NULL) ? wddm->Flips : 0;
}

// The start witness's QUIET test (start_health.c): the generation of the last primary programming that succeeded,
// sampled the way WddmReadCompletedPrimary samples it, with interlocked reads only (no BAR access). The caller
// holds StartHealth.Lock over an open witness: every stop closes the witness under that lock (GuardRecordStopBegin,
// pnp.c) before WddmStop detaches and frees this state, so the state cannot go away under the read.
BOOLEAN WddmPrimaryProgrammed(_In_ const BC250_DEVICE* Device, _Out_ ULONG* Sequence)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BC250_SOURCE_SCANOUT* source = WddmSource(wddm, 0u);
    LONG generation;
    ULONG programmed;

    *Sequence = 0;
    if (source == NULL) return FALSE;
    generation = InterlockedCompareExchange(&source->PrimarySequence, 0, 0);
    if (generation & 1) return FALSE;
    programmed = (ULONG)InterlockedCompareExchange(&source->PrimaryProgrammedSequence, 0, 0);
    if (InterlockedCompareExchange(&source->PrimarySequence, 0, 0) != generation) return FALSE;
    *Sequence = programmed;
    return TRUE;
}

// ---- start, stop, DPC ------------------------------------------------------------------------------------------

static BOOLEAN WddmMemoryLayout(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset, _Out_ ULONGLONG* Length,
                                _Out_ ULONGLONG* TableOffset, _Out_ ULONGLONG* TableLength);
static void WddmSettleLargePageLayout(_Inout_ BC250_DEVICE* Device, ULONG SmallCarveout);

// BD-296 part (b) / BD-223: the compositor report of the router (WddmDesktopCompositorEscape) and the witnesses of
// the placement rules that read it belong to one start. Clear Reported first so a concurrent caps query never reads
// stale GPU state across a restart.
static void WddmResetDesktopStart(_Inout_ BC250_DEVICE* Device)
{
    InterlockedExchange(&Device->DesktopCompositorReported, 0);
    InterlockedExchange(&Device->DesktopCpuCompositor, 0);
    InterlockedExchange(&Device->DesktopCompositorChanges, 0);
    InterlockedExchange(&Device->DesktopCompositorRefused, 0);
    InterlockedExchange(&Device->GdiCpuCompositorPlaced, 0);
    InterlockedExchange(&Device->GdiLocalWindowPlaced, 0);
    InterlockedExchange(&Device->ApertureOffered, 0);
}

static void WddmUnbindAllOtgs(_Inout_ BC250_DEVICE* Device)
{
    ULONG k;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
        Bc250OtgUnbind(Device->Otg, &Device->OtgActiveMask, k);
    InterlockedExchange(&Device->OtgActiveMask, 0);
}

static void WddmOtgInvalidateAll(_Inout_ BC250_DEVICE* Device)
{
    ULONG k;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
        (void)WddmOtgInvalidateEpoch(Device, k);
}

static void WddmBindInitialOtg(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm)
{
    WddmUnbindAllOtgs(Device);
    Wddm->VSyncTargetId = BC250_CHILD_UID;
    if (Wddm->SourceCount > 0u)
        Bc250OtgBind(Device->Otg, &Device->OtgActiveMask, 0u, Wddm->VSyncTargetId, 0u);
}

typedef struct _BC250_WDDM_OTG_EPOCH {
    BC250_DEVICE* Device;
    ULONG OtgIndex;
} BC250_WDDM_OTG_EPOCH;

static BOOLEAN WddmOtgInvalidateEpochLocked(_In_ PVOID Context)
{
    const BC250_WDDM_OTG_EPOCH* req = (const BC250_WDDM_OTG_EPOCH*)Context;
    Bc250OtgInvalidateEpoch(req->Device->Otg, req->OtgIndex);
    return TRUE;
}

BOOLEAN WddmOtgInvalidateEpoch(_Inout_ BC250_DEVICE* Device, ULONG OtgIndex)
{
    BC250_WDDM_OTG_EPOCH req;
    BOOLEAN returned = FALSE;

    if (Device == NULL || OtgIndex >= BC250_OTG_COUNT) return FALSE;
    Bc250OtgMarkInvalidationPending(Device->Otg, OtgIndex);
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL)
        return FALSE;
    req.Device = Device;
    req.OtgIndex = OtgIndex;
    return (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
                                                              WddmOtgInvalidateEpochLocked, &req, 0, &returned)) &&
            returned) ? TRUE : FALSE;
}

static BOOLEAN WddmOtgFlushPendingLocked(_In_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    Bc250OtgFlushPendingLocked(device->Otg);
    return TRUE;
}

BOOLEAN WddmOtgFlushPendingInvalidations(_Inout_ BC250_DEVICE* Device)
{
    BOOLEAN returned = FALSE;

    if (Device == NULL) return FALSE;
    if (!Bc250OtgAnyInvalidationPending(Device->Otg)) return TRUE;
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL)
        return FALSE;
    return (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
                                                              WddmOtgFlushPendingLocked, Device, 0, &returned)) &&
            returned) ? TRUE : FALSE;
}

static ULONG WddmInitialSourceCount(_In_ const BC250_DEVICE* Device)
{
    const BC250_DISPLAY_INVENTORY inv = Bc250DisplayStartInventory(Device->DisplayBackend, Device->DcnCaps);
    return inv.Sources < BC250_SCANOUT_SOURCES ? inv.Sources : BC250_SCANOUT_SOURCES;
}

NTSTATUS WddmStart(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm;
    BC250_START_REPORT* startup=NULL;
    void** buckets;
    BOOLEAN vidmmPrepared=FALSE;
    NTSTATUS status;
    ULONGLONG segmentOffset, segmentLength, tableOffset, tableLength;
    RTL_OSVERSIONINFOW osVersion;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    const BOOLEAN phoenixLive = PhoenixKmdIsLiveWddm(Device);
#else
    const BOOLEAN phoenixLive = FALSE;
#endif

    Device->FullWddm = g_FullWddm;
    Device->Wddm = NULL;
    if (!phoenixLive) RtlZeroMemory(&Device->WddmAperture,sizeof(Device->WddmAperture));
    Device->WddmApertureRequest = 0;
    Device->SystemPages64K = FALSE;
    Device->SystemSizes64K = FALSE;
    Device->ComposedSourceModes = FALSE;
    Device->CommittedSourceFormat = 0;
    InterlockedExchange(&Device->CommittedWireBpc, 8);
    InterlockedExchange(&Device->CommittedHdr10, 0);
    InterlockedExchange(&Device->CommittedVrrActive, 0);
    InterlockedExchange(&Device->CommittedVrrMinVTotal, 0);
    InterlockedExchange(&Device->CommittedVrrMaxVTotal, 0);
    InterlockedExchange(&Device->LastProgrammedVTotalMin, 0);
    InterlockedExchange(&Device->LastProgrammedVTotalMax, 0);
    Device->PendingVrrVTotalMin = 0u;
    Device->PendingVrrVTotalMax = 0u;
    RtlZeroMemory(&Device->CommittedVrrRange, sizeof(Device->CommittedVrrRange));
    RtlZeroMemory(&Device->CommittedVrrTiming, sizeof(Device->CommittedVrrTiming));
    RtlZeroMemory(Device->TargetColor, sizeof(Device->TargetColor));
    Device->LargePageLayout = FALSE;
    Device->LargePages = FALSE;
    if (!g_FullWddm) return STATUS_SUCCESS;                            // gate closed: this file does nothing at all
    if (Device->Profile == NULL) return STATUS_INVALID_DEVICE_STATE;
    RtlZeroMemory(&osVersion, sizeof(osVersion));
    osVersion.dwOSVersionInfoSize = sizeof(osVersion);
    status = RtlGetVersion(&osVersion);
    if (!NT_SUCCESS(status)) return status;
    // 0.7.201: source modes of the composed formats (display_modes.h), on unless the value is 0.
    Device->ComposedSourceModes = GuardReadSetting(L"OfferComposedSourceModes", 1) != 0;
    GuardLog("wddm: composed source modes %s", Device->ComposedSourceModes ? "offered" : "off");
    // Large pages for VRAM, as amdgpu maps it: a directory entry with PDE_PTE and the fragment of its range, 2 MiB at
    // level 1 (fact M808) and 1 GiB at level 2. Read before the first WddmMemoryLayout of this start, because the
    // layout, the GpuMmu caps and the translation of a LargePage entry must agree for the whole start.
    //   0 (absent): the layout and the 4 KB mappings of earlier drivers. The code default, for a start without the
    //               package's DefaultsV2 (driver/state/catalog.json).
    //   1: large pages, on the layout of 2. The package default since tester.35 (catalog factory 1): on unit A it
    //      took Qwen3-8B Q8_0 pp512 from 252 to 572 tokens/s with the same perplexity and test-backend-ops results,
    //      and the layout costs only the VRAM under the first 1 GiB boundary. VidMm put 2 MiB pages at level 1
    //      (63222 entries, none refused) and no 1 GiB page at level 2: the documented use of a large page is a
    //      leaf table replaced by one entry (d3dkmddi.h DXGK_ALLOCATIONINFOFLAGS DisableLargePageMapping), so the
    //      level 2 encoding below is kept for the contract but has no read-back on unit A.
    //   2: the layout of 1 (segment base on 1 GiB, 2 MiB placement) with 4 KB mappings. The control that tells
    //      the effect of the page size from the effect of the layout.
    // What is read here is the request. A carve-out that holds no 1 GiB boundary cannot have the layout of 1 and 2:
    // WddmSettleLargePageLayout decides below, with LargePagesSmallCarveout, what such a start gets.
    {
        const ULONG asked = GuardReadSetting(L"LargePages", phoenixLive ? 1u : 0u);
        const BOOLEAN phoenixSubGib = (BOOLEAN)(phoenixLive && Device->VramLength < BC250_VIDMM_GIANT_PAGE_BYTES);
        Device->LargePageLayout = (asked == 1 || asked == 2)
                                      ? (phoenixSubGib ? BC250_LARGE_PAGE_LAYOUT_HUGE : BC250_LARGE_PAGE_LAYOUT_GIANT)
                                      : BC250_LARGE_PAGE_LAYOUT_NONE;
        Device->LargePages = (asked == 1);
        GuardLog("wddm: LargePages %lu: %s", asked, Device->LargePages ? "large VRAM pages on the aligned layout" :
                 (Device->LargePageLayout ? "aligned layout, 4 KB mappings" : "off"));
    }

    // BD-122: the sub-steps of this function inside the start record's WddmStart step (guard.c StartRecord).
    GuardStartSubStep(Device, L"wddm-pool");
    // Required state must exist before the adapter starts accepting paging work.
    wddm = (BC250_WDDM*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*wddm), BC250_WDDM_TAG);
    if (wddm == NULL) { GuardLog("wddm: no pool for the adapter state"); return STATUS_INSUFFICIENT_RESOURCES; }
    startup=(BC250_START_REPORT*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*startup),BC250_WDDM_TAG);
    if (!startup) { ExFreePoolWithTag(wddm,BC250_WDDM_TAG); return STATUS_INSUFFICIENT_RESOURCES; }
    // Nonpaged and zeroed: lookups run under the spin lock at DISPATCH_LEVEL.
    buckets=(void**)ExAllocatePool2(POOL_FLAG_NON_PAGED,BC250_OBJECT_INDEX_BYTES,BC250_WDDM_TAG);
    if (!buckets) {
        GuardLog("wddm: no pool for the object index");
        ExFreePoolWithTag(startup,BC250_WDDM_TAG);
        ExFreePoolWithTag(wddm,BC250_WDDM_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Bc250ObjectIndexInit(&wddm->ObjectIndex,buckets,(unsigned long)FIELD_OFFSET(BC250_WDDM_OBJECT,HashNext));
    wddm->Device = Device; wddm->SourceCount = WddmInitialSourceCount(Device);
    wddm->OsBuildNumber = osVersion.dwBuildNumber;
    GuardLog("wddm: OS build %lu, CDD shadow backing %s", wddm->OsBuildNumber,
             wddm->OsBuildNumber >= 26100 ? "coherent aperture" : "local memory");
    wddm->NativePteCopies=(GuardReadSetting(L"EnableNativePteCopy",0)==1);
    wddm->TraceUmdProbes = (GuardReadSetting(L"TraceUmdProbes", 0) == 1);
    (void)KeQueryPerformanceCounter(&wddm->UmdProfileFrequency);
    ExInitializePushLock(&wddm->PagingBuildLock);
    KeInitializeSpinLock(&wddm->Lock);
    ExInitializeFastMutex(&wddm->Gfx.SubmitMutex);
    ExInitializeFastMutex(&wddm->Compute.SubmitMutex);
    InitializeListHead(&wddm->Objects);
    KeInitializeDpc(&wddm->ReportDpc, WddmReportDpcRoutine, Device);
    KeInitializeDpc(&wddm->VSyncDpc, WddmVSyncDpcRoutine, Device);
    wddm->HandleIdentityProbe = (GuardReadSetting(L"EnableHandleIdentityProbe", 0) == 1);
    // Start-latched: changing registry values does not enable existing unbound opens. Absent = on since
    // 0.7.181; closed for this start after an unclean boot, an invalid value or a registry failure (interop.c).
    InteropStart(Device, &wddm->GpuPresentGate, &wddm->CddDwmInterop);
    wddm->BlitGate = (GuardReadSetting(L"EnablePresentBlit", 0) == 1);   // E20: the diagnostic CPU blit (ADR 0011)
    {
        ULONGLONG seed = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart ^
                         ((ULONGLONG)(ULONG_PTR)wddm * 0x9E3779B97F4A7C15ull) ^
                         ((ULONGLONG)(ULONG_PTR)Device * 0xBF58476D1CE4E5B9ull);
        seed = (seed ^ (seed >> 30)) * 0xBF58476D1CE4E5B9ull;
        seed = (seed ^ (seed >> 27)) * 0x94D049BB133111EBull;
        seed = seed ^ (seed >> 31);
        wddm->PresentPacketCookie = seed ? seed : 0x45323650434F4F4Bull;
    }
    // M15.14, read once for this start: with the value at 0 no application surface is scanned out and the
    // driver answers SetVidPnSourceAddress as 0.7.205.1 did. Absent = on, like OfferComposedSourceModes; the
    // INF writes neither. Logged, because a lab run that sees no scan-out flip must be able to tell a closed
    // switch from a refusal.
    wddm->ScanoutAdmitGate = (GuardReadSetting(L"EnableScanoutAdmit", 1) != 0);
    GuardLog("wddm: scan-out admission %s", wddm->ScanoutAdmitGate ? "on" : "off (0.7.205.1 behaviour)");
    // HLK gap G1 (docs/design/gdi-hw-accel.md), read once for this start. The gate is the field off
    // switch and is open by default; the capability bit needs more than the gate, which is what the
    // second line decides.
    //   SupportKernelModeCommandBuffer is a promise that every operation of DXGK_RENDERKM_OPERATION
    // is performed, because DXGK_PRESENTATIONCAPS has no "cannot" bit for an individual one: once
    // the bit is set, the OS sends AlphaBlend, StretchBlt, TransparentBlt and ClearTypeBlend as well
    // as the two the DMA_DATA engine does exactly, and DxgkDdiRenderGdi cannot refuse them (its
    // return table bugchecks on any status but STATUS_SUCCESS). So the bit follows the translator,
    // not the gate: Bc250GdiKernelsPresent is the seven gfx1013 compute kernels of gdi_kernels.cl,
    // and an image without them reports the capability exactly as the release before them did.
    //   The lab flavour also reads LabGdiHwAccel (guard.c), which can only open the gate: an arm that swaps
    // the KMD image into an installed package whose catalog does not have EnableGdiHwAccel yet.
    //   BD-292: the capability also needs the GPU desktop route, the two effective switches that InteropStart
    // latched above (Bc250GdiHwAccelFeature, gdi_admission.h). On the CPU route the compositor cannot read the
    // standard GDI textures that the capability makes GDI draw into.
    //   BD-296: the router's kill switch DwmForceCpu is a third route input. The KMD reads its copy in Parameters in
    // DriverEntry (GuardReadDesktopKillSwitch); on, the compositor is the CPU UMD whatever the two switches say.
    wddm->GdiHwAccelGate = (BOOLEAN)(GuardReadSetting(L"EnableGdiHwAccel", 1) != 0 || GuardLabGdiHwAccel());
    WddmResetDesktopStart(Device);
    {
        int capability = 0;
        const int killSwitch = GuardDesktopKillSwitch();
        const int gdiKernels =
            Bc250GdiKernelsSupportedForGc(Device->Profile->GcVersion)
                ? Bc250GdiKernelsPresent()
                : 0;
        // What this start can do with GDI acceleration, for the control app (the switch shows only where it has an
        // effect): Features\GdiHwAccel, volatile, 1 on, 2 off by the switch alone, 0 not possible (no kernels, non-
        // GC-10.1.3 family, or the CPU desktop route). A failed write leaves the switch hidden; the capability does
        // not depend on it.
        ULONG feature = Bc250GdiHwAccelFeature(wddm->GdiHwAccelGate, gdiKernels,
                                               wddm->GpuPresentGate && wddm->CddDwmInterop, killSwitch, &capability);
        NTSTATUS written;

        wddm->GdiHwAccel = (BOOLEAN)(capability != 0);
        GuardLog("wddm: GDI hardware acceleration gate %u, kernels %u, GPU desktop route %u, kill switch %u, capability %u",
                 (UINT)wddm->GdiHwAccelGate, (UINT)gdiKernels,
                 (UINT)(wddm->GpuPresentGate && wddm->CddDwmInterop), (UINT)(killSwitch != 0), (UINT)wddm->GdiHwAccel);
        written = GuardVolatileStore(L"Features", L"GdiHwAccel", feature);

        if (!NT_SUCCESS(written))
            GuardLog("wddm: Features\\GdiHwAccel %lu not written (0x%08X)", feature, written);
    }
    if (wddm->GdiHwAccel)
        GuardLog("wddm: gdi code %u kernels, %u bytes, sha256 %s", Bc250GdiCodeKernelCount(),
                 Bc250GdiCodeBytes(), Bc250GdiCodeHash());
    // M15.14 increment 2, read once for this start: whether the bc250_scanout_caps trailer tells the
    // compositor's user-mode driver that a client scan-out flip will be admitted. Absent = on from
    // 0.7.213, the train rule for a finished feature; 0 is the bisect switch and gives back 0.7.208.1
    // byte for byte at every buffer size.
    //   A wrong TRUE costs a copy the operating system no longer makes, and the one process whose answer
    // changes is the compositor itself, so an open default is only safe because of what follows.
    //   The invariant this publishes is "a closed kernel path can never leave the shell agreeing to a flip
    // this driver will refuse", so every start-latched fact the flip path needs is ANDed in, not only
    // EnableScanoutAdmit. All of them are known here: MmioStart, VramStart and AcquirePostDisplayOwnership
    // all run before WddmStart (pnp.c).
    //   - VidPnFlipEnabled (EnableMmio && EnableDcnWrite && EnableVidPnFlip, mmio.c). This is the dangerous
    //     one. With it closed, SetVidPnSourceAddress skips DcnFlipSourceAddress altogether, still publishes
    //     and still returns STATUS_SUCCESS: an operator who closes the flip gate to recover a display fault
    //     and leaves this switch on would have DWM stop composing on a TRUE answer while HUBP0 keeps the
    //     last composed frame, so the screen freezes while the game runs and every counter says success.
    //   - VramEnabled and a mapped Mmio: DcnFlipSourceAddress then returns STATUS_ACCESS_DENIED or
    //     STATUS_DEVICE_NOT_READY, so the flip fails after the OS has taken the SharedPrimaryTransition it
    //     does not fall back from seamlessly (ref/ddi-display/d3dkmddi.md:12793) - a blank output.
    //   - page-aligned VRAM bases: the flip path refuses every requesting candidate with
    //     BC250_SCANOUT_ALIGNMENT on a board that breaks this, and the shell cannot see that.
    //   - a POST geometry at all: the trailer's own payload. Publishing 0x0 would be publishing nothing.
    // Logged for the same reason as the gate above, and with the reason, because a run that sees no flip
    // must be able to tell a closed switch from a refusal - and now from a closed flip gate as well.
    {
        const BOOLEAN aligned =
            ((Device->VramMcBase | (ULONGLONG)Device->VramPhysical.QuadPart) & 0xFFFull) == 0;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        const BOOLEAN mmioReady = (BOOLEAN)(Device->Mmio != NULL || PhoenixDcn314IsActive(Device));
#else
        const BOOLEAN mmioReady = (BOOLEAN)(Device->Mmio != NULL);
#endif
        const BOOLEAN pathOpen = (BOOLEAN)(wddm->ScanoutAdmitGate && Device->VidPnFlipEnabled &&
            Device->VramEnabled && mmioReady && aligned &&
            Device->Post.Width != 0 && Device->Post.Height != 0);
        const BOOLEAN asked = (BOOLEAN)(GuardReadSetting(L"EnableDirectFlipHandshake", 1) != 0);
        wddm->DirectFlipHandshake = (BOOLEAN)(asked && pathOpen);
        GuardLog("wddm: DirectFlip handshake %s", wddm->DirectFlipHandshake ? "on" : "off (no client flip offered)");
        // The inputs on their own line: one line holding all of them and the verdict text does not fit
        // BC250_LOG_TEXT, and a truncated line is how BD-070 lost the scan-out refusal counts. The POST
        // geometry itself is already logged by pnp.c before this; here it is only present or absent.
        GuardLog("wddm: DirectFlip handshake inputs: asked %u gate %u flip %u vram %u mmio %u aligned %u post %u",
                 (ULONG)(asked ? 1 : 0), (ULONG)(wddm->ScanoutAdmitGate ? 1 : 0),
                 (ULONG)(Device->VidPnFlipEnabled ? 1 : 0), (ULONG)(Device->VramEnabled ? 1 : 0),
                 (ULONG)(mmioReady ? 1 : 0), (ULONG)(aligned ? 1 : 0),
                 (ULONG)(Device->Post.Width != 0 && Device->Post.Height != 0 ? 1 : 0));
        // M15.14 (0.7.216.20): the plane's pixel format per flip. The firmware's format registers are read here,
        // before the first flip of this start, and only a plane that decodes to ARGB8888 lets a flip program
        // R8G8B8A8 or R10G10B10A2 (dcn.c DcnCaptureFirmwareFormat). EnableScanoutPlaneFormats, read once,
        // absent = on, is the bisect switch: 0 skips the read, so this start flips B8G8R8A8 surfaces only and
        // the caps trailer does not carry PLANE_FORMATS, which is 0.7.216.18 behaviour.
        if (Device->VidPnFlipEnabled) {
            const BOOLEAN formats = (BOOLEAN)(GuardReadSetting(L"EnableScanoutPlaneFormats", 1) != 0);
            if (formats) DcnCaptureFirmwareFormat(Device);
            GuardLog("wddm: plane formats %s", Device->DcnPlaneFormats ? "on" :
                     formats ? "off (firmware format not decoded)" : "off (EnableScanoutPlaneFormats 0)");
        }
        // BD-223 Part S: single-plane scaled MPO3 follows the DirectFlip handshake, the desktop compositor route
        // (Bc250DesktopMpoAdmitted: GPU desktop interop on, DwmForceCpu off, DwmUseDxvk on), the per-IP table
        // (Bc250DcnCapsScaledPlane0State), and the start's WDDM level (2.1+ for MPO3 DDIs, 2.2+ for stretch caps).
        // PROVEN enables by default in both flavours; WITNESS keeps default 0 in both flavours and admits explicit
        // LabScaledPlane opt-in in lab builds; NONE and MPO-inert desktop routes stay 0 everywhere.
        {
            const ULONG ipState = Bc250DcnCapsScaledPlane0State(Device->DcnCaps);
            const int gpuDesktop = (wddm->GpuPresentGate && wddm->CddDwmInterop) ? 1 : 0;
            const int killSwitch = GuardDesktopKillSwitch();
            const int dwmDxvk = GuardDesktopDxvk();
            const BOOLEAN desktopMpo = Bc250DesktopMpoAdmitted(gpuDesktop, killSwitch, dwmDxvk) ? TRUE : FALSE;
            ULONG raw = 0;
            BOOLEAN rawSet = FALSE;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            raw = GuardLabScaledPlane();
            rawSet = GuardLabScaledPlaneSet();
#endif
            wddm->ScaledPlane = WddmScaledPlaneStart(raw, rawSet, wddm->DirectFlipHandshake ? TRUE : FALSE,
                                                     desktopMpo, ipState, Device->WddmLevel);
            if (!desktopMpo)
                GuardLog("wddm: scaled plane MPO suppressed by desktop route (gpu %u, kill %u, dxvk %u)",
                         (ULONG)gpuDesktop, (ULONG)(killSwitch != 0), (ULONG)(dwmDxvk != 0));
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            GuardLog("wddm: scaled plane 0x%lX (LabScaledPlane 0x%lX set %u, handshake %u, ip %lu, lvl 0x%lX)",
                     wddm->ScaledPlane, raw, (ULONG)(rawSet ? 1 : 0), (ULONG)(wddm->DirectFlipHandshake ? 1 : 0),
                     ipState, Device->WddmLevel);
            if ((wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_TWO_PLANES) &&
                !(WddmMpoFlags(wddm->ScaledPlane, Device->WddmLevel) & BC250_SCANOUT_CAPS_MPO_PLANE1))
                GuardLog("wddm: scaled plane bit 2 clamped at level 0x%lX: 1 plane, the count of the caps DDI", Device->WddmLevel);
#else
            GuardLog("wddm: scaled plane 0x%lX (handshake %u, ip %lu, level 0x%lX)", wddm->ScaledPlane,
                     (ULONG)(wddm->DirectFlipHandshake ? 1 : 0), ipState, Device->WddmLevel);
#endif
        }
    }
    // C50, read once for this start: absent = ON. The DDI text asks for the pairing (d3dkmddi.md:2392) and the
    // hop it removes is pure latency, so the finished behaviour rides the release, which is the project's release
    // rule. The value 0 is 0.7.208.1 behaviour exactly, which is what makes it the bisect
    // switch of this feature: one restart with NotifyDpcInReport 0 prices the pairing against the driver that
    // does not have it, in the same session shape.
    // Memory manager stage 1c (0.7.216.8), read once for this start: absent = ON. A VRAM allocation of the UMD that
    // is not a scan-out and not DISCARDABLE gets the aperture as its second segment, so VidMm can demote it to
    // system memory under local pressure instead of evicting it (umd_blob.c UmdBlobPlacement, the amdgpu rule).
    // Under GpuMmu such an allocation is "not mapped" into the aperture; its pages are reached through
    // system-memory leaves of the GPU page tables (gpu-segments.md), the PTE shape every GTT allocation already
    // uses. 0 gives every VRAM allocation the one local segment, which is 0.7.216.1 byte for byte.
    wddm->SharedResidency = (GuardReadSetting(L"EnableSharedResidency", 1) != 0);
    GuardLog("wddm: shared residency %s", wddm->SharedResidency ?
             "on (UMD VRAM allocations may be demoted to the aperture)" : "off (0.7.216.1 placement)");
    // BD-210 G1 and BD-352: on in the release flavour; the lab flavour turns it off with LabCpuVisibleOnDemand 0
    // (guard.c). One lever for both classes of cpu_view_policy.h.
    wddm->CpuVisibleOnDemand = GuardCpuVisibleOnDemand();
    GuardLog("wddm: cpu view on demand %s", wddm->CpuVisibleOnDemand ?
             "on (umd gtt and lb7a plain: CPU view at the first Lock2)" :
             "off (cpu view at the create)");
    wddm->NotifyDpcInReport = (GuardReadSetting(L"NotifyDpcInReport", 1) != 0);
    GuardLog("wddm: completion report pairs its own notify dpc: %s",
             wddm->NotifyDpcInReport ? "yes" : "no (0.7.208.1 behaviour, one dxgkrnl DPC later)");
    // C48/C49: the ring-gap accounting, always on. One frequency read for both nodes; the counter and the
    // frequency come out of the same call, like the hold histogram's.
    {
        UINT ringNode;
        for (ringNode = 0; ringNode < BC250_WDDM_NODE_COUNT_MAX; ringNode++) Bc250RingGapReset(&wddm->RingGap[ringNode]);
        wddm->RingGapLastVsyncQpc = 0;
        wddm->RingGapVsyncStampsHw = wddm->RingGapVsyncStampsTimer = 0;
        (void)KeQueryPerformanceCounter(&wddm->RingGapFrequency);
        Bc250NotifyPairingReset(&wddm->NotifyPairing);
        wddm->NotifyDpcBusy = 0;
        for (ringNode = 0; ringNode < BC250_WDDM_NODE_COUNT_MAX; ringNode++)
        {
            wddm->CompletionRetries[ringNode] = 0;
            wddm->CompletionsDropped[ringNode] = 0;
            Bc250LogRateReset(&wddm->PreemptQueuedRate[ringNode]);
            Bc250LogRateReset(&wddm->PreemptReportRate[ringNode]);
        }
        wddm->PreemptionReportsLost = 0;
    }
    // BD-152: a start-latched diagnostic threshold, independent of OS TDR.
    // A legacy SubmitWatchdogMs value no longer authorizes gate closure.
    {
        int invalid = 0;
        ULONG requested = GuardReadSetting(L"SubmitWatchdogMs", 0);
        wddm->SubmitBudgetMs = Bc250SubmitDiagnosticMs(requested, &invalid);
        wddm->SubmitTickMs = Bc250SubmitTickMs(wddm->SubmitBudgetMs);
        Bc250SubmitWatchdogIdle(&wddm->SubmitWatchdog);
        wddm->SubmitRearms = 0;             // one statement each: the counters are volatile, and a chained
        wddm->SubmitActivityChanges = 0;
        wddm->SubmitPrimes = 0;
        wddm->SubmitGapResets = 0;
        wddm->SubmitChecks = 0;             // assignment reads each one back as the value of the next
        wddm->SubmitHeadMaxMs = 0;
        wddm->SubmitQueueMaxMs = 0;
        GuardLog("wddm: submit diagnostic v2 %lu ms (setting %lu, %s), sample every %lu ms; OS TdrDelay unavailable",
                 wddm->SubmitBudgetMs, requested,
                 invalid ? "invalid, diagnostic default" : (requested == 0 ? "default" : "configured"),
                 wddm->SubmitTickMs);
    }
    KeInitializeDpc(&wddm->Gfx.Dpc, WddmSubmitDpcRoutine, Device);
    KeInitializeTimer(&wddm->Gfx.Timer);
    KeInitializeDpc(&wddm->Compute.Dpc, WddmComputeDpcRoutine, Device);
    KeInitializeTimer(&wddm->Compute.Timer);
    // ADR 0008 stage D. Read once, like EnableGpuSubmit's own read in gfx.c: node 1's
    // existence for this whole device start is decided here. gfx.c's own gate (GfxStart) decides separately
    // whether GfxSubmitPaging itself may ever run; this one decides whether the table admits the node at all.
    if (phoenixLive) {
        wddm->NodeCount = BC250_WDDM_NODE_COMPUTE + 1u;
    } else {
        wddm->NodeCount = (GuardReadSetting(L"EnablePagingNode", 0) == 1) ? BC250_WDDM_NODE_COPY + 1u : BC250_WDDM_NODE_COUNT;
        // Node 2 (docs/design/compute-node.md): GfxStart ran before this function (pnp.c) and latched the node 2 selector
        // with every gate the compute ring rests on, the paging node among them. Node 2 is added only on top of node 1,
        // so that its ordinal is 2 whatever else changes.
        if (wddm->NodeCount == BC250_WDDM_NODE_COPY + 1u && GfxComputeNodeGate(Device))
            wddm->NodeCount = BC250_WDDM_NODE_COMPUTE + 1u;
    }
    GuardLog("wddm: %u nodes: 3D%s%s", wddm->NodeCount, wddm->NodeCount > BC250_WDDM_NODE_COPY ? ", paging" : "",
             wddm->NodeCount > BC250_WDDM_NODE_COMPUTE ? ", compute (MEC ring 1)" : "");
    // What this start can do with node 2, for the control app ("Compute queue" shows only where the switch has an
    // effect): Features\ComputeQueue, volatile, 1 open, 2 closed by EnableComputeQueue 0 alone, 0 closed by a gate
    // the person cannot open. A failed write leaves the switch hidden; the node itself does not depend on it.
    {
        ULONG feature = (wddm->NodeCount > BC250_WDDM_NODE_COMPUTE) ? 1u :
                        (wddm->NodeCount == BC250_WDDM_NODE_COPY + 1u && GfxComputeNodeOffBySetting(Device)) ? 2u : 0u;
        NTSTATUS written = GuardVolatileStore(L"Features", L"ComputeQueue", feature);

        if (!NT_SUCCESS(written))
            GuardLog("wddm: Features\\ComputeQueue %lu not written (0x%08X)", feature, written);
    }
    // M15.12: start-latched hang-recovery switch (docs/archive/design/hang-recovery.md). On by default from 0.7.216.18
    // (absent = 1, lab-proven in trial D1 of 0.7.216.17); 0 is the switch-off and leaves every TDR DDI exactly as
    // it was before 0.7.216.13. Any other value is on, as for the other finished features (EnableVmidPool).
    wddm->HangRecoveryMode = (GuardReadSetting(L"HangRecoveryMode", 1) != 0);
    wddm->HangRecoveryWaves = (GuardReadSetting(L"HangRecoveryWaves", 1) != 0);
    GuardLog("wddm: pre-kill wave capture %s", wddm->HangRecoveryWaves ? "on" : "off");
    if (wddm->HangRecoveryMode)
        GuardLog("wddm: HangRecoveryMode 1: a node-0 ResetEngine tries stage-1 soft recovery, verdicts in "
                 "Parameters\\HangRecovery");
    else
        GuardLog("wddm: HangRecoveryMode 0: ResetEngine refuses every engine reset, as before 0.7.216.13");
    // TDR recovery S1: ResetFromTimeout may return success when every engine is
    // proven idle. Start-latched. 0, or HangRecoveryMode 0, keeps the failure of every earlier version (0x116).
    wddm->AdapterRecovery = Bc250AdapterRecoveryMode(wddm->HangRecoveryMode,
                                                     GuardReadSetting(L"AdapterRecoveryMode", BC250_ADAPTER_RECOVERY_KILL));
    GuardLog("wddm: AdapterRecoveryMode %lu: ResetFromTimeout %s", wddm->AdapterRecovery,
             wddm->AdapterRecovery == BC250_ADAPTER_RECOVERY_OFF ? "fails every time, as before" :
             wddm->AdapterRecovery == BC250_ADAPTER_RECOVERY_IDLE ? "succeeds only on idle engines" :
             "kills hung waves, then succeeds only on idle engines");
    // The queue resets by IP version (queue_reset_caps.h), keyed by the PCI id that pnp.c read at this start and compared
    // with the row of the device. The SDMA firmware version is not known here, so only the measured SDMA entry of the
    // table can give that capability.
    wddm->QueueResetCaps = Bc250QueueResetCaps(BC250_PCI_VENDOR(Device->PciId), BC250_PCI_DEVICE(Device->PciId),
                                               BC250_SDMA_FW_UNKNOWN);
    GuardLog("wddm: queue resets for PCI %04lX:%04lX: caps 0x%lX (1 compute, 2 gfx, 4 SDMA)", Device->PciId & 0xFFFFu,
             Device->PciId >> 16, wddm->QueueResetCaps);
    // The per-IP capability row (gpu_capabilities.h): what this part can claim to AMD's FidelityFX upscaler DLL. The
    // same PCI id as the table above. For a part without a row the identity answer has no claim (BD-332).
    Device->GpuCapabilityValid =
        Bc250GpuCapabilityFor(BC250_PCI_VENDOR(Device->PciId), BC250_PCI_DEVICE(Device->PciId), &Device->GpuCapability)
            ? TRUE : FALSE;
    GuardLog("wddm: IP row %s %04lX:%04lX claim %lu rev 0x%02lX dots %s",
             Device->GpuCapabilityValid ? "present" : "absent", Device->PciId & 0xFFFFu, Device->PciId >> 16,
             Device->GpuCapabilityValid ? (unsigned long)Device->GpuCapability.Fsr4Claim : 0ul,
             Device->GpuCapabilityValid ? (unsigned long)Device->GpuCapability.RevisionOwn : 0ul,
             !Device->GpuCapabilityValid ? "unknown"
             : Device->GpuCapability.DotClass == BC250_DOT_SOFTWARE ? "software" : "hardware");
    {
        ULONG umaOverride = 0;
        NTSTATUS umaStatus = GuardQuerySetting(L"UmaUnifiedBudget", &umaOverride);
        wddm->ApertureNonLocalBudgetGroup = Bc250ApertureNonLocalBudgetGroup(
            Device->Profile, NT_SUCCESS(umaStatus) ? 1 : 0, umaOverride);
        GuardLog("wddm: aperture NonLocalBudgetGroup %lu (profile budget %lu, override %s)",
                 wddm->ApertureNonLocalBudgetGroup,
                 (ULONG)Device->Profile->BudgetPolicy,
                 NT_SUCCESS(umaStatus) ? "present" : "absent");
    }
    KeInitializeDpc(&wddm->PagingSubmitDpc, WddmPagingSubmitDpcRoutine, Device);
    KeInitializeTimer(&wddm->PagingSubmitTimer);
    KeInitializeDpc(&wddm->PagingDrainDpc, WddmPagingDrainDpcRoutine, Device);
    KeInitializeTimer(&wddm->PagingDrainTimer);
    KeInitializeTimerEx(&wddm->VSyncTimer, SynchronizationTimer);
    // The one target this driver has. Every VidPN target is a child's UID and Bc250QueryChildRelations reports
    // exactly one child, so this is the only id a CRTC_VSYNC report or a GetScanLine question can carry. 0.7.1
    // took Post.TargetId here, which is whatever the previous owner of the display called its target, and
    // D3DDDI_ID_UNINITIALIZED after a driver reload (E16 step 1: "target 4294967295"): every VSync report would
    // have named a target that does not exist, no flip would have retired, and the run would have measured that.
    if (Device->Post.TargetId != BC250_CHILD_UID)
        GuardLog("wddm: POST display target %u is not ours, vsync reports name child 0x%X",
                 (ULONG)Device->Post.TargetId, (ULONG)BC250_CHILD_UID);
    wddm->VSyncLast = KeQueryPerformanceCounter(&wddm->VSyncFrequency);
    // Production full WDDM requires its GPU VA/paging resources at admission.
    GuardStartSubStep(Device, L"gpu-va-layout");
    // A carve-out with no room above its first 1 GiB physical boundary gets the 2 MiB layout when
    // LargePagesSmallCarveout asks for it, else no large pages. It does not get a failed start.
    // On Phoenix live WDDM, default absent Parameters\LargePagesSmallCarveout to 1 (without
    // querying the state catalog where the key does not exist), while honoring explicit 0/1 overrides.
    WddmSettleLargePageLayout(Device,
                              phoenixLive ? GuardLargePagesSmallCarveoutForPhoenix()
                                          : GuardLargePagesSmallCarveout());
    if ((!phoenixLive && GuardReadSetting(L"EnableGpuVa",0)!=1) ||
        !WddmMemoryLayout(Device,&segmentOffset,&segmentLength,&tableOffset,&tableLength)) {
        status=STATUS_DEVICE_NOT_READY;
        goto Failed;
    }
    // Memory manager stage 1a (0.7.216.8), read once for this start: the OS aperture (segment 2) size in MiB.
    // Absent = 384; the INF writes no value, so a driver update never changes an operator's choice. 256 is the
    // bisect value: it gives the 256 MiB aperture of every driver before this one, byte for byte. A value
    // outside [256, 447] is clamped and logged. If the GART cannot hold the size asked for, the start falls back
    // to 256 MiB once, the size every earlier start had, instead of failing the adapter.
    //   What the size changes is narrow, and the log says so in the same line: under GpuMmu an aperture-segment
    // allocation without AccessedPhysically is "not mapped" into the aperture - its pages are system memory
    // reached through the GPU page tables (windows-driver-docs gpu-segments.md, "Accessing allocations by
    // physical address", table row "Aperture Segment"). Only MAP_APERTURE_SEGMENT operations use this range, and
    // no recorded session of this driver has issued one (summary "aperture map batches 0, unmap batches 0").
    // The aperture's Size and CommitLimit follow the size (WddmQuerySegment4); the shared pool does not, because
    // dxgkrnl's implicit system-memory segment already has no commit limit (calculating-graphics-memory.md).
    {
        int clamped=0;
        const ULONG asked=GuardReadSetting(L"ApertureSegmentMegabytes",
                                           (ULONG)(PAGING_APERTURE_DEFAULT_BYTES/PAGING_APERTURE_MIB));
        Device->WddmApertureRequest=PagingApertureBytesForSetting(asked,&clamped);
        GuardLog("wddm: OS aperture asked %lu MiB, using %llu MiB%s (only MAP_APERTURE_SEGMENT uses it)",asked,
                 Device->WddmApertureRequest/PAGING_APERTURE_MIB,clamped?" (clamped to 256..447)":"");
    }
    {
        // 64 KiB pages in host memory, as amdgpu maps them (16 leaf entries with fragment 4, evidence E17 k64).
        // VidMm owns the contiguity and sets Use64KBPages on each 64 KiB leaf page table update
        // (windows-driver-docs display/support-for-64kb-pages.md; WDK 10.0.26100 d3dkmddi.h DXGK_GPUMMUCAPS).
        // Latched here before VidMmStartLayout and before dxgkrnl queries GpuMmu caps, so the caps, allocation
        // sizing and page table translation agree for the whole start. Independent of LargePages.
        // Inference (PR #49 report; Use64KPages is not documented in WDK 10.0.26100 headers): dxgmms2 may also
        // require HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\MemoryManager\Use64KPages = 1 (REG_DWORD)
        // at boot to emit 64 KiB host page tables.
        // Two Parameters DWORD switches (guard.c, only value 1 enables): SystemPages64K enables the caps and
        // translation without changing allocation sizes; SystemSizes64K (honoured only when SystemPages64K == 1)
        // also sizes and aligns eligible aperture allocations to 64 KiB (WddmCreateAdmit).
        // Keep SystemPages64K off on Phoenix live WDDM because VidMmCopyTablesBytesCpu and
        // VidMmWriteTablesFromSysCpu clear Table64K bits on Segment 3 relocations and restores.
        // SystemPages64K / SystemSizes64K live under Parameters (not the state catalog).
        const ULONG pages64k = phoenixLive ? 0u : GuardSystemPages64K();
        const ULONG sizes64k = phoenixLive ? 0u : GuardSystemSizes64K();
        Device->SystemPages64K=(BOOLEAN)(pages64k!=0);
        Device->SystemSizes64K=(BOOLEAN)(pages64k!=0 && sizes64k!=0);
        if (pages64k) {
            GuardLog("wddm: SystemPages64K 1: 64 KiB host pages reported (Parameters)");
            GuardLog("wddm: SystemSizes64K %lu: %s",sizes64k,
                     sizes64k ? "aperture allocations sized and aligned to 64 KiB" :
                                "no allocation changes");
        }
    }
    GuardStartSubStep(Device, L"os-aperture");
    if (phoenixLive) {
        if (Device->WddmAperture.bytes == 0) {
            GuardLog("wddm: phoenix live WDDM missing pre-configured OS aperture");
            status = STATUS_DEVICE_NOT_READY;
            goto Failed;
        }
    } else {
        status=GartCaptureAperture(Device,&Device->WddmAperture);
        if (!NT_SUCCESS(status) && Device->WddmApertureRequest!=PAGING_APERTURE_MIN_BYTES) {
            GuardLog("wddm: GART refused a %llu MiB OS aperture (0x%08X), retrying at 256 MiB",
                     Device->WddmApertureRequest/PAGING_APERTURE_MIB,status);
            Device->WddmApertureRequest=PAGING_APERTURE_MIN_BYTES;
            status=GartCaptureAperture(Device,&Device->WddmAperture);
        }
        if (!NT_SUCCESS(status)) goto Failed;
    }
    GuardLog("wddm: OS aperture %llu MiB at gpu 0x%llX, PTE slice 0x%llX",
             Device->WddmAperture.bytes/PAGING_APERTURE_MIB,Device->WddmAperture.mc,Device->WddmAperture.table);
    vidmmPrepared=TRUE; // VidMmStartLayout initializes its lock even on failure.
    GuardStartSubStep(Device, L"vidmm-layout");
    status=VidMmStartLayout(Device,segmentOffset,segmentLength,BC250_WDDM_SEGMENT_VRAM,
                           tableOffset,tableLength,BC250_WDDM_SEGMENT_TABLES);
    if (!NT_SUCCESS(status)) goto Failed;
    if (!phoenixLive) {
        GuardStartSubStep(Device, L"gpu-startup");     // startup.c names a step of its own at each phase
        status=GpuStartupInitialize(Device,startup);
        if (!NT_SUCCESS(status)) goto Failed;
    }
    ExFreePoolWithTag(startup,BC250_WDDM_TAG);
    startup=NULL;
    // DPC readers may begin only after the complete CPU and GPU setup.
    WddmBindInitialOtg(Device, wddm);
    InterlockedExchangePointer(&Device->Wddm,wddm);
    GuardLog("wddm: GPU initialized before adapter admission");
    // dxgkrnl fills DXGKRNL_INTERFACE to the size the declared version defines, and pnp.c copies only that much,
    // so the four callbacks every report in this file depends on are only there because the full table declares
    // WDDM 2.0. Say so once at the start rather than discover it from a silent no-op in the lab.
    GuardLog("wddm: callbacks sync %u notify %u queuedpc %u notifydpc %u, interface %u of %u bytes",
             Device->Dxgk.DxgkCbSynchronizeExecution != NULL, Device->Dxgk.DxgkCbNotifyInterrupt != NULL,
             Device->Dxgk.DxgkCbQueueDpc != NULL, Device->Dxgk.DxgkCbNotifyDpc != NULL,
             Device->Dxgk.Size, (ULONG)sizeof(Device->Dxgk));
    if (wddm->HandleIdentityProbe)
        GuardLog("wddm: handle callbacks size %u get@%u=%p acquire@%u=%p release@%u=%p",
            Device->Dxgk.Size,
            (ULONG)FIELD_OFFSET(DXGKRNL_INTERFACE,DxgkCbGetHandleData),(void*)Device->Dxgk.DxgkCbGetHandleData,
            (ULONG)FIELD_OFFSET(DXGKRNL_INTERFACE,DxgkCbAcquireHandleData),(void*)Device->Dxgk.DxgkCbAcquireHandleData,
            (ULONG)FIELD_OFFSET(DXGKRNL_INTERFACE,DxgkCbReleaseHandleData),(void*)Device->Dxgk.DxgkCbReleaseHandleData);

    return STATUS_SUCCESS;
Failed:
    // No WDDM object was published and no OS work was accepted. The coordinator
    // unwinds attempted hardware phases; PnP cleanup handles prepared objects.
    if (vidmmPrepared) VidMmStop(Device);
    if (!phoenixLive) RtlZeroMemory(&Device->WddmAperture,sizeof(Device->WddmAperture));
    Device->WddmApertureRequest = 0;
    Device->SystemPages64K = FALSE;
    Device->SystemSizes64K = FALSE;
    ExFreePoolWithTag(startup,BC250_WDDM_TAG);
    ExFreePoolWithTag(wddm->ObjectIndex.Buckets,BC250_WDDM_TAG);
    ExFreePoolWithTag(wddm,BC250_WDDM_TAG);
    return status;
}

// Software half of a retained power transition. The future power coordinator
// must stop/join IH and hardware consumers separately before powering down.
// SetPowerState is Level Three: OS work is already idle. Never fake retirement
// or destroy live OS objects to make that invariant appear true.
static ULONG WddmPowerBusyLocked(const BC250_WDDM* Wddm)
{
    UINT node;
    ULONG busy=0;
    if (WddmRingPendingLocked(Wddm,BC250_WDDM_NODE_3D)) busy|=BC250_POWER_BUSY_GFX_HW;
    if (Wddm->Gfx.DeferredValid) busy|=BC250_POWER_BUSY_GFX_DEFERRED;
    if (WddmRingPendingLocked(Wddm,BC250_WDDM_NODE_COMPUTE)) busy|=BC250_POWER_BUSY_COMPUTE_HW;
    if (Wddm->Compute.DeferredValid) busy|=BC250_POWER_BUSY_COMPUTE_DEFER;
    if (Wddm->PagingHwPending) busy|=BC250_POWER_BUSY_PAGING_HW;
    if (Wddm->PagingHead || Wddm->PagingTail) busy|=BC250_POWER_BUSY_PAGING_QUEUED;
    if (Wddm->ReportActive || Wddm->ReportAgain) busy|=BC250_POWER_BUSY_REPORT;
    for (node=0;node<BC250_WDDM_NODE_COUNT_MAX;node++) {
        if (Wddm->ActiveSubmissions[node]) busy|=BC250_POWER_BUSY_SUBMISSIONS;
        if (Wddm->CompletionPending[node]) busy|=BC250_POWER_BUSY_COMPLETION;
        if (Wddm->PreemptionPending[node]) busy|=BC250_POWER_BUSY_PREEMPTION;
        if (Wddm->RefusalPending[node] || Wddm->RejectedPending[node]) busy|=BC250_POWER_BUSY_REFUSAL;
        if (Wddm->WatchdogFaulted[node]) busy|=BC250_POWER_BUSY_WATCHDOG;
    }
    return busy;
}

static BOOLEAN WddmAnyOwedFlip(_In_ const BC250_WDDM* Wddm)
{
    ULONG s, count = WddmActiveSources(Wddm);
    for (s = 0; s < count; s++)
        if (WddmHasOwedFlip(&Wddm->Source[s])) return TRUE;
    return FALSE;
}

// The second half of both pauses, with Lock held, Stopping and RetainedPowerPause set and VSyncArmed clear (the callers
// write the flags of the transition, so that it reads in one function): no timer and no DPC of this file runs after it.
// Releases Lock. Device->Wddm, Objects, aperture, capture state and all fence values stay.
static void WddmRetainedPauseTail(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* wddm, KIRQL irql)
{
    ULONG s, count = WddmActiveSources(wddm);
    for (s = 0; s < count; s++) wddm->Source[s].PrimaryNeedsRestore = TRUE;
    // M15.14: the plane's format registers may change with its address. Unknown (NONE) makes the next flip
    // write the format, whatever it is, and keeps the CPU blit off the plane until then (dcn.c).
    if (Device->DcnPlaneFormats) Device->DcnPlaneFormat=BC250_PLANE_FORMAT_NONE;
    KeCancelTimer(&wddm->VSyncTimer);
    WddmRingTimerCancelLocked(&wddm->Gfx);
    KeCancelTimer(&wddm->PagingSubmitTimer);
    KeCancelTimer(&wddm->PagingDrainTimer);  // the normal pause: no queued paging job; the forced one requeues at D0
    WddmRingTimerCancelLocked(&wddm->Compute);
    KeReleaseSpinLock(&wddm->Lock,irql);
    KeRemoveQueueDpc(&wddm->Gfx.Dpc);
    KeRemoveQueueDpc(&wddm->Compute.Dpc);
    KeRemoveQueueDpc(&wddm->PagingSubmitDpc);
    KeRemoveQueueDpc(&wddm->PagingDrainDpc);
    KeRemoveQueueDpc(&wddm->VSyncDpc);
    KeRemoveQueueDpc(&wddm->ReportDpc);
    KeFlushQueuedDpcs();
    WddmOtgInvalidateAll(Device);
}

NTSTATUS WddmSuspendRetained(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    KIRQL irql;
    NTSTATUS status=STATUS_SUCCESS;
    ULONG busy, waited=0, first=0, rounds=0;
    ULONGLONG start;
    LARGE_INTEGER step;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!wddm) return STATUS_DEVICE_NOT_READY;
    // BD-188: SetPowerState is Level Three and the OS has idled its work, but the last completions can still be on
    // their way (the interrupt, the DPC, the OS report). Wait for them on their normal path, a bounded time
    // (power_drain.h). Each round flushes the queued DPCs. Nothing here polls hardware, clears pending work or
    // makes up a completion; work that does not complete in the bound refuses the way down as before.
    step.QuadPart=-10000;                       // 1 ms, relative; the timer resolution can make a step longer
    start=KeQueryInterruptTime();               // so the bound is elapsed time, not a count of steps
    for (;;) {
        KeFlushQueuedDpcs();
        KeAcquireSpinLock(&wddm->Lock,&irql);
        if (wddm->RetainedPowerPause) {
            KeReleaseSpinLock(&wddm->Lock,irql);
            return STATUS_SUCCESS;
        }
        busy=WddmPowerBusyLocked(wddm) | (wddm->Stopping ? BC250_POWER_BUSY_STOPPING : 0u);
        if (busy==0) break;                     // keeps the lock: the pause below starts from this idle state
        KeReleaseSpinLock(&wddm->Lock,irql);
        if (rounds==0) first=busy;
        waited=(ULONG)((KeQueryInterruptTime()-start)/10000u);
        if (!Bc250PowerDrainWorthWaiting(busy) || waited>=BC250_WDDM_SUSPEND_DRAIN_MS) {
            GuardLog("wddm: retained way down refused after %lu ms, %lu rounds: busy 0x%04lX (first 0x%04lX)",
                     waited,rounds,busy,first);
            return STATUS_DEVICE_BUSY;
        }
        KeDelayExecutionThread(KernelMode,FALSE,&step);
        rounds++;
    }
    if (rounds!=0)
        GuardLog("wddm: retained way down waited %lu ms, %lu rounds, for busy 0x%04lX to complete",
                 (ULONG)((KeQueryInterruptTime()-start)/10000u),rounds,first);
    wddm->Stopping=TRUE;
    if (Device->DcnVsyncArmed) status=DcnVsyncEnable(Device,FALSE);
    if (!NT_SUCCESS(status)) {
        wddm->Stopping=FALSE;
        KeReleaseSpinLock(&wddm->Lock,irql);
        return status;
    }
    wddm->RetainedPowerPause=TRUE;
    wddm->VSyncArmed=FALSE;
    WddmRetainedPauseTail(Device,wddm,irql);
    return STATUS_SUCCESS;
}

// The forced form of the pause (bc250kmd.h). The same pause as above, from any state: the pending records stay, the
// jobs on the rings are recorded as lost (PowerLostSeq), and the busy mask is kept for WddmResumeRetained. A refused
// vsync disable is logged and does not stop the pause: the power goes all the same.
void WddmPauseForPowerLoss(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    const BC250_GFX_COMPLETION* tail;
    NTSTATUS vsync=STATUS_SUCCESS;
    KIRQL irql;
    UINT node;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !wddm) return;
    KeAcquireSpinLock(&wddm->Lock,&irql);
    if (wddm->RetainedPowerPause) {
        KeReleaseSpinLock(&wddm->Lock,irql);
        return;
    }
    wddm->PowerLostWork=WddmPowerBusyLocked(wddm);
    for (node=0;node<BC250_WDDM_NODE_COUNT_MAX;node++) {
        wddm->PowerLostSeq[node]=0;
        if (node!=BC250_WDDM_NODE_3D && node!=BC250_WDDM_NODE_COMPUTE) continue;
        tail=Bc250GfxQueueTail(WddmRingQueue(wddm,node));    // NULL on an empty queue, which is an idle ring
        if (tail!=NULL) wddm->PowerLostSeq[node]=tail->Seq;
    }
    wddm->Stopping=TRUE;
    if (Device->DcnVsyncArmed) vsync=DcnVsyncEnable(Device,FALSE);
    wddm->RetainedPowerPause=TRUE;
    wddm->VSyncArmed=FALSE;
    WddmRetainedPauseTail(Device,wddm,irql);
    GuardLog("wddm: forced pause for power loss: busy 0x%04lX, lost seq node 0 %lu, node 2 %lu, vsync off 0x%08X",
             wddm->PowerLostWork,wddm->PowerLostSeq[BC250_WDDM_NODE_3D],wddm->PowerLostSeq[BC250_WDDM_NODE_COMPUTE],
             (ULONG)vsync);
}

// Call only after the hardware coordinator restored private backing, engines,
// translation, IRQ ownership and a synchronized black display. These cached
// readiness checks supplement that contract; they do not implement GPU resume.
NTSTATUS WddmResumeRetained(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
    LARGE_INTEGER due;
    KIRQL irql;
    NTSTATUS status=STATUS_SUCCESS;
    ULONG lost;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!wddm) return STATUS_DEVICE_NOT_READY;
    // BD-188 D-2: after a forced pause the jobs that were on the rings went with the power. The rings restarted
    // empty, so those jobs keep the normal readiness answer false until the adapter reset after D0 retires them.
    // Only the restored engines are checked then.
    lost=wddm->PowerLostWork;
    if (Device->SourceVisible || !Device->DcnBlanked ||
        (lost==0 && (!GfxSubmitReady(Device) || !GfxPagingSubmitReady(Device))) ||
        (lost!=0 && !GfxSubmitRestoredWithLostWork(Device)))
        return STATUS_DEVICE_NOT_READY;
    KeAcquireSpinLock(&wddm->Lock,&irql);
    // The pending work must be the work that the forced pause recorded: nothing ran in between.
    if (!wddm->RetainedPowerPause || !wddm->Stopping || WddmPowerBusyLocked(wddm)!=lost) {
        KeReleaseSpinLock(&wddm->Lock,irql);
        return STATUS_INVALID_DEVICE_STATE;
    }
    // Notification intent survives suspend, and an owed next-VSync flip surviving a forced pause also needs
    // an armed VSync source to retire it (BD-439). Hardware blanking does not mean timing stopped; leave
    // pixels black until the OS supplies its first frame.
    {
        const BOOLEAN armVsync = (InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0) != 0) || WddmAnyOwedFlip(wddm);
        if (armVsync && Device->VidPnFlipEnabled)
            status=DcnVsyncEnable(Device,TRUE);
        else if (!WddmOtgFlushPendingInvalidations(Device))
            status=STATUS_DEVICE_NOT_READY;
        if (NT_SUCCESS(status)) {
            wddm->VSyncLast=KeQueryPerformanceCounter(&wddm->VSyncFrequency);
            wddm->RetainedPowerPause=FALSE;
            wddm->Stopping=FALSE;
            wddm->PowerLostWork=0;
            if (armVsync && !Device->VidPnFlipEnabled) {
                due.QuadPart=-((LONGLONG)BC250_WDDM_VSYNC_MS*10000);
                wddm->VSyncArmed=TRUE;
                KeSetTimerEx(&wddm->VSyncTimer,due,BC250_WDDM_VSYNC_MS,&wddm->VSyncDpc);
            }
            // The forced pause removed the DPCs that owed a report or a paging drain: they run again now.
            if (lost & (BC250_POWER_BUSY_REPORT|BC250_POWER_BUSY_COMPLETION|BC250_POWER_BUSY_PREEMPTION|
                        BC250_POWER_BUSY_REFUSAL|BC250_POWER_BUSY_GFX_DEFERRED|BC250_POWER_BUSY_COMPUTE_DEFER))
                KeInsertQueueDpc(&wddm->ReportDpc,NULL,NULL);
        }
    }
    KeReleaseSpinLock(&wddm->Lock,irql);
    if (NT_SUCCESS(status) && (lost & BC250_POWER_BUSY_PAGING_QUEUED)) WddmRequeuePagingDrain(wddm);
    if (lost!=0)
        GuardLog("wddm: resumed after power loss with busy 0x%04lX: lost seq node 0 %lu, node 2 %lu wait for the TDR",
                 lost,wddm->PowerLostSeq[BC250_WDDM_NODE_3D],wddm->PowerLostSeq[BC250_WDDM_NODE_COMPUTE]);
    return status;
}

void WddmStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    ULONG freed = 0;
    LIST_ENTRY* entry;
    KIRQL irql;

    if (wddm == NULL) return;

    // Stage C: GfxStop comes after this function (pnp.c) and the state below is about to be freed, so a packet
    // still on the ring gets a bounded moment to finish. PASSIVE_LEVEL. BC250_WDDM_STOP_DRAIN_MS ends the wait;
    // before BD-114 that bound was the watchdog's own 500 ms plus 100, and the watchdog could therefore end it
    // first. The diagnostic timer no longer closes admission; stop has its own deadline.
    {
        LARGE_INTEGER tick;
        ULONG waited;

        // Each loop reads its node's pending state without the lock, as they always have: see WddmRingPendingLocked.
        tick.QuadPart = -10000ll * 10;
        for (waited = 0; waited < BC250_WDDM_STOP_DRAIN_MS && WddmRingPendingLocked(wddm, BC250_WDDM_NODE_3D); waited += 10)
        {
            WddmGpuFence(Device);
            if (WddmRingPendingLocked(wddm, BC250_WDDM_NODE_3D)) KeDelayExecutionThread(KernelMode, FALSE, &tick);
        }
        if (waited != 0) GuardLog("wddm: stop waited %u ms for the packet in flight (%s)", waited,
                                  WddmRingPendingLocked(wddm, BC250_WDDM_NODE_3D) ? "STILL PENDING" : "done");

        // ADR 0008 stage D: node 1's own packet in flight, waited for independently - it may still be on SDMA0's
        // ring after node 0's has long finished (design note section 5).
        // Only a packet on the ring can finish here. A job that is queued but not dispatched (a faulted node, a
        // preemption in progress) stays queued for the whole stop, so the loop waits for the hardware only, and a
        // queued job is reported apart. Until 2026-11-04 the loop ran on PagingHead and slept only on
        // PagingHwPending: with a queued job it spun without a wait and then logged a wait that never happened.
        for (waited = 0; waited < BC250_WDDM_STOP_DRAIN_MS && wddm->PagingHwPending; waited += 10)
        {
            WddmGpuFencePaging(Device);
            if (wddm->PagingHwPending) KeDelayExecutionThread(KernelMode, FALSE, &tick);
        }
        if (waited != 0) GuardLog("wddm: stop waited %u ms for node 1's packet in flight (%s)", waited,
                                  wddm->PagingHwPending ? "STILL PENDING" : "done");
        if (wddm->PagingHead && !wddm->PagingHwPending)
            GuardLog("wddm: stop leaves a node 1 job queued and not dispatched");

        // Node 2's job in flight, on its own ring and its own bound.
        for (waited = 0; waited < BC250_WDDM_STOP_DRAIN_MS && WddmRingPendingLocked(wddm, BC250_WDDM_NODE_COMPUTE); waited += 10)
        {
            WddmGpuFenceCompute(Device);
            if (WddmRingPendingLocked(wddm, BC250_WDDM_NODE_COMPUTE)) KeDelayExecutionThread(KernelMode, FALSE, &tick);
        }
        if (waited != 0) GuardLog("wddm: stop waited %u ms for node 2's job in flight (%s)", waited,
                                  WddmRingPendingLocked(wddm, BC250_WDDM_NODE_COMPUTE) ? "STILL PENDING" : "done");
    }

    // Order matters, and this is the order:
    //
    //  1. Stopping under the lock. From here nothing of ours arms a timer, queues a DPC or joins the object
    //     list, so the cancel and the flush below are final rather than a race they might lose. The hardware
    //     vsync interrupt is disabled and acked here too (ADR 0011 point 3 step 3), in the same critical
    //     section as the timer's own cancel and for the same reason (WddmVSyncArm's own comment) - so that this
    //     is strictly before DcnStop's surface restore and MmioStop (pnp.c's Bc250StopDevice), not merely
    //     usually before them.
    //  2. Cancel timers and take back queued private DPCs, then atomically detach
    //     Device->Wddm BEFORE KeFlushQueuedDpcs. IH is still enabled: its DPC may
    //     arrive after the flush boundary. New DPC entries must already see NULL.
    //  3. Flush joins DPCs that captured the old pointer before detach; only then
    //     read summaries or free the object. The ISR itself never reads Wddm.
    //
    // What this does not cover: a DDI that read Device->Wddm before step 2 and then touches the
    // state after it is freed. That one rests on dxgkrnl's own guarantee that no DDI arrives during StopDevice
    // (Level Three, see WddmSummary).
    KeAcquireSpinLock(&wddm->Lock, &irql);
    wddm->Stopping = TRUE;
    if (wddm->VSyncArmed) { wddm->VSyncArmed = FALSE; KeCancelTimer(&wddm->VSyncTimer); }
    WddmRingTimerCancelLocked(&wddm->Gfx);
    WddmRingTimerCancelLocked(&wddm->Compute);
    if (Device->DcnVsyncArmed != 0) (void)DcnVsyncEnable(Device, FALSE);
    KeReleaseSpinLock(&wddm->Lock, irql);
    // KMD196: after Stopping, before anything is freed. A held submission wakes, sees Stopping and drops its own
    // deadline; WddmHoldWait reads that flag under the lock, so the order here is the order it observes. A
    // waiter that had already read Stopping as FALSE cannot sleep through this either: it finds the generation
    // moved past its snapshot and retests instead of waiting, and WddmSubmitHardware then refuses it.
    GfxRetireSignal(Device);

    KeCancelTimer(&wddm->VSyncTimer);   // again, unconditionally: cheap, and it cannot be armed any more
    KeCancelTimer(&wddm->Gfx.Timer);
    KeCancelTimer(&wddm->PagingSubmitTimer);
    KeCancelTimer(&wddm->PagingDrainTimer);
    KeCancelTimer(&wddm->Compute.Timer);
    KeRemoveQueueDpc(&wddm->Gfx.Dpc);
    KeRemoveQueueDpc(&wddm->PagingSubmitDpc);
    KeRemoveQueueDpc(&wddm->PagingDrainDpc);
    KeRemoveQueueDpc(&wddm->Compute.Dpc);
    KeRemoveQueueDpc(&wddm->VSyncDpc);
    KeRemoveQueueDpc(&wddm->ReportDpc);
    InterlockedExchangePointer(&Device->Wddm, NULL);
    KeFlushQueuedDpcs(); WddmUnbindAllOtgs(Device); // join readers admitted before detach, then unbind OTGs
    // OS level-three exclusion has stopped flip DDIs and our DPCs are joined.
    // Restore the reserved POST surface before VidMm/object release can retire
    // the buffer DCN was scanning. Keep failure distinct from StopDevice success.
    Device->PostDisplayStopStatus=DcnStop(Device);
    Device->PostDisplayStopAttempted=TRUE;
    while (wddm->PagingHead) {
        BC250_PAGING_JOB* job=wddm->PagingHead;
        wddm->PagingHead=job->Next;
        RtlZeroMemory(job,sizeof(*job));
    }
    wddm->PagingTail=NULL;
    VidMmStop(Device);
    InterlockedExchange(&Device->ApertureOffered, 0);
    // DcnStop already released the CPU scanout alias before the verified restore.

    // The counters are the point of stage A: all of them, once, at the stop. The state is ours alone now, so the
    // summary cannot race anything.
    WddmSummaryOf(wddm);

    // Whatever dxgkrnl did not destroy is ours to free: a process or a device left behind would otherwise live
    // until the next boot. No lock is needed now, nothing else can reach the list. The list is the drain's one
    // owner of every object; the index only points into it and goes as a whole, after the last object.
    while (!IsListEmpty(&wddm->Objects))
    {
        entry = RemoveHeadList(&wddm->Objects);
        WddmReleaseCaptures(CONTAINING_RECORD(entry, BC250_WDDM_OBJECT, Link));
        ExFreePoolWithTag(CONTAINING_RECORD(entry, BC250_WDDM_OBJECT, Link), BC250_WDDM_TAG);
        freed++;
    }
    GuardLog("wddm: stop, last completed fence %ld, %lu vsync ticks, %lu objects freed at the stop",
             wddm->LastCompletedFence, (ULONG)wddm->VSyncTicks, freed);
    // The GDI totals of this adapter's lifetime, because the per-call lines above cover only the
    // first calls and every overflow. Three lines and a line for each refusal class that happened:
    // the log ring's line is 160 bytes and a %lld can take 20 of them (tools\quality\guardlog_width.py).
    if (wddm->GdiRenderCalls != 0)
    {
        int klass;

        GuardLog("wddm: gdi totals calls%lld commands%lld items%lld dwords%lld",
                 wddm->GdiRenderCalls, wddm->GdiRenderCommands, wddm->GdiRenderItems,
                 wddm->GdiRenderDwords);
        // The dwords above are what the batches generated. These are the ones that left: a call
        // dropped after its stream was written counts in the first number and not in this one.
        GuardLog("wddm: gdi committed dwords%lld", wddm->GdiRenderDwordsCommitted);
        GuardLog("wddm: gdi drops call%lld malformed%lld outside%lld empty%lld",
                 wddm->GdiRenderRefusedCall, wddm->GdiRenderMalformed, wddm->GdiRenderOutside,
                 wddm->GdiRenderEmpty);
        GuardLog("wddm: gdi overflow%lld item-refused%lld red-first%lld", wddm->GdiRenderOverflow,
                 wddm->GdiRenderItemRefused, wddm->GdiRenderColorFillRedFirst);
        GuardLog("wddm: gdi same-skip%lld ordered%lld reordered%lld unordered%lld",
                 wddm->GdiRenderSameSkip, wddm->GdiRenderSameOrdered,
                 wddm->GdiRenderSameReordered, wddm->GdiRenderSameUnordered);
        GuardLog("wddm: gdi batch-refused%lld fallback%lld peak rects%lld dwords%lld",
                 wddm->GdiRenderBatchRefused, wddm->GdiRenderFallback,
                 wddm->GdiRenderPeakSubRects, wddm->GdiRenderPeakDwords);
        GuardLog("wddm: gdi capacity-short%lld peak cmdlen%lld want%ld omitted subrects%lld",
                 wddm->GdiRenderCapacityShort, wddm->GdiRenderPeakCommandLength,
                 wddm->GdiCmdBytesWanted, wddm->GdiRenderOmittedSubRects);
        // Rule 3 and the scope self-checks. ib-full is a call that found no room left in a buffer
        // earlier calls had filled, and it dropped that paint; ib-over, dma-short and dma-lost are
        // states the design says cannot happen. scope-refused counts the drops of an ordinary
        // producer's paint, whatever dropped it, and a nonzero value is a correctness result.
        GuardLog("wddm: gdi ib-full%lld ib-over%lld dma-short%lld",
                 wddm->GdiRenderIbFull, wddm->GdiRenderIbOverflow, wddm->GdiRenderDmaShort);
        GuardLog("wddm: gdi above-producer%lld scope-refused%lld",
                 wddm->GdiRenderAboveProducer, wddm->GdiRenderScopeRefused);
        // Where the calls lay in their DMA buffers (Bc250GdiDmaClaim): how many continued inside a
        // buffer, how many submissions released a buffer of this context, and how many calls were
        // dropped because their window could not be placed, because no slot was left, because the
        // window itself was too small, or because their publication was refused. The last two
        // numbers are states the design says cannot happen.
        GuardLog("wddm: gdi dma append%lld submitted%lld raced%lld",
                 wddm->GdiRenderDmaAppend, wddm->GdiRenderDmaSubmitted, wddm->GdiRenderDmaRaced);
        GuardLog("wddm: gdi dma unknown%lld full%lld small%lld lost%lld",
                 wddm->GdiRenderDmaUnknown, wddm->GdiRenderDmaFull, wddm->GdiRenderDmaSmall,
                 wddm->GdiRenderDmaLost);
        // The class numbers are bc250_gdi_refusal's own order, so a reader needs the header and
        // nothing else. A class that never happened says nothing, which keeps the stop short.
        for (klass = 0; klass < (int)Bc250GdiRefusals; klass++)
            if (wddm->GdiRenderRefused[klass] != 0)
                GuardLog("wddm: gdi refusal class %d count %lld", klass,
                         wddm->GdiRenderRefused[klass]);
    }
    // Bc250WddmRenderKm drops every call it gets, so a nonzero count is GDI drawing that was lost.
    if (wddm->GdiRenderKmCalls != 0)
        GuardLog("wddm: gdi renderkm calls%lld dropped", wddm->GdiRenderKmCalls);
    ExFreePoolWithTag(wddm->ObjectIndex.Buckets, BC250_WDDM_TAG);
    ExFreePoolWithTag(wddm, BC250_WDDM_TAG);
}

// Called from Bc250DpcRoutine after WddmReport queued it. The scheduler has to hear about the same event a second
// time at DPC level (LEARN nc-d3dkmddi-dxgkcb_notify_interrupt).
void WddmDpc(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    BOOLEAN samePass = FALSE;
    if (wddm == NULL || Device->Dxgk.DxgkCbNotifyDpc == NULL) return;
    // When NotifyDpcInReport is enabled (default), publish pending GPU fence completions recorded by
    // WddmGpuFencesFromDpc inline inside Bc250DpcRoutine, then pair completions and VSync with one DxgkCbNotifyDpc.
    if (wddm->NotifyDpcInReport)
        samePass = WddmPublishReports(Device, FALSE);
    WddmNotifyDpcNow(Device, samePass);
}

// ---- the memory segment ----------------------------------------------------------------------------------------

// The one part of VRAM stage A offers VidMm: everything between the firmware's framebuffer at the bottom and the
// reserved tail at the top (bc250kmd.h holds that table; facts M31, M33, M34). Both ends come from what vram.c
// identified at start behind EnableVram, never from a literal here, and no register is read to get them.
//
// FALSE means there is nothing to offer: with EnableVram closed the carve-out's address and size are unknown, and
// stage A then declares zero segments rather than guess. That is a measurement of its own - whether dxgkrnl will
// create an adapter with no memory segment at all - and the stage A run sheet covers both settings.
static BOOLEAN WddmMemoryLayout(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset, _Out_ ULONGLONG* Length,
                                _Out_ ULONGLONG* TableOffset, _Out_ ULONGLONG* TableLength)
{
    const ULONGLONG topReserved = Bc250ResolveVramTopReserved(Device->VramTopReserved, BC250_VRAM_TOP_RESERVED);
    ULONGLONG fbOffset,framebufferEnd=0,rawEnd,available,limit,tableBytes;
    *Offset=*Length=*TableOffset=*TableLength=0;
    if (!Device->VramEnabled || Device->VramLength<=topReserved) return FALSE;
    limit=Device->VramLength-topReserved;
    // A missing BAR0 identity is not proof that the displayed POST buffer lies
    // outside VRAM. Resolve it through either verified view before admitting VidMm.
    // BD-341: a start without a firmware display has the firmware's possible scan-out range at offset 0.
    {
        ULONGLONG bytes;
        if (!VramFramebufferExtent(Device,&fbOffset,&bytes) || fbOffset>limit || bytes>limit-fbOffset) return FALSE;
        framebufferEnd=fbOffset+bytes;
    }
    if (framebufferEnd>MAXULONGLONG-65535ull) return FALSE;
    framebufferEnd=(framebufferEnd+65535ull)&~65535ull;
    // Stage 4 handoff storage is owned from start to stop, outside all VidMm
    // allocations. Both the private caps and QUERYSEGMENT use this same layout.
    if (Device->DisplayReservationEnd>framebufferEnd)
        framebufferEnd=Device->DisplayReservationEnd;
    // The reservation must lie inside the usable VRAM before any rounding arithmetic on it: a reservation near
    // the top of the address space would otherwise underflow the overflow guard below and round to a plausible
    // layout.
    if (framebufferEnd>=limit) return FALSE;
    rawEnd=framebufferEnd;
    // With large pages the segment starts on a 1 GiB physical boundary. Without AllowNonAlignedLargePageAddress,
    // VidMm sets LargePage only on an address aligned to the leaf table coverage (DXGK_GPUMMUCAPS), and that
    // address is a segment offset. The translation needs a 2 MiB page 2 MiB aligned and a 1 GiB page 1 GiB aligned,
    // in the physical address, which is the base plus the offset. With the base on 1 GiB, an aligned offset is an
    // aligned address for both pages. The VRAM below the boundary is not offered to SegmentId=1.
    //   The HUGE layout puts the base on a 2 MiB boundary instead, for a carve-out that holds no 1 GiB boundary.
    // An aligned 2 MiB offset is then an aligned 2 MiB address, which is all a level 1 page needs, and less than
    // 2 MiB is not offered. A 1 GiB page has no such guarantee there, so vidmm.c refuses level 2 on
    // that layout. The GPU address of the segment (BaseAddress of QUERYSEGMENT, VramMcBase plus the offset) must
    // be on 2 MiB with the physical one: then "offset aligned" and "address aligned" are one statement whichever
    // of the two VidMm tests. Both bases are a register value shifted by 24 (vram.c), so this holds on hardware,
    // and a geometry where it does not gets no HUGE layout. A value that is none of the three is no layout.
    if (Device->LargePageLayout!=BC250_LARGE_PAGE_LAYOUT_NONE) {
        const ULONGLONG base=(ULONGLONG)Device->VramPhysical.QuadPart;
        ULONGLONG align=BC250_VIDMM_GIANT_PAGE_BYTES;
        if (Device->LargePageLayout==BC250_LARGE_PAGE_LAYOUT_HUGE) {
            align=BC250_VIDMM_HUGE_PAGE_BYTES;
            if (((Device->VramMcBase^base)&(align-1))!=0) return FALSE;
        } else if (Device->LargePageLayout!=BC250_LARGE_PAGE_LAYOUT_GIANT) return FALSE;
        if (base>MAXULONGLONG-framebufferEnd-(align-1)) return FALSE;
        framebufferEnd=((base+framebufferEnd+align-1)&~(align-1))-base;
    }
    if (framebufferEnd>=limit) return FALSE;
    available=(limit-framebufferEnd)&~65535ull;
    // Capacity policy: reserve 1/32 of usable VRAM, capped at 64 MiB (BD-028),
    // rounded down to 64 KiB, at least 4 MiB for the pinned 1 GiB paging
    // hierarchy plus application tables.
    tableBytes=(available/32u)&~65535ull;
    if (tableBytes>BC250_TABLE_BUDGET_CAP) tableBytes=BC250_TABLE_BUDGET_CAP;
    if (tableBytes<4ull*1024*1024) tableBytes=4ull*1024*1024;
    if (tableBytes>=available || available-tableBytes<65536ull) return FALSE;
    // The HUGE layout is for a segment below 1 GiB only. VidMm tests the alignment of the segment offset, and
    // offset 0 is a 1 GiB offset: in a segment of 1 GiB or more it could ask for a level 2 page, which vidmm.c
    // refuses on this layout, and a refused entry fails BuildPagingBuffer. Below 1 GiB no allocation can be that
    // large, so the question cannot come. WddmSettleLargePageLayout takes this layout only when the 1 GiB layout
    // does not fit, and then the segment is below 1 GiB already (vram_geometry_test.c); this line makes it a rule.
    if (Device->LargePageLayout==BC250_LARGE_PAGE_LAYOUT_HUGE && available-tableBytes>=BC250_VIDMM_GIANT_PAGE_BYTES)
        return FALSE;
    // Per-IP GIANT layout: SegmentId=3 holds only 4 KiB page tables (never LargePage). When the alignment gap between
    // the display reservation and the 1 GiB physical boundary holds the full table budget, place SegmentId=3 in that
    // gap so SegmentId=1 keeps the entire aligned region above the boundary (up to +64 MiB recovered on any GPU).
    if (Device->LargePageLayout==BC250_LARGE_PAGE_LAYOUT_GIANT && rawEnd<=MAXULONGLONG-65535ull) {
        const ULONGLONG gapStart=(rawEnd+65535ull)&~65535ull;
        if (gapStart<=framebufferEnd && framebufferEnd-gapStart>=tableBytes) {
            *Offset=framebufferEnd;*Length=available;
            *TableOffset=gapStart;*TableLength=tableBytes;
            return TRUE;
        }
    }
    *Offset=framebufferEnd;*Length=available-tableBytes;
    *TableOffset=*Offset+*Length;*TableLength=tableBytes;
    return TRUE;
}

// The layout of this start, from the request that WddmStart read (LargePages: Device->LargePageLayout GIANT or NONE,
// Device->LargePages) and LargePagesSmallCarveout (guard.c). Called once, before any DDI reads WddmMemoryLayout.
// Afterwards the two members say what the start has, and every later WddmMemoryLayout gives the same answer.
//   LargePages 0:                 the plain layout, 4 KB mappings.
//   LargePages 1 or 2:            the base on 1 GiB when the carve-out has room above a 1 GiB boundary. Else, with
//                                 LargePagesSmallCarveout 1, the base on 2 MiB. Else the plain layout, large pages off,
//                                 which is what every driver before this value did.
// The 2 MiB layout is never taken in place of a 1 GiB layout that fits, so a board with a big carve-out starts as
// before whatever the new value says. A request that no layout can serve is not a failed start: the caller's own
// WddmMemoryLayout decides that, with the plain layout.
static void WddmSettleLargePageLayout(_Inout_ BC250_DEVICE* Device, ULONG SmallCarveout)
{
    const UCHAR asked=Device->LargePageLayout;
    const ULONGLONG base=(ULONGLONG)Device->VramPhysical.QuadPart;
    ULONGLONG offset,length,tableOffset,tableLength,plainOffset=0,plainLength=0;
    BOOLEAN plain;

    Device->LargePageLayout=BC250_LARGE_PAGE_LAYOUT_NONE;
    plain=WddmMemoryLayout(Device,&plainOffset,&plainLength,&tableOffset,&tableLength);
    if (asked==BC250_LARGE_PAGE_LAYOUT_NONE) {
        Device->LargePages=FALSE;
        if (plain) GuardLog("wddm: VRAM layout plain (LargePages 0): segment 0x%llX + 0x%llX",base+plainOffset,plainLength);
        return;
    }
    // An aligned layout that fits starts at or above the plain one, so the plain one fits too, and is not smaller.
    // The two differences are for the log only, and are 0 instead of a wrapped number if that ever does not hold.
    // A caller that asked directly for HUGE (e.g. a sub-1 GiB Phoenix carve-out) skips GIANT so a 1 GiB-straddling
    // 512 MiB window can never pick GIANT and discard most of VRAM.
    if (asked==BC250_LARGE_PAGE_LAYOUT_GIANT) {
        Device->LargePageLayout=BC250_LARGE_PAGE_LAYOUT_GIANT;
        if (WddmMemoryLayout(Device,&offset,&length,&tableOffset,&tableLength)) {
            const ULONGLONG below=(plain && offset>=plainOffset) ? offset-plainOffset : 0;
            const ULONGLONG unused=(tableOffset<offset && below>=tableLength) ? below-tableLength : below;
            GuardLog("wddm: VRAM layout 1 GiB base: segment 0x%llX + 0x%llX, 0x%llX below the boundary not offered",
                     base+offset,length,unused);
            return;
        }
    }
    if (SmallCarveout==1) {
        Device->LargePageLayout=BC250_LARGE_PAGE_LAYOUT_HUGE;
        if (WddmMemoryLayout(Device,&offset,&length,&tableOffset,&tableLength)) {
            GuardLog("wddm: VRAM layout 2 MiB base (%s, LargePagesSmallCarveout 1): segment 0x%llX + 0x%llX",
                     (asked==BC250_LARGE_PAGE_LAYOUT_HUGE) ? "sub-1 GiB carve-out" : "no 1 GiB boundary",
                     base+offset,length);
            GuardLog("wddm: 2 MiB base: 0x%llX below it not offered, segment 0x%llX smaller, %s",
                     (plain && offset>=plainOffset) ? offset-plainOffset : 0,
                     (plain && plainLength>=length) ? plainLength-length : 0,
                     Device->LargePages ? "2 MiB pages at level 1, level 2 refused" : "4 KB mappings (LargePages 2)");
            return;
        }
    }
    Device->LargePageLayout=BC250_LARGE_PAGE_LAYOUT_NONE;
    Device->LargePages=FALSE;
    if (!plain) return;
    GuardLog("wddm: LargePages off: no VRAM segment above the first 1 GiB physical boundary");
    if (SmallCarveout==1)
        GuardLog("wddm: VRAM layout plain (LargePagesSmallCarveout 1, 2 MiB base does not fit): segment 0x%llX + 0x%llX",
                 base+plainOffset,plainLength);
    else
        GuardLog("wddm: VRAM layout plain (LargePagesSmallCarveout %lu, 2 MiB base not asked for): segment 0x%llX + 0x%llX",
                 SmallCarveout,base+plainOffset,plainLength);
}

// The private UMD report must exclude the same POST buffer, private tail and
// page-table storage as the application segment in QUERYSEGMENT4. Geometry is
// start-latched: this query does not access registers or change a reservation.
// Both words describe the same fully CPU-visible pool. The captured GTT word is
// not a Windows host-memory capacity: the winsys must use GETSEGMENTSIZE's
// SharedSystemMemorySize. The aperture window is not that system-memory pool
// (WDDM 2.0 GPU segments, AccessedPhysically=0).
static void VramPatchCaps(_In_ const BC250_DEVICE* Device,
                         _Inout_updates_bytes_(Bytes) PVOID Caps, ULONG Bytes)
{
    ULONGLONG offset,length,tableOffset,tableLength;
    if (Caps==NULL || Bytes<UMD_CAPS_BYTES) return;
    if (!WddmMemoryLayout(Device,&offset,&length,&tableOffset,&tableLength) ||
        !PagingApertureBytesValid(Device->WddmAperture.bytes)) length=0;
    RtlCopyMemory((PUCHAR)Caps+UMD_CAPS_VRAM_TOTAL_OFFSET,&length,sizeof(length));
    RtlCopyMemory((PUCHAR)Caps+UMD_CAPS_VISIBLE_VRAM_TOTAL_OFFSET,&length,sizeof(length));
}

// SegmentAddress already includes the advertised MC base. Offset is an
// allocation-relative byte offset (TransferOffset), never another segment base.
static BOOLEAN WddmLocalPagingEndpoint(const BC250_DEVICE* Device, UINT Segment,
    ULONGLONG SegmentAddress, ULONGLONG Offset, ULONGLONG Bytes, BC250_PAGING_ENDPOINT* Endpoint)
{
    ULONGLONG appOffset,appLength,tableOffset,tableLength,base,length,address;
    RtlZeroMemory(Endpoint,sizeof(*Endpoint));
    if (!Bytes) return FALSE;
    if (Segment==BC250_WDDM_SEGMENT_APERTURE) {
        base=Device->WddmAperture.mc;length=Device->WddmAperture.bytes;
        if (!length || SegmentAddress<base || SegmentAddress-base>=length ||
            Offset>MAXULONGLONG-SegmentAddress) return FALSE;
        address=SegmentAddress+Offset;
        if (address-base>=length || Bytes>length-(address-base)) return FALSE;
        Endpoint->Address=address;Endpoint->Length=length-(address-base);Endpoint->Aperture=TRUE;
        return TRUE;
    }
    if (!WddmMemoryLayout(Device,&appOffset,&appLength,&tableOffset,&tableLength)) return FALSE;
    if (Segment==BC250_WDDM_SEGMENT_VRAM) { base=appOffset;length=appLength; }
    else if (Segment==BC250_WDDM_SEGMENT_TABLES) { base=tableOffset;length=tableLength; }
    else return FALSE; // Unknown segment is not a local-memory endpoint.
    if (base>MAXULONGLONG-Device->VramMcBase) return FALSE;
    base+=Device->VramMcBase;
    if (SegmentAddress<base || SegmentAddress-base>=length ||
        Offset>MAXULONGLONG-SegmentAddress) return FALSE;
    address=SegmentAddress+Offset;
    if (address-base>=length || Bytes>length-(address-base) || Bytes>MAXULONGLONG-address) return FALSE;
    Endpoint->Address=address;Endpoint->Length=length-(address-base);
    return TRUE;
}

// Preparation only: no packets, mappings or ownership changes. Start/End flags
// describe OS sub-transfers; they do not reset MultipassOffset on repeated calls.
BOOLEAN WddmPreparePhysicalTransfer(const BC250_DEVICE* Device,
    const DXGKARG_BUILDPAGINGBUFFER* Build, BC250_PAGING_ENDPOINT* Source,
    BC250_PAGING_ENDPOINT* Destination, ULONGLONG* Progress)
{
    BC250_PAGING_ENDPOINT source,destination;
    ULONGLONG bytes,progress;
    if (!Source || !Destination || !Progress) return FALSE;
    RtlZeroMemory(Source,sizeof(*Source));RtlZeroMemory(Destination,sizeof(*Destination));*Progress=0;
    if (!Device || !Build || Source==Destination || !Build->Transfer.TransferSize ||
        Build->Transfer.Flags.Swizzle || Build->Transfer.Flags.Unswizzle || Build->Transfer.Flags.Reserved)
        return FALSE;
    if (!Bc250PhysicalTransferAllowed(Device->DmaRemappingActive ? 1 : 0,
                                      Build->Transfer.Source.SegmentId,
                                      Build->Transfer.Destination.SegmentId))
        return FALSE;
    bytes=Build->Transfer.TransferSize;
    RtlZeroMemory(&source,sizeof(source));RtlZeroMemory(&destination,sizeof(destination));
    if (Build->Transfer.Source.SegmentId==0) {
        source.Mdl=Build->Transfer.Source.pMdl;source.FirstPage=Build->Transfer.MdlOffset;source.Length=bytes;
        if (!source.Mdl) return FALSE;
    } else if (!WddmLocalPagingEndpoint(Device,Build->Transfer.Source.SegmentId,
        (ULONGLONG)Build->Transfer.Source.SegmentAddress.QuadPart,Build->Transfer.TransferOffset,bytes,&source))
        return FALSE;
    if (Build->Transfer.Destination.SegmentId==0) {
        destination.Mdl=Build->Transfer.Destination.pMdl;
        destination.FirstPage=Build->Transfer.MdlOffset;destination.Length=bytes;
        if (!destination.Mdl) return FALSE;
    } else if (!WddmLocalPagingEndpoint(Device,Build->Transfer.Destination.SegmentId,
        (ULONGLONG)Build->Transfer.Destination.SegmentAddress.QuadPart,Build->Transfer.TransferOffset,bytes,&destination))
        return FALSE;
    if (!GfxPagingEndpointValid(Device,&source,bytes) || !GfxPagingEndpointValid(Device,&destination,bytes) ||
        !PagingStreamTokenDecode(FALSE,source.Address,destination.Address,bytes,Build->MultipassOffset,&progress))
        return FALSE;
    // Whole-range logical preflight once per DDI, not for every copy slice.
    if ((source.Aperture && !VidMmApertureRangeValid(Device, source.Address, bytes)) ||
        (destination.Aperture && !VidMmApertureRangeValid(Device, destination.Address, bytes))) return FALSE;
    *Source=source;*Destination=destination;*Progress=progress;
    return TRUE;
}

// Two passes, as documented: the first asks only for the count and no other member may be touched; the second
// fills the array, which is iterated with the stride dxgkrnl gives and never with sizeof.
static NTSTATUS WddmQuerySegment4(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_QUERYADAPTERINFO* Query)
{
    DXGK_QUERYSEGMENTOUT4* out = (DXGK_QUERYSEGMENTOUT4*)QueryOutput(Query, sizeof(*out));
    DXGK_SEGMENTDESCRIPTOR4* descriptor;
    ULONGLONG offset, length, tableOffset, tableLength;
    UINT count;

    if (out == NULL) return STATUS_BUFFER_TOO_SMALL;
    count = WddmMemoryLayout(Device, &offset, &length, &tableOffset, &tableLength) ? 1u : 0u;

    // Geometry is captured before publishing WDDM state; queries never run setup. Since 0.7.216.8 the size is
    // whatever WddmStart's capture granted (ApertureSegmentMegabytes, 256 to 447 MiB), so the test is "a valid
    // captured aperture exists" rather than "it is 256 MiB": a start without one still offers no aperture.
    if (count != 0 && !PagingApertureBytesValid(Device->WddmAperture.bytes)) {
        InterlockedExchange(&Device->ApertureOffered, 0);
        return STATUS_DEVICE_NOT_READY;
    }
    if (count != 0) count = 3;          // application local, aperture, table local
    InterlockedExchange(&Device->ApertureOffered, (count == 3) ? 1 : 0);
    if (out->NbSegment == 0)
    {
        out->NbSegment = count;
        if (WddmAnswersLogged(Device)) GuardLog("wddm: QUERYSEGMENT4 pass 1: %u segment(s)", count);
        return STATUS_SUCCESS;
    }
    if (out->NbSegment < count || out->pSegmentDescriptor == NULL) return STATUS_INVALID_PARAMETER;
    if (count != 0)
    {
        if (out->SegmentDescriptorStride < sizeof(*descriptor)) return STATUS_INVALID_PARAMETER;
        descriptor = (DXGK_SEGMENTDESCRIPTOR4*)out->pSegmentDescriptor;
        RtlZeroMemory(descriptor, sizeof(*descriptor));
        descriptor->Flags.CpuVisible = 1;               // the carve-out is reachable by physical address (M31)
        descriptor->Flags.LocalBudgetGroup = 1;         // local memory, not an aperture: Aperture and Agp stay 0
        descriptor->Flags.DirectFlip = 1;               // the cap says DirectFlip; this is the segment scanned out
        // PreservedDuringStandby and PreservedDuringHibernate stay 0: whether this memory survives S3 on this
        // board is not known, and claiming it wrongly would hand back corrupt surfaces after a resume.
        descriptor->BaseAddress.QuadPart = (LONGLONG)(Device->VramMcBase + offset);
        descriptor->CpuTranslatedAddress.QuadPart = Device->VramPhysical.QuadPart + (LONGLONG)offset;
        descriptor->Size = (SIZE_T)length;
        // CommitLimit is left 0: the header says it applies to aperture segments only, and this is a memory
        // segment. Everything else in the descriptor - the VPR range, the invalid ranges - is zero for the same
        // reason: stage A has none of it.

        // The permanent OS aperture excludes private GTT and temporary paging
        // slots. CPU mapping policy is unchanged and remains an audited gap.
        descriptor = (DXGK_SEGMENTDESCRIPTOR4*)((UCHAR*)out->pSegmentDescriptor + out->SegmentDescriptorStride);
        RtlZeroMemory(descriptor, sizeof(*descriptor));
        descriptor->Flags.Aperture = 1;
        descriptor->Flags.CacheCoherent = 1;
        descriptor->Flags.CpuVisible = 1;
        // Revision 183 / Phase 2.1: aperture budget group comes from Device->Profile and optional
        // UmaUnifiedBudget setting (1 = split NonLocalBudgetGroup on BC-250/Phoenix; 0 = unified
        // LocalBudgetGroup on PS5). Never leave both budget bits zero on Segment 2 while Segment 1
        // has LocalBudgetGroup=1, or dxgmms2 VerifyBudgetGroups rejects SupportedSegmentSet=0x3.
        {
            const BC250_WDDM* wddm = (const BC250_WDDM*)Device->Wddm;
            const ULONG nonLocal =
                wddm != NULL ? wddm->ApertureNonLocalBudgetGroup
                             : Bc250ApertureNonLocalBudgetGroup(Device->Profile, 0, 0u);
            descriptor->Flags.NonLocalBudgetGroup = nonLocal ? 1u : 0u;
            descriptor->Flags.LocalBudgetGroup = nonLocal ? 0u : 1u;
        }
        descriptor->BaseAddress.QuadPart = (LONGLONG)Device->WddmAperture.mc;
        descriptor->CpuTranslatedAddress.QuadPart = (LONGLONG)0xFFFFFFFE00000000ull;
        descriptor->Size = (SIZE_T)Device->WddmAperture.bytes;
        descriptor->CommitLimit = (SIZE_T)Device->WddmAperture.bytes;

        // Table storage is excluded from every application allocation mask.
        descriptor = (DXGK_SEGMENTDESCRIPTOR4*)((UCHAR*)out->pSegmentDescriptor + 2u*out->SegmentDescriptorStride);
        RtlZeroMemory(descriptor,sizeof(*descriptor));
        descriptor->Flags.CpuVisible=1;
        descriptor->Flags.LocalBudgetGroup=1;
        descriptor->BaseAddress.QuadPart=(LONGLONG)(Device->VramMcBase+tableOffset);
        descriptor->CpuTranslatedAddress.QuadPart=Device->VramPhysical.QuadPart+(LONGLONG)tableOffset;
        descriptor->Size=(SIZE_T)tableLength;

    }
    out->NbSegment = count;
    // DXGK_QUERYSEGMENTOUT: an aperture segment or0. The former system-memory
    // choice produced VA0 paging submissions. Our aperture now has prepared GART
    // backing before OS admission; select it for OS-owned, GPU-addressable buffers.
    // M66 rejected local segment1, not the valid aperture segment2 used here.
    out->PagingBufferSegmentId = count>1 ? BC250_WDDM_SEGMENT_APERTURE : 0;
    out->PagingBufferSize = BC250_WDDM_PAGING_BUFFER_BYTES;
    out->PagingBufferPrivateDataSize = PAGING_PRIVATE_BUFFER_BYTES;
    // The segment table is the centre of two suspects of E16 run 1 and was invisible in the log.
    if (!WddmAnswersLogged(Device)) return STATUS_SUCCESS;
    GuardLog("wddm: QUERYSEGMENT4 pass 2: %u segment(s), stride %u, paging buffer segment %u, %u bytes",
             count, (ULONG)out->SegmentDescriptorStride, out->PagingBufferSegmentId, out->PagingBufferSize);
    if (count != 0)
    {
        // CpuTranslatedAddress shares a union with CpuHostAperture and is the valid arm only while
        // Flags.SupportsCpuHostAperture is 0, which it is here.
        descriptor = (DXGK_SEGMENTDESCRIPTOR4*)out->pSegmentDescriptor;
        GuardLog("wddm: segment 1 flags 0x%08X gpu 0x%llX cpu 0x%llX size 0x%llX", descriptor->Flags.Value,
                 (ULONGLONG)descriptor->BaseAddress.QuadPart, (ULONGLONG)descriptor->CpuTranslatedAddress.QuadPart,
                 (ULONGLONG)descriptor->Size);
    }
    return STATUS_SUCCESS;
}

// ---- the WDDM level of this start (ADR 0019 stage B4, BD-307) ----------------------------------------------------

// StartDevice, PASSIVE_LEVEL, after the DXGKRNL_INTERFACE copy and before dxgkrnl asks for DXGK_DRIVERCAPS. The level
// is fixed for the start: dxgkrnl reads DRIVERCAPS once per adapter start, and an answer that moved inside a start
// would disagree with what dxgkrnl decided from the first one. The setting is read as the stored override, so that
// "no stored value" (source default) and "a stored 0x2000" (source state) stay two different lines in the log.
void WddmLevelStart(_Inout_ BC250_DEVICE* Device)
{
#ifdef BC250_WDDM_LEVEL
    // A lab bisection image (/DBC250_WDDM_LEVEL): its level is the build's, and the setting is not read, so that the
    // image hash names the level that the arm measures. The log text does not name the macro: the BD-167 flavour
    // gate reads each BC250_* name in an image as a setting that it must find declared.
    Device->WddmLevel = (ULONG)BC250_WDDM_LEVEL;
    Device->WddmLevelSource = BC250_WDDM_LEVEL_FROM_DEFAULT;
    GuardLog("wddm: level 0x%lX fixed by this bisection image, %ws not read", Device->WddmLevel,
             BC250_WDDM_LEVEL_SETTING);
#else
    RTL_OSVERSIONINFOW os;
    ULONG stored = 0;
    NTSTATUS status = DriverStateNumber(L"", BC250_WDDM_LEVEL_SETTING, FALSE, &stored);
    BC250_WDDM_LEVEL_ANSWER level;

    RtlZeroMemory(&os, sizeof(os));
    os.dwOSVersionInfoSize = sizeof(os);
    if (!NT_SUCCESS(RtlGetVersion(&os))) os.dwBuildNumber = 0;     // unknown build: the OS clamp, level 2.0
    if (!NT_SUCCESS(status) && status != STATUS_OBJECT_NAME_NOT_FOUND)
        GuardLog("wddm: reading %ws failed 0x%08X, the default level is used", BC250_WDDM_LEVEL_SETTING, status);
    // Without a stored value: the catalog default (WddmVersionCap "code", or the package's "factory" value).
    level = Bc250WddmLevelResolve(NT_SUCCESS(status), stored,
                                  NT_SUCCESS(status) ? stored : GuardReadSetting(BC250_WDDM_LEVEL_SETTING, BC250_WDDM_LEVEL_DEFAULT),
                                  Device->Dxgk.Version, os.dwBuildNumber);
    // An active display backend whose IP row marks SetTimingsFromVidPn NONE caps WDDMVersion at 2.1.
    // A render-only adapter (DisplayBackend == NONE) or a backend with WITNESS/PROVEN is not capped.
    if (Bc250DisplayBackendShouldCapWddm21(Device->DisplayBackend, Device->DcnCaps))
        Bc250WddmLevelCap(&level, BC250_WDDM_LEVEL_2_1, BC250_WDDM_CLAMP_DISPLAY_IP);
    Device->WddmLevel = level.Level;
    Device->WddmLevelSource = level.Source;
    GuardLog("wddm: level 0x%lX %s req 0x%lX ceil 0x%lX clamp %s if 0x%X os %lu",
             level.Level, Bc250WddmLevelSourceName(level.Source), level.Requested, level.Ceiling,
             Bc250WddmLevelClampName(level.Clamp), Device->Dxgk.Version, os.dwBuildNumber);
#endif
}

// ---- QueryAdapterInfo ------------------------------------------------------------------------------------------

static NTSTATUS WddmDriverCaps(_In_ const BC250_DEVICE* Device, _In_ const DXGKARG_QUERYADAPTERINFO* Query)
{
    DXGK_DRIVERCAPS* caps = (DXGK_DRIVERCAPS*)QueryOutput(Query, sizeof(*caps));
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    // A query before a successful start uses the gate-closed node count.
    // Required WDDM/VidMm resource failures now fail StartDevice.
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;

    const BOOLEAN hasDisplay = Bc250DisplayBackendHasDisplay(Device->DisplayBackend) ? TRUE : FALSE;

    if (caps == NULL) return STATUS_BUFFER_TOO_SMALL;
    // The caller's buffer, not our sizeof: this driver is compiled at interface 2.9 and will run under a dxgkrnl that
    // knows a longer DXGK_DRIVERCAPS. Zeroing all of it means the members we have never heard of read as zero
    // rather than as whatever was on the stack. The same rule applies everywhere below.
    RtlZeroMemory(caps, Query->OutputDataSize);

    // ADR 0019 stage B4 (BD-307): the feature level of this start (WddmLevelStart: the WddmVersionCap setting,
    // default 2.9, at most 2.9, the level of the interface this binary is compiled at). A lab bisection image
    // (/DBC250_WDDM_LEVEL, the define above) reports its fixed level and does not read the setting. Static reading
    // of dxgkrnl 22621.6199 (the lab's 22631) and 26100.9549: both accept every level of Bc250WddmLevels, and no
    // load check keyed on 2.1-2.9 names a DDI that a full adapter must fill. The monitor arrival does: from 2.4 it
    // needs UpdateMonitorLinkInfo (Bc250UpdateMonitorLinkInfo, lab arm 1 of 352c4210). What the level changes
    // without a new DDI: from 2.2 the D3D11 runtime asks our UMD for its WDDM 2.2 table (KMT version >= 2.2,
    // BD-153) and the type 16 answer below becomes necessary. From 2.3 the display state synchronization is the
    // new one. Every optional 2.1-2.9 cap stays zero (RtlZeroMemory above).
    caps->WDDMVersion = (DXGK_WDDMVERSION)Device->WddmLevel;
    caps->HighestAcceptableAddress.QuadPart = -1;       // no addressing limit; too low a value fails the load
    caps->SupportNonVGA = TRUE;
    caps->NumberOfSwizzlingRanges = 0;                  // swizzling range support has been removed from WDDM
    // The caps Microsoft documents as mandatory for a full graphics driver that claims WDDM 1.2 or later ("WDDM 1.2
    // driver enforcement"), and which its own sample drivers all set. They are NOT what refused E16 runs 001 and
    // 002 (that was the missing UMD name, facts M64), but the lab's dxgkrnl does test DirectFlip further down
    // DXGADAPTER::Initialize when its enforcement switch is on, and an answer that differs from every known-good
    // driver in three mandatory members is a poor place to save three lines.
    //  - PerEngineTDR: the three DDIs are in the table. ResetEngine soft-recovers node 0 under HangRecoveryMode
    //    (M15.12 stage 1, M835, M836) and refuses every other case. ResetFromTimeout always fails, because the
    //    part has no proven reset (M53).
    //  - SmoothRotation: "must support updating path rotation in UpdateActiveVidPnPresentPath"; ours does, for
    //    the identity and the three rotations (BD-247, display_rotation.h). The modes differ only in orientation.
    //  - DirectFlip: held while the DirectFlip handshake is on (M15.14 increment 2, EnableDirectFlipHandshake
    //    and the scan-out gate). The compositor's user-mode driver answers CheckDirectFlipSupport from the
    //    scan-out caps trailer, and SetVidPnSourceAddress scans out a primary that Bc250ScanoutAdmit admits
    //    (M844). With the handshake off no client is offered a flip.
    caps->SupportSmoothRotation = hasDisplay;
    caps->SupportPerEngineTDR = TRUE;
    caps->SupportDirectFlip = hasDisplay;
    caps->SupportSurpriseRemoval = FALSE;
    // BD-403: from 2.4 dxgkrnl passes hContext NULL to DxgkDdiPresent for an independent-flip token, and the HLK
    // job "WDDM2.4 Mandatory Caps" requires the bit at 2.4 or later. Bc250WddmPresent answers such a call without a
    // context (present_contextless.h has the contract and its sources). Below 2.4 dxgkrnl does not read MiscCaps.
    caps->MiscCaps.SupportContextlessPresent = Bc250ContextlessPresentCap(Device->WddmLevel);
    // BD-223 Part S: MaxOverlayPlanes counts the primary, so 1 is plane 0 alone (in the lab flavour, LabScaledPlane
    // bit 2 asks 2 below level 2.2; release never sets MPO_PLANE1 and always reports 1). The count is the trailer's
    // (WddmMpoFlags), which the front reports too. SupportMultiPlaneOverlayImmediateFlip is set below after
    // FlipCaps.FlipImmediateMmIo; MaxQueuedMultiPlaneOverlayFlipVSync stays 0 (no flip overwrite).
    if (hasDisplay && Device->Wddm && (((BC250_WDDM*)Device->Wddm)->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK)) {
        caps->SupportMultiPlaneOverlay = TRUE;
        caps->MaxOverlayPlanes = bc250_scanout_mpo_planes(WddmMpoFlags(((BC250_WDDM*)Device->Wddm)->ScaledPlane,
                                                                        Device->WddmLevel));
    }
    caps->InterruptMessageNumber = 0;                   // the INF asks for one MSI message, so it is message 0 (M38)

    // Kernel-mode GDI acceleration: every one of these is a "cannot", and they have to be said out loud, because a
    // zeroed DXGK_PRESENTATIONCAPS claims the driver *can* do all of them. Present builds work only for a plain
    // Blt (no present flag but Blt): a GPU IB behind EnableGpuPresentBlit (WddmBuildGpuPresent), or the diagnostic
    // CPU blit packet behind EnablePresentBlit. With neither switch on, a Present writes no DMA and returns
    // success, so a blt dxgkrnl believed in would be silently dropped and show as corruption on screen.
    caps->PresentationCaps.NoScreenToScreenBlt = 1;
    caps->PresentationCaps.NoOverlapScreenBlt = 1;
    caps->PresentationCaps.NoSameBitmapBitBlt = 1;
    caps->PresentationCaps.NoSameBitmapOverlappedBitBlt = 1;
    caps->PresentationCaps.NoSameBitmapAlphaBlend = 1;
    caps->PresentationCaps.NoSameBitmapOverlappedAlphaBlend = 1;
    caps->PresentationCaps.NoSameBitmapStretchBlt = 1;
    caps->PresentationCaps.NoSameBitmapOverlappedStretchBlt = 1;
    caps->PresentationCaps.NoSameBitmapTransparentBlt = 1;
    // NoCacheCoherentApertureMemory stays 0 since 0.7.9: the aperture segment is declared CacheCoherent, and the cap
    // would contradict the segment it describes (coherent is also true of this SoC's unified memory).
    // Not a flag: the header says this field must be >= 2. Four-byte pitch alignment, which is what a 32 bits per
    // pixel surface needs anyway. Zero here would be out of contract, and nothing in the research says so.
    caps->PresentationCaps.AlignmentShift = 2;
    // An explicit trial setting, independent of producer selection so the
    // existing CPU diagnostic path can first identify the CDD's actual shapes.
    // Never infer this capability merely from successful GPU submissions.
    if (Device->Wddm && ((BC250_WDDM*)Device->Wddm)->CddDwmInterop) {
        caps->PresentationCaps.DriverSupportsCddDwmInterop = 1;
        // Match the hosted frontend's maximum shared texture extent (8192).
        caps->PresentationCaps.MaxTextureWidthShift = 2;
        caps->PresentationCaps.MaxTextureHeightShift = 2;
    }
    // HLK gap G1: GDI hardware acceleration, "a required feature starting with WDDM 1.1", mandatory
    // for a full graphics and for a render-only driver in the feature caps table
    // (display/wddm-driver-and-feature-caps.md:40) and tested by the HLK job "GDIHW_Functional test
    // for GDI HW ACC (v1.1)". docs/design/gdi-hw-accel.md; the translator is Bc250WddmRenderGdi.
    //   DriverSupportsCddDwmInterop: d3dkmddi.h reads that bit as "Driver does not support hardware
    // GDI acceleration, but supports Cdd-Dwm interop", and the DXGK_PRESENTATIONCAPS page says "If the
    // display miniport driver supports GDI hardware acceleration, DriverSupportsCddDwmInterop is
    // ignored. In this case the driver must support present CDD operations to DWM texture allocations
    // that are created by the user-mode driver." So acceleration keeps the interop duty: the
    // CddDwmInterop route of this adapter stays as InteropStart set it, and only the bit is cleared,
    // because it is ignored. A start without the kernels keeps today's answer (interop, no acceleration).
    //   SupportKernelModeCommandBuffer needs DxgkDdiRenderKm in the table ("Driver supports RenderKm
    // DDI"). Bc250WddmRenderKm is there for that reason; the translator is still RenderGdi.
    //   The gdi-hardware-acceleration page adds one condition of its own: "The driver should report
    // this type of support only if the cache-coherent GPU aperture segment exists and there's no
    // significant performance penalty when the CPU accesses GPU memory." The aperture segment is
    // declared CacheCoherent (which is also why NoCacheCoherentApertureMemory stays 0), and on this
    // SoC the CPU and the GPU share the same DRAM, so the second half holds by construction.
    if (wddm != NULL && wddm->GdiHwAccel) {
        caps->PresentationCaps.SupportKernelModeCommandBuffer = 1;
        caps->PresentationCaps.DriverSupportsCddDwmInterop = 0;
        // 8192 x 8192, the extent gdi_render.c admits (its GDI_MAX_EXTENT), stated here whether or
        // not the interop answer above already asked for it.
        caps->PresentationCaps.MaxTextureWidthShift = 2;
        caps->PresentationCaps.MaxTextureHeightShift = 2;
        // The ClearType blend reads the destination and writes it in one kernel, so the OS need not
        // hand us a temporary surface to read it from; TmpSurfAllocationIndex is then never read.
        caps->PresentationCaps.NoTempSurfaceForClearTypeBlend = 1;
        // Left clear on purpose, each one a "cannot" that the admission in gdi_render.c enforces:
        //  - SupportAllBltRops: no ROP3 in BitBlt or ColorFill (the 256 ternary operations need the
        //    brush the DDI does not describe here).
        //  - SupportMirrorStretchBlt, SupportMonoStretchBltModes: no mirrored stretch, and no
        //    BLACKONWHITE/WHITEONBLACK, so only COLORONCOLOR arrives.
        //  - SupportSoftwareDeviceBitmaps: type-6 CPU-visible redirection bitmaps stay refused at
        //    CreateAllocation (BD-060, WddmGdiAllocationPolicy refuses type > 4).
        //  - SupportLinearHeap, StagingRectStartPitchAligned: no linear heap out of a staging
        //    surface, and no pitch-aligned staging rectangle requirement.
        //   BD-306: same-surface BitBlt. d3dkmddi.h (WDK 10.0.26100) lines 1949-1950 read
        // NoSameBitmapBitBlt as "Driver cannot support BitBlt when source and destination allocations
        // are the same" and NoSameBitmapOverlappedBitBlt as the same for overlapping rectangles. With
        // either set, CDD (cdd.dll 26100) copies such a BitBlt through a staging video-memory surface
        // of its own: two copies and a flush for every scroll, which is what made the HLK job's
        // same-surface BitBlt look slow against a copy to a device bitmap. gdi_render.c now admits a
        // BitBlt on one surface: an identity copy changes nothing and is skipped, and overlapping
        // blocks are copied in bands that start at the edge the destination moves towards
        // (gdi_pixel.h, Bc250GdiBand*), each band closed by CP_SYNC on the engine path or by a
        // workgroup barrier in gdi_bitblt_ordered. CDD itself hands the sub-rectangles of one command
        // in the matching order (CLIPOBJ_cEnumStart with a direction). Both bits are therefore clear.
        caps->PresentationCaps.NoSameBitmapBitBlt = 0;
        caps->PresentationCaps.NoSameBitmapOverlappedBitBlt = 0;
        // The rest of the No*SameBitmap* family above stays set: AlphaBlend, StretchBlt and
        // TransparentBlt on one allocation are still refused (gdi_render.c, Bc250GdiBadSameSurface).
    }


    // "MultiEngineAware means the driver supports contexts", which a GpuMmu driver must; PreemptionAware needs it
    // set or adapter initialization is halted. VSyncPowerSaveAware (BD-439) is paired with DxgkDdiControlInterrupt2
    // so the OS can disable idle VSync notifications while keeping phase and draining owed flips. A packet scheduler
    // that owns the ring can honestly promise not to start packets it has not written yet, which is what
    // DMA_BUFFER_BOUNDARY claims, and claiming NONE invites the TDR reset loop. LowIrqlPreemptCommand because stage
    // A's PreemptCommand touches nothing.
    caps->SchedulingCaps.MultiEngineAware = 1;
    caps->SchedulingCaps.VSyncPowerSaveAware = hasDisplay ? 1 : 0;
    caps->SchedulingCaps.PreemptionAware = 1;
    caps->SchedulingCaps.LowIrqlPreemptCommand = 1;
    caps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    caps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;

    // GpuMmu, never IoMmu: the two may not be set together, and IoMmu can only address system memory while this
    // part has 8 GB of local memory to reach (facts M31). Unit A has no IOMMU either (facts M47).
    caps->MemoryManagementCaps.VirtualAddressingSupported = 1;
    caps->MemoryManagementCaps.GpuMmuSupported = 1;
    // WDDM 2.4/2.9 IOMMU DMA remapping sits beside GpuMmu (never IoMmuSupported). Gate both bits on
    // DmaRemappingCapable, the resolved WDDM level (2.4 / 2.9), and backing DDI readiness so reserved bits
    // are never set on lower WDDM versions and caps never advertise unimplemented IOMMU DDIs.
    {
        BC250_IOMMU_CAPS_POLICY iommuPolicy;
        Bc250ResolveIommuCapsPolicy(Device->DmaRemappingCapable ? 1 : 0, Device->WddmLevel,
                                    BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED, BC250_WDDM_MAP_APERTURE2_IMPLEMENTED,
                                    &iommuPolicy);
        caps->MemoryManagementCaps.IoMmuSecureModeSupported = iommuPolicy.IommuIsolationSupported;
        caps->MemoryManagementCaps.MapAperture2Supported = iommuPolicy.MapAperture2Supported;
    }
    // Tier 1 of the cross-adapter resources, copy to and from (cross_adapter.h has the contract and its sources). The
    // HLK job "WDDM2.4 Mandatory Caps" requires it from 2.4. dxgkrnl then admits D3DKMT_CREATEALLOCATION.Flags.
    // CrossAdapter and describes each such allocation (Bc250WddmDescribeAllocation). Tiers 2 and 3 (texture, scan-out)
    // stay clear: they need row-major textures and cross-adapter scan-out, which this driver does not have.
    caps->MemoryManagementCaps.CrossAdapterResource = Bc250CrossAdapterCap(Device->WddmLevel);
    // ADR 0008 stage D: with EnablePagingNode open, node 1 (SDMA0) is the
    // paging node, exactly what ADR 0013 point 2 asks for; closed, paging still rides on node 0, byte-for-byte
    // as before.
    caps->MemoryManagementCaps.PagingNode = (nodeCount > BC250_WDDM_NODE_COPY) ? BC250_WDDM_NODE_COPY : BC250_WDDM_NODE_3D;

    // nodeCount (1 with the gate closed, 2 open, 3 with node 2) replaces the old compile-time constant here; the six per-node
    // fence fields in BC250_WDDM are arrays now for exactly this reason (design note section 5).
    caps->GpuEngineTopology.NbAsymetricProcessingNodes = nodeCount;

    // Both zero means "use the entire available VA range", which is what we want while nothing reserves any of it.
    caps->InternalGpuVirtualAddressRangeStart = 0;
    caps->InternalGpuVirtualAddressRangeEnd = 0;

    // The flip model of a full miniport: DxgkDdiPresent produces no DMA and SetVidPnSourceAddress does the flip.
    // FlipIndependent: "WDDM 1.3 driver must support independent flip." is a refusal in the lab's dxgkrnl (behind
    // the same enforcement switch as DirectFlip). What it promises is that SetVidPnSourceAddress may be pointed at
    // a surface DWM did not present; ours takes whatever address it is given.
    // FlipImmediateMmIo (BD-170): "the driver must support an immediate flip and a flip interval of one"
    // (DXGK_FLIPCAPS). Without this cap an immediate flip (an exclusive-fullscreen present at SyncInterval 0) is a
    // DMA-buffer flip: dxgkrnl passes Present a DMA buffer for it, ours wrote none, and the scheduler marked the
    // device as an error (DxgKrnl VidSchMarkDeviceAsError reason 19 after its "DMABufferLength > 0" assertion), which
    // the application saw as DXGI_ERROR_DEVICE_HUNG on its first Present (a02). With it the flip comes to
    // SetVidPnSourceAddress with Flags.FlipImmediate, and the cap's promise is kept there: the flip takes effect
    // without waiting for a vsync (d3dkmddi.md:21235-21239). DcnFlipSourceAddress programs SURFACE_FLIP_TYPE 1 for
    // it, and DcnImmediateObserve (dcn.c) samples P', bounded, before the DDI returns, because dxgmms2 takes an
    // immediate flip as complete at a success return (dcn.c says where that is read). No answer is busy: the state
    // machine of docs/design/vidpn-flip.md section 7.2 answers every request (Bc250WddmSetVidPnSourceAddress). A
    // pending vsync flip to the same address is promoted, and a flip that still arrives with a DMA buffer
    // is refused (WddmPresentDmaFlip). The cap stands with the flip gate closed too (EnableVidPnFlip): then nothing
    // is programmed or observed and the DDI returns success, as for every flip. docs/design/vidpn-flip.md section 7.
    if (hasDisplay) {
        caps->FlipCaps.FlipOnVSyncMmIo = 1;
        caps->FlipCaps.FlipImmediateMmIo = BC250_WDDM_FLIP_IMMEDIATE_MMIO;
        caps->FlipCaps.FlipIndependent = 1;
        caps->MaxQueuedFlipOnVSync = 1;
        // BD-223: advertise SupportMultiPlaneOverlayImmediateFlip whenever MPO is active at WDDM 2.1+ and
        // FlipImmediateMmIo is set. Address-only immediate flips execute immediately; shape, pitch, or format
        // changes demote to next-VSync with HsyncInterruptCompletion (WddmFlipTransaction, DcnFlipSourceAddressShaped).
        caps->SupportMultiPlaneOverlayImmediateFlip =
            WddmMpoImmediateFlipSupported(caps->SupportMultiPlaneOverlay, caps->FlipCaps.FlipImmediateMmIo,
                                          Device->WddmLevel);
    }

    // The hardware pointer (dcn_cursor.c): only when this start reserved the cursor
    // surfaces and a pipe that this driver programs, with a 256-wide cursor in its plan, is on the screen. Otherwise
    // MaxPointerWidth/Height stay 0 and dxgkrnl draws the cursor into the image it presents, as in the display-only
    // build. 256 is the DCN 2.0 cursor's own limit (dcn_cursor_shape.h); all three pointer kinds are converted.
    if (hasDisplay && DcnCursorCaps((BC250_DEVICE*)Device)) {
        caps->MaxPointerWidth = BC250_CURSOR_MAX_SIZE;
        caps->MaxPointerHeight = BC250_CURSOR_MAX_SIZE;
        caps->PointerCaps.Value = BC250_POINTER_CAPS;
    }

    // Successful replies, not merely the gate latched at start. Pre-start
    // replies have no adapter-owned storage and are identified in the log.
    if (wddm) {
        UINT interop=caps->PresentationCaps.DriverSupportsCddDwmInterop ? 1 : 0;
        LONG64 now=(LONG64)KeQueryInterruptTime(),previous;
        // Keep chronological bounds even when concurrent replies publish in
        // reverse order. Each field is atomic, not a transactional snapshot.
        do {
            previous=InterlockedCompareExchange64(&wddm->DriverCapsFirstTime[interop],0,0);
            if (previous && previous<=now) break;
        } while (InterlockedCompareExchange64(&wddm->DriverCapsFirstTime[interop],now,previous)!=previous);
        do {
            previous=InterlockedCompareExchange64(&wddm->DriverCapsLastTime[interop],0,0);
            if (previous>=now) break;
        } while (InterlockedCompareExchange64(&wddm->DriverCapsLastTime[interop],now,previous)!=previous);
        InterlockedIncrement64(&wddm->DriverCapsInteropReturned[interop]);
    }
    GuardLog("wddm: DRIVERCAPS reply started%u interop%u extent-shifts%u/%u",
        wddm!=NULL,caps->PresentationCaps.DriverSupportsCddDwmInterop,
        caps->PresentationCaps.MaxTextureWidthShift,caps->PresentationCaps.MaxTextureHeightShift);

    // What was promised, and into how large a structure: the size says which DXGK_DRIVERCAPS this dxgkrnl thinks
    // it is talking to. A cap that is wrong but accepted leaves no other trace (E16 run 1). Worst case 139 of
    // the 160 bytes of a log line: count before adding a field. Our own sizeof and the paging node are not in
    // it: both are constants of the build (592 = 0x250 at interface 0xE003, which is what the lab's dxgkrnl offers
    // to a table declaring >= 0xE003; it was 576 at 0x5023; node 0). BD-223: the multiplane-overlay caps go on a
    // line of their own (the line above has no room), the witness of the lab arms of LabScaledPlane.
    // BD-324: the first reply of the start is also kept for the summary, whatever the log budget says.
    if (wddm && InterlockedCompareExchange(&wddm->DriverCapsKept, 1, 0) == 0) {
        wddm->DriverCapsKeptSize = Query->OutputDataSize;
        wddm->DriverCapsKeptVersion = (ULONG)caps->WDDMVersion;
        wddm->DriverCapsKeptSource = Bc250WddmLevelSourceName(Device->WddmLevelSource)[0];
        wddm->DriverCapsKeptSched = caps->SchedulingCaps.Value;
        wddm->DriverCapsKeptMm = caps->MemoryManagementCaps.Value;
        wddm->DriverCapsKeptFlip = caps->FlipCaps.Value;
        wddm->DriverCapsKeptSlots = caps->MaxAllocationListSlotId;
        wddm->DriverCapsKeptPlanes = (ULONG)caps->MaxOverlayPlanes;
        wddm->DriverCapsKeptFlags = (UCHAR)((caps->SupportPerEngineTDR ? 1u : 0u) | (caps->SupportDirectFlip ? 2u : 0u) |
                                            (caps->SupportSmoothRotation ? 4u : 0u) |
                                            (caps->SupportMultiPlaneOverlay ? 8u : 0u));
        InterlockedExchange(&wddm->DriverCapsKept, 2);  // a full barrier: the fields above are visible before the 2
    }
    if (WddmAnswersLogged(Device)) {
        // "wddm 10496/s": the level and the first letter of its source (d default, s state, c clamp; the line
        // "wddm: level" of the start has the whole story). The three flags print as one character each, which
        // keeps the worst case of the line under the 159 characters of the log ring (guardlog_width.py).
        GuardLog("wddm: DRIVERCAPS into %u bytes: wddm %u/%c sched 0x%X mm 0x%X flip 0x%X slots %u "
                 "tdr %c dflip %c rot %c",
             Query->OutputDataSize, (ULONG)caps->WDDMVersion, Bc250WddmLevelSourceName(Device->WddmLevelSource)[0],
             caps->SchedulingCaps.Value,
             caps->MemoryManagementCaps.Value, caps->FlipCaps.Value,
             caps->MaxAllocationListSlotId, caps->SupportPerEngineTDR ? '1' : '0', caps->SupportDirectFlip ? '1' : '0',
             caps->SupportSmoothRotation ? '1' : '0');
        GuardLog("wddm: DRIVERCAPS mpo %u planes %lu misc 0x%X", caps->SupportMultiPlaneOverlay ? 1u : 0u,
                 (ULONG)caps->MaxOverlayPlanes, caps->MiscCaps.Value);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS WddmGpuMmuCaps(_In_ const BC250_DEVICE* Device, _In_ const DXGKARG_QUERYADAPTERINFO* Query)
{
    DXGK_GPUMMUCAPS* caps = (DXGK_GPUMMUCAPS*)QueryOutput(Query, sizeof(*caps));

    if (caps == NULL) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(caps, Query->OutputDataSize);
    // Page directories live in a local memory segment, where CPU_VIRTUAL is documented as not allowed.
    // bc250_pte_from_dxgk_level preserves CacheCoherent as AMDGPU_PTE_SNOOPED for
    // system pages. Advertise this when requesting cached GTT backing store.
    caps->CacheCoherentMemorySupported = 1;
    // Native GFX10 PRT terminal encoding exists at all four levels.
    caps->ZeroInPteSupported = 1;
    caps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    caps->VirtualAddressBitCount = BC250_WDDM_VA_BITS;
    caps->PageTableLevelCount = BC250_WDDM_LEVEL_COUNT;
    caps->LeafPageTableSizeFor64KPagesInBytes = 0;      // stage A declares no 64 KB pages on the segment
    // "All levels of page tables, except the leaf one, support large pages": vidmm.c maps level 1 (2 MiB) and
    // level 2 (1 GiB). Level 3 would need a 512 GiB allocation, which no segment here can hold. Large pages in
    // host memory (SysMemLargePageSupported) and on unaligned addresses (AllowNonAlignedLargePageAddress) stay off.
    // On the 2 MiB layout (BC250_LARGE_PAGE_LAYOUT_HUGE) the cap is the same bit, because the DDI has no bit for
    // one level. vidmm.c maps level 1 there and refuses level 2. A level 2 page needs an allocation of 1 GiB at a
    // 1 GiB offset, and WddmMemoryLayout gives that layout only to a segment below 1 GiB.
    caps->LargePageSupported = Device->LargePages ? 1 : 0;
    // 64 KiB pages in host memory (SystemPages64K under Parameters, guard.c). Single PTE mode: DualPteSupported
    // stays 0, so a level 1 entry points at one leaf table whose type is its PageTablePageSize, and an update of a
    // 64 KiB table has Use64KBPages and counts its 32 entries (vidmm.c; windows-driver-docs
    // display/support-for-64kb-pages.md). WDK 10.0.26100 d3dkmddi.h (ns-d3dkmddi-_dxgk_gpummucaps.md):
    // LeafPageTableSizeFor64KPagesInBytes defines the 64 KB leaf table size as a multiple of 4096 bytes. On GFX10
    // both 4 KB and 64 KB leaf tables occupy one 4096-byte page, and VidMm converts 64 KB tables to 4 KB in place
    // (support-for-64kb-pages.md). No VRAM segment reports Use64KBPages.
    if (Device->SystemPages64K) {
        caps->SysMem64KBPageSupported = 1;
        caps->LeafPageTableSizeFor64KPagesInBytes = BC250_WDDM_PAGE_TABLE_BYTES;
    }
    return STATUS_SUCCESS;
}

// DXGKQAITYPE_PHYSICALADAPTERCAPS. dxgkrnl tolerates a refusal, but then builds the physical-adapter caps itself
// from DRIVERCAPS members this driver leaves zero, and takes the FDO instead of our handle (static reading of
// 26100.9549, BD-134). The answer repeats DRIVERCAPS: the same node count and paging node, GpuMmu, and the handle
// dxgkrnl gave StartDevice. One physical adapter, no LDA.
static NTSTATUS WddmPhysicalAdapterCaps(_In_ const BC250_DEVICE* Device, _In_ const DXGKARG_QUERYADAPTERINFO* Query)
{
    const DXGK_QUERYPHYSICALADAPTERCAPSIN* in = (const DXGK_QUERYPHYSICALADAPTERCAPSIN*)Query->pInputData;
    DXGK_PHYSICALADAPTERCAPS* caps = (DXGK_PHYSICALADAPTERCAPS*)QueryOutput(Query, sizeof(*caps));
    const BC250_WDDM* wddm = (const BC250_WDDM*)Device->Wddm;
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;

    if (Query->InputDataSize < sizeof(*in) || in == NULL) return STATUS_INVALID_PARAMETER;
    if (caps == NULL) return STATUS_BUFFER_TOO_SMALL;
    if (in->PhysicalAdapterIndex != 0) return STATUS_INVALID_PARAMETER;
    // The handle exists only after StartDevice; a zero handle would be a wrong answer, not a cautious one.
    if (Device->Dxgk.DeviceHandle == NULL) return STATUS_DEVICE_NOT_READY;
    // The caller's buffer, not our sizeof: the WDDM 2.7 VirtualCopyNodeIndex tail stays zero, no virtual copy node.
    RtlZeroMemory(caps, Query->OutputDataSize);
    caps->NumExecutionNodes = (WORD)nodeCount;
    caps->PagingNodeIndex = (WORD)((nodeCount > BC250_WDDM_NODE_COPY) ? BC250_WDDM_NODE_COPY : BC250_WDDM_NODE_3D);
    caps->DxgkPhysicalAdapterHandle = Device->Dxgk.DeviceHandle;
    caps->Flags.GpuMmuSupported = 1;
    return STATUS_SUCCESS;
}

// Every level of the page table has the same shape here, so the answer does not depend on which end LevelIndex
// counts from - a point the documentation leaves open and stage B has to settle before the shape can differ.
static NTSTATUS WddmPageTableLevelDesc(_In_ const BC250_DEVICE* Device, _In_ const DXGKARG_QUERYADAPTERINFO* Query)
{
    const DXGK_QUERYPAGETABLELEVELDESCIN* in = (const DXGK_QUERYPAGETABLELEVELDESCIN*)Query->pInputData;
    DXGK_PAGE_TABLE_LEVEL_DESC* desc = (DXGK_PAGE_TABLE_LEVEL_DESC*)QueryOutput(Query, sizeof(*desc));
    ULONGLONG offset, length, tableOffset, tableLength;

    if (Query->InputDataSize < sizeof(*in) || in == NULL) return STATUS_INVALID_PARAMETER;
    if (desc == NULL) return STATUS_BUFFER_TOO_SMALL;
    if (in->LevelIndex >= BC250_WDDM_LEVEL_COUNT) return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(desc, Query->OutputDataSize);
    desc->PageTableIndexBitCount = BC250_WDDM_LEVEL_BITS;
    desc->PageTableSizeInBytes = BC250_WDDM_PAGE_TABLE_BYTES;
    desc->PageTableAlignmentInBytes = 0;                // 0 means the page size of the memory segment
    if (WddmMemoryLayout(Device, &offset, &length, &tableOffset, &tableLength))
    {
        desc->PageTableSegmentId = BC250_WDDM_SEGMENT_TABLES;
        desc->PagingProcessPageTableSegmentId = BC250_WDDM_SEGMENT_TABLES;
    }
    return STATUS_SUCCESS;
}

static void WddmResolvePreStartIommuPolicy(int DmaRemappingCapable, ULONG DeviceWddmLevel,
                                           int ExclusiveAccessImpl, int MapAperture2Impl,
                                           BC250_IOMMU_CAPS_POLICY* OutPolicy)
{
#ifdef BC250_WDDM_LEVEL
    const ULONG iommuLevel = (DeviceWddmLevel != 0u) ? DeviceWddmLevel : (ULONG)BC250_WDDM_LEVEL;
#else
    const ULONG iommuLevel = (DeviceWddmLevel != 0u) ? DeviceWddmLevel : BC250_WDDM_LEVEL_DEFAULT;
#endif
    Bc250ResolveIommuCapsPolicy(DmaRemappingCapable ? 1 : 0, iommuLevel,
                                ExclusiveAccessImpl, MapAperture2Impl, OutPolicy);
}

// M15.14 increment 2: the second optional trailer of the UMDRIVERPRIVATE answer, by the rule of the first one.
// Two start-latched facts the compositor's user-mode driver must have before it may answer
// CheckDirectFlipSupport TRUE: the operator's switch (ANDed at WddmStart with the kernel gate and with every
// start-latched fact the flip path needs) and the source geometry Bc250ScanoutAdmit admits now. That is the
// committed source mode (display modes, modeset.c), or the POST geometry when none is committed; the field
// names keep "post" for the ABI. Both are read at each query, so the trailer and the admission change together
// when a mode is committed. A reader that queried the shorter buffer gets exactly what it got before, and a
// shell against a driver without this trailer reads zeros and refuses.
//   Nothing is written at all while the handshake is off, not even a header with flags 0: a start with the
// switch closed is then byte for byte 0.7.207.1 for every buffer size, and a reader that keys on the magic and
// forgets the flag cannot act on a closed switch or read a live geometry out of a start that offers no flip.
static void WddmWriteScanoutCapsTrailer(_Inout_ BC250_DEVICE* Device, BC250_WDDM* Wddm,
                                        _In_ const DXGKARG_QUERYADAPTERINFO* QueryAdapterInfo)
{
    PUCHAR trailer = (PUCHAR)QueryOutput(QueryAdapterInfo, BC250_SCANOUT_CAPS_TOTAL);
    struct bc250_scanout_caps scanout = {0};
    if (Wddm == NULL || !Wddm->DirectFlipHandshake || trailer == NULL) return;
    scanout.magic = BC250_SCANOUT_CAPS_MAGIC;
    scanout.version = BC250_SCANOUT_CAPS_VERSION;
    scanout.size = sizeof(scanout);
    // BD-247: no DirectFlip while the path is rotated. The plane does not rotate, so only a chain that its
    // application drew already rotated could be scanned out, and the shells cannot tell one from another;
    // with the flag clear they compose (rule "gated"), and the compositor rotates the chain with the
    // desktop. The scan-out primaries of the shells follow the same flag.
    scanout.flags = (Wddm->SourceCount > 0u && Bc250RotationAngle((ULONG)Device->Rotation, TRUE) == 0)
        ? BC250_SCANOUT_CAPS_DIRECT_FLIP : 0u;
    // M15.14 (0.7.216.20): the plane takes the table's non-firmware SCANOUT_PRIMARY rows (R8G8B8A8,
    // R10G10B10A2) only after the firmware's format was captured at WddmStart, which ran before this.
    // BD-197: and only while the flip path programs them, which is the rule of DcnPlaneFormatsOpen.
    if (DcnPlaneFormatsOpen(Device)) scanout.flags |= BC250_SCANOUT_CAPS_PLANE_FORMATS;
    if (Bc250DcnCapsHdr10(Device->DcnCaps) &&
        (scanout.flags & BC250_SCANOUT_CAPS_PLANE_FORMATS) &&
        InterlockedCompareExchange(&Device->CommittedWireBpc, 0, 0) == 10 &&
        ReadULongNoFence(&Device->CommittedSourceFormat) == (ULONG)D3DDDIFMT_A2B10G10R10)
        scanout.flags |= BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
    // BD-223 step R3: this parser admits the scan-out record of a displayable surface
    // (surface_resource_private.h). A version answer, so both flavours say it, and only with DIRECT_FLIP.
    if (scanout.flags & BC250_SCANOUT_CAPS_DIRECT_FLIP) scanout.flags |= BC250_SCANOUT_CAPS_DISPLAYABLE;
    // BD-223 Part S (docs/design/mpo.md): the user-mode half of the MPO contract follows DRIVERCAPS
    // SupportMultiPlaneOverlay (WddmDriverCaps), with the same plane count, and rides only with DIRECT_FLIP
    // so BD-247 rotation closes both together. Release never emits MPO_PLANE1.
    if (scanout.flags & BC250_SCANOUT_CAPS_DIRECT_FLIP)
        scanout.flags |= WddmMpoFlags(Wddm->ScaledPlane, Device->WddmLevel);
    if (WddmDesktopOnGpu(Device))
        scanout.flags |= BC250_SCANOUT_CAPS_DESKTOP_GPU;
    if (Wddm->SourceCount > 1u)
        scanout.flags |= BC250_SCANOUT_CAPS_MULTI_SOURCE;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    scanout.flags = bc250_scanout_window_flags(scanout.flags, GuardLabComposeWindows(), Wddm->ScaledPlane);
#endif
    scanout.post_width = (unsigned int)DisplaySourceWidth(Device);
    scanout.post_height = (unsigned int)DisplaySourceHeight(Device);
    RtlCopyMemory(trailer+BC250_SCANOUT_CAPS_OFFSET,
                  &scanout,sizeof(scanout));
    // BD-247: one line each time the answer changes (a rotation opens or closes DirectFlip), not one per query.
    if (InterlockedExchange(&Wddm->ScanoutCapsLogged, (LONG)scanout.flags + 1) != (LONG)scanout.flags + 1)
        GuardLog("wddm: scan-out caps trailer flags 0x%X direct-flip %u rotation %u source %ux%u", scanout.flags,
                 (scanout.flags & BC250_SCANOUT_CAPS_DIRECT_FLIP) ? 1u : 0u,
                 Bc250RotationAngle((ULONG)Device->Rotation, TRUE), scanout.post_width, scanout.post_height);
}

static DXGKDDI_QUERYADAPTERINFO Bc250WddmQueryAdapterInfo;
static NTSTATUS Bc250WddmQueryAdapterInfo(_In_ const HANDLE hAdapter, _In_ const DXGKARG_QUERYADAPTERINFO* QueryAdapterInfo)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    NTSTATUS status;

    if (device == NULL || QueryAdapterInfo == NULL) return STATUS_INVALID_PARAMETER;

    switch ((ULONG)QueryAdapterInfo->Type)
    {
    case DXGKQAITYPE_DRIVERCAPS:
        status = WddmDriverCaps(device, QueryAdapterInfo);
        break;
    case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:
        // Pre-StartDevice safe (device->Wddm may be NULL): latched from Device->Profile in Bc250AddDevice.
        if (!device->DmaRemappingCapable) { status = STATUS_NOT_SUPPORTED; break; }
        {
            DXGK_PHYSICAL_MEMORY_CAPS* memory = (DXGK_PHYSICAL_MEMORY_CAPS*)QueryOutput(QueryAdapterInfo, sizeof(*memory));
            if (memory == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
            RtlZeroMemory(memory, QueryAdapterInfo->OutputDataSize);
            memory->HighestVisibleAddress.QuadPart =
                (LONGLONG)Bc250DmaAddressMask(Bc250DeviceProfileDmaAddressBits(device->Profile));
        }
        status = STATUS_SUCCESS;
        break;
    case DXGKQAITYPE_IOMMU_CAPS:
        // Pre-StartDevice safe (device->Wddm may be NULL): uses the exact same policy as WddmDriverCaps
        // so IommuIsolationSupported always matches IoMmuSecureModeSupported and stays refused until
        // DxgkDdiBegin/EndExclusiveAccess is implemented.
        {
            BC250_IOMMU_CAPS_POLICY iommuPolicy;
            WddmResolvePreStartIommuPolicy(device->DmaRemappingCapable, device->WddmLevel,
                                           BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED, BC250_WDDM_MAP_APERTURE2_IMPLEMENTED,
                                           &iommuPolicy);
            if (!iommuPolicy.IommuIsolationSupported) { status = STATUS_NOT_SUPPORTED; break; }
            {
                DXGK_IOMMU_CAPS* iommu = (DXGK_IOMMU_CAPS*)QueryOutput(QueryAdapterInfo, sizeof(*iommu));
                if (iommu == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
                RtlZeroMemory(iommu, QueryAdapterInfo->OutputDataSize);
                iommu->IommuIsolationSupported = iommuPolicy.IommuIsolationSupported;
                iommu->DmaRemappingSupported = iommuPolicy.DmaRemappingSupported;
                iommu->IommuIsolationRequired = 0;
            }
            status = STATUS_SUCCESS;
        }
        break;
    case DXGKQAITYPE_FRAMEBUFFERSAVESIZE:
        {
            BC250_IOMMU_CAPS_POLICY iommuPolicy;
            WddmResolvePreStartIommuPolicy(device->DmaRemappingCapable, device->WddmLevel,
                                           BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED, BC250_WDDM_MAP_APERTURE2_IMPLEMENTED,
                                           &iommuPolicy);
            if (!iommuPolicy.IommuIsolationSupported) { status = STATUS_NOT_SUPPORTED; break; }
            if (!Bc250AdapterIndexInputValid(QueryAdapterInfo->pInputData, QueryAdapterInfo->InputDataSize)) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            {
                DXGK_FRAMEBUFFERSAVEAREA* area = (DXGK_FRAMEBUFFERSAVEAREA*)QueryOutput(QueryAdapterInfo, sizeof(*area));
                if (area == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
                RtlZeroMemory(area, QueryAdapterInfo->OutputDataSize);
                area->MaximumSize = 0;
            }
            status = STATUS_SUCCESS;
        }
        break;
    case DXGKQAITYPE_HARDWARERESERVEDRANGES:
        {
            BC250_IOMMU_CAPS_POLICY iommuPolicy;
            WddmResolvePreStartIommuPolicy(device->DmaRemappingCapable, device->WddmLevel,
                                           BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED, BC250_WDDM_MAP_APERTURE2_IMPLEMENTED,
                                           &iommuPolicy);
            if (!iommuPolicy.IommuIsolationSupported) { status = STATUS_NOT_SUPPORTED; break; }
            if (!Bc250AdapterIndexInputValid(QueryAdapterInfo->pInputData, QueryAdapterInfo->InputDataSize)) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            {
                DXGK_HARDWARERESERVEDRANGES* reserved =
                    (DXGK_HARDWARERESERVEDRANGES*)QueryOutput(QueryAdapterInfo, sizeof(*reserved));
                if (reserved == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
                reserved->NumRanges = 0;
            }
            status = STATUS_SUCCESS;
        }
        break;
    case DXGKQAITYPE_QUERYSEGMENT4:
        status = WddmQuerySegment4(device, QueryAdapterInfo);
        break;
    case DXGKQAITYPE_GPUMMUCAPS:
        status = WddmGpuMmuCaps(device, QueryAdapterInfo);
        break;
    case DXGKQAITYPE_PAGETABLELEVELDESC:
        status = WddmPageTableLevelDesc(device, QueryAdapterInfo);
        break;
    case DXGKQAITYPE_PHYSICALADAPTERCAPS:
        status = WddmPhysicalAdapterCaps(device, QueryAdapterInfo);
        break;
    case DXGKQAITYPE_64BITONLYCAPS:
        // Four bytes and no WDK structure. dxgkrnl ignores a refusal; the answer sets only SupportsOnly64Bit (static
        // reading of 26100.9549, BD-134). Zero: this driver has 32-bit user-mode drivers too. VirtualBox's WDDM
        // miniport also answers this type with a zeroed buffer.
        {
            PVOID answer = QueryOutput(QueryAdapterInfo, sizeof(UINT));
            if (answer == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
            RtlZeroMemory(answer, QueryAdapterInfo->OutputDataSize);
        }
        status = STATUS_SUCCESS;
        break;
    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        // Zero by default (no secure display, no virtual modes, no FP16 HDR, no virtual refresh rate). The virtual
        // refresh rate needs virtual modes: dxgkrnl clears its bit for an adapter without them. The variable refresh
        // of a full-screen program is another capability (Bc250UpdateMonitorLinkInfo).
        // When the display IP Hdr10 gate is open (WITNESS in lab, PROVEN in release),
        // advertise 10-bit ARGB10 HDR scan-out (WDDM 2.5+) and HDR10 metadata (WDDM 2.7+).
        {
            DXGK_DISPLAY_DRIVERCAPS_EXTENSION* ext =
                (DXGK_DISPLAY_DRIVERCAPS_EXTENSION*)QueryOutput(QueryAdapterInfo, sizeof(*ext));
            if (ext == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
            RtlZeroMemory(ext, QueryAdapterInfo->OutputDataSize);
            if (Bc250DisplayBackendHasDisplay(device->DisplayBackend)) {
                if (Bc250DcnCapsHdr10(device->DcnCaps)) {
                    if (device->WddmLevel >= BC250_WDDM_LEVEL_2_5) ext->HdrARGB10ScanoutSupport = 1;
                    if (device->WddmLevel >= BC250_WDDM_LEVEL_2_7) ext->Hdr10MetadataSupport = 1;
                }
            }
        }
        status = STATUS_SUCCESS;
        break;
    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
        // No runtime power management of our own: zero components, and the power DDIs stay as the display-only
        // driver has them.
        {
            UINT* components = (UINT*)QueryOutput(QueryAdapterInfo, sizeof(*components));
            if (components == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
            *components = 0;
        }
        status = STATUS_SUCCESS;
        break;
    case DXGKQAITYPE_NODEPERFDATA:
    case DXGKQAITYPE_ADAPTERPERFDATA:
    case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
    case DXGKQAITYPE_GPUVERSION:
        // BD-404: the performance data of Task Manager and of the HLK test "WDDM2.7 Query Adapter Perf Data"
        // (perf_data.c). The 3D and compute nodes run on the GFX clock; the copy node does not.
        status = PerfDataQuery(device, QueryAdapterInfo, (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT,
                               (1u << BC250_WDDM_NODE_3D) | (1u << BC250_WDDM_NODE_COMPUTE));
        break;
    case DXGKQAITYPE_HISTORYBUFFERPRECISION:
    {
        // BD-506: report 64-bit GPU timestamp precision (matching DxgkDdiCalibrateGpuClock's
        // 64-bit SMUIO golden TSC domain) for every node slot in the output array.
        if (QueryAdapterInfo->InputDataSize != 0u &&
            (QueryAdapterInfo->pInputData == NULL ||
             QueryAdapterInfo->InputDataSize < sizeof(DXGK_QUERYHISTORYBUFFERPRECISIONIN))) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        const int hasInput = (QueryAdapterInfo->InputDataSize != 0u);
        const unsigned adapterIndex = hasInput ?
            ((const DXGK_QUERYHISTORYBUFFERPRECISIONIN*)QueryAdapterInfo->pInputData)->PhysicalAdapterIndex : 0u;
        const int r = Bc250HistoryPrecisionFill(BC250_HISTORY_PRECISION_64, QueryOutput(QueryAdapterInfo, sizeof(UINT)),
                                                QueryAdapterInfo->OutputDataSize, hasInput, adapterIndex);
        status = (r == BC250_HIST_OK) ? STATUS_SUCCESS :
                 (r == BC250_HIST_TOO_SMALL) ? STATUS_BUFFER_TOO_SMALL : STATUS_INVALID_PARAMETER;
        break;
    }
    case DXGKQAITYPE_UMDRIVERPRIVATE:
    {
        struct bc250_umd_firmware firmware;
        ULONG smuVersion;
        BC250_UMD_CAPS_FAMILY capsFamily;
        PUCHAR reply, trailer;
        // Keep the measured hardware template for GC 10.1.3, replacing its historical
        // firmware replies with this session's successful load/start snapshot.
        // Dispatch GC 11.0.x (Phoenix / Hawk Point) to the pure-C v3 serializer and fail
        // closed for any unknown graphics family. No file or mailbox I/O in this DDI.
        if (QueryOutput(QueryAdapterInfo, 0) == NULL) { status = STATUS_INVALID_PARAMETER; break; }
        if (!Bc250CapsQueryExtentSupported(QueryAdapterInfo->OutputDataSize)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        // AMD's 608-byte identity block, which our UMDs never ask for: the FSR 4 answer per process (amd_identity.c).
        if (Bc250AmdIdentityExtent(QueryAdapterInfo->OutputDataSize)) {
            status = AmdIdentityQuery(WddmProcessIdentity(QueryAdapterInfo->hKmdProcessHandle),
                device->GpuCapabilityValid ? &device->GpuCapability : NULL, &device->AmdIdentityLogLines,
                QueryOutput(QueryAdapterInfo, BC250_AMD_IDENTITY_BYTES), QueryAdapterInfo->OutputDataSize);
            break;
        }
        reply = (PUCHAR)QueryOutput(QueryAdapterInfo, UMD_CAPS_BYTES);
        if (reply == NULL) { status = STATUS_BUFFER_TOO_SMALL; break; }
        capsFamily = Bc250UmdCapsFamilyOf(device->Profile != NULL ? device->Profile->GcVersion : 0u);
        if (capsFamily == BC250_UMD_CAPS_FAMILY_GC_10_1_3) {
            status=PspReadFirmware(device,&firmware);
            if(!NT_SUCCESS(status))break;
            status=SmuReadFirmwareVersion(&device->Smu,&smuVersion);
            if(!NT_SUCCESS(status))break;
            firmware.smc_version=smuVersion;
            RtlCopyMemory(reply, umd_caps_blob, UMD_CAPS_BYTES);
            RtlCopyMemory(reply+UMD_CAPS_FIRMWARE_OFFSET,&firmware,sizeof(firmware));
            // num_cu, and with it RADV's scratch sizing, follows the registers of this start (cumode.c).
            CuModePatchCaps(device,reply,UMD_CAPS_BYTES);
            VramPatchCaps(device,reply,UMD_CAPS_BYTES);
            // Node 2 is a node a UMD may open a context on and submit to (bc250_umd_private.h, submittable_node_mask).
            if (wddm != NULL && wddm->NodeCount > BC250_WDDM_NODE_COMPUTE)
                UmdCapsOpenNode(reply, UMD_CAPS_BYTES, BC250_WDDM_NODE_COMPUTE);
            // Advertise native multi-IB BC2S submission (1..UMD_BLOB_SUBMIT_MAX_IBS) on GFX and COMPUTE.
            UmdCapsSetFlags(reply, UMD_CAPS_BYTES, UMD_CAPS_F_MULTI_IB_SUBMIT);
        } else if (capsFamily == BC250_UMD_CAPS_FAMILY_PHOENIX) {
            struct bc250_umd_private* scratch;
            int phxRc;
            if (device->PhoenixCaps == NULL) { status = STATUS_DEVICE_NOT_READY; break; }
            scratch = (struct bc250_umd_private*)ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*scratch), BC250_TAG);
            if (scratch == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; break; }
            phxRc = Bc250UmdCapsFillPhoenix(device->PhoenixCaps, wddm != NULL ? wddm->NodeCount : 0u,
                                            scratch, reply, QueryAdapterInfo->OutputDataSize);
            ExFreePoolWithTag(scratch, BC250_TAG);
            if (phxRc != BC250_PHX_CAPS_OK) { status = STATUS_DEVICE_DATA_ERROR; break; }
            VramPatchCaps(device, reply, UMD_CAPS_BYTES);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_NOT_SUPPORTED;
            break;
        }
        // DXGK_START_INFO.AdapterLuid is supplied by dxgkrnl at StartDevice.
        // Keep old-sized queries byte-compatible; never emit a partial trailer.
        trailer = (PUCHAR)QueryOutput(QueryAdapterInfo, BC250_ADAPTER_CAPS_BYTES);
        if (trailer != NULL) {
            struct bc250_adapter_identity identity = {0};
            identity.magic = BC250_ADAPTER_IDENTITY_MAGIC;
            identity.version = BC250_ADAPTER_IDENTITY_VERSION;
            identity.size = sizeof(identity);
            identity.luid_low = device->StartInfo.AdapterLuid.LowPart;
            identity.luid_high = (unsigned int)device->StartInfo.AdapterLuid.HighPart;
            RtlCopyMemory(trailer+BC250_ADAPTER_IDENTITY_OFFSET,
                          &identity,sizeof(identity));
        }
        // M15.14 increment 2: the second optional trailer, by the same rule. The function above states it.
        WddmWriteScanoutCapsTrailer(device, wddm, QueryAdapterInfo);
        break;
    }
    default:
        // The pre-WDDM2 segment queries, which a WDDM 2 driver must not answer. Types 15 and 47, which the lab's
        // dxgkrnl asked for in E16 run 003, were refused here until 0.7.216.62 (above). Which types are asked for
        // is stage A evidence, and a refusal here is logged below.
        status = STATUS_NOT_SUPPORTED;
        break;
    }
    // Which types dxgkrnl asks a full miniport for, and how often, is half of what stage A is run for: the
    // counter table keeps all of them, the log below only the first few calls.
    if (wddm != NULL) WddmNoteKind(wddm->AdapterInfo, (ULONG)QueryAdapterInfo->Type, &wddm->AdapterInfoOverflow);
    // The first few calls, and every refusal among the first 256: E16 run 1 ended with dxgkrnl stopping the
    // adapter right after the start, and a question this function refused is the first suspect. PASSIVE_LEVEL DDI.
    if (WddmFirstCalls(wddm, WddmDdiQueryAdapterInfo) ||
        (!NT_SUCCESS(status) && wddm != NULL && Bc250LogFirst(wddm->Calls[WddmDdiQueryAdapterInfo], 256)))
        GuardLog("wddm: QueryAdapterInfo type %u in %u out %u -> 0x%08X", (ULONG)QueryAdapterInfo->Type,
                 QueryAdapterInfo->InputDataSize, QueryAdapterInfo->OutputDataSize, status);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    else if (wddm == NULL)
        GuardLog("wddm: pre-start QueryAdapterInfo type %u in %u out %u -> 0x%08X", (ULONG)QueryAdapterInfo->Type,
                 QueryAdapterInfo->InputDataSize, QueryAdapterInfo->OutputDataSize, status);
#endif
    return status;
}

// ---- nodes ---------------------------------------------------------------------------------------------------

static DXGKDDI_GETNODEMETADATA Bc250WddmGetNodeMetadata;
static NTSTATUS Bc250WddmGetNodeMetadata(_In_ const HANDLE hAdapter, UINT NodeOrdinalAndAdapterIndex,
                                         _Out_ DXGKARG_GETNODEMETADATA* pGetNodeMetadata)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT node = NodeOrdinalAndAdapterIndex & 0xFFFF;
    UINT adapter = NodeOrdinalAndAdapterIndex >> 16;
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;

    // "Must return STATUS_INVALID_PARAMETER for NodeOrdinal >= GetNumNodes(), and all calls for in-range ordinals
    // must be successful." GetNumNodes is what DRIVERCAPS reported, so the bound is the same value (ADR 0008
    // stage D: wddm->NodeCount, not the compile-time constant).
    if (node >= nodeCount || adapter != 0) return STATUS_INVALID_PARAMETER;

    // At interface 0xE003 the member after FriendlyName is DXGK_NODEMETADATA_FLAGS (a reserved UINT32 at 2.0).
    // Zeroing it is the honest answer: no ContextSchedulingSupported (no hardware scheduling), no
    // RingBufferFenceRelease, no SupportTrackedWorkload, no UserModeSubmission. The lab's dxgkrnl reads these flags
    // for a table that declares interface 0x9000 or later (static reading, ADR 0019 B1), so this zero is now a
    // statement and not padding.
    RtlZeroMemory(pGetNodeMetadata, sizeof(*pGetNodeMetadata));
    if (node == BC250_WDDM_NODE_COPY)
    {
        // ADR 0013: node 1, SDMA0, the paging node. GpuMmuSupported TRUE states a hardware fact (SDMA can be
        // pointed at a VMID) - section 2 of the design note chooses not to use one, which is this build's policy,
        // not something worth mis-declaring to dxgkrnl.
        pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_COPY;
        RtlStringCchCopyW(pGetNodeMetadata->FriendlyName, DXGK_MAX_METADATA_NAME_LENGTH, L"BC-250 SDMA0");
    }
    else if (node == BC250_WDDM_NODE_COMPUTE)
    {
        // A compute-only engine. The enum has no compute type and an adapter has exactly one 3-D engine
        // (DXGK_ENGINE_TYPE remarks), so it is OTHER, which requires the FriendlyName.
        pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_OTHER;
        RtlStringCchCopyW(pGetNodeMetadata->FriendlyName, DXGK_MAX_METADATA_NAME_LENGTH, L"BC-250 Compute0");
    }
    else
    {
        pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;     // graphics, and compute when node 2 is closed
        RtlStringCchCopyW(pGetNodeMetadata->FriendlyName, DXGK_MAX_METADATA_NAME_LENGTH, L"BC-250 GFX");
    }
    pGetNodeMetadata->GpuMmuSupported = TRUE;
    pGetNodeMetadata->IoMmuSupported = FALSE;
    if (WddmFirstCalls(wddm, WddmDdiGetNodeMetadata)) GuardLog("wddm: GetNodeMetadata node %u adapter %u", node, adapter);
    return STATUS_SUCCESS;
}

// ---- devices, contexts, processes -------------------------------------------------------------------------------

static DXGKDDI_CREATEDEVICE Bc250WddmCreateDevice;
static NTSTATUS Bc250WddmCreateDevice(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_CREATEDEVICE* pCreateDevice)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT flags = pCreateDevice->Flags.Value;
    BC250_WDDM_OBJECT* object = WddmNewObject(device, BC250_WDDM_MAGIC_DEVICE);

    if (object == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    pCreateDevice->hDevice = object;
    // The process too (BD-090): after a runtime restart, whether DWM's process opened a device on the new start.
    if (WddmFirstCalls(wddm, WddmDdiCreateDevice)) GuardLog("wddm: CreateDevice flags 0x%08X pasid %u pid %lu", flags,
        pCreateDevice->Pasid, HandleToULong(PsGetCurrentProcessId()));
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYDEVICE Bc250WddmDestroyDevice;
static NTSTATUS Bc250WddmDestroyDevice(_In_ const HANDLE hDevice)
{
    BC250_WDDM_OBJECT* object = WddmObject(hDevice, BC250_WDDM_MAGIC_DEVICE);

    if (object == NULL) return STATUS_INVALID_PARAMETER;
    if (WddmFirstCalls((BC250_WDDM*)object->Device->Wddm, WddmDdiDestroyDevice)) GuardLog("wddm: DestroyDevice");
    // The last device that used the interop path ends the session (DWM exits before a clean shutdown ends).
    if (InterlockedExchange(&object->InteropUser, 0) == 1) InteropUserEnd(object->Device);
    WddmFreeObject(object);
    return STATUS_SUCCESS;
}

/* Register only paths that can return a journal ID on completion. The
 * context parser already checked ring, instance and node. */
static BOOLEAN WddmJournalEligible(const BC250_WDDM_OBJECT *Object,
                                   const struct umd_context_view *View)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Object->Device->PhoenixKmd != NULL)
        return (BOOLEAN)(!Object->SystemContext && View->compute &&
                         View->ip_type == UMD_BLOB_IP_COMPUTE &&
                         Object->NodeOrdinal == BC250_WDDM_NODE_COMPUTE);
#else
    UNREFERENCED_PARAMETER(View);
#endif
    return (BOOLEAN)!Object->SystemContext;
}

static DXGKDDI_CREATECONTEXT Bc250WddmCreateContext;
static NTSTATUS Bc250WddmCreateContext(_In_ const HANDLE hDevice, _Inout_ DXGKARG_CREATECONTEXT* pCreateContext)
{
    BC250_WDDM_OBJECT* parent = WddmObject(hDevice, BC250_WDDM_MAGIC_DEVICE);
    BC250_WDDM* parentWddm;
    BC250_WDDM_OBJECT* object;
    UINT nodeCount;
    struct umd_context_view umdView;
    int umdStatus = UMD_BLOB_OK;
    BOOLEAN umd = FALSE;

    RtlZeroMemory(&umdView, sizeof(umdView));
    if (parent == NULL) return STATUS_INVALID_PARAMETER;
    parentWddm = (BC250_WDDM*)parent->Device->Wddm;
    nodeCount = (parentWddm != NULL) ? parentWddm->NodeCount : BC250_WDDM_NODE_COUNT;
    // ADR 0008 stage D: node 1 accepted only once wddm->NodeCount says it exists - one more value the check
    // accepts, the same check otherwise (design note section 6).
    if (pCreateContext->NodeOrdinal != BC250_WDDM_NODE_3D &&
        !(pCreateContext->NodeOrdinal == BC250_WDDM_NODE_COPY && nodeCount > BC250_WDDM_NODE_COPY) &&
        !(pCreateContext->NodeOrdinal == BC250_WDDM_NODE_COMPUTE && nodeCount > BC250_WDDM_NODE_COMPUTE))
        return STATUS_INVALID_PARAMETER;
    // Empty private data stays the GDI / VidMm path. A blob is a UMD context: GFX, node 0, virtual
    // addressing, and a private-data slot big enough for the submit blob. CreateContext may fail.
    if (pCreateContext->PrivateDriverDataSize != 0)
    {
        ULONG gcVersion = (parent->Device->Profile != NULL) ? parent->Device->Profile->GcVersion : 0u;
        umd = TRUE;
        if (!Bc250UmdContextAdmitted(gcVersion, 1))
        {
            GuardLog("wddm: umd context refused, unsupported gc 0x%08X, node %u", gcVersion, pCreateContext->NodeOrdinal);
            return STATUS_INVALID_PARAMETER;
        }
        umdStatus = UmdBlobParseContext(pCreateContext->pPrivateDriverData, pCreateContext->PrivateDriverDataSize,
                                        pCreateContext->NodeOrdinal, &umdView);
        if (umdStatus != UMD_BLOB_OK || pCreateContext->Flags.GdiContext || !pCreateContext->Flags.VirtualAddressing)
        {
            GuardLog("wddm: umd context refused, %s, node %u private %u flags 0x%08X",
                     umdStatus != UMD_BLOB_OK ? UmdBlobStatusText(umdStatus) : "gdi or no va",
                     pCreateContext->NodeOrdinal, pCreateContext->PrivateDriverDataSize, pCreateContext->Flags.Value);
            return STATUS_INVALID_PARAMETER;
        }
    }
    object = WddmNewContext(parent->Device,(BOOLEAN)pCreateContext->Flags.SystemContext);
    if (object == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    object->OwnerDevice = hDevice;
    object->NodeOrdinal = pCreateContext->NodeOrdinal;
    object->SystemContext = (BOOLEAN)pCreateContext->Flags.SystemContext;
    object->GdiContext = (BOOLEAN)pCreateContext->Flags.GdiContext;   // BD-167 (V2): the context class dxgkrnl assigned
    // HLK gap G1, before any branch that could use it: every GDI context carries the map of rule 3 (gdi_batch.h),
    // whether or not this start reports the capability.
    if (object->GdiContext) KeInitializeSpinLock(&object->GdiDmaLock);
    // KMD193: every BC250_PJ_GFX_SUBMIT record of a job on this context carries this process ID, so that a
    // faulting job in a dump names the process that owns the context rather than only a pointer value.
    object->CreatorProcessId = HandleToULong(PsGetCurrentProcessId());
    if (umd)
    {
        object->UmdContext = TRUE;
        object->UmdIpType = umdView.ip_type;
        if (WddmJournalEligible(object, &umdView)) {
            NTSTATUS journalStatus = HipJournalOwnerCreate(&object->HipJournalOwner, parent->Device, object, hDevice);
            if (!NT_SUCCESS(journalStatus)) { WddmFreeObject(object); return journalStatus; }
        }
    }
    // BD-127: the compute statement of an accepted blob, counted after the last path that can still fail, so the
    // count never carries a context that was never created. DestroyContext counts it out again, also for a dying
    // process (dxgkrnl destroys its contexts). With the time of the last submission the count selects the DPM
    // governor's compute threshold set (DpmComputeWorking) and nothing else: no submission or allocation changes.
    if (umd && umdView.compute)
    {
        object->ComputeContext = TRUE;
        DpmComputeContextAdd(parent->Device, 1);
    }
    pCreateContext->hContext = object;

    RtlZeroMemory(&pCreateContext->ContextInfo, sizeof(pCreateContext->ContextInfo));
    // Stage A submits nothing, so the DMA buffer it asks for is the smallest that is still a buffer, and there is
    // no allocation or patch-location list to keep: with virtual addressing there is no patching to do at all.
    // One page, the size both reference drivers use (ROSD_COMMAND_BUFFER_SIZE, COS_COMMAND_BUFFER_SIZE).
    pCreateContext->ContextInfo.DmaBufferSize = PAGE_SIZE;
    // HLK gap G1: a GDI context's DMA buffer is the one this driver writes commands into, and the
    // guaranteed contract DMA buffer model leaves no second chance - "the display miniport driver
    // must be able to translate one command buffer into exactly one DMA buffer", and a driver that
    // answers out-of-space bugchecks the system. One page would hold 145 DMA_DATA rows; this asks
    // for the size docs/design/gdi-hw-accel.md derives instead, and only while the capability is
    // reported, so a start without it allocates exactly what it did before. GdiContext was set above.
    if (object->GdiContext && parentWddm != NULL && parentWddm->GdiHwAccel)
    {
        // The bound of this context: the largest this driver can translate inside its own DMA
        // ceiling, stepped down to what the aperture of this start can afford, and raised to what
        // an earlier short call asked for if that is larger and still affordable. The aperture is
        // the segment the DMA buffer is resident in for every submission, which is why its size has
        // a say. Bc250GdiContextBound never answers 0 or a bound the next line cannot meet.
        ULONG bound = Bc250GdiContextBound(parent->Device->WddmAperture.bytes,
                                           (ULONG)parentWddm->GdiCmdBytesWanted);
        ULONG bytes = Bc250GdiContextDmaBytes(bound);
        if (bytes != 0) pCreateContext->ContextInfo.DmaBufferSize = bytes;
        // What was asked for, so that a call at the start of a buffer can check the floor the DDI
        // promises (GdiRenderDmaShort). The OS may allocate more and may grow the buffer later;
        // neither is a problem, because the capacity of each call comes from the space that call
        // reports.
        object->GdiDmaBytes = (ULONG)pCreateContext->ContextInfo.DmaBufferSize;
        GuardLog("wddm: CreateContext: GDI dma %lu bytes for cmdbuf %lu of aperture %llu MiB",
                 bytes, bound, parent->Device->WddmAperture.bytes / PAGING_APERTURE_MIB);
    }
    // The aperture segment. Not 0 ("system memory"): for a GPU-VA context dxgmms2 maps the DMA buffer's VidMm
    // allocation into the context's address space, and with segment set 0 there is no allocation (E16 run 008).
    // Not the local segment either: DMA buffers may only come from aperture segments (facts M66).
    // With EnableVram closed no segment is declared at all, and a set naming one dxgkrnl never heard of would be
    // the same class of mistake; 0 is then the only answer left, and that configuration does not reach the CDD.
    pCreateContext->ContextInfo.DmaBufferSegmentSet =
        InterlockedCompareExchange(&parent->Device->ApertureOffered, 0, 0) != 0
            ? BC250_WDDM_SEGMENT_SET(BC250_WDDM_SEGMENT_APERTURE) : 0;
    // UMD contexts retain the BC2S contract. Non-UMD contexts carry one bounded
    // software Present packet, built here and consumed only after scheduling.
    pCreateContext->ContextInfo.DmaBufferPrivateDataSize = umd ? UMD_BLOB_SUBMIT_BYTES : sizeof(BC250_PRESENT_PACKET);
    if (!umd && pCreateContext->NodeOrdinal == BC250_WDDM_NODE_COPY)
        pCreateContext->ContextInfo.DmaBufferPrivateDataSize = PAGING_PRIVATE_BUFFER_BYTES;
    // 0.7.14: a GDI context gets the allocation list the header sizes for it (RosKmdContext.cpp does the same).
    // With 0 here every Present of the CDD arrived with NumSrcAllocations = NumDstAllocations = 0 (E16 run 009, E18
    // run 003): dxgkrnl had nowhere to put the two surfaces of a Blt, and a driver that cannot name the source
    // cannot show it. Still no patch-location list: with virtual addressing there is nothing to patch.
    pCreateContext->ContextInfo.AllocationListSize =
        !umd ? DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT : 0;
    object->AllocationListSize = pCreateContext->ContextInfo.AllocationListSize;
    // Review 14: the adapter declares GpuMmu, so no context should come without virtual addressing. If one does, it
    // has a list, no patch list and no Patch DDI behind it - say so here rather than leave it to a 0x113 later.
    if (pCreateContext->Flags.GdiContext && !pCreateContext->Flags.VirtualAddressing)
        GuardLog("wddm: CreateContext: a GDI context WITHOUT virtual addressing (flags 0x%08X) - unexpected", pCreateContext->Flags.Value);
    if(!umd && pCreateContext->NodeOrdinal==BC250_WDDM_NODE_COPY) {
        pCreateContext->ContextInfo.DmaBufferSize=PAGING_PRIVATE_DMA_BYTES;
        pCreateContext->ContextInfo.DmaBufferPrivateDataSize=PAGING_PRIVATE_BUFFER_BYTES;
    }
    pCreateContext->ContextInfo.PatchLocationListSize = 0;
    // Unconditional (contract rule R37): the table has no DxgkDdiPatch and no patch-location list, so a context that
    // said "patch me" would meet a 0x113 later; nothing here can patch, whatever the flags say.
    pCreateContext->ContextInfo.Caps.NoPatchingRequired = 1;
    // BD-052, the second half of the sentence the user-mode driver's residency obeys: with non-NULL
    // pfnMakeResident/pfnEvict entry points "the driver must no longer create allocations associated with any
    // d3d12 driver handle creation DDIs as resident during creation. Additionally, the driver must also set the
    // DXGK_CONTEXTINFO_CAPS::DriverManagesResidency flag on context creation" (DirectX-Specs
    // d3d/ResourceHeaps.md @ 5a4139b, "Residency DDIs", line 1011). Our D3D12 user-mode driver installs both
    // entries (driver/umd/d3d12/native-residency-ddi.c*). This also applies to our other virtual UMD
    // contexts: WDDM 2 residency-overview.md states that device residency lists govern every API and
    // engine, and gpu-virtual-memory-in-wddm-2-0.md assigns virtual-mode residency to the UMD
    // (MicrosoftDocs/windows-driver-docs @ 110f60ea). UmdBlobParseContext above admits only our virtual
    // GFX/compute/SDMA contexts; RADV explicitly makes its native/hosted BOs resident, and the D3D11
    // runtime-surface bridge does the same for its imports. This is not inferred from allocation-list
    // size. The separate kernel GDI/VidMm path keeps the flag clear.
    // tester.36: back to 0 for every context, as in tester.35, together with the UMD import hold (heap-import.cpp,
    // the 3DMark CPG fault on an evicted allocation). The flag returns with the per-object residency fix.
    pCreateContext->ContextInfo.Caps.DriverManagesResidency = 0;
    // Matches DRIVERCAPS.MemoryManagementCaps.PagingNode above: node 1 once the gate names it the paging node,
    // node 0 (today's answer) otherwise.
    pCreateContext->ContextInfo.PagingCompanionNodeId = (nodeCount > BC250_WDDM_NODE_COPY) ? BC250_WDDM_NODE_COPY : BC250_WDDM_NODE_3D;

    if (umd && parentWddm != NULL && Bc250LogFirst(InterlockedIncrement(&parentWddm->UmdContexts), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: umd context node %u ip %u %s, private slot %u", pCreateContext->NodeOrdinal,
                 umdView.ip_type, umdView.compute ? "compute" : "graphics", (ULONG)UMD_BLOB_SUBMIT_BYTES);
    // KMD193: one line per context, capped like every other first-calls log, so that the context value in a
    // GFX_SUBMIT journal record or a Blt observation can be traced back to a process and a kind.
    if (parentWddm != NULL && Bc250LogFirst(InterlockedIncrement(&parentWddm->ContextsLogged), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: context %p pid %lu node %u umd %u system %u ip %lu", object, object->CreatorProcessId,
                 object->NodeOrdinal, (UINT)object->UmdContext, (UINT)object->SystemContext, object->UmdIpType);
    if (WddmFirstCalls((BC250_WDDM*)parent->Device->Wddm, WddmDdiCreateContext))
    {
        GuardLog("wddm: CreateContext node %u engine 0x%X flags 0x%08X private %u", pCreateContext->NodeOrdinal,
                 pCreateContext->EngineAffinity, pCreateContext->Flags.Value, pCreateContext->PrivateDriverDataSize);
        // The answer as well as the question: a wrong answer that succeeds looks like a right one otherwise.
        GuardLog("wddm: CreateContext answered dma %u bytes segment set 0x%X, lists %u/%u, caps 0x%08X",
                 pCreateContext->ContextInfo.DmaBufferSize, pCreateContext->ContextInfo.DmaBufferSegmentSet,
                 pCreateContext->ContextInfo.AllocationListSize, pCreateContext->ContextInfo.PatchLocationListSize,
                 pCreateContext->ContextInfo.Caps.Value);
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYCONTEXT Bc250WddmDestroyContext;
static NTSTATUS Bc250WddmDestroyContext(_In_ const HANDLE hContext)
{
    BC250_WDDM_OBJECT* object = WddmObject(hContext, BC250_WDDM_MAGIC_CONTEXT);

    BC250_WDDM* wddm;

    if (object == NULL) return STATUS_INVALID_PARAMETER;
    if (WddmFirstCalls((BC250_WDDM*)object->Device->Wddm, WddmDdiDestroyContext)) GuardLog("wddm: DestroyContext");
    // BD-127: out of the adapter's live compute-context count, before the object is freed. Exactly the contexts
    // CreateContext counted in, so the count returns to zero when the last compute client's contexts are gone and
    // the governor's graphics thresholds come back.
    if (object->ComputeContext)
    {
        object->ComputeContext = FALSE;
        DpmComputeContextAdd(object->Device, -1);
    }
    wddm=(BC250_WDDM*)object->Device->Wddm;
    // Captures are CPU-only but builders may still be reading their arrays.
    // Join that owner before detaching/freeing the context; the lock outlives it.
    if(wddm){KeEnterCriticalRegion();ExAcquirePushLockExclusive(&wddm->PagingBuildLock);}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    VidMmForgetContextRoot(object->Device, hContext);
#endif
    WddmFreeObject(object);
    if(wddm){ExReleasePushLockExclusive(&wddm->PagingBuildLock);KeLeaveCriticalRegion();}
    return STATUS_SUCCESS;
}

static DXGKDDI_CREATEPROCESS Bc250WddmCreateProcess;
static NTSTATUS Bc250WddmCreateProcess(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_CREATEPROCESS* pArgs)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BC250_WDDM_OBJECT* object = WddmNewObject(device, BC250_WDDM_MAGIC_PROCESS);

    if (object == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    AmdIdentityProcessCreate(&object->AmdIdentity, pArgs->pProcessName, pArgs->ProcessNameLength);
    pArgs->hKmdProcess = object;
    if (WddmFirstCalls(wddm, WddmDdiCreateProcess)) GuardLog("wddm: CreateProcess flags 0x%08X pasids %u", pArgs->Flags.Value, pArgs->NumPasid);
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYPROCESS Bc250WddmDestroyProcess;
static NTSTATUS Bc250WddmDestroyProcess(_In_ const HANDLE hAdapter, _In_ const HANDLE hKmdProcess)
{
    BC250_WDDM_OBJECT* object = WddmObject(hKmdProcess, BC250_WDDM_MAGIC_PROCESS);

    if (object == NULL) return STATUS_INVALID_PARAMETER;
    if (WddmFirstCalls(WddmOf(hAdapter), WddmDdiDestroyProcess)) GuardLog("wddm: DestroyProcess");
    WddmFreeObject(object);
    return STATUS_SUCCESS;
}

// ---- the root page table ----------------------------------------------------------------------------------------

static DXGKDDI_GETROOTPAGETABLESIZE Bc250WddmGetRootPageTableSize;
static SIZE_T Bc250WddmGetRootPageTableSize(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_GETROOTPAGETABLESIZE* pArgs)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT requested = pArgs->NumberOfPte;

    // The root level of the declared layout is one page of BC250_WDDM_PTES_PER_LEVEL entries, whatever was asked
    // for; NumberOfPte is in and out, so the answer is written back.
    pArgs->NumberOfPte = BC250_WDDM_PTES_PER_LEVEL;
    if (WddmFirstCalls(wddm, WddmDdiGetRootPageTableSize))
        GuardLog("wddm: GetRootPageTableSize asked %u, answered %u entries", requested, pArgs->NumberOfPte);
    return (SIZE_T)BC250_WDDM_PAGE_TABLE_BYTES;
}

static DXGKDDI_SETROOTPAGETABLE Bc250WddmSetRootPageTable;
static VOID Bc250WddmSetRootPageTable(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SETROOTPAGETABLE* pSetPageTable)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BOOLEAN first = WddmFirstCalls(WddmOf(hAdapter), WddmDdiSetRootPageTable);
    // The OS address is a segment and offset, resolved below for this context.
    if (first)
        GuardLog("wddm: SetRootPageTable segment %u offset 0x%llX, %u entries", pSetPageTable->Address.SegmentId,
                 pSetPageTable->Address.SegmentOffset, pSetPageTable->NumEntries);
    VidMmSetRootPageTable(device, pSetPageTable);
    // Stage C: the context remembers where its page tables start; gfx.c points the VMID there before its packet.
    {
        BC250_WDDM_OBJECT* context = WddmObject(pSetPageTable->hContext, BC250_WDDM_MAGIC_CONTEXT);
        ULONGLONG physical = 0;
        BOOLEAN resolved = FALSE;

        if (context != NULL) {
            resolved = VidMmRootPhysical(device, &pSetPageTable->Address, &physical);
            context->RootPhysical = resolved ? physical : 0;
        }
        if (first && KeGetCurrentIrql() <= DISPATCH_LEVEL)
            GuardLog("wddm: root binding handle%p ctx%p owner%p resolved%u physical%llX irql%u",
                pSetPageTable->hContext, (void*)context, context ? (void*)context->OwnerDevice : NULL,
                (UINT)resolved, physical, (UINT)KeGetCurrentIrql());
    }
}

// ---- allocations ------------------------------------------------------------------------------------------------

C_ASSERT(D3DKMDT_GDISURFACE_TEXTURE==1);
C_ASSERT(D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE==2);
C_ASSERT(D3DKMDT_GDISURFACE_STAGING==3);
C_ASSERT(D3DKMDT_GDISURFACE_LOOKUPTABLE==4);
C_ASSERT(D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER==8);
C_ASSERT(D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE==BC250_STDALLOC_PRIMARY);
C_ASSERT(D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE==BC250_STDALLOC_SHADOW);
C_ASSERT(D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE==BC250_STDALLOC_STAGING);
C_ASSERT(D3DKMDT_STANDARDALLOCATION_GDISURFACE==BC250_STDALLOC_GDI);
// The shared format table and surface_format.h are plain integers; these tie them to the WDK's D3DDDIFORMAT.
C_ASSERT(AMDGPU_WDDM_D3DDDI_A8R8G8B8==D3DDDIFMT_A8R8G8B8);
C_ASSERT(AMDGPU_WDDM_D3DDDI_X8R8G8B8==D3DDDIFMT_X8R8G8B8);
C_ASSERT(AMDGPU_WDDM_D3DDDI_A2B10G10R10==D3DDDIFMT_A2B10G10R10);
C_ASSERT(AMDGPU_WDDM_D3DDDI_A8B8G8R8==D3DDDIFMT_A8B8G8R8);
C_ASSERT(AMDGPU_WDDM_D3DDDI_X8B8G8R8==D3DDDIFMT_X8B8G8R8);
C_ASSERT(AMDGPU_WDDM_D3DDDI_A16B16G16R16F==D3DDDIFMT_A16B16G16R16F);
C_ASSERT(AMDGPU_WDDM_D3DDDI_A8==D3DDDIFMT_A8);
C_ASSERT(BC250_FORMAT_X8B8G8R8==D3DDDIFMT_X8B8G8R8);

static DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA Bc250WddmGetStandardAllocationDriverData;
static NTSTATUS Bc250WddmGetStandardAllocationDriverData(_In_ const HANDLE hAdapter,
                                                         _Inout_ DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA* pData)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BC250_STDALLOC_REQUEST request;
    BC250_STDALLOC_ANSWER answer;
    BC250_GDI_PRIVATE gdi;
    int status;

    RtlZeroMemory(&request, sizeof(request));
    request.Kind = (ULONG)pData->StandardAllocationType;
    request.Fill = pData->pAllocationPrivateDriverData != NULL;
    request.Bytes = request.Fill ? pData->AllocationPrivateDriverDataSize : 0;
    request.OsBuild = wddm != NULL ? wddm->OsBuildNumber : 0;
    request.StagingAperture = wddm != NULL && wddm->GpuPresentGate && wddm->Device != NULL &&
        InterlockedCompareExchange(&wddm->Device->ApertureOffered, 0, 0) != 0;
    request.ResourceFill = pData->pResourcePrivateDriverData != NULL;
    request.ResourceBytes = request.ResourceFill ? pData->ResourcePrivateDriverDataSize : 0;
    switch (pData->StandardAllocationType)
    {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
        if ((request.Described = pData->pCreateSharedPrimarySurfaceData != NULL) != 0) {
            request.Width = pData->pCreateSharedPrimarySurfaceData->Width;
            request.Height = pData->pCreateSharedPrimarySurfaceData->Height;
            request.Format = (ULONG)pData->pCreateSharedPrimarySurfaceData->Format;
        }
        break;
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
        if ((request.Described = pData->pCreateShadowSurfaceData != NULL) != 0) {
            request.Width = pData->pCreateShadowSurfaceData->Width;
            request.Height = pData->pCreateShadowSurfaceData->Height;
            request.Format = (ULONG)pData->pCreateShadowSurfaceData->Format;
        }
        break;
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
        if ((request.Described = pData->pCreateStagingSurfaceData != NULL) != 0) {
            request.Width = pData->pCreateStagingSurfaceData->Width;
            request.Height = pData->pCreateStagingSurfaceData->Height;
        }
        break;
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
        if ((request.Described = pData->pCreateGdiSurfaceData != NULL) != 0) {
            request.Width = pData->pCreateGdiSurfaceData->Width;
            request.Height = pData->pCreateGdiSurfaceData->Height;
            request.Format = (ULONG)pData->pCreateGdiSurfaceData->Format;
            request.GdiType = (ULONG)pData->pCreateGdiSurfaceData->Type;
            request.GdiFlags = pData->pCreateGdiSurfaceData->Flags.Value;
        }
        break;
    default:
        break;
    }
    // BD-060: counted on entry, before anything can refuse (review 900: Calls[] below advances on success only).
    if (wddm != NULL) Bc250StdAllocEnter(&wddm->StdAlloc, &request);

    // Retain the CDD/DWM allocation contract independently of the shared first-DDI
    // log budget: primary/shadow requests can exhaust it before a GDI request.
    // WDK10.0.26100 d3dkmdt.h defines types0..8; all future values share slot9.
    // Separate the size query from the private-data fill, at most20 lines per start.
    if (wddm != NULL && request.Kind == BC250_STDALLOC_GDI && request.Described)
    {
        ULONG slot = Bc250GdiSlot(request.GdiType);
        LONG bit = (LONG)(1u << (slot * 2 + (ULONG)request.Fill));
        if ((InterlockedOr(&wddm->GdiSurfaceTypesLogged, bit) & bit) == 0)
            GuardLog("wddm: GDI request type %u flags 0x%08X phase %s %ux%u format %u",
                     request.GdiType, request.GdiFlags, request.Fill ? "fill" : "size",
                     request.Width, request.Height, request.Format);
    }

    status = Bc250StdAllocDecide(&request, &answer);
    if (wddm != NULL) Bc250StdAllocLeave(&wddm->StdAlloc, &request, status);
    if (status != BC250_STDALLOC_OK) return STATUS_INVALID_PARAMETER;

    // These are output fields, not just copies in our private LB7A blob.
    // E26 ETW rejected shadow/staging creation when the public pitch was zero. The size query leaves the union
    // as it came (d3dkmddi.md:32953); the fill, which precedes CreateAllocation, publishes the pitch.
    if (answer.PublishPitch) {
        if (request.Kind == BC250_STDALLOC_SHADOW)
            pData->pCreateShadowSurfaceData->Pitch = answer.Surface.Pitch;
        else if (request.Kind == BC250_STDALLOC_STAGING)
            pData->pCreateStagingSurfaceData->Pitch = answer.Surface.Pitch;
        else if (request.Kind == BC250_STDALLOC_GDI)
            pData->pCreateGdiSurfaceData->Pitch = answer.Surface.Pitch;
    }

    // Two passes: a NULL buffer asks only for the size. Only a 24H2+ shadow and, on the GPU Present route, a
    // staging surface (BD-156) get an E26R resource record.
    if (request.Fill)
    {
        if (answer.PrivateBytes == sizeof(gdi)) {
            RtlZeroMemory(&gdi, sizeof(gdi));
            gdi.Surface = answer.Surface;
            gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
            gdi.Type = request.GdiType;
            gdi.Flags = request.GdiFlags;
            RtlCopyMemory(pData->pAllocationPrivateDriverData, &gdi, sizeof(gdi));
        } else RtlCopyMemory(pData->pAllocationPrivateDriverData, &answer.Surface, sizeof(answer.Surface));
        if (answer.ResourceBytes)
            RtlCopyMemory(pData->pResourcePrivateDriverData, answer.Resource, answer.ResourceBytes);
    }
    pData->AllocationPrivateDriverDataSize = answer.PrivateBytes;
    if (!answer.ResourceBytes) pData->pResourcePrivateDriverData = NULL;
    pData->ResourcePrivateDriverDataSize = answer.ResourceBytes;

    if (WddmFirstCalls(wddm, WddmDdiGetStandardAllocationDriverData))
        GuardLog("wddm: GetStandardAllocationDriverData type %u %ux%u format %u -> %llu bytes, record %u",
                 request.Kind, answer.Surface.Width, answer.Surface.Height, answer.Surface.Format, answer.Surface.Size,
                 answer.ResourceBytes);
    return STATUS_SUCCESS;
}

static void WddmCpuVisibleAllocationFlags(DXGK_ALLOCATIONINFOFLAGS_WDDM2_0* Flags)
{
    // Reserved fields are inputs from dxgkrnl, not ours to zero. In particular,
    // sharing metadata must survive DxgkDdiCreateAllocation.
    Flags->CpuVisible = 1;
    Flags->PermanentSysMem = 0;
    Flags->Cached = 0;
    Flags->Protected = 0;
    Flags->ExistingSysMem = 0;
    Flags->ExistingKernelSysMem = 0;
    Flags->FromEndOfSegment = 0;
    Flags->DisableLargePageMapping = 0;
    Flags->Overlay = 0;
    Flags->Capture = 0;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1)
    Flags->CreateInVpr = 0;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
    Flags->MapApertureCpuVisible = 0;
#endif
    Flags->HistoryBuffer = 0;
    Flags->AccessedPhysically = 0;
    Flags->ExplicitResidencyNotification = 0;
    Flags->HardwareProtected = 0;
    Flags->CpuVisibleOnDemand = 0;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-352: the attribution line of LabAllocLogMiB (guard.c), one per create of at least that size. Kind "umd": A is
// the winsys heap, B the GEM flags. Kind "lb7a": A is the E26R record version, B its access word. seg is the
// supported read set, cpu/od/c the CpuVisible, CpuVisibleOnDemand and Cached bits as this create gives them.
// A guard-log text has at most 160 bytes: the line stays short.
static void WddmLabAllocLine(const char* Kind, const DXGK_ALLOCATIONINFO* Info, unsigned long A, unsigned long long B)
{
    const ULONG mib = GuardLabAllocLogMiB();
    if (mib == 0 || Info->Size < ((SIZE_T)mib << 20)) return;
    // The three bits print as %c: a %u counts 10 characters in the worst-case width of guardlog_width.py.
    GuardLog("alloc %s pid %lu %llu KiB a 0x%lX b 0x%llX seg 0x%lX cpu %c od %c c %c", Kind,
             HandleToULong(PsGetCurrentProcessId()), (unsigned long long)Info->Size >> 10, A, B,
             (ULONG)Info->SupportedReadSegmentSet, Info->FlagsWddm2.CpuVisible ? '1' : '0',
             Info->FlagsWddm2.CpuVisibleOnDemand ? '1' : '0', Info->FlagsWddm2.Cached ? '1' : '0');
}
#endif

// E26R v1: magic, version, shared (12 bytes). V2 adds CPU access intent
// (16 bytes): PRIMARY=1, CPU_READ=2. Primary is not a public input bit in
// DXGK_ALLOCATIONINFOFLAGS_WDDM2_0; never infer it from reserved OS flags.
// MS Cached: readable CPU backing may be cached, but primaries must not be.
static NTSTATUS WddmSurfaceResourcePolicy(const void* Data, UINT Bytes,
                                         BOOLEAN* SharedCpu, BOOLEAN* CachedCpu, BOOLEAN* Scanout,
                                         BOOLEAN* CrossAdapter)
{
    int shared=0,cached=0;
    int valid=Bc250SurfaceResourcePolicy(Data,Bytes,&shared,&cached);
    *SharedCpu=(BOOLEAN)shared; *CachedCpu=(BOOLEAN)cached;
    *Scanout=(BOOLEAN)(valid && Bc250SurfaceResourceScanout(Data,Bytes));
    *CrossAdapter=(BOOLEAN)(valid && Bc250SurfaceResourceCrossAdapter(Data,Bytes));
    return valid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

// CreateAllocation's per-allocation work, as the operations of Bc250CreateRun (gdi_admission.h), which owns the loop,
// the resource object and the rollback, so that the rollback paths are host-tested with injected failures and every
// call is counted by its final outcome (review 904).
typedef struct _BC250_CREATE_CALL {
    BC250_DEVICE* Device;
    BC250_WDDM* Wddm;
    DXGKARG_CREATEALLOCATION* Args;
    BOOLEAN SharedCpu, CachedCpu, Scanout, CrossAdapter;
    // The type-0 placement this call's resource record earns, derived once per call by the function the
    // compositor's user-mode driver calls as well (WddmGdiRecordPolicy), before the loop builds anything.
    // The record is resource-level: deriving it inside the per-allocation loop parsed the same bytes three
    // times per allocation and - worse - put a refusal after the allocation object existed and its handle
    // was published, which Bc250CreateRun's rollback does not undo for the failing index (gdi_admission.h:
    // "on a failure nothing is left behind"). SharedCpu, CachedCpu and Scanout above are the same record's
    // answers and stay for the callers that only need the three bits; RecordVersion and RecordAccess are
    // for the create-time witness, which must be able to name what the creator actually asked for.
    BC250_GDI_ALLOCATION_POLICY RecordPolicy;
    unsigned long RecordVersion, RecordAccess;
    // BD-352: the record class of cpu_view_policy.h, from the same record, for the CpuVisibleOnDemand rule.
    unsigned long CpuViewClass;
} BC250_CREATE_CALL;

static int WddmSharedResidency(_In_opt_ const BC250_WDDM* Wddm)
{
    return Wddm != NULL && Wddm->SharedResidency;
}

// Set the segment order and CPU view together. None of these overrides
// changes whether the display core can scan out the allocation.
static void WddmPlacementOverrides(_In_ const BC250_CREATE_CALL* Call, unsigned long GdiType, int ApertureOffered,
                                   _In_ const BC250_WDDM_ALLOCATION_PRIVATE* Private,
                                   _Inout_ BC250_GDI_ALLOCATION_POLICY* Policy, _Inout_ DXGK_ALLOCATIONINFO* info)
{
    BC250_DEVICE* Device = Call->Device;

    // BD-296 part (b): with the CPU compositor reported for this start (WddmDesktopCompositorEscape), a standard
    // texture gets the type 2 placement, the aperture with a cached CPU view, so that the CPU UMD can map the window
    // contents that GDI draws into it. The GDI paths address the texture through its GPU virtual address in either
    // segment (Bc250GdiCompositorPlacement).
    if (Bc250GdiCompositorPlacement(GdiType, InterlockedCompareExchange(&Device->DesktopCpuCompositor, 0, 0) != 0,
                                    ApertureOffered, Policy)) {
        const LONG placed = InterlockedIncrement(&Device->GdiCpuCompositorPlaced);
        if (Bc250LogFirst(placed, 4) || (ULONG)placed % 1000u == 0)
            GuardLog("wddm: standard texture %lu with a CPU view for the CPU compositor (%lux%lu, %llu bytes)",
                     (ULONG)placed, (ULONG)Private->Width, (ULONG)Private->Height, (ULONGLONG)Private->Size);
    }
    // A type-0 allocation of the private GPU-only group has no CPU view to serve, so the shared bit of
    // its record need not keep it in the aperture. The aperture is system memory through the GART, and the engine
    // pays that on every read and every write of the surface. Because AccessedPhysically stays as it is, the
    // scan-out answer of the caller stays as it is too (Bc250GdiLocalWindowPlacement).
    if (Bc250GdiLocalWindowPlacement(GdiType, Call->CpuViewClass, Policy)) {
        const LONG placed = InterlockedIncrement(&Device->GdiLocalWindowPlaced);
        if (Bc250LogFirst(placed, 4) || (ULONG)placed % 1000u == 0)
            GuardLog("wddm: gpu-only surface %lu in the local segment instead of the aperture (%lux%lu, %llu bytes)",
                     (ULONG)placed, (ULONG)Private->Width, (ULONG)Private->Height, (ULONGLONG)Private->Size);
    }

    info->PreferredSegment.SegmentId0 = Policy->Aperture ? BC250_WDDM_SEGMENT_APERTURE : BC250_WDDM_SEGMENT_VRAM;
    info->SupportedReadSegmentSet = BC250_WDDM_SEGMENT_SET(info->PreferredSegment.SegmentId0);
    info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (GuardLabSharedV1Local() &&
        Bc250GdiSharedLocalFirst(GdiType, Call->RecordVersion, Call->CpuViewClass, ApertureOffered,
                                 WddmDesktopOnGpu(Device), WddmSharedResidency(Call->Wddm), Policy)) {
        // Windows requires aperture-only placement for a CPU-visible shared
        // buffer. Give up the CPU view even if the second choice wins.
        Policy->CpuVisible = 0;
        info->PreferredSegment.SegmentId0 = BC250_WDDM_SEGMENT_VRAM;
        info->PreferredSegment.SegmentId1 = BC250_WDDM_SEGMENT_APERTURE;
        info->SupportedReadSegmentSet |= BC250_WDDM_SEGMENT_SET(BC250_WDDM_SEGMENT_VRAM);
        info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
    }
#endif
}

static int WddmCreateAdmit(void* Context, unsigned long Index, unsigned long* Slot)
{
    BC250_CREATE_CALL* call = (BC250_CREATE_CALL*)Context;
    DXGKARG_CREATEALLOCATION* pCreateAllocation = call->Args;
    BC250_DEVICE* device = call->Device;
    BC250_WDDM* wddm = call->Wddm;
    UINT i = (UINT)Index;
    DXGK_ALLOCATIONINFO* info = &pCreateAllocation->pAllocationInfo[i];
    const BC250_WDDM_ALLOCATION_PRIVATE* private = (const BC250_WDDM_ALLOCATION_PRIVATE*)info->pPrivateDriverData;
    BC250_WDDM_OBJECT* object;
    ULONG gdiType=0;
    BC250_GDI_ALLOCATION_POLICY policy;
    int admission;
    const BOOLEAN apertureOffered = InterlockedCompareExchange(&device->ApertureOffered, 0, 0) != 0;

    if (info->PrivateDriverDataSize == sizeof(BC250_WDDM_ALLOCATION_PRIVATE) && private != NULL &&
        private->Magic == BC250_WDDM_ALLOCATION_PRIVATE_MAGIC && private->Width == 64 && private->Height == 32)
        GuardLog("wddm: E26 shared control allocation reached KMD flags %x allocation flags %x bytes %llu format %u",
                 pCreateAllocation->Flags.Value, info->FlagsWddm2.Value, private->Size, private->Format);

    // M8: "BC2A" is a UMD allocation, beside the GDI "LB7A" below. The two magics differ on purpose.
    // requested_va is stored on the object and not programmed here: the winsys maps it afterwards.
    if (UmdBlobIsAlloc(info->pPrivateDriverData, info->PrivateDriverDataSize))
    {
        struct umd_alloc_view view;
        int st = UmdBlobParseAlloc(info->pPrivateDriverData, info->PrivateDriverDataSize, &view);
        UINT segment;
        UINT align;

        if (st != UMD_BLOB_OK || !apertureOffered)
        {
            if (wddm != NULL && Bc250LogFirst(InterlockedIncrement(&wddm->UmdAllocRefused), BC250_WDDM_LOG_CALLS))
                GuardLog("wddm: umd alloc refused, %s, private %u, segment %s",
                         st != UMD_BLOB_OK ? UmdBlobStatusText(st) : "no segment",
                         info->PrivateDriverDataSize, apertureOffered ? "yes" : "no");
            return BC250_CREATE_STEP_REFUSED;
        }
        object = WddmNewObject(device, BC250_WDDM_MAGIC_ALLOCATION);
        if (object == NULL) return BC250_CREATE_STEP_NO_MEMORY;
        object->UmdAlloc = TRUE;
        object->UmdBytes = view.bytes;
        object->UmdVidMmBytes = view.bytes;
        object->UmdHeap = view.heap;
        object->UmdRequestedVa = view.requested_va;
        // KMD193: kept for the DESTROY journal record. 245's four freed objects carried UmdAlloc, UmdHeap
        // and UmdBytes and still could not say which process had asked for them or with what intent.
        object->UmdBlobVersion = view.version;
        object->UmdGemFlags = view.gem_flags;
        object->CreatorProcessId = HandleToULong(PsGetCurrentProcessId());
        // M15.14: the scan-out request. umd_blob.c has already checked the shape (v3, VRAM heap, a
        // geometry whose rows fit in the allocation); recorded here so that every later flip of this
        // allocation is decided by Bc250ScanoutAdmit against the POST mode, and refused if it moved.
        object->ScanoutRequested = (BOOLEAN)view.scanout;
        object->ScanoutWidth = view.scanout_width;
        object->ScanoutHeight = view.scanout_height;
        object->ScanoutPitch = view.scanout_pitch;
        object->ScanoutFormat = view.scanout_format;
        segment = (view.heap == UMD_BLOB_HEAP_GTT) ? BC250_WDDM_SEGMENT_APERTURE : BC250_WDDM_SEGMENT_VRAM;
        object->Scannable = (BOOLEAN)(object->ScanoutRequested && segment == BC250_WDDM_SEGMENT_VRAM);
        // M15.14: the winsys's own granularity, except that a blob which asked for scan-out never gets
        // less than the flip clause's page (Bc250ScanoutBlobAlignment) - the BC2A half of the same
        // 0.7.209.1 rule the type-0 path below follows. Without it a UMD that asks for 64 bytes here
        // gets 64 bytes for a scan-out surface too, and the flip of it is refused after the OS has taken
        // SharedPrimaryTransition: a blank output, not a fallback to composition.
        align = (UINT)Bc250ScanoutBlobAlignment(view.scanout ? 1 : 0, view.alignment);
        if (((view.flags & UMD_BLOB_A_SHARED) != 0 || view.history_buffer) && align < PAGE_SIZE) align = PAGE_SIZE;
        info->hAllocation = object;
        info->Size = (SIZE_T)ROUND_TO_PAGES((SIZE_T)view.bytes);
        // With the large page layout, a VRAM allocation of 2 MiB or more starts on a 2 MiB segment offset, so that
        // VidMm can map each whole 2 MiB of it with one level 1 entry. The winsys asks for at most 256 KiB for VRAM
        // (radv_wddm2_bo.c), which would leave those ranges to chance. 2 MiB is a multiple of every scan-out
        // alignment, and the size does not change. LargePages 2 places the same way, for a like-for-like control.
        // Both layouts place this way: the base is on 1 GiB or on 2 MiB, so a 2 MiB offset is a 2 MiB address.
        if (device->LargePageLayout != BC250_LARGE_PAGE_LAYOUT_NONE && segment == BC250_WDDM_SEGMENT_VRAM &&
            info->Size >= BC250_VIDMM_HUGE_PAGE_BYTES && align < BC250_VIDMM_HUGE_PAGE_BYTES)
            align = (UINT)BC250_VIDMM_HUGE_PAGE_BYTES;
        info->Alignment = align;
        info->HintedBank.Value = 0;
        info->MaximumRenamingListLength = 0;
        info->pAllocationUsageHint = NULL;
        info->PitchAlignedSize = 0;
        // Memory manager stage 1c: the winsys heap still decides the first segment (segment above); a VRAM
        // allocation that is not a scan-out may also live in the aperture, second in the preference order, when
        // EnableSharedResidency is on. Preferences are ordered (d3dukmdt.h D3DDDI_SEGMENTPREFERENCE) and every
        // one of them is in both supported sets, which DXGK_ALLOCATIONINFO requires.
        //   EvictionSegmentSet stays 0 (the report's stage 1b is not taken): with 0 VidMm "transfer[s] the content
        // ... directly to paged-locked system memory" (d3dkmddi.h DXGK_ALLOCATIONINFO), and on this driver an
        // aperture endpoint and an MDL endpoint resolve to the same host physical page (gfx.c
        // PagingResolvePhysical), so staging through the aperture would add a map, a GART write and a TLB flush
        // per eviction and accelerate nothing.
        struct umd_placement placement;
        {
            const int shared = UmdBlobPlacement(&view, BC250_WDDM_SEGMENT_VRAM, BC250_WDDM_SEGMENT_APERTURE,
                                                WddmSharedResidency(wddm), &placement);
            info->PreferredSegment.Value = 0;
            info->PreferredSegment.SegmentId0 = placement.preferred[0];
            info->PreferredSegment.SegmentId1 = placement.preferred[1];
            info->SupportedReadSegmentSet = placement.supported;
            info->SupportedWriteSegmentSet = placement.supported;
            if (wddm != NULL)
                InterlockedIncrement(shared ? &wddm->UmdAllocsShared :
                                     segment == BC250_WDDM_SEGMENT_APERTURE ? &wddm->UmdAllocsAperture :
                                     &wddm->UmdAllocsLocalOnly);
        }
        // 64 KiB sizes (Device->SystemSizes64K, bit 30 next to bit 31). VidMm backs an allocation with 64 KiB
        // pages when its supported set has an aperture segment and its size is a multiple of 64 KiB (above 4 MiB
        // it rounds the backing itself), and it maps with 64 KiB entries only an allocation whose "alignment and
        // the size are a multiple of 64 KB" (Microsoft, Support for 64KB Pages). So an allocation of 64 KiB or
        // more that may live in the aperture gets both (PagingHostPage64KSize). The size grows by less than
        // 64 KiB; the user-mode driver maps its own size, which is a prefix. An allocation below 64 KiB keeps
        // 4 KB pages, and so does a VRAM-only one. VidMm fills and transfers the grown size: UmdVidMmBytes.
        if (device->SystemSizes64K && info->Size >= BC250_VIDMM_PAGE_64K_BYTES &&
            (placement.supported & (1ul << (BC250_WDDM_SEGMENT_APERTURE - 1))) != 0 && !view.history_buffer) {
            unsigned long long size = info->Size;
            unsigned long alignment = info->Alignment;
            const int changed = PagingHostPage64KSize(&size, &alignment);
            if (wddm != NULL) {
                InterlockedIncrement(&wddm->UmdAllocs64K);
                if (changed & PAGING_HOST_64K_ALIGNED) InterlockedIncrement(&wddm->UmdAllocs64KAligned);
                if (changed & PAGING_HOST_64K_GREW) {
                    InterlockedAdd64(&wddm->UmdAllocs64KGrownBytes, (LONG64)(size - info->Size));
                    if (Bc250LogFirst(InterlockedIncrement(&wddm->UmdAllocs64KGrown), 4))
                        GuardLog("wddm: 64 KiB sizes: umd alloc %llu bytes heap 0x%lX grown to %llu, align %lu",
                                 view.bytes, view.heap, size, alignment);
                }
            }
            info->Size = (SIZE_T)size;
            info->Alignment = (UINT)alignment;
            object->UmdVidMmBytes = info->Size;
        }
        info->EvictionSegmentSet = 0;
        info->PhysicalAdapterIndex = 0;
        WddmCpuVisibleAllocationFlags(&info->FlagsWddm2);
        // BD-210: no CPU view for an allocation whose creator said it never maps it (umd_blob.c). Before
        // this, VidMm gave every DXVK device-local chunk a write-combined view in the creating process,
        // and a 32-bit game ran out of address space on views nothing ever mapped.
        info->FlagsWddm2.CpuVisible = (UINT)UmdBlobAllocCpuVisible(&view);
        // BD-210 G1: a CPU-visible v2 blob that is not a scan-out gets its CPU view at the first Lock2, not here,
        // when its placement above is the aperture alone: VidMm refuses the flag on a set with the local segment.
        // The rule is the one of cpu_view_policy.h, which the type-0 LB7A allocations below share (BD-352).
        // CpuVisible stays set, so the map works as before. The flag is ours to set.
        info->FlagsWddm2.CpuVisibleOnDemand =
            (UINT)((wddm == NULL || wddm->CpuVisibleOnDemand) &&
                   UmdBlobAllocCpuVisibleOnDemand(&view, placement.supported,
                                                  BC250_WDDM_SEGMENT_SET(BC250_WDDM_SEGMENT_APERTURE)));
        // RADV's CPU_GTT_USWC requests write-combined storage; without it,
        // CPU-accessible GTT requires cached backing store. VidMm supplies
        // CacheCoherent PTEs, which the encoder maps to AMDGPU_PTE_SNOOPED.
        info->FlagsWddm2.Cached = (UINT)UmdBlobAllocCpuCached(&view);
        if (view.history_buffer) {
            // BD-506: WDK DXGK_ALLOCATIONINFOFLAGS_WDDM2_0::HistoryBuffer requires CpuVisible=1,
            // Cached=1 (cache-coherent aperture) and every other WDDM2 flag strictly 0.
            WddmCpuVisibleAllocationFlags(&info->FlagsWddm2);
            info->FlagsWddm2.Cached = 1;
            info->FlagsWddm2.HistoryBuffer = 1;
        }
        info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        if (wddm != NULL && !info->FlagsWddm2.CpuVisible) {
            InterlockedIncrement(&wddm->UmdAllocsGpuOnly);
            InterlockedAdd64(&wddm->UmdGpuOnlyBytes, (LONG64)info->Size);
        } else if (wddm != NULL) {
            InterlockedAdd64(&wddm->UmdCpuVisibleBytes, (LONG64)info->Size);
            if (info->FlagsWddm2.CpuVisibleOnDemand) {
                InterlockedIncrement(&wddm->UmdAllocsOnDemand);
                InterlockedAdd64(&wddm->UmdOnDemandBytes, (LONG64)info->Size);
            }
        }
        if (wddm != NULL && Bc250LogFirst(InterlockedIncrement(&wddm->UmdAllocs), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: umd alloc %llu heap 0x%lX align %u va 0x%llX gem 0x%llX cached %u cpu %u", view.bytes,
                     view.heap, align, view.requested_va, view.gem_flags, info->FlagsWddm2.Cached,
                     info->FlagsWddm2.CpuVisible);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        WddmLabAllocLine("umd", info, view.heap, view.gem_flags);
#endif
        return BC250_CREATE_STEP_ADMITTED;
    }

    // Stage A can only size an allocation it described itself. An unknown blob is an honest failure: nothing
    // in the never-fail list reaches this DDI, and guessing a size would put VidMm and us out of step.
    admission = Bc250Lb7aAdmit(info->pPrivateDriverData, info->PrivateDriverDataSize, call->SharedCpu, call->CachedCpu,
                               apertureOffered, &gdiType, &policy);
    *Slot = admission == BC250_LB7A_UNREAD ? BC250_GDI_SLOTS - 1 : Bc250GdiSlot(gdiType);
    if (admission != BC250_LB7A_ADMITTED)
    {
        if (WddmFirstCalls(wddm, WddmDdiCreateAllocation))
            GuardLog("wddm: CreateAllocation %u of %u refused, private data %u bytes", i,
                     pCreateAllocation->NumAllocations, info->PrivateDriverDataSize);
        return BC250_CREATE_STEP_REFUSED;
    }

    // Resource records can also request the aperture for type 0 (including the BD-135 CDD shadow).
    // Refuse before publishing any object if QUERYSEGMENT4 did not offer that segment.
    if (!gdiType && call->RecordPolicy.Aperture && !apertureOffered)
        return BC250_CREATE_STEP_REFUSED;

    object = WddmNewObject(device, BC250_WDDM_MAGIC_ALLOCATION);
    if (object == NULL) return BC250_CREATE_STEP_NO_MEMORY;
    object->Allocation = *private;
    if (private->Version==BC250_WDDM_NV12_VERSION)
        object->Nv12=*(const BC250_WDDM_NV12_PRIVATE*)private;
    object->GdiType=gdiType;
    // M15.14: a type-0 surface whose resource record carries the scan-out intent. Its own LB7A blob is
    // the description, so nothing is copied; the flag says the creator meant this surface to reach the
    // display pipeline, which is what moves it out of the shared aperture below.
    object->ScanoutRequested = (BOOLEAN)(!gdiType && call->Scanout);
    object->CrossAdapter = (BOOLEAN)(WddmGdiCrossAdapterType(gdiType) || (!gdiType && call->CrossAdapter));
    // WDK26100: standard texture/staging/lookup surfaces are GPU-only;
    // CPU staging and cross-adapter surfaces use coherent aperture. Legacy type0 keeps its policy.
    info->hAllocation = object;
    // BD-454: for EXISTINGHEAP / cross-adapter buffer (Type 7/8, Format == 0), dxgkrnl enforces
    // info->Size == ExistingHeapData.Size (exact bytes, no page rounding).
    info->Size = (WddmGdiCrossAdapterType(gdiType) && private->Format == 0)
                     ? (SIZE_T)private->Size
                     : (SIZE_T)ROUND_TO_PAGES(private->Size);
    // DXGK_ALLOCATIONINFO is an OUT array that nobody promised to zero: every member is written, as both
    // reference drivers do (Alignment 64 is theirs too). A surface that asked for scan-out asks for the
    // page alignment its own flip clause demands instead (Bc250ScanoutCreateAlignment): the clause refuses
    // any other base, and that refusal arrives after the OS has taken SharedPrimaryTransition, which it
    // does not fall back from. Cross-adapter allocations require PAGE_SIZE alignment (WDDM 1.3 contract).
    // Nothing else moves - 64 bytes for every other allocation, as before.
    info->Alignment = object->CrossAdapter ? PAGE_SIZE
                                           : Bc250ScanoutCreateAlignment(object->ScanoutRequested ? 1 : 0);
    if (object->Nv12.Alignment>info->Alignment) info->Alignment=object->Nv12.Alignment;
    info->HintedBank.Value = 0;
    info->MaximumRenamingListLength = 0;
    info->pAllocationUsageHint = NULL;
    info->PitchAlignedSize = 0;                     // the aperture segment is not a pitch-aligned one
    info->PreferredSegment.Value = 0;
    // A scan-out surface belongs in the local segment, the only one whose descriptor says DirectFlip
    // (WddmQuerySegment4). Type 0's placement otherwise follows the resource record's shared bit, which
    // is what puts a composed swap-chain buffer in the aperture for the compositor to read cheaply; a
    // scanned-out surface has no such reader, and the display core cannot read the aperture at all.
    // CpuVisible as well: a VRAM-only CpuVisible allocation is what VidMm 0xF002 and later refuse (K84,
    // the CDD shadow), and a scanned-out surface needs no CPU mapping - the GPU renders it and the
    // display core reads it by physical address, which AccessedPhysically is what asks for. All four
    // bits move together in WddmGdiScanoutPolicy: AccessedPhysically is derived from Aperture, so
    // clearing Aperture here and not re-deriving it would declare a VRAM surface VidMm need not back
    // contiguously - which is exactly the surface the display core must not be given.
    //   Since 0.7.209.1 the compositor's user-mode driver calls WddmGdiRecordPolicy as well: the shell may
    // only answer CheckDirectFlipSupport TRUE about a surface the display core can read, so it derives that
    // from the same record and the same arithmetic. The call is made once per CreateAllocation, in
    // Bc250WddmCreateAllocation, before any object exists - a record it refuses fails the whole DDI there, not
    // here, so no refusal leaves an allocation object and a published hAllocation behind. The gdi-admission
    // gate asserts for every record shape that its values equal the ones Bc250Lb7aAdmit computed above.
    //   WddmPlacementOverrides then clears Aperture for the GPU-only class, and user mode does not see that. It
    // changes no WddmGdiScannable answer. A rule that changes one must be in the shared derivation instead.
    if (!gdiType) policy = call->RecordPolicy;
    WddmPlacementOverrides(call, gdiType, apertureOffered, private, &policy, info);
    object->Scannable = (BOOLEAN)(!gdiType && WddmGdiScannable(&policy));
    info->EvictionSegmentSet = 0;                   // no explicit eviction segment; VidMm owns backing-store eviction
    info->PhysicalAdapterIndex = 0;
    WddmCpuVisibleAllocationFlags(&info->FlagsWddm2);
    info->FlagsWddm2.CpuVisible = policy.CpuVisible;
    info->FlagsWddm2.AccessedPhysically = policy.AccessedPhysically;
    info->FlagsWddm2.Cached = policy.Cached;
    // BD-352: a type-0 allocation of a plain E26R record (no CPU_READ, no display intent) whose placement is the
    // aperture alone gets its CPU view at the first Lock2, by the same rule as the UMD blobs above. The CDD shadow
    // and the BD-156 staging surface (CPU_READ), the display surfaces and other CPU-visible allocations keep the view at
    // creation. A surface without CPU access cannot acquire an on-demand view.
    if (!gdiType && (wddm == NULL || wddm->CpuVisibleOnDemand) &&
        Bc250CpuViewOnDemandAllowed(call->CpuViewClass, (int)policy.CpuVisible, info->SupportedReadSegmentSet,
                                    BC250_WDDM_SEGMENT_SET(BC250_WDDM_SEGMENT_APERTURE))) {
        info->FlagsWddm2.CpuVisibleOnDemand = 1;
        if (wddm != NULL) {
            InterlockedIncrement(&wddm->Lb7aAllocsOnDemand);
            InterlockedAdd64(&wddm->Lb7aOnDemandBytes, (LONG64)info->Size);
        }
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (!gdiType) WddmLabAllocLine("lb7a", info, call->RecordVersion, call->RecordAccess);
#endif
    info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    // M15.14 increment 2, the create-time answer. ScanoutRequests is counted at flip time, so a zero
    // there cannot tell "the client never marked its buffers" from "the request never reached
    // SetVidPnSourceAddress".
    //   Every type-0 allocation is bucketed, not only the records that carry the PRIMARY bit. A standard
    // primary - the surface DWM flips today - arrives here as a 32-byte LB7A blob with no resource
    // private data at all, so its record version and access word are both 0 and a counter kept for
    // PRIMARY records only would be silent for it. A silent counter would then read as "DWM's primaries
    // carry no PRIMARY record" when it equally means "DWM's front buffer is not a resource of our shell",
    // and those two have opposite consequences for the handshake: in the second, the compositor never
    // opens the client's buffer and the handshake can never be asked about the pair.
    //   The log line adds what the buckets cannot carry: the geometry, the placement bits, and whether
    // this create was part of a resource group, which is what separates a shell resource from a bare
    // standard allocation. Its budget is the create lines' own.
    if (!gdiType && wddm != NULL) {
        InterlockedIncrement(&wddm->Lb7aAllocs);
        if (!policy.CpuVisible) {
            InterlockedIncrement(&wddm->Lb7aAllocsGpuOnly);
            InterlockedAdd64(&wddm->Lb7aGpuOnlyBytes,(LONG64)info->Size);
        } else InterlockedAdd64(&wddm->Lb7aCpuVisibleBytes,(LONG64)info->Size);
        if (call->RecordVersion==BC250_SURFACE_RESOURCE_GPU_ONLY_VERSION)
            InterlockedIncrement(&wddm->Lb7aNoCpuAccess);
        const BOOLEAN primary = (BOOLEAN)((call->RecordAccess & BC250_SURFACE_RESOURCE_PRIMARY) != 0);
        InterlockedIncrement(&wddm->ScanoutCreates[WddmRecordKind(call->RecordVersion)]
                                                  [object->ScanoutRequested ? 0 : 1]);
        if (primary) InterlockedIncrement(&wddm->ScanoutCreatePrimaries);
        if (pCreateAllocation->Flags.Resource || pCreateAllocation->hResource != NULL)
            InterlockedIncrement(&wddm->ScanoutCreateResources);
        if (Bc250LogFirst(InterlockedIncrement(&wddm->ScanoutCreateNotes), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: type0 create req%u v%lu acc0x%lX res%u %lux%lu pitch%lu fmt%lu place0x%lX",
                     (ULONG)(object->ScanoutRequested ? 1 : 0), call->RecordVersion, call->RecordAccess,
                     (ULONG)(pCreateAllocation->Flags.Resource || pCreateAllocation->hResource != NULL ? 1 : 0),
                     object->Allocation.Width, object->Allocation.Height, object->Allocation.Pitch,
                     object->Allocation.Format, WddmGdiPolicyBits(&policy));
    }
    return BC250_CREATE_STEP_ADMITTED;
}

static unsigned long WddmCreateSlot(void* Context, unsigned long Index)
{
    const BC250_WDDM_OBJECT* object =
        (const BC250_WDDM_OBJECT*)((BC250_CREATE_CALL*)Context)->Args->pAllocationInfo[Index].hAllocation;
    return object->UmdAlloc ? BC250_CREATE_NOT_LB7A : Bc250GdiSlot(object->GdiType);
}

static void WddmCreateFree(void* Context, unsigned long Index)
{
    WddmFreeObject((BC250_WDDM_OBJECT*)((BC250_CREATE_CALL*)Context)->Args->pAllocationInfo[Index].hAllocation);
}

static int WddmCreateResource(void* Context)
{
    BC250_CREATE_CALL* call = (BC250_CREATE_CALL*)Context;
    if (call->Args->Flags.Resource && call->Args->hResource == NULL)
    {
        call->Args->hResource = WddmNewObject(call->Device, BC250_WDDM_MAGIC_RESOURCE);
        return call->Args->hResource != NULL;
    }
    return 1;
}

static const BC250_CREATE_OPS g_WddmCreateOps = { WddmCreateAdmit, WddmCreateSlot, WddmCreateFree, WddmCreateResource };

static DXGKDDI_CREATEALLOCATION Bc250WddmCreateAllocation;
static NTSTATUS Bc250WddmCreateAllocation(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_CREATEALLOCATION* pCreateAllocation)
{
    BC250_CREATE_CALL call;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BOOLEAN sharedCpu = FALSE, cachedCpu = FALSE, scanout = FALSE, crossAdapter = FALSE;
    NTSTATUS resourceStatus=WddmSurfaceResourcePolicy(pCreateAllocation->pPrivateDriverData,
        pCreateAllocation->PrivateDriverDataSize,&sharedCpu,&cachedCpu,&scanout,&crossAdapter);
    int outcome;

    if (!NT_SUCCESS(resourceStatus)) {
        if (wddm != NULL) BC250_ADMISSION_COUNT(&wddm->StdAlloc.CreateCalls[BC250_CREATE_RESOURCE_DATA]);
        return resourceStatus;
    }
    call.Device = (BC250_DEVICE*)hAdapter;
    call.Wddm = wddm;
    call.Args = pCreateAllocation;
    call.SharedCpu = sharedCpu;
    call.CachedCpu = cachedCpu;
    call.Scanout = scanout;
    call.CrossAdapter = crossAdapter;
    // M15.14 increment 2: the record is resource-level, so it is read once here, before the loop builds
    // anything, and not per allocation. Both calls can only fail on a record WddmSurfaceResourcePolicy
    // has already refused above - WddmGdiAllocationPolicy admits type 0 unconditionally - so this is
    // unreachable today; it is a refusal of the whole DDI rather than an assertion because the one wrong
    // way to fail is the way the loop used to: after an allocation object exists and its handle has been
    // published, which Bc250CreateRun's rollback does not undo for the failing index.
    RtlZeroMemory(&call.RecordPolicy, sizeof(call.RecordPolicy));
    call.RecordVersion = 0; call.RecordAccess = 0;
    if (!WddmGdiRecordPolicy(pCreateAllocation->pPrivateDriverData, pCreateAllocation->PrivateDriverDataSize,
                             &call.RecordPolicy) ||
        !Bc250SurfaceResourceIntent(pCreateAllocation->pPrivateDriverData,
                                    pCreateAllocation->PrivateDriverDataSize,
                                    &call.RecordVersion, &call.RecordAccess)) {
        if (wddm != NULL) BC250_ADMISSION_COUNT(&wddm->StdAlloc.CreateCalls[BC250_CREATE_RESOURCE_DATA]);
        return STATUS_INVALID_PARAMETER;
    }
    call.CpuViewClass = Bc250CpuViewClassOfRecord(pCreateAllocation->pPrivateDriverData,
                                                  pCreateAllocation->PrivateDriverDataSize);
    outcome = Bc250CreateRun(wddm != NULL ? &wddm->StdAlloc : NULL, &g_WddmCreateOps, &call,
                             pCreateAllocation->NumAllocations);
    if (outcome == BC250_CREATE_NO_MEMORY) return STATUS_INSUFFICIENT_RESOURCES;
    if (outcome != BC250_CREATE_OK) return STATUS_INVALID_PARAMETER;
    if (WddmFirstCalls(wddm, WddmDdiCreateAllocation))
        GuardLog("wddm: CreateAllocation %u allocations, flags %x resource %s", pCreateAllocation->NumAllocations,
                 pCreateAllocation->Flags.Value, pCreateAllocation->hResource != NULL ? "yes" : "no");
    return STATUS_SUCCESS;
}

static NTSTATUS WddmDestroyRestore(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, ULONGLONG Serial);
static DXGKDDI_DESTROYALLOCATION Bc250WddmDestroyAllocation;
static NTSTATUS Bc250WddmDestroyAllocation(_In_ const HANDLE hAdapter,
                                           _In_ const DXGKARG_DESTROYALLOCATION* pDestroyAllocation)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT i;

    if (WddmFirstCalls(wddm, WddmDdiDestroyAllocation))
        GuardLog("wddm: DestroyAllocation %u allocations", pDestroyAllocation->NumAllocations);
    // Retire all relevant surfaces before freeing any handle. A failed protected
    // section leaves the complete request retryable, without a partially freed list.
    for (i = 0; i < pDestroyAllocation->NumAllocations; i++) {
        BC250_WDDM_OBJECT* object = WddmObject(pDestroyAllocation->pAllocationList[i], BC250_WDDM_MAGIC_ALLOCATION);
        if (object != NULL && wddm != NULL && object->Serial != 0 &&
            WddmAllocationScanned(wddm, object->Serial)) {
            NTSTATUS retired = WddmDestroyRestore(device, wddm, object->Serial);
            if (!NT_SUCCESS(retired)) return retired;
        }
    }
    for (i = 0; i < pDestroyAllocation->NumAllocations; i++) {
        BC250_WDDM_OBJECT* object = WddmObject(pDestroyAllocation->pAllocationList[i], BC250_WDDM_MAGIC_ALLOCATION);
        if (object != NULL)
            PagingJournalDestroy(device, object->UmdRequestedVa, pDestroyAllocation->pAllocationList[i],
                                 object->UmdAlloc ? object->UmdBytes : object->Allocation.Size,
                                 object->UmdAlloc ? BC250_PJ_FLAG_UMD_ALLOCATION : 0u,
                                 object->CreatorProcessId, object->UmdBlobVersion, object->UmdGemFlags);
        // M15.14: the plane may be reading this allocation. Before M15.14 the only programmable surface
        // was dxgkrnl's own shared primary, whose lifetime dxgkrnl ties to the video present source; an
        // application swap-chain buffer has no such tie, so a game that exits or resizes with its chain
        // still bound would leave HUBP0 scanning VRAM that VidMm is free to hand to the next allocation,
        // with no way back to the firmware surface short of a reboot (no GPU reset exists here, facts
        // M53). The firmware surface goes back first, and only then is the object freed. Compare and
        // clear in one step: a flip on another processor either wins the record, in which case it owns
        // the restore, or finds it already taken away.
        //   The record holds the object's serial, so the nonzero test is part of the comparison and not a
        // formality: 0 is the record's own "no application surface is being scanned out", and an object
        // whose serial were 0 would match that and take the plane back to the firmware surface for a
        // buffer the plane never held. WddmNewObject gives every object a nonzero serial under the lock,
        // which is what makes that unreachable; the test says so rather than relying on it.
        //   BD-170 r6: the restore is a writer (WddmDestroyRestore), which takes the record inside L.
        WddmFreeObject(object);
    }
    if (pDestroyAllocation->Flags.DestroyResource && pDestroyAllocation->hResource != NULL)
        WddmFreeObject(WddmObject(pDestroyAllocation->hResource, BC250_WDDM_MAGIC_RESOURCE));
    return STATUS_SUCCESS;
}

// A BC2A allocation without scan-out is described only when it is a cross-adapter one (cross_adapter.h): a buffer,
// width = byte count, height 1, format 0. Returns TRUE with *Status set when that answer (or its refusal) is complete;
// FALSE leaves the allocation to the surface answer of Bc250WddmDescribeAllocation.
static BOOLEAN WddmDescribeCrossAdapter(_In_ const HANDLE hAdapter, _In_ const BC250_WDDM_OBJECT* object,
                                        _Inout_ DXGKARG_DESCRIBEALLOCATION* pDescribeAllocation, _Out_ NTSTATUS* Status)
{
    const int crossLb7a = (!object->UmdAlloc && (object->CrossAdapter || WddmGdiCrossAdapterType(object->GdiType))) ? 1 : 0;
    const unsigned long fmt = object->UmdAlloc ? 0ul : object->Allocation.Format;
    const unsigned long long bytes = object->UmdAlloc ? object->UmdBytes : object->Allocation.Size;
    switch (Bc250DescribeAllocationRoute(object->UmdAlloc ? 1 : 0, object->ScanoutRequested ? 1 : 0,
                                         crossLb7a, fmt, bytes)) {
    case BC250_DESCRIBE_BUFFER:
        pDescribeAllocation->Width = (UINT)bytes;
        pDescribeAllocation->Height = 1;
        pDescribeAllocation->Format = D3DDDIFMT_UNKNOWN;
        pDescribeAllocation->MultisampleMethod.NumSamples = 0;
        pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
        pDescribeAllocation->RefreshRate.Numerator = 0;
        pDescribeAllocation->RefreshRate.Denominator = 0;
        pDescribeAllocation->PrivateDriverFormatAttribute = 0;
        pDescribeAllocation->Rotation = D3DDDI_ROTATION_IDENTITY;
        if (WddmOf(hAdapter) != NULL &&
            Bc250LogFirst(InterlockedIncrement(&WddmOf(hAdapter)->DescribeBuffer), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: DescribeAllocation cross-adapter buffer %u bytes", pDescribeAllocation->Width);
        *Status = STATUS_SUCCESS;
        return TRUE;
    case BC250_DESCRIBE_CROSS_ADAPTER_2D:
        pDescribeAllocation->Width = object->Allocation.Width;
        pDescribeAllocation->Height = object->Allocation.Height;
        pDescribeAllocation->Format = (D3DDDIFORMAT)object->Allocation.Format;
        pDescribeAllocation->MultisampleMethod.NumSamples = 0;
        pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
        pDescribeAllocation->RefreshRate.Numerator = 0;
        pDescribeAllocation->RefreshRate.Denominator = 0;
        pDescribeAllocation->PrivateDriverFormatAttribute = 0;
        pDescribeAllocation->Rotation = D3DDDI_ROTATION_IDENTITY;
        if (WddmOf(hAdapter) != NULL &&
            Bc250LogFirst(InterlockedIncrement(&WddmOf(hAdapter)->DescribeBuffer), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: DescribeAllocation cross-adapter 2D %ux%u fmt %u",
                     pDescribeAllocation->Width, pDescribeAllocation->Height, (ULONG)pDescribeAllocation->Format);
        *Status = STATUS_SUCCESS;
        return TRUE;
    case BC250_DESCRIBE_REFUSED:
        if (WddmOf(hAdapter) != NULL &&
            Bc250LogFirst(InterlockedIncrement(&WddmOf(hAdapter)->DescribeRefused), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: DescribeAllocation refused, a buffer of %llu bytes has no 32-bit width", bytes);
        *Status = STATUS_INVALID_PARAMETER;
        return TRUE;
    case BC250_DESCRIBE_SURFACE:
    default:
        if (WddmOf(hAdapter) != NULL) InterlockedIncrement(&WddmOf(hAdapter)->DescribeSurface);
        *Status = STATUS_SUCCESS;
        return FALSE;
    }
}

static DXGKDDI_DESCRIBEALLOCATION Bc250WddmDescribeAllocation;
static NTSTATUS Bc250WddmDescribeAllocation(_In_ const HANDLE hAdapter,
                                            _Inout_ DXGKARG_DESCRIBEALLOCATION* pDescribeAllocation)
{
    BC250_DEVICE* device=(BC250_DEVICE*)hAdapter;
    BC250_WDDM_OBJECT* object = WddmObject(pDescribeAllocation->hAllocation, BC250_WDDM_MAGIC_ALLOCATION);
    D3DKMDT_VIDEO_SIGNAL_INFO signal;
    NTSTATUS status;

    if (object == NULL) return STATUS_INVALID_PARAMETER;
    // A cross-adapter buffer has no display signal behind it; every other allocation gets the answer of the primary.
    if (WddmDescribeCrossAdapter(hAdapter, object, pDescribeAllocation, &status)) return status;
    if (ConnectorIsEnabled(device)) {
        status=ConnectorLinkCurrentSignal(device,&signal);
        if (!NT_SUCCESS(status)) return status;
    } else {
        if (!device->InheritedSignalValid) return STATUS_DEVICE_NOT_READY;
        signal=device->InheritedSignal;
    }
    pDescribeAllocation->Width = object->Allocation.Width;
    pDescribeAllocation->Height = object->Allocation.Height;
    pDescribeAllocation->Format = (D3DDDIFORMAT)object->Allocation.Format;
    pDescribeAllocation->MultisampleMethod.NumSamples = 0;
    pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
    // The primary uses the committed target mode advertised by FillSignalInfo.
    // E26/M147: a different allocation refresh yields PRESENT_MODE_CHANGED.
    // PASSIVE_LEVEL DDI: copy the tuple under the connector operation owner.
    pDescribeAllocation->RefreshRate = signal.VSyncFreq;
    pDescribeAllocation->PrivateDriverFormatAttribute = 0;
    // BD-247: d3dkmddi.h declares Rotation as "out: Rotation for display mode", and the primary takes the
    // rotation of the committed path, as it takes its refresh above. IDENTITY on a rotated path is the same
    // kind of difference as the E26/M147 refresh. D3DDDI_ROTATION and the VidPN path rotation use the same
    // values 1-4 (d3dukmdt.h), and the round trip through the angle gives IDENTITY for an unset path.
    pDescribeAllocation->Rotation =
        (D3DDDI_ROTATION)Bc250RotationValue(Bc250RotationAngle((ULONG)device->Rotation, TRUE));
    if (WddmFirstCalls(WddmOf(hAdapter), WddmDdiDescribeAllocation))
        GuardLog("wddm: DescribeAllocation %ux%u format %u refresh %u/%u rotation %u", pDescribeAllocation->Width,
                 pDescribeAllocation->Height, (ULONG)pDescribeAllocation->Format,pDescribeAllocation->RefreshRate.Numerator,
                 pDescribeAllocation->RefreshRate.Denominator, (ULONG)pDescribeAllocation->Rotation);
    return STATUS_SUCCESS;
}

#include "wddm_allocation_identity.inc"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)   // its only caller is the lab-only two-plane Check3 preflight (BD-223 Part Y)
#include "wddm_mpo_storage.inc"
#endif

static DXGKDDI_OPENALLOCATIONINFO Bc250WddmOpenAllocation;
static NTSTATUS Bc250WddmOpenAllocation(_In_ const HANDLE hDevice, _In_ const DXGKARG_OPENALLOCATION* pOpenAllocation)
{
    BC250_WDDM_OBJECT* parent = WddmObject(hDevice, BC250_WDDM_MAGIC_DEVICE);
    BC250_WDDM* wddm;
    LONG opens[BC250_GDI_SLOTS];        // this call's LB7A opens, added to StdAlloc.GdiOpened[*][0] only when it succeeds
    UINT i, slot;

    if (parent == NULL) return STATUS_INVALID_PARAMETER;
    wddm = (BC250_WDDM*)parent->Device->Wddm;
    RtlZeroMemory(opens, sizeof(opens));
    // Opened handles are carried back in Present entries. Historical GetHandleData
    // returned NULL for both CDD LB7A and user BC2A opens; this is not a proven
    // CDD-specific restriction. Acquire/Release now establishes backing identity;
    // unresolved opens retain CPU compatibility but fail GPU Present admission.
    for (i = 0; i < pOpenAllocation->NumAllocations; i++)
    {
        DXGK_OPENALLOCATIONINFO* info = &pOpenAllocation->pOpenAllocation[i];
        const BC250_WDDM_ALLOCATION_PRIVATE* private = (const BC250_WDDM_ALLOCATION_PRIVATE*)info->pPrivateDriverData;
        BC250_WDDM_OBJECT* opened = NULL;
        BOOLEAN admitted = FALSE;
        ULONG gdiType=0;
        BC250_GDI_ALLOCATION_POLICY policy;

        if (UmdBlobIsAlloc(info->pPrivateDriverData, info->PrivateDriverDataSize))
        {
            struct umd_alloc_view view;
            const int parsed = UmdBlobParseAlloc(info->pPrivateDriverData, info->PrivateDriverDataSize, &view);

            if (parsed == UMD_BLOB_OK)
            {
                admitted = TRUE;
                opened = WddmNewObject(parent->Device, BC250_WDDM_MAGIC_OPENED);
                if (opened != NULL)
                {
                    opened->UmdAlloc = TRUE;
                    opened->UmdBytes = view.bytes;
                    opened->UmdHeap = view.heap;
                    opened->UmdRequestedVa = view.requested_va;
                }
            }
            else if (wddm != NULL && Bc250LogFirst(InterlockedIncrement(&wddm->UmdOpenRefused), BC250_WDDM_LOG_CALLS))
                GuardLog("wddm: OpenAllocation [%u] of %u: umd blob refused, %s, private %u: call failed (invalid parameter)",
                         i, pOpenAllocation->NumAllocations, UmdBlobStatusText(parsed), info->PrivateDriverDataSize);
        }
        else
        {
            const int admission = Bc250Lb7aAdmit(info->pPrivateDriverData, info->PrivateDriverDataSize, 0, 0, 1,
                                                 &gdiType, &policy);
            slot = admission != BC250_LB7A_UNREAD ? Bc250GdiSlot(gdiType) : BC250_GDI_SLOTS - 1;
            if (admission == BC250_LB7A_ADMITTED)
            {
                admitted = TRUE;
                opened = WddmNewObject(parent->Device, BC250_WDDM_MAGIC_OPENED);
                if (opened != NULL) {
                    opened->Allocation = *private;
                    if (private->Version==BC250_WDDM_NV12_VERSION)
                        opened->Nv12=*(const BC250_WDDM_NV12_PRIVATE*)private;
                    opened->GdiType=gdiType;
                    opens[slot]++;
                }
            }
            else if (wddm != NULL && Bc250LogFirst(InterlockedIncrement(&wddm->StdAlloc.GdiOpened[slot][1]), BC250_WDDM_LOG_CALLS))
                GuardLog("wddm: OpenAllocation [%u] of %u: lb7a %s, slot %u, private %u: call failed (invalid parameter)",
                         i, pOpenAllocation->NumAllocations, admission == BC250_LB7A_UNREAD ? "unread" : "refused", slot,
                         info->PrivateDriverDataSize);
        }
        // DxgkDdiOpenAllocation: STATUS_SUCCESS promises a non-NULL hDeviceSpecificAllocation for every allocation
        // (ref/ddi-display/d3dkmddi.md, DxgkDdiOpenAllocation remarks), so no entry of a successful call is NULL.
        //   BD-205: a blob this driver does not admit fails the whole call with STATUS_INVALID_PARAMETER ("parameters
        // ... contained errors"). Before, it got a NULL handle in a call that succeeded (BD-060). dxgkrnl gives
        // OpenAllocation the private data of the CreateAllocation that made the allocation, and CreateAllocation
        // refuses every blob that is refused here: the same UmdBlobParseAlloc for BC2A, and for LB7A the same
        // Bc250Lb7aAdmit with a policy that the CPU hints cannot refuse (WddmGdiAllocationPolicy fails only for a
        // type above 4) and with the aperture offered. So a refusal here means private data that this driver did
        // not create. It is counted (UmdOpenRefused, StdAlloc.GdiOpened[*][1]) and logged, for the lab summary.
        //   An admitted blob whose object could not be allocated fails the whole call with STATUS_NO_MEMORY, a listed
        // return. In both failures the objects that this call already opened are freed first, and their handles
        // cleared: none was published yet. Their open counts are dropped with them.
        if (!admitted || opened == NULL)
        {
            UINT j;
            for (j = 0; j < i; j++)
            {
                WddmFreeObject(WddmObject(pOpenAllocation->pOpenAllocation[j].hDeviceSpecificAllocation,
                                          BC250_WDDM_MAGIC_OPENED));
                pOpenAllocation->pOpenAllocation[j].hDeviceSpecificAllocation = NULL;
            }
            info->hDeviceSpecificAllocation = NULL;
            if (!admitted) return STATUS_INVALID_PARAMETER;
            GuardLog("wddm: OpenAllocation [%u] of %u: no object for an admitted blob, call failed (no memory)",
                     i, pOpenAllocation->NumAllocations);
            return STATUS_NO_MEMORY;
        }
        if (opened != NULL) {
            opened->OwnerDevice = hDevice;
            WddmBindHandleIdentity(parent->Device,info,opened,pOpenAllocation->Flags.Value);
        }
        info->hDeviceSpecificAllocation = opened;
        if (parent->Device->Wddm != NULL &&
            (ULONG)((BC250_WDDM*)parent->Device->Wddm)->Calls[WddmDdiOpenAllocation] < BC250_WDDM_LOG_CALLS)
            GuardLog("wddm: OpenAllocation [%u] handle 0x%08X private %u bytes -> %p", i, (ULONG)info->hAllocation,
                     info->PrivateDriverDataSize, (void*)opened);
    }
    if (wddm != NULL)
        for (slot = 0; slot < BC250_GDI_SLOTS; slot++)
            if (opens[slot] != 0) InterlockedAdd(&wddm->StdAlloc.GdiOpened[slot][0], opens[slot]);
    if (WddmFirstCalls((BC250_WDDM*)parent->Device->Wddm, WddmDdiOpenAllocation))
        GuardLog("wddm: OpenAllocation %u allocations flags 0x%08X", pOpenAllocation->NumAllocations, pOpenAllocation->Flags.Value);
    return STATUS_SUCCESS;
}

static DXGKDDI_CLOSEALLOCATION Bc250WddmCloseAllocation;
static NTSTATUS Bc250WddmCloseAllocation(_In_ const HANDLE hDevice, _In_ const DXGKARG_CLOSEALLOCATION* pCloseAllocation)
{
    BC250_WDDM_OBJECT* parent = WddmObject(hDevice, BC250_WDDM_MAGIC_DEVICE);
    UINT i;

    if (parent == NULL) return STATUS_INVALID_PARAMETER;
    if (WddmFirstCalls((BC250_WDDM*)parent->Device->Wddm, WddmDdiCloseAllocation))
        GuardLog("wddm: CloseAllocation %u allocations", pCloseAllocation->NumAllocations);
    // pOpenHandleList carries what OpenAllocation handed out: our opened objects (BD-205: a successful open hands out
    // no NULL, but a NULL is still harmless here).
    // Looked up in the object index before being freed, as the blit does, never dereferenced as given.
    for (i = 0; i < pCloseAllocation->NumAllocations; i++)
        WddmFreeObject(WddmIndexedObject((BC250_WDDM*)parent->Device->Wddm, pCloseAllocation->pOpenHandleList[i], BC250_WDDM_MAGIC_OPENED));
    return STATUS_SUCCESS;
}

// ---- paging and submission: the DDIs that may not fail ------------------------------------------------------------

// Private header and DMA capacity must be accepted before logical PTE publication.
// PnP excludes StopDevice during this DDI. OS buffers and any internally captured
// graph arrays remain valid through this call; no graph pointer reaches hardware.
// Internal failures do not advance the published buffer.
static BOOLEAN WddmNativeAllocation(BC250_DEVICE* Device, BC250_WDDM_OBJECT* Context,
                                   const DXGKARG_BUILDPAGINGBUFFER* Build, BOOLEAN Fill)
{
    HANDLE handle=Fill ? Build->FillVirtual.hAllocation : Build->TransferVirtual.hAllocation;
    ULONGLONG offset=Fill ? Build->FillVirtual.AllocationOffsetInBytes : Build->TransferVirtual.AllocationOffsetInBytes;
    ULONGLONG bytes=Fill ? Build->FillVirtual.FillSizeInBytes : Build->TransferVirtual.TransferSizeInBytes;
    BC250_WDDM_OBJECT* allocation=WddmObject(handle,BC250_WDDM_MAGIC_ALLOCATION);
    ULONGLONG size;
    if(!Context || !Context->SystemContext || !Context->RootPhysical || Context->Device!=Device ||
       !Build->DmaBufferGpuVirtualAddress || Build->MultipassOffset>=0x40000000u ||
       !allocation || allocation->Device!=Device)return FALSE;
    // UmdVidMmBytes, not UmdBytes: VidMm fills a new allocation in one operation of its reported
    // DXGK_ALLOCATIONINFO::Size. Comparing against UmdBytes would reject every allocation that WddmCreateAdmit
    // grew to a multiple of 64 KiB onto the per-page fallback path (observed in PR #49 testing).
    size=allocation->UmdAlloc ? allocation->UmdVidMmBytes : allocation->Allocation.Size;
    if(!PagingRangeInAllocation(size,offset,bytes)) {
        BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
        if(wddm && InterlockedIncrement64(&wddm->PagingOutsideBound)<=4 && KeGetCurrentIrql()<=DISPATCH_LEVEL)
            GuardLog("wddm: virtual %s outside its bound: at %llu bytes %llu bound %llu, per-page path",
                     Fill?"fill":"transfer",offset,bytes,size);
        return FALSE;
    }
    return TRUE;
}

static NTSTATUS WddmPublishPagingRecordCore(_Inout_ BC250_DEVICE* Device,
                                        _Inout_ DXGKARG_BUILDPAGINGBUFFER* Build,
                                        ULONG Written, BOOLEAN Update, ULONG Start, ULONG Next,
                                        ULONGLONG CopySource, ULONGLONG CopyDestination, ULONG CopyCount,
                                        ULONGLONG FillPhysical, ULONGLONG FillBytes, ULONG FillPattern,
                                        const BC250_PAGING_COPY_SLICE* Transfer, const PAGING_GRAPH_BATCH* Graph)
{
    ULONG* record;
    ULONG recordKind, recordSize;
    NTSTATUS status;
    if (Build==NULL || Build->pDmaBuffer==NULL || Build->pDmaBufferPrivateData==NULL ||
        Written==0 || Written>Build->DmaSize/sizeof(ULONG)) return STATUS_INVALID_PARAMETER;
    // A graph describes the complete logical effect of this record. Do not mix
    // it with another commit whose later failure could leave a partial effect.
    if(Graph && (Update || CopyCount || FillBytes || Transfer ||
       Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT ||
       Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT2 ||
       Build->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT))return STATUS_INVALID_PARAMETER;
    record=(ULONG*)Build->pDmaBufferPrivateData;
    recordKind=Build->DmaBufferGpuVirtualAddress ? PAGING_PRIVATE_QUEUED_DIRECT_WHOLE : PAGING_PRIVATE_QUEUED_DIRECT;
    if (recordKind==PAGING_PRIVATE_QUEUED_DIRECT_WHOLE) {
        if (!PagingPrivateQueuedWholeHeader((unsigned*)record,Build->DmaBufferPrivateDataSize,
                Build->DmaBufferWriteOffset,Build->DmaBufferGpuVirtualAddress,Written*4u)) return STATUS_INVALID_PARAMETER;
    } else {
        if (!PagingPrivateQueuedHeader((unsigned*)record,Build->DmaBufferPrivateDataSize,
                Build->DmaBufferWriteOffset,Build->DmaBufferGpuVirtualAddress,Written*4u)) return STATUS_INVALID_PARAMETER;
    }
    recordSize=PagingPrivateQueuedSize(recordKind,Written*4u);
    if (Update) {
        if (Next<=Start) { record[0]=0; return STATUS_INVALID_PARAMETER; }
        status=VidMmCommitPagingUpdate(Device,&Build->UpdatePageTable,Start,Next-Start);
        if (!NT_SUCCESS(status)) { record[0]=0; return status; }
    }
    if (CopyCount!=0) {
        status=VidMmCommitPagingCopy(Device,CopySource,CopyDestination,CopyCount);
        if (!NT_SUCCESS(status)) { record[0]=0; return status; }
    }
    if (FillBytes) {
        status=VidMmCommitPagingFill(Device,FillPhysical,FillBytes,FillPattern);
        if (!NT_SUCCESS(status)) { record[0]=0; return status; }
    }
    if (Transfer) {
        status=VidMmCommitPagingTransfer(Device,Transfer);
        if (!NT_SUCCESS(status)) { record[0]=0;return status; }
    }
    if (Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT ||
        Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT2 ||
        Build->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT) {
        status=VidMmCommitPagingAperture(Device,Build,Start,Next);
        if (!NT_SUCCESS(status)) {record[0]=0;return status;}
    }
    if(Graph) {
        status=VidMmCommitPagingGraph(Device,Graph);
        if(!NT_SUCCESS(status)){record[0]=0;return status;}
    }
    RtlCopyMemory(Build->pDmaBuffer,(PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Written*4u);
    Build->pDmaBufferPrivateData=(PUCHAR)record+recordSize;
    Build->DmaBufferPrivateDataSize-=recordSize;
    if (Build->DmaBufferPrivateDataSize>=sizeof(ULONG)) *(ULONG*)Build->pDmaBufferPrivateData=0;
    Build->pDmaBuffer=(PUCHAR)Build->pDmaBuffer+Written*4u;
    Build->DmaSize-=Written*4u;
    return STATUS_SUCCESS;
}

static NTSTATUS WddmPublishPagingRecordFull(_Inout_ BC250_DEVICE* Device, DXGKARG_BUILDPAGINGBUFFER* Build,
    ULONG Written, BOOLEAN Update, ULONG Start, ULONG Next,
    ULONGLONG CopySource, ULONGLONG CopyDestination, ULONG CopyCount,
    ULONGLONG FillPhysical, ULONGLONG FillBytes, ULONG FillPattern)
{
    return WddmPublishPagingRecordCore(Device,Build,Written,Update,Start,Next,CopySource,CopyDestination,
        CopyCount,FillPhysical,FillBytes,FillPattern,NULL,NULL);
}

static NTSTATUS WddmPublishPagingRecordEx(_Inout_ BC250_DEVICE* Device, _Inout_ DXGKARG_BUILDPAGINGBUFFER* Build,
                                        ULONG Written, BOOLEAN Update, ULONG Start, ULONG Next,
                                        ULONGLONG CopySource, ULONGLONG CopyDestination, ULONG CopyCount)
{
    return WddmPublishPagingRecordFull(Device,Build,Written,Update,Start,Next,
        CopySource,CopyDestination,CopyCount,0,0,0);
}

static NTSTATUS WddmPublishPagingRecord(_Inout_ BC250_DEVICE* Device, _Inout_ DXGKARG_BUILDPAGINGBUFFER* Build,
                                        ULONG Written, BOOLEAN Update, ULONG Start, ULONG Next)
{
    return WddmPublishPagingRecordEx(Device,Build,Written,Update,Start,Next,0,0,0);
}


// One complete range per native record. MultipassOffset counts ranges, while
// the caller-owned write offset is restored before returning to dxgkrnl.
static NTSTATUS WddmBuildNativePagingCopies(BC250_DEVICE* Device, ULONGLONG Root,
    DXGKARG_BUILDPAGINGBUFFER* Build)
{
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    BOOLEAN tracked=VidMmPagingRootTracked(Device,Root);
    NTSTATUS status=STATUS_SUCCESS;
    if(!Root || !Build->DmaBufferGpuVirtualAddress || !Build->pDmaBuffer ||
       Build->MultipassOffset>Build->CopyPageTableEntries.NumRanges ||
       (Build->CopyPageTableEntries.NumRanges && !Build->CopyPageTableEntries.pRanges))
        return STATUS_INVALID_PARAMETER;
    while(Build->MultipassOffset<Build->CopyPageTableEntries.NumRanges) {
        const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* range=&Build->CopyPageTableEntries.pRanges[Build->MultipassOffset];
        PAGING_NATIVE_RESULT built;
        ULONGLONG source,destination,srcTable=0,dstTable=0,srcOffset,dstOffset;
        BOOLEAN sourceSystem=FALSE,destinationSystem=FALSE;
        ULONG slots=1u,tableEntries,hwEntries;
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        if(!range->NumPageTableEntries || range->SrcStartPteIndex>=512 || range->DstStartPteIndex>=512 ||
           range->NumPageTableEntries>512-range->SrcStartPteIndex ||
           range->NumPageTableEntries>512-range->DstStartPteIndex ||
           ((range->SrcPageTableAddress|range->DstPageTableAddress)&65535ull) ||
           range->SrcPageTableAddress>0xffffffffffffull-4095 ||
           range->DstPageTableAddress>0xffffffffffffull-4095) {
            status=STATUS_INVALID_PARAMETER;break;
        }
        if(!record || Build->DmaBufferPrivateDataSize<PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        record[0]=0;
        // Translation is used for the pinned construction mirror and, when 64 KiB host pages are enabled,
        // to detect 64 KiB leaf tables (16 hardware slots per logical entry). Untracked privileged tables
        // need no CPU walk when 64 KiB host pages are off.
        if(tracked) {
            if(!VidMmTranslatePaging(Device,Root,range->SrcPageTableAddress,&srcTable,&sourceSystem) ||
               !VidMmTranslatePaging(Device,Root,range->DstPageTableAddress,&dstTable,&destinationSystem) ||
               sourceSystem || destinationSystem ||
               !VidMmCopyPageTableSlots(Device,srcTable,dstTable,&slots)) {
                status=STATUS_INVALID_PARAMETER;break;
            }
        } else if(Device->SystemPages64K &&
                  VidMmTranslate(Device,Root,range->SrcPageTableAddress,&srcTable,&sourceSystem) &&
                  VidMmTranslate(Device,Root,range->DstPageTableAddress,&dstTable,&destinationSystem) &&
                  !sourceSystem && !destinationSystem) {
            if(!VidMmCopyPageTableSlots(Device,srcTable,dstTable,&slots)) {
                status=STATUS_INVALID_PARAMETER;break;
            }
        }
        tableEntries=512u/slots;
        if(range->SrcStartPteIndex>=tableEntries || range->DstStartPteIndex>=tableEntries ||
           range->NumPageTableEntries>tableEntries-range->SrcStartPteIndex ||
           range->NumPageTableEntries>tableEntries-range->DstStartPteIndex) {
            status=STATUS_INVALID_PARAMETER;break;
        }
        hwEntries=range->NumPageTableEntries*slots;
        srcOffset=(ULONGLONG)range->SrcStartPteIndex*slots*8u;
        dstOffset=(ULONGLONG)range->DstStartPteIndex*slots*8u;
        source=range->SrcPageTableAddress+srcOffset;
        destination=range->DstPageTableAddress+dstOffset;
        status=GfxPagingBuildVirtualPtes(Device,source,destination,hwEntries,
            Build->pDmaBuffer,Build->DmaBufferGpuVirtualAddress,Build->DmaBufferWriteOffset,Build->DmaSize,&built);
        if(!NT_SUCCESS(status))break;
        if(!PagingPrivateQueuedNativeHeader((unsigned*)record,Build->DmaBufferPrivateDataSize,
            Build->DmaBufferWriteOffset,Build->DmaBufferGpuVirtualAddress,built.Bytes,Root,
            built.IbOffset,built.IbDwords,built.CsaOffset)) {status=STATUS_INVALID_PARAMETER;break;}
        if(tracked) {
            status=VidMmCommitPagingCopy(Device,srcTable+srcOffset,dstTable+dstOffset,hwEntries);
            if(!NT_SUCCESS(status)){record[0]=0;break;}
        }
        Build->pDmaBuffer=(UCHAR*)Build->pDmaBuffer+built.Bytes;Build->DmaSize-=built.Bytes;
        Build->pDmaBufferPrivateData=(UCHAR*)record+PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES;
        Build->DmaBufferPrivateDataSize-=PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES;
        if(Build->DmaBufferPrivateDataSize>=sizeof(ULONG))*(ULONG*)Build->pDmaBufferPrivateData=0;
        Build->MultipassOffset++;Build->DmaBufferWriteOffset+=built.Bytes;
        if(Device->Wddm)InterlockedIncrement64(&((BC250_WDDM*)Device->Wddm)->PagingNativePtes);
    }
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

// MultipassOffset counts whole ranges, each at most one advertised 4 KiB table.
// Publish each accepted range before resolving the next: later ranges may depend
// on earlier logical copies, even before the GPU executes the buffer.
static NTSTATUS WddmBuildPagingCopies(_Inout_ BC250_DEVICE* Device, ULONGLONG Root,
                                     _Inout_ DXGKARG_BUILDPAGINGBUFFER* Build)
{
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    NTSTATUS status=STATUS_SUCCESS;
    if (Build->MultipassOffset>Build->CopyPageTableEntries.NumRanges ||
        (Build->CopyPageTableEntries.NumRanges && !Build->CopyPageTableEntries.pRanges))
        return STATUS_INVALID_PARAMETER;
    while (Build->MultipassOffset<Build->CopyPageTableEntries.NumRanges) {
        const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* range=
            &Build->CopyPageTableEntries.pRanges[Build->MultipassOffset];
        ULONG written=0,freeBytes=Build->DmaSize,copySlots=1u;
        ULONGLONG source=0,destination=0;
        BC250_WDDM_PAGING_UNSUPPORTED unsupported;
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        record[0]=0;
        if (freeBytes>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            freeBytes=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        status=GfxPagingBuildCopyRange(Device,Root,range,(PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,
            Build->DmaBufferWriteOffset,freeBytes,&written,&source,&destination,&unsupported);
        if (!NT_SUCCESS(status)) break;
        if (!VidMmCopyPageTableSlots(Device,source & ~(ULONGLONG)(PAGE_SIZE-1),
                destination & ~(ULONGLONG)(PAGE_SIZE-1),&copySlots)) {
            status=STATUS_INVALID_PARAMETER;break;
        }
        status=WddmPublishPagingRecordEx(Device,Build,written,FALSE,0,0,
            source,destination,range->NumPageTableEntries*copySlots);
        if (!NT_SUCCESS(status)) break;
        Build->MultipassOffset++;
        Build->DmaBufferWriteOffset+=written*4u;
    }
    // The OS owns the input offset. Only pointers, remaining sizes and progress
    // are outputs; the local offset above accounts for every range in this call.
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

// UINT token counts page slices, not bytes. The first/last slices may be
// partial; this preserves unaligned DWORD fills and progress beyond 4 GiB.
static NTSTATUS WddmBuildPhysicalFill(BC250_DEVICE* Device, DXGKARG_BUILDPAGINGBUFFER* Build,
                                     ULONGLONG* Moved)
{
    BC250_PAGING_ENDPOINT destination;
    ULONGLONG bytes=Build->Fill.FillSize,start,next;
    ULONG token=Build->MultipassOffset,written=0,capacity;
    unsigned nextToken;
    ULONG* record;
    NTSTATUS status;
    *Moved=0;
    if (!WddmLocalPagingEndpoint(Device,Build->Fill.Destination.SegmentId,
        (ULONGLONG)Build->Fill.Destination.SegmentAddress.QuadPart,0,bytes,&destination) ||
        ((destination.Address | bytes)&3)!=0 || !Build->pDmaBuffer) return STATUS_INVALID_PARAMETER;
    if (destination.Aperture && !VidMmApertureRangeValid(Device,destination.Address,bytes)) return STATUS_INVALID_PARAMETER;
    if (!PagingStreamTokenDecode(TRUE,0,destination.Address,bytes,token,&start))
        return STATUS_INVALID_PARAMETER;
    if (start==bytes) return STATUS_SUCCESS;
    if (!Build->pDmaBufferPrivateData || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    record=(ULONG*)Build->pDmaBufferPrivateData;record[0]=0;
    capacity=Build->DmaSize;
    if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
        capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
    status=GfxPagingBuildPhysical(Device,NULL,&destination,TRUE,bytes,Build->Fill.FillPattern,
        (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,
        start,&written,&next);
    if (status!=STATUS_SUCCESS && status!=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) return status;
    if (!PagingStreamTokenEncode(TRUE,0,destination.Address,bytes,next,&nextToken))
        return STATUS_INVALID_PARAMETER;
    if (written) {
        ULONGLONG physical=0,fillBytes=0;
        NTSTATUS publish;
        if (Build->Fill.Destination.SegmentId==BC250_WDDM_SEGMENT_TABLES) {
            ULONGLONG offset=destination.Address-Device->VramMcBase+start;
            physical=(ULONGLONG)Device->VramPhysical.QuadPart;
            if (offset>MAXULONGLONG-physical) return STATUS_INVALID_PARAMETER;
            physical+=offset;fillBytes=next-start;
        }
        publish=WddmPublishPagingRecordFull(Device,Build,written,FALSE,0,0,0,0,0,
            physical,fillBytes,Build->Fill.FillPattern);
        if (!NT_SUCCESS(publish)) return publish;
    }
    Build->MultipassOffset=nextToken;
    *Moved=next-start;
    return status;
}

// Stateless classification, not a retained PFN capture. Prove that the
// operation touches data backing and that copy endpoints have disjoint physical
// bounds. Table copies, aliases and unknown allocations keep their current path.
static BOOLEAN WddmNativeDataBounds(BC250_DEVICE* Device, ULONGLONG Root,
    ULONGLONG Va, ULONGLONG Bytes, BOOLEAN Write, ULONGLONG* Low, ULONGLONG* High)
{
    ULONGLONG app,length,table,tableLength,base,end,done=0;
    *Low=MAXULONGLONG;*High=0;
    if(!Bytes || Va>MAXULONGLONG-Bytes ||
       !WddmMemoryLayout(Device,&app,&length,&table,&tableLength))return FALSE;
    base=(ULONGLONG)Device->VramPhysical.QuadPart;
    if(base>MAXULONGLONG-Device->VramLength)return FALSE;
    end=base+Device->VramLength;
    while(done<Bytes) {
        ULONGLONG pa,span,next;BOOLEAN system;
        if(!VidMmTranslatePagingAccessSpan(Device,Root,Va+done,Bytes-done,Write,&pa,&system,&span) ||
           !span || span>Bytes-done || pa>MAXULONGLONG-span)return FALSE;
        next=pa+span;
        if(system) {if(pa<end && base<next)return FALSE;}
        else if(pa<base+app || pa-base-app>=length || span>length-(pa-base-app))return FALSE;
        if(pa<*Low)*Low=pa;if(next>*High)*High=next;
        done+=span;
    }
    return TRUE;
}

// Coarse physical bounds include holes between fragmented pages. When a DMA
// span intersects those bounds, inspect actual backing before calling it an
// alias. This bounded-memory walk never allocates or retains a PFN capture.
static BOOLEAN WddmNativeRangeDisjoint(BC250_DEVICE* Device, ULONGLONG Root, ULONGLONG Va,
    ULONGLONG Bytes, ULONGLONG Low, ULONGLONG High)
{
    ULONGLONG done=0;
    while(done<Bytes) {
        ULONGLONG pa,span;BOOLEAN system;
        if(!VidMmTranslatePagingAccessSpan(Device,Root,Va+done,Bytes-done,FALSE,&pa,&system,&span) ||
           !span || span>Bytes-done || pa>MAXULONGLONG-span || (pa<High && Low<pa+span))return FALSE;
        done+=span;
    }
    return TRUE;
}

// The CPU writes OS-owned DMA storage. Prove the captured GPU root names the
// same bytes on every page and permits the embedded CSA write. Do not create
// another CPU mapping or infer cache coherence from matching physical addresses.
static BOOLEAN WddmNativeDmaMapping(BC250_DEVICE* Device, ULONGLONG Root, DXGKARG_BUILDPAGINGBUFFER* Build,
    const PAGING_NATIVE_RESULT* Built, BOOLEAN Fill, ULONGLONG SrcLow, ULONGLONG SrcHigh,
    ULONGLONG DstLow, ULONGLONG DstHigh, ULONG* GapProofs)
{
    ULONGLONG va=Build->DmaBufferGpuVirtualAddress+Build->DmaBufferWriteOffset;
    ULONGLONG destination=Fill?Build->FillVirtual.DestinationVirtualAddress:Build->TransferVirtual.DestinationVirtualAddress;
    ULONGLONG total=Fill?Build->FillVirtual.FillSizeInBytes:Build->TransferVirtual.TransferSizeInBytes;
    ULONG done=0;
    *GapProofs=0;
    while(done<Built->Bytes) {
        ULONGLONG pa,end;BOOLEAN system;
        ULONG count=PAGE_SIZE-(ULONG)((va+done)&(PAGE_SIZE-1));
        if(count>Built->Bytes-done)count=Built->Bytes-done;
        if(!VidMmTranslatePagingAccess(Device,Root,va+done,FALSE,&pa,&system) ||
           pa!=(ULONGLONG)MmGetPhysicalAddress((UCHAR*)Build->pDmaBuffer+done).QuadPart ||
           pa>MAXULONGLONG-count)return FALSE;
        end=pa+count;
        // Data must not overwrite its commands/CSA, or source bytes become CSA.
        if(pa<DstHigh && DstLow<end) {
            if(!WddmNativeRangeDisjoint(Device,Root,destination,total,pa,end))return FALSE;
            ++*GapProofs;
        }
        if(!Fill && pa<SrcHigh && SrcLow<end) {
            if(!WddmNativeRangeDisjoint(Device,Root,Build->TransferVirtual.SourceVirtualAddress,total,pa,end))return FALSE;
            ++*GapProofs;
        }
        done+=count;
    }
    {
        ULONGLONG pa;BOOLEAN system;
        return VidMmTranslatePagingAccess(Device,Root,va+Built->CsaOffset,TRUE,&pa,&system);
    }
}

static NTSTATUS WddmBuildNativeVirtual(BC250_DEVICE* Device, ULONGLONG Root,
    BOOLEAN Fill, DXGKARG_BUILDPAGINGBUFFER* Build, ULONGLONG* Moved)
{
    ULONGLONG source=Fill?0:Build->TransferVirtual.SourceVirtualAddress;
    ULONGLONG destination=Fill?Build->FillVirtual.DestinationVirtualAddress:Build->TransferVirtual.DestinationVirtualAddress;
    ULONGLONG total=Fill?Build->FillVirtual.FillSizeInBytes:Build->TransferVirtual.TransferSizeInBytes;
    ULONGLONG srcLow=0,srcHigh=0,dstLow,dstHigh;
    PAGING_NATIVE_RESULT built;
    ULONG gapProofs;
    NTSTATUS status;
    *Moved=0;
    if(!Device || !Bc250NativeVirtualAllowed(Device->DmaRemappingActive ? 1 : 0))return STATUS_NOT_SUPPORTED;
    if(!Root || !Build->DmaBufferGpuVirtualAddress ||
       !WddmNativeDataBounds(Device,Root,destination,total,TRUE,&dstLow,&dstHigh) ||
       (!Fill && (!WddmNativeDataBounds(Device,Root,source,total,FALSE,&srcLow,&srcHigh) ||
                 (srcLow<dstHigh && dstLow<srcHigh))))return STATUS_NOT_SUPPORTED;
    if(!Build->pDmaBufferPrivateData || Build->DmaBufferPrivateDataSize<PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    status=GfxPagingBuildNative(Device,Fill,source,destination,total,Fill?Build->FillVirtual.FillPattern:0,
        Build->pDmaBuffer,Build->DmaBufferGpuVirtualAddress,Build->DmaBufferWriteOffset,
        Build->DmaSize,Build->MultipassOffset,&built);
    if(status!=STATUS_SUCCESS && status!=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)return status;
    if(!built.Bytes)return status;
    if(!WddmNativeDmaMapping(Device,Root,Build,&built,Fill,srcLow,srcHigh,dstLow,dstHigh,&gapProofs))return STATUS_NOT_SUPPORTED;
    if(!PagingPrivateQueuedNativeHeader((unsigned*)Build->pDmaBufferPrivateData,Build->DmaBufferPrivateDataSize,
        Build->DmaBufferWriteOffset,Build->DmaBufferGpuVirtualAddress,built.Bytes,Root,
        built.IbOffset,built.IbDwords,built.CsaOffset))return STATUS_INVALID_PARAMETER;
    Build->pDmaBuffer=(UCHAR*)Build->pDmaBuffer+built.Bytes;Build->DmaSize-=built.Bytes;
    Build->pDmaBufferPrivateData=(UCHAR*)Build->pDmaBufferPrivateData+PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES;
    Build->DmaBufferPrivateDataSize-=PAGING_PRIVATE_NATIVE_BYTES+PAGING_PRIVATE_JOB_BYTES;
    if(Build->DmaBufferPrivateDataSize>=sizeof(ULONG))*(ULONG*)Build->pDmaBufferPrivateData=0;
    Build->MultipassOffset=built.NextToken;*Moved=built.Moved;
    if(Device->Wddm) {
        BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
        InterlockedIncrement64(Fill?&wddm->PagingNativeFills:&wddm->PagingNativeTransfers);
        InterlockedAdd64(&wddm->PagingNativeBytes,(LONG64)built.Moved);
        InterlockedAdd64(&wddm->PagingDmaGapProofs,(LONG64)gapProofs);
    }
    return status;
}

static NTSTATUS WddmBuildVirtualFill(BC250_DEVICE* Device, ULONGLONG Root,
    DXGKARG_BUILDPAGINGBUFFER* Build, ULONGLONG* Moved)
{
    ULONGLONG bytes=Build->FillVirtual.FillSizeInBytes,va=Build->FillVirtual.DestinationVirtualAddress;
    ULONGLONG app,appLength,table,tableLength,tablePhysical,progress;
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    NTSTATUS status=STATUS_SUCCESS;
    *Moved=0;
    // Slice tokens preserve full64-bit byte progress without per-request storage.
    if (!Root || !Build->pDmaBuffer || !PagingStreamTokenDecode(TRUE,0,va,bytes,Build->MultipassOffset,&progress) ||
        !WddmMemoryLayout(Device,&app,&appLength,&table,&tableLength) ||
        table>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart) return STATUS_INVALID_PARAMETER;
    tablePhysical=(ULONGLONG)Device->VramPhysical.QuadPart+table;
    while (progress<bytes) {
        ULONGLONG address=va+progress,physical;
        ULONG count=(ULONG)(PAGE_SIZE-(address&(PAGE_SIZE-1))),written=0,capacity=Build->DmaSize;
        unsigned nextToken;
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        BOOLEAN system;
        if (count>bytes-progress) count=(ULONG)(bytes-progress);
        if (!PagingStreamTokenEncode(TRUE,0,va,bytes,progress+count,&nextToken)) {
            status=STATUS_INVALID_PARAMETER;break;
        }
        if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        record[0]=0;
        if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        status=GfxPagingBuildFillPage(Device,Root,address,count,Build->FillVirtual.FillPattern,
            (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,
            &written,&physical,&system);
        if (!NT_SUCCESS(status)) break;
        // Match the captured physical identity, never translate this VA again
        // after committing an earlier slice that could modify its mapping.
        {
            ULONGLONG fillBytes=0;
            if (!system && physical>=tablePhysical && physical-tablePhysical<tableLength) {
                if (count>tableLength-(physical-tablePhysical)) {status=STATUS_INVALID_PARAMETER;break;}
                fillBytes=count;
            }
            status=WddmPublishPagingRecordFull(Device,Build,written,FALSE,0,0,0,0,0,
                physical,fillBytes,Build->FillVirtual.FillPattern);
        }
        if (!NT_SUCCESS(status)) break;
        progress+=count;Build->MultipassOffset=nextToken;*Moved+=count;
        Build->DmaBufferWriteOffset+=written*4u;
    }
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

// Both endpoints use the paging process root: SourcePageTableVaInTransfer is
// not advertised. Commit each accepted slice before translating the next one.
static NTSTATUS WddmBuildVirtualTransfer(BC250_DEVICE* Device, ULONGLONG Root,
    DXGKARG_BUILDPAGINGBUFFER* Build, ULONGLONG* Moved)
{
    ULONGLONG bytes=Build->TransferVirtual.TransferSizeInBytes;
    ULONGLONG src=Build->TransferVirtual.SourceVirtualAddress,dst=Build->TransferVirtual.DestinationVirtualAddress;
    ULONGLONG app,appLength,table,tableLength,tablePhysical,progress;
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    BOOLEAN graphResume=(BOOLEAN)((Build->MultipassOffset&PAGING_PERMUTATION_RESUME)!=0);
    NTSTATUS status=STATUS_SUCCESS;
    *Moved=0;
    if (!Root || !Build->pDmaBuffer || !PagingStreamTokenDecode(FALSE,src,dst,bytes,graphResume?0:Build->MultipassOffset,&progress) ||
        !WddmMemoryLayout(Device,&app,&appLength,&table,&tableLength) ||
        table>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart) return STATUS_INVALID_PARAMETER;
    // Capture every system-page dependency before publishing a virtual prefix.
    // Local/mixed endpoints keep the table-shadow-aware path below; general
    // cross-page aliases in that path remain separate work.
    if(bytes>PAGE_SIZE && (src&(PAGE_SIZE-1))==(dst&(PAGE_SIZE-1))) {
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        ULONG capacity=Build->DmaSize,written=0;
        unsigned next=Build->MultipassOffset;
        if(progress==bytes)return STATUS_SUCCESS;
        if(!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES)
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        if(capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        status=GfxPagingBuildVirtualPageGraph(Device,Root,src,dst,bytes,
            (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,originalOffset,capacity,
            PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,Build->DmaBufferGpuVirtualAddress),
            Build->MultipassOffset,&written,&next);
        if(status!=STATUS_NOT_SUPPORTED) {
            if(status!=STATUS_SUCCESS && status!=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)return status;
            if(written) {
                NTSTATUS publish=WddmPublishPagingRecord(Device,Build,written,FALSE,0,0);
                if(!NT_SUCCESS(publish))return publish;
            }
            Build->MultipassOffset=next;*Moved=status==STATUS_SUCCESS?bytes:0;
            return status;
        }
        status=STATUS_SUCCESS;
    }
    if(graphResume)return STATUS_INVALID_PARAMETER;
    tablePhysical=(ULONGLONG)Device->VramPhysical.QuadPart+table;
    while (progress<bytes) {
        ULONG count=(ULONG)(PAGE_SIZE-((src+progress)&(PAGE_SIZE-1)));
        ULONG destinationRoom=(ULONG)(PAGE_SIZE-((dst+progress)&(PAGE_SIZE-1)));
        ULONG written=0,capacity=Build->DmaSize;
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        BC250_PAGING_COPY_SLICE slice;
        const BC250_PAGING_COPY_SLICE* commit=NULL;
        unsigned nextToken;
        if (count>destinationRoom) count=destinationRoom;
        if (count>bytes-progress) count=(ULONG)(bytes-progress);
        if (!PagingStreamTokenEncode(FALSE,src,dst,bytes,progress+count,&nextToken)) {
            status=STATUS_INVALID_PARAMETER;break;
        }
        if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        record[0]=0;
        if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        // Per-slice aliases stage. Arbitrary cross-page physical alias dependencies
        // are still unresolved; VA ordering alone cannot establish physical order.
        status=GfxPagingBuildVirtualCopyPage(Device,Root,src+progress,dst+progress,count,FALSE,
            (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,&written,&slice);
        if (!NT_SUCCESS(status)) break;
        if (!slice.DestinationSystem && slice.DestinationPhysical>=tablePhysical &&
            slice.DestinationPhysical-tablePhysical<tableLength) {
            if (count>tableLength-(slice.DestinationPhysical-tablePhysical)) {
                status=STATUS_INVALID_PARAMETER;break;
            }
            commit=&slice;
        }
        status=WddmPublishPagingRecordCore(Device,Build,written,FALSE,0,0,0,0,0,0,0,0,commit,NULL);
        if (!NT_SUCCESS(status)) break;
        progress+=count;Build->MultipassOffset=nextToken;*Moved+=count;
        Build->DmaBufferWriteOffset+=written*4u;
    }
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

// The outer paging DDI owns PagingBuildLock. A retained plan outlives individual
// buffers, but hardware sees only copied command bytes, never the plan pointers.
static NTSTATUS WddmBuildCapturedVirtualTransfer(BC250_DEVICE* Device,ULONGLONG Root,
    PAGING_CAPTURE_OWNER* Owner,DXGKARG_BUILDPAGINGBUFFER* Build,ULONGLONG* Moved)
{
    PAGING_GRAPH_CAPTURE* capture;
    ULONGLONG src=Build->TransferVirtual.SourceVirtualAddress,dst=Build->TransferVirtual.DestinationVirtualAddress;
    ULONGLONG bytes=Build->TransferVirtual.TransferSizeInBytes;
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    NTSTATUS status=STATUS_SUCCESS;
    *Moved=0;
    if(!Root || !Owner || !Build->pDmaBuffer)return STATUS_INVALID_PARAMETER;
    // A transfer wholly inside matching page offsets has no cross-page dependency.
    if((src&4095)==(dst&4095) && bytes<=PAGE_SIZE-(src&4095))return WddmBuildVirtualTransfer(Device,Root,Build,Moved);
    if(Build->MultipassOffset==PAGING_CAPTURE_COMPLETE)return STATUS_SUCCESS;
    if(!Build->MultipassOffset) {
        SIZE_T needed;
        void* storage;
        // No command can be accepted with zero output capacity. Ask for a fresh
        // OS buffer before retaining identities or acquiring capture storage.
        if(!Build->DmaSize || !Build->pDmaBufferPrivateData ||
           !PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        needed=GfxPagingCaptureStorageSize(src,dst,bytes);
        storage=PagingCaptureStorage(Owner,(ULONGLONG)needed);
        if(storage)
            status=GfxPagingCaptureVirtualGraphInPlace(Device,Root,src,dst,bytes,
                PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,Build->DmaBufferGpuVirtualAddress),
                storage,needed,&capture);
        else
            // Oversized/exhausted arena fallback remains explicit. Independent
            // multipass plans may share available reservation spans.
            status=GfxPagingCaptureVirtualGraph(Device,Root,src,dst,bytes,
                PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,Build->DmaBufferGpuVirtualAddress),
                &capture);
        if(!NT_SUCCESS(status))return status;
        capture->Owner.ReservationBytes=storage?((ULONGLONG)needed+7)&~7ull:0;
        capture->Owner.Allocation=Build->TransferVirtual.hAllocation;
        capture->Owner.AllocationOffset=Build->TransferVirtual.AllocationOffsetInBytes;
        if(!PagingCaptureAttach(Owner,&capture->Owner)) {
            if(!capture->Owner.ReservationBytes)ExFreePoolWithTag(capture,capture->Owner.PoolTag);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if(Device->Wddm) {
            BC250_WDDM* wddm=(BC250_WDDM*)Device->Wddm;
            // PagingBuildLock serializes writers; atomic publication allows a
            // concurrent summary read. Each maximum is per context, not a sum.
            if((LONGLONG)Owner->PeakPlans>wddm->CaptureContextPeakPlans)
                InterlockedAdd64(&wddm->CaptureContextPeakPlans,
                    (LONGLONG)Owner->PeakPlans-wddm->CaptureContextPeakPlans);
            if((LONGLONG)Owner->PeakReservedBytes>wddm->CaptureContextPeakReservedBytes)
                InterlockedAdd64(&wddm->CaptureContextPeakReservedBytes,
                    (LONGLONG)Owner->PeakReservedBytes-wddm->CaptureContextPeakReservedBytes);
        }
        if(capture->Owner.ReservationBytes) {
            if(Owner->ReservedCaptures<4)
                GuardLog("wddm: capture reserved token 0x%X bytes %llu pages %u identities %u linear %u",
                    capture->Owner.Token,bytes,capture->PageCount,capture->Identities,capture->Linear);
            if(Owner->ReservedCaptures!=MAXULONG)Owner->ReservedCaptures++;
            if(Device->Wddm)InterlockedIncrement64(&((BC250_WDDM*)Device->Wddm)->CaptureReservedTotal);
        } else {
            if(Owner->HeapCaptures<4)
                GuardLog("wddm: capture heap token 0x%X bytes %llu pages %u identities %u linear %u",
                    capture->Owner.Token,bytes,capture->PageCount,capture->Identities,capture->Linear);
            if(Owner->HeapCaptures!=MAXULONG)Owner->HeapCaptures++;
            if(Device->Wddm)InterlockedIncrement64(&((BC250_WDDM*)Device->Wddm)->CaptureHeapTotal);
        }
        Build->MultipassOffset=capture->Owner.Token;
    } else {
        capture=(PAGING_GRAPH_CAPTURE*)PagingCaptureFind(Owner,Build->MultipassOffset);
        if(!capture || capture->Owner.Root!=Root || capture->Owner.Source!=src || capture->Owner.Destination!=dst ||
           capture->Owner.Bytes!=bytes || capture->Owner.Allocation!=Build->TransferVirtual.hAllocation ||
           capture->Owner.AllocationOffset!=Build->TransferVirtual.AllocationOffsetInBytes)return STATUS_INVALID_PARAMETER;
    }
    if(capture->Linear) {
        ULONGLONG app,appLength,table,tableLength,tablePhysical;
        if(!WddmMemoryLayout(Device,&app,&appLength,&table,&tableLength) ||
           table>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart)return STATUS_INVALID_PARAMETER;
        tablePhysical=(ULONGLONG)Device->VramPhysical.QuadPart+table;
        while(capture->Progress<bytes) {
            ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
            ULONG capacity=Build->DmaSize,written=0;ULONGLONG next;
            BC250_PAGING_COPY_SLICE slice;const BC250_PAGING_COPY_SLICE* commit=NULL;
            if(!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES){status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;}
            if(capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
            record[0]=0;
            status=GfxPagingEmitCapturedLinear(Device,capture,(PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,
                Build->DmaBufferWriteOffset,capacity,&written,&slice,&next);
            if(!NT_SUCCESS(status))break;
            if(!slice.DestinationSystem && slice.DestinationPhysical>=tablePhysical && slice.DestinationPhysical-tablePhysical<tableLength) {
                if(slice.Bytes>tableLength-(slice.DestinationPhysical-tablePhysical)){status=STATUS_INVALID_PARAMETER;break;}
                commit=&slice;
            }
            status=WddmPublishPagingRecordCore(Device,Build,written,FALSE,0,0,0,0,0,0,0,0,commit,NULL);
            if(!NT_SUCCESS(status))break;
            capture->Progress=next;Build->DmaBufferWriteOffset+=written*4u;
        }
    }
    while(!capture->Linear && capture->Owner.Band<capture->BandCount) {
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        ULONG capacity=Build->DmaSize,written=0;
        PAGING_GRAPH_BATCH batch;unsigned nextBand,nextAction;
        if(!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        if(capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        record[0]=0;
        status=GfxPagingEmitCapturedGraph(Device,capture,capture->Owner.Band,capture->Owner.Action,
            (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,
            PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,Build->DmaBufferGpuVirtualAddress),
            &written,&batch,&nextBand,&nextAction);
        if(!NT_SUCCESS(status))break;
        if(written) {
            status=WddmPublishPagingRecordCore(Device,Build,written,FALSE,0,0,0,0,0,0,0,0,NULL,&batch);
            if(!NT_SUCCESS(status))break;
        }
        // Only an accepted exact batch advances the retained cursor. Keep filling
        // available capacity across band boundaries instead of forcing a retry.
        capture->Owner.Band=nextBand;capture->Owner.Action=nextAction;
        Build->DmaBufferWriteOffset+=written*4u;
    }
    if(NT_SUCCESS(status) && (capture->Linear?capture->Progress==bytes:capture->Owner.Band==capture->BandCount)) {
        PAGING_CAPTURE* finished=PagingCaptureDetach(Owner,capture->Owner.Token);
        *Moved=bytes;Build->MultipassOffset=PAGING_CAPTURE_COMPLETE;
        if(!finished->ReservationBytes)ExFreePoolWithTag(finished,finished->PoolTag);
    }
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

static NTSTATUS WddmBuildAperture(BC250_DEVICE* Device, DXGKARG_BUILDPAGINGBUFFER* Build, BOOLEAN Unmap)
{
    BC250_PAGING_APERTURE_OP operation;
    ULONG written=0,next=Build->MultipassOffset,capacity=Build->DmaSize;
    ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
    NTSTATUS status,publish;
    RtlZeroMemory(&operation,sizeof(operation));operation.Unmap=Unmap;
    if (!Device) return STATUS_INVALID_PARAMETER;
    if (Unmap) {
        if (Build->UnmapApertureSegment.SegmentId!=BC250_WDDM_SEGMENT_APERTURE) return STATUS_INVALID_PARAMETER;
        operation.FirstPage=Build->UnmapApertureSegment.OffsetInPages;
        operation.PageCount=Build->UnmapApertureSegment.NumberOfPages;
        operation.DummyPhysical=(ULONGLONG)Build->UnmapApertureSegment.DummyPage.QuadPart;
        if (!Bc250DmaPageAddressValid(operation.DummyPhysical,
                Bc250DeviceProfileDmaAddressBits(Device->Profile)))
            return STATUS_INVALID_PARAMETER;
    } else {
        if (Build->MapApertureSegment.SegmentId!=BC250_WDDM_SEGMENT_APERTURE ||
            Build->MapApertureSegment.Flags.Reserved) return STATUS_INVALID_PARAMETER;
        operation.FirstPage=Build->MapApertureSegment.OffsetInPages;
        operation.PageCount=Build->MapApertureSegment.NumberOfPages;
        operation.Mdl=Build->MapApertureSegment.pMdl;operation.MdlOffset=Build->MapApertureSegment.MdlOffset;
        operation.CacheCoherent=(BOOLEAN)(Build->MapApertureSegment.Flags.CacheCoherent!=0);
    }
    if (!Build->pDmaBuffer) return STATUS_INVALID_PARAMETER;
    if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    record[0]=0;
    if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
        capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
    status=GfxPagingBuildAperture(Device,&operation,Build->MultipassOffset,
        (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,&written,&next);
    if (written) {
        publish=WddmPublishPagingRecord(Device,Build,written,FALSE,Build->MultipassOffset,next);
        if (!NT_SUCCESS(publish)) return publish;
        Build->MultipassOffset=next;
    }
    return status;
}

static NTSTATUS WddmBuildPhysicalTransfer(BC250_DEVICE* Device, DXGKARG_BUILDPAGINGBUFFER* Build,
                                         ULONGLONG* Moved)
{
    BC250_PAGING_ENDPOINT source,destination;
    ULONGLONG progress,total=Build->Transfer.TransferSize;
    unsigned count;
    DXGKARG_BUILDPAGINGBUFFER prepare=*Build;
    BOOLEAN permutationResume=(BOOLEAN)((Build->MultipassOffset&PAGING_PERMUTATION_RESUME)!=0);
    ULONG originalOffset=Build->DmaBufferWriteOffset;
    BOOLEAN overlap=FALSE,reverse=FALSE;
    NTSTATUS status=STATUS_SUCCESS;
    *Moved=0;
    if(permutationResume)prepare.MultipassOffset=0;
    if (!Build->pDmaBuffer || !WddmPreparePhysicalTransfer(Device,&prepare,&source,&destination,&progress) ||
        !PagingStreamTokenEncode(FALSE,source.Address,destination.Address,total,total,&count))
        return STATUS_INVALID_PARAMETER;
    // Indirect physical page lists can contain arbitrary cross-page alias cycles.
    // Whole-page graphs drain source readers before overwrites, then execute
    // remaining cycles or bounded swaps. Equal-offset partial ranges use byte
    // bands; unequal in-page offsets remain separate work.
    if ((source.Mdl || source.Aperture) && (destination.Mdl || destination.Aperture) &&
        (source.Aperture || destination.Aperture || source.Mdl!=destination.Mdl) && total>PAGE_SIZE) {
        BOOLEAN disjoint=FALSE;
        status=GfxPagingCheckDisjoint(Device,&source,&destination,total,&disjoint);
        if (!NT_SUCCESS(status)) return status;
        if (!disjoint) {
            ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
            ULONG capacity=Build->DmaSize,written=0;
            unsigned next=Build->MultipassOffset;
            NTSTATUS publish;
            // The tagged token identifies the next atomic group in the plan. No
            // scratch value is retained across BuildPagingBuffer calls.
            if (progress==total) return STATUS_SUCCESS;
            if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES)
                return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
                capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
            record[0]=0;
            status=GfxPagingBuildPageGraph(Device,&source,&destination,total,
                (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,originalOffset,capacity,
                PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,Build->DmaBufferGpuVirtualAddress),
                Build->MultipassOffset,&written,&next);
            // Keep the existing refusal policy for unimplemented alias graphs;
            // the restricted DDI error contract remains tracked in the audit.
            if (status==STATUS_NOT_SUPPORTED) return STATUS_INVALID_PARAMETER;
            if (status!=STATUS_SUCCESS && status!=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) return status;
            if (written) {
                publish=WddmPublishPagingRecord(Device,Build,written,FALSE,0,0);
                if (!NT_SUCCESS(publish)) return publish;
            }
            // Count logical transfer bytes once its entire command plan has
            // been built. Intermediate swaps are not finalized source pages.
            *Moved=status==STATUS_SUCCESS?total:0;
            Build->MultipassOffset=next;
            return status;
        }
    }
    if (permutationResume) return STATUS_INVALID_PARAMETER;
    if (!source.Mdl && !destination.Mdl && !source.Aperture && !destination.Aperture) {
        overlap=source.Address<=destination.Address ? destination.Address-source.Address<total :
            source.Address-destination.Address<total;
        reverse=overlap && destination.Address>source.Address;
    }
    while (Build->MultipassOffset<count) {
        unsigned index=reverse ? count-1-Build->MultipassOffset : Build->MultipassOffset;
        ULONGLONG begin,end;
        ULONG* record=(ULONG*)Build->pDmaBufferPrivateData;
        ULONG capacity=Build->DmaSize,written=0;
        BC250_PAGING_COPY_SLICE slice;
        if (!PagingStreamTokenDecode(FALSE,source.Address,destination.Address,total,index,&begin) ||
            !PagingStreamTokenDecode(FALSE,source.Address,destination.Address,total,index+1,&end) ||
            end<=begin || end-begin>PAGE_SIZE) {status=STATUS_INVALID_PARAMETER;break;}
        if (!record || Build->DmaBufferPrivateDataSize<=PAGING_PRIVATE_HEADER_BYTES) {
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;break;
        }
        record[0]=0;
        if (capacity>PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress))
            capacity=PagingPrivateQueuedDirectCapacityFor(Build->DmaBufferPrivateDataSize,Build->DmaBufferGpuVirtualAddress);
        status=GfxPagingBuildCopyPageEx(Device,&source,&destination,begin,(ULONG)(end-begin),overlap,
            (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,Build->DmaBufferWriteOffset,capacity,&written,&slice);
        if (!NT_SUCCESS(status)) break;
        status=WddmPublishPagingRecordCore(Device,Build,written,FALSE,0,0,0,0,0,0,0,0,
            Build->Transfer.Destination.SegmentId==BC250_WDDM_SEGMENT_TABLES ? &slice : NULL,NULL);
        if (!NT_SUCCESS(status)) break;
        Build->MultipassOffset++;*Moved+=slice.Bytes;
        Build->DmaBufferWriteOffset+=written*4u;
    }
    Build->DmaBufferWriteOffset=originalOffset;
    return status;
}

// Where a build lands in the paging buffer, for the paging journal: the same position the private record header
// binds (WddmPublishPagingRecordCore), which SubmitCommand's DmaBufferVirtualAddress/DmaBufferSize range covers.
static ULONGLONG WddmPagingBuildPosition(_In_ const DXGKARG_BUILDPAGINGBUFFER* Build)
{
    return Build->DmaBufferGpuVirtualAddress + Build->DmaBufferWriteOffset;
}

// BD-235 Q3a: the journal's failure word for a fill or transfer that built a prefix (paging_journal.c,
// PagingJournalNote). The OS submits the words of a build only after SUCCESS or INSUFFICIENT_DMA_BUFFER (the DDI
// page's remarks: after ALLOCATION_BUSY VidMm calls the same operation again, and any other status stops the
// system). After any other status none of the prefix runs: the record keeps it as evidence of how far the build
// came, marked failed, and a later submission of the same buffer range does not stamp its fence on it. 0 for those
// two statuses, else the builder's own status (never 0, which is SUCCESS).
static ULONG WddmPagingBuildFailure(_In_ NTSTATUS Status)
{
    return Status == STATUS_SUCCESS || Status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ? 0u : (ULONG)Status;
}

// A built transfer: the old totals plus the KMD183 split by kind and direction (BC250_WDDM_XFER).
static void WddmCountTransfer(_Inout_ BC250_WDDM* Wddm, _In_ BC250_WDDM_XFER Kind, _In_ ULONGLONG Moved)
{
    InterlockedIncrement(&Wddm->PagingTransfersBuilt);
    InterlockedAdd64(&Wddm->PagingBytesMoved,(LONG64)Moved);
    if ((ULONG)Kind < BC250WddmXferKinds) {
        InterlockedIncrement(&Wddm->PagingXferCount[Kind]);
        InterlockedAdd64(&Wddm->PagingXferBytes[Kind],(LONG64)Moved);
    }
}

static DXGKDDI_BUILDPAGINGBUFFER Bc250WddmBuildPagingBuffer;
static NTSTATUS WddmBuildPagingBufferImpl(_In_ const HANDLE hAdapter, _In_ DXGKARG_BUILDPAGINGBUFFER* pBuildPagingBuffer)
{
    // The DDI has a restricted return contract. Unsupported-operation/error
    // handling is still tracked in docs/archive/research/m9-dma-contract-audit.md; empty SUCCESS is
    // not proof of a completed transfer or invalidation.
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);

    // WDDM 2.9 IOMMU exclusive-access guard: refuse paging buffer builds while a domain switch
    // or post-exclusive GART/TLB recovery is active (wddm29_iommu_bridge.h).
    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {
        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);
        return STATUS_DEVICE_NOT_READY;
    }

    // Which operations VidMm asks for is the other half of stage A's evidence, and it decides what stage B has to
    // build first. All of them are counted; only the first few are logged.
    if (wddm != NULL) WddmNoteKind(wddm->PagingOps, (ULONG)pBuildPagingBuffer->Operation, &wddm->PagingOpsOverflow);
    // The first few calls of EACH operation, not of the DDI: a thousand page table updates come first (E16 run 005)
    // and would use up the DDI's allowance before the first aperture mapping shows.
    {
        ULONG operation = (ULONG)pBuildPagingBuffer->Operation;
        ULONG segment = 0;

        (void)WddmFirstCalls(wddm, WddmDdiBuildPagingBuffer);
        if (operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT) segment = pBuildPagingBuffer->MapApertureSegment.SegmentId;
        else if (operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT2) segment = pBuildPagingBuffer->MapApertureSegment2.SegmentId;
        else if (operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT) segment = pBuildPagingBuffer->UnmapApertureSegment.SegmentId;
        if (wddm != NULL && operation < RTL_NUMBER_OF(wddm->PagingOpSeen) &&
            Bc250LogFirst(InterlockedIncrement(&wddm->PagingOpSeen[operation]), 4) &&
            KeGetCurrentIrql() <= DISPATCH_LEVEL)
            GuardLog("wddm: BuildPagingBuffer operation %u segment %u, %u bytes free, pass offset %u", operation, segment,
                     pBuildPagingBuffer->DmaSize, pBuildPagingBuffer->MultipassOffset);
        // TDR recovery S1: what VidMm asks for between a successful ResetFromTimeout and its RestartFromTimeout.
        if (wddm != NULL && wddm->AdapterResetWindow && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
            LONG n = InterlockedIncrement(&wddm->WindowDdiCalls);
            if (Bc250LogFirst(n, BC250_WDDM_WINDOW_LOG_CALLS))
                GuardLog("wddm: tdr window: BuildPagingBuffer operation %u segment %u size %llu (window call %ld)",
                         operation, segment,
                         operation == DXGK_OPERATION_TRANSFER ? (ULONGLONG)pBuildPagingBuffer->Transfer.TransferSize : 0ull,
                         n);
        }
    }
    // TDR recovery S1. After a successful DxgkDdiResetFromTimeout, VidMm reports each eviction as a TRANSFER of
    // size 0: "No content transfer is involved because the content was lost during the reset"
    // (thread-synchronization-and-tdr.md). There is nothing to build, so the buffer stays as it is. Before S1 no
    // reset succeeded and this call never came; WddmPreparePhysicalTransfer refuses a size of 0, and that refusal
    // would go to the OS as bug check 0x10E (paging_ddi_status.h).
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_TRANSFER &&
        pBuildPagingBuffer->Transfer.TransferSize == 0) {
        InterlockedIncrement(&wddm->PagingEvictionNotices);
        return STATUS_SUCCESS;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (device != NULL && device->PhoenixKmd != NULL) {
        return PhoenixWddmBuildPagingBuffer(device, pBuildPagingBuffer);
    }
#endif
    if (wddm != NULL && (pBuildPagingBuffer->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT ||
                         pBuildPagingBuffer->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)) {
        BOOLEAN unmap=pBuildPagingBuffer->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;
        ULONG before=pBuildPagingBuffer->MultipassOffset;
        NTSTATUS status=WddmBuildAperture((BC250_DEVICE*)hAdapter,pBuildPagingBuffer,unmap);
        if (pBuildPagingBuffer->MultipassOffset!=before) {
            // MultipassOffset is the next page of the operation (WddmBuildAperture), so the step is the page count.
            const LONG64 pages=(LONG64)(pBuildPagingBuffer->MultipassOffset-before);
            if (unmap) { InterlockedIncrement(&wddm->PagingUnmapsBuilt); InterlockedAdd64(&wddm->PagingUnmapPages,pages); }
            else { InterlockedIncrement(&wddm->PagingMapsBuilt); InterlockedAdd64(&wddm->PagingMapPages,pages); }
        }
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
        return status;
    }
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT2) {
        // ADL aperture mapping is not wired yet (MapAperture2Supported stays 0); fail closed rather
        // than falling through to silent STATUS_SUCCESS with zero GART writes.
        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);
        return STATUS_NOT_SUPPORTED;
    }
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_FILL) {
        ULONGLONG moved=0;
        NTSTATUS status=WddmBuildPhysicalFill((BC250_DEVICE*)hAdapter,pBuildPagingBuffer,&moved);
        if (moved) {
            InterlockedIncrement(&wddm->PagingFillsBuilt);
            InterlockedAdd64(&wddm->PagingBytesMoved,(LONG64)moved);
            InterlockedAdd64(&wddm->PagingFillBytes,(LONG64)moved);
            PagingJournalNote(hAdapter,BC250_PJ_FILL,0,pBuildPagingBuffer->Fill.hAllocation,moved,
                WddmPagingBuildPosition(pBuildPagingBuffer),0,WddmPagingBuildFailure(status));
        }
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
        // The restricted DDI error policy is still audited; do not swallow refusal.
        return status;
    }
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_VIRTUAL_FILL) {
        BC250_WDDM_OBJECT* context=WddmObject(pBuildPagingBuffer->hSystemContext,BC250_WDDM_MAGIC_CONTEXT);
        ULONGLONG moved=0;
        NTSTATUS status=STATUS_NOT_SUPPORTED;
        if(WddmNativeAllocation((BC250_DEVICE*)hAdapter,context,pBuildPagingBuffer,TRUE))
            status=WddmBuildNativeVirtual((BC250_DEVICE*)hAdapter,context->RootPhysical,TRUE,pBuildPagingBuffer,&moved);
        if(status==STATUS_NOT_SUPPORTED) {
            InterlockedIncrement64(&wddm->PagingPerPageFillCalls);
            status=WddmBuildVirtualFill((BC250_DEVICE*)hAdapter,context?context->RootPhysical:0,pBuildPagingBuffer,&moved);
            InterlockedAdd64(&wddm->PagingPerPageBytes,(LONG64)moved);
        }
        if (moved) {
            InterlockedIncrement(&wddm->PagingFillsBuilt);
            InterlockedAdd64(&wddm->PagingBytesMoved,(LONG64)moved);
            InterlockedAdd64(&wddm->PagingFillBytes,(LONG64)moved);
            PagingJournalNote(hAdapter,BC250_PJ_VIRTUAL_FILL,pBuildPagingBuffer->FillVirtual.DestinationVirtualAddress,
                pBuildPagingBuffer->FillVirtual.hAllocation,moved,WddmPagingBuildPosition(pBuildPagingBuffer),0,
                WddmPagingBuildFailure(status));
        }
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
        return status;
    }
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER) {
        BC250_WDDM_OBJECT* context=WddmObject(pBuildPagingBuffer->hSystemContext,BC250_WDDM_MAGIC_CONTEXT);
        ULONGLONG moved=0;
        NTSTATUS status=STATUS_NOT_SUPPORTED;
        if(WddmNativeAllocation((BC250_DEVICE*)hAdapter,context,pBuildPagingBuffer,FALSE))
            status=WddmBuildNativeVirtual((BC250_DEVICE*)hAdapter,context->RootPhysical,FALSE,pBuildPagingBuffer,&moved);
        if(status==STATUS_NOT_SUPPORTED) {
            InterlockedIncrement64(&wddm->PagingPerPageTransferCalls);
            status=WddmBuildCapturedVirtualTransfer((BC250_DEVICE*)hAdapter,context?context->RootPhysical:0,
                context?&context->Captures:NULL,pBuildPagingBuffer,&moved);
            InterlockedAdd64(&wddm->PagingPerPageBytes,(LONG64)moved);
        }
        if (moved) {
            DXGK_MEMORY_TRANSFER_DIRECTION direction=pBuildPagingBuffer->TransferVirtual.TransferDirection;
            WddmCountTransfer(wddm,direction==DXGK_MEMORY_TRANSFER_LOCAL_TO_SYSTEM ? BC250WddmXferVirtualToSystem :
                direction==DXGK_MEMORY_TRANSFER_SYSTEM_TO_LOCAL ? BC250WddmXferVirtualFromSystem :
                BC250WddmXferVirtualOther,moved);
            PagingJournalNote(hAdapter,BC250_PJ_VIRTUAL_TRANSFER,pBuildPagingBuffer->TransferVirtual.SourceVirtualAddress,
                pBuildPagingBuffer->TransferVirtual.hAllocation,moved,WddmPagingBuildPosition(pBuildPagingBuffer),
                pBuildPagingBuffer->TransferVirtual.TransferDirection==DXGK_MEMORY_TRANSFER_LOCAL_TO_SYSTEM ?
                    BC250_PJ_FLAG_TO_SYSTEM : 0u,WddmPagingBuildFailure(status));
        }
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
        return status;
    }
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_TRANSFER) {
        ULONGLONG moved=0;
        NTSTATUS status=WddmBuildPhysicalTransfer((BC250_DEVICE*)hAdapter,pBuildPagingBuffer,&moved);
        if (moved) {
            WddmCountTransfer(wddm,pBuildPagingBuffer->Transfer.Destination.SegmentId==0 ? BC250WddmXferPhysicalToSystem :
                pBuildPagingBuffer->Transfer.Source.SegmentId==0 ? BC250WddmXferPhysicalFromSystem :
                BC250WddmXferPhysicalOther,moved);
            PagingJournalNote(hAdapter,BC250_PJ_TRANSFER,0,pBuildPagingBuffer->Transfer.hAllocation,moved,
                WddmPagingBuildPosition(pBuildPagingBuffer),0,WddmPagingBuildFailure(status));
        }
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
        return status;
    }
    // Paging-process CPU_VIRTUAL initialization must be immediate, including when
    // pDmaBuffer is NULL. GPU_PHYSICAL updates use the ordered path below.
    // BD-235: the journal records the update only when VidMmUpdatePageTable made it, and a failure goes to the OS
    // (Bc250WddmBuildPagingBuffer). A refusal by its checks (entry encoding, table identity, shadow room) comes before
    // the first write and leaves the table as it was. A fault caught during the writes does not: the table can then
    // hold part of the update, and the journal does not record it.
    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE &&
        pBuildPagingBuffer->UpdatePageTable.UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL) {
        NTSTATUS status=VidMmUpdatePageTable((BC250_DEVICE*)hAdapter,&pBuildPagingBuffer->UpdatePageTable);
        if (status != STATUS_SUCCESS) {
            LONG n = InterlockedIncrement(&wddm->PagingInnerFailures);
            if (Bc250LogFirst(n, 16))
                GuardLog("wddm: *** paging CPU update failed 0x%08X, not recorded (level %u start %u count %u #%ld) ***",
                         (ULONG)status,(ULONG)pBuildPagingBuffer->UpdatePageTable.PageTableLevel,
                         (ULONG)pBuildPagingBuffer->UpdatePageTable.StartIndex,
                         (ULONG)pBuildPagingBuffer->UpdatePageTable.NumPageTableEntries,n);
            return status;
        }
        PagingJournalUpdate(hAdapter,&pBuildPagingBuffer->UpdatePageTable,0,
                            pBuildPagingBuffer->UpdatePageTable.NumPageTableEntries,0,TRUE);
        return STATUS_SUCCESS;
    }

    if (wddm != NULL && pBuildPagingBuffer->Operation == DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES) {
        BC250_WDDM_OBJECT* context=WddmObject(pBuildPagingBuffer->hSystemContext,BC250_WDDM_MAGIC_CONTEXT);
        // Internal failure statuses remain part of the audited DDI error-policy
        // gap; never turn a refused nonempty copy into empty SUCCESS.
        if(wddm->NativePteCopies)
            return WddmBuildNativePagingCopies((BC250_DEVICE*)hAdapter,context ? context->RootPhysical : 0,pBuildPagingBuffer);
        return WddmBuildPagingCopies((BC250_DEVICE*)hAdapter,context ? context->RootPhysical : 0,pBuildPagingBuffer);
    }

    // GPU_PHYSICAL updates and FLUSH_TLB: a builder status is a result (published) or a failure (returned), below.
    if (wddm != NULL && (pBuildPagingBuffer->Operation == DXGK_OPERATION_FLUSH_TLB ||
                         (pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE &&
                          pBuildPagingBuffer->UpdatePageTable.UpdateMode == DXGK_PAGETABLEUPDATE_GPU_PHYSICAL)))
    {
        BOOLEAN update = pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE;
        // DmaSize is remaining space; command offsets exclude private headers.
        ULONG dmaFree = pBuildPagingBuffer->DmaSize;
        ULONG privateFree = pBuildPagingBuffer->DmaBufferPrivateDataSize;
        ULONG* record = (ULONG*)pBuildPagingBuffer->pDmaBufferPrivateData;

        ULONG written = 0, nextByte = pBuildPagingBuffer->MultipassOffset;
        ULONG startByte = nextByte;
        BC250_WDDM_PAGING_UNSUPPORTED unsupported = BC250PagingSupported;
        NTSTATUS pagingStatus;
        if (record == NULL || privateFree <= PAGING_PRIVATE_HEADER_BYTES)
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        record[0]=0; // invalidate stale contents before emitting a new record
        if (dmaFree > PagingPrivateQueuedDirectCapacityFor(privateFree, pBuildPagingBuffer->DmaBufferGpuVirtualAddress))
            dmaFree=PagingPrivateQueuedDirectCapacityFor(privateFree, pBuildPagingBuffer->DmaBufferGpuVirtualAddress);
        // FLUSH_TLB: flush all addresses of every VMID that can hold the requested root, including when the root
        // is not bound now (gfx.c GfxPagingBuildFlush; VMID 1 alone with EnableVmidPool 0). No root rewrite.
        if (update)
            pagingStatus = GfxPagingBuildUpdate((BC250_DEVICE*)hAdapter,&pBuildPagingBuffer->UpdatePageTable,
                (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,pBuildPagingBuffer->DmaBufferWriteOffset,
                dmaFree,startByte,&written,&nextByte,&unsupported);
        else
        {
            ULONGLONG root = 0;
            if (!VidMmRootPhysical((BC250_DEVICE*)hAdapter,&pBuildPagingBuffer->FlushTlb.RootPageTableAddress,&root)) root = 0;
            pagingStatus = GfxPagingBuildFlush((BC250_DEVICE*)hAdapter,root,
                (PUCHAR)record+PAGING_PRIVATE_HEADER_BYTES,pBuildPagingBuffer->DmaBufferWriteOffset,
                dmaFree,&written,&unsupported);
        }
        // BD-235: SUCCESS and INSUFFICIENT_DMA_BUFFER are the only results of this branch. Any other status is a
        // failure of the builder (not ready, an encoding, MC range or SDMA helper refusal, or a status that is not a
        // result at all): nothing of this call is published or journalled, the multipass position stays where the
        // last published slice left it, and the status goes to Bc250WddmBuildPagingBuffer, which gives a failure to
        // the OS unchanged (paging_ddi_status.h). The OS then stops the system; before, it got success and took
        // entries that nothing wrote. A SUCCESS with no command words is a result: the CPU bootstrap update writes the
        // table itself (GfxPagingBuildUpdate), and a flush with no VMID to invalidate has nothing to do.
        if (pagingStatus != STATUS_SUCCESS && pagingStatus != STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
        {
            LONG n = InterlockedIncrement(&wddm->PagingInnerFailures);
            if (unsupported > BC250PagingSupported && (ULONG)unsupported < RTL_NUMBER_OF(wddm->PagingUnsupported))
                InterlockedIncrement(&wddm->PagingUnsupported[unsupported]);
            if (Bc250LogFirst(n, 16))
                GuardLog("wddm: *** paging %s failed 0x%08X reason %u (level %u start %u/%u #%ld) ***",
                         update ? "update" : "flush", (ULONG)pagingStatus, (ULONG)unsupported,
                         update ? (ULONG)pBuildPagingBuffer->UpdatePageTable.PageTableLevel : 0u, startByte,
                         update ? (ULONG)pBuildPagingBuffer->UpdatePageTable.NumPageTableEntries : 0u, n);
            return pagingStatus;
        }
        if (written != 0)
        {
            if (!NT_SUCCESS(WddmPublishPagingRecord((BC250_DEVICE*)hAdapter,pBuildPagingBuffer,written,update,startByte,nextByte)))
                return STATUS_INVALID_PARAMETER; // inherited malformed-publication contract gap remains audited
            if (update) InterlockedIncrement(&wddm->PagingUpdatesBuilt);
            else InterlockedIncrement(&wddm->PagingFlushesBuilt);
            if (!update) InterlockedAdd64(&wddm->PagingBytesMoved, (LONG64)(nextByte - startByte));
            // The journal's record of this slice, at the position the record header above bound it to.
            if (update)
                PagingJournalUpdate(hAdapter,&pBuildPagingBuffer->UpdatePageTable,startByte,nextByte-startByte,
                                    WddmPagingBuildPosition(pBuildPagingBuffer),FALSE);
            else PagingJournalNote(hAdapter,BC250_PJ_FLUSH_TLB,0,NULL,0,WddmPagingBuildPosition(pBuildPagingBuffer),0,0);
        }
        pBuildPagingBuffer->MultipassOffset = nextByte;
        if (pagingStatus == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
        {
            InterlockedIncrement(&wddm->PagingInsufficientBuffer);
            return pagingStatus; // submitted prefix is published above before asking for another buffer
        }
    }
    return STATUS_SUCCESS;
}

// Lock order: paging builder -> GfxPagingLock -> VidMm CPU update lock.
// PnP excludes StopDevice during this DDI; this lock also prevents map/unmap
// publication from changing an aperture identity between slices of one batch.
static NTSTATUS Bc250WddmBuildPagingBuffer(HANDLE hAdapter, DXGKARG_BUILDPAGINGBUFFER* Build)
{
    BC250_WDDM* wddm=WddmOf(hAdapter);
    NTSTATUS status,built;
    int outside;
    if (!wddm) return (NTSTATUS)PagingDdiStatus(WddmBuildPagingBufferImpl(hAdapter,Build),&outside);
    ProgressEnterInput(ProgressSiteBuildPagingBuffer,(LONG)Build->Operation); // before the lock: a wait counts as inside
    KeEnterCriticalRegion();ExAcquirePushLockExclusive(&wddm->PagingBuildLock);
    if (Build->DmaBufferGpuVirtualAddress) {
        InterlockedIncrement64(&wddm->PagingDmaVaBuilds);
        if (Build->pDmaBuffer && wddm->PagingDmaVaObserved<8 &&
            Build->DmaBufferGpuVirtualAddress<=MAXULONGLONG-Build->DmaBufferWriteOffset) {
            BC250_WDDM_OBJECT* context=WddmObject(Build->hSystemContext,BC250_WDDM_MAGIC_CONTEXT);
            ULONGLONG pa=0,root=context?context->RootPhysical:0;
            ULONGLONG va=Build->DmaBufferGpuVirtualAddress+Build->DmaBufferWriteOffset;
            ULONGLONG cpu=(ULONGLONG)MmGetPhysicalAddress(Build->pDmaBuffer).QuadPart;
            BOOLEAN system=FALSE,mapped=VidMmTranslatePaging((BC250_DEVICE*)hAdapter,root,va,&pa,&system);
            if(root) {
                InterlockedIncrement(&wddm->PagingDmaVaObserved);
                if(mapped && system && pa==cpu)InterlockedIncrement(&wddm->PagingDmaVaMatched);
                wddm->PagingDmaLastVa=va;wddm->PagingDmaLastRoot=root;
                wddm->PagingDmaLastPa=pa;wddm->PagingDmaLastCpu=cpu;
            }
            GuardLog("wddm: paging DMA mapping op%u VA0x%llX root0x%llX translated%u system%u PA0x%llX CPU_PA0x%llX match%u offset%u",
                (ULONG)Build->Operation,va,root,mapped,system,pa,cpu,
                mapped && system && pa==cpu,Build->DmaBufferWriteOffset);
        }
    } else InterlockedIncrement64(&wddm->PagingDmaZeroVaBuilds);
    built=WddmBuildPagingBufferImpl(hAdapter,Build);
    // BD-235: a builder status outside the DDI is counted and logged here, the one place that sees every operation.
    // It never becomes success: a failure goes to the OS unchanged, and the OS stops the system (bug check 0x10E/0xB)
    // instead of using an allocation that the buffer did not fill. paging_ddi_status.h has the rules.
    status=(NTSTATUS)PagingDdiStatus(built,&outside);
    if (outside) {
        LONG n=InterlockedIncrement(&wddm->PagingContractRefusals);
        InterlockedExchange(&wddm->PagingContractLastStatus,(LONG)built);
        InterlockedExchange(&wddm->PagingContractLastOperation,(LONG)Build->Operation);
        if (Bc250LogFirst(n, 16))
            GuardLog("wddm: *** paging build op%u status 0x%08X outside the DDI, 0x%08X to the OS (offset %u dma %u #%ld) ***",
                     (ULONG)Build->Operation,(ULONG)built,(ULONG)status,Build->MultipassOffset,Build->DmaSize,n);
        if (Bc250LogFirst(n, 16) && Build->Operation==DXGK_OPERATION_VIRTUAL_FILL)
            GuardLog("wddm: *** the fill: VA 0x%llX bytes 0x%llX allocation %p ***",
                     (ULONGLONG)Build->FillVirtual.DestinationVirtualAddress,
                     (ULONGLONG)Build->FillVirtual.FillSizeInBytes,Build->FillVirtual.hAllocation);
    }
    ExReleasePushLockExclusive(&wddm->PagingBuildLock);KeLeaveCriticalRegion();
    ProgressExit(ProgressSiteBuildPagingBuffer,(LONG)Build->Operation);
    return status;
}

// BD-114 (ANALYSIS.md 7.4): the upper bound of the engine-reset contract's fence range. Caller owns Lock.
//
// SubmittedFence[] is NOT this value - it carries the fence of a completion waiting to be reported - and
// LastReportedFence[] is the lower bound. Bc250AbortedFenceValid needs the newest fence dxgkrnl has actually
// submitted on this node, so it is recorded in the two submit DDI wrappers, which is where every submission of
// either node passes whether or not it reaches the ring. Both of them, not only the virtual one: a node-0
// context that ever submits through DxgkDdiSubmitCommand would otherwise leave this value behind the fence the
// report DPC has already published, and the guard would refuse a report the contract asks for. The wrap-aware
// comparison is bc250_fence_reached's, because fence ids are 32 bits and wrap; it is also the comparison
// RejectedFence uses a few lines below each call site.
static void WddmNoteSubmittedLocked(_Inout_ BC250_WDDM* Wddm, UINT Node, UINT Fence)
{
    if (!Wddm->LastSubmittedValid[Node] || (LONG)(Fence - (UINT)Wddm->LastSubmittedFence[Node]) > 0)
    {
        Wddm->LastSubmittedFence[Node] = (LONG)Fence;
        Wddm->LastSubmittedValid[Node] = TRUE;
    }
}

// Caller holds Lock. The upper watermark records entry BEFORE Impl, including
// an entry that Impl later rejects. It is an upper bound, not proof of execution.
// A reset freezes both hardware submissions and CPU/software completion paths.
// Keep any new packet outstanding for reset/replay; never invent a completion.
// TDR recovery S1: a packet held back between a successful ResetFromTimeout and its RestartFromTimeout is
// counted, with Empty (no command bytes), so that the restart can decide what to do with it
// (Bc250AdapterWindowOutcome).
static BOOLEAN WddmBeginSubmissionLocked(BC250_WDDM* Wddm, UINT Node, UINT Fence)
{
    WddmNoteSubmittedLocked(Wddm, Node, Fence);
    if (Wddm->Recovery[Node].ResetActive) return FALSE;
    Wddm->ActiveSubmissions[Node]++;
    return TRUE;
}

// TDR recovery S1: a submission that WddmBeginSubmissionLocked held back between a successful ResetFromTimeout and
// RestartFromTimeout. It is counted, with its fence, and never sent. The restart decides from the counts whether
// the node opens (Bc250AdapterWindowOutcome). Outside that window this does nothing.
static void WddmNoteWindowSubmissionLocked(BC250_WDDM* Wddm, UINT Node, UINT Fence, BOOLEAN Empty)
{
    if (!Wddm->AdapterResetWindow || !Wddm->Recovery[Node].ResetActive) return;
    if (Wddm->WindowSubmits[Node] == 0 || (LONG)(Fence - Wddm->WindowFence[Node]) > 0) Wddm->WindowFence[Node] = Fence;
    Wddm->WindowSubmits[Node]++;
    if (!Empty) Wddm->WindowNonEmpty[Node]++;
}

static NTSTATUS Bc250WddmSubmitCommandImpl(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SUBMITCOMMAND* pSubmitCommand)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM_OBJECT* context = WddmObject(pSubmitCommand->hContext, BC250_WDDM_MAGIC_CONTEXT);
    UINT node = (context != NULL) ? context->NodeOrdinal : pSubmitCommand->NodeOrdinal;

    // This is the path a paging buffer takes only where the paging context addresses physically: hContext is NULL
    // there and NodeOrdinal names the node. On this machine it does not - VidMm creates node 1's system context
    // with VirtualAddressing set, and E24 run 006 measured this DDI as never called once in 110 seconds while
    // 1581 paging buffers were built (facts M110). Kept, and kept correct, because nothing in the contract
    // promises the virtual route is the only one. A failure return bugchecks (0x119, parameter 1 = 0x2), so
    // there is none.
    if (WddmFirstCalls(WddmOf(hAdapter), WddmDdiSubmitCommand))
        GuardLog("wddm: SubmitCommand fence %u node %u flags 0x%08X segment %u size %u", pSubmitCommand->SubmissionFenceId,
                 node, pSubmitCommand->Flags.Value, pSubmitCommand->DmaBufferSegmentId, pSubmitCommand->DmaBufferSize);
    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {
        if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset)
            WddmFailSubmission(device, pSubmitCommand->SubmissionFenceId, node);
        else WddmCompleteSoftware(device, pSubmitCommand->SubmissionFenceId, node);
        return STATUS_SUCCESS;
    }
    // Physical submission offsets and private-record offsets are different byte spaces.
    // Validate both before forming a pointer; the parser requires exact command coverage.
    if (node == BC250_WDDM_NODE_COPY && device->Wddm != NULL &&
        pSubmitCommand->DmaBufferSubmissionStartOffset < pSubmitCommand->DmaBufferSubmissionEndOffset &&
        pSubmitCommand->DmaBufferSubmissionEndOffset <= pSubmitCommand->DmaBufferSize &&
        pSubmitCommand->pDmaBufferPrivateData != NULL &&
        pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset < pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset &&
        pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset <= pSubmitCommand->DmaBufferPrivateDataSize &&
        WddmSubmitPagingHardware(device,(BC250_WDDM*)device->Wddm,
            (PUCHAR)pSubmitCommand->pDmaBufferPrivateData+pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset,
            pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset-pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset,
            pSubmitCommand->DmaBufferSubmissionStartOffset,
            pSubmitCommand->DmaBufferSubmissionEndOffset-pSubmitCommand->DmaBufferSubmissionStartOffset,
            FALSE,pSubmitCommand->SubmissionFenceId)) return STATUS_SUCCESS;
    if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset)
        WddmFailSubmission(device,pSubmitCommand->SubmissionFenceId,node);
    else WddmCompleteSoftware(device,pSubmitCommand->SubmissionFenceId,node);
    return STATUS_SUCCESS;
}

static DXGKDDI_SUBMITCOMMAND Bc250WddmSubmitCommand;
static NTSTATUS Bc250WddmSubmitCommand(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SUBMITCOMMAND* pSubmitCommand)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BC250_WDDM_OBJECT* context;
    UINT node;
    BOOLEAN tracked, admitted = TRUE;
    NTSTATUS status;
    KIRQL irql;
    ProgressEnterInput(ProgressSiteSubmitCommand, (LONG)pSubmitCommand->SubmissionFenceId);   // before WddmObject: its list walk counts as inside
    context = WddmObject(pSubmitCommand->hContext, BC250_WDDM_MAGIC_CONTEXT);
    node = context != NULL ? context->NodeOrdinal : pSubmitCommand->NodeOrdinal;
    tracked = wddm != NULL && node < BC250_WDDM_NODE_COUNT_MAX;
    if (tracked)
    {
        KeAcquireSpinLock(&wddm->Lock, &irql);
        admitted = WddmBeginSubmissionLocked(wddm, node, pSubmitCommand->SubmissionFenceId);
        if (!admitted)
            WddmNoteWindowSubmissionLocked(wddm, node, pSubmitCommand->SubmissionFenceId,
                                           pSubmitCommand->DmaBufferSubmissionStartOffset ==
                                               pSubmitCommand->DmaBufferSubmissionEndOffset);
        KeReleaseSpinLock(&wddm->Lock, irql);
    }
    if (!admitted) {
        ProgressExit(ProgressSiteSubmitCommand, (LONG)pSubmitCommand->SubmissionFenceId);
        return STATUS_SUCCESS;
    }
    status = Bc250WddmSubmitCommandImpl(hAdapter, pSubmitCommand);
    if (tracked)
    {
        KeAcquireSpinLock(&wddm->Lock, &irql);
        wddm->ActiveSubmissions[node]--;
        if (!wddm->Stopping && WddmHasPendingReportLocked(wddm))
            KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);
        KeReleaseSpinLock(&wddm->Lock, irql);
    }
    ProgressExit(ProgressSiteSubmitCommand, (LONG)pSubmitCommand->SubmissionFenceId);
    return status;
}

// Kept out-of-line so the BC250_IB_PROBE_DWORDS scratch array does not inflate WddmSubmitUmdImpl's stack frame
// on the hot path when TraceUmdProbes is disabled.
static __declspec(noinline) void WddmTraceUmdSubmitProbe(_Inout_ BC250_WDDM* Wddm, ULONGLONG RootPhysical,
                                                         ULONGLONG IbVa, ULONG IbBytes)
{
    ULONGLONG ibPhys = 0, ibLeaf = 0;
    BOOLEAN ibSystem = FALSE;
    BOOLEAN ibMapped;
    ULONG ibDw[BC250_IB_PROBE_DWORDS];
    LARGE_INTEGER probeStart = KeQueryPerformanceCounter(NULL);

    /* Before the ring packet. The winsys reads the BO through VidMm's CPU mapping. This
     * reads the system page the PTE names, at the IB's own offset, which is what the CP
     * fetches. The +32 and +56 lines are the M127 window. They are bytes in DRAM, not yet
     * a claim about which packet the CP executed. PASSIVE_LEVEL. */
    ibMapped = VidMmProbeIb(Wddm->Device, RootPhysical, IbVa, &ibLeaf, &ibPhys, &ibSystem, ibDw);
    GuardLog("wddm: umd ib 0x%llX %lu bytes -> %s 0x%llX%s leaf 0x%llX dram %08lX %08lX %08lX %08lX",
             IbVa, IbBytes, ibMapped ? "phys" : "UNMAPPED", ibPhys,
             ibMapped ? (ibSystem ? " system" : " vram") : "", ibLeaf, ibDw[0], ibDw[1], ibDw[2], ibDw[3]);
    if (ibMapped && ibSystem && (IbVa & (PAGE_SIZE - 1)) == 0)
    {
        ULONG slice;
        static const ULONG slices[] = { 32u, 56u, 158u, 166u, 176u, 184u, 192u, 200u, 208u, 216u, 224u, 232u };
        if (IbBytes > 32u * 4u)
            GuardLog("wddm: umd ib +32 %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX",
                     ibDw[32], ibDw[33], ibDw[34], ibDw[35], ibDw[36], ibDw[37], ibDw[38], ibDw[39]);
        if (IbBytes > 56u * 4u)
            GuardLog("wddm: umd ib +56 %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX",
                     ibDw[56], ibDw[57], ibDw[58], ibDw[59], ibDw[60], ibDw[61], ibDw[62], ibDw[63]);
        for (slice = 2; slice < sizeof(slices) / sizeof(slices[0]); slice++)
        {
            ULONG at = slices[slice];
            if (IbBytes < (at + 8u) * 4u || at + 8u > BC250_IB_PROBE_DWORDS)
                continue;
            GuardLog("wddm: umd ib +%lu %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX",
                     at, ibDw[at], ibDw[at + 1], ibDw[at + 2], ibDw[at + 3],
                     ibDw[at + 4], ibDw[at + 5], ibDw[at + 6], ibDw[at + 7]);
        }
        {
            u32 lo = 0, hi = 0, hiWritten = 0, ndw;
            u64 shaderVa = 0;
            ULONGLONG sLeaf = 0, sPhys = 0;
            BOOLEAN sSystem = FALSE, sMapped;

            ndw = IbBytes / 4u;
            if (ndw > BC250_IB_PROBE_DWORDS) ndw = BC250_IB_PROBE_DWORDS;
            if (bc250_pm4_shader_addr((const u32 *)ibDw, ndw, &shaderVa, &lo, &hi, &hiWritten))
            {
                /* Reuses ibDw. The slices above have already been logged. */
                sMapped = VidMmProbeIb(Wddm->Device, RootPhysical, shaderVa, &sLeaf, &sPhys, &sSystem, ibDw);
                GuardLog("wddm: shader 0x%llX lo %08X hi %08X%s -> %s 0x%llX%s leaf 0x%llX dram %08lX %08lX %08lX %08lX",
                         shaderVa, lo, hi, hiWritten ? "" : " (hi not in packet)",
                         sMapped ? "phys" : "UNMAPPED", sPhys,
                         sMapped ? (sSystem ? " system" : " vram") : "", sLeaf,
                         ibDw[0], ibDw[1], ibDw[2], ibDw[3]);
            }
        }
    }

    InterlockedAdd64(&Wddm->UmdProbeTicks, KeQueryPerformanceCounter(NULL).QuadPart - probeStart.QuadPart);
    InterlockedIncrement(&Wddm->UmdProbeCalls);
}

// SubmitCommandVirtual permits STATUS_INVALID_PARAMETER for malformed private data.
// The OS faults that calling device. Ordered bookkeeping below retires its rejected
// fence only after previous work; no DMA_COMPLETED interrupt is invented for it.
static NTSTATUS WddmSubmitUmdImpl(_Inout_ BC250_DEVICE* Device, _In_opt_ BC250_WDDM* Wddm, _In_ const BC250_WDDM_OBJECT* Context,
                          _In_ const DXGKARG_SUBMITCOMMANDVIRTUAL* Submit, UINT Node)
{
    struct umd_submit_view ib;
    BC250_GFX_IB_DESC submitIbs[UMD_BLOB_SUBMIT_MAX_IBS];
    unsigned umdLen = Submit->DmaBufferUmdPrivateDataSize;
    unsigned bufLen = Submit->DmaBufferPrivateDataSize;
    const void* bytes = Submit->pDmaBufferPrivateData;
    int st = UMD_BLOB_TOO_SMALL;
    const char* why;
    unsigned i;
    ULONGLONG hipId = 0;
    NTSTATUS journalStatus, status = STATUS_INVALID_DEVICE_STATE;
    BOOLEAN ringNode;

    C_ASSERT(UMD_BLOB_SUBMIT_MAX_IBS == BC250_GFX_SUBMIT_MAX_IBS);
    if (Device == NULL || Device->Profile == NULL || !Bc250UmdSubmitFamilySupported(Device->Profile->GcVersion))
    {
        ULONG gcVersion = (Device != NULL && Device->Profile != NULL) ? Device->Profile->GcVersion : 0u;
        GuardLog("wddm: virtual UMD submission fence %u refused, unsupported gc 0x%08X",
                 Submit->SubmissionFenceId, gcVersion);
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(&ib, sizeof(ib));
    if (bytes != NULL && umdLen != 0 && umdLen <= bufLen)
        st = UmdBlobParseSubmit(bytes, umdLen, &ib);
    // The IB nodes are node 0 and, when it exists, node 2; each runs one IP (UmdBlobIpRunsOnNode).
    ringNode = Node == BC250_WDDM_NODE_3D ||
               (Node == BC250_WDDM_NODE_COMPUTE && Wddm != NULL && Wddm->NodeCount > BC250_WDDM_NODE_COMPUTE);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Device->PhoenixKmd != NULL) {
        NTSTATUS phxStatus;
        if (Context == NULL || !ringNode || bytes == NULL || umdLen == 0 || umdLen > bufLen)
            return STATUS_INVALID_PARAMETER;
        if (!PhoenixKmdIsLiveWddm(Device)) {
            WddmFailSubmission(Device, Submit->SubmissionFenceId, Node);
            return STATUS_SUCCESS;
        }
        if (Wddm != NULL && Node < BC250_WDDM_NODE_COUNT_MAX) {
            KIRQL irql;
            BOOLEAN closed;
            KeAcquireSpinLock(&Wddm->Lock, &irql);
            closed = (Wddm->Stopping || Wddm->WatchdogFaulted[Node] ||
                      Wddm->AdapterResetWindow != 0 ||
                      Wddm->Recovery[Node].ResetActive != 0 ||
                      !PhoenixKmdIsLiveWddm(Device)) ? TRUE : FALSE;
            KeReleaseSpinLock(&Wddm->Lock, irql);
            if (closed) {
                WddmFailSubmission(Device, Submit->SubmissionFenceId, Node);
                return STATUS_SUCCESS;
            }
        }
        phxStatus = PhoenixWddmSubmitUmd(Device, Node, Context->RootPhysical, Context->Serial,
                                         &Context->HipJournalOwner, bytes, umdLen, Submit->SubmissionFenceId);
        if (phxStatus == STATUS_INVALID_PARAMETER)
            return STATUS_INVALID_PARAMETER;
        if (!NT_SUCCESS(phxStatus)) {
            if (Wddm != NULL && Bc250LogFirst(InterlockedIncrement(&Wddm->UmdSubmitSoft), 128))
                GuardLog("wddm: phoenix umd submit fence %u node %u failed 0x%08X",
                         Submit->SubmissionFenceId, Node, (ULONG)phxStatus);
            WddmFailSubmission(Device, Submit->SubmissionFenceId, Node);
        } else if (Wddm != NULL && Bc250LogFirst(InterlockedIncrement(&Wddm->UmdSubmitHw), 128)) {
            GuardLog("wddm: phoenix umd submit fence %u node %u ok", Submit->SubmissionFenceId, Node);
        }
        return STATUS_SUCCESS;
    }
#endif
    if (st != UMD_BLOB_OK || ib.num_ibs == 0 || ib.num_ibs > UMD_BLOB_SUBMIT_MAX_IBS ||
        !ringNode || !UmdBlobIpRunsOnNode(ib.ip_type, Node))
    {
        GuardLog("wddm: malformed virtual UMD submission fence %u rejected (blob %d, ibs %u, node %u)",
                 Submit->SubmissionFenceId, st, ib.num_ibs, Node);
        return STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < ib.num_ibs; i++)
    {
        submitIbs[i].GpuAddress = ib.ibs[i].va;
        submitIbs[i].SizeBytes = ib.ibs[i].bytes;
    }

    if (Context == NULL) return STATUS_INVALID_PARAMETER;
    journalStatus = HipJournalBind(&Context->HipJournalOwner, ib.ib_va, ib.fence_va, ib.fence_value,
                                   Submit->SubmissionFenceId, ib.ib_bytes, &hipId);
    // HipJournalBind also answers STATUS_INVALID_DEVICE_STATE (an owner no longer registered), and this DDI may
    // fail with STATUS_INVALID_PARAMETER only: any other failure is a bugcheck. Both mean this device's submission
    // is refused, so it gets the malformed blob's answer (tools/quality/ddi_returns.py checks the chain).
    if (!NT_SUCCESS(journalStatus))
    {
        GuardLog("wddm: virtual UMD submission fence %u refused by the HIP journal (0x%08X)",
                 Submit->SubmissionFenceId, journalStatus);
        return STATUS_INVALID_PARAMETER;
    }

    // The 64 KB ring holds 64 aligned 256-dw slots (driver/shim/bc250_ring.c, bc250_ring_has_space) and the completion
    // queue BC250_GFX_PENDING_MAX. A UMD submit that arrives while either one is full - behind presents,
    // or with dxgkrnl pipelining packets - must not be retired here: dxgkrnl
    // would signal the monitored fence for an IB the GPU never fetched. This DDI is PASSIVE_LEVEL, so it waits.
    if (Context->RootPhysical == 0) why = "no root";
    else if (Wddm == NULL) why = "no adapter";
    else if (KeGetCurrentIrql() != PASSIVE_LEVEL) why = "irql";
    else
    {
        // These CPU mappings and DRAM reads diagnose packet contents; they do not
        // validate or synchronize submission. Keep them optional for performance runs.
        if (Wddm->TraceUmdProbes)
            WddmTraceUmdSubmitProbe(Wddm, Context->RootPhysical, ib.ib_va, ib.ib_bytes);

        status = WddmSubmitHeld(Device, Context, submitIbs, ib.num_ibs, Submit->SubmissionFenceId, Node, hipId, "umd");
        if (NT_SUCCESS(status))
        {
            if (Bc250LogFirst(InterlockedIncrement(&Wddm->UmdSubmitHw), 128))
                GuardLog("wddm: umd submit fence %u ib 0x%llX %lu bytes (%u ibs)", Submit->SubmissionFenceId,
                         ib.ib_va, ib.ib_bytes, ib.num_ibs);
            return STATUS_SUCCESS;
        }
        why = "ring refused";
    }
    if (Wddm != NULL && Bc250LogFirst(InterlockedIncrement(&Wddm->UmdSubmitSoft), 128))
        GuardLog("wddm: umd submit fence %u not run: %s 0x%08X (%u ibs, private %u/%u, first 0x%08lX)",
                 Submit->SubmissionFenceId, why, status, ib.num_ibs, umdLen, bufLen, UmdBlobFirstWord(bytes, umdLen));
    WddmFailSubmission(Device, Submit->SubmissionFenceId, Node);
    HipJournalFailed(hipId, STATUS_DEVICE_NOT_READY);
    return STATUS_SUCCESS;
}

static void WddmPresentBlit(BC250_WDDM_OBJECT* Context, const DXGKARG_PRESENT* Present);

// Aggregate host-side elapsed time, not GPU execution time. QPC ticks and frequency
// are logged separately so analysis needs no rounding or overflow-prone conversion.
static NTSTATUS WddmSubmitUmd(_Inout_ BC250_DEVICE* Device, _In_opt_ BC250_WDDM* Wddm,
                          _In_ const BC250_WDDM_OBJECT* Context,
                          _In_ const DXGKARG_SUBMITCOMMANDVIRTUAL* Submit, UINT Node)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    LARGE_INTEGER start = KeQueryPerformanceCounter(NULL);
    NTSTATUS status;
#endif

    if (Context->ComputeContext) DpmComputeWork(&Device->Dpm);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    status = WddmSubmitUmdImpl(Device, Wddm, Context, Submit, Node);
    if (Wddm != NULL)
    {
        InterlockedAdd64(&Wddm->UmdSubmitTicks, KeQueryPerformanceCounter(NULL).QuadPart - start.QuadPart);
        InterlockedIncrement(&Wddm->UmdProfileCalls);
    }
    return status;
#else
    return WddmSubmitUmdImpl(Device, Wddm, Context, Submit, Node);
#endif
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab flavour only: the inputs of the first RenderGdi calls, written so that a host replay can build the same DMA
// buffer through the same translation code, and the FNV-1a 64 hash of the dwords the call wrote, which the replay
// must reproduce. With the GPU addresses of the window, the code block and every bound surface in the log, the
// fault page and the IB1 base of a timeout snapshot can be placed. The release flavour compiles none of this.
#define BC250_GDI_DIAG_CALLS 12
#define BC250_GDI_DIAG_RECTS 32u
#define BC250_GDI_DIAG_SUBMITS 16

static ULONGLONG WddmGdiDiagHash(_In_reads_(Dwords) const unsigned int* Out, unsigned int Dwords)
{
    ULONGLONG hash = 0xCBF29CE484222325ull;
    unsigned int i, b;
    for (i = 0; i < Dwords; i++)
        for (b = 0; b < 4u; b++) { hash ^= (Out[i] >> (8u * b)) & 0xFFu; hash *= 0x100000001B3ull; }
    return hash;
}

// Each line stays inside the log ring's 159 characters at the widest printing of its fields (BD-070,
// tools/quality/guardlog_width.py), so a call takes two lines and a command five plus its surfaces and rectangles.
static void WddmGdiDiagCall(LONG64 Call, ULONGLONG Ib, const void* Out, UINT DmaSize, int Place,
                            const BC250_GDI_DMA_CLAIM* Claim, unsigned int Capacity, UINT Bytes,
                            unsigned int Planned, UINT ListSize)
{
    if (Call > BC250_GDI_DIAG_CALLS) return;
    GuardLog("wddm: gdi diag c%lu ib 0x%llX lo 0x%X dma %u place %d ahead %u room %u", (ULONG)Call, Ib,
             (UINT)((ULONG_PTR)Out & 0xFFFu), DmaSize, Place, Claim->Ahead, Claim->Room);
    GuardLog("wddm: gdi diag c%lu cap %u len %u subs %u list %u", (ULONG)Call, Capacity, Bytes, Planned, ListSize);
}

// One drawn command: the flattened operation with its allocation-list indices as the call gave them, each bound
// surface with the list entry's segment and write bit, and the sub-rectangles two to a line.
static void WddmGdiDiagCommand(LONG64 Call, UINT Index, const BC250_GDI_OP* Raw, const BC250_GDI_OP* Bound,
                               const DXGK_ALLOCATIONLIST* List, UINT ListSize, const BC250_GDI_SURFACE* Surfaces,
                               const ULONGLONG* Vas, UINT Slots, const RECT* SubRects, UINT SubCount)
{
    UINT originals[BC250_GDI_BIND_SLOTS] = {0}, have[BC250_GDI_BIND_SLOTS] = {0}, i;
    ULONG c = (ULONG)Call;

    if (Call > BC250_GDI_DIAG_CALLS) return;
    GuardLog("wddm: gdi diag c%lu k%u op %u ix %u %u %u %u rop 0x%X r3 0x%X col 0x%X 0x%X", c, Index, Raw->OpCode,
             Raw->DstAllocationIndex, Raw->SrcAllocationIndex, Raw->AlphaSurfAllocationIndex,
             Raw->GammaSurfAllocationIndex, Raw->Rop, Raw->Rop3, Raw->Color, Raw->Color2);
    GuardLog("wddm: gdi diag c%lu k%u D %d %d %d %d S %d %d %d %d", c, Index, Raw->DstRect.Left, Raw->DstRect.Top,
             Raw->DstRect.Right, Raw->DstRect.Bottom, Raw->SrcRect.Left, Raw->SrcRect.Top, Raw->SrcRect.Right,
             Raw->SrcRect.Bottom);
    GuardLog("wddm: gdi diag c%lu k%u gam %u ao %d %d sca %u sha %u ha %u", c, Index, Raw->Gamma,
             Raw->DstToAlphaOffsetX, Raw->DstToAlphaOffsetY, Raw->SourceConstantAlpha, Raw->SourceHasAlpha,
             Raw->HonorAlpha);
    GuardLog("wddm: gdi diag c%lu k%u mode %u mx %u my %u sp %u dp %u ap %u n %u", c, Index, Raw->Mode, Raw->MirrorX,
             Raw->MirrorY, Raw->SrcPitch, Raw->DstPitch, Raw->AlphaSurfPitch, SubCount);
    // Which list index each slot came from: the bind rewrote the indices of Bound to slots.
    if (Bound->DstAllocationIndex < BC250_GDI_BIND_SLOTS)
    { originals[Bound->DstAllocationIndex] = Raw->DstAllocationIndex; have[Bound->DstAllocationIndex] = 1; }
    if (Bc250GdiOpHasSource(Raw->OpCode) && Bound->SrcAllocationIndex < BC250_GDI_BIND_SLOTS)
    { originals[Bound->SrcAllocationIndex] = Raw->SrcAllocationIndex; have[Bound->SrcAllocationIndex] = 1; }
    if (Raw->OpCode == BC250_GDIOP_CLEARTYPEBLEND && Bound->AlphaSurfAllocationIndex < BC250_GDI_BIND_SLOTS)
    { originals[Bound->AlphaSurfAllocationIndex] = Raw->AlphaSurfAllocationIndex; have[Bound->AlphaSurfAllocationIndex] = 1; }
    if (Raw->OpCode == BC250_GDIOP_CLEARTYPEBLEND && Raw->Gamma != BC250_GDI_INVALID_GAMMA &&
        Bound->GammaSurfAllocationIndex < BC250_GDI_BIND_SLOTS)
    { originals[Bound->GammaSurfAllocationIndex] = Raw->GammaSurfAllocationIndex; have[Bound->GammaSurfAllocationIndex] = 1; }
    for (i = 0; i < Slots && i < BC250_GDI_BIND_SLOTS; i++)
    {
        UINT seg = 0, write = 0;
        if (have[i] && originals[i] < ListSize) { seg = List[originals[i]].SegmentId; write = List[originals[i]].WriteOperation; }
        GuardLog("wddm: gdi diag c%lu k%u s%u ix %u seg %u wr %u type %u %ux%u pitch %u", c, Index, i,
                 have[i] ? originals[i] : 0xFFFFFFFFu, seg, write, Surfaces[i].Type, Surfaces[i].Width,
                 Surfaces[i].Height, Surfaces[i].Pitch);
        GuardLog("wddm: gdi diag c%lu k%u s%u bpp %u rf %u bytes %llu va 0x%llX", c, Index, i, Surfaces[i].Bpp,
                 Surfaces[i].RedFirst, Surfaces[i].Bytes, Vas[i]);
    }
    for (i = 0; i < SubCount && i < BC250_GDI_DIAG_RECTS; i += 2u)
    {
        RECT r[2] = {{0}};
        UINT j, n = SubCount - i < 2u ? SubCount - i : 2u;
        for (j = 0; j < n; j++) r[j] = SubRects[i + j];
        GuardLog("wddm: gdi diag c%lu k%u r%u %u %d %d %d %d %d %d %d %d", c, Index, i, n, r[0].left, r[0].top,
                 r[0].right, r[0].bottom, r[1].left, r[1].top, r[1].right, r[1].bottom);
    }
    if (SubCount > BC250_GDI_DIAG_RECTS)
        GuardLog("wddm: gdi diag c%lu k%u %u sub-rectangles not logged", c, Index, SubCount - BC250_GDI_DIAG_RECTS);
}

static void WddmGdiDiagEnd(_In_ const BC250_WDDM* Wddm, LONG64 Call, const BC250_GDI_BATCH* Batch, unsigned int Used,
                           ULONGLONG Hash, unsigned int Committed, LONG64 Skipped)
{
    if (Call > BC250_GDI_DIAG_CALLS) return;
    GuardLog("wddm: gdi diag c%lu end used %u committed %u code 0x%llX disp %u rows %u fall %u", (ULONG)Call, Used,
             Committed, Batch->CodeVa, Batch->Dispatches, Batch->RowItems, Batch->Fallbacks);
    GuardLog("wddm: gdi diag c%lu hash 0x%016llX lab-skipped %lld lab-dropped %lld", (ULONG)Call, Hash, Skipped,
             Wddm->LabGdiDispatchDrops);
}
#endif

static NTSTATUS Bc250WddmSubmitCommandVirtualImpl(_In_ const HANDLE hAdapter,
                                              _In_ const DXGKARG_SUBMITCOMMANDVIRTUAL* pSubmitCommand)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BC250_WDDM_OBJECT* context = WddmObject(pSubmitCommand->hContext, BC250_WDDM_MAGIC_CONTEXT);
    UINT node = (context != NULL) ? context->NodeOrdinal : pSubmitCommand->NodeOrdinal;
    BOOLEAN first;

    // The first few calls of each NODE, not of the DDI. Until E24 run 006 this logged the first few calls full
    // stop, and the desktop's own presents on node 0 spent that budget in the first five seconds of the run - so
    // the node-1 paging submissions that arrived a minute later left no trace whatsoever, and the summary's
    // "0 hardware submitted" could not be told apart from "dxgkrnl never submitted anything" (facts M110). The
    // same shape BuildPagingBuffer already uses for its own operations, and for the same reason.
    {
        LONG calls = (wddm != NULL && node < RTL_NUMBER_OF(wddm->SubmitNodeSeen))
            ? InterlockedIncrement(&wddm->SubmitNodeSeen[node])
            : 0;
        first = Bc250LogFirst(calls, BC250_WDDM_LOG_CALLS) && KeGetCurrentIrql() <= DISPATCH_LEVEL;
    }
    (void)WddmFirstCalls(wddm, WddmDdiSubmitCommandVirtual);    // the DDI's own call count, logging aside
    if (wddm != NULL && node < BC250_WDDM_NODE_COUNT_MAX) InterlockedIncrement(&wddm->PagingVirtualSubmits[node]);
    // Rule 3 of gdi_batch.h: the DMA buffer of this submission is on its way to the ring as one
    // indirect buffer, so the next RenderGdi call into it starts its fill again. Only the buffer
    // this submission names is released, by its own address range, because a submission of one
    // buffer says nothing about the content of another (review r4, section 2).
    if (context != NULL && context->GdiContext && wddm != NULL)
    {
        KIRQL irql;
        unsigned int freed, claimed = 0;

        KeAcquireSpinLock(&context->GdiDmaLock, &irql);
        freed = Bc250GdiDmaSubmitted(&context->GdiDma, pSubmitCommand->DmaBufferVirtualAddress,
                                     pSubmitCommand->DmaBufferSize, &claimed);
        KeReleaseSpinLock(&context->GdiDmaLock, irql);
        if (freed != 0) InterlockedAdd64(&wddm->GdiRenderDmaSubmitted, (LONG64)freed);
        // A buffer this submission names with a RenderGdi call of ours still translating into it.
        // The slot stays, so that call's publication cannot land in another buffer's record.
        if (claimed != 0) InterlockedAdd64(&wddm->GdiRenderDmaRaced, (LONG64)claimed);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        {
            LONG n = InterlockedIncrement(&wddm->LabGdiSubmits);
            // Lab flavour: each early GDI submission and whether its address range released a RenderGdi window.
            if (Bc250LogFirst(n, BC250_GDI_DIAG_SUBMITS))
                GuardLog("wddm: gdi diag submit%ld fence %u node %u flags 0x%08X va 0x%llX size %u freed %u raced %u",
                         n, pSubmitCommand->SubmissionFenceId, node, pSubmitCommand->Flags.Value,
                         (ULONGLONG)pSubmitCommand->DmaBufferVirtualAddress, pSubmitCommand->DmaBufferSize, freed,
                         claimed);
        }
#endif
    }
    if (first)
        GuardLog("wddm: SubmitCommandVirtual fence %u node %u flags 0x%08X va 0x%llX size %u",
                 pSubmitCommand->SubmissionFenceId, node, pSubmitCommand->Flags.Value,
                 (ULONGLONG)pSubmitCommand->DmaBufferVirtualAddress, pSubmitCommand->DmaBufferSize);

    // WDDM 2.9 IOMMU exclusive-access guard: never touch GPU hardware while an exclusive window
    // or post-exclusive recovery is active. DxgkDdiSubmitCommandVirtual may only fail with
    // STATUS_INVALID_PARAMETER, so keep the non-malformed runtime refusal contract (WddmFailSubmission).
    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0)
    {
        if (pSubmitCommand->DmaBufferSize != 0 || pSubmitCommand->DmaBufferUmdPrivateDataSize != 0 ||
            pSubmitCommand->Flags.Present || (context != NULL && context->UmdContext))
            WddmFailSubmission(device, pSubmitCommand->SubmissionFenceId, node);
        else
            WddmCompleteSoftware(device, pSubmitCommand->SubmissionFenceId, node);
        return STATUS_SUCCESS;
    }

    // Node 1 retrieves commands only from this submission's OS-owned private buffer.
    // The record headers bind addresses to byte ranges; there is no global lookup/clamping.
    // BD-167 (V2/G2): the node-1 paging arm runs an OS-owned paging buffer at the context's root. Paging is
    // VidMm's own work, so the context must be a SystemContext, not merely "non-UMD with empty private data";
    // a non-system context that reaches node 1 falls through and is refused below (WddmFailSubmission).
    if (node == BC250_WDDM_NODE_COPY && wddm != NULL && wddm->NodeCount > BC250_WDDM_NODE_COPY &&
        context != NULL && !context->UmdContext && context->SystemContext &&
        pSubmitCommand->DmaBufferUmdPrivateDataSize == 0 &&
        pSubmitCommand->DmaBufferSize != 0 && KeGetCurrentIrql() <= APC_LEVEL)
    {
        // Before the submit: a submit that goes to the hardware at once stamps the sequence by this fence.
        PagingJournalStampFence(device,pSubmitCommand->DmaBufferVirtualAddress,pSubmitCommand->DmaBufferSize,
                                pSubmitCommand->SubmissionFenceId);
        if (WddmSubmitPagingHardwareRoot(device,wddm,pSubmitCommand->pDmaBufferPrivateData,
                pSubmitCommand->DmaBufferPrivateDataSize,pSubmitCommand->DmaBufferVirtualAddress,
                pSubmitCommand->DmaBufferSize,TRUE,pSubmitCommand->SubmissionFenceId,context->RootPhysical)) return STATUS_SUCCESS;
        InterlockedIncrement(&wddm->PagingVirtualUnmapped);
    }

    // Driver-generated GPU Present must be recognized before UMD BC2S dispatch.
    // The record is OS-owned private data, with an exact VA/length binding. No
    // malformed BGP1 can fall through to BC2S or CPU E26P completion.
    // M656: even a non-UMD Present reports our consumed24-byte private record
    // as DmaBufferUmdPrivateDataSize. It is not required to be zero here.
    // Accept exactly the producer's record span, never arbitrary UMD data.
    if (pSubmitCommand->Flags.Present && pSubmitCommand->pDmaBufferPrivateData != NULL &&
        pSubmitCommand->DmaBufferPrivateDataSize >= sizeof(ULONG) &&
        *(const ULONG*)pSubmitCommand->pDmaBufferPrivateData == BC250_GFX_PRESENT_MAGIC)
    {
        if (wddm == NULL || !wddm->GpuPresentGate || context == NULL || context->UmdContext ||
            node != BC250_WDDM_NODE_3D || context->RootPhysical == 0 ||
            KeGetCurrentIrql() > APC_LEVEL ||
            !Bc250GfxPresentSubmitMatches(pSubmitCommand->pDmaBufferPrivateData,
                pSubmitCommand->DmaBufferPrivateDataSize, pSubmitCommand->DmaBufferUmdPrivateDataSize,
                pSubmitCommand->DmaBufferVirtualAddress, pSubmitCommand->DmaBufferSize)) {
            LONG64 rejected = wddm ? InterlockedIncrement64(&wddm->GpuPresentSubmitRejected) : 0;
            // DWM026 built valid-looking IB spans but failed admission. Keep the
            // original checks; expose every input before changing any contract.
            if (rejected > 0 && rejected <= 16 && KeGetCurrentIrql() <= DISPATCH_LEVEL) {
                ULONG words[BC250_GFX_PRESENT_RECORD_BYTES / sizeof(ULONG)] = {0};
                if (pSubmitCommand->DmaBufferPrivateDataSize >= sizeof(words))
                    RtlCopyMemory(words, pSubmitCommand->pDmaBufferPrivateData, sizeof(words));
                GuardLog("wddm: GPU Present reject%lld ctx%p fence%llu node%u irql%u",
                    rejected, (void*)context, pSubmitCommand->SubmissionFenceId,
                    node, (UINT)KeGetCurrentIrql());
                GuardLog("wddm: GPU Present reject%lld gate%u umd%u root%llX private%u umdprivate%u",
                    rejected, (UINT)wddm->GpuPresentGate, context ? (UINT)context->UmdContext : 0,
                    context ? context->RootPhysical : 0,
                    pSubmitCommand->DmaBufferPrivateDataSize, pSubmitCommand->DmaBufferUmdPrivateDataSize);
                GuardLog("wddm: GPU Present reject%lld va%llX bytes%u match%u",
                    rejected, pSubmitCommand->DmaBufferVirtualAddress, pSubmitCommand->DmaBufferSize,
                    (UINT)Bc250GfxPresentMatches(pSubmitCommand->pDmaBufferPrivateData,
                        pSubmitCommand->DmaBufferPrivateDataSize, pSubmitCommand->DmaBufferVirtualAddress,
                        pSubmitCommand->DmaBufferSize));
                GuardLog("wddm: GPU Present reject%lld words %08X %08X %08X %08X %08X %08X",
                    rejected, words[0], words[1], words[2], words[3], words[4], words[5]);
            }
            return STATUS_INVALID_PARAMETER;
        }
        if (WddmSubmitHeldHardware(device,context,
                pSubmitCommand->DmaBufferVirtualAddress,pSubmitCommand->DmaBufferSize,
                pSubmitCommand->SubmissionFenceId,node,"present")) {
            if (InterlockedIncrement64(&wddm->GpuPresentSubmits)<=16)
            {
                GuardLog("wddm: GPU Present submit ctx%p fence%llu va%llX bytes%u",
                    (void*)context,pSubmitCommand->SubmissionFenceId,
                    pSubmitCommand->DmaBufferVirtualAddress,pSubmitCommand->DmaBufferSize);
                GuardLog("wddm: GPU Present submitted ctx%p fence%llu root%llX node%u",
                    (void*)context,pSubmitCommand->SubmissionFenceId,context->RootPhysical,node);
            }
            return STATUS_SUCCESS;
        }
        InterlockedIncrement64(&wddm->GpuPresentSubmitFailed);
        WddmFailSubmission(device,pSubmitCommand->SubmissionFenceId,node);
        return STATUS_SUCCESS; // preserve the existing nonempty-work recovery contract
    }

    // M8. A UMD context's packet is the IB in its BC2S blob, not the DMA buffer a present uses. Handled
    // here, before stage C, so a UMD submit can never fall through onto DmaBufferVirtualAddress. One IB
    // takes the same gated gfx-ring path. Unsupported multi-IB packets are rejected before dispatch.
    if (context != NULL && context->UmdContext)
    {
        return WddmSubmitUmd(device, wddm, context, pSubmitCommand, node);
    }

    // Only driver-built, non-UMD present packets enter the CPU presentation path.
    // The scheduler has selected this context's root. Residency is owned by the
    // device residency list, not the Present allocation list. CDD/system callers
    // must retain both surfaces there through completion. Complete the fence only
    // after all copied rows are visible.
    // BD-167 (V2): authenticate driver-built E26P packets via per-adapter kernel PresentPacketCookie
    // (never exposed to user mode) so user-mode BLT-model non-UMD Present contexts work alongside
    // SystemContext/GdiContext without allowing user-mode forgery.
    if (wddm != NULL && context != NULL && !context->UmdContext &&
        pSubmitCommand->Flags.Present &&
        pSubmitCommand->DmaBufferUmdPrivateDataSize == 0 &&
        pSubmitCommand->pDmaBufferPrivateData != NULL &&
        pSubmitCommand->DmaBufferPrivateDataSize >= sizeof(BC250_PRESENT_PACKET))
    {
        const BC250_PRESENT_PACKET* packet = (const BC250_PRESENT_PACKET*)pSubmitCommand->pDmaBufferPrivateData;
        if (packet->Magic == BC250_PRESENT_PACKET_MAGIC &&
            packet->Cookie != 0 && packet->Cookie == wddm->PresentPacketCookie &&
            packet->RectCount != 0 && packet->RectCount <= BC250_PRESENT_PACKET_RECTS)
        {
            DXGKARG_PRESENT present;
            RtlZeroMemory(&present, sizeof(present));
            present.Flags.Blt = 1;
            present.pAllocationInfo = (DXGK_PRESENTALLOCATIONINFO*)packet->Allocations;
            present.SrcRect = packet->SrcRect;
            present.DstRect = packet->DstRect;
            present.SubRectCnt = packet->RectCount;
            present.pDstSubRects = packet->Rects;
            WddmPresentBlit(context, &present);
            KeMemoryBarrier();
            WddmCompleteSoftware(device, pSubmitCommand->SubmissionFenceId, node);
            return STATUS_SUCCESS;
        }
    }

    // E26 packets are CPU commands, never GFX IBs, even if malformed.
    // An empty inert Present (e.g. non-Blt Present, or Blt Present when GpuPresentGate and BlitGate are both closed
    // after an unclean boot) has nothing to execute and completes in software rather than killing the device.
    if (pSubmitCommand->Flags.Present)
    {
        if (pSubmitCommand->DmaBufferSize == 0 && pSubmitCommand->DmaBufferUmdPrivateDataSize == 0)
        {
            WddmCompleteSoftware(device, pSubmitCommand->SubmissionFenceId, node);
            return STATUS_SUCCESS;
        }
        GuardLog("wddm: malformed virtual present rejected");
        return STATUS_INVALID_PARAMETER;
    }

    // Stage C. An empty DMA buffer (every Present of stage A's inert DDI) has nothing to run; one with bytes in it
    // goes to the ring if the GPU is up (EnableGpuSubmit, stage 8, IH) and the context has a root.
    // A refused nonempty command remains outstanding for recovery; only empty work completes in software.
    // node == BC250_WDDM_NODE_3D: this hardware path is GfxSubmitIbs's, the gfx ring at a VMID gfx.c chooses, and it stays
    // node 0's alone - node 1 has its own arm above, its own ring (SDMA0, no VMID) and its own failure counters.
    // Through the held submission, as a Present: the ring may hold another job (DWM's composition or an earlier GDI
    // buffer) when this packet arrives, and that is pressure to wait out, not a refusal.
    if (node == BC250_WDDM_NODE_3D && pSubmitCommand->DmaBufferSize != 0 && context != NULL && context->RootPhysical != 0 &&
        device->Wddm != NULL && device->Profile != NULL &&
        Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile) && KeGetCurrentIrql() <= APC_LEVEL &&
        WddmSubmitHeldHardware(device, context,
                               (ULONGLONG)pSubmitCommand->DmaBufferVirtualAddress, pSubmitCommand->DmaBufferSize,
                               pSubmitCommand->SubmissionFenceId, node, "kernel"))
        return STATUS_SUCCESS;
    if (pSubmitCommand->DmaBufferSize != 0)
        WddmFailSubmission(device,pSubmitCommand->SubmissionFenceId,node);
    else WddmCompleteSoftware(device,pSubmitCommand->SubmissionFenceId,node);
    return STATUS_SUCCESS;
}

static DXGKDDI_SUBMITCOMMANDVIRTUAL Bc250WddmSubmitCommandVirtual;
static NTSTATUS Bc250WddmSubmitCommandVirtual(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SUBMITCOMMANDVIRTUAL* pSubmitCommand)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    BC250_WDDM_OBJECT* context;
    UINT node;
    BOOLEAN tracked, admitted = TRUE;
    NTSTATUS status;
    KIRQL irql;
    ProgressEnterInput(ProgressSiteSubmitCommandVirtual, (LONG)pSubmitCommand->SubmissionFenceId);    // before WddmObject: its list walk counts as inside
    context = WddmObject(pSubmitCommand->hContext, BC250_WDDM_MAGIC_CONTEXT);
    node = context != NULL ? context->NodeOrdinal : pSubmitCommand->NodeOrdinal;
    tracked = wddm != NULL && node < BC250_WDDM_NODE_COUNT_MAX;
    if (tracked)
    {
        KeAcquireSpinLock(&wddm->Lock, &irql);
        admitted = WddmBeginSubmissionLocked(wddm, node, pSubmitCommand->SubmissionFenceId);
        // Empty as the Impl sees it: no DMA bytes, no UMD record, no present (each of those is work).
        if (!admitted)
            WddmNoteWindowSubmissionLocked(wddm, node, pSubmitCommand->SubmissionFenceId,
                                           pSubmitCommand->DmaBufferSize == 0 &&
                                               pSubmitCommand->DmaBufferUmdPrivateDataSize == 0 &&
                                               !pSubmitCommand->Flags.Present);
        KeReleaseSpinLock(&wddm->Lock, irql);
    }
    if (!admitted) {
        ProgressExit(ProgressSiteSubmitCommandVirtual, (LONG)pSubmitCommand->SubmissionFenceId);
        return STATUS_SUCCESS;
    }
    status = Bc250WddmSubmitCommandVirtualImpl(hAdapter, pSubmitCommand);
    if (tracked)
    {
        KeAcquireSpinLock(&wddm->Lock, &irql);
        if (status == STATUS_INVALID_PARAMETER)
        {
            if (!wddm->RejectedPending[node] ||
                (LONG)(pSubmitCommand->SubmissionFenceId-wddm->RejectedFence[node]) > 0)
                wddm->RejectedFence[node]=pSubmitCommand->SubmissionFenceId;
            wddm->RejectedPending[node]=TRUE;
        }
        wddm->ActiveSubmissions[node]--;
        if (!wddm->Stopping && WddmHasPendingReportLocked(wddm))
            KeInsertQueueDpc(&wddm->ReportDpc, NULL, NULL);
        KeReleaseSpinLock(&wddm->Lock, irql);
    }
    ProgressExit(ProgressSiteSubmitCommandVirtual, (LONG)pSubmitCommand->SubmissionFenceId);
    return status;
}

static DXGKDDI_PREEMPTCOMMAND Bc250WddmPreemptCommand;
static NTSTATUS Bc250WddmPreemptCommand(_In_ const HANDLE hAdapter, _In_ const DXGKARG_PREEMPTCOMMAND* pPreemptCommand)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);

    // Defer notification until the submitted DMA buffer has retired and its completion
    // has been published. Immediate idle reporting was only valid for stage A.
    if (WddmFirstCalls(wddm, WddmDdiPreemptCommand))
        GuardLog("wddm: PreemptCommand fence %u node %u", pPreemptCommand->PreemptionFenceId, pPreemptCommand->NodeOrdinal);
    WddmPreemptFence(device, pPreemptCommand->PreemptionFenceId, pPreemptCommand->NodeOrdinal);
    return STATUS_SUCCESS;
}

// ---- TDR recovery S1: the adapter-wide pair (adapter_reset.h) ------------------------------------------------------
//
// The contract (windows-driver-docs 110f60ea, windows-driver-docs-ddi 7515063):
//   - DxgkDdiResetFromTimeout must leave the GPU reading and writing no memory when it returns success. A failure
//     return is a bug check: 0x116, with the status in parameter 3 (nc-d3dkmddi-dxgkddi_resetfromtimeout.md,
//     bug-check-0x116---video-tdr-failure.md). No other driver thread runs during the call; DPCs and ISRs do
//     (thread-synchronization-and-tdr.md).
//   - After a success, VidMm cleans up (eviction notices: TRANSFER of size 0 and UNMAP_APERTURE_SEGMENT), and then
//     DxgkDdiRestartFromTimeout says the OS will render on the adapter again.
//   - For an adapter-wide reset, the last completed fence of every node advances to the last submitted fence
//     (tdr-changes-in-windows-8.md).
//
// This part has no adapter reset that is measured to work (facts M53, M351), so S1 resets no whole engine block. It
// returns success only when it proves that no engine of this driver has work: every ring's newest sequence retired,
// and three register samples about 1 ms apart with GRBM, CP, CPC and SDMA0 idle (adapter_reset.h). Mode 2 first runs
// the bounded wave kill of hang-recovery.md stage 1 on the IB nodes and, since tester.38, the per-queue reset of each
// ring that the kill did not retire (WddmAdapterQueueResets: KIQ for nodes 0 and 2, SDMA0 for node 1). When the
// proof fails, the call returns the old failure, so a hang never ends worse than before S1.
//
// The render nodes (0 and 2) stay closed from the success to RestartFromTimeout, so that no render work reaches
// the hardware in the cleanup. The paging node (1) opens again at the end of the success, because the cleanup is
// VidMm's paging work: an unmap that this driver held back would leave the GART and VidMm's view apart.

// The witness registers in the order of the BC250_ADAPTER_REG_* indexes. All on the READ_REG list
// (regs.generated.h, gen_regs.py). Reads only.
static const ULONG g_AdapterWitnessRegisters[BC250_ADAPTER_SAMPLE_REGISTERS] = {
    BC250_REG_GC_GRBM_STATUS, BC250_REG_GC_CP_STAT, BC250_REG_GC_CP_CPC_STATUS, BC250_REG_GC_SDMA0_STATUS_REG,
    BC250_REG_GC_SDMA0_GFX_RB_RPTR, BC250_REG_GC_SDMA0_GFX_RB_RPTR_HI, BC250_REG_GC_SDMA0_GFX_RB_WPTR,
    BC250_REG_GC_SDMA0_GFX_RB_WPTR_HI,
};
C_ASSERT(RTL_NUMBER_OF(g_AdapterWitnessRegisters) == BC250_ADAPTER_SAMPLE_REGISTERS);

static void WddmAdapterSample(_In_ const BC250_DEVICE* Device, _Out_ BC250_ADAPTER_SAMPLE* Sample)
{
    unsigned i;
    ULONG value;

    if (!Sample) return;
    RtlZeroMemory(Sample, sizeof(*Sample));
    if (!Device || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return;
    for (i = 0; i < BC250_ADAPTER_SAMPLE_REGISTERS; i++) {
        if (!NT_SUCCESS(MmioRead(Device, g_AdapterWitnessRegisters[i], &value))) continue;
        Sample->Value[i] = (unsigned)value;
        Sample->Read |= 1u << i;
    }
}

// Mode 2: the stage-1 wave kill on one IB node, when the head of its queue is a job that a kill may name. Lock not
// held, PASSIVE_LEVEL. The gates of the node are already closed (WddmAdapterReset). Returns the SQ_CMD writes.
static ULONG WddmAdapterKill(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, UINT Node, _Inout_ ULONG* Micros)
{
    const BC250_GFX_COMPLETION* head;
    ULONG vmid = 0, seq = 0, kills = 0, micros = 0, verdict;
    BOOLEAN wanted;
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    head = Bc250GfxQueueHead(WddmRingQueue(Wddm, Node));
    wanted = head != NULL && head->Node == Node && Bc250KillVmidValid(head->Vmid);
    if (wanted) vmid = head->Vmid;
    KeReleaseSpinLock(&Wddm->Lock, irql);
    if (!wanted) return 0;
    verdict = Node == BC250_WDDM_NODE_COMPUTE ? GfxComputeSoftRecover(Device, vmid, &seq, &kills, &micros) :
              GfxSoftRecover(Device, vmid, &seq, &kills, &micros);
    GuardLog("wddm: adapter reset: node %u kill on vmid %lu: verdict %lu seq %lu, %lu kill(s) in %lu us", Node, vmid,
             verdict, seq, kills, micros);
    *Micros += micros;
    return kills;
}

// Mode 2, after the kills: the queue reset of each ring that still did not retire (adapter_reset.h,
// Bc250AdapterQueueResetPlan; queue-reset.md section 13). Lock not held, PASSIVE_LEVEL, every node closed. The
// verdicts are logged only: the witnesses of step 5 decide, and a reset that failed leaves its ring unretired, so
// the refusal follows as before. Returns the plan that ran (BC250_ADAPTER_QRESET_*), for the record.
static ULONG WddmAdapterQueueResets(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, UINT NodeCount,
                                    _Inout_ ULONG* Micros)
{
    const BC250_GFX_COMPLETION* head;
    BC250_ADAPTER_RINGS rings;
    BOOLEAN sdmaRingInUse = FALSE;
    ULONG gfxVmid = 0, computeVmid = 0, plan, verdict, step, micros;
    int gfxKnown, computeKnown = 0;
    KIRQL irql;

    GfxRingsRetired(Device, &rings, &sdmaRingInUse);
    // The VMID of the head job, as WddmAdapterKill reads it: CP_VMID_RESET and the wave proof name it.
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    head = Bc250GfxQueueHead(WddmRingQueue(Wddm, BC250_WDDM_NODE_3D));
    gfxKnown = head != NULL && head->Node == BC250_WDDM_NODE_3D && Bc250KillVmidValid(head->Vmid);
    if (gfxKnown) gfxVmid = head->Vmid;
    if (NodeCount > BC250_WDDM_NODE_COMPUTE) {
        head = Bc250GfxQueueHead(WddmRingQueue(Wddm, BC250_WDDM_NODE_COMPUTE));
        computeKnown = head != NULL && head->Node == BC250_WDDM_NODE_COMPUTE && Bc250KillVmidValid(head->Vmid);
        if (computeKnown) computeVmid = head->Vmid;
    }
    KeReleaseSpinLock(&Wddm->Lock, irql);
    plan = Bc250AdapterQueueResetPlan(Wddm->AdapterRecovery, Wddm->QueueResetCaps, GuardLabQueueReset(), NodeCount,
                                      &rings, gfxKnown, computeKnown);
    if (plan == 0) return 0;
    GuardLog("wddm: adapter reset: queue reset plan 0x%lX (1 gfx, 2 SDMA0, 4 compute), rings %d%d%d", plan,
             rings.GfxRetired, rings.ComputeRetired, rings.PagingRetired);
    if (plan & BC250_ADAPTER_QRESET_GFX) {
        verdict = GfxQueueReset(Device, gfxVmid, FALSE, &step, &micros);
        *Micros += micros;
        GuardLog("wddm: adapter reset: gfx queue reset of vmid %lu: verdict %lu step %lu, %lu us", gfxVmid, verdict,
                 step, micros);
    }
    if (plan & BC250_ADAPTER_QRESET_COMPUTE) {
        verdict = GfxQueueReset(Device, computeVmid, TRUE, &step, &micros);
        *Micros += micros;
        GuardLog("wddm: adapter reset: compute queue reset of vmid %lu: verdict %lu step %lu, %lu us", computeVmid,
                 verdict, step, micros);
    }
    if (plan & BC250_ADAPTER_QRESET_SDMA) {
        verdict = GfxPagingQueueReset(Device, &step, &micros);
        *Micros += micros;
        GuardLog("wddm: adapter reset: SDMA0 queue reset: verdict %lu step 0x%lX, %lu us", verdict, step, micros);
        // The packet that the hardware had retires now through the normal drain (the fence slot holds its
        // sequence), so that the commit sees no packet in flight. Node 1 is closed: the drain dispatches nothing.
        if (verdict == BC250_HANG_VERDICT_QUEUE_RESET) WddmGpuFencePaging(Device);
    }
    return plan;
}

// The S1 attempt. TRUE: every node is committed and ResetFromTimeout returns success. FALSE: nothing advanced; the
// caller takes the old failure path. PASSIVE_LEVEL (the DDI's level).
static BOOLEAN WddmAdapterReset(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm)
{
    ULONGLONG start = KeQueryInterruptTime();
    ULONGLONG deadline = start + 10000ull * BC250_HANG_ADMISSION_WAIT_MS;
    BC250_ADAPTER_SAMPLE samples[BC250_ADAPTER_SAMPLES];
    BC250_ADAPTER_RINGS rings;
    BOOLEAN sdmaRingInUse = FALSE, signalled = FALSE, begun = FALSE, pagingOpen;
    UINT nodeCount = Wddm->NodeCount < BC250_WDDM_NODE_COUNT_MAX ? Wddm->NodeCount : BC250_WDDM_NODE_COUNT_MAX;
    BOOLEAN computeNode = nodeCount > BC250_WDDM_NODE_COMPUTE;
    UINT n, fence[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    int known[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    ULONG busy = 0, kills = 0, killMicros = 0, micros, seq = 0, qresetPlan = 0, pagingReleased = 0;
    const BC250_GFX_COMPLETION* job;
    const BC250_PAGING_JOB* pagingJob;
    LARGE_INTEGER delay;
    KIRQL irql;
    unsigned i;

    // The attempt is on the disk before anything else, LastPath 2, so a machine that does not survive the call
    // still says that this path ran (LastVerdict 0, Attempts one ahead).
    GuardRecordHangRecoveryPath(BC250_HANG_PATH_ADAPTER, BC250_HANG_VERDICT_PENDING, 0, 0, 0, 0, FALSE);

    // 1. Close every node for the duration, without a health fault of its own. The watchdogs are stopped, so no
    //    private timeout fires while the reset decides. The start witness gets the mark that a recovered reset may
    //    undo (BD-120); a fault that closed it first has cleared that mark and keeps it closed. A ResetEngine
    //    refusal that closed it first (the refusal tail below) is adopted: this close takes the mark for it.
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    for (n = 0; n < nodeCount; n++) Wddm->WatchdogFaulted[n] = TRUE;
    WddmRingTimerCancelLocked(&Wddm->Gfx);
    WddmRingTimerCancelLocked(&Wddm->Compute);
    KeCancelTimer(&Wddm->PagingSubmitTimer);
    StartHealthFaultPendingReset(Device);
    KeReleaseSpinLock(&Wddm->Lock, irql);
    GfxSubmitClose(Device);
    if (computeNode) GfxComputeClose(Device);
    GfxPagingSubmitClose(Device);

    // 2. Retire what arrived late, as ResetEngine does. A ring closed in step 1 dispatches no queued job.
    WddmRingFence(Device, BC250_WDDM_NODE_3D);
    if (computeNode) WddmRingFence(Device, BC250_WDDM_NODE_COMPUTE);
    WddmGpuFencePaging(Device);

    // 3. Begin the reset on every node at once. A report in flight or a submission inside the driver gets the
    //    budget WddmResetAdmit gives it (500 ms, 1 ms steps, no lock across the sleep).
    for (;;) {
        KeAcquireSpinLock(&Wddm->Lock, &irql);
        busy = Wddm->Stopping ? BC250_ADAPTER_BUSY_STOPPING : 0u;
        if (Wddm->AdapterResetWindow) busy |= BC250_ADAPTER_BUSY_WINDOW;
        if (busy == 0) busy = Bc250AdapterResetBeginAll(Wddm->Recovery, Wddm->ActiveSubmissions, nodeCount);
        if (busy == 0) {
            job = Bc250GfxQueueTail(&Wddm->Gfx.Pending);
            seq = job != NULL ? job->Seq : 0;
            KeReleaseSpinLock(&Wddm->Lock, irql);
            begun = TRUE;
            break;
        }
        KeReleaseSpinLock(&Wddm->Lock, irql);
        if ((busy & ~(BC250_ADAPTER_BUSY_PUBLICATION | BC250_ADAPTER_BUSY_SUBMISSIONS)) != 0 ||
            KeQueryInterruptTime() >= deadline) goto refuse;
        if (!signalled) { GfxRetireSignal(Device); signalled = TRUE; }
        delay.QuadPart = -10000;    // one millisecond, outside Lock
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    // 4. Mode 2: the bounded wave kill of hang-recovery.md stage 1, on each IB node that still has a job.
    //    Then the queue reset of each ring that the kills did not retire (BD-180 point 3, BD-188), before the
    //    witnesses, so that the witnesses judge the result.
    if (Wddm->AdapterRecovery == BC250_ADAPTER_RECOVERY_KILL) {
        kills += WddmAdapterKill(Device, Wddm, BC250_WDDM_NODE_3D, &killMicros);
        if (computeNode) kills += WddmAdapterKill(Device, Wddm, BC250_WDDM_NODE_COMPUTE, &killMicros);
        qresetPlan = WddmAdapterQueueResets(Device, Wddm, nodeCount, &killMicros);
    }

    // 5. The witnesses: the rings from their fence memory, then three register samples about 1 ms apart.
    GfxRingsRetired(Device, &rings, &sdmaRingInUse);
    for (i = 0; i < BC250_ADAPTER_SAMPLES; i++) {
        if (i != 0) {
            delay.QuadPart = -10000;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
        WddmAdapterSample(Device, &samples[i]);
    }
    busy = Bc250AdapterBusyReasons(&rings, samples, BC250_ADAPTER_SAMPLES, sdmaRingInUse);
    GuardLog("wddm: adapter reset witnesses: busy 0x%04lX, GRBM 0x%08X CP 0x%08X CPC 0x%08X SDMA0 0x%08X", busy,
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_GRBM_STATUS],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_CP_STAT],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_CP_CPC_STATUS],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_SDMA0_STATUS]);
    GuardLog("wddm: adapter reset witnesses: SDMA0 rptr 0x%08X:%08X wptr 0x%08X:%08X (in use %u), rings %d%d%d",
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_SDMA0_RPTR_HI],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_SDMA0_RPTR],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_SDMA0_WPTR_HI],
             samples[BC250_ADAPTER_SAMPLES - 1].Value[BC250_ADAPTER_REG_SDMA0_WPTR], (ULONG)sdmaRingInUse,
             rings.GfxRetired, rings.ComputeRetired, rings.PagingRetired);

    // 6. The commit, in one critical section. The rings retired, by themselves or by a queue reset, and the fence
    //    advance covers every job on the queues. A paging job still queued did not run: since tester.38 it is
    //    released with the rest (Bc250AdapterPagingQueueRelease: the adapter-reset contract advances its fence and
    //    VidMm purges what it was to move). Until then it refused the reset, which was BD-188's 0x116. A packet that
    //    the hardware still has is a refusal, as before.
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (busy == 0 && Wddm->Stopping) busy |= BC250_ADAPTER_BUSY_STOPPING;
    if (busy == 0 && (Wddm->PagingHead != NULL || Wddm->PagingHwPending) &&
        !Bc250AdapterPagingQueueRelease(rings.PagingRetired, Wddm->PagingHwPending))
        busy |= BC250_ADAPTER_BUSY_PAGING_QUEUED;
    if (busy != 0) {
        Bc250AdapterResetAbortAll(Wddm->Recovery, nodeCount);
        KeReleaseSpinLock(&Wddm->Lock, irql);
        begun = FALSE;
        goto refuse;
    }
    // Both IB rings, emptied the same way. The timers are already cancelled (step 1) and step 8's
    // RestartFromTimeout calls WddmRingHeadLocked for each node, so this does not go through the head step here.
    while ((job = Bc250GfxQueueHead(&Wddm->Gfx.Pending)) != NULL) {
        HipJournalReset(job->HipJournalId, FALSE);  // an adapter reset replays nothing
        Bc250GfxQueuePop(&Wddm->Gfx.Pending);
    }
    WriteRelease(&Wddm->Gfx.HeadSeq, 0);
    while ((job = Bc250GfxQueueHead(&Wddm->Compute.Pending)) != NULL) {
        HipJournalReset(job->HipJournalId, FALSE);
        Bc250GfxQueuePop(&Wddm->Compute.Pending);
    }
    WriteRelease(&Wddm->Compute.HeadSeq, 0);
    // The queued paging jobs: our borrowed links only, as for a preemption (WddmReleasePreemptedPagingLocked). The
    // fence advance below covers them; no completion is reported for them on their own.
    for (pagingJob = Wddm->PagingHead; pagingJob != NULL; pagingJob = pagingJob->Next) pagingReleased++;
    WddmReleasePreemptedPagingLocked(Wddm);
    for (n = 0; n < nodeCount; n++) {
        known[n] = Bc250AdapterResetFence(Wddm->LastSubmittedValid[n] != 0, (unsigned)Wddm->LastSubmittedFence[n],
                                          Wddm->LastReportedValid[n] != 0, (unsigned)Wddm->LastReportedFence[n],
                                          &fence[n]);
        if (known[n]) {
            // "Advanced to the last submitted fence ID at the time of the reset". A report of a lower fence that is
            // still waiting is covered by this one, so it is dropped with the rest of the pending state below.
            Wddm->LastReportedFence[n] = (LONG)fence[n];
            Wddm->LastReportedValid[n] = TRUE;
            Wddm->SubmittedFence[n] = (LONG)fence[n];
        }
        Wddm->RefusalPending[n] = FALSE;
        Wddm->RejectedPending[n] = FALSE;
        Wddm->CompletionPending[n] = 0;
        Wddm->CompletionRetries[n] = 0;
        Wddm->PreemptionPending[n] = 0;
        Bc250LogRateReset(&Wddm->PreemptQueuedRate[n]);
        Bc250LogRateReset(&Wddm->PreemptReportRate[n]);
        Wddm->WindowSubmits[n] = 0;
        Wddm->WindowNonEmpty[n] = 0;
        Wddm->WindowFence[n] = 0;
        Wddm->PowerLostSeq[n] = 0;     // BD-188 D-2: the fence advance covers the jobs that the power took
        Bc250AdapterResetCommitNode(&Wddm->Recovery[n], known[n], fence[n]);
    }
    Wddm->Gfx.DeferredValid = FALSE;
    Wddm->Compute.DeferredValid = FALSE;
    // The paging node opens again now, for VidMm's cleanup (see the head of this section). Its ring is idle by the
    // witnesses, so GfxPagingReopenAfterReset only clears the flags of the close in step 1.
    pagingOpen = GfxPagingReopenAfterReset(Device);
    if (nodeCount > BC250_WDDM_NODE_COPY) {
        Bc250AdapterRestartNode(&Wddm->Recovery[BC250_WDDM_NODE_COPY]);
        if (pagingOpen) Wddm->WatchdogFaulted[BC250_WDDM_NODE_COPY] = FALSE;
    }
    InterlockedExchange(&Wddm->AdapterResetWindow, 1);
    InterlockedExchange(&Wddm->WindowDdiCalls, 0);
    KeReleaseSpinLock(&Wddm->Lock, irql);

    micros = (ULONG)((KeQueryInterruptTime() - start) / 10ull);
    InterlockedIncrement(&Wddm->AdapterResets);
    GuardRecordHangRecoveryPath(BC250_HANG_PATH_ADAPTER, BC250_HANG_VERDICT_ADAPTER_RESET, seq, fence[0], kills, micros,
                                FALSE);
    GuardLog("wddm: *** ResetFromTimeout: every engine proven idle, success after %lu us (%lu kill(s)) ***", micros,
             kills);
    for (n = 0; n < nodeCount; n++)
        GuardLog("wddm: adapter reset: node %u last completed fence advanced to %u (known %d)", n, fence[n], known[n]);
    GuardLog("wddm: adapter reset: paging node %s for the cleanup, render nodes closed until RestartFromTimeout",
             pagingOpen ? "open" : "NOT reopened");
    GuardLog("wddm: adapter reset: queue reset plan 0x%lX ran, %lu queued paging job(s) released by the fence advance",
             qresetPlan, pagingReleased);
    return TRUE;

refuse:
    if (begun) {
        KeAcquireSpinLock(&Wddm->Lock, &irql);
        Bc250AdapterResetAbortAll(Wddm->Recovery, nodeCount);
        KeReleaseSpinLock(&Wddm->Lock, irql);
    }
    micros = (ULONG)((KeQueryInterruptTime() - start) / 10ull);
    InterlockedIncrement(&Wddm->AdapterRefusals);
    GuardRecordHangRecoveryPath(BC250_HANG_PATH_ADAPTER, BC250_HANG_VERDICT_ADAPTER_BUSY, busy, 0, kills, micros, FALSE);
    GuardLog("wddm: ResetFromTimeout: S1 refused, busy 0x%04lX after %lu us (%lu kill(s)); the old failure follows",
             busy, micros, kills);
    if (qresetPlan != 0) GuardLog("wddm: ResetFromTimeout: refused after queue reset plan 0x%lX", qresetPlan);
    return FALSE;
}

static DXGKDDI_RESETFROMTIMEOUT Bc250WddmResetFromTimeout;
static NTSTATUS Bc250WddmResetFromTimeout(_In_ const HANDLE hAdapter)
{
    BC250_DEVICE* device=(BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm=WddmOf(hAdapter);
    (void)WddmFirstCalls(wddm,WddmDdiResetFromTimeout);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (device != NULL && wddm != NULL && device->PhoenixKmd != NULL &&
        wddm->AdapterRecovery != BC250_ADAPTER_RECOVERY_OFF)
    {
        if (PhoenixWddmResetFromTimeout(device)) {
            UINT nodeCount = wddm->NodeCount < BC250_WDDM_NODE_COUNT_MAX
                ? wddm->NodeCount : BC250_WDDM_NODE_COUNT_MAX;
            UINT n;
            KIRQL irql;

            KeAcquireSpinLock(&wddm->Lock, &irql);
            for (n = 0; n < nodeCount; n++) {
                UINT fence = 0;
                int known = Bc250AdapterResetFence(wddm->LastSubmittedValid[n] != 0,
                                                   (unsigned)wddm->LastSubmittedFence[n],
                                                   wddm->LastReportedValid[n] != 0,
                                                   (unsigned)wddm->LastReportedFence[n],
                                                   &fence);
                if (known) {
                    wddm->LastReportedFence[n] = (LONG)fence;
                    wddm->LastReportedValid[n] = TRUE;
                    wddm->SubmittedFence[n] = (LONG)fence;
                }
                wddm->WatchdogFaulted[n] = TRUE;
                wddm->RefusalPending[n] = FALSE;
                wddm->RejectedPending[n] = FALSE;
                wddm->CompletionPending[n] = 0;
                wddm->CompletionRetries[n] = 0;
                wddm->PreemptionPending[n] = 0;
                Bc250LogRateReset(&wddm->PreemptQueuedRate[n]);
                Bc250LogRateReset(&wddm->PreemptReportRate[n]);
                wddm->WindowSubmits[n] = 0;
                wddm->WindowNonEmpty[n] = 0;
                wddm->WindowFence[n] = 0;
                wddm->PowerLostSeq[n] = 0;
                wddm->Recovery[n].Epoch++;
                wddm->Recovery[n].ResetActive = 1;
                Bc250AdapterResetCommitNode(&wddm->Recovery[n], known, fence);
            }
            wddm->Gfx.DeferredValid = FALSE;
            wddm->Compute.DeferredValid = FALSE;
            InterlockedExchange(&wddm->AdapterResetWindow, 1);
            InterlockedExchange(&wddm->WindowDdiCalls, 0);
            KeReleaseSpinLock(&wddm->Lock, irql);
            InterlockedIncrement(&wddm->AdapterResets);
            GuardLog("wddm: phoenix ResetFromTimeout succeeded (GPU DMA halted cleanly)");
            return STATUS_SUCCESS;
        }
    }
#endif
    if (device != NULL && wddm != NULL && wddm->AdapterRecovery != BC250_ADAPTER_RECOVERY_OFF &&
        Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile) &&
        WddmAdapterReset(device, wddm)) return STATUS_SUCCESS;
    if (device!=NULL) { StartHealthClose(device); GfxSubmitFail(device); GfxPagingSubmitFail(device); GfxComputeClose(device); }
    // Microsoft requires all GPU memory access stopped before a successful return.
    // Closing software gates does not prove that. Preserve outstanding fences and
    // return failure so Windows follows its failed-TDR path instead of freeing
    // memory under an engine this driver has not actually stopped. S1 above returns
    // success only when its witnesses prove every engine idle; every other case is this one.
    GuardLog("wddm: ResetFromTimeout failed: GPU memory access not proven stopped");
    return STATUS_UNSUCCESSFUL;
}

// The end of a successful S1 reset. The render nodes reopen unless a packet with commands arrived in the window
// (Bc250AdapterWindowOutcome); an empty one is completed in software after the reopen. The start witness reopens
// with node 0. DPM and the fan run on their own timers, and the reset never stopped them: the summary lines say
// where they stand. PASSIVE_LEVEL.
static void WddmAdapterRestart(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm)
{
    UINT nodeCount = Wddm->NodeCount < BC250_WDDM_NODE_COUNT_MAX ? Wddm->NodeCount : BC250_WDDM_NODE_COUNT_MAX;
    BOOLEAN computeNode = nodeCount > BC250_WDDM_NODE_COMPUTE;
    BOOLEAN open[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    unsigned outcome[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    UINT windowFence[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    ULONG submits[BC250_WDDM_NODE_COUNT_MAX] = { 0 }, nonEmpty[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
    BC250_START_HEALTH_RECOVERY witness = BC250_START_HEALTH_RECOVERY_STICKY;
    ULONGLONG witnessEpoch = 0;
    UINT n;
    KIRQL irql;

    KeAcquireSpinLock(&Wddm->Lock, &irql);
    InterlockedExchange(&Wddm->AdapterResetWindow, 0);
    for (n = 0; n < nodeCount; n++) {
        if (n == BC250_WDDM_NODE_COPY) continue;     // reopened at the end of ResetFromTimeout
        submits[n] = Wddm->WindowSubmits[n];
        nonEmpty[n] = Wddm->WindowNonEmpty[n];
        windowFence[n] = Wddm->WindowFence[n];
        outcome[n] = Bc250AdapterWindowOutcome(submits[n], nonEmpty[n]);
        Bc250AdapterRestartNode(&Wddm->Recovery[n]);
        open[n] = outcome[n] != BC250_ADAPTER_WINDOW_CLOSE &&
                  (n == BC250_WDDM_NODE_COMPUTE ? GfxComputeReopenAfterAbort(Device) : GfxReopenAfterAbort(Device));
        if (open[n]) Wddm->WatchdogFaulted[n] = FALSE;
        WddmRingHeadLocked(Wddm, n);
    }
    if (open[BC250_WDDM_NODE_3D]) witness = StartHealthRecovered(Device, &witnessEpoch);
    KeReleaseSpinLock(&Wddm->Lock, irql);

    GfxRetireSignal(Device);
    WddmGpuFencePaging(Device);
    for (n = 0; n < nodeCount; n++)
        if (open[n] && outcome[n] == BC250_ADAPTER_WINDOW_COMPLETE)
            WddmCompleteSoftware(Device, windowFence[n], n);
    WddmQueueReport(Wddm);
    InterlockedIncrement(&Wddm->AdapterRestarts);
    GuardRecordAdapterRestart();

    GuardLog("wddm: *** RestartFromTimeout after an S1 reset: %ld window call(s) ***", Wddm->WindowDdiCalls);
    for (n = 0; n < nodeCount; n++) {
        if (n == BC250_WDDM_NODE_COPY) continue;
        if (!computeNode && n == BC250_WDDM_NODE_COMPUTE) continue;
        GuardLog("wddm: adapter restart: node %u %s, window %lu submit(s), %lu with commands, newest fence %u", n,
                 open[n] ? "reopened" : "STAYS CLOSED", submits[n], nonEmpty[n], windowFence[n]);
    }
    if (witness == BC250_START_HEALTH_RECOVERY_REOPENED)
        GuardLog("wddm: start witness reopened after the adapter reset: epoch %llu", witnessEpoch);
    else if (witness == BC250_START_HEALTH_RECOVERY_REARMED)
        GuardLog("wddm: start witness was still open at the adapter reset: epoch %llu", witnessEpoch);
    else
        GuardLog("wddm: start witness stays closed after the adapter reset (epoch %llu)", witnessEpoch);
    DpmLogSummary(Device);
}

static DXGKDDI_RESTARTFROMTIMEOUT Bc250WddmRestartFromTimeout;
static NTSTATUS Bc250WddmRestartFromTimeout(_In_ const HANDLE hAdapter)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);

    (void)WddmFirstCalls(wddm, WddmDdiRestartFromTimeout);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (hAdapter != NULL && wddm != NULL && ((BC250_DEVICE*)hAdapter)->PhoenixKmd != NULL && wddm->AdapterResetWindow) {
        BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
        UINT nodeCount = wddm->NodeCount < BC250_WDDM_NODE_COUNT_MAX
            ? wddm->NodeCount : BC250_WDDM_NODE_COUNT_MAX;
        BOOLEAN recovered = PhoenixWddmRestartFromTimeout(device);
        BOOLEAN open[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
        unsigned outcome[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
        UINT windowFence[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
        ULONG submits[BC250_WDDM_NODE_COUNT_MAX] = { 0 }, nonEmpty[BC250_WDDM_NODE_COUNT_MAX] = { 0 };
        BC250_START_HEALTH_RECOVERY witness = BC250_START_HEALTH_RECOVERY_STICKY;
        ULONGLONG witnessEpoch = 0;
        UINT n;
        KIRQL irql;

        KeAcquireSpinLock(&wddm->Lock, &irql);
        InterlockedExchange(&wddm->AdapterResetWindow, 0);
        for (n = 0; n < nodeCount; n++) {
            submits[n] = wddm->WindowSubmits[n];
            nonEmpty[n] = wddm->WindowNonEmpty[n];
            windowFence[n] = wddm->WindowFence[n];
            outcome[n] = Bc250AdapterWindowOutcome(submits[n], nonEmpty[n]);
            Bc250AdapterRestartNode(&wddm->Recovery[n]);
            if (recovered && outcome[n] != BC250_ADAPTER_WINDOW_CLOSE) {
                open[n] = TRUE;
                wddm->WatchdogFaulted[n] = FALSE;
                wddm->RefusalPending[n] = FALSE;
                wddm->RejectedPending[n] = FALSE;
            } else {
                open[n] = FALSE;
                wddm->WatchdogFaulted[n] = TRUE;
            }
        }
        if (recovered && open[BC250_WDDM_NODE_3D]) {
            witness = StartHealthRecovered(device, &witnessEpoch);
        }
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (recovered) {
            for (n = 0; n < nodeCount; n++) {
                if (open[n] && outcome[n] == BC250_ADAPTER_WINDOW_COMPLETE && windowFence[n] != 0) {
                    WddmCompleteSoftware(device, windowFence[n], n);
                    WddmQueueReport(wddm);
                }
            }
        }
        InterlockedIncrement(&wddm->AdapterRestarts);
        if (!recovered) {
            StartHealthClose(device);
            if (device->PhysicalDeviceObject != NULL)
                IoInvalidateDeviceState(device->PhysicalDeviceObject);
            GuardLog("wddm: phoenix RestartFromTimeout kept adapter closed (Basic Display fallback requested)");
        } else {
            GuardLog("wddm: phoenix RestartFromTimeout succeeded (witness %u epoch %llu)",
                     (UINT)witness, witnessEpoch);
        }
        return STATUS_SUCCESS;
    }
#endif
    if (hAdapter != NULL && wddm != NULL && wddm->AdapterResetWindow) {
        WddmAdapterRestart((BC250_DEVICE*)hAdapter, wddm);
        return STATUS_SUCCESS;
    }
    StartHealthClose((BC250_DEVICE*)hAdapter);
    GuardLog("wddm: *** RestartFromTimeout: the adapter is being restarted after a timeout ***");
    return STATUS_SUCCESS;       // "can simply return STATUS_SUCCESS immediately"
}

// Per-engine TDR. Not because this part can reset an engine - it cannot reset anything (facts M53) - but because
// Microsoft documents SupportPerEngineTDR as mandatory for a full graphics driver that claims WDDM 1.2 or later,
// and saying it obliges the table to carry all three (the lab's dxgkrnl refuses the cap without the DDIs).
static DXGKDDI_QUERYDEPENDENTENGINEGROUP Bc250WddmQueryDependentEngineGroup;
static NTSTATUS Bc250WddmQueryDependentEngineGroup(_In_ const HANDLE hAdapter,
                                                   _Inout_ DXGKARG_QUERYDEPENDENTENGINEGROUP* pQueryDependentEngineGroup)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;

    if (WddmFirstCalls(wddm, WddmDdiQueryDependentEngineGroup))
        GuardLog("wddm: QueryDependentEngineGroup node %u engine %u", pQueryDependentEngineGroup->NodeOrdinal,
                 pQueryDependentEngineGroup->EngineOrdinal);
    // ADR 0008 stage D: the bound is wddm->NodeCount, not the compile-time constant (design note section 6).
    if (pQueryDependentEngineGroup->NodeOrdinal >= nodeCount) return STATUS_INVALID_PARAMETER;
    // A reset of a node affects that node and nobody else: node 1 has its own hardware channel, independent of
    // node 0's (section 5), so neither name is in the other's dependent mask.
    pQueryDependentEngineGroup->DependentNodeOrdinalMask = 1ull << pQueryDependentEngineGroup->NodeOrdinal;
    return STATUS_SUCCESS;
}

static DXGKDDI_QUERYENGINESTATUS Bc250WddmQueryEngineStatus;
static NTSTATUS Bc250WddmQueryEngineStatus(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_QUERYENGINESTATUS* pQueryEngineStatus)
{
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;

    if (WddmFirstCalls(wddm, WddmDdiQueryEngineStatus))
        GuardLog("wddm: QueryEngineStatus node %u engine %u", pQueryEngineStatus->NodeOrdinal,
                 pQueryEngineStatus->EngineOrdinal);
    if (pQueryEngineStatus->NodeOrdinal >= nodeCount) return STATUS_INVALID_PARAMETER;
    // Report the fault state instead of declaring a failed node responsive.
    pQueryEngineStatus->EngineStatus.Value = 0;
    if (wddm != NULL) {
        KIRQL irql;
        KeAcquireSpinLock(&wddm->Lock,&irql);
        pQueryEngineStatus->EngineStatus.Responsive = !wddm->WatchdogFaulted[pQueryEngineStatus->NodeOrdinal];
        KeReleaseSpinLock(&wddm->Lock,irql);
    } else pQueryEngineStatus->EngineStatus.Responsive = 1;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (hAdapter != NULL && ((const BC250_DEVICE*)hAdapter)->PhoenixKmd != NULL) {
        pQueryEngineStatus->EngineStatus.Responsive =
            (pQueryEngineStatus->EngineStatus.Responsive &&
             PhoenixKmdIsResponsive((const BC250_DEVICE*)hAdapter)) ? 1u : 0u;
    }
#endif
    return STATUS_SUCCESS;
}

// PASSIVE_LEVEL only. On success return 0 WITH Lock held, so the caller's
// fence snapshot belongs to this admission. On refusal return the complete
// reason mask with Lock released and both submission gates unchanged.
// The first-level scheduler list does not name SubmitCommandVirtual. Do not
// assume that it excludes an existing held submitter. Give that call at most
// 500 ms to finish, with no lock held across the sleep and no DPC join. This
// is a software wait budget, not a guarantee about OS thread scheduling.
static ULONG WddmResetAdmit(BC250_DEVICE* Device, BC250_WDDM* Wddm, UINT Node, KIRQL* Irql)
{
    ULONGLONG deadline = KeQueryInterruptTime() + 10000ull * BC250_HANG_ADMISSION_WAIT_MS;
    BOOLEAN signalled = FALSE;
    ULONG reasons;
    LARGE_INTEGER delay;

    for (;;) {
        KeAcquireSpinLock(&Wddm->Lock, Irql);
        reasons = Bc250HangAdmissionReasons(&Wddm->Recovery[Node], Wddm->Stopping,
                                            Wddm->CompletionPending[Node], Wddm->ActiveSubmissions[Node]);
        if (reasons == 0) {
            // Same lock and conditions as the mask, so ResetBegin must succeed.
            (void)Bc250HangResetBegin(&Wddm->Recovery[Node], 0);
            Wddm->WatchdogFaulted[Node] = TRUE;
            if (Node == BC250_WDDM_NODE_COMPUTE) GfxComputeClose(Device);
            else GfxSubmitClose(Device);
            WddmRingTimerCancelLocked(WddmRing(Wddm, Node));
            return 0;
        }
        KeReleaseSpinLock(&Wddm->Lock, *Irql);
        if (reasons != BC250_HANG_ADMISSION_ACTIVE_SUBMISSIONS ||
            KeQueryInterruptTime() >= deadline) return reasons;
        if (!signalled) {
            GfxRetireSignal(Device);
            signalled = TRUE;
        }
        delay.QuadPart = -10000; // one millisecond, outside Lock at PASSIVE_LEVEL
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void WddmPhoenixFailSubmission(_Inout_ BC250_DEVICE *Device, UINT FenceId, UINT Node)
{
    if (Device == NULL) return;
    WddmFailSubmission(Device, FenceId, Node);
}

BOOLEAN WddmPhoenixResetBegin(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal)
{
    BC250_WDDM* wddm;
    ULONGLONG deadline;
    BOOLEAN signalled = FALSE;
    BOOLEAN queuedReport = FALSE;
    KIRQL irql;
    ULONG reasons;
    LARGE_INTEGER delay;

    if (Device == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX) return FALSE;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return FALSE;

    deadline = KeQueryInterruptTime() + 10000ull * BC250_HANG_ADMISSION_WAIT_MS;
    for (;;) {
        BOOLEAN compPending = FALSE;
        KeAcquireSpinLock(&wddm->Lock, &irql);
        compPending = (wddm->CompletionPending[NodeOrdinal] != 0) ? TRUE : FALSE;
        reasons = Bc250HangAdmissionReasons(&wddm->Recovery[NodeOrdinal], wddm->Stopping,
                                            wddm->CompletionPending[NodeOrdinal],
                                            wddm->ActiveSubmissions[NodeOrdinal]);
        if (reasons == 0) {
            if (!PhoenixKmdTryFreezeForReset(Device, (ULONG)NodeOrdinal)) {
                reasons |= BC250_HANG_ADMISSION_COMPLETION_PENDING;
            } else if (Bc250HangResetBegin(&wddm->Recovery[NodeOrdinal], 0) != 0) {
                wddm->WatchdogFaulted[NodeOrdinal] = TRUE;
                KeReleaseSpinLock(&wddm->Lock, irql);
                return TRUE;
            } else {
                PhoenixKmdUnfreezeReset(Device, (ULONG)NodeOrdinal);
                KeReleaseSpinLock(&wddm->Lock, irql);
                return FALSE;
            }
        }
        KeReleaseSpinLock(&wddm->Lock, irql);
        if ((reasons & ~(BC250_HANG_ADMISSION_ACTIVE_SUBMISSIONS |
                         BC250_HANG_ADMISSION_REPORT_IN_FLIGHT |
                         BC250_HANG_ADMISSION_COMPLETION_PENDING)) != 0 ||
            KeGetCurrentIrql() != PASSIVE_LEVEL ||
            KeQueryInterruptTime() >= deadline)
        {
            return FALSE;
        }
        if ((reasons & BC250_HANG_ADMISSION_ACTIVE_SUBMISSIONS) != 0 && !signalled) {
            GfxRetireSignal(Device);
            signalled = TRUE;
        }
        if (compPending && !queuedReport) {
            WddmQueueReport(wddm);
            queuedReport = TRUE;
        }
        delay.QuadPart = -10000; // one millisecond, outside Lock at PASSIVE_LEVEL
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
}

BOOLEAN WddmPhoenixResetCommit(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal, UINT CandidateAbortedFence,
                               BOOLEAN HasCandidate, _Out_ UINT *OutLastAbortedFenceId)
{
    BC250_WDDM* wddm;
    KIRQL irql;
    UINT notifiedFence = 0u, lowerFence = 0u, lastSubmitted = 0u, aborted = 0u;
    int reportedKnown, lowerKnown, lastSubmittedKnown;
    BOOLEAN valid = FALSE;
    ULONGLONG witnessEpoch = 0ull;

    if (OutLastAbortedFenceId != NULL) *OutLastAbortedFenceId = 0u;
    if (Device == NULL || OutLastAbortedFenceId == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX)
        return FALSE;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return FALSE;

    KeAcquireSpinLock(&wddm->Lock, &irql);
    if (!wddm->Recovery[NodeOrdinal].ResetActive) {
        KeReleaseSpinLock(&wddm->Lock, irql);
        return FALSE;
    }
    if (wddm->Stopping) {
        wddm->RefusalPending[NodeOrdinal] = TRUE;
        Bc250HangResetEnd(&wddm->Recovery[NodeOrdinal], FALSE, 0);
        KeReleaseSpinLock(&wddm->Lock, irql);
        return FALSE;
    }

    reportedKnown = Bc250HangNodeLastCompleted(wddm->LastReportedFence, wddm->LastReportedValid,
                                               BC250_WDDM_NODE_COUNT_MAX, NodeOrdinal, &notifiedFence);
    lowerFence = notifiedFence;
    lowerKnown = Bc250HangSchedulerBoundary(&wddm->Recovery[NodeOrdinal], reportedKnown,
                                            notifiedFence, &lowerFence);
    lastSubmittedKnown = wddm->LastSubmittedValid[NodeOrdinal] != 0;
    lastSubmitted = (UINT)wddm->LastSubmittedFence[NodeOrdinal];

    if (HasCandidate && lowerKnown && lastSubmittedKnown &&
        Bc250AbortedFenceValid(CandidateAbortedFence, lowerFence, lastSubmitted))
    {
        aborted = CandidateAbortedFence;
        valid = TRUE;
    }
    else if (!HasCandidate || (lowerKnown && (int)(CandidateAbortedFence - lowerFence) < 0))
    {
        if (Bc250HangAbortCompletedFence(&wddm->Recovery[NodeOrdinal],
                                         0,
                                         wddm->CompletionPending[NodeOrdinal] != 0,
                                         reportedKnown,
                                         notifiedFence,
                                         lastSubmittedKnown,
                                         lastSubmitted,
                                         &aborted))
        {
            valid = TRUE;
        }
        else if (lowerKnown && lastSubmittedKnown &&
                 wddm->CompletionPending[NodeOrdinal] == 0 &&
                 !wddm->Recovery[NodeOrdinal].ReportInFlight &&
                 !wddm->Recovery[NodeOrdinal].ReportLost &&
                 Bc250AbortedFenceValid(lowerFence, lowerFence, lastSubmitted))
        {
            aborted = lowerFence;
            valid = TRUE;
        }
    }

    if (!valid) {
        BOOLEAN requeue = (!wddm->Stopping && wddm->CompletionPending[NodeOrdinal] != 0) ? TRUE : FALSE;
        wddm->RefusalPending[NodeOrdinal] = TRUE;
        Bc250HangResetEnd(&wddm->Recovery[NodeOrdinal], FALSE, 0);
        KeReleaseSpinLock(&wddm->Lock, irql);
        if (requeue) WddmQueueReport(wddm);
        return FALSE;
    }

    wddm->WatchdogFaulted[NodeOrdinal] = FALSE;
    wddm->RefusalPending[NodeOrdinal] = FALSE;
    wddm->RejectedPending[NodeOrdinal] = FALSE;
    wddm->CompletionPending[NodeOrdinal] = 0;
    wddm->CompletionRetries[NodeOrdinal] = 0;
    if (NodeOrdinal != BC250_WDDM_NODE_COPY) WddmRing(wddm, NodeOrdinal)->DeferredValid = FALSE;
    wddm->PreemptionPending[NodeOrdinal] = 0;
    wddm->SubmittedFence[NodeOrdinal] = (LONG)aborted;
    Bc250HangResetEnd(&wddm->Recovery[NodeOrdinal], TRUE, aborted);
    if (NodeOrdinal == BC250_WDDM_NODE_3D) (void)StartHealthRecovered(Device, &witnessEpoch);
    KeReleaseSpinLock(&wddm->Lock, irql);

    GfxRetireSignal(Device);
    InterlockedIncrement(&wddm->SoftRecoveries);
    *OutLastAbortedFenceId = aborted;
    return TRUE;
}

void WddmPhoenixResetAbort(_Inout_ BC250_DEVICE *Device, UINT NodeOrdinal)
{
    BC250_WDDM* wddm;
    KIRQL irql;
    BOOLEAN requeue;

    if (Device == NULL || NodeOrdinal >= BC250_WDDM_NODE_COUNT_MAX) return;
    wddm = (BC250_WDDM*)Device->Wddm;
    if (wddm == NULL) return;
    KeAcquireSpinLock(&wddm->Lock, &irql);
    wddm->WatchdogFaulted[NodeOrdinal] = TRUE;
    wddm->RefusalPending[NodeOrdinal] = TRUE;
    Bc250HangResetEnd(&wddm->Recovery[NodeOrdinal], FALSE, 0);
    PhoenixKmdUnfreezeReset(Device, (ULONG)NodeOrdinal);
    requeue = (!wddm->Stopping && wddm->CompletionPending[NodeOrdinal] != 0) ? TRUE : FALSE;
    KeReleaseSpinLock(&wddm->Lock, irql);
    if (requeue) WddmQueueReport(wddm);
    GfxRetireSignal(Device);
}
#endif

static DXGKDDI_RESETENGINE Bc250WddmResetEngine;
static NTSTATUS Bc250WddmResetEngine(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_RESETENGINE* pResetEngine)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    (void)WddmFirstCalls(wddm, WddmDdiResetEngine);
    if (device == NULL || pResetEngine == NULL) return STATUS_INVALID_PARAMETER;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (device != NULL && device->PhoenixKmd != NULL) {
        if (!PhoenixKmdIsLiveWddm(device)) return STATUS_NOT_SUPPORTED;
        return PhoenixWddmResetEngine(device, pResetEngine);
    }
#endif

    // M15.12 stage 1 (docs/archive/design/hang-recovery.md), behind HangRecoveryMode, for the two IB nodes: node 0 (3D)
    // and node 2 (compute), each on its own ring, queue and fence. Node 1 (paging) is never soft-recovered: dxgkrnl
    // follows a successful paging-packet reset with an adapter-wide reset (TDR changes in Windows 8, step 9), which
    // on this part is the 0x116 path anyway, and the hang class never involves node 1.
    if (wddm != NULL &&
        Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile) &&
        Bc250SoftRecoveryWanted(wddm->HangRecoveryMode, pResetEngine->NodeOrdinal))
    {
        const BC250_GFX_COMPLETION* head;
        const BC250_GFX_COMPLETION* tail;
        ULONG verdict, seq, kills = 0, micros = 0, vmid = 0, reasons;
        UINT hungFence = 0, lastCompleted = 0, lastSubmitted = 0, abortFence = 0, notifiedFence;
        BOOLEAN onRing;
        BC250_START_HEALTH_RECOVERY witness = BC250_START_HEALTH_RECOVERY_STICKY;
        int lastKnown, lastSubmittedKnown, completionPending, reportedKnown, abortReported = 0, powerLost;
        ULONG headSeq = 0, lostSeq;
        unsigned node = pResetEngine->NodeOrdinal;
        ULONGLONG epoch, admittedAt, witnessEpoch = 0;
        BC250_HANG_NODE_STATE snapshot;
        BC250_GFX_COMPLETION_QUEUE* queue = WddmRingQueue(wddm, node);
        KIRQL irql;

        WddmRingFence(device, node);    // retire anything that arrived late before deciding there is still a hang
        reasons = WddmResetAdmit(device, wddm, node, &irql);
        if (reasons != 0) {
            GuardLog("wddm: ResetEngine node %u admission refused, reasons 0x%02lX", node, reasons);
            // Persist every failed gate from the same observation, even if a
            // later adapter reset/0x116 destroys the volatile log ring.
            GuardRecordHangRecovery(BC250_HANG_VERDICT_ADMISSION_GUARD, reasons, 0, 0, 0, FALSE);
            goto refuseReset;
        }
        // WddmResetAdmit returned with Lock held and both gates closed. No
        // callback is in flight, no new submit Impl or retirement can start.
        admittedAt = KeQueryInterruptTime();
        epoch = wddm->Recovery[node].Epoch;
        snapshot = wddm->Recovery[node];
        head = Bc250GfxQueueHead(queue);
        // Only a job of the node being reset. The queue is that node's, but the entry carries its node and the
        // DDI names one, so the two are compared instead of assumed.
        onRing = head != NULL && head->Node == pResetEngine->NodeOrdinal;
        // The head job's OS fence: submitted, never retired, so in [completed, submitted]. With nothing on the ring
        // there is no fence to abort, so 0. Its VMID is the one the kill may name (KMD214: the pool gives each
        // page-table root its own VMID, so there is no single application VMID any more).
        if (onRing) { hungFence = head->Fence; vmid = head->Vmid; }
        // BD-188 D-2: a head job that was on the ring when the power went (WddmPauseForPowerLoss). The restored engine
        // holds no wave and no queue state of it, so neither stage can recover it: refused, and the adapter reset
        // that dxgkrnl calls next retires it.
        if (onRing) headSeq = head->Seq;
        lostSeq = wddm->PowerLostSeq[node];
        powerLost = Bc250HangPowerLost(onRing, headSeq, lostSeq);
        tail = Bc250GfxQueueTail(queue);
        seq = tail != NULL ? tail->Seq : 0;     // the newest sequence on the ring, the one a drain has to retire
        // The lower bound of the 0x119 range is THIS node's last reported fence, never the adapter-wide
        // LastCompletedFence: fence ids are per node, and node 1's run far ahead of node 0's. 0.7.216.13 read the
        // shared field, so a paging completion after the hang (trial D: node 1 at 9228, node 0 at 1185, hung 1186)
        // made the guard refuse a valid recovery (hang_recovery.h, Bc250HangNodeLastCompleted).
        lastKnown = Bc250HangNodeLastCompleted(wddm->LastReportedFence, wddm->LastReportedValid,
                                               BC250_WDDM_NODE_COUNT_MAX, pResetEngine->NodeOrdinal, &lastCompleted);
        reportedKnown = lastKnown;
        notifiedFence = lastCompleted;
        lastKnown = Bc250HangSchedulerBoundary(&snapshot, lastKnown, lastCompleted, &lastCompleted);
        // BD-114 (ANALYSIS.md 7.4): the two further reads the aborted-fence answer needs, taken in the same pass
        // under the same lock, so that "nothing on the ring" and "no completion pending" describe one moment.
        completionPending = wddm->CompletionPending[pResetEngine->NodeOrdinal] != 0;
        lastSubmittedKnown = wddm->LastSubmittedValid[pResetEngine->NodeOrdinal] != 0;
        lastSubmitted = (UINT)wddm->LastSubmittedFence[pResetEngine->NodeOrdinal];
        KeReleaseSpinLock(&wddm->Lock, irql);

        // Decided before the hardware is touched: no job of this node on the ring, an abort fence outside the
        // engine-reset contract, or a VMID a broadcast kill must not name, is today's refusal. The fence-range
        // guard is defence-in-depth against bugcheck 0x119: the aborted fence is the head job's own, so it is above
        // the last completed and no newer than itself, but we check rather than trust - and before the kill, so
        // that a refusal never follows a kill we cannot report.
        verdict = powerLost ? BC250_HANG_VERDICT_POWER_LOST :
                  Bc250HangPreKillVerdict(onRing, hungFence, lastKnown, lastCompleted, vmid);
        if (powerLost)
            GuardLog("wddm: ResetEngine node %u: head seq %lu was on the ring at the power loss (lost seq %lu): refused",
                     node, headSeq, lostSeq);
        // The empty-queue answer is the observed completion, not the last callback
        // or reset boundary. The frozen snapshot remains stable for this node.
        if (verdict == BC250_HANG_VERDICT_NOTHING_ON_RING &&
            Bc250HangAbortCompletedFence(&snapshot, onRing, completionPending, reportedKnown,
                                         notifiedFence, lastSubmittedKnown,
                                         lastSubmitted, &abortFence))
        {
            abortReported = 1;
            hungFence = abortFence;
            verdict = BC250_HANG_VERDICT_ABORT_REPORTED;
        }
        if (verdict == BC250_HANG_VERDICT_PENDING)
        {
            // On the disk before the first SQ_CMD write: should the kill itself take the machine down, the record
            // read after the reboot still says an attempt was under way (LastVerdict 0, Attempts one ahead).
            GuardRecordHangRecovery(BC250_HANG_VERDICT_PENDING, seq, hungFence, 0, 0, wddm->HangRecoveryWaves);
            // Capture and flush before the first destructive recovery write. Failure is diagnostic only.
            if (wddm->HangRecoveryWaves) GfxRecordWavesBeforeKill(device, seq, hungFence, vmid);
            GuardLog("wddm: soft recovery admit-to-kill %llu us, waves %u",
                     (KeQueryInterruptTime() - admittedAt) / 10ull, (ULONG)wddm->HangRecoveryWaves);
            // Kill the waves of the hung job's VMID until the newest sequence retires, for at most 10 ms. A
            // recovered verdict means the end-of-pipe behind the killed waves fired and the ring drained to idle.
            verdict = node == BC250_WDDM_NODE_COMPUTE ? GfxComputeSoftRecover(device, vmid, &seq, &kills, &micros) :
                      GfxSoftRecover(device, vmid, &seq, &kills, &micros);
            // Stage 2 (docs/design/queue-reset.md), node 2 and, since tester.38, node 0 in both flavours, where the
            // device has the queue reset (Bc250QueueResetWanted, QueueResetCaps): the kills did not drain the ring,
            // which is a CP-side stall that SQ_CMD cannot end (A7: a MEC wait with no wave; 3DMark: a CP
            // stalled on a no-retry fault). The KIQ takes the queue off its HQD and maps it again on a clean ring.
            // The verdict replaces stage 1's: the record counts one outcome per attempt, so no stage-1 outcome is
            // written first. A failed stage 2 leaves the gates closed and the path is today's refusal. Its record
            // carries the failed step in LastSeq (hang_recovery.h). LabQueueReset 2 (lab flavour only, row Q6) keeps
            // stage 2 out of ResetEngine, so that the same hang reaches the queue resets of ResetFromTimeout.
            if (GuardLabQueueReset() != BC250_LAB_QRESET_ENGINE_OFF &&
                Bc250QueueResetWanted(wddm->QueueResetCaps, GuardLabQueueReset(), wddm->HangRecoveryMode, node,
                                      verdict, 1))
            {
                ULONG step = 0, resetMicros = 0;
                GuardLog("wddm: ResetEngine node %u: stage 1 did not drain seq %lu, stage 2 queue reset of VMID %lu",
                         node, seq, vmid);
                verdict = GfxQueueReset(device, vmid, node == BC250_WDDM_NODE_COMPUTE, &step, &resetMicros);
                micros += resetMicros;
                GuardLog("wddm: stage 2 node %u: verdict %lu, step %lu, %lu us", node, verdict, step, resetMicros);
                if (verdict == BC250_HANG_VERDICT_QUEUE_RESET_FAILED) seq = step;
            }
        }
        if (Bc250HangVerdictRecovered(verdict))
        {
            KeAcquireSpinLock(&wddm->Lock, &irql);
            // Reopen both gates atomically with the epoch validation. The timer's
            // latch uses this same lock; its unlocked tail contains diagnostics only.
            if (wddm->Stopping || !wddm->Recovery[node].ResetActive ||
                wddm->Recovery[node].Epoch != epoch ||
                !(node == BC250_WDDM_NODE_COMPUTE ? GfxComputeReopenAfterAbort(device) : GfxReopenAfterAbort(device))) {
                Bc250HangResetEnd(&wddm->Recovery[node], FALSE, 0);
                KeReleaseSpinLock(&wddm->Lock, irql);
                // The empty-queue path has not written PENDING (which counts an
                // attempt); retain its refusal class so the counters stay balanced.
                verdict = abortReported ? BC250_HANG_VERDICT_NOTHING_ON_RING : BC250_HANG_VERDICT_NOT_DRAINED;
                GuardRecordHangRecovery(verdict, seq, hungFence, kills, micros, FALSE);
                goto refuseReset;
            }
            // Drop the hung job (and anything queued behind it on this node) so no stale entry double-reports;
            // the ring is idle, GfxReopenAfterAbort cleared SubmitInFlight. dxgkrnl resubmits the later render packets
            // with new fence ids ("Packets unaffected by engine reset"), so dropping them loses no work.
            while ((head = Bc250GfxQueueHead(queue)) != NULL) {
                HipJournalReset(head->HipJournalId, head->Fence != hungFence);
                Bc250GfxQueuePop(queue);
            }
            wddm->WatchdogFaulted[node] = FALSE;      // reopen the node: submits are admitted again
            wddm->RefusalPending[node] = FALSE;
            // A rejected packet was never dispatched. After a reported reset dxgkrnl re-issues the render packets
            // it still owes with NEW fence ids, so publishing the old rejected id afterwards would name a fence it
            // no longer tracks. Drop the pending report with the queue.
            wddm->RejectedPending[node] = FALSE;
            wddm->CompletionPending[node] = 0;
            wddm->CompletionRetries[node] = 0;        // 0.7.210: a fresh retry budget for the next pass
            WddmRing(wddm, node)->DeferredValid = FALSE;
            // The TDR issues a preempt request before ResetEngine, so PreemptionPending[0] is almost always set
            // here. The reset subsumes it: clear it so the DPC does not later report a stale DMA_PREEMPTED for a
            // preemption the aborted fence has already superseded.
            wddm->PreemptionPending[node] = 0;
            // dxgkrnl treats the aborted fence and everything below it as completed; advance this node's notion to
            // match, and only this node's. The adapter-wide LastCompletedFence is not written: it holds the newest
            // report of either node, and node 1's ids run ahead of node 0's, so writing hungFence there (0.7.216.13)
            // moved it backwards below fences node 1 had already reported.
            wddm->SubmittedFence[node] = (LONG)hungFence;
            Bc250HangResetEnd(&wddm->Recovery[node], TRUE, hungFence);
            // BD-120: the presentation start witness re-arms with the node, inside this same transaction, so that
            // no reader can see node 0 admitting work while the witness still reports the hang. It undoes only the
            // close this reset owns (the timeout latch's), which is why a fault of any other kind, before or after
            // the latch, keeps the witness closed for the rest of this device start. A witness our latch never
            // closed - the ordering in which the OS TDR arrives first - gets the new epoch all the same, so no
            // interval ever spans a hang. The three answers are logged after the lock, with the rest of the
            // recovery.
            // Node 2 does not witness the start (gfx.c GfxComputeClose), so its reset has nothing to reopen there.
            if (node == BC250_WDDM_NODE_3D) witness = StartHealthRecovered(device, &witnessEpoch);
            // Last, with the queue already empty: it clears the head sequence, cancels the timer and the submit
            // watchdog, and closes the ring-gap edge that a hand-written flag would have left open (0.7.210's
            // histogram).
            WddmRingHeadLocked(wddm, node);
            KeReleaseSpinLock(&wddm->Lock, irql);
            // Only now: the node is open again in BOTH files. GfxReopenAfterAbort deliberately leaves the wake to
            // this line. GfxSoftRecover only drains; it never opens or signals either gate.
            GfxRetireSignal(device);
            InterlockedIncrement(&wddm->SoftRecoveries);
            GuardRecordHangRecovery(verdict, seq, hungFence, kills, micros, FALSE);
            // Valid by construction, by one of two arguments. Verdicts 1 and 5: hungFence was submitted and, when
            // read, still the unreported head of the queue, so it is in [LastCompletedFenceId, last submitted].
            // Verdict 7: hungFence is this node's observed completion and its validity comes from the range
            // guard of Bc250HangAbortCompletedFence, which refused the report if it was not inside that range. A
            // value outside it would be bugcheck 0x119. ALREADY_RETIRED is the contract's special case of a packet
            // that completed between the timeout and the reset: dxgkrnl treats it as aborted, which is what it
            // asks for (tdr-changes-in-windows-8.md).
            pResetEngine->LastAbortedFenceId = hungFence;
            // Two lines, not one: the log ring's line is 159 characters and the worst-case width gate
            // (tools/quality/guardlog_width.py, BD-070) counts every %lu at ten.
            if (abortReported)
                GuardLog("wddm: *** ResetEngine node %u: nothing on the ring, completed fence %u named as"
                         " aborted, node reopened ***", pResetEngine->NodeOrdinal, hungFence);
            else
                GuardLog("wddm: *** ResetEngine node %u: SOFT RECOVERED, aborted fence %u, node reopened ***",
                         pResetEngine->NodeOrdinal, hungFence);
            GuardLog("wddm: soft recovery: verdict %lu seq %lu vmid %lu, %lu kill(s) in %lu us", verdict, seq, vmid,
                     kills, micros);
            // BD-120. Which of the three the witness did, and the epoch a health reader now sees. The middle one
            // is not a fault report: it is the ordering in which the OS TDR arrived before our own latch, so
            // there was no close to undo and only the interval ended.
            if (node != BC250_WDDM_NODE_3D)
                ;                   // node 2: no start witness (above)
            else if (witness == BC250_START_HEALTH_RECOVERY_REOPENED)
                GuardLog("wddm: start witness reopened after recovery: epoch %llu, ready age and completions"
                         " restart now", witnessEpoch);
            else if (witness == BC250_START_HEALTH_RECOVERY_REARMED)
                GuardLog("wddm: start witness was still open at the recovery: epoch %llu, the hung interval"
                         " ends here", witnessEpoch);
            else
                GuardLog("wddm: start witness stays closed after recovery at epoch %llu: a fault of its own,"
                         " outside this reset, is recorded", witnessEpoch);
            if (abortReported)
                GuardLog("wddm: aborted-fence report: node %u lower boundary %u, last submitted %u (BD-114 7.4)",
                         pResetEngine->NodeOrdinal, lastCompleted, lastSubmitted);
            return STATUS_SUCCESS;
        }
        KeAcquireSpinLock(&wddm->Lock, &irql);
        Bc250HangResetEnd(&wddm->Recovery[node], FALSE, 0);
        KeReleaseSpinLock(&wddm->Lock, irql);
        GuardRecordHangRecovery(verdict, seq, hungFence, kills, micros, FALSE);
        // Not recovered (verdict 2, 3, 4 or 6): retain both closed gates
        // and fall through to today's refusal (then 0x116).
        GuardLog("wddm: ResetEngine node %u: soft recovery verdict %lu, refusing as before",
                 pResetEngine->NodeOrdinal, verdict);
        GuardLog("wddm: soft recovery refused: seq %lu fence %u vmid %lu, %lu kill(s) in %lu us", seq, hungFence,
                 vmid, kills, micros);
        // The bound the fence guard compared with, so that a verdict 4 says on its own which value refused it
        // (trial D needed a dump and a script to find that out).
        if (verdict == BC250_HANG_VERDICT_FENCE_GUARD)
            GuardLog("wddm: soft recovery fence guard: node %u last reported %u (known %d), abort fence %u",
                     pResetEngine->NodeOrdinal, lastCompleted, lastKnown, hungFence);
    }

    // Today's behaviour (HangRecoveryMode off, node 1, or a stage-1 verdict that is not a recovery): the documented
    // answer of hardware that "is incapable of resetting the nodes" - a failure status, after which
    // the scheduler falls back to the adapter-wide ResetFromTimeout. It is also the careful answer: a success
    // with a LastAbortedFenceId outside [last completed, last submitted] is bugcheck 0x119, and a failure names
    // no fence at all. Logged on every call, like the two timeout DDIs and for the same reason.
refuseReset:
    // BD-120: a refusal on THIS node is a fault of its own and stays sticky, exactly as before - the close
    // takes the pending-reset mark with it, so no later reset reopens the witness. A refusal on node 1 or on
    // node 2 says nothing about node 0: node 1 is never soft-recovered by policy, node 2 does not witness the
    // start, and clearing node 0's mark here would leave the node-0 reset that follows with nothing to reopen.
    // TDR recovery S1: with AdapterRecoveryMode on, node 0's refusal keeps the mark too. So the keep-mark close
    // below answers three refusals: node 1, node 2, and node 0 with AdapterRecoveryMode on. The scheduler answers
    // the refusal with ResetFromTimeout, which reopens the witness only when it proves every engine idle; when it
    // cannot, it closes the witness for good, as this line did before S1. The OS TDR usually finds the witness
    // open (BD-152), so there is often no mark to keep: the keep-mark close then records the refusal, and the
    // close of ResetFromTimeout takes the mark for it (start_health.c, RefusedReset).
    if (pResetEngine->NodeOrdinal == BC250_WDDM_NODE_3D &&
        (wddm == NULL || wddm->AdapterRecovery == BC250_ADAPTER_RECOVERY_OFF)) StartHealthClose(device);
    else StartHealthCloseKeepPendingReset(device);
    // A refusal before recovery admission may leave a held submission waiting
    // while the scheduler moves on to ResetFromTimeout (which closes the path). Wake
    // the waiters anyway: one extra retest on a TDR path is cheaper than reasoning about which recovery DDI the
    // scheduler happens to call first.
    if (hAdapter != NULL) GfxRetireSignal((BC250_DEVICE*)hAdapter);
    GuardLog("wddm: *** ResetEngine node %u engine %u: refused, this part has no engine reset ***",
             pResetEngine->NodeOrdinal, pResetEngine->EngineOrdinal);
    return STATUS_NOT_SUPPORTED;
}

// "A driver that supports these functions [per-engine TDR] must also support level zero synchronization for
// DxgkDdiCollectDbgInfo". Level Zero means it may run beside anything, a hanging adapter included, so this body
// takes no lock, reads no device state and does not even log: it has nothing to add to a debug report (stage A
// runs no engine). The structure has no "bytes written" member, so "nothing" has to be said with zeroes: on
// success dxgkrnl takes the whole buffer into the report, and what was in it before is not ours to publish.
// The call counter is a file-scope variable for the same reason the body stays away from Device->Wddm: WddmStop
// frees that block, and this DDI may run beside it (g_CollectDbgInfoCalls, declared with the DDI names).
static DXGKDDI_COLLECTDBGINFO Bc250WddmCollectDbgInfo;
static NTSTATUS Bc250WddmCollectDbgInfo(_In_ const HANDLE hAdapter, _In_ const DXGKARG_COLLECTDBGINFO* pCollectDbgInfo)
{
    UNREFERENCED_PARAMETER(hAdapter);
    (void)InterlockedIncrement(&g_CollectDbgInfoCalls);
    if (pCollectDbgInfo->pBuffer != NULL && pCollectDbgInfo->BufferSize != 0)
        RtlZeroMemory(pCollectDbgInfo->pBuffer, pCollectDbgInfo->BufferSize);
    return STATUS_SUCCESS;
}

// ---- clock and history buffer -------------------------------------------------------------------------------------

// Required next to CalibrateGpuClock: the lab's dxgkrnl (10.0.22621.6199) refuses a render adapter whose table is
// "compiled against WDDM2_0_M2_2_1 or greater, but does not fill in the pfnCalibrateGpuClock or
// pfnSetStablePowerState DDI" (facts M64; E16 run 003 stopped at a point consistent with that check, which is
// not the same as having seen it fail). What it asks for - clocks that do not move while a profiler looks - is the
// lab floor (1000 MHz): fixed-lab never leaves it, and the DPM governor pins itself there while this is on (dpm.c).
static DXGKDDI_SETSTABLEPOWERSTATE Bc250WddmSetStablePowerState;
static VOID Bc250WddmSetStablePowerState(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SETSTABLEPOWERSTATE* pArgs)
{
    if (WddmFirstCalls(WddmOf(hAdapter), WddmDdiSetStablePowerState))
        GuardLog("wddm: SetStablePowerState enabled %u (the DPM governor pins the floor)", pArgs->Enabled ? 1u : 0u);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (hAdapter != NULL && ((const BC250_DEVICE*)hAdapter)->PhoenixKmd != NULL) {
        PhoenixKmdSetStablePowerState((BC250_DEVICE*)hAdapter, pArgs->Enabled ? TRUE : FALSE);
        return;
    }
#endif
    DpmSetStable((BC250_DEVICE*)hAdapter, pArgs->Enabled ? TRUE : FALSE);
}

static unsigned long long CalibrateCpu(void* Context)
{
    UNREFERENCED_PARAMETER(Context);
    return (unsigned long long)KeQueryPerformanceCounter(NULL).QuadPart;
}

// BD-056. The D3D12 runtime hands GpuFrequency to applications as ID3D12CommandQueue::GetTimestampFrequency and the
// pair as GetClockCalibration, and the timestamps they scale are what the CP writes (RELEASE_MEM/EOP), in the SMUIO
// golden TSC's 100 MHz. Until 0.7.197 this answered stage A's CPU clock (the QPC, 10 MHz) as both counters, so every
// D3D12 GPU duration on this stack read 10x too long (frameloop quick-20261002T225506Z: GPU timeline over frame
// interval 10.01 and 9.97). Now: the TSC read as amdgpu reads it (gpu_clock.h), paired with the QPC around it, the
// narrowest of GPU_CLOCK_SAMPLES pairs, and the frequency the UMD already reads from the caps blob
// (device.gpu_counter_freq, 100000 kHz). Node 1 (copy, SDMA) stamps from the same counter and gets the same answer.
// If the BAR does not answer (no mapping, a refused read, all ones), the QPC scaled to that frequency stands in:
// durations stay right, only the correlation with the GPU's own timestamps is lost, and the log says so once.
static DXGKDDI_CALIBRATEGPUCLOCK Bc250WddmCalibrateGpuClock;
static NTSTATUS Bc250WddmCalibrateGpuClock(_In_ const HANDLE hAdapter, _In_ UINT32 NodeOrdinal, _In_ UINT32 EngineOrdinal,
                                           _Out_ DXGKARG_CALIBRATEGPUCLOCK* pClockCalibration)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = WddmOf(hAdapter);
    UINT nodeCount = (wddm != NULL) ? wddm->NodeCount : BC250_WDDM_NODE_COUNT;
    const unsigned long long gpuHz = GpuClockEffectiveHz(
        device != NULL ? &device->ClockTsc : NULL,
        device != NULL ? device->GpuCounterFreqKhz : 0u);
    GPU_CLOCK_PAIR pair = {0};
    int error;

    UNREFERENCED_PARAMETER(EngineOrdinal);
    // ADR 0008 stage D: node 1 accepted once wddm->NodeCount says it exists (design note section 6).
    if (NodeOrdinal != BC250_WDDM_NODE_3D && !(NodeOrdinal == BC250_WDDM_NODE_COPY && nodeCount > BC250_WDDM_NODE_COPY) &&
        !(NodeOrdinal == BC250_WDDM_NODE_COMPUTE && nodeCount > BC250_WDDM_NODE_COMPUTE))
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(pClockCalibration, sizeof(*pClockCalibration));
    {
        BOOLEAN canReadTsc = (device != NULL && device->Mmio != NULL && device->ClockTsc.MmioValid != 0);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (!canReadTsc && device != NULL && PhoenixKmdIsLiveWddm(device) && device->ClockTsc.MmioValid != 0)
            canReadTsc = TRUE;
#endif
        if (canReadTsc) {
            error = GpuClockCalibrate(device, CalibrateRead, CalibrateCpu,
                                      device->ClockTsc.UpperByteOffset,
                                      device->ClockTsc.LowerByteOffset, &pair);
        } else {
            error = 3;
        }
    }
    pClockCalibration->GpuFrequency = gpuHz;
    if (error == 0) {
        pClockCalibration->GpuClockCounter = pair.Gpu;
        pClockCalibration->CpuClockCounter = pair.Cpu;
    } else {
        LARGE_INTEGER qpcHz;
        LARGE_INTEGER qpc = KeQueryPerformanceCounter(&qpcHz);
        pClockCalibration->GpuClockCounter = (qpcHz.QuadPart > 0)
            ? GpuClockScale((ULONGLONG)qpc.QuadPart, (ULONGLONG)qpcHz.QuadPart, gpuHz)
            : (ULONGLONG)qpc.QuadPart;
        pClockCalibration->CpuClockCounter = (ULONGLONG)qpc.QuadPart;
        if (device != NULL && InterlockedCompareExchange(&device->CalibrateFallbackLogged, 1, 0) == 0)
            GuardLog("wddm: CalibrateGpuClock: TSC read skipped/failed (%d: 1 refused, 2 all ones, 3 no TSC desc), "
                     "QPC scaled to %llu Hz stands in", error, gpuHz);
    }
    if (WddmFirstCalls(wddm, WddmDdiCalibrateGpuClock))
        GuardLog("wddm: CalibrateGpuClock node %u, frequency %llu, gpu %llu (tsc %08lX:%08lX%s), cpu %llu, window %llu",
                 NodeOrdinal, pClockCalibration->GpuFrequency, pClockCalibration->GpuClockCounter, pair.Upper, pair.Lower,
                 error ? ", QPC fallback" : "", pClockCalibration->CpuClockCounter, pair.Window);
    return STATUS_SUCCESS;
}

static DXGKDDI_FORMATHISTORYBUFFER Bc250WddmFormatHistoryBuffer;
static NTSTATUS Bc250WddmFormatHistoryBuffer(_In_ const HANDLE hContext, _In_ DXGKARG_FORMATHISTORYBUFFER* pFormatData)
{
    BC250_WDDM_OBJECT* context = WddmObject(hContext, BC250_WDDM_MAGIC_CONTEXT);
    unsigned outCount = 0, outPrec = BC250_HISTORY_PRECISION_64, nextOffset = 0;
    BOOLEAN firstCall = FALSE;
    int r;

    if (context != NULL)
        firstCall = WddmFirstCalls((BC250_WDDM*)context->Device->Wddm, WddmDdiFormatHistoryBuffer);
    if (context == NULL || pFormatData == NULL) return STATUS_INVALID_PARAMETER;
    r = Bc250HistoryFormat64(pFormatData->pHistoryBuffer, pFormatData->HistoryBufferSize,
                             pFormatData->pFormattedBuffer, pFormatData->FormattedBufferSize,
                             pFormatData->Offset, &outCount, &outPrec, &nextOffset);
    if (r != BC250_HIST_OK) {
        if (firstCall)
            GuardLog("wddm: FormatHistoryBuffer refused (r=%d, hist=%u, fmt=%u, off=%u)", r,
                     pFormatData->HistoryBufferSize, pFormatData->FormattedBufferSize, pFormatData->Offset);
        return (r == BC250_HIST_TOO_SMALL) ? STATUS_BUFFER_TOO_SMALL : STATUS_INVALID_PARAMETER;
    }

    pFormatData->NumTimestamps = outCount;
    pFormatData->Precision.PrecisionBits = outPrec;
    pFormatData->Offset = nextOffset;
    if (firstCall)
        GuardLog("wddm: FormatHistoryBuffer %u timestamps, %u bits", pFormatData->NumTimestamps,
                 pFormatData->Precision.PrecisionBits);
    return STATUS_SUCCESS;
}

// ---- display: present and flip --------------------------------------------------------------------------------------

// E20, H3 (ADR 0011: a diagnostic, never the present path of a game). A Blt present of a GDI context names its
// source at DXGK_PRESENT_SOURCE_INDEX of pAllocationList (facts M82): our allocation object, once OpenAllocation
// hands it out, and the surface's GPU virtual address in the context's address space. The source is translated
// through the context's root, checking every page for contiguous VRAM backing. Endpoints alone do not
// establish contiguity for allocations without AccessedPhysically. The source is mapped read-only by physical
// address for this one call - never through BAR0 (facts M32) - and its sub-rectangles are copied into the firmware
// framebuffer the way display.c's CopyRect does it: clamped to the mode, 4 bytes a pixel, no scaling. Nothing is
// cached, so no lifetime is shared with DestroyAllocation, and nothing is written except the framebuffer.
// PASSIVE_LEVEL only (MmUnmapIoSpace); a present is always answered STATUS_SUCCESS whatever happens here.
// The gate's scope (review 16): reading the list entry, looking the handle up and translating the source run for
// every Blt present under the full table with EnableGpuVa, gate or no gate, so that a run with the gate closed
// measures the translation; EnablePresentBlit guards only the mapping and the copy.
static BOOLEAN WddmRedFirst(ULONG Format)
{
    return Format == D3DDDIFMT_A8B8G8R8 || Format == D3DDDIFMT_X8B8G8R8;
}

static void WddmCopyColorRow(UCHAR* Dst, const UCHAR* Src, SIZE_T Bytes, BOOLEAN SwapRB)
{
    SIZE_T i;
    if (!SwapRB) { RtlCopyMemory(Dst, Src, Bytes); return; }
    for (i = 0; i < Bytes; i += 4)
    {
        Dst[i] = Src[i + 2]; Dst[i + 1] = Src[i + 1];
        Dst[i + 2] = Src[i]; Dst[i + 3] = Src[i + 3];
    }
}

// Copy visible pixels row by row: firmware and primary may have different padding.
static BOOLEAN WddmCopyScanoutRows(PVOID Destination, SIZE_T DestinationBytes, ULONG DestinationPitch,
                                  const void* Source, SIZE_T SourceBytes, ULONG SourcePitch,
                                  ULONG Width, ULONG Height)
{
    ULONGLONG srcBytes,dstBytes;
    ULONG row;
    if (!DcnSurfaceBytes(Width,Height,SourcePitch,&srcBytes) || srcBytes>SourceBytes ||
        !DcnSurfaceBytes(Width,Height,DestinationPitch,&dstBytes) || dstBytes>DestinationBytes) return FALSE;
    for (row=0;row<Height;row++)
        RtlCopyMemory((UCHAR*)Destination+(SIZE_T)row*DestinationPitch,
            (const UCHAR*)Source+(SIZE_T)row*SourcePitch,(SIZE_T)Width*4);
    return TRUE;
}

static int WddmPresentTranslate(void* Context, unsigned long long Va,
    unsigned long long* Physical, int* System)
{
    BC250_WDDM_OBJECT* object=(BC250_WDDM_OBJECT*)Context;
    BOOLEAN system=FALSE;
    BOOLEAN result=VidMmTranslate(object->Device,object->RootPhysical,Va,Physical,&system);
    *System=system;
    return result;
}

// BD-289: the end of this present's use of its source mapping. The mapping is kept for the next present (dcn.c's
// DcnBlitMap, blit_map_cache.h), so nothing is unmapped here. In the lab flavour a probed present (bd289_probe.h)
// that found the source PTEs released or mapped elsewhere drops the mapping from the cache without an unmap: an
// unmap would release PTEs this present no longer owns, and a later present must not copy through that VA.
static void WddmEndBlitSource(_Inout_ BC250_DEVICE* Device, _In_ const UCHAR* Map, BOOLEAN Probed)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (Probed && !Bd289ProbeEnd()) DcnBlitForget(Device, Map);
#else
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Map);
    UNREFERENCED_PARAMETER(Probed);
#endif
}

static BOOLEAN WddmAddressMatchesSource0(_In_ const BC250_DEVICE* Device, _In_ const BC250_WDDM* Wddm,
                                         _In_ ULONGLONG Physical)
{
    const BC250_SOURCE_SCANOUT* source = WddmSource((BC250_WDDM*)Wddm, 0u);
    ULONGLONG primaryPhysical = 0;

    return (BOOLEAN)(source != NULL && DcnTranslateCardAddress((ULONGLONG)source->PrimaryAddress.QuadPart,
                                                               Device->VramMcBase,
                                                               (ULONGLONG)Device->VramPhysical.QuadPart,
                                                               Device->VramLength, &primaryPhysical) &&
                     primaryPhysical == Physical);
}

static void WddmPresentBlitOwned(_In_ BC250_WDDM_OBJECT* Context, _In_ const DXGKARG_PRESENT* Present)
{
    BC250_DEVICE* device = Context->Device;
    BC250_WDDM* wddm = (BC250_WDDM*)device->Wddm;
    const DXGK_DISPLAY_INFORMATION* post=device->RuntimePostValid?&device->RuntimePost:&device->Post;
    PUCHAR framebuffer=device->RuntimePostValid?device->RuntimeFramebuffer:device->Framebuffer;
    SIZE_T framebufferLength=device->RuntimePostValid?device->RuntimeFramebufferLength:device->FramebufferLength;
    const ULONGLONG* raw;               // the list, read as qwords: both arms of the union are tried below
    HANDLE handle = NULL;
    BC250_WDDM_OBJECT* object = NULL;
    int reading = 0;
    const BC250_WDDM_ALLOCATION_PRIVATE* alloc = NULL;
    ULONGLONG va = 0, first = 0, last = 0;
    BOOLEAN verbose;
    const UCHAR* map;
    PHYSICAL_ADDRESS physical;
    RECT whole;
    const RECT* rects;
    UINT count, i, rows = 0;
    LONG dx, dy;                        // destination to source offset (no scaling: the rectangles are the same size)
    const char* why = NULL;
    UCHAR* dst;                          // where the copy lands: Device->Framebuffer, or the flipped surface below
    SIZE_T dstLength;
    BOOLEAN toFlip = FALSE, mapFailed = FALSE;    // for the counters and the log line at the end
    BOOLEAN probed = FALSE;                        // BD-289: the lab flavour's probe holds this present's source
    PVOID destinationMap = NULL;
    BOOLEAN destinationPrimary = FALSE, destinationRedFirst = FALSE;
    UINT dstPitch = post->Pitch, dstWidth = DisplaySourceWidth(device), dstHeight = DisplaySourceHeight(device);


    verbose = Bc250LogFirst(wddm->Calls[WddmDdiPresent], BC250_WDDM_LOG_CALLS);
    if (device->RuntimeDisplayChanged && !device->RuntimePostValid) why = "no active runtime target";
    else if (Present->pAllocationList == NULL || Context->AllocationListSize <= DXGK_PRESENT_MAX_INDEX) why = "no list";
    else if (KeGetCurrentIrql() != PASSIVE_LEVEL) why = "IRQL";
    else if (Context->RootPhysical == 0) why = "context has no root";
    else if (framebuffer == NULL || framebufferLength == 0) why = "no framebuffer";
    else if (Present->DstRect.right - Present->DstRect.left != Present->SrcRect.right - Present->SrcRect.left ||
             Present->DstRect.bottom - Present->DstRect.top != Present->SrcRect.bottom - Present->SrcRect.top) why = "scaled";
    if (why != NULL)
    {
        if (Bc250LogFirst(InterlockedIncrement(&wddm->BlitSkips), BC250_WDDM_LOG_CALLS)) GuardLog("wddm: blit skipped: %s", why);
        return;
    }

    // The entry itself was read under __try by 0.7.15 in every logged present (facts M82: readable, handle 0 = what
    // OpenAllocation stored then); the value in it is still not dereferenced, only looked up (review 16).
    // The object found is used after the lock is released: a present's allocation holds dxgkrnl's reference for the
    // length of the call and CloseAllocation comes only once nothing references it (review 17) - and the blob it
    // carries came through OpenAllocation's private data, whose bounds the copy below checks on its own anyway.
    // E20 run 005 (0.7.17, handles handed out): the 24-byte reading's slot 1 still carried handle 0 with 0x8DC000 in
    // its third qword. Under the other arm of the union - 32-byte DXGK_PRESENTALLOCATIONINFO entries - those same
    // qwords are entry 1's handle and virtual address, and entry 0 (qwords 0..3) was never looked at. So both arms
    // are tried, by lookup only: (1) 32-byte entry 0, (2) 24-byte entry 1, (3) 32-byte entry 1; the first whose
    // handle is an object we opened wins, and the reading is logged with the result. The 96 bytes lie in the
    // pointer's page (checked by the caller) and were readable in every present so far.
    raw = (const ULONGLONG*)Present->pAllocationList;
    C_ASSERT(sizeof(DXGK_PRESENTALLOCATIONINFO) == 4 * sizeof(ULONGLONG));
    C_ASSERT(FIELD_OFFSET(DXGK_PRESENTALLOCATIONINFO, AllocationVirtualAddress) == sizeof(ULONGLONG));
    C_ASSERT(FIELD_OFFSET(DXGK_ALLOCATIONLIST, VirtualAddress) == 2 * sizeof(ULONGLONG));
    {
        // M83: 32-byte entry 1 is the source (handle at qword 4, VA at qword 5). Try it before entry 0
        // and before the 24-byte misreading, so a present that also names some other allocation of ours
        // in entry 0 still blits the source. `reading` stays 1, 2, 3 for those three slots.
        static const UINT candidates[3][2] = { { 0, 1 }, { 3, 5 }, { 4, 5 } };
        static const int prefer[3] = { 2, 0, 1 };
        int c, pi;

        for (pi = 0; pi < 3 && object == NULL; pi++)
        {
            c = prefer[pi];
            handle = (HANDLE)(ULONG_PTR)raw[candidates[c][0]];
            object = WddmIndexedObject(wddm, handle, BC250_WDDM_MAGIC_OPENED);
            va = raw[candidates[c][1]];
            reading = c + 1;
        }
    }
    if (object == NULL) why = "no slot names an allocation we opened";
    else
    {
        alloc = &object->Allocation;
        if (WddmSurfaceFormatBpp(alloc->Format, BC250_SURFACE_GDI) != 4) why = "source format";
        else if (alloc->Width == 0 || alloc->Height == 0 || alloc->Pitch < alloc->Width * 4ull ||
                 alloc->Size < (ULONGLONG)alloc->Pitch * alloc->Height || alloc->Size > 0x10000000ull) why = "source geometry";
        else if (va > MAXULONGLONG - alloc->Size) why = "source VA overflow";
        else if ((va & (PAGE_SIZE - 1)) != 0) why = "source VA not page aligned";
    }
    if (why == NULL)
    {
        if (!Bc250PresentVramRange(Context,WddmPresentTranslate,va,alloc->Size,&first,&last))
            why = "source pages not contiguous VRAM";
        else InterlockedIncrement(&wddm->BlitTranslations);
        if (verbose && object != NULL)
            GuardLog("wddm: blit source (reading %d) %p %ux%u pitch %u format %u size 0x%llX va 0x%llX -> 0x%llX .. 0x%llX%s%s", reading,
                     (void*)object, alloc->Width, alloc->Height, alloc->Pitch, alloc->Format, alloc->Size, va, first, last,
                     "", why != NULL ? " REFUSED" : "");
    }
    if (why != NULL)
    {
        if (Bc250LogFirst(InterlockedIncrement(&wddm->BlitSkips), BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: blit skipped: %s (reading %d handle %p va 0x%llX)", why, reading, handle, va);
        return;
    }
    if (!wddm->BlitGate) return;        // translation checked and counted; the copy itself needs the gate

    physical.QuadPart = (LONGLONG)first;
    // BD-289 second form: a kept mapping (blit_map_cache.h). The caller, WddmPresentBlit, holds the scan-out mutex:
    // this function runs only at PASSIVE_LEVEL (refused above otherwise).
    map = (const UCHAR*)DcnBlitMap(device,physical,(SIZE_T)alloc->Size,PAGE_READONLY);
    if (map == NULL)
    {
        if (Bc250LogFirst(InterlockedIncrement(&wddm->BlitSkips), BC250_WDDM_LOG_CALLS)) GuardLog("wddm: blit skipped: no mapping for 0x%llX", first);
        return;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    probed = Bd289ProbeBegin(map, (SIZE_T)alloc->Size, first,
                             VramMappingProtection(device, first, (SIZE_T)alloc->Size, PAGE_READONLY));
#endif

    // Where the picture goes (2026-09-22, ADR 0011 consequences, facts M100): Device->Framebuffer - the POST
    // framebuffer - only until a flip has actually moved HUBP0 off it. Once VidPnFlipEnabled and DcnDiverged
    // are both true, nothing scans the POST framebuffer out any more, so the copy has to land at
    // Device->DcnCurrentAddress instead (dcn.c's DcnScanoutMapping, PASSIVE_LEVEL, guaranteed by the IRQL
    // check above). A mapping failure falls back to the POST framebuffer rather than dropping the present -
    // the picture is still produced somewhere the log can point at, never skipped silently - and is counted
    // apart from the ordinary gate-closed/pre-flip case so the two reasons stay distinguishable.
    dst = (UCHAR*)framebuffer;
    dstLength = framebufferLength;
    if (device->VidPnFlipEnabled && device->DcnDiverged)
    {
        PVOID flipMap = NULL;
        SIZE_T flipLength = 0;
        ULONG flipPitch=0;

        BOOLEAN mapped = DcnScanoutMapping(device, &flipMap, &flipLength, &flipPitch);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if (probed) (void)Bd289ProbeStep(BD289_STEP_SCANOUT);
#endif
        if (mapped)
        {
            dst = (UCHAR*)flipMap;
            dstLength = flipLength;
            dstPitch = flipPitch;
            toFlip = TRUE;
        }
        else
        {
            mapFailed = TRUE;
        }
    }

    // E26: entry 2 can be a window's redirection surface, not the scanout.
    // Honour its VA and geometry. Only the actual primary is mirrored to the
    // firmware framebuffer while the hardware flip gate remains closed.
    if (raw[8] != 0)
    {
        BC250_WDDM_OBJECT* destination = WddmIndexedObject(wddm, (HANDLE)(ULONG_PTR)raw[8], BC250_WDDM_MAGIC_OPENED);
        ULONGLONG dstFirst = 0, dstLast = 0;
        const BC250_WDDM_ALLOCATION_PRIVATE* d = destination ? &destination->Allocation : NULL;
        if (d == NULL || d->Width == 0 || d->Height == 0 || d->Pitch < d->Width * 4ull ||
            d->Size < (ULONGLONG)d->Pitch * d->Height || d->Size > 0x10000000ull ||
            WddmSurfaceFormatBpp(d->Format, BC250_SURFACE_GDI) != 4 ||
            raw[9] > MAXULONGLONG - d->Size ||
            !Bc250PresentVramRange(Context,WddmPresentTranslate,raw[9],d->Size,&dstFirst,&dstLast) ||
            (dstFirst < last + 1 && first < dstLast + 1))
        {
            InterlockedIncrement(&wddm->BlitSkips);
            GuardLog("wddm: blit refused destination geometry, mapping or overlap");
            WddmEndBlitSource(device, map, probed);
            return;
        }
        physical.QuadPart = (LONGLONG)dstFirst;
        destinationMap = DcnBlitMap(device,physical,(SIZE_T)d->Size,PAGE_READWRITE);     // kept, as the source
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if (probed) (void)Bd289ProbeStep(BD289_STEP_DEST);
#endif
        if (destinationMap == NULL)
        {
            InterlockedIncrement(&wddm->BlitSkips);
            WddmEndBlitSource(device, map, probed);
            return;
        }
        dst = (UCHAR*)destinationMap;
        dstLength = (SIZE_T)d->Size;
        dstPitch = d->Pitch; dstWidth = d->Width; dstHeight = d->Height;
        destinationRedFirst = WddmRedFirst(d->Format);
        destinationPrimary = WddmAddressMatchesSource0(device, wddm, dstFirst);
        toFlip = FALSE; // this mapping follows the requested destination, not the diagnostic flip fallback
        if (verbose) GuardLog("wddm: blit destination %ux%u pitch %u va 0x%llX physical 0x%llX %s",
            dstWidth, dstHeight, dstPitch, raw[9], dstFirst, destinationPrimary ? "primary" : "offscreen");
    }

    // M115: dirty sub-rectangles assume the destination already holds the previous frame. The firmware
    // framebuffer does (M84). A flip target does not. M116: the source allocation does not either, outside
    // the rectangles GDI just wrote. M117: copying Device->Framebuffer, the write-combined BAR0 mapping
    // (Post.PhysicAddress 0xC0000000, M20), produced a frame that was 90% zero. M32: a CPU read of BAR0 is
    // not a coherent view of VRAM. The address HUBP was scanning before this flip is DcnFirmwareAddress,
    // captured from the register; M92 measured that as the carve-out base, which is VramPhysical (M31).
    // Seed from that physical address, once per flip target, then the dirty rectangles on top.
    if (toFlip && device->VramEnabled && device->DcnScanoutSeedAddress != device->DcnScanoutMapAddress &&
        framebufferLength != 0 && device->VramLength != 0)
    {
        ULONGLONG vramBase = (ULONGLONG)device->VramPhysical.QuadPart;
        ULONGLONG seedAt = device->RuntimePostValid?(ULONGLONG)post->PhysicAddress.QuadPart:vramBase;
        SIZE_T seedBytes = framebufferLength;
        PHYSICAL_ADDRESS seedPhys;
        PVOID seedMap;

        if (!device->RuntimePostValid && device->DcnFirmwareKnown && device->DcnFirmwareAddress >= vramBase &&
            device->DcnFirmwareAddress - vramBase < device->VramLength)
            seedAt = device->DcnFirmwareAddress;
        if (seedAt >= vramBase && seedAt-vramBase < device->VramLength && seedAt != device->DcnScanoutMapAddress &&
            (ULONGLONG)seedBytes <= device->VramLength - (seedAt - vramBase))
        {
            seedPhys.QuadPart = (LONGLONG)seedAt;
            seedMap = VramMapCpuRange(device,seedPhys,seedBytes,PAGE_READONLY);
            if (seedMap != NULL)
            {
                ULONG firstPixel = *(volatile ULONG*)seedMap;

                BOOLEAN copied=WddmCopyScanoutRows(dst,dstLength,dstPitch,seedMap,seedBytes,
                    post->Pitch,post->Width,post->Height);
                MmUnmapIoSpace(seedMap, seedBytes);
                if (copied)
                {
                    device->DcnScanoutSeedAddress = device->DcnScanoutMapAddress;
                    InterlockedIncrement(&wddm->BlitSeeds);
                    GuardLog("wddm: flip target seeded from VRAM physical 0x%llX, %lu bytes, first pixel 0x%08X, onto 0x%llX",
                             seedAt, (ULONG)seedBytes, firstPixel, device->DcnScanoutMapAddress);
                }
            }
            else if (Bc250LogFirst(InterlockedIncrement(&wddm->BlitSkips), BC250_WDDM_LOG_CALLS))
                GuardLog("wddm: flip target seed failed: no mapping for 0x%llX", seedAt);
        }
    }

    whole = Present->DstRect;
    if (toFlip && Present->SubRectCnt != 0 && Present->pDstSubRects != NULL)
    {
        rects = Present->pDstSubRects;
        count = Present->SubRectCnt;
    }
    else if (toFlip)
    {
        rects = &whole;
        count = 0;
    }
    else
    {
        rects = (Present->SubRectCnt != 0 && Present->pDstSubRects != NULL) ? Present->pDstSubRects : &whole;
        count = (Present->SubRectCnt != 0 && Present->pDstSubRects != NULL) ? Present->SubRectCnt : 1;
    }
    dx = Present->SrcRect.left - Present->DstRect.left;
    dy = Present->SrcRect.top - Present->DstRect.top;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // BD-289 diagnostic, not a fix: a source that is no longer mapped is not read, so that the lab keeps the
    // probe's log lines instead of the 0x0A of 2026-11-02.
    if (probed && !Bd289ProbeStep(BD289_STEP_COPY)) count = 0;
#endif
    for (i = 0; i < count; i++)
    {
        if (verbose && i < 4)
            GuardLog("wddm: blit rect %u (%d,%d)-(%d,%d)", i, rects[i].left, rects[i].top, rects[i].right, rects[i].bottom);
        // Clamp as display.c:CopyRect does: to the firmware mode on the destination side and to the allocation on
        // the source side; a rectangle that ends up empty or outside is simply skipped.
        LONG left = rects[i].left > Present->DstRect.left ? rects[i].left : Present->DstRect.left;
        LONG top = rects[i].top > Present->DstRect.top ? rects[i].top : Present->DstRect.top;
        LONG right = rects[i].right < Present->DstRect.right ? rects[i].right : Present->DstRect.right;
        LONG bottom = rects[i].bottom < Present->DstRect.bottom ? rects[i].bottom : Present->DstRect.bottom;
        LONG y;

        if (left < 0) left = 0;
        if (top < 0) top = 0;
        if (right > (LONG)dstWidth) right = (LONG)dstWidth;
        if (bottom > (LONG)dstHeight) bottom = (LONG)dstHeight;
        if (left + dx < 0 || top + dy < 0 || right + dx > (LONG)alloc->Width || bottom + dy > (LONG)alloc->Height) continue;
        if (right <= left || bottom <= top) continue;
        for (y = top; y < bottom; y++)
        {
            // Use the selected target's actual pitch and bounded allocation.
            // The operation owner excludes a concurrent target-mode change.
            SIZE_T dstOff = (SIZE_T)y * dstPitch + (SIZE_T)left * 4;
            SIZE_T src = (SIZE_T)(y + dy) * alloc->Pitch + (SIZE_T)(left + dx) * 4;
            SIZE_T bytes = (SIZE_T)(right - left) * 4;

            if (dstOff + bytes > dstLength || src + bytes > alloc->Size) break;
            WddmCopyColorRow(dst + dstOff, map + src, bytes,
                WddmRedFirst(alloc->Format) != destinationRedFirst);
            if (destinationPrimary && !device->VidPnFlipEnabled &&
                right <= (LONG)post->Width && y < (LONG)post->Height)
            {
                SIZE_T postOffset = (SIZE_T)y * post->Pitch + (SIZE_T)left * 4;
                if (postOffset + bytes <= framebufferLength)
                    WddmCopyColorRow((UCHAR*)framebuffer + postOffset, map + src, bytes,
                        WddmRedFirst(alloc->Format));
            }
            rows++;
        }
    }
    // BD-289 second form: both mappings stay in the cache for the next present; DcnUnmapScanout releases them at stop.
    WddmEndBlitSource(device, map, probed);
    InterlockedIncrement(&wddm->Blits);
    InterlockedExchange(&wddm->BlitRowsLast, (LONG)rows);
    if ((LONG)rows > wddm->BlitRowsMax) InterlockedExchange(&wddm->BlitRowsMax, (LONG)rows);
    InterlockedExchange(&wddm->BlitReadingLast, reading);
    InterlockedExchange(&wddm->BlitWidthLast, (LONG)alloc->Width);
    InterlockedExchange(&wddm->BlitHeightLast, (LONG)alloc->Height);
    InterlockedExchange(&wddm->BlitPitchLast, (LONG)alloc->Pitch);
    InterlockedExchange(&wddm->BlitSubRectsLast, (LONG)count);
    InterlockedExchange64(&wddm->BlitSourceLast, (LONGLONG)first);
    if (toFlip) InterlockedIncrement(&wddm->BlitsToFlip);
    else if (destinationMap == NULL || (destinationPrimary && !device->VidPnFlipEnabled))
    {
        InterlockedIncrement(&wddm->BlitsToFirmware);
        if (mapFailed) InterlockedIncrement(&wddm->BlitsMapFailed);
    }
    if (verbose)
        GuardLog("wddm: blit %u rectangles, %u rows copied, destination %s%s", count, rows,
                 destinationMap ? (destinationPrimary ? "primary allocation" : "offscreen allocation") :
                 (toFlip ? "flipped surface" : "POST framebuffer"), mapFailed ? " (mapping failed, fell back)" : "");
}

// The compatibility CPU path can run while a new sink is being detected.
// Serialize its geometry and surface access with passive connector transactions;
// high-IRQL Present calls retain the original no-copy result.
static void WddmPresentBlit(_In_ BC250_WDDM_OBJECT* Context, _In_ const DXGKARG_PRESENT* Present)
{
    BOOLEAN passive=KeGetCurrentIrql()==PASSIVE_LEVEL;
    BOOLEAN owned=ConnectorIsEnabled(Context->Device) && passive;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bd289BlitArrive();              // BD-289 r3: blits on their way, before any lock
#endif
    if (owned) ConnectorOperationAcquire(Context->Device);
    // BD-289: one CPU blit at a time owns the flip target mapping, in every case, connector or not. Without it two
    // blits after a flip could both release the old mapping, and the second MmUnmapIoSpace released the PTEs of
    // the other blit's new source mapping (0x0A of 2026-11-02). Above PASSIVE_LEVEL WddmPresentBlitOwned refuses
    // before it maps anything, so it needs no lock there.
    if (passive) DcnScanoutLock(Context->Device);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bd289BlitEnter(passive);        // blits inside, and whether this one holds the scan-out mutex
#endif
    WddmPresentBlitOwned(Context,Present);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bd289BlitLeave();
#endif
    if (passive) DcnScanoutUnlock(Context->Device);
    if (owned) ConnectorOperationRelease(Context->Device);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Bd289BlitDepart();
#endif
}

// One STATUS_INVALID_PARAMETER of WddmBuildGpuPresent. The lab flavour counts it by the check that returned it; the first
// refusals of a start also write what the Present carried: the flags and the context, the DMA buffer, the
// rectangles, the first sub-rectangle, the two GPU virtual addresses (Va, when they were read) and the two
// allocations (Allocations, when the snapshot has run). Detail names the check more closely: for the emitter, its
// result times 100 plus WddmGpuPresentEmitterRule; for a virtual address, the side plus 1.
static NTSTATUS WddmGpuPresentRefuse(BC250_WDDM* Wddm, const BC250_WDDM_OBJECT* Context,
    const DXGKARG_PRESENT* Present, BC250_GPU_PRESENT_STEP Step, UINT Detail,
    const ULONGLONG* Va, const BC250_WDDM_ALLOCATION_PRIVATE* Allocations)
{
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    LONG64 refusal;
    UINT i;
    InterlockedIncrement64(&Wddm->GpuPresentParameterRefusals[Step]);
    // Slot 0 is never a step: it counts all refusals and bounds the log.
    refusal=InterlockedIncrement64(&Wddm->GpuPresentParameterRefusals[Bc250GpuPresentRefusals]);
    if (refusal>BC250_GPU_PRESENT_REFUSAL_LOGS) return STATUS_INVALID_PARAMETER;
    GuardLog("wddm: GPU Present param%lld step%u detail%u flags%x node%u umd%u list%u",
        refusal,(UINT)Step,Detail,Present->Flags.Value,Context->NodeOrdinal,(UINT)Context->UmdContext,
        Context->AllocationListSize);
    GuardLog("wddm: GPU Present param%lld dma%u priv%u off%u rects%u ib%llX",
        refusal,Present->DmaSize,Present->DmaBufferPrivateDataSize,Present->MultipassOffset,Present->SubRectCnt,
        (ULONGLONG)Present->DmaBufferGpuVirtualAddress);
    GuardLog("wddm: GPU Present param%lld src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld",
        refusal,Present->SrcRect.left,Present->SrcRect.top,Present->SrcRect.right,Present->SrcRect.bottom,
        Present->DstRect.left,Present->DstRect.top,Present->DstRect.right,Present->DstRect.bottom);
    if (Present->SubRectCnt && Present->pDstSubRects)
        GuardLog("wddm: GPU Present param%lld sub0 %ld,%ld,%ld,%ld",refusal,
            Present->pDstSubRects[0].left,Present->pDstSubRects[0].top,
            Present->pDstSubRects[0].right,Present->pDstSubRects[0].bottom);
    if (Va) GuardLog("wddm: GPU Present param%lld va%llX/%llX",refusal,Va[0],Va[1]);
    if (Allocations)
        for (i=0;i<2;i++)
            GuardLog("wddm: GPU Present param%lld side%u %ux%u pitch%u fmt%u bytes%llu",refusal,i,
                Allocations[i].Width,Allocations[i].Height,Allocations[i].Pitch,Allocations[i].Format,
                Allocations[i].Size);
#else
    // The release flavour keeps the status and drops the counters and the lines.
    UNREFERENCED_PARAMETER(Wddm); UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(Present);
    UNREFERENCED_PARAMETER(Step); UNREFERENCED_PARAMETER(Detail); UNREFERENCED_PARAMETER(Va);
    UNREFERENCED_PARAMETER(Allocations);
#endif
    return STATUS_INVALID_PARAMETER;
}

// For the refusal line only: the first rule of the Present geometry (blit_plan.c Bc250PlanPresentRun, gfx_blt.c)
// that the Present breaks. 1 the source rectangle is not inside the source, 2 the destination rectangle is
// inverted, 4 a sub-rectangle is not inside the destination, 5 the two allocations overlap, 6 the two pixel
// sizes differ, 0 none of these (a surface rule or a span rule). Rule 3 (a size difference) is not a refusal
// any more: DstRect and SrcRect give the stretch factor, and DstRect may leave the destination surface.
static int WddmGpuPresentRectInside(const BC250_BLIT_RECT* Rect, const BC250_BLIT_SURFACE* Surface)
{
    return Rect->Left>=0 && Rect->Top>=0 && Rect->Right>=Rect->Left && Rect->Bottom>=Rect->Top &&
        (UINT)Rect->Right<=Surface->Width && (UINT)Rect->Bottom<=Surface->Height;
}
static UINT WddmGpuPresentEmitterRule(const BC250_BLIT_SURFACE* Surface, const BC250_BLIT_RECT* Src,
    const BC250_BLIT_RECT* Dst, const BC250_BLIT_RECT* Dirty, UINT Count, const ULONGLONG* Va)
{
    UINT i;
    if (!WddmGpuPresentRectInside(Src,Surface)) return 1;
    if (Dst->Right<Dst->Left || Dst->Bottom<Dst->Top) return 2;
    for (i=0;Dirty && i<Count;i++)
        if (!WddmGpuPresentRectInside(Dirty+i,Surface+1)) return 4;
    if (Va[0]<=Va[1] ? Va[1]-Va[0]<Surface[0].Bytes : Va[0]-Va[1]<Surface[1].Bytes) return 5;
    if (Surface[0].BytesPerPixel!=Surface[1].BytesPerPixel) return 6;
    return 0;
}

// Build a complete OS-owned IB. The gate remains diagnostic until CDD/UMD
// admission, cache ordering and lifecycle have been verified on the exact build.
static NTSTATUS WddmBuildGpuPresent(BC250_WDDM_OBJECT* Context, DXGKARG_PRESENT* Present)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Context->Device->Wddm;
    HANDLE handles[2];
    BC250_WDDM_ALLOCATION_PRIVATE allocations[2];
    BC250_BLIT_SURFACE surface[2];
    BC250_BLIT_RECT src, dst, *dirty=NULL;
    ULONGLONG va[2]={0,0}, ib=Present->DmaBufferGpuVirtualAddress;
    ULONG record[BC250_GFX_PRESENT_RECORD_BYTES/sizeof(ULONG)];
    UINT i,rule,next=Present->MultipassOffset,written=0;
    BC250_GFX_BLIT_RESULT result;
    // Every STATUS_INVALID_PARAMETER below goes through WddmGpuPresentRefuse with the check that failed.
#define BC250_REFUSE(step,detail,vas,allocs) return WddmGpuPresentRefuse(wddm,Context,Present,(step),(detail),(vas),(allocs))
    // BC2C UMD admission is withheld until source AND destination residency on
    // that exact submitting device is established. ACQUIRE_MEM is not a wait
    // for another queue, and an allocation-list entry does not confer residency.
    if (Context->UmdContext) BC250_REFUSE(Bc250GpuPresentUmdContext,0,NULL,NULL);
    // BD-440: Blt (0x01) alone, or Blt|LinearToSrgb (0x41) when DXGI presents a floating-point swap chain whose
    // UMD already converted the linear back buffer into an 8-bit sRGB-encoded shadow. LinearToSrgb on a format
    // without an sRGB encoding (such as an unconverted A16B16G16R16F surface) is refused below with
    // STATUS_GRAPHICS_CANNOTCOLORCONVERT.
    if (Present->Flags.Value!=1 && Present->Flags.Value!=(1u|0x40u))
        BC250_REFUSE(Bc250GpuPresentFlags,0,NULL,NULL);
    if (Context->NodeOrdinal!=BC250_WDDM_NODE_3D) BC250_REFUSE(Bc250GpuPresentNode,0,NULL,NULL);
    if (!Present->pAllocationInfo || Context->AllocationListSize<=DXGK_PRESENT_MAX_INDEX)
        BC250_REFUSE(Bc250GpuPresentAllocationList,0,NULL,NULL);
    if (Present->SubRectCnt && !Present->pDstSubRects) BC250_REFUSE(Bc250GpuPresentSubRectArray,0,NULL,NULL);
    // A malformed available buffer is not exhaustion: retrying an equally
    // sized buffer cannot repair its alignment or an absent backing pointer.
    if ((Present->DmaSize && !Present->pDmaBuffer) ||
        ((ULONG_PTR)Present->pDmaBuffer&3u) ||
        (Present->DmaBufferPrivateDataSize && !Present->pDmaBufferPrivateData))
        BC250_REFUSE(Bc250GpuPresentDmaBuffer,0,NULL,NULL);
    // DXGKARG_PRESENT reports remaining private bytes, not the context's
    // original capacity. Exhaustion can legitimately require buffer rotation.
    // Fresh non-UMD contexts have enough room for both our IB and its record.
    C_ASSERT(PAGE_SIZE>=64 && !(PAGE_SIZE&31u));
    C_ASSERT(sizeof(BC250_PRESENT_PACKET)>=BC250_GFX_PRESENT_RECORD_BYTES);
    if (Present->DmaSize<64 || Present->DmaBufferPrivateDataSize<sizeof(record))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (Present->DmaSize&31u) BC250_REFUSE(Bc250GpuPresentDmaAlignment,0,NULL,NULL);
    if (!Bc250GfxPresentRecord(record,sizeof(record),ib,Present->DmaSize))
        BC250_REFUSE(Bc250GpuPresentRecord,0,NULL,NULL);
    for (i=0;i<2;i++) {
        const DXGK_PRESENTALLOCATIONINFO* info=Present->pAllocationInfo+
            (i ? DXGK_PRESENT_DESTINATION_INDEX : DXGK_PRESENT_SOURCE_INDEX);
        if (info->PhysicalAdapterIndex) BC250_REFUSE(Bc250GpuPresentPhysicalAdapter,i+1,NULL,NULL);
        handles[i]=info->hDeviceSpecificAllocation;
    }
    {
        BC250_SNAPSHOT_REFUSAL why;
        BC250_WDDM_ALLOCATION_PRIVATE seen[2];
        UINT side;
        LONG64 refusal;
        if (!WddmSnapshotPresentAllocations(wddm,Context->OwnerDevice,handles,allocations,&why,&side,seen)) {
            // BD-065: the status stays INVALID_HANDLE for every reason, as before. A format mismatch is
            // documented as CANNOTCOLORCONVERT, after which the runtime stops the application; a dropped
            // frame is kept until that change of status has been measured on the lab.
            if ((UINT)why<Bc250SnapshotRefusalCount)
                InterlockedIncrement64(&wddm->GpuPresentSnapshotRefusals[why]);
            // Slot 0 (Admitted) is never a reason: it counts all refusals and bounds the log.
            refusal=InterlockedIncrement64(&wddm->GpuPresentSnapshotRefusals[Bc250SnapshotAdmitted]);
            if (refusal<=BC250_GPU_PRESENT_REFUSAL_LOGS)
                GuardLog("wddm: GPU Present refused%lld reason%u side%u ctx%p owner%p src%p fmt%u %ux%u pitch%u dst%p fmt%u %ux%u pitch%u",
                    refusal,(UINT)why,side,(void*)Context,(void*)Context->OwnerDevice,
                    handles[0],seen[0].Format,seen[0].Width,seen[0].Height,seen[0].Pitch,
                    handles[1],seen[1].Format,seen[1].Width,seen[1].Height,seen[1].Pitch);
            return STATUS_INVALID_HANDLE;
        }
    }
    for (i=0;i<2;i++) {
        const DXGK_PRESENTALLOCATIONINFO* info=Present->pAllocationInfo+
            (i ? DXGK_PRESENT_DESTINATION_INDEX : DXGK_PRESENT_SOURCE_INDEX);
        const BC250_WDDM_ALLOCATION_PRIVATE* a=&allocations[i];
        const AMDGPU_WDDM_SURFACE_FORMAT* row=amdgpu_wddm_surface_format_by_d3dddi(a->Format);
        if (!row || !Bc250BlitPixelBytesSupported(row->bytes_per_pixel))
            return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
        // CP DMA cannot apply gamma: accept LinearToSrgb (0x40) only on formats with an sRGB display encoding
        // (8-bit shadows already gamma-encoded by the UMD Blt), never on unconverted linear float or 10-bit surfaces.
        if ((Present->Flags.Value&0x40u) && !row->dxgi_srgb)
            return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
        surface[i].Width=a->Width;surface[i].Height=a->Height;surface[i].Pitch=a->Pitch;
        surface[i].Bytes=a->Size;surface[i].BytesPerPixel=row->bytes_per_pixel;
        va[i]=info->AllocationVirtualAddress;
        if (!va[i] || (va[i]&(PAGE_SIZE-1)) || !a->Size || va[i]>MAXULONGLONG-(a->Size-1))
            BC250_REFUSE(Bc250GpuPresentVirtualAddress,i+1,va,allocations);
        // The active command allocation must never be a copy source or target.
        if (ib<=va[i] ? va[i]-ib<Present->DmaSize : ib-va[i]<a->Size)
            BC250_REFUSE(Bc250GpuPresentIbOverlap,i+1,va,allocations);
    }
    src.Left=Present->SrcRect.left;src.Top=Present->SrcRect.top;
    src.Right=Present->SrcRect.right;src.Bottom=Present->SrcRect.bottom;
    dst.Left=Present->DstRect.left;dst.Top=Present->DstRect.top;
    dst.Right=Present->DstRect.right;dst.Bottom=Present->DstRect.bottom;
    if (Present->SubRectCnt) {
        if (Present->SubRectCnt>MAXULONG/sizeof(*dirty)) BC250_REFUSE(Bc250GpuPresentSubRectCount,0,va,allocations);
        dirty=ExAllocatePool2(POOL_FLAG_NON_PAGED,(SIZE_T)Present->SubRectCnt*sizeof(*dirty),BC250_WDDM_TAG);
        if (!dirty) return STATUS_INSUFFICIENT_RESOURCES;
        for(i=0;i<Present->SubRectCnt;i++) {
            dirty[i].Left=Present->pDstSubRects[i].left;dirty[i].Top=Present->pDstSubRects[i].top;
            dirty[i].Right=Present->pDstSubRects[i].right;dirty[i].Bottom=Present->pDstSubRects[i].bottom;
        }
    }
    result=Bc250EmitGfxPresentBltList(surface,surface+1,&src,&dst,dirty,Present->SubRectCnt,
        va[0],va[1],Present->MultipassOffset,&next,Present->pDmaBuffer,Present->DmaSize/4u,&written);
    rule=result!=Bc250GfxBltDone && result!=Bc250GfxBltMore ?
        WddmGpuPresentEmitterRule(surface,&src,&dst,dirty,Present->SubRectCnt,va) : 0;
    if (dirty) ExFreePoolWithTag(dirty,BC250_WDDM_TAG);
    if (result!=Bc250GfxBltDone && result!=Bc250GfxBltMore)
        BC250_REFUSE(Bc250GpuPresentEmitter,(UINT)result*100u+rule,va,allocations);
    // Consume the entire aligned DMA buffer, one record/IB. This prevents two
    // Present records being appended while the consumer expects one exact span.
    if (written!=Present->DmaSize/4u) BC250_REFUSE(Bc250GpuPresentWritten,written,va,allocations);
    // Once per Present, on its first pass: a stretch (point sampled) and a DstRect past the destination surface.
    if (!Present->MultipassOffset) {
        if ((LONGLONG)src.Right-src.Left!=(LONGLONG)dst.Right-dst.Left ||
            (LONGLONG)src.Bottom-src.Top!=(LONGLONG)dst.Bottom-dst.Top)
            InterlockedIncrement64(&wddm->GpuPresentScaled);
        if (!WddmGpuPresentRectInside(&dst,surface+1)) InterlockedIncrement64(&wddm->GpuPresentClipped);
    }
    KeMemoryBarrier();
    RtlCopyMemory(Present->pDmaBufferPrivateData,record,sizeof(record));
    Present->pDmaBuffer=(UCHAR*)Present->pDmaBuffer+Present->DmaSize;
    Present->pDmaBufferPrivateData=(UCHAR*)Present->pDmaBufferPrivateData+sizeof(record);
    Present->MultipassOffset=next;
    if (InterlockedIncrement64(&wddm->GpuPresentRecords)<=16) {
        GuardLog("wddm: GPU Present built ctx%p ib%llX bytes%u next%u more%u",
            (void*)Context,ib,Present->DmaSize,next,result==Bc250GfxBltMore);
        GuardLog("wddm: GPU Present build ctx%p owner%p root%llX irql%u",
            (void*)Context,(void*)Context->OwnerDevice,Context->RootPhysical,(UINT)KeGetCurrentIrql());
        for (i=0;i<2;i++)
            GuardLog("wddm: GPU Present surface%u handle%p va%llX %ux%u pitch%u fmt%u bytes%llu",
                i,handles[i],va[i],allocations[i].Width,allocations[i].Height,
                allocations[i].Pitch,allocations[i].Format,allocations[i].Size);
    }
    return result==Bc250GfxBltMore ? STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER : STATUS_SUCCESS;
#undef BC250_REFUSE
}

// Diagnostic only: no mapping, pixel access or GPU work. Uses the producer's
// GpuMmu list contract and locked snapshot even when the producer gate is 0.
static void WddmObservePresent(BC250_WDDM_OBJECT* Context, const DXGKARG_PRESENT* Present)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Context->Device->Wddm;
    BC250_PRESENT_OBSERVATION* o;
    LONG64 call;
    UINT i;
    if (!wddm || !Present->Flags.Blt ||
        (!wddm->HandleIdentityProbe && !wddm->CddDwmInterop)) return;
    call=InterlockedIncrement64(&wddm->PresentObservationCalls);
    if (call<=0 || call>BC250_PRESENT_OBSERVATIONS) return;
    o=&wddm->PresentObservations[call-1];
    o->InterruptTime=KeQueryInterruptTime();
    o->Qpc=(ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    o->Context=Context;o->OwnerDevice=Context->OwnerDevice;
    o->Flags=Present->Flags.Value;o->Node=Context->NodeOrdinal;
    o->UmdContext=Context->UmdContext;o->SystemContext=Context->SystemContext;
    o->ListSize=Context->AllocationListSize;
    o->DmaBytes=Present->DmaSize;o->PrivateBytes=Present->DmaBufferPrivateDataSize;
    o->Offset=Present->MultipassOffset;o->SubRects=Present->SubRectCnt;
    o->Src=Present->SrcRect;o->Dst=Present->DstRect;
    if (Present->pAllocationInfo && Context->AllocationListSize>DXGK_PRESENT_MAX_INDEX) {
        for (i=0;i<2;i++) {
            const DXGK_PRESENTALLOCATIONINFO* a=Present->pAllocationInfo+
                (i ? DXGK_PRESENT_DESTINATION_INDEX : DXGK_PRESENT_SOURCE_INDEX);
            o->Handles[i]=a->hDeviceSpecificAllocation;
            o->PhysicalAdapter[i]=a->PhysicalAdapterIndex;
            o->Va[i]=a->AllocationVirtualAddress;
        }
        o->ListValid=TRUE;
        if (!o->PhysicalAdapter[0] && !o->PhysicalAdapter[1])
            o->SnapshotValid=WddmSnapshotPresentAllocations(wddm,Context->OwnerDevice,
                o->Handles,o->Allocations,NULL,NULL,NULL);
    }
    InterlockedExchange(&o->Published,1);
}

// The first Blt present of a DDI device while either interop switch is open marks the session (interop.c), so a
// death from here on closes both switches at the next start. Once per device; DestroyDevice ends it.
static void WddmInteropUse(BC250_WDDM_OBJECT* Context, const DXGKARG_PRESENT* Present)
{
    BC250_WDDM* wddm=(BC250_WDDM*)Context->Device->Wddm;
    BC250_WDDM_OBJECT* owner;
    if (!wddm || !Present->Flags.Blt || (!wddm->GpuPresentGate && !wddm->CddDwmInterop)) return;
    owner=WddmObject(Context->OwnerDevice,BC250_WDDM_MAGIC_DEVICE);
    if (!owner || InterlockedCompareExchange(&owner->InteropUser,1,0)!=0) return;
    if (!InteropUserBegin(Context->Device)) InterlockedExchange(&owner->InteropUser,0);
}

// BD-170: a flip that dxgkrnl sends down the DMA-buffer path. With FlipOnVSyncMmIo and FlipImmediateMmIo both
// declared (WddmDriverCaps), every flip this driver does is an MMIO flip: Present gets
// pDmaBuffer NULL and the flip itself arrives through SetVidPnSourceAddress (d3dkmddi.md:9701). A flip with a
// DMA buffer needs commands that flip from the GPU's own stream, and this driver has none. Until BD-170 such a
// call returned STATUS_SUCCESS with nothing written; dxgkrnl then asserted on the empty buffer (its AzureTriage
// events 9323 and 9372 in the a02 trace) and put the device in error. Now it is refused with the status of the
// DDI's table that says so, STATUS_ILLEGAL_INSTRUCTION (d3dkmddi.md:9640, "instructions that graphics hardware
// cannot support"): no byte written, no pointer moved, no completion pretended. It is counted, and its first
// calls are logged.
static NTSTATUS WddmPresentDmaFlip(_In_opt_ BC250_WDDM* Wddm, _In_ const DXGKARG_PRESENT* Present)
{
    LONG count;
    if (!Present->Flags.Flip || Present->pDmaBuffer == NULL) return STATUS_SUCCESS;
    count = Wddm != NULL ? InterlockedIncrement(&Wddm->DmaFlipsRefused) : 1;
    if (Bc250LogFirst(count, BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: Present refused a DMA-buffer flip: flags 0x%08X, %u DMA bytes (this driver flips by MMIO only)",
                 Present->Flags.Value, Present->DmaSize);
    return STATUS_ILLEGAL_INSTRUCTION;
}

// ---- HLK gap G1: kernel-mode GDI hardware acceleration -----------------------------------------
//
// docs/design/gdi-hw-accel.md holds the design; this is the one layer that may see a WDK type. The
// arithmetic, the admission and the command stream are gdi_pixel.h, gdi_render.c and gdi_emit.c,
// which carry no WDK header and are tested on the development PC
// (driver/kmd/test/run_gdi_render.ps1, the 'gdi-render' gate of tools/quality/quick.ps1).
//
// DxgkDdiRenderGdi, not DxgkDdiRenderKm: "DxgkDdiRenderGdi is used when submitting Windows Graphics
// Device Interface (GDI) commands for contexts that support virtual addressing"
// (ref/ddi-display/d3dkmddi.md, DXGKDDI_RENDERGDI), and every context this adapter creates declares
// VirtualAddressing. DXGKARG_RENDERGDI has no patch-location list at all, so the absent
// DxgkDdiPatch and ContextInfo.Caps.NoPatchingRequired stay exactly as they are.
//
// Two contract sentences shape everything below, and both are worth reading twice:
//
//   1. DXGKDDI_RENDERGDI's return table has two rows: STATUS_SUCCESS, "The submitted command is
//      well-formed", and "(other) - All other return values will lead to the OS bugcheck".
//   2. The guaranteed contract DMA buffer model (display/using-the-guaranteed-contract-dma-buffer-
//      model.md): "The display miniport driver must be able to translate one command buffer into
//      exactly one DMA buffer ... The display miniport driver cannot return status that indicates
//      it is out of DMA buffer space ... doing so results in the video memory manager bug checking
//      the system."
//
// The documented RenderGdi return contract does not permit a shortage/retry status. The separate
// RenderKm return table does, but it does not grant that behavior to this virtual-addressing DDI.
// This implementation returns STATUS_SUCCESS and does not use MultipassOffset. A command it cannot
// translate is counted, logged and dropped: a correctness limitation, not a valid retry or fallback.
// Admission and capacity need independent validation. Success and counters do not prove completed drawing.


// gdi_render.h and gdi_pixel.h are plain integers; these tie every one of them to the WDK's own ABI,
// so a header change that moves a value breaks the build instead of the screen.
C_ASSERT(BC250_GDIOP_BITBLT == DXGK_GDIOP_BITBLT);
C_ASSERT(BC250_GDIOP_COLORFILL == DXGK_GDIOP_COLORFILL);
C_ASSERT(BC250_GDIOP_ALPHABLEND == DXGK_GDIOP_ALPHABLEND);
C_ASSERT(BC250_GDIOP_STRETCHBLT == DXGK_GDIOP_STRETCHBLT);
C_ASSERT(BC250_GDIOP_ESCAPE == DXGK_GDIOP_ESCAPE);
C_ASSERT(BC250_GDIOP_TRANSPARENTBLT == DXGK_GDIOP_TRANSPARENTBLT);
C_ASSERT(BC250_GDIOP_CLEARTYPEBLEND == DXGK_GDIOP_CLEARTYPEBLEND);
C_ASSERT(BC250_GDI_ROP_INVALID == DXGK_GDIROP_INVALID);
C_ASSERT(BC250_GDI_ROP_SRCCOPY == DXGK_GDIROP_SRCCOPY);
C_ASSERT(BC250_GDI_ROP_SRCINVERT == DXGK_GDIROP_SRCINVERT);
C_ASSERT(BC250_GDI_ROP_SRCAND == DXGK_GDIROP_SRCAND);
C_ASSERT(BC250_GDI_ROP_SRCOR == DXGK_GDIROP_SRCOR);
C_ASSERT(BC250_GDI_ROP_ROP3 == DXGK_GDIROP_ROP3);
C_ASSERT(BC250_GDI_CF_INVALID == DXGK_GDIROPCF_INVALID);
C_ASSERT(BC250_GDI_CF_PATCOPY == DXGK_GDIROPCF_PATCOPY);
C_ASSERT(BC250_GDI_CF_PATINVERT == DXGK_GDIROPCF_PATINVERT);
C_ASSERT(BC250_GDI_CF_PDXN == DXGK_GDIROPCF_PDXN);
C_ASSERT(BC250_GDI_CF_DSTINVERT == DXGK_GDIROPCF_DSTINVERT);
C_ASSERT(BC250_GDI_CF_PATAND == DXGK_GDIROPCF_PATAND);
C_ASSERT(BC250_GDI_CF_PATOR == DXGK_GDIROPCF_PATOR);
C_ASSERT(BC250_GDI_CF_ROP3 == DXGK_GDIROPCF_ROP3);
C_ASSERT(BC250_GDI_INVALID_GAMMA == D3DKM_INVALID_GAMMA_INDEX);
C_ASSERT(BC250_GDISURFACE_TEXTURE == D3DKMDT_GDISURFACE_TEXTURE);
C_ASSERT(BC250_GDISURFACE_STAGING_CPUVISIBLE == D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE);
C_ASSERT(BC250_GDISURFACE_STAGING == D3DKMDT_GDISURFACE_STAGING);
C_ASSERT(BC250_GDISURFACE_LOOKUPTABLE == D3DKMDT_GDISURFACE_LOOKUPTABLE);
C_ASSERT(BC250_GDISURFACE_TEXTURE_CROSSADAPTER == D3DKMDT_GDISURFACE_TEXTURE_CROSSADAPTER);
C_ASSERT(BC250_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER == D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER);
C_ASSERT(BC250_FORMAT_R5G6B5 == D3DDDIFMT_R5G6B5);
C_ASSERT(BC250_FORMAT_X8B8G8R8 == D3DDDIFMT_X8B8G8R8);
C_ASSERT(BC250_FORMAT_A2R10G10B10 == D3DDDIFMT_A2R10G10B10);
C_ASSERT(BC250_FORMAT_A2B10G10R10_XR_BIAS == D3DDDIFMT_A2B10G10R10_XR_BIAS);
// MaxTextureWidthShift 2 with DXGK_TEXTURE_SIZE_SHIFT 11 is 8192, which is the extent gdi_render.c
// refuses above (its GDI_MAX_EXTENT). The caps answer and the admission come from the same number.
C_ASSERT((1u << (2u + DXGK_TEXTURE_SIZE_SHIFT)) == 8192u);
// The rectangles are copied field by field below; this only says that nothing was forgotten.
C_ASSERT(sizeof(BC250_GDI_RECT) == sizeof(RECT));

// One allocation-list entry, as the contract layer needs it. The same discipline as
// WddmSnapshotPresentAllocations: the handle is a value until the object index returns it, both
// descriptors are compared and copied under the lock, and no object pointer escapes. Serial is the
// backing allocation's adapter-unique identity, which is what tells two list entries naming one
// allocation apart from two entries naming two.
static int WddmGdiSurfaceAt(BC250_WDDM* Wddm, const BC250_WDDM_OBJECT* Context,
    const DXGK_ALLOCATIONLIST* List, UINT ListSize, UINT Index,
    BC250_GDI_SURFACE* Surface, ULONGLONG* Va, ULONGLONG* Serial)
{
    BC250_WDDM_ALLOCATION_PRIVATE allocation;
    ULONG type = 0, bpp;
    KIRQL irql;
    int found = 0;

    RtlZeroMemory(Surface, sizeof(*Surface));
    RtlZeroMemory(&allocation, sizeof(allocation));
    *Va = 0;
    *Serial = 0;
    if (Index >= ListSize) return 0;
    KeAcquireSpinLock(&Wddm->Lock, &irql);
    if (!Wddm->Stopping)
    {
        BC250_WDDM_OBJECT* opened = (BC250_WDDM_OBJECT*)Bc250ObjectIndexFind(&Wddm->ObjectIndex,
            List[Index].hDeviceSpecificAllocation);
        if (opened != NULL && opened->Magic == BC250_WDDM_MAGIC_OPENED && !opened->UmdAlloc &&
            !WddmGdiCrossAdapterType(opened->GdiType) && opened->OwnerDevice == Context->OwnerDevice)
        {
            BC250_WDDM_OBJECT* backing = WddmBackingAllocationLocked(Wddm, opened);
            if (backing != NULL && !backing->UmdAlloc &&
                RtlCompareMemory(&backing->Allocation, &opened->Allocation,
                    sizeof(opened->Allocation)) == sizeof(opened->Allocation))
            {
                allocation = opened->Allocation;
                type = opened->GdiType;
                *Serial = backing->Serial;
                found = 1;
            }
        }
    }
    KeReleaseSpinLock(&Wddm->Lock, irql);
    if (!found) return 0;
    bpp = WddmSurfaceFormatBpp(allocation.Format, BC250_SURFACE_GDI);
    if (!bpp || !allocation.Width || !allocation.Height || !allocation.Size) return 0;
    *Va = List[Index].VirtualAddress;
    // The address is the one number here that a copy is written with: four-byte aligned, as the
    // pitch contract (AlignmentShift 2) requires of every row, and its span must not wrap.
    if (!*Va || (*Va & 3u) || *Va > MAXULONGLONG - (allocation.Size - 1u)) { *Va = 0; return 0; }
    Surface->Width = allocation.Width;
    Surface->Height = allocation.Height;
    Surface->Pitch = allocation.Pitch;
    Surface->Bpp = bpp;
    Surface->Bytes = allocation.Size;
    Surface->RedFirst = WddmRedFirst(allocation.Format) ? 1u : 0u;
    // GdiType 0 is a legacy LB7A surface - a CDD or compositor surface that did not come through
    // GetStandardAllocationDriverData - and D3DKMDT_GDISURFACETYPE has no such value. TEXTURE is the
    // conservative reading: the command's own pitch member is ignored for that type, which is what
    // we want for a surface whose pitch this driver placed itself.
    Surface->Type = type ? type : BC250_GDISURFACE_TEXTURE;
    Surface->Present = 1;
    return 1;
}


// Resolve the allocation-list indices one command names into a small local table and rewrite the
// command's indices to point at it, so that the contract layer never needs a 256-entry array. An
// index that appears twice keeps one slot, which is what lets gdi_render.c see a same-surface
// operation; two different indices that resolve to one allocation are caught here, by serial, and
// share one slot only for a BitBlt whose two entries also give the same GPU address (BD-306).
static int WddmGdiBind(BC250_WDDM* Wddm, const BC250_WDDM_OBJECT* Context,
    const DXGK_ALLOCATIONLIST* List, UINT ListSize, BC250_GDI_OP* Op,
    BC250_GDI_SURFACE* Surfaces, ULONGLONG* Vas, UINT* Count)
{
    UINT* fields[BC250_GDI_BIND_SLOTS];
    UINT originals[BC250_GDI_BIND_SLOTS] = {0};
    ULONGLONG serials[BC250_GDI_BIND_SLOTS] = {0};
    UINT used = 0, i, j;

    *Count = 0;
    // TmpSurfAllocationIndex is deliberately absent: NoTempSurfaceForClearTypeBlend is set, so that
    // slot is never read and a nonsense value in it must change nothing.
    fields[0] = &Op->DstAllocationIndex;
    fields[1] = Bc250GdiOpHasSource(Op->OpCode) ? &Op->SrcAllocationIndex : NULL;
    fields[2] = Op->OpCode == BC250_GDIOP_CLEARTYPEBLEND ? &Op->AlphaSurfAllocationIndex : NULL;
    fields[3] = (Op->OpCode == BC250_GDIOP_CLEARTYPEBLEND && Op->Gamma != BC250_GDI_INVALID_GAMMA) ?
        &Op->GammaSurfAllocationIndex : NULL;
    for (i = 0; i < BC250_GDI_BIND_SLOTS; i++)
    {
        UINT original, slot;
        if (fields[i] == NULL) continue;
        original = *fields[i];
        slot = used;
        for (j = 0; j < used; j++)
            if (originals[j] == original) { slot = j; break; }
        if (slot == used)
        {
            if (!WddmGdiSurfaceAt(Wddm, Context, List, ListSize, original, &Surfaces[used],
                                  &Vas[used], &serials[used]))
                return 0;
            // BD-306: a BitBlt source that is another list entry of its destination's allocation
            // (same backing serial, same GPU address) shares the destination's slot. gdi_render.c
            // then sees one surface and orders the copy; every other repeat is refused below.
            if (i == 1 && Op->OpCode == BC250_GDIOP_BITBLT && used == 1 &&
                serials[0] == serials[1] && Vas[0] == Vas[1])
            {
                *fields[i] = 0;
                continue;
            }
            originals[used] = original;
            used++;
        }
        *fields[i] = slot;
    }
    for (i = 0; i < used; i++)
        for (j = i + 1; j < used; j++)
            if (serials[i] == serials[j]) return 0;
    *Count = used;
    return 1;
}

// The DMA buffer this command is built into must be neither a source nor a destination of its own
// copies, the rule the Present producer states the same way.
static int WddmGdiDisjoint(ULONGLONG Ib, UINT IbBytes, ULONGLONG Va, ULONGLONG Bytes)
{
    return Ib <= Va ? Va - Ib >= IbBytes : Ib - Va >= Bytes;
}

// The sub-rectangles the whole command buffer holds, which is what gdi_batch.c budgets the call
// with. Only a command the translation will draw adds its count, which is what keeps this number
// inside the input's own bound: an admitted command of L bytes carries at most
// (L - 8) / sizeof(RECT) sub-rectangles, because the array is inside the command. The count
// saturates rather than wraps, and a saturated count refuses the call.
static unsigned int WddmGdiSubRectCount(const UCHAR* Buffer, UINT Bytes, UINT* Commands)
{
    ULONGLONG total = 0;
    UINT offset, index, next, subCount, why;
    const RECT* subRects;
    BC250_GDI_OP op;

    for (offset = 0, index = 0; offset + (UINT)FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command) <= Bytes;
         index++)
    {
        int kind = Bc250GdiWalkCommand(Buffer, Bytes, offset, &op, &subRects, &subCount, &next, &why);

        if (kind == BC250_GDI_CMD_STOP) break;
        offset = next;
        if (kind != BC250_GDI_CMD_DRAW) continue;
        total += subCount;
        if (total > 0xFFFFFFFFull) { total = 0xFFFFFFFFull; break; }
    }
    if (Commands != NULL) *Commands = index;
    return (unsigned int)total;
}

// The one exit of a call that was admitted and drew nothing. Review r4 asked for exactly this: the
// capacity of a call can run out for several reasons, and a reader of the counters must not have to
// know which of them reaches which counter. So every drop of a whole call lands here, whatever
// stopped it: BatchRefused counts the calls, OmittedSubRects the sub-rectangles lost with them, and
// ScopeRefused the drops of a command buffer inside the input scope the design read. The caller
// counts which of the drops it was. Nonzero ScopeRefused is a correctness result and not an
// observation about the operating system's capacity.
static void WddmGdiDropCall(_Inout_ BC250_WDDM* Wddm, LONG64 Call, _In_z_ const char* Why,
                            UINT Bytes, unsigned int Planned, unsigned int Needed,
                            unsigned int Capacity, unsigned int Ahead)
{
    InterlockedIncrement64(&Wddm->GdiRenderBatchRefused);
    InterlockedAdd64(&Wddm->GdiRenderOmittedSubRects, (LONG64)Planned);
    GuardLog("wddm: RenderGdi%lld dropped %s: subrects%u needs%u of%u ahead%u len%u", Call, Why,
             Planned, Needed, Capacity, Ahead, Bytes);
    if (Bytes <= BC250_GDI_PRODUCER_BYTES)
    {
        InterlockedIncrement64(&Wddm->GdiRenderScopeRefused);
        GuardLog("wddm: RenderGdi%lld DROPPED INSIDE SCOPE %s: len%u subrects%u", Call, Why, Bytes,
                 Planned);
    }
}

// The claim of a call that wrote nothing, given back under the same lock that took it. Every exit
// after a successful claim passes through here, so a dropped call never leaves its buffer reserved
// against the calls that follow it (review r5, section 2).
static void WddmGdiGiveBackClaim(_Inout_ BC250_WDDM_OBJECT* Context,
                                 _In_ const BC250_GDI_DMA_CLAIM* Claim)
{
    KIRQL irql;

    KeAcquireSpinLock(&Context->GdiDmaLock, &irql);
    Bc250GdiDmaAbort(&Context->GdiDma, Claim);
    KeReleaseSpinLock(&Context->GdiDmaLock, irql);
}


static DXGKDDI_RENDERGDI Bc250WddmRenderGdi;
static NTSTATUS Bc250WddmRenderGdi(_In_ const HANDLE hContext, _Inout_ DXGKARG_RENDERGDI* pRenderGdi)
{
    BC250_WDDM_OBJECT* context = WddmObject(hContext, BC250_WDDM_MAGIC_CONTEXT);
    BC250_WDDM* wddm = context != NULL ? (BC250_WDDM*)context->Device->Wddm : NULL;
    const UCHAR* buffer;
    unsigned int* out;
    BC250_GDI_BATCH batch;
    UINT bytes, offset, index, listSize;
    unsigned int capacity, used, planned, needed, visited = 0;
    BC250_GDI_DMA_CLAIM claim;
    ULONGLONG ib;
    LONG64 call;
    int overflow = 0, place;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    const BOOLEAN engineOnly = GuardLabGdiEngineOnly();
    LONG64 skipped = 0;
    ULONGLONG diagHash = 0;
#endif

    // Nothing here may fail the call (the return table above), so an argument that would make the
    // translation unsafe ends it with an empty DMA buffer instead: dxgkrnl then submits no work of
    // ours and the operations are dropped. GdiRenderRefusedCall is this exit alone, and it stays
    // outside the drop path below on purpose: that path counts the sub-rectangles a call held, and
    // a call whose command buffer or DMA buffer fails these tests cannot be walked to find out what
    // it held. The counter is the account of those, and the lab plan reads it as lost drawing too.
    // This block tests nothing about how much room the call has: a window too small for any work of
    // ours is a capacity refusal, it leaves the command buffer perfectly walkable, and review r5
    // found it here. It is below, with the other capacity exits, and it goes through the drop path
    // with its input counted (GdiRenderDmaSmall).
    if (context == NULL || pRenderGdi == NULL) return STATUS_SUCCESS;
    if (wddm == NULL || !wddm->GdiHwAccel) return STATUS_SUCCESS;
    call = InterlockedIncrement64(&wddm->GdiRenderCalls);
    buffer = (const UCHAR*)pRenderGdi->pCommand;
    bytes = pRenderGdi->CommandLength;
    out = (unsigned int*)pRenderGdi->pDmaBuffer;
    ib = pRenderGdi->DmaBufferGpuVirtualAddress;
    listSize = pRenderGdi->AllocationListSize;
    capacity = pRenderGdi->DmaSize / 4u;
    // "Access to the kernel buffers does not require protection from try/except code" (the
    // DxgkDdiRenderKm Remarks), so the command buffer is read directly - but every offset into it is
    // checked against CommandLength below, because a malformed buffer would otherwise be read past
    // its end.
    if (!context->GdiContext || context->NodeOrdinal != BC250_WDDM_NODE_3D ||
        KeGetCurrentIrql() != PASSIVE_LEVEL ||
        buffer == NULL || bytes < (UINT)FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command) || (bytes & 3u) ||
        ((ULONG_PTR)buffer & 3u) || out == NULL || ((ULONG_PTR)out & 3u) || ib == 0 || (ib & 31u) ||
        pRenderGdi->DmaSize < 4u ||
        pRenderGdi->pAllocationList == NULL || listSize == 0)
    {
        InterlockedIncrement64(&wddm->GdiRenderRefusedCall);
        return STATUS_SUCCESS;
    }

    // What this call brought, counted before anything about its capacity is decided: review r4
    // found the length and the sub-rectangle account below a capacity exit, so a dropped call could
    // leave no trace of its input at all. Nothing between here and the end of the function returns
    // without the drop of a whole call being counted.
    if ((LONG64)bytes > wddm->GdiRenderPeakCommandLength)
        wddm->GdiRenderPeakCommandLength = (LONG64)bytes;
    // Longer than the command buffer of the ordinary producer, which is the input scope the design
    // read. Counted, because it is a producer the design did not read.
    if (bytes > BC250_GDI_PRODUCER_BYTES) InterlockedIncrement64(&wddm->GdiRenderAboveProducer);
    planned = WddmGdiSubRectCount(buffer, bytes, NULL);
    if (planned > (unsigned int)wddm->GdiRenderPeakSubRects) wddm->GdiRenderPeakSubRects = planned;
    // What this call's own command buffer could have asked for at worst. It is a measurement and a
    // signal, not a decision: Begin's exact check below is what protects the buffer, and it accepts
    // a call whose actual sub-rectangles still fit a smaller capacity.
    needed = Bc250GdiCallDwords(bytes);

    // The first capacity exit, and the only one that needs no placement: a window that cannot hold
    // the smallest batch this driver writes. A short output window leaves the command buffer
    // perfectly walkable, so this is a refusal of space and not a malformed input, and it is
    // counted with the other drops and with the input it lost.
    if (capacity < BC250_GFX_ACQUIRE_DWORDS + BC250_GDI_MIN_DWORDS)
    {
        InterlockedIncrement64(&wddm->GdiRenderDmaSmall);
        WddmGdiDropCall(wddm, call, "dma-small", bytes, planned, needed, capacity, 0u);
        return STATUS_SUCCESS;
    }

    // Rule 3 of gdi_batch.h. The whole DMA buffer is submitted as one indirect buffer, whose length
    // field is what any translation may fill, and dxgkrnl may put several calls in one buffer
    // before it submits it: so this call may use only the part of that length the buffer has left.
    // Which part that is comes from the extent of the buffer this window lies in, the address and
    // the size the DDI gives for it, and never from the distance between two addresses. The claim
    // reserves that buffer until this call publishes what it wrote or gives the claim back.
    {
        KIRQL irql;

        KeAcquireSpinLock(&context->GdiDmaLock, &irql);
        place = Bc250GdiDmaClaim(&context->GdiDma, ib, pRenderGdi->DmaSize, PAGE_SIZE, &claim);
        KeReleaseSpinLock(&context->GdiDmaLock, irql);
    }
    if (place == BC250_GDI_DMA_APPEND) InterlockedIncrement64(&wddm->GdiRenderDmaAppend);
    if (place == BC250_GDI_DMA_UNKNOWN || place == BC250_GDI_DMA_FULL)
    {
        // Either this window is a position no buffer of this context explains, which includes a
        // buffer another call of ours is translating into right now, or every slot is taken. In
        // both cases the dwords ahead of this call are not established, so no capacity may be
        // computed for it and it draws nothing.
        if (place == BC250_GDI_DMA_FULL) InterlockedIncrement64(&wddm->GdiRenderDmaFull);
        else InterlockedIncrement64(&wddm->GdiRenderDmaUnknown);
        WddmGdiDropCall(wddm, call, place == BC250_GDI_DMA_FULL ? "dma-full" : "dma-unknown", bytes,
                        planned, needed, capacity, 0u);
        return STATUS_SUCCESS;
    }
    // "The DMA buffer can grow and shrink after the context is created; however, the DMA buffer can
    // never shrink smaller than the starting size that DmaBufferSize specifies" (DXGK_CONTEXTINFO).
    // A call at the start of a buffer therefore reports at least the size this context asked for,
    // and this counter is the check of that sentence, not the handling of an allocation failure. A
    // call that continues inside a buffer reports the window it has left, which is smaller by
    // design, so it is never counted here.
    if (context->GdiDmaBytes != 0 && claim.Ahead == 0 &&
        (ULONGLONG)pRenderGdi->DmaSize < (ULONGLONG)context->GdiDmaBytes)
        InterlockedIncrement64(&wddm->GdiRenderDmaShort);
    // The room the claim answers with is the room that buffer has left behind this window, so a
    // call that continues inside a buffer can never be given the whole buffer's length by a DmaSize
    // that names the buffer rather than the window.
    capacity = Bc250GdiCallCapacity(capacity < claim.Room ? capacity : claim.Room, claim.Ahead);
    if (capacity < BC250_GFX_ACQUIRE_DWORDS + BC250_GDI_MIN_DWORDS)
    {
        // The indirect buffer the submitter will encode has no room left for work of ours, because
        // earlier calls into the same buffer have filled it. The call draws nothing, which is the
        // same drop as every other one and is counted with them.
        InterlockedIncrement64(&wddm->GdiRenderIbFull);
        WddmGdiGiveBackClaim(context, &claim);
        WddmGdiDropCall(wddm, call, "ib-full", bytes, planned, needed, capacity, claim.Ahead);
        return STATUS_SUCCESS;
    }
    if (needed == 0u || needed > capacity)
    {
        InterlockedIncrement64(&wddm->GdiRenderCapacityShort);
        if ((LONG)bytes > wddm->GdiCmdBytesWanted)
            InterlockedExchange(&wddm->GdiCmdBytesWanted, (LONG)bytes);
        GuardLog("wddm: RenderGdi%lld len%u over capacity: needs%u of%u ahead%u", call, bytes,
                 needed, capacity, claim.Ahead);
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    WddmGdiDiagCall(call, ib, out, pRenderGdi->DmaSize, place, &claim, capacity, bytes, planned, listSize);
#endif
    // The capacity of the whole call, settled before the first packet. The guaranteed contract gives
    // one DMA buffer for one command buffer and no second pass, and RenderGdi has no status for a
    // short buffer, so a call whose sub-rectangles cannot all be guaranteed is translated to an
    // empty DMA buffer: it draws nothing, rather than drawing a prefix and dropping the rest from a
    // call that reported success. gdi_batch.h carries the rule and the proof.
    if (!Bc250GdiBatchBegin(&batch, out, capacity, ib, planned))
    {
        // The defined drop of a whole call. It is unreachable while the command buffer stays inside
        // the bound this context was created with and the buffer is its own, which is the point of
        // sizing the DMA buffer from that bound; it is reachable above the bound, because no
        // producer is obliged to stay there and the DDI has no status to ask for more space, and
        // inside the bound when an earlier call has taken part of the same buffer. A call that
        // cannot be translated whole draws nothing: a prefix of it would leave a half-drawn screen,
        // and any status but success bugchecks Windows. What is lost is counted, not guessed at.
        WddmGdiGiveBackClaim(context, &claim);
        WddmGdiDropCall(wddm, call, "batch", bytes, planned, Bc250GdiBatchDwords(planned), capacity,
                        claim.Ahead);
        return STATUS_SUCCESS;
    }

    for (offset = 0, index = 0; offset + (UINT)FIELD_OFFSET(DXGK_RENDERKM_COMMAND, Command) <= bytes; index++)
    {
        BC250_GDI_SURFACE surfaces[BC250_GDI_BIND_SLOTS];
        ULONGLONG vas[BC250_GDI_BIND_SLOTS];
        BC250_GDI_OP op;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        BC250_GDI_OP raw;
#endif
        const RECT* subRects;
        UINT subCount, next, slots, sub, why, start = offset;
        unsigned int pattern = 0;
        int disjoint = 1, ordered;
        const unsigned short* order = 0;
        void* orderBlock = 0;
        // BD-306: the work space of a command of up to WDDM_GDI_ORDER_STACK sub-rectangles, about
        // the stack the 32-item version used (616 bytes against 544); a larger one takes one pool
        // block for the call.
        BC250_GDI_RECT orderRects[WDDM_GDI_ORDER_STACK];
        unsigned short orderStack[WDDM_GDI_ORDER_STACK];
        unsigned long long orderWork[BC250_GDI_ORDER_BYTES(WDDM_GDI_ORDER_STACK) / 8u];
        // The structure of this command, read exactly as the counting walk above read it.
        int kind = Bc250GdiWalkCommand(buffer, bytes, start, &op, &subRects, &subCount, &next, &why);

        if (kind == BC250_GDI_CMD_STOP)
        {
            // An opcode outside the table has no size this driver can trust, and neither has a
            // command whose size the buffer does not hold, so the rest of the buffer is not walked.
            if (why == BC250_GDI_WHY_OPCODE)
                InterlockedIncrement64(&wddm->GdiRenderRefused[Bc250GdiBadOpCode]);
            else
                InterlockedIncrement64(&wddm->GdiRenderMalformed);
            break;
        }
        offset = next;
        InterlockedIncrement64(&wddm->GdiRenderCommands);
        if (kind == BC250_GDI_CMD_SKIP)
        {
            // An escape is not ours to run. A command with no sub-rectangle paints nothing, because
            // every page says the sub-rectangles are what is painted, bounded by DstRect. An array
            // that is not inside its own command is the one input here that cannot be bounds-checked
            // any other way, and `CommandSize` is what says it must be inside.
            if (why == BC250_GDI_WHY_ESCAPE) InterlockedIncrement64(&wddm->GdiRenderRefused[Bc250GdiSkip]);
            else if (why == BC250_GDI_WHY_EMPTY) InterlockedIncrement64(&wddm->GdiRenderEmpty);
            else InterlockedIncrement64(&wddm->GdiRenderOutside);
            continue;
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        raw = op;
#endif
        if (!WddmGdiBind(wddm, context, pRenderGdi->pAllocationList, listSize, &op,
                         surfaces, vas, &slots))
        {
            InterlockedIncrement64(&wddm->GdiRenderRefused[Bc250GdiBadIndex]);
            continue;
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        WddmGdiDiagCommand(call, index, &raw, &op, pRenderGdi->pAllocationList, listSize, surfaces, vas, slots,
                           subRects, subCount);
#endif
        for (sub = 0; sub < slots; sub++)
            if (!WddmGdiDisjoint(ib, pRenderGdi->DmaSize, vas[sub], surfaces[sub].Bytes)) disjoint = 0;
        if (!disjoint)
        {
            InterlockedIncrement64(&wddm->GdiRenderRefused[Bc250GdiBadSurface]);
            continue;
        }
        if (op.OpCode == BC250_GDIOP_COLORFILL)
        {
            // Color is in the destination surface's own format (DXGK_GDIARG_COLORFILL in the WDK's
            // d3dkmddi.h), so the fill pattern is the dword itself and nothing is converted here.
            // The DDI reference page documents the field in A8R8G8B8 instead; the header wins, and a
            // red-first destination - the one case where the two readings differ - is counted so the
            // lab can say whether it ever happens.
            pattern = op.Color;
            if (surfaces[op.DstAllocationIndex].RedFirst)
                InterlockedIncrement64(&wddm->GdiRenderColorFillRedFirst);
        }
        // BD-306: a BitBlt inside one allocation with more than one sub-rectangle. One item can
        // write pixels that a later item still has to read, so the items are visited in the order
        // Bc250GdiSameSurfaceOrder gives, for any count. CDD's own order is normally that order
        // already (SameReordered then stays 0). A command it cannot order (a cycle, or no memory
        // for the work space) is drawn in the given order and counted, because DxgkDdiRenderGdi
        // has no status to refuse it with. The DDI page gives no IRQL, so the block is nonpaged
        // and is not asked for above DISPATCH_LEVEL.
        ordered = 0;
        if (op.OpCode == BC250_GDIOP_BITBLT && op.SrcAllocationIndex == op.DstAllocationIndex &&
            subCount > 1u)
        {
            int orderResult = 0;
            BC250_GDI_RECT* rects = 0;
            unsigned short* orderOut = 0;
            void* work = 0;
            unsigned int workBytes = 0u;
            if (subCount <= WDDM_GDI_ORDER_STACK)
            {
                rects = orderRects;
                orderOut = orderStack;
                work = orderWork;
                workBytes = (unsigned int)sizeof(orderWork);
            }
            else if (subCount <= BC250_GDI_ORDER_LIMIT && KeGetCurrentIrql() <= DISPATCH_LEVEL)
            {
                // Rectangles, then the order padded to 8 bytes, then the work space. subCount is
                // at most BC250_GDI_ORDER_LIMIT, so the size is below 3 MB and cannot overflow.
                SIZE_T orderBytes = ((SIZE_T)subCount * sizeof(unsigned short) + 7u) & ~(SIZE_T)7u;
                workBytes = BC250_GDI_ORDER_BYTES(subCount);
                orderBlock = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                             (SIZE_T)subCount * sizeof(BC250_GDI_RECT) + orderBytes + workBytes,
                                             BC250_WDDM_TAG);
                if (orderBlock)
                {
                    rects = (BC250_GDI_RECT*)orderBlock;
                    orderOut = (unsigned short*)(rects + subCount);
                    work = (unsigned char*)orderOut + orderBytes;
                }
            }
            if (rects)
            {
                for (sub = 0; sub < subCount; sub++) Bc250GdiWalkRect(&subRects[sub], &rects[sub]);
                orderResult = Bc250GdiSameSurfaceOrder(&op, rects, subCount, orderOut, work, workBytes);
                order = orderOut;
            }
            if (orderResult == 2)
            {
                ordered = 1;
                InterlockedIncrement64(&wddm->GdiRenderSameReordered);
            }
            else if (orderResult == 0)
            {
                InterlockedIncrement64(&wddm->GdiRenderSameUnordered);
            }
        }
        for (sub = 0; sub < subCount; sub++)
        {
            BC250_GDI_ITEM item;
            BC250_GDI_RECT rect;
            int result, status;

            visited++;
            Bc250GdiWalkRect(&subRects[ordered ? order[sub] : sub], &rect);
            status = Bc250GdiPlanItem(&op, surfaces, slots, &rect, &item);
            if (status != Bc250GdiOk)
            {
                if ((UINT)status < (UINT)Bc250GdiRefusals)
                    InterlockedIncrement64(&wddm->GdiRenderRefused[status]);
                continue;
            }
            if (item.DstWidth == 0 || item.DstHeight == 0) continue;
            // BD-306: a same-surface copy onto itself (SRCCOPY, SRCAND or SRCPAINT with source and
            // destination at one place) changes no pixel, so nothing is emitted for it.
            if (item.Work == (unsigned int)Bc250GdiWorkSkip)
            {
                InterlockedIncrement64(&wddm->GdiRenderSameSkip);
                continue;
            }
            if (item.Ordered)
                InterlockedIncrement64(&wddm->GdiRenderSameOrdered);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
            // LabGdiHwAccel 2: the engine path only. A kernel item draws nothing and is counted.
            if (engineOnly && item.Work == (unsigned int)Bc250GdiWorkKernel)
            {
                skipped++;
                InterlockedIncrement64(&wddm->LabGdiKernelSkips);
                continue;
            }
#endif
            if (item.Work == (unsigned int)Bc250GdiWorkKernel)
                InterlockedIncrement64(&wddm->GdiRenderKernels[item.Kernel <
                    (unsigned int)Bc250GdiKernels ? item.Kernel : 0u]);
            // The batch owns the cache operation, the code block, the choice between the per-row
            // engine path and a dispatch, and the capacity of both. Remaining is how many
            // sub-rectangles may still be offered, this one included, which is what keeps a tall
            // rectangle from spending the dwords the ones behind it are owed.
            result = Bc250GdiBatchItem(&batch, &op, surfaces, vas, slots, &item, pattern,
                                       planned > visited ? planned - visited + 1u : 1u);
            if (result == BC250_GDI_BATCH_REFUSED)
            {
                // An admitted item the emitters could not describe: a slot that resolved to no
                // address, or a geometry the row emitter calls invalid. Counted and drawn by
                // nothing, which is what the admission should have decided earlier.
                InterlockedIncrement64(&wddm->GdiRenderItemRefused);
                InterlockedIncrement64(&wddm->GdiRenderRefused[Bc250GdiBadSurface]);
                continue;
            }
            if (result == BC250_GDI_BATCH_NO_SPACE)
            {
                // Unreachable after Bc250GdiBatchBegin said yes (the proof is in gdi_batch.c). It is
                // still handled, because a command stream that stops is better than one that runs
                // past the end of its buffer, and this counter is how the lab would tell us.
                overflow = 1;
                break;
            }
            InterlockedIncrement64(&wddm->GdiRenderItems);
        }
        if (orderBlock) ExFreePoolWithTag(orderBlock, BC250_WDDM_TAG);
        if (overflow) break;
    }
    used = Bc250GdiBatchEnd(&batch);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    diagHash = used != 0 ? WddmGdiDiagHash(out, used) : 0;
    // LabGdiHwAccel 2: a copy or fill whose rows did not fit took the dispatch, so the whole call is dropped.
    if (engineOnly && batch.Dispatches != 0 && !overflow)
    {
        InterlockedIncrement64(&wddm->LabGdiDispatchDrops);
        WddmGdiDropCall(wddm, call, "lab-engine-only", bytes, planned, used, capacity, claim.Ahead);
        used = 0;
    }
#endif
    // What the batch generated, which is not yet what left: the two checks below can still drop all
    // of it, and GdiRenderDwordsCommitted is the account of what was handed to the submitter.
    InterlockedAdd64(&wddm->GdiRenderDwords, (LONG64)batch.Dwords);
    InterlockedAdd64(&wddm->GdiRenderFallback, (LONG64)batch.Fallbacks);
    if ((LONG64)used > wddm->GdiRenderPeakDwords) wddm->GdiRenderPeakDwords = (LONG64)used;
    // An item that found no space after Begin said yes is unreachable (the induction in
    // gdi_batch.c), and the stream it leaves is a prefix of the call. A prefix is what this design
    // never submits, so the whole call is dropped and counted like every other drop.
    if (overflow)
    {
        InterlockedIncrement64(&wddm->GdiRenderOverflow);
        WddmGdiDropCall(wddm, call, "no-space", bytes, planned, used, capacity, claim.Ahead);
        used = 0;
    }
    // The end of rule 3, as a check and not as an assumption: the capacity above is the encodable
    // length less what the buffer already holds, so this cannot happen. If it ever does, the stream
    // stays where it is and pDmaBuffer does not move, so the submission carries what was already
    // there and nothing of ours: the alternative is a submission the ring emitter must refuse
    // whole, which would leave nonempty work outstanding for recovery. The dwords above were
    // generated and are not submitted, so this drop is counted with the others.
    if (used != 0 && (ULONGLONG)used + (ULONGLONG)claim.Ahead > BC250_GDI_IB_DWORDS_MAX)
    {
        InterlockedIncrement64(&wddm->GdiRenderIbOverflow);
        GuardLog("wddm: RenderGdi%lld IB OVERFLOW: dwords%u ahead%u of%u", call, used, claim.Ahead,
                 BC250_GDI_IB_DWORDS_MAX);
        WddmGdiDropCall(wddm, call, "ib-over", bytes, planned, used, capacity, claim.Ahead);
        used = 0;
    }

    if (used != 0)
    {
        KIRQL irql;
        int kept;

        // This buffer now holds these dwords of ours, which is what the next call into it has to
        // subtract. Published against the generation of this call's own claim and before pDmaBuffer
        // moves, so no state can say less than the buffer holds and no record of another buffer can
        // take these dwords.
        KeAcquireSpinLock(&context->GdiDmaLock, &irql);
        kept = Bc250GdiDmaPublish(&context->GdiDma, &claim, used);
        KeReleaseSpinLock(&context->GdiDmaLock, irql);
        if (!kept)
        {
            // Unreachable: this claim holds the slot and nothing else may publish into it. If it
            // ever happens, the record of that buffer is not the length the buffer would hold, so
            // the dwords are abandoned where they are: the pointer does not move, the submission
            // carries what was already there and nothing of ours, and the whole call is dropped and
            // counted like every other drop (review r5, section 2).
            InterlockedIncrement64(&wddm->GdiRenderDmaLost);
            GuardLog("wddm: RenderGdi%lld dma publish refused: ahead%u dwords%u room%u", call,
                     claim.Ahead, used, claim.Room);
            WddmGdiDropCall(wddm, call, "dma-lost", bytes, planned, used, capacity, claim.Ahead);
            used = 0;
        }
        else
        {
            InterlockedAdd64(&wddm->GdiRenderDwordsCommitted, (LONG64)used);
            KeMemoryBarrier();
            pRenderGdi->pDmaBuffer = (UCHAR*)pRenderGdi->pDmaBuffer + (SIZE_T)used * 4u;
        }
    }
    // A call that wrote nothing gives its claim back, so the buffer it was offered is free for the
    // calls behind it instead of holding a slot that no submission would ever release.
    if (used == 0) WddmGdiGiveBackClaim(context, &claim);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    WddmGdiDiagEnd(wddm, call, &batch, batch.Used, diagHash, used, skipped);
#endif
    if (call <= BC250_WDDM_LOG_CALLS || overflow)
        GuardLog("wddm: RenderGdi%lld ctx%p commands%u bytes%u dwords%u rects%u fall%u over%u",
                 call, (void*)context, index, bytes, used, planned, batch.Fallbacks,
                 (UINT)overflow);
    return STATUS_SUCCESS;
}

// DxgkDdiRenderKm is in the table because SupportKernelModeCommandBuffer requires it: d3dkmddi.h
// describes that bit as "Driver supports RenderKm DDI", and an adapter that set the bit with a NULL
// DxgkDdiRenderKm did not start on the lab (CM_PROB_FAILED_POST_START 4 ms after the DRIVERCAPS
// reply, before any segment query, 2026-10-25). It is not the translator. The GDI commands of a
// context with virtual addressing go to DxgkDdiRenderGdi (DXGKDDI_RENDERGDI), and every context of
// this adapter has virtual addressing, so no call is expected here. DXGKARG_RENDER is the
// physical-addressing form, with a patch-location list and a physical DMA address, and this adapter
// has no DxgkDdiPatch, so a call cannot be translated. It is counted, logged and dropped:
// pDmaBuffer and pPatchLocationListOut come back unchanged, which describes an empty DMA buffer,
// and STATUS_SUCCESS is the row "The entire command buffer was translated". That is the same
// answer RenderGdi gives a call it refuses, and the stop line reports the count as lost drawing.
static DXGKDDI_RENDERKM Bc250WddmRenderKm;
static NTSTATUS Bc250WddmRenderKm(_In_ const HANDLE hContext, _Inout_ DXGKARG_RENDER* pRenderKm)
{
    BC250_WDDM_OBJECT* context = WddmObject(hContext, BC250_WDDM_MAGIC_CONTEXT);
    BC250_WDDM* wddm = context != NULL ? (BC250_WDDM*)context->Device->Wddm : NULL;
    LONG64 call;

    if (wddm == NULL) return STATUS_SUCCESS;
    call = InterlockedIncrement64(&wddm->GdiRenderKmCalls);
    if (call <= BC250_WDDM_LOG_CALLS)
        GuardLog("wddm: RenderKm%lld ctx%p bytes%u dropped, not a virtual-addressing GDI call",
                 call, (void*)context, pRenderKm != NULL ? pRenderKm->CommandLength : 0u);
    return STATUS_SUCCESS;
}

static DXGKDDI_PRESENT Bc250WddmPresent;
static NTSTATUS Bc250WddmPresent(_In_ const HANDLE hContext, _Inout_ DXGKARG_PRESENT* pPresent)
{
    BC250_WDDM_OBJECT* context = WddmObject(hContext, BC250_WDDM_MAGIC_CONTEXT);

    // A recycled OS private buffer may still contain a previous BGP1. Clear at
    // producer entry, including early-return/non-Blt paths. Do not clear during
    // submission: a legal scheduler resubmission must retain the same record.
    Bc250GfxPresentInvalidate(pPresent->pDmaBufferPrivateData,pPresent->DmaBufferPrivateDataSize);
    // BD-403: hContext NULL is the contextless present of SupportContextlessPresent (WddmDriverCaps). Only NULL is:
    // a handle that is not one of our contexts keeps the path below, where every producer tests the context.
    if (hContext == NULL) {
        const enum bc250_present_route route = Bc250PresentRoute(FALSE,
            pPresent->Flags.Blt || pPresent->Flags.ColorFill, pPresent->pDmaBuffer != NULL);
        const LONG call = InterlockedIncrement(&g_ContextlessPresents[0]);
        if (pPresent->Flags.RedirectedFlip) InterlockedIncrement(&g_ContextlessPresents[1]);
        if (route == BC250_PRESENT_CONTEXTLESS_REFUSED) InterlockedIncrement(&g_ContextlessPresents[2]);
        if (Bc250LogFirst(call, BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: Present%ld without context: flags 0x%08X, %u sources, %u DMA bytes, %s", call,
                     pPresent->Flags.Value, pPresent->NumSrcAllocations, pPresent->DmaSize,
                     route == BC250_PRESENT_CONTEXTLESS_REFUSED ? "refused" : "nothing to build");
        return route == BC250_PRESENT_CONTEXTLESS_REFUSED ? STATUS_ILLEGAL_INSTRUCTION : STATUS_SUCCESS;
    }
    if (context) WddmObservePresent(context,pPresent);
    if (context) WddmInteropUse(context,pPresent);
    // M15.14 increment 2: DXGK_PRESENTFLAGS.RedirectedFlip is the OS saying this present belongs to a
    // chain it is flipping through the compositor rather than composing. It is the one witness here that
    // the flip model is in use at all, counted and never obeyed, and read as a bitfield so no transcribed
    // mask can be wrong about it.
    if (context != NULL && pPresent->Flags.RedirectedFlip)
        InterlockedIncrement(&((BC250_WDDM*)context->Device->Wddm)->RedirectedPresents);

    // A flip is handled by SetVidPnSourceAddress. A gated Blt constructs one
    // software packet below; its pixels are copied only at SubmitCommandVirtual.
    // Colour fill remains unimplemented in this diagnostic path.
    if (context != NULL && WddmFirstCalls((BC250_WDDM*)context->Device->Wddm, WddmDdiPresent))
        GuardLog("wddm: Present flags 0x%08X source %u dest %u, %u sub-rectangles, %u DMA bytes free",
                 pPresent->Flags.Value, pPresent->NumSrcAllocations, pPresent->NumDstAllocations,
                 pPresent->SubRectCnt, pPresent->DmaSize);
    // 0.7.14, still inert: what the allocation list of a Present holds. The header puts pAllocationList
    // (DXGK_ALLOCATIONLIST, 24 bytes an entry) and pAllocationInfo (DXGK_PRESENTALLOCATIONINFO, 32 bytes) in one
    // union and does not say which arm a GpuMmu driver is given, so the first three qwords of each of the first two
    // entries are logged raw - inside the array under either reading - and the arm is decided from the log.
    // 0.7.15: E20 run 001 showed NumSrcAllocations = NumDstAllocations = 0 even with a list of 256, and 0.7.14 had
    // tied its dump to those counters, so it said nothing. The classic contract puts the source and the destination
    // at fixed indices (DXGK_PRESENT_SOURCE_INDEX 1, DXGK_PRESENT_DESTINATION_INDEX 2) of pAllocationList, 24 bytes
    // an entry. The pointer is logged whatever it is; entries 1 and 2 are read only if this context was given a list
    // that long AND the 72 bytes lie in the pointer's own page - a read that cannot fault whatever is behind it.
    if (context != NULL && Bc250LogFirst(((BC250_WDDM*)context->Device->Wddm)->Calls[WddmDdiPresent], BC250_WDDM_LOG_CALLS))
    {
        const ULONGLONG* raw = (const ULONGLONG*)pPresent->pAllocationList;
        C_ASSERT(sizeof(DXGK_ALLOCATIONLIST) == 3 * sizeof(ULONGLONG));    // raw[3..5] is entry 1, raw[6..8] entry 2

        GuardLog("wddm: Present list %p (context list %u), private %p/%u, driver data %u", (void*)raw, context->AllocationListSize,
                 pPresent->pDmaBufferPrivateData, pPresent->DmaBufferPrivateDataSize, pPresent->PrivateDriverDataSize);
        if (raw != NULL && context->AllocationListSize > DXGK_PRESENT_MAX_INDEX &&
            ((ULONG_PTR)raw & (PAGE_SIZE - 1)) <= PAGE_SIZE - BC250_WDDM_PRESENT_LIST_QWORDS * sizeof(ULONGLONG))
        {
            // Review 15: the pointer is dxgkrnl's word and nothing here proves it. A kernel address that is not mapped
            // bugchecks whatever surrounds it; this catches the other case, a user-mode one, as vidmm.c does.
            __try
            {
                GuardLog("wddm: Present list q0-3  %016llX %016llX %016llX %016llX", raw[0], raw[1], raw[2], raw[3]);
                GuardLog("wddm: Present list q4-7  %016llX %016llX %016llX %016llX", raw[4], raw[5], raw[6], raw[7]);
                GuardLog("wddm: Present list q8-11 %016llX %016llX %016llX %016llX", raw[8], raw[9], raw[10], raw[11]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                GuardLog("wddm: Present list %p could not be read (0x%08X)", (void*)raw, (ULONG)GetExceptionCode());
            }
        }
        GuardLog("wddm: Present dst (%d,%d)-(%d,%d) src (%d,%d)-(%d,%d) va 0x%llX", pPresent->DstRect.left, pPresent->DstRect.top,
                 pPresent->DstRect.right, pPresent->DstRect.bottom, pPresent->SrcRect.left, pPresent->SrcRect.top,
                 pPresent->SrcRect.right, pPresent->SrcRect.bottom, (ULONGLONG)pPresent->DmaBufferGpuVirtualAddress);
    }
    {
        const NTSTATUS flip = WddmPresentDmaFlip(context ? (BC250_WDDM*)context->Device->Wddm : NULL, pPresent);
        if (!NT_SUCCESS(flip)) return flip;
    }
    // BD-247: Rotate asks for a copy that turns the source onto the rotated primary (d3dkmddi.md, DxgkDdiPresent).
    // Both producers below copy whole rows, the GPU one with CP DMA spans and the diagnostic one on the CPU, so
    // neither can turn a rectangle. Before BD-247 such a call was refused by the GPU producer's flags check or,
    // with both producers off, dropped with STATUS_SUCCESS. It is now refused in every case and counted. The
    // compositor draws a rotated desktop itself (display_rotation.h), so this asks for the rare blt to the primary
    // without composition; a rotating compute copy would be a later step.
    if (pPresent->Flags.Blt && pPresent->Flags.Rotate) {
        const LONG refused = context != NULL ?
            InterlockedIncrement(&((BC250_WDDM*)context->Device->Wddm)->RotatedPresentsRefused) : 1;
        if (Bc250LogFirst(refused, BC250_WDDM_LOG_CALLS))
            GuardLog("wddm: Present refused a rotated Blt (%ld): flags 0x%08X dst (%d,%d)-(%d,%d), rotation %u",
                refused, pPresent->Flags.Value, pPresent->DstRect.left, pPresent->DstRect.top, pPresent->DstRect.right,
                pPresent->DstRect.bottom, context != NULL ? (UINT)context->Device->Rotation : 0u);
        return STATUS_INVALID_PARAMETER;
    }
    if (context != NULL && pPresent->Flags.Blt &&
        ((BC250_WDDM*)context->Device->Wddm)->GpuPresentGate) {
        BC250_WDDM* wddm=(BC250_WDDM*)context->Device->Wddm;
        UINT before=pPresent->MultipassOffset;
        LONG64 call=InterlockedIncrement64(&wddm->GpuPresentCalls);
        NTSTATUS status=WddmBuildGpuPresent(context,pPresent);
        if (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            InterlockedIncrement64(&wddm->GpuPresentRotates);
        else if (!NT_SUCCESS(status)) {
            UINT kind=status==STATUS_INVALID_PARAMETER ? 0 :
                status==STATUS_INVALID_HANDLE ? 1 :
                status==STATUS_GRAPHICS_CANNOTCOLORCONVERT ? 2 : 3;
            InterlockedIncrement64(&wddm->GpuPresentRefused);
            InterlockedIncrement64(&wddm->GpuPresentStatuses[kind]);
        }
        if (call<=16)
            GuardLog("wddm: GPU Present call%lld status%x dma%u private%u offset%u->%u",
                call,(UINT)status,pPresent->DmaSize,pPresent->DmaBufferPrivateDataSize,
                before,pPresent->MultipassOffset);
        return status;
    }
    if (context != NULL && !context->UmdContext && pPresent->Flags.Value == 1 &&
        ((BC250_WDDM*)context->Device->Wddm)->BlitGate)
    {
        BC250_PRESENT_PACKET* packet;
        UINT total, start, count;
        if (pPresent->pAllocationInfo == NULL || context->AllocationListSize <= DXGK_PRESENT_MAX_INDEX)
            return STATUS_INVALID_PARAMETER;
        if (pPresent->pDmaBuffer == NULL || pPresent->DmaSize < sizeof(ULONG) ||
            pPresent->pDmaBufferPrivateData == NULL ||
            pPresent->DmaBufferPrivateDataSize < sizeof(BC250_PRESENT_PACKET))
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        total = pPresent->SubRectCnt ? pPresent->SubRectCnt : 1;
        start = pPresent->MultipassOffset;
        if (start >= total || (pPresent->SubRectCnt != 0 && pPresent->pDstSubRects == NULL))
            return STATUS_INVALID_PARAMETER;
        count = total - start;
        if (count > BC250_PRESENT_PACKET_RECTS) count = BC250_PRESENT_PACKET_RECTS;
        packet = (BC250_PRESENT_PACKET*)pPresent->pDmaBufferPrivateData;
        RtlZeroMemory(packet, sizeof(*packet));
        // WDDM2 supplies the 32-byte allocation entries measured in M83.
        RtlCopyMemory(packet->Allocations, pPresent->pAllocationInfo, sizeof(packet->Allocations));
        packet->SrcRect = pPresent->SrcRect;
        packet->DstRect = pPresent->DstRect;
        packet->RectCount = count;
        if (pPresent->SubRectCnt)
            RtlCopyMemory(packet->Rects, pPresent->pDstSubRects + start, count * sizeof(RECT));
        else packet->Rects[0] = pPresent->DstRect;
        packet->Magic = BC250_PRESENT_PACKET_MAGIC;
        packet->Cookie = ((BC250_WDDM*)context->Device->Wddm)->PresentPacketCookie;
        // Consume this DMA buffer in full: its one private packet must not be
        // overwritten by another Present appended to the same DMA buffer.
        // These bytes are intercepted above and are never submitted to GFX.
        RtlZeroMemory(pPresent->pDmaBuffer, pPresent->DmaSize);
        *(ULONG*)pPresent->pDmaBuffer = BC250_PRESENT_PACKET_MAGIC;
        pPresent->pDmaBuffer = (UCHAR*)pPresent->pDmaBuffer + pPresent->DmaSize;
        pPresent->MultipassOffset = start + count;
        if (start + count < total) return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    return STATUS_SUCCESS;
}

// ---- BD-170 r6: the flip state machine (docs/design/vidpn-flip.md section 7.2, flip_state.h) ----------------------
//
// L is the interrupt lock of this driver's one MSI message (message 0, facts M38). Three paths hold it and no other:
// the kernel's dispatch of the ISR (pnp.c), dxgmms2's call of SetVidPnSourceAddress above DISPATCH_LEVEL (it makes the
// call through DpSynchronizeExecution, facts M904), and this driver's DxgkCbSynchronizeExecution sections, which run
// only from callers at or below DISPATCH_LEVEL (dispmprt.h, _IRQL_requires_max_(DISPATCH_LEVEL)). Code inside L never
// calls DxgkCbSynchronizeExecution (WddmSection refuses above DISPATCH_LEVEL), never logs and never waits for the other
// side. Every field of the state machine's block in BC250_WDDM is written inside L only.
//
// The retirement rule (BD-407): an accepted flip is always retired by exactly one CRTC_VSYNC report that carries its
// address. A next-VSync success is owed (DesiredOwed) until the report that carries Desired, which WddmNotifyRoutine
// sees inside L. When the plane cannot show an owed flip, the debt is not dropped: End's refused program moves it to
// RetireOwed, and an owed Desired on a blanked plane stays owed. The next vblank reports that address in software
// (WddmOwedUnshown), once, before any later address. dxgmms2's flip queue drain waits for that report; without it the
// drain times out (TDR 0x117). Only a D3 flush (WddmFlipFlushedLocked) ends a debt without a report.

// One DxgkCbSynchronizeExecution section on message 0, from a caller at or below DISPATCH_LEVEL. Above it, or with
// the callback missing, nothing runs and the caller decides (counted by the caller).
static NTSTATUS WddmSection(_In_ BC250_DEVICE* Device, _In_ PKSYNCHRONIZE_ROUTINE Routine, _In_ PVOID Context)
{
    BOOLEAN returned = FALSE;
    NTSTATUS status;
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (Device->Dxgk.DxgkCbSynchronizeExecution == NULL) return STATUS_DEVICE_NOT_READY;
    status = Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle, Routine, Context, 0, &returned);
    return NT_SUCCESS(status) && !returned ? STATUS_UNSUCCESSFUL : status;
}

// E5 (section 7.2, E5 steps 1 to 3), inside L: FAULTING, the blank request, and the notification handed to the DPC.
// DxgkCbNotifyInterrupt is not made here: this may run inside dxgmms2's own DIRQL flip call, and the callback is not
// documented as reentrant (d3dkmddi.md:2467-2481). The DPC that DxgkCbQueueDpc asks for makes it through WddmReport's
// own section (WddmFlipFaultDpc). A fault in FAULTING is counted only.
static void WddmFlipFault(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, ULONG Code, UINT Node)
{
    InterlockedIncrement(&Wddm->FlipFaults);
    if (InterlockedCompareExchange(&Wddm->Faulting, 1, 0) != 0) return;
    Wddm->FaultCode = Code;
    Wddm->FaultNode = Node;
    Wddm->FaultBlank = DcnFaultBlank(Device);
    InterlockedExchange(&Wddm->FaultNotify, 1);
    if (Device->Dxgk.DxgkCbQueueDpc != NULL) Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    else InterlockedIncrement(&Wddm->FaultNotifyFailed);
}

// A refused interrupt section cannot grant its operation. The only change
// outside L is this atomic recovery request. The DPC or next flip consumes it
// inside a successfully acquired section; until then the writer stays owned.
static void WddmWriterSectionFailure(BC250_DEVICE* Device, BC250_WDDM* Wddm, NTSTATUS Status)
{
    InterlockedIncrement(Status == STATUS_INVALID_DEVICE_STATE ? &Wddm->WriterHigh : &Wddm->WriterSyncFailed);
    InterlockedExchange(&Wddm->WriterRecovery, 1);
    if (Device->Dxgk.DxgkCbQueueDpc != NULL) Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
}

static BOOLEAN WddmWriterRecoveryLocked(_In_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    BC250_WDDM* wddm = WddmOf(device);
    if (wddm != NULL && InterlockedExchange(&wddm->WriterRecovery, 0) != 0)
        WddmFlipFault(device, wddm, BC250_FLIP_FAULT_SECTION, BC250_WDDM_NODE_3D);
    return TRUE;
}

// E5 steps 3 and 5, from pnp.c's Bc250DpcRoutine at DISPATCH_LEVEL, outside L. The notification: DMA_PAGE_FAULTED, "a
// GPU error that needs OS recovery" (d3dkmddi.md:46003-46007), with the payload of section 7.2 (WDK shared/d3dkmddi.h
// DmaPageFaulted, shared/d3dkmdt.h DXGK_PAGE_FAULT_FLAGS, DXGK_FAULT_ERROR_CODE and the UNKNOWN values). WddmReport makes
// the call inside its own section and queues the DPC that pairs it. Then the drain record: at most
// BC250_FLIP_DRAIN_READS reads of HUBP0_DCHUBP_CNTL, 1 us apart. Nothing is released either way: the OS still holds
// every surface it did not see complete. One notification per FAULTING.
void WddmFlipFaultDpc(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = (BC250_WDDM*)Device->Wddm;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
    ULONG reads, step;
    BOOLEAN notified;

    if (wddm == NULL) return;
    if (InterlockedCompareExchange(&wddm->WriterRecovery, 0, 0) != 0)
        (void)WddmSection(Device, WddmWriterRecoveryLocked, Device);
    if (InterlockedExchange(&wddm->FaultNotify, 0) == 0) return;
    RtlZeroMemory(&data, sizeof(data));
    data.InterruptType = DXGK_INTERRUPT_DMA_PAGE_FAULTED;
    data.DmaPageFaulted.FaultedFenceId = 0;
    data.DmaPageFaulted.FaultedPrimitiveAPISequenceNumber = DXGK_PRIMITIVE_API_SEQUENCE_NUMBER_UNKNOWN;
    data.DmaPageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
    data.DmaPageFaulted.FaultedBindTableEntry = DXGK_BIND_TABLE_ENTRY_UNKNOWN;
    data.DmaPageFaulted.PageFaultFlags =
        (DXGK_PAGE_FAULT_FLAGS)(DXGK_PAGE_FAULT_FENCE_INVALID | DXGK_PAGE_FAULT_ADAPTER_RESET_REQUIRED);
    data.DmaPageFaulted.FaultedVirtualAddress = 0;     // D3DGPU_NULL: the fault has another cause, the code says which
    data.DmaPageFaulted.NodeOrdinal = wddm->FaultNode;
    data.DmaPageFaulted.EngineOrdinal = 0;              // each node of this driver has one engine
    data.DmaPageFaulted.PageTableLevel = 0;
    data.DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCode = 1;
    data.DmaPageFaulted.FaultErrorCode.DeviceSpecificCode = wddm->FaultCode;
    data.DmaPageFaulted.FaultedProcessHandle = NULL;
    notified = WddmReport(Device, &data, NULL, FALSE);
    InterlockedIncrement(notified ? &wddm->FaultNotified : &wddm->FaultNotifyFailed);
    for (reads = 1;; reads++)
    {
        const int drained = DcnHubpDrained(Device);
        step = Bc250FlipDrainStep(drained >= 0 ? 1u : 0u, drained == 1 ? 1u : 0u, reads);
        if (step != BC250_FLIP_DRAIN_AGAIN) break;
        KeStallExecutionProcessor(1);
    }
    InterlockedExchange(&wddm->FaultDrainReads, (LONG)reads);
    InterlockedExchange(&wddm->FaultDrain, (LONG)step);
    GuardLog("wddm: BD-170 E5 code 0x%06lX node %u blank 0x%08X notified %u drain %lu (1 drained, 2 unknown) reads %lu",
             wddm->FaultCode, wddm->FaultNode, (ULONG)wddm->FaultBlank, notified ? 1u : 0u, step, reads);
}

// The writers' sections. A writer (modeset.c, connector_link.c, hdmi_link.c, the destroy restore below) runs at
// PASSIVE_LEVEL and takes L for admission, retirement commit, Resume before any unblank, and End. Its long
// work runs outside L. Between Begin and End the generation is odd. Hardware flip requests are refused; only
// the gate-closed software-report route deposits Desired (the historical W labels).
typedef struct _BC250_WDDM_WRITER {
    BC250_DEVICE* Device;
    BC250_WDDM* Wddm;
    BC250_SOURCE_SCANOUT* Source;
    ULONG Kind;
    ULONG Generation;
    BOOLEAN Invalidate;
    NTSTATUS Status;
    ULONG Answer;
    BOOLEAN Claimed;
    BOOLEAN Wrote;
    BC250_DCN_WRITER_BRIDGE Bridge;
} BC250_WDDM_WRITER;

// W-u (section 7.2), inside L: the record of a deposit that the flip transaction just made, in the next ring slot.
static void WddmWuRecord(_Inout_ BC250_WDDM* Wddm, _In_ const BC250_SOURCE_SCANOUT* Source,
                         _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args, ULONG Generation)
{
    const LONG record = InterlockedIncrement(&Wddm->WuRecordNext);
    BC250_WDDM_WU_RECORD* r = &Wddm->WuRecords[(ULONG)(record - 1) % BC250_WDDM_WU_RECORDS];

    RtlZeroMemory(r, sizeof(*r));
    r->Record = record;
    r->Code = BC250_FLIP_RECORD_WRITER_UNPROVEN;
    r->Request = (ULONGLONG)Args->PrimaryAddress.QuadPart;
    r->Flags = Args->Flags.Value;
    r->SourceId = WddmSourceId(Wddm, Source);
    r->Generation = Generation;
    r->Writer = Source->WriterKind;
    r->Deposit = Source->DepositSequence;
    r->End = BC250_WU_OPEN;
    r->DepositQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    r->ToEndUs = -1;
}

// W-u, inside L, at the writer's End: each open record of this writer gets its time to End and how it left the writer
// (Bc250WuEnd). Answer and Result are End's own (Result only for BC250_WRITER_END_PROGRAM).
static void WddmWuClose(_In_ const BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm,
                        _In_ const BC250_SOURCE_SCANOUT* Source, ULONG Generation, ULONG Answer, ULONG Result)
{
    const LONGLONG now = KeQueryPerformanceCounter(NULL).QuadPart;
    const ULONG sourceId = WddmSourceId(Wddm, Source);
    ULONG n;

    for (n = 0; n < BC250_WDDM_WU_RECORDS; n++)
    {
        BC250_WDDM_WU_RECORD* r = &Wddm->WuRecords[n];
        LONGLONG us = now - r->DepositQpc;
        if (r->Record == 0 || r->End != BC250_WU_OPEN || r->SourceId != sourceId || r->Generation != Generation) continue;
        us = Device->DcnQpcFrequency > 0 && us > 0 ? us * 1000000 / Device->DcnQpcFrequency : 0;
        r->ToEndUs = us > 0x7FFFFFFF ? 0x7FFFFFFF : (LONG)us;
        r->End = Bc250WuEnd(r->Unblank ? 1u : 0u, r->Deposit == Source->DepositSequence ? 1u : 0u, Answer, Result);
        if (r->ToEndUs > Wddm->WuToEndMaxUs) Wddm->WuToEndMaxUs = r->ToEndUs;
    }
}

// The summary's copy of the W-u records, in one section (the records change only inside L). FALSE when the section
// could not run: the summary then says so and prints none.
typedef struct _BC250_WDDM_WU_SECTION {
    BC250_WDDM* Wddm;
    BC250_WDDM_WU_COPY* Copy;
} BC250_WDDM_WU_SECTION;

static BOOLEAN WddmWuCopyLocked(_In_ PVOID Context)
{
    BC250_WDDM_WU_SECTION* s = (BC250_WDDM_WU_SECTION*)Context;
    ULONG n;
    s->Copy->Next = s->Wddm->WuRecordNext;
    s->Copy->ToEndMaxUs = s->Wddm->WuToEndMaxUs;
    for (n = 0; n < BC250_WDDM_WU_RECORDS; n++) s->Copy->Records[n] = s->Wddm->WuRecords[n];
    return TRUE;
}

static BOOLEAN WddmWuCopy(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _Out_ BC250_WDDM_WU_COPY* Copy)
{
    BC250_WDDM_WU_SECTION s;
    RtlZeroMemory(Copy, sizeof(*Copy));
    s.Wddm = Wddm;
    s.Copy = Copy;
    return NT_SUCCESS(WddmSection(Device, WddmWuCopyLocked, &s));
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-170 r6, lab flavour only (section 7.2, the witnesses), inside L, for an immediate request that edge E programmed,
// AFTER its shipping decision: Outcome and Result are the decision as the shipping reader made it, recorded as such,
// and only then are E and R read (DcnWitnessRead) and compared with Q. Nothing here changes the answer.
static void WddmWitness(_In_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, _In_ const BC250_DCN_WITNESS_ARM* Arm,
                        _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args, ULONGLONG Physical, ULONG Generation,
                        ULONG Outcome, ULONG Result)
{
    BC250_WDDM_WITNESS_RECORD r;
    BC250_DCN_WITNESS_READ read;
    BOOLEAN disagree = FALSE;

    RtlZeroMemory(&r, sizeof(r));
    r.Request = InterlockedIncrement(&Wddm->WitnessRequests);
    r.Generation = Generation;
    r.Flags = Args->Flags.Value;
    r.Outcome = Outcome;
    r.Result = Result;
    r.Q = (Outcome == BC250_DCN_IMMEDIATE_DONE || Outcome == BC250_DCN_IMMEDIATE_DONE_LATE) ? TRUE : FALSE;
    r.Card = (ULONGLONG)Args->PrimaryAddress.QuadPart;
    r.Physical = Physical;
    r.ArmStatus = Arm->Status;
    r.Fresh = Arm->Fresh ? TRUE : FALSE;
    r.InterruptBefore = Arm->InterruptBefore;
    r.InterruptCleared = Arm->InterruptCleared;
    r.PendingBefore = Arm->PendingBefore;
    r.PendingAfter = Arm->PendingAfter;
    r.ReadStatus = DcnWitnessRead(Device, &read);
    r.Interrupt = read.Interrupt;
    r.Low1 = read.Low1;
    r.High1 = read.High1;
    r.High2 = read.High2;
    r.Low2 = read.Low2;
    r.Earliest1 = read.Earliest1;
    r.Earliest2 = read.Earliest2;
    if (!NT_SUCCESS(r.ReadStatus))
    {
        InterlockedIncrement(&Wddm->WitnessReadFailed);
        disagree = TRUE;
    }
    else
    {
        r.E = read.Event ? TRUE : FALSE;
        r.R1 = read.Earliest1 == Physical ? TRUE : FALSE;
        r.R2 = read.Earliest2 == Physical ? TRUE : FALSE;
        if (!r.Fresh) { InterlockedIncrement(&Wddm->WitnessStale); disagree = TRUE; }
        if (r.Fresh && r.Q != r.E) { InterlockedIncrement(&Wddm->WitnessQe); disagree = TRUE; }
        if (r.Q != r.R1) { InterlockedIncrement(&Wddm->WitnessQr); disagree = TRUE; }
        if (r.Fresh && r.E != r.R1) { InterlockedIncrement(&Wddm->WitnessEr); disagree = TRUE; }
        if (r.R1 != r.R2) { InterlockedIncrement(&Wddm->WitnessOrder); disagree = TRUE; }
    }
    Wddm->WitnessLast = r;
    if (!disagree) return;
    if ((ULONG)Wddm->WitnessKept < BC250_WDDM_WITNESS_RECORDS) Wddm->WitnessRecords[Wddm->WitnessKept++] = r;
    else InterlockedIncrement(&Wddm->WitnessLost);
}

typedef struct _BC250_WDDM_WITNESS_SECTION {
    BC250_WDDM* Wddm;
    BC250_WDDM_WITNESS_COPY* Copy;
} BC250_WDDM_WITNESS_SECTION;

static BOOLEAN WddmWitnessCopyLocked(_In_ PVOID Context)
{
    BC250_WDDM_WITNESS_SECTION* s = (BC250_WDDM_WITNESS_SECTION*)Context;
    const BC250_WDDM* w = s->Wddm;
    BC250_WDDM_WITNESS_COPY* c = s->Copy;
    ULONG n;
    c->Requests = w->WitnessRequests;
    c->ReadFailed = w->WitnessReadFailed;
    c->Stale = w->WitnessStale;
    c->Qe = w->WitnessQe;
    c->Qr = w->WitnessQr;
    c->Er = w->WitnessEr;
    c->Order = w->WitnessOrder;
    c->Lost = w->WitnessLost;
    c->Kept = w->WitnessKept;
    for (n = 0; n < BC250_WDDM_WITNESS_RECORDS; n++) c->Records[n] = w->WitnessRecords[n];
    c->Last = w->WitnessLast;
    return TRUE;
}

static BOOLEAN WddmWitnessCopy(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _Out_ BC250_WDDM_WITNESS_COPY* Copy)
{
    BC250_WDDM_WITNESS_SECTION s;
    RtlZeroMemory(Copy, sizeof(*Copy));
    s.Wddm = Wddm;
    s.Copy = Copy;
    return NT_SUCCESS(WddmSection(Device, WddmWitnessCopyLocked, &s));
}
#endif

static BOOLEAN WddmWriterBeginLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    BC250_WDDM* wddm = w->Wddm;
    BC250_SOURCE_SCANOUT* source = w->Source;
    const ULONG generation = (ULONG)source->PrimarySequence;
    (void)WddmWriterRecoveryLocked(w->Device);
    w->Answer = Bc250WriterBegin(wddm->Faulting != 0 ? 1u : 0u, generation & 1u);
    if (w->Answer != BC250_WRITER_BEGIN_TAKE) return TRUE;
    // Publish BUSY before programming. Keep the old application allocation
    // retained while EARLIEST catches up outside L, possibly at the next VSync.
    w->Generation = generation;
    w->Claimed = TRUE;
    InterlockedExchange(&source->PrimarySequence, (LONG)(generation + 1u));
    source->WriterActive = TRUE;
    source->WriterReady = FALSE;
    source->WriterResumed = FALSE;
    source->WriterDeposit = FALSE;
    source->WriterKind = w->Kind;
    w->Status = w->Device->VidPnFlipEnabled ?
        DcnWriterBridge(w->Device, &source->PrimarySequence, generation + 1u, &w->Wrote, &w->Bridge) : STATUS_SUCCESS;
    if (w->Wrote) InterlockedIncrement(&wddm->WriterBridgePrograms);
    if (!NT_SUCCESS(w->Status)) {
        if (w->Wrote) {
            InterlockedIncrement(&wddm->WriterBridgeFailures);
            WddmFlipFault(w->Device, wddm, BC250_FLIP_FAULT_BRIDGE, BC250_WDDM_NODE_3D);
        } else {
            source->WriterActive = FALSE;
            InterlockedExchange(&source->PrimarySequence, (LONG)generation);
            w->Claimed = FALSE;
        }
        w->Answer = w->Wrote ? BC250_WRITER_BEGIN_FAULTING : BC250_WRITER_BEGIN_REFUSED;
        return TRUE;
    }
    source->PrimaryNeedsRestore = TRUE;
    return TRUE;
}

// Commit the PASSIVE retirement proof under L. A fault or changed owner during
// the observation cannot grant the long operation, including allocation free.
static BOOLEAN WddmWriterRetiredLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    BC250_WDDM* wddm = w->Wddm;
    BC250_SOURCE_SCANOUT* source = w->Source;
    (void)WddmWriterRecoveryLocked(w->Device);
    if (!source->WriterActive || (ULONG)source->PrimarySequence != w->Generation + 1u) {
        w->Status = STATUS_INVALID_DEVICE_STATE;
        WddmFlipFault(w->Device, wddm, BC250_FLIP_FAULT_SECTION, BC250_WDDM_NODE_3D);
    } else if (wddm->Faulting) {
        w->Status = STATUS_DEVICE_HARDWARE_ERROR;
    } else if (!NT_SUCCESS(w->Status)) {
        InterlockedIncrement(&wddm->WriterBridgeFailures);
        WddmFlipFault(w->Device, wddm, BC250_FLIP_FAULT_BRIDGE, BC250_WDDM_NODE_3D);
    } else {
        if (w->Device->VidPnFlipEnabled) InterlockedIncrement(&wddm->WriterBridgeRetired);
        source->WriterReady = TRUE;
    }
    return TRUE;
}

// modeset.c's side of the primary transaction (bc250kmd.h says what it is for). PASSIVE_LEVEL. Another writer's odd
// generation is tried again: first a brief spin (20 tries, 10 us apart = 200 us) for short uncontended transitions,
// then passive 1 ms sleeps bounded by both BC250_WDDM_EXCLUSIVE_WAIT_US (100 ms QPC wall-clock) and
// BC250_WDDM_EXCLUSIVE_DELAY_TRIES (100 sleeps, guarding a zero or frozen QPC). BD-575: the previous 2 ms spin lost
// to WddmDestroyRestore holding the writer across a single-frame DcnWriterBridgeRetire (up to 45 ms at 24/30/60 Hz),
// refusing SetTimingsFromVidPn with STATUS_DEVICE_BUSY and detaching the display. All waits run outside L; FAULTING
// refuses at once.
#define BC250_WDDM_EXCLUSIVE_FAST_TRIES 20u
#define BC250_WDDM_EXCLUSIVE_STEP_US 10u
#define BC250_WDDM_EXCLUSIVE_DELAY_US 1000u
#define BC250_WDDM_EXCLUSIVE_WAIT_US 100000u
#define BC250_WDDM_EXCLUSIVE_DELAY_TRIES 100u

static LONGLONG WddmExclusiveElapsedUs(LONGLONG StartQpc, LONGLONG Frequency)
{
    LARGE_INTEGER now;
    ULONGLONG delta;
    if (Frequency <= 0) return 0;
    now = KeQueryPerformanceCounter(NULL);
    if (now.QuadPart < StartQpc) return -1;
    delta = (ULONGLONG)now.QuadPart - (ULONGLONG)StartQpc;
    if (delta > (0x7FFFFFFFFFFFFFFFull / 1000000ull)) return (LONGLONG)BC250_WDDM_EXCLUSIVE_WAIT_US;
    return (LONGLONG)((delta * 1000000ull) / (ULONGLONG)Frequency);
}

// BD-195: where WddmPrimaryExclusiveBegin answered FALSE. 31v2's refused LINK_DISABLE (a bridge admission without a
// write) left no counter and no line, only the caller's BUSY.
#define BC250_WRITER_REFUSED_IRQL 0u        // above PASSIVE_LEVEL (also WriterHigh)
#define BC250_WRITER_REFUSED_SECTION 1u     // a section failed (also WriterSyncFailed, or recovery when claimed)
#define BC250_WRITER_REFUSED_BRIDGE 2u      // BEGIN_REFUSED: DcnWriterBridge failed before any write
#define BC250_WRITER_REFUSED_FAULTING 3u    // BEGIN_FAULTING: FAULTING, or a bridge that failed after its write
#define BC250_WRITER_REFUSED_RETRY 4u       // another writer held the odd generation for every try
#define BC250_WRITER_REFUSED_RETIRE 5u      // the bridge did not retire, or the commit of its proof refused

// Counted at every site. Logged at PASSIVE_LEVEL outside L, the first 16 and then every 256th, with the state the
// bridge decided on: the runtime display flag and the RuntimePost pitch that I3 keeps nonzero.
static void WddmWriterRefused(_Inout_ BC250_WDDM* Wddm, _In_ const BC250_WDDM_WRITER* W, ULONG Site, NTSTATUS Status)
{
    const LONG n = InterlockedIncrement(&Wddm->WriterRefused);
    InterlockedIncrement(&Wddm->WriterRefusedByKind[W->Kind < BC250_WRITER_KINDS ? W->Kind : BC250_WRITER_NONE]);
    Wddm->WriterRefusedKind = W->Kind;
    Wddm->WriterRefusedSite = Site;
    Wddm->WriterRefusedAnswer = W->Answer;
    Wddm->WriterRefusedStatus = Status;
    if (Site == BC250_WRITER_REFUSED_IRQL || (!Bc250LogFirst(n, 16) && (n & 255) != 0)) return;
    GuardLog("wddm: writer kind %lu refused at %s answer %lu status %08lX wrote %u",
             W->Kind, WddmWriterRefusedSite(Site), W->Answer, (ULONG)Status, W->Wrote);
    GuardLog("wddm: writer refused sequence %ld holder %lu faulting %ld changed %ld post-valid %ld pitch %lu",
             W->Source != NULL ? W->Source->PrimarySequence : 0,
             W->Source != NULL ? W->Source->WriterKind : 0u, Wddm->Faulting, W->Device->RuntimeDisplayChanged,
             W->Device->RuntimePostValid, W->Device->RuntimePost.Pitch);
}

static BOOLEAN WddmWriterBeginSetup(_Out_ BC250_WDDM_WRITER* W, _Inout_ BC250_DEVICE* Device,
                                    _Inout_ BC250_WDDM* Wddm, ULONG SourceId, ULONG Kind,
                                    _Inout_ BOOLEAN* Untouched)
{
    RtlZeroMemory(W, sizeof(*W));
    W->Device = Device;
    W->Wddm = Wddm;
    W->Source = WddmWriterSource(Wddm, SourceId);
    W->Kind = Kind;
    if (W->Source == NULL) {
        WddmWriterRefused(Wddm, W, BC250_WRITER_REFUSED_SECTION, STATUS_INVALID_PARAMETER);
        return FALSE;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        InterlockedIncrement(&Wddm->WriterHigh);
        *Untouched = TRUE;
        WddmWriterRefused(Wddm, W, BC250_WRITER_REFUSED_IRQL, STATUS_INVALID_DEVICE_STATE);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN WddmWriterTryClaim(_Inout_ BC250_WDDM_WRITER* W)
{
    BC250_DEVICE* Device = W->Device;
    BC250_WDDM* wddm = W->Wddm;
    NTSTATUS status;

    W->Answer = 0;
    W->Claimed = FALSE;
    W->Wrote = FALSE;
    W->Status = STATUS_SUCCESS;
    status = WddmSection(Device, WddmWriterBeginLocked, W);
    if (NT_SUCCESS(status)) return TRUE;
    // Without a claim or write, a failed section needs no recovery.
    if (W->Claimed) WddmWriterSectionFailure(Device, wddm, status);
    else InterlockedIncrement(&wddm->WriterSyncFailed);
    WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_SECTION, status);
    return FALSE;
}

static BOOLEAN WddmWriterFinishClaim(_Inout_ BC250_WDDM_WRITER* W, _Out_ ULONG* Generation)
{
    BC250_DEVICE* Device = W->Device;
    BC250_WDDM* wddm = W->Wddm;
    NTSTATUS status;
    if (Device->VidPnFlipEnabled)
        W->Status = DcnWriterBridgeRetire(Device, &W->Source->PrimarySequence, W->Generation + 1u, &W->Bridge);
    status = WddmSection(Device, WddmWriterRetiredLocked, W);
    if (!NT_SUCCESS(status)) {
        WddmWriterSectionFailure(Device, wddm, status);
        WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_SECTION, status);
        return FALSE;
    }
    if (!NT_SUCCESS(W->Status)) {
        WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_RETIRE, W->Status);
        return FALSE;
    }
    // BD-195: the lab line that says a link writer went on without a bridge write (DcnWriterBridge). Link
    // writers are rare (a plug, a commit, a power transition), so every one is logged.
    if (W->Bridge.NoApplicationSource)
        GuardLog("wddm: writer kind %lu bridge without a write: link changed, no runtime mode applied",
                 W->Kind);
    *Generation = W->Generation;
    return TRUE;
}

static BOOLEAN WddmWriterRejectClaim(_In_ const BC250_WDDM_WRITER* W, _Out_ BOOLEAN* Untouched)
{
    BC250_WDDM* wddm = W->Wddm;
    // A fault can follow a bridge write. Only a clean refusal preserves the picture.
    *Untouched = (BOOLEAN)(W->Answer == BC250_WRITER_BEGIN_REFUSED && !W->Wrote);
    if (W->Answer == BC250_WRITER_BEGIN_REFUSED) {
        WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_BRIDGE, W->Status);
        return FALSE;
    }
    if (W->Answer == BC250_WRITER_BEGIN_FAULTING) {
        InterlockedIncrement(&wddm->WriterFaulting);
        // An existing fault refused entry before the bridge supplied a status.
        WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_FAULTING,
                          NT_SUCCESS(W->Status) ? STATUS_DEVICE_HARDWARE_ERROR : W->Status);
        return FALSE;
    }
    WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_SECTION, STATUS_INVALID_DEVICE_STATE);
    return FALSE;
}

BOOLEAN WddmPrimaryExclusiveBegin(_Inout_ BC250_DEVICE* Device, ULONG SourceId, ULONG Kind, _Out_ ULONG* Generation)
{
    BOOLEAN untouched;
    return WddmPrimaryExclusiveBeginChecked(Device, SourceId, Kind, Generation, &untouched);
}

// Local to this call. On refusal only, prove that the writer did not
// change the picture. Another writer can update the diagnostic slot.
BOOLEAN WddmPrimaryExclusiveBeginChecked(_Inout_ BC250_DEVICE* Device, ULONG SourceId, ULONG Kind, _Out_ ULONG* Generation,
    _Out_ BOOLEAN* Untouched)
{
    BC250_WDDM* wddm = WddmOf(Device);
    BC250_WDDM_WRITER w;
    LARGE_INTEGER startQpc;
    ULONG fastTries = 0;
    ULONG delayTries = 0;

    *Untouched = FALSE;
    *Generation = 0;
    if (wddm == NULL) return TRUE;
    if (!WddmWriterBeginSetup(&w, Device, wddm, SourceId, Kind, Untouched)) return FALSE;
    const LONGLONG qpcFrequency = Device->DcnQpcFrequency;
    startQpc.QuadPart = 0;
    for (;;)
    {
        if (!WddmWriterTryClaim(&w)) return FALSE;
        if (w.Answer == BC250_WRITER_BEGIN_TAKE) return WddmWriterFinishClaim(&w, Generation);
        if (w.Answer != BC250_WRITER_BEGIN_RETRY) return WddmWriterRejectClaim(&w, Untouched);
        if (fastTries < BC250_WDDM_EXCLUSIVE_FAST_TRIES) {
            if (fastTries == 0 && qpcFrequency > 0) startQpc = KeQueryPerformanceCounter(NULL);
            fastTries++;
            KeStallExecutionProcessor(BC250_WDDM_EXCLUSIVE_STEP_US);
            continue;
        }
        if (delayTries >= BC250_WDDM_EXCLUSIVE_DELAY_TRIES) break;
        if (qpcFrequency > 0) {
            const LONGLONG elapsedUs = WddmExclusiveElapsedUs(startQpc.QuadPart, qpcFrequency);
            if (elapsedUs < 0 || elapsedUs >= (LONGLONG)BC250_WDDM_EXCLUSIVE_WAIT_US) break;
        }
        {
            LARGE_INTEGER delay;
            delay.QuadPart = -(LONGLONG)BC250_WDDM_EXCLUSIVE_DELAY_US * 10LL;
            delayTries++;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }
    *Untouched = TRUE;
    WddmWriterRefused(wddm, &w, BC250_WRITER_REFUSED_RETRY, STATUS_DEVICE_BUSY);
    return FALSE;
}

// Only driver-owned bridge storage may escape L during a writer. Resume
// grants that operation, never an application address or a stale Desired copy.
static BOOLEAN WddmWriterResumeLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    BC250_SOURCE_SCANOUT* source = w->Source;
    (void)WddmWriterRecoveryLocked(w->Device);
    w->Status = w->Wddm->Faulting ? STATUS_DEVICE_HARDWARE_ERROR :
        (source->WriterActive && source->WriterReady ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE);
    if (NT_SUCCESS(w->Status)) source->WriterResumed = TRUE;
    return TRUE;
}

NTSTATUS WddmWriterResume(_Inout_ BC250_DEVICE* Device, ULONG SourceId)
{
    BC250_WDDM* wddm = WddmOf(Device);
    BC250_WDDM_WRITER w;
    NTSTATUS status;
    if (wddm == NULL) return STATUS_SUCCESS;
    RtlZeroMemory(&w, sizeof(w));
    w.Device = Device;
    w.Wddm = wddm;
    w.Source = WddmWriterSource(wddm, SourceId);
    if (w.Source == NULL) return STATUS_INVALID_PARAMETER;
    status = WddmSection(Device, WddmWriterResumeLocked, &w);
    if (!NT_SUCCESS(status)) {
        WddmWriterSectionFailure(Device, wddm, status);
        return status;
    }
    return w.Status;
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static BOOLEAN WddmLatchProbeCheckLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    BC250_WDDM* d = w->Wddm;
    BC250_SOURCE_SCANOUT* source = w->Source;
    (void)WddmWriterRecoveryLocked(w->Device);
    w->Status = STATUS_INVALID_DEVICE_STATE;
    if (!source->WriterActive || source->WriterKind != BC250_WRITER_LATCH_PROBE ||
        (ULONG)source->PrimarySequence != w->Generation + 1u) return TRUE;
    if (w->Invalidate) WddmFlipFault(w->Device,d,BC250_FLIP_FAULT_SECTION,BC250_WDDM_NODE_3D);
    if (!source->WriterReady || !source->WriterResumed) return TRUE;
    w->Status = d->Faulting ? STATUS_DEVICE_HARDWARE_ERROR : STATUS_SUCCESS;
    return TRUE;
}

NTSTATUS WddmLatchProbeCheck(BC250_DEVICE* Device, ULONG SourceId, ULONG Generation, BOOLEAN Fail)
{
    BC250_WDDM_WRITER w;
    NTSTATUS status;
    RtlZeroMemory(&w,sizeof(w));
    w.Device=Device;w.Wddm=WddmOf(Device);w.Source=WddmWriterSource(w.Wddm,SourceId);w.Generation=Generation;w.Invalidate=Fail;
    if (!w.Wddm || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!w.Source) return STATUS_INVALID_PARAMETER;
    status=WddmSection(Device,WddmLatchProbeCheckLocked,&w);
    if (!NT_SUCCESS(status)) { WddmWriterSectionFailure(Device,w.Wddm,status);return status; }
    return w.Status;
}
#endif

// The fields DestroyAllocation and an invalidating End reset when the plane goes back to the firmware surface, the
// plane format included (M15.14): the firmware surface is ARGB8888 (DcnFlipToFirmwareSurface).
static void WddmPrimaryInvalidate(_Inout_ BC250_SOURCE_SCANOUT* Source)
{
    Source->PrimaryNeedsRestore = TRUE;
    InterlockedExchange64(&Source->PrimaryAddress.QuadPart, 0);
    Source->PreviousPrimaryAddress.QuadPart = 0;
    Source->PrimaryPitch = 0;
    Source->PrimaryPlaneFormat = 0;
    InterlockedExchange64(&Source->ScanoutObject, 0);
    Bc250Mpo3Invalidate(&Source->Mpo3);
}

// End chooses the latest Desired while holding L. The long writer used only
// reserved storage, so no application snapshot can be programmed after this
// handoff. With no deposit, a non-invalidating writer restores its initial
// Desired. A changed mode can refuse that old layout; the bridge remains safe.
static BOOLEAN WddmWriterEndLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    BC250_DEVICE* device = w->Device;
    BC250_WDDM* wddm = w->Wddm;
    BC250_SOURCE_SCANOUT* source = w->Source;
    BOOLEAN programmed = FALSE;
    const BOOLEAN owes = source->WriterDeposit || source->DesiredOwed;
    const BOOLEAN restore = !w->Invalidate && source->PrimaryAddress.QuadPart != 0 && source->PrimaryPitch != 0;
    ULONG result = BC250_FLIP_RESULT_REFUSED;

    w->Status = STATUS_SUCCESS;
    if (!source->WriterActive || (ULONG)source->PrimarySequence != w->Generation + 1u) {
        w->Status = STATUS_INVALID_DEVICE_STATE;
        return TRUE;
    }
    (void)WddmWriterRecoveryLocked(device);
    w->Answer = BC250_WRITER_END_NOTHING;
    if ((owes || restore) && device->VidPnFlipEnabled && wddm->Faulting == 0)
        w->Answer = Bc250WriterEnd(1u, 0u, DcnOtgRunning(device));
    if (w->Answer == BC250_WRITER_END_FAULT) {
        WddmFlipFault(device, wddm, BC250_FLIP_FAULT_OWED_STOPPED, BC250_WDDM_NODE_3D);
        w->Status = STATUS_DEVICE_HARDWARE_ERROR;
    } else if (w->Answer == BC250_WRITER_END_PROGRAM) {
        BOOLEAN wrote = FALSE;
        const NTSTATUS status = DcnFlipSourceAddress(device, (ULONGLONG)source->PrimaryAddress.QuadPart,
            source->PrimaryPitch, source->PrimaryPlaneFormat, source->PrimaryBytes, FALSE, NULL, &wrote);
        result = Bc250FlipResult(wrote ? 1u : 0u, NT_SUCCESS(status) ? 1u : 0u, 0u, 0u);
        if (result == BC250_FLIP_RESULT_SUCCESS) {
            programmed = TRUE;
            source->PrimaryNeedsRestore = FALSE;
            InterlockedExchange(&source->PrimaryProgrammedSequence, (LONG)(w->Generation + 2u));
            InterlockedIncrement(&wddm->EndPrograms);
        } else if (result == BC250_FLIP_RESULT_REFUSED) {
            // BD-407: nothing was written, so the plane cannot show the owed flip. The OS still waits for its
            // report: the debt moves to RetireOwed, and the next vblank reports the address in software.
            InterlockedIncrement(&wddm->OwedInvalidated);
            if (source->DesiredOwed) {
                source->RetireOwed = TRUE;
                source->RetireAddress = source->PrimaryAddress;
            }
            source->DesiredOwed = FALSE;
            source->PreviousPrimaryAddress.QuadPart = 0;
            source->PrimaryNeedsRestore = TRUE;
            w->Status = status;
        } else {
            WddmFlipFault(device, wddm, BC250_FLIP_FAULT_PROGRAM, BC250_WDDM_NODE_3D);
            w->Status = STATUS_DEVICE_HARDWARE_ERROR;
        }
    }
    if (wddm->Faulting) w->Status = STATUS_DEVICE_HARDWARE_ERROR;
    if (w->Invalidate && !programmed && !(owes && !device->VidPnFlipEnabled)) WddmPrimaryInvalidate(source);
    WddmWuClose(device, wddm, source, w->Generation + 1u, w->Answer, result);
    source->WriterDeposit = FALSE;
    source->WriterResumed = FALSE;
    source->WriterActive = FALSE;
    source->WriterReady = FALSE;
    InterlockedExchange(&source->PrimarySequence, (LONG)(w->Generation + 2u));
    return TRUE;
}

NTSTATUS WddmPrimaryExclusiveEnd(_Inout_ BC250_DEVICE* Device, ULONG SourceId, ULONG Generation, BOOLEAN Invalidate)
{
    BC250_WDDM* wddm = WddmOf(Device);
    BC250_WDDM_WRITER w;
    NTSTATUS status;
    if (wddm == NULL) return STATUS_SUCCESS;
    RtlZeroMemory(&w, sizeof(w));
    w.Device = Device;
    w.Wddm = wddm;
    w.Source = WddmWriterSource(wddm, SourceId);
    if (w.Source == NULL) return STATUS_INVALID_PARAMETER;
    w.Generation = Generation;
    w.Invalidate = Invalidate;
    status = WddmSection(Device, WddmWriterEndLocked, &w);
    if (!NT_SUCCESS(status)) {
        WddmWriterSectionFailure(Device, wddm, status);
        return status;
    }
    if (w.Status == STATUS_INVALID_DEVICE_STATE) WddmWriterSectionFailure(Device, wddm, w.Status);
    return w.Status;
}

// At the start of D3 (pnp.c's Bc250SetPowerState), before the power writers: dxgmms2 flushed the flip queue
// (VidSchFlushAdapter, VidSchFlushDevice, facts M904), so no next-VSync success is owed any more, and the D3 writers'
// End must not program one into a pipe that is going down.
static BOOLEAN WddmFlipFlushedLocked(_In_ PVOID Context)
{
    BC250_WDDM_WRITER* w = (BC250_WDDM_WRITER*)Context;
    ULONG s, count = WddmActiveSources(w->Wddm);
    for (s = 0; s < count; s++) {
        w->Wddm->Source[s].DesiredOwed = FALSE;
        w->Wddm->Source[s].RetireOwed = FALSE;
        w->Wddm->Source[s].PreviousPrimaryAddress.QuadPart = 0;
        Bc250Mpo3Invalidate(&w->Wddm->Source[s].Mpo3);
        Bc250OtgClearSourceLatches(w->Device->Otg, s);
    }
    InterlockedIncrement(&w->Wddm->FlipFlushes);
    return TRUE;
}

void WddmFlipFlushed(_Inout_ BC250_DEVICE* Device)
{
    BC250_WDDM* wddm = WddmOf(Device);
    BC250_WDDM_WRITER w;

    if (wddm == NULL) return;
    RtlZeroMemory(&w, sizeof(w));
    w.Device = Device;
    w.Wddm = wddm;
    if (!NT_SUCCESS(WddmSection(Device, WddmFlipFlushedLocked, &w))) InterlockedIncrement(&wddm->WriterSyncFailed);
}

static BOOLEAN WddmCommitBlankClearLocked(_In_ PVOID Context)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Context;
    InterlockedExchange(&device->CommitBlankPending, 0);
    return TRUE;
}

void WddmCommitBlankClear(_Inout_ BC250_DEVICE* Device)
{
    if (InterlockedCompareExchange(&Device->CommitBlankPending, 0, 0) == 0) return;
    if (WddmOf(Device) == NULL || !NT_SUCCESS(WddmSection(Device, WddmCommitBlankClearLocked, Device)))
        InterlockedExchange(&Device->CommitBlankPending, 0);
}

// A live writer owns only reserved storage. Its Desired may be invalidated
// under L without waiting for the PASSIVE operation. Otherwise Begin first
// retires the scanned application buffer to the reserved bridge.
typedef struct _BC250_WDDM_DESTROY {
    BC250_WDDM* Wddm;
    BC250_SOURCE_SCANOUT* Source;
    ULONGLONG Serial;
    BOOLEAN Taken;
    BOOLEAN NeedWriter;
    BOOLEAN Refused;
} BC250_WDDM_DESTROY;

static BOOLEAN WddmDestroyTakeLocked(_In_ PVOID Context)
{
    BC250_WDDM_DESTROY* d = (BC250_WDDM_DESTROY*)Context;
    BC250_WDDM* wddm = d->Wddm;
    BC250_SOURCE_SCANOUT* source = d->Source;
    d->NeedWriter = FALSE;
    d->Taken = FALSE;
    d->Refused = FALSE;
    if ((ULONGLONG)source->ScanoutObject != d->Serial) return TRUE;
    if (!source->WriterActive) { d->NeedWriter = TRUE; return TRUE; }
    // Begin has published BUSY but may still be retiring the old application
    // surface at PASSIVE. Active alone does not authorize that object's free.
    if (!source->WriterReady || wddm->Faulting) { d->Refused = TRUE; return TRUE; }
    source->DesiredOwed = FALSE;
    source->WriterDeposit = FALSE;
    WddmPrimaryInvalidate(source);
    d->Taken = TRUE;
    return TRUE;
}

static NTSTATUS WddmDestroyRestoreSource(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, ULONG SourceId,
                                         ULONGLONG Serial, _Out_ BOOLEAN* Taken)
{
    BC250_WDDM_DESTROY d;
    ULONG generation = 0;
    NTSTATUS status, ended;
    *Taken = FALSE;
    d.Wddm = Wddm;
    d.Source = &Wddm->Source[SourceId];
    d.Serial = Serial;
    d.Taken = FALSE;
    d.NeedWriter = FALSE;
    d.Refused = FALSE;
    status = WddmSection(Device, WddmDestroyTakeLocked, &d);
    if (!NT_SUCCESS(status)) {
        WddmWriterSectionFailure(Device, Wddm, status);
        return status;
    }
    if (d.Refused) return STATUS_DEVICE_BUSY;
    if (d.NeedWriter) {
        if (!WddmPrimaryExclusiveBegin(Device, SourceId, BC250_WRITER_DESTROY, &generation))
            return STATUS_DEVICE_BUSY;
        status = WddmSection(Device, WddmDestroyTakeLocked, &d);
        if (!NT_SUCCESS(status)) {
            WddmWriterSectionFailure(Device, Wddm, status);
            return status;
        }
        ended = WddmPrimaryExclusiveEnd(Device, SourceId, generation, d.Taken);
        if (!NT_SUCCESS(ended)) return ended;
        if (d.Refused) return STATUS_DEVICE_BUSY;
    }
    *Taken = d.Taken;
    return STATUS_SUCCESS;
}

static NTSTATUS WddmDestroyRestore(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_WDDM* Wddm, ULONGLONG Serial)
{
    ULONG s, count = WddmActiveSources(Wddm);
    BOOLEAN anyTaken = FALSE;
    for (s = 0; s < count; s++) {
        BOOLEAN taken = FALSE;
        NTSTATUS status = WddmDestroyRestoreSource(Device, Wddm, s, Serial, &taken);
        if (!NT_SUCCESS(status)) return status;
        if (taken) anyTaken = TRUE;
    }
    if (anyTaken && Bc250LogFirst(InterlockedIncrement(&Wddm->ScanoutTeardowns), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: DestroyAllocation retired scanned surface to reserved storage");
    return STATUS_SUCCESS;
}

// One flip request: the DDI's arguments, the answer, and what the low entry logs after its section.
// BD-223: Shape is a plane 0 of its own size from the multiplane-overlay flip DDI, NULL for a full-size flip.
typedef struct _BC250_WDDM_FLIP {
    BC250_DEVICE* Device;
    BC250_WDDM* Wddm;
    BC250_SOURCE_SCANOUT* Source;
    const DXGKARG_SETVIDPNSOURCEADDRESS* Args;
    const BC250_SCALER_PLAN* Shape;
    NTSTATUS Result;
    BOOLEAN LogRefusal;                 // the scan-out refusal line, with Admit and Candidate
    int Admit;
    BC250_SCANOUT_CANDIDATE Candidate;
    BOOLEAN LogScanout;                 // the scan-out flip line, with Physical, Pitch, Bytes and PlaneFormat
    ULONGLONG Physical;
    ULONG Pitch;
    ULONGLONG Bytes;
    ULONG PlaneFormat;
    BOOLEAN Mpo3;                       // BD-307: plane 0 of the MPO3 DDI, retired by PresentId (mpo3_track.h)
    ULONGLONG PresentId;
    BOOLEAN EffectiveImmediate;         // BD-223: FALSE when address-only guard demoted FlipImmediate to VSync
} BC250_WDDM_FLIP;

// E5's node (section 7.2, E5 step 3): the node of the first context that the flip call carries, when it is a context
// of this driver, else node 0 (the 3D node). dxgkrnl passes the context handles this driver returned from CreateContext.
static UINT WddmFlipNode(_In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args)
{
    const BC250_WDDM_OBJECT* context =
        Args->ContextCount > 0 ? WddmObject(Args->Context[0], BC250_WDDM_MAGIC_CONTEXT) : NULL;
    return context != NULL && context->NodeOrdinal < BC250_WDDM_NODE_COUNT_MAX ? context->NodeOrdinal : BC250_WDDM_NODE_3D;
}

// The surface that a flip asks the plane to read, and how the plane would read it.
typedef struct _BC250_FLIP_SURFACE {
    const BC250_SCALER_PLAN* Shape;     // source size and place on the screen, NULL for a full-size flip
    BC250_SCALER_PLAN Kept;             // the shape that the plane has, when Shape points here
    ULONG Width, Height;                // of the surface itself
    ULONG Pitch;
    ULONGLONG Bytes;
    ULONG PlaneFormat;
    BC250_WDDM_OBJECT* Scanout;         // the allocation that asked for scan-out, NULL for every other surface
} BC250_FLIP_SURFACE;

// The state of variable refresh that the frame time of a flip asks for, for ConnectorQueueVrrState.
typedef struct _BC250_FLIP_REFRESH {
    BOOLEAN Valid;
    unsigned State, FixedHz;
} BC250_FLIP_REFRESH;

// The request published as Desired (section 7.2): the address, the segment, the pitch, the bytes and the format.
static void WddmFlipPublish(_Inout_ BC250_SOURCE_SCANOUT* Source, _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args,
                            _In_ const BC250_FLIP_SURFACE* Surface, BOOLEAN Immediate)
{
    const LONGLONG prev = Source->PrimaryAddress.QuadPart;
    const LONGLONG next = Args->PrimaryAddress.QuadPart;
    const BOOLEAN owed = Source->DesiredOwed;

    // While a success is owed the earlier address stays, until the new request asks for that address again.
    if (Immediate || (owed && Source->PreviousPrimaryAddress.QuadPart == next))
        Source->PreviousPrimaryAddress.QuadPart = 0;
    else if (!owed) Source->PreviousPrimaryAddress.QuadPart = (prev != 0 && prev != next) ? prev : 0;
    InterlockedExchange64(&Source->PrimaryAddress.QuadPart, next);
    Source->PrimarySegment = Args->PrimarySegment;
    Source->PrimaryPitch = Surface->Pitch;
    Source->PrimaryBytes = Surface->Bytes;
    Source->PrimaryPlaneFormat = Surface->PlaneFormat;
}

static void WddmLiftSoftwareBlank(_Inout_ BC250_DEVICE* Device)
{
    // Only DCN 2.01 lifts a commit blank on a software flip.
    if (Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) DcnCommitBlankLift(Device);
}

// The kernel-side witness of the OS's flip mode, counted for every call, admitted or refused: these flags describe the
// video present source's mode, not this allocation. The bitfields are read, never a mask: the trailing comments of
// DXGK_SETVIDPNSOURCEADDRESS_FLAGS repeat 0x10 twice and are shifted by a bit from FlipStereoPreferRight on, so a
// transcribed number would report a run that did enter independent flip as a run that never did.
static void WddmFlipCountFlags(_Inout_ BC250_WDDM* Wddm, _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args)
{
    if (Args->Flags.ModeChange) InterlockedIncrement(&Wddm->ScanoutFlipFlags[0]);
    if (Args->Flags.FlipImmediate) InterlockedIncrement(&Wddm->ScanoutFlipFlags[1]);
    if (Args->Flags.SharedPrimaryTransition) InterlockedIncrement(&Wddm->ScanoutFlipFlags[2]);
    if (Args->Flags.IndependentFlipExclusive) InterlockedIncrement(&Wddm->ScanoutFlipFlags[3]);
}

// The surface as far as the request gives it without its allocation. A NULL allocation keeps the properties of the
// plane (the DDI's rule), its shape among them. Before the first flip they are the firmware's, whose format is
// ARGB8888. The size is the source size of the shape, else the committed source mode's (modeset.c). The bytes follow
// the format's own size, never a literal 4.
static NTSTATUS WddmFlipKeptSurface(_In_ const BC250_WDDM_FLIP* Flip, _Out_ BC250_FLIP_SURFACE* Surface)
{
    BC250_DEVICE* device = Flip->Device;
    const BC250_SOURCE_SCANOUT* source = Flip->Source;
    const BC250_SCALER_PLAN* shape = Flip->Shape;
    const BC250_PLANE_ENCODING* plane;

    if (shape == NULL && Flip->Args->hAllocation == NULL && DcnPlaneShapeCurrent(device, &Surface->Kept)) shape = &Surface->Kept;
    Surface->Shape = shape;
    Surface->Width = shape ? shape->SourceWidth : DisplaySourceWidth(device);
    Surface->Height = shape ? shape->SourceHeight : DisplaySourceHeight(device);
    Surface->Pitch = source->PrimaryPitch ? source->PrimaryPitch :
        (device->RuntimePostValid ? device->RuntimePost.Pitch : device->Post.Pitch);
    Surface->Bytes = 0;
    Surface->PlaneFormat = source->PrimaryPlaneFormat ? source->PrimaryPlaneFormat : BC250_PLANE_FORMAT_ARGB8888;
    Surface->Scanout = NULL;
    plane = Bc250PlaneEncoding(Surface->PlaneFormat);
    if (!plane || !DcnLinearSurfaceBytes(Surface->Width, Surface->Height, Surface->Pitch, plane->BytesPerPixel,
                                         &Surface->Bytes))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

// The allocation as the admission rule reads it. A BC2A allocation has no LB7A description, so its scan-out words are
// the description; an LB7A one describes itself and left those words zero.
static void WddmFlipCandidate(_In_ const BC250_WDDM_OBJECT* Allocation, _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* Args,
                              _Out_ BC250_SCANOUT_CANDIDATE* Candidate)
{
    Candidate->UmdAlloc=Allocation->UmdAlloc?1:0;
    Candidate->ScanoutRequested=Allocation->ScanoutRequested?1:0;
    Candidate->Scannable=Allocation->Scannable?1:0;
    Candidate->Width=Allocation->UmdAlloc?Allocation->ScanoutWidth:Allocation->Allocation.Width;
    Candidate->Height=Allocation->UmdAlloc?Allocation->ScanoutHeight:Allocation->Allocation.Height;
    Candidate->Pitch=Allocation->UmdAlloc?Allocation->ScanoutPitch:Allocation->Allocation.Pitch;
    Candidate->Format=Allocation->UmdAlloc?Allocation->ScanoutFormat:Allocation->Allocation.Format;
    Candidate->Size=Allocation->UmdAlloc?Allocation->UmdBytes:Allocation->Allocation.Size;
    Candidate->Segment=Args->PrimarySegment;
    Candidate->Address=(ULONGLONG)Args->PrimaryAddress.QuadPart;
}

// The surface of a request that names an allocation. The rule lives in scanout_admit.h, is host-tested through each of
// its refusals, and is still followed by dcn.c's AddressAllowed, which holds the address itself against the firmware
// plane and the VRAM carve-out. dxgkrnl's own shared primary asks for no scan-out and is admitted by the same checks.
// A refusal publishes nothing: the plane keeps the surface it has.
static NTSTATUS WddmFlipAdmit(_Inout_ BC250_WDDM_FLIP* Flip, _Inout_ BC250_FLIP_SURFACE* Surface)
{
    BC250_DEVICE* device = Flip->Device;
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_WDDM_OBJECT* allocation = WddmObject(Flip->Args->hAllocation, BC250_WDDM_MAGIC_ALLOCATION);
    BC250_SCANOUT_CANDIDATE candidate;
    int admit;

    RtlZeroMemory(&candidate, sizeof(candidate));
    if (allocation) WddmFlipCandidate(allocation, Flip->Args, &candidate);
    // The predicate holds the candidate's 4 KiB alignment against the card address, which is what this DDI carries; the
    // plane is given the translated physical one (dcn_translate.c). Page alignment survives that subtraction only while
    // both bases are page-aligned themselves, so the invariant is checked here.
    if (candidate.ScanoutRequested && !wddm->ScanoutAdmitGate)
        admit = BC250_SCANOUT_GATED;        // the operator's switch: no scan-out of an application surface in this start
    else if (candidate.ScanoutRequested && ((device->VramMcBase | (ULONGLONG)device->VramPhysical.QuadPart) & 0xFFFull))
        admit = BC250_SCANOUT_ALIGNMENT;
    else
        admit = Bc250ScanoutAdmit(allocation ? &candidate : NULL, Surface->Width, Surface->Height,
                                  BC250_WDDM_SEGMENT_VRAM, &Surface->Pitch, &Surface->Bytes);
    InterlockedIncrement(&wddm->ScanoutAdmits[admit]);
    if (candidate.ScanoutRequested) InterlockedIncrement(&wddm->ScanoutRequests);
    if (admit != BC250_SCANOUT_ADMIT_OK) {
        // The line is logged after L, with a budget of its own (a refusal recurs for the life of the swap chain).
        if (candidate.ScanoutRequested) { Flip->LogRefusal = TRUE; Flip->Admit = admit; Flip->Candidate = candidate; }
        return STATUS_INVALID_PARAMETER;
    }
    if (candidate.ScanoutRequested) Surface->Scanout = allocation;
    // Admission guarantees a plane encoding of the row's own size (scanout_admit.h).
    Surface->PlaneFormat = Bc250PlaneFormatOf(candidate.Format);
    return STATUS_SUCCESS;
}

// A panel that keeps the firmware's mode (DCN 3.1.4 with the flip gate closed): no write to the display unit. The
// primary is published for the software VSync timer, which reports it.
static NTSTATUS WddmFlipInherited(_Inout_ BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface, NTSTATUS Status,
                                  ULONG Generation)
{
    BC250_DEVICE* device = Flip->Device;
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_SOURCE_SCANOUT* source = Flip->Source;

    if (Flip->Shape != NULL) return STATUS_NOT_SUPPORTED;
    if (!NT_SUCCESS(Status)) return Status;
    // The generation is odd while the primary is published here too: no way out between the two exchanges.
    InterlockedExchange(&source->PrimarySequence, (LONG)(Generation + 1u));
    device->PendingVrrVTotalMin = 0u;
    device->PendingVrrVTotalMax = 0u;
    WddmFlipPublish(source, Flip->Args, Surface, Flip->EffectiveImmediate);
    source->PrimaryNeedsRestore = FALSE;
    source->DesiredOwed = Flip->EffectiveImmediate ? FALSE : TRUE;
    InterlockedIncrement(&wddm->Flips);
    InterlockedExchange64(&source->ScanoutObject, 0);
    InterlockedExchange(&source->PrimarySequence, (LONG)(Generation + 2u));
    return STATUS_SUCCESS;
}

// The edge of flip_state.h that this request takes.
static ULONG WddmFlipDecide(_In_ const BC250_WDDM_FLIP* Flip, NTSTATUS Status, ULONG Generation)
{
    BC250_DEVICE* device = Flip->Device;
    BC250_WDDM* wddm = Flip->Wddm;
    const BC250_SOURCE_SCANOUT* source = Flip->Source;
    const BOOLEAN immediate = Flip->EffectiveImmediate;
    BC250_FLIP_FACTS facts;
    ULONG edge;

    RtlZeroMemory(&facts, sizeof(facts));
    (void)WddmWriterRecoveryLocked(device);
    facts.Faulting = wddm->Faulting != 0 ? 1u : 0u;
    facts.GenerationOdd = Generation & 1u;
    facts.WriterActive = source->WriterActive ? 1u : 0u;
    facts.Admitted = NT_SUCCESS(Status) ? 1u : 0u;
    // With the flip gate closed (EnableVidPnFlip) no request reaches the plane, so none is immediate for it.
    facts.Immediate = immediate && device->VidPnFlipEnabled ? 1u : 0u;
    facts.Resumed = source->WriterResumed ? 1u : 0u;
    // A readback only where a rule uses it: an immediate request during a writer (W-i).
    if (facts.WriterActive && facts.Immediate) facts.Drained = DcnHubpDrained(device) == 1 ? 1u : 0u;
    edge = Bc250FlipEdge(&facts);
    InterlockedIncrement(&wddm->FlipEdges[edge]);
    return edge;
}

// Whether the request changes what the plane shows. The format is part of it: the same address in another format is a
// change, and so is the same address in another pipe shape.
static BOOLEAN WddmFlipChanges(_In_ const BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface)
{
    BC250_DEVICE* device = Flip->Device;
    const BC250_SOURCE_SCANOUT* source = Flip->Source;

    return source->PrimaryNeedsRestore || source->PrimaryAddress.QuadPart != Flip->Args->PrimaryAddress.QuadPart ||
           Surface->Pitch != source->PrimaryPitch ||
           Surface->PlaneFormat != source->PrimaryPlaneFormat ||
           InterlockedCompareExchange(&device->CommitBlankPending, 0, 0) != 0 ||
           !DcnPlaneShapeIs(device, Surface->Shape);
}

// A refusal cannot report completion: an immediate SUCCESS retires the OS primary. The exclusive queue assertion of the
// OS is a risk of its error path (facts M904), not permission to acknowledge a request that was not carried out.
static NTSTATUS WddmFlipRefuse(_In_ const BC250_WDDM_FLIP* Flip, NTSTATUS Status)
{
    BC250_WDDM* wddm = Flip->Wddm;

    if (Flip->Args->Flags.IndependentFlipExclusive)
        InterlockedIncrement(Flip->EffectiveImmediate ? &wddm->ExclusiveRefused : &wddm->ExclusiveFailed);
    return Status;
}

// A request while a writer owns the pipe. A safe bridge does not implement the requested flip, so neither an immediate
// nor a next-VSync presentation is promised: the refusal keeps the ownership with the OS and is ordinary contention,
// not E5. With the flip gate closed the request goes to Desired, which the software timer reports.
static NTSTATUS WddmFlipDuringWriter(_In_ const BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface, ULONG Edge,
                                     ULONG Generation, BOOLEAN Changed)
{
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_SOURCE_SCANOUT* source = Flip->Source;

    if (Flip->Device->VidPnFlipEnabled) {
        InterlockedIncrement(&wddm->WriterBusy);
        if (source->WriterKind < BC250_WRITER_KINDS) InterlockedIncrement(&wddm->WriterBusyByKind[source->WriterKind]);
        return STATUS_DEVICE_BUSY;
    }
    InterlockedExchange64(&source->ScanoutObject, (LONG64)(Surface->Scanout ? Surface->Scanout->Serial : 0ull));
    WddmFlipPublish(source, Flip->Args, Surface, Flip->EffectiveImmediate);
    source->PrimaryNeedsRestore = TRUE;
    source->WriterDeposit = TRUE;
    source->DepositSequence++;
    source->DesiredOwed = Flip->EffectiveImmediate ? FALSE : TRUE;
    if (Changed) InterlockedIncrement(&wddm->Flips);
    if (Edge == BC250_FLIP_EDGE_DEPOSIT_UNPROVEN) WddmWuRecord(wddm, source, Flip->Args, Generation);
    return STATUS_SUCCESS;
}

// The variable refresh of a flip, on edge E only (no writer, under L), so that it never crosses a
// WddmPrimaryExclusiveBegin or ClearDeviceVrrState. TRUE when OTG_V_TOTAL_MIN or MAX moves: that is a hardware change,
// so a flip to the same address still programs the OPTC and tells the connector worker.
static BOOLEAN WddmFlipRefresh(_In_ const BC250_WDDM_FLIP* Flip, _Out_ BC250_FLIP_REFRESH* Refresh)
{
    BC250_DEVICE* device = Flip->Device;
    uint32_t low = 0u, high = 0u;

    Refresh->Valid = FALSE;
    Refresh->State = BC250_VRR_STATE_INACTIVE;
    Refresh->FixedHz = 0u;
    device->PendingVrrVTotalMin = 0u;
    device->PendingVrrVTotalMax = 0u;
    if (!device->VidPnFlipEnabled || !Bc250DcnCapsVrr(device->DcnCaps) ||
        InterlockedCompareExchange(&device->CommittedVrrActive, 0, 0) == 0 ||
        !Bc250VrrComputeVTotalForDuration(&device->CommittedVrrRange, &device->CommittedVrrTiming, Flip->Args->Duration,
                                          &low, &high, &Refresh->State, &Refresh->FixedHz))
        return FALSE;
    Refresh->Valid = TRUE;
    if ((LONG)low == InterlockedCompareExchange(&device->LastProgrammedVTotalMin, 0, 0) &&
        (LONG)high == InterlockedCompareExchange(&device->LastProgrammedVTotalMax, 0, 0))
        return FALSE;
    device->PendingVrrVTotalMin = low;
    device->PendingVrrVTotalMax = high;
    return TRUE;
}

// The plane has the request: SUCCESS, or U (E3 without P'), which is E5 (section 7.2; facts M903: P' held in the call
// for every immediate flip measured, the vertical blank included). Desired is the request in both cases, because the
// hardware has it.
static NTSTATUS WddmFlipProgrammed(_Inout_ BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface, ULONG Generation,
                                   BOOLEAN Changed, ULONG Result, ULONGLONG Physical)
{
    BC250_DEVICE* device = Flip->Device;
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_SOURCE_SCANOUT* source = Flip->Source;
    const DXGKARG_SETVIDPNSOURCEADDRESS* args = Flip->Args;
    const BOOLEAN immediate = Flip->EffectiveImmediate;

    if (!Changed) InterlockedIncrement(&wddm->ImmediatePromotions);
    if (Surface->PlaneFormat < BC250_PLANE_FORMATS)
        InterlockedIncrement(&wddm->ScanoutFlipsByFormat[Surface->PlaneFormat]);
    WddmFlipPublish(source, args, Surface, immediate);
    source->PrimaryNeedsRestore = FALSE;
    InterlockedExchange(&source->PrimaryProgrammedSequence, (LONG)(Generation + 2u));
    if (Changed) InterlockedIncrement(&wddm->Flips);
    if (Changed && Surface->Scanout != NULL)
    {
        // Only a flip the hardware was written with counts as a scan-out flip, and its line gives the address the
        // plane was given, so that the display side of an ETW capture can be matched to this allocation.
        InterlockedIncrement(&wddm->ScanoutFlips);
        Flip->LogScanout = TRUE;
        Flip->Physical = Physical;
        Flip->Pitch = Surface->Pitch;
        Flip->Bytes = Surface->Bytes;
        Flip->PlaneFormat = Surface->PlaneFormat;
    }
    if (Result == BC250_FLIP_RESULT_UNPROVEN)
    {
        WddmFlipFault(device, wddm, BC250_FLIP_FAULT_UNPROVEN, WddmFlipNode(args));
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    DcnCommitBlankLift(device);
    source->DesiredOwed = immediate ? FALSE : TRUE;
    return STATUS_SUCCESS;
}

// E2 and E3: the plane is written. An immediate request for the address already published but still pending after a
// next-VSync request for it is programmed again with the immediate type (same-address promotion).
static NTSTATUS WddmFlipProgram(_Inout_ BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface,
                                _In_ const BC250_FLIP_REFRESH* Refresh, ULONG Generation, BOOLEAN Changed)
{
    BC250_DEVICE* device = Flip->Device;
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_SOURCE_SCANOUT* source = Flip->Source;
    const DXGKARG_SETVIDPNSOURCEADDRESS* args = Flip->Args;
    const LONGLONG address = args->PrimaryAddress.QuadPart;
    const BOOLEAN immediate = Flip->EffectiveImmediate;
    // The teardown record is taken before the plane is programmed, not after: a record published after the write would
    // leave a window in which DestroyAllocation frees a buffer the plane reads, with no way back on a part with no GPU
    // reset (facts M53). A record taken for a buffer the plane has not reached yet only restores the firmware surface
    // early, which the next flip undoes.
    const LONG64 record = (LONG64)(Surface->Scanout ? Surface->Scanout->Serial : 0ull);
    const LONG64 previous = InterlockedExchange64(&source->ScanoutObject, record);
    LONGLONG programStart;
    BOOLEAN wrote = FALSE;
    ULONG proof = 0, result, outcome = 0;
    ULONGLONG physical = 0;
    NTSTATUS status;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // Lab flavour (WddmWitness): the flip event cleared before the programming and outside the observation's
    // bound, so that an event read after the decision is this flip's.
    BC250_DCN_WITNESS_ARM witnessArm;
    DcnWitnessArm(device, immediate, &witnessArm);
#endif
    // Only the effective immediate flip needs the observation interval.
    programStart = immediate ? KeQueryPerformanceCounter(NULL).QuadPart : 0;
    status = DcnFlipSourceAddressShaped(device, (ULONGLONG)address, Surface->Pitch, Surface->PlaneFormat, Surface->Bytes,
                                        immediate, Surface->Shape, &physical, &wrote);
    if (NT_SUCCESS(status) && device->PendingVrrVTotalMin != 0u)
    {
        InterlockedExchange(&device->LastProgrammedVTotalMin, (LONG)device->PendingVrrVTotalMin);
        InterlockedExchange(&device->LastProgrammedVTotalMax, (LONG)device->PendingVrrVTotalMax);
    }
    device->PendingVrrVTotalMin = 0u;
    device->PendingVrrVTotalMax = 0u;
    if (NT_SUCCESS(status) && Refresh->Valid) ConnectorQueueVrrState(device, Refresh->State, Refresh->FixedHz);
    if (wrote && NT_SUCCESS(status) && immediate)
    {
        const LONGLONG programEnd = KeQueryPerformanceCounter(NULL).QuadPart;
        outcome = DcnImmediateObserve(device, (ULONGLONG)address, physical, programStart, programEnd,
                                      &source->PrimarySequence, Generation + 1u, args->Flags.Value);
        proof = (outcome == BC250_DCN_IMMEDIATE_DONE || outcome == BC250_DCN_IMMEDIATE_DONE_LATE) ? 1u : 0u;
    }
    result = Bc250FlipResult(wrote ? 1u : 0u, NT_SUCCESS(status) ? 1u : 0u, immediate ? 1u : 0u, proof);
    InterlockedIncrement(&wddm->FlipResults[result]);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // Lab flavour: the witnesses, after the decision and never before it.
    if (wrote && NT_SUCCESS(status) && immediate)
        WddmWitness(device, wddm, &witnessArm, args, physical, Generation + 1u, outcome, result);
#endif
    if (result == BC250_FLIP_RESULT_REFUSED)
    {
        // Nothing written: A after the fact (DcnFlipSourceAddress's own checks). The record goes back to the object
        // the previous flip left there, unless a destroy took it away meanwhile.
        InterlockedCompareExchange64(&source->ScanoutObject, previous, record);
        return WddmFlipRefuse(Flip, status);
    }
    if (result == BC250_FLIP_RESULT_FAULT_PROGRAM)
    {
        // The write sequence ran and failed: unknown, never proof that nothing was written. E5; the record keeps
        // the new object, which the plane may now read.
        WddmFlipFault(device, wddm, BC250_FLIP_FAULT_PROGRAM, WddmFlipNode(args));
        return STATUS_DEVICE_HARDWARE_ERROR;
    }
    return WddmFlipProgrammed(Flip, Surface, Generation, Changed, result, physical);
}

// Edge E with the flip gate closed (EnableVidPnFlip): publish only. The software timer reports Desired.
static NTSTATUS WddmFlipSoftware(_In_ const BC250_WDDM_FLIP* Flip, _In_ const BC250_FLIP_SURFACE* Surface, BOOLEAN Changed)
{
    BC250_WDDM* wddm = Flip->Wddm;
    BC250_SOURCE_SCANOUT* source = Flip->Source;

    WddmFlipPublish(source, Flip->Args, Surface, Flip->EffectiveImmediate);
    source->PrimaryNeedsRestore = FALSE;
    source->DesiredOwed = Flip->EffectiveImmediate ? FALSE : TRUE;
    WddmLiftSoftwareBlank(Flip->Device);
    if (Changed) { InterlockedIncrement(&wddm->Flips); InterlockedExchange64(&source->ScanoutObject, 0); }
    return STATUS_SUCCESS;
}

// The flip transaction, inside L: at DIRQL from dxgmms2's own synchronized call, or inside the low entry's section.
// The edges of flip_state.h in their order: F0 FAULTING, F1 overlap, A admission, W a writer (deposit), E program.
// Args->Duration is the frame time of the flip: from the MPO3 entry after the rule of Bc250VrrFlipFrameTime.
static BOOLEAN WddmFlipTransaction(_In_ PVOID Context)
{
    BC250_WDDM_FLIP* flip = (BC250_WDDM_FLIP*)Context;
    BC250_DEVICE* device = flip->Device;
    BC250_WDDM* wddm = flip->Wddm;
    BC250_SOURCE_SCANOUT* source = flip->Source;
    const DXGKARG_SETVIDPNSOURCEADDRESS* args = flip->Args;
    const ULONG generation = (ULONG)source->PrimarySequence;
    const LONGLONG address = args->PrimaryAddress.QuadPart;
    BC250_FLIP_SURFACE surface;
    BC250_FLIP_REFRESH refresh;
    BOOLEAN changed;
    ULONG edge;
    NTSTATUS status;

    // The one place of the effective flip type for every step below: the request here, the guard before edge E can lower it.
    flip->EffectiveImmediate = args->Flags.FlipImmediate ? TRUE : FALSE;
    WddmFlipCountFlags(wddm, args);
    status = WddmFlipKeptSurface(flip, &surface);
    if (device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4 && !device->VidPnFlipEnabled)
    {
        flip->Result = WddmFlipInherited(flip, &surface, status, generation);
        return TRUE;
    }
    if (args->hAllocation) status = WddmFlipAdmit(flip, &surface);
    // A shape of the multiplane-overlay DDI needs its allocation and the flip path; the deposit of a closed flip gate
    // has no pipe to shape.
    if (flip->Shape && (args->hAllocation == NULL || !device->VidPnFlipEnabled)) status = STATUS_NOT_SUPPORTED;

    edge = WddmFlipDecide(flip, status, generation);
    changed = WddmFlipChanges(flip, &surface);
    switch (edge)
    {
    case BC250_FLIP_EDGE_FAULTING:
        // F0: nothing is programmed. The OS keeps the previous primary referenced (facts M904) and recovers.
        flip->Result = STATUS_DEVICE_HARDWARE_ERROR;
        return TRUE;
    case BC250_FLIP_EDGE_OVERLAP:
        WddmFlipFault(device, wddm, BC250_FLIP_FAULT_OVERLAP, WddmFlipNode(args));
        flip->Result = STATUS_DEVICE_HARDWARE_ERROR;
        return TRUE;
    case BC250_FLIP_EDGE_REFUSED:
        flip->Result = WddmFlipRefuse(flip, status);
        return TRUE;
    case BC250_FLIP_EDGE_DEPOSIT_VSYNC:
    case BC250_FLIP_EDGE_DEPOSIT_DRAINED:
    case BC250_FLIP_EDGE_DEPOSIT_UNPROVEN:
        flip->Result = WddmFlipDuringWriter(flip, &surface, edge, generation, changed);
        return TRUE;
    default:
        break;
    }

    if (WddmFlipRefresh(flip, &refresh)) changed = TRUE;
    // The rule of SupportMultiPlaneOverlayImmediateFlip: on edge E an immediate flip is safe only when the hardware
    // plane already matches (shape, requestor/display plan, pitch, format via the single shared DcnFlipIsAddressOnly
    // predicate) and no restore is pending (retained D3/D0 resume or writer bridge). When the hardware flip gate is
    // closed no register write or DcnImmediateObserve occurs, so software-only reporting keeps the request.
    if (flip->EffectiveImmediate && device->VidPnFlipEnabled &&
        (source->PrimaryNeedsRestore || !DcnFlipIsAddressOnly(device, surface.Shape, surface.Pitch, surface.PlaneFormat)))
        flip->EffectiveImmediate = FALSE;

    // E: no writer, an even generation. The generation is odd while this transaction runs, so that the vblank DPC's
    // lock-free reads (WddmReadCompletedPrimary) never cross it.
    InterlockedExchange(&source->PrimarySequence, (LONG)(generation + 1u));
    if (!device->VidPnFlipEnabled)
        flip->Result = WddmFlipSoftware(flip, &surface, changed);
    else if (changed || (flip->EffectiveImmediate && DcnFlipPending(device, (ULONGLONG)address)))
        flip->Result = WddmFlipProgram(flip, &surface, &refresh, generation, changed);
    else
    {
        // The address is published already. A next-VSync request waits for the report that carries it; an immediate
        // one is complete by the stricter vblank test (DcnFlipPending: the pending bit clear and EARLIEST_INUSE on it).
        if (refresh.Valid) ConnectorQueueVrrState(device, refresh.State, refresh.FixedHz);
        if (flip->EffectiveImmediate || !source->DesiredOwed) source->PreviousPrimaryAddress.QuadPart = 0;
        source->DesiredOwed = flip->EffectiveImmediate ? FALSE : TRUE;
        flip->Result = STATUS_SUCCESS;
    }
    InterlockedExchange(&source->PrimarySequence, (LONG)(generation + 2u));
    return TRUE;
}

// The transaction and its time inside L, the programming, the observation and E5 included: what the high entry spends
// at the device's IRQL (FlipLockedMaxUs, in the summary). Only code inside L writes the maximum.
static BOOLEAN WddmFlipLocked(_In_ PVOID Context)
{
    BC250_WDDM_FLIP* flip = (BC250_WDDM_FLIP*)Context;
    const LONGLONG frequency = flip->Device->DcnQpcFrequency;
    const LONGLONG start = KeQueryPerformanceCounter(NULL).QuadPart;
    LONGLONG us;

    (void)WddmFlipTransaction(Context);
    // BD-307: an accepted flip sets how its VSync reports retire it. An MPO3 flip is retired by PresentId, from the
    // address it published; any other flip ends the MPO3 mode. A refused flip changes neither.
    if (NT_SUCCESS(flip->Result))
    {
        if (flip->Mpo3)
            Bc250Mpo3Flipped(&flip->Source->Mpo3, flip->Source->PrimaryAddress.QuadPart, flip->PresentId,
                             flip->EffectiveImmediate ? 1u : 0u);
        else
            Bc250Mpo3Legacy(&flip->Source->Mpo3);
    }
    else
        flip->EffectiveImmediate = FALSE;  // The entry reports the type of an accepted flip only.
    us = KeQueryPerformanceCounter(NULL).QuadPart - start;
    if (frequency > 0 && us > 0)
    {
        us = us * 1000000 / frequency;
        if (us > 0x7FFFFFFF) us = 0x7FFFFFFF;
        if ((LONG)us > flip->Wddm->FlipLockedMaxUs) flip->Wddm->FlipLockedMaxUs = (LONG)us;
    }
    return TRUE;
}

// The two entries of a flip (below), for SetVidPnSourceAddress and, with Shape, for the plane 0 of
// SetVidPnSourceAddressWithMultiPlaneOverlay2 (BD-223). Mpo3 with its PresentId: plane 0 of
// SetVidPnSourceAddressWithMultiPlaneOverlay3 (BD-307). EffectiveImmediate, when non-NULL, reports whether
// the flip remained immediate after the address-only guard (FALSE when demoted to next-VSync or refused).
static NTSTATUS WddmFlipEntryEx(_In_ const HANDLE hAdapter,
                                _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* pSetVidPnSourceAddress,
                                _In_opt_ const BC250_SCALER_PLAN* Shape, BOOLEAN Mpo3, ULONGLONG PresentId,
                                _Out_opt_ BOOLEAN* EffectiveImmediate)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    // This is the one DDI in the table whose ceiling is above DISPATCH_LEVEL: d3dkmddi.h annotates it
    // _IRQL_requires_max_(PROFILE_LEVEL - 1), and a driver with FlipOnVSyncMmIo gets its flips "at device interrupt
    // request level (DIRQL)" (d3dkmddi.md:12801). Two entries (section 7.2): above DISPATCH_LEVEL dxgmms2 already holds
    // L (facts M904), and the transaction runs directly; at or below it, the same transaction runs inside one
    // DxgkCbSynchronizeExecution section. Log lines and WddmVSyncArm come after the transaction, for the low entry only:
    // GuardLog drops a line above DISPATCH_LEVEL, and WddmVSyncArm takes a spin lock.
    const BOOLEAN high = (KeGetCurrentIrql() > DISPATCH_LEVEL);
    BC250_SOURCE_SCANOUT* source;
    BC250_WDDM_FLIP flip;

    if (EffectiveImmediate != NULL) *EffectiveImmediate = FALSE;
    if (device == NULL || pSetVidPnSourceAddress == NULL) return STATUS_INVALID_PARAMETER;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_INVALID_PARAMETER;
    source = WddmSource(wddm, pSetVidPnSourceAddress->VidPnSourceId);
    if (source == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&flip, sizeof(flip));
    flip.Device = device;
    flip.Wddm = wddm;
    flip.Source = source;
    flip.Args = pSetVidPnSourceAddress;
    flip.Shape = Shape;
    flip.Mpo3 = Mpo3;
    flip.PresentId = PresentId;
    if (high)
    {
        (void)WddmFirstCalls(wddm, WddmDdiSetVidPnSourceAddress);  // the count only: FALSE above DISPATCH_LEVEL
        InterlockedIncrement(&wddm->FlipsAboveDispatch);
        (void)WddmFlipLocked(&flip);
        if (EffectiveImmediate != NULL) *EffectiveImmediate = flip.EffectiveImmediate;
        return flip.Result;
    }
    {
        // A failed section ran nothing: nothing is published or programmed, and the request fails like a refusal.
        const NTSTATUS section = WddmSection(device, WddmFlipLocked, &flip);
        if (!NT_SUCCESS(section)) { InterlockedIncrement(&wddm->LowSyncFailed); return section; }
    }
    if (EffectiveImmediate != NULL) *EffectiveImmediate = flip.EffectiveImmediate;
    // The refusal line is deliberately left as it is: its worst case is already baselined over the guard-log
    // line's width (BD-070), and the flags of a refused flip are in the summary. BD-170 folded the logging of
    // this DDI into the flip state machine and left this sentence behind with the block it explained.
    if (flip.LogRefusal && Bc250LogFirst(InterlockedIncrement(&wddm->ScanoutNotes), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: scan-out refused: %s (%lux%lu pitch %lu format %lu segment %lu address 0x%llX)",
                 Bc250ScanoutStatusText(flip.Admit),flip.Candidate.Width,flip.Candidate.Height,flip.Candidate.Pitch,
                 flip.Candidate.Format,flip.Candidate.Segment,flip.Candidate.Address);
    // The raw Flags word rides along on the scan-out flip line: it is the one place a reader can see which bits the
    // OS set on a flip this driver programmed, without trusting the shifted trailing comments in d3dkmddi.h.
    if (flip.LogScanout && Bc250LogFirst(InterlockedIncrement(&wddm->ScanoutNotes), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: scan-out flip: card 0x%llX physical 0x%llX pitch %lu bytes %llu flags 0x%08X fmt %lu",
                 (ULONGLONG)pSetVidPnSourceAddress->PrimaryAddress.QuadPart,flip.Physical,flip.Pitch,flip.Bytes,
                 pSetVidPnSourceAddress->Flags.Value,flip.PlaneFormat);
    if (WddmFirstCalls(wddm, WddmDdiSetVidPnSourceAddress))
        GuardLog("wddm: SetVidPnSourceAddress segment %u address 0x%llX flags 0x%08X (firmware framebuffer 0x%llX) -> 0x%08X",
                 pSetVidPnSourceAddress->PrimarySegment, (ULONGLONG)pSetVidPnSourceAddress->PrimaryAddress.QuadPart,
                 pSetVidPnSourceAddress->Flags.Value, (ULONGLONG)device->Post.PhysicAddress.QuadPart,
                 (ULONG)flip.Result);
    WddmVSyncArm(device, TRUE);         // a flip has been queued: something must retire it
    return flip.Result;
}

static NTSTATUS WddmFlipEntry(_In_ const HANDLE hAdapter,
                              _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* pSetVidPnSourceAddress,
                              _In_opt_ const BC250_SCALER_PLAN* Shape, BOOLEAN Mpo3, ULONGLONG PresentId)
{
    return WddmFlipEntryEx(hAdapter, pSetVidPnSourceAddress, Shape, Mpo3, PresentId, NULL);
}

static DXGKDDI_SETVIDPNSOURCEADDRESS Bc250WddmSetVidPnSourceAddress;
static NTSTATUS Bc250WddmSetVidPnSourceAddress(_In_ const HANDLE hAdapter,
                                               _In_ const DXGKARG_SETVIDPNSOURCEADDRESS* pSetVidPnSourceAddress)
{
    // The contract of an adapter with overlay planes: this DDI disables every plane but the primary, and the primary
    // keeps the shape of its last flip when the allocation is NULL (WddmFlipTransaction). This adapter has plane 0
    // only.
    return WddmFlipEntry(hAdapter, pSetVidPnSourceAddress, NULL, FALSE, 0);
}

// ---- BD-307: plane 0 of the WDDM 2.1 MPO3 DDIs -----------------------------------------------------------------------
//
// From WDDMVersion 2.1 the graphics kernel sends flips of plane 0 through SetVidPnSourceAddressWithMultiPlaneOverlay3,
// also to an adapter whose DRIVERCAPS has no multiplane overlay: the disable-planes flip of CddDisable came that way to
// the 2.9 image of 2026-11-05, through the NULL member, and stopped the system (0x139/0xA, guard_icall_bugcheck under
// ADAPTER_DISPLAY::DdiSetVidPnSourceAddressWithMultiPlaneOverlay). The three members are filled at every level that has
// them (WddmBuildTable). This adapter has plane 0 only, the plane that SetVidPnSourceAddress programs:
//  - Check3 approves the full-size plane 0 and nothing else (mpo3_track.h Bc250Mpo3PlaneVerdict), with an allocation
//    that the scan-out rule admits and the flip gate open. DWM composes every other configuration. Every answer is
//    counted by verdict, and the first BC250_WDDM_MPO3_LOG_CALLS are logged with the request. In the lab flavour,
//    with LabScaledPlane bit 0 (BD-223, Part S), a plane 0 that only its rectangles keep from that rule goes to the
//    scaled-plane rule of dcn_plane.c and the DML step (WddmMpo3CheckScaled), the rule of CheckMultiPlaneOverlaySupport2.
//  - The flip maps an enabled plane 0 onto the transaction of SetVidPnSourceAddress (WddmFlipEntry). A disabled plane 0
//    or no plane at all changes no surface: the request is complete on the return of the DDI, and its PresentId is
//    reported when the plane shows the surface it already has (Bc250Mpo3Kept). The VSync report of the mode is
//    WddmMpo3Notify.
//  - PostMultiPlaneOverlayPresent is called only for a plane whose PostPresentNeeded this driver set, and it sets none.
#define BC250_WDDM_MPO3_LOG_CALLS 32

typedef struct _BC250_WDDM_MPO3_KEEP {
    BC250_DEVICE* Device;
    BC250_WDDM* Wddm;
    BC250_SOURCE_SCANOUT* Source;
    BOOLEAN Plane;                      // FALSE: PlaneCount 0, no PresentId to report
    ULONGLONG PresentId;
    UINT Duration;
    NTSTATUS Status;
} BC250_WDDM_MPO3_KEEP;

static BOOLEAN WddmMpo3KeepLocked(_In_ PVOID Context)
{
    BC250_WDDM_MPO3_KEEP* keep = (BC250_WDDM_MPO3_KEEP*)Context;
    BC250_DEVICE* device = keep->Device;
    BC250_SOURCE_SCANOUT* source = keep->Source;
    if (source->WriterActive) {
        InterlockedIncrement(&keep->Wddm->WriterBusy);
        keep->Status = STATUS_RETRY;
        return TRUE;
    }
    if (keep->Plane) Bc250Mpo3Kept(&source->Mpo3, keep->PresentId);
    else Bc250Mpo3Enter(&source->Mpo3);
    if (device != NULL && device->VidPnFlipEnabled &&
        Bc250DcnCapsVrr(device->DcnCaps) &&
        InterlockedCompareExchange(&device->CommittedVrrActive, 0, 0) != 0)
    {
        ULONG vrrState = BC250_VRR_STATE_INACTIVE, vrrFixedHz = 0u;
        uint32_t vrrMin = 0u, vrrMax = 0u;
        if (Bc250VrrComputeVTotalForDuration(&device->CommittedVrrRange, &device->CommittedVrrTiming,
                                             keep->Duration, &vrrMin, &vrrMax,
                                             (unsigned*)&vrrState, (unsigned*)&vrrFixedHz))
        {
            BOOLEAN ok = TRUE;
            if ((LONG)vrrMin != InterlockedCompareExchange(&device->LastProgrammedVTotalMin, 0, 0) ||
                (LONG)vrrMax != InterlockedCompareExchange(&device->LastProgrammedVTotalMax, 0, 0))
            {
                if (NT_SUCCESS(DcnUpdateVrrDrr(device, vrrMin, vrrMax))) {
                    InterlockedExchange(&device->LastProgrammedVTotalMin, (LONG)vrrMin);
                    InterlockedExchange(&device->LastProgrammedVTotalMax, (LONG)vrrMax);
                } else {
                    ok = FALSE;
                }
            }
            if (ok) ConnectorQueueVrrState(device, vrrState, vrrFixedHz);
        }
    }
    keep->Status = STATUS_SUCCESS;
    return TRUE;
}

// A request with no new surface, inside L like every write of the tracker. Above DISPATCH_LEVEL the call is dxgmms2's
// synchronized one (the ...MultiPlaneOverlayAtISR frame of the 0x139 stack, the same path as the high entry of the
// flip, facts M904), so L is held and the routine runs directly; at or below it, inside one section.
static NTSTATUS WddmMpo3Keep(_In_ BC250_DEVICE* Device, _In_ BC250_WDDM* Wddm, _Inout_ BC250_SOURCE_SCANOUT* Source,
                             BOOLEAN Plane, ULONGLONG PresentId, UINT Duration)
{
    BC250_WDDM_MPO3_KEEP keep;
    NTSTATUS section;

    keep.Device = Device;
    keep.Wddm = Wddm;
    keep.Source = Source;
    keep.Plane = Plane;
    keep.PresentId = PresentId;
    keep.Duration = Duration;
    keep.Status = STATUS_SUCCESS;
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        (void)WddmMpo3KeepLocked(&keep);
        if (keep.Status == STATUS_RETRY) InterlockedIncrement(&Wddm->Mpo3Retries);
        return keep.Status;
    }
    section = WddmSection(Device, WddmMpo3KeepLocked, &keep);
    if (!NT_SUCCESS(section)) { InterlockedIncrement(&Wddm->LowSyncFailed); return section; }
    if (keep.Status == STATUS_RETRY) InterlockedIncrement(&Wddm->Mpo3Retries);
    return keep.Status;
}

static void WddmMpo3Rect(_In_ const RECT* From, _Out_ BC250_MPO3_RECT* To)
{
    To->Left = From->left;
    To->Top = From->top;
    To->Right = From->right;
    To->Bottom = From->bottom;
}

// The facts of one plane for Bc250Mpo3PlaneVerdict, against the committed source mode. Post is the post-composition
// of SourceId, NULL for none.
static void WddmMpo3PlaneOf(_In_ BC250_DEVICE* Device, UINT PlaneCount, UINT SourceId, UINT LayerIndex,
                            _In_ const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3* A,
                            _In_opt_ const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* Post, _Out_ BC250_MPO3_PLANE* P)
{
    const BC250_WDDM* wddm = WddmOf(Device);

    RtlZeroMemory(P, sizeof(*P));
    P->PlaneCount = PlaneCount;
    P->SourceId = SourceId;
    P->SourceCount = wddm != NULL ? WddmActiveSources(wddm) : 0u;
    P->LayerIndex = LayerIndex;
    WddmMpo3Rect(&A->SrcRect, &P->Src);
    WddmMpo3Rect(&A->DstRect, &P->Dst);
    WddmMpo3Rect(&A->ClipRect, &P->Clip);
    P->Rotation = (unsigned)A->Rotation;
    P->Flags = A->Flags.Value;
    P->AlphaBlend = A->Blend.AlphaBlend ? 1u : 0u;
    P->ColorSpace = (unsigned)A->ColorSpaceType;
    if (Post != NULL) {
        P->PostPresent = 1u;
        P->PostFlags = Post->Flags.Value;
        P->PostRotation = (unsigned)Post->Rotation;
        WddmMpo3Rect(&Post->SrcRect, &P->PostSrc);
        WddmMpo3Rect(&Post->DstRect, &P->PostDst);
    }
    P->ModeWidth = DisplaySourceWidth(Device);
    P->ModeHeight = DisplaySourceHeight(Device);
    P->AllowHdr10 = (SourceId == 0u && Bc250DcnCapsHdr10(Device->DcnCaps) &&
                     InterlockedCompareExchange(&Device->CommittedHdr10, 0, 0) != 0) ? 1u : 0u;
}

// The description of an allocation that the transaction admits (WddmFlipTransaction), before it has an address: a
// BC2A allocation describes itself in its scan-out words, an LB7A one in its own. FALSE, and *Candidate zero, for no
// allocation of this adapter. The one description of both MPO families (Check3, Check2 and SetAddress2).
static BOOLEAN WddmScanoutDescribe(_In_opt_ HANDLE hAllocation, _Out_ BC250_SCANOUT_CANDIDATE* Candidate)
{
    BC250_WDDM_OBJECT* allocation = hAllocation ? WddmObject(hAllocation, BC250_WDDM_MAGIC_ALLOCATION) : NULL;

    RtlZeroMemory(Candidate, sizeof(*Candidate));
    if (allocation == NULL) return FALSE;
    Candidate->UmdAlloc = allocation->UmdAlloc ? 1 : 0;
    Candidate->ScanoutRequested = allocation->ScanoutRequested ? 1 : 0;
    Candidate->Width = allocation->UmdAlloc ? allocation->ScanoutWidth : allocation->Allocation.Width;
    Candidate->Height = allocation->UmdAlloc ? allocation->ScanoutHeight : allocation->Allocation.Height;
    Candidate->Pitch = allocation->UmdAlloc ? allocation->ScanoutPitch : allocation->Allocation.Pitch;
    Candidate->Format = allocation->UmdAlloc ? allocation->ScanoutFormat : allocation->Allocation.Format;
    Candidate->Size = allocation->UmdAlloc ? allocation->UmdBytes : allocation->Allocation.Size;
    Candidate->Scannable = allocation->Scannable ? 1 : 0;
    Candidate->Segment = allocation->Scannable ? BC250_WDDM_SEGMENT_VRAM : BC250_WDDM_SEGMENT_APERTURE;
    Candidate->Address = 0;
    return TRUE;
}

// The scan-out rule for an allocation of a Check, before it has an address, against the committed source mode: the
// rule of the full-size plane. The transaction admits the flip again with its address and segment.
static int WddmMpo3Admit(_In_ BC250_DEVICE* Device, _In_ const BC250_WDDM* Wddm, _In_opt_ HANDLE hAllocation,
                         _Out_ BC250_SCANOUT_CANDIDATE* Candidate)
{
    ULONG pitch = 0;
    ULONGLONG bytes = 0;

    if (!WddmScanoutDescribe(hAllocation, Candidate)) return BC250_SCANOUT_NO_ALLOCATION;
    if (Candidate->ScanoutRequested && !Wddm->ScanoutAdmitGate) return BC250_SCANOUT_GATED;
    return Bc250ScanoutAdmit(Candidate, DisplaySourceWidth(Device), DisplaySourceHeight(Device),
                             BC250_WDDM_SEGMENT_VRAM, &pitch, &bytes);
}

// The factors as IEEE-754 bit patterns, so that the kernel emits no floating-point or SSE instruction for a caps
// answer. A host test checks each pattern against the contract constants.
#define BC250_WDDM_MPO_ONE_BITS     0x3F800000u   // 1.0f
#define BC250_WDDM_MPO_STRETCH_BITS 0x41800000u   // 16.0f, BC250_MPO_MAX_STRETCH_MILLI / 1000
#define BC250_WDDM_MPO_SHRINK_BITS  0x40800000u   // 4.0f, BC250_MPO_MAX_SHRINK_MILLI / 1000
static void WddmMpoCapsFactor(_Out_ float* Factor, _In_ ULONG Bits)
{
    // A 32-bit integer store of the IEEE-754 pattern, so no floating-point or SSE instruction is emitted. The
    // target is the caps structure field, which dxgkrnl reads as a float; MSVC does not reorder a store through
    // ULONG* against it.
    *(ULONG*)Factor = Bits;
}

// BD-223: the two caps DDIs of the WDDM 2.2 and later contract. From 2.2 the graphics kernel takes the multiplane
// overlay capabilities from the kernel driver "rather than the user mode DDIs" (shared/d3dkmddi.h,
// DXGKDDI_GETMULTIPLANEOVERLAYCAPS and DXGKDDI_GETPOSTCOMPOSITIONCAPS; the WDK pages of both).
// Check3 takes one plane, plane 0, in the mode's geometry or in an approved scaled plane-0 shape when
// wddm->ScaledPlane has BC250_WDDM_SCALED_PLANE_CHECK, with identity rotation, no flip, no alpha blend and the sRGB
// colour space (Bc250Mpo3PlaneVerdict, driver/kmd/mpo3_track.h). One plane means MaxPlanes 1, because that count
// includes the primary, and the count never comes from a selector. Stretch caps (StretchRGB, filters, 16.0 and 4.0)
// follow BC250_WDDM_SCALED_PLANE_STRETCH_CAPS in both flavours.
static DXGKDDI_GETMULTIPLANEOVERLAYCAPS Bc250WddmGetMultiplaneOverlayCaps;
static NTSTATUS Bc250WddmGetMultiplaneOverlayCaps(_In_ const HANDLE hAdapter,
                                                  _Inout_ DXGKARG_GETMULTIPLANEOVERLAYCAPS* pCaps)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    ULONG stretch = 0;
    BOOLEAN immediate = FALSE;
    LONG note;

    if (pCaps == NULL || hAdapter == NULL) return STATUS_INVALID_PARAMETER;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (GuardLabComposeWindows()) return STATUS_NOT_SUPPORTED;
#endif
    // Validate against active sources in this start inventory; out-of-range sources fail with INVALID_PARAMETER.
    if (WddmSource(wddm, pCaps->VidPnSourceId) == NULL) return STATUS_INVALID_PARAMETER;
    if (pCaps->VidPnSourceId == 0 && (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_STRETCH_CAPS)) stretch = 1;
    immediate = WddmMpoImmediateFlipSupported(
        (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK) ? TRUE : FALSE, BC250_WDDM_FLIP_IMMEDIATE_MMIO,
        device->WddmLevel);
    RtlZeroMemory(&pCaps->OverlayCaps, sizeof(pCaps->OverlayCaps));
    pCaps->MaxPlanes = 1u;
    pCaps->MaxRGBPlanes = 1u;
    pCaps->MaxYUVPlanes = 0u;          // the check admits no YUV plane
    if (stretch) {
        pCaps->OverlayCaps.StretchRGB = 1;
        pCaps->OverlayCaps.BilinearFilter = 1;
        pCaps->OverlayCaps.HighFilter = 1;
    }
    if (immediate)
        pCaps->OverlayCaps.Immediate = 1;
    WddmMpoCapsFactor(&pCaps->MaxStretchFactor, stretch ? BC250_WDDM_MPO_STRETCH_BITS : BC250_WDDM_MPO_ONE_BITS);
    WddmMpoCapsFactor(&pCaps->MaxShrinkFactor, stretch ? BC250_WDDM_MPO_SHRINK_BITS : BC250_WDDM_MPO_ONE_BITS);
    note = InterlockedIncrement(&device->MpoCapsCalls);
    if (Bc250LogFirst(note, BC250_WDDM_MPO3_LOG_CALLS)) {
        // Integers only, in thousandths: no float in a log line. Two lines, because one format is over the
        // guardlog-width limit of 159 characters. The second line names the lab bit when it is set.
        GuardLog("wddm: MPO caps %ld src %u planes %u rgb %u yuv %u", note, pCaps->VidPnSourceId, pCaps->MaxPlanes,
                 pCaps->MaxRGBPlanes, pCaps->MaxYUVPlanes);
        GuardLog("wddm: MPO caps %ld stretch %u shrink %u caps 0x%X%s", note,
                 stretch ? BC250_MPO_MAX_STRETCH_MILLI : 1000u, stretch ? BC250_MPO_MAX_SHRINK_MILLI : 1000u,
                 pCaps->OverlayCaps.Value, stretch ? " stretch-caps-bit" : "");
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_GETPOSTCOMPOSITIONCAPS Bc250WddmGetPostCompositionCaps;
static NTSTATUS Bc250WddmGetPostCompositionCaps(_In_ const HANDLE hAdapter,
                                                _Inout_ DXGKARG_GETPOSTCOMPOSITIONCAPS* pCaps)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = hAdapter != NULL ? WddmOf(hAdapter) : NULL;
    LONG note;

    if (pCaps == NULL || hAdapter == NULL) return STATUS_INVALID_PARAMETER;
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    if (WddmSource(wddm, pCaps->VidPnSourceId) == NULL) return STATUS_INVALID_PARAMETER;
    // A post-composition of anything but the identity is refused by the same check (BC250_MPO3_POST), so no
    // post-composition scaling is offered, in either flavour and for every selector value.
    WddmMpoCapsFactor(&pCaps->MaxStretchFactor, BC250_WDDM_MPO_ONE_BITS);
    WddmMpoCapsFactor(&pCaps->MaxShrinkFactor, BC250_WDDM_MPO_ONE_BITS);
    note = InterlockedIncrement(&device->MpoCapsCalls);
    if (Bc250LogFirst(note, BC250_WDDM_MPO3_LOG_CALLS)) {
        GuardLog("wddm: MPO post caps %ld src %u stretch 1000 shrink 1000", note, pCaps->VidPnSourceId);
    }
    return STATUS_SUCCESS;
}

// ---- BD-223: the request of a scaled plane 0, for both MPO families --------------------------------------------------
//
// The attributes that dcn_plane.c decides on, from the "2" family (ATTRIBUTES2: Check2, SetAddress2) or the "3" family
// (ATTRIBUTES3: Check3, SetAddress3). ATTRIBUTES3 has no frame format and no stereo fields: its plane is progressive
// and mono by the contract (d3dkmddi.h), so both are 0.
// The enums are kept as their values (mpo3_track.h BC250_MPO3_ROTATION_IDENTITY and BC250_MPO3_COLOR_SRGB, which
// wddm.c asserts against d3dukmdt.h).
typedef struct _BC250_WDDM_PLANE_ATTRS {
    const RECT* Src;
    const RECT* Dst;
    const RECT* Clip;
    BOOLEAN Mirror;                     // DXGK_MULTIPLANE_OVERLAY_FLAGS VerticalFlip or HorizontalFlip
    BOOLEAN AlphaBlend, Interlaced, Stereo;
    UINT Rotation, ColorSpace, StretchQuality;
} BC250_WDDM_PLANE_ATTRS;

static void WddmPlaneAttrs3(_In_ const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3* A, _Out_ BC250_WDDM_PLANE_ATTRS* To)
{
    To->Src = &A->SrcRect; To->Dst = &A->DstRect; To->Clip = &A->ClipRect;
    To->Mirror = (A->Flags.VerticalFlip || A->Flags.HorizontalFlip) ? TRUE : FALSE;
    To->AlphaBlend = A->Blend.AlphaBlend ? TRUE : FALSE;
    To->Interlaced = FALSE;
    To->Stereo = FALSE;
    To->Rotation = (UINT)A->Rotation;
    To->ColorSpace = (UINT)A->ColorSpaceType;
    To->StretchQuality = (UINT)A->StretchQuality;
}

// The DDI's plane, in the terms of dcn_plane.h. *Scanout is the scan-out rule's answer for the allocation at its own
// size, with the residency and the address left to the flip, which has them (WddmFlipTransaction admits again with
// both). Any level.
static void WddmPlaneRequestOf(_In_ BC250_DEVICE* Device, _In_ const BC250_WDDM* Wddm, UINT PlaneCount,
                               UINT LayerIndex, BOOL Enabled, _In_opt_ HANDLE hAllocation,
                               _In_ const BC250_WDDM_PLANE_ATTRS* A, _Out_ BC250_PLANE_REQUEST* R,
                               _Out_ int* Scanout)
{
    BC250_SCANOUT_CANDIDATE candidate;
    ULONG pitch = 0;
    ULONGLONG bytes = 0;

    RtlZeroMemory(R, sizeof(*R));
    R->PlaneCount = PlaneCount;
    R->LayerIndex = LayerIndex;
    R->Enabled = Enabled ? 1 : 0;
    if (!WddmScanoutDescribe(hAllocation, &candidate)) *Scanout = BC250_SCANOUT_NO_ALLOCATION;
    else if (candidate.ScanoutRequested && !Wddm->ScanoutAdmitGate) *Scanout = BC250_SCANOUT_GATED;
    else *Scanout = Bc250ScanoutAdmit(&candidate, candidate.Width, candidate.Height, BC250_WDDM_SEGMENT_VRAM, &pitch,
                                      &bytes);
    R->SurfaceWidth = candidate.Width;
    R->SurfaceHeight = candidate.Height;
    R->SurfacePitch = candidate.Pitch;
    R->RequiredPitch = DcnPlanePitch(Device);
    // A format other than the firmware's needs the plane formats of this start (dcn.c DcnPlaneFormatsOpen), which the
    // flip asks again. TenBitSource is enabled only when Hdr10 is admitted and both wire depth and source mode are 10-bit.
    R->PlaneFormat = Bc250PlaneFormatOf(candidate.Format);
    if (R->PlaneFormat != BC250_PLANE_FORMAT_ARGB8888 && !DcnPlaneFormatsOpen(Device))
        R->PlaneFormat = BC250_PLANE_FORMAT_NONE;
    {
        const BOOLEAN hdr10Cap = Bc250DcnCapsHdr10(Device->DcnCaps) ? TRUE : FALSE;
        const BOOLEAN hdr10Active = hdr10Cap && InterlockedCompareExchange(&Device->CommittedHdr10, 0, 0) != 0;
        R->TenBitSource = (hdr10Cap &&
            InterlockedCompareExchange(&Device->CommittedWireBpc, 0, 0) == 10 &&
            ReadULongNoFence(&Device->CommittedSourceFormat) == (ULONG)D3DDDIFMT_A2B10G10R10) ? 1 : 0;
        R->SourceModeWidth = DisplaySourceWidth(Device);
        R->SourceModeHeight = DisplaySourceHeight(Device);
        // The active area of the timing: the firmware's, or the one a runtime display change committed (the rule of
        // DcnPlanePitch). dcn_plane.c refuses a source mode of another size, which stage A scales already.
        if (InterlockedCompareExchange(&Device->RuntimeDisplayChanged, 0, 0)) {
            R->TargetWidth = Device->RuntimePost.Width;
            R->TargetHeight = Device->RuntimePost.Height;
        } else {
            R->TargetWidth = Device->Post.Width;
            R->TargetHeight = Device->Post.Height;
        }
        R->Src.Left = A->Src->left; R->Src.Top = A->Src->top;
        R->Src.Right = A->Src->right; R->Src.Bottom = A->Src->bottom;
        R->Dst.Left = A->Dst->left; R->Dst.Top = A->Dst->top;
        R->Dst.Right = A->Dst->right; R->Dst.Bottom = A->Dst->bottom;
        R->Clip.Left = A->Clip->left; R->Clip.Top = A->Clip->top;
        R->Clip.Right = A->Clip->right; R->Clip.Bottom = A->Clip->bottom;
        R->Mirror = A->Mirror ? 1 : 0;
        R->Rotated = A->Rotation != BC250_MPO3_ROTATION_IDENTITY ? 1 : 0;
        R->AlphaBlend = A->AlphaBlend ? 1 : 0;
        R->Interlaced = A->Interlaced ? 1 : 0;
        R->Stereo = A->Stereo ? 1 : 0;
        R->NotSrgb = (A->ColorSpace != BC250_MPO3_COLOR_SRGB &&
                      !(hdr10Active && A->ColorSpace == BC250_MPO3_COLOR_HDR10)) ? 1 : 0;
    }
    // The 4-tap polyphase filter of the upscale table is better than bilinear, so both qualities are met.
    R->StretchQualityKnown = (A->StretchQuality == (UINT)DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR ||
                              A->StretchQuality == (UINT)DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH) ? 1 : 0;
}

// The DML step of a prepared plane that is not the identity, at PASSIVE_LEVEL: DML with the floating-point state saved,
// the clock budget, the global sync against OTG0 and the requestor's range checks (dcn.c DcnPlaneCheck). The approval
// keeps the plane's whole display plan under the mode stamp read first: a mode program during the plan makes it stale,
// and the flip refuses it. *Dml holds the answer for the log.
static ULONG WddmPlaneDml(_In_ BC250_DEVICE* Device, _In_ const BC250_PLANE_REQUEST* R, _In_ const BC250_PLANE_PLAN* Plan,
                          _Out_ BC250_DCN_PLANE_CHECK* Dml)
{
    const BC250_PLANE_ENCODING* encoding = Bc250PlaneEncoding(R->PlaneFormat);
    RtlZeroMemory(Dml, sizeof(*Dml));
    return encoding ? DcnPlaneCheck(Device, Plan, R->SurfacePitch, encoding->BytesPerPixel, Dml) : BC250_PLANE_FORMAT;
}

// Check3's answer for a plane 0 that only its rectangles kept from the full-size rule, while the lab bit
// BC250_WDDM_SCALED_PLANE_CHECK is on: the rule of dcn_plane.c, the scan-out rule at the allocation's own size, then
// the DML step for a plane that is not the identity. *PlaneVerdict is dcn_plane.h's verdict, counted by Check3. The
// geometry, the format and the verdict go to the log for the first BC250_WDDM_MPO3_LOG_CALLS calls (Note).
static unsigned WddmMpo3CheckScaled(_In_ BC250_DEVICE* Device, _In_ const BC250_WDDM* Wddm, UINT PlaneCount,
                                    _In_ const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2* P, LONG Note,
                                    _Out_ int* Scanout, _Out_ ULONG* PlaneVerdict)
{
    BC250_WDDM_PLANE_ATTRS attrs;
    BC250_PLANE_REQUEST r;
    BC250_PLANE_PLAN plan;
    BC250_DCN_PLANE_CHECK dml;
    BOOLEAN dmlRan = FALSE;
    ULONG verdict;

    RtlZeroMemory(&dml, sizeof(dml));
    // Scaled plane-0 scaler/DML programming stays gated to source 0 until per-pipe scaler/DML lands in Step 9.
    if (P->VidPnSourceId != 0) {
        *Scanout = BC250_SCANOUT_NO_ALLOCATION;
        *PlaneVerdict = BC250_PLANE_ARGS;
        return BC250_MPO3_SOURCE;
    }
    WddmPlaneAttrs3(&P->PlaneAttributes, &attrs);
    WddmPlaneRequestOf(Device, Wddm, PlaneCount, P->LayerIndex, TRUE, P->hAllocation, &attrs, &r, Scanout);
    verdict = Bc250PlanePrepare(&r, &plan);
    // The scan-out rule after the geometry: a refused rectangle says more than the allocation does.
    if (verdict == BC250_PLANE_OK && *Scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_PLANE_SCANOUT;
    if (verdict == BC250_PLANE_OK && !plan.Identity) { verdict = WddmPlaneDml(Device, &r, &plan, &dml); dmlRan = TRUE; }
    *PlaneVerdict = verdict;
    if (Bc250LogFirst(Note, BC250_WDDM_MPO3_LOG_CALLS)) {
        GuardLog("wddm: MPO3 check %ld scaled surf %lux%lu p %lu f %lu identity %d -> %s", Note, r.SurfaceWidth,
                 r.SurfaceHeight, r.SurfacePitch, r.PlaneFormat, plan.Identity, Bc250PlaneVerdictText(verdict));
        if (dmlRan) {
            GuardLog("wddm: MPO3 check %ld DML 0x%08X result %d valid %lu disp %lu/%lu dpp %lu/%lu kHz", Note,
                     (ULONG)dml.Status, dml.Result, dml.Valid, dml.DispClockKhz, dml.BudgetDispKhz, dml.DppClockKhz,
                     dml.BudgetDppKhz);
            GuardLog("wddm: MPO3 check %ld sync vstartup %lu/%lu vupdate %lu/%lu vready %lu width %lu", Note,
                     dml.VStartup, dml.OtgVStartup, dml.VUpdateOffset, dml.OtgVUpdateOffset, dml.VReady,
                     dml.VUpdateWidth);
        }
    }
    if (verdict == BC250_PLANE_OK) return BC250_MPO3_OK;
    return verdict == BC250_PLANE_SCANOUT ? BC250_MPO3_SCANOUT : BC250_MPO3_SCALED_RULE;
}
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)   // BD-223 Part Y: the two-plane preflight runs in the lab flavour only (Check3 below)
// BD-223 Part Y: two WDDM planes of a Check3 call and their storage snapshots (WddmSnapshotMpoStorage) as one
// integer-only overlay description for the connector's planner. It takes no lock, allocates nothing and touches no
// hardware, so the flip test compiles this code itself. STATUS_INVALID_PARAMETER for a malformed call,
// STATUS_NOT_SUPPORTED for a plane that the planner cannot take (format, colour space). A WDDM attribute that the
// planner refuses (flags, blend, rotation, stretch quality) goes into UnsupportedFlags, which the planner refuses.
static NTSTATUS WddmMpo3GroupDescribe(_In_ BC250_DEVICE* Device, _In_ const DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3* Check,
    _In_opt_ const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* Post, _In_reads_(2) const BC250_MPO_STORAGE* Storage,
    _Out_ BC250_OVERLAY_DESCRIPTION* Description)
{
    BC250_WDDM* wddm = WddmOf(Device);
    UINT i, sourceId;
    RtlZeroMemory(Description, sizeof(*Description));
    if (wddm == NULL || Check->PlaneCount != 2 || !Check->ppPlanes || !Check->ppPlanes[0] || !Check->ppPlanes[1])
        return STATUS_INVALID_PARAMETER;
    sourceId = Check->ppPlanes[0]->VidPnSourceId;
    Description->Count = 2;
    Description->SourceId = sourceId;
    Description->SourceCount = WddmActiveSources(wddm);
    for (i = 0; i < 2; i++) {
        const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2* p = Check->ppPlanes[i];
        const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3* a = &p->PlaneAttributes;
        const BC250_WDDM_ALLOCATION_PRIVATE* s = &Storage[i].Surface;
        BC250_OVERLAY_INPUT* out = &Description->Plane[i];
        BC250_MPO3_PLANE facts;
        if (WddmSource(wddm, p->VidPnSourceId) == NULL || p->VidPnSourceId != sourceId) { RtlZeroMemory(Description, sizeof(*Description)); return STATUS_INVALID_PARAMETER; }
        WddmMpo3PlaneOf(Device, 1, p->VidPnSourceId, 0, a, Post, &facts);
        Description->PostCompositionChanged |= facts.PostPresent && (facts.PostFlags ||
            facts.PostRotation != BC250_MPO3_ROTATION_IDENTITY ||
            !Bc250Mpo3WholeMode(&facts.PostSrc, facts.ModeWidth, facts.ModeHeight) ||
            !Bc250Mpo3WholeMode(&facts.PostDst, facts.ModeWidth, facts.ModeHeight));
        out->LayerIndex = p->LayerIndex;
        out->UnsupportedFlags = a->Flags.Value || a->Blend.Value || a->Rotation != D3DDDI_ROTATION_IDENTITY ||
            (a->StretchQuality != DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR &&
             a->StretchQuality != DXGK_MULTIPLANE_OVERLAY_STRETCH_QUALITY_HIGH);
        out->Filter = BC250_OVERLAY_FILTER_AMD;
        out->Width = s->Width; out->Height = s->Height; out->PitchBytes = s->Pitch; out->AllocationBytes = s->Size;
        // NV12 only from a KMD-created allocation with the LB7A v2 record of its two planes (wddm_mpo_storage.inc).
        if (s->Format == BC250_NV12_D3DDDI_FORMAT && !Storage[i].UmdAlloc &&
            Storage[i].Nv12.Surface.Version == BC250_WDDM_NV12_VERSION) {
            out->Format = BC250_CNVC_NV12; out->ChromaPitchBytes = Storage[i].Nv12.ChromaPitch;
            out->SurfaceOffset = Storage[i].Nv12.SurfaceOffset; out->ChromaOffset = Storage[i].Nv12.ChromaOffset;
            // Left-sited 601/709, studio or full range. The CSC plan is no proof of the chroma siting or the latch.
            switch ((UINT)a->ColorSpaceType) {
            case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601: out->Color = BC250_INPUT_601_LIMITED; break;
            case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601: out->Color = BC250_INPUT_601_FULL; break;
            case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709: out->Color = BC250_INPUT_709_LIMITED; break;
            case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709: out->Color = BC250_INPUT_709_FULL; break;
            default: RtlZeroMemory(Description, sizeof(*Description)); return STATUS_NOT_SUPPORTED;
            }
        } else {
            switch (s->Format) {
            case D3DDDIFMT_A8R8G8B8: out->Format = BC250_LINEAR_BGRA8; break;
            case D3DDDIFMT_X8R8G8B8: out->Format = BC250_LINEAR_BGRX8; break;
            case D3DDDIFMT_A8B8G8R8: out->Format = BC250_LINEAR_RGBA8; break;
            default: RtlZeroMemory(Description, sizeof(*Description)); return STATUS_NOT_SUPPORTED;
            }
            if ((UINT)a->ColorSpaceType != D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
                RtlZeroMemory(Description, sizeof(*Description)); return STATUS_NOT_SUPPORTED;
            }
            out->Color = BC250_INPUT_RGB_FULL;
        }
        out->Source = (BC250_OVERLAY_RECT){a->SrcRect.left, a->SrcRect.top, a->SrcRect.right, a->SrcRect.bottom};
        out->Destination = (BC250_OVERLAY_RECT){a->DstRect.left, a->DstRect.top, a->DstRect.right, a->DstRect.bottom};
        out->Clip = (BC250_OVERLAY_RECT){a->ClipRect.left, a->ClipRect.top, a->ClipRect.right, a->ClipRect.bottom};
    }
    return STATUS_SUCCESS;
}
// The I/O half (storage snapshot under the object index lock, then the connector's CPU-only preflight) is in
// wddm_mpo_group.inc, below this block: the flip test, which extracts this block, links its own model of it.
static NTSTATUS WddmMpo3CheckGroup(BC250_DEVICE* Device, BC250_WDDM* Wddm,
    const DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3* Check, const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* Post,
    BC250_LINK_OVERLAY_CHECK* Out);
#endif

static const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* WddmMpo3FindPost(
    _In_ const DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3* Check, UINT SourceId)
{
    UINT i;
    for (i = 0; Check->ppPostComposition != NULL && i < Check->PostCompositionCount; i++)
        if (Check->ppPostComposition[i] != NULL && Check->ppPostComposition[i]->VidPnSourceId == SourceId)
            return &Check->ppPostComposition[i]->PostComposition;
    return NULL;
}

// Secondary sources require a mapped running OTG route before Check3 admits flips so no pending flip
// can hang waiting for VSync retirement (Bc250DisplayStartInventory exposes 1 source today; Step 9
// enables secondary OTG programming).
static BOOLEAN WddmMpo3SourceRouteReady(_In_ const BC250_DEVICE* Device, UINT SourceId)
{
    return (SourceId == 0u || Bc250OtgRunningCloneCount(Device->Otg, SourceId) != 0u) ? TRUE : FALSE;
}

static DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT3 Bc250WddmCheckMultiPlaneOverlaySupport3;
static NTSTATUS Bc250WddmCheckMultiPlaneOverlaySupport3(_In_ const HANDLE hAdapter,
                                                        _Inout_ DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3* pCheck)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2* p = NULL;
    const DXGK_MULTIPLANE_OVERLAY_POST_COMPOSITION* post = NULL;
    BC250_SCANOUT_CANDIDATE candidate;
    BC250_MPO3_PLANE plane;
    unsigned verdict = BC250_MPO3_COUNT;
    unsigned scaled = 0;                // 1: the scaled-plane rule decided the plane
    int scanout = BC250_SCANOUT_NO_ALLOCATION;
    LONG note;
    UINT i;

    if (device == NULL || pCheck == NULL) return STATUS_INVALID_PARAMETER;
    pCheck->Supported = FALSE;
    pCheck->ReturnInfo.Value = 0;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_SUCCESS;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (GuardLabComposeWindows()) return STATUS_SUCCESS;
#endif
    RtlZeroMemory(&candidate, sizeof(candidate));
    RtlZeroMemory(&plane, sizeof(plane));
    // The log budget first, so that the lines of one call carry one number.
    note = InterlockedIncrement(&wddm->Mpo3Notes);
    if (pCheck->PlaneCount != 0 && pCheck->ppPlanes != NULL) p = pCheck->ppPlanes[0];
    post = WddmMpo3FindPost(pCheck, p ? p->VidPnSourceId : 0u);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // BD-223 Part Y, lab flavour only: the preflight answer goes to the log and never to Supported, so the release
    // flavour does not pay for it (allocation, FPU save, DML under the connector lock) until it becomes the admission.
    if (pCheck->PlaneCount==2) {
        BC250_LINK_OVERLAY_CHECK group;
        NTSTATUS groupStatus=WddmMpo3CheckGroup(device,wddm,pCheck,post,&group);
        if (Bc250LogFirst(note, BC250_WDDM_MPO3_LOG_CALLS)) {
            GuardLog("wddm: MPO3 group %ld status %x result %lu described %lu gen %lu budget %lu",note,
                (ULONG)groupStatus,(ULONG)group.Result,(ULONG)group.Described,(ULONG)group.Generation,
                (ULONG)group.WithinCurrentBudget);
            // A refused or failed preflight has no clock answer: the record stays zero.
            if (NT_SUCCESS(groupStatus))
                GuardLog("wddm: MPO3 group %ld disp %lu/%lu dpp %lu/%lu admission pending",note,
                    (ULONG)group.DispClockKhz,(ULONG)group.BudgetDispKhz,(ULONG)group.DppClockKhz,
                    (ULONG)group.BudgetDppKhz);
        }
    }
#endif
    if (p != NULL) {
        WddmMpo3PlaneOf(device, pCheck->PlaneCount, p->VidPnSourceId, p->LayerIndex, &p->PlaneAttributes, post, &plane);
        verdict = Bc250Mpo3PlaneVerdict(&plane);
        if (verdict == BC250_MPO3_OK && !WddmMpo3SourceRouteReady(device, p->VidPnSourceId))
            verdict = BC250_MPO3_SOURCE;
        // Full-size Check3 admits any active mapped source; scaled plane-0 stays gated to source 0 until Step 9.
        if (verdict == BC250_MPO3_GEOMETRY && p->VidPnSourceId == 0 &&
            (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK)) {
            verdict = Bc250Mpo3PlaneRule(&plane, 1u);
            scaled = verdict == BC250_MPO3_OK ? 1u : 0u;
        }
        if (scaled) {
            ULONG planeVerdict = BC250_PLANE_ARGS;
            verdict = WddmMpo3CheckScaled(device, wddm, pCheck->PlaneCount, p, note, &scanout, &planeVerdict);
            if (planeVerdict < BC250_PLANE_VERDICTS) InterlockedIncrement(&wddm->Mpo3PlaneChecks[planeVerdict]);
        }
        // The scan-out rule after the geometry, and the gate last: a refused count or rectangle says more.
        if (verdict == BC250_MPO3_OK && !scaled) {
            scanout = WddmMpo3Admit(device, wddm, p->hAllocation, &candidate);
            if (scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_MPO3_SCANOUT;
        }
        if (verdict == BC250_MPO3_OK && !device->VidPnFlipEnabled) verdict = BC250_MPO3_GATE;
        if (scaled && verdict == BC250_MPO3_OK) InterlockedIncrement(&wddm->Mpo3ChecksScaled);
    }
    InterlockedIncrement(&wddm->Mpo3Checks[verdict]);
    pCheck->Supported = verdict == BC250_MPO3_OK ? TRUE : FALSE;
    // FailingPlane is the first plane this adapter cannot take: the second one when only the count refused.
    if (!pCheck->Supported) pCheck->ReturnInfo.FailingPlane = verdict == BC250_MPO3_COUNT && pCheck->PlaneCount > 1 ? 1u : 0u;
    if (Bc250LogFirst(note, BC250_WDDM_MPO3_LOG_CALLS)) {
        // Four lines: one with every field is wider than BC250_LOG_TEXT (guardlog-width). The format is the
        // allocation's own (D3DDDIFORMAT, 0 for none).
        if (p != NULL && candidate.Format == 0) (void)WddmScanoutDescribe(p->hAllocation, &candidate);
        GuardLog("wddm: MPO3 check %ld n %u post %u src %u layer %u rot %u flags 0x%X color %u", note,
                 pCheck->PlaneCount, pCheck->PostCompositionCount, plane.SourceId, plane.LayerIndex, plane.Rotation,
                 plane.Flags, plane.ColorSpace);
        GuardLog("wddm: MPO3 check %ld src %ld,%ld,%ld,%ld dst %ld,%ld,%ld,%ld", note,
                 plane.Src.Left, plane.Src.Top, plane.Src.Right, plane.Src.Bottom, plane.Dst.Left, plane.Dst.Top,
                 plane.Dst.Right, plane.Dst.Bottom);
        GuardLog("wddm: MPO3 check %ld clip %ld,%ld,%ld,%ld -> %s/%s", note, plane.Clip.Left, plane.Clip.Top,
                 plane.Clip.Right, plane.Clip.Bottom, Bc250Mpo3VerdictText(verdict), Bc250ScanoutStatusText(scanout));
        GuardLog("wddm: MPO3 format %ld f %lu", note, (ULONG)candidate.Format);
        // The planes after plane 0, which this adapter does not take yet (Part Y): one line each, for the first
        // three, so that a request for a second plane shows its layer, format and colour space.
        for (i = 1; pCheck->ppPlanes != NULL && i < pCheck->PlaneCount && i < 4; i++) {
            const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2* q = pCheck->ppPlanes[i];
            BC250_SCANOUT_CANDIDATE other;
            if (q == NULL) continue;
            (void)WddmScanoutDescribe(q->hAllocation, &other);
            GuardLog("wddm: MPO3 check %ld plane %u src %u layer %u f %lu color %u -> count", note, i,
                     (ULONG)q->VidPnSourceId, q->LayerIndex, (ULONG)other.Format, (ULONG)q->PlaneAttributes.ColorSpaceType);
        }
    }
    return STATUS_SUCCESS;
}

// DIRQL-safe HDR10 static metadata handoff from MPO3 flips to ConnectorWorker (PASSIVE_LEVEL).
static void WddmMpo3ProcessHdrMeta(_In_ BC250_DEVICE* Device, UINT SourceId, _In_opt_ const DXGK_HDR_METADATA* HdrMeta)
{
    if (SourceId != 0u || HdrMeta == NULL) return;
    if (!Bc250DcnCapsHdr10(Device->DcnCaps)) return;
    if (InterlockedCompareExchange(&Device->CommittedHdr10, 0, 0) == 0) return;
    if (HdrMeta->Type == D3DDDI_HDR_METADATA_TYPE_HDR10 &&
        HdrMeta->Size >= sizeof(D3DDDI_HDR_METADATA_HDR10) &&
        HdrMeta->pMetaData != NULL) {
        const D3DDDI_HDR_METADATA_HDR10* src = (const D3DDDI_HDR_METADATA_HDR10*)HdrMeta->pMetaData;
        BC250_HDR10_METADATA dst;
        Bc250Hdr10MetaFromFields(
            src->RedPrimary[0], src->RedPrimary[1],
            src->GreenPrimary[0], src->GreenPrimary[1],
            src->BluePrimary[0], src->BluePrimary[1],
            src->WhitePoint[0], src->WhitePoint[1],
            src->MaxMasteringLuminance, src->MinMasteringLuminance,
            src->MaxContentLightLevel, src->MaxFrameAverageLightLevel, &dst);
        ConnectorQueueHdrMeta(Device, TRUE, &dst);
    } else if (HdrMeta->Type == D3DDDI_HDR_METADATA_TYPE_NONE) {
        ConnectorQueueHdrMeta(Device, FALSE, NULL);
    }
}

// Counts the frame time of a request that the driver took. A refused one shows nothing, and after STATUS_RETRY Windows
// sends the same request again.
static void WddmMpo3CountFrameTime(_Inout_ BC250_WDDM* Wddm, UINT FrameTime, UINT Requested)
{
    InterlockedIncrement(&Wddm->Mpo3FrameTimes[FrameTime == 0u ? 0 : FrameTime == BC250_VRR_DURATION_MAX ? 2 : 1]);
    if (FrameTime != 0u && FrameTime != BC250_VRR_DURATION_MAX) InterlockedExchange(&Wddm->Mpo3FrameTimeLast, (LONG)FrameTime);
    if (FrameTime != Requested) InterlockedIncrement(&Wddm->Mpo3FrameTimeOwn);
}

// A plane that programs nothing is complete on the return of the request: a next-VSync one is answered as converted to
// immediate (DXGK_PLANE_SPECIFIC_OUTPUT_FLAGS). Flipped: the plane that the flip answers itself, or NULL.
static void WddmMpo3ConvertPlanes(_Inout_ BC250_WDDM* Wddm, _In_ const DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3* pSet,
                                  _In_opt_ const DXGK_MULTIPLANE_OVERLAY_PLANE3* Flipped)
{
    UINT i;
    for (i = 0; i < pSet->PlaneCount; i++) {
        DXGK_MULTIPLANE_OVERLAY_PLANE3* p = pSet->ppPlanes[i];
        if (p == Flipped || p->InputFlags.FlipImmediate) continue;
        p->OutputFlags.FlipConvertedToImmediate = 1;
        InterlockedIncrement(&Wddm->Mpo3Converted);
    }
}

static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3;
static NTSTATUS Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3(_In_ const HANDLE hAdapter,
    _Inout_ DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3* pSet)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    BC250_SOURCE_SCANOUT* source;
    DXGK_MULTIPLANE_OVERLAY_PLANE3* plane = NULL;
    const DXGK_PRIMARYCONTEXTDATA* data;
    DXGKARG_SETVIDPNSOURCEADDRESS flip;
    BC250_MPO3_PLANE facts;
    const BC250_SCALER_PLAN* requestedShape = NULL;
    BC250_SCALER_PLAN shape;
    unsigned verdict;
    NTSTATUS status;
    BOOLEAN soon;
    UINT frameTime, i;

    if (device == NULL || pSet == NULL) return STATUS_INVALID_PARAMETER;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    pSet->OutputFlags.Value = 0;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_INVALID_PARAMETER;
    source = WddmSource(wddm, pSet->VidPnSourceId);
    if (source == NULL) return STATUS_INVALID_PARAMETER;
    if (pSet->PlaneCount != 0 && pSet->ppPlanes == NULL) { InterlockedIncrement(&wddm->Mpo3Refused); return STATUS_INVALID_PARAMETER; }
    // Plane 0 is layer 0. A plane of another layer was never approved: a disabled one asks for nothing and is
    // complete on return, an enabled one is data this adapter cannot show (STATUS_INVALID_PARAMETER, the contract's
    // answer for a request the driver cannot process). OutputFlags are mutated only after the request succeeds.
    for (i = 0; i < pSet->PlaneCount; i++) {
        DXGK_MULTIPLANE_OVERLAY_PLANE3* p = pSet->ppPlanes[i];
        if (p == NULL) { InterlockedIncrement(&wddm->Mpo3Refused); return STATUS_INVALID_PARAMETER; }
        p->OutputFlags.Value = 0;
        if (p->LayerIndex == 0 && plane == NULL) { plane = p; continue; }
        if (p->InputFlags.Enabled) { InterlockedIncrement(&wddm->Mpo3Refused); return STATUS_INVALID_PARAMETER; }
    }
    // The two immediate requests. FlipImmediate: at once. FlipImmediateNoTearing (2.6+): as soon as possible, but only in
    // the blank period.
    soon = plane != NULL && plane->InputFlags.Enabled &&
           (plane->InputFlags.FlipImmediate || plane->InputFlags.FlipImmediateNoTearing);
    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, soon);
    if (plane == NULL) {
        // No plane 0 in the request: the plane keeps its surface, and there is no PresentId to report.
        InterlockedIncrement(&wddm->Mpo3Empty);
        status = WddmMpo3Keep(device, wddm, source, FALSE, 0, frameTime);
        if (NT_SUCCESS(status)) {
            WddmMpo3CountFrameTime(wddm, frameTime, pSet->Duration);
            WddmMpo3ConvertPlanes(wddm, pSet, NULL);
            WddmMpo3ProcessHdrMeta(device, pSet->VidPnSourceId, pSet->pHDRMetaData);
        } else InterlockedIncrement(&wddm->Mpo3Failed);
        return status;
    }
    if (!plane->InputFlags.Enabled || plane->ContextCount == 0 || plane->ppContextData == NULL ||
        plane->ppContextData[0] == NULL)
    {
        // The disable-planes flip, or an enabled plane with no surface: nothing to program. The plane keeps what it
        // shows, so the request is complete now, and the reports name its PresentId from now on.
        InterlockedIncrement(&wddm->Mpo3Kept);
        status = WddmMpo3Keep(device, wddm, source, TRUE, plane->PresentId, frameTime);
        if (!NT_SUCCESS(status)) { InterlockedIncrement(&wddm->Mpo3Failed); return status; }
        WddmMpo3CountFrameTime(wddm, frameTime, pSet->Duration);
        WddmMpo3ConvertPlanes(wddm, pSet, NULL);
        WddmMpo3ProcessHdrMeta(device, pSet->VidPnSourceId, pSet->pHDRMetaData);
        return status;
    }
    // Full-size MPO3 flip admits any active SourceId < SourceCount (1 source today; Step 9 must require a mapped
    // running OTG on secondary sources before admitting flips so pending flips cannot hang). Scaled MPO3 flips stay
    // gated to source 0 until per-pipe scaler/DML lands in Step 9.
    WddmMpo3PlaneOf(device, 1, pSet->VidPnSourceId, 0, &plane->PlaneAttributes, pSet->pPostComposition, &facts);
    verdict = Bc250Mpo3PlaneVerdict(&facts);
    data = plane->ppContextData[0];
    if (verdict == BC250_MPO3_GEOMETRY && pSet->VidPnSourceId == 0 && data->hAllocation != NULL &&
        (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK)) {
        BC250_WDDM_PLANE_ATTRS attrs;
        BC250_PLANE_REQUEST r;
        BC250_PLANE_PLAN plan;
        int scanout;
        ULONG prepared = BC250_PLANE_ARGS;
        if (Bc250Mpo3PlaneRule(&facts, 1u) == BC250_MPO3_OK) {
            WddmPlaneAttrs3(&plane->PlaneAttributes, &attrs);
            WddmPlaneRequestOf(device, wddm, pSet->PlaneCount, 0, TRUE, data->hAllocation, &attrs, &r, &scanout);
            prepared = Bc250PlanePrepare(&r, &plan);
            if (prepared == BC250_PLANE_OK && scanout == BC250_SCANOUT_ADMIT_OK) {
                // No DML at the flip's IRQL. Approval covers shape, pitch and the current mode stamp. dcn.c checks
                // again inside the programming section, so a mode change after this hint cannot program stale data.
                if (plan.Identity) verdict = BC250_MPO3_OK;
                else if (DcnPlaneApproved(device, &plan.Scaler, r.SurfacePitch)) {
                    shape = plan.Scaler;
                    requestedShape = &shape;
                    verdict = BC250_MPO3_OK;
                    InterlockedIncrement(&wddm->Mpo3SetsScaled);
                }
            }
        }
        if (verdict != BC250_MPO3_OK) InterlockedIncrement(&wddm->Mpo3SetsUnapproved);
    }
    InterlockedIncrement(&wddm->Mpo3FlipVerdicts[verdict]);
    if (verdict != BC250_MPO3_OK && InterlockedCompareExchange(&wddm->Mpo3FlipOddTaken, 1, 0) == 0)
        wddm->Mpo3FlipOdd = facts;
    RtlZeroMemory(&flip, sizeof(flip));
    flip.VidPnSourceId = pSet->VidPnSourceId;
    flip.hAllocation = data->hAllocation;
    flip.PrimarySegment = data->SegmentId;
    flip.PrimaryAddress = data->SegmentAddress;
    flip.ContextCount = plane->ContextCount < RTL_NUMBER_OF(flip.Context) ? plane->ContextCount : RTL_NUMBER_OF(flip.Context);
    for (i = 0; i < flip.ContextCount; i++)
        flip.Context[i] = plane->ppContextData[i] != NULL ? plane->ppContextData[i]->hContext : NULL;
    // FlipImmediateNoTearing is a flip that the hardware takes in a blank period, also when FlipImmediate comes with it.
    // With the variable range open, DcnFlipWriteSequence ends an extended blank at once (OTG_TRIGA_MANUAL_TRIG).
    flip.Flags.FlipImmediate = plane->InputFlags.FlipImmediate && !plane->InputFlags.FlipImmediateNoTearing ? 1 : 0;
    flip.Flags.FlipOnNextVSync = flip.Flags.FlipImmediate ? 0 : 1;
    flip.Flags.SharedPrimaryTransition = plane->InputFlags.SharedPrimaryTransition ? 1 : 0;
    flip.Flags.IndependentFlipExclusive = plane->InputFlags.IndependentFlipExclusive ? 1 : 0;
    flip.Duration = frameTime;
    InterlockedIncrement(&wddm->Mpo3Flips);
    {
        BOOLEAN effectiveImmediate = FALSE;
        status = WddmFlipEntryEx(hAdapter, &flip, requestedShape, TRUE, plane->PresentId, &effectiveImmediate);
        // A writer owns the pipe (the deposit edges): the transaction refuses the flip with STATUS_DEVICE_BUSY, as for
        // SetVidPnSourceAddress. That code is outside the return set of this DDI (d3dkmddi.md, STATUS_SUCCESS,
        // STATUS_INVALID_PARAMETER, STATUS_RETRY). STATUS_RETRY is its answer for a request that the driver could not
        // queue because of pending work. PrePresentNeeded stays clear: a later call at the same IRQL can take the flip.
        if (status == STATUS_DEVICE_BUSY) { InterlockedIncrement(&wddm->Mpo3Retries); status = STATUS_RETRY; }
        if (NT_SUCCESS(status)) {
            WddmMpo3CountFrameTime(wddm, frameTime, pSet->Duration);
            if (plane->InputFlags.FlipImmediateNoTearing) InterlockedIncrement(&wddm->Mpo3NoTearing);
            // BD-223: an immediate request that waits for the blank signals HsyncInterruptCompletion (WDDM 2.2+), so that
            // dxgkrnl retires the flip on the regular CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 report. These are the flips that
            // the address-only guard demoted, and each FlipImmediateNoTearing.
            // DEVIATION from the DDI: it permits this flag for immediate flips only (DXGK_PLANE_SPECIFIC_OUTPUT_FLAGS), and
            // a FlipImmediateNoTearing can come without FlipImmediate. Reason, from a static reading of dxgmms2
            // 10.0.26100.9549 (VidSchiExecuteMmIoFlipMultiPlaneOverlay3) and not from a measurement: without the flag, it
            // takes such a flip as complete on the return, and the surface that is still on the screen goes back to the
            // program. ADR 0024.
            if (soon && !effectiveImmediate &&
                device->WddmLevel >= BC250_WDDM_MPO_CAPS_DDI_LEVEL)
                plane->OutputFlags.HsyncInterruptCompletion = 1;
            WddmMpo3ConvertPlanes(wddm, pSet, plane);
            WddmMpo3ProcessHdrMeta(device, pSet->VidPnSourceId, pSet->pHDRMetaData);
        } else InterlockedIncrement(&wddm->Mpo3Failed);
    }
    return status;
}

static DXGKDDI_POSTMULTIPLANEOVERLAYPRESENT Bc250WddmPostMultiPlaneOverlayPresent;
static NTSTATUS Bc250WddmPostMultiPlaneOverlayPresent(_In_ const HANDLE hAdapter,
                                                      _In_ const DXGKARG_POSTMULTIPLANEOVERLAYPRESENT* pPost)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    LONG note;

    if (device == NULL || pPost == NULL) return STATUS_INVALID_PARAMETER;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    InterlockedIncrement(&wddm->Mpo3PostPresents);
    note = InterlockedIncrement(&wddm->Mpo3Notes);
    (void)pPost;                        // read by the log line only, which the host fixture does not evaluate
    if (Bc250LogFirst(note, BC250_WDDM_MPO3_LOG_CALLS))
        GuardLog("wddm: MPO3 post-present target %u layer %lu id %llu (this driver asks for none)",
                 (ULONG)pPost->VidPnTargetId, (ULONG)pPost->LayerIndex, pPost->PresentID);
    return STATUS_SUCCESS;
}

// ---- interrupts ---------------------------------------------------------------------------------------------------
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
#include "wddm_mpo_group.inc"   // WddmMpo3CheckGroup (BD-223 Part Y), outside the block that the flip test extracts
#endif

static NTSTATUS WddmControlInterruptCommon(_In_opt_ const HANDLE hAdapter, _In_ const DXGK_INTERRUPT_TYPE InterruptType,
                                           _In_ BOOLEAN EnableInterrupt)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm = hAdapter ? WddmOf(hAdapter) : NULL;
    NTSTATUS status = STATUS_SUCCESS;

    switch (InterruptType)
    {
    case DXGK_INTERRUPT_CRTC_VSYNC:
        if (device != NULL && !Bc250DisplayBackendHasDisplay(device->DisplayBackend))
        {
            status = STATUS_NOT_IMPLEMENTED;
            break;
        }
        // The timer or OTG0 hardware VSync stays armed on disable so phase is preserved and an owed
        // DIRQL flip always has a vblank to retire it (BD-439). Enabling it also arms the source so
        // D3DKMTWaitForVerticalBlankEvent works before any flip is queued.
        if (wddm != NULL)
        {
            InterlockedExchange(&wddm->VSyncEnabled, EnableInterrupt ? 1 : 0);
            WddmVSyncControlNote(wddm, EnableInterrupt);
            if (EnableInterrupt) WddmVSyncArm(device, TRUE);
        }
        break;
    case DXGK_INTERRUPT_DMA_COMPLETED:
        // Always on and not ours to switch off: a submission is completed whether or not anyone asked for it.
        break;
    default:
        // WDK DxgkDdiControlInterrupt / DxgkDdiControlInterrupt2: unsupported interrupt types return
        // STATUS_NOT_IMPLEMENTED (BD-439).
        status = STATUS_NOT_IMPLEMENTED;
        break;
    }
    return status;
}

static DXGKDDI_CONTROLINTERRUPT Bc250WddmControlInterrupt;
static NTSTATUS Bc250WddmControlInterrupt(_In_ const HANDLE hAdapter, _In_ const DXGK_INTERRUPT_TYPE InterruptType,
                                          _In_ BOOLEAN EnableInterrupt)
{
    BC250_WDDM* wddm = hAdapter ? WddmOf(hAdapter) : NULL;
    NTSTATUS status = WddmControlInterruptCommon(hAdapter, InterruptType, EnableInterrupt);

    if (WddmFirstCalls(wddm, WddmDdiControlInterrupt))
        GuardLog("wddm: ControlInterrupt type %u %s -> 0x%08X", (ULONG)InterruptType, EnableInterrupt ? "on" : "off",
                 status);
    return status;
}

static DXGKDDI_CONTROLINTERRUPT2 Bc250WddmControlInterrupt2;
static NTSTATUS Bc250WddmControlInterrupt2(_In_ const HANDLE hAdapter,
                                           _In_ const DXGKARG_CONTROLINTERRUPT2 InterruptControl)
{
    BC250_WDDM* wddm = hAdapter ? WddmOf(hAdapter) : NULL;
    NTSTATUS status;

    if (InterruptControl.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC)
    {
        switch (InterruptControl.CrtcVsyncState)
        {
        case DXGK_VSYNC_ENABLE:
            status = WddmControlInterruptCommon(hAdapter, InterruptControl.InterruptType, TRUE);
            break;
        case DXGK_VSYNC_DISABLE_KEEP_PHASE:
        case DXGK_VSYNC_DISABLE_NO_PHASE:
            // Keep OTG0 hardware VSync armed on both disable states (WDK permits keeping hardware active
            // for internal driver needs): preserves phase and guarantees owed DIRQL flips retire (BD-439).
            status = WddmControlInterruptCommon(hAdapter, InterruptControl.InterruptType, FALSE);
            break;
        default:
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }
    else if (InterruptControl.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED)
    {
        switch (InterruptControl.InterruptState)
        {
        case DXGK_INTERRUPT_ENABLE:
            status = WddmControlInterruptCommon(hAdapter, InterruptControl.InterruptType, TRUE);
            break;
        case DXGK_INTERRUPT_DISABLE:
            status = WddmControlInterruptCommon(hAdapter, InterruptControl.InterruptType, FALSE);
            break;
        default:
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }
    else
    {
        status = WddmControlInterruptCommon(hAdapter, InterruptControl.InterruptType, FALSE);
    }
    if (WddmFirstCalls(wddm, WddmDdiControlInterrupt2))
        GuardLog("wddm: ControlInterrupt2 type %u state %lu -> 0x%08X",
                 (ULONG)InterruptControl.InterruptType,
                 InterruptControl.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC
                     ? (ULONG)InterruptControl.CrtcVsyncState
                     : (ULONG)InterruptControl.InterruptState,
                 status);
    return status;
}

static DXGKDDI_GETSCANLINE Bc250WddmGetScanLine;
static NTSTATUS Bc250WddmGetScanLine(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_GETSCANLINE* pGetScanLine)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    LARGE_INTEGER now, frequency, lastQpc;
    ULONGLONG since, period;
    UINT height;
    LONG otgIndex;

    if (device == NULL || pGetScanLine == NULL) return STATUS_INVALID_PARAMETER;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    wddm = WddmOf(hAdapter);
    height = device->RuntimePostValid?device->RuntimePost.Height:device->Post.Height;
    if (wddm == NULL || height == 0) return STATUS_NOT_SUPPORTED;
    otgIndex = Bc250OtgFindByTarget(device->Otg, (ULONG)InterlockedCompareExchange(&device->OtgActiveMask, 0, 0),
                                    pGetScanLine->VidPnTargetId);
    if (otgIndex < 0) return STATUS_INVALID_PARAMETER;

    if (device->VidPnFlipEnabled)
    {
        NTSTATUS status = DcnReadScanLineForOtg(device, (ULONG)otgIndex, &pGetScanLine->InVerticalBlank, &pGetScanLine->ScanLine);
        if (!NT_SUCCESS(status)) return status;
        goto Report;
    }

    // Software-only path: how far into the period we are gives the scan line, and
    // the last few per cent of it are called the blank. There is no CRTC to ask (ADR 0006 point 2), so this is a
    // plausible answer rather than a measured one - it is here because a driver claiming FlipOnVSyncMmIo that
    // leaves GetScanLine NULL leaves dxgkrnl no way to ask where the beam is.
    now = KeQueryPerformanceCounter(&frequency);
    period = (frequency.QuadPart > 0) ? ((ULONGLONG)frequency.QuadPart * BC250_WDDM_VSYNC_MS) / 1000 : 0;
    lastQpc = device->Otg[otgIndex].SoftwareLastQpc.QuadPart != 0 ? device->Otg[otgIndex].SoftwareLastQpc : wddm->VSyncLast;
    since = (ULONGLONG)(now.QuadPart - lastQpc.QuadPart);
    if (period == 0 || since >= period)
    {
        pGetScanLine->InVerticalBlank = TRUE;       // the tick is due or overdue
        pGetScanLine->ScanLine = 0;
    }
    else
    {
        // The last 1/32 of the period is the blank, which is the right order of magnitude for a real mode.
        pGetScanLine->InVerticalBlank = (since * 32 >= period * 31) ? TRUE : FALSE;
        pGetScanLine->ScanLine = (UINT)((since * height) / period);
        if (pGetScanLine->ScanLine >= height) pGetScanLine->ScanLine = height - 1;
    }
Report:
    if (WddmFirstCalls(wddm, WddmDdiGetScanLine))
        GuardLog("wddm: GetScanLine target %u -> line %u, blank %u", (ULONG)pGetScanLine->VidPnTargetId,
                 pGetScanLine->ScanLine, pGetScanLine->InVerticalBlank ? 1u : 0u);
    return STATUS_SUCCESS;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// ---- BD-223 (lab flavour): plane 0 of the multiplane-overlay DDIs ---------------------------------------------------
//
// docs/design/scaled-flip.md. One plane, layer 0, the whole allocation scaled 1:1 or up into its DstRect by DSCL0, at
// any pitch (stage S2: the flip programs the plane's own display plan). Check answers yes only for that and only when
// DML fits the scaled pipe into the clocks that run and the global sync of OTG0; everything else is composed by DWM
// as before. The flip DDI programs a plane that Check approved,
// through the same transaction as SetVidPnSourceAddress (WddmFlipEntry), with the shape inside the same OTG lock as
// the address (dcn.c DcnFlipWriteSequence).

// The "2" family's attributes for the shared request (BC250_WDDM_PLANE_ATTRS, WddmPlaneRequestOf).
static void WddmPlaneAttrs2(_In_ const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES2* A, _Out_ BC250_WDDM_PLANE_ATTRS* To)
{
    To->Src = &A->SrcRect; To->Dst = &A->DstRect; To->Clip = &A->ClipRect;
    To->Mirror = (A->Flags.VerticalFlip || A->Flags.HorizontalFlip) ? TRUE : FALSE;
    To->AlphaBlend = A->Blend.AlphaBlend ? TRUE : FALSE;
    To->Interlaced = A->VideoFrameFormat != DXGK_MULTIPLANE_OVERLAY_VIDEO_FRAME_FORMAT_PROGRESSIVE ? TRUE : FALSE;
    To->Stereo = (A->StereoFormat != DXGK_MULTIPLANE_OVERLAY_STEREO_FORMAT_MONO ||
                  A->StereoFlipMode != DXGK_MULTIPLANE_OVERLAY_STEREO_FLIP_NONE || A->StereoLeftViewFrame0 ||
                  A->StereoBaseViewFrame0) ? TRUE : FALSE;
    To->Rotation = (UINT)A->Rotation;
    To->ColorSpace = (UINT)A->ColorSpaceType;
    To->StretchQuality = (UINT)A->StretchQuality;
}

static void WddmMpo2LogDml(_Inout_ BC250_WDDM* Wddm, _In_ const BC250_DCN_PLANE_CHECK* Dml, ULONG Verdict)
{
    UNREFERENCED_PARAMETER(Dml);
    UNREFERENCED_PARAMETER(Verdict);
    if (Bc250LogFirst(InterlockedIncrement(&Wddm->PlaneNotes), BC250_WDDM_LOG_CALLS)) {
        GuardLog("wddm: MPO check DML 0x%08X result %d valid %lu disp %lu/%lu dpp %lu/%lu kHz -> %s",
                 (ULONG)Dml->Status, Dml->Result, Dml->Valid, Dml->DispClockKhz, Dml->BudgetDispKhz, Dml->DppClockKhz,
                 Dml->BudgetDppKhz, Bc250PlaneVerdictText(Verdict));
        GuardLog("wddm: MPO check sync vstartup %lu/%lu vupdate %lu/%lu vready %lu width %lu", Dml->VStartup,
                 Dml->OtgVStartup, Dml->VUpdateOffset, Dml->OtgVUpdateOffset, Dml->VReady, Dml->VUpdateWidth);
    }
}

static DXGKDDI_CHECKMULTIPLANEOVERLAYSUPPORT2 Bc250WddmCheckMultiPlaneOverlaySupport2;
static NTSTATUS Bc250WddmCheckMultiPlaneOverlaySupport2(_In_ const HANDLE hAdapter,
                                                        _Inout_ DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT2* pCheck)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    const DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE* p = NULL;
    BC250_WDDM_PLANE_ATTRS attrs;
    BC250_PLANE_REQUEST r;
    BC250_PLANE_PLAN plan;
    ULONG verdict = BC250_PLANE_ARGS;
    int scanout = BC250_SCANOUT_NO_ALLOCATION;

    if (device == NULL || pCheck == NULL) return STATUS_INVALID_PARAMETER;
    pCheck->Supported = FALSE;
    pCheck->ReturnInfo.Value = 0;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_SUCCESS;
    if ((wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK) == 0) {
        InterlockedIncrement(&wddm->PlaneChecksOff);
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&r, sizeof(r));
    RtlZeroMemory(&plan, sizeof(plan));
    if (pCheck->PlaneCount != 0 && pCheck->pPlanes != NULL &&
        WddmSource(wddm, pCheck->pPlanes[0].VidPnSourceId) != NULL) {
        p = &pCheck->pPlanes[0];
        WddmPlaneAttrs2(&p->PlaneAttributes, &attrs);
        WddmPlaneRequestOf(device, wddm, pCheck->PlaneCount, p->LayerIndex, TRUE, p->hAllocation, &attrs, &r, &scanout);
        verdict = Bc250PlanePrepare(&r, &plan);
        // The scan-out rule after the geometry: a refused count or layer says more than the allocation does.
        if (verdict == BC250_PLANE_OK && scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_PLANE_SCANOUT;
        if (verdict == BC250_PLANE_OK && !WddmMpo3SourceRouteReady(device, p->VidPnSourceId))
            verdict = BC250_PLANE_ARGS;
        if (verdict == BC250_PLANE_OK && !plan.Identity && p->VidPnSourceId != 0)
            verdict = BC250_PLANE_ARGS;
    }
    if (verdict == BC250_PLANE_OK && !plan.Identity) {
        // The DML step at PASSIVE_LEVEL (WddmPlaneDml), with its approval under the mode stamp.
        BC250_DCN_PLANE_CHECK dml;
        verdict = WddmPlaneDml(device, &r, &plan, &dml);
        WddmMpo2LogDml(wddm, &dml, verdict);
    }
    if (verdict < BC250_PLANE_VERDICTS) InterlockedIncrement(&wddm->PlaneChecks[verdict]);
    pCheck->Supported = verdict == BC250_PLANE_OK ? TRUE : FALSE;
    // FailingPlane is the first plane this adapter cannot take: the second one when only the count refused.
    if (!pCheck->Supported) pCheck->ReturnInfo.FailingPlane = verdict == BC250_PLANE_COUNT ? 1u : 0u;
    if (Bc250LogFirst(InterlockedIncrement(&wddm->PlaneNotes), BC250_WDDM_LOG_CALLS))
    {
        // Two lines: one with every field is wider than BC250_LOG_TEXT (guardlog-width).
        GuardLog("wddm: MPO check n %u surf %lux%lu p %lu f %lu -> %s/%s", pCheck->PlaneCount, r.SurfaceWidth,
                 r.SurfaceHeight, r.SurfacePitch, r.PlaneFormat, Bc250PlaneVerdictText(verdict),
                 Bc250ScanoutStatusText(scanout));
        GuardLog("wddm: MPO check dst %ld,%ld,%ld,%ld clip %ld,%ld,%ld,%ld", r.Dst.Left, r.Dst.Top, r.Dst.Right,
                 r.Dst.Bottom, r.Clip.Left, r.Clip.Top, r.Clip.Right, r.Clip.Bottom);
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2 Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2;
static NTSTATUS Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2(_In_ const HANDLE hAdapter,
    _In_ const DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY2* pSet)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_WDDM* wddm;
    const DXGK_MULTIPLANE_OVERLAY_PLANE2* p;
    DXGKARG_SETVIDPNSOURCEADDRESS flip;
    BC250_WDDM_PLANE_ATTRS attrs;
    BC250_PLANE_REQUEST r;
    BC250_PLANE_PLAN plan;
    BC250_SCALER_PLAN shape;
    ULONG verdict, i;
    int scanout;

    if (device == NULL || pSet == NULL) return STATUS_INVALID_PARAMETER;
    wddm = WddmOf(hAdapter);
    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_INVALID_PARAMETER;
    if (WddmSource(wddm, pSet->VidPnSourceId) == NULL) return STATUS_INVALID_PARAMETER;
    InterlockedIncrement(&wddm->PlaneSets);
    // Check approved one enabled plane 0 and nothing else, so nothing else arrives here from a correct OS. The
    // contract allows STATUS_INVALID_PARAMETER for data that is not correct (multiplane-overlay-vidpn-presentation.md).
    if (pSet->PlaneCount != 1 || pSet->pPlanes == NULL) { verdict = BC250_PLANE_COUNT; goto refused; }
    p = &pSet->pPlanes[0];
    if (p->LayerIndex != 0) { verdict = BC250_PLANE_LAYER; goto refused; }
    if (!p->Enabled) { verdict = BC250_PLANE_DISABLED; goto refused; }
    RtlZeroMemory(&flip, sizeof(flip));
    flip.VidPnSourceId = pSet->VidPnSourceId;
    flip.PrimarySegment = p->AllocationSegment;
    flip.PrimaryAddress = p->AllocationAddress;
    flip.hAllocation = p->hAllocation;
    flip.ContextCount = pSet->ContextCount < RTL_NUMBER_OF(flip.Context) ? pSet->ContextCount : RTL_NUMBER_OF(flip.Context);
    for (i = 0; i < flip.ContextCount; i++) flip.Context[i] = pSet->Context[i];
    flip.Flags = pSet->Flags;
    flip.Duration = pSet->Duration;
    // No allocation: the plane keeps its surface and its shape, as for SetVidPnSourceAddress.
    if (p->hAllocation == NULL) return WddmFlipEntry(hAdapter, &flip, NULL, FALSE, 0);
    WddmPlaneAttrs2(&p->PlaneAttributes, &attrs);
    WddmPlaneRequestOf(device, wddm, 1, 0, TRUE, p->hAllocation, &attrs, &r, &scanout);
    verdict = Bc250PlanePrepare(&r, &plan);
    if (verdict == BC250_PLANE_OK && scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_PLANE_SCANOUT;
    if (verdict != BC250_PLANE_OK) goto refused;
    // A plane of the source mode's own size at its origin is the full-size flip of today.
    if (plan.Identity) return WddmFlipEntry(hAdapter, &flip, NULL, FALSE, 0);
    if (pSet->VidPnSourceId != 0) { verdict = BC250_PLANE_ARGS; goto refused; }
    if (!DcnPlaneApproved(device, &plan.Scaler, r.SurfacePitch)) {
        InterlockedIncrement(&wddm->PlaneSetsUnapproved);
        verdict = BC250_PLANE_DML;
        goto refused;
    }
    shape = plan.Scaler;
    InterlockedIncrement(&wddm->PlaneSetsScaled);
    return WddmFlipEntry(hAdapter, &flip, &shape, FALSE, 0);
refused:
    InterlockedIncrement(&wddm->PlaneSetsRefused);
    // GuardLog drops a line above DISPATCH_LEVEL, so only the low entry logs.
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL && Bc250LogFirst(InterlockedIncrement(&wddm->PlaneNotes), BC250_WDDM_LOG_CALLS))
        GuardLog("wddm: MPO flip refused: planes %u -> %s", pSet->PlaneCount, Bc250PlaneVerdictText(verdict));
    return STATUS_INVALID_PARAMETER;
}
#endif

// ---- the table --------------------------------------------------------------------------------------------------

// Research section 5.6: check host-side, at compile time, that the structure we fill is the one we think it is.
//
// The members stage A needs exist (a missing one would not compile at all, so the asserts say something stronger:
// that they are where a WDDM 2.0 table has them).
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, Version) == 0);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiPresent) > FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiDestroyDevice));
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSubmitCommandVirtual) > FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSubmitCommand));
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetNodeMetadata) > FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCreateContext));
// At interface 0x5023 this said that nothing after the WDDM 2.0 block exists. ADR 0019 B1 compiles the 2.9 table,
// so the WDDM 2.1-2.9 members do exist now and are NULLs we defend instead: the 2.0 block still ends where it did
// (SetVideoProtectedRegion is its last member), the structure ends at the 2.9 block's last member
// (SetInterruptTargetPresentId, so nothing of 3.x is compiled in), and WddmCheckReserved checks at run time that
// the whole tail between the two is NULL. A stage that fills a member of that tail moves BC250_WDDM_TABLE_TAIL_START or adds an exception there.
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVideoProtectedRegion) + sizeof(PVOID) == 832);
C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) ==
         FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetInterruptTargetPresentId) + sizeof(PVOID));
#define BC250_WDDM_TABLE_TAIL_START \
    (FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVideoProtectedRegion) + sizeof(PVOID))
// GetChildContainerId (WDDM 1.2) and ControlInterrupt2 (WDDM 1.3) sit before the WDDM 2.1 tail, so WddmCheckReserved
// does not need tail exceptions for them.
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetChildContainerId) < BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiControlInterrupt2) < BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(BC250_WDDM_MPO3_DDI_LEVEL == BC250_WDDM_LEVEL_2_1 &&
         BC250_WDDM_MPO_CAPS_DDI_LEVEL == BC250_WDDM_LEVEL_2_2);
// UpdateMonitorLinkInfo and the three MPO3 members (BD-307) are the tail members this table fills (stage B4);
// WddmCheckReserved names them as the exceptions.
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdateMonitorLinkInfo) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCheckMultiPlaneOverlaySupport3) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3) >=
         BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiPostMultiPlaneOverlayPresent) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetMultiPlaneOverlayCaps) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetPostCompositionCaps) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiBeginExclusiveAccess) >= BC250_WDDM_TABLE_TAIL_START);
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiEndExclusiveAccess) >= BC250_WDDM_TABLE_TAIL_START);
// Swizzling ranges are gone from WDDM, so the two DDIs must stay NULL and the cap must stay 0; the pair is here so
// that the connection is visible where the table is built.
C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiReleaseSwizzlingRange) >
         FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiAcquireSwizzlingRange));
// The reservation table is ordered: the tail this file keeps clear covers every buffer the bring-up files place.
C_ASSERT(BC250_VRAM_TOP_RESERVED >= BC250_VRAM_PSP_BELOW);
C_ASSERT(BC250_VRAM_PSP_BELOW >= BC250_VRAM_GART_BELOW);
// The declared address space and the declared page tables have to describe one another.
C_ASSERT(BC250_WDDM_VA_BITS == BC250_WDDM_PAGE_SHIFT + BC250_WDDM_LEVEL_BITS * BC250_WDDM_LEVEL_COUNT);
C_ASSERT(BC250_WDDM_LEVEL_COUNT >= 2 && BC250_WDDM_LEVEL_COUNT <= DXGK_MAX_PAGE_TABLE_LEVEL_COUNT);

// The members Learn marks "reserved and should be set to zero". WddmBuildTable never assigns them, so this can
// only ever fire because somebody added an assignment; that is exactly what it is here to catch. The trap worth
// naming: DescribePageTable, UpdatePageTable, UpdatePageDirectory and MovePageDirectory look like the WDDM 2.x
// page-table DDIs and are the dead WDDM 1.x ones - the real page table work is BuildPagingBuffer operations.
static void WddmCheckReserved(_In_ const DRIVER_INITIALIZATION_DATA* Data)
{
    static const struct { const char* Name; SIZE_T Offset; } reserved[] = {
        { "DescribePageTable",   FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiDescribePageTable) },
        { "UpdatePageTable",     FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdatePageTable) },
        { "UpdatePageDirectory", FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdatePageDirectory) },
        { "MovePageDirectory",   FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiMovePageDirectory) },
        { "SubmitRender",        FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSubmitRender) },
        { "CreateAllocation2",   FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCreateAllocation2) },
        { "Reserved",            FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, Reserved) },
        { "SetPowerPState",      FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetPowerPState) },
        { "Reserved1",           FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, Reserved1) },
        { "Reserved2",           FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, Reserved2) },
        { "AcquireSwizzlingRange", FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiAcquireSwizzlingRange) },
        { "ReleaseSwizzlingRange", FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiReleaseSwizzlingRange) },
    };
    ULONG i;

    SIZE_T offset;

    for (i = 0; i < RTL_NUMBER_OF(reserved); i++)
        if (*(PVOID* const*)((const UCHAR*)Data + reserved[i].Offset) != NULL)
            GuardLog("wddm: table member %s must be zero and is not", reserved[i].Name);
    // ADR 0019 B1/B4: every WDDM 2.1-3.1 member stays NULL except UpdateMonitorLinkInfo (a 2.1 member that dxgkrnl
    // requires from WDDMVersion 2.4, see Bc250UpdateMonitorLinkInfo), the MPO3 trio (2.1 members that dxgkrnl
    // calls from WDDMVersion 2.1 without testing them first: the 0x139 of BD-307), the two MPO caps of 2.2,
    // the SetTimingsFromVidPn / DisplayDetectControl / QueryConnectionChange trio of 2.2 (lab flavour while
    // WITNESS, both flavours once PROVEN), and CollectDiagnosticInfo, a WDDM 2.6 requirement (diag_collect.c).
    // Every other member is optional only as far as the load reading and the lab runs show; a NULL member is
    // not proof that dxgkrnl tests it.
    for (offset = BC250_WDDM_TABLE_TAIL_START; offset < sizeof(*Data); offset += sizeof(PVOID))
        if (offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiUpdateMonitorLinkInfo) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCheckMultiPlaneOverlaySupport3) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiPostMultiPlaneOverlayPresent) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetMultiPlaneOverlayCaps) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiGetPostCompositionCaps) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTimingsFromVidPn) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiDisplayDetectControl) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiQueryConnectionChange) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiBeginExclusiveAccess) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiEndExclusiveAccess) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiCollectDiagnosticInfo) &&
#if BC250_WDDM_REPORTED_LEVEL >= 0x2500 && \
    (BC250_DCN_HDR10_ANY_PROVEN || (BC250_DCN_HDR10_ANY_WITNESS && defined(AMDGPU_WDDM_LAB_FLAVOUR)))
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTargetGamma) &&
            offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetTargetAdjustedColorimetry2) &&
#endif
            *(PVOID const*)((const UCHAR*)Data + offset) != NULL)
            GuardLog("wddm: table member at offset %u (after the WDDM 2.0 block) must be NULL and is not", (ULONG)offset);
}

// ---- the display side, traced -----------------------------------------------------------------------------------

// E16 run 005: the full adapter starts and then nothing on the display side happens, and the display DDIs this
// table shares with the display-only one were silent. These wrappers change no answer; they count each call and
// log the first few with the status, so that the next kept log says how far dxgkrnl's display core got. The
// counters live on BC250_DEVICE (per adapter, valid before BC250_WDDM exists). All of these DDIs are
// PASSIVE_LEVEL ones; the IRQL test only guards the log's spin lock against an annotation being wrong.
typedef enum _BC250_WDDM_TRACED {
    TracedQueryChildRelations = 0, TracedQueryChildStatus, TracedQueryDeviceDescriptor, TracedGetChildContainerId,
    TracedIsSupportedVidPn,
    TracedRecommendFunctionalVidPn, TracedEnumVidPnCofuncModality, TracedSetVidPnSourceVisibility, TracedCommitVidPn,
    TracedUpdateActiveVidPnPresentPath, TracedRecommendMonitorModes, TracedQueryVidPnHWCapability,
    TracedUpdateMonitorLinkInfo,
    TracedSetTimingsFromVidPn, TracedDisplayDetectControl, TracedQueryConnectionChange,
    TracedSetTargetGamma, TracedSetTargetAdjustedColorimetry2,
    TracedCount
} BC250_WDDM_TRACED;

C_ASSERT((unsigned)TracedCount == RTL_NUMBER_OF(((BC250_DEVICE*)0)->TracedCalls));

static NTSTATUS WddmTraced(_In_opt_ BC250_DEVICE* Device, BC250_WDDM_TRACED Slot,
                           _In_z_ const char* Name, NTSTATUS Status, ULONG Detail)
{
    LONG calls = (Device != NULL && (unsigned)Slot < RTL_NUMBER_OF(Device->TracedCalls))
        ? InterlockedIncrement(&Device->TracedCalls[Slot])
        : 1;
    // STATUS_MONITOR_NO_DESCRIPTOR is the designed answer of GetChildContainerId (step 4 of DP audio): it keeps the
    // container ID the operating system offers. NT_SUCCESS is false for it, so without this line the designed answer
    // of every call would be logged as a failure for the first 64 calls (b26 review finding F2). The exemption is
    // that one slot's, because ModesetQueryDescriptor answers the same status when no EDID was served, and there it
    // is a failure a kept log must still count (modeset.c, DescriptorServed).
    BOOLEAN failed = !NT_SUCCESS(Status) &&
                     !(Slot == TracedGetChildContainerId && Status == STATUS_MONITOR_NO_DESCRIPTOR);

    if (KeGetCurrentIrql() <= DISPATCH_LEVEL && (Bc250LogFirst(calls, 6) || (failed && Bc250LogFirst(calls, 64))))
        GuardLog("wddm: display %s call %ld detail 0x%X -> 0x%08X", Name, calls, Detail, Status);
    return Status;
}

static DXGKDDI_QUERY_CHILD_RELATIONS Bc250WddmQueryChildRelations;
static NTSTATUS Bc250WddmQueryChildRelations(_In_ const PVOID Context, _Inout_updates_bytes_(Size) PDXGK_CHILD_DESCRIPTOR Relations,
                                             _In_ ULONG Size)
{
    return WddmTraced((BC250_DEVICE*)Context, TracedQueryChildRelations, "QueryChildRelations",
                      Bc250QueryChildRelations(Context, Relations, Size), Size);
}

static DXGKDDI_QUERY_CHILD_STATUS Bc250WddmQueryChildStatus;
static NTSTATUS Bc250WddmQueryChildStatus(_In_ const PVOID Context, _Inout_ PDXGK_CHILD_STATUS ChildStatus, _In_ BOOLEAN NonDestructiveOnly)
{
    ULONG type = (ULONG)ChildStatus->Type;

    return WddmTraced((BC250_DEVICE*)Context, TracedQueryChildStatus, "QueryChildStatus",
                      Bc250QueryChildStatus(Context, ChildStatus, NonDestructiveOnly), type);
}

static DXGKDDI_QUERY_DEVICE_DESCRIPTOR Bc250WddmQueryDeviceDescriptor;
static NTSTATUS Bc250WddmQueryDeviceDescriptor(_In_ const PVOID Context, _In_ ULONG ChildUid, _Inout_ PDXGK_DEVICE_DESCRIPTOR Descriptor)
{
    return WddmTraced((BC250_DEVICE*)Context, TracedQueryDeviceDescriptor, "QueryDeviceDescriptor",
                      Bc250QueryDeviceDescriptor(Context, ChildUid, Descriptor), ChildUid);
}

static DXGKDDI_GET_CHILD_CONTAINER_ID Bc250WddmGetChildContainerId;
static NTSTATUS Bc250WddmGetChildContainerId(_In_ const PVOID Context, _In_ ULONG ChildUid,
                                             _Inout_ PDXGK_CHILD_CONTAINER_ID ContainerId)
{
    return WddmTraced((BC250_DEVICE*)Context, TracedGetChildContainerId, "GetChildContainerId",
                      Bc250GetChildContainerId(Context, ChildUid, ContainerId), ChildUid);
}

#define BC250_WDDM_TRACED_DDI(DdiType, Name, ArgType)                                                          \
    static DdiType Bc250WddmTraced##Name;                                                                      \
    static NTSTATUS Bc250WddmTraced##Name(_In_ const HANDLE hAdapter, ArgType pArgs)                           \
    {                                                                                                          \
        return WddmTraced((BC250_DEVICE*)hAdapter, Traced##Name, #Name, Bc250##Name(hAdapter, pArgs), 0);      \
    }

BC250_WDDM_TRACED_DDI(DXGKDDI_ISSUPPORTEDVIDPN, IsSupportedVidPn, DXGKARG_ISSUPPORTEDVIDPN*)
BC250_WDDM_TRACED_DDI(DXGKDDI_RECOMMENDFUNCTIONALVIDPN, RecommendFunctionalVidPn, const DXGKARG_RECOMMENDFUNCTIONALVIDPN* const)
BC250_WDDM_TRACED_DDI(DXGKDDI_ENUMVIDPNCOFUNCMODALITY, EnumVidPnCofuncModality, const DXGKARG_ENUMVIDPNCOFUNCMODALITY* const)
BC250_WDDM_TRACED_DDI(DXGKDDI_SETVIDPNSOURCEVISIBILITY, SetVidPnSourceVisibility, const DXGKARG_SETVIDPNSOURCEVISIBILITY*)
BC250_WDDM_TRACED_DDI(DXGKDDI_COMMITVIDPN, CommitVidPn, const DXGKARG_COMMITVIDPN* const)
BC250_WDDM_TRACED_DDI(DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH, UpdateActiveVidPnPresentPath, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH* const)
BC250_WDDM_TRACED_DDI(DXGKDDI_RECOMMENDMONITORMODES, RecommendMonitorModes, const DXGKARG_RECOMMENDMONITORMODES* const)
BC250_WDDM_TRACED_DDI(DXGKDDI_QUERYVIDPNHWCAPABILITY, QueryVidPnHWCapability, DXGKARG_QUERYVIDPNHWCAPABILITY*)

// The link capabilities of the monitor on our one target, which dxgkrnl asks for after RecommendMonitorModes
// (d3dkmddi.h DXGKDDI_UPDATEMONITORLINKINFO, a WDDM 2.1 member). This DDI is necessary from WDDMVersion 2.4: when
// the table has no pointer, dxgkrnl calls its own default, which returns STATUS_NOT_SUPPORTED, and
// DXGMONITOR::_UpdateLinkInfo keeps that status as the result of the monitor arrival when the D3DKMT driver version
// is 2400 or more. Below 2400 it changes the status to success. dxgkrnl 22621.6199 (cold path 0x1c02a4728..4786)
// and 26100.9549 (0x140290c21, 0x140290ebf) do the same. With no pointer, a 2.9 adapter fails StartDevice with
// 0xC00000BB (lab arm 1 of 352c4210, scratch t38/wddm-b4/lab-run1).
// The answer claims HDR10 with the wide colour space, and variable refresh, each only when the display IP of the
// device can do it (dcn_caps.h) and the EDID or the DPCD of the monitor names it. VariableRefresh is a field of
// WDDM 2.6. The driver claims it only from its default level, 2.9: a lower level is for the lab, and variable refresh
// has no test there. It never claims stereo, a dynamic wire format, HDR10+, Dolby Vision or dithering per wire format.
// dxgkrnl refuses a capability bit that the level does not define (0xC0000001), so zero is accepted at every level.
static DXGKDDI_UPDATEMONITORLINKINFO Bc250UpdateMonitorLinkInfo;
static NTSTATUS Bc250UpdateMonitorLinkInfo(_In_ const HANDLE hAdapter, _Inout_ DXGKARG_UPDATEMONITORLINKINFO* pArgs)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    int slot;
    if (device == NULL || pArgs == NULL) return STATUS_INVALID_PARAMETER;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    slot = Bc250DisplayChildIndex(device->DisplayBackend, device->DcnCaps, pArgs->VideoPresentTargetId);
    if (slot < 0) return STATUS_INVALID_PARAMETER;
    // UsageHints is the input; the two output members are written in full.
    pArgs->MonitorLinkInfo.Capabilities.Value = 0;
    RtlZeroMemory(&pArgs->MonitorLinkInfo.DitheringSupport, sizeof(pArgs->MonitorLinkInfo.DitheringSupport));
    if (device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4)
        return STATUS_SUCCESS;
    if (slot != 0) return STATUS_SUCCESS;
    {
        const BC250_DCN_CAPS* dcnCaps = device->DcnCaps;
        if ((Bc250DcnCapsHdr10(dcnCaps) || Bc250DcnCapsVrr(dcnCaps)) && ConnectorIsEnabled(device)) {
            BC250_CONNECTOR_SNAPSHOT* snap = ConnectorSnapshotAcquire(device);
            if (snap != NULL) {
                const int pconAdmitted = Bc250DcnCapsPcon(dcnCaps) ? 1 : 0;
                if (Bc250DcnCapsHdr10(dcnCaps) && Bc250SinkSupportsHdr10Ex(&snap->Sink, pconAdmitted)) {
                    pArgs->MonitorLinkInfo.Capabilities.HighColorSpace = 1;
                    pArgs->MonitorLinkInfo.Capabilities.WideColorSpace = 1;
                }
                if (Bc250DcnCapsVrr(dcnCaps) &&
                    device->WddmLevel >= BC250_WDDM_LEVEL_2_9 &&
                    Bc250SinkSupportsVrr(&snap->Sink, NULL, NULL, NULL)) {
                    pArgs->MonitorLinkInfo.Capabilities.VariableRefresh = 1;
                }
            }
            ConnectorSnapshotRelease(snap);
        }
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_SETTARGETGAMMA Bc250SetTargetGamma;
static NTSTATUS Bc250SetTargetGamma(_In_ const HANDLE hAdapter, _In_ const DXGKARG_SETTARGETGAMMA* pArgs)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    if (device == NULL || pArgs == NULL) return STATUS_INVALID_PARAMETER;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    if (Bc250DisplayChildIndex(device->DisplayBackend, device->DcnCaps, pArgs->TargetId) < 0)
        return STATUS_INVALID_PARAMETER;
    if (device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) return STATUS_SUCCESS;
    // Wave D1c keeps CM/MPCC_OGAM in unity bypass; accept default/uninitialized ramps and refuse custom LUTs cleanly.
    if (pArgs->GammaRamp.Type == D3DDDI_GAMMARAMP_DEFAULT ||
        pArgs->GammaRamp.Type == D3DDDI_GAMMARAMP_UNINITIALIZED)
        return STATUS_SUCCESS;
    return STATUS_NOT_SUPPORTED;
}

static DXGKDDI_SETTARGETADJUSTEDCOLORIMETRY2 Bc250SetTargetAdjustedColorimetry2;
static NTSTATUS Bc250SetTargetAdjustedColorimetry2(_In_ const HANDLE hAdapter,
    _In_ PDXGKARG_SETTARGETADJUSTEDCOLORIMETRY2 pArgs)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    int slot;
    if (device == NULL || pArgs == NULL) return STATUS_INVALID_PARAMETER;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    slot = Bc250DisplayChildIndex(device->DisplayBackend, device->DcnCaps, pArgs->TargetId);
    if (slot < 0) return STATUS_INVALID_PARAMETER;
    device->TargetColor[slot].AdjustedColorimetry = pArgs->AdjustedColorimetry;
    device->TargetColor[slot].SdrWhiteLevel = pArgs->SdrWhiteLevel;
    return STATUS_SUCCESS;
}

BC250_WDDM_TRACED_DDI(DXGKDDI_UPDATEMONITORLINKINFO, UpdateMonitorLinkInfo, DXGKARG_UPDATEMONITORLINKINFO*)
BC250_WDDM_TRACED_DDI(DXGKDDI_SETTIMINGSFROMVIDPN, SetTimingsFromVidPn, DXGKARG_SETTIMINGSFROMVIDPN*)
BC250_WDDM_TRACED_DDI(DXGKDDI_DISPLAYDETECTCONTROL, DisplayDetectControl, const DXGKARG_DISPLAYDETECTCONTROL*)
BC250_WDDM_TRACED_DDI(DXGKDDI_QUERYCONNECTIONCHANGE, QueryConnectionChange, DXGKARG_QUERYCONNECTIONCHANGE*)
BC250_WDDM_TRACED_DDI(DXGKDDI_SETTARGETGAMMA, SetTargetGamma, const DXGKARG_SETTARGETGAMMA*)
BC250_WDDM_TRACED_DDI(DXGKDDI_SETTARGETADJUSTEDCOLORIMETRY2, SetTargetAdjustedColorimetry2, PDXGKARG_SETTARGETADJUSTEDCOLORIMETRY2)

// WDDM 2.4/2.9 IOMMU exclusive-access DDIs (nc-d3dkmddi-dxgkddi_beginexclusiveaccess.md).
// Pre-start / stopped adapters (AdapterStarted == 0) transition cleanly with zero MMIO; started
// adapters fail closed and roll back until a live family hardware-quiesce backend is wired
// (BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED stays 0 so caps never advertise started-adapter support).
static DXGKDDI_BEGINEXCLUSIVEACCESS Bc250WddmBeginExclusiveAccess;
static NTSTATUS Bc250WddmBeginExclusiveAccess(IN_CONST_HANDLE hAdapter,
                                              IN_PDXGKARG_BEGINEXCLUSIVEACCESS pBeginExclusiveAccess)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    unsigned quiesceNeeded = 0u;
    ULONGLONG beginCount = 0ull;
    int rc;

    if (device == NULL || pBeginExclusiveAccess == NULL) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&device->IommuLock);
    rc = Bc250Wddm29BeginExclusiveStart(&device->Iommu, &quiesceNeeded);
    if (rc != BC250_WDDM29_OK) {
        ExReleaseFastMutex(&device->IommuLock);
        GuardLog("wddm: BeginExclusiveAccess refused (rc %d)", rc);
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (quiesceNeeded == 0u) {
        beginCount = device->Iommu.BeginCount;
        InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));
        ExReleaseFastMutex(&device->IommuLock);
        GuardLog("wddm: BeginExclusiveAccess pre-start/stopped ok (begin %llu)", beginCount);
        return STATUS_SUCCESS;
    }
    (void)Bc250Wddm29BeginExclusiveCommit(&device->Iommu, 0);
    InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));
    ExReleaseFastMutex(&device->IommuLock);
    GuardLog("wddm: BeginExclusiveAccess refused on started adapter (quiesce backend not wired)");
    return STATUS_NOT_SUPPORTED;
}

static DXGKDDI_ENDEXCLUSIVEACCESS Bc250WddmEndExclusiveAccess;
static NTSTATUS Bc250WddmEndExclusiveAccess(IN_CONST_HANDLE hAdapter,
                                            IN_PDXGKARG_ENDEXCLUSIVEACCESS pEndExclusiveAccess)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    unsigned needsRecovery = 0u;
    ULONGLONG domainEpoch = 0ull, endCount = 0ull;
    int rc;

    if (device == NULL || pEndExclusiveAccess == NULL) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&device->IommuLock);
    rc = Bc250Wddm29EndExclusive(&device->Iommu, &needsRecovery);
    if (rc != BC250_WDDM29_OK) {
        ExReleaseFastMutex(&device->IommuLock);
        GuardLog("wddm: EndExclusiveAccess refused (rc %d)", rc);
        return STATUS_INVALID_DEVICE_STATE;
    }
    domainEpoch = device->Iommu.DomainEpoch;
    endCount = device->Iommu.EndCount;
    InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));
    ExReleaseFastMutex(&device->IommuLock);
    if (needsRecovery == 0u) {
        GuardLog("wddm: EndExclusiveAccess pre-start/stopped ok (epoch %llu end %llu)", domainEpoch, endCount);
        return STATUS_SUCCESS;
    }
    GuardLog("wddm: EndExclusiveAccess recovery backend not wired (epoch %llu)", domainEpoch);
    return STATUS_NOT_SUPPORTED;
}

void WddmBuildTable(_Out_ DRIVER_INITIALIZATION_DATA* Data)
{
    RtlZeroMemory(Data, sizeof(*Data));
    // ADR 0019 B1: the table version is the compiled interface version (bc250kmd.h says why 2.9); the WDDM
    // feature level is DXGK_DRIVERCAPS.WDDMVersion, 2.9 since stage B4 (WddmDriverCaps).
    Data->Version = DXGKDDI_INTERFACE_VERSION_WDDM2_9;

    // The 28 pointers the display-only table already has; since 0.7.6 the child and VidPN ones go through the
    // tracing wrappers above, which change no answer. PresentDisplayOnly is the one member with no
    // home in this structure; Present plus SetVidPnSourceAddress take its place.
    Data->DxgkDdiAddDevice = Bc250AddDevice;
    Data->DxgkDdiStartDevice = Bc250StartDevice;
    Data->DxgkDdiStopDevice = Bc250StopDevice;
    Data->DxgkDdiRemoveDevice = Bc250RemoveDevice;
    Data->DxgkDdiResetDevice = Bc250ResetDevice;
    Data->DxgkDdiDispatchIoRequest = Bc250DispatchIoRequest;
    Data->DxgkDdiInterruptRoutine = Bc250InterruptRoutine;
    Data->DxgkDdiDpcRoutine = Bc250DpcRoutine;
    Data->DxgkDdiQueryChildRelations = Bc250WddmQueryChildRelations;
    Data->DxgkDdiQueryChildStatus = Bc250WddmQueryChildStatus;
    Data->DxgkDdiQueryDeviceDescriptor = Bc250WddmQueryDeviceDescriptor;
    // WDDM 1.2, inside the WDDM 2.0 block this table fills (the assert near WddmCheckReserved says so). It keeps
    // dxgkrnl's default container ID and takes the child's port ID for the ELD of the DP audio endpoint
    // (pnp.c Bc250GetChildContainerId).
    Data->DxgkDdiGetChildContainerId = Bc250WddmGetChildContainerId;
    Data->DxgkDdiSetPowerState = Bc250SetPowerState;
    Data->DxgkDdiUnload = Bc250Unload;
    Data->DxgkDdiStopDeviceAndReleasePostDisplayOwnership = Bc250StopDeviceAndReleasePostDisplayOwnership;
    ACCESS_HOOK_ENTRIES(*Data);
    Data->DxgkDdiSetPointerPosition = Bc250SetPointerPosition;
    Data->DxgkDdiSetPointerShape = Bc250SetPointerShape;
    Data->DxgkDdiEscape = Bc250Escape;
    Data->DxgkDdiIsSupportedVidPn = Bc250WddmTracedIsSupportedVidPn;
    Data->DxgkDdiRecommendFunctionalVidPn = Bc250WddmTracedRecommendFunctionalVidPn;
    Data->DxgkDdiEnumVidPnCofuncModality = Bc250WddmTracedEnumVidPnCofuncModality;
    Data->DxgkDdiSetVidPnSourceVisibility = Bc250WddmTracedSetVidPnSourceVisibility;
    Data->DxgkDdiCommitVidPn = Bc250WddmTracedCommitVidPn;
    Data->DxgkDdiUpdateActiveVidPnPresentPath = Bc250WddmTracedUpdateActiveVidPnPresentPath;
    Data->DxgkDdiRecommendMonitorModes = Bc250WddmTracedRecommendMonitorModes;
    Data->DxgkDdiQueryVidPnHWCapability = Bc250WddmTracedQueryVidPnHWCapability;
    // WDDM 2.1 member, required from WDDMVersion 2.4 (Bc250UpdateMonitorLinkInfo says why).
    Data->DxgkDdiUpdateMonitorLinkInfo = Bc250WddmTracedUpdateMonitorLinkInfo;
    Data->DxgkDdiSystemDisplayEnable = Bc250SystemDisplayEnable;
    Data->DxgkDdiSystemDisplayWrite = Bc250SystemDisplayWrite;
    // BD-410: the OPM interface (opm.c) for the HLK's OPM jobs and for players; every other interface is refused
    // with STATUS_NOT_SUPPORTED, as with no member at all. query_interface.c logs each kind of request once.
    Data->DxgkDdiQueryInterface = Bc250QueryInterface;

    // QueryAdapterInfo is the one carried-over DDI with a body of its own here: the full table has six more types
    // to answer and a different DRIVERCAPS, and routing it through this file keeps display.c untouched.
    Data->DxgkDdiQueryAdapterInfo = Bc250WddmQueryAdapterInfo;

    // New, and required of a full graphics miniport with GPU virtual addressing.
    Data->DxgkDdiGetNodeMetadata = Bc250WddmGetNodeMetadata;
    Data->DxgkDdiCreateDevice = Bc250WddmCreateDevice;
    Data->DxgkDdiDestroyDevice = Bc250WddmDestroyDevice;
    Data->DxgkDdiCreateContext = Bc250WddmCreateContext;
    Data->DxgkDdiDestroyContext = Bc250WddmDestroyContext;
    Data->DxgkDdiCreateProcess = Bc250WddmCreateProcess;
    Data->DxgkDdiDestroyProcess = Bc250WddmDestroyProcess;
    Data->DxgkDdiGetRootPageTableSize = Bc250WddmGetRootPageTableSize;
    Data->DxgkDdiSetRootPageTable = Bc250WddmSetRootPageTable;
    Data->DxgkDdiCreateAllocation = Bc250WddmCreateAllocation;
    Data->DxgkDdiDestroyAllocation = Bc250WddmDestroyAllocation;
    Data->DxgkDdiDescribeAllocation = Bc250WddmDescribeAllocation;
    Data->DxgkDdiGetStandardAllocationDriverData = Bc250WddmGetStandardAllocationDriverData;
    Data->DxgkDdiOpenAllocation = Bc250WddmOpenAllocation;
    Data->DxgkDdiCloseAllocation = Bc250WddmCloseAllocation;
    Data->DxgkDdiBuildPagingBuffer = Bc250WddmBuildPagingBuffer;
    // Both submission DDIs, routed to the same completion: SubmitCommandVirtual is what a GpuMmu context uses, and
    // SubmitCommand is what a paging buffer arrives on (hContext NULL). Which one dxgkrnl uses for what is logged.
    Data->DxgkDdiSubmitCommand = Bc250WddmSubmitCommand;
    Data->DxgkDdiSubmitCommandVirtual = Bc250WddmSubmitCommandVirtual;
    Data->DxgkDdiPreemptCommand = Bc250WddmPreemptCommand;
    Data->DxgkDdiResetFromTimeout = Bc250WddmResetFromTimeout;
    Data->DxgkDdiRestartFromTimeout = Bc250WddmRestartFromTimeout;
    // SupportPerEngineTDR = 1 obliges the table to carry all three.
    Data->DxgkDdiQueryDependentEngineGroup = Bc250WddmQueryDependentEngineGroup;
    Data->DxgkDdiQueryEngineStatus = Bc250WddmQueryEngineStatus;
    Data->DxgkDdiResetEngine = Bc250WddmResetEngine;
    Data->DxgkDdiCollectDbgInfo = Bc250WddmCollectDbgInfo;              // Level Zero, as per-engine TDR requires
    Data->DxgkDdiSetStablePowerState = Bc250WddmSetStablePowerState;    // dxgkrnl wants it wherever CalibrateGpuClock is
    Data->DxgkDdiCalibrateGpuClock = Bc250WddmCalibrateGpuClock;
    Data->DxgkDdiFormatHistoryBuffer = Bc250WddmFormatHistoryBuffer;
    Data->DxgkDdiPresent = Bc250WddmPresent;
    // HLK gap G1. The initialization page names DxgkDdiRenderKm, which is the physical-addressing
    // entry point; DXGKDDI_RENDERGDI is the one "used when submitting ... GDI commands for contexts
    // that support virtual addressing", and every context of this adapter has virtual addressing.
    // It is in the table whatever the capability answer is, and reports nothing while the
    // capability bit is clear, because dxgkrnl calls it only for a driver that set the bit.
    Data->DxgkDdiRenderGdi = Bc250WddmRenderGdi;
    // dxgkrnl refuses SupportKernelModeCommandBuffer without it; no call is expected (Bc250WddmRenderKm).
    Data->DxgkDdiRenderKm = Bc250WddmRenderKm;
    Data->DxgkDdiSetVidPnSourceAddress = Bc250WddmSetVidPnSourceAddress;
    // The other half of the flip contract. Claiming FlipOnVSyncMmIo without these leaves dxgkrnl no way to
    // switch the VSync on and no way to ask where the beam is, and a queued flip is then never retired.
    // ControlInterrupt2 (WDDM 1.3) pairs with SchedulingCaps.VSyncPowerSaveAware (BD-439).
    Data->DxgkDdiControlInterrupt = Bc250WddmControlInterrupt;
    Data->DxgkDdiControlInterrupt2 = Bc250WddmControlInterrupt2;
    Data->DxgkDdiGetScanLine = Bc250WddmGetScanLine;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // BD-223: plane 0 of the multiplane-overlay DDIs, both in the WDDM 2.0 block of the table. dxgkrnl calls them only
    // for a start whose DRIVERCAPS says SupportMultiPlaneOverlay (LabScaledPlane bit 0, WddmDriverCaps).
    Data->DxgkDdiCheckMultiPlaneOverlaySupport2 = Bc250WddmCheckMultiPlaneOverlaySupport2;
    Data->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2 = Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay2;
#endif
#if BC250_WDDM_REPORTED_LEVEL >= 0x2100
    // BD-307: from WDDMVersion 2.1 the graphics kernel flips plane 0 through the MPO3 DDI, also without the MPO cap,
    // and does not test the member first (0x139/0xA in the CddDisable path, 2026-11-05). Plane 0 only; see the block
    // above Bc250WddmCheckMultiPlaneOverlaySupport3. tools/wddm_contract_check rule R47 holds the three together.
    Data->DxgkDdiCheckMultiPlaneOverlaySupport3 = Bc250WddmCheckMultiPlaneOverlaySupport3;
    Data->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3;
    Data->DxgkDdiPostMultiPlaneOverlayPresent = Bc250WddmPostMultiPlaneOverlayPresent;
#else
    // A WDDMVersion 2.0 image: dxgkrnl reads no 2.1 member. The three stay compiled, and are used here only so that
    // an unused static function does not stop the build.
    (void)Bc250WddmCheckMultiPlaneOverlaySupport3;
    (void)Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3;
    (void)Bc250WddmPostMultiPlaneOverlayPresent;
#endif

#if BC250_WDDM_REPORTED_LEVEL >= 0x2200
    // BD-223 (T004): from WDDMVersion 2.2 the graphics kernel takes the multiplane overlay capabilities from these
    // two DDIs instead of the compositor's user-mode entries. Both flavours: the answers are what the check admits,
    // so they are true in either. tools/wddm_contract_check rule R49 holds them together with the level.
    Data->DxgkDdiGetMultiPlaneOverlayCaps = Bc250WddmGetMultiplaneOverlayCaps;
    Data->DxgkDdiGetPostCompositionCaps = Bc250WddmGetPostCompositionCaps;
#else
    // A bisection image below 2.2: dxgkrnl asks neither DDI. They stay compiled and are used here only so that an
    // unused static function does not stop the build.
    (void)Bc250WddmGetMultiplaneOverlayCaps;
    (void)Bc250WddmGetPostCompositionCaps;
#endif

#if BC250_WDDM_REPORTED_LEVEL >= 0x2200 && \
    (BC250_DCN_SET_TIMINGS_ANY_PROVEN || (BC250_DCN_SET_TIMINGS_ANY_WITNESS && defined(AMDGPU_WDDM_LAB_FLAVOUR)))
    // WDDM 2.2 path-commit and connection-change DDIs (docs/archive/design/set-timings-from-vidpn.md). Lab flavour only
    // while the display IP row is WITNESS (dcn_caps.h); both flavours once a lab run promotes the row to PROVEN.
    // tools/wddm_contract_check rule R55 holds all three together from 2.2.
    Data->DxgkDdiSetTimingsFromVidPn = Bc250WddmTracedSetTimingsFromVidPn;
    Data->DxgkDdiDisplayDetectControl = Bc250WddmTracedDisplayDetectControl;
    Data->DxgkDdiQueryConnectionChange = Bc250WddmTracedQueryConnectionChange;
#else
    (void)Bc250WddmTracedSetTimingsFromVidPn;
    (void)Bc250WddmTracedDisplayDetectControl;
    (void)Bc250WddmTracedQueryConnectionChange;
#endif

#if BC250_WDDM_REPORTED_LEVEL >= 0x2500 && \
    (BC250_DCN_HDR10_ANY_PROVEN || (BC250_DCN_HDR10_ANY_WITNESS && defined(AMDGPU_WDDM_LAB_FLAVOUR)))
    // Wave D1c: WDDM 2.2/2.5 HDR10 target gamma & adjusted colorimetry DDIs (lab flavour while Hdr10 is WITNESS).
    Data->DxgkDdiSetTargetGamma = Bc250WddmTracedSetTargetGamma;
    Data->DxgkDdiSetTargetAdjustedColorimetry2 = Bc250WddmTracedSetTargetAdjustedColorimetry2;
#else
    (void)Bc250WddmTracedSetTargetGamma;
    (void)Bc250WddmTracedSetTargetAdjustedColorimetry2;
#endif

#if BC250_WDDM_REPORTED_LEVEL >= 0x2400
    // WDDM 2.4/2.9 IOMMU exclusive-access pair (wddm29_iommu_bridge.h). Pre-start/stopped transitions succeed
    // with zero MMIO; started-adapter quiesce fails closed until BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED == 1.
    Data->DxgkDdiBeginExclusiveAccess = Bc250WddmBeginExclusiveAccess;
    Data->DxgkDdiEndExclusiveAccess = Bc250WddmEndExclusiveAccess;
#else
    (void)Bc250WddmBeginExclusiveAccess;
    (void)Bc250WddmEndExclusiveAccess;
#endif

#if BC250_WDDM_REPORTED_LEVEL >= 0x2600
    // WDDM 2.6 makes the black box a requirement (HLK job 26c574db): dxgkrnl asks it after a failed AddDevice or
    // StartDevice and for a black screen. A level-zero DDI, valid before any start (diag_collect.c).
    // tools/wddm_contract_check rule R54 holds it from 2.6. The one 2.6 member set; the list below is the rest.
    Data->DxgkDdiCollectDiagnosticInfo = Bc250CollectDiagnosticInfo;
#endif

    // Left NULL on purpose: Patch and Render (physical addressing only), QueryCurrentFence, RecommendVidPnTopology,
    // StopCapture, every overlay and multi-plane member but the MPO3 trio above (in the release flavour; BD-223 sets
    // the two MPO2 members in the lab one), LinkDevice, SetDisplayPrivateDriverFormat,
    // CancelCommand (CancelCommandAware = 0), MapCpuHostAperture and
    // UnmapCpuHostAperture (no host aperture), SetVideoProtectedRegion, and everything the 2.1-3.1 headers append
    // after SetStablePowerState: the hardware-queue and hardware-scheduling DDIs (no HWS), the native-fence and
    // doorbell DDIs (no native fence, no user-mode submission), the flip-queue DDIs, SetTargetAdjustedColorimetry (v1;
    // SetTargetGamma and SetTargetAdjustedColorimetry2 are wired above in lab flavour while Hdr10 is WITNESS), and the
    // diagnostic DDIs, which dxgkrnl requires in
    // pairs (QueryDiagnosticTypesSupport with ControlDiagnosticReporting, from WDDMVersion 2.4). The interface
    // version alone obliges none of them. WDDMVersion 2.4 and higher obliges one tail member that the static load
    // reading did not find, because dxgkrnl tests it at monitor arrival and not at load: UpdateMonitorLinkInfo,
    // which the table fills above (lab arm 1 of 352c4210 failed StartDevice without it). The WHCP requirements are a
    // separate list (BD-307).
    // ControlEtwLogging,
    // NotifyAcpiEvent, SetPalette, NotifySurpriseRemoval, SetPowerComponentFState,
    // PowerRuntimeControlRequest and PowerRuntimeSetDeviceHandle stay NULL exactly as they are in the
    // display-only table today. ControlInterrupt, ControlInterrupt2, GetScanLine and GetChildContainerId are **not**
    // in this list any more: the flip path above sets the first three, and step 4 of DP audio sets the fourth. Nor are
    // the per-engine TDR set, CollectDbgInfo and SetStablePowerState (0.7.4).
    WddmCheckReserved(Data);
}
