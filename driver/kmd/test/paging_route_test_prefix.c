/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#define InterlockedAdd64(p,v) (*(p)+=(v))
typedef long long LONG64;

#include "paging_window.h"
#include "paging_intervals.h"
#include "paging_permutation.h"
#define BC250_GFX_TAG 0
#define MAXULONG 0xfffffffful
#define BC250_WDDM_TAG 0
#include "paging_aperture_state.h"
/* The operation codes and the interface version of the WDK, so the host compiles the WDDM 2.9 branches
 * that the miniport compiles (d3dukmdt.h and d3dkmddi.h, WDK 10.0.26100.0). */
#define DXGK_OPERATION_MAP_APERTURE_SEGMENT 5
#define DXGK_OPERATION_UNMAP_APERTURE_SEGMENT 6
#define DXGK_OPERATION_MAP_APERTURE_SEGMENT2 17
#define DXGKDDI_INTERFACE_VERSION_WDDM2_9 0xE003
#define DXGKDDI_INTERFACE_VERSION DXGKDDI_INTERFACE_VERSION_WDDM2_9
#include "paging_private.h"
#include "paging_pt_shadow.h"
#include "paging_graph_batch.h"
#include "paging_capture.h"
#define BC250_VIDMM_SHADOW_TAG 0
#define BC250_VIDMM_PAGING_VA_BYTES (1ull<<30)
#include "paging_stream.h"
#include "paging_mc.h"
#include "bc250_gart.h"
#include "vmid_pool.h"
typedef unsigned long long ULONGLONG;
typedef unsigned long ULONG;
typedef int BOOLEAN;
typedef unsigned int UINT;
typedef long LONG;
typedef unsigned long* PULONG;
typedef unsigned char* PUCHAR;
#define DISPATCH_LEVEL 2
/* The kernel spelling of a C_ASSERT, so the extracted text keeps its own compile-time checks. */
#define C_ASSERT_JOIN2(a,b) a##b
#define C_ASSERT_JOIN(a,b) C_ASSERT_JOIN2(a,b)
#define C_ASSERT(e) typedef char C_ASSERT_JOIN(route_c_assert_,__LINE__)[(e)?1:-1]
/* Pure C per-device profile table: the extracted builders read Device->Profile through its helpers. */
#include "device_profile.h"
#include "memory_limits.h"
/* The display state of the start, as the extracted framebuffer range reads it. Plain C, no WDK types. */
#include "display_start.h"
typedef struct _BC250_VIDMM BC250_VIDMM;
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096
#define BC250_PAGING_MARKER_SLOT 5
#define RtlZeroMemory(p,n) memset(p,0,n)
typedef enum {BC250PagingSupported,BC250PagingNotReady,BC250PagingNoTranslation,BC250PagingSystemMemory} BC250_WDDM_PAGING_UNSUPPORTED;
typedef struct {struct {long long QuadPart;} VramPhysical;ULONGLONG VramMcBase,VramLength;void*Gfx;void*Wddm;int GfxPagingLock;BOOLEAN FullWddm,VramEnabled,VramWriteEnabled;
 /* The firmware display this start found, as vram.c reads it: the POST buffer and the two views its address
  * can lie in, the display state, and the cold scan-out reserve of a start without a firmware display. */
 struct {ULONG Pitch,Height;struct {long long QuadPart;} PhysicAddress;} Post;
 struct {long long QuadPart;} Bar0Physical;ULONGLONG Bar0Length,ColdScanoutBytes;unsigned long DisplayStart;
 int GartLock;PAGING_APERTURE WddmAperture;
 /* Per-adapter state and the admitted profile row, as bc250kmd.h holds them. */
 BC250_VIDMM* VidMm;const BC250_DEVICE_PROFILE* Profile;volatile long long VidMmPteGen;
 ULONGLONG DisplayReservationEnd,VramTopReserved,WddmApertureRequest;
 unsigned char LargePageLayout;BOOLEAN DmaRemappingActive,SystemPages64K,SystemSizes64K,LargePages;
 volatile LONG ApertureOffered;} BC250_DEVICE;
