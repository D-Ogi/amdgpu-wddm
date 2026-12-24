# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Windows TPM 2.0 runtime servicer packaging helpers for the BC-250 installer.
# Windows PowerShell 5.1 syntax only; pure ASCII.
#
# Manages the kernel lower filter (tpmserv.sys / tpmserv.inf on ACPI\MSFT0101) and the user-mode
# TPM core service (Bc250TpmCore / tpmcored.exe). All OS mutations (pnputil, sc.exe, driver store,
# service control, process termination, devnode enumeration) accept injectable runners for 100%
# offline host unit tests.

$script:TpmCoreServiceName   = 'Bc250TpmCore'
$script:TpmCoreDisplayName   = 'BC-250 TPM core'
$script:TpmCoreProcessName   = 'tpmcored'
$script:TpmFilterServiceName = 'tpmserv'
$script:TpmFilterInfName     = 'tpmserv.inf'
$script:TpmDevNodeEnumKey    = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\MSFT0101'

function Get-TpmServicerPayloadRelativePaths {
    return @(
        'payload\tpm\driver\tpmserv.inf',
        'payload\tpm\driver\tpmserv.sys',
        'payload\tpm\driver\tpmserv.cat',
        'payload\tpm\tpmcored.exe'
    )
}

function Test-TpmServicerPayload {
    param([Parameter(Mandatory)][string]$PackageRoot)
    if ([string]::IsNullOrWhiteSpace($PackageRoot)) { return $false }
    foreach ($rel in (Get-TpmServicerPayloadRelativePaths)) {
        if (-not (Test-Path -LiteralPath (Join-Path $PackageRoot $rel) -PathType Leaf)) {
            return $false
        }
    }
    return $true
}

# Pure: extract tpmserv.inf OEM packages from structured Read-DriverStorePackages output.
# Never parses localized pnputil text.
function Get-TpmDriverPackageRows {
    param([AllowEmptyCollection()][object[]]$Packages)
    $rows = @()
    $seen = @{}
    foreach ($p in @($Packages)) {
        if (-not $p -or -not $p.OriginalFileName) { continue }
        $leaf = [IO.Path]::GetFileName([string]$p.OriginalFileName)
        if (-not [string]::Equals($leaf, $script:TpmFilterInfName, [StringComparison]::OrdinalIgnoreCase)) { continue }
        $published = [string]$p.Driver
        if ($published -notmatch '\Aoem[0-9]+\.inf\z') {
            throw "Driver-store inventory has an invalid published INF name for tpmserv: '$published'"
        }
        $key = $published.ToLowerInvariant()
        if ($seen.ContainsKey($key)) { continue }
        $seen[$key] = $true
        $rows += [pscustomobject]@{
            published = $key
            version = $(if ($p.PSObject.Properties['Version']) { [string]$p.Version } else { '' })
            original = [string]$p.OriginalFileName
        }
    }
    return @($rows)
}

# Pure: returns true only when tpmserv is explicitly listed in LowerFilters of a devnode.
function Test-TpmDevNodeHasFilter {
    param([AllowEmptyCollection()][string[]]$LowerFilters)
    foreach ($entry in @($LowerFilters)) {
        if ($null -ne $entry -and [string]::Equals($entry.Trim(), $script:TpmFilterServiceName, [StringComparison]::OrdinalIgnoreCase)) {
            return $true
        }
    }
    return $false
}

# Pure: normalize a service binPath string (strip surrounding quotes and whitespace) for comparison.
function ConvertTo-NormalizedServicePath {
    param([string]$RawPath)
    if ([string]::IsNullOrWhiteSpace($RawPath)) { return '' }
    $trimmed = $RawPath.Trim()
    if ($trimmed.Length -ge 2 -and $trimmed.StartsWith('"') -and $trimmed.EndsWith('"')) {
        $trimmed = $trimmed.Substring(1, $trimmed.Length - 2).Trim()
    }
    return $trimmed
}

