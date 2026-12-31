# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and test-signs bc250kmd (the M3 display-only miniport) without Visual Studio project files.
#
#   pwsh driver\kmd\build.ps1 -Kits P:\BC-250\toolchain\nuget -Out P:\BC-250\scratch\build\bc250kmd
#
# Output: <Out>\package\{bc250kmd.sys, bc250kmd.inf, bc250kmd.cat, bc250-lab-test.cer}
#
# With -UmdStub <directory holding bc250umd.dll> a SECOND package is written next to the first, for the second
# run of M7 stage A: the same signed .sys, the stub DLL, and an INF generated from the repository's with the
# UserModeDriverName block live. Build the DLL first:
#
#   pwsh driver\umd-stub\build.ps1 -Kits ... -Out P:\BC-250\scratch\build\bc250umd
#   pwsh driver\kmd\build.ps1     -Kits ... -Out P:\BC-250\scratch\build\bc250kmd `
#                                 -UmdStub P:\BC-250\scratch\build\bc250umd
#
# Output: <Out>\package-umd\{bc250kmd.sys, bc250umd.dll, bc250kmd.inf, bc250kmd.cat, bc250-lab-test.cer}
#
# The two packages must carry the same driver, or the second run measures two changes instead of one, so the
# .sys is copied from the first package after it is signed and both SHA256 hashes are printed at the end.

param(
    [Parameter(Mandatory)][string]$Kits,
    [Parameter(Mandatory)][string]$Out,
    [string]$UmdStub = '',
    [string]$KitVersion = '10.0.26100.0',
    [string]$FirmwareDir,
    # BD-166: the release version this driver is built for, for example 0.7.216.102-tester.31. With it the driver
    # carries a version resource compiled from driver\kmd\bc250kmd.rc, so Windows and a game read a real file
    # version instead of 0.0.0.0 (Counter-Strike 2 refuses an AMD driver below 30.0.14023.1009). The numbers come
    # from tools\build\versionstamp.py, the one mapping the release gate checks against, and never from here.
    # Without it the driver links as before and carries no resource: a gate or a bench build has no release to
    # name, and inventing one here would be a second source of the number.
    [string]$PackageVersion = '',
    [ValidateSet('release', 'lab')][string]$Flavour = 'release',
    [string]$CertSubject = 'CN=BC-250 lab test signing',
    [switch]$ExportCommandsOnly,
    [switch]$CompileOnly,           # compile and link, no quality gates, no catalog, no signature (a gate)
    [switch]$Lab,                   # Compatibility alias for -Flavour lab (-Lab:$false means release).
                                    # When both are explicit they must agree. Flavour alone controls the build.
    [string]$QualityWorkspace = '',
    [string]$WddmLevel = '',        # lab flavour only: /DBC250_WDDM_LEVEL for a fixed bisection image, e.g. 0x2400
    [string]$PhoenixLib = '',       # optional prebuilt nagi_phoenix.lib; built under <Out>\phoenix-lib when omitted
    [switch]$PhoenixPackage,        # lab flavour only: build sibling <Out>\package-phoenix with Phoenix INF + 11 blobs
    [string]$PhoenixUmdDir = '',    # lab flavour only: directory with Phoenix UMD subdirs (desktop, d3d11, d3d12, vulkan)
    [string]$ControlSource = ''     # one more source, with a function nothing calls, for tools\quality\kmd_unreached.py
)

