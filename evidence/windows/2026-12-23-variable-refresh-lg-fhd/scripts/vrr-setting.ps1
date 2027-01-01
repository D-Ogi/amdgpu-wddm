# UNIT, elevated SSH: the Windows setting "Variable refresh rate" (Settings, System, Display, Graphics) of the user at the
# console. It is one string value of that user. -Read shows it, -On writes VRROptimizeEnable=1 and keeps the other parts,
# -Restore puts back exactly what was there before -On (also "no value").
param([switch]$Read, [switch]$On, [switch]$Restore, [string]$Keep = 'C:\BC250\tmp\vrr\vrr-setting-before.txt')
$ErrorActionPreference = 'Stop'
$who = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $who) { 'nobody is logged on at the console'; exit 3 }
$sid = (New-Object Security.Principal.NTAccount($who)).Translate([Security.Principal.SecurityIdentifier]).Value
$key = "Registry::HKEY_USERS\$sid\Software\Microsoft\DirectX\UserGpuPreferences"
$name = 'DirectXUserGlobalSettings'
function Get-Setting { if (Test-Path -LiteralPath $key) { (Get-ItemProperty -LiteralPath $key).$name } }
$now = Get-Setting
if ($Read) { "key exists $(Test-Path -LiteralPath $key), value '$now'"; exit 0 }
if ($On) {
    if (Test-Path -LiteralPath $Keep) { "$Keep exists already: restore first"; exit 2 }
    $state = if (-not (Test-Path -LiteralPath $key)) { 'nokey' } elseif ($null -eq $now) { 'novalue' } else { "value:$now" }
    [IO.File]::WriteAllText($Keep, $state)
    if (-not (Test-Path -LiteralPath $key)) { New-Item -Path $key -Force | Out-Null }
    $parts = @("$now" -split ';' | Where-Object { $_ -and $_ -notmatch '^VRROptimizeEnable=' }) + 'VRROptimizeEnable=1'
    Set-ItemProperty -LiteralPath $key -Name $name -Value (($parts -join ';') + ';') -Type String
    "before '$state', now '$(Get-Setting)'"
    exit 0
}
if ($Restore) {
    if (-not (Test-Path -LiteralPath $Keep)) { 'nothing to restore'; exit 2 }
    $state = [IO.File]::ReadAllText($Keep)
    if ($state -eq 'nokey' -or $state -eq 'novalue') { Remove-ItemProperty -LiteralPath $key -Name $name -ErrorAction SilentlyContinue }
    else { Set-ItemProperty -LiteralPath $key -Name $name -Value $state.Substring(6) -Type String }
    if ($state -eq 'nokey' -and -not (Get-Item -LiteralPath $key).Property -and -not (Get-ChildItem -LiteralPath $key)) { Remove-Item -LiteralPath $key }
    Remove-Item -LiteralPath $Keep
    "restored '$state', now '$(Get-Setting)'"
    exit 0
}
'one of -Read, -On, -Restore'
exit 2