# Pure: plan service creation or migration (including legacy C:\BC250\tpm\tpmcored.exe installs).
function Get-TpmServiceInstallPlan {
    param(
        $ExistingService,
        [Parameter(Mandatory)][string]$TargetBinPath
    )
    $targetNorm = ConvertTo-NormalizedServicePath $TargetBinPath
    $exists = ($null -ne $ExistingService) -and [bool]$ExistingService.exists
    if (-not $exists) {
        return [pscustomobject]@{
            action = 'create'
            migrated_legacy = $false
            previous_bin_path = $null
            target_bin_path = $targetNorm
        }
    }
    $prevRaw = if ($ExistingService.PSObject.Properties['bin_path']) { [string]$ExistingService.bin_path } else { '' }
    $prevNorm = ConvertTo-NormalizedServicePath $prevRaw
    $isLegacy = ($prevNorm -match '(?i)^C:\\BC250\\tpm\\tpmcored\.exe$') -and (-not [string]::Equals($prevNorm, $targetNorm, [StringComparison]::OrdinalIgnoreCase))
    return [pscustomobject]@{
        action = 'update'
        migrated_legacy = $isLegacy
        previous_bin_path = $(if ($prevNorm) { $prevNorm } else { $null })
        target_bin_path = $targetNorm
    }
}

# Pure: format an argument array into a Win32 CommandLineToArgvW-safe command line string.
# Preserves literal embedded double quotes (for example sc.exe binPath= "\"C:\Program Files\...\"")
# across both Windows PowerShell 5.1 and PowerShell 7.
function Format-Win32ArgvString {
    param([AllowEmptyCollection()][string[]]$Arguments = @())
    $out = New-Object System.Collections.Generic.List[string]
    foreach ($raw in @($Arguments)) {
        $arg = if ($null -eq $raw) { '' } else { [string]$raw }
        if ($arg.Length -eq 0) {
            $out.Add('""')
            continue
        }
        if ($arg -notmatch '[\s"]') {
            $out.Add($arg)
            continue
        }
        $escaped = [regex]::Replace($arg, '(\\*)"', '$1$1\"')
        $escaped = [regex]::Replace($escaped, '(\\*)\z', '$1$1')
        $out.Add('"' + $escaped + '"')
    }
    return ($out.ToArray() -join ' ')
}

# Pure: format a structured verify finding from Bc250TpmCore service state and EfiStage.ReadTpmWitness().
function Format-TpmServicerVerifyFinding {
    param(
        $ServiceState,
        $Witness
    )
    $svcInstalled = ($null -ne $ServiceState) -and ($null -ne $ServiceState.PSObject.Properties['exists']) -and [bool]$ServiceState.exists
    $svcStatus = if ($svcInstalled -and $ServiceState.PSObject.Properties['status'] -and $ServiceState.status) { [string]$ServiceState.status } else { 'Absent' }
    $svcStart = if ($svcInstalled -and $ServiceState.PSObject.Properties['start_type'] -and $ServiceState.start_type) { [string]$ServiceState.start_type } else { 'Unknown' }

    $wAvail = ($null -ne $Witness) -and ($null -ne $Witness.PSObject.Properties['Available']) -and [bool]$Witness.Available
    $wAttached = ($null -ne $Witness) -and ($null -ne $Witness.PSObject.Properties['Attached']) -and [bool]$Witness.Attached
    $wHandoff = if ($null -ne $Witness -and $null -ne $Witness.PSObject.Properties['Handoff'] -and $null -ne $Witness.Handoff) { [string]$Witness.Handoff } else { 'Unknown' }
    $wBytes = if ($null -ne $Witness -and $null -ne $Witness.PSObject.Properties['HandoffBytes'] -and $null -ne $Witness.HandoffBytes) { [uint32]$Witness.HandoffBytes } else { [uint32]0 }
    $wConfirmed = ($null -ne $Witness) -and ($null -ne $Witness.PSObject.Properties['StageBootConfirmed']) -and [bool]$Witness.StageBootConfirmed
    $wErr = if ($null -ne $Witness -and $null -ne $Witness.PSObject.Properties['Error'] -and $Witness.Error) { [string]$Witness.Error } else { '' }

    $status = 'info'
    if ($svcInstalled -and $svcStatus -ieq 'Running') {
        if ($wAvail -and $wAttached) {
            if ($wHandoff -ieq 'Bad') {
                $status = 'warn'
            } else {
                $status = 'pass'
            }
        } else {
            $status = 'info'
        }
    } elseif ($svcInstalled) {
        $status = 'warn'
    } elseif ($wAvail -and $wAttached) {
        $status = 'warn'
    }

    $parts = @()
    if ($svcInstalled) {
        $parts += "Bc250TpmCore $svcStatus ($svcStart)"
    } else {
        $parts += 'Bc250TpmCore not installed'
    }
    if ($wAvail) {
        $attText = if ($wAttached) { 'attached' } else { 'not attached' }
        $parts += "tpmserv $attText, handoff $wHandoff ($wBytes B)"
        if ($wConfirmed) { $parts += 'stage boot confirmed' }
    } else {
        if ($wErr) { $parts += "tpmserv witness unavailable ($wErr)" }
        else { $parts += 'tpmserv witness unavailable' }
    }

    return [pscustomobject]@{
        name = 'tpm-servicer'
        status = $status
        service_installed = $svcInstalled
        service_status = $svcStatus
        service_start_type = $svcStart
        witness_available = $wAvail
        witness_attached = $wAttached
        witness_handoff = $wHandoff
        witness_handoff_bytes = $wBytes
        stage_boot_confirmed = $wConfirmed
        detail = ($parts -join '; ')
    }
}