/* The part of gfx.c BC250_GFX that the extracted builders read, the VMID pool of GfxPagingBuildFlush included.
 * The generator reads the field names of this model and of the production structure with one function, which
 * removes the comments of both as C does, and refuses a name that the production structure does not declare. A
 * declaration in a form that the function does not know stops the generator instead of yielding a name of its
 * own invention, and the generator holds that rule against eight planted fields on each run. */
/* GFX_MODEL_BEGIN */
typedef struct {BOOLEAN PagingWindowReady;PAGING_WINDOW PagingWindow;struct amdgpu_device*PagingDevicePtr;BOOLEAN PagingReady;struct amdgpu_ring*PagingRing;BOOLEAN PagingCpuBootstrap;struct bc250_mem PagingCopyStaging;
 BOOLEAN VmidPoolGate;int VmidLock;BC250_VMID_TABLE Vmid;long VmidFlushes,VmidFlushVmids;} BC250_GFX;
/* GFX_MODEL_END */
static ULONGLONG translated;static int isSystem,translationOk=1,fragmented;
/* Off by default. On, the access domain follows bit 16 of the virtual address, so two 64 KiB aligned
 * addresses can lie in different domains. A page table of this driver is local, so a builder that reads
 * two tables needs each side to be able to decide alone. */
static int system_by_64k;
static int use_retained_walk,translation_by_offset;
BOOLEAN VidMmTranslateRetainedPaging(const BC250_DEVICE*,ULONGLONG,ULONGLONG,ULONGLONG*,BOOLEAN*);
BOOLEAN VidMmTranslateRetainedPagingAccess(const BC250_DEVICE*,ULONGLONG,ULONGLONG,BOOLEAN,ULONGLONG*,BOOLEAN*);
static int native_readable=1,native_writeable=1;
static unsigned virtual_graph_local_mask;
/* Eight mapped pages from virtual page 16: three a side for a graph of three pages, and room for a side
 * that holds one page more than the other because the two sides start at different page offsets. */
static int virtual_graph_map;static ULONGLONG virtual_graph_pages[8];
static int VidMmTranslatePaging(const BC250_DEVICE*d,ULONGLONG r,ULONGLONG v,ULONGLONG*p,BOOLEAN*s){if(virtual_graph_map){unsigned page=(unsigned)(v>>12);if(page<16 || page>=24)return 0;*p=virtual_graph_pages[page-16]+(v&4095);*s=(virtual_graph_local_mask&(1u<<(page-16)))==0;return r==4096;}if(use_retained_walk)return VidMmTranslateRetainedPaging(d,r,v,p,s);(void)r;(void)v;*p=fragmented ? 0x100000ull+((v/4096)%17)*8192+(v&4095) : translated+(translation_by_offset?(v&4095):0);*s=system_by_64k?(BOOLEAN)((v>>16)&1):isSystem;return translationOk;}

static BOOLEAN VidMmTranslatePagingAccess(const BC250_DEVICE*d,ULONGLONG r,ULONGLONG v,BOOLEAN w,ULONGLONG*p,BOOLEAN*s) {
 if(use_retained_walk)return VidMmTranslateRetainedPagingAccess(d,r,v,w,p,s);
 if(!native_readable || (w && !native_writeable))return FALSE;
 return VidMmTranslatePaging(d,r,v,p,s);
}
typedef long NTSTATUS;
typedef void* PVOID;
#define STATUS_NOT_SUPPORTED (-6)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_DEVICE_NOT_READY (-2)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER (-3)
static int gart_capture_lock,gart_capture_calls,gart_capture_unlocked;
static NTSTATUS gart_capture_status=STATUS_SUCCESS;
static void ExAcquireFastMutex(int* lock){(void)lock;gart_capture_lock++;}
static void ExReleaseFastMutex(int* lock){(void)lock;gart_capture_lock--;}
static NTSTATUS GartDevice(BC250_DEVICE* d,struct amdgpu_device** a,BOOLEAN* enabled)
{
 (void)d;gart_capture_calls++;
 if(gart_capture_lock!=1)gart_capture_unlocked++;
 *a=gart_capture_status==STATUS_SUCCESS?&g_adev:NULL;*enabled=FALSE;
 return gart_capture_status;
}
#define BC250_GFX_PAGING_BUFFER_BYTES 65536u
static int flush_lock_depth,flush_region_depth,cpu_lock_depth;
static void ExAcquirePushLockExclusive(int*p){(void)p;cpu_lock_depth++;}
static void ExReleasePushLockExclusive(int*p){(void)p;cpu_lock_depth--;}
static void KeEnterCriticalRegion(void){flush_region_depth++;}
static void KeLeaveCriticalRegion(void){flush_region_depth--;}
static void ExAcquirePushLockShared(int*p){(void)p;flush_lock_depth++;}
static void ExReleasePushLockShared(int*p){(void)p;flush_lock_depth--;}

