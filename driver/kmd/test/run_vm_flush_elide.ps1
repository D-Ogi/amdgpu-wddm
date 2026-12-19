#Requires -Version 7.0
param([string]$Out)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. "$repo\tools\build\common.ps1"
if (-not $Out) { $Out = Join-Path $repo 'scratch\vm-flush-elide' }
New-Item -ItemType Directory -Force $Out | Out-Null
$exe = Join-Path $Out 'vm_flush_elide_test.exe'
$src = Join-Path $PSScriptRoot 'vm_flush_elide_test.c'
$saved = Save-ProcessEnvironment
try {
    $null = Import-VsDevEnvironment $null $Out 'x64'
    & cl /nologo /W4 /WX /I"$repo\driver\shim\include" /Fe:$exe /Fo:$Out\ $src
    if ($LASTEXITCODE) { throw "compile failed ($LASTEXITCODE)" }
    & $exe
    if ($LASTEXITCODE) { throw "vm_flush_elide_test failed ($LASTEXITCODE)" }
} finally {
    Restore-ProcessEnvironment $saved
}