# Runs a Win32 executable with explicit CommandLineToArgvW escaping via ProcessStartInfo so embedded
# quotes (such as quoted service ImagePath values passed to sc.exe) are preserved under PS 5.1.
function Invoke-TpmProcess {
    param(
        [Parameter(Mandatory)][string]$File,
        [AllowEmptyCollection()][string[]]$Arguments = @(),
        [int]$TimeoutSeconds = 60
    )
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $File
    $psi.Arguments = (Format-Win32ArgvString -Arguments $Arguments)
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = New-Object Diagnostics.Process
    $p.StartInfo = $psi
    try {
        [void]$p.Start()
        $stdoutTask = $p.StandardOutput.ReadToEndAsync()
        $stderrTask = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
            try { $p.Kill() } catch { }
            return @{ text = "$File timed out after $TimeoutSeconds s"; code = -1 }
        }
        [void]$stdoutTask.Wait(5000)
        [void]$stderrTask.Wait(5000)
        $so = if ($stdoutTask.IsCompleted) { $stdoutTask.Result } else { '' }
        $se = if ($stderrTask.IsCompleted) { $stderrTask.Result } else { '' }
        $combined = if ($se) { if ($so) { $so + "`n" + $se } else { $se } } else { $so }
        return @{ text = $combined.Trim(); code = [int]$p.ExitCode }
    } finally {
        $p.Dispose()
    }
}

function Invoke-TpmSc {
    param([AllowEmptyCollection()][string[]]$Arguments = @())
    $scExe = Join-Path $env:SystemRoot 'System32\sc.exe'
    return (Invoke-TpmProcess -File $scExe -Arguments $Arguments -TimeoutSeconds 60)
}

function Invoke-TpmNativeDefault {
    param([Parameter(Mandatory)][string]$File, [string[]]$Arguments = @())
    return (Invoke-TpmProcess -File $File -Arguments $Arguments -TimeoutSeconds 120)
}

function Get-LiveTpmServiceState {
    param([Parameter(Mandatory)][string]$ServiceName)
    $svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
    if ($null -eq $svc) {
        return [pscustomobject]@{ exists = $false; status = 'Absent'; start_type = $null; bin_path = $null }
    }
    $regPath = "HKLM:\SYSTEM\CurrentControlSet\Services\$ServiceName"
    $binPath = $null
    $startType = $null
    try {
        $props = Get-ItemProperty -LiteralPath $regPath -ErrorAction Stop
        if ($props.PSObject.Properties['ImagePath']) { $binPath = [string]$props.ImagePath }
        if ($props.PSObject.Properties['Start']) {
            switch ([int]$props.Start) {
                0 { $startType = 'Boot' }
                1 { $startType = 'System' }
                2 { $startType = 'Automatic' }
                3 { $startType = 'Manual' }
                4 { $startType = 'Disabled' }
                default { $startType = [string]$props.Start }
            }
        }
    } catch { }
    if (-not $startType -and $svc.PSObject.Properties['StartType']) {
        $startType = [string]$svc.StartType
    }
    return [pscustomobject]@{
        exists = $true
        status = [string]$svc.Status
        start_type = $startType
        bin_path = $binPath
    }
}