#include "bc250_pte.h"
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define DXGK_PAGETABLEUPDATE_GPU_PHYSICAL 1
#define DXGK_PAGETABLEUPDATE_CPU_VIRTUAL 2
/* Field-level host model, not a WDK layout test; the full KMD build checks ABI. */
typedef struct {ULONG SegmentId;ULONGLONG SegmentOffset;} D3DGPU_PHYSICAL_ADDRESS;
typedef struct {ULONGLONG Flags,PageAddress;} DXGK_PTE;
typedef struct {
 UINT UpdateMode,PageTableLevel,NumPageTableEntries,StartIndex;
 struct {int Use64KBPages,Repeat,InitialUpdate,NotifyEviction;} Flags;
 union {D3DGPU_PHYSICAL_ADDRESS GpuPhysical;void*CpuVirtual;} PageTableAddress;
 const DXGK_PTE*pPageTableEntries;
 const DXGK_PTE*pPageTableEntries64KB;
} DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE;
/* The kernel names the extracted VidMm state uses. The lock and the bitmap keep the host mocks above. */
typedef int EX_PUSH_LOCK;
typedef struct {ULONG SizeOfBitMap;PULONG Buffer;} RTL_BITMAP;
static void RtlInitializeBitMap(RTL_BITMAP*map,PULONG buffer,ULONG bits){map->SizeOfBitMap=bits;map->Buffer=buffer;}
static ULONG RtlCheckBit(const RTL_BITMAP*map,ULONG bit){return (map->Buffer[bit/32]>>(bit%32))&1u;}
static void RtlSetBit(RTL_BITMAP*map,ULONG bit){map->Buffer[bit/32]|=1ul<<(bit%32);}
static void RtlClearBit(RTL_BITMAP*map,ULONG bit){map->Buffer[bit/32]&=~(1ul<<(bit%32));}
/* VIDMM_STATE: the production constants, their compile-time checks and BC250_VIDMM, taken from vidmm.c. */
/* VIDMM_STATE */
static BC250_VIDMM g_VidMm;
static enum bc250_pte_kind VidMmKind(UINT level){return level ? BC250_PTE_DIRECTORY : BC250_PTE_LEAF;}
static void KeMemoryBarrier(void){}

#include <excpt.h>
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_INSUFFICIENT_RESOURCES (-4)
#define POOL_FLAG_PAGED 1
#define POOL_FLAG_NON_PAGED 2
#define PAGE_READWRITE 2
#define PAGE_NOCACHE 4
typedef size_t SIZE_T;
typedef size_t ULONG_PTR;
typedef long long LONGLONG;
typedef struct {long long QuadPart;} PHYSICAL_ADDRESS;
/* The interlocked helpers take the volatile state of the extracted struct, as the kernel ones do. */
static long TestIncrement(volatile long*p){return ++*p;}
static long long TestIncrement64(volatile long long*p){return ++*p;}
#define InterlockedIncrement TestIncrement
#define InterlockedIncrement64 TestIncrement64
static long TestExchangeAdd(volatile long*p,long v){long o=*p;*p+=v;return o;}
#define InterlockedExchangeAdd TestExchangeAdd
static long long TestCompareExchange64(volatile long long*p,long long x,long long c){long long o=*p;if(o==c)*p=x;return o;}
#define InterlockedCompareExchange64 TestCompareExchange64
static long long TestReadAcquire64(const volatile long long*p){return *p;}
#define ReadAcquire64 TestReadAcquire64
/* PTE_GENERATION: the per-adapter PTE/TLB generation helpers of bc250kmd.h. */
#define FORCEINLINE __inline
/* PTE_GENERATION */
#include "log_rate.h"
static int cpu_map_fail,cpu_map_live,cpu_map_calls;
static ULONGLONG last_map_physical;static SIZE_T last_map_bytes;
__declspec(align(4096)) static u64 cpu_storage[4096];
#define cpu_table (cpu_storage+512)
/* The physical address that cpu_storage stands for: the one the driver asked to map, or the one a case
 * that builds the VidMm state by hand put there (route_storage_at). MmGetPhysicalAddress answers from it,
 * so a pointer into the storage and the state of the adapter under test always name the same bytes. */
