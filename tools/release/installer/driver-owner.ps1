# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Whose driver package does a graphics card use now?
#
# The name of the service does not answer that: another program can ship its own build of this driver under the same
# service name. Two facts of the package answer it: the name that its INF had before Windows published it as
# oem<n>.inf, and its provider. There are four answers:
#   ours     the INF name and the provider are ours
#   none     the reading worked: the card uses a driver of Windows, or no driver
#   foreign  the reading worked: the card uses a package that is not in the list below
#   unknown  a reading failed, or its parts contradict each other. This is never 'none': the caller changes nothing.
#
# Windows PowerShell 5.1, ASCII. common.ps1 dot-sources this file. No function here changes the computer.
#
# A file on the disk (the program of our service, the DLL of a registration) has no provider. It is ours when it is in a
# folder that this run removes: our install root, or the driver store folder of a package of ours (Test-ForeignFile).

# Our packages: the INF name and each provider that it had. The provider of the first package changed on 2026-10-03.
$script:OurDriverInfs = @{
    'bc250kmd.inf'         = @('amdgpu-wddm', 'BC-250 lab (D-Ogi)')
    'bc250kmd_phoenix.inf' = @('Nagi (amdgpu-wddm)')
}
# The ones that this installer installs and removes (refreshed from families.json in common.ps1).
$script:ReleaseInfNames = @('bc250kmd.inf', 'bc250kmd_phoenix.inf')
$script:ReleaseInfName = $script:ReleaseInfNames[0]

# Pure: the file name of an INF path. [IO.Path] throws on a character that a path cannot have, this does not.
function Get-InfLeafName([string]$Path) { return ($Path -split '[\\/]')[-1].Trim() }

# Pure: is this INF one of the release INFs owned by this installer?
function Test-ReleaseInfName([string]$InfName) {
    $leaf = Get-InfLeafName $InfName
    return [bool]($leaf -and ($script:ReleaseInfNames -icontains $leaf))
}

# Pure: is a package with this original INF name and this provider ours? $OriginalInf can be a full path.
function Test-OurDriverInf([string]$OriginalInf, [string]$Provider) {
    return [bool]($script:OurDriverInfs[(Get-InfLeafName $OriginalInf)] -icontains $Provider.Trim())
}

# A reading without an answer. Each reading has all of its fields, also when it fails on the way.
function New-DriverReading([string]$ErrorText = '') {
    return [ordered]@{ error = $ErrorText; published = ''; original = ''; provider = ''; service = '' }
}

# Pure: the answer for one reading { error, published, original, provider, service }.
function Get-DriverOwnerDecision($Reading) {
    $published = [string]$Reading.published; $original = Get-InfLeafName ([string]$Reading.original)
    $provider = ([string]$Reading.provider).Trim(); $service = [string]$Reading.service
    $state = 'unknown'
    if ($Reading.error) { $detail = "the driver of the graphics card could not be read: $($Reading.error)" }
    elseif (-not $published -and $service) { $detail = "the graphics card uses the service '$service', but Windows names no driver package for it" }
    elseif (-not $published) { $state = 'none'; $detail = 'the graphics card has no driver' }
    elseif ($published -notmatch '\Aoem[0-9]+\.inf\z') {
        if ($service -ieq $script:ServiceName) { $detail = "the graphics card uses the service '$service' with $published, a package of Windows" }
        else { $state = 'none'; $detail = "the graphics card uses a driver of Windows ($published)" }
    }
    elseif (-not $original -or -not $provider) { $detail = "the origin of the driver package $published is not complete (INF name '$original', provider '$provider')" }
    elseif (Test-OurDriverInf $original $provider) { $state = 'ours'; $detail = "the graphics card uses our driver package $published ($original)" }
    else { $state = 'foreign'; $detail = "the graphics card uses a driver package that is not ours ($original from '$provider', $published)" }
    return [pscustomobject]@{ state = $state; detail = $detail; published = $published; original = $original; provider = $provider; service = $service }
}

