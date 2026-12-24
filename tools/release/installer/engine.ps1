# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The engine's contract with the setup window (docs/gui/interfaces-setup.md): events, the terminal result, cancel at
# safe points, one mutating engine at a time, the boot identity and the record of the newest install action (the
# state.json fields that void an older running-release witness, docs/gui/interfaces.md section 2). Dot-sourced after
# common.ps1, together with release-witness.ps1 (the boot identity), by install.ps1 and prepare-offline.ps1; the
# start-confirm task dot-sources only release-witness.ps1. Windows PowerShell 5.1 syntax only.
#
# The command-line installer behaves as before: without -EventsFile and -ResultFile nothing here writes a file, and
# without -Gui nothing here changes how the installer asks. With -Gui the engine never prompts, never elevates itself
# and never restarts Windows: what it needs (a consent, administrator rights, a restart) ends the run with a terminal
# result that names it, and the window asks the user.

$script:EngineContract = 'amdgpu-wddm.engine/1'
$script:EventSchema    = 'amdgpu-wddm.engine-event/1'
$script:ResultSchema   = 'amdgpu-wddm.engine-result/1'
$script:GuiMode        = $false
$script:EngineInvocationId   = $null
$script:EngineEventsFile     = $null
$script:EngineResultFile     = $null
$script:EngineCancelFile     = $null
$script:EventSeq       = 0
$script:EngineMode     = 'run'
$script:EngineStarted  = [DateTime]::UtcNow.ToString('o')
$script:EngineAction   = $null
$script:EnginePackageVersion = $null
$script:EnginePhaseBefore = $null
$script:EngineRestart  = $null
$script:EngineConsents = @()
$script:EngineFailedChecks = @()
$script:EngineLock     = $null
$script:EngineMutationSeen = $false
$script:EngineDeadline = $null          # [DateTime] UTC from -DeadlineUtc; $null: no deadline
$script:EngineDeadlineText = $null
$script:EngineStop     = $null          # the result's 'stop' record when a stop point ended the run
$script:EngineJob      = 'none'         # 'kill-on-close' once the engine runs in its own job object
$script:OnStop         = $null          # clean-up before a stop point ends the run (prepare-offline: its .partial folder)
# The diagnostics file of a driver start that did not pass (install.ps1 Invoke-VerifyDiagnostics, diagnostics.ps1),
# written next to the installer's log and named in the result. $null when nothing was collected, which is the
# normal case: it exists only for a run whose verify found a driver that did not start.
$script:EngineDiagnostics = $null
# The result's 'warnings': the ids of the parts of a run that did not complete while the run itself completed (for
# example 'efi-stage.not-staged': the driver is installed, the Nagi EFI step refused or stopped with an error). The
# window shows its words for each id; the event of that part and the log hold the reason. Add-EngineWarning adds one.
$script:EngineWarnings = @()
$script:HoldWindow     = $false         # install.ps1 -HoldWindow: wait for Enter before the console closes

function Initialize-Engine {
    param([bool]$Gui, [string]$InvocationId, [string]$EventsFile, [string]$ResultFile, [string]$Mode = 'run', [string]$DeadlineUtc)
    $script:GuiMode = $Gui
    # Every process the engine starts from here on belongs to its job and ends with it (section 10 of the contract).
    if ($Gui) { Enter-EngineJob }
    if ($DeadlineUtc) {
        $d = [DateTime]::MinValue
        if ([DateTime]::TryParse($DeadlineUtc, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]'AdjustToUniversal, AssumeUniversal', [ref]$d)) {
            $script:EngineDeadline = $d; $script:EngineDeadlineText = $d.ToString('o')
        } else {
            # An unreadable deadline counts as passed: the run stops at its first stop point, before any change.
            $script:EngineDeadline = [DateTime]::MinValue; $script:EngineDeadlineText = "unreadable: $DeadlineUtc"
        }
    }
    if (-not $InvocationId -and ($Gui -or $EventsFile -or $ResultFile)) { $InvocationId = [guid]::NewGuid().ToString() }
    $script:EngineInvocationId = $InvocationId
    $script:EngineEventsFile = $(if ($EventsFile) { [IO.Path]::GetFullPath($EventsFile) } else { $null })
    $script:EngineResultFile = $(if ($ResultFile) { [IO.Path]::GetFullPath($ResultFile) } else { $null })
    # The window asks for a cancel by creating this file; the engine looks for it only at a safe point.
    $script:EngineCancelFile = $(if ($script:EngineEventsFile) { $script:EngineEventsFile + '.cancel' } else { $null })
    $script:EngineMode = $Mode
    # A result file left by another invocation never stands for this one.
    if ($script:EngineResultFile -and (Test-Path -LiteralPath $script:EngineResultFile)) { Remove-Item -LiteralPath $script:EngineResultFile -Force -ErrorAction SilentlyContinue }
    # The first system change of this run is recorded in state.json before it is made: a running-release witness written
    # earlier in this boot no longer names what runs. Every later change moves the time on (saved with the state).
    $script:OnFirstChange = { Set-MutationRecord -Save }
    $script:OnMutation = { Set-MutationRecord }
}

