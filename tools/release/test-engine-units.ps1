# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host unit test of the engine parts that the setup window relies on (GUI plan A1, C7, F-VER), Windows PowerShell 5.1
# like the installer:
#   powershell -NoProfile -File tools\release\test-engine-units.ps1 [-Installer <package>\installer] [-WorkRoot <dir>]
# G-STAGE: the RunOnce command line (Format-CommandLine, parsed back through CommandLineToArgvW), the continuation
# closure (staged once, checked, a changed copy repaired, a damaged source refused), the continuation command of the
# setup window and of the command line (run for real from folders with spaces and &, ^, %, ( ), !, ;), and the kept
# repair set (active + previous, older removed, firmware completed, each set against its own manifest's firmware).
# Witness writer (G-VER, writer side): the record binds the loaded image, the reply and the boot; the reader's rule;
# publication under engine.lock with a bounded wait, and no witness when an install action appears during the reading.
# Compatibility record (C7, used by G-RB from Ph 3): a compliant record verifies; the tester.10 shape (no Reboot
# directive), a missing or unknown record, null, scalar, array or empty records, another firmware set, an incomplete
# firmware folder and another engine contract are refused. The engine lock: one mutating engine at a time; a first
# change whose record cannot be saved does not run. Pending restarts (Get-PendingRestart). Child closure from the
# job's own count (this process joins a kill-on-close job in the last section).
# GitHub #38: the start state verify reads before it waits for the start-confirm task and before it probes the
# adapter (Get-VerifyStartState), and install.ps1's verify holding to it: a failed start skips the wait and the
# probes that need a started adapter, records each of them, and still writes its report.
# BD-125: Secure Boot from the UEFI variable with stand-in readers (no variable = off, not built into the firmware;
# the fallbacks answer only when the read fails), one real read of the variable on this host, and the certificate
# step's error (store, HRESULT, certutil commands), also through the shipped step with a stand-in Import-Certificate.
# Smart App Control: the CI\Policy value with stand-in readers (on, evaluation, off, no value, unexpected, refused),
# the dry-run stand-in AMDGPU_WDDM_TEST_SAC and its negative control, one real read, the preflight lines, and the
# turn-off: the write, CiTool --refresh --json and the read-back with stand-ins, every way it can
# fail to hold, its place before the first program of ours in install.ps1 and uninstall.ps1, and its refusal id.
# Everything is written under -WorkRoot; nothing in the registry, no driver, no restart.
param([string]$Installer = (Join-Path $PSScriptRoot 'installer'), [string]$WorkRoot)
# Default scratch: beside the folder the zip unpacks to, never inside it. The package root is files\ of that folder, so one more level up than it used to be; an older flat package keeps the old place.
if (-not $PSBoundParameters.ContainsKey('WorkRoot')) {
    $packageRoot = Split-Path $Installer   # <package>\installer -> <package>
    $packageTop = $(if ((Split-Path $packageRoot -Leaf) -eq 'files') { Split-Path $packageRoot } else { $packageRoot })
    $WorkRoot = Join-Path (Split-Path $packageTop) 'test-tmp'
}
$ErrorActionPreference = 'Stop'
. (Join-Path $Installer 'common.ps1')
. (Join-Path $Installer 'engine.ps1')
. (Join-Path $Installer 'release-witness.ps1')
. (Join-Path $Installer 'compatibility.ps1')
$script:ScheduleOldCopies = $false
$fail = 0
function Check([bool]$Ok, [string]$Text) { if ($Ok) { "  PASS $Text" } else { "  FAIL $Text"; $script:fail++ } }
$work = Join-Path $WorkRoot ('units-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssfffZ'))
[void][IO.Directory]::CreateDirectory($work)
$script:StateDir = Join-Path $work 'state'
$script:StatePath = Join-Path $script:StateDir 'state.json'
function Write-Text([string]$Path, [string]$Text) { [void][IO.Directory]::CreateDirectory((Split-Path $Path)); [IO.File]::WriteAllText($Path, $Text) }
function Get-TextSha([string]$Text) { return ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))) -replace '-', '') }

# A small package: the files the record and the closure read, and a manifest.json over all of them.
$fwFiles = @(
    [pscustomobject]@{ name = 'fw_a.bin'; path = 'amdgpu/fw_a.bin'; text = 'firmware a' }
    [pscustomobject]@{ name = 'LICENSE.amdgpu'; path = 'LICENSE.amdgpu'; text = 'licence' })
$fwPin = [pscustomobject]@{ commit = ('0' * 40); install_dir = 'C:\BC250\firmware'; url_templates = @('https://example.invalid/{path}?id={commit}')
    files = @($fwFiles | ForEach-Object { [pscustomobject]@{ name = $_.name; path = $_.path; sha256 = (Get-TextSha $_.text); size = $_.text.Length } }) }
