# UNIT, read only: the VRR counters and the flip totals of the driver summary.
$l=@(& 'C:\Program Files\amdgpu-wddm\tools\bc250kmd_cli.exe' log summary only 2>&1 | ForEach-Object { [string]$_ })
$l | Where-Object { $_ -match 'frame time|VRR|MPO3 flips|MPO3 reports|MPO3 check|flip flags|plane formats|UpdateMonitorLinkInfo|adapter info type  1[56]|adapter info type  ?16 |SetVidPnSourceAddress|independent|RecommendMonitor|SetTimings' }
$g=@(& 'C:\Program Files\amdgpu-wddm\tools\bc250kmd_cli.exe' log 2>&1 | ForEach-Object { [string]$_ })
"log lines $($g.Count)"; $g | Where-Object { $_ -match 'UpdateMonitorLinkInfo|VRR|vrr|freesync|modeset|connector-link: (commit|mode|train|enable|result)|commit [0-9]' } | Select-Object -First 24
