/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual worker orchestration with OS adapters replaced in memory. No registry,
// service, device, file ACL, GPU or SYSTEM process is touched by this executable.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "windows_migration.h"
#include "windows_handoff.h"
#include "installer_rollback.h"
#include "catalog_history.generated.h"
extern DWORD AmdgpuInstallerTestExecute(DWORD,WCHAR**);
extern DWORD AmdgpuInstallerTestSettings(PCWSTR,DWORD*);
static BYTE saved[AMDGPU_TRANSFER_MAX_BYTES],removed[AMDGPU_TRANSFER_MAX_BYTES];
static UINT saved_bytes,removed_bytes,origin,failure,freeze,stop,publish,archives,captured,checks,strict_opens,source_opens;
static DWORD board_error,pending_error,remove_error,origin_error,device_error,removal_moves,removal_keeps,removal_own;static BOOL current_package;
static int failed;
// BD-298: the writer lock depth, the owner of the store freeze (the first byte of its transaction, 0 for none), and the
// pending.bin that the abandon step moved aside.
static UINT lock_depth,frozen_by,thawed,pending_damaged,retired_pending_bytes,unfinished_store;static DWORD thaw_error;
static BOOL fresh_unstarted,unbound_device;static DWORD fresh_unstarted_error,source_version_error,legacy_source_version_error;
static UINT source_version_reads,legacy_source_version_reads;
static char state_source_version[32],legacy_source_version[32];
static BYTE retired_pending[AMDGPU_TRANSFER_MAX_BYTES];
// The archive-<transaction>.bin of the last uninstall, and the number of reads of it.
static BYTE own_archive[AMDGPU_TRANSFER_MAX_BYTES];static UINT own_archive_bytes,archive_reads;
ULONG AmdgpuInstallerTestBoot=91;
static BYTE rollback[AMDGPU_ROLLBACK_MAX],completed[AMDGPU_ROLLBACK_MAX],active_rollback[AMDGPU_ROLLBACK_MAX];
static DWORD rb_bytes,complete_bytes,active_bytes,restores,retired,enabled,source_removed,target_error,restore_error,retire_error,complete_error;
#define CHECK(x) do{checks++;if(!(x)){printf("FAIL %u line %u: %s\n",checks,__LINE__,#x);failed++;}}while(0)
static void Reset(UINT source)
{
    saved_bytes=removed_bytes=failure=freeze=stop=publish=archives=captured=strict_opens=source_opens=0;
    board_error=pending_error=remove_error=origin_error=device_error=removal_moves=removal_keeps=removal_own=0;origin=source;current_package=FALSE;
    rb_bytes=complete_bytes=active_bytes=restores=retired=enabled=source_removed=target_error=restore_error=retire_error=complete_error=0;
    lock_depth=frozen_by=thawed=pending_damaged=retired_pending_bytes=unfinished_store=own_archive_bytes=archive_reads=0;thaw_error=0;
    fresh_unstarted=FALSE;fresh_unstarted_error=0;unbound_device=FALSE;
    source_version_error=legacy_source_version_error=0;source_version_reads=legacy_source_version_reads=0;
    ZeroMemory(state_source_version,sizeof(state_source_version));strcpy_s(state_source_version,32,"0.7.216.115");
    ZeroMemory(legacy_source_version,sizeof(legacy_source_version));strcpy_s(legacy_source_version,32,"0.7.216.116");
    AmdgpuInstallerTestBoot=91;
}
static DWORD RunAs(PCWSTR op,PCWSTR transaction,PCWSTR product)
{
    WCHAR *args[]={L"test",(WCHAR*)op,(WCHAR*)transaction,(WCHAR*)product,L"PCI\\VEN_1002&DEV_13FE\\FIXTURE"};
    return AmdgpuInstallerTestExecute(5,args);
}
static DWORD Roll(PCWSTR op)
{
    WCHAR *args[]={L"test",(WCHAR*)op,L"01010101010101010101010101010101",L"0.7.216.102",L"PCI\\VEN_1002&DEV_13FE\\FIXTURE",
        L"1111111111111111111111111111111111111111111111111111111111111111",
        L"2222222222222222222222222222222222222222222222222222222222222222",
        L"3333333333333333333333333333333333333333333333333333333333333333"};
    return AmdgpuInstallerTestExecute(8,args);
}
static DWORD Run(PCWSTR op,PCWSTR transaction)
{
    WCHAR *args[]={L"test",(WCHAR*)op,(WCHAR*)transaction,L"0.7.216.102",L"PCI\\VEN_1002&DEV_13FE\\FIXTURE"};
    return AmdgpuInstallerTestExecute(5,args);
}
DWORD AmdgpuInstallerTestDevice(PCWSTR id,AMDGPU_TRANSFER_HEADER *h,BOOL stopped)
{
    (void)id;memset(h->device_hash,7,32);
    if(unbound_device) {
        ZeroMemory(h->source_version,sizeof(h->source_version));
        h->source_schema=0;
        if(stopped)return ERROR_SERVICE_NOT_ACTIVE;
        return device_error;
    }
    strcpy_s(h->source_version,32,"0.7.216.100");
    if(current_package)h->source_schema=AmdgpuStateSchema();
    if(stopped)stop++;return device_error;
}
DWORD AmdgpuInstallerTestOrigin(UINT *out){*out=origin;return origin_error;}
DWORD AmdgpuInstallerTestFreshUnstarted(BOOL *out){*out=fresh_unstarted;return fresh_unstarted_error;}
DWORD AmdgpuInstallerTestLegacySourceVersion(char out[32])
{
    legacy_source_version_reads++;ZeroMemory(out,32);
    if(legacy_source_version_error)return legacy_source_version_error;
    strcpy_s(out,32,legacy_source_version);return 0;
}
DWORD AmdgpuInstallerTestQuiescent(PCWSTR id){(void)id;return stop && !enabled?0:ERROR_BUSY;}
DWORD AmdgpuInstallerTestSource(PCWSTR id,AMDGPU_ROLLBACK *r,BOOL remove)
{(void)id;if(remove){CHECK(stop && active_bytes && !enabled);source_removed++;return 0;}
 wcscpy_s(r->source_inf,32,L"oem17.inf");memset(r->source_inf_hash,4,32);return 0;}
DWORD AmdgpuInstallerTestTarget(PCWSTR id,const AMDGPU_ROLLBACK *r,BOOL mode)
{(void)id;(void)r;if(target_error)return target_error;if(!stop || (enabled && mode<2) || (mode==4 && !enabled))return ERROR_BUSY;
 if(mode==3){CHECK(complete_bytes && retired);enabled++;}return 0;}