$infGood = "[Version]`r`nSignature = `"`$Windows NT`$`"`r`n`r`n[Manufacturer]`r`n%P% = Models,NTamd64`r`n`r`n[Models.NTamd64]`r`n%D% = Bc250_Install, PCI\VEN_1002&DEV_13FE`r`n`r`n[Bc250_Install]`r`nCopyFiles = F`r`n"
$infLegacy = $infGood -replace 'CopyFiles', "Reboot`r`nCopyFiles"
function New-FakePackage {
    param([string]$Dir, [string]$Version = '0.7.199.100-test.1', [string]$Inf = $infGood, [string]$PhoenixInf = '', [switch]$NoRecord, [scriptblock]$EditRecord, $Firmware = $fwPin, [AllowNull()][AllowEmptyString()][string]$RecordText = $null, [switch]$RawRecord, [switch]$Setup)
    Write-Text (Join-Path $Dir 'payload\kmd\bc250kmd.inf') $Inf
    if ($PhoenixInf) { Write-Text (Join-Path $Dir 'payload\kmd\bc250kmd_phoenix.inf') $PhoenixInf }
    Write-Text (Join-Path $Dir 'payload\kmd\bc250kmd.sys') "kmd image $Version"
    Write-Text (Join-Path $Dir 'installer\registry-defaults.json') '{ "schema": 1, "defaults": { "parameters": { "DpmMode": 1 }, "desktop_router": { "DwmForceCpu": 0 } } }'
    Write-Text (Join-Path $Dir 'installer\deferred-driver.ps1') ([IO.File]::ReadAllText((Join-Path $Installer 'deferred-driver.ps1')))
    Write-Text (Join-Path $Dir 'install.cmd') '@echo off'
    # -Setup: the unpacked release's shape, setup.exe in the top folder beside the package root files\.
    if ($Setup) { Write-Text (Join-Path (Split-Path -Parent $Dir.TrimEnd('\')) 'setup.exe') "setup window $Version" }
    if ($RawRecord) { Write-Text (Join-Path $Dir 'compatibility.json') $RecordText }
    elseif (-not $NoRecord) {
        $rec = New-CompatibilityRecord -PackageRoot $Dir -Version $Version -Firmware $Firmware -KmdBuild '0.7.199.1' -KmdAbi '0x000700C7' -DriverVer '0.7.199.100'
        if ($EditRecord) { & $EditRecord $rec }
        Write-Text (Join-Path $Dir 'compatibility.json') ($rec | ConvertTo-Json -Depth 8)
    }
    $files = @(Get-ChildItem -LiteralPath $Dir -Recurse -File | Where-Object { $_.Name -ne 'manifest.json' } | Sort-Object FullName | ForEach-Object {
            [ordered]@{ path = ($_.FullName.Substring($Dir.TrimEnd('\').Length + 1) -replace '\\', '/'); sha256 = (Get-Sha256 $_.FullName); size = $_.Length } })
    $m = [ordered]@{ schema = 1; name = "pkg-$Version"; release = $Version; version = $Version; kmd_version = '0.7.199.100'; kmd_build = '0.7.199.1'; kmd_abi = '0x000700C7'
        firmware = $Firmware; components = @([ordered]@{ role = 'kmd'; package_path = 'payload/kmd/bc250kmd.sys'; sha256 = (Get-Sha256 (Join-Path $Dir 'payload\kmd\bc250kmd.sys')) }); files = $files }
    if ($Setup) {
        $se = Join-Path (Split-Path -Parent $Dir.TrimEnd('\')) 'setup.exe'
        $m.setup = [ordered]@{ file = 'setup.exe'; sha256 = (Get-Sha256 $se); size = (Get-Item -LiteralPath $se).Length }
    }
    Write-Text (Join-Path $Dir 'manifest.json') ($m | ConvertTo-Json -Depth 8)
    return (Get-Content -LiteralPath (Join-Path $Dir 'manifest.json') -Raw | ConvertFrom-Json)
}
$fwDir = Join-Path $work 'firmware-good'
foreach ($f in $fwFiles) { Write-Text (Join-Path $fwDir $f.name) $f.text }

'[G-STAGE] RunOnce command line: each part quoted on its own, parsed back unchanged'
if (-not ('EngineUnits.Argv' -as [type])) {
    Add-Type -Namespace EngineUnits -Name Argv -MemberDefinition @'
[DllImport("shell32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CommandLineToArgvW(string cmd, out int argc);
[DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
public static string[] Split(string cmd) {
    int n; IntPtr p = CommandLineToArgvW(cmd, out n);
    var r = new string[n];
    for (int i = 0; i < n; i++) r[i] = System.Runtime.InteropServices.Marshal.PtrToStringUni(System.Runtime.InteropServices.Marshal.ReadIntPtr(p, i * IntPtr.Size));
    LocalFree(p); return r;
}
'@
}
foreach ($c in @(
        @{ exe = 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe'; args = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', 'C:\ProgramData\amdgpu-wddm\installer\packages\0.7.199.100-tester.12\installer\install.ps1', '-HoldWindow') }
        @{ exe = 'C:\Program Data\x y\setup\amdgpu_wddm_setup.exe'; args = @('--continue') }
        @{ exe = 'C:\a\setup.exe'; args = @('--package', 'D:\my folder\pkg', '') }
        @{ exe = 'C:\AMD&GPU\setup.exe'; args = @('-File', 'C:\AMD&GPU\installer\install.ps1', 'C:\a (x)\b^c%PATH%!d', 'C:\trailing space\', 'C:\x&y\\') })) {
    $line = Format-CommandLine $c.exe $c.args
    $back = [EngineUnits.Argv]::Split($line)
    $want = @($c.exe) + @($c.args)
    Check ((($back -join '|') -eq ($want -join '|')) -and ($line.StartsWith('"' + $c.exe + '" '))) "round trip: $line"
}
Check ((Format-CommandLine 'C:\x.exe' @('C:\AMD&GPU\a.ps1')) -eq '"C:\x.exe" "C:\AMD&GPU\a.ps1"') 'an argument with & is quoted'
$threw = $false; try { [void](Format-CommandLine 'C:\a.exe' @('x"y')) } catch { $threw = $true }
Check $threw 'an argument with a quote is refused'

'[G-STAGE] continuation closure: staged once and checked, idempotent, a changed copy repaired, a damaged source refused'
$pkg = Join-Path $work 'pkg'
$m = New-FakePackage -Dir $pkg
$closure = Get-ClosureDir ([string]$m.version)
Check ($closure -eq (Join-Path $script:StateDir "packages\$($m.version)")) "closure path $closure"
$r1 = Save-ContinuationClosure -PackageRoot $pkg -Manifest $m -FirmwareDir $fwDir
Check (($r1 -eq $closure) -and (Test-PackageManifest -PackageRoot $closure).ok -and -not (Test-FirmwareFolder $m.firmware (Join-Path $closure 'firmware')).Count) 'first staging: every file and the firmware checked in the closure'
$t1 = (Get-Item -LiteralPath (Join-Path $closure 'install.cmd')).LastWriteTimeUtc
Start-Sleep -Milliseconds 50
[void](Save-ContinuationClosure -PackageRoot $pkg -Manifest $m -FirmwareDir $fwDir)
Check ((Get-Item -LiteralPath (Join-Path $closure 'install.cmd')).LastWriteTimeUtc -eq $t1) 'second staging: files with the same SHA256 are kept'
[IO.File]::AppendAllText((Join-Path $closure 'install.cmd'), 'tampered')
[IO.File]::AppendAllText((Join-Path $closure 'firmware\fw_a.bin'), 'tampered')
[void](Save-ContinuationClosure -PackageRoot $pkg -Manifest $m -FirmwareDir $fwDir)
Check ((Test-PackageManifest -PackageRoot $closure).ok -and -not (Test-FirmwareFolder $m.firmware (Join-Path $closure 'firmware')).Count) 'a changed copy in the closure is replaced and checked again'
[void](Save-ContinuationClosure -PackageRoot $closure -Manifest $m)
Check (Test-PackageManifest -PackageRoot $closure).ok 'a run that starts from its closure only checks it'
$bad = Join-Path $work 'pkg-damaged'
$mb = New-FakePackage -Dir $bad -Version '0.7.199.100-test.2'
[IO.File]::AppendAllText((Join-Path $bad 'payload\kmd\bc250kmd.inf'), '; changed')
$threw = $null; try { [void](Save-ContinuationClosure -PackageRoot $bad -Manifest $mb) } catch { $threw = $_.Exception.Message }
Check ($threw -match 'continuation closure .*changed payload/kmd/bc250kmd\.inf') "a damaged source package is refused: $threw"
$badFw = Join-Path $work 'firmware-bad'
Write-Text (Join-Path $badFw 'fw_a.bin') 'other'
$threw = $null; try { [void](Save-ContinuationClosure -PackageRoot $pkg -Manifest $m -FirmwareDir $badFw -Destination (Join-Path $work 'closure-badfw')) } catch { $threw = $_.Exception.Message }
Check ($threw -match 'firmware') "a firmware folder with a changed or missing file is refused: $threw"

'[G-STAGE] package layout: setup.exe beside files\ in the unpacked release, in the folder itself in a closure, hashed by the manifest'
$top = Join-Path $work 'unpacked\amdgpu-wddm-tester-test.3'
$lay = Join-Path $top 'files'
$mL = New-FakePackage -Dir $lay -Version '0.7.199.100-test.3' -Setup
Check ((Get-PackageSetupExe $lay) -eq (Join-Path $top 'setup.exe')) 'the setup window of an unpacked release is found one level above the package root'
Check (Test-PackageManifest -PackageRoot $lay).ok 'the package verifies with setup.exe beside files\'
$lc = Save-ContinuationClosure -PackageRoot $lay -Manifest $mL -FirmwareDir $fwDir
Check (Test-Path -LiteralPath (Join-Path $lc 'setup.exe') -PathType Leaf) 'the closure gets its own copy of setup.exe'
Check ((Get-PackageSetupExe $lc) -eq (Join-Path $lc 'setup.exe')) 'the setup window of a closure is found in the package root itself'
Check (Test-PackageManifest -PackageRoot $lc).ok 'the closure verifies with its own copy'
[IO.File]::AppendAllText((Join-Path $lc 'setup.exe'), 'tampered')
$chk = Test-PackageManifest -PackageRoot $lc
Check ((-not $chk.ok) -and ($chk.detail -match 'changed setup\.exe')) "a changed setup.exe is a finding: $($chk.detail)"
Remove-Item -LiteralPath (Join-Path $lc 'setup.exe') -Force
$chk = Test-PackageManifest -PackageRoot $lc
Check ((-not $chk.ok) -and ($chk.detail -match 'missing setup\.exe')) "a missing setup.exe is a finding: $($chk.detail)"
[void](Save-ContinuationClosure -PackageRoot $lay -Manifest $mL -FirmwareDir $fwDir)
Check (Test-PackageManifest -PackageRoot $lc).ok 'a closure whose setup.exe was removed is staged again and verifies'
# A folder that holds its own copy never reads the folder above it: a setup.exe of another build beside a closure or
# a prepared folder must not hide the package's own copy, and must not stand in for a tampered one.
$foreign = Join-Path (Split-Path $lc) 'setup.exe'
Write-Text $foreign 'OTHER BUILD'
Check ((Get-PackageSetupExe $lc) -eq (Join-Path $lc 'setup.exe')) 'a closure reads its own setup.exe, not another build''s copy beside it'
Check (Test-PackageManifest -PackageRoot $lc).ok 'a closure with its own copy verifies although the folder above holds another setup.exe'
[IO.File]::AppendAllText((Join-Path $lc 'setup.exe'), 'tampered')
$chk = Test-PackageManifest -PackageRoot $lc
Check ((-not $chk.ok) -and ($chk.detail -match 'changed setup\.exe')) "a tampered copy is not masked by the folder above: $($chk.detail)"
Remove-Item -LiteralPath $foreign -Force
[void](Save-ContinuationClosure -PackageRoot $lay -Manifest $mL -FirmwareDir $fwDir)
$recL = New-CompatibilityRecord -PackageRoot $lay -Version '0.7.199.100-test.3' -Firmware $fwPin -KmdBuild '0.7.199.1' -KmdAbi '0x000700C7' -DriverVer '0.7.199.100'
Check ($recL.continuation.setup_exe -eq 'setup.exe') "the compatibility record names the setup window by its file name: $($recL.continuation.setup_exe)"

'[G-STAGE] continuation command: the setup window of the closure, else Windows PowerShell with the closure''s install.ps1; verify from the install root'
$psExe = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
$c = Get-ContinuationCommand -Kind continue -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $true
Check (($c.exe -eq $psExe) -and ((@($c.arguments) -join ' ') -eq "-NoProfile -ExecutionPolicy Bypass -File $closure\installer\install.ps1 -HoldWindow -LogonContinuation")) 'GUI run, closure without a setup window: Windows PowerShell runs the closure''s install.ps1 directly (no cmd.exe)'
Write-Text (Join-Path $closure $script:SetupExeName) 'exe'
$c = Get-ContinuationCommand -Kind continue -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $true
Check (($c.exe -eq (Join-Path $closure $script:SetupExeName)) -and ((@($c.arguments) -join ' ') -eq '--continue')) 'GUI run: the closure''s setup window with --continue'
$c = Get-ContinuationCommand -Kind continue -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $false
Check ((@($c.arguments) -join ' ') -eq "-NoProfile -ExecutionPolicy Bypass -File $closure\installer\install.ps1 -HoldWindow -LogonContinuation") 'command-line run: the closure''s install.ps1, never the original folder'
$c = Get-ContinuationCommand -Kind verify -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $false
$line = Format-CommandLine $c.exe $c.arguments
$argv = [EngineUnits.Argv]::Split($line)
Check (($argv[0] -eq $psExe) -and ($argv[5] -eq 'C:\Program Files\amdgpu-wddm\installer\install.ps1') -and (($argv[6..($argv.Count - 1)] -join ' ') -eq '-HoldWindow -Verify -LogonContinuation')) "verify, marked as the continuation at a logon (BD-359): $line"
$c = Get-ContinuationCommand -Kind verify -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $false -LegacyInstallRoot $true
Check ((@($c.arguments) -join ' ') -eq '-NoProfile -ExecutionPolicy Bypass -File C:\Program Files\amdgpu-wddm\installer\install.ps1 -HoldWindow -Verify') 'verify after a legacy rollback: no -LogonContinuation for the legacy engine in the install root'
$c = Get-ContinuationCommand -Kind continue -Closure $closure -InstallRoot 'C:\Program Files\amdgpu-wddm' -Gui $false -LegacyInstallRoot $true
Check (@($c.arguments) -contains '-LogonContinuation') 'continue: -LogonContinuation, because the closure holds this engine and nobody sees the plan again'
Remove-Item -LiteralPath (Join-Path $closure $script:SetupExeName) -Force

'[G-STAGE] RunOnce continuation run for real from folders with spaces and command metacharacters (R7)'
# The RunOnce line is started as Windows starts it (program, then the tail as one string); a stub install.ps1 records
# the path and the switches it received. No console window: CreateNoWindow.
foreach ($name in 'AMD&GPU', 'a b (x) 100%PATH%^!y', 'semi;colon,comma=eq') {
    $root = Join-Path $work "runonce\$name"
    Write-Text (Join-Path $root 'installer\install.ps1') "param([switch]`$HoldWindow, [switch]`$Verify, [switch]`$LogonContinuation)`r`n[IO.File]::WriteAllText((Join-Path `$PSScriptRoot 'ran.json'), ([ordered]@{ path = `$PSCommandPath; hold = [bool]`$HoldWindow; verify = [bool]`$Verify; continuation = [bool]`$LogonContinuation } | ConvertTo-Json))`r`n"
    foreach ($kind in 'continue', 'verify') {
        $ran = Join-Path $root 'installer\ran.json'
        Remove-Item -LiteralPath $ran -Force -ErrorAction SilentlyContinue
        $c = Get-ContinuationCommand -Kind $kind -Closure $root -InstallRoot $root -Gui $false
        $line = Format-CommandLine $c.exe $c.arguments
        $tail = $line.Substring($c.exe.Length + 3)
        $psi = New-Object Diagnostics.ProcessStartInfo -ArgumentList $c.exe, $tail
        $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
        $p = [Diagnostics.Process]::Start($psi)
        [void]$p.WaitForExit(60000)
        $got = $(if (Test-Path -LiteralPath $ran) { Get-Content -LiteralPath $ran -Raw | ConvertFrom-Json })
        Check ($got -and ($got.path -eq (Join-Path $root 'installer\install.ps1')) -and $got.hold -and ($got.verify -eq ($kind -eq 'verify')) -and $got.continuation) "${kind} from '$name': the script ran with its own path and switches ($line)"
    }
}

'[G-STAGE] kept repair set: active + previous, older removed, firmware completed from the installed files'
$pk = Get-PackagesDir
foreach ($v in '0.7.197.100-tester.1', '0.7.198.100-tester.10') { Write-Text (Join-Path $pk "$v\manifest.json") '{}' }
Write-Text (Join-Path $pk 'index.json') (([ordered]@{ schema = $script:RepairIndexSchema; active = [ordered]@{ version = '0.7.198.100-tester.10' }; previous = [ordered]@{ version = '0.7.197.100-tester.1' } }) | ConvertTo-Json)
Remove-Item -LiteralPath (Join-Path $closure 'firmware') -Recurse -Force
$installed = Join-Path $work 'installed-firmware'
foreach ($f in $fwFiles) { Write-Text (Join-Path $installed $f.name) $f.text }
$idx = Complete-RepairSet -Manifest $m -Closure $closure -FirmwareFiles @($fwFiles | ForEach-Object { Join-Path $installed $_.name })
$left = @(Get-ChildItem -LiteralPath $pk -Directory | ForEach-Object { $_.Name } | Sort-Object)
Check ((($left -join ',') -eq "0.7.198.100-tester.10,$($m.version)") -and ($idx.active.version -eq $m.version) -and ($idx.previous.version -eq '0.7.198.100-tester.10')) "sets kept: $($left -join ', ')"
Check ($idx.active.firmware_complete -and -not $idx.previous.firmware_complete -and $idx.active.manifest_sha256 -eq (Get-Sha256 (Join-Path $closure 'manifest.json'))) 'index: active set complete with its manifest hash; the old set without firmware is marked incomplete'
$disk = Get-Content -LiteralPath (Join-Path $pk 'index.json') -Raw | ConvertFrom-Json
Check (($disk.schema -eq $script:RepairIndexSchema) -and ($disk.active.version -eq $m.version)) 'index.json written'
$p = Get-RepairSetPlan $disk $m.version @($m.version, '0.7.198.100-tester.10')
Check (($p.previous -eq '0.7.198.100-tester.10') -and -not @($p.remove).Count) 'a repair of the active version keeps the previous set'
$p = Get-RepairSetPlan $disk '0.7.200.100-tester.13' @($m.version, '0.7.198.100-tester.10', '0.7.200.100-tester.13')
Check (($p.previous -eq $m.version) -and ((@($p.remove) -join ',') -eq '0.7.198.100-tester.10')) 'an upgrade keeps the set it replaces as previous and removes the one before'

'[G-STAGE] kept repair set: each set is checked against the firmware of its own manifest (R10)'
$saveStateDir = $script:StateDir
$script:StateDir = Join-Path $work 'state-r10'
$pk = Get-PackagesDir
$fw2Files = @([pscustomobject]@{ name = 'fw_a.bin'; path = 'amdgpu/fw_a.bin'; text = 'firmware a, older release' }, [pscustomobject]@{ name = 'LICENSE.amdgpu'; path = 'LICENSE.amdgpu'; text = 'licence' })
$fwPin2 = [pscustomobject]@{ commit = ('1' * 40); install_dir = 'C:\BC250\firmware'; url_templates = $fwPin.url_templates
    files = @($fw2Files | ForEach-Object { [pscustomobject]@{ name = $_.name; path = $_.path; sha256 = (Get-TextSha $_.text); size = $_.text.Length } }) }
function New-KeptSet([string]$Version, $Pin, $Files) {
    $d = Join-Path $pk $Version
    Write-Text (Join-Path $d 'manifest.json') (([ordered]@{ schema = 1; name = "pkg-$Version"; version = $Version; firmware = $Pin }) | ConvertTo-Json -Depth 6)
    foreach ($f in $Files) { Write-Text (Join-Path $d "firmware\$($f.name)") $f.text }
    return (Get-Content -LiteralPath (Join-Path $d 'manifest.json') -Raw | ConvertFrom-Json)
}
foreach ($c in @(
        @{ name = 'older set with its own, different firmware'; files = $fw2Files; want = $true }
        @{ name = 'older set holding the new release''s firmware instead of its own'; files = $fwFiles; want = $false })) {
    Remove-Item -LiteralPath $pk -Recurse -Force -ErrorAction SilentlyContinue
    [void](New-KeptSet '0.7.198.100-tester.10' $fwPin2 $c.files)
    $mNew = New-KeptSet '0.7.199.100-tester.11' $fwPin $fwFiles
    Write-Text (Join-Path $pk 'index.json') (([ordered]@{ schema = $script:RepairIndexSchema; active = [ordered]@{ version = '0.7.198.100-tester.10' } }) | ConvertTo-Json)
    $idx = Complete-RepairSet -Manifest $mNew -Closure (Join-Path $pk '0.7.199.100-tester.11')
    Check (($idx.previous.version -eq '0.7.198.100-tester.10') -and ($idx.previous.firmware_complete -eq $c.want) -and $idx.previous.manifest_valid -and $idx.active.firmware_complete) "$($c.name): previous firmware_complete $($idx.previous.firmware_complete) (want $($c.want)), active complete"
}
Write-Text (Join-Path $pk '0.7.198.100-tester.10\manifest.json') '{ "version": "0.7.197.100-tester.1" }'
$idx = Complete-RepairSet -Manifest $mNew -Closure (Join-Path $pk '0.7.199.100-tester.11')
Check ((-not $idx.previous.manifest_valid) -and (-not $idx.previous.firmware_complete)) 'a set whose manifest names another version or no firmware is not complete'
$script:StateDir = $saveStateDir

'[BD-089] the files of the installed release that a new one does not install, and our older driver packages'
$bdRoot = Join-Path $work 'bd089\install-root'
$bdSys = Join-Path $work 'bd089\system32'
$bdWow = Join-Path $work 'bd089\syswow64'
# A manifest of the shape the installer reads from disk: package-relative paths with the SHA256 of each file.
function New-Bd089Manifest {
    param([string]$Version, [string[]]$Paths, [hashtable]$Hashes = @{})
    $files = @($Paths | ForEach-Object { [ordered]@{ path = $_; sha256 = $(if ($Hashes.ContainsKey($_)) { $Hashes[$_] } else { Get-TextSha "content of $_" }); size = 1 } })
    return ((([ordered]@{ schema = 1; version = $Version; files = $files }) | ConvertTo-Json -Depth 5) | ConvertFrom-Json)
}
$mapCases = @(
    @{ p = 'payload/d3d12/amdgpu_wddm_d3d12.dll'; want = (Join-Path $bdRoot 'd3d12\amdgpu_wddm_d3d12.dll') }
    @{ p = 'payload/wow64/d3d11/amdgpu_wddm_d3d11.dll'; want = (Join-Path $bdRoot 'wow64\d3d11\amdgpu_wddm_d3d11.dll') }
    @{ p = 'payload/wow64/d3d12/amdgpu_wddm_d3d12.dll'; want = (Join-Path $bdRoot 'wow64\d3d12\amdgpu_wddm_d3d12.dll') }
    @{ p = 'payload/mft/amdgpu_wddm_mft_h264.dll'; want = (Join-Path $bdRoot 'mft\amdgpu_wddm_mft_h264.dll') }
    @{ p = 'payload/control/amdgpu_wddm_control.exe'; want = (Join-Path $bdRoot 'control\amdgpu_wddm_control.exe') }
    @{ p = 'payload/system32/bc250umd.dll'; want = (Join-Path $bdSys 'bc250umd.dll') }
    @{ p = 'payload/syswow64/bc250umd.dll'; want = (Join-Path $bdWow 'bc250umd.dll') }
    @{ p = 'installer/common.ps1'; want = (Join-Path $bdRoot 'installer\common.ps1') }
    @{ p = 'licenses/zlib-LICENSE.txt'; want = (Join-Path $bdRoot 'licenses\zlib-LICENSE.txt') }
    @{ p = 'THIRD-PARTY.md'; want = (Join-Path $bdRoot 'licenses\THIRD-PARTY.md') }
    @{ p = 'verify.cmd'; want = (Join-Path $bdRoot 'verify.cmd') }
    @{ p = 'uninstall.cmd'; want = (Join-Path $bdRoot 'uninstall.cmd') }
    @{ p = 'payload/kmd/bc250kmd.sys'; want = $null }                      # the driver store
    @{ p = 'payload/cert/amdgpu-wddm-release.cer'; want = $null }          # two certificate stores
    @{ p = 'payload/firmware/cyan_skillfish2_me.bin'; want = $null }       # the firmware folder of the KMD
    @{ p = 'payload/redist/vc_redist.x64.exe'; want = $null }              # Microsoft's installer runs from the package
    @{ p = 'install.cmd'; want = $null }                                   # read from the package, never copied
    @{ p = 'INSTALL.md'; want = $null }
    @{ p = 'setup.exe'; want = $null }                                     # the setup window runs from the package
    @{ p = 'payload/loose.dll'; want = $null }                             # no payload directory: nothing copies it
    @{ p = 'payload/d3d12/../../../evil.dll'; want = $null })
$bad = @()
foreach ($c in $mapCases) {
    $got = Get-InstalledPathOfPackageFile -PackagePath $c.p -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow
    if ([string]$got -ne [string]$c.want) { $bad += "$($c.p) -> $(if ($got) { $got } else { 'nothing' }) (expected $(if ($c.want) { $c.want } else { 'nothing' }))" }
}
Check (-not $bad.Count) "$($mapCases.Count) package paths land where install.ps1 copies them$(if ($bad.Count) { ': ' + ($bad -join '; ') })"

$shared = @('payload/d3d12/keep.dll', 'payload/tools/keep.exe', 'installer/common.ps1', 'verify.cmd')
$prevManifest = New-Bd089Manifest -Version '0.7.212.100-tester.14' -Paths ($shared + @('payload/desktop/old_helper.dll', 'payload/tools/moved.exe', 'payload/kmd/bc250kmd.sys', 'install.cmd', 'payload/d3d12/../../../evil.dll'))
$newManifest = New-Bd089Manifest -Version '0.7.213.101-tester.16' -Paths ($shared + @('payload/d3d12/moved.exe', 'payload/d3d12/added.dll', 'payload/kmd/bc250kmd.sys', 'install.cmd'))
$plan = @(Get-OrphanFilePlan -PreviousManifest $prevManifest -NewManifest $newManifest -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow)
$want = @((Join-Path $bdRoot 'desktop\old_helper.dll'), (Join-Path $bdRoot 'tools\moved.exe'))
Check (((@($plan | ForEach-Object { $_.path } | Sort-Object) -join ' | ') -eq ((@($want | Sort-Object) -join ' | '))) -and -not @($plan | Where-Object { $_.from_version -ne '0.7.212.100-tester.14' }).Count) "an upgrade removes what the installed release installed and this one does not, the moved file at its old place included, and names the release that installed it: $(@($plan | ForEach-Object { $_.path }) -join ', ')"
Check (-not @(Get-OrphanFilePlan -PreviousManifest $newManifest -NewManifest $newManifest -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow).Count) 'a reinstall or repair of the same version removes nothing'
Check (-not @(Resolve-OrphanFilePlan (Get-OrphanFilePlan -PreviousManifest $newManifest -NewManifest $newManifest -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow)).Count) 'an empty repair plan also resolves without a null LiteralPath (BD-172)'
Check (-not @(Resolve-OrphanFilePlan @()).Count -and -not @(Resolve-OrphanFilePlan $null).Count) 'empty and null orphan inputs produce no rows'
$stubPrev = New-Bd089Manifest -Version '0.7.212.100-tester.14' -Paths @('payload/system32/bc250umd.dll', 'payload/syswow64/bc250umd.dll')
$stubNew = New-Bd089Manifest -Version '0.7.213.101-tester.16' -Paths @('payload/system32/bc250umd.dll')
$stubPlan = @(Get-OrphanFilePlan -PreviousManifest $stubPrev -NewManifest $stubNew -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow)
Check ((@($stubPlan).Count -eq 1) -and ($stubPlan[0].path -eq (Join-Path $bdWow 'bc250umd.dll'))) "a stub that this release no longer ships is a row for its own folder: $(@($stubPlan | ForEach-Object { $_.path }) -join ', ')"

$keptText = 'a tester put their own file here'
$sameFile = Join-Path $bdRoot 'desktop\old_helper.dll'
$changedFile = Join-Path $bdRoot 'tools\old_tool.exe'
Write-Text $sameFile 'the helper of the older release'
Write-Text $changedFile $keptText
$hashes = @{ 'payload/desktop/old_helper.dll' = (Get-TextSha 'the helper of the older release'); 'payload/tools/old_tool.exe' = (Get-TextSha 'what the older release installed') }
$resolvePrev = New-Bd089Manifest -Version '0.7.212.100-tester.14' -Paths @('payload/desktop/old_helper.dll', 'payload/tools/old_tool.exe', 'payload/tools/gone.dll') -Hashes $hashes
$resolveNew = New-Bd089Manifest -Version '0.7.213.101-tester.16' -Paths @('payload/d3d12/added.dll')
$rows = @(Resolve-OrphanFilePlan (Get-OrphanFilePlan -PreviousManifest $resolvePrev -NewManifest $resolveNew -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow))
$states = @{}; foreach ($row in $rows) { $states[$row.path] = $row.state }
Check ((@($rows).Count -eq 3) -and ($states[$sameFile] -eq 'remove') -and ($states[$changedFile] -eq 'changed') -and ($states[(Join-Path $bdRoot 'tools\gone.dll')] -eq 'absent')) "the file with the recorded SHA256 is removed, the one with other bytes is kept and reported, the one that is gone is absent: $(@($rows | ForEach-Object { "$(Split-Path $_.path -Leaf)=$($_.state)" }) -join ', ')"
Check (([IO.File]::ReadAllText($changedFile) -eq $keptText) -and (Test-Path -LiteralPath $sameFile)) 'the plan reads only: no file is removed while it is computed'

# BD-172 / DriverStore: the old UMD locations disappear from the installed map even though the DLLs
# remain in the new manifest, under payload/kmd. Only unchanged, previously owned files can be removed.
$legacyPaths = @('payload/desktop/bc250umd.dll', 'payload/d3d12/amdgpu_wddm_d3d12.dll', 'payload/wow64/d3d12/amdgpu_wddm_d3d12.dll')
$legacyHashes = @{}
foreach ($path in $legacyPaths) {
    $dest = Get-InstalledPathOfPackageFile -PackagePath $path -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow
    Write-Text $dest 'old UMD bytes'
    $legacyHashes[$path] = Get-TextSha 'old UMD bytes'
}
$migrationOld = New-Bd089Manifest -Version 'tester.30' -Paths $legacyPaths -Hashes $legacyHashes
$migrationNew = New-Bd089Manifest -Version 'tester.31' -Paths @('payload/kmd/bc250umd.dll', 'payload/kmd/amdgpu_wddm_d3d12.dll', 'payload/kmd/amdgpu_wddm_d3d12_32.dll')
$migrationRows = @(Resolve-OrphanFilePlan (Get-OrphanFilePlan -PreviousManifest $migrationOld -NewManifest $migrationNew -InstallRoot $bdRoot -SystemDir $bdSys -SysWowDir $bdWow))
Check ($migrationRows.Count -eq 3 -and @($migrationRows | Where-Object { $_.state -ne 'remove' }).Count -eq 0) 'DriverStore migration selects all three unchanged old UMD copies for removal'

$inventory = @(
    [pscustomobject]@{ Driver = 'oem9.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'BC-250 lab (D-Ogi)'; Version = '0.7.198.100' }
    [pscustomobject]@{ Driver = 'oem12.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'amdgpu-wddm'; Version = '0.7.208.100' }
    [pscustomobject]@{ Driver = 'oem13.inf'; OriginalFileName = 'nvidia.inf'; Version = '32.0.15.6094' }
    [pscustomobject]@{ Driver = 'oem15.inf'; OriginalFileName = 'bc250kmd.inf'; ProviderName = 'amdgpu-wddm'; Version = '0.7.213.101' })
$rowsPnp = @(Get-OurDriverPackageRows -Packages $inventory)
Check (((@($rowsPnp | ForEach-Object { "$($_.published)=$($_.version)" }) -join ', ') -eq 'oem9.inf=0.7.198.100, oem12.inf=0.7.208.100, oem15.inf=0.7.213.101')) 'structured inventory: only our packages, each with its version'
$store = @(
    [pscustomobject]@{ published = 'oem9.inf'; version = '0.7.198.100'; date = '10/01/2026' }
    [pscustomobject]@{ published = 'oem12.inf'; version = '0.7.208.100'; date = '10/02/2026' }
    [pscustomobject]@{ published = 'oem15.inf'; version = '0.7.213.101'; date = '10/03/2026' })
$sp = Get-DriverStoreRemovePlan -Packages $store -BoundPublished 'oem15.inf' -PreviousVersion '0.7.208.100'
Check (((@($sp.remove) -join ',') -eq 'oem9.inf') -and ((@($sp.keep) -join ',') -eq 'oem15.inf,oem12.inf') -and ($sp.previous -eq 'oem12.inf')) "the bound package and the one of the previous repair set stay, the older one goes (remove: $(@($sp.remove) -join ', '))"
$sp = Get-DriverStoreRemovePlan -Packages $store -BoundPublished 'oem15.inf' -PreviousVersion $null
Check (((@($sp.remove) -join ',') -eq 'oem9.inf') -and ($sp.previous -eq 'oem12.inf') -and ($sp.why -match 'no previous repair set')) "no record of a previous repair set: the newest of the others is kept ($($sp.why))"
$sp = Get-DriverStoreRemovePlan -Packages $store -BoundPublished 'oem15.inf' -PreviousVersion '0.7.200.100'
Check (((@($sp.remove) -join ',') -eq 'oem9.inf') -and ($sp.previous -eq 'oem12.inf') -and ($sp.why -match 'has no package in the store')) "a previous repair set without a package in the store: the newest of the others is kept ($($sp.why))"
$sp = Get-DriverStoreRemovePlan -Packages $store -BoundPublished $null -PreviousVersion '0.7.208.100'
Check ((-not @($sp.remove).Count) -and (@($sp.keep).Count -eq 3) -and ($sp.why -match 'cannot be read')) "the package of the GPU unknown: nothing is removed ($($sp.why))"
$sp = Get-DriverStoreRemovePlan -Packages $store -BoundPublished 'oem3.inf' -PreviousVersion '0.7.208.100'
Check ((-not @($sp.remove).Count) -and ($sp.why -match 'is not one of ours')) "the GPU on a package that is not ours: nothing is removed ($($sp.why))"
$sp = Get-DriverStoreRemovePlan -Packages ($store + @([pscustomobject]@{ published = 'oem20.inf'; version = $null })) -BoundPublished 'oem15.inf' -PreviousVersion '0.7.208.100'
Check ((-not @($sp.remove).Count) -and ($sp.why -match 'oem20\.inf')) "a package of ours without a version this reading understands: nothing is removed ($($sp.why))"
$sp = Get-DriverStoreRemovePlan -Packages @($store[2]) -BoundPublished 'oem15.inf' -PreviousVersion '0.7.208.100'
Check ((-not @($sp.remove).Count) -and ((@($sp.keep) -join ',') -eq 'oem15.inf')) 'a first install leaves one package and removes nothing'

'[BD-150] the next start loads the package''s bc250kmd.sys, not only its version'
$shaNew = ('AB' * 32); $shaLab = ('85' * 32); $shaOld = ('52' * 32)
$storeNew = @([pscustomobject]@{ folder = 'bc250kmd.inf_amd64_aaaa'; sha256 = $shaOld }, [pscustomobject]@{ folder = 'bc250kmd.inf_amd64_bbbb'; sha256 = $shaNew })
$kd = Get-KmdImageDecision -WantSha $shaNew -Store $storeNew -Service ([pscustomobject]@{ path = 'C:\Windows\System32\DriverStore\FileRepository\bc250kmd.inf_amd64_bbbb\bc250kmd.sys'; sha256 = $shaNew })
Check ($kd.ok -and $kd.detail -match 'bc250kmd\.inf_amd64_bbbb') "a new package in the store and the service on its file passes ($($kd.detail))"
$kd = Get-KmdImageDecision -WantSha $shaNew.ToLowerInvariant() -Store $storeNew -Service ([pscustomobject]@{ path = 'x'; sha256 = $shaNew })
Check $kd.ok 'the SHA256 comparison ignores case'
# 22631, 2026-10-13: the INF matched the BD-077 lab package, pnputil kept it, the store has no copy of the package's KMD.
$kd = Get-KmdImageDecision -WantSha $shaNew -Store @([pscustomobject]@{ folder = 'bc250kmd.inf_amd64_2385'; sha256 = $shaLab }) -Service ([pscustomobject]@{ path = 'C:\x\bc250kmd.sys'; sha256 = $shaLab })
Check ((-not $kd.ok) -and $kd.detail -match 'no driver package in the store has it' -and $kd.detail -match 'bc250kmd\.inf_amd64_2385 85858585') "an INF that matched a stored package fails, naming the store ($($kd.detail))"
# 26200 shape with a distinct INF: the package is in the store, but the service stays on the older package.
$kd = Get-KmdImageDecision -WantSha $shaNew -Store $storeNew -Service ([pscustomobject]@{ path = 'C:\old\bc250kmd.sys'; sha256 = $shaOld })
Check ((-not $kd.ok) -and $kd.detail -match 'ranks the installed driver package above') "the service on another package's file fails ($($kd.detail))"
$kd = Get-KmdImageDecision -WantSha $shaNew -Store $storeNew -Service ([pscustomobject]@{ path = 'C:\gone\bc250kmd.sys'; sha256 = $null })
Check ((-not $kd.ok) -and $kd.detail -match 'unreadable') "a service image that cannot be read fails ($($kd.detail))"
$kd = Get-KmdImageDecision -WantSha $shaNew -Store $storeNew -Service $null
Check ($kd.ok -and $kd.detail -match 'no image path yet') 'a service without an ImagePath passes on the store alone'
$kd = Get-KmdImageDecision -WantSha $shaNew -Store @() -Service $null
Check ((-not $kd.ok) -and $kd.detail -match 'no package of ours') 'an empty store fails'
$kd = Get-KmdImageDecision -WantSha '' -Store $storeNew -Service $null
Check (-not $kd.ok) 'a package without a KMD hash fails'
$fr = Join-Path $work 'bd150-FileRepository'
foreach ($n in 'bc250kmd.inf_amd64_1111', 'bc250kmd.inf_amd64_2222', 'other.inf_amd64_3333') { [void][IO.Directory]::CreateDirectory((Join-Path $fr $n)) }
[IO.File]::WriteAllText((Join-Path $fr 'bc250kmd.inf_amd64_1111\bc250kmd.sys'), 'kmd one')
[IO.File]::WriteAllText((Join-Path $fr 'other.inf_amd64_3333\bc250kmd.sys'), 'not ours')
$rowsFr = @(Read-KmdStoreImages -Repository $fr)
Check ((@($rowsFr | ForEach-Object { $_.folder }) -join ',') -eq 'bc250kmd.inf_amd64_1111,bc250kmd.inf_amd64_2222' -and $rowsFr[0].sha256 -eq (Get-TextSha 'kmd one') -and $null -eq $rowsFr[1].sha256) "the store reading lists our folders only, with the SHA256 of each bc250kmd.sys ($(@($rowsFr | ForEach-Object { "$($_.folder)=$($_.sha256)" }) -join ', '))"
Check ((ConvertTo-Win32DriverPath '\SystemRoot\System32\DriverStore\FileRepository\a\bc250kmd.sys') -eq (Join-Path $env:windir 'System32\DriverStore\FileRepository\a\bc250kmd.sys') -and (ConvertTo-Win32DriverPath '\??\C:\BC250\bd135\bc250kmd.sys') -eq 'C:\BC250\bd135\bc250kmd.sys') 'service ImagePath forms resolve to Win32 paths'

'[BD-089] what is left of this release (the list uninstall.ps1 prints at the end)'
# Inventory is mocked: this test must not query DISM or depend on host elevation/language.
$savedInventoryReader = ${function:Read-DriverStorePackages}
function Read-DriverStorePackages { return @() }
$saveStateDir = $script:StateDir
$script:StateDir = Join-Path $work 'footprint-state\installer'
$fpRoot = Join-Path $work 'footprint\install-root'
$saveProfiles = $script:ProfilePathsOverride
$script:ProfilePathsOverride = @((Join-Path $work 'footprint\profiles\a'), (Join-Path $work 'footprint\profiles\b'))
$fp = @(Get-ReleaseFootprint -InstallRoot $fpRoot -State ([pscustomobject]@{ firmware_dir_existed = $true }) -MftKeys @('HKLM:\SOFTWARE\Classes\CLSID\{test}'))
$items = @($fp | ForEach-Object { $_.item })
$wantItems = @('install root', 'System32 stub', 'SysWOW64 stub', 'driver store', 'driver service', 'TPM driver store', 'TPM services', 'DP audio interrupt', 'policy keys', 'Vulkan registration', 'H.264 encoder keys', 'scheduled task', 'RunOnce entry', 'shortcuts', 'installer state', 'per-user data', 'per-user tuning recovery', 'per-user wallpaper', 'certificates', 'GPU firmware', 'control application data', 'system-tuning', 'system-tuning-recovery')
Check ((($items -join ' | ') -eq ($wantItems -join ' | '))) "every item of the release is checked: $($items -join ', ')"
Check (-not @($fp | Where-Object { $_.detail -match '^not read' }).Count) "every probe read its item$(if (@($fp | Where-Object { $_.detail -match '^not read' }).Count) { ': ' + (@($fp | Where-Object { $_.detail -match '^not read' } | ForEach-Object { "$($_.item) $($_.detail)" }) -join '; ') })"
$byItem = @{}; foreach ($row in $fp) { $byItem[$row.item] = $row }
Check ((-not $byItem['install root'].present) -and ($byItem['install root'].detail -match 'is gone')) 'an install root that is not there is gone'
Check ((@($byItem['H.264 encoder keys']).present) -and ($byItem['H.264 encoder keys'].detail -match '\{test\}')) 'the encoder keys come from the caller (uninstall.ps1 reads them with the classes key it uses)'
Check (($byItem['GPU firmware'].kept) -and ($byItem['control application data'].kept) -and ($byItem['per-user tuning recovery'].kept) -and ($byItem['per-user wallpaper'].kept) -and ($byItem['system-tuning'].kept) -and ($byItem['system-tuning-recovery'].kept) -and -not @($fp | Where-Object { $_.kept -and $_.item -notin @('GPU firmware', 'control application data','per-user tuning recovery','per-user wallpaper','system-tuning','system-tuning-recovery') }).Count) 'only pre-existing firmware, control backups, tuning recovery and the Nagi wallpaper picture are kept on purpose'
$fpShared = @(Get-ReleaseFootprint -InstallRoot $fpRoot -State $null -KeepShared $true)
$fpMore = @(@($fpShared | Where-Object { $_.kept } | ForEach-Object { $_.item }) | Where-Object { @($fp | Where-Object { $_.kept } | ForEach-Object { $_.item }) -notcontains $_ })
Check (($fpMore -join ', ') -eq 'driver service, DP audio interrupt, policy keys') "another package uses our service: its service, the audio interrupt and the policy keys are kept on purpose ($($fpMore -join ', '))"
Write-Text (Join-Path $fpRoot 'manifest.json') '{}'
Write-Text (Join-Path $script:StateDir 'state.json') '{}'
$fp2 = @(Get-ReleaseFootprint -InstallRoot $fpRoot -State $null)
$byItem2 = @{}; foreach ($row in $fp2) { $byItem2[$row.item] = $row }
Check ($byItem2['install root'].present -and ($byItem2['install root'].detail -match 'is there')) 'an install root that is there is reported as there'
Check ($byItem2['installer state'].present -and -not $byItem2['installer state'].kept) 'the installer state folder is reported, and it is not a kept item'
Check (-not $byItem2['GPU firmware'].kept) 'a firmware folder that the install created itself is not a kept item'
Check (-not @($fp2 | Where-Object { $_.item -eq 'H.264 encoder keys' } | Where-Object { $_.present }).Count) 'no encoder key given: the row says none'
Check ((-not $byItem['per-user data'].present) -and ($byItem['per-user data'].detail -match 'no per-user release data')) 'no profile with our folder: the per-user row is gone'
$udB = Join-Path $work 'footprint\profiles\b\AppData\Local\amdgpu-wddm'
Write-Text (Join-Path $udB 'vkd3d\x.cache') 'x'
$ud = @(Get-OurUserDataDirs)
Check (($ud.Count -eq 1) -and ($ud[0] -eq $udB)) "one profile with our folder: exactly that folder is found ($($ud -join ', '))"
$fp3 = @(Get-ReleaseFootprint -InstallRoot $fpRoot -State $null)
Check (@($fp3 | Where-Object { $_.item -eq 'per-user data' -and $_.present -and -not $_.kept }).Count -eq 1) 'per-user data that is there is reported as LEFT, not kept'
Remove-PathOrSchedule $udB
Check ((-not (Test-Path -LiteralPath $udB)) -and (-not @(Get-OurUserDataDirs).Count)) 'the uninstaller removal takes the per-user folder away'
${function:Read-DriverStorePackages} = $savedInventoryReader
$script:ProfilePathsOverride = $saveProfiles
$script:StateDir = $saveStateDir

$saveStateDir = $script:StateDir
$script:StateDir = Join-Path $work 'bd089-state'
Write-Text (Join-Path (Get-ClosureDir '0.7.208.100-tester.13') 'manifest.json') '{ "version": "0.7.208.100-tester.13", "kmd_version": "0.7.208.100" }'
Write-Text (Join-Path (Get-ClosureDir 'damaged') 'manifest.json') 'not a manifest'
Check (((Get-RepairSetDriverVersion '0.7.208.100-tester.13') -eq '0.7.208.100') -and ($null -eq (Get-RepairSetDriverVersion 'damaged')) -and ($null -eq (Get-RepairSetDriverVersion '0.7.199.100-tester.11')) -and ($null -eq (Get-RepairSetDriverVersion ''))) 'the driver version of a kept repair set comes from its own manifest; a damaged or missing set has none'
$script:StateDir = $saveStateDir

'[G-EVT] settings-impact rows from the registry-default plans'
$plan = Get-RegistryDefaultPlan -Defaults ([pscustomobject]@{ DpmMode = 1; DpmMaxMHz = 2000; EnableFullWddm = 2 }) -Previous ([pscustomobject]@{ DpmMaxMHz = 1500; EnableFullWddm = 2 }) -Current @{ DpmMaxMHz = 1500; EnableFullWddm = 1 } -Explicit @{} -Owned ([ordered]@{ UnconfirmedStarts = 0 })
$imp = Get-SettingsImpact @(@{ group = 'parameters'; plan = $plan })
$byName = @{}; foreach ($row in $imp.rows) { $byName[$row.name] = $row.decision }
Check (($byName.DpmMode -eq 'set') -and ($byName.DpmMaxMHz -eq 'update') -and ($byName.EnableFullWddm -eq 'kept') -and -not $byName.ContainsKey('UnconfirmedStarts')) "rows: $(($imp.rows | ForEach-Object { "$($_.name)=$($_.decision)" }) -join ', ') (installer-owned values left out)"
Check (($imp.summary.added -eq 1) -and ($imp.summary.updated -eq 1) -and ($imp.summary.kept -eq 1)) 'summary counts'

'[G-VER writer] running-release witness (docs/gui/interfaces.md section 1): loaded image, reply and boot bound; the reader''s rule'
$boot = [ordered]@{ boot_id = 41; boot_utc = '2026-10-04T08:00:00.0000000Z' }
$sysSha = [string]$m.components[0].sha256
$msha = 'AB' * 32
$reading = [ordered]@{ image = [ordered]@{ module = '\SystemRoot\System32\DriverStore\FileRepository\bc250kmd.inf_amd64_x\bc250kmd.sys'; path = 'C:\Windows\System32\DriverStore\FileRepository\bc250kmd.inf_amd64_x\bc250kmd.sys'; sha256 = $sysSha
        created_utc = '2026-10-03T20:00:00.0000000Z'; written_utc = '2026-10-03T19:00:00.0000000Z' }; reply_version = '0x000700C7' }
$w = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'verify' -Utc '2026-10-04T08:01:00.0000000Z'
$json = $w.record | ConvertTo-Json -Depth 4
$back = $json | ConvertFrom-Json
$keys = @('schema', 'boot_id', 'recorded_utc', 'recorded_by', 'release', 'version', 'manifest_sha256', 'kmd_image_sha256', 'kmd_build', 'kmd_abi')
Check ((@($keys | Where-Object { $null -eq $back.$_ -or [string]$back.$_ -eq '' }).Count -eq 0) -and ($back.schema -eq 1) -and ($json -match '"schema":\s*1,') -and ($json -match '"boot_id":\s*41,') -and ($back.recorded_by -eq 'verify') -and ($back.version -eq $m.version) -and ($back.release -eq $m.name) -and ($back.kmd_image_sha256 -eq $sysSha) -and ($back.kmd_abi -eq '0x000700C7') -and ($back.manifest_sha256 -eq $msha) -and ($back.kmd_build -match '^\d+\.\d+\.\d+\.\d+$')) 'matching image and reply: a witness with every field of section 1, none empty (schema and boot_id as numbers, kmd_build four parts)'
foreach ($c in @(
        @{ name = 'another image'; edit = { param($r) $r.image.sha256 = ('F' * 64) }; want = 'has SHA256' }
        @{ name = 'another reply'; edit = { param($r) $r.reply_version = '0x000700C6' }; want = 'replies 0x000700C6' }
        @{ name = 'no reply'; edit = { param($r) $r.reply_version = $null }; want = 'no driver reply' }
        @{ name = 'not loaded'; edit = { param($r) $r.image = $null }; want = 'no bc250kmd.sys among the loaded drivers' }
        @{ name = 'image file written after the boot started'; edit = { param($r) $r.image.written_utc = '2026-10-04T08:00:30.0000000Z' }; want = 'replaced after this boot started' }
        @{ name = 'image file created after the boot started'; edit = { param($r) $r.image.created_utc = '2026-10-04T08:00:30.0000000Z' }; want = 'replaced after this boot started' }
        @{ name = 'image times unreadable'; edit = { param($r) $r.image.created_utc = $null }; want = 'times of the loaded image' })) {
    $rd = [ordered]@{ image = $(if ($reading.image) { [ordered]@{ module = $reading.image.module; path = $reading.image.path; sha256 = $reading.image.sha256; created_utc = $reading.image.created_utc; written_utc = $reading.image.written_utc } }); reply_version = $reading.reply_version }
    & $c.edit $rd
    $w2 = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $rd -Boot $boot -RecordedBy 'verify'
    Check ((-not $w2.record) -and ($w2.reason -match [regex]::Escape($c.want))) "$($c.name): no witness ($($w2.reason))"
}
$w3 = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot ([ordered]@{ boot_id = $null; boot_utc = $null }) -RecordedBy 'verify'
Check (-not $w3.record) 'unknown boot: no witness'
$w4 = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'start-confirm' -State ([pscustomobject]@{ mutation_boot_id = 41; mutation_utc = '2026-10-04T08:00:40.0000000Z' })
Check ((-not $w4.record) -and ($w4.reason -match 'install action ran in this boot')) "an install action in this boot: no witness until the next start ($($w4.reason))"
$w5 = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'start-confirm' -State ([pscustomobject]@{ mutation_boot_id = 40; mutation_utc = '2026-10-03T21:00:00.0000000Z' })
Check ([bool]$w5.record) 'an install action of an earlier boot: the witness is written'
$w6 = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 'ABC' -Reading $reading -Boot $boot -RecordedBy 'verify'
Check ((-not $w6.record) -and ($w6.reason -match 'no SHA256')) 'a manifest hash that is not 64 hex digits: no witness'
foreach ($c in @(@{ f = 'kmd_build'; v = '0.7.199'; want = 'four-part' }, @{ f = 'kmd_abi'; v = '7'; want = '8 hex digits' }, @{ f = 'name'; v = ''; want = 'no release' })) {
    $m2 = $m | ConvertTo-Json -Depth 8 | ConvertFrom-Json
    $m2.($c.f) = $c.v
    $w7 = Get-RunningReleaseWitness -Manifest $m2 -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'verify'
    Check ((-not $w7.record) -and ($w7.reason -match $c.want)) "manifest $($c.f) '$($c.v)': no witness ($($w7.reason))"
}
$opath = Join-Path $work 'owner-test.json'
[IO.File]::WriteAllText($opath, '{}')
$why = Set-AdminOwner $opath
$own = (Get-Acl -LiteralPath $opath).GetOwner([Security.Principal.SecurityIdentifier]).Value
Check ((-not $why -and $own -in 'S-1-5-32-544', 'S-1-5-18') -or ($why -and -not (([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)))) "owner of a written record: Administrators or SYSTEM ($(if ($own -in 'S-1-5-32-544', 'S-1-5-18') { $own } else { 'not elevated here: the owner stays this user, and the writer reports it' }))"
Remove-Item -LiteralPath $opath -Force -ErrorAction SilentlyContinue
$wit = $back
Check ((Test-RunningReleaseWitness -Witness $wit -Boot $boot -Reply '0x000700C7' -State $null).valid) 'reader: witness of this boot, no install action: valid'
Check (-not (Test-RunningReleaseWitness -Witness $wit -Boot ([ordered]@{ boot_id = 42 }) -Reply '0x000700C7').valid) 'reader: witness of an earlier boot: ignored'
Check (-not (Test-RunningReleaseWitness -Witness $wit -Boot $boot -Reply '0x000700C8').valid) 'reader: another driver reply: not this release'
Check (-not (Test-RunningReleaseWitness -Witness $wit -Boot $boot -Reply '0x000700C7' -State ([pscustomobject]@{ mutation_boot_id = 41; mutation_utc = '2026-10-04T08:05:00.0000000Z' })).valid) 'reader: an install action after the witness in this boot voids it'
Check (-not (Test-RunningReleaseWitness -Witness $wit -Boot $boot -Reply '0x000700C7' -State ([pscustomobject]@{ mutation_boot_id = 41; mutation_utc = '2026-10-04T07:59:00.0000000Z' })).valid) 'BD-138 reader: legacy action UTC cannot prove it preceded the witness'
Check ((Test-RunningReleaseWitness -Witness $wit -Boot $boot -Reply '0x000700C7' -State ([pscustomobject]@{ mutation_boot_id = 40; mutation_utc = '2026-10-04T09:00:00.0000000Z' })).valid) 'reader: an install action of another boot leaves it valid'
$wpath = Join-Path $work 'running-release.json'
$testStatePath = Join-Path $work 'absent-state\state.json'
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'verify' -Boot $boot -Path $wpath -StatePath $testStatePath
Check (($why -match 'no bc250kmd\.sys among the loaded drivers|no driver reply') -and -not (Test-Path -LiteralPath $wpath)) "on this PC (no driver): nothing written ($why)"
$why = Write-RunningReleaseWitness -InstallRoot (Join-Path $work 'nowhere') -RecordedBy 'start-confirm' -Path $wpath -StatePath $testStatePath
Check (($why -match 'no manifest\.json') -and -not (Test-Path -LiteralPath $wpath)) 'no installed release: nothing written, no exception'
Check ($script:WitnessPath -eq (Join-Path $env:ProgramData 'amdgpu-wddm\installer\running-release.json')) "the witness lives in the installer's state folder: $($script:WitnessPath)"

'[G-VER writer] publication under the installer lock: no install action between the readings and the witness (R4)'
# The writer reaches publication when it returns nothing, or (not elevated here) removes the file again because its
# owner cannot be Administrators: both mean that it published.
$wsDir = Join-Path $work 'witness-state'
$wsPath = Join-Path $wsDir 'state.json'
Write-Text $wsPath '{ "schema": 1, "phase": "verified" }'
function Test-Published([string]$Why) { return ((-not $Why) -or ($Why -match 'witness removed again')) }
$wp = Join-Path $work 'r4\running-release.json'
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'start-confirm' -Boot $boot -Path $wp -StatePath $wsPath -Reading $reading
Check (Test-Published $why) "lock free: the start-confirm writer takes engine.lock and publishes ($(if ($why) { $why } else { 'written' }))"
$held = Open-InstallerLock -Directory $wsDir -WaitMs 0
$clock = [Diagnostics.Stopwatch]::StartNew()
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'start-confirm' -Boot $boot -Path (Join-Path $work 'r4\busy.json') -StatePath $wsPath -Reading $reading -LockWaitMs 600
Check (($why -match 'holds engine\.lock') -and -not (Test-Path -LiteralPath (Join-Path $work 'r4\busy.json')) -and $clock.ElapsedMilliseconds -lt 5000) "an installer holds engine.lock: no witness after a bounded wait of $($clock.ElapsedMilliseconds) ms ($why)"
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'verify' -Boot $boot -Path (Join-Path $work 'r4\held.json') -StatePath $wsPath -Reading $reading -LockHeld
Check (Test-Published $why) 'verify, which holds engine.lock itself (-LockHeld): no second acquisition, publishes'
$held.Dispose()
$script:blocked = $null
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'start-confirm' -Boot $boot -Path (Join-Path $work 'r4\race.json') -StatePath $wsPath -Reading $reading -BeforePublish { $script:blocked = (Open-InstallerLock -Directory $wsDir -WaitMs 0) }
Check (($null -eq $script:blocked) -and (Test-Published $why)) 'an installer that starts between the readings and the publication cannot take engine.lock'
if ($script:blocked) { $script:blocked.Dispose() }
$why = Write-RunningReleaseWitness -InstallRoot $pkg -RecordedBy 'start-confirm' -Boot $boot -Path (Join-Path $work 'r4\mutated.json') -StatePath $wsPath -Reading $reading -BeforePublish {
    Write-Text $wsPath (([ordered]@{ schema = 1; phase = 'files-copied'; mutation_boot_id = 41; mutation_utc = '2026-10-04T08:02:00.0000000Z' }) | ConvertTo-Json) }
Check (($why -match 'recorded during the reading') -and -not (Test-Path -LiteralPath (Join-Path $work 'r4\mutated.json'))) "an install action of this boot recorded between the readings and the publication: no witness ($why)"

'[engine] install action record in state.json (docs/gui/interfaces.md section 2): dry runs record nothing'
$script:state = [pscustomobject]@{ schema = 1; phase = 'new' }
$script:DryRunMode = $true
Set-MutationRecord -Save
Check ((-not $script:state.PSObject.Properties['mutation_utc']) -and -not (Test-Path -LiteralPath $script:StatePath)) 'dry run: no record'
$script:DryRunMode = $false
Set-MutationRecord -Save
$saved = Get-Content -LiteralPath $script:StatePath -Raw | ConvertFrom-Json
$t0 = [string]$saved.mutation_utc
Check (($null -ne $saved.mutation_boot_id) -and ($saved.mutation_boot_id -eq (Get-BootIdentity).boot_id) -and $t0) "first change: saved at once, boot $($saved.mutation_boot_id), $t0"
Start-Sleep -Milliseconds 20
Set-MutationRecord
Check (([string]$script:state.mutation_utc -gt $t0) -and ([string](Get-Content -LiteralPath $script:StatePath -Raw | ConvertFrom-Json).mutation_utc -eq $t0)) 'a later change moves the time on in memory; the next save of the state writes it'
# R3: the first change of a run cannot be made when its record cannot be saved (state.json not writable).
$script:state = [pscustomobject]@{ schema = 1; phase = 'testsigning-active' }
$script:Mutated = $false; $script:EngineMutationSeen = $false
$script:OnFirstChange = { Set-MutationRecord -Save }; $script:OnMutation = { Set-MutationRecord }
$realSave = ${function:Save-InstallState}
Set-Item -Path function:Save-InstallState -Value { param($State) throw 'test: state.json is read-only' }
$script:actionRan = $false; $err = $null
try { [void](Invoke-Change 'a test change' { $script:actionRan = $true }) } catch { $err = $_.Exception.Message }
Set-Item -Path function:Save-InstallState -Value $realSave
Check ((-not $script:actionRan) -and ($err -match 'could not be recorded') -and (-not $script:Mutated) -and (-not $script:EngineMutationSeen)) "the record cannot be saved: the change does not run, the run claims no change ($err)"
$script:actionRan = $false
[void](Invoke-Change 'a test change' { $script:actionRan = $true })
Check ($script:actionRan -and $script:Mutated -and (Get-Content -LiteralPath $script:StatePath -Raw | ConvertFrom-Json).mutation_boot_id -eq (Get-BootIdentity).boot_id) 'with the record saved, the same change runs'
$script:Mutated = $false; $script:EngineMutationSeen = $false; $script:OnFirstChange = $null; $script:OnMutation = $null
$script:state = $null

'[engine] one mutating engine at a time'
$lockDir = Join-Path $work 'lock'
Check (Enter-EngineLock $lockDir) 'first engine takes the lock'
$first = $script:EngineLock
Check (-not (Enter-EngineLock $lockDir)) 'a second engine is refused while the first runs'
$first.Dispose()
Check (Enter-EngineLock $lockDir) 'the lock is free again when the first engine ends'
$script:EngineLock.Dispose()
$script:DryRunMode = $true
Check (Enter-EngineLock $lockDir) 'a dry run takes no lock'
$script:DryRunMode = $false

'[C7] compatibility record'
$cv = Test-CompatibilityRecord -PackageRoot $pkg
Check ($cv.ok -and (-not $cv.record.no_live_rebind.reboot_directive) -and $cv.record.no_live_rebind.method -eq 'di-install-as-set' -and ((@($cv.record.no_live_rebind.install_sections) -join ',') -eq 'Bc250_Install')) 'a compliant package verifies'
foreach ($c in @(
        @{ name = 'legacy record without its INF Reboot directive'; args = @{ EditRecord = { param($r) $r.no_live_rebind.Remove('method'); $r.no_live_rebind.reboot_directive = $true } }; want = 'compat.live-rebind' }
        @{ name = 'unsupported method'; args = @{ EditRecord = { param($r) $r.no_live_rebind.method = 'force-rebind' } }; want = 'compat.live-rebind' }
        @{ name = 'wrong native flags'; args = @{ EditRecord = { param($r) $r.no_live_rebind.flags = 2 } }; want = 'compat.live-rebind' }
        @{ name = 'wrong helper hash'; args = @{ EditRecord = { param($r) $r.no_live_rebind.helper_sha256 = ('0' * 64) } }; want = 'compat.live-rebind' }
        @{ name = 'new method with forbidden display directive'; args = @{ Inf = $infLegacy }; want = 'compat.live-rebind' }
        @{ name = 'no record'; args = @{ NoRecord = $true }; want = 'compat.missing' }
        @{ name = 'unknown record schema'; args = @{ EditRecord = { param($r) $r.schema = 'amdgpu-wddm.compatibility/0' } }; want = 'compat.unknown-schema' }
        @{ name = 'another firmware set'; args = @{ EditRecord = { param($r) $r.firmware.files[0].sha256 = ('0' * 64) } }; want = 'compat.firmware' }
        @{ name = 'another engine contract'; args = @{ EditRecord = { param($r) $r.engine.contract = 'amdgpu-wddm.engine/0' } }; want = 'compat.engine' }
        @{ name = 'record claims the directive with new method'; args = @{ EditRecord = { param($r) $r.no_live_rebind.reboot_directive = $true } }; want = 'compat.live-rebind' })) {
    $d = Join-Path $work ('compat-' + ($c.name -replace '[^a-z0-9]+', '-'))
    $a = $c.args
    [void](New-FakePackage -Dir $d @a)
    $cv = Test-CompatibilityRecord -PackageRoot $d
    Check ((-not $cv.ok) -and (@($cv.reasons) -contains $c.want)) "$($c.name): refused ($(@($cv.reasons) -join ', '))"
}
$legacy = Join-Path $work 'compat-legacy-deferred'
[void](New-FakePackage -Dir $legacy -Inf $infLegacy -EditRecord { param($r) $r.no_live_rebind.Remove('method'); $r.no_live_rebind.reboot_directive = $true })
Check (Test-CompatibilityRecord -PackageRoot $legacy).ok 'old deferred packages remain readable for rollback'
$cv = Test-CompatibilityRecord -PackageRoot $pkg -FirmwareDir $badFw
Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.firmware-incomplete')) 'a set whose firmware folder is incomplete is refused'
$cv = Test-CompatibilityRecord -PackageRoot $pkg -FirmwareDir $fwDir
Check $cv.ok 'a set with its complete firmware verifies'
[IO.File]::AppendAllText((Join-Path $pkg 'compatibility.json'), ' ')
$cv = Test-CompatibilityRecord -PackageRoot $pkg
Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.package-damaged')) 'a record changed after the build fails the package integrity'
# R11: a listed, hash-valid record that is not one JSON object of the schema is no record.
foreach ($c in @(@{ name = 'JSON null'; text = 'null' }, @{ name = 'a number'; text = '7' }, @{ name = 'a string'; text = '"amdgpu-wddm.compatibility/1"' },
        @{ name = 'an array'; text = '[ { "schema": "amdgpu-wddm.compatibility/1" } ]' }, @{ name = 'an empty file'; text = '' }, @{ name = 'an empty object'; text = '{}' })) {
    $d = Join-Path $work ('compat-raw-' + ($c.name -replace '[^a-z0-9]+', '-'))
    [void](New-FakePackage -Dir $d -RawRecord -RecordText $c.text)
    $cv = Test-CompatibilityRecord -PackageRoot $d
    Check ((-not $cv.ok) -and ($null -eq $cv.record) -and (@($cv.reasons | Where-Object { $_ -in 'compat.unknown-schema', 'compat.unreadable' }).Count -ge 1)) "$($c.name) as the record: refused ($(@($cv.reasons) -join ', '))"
}
# Multi-family 2-INF compatibility record: firmware.families cross-check and strict -FamilyId folder validation.
$cyanNames = @(Get-DriverStoreFirmwareNames -FamilyId 'cyan-skillfish')
$phxNames = @(Get-DriverStoreFirmwareNames -FamilyId 'phoenix')
$licRow = [ordered]@{ name = 'LICENSE.amdgpu'; path = 'LICENSE.amdgpu'; sha256 = (Get-TextSha 'licence-multi'); size = 'licence-multi'.Length }
$cyanRows = @(foreach ($n in $cyanNames) { $txt = "blob-$n"; [ordered]@{ name = $n; path = "amdgpu/$n"; sha256 = (Get-TextSha $txt); size = $txt.Length } }) + @($licRow)
$phxRows = @(foreach ($n in $phxNames) { $txt = "blob-$n"; [ordered]@{ name = $n; path = "amdgpu/$n"; sha256 = (Get-TextSha $txt); size = $txt.Length } }) + @($licRow)
$unionRows = @($cyanRows | Where-Object { $_.name -cne 'LICENSE.amdgpu' }) + @($phxRows)
$multiFwPin = [ordered]@{
    delivery = 'driver-store-v1'; commit = ('a' * 40); install_dir = '%13%'
    url_templates = @('https://example.invalid/{path}?id={commit}')
    files = $unionRows
    families = [ordered]@{
        'cyan-skillfish' = [ordered]@{ inf = 'bc250kmd.inf'; cat = 'bc250kmd.cat'; files = $cyanRows }
        'phoenix'        = [ordered]@{ inf = 'bc250kmd_phoenix.inf'; cat = 'bc250kmd_phoenix.cat'; files = $phxRows }
    }
}
$infPhxGood = $infGood -replace 'DEV_13FE', 'DEV_15BF&SUBSYS_381217AA&REV_04'
$multiPkg = Join-Path $work 'compat-multi-ok'
[void](New-FakePackage -Dir $multiPkg -PhoenixInf $infPhxGood -Firmware $multiFwPin)
$cyanFwDir = Join-Path $work 'fw-multi-cyan'
$phxFwDir = Join-Path $work 'fw-multi-phx'
$unionFwDir = Join-Path $work 'fw-multi-union'
foreach ($n in $cyanNames) { Write-Text (Join-Path $cyanFwDir $n) "blob-$n"; Write-Text (Join-Path $unionFwDir $n) "blob-$n" }
foreach ($n in $phxNames) { Write-Text (Join-Path $phxFwDir $n) "blob-$n"; Write-Text (Join-Path $unionFwDir $n) "blob-$n" }
foreach ($fd in $cyanFwDir, $phxFwDir, $unionFwDir) { Write-Text (Join-Path $fd 'LICENSE.amdgpu') 'licence-multi' }
Check (Test-CompatibilityRecord -PackageRoot $multiPkg).ok '2-INF compatibility record verifies without -FirmwareDir'
Check (Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $cyanFwDir -FamilyId 'cyan-skillfish').ok '2-INF compatibility: Cyan folder verifies with -FamilyId cyan-skillfish'
Check (Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $phxFwDir -FamilyId 'phoenix').ok '2-INF compatibility: Phoenix folder verifies with -FamilyId phoenix'
Check (Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $unionFwDir -FamilyId 'phoenix').ok '2-INF compatibility: union folder verifies with -FamilyId phoenix'
$cv = Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $cyanFwDir -FamilyId 'phoenix'
Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.firmware-incomplete')) '2-INF compatibility: Cyan-only folder refused for -FamilyId phoenix'
$cv = Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $phxFwDir -FamilyId 'cyan-skillfish'
Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.firmware-incomplete')) '2-INF compatibility: Phoenix-only folder refused for -FamilyId cyan-skillfish'
$cv = Test-CompatibilityRecord -PackageRoot $multiPkg -FirmwareDir $cyanFwDir -FamilyId 'unknown-gpu'
Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.firmware-incomplete')) '2-INF compatibility: unknown -FamilyId refused'
foreach ($mc in @(
        @{ name = 'missing firmware.families in record'; edit = { param($r) $r.firmware.Remove('families') } }
        @{ name = 'mismatched family inf'; edit = { param($r) $r.firmware.families['phoenix'].inf = 'other.inf' } }
        @{ name = 'mismatched family cat'; edit = { param($r) $r.firmware.families['phoenix'].cat = 'other.cat' } }
        @{ name = 'mismatched family file hash'; edit = { param($r) $r.firmware.families['phoenix'].files[0].sha256 = ('0' * 64) } })) {
    $md = Join-Path $work ('compat-multi-' + ($mc.name -replace '[^a-z0-9]+', '-'))
    [void](New-FakePackage -Dir $md -PhoenixInf $infPhxGood -Firmware $multiFwPin -EditRecord $mc.edit)
    $cv = Test-CompatibilityRecord -PackageRoot $md
    Check ((-not $cv.ok) -and (@($cv.reasons) -contains 'compat.firmware')) "2-INF compatibility ($($mc.name)): refused ($(@($cv.reasons) -join ', '))"
}

'[G-STAGE] pending restarts: a phase advances only with positive evidence of a new boot (R1, Get-PendingRestart)'
foreach ($ph in 'testsigning-pending', 'driver-pending-restart', 'installed') {
    $st = [pscustomobject]@{ schema = 1; phase = $ph; restart_boot_id = 41 }
    $noSaved = [pscustomobject]@{ schema = 1; phase = $ph }
    Check ((Get-PendingRestart $st ([ordered]@{ boot_id = 41 })) -eq 'same-boot') "${ph}: the same boot keeps it pending"
    Check ((Get-PendingRestart $noSaved ([ordered]@{ boot_id = 42 })) -eq 'saved-unknown') "${ph}: no saved boot keeps it pending"
    Check ((Get-PendingRestart $st ([ordered]@{ boot_id = $null })) -eq 'current-unknown') "${ph}: an unreadable current BootId keeps it pending"
    Check ($null -eq (Get-PendingRestart $st ([ordered]@{ boot_id = 42 }))) "${ph}: another boot lets it advance"
}
Check ($null -eq (Get-PendingRestart ([pscustomobject]@{ phase = 'verified'; restart_boot_id = 41 }) ([ordered]@{ boot_id = 41 }))) 'a phase that waits for nothing is never pending'

'[BD-359] the end of a verification: a person''s run records its verdict; the continuation at a logon writes no failed phase'
foreach ($c in @(
        @{ n = 'person (verify.cmd), pass'; f = 0; k = $false; a = 1; s = $true; repeat = $false; phase = 'verified'; txn = 'verified' }
        @{ n = 'person (verify.cmd), failure: unchanged, verify-failed to the phase and the transaction'; f = 2; k = $false; a = 1; s = $true; repeat = $false; phase = 'verify-failed'; txn = 'verify-failed' }
        @{ n = 'person, failure while start-confirm still runs: unchanged too'; f = 2; k = $false; a = 1; s = $false; repeat = $false; phase = 'verify-failed'; txn = 'verify-failed' }
        @{ n = 'continuation, pass at the first attempt'; f = 0; k = $true; a = 1; s = $true; repeat = $false; phase = 'verified'; txn = 'verified' }
        @{ n = 'continuation, failure at the first attempt: once more, nothing recorded'; f = 1; k = $true; a = 1; s = $true; repeat = $true; phase = $null; txn = '' }
        @{ n = 'continuation, first fail then pass'; f = 0; k = $true; a = 2; s = $true; repeat = $false; phase = 'verified'; txn = 'verified' }
        @{ n = 'continuation, fail twice, start-confirm of this boot ended: phase kept, the transaction counts the failure'; f = 3; k = $true; a = 2; s = $true; repeat = $false; phase = $null; txn = 'verify-failed' }
        @{ n = 'continuation, fail twice, start-confirm still running: phase kept, no observation'; f = 3; k = $true; a = 2; s = $false; repeat = $false; phase = $null; txn = '' })) {
    $o = Get-VerifyOutcome -Failed $c.f -LogonContinuation $c.k -Attempt $c.a -Settled $c.s
    Check (($o.repeat -eq $c.repeat) -and ($o.phase -eq $c.phase) -and ([string]$o.transaction -eq $c.txn)) "$($c.n): repeat $($o.repeat), phase '$($o.phase)', transaction '$($o.transaction)'"
}
# Over every case of the continuation: no failed phase, never a pass for a failure (to the phase or to the
# transaction), and verify-failed to the transaction only from a final, settled attempt.
$never = @(foreach ($f in 0..3) { foreach ($a in 1..3) { foreach ($s in $true, $false) {
    $o = Get-VerifyOutcome -Failed $f -LogonContinuation $true -Attempt $a -Settled $s
    if ($o.phase -eq 'verify-failed' -or ($f -gt 0 -and ($o.phase -eq 'verified' -or $o.transaction -eq 'verified')) -or
        ($o.transaction -eq 'verify-failed' -and ($a -lt 2 -or -not $s))) { "$f/$a/$s" } } } })
Check ($never.Count -eq 0) "continuation: no case writes a failed phase, a pass for a failure, or an unsettled or provisional failure ($($never -join ', '))"
# The phase it keeps is one that every reader already handles: install.cmd and verify.cmd verify again.
Check ((Get-InstallAction -State ([pscustomobject]@{ phase = 'installed' }) -PackageVersion '1.0' -InstalledVersion '1.0' -Repair $false).action -eq 'verify') 'the kept phase installed: a later install.cmd of the same version verifies again'
# The wiring in install.ps1: the parameter, the decision feeds the phase and the transaction, the legacy guard.
$isrc = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
Check ($isrc -match '\[switch\]\$LogonContinuation,') 'install.ps1 has the -LogonContinuation switch'
# A parameter is a script variable: $script:Continuation (the RunOnce record of Set-ResumeAtLogon) once took the
# first name of this switch, and every run that armed RunOnce stopped on the type of the switch.
Check (-not ($isrc -match '\$script:LogonContinuation\b')) 'no script variable shares the name of the switch'
Check ($isrc -match 'Get-VerifyOutcome -Failed \$bad\.Count -LogonContinuation \(\[bool\]\$LogonContinuation\) -Attempt \$attempt -Settled \(\[bool\]\$script:VerifyStartConfirmSettled\)') 'the verification asks Get-VerifyOutcome with its failed count, the switch, the attempt and the start-confirm state'
Check ($isrc -match 'else \{ \$script:VerifyStartConfirmSettled = \[bool\]\(\$runAnswer\.ran -and -not \$running\) \}') 'settled only when the start-confirm run of this boot has ended'
# A deadline that cuts the repeat: no second attempt, so no verdict for the transaction even when start-confirm had
# ended; the first attempt's report is written again as the final one, and the phase rule stays.
$cut = [regex]::Match($isrc, '(?s)if \(Test-DeadlinePassed\) \{\s*#.*?break\s*\}').Value
Check (($cut -match 'Get-VerifyOutcome -Failed \$bad\.Count -LogonContinuation \$true -Attempt 2 -Settled \$false') -and
    ($cut -match '\$script:VerifyProvisional = \$false\s+Write-VerifyReport \$r')) 'deadline cut: Settled false and the final report written again'
$o = Get-VerifyOutcome -Failed 2 -LogonContinuation $true -Attempt 2 -Settled $false
Check (($null -eq $o.phase) -and ([string]$o.transaction -eq '') -and -not $o.repeat) "deadline cut with start-confirm ended: phase kept, no observation (phase '$($o.phase)', transaction '$($o.transaction)')"
Check ($isrc -match 'if \(-not \$DryRun -and \$outcome\.phase\) \{ Save-Phase \$outcome\.phase \}') 'the phase comes from the decision, and none is written when it says keep'
Check ($isrc -match '-Verify \$outcome\.transaction') 'the update transaction gets the observation of the final decision only (after the attempts)'
Check (-not ($isrc -match "Save-Phase \`$\(if \(\`$bad\.Count\) \{ 'verify-failed' \}")) 'no direct write of verify-failed from the failed count is left'
Check ($isrc -match 'Get-ContinuationCommand -Kind \$Kind .* -LegacyInstallRoot \$legacyRollback') 'RunOnce verify after a legacy rollback has no -LogonContinuation'
Check ($isrc -match "\`$\(if \(\`$final\) \{ 'verify-' \} else \{ 'attempt-' \}\)") 'a provisional report is attempt-*.json, which the driver card and the support file (verify-*.json) do not read'
# Marker leak: the switch belongs to one process. Only the two RunOnce builders write it, nothing stores it, and a
# verification that a person starts cannot get it.
Check ($script:InstallSwitches -notcontains 'LogonContinuation') 'the saved install switches do not include -LogonContinuation'
$inLeak = Get-InstallInputs @{ LogonContinuation = [Management.Automation.SwitchParameter]$true; Verify = [Management.Automation.SwitchParameter]$true } ([pscustomobject]@{ phase = 'driver-pending-restart'; package_version = '1.0' }) '1.0'
Check (-not (@($inLeak.switches) -match 'Continuation')) "the install inputs that a resumed run reads back do not carry it ($(@($inLeak.switches) -join ' '))"
$writers = @(Get-ChildItem -LiteralPath $Installer -Filter *.ps1 | Where-Object { [IO.File]::ReadAllText($_.FullName) -match "'-LogonContinuation'" } | ForEach-Object Name)
Check (($writers -join ',') -eq 'common.ps1') "the only installer script that writes the switch is common.ps1 (Get-ContinuationCommand): $($writers -join ', ')"
$verifyCmd = Join-Path (Split-Path $Installer) 'verify.cmd'
if (-not (Test-Path -LiteralPath $verifyCmd)) { $verifyCmd = Join-Path $Installer 'verify.cmd' }
Check ((Test-Path -LiteralPath $verifyCmd) -and -not ([IO.File]::ReadAllText($verifyCmd) -match 'Continuation')) "verify.cmd starts a person's verification without the switch ($verifyCmd)"

'[K3] a native program under a deadline: the budget covers the program, not only the waiting after it'
# Audit finding K3. Restart-GpuAudioDevice promised one budget for pnputil and the status polling, but the
# pnputil call itself was an ordinary blocking pipeline with no timeout, so a stuck PnP restart could hold the
# install for ever. The fake child below never answers inside its budget. It is a child of this test and the
# test stops it afterwards; the installer deliberately does not stop pnputil, because a kernel PnP transition
# cannot be taken back by killing the program that asked for it.
$fakeDir = Join-Path $work 'k3'
[void][IO.Directory]::CreateDirectory($fakeDir)
$fakeSlow = Join-Path $fakeDir 'fake-pnputil.cmd'
Write-Text $fakeSlow "@echo off`r`necho fake pnputil %*`r`nping -n 21 127.0.0.1 >nul`r`n"
$fakeFast = Join-Path $fakeDir 'fake-fast.cmd'
Write-Text $fakeFast "@echo off`r`necho fake fast %*`r`nexit /b 0`r`n"
$fast = Invoke-NativeBounded -File $fakeFast -Arguments @('/restart-device', 'PCI\x') -TimeoutSeconds 30
Check (($fast.code -eq 0) -and (-not $fast.timed_out) -and ($fast.text -match 'fake fast /restart-device')) "a program that answers: exit $($fast.code), timed_out $($fast.timed_out), text '$($fast.text)'"
$clockNew = [Diagnostics.Stopwatch]::StartNew()
$slow = Invoke-NativeBounded -File $fakeSlow -Arguments @('/restart-device', 'PCI\x') -TimeoutSeconds 2
$newSeconds = $clockNew.Elapsed.TotalSeconds
Check ($slow.timed_out -and ($null -eq $slow.code) -and ($slow.id -gt 0)) "a program that does not answer: timed_out $($slow.timed_out), code '$($slow.code)', process $($slow.id)"
Check ($newSeconds -lt 10) "the deadline of 2 s returned after $([Math]::Round($newSeconds, 1)) s"
Check ($slow.text -match 'fake pnputil /restart-device') "the output up to the deadline comes back ('$($slow.text)')"
Stop-Process -Id $slow.id -Force -ErrorAction SilentlyContinue
# The whole function, with the fake in place of pnputil and no real device to ask about: the timeout is its own
# answer, ok is false, and the saved MSI value is nobody's business here (the caller writes it before this call).
$savedPnpUtil = $script:PnpUtilPath
function Get-PnpDevice { param([string]$InstanceId, [switch]$ErrorAction) return $null }
try {
    $script:PnpUtilPath = $fakeSlow
    $clockFn = [Diagnostics.Stopwatch]::StartNew()
    $r3 = Restart-GpuAudioDevice -InstanceId 'PCI\VEN_1002&DEV_13FF&SUBSYS_00000000&REV_00\4&0&1' -TimeoutSeconds 2
    $fnSeconds = $clockFn.Elapsed.TotalSeconds
} finally { $script:PnpUtilPath = $savedPnpUtil }
Check ($r3.timed_out -and (-not $r3.ok) -and ($null -eq $r3.status)) "Restart-GpuAudioDevice on a stuck restart: timed_out $($r3.timed_out), ok $($r3.ok), status '$($r3.status)'"
Check ($fnSeconds -lt 10) "and it returned after $([Math]::Round($fnSeconds, 1)) s, inside its 2 s budget plus the start-up of the fake"
Stop-Process -Id $r3.id -Force -ErrorAction SilentlyContinue
# The negative control of the same section: the unbounded helper the function used before this change takes as
# long as the program does, whatever the caller's budget says.
$fakeSix = Join-Path $fakeDir 'fake-six.cmd'
Write-Text $fakeSix "@echo off`r`nping -n 7 127.0.0.1 >nul`r`n"
$clockOld = [Diagnostics.Stopwatch]::StartNew()
$null = Invoke-Native $fakeSix @('/restart-device', 'PCI\x')
$oldSeconds = $clockOld.Elapsed.TotalSeconds
Check ($oldSeconds -ge 5) "negative control: Invoke-Native (no deadline) took $([Math]::Round($oldSeconds, 1)) s for a 6 s program and observes no budget"

'[BD-125] Secure Boot from the UEFI variable (fallbacks only when the read fails); the certificate step names the store'
$sbCalls = @{ confirm = 0; registry = 0 }
function Read-Sb($Variable, $Confirm = { $true }, $Registry = { $null }) {
    $sbCalls.confirm = 0; $sbCalls.registry = 0
    return Read-SecureBootState -ReadVariable $Variable -ConfirmUefi { $sbCalls.confirm++; & $Confirm }.GetNewClosure() -ReadRegistry { $sbCalls.registry++; & $Registry }.GetNewClosure()
}
$s = Read-Sb { [pscustomobject]@{ bytes = [byte[]]@(1); error = 0; privilege_error = 0 } }
Check (($s.state -eq 'on') -and ($s.source -eq 'uefi-variable') -and ($sbCalls.confirm -eq 0)) "variable 1: $($s.state), $($s.detail)"
$s = Read-Sb { [pscustomobject]@{ bytes = [byte[]]@(0); error = 0; privilege_error = 0 } }
Check (($s.state -eq 'off') -and ($s.source -eq 'uefi-variable') -and ($sbCalls.confirm -eq 0)) "variable 0: $($s.state), $($s.detail)"
# The stock BC-250 firmware (BD-125): no variable. Confirm-SecureBootUEFI would throw and the registry key is absent.
$s = Read-Sb { [pscustomobject]@{ bytes = $null; error = 203; privilege_error = 0 } } { throw 'Variable is currently undefined: 0xC0000100' }
Check (($s.state -eq 'off') -and ($s.detail -like 'off (not built into the firmware*') -and ($s.detail -match 'Win32 error 203') -and ($sbCalls.confirm -eq 0) -and ($sbCalls.registry -eq 0)) "no variable (ERROR_ENVVAR_NOT_FOUND): $($s.state), $($s.detail)"
$s = Read-Sb { [pscustomobject]@{ bytes = $null; error = 1; privilege_error = 0 } }
Check (($s.state -eq 'legacy-bios') -and ($s.source -eq 'uefi-variable') -and ($sbCalls.confirm -eq 0)) "ERROR_INVALID_FUNCTION: $($s.state), $($s.detail)"
$s = Read-Sb { [pscustomobject]@{ bytes = $null; error = 1314; privilege_error = 1300 } } { $false }
Check (($s.state -eq 'off') -and ($s.source -eq 'confirm-securebootuefi') -and ($s.detail -match 'Win32 error 1314') -and ($s.detail -match 'Win32 error 1300')) "read refused, Confirm-SecureBootUEFI decides: $($s.detail)"
$s = Read-Sb { [pscustomobject]@{ bytes = [byte[]]@(2); error = 0; privilege_error = 0 } } { $true }
Check (($s.state -eq 'on') -and ($s.source -eq 'confirm-securebootuefi') -and ($s.detail -match 'unexpected value: 02')) "an unexpected byte goes to the fallback: $($s.detail)"
$s = Read-Sb { [pscustomobject]@{ bytes = $null; error = 5; privilege_error = 0 } } { throw (New-Object PlatformNotSupportedException) }
Check (($s.state -eq 'legacy-bios') -and ($s.source -eq 'confirm-securebootuefi')) "Confirm-SecureBootUEFI on a legacy BIOS: $($s.detail)"
$s = Read-Sb { throw 'no Add-Type' } { throw 'denied' } { 1 }
Check (($s.state -eq 'on') -and ($s.source -eq 'registry') -and ($s.detail -match 'did not run') -and ($sbCalls.registry -eq 1)) "the read could not run, Confirm-SecureBootUEFI failed, the registry decides: $($s.detail)"
# Negative control: the shape the old reader saw on the BC-250 (no variable answer, Confirm throws, no registry value)
# stays unknown and names every source; only the variable read turns it into "off".
$s = Read-Sb { [pscustomobject]@{ bytes = $null; error = 87; privilege_error = 0 } } { throw 'Variable is currently undefined: 0xC0000100' } { $null }
Check (($s.state -eq 'unknown') -and ($s.source -eq 'none') -and ($s.detail -match 'Win32 error 87') -and ($s.detail -match 'Confirm-SecureBootUEFI: ') -and ($s.detail -match 'no SecureBoot\\State')) "no source answers: $($s.state), $($s.detail)"
$live = Read-SecureBootVariable
Check (($null -ne $live.bytes) -or ($live.error -gt 0)) "the real read compiles and runs on this host: bytes $(if ($null -ne $live.bytes) { [BitConverter]::ToString([byte[]]$live.bytes) } else { 'none' }), Win32 error $($live.error), privilege error $($live.privilege_error)"
$liveSbState = (Read-SecureBootState).state
Check ($liveSbState -in 'on', 'off', 'legacy-bios', 'unknown') "Read-SecureBootState keeps its four values on this host: $liveSbState"

'[CKS] the kernel trust route: test signing, or custom kernel signers with Secure Boot on'
# The policy rows as CiTool --list-policies --json gives them (the fields of a run as SYSTEM in the test B VM,
# 2026-11-22). The CKS row is the test B policy: a signed, enforced base policy that is not a system policy.
$cks = [pscustomobject]@{ PolicyID = '8cdf6779-286e-4e64-8e1f-1f3641c9925b'; BasePolicyID = '8cdf6779-286e-4e64-8e1f-1f3641c9925b'; FriendlyName = 'BC-250 test B custom kernel signers'; IsSystemPolicy = $false; IsSignedPolicy = $true; IsEnforced = $true; IsOnDisk = $true }
$sysPolicy = [pscustomobject]@{ PolicyID = 'd2bda982-ccf6-4344-ac5b-0b44427b6816'; BasePolicyID = 'd2bda982-ccf6-4344-ac5b-0b44427b6816'; FriendlyName = 'Microsoft Windows Driver Policy'; IsSystemPolicy = $true; IsSignedPolicy = $true; IsEnforced = $true; IsOnDisk = $false }
$unsignedBase = [pscustomobject]@{ PolicyID = '11111111-1111-1111-1111-111111111111'; BasePolicyID = '11111111-1111-1111-1111-111111111111'; FriendlyName = 'unsigned base'; IsSystemPolicy = $false; IsSignedPolicy = $false; IsEnforced = $true; IsOnDisk = $true }
$auditBase = [pscustomobject]@{ PolicyID = '22222222-2222-2222-2222-222222222222'; BasePolicyID = '22222222-2222-2222-2222-222222222222'; FriendlyName = 'audit base'; IsSystemPolicy = $false; IsSignedPolicy = $true; IsEnforced = $false; IsOnDisk = $true }
$supplemental = [pscustomobject]@{ PolicyID = '33333333-3333-3333-3333-333333333333'; BasePolicyID = '8cdf6779-286e-4e64-8e1f-1f3641c9925b'; FriendlyName = 'signed supplemental'; IsSystemPolicy = $false; IsSignedPolicy = $true; IsEnforced = $true; IsOnDisk = $true }
$policyReads = @{ n = 0 }
function Read-Route([string]$Sb, $Rows) { $policyReads.n = 0; return Read-KernelTrustRoute -SecureBoot $Sb -ReadPolicies { $policyReads.n++; $Rows }.GetNewClosure() }
foreach ($sb in 'off', 'legacy-bios', 'unknown') {
    $r = Read-Route $sb @($cks)
    Check (($r.route -eq 'testsigning') -and ($policyReads.n -eq 0)) "Secure Boot ${sb}: route testsigning, the policies are not read ($($r.detail))"
}
$r = Read-Route 'on' @($sysPolicy, $cks)
Check (($r.route -eq 'custom-kernel-signers') -and ($r.policy_id -eq $cks.PolicyID) -and ($r.detail -match [regex]::Escape($cks.FriendlyName)) -and ($r.detail -match 'driver load after the install')) "Secure Boot on with a signed enforced base policy: route custom-kernel-signers ($($r.detail))"
$r = Read-Route 'on' @($sysPolicy, $unsignedBase, $auditBase, $supplemental)
Check (($r.route -eq 'none') -and ($null -eq $r.policy_id) -and ($r.detail -match '4 active')) "a system policy, an unsigned base, an audit base and a signed supplemental give no route: $($r.detail)"
$r = Read-Route 'on' @()
Check ($r.route -eq 'none') "Secure Boot on, no policy: route none ($($r.detail))"
$r = Read-KernelTrustRoute -SecureBoot 'on' -ReadPolicies { throw 'CiTool.exe is not on this Windows' }
Check (($r.route -eq 'none') -and ($r.detail -match 'could not be read') -and ($r.detail -match 'CiTool\.exe is not on this Windows')) "a policy list that cannot be read gives route none and says why: $($r.detail)"
# The CiTool output with its OperationResult: a refused list (not elevated) is an error, never an empty list.
$r = ConvertFrom-CiPolicyList -Text '{"OperationResult":-2147024891}' -ExitCode 5
Check (($null -eq $r.policies) -and ($r.error -match '0x80070005') -and ($r.error -match 'exit code 5')) "CiTool refused: $($r.error)"
$r = ConvertFrom-CiPolicyList -Text ('{"Policies":[' + ($cks | ConvertTo-Json -Compress) + '],"OperationResult":0}') -ExitCode 0
Check (($null -eq $r.error) -and (@($r.policies).Count -eq 1) -and ($r.policies[0].FriendlyName -eq $cks.FriendlyName)) 'CiTool list: one policy row read back'
$r = ConvertFrom-CiPolicyList -Text ("CiTool output`r`n{`r`n  `"Policies`": [" + ($cks | ConvertTo-Json -Compress) + "],`r`n  `"OperationResult`": 0`r`n}`r`n") -ExitCode 0
Check (($null -eq $r.error) -and (@($r.policies).Count -eq 1)) 'CiTool list after another line and across lines: read (the parser of the Smart App Control refresh)'
$r = ConvertFrom-CiPolicyList -Text 'not json' -ExitCode 0
Check (($null -eq $r.policies) -and ($r.error -match 'not JSON')) "CiTool text that is not JSON: $($r.error)"
# The start state on that route: problem code 52 (CM_PROB_UNSIGNED_DRIVER) names the policy and existing-Windows reset requirement, not test signing.
$s52 = Get-VerifyStartState -ProblemCode 52 -Status 'Error' -KernelTrust 'custom-kernel-signers'
Check ((-not $s52.started) -and ($s52.reason -match 'problem code 52') -and ($s52.reason -match 'does not name the driver certificate') -and ($s52.reason -match 'Reset this PC') -and ($s52.reason -match 'Test Mode')) "code 52 on the custom kernel signers route: $($s52.reason)"
$s52t = Get-VerifyStartState -ProblemCode 52 -Status 'Error' -KernelTrust 'testsigning'
Check ((-not $s52t.started) -and ($s52t.reason -notmatch 'Code Integrity policy')) "negative control, code 52 on the test signing route: no policy text ($($s52t.reason))"
$installText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
Check ($installText -match 'Invoke-Verify -PreSettings') 'install.ps1: driver-not-started pre-settings verify passes -PreSettings'
Check ($installText -notmatch "function Invoke-Verify \{\r?\n\s+Write-Step 'Verify'") 'install.ps1: Invoke-Verify does not print a duplicate Verify stage header after Enter-Stage'
Check ($installText -match '\$script:KernelTrust = Read-KernelTrustRoute -SecureBoot \$sb') 'install.ps1: the preflight reads the route from the Secure Boot state it read'
Check ($installText -match "'secureboot\.kernel-signers'") 'install.ps1: Secure Boot on with a policy is its own check id'
Check ($installText -match "'testsigning\.not-needed'") 'install.ps1: the test signing line says that test mode is not needed on that route'
Check ($installText -match "Set-StateValue \`$state 'kernel_trust_route'") 'install.ps1: phase 1 keeps the route in the state'
Check ($installText -match "if \(\`$script:KernelTrust\.route -eq 'custom-kernel-signers' -and -not \`$revertedPendingEfiStage\) \{[^\n]*\n[^\n]*no test signing") 'install.ps1: phase 1 goes to phase 2 without test signing on that route'
Check ($installText -match '-KernelTrust \(\[string\]\$state\.kernel_trust_route\)') 'install.ps1: verify gives the saved route to the start state'

$cerPath = 'C:\pkg dir\payload\cert\amdgpu-wddm-release.cer'
$denied = New-Object UnauthorizedAccessException 'Access is denied.'
$e1 = New-CertificateStoreError -Store 'Root' -Certificate $cerPath -Exception $denied -Remaining @('TrustedPublisher')
Check (($e1 -is [Runtime.InteropServices.COMException]) -and ($e1.HResult -eq $denied.HResult) -and ('0x{0:X8}' -f $e1.HResult) -eq '0x80070005') "the error keeps the HRESULT: $('0x{0:X8}' -f $e1.HResult)"
Check (($e1.Message -match [regex]::Escape('LocalMachine\Root, HRESULT 0x80070005 (E_ACCESSDENIED)')) -and ($e1.Message -notmatch 'already has it') -and ($e1.Message -match 'antivirus') -and ($e1.Message -match 'continues from here') -and ($e1.Message.Contains("certutil -addstore -f Root `"$cerPath`" and then certutil -addstore -f TrustedPublisher `"$cerPath`"")) -and ($e1.Message -match 'Windows said: Access is denied\.')) "Root refused: $($e1.Message)"
$e2 = New-CertificateStoreError -Store 'TrustedPublisher' -Certificate $cerPath -Exception $denied -Done @('Root')
Check (($e2.Message -match [regex]::Escape('LocalMachine\TrustedPublisher, HRESULT 0x80070005')) -and ($e2.Message -match [regex]::Escape('LocalMachine\Root already has it')) -and ($e2.Message.Contains("certutil -addstore -f TrustedPublisher `"$cerPath`".")) -and ($e2.Message -notmatch 'addstore -f Root')) "TrustedPublisher refused after Root: $($e2.Message)"
$e3 = New-CertificateStoreError -Store 'Root' -Certificate $cerPath -Exception (New-Object IO.IOException 'busy', -2147024864)
Check (($e3.Message -match 'HRESULT 0x80070020\.') -and ($e3.HResult -eq -2147024864)) "another HRESULT keeps its number without a name: $('0x{0:X8}' -f $e3.HResult)"
# Add-CertificateToStore (BD-125 part two): Import-Certificate, then certutil, and the store decides.
$thumb = 'F' * 40
$cuCalls = New-Object Collections.ArrayList
$refuse = { param($File, $Name) throw (New-Object UnauthorizedAccessException 'Access is denied.') }
$cuOk = { param($File, $Name) [void]$cuCalls.Add("$Name|$File"); @{ text = 'translated text'; code = 0; timed_out = $false } }
$a = Add-CertificateToStore -Store 'Root' -Certificate $cerPath -Thumbprint $thumb -Import { param($File, $Name) } -CertUtil $cuOk -Present { $false }
Check (($a.ok) -and ($a.via -eq 'Import-Certificate') -and ($cuCalls.Count -eq 0) -and ($null -eq $a.exception)) "Import-Certificate adds it: certutil is not run ($($a.detail))"
$a = Add-CertificateToStore -Store 'TrustedPublisher' -Certificate $cerPath -Thumbprint $thumb -Import $refuse -CertUtil $cuOk -Present { param($Name, $T) ($Name -eq 'TrustedPublisher') -and ($T -eq $thumb) }
Check (($a.ok) -and ($a.via -eq 'certutil') -and ($cuCalls.Count -eq 1) -and ($cuCalls[0] -eq "TrustedPublisher|$cerPath") -and ($a.detail -match 'HRESULT 0x80070005') -and ($a.detail -match 'exit code 0') -and ($a.exception -is [UnauthorizedAccessException])) "refused, certutil adds it to the same store: $($a.detail)"
$a = Add-CertificateToStore -Store 'TrustedPublisher' -Certificate $cerPath -Thumbprint $thumb -Import $refuse -CertUtil $cuOk -Present { $false }
Check ((-not $a.ok) -and ($a.via -eq 'none') -and ($a.detail -match 'certutil did not add it \(certutil exit code 0\)')) "certutil exit code 0 but the store lacks the thumbprint: not added ($($a.detail))"
$a = Add-CertificateToStore -Store 'Root' -Certificate $cerPath -Thumbprint $thumb -Import $refuse -CertUtil { throw 'no certutil' } -Present { $false }
Check ((-not $a.ok) -and ($a.detail -match 'certutil did not run: no certutil')) "certutil cannot run: not added ($($a.detail))"
$a = Add-CertificateToStore -Store 'Root' -Certificate $cerPath -Thumbprint $thumb -Import $refuse -CertUtil { @{ text = ''; code = $null; timed_out = $true } } -Present { throw 'store locked' }
Check ((-not $a.ok) -and ($a.detail -match 'did not finish in 60 s') -and ($a.detail -match 'could not be read: store locked')) "certutil times out and the store cannot be read: not added ($($a.detail))"

# The step itself, as install.ps1 ships it, with stand-ins for the three actions of Add-CertificateToStore.
$installText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$step = [regex]::Match($installText, '(?s)Invoke-Change "add the release test certificate .*?\n\} \| Out-Null')
Check $step.Success 'install.ps1 has the certificate step'
$realAdd = ${function:Add-CertificateToStore}
$script:held = New-Object Collections.ArrayList
function Run-CertStep([string[]]$ImportRefuses, [string[]]$CertUtilAdds) {
    $held = $script:held   # one list for the closures below: $script: inside a closure is the closure's own module
    $held.Clear()
    $script:stubImport = { param($File, $Name) if ($ImportRefuses -contains $Name) { throw (New-Object UnauthorizedAccessException 'Access is denied.') }; [void]$held.Add($Name) }.GetNewClosure()
    $script:stubCertUtil = { param($File, $Name) if ($CertUtilAdds -contains $Name) { [void]$held.Add($Name) }; @{ text = ''; code = 0; timed_out = $false } }.GetNewClosure()
    $script:stubPresent = { param($Name, $T) $held -contains $Name }.GetNewClosure()
    $warnings = New-Object Collections.ArrayList
    Set-Item Function:\Write-Warn2 { param([string]$Text) [void]$warnings.Add($Text) }.GetNewClosure()
    $cer = $cerPath
    $cert = [pscustomobject]@{ Thumbprint = $thumb }
    $script:DryRunMode = $false; $script:OnFirstChange = $null; $script:OnMutation = $null; $script:OnChange = $null
    $stepError = $null
    try { & ([scriptblock]::Create($step.Value)) 6>$null } catch { $stepError = $_.Exception }
    $script:Mutated = $false
    return [pscustomobject]@{ held = @($held); error = $stepError; warnings = @($warnings) }
}
$realWarn = ${function:Write-Warn2}
Set-Item Function:\Add-CertificateToStore { param($Store, $Certificate, $Thumbprint)
    & $realAdd -Store $Store -Certificate $Certificate -Thumbprint $Thumbprint -Import $script:stubImport -CertUtil $script:stubCertUtil -Present $script:stubPresent }
$r = Run-CertStep -ImportRefuses @('TrustedPublisher') -CertUtilAdds @('TrustedPublisher')
Check (($null -eq $r.error) -and (($r.held -join ',') -eq 'Root,TrustedPublisher') -and ($r.warnings.Count -eq 0)) "TrustedPublisher refuses Import-Certificate, certutil adds it: both stores, no warning ($(($r.held) -join ','))"
$r = Run-CertStep -ImportRefuses @('TrustedPublisher') -CertUtilAdds @()
Check (($null -eq $r.error) -and (($r.held -join ',') -eq 'Root') -and ($r.warnings.Count -eq 1) -and ($r.warnings[0] -match 'LocalMachine\\TrustedPublisher: Import-Certificate was refused \(HRESULT 0x80070005\)') -and ($r.warnings[0] -match 'The install goes on')) "TrustedPublisher refuses both ways after Root: a warning, the install goes on: $($r.warnings -join ' | ')"
$r = Run-CertStep -ImportRefuses @('Root', 'TrustedPublisher') -CertUtilAdds @()
Check (($r.error -is [Runtime.InteropServices.COMException]) -and ($r.held.Count -eq 0) -and ($r.error.Message -match [regex]::Escape('LocalMachine\Root, HRESULT 0x80070005')) -and ($r.error.Message.Contains("certutil -addstore -f Root `"$cerPath`" and then certutil -addstore -f TrustedPublisher `"$cerPath`""))) "Root refuses both ways: the step stops with the hand commands: $(if ($r.error) { $r.error.Message } else { 'no error' })"
$r = Run-CertStep -ImportRefuses @('Root') -CertUtilAdds @('Root')
Check (($null -eq $r.error) -and (($r.held -join ',') -eq 'Root,TrustedPublisher')) "Root refuses Import-Certificate, certutil adds it, TrustedPublisher imports: both stores ($(($r.held) -join ','))"
Set-Item Function:\Add-CertificateToStore $realAdd
Set-Item Function:\Write-Warn2 $realWarn

'Smart App Control from CI\Policy VerifiedAndReputablePolicyState (a missing value is no Smart App Control)'
$s = Read-SmartAppControlState -ReadRegistry { 1 }
Check (($s.state -eq 'on') -and ($s.detail -match '= 1\)')) "value 1: $($s.state), $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { 2 }
Check (($s.state -eq 'evaluation') -and ($s.detail -match '= 2\)')) "value 2: $($s.state), $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { 0 }
Check (($s.state -eq 'off') -and ($s.detail -match '= 0\)')) "value 0: $($s.state), $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { $null }
Check (($s.state -eq 'off') -and ($s.detail -match 'no Smart App Control')) "no value: $($s.state), $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { 7 }
Check (($s.state -eq 'unknown') -and ($s.detail -match 'unexpected value: 7')) "an unexpected number is unknown, never off: $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { 'On' }
Check (($s.state -eq 'unknown') -and ($s.detail -match 'a number expected')) "a text value is unknown, never read as words: $($s.detail)"
$s = Read-SmartAppControlState -ReadRegistry { throw (New-Object Security.SecurityException 'denied') }
Check (($s.state -eq 'unknown') -and ($s.detail -match 'SecurityException')) "a refused read is unknown: $($s.detail)"
# The dry-run stand-in, and its negative control: outside a dry run the variable changes nothing.
$savedDry = $script:DryRunMode
try {
    $env:AMDGPU_WDDM_TEST_SAC = 'on'
    $script:DryRunMode = $true
    $s = Read-SmartAppControlState -ReadRegistry { 0 }
    Check ($s.state -eq 'on') "dry run, AMDGPU_WDDM_TEST_SAC=on: $($s.state)"
    $env:AMDGPU_WDDM_TEST_SAC = 'missing'
    Check ((Read-SmartAppControlState -ReadRegistry { 1 }).state -eq 'off') 'dry run, AMDGPU_WDDM_TEST_SAC=missing: off'
    $env:AMDGPU_WDDM_TEST_SAC = 'on'
    $script:DryRunMode = $false
    Check ((Read-SmartAppControlState -ReadRegistry { 0 }).state -eq 'off') 'negative control: not a dry run, AMDGPU_WDDM_TEST_SAC=on is ignored'
} finally { $script:DryRunMode = $savedDry; Remove-Item Env:\AMDGPU_WDDM_TEST_SAC -ErrorAction SilentlyContinue }
$live = Read-SmartAppControlState
Check ($live.state -in 'on', 'evaluation', 'off', 'unknown') "the real read runs on this host: $($live.state), $($live.detail)"
# The preflight lines: on and evaluation are information, not a refusal or a warning, because the
# run turns Smart App Control off; the line says so in the words of the plan. An unread state stays a warning.
$pre = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$com = [IO.File]::ReadAllText((Join-Path $Installer 'common.ps1'))
Check ($pre -match "Add-Check 'Smart App Control' 'ok' [^\r\n]*the installer turns it off before its first program runs\. \`$\(\`$script:SacTurnOffText\)`" 'smartappcontrol\.on'") 'install.ps1: on is information that the run turns it off'
Check ($pre -match "Add-Check 'Smart App Control' 'ok' [^\r\n]*so Windows cannot turn it on later\. \`$\(\`$script:SacTurnOffText\)`" 'smartappcontrol\.evaluation'") 'install.ps1: evaluation is information that the run turns it off'
Check ($pre -match "Add-Check 'Smart App Control' 'warn' [^\r\n]*'smartappcontrol\.unknown'") 'install.ps1: an unread state keeps its warning'
Check ($pre -notmatch "Add-Check 'Smart App Control' 'fail'") 'install.ps1: the preflight no longer refuses on Smart App Control'
Check ($com -match [regex]::Escape("`$script:SacTurnOffText = 'Smart App Control will be turned off. Windows can turn it back on only by a reset of the system.'")) 'common.ps1: the one text of the change is the owner''s sentence'
Check ($com -match "\`$script:SacSteps = '(?:[^']|'')*Smart App Control settings, select Off, then `"Yes, I''m sure`", then Yes in the administrator prompt \(see INSTALL\.md, section Smart App Control and SmartScreen\)'") 'common.ps1: the steps by hand name the settings page, the confirmation, the administrator prompt and the INSTALL.md section'
# The order in the run: the turn-off comes after the plan exit and before the first program of ours (the state worker
# of phase 2, the INF staging), and its failure refuses with smartappcontrol.not-off.
$iPlan = $pre.IndexOf("Exit-Engine -Code 0 -Outcome 'planned'")
$iOff = $pre.IndexOf("if (`$action.action -in @('install', 'upgrade', 'repair', 'resume')) { Invoke-SmartAppControlOff }")
$iPhase1 = $pre.IndexOf("Enter-Stage 'test-signing'")
$iWorker = [Math]::Min($pre.IndexOf("'payload\tools\amdgpu-state-installer.exe'"), $pre.IndexOf("'tools\amdgpu-state-installer.exe'"))
$iStage = $pre.IndexOf("would: DiInstallDriverW")
if ($iStage -lt 0) { $iStage = $pre.IndexOf("Enter-Stage 'driver'") }
Check (($iPlan -gt 0) -and ($iOff -gt $iPlan) -and ($iOff -lt $iPhase1) -and ($iOff -lt $iWorker) -and ($iOff -lt $iStage)) "install.ps1: the turn-off runs after the plan and before phase 1, the state worker and the driver stage (plan $iPlan, off $iOff, phase 1 $iPhase1, worker $iWorker, driver $iStage)"
Check ($pre -match "(?s)function Invoke-SmartAppControlOff \{.*?\`$script:EngineFailedChecks = @\('smartappcontrol\.not-off'\)\s+Exit-Engine -Code 2 -Outcome 'refused' -MessageId 'result\.preflight-refused'") 'install.ps1: a change that does not hold refuses with smartappcontrol.not-off'
$un = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
$uOff = $un.IndexOf('Disable-SmartAppControl')
$uWorker = $un.IndexOf("'tools\amdgpu-state-installer.exe'")
Check (($uOff -gt 0) -and ($uWorker -gt $uOff)) "uninstall.ps1: the turn-off comes before the state worker (off $uOff, worker $uWorker)"

'Smart App Control off: the write, CiTool --refresh --json and the read-back must all hold (Disable-SmartAppControl)'
$wrote = 0
$okCi = { @{ code = 0; text = "{`"OperationResult`":0}"; timed_out = $false } }
$o = Disable-SmartAppControl -WriteRegistry { $script:wrote++ } -RunCiTool $okCi -ReadRegistry { 0 }
Check ($o.ok -and $o.written -and ($o.citool_result -eq 0) -and ($o.after -eq 0) -and ($wrote -eq 1) -and ($o.detail -match 'VerifiedAndReputablePolicyState = 0 \(DWORD\) written; CiTool\.exe --refresh --json: exit 0, OperationResult 0 .*; read back: 0')) "held: $($o.detail)"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool $okCi -ReadRegistry { 1 }
Check ((-not $o.ok) -and ($o.detail -match 'read back: 1')) "the value reads back 1: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool $okCi -ReadRegistry { $null }
Check ((-not $o.ok) -and ($o.detail -match 'read back: no value')) "no value after the write: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool $okCi -ReadRegistry { '0' }
Check (-not $o.ok) "a text '0' is not the DWORD 0: not held"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { @{ code = 1; text = "{`"OperationResult`":0}"; timed_out = $false } } -ReadRegistry { 0 }
Check ((-not $o.ok) -and ($o.detail -match 'exit 1')) "CiTool exit 1: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { @{ code = 0; text = "{`"OperationResult`":-2147024891}"; timed_out = $false } } -ReadRegistry { 0 }
Check ((-not $o.ok) -and ($o.detail -match 'OperationResult -2147024891')) "CiTool OperationResult not 0: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { @{ code = 0; text = 'The operation completed successfully.'; timed_out = $false } } -ReadRegistry { 0 }
Check ((-not $o.ok) -and ($o.detail -match 'OperationResult not found')) "CiTool without JSON: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { @{ code = $null; text = ''; timed_out = $true } } -ReadRegistry { 0 }
Check ((-not $o.ok) -and ($o.detail -match 'no answer within its time bound')) "CiTool without an answer: not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { throw 'CiTool.exe not found' } -ReadRegistry { 0 }
Check ((-not $o.ok) -and ($o.detail -match 'did not run: CiTool\.exe not found')) "CiTool missing: not held ($($o.detail))"
$ran = 0
$o = Disable-SmartAppControl -WriteRegistry { throw (New-Object UnauthorizedAccessException 'denied') } -RunCiTool { $script:ran++; @{ code = 0; text = "{`"OperationResult`":0}" } } -ReadRegistry { 1 }
Check ((-not $o.ok) -and (-not $o.written) -and ($ran -eq 0) -and ($o.detail -match 'UnauthorizedAccessException') -and ($o.detail -match 'read back: 1')) "a refused write: no refresh, the value read back, not held ($($o.detail))"
$o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool { @{ code = 0; text = "CiTool output`n{`n  `"OperationResult`": 0`n}"; timed_out = $false } } -ReadRegistry { 0 }
Check $o.ok "JSON after other lines and across lines is read: $($o.detail)"
# The dry-run stand-ins, and their negative control: a dry run without the variable never reaches the real actions
# here (the caller prints the step only), and the variable outside a dry run changes nothing.
$savedDry = $script:DryRunMode
try {
    $script:DryRunMode = $true
    $env:AMDGPU_WDDM_TEST_SAC = 'on'
    $o = Disable-SmartAppControl -WriteRegistry { throw 'the real write ran' } -RunCiTool { throw 'the real refresh ran' } -ReadRegistry { 1 }
    Check $o.ok "dry run, AMDGPU_WDDM_TEST_SAC=on: the stand-ins hold ($($o.detail))"
    $env:AMDGPU_WDDM_TEST_SAC = 'change-not-held'
    Check ((Read-SmartAppControlState -ReadRegistry { 0 }).state -eq 'on') 'dry run, AMDGPU_WDDM_TEST_SAC=change-not-held: the preflight reads on'
    $o = Disable-SmartAppControl -WriteRegistry { throw 'the real write ran' } -RunCiTool { throw 'the real refresh ran' } -ReadRegistry { 0 }
    Check ((-not $o.ok) -and ($o.detail -match 'read back: 1')) "dry run, change-not-held: the value reads back 1 ($($o.detail))"
    $script:DryRunMode = $false
    $o = Disable-SmartAppControl -WriteRegistry { } -RunCiTool $okCi -ReadRegistry { 0 }
    Check $o.ok 'negative control: not a dry run, AMDGPU_WDDM_TEST_SAC=change-not-held is ignored'
} finally { $script:DryRunMode = $savedDry; Remove-Item Env:\AMDGPU_WDDM_TEST_SAC -ErrorAction SilentlyContinue }

'[G-STAGE] child closure: the job''s own count decides, an unreadable job is unknown (R9; last: this process joins a job)'
Check (($null -eq [AmdgpuWddmEngine.Job]::Processes()) -and ([AmdgpuWddmEngine.Job]::ActiveProcesses() -eq -1)) 'no job: the listing is unknown (null), never an empty job'
$script:EngineJob = 'kill-on-close'
$c0 = Close-EngineChildren
Check (($c0.closure -eq 'unknown') -and ($null -eq $c0.left_at_exit) -and ($null -eq $c0.remaining)) "a job that cannot be read: closure unknown, no counts ($($c0 | ConvertTo-Json -Compress))"
$why = [AmdgpuWddmEngine.Job]::Enter()
Check ((-not $why) -and ([AmdgpuWddmEngine.Job]::ActiveProcesses() -eq 1) -and (@([AmdgpuWddmEngine.Job]::Processes()) -contains [int64]$PID)) "this process in its kill-on-close job, alone ($why)"
$cmd = Join-Path $env:windir 'System32\cmd.exe'
$k1 = Start-Process -FilePath $cmd -ArgumentList '/d', '/c', 'ping -n 60 127.0.0.1 >nul' -WindowStyle Hidden -PassThru
# A child that starts its grandchild only later, after the first listing of the job.
$k2 = Start-Process -FilePath $cmd -ArgumentList '/d', '/c', 'ping -n 2 127.0.0.1 >nul & ping -n 60 127.0.0.1 >nul' -WindowStyle Hidden -PassThru
Start-Sleep -Milliseconds 500
$c1 = Close-EngineChildren
Check (($c1.closure -eq 'complete') -and ($c1.remaining -eq 0) -and ($c1.left_at_exit -ge 3) -and ($c1.ended -eq $c1.left_at_exit) -and ([AmdgpuWddmEngine.Job]::ActiveProcesses() -eq 1) -and $k1.HasExited -and $k2.HasExited) "every child and grandchild ended, the job holds only this process ($($c1 | ConvertTo-Json -Compress))"
$c2 = Close-EngineChildren
Check (($c2.closure -eq 'complete') -and ($c2.left_at_exit -eq 0)) 'nothing left: complete with 0'

'[#38] the start state verify reads before it waits and before it probes the adapter'
$ok = Get-VerifyStartState -ProblemCode 0 -Status 'OK'
Check ($ok.started -and ($null -eq $ok.reason)) "problem code 0: the driver started, no reason text ($($ok | ConvertTo-Json -Compress))"
# Code 43 is what the tester's device reported in #38; the others are codes a failed start also shows.
foreach ($code in 43, 10, 28, 31, 39) {
    $bad = Get-VerifyStartState -ProblemCode $code -Status 'Error'
    Check ((-not $bad.started) -and ($bad.reason -match "problem code $code") -and ($bad.reason -match 'Windows reports it as Error')) `
        "problem code ${code}: the driver did not start, and the reason names the code and the status ($($bad.reason))"
}
$noStatus = Get-VerifyStartState -ProblemCode 43
Check ((-not $noStatus.started) -and ($noStatus.reason -match 'problem code 43') -and ($noStatus.reason -notmatch 'Windows reports')) `
    "a device status that is not known: the reason names the code alone ($($noStatus.reason))"
$okButOdd = Get-VerifyStartState -ProblemCode 0 -Status 'Unknown'
Check ($okButOdd.started) 'problem code 0 decides on its own: a status this check does not know is not a failed start'

'[#38] install.ps1 verify: a failed start skips the wait and the probes that need a started adapter'
$verify = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
Check ($verify -match '\$startState = Get-VerifyStartState -ProblemCode \(\[int\]\$dev\[0\]\.ConfigManagerErrorCode\)') 'the start state comes from the device verify already read'
Check ($verify -match '\$noWaitWhy = \$\(if \(\$startState\.started\)') 'the wait reads that one state'
Check ($verify -match 'while \(\$null -eq \$noWaitWhy\)') 'a started driver still waits for the start-confirm task of this logon'
Check ($verify -match 'the wait was skipped because \$noWaitWhy') 'and a verify line says why nothing was waited for'
# Each probe that needs a started adapter: guarded by the same state, recorded under its own name, never a failure.
foreach ($probe in 'D3D12 FL 12_1', 'Vulkan', 'GPU desktop path') {
    Check ($verify -match ("Add-Skipped '" + [regex]::Escape($probe) + "'")) "$probe is recorded as skipped when the driver did not start"
}
Check ($verify -match "function Add-Skipped") 'the skip has one writer'
Check ($verify -match "Add-Info \`$Name \('skipped: the driver did not start'") 'a skipped probe is an info line, so it is not an extra failure'
# The property the line above depends on: an info line is in the result list, so a skipped probe keeps its own name
# in the report the control application reads, with the reason. A reviewer read this the other way round, so it is
# now a check: Add-Info adds to $results before it writes anything to the console.
Check ($verify -match "(?s)function Add-Info\(\[string\]\`$Name, \[string\]\`$Detail\) \{\s*\[void\]\`$results\.Add\(") `
    'an info line, and so a skipped probe, is in the verify report under its own name'
Check (@([regex]::Matches($verify, 'if \(-not \$startState\.started\)')).Count -ge 3) 'three probes ask the state before they run'
Check ($verify -match '\(Test-Path -LiteralPath \$cli\) -and \$startState\.started') 'the driver is not asked for its interop state when it did not start'
Check ($verify -match 'Write-VerifyReport \$results') 'the report is still written on every path'

'the Microsoft Visual C++ runtime: the installer brings it'
# The decision, over readings of the three System32 files. A reading of $null means the file is not there.
function New-VcReading([string]$Version) {
    if (-not $Version) { return $null }
    $p = $Version.Split('.')
    return [pscustomobject]@{ major = [int]$p[0]; minor = [int]$p[1]; build = [int]$p[2]; revision = [int]$p[3] }
}
function New-VcReadings([string]$A, [string]$B, [string]$C) {
    return @{ 'vcruntime140.dll' = (New-VcReading $A); 'vcruntime140_1.dll' = (New-VcReading $B); 'msvcp140.dll' = (New-VcReading $C) }
}
$vcAll = Get-VcRuntimeDecision -Readings (New-VcReadings '14.44.35211.0' '14.44.35211.0' '14.44.35211.0')
Check (-not $vcAll.install -and $vcAll.missing.Count -eq 0 -and $vcAll.old.Count -eq 0 -and $vcAll.present.Count -eq 3) 'the runtime of the package itself needs no install'
$vcNewer = Get-VcRuntimeDecision -Readings (New-VcReadings '14.50.1.0' '14.50.1.0' '14.50.1.0')
Check (-not $vcNewer.install) 'a newer runtime needs no install'
$vcNone = Get-VcRuntimeDecision -Readings (New-VcReadings $null $null $null)
Check ($vcNone.install -and $vcNone.missing.Count -eq 3 -and $vcNone.detail -match 'missing in System32: vcruntime140\.dll, vcruntime140_1\.dll, msvcp140\.dll') 'no runtime at all: install, and the detail names all three files'
$vcOne = Get-VcRuntimeDecision -Readings (New-VcReadings '14.44.35211.0' $null '14.44.35211.0')
Check ($vcOne.install -and $vcOne.missing -contains 'vcruntime140_1.dll' -and $vcOne.present.Count -eq 2) 'one file missing is enough'
$vcOld = Get-VcRuntimeDecision -Readings (New-VcReadings '14.40.33810.0' '14.44.35211.0' '14.44.35211.0')
Check ($vcOld.install -and $vcOld.old.Count -eq 1 -and $vcOld.detail -match 'older than 14\.44: vcruntime140\.dll 14\.40\.33810\.0') 'a 14.40 file is too old, and the detail says so'
$vcOldMajor = Get-VcRuntimeDecision -Readings (New-VcReadings '12.0.0.0' '14.44.35211.0' '14.44.35211.0')
Check ($vcOldMajor.install -and $vcOldMajor.old.Count -eq 1) 'an older major version is too old'
$vcExact = Get-VcRuntimeDecision -Readings (New-VcReadings '14.44.0.0' '14.44.0.0' '14.44.0.0')
Check (-not $vcExact.install) '14.44 itself is enough: the minimum is the major and the minor'
# This host's own reading, through the same decision: it says what it says, and the detail names every file.
$vcHere = Get-VcRuntimeState
Check ($vcHere.detail -and ($vcHere.missing.Count + $vcHere.old.Count + $vcHere.present.Count) -eq 3) "this host's runtime reads as three files ($($vcHere.detail))"

# The file the package carries: SHA-256 first, then a Valid Microsoft signature. The signature reader is handed in,
# so every case is exercised without a signed file of our own.
$vcWork = Join-Path $work 'vcredist'
[void][IO.Directory]::CreateDirectory($vcWork)
$vcFake = Join-Path $vcWork 'vc_redist.x64.exe'
Write-Text $vcFake 'not the real installer'
$vcFakeSha = Get-Sha256 $vcFake
$msCert = [pscustomobject]@{ Subject = 'CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US' }
$valid = { param($p) [pscustomobject]@{ Status = 'Valid'; SignerCertificate = $msCert } }
$ok = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader $valid
Check ($ok.ok -and $ok.status -eq 'Valid' -and $ok.signer -match 'Microsoft Corporation') 'the right bytes with a valid Microsoft signature are accepted'
$badHash = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 ('0' * 64) -SignatureReader $valid
Check (-not $badHash.ok -and $badHash.problem -match 'SHA256 of .* is ') 'negative control: another SHA-256 is refused, and the signature is not even read'
$badSig = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader { param($p) [pscustomobject]@{ Status = 'HashMismatch'; SignerCertificate = $msCert } }
Check (-not $badSig.ok -and $badSig.problem -match 'signature of .* is not valid \(status HashMismatch\)') 'negative control: a signature that is not Valid is refused'
$unsigned = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader { param($p) [pscustomobject]@{ Status = 'NotSigned'; SignerCertificate = $null } }
Check (-not $unsigned.ok -and $unsigned.problem -match 'status NotSigned') 'negative control: an unsigned file is refused'
$otherSigner = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader { param($p) [pscustomobject]@{ Status = 'Valid'; SignerCertificate = [pscustomobject]@{ Subject = 'CN=Somebody Else, O=Somebody Else' } } }
Check (-not $otherSigner.ok -and $otherSigner.problem -match 'not signed by Microsoft Corporation') 'negative control: a valid signature of another signer is refused'
$nearSigner = Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader { param($p) [pscustomobject]@{ Status = 'Valid'; SignerCertificate = [pscustomobject]@{ Subject = 'CN=Microsoft Corporation Of Nowhere, O=Nowhere' } } }
Check (-not $nearSigner.ok) 'negative control: a signer name that only starts with the expected one is refused'
$absent = Test-VcRuntimeInstaller -Path (Join-Path $vcWork 'nothing-here.exe')
Check (-not $absent.ok -and $absent.problem -match 'does not carry') 'a package without the Microsoft installer is refused'
# The real file of this workspace, when it is there: the pinned SHA-256 and Windows' own signature reading.
$vcReal = @((Join-Path (Split-Path (Split-Path $Installer)) $script:VcRuntimePackagePath), 'P:\BC-250\toolchain\vc-runtime\14.44.35211\vc_redist.x64.exe') | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ($vcReal) {
    $real = Test-VcRuntimeInstaller -Path $vcReal
    Check ($real.ok) "the Microsoft installer in hand passes the pinned SHA-256 and Windows' signature reading ($vcReal, $($real.status), $($real.signer))"
    Check ((Get-Item -LiteralPath $vcReal).Length -eq $script:VcRuntimeSize) "its size is the pinned $($script:VcRuntimeSize) bytes"
} else { Check $true 'the Microsoft installer is not in this checkout: the pinned-hash case is covered by the package test' }

# What each exit code of Microsoft's installer means.
Check ((Get-VcRuntimeOutcome 0).ok -and -not (Get-VcRuntimeOutcome 0).restart) 'exit 0: installed'
Check ((Get-VcRuntimeOutcome 1638).ok -and -not (Get-VcRuntimeOutcome 1638).restart -and (Get-VcRuntimeOutcome 1638).message -match 'newer') 'exit 1638: a newer runtime is there'
Check ((Get-VcRuntimeOutcome 3010).ok -and (Get-VcRuntimeOutcome 3010).restart) 'exit 3010: installed, restart wanted'
Check ((Get-VcRuntimeOutcome 1641).ok -and (Get-VcRuntimeOutcome 1641).restart) 'exit 1641: installed, restart wanted'
foreach ($code in 1603, 1618, 5, -1073741819) {
    $out = Get-VcRuntimeOutcome $code
    Check (-not $out.ok -and -not $out.restart -and $out.message -match "code $code") "negative control: exit $code is a failure, and the message names the code"
}
# The runner, with the codes handed in: the arguments Microsoft documents, and the outcome of each code.
$seen = $null
$run0 = Invoke-VcRuntimeInstall -Path $vcFake -Runner { param($p, $a) $script:seen = @($a); 0 }
Check ($run0.ok -and $run0.code -eq 0 -and (($seen -join ' ') -eq '/install /quiet /norestart')) "the install runs Microsoft's installer with /install /quiet /norestart"
Check ((Invoke-VcRuntimeInstall -Path $vcFake -Runner { param($p, $a) 1638 }).ok) 'the install accepts 1638'
Check ((Invoke-VcRuntimeInstall -Path $vcFake -Runner { param($p, $a) 3010 }).restart) 'the install folds 3010 into the restart it makes anyway'
$run1603 = Invoke-VcRuntimeInstall -Path $vcFake -Runner { param($p, $a) 1603 }
Check (-not $run1603.ok -and $run1603.message -match 'code 1603') 'negative control: exit 1603 fails the step with a plain message'
# 1638 with a file still missing from System32: the runtime is registered and its files are not, so the same program
# runs once more with /repair before the installation gives up.
$seenRepair = $null
$runRepair = Invoke-VcRuntimeInstall -Path $vcFake -Arguments $script:VcRuntimeRepairArguments -Runner { param($p, $a) $script:seenRepair = @($a); 0 }
Check ($runRepair.ok -and (($seenRepair -join ' ') -eq '/repair /quiet /norestart')) "the repair run uses Microsoft's /repair /quiet /norestart"
Check ((Invoke-VcRuntimeInstall -Path $vcFake -Arguments $script:VcRuntimeRepairArguments -Runner { param($p, $a) 1603 }).ok -eq $false) 'negative control: a repair that fails is a failure too'
# The host-test reading of System32, so a dry run can walk the step on a PC that already has the runtime. It is a
# dry run only: a real install always reads System32.
$script:DryRunMode = $true
try {
    $env:AMDGPU_WDDM_TEST_VCRUNTIME = 'missing'
    $vcFaked = Get-VcRuntimeState
    Check ($vcFaked.install -and $vcFaked.missing.Count -eq 3) 'a dry run can read System32 as a PC without the runtime'
    $env:AMDGPU_WDDM_TEST_VCRUNTIME = 'old'
    $vcFakedOld = Get-VcRuntimeState
    Check ($vcFakedOld.install -and $vcFakedOld.old.Count -eq 3) 'and as a PC whose runtime is older than 14.44'
    $env:AMDGPU_WDDM_TEST_VCRUNTIME = 'ok'
    Check (-not (Get-VcRuntimeState).install) 'and as a PC that has it'
    $script:DryRunMode = $false
    $env:AMDGPU_WDDM_TEST_VCRUNTIME = 'missing'
    $vcReadReal = Get-VcRuntimeState
    Check ($vcReadReal.detail -eq (Get-VcRuntimeDecision -Readings @{
        'vcruntime140.dll' = (Get-FileVersionNumbers (Join-Path $env:windir 'System32\vcruntime140.dll'))
        'vcruntime140_1.dll' = (Get-FileVersionNumbers (Join-Path $env:windir 'System32\vcruntime140_1.dll'))
        'msvcp140.dll' = (Get-FileVersionNumbers (Join-Path $env:windir 'System32\msvcp140.dll')) }).detail) 'negative control: a run that is not a dry run ignores the host-test reading'
} finally { Remove-Item Env:\AMDGPU_WDDM_TEST_VCRUNTIME -ErrorAction SilentlyContinue; $script:DryRunMode = $false }
# One real run through the bounded runner, so the plumbing from exit code to outcome is exercised for real.
$realRun = Invoke-NativeBounded -File $env:ComSpec -Arguments @('/c', 'exit', '1603') -TimeoutSeconds 60
Check (-not $realRun.timed_out -and (Get-VcRuntimeOutcome $realRun.code).message -match 'code 1603') 'a program that ends with 1603 reaches the same outcome through Invoke-NativeBounded'

# The step of the llama.cpp extra (Install-VcRuntime, BD-389). The prerequisite table of components.ps1 calls it
# before the files of that extra. It checks the file of the package again, runs it only when System32 needs it,
# repairs a registered runtime whose files are missing, and gives every failure back in its result, so the caller
# skips the extras that need the runtime and the driver installation completes. The states of System32, the
# signature and the exit codes are handed in.
$vcHave = Get-VcRuntimeDecision -Readings (New-VcReadings '14.44.35211.0' '14.44.35211.0' '14.44.35211.0')
$vcLack = Get-VcRuntimeDecision -Readings (New-VcReadings $null $null $null)
$vcPkg = Join-Path $vcWork 'package'
[void][IO.Directory]::CreateDirectory((Join-Path $vcPkg 'payload\redist'))
Copy-Item -LiteralPath $vcFake -Destination (Join-Path $vcPkg 'payload\redist\vc_redist.x64.exe') -Force
$vcEmptyPkg = Join-Path $vcWork 'package-without-redist'
[void][IO.Directory]::CreateDirectory($vcEmptyPkg)
$script:vcRuns = New-Object System.Collections.Generic.List[string]
$vcRunner = { param($p, $a) $script:vcRuns.Add((@($a) -join ' ')); $script:vcCodes.Dequeue() }
function Invoke-VcStep([object[]]$States, [int[]]$Codes = @(), [string]$Root = $vcPkg, [string]$Sha = $vcFakeSha) {
    $script:vcStates = New-Object System.Collections.Queue
    foreach ($s in $States) { $script:vcStates.Enqueue($s) }
    $script:vcCodes = New-Object System.Collections.Queue
    foreach ($c in $Codes) { $script:vcCodes.Enqueue($c) }
    $script:vcRuns.Clear()
    try { return (Install-VcRuntime -PackageRoot $Root -Runner $vcRunner -SignatureReader $valid -StateReader { $script:vcStates.Dequeue() } -ExpectedSha256 $Sha) }
    catch { Write-Host "  -> $($_.Exception.Message)"; return $null }
}
$savedHooks = @($script:OnFirstChange, $script:OnMutation, $script:OnChange)
$script:OnFirstChange = $null; $script:OnMutation = $null; $script:OnChange = $null
$vst = Invoke-VcStep @($vcHave)
Check ($null -ne $vst -and $vst.ok -and -not $vst.ran -and $script:vcRuns.Count -eq 0) 'the extra step: a PC that has the runtime runs nothing'
$vst = Invoke-VcStep @($vcLack, $vcHave) @(0)
Check ($null -ne $vst -and $vst.ok -and $vst.ran -and -not $vst.restart -and (($script:vcRuns -join ';') -eq '/install /quiet /norestart')) "the extra step: a PC without it runs Microsoft's installer with /install /quiet /norestart, and System32 is read again"
$vst = Invoke-VcStep @($vcLack) @(0) -Root $vcEmptyPkg
Check ($null -ne $vst -and -not $vst.ok -and $vst.message -match 'does not carry .*vc_redist\.x64\.exe' -and $script:vcRuns.Count -eq 0) 'the extra step: a package without the file runs nothing, and the message names the file'
$vst = Invoke-VcStep @($vcLack) @(0) -Sha ('0' * 64)
Check ($null -ne $vst -and -not $vst.ok -and $vst.message -match 'SHA256 of ' -and $script:vcRuns.Count -eq 0) 'the extra step: a changed copy of the file never runs'
# 1638 with a file still missing from System32: the runtime is registered and its files are not, so the same program
# runs once more with /repair before the step gives up.
$vst = Invoke-VcStep @($vcLack, $vcLack, $vcHave) @(1638, 0)
Check ($null -ne $vst -and $vst.ok -and (($script:vcRuns -join ';') -eq '/install /quiet /norestart;/repair /quiet /norestart')) 'the extra step repairs the registered runtime when 1638 left System32 without it'
$vst = Invoke-VcStep @($vcLack, $vcLack) @(1638, 1603)
Check ($null -ne $vst -and -not $vst.ok -and $vst.message -match 'code 1603') 'the extra step: a repair that fails is a failure, with the code'
$vst = Invoke-VcStep @($vcLack, $vcLack) @(0)
Check ($null -ne $vst -and -not $vst.ok -and $vst.message -match 'Repair the Microsoft Visual C\+\+ 2015-2022 Redistributable \(x64\) in Windows Settings' -and $vst.message -notmatch 'yourself') 'the extra step: a runtime that is still not there after a success asks for a repair, not for the install that just ran'
$vst = Invoke-VcStep @($vcLack, $vcLack) @(3010)
Check ($null -ne $vst -and $vst.ok -and $vst.restart) 'the extra step folds 3010 into the restart the installation makes anyway'
$vst = Invoke-VcStep @($vcLack) @(1603)
Check ($null -ne $vst -and -not $vst.ok -and $vst.message -match 'code 1603' -and $script:vcStates.Count -eq 0) 'negative control: exit 1603 fails the extra step with a plain message'
$script:DryRunMode = $true
try { $vst = Invoke-VcStep @($vcLack) @(0) } finally { $script:DryRunMode = $false }
Check ($null -ne $vst -and $vst.ok -and -not $vst.ran -and $script:vcRuns.Count -eq 0) 'the extra step in a dry run checks the file, prints the step and runs nothing'
$script:OnFirstChange, $script:OnMutation, $script:OnChange = $savedHooks

# The engine's own side (BD-389): the driver path has no runtime rule. The preflight has no runtime check, phase 2
# has no runtime step, and install.ps1 holds no copy of the rule: the prerequisite table of components.ps1 is the one
# place that knows it. The extras stage refuses an extra whose prerequisite the package cannot install, and the
# components stage installs the prerequisite inside the try/catch of the extra, after the files of the driver.
$installText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
Check ($installText -notmatch "Add-Check 'Visual C\+\+ runtime'" -and $installText -notmatch "'vcruntime\.") 'the preflight has no check of the Visual C++ runtime: the driver does not need it'
Check ($installText -notmatch 'VcRuntime') 'install.ps1 holds no copy of the runtime rule (no VcRuntime function or value)'
$extrasStage = [regex]::Match($installText, "(?s)Enter-Stage 'extras'.{0,8000}?Set-CancelAvailable \`$true 'before-changes'")
Check ($extrasStage.Success -and $extrasStage.Value -match 'Read-ComponentPrerequisites' -and $extrasStage.Value -match 'Get-ComponentRows \$script:ComponentsManifest \$') 'the extras stage reads the prerequisites and refuses an extra whose prerequisite the package cannot install'
$componentStage = [regex]::Match($installText, "(?s)Enter-Stage 'components'.{0,6000}?Set-StateValue \`$state 'parameters_before_install'")
Check ($componentStage.Success -and $componentStage.Value -match '(?s)try \{.{0,1500}Invoke-ComponentPrerequisites.{0,1500}Install-ComponentFiles.{0,2500}\} catch \{') 'the components stage runs the prerequisites of an extra inside its try/catch, before its files'
Check ($installText.IndexOf('Invoke-ComponentPrerequisites') -gt $installText.IndexOf("Enter-Stage 'files' 'Files'")) 'the prerequisites run after the files of the driver'
# What the old refusal left behind is gone: one reader of the three files.
Check (-not (Get-Command Get-VcRuntimeMissing -ErrorAction SilentlyContinue)) 'the reader of the old refusal is gone from common.ps1'

'the Vulkan loader: the installer brings LunarG''s Vulkan Runtime'
# The decision, over readings of System32\vulkan-1.dll (x64) and SysWOW64\vulkan-1.dll (x86). $null = no file.
function New-VkReading([string]$Version, [string]$Company = 'LunarG, Inc.') {
    if (-not $Version) { return $null }
    $p = $Version.Split('.')
    return [pscustomobject]@{ major = [int]$p[0]; minor = [int]$p[1]; build = [int]$p[2]; revision = [int]$p[3]; company = $Company }
}
$vkShip = $script:VulkanLoaderVersion
$vkAbsent = Get-VulkanLoaderDecision -Readings @{ x64 = $null; x86 = $null }
Check ($vkAbsent.install -and (@($vkAbsent.arches | ForEach-Object standing) -join ',') -eq 'missing,missing' -and $vkAbsent.detail -match 'System32\\vulkan-1\.dll missing; SysWOW64\\vulkan-1\.dll missing') 'absent: a clean PC without both loaders runs the Vulkan Runtime installer, and the detail names both files'
$vkOld = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading '1.3.296.0'); x86 = (New-VkReading '1.3.296.0') }
Check ($vkOld.install -and (@($vkOld.arches | ForEach-Object standing) -join ',') -eq 'older,older' -and $vkOld.detail -match "1\.3\.296\.0 older than $([regex]::Escape($vkShip))") 'older: two 1.3.296 loaders are brought forward, and the detail says older than the shipped version'
$vkSame = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading $vkShip); x86 = (New-VkReading $vkShip) }
Check (-not $vkSame.install -and (@($vkSame.arches | ForEach-Object standing) -join ',') -eq 'same,same') 'same: the loaders of the shipped version stay, nothing runs'
$vkNewer = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading '1.4.999.0' 'Another GPU Vendor'); x86 = (New-VkReading '1.5.0.0' 'Another GPU Vendor') }
Check (-not $vkNewer.install -and (@($vkNewer.arches | ForEach-Object standing) -join ',') -eq 'newer,newer' -and $vkNewer.detail -match 'Another GPU Vendor') 'newer: a newer loader of another vendor is never replaced, nothing runs, and the detail names the vendor'
$vkX86 = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading $vkShip); x86 = $null }
Check ($vkX86.install -and (@($vkX86.arches | ForEach-Object standing) -join ',') -eq 'same,missing') 'x86 missing only: the x64 loader is there (the lab state), the x86 one is not, so the installer runs'
$vkX86New = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading '1.4.999.0'); x86 = (New-VkReading '1.3.0.0') }
Check ($vkX86New.install -and (@($vkX86New.arches | ForEach-Object standing) -join ',') -eq 'newer,older') 'a newer x64 loader with an older x86 one: the installer runs for x86 (LunarG keeps the newer x64 file)'
$vkRev = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading '1.4.363.1'); x86 = (New-VkReading '1.4.362.9') } -Shipped '1.4.363.0'
Check ($vkRev.install -and (@($vkRev.arches | ForEach-Object standing) -join ',') -eq 'newer,older') 'all four parts of the version count, compared as numbers'
Check ((Get-VulkanLoaderStanding (New-VkReading '1.4.1000.0') '1.4.363.0') -eq 'newer') 'negative control: 1.4.1000 is newer than 1.4.363, not older as a text comparison would say'
Check (((@($script:VulkanLoaderFiles.Keys)) -join ',') -eq 'x64,x86' -and $script:VulkanLoaderFiles.x64 -eq 'System32\vulkan-1.dll' -and $script:VulkanLoaderFiles.x86 -eq 'SysWOW64\vulkan-1.dll') 'the two loaders are System32\vulkan-1.dll and SysWOW64\vulkan-1.dll'
# The reading of the files, over a folder of this test: a copy of a real PE with a version resource stands in for a
# loader of that version, and a missing file reads as $null.
$vkWin = Join-Path $work 'vkwin'
[void][IO.Directory]::CreateDirectory((Join-Path $vkWin 'System32'))
[void][IO.Directory]::CreateDirectory((Join-Path $vkWin 'SysWOW64'))
$vkPe = Join-Path $env:windir 'System32\kernel32.dll'
Copy-Item -LiteralPath $vkPe -Destination (Join-Path $vkWin 'System32\vulkan-1.dll')
$vkPeV = (Get-Item -LiteralPath $vkPe).VersionInfo
$vkRead = Get-VulkanLoaderState -WindowsDir $vkWin
$vkRead64 = @($vkRead.arches | Where-Object arch -eq 'x64')[0]
$vkRead86 = @($vkRead.arches | Where-Object arch -eq 'x86')[0]
Check ($vkRead64.version -eq ('{0}.{1}.{2}.{3}' -f $vkPeV.FileMajorPart, $vkPeV.FileMinorPart, $vkPeV.FileBuildPart, $vkPeV.FilePrivatePart) -and $vkRead64.company -eq ([string]$vkPeV.CompanyName).Trim()) "the reading takes the file version and the company of the file ($($vkRead64.version), $($vkRead64.company))"
Check ($vkRead86.standing -eq 'missing' -and $vkRead.install) 'a SysWOW64 without vulkan-1.dll reads as missing, and the installer runs'

