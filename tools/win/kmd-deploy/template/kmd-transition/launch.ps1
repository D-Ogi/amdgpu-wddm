# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Entry point for an independent scheduled task, after host admission.
param([Parameter(Mandatory)][string]$Directory,[Parameter(Mandatory)][string]$ManifestSha256)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy-state.ps1"
Assert-KmdLegacyState $Directory
$origin=[Diagnostics.Stopwatch]::GetTimestamp()
$frequency=[Diagnostics.Stopwatch]::Frequency
. "$PSScriptRoot\verify-stage.ps1"
$manifest=Assert-KmdStage $Directory $ManifestSha256
$tool=Join-Path $Directory 'bounded-child.exe'
& "$PSScriptRoot\watch.ps1" -Directory $Directory -Tool $tool -Origin $origin -Frequency $frequency
exit $LASTEXITCODE
