/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// WDK/SDK 10.0.26100: winsvc.h GetSharedServiceRegistryStateKey.
// Parameters is installation-owned. No reconstructed service registry path.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsvc.h>
#include <setupapi.h>
#include <devguid.h>
#include <strsafe.h>
#include "state_windows.h"
#include "windows_migration.h"
#include "windows_lock.h"
#ifndef AMDGPU_STATE_ADAPTER_TEST
#include "service_resolve.h"
#endif
#ifdef AMDGPU_STATE_ADAPTER_TEST
extern unsigned int AmdgpuTestCatalogPath(WCHAR *,DWORD,DWORD *);
extern DWORD AmdgpuTestSharedRoot(REGSAM,HKEY *);
#endif

struct amdgpu_windows_state {
    HKEY root, generation, data, volatile_data;
    WCHAR root_path[96];
    WCHAR transaction[33];
    BYTE *package;
    DWORD package_bytes;
    unsigned int writable;
    // 1: opened by AmdgpuWindowsStateOpenSource on a generation of an earlier catalog; value writes are refused.
    unsigned int source;
    BOOL is_adapter_subtree;
    SRWLOCK lock;
};
static unsigned int Status(LSTATUS status)
{
    switch(status) {
    case ERROR_SUCCESS: return AMDGPU_STATE_OK;
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return AMDGPU_STATE_ABSENT;
    case ERROR_ACCESS_DENIED: case ERROR_PRIVILEGE_NOT_HELD: return AMDGPU_STATE_ACCESS;
    case ERROR_MORE_DATA: case ERROR_INSUFFICIENT_BUFFER: return AMDGPU_STATE_BUFFER;
    default: return AMDGPU_STATE_IO;
    }
}
static unsigned int Name(const char *source, WCHAR *target, unsigned int capacity)
{
    unsigned int i;
    if(!source || !target || !capacity) return AMDGPU_STATE_INVALID_ARGUMENT;
    for(i=0; i<capacity; i++) {
        unsigned char c=(unsigned char)source[i];
        if(c>127) return AMDGPU_STATE_INVALID_ARGUMENT;
        target[i]=c;
        if(!c) return AMDGPU_STATE_OK;
    }
    return AMDGPU_STATE_INVALID_ARGUMENT;
}
static LSTATUS String(HKEY key, const WCHAR *name, WCHAR *out, DWORD capacity)
{
    DWORD type=0,bytes=capacity*sizeof(WCHAR),i;
    LSTATUS result=RegQueryValueExW(key,name,NULL,&type,(BYTE*)out,&bytes);
    if(result!=ERROR_SUCCESS) return result;
    if(type!=REG_SZ || bytes<sizeof(WCHAR) || bytes%sizeof(WCHAR) || bytes>capacity*sizeof(WCHAR) ||
       out[bytes/sizeof(WCHAR)-1]) return ERROR_INVALID_DATA;
    for(i=0;i+1<bytes/sizeof(WCHAR);i++) if(!out[i]) return ERROR_INVALID_DATA;
    return ERROR_SUCCESS;
}
static LSTATUS Number(HKEY key, const WCHAR *name, DWORD *out)
{
    DWORD type=0,bytes=sizeof(*out);
    LSTATUS result=RegQueryValueExW(key,name,NULL,&type,(BYTE*)out,&bytes);
    return result==ERROR_SUCCESS && (type!=REG_DWORD || bytes!=sizeof(*out)) ? ERROR_INVALID_DATA : result;
}
static unsigned int Identity(AMDGPU_WINDOWS_STATE *s, DWORD *error, BOOL mutation)
{
    WCHAR active[33]; DWORD frozen=0; LSTATUS result;
    result=String(s->root,L"Active",active,33);
    *error=result;
    if(result!=ERROR_SUCCESS) return result==ERROR_FILE_NOT_FOUND ? AMDGPU_STATE_INCOMPLETE : Status(result);
    if(wcscmp(active,s->transaction)) return AMDGPU_STATE_SCHEMA;
    if(!mutation) return AMDGPU_STATE_OK;
    result=Number(s->root,L"Frozen",&frozen); *error=result;
    if(result!=ERROR_SUCCESS) return Status(result)==AMDGPU_STATE_ABSENT ? AMDGPU_STATE_INCOMPLETE : Status(result);
    return frozen ? AMDGPU_STATE_INCOMPLETE : AMDGPU_STATE_OK;
}
unsigned int AmdgpuWindowsStateCheckWrite(AMDGPU_WINDOWS_STATE *s,DWORD *error)
{
    unsigned int result;
    if(!s || !error)return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=0;if(!s->writable || s->source)return AMDGPU_STATE_ACCESS;
    AcquireSRWLockShared(&s->lock);
    result=Identity(s,error,TRUE);
    ReleaseSRWLockShared(&s->lock);return result;
}
// Resolve only the installed software key for the service. A failed device need
// not expose a device interface. Multiple bindings must name the same catalog.
static unsigned int PackagePath(WCHAR *path, DWORD capacity, DWORD *error)
{
#ifdef AMDGPU_STATE_ADAPTER_TEST
    return AmdgpuTestCatalogPath(path,capacity,error);
#else
    HDEVINFO devices; SP_DEVINFO_DATA device; DWORD index; BOOL found=FALSE; WCHAR *candidate;
    unsigned int result=AMDGPU_STATE_ABSENT; int best_rank=-1;
    devices=SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY,NULL,NULL,DIGCF_PRESENT);
    if(devices==INVALID_HANDLE_VALUE) { *error=GetLastError(); return Status(*error); }
    candidate=(WCHAR*)HeapAlloc(GetProcessHeap(),0,32768*sizeof(WCHAR));
    if(!candidate) {
        SetupDiDestroyDeviceInfoList(devices);*error=ERROR_NOT_ENOUGH_MEMORY;return AMDGPU_STATE_IO;
    }
    ZeroMemory(&device,sizeof(device)); device.cbSize=sizeof(device);
    for(index=0;;index++) {
        int rank;
        if(!SetupDiEnumDeviceInfo(devices,index,&device)) {
            *error=GetLastError();
            if(*error!=ERROR_NO_MORE_ITEMS) result=Status(*error);
            break;
        }
        rank=AmdgpuStateDeviceServiceRank(devices,&device);
        if(rank>=0 && (best_rank<0 || rank<best_rank)) best_rank=rank;
    }
    if(*error==ERROR_NO_MORE_ITEMS && best_rank<0) {
        // A disconnected GPU can still have an installed service and an offline software key.
        // Never mix old devnodes into a live catalog or fall back on enumeration errors.
        SC_HANDLE manager=OpenSCManagerW(NULL,NULL,SC_MANAGER_CONNECT),service=NULL;
        DWORD status=manager ? AmdgpuStateOpenInstalledKmdService(manager,SERVICE_QUERY_CONFIG,&service,&best_rank)
                             : GetLastError();
        if(service) CloseServiceHandle(service);
        if(manager) CloseServiceHandle(manager);
        if(status!=ERROR_SUCCESS) {
            *error=status;
            result=status==ERROR_SERVICE_DOES_NOT_EXIST ? AMDGPU_STATE_ABSENT : Status(status);
        } else {
            SetupDiDestroyDeviceInfoList(devices);
            devices=SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY,NULL,NULL,0);
            if(devices==INVALID_HANDLE_VALUE) {
                *error=GetLastError();
                HeapFree(GetProcessHeap(),0,candidate);
                return Status(*error);
            }
        }
    }
    if(*error==ERROR_NO_MORE_ITEMS && best_rank>=0) {
        ZeroMemory(&device,sizeof(device)); device.cbSize=sizeof(device);
        for(index=0;;index++) {
            HKEY key; LSTATUS status;
            if(!SetupDiEnumDeviceInfo(devices,index,&device)) {
                *error=GetLastError();
                if(*error!=ERROR_NO_MORE_ITEMS) result=Status(*error);
                break;
            }
            if(AmdgpuStateDeviceServiceRank(devices,&device)!=best_rank) continue;
            key=SetupDiOpenDevRegKey(devices,&device,DICS_FLAG_GLOBAL,0,DIREG_DRV,KEY_QUERY_VALUE);
            if(key==INVALID_HANDLE_VALUE) { *error=GetLastError(); result=Status(*error); break; }
            status=String(key,L"AmdgpuStateCatalog",candidate,32768);
            RegCloseKey(key); *error=status;
            if(status!=ERROR_SUCCESS) { result=Status(status); break; }
            if(found && wcscmp(path,candidate)) { result=AMDGPU_STATE_SCHEMA; break; }
            if(FAILED(StringCchCopyW(path,capacity,candidate))) { result=AMDGPU_STATE_BUFFER; break; }
            found=TRUE; result=AMDGPU_STATE_OK;
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    HeapFree(GetProcessHeap(),0,candidate);
    if(result==AMDGPU_STATE_OK) *error=ERROR_SUCCESS;
    return result;
#endif
}
static unsigned int Package(AMDGPU_WINDOWS_STATE *s, DWORD *error)
{
    WCHAR *path; HANDLE file; LARGE_INTEGER size; DWORD got=0; unsigned int result;
    if(s->package) return AMDGPU_STATE_OK;
    path=(WCHAR*)HeapAlloc(GetProcessHeap(),0,32768*sizeof(WCHAR));
    if(!path) { *error=ERROR_NOT_ENOUGH_MEMORY; return AMDGPU_STATE_IO; }
    result=PackagePath(path,32768,error);
    if(result!=AMDGPU_STATE_OK) { HeapFree(GetProcessHeap(),0,path); return result; }
    file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    HeapFree(GetProcessHeap(),0,path);
    if(file==INVALID_HANDLE_VALUE) { *error=GetLastError(); return Status(*error); }
    {
        FILE_ATTRIBUTE_TAG_INFO tag;
        if(!GetFileInformationByHandleEx(file,FileAttributeTagInfo,&tag,sizeof(tag))) {
            *error=GetLastError(); result=Status(*error);
        } else if(tag.FileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) result=AMDGPU_STATE_SCHEMA;
        else if(!GetFileSizeEx(file,&size)) { *error=GetLastError(); result=Status(*error); }
        else if(size.QuadPart!=AmdgpuStatePackageBytes()) result=AMDGPU_STATE_SCHEMA;
        else {
            s->package_bytes=(DWORD)size.QuadPart;
            s->package=(BYTE*)HeapAlloc(GetProcessHeap(),0,s->package_bytes);
            if(!s->package) { *error=ERROR_NOT_ENOUGH_MEMORY; result=AMDGPU_STATE_IO; }
            else if(!ReadFile(file,s->package,s->package_bytes,&got,NULL)) { *error=GetLastError(); result=Status(*error); }
            else if(got!=s->package_bytes) result=AMDGPU_STATE_INCOMPLETE;
            else result=AmdgpuStatePackageCheck(s->package,s->package_bytes);
        }
    }
    CloseHandle(file);
    if(result!=AMDGPU_STATE_OK && s->package) { HeapFree(GetProcessHeap(),0,s->package); s->package=NULL; }
    return result;
}
static DWORD SharedRoot(REGSAM access,HKEY *shared)
{
#ifdef AMDGPU_STATE_ADAPTER_TEST
    return AmdgpuTestSharedRoot(access,shared);
#else
    SC_HANDLE manager,service; DWORD error;
    manager=OpenSCManagerW(NULL,NULL,SC_MANAGER_CONNECT);
    if(!manager) return GetLastError();
    // GetSharedServiceRegistryStateKey requires a configuration-query handle;
    // registry rights remain limited to the caller's requested access mask.
    error=AmdgpuStateOpenKmdService(manager,SERVICE_QUERY_CONFIG,&service);
    if(!service) { CloseServiceHandle(manager); return error; }
    error=GetSharedServiceRegistryStateKey(service,ServiceSharedRegistryPersistentState,access,shared);
    CloseServiceHandle(service); CloseServiceHandle(manager);
    return error;
#endif
}
// The CatalogId of a generation: 64 lowercase hexadecimal digits, as the generator and the KMD write it.
static BOOL CatalogName(const WCHAR *id)
{
    unsigned int i;
    for(i=0;i<64;i++) if(!((id[i]>=L'0' && id[i]<=L'9') || (id[i]>=L'a' && id[i]<=L'f'))) return FALSE;
    return !id[64];
}
static BOOL DeviceHashHex(const unsigned char hash[32],WCHAR out[65])
{
    static const WCHAR digits[]=L"0123456789abcdef";unsigned int i,any=0;
    if(!hash || !out) return FALSE;
    for(i=0;i<32;i++) {
        any|=hash[i];
        out[2*i]=digits[hash[i]>>4];
        out[2*i+1]=digits[hash[i]&15];
    }
    out[64]=0;
    return any!=0;
}
static BOOL AdapterHashName(const WCHAR *name)
{
    unsigned int i;
    if(!name) return FALSE;
    for(i=0;i<64;i++) if(!((name[i]>=L'0' && name[i]<=L'9') || (name[i]>=L'a' && name[i]<=L'f') ||
                           (name[i]>=L'A' && name[i]<=L'F'))) return FALSE;
    return !name[64];
}
static BOOL TransactionHexName(const WCHAR *name)
{
    unsigned int i;
    if(!name) return FALSE;
    for(i=0;i<32;i++) if(!((name[i]>=L'0' && name[i]<=L'9') || (name[i]>=L'a' && name[i]<=L'f'))) return FALSE;
    return !name[32];
}
static BOOL ZeroHashHex(const WCHAR *name)
{
    unsigned int i;
    if(!name) return FALSE;
    for(i=0;i<64;i++) if(name[i]!=L'0') return FALSE;
    return !name[64];
}
static unsigned int ScanAdapterSubkeys(HKEY root,DWORD *activeCount,DWORD *unfinishedCount,
    WCHAR *solePath,DWORD soleChars,DWORD *error)
{
    HKEY adapters=NULL;LSTATUS st;DWORD index=0;WCHAR name[256];
    *activeCount=0;*unfinishedCount=0;*error=ERROR_SUCCESS;
    if(solePath && soleChars) solePath[0]=0;
    st=RegOpenKeyExW(root,L"Adapters",0,KEY_READ,&adapters);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND) return AMDGPU_STATE_OK;
    if(st!=ERROR_SUCCESS){*error=st;return Status(st);}
    for(index=0;;index++) {
        DWORD nameChars=ARRAYSIZE(name);HKEY sub=NULL;WCHAR subActive[33];
        st=RegEnumKeyExW(adapters,index,name,&nameChars,NULL,NULL,NULL,NULL);
        if(st==ERROR_NO_MORE_ITEMS) break;
        if(st!=ERROR_SUCCESS){RegCloseKey(adapters);*error=st;return Status(st);}
        if(!AdapterHashName(name)) continue;
        st=RegOpenKeyExW(adapters,name,0,KEY_READ,&sub);
        if(st!=ERROR_SUCCESS){RegCloseKey(adapters);*error=st;return Status(st);}
        st=String(sub,L"Active",subActive,33);
        RegCloseKey(sub);
        if(st==ERROR_SUCCESS) {
            (*activeCount)++;
            if(*activeCount==1 && solePath && soleChars)
                (void)StringCchPrintfW(solePath,soleChars,L"StateV2\\Adapters\\%s",name);
        } else if(st==ERROR_FILE_NOT_FOUND) {
            (*unfinishedCount)++;
        } else {
            RegCloseKey(adapters);*error=st;
            return st==ERROR_INVALID_DATA?AMDGPU_STATE_SCHEMA:Status(st);
        }
    }
    RegCloseKey(adapters);
    return AMDGPU_STATE_OK;
}
static unsigned int OpenStateAt(AMDGPU_WINDOWS_STATE **out,const WCHAR *rootPath,
    unsigned int writable,unsigned int source,DWORD *error)
{
    HKEY shared=NULL; AMDGPU_WINDOWS_STATE *s=NULL;
    DWORD ready=0; WCHAR child[80],catalog[65],expected[65]; unsigned int result=AMDGPU_STATE_IO;
    REGSAM access=KEY_READ|(writable?KEY_WRITE:0); LSTATUS status;
    if(!out || !error || !rootPath || !rootPath[0] || writable>1) return AMDGPU_STATE_INVALID_ARGUMENT;
    *out=NULL; *error=ERROR_SUCCESS;
    s=(AMDGPU_WINDOWS_STATE*)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*s));
    if(!s) { *error=ERROR_NOT_ENOUGH_MEMORY; goto done; }
    if(FAILED(StringCchCopyW(s->root_path,ARRAYSIZE(s->root_path),rootPath))) {
        result=AMDGPU_STATE_INVALID_ARGUMENT; goto done;
    }
    s->is_adapter_subtree=(_wcsicmp(rootPath,L"StateV2")!=0);
    s->writable=writable; InitializeSRWLock(&s->lock);
    *error=SharedRoot(access,&shared);
    if(*error!=ERROR_SUCCESS) goto done;
    status=RegOpenKeyExW(shared,rootPath,0,access,&s->root); *error=status;
    if(status!=ERROR_SUCCESS) goto done;
    status=String(s->root,L"Active",s->transaction,33); *error=status;
    if(status!=ERROR_SUCCESS) goto done;
    if(!TransactionHexName(s->transaction)) { result=AMDGPU_STATE_SCHEMA; goto done; }
    if(FAILED(StringCchPrintfW(child,80,L"Generations\\%s",s->transaction))) goto done;
    status=RegOpenKeyExW(s->root,child,0,access,&s->generation); *error=status;
    if(status!=ERROR_SUCCESS) goto done;
    status=Number(s->generation,L"Ready",&ready); *error=status;
    if(status!=ERROR_SUCCESS || ready!=AmdgpuStateSchema()) { result=AMDGPU_STATE_INCOMPLETE; goto done; }
    status=String(s->generation,L"CatalogId",catalog,65); *error=status;
    if(status!=ERROR_SUCCESS) goto done;
    (void)Name(AmdgpuStateCatalogId(),expected,65);
    if(wcscmp(catalog,expected)) {
        // A generation of this schema under another catalog of the product is a migration source only: the
        // installer worker reads it by setting name before it stages a package with a new catalog. Every other
        // reader refuses it, because its values are bound to the catalog that wrote them.
        if(!source || !CatalogName(catalog)) { result=AMDGPU_STATE_SCHEMA; goto done; }
        s->source=1;
    }
    status=RegOpenKeyExW(s->generation,L"Data",0,access,&s->data); *error=status;
    if(status!=ERROR_SUCCESS) goto done;
    // V is optional for postmortem access after a restart before KMD has run.
    status=RegOpenKeyExW(s->root,L"Volatile",0,access,&s->volatile_data);
    if(status!=ERROR_SUCCESS && status!=ERROR_FILE_NOT_FOUND) { *error=status; goto done; }
    *out=s; s=NULL; result=AMDGPU_STATE_OK; *error=ERROR_SUCCESS;
