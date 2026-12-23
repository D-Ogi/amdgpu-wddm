# UNIT, elevated SSH: DxgKrnl traces of the display while a program runs, without a second SSH connection.
#   -Arm -Process ROTTR -Delays 90+135+180+225 -Seconds 12 -Name rottr-1
#       starts a one-shot SYSTEM task: it waits for the process (at most -Wait seconds), then takes one trace at each delay
#       after the start of the process. The task ends when the process ends or after the last trace.
#   -Collect -Name rottr-1
#       waits for the task, removes it, makes the text dump of each trace, keeps the lines about blanks and flips and packs
#       them into <etw>\<name>.zip
# -Run is for the task only.
param([switch]$Arm, [switch]$Run, [switch]$Collect, [string]$Process = 'ROTTR', [string]$Delays = '2', [int]$Seconds = 8,
      [string]$Name = 'game', [int]$Wait = 150, [string]$Etw = 'C:\BC250\tmp\vrr\etw')
$ErrorActionPreference = 'Stop'
$xperf = 'C:\Program Files\Windows Kits\10\Windows Performance Toolkit\xperf.exe'
$session = 'KitDxgKrnl'; $task = 'KitGameEtw'
$log = Join-Path $Etw "$Name.log"
function Write-Line([string]$s) { Add-Content -LiteralPath $log -Value "$([DateTime]::UtcNow.ToString('HH:mm:ss.fff'))Z $s" -Encoding ASCII }

if ($Arm) {
    New-Item -ItemType Directory -Force $Etw | Out-Null
    Get-ChildItem -LiteralPath $Etw -File | Where-Object { $_.Name -like "$Name*" } | Remove-Item -Force
    $self = Join-Path $Etw 'worker.ps1'
    Copy-Item -LiteralPath $PSCommandPath -Destination $self -Force
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    $a = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$self`" -Run -Process $Process -Delays $Delays -Seconds $Seconds -Name $Name -Wait $Wait -Etw `"$Etw`""
    $p = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
    $s = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Minutes 20) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $task -Action $a -Principal $p -Settings $s -Force | Out-Null
    Start-ScheduledTask -TaskName $task
    Start-Sleep -Milliseconds 1500
    "armed: $((Get-ScheduledTask -TaskName $task).State), waits for $Process, traces of $Seconds s at $Delays s"
    exit 0
}
if ($Run) {
    try {
        Write-Line "waits for $Process"
        $until = [DateTime]::UtcNow.AddSeconds($Wait); $p = $null
        while (-not $p -and [DateTime]::UtcNow -lt $until) { $p = Get-Process -Name $Process -ErrorAction SilentlyContinue | Select-Object -First 1; if (-not $p) { Start-Sleep -Milliseconds 300 } }
        if (-not $p) { Write-Line 'the process did not start'; exit 3 }
        $begin = $p.StartTime.ToUniversalTime()
        Write-Line "process $($p.Id) since $($begin.ToString('HH:mm:ss.fff'))Z"
        $i = 0
        foreach ($d in $Delays -split '\+') {
            $i++
            while (([DateTime]::UtcNow - $begin).TotalSeconds -lt [double]$d -and -not $p.HasExited) { Start-Sleep -Milliseconds 100 }
            if ($p.HasExited) { Write-Line "the process ended before trace $i"; break }
            & logman stop $session -ets 2>&1 | Out-Null
            $r = & logman start $session -ets -o (Join-Path $Etw "$Name-$i.etl") -p Microsoft-Windows-DxgKrnl 0xffffffffffffffff 5 -f bincirc -max 700 -bs 1024 -nb 64 256 2>&1 | Out-String
            if ($LASTEXITCODE -ne 0) { Write-Line "logman start exit $LASTEXITCODE $($r.Trim())"; break }
            Write-Line "trace $i begins at $([Math]::Round(([DateTime]::UtcNow - $begin).TotalSeconds, 1)) s"
            try { Start-Sleep -Seconds $Seconds } finally { & logman stop $session -ets 2>&1 | Out-Null }
            Write-Line "trace $i ended, $([Math]::Round((Get-Item -LiteralPath (Join-Path $Etw "$Name-$i.etl")).Length / 1MB, 1)) MB"
        }
        Write-Line 'worker done'
    } catch { Write-Line "worker stopped: $_"; & logman stop $session -ets 2>&1 | Out-Null; exit 1 }
    exit 0
}
if ($Collect) {
    $until = [DateTime]::UtcNow.AddSeconds(60)
    while ((Get-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue).State -eq 'Running' -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 300 }
    Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log }
    $want = 'DxgKrnl/(VSyncDPCMultiPlane|VSyncDPC|MMIOFlip|MMIOFlipMultiPlaneOverlay|MMIOFlipMultiPlaneOverlay3|IndependentFlip|PresentMultiPlaneOverlay|HSyncDPCMultiPlane)/'
    $made = @()
    foreach ($e in Get-ChildItem -LiteralPath $Etw -Filter "$Name-*.etl" | Sort-Object Name) {
        $all = [IO.Path]::ChangeExtension($e.FullName, '.all.txt'); $txt = [IO.Path]::ChangeExtension($e.FullName, '.txt')
        & $xperf -i $e.FullName -o $all -a dumper 2>&1 | Out-Null
        $in = New-Object IO.StreamReader($all); $out = New-Object IO.StreamWriter($txt); $n = 0
        try { while ($null -ne ($line = $in.ReadLine())) { if ($line.StartsWith('BeginHeader') -or $line.StartsWith('EndHeader') -or $line -match $want) { $out.WriteLine($line); $n++ } } }
        finally { $in.Close(); $out.Close() }
        "$($e.Name): $([Math]::Round($e.Length / 1MB, 1)) MB, dump $([Math]::Round((Get-Item -LiteralPath $all).Length / 1MB, 1)) MB, kept $n lines"
        Remove-Item -LiteralPath $all, $e.FullName
        $made += $txt
    }
    if (-not $made) { 'no trace'; exit 4 }
    Compress-Archive -LiteralPath $made -DestinationPath (Join-Path $Etw "$Name.zip") -Force
    Remove-Item -LiteralPath $made
    "zip $([Math]::Round((Get-Item -LiteralPath (Join-Path $Etw "$Name.zip")).Length / 1KB)) KB $(Join-Path $Etw "$Name.zip")"
    exit 0
}
'give -Arm or -Collect'; exit 2