function ConvertTo-EngineJson($Value) { return ($Value | ConvertTo-Json -Depth 10 -Compress) }

# One event: one JSON object on one line, appended. The reader takes complete lines only.
function Write-EngineEvent {
    param([Parameter(Mandatory)][string]$Type, [Collections.IDictionary]$Data = @{})
    if (-not $script:EngineEventsFile) { return }
    $script:EventSeq++
    $e = [ordered]@{ schema = $script:EventSchema; invocation = $script:EngineInvocationId; seq = $script:EventSeq; utc = [DateTime]::UtcNow.ToString('o'); type = $Type }
    foreach ($k in $Data.Keys) { $e[[string]$k] = $Data[$k] }
    $line = (ConvertTo-EngineJson $e) + "`n"
    try {
        [void][IO.Directory]::CreateDirectory((Split-Path $script:EngineEventsFile))
        $fs = New-Object IO.FileStream -ArgumentList $script:EngineEventsFile, ([IO.FileMode]::Append), ([IO.FileAccess]::Write), ([IO.FileShare]::ReadWrite)
        try { $b = (New-Object Text.UTF8Encoding $false).GetBytes($line); $fs.Write($b, 0, $b.Length); $fs.Flush() } finally { $fs.Dispose() }
    } catch { Write-Log "   event not written: $($_.Exception.Message)" }
}

# Writes a file through a temporary file and a rename, so that a reader sees the old file or the whole new one.
function Write-FileAtomic([string]$Path, [string]$Text) {
    [void][IO.Directory]::CreateDirectory((Split-Path $Path))
    $tmp = $Path + '.tmp-' + [guid]::NewGuid().ToString('N')
    [IO.File]::WriteAllText($tmp, $Text, (New-Object Text.UTF8Encoding $false))
    if (Test-Path -LiteralPath $Path) { [IO.File]::Replace($tmp, $Path, [NullString]::Value) } else { [IO.File]::Move($tmp, $Path) }
}

# The boot (boot_id, boot_utc) comes from Get-BootIdentity in release-witness.ps1, the one place that defines it.

# ---- the record of the newest install action ----------------------------------------------------------------------
# state.json mutation_boot_id, mutation_boot_elapsed_ms and mutation_utc (docs/gui/interfaces.md section 2): the boot and the start time of the
# newest step of a real run that changes Windows, the driver, files or settings. A dry run, a plan, verify and
# prepare-offline are not install actions. The first change of a run saves the state at once, before the change; later
# changes move the time on in memory and reach state.json with the next save of the state (every phase saves it). A
# running-release witness of the same boot must have a strictly later monotonic stamp. UTC is display metadata;
# a clock correction must not retain a witness from before the mutation.
function Set-MutationRecord {
    param([switch]$Save)
    if ($script:DryRunMode -or -not $script:state) { return }
    $boot = Get-BootIdentity
    $first = -not $script:EngineMutationSeen
    Set-StateValue $script:state 'mutation_boot_id' $boot.boot_id
    Set-StateValue $script:state 'mutation_utc' ([DateTime]::UtcNow.ToString('o'))
    Set-StateValue $script:state 'mutation_boot_elapsed_ms' (Get-BootElapsedMilliseconds)
    if ($Save) {
        # The record is the boundary that voids an older witness: no record, no change. The throw reaches the step's
        # trap before Invoke-Change runs the action, so the run ends as failed with nothing changed.
        try { Save-InstallState $script:state } catch { throw "the install action could not be recorded in $($script:StatePath) before the first change, so nothing was changed: $($_.Exception.Message)" }
    }
    $script:EngineMutationSeen = $true
    if ($first) { Write-EngineEvent 'install-action' ([ordered]@{ action = $script:EngineAction; boot_id = $boot.boot_id }) }
}