$ErrorActionPreference = 'Stop'
# Resolve before tool discovery or output cleanup: a contradictory request must not touch an earlier build.
# Keep -Lab-only callers, including compile/export gates, but give the compiler, resource and byte gate one value.
if ($PSBoundParameters.ContainsKey('Lab')) {
    $aliasFlavour = if ($Lab) { 'lab' } else { 'release' }
    if ($PSBoundParameters.ContainsKey('Flavour') -and $Flavour -ne $aliasFlavour) {
        throw 'Conflicting -Flavour and -Lab values; use -Flavour alone or an agreeing -Lab alias'
    }
    $Flavour = $aliasFlavour
}
$Flavour = $Flavour.ToLowerInvariant()
if ($Flavour -eq 'lab' -and -not $PackageVersion -and -not ($CompileOnly -or $ExportCommandsOnly)) {
    throw '-Flavour lab needs -PackageVersion for a package build; compile/export-only gates may omit it'
}
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$pkg = Join-Path $Out 'package'
$obj = Join-Path $Out 'obj'
if ((-not $ExportCommandsOnly) -and (Test-Path $obj)) { Remove-Item "$obj\*.obj" -Force -ErrorAction SilentlyContinue }
# The debug information of an earlier build goes with the objects. /Brepro puts a hash of the debug
# information in the image, and cl appends to an existing cl.pdb instead of writing a fresh one, so a
# second build into the same directory lays that information out differently and the image changes
# although no source did. Measured 2026-10-06 on one head: a clean directory gives
# E440D4D7..., a second build into it 4A294E0D..., a third 698169EC... The package build of the respin
# removes its whole output directory first, which is why its driver reproduces; a caller that does not
# would get a different hash from the same sources, and the reproducibility claim of
# docs/archive/design/reproducible-builds.md would be about the directory instead of the source.
if (-not $ExportCommandsOnly) {
    Remove-Item "$obj\cl.pdb", "$obj\*.ilk", "$Out\bc250kmd.pdb", "$Out\bc250kmd.map" `
        -Force -ErrorAction SilentlyContinue
}
New-Item -ItemType Directory -Force $pkg, $obj | Out-Null

function Invoke-Tool([string]$exe, [string[]]$argv) {
    & $exe @argv | ForEach-Object { if ($_ -notmatch '^\s*$|^Microsoft|^Copyright|^\S+\.c$|^Generating Code') { Write-Host "  $_" } }
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $exe) failed ($LASTEXITCODE)" }
}

# The second run's INF, generated from the repository's so that the two cannot drift. The repository INF is never
# modified. Two markers, both documented in bc250kmd.inf itself:
#
#   ;@UMD <line>            enabled here (the prefix is removed)
#   <line> ;@PLAIN-ONLY     disabled here (a ';' is put in front)
#
# It throws rather than write a package quietly missing the UserModeDriverName block, because such a package is
# byte for byte the first run's experiment while claiming to be the second one - the one failure mode of this
# whole switch that would not announce itself on the lab machine. Hence the checks against the RESULT below, not
# only against the markers: what matters is what came out, not that something was substituted.
function Write-UmdInf([string]$Source, [string]$Target) {
    $enabled = 0
    $disabled = 0
    $bumped = ''
    $lines = Get-Content -LiteralPath $Source | ForEach-Object {
        if ($_ -match '^;@UMD ?(.*)$') { $enabled++; $Matches[1] }
        # Same hardware id, same date, same version: on such a tie Windows keeps the driver it already has, and
        # run 2 would quietly be run 1 with a second package in the store. The last field goes up by one here, so
        # that the run 2 package outranks the plain one and the device's driver version says which run it is.
        elseif ($_ -match '^(DriverVer\s*=\s*[\d/]+,\d+\.\d+\.\d+\.)(\d+)\s*$') { $bumped = $Matches[1] + ([int]$Matches[2] + 1); $bumped }
        elseif ($_ -match ';@PLAIN-ONLY\s*$') { $disabled++; ";$_" }
        else { $_ }
    }
    if ($enabled -eq 0) { throw "$Source has no ;@UMD lines: the stage A run 2 block is gone or was renamed" }
    if ($disabled -eq 0) { throw "$Source has no ;@PLAIN-ONLY lines: the plain CopyFiles line is gone or was renamed" }
    if ($bumped -eq '') { throw "$Source has no DriverVer line of the form date,a.b.c.d: the run 2 package would tie with the plain one" }
    $text = $lines -join "`r`n"
    foreach ($want in '(?m)^\s*HKR,,\s*UserModeDriverName\b', '(?m)^\s*CopyFiles\s*=\s*Bc250_Files,\s*Bc250_UmdFiles\b',
                      '(?m)^\s*\[Bc250_UmdFiles\]', '(?m)^\s*bc250umd\.dll\s*=\s*1\b', '(?m)^\s*Bc250_UmdFiles\s*=\s*11\b') {
        if ($text -notmatch $want) { throw "the generated INF does not match $want : the markers in $Source moved" }
    }
    if ($text -match '(?m)^\s*CopyFiles\s*=\s*Bc250_Files\s*(;.*)?$') { throw 'the generated INF still copies only Bc250_Files' }
    # utf8NoBOM, which is how it was read: ascii would turn a proverb in a comment into question marks.
    Set-Content -LiteralPath $Target -Value ($text + "`r`n") -Encoding utf8NoBOM -NoNewline
    Write-Host "  bc250kmd.inf generated: $enabled lines enabled, $disabled commented out, $($bumped -replace '\s+', ' ')"
}

function Get-InfSourceDisksFiles([string]$InfText) {
    $m = [regex]::Match($InfText, '(?ims)^\[SourceDisksFiles\]\s*\r?\n(.*?)(?=\r?\n\[|\z)')
    if (-not $m.Success) { throw 'Could not locate [SourceDisksFiles] section in INF' }
    $entries = @()
    foreach ($rawLine in ($m.Groups[1].Value -split '\r?\n')) {
        $line = ($rawLine -replace ';.*$', '').Trim()
        if (-not $line) { continue }
        if ($line -match '^([^=\s]+)\s*=\s*(.+)$') {
            $fileName = $Matches[1].Trim().Trim('"')
            $parts = @($Matches[2] -split ',')
            $subDir = if ($parts.Count -ge 2) { $parts[1].Trim().Trim('"').Trim('\', '/') } else { '' }
            $relPath = if ($subDir) { Join-Path $subDir $fileName } else { $fileName }
            $entries += [pscustomobject]@{ FileName = $fileName; SubDir = $subDir; RelativePath = $relPath }
        }
    }
    return $entries
}

function Format-PhoenixLabInf([string]$SourceText, [string]$BaseInfPath, [string]$Version) {
    $verStamp = if ($Version) { $Version -replace '-.*$', '' } else { '0.7.216.125' }
    $labVer = if ($verStamp -match '^(\d+)\.(\d+\.\d+\.\d+)$') { "40.$($Matches[2])" } else { '40.7.216.125' }
    $dateStr = (Get-Date).ToString('MM/dd/yyyy', [Globalization.CultureInfo]::InvariantCulture)
    $phxInf = $SourceText
    $phxInf = [regex]::Replace($phxInf, '(?m)^DriverVer\s*=[^\r\n]*', "DriverVer   = $dateStr,$labVer")
    $phxInf = [regex]::Replace($phxInf, '(?m)^PackageProductVersion\s*=[^\r\n]*', "PackageProductVersion = `"$verStamp`"")

    # Idempotent state-catalog and defaults injection: M5 bc250kmd_phoenix.inf already carries
    # these directives and [AmdgpuStateDefaults] statically, whereas M4 templates omitted them.
    if ($phxInf -notmatch '(?mi)^\s*amdgpu-state\.bin\s*=\s*1\b') {
        $phxInf = [regex]::Replace($phxInf, '(?mi)^(\s*bc250kmd\.sys\s*=\s*1[^\r\n]*\r?\n)', "`$1amdgpu-state.bin = 1`r`n", 1)
    }
    if ($phxInf -notmatch '(?mi)^\s*amdgpu-state\.bin\s*(?:;[^\r\n]*)?\r?$') {
        $phxInf = [regex]::Replace($phxInf, '(?mi)^(\s*bc250kmd\.sys\s*(?:;[^\r\n]*)?\r?\n)', "`$1amdgpu-state.bin`r`n", 1)
    }
    if ($phxInf -notmatch '(?mi)^\s*HKR\s*,\s*,\s*AmdgpuStateCatalog\b') {
        $phxInf = [regex]::Replace($phxInf, '(?mi)^(\s*HKR\s*,\s*,\s*NagiFamily\b[^\r\n]*\r?\n)', "`$1HKR,, AmdgpuStateCatalog, 0x00000000, `"%13%\amdgpu-state.bin`"`r`n", 1)
    }

    $svcMatch = [regex]::Match($phxInf, '(?ims)^\[Phoenix_Service\]\s*\r?\n.*?(?=\r?\n\[|\z)')
    if (-not $svcMatch.Success) { throw 'Could not locate [Phoenix_Service] in Phoenix INF' }
    $svcSection = $svcMatch.Value
    $needsLabAccessRecord = $false
    if ($svcSection -notmatch '(?mi)^\s*AddReg\s*=.*\bAmdgpuStateDefaults\b') {
        if ($svcSection -match '(?mi)^\s*AddReg\s*=') {
            $newSvcSection = [regex]::Replace($svcSection, '(?mi)^(\s*AddReg\s*=\s*[^\r\n]+)', '$1, AmdgpuStateDefaults', 1)
        } else {
            $newSvcSection = [regex]::Replace($svcSection, '(?mi)^(\s*ServiceBinary\s*=[^\r\n]*)', "`$1`r`nAddReg         = AmdgpuStateDefaults, Phoenix_LabAccessRecord", 1)
            $needsLabAccessRecord = $true
        }
        $phxInf = $phxInf.Substring(0, $svcMatch.Index) + $newSvcSection + $phxInf.Substring($svcMatch.Index + $svcMatch.Length)
    }

    if ($needsLabAccessRecord -and ($phxInf -notmatch '(?mi)^\[Phoenix_LabAccessRecord\]\s*\r?$')) {
        $labRecBlock = "[Phoenix_LabAccessRecord]`r`nHKR,Parameters\DefaultsV2,LabAccessRecord,0x00010001,1"
        $phxInf = $phxInf.TrimEnd() + "`r`n`r`n" + $labRecBlock + "`r`n"
    }
    if ($phxInf -notmatch '(?mi)^\[AmdgpuStateDefaults\]\s*\r?$') {
        $baseInf = Get-Content -LiteralPath $BaseInfPath -Raw
        $defaultsMatch = [regex]::Match($baseInf, '(?ms)^\[AmdgpuStateDefaults\]\r?\n.*?(?=\r?\n\[|\z)')
        if (-not $defaultsMatch.Success) { throw "Could not extract [AmdgpuStateDefaults] from $BaseInfPath" }
        $defaultsBlock = $defaultsMatch.Value.TrimEnd()
        $phxInf = $phxInf.TrimEnd() + "`r`n`r`n" + $defaultsBlock + "`r`n"
    }

    if ([regex]::Matches($phxInf, '(?mi)^\s*amdgpu-state\.bin\s*=\s*1\b').Count -ne 1) {
        throw 'Generated Phoenix INF must contain exactly one amdgpu-state.bin = 1 entry in [SourceDisksFiles]'
    }
    if ([regex]::Matches($phxInf, '(?mi)^\s*amdgpu-state\.bin\s*(?:;[^\r\n]*)?\r?$').Count -ne 1) {
        throw 'Generated Phoenix INF must contain exactly one amdgpu-state.bin copy entry'
    }
    if ([regex]::Matches($phxInf, '(?mi)^\s*HKR\s*,\s*,\s*AmdgpuStateCatalog\b').Count -ne 1) {
        throw 'Generated Phoenix INF must contain exactly one AmdgpuStateCatalog registry directive'
    }
    if ([regex]::Matches($phxInf, '(?mi)^\[AmdgpuStateDefaults\]\s*\r?$').Count -ne 1) {
        throw 'Generated Phoenix INF must contain exactly one [AmdgpuStateDefaults] section'
    }
    $svcCheck = [regex]::Match($phxInf, '(?ims)^\[Phoenix_Service\]\s*\r?\n.*?(?=\r?\n\[|\z)')
    if (-not $svcCheck.Success -or [regex]::Matches($svcCheck.Value, '(?mi)^\s*AddReg\s*=.*\bAmdgpuStateDefaults\b').Count -ne 1) {
        throw 'Generated Phoenix INF [Phoenix_Service] must reference AmdgpuStateDefaults in exactly one AddReg directive'
    }
    return $phxInf
}