# The file the package carries: the SHA-256, then a Valid signature of LunarG, whose name has a comma, so the subject
# writes it in quotes.
$vkFake = Join-Path $vcWork 'VulkanRT-X64-fake-Installer.exe'
Write-Text $vkFake 'not the real Vulkan Runtime installer'
$vkFakeSha = Get-Sha256 $vkFake
$lunarg = { param($p) [pscustomobject]@{ Status = 'Valid'; SignerCertificate = [pscustomobject]@{ Subject = 'CN="LunarG, Inc.", O="LunarG, Inc.", L=Fort Collins, S=Colorado, C=US' } } }
$vkOk = Test-RedistInstaller -Path $vkFake -ExpectedSha256 $vkFakeSha -ExpectedSigner $script:VulkanLoaderSigner -SignatureReader $lunarg
Check ($vkOk.ok) 'the right bytes with a valid LunarG signature are accepted (quoted common name)'
Check (-not (Test-RedistInstaller -Path $vkFake -ExpectedSha256 ('0' * 64) -ExpectedSigner $script:VulkanLoaderSigner -SignatureReader $lunarg).ok) 'negative control: another SHA-256 is refused'
Check (-not (Test-RedistInstaller -Path $vkFake -ExpectedSha256 $vkFakeSha -ExpectedSigner $script:VulkanLoaderSigner -SignatureReader $valid).ok) 'negative control: a Microsoft signature is not a LunarG signature'
Check (-not (Test-RedistInstaller -Path $vkFake -ExpectedSha256 $vkFakeSha -ExpectedSigner $script:VulkanLoaderSigner -SignatureReader { param($p) [pscustomobject]@{ Status = 'Valid'; SignerCertificate = [pscustomobject]@{ Subject = 'CN="LunarG, Inc. Of Nowhere", O=Nowhere' } } }).ok) 'negative control: a quoted name that only starts with LunarG, Inc. is refused'
Check (-not (Test-RedistInstaller -Path $vkFake -ExpectedSha256 $vkFakeSha -ExpectedSigner $script:VulkanLoaderSigner -SignatureReader { param($p) [pscustomobject]@{ Status = 'UnknownError'; SignerCertificate = $null } }).ok) 'negative control: a signature that is not Valid is refused'
Check ((Test-VcRuntimeInstaller -Path $vcFake -ExpectedSha256 $vcFakeSha -SignatureReader $valid).ok) 'the Visual C++ check still accepts the unquoted Microsoft name through the shared check'
$vkReal = @((Join-Path (Split-Path (Split-Path $Installer)) $script:VulkanLoaderPackagePath), "P:\BC-250\toolchain\vulkan-runtime\$($script:VulkanLoaderVersion)\VulkanRT-X64-$($script:VulkanLoaderVersion)-Installer.exe") | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
if ($vkReal) {
    $vkRealCheck = Test-RedistInstaller -Path $vkReal -ExpectedSha256 $script:VulkanLoaderSha256 -ExpectedSigner $script:VulkanLoaderSigner
    Check ($vkRealCheck.ok) "LunarG's installer in hand passes the pinned SHA-256 and Windows' signature reading ($vkReal, $($vkRealCheck.status))"
    Check ((Get-Item -LiteralPath $vkReal).Length -eq $script:VulkanLoaderSize) "its size is the pinned $($script:VulkanLoaderSize) bytes"
    Check (([string](Get-Item -LiteralPath $vkReal).VersionInfo.FileVersion).Trim() -eq $script:VulkanLoaderVersion) "its file version is the pinned $($script:VulkanLoaderVersion)"
    Check ((Split-Path $script:VulkanLoaderPackagePath -Leaf) -eq "VulkanRT-X64-$($script:VulkanLoaderVersion)-Installer.exe") 'the package path names the same version'
} else { Check $true 'LunarG''s installer is not in this checkout: the pinned-hash case is covered by the package test' }

