/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "adapter_owner.h"
#include "gpu_clock.h"
#include "wddm29_iommu_bridge.h"
typedef void* PDEVICE_OBJECT;
typedef UCHAR KIRQL;
C_ASSERT(sizeof(KSPIN_LOCK) == sizeof(SRWLOCK));
static void KeAcquireSpinLock(KSPIN_LOCK* lock, KIRQL* oldIrql) { *oldIrql = 0; AcquireSRWLockExclusive((PSRWLOCK)lock); }
static void KeReleaseSpinLock(KSPIN_LOCK* lock, KIRQL oldIrql) { (void)oldIrql; ReleaseSRWLockExclusive((PSRWLOCK)lock); }
#define NTSTATUS LONG
#define STATUS_SUCCESS ((LONG)0)
#define STATUS_DEVICE_BUSY ((LONG)-1)
#define STATUS_INSUFFICIENT_RESOURCES ((LONG)-2)
#define STATUS_DEVICE_NOT_READY ((LONG)-3)
#define STATUS_DEVICE_DATA_ERROR ((LONG)-4)
#define STATUS_NOT_SUPPORTED ((LONG)-5)
#define NT_SUCCESS(status) ((LONG)(status)>=0)
#define POOL_FLAG_NON_PAGED 0
#define BC250_TAG 0
#define D3DKMDT_VPPR_IDENTITY 0
#define BC250_FAN_REASON_STOP 0
#define NotificationEvent 0
#define StageAddDevice 0
#define StageStopEnter 1
#define StageStopDone 2
#define BC250_DISPLAY_BACKEND_NONE 0
#define BC250_DISPLAY_FENCE_STOPPED 0x04ul
typedef struct { unsigned long AccessLostFence; } MOCK_DISPLAY_LIFECYCLE;
static void Bc250DisplayLifecycleSetFence(MOCK_DISPLAY_LIFECYCLE* state, unsigned long bits) {
 if (state != NULL) state->AccessLostFence |= bits;
}
static LONG touches, allocations, frees, failAllocation, retained, checks, failures, stopCalls, bootMarks;
static HANDLE releaseGate, enteredGate;
static LONG connectorStopResult;
struct _BC250_DEVICE;
typedef struct _BC250_DISPLAY_BRIDGE_OPS {
 void (*Stop)(struct _BC250_DEVICE* Device, void* Context);
} BC250_DISPLAY_BRIDGE_OPS;
typedef struct { unsigned DmaRemappingCapable; unsigned DmaAddressBits; } BC250_DEVICE_PROFILE;
static int Bc250DeviceProfileDmaRemappingCapable(const BC250_DEVICE_PROFILE* row) { return (row && row->DmaRemappingCapable) ? 1 : 0; }
static unsigned Bc250DeviceProfileDmaAddressBits(const BC250_DEVICE_PROFILE* row) { return (row && row->DmaAddressBits >= 16u && row->DmaAddressBits <= 48u) ? row->DmaAddressBits : 48u; }
static int Bc250DisplayBackendAllowsDcn201(int backend) { (void)backend; return 1; }
static int Bc250DeviceProfileHasCyanSkillfishMmio(const BC250_DEVICE_PROFILE* row) { (void)row; return 1; }
typedef const wchar_t* PCWSTR;
typedef struct _BC250_DEVICE {
 const BC250_DEVICE_PROFILE* Profile;
 void* PhysicalDeviceObject;
 const BC250_DISPLAY_BRIDGE_OPS* DisplayBridgeOps;
 void* DisplayBridgeContext;
 int Rotation,Smu,Hwmon,GartLock,IommuLock,GfxPagingLock,GfxAccessLock,GfxAccessDrained,GfxRetireEvent,GfxAccessClosed,PspSessionLock,DcnScanoutLock;
 BOOLEAN StopDone,GpuStopUnconfirmed,IhQuiet,GfxStopQuiet,PspStopQuiet,GartStopQuiet,GfxStopPrepared,GartStopPrepared,Started,InheritedSignalValid,SystemDisplayReady,PostDisplayStopAttempted,DmaRemappingCapable,DmaRemappingActive;
 BC250_WDDM29_IOMMU_STATE Iommu;
 volatile LONG IommuExclusiveBlocking;
 volatile LONG64 VidMmPteGen;
 int DisplayBackend;
 const void* DcnCaps;
 ULONG GpuCounterFreqKhz;
 BC250_CLOCK_TSC_DESC ClockTsc;
 ULONGLONG VramTopReserved;
 void* PhoenixCaps;
 LONG PostDisplayStopStatus;
 volatile LONG StartVisibilityPending;
 volatile LONG CommitBlankPending;
 int ModeActive,SourceVisible,CommitSeen,PresentSeen,FullWddm;
 int ConnectorInitialized,ConnectorDrained,ConnectorBufferFreed,ConnectorDestroyed;
 MOCK_DISPLAY_LIFECYCLE DisplayLifecycle;
} BC250_DEVICE;
#define CHECK(x) do { InterlockedIncrement(&checks); if(!(x)){InterlockedIncrement(&failures);printf("FAIL CHECK %u\n",(unsigned)__LINE__);fflush(stdout);ExitProcess(1);} } while(0)
static void touch(void) { InterlockedIncrement(&touches); }
/* Device-identity validation is exercised by driver-state, not the owner mock. Its answer is set here so that the
   AddDevice record of a refused validation can be checked. */