# ---- one mutating engine ----------------------------------------------------------------------------------------
# An exclusive handle on <state dir>\engine.lock for the life of the process; Windows closes it when the process ends,
# also after a crash. Dry runs and plans change nothing and take no lock.
function Enter-EngineLock([string]$Directory = $script:StateDir) {
    if ($script:DryRunMode) { return $true }
    try {
        [void][IO.Directory]::CreateDirectory($Directory)
        $script:EngineLock = New-Object IO.FileStream -ArgumentList (Join-Path $Directory 'engine.lock'), ([IO.FileMode]::OpenOrCreate), ([IO.FileAccess]::ReadWrite), ([IO.FileShare]::None)
        return $true
    } catch { return $false }
}

# ---- cancel and deadline (docs/gui/interfaces-setup.md section 10) -----------------------------------------------
# A run stops only at a stop point: before the first change of a phase, never in the middle of one, and, in a run that
# changes nothing (plan, dry run, verify, the copy of prepare-offline), at every stage boundary. At a stop point the
# engine ends the run when the caller created <EventsFile>.cancel or the -DeadlineUtc time has passed. Between stop
# points the engine finishes what it started; a deadline that passes there is announced once per stage ('deadline'
# event) and acted on at the next stop point. The window learns from 'cancel' events whether its Cancel button can work.
# $script:CancelOpen mirrors the last 'cancel' event: a stage boundary is a stop point only while it is true, so a run
# never stops where it said that Cancel cannot work. Before the first change everything can stop.
$script:CancelOpen = $true
function Set-CancelAvailable([bool]$Available, [string]$Where) {
    $script:CancelOpen = $Available
    Write-EngineEvent 'cancel' ([ordered]@{ available = $Available; where = $Where })
}
# A stage boundary: a stop point in a run that changes nothing while Cancel is offered, else only the deadline notice.
function Invoke-StageStop([string]$Where, [bool]$Stoppable) {
    if ($Stoppable -and $script:CancelOpen) { Invoke-CancelPoint $Where } else { Write-DeadlineNotice $Where }
}
# Host tests only, in a dry run, a plan or prepare-offline (no system change): AMDGPU_WDDM_TEST_CANCEL_AT =
# '<stop point>:before' creates the cancel file just before that stop point looks for it, '<stop point>:after' just
# after it passed, so a test can cancel on either side of one boundary.
function Invoke-TestCancelAt([string]$Where, [string]$Side) {
    $at = [string]$env:AMDGPU_WDDM_TEST_CANCEL_AT
    if (-not $at -or -not $script:EngineCancelFile -or -not ($script:DryRunMode -or $script:EngineMode -eq 'prepare-offline')) { return }
    if ($at -eq "${Where}:$Side") { [IO.File]::WriteAllText($script:EngineCancelFile, '') }
}
function Test-CancelRequested {
    return [bool]($script:EngineCancelFile -and (Test-Path -LiteralPath $script:EngineCancelFile))
}
function Test-DeadlinePassed {
    return [bool]($null -ne $script:EngineDeadline -and [DateTime]::UtcNow -ge $script:EngineDeadline)
}
function Invoke-CancelPoint([string]$Where) {
    Invoke-TestCancelAt $Where 'before'
    $by = $(if (Test-CancelRequested) { 'cancel' } elseif (Test-DeadlinePassed) { 'deadline' } else { $null })
    if (-not $by) { Invoke-TestCancelAt $Where 'after'; return }
    if ($script:OnStop) { try { & $script:OnStop } catch { Write-Log "   clean-up at the stop point failed: $($_.Exception.Message)" } }
    $script:EngineStop = [ordered]@{ by = $by; where = $Where; deadline_utc = $script:EngineDeadlineText }
    if ($by -eq 'cancel') {
        Write-Host "Stopped at a safe point ($Where): cancelled from the setup window." -ForegroundColor Yellow
        Exit-Engine -Code 8 -Outcome 'cancelled' -MessageId $(if ($script:Mutated) { 'result.cancelled-after-changes' } else { 'result.cancelled' }) -Detail "cancel requested; stopped at the safe point '$Where'"
    }
    Write-Host "Stopped at a safe point ($Where): the deadline $($script:EngineDeadlineText) has passed." -ForegroundColor Yellow
    Exit-Engine -Code 8 -Outcome 'cancelled' -MessageId $(if ($script:Mutated) { 'result.deadline-after-changes' } else { 'result.deadline' }) -Detail "deadline $($script:EngineDeadlineText) passed; stopped at the safe point '$Where'"
}
# Outside a stop point: the deadline has passed, the engine finishes the stage it is in.
function Write-DeadlineNotice([string]$Where) {
    if (-not (Test-DeadlinePassed)) { return }
    Write-Log "   deadline $($script:EngineDeadlineText) passed in '$Where': this part cannot stop safely, it is finished first"
    Write-EngineEvent 'deadline' ([ordered]@{ passed = $true; where = $Where; deadline_utc = $script:EngineDeadlineText; action = 'finishing' })
}

