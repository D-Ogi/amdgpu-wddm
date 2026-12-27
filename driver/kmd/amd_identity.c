/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The FSR 4 identity answer: the kernel binding (docs/design/fsr4-identity.md).
//
// AMD's FidelityFX upscaler DLL 4.x reads AMD's family and revision from a 608-byte UMDRIVERPRIVATE query and
// selects its RDNA 2 INT8 provider only for a Navi 2x revision. This file answers that query per process: the
// Navi 22 revision for a process that is ON, the BC-250's own revision for a process that is OFF. Our own caps
// (1472 bytes and more, the BC25 blob) do not change, so our UMDs keep the true identity.
//
// What lives where:
//   amd_identity_policy.c  the anti-cheat list, the precedence and the reply bytes (host-tested,
//                          test/amd_identity_test.c)
//   this file              the process record, the 608-byte answer, the shell's escape and the lab log lines
//   wddm.c                 the hooks: Bc250WddmCreateProcess calls AmdIdentityProcessCreate, QueryAdapterInfo
//                          (UMDRIVERPRIVATE, 608 bytes) AmdIdentityQuery; WddmProcessIdentity maps a handle
//   display.c              Bc250Escape sends BC250_ESCAPE_SET_PROCESS_POLICY to AmdIdentityEscape
//   driver/umd/d3d12/fsr-identity.h  the sender: the D3D12 shell, at every device creation, with or without a value
//
// No registry value is read here: the per-game and global setting FsrUpgrade is the control application's, under
// HKLM\SOFTWARE\amdgpu-wddm\Graphics, and only the shell reads it (app-settings-core.h). The KMD opens no key
// outside its own driver keys.
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "amd_identity.h"

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#define AMD_IDENTITY_LOG_LINES 32

static BOOLEAN AmdIdentityLogSlot(_Inout_opt_ volatile LONG* LogLines)
{
    if (LogLines == NULL || InterlockedCompareExchange(LogLines, 0, 0) >= AMD_IDENTITY_LOG_LINES)
        return FALSE;
    return Bc250LogFirst(InterlockedIncrement(LogLines), AMD_IDENTITY_LOG_LINES);
}
#endif

// The index of the first zero character in Name[0..Chars), or Chars when there is none.
static UINT AmdIdentityEnd(_In_reads_opt_(Chars) const WCHAR* Name, UINT Chars)
{
    UINT end = 0;

    if (Name == NULL) return 0;
    while (end < Chars && Name[end] != 0) end++;
    return end;
}

// Name[From..End) in ASCII ('?' for any other character), at most Size-1 characters.
static void AmdIdentityAscii(_Out_writes_(Size) char* Out, ULONG Size, _In_reads_opt_(End) const WCHAR* Name, UINT From,
    UINT End)
{
    UINT i;
    ULONG n = 0;

    if (Name != NULL)
        for (i = From; i < End && n + 1 < Size; i++) Out[n++] = (Name[i] >= 0x20 && Name[i] < 0x7F) ? (char)Name[i] : '?';
    Out[n] = 0;
}

// The file name part of Name[0..Chars) in ASCII, at most Size-1 characters. Returns the index where the file name
// part starts.
static UINT AmdIdentityNarrow(_Out_writes_(Size) char* Out, ULONG Size, _In_reads_opt_(Chars) const WCHAR* Name,
    UINT Chars)
{
    UINT i, start = 0, end = AmdIdentityEnd(Name, Chars);

    for (i = 0; i < end; i++) if (Name[i] == L'\\' || Name[i] == L'/') start = i + 1;
    AmdIdentityAscii(Out, Size, Name, start, end);
    return start;
}

// The names' flags and the shell's value, as one consistent read of the shell word.
static unsigned int AmdIdentityFacts(_In_ BC250_AMD_IDENTITY_PROCESS* Process, _Out_ unsigned int* Shell)
{
    ULONG word = (ULONG)InterlockedCompareExchange(&Process->Shell, 0, 0);

    *Shell = word & 0xFFu;
    return Process->NameFlags | ((word >> 8) & 0xFFu);
}

