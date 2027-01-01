# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The recorder of hardware accesses on the host: driver/kmd/access_record.c, access_record.h and access_hook.h, and the
# writer of its files, GuardKeepBinary of driver/kmd/guard.c.
#
#   pwsh -NoProfile -File driver\kmd\test\run_access_record.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# Each mutation removes one rule from a copy of the source, and the test must then fail:
#   lost     accesses behind the end of the buffer are not counted
#   order    a write of 32 bits is recorded after it went out
#   writers  the buffer is freed while another thread is in the recorder
#   inside   a thread that is still in the recorder at the end does not count as a lost record
#   kind     a record has its kind before its values, so a reader takes one without values for a complete one
#   owner    an entry inside another one opens a second recording
#   maps     the mappings of an earlier entry are missing in the recording
#   begin    a recording takes the mappings over, and records the new ones a moment later
#   end      the two records of a mapping go into the recorder one by one, so a recording can end between them
#   map      a mapping that a recording overtook is not in it
#   again    a mapping that a recording overtook counts nowhere for a moment, so the recording can end without it
#   unmap    an unmap that a recording overtook is not in it, so the mapping lives on in the recording
#   borrow   an access of an interrupt or a DPC has the number of the thread below it
#   count    the value of a read has as many bytes as Windows says, and not at most the length of the buffer
#   place    the slot and the offset of a bus data read are one number
#   gone     an unmap of an address that is not in the table takes one off the count of the mappings without a place
#   length   an unmap that gives no length is recorded without it
#   failed   a map that dxgkrnl refused has no status
#   refused  an unmap that dxgkrnl refused does not count as a mapping that later recordings can miss
#   taken    this count is taken before the calls from before the recording are done
#   early    a copy of physical memory is recorded before Windows made it
#   foreign  a start for another device object changes the interface of the adapter that runs
#   attempt  a report can take the number of the preceding recording
#   result   an inventory stop ignores a failed recording write
#   keeplog  a recorded start loses its result when KeepLog is off
#   logapcs  a recorded start can wait for file I/O with special APCs disabled
#   clock    the return line has the time after Start instead of its recording number
#   answer   the final log still says planned stop after a write error
#   logorder the text log is kept before it gets the final return
#   open     a closed recording still gives a start number
#   prior    a report from a previous start changes the result of a later start
#   short    a write that ends with success before its last byte counts as a complete one
#   apcs     the writer starts in a guarded region, where the end of its write never comes
#   keep     the result of a recording goes over the registry value of the keep log
#   unload   the unload of the driver does not wait for a thread of Windows that is still in the recorder
#   init     the lock of the mappings gets its value with the switch, so after the first functions of DriverEntry
#   name     a second recording of one entry in the same moment of the system clock wants the same file name
#   late     a read enters the recorder when the device answered, so a recording can end without it
#   out      a write leaves the recorder before it goes out, so it can reach the device after the end of its recording
#   after    an access that comes after the end keeps the buffer of the recording
#   before   an entry runs while an access from before its recording still goes on
#   missed   an access from before the recording that does not end in time does not count as a lost record
#   quiet    an entry without a recording says nothing in the log
#   ranges   the file of a stop does not have the memory ranges of the device
#   moved    the ranges of the first start stay, also when Windows gives other ones at the next start
param([Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','lost','order','writers','inside','kind','owner','maps','begin','end','unmap','borrow','count','place','gone','length','failed','refused','taken','early','foreign','short','attempt','result','prior','open','answer','logorder','clock','keeplog','logapcs','apcs','keep','unload','init','name','late','out','after','before','missed','map','again','quiet','ranges','moved')][string]$Mutation='none')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
$source=(Get-Content -Raw "$repo/driver/kmd/access_record.c").Replace("`r`n","`n")
$guard=(Get-Content -Raw "$repo/driver/kmd/guard.c").Replace("`r`n","`n")
$ordinal=[StringComparison]::Ordinal
$first=$guard.IndexOf('static NTSTATUS KeepWriteAll(',$ordinal);$last=$guard.IndexOf("`nNTSTATUS GuardKeepBinary(",$ordinal)
if($first -lt 0 -or $last -lt $first){throw 'guard.c has no KeepWriteAll with GuardKeepBinary after it'}
$writer=$guard.Substring($first,$guard.IndexOf("`n}`n",$last,$ordinal)+3-$first)
$begin=$guard.IndexOf('void GuardLogKeep(void)',$ordinal)
$end=$guard.IndexOf("`nvoid GuardLogKeepRecording(void)",$ordinal)
if($begin -lt 0 -or $end -lt $begin -or $first -lt $end){throw 'guard.c has no keep rules before KeepWriteAll'}
$rules=$guard.Substring($begin,$guard.IndexOf("`n}`n",$end,$ordinal)+3-$begin)+"#endif`n"
function GuardFunction([string]$Signature) {
    $from=$guard.IndexOf($Signature,$ordinal)
    if($from -lt 0 -or $guard.LastIndexOf($Signature,$ordinal) -ne $from){throw "Missing or duplicate $Signature"}
    $end=$guard.IndexOf("`n}`n",$from,$ordinal)
    if($end -le $from){throw "No end of $Signature"}
    return $guard.Substring($from,$end+3-$from)
}
$reader=(GuardFunction 'static NTSTATUS ReadDword(')+(GuardFunction 'static NTSTATUS ParameterOrDefaultDword(')
$selector=(GuardFunction 'void GuardLabReadAccessRecord(')+(GuardFunction 'BOOLEAN GuardKeepActive(void)')
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
switch($Mutation) {
    'lost'    {$source=Edit $source '{ InterlockedIncrement(&g_Access.Lost); return; }' '{ return; }'}
    'order'   {$source=Edit $source "    AccessAdd(one, BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());`n    (WRITE_REGISTER_ULONG)(Register, Value);`n" "    (WRITE_REGISTER_ULONG)(Register, Value);`n    AccessAdd(one, BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());`n"}
    'writers' {$source=Edit $source "until the driver is loaded again`");`n        return written;`n" "until the driver is loaded again`");`n"}
    'inside'  {$source=Edit $source '(ULONG)(g_Access.Lost + inside)' '(ULONG)g_Access.Lost'}
    'kind'    {$source=Edit $source "    now = KeQueryPerformanceCounter(NULL);`n    record = &g_Access.Records[at];`n" "    record = &g_Access.Records[at];`n    record->Kind = Kind;`n    now = KeQueryPerformanceCounter(NULL);`n"}
    'owner'   {$source=Edit $source 'InterlockedCompareExchange(&g_Access.Busy, 1, 0) != 0' '(InterlockedExchange(&g_Access.Busy, 1), 0)'}
    'maps'    {$source=Edit $source 'if (g_Access.Map[i].Base == 0) continue;' 'continue;'}
    'begin'   {$source=Edit $source "    InterlockedOr(&g_Access.Gate, GATE_OPEN);`n    KeReleaseSpinLock(&g_Access.MapLock, irql);`n" "    KeReleaseSpinLock(&g_Access.MapLock, irql);`n    (KeDelayExecutionThread)(KernelMode, FALSE, &now);`n    InterlockedOr(&g_Access.Gate, GATE_OPEN);`n"}
    'end'     {$source=Edit $source "        Put(BC250_ACCESS_MAP_BYTES, 0, (ULONG_PTR)Base, Bytes, Caller, irql);`n" "        AccessLeave(*One); *One = AccessEnter();`n        AccessAdd(*One, BC250_ACCESS_MAP_BYTES, 0, (ULONG_PTR)Base, Bytes, Caller);`n"}
    'unmap'   {$source=Edit $source "    *One = AccessEnterAgain(*One);`n    for (i = 0;" "    for (i = 0;"}
    'borrow'  {$source=Edit $source "Irql > DISPATCH_LEVEL || (Irql == DISPATCH_LEVEL && KeIsExecutingDpc())`n                         ? 0 : HandleToULong(PsGetCurrentThreadId())" 'HandleToULong(PsGetCurrentThreadId())'}
    'count'   {$source=Edit $source 'min(Came, Bytes)' 'Came'}
    'place'   {$source=Edit $source '(ULONGLONG)min(Slot, 0xFFFFu) << 16 | min(Offset, 0xFFFFu)' '(Slot + Offset)'}
    'gone'    {$source=Edit $source "        g_Access.Map[i].Base = 0;`n    }`n" "        g_Access.Map[i].Base = 0;`n    } else if (g_Access.MapsLost != 0) g_Access.MapsLost--;`n"}
    'length'  {$source=Edit $source "        if (Bytes == 0) Bytes = g_Access.Map[i].Bytes;`n" ''}
    'failed'  {$source=Edit $source "Bytes, _ReturnAddress());`n    if (!NT_SUCCESS(status)) AccessAdd(one, BC250_ACCESS_FAILED, 0, 0, (ULONG)status, _ReturnAddress());`n" "Bytes, _ReturnAddress());`n"}
    'refused' {$source=Edit $source "        if (known) InterlockedIncrement(&g_Access.MapsLost);`n" ''}
    'taken'   {$count="    g_Access.MapsMissing = (ULONG)g_Access.MapsLost;    // after them: one can be an unmap that dxgkrnl refuses`n"
               $source=Edit $source $count ''; $source=Edit $source "    InterlockedOr(&g_Access.Gate, GATE_OPEN);`n" "$count    InterlockedOr(&g_Access.Gate, GATE_OPEN);`n"}
    'early'   {$source=Edit $source "    NTSTATUS status = (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);`n    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)`n        AccessAdd(one, BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());`n" "    NTSTATUS status;`n    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)`n        AccessAdd(one, BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());`n    status = (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);`n"}
    'foreign' {$source=Edit $source ' && device != NULL && AdapterOwnerIs(device->PhysicalDeviceObject)' ''}
    'open'    {$source=Edit $source 'if ((InterlockedCompareExchange(&g_Access.Gate, 0, 0) & GATE_OPEN) == 0) return 0;' ''}
    'prior'   {$source=Edit $source 'g_Access.InventorySaved = FALSE;' '(void)0;'}
    'keeplog' {$source=Edit $source "attempt, written);`n        GuardLogKeepRecording();" "attempt, written);`n        GuardLogKeep();"}
    'logapcs' {$rules=Edit $rules ' || KeAreAllApcsDisabled()' ''}
    'clock'   {$source=Edit $source 'ULONGLONG attempt = AccessAttempt();' 'LARGE_INTEGER now; KeQuerySystemTime(&now); ULONGLONG attempt = (ULONGLONG)now.QuadPart;'}
    'answer'  {$source=Edit $source ', status, attempt, written);' ', STATUS_REQUEST_ABORTED, attempt, written);'}
    'logorder' {
        $line='        GuardLog("access: start return 0x%08X, attempt %llu, file 0x%08X", status, attempt, written);'
        $keep='        GuardLogKeepRecording();'
        $source=Edit $source "$line`n$keep" "$keep`n$line"
    }
    'result'  {$source=Edit $source 'written = RecordingEnd("start", status);' 'written = RecordingEnd("start", status); written = STATUS_SUCCESS;'}
    'attempt' {$source=Edit $source 'if (InterlockedCompareExchangePointer(&g_Access.StartThread, NULL, NULL) != PsGetCurrentThreadId()) return 0;' ''}
    'short'   {$writer=Edit $writer 'NT_SUCCESS(status) && io.Information != Bytes ? STATUS_UNEXPECTED_IO_ERROR : status' 'status'}
    'apcs'    {$writer=Edit $writer ' || KeAreAllApcsDisabled()' ''}
    'keep'    {$writer=Edit $writer "        }`n    }`n    return status;`n" "        }`n    }`n    KeepStatus(status);`n    return status;`n"}
    'init'    {$source=Edit $source "    KeInitializeSpinLock(&g_Access.MapLock);`n}`n" "}`n"; $source=Edit $source "    g_LabAccessRecord = Value == 1;`n" "    KeInitializeSpinLock(&g_Access.MapLock);`n    g_LabAccessRecord = Value == 1;`n"}
    'name'    {$writer=Edit $writer '++tries < 32' '++tries < 1'}
    'late'    {$source=Edit $source "    LONG one = AccessEnter();`n    ULONG value = (READ_REGISTER_ULONG)(Register);`n" "    ULONG value = (READ_REGISTER_ULONG)(Register);`n    LONG one = AccessEnter();`n"}
    'out'     {$source=Edit $source "    (WRITE_REGISTER_ULONG)(Register, Value);`n    AccessLeave(one);`n" "    AccessLeave(one);`n    (WRITE_REGISTER_ULONG)(Register, Value);`n"}
    'after'   {$source=Edit $source '& GATE_ALL_IN) != 0) {' '& (GATE_ALL_IN | GATE_ALL_OUT)) != 0) {'}
    'before'  {$source=Edit $source "    InterlockedExchangeAdd(&g_Access.Lost, StillGoingOn(GATE_ALL_OUT) / GATE_OUT);`n" ''}
    'missed'  {$source=Edit $source 'InterlockedExchangeAdd(&g_Access.Lost, StillGoingOn(GATE_ALL_OUT) / GATE_OUT);' '(void)StillGoingOn(GATE_ALL_OUT);'}
    'map'     {$source=Edit $source "    *One = AccessEnterAgain(*One);`n    if (Base != NULL) {`n" "    if (Base != NULL) {`n"}
    'again'   {$source=Edit $source "    again = AccessEnter();`n    AccessLeave(One);`n" "    AccessLeave(One);`n    again = AccessEnter();`n"}
    'quiet'   {$source=Edit $source "        GuardLog(`"access: no recording of %s, another one has the buffer`", Entry);`n" ''}
    'unload'  {$source=Edit $source "    while (StillGoingOn(GATE_ALL_IN | GATE_ALL_OUT) != 0) {}`n" ''}
    'ranges'  {$source=Edit $source "    for (i = 0; i < g_Access.Ranges; i++)`n        Put(BC250_ACCESS_RANGE, 0, g_Access.Range[i].Physical, g_Access.Range[i].Bytes, __ImageBase, irql);`n" ''}
    'moved'   {$source=Edit $source "    if (list != NULL) {`n" "    if (list != NULL && g_Access.Ranges == 0) {`n"}
}
$source=[regex]::Replace($source,'(?m)^#include[^\r\n]*','')
$template=Get-Content -Raw "$PSScriptRoot/access_record_test.c"
foreach($place in '/* ACTUAL_RECORDER */','/* ACTUAL_KEEP_RULES */','/* ACTUAL_WRITER */','/* ACTUAL_READER */','/* ACTUAL_SELECTOR */'){
    if($template.Split(@($place),[StringSplitOptions]::None).Count -ne 2){throw "The test has no single place $place"}
}
[IO.File]::WriteAllText("$Out/actual.c",$template.Replace('/* ACTUAL_KEEP_RULES */',$rules).Replace('/* ACTUAL_WRITER */',$writer).Replace('/* ACTUAL_RECORDER */',$source).
    Replace('/* ACTUAL_READER */',$reader).Replace('/* ACTUAL_SELECTOR */',$selector))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
$flags='/nologo','/TC','/W4','/WX','/O2','/MT'
if($Mutation -ne 'none'){$flags+='/wd4189','/wd4702','/wd4101'}     # a removed line can leave an unused name
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $flags "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\access_record_test.exe" "$Out\actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'Access recorder test compile failed'}
$lines=@(& "$Out/access_record_test.exe");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -eq 0 -or -not ($lines -match '^FAIL line')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