$env:INCLUDE = ''; $env:LIB = ''
. (Join-Path $here '..\..\tools\quality\kmd-build-context.ps1')
$sources = @(Get-OrdinalBuildFiles (Join-Path $here '*.c'))
# M4, M5: AMD's imported code and the shim it compiles against (ADR 0002). Same flags; the imports get the warning
# disables documented in driver\amdgpu-import\PROVENANCE.md, from the build line, never by editing them.
$repo = Split-Path (Split-Path $here)
# The board identity is one source for the miniport, the EFI stage and the TPM core, so it lives in
# driver\common\board. The miniport compiles it from there. Its directory is on the include path of the two groups
# below, because board_memory_identity.c includes the header by name.
$sources += Join-Path $repo 'driver\common\board\board_identity.c'
# The gate of unreached functions adds one source whose function nothing calls. A build that keeps that function in
# the image drops nothing, so the gate cannot judge it. No other caller passes this.
if ($ControlSource) {
    if (-not $CompileOnly) { throw '-ControlSource belongs to a gate build (-CompileOnly)' }
    if (-not (Test-Path -LiteralPath $ControlSource)) { throw "-ControlSource not found: $ControlSource" }
    $sources += (Resolve-Path -LiteralPath $ControlSource).Path
}
if ((-not $CompileOnly) -and (-not $ExportCommandsOnly)) {
    $packageContext = Resolve-Bc250PackageContext -Repo $repo -Kits $Kits -QualityWorkspace $QualityWorkspace
    $QualityWorkspace = $packageContext.workspace
    $packageContext | ConvertTo-Json | Set-Content (Join-Path $Out 'package-context.json') -Encoding utf8
}
$shimInc = @("/I$repo\driver\shim\include", "/I$repo\driver\common\board", "/I$repo\driver\contract\third_party", "/I$repo\driver\contract\uapi-shim", "/I$repo\driver\amdgpu-import", "/I$repo\third_party\linux-amdgpu", "/I$repo\third_party\libdrm", '/DBC250_SHIM_KERNEL')
$shimSources = @("$repo\driver\shim\shim.c", "$repo\driver\shim\bc250_gmc.c", "$repo\driver\shim\bc250_gart.c", "$repo\driver\shim\bc250_pte.c", "$repo\driver\shim\bc250_psp.c", "$repo\driver\shim\bc250_uma.c")
$shimSources += @("$repo\driver\shim\bc250_ddc.c", "$repo\driver\shim\bc250_dual_mode.c")
$shimSources += @("$repo\driver\shim\bc250_hdmi_audio.c")
$shimSources += @('bc250_atom_image.c', 'bc250_atom_preflight.c', 'bc250_atom.c', 'bc250_atom_firmware.c') | ForEach-Object { "$repo\driver\shim\$_" }
$shimSources += @("$repo\driver\shim\bc250_hdmi_link.c")
$shimSources += @('bc250_hpd.c','bc250_dp_train.c','bc250_dp_pcon.c','bc250_dp_dsc.c','bc250_dsc_pps.c','bc250_dp_cec.c','bc250_dp_phy.c','bc250_sink.c','bc250_optc.c','bc250_link_atom.c') | ForEach-Object { "$repo\driver\shim\$_" }
$shimSources += @("$repo\driver\shim\bc250_dp_stream.c", "$repo\driver\shim\bc250_hdr_packet.c", "$repo\driver\shim\bc250_vrr_packet.c")
$shimSources += @("$repo\driver\shim\bc250_scaler_buffer.c")
$shimSources += @('bc250_scaler_geometry.c','bc250_scaler_filter.c','bc250_scaler_plan.c') | ForEach-Object { "$repo\driver\shim\$_" }
$shimSources += @("$repo\driver\shim\bc250_link_regs.c", "$repo\driver\shim\bc250_dml201.c",
    "$repo\driver\shim\bc250_dcn201_pipe.c")
