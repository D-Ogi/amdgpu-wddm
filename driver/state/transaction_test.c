/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The production kernel commit code with a fault-injected registry. Real Windows
// ACL routines validate private children; no installed registry is accessed.
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include "transfer.h"
typedef LONG NTSTATUS;
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_SUCCESS 0
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xc0000034L)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xc0000001L)
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000dL)
#endif
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xc0000184L)
#define STATUS_DATA_ERROR ((NTSTATUS)0xc000003eL)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xc0000059L)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182L)
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xc0000024L)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xc0000023L)
#define PASSIVE_LEVEL 0
#define OBJ_KERNEL_HANDLE 0x200
#define OBJ_CASE_INSENSITIVE 0x40
#define KeyValuePartialInformation 2
typedef struct { USHORT Length,MaximumLength;PWSTR Buffer; } UNICODE_STRING,*PUNICODE_STRING;
typedef struct { ULONG Attributes;UNICODE_STRING *Name;HANDLE Root;PSECURITY_DESCRIPTOR Security; } OBJECT_ATTRIBUTES;
typedef struct { ULONG TitleIndex,Type,DataLength;UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION,*PKEY_VALUE_PARTIAL_INFORMATION;
#define InitializeObjectAttributes(a,n,f,r,s) do{(a)->Attributes=(f);(a)->Name=(n);(a)->Root=(r);(a)->Security=(s);}while(0)
static void RtlInitUnicodeString(UNICODE_STRING *out,PCWSTR in) {out->Buffer=(PWSTR)in;out->Length=(USHORT)(2*wcslen(in));out->MaximumLength=out->Length+2;}
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define RtlCopyMemory(d,s,n) memcpy((d),(s),(n))
#define RtlCompareMemory(a,b,n) (memcmp((a),(b),(n))?0:(n))
#define RtlCreateSecurityDescriptor(s,r) (Built(InitializeSecurityDescriptor(s,r))?0:STATUS_UNSUCCESSFUL)
#define RtlCreateAcl(a,n,r) (Built(InitializeAcl(a,n,r))?0:STATUS_UNSUCCESSFUL)
#define RtlAddAccessAllowedAceEx(a,r,f,m,s) (Built(AddAccessAllowedAceEx(a,r,f,m,s))?0:STATUS_UNSUCCESSFUL)
#define RtlSetDaclSecurityDescriptor(s,p,a,d) (Built(SetSecurityDescriptorDacl(s,p,a,d))?0:STATUS_UNSUCCESSFUL)
#define RtlSetOwnerSecurityDescriptor(s,o,d) (Built(SetSecurityDescriptorOwner(s,o,d))?0:STATUS_UNSUCCESSFUL)
static unsigned int checks,failures,call,fail_at,irql,system_thread=1,thaw_before_activate,fail_active_flush;
#define CHECK(x) do{++checks;if(!(x)){++failures;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static int Fault(void) {return ++call==fail_at;}
// Another writer moves the pointer: after the last data flush of a commit, or when the root is closed.
static PCWSTR active_before_activate,active_after_close;
// The steps that build a security descriptor have a count of their own.
static unsigned int parts,fail_part;
static int Built(BOOL done) {return ++parts!=fail_part && done;}
static UCHAR KeGetCurrentIrql(void) {return (UCHAR)irql;}
static PVOID PsGetCurrentThread(void) {return (PVOID)1;}
static BOOLEAN PsIsSystemThread(PVOID thread) {(void)thread;return (BOOLEAN)system_thread;}
typedef struct key {unsigned parent,handles,private_acl,hidden;WCHAR name[128];} KEY;
typedef struct val {unsigned key,type,bytes;WCHAR name[128];BYTE data[512];} VAL;
typedef struct hive {KEY keys[96];VAL values[96];unsigned keys_count,values_count;} HIVE;
static HIVE memory,durable;
static unsigned Id(HANDLE h) {return (unsigned)(uintptr_t)h;}
static unsigned FindKey(unsigned parent,PCWSTR name)
{unsigned i;if(!name[0])return parent;for(i=2;i<memory.keys_count;i++)if(memory.keys[i].parent==parent && !wcscmp(memory.keys[i].name,name))return i;return 0;}
static unsigned FindValue(unsigned key,PCWSTR name)
{unsigned i;for(i=1;i<memory.values_count;i++)if(memory.values[i].key==key && !wcscmp(memory.values[i].name,name))return i;return 0;}
// Who may open a state key: the system, the administrators, and the users for reading. A private key leaves the
// users out and gives the administrators the reading only. Returns 1 for a private key.
static unsigned Security(PSECURITY_DESCRIPTOR sd)
{
    static const WELL_KNOWN_SID_TYPE who[3]={WinLocalSystemSid,WinBuiltinAdministratorsSid,WinBuiltinUsersSid};
    PACL acl=NULL;PSID owner=NULL;BOOL present=FALSE,def;BYTE sid[SECURITY_MAX_SID_SIZE];DWORD i;unsigned hidden;
    CHECK(GetSecurityDescriptorOwner(sd,&owner,&def));CHECK(GetSecurityDescriptorDacl(sd,&present,&acl,&def));
    CHECK(present && acl && (acl->AceCount==2 || acl->AceCount==3) && (((SECURITY_DESCRIPTOR*)sd)->Control&SE_DACL_PROTECTED));
    if(!acl)return 0;
    hidden=acl->AceCount==2;
    for(i=0;i<acl->AceCount && i<3;i++) {
        ACCESS_ALLOWED_ACE *ace=NULL;DWORD bytes=sizeof(sid);
        CHECK(GetAce(acl,i,(void**)&ace) && CreateWellKnownSid(who[i],NULL,sid,&bytes));if(!ace)return hidden;
        if(!i)CHECK(EqualSid(owner,sid));
        CHECK(ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE && ace->Header.AceFlags==CONTAINER_INHERIT_ACE);
        CHECK(EqualSid(&ace->SidStart,sid));
        CHECK(ace->Mask==(DWORD)(i==0 || (i==1 && !hidden)?KEY_ALL_ACCESS:KEY_READ));
    }
    return hidden;
}
static NTSTATUS ZwCreateKey(PHANDLE out,ACCESS_MASK access,OBJECT_ATTRIBUTES *oa,ULONG title,PUNICODE_STRING cls,ULONG options,PULONG disposition)
{
    unsigned parent=Id(oa->Root),id;
    (void)access;(void)cls;(void)disposition;CHECK(!title);
    CHECK(parent && parent<memory.keys_count);CHECK(options==REG_OPTION_NON_VOLATILE);
    CHECK(oa->Attributes==(OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE));
    if(Fault())return STATUS_UNSUCCESSFUL;
    id=FindKey(parent,oa->Name->Buffer);
    if(!id){id=memory.keys_count++;CHECK(id<96);if(id>=96)return STATUS_UNSUCCESSFUL;
        memory.keys[id].parent=parent;wcscpy_s(memory.keys[id].name,128,oa->Name->Buffer);
        // A key that is there already keeps its own security.
        if(oa->Security){memory.keys[id].hidden=Security(oa->Security);memory.keys[id].private_acl=1;}}
    memory.keys[id].handles++;*out=(HANDLE)(uintptr_t)id;return 0;
}
static NTSTATUS ZwOpenKey(PHANDLE out,ACCESS_MASK access,OBJECT_ATTRIBUTES *oa)
{
    unsigned id;(void)access;if(Fault())return STATUS_UNSUCCESSFUL;
    id=FindKey(Id(oa->Root),oa->Name->Buffer);if(!id)return STATUS_OBJECT_NAME_NOT_FOUND;
    memory.keys[id].handles++;*out=(HANDLE)(uintptr_t)id;return 0;
}
static NTSTATUS ZwSetSecurityObject(HANDLE key,SECURITY_INFORMATION info,PSECURITY_DESCRIPTOR sd)
{CHECK(info==(OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION));
 if(Fault())return STATUS_UNSUCCESSFUL;memory.keys[Id(key)].hidden=Security(sd);memory.keys[Id(key)].private_acl=1;return 0;}
static NTSTATUS ZwSetValueKey(HANDLE key,UNICODE_STRING *name,ULONG title,ULONG type,PVOID data,ULONG bytes)
{
    unsigned i;CHECK(!title);if(Fault())return STATUS_UNSUCCESSFUL;
    i=FindValue(Id(key),name->Buffer);
    if(!i){i=memory.values_count++;CHECK(i<96);if(i>=96)return STATUS_UNSUCCESSFUL;}
    CHECK(bytes<=512);if(bytes>512)return STATUS_UNSUCCESSFUL;
    memory.values[i].key=Id(key);memory.values[i].type=type;memory.values[i].bytes=bytes;
    wcscpy_s(memory.values[i].name,128,name->Buffer);memcpy(memory.values[i].data,data,bytes);return 0;
}
static NTSTATUS ZwQueryValueKey(HANDLE key,UNICODE_STRING *name,ULONG kind,PVOID data,ULONG capacity,PULONG needed)
{
    unsigned i;PKEY_VALUE_PARTIAL_INFORMATION info=data;(void)kind;if(Fault())return STATUS_UNSUCCESSFUL;
    i=FindValue(Id(key),name->Buffer);if(!i)return STATUS_OBJECT_NAME_NOT_FOUND;
    *needed=(ULONG)FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data)+memory.values[i].bytes;
    if(*needed>capacity)return STATUS_BUFFER_TOO_SMALL;
    info->Type=memory.values[i].type;info->DataLength=memory.values[i].bytes;
    memcpy(info->Data,memory.values[i].data,info->DataLength);return 0;
}
static NTSTATUS ZwDeleteValueKey(HANDLE key,UNICODE_STRING *name)
{unsigned i;if(Fault())return STATUS_UNSUCCESSFUL;i=FindValue(Id(key),name->Buffer);if(!i)return STATUS_OBJECT_NAME_NOT_FOUND;memory.values[i].key=0;return 0;}
static NTSTATUS ZwFlushKey(HANDLE key)
{
    unsigned root=FindKey(1,L"StateV2"),v;
    if(Fault())return STATUS_UNSUCCESSFUL;
    if(thaw_before_activate && FindValue(Id(key),L"Ready")) {
        v=FindValue(root,L"Frozen");CHECK(v!=0);*(DWORD*)memory.values[v].data=0;thaw_before_activate=0;
    }
    v=FindValue(root,L"Active");
    if(active_before_activate && FindValue(Id(key),L"Ready")) {
        CHECK(v!=0);memcpy(memory.values[v].data,active_before_activate,33*sizeof(WCHAR));active_before_activate=NULL;
    }
    if(fail_active_flush && Id(key)==root && v && ((WCHAR*)memory.values[v].data)[1]==L'2') {
        fail_active_flush=0;return STATUS_UNSUCCESSFUL;
    }
    durable=memory;return 0;
}
// After the step that fails, each close fails too, with another status: the caller must report the first failure.
static NTSTATUS ZwClose(HANDLE key)
{
    CHECK(memory.keys[Id(key)].handles);memory.keys[Id(key)].handles--;
    if(active_after_close && Id(key)==FindKey(1,L"StateV2")) {
        unsigned v=FindValue(Id(key),L"Active");
        CHECK(v!=0);memcpy(memory.values[v].data,active_after_close,33*sizeof(WCHAR));active_after_close=NULL;
    }
    return Fault()?STATUS_UNSUCCESSFUL:fail_at && call>fail_at?STATUS_DATA_ERROR:0;
}
/* ACTUAL_TRANSACTION */
static unsigned int Empty(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{(void)context;(void)source;(void)spec;(void)v;(void)data;(void)capacity;return AMDGPU_STATE_ABSENT;}
// The source of a PC whose old driver never had a confirmed start (BD-189): the guard count 2, the start record's
// copy of it, and one setting the tester chose.
static unsigned int Guarded(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{
    DWORD value=!strcmp(spec->name,"CpuTune")?1:2;(void)context;(void)source;
    if(strcmp(spec->name,"UnconfirmedStarts") && !(strcmp(spec->name,"CpuTune")==0 && !spec->path[0]))return AMDGPU_STATE_ABSENT;
    if(capacity<4)return AMDGPU_STATE_BUFFER;
    memcpy(data,&value,4);v->type=REG_DWORD;v->bytes=4;return AMDGPU_STATE_OK;
}
static void Reset(void)
{active_before_activate=active_after_close=NULL;ZeroMemory(&memory,sizeof(memory));memory.keys_count=2;memory.values_count=1;memory.keys[1].handles=1;durable=memory;call=fail_at=thaw_before_activate=fail_active_flush=0;}
static void Crash(void)
{unsigned i;memory=durable;for(i=2;i<memory.keys_count;i++)memory.keys[i].handles=0;call=fail_at=0;}
static void NoLeaks(void) {unsigned i;CHECK(memory.keys[1].handles==1);for(i=2;i<memory.keys_count;i++)CHECK(!memory.keys[i].handles);}
#define HANDLE_OF(id) ((HANDLE)(uintptr_t)(id))
static unsigned Generation(PCWSTR id) {return FindKey(FindKey(FindKey(1,L"StateV2"),L"Generations"),id);}
static const VAL *Stored(unsigned key,PCWSTR name) {unsigned i=FindValue(key,name);return i?&memory.values[i]:NULL;}
static int Holds(unsigned key,PCWSTR name,ULONG type,const void *data,ULONG bytes)
{const VAL *v=Stored(key,name);return v && v->type==type && v->bytes==bytes && !memcmp(v->data,data,bytes);}
// Only the migration record and the settings that the catalog hides are private.
static void Access(PCWSTR id)
{
    unsigned i,k,data=FindKey(Generation(id),L"Data");WCHAR path[128];
    for(k=2;k<memory.keys_count;k++) {
        unsigned hidden=!wcscmp(memory.keys[k].name,L"Migration");
        for(i=0;memory.keys[k].parent==data && i<AmdgpuStateCount();i++) {
            Wide(AmdgpuStateAt(i)->path,path);if(!wcscmp(path,memory.keys[k].name))hidden|=AmdgpuStateAt(i)->private_read;
        }
        CHECK(memory.keys[k].private_acl && memory.keys[k].hidden==hidden);
    }
}
// An update in place: generation 01 is active, holds one choice of the user, and transaction 02 froze it.
#define OLD_ID L"01000000000000000000000000000000"
#define NEW_ID L"02000000000000000000000000000000"
#define OTHER_ID L"03000000000000000000000000000000"
static HIVE update,updated;
static const DWORD one=1,two=2;
static void Update(const void *first,unsigned int first_bytes)
{
    unsigned root;
    Reset();CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",first,first_bytes)==0);root=FindKey(1,L"StateV2");
    CHECK(Put(HANDLE_OF(FindKey(Generation(OLD_ID),L"Data")),L"CpuTune",REG_DWORD,&one,4)==0);
    CHECK(Put(HANDLE_OF(root),L"Frozen",REG_DWORD,&one,4)==0);
    CHECK(Put(HANDLE_OF(root),L"FrozenBy",REG_SZ,NEW_ID,sizeof(NEW_ID))==0);update=memory;
}
static void From(const HIVE *start) {memory=durable=*start;call=fail_at=0;}
// Every value that `want` holds below the key `top` is in the registry now, with the same type and bytes. The two
// registries grew from one start in the same order, so a key has the same number in both.
static int Same_below(const HIVE *want,unsigned top)
{
    unsigned i,k;
    for(i=1;i<want->values_count;i++) {
        for(k=want->values[i].key;k>1 && k!=top;k=want->keys[k].parent);
        if(k==top && !Holds(want->values[i].key,want->values[i].name,want->values[i].type,want->values[i].data,want->values[i].bytes))return 0;
    }
    return 1;
}
// The update stops at each of its steps. The registry then keeps what was flushed, or everything that was written.
// Either way the pointer names a complete generation, the old one stays as it was and frozen until the pointer
// moves, and the same update ends when it is tried again.
static unsigned Interrupted(const void *buffer,unsigned int bytes)
{
    unsigned steps,i,written,root,moved=0;
    From(&update);CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);steps=call;NoLeaks();updated=memory;
    root=FindKey(1,L"StateV2");
    CHECK(Holds(root,L"Active",REG_SZ,NEW_ID,sizeof(NEW_ID)) && !memcmp(memory.values,durable.values,sizeof(memory.values)));
    CHECK(Stored(root,L"Frozen") && !*(DWORD*)Stored(root,L"Frozen")->data);
    for(i=1;i<=steps;i++) for(written=0;written<2;written++) {
        From(&update);fail_at=i;CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==STATUS_UNSUCCESSFUL);NoLeaks();
        if(written)durable=memory;
        Crash();CHECK(Same_below(&update,Generation(OLD_ID)));
        if(Holds(root,L"Active",REG_SZ,NEW_ID,sizeof(NEW_ID))) {moved++;CHECK(Same_below(&updated,Generation(NEW_ID)));}
        else CHECK(Holds(root,L"Active",REG_SZ,OLD_ID,sizeof(OLD_ID)) && Holds(root,L"Frozen",REG_DWORD,&one,4) &&
                   Holds(root,L"FrozenBy",REG_SZ,NEW_ID,sizeof(NEW_ID)));
        CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);NoLeaks();
        CHECK(Same_below(&updated,root) && !memcmp(memory.values,durable.values,sizeof(memory.values)));
    }
    CHECK(moved && moved<2*steps);return steps;
}
// One stored value is not what the transaction expects. It gives the reason and changes no value.
static void Refused(const HIVE *start,unsigned key,PCWSTR name,ULONG type,const void *data,ULONG size,
    const void *buffer,unsigned int bytes,NTSTATUS want)
{
    static HIVE before;NTSTATUS got;
    From(start);CHECK((size?Put(HANDLE_OF(key),name,type,data,size):Remove(HANDLE_OF(key),name))==0);before=memory;
    got=DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes);NoLeaks();CHECK(got==want);
    if(got!=want)printf("  %ls type %lu, %lu bytes: 0x%08lx, not 0x%08lx\n",name,type,size,(ULONG)got,(ULONG)want);
    CHECK(before.values_count==memory.values_count && !memcmp(before.values,memory.values,sizeof(memory.values)));
}
static void Refusals(const void *buffer,unsigned int bytes)
{
    static const WCHAR longer[34]=NEW_ID;WCHAR open[33],open_old[33];BYTE record[sizeof(AMDGPU_TRANSFER_HEADER)];
    unsigned root,generation,metadata,steps,damaged,i;
    wmemcpy(open,NEW_ID,33);open[32]=L'0';wmemcpy(open_old,OLD_ID,33);open_old[32]=L'0';
    memcpy(record,buffer,sizeof(record));record[sizeof(record)-1]^=1;
    From(&update);root=FindKey(1,L"StateV2");
#define REFUSED(from,key,name,type,data,size,want) Refused(from,key,name,type,data,size,buffer,bytes,want)
    // Before the pointer moves: the old generation must be the one that this transaction read and froze.
    REFUSED(&update,root,L"Active",REG_SZ,OTHER_ID,sizeof(OTHER_ID),STATUS_REVISION_MISMATCH);
    REFUSED(&update,root,L"Active",REG_SZ,open_old,sizeof(open_old),STATUS_DATA_ERROR);
    REFUSED(&update,root,L"Active",REG_BINARY,OLD_ID,sizeof(OLD_ID),STATUS_OBJECT_TYPE_MISMATCH);
    REFUSED(&update,root,L"Active",REG_SZ,OLD_ID,sizeof(OLD_ID)-2,STATUS_OBJECT_TYPE_MISMATCH);
    REFUSED(&update,root,L"Active",0,NULL,0,STATUS_OBJECT_NAME_NOT_FOUND);
    REFUSED(&update,root,L"Frozen",REG_DWORD,&two,4,STATUS_DEVICE_CONFIGURATION_ERROR);
    REFUSED(&update,root,L"Frozen",REG_BINARY,&one,4,STATUS_OBJECT_TYPE_MISMATCH);
    REFUSED(&update,root,L"Frozen",0,NULL,0,STATUS_OBJECT_NAME_NOT_FOUND);
    REFUSED(&update,root,L"FrozenBy",REG_SZ,OTHER_ID,sizeof(OTHER_ID),STATUS_REVISION_MISMATCH);
    REFUSED(&update,root,L"FrozenBy",REG_SZ,open,sizeof(open),STATUS_REVISION_MISMATCH);
    REFUSED(&update,root,L"FrozenBy",REG_SZ,longer,sizeof(longer),STATUS_OBJECT_TYPE_MISMATCH);
    REFUSED(&update,root,L"FrozenBy",0,NULL,0,STATUS_OBJECT_NAME_NOT_FOUND);
    // After it moved: a replay ends only its own transaction.
    From(&updated);generation=Generation(NEW_ID);metadata=FindKey(generation,L"Migration");CHECK(generation && metadata);
    REFUSED(&updated,generation,L"Ready",REG_DWORD,&one,4,STATUS_DEVICE_CONFIGURATION_ERROR);
    REFUSED(&updated,generation,L"Ready",0,NULL,0,STATUS_DEVICE_CONFIGURATION_ERROR);
    REFUSED(&updated,metadata,L"Transfer",REG_BINARY,record,sizeof(record),STATUS_REVISION_MISMATCH);
    REFUSED(&updated,metadata,L"Transfer",0,NULL,0,STATUS_OBJECT_NAME_NOT_FOUND);
    REFUSED(&updated,root,L"Frozen",REG_DWORD,&two,4,STATUS_DATA_ERROR);
    REFUSED(&updated,root,L"Frozen",REG_BINARY,&one,4,STATUS_OBJECT_TYPE_MISMATCH);
#undef REFUSED
    for(i=0;i<2;i++) {      // the next update froze this generation already
        static HIVE next;From(&updated);CHECK(Put(HANDLE_OF(root),L"Frozen",REG_DWORD,&one,4)==0);next=memory;
        Refused(&next,root,L"FrozenBy",REG_SZ,i?open:OTHER_ID,sizeof(open),buffer,bytes,STATUS_REVISION_MISMATCH);
    }
    // Another writer moves the pointer while the data is written: to a third generation, or to this one, which it then
    // thaws as well. The commit sees it before its own move and leaves the pointer alone.
    for(i=0;i<2;i++) {
        PCWSTR now=i?NEW_ID:OTHER_ID;
        From(&update);active_before_activate=now;thaw_before_activate=i;
        CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==STATUS_REVISION_MISMATCH);NoLeaks();
        CHECK(!active_before_activate && !thaw_before_activate && Holds(root,L"Active",REG_SZ,now,sizeof(NEW_ID)));
    }
    // A damaged document is an error, and nothing is opened for it.
    From(&update);CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes-1)==STATUS_DEVICE_CONFIGURATION_ERROR && !call);
    // The pointer goes back to the old generation between the two looks of the end of an accepted transaction.
    From(&updated);CHECK(Put(HANDLE_OF(root),L"Frozen",REG_DWORD,&one,4)==0);active_after_close=OLD_ID;
    CHECK(DriverStateFinishAcceptedAt((HANDLE)1,L"StateV2",(const AMDGPU_TRANSFER_HEADER*)buffer)==STATUS_REVISION_MISMATCH);NoLeaks();
    CHECK(!active_after_close && Holds(root,L"Active",REG_SZ,OLD_ID,sizeof(OLD_ID)));
    // The end of an accepted transaction: each failure is reported, and only for the generation that is active.
    From(&updated);CHECK(DriverStateFinishAcceptedAt((HANDLE)1,L"StateV2",buffer)==0);steps=call;
    for(i=1,damaged=0;i<=steps;i++) {
        NTSTATUS got;From(&updated);fail_at=i;got=DriverStateFinishAcceptedAt((HANDLE)1,L"StateV2",buffer);NoLeaks();
        if(got==STATUS_DEVICE_CONFIGURATION_ERROR)damaged++;else CHECK(got==STATUS_UNSUCCESSFUL);
    }
    CHECK(damaged==1);      // only a Ready mark that cannot be read counts as a damaged one
    // The pointer names another generation, or there is none. The last step is the close of the root: when it fails as
    // well, the answer stays the same.
    for(i=0;i<2;i++)for(steps=0;;steps=call) {
        From(&updated);
        CHECK((i?Remove(HANDLE_OF(root),L"Active"):Put(HANDLE_OF(root),L"Active",REG_SZ,OTHER_ID,sizeof(OTHER_ID)))==0);
        fail_at=steps;CHECK(DriverStateFinishAcceptedAt((HANDLE)1,L"StateV2",buffer)==STATUS_REVISION_MISMATCH);NoLeaks();
        if(steps) { CHECK(call==steps);break; }
    }
}
// Each condition of the two entry points alone, before the first access to the registry.
static void Admission(const void *buffer,unsigned int bytes)
{
    static const WCHAR root[]=L"StateV2";unsigned i;
    From(&updated);
    for(i=0;i<5;i++) {
        HANDLE shared=i==2?NULL:(HANDLE)1;PCWSTR path=i==3?NULL:i==4?L"":root;
        irql=i==0;system_thread=i!=1;
        CHECK(DriverStateCommitTransferAt(shared,path,buffer,bytes)==STATUS_INVALID_DEVICE_STATE);
        CHECK(DriverStateFinishAcceptedAt(shared,path,buffer)==STATUS_INVALID_DEVICE_STATE);
    }
    irql=0;system_thread=1;CHECK(DriverStateFinishAcceptedAt((HANDLE)1,root,NULL)==STATUS_INVALID_DEVICE_STATE);
    CHECK(!call && !memcmp(&memory,&updated,sizeof(memory)));
}
// A path is one or more names of 1 to 95 characters. "." and ".." are no names, also not as the first one.
static void Paths(void)
{
    static const PCWSTR good[]={L"a",L"ab",L".a",L"a.",L"...",L"a\\b\\c"},bad[]={NULL,L"",L".",L"..",L"a\\.",L"a\\..\\b",L"a\\\\b",L"\\a",L"a\\"};
    static const unsigned long_name[]={95,96,400};WCHAR name[401];HANDLE key;unsigned i,n;
    for(i=0;i<RTL_NUMBER_OF(good);i++) {
        Reset();key=NULL;CHECK(DriverStateOpenRootPath((HANDLE)1,good[i],TRUE,&key)==0 && key);
        if(key){CHECK(ZwClose(key)==0);}
        NoLeaks();
    }
    for(i=0;i<RTL_NUMBER_OF(bad);i++) {
        Reset();key=(HANDLE)5;CHECK(DriverStateOpenRootPath((HANDLE)1,bad[i],TRUE,&key)==STATUS_INVALID_PARAMETER && !key);NoLeaks();
    }
    Reset();key=(HANDLE)5;CHECK(DriverStateOpenRootPath(NULL,L"a",TRUE,&key)==STATUS_INVALID_PARAMETER && !key);
    CHECK(DriverStateOpenRootPath((HANDLE)1,L"a",TRUE,NULL)==STATUS_INVALID_PARAMETER);NoLeaks();
    // No key is made when a part of its security cannot be built.
    parts=0;CHECK(DriverStateOpenRootPath((HANDLE)1,L"a",TRUE,&key)==0 && ZwClose(key)==0);n=parts;CHECK(n==7);
    for(i=1;i<=n;i++) {
        Reset();key=(HANDLE)5;parts=0;fail_part=i;
        CHECK(DriverStateOpenRootPath((HANDLE)1,L"a",TRUE,&key)==STATUS_UNSUCCESSFUL && !key && !call && memory.keys_count==2);
    }
    fail_part=0;
    for(i=0;i<RTL_NUMBER_OF(long_name);i++) {
        wmemset(name,L'n',long_name[i]);name[long_name[i]]=0;Reset();key=NULL;
        CHECK(DriverStateOpenRootPath((HANDLE)1,name,TRUE,&key)==(i?(NTSTATUS)STATUS_INVALID_PARAMETER:0) && !key==(i!=0));
        if(key){CHECK(FindKey(1,name)==Id(key));CHECK(ZwClose(key)==0);}
        NoLeaks();
    }
}
int main(void)
{
    AMDGPU_TRANSFER_HEADER h={0};unsigned char buffer[8192],first[8192];unsigned int bytes=0,first_bytes,steps,update_steps,i,root,gens,gen,data,value;WCHAR hash[65];
    h.origin=AMDGPU_TRANSFER_LEGACY;h.source_schema=1;h.transaction[0]=1;h.source_boot[0]=3;
    for(i=0;i<32;i++){h.device_hash[i]=(unsigned char)(0xf1-7*i);swprintf_s(hash+2*i,65-2*i,L"%02x",h.device_hash[i]);}
    memcpy(h.catalog,AmdgpuStateCatalogId(),64);strcpy_s(h.source_version,32,"0.7.216.101");strcpy_s(h.destination_version,32,"0.7.216.102");
    CHECK(AmdgpuTransferCapture(&h,Empty,NULL,buffer,sizeof(buffer),&bytes)==0);
    memcpy(first,buffer,sizeof(first));first_bytes=bytes;
    Reset();CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);steps=call;NoLeaks();Access(OLD_ID);
    // A root that somebody else made gets the security of the store.
    Reset();memory.keys_count=3;memory.keys[2].parent=1;wcscpy_s(memory.keys[2].name,128,L"StateV2");durable=memory;
    CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);NoLeaks();Access(OLD_ID);
    root=FindKey(1,L"StateV2");gens=FindKey(root,L"Generations");
    gen=FindKey(gens,L"01000000000000000000000000000000");data=FindKey(gen,L"Data");
    CHECK(Holds(gen,L"DeviceHash",REG_SZ,hash,sizeof(hash)));
    value=FindValue(data,L"CpuTune");CHECK(value && memory.values[value].type==REG_DWORD && *(DWORD*)memory.values[value].data==0);
    // A replay after activation must preserve a later user change.
    *(DWORD*)memory.values[value].data=1;durable=memory;call=0;
    CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0 && *(DWORD*)memory.values[value].data==1);NoLeaks();
    for(i=1;i<=steps;i++) {
        Reset();fail_at=i;CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==STATUS_UNSUCCESSFUL);NoLeaks();
        Crash();CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);NoLeaks();
    }
    // Finishing a retained receipt does not need its old source generation and
    // cannot replay over edits made after the original activation.
    CHECK(DriverStateFinishAcceptedAt((HANDLE)1,L"StateV2",(const AMDGPU_TRANSFER_HEADER*)buffer)==0);NoLeaks();
    // CURRENT imports recheck the freeze at activation, after all data flushes.
    Reset();CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);
    root=FindKey(1,L"StateV2");
    {WCHAR owner[]=L"02000000000000000000000000000000";
     CHECK(Put((HANDLE)(uintptr_t)root,L"Frozen",REG_DWORD,&one,4)==0);
     CHECK(Put((HANDLE)(uintptr_t)root,L"FrozenBy",REG_SZ,owner,sizeof(owner))==0);}
    h.origin=AMDGPU_TRANSFER_CURRENT;h.source_schema=2;h.source_generation[0]=1;h.transaction[0]=2;
    CHECK(AmdgpuTransferCapture(&h,Empty,NULL,buffer,sizeof(buffer),&bytes)==0);
    thaw_before_activate=1;CHECK(!NT_SUCCESS(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)));NoLeaks();
    value=FindValue(root,L"Active");CHECK(((WCHAR*)memory.values[value].data)[1]==L'1');
    CHECK(Put((HANDLE)(uintptr_t)root,L"Frozen",REG_DWORD,&one,4)==0);
    // A failed pointer flush leaves complete Ready data; retry without a crash
    // completes durability and preserves subsequent edits instead of replaying.
    // The state stays frozen until the pointer is on the disk, also when the retry cannot write it either.
    for(i=0;i<2;i++) {
        fail_active_flush=1;CHECK(!NT_SUCCESS(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)));NoLeaks();
        CHECK(((WCHAR*)memory.values[value].data)[1]==L'2' && Holds(root,L"Frozen",REG_DWORD,&one,4));
    }
    gens=FindKey(root,L"Generations");gen=FindKey(gens,L"02000000000000000000000000000000");data=FindKey(gen,L"Data");
    {DWORD choice=1;CHECK(Put((HANDLE)(uintptr_t)data,L"CpuTune",REG_DWORD,&choice,4)==0);}
    CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);NoLeaks();
    value=FindValue(data,L"CpuTune");CHECK(value && *(DWORD*)memory.values[value].data==1);
    CHECK(AmdgpuTransferCapture(&h,Guarded,NULL,buffer,sizeof(buffer),&bytes)==0);
    Update(first,first_bytes);update_steps=Interrupted(buffer,bytes);Refusals(buffer,bytes);Admission(buffer,bytes);Paths();
    // A transfer gives the new driver no boot-loop guard count, from every origin, and keeps the settings and
    // the start record (lab 22631, 2026-10-20: the count 2 of the old driver refused the new one).
    for(i=AMDGPU_TRANSFER_LEGACY;i<=AMDGPU_TRANSFER_ARCHIVE;i++) {
        AMDGPU_TRANSFER_HEADER g=h;unsigned int record;WCHAR id[33];
        g.origin=i;g.board_kind=AMDGPU_BOARD_UNPROVEN;g.source_schema=i==AMDGPU_TRANSFER_LEGACY?1:AmdgpuStateSchema();
        memset(g.source_generation,0,16);if(i!=AMDGPU_TRANSFER_LEGACY)g.source_generation[0]=1;
        memset(g.transaction,0,16);g.transaction[0]=(unsigned char)(0x10+i);
        swprintf_s(id,33,L"%02x000000000000000000000000000000",0x10+i);
        Reset();
        if(i==AMDGPU_TRANSFER_CURRENT) {
            // The update in place: the old generation 01 is active, and this transaction froze it.
            AMDGPU_TRANSFER_HEADER old=h;
            old.origin=AMDGPU_TRANSFER_LEGACY;old.source_schema=1;memset(old.source_generation,0,16);
            memset(old.transaction,0,16);old.transaction[0]=1;
            CHECK(AmdgpuTransferCapture(&old,Empty,NULL,buffer,sizeof(buffer),&bytes)==0);
            CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);
            root=FindKey(1,L"StateV2");
            CHECK(Put((HANDLE)(uintptr_t)root,L"Frozen",REG_DWORD,&one,4)==0);
            CHECK(Put((HANDLE)(uintptr_t)root,L"FrozenBy",REG_SZ,id,sizeof(id))==0);
        }
        CHECK(AmdgpuTransferCapture(&g,Guarded,NULL,buffer,sizeof(buffer),&bytes)==0);
        CHECK(DriverStateCommitTransferAt((HANDLE)1,L"StateV2",buffer,bytes)==0);NoLeaks();
        root=FindKey(1,L"StateV2");gens=FindKey(root,L"Generations");gen=FindKey(gens,id);
        data=FindKey(gen,L"Data");CHECK(data!=0);
        CHECK(!FindValue(data,L"UnconfirmedStarts"));
        value=FindValue(data,L"CpuTune");CHECK(value && *(DWORD*)memory.values[value].data==1);
        record=FindKey(data,L"StartRecord");
        value=record?FindValue(record,L"UnconfirmedStarts"):0;CHECK(value && *(DWORD*)memory.values[value].data==2);
    }
    // Multi-segment per-adapter commit + fault injection + DeviceHash publication.
    {
        unsigned adapters,subRoot,subGens,subGen,subData,subVal,subSteps;
        static const WCHAR adapterSubpath[]=L"StateV2\\Adapters\\0200000000000000000000000000000000000000000000000000000000000000";
        h.origin=AMDGPU_TRANSFER_FRESH;h.source_schema=0;h.board_kind=AMDGPU_BOARD_UNPROVEN;
        memset(h.source_version,0,sizeof(h.source_version));
        memset(h.source_generation,0,16);memset(h.transaction,0,16);h.transaction[0]=0x33;
        memset(h.device_hash,0,32);h.device_hash[0]=0x02;
        CHECK(AmdgpuTransferCapture(&h,Empty,NULL,buffer,sizeof(buffer),&bytes)==0);
        Reset();CHECK(DriverStateCommitTransferAt((HANDLE)1,adapterSubpath,buffer,bytes)==0);subSteps=call;NoLeaks();
        root=FindKey(1,L"StateV2");adapters=FindKey(root,L"Adapters");
        subRoot=FindKey(adapters,L"0200000000000000000000000000000000000000000000000000000000000000");
        CHECK(root && adapters && subRoot && memory.keys[root].private_acl && memory.keys[adapters].private_acl && memory.keys[subRoot].private_acl);
        subGens=FindKey(subRoot,L"Generations");
        subGen=FindKey(subGens,L"33000000000000000000000000000000");
        subData=FindKey(subGen,L"Data");
        CHECK(subGen && subData);
        subVal=FindValue(subGen,L"DeviceHash");
        CHECK(subVal && memory.values[subVal].type==REG_SZ &&
              !wcscmp((const WCHAR*)memory.values[subVal].data,L"0200000000000000000000000000000000000000000000000000000000000000"));
        CHECK(DriverStateFinishAcceptedAt((HANDLE)1,adapterSubpath,(const AMDGPU_TRANSFER_HEADER*)buffer)==0);NoLeaks();
        for(i=1;i<=subSteps;i++) {
            Reset();fail_at=i;CHECK(DriverStateCommitTransferAt((HANDLE)1,adapterSubpath,buffer,bytes)==STATUS_UNSUCCESSFUL);NoLeaks();
            Crash();CHECK(DriverStateCommitTransferAt((HANDLE)1,adapterSubpath,buffer,bytes)==0);NoLeaks();
        }
    }
    printf("%u kernel transaction checks, %u failures (%u interruption points, %u of an update)\n",checks,failures,steps,update_steps);
    return failures?1:0;
}