static ULONGLONG storage_physical=0x200000000ull;
static void*MmMapIoSpaceEx(PHYSICAL_ADDRESS p,SIZE_T bytes,unsigned protect){last_map_physical=(ULONGLONG)p.QuadPart;last_map_bytes=bytes;storage_physical=(ULONGLONG)p.QuadPart;(void)protect;cpu_map_calls++;if(cpu_map_fail)return NULL;cpu_map_live++;return cpu_storage;}
static void MmUnmapIoSpace(void*p,SIZE_T bytes){(void)p;(void)bytes;cpu_map_live--;}
static void GuardLog(const char*format,...){(void)format;}

#define MAXULONGLONG (~0ull)
#define PAGE_SHIFT 12
#define PASSIVE_LEVEL 0
static int KeGetCurrentIrql(void){return PASSIVE_LEVEL;}
static void ExInitializePushLock(int*p){*p=0;}
static unsigned cpu_write_setting=1;
static unsigned GuardReadSetting(const wchar_t*name,unsigned def){(void)name;(void)def;return cpu_write_setting;}
static ULONGLONG VidMmSystemLimit(void){return 0;}

/* Guarded pool blocks. Each allocation ends at the last byte of a committed page, and the page behind
 * it is reserved only. One byte of read or write past the end of a pool block therefore faults, and the
 * fault handler of the run reports it as a failed check. A size that is not a multiple of eight keeps
 * up to seven unused bytes at its end, because the start keeps the eight-byte alignment of the pool.
 * In front of the block are the bytes that round its size up to a whole page, and a second page with no
 * access. The front bytes hold a pattern that the release checks, so a write before the start of a block
 * either faults or fails that check. The page allocator is declared here: windows.h and the kernel names
 * of this harness cannot share one translation unit. */
#pragma comment(lib,"kernel32.lib")
#define ROUTE_MEM_COMMIT 0x00001000ul
#define ROUTE_MEM_RESERVE 0x00002000ul
#define ROUTE_MEM_RELEASE 0x00008000ul
#define ROUTE_PAGE_READWRITE 0x04ul
__declspec(dllimport) void* __stdcall VirtualAlloc(void*,SIZE_T,unsigned long,unsigned long);
__declspec(dllimport) int __stdcall VirtualFree(void*,SIZE_T,unsigned long);
#define ROUTE_POOL_SLOTS 256
#define ROUTE_POOL_FRONT 0xA5u
static struct {unsigned char* block;unsigned char* base;SIZE_T front,bytes,tail;} route_pool[ROUTE_POOL_SLOTS];
static int RoutePoolSlotIntact(int slot)
{
 SIZE_T j;
 for(j=0;j<route_pool[slot].front;j++)
  if(route_pool[slot].base[PAGE_SIZE+j]!=ROUTE_POOL_FRONT)return 0;
 for(j=0;j<route_pool[slot].tail;j++)
  if(route_pool[slot].block[route_pool[slot].bytes+j]!=ROUTE_POOL_FRONT)return 0;
 return 1;
}
static int shadow_pool_fail,shadow_pool_live,shadow_pool_calls,shadow_pool_fail_at;
static SIZE_T shadow_pool_last_bytes;
static void*ExAllocatePool2(unsigned flags,SIZE_T bytes,unsigned tag)
{
 SIZE_T padded=(bytes+7u)&~(SIZE_T)7u,pages=(padded+PAGE_SIZE-1)/PAGE_SIZE,front;
 unsigned char* base;unsigned char* p;int i;
 (void)flags;(void)tag;
 if(++shadow_pool_calls==shadow_pool_fail_at || shadow_pool_fail)return NULL;
 if(!pages)pages=1;
 base=(unsigned char*)VirtualAlloc(NULL,(pages+2)*PAGE_SIZE,ROUTE_MEM_RESERVE,ROUTE_PAGE_READWRITE);
 if(!base)return NULL;
 if(!VirtualAlloc(base+PAGE_SIZE,pages*PAGE_SIZE,ROUTE_MEM_COMMIT,ROUTE_PAGE_READWRITE)) {
  VirtualFree(base,0,ROUTE_MEM_RELEASE);return NULL;
 }
 front=pages*PAGE_SIZE-padded;
 p=base+PAGE_SIZE+front;
 memset(base+PAGE_SIZE,ROUTE_POOL_FRONT,front);
 memset(p+bytes,ROUTE_POOL_FRONT,padded-bytes);
 for(i=0;i<ROUTE_POOL_SLOTS && route_pool[i].block;i++);
 check(i<ROUTE_POOL_SLOTS,"guarded pool table holds every live block");
 if(i==ROUTE_POOL_SLOTS){VirtualFree(base,0,ROUTE_MEM_RELEASE);return NULL;}
 route_pool[i].block=p;route_pool[i].base=base;route_pool[i].front=front;
 route_pool[i].bytes=bytes;route_pool[i].tail=padded-bytes;
 shadow_pool_live++;shadow_pool_last_bytes=bytes;
 return p;
}
static void ExFreePoolWithTag(void*p,unsigned tag)
{
 int i;(void)tag;
 for(i=0;i<ROUTE_POOL_SLOTS && route_pool[i].block!=(unsigned char*)p;i++);
 check(i<ROUTE_POOL_SLOTS,"a released block is a block this pool gave out");
 if(i<ROUTE_POOL_SLOTS) {
  check(RoutePoolSlotIntact(i),"a released pool block kept the bytes in front of it and behind it");
  VirtualFree(route_pool[i].base,0,ROUTE_MEM_RELEASE);
  route_pool[i].block=NULL;route_pool[i].base=NULL;
  route_pool[i].front=route_pool[i].bytes=route_pool[i].tail=0;
 }
 shadow_pool_live--;
}