function Get-LiveTpmDevNodes {
    $nodes = @()
    if (-not (Test-Path -LiteralPath $script:TpmDevNodeEnumKey)) { return @() }
    foreach ($child in @(Get-ChildItem -LiteralPath $script:TpmDevNodeEnumKey -ErrorAction SilentlyContinue)) {
        $filters = @()
        try {
            $props = Get-ItemProperty -LiteralPath $child.PSPath -ErrorAction Stop
            if ($props.PSObject.Properties['LowerFilters'] -and $null -ne $props.LowerFilters) {
                $filters = @($props.LowerFilters | ForEach-Object { [string]$_ })
            }
        } catch { }
        $nodes += [pscustomobject]@{
            instance_id = ('ACPI\MSFT0101\' + $child.PSChildName)
            lower_filters = $filters
        }
    }
    return @($nodes)
}

function ConvertTo-ScStartToken {
    param([string]$StartType)
    switch -Regex ($StartType) {
        '(?i)^auto' { return 'auto' }
        '(?i)^manual|demand' { return 'demand' }
        '(?i)^disabled' { return 'disabled' }
        default { return 'auto' }
    }
}

function Get-EffectiveTpmDryRun {
    param([bool]$DryRun)
    if ($DryRun) { return $true }
    $var = Get-Variable -Name DryRunMode -Scope Script -ErrorAction SilentlyContinue
    if ($null -ne $var -and [bool]$var.Value) { return $true }
    return $false
}

# Safely disables Bc250TpmCore (preventing SCM failure recovery respawn), stops it, waits up to
# WaitSeconds, and falls back to terminating the tpmcored process if needed. Returns prior state so the
# caller can restore Automatic after Copy-TreeSafe.
function Stop-TpmCoreProcessDefault {
    Stop-Process -Name $script:TpmCoreProcessName -Force -ErrorAction SilentlyContinue
}

function Stop-TpmCoreServiceForUpdate {
    param(
        [switch]$DryRun,
        [int]$WaitSeconds = 5,
        [scriptblock]$GetServiceState = $null,
        [scriptblock]$RunSc = $null,
        [scriptblock]$StopProcess = $null,
        [scriptblock]$SleepMs = $null
    )
    $effectiveDryRun = Get-EffectiveTpmDryRun ([bool]$DryRun)
    $svcReader = if ($null -ne $GetServiceState) { $GetServiceState } else { { param($n) Get-LiveTpmServiceState -ServiceName $n } }
    $scRunner = if ($null -ne $RunSc) { $RunSc } else { { param([string[]]$a) Invoke-TpmSc -Arguments $a } }
    $procStopper = if ($null -ne $StopProcess) { $StopProcess } else { { param($name) Stop-TpmCoreProcessDefault } }
    $sleeper = if ($null -ne $SleepMs) { $SleepMs } else { { param([int]$ms) Start-Sleep -Milliseconds $ms } }

    $svc = & $svcReader $script:TpmCoreServiceName
    if ($null -eq $svc -or -not [bool]$svc.exists) {
        return [pscustomobject]@{
            existed = $false
            prior_start_type = $null
            was_running = $false
            stopped = $true
            killed_fallback = $false
            mutated = $false
            dry_run = $effectiveDryRun
        }
    }

    $priorStart = if ($svc.PSObject.Properties['start_type'] -and $svc.start_type) { [string]$svc.start_type } else { 'Automatic' }
    $wasRunning = ($svc.status -ine 'Stopped')
    if ($effectiveDryRun) {
        return [pscustomobject]@{
            existed = $true
            prior_start_type = $priorStart
            was_running = $wasRunning
            stopped = (-not $wasRunning)
            killed_fallback = $false
            mutated = $false
            dry_run = $true
        }
    }

    [void](& $scRunner @('config', $script:TpmCoreServiceName, 'start=', 'disabled'))
    if ($wasRunning) {
        [void](& $scRunner @('stop', $script:TpmCoreServiceName))
    }

    $maxPolls = [Math]::Max(1, [int][Math]::Ceiling(($WaitSeconds * 1000.0) / 250.0))
    $stopped = $false
    for ($i = 0; $i -lt $maxPolls; $i++) {
        $cur = & $svcReader $script:TpmCoreServiceName
        if ($null -eq $cur -or -not [bool]$cur.exists -or $cur.status -ieq 'Stopped') {
            $stopped = $true
            break
        }
        & $sleeper 250
    }

    $killed = $false
    if (-not $stopped) {
        & $procStopper $script:TpmCoreProcessName
        $killed = $true
        # Poll up to 2 s in 250 ms steps after forced termination so SCM observes Stopped before file copy.
        for ($j = 0; $j -lt 8; $j++) {
            & $sleeper 250
            $cur = & $svcReader $script:TpmCoreServiceName
            if ($null -eq $cur -or -not [bool]$cur.exists -or $cur.status -ieq 'Stopped') {
                $stopped = $true
                break
            }
        }
    }

    return [pscustomobject]@{
        existed = $true
        prior_start_type = $priorStart
        was_running = $wasRunning
        stopped = $stopped
        killed_fallback = $killed
        mutated = $true
        dry_run = $false
    }
}

# Restores Bc250TpmCore start type after Stop-TpmCoreServiceForUpdate (for example on error recovery).
function Restore-TpmCoreServiceStartType {
    param(
        [Parameter(Mandatory)]$PriorState,
        [switch]$DryRun,
        [scriptblock]$RunSc = $null
    )
    $effectiveDryRun = Get-EffectiveTpmDryRun ([bool]$DryRun)
    if ($null -eq $PriorState -or -not [bool]$PriorState.existed) { return $false }
    if ($effectiveDryRun) { return $false }
    $scRunner = if ($null -ne $RunSc) { $RunSc } else { { param([string[]]$a) Invoke-TpmSc -Arguments $a } }
    $token = ConvertTo-ScStartToken ([string]$PriorState.prior_start_type)
    [void](& $scRunner @('config', $script:TpmCoreServiceName, 'start=', $token))
    return $true
}

# Stages and installs tpmserv.inf, creates or migrates Bc250TpmCore, configures failure recovery,
# and starts Bc250TpmCore (best-effort warning, never fails GPU install).
function Install-TpmServicer {
    param(
        [Parameter(Mandatory)][string]$InstallRoot,
        [switch]$DryRun,
        [scriptblock]$TestPath = $null,
        [scriptblock]$GetServiceState = $null,
        [scriptblock]$RunPnpUtil = $null,
        [scriptblock]$RunSc = $null,
        [scriptblock]$StartService = $null
    )
    $effectiveDryRun = Get-EffectiveTpmDryRun ([bool]$DryRun)
    $pathTester = if ($null -ne $TestPath) { $TestPath } else { { param($p) Test-Path -LiteralPath $p -PathType Leaf } }
    $svcReader = if ($null -ne $GetServiceState) { $GetServiceState } else { { param($n) Get-LiveTpmServiceState -ServiceName $n } }
    $pnpRunner = if ($null -ne $RunPnpUtil) { $RunPnpUtil } else { { param([string[]]$a) Invoke-TpmNativeDefault -File 'pnputil.exe' -Arguments $a } }
    $scRunner = if ($null -ne $RunSc) { $RunSc } else { { param([string[]]$a) Invoke-TpmSc -Arguments $a } }
    $svcStarter = if ($null -ne $StartService) { $StartService } else { { param($name) Invoke-TpmSc -Arguments @('start', $name) } }

    $infPath = Join-Path $InstallRoot 'tpm\driver\tpmserv.inf'
    $exePath = Join-Path $InstallRoot 'tpm\tpmcored.exe'
    $steps = New-Object System.Collections.Generic.List[string]
    $warnings = New-Object System.Collections.Generic.List[string]

    if (-not (& $pathTester $infPath)) {
        return [pscustomobject]@{
            ok = $false; dry_run = $effectiveDryRun; mutated = $false; pnputil_code = $null
            reboot_required = $false; service_action = 'none'; migrated_legacy = $false
            service_started = $false; steps = @(); warnings = @(); refusal = "missing $infPath"
        }
    }
    if (-not (& $pathTester $exePath)) {
        return [pscustomobject]@{
            ok = $false; dry_run = $effectiveDryRun; mutated = $false; pnputil_code = $null
            reboot_required = $false; service_action = 'none'; migrated_legacy = $false
            service_started = $false; steps = @(); warnings = @(); refusal = "missing $exePath"
        }
    }

    $existingSvc = & $svcReader $script:TpmCoreServiceName
    $svcPlan = Get-TpmServiceInstallPlan -ExistingService $existingSvc -TargetBinPath $exePath
    $quotedBin = '"' + $svcPlan.target_bin_path + '"'

    $steps.Add("pnputil /add-driver `"$infPath`" /install")
    if ($svcPlan.action -eq 'create') {
        $steps.Add("sc.exe create $($script:TpmCoreServiceName) binPath= $quotedBin start= auto DisplayName= `"$($script:TpmCoreDisplayName)`"")
    } else {
        $steps.Add("sc.exe config $($script:TpmCoreServiceName) binPath= $quotedBin start= auto DisplayName= `"$($script:TpmCoreDisplayName)`"")
    }
    $steps.Add("sc.exe failure $($script:TpmCoreServiceName) reset= 60 actions= restart/2000/restart/5000/none/0")
    $steps.Add("start service $($script:TpmCoreServiceName)")

    if ($effectiveDryRun) {
        return [pscustomobject]@{
            ok = $true; dry_run = $true; mutated = $false; pnputil_code = $null
            reboot_required = $false; service_action = $svcPlan.action; migrated_legacy = $svcPlan.migrated_legacy
            service_started = $false; steps = @($steps.ToArray()); warnings = @(); refusal = $null
        }
    }

    $pnp = & $pnpRunner @('/add-driver', $infPath, '/install')
    $pnpCode = [int]$pnp.code
    if ($pnpCode -notin @(0, 3010, 259)) {
        return [pscustomobject]@{
            ok = $false; dry_run = $false; mutated = $true; pnputil_code = $pnpCode
            reboot_required = $false; service_action = 'none'; migrated_legacy = $false
            service_started = $false; steps = @($steps.ToArray()); warnings = @($warnings.ToArray())
            refusal = "pnputil /add-driver $infPath /install failed with exit $pnpCode`: $($pnp.text)"
        }
    }
    $rebootRequired = ($pnpCode -eq 3010)

    if ($svcPlan.action -eq 'create') {
        $scRes = & $scRunner @('create', $script:TpmCoreServiceName, 'binPath=', $quotedBin, 'start=', 'auto', 'DisplayName=', $script:TpmCoreDisplayName)
    } else {
        $scRes = & $scRunner @('config', $script:TpmCoreServiceName, 'binPath=', $quotedBin, 'start=', 'auto', 'DisplayName=', $script:TpmCoreDisplayName)
    }
    if ([int]$scRes.code -ne 0) {
        return [pscustomobject]@{
            ok = $false; dry_run = $false; mutated = $true; pnputil_code = $pnpCode
            reboot_required = $rebootRequired; service_action = $svcPlan.action; migrated_legacy = $svcPlan.migrated_legacy
            service_started = $false; steps = @($steps.ToArray()); warnings = @($warnings.ToArray())
            refusal = "sc.exe $($svcPlan.action) $($script:TpmCoreServiceName) failed with exit $($scRes.code)`: $($scRes.text)"
        }
    }

    $failRes = & $scRunner @('failure', $script:TpmCoreServiceName, 'reset=', '60', 'actions=', 'restart/2000/restart/5000/none/0')
    if ([int]$failRes.code -ne 0) {
        $warnings.Add("sc.exe failure $($script:TpmCoreServiceName) returned exit $($failRes.code): $($failRes.text)")
    }

    $started = $false
    try {
        $startRes = & $svcStarter $script:TpmCoreServiceName
        $startCode = if ($null -ne $startRes -and $startRes -is [hashtable] -and $startRes.ContainsKey('code')) { [int]$startRes.code }
                     elseif ($null -ne $startRes -and $startRes.PSObject.Properties['code']) { [int]$startRes.code }
                     else { 0 }
        if ($startCode -eq 0 -or $startCode -eq 1056) {
            $started = $true
        } else {
            $startText = if ($null -ne $startRes -and $startRes -is [hashtable] -and $startRes.ContainsKey('text')) { [string]$startRes.text }
                         elseif ($null -ne $startRes -and $startRes.PSObject.Properties['text']) { [string]$startRes.text }
                         else { '' }
            $warnings.Add("$($script:TpmCoreServiceName) did not start immediately (exit $startCode): $startText")
        }
    } catch {
        $warnings.Add("$($script:TpmCoreServiceName) did not start immediately: $($_.Exception.Message)")
    }

    return [pscustomobject]@{
        ok = $true
        dry_run = $false
        mutated = $true
        pnputil_code = $pnpCode
        reboot_required = $rebootRequired
        service_action = $svcPlan.action
        migrated_legacy = $svcPlan.migrated_legacy
        service_started = $started
        steps = @($steps.ToArray())
        warnings = @($warnings.ToArray())
        refusal = $null
    }
}

# Removes Bc250TpmCore, removes tpmserv.inf driver packages from the Driver Store, removes only
# ACPI\MSFT0101\* devnodes that have tpmserv in LowerFilters (never touches a non-BC-250 hardware
# TPM), and deletes a lingering tpmserv service. Always preserves %ProgramData%\BC250\tpm and
# \EFI\BC250\tpm.
function Uninstall-TpmServicer {
    param(
        [switch]$DryRun,
        [int]$WaitSeconds = 5,
        [scriptblock]$GetServiceState = $null,
        [scriptblock]$RunSc = $null,
        [scriptblock]$StopProcess = $null,
        [scriptblock]$SleepMs = $null,
        [scriptblock]$ReadDriverStore = $null,
        [scriptblock]$RunPnpUtil = $null,
        [scriptblock]$GetTpmDevNodes = $null
    )
    $effectiveDryRun = Get-EffectiveTpmDryRun ([bool]$DryRun)
    $svcReader = if ($null -ne $GetServiceState) { $GetServiceState } else { { param($n) Get-LiveTpmServiceState -ServiceName $n } }
    $scRunner = if ($null -ne $RunSc) { $RunSc } else { { param([string[]]$a) Invoke-TpmSc -Arguments $a } }
    $procStopper = if ($null -ne $StopProcess) { $StopProcess } else { { param($name) Stop-TpmCoreProcessDefault } }
    $sleeper = if ($null -ne $SleepMs) { $SleepMs } else { { param([int]$ms) Start-Sleep -Milliseconds $ms } }
    $storeReader = if ($null -ne $ReadDriverStore) { $ReadDriverStore } else {
        {
            if (Get-Command Read-DriverStorePackages -ErrorAction SilentlyContinue) { Read-DriverStorePackages }
            else { @(Get-WindowsDriver -Online -ErrorAction Stop) }
        }
    }
    $pnpRunner = if ($null -ne $RunPnpUtil) { $RunPnpUtil } else { { param([string[]]$a) Invoke-TpmNativeDefault -File 'pnputil.exe' -Arguments $a } }
    $devNodeReader = if ($null -ne $GetTpmDevNodes) { $GetTpmDevNodes } else { { Get-LiveTpmDevNodes } }

    $steps = New-Object System.Collections.Generic.List[string]
    $warnings = New-Object System.Collections.Generic.List[string]
    $removedPackages = New-Object System.Collections.Generic.List[string]
    $removedDevNodes = New-Object System.Collections.Generic.List[string]
    $preservedDevNodes = New-Object System.Collections.Generic.List[string]
    $mutated = $false
    $rebootRequired = $false

    $coreSvc = & $svcReader $script:TpmCoreServiceName
    if ($null -ne $coreSvc -and [bool]$coreSvc.exists) {
        $steps.Add("disable, stop, and delete service $($script:TpmCoreServiceName)")
        if (-not $effectiveDryRun) {
            [void](Stop-TpmCoreServiceForUpdate -WaitSeconds $WaitSeconds -GetServiceState $svcReader -RunSc $scRunner -StopProcess $procStopper -SleepMs $sleeper)
            $delCore = & $scRunner @('delete', $script:TpmCoreServiceName)
            $mutated = $true
            if ([int]$delCore.code -notin @(0, 1060, 1072)) {
                $warnings.Add("sc.exe delete $($script:TpmCoreServiceName) returned exit $($delCore.code): $($delCore.text)")
            }
        }
    }

    $driverPkgs = @()
    try {
        $inventory = @(& $storeReader)
        $driverPkgs = @(Get-TpmDriverPackageRows -Packages $inventory)
    } catch {
        $warnings.Add("driver-store inventory read failed for tpmserv: $($_.Exception.Message)")
    }

    # Snapshot ACPI\MSFT0101\* LowerFilters BEFORE pnputil /delete-driver runs, because /delete-driver
    # /uninstall may strip the LowerFilters value from the devnode while leaving the device instance behind.
    $targetDevNodes = New-Object System.Collections.Generic.List[string]
    $devNodes = @(& $devNodeReader)
    foreach ($node in $devNodes) {
        if ($null -eq $node -or [string]::IsNullOrWhiteSpace([string]$node.instance_id)) { continue }
        $filters = if ($node.PSObject.Properties['lower_filters']) { @($node.lower_filters) } else { @() }
        if (Test-TpmDevNodeHasFilter -LowerFilters $filters) {
            $targetDevNodes.Add([string]$node.instance_id)
        } else {
            $preservedDevNodes.Add([string]$node.instance_id)
        }
    }

    foreach ($pkg in $driverPkgs) {
        $steps.Add("pnputil /delete-driver $($pkg.published) /uninstall /force")
        if (-not $effectiveDryRun) {
            $delPkg = & $pnpRunner @('/delete-driver', $pkg.published, '/uninstall', '/force')
            $mutated = $true
            if ([int]$delPkg.code -eq 3010) { $rebootRequired = $true }
            if ([int]$delPkg.code -in @(0, 3010)) {
                $removedPackages.Add($pkg.published)
            } else {
                $warnings.Add("pnputil /delete-driver $($pkg.published) returned exit $($delPkg.code): $($delPkg.text)")
            }
        }
    }

    foreach ($instId in $targetDevNodes) {
        $steps.Add("pnputil /remove-device $instId")
        if (-not $effectiveDryRun) {
            $remDev = & $pnpRunner @('/remove-device', $instId)
            $mutated = $true
            if ([int]$remDev.code -eq 3010) { $rebootRequired = $true }
            if ([int]$remDev.code -in @(0, 3010)) {
                $removedDevNodes.Add($instId)
            } else {
                $warnings.Add("pnputil /remove-device $instId returned exit $($remDev.code): $($remDev.text)")
            }
        }
    }

    $filterSvc = & $svcReader $script:TpmFilterServiceName
    if ($null -ne $filterSvc -and [bool]$filterSvc.exists) {
        $steps.Add("sc.exe delete $($script:TpmFilterServiceName)")
        if (-not $effectiveDryRun) {
            $delFilter = & $scRunner @('delete', $script:TpmFilterServiceName)
            $mutated = $true
            if ([int]$delFilter.code -notin @(0, 1060, 1072)) {
                $warnings.Add("sc.exe delete $($script:TpmFilterServiceName) returned exit $($delFilter.code): $($delFilter.text)")
            }
        }
    }

    return [pscustomobject]@{
        ok = $true
        dry_run = $effectiveDryRun
        mutated = $mutated
        reboot_required = $rebootRequired
        removed_packages = @($removedPackages.ToArray())
        removed_devnodes = @($removedDevNodes.ToArray())
        preserved_devnodes = @($preservedDevNodes.ToArray())
        preserved_state_paths = @('%ProgramData%\BC250\tpm', '\EFI\BC250\tpm')
        steps = @($steps.ToArray())
        warnings = @($warnings.ToArray())
    }
}

# Reads Bc250TpmCore service state and EfiStage.ReadTpmWitness() into one structured verify finding.
function Get-TpmServicerVerifyFinding {
    param(
        [scriptblock]$GetServiceState = $null,
        $TpmWitnessProvider = $null
    )
    $svcReader = if ($null -ne $GetServiceState) { $GetServiceState } else { { param($n) Get-LiveTpmServiceState -ServiceName $n } }
    $svc = & $svcReader $script:TpmCoreServiceName

    $witness = $null
    try {
        if (-not ('AmdgpuWddm.EfiStage' -as [type])) {
            $csPath = Join-Path $PSScriptRoot 'EfiStage.cs'
            if (Test-Path -LiteralPath $csPath -PathType Leaf) {
                Add-Type -Path $csPath
            }
        }
        if ('AmdgpuWddm.EfiStage' -as [type]) {
            $witness = [AmdgpuWddm.EfiStage]::ReadTpmWitness($TpmWitnessProvider)
        }
    } catch {
        $witness = [pscustomobject]@{
            Available = $false
            Attached = $false
            Handoff = 'Unknown'
            HandoffBytes = [uint32]0
            StageBootConfirmed = $false
            Error = $_.Exception.Message
        }
    }

    return (Format-TpmServicerVerifyFinding -ServiceState $svc -Witness $witness)
}