done:
    if(result==AMDGPU_STATE_IO && *error) result=Status(*error);
    if(result==AMDGPU_STATE_ABSENT) result=AMDGPU_STATE_INCOMPLETE;
    if(shared) RegCloseKey(shared);
    AmdgpuWindowsStateClose(s);
    return result;
}
static unsigned int LegacyRootMatchesDevice(HKEY shared,const unsigned char deviceHash[32],
    const WCHAR wantedHex[65],BOOL *matched,DWORD *error)
{
    HKEY root=NULL,gen=NULL,meta=NULL;WCHAR active[33],genPath[80],storedHex[65],tx[33];
    AMDGPU_TRANSFER_HEADER receipt;DWORD type=0,bytes=sizeof(receipt),activeAdapters=0,unfinishedAdapters=0;
    LSTATUS st;unsigned int result=AMDGPU_STATE_OK,i,any=0;
    *matched=FALSE;*error=ERROR_SUCCESS;
    st=RegOpenKeyExW(shared,L"StateV2",0,KEY_READ,&root);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND) return AMDGPU_STATE_OK;
    if(st!=ERROR_SUCCESS){*error=st;return Status(st);}
    st=String(root,L"Active",active,33);
    if(st==ERROR_FILE_NOT_FOUND){RegCloseKey(root);return AMDGPU_STATE_OK;}
    if(st!=ERROR_SUCCESS){RegCloseKey(root);*error=st;return st==ERROR_INVALID_DATA?AMDGPU_STATE_SCHEMA:Status(st);}
    if(!TransactionHexName(active)){RegCloseKey(root);*error=ERROR_INVALID_DATA;return AMDGPU_STATE_SCHEMA;}
    result=ScanAdapterSubkeys(root,&activeAdapters,&unfinishedAdapters,NULL,0,error);
    if(result!=AMDGPU_STATE_OK){RegCloseKey(root);return result;}
    if(FAILED(StringCchPrintfW(genPath,ARRAYSIZE(genPath),L"Generations\\%s",active))) {
        RegCloseKey(root);*error=ERROR_INVALID_DATA;return AMDGPU_STATE_SCHEMA;
    }
    st=RegOpenKeyExW(root,genPath,0,KEY_READ,&gen);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND){RegCloseKey(root);return AMDGPU_STATE_OK;}
    if(st!=ERROR_SUCCESS){RegCloseKey(root);*error=st;return Status(st);}
    // Prefer the public (user-readable) DeviceHash value published on Generations\<tx>
    // so non-admin callers never need admin-only Migration access.
    st=String(gen,L"DeviceHash",storedHex,65);
    if(st==ERROR_SUCCESS) {
        if(!CatalogName(storedHex)){*error=ERROR_INVALID_DATA;result=AMDGPU_STATE_SCHEMA;}
        else if(ZeroHashHex(storedHex)) *matched=(activeAdapters==0 && unfinishedAdapters==0);
        else *matched=(wcscmp(storedHex,wantedHex)==0);
        RegCloseKey(gen);RegCloseKey(root);return result;
    }
    if(st!=ERROR_FILE_NOT_FOUND) {
        RegCloseKey(gen);RegCloseKey(root);*error=st;
        return st==ERROR_INVALID_DATA?AMDGPU_STATE_SCHEMA:Status(st);
    }
    // Pre-existing generation without public DeviceHash: fall back to Migration\Transfer
    // and propagate ACCESS_DENIED rather than swallowing it as absent.
    st=RegOpenKeyExW(gen,L"Migration",0,KEY_READ,&meta);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND){RegCloseKey(gen);RegCloseKey(root);return AMDGPU_STATE_OK;}
    if(st!=ERROR_SUCCESS){RegCloseKey(gen);RegCloseKey(root);*error=st;return Status(st);}
    st=RegQueryValueExW(meta,L"Transfer",NULL,&type,(BYTE*)&receipt,&bytes);
    RegCloseKey(meta);RegCloseKey(gen);RegCloseKey(root);
    if(st==ERROR_FILE_NOT_FOUND) return AMDGPU_STATE_OK;
    if(st!=ERROR_SUCCESS){*error=st;return Status(st);}
    if(type!=REG_BINARY || bytes!=sizeof(receipt) || receipt.magic!=AMDGPU_TRANSFER_MAGIC ||
       receipt.version!=AMDGPU_TRANSFER_VERSION) {
        *error=ERROR_INVALID_DATA;return AMDGPU_STATE_SCHEMA;
    }
    {
        static const WCHAR digits[]=L"0123456789abcdef";
        for(i=0;i<16;i++){tx[2*i]=digits[receipt.transaction[i]>>4];tx[2*i+1]=digits[receipt.transaction[i]&15];}
        tx[32]=0;
    }
    if(wcscmp(tx,active)){*error=ERROR_INVALID_DATA;return AMDGPU_STATE_SCHEMA;}
    for(i=0;i<32;i++) any|=receipt.device_hash[i];
    if(any) *matched=(memcmp(receipt.device_hash,deviceHash,32)==0);
    else *matched=(receipt.origin==AMDGPU_TRANSFER_FRESH && receipt.board_kind==AMDGPU_BOARD_UNPROVEN &&
                   activeAdapters==0 && unfinishedAdapters==0);
    return AMDGPU_STATE_OK;
}
unsigned int AmdgpuWindowsStateOpenAdapter(const unsigned char deviceHash[32],
    AMDGPU_WINDOWS_STATE **out,unsigned int writable,DWORD *error)
{
    WCHAR hashHex[65],rootPath[96];HKEY shared=NULL,probe=NULL;LSTATUS st;
    BOOL matched=FALSE;unsigned int result;
    if(!deviceHash || !out || !error || writable>1) return AMDGPU_STATE_INVALID_ARGUMENT;
    *out=NULL;*error=ERROR_SUCCESS;
    if(!DeviceHashHex(deviceHash,hashHex)) return AMDGPU_STATE_INVALID_ARGUMENT;
    if(FAILED(StringCchPrintfW(rootPath,ARRAYSIZE(rootPath),L"StateV2\\Adapters\\%s",hashHex)))
        return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=SharedRoot(KEY_READ,&shared);
    if(*error!=ERROR_SUCCESS) return Status(*error);
    st=RegOpenKeyExW(shared,rootPath,0,KEY_READ,&probe);
    if(st==ERROR_SUCCESS) {
        // Adapter subtree exists: open it directly and never silently fall back
        // to legacy StateV2 if this adapter's subtree is incomplete or damaged.
        RegCloseKey(probe);RegCloseKey(shared);
        return OpenStateAt(out,rootPath,writable,0,error);
    }
    if(st!=ERROR_FILE_NOT_FOUND && st!=ERROR_PATH_NOT_FOUND) {
        RegCloseKey(shared);*error=st;return Status(st);
    }
    result=LegacyRootMatchesDevice(shared,deviceHash,hashHex,&matched,error);
    RegCloseKey(shared);
    if(result!=AMDGPU_STATE_OK) return result;
    if(matched) return OpenStateAt(out,L"StateV2",writable,0,error);
    *error=ERROR_FILE_NOT_FOUND;
    return AMDGPU_STATE_INCOMPLETE;
}
unsigned int AmdgpuWindowsStateOpen(AMDGPU_WINDOWS_STATE **out,unsigned int writable,DWORD *error)
{
    HKEY shared=NULL,root=NULL;BOOL legacyActive=FALSE;
    WCHAR solePath[96];DWORD activeAdapters=0,unfinishedAdapters=0;
    LSTATUS st;unsigned int result;
    if(!out || !error || writable>1) return AMDGPU_STATE_INVALID_ARGUMENT;
    *out=NULL;*error=ERROR_SUCCESS;
    *error=SharedRoot(KEY_READ,&shared);
    if(*error!=ERROR_SUCCESS) return OpenStateAt(out,L"StateV2",writable,0,error);
    st=RegOpenKeyExW(shared,L"StateV2",0,KEY_READ,&root);
    RegCloseKey(shared);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND)
        return OpenStateAt(out,L"StateV2",writable,0,error);
    if(st!=ERROR_SUCCESS){*error=st;return Status(st);}
    {
        WCHAR active[33];
        st=String(root,L"Active",active,33);
        if(st==ERROR_SUCCESS) {
            if(!TransactionHexName(active)){RegCloseKey(root);*error=ERROR_INVALID_DATA;return AMDGPU_STATE_SCHEMA;}
            legacyActive=TRUE;
        } else if(st!=ERROR_FILE_NOT_FOUND) {
            RegCloseKey(root);*error=st;
            return st==ERROR_INVALID_DATA?AMDGPU_STATE_SCHEMA:Status(st);
        }
    }
    result=ScanAdapterSubkeys(root,&activeAdapters,&unfinishedAdapters,solePath,ARRAYSIZE(solePath),error);
    RegCloseKey(root);
    if(result!=AMDGPU_STATE_OK) return result;
    if((legacyActive?1u:0u)+activeAdapters>1u) {
        *error=ERROR_INVALID_DATA;
        return AMDGPU_STATE_SCHEMA;
    }
    if(!legacyActive && activeAdapters==1u) return OpenStateAt(out,solePath,writable,0,error);
    return OpenStateAt(out,L"StateV2",writable,0,error);
}
unsigned int AmdgpuWindowsStateOpenSource(AMDGPU_WINDOWS_STATE **out,unsigned int writable,DWORD *error)
{ return OpenStateAt(out,L"StateV2",writable,1,error); }
void AmdgpuWindowsStateClose(AMDGPU_WINDOWS_STATE *s)
{
    if(!s) return;
    if(s->volatile_data) RegCloseKey(s->volatile_data);
    if(s->data) RegCloseKey(s->data);
    if(s->generation) RegCloseKey(s->generation);
    if(s->root) RegCloseKey(s->root);
    if(s->package) HeapFree(GetProcessHeap(),0,s->package);
    HeapFree(GetProcessHeap(),0,s);
}
static unsigned int Fetch(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{
    AMDGPU_WINDOWS_STATE *s=(AMDGPU_WINDOWS_STATE*)context;
    HKEY root,key=NULL; WCHAR path[128],name[128]; DWORD bytes=capacity,type=0,error=0; unsigned int result;
    LSTATUS status;
    if(source==AMDGPU_STATE_FACTORY) {
        result=Package(s,&error); v->os_error=error;
        if(result!=AMDGPU_STATE_OK) return result;
        return AmdgpuStatePackageRead(s->package,s->package_bytes,spec,v,data,capacity);
    }
    if(Name(spec->path,path,128) || Name(spec->name,name,128)) return AMDGPU_STATE_INVALID_ARGUMENT;
    root=spec->kind==AMDGPU_STATE_VOLATILE?s->volatile_data:s->data;
    if(!root) return AMDGPU_STATE_ABSENT;
    status=RegOpenKeyExW(root,path,0,KEY_QUERY_VALUE,&key);
    if(status==ERROR_SUCCESS) {
        status=RegQueryValueExW(key,name,NULL,&type,(BYTE*)data,&bytes);
        RegCloseKey(key);
    }
    v->os_error=status; v->type=type; v->bytes=bytes;
    return Status(status);
}
unsigned int AmdgpuWindowsStateQuery(AMDGPU_WINDOWS_STATE *s,const char *path,const char *name,
    unsigned int mode,AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{
    unsigned int result; DWORD error=0;
    if(!s || !v) return AMDGPU_STATE_INVALID_ARGUMENT;
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,&error,FALSE);
    if(!result) result=AmdgpuStateQuery(AmdgpuStateFind(path,name),mode,Fetch,s,v,data,capacity);
    else { ZeroMemory(v,sizeof(*v)); v->status=result; v->os_error=error; }
    if(!result) {
        result=Identity(s,&error,FALSE);
        if(result) {
            if(data && capacity)SecureZeroMemory(data,capacity);
            ZeroMemory(v,sizeof(*v));v->status=result;v->os_error=error;
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    return result;
}
static unsigned int Change(AMDGPU_WINDOWS_STATE *s,const char *path,const char *name,
    unsigned int type,const void *data,unsigned int bytes,BOOL clear,DWORD *error)
{
    const AMDGPU_STATE_SPEC *spec=AmdgpuStateFind(path,name);
    WCHAR wide_path[128],wide_name[128]; HKEY key=NULL; LSTATUS status;
    HANDLE writer=NULL;
    unsigned int result;
    if(!s || !error) return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=ERROR_SUCCESS;
    if(!spec) return AMDGPU_STATE_UNKNOWN;
    if(!s->writable || s->source || spec->kind==AMDGPU_STATE_VOLATILE ||
       (spec->access!=AMDGPU_STATE_ADMIN && !(clear && spec->access==AMDGPU_STATE_ADMIN_CLEAR)))
        return AMDGPU_STATE_ACCESS;
    if(!clear) { result=AmdgpuStateMayWrite(spec,1,0,type,data,bytes); if(result) return result; }
    else if(spec->kind!=AMDGPU_STATE_SETTING && spec->access!=AMDGPU_STATE_ADMIN_CLEAR) return AMDGPU_STATE_ACCESS;
    if(Name(path,wide_path,128) || Name(name,wide_name,128)) return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=AmdgpuStateWriterLock(&writer);
    if(*error) return Status(*error);
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,error,TRUE);
    if(!result) {
        status=RegOpenKeyExW(s->data,wide_path,0,KEY_SET_VALUE|KEY_QUERY_VALUE,&key);
        if(status==ERROR_SUCCESS) {
            status=clear?RegDeleteValueW(key,wide_name):RegSetValueExW(key,wide_name,0,type,(const BYTE*)data,bytes);
            if(clear && status==ERROR_FILE_NOT_FOUND) status=ERROR_SUCCESS;
            if(status==ERROR_SUCCESS) status=RegFlushKey(key);
            RegCloseKey(key);
        }
        *error=status; result=Status(status);
        if(!result) result=Identity(s,error,TRUE);
    }
    ReleaseSRWLockExclusive(&s->lock);
    AmdgpuStateWriterUnlock(writer);
    return result;
}
unsigned int AmdgpuWindowsStateSet(AMDGPU_WINDOWS_STATE *s,const char *path,const char *name,
    unsigned int type,const void *data,unsigned int bytes,DWORD *error)
{ return Change(s,path,name,type,data,bytes,FALSE,error); }
unsigned int AmdgpuWindowsStateClear(AMDGPU_WINDOWS_STATE *s,const char *path,const char *name,DWORD *error)
{ return Change(s,path,name,0,NULL,0,TRUE,error); }

unsigned int AmdgpuWindowsStateIdentity(AMDGPU_WINDOWS_STATE *s,unsigned char generation[16],DWORD *error)
{
    unsigned int result,i;
    if(!s || !generation || !error)return AMDGPU_STATE_INVALID_ARGUMENT;
    ZeroMemory(generation,16);*error=0;
    AcquireSRWLockShared(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result) {
        for(i=0;i<32;i++) {
            WCHAR c=s->transaction[i];unsigned int digit;
            if(c>=L'0' && c<=L'9')digit=c-L'0';
            else if(c>=L'a' && c<=L'f')digit=c-L'a'+10;
            else {result=AMDGPU_STATE_SCHEMA;break;}
            generation[i/2]=(unsigned char)((generation[i/2]<<4)|digit);
        }
        if(!result)result=Identity(s,error,FALSE);
    }
    if(result)ZeroMemory(generation,16);
    ReleaseSRWLockShared(&s->lock);return result;
}
static BOOL QuadVersion(const char v[32])
{
    unsigned int i,dots=0,digits=0,part=0;
    if(!v[0])return FALSE;
    for(i=0;i<32;i++) {
        if(!v[i]) {
            if(dots!=3 || !digits)return FALSE;
            for(;i<32;i++)if(v[i])return FALSE;
            return TRUE;
        }
        if(v[i]=='.'){if(!digits || dots==3)return FALSE;dots++;digits=0;part=0;}
        else if(v[i]>='0' && v[i]<='9'){if(++digits>5)return FALSE;part=part*10+(unsigned int)(v[i]-'0');if(part>65535)return FALSE;}
        else return FALSE;
    }
    return FALSE;
}
static unsigned int TransactionName(const unsigned char id[16],WCHAR text[33])
{
    static const WCHAR digits[]=L"0123456789abcdef";unsigned int i,any=0;
    if(!id) return AMDGPU_STATE_INVALID_ARGUMENT;
    for(i=0;i<16;i++) {text[2*i]=digits[id[i]>>4];text[2*i+1]=digits[id[i]&15];any|=id[i];}
    text[32]=0;return any?AMDGPU_STATE_OK:AMDGPU_STATE_INVALID_ARGUMENT;
}
unsigned int AmdgpuWindowsStateSourceVersion(AMDGPU_WINDOWS_STATE *s,char version[32],DWORD *error)
{
    HKEY metadata=NULL;AMDGPU_TRANSFER_HEADER receipt={0};DWORD type=0,bytes=sizeof(receipt);
    WCHAR tx[33];LSTATUS status;unsigned int result;
    if(!s || !version || !error)return AMDGPU_STATE_INVALID_ARGUMENT;
    ZeroMemory(version,32);*error=0;
    AcquireSRWLockShared(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result) {
        status=RegOpenKeyExW(s->generation,L"Migration",0,KEY_READ,&metadata);*error=status;
        if(status!=ERROR_SUCCESS)result=status==ERROR_FILE_NOT_FOUND?AMDGPU_STATE_INCOMPLETE:Status(status);
    }
    if(!result) {
        status=RegQueryValueExW(metadata,L"Transfer",NULL,&type,(BYTE*)&receipt,&bytes);*error=status;
        if(status!=ERROR_SUCCESS)result=status==ERROR_FILE_NOT_FOUND?AMDGPU_STATE_INCOMPLETE:Status(status);
        else if(type!=REG_BINARY || bytes!=sizeof(receipt) || receipt.magic!=AMDGPU_TRANSFER_MAGIC ||
                receipt.version!=AMDGPU_TRANSFER_VERSION || TransactionName(receipt.transaction,tx) ||
                wcscmp(tx,s->transaction) || !QuadVersion(receipt.destination_version)) {
            result=AMDGPU_STATE_SCHEMA;*error=ERROR_INVALID_DATA;
        }
    }
    if(metadata)RegCloseKey(metadata);
    if(!result)result=Identity(s,error,FALSE);
    if(!result)CopyMemory(version,receipt.destination_version,32);
    else ZeroMemory(version,32);
    ReleaseSRWLockShared(&s->lock);return result;
}
static unsigned int FrozenOwner(AMDGPU_WINDOWS_STATE *s,const WCHAR tx[33],DWORD *error)
{
    WCHAR owner[33];DWORD frozen=0;
    *error=Number(s->root,L"Frozen",&frozen);
    if(*error) return Status(*error);
    if(frozen!=1) return AMDGPU_STATE_INCOMPLETE;
    *error=String(s->root,L"FrozenBy",owner,33);
    if(*error) return Status(*error);
    return wcscmp(owner,tx)?AMDGPU_STATE_SCHEMA:AMDGPU_STATE_OK;
}
unsigned int AmdgpuWindowsStateFreeze(AMDGPU_WINDOWS_STATE *s,const unsigned char transaction[16],DWORD *error)
{
    HANDLE writer=NULL;WCHAR tx[33];DWORD frozen=0;unsigned int result;
    if(!s || !error || !s->writable) return AMDGPU_STATE_ACCESS;
    *error=0;result=TransactionName(transaction,tx);if(result) return result;
    *error=AmdgpuStateWriterLock(&writer);if(*error) return Status(*error);
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result) {
        *error=Number(s->root,L"Frozen",&frozen);result=Status(*error);
        if(!result && frozen) result=FrozenOwner(s,tx,error);
        else if(!result) {
            *error=RegSetValueExW(s->root,L"FrozenBy",0,REG_SZ,(BYTE*)tx,sizeof(tx));
            if(!*error) *error=RegFlushKey(s->root);
            frozen=1;
            if(!*error) *error=RegSetValueExW(s->root,L"Frozen",0,REG_DWORD,(BYTE*)&frozen,4);
            if(!*error) *error=RegFlushKey(s->root);
            result=Status(*error);
        }
    }
    ReleaseSRWLockExclusive(&s->lock);AmdgpuStateWriterUnlock(writer);return result;
}
unsigned int AmdgpuWindowsStateCancelFreeze(AMDGPU_WINDOWS_STATE *s,const unsigned char transaction[16],DWORD *error)
{
    HANDLE writer=NULL;WCHAR tx[33];DWORD frozen=0;unsigned int result;
    if(!s || !error || !s->writable) return AMDGPU_STATE_ACCESS;
    *error=0;result=TransactionName(transaction,tx);if(result) return result;
    *error=AmdgpuStateWriterLock(&writer);if(*error) return Status(*error);
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result) result=FrozenOwner(s,tx,error);
    if(!result) {
        *error=RegSetValueExW(s->root,L"Frozen",0,REG_DWORD,(BYTE*)&frozen,4);
        if(!*error) *error=RegFlushKey(s->root);
        result=Status(*error);
    }
    ReleaseSRWLockExclusive(&s->lock);AmdgpuStateWriterUnlock(writer);return result;
}
// BD-298: a store whose first transaction did not finish. The KMD's Begin of a FRESH or LEGACY handoff creates
// StateV2, Generations\<tx> and its Migration key before it writes Active; a start that stops there leaves a
// store with no Active value (lab 26200, 2026-11-05: the 0.7.216.102 KMD failed AddDevice after that point).
// No generation is active, so no freeze holds such a store.
static unsigned int OpenUnfinished(REGSAM access,HKEY *shared,HKEY *root,BOOL *unfinished,DWORD *error)
{
    LSTATUS status;DWORD type=0,activeAdapters=0,unfinishedAdapters=0;
    unsigned int scan;BOOL legacyHasActive=FALSE;
    *shared=NULL;*root=NULL;*unfinished=FALSE;
    *error=SharedRoot(access,shared);
    if(*error==ERROR_FILE_NOT_FOUND || *error==ERROR_PATH_NOT_FOUND){*error=0;return AMDGPU_STATE_OK;}
    if(*error) return Status(*error);
    status=RegOpenKeyExW(*shared,L"StateV2",0,KEY_READ,root);
    if(status==ERROR_FILE_NOT_FOUND){*root=NULL;return AMDGPU_STATE_OK;}
    *error=status;if(status) {*root=NULL;return Status(status);}
    status=RegQueryValueExW(*root,L"Active",NULL,&type,NULL,NULL);
    if(status==ERROR_SUCCESS || status==ERROR_MORE_DATA) {
        legacyHasActive=TRUE;
        *error=0;
    } else if(status!=ERROR_FILE_NOT_FOUND) {
        *error=status;return Status(status);
    }
    scan=ScanAdapterSubkeys(*root,&activeAdapters,&unfinishedAdapters,NULL,0,error);
    if(scan!=AMDGPU_STATE_OK) return scan;
    if(unfinishedAdapters>0) { *unfinished=TRUE;return AMDGPU_STATE_OK; }
    if(legacyHasActive) return AMDGPU_STATE_OK;
    if(activeAdapters>0) {
        HKEY gens=NULL;LSTATUS gSt=RegOpenKeyExW(*root,L"Generations",0,KEY_READ,&gens);
        LSTATUS fSt=RegQueryValueExW(*root,L"FactoryTransfer",NULL,&type,NULL,NULL);
        if(gens)RegCloseKey(gens);
        if(gSt==ERROR_FILE_NOT_FOUND && fSt==ERROR_FILE_NOT_FOUND) return AMDGPU_STATE_OK;
    }
    *unfinished=TRUE;return AMDGPU_STATE_OK;
}
unsigned int AmdgpuWindowsStateUnfinished(unsigned int *unfinished,DWORD *error)
{
    HKEY shared=NULL,root=NULL;BOOL found=FALSE;unsigned int result;
    if(!unfinished || !error) return AMDGPU_STATE_INVALID_ARGUMENT;
    *unfinished=0;result=OpenUnfinished(KEY_READ,&shared,&root,&found,error);
    if(!result) *unfinished=found?1:0;
    if(root)RegCloseKey(root);if(shared)RegCloseKey(shared);return result;
}
unsigned int AmdgpuWindowsStateFreezeOwner(AMDGPU_WINDOWS_STATE *s,const unsigned char transaction[16],DWORD *error)
{
    WCHAR tx[33];unsigned int result;
    if(!s || !error) return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=0;result=TransactionName(transaction,tx);if(result) return result;
    AcquireSRWLockShared(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result) result=FrozenOwner(s,tx,error);
    ReleaseSRWLockShared(&s->lock);return result;
}
static LSTATUS DeleteValueIfPresent(HKEY key,const WCHAR *name)
{
    LSTATUS st=RegDeleteValueW(key,name);
    return st==ERROR_FILE_NOT_FOUND?ERROR_SUCCESS:st;
}
static LSTATUS DeleteTreeIfPresent(HKEY key,const WCHAR *name)
{
    LSTATUS st=RegDeleteTreeW(key,name);
    return (st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND)?ERROR_SUCCESS:st;
}
static LSTATUS HasAdapterSubkeys(HKEY stateRoot,BOOL *hasAny)
{
    HKEY adapters=NULL;DWORD subkeys=0;LSTATUS st;
    *hasAny=FALSE;
    st=RegOpenKeyExW(stateRoot,L"Adapters",0,KEY_READ,&adapters);
    if(st==ERROR_FILE_NOT_FOUND || st==ERROR_PATH_NOT_FOUND) return ERROR_SUCCESS;
    if(st!=ERROR_SUCCESS) return st;
    st=RegQueryInfoKeyW(adapters,NULL,NULL,NULL,&subkeys,NULL,NULL,NULL,NULL,NULL,NULL,NULL);
    RegCloseKey(adapters);
    if(st==ERROR_SUCCESS) *hasAny=(subkeys>0);
    return st;
}
unsigned int AmdgpuWindowsStateRetire(AMDGPU_WINDOWS_STATE *s,const unsigned char transaction[16],DWORD *error)
{
    HANDLE writer=NULL;HKEY shared=NULL,current=NULL,writableRoot=NULL;WCHAR tx[33];unsigned int result;
    AMDGPU_WINDOWS_STATE observed;
    if(!s || !error)return AMDGPU_STATE_INVALID_ARGUMENT;
    *error=0;if(!s->writable || s->source)return AMDGPU_STATE_ACCESS;
    result=TransactionName(transaction,tx);if(result)return result;
    *error=AmdgpuStateWriterLock(&writer);if(*error)return Status(*error);
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result)result=FrozenOwner(s,tx,error);
    if(!result){*error=SharedRoot(KEY_READ|KEY_WRITE|DELETE,&shared);result=Status(*error);}
    if(!result){*error=RegOpenKeyExW(shared,s->root_path,0,KEY_READ,&current);result=Status(*error);}
    if(!result) {
        // Revalidate the child named for deletion under the newly opened SCM
        // parent; an old retained handle is never authority to delete new state.
        ZeroMemory(&observed,sizeof(observed));observed.root=current;
        CopyMemory(observed.transaction,s->transaction,sizeof(observed.transaction));
        result=Identity(&observed,error,FALSE);
        if(!result)result=FrozenOwner(&observed,tx,error);
    }
    if(!result) {
        if(s->is_adapter_subtree) {
            *error=RegDeleteTreeW(shared,s->root_path);result=Status(*error);
            if(!result){*error=RegFlushKey(shared);result=Status(*error);}
        } else {
            BOOL keepAdapters=FALSE;
            *error=HasAdapterSubkeys(current,&keepAdapters);result=Status(*error);
            if(!result && !keepAdapters) {
                *error=RegDeleteTreeW(shared,L"StateV2");result=Status(*error);
                if(!result){*error=RegFlushKey(shared);result=Status(*error);}
            } else if(!result) {
                // Preserve StateV2\Adapters\* for other adapters while retiring legacy StateV2.
                *error=RegOpenKeyExW(shared,L"StateV2",0,KEY_READ|KEY_WRITE|DELETE,&writableRoot);
                result=Status(*error);
                if(!result){*error=DeleteValueIfPresent(writableRoot,L"Active");result=Status(*error);}
                if(!result){*error=DeleteValueIfPresent(writableRoot,L"Frozen");result=Status(*error);}
                if(!result){*error=DeleteValueIfPresent(writableRoot,L"FrozenBy");result=Status(*error);}
                if(!result){*error=DeleteValueIfPresent(writableRoot,L"FactoryTransfer");result=Status(*error);}
                if(!result){*error=DeleteTreeIfPresent(writableRoot,L"Generations");result=Status(*error);}
                if(!result){*error=DeleteTreeIfPresent(writableRoot,L"Volatile");result=Status(*error);}
                if(!result){*error=RegFlushKey(writableRoot);result=Status(*error);}
                if(!result){*error=RegFlushKey(shared);result=Status(*error);}
            }
        }
    }
    if(writableRoot)RegCloseKey(writableRoot);
    if(current)RegCloseKey(current);if(shared)RegCloseKey(shared);
    ReleaseSRWLockExclusive(&s->lock);AmdgpuStateWriterUnlock(writer);return result;
}
unsigned int AmdgpuWindowsCaptureCurrent(AMDGPU_WINDOWS_STATE *s,const AMDGPU_TRANSFER_HEADER *metadata,
    void *buffer,unsigned int capacity,unsigned int *bytes,DWORD *error)
{
    HANDLE writer=NULL;WCHAR tx[33],source[33];unsigned int result;
    if(!s || !metadata || !bytes || !error) return AMDGPU_STATE_INVALID_ARGUMENT;
    *bytes=0;*error=0;
    if(!s->writable) return AMDGPU_STATE_ACCESS;
    if(metadata->origin!=AMDGPU_TRANSFER_CURRENT) return AMDGPU_STATE_SCHEMA;
    result=TransactionName(metadata->transaction,tx);if(result) return result;
    result=TransactionName(metadata->source_generation,source);if(result) return result;
    *error=AmdgpuStateWriterLock(&writer);if(*error) return Status(*error);
    AcquireSRWLockExclusive(&s->lock);
    result=Identity(s,error,FALSE);
    if(!result && wcscmp(source,s->transaction)) result=AMDGPU_STATE_SCHEMA;
    if(!result) result=FrozenOwner(s,tx,error);
    if(!result) result=AmdgpuTransferCapture(metadata,Fetch,s,buffer,capacity,bytes);
    if(!result) result=Identity(s,error,FALSE);
    if(result) *bytes=0;
    ReleaseSRWLockExclusive(&s->lock);AmdgpuStateWriterUnlock(writer);return result;
}
