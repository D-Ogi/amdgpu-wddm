# UNIT, elevated SSH: one run of vrrtest.exe in the console session, at most 3 minutes. With -Registers the lab command
# line tool reads the timing registers of the display about two times a second while the program runs (lab flavour of the
# driver only). Prints the result of the program, the register samples and the new driver log lines about the refresh rate.
param([string]$Steps = '50,60,72,85,97,j', [int]$Seconds = 5, [int]$Tearing = 1, [int]$Sync = 0, [int]$Fullscreen = 0,
      [string]$Name = 'run', [string]$JitterLow = '55', [string]$JitterHigh = '95', [switch]$Registers,
      [string]$Dir = 'C:\BC250\tmp\vrr', [string]$Task = 'KitVrrTest')
$ErrorActionPreference = 'Stop'
$exe = Join-Path $Dir 'vrrtest.exe'
$cli = Join-Path $Dir 'bc250kmd_cli.exe'
$out = Join-Path $Dir "$Name.txt"
$dump = Join-Path $Dir "$Name.csv"
if (-not (Test-Path -LiteralPath $exe)) { "no $exe"; exit 2 }
$who = (Get-CimInstance Win32_ComputerSystem).UserName
if (-not $who) { 'nobody is logged on at the console'; exit 3 }
$count = @($Steps -split ',').Count
if ($count * $Seconds -gt 160) { "the run would take $($count * $Seconds) s"; exit 2 }
if (Get-Process vrrtest -ErrorAction SilentlyContinue) { 'the program runs already'; exit 2 }
Remove-Item -LiteralPath $out, $dump -ErrorAction SilentlyContinue
if (Get-ScheduledTask -TaskName $Task -ErrorAction SilentlyContinue) { Unregister-ScheduledTask -TaskName $Task -Confirm:$false }
$arguments = "--steps $Steps --seconds $Seconds --tearing $Tearing --sync $Sync --fullscreen $Fullscreen --jitter-low $JitterLow --jitter-high $JitterHigh --out $out --dump $dump"
$p = New-ScheduledTaskPrincipal -UserId $who -LogonType Interactive -RunLevel Limited
$a = New-ScheduledTaskAction -Execute $exe -Argument $arguments
$s = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Minutes 3) -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName $Task -Action $a -Principal $p -Settings $s | Out-Null
"start $([DateTime]::UtcNow.ToString('HH:mm:ss.fff'))Z  $arguments"
Start-ScheduledTask -TaskName $Task
$until = (Get-Date).AddSeconds($count * $Seconds + 20)
$samples = New-Object System.Collections.Generic.List[string]
function Reg([string]$Offset) {
    $t = (& $cli read $Offset 2>&1 | Out-String)
    if ($t -match 'read 0x\S+\s+([0-9A-Fa-f]{8})') { return $Matches[1] }
    return ($t.Trim() -replace '\s+', ' ')
}
Start-Sleep -Milliseconds 800
$watch = [Diagnostics.Stopwatch]::StartNew()
while ((Get-Date) -lt $until) {
    $state = (Get-ScheduledTask -TaskName $Task -ErrorAction SilentlyContinue).State
    if ($state -ne 'Running') { break }
    if ($Registers) {
        # control, nominal, minimum, maximum, last length that the variable rate used
        $samples.Add(('{0,7:N2} s  control {1}  total {2}  min {3}  max {4}  drr {5}' -f $watch.Elapsed.TotalSeconds, (Reg '13FCC'), (Reg '13FBC'), (Reg '13FC0'), (Reg '13FC4'), (Reg '1415C')))
        Start-Sleep -Milliseconds 200
    } else { Start-Sleep -Milliseconds 500 }
}
$info = Get-ScheduledTaskInfo -TaskName $Task
"task result 0x{0:X}, end {1}Z" -f $info.LastTaskResult, [DateTime]::UtcNow.ToString('HH:mm:ss.fff')
if (Get-Process vrrtest -ErrorAction SilentlyContinue) { Stop-ScheduledTask -TaskName $Task; 'the program was stopped by the time limit' }
Unregister-ScheduledTask -TaskName $Task -Confirm:$false
if (Test-Path -LiteralPath $out) { Get-Content -LiteralPath $out } else { 'the program wrote no result' }
if ($Registers) { "register samples: $($samples.Count)"; $samples }
exit 0
