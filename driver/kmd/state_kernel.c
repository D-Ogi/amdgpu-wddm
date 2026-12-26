/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Roots are obtained once in DriverEntry's SYSTEM context. Later PASSIVE callers
// use relative opens under rundown protection; no registry-path reconstruction.
#include <ntifs.h>
#include <ntstrsafe.h>
#include "state_kernel.h"
#include "state_handoff.h"
#include "state_transaction.h"
#include "../state/transfer.h"
#define STATE_TAG 'tSMA'
static HANDLE Defaults,Parameters,Shared;
static EX_RUNDOWN_REF Readers;
static KMUTEX StateLock;
static BOOLEAN Initialized;
static volatile LONG Prepared;
static ULONG EntryFullWddm;
static char ProductVersion[32];
static DRIVER_STATE_ADAPTER PrimaryAdapter;
ULONG DriverStateEntryFullWddm(void){return EntryFullWddm;}
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
PCSTR DriverStateProductVersion(void){return ProductVersion;}
#endif

// The OS shared-service root does not grant ordinary clients KEY_READ. Its
// public StateV2 children do, but clients must first open this root through
// GetSharedServiceRegistryStateKey. Add the same read population here without
// inheriting into private Migration/Waves or changing any OS ACE or owner.
static NTSTATUS SharedRootReadAccess(HANDLE key)
{
    static const ULONG usersSid[]={0x00000201u,0x05000000u,32u,545u};
    PSECURITY_DESCRIPTOR original=NULL;SECURITY_DESCRIPTOR update;
    PACL before=NULL,after=NULL;BOOLEAN present,defaulted,inserted=FALSE;
    ULONG needed=0,capacity,i,extra=FIELD_OFFSET(ACCESS_ALLOWED_ACE,SidStart)+sizeof(usersSid);
    NTSTATUS status;SECURITY_INFORMATION information=DACL_SECURITY_INFORMATION;
    status=ZwQuerySecurityObject(key,DACL_SECURITY_INFORMATION,NULL,0,&needed);
    if(status!=STATUS_BUFFER_TOO_SMALL && status!=STATUS_BUFFER_OVERFLOW)
        return NT_SUCCESS(status)?STATUS_DATA_ERROR:status;
    if(needed<sizeof(SECURITY_DESCRIPTOR_RELATIVE) || needed>65536)return STATUS_INVALID_BUFFER_SIZE;
    capacity=needed;original=ExAllocatePool2(POOL_FLAG_PAGED,capacity,STATE_TAG);
    if(!original)return STATUS_INSUFFICIENT_RESOURCES;
    status=ZwQuerySecurityObject(key,DACL_SECURITY_INFORMATION,original,capacity,&needed);
    if(!NT_SUCCESS(status))goto done;
    if(needed>capacity || !RtlValidRelativeSecurityDescriptor(original,needed,DACL_SECURITY_INFORMATION))
        {status=STATUS_DATA_ERROR;goto done;}
    status=RtlGetDaclSecurityDescriptor(original,&present,&before,&defaulted);
    if(!NT_SUCCESS(status))goto done;
    if(!present || !before){status=STATUS_ACCESS_DENIED;goto done;}
    for(i=0;i<before->AceCount;i++) {
        ACCESS_ALLOWED_ACE *ace;
        status=RtlGetAce(before,i,(PVOID*)&ace);if(!NT_SUCCESS(status))goto done;
        if(ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE &&
           !(ace->Header.AceFlags&INHERIT_ONLY_ACE) &&
           ace->Header.AceSize==extra && RtlValidSid(&ace->SidStart) &&
           RtlLengthSid(&ace->SidStart)==sizeof(usersSid) && RtlEqualSid(&ace->SidStart,(PSID)usersSid) &&
           (ace->Mask&KEY_READ)==KEY_READ) {status=STATUS_SUCCESS;goto done;}
    }
    if(before->AclSize>65535-extra){status=STATUS_INVALID_BUFFER_SIZE;goto done;}
    capacity=before->AclSize+extra;
    after=ExAllocatePool2(POOL_FLAG_PAGED,capacity,STATE_TAG);
    if(!after){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=RtlCreateAcl(after,capacity,before->AclRevision);if(!NT_SUCCESS(status))goto done;
    for(i=0;i<before->AceCount;i++) {
        ACE_HEADER *ace;
        status=RtlGetAce(before,i,(PVOID*)&ace);if(!NT_SUCCESS(status))goto done;
        // Preserve the order and bytes of existing ACEs. Our explicit allow
        // precedes inherited ACEs, after existing explicit denies/allows.
        if(!inserted && (ace->AceFlags&INHERITED_ACE)) {
            status=RtlAddAccessAllowedAceEx(after,before->AclRevision,0,KEY_READ,(PSID)usersSid);
            if(!NT_SUCCESS(status))goto done;inserted=TRUE;
        }
        status=RtlAddAce(after,before->AclRevision,MAXULONG,ace,ace->AceSize);
        if(!NT_SUCCESS(status))goto done;
    }
    if(!inserted) {
        status=RtlAddAccessAllowedAceEx(after,before->AclRevision,0,KEY_READ,(PSID)usersSid);
        if(!NT_SUCCESS(status))goto done;
    }
    status=RtlCreateSecurityDescriptor(&update,SECURITY_DESCRIPTOR_REVISION);
    if(NT_SUCCESS(status))status=RtlSetDaclSecurityDescriptor(&update,TRUE,after,defaulted);
    if(!NT_SUCCESS(status))goto done;
    information|=(((SECURITY_DESCRIPTOR*)original)->Control&SE_DACL_PROTECTED)?
                 PROTECTED_DACL_SECURITY_INFORMATION:UNPROTECTED_DACL_SECURITY_INFORMATION;
    status=ZwSetSecurityObject(key,information,&update);
done:
    if(after)ExFreePoolWithTag(after,STATE_TAG);
    if(original)ExFreePoolWithTag(original,STATE_TAG);
    return status;
}

static NTSTATUS Open(HANDLE parent,PCWSTR child,ACCESS_MASK access,BOOLEAN create,BOOLEAN isvolatile,PHANDLE out)
{
    UNICODE_STRING name; OBJECT_ATTRIBUTES oa;
    *out=NULL; RtlInitUnicodeString(&name,child);
    InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,parent,NULL);
    return create?ZwCreateKey(out,access,&oa,0,NULL,isvolatile?REG_OPTION_VOLATILE:REG_OPTION_NON_VOLATILE,NULL):
                  ZwOpenKey(out,access,&oa);
}
static NTSTATUS Read(HANDLE key,PCWSTR name,ULONG *type,PVOID data,ULONG capacity,ULONG *bytes)
{
    UNICODE_STRING value; PKEY_VALUE_PARTIAL_INFORMATION info; NTSTATUS status; ULONG needed=0;
    ULONG size;
    *bytes=0; *type=0;
    if(capacity>262144 || !data) return STATUS_INVALID_PARAMETER;
    size=FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data)+capacity;
    info=ExAllocatePool2(POOL_FLAG_PAGED,size,STATE_TAG);
    if(!info) return STATUS_INSUFFICIENT_RESOURCES;
    RtlInitUnicodeString(&value,name);
    status=ZwQueryValueKey(key,&value,KeyValuePartialInformation,info,size,&needed);
    if(NT_SUCCESS(status)) {
        if(needed<(ULONG)FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data) || info->DataLength>capacity ||
           info->DataLength>needed-(ULONG)FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data)) status=STATUS_DATA_ERROR;
        else { *type=info->Type; *bytes=info->DataLength; RtlCopyMemory(data,info->Data,*bytes); }
    }
    ExFreePoolWithTag(info,STATE_TAG);
    return status;
}
static NTSTATUS Number(HANDLE key,PCWSTR name,ULONG *value)
{
    ULONG bytes,type; NTSTATUS status=Read(key,name,&type,value,4,&bytes);
    return NT_SUCCESS(status) && (type!=REG_DWORD || bytes!=4)?STATUS_OBJECT_TYPE_MISMATCH:status;
}
static NTSTATUS String(HANDLE key,PCWSTR name,PWCHAR value,ULONG chars)
{
    ULONG bytes,type,i; NTSTATUS status=Read(key,name,&type,value,chars*sizeof(WCHAR),&bytes);
    if(!NT_SUCCESS(status)) return status;
    if(type!=REG_SZ || bytes<2 || bytes%2 || value[bytes/2-1]) return STATUS_OBJECT_TYPE_MISMATCH;
    for(i=0;i+1<bytes/2;i++) if(!value[i]) return STATUS_OBJECT_TYPE_MISMATCH;
    return STATUS_SUCCESS;
}
static BOOLEAN Narrow(PCWSTR source,char *out,ULONG capacity)
{
    ULONG i;
    if(!source) return FALSE;
    for(i=0;i<capacity;i++) { if(source[i]>127) return FALSE; out[i]=(char)source[i]; if(!source[i]) return TRUE; }
    return FALSE;
}
static BOOLEAN Wide(const char *source,PWCHAR out,ULONG capacity)
{
    ULONG i;
    for(i=0;i<capacity;i++) { out[i]=(UCHAR)source[i]; if(!source[i]) return TRUE; }
    return FALSE;
}
static ULONG Status(NTSTATUS status)
{
    if(NT_SUCCESS(status)) return AMDGPU_STATE_OK;
    if(status==STATUS_OBJECT_NAME_NOT_FOUND || status==STATUS_OBJECT_PATH_NOT_FOUND) return AMDGPU_STATE_ABSENT;
    if(status==STATUS_ACCESS_DENIED || status==STATUS_PRIVILEGE_NOT_HELD) return AMDGPU_STATE_ACCESS;
    if(status==STATUS_BUFFER_TOO_SMALL || status==STATUS_BUFFER_OVERFLOW) return AMDGPU_STATE_BUFFER;
    return AMDGPU_STATE_IO;
}
static NTSTATUS Native(ULONG status,ULONG error)
{
    if(status==AMDGPU_STATE_OK) return STATUS_SUCCESS;
    if(status==AMDGPU_STATE_ABSENT) return STATUS_OBJECT_NAME_NOT_FOUND;
    if(status==AMDGPU_STATE_ACCESS) return STATUS_ACCESS_DENIED;
    if(status==AMDGPU_STATE_BUFFER) return STATUS_BUFFER_TOO_SMALL;
    if(status==AMDGPU_STATE_IO && !NT_SUCCESS((NTSTATUS)error)) return (NTSTATUS)error;
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}
static unsigned int Fetch(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *value,void *data,unsigned int capacity)
{
    DRIVER_STATE_ADAPTER *a=(DRIVER_STATE_ADAPTER*)context;
    HANDLE root,key=NULL; WCHAR child[128],name[128]; NTSTATUS status;
    ULONG type=0,bytes=0;
    if(!a) return AMDGPU_STATE_INVALID_ARGUMENT;
    if(source==AMDGPU_STATE_OVERRIDE && a->Candidate && spec->kind!=AMDGPU_STATE_VOLATILE) {
        const void *payload=NULL;ULONG index,result;
        for(index=0;index<AmdgpuStateCount();index++)if(AmdgpuStateAt(index)==spec)break;
        result=AmdgpuTransferFind(a->Candidate,a->CandidateBytes,index,value,&payload);
        if(result==AMDGPU_STATE_ABSENT && a->AcceptedTransfer.origin==AMDGPU_TRANSFER_LEGACY && spec->legacy_off) {
            if(capacity<4)return AMDGPU_STATE_BUFFER;
            RtlZeroMemory(data,4);value->type=REG_DWORD;value->bytes=4;return AMDGPU_STATE_OK;
        }
        if(result!=AMDGPU_STATE_OK)return result;
        if(value->bytes>capacity)return AMDGPU_STATE_BUFFER;
        RtlCopyMemory(data,payload,value->bytes);return AMDGPU_STATE_OK;
    }
    if(!Wide(spec->path,child,RTL_NUMBER_OF(child)) || !Wide(spec->name,name,RTL_NUMBER_OF(name)))
        return AMDGPU_STATE_INVALID_ARGUMENT;
    root=source==AMDGPU_STATE_FACTORY?Defaults:(spec->kind==AMDGPU_STATE_VOLATILE?a->Volatile:a->Data);
    if(!root) return AMDGPU_STATE_INCOMPLETE;
    status=Open(root,child,KEY_QUERY_VALUE,FALSE,FALSE,&key);
    if(NT_SUCCESS(status)) {
        status=Read(key,name,&type,data,capacity,&bytes);
        ZwClose(key);
    }
    value->os_error=(ULONG)status; value->type=type; value->bytes=bytes;
    return Status(status);
}
static NTSTATUS QueryAdapterUnlocked(DRIVER_STATE_ADAPTER *a,const AMDGPU_STATE_SPEC *spec,ULONG mode,
    AMDGPU_STATE_VALUE *value,PVOID data,ULONG capacity)
{
    ULONG result=AmdgpuStateQuery(spec,mode,Fetch,a,value,data,capacity);
    return Native(result,value->os_error);
}
static void ApplyBoardGate(const DRIVER_STATE_ADAPTER *a,const AMDGPU_STATE_SPEC *spec,ULONG mode,
    const AMDGPU_STATE_VALUE *value,PVOID data)
{
    ULONG raw=0,gated;LONG allowed;
    if(!a || !spec || !value || !data) return;
    if(mode!=AMDGPU_STATE_QUERY_EFFECTIVE || spec->kind!=AMDGPU_STATE_SETTING ||
       spec->type!=AMDGPU_STATE_DWORD || value->bytes!=sizeof(ULONG)) return;
    allowed=InterlockedCompareExchange((volatile LONG*)&a->BoardAllowed,0,0);
    RtlCopyMemory(&raw,data,sizeof(ULONG));
    gated=Bc250BoardGatedSettingValue(allowed!=0?1:0,spec->group,spec->name,raw);
    RtlCopyMemory(data,&gated,sizeof(ULONG));
}
BOOLEAN DriverStateAdapterReady(const DRIVER_STATE_ADAPTER *adapter)
{ return adapter && InterlockedCompareExchange((volatile LONG*)&adapter->Ready,0,0)!=0; }
BOOLEAN DriverStateReady(void) { return DriverStateAdapterReady(&PrimaryAdapter); }
BOOLEAN DriverStateAdapterGroupEnabled(const DRIVER_STATE_ADAPTER *adapter,ULONG group)
{
    return adapter && group<=AMDGPU_STATE_GROUP_INTEROP &&
           !(InterlockedCompareExchange((volatile LONG*)&adapter->InvalidGroups,0,0)&(1u<<group));
}
BOOLEAN DriverStateGroupEnabled(ULONG group)
{ return DriverStateAdapterGroupEnabled(&PrimaryAdapter,group); }

