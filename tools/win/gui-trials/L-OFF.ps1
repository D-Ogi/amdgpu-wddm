# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# L-OFF: GUI-PLAN-v7, task 496. Infrastructure prepared only; no lab run recorded.
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Start','Observe','Stop','Cleanup','Supervise','Worker','Guard')][string]$Mode,
    [Parameter(Mandatory)][string]$ConfigPath
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\gui-trial-common.ps1"
Invoke-GuiTrial -Mode $Mode -ConfigPath $ConfigPath -Trial 'L-OFF' -Script $PSCommandPath