/* A write that misses the guard page by fewer than eight bytes lands in the padding of the block. Run
 * this after each case, so that such a write is a failure of the case and not of a later one. */
static void RoutePoolIntact(void)
{
 int i,bad=0;
 for(i=0;i<ROUTE_POOL_SLOTS;i++)
  if(route_pool[i].block && !RoutePoolSlotIntact(i))bad++;
 check(!bad,"every live pool block kept the bytes in front of it and behind it");
}
static ULONGLONG override_cpu_physical;
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void*p){PHYSICAL_ADDRESS a;a.QuadPart=(long long)(override_cpu_physical ? override_cpu_physical : storage_physical+(ULONGLONG)((unsigned char*)p-(unsigned char*)cpu_storage));return a;}
typedef enum {MmNonCached=0,MmCached=1,MmWriteCombined=2,MmMaximumCacheType=6} MEMORY_CACHING_TYPE;
static unsigned cache_attribute_calls;static ULONGLONG cache_attribute_physical;
static NTSTATUS MmGetCacheAttribute(PHYSICAL_ADDRESS physical,MEMORY_CACHING_TYPE* type) {
 check(cpu_lock_depth>0,"physical cache diagnostic runs under CPU table lifetime lock");
 cache_attribute_calls++;cache_attribute_physical=(ULONGLONG)physical.QuadPart;
 *type=MmNonCached;return STATUS_SUCCESS;
}


typedef struct {
 UINT NumPageTableEntries;ULONGLONG SrcPageTableAddress,DstPageTableAddress;
 UINT SrcStartPteIndex,DstStartPteIndex;
} DXGK_BUILDPAGINGBUFFER_COPY_RANGE;