static unsigned int Empty(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *value,void *data,unsigned int capacity)
{
    UNREFERENCED_PARAMETER(context);UNREFERENCED_PARAMETER(source);UNREFERENCED_PARAMETER(spec);
    UNREFERENCED_PARAMETER(value);UNREFERENCED_PARAMETER(data);UNREFERENCED_PARAMETER(capacity);
    return AMDGPU_STATE_ABSENT;
}
static unsigned int FinalRaw(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *value,void *data,unsigned int capacity)
{
    HANDLE key=NULL;WCHAR path[128],name[128];ULONG type=0,bytes=0;NTSTATUS status;
    UNREFERENCED_PARAMETER(source);
    if(!Wide(spec->path,path,128) || !Wide(spec->name,name,128))return AMDGPU_STATE_SCHEMA;
    status=Open((HANDLE)context,path,KEY_READ,FALSE,FALSE,&key);
    if(NT_SUCCESS(status)) {
        status=Read(key,name,&type,data,capacity>262144?262144:capacity,&bytes);ZwClose(key);
    }
    value->type=type;value->bytes=bytes;value->os_error=status;return Status(status);
}
static void Hex(const unsigned char id[16],WCHAR out[33])
{
    static const WCHAR digits[]=L"0123456789abcdef";ULONG i;
    for(i=0;i<16;i++){out[2*i]=digits[id[i]>>4];out[2*i+1]=digits[id[i]&15];}out[32]=0;
}
// The CatalogId of a generation: 64 lowercase hexadecimal digits, as the generator and the transaction write it.
static BOOLEAN CatalogName(PCWSTR id)
{
    ULONG i;
    for(i=0;i<64;i++)if(!((id[i]>=L'0' && id[i]<=L'9') || (id[i]>=L'a' && id[i]<=L'f')))return FALSE;
    return !id[64];
}
static void CloseActiveAdapter(DRIVER_STATE_ADAPTER *a)
{
    a->ForeignActive=FALSE;
    if(a->Data)ZwClose(a->Data);a->Data=NULL;
    if(a->Generation)ZwClose(a->Generation);a->Generation=NULL;
    if(a->Root)ZwClose(a->Root);a->Root=NULL;
}
static void CloseAdapterFull(DRIVER_STATE_ADAPTER *a)
{
    InterlockedExchange(&a->Ready,0);
    if(a->Volatile)ZwClose(a->Volatile);a->Volatile=NULL;
    CloseActiveAdapter(a);
    if(a->Candidate)ExFreePoolWithTag(a->Candidate,STATE_TAG);a->Candidate=NULL;a->CandidateBytes=0;
    a->HasActive=FALSE;a->FactoryPrepared=FALSE;
    InterlockedExchange(&a->BoardAllowed,0);
    InterlockedExchange(&a->InvalidGroups,0);
    RtlZeroMemory(&a->FactoryReceipt,sizeof(a->FactoryReceipt));
    RtlZeroMemory(&a->AcceptedTransfer,sizeof(a->AcceptedTransfer));
    RtlZeroMemory(a->DeviceHash,sizeof(a->DeviceHash));
    RtlZeroMemory(a->RootPath,sizeof(a->RootPath));
}
static NTSTATUS LoadActiveAt(DRIVER_STATE_ADAPTER *a,PCWSTR rootSubpath,BOOLEAN allowPriorVersion)
{
    WCHAR transaction[33],expected[65],catalog[65],path[80],receiptId[33];unsigned char boot[16];
    ULONG schema=0,i,type=0,count=0;HANDLE metadata=NULL;NTSTATUS status;
    CloseActiveAdapter(a);a->HasActive=FALSE;
    status=DriverStateOpenRootPath(Shared,rootSubpath,FALSE,&a->Root);
    if(!NT_SUCCESS(status))goto fail;
    status=String(a->Root,L"Active",transaction,33);if(!NT_SUCCESS(status))goto fail;
    a->HasActive=TRUE;
    for(i=0;i<32;i++)if(!((transaction[i]>=L'0' && transaction[i]<=L'9') ||
                         (transaction[i]>=L'a' && transaction[i]<=L'f'))){status=STATUS_DATA_ERROR;goto fail;}
    status=RtlStringCchPrintfW(path,80,L"Generations\\%ws",transaction);if(!NT_SUCCESS(status))goto fail;
    status=Open(a->Root,path,KEY_READ|KEY_WRITE,FALSE,FALSE,&a->Generation);if(!NT_SUCCESS(status))goto fail;
    status=Number(a->Generation,L"Ready",&schema);
    if(!NT_SUCCESS(status) || schema!=AmdgpuStateSchema()){status=STATUS_DEVICE_CONFIGURATION_ERROR;goto fail;}
    status=String(a->Generation,L"CatalogId",catalog,65);if(!NT_SUCCESS(status))goto fail;
    Wide(AmdgpuStateCatalogId(),expected,65);
    if(wcscmp(catalog,expected)) {
        AMDGPU_TRANSFER_HEADER receipt;
        // The generation of an earlier catalog of this schema is the source of a pending update in place
        // (Bootstrap with a CURRENT handoff): Source() reads its data by setting name. Its receipt must name
        // the generation and its own catalog, but it is not bound (Metadata would hold it against this
        // catalog). Without a handoff the generation is refused as before.
        if(!allowPriorVersion || !CatalogName(catalog)){status=STATUS_REVISION_MISMATCH;goto fail;}
        status=Open(a->Generation,L"Migration",KEY_READ,FALSE,FALSE,&metadata);if(!NT_SUCCESS(status))goto fail;
        status=Read(metadata,L"Transfer",&type,&receipt,sizeof(receipt),&count);ZwClose(metadata);
        if(!NT_SUCCESS(status))goto fail;
        if(type!=REG_BINARY || count!=sizeof(receipt)){status=STATUS_DATA_ERROR;goto fail;}
        Hex(receipt.transaction,receiptId);
        if(wcscmp(transaction,receiptId) || receipt.magic!=AMDGPU_TRANSFER_MAGIC ||
           receipt.version!=AMDGPU_TRANSFER_VERSION){status=STATUS_REVISION_MISMATCH;goto fail;}
        for(i=0;i<64;i++)if((WCHAR)(UCHAR)receipt.catalog[i]!=catalog[i]){status=STATUS_REVISION_MISMATCH;goto fail;}
        a->ForeignActive=TRUE;
        status=Open(a->Generation,L"Data",KEY_READ|KEY_WRITE,FALSE,FALSE,&a->Data);
        if(!NT_SUCCESS(status))goto fail;
        return STATUS_SUCCESS;
    }
    status=Open(a->Generation,L"Data",KEY_READ|KEY_WRITE,FALSE,FALSE,&a->Data);if(!NT_SUCCESS(status))goto fail;
    status=Open(a->Generation,L"Migration",KEY_READ,FALSE,FALSE,&metadata);
    if(NT_SUCCESS(status)) {
        status=Read(metadata,L"Transfer",&type,&a->AcceptedTransfer,sizeof(a->AcceptedTransfer),&count);
        ZwClose(metadata);
        if(NT_SUCCESS(status) && (type!=REG_BINARY || count!=sizeof(a->AcceptedTransfer)))status=STATUS_DATA_ERROR;
    }
    if(!NT_SUCCESS(status))goto fail;
    Hex(a->AcceptedTransfer.transaction,receiptId);
    if(wcscmp(transaction,receiptId) || a->AcceptedTransfer.magic!=AMDGPU_TRANSFER_MAGIC ||
       a->AcceptedTransfer.version!=AMDGPU_TRANSFER_VERSION){status=STATUS_REVISION_MISMATCH;goto fail;}
    AmdgpuStateBootToken(SharedUserData->BootId,boot);
    status=Native(AmdgpuTransferBind(&a->AcceptedTransfer,a->AcceptedTransfer.device_hash,
                                    a->AcceptedTransfer.transaction,boot,a->AcceptedTransfer.destination_version),0);
    if(NT_SUCCESS(status) && !allowPriorVersion && strcmp(a->AcceptedTransfer.destination_version,ProductVersion))
        status=STATUS_REVISION_MISMATCH;
    if(!NT_SUCCESS(status))goto fail;
    return STATUS_SUCCESS;
fail:
    CloseActiveAdapter(a);
    return status;
}
// An absent source is permitted only for a new/legacy/archive import. CURRENT
// must retain the same source pointer and its installer-owned freeze throughout.
static NTSTATUS Source(const DRIVER_STATE_ADAPTER *a,HANDLE *out)
{
    HANDLE root=NULL;WCHAR active[33],expected[33],owner[33],path[120];ULONG frozen=0;NTSTATUS status;
    *out=NULL;
    status=Open(Shared,L"StateV2",KEY_READ,FALSE,FALSE,&root);
    if((status==STATUS_OBJECT_NAME_NOT_FOUND || status==STATUS_OBJECT_PATH_NOT_FOUND) &&
       a->AcceptedTransfer.origin!=AMDGPU_TRANSFER_CURRENT)status=STATUS_SUCCESS;
    else if(NT_SUCCESS(status)) {
        status=String(root,L"Active",active,33);
        if(a->AcceptedTransfer.origin==AMDGPU_TRANSFER_CURRENT) {
            Hex(a->AcceptedTransfer.source_generation,expected);
            if(NT_SUCCESS(status) && wcscmp(active,expected))status=STATUS_REVISION_MISMATCH;
            if(NT_SUCCESS(status))status=Number(root,L"Frozen",&frozen);
            if(NT_SUCCESS(status) && frozen!=1)status=STATUS_DEVICE_CONFIGURATION_ERROR;
            if(NT_SUCCESS(status))status=String(root,L"FrozenBy",owner,33);
            Hex(a->AcceptedTransfer.transaction,expected);
            if(NT_SUCCESS(status) && wcscmp(owner,expected))status=STATUS_REVISION_MISMATCH;
        } else if(status==STATUS_OBJECT_NAME_NOT_FOUND)status=STATUS_SUCCESS;
        else if(NT_SUCCESS(status))status=STATUS_REVISION_MISMATCH;
    }
    if(root)ZwClose(root);
    if(!NT_SUCCESS(status))return status;
    if(a->AcceptedTransfer.origin==AMDGPU_TRANSFER_LEGACY)return Open(Parameters,L"",KEY_READ,FALSE,FALSE,out);
    if(a->AcceptedTransfer.origin!=AMDGPU_TRANSFER_CURRENT)return STATUS_SUCCESS;
    Hex(a->AcceptedTransfer.source_generation,expected);
    status=RtlStringCchPrintfW(path,120,L"StateV2\\Generations\\%ws\\Data",expected);
    return NT_SUCCESS(status)?Open(Shared,path,KEY_READ,FALSE,FALSE,out):status;
}
static NTSTATUS RefreshCandidate(DRIVER_STATE_ADAPTER *a)
{
    HANDLE source=NULL;PVOID merged=NULL;unsigned int bytes=0,conflict=~0u;NTSTATUS status=Source(a,&source);
    if(!NT_SUCCESS(status) || !source)return status;
    merged=ExAllocatePool2(POOL_FLAG_PAGED,AMDGPU_TRANSFER_MAX_BYTES,STATE_TAG);
    if(!merged)status=STATUS_INSUFFICIENT_RESOURCES;
    else status=Native(AmdgpuTransferMergeFinal(a->Candidate,a->CandidateBytes,FinalRaw,source,merged,
                                               AMDGPU_TRANSFER_MAX_BYTES,&bytes,&conflict),0);
    ZwClose(source);
    if(NT_SUCCESS(status)) {
        ExFreePoolWithTag(a->Candidate,STATE_TAG);a->Candidate=merged;a->CandidateBytes=bytes;merged=NULL;
        RtlCopyMemory(&a->AcceptedTransfer,a->Candidate,sizeof(a->AcceptedTransfer));
    }
    if(merged)ExFreePoolWithTag(merged,STATE_TAG);
    return status;
}
static NTSTATUS Factory(DRIVER_STATE_ADAPTER *a,HANDLE parameters,HANDLE shared,PCSTR version)
{
    KEY_FULL_INFORMATION info;ULONG needed=0,type=0,bytes=0;HANDLE root=NULL;
    NTSTATUS status;AMDGPU_TRANSFER_HEADER h;PVOID data=NULL;unsigned int used=0;
    UUID id;
    RtlZeroMemory(&h,sizeof(h));
    status=Open(shared,L"StateV2",KEY_READ,FALSE,FALSE,&root);
    if(!NT_SUCCESS(status) && status!=STATUS_OBJECT_NAME_NOT_FOUND && status!=STATUS_OBJECT_PATH_NOT_FOUND)return status;
    // An accepted state is kept. DriverStateInit checks its complete generation
    // and catalog below; a damaged or obsolete generation is never factory reset.
    if(root) {
        status=Read(root,L"Active",&type,&id,sizeof(id),&bytes);
        if(status!=STATUS_OBJECT_NAME_NOT_FOUND) {
            ZwClose(root);return NT_SUCCESS(status) || status==STATUS_BUFFER_TOO_SMALL || status==STATUS_BUFFER_OVERFLOW?
                                STATUS_SUCCESS:status;
        }
    }
    status=ZwQueryKey(parameters,KeyFullInformation,&info,sizeof(info),&needed);
    if(!NT_SUCCESS(status))goto done;
    if(info.Values || info.SubKeys!=1) {status=STATUS_DEVICE_CONFIGURATION_ERROR;goto done;}
    // The exact child was opened/validated already. Any other retained legacy
    // state requires a protected installer snapshot, never guessed defaults.
    status=root?Read(root,L"FactoryTransfer",&type,&h,sizeof(h),&bytes):STATUS_OBJECT_NAME_NOT_FOUND;
    if(status==STATUS_OBJECT_NAME_NOT_FOUND) {
        status=ExUuidCreate(&id);if(!NT_SUCCESS(status))goto done;
        h.origin=AMDGPU_TRANSFER_FRESH;h.board_kind=AMDGPU_BOARD_UNPROVEN;
        RtlCopyMemory(h.transaction,&id,16);RtlCopyMemory(h.catalog,AmdgpuStateCatalogId(),64);
        AmdgpuStateBootToken(SharedUserData->BootId,h.source_boot);
        status=RtlStringCchCopyA(h.destination_version,32,version);if(!NT_SUCCESS(status))goto done;
    } else if(NT_SUCCESS(status) && (type!=REG_BINARY || bytes!=sizeof(h) ||
               h.origin!=AMDGPU_TRANSFER_FRESH || h.board_kind!=AMDGPU_BOARD_UNPROVEN ||
               memcmp(h.destination_version,version,strlen(version)+1)))status=STATUS_DATA_ERROR;
    if(!NT_SUCCESS(status))goto done;
    data=ExAllocatePool2(POOL_FLAG_PAGED,AMDGPU_TRANSFER_MAX_BYTES,STATE_TAG);
    if(!data){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=Native(AmdgpuTransferCapture(&h,Empty,NULL,data,AMDGPU_TRANSFER_MAX_BYTES,&used),0);
    if(NT_SUCCESS(status)) {
        a->Candidate=data;a->CandidateBytes=used;data=NULL;
        RtlCopyMemory(&a->AcceptedTransfer,a->Candidate,sizeof(a->AcceptedTransfer));
        // Keep the original metadata format so an interrupted activation can
        // reuse an existing FactoryTransfer from an earlier driver image.
        a->FactoryReceipt=h;a->FactoryPrepared=TRUE;
    }
done:
    if(data)ExFreePoolWithTag(data,STATE_TAG);
    if(root)ZwClose(root);return status;
}
static NTSTATUS PrepareAdapterFresh(DRIVER_STATE_ADAPTER *a,const unsigned char deviceHash[32])
{
    HANDLE root=NULL;ULONG type=0,bytes=0;NTSTATUS status;AMDGPU_TRANSFER_HEADER h;
    PVOID data=NULL;unsigned int used=0;UUID id;
    RtlZeroMemory(&h,sizeof(h));
    status=DriverStateOpenRootPath(Shared,a->RootPath,FALSE,&root);
    if(!NT_SUCCESS(status) && status!=STATUS_OBJECT_NAME_NOT_FOUND && status!=STATUS_OBJECT_PATH_NOT_FOUND)
        return status;
    status=root?Read(root,L"FactoryTransfer",&type,&h,sizeof(h),&bytes):STATUS_OBJECT_NAME_NOT_FOUND;
    if(status==STATUS_OBJECT_NAME_NOT_FOUND) {
        status=ExUuidCreate(&id);if(!NT_SUCCESS(status))goto done;
        h.origin=AMDGPU_TRANSFER_FRESH;h.board_kind=AMDGPU_BOARD_UNPROVEN;
        RtlCopyMemory(h.transaction,&id,16);RtlCopyMemory(h.device_hash,deviceHash,32);
        RtlCopyMemory(h.catalog,AmdgpuStateCatalogId(),64);
        AmdgpuStateBootToken(SharedUserData->BootId,h.source_boot);
        status=RtlStringCchCopyA(h.destination_version,32,ProductVersion);if(!NT_SUCCESS(status))goto done;
    } else if(NT_SUCCESS(status) && (type!=REG_BINARY || bytes!=sizeof(h) ||
               h.origin!=AMDGPU_TRANSFER_FRESH || h.board_kind!=AMDGPU_BOARD_UNPROVEN ||
               RtlCompareMemory(h.device_hash,deviceHash,32)!=32 ||
               RtlCompareMemory(h.catalog,AmdgpuStateCatalogId(),64)!=64 ||
               memcmp(h.destination_version,ProductVersion,strlen(ProductVersion)+1))) {
        status=STATUS_DATA_ERROR;
    }
    if(!NT_SUCCESS(status))goto done;
    data=ExAllocatePool2(POOL_FLAG_PAGED,AMDGPU_TRANSFER_MAX_BYTES,STATE_TAG);
    if(!data){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=Native(AmdgpuTransferCapture(&h,Empty,NULL,data,AMDGPU_TRANSFER_MAX_BYTES,&used),0);
    if(NT_SUCCESS(status)) {
        if(a->Candidate)ExFreePoolWithTag(a->Candidate,STATE_TAG);
        a->Candidate=data;a->CandidateBytes=used;data=NULL;
        RtlCopyMemory(&a->AcceptedTransfer,a->Candidate,sizeof(a->AcceptedTransfer));
        a->FactoryReceipt=h;a->FactoryPrepared=TRUE;
    }
done:
    if(data)ExFreePoolWithTag(data,STATE_TAG);
    if(root)ZwClose(root);return status;
}
static NTSTATUS PersistFactoryAt(DRIVER_STATE_ADAPTER *a,PCWSTR rootSubpath)
{
    HANDLE root=NULL;AMDGPU_TRANSFER_HEADER stored;WCHAR active[33],expected[33];
    ULONG type=0,bytes=0;UNICODE_STRING name;NTSTATUS status;BOOLEAN published=FALSE;
    if(!a->FactoryPrepared)return STATUS_SUCCESS;
    // DriverEntry only prepares the candidate. StartDevice must persist its
    // identity before any generation write, including on a retry after a
    // failed flush. Create the root path through the transaction's protected
    // DACL helper so even an interrupted commit leaves no unsecured key.
    status=DriverStateOpenRootPath(Shared,rootSubpath,TRUE,&root);
    if(!NT_SUCCESS(status))return status;
    status=String(root,L"Active",active,33);
    if(NT_SUCCESS(status)) {
        Hex(a->FactoryReceipt.transaction,expected);
        if(wcscmp(active,expected)){status=STATUS_REVISION_MISMATCH;goto done;}
        published=TRUE;
    } else if(status!=STATUS_OBJECT_NAME_NOT_FOUND)goto done;
    status=Read(root,L"FactoryTransfer",&type,&stored,sizeof(stored),&bytes);
    if(NT_SUCCESS(status)) {
        if(type!=REG_BINARY || bytes!=sizeof(stored)){status=STATUS_DATA_ERROR;goto done;}
        if(RtlCompareMemory(&stored,&a->FactoryReceipt,sizeof(stored))!=sizeof(stored)) {
            status=STATUS_REVISION_MISMATCH;goto done;
        }
    } else if(status==STATUS_OBJECT_NAME_NOT_FOUND && !published) {
        RtlInitUnicodeString(&name,L"FactoryTransfer");
        status=ZwSetValueKey(root,&name,0,REG_BINARY,&a->FactoryReceipt,sizeof(a->FactoryReceipt));
    }
    if(NT_SUCCESS(status))status=ZwFlushKey(root);
done:
    ZwClose(root);return status;
}
static NTSTATUS Bootstrap(DRIVER_STATE_ADAPTER *a,HANDLE parameters,HANDLE shared)
{
    PVOID captured=NULL;ULONG bytes=0;
    AMDGPU_TRANSFER_HEADER h;WCHAR package[32];unsigned char boot[16];NTSTATUS status;
    status=String(Defaults,L"PackageProductVersion",package,32);if(!NT_SUCCESS(status))return status;
    if(!Narrow(package,ProductVersion,32))return STATUS_DATA_ERROR;
    status=DriverStateReadHandoff(&captured,&bytes);
    if(status==STATUS_OBJECT_NAME_NOT_FOUND || status==STATUS_OBJECT_PATH_NOT_FOUND) {
        status=Factory(a,parameters,shared,ProductVersion);
        return NT_SUCCESS(status) && !a->Candidate?LoadActiveAt(a,L"StateV2",FALSE):status;
    }
    if(!NT_SUCCESS(status))return status;
    status=Native(AmdgpuTransferCheck(captured,bytes,&h),0);if(!NT_SUCCESS(status))goto done;
    if(strcmp(h.destination_version,ProductVersion)){status=STATUS_REVISION_MISMATCH;goto done;}
    AmdgpuStateBootToken(SharedUserData->BootId,boot);
    if(h.origin==AMDGPU_TRANSFER_LEGACY && RtlCompareMemory(boot,h.source_boot,16)==16) {
        status=STATUS_DEVICE_CONFIGURATION_ERROR;goto done;
    }
    // Once activated, a leftover handoff is merely an idempotence receipt. Read
    // current choices without re-importing its early snapshot or needing source.
    status=LoadActiveAt(a,L"StateV2",h.origin==AMDGPU_TRANSFER_CURRENT);
    if(NT_SUCCESS(status) && !a->ForeignActive && RtlCompareMemory(h.transaction,a->AcceptedTransfer.transaction,16)==16) {
        if(RtlCompareMemory(h.device_hash,a->AcceptedTransfer.device_hash,32)!=32)status=STATUS_REVISION_MISMATCH;
        goto done;
    }
    // A CURRENT source may belong to the previous product version; Source checks
    // its pointer/freeze. Other read errors never become a fresh initialization.
    if(!NT_SUCCESS(status) && (a->HasActive || (status!=STATUS_OBJECT_NAME_NOT_FOUND && status!=STATUS_OBJECT_PATH_NOT_FOUND)))goto done;
    CloseActiveAdapter(a);a->AcceptedTransfer=h;
    a->Candidate=ExAllocatePool2(POOL_FLAG_PAGED,bytes,STATE_TAG);
    if(!a->Candidate){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    RtlCopyMemory(a->Candidate,captured,bytes);a->CandidateBytes=bytes;
    status=RefreshCandidate(a);
done:
    DriverStateFreeHandoff(captured);return status;
}

static NTSTATUS ValidateInputsAdapter(DRIVER_STATE_ADAPTER *a)
{
    ULONG i,capacity=4;PVOID data;NTSTATUS status=STATUS_SUCCESS;
    for(i=0;i<AmdgpuStateCount();i++) {
        const AMDGPU_STATE_SPEC *spec=AmdgpuStateAt(i);
        if(spec->kind!=AMDGPU_STATE_VOLATILE && (spec->kind==AMDGPU_STATE_SETTING || spec->group!=AMDGPU_STATE_GROUP_NONE)) {
            if(spec->max_bytes>262144)return STATUS_INVALID_BUFFER_SIZE;
            if(spec->max_bytes>capacity)capacity=spec->max_bytes;
        }
    }
    data=ExAllocatePool2(POOL_FLAG_PAGED,capacity,STATE_TAG);if(!data)return STATUS_INSUFFICIENT_RESOURCES;
    InterlockedExchange(&a->InvalidGroups,0);
    for(i=0;i<AmdgpuStateCount();i++) {
        const AMDGPU_STATE_SPEC *spec=AmdgpuStateAt(i);AMDGPU_STATE_VALUE value;
        if(spec->kind==AMDGPU_STATE_VOLATILE || (spec->kind!=AMDGPU_STATE_SETTING && spec->group==AMDGPU_STATE_GROUP_NONE))continue;
        status=QueryAdapterUnlocked(a,spec,spec->kind==AMDGPU_STATE_SETTING?AMDGPU_STATE_QUERY_EFFECTIVE:AMDGPU_STATE_READ_RECORD,
                                    &value,data,capacity);
        if(status==STATUS_OBJECT_NAME_NOT_FOUND)continue;
        if(!NT_SUCCESS(status)) {
            if(spec->group==AMDGPU_STATE_GROUP_NONE)break;
            InterlockedOr(&a->InvalidGroups,1u<<spec->group);
        }
        status=STATUS_SUCCESS;
    }
    ExFreePoolWithTag(data,STATE_TAG);return status==STATUS_OBJECT_NAME_NOT_FOUND?STATUS_SUCCESS:status;
}

void DriverStateAdapterInit(DRIVER_STATE_ADAPTER *adapter)
{
    if(adapter)RtlZeroMemory(adapter,sizeof(*adapter));
}

NTSTATUS DriverStateInit(PDRIVER_OBJECT driver)
{
    WCHAR catalog[65],expected[65];ULONG schema=0;AMDGPU_STATE_VALUE value;NTSTATUS status;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !PsIsSystemThread(PsGetCurrentThread())) return STATUS_INVALID_DEVICE_STATE;
    if(Initialized) return STATUS_INVALID_DEVICE_STATE;
    ExInitializeRundownProtection(&Readers);KeInitializeMutex(&StateLock,0);Initialized=TRUE;
    DriverStateAdapterInit(&PrimaryAdapter);
    status=IoOpenDriverRegistryKey(driver,DriverRegKeyParameters,KEY_READ,0,&Parameters);
    if(!NT_SUCCESS(status)) goto done;
    status=Open(Parameters,L"DefaultsV2",KEY_READ,FALSE,FALSE,&Defaults);
    if(!NT_SUCCESS(status)) goto done;
    status=Number(Defaults,L"Schema",&schema);
    if(!NT_SUCCESS(status) || schema!=AmdgpuStateSchema()) { status=STATUS_REVISION_MISMATCH; goto done; }
    Wide(AmdgpuStateCatalogId(),expected,65);
    status=String(Defaults,L"CatalogId",catalog,65);
    if(!NT_SUCCESS(status)) goto done;
    if(wcscmp(catalog,expected)) { status=STATUS_REVISION_MISMATCH; goto done; }
    status=IoOpenDriverRegistryKey(driver,DriverRegKeySharedPersistentState,KEY_READ|KEY_WRITE|WRITE_DAC,0,&Shared);
    if(!NT_SUCCESS(status)) goto done;
    status=SharedRootReadAccess(Shared);
    if(!NT_SUCCESS(status)) goto done;
    status=Bootstrap(&PrimaryAdapter,Parameters,Shared);
    if(!NT_SUCCESS(status)) goto done;
    status=ValidateInputsAdapter(&PrimaryAdapter);if(!NT_SUCCESS(status))goto done;
    status=QueryAdapterUnlocked(&PrimaryAdapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&EntryFullWddm,4);
    if(!NT_SUCCESS(status))goto done;
    // DriverEntry may read its early gate, but only StartDevice can publish/mutate.
    InterlockedExchange(&Prepared,1);status=STATUS_SUCCESS;
done:
    if(!NT_SUCCESS(status)) DriverStateClose();
    return status;
}
void DriverStateClose(void)
{
    if(!Initialized) return;
    InterlockedExchange(&PrimaryAdapter.Ready,0);
    InterlockedExchange(&Prepared,0);
    ExWaitForRundownProtectionRelease(&Readers);
    CloseAdapterFull(&PrimaryAdapter);
    if(Defaults) ZwClose(Defaults); Defaults=NULL;
    if(Parameters)ZwClose(Parameters);Parameters=NULL;
    if(Shared)ZwClose(Shared);Shared=NULL;
    Initialized=FALSE;
}
static BOOLEAN Acquire(void)
{
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&Prepared,0,0) ||
       !ExAcquireRundownProtection(&Readers))return FALSE;
    (void)KeWaitForSingleObject(&StateLock,Executive,KernelMode,FALSE,NULL);
    return TRUE;
}
static void Release(void)
{ KeReleaseMutex(&StateLock,FALSE);ExReleaseRundownProtection(&Readers); }
void DriverStateAdapterClose(DRIVER_STATE_ADAPTER *adapter)
{
    if(!adapter || adapter==&PrimaryAdapter || KeGetCurrentIrql()!=PASSIVE_LEVEL)return;
    if(Acquire()){CloseAdapterFull(adapter);Release();}
    else if(!Initialized)CloseAdapterFull(adapter);
}
void DriverStateAdapterSetBoardAllowed(DRIVER_STATE_ADAPTER *adapter,BOOLEAN allowed)
{
    if(!adapter)return;
    InterlockedExchange(&adapter->BoardAllowed,allowed?1:0);
}
void DriverStateSetBoardAllowed(BOOLEAN allowed)
{
    DriverStateAdapterSetBoardAllowed(&PrimaryAdapter,allowed);
}
NTSTATUS DriverStateAdapterReceipt(DRIVER_STATE_ADAPTER *adapter,AMDGPU_TRANSFER_HEADER *receipt)
{
    if(!adapter || !receipt)return STATUS_INVALID_PARAMETER;
    if(!Acquire())return STATUS_INVALID_DEVICE_STATE;
    if(adapter!=&PrimaryAdapter && !DriverStateAdapterReady(adapter)){Release();return STATUS_INVALID_DEVICE_STATE;}
    *receipt=adapter->AcceptedTransfer;Release();return STATUS_SUCCESS;
}
NTSTATUS DriverStateReceipt(AMDGPU_TRANSFER_HEADER *receipt)
{ return DriverStateAdapterReceipt(&PrimaryAdapter,receipt); }