void AmdIdentityProcessCreate(_Out_ BC250_AMD_IDENTITY_PROCESS* Process, _In_reads_opt_(Chars) const WCHAR* Name,
    UINT Chars)
{
    RtlZeroMemory(Process, sizeof(*Process));
    // What dxgkrnl gave is kept for the log before NULL clears the length: whether it is a full path, a file name, a
    // shortened name or nothing is measured on the lab (the kit's long-name arm), not assumed here. Nothing is read
    // past ProcessNameLength characters.
    Process->NamePointer = Name != NULL;
    Process->NameChars = Chars;
    if (Name == NULL) Chars = 0;
    Process->NameEnd = AmdIdentityEnd(Name, Chars);
    Process->NameFirst = Chars ? Name[0] : 0;
    Process->NameFlags = Bc250AmdIdentityNameFlags((const unsigned short*)Name, Chars);
    Process->NameFileAt = AmdIdentityNarrow(Process->Image, sizeof(Process->Image), Name, Chars);
    AmdIdentityAscii(Process->Head, sizeof(Process->Head), Name, 0, Process->NameEnd);
}

NTSTATUS AmdIdentityQuery(_In_opt_ BC250_AMD_IDENTITY_PROCESS* Process,
    _In_opt_ const BC250_GPU_CAPABILITY* Capability, _Inout_opt_ volatile LONG* LogLines,
    _Out_writes_bytes_(Bytes) void* Out, UINT Bytes)
{
    unsigned int shell = BC250_AMD_IDENTITY_SHELL_NONE, names = 0, source = 0;
    int on, claim = Capability != NULL && Capability->Fsr4Claim != BC250_FSR4_CLAIM_NONE;

    if (Process != NULL) names = AmdIdentityFacts(Process, &shell);
    on = Bc250AmdIdentityDecide(Process != NULL, names, shell, claim, &source);
    if (!Bc250AmdIdentityFill(Out, Bytes, on, Capability)) return STATUS_INVALID_PARAMETER;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    // One line for each process's first answer (every answer without a process), at most AMD_IDENTITY_LOG_LINES.
    // With a process, two more lines: what DXGKARG_CREATEPROCESS held at CreateProcess (whether pProcessName was set,
    // ProcessNameLength, the index of the first zero character, the index of the file name, the NAME_* bits of that
    // name alone, without the shell's; then its first 31 characters and the value of the first one). They measure
    // the form of dxgkrnl's name. They are written here and not at CreateProcess, so that only processes that ask
    // for the identity use log lines.
    if ((Process == NULL || InterlockedExchange(&Process->Logged, 1) == 0) && AmdIdentityLogSlot(LogLines)) {
        GuardLog("fsr4-identity: query image %s source %s revision 0x%02X names 0x%X shell %u",
            (Process != NULL && Process->Image[0]) ? Process->Image : "-", Bc250AmdIdentitySourceName(source),
            (on && claim) ? Capability->RevisionClaim : Capability != NULL ? Capability->RevisionOwn : 0u,
            names, shell);
        if (Process != NULL && AmdIdentityLogSlot(LogLines))
            GuardLog("fsr4-identity: dxgkrnl name %s ptr %lu chars %lu end %lu at %lu names 0x%lX",
                Process->Image[0] ? Process->Image : "-", Process->NamePointer, Process->NameChars, Process->NameEnd,
                Process->NameFileAt, Process->NameFlags);
        if (Process != NULL && AmdIdentityLogSlot(LogLines))
            GuardLog("fsr4-identity: dxgkrnl head %s first 0x%04lX", Process->Head[0] ? Process->Head : "-",
                Process->NameFirst);
    }
#else
    (void)LogLines;
#endif
    return STATUS_SUCCESS;
}