# The runner, with the code handed in: never the real installer.
$vkSeen = $null
$vkRun0 = Invoke-VulkanLoaderInstall -Path $vkFake -Runner { param($p, $a) $script:vkSeen = @($a); 0 }
Check ($vkRun0.code -eq 0 -and -not $vkRun0.timed_out -and (($vkSeen -join ' ') -eq '/S')) 'the install runs LunarG''s installer with /S'
# The outcome comes from the files read again after the run, not from the exit code.
$vkAfterOk = Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading $vkShip); x86 = (New-VkReading $vkShip) }
$o = Get-VulkanLoaderOutcome -Before $vkAbsent -After $vkAfterOk -Code 0
Check ($o.ok -and -not $o.restart -and $o.message -match 'in place') 'absent before, both loaders after: the step is done'
$o = Get-VulkanLoaderOutcome -Before $vkAbsent -After $vkAfterOk -Code 7
Check ($o.ok -and $o.message -match 'exit code 7') 'an unknown exit code with both loaders in place is still done, and the code is reported'
$o = Get-VulkanLoaderOutcome -Before $vkAbsent -After $vkAbsent -Code 0
Check (-not $o.ok -and $o.message -match 'still not in place' -and $o.message -match 'vulkan\.lunarg\.com') 'negative control: exit 0 with no loader after the run is a warning with its remedy'
$o = Get-VulkanLoaderOutcome -Before $vkAbsent -After $vkAbsent -Code 0 -Pending (Get-VulkanLoaderPendingReplacements -FromTest -Value @())
Check (-not $o.ok -and -not $o.restart) 'no pending replacement, passed as the output of a command that writes nothing, is not a pending replacement (PowerShell 7 binds it as $null)'
$o = Get-VulkanLoaderOutcome -Before $vkOld -After $vkOld -Code 0 -Pending @('\??\C:\Windows\System32\vulkan-1.dll')
Check ($o.ok -and $o.restart -and $o.message -match 'next start') 'a loader in use that Windows replaces at the next start is done, with the restart this installation makes anyway'
$o = Get-VulkanLoaderOutcome -Before $vkAbsent -After $vkAbsent -Code $null -TimedOut $true -TimeoutSeconds 300
Check (-not $o.ok -and $o.message -match 'did not finish within 300 s') 'negative control: an installer that passes the deadline is a warning'
$o = Get-VulkanLoaderOutcome -Before $vkX86New -After (Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading $vkShip); x86 = (New-VkReading $vkShip) }) -Code 0
Check ((@($o.downgraded) -join ',') -eq 'x64') 'a newer loader that is lower after the run is reported as a downgrade'
Check ((@((Get-VulkanLoaderOutcome -Before $vkX86New -After (Get-VulkanLoaderDecision -Readings @{ x64 = (New-VkReading '1.4.999.0'); x86 = (New-VkReading $vkShip) }) -Code 0).downgraded)).Count -eq 0) 'negative control: a newer loader that LunarG left alone is no downgrade'
$pend = @(Get-VulkanLoaderPendingReplacements -FromTest -Value @('\??\C:\Windows\SysWOW64\vulkan-1.dll.old', '', '\??\C:\Windows\SysWOW64\vulkan-1.dll', '\??\C:\Windows\System32\drivers\x.sys', ''))
Check ($pend.Count -eq 1 -and $pend[0] -match 'SysWOW64\\vulkan-1\.dll$') 'the pending replacements are the entries that name a loader, nothing else'
# The host-test reading, for the dry runs, and only in a dry run.
$script:DryRunMode = $true
try {
    foreach ($c in @(@{ v = 'missing'; want = 'missing,missing'; install = $true }, @{ v = 'old'; want = 'older,older'; install = $true },
                     @{ v = 'x86-missing'; want = 'same,missing'; install = $true }, @{ v = 'newer'; want = 'newer,newer'; install = $false },
                     @{ v = 'ok'; want = 'same,same'; install = $false })) {
        $env:AMDGPU_WDDM_TEST_VULKANLOADER = $c.v
        $s = Get-VulkanLoaderState
        Check ((@($s.arches | ForEach-Object standing) -join ',') -eq $c.want -and $s.install -eq $c.install) "a dry run can read the loaders as '$($c.v)' ($($c.want))"
    }
    $script:DryRunMode = $false
    $env:AMDGPU_WDDM_TEST_VULKANLOADER = 'missing'
    Check ((Get-VulkanLoaderState -WindowsDir $vkWin).detail -eq $vkRead.detail) 'negative control: a run that is not a dry run ignores the host-test reading'
} finally { Remove-Item Env:\AMDGPU_WDDM_TEST_VULKANLOADER -ErrorAction SilentlyContinue; $script:DryRunMode = $false }

