/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// GPU_PHYSICAL updates now pass through VidMmEncodePageTable and the SDMA builder
// after the first engine RUN. The CPU routine below remains for CPU_VIRTUAL and
// the serialized pre-RUN bootstrap. Internal status propagates mapping failures.
// VidMm's page tables (milestone M7, ADR 0008 stage B). dxgmms2 keeps a four-level page table per process in the
// local segment and asks the driver to fill it: BuildPagingBuffer operation 11 (UpdatePageTable) carries DXGK_PTEs,
// this file turns each into the entry the GPU's walker reads (driver/shim/bc250_pte.c, amdgpu's flags) and, behind
// its own gate, writes it into the table page through the CPU - the carve-out is reachable by physical address
// (facts M31), so there is no paging packet to build and the paging buffer stays empty, as in stage A.
//
//   <service key>\Parameters
//     EnableGpuVa  REG_DWORD  0 = PLAN: translate, count and log, write nothing (default).
//                             1 = write the translated entries into VidMm's page table pages. Needs EnableVram and
//                                 EnableVramWrite. No VMID is pointed at those tables in stage B: nothing walks them
//                                 but the witness (bc250rd reading VRAM), so a wrong entry costs a wrong reading.
//
// The three questions bc250_pte.h leaves open (units of PageAddress, the id of system memory, which level is the
// leaf) were answered by PLAN's log before the first write (E18 run 001, see VidMmStartLayout): raw Flags and PageAddress of the first calls of every
// level, and the first entry of every segment id that shows up. Co nagle, to po diable (haste is the devil's work).
#include "bc250kmd.h"
#include "bc250_dma.h"
#include "bc250_pte.h"
#include "memory_limits.h"
#include "paging_pt_shadow.h"
#include "paging_aperture_state.h"

#define BC250_VIDMM_SHADOW_TAG 'sV2B'
// WDDM2 system paging process VA is fixed at1GiB (MS System Paging Process).
#define BC250_VIDMM_PAGING_VA_BYTES (1ull<<30)

#define BC250_VIDMM_LEVELS 4u
#define BC250_VIDMM_PTES 512u
#define BC250_VIDMM_LOG_CALLS 4             // first calls of each level that reach the log
#define BC250_VIDMM_LOG_REFUSALS 6
#define BC250_VIDMM_SEGMENT_IDS 32u         // DXGK_PTE.Segment is five bits wide

// wddm.c rounds the segment base and the placement with these; the translation accepts exactly these pages.
C_ASSERT(BC250_VIDMM_HUGE_PAGE_BYTES == BC250_PTE_HUGE_PAGE_BYTES);
C_ASSERT(BC250_VIDMM_GIANT_PAGE_BYTES == BC250_PTE_GIANT_PAGE_BYTES);
// A 64 KiB page table: 32 entries, each 16 slots of the 512-entry table page (bc250_pte.h).
C_ASSERT(BC250_VIDMM_PAGE_64K_SLOTS == BC250_PTE_64K_SLOTS);
C_ASSERT(BC250_VIDMM_PAGE_64K_BYTES == (1ull << BC250_PTE_LARGE_PAGE_SHIFT));
C_ASSERT(BC250_PTE_64K_TABLE_ENTRIES * BC250_PTE_64K_SLOTS == BC250_VIDMM_PTES);

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
// Per-context root page table cache (populated at <= DISPATCH_LEVEL by VidMmSetRootPageTable and at
// PASSIVE_LEVEL by CPU_VIRTUAL level-3 initialization) for CPU page-table copy and Phoenix virtual paging.
// Allocated only when starting a Phoenix adapter so BC-250 pays 0 bytes, 0 spinlocks, and 0 scans.
typedef struct _BC250_VIDMM_PHOENIX_ROOTS {
    ULONGLONG SegmentGpuBase;               // GPU MC base of table segment offset 0 (0 if unknown)
    KSPIN_LOCK RootMapLock;
    ULONGLONG PagingRootPhysical;
    struct {
        HANDLE Context;
        ULONGLONG RootPhysical;
    } RootMap[256];
    ULONG RootMapNext;
} BC250_VIDMM_PHOENIX_ROOTS;
#endif

typedef struct _BC250_VIDMM {
    PAGING_APERTURE_STATE Aperture;
    PAGING_PT_SHADOW_SLOT GraphScratch; // shared only under exclusive CpuUpdateLock; never kernel-stack storage
    PAGING_PT_SHADOW Shadow;             // logical construction state, pinned paging tables only
    EX_PUSH_LOCK CpuUpdateLock;             // serializes the embedded CPU snapshot
    ULONGLONG CpuEntries[BC250_VIDMM_PTES]; // no allocation in BuildPagingBuffer
    BOOLEAN Ready;                          // the segment is known: translation means something
    BOOLEAN Write;                          // EnableGpuVa = 1 and VRAM writes allowed
    ULONGLONG SegmentPhysical;              // system physical address of segment offset 0
    ULONGLONG SegmentLength;
    PUCHAR SegmentMapping;                  // NC mapping retained from start through CPU-reader drain
    struct bc250_pte_context Pte;
    volatile LONG Calls[BC250_VIDMM_LEVELS];
    volatile LONG CpuCalls, GpuCalls;       // by update mode: CPU_VIRTUAL (the paging process) and GPU_PHYSICAL
    volatile LONG64 Entries[BC250_VIDMM_LEVELS];
    volatile LONG64 Valid[BC250_VIDMM_LEVELS];
    volatile LONG64 Written;
    volatile LONG64 EncodedZero[BC250_VIDMM_LEVELS][2]; // indexed by Windows Valid bit
    // Encoding attempts, not unique pages or GPU retirement. Domains: system,
    // application local, table local. Aggregate once per callback/slice below.
    volatile LONG64 EncodedCoherent[BC250_VIDMM_LEVELS][3];
    volatile LONG64 EncodedNoncoherent[BC250_VIDMM_LEVELS][3];
    volatile LONG64 EncodedSnoopMismatch[BC250_VIDMM_LEVELS][3];
    volatile LONG Refused;
    volatile LONG BadCalls;
    // Memory manager stage 1d (0.7.216.8). SegmentSeen was declared and printed but never counted. It now
    // counts valid, non-Zero encodings by the DXGK_PTE.Segment the OS named, with the same observation
    // semantics as EncodedCoherent (GPU slices can count again at logical publication). This replaces the
    // report's "aperture bucket" for the EncodedCoherent family: those count successful encodings only, and
    // bc250_pte_from_dxgk_level refuses every segment that is not system, VRAM or table, so their "application
    // local" bucket can only hold segment 1. A PTE naming the aperture (2) is a refusal, counted below.
    // DXGK_PTE.Segment names where the page is located, zero being system memory (d3dukmdt.h WDK 26100,
    // _DXGK_PTE), so pages of an aperture-segment allocation are expected as segment 0.
    volatile LONG64 SegmentSeen[BC250_VIDMM_SEGMENT_IDS];
    // Encodings bc250_pte_from_dxgk_level refused, by the segment the entry named. The CPU path counted them in
    // Refused; the GPU path (VidMmEncodePageTable) returned FALSE and counted nothing.
    volatile LONG64 RefusedSegment[BC250_VIDMM_SEGMENT_IDS];
    // Directory entries with LargePage, by level: 2 MiB pages at level 1, 1 GiB pages at level 2. Encoded counts
    // valid encodings, with the same observation semantics as EncodedCoherent. Refused counts every refusal of an
    // entry with LargePage above the leaf, so a request this start cannot map is visible whatever its level.
    volatile LONG64 EncodedLarge[BC250_VIDMM_LEVELS];
    volatile LONG64 RefusedLarge[BC250_VIDMM_LEVELS];
    volatile LONG GpuRefused;
    volatile LONG Roots;
    // 64 KiB page tables (Pte.system_64k, a start with Device->SystemPages64K). All but the last three are counted
    // at publication (VidMmNotePublished, under the exclusive CpuUpdateLock): once for each published slice and
    // in VidMm's order, so they are not the repeated observations of the Encoded counters above.
    //   Updates64K        published level 0 slices with Use64KBPages
    //   Pages64KFragment  valid entries written as 16 leaves with fragment 4 (a 64 KiB host page)
    //   Pages64KPlain     valid entries written as 16 leaves without a fragment (not host memory, or not aligned)
    //   Pages64KZero      Zero entries: 16 PRT leaves (a reserved range)
    //   Pages64KInvalid   invalid entries: an unmap, or the fill of a new table
    //   Tables64K         table pages that took a 64 KiB update while not marked (see Table64K)
    //   Tables64KSplit    marked table pages that took a 4 KB update: VidMm's conversion to a 4 KB table
    //   Tables64KReused   marked table pages that were filled or took the first update of a new 4 KB table
    //   Level1Tables64K   level 1 entries with PageTablePageSize = 64 KB (an observation, as EncodedLarge)
    //   Refused64K        refused entries and calls with Use64KBPages, on any start
    //   Asked64K          encode calls with Use64KBPages, on any start and before any check: each pass of a
    //                     multipass GPU update is one. Far above Updates64K: updates that are built again and
    //                     again and never published
    //   Copies64K         CopyPageTableEntries ranges committed between two 64 KiB tables (16 hardware slots/entry)
    //   Copies64KRefused  CopyPageTableEntries ranges refused (mismatched 64 KiB/4 KB tables or unaligned 64 KiB copy)
    volatile LONG64 Updates64K, Pages64KFragment, Pages64KPlain, Pages64KZero, Pages64KInvalid;
    volatile LONG64 Tables64K, Tables64KSplit, Tables64KReused;
    volatile LONG64 Level1Tables64K, Refused64K, Copies64K, Copies64KRefused, Asked64K;
    // One bit for each page of the table segment: the page holds entries of a 64 KiB update. Set and cleared
    // under the exclusive CpuUpdateLock. NULL unless Pte.system_64k and Write. It feeds the counters above and
    // the 64 KiB CopyPageTableEntries slot stride (VidMmCopyPageTableSlots, VidMmCommitPagingCopy).
    RTL_BITMAP Table64K;
    PULONG Table64KBits;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    BC250_VIDMM_PHOENIX_ROOTS* PhoenixRoots; // non-NULL only on Phoenix adapters
#endif
} BC250_VIDMM;

BOOLEAN VidMmSystemMtypeUc(_In_ const BC250_DEVICE* Device)
{
    if (Device == NULL || Device->VidMm == NULL) return FALSE;
    return Device->VidMm->Pte.system_mtype_uc != 0u ? TRUE : FALSE;
}

// dxgmms2 numbers the levels from the leaf: level 0 names pages, everything above names a lower table
// (bc250_pte.h question 3; the GPU virtual address page of the WDK documentation), or with LargePage the memory
// of the lower level's range. Both encoders give the level to bc250_pte_from_dxgk_level as VidMm sent it.

// One past the highest byte of RAM the OS owns: a host page named above that is refused, not translated. 0 (do not
// check) if the OS will not say. PASSIVE_LEVEL.
static ULONGLONG VidMmSystemLimit(void)
{
    PPHYSICAL_MEMORY_RANGE ranges = MmGetPhysicalMemoryRanges();
    ULONGLONG limit = 0;
    ULONG i;

    if (ranges == NULL) return 0;
    for (i = 0; ranges[i].BaseAddress.QuadPart != 0 || ranges[i].NumberOfBytes.QuadPart != 0; i++)
    {
        ULONGLONG end = (ULONGLONG)ranges[i].BaseAddress.QuadPart + (ULONGLONG)ranges[i].NumberOfBytes.QuadPart;
        if (end > limit) limit = end;
    }
    ExFreePool(ranges);
    return limit;
}