# M5 second part: amdgpu's gfx/SDMA bring-up transcribed against AMD's imported tables. C4245: AMD's PACKET3() in the
# imported nvd.h is a signed int with bit 31 set (driver\shim\README.md).
# M6: bc250_ih.c, the interrupt ring (navi10_ih.c), is in this group for its include path.
$shimGfxSources = @('bc250_ring.c', 'bc250_gfx.c', 'bc250_wave.c', 'bc250_sdma.c', 'bc250_sdma_copy.c', 'bc250_sdma_paging.c', 'bc250_sdma_virtual_ptes.c', 'bc250_nbio.c', 'bc250_irq.c', 'bc250_ih.c', 'bc250_dispatch.c', 'bc250_clock.c', 'bc250_smu.c', 'bc250_cu_mode.c', 'bc250_dpm.c', 'bc250_dpm_ss.c', 'bc250_hwmon.c', 'bc250_fan.c', 'bc250_cpu.c', 'bc250_smu_metrics.c', 'bc250_oc.c') | ForEach-Object { "$repo\driver\shim\$_" }
# Named, not globbed: only what this driver runs is compiled into it.
$importSources = @('gfxhub_v2_0.c', 'mmhub_v2_0.c', 'cyan_skillfish_reg_init.c', 'psp_v11_0_8.c') | ForEach-Object { "$repo\driver\amdgpu-import\$_" }
Write-Host 'compile'
$clFlags = @('/nologo', '/c', '/kernel', '/GS-', '/W4', '/WX', '/we4013', '/we4020', '/we4024', '/O2', '/Zi', '/Zp8', '/GF', '/Gy',
    '/Brepro',                      # no timestamp in the object files: the same sources must give the same bytes
    '/wd4201', '/wd4214',           # nameless unions and bit fields in the WDK's own headers
    '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C', '/D_WIN32_WINNT=0x0A00', '/DNDEBUG',
    "/I$wdk\Include\$KitVersion\km", "/I$wdk\Include\$KitVersion\km\crt", "/I$wdk\Include\$KitVersion\shared",
    "/I$sdk\Include\$KitVersion\shared", "/I$sdk\Include\$KitVersion\um",
    "/Fo$obj\", "/Fd$obj\cl.pdb")
# BD-167: the lab flavour adds the raw diagnostic escapes; the release flavour (the default) does not contain them.
if ($Flavour -eq 'lab') { $clFlags += '/DAMDGPU_WDDM_LAB_FLAVOUR=1' }
# ADR 0019 stage B4: a lab bisection image reports this DXGK_DRIVERCAPS.WDDMVersion in place of the default
# (wddm.c BC250_WDDM_LEVEL, whose C_ASSERT names the accepted set). A release package never takes it.
if ($WddmLevel) {
    if ($WddmLevel -notmatch '^0x2[0-9]00$') { throw "-WddmLevel must look like 0x2400, not '$WddmLevel'" }
    if ($Flavour -ne 'lab') { throw '-WddmLevel builds a lab bisection image; use -Flavour lab' }
    $clFlags += "/DBC250_WDDM_LEVEL=$WddmLevel"
    Write-Host "wddm level: $WddmLevel (lab bisection image)"
}
$clFlags += "/I$repo\driver\phoenix\include"
$clFlags += '/DAMDGPU_WDDM_PHOENIX_KMD=1'
if ($PhoenixLib) {
    if (-not (Test-Path -LiteralPath $PhoenixLib)) { throw "-PhoenixLib not found: $PhoenixLib" }
    Write-Host "phoenix kmd: linked with $PhoenixLib ($Flavour flavour)"
}
if ($PhoenixPackage -and $Flavour -ne 'lab') {
    throw '-PhoenixPackage requires -Flavour lab'
}
if ($PhoenixUmdDir) {
    if ($Flavour -ne 'lab') { throw '-PhoenixUmdDir requires -Flavour lab' }
    if (-not $PhoenixPackage) { throw '-PhoenixUmdDir requires -PhoenixPackage' }
    if (-not (Test-Path -LiteralPath $PhoenixUmdDir -PathType Container)) {
        throw "-PhoenixUmdDir directory not found: $PhoenixUmdDir"
    }
}
Write-Host ("flavour: {0}" -f ($(if ($Flavour -eq 'lab') { 'LAB (raw diagnostic escapes compiled in, gated by test signing + LabDiagnostics)' } else { 'RELEASE (no raw diagnostic escapes)' })))
# Emit the exact per-file commands for targeted static analysis and build auditing.
# Only these DC adapters require C11 static assertions/compound literals. Keep
# the legacy compiler/preprocessor mode for existing KMD, shim and import code.
$c11Names = @('dcn_cnvc_color.c','dcn_coeff.c','dcn_geometry.c','dcn_mpc.c','dcn_overlay.c',
    'dcn_surface_layout.c','dcn_surface_write.c','bc250_scaler_buffer.c',
    'bc250_scaler_geometry.c','bc250_scaler_filter.c','bc250_scaler_plan.c')
$ordinarySources = @($sources)+@($shimSources)
$c11Sources = @($ordinarySources | Where-Object { [IO.Path]::GetFileName($_) -in $c11Names })
$legacySources = @($ordinarySources | Where-Object { [IO.Path]::GetFileName($_) -notin $c11Names })
if ($c11Sources.Count -ne $c11Names.Count) { throw 'Named C11 adapter list does not match the source set' }
$commands = @()
$groups = @(
    @{ Files=$legacySources; Flags=$clFlags+$shimInc },
    @{ Files=$c11Sources; Flags=$clFlags+$shimInc+@('/std:c11') },
    @{ Files=@($shimGfxSources); Flags=$clFlags+$shimInc+@("/I$repo\driver\shim",'/TC','/wd4245') },
    @{ Files=@($importSources); Flags=$clFlags+$shimInc+@('/TC','/wd4244','/wd4701','/wd4100') }
)
foreach($group in $groups) {
    foreach($source in $group.Files) {
        $commands += @{ directory=$repo; file=$source; arguments=@((Join-Path $bin 'cl.exe'))+@($group.Flags)+@($source) }
    }
}
$commands | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $Out 'compile_commands.json') -Encoding utf8
if($ExportCommandsOnly) { Write-Host 'compile commands exported; no compilation or deployment'; return }
& python -B (Join-Path $repo 'tools\state\generate.py') --check
if ($LASTEXITCODE) { throw 'State catalog, immutable defaults and INF differ' }
# -CompileOnly is the compiler as a gate: the same compiler groups and link as a real package build,
# with no quality gates, no identity manifest, no catalog and no signature. It exists because the quality gate
# itself only EXPORTED these commands (quick.ps1 'kmd-commands' -ExportCommandsOnly), so a C error in
# driver/kmd or driver/shim reached nobody until somebody built a package. Running the gates here as well would
# be a loop: quick.ps1 is what calls this switch.
if(-not $CompileOnly) {
    & python (Join-Path $repo 'tools\quality\source_manifest.py') --repo $repo --out $Out --stage begin
    if($LASTEXITCODE -ne 0) { throw 'Source identity capture failed' }
    & (Join-Path $repo 'tools\quality\quick.cmd') $QualityWorkspace (Join-Path $Out 'quality') $repo 'KmdPackage' $Kits
    if($LASTEXITCODE -ne 0) { throw 'Fast quality gates failed; KMD package not built' }
}
# After the capture of the source identity: a source that changes while this library builds must fail the package.
if (-not $PhoenixLib) {
    # The package context has chosen the workspace. A compile-only build has none and takes the environment.
    $phxRoot = if ($QualityWorkspace) { $QualityWorkspace } elseif ($env:BC250_ROOT) { $env:BC250_ROOT } else { Split-Path (Split-Path $Kits) }
    $phxOut = Join-Path $Out 'phoenix-lib'
    Write-Host "phoenix lib ($Flavour)"
    & python -B (Join-Path $repo 'driver\phoenix\tools\build_phoenix_lib.py') '--root' $phxRoot '--out' $phxOut '--flavour' $Flavour '--lib-only'
    if ($LASTEXITCODE -ne 0) { throw "build_phoenix_lib.py failed ($LASTEXITCODE)" }
    $PhoenixLib = Join-Path $phxOut 'nagi_phoenix.lib'
    if (-not (Test-Path -LiteralPath $PhoenixLib)) { throw "build_phoenix_lib.py wrote no $PhoenixLib" }
}