NTSTATUS DriverStateAdapterActivate(DRIVER_STATE_ADAPTER *adapter,const unsigned char deviceHash[32])
{
    unsigned char boot[16];ULONG full=0;AMDGPU_STATE_VALUE value;NTSTATUS status;
    BOOLEAN published=FALSE;
    if(!adapter || !deviceHash || !PsIsSystemThread(PsGetCurrentThread()))return STATUS_INVALID_DEVICE_STATE;
    if(!Acquire())return STATUS_INVALID_DEVICE_STATE;
    AmdgpuStateBootToken(SharedUserData->BootId,boot);
    if(adapter!=&PrimaryAdapter) {
        WCHAR rootPath[BC250_STATE_ADAPTER_SUBPATH_CHARS];
        if(!Bc250StateAdapterSubpath(deviceHash,rootPath)){status=STATUS_INVALID_PARAMETER;goto done;}
        if(DriverStateAdapterReady(adapter)) {
            status=RtlCompareMemory(adapter->DeviceHash,deviceHash,32)==32?STATUS_SUCCESS:STATUS_REVISION_MISMATCH;
            goto done;
        }
        CloseAdapterFull(adapter);
        RtlCopyMemory(adapter->RootPath,rootPath,sizeof(rootPath));
        RtlCopyMemory(adapter->DeviceHash,deviceHash,32);
        status=LoadActiveAt(adapter,adapter->RootPath,FALSE);
        if(NT_SUCCESS(status)) {
            status=Native(AmdgpuTransferBind(&adapter->AcceptedTransfer,deviceHash,
                                             adapter->AcceptedTransfer.transaction,boot,ProductVersion),0);
            if(!NT_SUCCESS(status))goto adapter_fail;
            status=ValidateInputsAdapter(adapter);if(!NT_SUCCESS(status))goto adapter_fail;
            status=QueryAdapterUnlocked(adapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&full,4);
            if(!NT_SUCCESS(status))goto adapter_fail;
            if(full!=EntryFullWddm){status=STATUS_REVISION_MISMATCH;goto adapter_fail;}
            status=DriverStateFinishAcceptedAt(Shared,adapter->RootPath,&adapter->AcceptedTransfer);
            if(!NT_SUCCESS(status))goto adapter_fail;
        } else if(!adapter->HasActive &&
                  (status==STATUS_OBJECT_NAME_NOT_FOUND || status==STATUS_OBJECT_PATH_NOT_FOUND)) {
            status=PrepareAdapterFresh(adapter,deviceHash);if(!NT_SUCCESS(status))goto adapter_fail;
            status=ValidateInputsAdapter(adapter);if(!NT_SUCCESS(status))goto adapter_fail;
            status=QueryAdapterUnlocked(adapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&full,4);
            if(!NT_SUCCESS(status))goto adapter_fail;
            if(full!=EntryFullWddm){status=STATUS_REVISION_MISMATCH;goto adapter_fail;}
            status=PersistFactoryAt(adapter,adapter->RootPath);if(!NT_SUCCESS(status))goto adapter_fail;
            status=DriverStateCommitTransferAt(Shared,adapter->RootPath,adapter->Candidate,adapter->CandidateBytes);
            if(!NT_SUCCESS(status))goto adapter_fail;
            ExFreePoolWithTag(adapter->Candidate,STATE_TAG);adapter->Candidate=NULL;adapter->CandidateBytes=0;
            adapter->FactoryPrepared=FALSE;
            status=LoadActiveAt(adapter,adapter->RootPath,FALSE);if(!NT_SUCCESS(status))goto adapter_fail;
            status=Native(AmdgpuTransferBind(&adapter->AcceptedTransfer,deviceHash,
                                             adapter->AcceptedTransfer.transaction,boot,ProductVersion),0);
            if(!NT_SUCCESS(status))goto adapter_fail;
            status=ValidateInputsAdapter(adapter);if(!NT_SUCCESS(status))goto adapter_fail;
            status=QueryAdapterUnlocked(adapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&full,4);
            if(!NT_SUCCESS(status))goto adapter_fail;
            if(full!=EntryFullWddm){status=STATUS_REVISION_MISMATCH;goto adapter_fail;}
        } else {
            goto adapter_fail;
        }
        status=Open(adapter->Root,L"Volatile",KEY_READ|KEY_WRITE,TRUE,TRUE,&adapter->Volatile);
        if(!NT_SUCCESS(status))goto adapter_fail;
        InterlockedExchange(&adapter->Ready,1);
        goto done;
adapter_fail:
        CloseAdapterFull(adapter);
        goto done;
    }
    status=Native(AmdgpuTransferBind(&adapter->AcceptedTransfer,deviceHash,adapter->AcceptedTransfer.transaction,boot,ProductVersion),0);
    if(!NT_SUCCESS(status) || DriverStateAdapterReady(adapter))goto done;
    if(adapter->Candidate) {
        HANDLE root=NULL;WCHAR active[33],expected[33];
        status=Open(Shared,L"StateV2",KEY_READ,FALSE,FALSE,&root);
        if(NT_SUCCESS(status)) {
            status=String(root,L"Active",active,33);ZwClose(root);
            Hex(adapter->AcceptedTransfer.transaction,expected);
            published=NT_SUCCESS(status) && !wcscmp(active,expected);
        }
        if(!published){status=RefreshCandidate(adapter);if(!NT_SUCCESS(status))goto done;}
    }
    status=ValidateInputsAdapter(adapter);if(!NT_SUCCESS(status))goto done;
    status=QueryAdapterUnlocked(adapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&full,4);
    if(!NT_SUCCESS(status))goto done;
    if(full!=EntryFullWddm){status=STATUS_REVISION_MISMATCH;goto done;}
    if(adapter->Candidate) {
        status=PersistFactoryAt(adapter,L"StateV2");if(!NT_SUCCESS(status))goto done;
        status=DriverStateCommitTransfer(Shared,adapter->Candidate,adapter->CandidateBytes);if(!NT_SUCCESS(status))goto done;
        // Keep the candidate through any commit failure, including a lost Active
        // flush. Commit's idempotent path will never replay current user choices.
        ExFreePoolWithTag(adapter->Candidate,STATE_TAG);adapter->Candidate=NULL;adapter->CandidateBytes=0;
        adapter->FactoryPrepared=FALSE;
        status=LoadActiveAt(adapter,L"StateV2",FALSE);if(!NT_SUCCESS(status))goto done;
        status=ValidateInputsAdapter(adapter);if(!NT_SUCCESS(status))goto done;
        status=QueryAdapterUnlocked(adapter,AmdgpuStateFind("","EnableFullWddm"),AMDGPU_STATE_QUERY_EFFECTIVE,&value,&full,4);
        if(!NT_SUCCESS(status))goto done;
        if(full!=EntryFullWddm){status=STATUS_REVISION_MISMATCH;goto done;}
    } else {
        status=DriverStateFinishAccepted(Shared,&adapter->AcceptedTransfer);if(!NT_SUCCESS(status))goto done;
    }
    status=Open(adapter->Root,L"Volatile",KEY_READ|KEY_WRITE,TRUE,TRUE,&adapter->Volatile);
    if(NT_SUCCESS(status))InterlockedExchange(&adapter->Ready,1);
done:
    Release();return status;
}
NTSTATUS DriverStateActivate(const unsigned char deviceHash[32])
{ return DriverStateAdapterActivate(&PrimaryAdapter,deviceHash); }