// The large-page half of the translation context, from the layout of this start. Pte->vram_base is already the
// physical address of the segment base. With Device->LargePageLayout, WddmMemoryLayout starts the segment on a 1 GiB
// physical boundary (GIANT) or on a 2 MiB one (HUGE), and with Device->LargePages the GpuMmu caps report
// LargePageSupported (wddm.c). If the base is not aligned, VidMm's aligned segment offsets are not aligned addresses:
// fail the start, instead of refusing every large page later. A layout value that is none of the three fails the
// start as well, and so do large pages without a layout.
//   On the HUGE layout only level 1 is a large page (huge_pages_only): the base promises 2 MiB and no more, and the
// cap has no bit that says so to VidMm. The GPU address of the base is checked with the physical one, as
// WddmMemoryLayout checked it: the two must be on 2 MiB together. The host test extracts this function
// (driver/kmd/test/generate_vram_geometry_test.py).
static NTSTATUS VidMmLargePageContext(_In_ const BC250_DEVICE* Device, ULONGLONG SegmentOffset,
                                      _Inout_ struct bc250_pte_context* Pte)
{
    Pte->large_pages = 0;
    Pte->huge_pages_only = 0;
    if (Device->LargePageLayout == BC250_LARGE_PAGE_LAYOUT_GIANT) {
        if ((Pte->vram_base & (BC250_VIDMM_GIANT_PAGE_BYTES-1)) != 0) return STATUS_INVALID_PARAMETER;
    } else if (Device->LargePageLayout == BC250_LARGE_PAGE_LAYOUT_HUGE) {
        if ((Pte->vram_base & (BC250_VIDMM_HUGE_PAGE_BYTES-1)) != 0 ||
            ((Device->VramMcBase + SegmentOffset) & (BC250_VIDMM_HUGE_PAGE_BYTES-1)) != 0)
            return STATUS_INVALID_PARAMETER;
    } else if (Device->LargePageLayout != BC250_LARGE_PAGE_LAYOUT_NONE) return STATUS_INVALID_PARAMETER;
    if (Device->LargePages) {
        if (Device->LargePageLayout == BC250_LARGE_PAGE_LAYOUT_NONE) return STATUS_INVALID_PARAMETER;
        Pte->large_pages = 1;
        Pte->huge_pages_only = (Device->LargePageLayout == BC250_LARGE_PAGE_LAYOUT_HUGE) ? 1u : 0u;
    }
    return STATUS_SUCCESS;
}

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static NTSTATUS VidMmInitPhoenixRoots(_In_ const BC250_DEVICE* Device, _Inout_ BC250_VIDMM* Vm,
                                      ULONGLONG TableOffset, ULONGLONG TableLength)
{
    if (Device->PhoenixKmd == NULL) return STATUS_SUCCESS;
    Vm->PhoenixRoots = (BC250_VIDMM_PHOENIX_ROOTS*)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*Vm->PhoenixRoots), BC250_VIDMM_SHADOW_TAG);
    if (Vm->PhoenixRoots == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeSpinLock(&Vm->PhoenixRoots->RootMapLock);
    if (Device->VramMcBase != 0ULL &&
        Device->VramMcBase <= MAXULONGLONG - TableOffset &&
        TableLength <= MAXULONGLONG - (Device->VramMcBase + TableOffset)) {
        Vm->PhoenixRoots->SegmentGpuBase = Device->VramMcBase + TableOffset;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN VidMmWriteEnabled(_In_ const BC250_DEVICE* Device)
{
    if (PhoenixKmdIsLiveWddm(Device)) return Device->VramWriteEnabled;
    return (GuardReadSetting(L"EnableGpuVa", 0) == 1) && Device->VramWriteEnabled;
}
#endif

NTSTATUS VidMmStartLayout(_Inout_ BC250_DEVICE* Device, ULONGLONG SegmentOffset, ULONGLONG SegmentLength, ULONG VramSegmentId,
                          ULONGLONG TableOffset, ULONGLONG TableLength, ULONG TableSegmentId)
{
    BC250_VIDMM* vm;
    if (Device == NULL) return STATUS_INVALID_PARAMETER;
    VidMmStop(Device);
    (void)InterlockedCompareExchange64(&Device->VidMmPteGen, 1, 0);
    if (!Device->FullWddm || !Device->VramEnabled || SegmentLength == 0) return STATUS_SUCCESS;
    if (((SegmentOffset|SegmentLength) & (PAGE_SIZE-1)) != 0 ||
        SegmentOffset > Device->VramLength || SegmentLength > Device->VramLength-SegmentOffset ||
        (ULONGLONG)(SIZE_T)SegmentLength != SegmentLength ||
        (ULONGLONG)Device->VramPhysical.QuadPart > MAXULONGLONG-SegmentOffset-SegmentLength)
        return STATUS_INVALID_PARAMETER;

    if (!TableLength || ((TableOffset|TableLength)&(PAGE_SIZE-1))!=0 ||
        TableOffset>Device->VramLength || TableLength>Device->VramLength-TableOffset ||
        (ULONGLONG)(SIZE_T)TableLength!=TableLength ||
        (ULONGLONG)Device->VramPhysical.QuadPart>MAXULONGLONG-TableOffset-TableLength ||
        VramSegmentId==0 || VramSegmentId>31 || TableSegmentId==0 || TableSegmentId>31)
        return STATUS_INVALID_PARAMETER;
    if (TableSegmentId==VramSegmentId) {
        if (TableOffset!=SegmentOffset || TableLength!=SegmentLength) return STATUS_INVALID_PARAMETER;
    } else if (TableOffset<SegmentOffset+SegmentLength && SegmentOffset<TableOffset+TableLength)
        return STATUS_INVALID_PARAMETER;
    vm = (BC250_VIDMM*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*vm), BC250_VIDMM_SHADOW_TAG);
    if (vm == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    ExInitializePushLock(&vm->CpuUpdateLock);
    Device->VidMm = vm;
    // SegmentMapping covers table storage only. Application leaf addresses are
    // independently bounded by Pte.vram_base/vram_size below.
    vm->SegmentPhysical = (ULONGLONG)Device->VramPhysical.QuadPart + TableOffset;
    vm->SegmentLength = TableLength;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (!NT_SUCCESS(VidMmInitPhoenixRoots(Device, vm, TableOffset, TableLength))) {
        VidMmStop(Device);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
#endif
    // Settled by E18 run 001: PageAddress is a page frame number (a level 1 entry 0x1FD732 names the level 0 table at
    // segment offset 0x1FD732000), host memory is segment 0, level 0 is the leaf and level 3 the root.
    vm->Pte.units = BC250_PTE_ADDR_PAGES;
    vm->Pte.aperture = BC250_PTE_VM;
    vm->Pte.system_segment = 0;
    vm->Pte.vram_segment = VramSegmentId;
    // The walker wants physical addresses for VRAM pages and tables, not MC ones: amdgpu converts with
    // amdgpu_gmc_vram_mc2pa() (mc - vram_start + vram_base_offset) in gmc_v10_0_get_vm_pde()/get_vm_pte(), and
    // vram_base_offset is the FB offset register, which is what vram.c keeps as VramPhysical.
    vm->Pte.vram_base = (ULONGLONG)Device->VramPhysical.QuadPart + SegmentOffset;
    vm->Pte.vram_size = SegmentLength;
    if (TableSegmentId!=VramSegmentId) {
        vm->Pte.table_segment=TableSegmentId;
        vm->Pte.table_base=vm->SegmentPhysical;
        vm->Pte.table_size=TableLength;
    }
    {
        NTSTATUS large = VidMmLargePageContext(Device, SegmentOffset, &vm->Pte);
        if (!NT_SUCCESS(large)) { VidMmStop(Device); return large; }
    }
    vm->Pte.dma_remapped = Device->DmaRemappingActive ? 1u : 0u;
    vm->Pte.dma_addr_bits = Device->Profile != NULL ? Device->Profile->DmaAddressBits : 0u;
    vm->Pte.system_limit = Device->DmaRemappingActive
        ? Bc250VidMmSystemLimit(1, 0ull)
        : Bc250VidMmSystemLimit(0, VidMmSystemLimit());
    // 64 KiB host pages need no layout: a host page arrives as its own physical address (bc250_pte.h).
    if (Device->SystemPages64K) vm->Pte.system_64k = 1;
    // GFX11+ (e.g. Phoenix GC 11.0.1): Linux gmc_v11_0_get_vm_pte() defaults VM pages to MTYPE_NC
    // and selects MTYPE_UC for COHERENT/UNCACHED/GL2_BYPASS BOs. Because WDDM DXGK_PTE carries no
    // per-BO MTYPE bits, mark system/GTT leaves MTYPE_UC so GTT host-coherent / GL2_BYPASS BOs
    // (e.g. gang_sem_bo) bypass GL2 cleanly while Segment 1 VRAM retains MTYPE_NC (BC-250 stays 0).
    if (Device->Profile != NULL && Device->Profile->GcVersion >= BC250_IP_VERSION(11, 0, 0))
        vm->Pte.system_mtype_uc = 1u;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    vm->Write = VidMmWriteEnabled(Device);
#else
    vm->Write = (GuardReadSetting(L"EnableGpuVa", 0) == 1) && Device->VramWriteEnabled;
#endif
    // Page-table update/walk paths must not allocate a mapping while building
    // DMA. Establish the bounded table extent once at start.
    if (vm->Write) {
        PHYSICAL_ADDRESS physical;
        unsigned tables=PagingPtShadowTableCount(BC250_VIDMM_PAGING_VA_BYTES,BC250_VIDMM_LEVELS);
        unsigned slots=tables*2u+1u; // <=50% occupancy; no growth during paging callbacks
        PAGING_PT_SHADOW_SLOT* storage;
        if (tables==0) { VidMmStop(Device); return STATUS_INVALID_PARAMETER; }
        storage=(PAGING_PT_SHADOW_SLOT*)ExAllocatePool2(POOL_FLAG_PAGED,
            (SIZE_T)slots*sizeof(*storage),BC250_VIDMM_SHADOW_TAG);
        if (storage==NULL) { VidMmStop(Device); return STATUS_INSUFFICIENT_RESOURCES; }
        (void)PagingPtShadowInit(&vm->Shadow,storage,slots);
        GuardLog("vidmm: logical paging state %u tables, %u slots, %llu bytes reserved",tables,slots,
                 (ULONGLONG)((SIZE_T)slots*sizeof(*storage)));
        physical.QuadPart = (LONGLONG)vm->SegmentPhysical;
        vm->SegmentMapping = (PUCHAR)MmMapIoSpaceEx(physical,(SIZE_T)TableLength,PAGE_READWRITE|PAGE_NOCACHE);
        if (vm->SegmentMapping == NULL) {
            VidMmStop(Device);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (vm->Pte.system_64k) {
            // One bit for each table page: 2 KiB for the largest table segment (64 MiB). Without it the start
            // has no 64 KiB pages rather than 64 KiB pages it cannot account for.
            const ULONG pages=(ULONG)(TableLength/PAGE_SIZE);
            const SIZE_T bytes=(((SIZE_T)pages+63)/64)*sizeof(ULONGLONG);   // RtlCheckBit reads 64-bit words
            vm->Table64KBits=(PULONG)ExAllocatePool2(POOL_FLAG_PAGED,bytes,BC250_VIDMM_SHADOW_TAG);
            if (vm->Table64KBits==NULL) {
                VidMmStop(Device);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            RtlInitializeBitMap(&vm->Table64K,vm->Table64KBits,pages);
        }
    }
    if (vm->Write && Device->WddmAperture.bytes) {
        // One shadow entry per page of this start's aperture (ApertureSegmentMegabytes): 768 KiB of paged
        // pool at the 384 MiB default, 512 KiB at 256. PagingApertureStateInit refuses a size it cannot hold.
        unsigned pages=(unsigned)(Device->WddmAperture.bytes/PAGE_SIZE);
        ULONGLONG* storage=(ULONGLONG*)ExAllocatePool2(POOL_FLAG_PAGED,
            (SIZE_T)pages*sizeof(ULONGLONG),BC250_VIDMM_SHADOW_TAG);
        if (!storage) { VidMmStop(Device); return STATUS_INSUFFICIENT_RESOURCES; }
        if (!PagingApertureStateInit(&vm->Aperture,&Device->WddmAperture,storage,pages)) {
            ExFreePoolWithTag(storage,BC250_VIDMM_SHADOW_TAG);
            VidMmStop(Device);
            return STATUS_INVALID_PARAMETER;
        }
    }
    vm->Ready = TRUE;
    if (Device->DmaRemappingActive) {
        GuardLog("vidmm: table seg %u at 0x%llX + 0x%llX, host DMA-remapped (%u-bit), updates %s",
                 TableSegmentId, vm->SegmentPhysical, TableLength,
                 vm->Pte.dma_addr_bits ? vm->Pte.dma_addr_bits : 48u,
                 vm->Write ? "WRITTEN" : "plan only");
    } else {
        GuardLog("vidmm: table segment %u at physical 0x%llX + 0x%llX, host memory below 0x%llX, updates are %s", TableSegmentId,
                 vm->SegmentPhysical, TableLength, vm->Pte.system_limit,
                 vm->Write ? "WRITTEN" : "planned only (EnableGpuVa closed)");
    }
    GuardLog("vidmm: VRAM segment %u at physical 0x%llX + 0x%llX, large pages %s", VramSegmentId, vm->Pte.vram_base,
             vm->Pte.vram_size, !vm->Pte.large_pages ? "off" :
             vm->Pte.huge_pages_only ? "2 MiB at level 1 only (base on 2 MiB)" : "2 MiB at level 1 and 1 GiB at level 2");
    // Only on a start that asked for them: the two lines above are those of every earlier driver.
    if (vm->Pte.system_64k)
        GuardLog("vidmm: 64 KiB host pages on: a 64 KiB table entry is 16 leaf entries, fragment 4 (%s)",
                 vm->Table64KBits ? "tables tracked" : "plan only");
    return STATUS_SUCCESS;
}

void VidMmStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_VIDMM* vm;
    if (Device == NULL) return;
    vm = Device->VidMm;
    if (vm == NULL) return;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    vm->Ready = FALSE;
    vm->Write = FALSE;
    if (vm->SegmentMapping != NULL) {
        MmUnmapIoSpace(vm->SegmentMapping,(SIZE_T)vm->SegmentLength);
        vm->SegmentMapping = NULL;
    }
    if (vm->Aperture.entries!=NULL) {
        ExFreePoolWithTag(vm->Aperture.entries,BC250_VIDMM_SHADOW_TAG);
        RtlZeroMemory(&vm->Aperture,sizeof(vm->Aperture));
    }
    if (vm->Shadow.Slots!=NULL) {
        ExFreePoolWithTag(vm->Shadow.Slots,BC250_VIDMM_SHADOW_TAG);
        RtlZeroMemory(&vm->Shadow,sizeof(vm->Shadow));
    }
    if (vm->Table64KBits!=NULL) {
        ExFreePoolWithTag(vm->Table64KBits,BC250_VIDMM_SHADOW_TAG);
        vm->Table64KBits=NULL;
        RtlZeroMemory(&vm->Table64K,sizeof(vm->Table64K));
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    Device->VidMm = NULL;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (vm->PhoenixRoots != NULL) {
        ExFreePoolWithTag(vm->PhoenixRoots, BC250_VIDMM_SHADOW_TAG);
        vm->PhoenixRoots = NULL;
    }
#endif
    ExFreePoolWithTag(vm, BC250_VIDMM_SHADOW_TAG);
}

// Called only after DMA/private capacity has been accepted, before publication.
// Copy page identities under the same lock as other logical paging state. The
// MDL is OS-owned for this callback; no pointer is retained beyond it.
NTSTATUS VidMmCommitPagingAperture(_Inout_ BC250_DEVICE* Device, const DXGKARG_BUILDPAGINGBUFFER* Build, ULONG Start, ULONG Next)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    ULONGLONG first,total,span,begin,pages[PAGING_APERTURE_BATCH_PAGES];
    ULONG count,i;
    PMDL mdl=NULL;
    BOOLEAN unmap;
    unsigned dmaBits;
    ULONGLONG addrMask;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    if (!vm) return STATUS_DEVICE_NOT_READY;
    if (!Build || Next<=Start || Next-Start>PAGING_APERTURE_BATCH_PAGES) return status;
    dmaBits=Bc250DeviceProfileDmaAddressBits(Device->Profile);
    addrMask=Bc250ApertureValidAddrMask(dmaBits);
    count=Next-Start;unmap=Build->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;
    if (unmap) {
        if (Build->UnmapApertureSegment.SegmentId!=BC250_WDDM_SEGMENT_APERTURE) return status;
        first=Build->UnmapApertureSegment.OffsetInPages;
        total=Build->UnmapApertureSegment.NumberOfPages;
        if (!Bc250DmaPageAddressValid((ULONGLONG)Build->UnmapApertureSegment.DummyPage.QuadPart, dmaBits))
            return status;
    } else if (Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT) {
        if (Build->MapApertureSegment.SegmentId!=BC250_WDDM_SEGMENT_APERTURE ||
            Build->MapApertureSegment.Flags.Reserved != 0) return status;
        first=Build->MapApertureSegment.OffsetInPages;
        total=Build->MapApertureSegment.NumberOfPages;
        mdl=Build->MapApertureSegment.pMdl;
        if (!mdl || !MmGetMdlByteCount(mdl)) return status;
        begin=MmGetMdlByteOffset(mdl);
        if (begin>=PAGE_SIZE) return status;
        span=(begin+(ULONGLONG)MmGetMdlByteCount(mdl)+PAGE_SIZE-1)>>PAGE_SHIFT;
        if (Build->MapApertureSegment.MdlOffset>span ||
            Next>span-Build->MapApertureSegment.MdlOffset) return status;
        for (i=0;i<count;i++) {
            ULONGLONG pfn=MmGetMdlPfnArray(mdl)[Build->MapApertureSegment.MdlOffset+Start+i];
            if (pfn>(MAXULONGLONG>>PAGE_SHIFT)) return status;
            pages[i]=pfn<<PAGE_SHIFT;
        }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
    } else if (Build->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT2) {
        if (Build->MapApertureSegment2.SegmentId!=BC250_WDDM_SEGMENT_APERTURE ||
            Build->MapApertureSegment2.Flags.Reserved != 0) return status;
        first=Build->MapApertureSegment2.OffsetInPages;
        total=Build->MapApertureSegment2.NumberOfPages;
        if (Build->MapApertureSegment2.AdlOffset > Build->MapApertureSegment2.Adl.PageCount ||
            total > (ULONGLONG)(Build->MapApertureSegment2.Adl.PageCount - Build->MapApertureSegment2.AdlOffset))
            return status;
        for (i=0;i<count;i++) {
            if (!Bc250DmaAdlPage(&Build->MapApertureSegment2.Adl,
                    Build->MapApertureSegment2.AdlOffset, Start+i, &pages[i]))
                return status;
        }
#endif
    } else return status;
    if (Next>total) return status;
    KeEnterCriticalRegion();ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    // The aperture's page count is this start's (Aperture.count, set at start and cleared at stop under this
    // lock), so the bound is read under the lock too. The state calls below check the same range again.
    if (!vm->Ready || !vm->Write) status=STATUS_DEVICE_NOT_READY;
    else if (first>=vm->Aperture.count || Next>vm->Aperture.count-first) status=STATUS_INVALID_PARAMETER;
    else if (unmap ? PagingApertureStateUnmap(&vm->Aperture,(unsigned)(first+Start),count) :
             PagingApertureStateMap(&vm->Aperture,(unsigned)(first+Start),count,pages,addrMask))
        status=STATUS_SUCCESS;
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);KeLeaveCriticalRegion();
    return status;
}

BOOLEAN VidMmResolveAperture(_In_ const BC250_DEVICE* Device, ULONGLONG Mc, ULONG Bytes, ULONGLONG* Physical)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    *Physical=0;
    if (!vm) return FALSE;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result=vm->Ready && vm->Write &&
        PagingApertureStateResolve(&vm->Aperture,Mc,Bytes,Physical);
    ExReleasePushLockShared(&vm->CpuUpdateLock);KeLeaveCriticalRegion();
    return result;
}

BOOLEAN VidMmApertureRangeValid(_In_ const BC250_DEVICE* Device, ULONGLONG Mc, ULONGLONG Bytes)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    ULONGLONG offset,physical;BOOLEAN result=FALSE;
    if (!vm || !Bytes || Mc>MAXULONGLONG-Bytes) return FALSE;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || Mc<vm->Aperture.aperture.mc) goto Done;
    offset=Mc-vm->Aperture.aperture.mc;
    if (offset>=vm->Aperture.aperture.bytes || Bytes>vm->Aperture.aperture.bytes-offset) goto Done;
    while (Bytes) {
        ULONG count=PAGE_SIZE-(ULONG)(Mc&(PAGE_SIZE-1));
        if (count>Bytes) count=(ULONG)Bytes;
        if (!PagingApertureStateResolve(&vm->Aperture,Mc,count,&physical)) goto Done;
        Bytes-=count;Mc+=count;
    }
    result=TRUE;
Done:
    ExReleasePushLockShared(&vm->CpuUpdateLock);KeLeaveCriticalRegion();
    return result;
}

