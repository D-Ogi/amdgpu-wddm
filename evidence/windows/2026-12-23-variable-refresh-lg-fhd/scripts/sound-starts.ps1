# UNIT: restarts the GPU device a few times and says after each start whether the sound of the HDMI monitor runs. One line
# for each start: the measured pixel clock of the picture that was there, the state of the commit, the time of the first
# mode set and the time when the sound was admitted ("none" when the log has no such line). The Windows view is the count
# of present HDMI endpoints: the Microsoft audio driver names them "Digital Audio (HDMI)" and not after the monitor.
param([int]$Count = 10, [int]$Settle = 5, [string]$Endpoint = 'Digital Audio (HDMI)')
$ErrorActionPreference = 'Stop'
$cli = 'C:\Program Files\amdgpu-wddm\tools\bc250kmd_cli.exe'
$sv = 'HKLM:\SYSTEM\CurrentControlSet\Services\bc250kmd\SharedState\StateV2'
$id = (Get-PnpDevice | Where-Object { $_.InstanceId -like 'PCI\VEN_1002&DEV_13FE*' } | Select-Object -First 1).InstanceId
$path = ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\bc250kmd' -Name ImagePath).ImagePath) -replace '^\\SystemRoot\\', "$env:SystemRoot\"
"driver $((Get-FileHash -LiteralPath $path).Hash) utc $([DateTime]::UtcNow.ToString('HH:mm:ss'))Z"
function First-Of($Log, [string]$Pattern) { ($Log | Where-Object { $_ -match $Pattern } | Select-Object -First 1) }
function Time-Of([string]$Line) { if ($Line -match '^\s*\d+\s+([0-9.]+)\s') { $Matches[1] + ' s' } else { 'none' } }
$silent = 0
for ($i = 1; $i -le $Count; $i++) {
    $a = (Get-ItemProperty -LiteralPath $sv -Name Active).Active
    Set-ItemProperty -LiteralPath (Join-Path $sv "Generations\$a\Data") -Name UnconfirmedStarts -Value 0 -Type DWord
    & pnputil.exe /restart-device "$id" > $null 2>&1; $code = $LASTEXITCODE
    $until = (Get-Date).AddSeconds(25)
    do { Start-Sleep -Milliseconds 500; $d = Get-PnpDevice -InstanceId $id } while ((Get-Date) -lt $until -and $d.Status -ne 'OK')
    Start-Sleep -Seconds $Settle
    $log = @(& $cli log 2>&1 | ForEach-Object { [string]$_ })
    $pixel = if ((First-Of $log 'display: TMDS inherited') -match 'pixel (\d+) Hz') { $Matches[1] } else { '?' }
    $sound = Time-Of (First-Of $log 'hdmiaudio: result admitted')
    $enabled = Time-Of (First-Of $log 'connector-link: enabled generation')
    $commit = if ((First-Of $log 'connector-link: commit generation') -match 'attempts \d+ completed \d+ refused \d+') { $Matches[0] } else { '?' }
    $end = @(Get-PnpDevice -Class AudioEndpoint -Status OK -ErrorAction SilentlyContinue | Where-Object { $_.FriendlyName -like ('*' + $Endpoint + '*') }).Count
    if ($sound -eq 'none') { $silent++ }
    "start $i restart $code device $($d.Status) pixel $pixel Hz | $commit | mode set $enabled | sound $sound | endpoints in Windows $end"
}
"SILENT $silent of $Count"
exit 0