# ---- the engine's child processes ---------------------------------------------------------------------------------
# A setup-window run (-Gui) puts itself into a new job object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE before it starts
# any process. Every process it starts later (pnputil, bcdedit, the probes, their own children) is in that job and
# cannot break away. The only handle to the job is the engine's own, not inheritable: when the engine process ends in
# any way (its exit, a crash, or a caller that terminates it), Windows closes the handle and ends every process still
# in the job. At a normal end, Exit-Engine ends any left-over child itself and records it in the result ('children').
# Work that a Windows service performs for the engine (the PnP service's driver installation, WMI providers) is not a
# child of the engine and is not in the job.
if (-not ('AmdgpuWddmEngine.Job' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace AmdgpuWddmEngine {
public static class Job {
    [StructLayout(LayoutKind.Sequential)] struct BasicLimit {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit; public uint LimitFlags; public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit; public UIntPtr Affinity; public uint PriorityClass, SchedulingClass; }
    [StructLayout(LayoutKind.Sequential)] struct IoCounters { public ulong a, b, c, d, e, f; }
    [StructLayout(LayoutKind.Sequential)] struct ExtendedLimit {
        public BasicLimit Basic; public IoCounters Io; public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed; }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateJobObjectW(IntPtr attributes, string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref ExtendedLimit info, int size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool QueryInformationJobObject(IntPtr job, int infoClass, IntPtr info, int size, out int returned);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    static IntPtr handle = IntPtr.Zero;
    // null when this process runs in its new kill-on-close job, else the reason.
    public static string Enter() {
        if (handle != IntPtr.Zero) return null;
        IntPtr job = CreateJobObjectW(IntPtr.Zero, null);
        if (job == IntPtr.Zero) return "CreateJobObject error " + Marshal.GetLastWin32Error();
        var info = new ExtendedLimit();
        info.Basic.LimitFlags = 0x2000;     // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if (!SetInformationJobObject(job, 9, ref info, Marshal.SizeOf(typeof(ExtendedLimit)))) return "SetInformationJobObject error " + Marshal.GetLastWin32Error();
        if (!AssignProcessToJobObject(job, GetCurrentProcess())) return "AssignProcessToJobObject error " + Marshal.GetLastWin32Error();
        handle = job;
        return null;
    }
    // The ids of the processes in the job now (this process included); null when the job cannot be read (no job, or
    // the query fails), never an empty list for an unknown answer. The buffer grows until the whole list fits.
    public static long[] Processes() {
        if (handle == IntPtr.Zero) return null;
        for (int n = 64; n <= 65536; n *= 4) {
            int size = 8 + n * IntPtr.Size, got;
            IntPtr buf = Marshal.AllocHGlobal(size);
            try {
                bool ok = QueryInformationJobObject(handle, 3, buf, size, out got);   // JobObjectBasicProcessIdList
                int assigned = Marshal.ReadInt32(buf, 0), count = Marshal.ReadInt32(buf, 4);
                if (!ok && Marshal.GetLastWin32Error() != 234) return null;          // 234: ERROR_MORE_DATA
                if (!ok || count < assigned) continue;
                var r = new long[count];
                for (int i = 0; i < count; i++) r[i] = Marshal.ReadIntPtr(buf, 8 + i * IntPtr.Size).ToInt64();
                return r;
            } finally { Marshal.FreeHGlobal(buf); }
        }
        return null;
    }
    // The number of processes alive in the job (this process included), from the job's own accounting: a process
    // leaves the count when it has ended, whatever its id. -1 when the job cannot be read.
    public static int ActiveProcesses() {
        if (handle == IntPtr.Zero) return -1;
        int size = 48, got;                    // JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, exactly 48 bytes
        IntPtr buf = Marshal.AllocHGlobal(size);
        try {
            if (!QueryInformationJobObject(handle, 1, buf, size, out got)) return -1;
            return Marshal.ReadInt32(buf, 40);   // ActiveProcesses: after 4 LARGE_INTEGERs, TotalPageFaultCount, TotalProcesses
        } finally { Marshal.FreeHGlobal(buf); }
    }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool result);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern uint GetCurrentProcessId();
    // Ends one process only while it is still in this job and is not this process: a process id that was reused by
    // another program after the child ended (DWM, a service) is never touched. True when the process was told to end.
    public static bool EndMember(long pid) {
        if (handle == IntPtr.Zero || pid == GetCurrentProcessId()) return false;
        IntPtr p = OpenProcess(0x1001, false, (uint)pid);   // PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION
        if (p == IntPtr.Zero) return false;
        try {
            bool member;
            if (!IsProcessInJob(p, handle, out member) || !member) return false;
            return TerminateProcess(p, 1);
        } finally { CloseHandle(p); }
    }
}
}
'@
}
function Enter-EngineJob {
    # Host tests only: AMDGPU_WDDM_TEST_NO_JOB makes the job fail, so that the refusal of a changing run can be shown.
    $why = $(if ($env:AMDGPU_WDDM_TEST_NO_JOB) { 'test: no job object' } else { [AmdgpuWddmEngine.Job]::Enter() })
    if ($why) { $script:EngineJob = "none: $why"; Write-Log "   no job object for the engine's children: $why" } else { $script:EngineJob = 'kill-on-close' }
}
# At the end of a run: every process the engine started and that still runs is ended now (the job would end it with the
# engine anyway). The job's own count of live processes decides: a process leaves it only when it has ended, so a
# child started after a listing, or an id reused by another program, cannot make the count wrong. Each round lists the
# members and ends each one that is still in the job (EndMember: one handle for the membership check and the end),
# until only the engine is left or 5 s have passed. Returns the result's 'children' record:
#   closure 'complete' (only the engine is left), 'incomplete' (processes still alive after 5 s) or 'unknown' (the job
#   could not be read). left_at_exit counts the processes besides the engine at the first reading, ended the ones gone
#   since; remaining is what is still alive (null when unknown). The kill-on-close job ends the rest with the engine.
function Close-EngineChildren {
    if ($script:EngineJob -ne 'kill-on-close') { return [ordered]@{ job = $script:EngineJob; closure = 'unknown'; left_at_exit = $null; ended = $null; remaining = $null } }
    $first = [AmdgpuWddmEngine.Job]::ActiveProcesses()
    if ($first -lt 1) { return [ordered]@{ job = 'kill-on-close'; closure = 'unknown'; left_at_exit = $null; ended = $null; remaining = $null } }
    $left = $first - 1
    $active = $first
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($active -gt 1 -and $clock.ElapsedMilliseconds -lt 5000) {
        $ids = [AmdgpuWddmEngine.Job]::Processes()
        if ($null -ne $ids) { foreach ($p in $ids) { if ($p -ne $PID) { [void][AmdgpuWddmEngine.Job]::EndMember($p) } } }
        Start-Sleep -Milliseconds 100
        $active = [AmdgpuWddmEngine.Job]::ActiveProcesses()
        if ($active -lt 1) { break }
    }
    if ($active -lt 1) { $closure = 'unknown'; $remaining = $null } elseif ($active -eq 1) { $closure = 'complete'; $remaining = 0 } else { $closure = 'incomplete'; $remaining = $active - 1 }
    $ended = $(if ($null -ne $remaining) { [Math]::Max(0, $left - $remaining) } else { $null })
    if ($left -or $closure -ne 'complete') { Write-Log "   child processes at the end of the run: $left; closure $closure$(if ($null -ne $remaining) { ", $remaining still alive" })" }
    return [ordered]@{ job = 'kill-on-close'; closure = $closure; left_at_exit = $left; ended = $ended; remaining = $remaining }
}

# Host tests only (AMDGPU_WDDM_TEST_CHILD_SECONDS, honoured in a dry run or a plan): a cmd.exe that waits on ping, a
# child and a grandchild that outlive their step, so that the tests can show that both end with the engine.
function Start-EngineTestChild {
    $s = 0
    if (-not $script:DryRunMode -or -not [int]::TryParse([string]$env:AMDGPU_WDDM_TEST_CHILD_SECONDS, [ref]$s) -or $s -le 0) { return }
    $p = Start-Process -FilePath (Join-Path $env:windir 'System32\cmd.exe') -ArgumentList '/d', '/c', "ping -n $s 127.0.0.1 >nul" -WindowStyle Hidden -PassThru
    Write-EngineEvent 'test-child' ([ordered]@{ pid = $p.Id })
}

# ---- the terminal result ----------------------------------------------------------------------------------------
# One id in the result's 'warnings', once.
function Add-EngineWarning([string]$Id) {
    if ($Id -and -not ($script:EngineWarnings -contains $Id)) { $script:EngineWarnings = @($script:EngineWarnings) + @($Id) }
}

# The process exit code of a run that ends at a restart boundary (BD-093): never 0, but Get-RestartExitCode
# (common.ps1). In a -Gui run the engine never starts the restart, so the code is 3010 there. The other
# restart-required codes keep their meaning: 5 (test signing not active after the restart) and 7 (the boundary of an
# earlier run is still pending).
function Get-EngineExitCode([int]$Code, [string]$Outcome, $Restart) {
    if ($Code -ne 0 -or $Outcome -ne 'restart-required') { return $Code }
    return Get-RestartExitCode -Started ([bool]($Restart -and $Restart['started']))
}

# Written once, at the end of every run that got this far, also after a failed step (the trap). The window believes
# the result only when its invocation is the one it started; the exit code alone is never the outcome.
function Exit-Engine {
    param([Parameter(Mandatory)][int]$Code, [Parameter(Mandatory)][string]$Outcome, [string]$MessageId, [string]$Detail, [string]$Step)
    $phaseAfter = $null
    try { if ($script:state -and $script:state.PSObject.Properties['phase']) { $phaseAfter = [string]$script:state.phase } } catch { }
    $restart = $script:EngineRestart
    if (-not $restart) { $restart = [ordered]@{ required = $false } }
    $Code = Get-EngineExitCode -Code $Code -Outcome $Outcome -Restart $restart
    $children = Close-EngineChildren
    $r = [ordered]@{
        schema = $script:ResultSchema
        invocation = $script:EngineInvocationId
        engine = [ordered]@{ contract = $script:EngineContract; package_version = $script:EnginePackageVersion }
        mode = $script:EngineMode
        dry_run = [bool]$script:DryRunMode
        started_utc = $script:EngineStarted
        ended_utc = [DateTime]::UtcNow.ToString('o')
        boot = (Get-BootIdentity)
        action = $script:EngineAction
        outcome = $Outcome
        exit_code = $Code
        mutated = [bool]$script:Mutated
        nothing_changed = -not [bool]$script:Mutated
        phase_before = $script:EnginePhaseBefore
        phase_after = $phaseAfter
        restart = $restart
        consents_needed = @($script:EngineConsents)
        failed_checks = @($script:EngineFailedChecks)
        warnings = @($script:EngineWarnings)
        message_id = $MessageId
        step = $(if ($Step) { $Step } else { $null })
        detail = $Detail
        log = $script:LogPath
        diagnostics = $script:EngineDiagnostics
        deadline_utc = $script:EngineDeadlineText
        stop = $script:EngineStop
        children = $children
    }
    Write-EngineEvent 'result' ([ordered]@{ outcome = $Outcome; exit_code = $Code; message_id = $MessageId; mutated = [bool]$script:Mutated; stop = $(if ($script:EngineStop) { $script:EngineStop.by } else { $null }) })
    if ($script:EngineResultFile) {
        try { Write-FileAtomic $script:EngineResultFile ($r | ConvertTo-Json -Depth 10) } catch { Write-Log "   result not written: $($_.Exception.Message)" }
    }
    Write-Log "   engine result: $Outcome (exit $Code$(if ($MessageId) { ", $MessageId" }))"
    if ($script:EngineLock) { try { $script:EngineLock.Dispose() } catch { } }
    # -HoldWindow (the RunOnce continuation of the command line): the console stays open until the tester has read it,
    # as the pause of install.cmd does. Never in a setup-window run and never without a console that can answer.
    if ($script:HoldWindow -and -not $script:GuiMode -and $Code -ne 10 -and [Environment]::UserInteractive) {
        try { [void](Read-Host 'Press Enter to close this window') } catch { }
    }
    exit $Code
}