// Count only completely validated encodings. Repeat expands to the number of
// output entries; GPU slices count only their emitted subset. Re-encoding at
// logical publication can count again, so these are observations, not residency.
// Keep interlocked work per nonempty bucket, not per PTE. No cache policy changes.
// Slots: the hardware entries of one DXGK_PTE in Entries, 16 for an update of a 64 KiB table and else 1. The
// first slot of an entry has the flags of all of them.
static void VidMmCountEncoding(BC250_VIDMM* vm, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                               ULONG Start, ULONG Count, const ULONGLONG* Entries, ULONG Slots)
{
    LONG64 coherent[3]={0},noncoherent[3]={0},mismatch[3]={0};
    LONG64 seen[BC250_VIDMM_SEGMENT_IDS]={0}; // 256 bytes, one interlocked add per named segment
    LONG64 large=0,tables64k=0;
    ULONG i,kind,level=Update->PageTableLevel,firstLarge=0;
    for(i=0;i<Count;i++) {
        const DXGK_PTE* pte=Update->pPageTableEntries+(Update->Flags.Repeat?0:Start+i);
        ULONG segment=(ULONG)((pte->Flags&BC250_DXGK_PTE_SEGMENT_MASK)>>BC250_DXGK_PTE_SEGMENT_SHIFT);
        BOOLEAN requested;
        if(pte->Flags&BC250_DXGK_PTE_ZERO) {
            ULONG valid=(pte->Flags&BC250_DXGK_PTE_VALID)?1u:0u;
            if(InterlockedIncrement64(&vm->EncodedZero[level][valid])==1)
                GuardLog("vidmm: first Zero level %u Valid %u flags 0x%llX encoded 0x%llX",
                         level,valid,pte->Flags,Entries[(SIZE_T)i*Slots]);
            continue; // PRT SNOOP is a terminal flag, not a physical cache policy.
        }
        if(!(pte->Flags&BC250_DXGK_PTE_VALID)) continue;
        if(level!=0 && (pte->Flags&BC250_DXGK_PTE_LARGEPAGE) && large++==0) firstLarge=i;
        if(level==1 && (pte->Flags&BC250_DXGK_PTE_PAGESIZE_MASK)!=0) tables64k++; // accepted: it is 64 KB
        seen[segment&(BC250_VIDMM_SEGMENT_IDS-1)]++; // the mask is the five-bit field width: no-op
        kind=segment==vm->Pte.system_segment?0u:
             (vm->Pte.table_size && segment==vm->Pte.table_segment?2u:1u);
        requested=(BOOLEAN)((pte->Flags&BC250_DXGK_PTE_CACHECOHERENT)!=0);
        if(requested)coherent[kind]++;else noncoherent[kind]++;
        if(requested!=((Entries[(SIZE_T)i*Slots]&AMDGPU_PTE_SNOOPED)!=0))mismatch[kind]++;
    }
    if(tables64k && InterlockedAdd64(&vm->Level1Tables64K,tables64k)==tables64k)
        GuardLog("vidmm: first level 1 entry of a 64 KiB page table (PageTablePageSize 1)");
    for(kind=0;kind<3;kind++) {
        if(coherent[kind])InterlockedAdd64(&vm->EncodedCoherent[level][kind],coherent[kind]);
        if(noncoherent[kind])InterlockedAdd64(&vm->EncodedNoncoherent[level][kind],noncoherent[kind]);
        if(mismatch[kind])InterlockedAdd64(&vm->EncodedSnoopMismatch[level][kind],mismatch[kind]);
    }
    for(i=0;i<BC250_VIDMM_SEGMENT_IDS;i++)
        if(seen[i])InterlockedAdd64(&vm->SegmentSeen[i],seen[i]);
    // The first large page of each level goes to the log with what VidMm sent and what the GPU will read.
    if(large && InterlockedAdd64(&vm->EncodedLarge[level],large)==large) {
        const DXGK_PTE* pte=Update->pPageTableEntries+(Update->Flags.Repeat?0:Start+firstLarge);
        GuardLog("vidmm: first large page level %u flags 0x%llX address 0x%llX entry 0x%llX",
                 level,pte->Flags,pte->PageAddress,Entries[firstLarge]);
    }
}

// A PTE bc250_pte_from_dxgk_level refused: count it by the segment it named, and log the first few with the
// path, level and raw fields. Gpu: the GPU_PHYSICAL encoder, which before 0.7.216.8 refused silently.
static void VidMmNoteRefusal(BC250_VIDMM* vm, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update, const DXGK_PTE* Pte,
                             BOOLEAN Gpu)
{
    ULONG segment=(ULONG)((Pte->Flags&BC250_DXGK_PTE_SEGMENT_MASK)>>BC250_DXGK_PTE_SEGMENT_SHIFT);
    LONG64 n=InterlockedIncrement64(&vm->RefusedSegment[segment&(BC250_VIDMM_SEGMENT_IDS-1)]);
    if (Gpu) InterlockedIncrement(&vm->GpuRefused);
    if (Update->PageTableLevel!=0 && Update->PageTableLevel<BC250_VIDMM_LEVELS && (Pte->Flags&BC250_DXGK_PTE_LARGEPAGE))
        InterlockedIncrement64(&vm->RefusedLarge[Update->PageTableLevel]);
    if (Update->Flags.Use64KBPages) InterlockedIncrement64(&vm->Refused64K);
    if (n<=BC250_VIDMM_LOG_REFUSALS && KeGetCurrentIrql()<=DISPATCH_LEVEL)
        GuardLog("vidmm: %s encoding refused level %u segment %u flags 0x%llX address 0x%llX",
                 Gpu?"GPU":"CPU",Update->PageTableLevel,segment,Pte->Flags,Pte->PageAddress);
}

// The hardware entries of one DXGK_PTE of this update: 16 for a 64 KiB page table on a start that reported
// them, else 1. An update with Use64KBPages that this returns 1 for is refused by the callers' checks.
ULONG VidMmPageTableEntrySlots(_In_ const BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update)
{
    const BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    return (vm != NULL && Update != NULL && Update->Flags.Use64KBPages && Update->PageTableLevel == 0 &&
            vm->Pte.system_64k != 0) ? BC250_VIDMM_PAGE_64K_SLOTS : 1u;
}

// An update with Use64KBPages that cannot be a 64 KiB table of this start: 64 KiB tables not reported (every
// start without the switch), a level above the leaf, or the second array of dual PTE mode, which this driver
// does not report. Counted and logged, then refused by the caller. FALSE: nothing to object to.
static BOOLEAN VidMmRefuse64K(BC250_VIDMM* vm, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update, BOOLEAN Gpu)
{
    if (!Update->Flags.Use64KBPages) return FALSE;
    InterlockedIncrement64(&vm->Asked64K);
    if (vm->Pte.system_64k && Update->PageTableLevel == 0 && Update->pPageTableEntries64KB == NULL) return FALSE;
    if (InterlockedIncrement64(&vm->Refused64K) <= BC250_VIDMM_LOG_REFUSALS && KeGetCurrentIrql()<=DISPATCH_LEVEL)
        GuardLog("vidmm: %s 64 KiB update refused: level %u start %u count %u second array %c reported %c",
                 Gpu?"GPU":"CPU",Update->PageTableLevel,Update->StartIndex,Update->NumPageTableEntries,
                 Update->pPageTableEntries64KB!=NULL?'1':'0',vm->Pte.system_64k?'1':'0');
    return TRUE;
}

// One DXGK_PTE of an update as its hardware entries: Slots is 1, or 16 for a 64 KiB table. 0 on success.
static int VidMmEncodeEntry(const BC250_VIDMM* Vm, UINT Level, ULONG Slots, const DXGK_PTE* Pte, _Out_writes_(Slots) u64* Out)
{
    u32 fragment;
    if (Slots == BC250_VIDMM_PAGE_64K_SLOTS)
        return bc250_pte_from_dxgk_64k(&Vm->Pte,Pte->Flags,Pte->PageAddress,Out,&fragment);
    return bc250_pte_from_dxgk_level(&Vm->Pte,Level,Pte->Flags,Pte->PageAddress,Out);
}