# BD-166: the version resource, compiled before the link because the kernel driver cannot be stamped afterwards
# (the release pins its Authenticode digest, and a stamp after the signature would break it). versionstamp.py
# writes version-stamp.h from the release version, the same mapping and the same strings that every user-mode
# file of the package gets, so `versionstamp.py check` compares the built resource against one expectation. The
# header goes next to the objects, and bc250kmd.rc includes it by name.
$res = ''
if ($PackageVersion) {
    Write-Host 'version resource'
    $header = Join-Path $obj 'version-stamp.h'
    & python -B (Join-Path $repo 'tools\build\versionstamp.py') rc-header --version $PackageVersion `
        --inf (Join-Path $here 'bc250kmd.inf') --name 'bc250kmd.sys' --out $header --flavour $Flavour |
        ForEach-Object { Write-Host "  $_" }
    if ($LASTEXITCODE) { throw "version-stamp.h: versionstamp.py refused $PackageVersion ($Flavour)" }
    $res = Join-Path $obj 'bc250kmd.res'
    Remove-Item $res -Force -ErrorAction SilentlyContinue
    Invoke-Tool (Join-Path $sdk "bin\$KitVersion\x64\rc.exe") @('/nologo', "/fo$res", "/I$obj",
        "/I$sdk\Include\$KitVersion\um", "/I$sdk\Include\$KitVersion\shared", (Join-Path $here 'bc250kmd.rc'))
    if (-not (Test-Path -LiteralPath $res)) { throw "rc.exe wrote no $res" }
}
foreach ($group in $groups) {
    if ($group.Files.Count) { Invoke-Tool (Join-Path $bin 'cl.exe') (@($group.Flags)+@($group.Files)) }
}
Write-Host 'link'
Invoke-Tool (Join-Path $bin 'link.exe') (@('/nologo', '/DRIVER', '/SUBSYSTEM:NATIVE,10.00', '/ENTRY:DriverEntry', '/NODEFAULTLIB', '/RELEASE',
    '/DEBUG', '/OPT:REF', '/OPT:ICF', '/MACHINE:X64', "/LIBPATH:$wdk\Lib\$KitVersion\km\x64",
    '/Brepro', '/PDBALTPATH:%_PDB%',  # a content hash instead of a timestamp, and the PDB by name, not by path
    'aux_klib.lib', 'displib.lib', 'ntoskrnl.lib', 'hal.lib', 'bufferoverflowfastfailk.lib', 'libcntpr.lib', 'ntstrsafe.lib', 'cng.lib',
    "/OUT:$pkg\bc250kmd.sys", "/PDB:$Out\bc250kmd.pdb", "/MAP:$Out\bc250kmd.map") +
    (Get-OrdinalBuildFiles "$obj\*.obj") +                  # fixed order: /OPT:ICF folds by input order
    @($PhoenixLib | Where-Object { $_ }) +                  # isolated nagi_phoenix.lib
    @($res | Where-Object { $_ }))                          # the version resource, named here and never globbed
Copy-Item "$pkg\bc250kmd.sys" (Join-Path $Out 'bc250kmd.unsigned.sys') -Force

# What does the prologue of each function take off rsp? A kernel thread has 24 KB and dxgmms2 has already
# spent some of it when it calls us (facts M104: a 0x5B00-byte local bugchecked 0x50 in nt!_chkstk).
Write-Host 'stack budget'
& python (Join-Path $repo 'tools\win\stackbudget.py') "$pkg\bc250kmd.sys" '--map' "$Out\bc250kmd.map"
if ($LASTEXITCODE -ne 0) { throw 'stack budget: a function allocates too much stack for a kernel thread (see above)' }

# BD-167: the linked SYS is the flavour this build names, by its own bytes (flavour line, no or every raw escape).
Write-Host 'flavour gate'
& python (Join-Path $repo 'tools\quality\flavour_gate.py') '--flavour' $Flavour '--kmd' "$pkg\bc250kmd.sys" '--kmd-only'
if ($LASTEXITCODE -ne 0) { throw 'flavour gate: the linked SYS is not the flavour this build names (see above)' }

# Static HVCI layout requirements; runtime HVCI and HLK remain separate gates.
Write-Host 'KMD PE memory layout'
& python -B (Join-Path $repo 'tools\quality\kmd_pe.py') "$pkg\bc250kmd.sys" '--out' "$Out\kmd-pe.json"
if ($LASTEXITCODE -ne 0) { throw 'KMD PE memory layout gate failed (see above)' }

if($CompileOnly) {
    # The unsigned bytes, so that a gate run can be compared with the package build of the same tree by hand.
    '  {0}  bc250kmd.unsigned.sys' -f (Get-FileHash (Join-Path $Out 'bc250kmd.unsigned.sys') -Algorithm SHA256).Hash
    Write-Host 'compiled and linked; no catalog, no signature, no deployment'
    return
}

Copy-Item (Join-Path $here 'bc250kmd.inf') $pkg -Force
Copy-Item (Join-Path $repo 'driver\phoenix\inf\bc250kmd_phoenix.inf') (Join-Path $Out 'bc250kmd_phoenix.inf') -Force
Copy-Item (Join-Path $repo 'driver\state\amdgpu-state.bin') $pkg -Force
# A signed development package follows the same immutable firmware layout. A
# compile-only gate above has no external firmware dependency.
. (Join-Path $repo 'tools\release\installer\firmware-package.ps1')
if (-not $FirmwareDir) { $FirmwareDir = Join-Path (Split-Path (Split-Path $Kits)) 'ref\linux-firmware__WARN-AMD-blobs-never-commit\amdgpu' }
$fwPin = Get-Content (Join-Path $repo 'tools\firmware\cyan_skillfish2.json') -Raw | ConvertFrom-Json
$fwSource = (Get-Content (Join-Path $repo 'tools\release\release-sources.json') -Raw | ConvertFrom-Json).firmware
if ($fwPin.commit -cne $fwSource.commit) { throw 'KMD firmware pin and release pin differ' }
$fwPackage = [ordered]@{ delivery = 'driver-store-v1'; commit = $fwPin.commit; install_dir = '%13%'
    files = @($fwPin.files) + @($fwSource.licence) }
Copy-DriverStoreFirmware -Firmware $fwPackage -FromDir $FirmwareDir -Destination $pkg
Write-Host 'catalog'
Invoke-Tool "$wdk\bin\$KitVersion\x86\Inf2Cat.exe" @("/driver:$pkg", '/os:10_X64')

$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $CertSubject -and $_.NotAfter -gt (Get-Date) } | Select-Object -First 1
if (-not $cert) { throw "test certificate '$CertSubject' not found: run tools\win\bc250rd\build.ps1 once, it creates it" }
Export-Certificate -Cert $cert -FilePath "$pkg\bc250-lab-test.cer" | Out-Null
$signtool = Join-Path $sdk "bin\$KitVersion\x64\signtool.exe"
Write-Host 'sign'
foreach ($f in 'bc250kmd.sys', 'bc250kmd.cat') { Invoke-Tool $signtool @('sign', '/fd', 'SHA256', '/sha1', $cert.Thumbprint, "$pkg\$f") }
Get-ChildItem $pkg -File | ForEach-Object { '{0,9}  {1}' -f $_.Length, $_.Name }

# ---- the second stage A package: same driver, a user-mode driver name, the stub DLL --------------------------
$pkgUmd = $null
if ($UmdStub) {
    $dll = Join-Path $UmdStub 'bc250umd.dll'
    if (-not (Test-Path -LiteralPath $dll)) { throw "-UmdStub $UmdStub holds no bc250umd.dll: build driver\umd-stub\build.ps1 first" }
    $pkgUmd = Join-Path $Out 'package-umd'
    New-Item -ItemType Directory -Force $pkgUmd | Out-Null
    # Named, not wildcarded: a stale .cat left here would be catalogued into the new one, and this is the only
    # directory in the build that is not rebuilt from nothing.
    foreach ($f in 'bc250kmd.sys', 'bc250kmd.inf', 'bc250kmd.cat', 'bc250umd.dll', 'bc250-lab-test.cer') {
        Remove-Item (Join-Path $pkgUmd $f) -Force -ErrorAction SilentlyContinue
    }
    Write-Host 'umd package'
    # The signed binary itself, copied: the second run must differ from the first in the INF and the DLL only.
    Copy-Item "$pkg\bc250kmd.sys" $pkgUmd -Force
    Copy-Item "$pkg\amdgpu-state.bin" $pkgUmd -Force
    Copy-Item $dll $pkgUmd -Force
    Copy-DriverStoreFirmware -Firmware $fwPackage -FromDir $FirmwareDir -Destination $pkgUmd
    Write-UmdInf (Join-Path $here 'bc250kmd.inf') (Join-Path $pkgUmd 'bc250kmd.inf')
    # Inf2Cat before the certificate is put there: the .cer is not a packaged file and Inf2Cat would object to it.
    # Signing the .sys does not disturb the catalog, which hashes the PE without its certificate table - which is
    # also why the plain package above catalogues before it signs.
    Invoke-Tool "$wdk\bin\$KitVersion\x86\Inf2Cat.exe" @("/driver:$pkgUmd", '/os:10_X64')
    Invoke-Tool $signtool @('sign', '/fd', 'SHA256', '/sha1', $cert.Thumbprint, "$pkgUmd\bc250kmd.cat")
    Copy-Item "$pkg\bc250-lab-test.cer" $pkgUmd -Force
    Write-Host "umd package: $pkgUmd"
    Get-ChildItem $pkgUmd -File | ForEach-Object { '{0,9}  {1}' -f $_.Length, $_.Name }
}

if ($PhoenixPackage) {
    $pkgPhx = Join-Path $Out 'package-phoenix'
    if (Test-Path -LiteralPath $pkgPhx) { Remove-Item -LiteralPath $pkgPhx -Recurse -Force }
    New-Item -ItemType Directory -Force $pkgPhx | Out-Null
    Write-Host 'phoenix lab package'
    Copy-Item "$pkg\bc250kmd.sys" $pkgPhx -Force
    $stateBin = Join-Path $repo 'driver\state\amdgpu-state.bin'
    if (-not (Test-Path -LiteralPath $stateBin -PathType Leaf)) {
        throw "Phoenix package requires state catalog: $stateBin"
    }
    Copy-Item -LiteralPath $stateBin -Destination (Join-Path $pkgPhx 'amdgpu-state.bin') -Force
    $phxPin = Get-Content (Join-Path $repo 'tools\firmware\phoenix.json') -Raw | ConvertFrom-Json
    if ($phxPin.commit -cne $fwSource.commit) { throw 'Phoenix firmware pin and release pin differ' }
    if (@($phxPin.files).Count -ne 11) { throw 'Phoenix baseline firmware pin must contain 11 binaries' }
    $phxFwList = @($phxPin.files)
    if ($phxPin.optional_vcn_files) { $phxFwList += @($phxPin.optional_vcn_files) }
    foreach ($f in $phxFwList) {
        $srcFw = Join-Path $FirmwareDir $f.name
        if (-not [IO.File]::Exists($srcFw) -or (Get-Item -LiteralPath $srcFw).Length -ne $f.size -or
            (Get-FileHash -LiteralPath $srcFw -Algorithm SHA256).Hash -ine $f.sha256) {
            throw "Phoenix firmware input differs from pin: $($f.name)"
        }
        $dstFw = Join-Path $pkgPhx $f.name
        [IO.File]::Copy($srcFw, $dstFw, $true)
        if ((Get-Item -LiteralPath $dstFw).Length -ne $f.size -or
            (Get-FileHash -LiteralPath $dstFw -Algorithm SHA256).Hash -ine $f.sha256) {
            throw "Copied Phoenix firmware differs from pin: $($f.name)"
        }
    }

    # Build lab Phoenix INF from driver\phoenix\inf\bc250kmd_phoenix.inf with idempotent
    # state-catalog and defaults injection so both M4 and M5 INF templates produce a valid
    # INF with zero duplicate directives or sections.
    $phxInfSrc = Get-Content -LiteralPath (Join-Path $repo 'driver\phoenix\inf\bc250kmd_phoenix.inf') -Raw
    $phxInf = Format-PhoenixLabInf -SourceText $phxInfSrc -BaseInfPath (Join-Path $here 'bc250kmd.inf') -Version $PackageVersion
    Set-Content -LiteralPath (Join-Path $pkgPhx 'bc250kmd_phoenix.inf') -Value $phxInf -Encoding utf8NoBOM -NoNewline

    $phxUmdSubdirs = @('desktop', 'd3d11', 'd3d12', 'vulkan')
    if ($PhoenixUmdDir) {
        foreach ($sub in $phxUmdSubdirs) {
            $srcSub = Join-Path $PhoenixUmdDir $sub
            if (-not (Test-Path -LiteralPath $srcSub -PathType Container)) {
                throw "-PhoenixUmdDir is missing required UMD subdirectory '$sub': $srcSub"
            }
            Copy-Item -LiteralPath $srcSub -Destination (Join-Path $pkgPhx $sub) -Recurse -Force
        }
    }

    # Verify every file referenced in [SourceDisksFiles] is staged before running Inf2Cat.
    $requiredFiles = @(Get-InfSourceDisksFiles $phxInf)
    $missingFiles = @($requiredFiles | Where-Object { -not (Test-Path -LiteralPath (Join-Path $pkgPhx $_.RelativePath) -PathType Leaf) })
    if ($missingFiles.Count -gt 0) {
        $missingList = ($missingFiles | ForEach-Object { $_.RelativePath }) -join ', '
        $missingUmd = @($missingFiles | Where-Object { $_.SubDir -in $phxUmdSubdirs })
        if (-not $PhoenixUmdDir -and $missingUmd.Count -gt 0) {
            throw "Phoenix INF references UMD files missing from ${pkgPhx}: $missingList. Pass -PhoenixUmdDir <path> containing desktop, d3d11, d3d12, and vulkan subdirectories."
        }
        throw "Phoenix package is missing files referenced in [SourceDisksFiles] before Inf2Cat: $missingList"
    }

    Invoke-Tool "$wdk\bin\$KitVersion\x86\Inf2Cat.exe" @("/driver:$pkgPhx", '/os:10_X64')
    Invoke-Tool $signtool @('sign', '/fd', 'SHA256', '/sha1', $cert.Thumbprint, "$pkgPhx\bc250kmd_phoenix.cat")
    Copy-Item "$pkg\bc250-lab-test.cer" $pkgPhx -Force
    Write-Host "phoenix lab package: $pkgPhx"
    Get-ChildItem $pkgPhx -File -Recurse | ForEach-Object {
        $rel = $_.FullName.Substring($pkgPhx.Length).TrimStart('\')
        '{0,9}  {1}' -f $_.Length, $rel
    }
}

# The driver both packages install, so that "same binary" is a hash and not a claim.
foreach ($p in @($pkg, $pkgUmd)) {
    if ($p) { '  {0}  {1}\bc250kmd.sys' -f (Get-FileHash "$p\bc250kmd.sys" -Algorithm SHA256).Hash, (Split-Path -Leaf $p) }
}

# Bind the signed artifacts to the exact inputs captured before compilation.
$manifestArgs = @((Join-Path $repo 'tools\quality\source_manifest.py'), '--repo', $repo, '--out', $Out, '--stage', 'end', '--package', $pkg)
if($pkgUmd) { $manifestArgs += @('--package', $pkgUmd) }
& python @manifestArgs
if($LASTEXITCODE -ne 0) { throw 'Source/artifact identity verification failed; do not deploy this package' }
