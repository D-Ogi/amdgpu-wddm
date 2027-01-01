# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Run with pwsh. Use a private output directory. No SDK or GPU is necessary.
param([Parameter(Mandatory)][string]$OutputDir)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\d3d12-build.ps1"

function Assert-BuildResult($Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function New-TestCommand($Name, $Body) {
    [pscustomobject]@{
        Name = $Name
        Exe = Join-Path $PSHOME 'pwsh.exe'
        Flags = @('-NoProfile','-NonInteractive','-Command',('$ErrorActionPreference="Stop";' + $Body))
    }
}

function Assert-BuildFailure([scriptblock]$Body, $Message) {
    try { & $Body }
    catch {
        if (!$_.Exception.Message.Contains($Message)) { throw }
        return
    }
    throw "Expected an error with '$Message'"
}

$dir = Join-Path $OutputDir ("check-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir -Force | Out-Null
Push-Location -LiteralPath $dir
try {
    $one = New-Bc250TestBuild cl.exe /O2 /Zi /Fe:first.exe 'two words\lib.cpp' first.cpp engine.lib
    $two = New-Bc250TestBuild cl.exe /O2 /Zi /Fe:second.exe 'two words\lib.cpp' engine.lib
    Assert-BuildResult ($one.Flags[0] -ne $two.Flags[0] -and $one.Flags[1] -ne $two.Flags[1]) 'Shared object or compiler PDB'
    $split = Split-Bc250TestBuild $one engine.lib
    Assert-BuildResult (($split.Compile.Flags[2..6] -join '|') -eq '/O2|/Zi|two words\lib.cpp|first.cpp|/c') 'Compile inputs changed'
    Assert-BuildResult (($split.Link.Flags -join '|') -eq '/Zi|/Fe:first.exe|test-objects\first\lib.obj|test-objects\first\first.obj|engine.lib') 'Link inputs changed'
    Assert-BuildFailure { Split-Bc250TestBuild $two wrong.lib } 'Unexpected test recipe'
    $adapter = New-Bc250AdapterBuild clang-cl.exe /WX /O2 /MT /LD /Fe:check.dll 'one file.cpp' two.cpp engine.lib /link /DEBUG
    Assert-BuildResult (($adapter.Compile[0].Flags -join '|') -eq '/WX|/O2|/MT|/c|one file.cpp') 'Adapter compiler options changed'
    Assert-BuildResult (($adapter.Link -join '|') -eq '/WX|/LD|/Fe:check.dll|one file.obj|two.obj|engine.lib|/link|/DEBUG') 'Adapter link order changed'

    $producer = New-TestCommand engine 'Start-Sleep -Milliseconds 150; Set-Content ready yes'
    $producer | Add-Member -NotePropertyName Jobs -NotePropertyValue 1
    $consumer = New-TestCommand test 'if (!(Test-Path ready)) { exit 9 }; if ([Diagnostics.Process]::GetCurrentProcess().PriorityClass -ne "BelowNormal") { exit 8 }'
    Invoke-Bc250BuildBatch -Commands @($consumer) -Jobs 1 -Producer $producer
    Assert-BuildFailure { Invoke-Bc250BuildBatch @($consumer) 0 } 'invalid job count'

    # The first command fails after the other writer starts. Wait for that writer
    # to finish before the build returns, and do not start a third command.
    $bad = New-TestCommand broken.cpp 'for($i=0; $i -lt 200 -and !(Test-Path started); $i++){Start-Sleep -Milliseconds 50}; if (!(Test-Path started)) {exit 6}; Set-Content failed yes; exit 7'
    $writer = New-TestCommand other.cpp 'Set-Content started yes; for($i=0; $i -lt 200 -and !(Test-Path failed); $i++){Start-Sleep -Milliseconds 50}; Start-Sleep -Milliseconds 1000; Set-Content done yes'
    $late = New-TestCommand late.cpp 'Set-Content late yes'
    Assert-BuildFailure { Invoke-Bc250BuildBatch @($bad,$writer,$late) 2 } 'failed (7): broken.cpp'
    Assert-BuildResult ((Test-Path done) -and !(Test-Path late)) 'Did not drain running builds or started another build'
    $bad | Add-Member -NotePropertyName Jobs -NotePropertyValue 1
    Assert-BuildFailure { Invoke-Bc250BuildBatch @($late) 1 $bad } 'failed (7): broken.cpp'
    Assert-BuildResult (!(Test-Path late)) 'Started a build after the producer failed'
    $start = [DateTime]::UtcNow.AddMinutes(-1)
    $items = @(Get-Bc250BuildObjects @($one,$two,$split.Link))
    Assert-BuildResult ($items.Count -eq 7) 'A separate link step added objects'
    Assert-BuildResult ($items -contains 'test-objects\first\lib.obj') 'Missing object from a source path with spaces'
    Assert-BuildResult ($items -contains 'test-objects\second\compiler.pdb') 'Missing test compiler symbols'
    $items += 'engine-ddi\engine-ddi.lib','engine-ddi\analysis\commands.obj','amdgpu_wddm_d3d12.lib'
    $keep = 'amdgpu_wddm_d3d12.pdb','check.dll','first.exe','second.log','other.obj','test-objects\first\other.obj','stale.obj'
    foreach ($name in $items + $keep) {
        New-Item -ItemType File -Path $name -Force | Out-Null
    }
    (Get-Item -LiteralPath 'stale.obj').LastWriteTimeUtc = $start.AddMinutes(-1)
    foreach ($badName in '..\other.obj','*.pdb','first.exe','amdgpu_wddm_d3d12.pdb','engine-ddi\..\other.obj') {
        Assert-BuildFailure { Remove-Bc250BuildObjects $dir ($items + $badName) $start } 'Unexpected intermediate'
        Assert-BuildResult (Test-Path -LiteralPath $items[0]) 'Removed part of an invalid list'
    }
    # A reader without delete sharing must not prevent cleanup of later files.
    $busy = Join-Path $dir 'a-busy.obj'
    $reader = [IO.File]::Open($busy, 'CreateNew', 'ReadWrite', 'Read')
    try {
        $warnings = @(Remove-Bc250BuildObjects $dir ($items + 'a-busy.obj' + 'stale.obj' + 'absent.pdb') $start 3>&1)
        Assert-BuildResult ($warnings.Count -eq 1 -and $warnings[0] -is [Management.Automation.WarningRecord] -and
            $warnings[0].Message.Contains($busy)) 'Expected one warning with the busy file name'
        Assert-BuildResult (Test-Path -LiteralPath $busy) 'Lost the busy file'
    } finally {
        $reader.Dispose()
    }
    Remove-Bc250BuildObjects $dir @('a-busy.obj') $start
    Assert-BuildResult (!(Test-Path -LiteralPath $busy)) 'Still present after closing the reader'
    foreach ($name in $items) { Assert-BuildResult (!(Test-Path -LiteralPath $name)) "Still present: $name" }
    foreach ($name in $keep) { Assert-BuildResult (Test-Path -LiteralPath $name) "Lost: $name" }
    'PASS D3D12 intermediate file selection and removal'
    'PASS D3D12 build arguments, isolation, job budget, priority and error handling'
} finally {
    Pop-Location
}