// The table page of a published level 0 slice and what it now holds. Exclusive CpuUpdateLock. Entries are the
// hardware entries of the slice (Count * Slots), Table the physical address of the table page.
static void VidMmNotePublished(BC250_VIDMM* vm, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                               ULONG Start, ULONG Count, ULONGLONG Table, const ULONGLONG* Entries, ULONG Slots)
{
    ULONG bit=MAXULONG,i;
    if (!vm->Pte.system_64k || Update->PageTableLevel != 0) return;
    if (vm->Table64KBits != NULL && Table >= vm->SegmentPhysical &&
        (Table-vm->SegmentPhysical)/PAGE_SIZE < vm->Table64K.SizeOfBitMap)
        bit=(ULONG)((Table-vm->SegmentPhysical)/PAGE_SIZE);
    if (Slots != BC250_VIDMM_PAGE_64K_SLOTS) {
        // A 4 KB update of a page that holds 64 KiB entries: VidMm converts the table (it rewrites all 512
        // entries in runs, then the level 1 entry), or the page is the storage of a new table.
        if (bit != MAXULONG && RtlCheckBit(&vm->Table64K,bit)) {
            RtlClearBit(&vm->Table64K,bit);
            if (Update->Flags.InitialUpdate) InterlockedIncrement64(&vm->Tables64KReused);
            else if (InterlockedIncrement64(&vm->Tables64KSplit) <= BC250_VIDMM_LOG_CALLS)
                GuardLog("vidmm: 64 KiB table 0x%llX converted to 4 KB entries (start %u count %u)",
                         Table,Update->StartIndex+Start,Count);
        }
        return;
    }
    {
        LONG64 fragment=0,plain=0,zero=0,invalid=0;
        for (i=0;i<Count;i++) {
            const DXGK_PTE* pte=Update->pPageTableEntries+(Update->Flags.Repeat?0:Start+i);
            const ULONGLONG first=Entries[(SIZE_T)i*Slots];
            struct bc250_pte_fields fields;
            // Read the fragment field through the shim's decoder, the single reader of the entry format that
            // the walker uses too, rather than shifting and masking bit positions here.
            bc250_pte_decode(first,BC250_PTE_LEAF,&fields);
            if (pte->Flags&BC250_DXGK_PTE_ZERO) zero++;
            else if (!(pte->Flags&BC250_DXGK_PTE_VALID)) invalid++;
            else if (fields.fragment==BC250_PTE_LARGE_PAGE_FRAG) {
                if (fragment++==0 && InterlockedCompareExchange64(&vm->Pages64KFragment,0,0)==0)
                    GuardLog("vidmm: first 64 KiB host page flags 0x%llX address 0x%llX entries 0x%llX .. 0x%llX",
                             pte->Flags,pte->PageAddress,first,Entries[(SIZE_T)i*Slots+Slots-1]);
            } else if (plain++==0 && InterlockedCompareExchange64(&vm->Pages64KPlain,0,0)==0)
                GuardLog("vidmm: first 64 KiB entry without a fragment flags 0x%llX address 0x%llX entry 0x%llX",
                         pte->Flags,pte->PageAddress,first);
        }
        InterlockedIncrement64(&vm->Updates64K);
        if (fragment) InterlockedAdd64(&vm->Pages64KFragment,fragment);
        if (plain) InterlockedAdd64(&vm->Pages64KPlain,plain);
        if (zero) InterlockedAdd64(&vm->Pages64KZero,zero);
        if (invalid) InterlockedAdd64(&vm->Pages64KInvalid,invalid);
    }
    if (bit != MAXULONG && !RtlCheckBit(&vm->Table64K,bit)) {
        RtlSetBit(&vm->Table64K,bit);
        InterlockedIncrement64(&vm->Tables64K);
    }
}

// PASSIVE_LEVEL. Immediate CPU_VIRTUAL initialization, or the serialized
// pre-RUN GPU_PHYSICAL bootstrap only. Encode a bounded snapshot before touching
// the table: a bad later entry must not leave a partly updated table. The wrapper
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static void VidMmNotePhoenixPagingRoot(_Inout_ BC250_VIDMM* Vm, BOOLEAN Cpu, UINT Level, ULONGLONG TablePhysical)
{
    KIRQL rootIrql;

    if (Vm->PhoenixRoots == NULL || !Cpu || Level != BC250_VIDMM_LEVELS - 1u) return;
    KeAcquireSpinLock(&Vm->PhoenixRoots->RootMapLock, &rootIrql);
    Vm->PhoenixRoots->PagingRootPhysical = TablePhysical;
    KeReleaseSpinLock(&Vm->PhoenixRoots->RootMapLock, rootIrql);
}
#endif

// serializes the embedded snapshot; no pool allocation or4KiB stack array here.
static NTSTATUS VidMmUpdatePageTableLocked(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    UINT level, i;
    ULONG slots, tableEntries;
    BOOLEAN cpu, logCall;
    ULONGLONG tableOffset,tablePhysical=0;
    int shadowStatus=PAGING_PT_MISSING;
    ULONGLONG* entries;
    volatile ULONGLONG* table = NULL;
    NTSTATUS status = STATUS_SUCCESS;

    if (Update == NULL) return STATUS_INVALID_PARAMETER;
    if (vm == NULL || !vm->Ready || !vm->Write || vm->SegmentLength < PAGE_SIZE) return STATUS_DEVICE_NOT_READY;
    entries = vm->CpuEntries;
    level = Update->PageTableLevel;
    cpu = Update->UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    tableOffset = cpu ? 0 : Update->PageTableAddress.GpuPhysical.SegmentOffset;
    // A 64 KiB table has 32 entries of 16 slots each; every other table 512 entries of one slot.
    slots = VidMmPageTableEntrySlots(Device, Update);
    tableEntries = BC250_VIDMM_PTES / slots;
    if (level >= BC250_VIDMM_LEVELS || VidMmRefuse64K(vm, Update, FALSE) ||
        Update->pPageTableEntries == NULL || Update->NumPageTableEntries == 0 ||
        Update->StartIndex >= tableEntries ||
        Update->NumPageTableEntries > tableEntries - Update->StartIndex ||
        (cpu ? (Update->PageTableAddress.CpuVirtual == NULL ||
                ((ULONG_PTR)Update->PageTableAddress.CpuVirtual & (PAGE_SIZE-1)) != 0) :
               (Update->UpdateMode != DXGK_PAGETABLEUPDATE_GPU_PHYSICAL ||
                Update->PageTableAddress.GpuPhysical.SegmentId != (vm->Pte.table_size ? vm->Pte.table_segment : vm->Pte.vram_segment) ||
                (tableOffset & (PAGE_SIZE-1)) != 0 || tableOffset > vm->SegmentLength-PAGE_SIZE))) {
        InterlockedIncrement(&vm->BadCalls);
        return STATUS_INVALID_PARAMETER;
    }
    InterlockedIncrement(&vm->Calls[level]);
    logCall = Bc250LogFirst(InterlockedIncrement(cpu ? &vm->CpuCalls : &vm->GpuCalls), BC250_VIDMM_LOG_CALLS*2);
    __try {
        for (i=0; i<Update->NumPageTableEntries; i++) {
            const DXGK_PTE* pte = Update->pPageTableEntries + (Update->Flags.Repeat ? 0 : i);
            if (VidMmEncodeEntry(vm,level,slots,pte,&entries[(SIZE_T)i*slots]) != 0) {
                InterlockedIncrement(&vm->Refused);
                VidMmNoteRefusal(vm, Update, pte, FALSE);
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            InterlockedIncrement64(&vm->Entries[level]);
            if (pte->Flags & BC250_DXGK_PTE_VALID) InterlockedIncrement64(&vm->Valid[level]);
        }
        if (NT_SUCCESS(status)) {
            VidMmCountEncoding(vm, Update, 0, Update->NumPageTableEntries, entries, slots);
            if (cpu) table = (volatile ULONGLONG*)Update->PageTableAddress.CpuVirtual;
            else {
                if (vm->SegmentMapping == NULL) status = STATUS_DEVICE_NOT_READY;
                else table = (volatile ULONGLONG*)(vm->SegmentMapping+(SIZE_T)tableOffset);
            }
            if (table != NULL) {
                // CPU_VIRTUAL borrows a valid mapping of a pinned local table.
                // Obtain only its identity for the logical index, not a DMA address.
                // Do not retain the borrowed pointer after this callback.
                tablePhysical=cpu ? (ULONGLONG)MmGetPhysicalAddress((PVOID)table).QuadPart : vm->SegmentPhysical+tableOffset;
                // A borrowed CPU mapping must still name a whole local table
                // inside the configured table extent before either write occurs.
                if ((tablePhysical & (PAGE_SIZE-1))!=0 || tablePhysical<vm->SegmentPhysical ||
                    tablePhysical-vm->SegmentPhysical>vm->SegmentLength-PAGE_SIZE)
                    shadowStatus=PAGING_PT_INVALID;
                else shadowStatus=PagingPtShadowCanApply(&vm->Shadow,tablePhysical,Update->StartIndex*slots,
                                                        Update->NumPageTableEntries*slots,cpu);
                // CPU_VIRTUAL is paging-process initialization. An unregistered
                // GPU_PHYSICAL bootstrap table belongs to another process.
                if (shadowStatus!=PAGING_PT_OK && !(shadowStatus==PAGING_PT_MISSING && !cpu)) {
                    status=shadowStatus==PAGING_PT_FULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
                    table=NULL; // preflight fails before either destination is modified
                }
            }
            if (table != NULL) {
                if (cpu && logCall) {
                    PHYSICAL_ADDRESS observed;
                    MEMORY_CACHING_TYPE cacheType=MmMaximumCacheType;
                    NTSTATUS cacheStatus;
                    observed.QuadPart=(LONGLONG)tablePhysical;
                    // WDK26100 ntddk.h: physical-address query, not a per-VA PAT
                    // read. Observe only; neither infer the borrowed mapping's
                    // cache mode nor change admission/mapping on this result.
                    cacheStatus=MmGetCacheAttribute(observed,&cacheType);
                    GuardLog("vidmm: table physical cache query pa 0x%llX status 0x%08X type %u; retained map requests NC; borrowed VA attributes unproven",
                             tablePhysical,cacheStatus,(UINT)cacheType);
                }
                for (i=0; i<Update->NumPageTableEntries*slots; i++) {
                    table[Update->StartIndex*slots+i] = entries[i];
                }
                InterlockedAdd64(&vm->Written, (LONG64)Update->NumPageTableEntries * slots);
                KeMemoryBarrier();
                if (shadowStatus==PAGING_PT_OK)
                    (void)PagingPtShadowApply(&vm->Shadow,tablePhysical,Update->StartIndex*slots,
                                             Update->NumPageTableEntries*slots,entries,cpu);
                VidMmNotePublished(vm,Update,0,Update->NumPageTableEntries,tablePhysical,entries,slots);
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
                VidMmNotePhoenixPagingRoot(vm, cpu, level, tablePhysical);
#endif
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // The OS must keep kernel pointers valid. This handles catchable faults,
        // not rollback after an invalid destination pointer faults mid-write.
        status = GetExceptionCode();
    }
    if (!NT_SUCCESS(status)) InterlockedIncrement(&vm->BadCalls);
    if (logCall || !NT_SUCCESS(status))
        GuardLog("vidmm: CPU update level %u mode %u start %u count %u status 0x%08X",level,
                 (ULONG)Update->UpdateMode,Update->StartIndex,Update->NumPageTableEntries,status);
    return status;
}

// PASSIVE_LEVEL. Lock order: optional device GfxPagingLock first, then this
// snapshot lock. No path under CpuUpdateLock acquires the device lock. Stop joins
// active CPU updates before closing gates. PnP serializes start/reinitialization.
NTSTATUS VidMmUpdatePageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    // Bump both before and after the CPU page-table write so no concurrent submit can latch a clean
    // generation across an in-progress PTE mutation.
    (void)VidMmBumpPteGen(Device);
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    status = VidMmUpdatePageTableLocked(Device, Update);
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static void VidMmPhoenixRootMapAssign(_Inout_ BC250_VIDMM_PHOENIX_ROOTS* Roots, HANDLE Context, ULONGLONG RootPhys)
{
    const ULONG count = RTL_NUMBER_OF(Roots->RootMap);
    ULONG slot = count, emptySlot = count, i;
    KIRQL rootIrql;

    KeAcquireSpinLock(&Roots->RootMapLock, &rootIrql);
    for (i = 0; i < count; i++) {
        if (Roots->RootMap[i].Context == Context) { slot = i; break; }
        if (emptySlot == count && Roots->RootMap[i].Context == NULL) emptySlot = i;
    }
    if (slot == count) {
        slot = (emptySlot != count) ? emptySlot : (Roots->RootMapNext++ % count);
    }
    Roots->RootMap[slot].Context = Context;
    Roots->RootMap[slot].RootPhysical = RootPhys;
    KeReleaseSpinLock(&Roots->RootMapLock, rootIrql);
}

static void VidMmPhoenixRootMapClear(_Inout_ BC250_VIDMM_PHOENIX_ROOTS* Roots, HANDLE Context)
{
    ULONG i;
    KIRQL rootIrql;

    KeAcquireSpinLock(&Roots->RootMapLock, &rootIrql);
    for (i = 0; i < RTL_NUMBER_OF(Roots->RootMap); i++) {
        if (Roots->RootMap[i].Context == Context) {
            Roots->RootMap[i].Context = NULL;
            Roots->RootMap[i].RootPhysical = 0;
        }
    }
    KeReleaseSpinLock(&Roots->RootMapLock, rootIrql);
}

static void VidMmUpdatePhoenixRootMap(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_VIDMM* Vm,
                                      _In_ const DXGKARG_SETROOTPAGETABLE* Root)
{
    ULONGLONG rootPhys = 0;

    if (Vm->PhoenixRoots == NULL || Root->hContext == NULL) return;
    if (VidMmRootPhysical(Device, &Root->Address, &rootPhys)) {
        VidMmPhoenixRootMapAssign(Vm->PhoenixRoots, Root->hContext, rootPhys);
    } else {
        VidMmPhoenixRootMapClear(Vm->PhoenixRoots, Root->hContext);
    }
}
#endif

void VidMmSetRootPageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_SETROOTPAGETABLE* Root)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;

    if (vm == NULL || !vm->Ready || Root == NULL) return;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    VidMmUpdatePhoenixRootMap(Device, vm, Root);
#endif
    // Stage B programs no VM context: the root is where the witness starts its walk, and stage C's first job.
    if (Bc250LogFirst(InterlockedIncrement(&vm->Roots), BC250_VIDMM_LOG_CALLS))
        GuardLog("vidmm: root page table %u:0x%llX = physical 0x%llX, %u entries (the VMID is pointed at it by the first packet)",
                 Root->Address.SegmentId, Root->Address.SegmentOffset, vm->SegmentPhysical + Root->Address.SegmentOffset,
                 Root->NumEntries);
}

// Encode a complete validated source update, retaining only this batch's entries.
// No CPU table writes: the caller queues the returned values on SDMA. Validating
// the whole source before emitting avoids accepting a malformed later entry after
// an earlier chunk has already been submitted. The OS owns source lifetime here.
// Entries gets Count * VidMmPageTableEntrySlots(Device, Update) values: 16 for each entry of a 64 KiB table (32 entries,
// indexed in 64 KiB units), one for each entry of any other table. Physical is where the first of them goes.
BOOLEAN VidMmEncodePageTable(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                            ULONG Start, ULONG Count, _Out_ ULONGLONG* Physical,
                            _Out_ ULONGLONG* Entries)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    UINT i;
    ULONG slots, tableEntries, j;
    ULONGLONG table;
    if (vm == NULL || Update == NULL || Entries == NULL || Physical == NULL) return FALSE;
    slots = VidMmPageTableEntrySlots(Device, Update);
    tableEntries = BC250_VIDMM_PTES / slots;
    if (Update->UpdateMode != DXGK_PAGETABLEUPDATE_GPU_PHYSICAL ||
        Update->PageTableLevel >= BC250_VIDMM_LEVELS || VidMmRefuse64K(vm, Update, TRUE) ||
        Update->pPageTableEntries == NULL || Update->NumPageTableEntries == 0 ||
        Update->StartIndex >= tableEntries ||
        Update->NumPageTableEntries > tableEntries - Update->StartIndex ||
        Start > Update->NumPageTableEntries || Count == 0 || Count > Update->NumPageTableEntries - Start ||
        !VidMmRootPhysical(Device, &Update->PageTableAddress.GpuPhysical, &table)) return FALSE;
    for (i = 0; i < Update->NumPageTableEntries; i++) {
        const DXGK_PTE* pte = Update->pPageTableEntries + (Update->Flags.Repeat ? 0 : i);
        u64 entry[BC250_VIDMM_PAGE_64K_SLOTS];
        if (VidMmEncodeEntry(vm,Update->PageTableLevel,slots,pte,entry) != 0) {
            VidMmNoteRefusal(vm, Update, pte, TRUE);
            return FALSE;
        }
        if (i >= Start && i - Start < Count)
            for (j = 0; j < slots; j++) Entries[(SIZE_T)(i - Start) * slots + j] = entry[j];
    }
    VidMmCountEncoding(vm, Update, Start, Count, Entries, slots);
    *Physical = table + ((ULONGLONG)Update->StartIndex + Start) * slots * sizeof(ULONGLONG);
    return TRUE;
}

