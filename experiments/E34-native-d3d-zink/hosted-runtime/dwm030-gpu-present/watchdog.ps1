# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
$ErrorActionPreference='Stop'
Start-Sleep -Seconds 300
try {& C:\BC250\m13\dwm-hosted030\restore.ps1 -Restart *> C:\BC250\m13\dwm-hosted030\watchdog.log} catch {$_ | Out-String | Add-Content C:\BC250\m13\dwm-hosted030\watchdog.log;exit 1}
& logman stop BC250G0Dwm030 -ets *> C:\BC250\m13\dwm-hosted030\etw-watchdog-stop.log
Get-ScheduledTask -TaskName BC250-G0-Composition030 -ErrorAction SilentlyContinue | Stop-ScheduledTask -ErrorAction SilentlyContinue