static UINT OpenState(AMDGPU_WINDOWS_STATE **out,DWORD *error)
{*error=failure==1?ERROR_ACCESS_DENIED:0;*out=(AMDGPU_WINDOWS_STATE*)1;return *error?AMDGPU_STATE_ACCESS:0;}
UINT AmdgpuWindowsStateOpen(AMDGPU_WINDOWS_STATE **out,UINT writable,DWORD *error)
{(void)writable;strict_opens++;return OpenState(out,error);}
// The installed generation may belong to an earlier catalog: the settings snapshot and prepare open it as a
// migration source; the rollback verbs (the same package, the same catalog) open it strictly.
UINT AmdgpuWindowsStateOpenSource(AMDGPU_WINDOWS_STATE **out,UINT writable,DWORD *error)
{(void)writable;source_opens++;return OpenState(out,error);}
void AmdgpuWindowsStateClose(AMDGPU_WINDOWS_STATE *s){(void)s;}
UINT AmdgpuWindowsStateIdentity(AMDGPU_WINDOWS_STATE *s,BYTE generation[16],DWORD *error)
{(void)s;memset(generation,2,16);*error=failure==2?ERROR_REVISION_MISMATCH:0;return *error?AMDGPU_STATE_SCHEMA:0;}
UINT AmdgpuWindowsStateSourceVersion(AMDGPU_WINDOWS_STATE *s,char version[32],DWORD *error)
{
    (void)s;source_version_reads++;ZeroMemory(version,32);
    *error=source_version_error;
    if(*error)return *error==ERROR_ACCESS_DENIED?AMDGPU_STATE_ACCESS:AMDGPU_STATE_SCHEMA;
    strcpy_s(version,32,state_source_version);return AMDGPU_STATE_OK;
}
UINT AmdgpuWindowsStateFreeze(AMDGPU_WINDOWS_STATE *s,const BYTE tx[16],DWORD *error)
{(void)s;freeze++;*error=failure==3?ERROR_WRITE_FAULT:0;if(!*error && !frozen_by)frozen_by=tx[0];return *error?AMDGPU_STATE_IO:0;}
UINT AmdgpuWindowsStateFreezeOwner(AMDGPU_WINDOWS_STATE *s,const BYTE tx[16],DWORD *error)
{(void)s;CHECK(lock_depth==1);*error=0;return !frozen_by?AMDGPU_STATE_INCOMPLETE:frozen_by==tx[0]?0:AMDGPU_STATE_SCHEMA;}
// The freeze is released only after the handoff moved aside: the KMD never finds a handoff without its freeze.
UINT AmdgpuWindowsStateCancelFreeze(AMDGPU_WINDOWS_STATE *s,const BYTE tx[16],DWORD *error)
{
    (void)s;CHECK(lock_depth==1 && !saved_bytes);*error=thaw_error;if(*error)return AMDGPU_STATE_IO;
    if(frozen_by!=tx[0])return frozen_by?AMDGPU_STATE_SCHEMA:AMDGPU_STATE_INCOMPLETE;frozen_by=0;thawed++;return 0;
}
// A store whose first transaction did not finish (StateV2 with no Active): the worker reads the legacy state.
UINT AmdgpuWindowsStateUnfinished(UINT *out,DWORD *error)
{*error=0;*out=unfinished_store;return 0;}
// The device identity of the Device fixture. The abandon step computes it without the device.
unsigned int AmdgpuStateDeviceIdentity(const unsigned short *id,unsigned int characters,unsigned char hash[32])
{(void)id;if(!characters)return AMDGPU_STATE_INVALID_ARGUMENT;memset(hash,7,32);return 0;}
DWORD AmdgpuStateWriterLock(HANDLE *lock){lock_depth++;*lock=(HANDLE)1;return 0;}
void AmdgpuStateWriterUnlock(HANDLE lock){if(lock)lock_depth--;}
UINT AmdgpuWindowsStateRetire(AMDGPU_WINDOWS_STATE *s,const BYTE tx[16],DWORD *error)
{(void)s;(void)tx;CHECK(restores && !enabled);*error=retire_error;if(*error)return AMDGPU_STATE_IO;retired++;origin=AMDGPU_TRANSFER_LEGACY;return 0;}
// The installed generation holds the hang recovery record of an earlier 0x116 (docs/archive/design/hang-recovery.md):
// LastVerdict 2 and a pre-kill wave snapshot. Every transfer of an installed generation carries it.
static void HangWaves(BYTE out[64]){UINT i;for(i=0;i<64;i++)out[i]=(BYTE)(i*7+3);}
static UINT Fetch(void *context,UINT source,const AMDGPU_STATE_SPEC *spec,AMDGPU_STATE_VALUE *v,void *data,UINT capacity)
{
    DWORD one=1,verdict=2;(void)context;(void)source;
    if(origin!=AMDGPU_TRANSFER_FRESH && !strcmp(spec->name,"CpuTune") && !spec->path[0]) {
        memcpy(data,&one,4);v->type=4;v->bytes=4;return 0;
    }
    if(origin==AMDGPU_TRANSFER_CURRENT && !strcmp(spec->path,"HangRecovery") && !strcmp(spec->name,"LastVerdict")) {
        memcpy(data,&verdict,4);v->type=4;v->bytes=4;return 0;
    }
    if(origin==AMDGPU_TRANSFER_CURRENT && !strcmp(spec->path,"HangRecovery\\Waves") && !strcmp(spec->name,"Snapshot")) {
        if(capacity<64)return AMDGPU_STATE_BUFFER;HangWaves(data);v->type=3;v->bytes=64;return 0;
    }
    return AMDGPU_STATE_ABSENT;
}
static void HangRecordIn(const BYTE *buffer,UINT bytes)
{
    const AMDGPU_STATE_SPEC *want[2];AMDGPU_STATE_VALUE v;const void *data;BYTE waves[64];UINT i,k;
    want[0]=AmdgpuStateFind("HangRecovery","LastVerdict");want[1]=AmdgpuStateFind("HangRecovery\\Waves","Snapshot");
    CHECK(want[0] && want[1]);HangWaves(waves);
    for(k=0;k<2;k++) {
        for(i=0;i<AmdgpuStateCount();i++)if(AmdgpuStateAt(i)==want[k])break;
        CHECK(AmdgpuTransferFind(buffer,bytes,i,&v,&data)==AMDGPU_STATE_OK);
        if(k==0)CHECK(v.type==4 && v.bytes==4 && data && *(const DWORD*)data==2);
        else CHECK(v.type==3 && v.bytes==64 && data && !memcmp(data,waves,64));
    }
}
UINT AmdgpuWindowsLegacyComparisonValue(const AMDGPU_STATE_SPEC *spec,AMDGPU_STATE_VALUE *v,DWORD *data)
{
    v->os_error=failure==4?ERROR_ACCESS_DENIED:0;
    if(v->os_error)return AMDGPU_STATE_ACCESS;
    return Fetch(NULL,0,spec,v,data,4);
}
UINT AmdgpuWindowsStateQuery(AMDGPU_WINDOWS_STATE *s,const char *path,const char *name,UINT mode,
    AMDGPU_STATE_VALUE *v,void *data,UINT capacity)
{
    const AMDGPU_STATE_SPEC *spec=AmdgpuStateFind(path,name);
    (void)s;(void)capacity;CHECK(mode==(UINT)(spec->kind==AMDGPU_STATE_RECORD?AMDGPU_STATE_READ_RECORD:AMDGPU_STATE_QUERY_OVERRIDE));
    return AmdgpuWindowsLegacyComparisonValue(spec,v,(DWORD*)data);
}
UINT AmdgpuWindowsCaptureCurrent(AMDGPU_WINDOWS_STATE *s,const AMDGPU_TRANSFER_HEADER *h,
    void *buffer,UINT capacity,UINT *bytes,DWORD *error)
{
    (void)s;captured++;CHECK(freeze==1);*error=failure==4?ERROR_ACCESS_DENIED:0;
    return *error?AMDGPU_STATE_ACCESS:AmdgpuTransferCapture(h,Fetch,NULL,buffer,capacity,bytes);
}
UINT AmdgpuWindowsCaptureLegacy(const AMDGPU_TRANSFER_HEADER *h,void *buffer,UINT capacity,UINT *bytes,DWORD *error,DWORD *board)
{
    AMDGPU_TRANSFER_HEADER copy=*h;captured++;*error=failure==4?ERROR_ACCESS_DENIED:0;*board=board_error;
    copy.board_kind=board_error?AMDGPU_BOARD_UNPROVEN:AMDGPU_BOARD_FRESH;
    return *error?AMDGPU_STATE_ACCESS:AmdgpuTransferCapture(&copy,Fetch,NULL,buffer,capacity,bytes);
}
static DWORD Read(const BYTE *source,UINT size,DWORD error,void **out,DWORD *bytes)
{
    *out=NULL;*bytes=0;if(error)return error;if(!size)return ERROR_FILE_NOT_FOUND;
    *out=HeapAlloc(GetProcessHeap(),0,size);if(!*out)return ERROR_NOT_ENOUGH_MEMORY;
    memcpy(*out,source,size);*bytes=size;return 0;
}
DWORD AmdgpuWindowsReadHandoff(void **out,DWORD *bytes){return Read(saved,saved_bytes,pending_error,out,bytes);}
// remove_error ERROR_UNSUPPORTED_TYPE: the record of another catalog, whose bytes come with the error.
DWORD AmdgpuWindowsReadRemoval(void **out,DWORD *bytes,BOOL own)
{
    DWORD error;removal_own+=!!own;
    if(remove_error!=ERROR_UNSUPPORTED_TYPE)return Read(removed,removed_bytes,remove_error,out,bytes);
    error=Read(removed,removed_bytes,0,out,bytes);return error?error:ERROR_UNSUPPORTED_TYPE;
}
// The checksum of transfer.c (FNV-1a over the record, the checksum DWORD read as zero) after a change.
static void Reseal(BYTE *p,UINT bytes)
{
    AMDGPU_TRANSFER_HEADER h;UINT i,sum=2166136261u;
    for(i=0;i<bytes;i++){sum^=(i>=28 && i<32)?0:p[i];sum*=16777619u;}
    memcpy(&h,p,sizeof(h));h.checksum=sum;memcpy(p,&h,sizeof(h));
}
// A removal record as the uninstall of an earlier release writes it: the frame of transfer.c under the catalog of
// that release, one entry for each persistent value of that catalog, CpuTune 1 and HangRecovery LastVerdict 2.
static UINT EarlierRecord(const char *catalog,BYTE *p)
{
    const AMDGPU_STATE_HISTORY *s=NULL;AMDGPU_TRANSFER_HEADER h;UINT i,used=sizeof(h),count=0;
    for(i=0;i<AMDGPU_STATE_HISTORY_COUNT;i++)if(!memcmp(StateHistory[i].catalog,catalog,8))s=&StateHistory[i];
    if(!s)return 0;
    memset(&h,0,sizeof(h));h.magic=AMDGPU_TRANSFER_MAGIC;h.version=AMDGPU_TRANSFER_VERSION;h.origin=AMDGPU_TRANSFER_CURRENT;
    h.source_schema=AmdgpuStateSchema();memset(h.transaction,5,16);memset(h.source_generation,2,16);memset(h.device_hash,7,32);
    AmdgpuStateBootToken(80,h.source_boot);memcpy(h.catalog,s->catalog,64);
    strcpy_s(h.source_version,32,"0.7.216.105");strcpy_s(h.destination_version,32,"0.7.216.105");
    for(i=0;i<s->count;i++) {
        AMDGPU_TRANSFER_ENTRY e;DWORD value=0;
        if(s->names[i].kind==AMDGPU_STATE_VOLATILE)continue;
        if(!s->names[i].path[0] && !strcmp(s->names[i].name,"CpuTune"))value=1;
        if(!strcmp(s->names[i].path,"HangRecovery") && !strcmp(s->names[i].name,"LastVerdict"))value=2;
        memset(&e,0,sizeof(e));e.index=i;if(value){e.present=1;e.type=REG_DWORD;e.bytes=4;}
        memcpy(p+used,&e,sizeof(e));used+=sizeof(e);if(value){memcpy(p+used,&value,4);used+=4;}count++;
    }
    h.bytes=used;h.count=count;memcpy(p,&h,sizeof(h));Reseal(p,used);return used;
}
// The value of a current setting in a record of this catalog: 0 for an absent entry.
static DWORD ValueIn(const BYTE *buffer,UINT bytes,const char *path,const char *name)
{
    const AMDGPU_STATE_SPEC *spec=AmdgpuStateFind(path,name);AMDGPU_STATE_VALUE v;const void *data;UINT i;
    if(!spec)return ~0u;for(i=0;i<AmdgpuStateCount();i++)if(AmdgpuStateAt(i)==spec)break;
    if(AmdgpuTransferFind(buffer,bytes,i,&v,&data)!=AMDGPU_STATE_OK)return 0;
    return v.type==REG_DWORD && v.bytes==4?*(const DWORD*)data:~0u;
}
// The number of present entries in a record of this catalog.
static UINT Present(const BYTE *buffer,UINT bytes)
{
    UINT used=sizeof(AMDGPU_TRANSFER_HEADER),n=0;
    while(used+sizeof(AMDGPU_TRANSFER_ENTRY)<=bytes){AMDGPU_TRANSFER_ENTRY e;memcpy(&e,buffer+used,sizeof(e));used+=sizeof(e)+e.bytes;n+=e.present;}
    return n;
}
// keep FALSE moves every removal record aside: an install after it finds none.
DWORD AmdgpuWindowsRetireRemoval(const BYTE tx[16],BOOL keep)
{(void)tx;if(keep){removal_keeps++;return 0;}removal_moves++;remove_error=0;removed_bytes=0;return 0;}
DWORD AmdgpuWindowsRollbackRead(const BYTE tx[16],BOOL complete,void **out,DWORD *bytes)
{
    DWORD error=Read(complete==2?active_rollback:complete?completed:rollback,complete==2?active_bytes:complete?complete_bytes:rb_bytes,0,out,bytes);
    if(!error && tx && memcmp(((AMDGPU_ROLLBACK*)*out)->snapshot.transaction,tx,16)) {
        HeapFree(GetProcessHeap(),0,*out);*out=NULL;*bytes=0;return ERROR_REVISION_MISMATCH;
    }return error;
}
DWORD AmdgpuWindowsRollbackSave(const void *data,DWORD bytes,BOOL complete)
{
    CHECK(!AmdgpuRollbackCheck(data,bytes));if(complete==1 && complete_error)return complete_error;
    if(failure==7)return ERROR_WRITE_FAULT;
    memcpy(complete==2?active_rollback:complete?completed:rollback,data,bytes);
    if(complete==2)active_bytes=bytes;else if(complete)complete_bytes=bytes;else rb_bytes=bytes;return 0;
}
DWORD AmdgpuWindowsRollbackClear(const void *data,DWORD bytes)
{CHECK(enabled && bytes==active_bytes && !memcmp(data,active_rollback,bytes));active_bytes=0;return 0;}
DWORD AmdgpuInstallerRollbackRestore(const void *data,DWORD bytes)
{CHECK(stop && !enabled && !AmdgpuRollbackCheck(data,bytes));restores++;return restore_error;}
DWORD AmdgpuWindowsRollbackBoard(void){CHECK(stop && !enabled);return board_error;}
static DWORD ConvertWrite(void *context,const AMDGPU_STATE_SPEC *spec,BOOL present,const void *data,DWORD bytes)
{
    DWORD *calls=context;(*calls)++;
    if(spec->kind==AMDGPU_STATE_VOLATILE || (spec->kind==AMDGPU_STATE_RECORD && !spec->group))CHECK(!present);
    if(!strcmp(spec->name,"CpuTune"))CHECK(present && bytes==4 && *(const DWORD*)data==1);
    return failure==*calls?ERROR_WRITE_FAULT:0;
}
DWORD AmdgpuWindowsPublishHandoff(const void *buffer,DWORD bytes)
{
    publish++;CHECK(AmdgpuTransferCheck(buffer,bytes,NULL)==0);
    if(failure==5)return ERROR_WRITE_FAULT;memcpy(saved,buffer,bytes);saved_bytes=bytes;return 0;
}
// The rules of the production adapter: a legacy archive is archive-<transaction>.bin only, and the removal record
// moves aside; every other archive is also the removal record.
DWORD AmdgpuWindowsArchiveState(const void *buffer,DWORD bytes)
{
    AMDGPU_TRANSFER_HEADER h;
    archives++;CHECK(stop==1);CHECK(AmdgpuTransferCheck(buffer,bytes,&h)==0);
    if(failure==6)return ERROR_WRITE_FAULT;memcpy(own_archive,buffer,bytes);own_archive_bytes=bytes;
    if(h.origin==AMDGPU_TRANSFER_LEGACY) {
        // A removal record of this transaction or a legacy one moves aside; the record of an earlier uninstall of an
        // installed generation stays.
        AMDGPU_TRANSFER_HEADER old;
        if(removed_bytes>=sizeof(old)){memcpy(&old,removed,sizeof(old));
            if(!memcmp(old.transaction,h.transaction,16) || old.origin==AMDGPU_TRANSFER_LEGACY){removal_moves++;removed_bytes=0;}}
        return 0;
    }
    memcpy(removed,buffer,bytes);removed_bytes=bytes;return 0;
}
DWORD AmdgpuWindowsReadArchive(const BYTE tx[16],void **out,DWORD *bytes)
{
    AMDGPU_TRANSFER_HEADER h;archive_reads++;
    if(own_archive_bytes && !AmdgpuTransferCheck(own_archive,own_archive_bytes,&h) && memcmp(h.transaction,tx,16))return ERROR_FILE_NOT_FOUND;
    return Read(own_archive,own_archive_bytes,0,out,bytes);
}
DWORD AmdgpuWindowsAcknowledgeHandoff(const BYTE tx[16],const BYTE device[32],const char *version)
{
    AMDGPU_TRANSFER_HEADER h;if(AmdgpuTransferCheck(saved,saved_bytes,&h))return ERROR_INVALID_DATA;
    return memcmp(tx,h.transaction,16)||memcmp(device,h.device_hash,32)||strcmp(version,h.destination_version)?ERROR_REVISION_MISMATCH:0;
}
// The rules of the production adapter (installer_store_test.c tests its files): no handoff is success, a damaged one
// and the handoff of another transaction stay, and a retired name is never overwritten.
DWORD AmdgpuWindowsAbandonHandoff(const BYTE tx[16],const BYTE device[32],const char version[32])
{
    AMDGPU_TRANSFER_HEADER h;CHECK(lock_depth==1);
    if(pending_error)return pending_error;if(!saved_bytes)return 0;if(pending_damaged)return ERROR_INVALID_DATA;
    memcpy(&h,saved,sizeof(h));
    if(memcmp(tx,h.transaction,16)||memcmp(device,h.device_hash,32)||memcmp(version,h.destination_version,32))return ERROR_REVISION_MISMATCH;
    if(retired_pending_bytes) {
        if(retired_pending_bytes!=saved_bytes || memcmp(retired_pending,saved,saved_bytes))return ERROR_ALREADY_EXISTS;
        saved_bytes=0;return 0;
    }
    memcpy(retired_pending,saved,saved_bytes);retired_pending_bytes=saved_bytes;saved_bytes=0;return 0;
}
// BD-298: an install that stopped after its prepare is abandoned before an uninstall or the install of another package.
static void AbandonTests(void)
{
    static const WCHAR tx[]=L"01010101010101010101010101010101",other[]=L"02020202020202020202020202020202";
    AMDGPU_TRANSFER_HEADER h;UINT published,opens;
    // An update in place: the handoff and the freeze of the transaction. Both go, the handoff first; a retry finds
    // nothing more to do. The install of another package then prepares its own transaction.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));CHECK(saved_bytes && frozen_by==1);published=saved_bytes;
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes==published && !frozen_by && thawed==1 && !lock_depth);
    CHECK(!AmdgpuTransferCheck(retired_pending,retired_pending_bytes,&h) && h.transaction[0]==1);
    CHECK(!Run(L"abandon",tx));CHECK(thawed==1 && retired_pending_bytes==published && !lock_depth);
    freeze=0;CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(freeze==1 && publish==2 && frozen_by==2 && saved_bytes);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.transaction[0]==2 && !strcmp(h.destination_version,"0.7.216.110"));
    // The KMD applied the handoff (Active names the transaction, the store holds no freeze): only the file moves.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));frozen_by=0;
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes && !thawed && !lock_depth);
    // A prepare that froze the store and failed before it published: the freeze is released.
    Reset(AMDGPU_TRANSFER_CURRENT);failure=5;CHECK(Run(L"prepare",tx)==ERROR_WRITE_FAULT);failure=0;CHECK(!saved_bytes && frozen_by==1);
    CHECK(!Run(L"abandon",tx));CHECK(!frozen_by && thawed==1 && !retired_pending_bytes);
    // No installed state (a fresh or legacy install): the handoff moves; the store is not opened.
    Reset(AMDGPU_TRANSFER_FRESH);CHECK(!Run(L"prepare",tx));opens=source_opens+strict_opens;
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes && source_opens+strict_opens==opens && !thawed);
    Reset(AMDGPU_TRANSFER_LEGACY);CHECK(!Run(L"prepare",tx));CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes);
    // No handoff and no freeze: nothing to do.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"abandon",tx));CHECK(!thawed && !retired_pending_bytes && !lock_depth);
    // The handoff of another transaction, product or device stays, and the freeze stays with it.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));published=saved_bytes;frozen_by=0;
    CHECK(Run(L"abandon",other)==ERROR_REVISION_MISMATCH);CHECK(saved_bytes==published && !retired_pending_bytes);
    CHECK(RunAs(L"abandon",tx,L"0.7.216.103")==ERROR_REVISION_MISMATCH);CHECK(saved_bytes==published);
    saved[offsetof(AMDGPU_TRANSFER_HEADER,device_hash)]^=1;
    CHECK(Run(L"abandon",tx)==ERROR_REVISION_MISMATCH);CHECK(saved_bytes==published && !lock_depth);
    // A freeze of another transaction stops the step before any change.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));frozen_by=9;
    CHECK(Run(L"abandon",tx)==ERROR_REVISION_MISMATCH);CHECK(saved_bytes && !retired_pending_bytes && frozen_by==9 && !lock_depth);
    // A damaged handoff, or one that cannot be read, stays, and so does the freeze.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));pending_damaged=1;
    CHECK(Run(L"abandon",tx)==ERROR_INVALID_DATA);CHECK(saved_bytes && frozen_by==1 && !thawed && !lock_depth);
    pending_damaged=0;pending_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"abandon",tx)==ERROR_ACCESS_DENIED);CHECK(saved_bytes && frozen_by==1);pending_error=0;
    // A retired name that exists already stops the move; the evidence is not overwritten.
    retired_pending_bytes=1;CHECK(Run(L"abandon",tx)==ERROR_ALREADY_EXISTS);CHECK(saved_bytes && frozen_by==1 && retired_pending_bytes==1);
    // A retired copy with the same bytes completes the step: the pending file goes and the freeze is released.
    memcpy(retired_pending,saved,saved_bytes);retired_pending_bytes=saved_bytes;
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && !frozen_by && thawed==1 && retired_pending_bytes && !lock_depth);
    // A failed release of the freeze is retried: the handoff has moved already, and the next run releases the freeze.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));thaw_error=ERROR_WRITE_FAULT;
    CHECK(Run(L"abandon",tx)==ERROR_WRITE_FAULT);CHECK(!saved_bytes && frozen_by==1 && !lock_depth);
    thaw_error=0;CHECK(!Run(L"abandon",tx));CHECK(!frozen_by && thawed==1);
    // The installed state and the service of the store must be readable.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));origin_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"abandon",tx)==ERROR_ACCESS_DENIED);CHECK(saved_bytes && frozen_by==1 && !lock_depth);
    origin_error=0;failure=1;CHECK(Run(L"abandon",tx)==ERROR_ACCESS_DENIED);CHECK(saved_bytes && frozen_by==1 && !lock_depth);failure=0;
    // The abandon step does not need the device: a device error does not stop it.
    device_error=ERROR_NOT_FOUND;CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && !frozen_by);device_error=0;
    // The KMD began the first transaction of a legacy handoff and stopped before Active (lab 26200): StateV2 exists
    // with no Active and no freeze, and the bound package declares the catalog. The abandon moves the handoff and
    // opens no installed state; the store stays. The next prepare and the settings read take the legacy state.
    Reset(AMDGPU_TRANSFER_LEGACY);CHECK(!Run(L"prepare",tx));published=saved_bytes;
    origin=AMDGPU_TRANSFER_CURRENT;unfinished_store=1;current_package=TRUE;opens=source_opens+strict_opens;freeze=0;
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes==published && unfinished_store);
    CHECK(source_opens+strict_opens==opens && !thawed && !lock_depth && !freeze);
    CHECK(!Run(L"abandon",tx));CHECK(retired_pending_bytes==published && !lock_depth);
    {DWORD *pairs=calloc(AmdgpuStateCount()*2,sizeof(DWORD));CHECK(pairs && AmdgpuInstallerTestSettings(L"fixture",pairs)==0);free(pairs);}
    captured=0;CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(saved_bytes && captured==1 && !freeze && source_opens+strict_opens==opens);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.source_schema==1 && h.transaction[0]==2);
    // An uninstall of that store archives the legacy state as archive-<transaction>.bin, not as a removal record: the
    // prepare of a released install stops with ERROR_NOT_SUPPORTED on a legacy removal record (lab 26200, tester.37).
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;
    CHECK(!Run(L"archive",tx));CHECK(archives==1 && stop==1 && !freeze && !removed_bytes);
    CHECK(!AmdgpuTransferCheck(own_archive,own_archive_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.source_schema==1);
    // The same uninstall again before SCM deleted the service: the same archive.
    stop=0;CHECK(!Run(L"archive",tx));CHECK(archives==2 && !removed_bytes);
    // SCM deleted the service; the uninstall resumes: its legacy archive is its record, and nothing is written again.
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;stop=0;
    CHECK(!Run(L"archive",tx));CHECK(archives==2 && archive_reads==1 && !removal_own && !publish && !stop);
    // Another transaction, a damaged archive or one of an installed generation does not resume the uninstall.
    CHECK(Run(L"archive",other)==ERROR_REVISION_MISMATCH);CHECK(archives==2);
    {AMDGPU_TRANSFER_HEADER k;memcpy(&k,own_archive,sizeof(k));
     own_archive[own_archive_bytes-1]^=1;CHECK(Run(L"archive",tx)==ERROR_REVISION_MISMATCH);own_archive[own_archive_bytes-1]^=1;
     k.origin=AMDGPU_TRANSFER_CURRENT;memcpy(own_archive,&k,sizeof(k));Reseal(own_archive,own_archive_bytes);
     CHECK(Run(L"archive",tx)==ERROR_REVISION_MISMATCH);
     k.origin=AMDGPU_TRANSFER_LEGACY;memcpy(own_archive,&k,sizeof(k));Reseal(own_archive,own_archive_bytes);
     CHECK(!Run(L"archive",tx));CHECK(archives==2);}
    // The reinstall after that uninstall finds no removal record and installs fresh, as tester.37 does.
    CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(publish==1 && !removal_moves);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_FRESH && h.transaction[0]==2);
    // The removal record of an earlier uninstall of an installed generation (another transaction) is beside the
    // unfinished store: the legacy archive leaves it, a resumed uninstall reads its own archive, and the reinstall
    // reads the settings of that record. A legacy record of another transaction moves aside.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!RunAs(L"archive",L"05050505050505050505050505050505",L"0.7.216.102"));
    CHECK(!AmdgpuTransferCheck(removed,removed_bytes,&h) && h.origin==AMDGPU_TRANSFER_CURRENT && h.transaction[0]==5);
    published=removed_bytes;own_archive_bytes=0;unfinished_store=1;current_package=TRUE;stop=0;
    CHECK(!Run(L"archive",tx));CHECK(archives==2 && removed_bytes==published && !removal_moves);
    CHECK(!AmdgpuTransferCheck(removed,removed_bytes,&h) && h.transaction[0]==5);
    CHECK(!AmdgpuTransferCheck(own_archive,own_archive_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.transaction[0]==1);
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;stop=0;
    CHECK(!Run(L"archive",tx));CHECK(archives==2 && archive_reads==1 && !removal_own && removed_bytes==published);
    CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(publish==1 && removal_keeps==1 && !removal_moves);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_ARCHIVE && h.transaction[0]==2 && h.source_generation[0]==2);
    CHECK(ValueIn(saved,saved_bytes,"","CpuTune")==1);HangRecordIn(saved,saved_bytes);
    // A legacy record of another transaction (main 967c6d76 wrote it for an earlier uninstall) moves aside.
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;
    CHECK(!RunAs(L"archive",L"05050505050505050505050505050505",L"0.7.216.102"));
    memcpy(removed,own_archive,own_archive_bytes);removed_bytes=own_archive_bytes;own_archive_bytes=0;stop=0;
    CHECK(!AmdgpuTransferCheck(removed,removed_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.transaction[0]==5);
    CHECK(!Run(L"archive",tx));CHECK(!removed_bytes && removal_moves==1);
    // The legacy removal record that main 967c6d76 wrote for that uninstall: the install moves it aside and installs
    // fresh; a retry finds nothing more to move. A resumed uninstall still accepts only its own record.
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;CHECK(!Run(L"archive",tx));
    memcpy(removed,own_archive,own_archive_bytes);removed_bytes=own_archive_bytes;own_archive_bytes=0;
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;
    CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(publish==1 && removal_moves==1 && !removal_keeps && !removed_bytes);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_FRESH && h.board_kind==AMDGPU_BOARD_FRESH);
    CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(publish==1 && removal_moves==1);
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;CHECK(!Run(L"archive",tx));
    memcpy(removed,own_archive,own_archive_bytes);removed_bytes=own_archive_bytes;own_archive_bytes=0;
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;stop=0;
    CHECK(!Run(L"archive",tx));CHECK(!removal_moves && removed_bytes && archive_reads==1 && removal_own==1);
    // Lab 26200 after the tester.37 install stopped (exit 50): the service is gone, state.json is prepared and there is
    // no pending.bin, beside the legacy record of main 967c6d76. The install of this package abandons that transaction
    // (nothing to move), then its prepare moves the legacy record aside and installs fresh.
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;CHECK(!Run(L"archive",tx));
    memcpy(removed,own_archive,own_archive_bytes);removed_bytes=own_archive_bytes;
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;opens=source_opens+strict_opens;
    CHECK(!RunAs(L"abandon",L"7d02411324344bd0b031dccadce7843c",L"0.7.216.109"));
    CHECK(!retired_pending_bytes && !thawed && !lock_depth && removed_bytes && source_opens+strict_opens==opens);
    CHECK(!RunAs(L"prepare",other,L"0.7.216.110"));CHECK(publish==1 && removal_moves==1 && !removed_bytes);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_FRESH && h.transaction[0]==2);
    // The legacy record of another device stays and stops the install.
    Reset(AMDGPU_TRANSFER_CURRENT);unfinished_store=1;current_package=TRUE;CHECK(!Run(L"archive",tx));
    memcpy(removed,own_archive,own_archive_bytes);removed_bytes=own_archive_bytes;own_archive_bytes=0;
    origin=AMDGPU_TRANSFER_FRESH;unfinished_store=0;current_package=FALSE;
    removed[offsetof(AMDGPU_TRANSFER_HEADER,device_hash)]^=1;Reseal(removed,removed_bytes);
    CHECK(RunAs(L"prepare",other,L"0.7.216.110")==ERROR_REVISION_MISMATCH);CHECK(!removal_moves && removed_bytes && !publish);
    // Without the unfinished store or a clean never-started fresh install, a bound package that declares the catalog
    // and a legacy origin stays refused.
    Reset(AMDGPU_TRANSFER_LEGACY);current_package=TRUE;CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);
    CHECK(Run(L"archive",tx)==ERROR_INVALID_DATA);
    // Never-started fresh install (bound current-schema INF, no StateV2 yet, Parameters has zero values and only
    // DefaultsV2, e.g. Code 52 on first boot): --settings-snapshot, prepare, archive (uninstall) and abandon all
    // recover cleanly without ERROR_INVALID_DATA.
    Reset(AMDGPU_TRANSFER_LEGACY);current_package=TRUE;fresh_unstarted=TRUE;
    {DWORD *pairs=calloc(AmdgpuStateCount(),sizeof(DWORD)*2);CHECK(pairs!=NULL);
     if(pairs){CHECK(!AmdgpuInstallerTestSettings(L"PCI\\VEN_1002&DEV_13FE\\FIXTURE",pairs));free(pairs);}}
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && !freeze && !stop);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.transaction[0]==1);
    CHECK(!Run(L"abandon",tx));CHECK(!saved_bytes && retired_pending_bytes && !thawed);
    CHECK(!Run(L"archive",tx));CHECK(archives==1 && stop==1 && !freeze && own_archive_bytes);
    CHECK(!AmdgpuTransferCheck(own_archive,own_archive_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && h.transaction[0]==1);
    // An OS error probing Parameters is propagated, never masked as fresh or valid.
    Reset(AMDGPU_TRANSFER_LEGACY);current_package=TRUE;fresh_unstarted_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"prepare",tx)==ERROR_ACCESS_DENIED);
    {DWORD *pairs=calloc(AmdgpuStateCount(),sizeof(DWORD)*2);CHECK(pairs!=NULL);
     if(pairs){CHECK(AmdgpuInstallerTestSettings(L"PCI\\VEN_1002&DEV_13FE\\FIXTURE",pairs)==ERROR_ACCESS_DENIED);free(pairs);}}
    // BD-462 follow-up: GPU is currently unbound (for example BasicDisplay after Reset this PC) while the
    // bc250kmd service and StateV2 still exist. Prepare recovers the authoritative version from the active
    // generation's Migration\Transfer receipt before freezing and publishes a valid CURRENT handoff.
    Reset(AMDGPU_TRANSFER_CURRENT);unbound_device=TRUE;
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && freeze==1 && !stop && source_version_reads==1 && !legacy_source_version_reads);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_CURRENT &&
          h.source_schema==AmdgpuStateSchema() && !strcmp(h.source_version,"0.7.216.115"));
    // Bound device never consults the unbound fallback readers.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));CHECK(!source_version_reads && !legacy_source_version_reads);
    // Negative control: corrupt or missing Migration\Transfer receipt on an unbound CURRENT store fails before freezing.
    Reset(AMDGPU_TRANSFER_CURRENT);unbound_device=TRUE;source_version_error=ERROR_INVALID_DATA;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);CHECK(!freeze && !publish && source_version_reads==1);
    // Negative control: archive on an unbound CURRENT store refuses fast before opening or freezing StateV2.
    Reset(AMDGPU_TRANSFER_CURRENT);unbound_device=TRUE;
    CHECK(Run(L"archive",tx)==ERROR_SERVICE_NOT_ACTIVE);CHECK(!source_opens && !freeze && !stop && !archives && !source_version_reads);
    // Positive control: unbound GPU with existing bc250kmd service and LEGACY origin (DefaultsV2 version or 0.0.0.0).
    Reset(AMDGPU_TRANSFER_LEGACY);unbound_device=TRUE;
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && !freeze && !stop && legacy_source_version_reads==1);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY &&
          h.source_schema==1 && !strcmp(h.source_version,"0.7.216.116"));
    Reset(AMDGPU_TRANSFER_LEGACY);unbound_device=TRUE;strcpy_s(legacy_source_version,32,"0.0.0.0");
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && legacy_source_version_reads==1);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h) && h.origin==AMDGPU_TRANSFER_LEGACY && !strcmp(h.source_version,"0.0.0.0"));
    // Negative controls: corrupt or unreadable DefaultsV2 on unbound LEGACY refuses; archive refuses fast.
    Reset(AMDGPU_TRANSFER_LEGACY);unbound_device=TRUE;legacy_source_version_error=ERROR_INVALID_DATA;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);CHECK(!publish && legacy_source_version_reads==1);
    Reset(AMDGPU_TRANSFER_LEGACY);unbound_device=TRUE;legacy_source_version_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"prepare",tx)==ERROR_ACCESS_DENIED);CHECK(!publish && legacy_source_version_reads==1);
    Reset(AMDGPU_TRANSFER_LEGACY);unbound_device=TRUE;
    CHECK(Run(L"archive",tx)==ERROR_SERVICE_NOT_ACTIVE);CHECK(!stop && !archives && !legacy_source_version_reads);
    // A handoff of another transaction in that store stays.
    Reset(AMDGPU_TRANSFER_LEGACY);CHECK(!Run(L"prepare",tx));origin=AMDGPU_TRANSFER_CURRENT;unfinished_store=1;
    CHECK(Run(L"abandon",other)==ERROR_REVISION_MISMATCH);CHECK(saved_bytes && !retired_pending_bytes);
    // A rollback in progress, a zero transaction and an invalid product stop the step before it reads anything.
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"prepare",tx));active_bytes=1;
    CHECK(Run(L"abandon",tx)==ERROR_BUSY);CHECK(saved_bytes && frozen_by==1);active_bytes=0;
    CHECK(Run(L"abandon",L"00000000000000000000000000000000")==ERROR_INVALID_PARAMETER);
    CHECK(RunAs(L"abandon",tx,L"0.7.216")==ERROR_INVALID_PARAMETER);CHECK(saved_bytes && frozen_by==1 && !lock_depth);
}
int main(void)
{
    static const WCHAR tx[]=L"01010101010101010101010101010101";
    AMDGPU_TRANSFER_HEADER h;UINT i;
    {DWORD *pairs=calloc(AmdgpuStateCount(),sizeof(DWORD)*2);UINT n,cpu=0;CHECK(pairs!=NULL);if(!pairs)return 1;
     for(n=0;n<AmdgpuStateCount();n++)if(!strcmp(AmdgpuStateAt(n)->name,"CpuTune") && !AmdgpuStateAt(n)->path[0])cpu=n;
     for(i=AMDGPU_TRANSFER_FRESH;i<=AMDGPU_TRANSFER_CURRENT;i++) {
        Reset(i);CHECK(!AmdgpuInstallerTestSettings(L"PCI\\VEN_1002&DEV_13FE\\FIXTURE",pairs));
        CHECK(!freeze && !stop && !publish && !archives);
        CHECK(source_opens==(UINT)(i==AMDGPU_TRANSFER_CURRENT) && !strict_opens);
        CHECK(pairs[2*cpu]==(DWORD)(i!=AMDGPU_TRANSFER_FRESH));
        if(i!=AMDGPU_TRANSFER_FRESH)CHECK(pairs[2*cpu+1]==1);
        failure=4;if(i!=AMDGPU_TRANSFER_FRESH)CHECK(AmdgpuInstallerTestSettings(L"fixture",pairs)==ERROR_ACCESS_DENIED);
     }
     Reset(AMDGPU_TRANSFER_LEGACY);current_package=TRUE;
     CHECK(AmdgpuInstallerTestSettings(L"fixture",pairs)==ERROR_INVALID_DATA);
     Reset(AMDGPU_TRANSFER_CURRENT);origin_error=ERROR_ACCESS_DENIED;
     CHECK(AmdgpuInstallerTestSettings(L"fixture",pairs)==ERROR_ACCESS_DENIED);
     free(pairs);}
    for(i=AMDGPU_TRANSFER_FRESH;i<=AMDGPU_TRANSFER_CURRENT;i++) {
        Reset(i);CHECK(!Run(L"prepare",tx));CHECK(publish==1);CHECK(captured==1);
        CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h));CHECK(h.origin==i);
        if(i==AMDGPU_TRANSFER_CURRENT)HangRecordIn(saved,saved_bytes);
        CHECK(freeze==(UINT)(i==AMDGPU_TRANSFER_CURRENT));CHECK(stop==0);
        CHECK(source_opens==(UINT)(i==AMDGPU_TRANSFER_CURRENT) && !strict_opens);
        CHECK(!Run(L"prepare",tx));CHECK(publish==1);CHECK(captured==1);
        CHECK(Run(L"prepare",L"02020202020202020202020202020202")==ERROR_REVISION_MISMATCH);
        CHECK(!Run(L"ack",tx));
    }
    for(i=1;i<=5;i++) {
        Reset(AMDGPU_TRANSFER_CURRENT);failure=i;CHECK(Run(L"prepare",tx)!=0);
        CHECK(!saved_bytes);CHECK(stop==0);
    }
    Reset(AMDGPU_TRANSFER_CURRENT);pending_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"prepare",tx)==ERROR_ACCESS_DENIED);CHECK(freeze==0 && publish==0);
    Reset(AMDGPU_TRANSFER_FRESH);remove_error=ERROR_INVALID_DATA;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);CHECK(publish==0 && !removal_moves);
    // The uninstall of an earlier release left a record of its own catalog. The install reads it by setting name into
    // a record of this catalog: the settings stay, settings that the earlier catalog does not have stay absent, and
    // the record is not moved aside. The 0.7.216.102 catalog has CpuTune at another index, so a read by index gives
    // another value. Every catalog of driver/state/history is read, and the catalogs of the released packages
    // 0.7.216.102 to 0.7.216.107 must be there (BD-229: the 0.7.216.107 catalog was missing after a catalog change).
    {static const char *const released[]={"f9c68061","49c220dc","55ac2dce","e823502b","c8fe2e0d"};UINT k;
     for(k=0;k<sizeof(released)/sizeof(released[0]);k++)CHECK(EarlierRecord(released[k],removed)!=0);
     for(k=0;k<AMDGPU_STATE_HISTORY_COUNT;k++) {
        Reset(AMDGPU_TRANSFER_FRESH);removed_bytes=EarlierRecord(StateHistory[k].catalog,removed);CHECK(removed_bytes!=0);
        remove_error=ERROR_UNSUPPORTED_TYPE;
        CHECK(!Run(L"prepare",L"02020202020202020202020202020202"));CHECK(publish==1 && !removal_moves && removal_keeps==1 && !removal_own);
        CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h));CHECK(h.origin==AMDGPU_TRANSFER_ARCHIVE && h.board_kind==AMDGPU_BOARD_UNPROVEN);
        CHECK(h.transaction[0]==2 && h.source_generation[0]==2 && !strcmp(h.source_version,"0.7.216.105"));
        CHECK(ValueIn(saved,saved_bytes,"","CpuTune")==1);
        CHECK(ValueIn(saved,saved_bytes,"HangRecovery","LastVerdict")==2);CHECK(Present(saved,saved_bytes)==2);
        CHECK(!ValueIn(saved,saved_bytes,"HangRecovery","LastPath") && !ValueIn(saved,saved_bytes,"","OcTier"));
     }}
    // A record of a catalog that no released package has (a lab build): it moves aside, and the install continues
    // as on a computer without a record.
    Reset(AMDGPU_TRANSFER_FRESH);removed_bytes=EarlierRecord("55ac2dce",removed);removed[offsetof(AMDGPU_TRANSFER_HEADER,catalog)]^=1;
    Reseal(removed,removed_bytes);
    remove_error=ERROR_UNSUPPORTED_TYPE;
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && removal_moves==1 && !removal_keeps && !removal_own);
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h));CHECK(h.origin==AMDGPU_TRANSFER_FRESH && h.board_kind==AMDGPU_BOARD_FRESH);
    CHECK(!Run(L"prepare",tx));CHECK(publish==1 && removal_moves==1);
    // A record of a released catalog with a damaged entry and a valid checksum stops the install, and stays.
    Reset(AMDGPU_TRANSFER_FRESH);removed_bytes=EarlierRecord("55ac2dce",removed);
    removed[sizeof(AMDGPU_TRANSFER_HEADER)]^=1;Reseal(removed,removed_bytes);
    remove_error=ERROR_UNSUPPORTED_TYPE;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);CHECK(!publish && !removal_moves && !removal_keeps && removed_bytes);
    // The record of another device is not imported.
    Reset(AMDGPU_TRANSFER_FRESH);removed_bytes=EarlierRecord("55ac2dce",removed);
    removed[offsetof(AMDGPU_TRANSFER_HEADER,device_hash)]^=1;Reseal(removed,removed_bytes);
    remove_error=ERROR_UNSUPPORTED_TYPE;
    CHECK(Run(L"prepare",tx)==ERROR_REVISION_MISMATCH);CHECK(!publish && !removal_moves);
    // A resumed uninstall accepts only its own record and stops.
    Reset(AMDGPU_TRANSFER_FRESH);removed_bytes=EarlierRecord("55ac2dce",removed);remove_error=ERROR_UNSUPPORTED_TYPE;
    CHECK(Run(L"archive",tx)==ERROR_UNSUPPORTED_TYPE);CHECK(removal_own==1 && !removal_moves && !publish && !archives);
    Reset(AMDGPU_TRANSFER_LEGACY);board_error=ERROR_INVALID_SECURITY_DESCR;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_SECURITY_DESCR);CHECK(publish==0);
    Reset(AMDGPU_TRANSFER_CURRENT);origin_error=ERROR_ACCESS_DENIED;
    CHECK(Run(L"prepare",tx)==ERROR_ACCESS_DENIED);CHECK(freeze==0);
    Reset(AMDGPU_TRANSFER_LEGACY);current_package=TRUE;
    CHECK(Run(L"prepare",tx)==ERROR_INVALID_DATA);CHECK(publish==0 && captured==0);
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(!Run(L"archive",tx));CHECK(archives==1 && stop==1 && freeze==1);
    CHECK(!AmdgpuTransferCheck(removed,removed_bytes,&h));CHECK(h.origin==AMDGPU_TRANSFER_CURRENT);HangRecordIn(removed,removed_bytes);
    // SCM and S are gone. The old final archive supplies settings to a new
    // transaction, and never supplies fresh-board authorization.
    origin=AMDGPU_TRANSFER_FRESH;
    CHECK(!Run(L"prepare",L"02020202020202020202020202020202"));
    CHECK(!AmdgpuTransferCheck(saved,saved_bytes,&h));CHECK(h.origin==AMDGPU_TRANSFER_ARCHIVE);
    CHECK(h.board_kind==AMDGPU_BOARD_UNPROVEN);CHECK(h.source_generation[0]==2);
    CHECK(h.transaction[0]==2);CHECK(h.source_version[0]!=0);CHECK(removal_keeps==1 && !removal_moves);
    // The reinstall after the uninstall hands the archived hang recovery record to the new package.
    HangRecordIn(saved,saved_bytes);
    Reset(AMDGPU_TRANSFER_CURRENT);failure=6;
    CHECK(Run(L"archive",tx)==ERROR_WRITE_FAULT);CHECK(!removed_bytes && freeze==1);
    Reset(AMDGPU_TRANSFER_CURRENT);device_error=ERROR_BUSY;
    CHECK(Run(L"archive",tx)==ERROR_BUSY);CHECK(archives==0);
    Reset(AMDGPU_TRANSFER_CURRENT);CHECK(Run(L"erase-everything",tx)==ERROR_INVALID_PARAMETER);
    CHECK(Run(L"prepare",L"00000000000000000000000000000000")==ERROR_INVALID_PARAMETER);
    CHECK(Run(L"prepare",L"../redirect")==ERROR_INVALID_PARAMETER);
    Reset(AMDGPU_TRANSFER_CURRENT);current_package=TRUE;
    CHECK(!Roll(L"rollback-capture"));CHECK(rb_bytes && active_bytes && freeze==1 && stop==1);
    CHECK(strict_opens==1 && !source_opens);
    CHECK(!Roll(L"rollback-check"));CHECK(!Roll(L"rollback-remove"));CHECK(source_removed==1);
    CHECK(Run(L"prepare",tx)==ERROR_BUSY);
    CHECK(Roll(L"rollback-restore")==ERROR_RETRY);CHECK(!restores && !enabled);
    AmdgpuInstallerTestBoot++;target_error=ERROR_REVISION_MISMATCH;
    CHECK(Roll(L"rollback-restore")==ERROR_REVISION_MISMATCH);CHECK(!restores);
    target_error=0;restore_error=ERROR_ACCESS_DENIED;
    CHECK(Roll(L"rollback-restore")==ERROR_ACCESS_DENIED);CHECK(!retired && !enabled);
    restore_error=0;retire_error=ERROR_WRITE_FAULT;
    CHECK(Roll(L"rollback-restore")==ERROR_WRITE_FAULT);CHECK(!complete_bytes && !enabled);
    retire_error=0;complete_error=ERROR_WRITE_FAULT;
    CHECK(Roll(L"rollback-restore")==ERROR_WRITE_FAULT);CHECK(retired && !complete_bytes && !enabled);
    complete_error=0;CHECK(!Roll(L"rollback-restore"));CHECK(complete_bytes && !enabled);
    CHECK(!Roll(L"rollback-enable"));CHECK(enabled && !active_bytes);
    CHECK(!Roll(L"rollback-enable"));CHECK(enabled==1);
    CHECK(Roll(L"rollback-remove")==ERROR_REVISION_MISMATCH);
    CHECK(!Roll(L"rollback-restore"));CHECK(enabled==1);
    {DWORD calls=0;failure=0;CHECK(!AmdgpuRollbackConvert(rollback,rb_bytes,ConvertWrite,&calls));CHECK(calls==AmdgpuStateCount());
     for(i=1;i<=AmdgpuStateCount();i++){calls=0;failure=i;CHECK(AmdgpuRollbackConvert(rollback,rb_bytes,ConvertWrite,&calls)==ERROR_WRITE_FAULT);CHECK(calls==i);}}
    Reset(AMDGPU_TRANSFER_CURRENT);current_package=TRUE;failure=7;
    CHECK(Roll(L"rollback-capture")==ERROR_WRITE_FAULT);CHECK(stop && !enabled && !rb_bytes);
    Reset(AMDGPU_TRANSFER_CURRENT);current_package=TRUE;board_error=ERROR_INVALID_DATA;
    CHECK(Roll(L"rollback-capture")==ERROR_INVALID_DATA);CHECK(!rb_bytes && !source_removed && !enabled);
    AbandonTests();
    printf("installer worker: %u checks, %u failures\n",checks,failed);return failed?1:0;
}