// Commit only a successfully constructed and capacity-accepted GPU batch.
// Source entries remain OS-owned and immutable throughout BuildPagingBuffer.
NTSTATUS VidMmCommitPagingUpdate(_Inout_ BC250_DEVICE* Device, _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                                 ULONG Start, ULONG Count)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    ULONGLONG physical;
    int result;
    NTSTATUS status=STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->Shadow.Slots==NULL) status=STATUS_DEVICE_NOT_READY;
    else if (!VidMmEncodePageTable(Device, Update, Start, Count, &physical, vm->CpuEntries)) status=STATUS_INVALID_PARAMETER;
    else {
        // CpuEntries holds the hardware entries of the slice: at most 32 entries of 16 slots, or 512 of one.
        const ULONG slots=VidMmPageTableEntrySlots(Device, Update);
        result=PagingPtShadowApply(&vm->Shadow,physical & ~(ULONGLONG)(PAGE_SIZE-1),
            (unsigned)((physical & (PAGE_SIZE-1))/sizeof(ULONGLONG)),Count*slots,vm->CpuEntries,0);
        // Only pinned paging-process tables were registered during CPU initialization.
        // Ordinary process updates intentionally have no entry in this logical view.
        if (result!=PAGING_PT_OK && result!=PAGING_PT_MISSING) status=STATUS_INVALID_PARAMETER;
        else VidMmNotePublished(vm,Update,Start,Count,physical & ~(ULONGLONG)(PAGE_SIZE-1),vm->CpuEntries,slots);
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

// TRUE when the table page that holds Physical is marked as holding 64 KiB entries. CpuUpdateLock held.
static BOOLEAN VidMmTable64KMarked(BC250_VIDMM* Vm, ULONGLONG Physical)
{
    if (Vm->Table64KBits == NULL || Physical < Vm->SegmentPhysical ||
        (Physical-Vm->SegmentPhysical)/PAGE_SIZE >= Vm->Table64K.SizeOfBitMap) return FALSE;
    return (BOOLEAN)(RtlCheckBit(&Vm->Table64K,(ULONG)((Physical-Vm->SegmentPhysical)/PAGE_SIZE)) != 0);
}

// Hardware slot stride (1 for 4 KB tables, 16 for 64 KiB tables) for CopyPageTableEntries between two
// 4 KiB-aligned physical table pages. Neither marked -> 1; both marked -> 16; mismatched (one 64 KiB,
// one 4 KB) -> FALSE (DXGK_BUILDPAGINGBUFFER_COPY_RANGE has one NumPageTableEntries for both tables).
BOOLEAN VidMmCopyPageTableSlots(_Inout_ BC250_DEVICE* Device, ULONGLONG SourceTable, ULONGLONG DestinationTable, _Out_ ULONG* Slots)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN src64k, dst64k;
    *Slots=1u;
    if (vm == NULL || ((SourceTable | DestinationTable) & (PAGE_SIZE - 1))) return FALSE;
    if (!vm->Pte.system_64k) return TRUE;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    src64k=VidMmTable64KMarked(vm,SourceTable);
    dst64k=VidMmTable64KMarked(vm,DestinationTable);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    if (!src64k && !dst64k) return TRUE;
    if (src64k && dst64k) { *Slots=BC250_VIDMM_PAGE_64K_SLOTS; return TRUE; }
    if (InterlockedIncrement64(&vm->Copies64KRefused) <= BC250_VIDMM_LOG_REFUSALS &&
        KeGetCurrentIrql() <= DISPATCH_LEVEL)
        GuardLog("vidmm: copy refused: mixed 64 KiB (%u) and 4 KB (%u) tables 0x%llX -> 0x%llX",
                 src64k ? 1u : 0u, dst64k ? 1u : 0u, SourceTable, DestinationTable);
    return FALSE;
}

// Physical entry identities come from a capacity-accepted copy range. Only
// registered pinned paging tables participate; no allocation or GPU write here.
// Count is in 8-byte hardware slots (NumPageTableEntries * slots: 1 per entry for
// 4 KB tables, 16 per entry for 64 KiB tables).
NTSTATUS VidMmCommitPagingCopy(_Inout_ BC250_DEVICE* Device, ULONGLONG Source, ULONGLONG Destination, ULONG Count)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status=STATUS_SUCCESS;
    BOOLEAN src64k, dst64k;
    int result;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (((Source|Destination)&7ull)!=0) return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->Shadow.Slots==NULL) status=STATUS_DEVICE_NOT_READY;
    else {
        src64k=VidMmTable64KMarked(vm,Source);
        dst64k=VidMmTable64KMarked(vm,Destination);
        if (src64k != dst64k) {
            if (InterlockedIncrement64(&vm->Copies64KRefused) <= BC250_VIDMM_LOG_REFUSALS)
                GuardLog("vidmm: copy of %lu slots refused: mixed 64 KiB/4 KB tables 0x%llX -> 0x%llX",
                         Count,Source,Destination);
            status=STATUS_INVALID_PARAMETER;
        } else if (src64k && (((Source|Destination)&(BC250_VIDMM_PAGE_64K_SLOTS*sizeof(ULONGLONG)-1))!=0 ||
                   Count==0 || (Count%BC250_VIDMM_PAGE_64K_SLOTS)!=0)) {
            if (InterlockedIncrement64(&vm->Copies64KRefused) <= BC250_VIDMM_LOG_REFUSALS)
                GuardLog("vidmm: copy of %lu slots refused: unaligned 64 KiB copy 0x%llX -> 0x%llX",
                         Count,Source,Destination);
            status=STATUS_INVALID_PARAMETER;
        } else {
            result=PagingPtShadowCopy(&vm->Shadow,Source & ~(ULONGLONG)(PAGE_SIZE-1),
                (unsigned)((Source & (PAGE_SIZE-1))/8u),Destination & ~(ULONGLONG)(PAGE_SIZE-1),
                (unsigned)((Destination & (PAGE_SIZE-1))/8u),Count);
            // An ordinary application's destination has no construction-state mirror.
            // An unknown source copying into a registered table clears Known bits.
            if (result!=PAGING_PT_OK && result!=PAGING_PT_MISSING) status=STATUS_INVALID_PARAMETER;
            else if (src64k) InterlockedIncrement64(&vm->Copies64K);
        }
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

// A capacity-accepted physical table fill changes logical construction state,
// not the live CPU/GPU table. No allocation and no hardware write here.
NTSTATUS VidMmCommitPagingFill(_Inout_ BC250_DEVICE* Device, ULONGLONG Physical, ULONGLONG Bytes, ULONG Pattern)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status=STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || !vm->Shadow.Slots) status=STATUS_DEVICE_NOT_READY;
    else if (Physical<vm->SegmentPhysical || Physical-vm->SegmentPhysical>=vm->SegmentLength ||
        Bytes>vm->SegmentLength-(Physical-vm->SegmentPhysical) ||
        PagingPtShadowFill(&vm->Shadow,Physical,Bytes,Pattern)!=PAGING_PT_OK) status=STATUS_INVALID_PARAMETER;
    else if (vm->Table64KBits != NULL && Bytes != 0) {
        // A filled table page holds the pattern and no 64 KiB entry any more.
        ULONG bit=(ULONG)((Physical-vm->SegmentPhysical)/PAGE_SIZE);
        const ULONG last=(ULONG)((Physical-vm->SegmentPhysical+Bytes-1)/PAGE_SIZE);
        for (;bit<=last && bit<vm->Table64K.SizeOfBitMap;bit++)
            if (RtlCheckBit(&vm->Table64K,bit)) {
                RtlClearBit(&vm->Table64K,bit);
                InterlockedIncrement64(&vm->Tables64KReused);
            }
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

NTSTATUS VidMmCommitPagingTransfer(_Inout_ BC250_DEVICE* Device, const BC250_PAGING_COPY_SLICE* Slice)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status=STATUS_SUCCESS;
    int result;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Slice || Slice->DestinationSystem || !Slice->Bytes) return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || !vm->Shadow.Slots) status=STATUS_DEVICE_NOT_READY;
    else if (Slice->DestinationPhysical<vm->SegmentPhysical ||
        Slice->DestinationPhysical-vm->SegmentPhysical>=vm->SegmentLength ||
        Slice->Bytes>vm->SegmentLength-(Slice->DestinationPhysical-vm->SegmentPhysical))
        status=STATUS_INVALID_PARAMETER;
    else {
        result=PagingPtShadowCopyBytes(&vm->Shadow,Slice->SourcePhysical,Slice->DestinationPhysical,
            Slice->Bytes,!Slice->SourceSystem);
        if (result!=PAGING_PT_OK && result!=PAGING_PT_MISSING) status=STATUS_INVALID_PARAMETER;
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return status;
}

// Publication has accepted DMA/private capacity; apply exactly the emitted group.
// The descriptor and captured identities are borrowed only during this call.
NTSTATUS VidMmCommitPagingGraph(_Inout_ BC250_DEVICE* Device, const PAGING_GRAPH_BATCH* Graph)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status=STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if(!Graph)return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if(!vm->Ready || !vm->Write || !vm->Shadow.Slots)status=STATUS_DEVICE_NOT_READY;
    else if(PagingPtShadowApplyPageMoves(&vm->Shadow,&vm->GraphScratch,
        Graph->Pages,Graph->SystemPages,Graph->Identities,Graph->Moves,Graph->Count,
        Graph->Offset,Graph->Bytes)!=PAGING_PT_OK)status=STATUS_INVALID_PARAMETER;
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return status;
}

// A leaf may name application storage or a table mapped as paging-process data.
static BOOLEAN VidMmLocalPageAllowed(const BC250_VIDMM* Vm, ULONGLONG Physical)
{
    return (Vm->Pte.vram_size>=PAGE_SIZE && Physical>=Vm->Pte.vram_base &&
            Physical-Vm->Pte.vram_base<=Vm->Pte.vram_size-PAGE_SIZE) ||
           (Vm->Pte.table_size>=PAGE_SIZE && Physical>=Vm->Pte.table_base &&
            Physical-Vm->Pte.table_base<=Vm->Pte.table_size-PAGE_SIZE);
}

// A directory entry with PDE_PTE ends a walk only if this start can have written it: a 2 MiB page at level 1 or a
// 1 GiB page at level 2 with the fragment of that range, aligned to it, the whole range inside the VRAM segment,
// with large pages reported (bc250_pte_large_page_bytes, the observer's half of bc250_pte_from_dxgk_level).
// Page gets the physical address of the 4 KB page that holds Va. Any other PDE_PTE entry is refused, not misread.
static BOOLEAN VidMmLargePage(const BC250_VIDMM* Vm, UINT Level, const struct bc250_pte_fields* Fields,
                              ULONGLONG Va, _Out_ ULONGLONG* Page)
{
    ULONGLONG bytes = bc250_pte_large_page_bytes(&Vm->Pte, Level, Fields);
    *Page = 0;
    if (bytes == 0) return FALSE;
    *Page = Fields->address + (Va & (bytes - 1) & ~(ULONGLONG)(PAGE_SIZE - 1));
    return TRUE;
}

// A root page table address as VidMm gives it, as the physical address the VMID's base register wants (without
// amdgpu's VALID bit: gfx.c's shim call adds it). FALSE for anything that is not a page inside the segment.
BOOLEAN VidMmRootPhysical(_In_ const BC250_DEVICE* Device, _In_ const D3DGPU_PHYSICAL_ADDRESS* Address, _Out_ ULONGLONG* Physical)
{
    const BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;

    *Physical = 0;
    // Plan-only mode (EnableGpuVa closed) has no root: tables nobody wrote are not tables to point a GPU at.
    if (vm == NULL || !vm->Ready || !vm->Write || vm->SegmentLength < PAGE_SIZE || Address->SegmentId != (vm->Pte.table_size ? vm->Pte.table_segment : vm->Pte.vram_segment) ||
        (Address->SegmentOffset & (PAGE_SIZE - 1)) != 0 || Address->SegmentOffset > vm->SegmentLength - PAGE_SIZE)
        return FALSE;
    *Physical = vm->SegmentPhysical + Address->SegmentOffset;
    return TRUE;
}

