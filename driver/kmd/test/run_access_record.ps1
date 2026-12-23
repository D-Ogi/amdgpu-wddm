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
#   end      a recording ends without the lock of the mappings, so between the two records of a new one
#   unmap    an unmap is recorded before the lock, so a recording can begin with a mapping that is gone
#   borrow   an access of an interrupt or a DPC has the number of the thread below it
#   count    the value of a read has as many bytes as Windows says, and not at most the length of the buffer
#   place    the slot and the offset of a bus data read are one number
#   gone     an unmap of an address that is not in the table takes one off the count of the mappings without a place
#   early    a copy of physical memory is recorded before Windows made it
#   foreign  a start for another device object changes the interface of the adapter that runs
#   short    a write that ends with success before its last byte counts as a complete one
#   apcs     the writer starts in a guarded region, where the end of its write never comes
#   keep     the result of a recording goes over the registry value of the keep log
#   unload   the buffer that a thread still had goes back before the unload of the driver joined this thread
#   init     the lock of the mappings gets its value with the switch, so after the first functions of DriverEntry
#   name     a second recording of one entry in the same moment of the system clock wants the same file name
#   late     a thread that enters the recorder after the end for one moment blocks all later recordings
#   quiet    an entry without a recording says nothing in the log
param([Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','lost','order','writers','inside','kind','owner','maps','begin','end','unmap','borrow','count','place','gone','early','foreign','short','apcs','keep','unload','init','name','late','quiet')][string]$Mutation='none')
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
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
switch($Mutation) {
    'lost'    {$source=Edit $source '{ InterlockedIncrement(&g_Access.Lost); return; }' '{ return; }'}
    'order'   {$source=Edit $source "    AccessAdd(BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());`n    (WRITE_REGISTER_ULONG)(Register, Value);`n" "    (WRITE_REGISTER_ULONG)(Register, Value);`n    AccessAdd(BC250_ACCESS_WRITE, 4, (ULONG_PTR)Register, Value, _ReturnAddress());`n"}
    'writers' {$source=Edit $source "until the driver is loaded again`");`n        return;`n" "until the driver is loaded again`");`n"}
    'inside'  {$source=Edit $source '(ULONG)(g_Access.Lost + inside)' '(ULONG)g_Access.Lost'}
    'kind'    {$source=Edit $source "    now = KeQueryPerformanceCounter(NULL);`n    record = &g_Access.Records[at];`n" "    record = &g_Access.Records[at];`n    record->Kind = Kind;`n    now = KeQueryPerformanceCounter(NULL);`n"}
    'owner'   {$source=Edit $source 'InterlockedCompareExchange(&g_Access.Busy, 1, 0) != 0' '(InterlockedExchange(&g_Access.Busy, 1), 0)'}
    'maps'    {$source=Edit $source 'if (g_Access.Map[i].Base == 0) continue;' 'continue;'}
    'begin'   {$source=Edit $source "    InterlockedExchange(&g_Access.On, 1);`n    KeReleaseSpinLock(&g_Access.MapLock, irql);`n" "    KeReleaseSpinLock(&g_Access.MapLock, irql);`n    (KeDelayExecutionThread)(KernelMode, FALSE, &now);`n    InterlockedExchange(&g_Access.On, 1);`n"}
    'end'     {$source=Edit $source "    KeAcquireSpinLock(&g_Access.MapLock, &irql);        // no mapping with one of its two records (AccessMap)`n    InterlockedExchange(&g_Access.On, 0);`n    KeReleaseSpinLock(&g_Access.MapLock, irql);`n" "    InterlockedExchange(&g_Access.On, 0);`n"}
    'unmap'   {$source=Edit $source "    KeAcquireSpinLock(&g_Access.MapLock, &irql);`n    AccessAddAt(BC250_ACCESS_UNMAP, 0, (ULONG_PTR)Base, Bytes, _ReturnAddress(), irql);`n" "    AccessAdd(BC250_ACCESS_UNMAP, 0, (ULONG_PTR)Base, Bytes, _ReturnAddress());`n    KeAcquireSpinLock(&g_Access.MapLock, &irql);`n"}
    'borrow'  {$source=Edit $source "Irql > DISPATCH_LEVEL || (Irql == DISPATCH_LEVEL && KeIsExecutingDpc())`n                         ? 0 : HandleToULong(PsGetCurrentThreadId())" 'HandleToULong(PsGetCurrentThreadId())'}
    'count'   {$source=Edit $source 'min(Came, Bytes)' 'Came'}
    'place'   {$source=Edit $source '(ULONGLONG)min(Slot, 0xFFFFu) << 16 | min(Offset, 0xFFFFu)' '(Slot + Offset)'}
    'gone'    {$source=Edit $source 'if (i < BC250_ACCESS_MAPS) g_Access.Map[i].Base = 0;' 'if (i < BC250_ACCESS_MAPS) g_Access.Map[i].Base = 0; else if (g_Access.MapsLost != 0) g_Access.MapsLost--;'}
    'early'   {$source=Edit $source "    NTSTATUS status = (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);`n    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)`n        AccessAdd(BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());`n    return status;`n" "    if ((Flags & MM_COPY_MEMORY_PHYSICAL) != 0)`n        AccessAdd(BC250_ACCESS_PHYSICAL_COPY, 0, (ULONGLONG)Source.PhysicalAddress.QuadPart, Bytes, _ReturnAddress());`n    return (MmCopyMemory)(Target, Source, Bytes, Flags, Copied);`n"}
    'foreign' {$source=Edit $source ' && device != NULL && AdapterOwnerIs(device->PhysicalDeviceObject)' ''}
    'short'   {$writer=Edit $writer 'NT_SUCCESS(status) && io.Information != Bytes ? STATUS_UNEXPECTED_IO_ERROR : status' 'status'}
    'apcs'    {$writer=Edit $writer ' || KeAreAllApcsDisabled()' ''}
    'keep'    {$writer=Edit $writer "        }`n    }`n    return status;`n" "        }`n    }`n    KeepStatus(status);`n    return status;`n"}
    'init'    {$source=Edit $source "    KeInitializeSpinLock(&g_Access.MapLock);`n}`n" "}`n"; $source=Edit $source "    g_LabAccessRecord = Value == 1;`n" "    KeInitializeSpinLock(&g_Access.MapLock);`n    g_LabAccessRecord = Value == 1;`n"}
    'name'    {$writer=Edit $writer '++tries < 32' '++tries < 1'}
    'late'    {$source=Edit $source 'if (WritersInside() != 0) {' 'if (InterlockedCompareExchange(&g_Access.Writers, 0, 0) != 0) {'}
    'quiet'   {$source=Edit $source "        GuardLog(`"access: no recording of %s, another one has the buffer`", Entry);`n" ''}
    'unload'  {$source=Edit $source "    Bc250Unload();`n    if (g_Access.Records != NULL" "    if (g_Access.Records != NULL"; $source=Edit $source "        g_Access.Records = NULL;`n    }`n}`n" "        g_Access.Records = NULL;`n    }`n    Bc250Unload();`n}`n"}
}
$source=[regex]::Replace($source,'(?m)^#include[^\r\n]*','')
$template=Get-Content -Raw "$PSScriptRoot/access_record_test.c"
foreach($place in '/* ACTUAL_RECORDER */','/* ACTUAL_WRITER */'){
    if($template.Split(@($place),[StringSplitOptions]::None).Count -ne 2){throw "The test has no single place $place"}
}
[IO.File]::WriteAllText("$Out/actual.c",$template.Replace('/* ACTUAL_WRITER */',$writer).Replace('/* ACTUAL_RECORDER */',$source))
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