NTSTATUS DriverStateAdapterConsumeBoardSeed(DRIVER_STATE_ADAPTER *adapter,BOOLEAN *first)
{
    HANDLE metadata=NULL;ULONG consumed=0;UNICODE_STRING name;NTSTATUS status;
    if(!adapter || !first)return STATUS_INVALID_PARAMETER;*first=FALSE;
    if(!PsIsSystemThread(PsGetCurrentThread()) || !Acquire())return STATUS_INVALID_DEVICE_STATE;
    if(!DriverStateAdapterReady(adapter)){status=STATUS_INVALID_DEVICE_STATE;goto done;}
    // Current/archive receipts inherit an existing board store, never authority
    // to recreate a baseline which disappeared after a previous hardware write.
    if(adapter->AcceptedTransfer.origin!=AMDGPU_TRANSFER_FRESH && adapter->AcceptedTransfer.origin!=AMDGPU_TRANSFER_LEGACY) {
        status=STATUS_SUCCESS;goto done;
    }
    status=Open(adapter->Generation,L"Migration",KEY_READ|KEY_WRITE,FALSE,FALSE,&metadata);
    if(!NT_SUCCESS(status))goto done;
    status=Number(metadata,L"BoardSeedConsumed",&consumed);
    if(NT_SUCCESS(status)) {
        if(consumed!=1)status=STATUS_DATA_ERROR;
    } else if(status==STATUS_OBJECT_NAME_NOT_FOUND) {
        consumed=1;RtlInitUnicodeString(&name,L"BoardSeedConsumed");
        status=ZwSetValueKey(metadata,&name,0,REG_DWORD,&consumed,4);
        if(NT_SUCCESS(status))status=ZwFlushKey(metadata);
        if(NT_SUCCESS(status))*first=TRUE;
    }
done:
    if(metadata)ZwClose(metadata);Release();return status;
}
NTSTATUS DriverStateConsumeBoardSeed(BOOLEAN *first)
{ return DriverStateAdapterConsumeBoardSeed(&PrimaryAdapter,first); }