// PASSIVE_LEVEL page-table walk through the retained NC segment mapping.
// The public shared lock protects mapping lifetime and excludes CPU updates.
// Ordering against GPU PTE writes still follows OS paging dependencies.
static BOOLEAN VidMmTranslateViewLocked(const BC250_VIDMM* vm, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System, BOOLEAN Logical, BOOLEAN RequireRead, BOOLEAN RequireWrite)
{
    ULONGLONG table = RootPhysical;
    int level;

    *Physical = 0;
    *System = FALSE;
    if (vm == NULL || !vm->Ready || !vm->Write || (Logical ? vm->Shadow.Slots==NULL : vm->SegmentMapping==NULL) || vm->SegmentLength < PAGE_SIZE || RootPhysical == 0 ||
        (Va >> (PAGE_SHIFT + 9 * BC250_VIDMM_LEVELS)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;
    for (level = BC250_VIDMM_LEVELS - 1; level >= 0; level--)
    {
        struct bc250_pte_fields fields;
        volatile ULONGLONG* page;
        ULONGLONG entry;
        UINT index = (UINT)((Va >> (PAGE_SHIFT + 9 * level)) & (BC250_VIDMM_PTES - 1));

        if ((table & (PAGE_SIZE - 1)) != 0 || table < vm->SegmentPhysical || table > vm->SegmentPhysical + vm->SegmentLength - PAGE_SIZE)
            return FALSE;
        if (Logical) {
            if (PagingPtShadowRead(&vm->Shadow,table,index,&entry)!=PAGING_PT_OK) return FALSE;
        } else {
            page = (volatile ULONGLONG*)(vm->SegmentMapping+(SIZE_T)(table-vm->SegmentPhysical));
            entry = page[index];
        }
        bc250_pte_decode(entry, level == 0 ? BC250_PTE_LEAF : BC250_PTE_DIRECTORY, &fields);
        if (!fields.valid) return FALSE;
        // A directory entry that is itself a page ends the walk. It carries the leaf's permissions.
        if (level != 0 && fields.pde_pte) {
            if (!VidMmLargePage(vm,(UINT)level,&fields,Va,&table) ||
                (RequireRead && !fields.readable) || (RequireWrite && !fields.writeable)) return FALSE;
            break;
        }
        if (level == 0 && ((RequireRead && !fields.readable) ||
                           (RequireWrite && !fields.writeable))) return FALSE;
        table = fields.address;
        if (level == 0) *System = (fields.system != 0);
    }
    // Local leaf addresses may name either application or table storage.
    // Directory traversal above remains confined to the table extent.
    if (!*System && !VidMmLocalPageAllowed(vm,table))
        return FALSE;
    *Physical = table + (Va & (PAGE_SIZE - 1));
    return TRUE;
}

static BOOLEAN VidMmTranslateLocked(const BC250_VIDMM* vm, ULONGLONG RootPhysical, ULONGLONG Va,
                                      _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System)
{
    return VidMmTranslateViewLocked(vm, RootPhysical, Va, Physical, System, FALSE, FALSE, FALSE);
}

// Construction view includes accepted, possibly not-yet-executed PTE updates.
// A missing logical entry is a refusal, never a fallback to stale GPU memory.
BOOLEAN VidMmTranslatePaging(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va,
                             _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    if (vm == NULL || KeGetCurrentIrql()!=PASSIVE_LEVEL) { *Physical=0; *System=FALSE; return FALSE; }
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result=VidMmTranslateViewLocked(vm, RootPhysical, Va, Physical, System, TRUE, FALSE, FALSE);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return result;
}

// Native SDMA consumes the GPU permissions, unlike the physical fallback.
// Check the construction view, including PTE updates queued before this work.
BOOLEAN VidMmTranslatePagingAccess(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va,
    BOOLEAN Write, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    if (vm == NULL || KeGetCurrentIrql()!=PASSIVE_LEVEL) { *Physical=0; *System=FALSE; return FALSE; }
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result=VidMmTranslateViewLocked(vm, RootPhysical, Va, Physical, System, TRUE, TRUE, Write);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return result;
}

// Span-returning variant of VidMmTranslateViewLocked: translates Va and returns the largest contiguous
// physical span (up to MaxBytes) starting at Va with identical system/local placement and valid read/write
// permissions, all under one shared CpuUpdateLock acquisition.
//   - Level 1 (2 MiB) / Level 2 (1 GiB) PDE_PTE: returns up to the remaining bytes of that large page in O(1).
//   - Level 0 leaf table: scans consecutive slots index..511 in that same 4 KiB table page (zero L3/L2/L1
//     re-walks), coalescing physically contiguous pages that each satisfy valid, permissions, system match,
//     and VidMmLocalPageAllowed. Never infers contiguity from fragment bits alone (guards mixed 64K/4K tables).
static BOOLEAN VidMmTranslateViewSpanLocked(const BC250_VIDMM* vm, ULONGLONG RootPhysical, ULONGLONG Va, ULONGLONG MaxBytes,
                                            _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System,
                                            _Out_ ULONGLONG* SpanBytes, BOOLEAN Logical,
                                            BOOLEAN RequireRead, BOOLEAN RequireWrite)
{
    ULONGLONG table = RootPhysical;
    int level;

    *Physical = 0;
    *System = FALSE;
    *SpanBytes = 0;
    if (vm == NULL || !MaxBytes || Va > MAXULONGLONG - MaxBytes ||
        !vm->Ready || !vm->Write || (Logical ? vm->Shadow.Slots==NULL : vm->SegmentMapping==NULL) ||
        vm->SegmentLength < PAGE_SIZE || RootPhysical == 0 ||
        (Va >> (PAGE_SHIFT + 9 * BC250_VIDMM_LEVELS)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;
    for (level = BC250_VIDMM_LEVELS - 1; level >= 0; level--)
    {
        struct bc250_pte_fields fields;
        const PAGING_PT_SHADOW_SLOT* shadowSlot = NULL;
        volatile ULONGLONG* page = NULL;
        ULONGLONG entry;
        UINT index = (UINT)((Va >> (PAGE_SHIFT + 9 * level)) & (BC250_VIDMM_PTES - 1));

        if ((table & (PAGE_SIZE - 1)) != 0 || table < vm->SegmentPhysical || table > vm->SegmentPhysical + vm->SegmentLength - PAGE_SIZE)
            return FALSE;
        if (Logical) {
            shadowSlot = PagingPtShadowFindTable(&vm->Shadow, table);
            if (shadowSlot == NULL || PagingPtShadowReadSlot(shadowSlot, index, &entry) != PAGING_PT_OK)
                return FALSE;
        } else {
            page = (volatile ULONGLONG*)(vm->SegmentMapping+(SIZE_T)(table-vm->SegmentPhysical));
            entry = page[index];
        }
        bc250_pte_decode(entry, level == 0 ? BC250_PTE_LEAF : BC250_PTE_DIRECTORY, &fields);
        if (!fields.valid) return FALSE;
        if (level != 0 && fields.pde_pte) {
            ULONGLONG largeBytes = bc250_pte_large_page_bytes(&vm->Pte, (UINT)level, &fields);
            ULONGLONG offsetInPage, pa, avail, span;
            if (largeBytes == 0 || (RequireRead && !fields.readable) || (RequireWrite && !fields.writeable))
                return FALSE;
            offsetInPage = Va & (largeBytes - 1);
            pa = fields.address + offsetInPage;
            avail = largeBytes - offsetInPage;
            span = MaxBytes < avail ? MaxBytes : avail;
            if (pa > MAXULONGLONG - span || !VidMmLocalPageAllowed(vm, pa & ~(ULONGLONG)(PAGE_SIZE - 1)))
                return FALSE;
            *Physical = pa;
            *System = FALSE;
            *SpanBytes = span;
            return TRUE;
        }
        if (level > 0) {
            table = fields.address;
            continue;
        }
        if ((RequireRead && !fields.readable) || (RequireWrite && !fields.writeable))
            return FALSE;
        {
            const BOOLEAN isSys = (fields.system != 0);
            const ULONGLONG basePagePa = fields.address;
            const ULONGLONG pageOff = Va & (PAGE_SIZE - 1);
            ULONGLONG totalSpan = PAGE_SIZE - pageOff;
            ULONGLONG expectedNextPa;
            UINT nextIdx;

            if (!isSys && !VidMmLocalPageAllowed(vm, basePagePa))
                return FALSE;
            if (totalSpan >= MaxBytes) {
                if (basePagePa + pageOff > MAXULONGLONG - MaxBytes) return FALSE;
                *Physical = basePagePa + pageOff;
                *System = isSys;
                *SpanBytes = MaxBytes;
                return TRUE;
            }
            expectedNextPa = basePagePa;
            for (nextIdx = index + 1u; nextIdx < BC250_VIDMM_PTES && totalSpan < MaxBytes; nextIdx++) {
                struct bc250_pte_fields nf;
                ULONGLONG nextEntry, rem, step;
                if (expectedNextPa > MAXULONGLONG - PAGE_SIZE) break;
                expectedNextPa += PAGE_SIZE;
                if (Logical) {
                    if (PagingPtShadowReadSlot(shadowSlot, nextIdx, &nextEntry) != PAGING_PT_OK) break;
                } else {
                    nextEntry = page[nextIdx];
                }
                bc250_pte_decode(nextEntry, BC250_PTE_LEAF, &nf);
                if (!nf.valid || (nf.system != 0) != isSys ||
                    (RequireRead && !nf.readable) || (RequireWrite && !nf.writeable) ||
                    nf.address != expectedNextPa || (!isSys && !VidMmLocalPageAllowed(vm, nf.address)))
                    break;
                rem = MaxBytes - totalSpan;
                step = rem < PAGE_SIZE ? rem : PAGE_SIZE;
                totalSpan += step;
            }
            if (basePagePa + pageOff > MAXULONGLONG - totalSpan) return FALSE;
            *Physical = basePagePa + pageOff;
            *System = isSys;
            *SpanBytes = totalSpan;
            return TRUE;
        }
    }
    return FALSE;
}

BOOLEAN VidMmTranslatePagingAccessSpan(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, ULONGLONG MaxBytes,
    BOOLEAN Write, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System, _Out_ ULONGLONG* SpanBytes)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    if (vm == NULL || KeGetCurrentIrql()!=PASSIVE_LEVEL) { *Physical=0; *System=FALSE; *SpanBytes=0; return FALSE; }
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result=VidMmTranslateViewSpanLocked(vm, RootPhysical, Va, MaxBytes, Physical, System, SpanBytes, TRUE, TRUE, Write);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return result;
}

BOOLEAN VidMmTranslate(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Physical, _Out_ BOOLEAN* System)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    if (vm == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) { *Physical=0; *System=FALSE; return FALSE; }
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result = VidMmTranslateLocked(vm, RootPhysical, Va, Physical, System);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return result;
}

// Same walk as VidMmTranslate, and then the dwords at Va, not at the base of the page. A CPU mapping
// of the BO can show PM4 while this page does not: the PTE would then name the wrong frame, or the
// write would still be sitting in a write-combine buffer. The first four dwords of M125 matched the
// IB only because that VA was page-aligned. PASSIVE_LEVEL.
static BOOLEAN VidMmProbeIbLocked(const BC250_VIDMM* vm, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Leaf, _Out_ ULONGLONG* Physical,
                     _Out_ BOOLEAN* System, _Out_writes_(BC250_IB_PROBE_DWORDS) ULONG* Dwords)
{
    ULONGLONG table = RootPhysical;
    ULONGLONG leaf = 0;
    ULONG i;
    int level;

    *Leaf = 0;
    *Physical = 0;
    *System = FALSE;
    for (i = 0; i < BC250_IB_PROBE_DWORDS; i++) Dwords[i] = 0;
    if (vm == NULL || !vm->Ready || !vm->Write || vm->SegmentMapping==NULL || vm->SegmentLength < PAGE_SIZE || RootPhysical == 0 ||
        (Va >> (PAGE_SHIFT + 9 * BC250_VIDMM_LEVELS)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;
    for (level = BC250_VIDMM_LEVELS - 1; level >= 0; level--)
    {
        struct bc250_pte_fields fields;
        volatile ULONGLONG* page;
        ULONGLONG entry;
        UINT index = (UINT)((Va >> (PAGE_SHIFT + 9 * level)) & (BC250_VIDMM_PTES - 1));

        if ((table & (PAGE_SIZE - 1)) != 0 || table < vm->SegmentPhysical ||
            table > vm->SegmentPhysical + vm->SegmentLength - PAGE_SIZE)
            return FALSE;
        page = (volatile ULONGLONG*)(vm->SegmentMapping+(SIZE_T)(table-vm->SegmentPhysical));
        entry = page[index];
        if (level == 0) leaf = entry;
        bc250_pte_decode(entry, level == 0 ? BC250_PTE_LEAF : BC250_PTE_DIRECTORY, &fields);
        if (!fields.valid) return FALSE;
        // A large page ends the walk; Leaf then gives the entry that maps the page, at its own level.
        if (level != 0 && fields.pde_pte) {
            if (!VidMmLargePage(vm,(UINT)level,&fields,Va,&table)) return FALSE;
            leaf = entry;
            break;
        }
        table = fields.address;
        if (level == 0) *System = (fields.system != 0);
    }
    *Leaf = leaf;
    if (!*System && !VidMmLocalPageAllowed(vm,table))
        return FALSE;
    *Physical = table + (Va & (PAGE_SIZE - 1));
    if (*System) {
        MM_COPY_ADDRESS source;
        SIZE_T copied=0,bytes;
        ULONG off=(ULONG)(Va & (PAGE_SIZE-1));
        NTSTATUS status;
        if (!vm->Pte.system_limit || table>=vm->Pte.system_limit ||
            PAGE_SIZE>vm->Pte.system_limit-table || (off&3u)!=0 ||
            (table & (PAGE_SIZE-1))!=0 || VidMmLocalPageAllowed(vm,table)) return FALSE;
        bytes=PAGE_SIZE-off;
        if (bytes>BC250_IB_PROBE_DWORDS*sizeof(ULONG)) bytes=BC250_IB_PROBE_DWORDS*sizeof(ULONG);
        source.PhysicalAddress.QuadPart=(LONGLONG)(table+off);
        // Regular OS RAM only. Do not create an NC alias of an allocation whose
        // existing cache attributes are OS-owned. Caller supplies nonpaged output.
        status=MmCopyMemory(Dwords,source,bytes,MM_COPY_MEMORY_PHYSICAL,&copied);
        if (!NT_SUCCESS(status) || copied!=bytes) return FALSE;
    }
    return TRUE;
}

// CPU table-map lifetime and PTE CPU writers share the same lock as other walks.
// This is a diagnostic snapshot, not GPU synchronization or proof of pinning.
BOOLEAN VidMmProbeIb(_In_ const BC250_DEVICE* Device, ULONGLONG RootPhysical, ULONGLONG Va, _Out_ ULONGLONG* Leaf, _Out_ ULONGLONG* Physical,
                     _Out_ BOOLEAN* System, _Out_writes_(BC250_IB_PROBE_DWORDS) ULONG* Dwords)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN result;
    *Leaf=0;*Physical=0;*System=FALSE;
    RtlZeroMemory(Dwords,BC250_IB_PROBE_DWORDS*sizeof(ULONG));
    if (vm == NULL || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    result=VidMmProbeIbLocked(vm, RootPhysical, Va, Leaf, Physical, System, Dwords);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    if (!result) {
        *Leaf=0;*Physical=0;*System=FALSE;
        RtlZeroMemory(Dwords,BC250_IB_PROBE_DWORDS*sizeof(ULONG));
    }
    return result;
}

void VidMmSummary(_In_ const BC250_DEVICE* Device)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    UINT level, segment;

    if (vm == NULL || !vm->Ready) { GuardLog("vidmm summary: not running"); return; }
    for (level = 0; level < BC250_VIDMM_LEVELS; level++)
        GuardLog("vidmm summary: level %u: %ld calls, %lld entries, %lld valid", level, vm->Calls[level],
                 vm->Entries[level], vm->Valid[level]);
    for (segment = 0; segment < BC250_VIDMM_SEGMENT_IDS; segment++)
    {
        LONG64 seen=InterlockedCompareExchange64(&vm->SegmentSeen[segment],0,0);
        LONG64 refused=InterlockedCompareExchange64(&vm->RefusedSegment[segment],0,0);
        if (seen != 0 || refused != 0)
            GuardLog("vidmm summary: segment %u named by %lld valid entries, %lld refused", segment, seen, refused);
    }
    // Sampled totals may grow during this summary; they are not a synchronized
    // snapshot. Segment IDs preserve the OS input identity (including local tables).
    for(level=0;level<BC250_VIDMM_LEVELS;level++) {
        UINT kind;
        for(kind=0;kind<3;kind++) {
            LONG64 coherent=InterlockedCompareExchange64(&vm->EncodedCoherent[level][kind],0,0);
            LONG64 noncoherent=InterlockedCompareExchange64(&vm->EncodedNoncoherent[level][kind],0,0);
            LONG64 mismatch=InterlockedCompareExchange64(&vm->EncodedSnoopMismatch[level][kind],0,0);
            if(!coherent && !noncoherent && !mismatch)continue;
            segment=kind==0?vm->Pte.system_segment:(kind==1?vm->Pte.vram_segment:vm->Pte.table_segment);
            // Two lines since 0.7.208 (BD-070): the one line this was is 164 characters at its
            // widest, and the count that fell off the end was the snoop mismatch - the one
            // number of the three that must never be anything but zero. Both lines name the level
            // and the segment, which is how monfence's run-lab.ps1 pairs them again. The mismatch
            // line goes first, the same choice as the object pair in wddm.c: both lines carry the
            // same name, so a reader that keeps the last line of that name - and our own
            // scratch/g0-hosted record scripts do - still gets the two counters it always read.
            // All three numbers come from the locals above, so the pair is one sample.
            GuardLog("vidmm summary: PTE encoding level %u segment %u snoop mismatches %lld",
                     level,segment,mismatch);
            GuardLog("vidmm summary: PTE encoding level %u segment %u coherent %lld noncoherent %lld",
                     level,segment,coherent,noncoherent);
        }
    }
    GuardLog("vidmm summary: large pages %s", !vm->Pte.large_pages ? "not reported" :
             vm->Pte.huge_pages_only ? "reported, level 1 only (base on 2 MiB)" : "reported");
    for (level = 1; level < BC250_VIDMM_LEVELS; level++) {
        LONG64 encoded=InterlockedCompareExchange64(&vm->EncodedLarge[level],0,0);
        LONG64 refused=InterlockedCompareExchange64(&vm->RefusedLarge[level],0,0);
        // On the 2 MiB layout the level 1 line is printed with zeros too: "VidMm sent no 2 MiB page" is the result
        // of that start, and no line would not say it. A refusal at level 2 there is the fail-closed path.
        if (encoded || refused || (level == 1 && vm->Pte.large_pages && vm->Pte.huge_pages_only))
            GuardLog("vidmm summary: level %u large pages encoded %lld, refused %lld", level, encoded, refused);
    }
    // 64 KiB page tables. One line on every start, so that "off" is a statement and not a missing line; the
    // counters only on a start that reported them, or when something with Use64KBPages was refused.
    GuardLog("vidmm summary: 64 KiB host pages %s", vm->Pte.system_64k ? "reported" : "not reported");
    {
        const LONG64 refused64k=InterlockedCompareExchange64(&vm->Refused64K,0,0);
        if (vm->Pte.system_64k) {
            GuardLog("vidmm summary: 64 KiB entries: fragment 4 %lld, no fragment %lld, refused %lld",
                     vm->Pages64KFragment,vm->Pages64KPlain,refused64k);
            GuardLog("vidmm summary: 64 KiB entries: zero %lld, invalid %lld",vm->Pages64KZero,vm->Pages64KInvalid);
            GuardLog("vidmm summary: 64 KiB tables: %lld updates, %lld tables, %lld converted to 4 KB, %lld reused",
                     vm->Updates64K,vm->Tables64K,vm->Tables64KSplit,vm->Tables64KReused);
            GuardLog("vidmm summary: 64 KiB tables: %lld level 1 entries, %lld copies, %lld copies refused",
                     vm->Level1Tables64K,vm->Copies64K,vm->Copies64KRefused);
            GuardLog("vidmm summary: 64 KiB updates: %lld encode calls (all passes, before any check)",vm->Asked64K);
        } else if (refused64k)
            GuardLog("vidmm summary: 64 KiB updates refused %lld", refused64k);
    }
    GuardLog("vidmm summary: %ld cpu-virtual calls, %ld gpu-physical calls, %ld gpu-physical refusals",
             vm->CpuCalls, vm->GpuCalls, vm->GpuRefused);
    GuardLog("vidmm summary: %lld entries written (%s), %ld refused, %ld bad calls, %ld roots", vm->Written,
             vm->Write ? "EnableGpuVa open" : "plan only", vm->Refused, vm->BadCalls, vm->Roots);
}

// Only CPU-initialized pinned paging tables have a construction shadow.
// A privileged application root must not be mistaken for an incomplete shadow.
BOOLEAN VidMmPagingRootTracked(_In_ const BC250_DEVICE* Device, ULONGLONG Root)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BOOLEAN tracked;
    if (vm == NULL) return FALSE;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&vm->CpuUpdateLock);
    tracked=(BOOLEAN)(PagingPtShadowCanApply(&vm->Shadow,Root,0,1,0)==PAGING_PT_OK);
    ExReleasePushLockShared(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return tracked;
}

#if defined(AMDGPU_WDDM_PHOENIX_KMD)

ULONGLONG VidMmLookupContextRoot(_In_ const BC250_DEVICE* Device, _In_opt_ HANDLE Context);
ULONGLONG VidMmLookupContextRoot(_In_ const BC250_DEVICE* Device, _In_opt_ HANDLE Context)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BC250_VIDMM_PHOENIX_ROOTS* roots;
    ULONGLONG root = 0;
    KIRQL rootIrql;
    ULONG i;

    if (vm == NULL || !vm->Ready || vm->PhoenixRoots == NULL) return 0;
    roots = vm->PhoenixRoots;
    KeAcquireSpinLock(&roots->RootMapLock, &rootIrql);
    if (Context != NULL) {
        for (i = 0; i < RTL_NUMBER_OF(roots->RootMap); i++) {
            if (roots->RootMap[i].Context == Context && roots->RootMap[i].RootPhysical != 0) {
                root = roots->RootMap[i].RootPhysical;
                break;
            }
        }
    } else {
        root = roots->PagingRootPhysical;
    }
    KeReleaseSpinLock(&roots->RootMapLock, rootIrql);
    return root;
}

void VidMmForgetContextRoot(_Inout_ BC250_DEVICE* Device, _In_opt_ HANDLE Context);
void VidMmForgetContextRoot(_Inout_ BC250_DEVICE* Device, _In_opt_ HANDLE Context)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    BC250_VIDMM_PHOENIX_ROOTS* roots;
    KIRQL rootIrql;
    ULONG i;

    if (vm == NULL || vm->PhoenixRoots == NULL || Context == NULL) return;
    roots = vm->PhoenixRoots;
    KeAcquireSpinLock(&roots->RootMapLock, &rootIrql);
    for (i = 0; i < RTL_NUMBER_OF(roots->RootMap); i++) {
        if (roots->RootMap[i].Context == Context) {
            roots->RootMap[i].Context = NULL;
            roots->RootMap[i].RootPhysical = 0;
        }
    }
    KeReleaseSpinLock(&roots->RootMapLock, rootIrql);
}