// Match the anonymous struct/union syntax of the real WDK Transfer fields.
#pragma warning(push)
#pragma warning(disable:4201)
typedef union {
 struct {UINT Swizzle:1;UINT Unswizzle:1;UINT AllocationIsIdle:1;UINT TransferStart:1;UINT TransferEnd:1;UINT Reserved:27;};
 UINT Value;
} DXGK_TRANSFERFLAGS;
#define RtlCopyMemory(d,s,n) memcpy(d,s,n)
typedef union {struct {UINT CacheCoherent:1;UINT Reserved:31;};UINT Value;} DXGK_MAPAPERTUREFLAGS;
typedef struct {
 UINT Operation;
 void*pDmaBuffer;void*pDmaBufferPrivateData;
 ULONG DmaSize,DmaBufferPrivateDataSize,DmaBufferWriteOffset,MultipassOffset;
 struct {UINT NumRanges;DXGK_BUILDPAGINGBUFFER_COPY_RANGE*pRanges;} CopyPageTableEntries;
 struct {
  SIZE_T TransferSize;UINT TransferOffset,MdlOffset;DXGK_TRANSFERFLAGS Flags;
  struct {UINT SegmentId;union {PHYSICAL_ADDRESS SegmentAddress;void*pMdl;};} Source,Destination;
 } Transfer;
 struct {SIZE_T FillSize;UINT FillPattern;struct {UINT SegmentId;PHYSICAL_ADDRESS SegmentAddress;} Destination;} Fill;
 struct {UINT SegmentId;SIZE_T OffsetInPages,NumberOfPages;void* pMdl;DXGK_MAPAPERTUREFLAGS Flags;ULONG MdlOffset;} MapApertureSegment;
 /* WDDM 2.9 address descriptor list: PageCount and Flags first, as Bc250DmaAdlPage reads them. */
 struct {UINT SegmentId;SIZE_T OffsetInPages,NumberOfPages;ULONG AdlOffset;
  struct {UINT PageCount,Flags;union {ULONGLONG BasePageNumber;const ULONGLONG* Pages;};} Adl;
  DXGK_MAPAPERTUREFLAGS Flags;} MapApertureSegment2;
 struct {UINT SegmentId;SIZE_T OffsetInPages,NumberOfPages;PHYSICAL_ADDRESS DummyPage;} UnmapApertureSegment;
 struct {ULONGLONG TransferSizeInBytes,SourceVirtualAddress,DestinationVirtualAddress,AllocationOffsetInBytes;void* hAllocation;} TransferVirtual;
 struct {ULONGLONG FillSizeInBytes,DestinationVirtualAddress;ULONG FillPattern;} FillVirtual;
 ULONGLONG DmaBufferGpuVirtualAddress;
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE UpdatePageTable;
} DXGKARG_BUILDPAGINGBUFFER;
#pragma warning(pop)


#define BC250_VRAM_TOP_RESERVED 0x2000000ull
/* The firmware framebuffer range that the extracted memory layout carves around. Both bodies come from
 * vram.c, so the layout under test and the range it avoids cannot disagree; the cases describe the start
 * through the adapter's own POST and display fields. */
BOOLEAN VramFramebufferOffset(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset);
BOOLEAN VramFramebufferExtent(_In_ const BC250_DEVICE* Device, _Out_ ULONGLONG* Offset, _Out_ ULONGLONG* Bytes);
#include "bc250_dma.h"
#include "umd_caps.h"
#include "object_index.h"
static long TestExchange(volatile long*p,long v){long o=*p;*p=v;return o;}
#define InterlockedExchange TestExchange
/* The GPU-memory view of the walk, its span form and the native PTE builder are the boundary of the
 * extracted DDI: each routes to the extracted walk under -use_retained_walk, else to the model above. */
BOOLEAN VidMmTranslateRetained(const BC250_DEVICE*,ULONGLONG,ULONGLONG,ULONGLONG*,BOOLEAN*);
BOOLEAN VidMmTranslateRetainedPagingAccessSpan(const BC250_DEVICE*,ULONGLONG,ULONGLONG,ULONGLONG,BOOLEAN,ULONGLONG*,BOOLEAN*,ULONGLONG*);
static BOOLEAN VidMmTranslate(const BC250_DEVICE*d,ULONGLONG r,ULONGLONG v,ULONGLONG*p,BOOLEAN*s)
{
 if(use_retained_walk)return VidMmTranslateRetained(d,r,v,p,s);
 return (BOOLEAN)VidMmTranslatePaging(d,r,v,p,s);
}
/* One page a call in the model: the span coalescing itself is the extracted walk's own answer. */
static BOOLEAN VidMmTranslatePagingAccessSpan(const BC250_DEVICE*d,ULONGLONG r,ULONGLONG v,ULONGLONG max,
 BOOLEAN w,ULONGLONG*p,BOOLEAN*s,ULONGLONG*span)
{
 ULONGLONG page;
 if(use_retained_walk)return VidMmTranslateRetainedPagingAccessSpan(d,r,v,max,w,p,s,span);
 *span=0;
 if(!VidMmTranslatePagingAccess(d,r,v,w,p,s))return FALSE;
 page=PAGE_SIZE-(v&(PAGE_SIZE-1));
 *span=max<page?max:page;
 return TRUE;
}
static int native_ptes_refuse;static unsigned native_ptes_calls;
static NTSTATUS GfxPagingBuildVirtualPtes(BC250_DEVICE*d,ULONGLONG src,ULONGLONG dst,ULONG entries,
 PVOID buffer,ULONGLONG dmaBase,ULONG offset,ULONG free,struct PAGING_NATIVE_RESULT* built)
{
 (void)d;(void)src;(void)dst;(void)buffer;(void)dmaBase;(void)offset;(void)free;
 native_ptes_calls++;
 if(native_ptes_refuse)return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
 memset(built,0,sizeof(*built));built->Bytes=entries*(unsigned)sizeof(ULONGLONG);
 return STATUS_SUCCESS;
}