NTSTATUS DriverStateAdapterOpenData(DRIVER_STATE_ADAPTER *adapter,PHANDLE key)
{
    NTSTATUS status;
    if(!adapter || !key) return STATUS_INVALID_PARAMETER;
    *key=NULL;
    if(!Acquire()) return STATUS_INVALID_DEVICE_STATE;
    status=DriverStateAdapterReady(adapter)?Open(adapter->Data,L"",KEY_READ|KEY_WRITE,FALSE,FALSE,key):STATUS_INVALID_DEVICE_STATE;
    Release();return status;
}
NTSTATUS DriverStateOpenData(PHANDLE key)
{ return DriverStateAdapterOpenData(&PrimaryAdapter,key); }

NTSTATUS DriverStateAdapterOpenVolatile(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,BOOLEAN create,PHANDLE key)
{
    NTSTATUS status;
    if(!adapter || !key) return STATUS_INVALID_PARAMETER;
    *key=NULL;
    if(!Acquire()) return STATUS_INVALID_DEVICE_STATE;
    status=DriverStateAdapterReady(adapter)?Open(adapter->Volatile,child,create?KEY_READ|KEY_WRITE:KEY_READ,create,TRUE,key):STATUS_INVALID_DEVICE_STATE;
    Release();return status;
}
NTSTATUS DriverStateOpenVolatile(PCWSTR child,BOOLEAN create,PHANDLE key)
{ return DriverStateAdapterOpenVolatile(&PrimaryAdapter,child,create,key); }