static BOOLEAN VidMmResolveCopyTableLocked(_In_ const BC250_VIDMM* Vm, ULONGLONG RootPhysical,
                                           ULONGLONG Address, _Out_ ULONGLONG* OutTable)
{
    ULONGLONG phys = 0;
    BOOLEAN isSys = FALSE;

    *OutTable = 0;
    if (RootPhysical != 0 &&
        VidMmTranslateViewLocked(Vm, RootPhysical, Address, &phys, &isSys, FALSE, FALSE, FALSE) &&
        !isSys) {
        *OutTable = phys;
    } else if (Address >= Vm->SegmentPhysical &&
               Vm->SegmentLength >= PAGE_SIZE &&
               (Address - Vm->SegmentPhysical) <= (Vm->SegmentLength - PAGE_SIZE)) {
        *OutTable = Address;
    } else if (Vm->PhoenixRoots != NULL &&
               Vm->PhoenixRoots->SegmentGpuBase != 0ULL &&
               Address >= Vm->PhoenixRoots->SegmentGpuBase &&
               Vm->SegmentLength >= PAGE_SIZE &&
               (Address - Vm->PhoenixRoots->SegmentGpuBase) <= (Vm->SegmentLength - PAGE_SIZE)) {
        *OutTable = Vm->SegmentPhysical + (Address - Vm->PhoenixRoots->SegmentGpuBase);
    } else {
        return FALSE;
    }
    return ((*OutTable & (PAGE_SIZE - 1)) == 0 &&
            *OutTable >= Vm->SegmentPhysical &&
            (*OutTable - Vm->SegmentPhysical) <= (Vm->SegmentLength - PAGE_SIZE)) ? TRUE : FALSE;
}

static void VidMmClearTable64KRange(_Inout_ BC250_VIDMM* Vm, ULONGLONG ByteOffset, ULONGLONG ByteLength)
{
    ULONG bit, last;

    if (Vm->Table64KBits == NULL || ByteLength == 0ULL) return;
    bit = (ULONG)(ByteOffset / PAGE_SIZE);
    last = (ULONG)((ByteOffset + ByteLength - 1ULL) / PAGE_SIZE);
    for (; bit <= last && bit < Vm->Table64K.SizeOfBitMap; bit++) {
        if (RtlCheckBit(&Vm->Table64K, bit)) {
            RtlClearBit(&Vm->Table64K, bit);
            InterlockedIncrement64(&Vm->Tables64KReused);
        }
    }
}

static NTSTATUS VidMmCopyPageTableRangeLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG RootPhys,
                                              _In_ const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* Range,
                                              BOOLEAN Execute)
{
    ULONGLONG srcTable = 0, dstTable = 0, srcOff, dstOff;
    BOOLEAN src64k, dst64k;
    ULONG slots, tableEntries;
    SIZE_T copyBytes;

    if (Range->NumPageTableEntries == 0 ||
        !VidMmResolveCopyTableLocked(Vm, RootPhys, Range->SrcPageTableAddress, &srcTable) ||
        !VidMmResolveCopyTableLocked(Vm, RootPhys, Range->DstPageTableAddress, &dstTable)) {
        return STATUS_INVALID_PARAMETER;
    }
    src64k = Vm->Pte.system_64k ? VidMmTable64KMarked(Vm, srcTable) : FALSE;
    dst64k = Vm->Pte.system_64k ? VidMmTable64KMarked(Vm, dstTable) : FALSE;
    if (src64k != dst64k) {
        InterlockedIncrement64(&Vm->Copies64KRefused);
        return STATUS_INVALID_PARAMETER;
    }
    slots = src64k ? BC250_VIDMM_PAGE_64K_SLOTS : 1u;
    tableEntries = BC250_VIDMM_PTES / slots;
    if (Range->SrcStartPteIndex >= tableEntries || Range->DstStartPteIndex >= tableEntries ||
        Range->NumPageTableEntries > tableEntries - Range->SrcStartPteIndex ||
        Range->NumPageTableEntries > tableEntries - Range->DstStartPteIndex) {
        return STATUS_INVALID_PARAMETER;
    }
    srcOff = (srcTable - Vm->SegmentPhysical) + (ULONGLONG)Range->SrcStartPteIndex * slots * sizeof(ULONGLONG);
    dstOff = (dstTable - Vm->SegmentPhysical) + (ULONGLONG)Range->DstStartPteIndex * slots * sizeof(ULONGLONG);
    copyBytes = (SIZE_T)Range->NumPageTableEntries * slots * sizeof(ULONGLONG);
    if (srcOff > Vm->SegmentLength || copyBytes > Vm->SegmentLength - srcOff ||
        dstOff > Vm->SegmentLength || copyBytes > Vm->SegmentLength - dstOff) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Execute) return STATUS_SUCCESS;
    RtlMoveMemory(Vm->SegmentMapping + (SIZE_T)dstOff, Vm->SegmentMapping + (SIZE_T)srcOff, copyBytes);
    if (Vm->Shadow.Slots != NULL) {
        int sr = PagingPtShadowCopy(&Vm->Shadow, srcTable, Range->SrcStartPteIndex * slots,
                                    dstTable, Range->DstStartPteIndex * slots,
                                    Range->NumPageTableEntries * slots);
        if (sr != PAGING_PT_OK && sr != PAGING_PT_MISSING) return STATUS_INVALID_PARAMETER;
    }
    if (src64k) InterlockedIncrement64(&Vm->Copies64K);
    return STATUS_SUCCESS;
}