void AmdIdentityEscape(_In_opt_ BC250_AMD_IDENTITY_PROCESS* Process,
    _In_opt_ const BC250_GPU_CAPABILITY* Capability, _Inout_opt_ volatile LONG* LogLines,
    _Inout_ BC250_ESCAPE_PROCESS_POLICY* Data)
{
    unsigned int imageFlags, names, shell, source = 0, word = 0, before;
    int on, claim = Capability != NULL && Capability->Fsr4Claim != BC250_FSR4_CLAIM_NONE;

    C_ASSERT(BC250_PROCESS_POLICY_FSR_OFF == BC250_AMD_IDENTITY_FSR_OFF);
    C_ASSERT(BC250_PROCESS_POLICY_FSR_ON == BC250_AMD_IDENTITY_FSR_ON);
    C_ASSERT(BC250_PROCESS_POLICY_FSR_UNSET == BC250_AMD_IDENTITY_FSR_UNSET);
    Data->Version = BC250_KMD_VERSION;
    Data->Answer = 0; Data->Source = 0; Data->NameFlags = 0; Data->Reserved1 = 0;
    if (Data->AbiVersion != BC250_PROCESS_POLICY_ABI || Data->FsrIdentity > BC250_PROCESS_POLICY_FSR_UNSET ||
        Data->Reserved0 != 0) {
        Data->Status = BC250_ESCAPE_STATUS_REFUSED;
        Data->NtStatus = (ULONG)STATUS_INVALID_PARAMETER;
        return;
    }
    if (Process == NULL) {
        // No process handle from dxgkrnl: the query of this process has none either and answers OFF.
        Data->Status = BC250_ESCAPE_STATUS_REFUSED;
        Data->NtStatus = (ULONG)STATUS_NOT_FOUND;
        return;
    }
    // The shell's own image name goes through the same list, so a listed game stays OFF even when dxgkrnl gave no
    // name or a shortened one. The shell sends it at every device creation, FSR_UNSET included, so the list never
    // depends on the form of dxgkrnl's name alone. Image may lack a terminating zero; the policy reads at most its
    // array. The value was checked above, so the word is always written.
    imageFlags = Bc250AmdIdentityNameFlags(Data->Image, BC250_PROCESS_POLICY_IMAGE_CHARS);
    (void)Bc250AmdIdentityShellWord(Data->FsrIdentity, imageFlags, &word);
    before = (unsigned int)InterlockedExchange(&Process->Shell, (LONG)word);
    names = AmdIdentityFacts(Process, &shell);
    on = Bc250AmdIdentityDecide(TRUE, names, shell, claim, &source);
    Data->Answer = (ULONG)on;
    Data->Source = source;
    Data->NameFlags = names;
    Data->Status = BC250_ESCAPE_STATUS_DONE;
    Data->NtStatus = 0;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    // Every D3D12 process sends this escape at every device creation, so only a change of the record is logged: of an
    // escape with a value, and of an FSR_UNSET escape whose shell name is listed while dxgkrnl's name is not (the
    // case the shell's name exists for). A repeat writes the same word and logs nothing. Within
    // AMD_IDENTITY_LOG_LINES.
    if (before != word &&
        (Data->FsrIdentity != BC250_PROCESS_POLICY_FSR_UNSET ||
         ((imageFlags & BC250_AMD_IDENTITY_NAME_LISTED) && !(Process->NameFlags & BC250_AMD_IDENTITY_NAME_LISTED))) &&
        AmdIdentityLogSlot(LogLines)) {
        char image[48];
        AmdIdentityNarrow(image, sizeof(image), (const WCHAR*)Data->Image, BC250_PROCESS_POLICY_IMAGE_CHARS);
        GuardLog("fsr4-identity: shell image %s FsrUpgrade %lu source %s revision 0x%02X names 0x%X",
            image[0] ? image : "-", Data->FsrIdentity, Bc250AmdIdentitySourceName(source),
            (on && claim) ? Capability->RevisionClaim : Capability != NULL ? Capability->RevisionOwn : 0u, names);
    }
#else
    (void)LogLines;
#endif
}