NTSTATUS DriverStateAdapterQuery(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,PCWSTR name,ULONG mode,
    AMDGPU_STATE_VALUE *value,PVOID data,ULONG capacity)
{
    char path[128],item[128]; const AMDGPU_STATE_SPEC *spec; NTSTATUS status;
    if(!adapter || !value || !Narrow(child,path,128) || !Narrow(name,item,128)) return STATUS_INVALID_PARAMETER;
    if(!Acquire()) return STATUS_INVALID_DEVICE_STATE;
    if(adapter!=&PrimaryAdapter && !DriverStateAdapterReady(adapter)){Release();return STATUS_INVALID_DEVICE_STATE;}
    spec=AmdgpuStateFind(path,item);
    status=QueryAdapterUnlocked(adapter,spec,mode,value,data,capacity);
    if(NT_SUCCESS(status))ApplyBoardGate(adapter,spec,mode,value,data);
    Release();return status;
}

// How to ask for what is stored for this value itself. A setting then answers without its default.
static ULONG StoredMode(const AMDGPU_STATE_SPEC *spec)
{ return spec->kind==AMDGPU_STATE_SETTING?AMDGPU_STATE_QUERY_OVERRIDE:AMDGPU_STATE_READ_RECORD; }

NTSTATUS DriverStateAdapterNumber(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,PCWSTR name,BOOLEAN effective,ULONG *out)
{
    char path[128],item[128];const AMDGPU_STATE_SPEC *spec;AMDGPU_STATE_VALUE value;ULONG mode;NTSTATUS status;
    if(!adapter || !out || !Narrow(child,path,128) || !Narrow(name,item,128))return STATUS_INVALID_PARAMETER;
    *out=0;spec=AmdgpuStateFind(path,item);
    if(!spec || spec->type!=AMDGPU_STATE_DWORD)return STATUS_INVALID_PARAMETER;
    if(!Acquire())return STATUS_INVALID_DEVICE_STATE;
    if(adapter!=&PrimaryAdapter && !DriverStateAdapterReady(adapter)){Release();return STATUS_INVALID_DEVICE_STATE;}
    if(spec->kind==AMDGPU_STATE_SETTING && !DriverStateAdapterGroupEnabled(adapter,spec->group))status=STATUS_DEVICE_CONFIGURATION_ERROR;
    else {
        mode=effective && spec->kind==AMDGPU_STATE_SETTING?AMDGPU_STATE_QUERY_EFFECTIVE:StoredMode(spec);
        status=QueryAdapterUnlocked(adapter,spec,mode,&value,out,4);
        if(!NT_SUCCESS(status) && status!=STATUS_OBJECT_NAME_NOT_FOUND && spec->group!=AMDGPU_STATE_GROUP_NONE)
            InterlockedOr(&adapter->InvalidGroups,1u<<spec->group);
        else if(NT_SUCCESS(status))
            ApplyBoardGate(adapter,spec,mode,&value,out);
    }
    if(!NT_SUCCESS(status))*out=0;
    Release();return status;
}
NTSTATUS DriverStateNumber(PCWSTR child,PCWSTR name,BOOLEAN effective,ULONG *out)
{ return DriverStateAdapterNumber(&PrimaryAdapter,child,name,effective,out); }
BOOLEAN DriverStateAbsent(PCWSTR name)
{
    char item[128];const AMDGPU_STATE_SPEC *spec=NULL;AMDGPU_STATE_VALUE value;ULONG data;
    if(Narrow(name,item,128))spec=AmdgpuStateFind("",item);
    return spec && DriverStateAdapterQuery(&PrimaryAdapter,L"",name,StoredMode(spec),&value,&data,sizeof(data))==STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS ChangeAdapter(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,PCWSTR name,ULONG type,
    const void *data,ULONG bytes,BOOLEAN clear)
{
    char path[128],item[128]; const AMDGPU_STATE_SPEC *spec; HANDLE key=NULL; UNICODE_STRING value;
    NTSTATUS status; ULONG valid;
    if(!adapter || !Narrow(child,path,128) || !Narrow(name,item,128)) return STATUS_INVALID_PARAMETER;
    spec=AmdgpuStateFind(path,item);
    if(!spec) return STATUS_INVALID_PARAMETER;
    if(!clear) {
        valid=AmdgpuStateMayWrite(spec,1,1,type,data,bytes);
        if(valid!=AMDGPU_STATE_OK) return Native(valid,0);
    }
    if(!Acquire()) return STATUS_INVALID_DEVICE_STATE;
    if(!DriverStateAdapterReady(adapter)){Release();return STATUS_INVALID_DEVICE_STATE;}
    status=Open(spec->kind==AMDGPU_STATE_VOLATILE?adapter->Volatile:adapter->Data,child,KEY_READ|KEY_WRITE,
                TRUE,spec->kind==AMDGPU_STATE_VOLATILE,&key);
    if(NT_SUCCESS(status)) {
        RtlInitUnicodeString(&value,name);
        status=clear?ZwDeleteValueKey(key,&value):ZwSetValueKey(key,&value,0,type,(PVOID)data,bytes);
        if(clear && status==STATUS_OBJECT_NAME_NOT_FOUND) status=STATUS_SUCCESS;
        if(NT_SUCCESS(status) && spec->kind!=AMDGPU_STATE_VOLATILE) status=ZwFlushKey(key);
        ZwClose(key);
    }
    Release();return status;
}
NTSTATUS DriverStateAdapterSet(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,PCWSTR name,ULONG type,
    const void *data,ULONG bytes)
{ return ChangeAdapter(adapter,child,name,type,data,bytes,FALSE); }
NTSTATUS DriverStateAdapterClear(DRIVER_STATE_ADAPTER *adapter,PCWSTR child,PCWSTR name)
{ return ChangeAdapter(adapter,child,name,0,NULL,0,TRUE); }
NTSTATUS DriverStateSet(PCWSTR child,PCWSTR name,ULONG type,const void *data,ULONG bytes)
{ return DriverStateAdapterSet(&PrimaryAdapter,child,name,type,data,bytes); }
NTSTATUS DriverStateClear(PCWSTR child,PCWSTR name)
{ return DriverStateAdapterClear(&PrimaryAdapter,child,name); }