# The engine's side: phase 2 checks the file, runs it only on the decision, never stops the installation for it, and
# the uninstall leaves the loader alone. Verify reports both loaders and creates a 32-bit Vulkan instance.
$vkStep = [regex]::Match($installText, '(?s)\$vkRecord = Invoke-VulkanLoaderStep -PackageRoot \$package.{0,400}?Enter-Stage ''firmware''')
Check ($vkStep.Success) 'phase 2 has the loader step before the firmware stage'
Check ($vkStep.Value -match "Set-StateValue \`$state 'vulkan_loader' \`$vkRecord" -and $vkStep.Value -notmatch '\bthrow\b') 'phase 2 keeps the record in the state object and never stops the installation for the loader'
Check ($installText.IndexOf('Invoke-VulkanLoaderStep') -gt $installText.IndexOf("Enter-Stage 'install' 'Phase 2: install'") -and $installText.IndexOf('Invoke-VulkanLoaderStep') -lt $installText.IndexOf("Enter-Stage 'files' 'Files'")) 'the loader is a step of phase 2 before our own files'
# state.json is not written between the loader step and the mark of phase 2: the state object holds the new
# package_version with the phase of phase 1 there, and a stop in that window must not leave it on disk as installed.
$vkWindowStart = $installText.IndexOf('$vkRecord = Invoke-VulkanLoaderStep')
$vkWindowEnd = $installText.IndexOf('$script:InPhase2 = $true')
Check ($vkWindowStart -gt 0 -and $vkWindowEnd -gt $vkWindowStart -and $installText.Substring($vkWindowStart, $vkWindowEnd - $vkWindowStart) -notmatch 'Save-InstallState \$state') 'no Save-InstallState $state between the loader step and $script:InPhase2 = $true'
$commonText = [IO.File]::ReadAllText((Join-Path $Installer 'common.ps1'))
$vkFn = [regex]::Match($commonText, '(?s)function Invoke-VulkanLoaderStep \{.*?\r?\n\}\r?\n')
Check ($vkFn.Success -and $vkFn.Value -notmatch 'Save-InstallState|Save-Phase' -and $vkFn.Value -match '\btry \{' -and $vkFn.Value -match '\} catch \{') 'the step writes no state itself and catches every error of its own'
Check ($verify -match "Get-VulkanLoaderVerdict -Readings \`$vkReadings -Record \`$vkRecord" -and $verify -match 'SysWOW64\\WindowsPowerShell\\v1\.0\\powershell\.exe') 'verify judges both loaders with the record of the step and runs the Vulkan check in the 32-bit PowerShell'
Check ($verify -notmatch "Add-Result 'Vulkan \(32-bit\)' \`$false" -and $verify -match "Add-Warning 'Vulkan \(32-bit\)'" -and $verify -match "Add-Result 'Vulkan \(32-bit\)' \`$true") 'a 32-bit Vulkan problem is a warning, never a failed verify'

