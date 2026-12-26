# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Whose driver package does a graphics card use now?
#
# The name of the service does not answer that: another program can ship its own build of this driver under the same
# service name. Two facts of the package answer it: the name that its INF had before Windows published it as
# oem<n>.inf, and its provider. There are four answers:
#   ours     the INF name and the provider are ours
#   none     the reading worked: the card uses a driver of Windows, or no driver
#   foreign  the reading worked: the card uses a package of another program
#   unknown  a reading failed, or its parts contradict each other. This is never 'none': the caller changes nothing.
#
# Windows PowerShell 5.1, ASCII. common.ps1 dot-sources this file. No function here changes the computer.

# Our packages: the INF name and each provider that it had. The provider of the first package changed on 2026-10-03.
$script:OurDriverInfs = @{
    'bc250kmd.inf'         = @('amdgpu-wddm', 'BC-250 lab (D-Ogi)')
    'bc250kmd_phoenix.inf' = @('Nagi (amdgpu-wddm)')
}
# The one of them that this installer installs and removes.
$script:ReleaseInfName = 'bc250kmd.inf'

# Pure: is a package with this original INF name and this provider ours? $OriginalInf can be a full path.
function Test-OurDriverInf([string]$OriginalInf, [string]$Provider) {
    if (-not $OriginalInf -or -not $Provider) { return $false }
    return [bool]($script:OurDriverInfs[[IO.Path]::GetFileName($OriginalInf)] -icontains $Provider.Trim())
}

# Pure: the answer for one reading { error, published, original, provider, service }.
function Get-DriverOwnerDecision($Reading) {
    $published = [string]$Reading.published; $original = [string]$Reading.original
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
    elseif (Test-OurDriverInf $original $provider) { $state = 'ours'; $detail = "the graphics card uses our driver package $published" }
    else { $state = 'foreign'; $detail = "the graphics card uses the driver package of another program ($([IO.Path]::GetFileName($original)) from '$provider', $published)" }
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
    $r = [ordered]@{ error = $null; published = ''; original = ''; provider = ''; service = '' }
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

# The answers for every graphics card of a supported kind that is present now. A failed list is one 'unknown' row, so
# that nobody reads it as "no card". A dry run can take the readings from a test file (AMDGPU_WDDM_TEST_DRIVER_OWNERS,
# a JSON array of readings), as it can for the driver store.
function Read-DisplayDriverOwners {
    try {
        if ($script:DryRunMode -and $env:AMDGPU_WDDM_TEST_DRIVER_OWNERS) {
            $recorded = Get-Content -LiteralPath $env:AMDGPU_WDDM_TEST_DRIVER_OWNERS -Raw -ErrorAction Stop | ConvertFrom-Json
            return @($recorded | Where-Object { $_ } | ForEach-Object { Get-DriverOwnerDecision $_ })
        }
        $devices = @(Get-CimInstance Win32_PnPEntity -ErrorAction Stop | Where-Object { Test-HardwareIdPrefixMatch -DeviceId ([string]$_.DeviceID) -Prefixes $script:HardwareIdPrefixes })
        return @($devices | ForEach-Object { Read-DeviceDriverOwner ([string]$_.DeviceID) })
    } catch { return @(Get-DriverOwnerDecision ([pscustomobject]@{ error = "the list of graphics cards: $($_.Exception.Message)" })) }
}

# Pure: what a removal of our program may take away.
#   ok        $false: a reading failed. The caller stops before its first change.
#   shared    'remove' or 'keep': the service, its settings and the settings in the registry that every build of this
#             driver reads. They stay while a card uses a foreign package with our service name, and while the service
#             starts the driver of a package that this uninstaller does not remove.
#   foreign   $true when a card uses a foreign package, whatever its service. Our state worker must not stop that card.
# A foreign package with another service name (the driver of the card's vendor) does not read our settings.
# $ServiceImage is the ImagePath of our service. It names the package folder also when the card is not present.
function Get-DriverRemovalScope {
    param([AllowEmptyCollection()][object[]]$Owners = @(), [string]$ServiceImage = '')
    $unknown = @($Owners | Where-Object { $_.state -eq 'unknown' })
    if ($unknown.Count) { return [pscustomobject]@{ ok = $false; shared = 'keep'; foreign = $false; detail = $unknown[0].detail } }
    $foreign = @($Owners | Where-Object { $_.state -eq 'foreign' })
    $users = @($foreign | Where-Object { $_.service -ieq $script:ServiceName })
    $detail = $(if ($users.Count) { $users[0].detail } elseif ($foreign.Count) { $foreign[0].detail } else { '' })
    $shared = $(if ($users.Count) { 'keep' } else { 'remove' })
    if ($shared -eq 'remove' -and $ServiceImage -match '\\FileRepository\\([^\\]+\.inf)_[^\\]+\\' -and $Matches[1] -ine $script:ReleaseInfName) {
        $shared = 'keep'
        $detail = "the service '$($script:ServiceName)' starts the driver of another package ($($Matches[1]))"
    }
    return [pscustomobject]@{ ok = $true; shared = $shared; foreign = [bool]$foreign.Count; detail = $detail }
}

# The ImagePath of our service as Windows keeps it, or an empty string when there is none.
function Read-DriverServiceImage {
    return [string](Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\$($script:ServiceName)" -Name ImagePath -ErrorAction SilentlyContinue).ImagePath
}

# Pure: one line that names the package of an answer, for the installer state. A later run compares it.
function Get-DriverOwnerKey($Owner) {
    if (-not $Owner) { return '' }
    return "$($Owner.state)|$($Owner.published)|$([IO.Path]::GetFileName([string]$Owner.original))|$($Owner.provider)"
}

# Pure: the preflight result for the package in use: 'pass', 'unknown', 'foreign' or 'changed'.
# A person who starts setup sees 'foreign' as a warning before the first change, and starting the installation is the
# answer. After a restart in the middle nobody sees the page, so a package that is not the one from that start stops
# the run ('changed').
function Get-DriverOwnerCheck {
    param($Owner, [bool]$LogonContinuation, [string]$AcceptedKey)
    if ($Owner.state -eq 'unknown') { return 'unknown' }
    if ($Owner.state -ne 'foreign') { return 'pass' }
    if ($LogonContinuation -and (Get-DriverOwnerKey $Owner) -cne $AcceptedKey) { return 'changed' }
    return 'foreign'
}