static NTSTATUS validateStatus;
static LONG validateCalls;
static NTSTATUS DriverStateValidateDevice(PDEVICE_OBJECT device) { (void)device; InterlockedIncrement(&validateCalls); return validateStatus; }
/* device_admission.c has its own test (device_admission_test.c). Here its answer decides what AddDevice does next. */
static BC250_DEVICE_PROFILE admittedRow = {0};
static NTSTATUS admitStatus;
static LONG admitCalls;
static NTSTATUS DeviceAdmit(PDEVICE_OBJECT device, const BC250_DEVICE_PROFILE** row, PCWSTR* refusal)
{
 CHECK(device!=NULL); InterlockedIncrement(&admitCalls);
 *row=admitStatus?NULL:&admittedRow; *refusal=admitStatus?L"DeviceRow":NULL; return admitStatus;
}
/* guard.c: the AddDevice record that DxgkDdiCollectDiagnosticInfo reads. It changes no device state, so it does not
   touch: a refused AddDevice still touches nothing. */
static void* addPdo; static const wchar_t* addStep; static LONG addStatus, addRecords;
static void* releasedStartRecordPdo; static LONG releasedStartRecordCalls;
static void GuardRecordAddDevice(void* pdo, const wchar_t* step, LONG status)
{ addPdo=pdo; addStep=step; addStatus=status; InterlockedIncrement(&addRecords); }
static void GuardReleaseStartRecord(void* pdo)
{ CHECK(AdapterOwnerIs(pdo)); releasedStartRecordPdo=pdo; InterlockedIncrement(&releasedStartRecordCalls); }
static int AddRecordIs(void* pdo, const wchar_t* step, LONG status, LONG records)
{ return addRecords==records && addPdo==pdo && addStatus==status && (step ? addStep && !wcscmp(addStep,step) : !addStep); }
static void KeInitializeMutex(int* mutex,int level) { CHECK(!*mutex && !level);*mutex=1;touch(); }
static void* allocate(size_t bytes) { InterlockedIncrement(&allocations); return failAllocation ? NULL : calloc(1,bytes); }
static void release(void* value) { InterlockedIncrement(&frees); free(value); }
#define ExAllocatePool2(flags,bytes,tag) allocate(bytes)
#define ExFreePoolWithTag(value,tag) release(value)
#define GuardStage(...) touch()
#define BoardMemoryInitialize(...) touch()
#define BoardMemoryIdentityClear(...) touch()
#define StartHealthInitialize(...) touch()
#define CuModeInitialize(...) touch()
#define DpmInitialize(...) touch()
#define SmuMetricsInitialize(...) touch()
#define CpuInitialize(...) touch()
#define InteropInitialize(...) touch()
#define SmuOwnerInitialize(...) touch()
#define HwmonInitialize(...) touch()
#define FanInitialize(...) touch()
#define DpAudioInitialize(...) touch()
#define ModesetInitialize(...) touch()
#define ConnectionChangeInitialize(...) touch()
#define ExInitializeFastMutex(m) do { *(m) = 0; touch(); } while (0)
static void ExAcquireFastMutex(int* m) { CHECK(*m == 0); *m = 1; touch(); }
static void ExReleaseFastMutex(int* m) { CHECK(*m == 1); *m = 0; touch(); }
#define ExInitializePushLock(...) touch()
#define KeInitializeSpinLock(...) touch()
#define KeInitializeEvent(...) touch()
#define BoardMemoryStop(...) touch()
#define BoardProviderUnbind(...) touch()
#define HangDetectorStop(...) touch()
#define CpuStop(...) touch()
#define DpmStop(...) touch()
#define SmuMetricsStop(...) touch()
#define FanStop(...) touch()
#define StartHealthRemove(...) touch()
#define InteropRemove(...) touch()
#define PagingJournalDetachAdapter(...) touch()
#define DisplayUnmapFramebuffer(...) touch()
#define IhRemove(...) touch()
#define GuardLog(...) touch()
#define StartHealthClose(...) touch()
#define GuardLogKeepEpisode(...) touch()
#define HwmonStop(...) touch()
#define DpAudioStop(...) touch()
#define HdmiLinkStop(...) touch()
#define HdmiLinkRelease(...) (touch(),STATUS_SUCCESS)
#define SmuOwnerStop(...) touch()
#define WddmStop(...) touch()
#define InteropStop(...) touch()
#define DcnStop(...) (touch(),STATUS_SUCCESS)
#define IhStop(...) touch()
#define GfxPrepareStop(...) touch()
#define PspStop(...) touch()
#define GartPrepareStop(...) touch()
static void gfx_stop(BC250_DEVICE* device) {
 touch(); ++stopCalls; if(retained) device->GpuStopUnconfirmed=1;
 if(enteredGate) { SetEvent(enteredGate); CHECK(WaitForSingleObject(releaseGate,5000)==WAIT_OBJECT_0); }
}
#define GfxStop(device) gfx_stop(device)
#define GartStop(...) touch()
#define GfxTraceRlcState(...) touch()
#define VramStop(...) touch()
#define IommuAdapterStop(...) touch()
static void MmioStop(BC250_DEVICE* device) {
 CHECK(device->ConnectorDrained && device->ConnectorBufferFreed); touch();
}
static void ConnectorInitialize(BC250_DEVICE* device) {
 CHECK(!device->ConnectorInitialized && device->PhysicalDeviceObject && device->StopDone);
 device->ConnectorInitialized=1; touch();
}
/* opm.c and query_interface.c (BD-410): the locks of a new device, after the admission like the connector's. */
static void OpmInitialize(BC250_DEVICE* device) { CHECK(device->PhysicalDeviceObject); touch(); }
static void QueryInterfaceInitialize(BC250_DEVICE* device) { CHECK(device->PhysicalDeviceObject); touch(); }
static NTSTATUS ConnectorStop(BC250_DEVICE* device) {
 CHECK(device->ConnectorInitialized && !device->ConnectorDestroyed);
 CHECK(!device->StartVisibilityPending);
 device->ConnectorDrained=1; touch(); return connectorStopResult;
}
/* dcn_cursor.c: the hardware pointer goes off at the stop; the call does nothing a second time. */
#define DcnCursorStop(...) touch()
static void ConnectorBufferRelease(BC250_DEVICE* device) {
 CHECK(device->ConnectorDrained && !device->ConnectorDestroyed);
 device->ConnectorBufferFreed=1; touch();
}
static void ConnectorDestroy(BC250_DEVICE* device) {
 CHECK(device->ConnectorInitialized && device->StopDone && !device->ConnectorDestroyed);
 CHECK(AdapterOwnerIs(device->PhysicalDeviceObject));
 device->ConnectorDestroyed=1; touch();
}
#define GuardReleaseStart(...) touch()
/* guard.c: the volatile mark of an unconfirmed stop, which outlives the image (a reload in the same boot). */
static void GuardMarkStopUnconfirmed(void) { CHECK(retained); InterlockedIncrement(&bootMarks); }
#define GuardRecordStopBegin(...) touch()
#define GuardRecordStopDone(...) touch()
#define GuardLogKeep(...) touch()
NTSTATUS Bc250StopDevice(const PVOID context);
/* ACTUAL_OWNER */
/* ACTUAL_PNP */
static DWORD WINAPI remove_thread(void* context) { return (DWORD)Bc250RemoveDevice(context); }
typedef struct { void* pdo; void* context; LONG status; HANDLE start; } RACER;
static DWORD WINAPI add_thread(void* context) {
 RACER* r=context; CHECK(WaitForSingleObject(r->start,5000)==WAIT_OBJECT_0);
 r->status=Bc250AddDevice(r->pdo,&r->context); return 0;
}
int main(void) {
 int pdoA,pdoB; void* a=NULL; void* b=(void*)1; BC250_DEVICE unknown={0}; LONG before; unsigned i;
 HANDLE threads[2], start; RACER racers[2];
 // A function that the device table does not admit: no state read, no owner claim, no allocation, no call into any
 // block, and so nothing to undo. The next device object of the image is not affected.
 admitStatus=STATUS_NOT_SUPPORTED; a=(void*)1; CHECK(Bc250AddDevice(&pdoB,&a)==STATUS_NOT_SUPPORTED);
 CHECK(!a && !touches && !allocations && !frees && !validateCalls && admitCalls==1 && !AdapterOwnerIs(&pdoB));
 CHECK(AddRecordIs(&pdoB,L"DeviceRow",STATUS_NOT_SUPPORTED,1)); addRecords=0; admitStatus=STATUS_SUCCESS;
 failAllocation=1; CHECK(Bc250AddDevice(&pdoA,&a)==STATUS_INSUFFICIENT_RESOURCES); CHECK(!a && !touches);
 CHECK(AddRecordIs(&pdoA,L"ExAllocatePool2",STATUS_INSUFFICIENT_RESOURCES,1));
 validateStatus=STATUS_DEVICE_NOT_READY; CHECK(Bc250AddDevice(&pdoA,&a)==STATUS_DEVICE_NOT_READY); CHECK(!a && !touches);
 CHECK(!AdapterOwnerIs(&pdoA));
 CHECK(AddRecordIs(&pdoA,L"DriverStateValidateDevice",STATUS_DEVICE_NOT_READY,2)); validateStatus=STATUS_SUCCESS;
 failAllocation=0; CHECK(Bc250AddDevice(&pdoA,&a)==0); before=touches;
 CHECK(AddRecordIs(&pdoA,NULL,STATUS_SUCCESS,3));
 CHECK(((BC250_DEVICE*)a)->Profile==&admittedRow);      // before StartDevice: Windows asks some questions that early
 CHECK(((BC250_DEVICE*)a)->IhQuiet && ((BC250_DEVICE*)a)->GfxStopQuiet &&
       ((BC250_DEVICE*)a)->PspStopQuiet && ((BC250_DEVICE*)a)->GartStopQuiet &&
       !((BC250_DEVICE*)a)->GfxStopPrepared && !((BC250_DEVICE*)a)->GartStopPrepared);
 { LONG beforeValidate=validateCalls;
   CHECK(Bc250AddDevice(&pdoB,&b)==STATUS_DEVICE_BUSY); CHECK(!b && touches==before && validateCalls==beforeValidate); }
 CHECK(AddRecordIs(&pdoB,L"AdapterOwnerClaim",STATUS_DEVICE_BUSY,4));
 unknown.PhysicalDeviceObject=&pdoB;unknown.StartVisibilityPending=1;
 CHECK(Bc250StopDevice(&unknown)==0); CHECK(touches==before); CHECK(Bc250RemoveDevice(&unknown)==0); CHECK(touches==before);
 CHECK(unknown.StartVisibilityPending==1);
 // Simulate a failed start after partial initialization: real Stop and Remove unwind it.
 ((BC250_DEVICE*)a)->StopDone=FALSE; ((BC250_DEVICE*)a)->Started=FALSE;
 ((BC250_DEVICE*)a)->StartVisibilityPending=1;
 CHECK(Bc250StopDevice(a)==0); CHECK(AdapterOwnerIs(&pdoA)); before=touches;
 CHECK(Bc250AddDevice(&pdoB,&b)==STATUS_DEVICE_BUSY); CHECK(touches==before);
 // Same context restarts; retained power does not release ownership.
 ((BC250_DEVICE*)a)->StopDone=FALSE; ((BC250_DEVICE*)a)->Started=TRUE;
 ((BC250_DEVICE*)a)->StartVisibilityPending=1;
 CHECK(AdapterOwnerIs(&pdoA)); CHECK(Bc250StopDevice(a)==0); CHECK(Bc250RemoveDevice(a)==0);
 CHECK(!AdapterOwnerIs(&pdoA));
 // Add followed directly by Remove must not attempt hardware teardown.
 before=stopCalls; CHECK(Bc250AddDevice(&pdoB,&b)==0);CHECK(Bc250RemoveDevice(b)==0);CHECK(stopCalls==before);
 // Disarm failure is retained in the handoff status; ordinary Stop still drains.
 CHECK(Bc250AddDevice(&pdoB,&b)==0);
 ((BC250_DEVICE*)b)->StopDone=FALSE;connectorStopResult=STATUS_DEVICE_DATA_ERROR;
 CHECK(Bc250StopDevice(b)==STATUS_SUCCESS);
 CHECK(((BC250_DEVICE*)b)->PostDisplayStopStatus==STATUS_DEVICE_DATA_ERROR);
 CHECK(((BC250_DEVICE*)b)->StopDone && ((BC250_DEVICE*)b)->ConnectorBufferFreed);
 CHECK(AdapterOwnerIs(&pdoB));connectorStopResult=STATUS_SUCCESS;
 CHECK(Bc250RemoveDevice(b)==0);
 // DmaRemappingCapable latches in Bc250AddDevice and persists across Bc250StopDevice while DmaRemappingActive clears.
 admittedRow.DmaRemappingCapable=1u;
 CHECK(Bc250AddDevice(&pdoB,&b)==0);
 CHECK(((BC250_DEVICE*)b)->DmaRemappingCapable==TRUE && ((BC250_DEVICE*)b)->DmaRemappingActive==FALSE);
 ((BC250_DEVICE*)b)->StopDone=FALSE; ((BC250_DEVICE*)b)->DmaRemappingActive=TRUE;
 ((BC250_DEVICE*)b)->GpuCounterFreqKhz=99810u;
 ((BC250_DEVICE*)b)->ClockTsc.FrequencyHz=99810000ull; ((BC250_DEVICE*)b)->ClockTsc.UpperByteOffset=0x5A8B4ul;
 ((BC250_DEVICE*)b)->ClockTsc.LowerByteOffset=0x5A8B8ul; ((BC250_DEVICE*)b)->ClockTsc.MmioValid=1u;
 ((BC250_DEVICE*)b)->VramTopReserved=64ull<<20;
 CHECK(Bc250StopDevice(b)==STATUS_SUCCESS);
 CHECK(((BC250_DEVICE*)b)->DmaRemappingActive==FALSE && ((BC250_DEVICE*)b)->DmaRemappingCapable==TRUE);
 CHECK(((BC250_DEVICE*)b)->GpuCounterFreqKhz==0 && ((BC250_DEVICE*)b)->ClockTsc.FrequencyHz==0 &&
       ((BC250_DEVICE*)b)->ClockTsc.UpperByteOffset==0 && ((BC250_DEVICE*)b)->ClockTsc.LowerByteOffset==0 &&
       ((BC250_DEVICE*)b)->ClockTsc.MmioValid==0 && ((BC250_DEVICE*)b)->VramTopReserved==0);
 CHECK(Bc250RemoveDevice(b)==0);
 admittedRow.DmaRemappingCapable=0u;
 // Concurrent AddDevice: exactly one can initialize global state.
 start=CreateEventW(NULL,TRUE,FALSE,NULL); CHECK(start!=NULL);
 memset(racers,0,sizeof(racers)); racers[0].pdo=&pdoA;racers[1].pdo=&pdoB;
 for(i=0;i<2;++i){racers[i].start=start;threads[i]=CreateThread(NULL,0,add_thread,&racers[i],0,NULL);CHECK(threads[i]!=NULL);}
 SetEvent(start); CHECK(WaitForMultipleObjects(2,threads,TRUE,5000)==WAIT_OBJECT_0);
 CHECK((racers[0].status==0)+(racers[1].status==0)==1);
 for(i=0;i<2;++i){CloseHandle(threads[i]);if(racers[i].status==0) a=racers[i].context;}
 CloseHandle(start);
 // Pause actual Remove inside actual Stop: no handoff before teardown completes.
 ((BC250_DEVICE*)a)->StopDone=FALSE;
 enteredGate=CreateEventW(NULL,TRUE,FALSE,NULL);releaseGate=CreateEventW(NULL,TRUE,FALSE,NULL);
 threads[0]=CreateThread(NULL,0,remove_thread,a,0,NULL);CHECK(threads[0]!=NULL);
 CHECK(WaitForSingleObject(enteredGate,5000)==WAIT_OBJECT_0);before=touches;
 CHECK(Bc250AddDevice(&pdoA,&b)==STATUS_DEVICE_BUSY); CHECK(touches==before);
 SetEvent(releaseGate);CHECK(WaitForSingleObject(threads[0],5000)==WAIT_OBJECT_0);
 CloseHandle(threads[0]);CloseHandle(enteredGate);CloseHandle(releaseGate);enteredGate=NULL;releaseGate=NULL;
 // Multi-adapter table unlocked in host test (real hardware defaults to limit 1 until hardware gates pass).
 CHECK(AdapterOwnerGetLimit()==1u && AdapterOwnerCount()==0u);
 CHECK(AdapterOwnerSetLimit(0u)==1u && AdapterOwnerGetLimit()==1u);
 CHECK(AdapterOwnerSetLimit(99u)==1u && AdapterOwnerGetLimit()==BC250_ADAPTER_OWNER_SLOTS);
 {
  int pdoMulti[BC250_ADAPTER_OWNER_SLOTS + 1];
  void* ctxMulti[BC250_ADAPTER_OWNER_SLOTS + 1];
  void* dupCtx=(void*)1;
  LONG multiAllocs=allocations, multiFrees=frees;
  HANDLE multiThreads[3]; RACER multiRacers[3]; HANDLE multiStart;
  memset(ctxMulti,0,sizeof(ctxMulti));
  // 2-adapter mode: pdoA and pdoB both admit cleanly, duplicate pdoA and 3rd pdoC are refused.
  CHECK(AdapterOwnerSetLimit(2u)==BC250_ADAPTER_OWNER_SLOTS && AdapterOwnerGetLimit()==2u);
  CHECK(Bc250AddDevice(&pdoMulti[0],&ctxMulti[0])==0);
  CHECK(Bc250AddDevice(&pdoMulti[1],&ctxMulti[1])==0);
  CHECK(AdapterOwnerCount()==2u && AdapterOwnerIs(&pdoMulti[0]) && AdapterOwnerIs(&pdoMulti[1]));
  before=touches;
  CHECK(Bc250AddDevice(&pdoMulti[0],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx && touches==before);
  dupCtx=(void*)1;
  CHECK(Bc250AddDevice(&pdoMulti[2],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx && touches==before);
  // Removing adapter 0 frees one slot and releases its StartRecord mirror while adapter 1 remains owned.
  {
   LONG beforeRel = releasedStartRecordCalls;
   CHECK(Bc250RemoveDevice(ctxMulti[0])==0);
   CHECK(releasedStartRecordCalls==beforeRel+1 && releasedStartRecordPdo==&pdoMulti[0]);
  }
  CHECK(AdapterOwnerCount()==1u && !AdapterOwnerIs(&pdoMulti[0]) && AdapterOwnerIs(&pdoMulti[1]));
  CHECK(Bc250AddDevice(&pdoMulti[2],&ctxMulti[2])==0);
  CHECK(AdapterOwnerCount()==2u && AdapterOwnerIs(&pdoMulti[1]) && AdapterOwnerIs(&pdoMulti[2]));
  CHECK(Bc250RemoveDevice(ctxMulti[1])==0 && Bc250RemoveDevice(ctxMulti[2])==0);
  CHECK(AdapterOwnerCount()==0u);
  // Concurrent 3-way AddDevice at limit 2 admits strictly 2 and refuses 1.
  multiStart=CreateEventW(NULL,TRUE,FALSE,NULL); CHECK(multiStart!=NULL);
  memset(multiRacers,0,sizeof(multiRacers));
  for(i=0;i<3;++i){
   multiRacers[i].pdo=&pdoMulti[i]; multiRacers[i].start=multiStart;
   multiThreads[i]=CreateThread(NULL,0,add_thread,&multiRacers[i],0,NULL); CHECK(multiThreads[i]!=NULL);
  }
  SetEvent(multiStart); CHECK(WaitForMultipleObjects(3,multiThreads,TRUE,5000)==WAIT_OBJECT_0);
  CHECK((multiRacers[0].status==0)+(multiRacers[1].status==0)+(multiRacers[2].status==0)==2);
  for(i=0;i<3;++i){
   CloseHandle(multiThreads[i]);
   if(multiRacers[i].status==0){ CHECK(Bc250RemoveDevice(multiRacers[i].context)==0); }
  }
  CloseHandle(multiStart);
  CHECK(AdapterOwnerCount()==0u);
  // Full 8-slot capacity: 8 distinct PDOs claim, duplicate and 9th refuse, all 8 release cleanly.
  CHECK(AdapterOwnerSetLimit(BC250_ADAPTER_OWNER_SLOTS)==2u);
  for(i=0;i<BC250_ADAPTER_OWNER_SLOTS;++i){
   CHECK(Bc250AddDevice(&pdoMulti[i],&ctxMulti[i])==0);
   CHECK(AdapterOwnerIs(&pdoMulti[i]) && AdapterOwnerCount()==i+1u);
  }
  dupCtx=(void*)1;
  CHECK(Bc250AddDevice(&pdoMulti[3],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx);
  dupCtx=(void*)1;
  CHECK(Bc250AddDevice(&pdoMulti[BC250_ADAPTER_OWNER_SLOTS],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx);
  for(i=0;i<BC250_ADAPTER_OWNER_SLOTS;++i){ CHECK(Bc250RemoveDevice(ctxMulti[i])==0); }
  CHECK(AdapterOwnerCount()==0u);
  // Duplicate PDO is refused even when free slots remain (limit 8, only 1 claimed).
  CHECK(Bc250AddDevice(&pdoMulti[0],&ctxMulti[0])==0);
  dupCtx=(void*)1;
  CHECK(Bc250AddDevice(&pdoMulti[0],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx && AdapterOwnerCount()==1u);
  CHECK(Bc250RemoveDevice(ctxMulti[0])==0 && AdapterOwnerCount()==0u);
  // Direct NULL / unknown-PDO release safety (never poisons) and same-PDO concurrent claim race at limit 2.
  CHECK(AdapterOwnerClaim(NULL)==0 && AdapterOwnerIs(NULL)==0);
  AdapterOwnerRelease(NULL,1);
  AdapterOwnerRelease(&pdoMulti[0],1);
  CHECK(AdapterOwnerSetLimit(2u)==BC250_ADAPTER_OWNER_SLOTS);
  multiStart=CreateEventW(NULL,TRUE,FALSE,NULL); CHECK(multiStart!=NULL);
  memset(multiRacers,0,sizeof(multiRacers));
  for(i=0;i<2;++i){
   multiRacers[i].pdo=&pdoMulti[0]; multiRacers[i].start=multiStart;
   multiThreads[i]=CreateThread(NULL,0,add_thread,&multiRacers[i],0,NULL); CHECK(multiThreads[i]!=NULL);
  }
  SetEvent(multiStart); CHECK(WaitForMultipleObjects(2,multiThreads,TRUE,5000)==WAIT_OBJECT_0);
  CHECK((multiRacers[0].status==0)+(multiRacers[1].status==0)==1);
  CHECK(AdapterOwnerCount()==1u);
  for(i=0;i<2;++i){
   CloseHandle(multiThreads[i]);
   if(multiRacers[i].status==0){ CHECK(Bc250RemoveDevice(multiRacers[i].context)==0); }
  }
  CloseHandle(multiStart);
  // Already-released PDO passed to AdapterOwnerRelease(uncertain=1) must not poison future claims.
  AdapterOwnerRelease(&pdoMulti[0],1);
  // Lowering limit from 2 to 1 while 2 PDOs are live keeps both owned, refuses a 3rd, and releases cleanly.
  CHECK(Bc250AddDevice(&pdoMulti[0],&ctxMulti[0])==0);
  CHECK(Bc250AddDevice(&pdoMulti[1],&ctxMulti[1])==0);
  CHECK(AdapterOwnerSetLimit(1u)==2u && AdapterOwnerCount()==2u);
  CHECK(AdapterOwnerIs(&pdoMulti[0]) && AdapterOwnerIs(&pdoMulti[1]));
  dupCtx=(void*)1;
  CHECK(Bc250AddDevice(&pdoMulti[2],&dupCtx)==STATUS_DEVICE_BUSY && !dupCtx);
  CHECK(Bc250RemoveDevice(ctxMulti[0])==0 && Bc250RemoveDevice(ctxMulti[1])==0 && AdapterOwnerCount()==0u);
  CHECK((allocations - multiAllocs) == (frees - multiFrees));
 }
 // Unconfirmed hardware retirement poisons all new admission while letting an already-owned sibling finish teardown.
 CHECK(AdapterOwnerSetLimit(2u)==1u);
 { LONG pAllocs=allocations, pFrees=frees;
 CHECK(Bc250AddDevice(&pdoA,&a)==0);
 CHECK(Bc250AddDevice(&pdoB,&b)==0);
 CHECK(AdapterOwnerCount()==2u);
 ((BC250_DEVICE*)a)->StopDone=FALSE;retained=1;
 CHECK(bootMarks==0);
 CHECK(Bc250RemoveDevice(a)==0);before=touches;
 CHECK(bootMarks==1);       // the mark that a reloaded image's start reads (GuardStopUnconfirmedThisBoot)
 CHECK(!AdapterOwnerIs(&pdoA) && AdapterOwnerIs(&pdoB) && AdapterOwnerCount()==1u);
 { int pdoC; void* c=(void*)1;
   CHECK(Bc250AddDevice(&pdoC,&c)==STATUS_DEVICE_BUSY);CHECK(!c && touches==before);
   c=(void*)1;
   CHECK(Bc250AddDevice(&pdoA,&c)==STATUS_DEVICE_BUSY);CHECK(!c && touches==before);
 }
 // Sibling pdoB is still owned and tears down cleanly; afterward even pdoB cannot re-claim.
 retained=0;
 CHECK(Bc250StopDevice(b)==0 && Bc250RemoveDevice(b)==0);
 CHECK(!AdapterOwnerIs(&pdoB) && AdapterOwnerCount()==0u);
 before=touches;
 CHECK(Bc250AddDevice(&pdoB,&b)==STATUS_DEVICE_BUSY);CHECK(!b && touches==before);
 CHECK(AdapterOwnerSetLimit(1u)==2u);
 CHECK((allocations - pAllocs) == (frees - pFrees));
 }
 printf("%ld checks, %ld failures\n",checks,failures);return failures?1:0;
}