typedef unsigned char UCHAR;
#define STATUS_BUFFER_TOO_SMALL (-5)
#define BC250_WDDM_SEGMENT_APERTURE 2u
#define BC250_WDDM_PAGING_BUFFER_BYTES 0x10000ul
#define BC250_WDDM_LEVEL_COUNT 4u
#define BC250_WDDM_LEVEL_BITS 9u
#define BC250_WDDM_PAGE_TABLE_BYTES 4096u
#define BC250_WDDM_SEGMENT_VRAM 1u
#define BC250_WDDM_SEGMENT_TABLES 3u
static int WddmAnswersLogged(const BC250_DEVICE*d){(void)d;return 0;}
typedef struct {struct {UINT CpuVisible,LocalBudgetGroup,NonLocalBudgetGroup,DirectFlip,Aperture,CacheCoherent,Value;} Flags;PHYSICAL_ADDRESS BaseAddress,CpuTranslatedAddress;SIZE_T Size,CommitLimit;} DXGK_SEGMENTDESCRIPTOR4;
typedef struct {UINT NbSegment,SegmentDescriptorStride;void*pSegmentDescriptor;UINT PagingBufferSegmentId,PagingBufferSize,PagingBufferPrivateDataSize;} DXGK_QUERYSEGMENTOUT4;
typedef struct {UINT InputDataSize,OutputDataSize;void*pInputData;void*pOutputData;} DXGKARG_QUERYADAPTERINFO;
#include "query_output.h"
typedef struct {UINT LevelIndex;} DXGK_QUERYPAGETABLELEVELDESCIN;
typedef struct {UINT PageTableIndexBitCount,PageTableSizeInBytes,PageTableAlignmentInBytes,PageTableSegmentId,PagingProcessPageTableSegmentId;} DXGK_PAGE_TABLE_LEVEL_DESC;

#define BC250_IB_PROBE_DWORDS 240u
#define MM_COPY_MEMORY_PHYSICAL 1u
typedef union {PHYSICAL_ADDRESS PhysicalAddress;void*VirtualAddress;} MM_COPY_ADDRESS;
static int probe_copy_fail,probe_copy_short,probe_copy_calls;static u64 probe_copy_address;static SIZE_T probe_copy_bytes;
static NTSTATUS MmCopyMemory(void*dst,MM_COPY_ADDRESS src,SIZE_T bytes,ULONG flags,SIZE_T*done){unsigned i;check(flags==MM_COPY_MEMORY_PHYSICAL && flush_lock_depth>0,"physical diagnostic copy under table lifetime lock");probe_copy_calls++;probe_copy_address=(u64)src.PhysicalAddress.QuadPart;probe_copy_bytes=bytes;*done=probe_copy_short?bytes-4:bytes;for(i=0;i<*done/4;i++)((ULONG*)dst)[i]=0xABC00000u+i;return probe_copy_fail?STATUS_INVALID_PARAMETER:STATUS_SUCCESS;}

// MDL/PFN layout model: the full WDK build checks real platform types/macros.
typedef ULONGLONG PFN_NUMBER;
typedef struct {ULONG ByteCount,ByteOffset;} MDL,*PMDL;
#define MmGetMdlByteOffset(m) ((m)->ByteOffset)
#define MmGetMdlByteCount(m) ((m)->ByteCount)
#define MmGetMdlPfnArray(m) ((PFN_NUMBER*)((m)+1))