# The step itself, over a test Windows folder and a test package: every error of it is a warning, never a throw.
function Invoke-VkStep([scriptblock]$Runner, [scriptblock]$Reader = $lunarg, [string]$Sha = $vkFakeSha, [string]$Win) {
    $script:vkStepRecord = $null; $script:vkStepThrew = $null
    $mutated = $script:Mutated; $step = $script:CurrentStep
    try {
        $text = (& { try { $script:vkStepRecord = Invoke-VulkanLoaderStep -PackageRoot $vkPkg -Runner $Runner -SignatureReader $Reader -WindowsDir $Win -ExpectedSha256 $Sha } catch { $script:vkStepThrew = $_ } } 6>&1 2>&1 | ForEach-Object { [string]$_ }) -join "`n"
    } finally { $script:Mutated = $mutated; $script:CurrentStep = $step }
    return $text
}
$vkPkg = Join-Path $work 'vkpkg'
Write-Text (Join-Path $vkPkg $script:VulkanLoaderPackagePath) 'not the real Vulkan Runtime installer'
Check ((Get-Sha256 (Join-Path $vkPkg $script:VulkanLoaderPackagePath)) -eq $vkFakeSha) 'the test package carries the stand-in installer of the cases above'
$vkCleanWin = Join-Path $work 'vkwin-clean'
[void][IO.Directory]::CreateDirectory((Join-Path $vkCleanWin 'System32')); [void][IO.Directory]::CreateDirectory((Join-Path $vkCleanWin 'SysWOW64'))
$vkRan = 0
$t = Invoke-VkStep -Runner { param($p, $a) $script:vkRan++; throw 'This program is blocked by group policy.' } -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $null -eq $vkStepRecord -and $vkRan -eq 1 -and $t -match 'WARNING: the Vulkan loader is not installed: This program is blocked by group policy\.' -and $t -match 'vulkan\.lunarg\.com/sdk/home#windows') 'a runner that throws (antivirus or application control) is a warning with the remedy, not a throw'
$t = Invoke-VkStep -Runner { param($p, $a) 0 } -Reader { param($p) throw 'the signature store cannot be read' } -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $null -eq $vkStepRecord -and $t -match 'signature store cannot be read' -and $t -match 'vulkan\.lunarg\.com') 'a signature read that throws is a warning with the remedy'
$vkRan = 0
$t = Invoke-VkStep -Runner { param($p, $a) $script:vkRan++; 0 } -Sha ('0' * 64) -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $null -eq $vkStepRecord -and $vkRan -eq 0 -and $t -match 'not installed: SHA256 of') 'a changed package file never runs, and the warning names the hash'
$t = Invoke-VkStep -Runner { param($p, $a) 0 } -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $vkStepRecord -and -not $vkStepRecord.ok -and $vkStepRecord.code -eq 0 -and $t -match 'still not in place') 'exit 0 with no loader after the run: a record with ok false and a warning'
$t = Invoke-VkStep -Runner { param($p, $a) Copy-Item -LiteralPath $vkPe -Destination (Join-Path $vkCleanWin 'System32\vulkan-1.dll'); Copy-Item -LiteralPath $vkPe -Destination (Join-Path $vkCleanWin 'SysWOW64\vulkan-1.dll'); 0 } -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $vkStepRecord -and $vkStepRecord.ok -and $vkStepRecord.version -eq $vkShip -and $vkStepRecord.before -match 'missing' -and $t -match 'is in place') 'a run that puts both loaders in place: a record with ok true, the shipped version and the readings before and after'
$vkRan = 0
$t = Invoke-VkStep -Runner { param($p, $a) $script:vkRan++; 0 } -Win $vkCleanWin
Check ($null -eq $vkStepThrew -and $null -eq $vkStepRecord -and $vkRan -eq 0 -and $t -match 'Vulkan loader: System32\\vulkan-1\.dll ') 'loaders that are there (newer than the shipped version here) run nothing and give no record'

