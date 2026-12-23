# UNIT, read only: what the verifier does now, over 6 s, and its stored settings.
function Get-Row([string]$p){ (verifier /query 2>&1 | Select-String -Pattern $p | Select-Object -First 1) -replace '\s+',' ' }
"$(Get-Row 'Trims:')"; Start-Sleep -Seconds 6; "$(Get-Row 'Trims:')"
verifier /query 2>&1 | Select-String -Pattern 'MODULE|Synchronize|AcquireSpin|Pool Allocations' | Select-Object -First 9 | ForEach-Object { "$_".Trim() }
$k=Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management'; "level 0x{0:X} drivers '{1}' options {2} rule {3}" -f $k.VerifyDriverLevel,$k.VerifyDrivers,$k.VerifierOptions,$k.VerifierRuleClasses
Get-Item 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management' | ForEach-Object { $_.GetValueNames() | Where-Object { $_ -match 'erif' } }
