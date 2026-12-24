# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([Parameter(Mandatory)][ValidateSet('Cpu','Gpu')][string]$Phase)
$ErrorActionPreference='Stop'
try {
 & "$PSScriptRoot\phase.ps1" -Phase $Phase *> "$PSScriptRoot\$Phase-console.log"
} catch {
 $_ | Out-String | Set-Content "$PSScriptRoot\$Phase-console.err"
 exit 1
}