# The verify line, from the readings and the record of the step.
$vkHave = @{ x64 = (New-VkReading $vkShip); x86 = (New-VkReading $vkShip) }
$vkNoX86 = @{ x64 = (New-VkReading $vkShip); x86 = $null }
$recOk = [ordered]@{ version = $vkShip; ok = $true; at = '2026-10-29T04:00:00Z' }
$recBad = [ordered]@{ version = $vkShip; ok = $false; at = '2026-10-29T04:00:00Z' }
$v = Get-VulkanLoaderVerdict -Readings $vkHave -Record $recOk
Check ($v.level -eq 'pass' -and $v.text -match 'ran the Vulkan Runtime 1\.4\.363\.0 at 2026-10-29T04:00:00Z') 'both loaders there: pass, and the line says this installer ran the runtime'
Check ((Get-VulkanLoaderVerdict -Readings $vkHave -Record $null).text -match 'did not install it') 'a loader that another program installed: the line says so'
Check ((Get-VulkanLoaderVerdict -Readings $vkNoX86 -Record $recOk).level -eq 'fail') 'a loader missing although the step reported success: fail'
Check ((Get-VulkanLoaderVerdict -Readings $vkNoX86 -Record ($recOk | ConvertTo-Json | ConvertFrom-Json)).level -eq 'fail') 'the same with the record as state.json gives it back'
$v = Get-VulkanLoaderVerdict -Readings $vkNoX86 -Record $null
Check ($v.level -eq 'warn' -and $v.text -match 'SysWOW64\\vulkan-1\.dll missing' -and $v.text -match 'vulkan\.lunarg\.com') 'a loader missing with no record of the step: warning with the remedy'
Check ((Get-VulkanLoaderVerdict -Readings $vkNoX86 -Record $recBad).level -eq 'warn') 'a loader missing after a step that reported its failure: warning'
Check ((Get-VulkanLoaderVerdict -Readings @{ x64 = (New-VkReading '1.3.296.0'); x86 = (New-VkReading $vkShip) } -Record $null).level -eq 'warn') 'an older loader: warning'
Check ((Get-VulkanLoaderVerdict -Readings @{ x64 = (New-VkReading '1.4.999.0' 'Another GPU Vendor'); x86 = (New-VkReading '1.5.0.0' 'Another GPU Vendor') } -Record $null).level -eq 'pass') 'newer loaders of another vendor: pass'
$uninstallText = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
Check ($uninstallText -notmatch '(?i)vulkan-1\.dll|VulkanRT|VulkanLoader') 'the uninstall leaves the Vulkan loader in place: it names neither the loader nor its installer'
Check ((Get-InstalledPathOfPackageFile -PackagePath "payload/redist/VulkanRT-X64-$vkShip-Installer.exe" -InstallRoot 'C:\X') -eq $null) 'the Vulkan Runtime installer runs from the package and is copied nowhere'

'the shortcuts of the control application: Start menu and desktop, both by default'
$scKnown = @(Get-ControlShortcutPaths)
$scAll = @($scKnown | Where-Object { -not $_.legacy })
$scOld = @($scKnown | Where-Object { $_.legacy })
Check ($scAll.Count -eq 3) "three shortcuts the installer writes ($($scAll.Count))"
# The Nagi names, and the three names of the older releases in the same list.
Check ((@($scAll | ForEach-Object { Split-Path $_.path -Leaf }) -join '|') -eq 'Nagi Control App.lnk|Nagi Control App (recovery).lnk|Nagi Control App.lnk') "the shortcuts carry the name Nagi Control App ($(@($scAll | ForEach-Object { Split-Path $_.path -Leaf }) -join ', '))"
Check ($scOld.Count -eq 3 -and (@($scOld | ForEach-Object { Split-Path $_.path -Leaf }) -join '|') -eq 'amdgpu-wddm Control.lnk|amdgpu-wddm Control (recovery).lnk|amdgpu-wddm Control.lnk') 'the list knows the three names an older release wrote'
Check ((@($scOld | ForEach-Object { "$($_.kind)/$($_.where)/$(Split-Path $_.path)" }) -join '|') -eq (@($scAll | ForEach-Object { "$($_.kind)/$($_.where)/$(Split-Path $_.path)" }) -join '|')) 'each old name is the same shortcut in the same folder as a new one'
Check (@(Get-ControlShortcutPlan -NoStartMenu $false -NoDesktop $false | Where-Object { $_.legacy }).Count -eq 0) 'the install never writes an old name'
Check ((@($scAll | Where-Object { $_.where -eq 'Start menu' }).Count -eq 2) -and (@($scAll | Where-Object { $_.where -eq 'desktop' }).Count -eq 1)) 'two in the Start menu (the application and its recovery view), one on the desktop'
Check (@($scAll | Where-Object { $_.kind -eq 'recovery' })[0].where -eq 'Start menu') 'the recovery entry stays in the Start menu only'
Check (@($scAll | Where-Object { $_.kind -eq 'recovery' })[0].arguments -eq '--recovery') 'the recovery entry carries its own argument'
Check (@($scAll | Where-Object { $_.where -eq 'desktop' })[0].path -match '[\\/]Desktop[\\/]Nagi Control App\.lnk$') "the desktop icon goes to the desktop of every user ($(@($scAll | Where-Object { $_.where -eq 'desktop' })[0].path))"
Check (@($scAll | ForEach-Object { $_.path } | Select-Object -Unique).Count -eq 3) 'the three paths differ'
# The name a line prints. The log and the dry run print the label alone: "$where $kind" read "desktop desktop icon"
# for the third row, which is the one line of this step a tester sees most often.
Check (@($scAll | Where-Object { $_.label }).Count -eq 3) 'every shortcut carries the name a person reads'
Check (@($scAll | ForEach-Object { $_.label } | Select-Object -Unique).Count -eq 3) 'the three names differ'
foreach ($sc in $scAll) {
    $words = @([string]$sc.label -split '\s+')
    Check ((@($words | Select-Object -Unique).Count -eq $words.Count)) "the name '$($sc.label)' says no word twice"
}
Check ((@($scAll | ForEach-Object { $_.label }) -join ', ') -eq 'Start menu entry, Start menu repair entry, desktop icon') "the summary line of the install reads '$((@($scAll | ForEach-Object { $_.label }) -join ', '))'"
$scBoth = @(Get-ControlShortcutPlan -NoStartMenu $false -NoDesktop $false)
Check ($scBoth.Count -eq 3) 'by default the install writes all three'
$scNoDesk = @(Get-ControlShortcutPlan -NoStartMenu $false -NoDesktop $true)
Check ($scNoDesk.Count -eq 2 -and -not (@($scNoDesk | Where-Object { $_.where -eq 'desktop' }).Count)) '-NoDesktopShortcut leaves the desktop icon out and keeps the Start menu'
$scNoMenu = @(Get-ControlShortcutPlan -NoStartMenu $true -NoDesktop $false)
Check ($scNoMenu.Count -eq 1 -and @($scNoMenu)[0].where -eq 'desktop') '-NoStartMenuShortcut leaves both Start menu entries out and keeps the desktop icon'
Check (@(Get-ControlShortcutPlan -NoStartMenu $true -NoDesktop $true).Count -eq 0) 'both switches together write no shortcut at all'
# A shortcut really written, read back, and removed again: the target, the arguments and the icon.
$scWork = Join-Path $work 'shortcuts'
[void][IO.Directory]::CreateDirectory($scWork)
$scTarget = Join-Path $scWork 'amdgpu_wddm_control.exe'
Write-Text $scTarget 'not a real program'
$scLink = Join-Path $scWork 'sub\Nagi Control App (recovery).lnk'
[void](New-ControlShortcut -Link $scLink -Target $scTarget -Arguments '--recovery')
$scRead = (New-Object -ComObject WScript.Shell).CreateShortcut($scLink)
Check ($scRead.TargetPath -eq $scTarget) 'a written shortcut points at the control application'
Check ($scRead.Arguments -eq '--recovery') 'it carries the arguments it was given'
Check ($scRead.IconLocation -like "$scTarget,0*") "it takes its icon from the application ($($scRead.IconLocation))"
Check ($scRead.WorkingDirectory -eq $scWork) 'its working directory is the application folder'
# The engine's own side: both switches survive a restart, the install writes by the plan, the uninstall removes all three.
$installText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$uninstallText = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
foreach ($switch in 'NoStartMenuShortcut', 'NoDesktopShortcut') {
    Check ($script:InstallSwitches -contains $switch) "-$switch is an install switch the state keeps over a restart"
    Check ($installText -match "\[switch\]\`$$switch") "install.ps1 takes -$switch"
}
Check ($installText -match 'Get-ControlShortcutPlan -NoStartMenu \(\[bool\]\$NoStartMenuShortcut\) -NoDesktop \(\[bool\]\$NoDesktopShortcut\)') 'the install writes the shortcuts of the plan'
Check ($installText -match 'New-ControlShortcut -Link \$link -Target \$controlExe') 'it writes them through the one writer'
Check ($installText -notmatch '\$\(\$_\.where\) \$\(\$_\.kind\)') 'no line joins the place and the kind into "desktop desktop icon" again'
Check ($installText -match 'shortcuts: \$\(if \(\$shortcutPlan\.Count\) \{ @\(\$shortcutPlan \| ForEach-Object \{ \$_\.label \}\)') 'the summary line prints the name of each shortcut'
Check ($installText -notmatch "Join-Path \`$env:ProgramData 'Microsoft\\\\Windows\\\\Start Menu") 'no second place in install.ps1 builds a shortcut path of its own'
Check ($uninstallText -match 'foreach \(\$sc in @\(Get-ControlShortcutPaths \| Where-Object \{ -not \[bool\]\$_\.legacy \}\)\)') 'the uninstall removes every shortcut the install can write'
Check ($uninstallText -notmatch "amdgpu-wddm Control \(recovery\)\.lnk'" -and $uninstallText -notmatch "Nagi Control App \(recovery\)\.lnk'") 'the uninstall names no shortcut of its own any more'
Check ($uninstallText -match 'Remove-LegacyControlShortcuts -OwnTargets @\(Get-OwnControlTargets -InstallRoots @\(\$root\)\)') 'the uninstall removes the old names too, by the same rule as the install'
Check ($installText -match 'Remove-LegacyControlShortcuts -OwnTargets @\(Get-OwnControlTargets -InstallRoots @\(\$InstallRoot\)') 'an install over an older release removes the old names'
Check ($installText -match '\$shortcutLeft = .*-not \[bool\]\$_\.legacy') 'a shortcut left out by a switch is a new name only: an old name goes by its own rule'

'the shortcuts of an older release (amdgpu-wddm Control): removed only when they point at our control application'
$lgWork = Join-Path $work 'legacy-shortcuts'
$lgRoot = Join-Path $lgWork 'Program Files\amdgpu-wddm'
$lgOurs = Join-Path $lgRoot 'control\amdgpu_wddm_control.exe'
$lgForeign = Join-Path $lgWork 'Other\amdgpu_wddm_control.exe'
Write-Text $lgOurs 'not a real program'
Write-Text $lgForeign 'not ours either'
$lgOwn = @(Get-OwnControlTargets -InstallRoots @($lgRoot))
Check ($lgOwn -contains $lgOurs) "the executable of the install root is ours ($($lgOwn -join ', '))"
Check ($lgOwn -contains (Join-Path $env:ProgramFiles 'amdgpu-wddm\control\amdgpu_wddm_control.exe')) 'so is the one of the default install root'
Check (Test-OwnShortcutTarget $lgOurs.ToUpperInvariant() $lgOwn) 'the same path in other letter case is ours'
Check (-not (Test-OwnShortcutTarget $lgForeign $lgOwn)) 'a program of the same name in another folder is not ours'
Check (-not (Test-OwnShortcutTarget 'amdgpu_wddm_control.exe' $lgOwn) -and -not (Test-OwnShortcutTarget '' $lgOwn) -and -not (Test-OwnShortcutTarget $null $lgOwn)) 'a relative or empty target is never ours'
# Three old shortcuts of the three kinds, written for real: one points at our program, one at a foreign program of
# the same name, one is a file of that name that is no shortcut. A fourth old name is not there at all.
$lgMenu = Join-Path $lgWork 'Start Menu'
$lgDesk = Join-Path $lgWork 'Desktop'
$lgRows = @(
    [pscustomobject]@{ kind = 'control'; where = 'Start menu'; label = 'old Start menu entry'; legacy = $true; path = (Join-Path $lgMenu 'amdgpu-wddm Control.lnk') }
    [pscustomobject]@{ kind = 'recovery'; where = 'Start menu'; label = 'old Start menu repair entry'; legacy = $true; path = (Join-Path $lgMenu 'amdgpu-wddm Control (recovery).lnk') }
    [pscustomobject]@{ kind = 'desktop icon'; where = 'desktop'; label = 'old desktop icon'; legacy = $true; path = (Join-Path $lgDesk 'amdgpu-wddm Control.lnk') }
    [pscustomobject]@{ kind = 'control'; where = 'Start menu'; label = 'Start menu entry'; legacy = $false; path = (Join-Path $lgMenu 'Nagi Control App.lnk') }
    [pscustomobject]@{ kind = 'desktop icon'; where = 'desktop'; label = 'old desktop icon'; legacy = $true; path = (Join-Path $lgWork 'Gone\amdgpu-wddm Control.lnk') }
)
[void](New-ControlShortcut -Link $lgRows[0].path -Target $lgOurs)
[void](New-ControlShortcut -Link $lgRows[1].path -Target $lgForeign -Arguments '--recovery')
Write-Text $lgRows[2].path 'a file with the name of a shortcut'
[void](New-ControlShortcut -Link $lgRows[3].path -Target $lgOurs)
$lgRead = { param($p) Read-ShortcutTarget $p }
Check ((& $lgRead $lgRows[0].path) -eq $lgOurs) 'the target of an old shortcut is read back'
$lgPlan = @(Get-LegacyShortcutCleanup -Shortcuts $lgRows -ReadTarget $lgRead -OwnTargets $lgOwn)
Check ($lgPlan.Count -eq 3) "the three old names that exist are judged, the missing one and the new name are not ($($lgPlan.Count))"
Check (@($lgPlan | Where-Object { $_.row.path -eq $lgRows[0].path })[0].action -eq 'remove') 'an old shortcut that points at our control application is removed'
Check (@($lgPlan | Where-Object { $_.row.path -eq $lgRows[1].path })[0].action -eq 'keep') 'an old shortcut that points at a foreign program is kept'
Check (@($lgPlan | Where-Object { $_.row.path -eq $lgRows[1].path })[0].reason -like "*$lgForeign*") 'and the line says where it points'
Check (@($lgPlan | Where-Object { $_.row.path -eq $lgRows[2].path })[0].action -eq 'keep') 'a file of that name that is no shortcut is kept'
# The writer of the install and of the uninstall, over these rows (the list function is replaced for this test only).
$lgList = ${function:Get-ControlShortcutPaths}
try {
    $lgMutated = $script:Mutated
    Set-Item function:Get-ControlShortcutPaths ([scriptblock]::Create('return $global:lgTestRows'))
    $global:lgTestRows = $lgRows
    $lgOut = @(Remove-LegacyControlShortcuts -OwnTargets $lgOwn 6>&1 | ForEach-Object { [string]$_ })
    Check (-not (Test-Path -LiteralPath $lgRows[0].path)) 'Remove-LegacyControlShortcuts removed the old shortcut that is ours'
    Check ((Test-Path -LiteralPath $lgRows[1].path) -and (Test-Path -LiteralPath $lgRows[2].path)) 'it kept the foreign shortcut and the file that is no shortcut'
    Check (Test-Path -LiteralPath $lgRows[3].path) 'it left the new name alone'
    Check (Test-Path -LiteralPath $lgOurs) 'it removed a shortcut, never the program'
    Check (@($lgOut | Where-Object { $_ -like '*kept:*' }).Count -eq 2) "it names the two files it kept ($(@($lgOut | Where-Object { $_ -like '*kept:*' }).Count))"
    # The footprint knows both lists: the new name, and an old name of ours, are left; a foreign old name is not ours.
    [void](New-ControlShortcut -Link $lgRows[0].path -Target $lgOurs)
    $lgFp = @(Get-ReleaseFootprint -InstallRoot $lgRoot -State $null | Where-Object { $_.item -eq 'shortcuts' })
    Check ($lgFp.Count -eq 1 -and $lgFp[0].present) 'the footprint lists the shortcuts that are left'
    Check (($lgFp[0].detail -like '*Nagi Control App.lnk*') -and ($lgFp[0].detail -like '*amdgpu-wddm Control.lnk*')) "it names the new and the old name of ours ($($lgFp[0].detail))"
    Check ($lgFp[0].detail -notlike '*amdgpu-wddm Control (recovery).lnk*') 'it does not count the old name that points at a foreign program'
    Remove-LegacyControlShortcuts -OwnTargets $lgOwn 6>&1 | Out-Null
    Remove-Item -LiteralPath $lgRows[3].path -Force
    $lgFp2 = @(Get-ReleaseFootprint -InstallRoot $lgRoot -State $null | Where-Object { $_.item -eq 'shortcuts' })
    Check (-not $lgFp2[0].present) "after the removal of the new and the old names of ours nothing of ours is left ($($lgFp2[0].detail))"
} finally {
    Set-Item function:Get-ControlShortcutPaths $lgList
    Remove-Variable -Name lgTestRows -Scope Global -ErrorAction SilentlyContinue
    $script:Mutated = $lgMutated
}
Check (@(Get-ControlShortcutPaths).Count -eq 6) 'the list of the installer is back after the test'
# The switches an install carries over the restart that follows it.
$scState = [pscustomobject]@{ phase = 'testsigning-pending'; package_version = '1.0'; install_switches = @('NoDesktopShortcut') }
$scInputs = Get-InstallInputs -Bound @{} -State $scState -PackageVersion '1.0'
Check (@($scInputs.switches) -contains 'NoDesktopShortcut') 'the run after the restart leaves the desktop icon out again'
# The window states both answers (InstallFlow.ShortcutArguments), so a later run of the same install can put back a
# shortcut the first run left out: the positive switch clears the saved negative one.
$scInputs2 = Get-InstallInputs -Bound @{ NoStartMenuShortcut = $true; DesktopShortcut = $true } -State $scState -PackageVersion '1.0'
Check ((@($scInputs2.switches) -contains 'NoStartMenuShortcut') -and -not (@($scInputs2.switches) -contains 'NoDesktopShortcut')) 'a switch on the command line decides over the saved one'
$scInputs3 = Get-InstallInputs -Bound @{ StartMenuShortcut = $true; DesktopShortcut = $true } -State $scState -PackageVersion '1.0'
Check (-not (@($scInputs3.switches) -contains 'NoDesktopShortcut')) 'both places asked for again puts the desktop icon back'
foreach ($pair in @(@('NoStartMenuShortcut', 'StartMenuShortcut'), @('NoDesktopShortcut', 'DesktopShortcut'))) {
    $bad = $null
    try { [void](Get-InstallInputs -Bound @{ $pair[0] = $true; $pair[1] = $true } -State $scState -PackageVersion '1.0') }
    catch { $bad = $_.Exception.Message }
    Check ($bad -and $bad -match "-$($pair[0]) and -$($pair[1]) cannot be used together") "-$($pair[0]) with -$($pair[1]) is a usage error ($bad)"
}
foreach ($switch in 'StartMenuShortcut', 'DesktopShortcut') {
    Check ($installText -match "\[switch\]\`$$switch") "install.ps1 takes -$switch"
    Check (-not ($script:InstallSwitches -contains $switch)) "-$switch is not saved itself: it only clears the saved No switch"
}
Check ($installText -match '\$NoStartMenuShortcut = \[switch\]\(@\(\$installInputs\.switches\)') 'the install reads the shortcut answers back from the state'
# The Nagi wallpaper: an answer of the same kind as the shortcuts, carried over the restart and
# recorded for the control application, which sets the picture itself (common.ps1, Get-WallpaperRecord).
$wpState = [pscustomobject]@{ phase = 'testsigning-pending'; package_version = '1.0'; install_switches = @('NoWallpaper') }
Check (@((Get-InstallInputs -Bound @{} -State $wpState -PackageVersion '1.0').switches) -contains 'NoWallpaper') 'the run after the restart leaves the wallpaper out again'
Check (-not (@((Get-InstallInputs -Bound @{ Wallpaper = $true } -State $wpState -PackageVersion '1.0').switches) -contains 'NoWallpaper')) '-Wallpaper on a later run of the same install puts the wallpaper back'
$bad = $null
try { [void](Get-InstallInputs -Bound @{ NoWallpaper = $true; Wallpaper = $true } -State $wpState -PackageVersion '1.0') } catch { $bad = $_.Exception.Message }
Check ($bad -and $bad -match '-NoWallpaper and -Wallpaper cannot be used together') "-NoWallpaper with -Wallpaper is a usage error ($bad)"
Check (($installText -match '\[switch\]\$Wallpaper\b') -and ($installText -match '\[switch\]\$NoWallpaper\b')) 'install.ps1 takes -Wallpaper and -NoWallpaper'
Check (-not ($script:InstallSwitches -contains 'Wallpaper')) '-Wallpaper is not saved itself: it only clears the saved -NoWallpaper'
$wpRec = Get-WallpaperRecord -Selected $true -Version '1.2.3' -Utc (New-Object DateTime 2026, 10, 13, 12, 34, 56, ([DateTimeKind]::Utc))
Check (($wpRec.Wallpaper -eq 1) -and ($wpRec.WallpaperStamp -eq '1.2.3 20261013T123456Z')) "the wallpaper record: chosen, with the version and the UTC time of the run ($($wpRec.WallpaperStamp))"
Check ((Get-WallpaperRecord -Selected $false -Version '1.2.3' -Utc ([DateTime]::UtcNow)).Wallpaper -eq 0) 'the wallpaper record: a cleared box is 0'
Check ($installText -match 'Set-WallpaperRecord -Selected \(-not \[bool\]\$NoWallpaper\)') 'the install records the wallpaper answer for the control application'
Check ($installText -match 'wallpaper = \(-not \[bool\]\$NoWallpaper\)') 'the decision event reports the wallpaper answer to the setup window'

