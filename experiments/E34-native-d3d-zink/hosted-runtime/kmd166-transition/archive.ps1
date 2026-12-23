# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
$ErrorActionPreference='Stop'
$out='C:\BC250\m12\candidate07166'
& "$out\dispatch166.ps1" -Mode Cleanup
$files=@(Get-ChildItem -LiteralPath $out -File | Where-Object { $_.Extension -in '.txt','.err','.json','.log' })
$zip=Join-Path $out 'transition-receipts.zip'
if(Test-Path $zip){throw 'Archive exists'}
Compress-Archive -LiteralPath $files.FullName -DestinationPath $zip