static NTSTATUS VidMmCopyPageTablePassesLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG RootPhys,
                                               _In_reads_(NumRanges) const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* Ranges,
                                               UINT NumRanges)
{
    NTSTATUS status = STATUS_SUCCESS;
    UINT pass, i;

    __try {
        for (pass = 0; pass < 2u && NT_SUCCESS(status); pass++) {
            for (i = 0; i < NumRanges; i++) {
                status = VidMmCopyPageTableRangeLocked(Vm, RootPhys, &Ranges[i], pass == 1u);
                if (!NT_SUCCESS(status)) break;
            }
        }
        if (NT_SUCCESS(status)) KeMemoryBarrier();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }
    return status;
}

// PASSIVE_LEVEL. Direct CPU overlap-safe page-table entry copy for CPU-visible table segments
// (Phoenix Phase 1 Option A). Serialized with VidMmUpdatePageTable under exclusive CpuUpdateLock.
NTSTATUS VidMmCopyPageTableCpu(_Inout_ BC250_DEVICE* Device, _In_ const DXGKARG_BUILDPAGINGBUFFER* Args)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    ULONGLONG rootPhys;
    UINT numRanges;
    const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* ranges;
    NTSTATUS status = STATUS_SUCCESS;

    if (Args == NULL || Args->Operation != DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES)
        return STATUS_INVALID_PARAMETER;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    numRanges = Args->CopyPageTableEntries.NumRanges;
    ranges = Args->CopyPageTableEntries.pRanges;
    if (numRanges == 0) return STATUS_SUCCESS;
    if (ranges == NULL) return STATUS_INVALID_PARAMETER;

    rootPhys = VidMmLookupContextRoot(Device, Args->hSystemContext);
    (void)VidMmBumpPteGen(Device);
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->SegmentMapping == NULL || vm->SegmentLength < PAGE_SIZE) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        status = VidMmCopyPageTablePassesLocked(vm, rootPhys, ranges, numRanges);
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

// PASSIVE_LEVEL. Resolve a Segment 3 (TABLES) GPU MC address to its byte offset inside
// vm->SegmentMapping (0..vm->SegmentLength) for synchronous CPU table operations.
BOOLEAN VidMmTableMcToOffset(_In_ const BC250_DEVICE* Device,
                             ULONGLONG McAddress,
                             _Out_ ULONGLONG* OutOffset);
BOOLEAN VidMmTableMcToOffset(_In_ const BC250_DEVICE* Device,
                             ULONGLONG McAddress,
                             _Out_ ULONGLONG* OutOffset)
{
    const BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    ULONGLONG vramRel;
    ULONGLONG phys;
    BOOLEAN ok = FALSE;

    if (OutOffset != NULL) *OutOffset = 0ULL;
    if (Device == NULL || vm == NULL || OutOffset == NULL) return FALSE;
    if (McAddress < Device->VramMcBase) return FALSE;
    vramRel = McAddress - Device->VramMcBase;
    if (vramRel >= Device->VramLength ||
        (ULONGLONG)Device->VramPhysical.QuadPart > MAXULONGLONG - vramRel)
        return FALSE;
    phys = (ULONGLONG)Device->VramPhysical.QuadPart + vramRel;

    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&((BC250_VIDMM*)vm)->CpuUpdateLock);
    if (vm->Ready && vm->Write && vm->SegmentLength > 0ULL &&
        phys >= vm->SegmentPhysical &&
        (phys - vm->SegmentPhysical) < vm->SegmentLength) {
        *OutOffset = phys - vm->SegmentPhysical;
        ok = TRUE;
    }
    ExReleasePushLockShared(&((BC250_VIDMM*)vm)->CpuUpdateLock);
    KeLeaveCriticalRegion();
    return ok;
}

static NTSTATUS VidMmFillTablesBodyLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG OffsetInBytes,
                                          ULONGLONG SizeInBytes, ULONG FillPattern)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONGLONG tablePhysical = Vm->SegmentPhysical + OffsetInBytes;

    __try {
        volatile ULONG* dst = (volatile ULONG*)(Vm->SegmentMapping + (SIZE_T)OffsetInBytes);
        ULONGLONG dwords = SizeInBytes / sizeof(ULONG);
        ULONGLONG i;

        for (i = 0; i < dwords; i++) dst[i] = FillPattern;
        KeMemoryBarrier();
        if (Vm->Shadow.Slots != NULL &&
            PagingPtShadowFill(&Vm->Shadow, tablePhysical, SizeInBytes, FillPattern) != PAGING_PT_OK) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            VidMmClearTable64KRange(Vm, OffsetInBytes, SizeInBytes);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }
    return status;
}

// PASSIVE_LEVEL. Synchronous CPU fill of Segment 3 (page-table storage) serialized under
// exclusive CpuUpdateLock so page-table zeroing never races with synchronous CPU PTE updates.
NTSTATUS VidMmFillTablesCpu(_In_ BC250_DEVICE* Device,
                            _In_ ULONGLONG OffsetInBytes,
                            _In_ ULONGLONG SizeInBytes,
                            _In_ ULONG FillPattern)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status = STATUS_SUCCESS;

    if (SizeInBytes == 0ULL) return STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (((OffsetInBytes | SizeInBytes) & 3ULL) != 0ULL) return STATUS_INVALID_PARAMETER;

    (void)VidMmBumpPteGen(Device);
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->SegmentMapping == NULL || vm->SegmentLength < PAGE_SIZE) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (OffsetInBytes >= vm->SegmentLength ||
               SizeInBytes > vm->SegmentLength - OffsetInBytes) {
        status = STATUS_INVALID_PARAMETER;
    } else {
        status = VidMmFillTablesBodyLocked(vm, OffsetInBytes, SizeInBytes, FillPattern);
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

static NTSTATUS VidMmCopyShadowBytesLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG SrcTablePhysical,
                                           ULONGLONG DstTablePhysical, ULONGLONG SizeInBytes)
{
    BOOLEAN reverse;
    ULONGLONG done = 0ULL;

    if (Vm->Shadow.Slots == NULL) return STATUS_SUCCESS;
    reverse = (DstTablePhysical > SrcTablePhysical &&
               (DstTablePhysical - SrcTablePhysical) < SizeInBytes) ? TRUE : FALSE;
    while (done < SizeInBytes) {
        ULONGLONG rem = SizeInBytes - done;
        ULONGLONG sCur, dCur;
        ULONG sStep, dStep, step;
        int sr;

        if (reverse) {
            ULONGLONG endS = SrcTablePhysical + rem;
            ULONGLONG endD = DstTablePhysical + rem;
            sStep = (ULONG)(((endS - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
            dStep = (ULONG)(((endD - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
            step = (sStep < dStep) ? sStep : dStep;
            if ((ULONGLONG)step > rem) step = (ULONG)rem;
            sCur = endS - step;
            dCur = endD - step;
        } else {
            sCur = SrcTablePhysical + done;
            dCur = DstTablePhysical + done;
            sStep = (ULONG)(PAGE_SIZE - (sCur & (PAGE_SIZE - 1ULL)));
            dStep = (ULONG)(PAGE_SIZE - (dCur & (PAGE_SIZE - 1ULL)));
            step = (sStep < dStep) ? sStep : dStep;
            if ((ULONGLONG)step > rem) step = (ULONG)rem;
        }
        sr = PagingPtShadowCopyBytes(&Vm->Shadow, sCur, dCur, step, 1);
        if (sr != PAGING_PT_OK && sr != PAGING_PT_MISSING) return STATUS_INVALID_PARAMETER;
        done += step;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS VidMmCopyTablesBytesBodyLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG SrcTablePhysical,
                                               ULONGLONG DstTablePhysical, ULONGLONG SizeInBytes)
{
    ULONGLONG srcOff = SrcTablePhysical - Vm->SegmentPhysical;
    ULONGLONG dstOff = DstTablePhysical - Vm->SegmentPhysical;
    NTSTATUS status = STATUS_SUCCESS;

    __try {
        RtlMoveMemory(Vm->SegmentMapping + (SIZE_T)dstOff,
                      Vm->SegmentMapping + (SIZE_T)srcOff,
                      (SIZE_T)SizeInBytes);
        KeMemoryBarrier();
        status = VidMmCopyShadowBytesLocked(Vm, SrcTablePhysical, DstTablePhysical, SizeInBytes);
        if (NT_SUCCESS(status)) VidMmClearTable64KRange(Vm, dstOff, SizeInBytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }
    return status;
}

// PASSIVE_LEVEL. Synchronous overlap-safe CPU byte copy within Segment 3 (TABLES -> TABLES).
NTSTATUS VidMmCopyTablesBytesCpu(_Inout_ BC250_DEVICE* Device,
                                 ULONGLONG SrcTablePhysical,
                                 ULONGLONG DstTablePhysical,
                                 ULONGLONG SizeInBytes);
NTSTATUS VidMmCopyTablesBytesCpu(_Inout_ BC250_DEVICE* Device,
                                 ULONGLONG SrcTablePhysical,
                                 ULONGLONG DstTablePhysical,
                                 ULONGLONG SizeInBytes)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status = STATUS_SUCCESS;

    if (SizeInBytes == 0ULL) return STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;

    (void)VidMmBumpPteGen(Device);
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->SegmentMapping == NULL || vm->SegmentLength < PAGE_SIZE) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (SrcTablePhysical < vm->SegmentPhysical ||
               (SrcTablePhysical - vm->SegmentPhysical) >= vm->SegmentLength ||
               SizeInBytes > vm->SegmentLength - (SrcTablePhysical - vm->SegmentPhysical) ||
               DstTablePhysical < vm->SegmentPhysical ||
               (DstTablePhysical - vm->SegmentPhysical) >= vm->SegmentLength ||
               SizeInBytes > vm->SegmentLength - (DstTablePhysical - vm->SegmentPhysical)) {
        status = STATUS_INVALID_PARAMETER;
    } else {
        status = VidMmCopyTablesBytesBodyLocked(vm, SrcTablePhysical, DstTablePhysical, SizeInBytes);
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

static NTSTATUS VidMmWriteTablesFromSysBodyLocked(_Inout_ BC250_VIDMM* Vm, ULONGLONG DstTablePhysical,
                                                  ULONGLONG SrcSysPhysical, ULONG SliceBytes)
{
    ULONGLONG dstOff = DstTablePhysical - Vm->SegmentPhysical;
    MM_COPY_ADDRESS srcAddr;
    SIZE_T copied = 0u;
    NTSTATUS status;

    srcAddr.PhysicalAddress.QuadPart = (LONGLONG)SrcSysPhysical;
    status = MmCopyMemory(Vm->CpuEntries, srcAddr, SliceBytes, MM_COPY_MEMORY_PHYSICAL, &copied);
    if (!NT_SUCCESS(status) || copied != SliceBytes) {
        return NT_SUCCESS(status) ? STATUS_PARTIAL_COPY : status;
    }
    __try {
        RtlCopyMemory(Vm->SegmentMapping + (SIZE_T)dstOff, Vm->CpuEntries, SliceBytes);
        KeMemoryBarrier();
        if (Vm->Shadow.Slots != NULL) {
            int sr = PagingPtShadowCopyBytes(&Vm->Shadow, 0ULL, DstTablePhysical, SliceBytes, 0);
            if (sr != PAGING_PT_OK && sr != PAGING_PT_MISSING) status = STATUS_INVALID_PARAMETER;
        }
        if (NT_SUCCESS(status)) VidMmClearTable64KRange(Vm, dstOff, SliceBytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }
    return status;
}

// PASSIVE_LEVEL. Synchronous CPU write of one <= PAGE_SIZE slice from system physical RAM into Segment 3.
NTSTATUS VidMmWriteTablesFromSysCpu(_Inout_ BC250_DEVICE* Device,
                                    ULONGLONG DstTablePhysical,
                                    ULONGLONG SrcSysPhysical,
                                    ULONG SliceBytes);
NTSTATUS VidMmWriteTablesFromSysCpu(_Inout_ BC250_DEVICE* Device,
                                    ULONGLONG DstTablePhysical,
                                    ULONGLONG SrcSysPhysical,
                                    ULONG SliceBytes)
{
    BC250_VIDMM* vm = (Device != NULL) ? Device->VidMm : NULL;
    NTSTATUS status = STATUS_SUCCESS;

    if (SliceBytes == 0u) return STATUS_SUCCESS;
    if (vm == NULL) return STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (SliceBytes > PAGE_SIZE ||
        (DstTablePhysical & (PAGE_SIZE - 1ULL)) + SliceBytes > PAGE_SIZE ||
        (SrcSysPhysical & (PAGE_SIZE - 1ULL)) + SliceBytes > PAGE_SIZE)
        return STATUS_INVALID_PARAMETER;

    (void)VidMmBumpPteGen(Device);
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&vm->CpuUpdateLock);
    if (!vm->Ready || !vm->Write || vm->SegmentMapping == NULL || vm->SegmentLength < PAGE_SIZE) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (DstTablePhysical < vm->SegmentPhysical ||
               (DstTablePhysical - vm->SegmentPhysical) >= vm->SegmentLength ||
               (ULONGLONG)SliceBytes > vm->SegmentLength - (DstTablePhysical - vm->SegmentPhysical)) {
        status = STATUS_INVALID_PARAMETER;
    } else {
        status = VidMmWriteTablesFromSysBodyLocked(vm, DstTablePhysical, SrcSysPhysical, SliceBytes);
    }
    ExReleasePushLockExclusive(&vm->CpuUpdateLock);
    KeLeaveCriticalRegion();
    (void)VidMmBumpPteGen(Device);
    return status;
}

#endif /* defined(AMDGPU_WDDM_PHOENIX_KMD) */