// Mdl != NULL selects OS PFNs; otherwise Address is already an MC address.
// Length bounds bytes from this endpoint's start; FirstPage applies only to MDLs.
typedef struct _BC250_PAGING_ENDPOINT {
    PMDL Mdl;
    ULONGLONG Address,Length;
    ULONG FirstPage;
    BOOLEAN Aperture;
} BC250_PAGING_ENDPOINT;
BOOLEAN GfxPagingEndpointValid(const BC250_DEVICE*,const BC250_PAGING_ENDPOINT*,ULONGLONG);

typedef struct _BC250_PAGING_APERTURE_OP {
    PMDL Mdl;
    ULONGLONG FirstPage,PageCount,DummyPhysical;
    ULONG MdlOffset;
    BOOLEAN Unmap,CacheCoherent;
} BC250_PAGING_APERTURE_OP;
typedef struct _BC250_PAGING_COPY_SLICE {
    ULONGLONG SourcePhysical,DestinationPhysical;
    ULONG Bytes;
    BOOLEAN SourceSystem,DestinationSystem;
} BC250_PAGING_COPY_SLICE;

BOOLEAN VidMmResolveAperture(const BC250_DEVICE* Device, ULONGLONG Mc, ULONG Bytes, ULONGLONG* Physical);
BOOLEAN VidMmApertureRangeValid(const BC250_DEVICE* Device, ULONGLONG Mc, ULONGLONG Bytes);

// Count actual graph planner calls in extracted builders; macro recursion suppression
// calls the real separately compiled implementation. Host instrumentation only.
static unsigned captured_graph_plan_calls;
#define PagingPageGraphPlan(...) (++captured_graph_plan_calls, PagingPageGraphPlan(__VA_ARGS__))

// Object-list model for actual admission helpers. Publication observes metadata
// immediately; no Windows scheduler or asynchronous StopDevice is simulated.
#define BC250_WDDM_MAGIC_CONTEXT 1
typedef int KIRQL;
void VidMmStop(BC250_DEVICE*);
/* WDDM_XFER_KINDS: the transfer kinds that index the adapter's paging counters, taken from wddm.c. */
/* WDDM_XFER_KINDS */
typedef struct TEST_LINK {struct TEST_LINK *next,*prev;} TEST_LINK;
typedef struct {unsigned Magic;BC250_DEVICE* Device;PAGING_CAPTURE_OWNER Captures;TEST_LINK Link;
 ULONGLONG Serial;void* HashNext;} BC250_WDDM_OBJECT;
typedef struct {int Lock,Stopping;TEST_LINK Objects;unsigned ObjectCount;ULONGLONG ObjectSerial;
 BC250_OBJECT_INDEX ObjectIndex;ULONG ApertureNonLocalBudgetGroup;
 volatile LONG PagingTransfersBuilt,PagingXferCount[BC250WddmXferKinds];
 volatile LONGLONG PagingBytesMoved,PagingXferBytes[BC250WddmXferKinds];
 LONGLONG CaptureReservedTotal,CaptureHeapTotal,CaptureContextPeakPlans,CaptureContextPeakReservedBytes,PagingNativeFills,PagingNativeTransfers,PagingNativeBytes,PagingNativePtes,PagingDmaGapProofs;} BC250_WDDM;
static int context_lock_depth,context_publications,context_reserved_publications;
static void KeAcquireSpinLock(int* lock,KIRQL* irql){(void)lock;*irql=0;context_lock_depth++;}
static void KeReleaseSpinLock(int* lock,KIRQL irql){(void)lock;(void)irql;context_lock_depth--;}
static void InsertTailList(TEST_LINK* head,TEST_LINK* entry)
{
 BC250_WDDM_OBJECT* object=(BC250_WDDM_OBJECT*)((char*)entry-offsetof(BC250_WDDM_OBJECT,Link));
 context_publications++;
 if(object->Captures.Storage && object->Captures.StorageBytes)context_reserved_publications++;
 entry->next=head;entry->prev=head->prev;head->prev->next=entry;head->prev=entry;
}