# The name that a published INF (oem<n>.inf) had before, from the driver store. No administrator rights are needed.
# https://learn.microsoft.com/windows/win32/api/setupapi/nf-setupapi-setupgetinfdriverstorelocationw
function Get-OriginalInfName([Parameter(Mandatory)][string]$Published) {
    if (-not ('AmdgpuWddmInstaller.DriverStoreInf' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
namespace AmdgpuWddmInstaller {
    public static class DriverStoreInf {
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool SetupGetInfDriverStoreLocationW(string fileName, IntPtr platform, IntPtr locale,
            StringBuilder path, int size, out int needed);
        public static string OriginalName(string published) {
            var path = new StringBuilder(1024);
            int needed;
            if (!SetupGetInfDriverStoreLocationW(published, IntPtr.Zero, IntPtr.Zero, path, path.Capacity, out needed))
                throw new Win32Exception(Marshal.GetLastWin32Error());
            return Path.GetFileName(path.ToString());
        }
    }
}
'@
    }
    return [AmdgpuWddmInstaller.DriverStoreInf]::OriginalName($Published)
}

# The answer for one device. It never throws: a failed reading is 'unknown' with its reason.
function Read-DeviceDriverOwner([Parameter(Mandatory)][string]$InstanceId) {
    $r = New-DriverReading
    try {
        $keys = [ordered]@{ published = 'DEVPKEY_Device_DriverInfPath'; provider = 'DEVPKEY_Device_DriverProvider'; service = 'DEVPKEY_Device_Service' }
        foreach ($field in $keys.Keys) {
            # A property that the device does not have comes back as a row without data. No row at all is a failed reading.
            $p = Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName $keys[$field] -ErrorAction Stop
            if (-not $p) { throw "Windows gives no answer for $($keys[$field])" }
            $r[$field] = [string]$p.Data
        }
        if ($r.published -match '\Aoem[0-9]+\.inf\z') { $r.original = Get-OriginalInfName $r.published }
    } catch { $r.error = $_.Exception.Message }
    return Get-DriverOwnerDecision ([pscustomobject]$r)
}

# A dry run can take the readings below from a test file: { cards: [readings], service: { error, path } }. $null: ask
# Windows.
function Read-RecordedDriverOwners {
    if (-not $script:DryRunMode -or -not $env:AMDGPU_WDDM_TEST_DRIVER_OWNERS) { return $null }
    return (Get-Content -LiteralPath $env:AMDGPU_WDDM_TEST_DRIVER_OWNERS -Raw -ErrorAction Stop | ConvertFrom-Json)
}

# The answers for every device that is present now and can lose its driver with ours: each graphics card of a supported
# kind, and each device that uses our service. A failed list is one 'unknown' row, so that nobody reads it as "no card".
function Read-DisplayDriverOwners {
    try {
        $recorded = Read-RecordedDriverOwners
        if ($recorded) { return @($recorded.cards | Where-Object { $_ } | ForEach-Object { Get-DriverOwnerDecision $_ }) }
        $devices = @(Get-CimInstance Win32_PnPEntity -ErrorAction Stop | Where-Object {
            ([string]$_.Service -ieq $script:ServiceName) -or (Test-HardwareIdPrefixMatch -DeviceId ([string]$_.DeviceID) -Prefixes $script:HardwareIdPrefixes) })
        return @($devices | ForEach-Object { Read-DeviceDriverOwner ([string]$_.DeviceID) })
    } catch { return @(Get-DriverOwnerDecision (New-DriverReading "the list of graphics cards: $($_.Exception.Message)")) }
}

# The file that our service starts: { error, path }. The path is empty when there is no service, or no file in it. A
# service that could not be read has an error: this is never the same as "no service".
function Read-DriverServiceImage {
    try {
        $recorded = Read-RecordedDriverOwners
        if ($recorded) { return [pscustomobject]@{ error = [string]$recorded.service.error; path = [string]$recorded.service.path } }
        try { $key = Get-Item -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\$($script:ServiceName)" -ErrorAction Stop }
        catch [Management.Automation.ItemNotFoundException] { return [pscustomobject]@{ error = ''; path = '' } }
        # The forms that Windows writes for a driver: \SystemRoot\..., System32\... and \??\C:\...
        $path = ([string]$key.GetValue('ImagePath', '')) -replace '\A\\\?\?\\', '' -replace '\A\\?SystemRoot\\', "$env:windir\" -replace '\ASystem32\\', "$env:windir\System32\"
        return [pscustomobject]@{ error = ''; path = $path }
    } catch { return [pscustomobject]@{ error = "the service '$($script:ServiceName)': $($_.Exception.Message)"; path = '' } }
}

# Does this file belong to another program? $OurFolders: the folders that this run removes. A full path to a file that is
# not there any more belongs to nobody. What is not certain counts as foreign, so it stays: a path that is not a full
# path to a file, that is too long for this PowerShell, that goes back with '..' or that has a character which no path can
# have (PowerShell 7 answers "not there" for it), and a file that Windows does not let us look for.
function Test-ForeignFile {
    param([string]$Path, [AllowEmptyCollection()][string[]]$OurFolders = @())
    if (-not $Path) { return $false }
    if ($Path -notmatch '\A[A-Za-z]:\\[^\\]' -or $Path.Length -ge 260 -or $Path -match '[\\/][. ]+([\\/]|\z)') { return $true }
    if ($Path.Substring(2) -match '[\x00-\x1f<>:"|?*]') { return $true }
    foreach ($folder in @($OurFolders | Where-Object { $_ -match '\A[A-Za-z]:\\[^\\]' })) {
        if ($Path.StartsWith($folder.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { return $false }
    }
    # Without Stop, Test-Path answers "not there" for a file that it has no access to.
    try { return (Test-Path -LiteralPath $Path -PathType Leaf -ErrorAction Stop) } catch { return $true }
}

# Pure: is this a package that this uninstaller removes? A package of ours for another non-release card is not.
function Test-RemovedPackage($Owner) { return [bool]($Owner -and $Owner.state -eq 'ours' -and (Test-ReleaseInfName ([string]$Owner.original))) }

# What a removal of our program may take away. It asks Windows for one thing only: is the file of the service there?
#   ok           $false: a reading failed. The caller stops before its first change.
#   shared       'remove' or 'keep': the service, its settings and the settings in the registry that every build of this
#                driver reads. They stay while a card that stays uses our service, and while the service starts the file of
#                a package that this uninstaller does not remove. The second also answers when the card is not present.
#   card_stays   $true when every card with a driver keeps the driver that it has. Our state worker must not stop it.
# A card stays when its package is foreign, or when it is a package of ours that this uninstaller does not remove.
# A foreign package with another service name (the driver of the card's vendor) does not read our settings.
# $Service is the answer of Read-DriverServiceImage, $OurFolders the folders of the packages that this run removes.
function Get-DriverRemovalScope {
    param([AllowEmptyCollection()][object[]]$Owners = @(), $Service, [AllowEmptyCollection()][string[]]$OurFolders = @())
    if (-not $Service) { $Service = [pscustomobject]@{ error = "the service '$($script:ServiceName)' was not read"; path = '' } }
    $failed = @(@($Owners | Where-Object { $_.state -eq 'unknown' } | ForEach-Object { $_.detail }) + @($Service.error) | Where-Object { $_ })
    if ($failed.Count) { return [pscustomobject]@{ ok = $false; shared = 'keep'; card_stays = $true; detail = $failed[0] } }
    $leaves = @($Owners | Where-Object { Test-RemovedPackage $_ })
    $stays = @($Owners | Where-Object { $_.state -in @('ours', 'foreign') -and $leaves -notcontains $_ })
    $users = @($stays | Where-Object { $_.service -ieq $script:ServiceName })
    $shared = 'remove'; $detail = $(if ($stays.Count) { $stays[0].detail } else { '' })
    if ($users.Count) { $shared = 'keep'; $detail = $users[0].detail }
    elseif (Test-ForeignFile $Service.path $OurFolders) {
        $shared = 'keep'; $detail = "the service '$($script:ServiceName)' starts a file of another package ($($Service.path))"
    }
    return [pscustomobject]@{ ok = $true; shared = $shared; card_stays = ($stays.Count -and -not $leaves.Count); detail = $detail }
}

# Pure: 64 hex digits that stand for the package of an answer, for the installer state, the setup window and a command
# line. No text of another program is in it. An empty string stands for "no answer".
function Get-DriverOwnerKey($Owner) {
    if (-not $Owner) { return '' }
    $text = "$($Owner.state)|$($Owner.published)|$(Get-InfLeafName $Owner.original)|$($Owner.provider)".ToLowerInvariant()
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text))) -replace '-', '').ToLowerInvariant() } finally { $sha.Dispose() }
}

# Pure: the preflight result for the package in use: 'pass', 'unknown', 'foreign' or 'changed'.
# A foreign package is a warning when a person starts the installer, and starting it is the answer. $Answered: a person
# gave that answer before this run, on the plan screen of the setup window or before a restart. It is good for the
# package that this person saw ($AcceptedKey) and for no other one ('changed').
function Get-DriverOwnerCheck {
    param($Owner, [bool]$Answered, [string]$AcceptedKey)
    if (-not $Owner -or $Owner.state -eq 'unknown') { return 'unknown' }
    if ($Owner.state -ne 'foreign') { return 'pass' }
    if ($Answered -and (Get-DriverOwnerKey $Owner) -cne $AcceptedKey) { return 'changed' }
    return 'foreign'
}