'the picture on the start screen: on by default, off on request, and an earlier choice kept'
# Get-BootLogoPlan is pure, so the whole rule is tested here: the default is the absent value, which is why a run
# that states no answer must write nothing instead of writing a default over the person's choice.
Check (((Get-BootLogoPlan -Stated $true -Current $null).action -eq 'none') -and (Get-BootLogoPlan -Stated $true -Current $null).selected) 'a fresh install with the box on writes nothing: an absent value is the picture'
Check (((Get-BootLogoPlan -Stated $null -Current $null).action -eq 'keep') -and (Get-BootLogoPlan -Stated $null -Current $null).selected) 'a fresh install that states no answer writes nothing and the picture is on'
Check (((Get-BootLogoPlan -Stated $false -Current $null).action -eq 'write') -and ((Get-BootLogoPlan -Stated $false -Current $null).value -eq 0)) 'the box off writes BootLogo = 0'
Check ((Get-BootLogoPlan -Stated $false -Current 0).action -eq 'none') 'the box off over a driver that is already off writes nothing again'
$keep = Get-BootLogoPlan -Stated $null -Current 0
Check (($keep.action -eq 'keep') -and (-not $keep.selected)) 'an upgrade whose box nobody touched keeps the 0 of the installed driver'
Check ((Get-BootLogoPlan -Stated $true -Current 0).action -eq 'remove') 'the box turned back on removes the 0, so no later install writes a default over the answer'
Check ((Get-BootLogoPlan -Stated $true -Current 1).action -eq 'remove') 'a 1 written by hand is removed too: the picture is the absent value'
Check ((Get-BootLogoChoice -Stated $null -Current 0) -eq $false) 'the box of an upgrade opens on the answer the installed driver carries'
Check ((Get-BootLogoChoice -Stated $null -Current $null) -eq $true) 'the box of a fresh install opens on'
Check ((Get-BootLogoChoice -Stated $true -Current 0) -eq $true) 'a stated answer wins over the installed one'
$blState = [pscustomobject]@{ phase = 'testsigning-pending'; package_version = '1.0'; install_switches = @('NoBootLogo') }
Check (@((Get-InstallInputs -Bound @{} -State $blState -PackageVersion '1.0').switches) -contains 'NoBootLogo') 'the run after the restart leaves the picture out again'
Check (-not (@((Get-InstallInputs -Bound @{ BootLogo = $true } -State $blState -PackageVersion '1.0').switches) -contains 'NoBootLogo')) '-BootLogo on a later run of the same install puts the picture back'
$bad = $null
try { [void](Get-InstallInputs -Bound @{ NoBootLogo = $true; BootLogo = $true } -State $blState -PackageVersion '1.0') } catch { $bad = $_.Exception.Message }
Check ($bad -and $bad -match '-NoBootLogo and -BootLogo cannot be used together') "-NoBootLogo with -BootLogo is a usage error ($bad)"
Check (($installText -match '\[switch\]\$BootLogo\b') -and ($installText -match '\[switch\]\$NoBootLogo\b')) 'install.ps1 takes -BootLogo and -NoBootLogo'
Check (-not ($script:InstallSwitches -contains 'BootLogo')) '-BootLogo is not saved itself: it only clears the saved -NoBootLogo'
Check ($installText -match 'Set-BootLogoChoice -Stated \$bootLogoStated') 'the install applies the start-screen answer'
Check ($installText -match '(?s)boot_logo = \$\(\$blr = Read-BootLogoReadings [^\r\n]*\r?\n\s+Get-BootLogoChoice -Stated \$bootLogoStated -Current \$blr\.current -Legacy \$blr\.legacy\)') 'the decision event reports the start-screen answer to the setup window (BD-191: the state override, else the earlier top-level value)'
# The driver reads an absent BootLogo as on, so the installer must never list it among the values it writes by
# default: a default of 1 would be written over a 0 the person chose, and a default of 0 would turn the picture off.
Check (-not ([IO.File]::ReadAllText((Join-Path $Installer 'registry-defaults.json'))).Contains('BootLogo')) 'BootLogo is not in registry-defaults.json: its default is the absent value'
Check (([IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))) -match 'Remove-ItemProperty -LiteralPath \$script:ParametersKey -Name BootLogo') 'the uninstall removes the start-screen choice'

'which Windows this driver is made for: n-2, and a line instead of a refusal'
# Get-WindowsSupportFindings is pure, so every version, channel and edition is tested here and none of them needs a
# PC of its own. The severities are the whole contract: only 'fail' refuses the install.
function Get-WinIds($Findings) { return @(@($Findings) | ForEach-Object { $_.id }) }
function Get-WinSeverity($Findings, [string]$Id) { return [string](@(@($Findings) | Where-Object { $_.id -eq $Id })[0].severity) }
# The supported versions: 23H2, 24H2, 25H2, and a general build after them.
foreach ($b in 22631, 26100, 26200, 26500) {
    $w = Get-WindowsSupportFindings -Build $b -Caption 'Microsoft Windows 11 Pro'
    Check ((Get-WinIds $w.findings) -join ',' -eq 'windows.ok') "build $b is supported ($((Get-WinIds $w.findings) -join ','))"
    Check ($w.standing -eq 'supported') "build $b stands as supported"
}
# A Windows 11 below 23H2: one line that names the supported versions and advises an update, and the install goes on.
foreach ($b in 22000, 22621, 22630) {
    $w = Get-WindowsSupportFindings -Build $b -Caption 'Microsoft Windows 11 Pro' -DisplayVersion '22H2'
    Check ((Get-WinIds $w.findings) -join ',' -eq 'windows.below-supported') "build $b is a line, not a refusal ($((Get-WinIds $w.findings) -join ','))"
    Check ((Get-WinSeverity $w.findings 'windows.below-supported') -eq 'warn') "build ${b}: the line needs attention and refuses nothing"
    $d = [string]@($w.findings)[0].detail
    Check ($d -match '23H2' -and $d -match '24H2' -and $d -match '25H2') "build ${b}: the line names the supported versions ($d)"
    Check ($d -match '22631' -and $d -match '26100' -and $d -match '26200') "build ${b}: the line names their build numbers"
    Check ($d -match 'Update Windows') "build ${b}: the line advises an update"
    Check ($d -match '22H2') "build ${b}: the detail names the version this PC has"
}
# Windows 10 and older: the refusal that was there before stays as it is.
foreach ($b in 19045, 21999) {
    $w = Get-WindowsSupportFindings -Build $b -Caption 'Microsoft Windows 10 Pro'
    Check ((Get-WinIds $w.findings) -join ',' -eq 'windows.too-old') "build $b is refused ($((Get-WinIds $w.findings) -join ','))"
    Check ((Get-WinSeverity $w.findings 'windows.too-old') -eq 'fail') "build ${b}: the refusal is a failed check"
}
$w32 = Get-WindowsSupportFindings -Build 26100 -Caption 'Microsoft Windows 11 Pro' -Is64Bit $false
Check ((Get-WinIds $w32.findings) -join ',' -eq 'windows.not-x64') '32-bit Windows is refused and gets no second line'
Check ((Get-WinSeverity $w32.findings 'windows.not-x64') -eq 'fail') 'the 32-bit refusal is a failed check'
# An Insider build: a PC in the Insider programme that runs a build of its own, or a build number Microsoft has not
# released at all.
$wIns = Get-WindowsSupportFindings -Build 27891 -Caption 'Microsoft Windows 11 Pro' -SelfHostBranch 'Dev'
Check ((Get-WinIds $wIns.findings) -join ',' -eq 'windows.ok,windows.insider') "an Insider channel adds one line ($((Get-WinIds $wIns.findings) -join ','))"
Check ((Get-WinSeverity $wIns.findings 'windows.insider') -eq 'warn') 'the Insider line refuses nothing'
Check ([string](@($wIns.findings | Where-Object { $_.id -eq 'windows.insider' })[0].detail) -match 'Dev') 'the Insider line names the channel'
$wCan = Get-WindowsSupportFindings -Build 27891 -Caption 'Microsoft Windows 11 Pro'
Check ((Get-WinIds $wCan.findings) -contains 'windows.insider') 'a build at or above 27000 is an Insider build'
# The channel alone is not the signal: a PC enrolled in the Insider programme (Release Preview above all) that runs
# one of the three supported builds runs exactly what this driver is tested on, and reads nothing about Insider.
foreach ($b in 22631, 26100, 26200) {
    foreach ($branch in 'ReleasePreview', 'RP', 'Beta') {
        $wRp = Get-WindowsSupportFindings -Build $b -Caption 'Microsoft Windows 11 Pro' -SelfHostBranch $branch
        Check ((Get-WinIds $wRp.findings) -join ',' -eq 'windows.ok') "$branch on the supported build $b adds no line ($((Get-WinIds $wRp.findings) -join ','))"
    }
}
# The same enrolment on a build that is not one of them keeps the line.
$wRpOld = Get-WindowsSupportFindings -Build 22621 -Caption 'Microsoft Windows 11 Pro' -SelfHostBranch 'ReleasePreview'
Check ((Get-WinIds $wRpOld.findings) -join ',' -eq 'windows.below-supported,windows.insider') "an enrolled PC on build 22621 reads both lines ($((Get-WinIds $wRpOld.findings) -join ','))"
# Negative control: 26300 is a build a tester had (BD-125), not an Insider build, and no line is added for it.
$w26300 = Get-WindowsSupportFindings -Build 26300 -Caption 'Microsoft Windows 11 Pro'
Check ((Get-WinIds $w26300.findings) -join ',' -eq 'windows.ok') "build 26300 adds no line ($((Get-WinIds $w26300.findings) -join ','))"
# An edition adds no line of its own: the build decides, and the one line that is there names the edition.
foreach ($caption in 'Microsoft Windows 11 Enterprise LTSC', 'Microsoft Windows 11 IoT Enterprise LTSC', 'Microsoft Windows 11 Pro') {
    $w = Get-WindowsSupportFindings -Build 26100 -Caption $caption
    Check ((Get-WinIds $w.findings) -join ',' -eq 'windows.ok') "$caption adds no line ($((Get-WinIds $w.findings) -join ','))"
    Check ([string]$w.findings[0].detail -match [regex]::Escape($caption)) "the line names $caption"
}
Check ($installText -notmatch 'windows\.ltsc') 'the preflight has no line for an edition'
# A refused Windows gets the refusal alone: nothing is going to be installed there.
$wOld = Get-WindowsSupportFindings -Build 19045 -Caption 'Microsoft Windows 10 Enterprise LTSC' -SelfHostBranch 'Beta'
Check ((Get-WinIds $wOld.findings) -join ',' -eq 'windows.too-old') "an old Windows is refused once ($((Get-WinIds $wOld.findings) -join ','))"
# Both lines at once, on one PC: the Install button is not held back by either.
$wBoth = Get-WindowsSupportFindings -Build 22621 -Caption 'Microsoft Windows 11 Enterprise LTSC' -SelfHostBranch 'Beta'
Check ((Get-WinIds $wBoth.findings) -join ',' -eq 'windows.below-supported,windows.insider') "both lines together ($((Get-WinIds $wBoth.findings) -join ','))"
Check (@(@($wBoth.findings) | Where-Object { $_.severity -eq 'fail' }).Count -eq 0) 'neither of the two lines refuses the install'
# The running PC reads the same way (this PC is a supported or a newer Windows).
$wHere = Get-WindowsSupportState
Check ($wHere -and $wHere.build -gt 0) "the running PC reads its own standing: $($wHere.standing), build $($wHere.build)"
Check (@(@($wHere.findings) | Where-Object { $_.severity -eq 'fail' }).Count -eq 0) 'this PC is not refused by the policy'
# install.ps1's side: the ids, and no refusal for the two information lines.
foreach ($id in 'windows.below-supported', 'windows.insider') {
    Check ($installText -match "Add-Check '[^']+' 'warn' \`$f\.detail '$([regex]::Escape($id))'") "the preflight states $id as a line that needs attention"
    Check ($installText -notmatch "'fail'[^\r\n]*'$([regex]::Escape($id))'") "the preflight does not refuse $id"
}
foreach ($id in 'windows.not-x64', 'windows.too-old') {
    Check ($installText -match "Add-Check 'Windows' 'fail' \`$f\.detail '$([regex]::Escape($id))'") "the preflight still refuses $id"
}
# A finding id the preflight's list does not know keeps its own severity: a line that refuses the install must not
# read as a passed check because the list was not extended with it.
$winDefault = [regex]::Match($installText, "(?s)default \{\s*\r?\n\s*if \(\[string\]\`$f\.severity -eq 'fail'\).{0,400}?\n\s*\}")
Check ($winDefault.Success -and $winDefault.Value -match "Add-Check 'Windows' 'fail'" -and $winDefault.Value -match "Add-Check 'Windows' 'warn'") 'an unknown Windows finding keeps its severity in the preflight'
Check ($installText -notmatch "default \{ Add-Check 'Windows' 'ok' \`$f\.detail 'windows\.ok' \}") 'nothing turns an unknown Windows finding into a passed check'
Check ($installText -match '\$win = Get-WindowsSupportState -Os \$os') 'the preflight asks the one place that decides'
Check ($installText -notmatch '\$build -lt 22000') 'no version rule is left in install.ps1 itself'

'the installer and the uninstaller ask nothing'
# The function that asked is gone from the engine, so a new question cannot be added by calling it, and no script of
# the installer calls one.
$common = [IO.File]::ReadAllText((Join-Path $Installer 'common.ps1'))
Check ($common -notmatch 'function Read-Confirmation') 'the engine has no function that asks the user a question'
foreach ($name in 'install.ps1', 'uninstall.ps1', 'common.ps1', 'components.ps1', 'prepare-offline.ps1', 'system-tuning.ps1') {
    $text = [IO.File]::ReadAllText((Join-Path $Installer $name))
    Check ($text -notmatch '(?m)^[^#]*Read-Confirmation') "$name asks no question"
}
# The two scripts a person starts: neither stops for an answer. (components.ps1 still offers the console install its
# list of extras and models, with a default on Enter: that is a choice between good outcomes, not a permission.)
foreach ($name in 'install.ps1', 'uninstall.ps1') {
    $text = [IO.File]::ReadAllText((Join-Path $Installer $name))
    Check ($text -notmatch '(?m)^[^#]*Read-Host') "$name reads no answer from the console"
}
$uninstall = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
Check ($uninstall -match 'Wait-RestartCountdown -Seconds \$script:RestartCountdownSeconds') 'the uninstaller restarts after the same visible countdown as the installer'
Check ($uninstall -match '-KeepTestSigning') 'test signing goes off again by itself, and a switch leaves it on'
Check ($uninstall -match "Join-Path \`$dataRoot 'setup'") 'the uninstaller removes what a single-file setup unpacked'

'[BD-138] elapsed boot stamps and the actual verify report writer, without running install.ps1'
$firstTick = Get-BootElapsedMilliseconds
$timedWitness = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'verify'
$lastTick = Get-BootElapsedMilliseconds
Check ($timedWitness.record.boot_elapsed_ms -is [long] -and $timedWitness.record.boot_elapsed_ms -ge $firstTick -and $timedWitness.record.boot_elapsed_ms -le $lastTick) 'BD-138 writer records monotonic milliseconds since boot'
$stamped = Get-RunningReleaseWitness -Manifest $m -ManifestSha256 $msha -Reading $reading -Boot $boot -RecordedBy 'verify' -BootElapsedMs 2000
foreach ($elapsed in 1000, 2000, 3000, $null, -1, '1000') {
    $action = [pscustomobject]@{ mutation_boot_id = $boot.boot_id; mutation_utc = '2020-01-01T00:00:00Z'; mutation_boot_elapsed_ms = $elapsed }
    $answer = Test-RunningReleaseWitness -Witness $stamped.record -Boot $boot -Reply '0x000700C7' -State $action
    Check ($answer.valid -eq ($elapsed -is [int] -and $elapsed -eq 1000)) "BD-138 mutation order uses uptime, not the earlier UTC: $elapsed"
}
$legacyWitness = $stamped.record | ConvertTo-Json | ConvertFrom-Json
$legacyWitness.PSObject.Properties.Remove('boot_elapsed_ms')
Check (-not (Test-RunningReleaseWitness -Witness $legacyWitness -Boot $boot -Reply '0x000700C7' -State ([pscustomobject]@{ mutation_boot_id = $boot.boot_id; mutation_boot_elapsed_ms = 1000 })).valid) 'BD-138 legacy witness cannot survive a same-boot mutation by wall time'

# Load only the production function's AST. Dot-sourcing the installer itself would be a host installation.
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $Installer 'install.ps1'), [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw 'install.ps1 did not parse' }
$writer = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Write-VerifyReport' }, $false)
if (-not $writer) { throw 'Write-VerifyReport not found' }
. ([scriptblock]::Create($writer.Extent.Text))
$script:StateDir = Join-Path $work 'bd138'
$InstallRoot = Join-Path $work 'bd138-install'
$script:Manifest = [pscustomobject]@{ name = 'test'; version = 'test'; kmd_abi = '0x000700C7' }
$script:VerifyManifestSha256 = 'A' * 64
$script:VerifyManifestSource = 'install-root'
$script:VerifyComplete = $true; $script:DryRunMode = $false
$script:BootIdentity = [ordered]@{ boot_id = 9; boot_utc = '2026-10-13T01:00:00Z' }
$before = Get-BootElapsedMilliseconds
Write-VerifyReport @([pscustomobject]@{ check = 'test'; pass = $true; detail = 'synthetic' })
Write-VerifyReport @([pscustomobject]@{ check = 'test'; pass = $false; detail = 'synthetic' })
$after = Get-BootElapsedMilliseconds
$reports = @(Get-ChildItem -LiteralPath (Join-Path $script:StateDir 'verify') -Filter 'verify-*.json')
Check ($reports.Count -eq 2) 'BD-138 separate report files survive successive writes'
foreach ($file in $reports) {
    $savedReport = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
    Check ($savedReport.boot_id -eq 9 -and $null -ne $savedReport.boot_elapsed_ms -and $savedReport.boot_elapsed_ms -ge $before -and $savedReport.boot_elapsed_ms -le $after) 'BD-138 serialized report carries boot and uptime within the writing interval'
    Check ($file.Name -match '^verify-\d{8}T\d{9}Z-[a-f0-9]{32}\.json$') 'BD-138 report filename includes a collision-resistant suffix'
}
$script:state = [pscustomobject]@{ schema = 1 }
Set-MutationRecord
Check ($script:state.mutation_boot_elapsed_ms -is [long] -and $script:state.mutation_boot_elapsed_ms -ge $after) 'BD-138 mutation writer records uptime too'

# The secure processor function 1022:143E (facts M957, M958): no function and an unbound function are information,
# a bound service is a warning with its remedy, and verify never fails on it.
$pspNone = Get-PspFunctionVerdict -Readings @()
Check ($pspNone.level -eq 'info' -and $pspNone.text -match 'not a BC-250') 'PSP function: no 1022:143E function is information'
$pspFree = Get-PspFunctionVerdict -Readings @([pscustomobject]@{ instance = 'PCI\VEN_1022&DEV_143E&SUBSYS_00000000&REV_00\4&1'; status = 'Error'; problem = 'CM_PROB_FAILED_INSTALL'; service = $null })
Check ($pspFree.level -eq 'info' -and $pspFree.text -match 'no driver is bound' -and $pspFree.text -match 'CM_PROB_FAILED_INSTALL') 'PSP function: the unbound function of the lab (M957) is information with its status'
$pspBound = Get-PspFunctionVerdict -Readings @([pscustomobject]@{ instance = 'PCI\VEN_1022&DEV_143E&SUBSYS_00000000&REV_00\4&1'; status = 'OK'; problem = ''; service = 'amdpsp' })
Check ($pspBound.level -eq 'warn' -and $pspBound.text -match 'service amdpsp' -and $pspBound.text -match 'Remedy:') 'PSP function: a bound service is a warning that names the service and the remedy'
# A modified BIOS declares the PSP as an ACPI device ("AMD PSP 3.0 Device") that amdpsp binds, while the PCI function
# stays without a driver: still a second PSP client on a BC-250, so a warning.
$pspAcpi = Get-PspFunctionVerdict -Readings @(
    [pscustomobject]@{ instance = 'PCI\VEN_1022&DEV_143E&SUBSYS_00000000&REV_00\4&1'; name = 'AMD PSP Device'; status = 'Error'; problem = 'CM_PROB_FAILED_INSTALL'; service = $null },
    [pscustomobject]@{ instance = 'ACPI\AMDI0030\0'; name = 'AMD PSP 3.0 Device'; status = 'OK'; problem = ''; service = 'amdpsp' })
Check ($pspAcpi.level -eq 'warn' -and $pspAcpi.text -match "ACPI device 'AMD PSP 3\.0 Device', service amdpsp") 'PSP function: an ACPI PSP device bound on a BC-250 is a warning that names the bus'
# Another AMD computer (no 1022:143E) with its PSP driver bound: normal there, information only.
$pspOther = Get-PspFunctionVerdict -Readings @([pscustomobject]@{ instance = 'PCI\VEN_1022&DEV_15C7&SUBSYS_00000000&REV_00\4&2'; name = 'AMD PSP 11.0 Device'; status = 'OK'; problem = ''; service = 'amdpsp' })
Check ($pspOther.level -eq 'info' -and $pspOther.text -match 'not a BC-250' -and $pspOther.text -match 'normal') 'PSP function: a bound PSP driver on another AMD computer is information'
Check ((Test-PspDeviceRow 'ACPI\AMDI0030\0' 'AMD PSP 3.0 Device' '') -and (Test-PspDeviceRow 'ROOT\X\0' 'x' 'amdpsp') -and -not (Test-PspDeviceRow 'PCI\VEN_1022&DEV_1630\3&1' 'PCI standard host CPU bridge' 'pci')) 'PSP rows: matched by hardware id, service or name, and nothing else'
Check ($verify -match "Get-PspFunctionVerdict -Readings \(Read-PspFunctionState\)" -and $verify -match "Add-Warning 'secure processor'" -and $verify -notmatch "Add-Result 'secure processor'") 'verify reads the PSP function and never fails on it'
Check ($commonText -match "PspFunctionHardwareId = 'PCI\\VEN_1022&DEV_143E'") 'the PSP check matches the hardware id 1022:143E'

# BD-093: a run that ends at a restart boundary never exits 0. 3010 when the restart did not start, 1641 when the engine
# started it; every other code and outcome stays as given.
"BD-093 exit code of a restart boundary"
Check ((Get-EngineExitCode 0 'restart-required' ([ordered]@{ required = $true; started = $false })) -eq 3010) 'restart-required, not started: 3010'
Check ((Get-EngineExitCode 0 'restart-required' ([ordered]@{ required = $true; started = $true })) -eq 1641) 'restart-required, started by the engine: 1641'
Check ((Get-EngineExitCode 0 'restart-required' $null) -eq 3010) 'restart-required with no restart record: 3010, never 0'
Check ((Get-EngineExitCode 5 'restart-required' ([ordered]@{ required = $true; started = $false })) -eq 5 -and (Get-EngineExitCode 7 'restart-required' $null) -eq 7) 'restart-required 5 and 7 keep their codes'
Check ((Get-EngineExitCode 0 'verified' $null) -eq 0 -and (Get-EngineExitCode 0 'completed' $null) -eq 0 -and (Get-EngineExitCode 0 'already' $null) -eq 0 -and (Get-EngineExitCode 6 'failed' $null) -eq 6) 'other outcomes keep their codes'
$installText = [IO.File]::ReadAllText((Join-Path $Installer 'install.ps1'))
$engineText = [IO.File]::ReadAllText((Join-Path $Installer 'engine.ps1'))
Check ($engineText -match '\$Code = Get-EngineExitCode -Code \$Code -Outcome \$Outcome -Restart \$restart' -and $installText -match "\`$script:EngineRestart\['started'\] = \`$true") 'Exit-Engine maps the code in one place; Request-Restart records a restart it started'
$uninstallText = [IO.File]::ReadAllText((Join-Path $Installer 'uninstall.ps1'))
# The repository keeps uninstall.cmd in installer\; a package puts it one level up, at the package root.
$uninstallCmdPath = @((Join-Path $Installer 'uninstall.cmd'), (Join-Path (Split-Path $Installer) 'uninstall.cmd')) |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
$uninstallCmd = if ($uninstallCmdPath) { [IO.File]::ReadAllText($uninstallCmdPath) } else { '' }
Check ((Get-RestartExitCode -Started $false) -eq 3010 -and (Get-RestartExitCode -Started $true) -eq 1641 -and
    $uninstallText -match 'exit \(Get-RestartExitCode -Started \$restartStarted\)\s*$' -and $uninstallText -notmatch "(?m)^exit 0\s*\z" -and
    ($uninstallCmd -match 'exit /b %AMDGPU_WDDM_EXIT%' -or ($uninstallCmd -match 'AMDGPU_WDDM_EXIT' -and $uninstallCmd -match 'exit /b %%E'))) 'uninstall ends with the restart code, and uninstall.cmd passes it on'

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
if ($fail) { "$fail check(s) failed"; exit 1 }
'all checks passed'
exit 0
