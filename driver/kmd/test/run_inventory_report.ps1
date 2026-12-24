# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Run each negative control before the clean packer and the Python reader.
param(
    [Parameter(Mandatory)][string]$Root,
    [Parameter(Mandatory)][string]$Out,
    [switch]$Plan
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$kmd = (Resolve-Path "$PSScriptRoot/..").Path
$trace = (Resolve-Path "$kmd/../../tools/trace").Path
$cc = (Resolve-Path "$Root/toolchain/llvm-23.1.4-win64/bin/clang-cl.exe").Path
$mingw = (Resolve-Path "$Root/toolchain/llvm-mingw-20261020-ucrt-x86_64").Path
$source = Get-Content -LiteralPath "$kmd/inventory_report.c" -Raw
# Each change must compile and fail the named assertion.
$mutations = [ordered]@{
    capacity = @('Capacity < bytes', 'Capacity <= bytes', 'Pack(&in, p, 804')
    limit    = @('return NAGI_REPORT_TOO_LONG;', 'return NAGI_REPORT_INVALID;', 'NAGI_REPORT_TOO_LONG')
    missing  = @('return NAGI_REPORT_NO_DATA;', 'return NAGI_REPORT_INVALID;', 'NAGI_REPORT_NO_DATA')
    resource = @('p, Input->Resources, Input->ResourceBytes)', 'p, Input->Resources, Input->ResourceBytes - 1)', 'memcmp(p + 88')
    image    = @('p, Input->Image, Input->ImageBytes)', 'p, Input->Image, Input->ImageBytes - 1)', 'memcmp(p + 148')
    harvest  = @('p[11] = b->Harvest;', 'p[11] = 1;', 'row[11] == i % 3')
    end      = @('Buffer, bytes - 4)', 'Buffer, bytes - 8)', 'Read32(p + 800)')
}
foreach ($edit in $mutations.Values) {
    if ($source.Split([string[]]@($edit[0]), [StringSplitOptions]::None).Count -ne 2) {
        throw "Expected one occurrence of $($edit[0])"
    }
}
if ($Plan) {
    "Inventory report in $Out. Controls $($mutations.Keys -join ', '), clean packer and reader."
    exit 0
}

New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).Path
$env:TEMP = $env:TMP = $Out
$env:INCLUDE = $env:LIB = $env:CL = $env:_CL_ = ''
$flags = @('/nologo','/TC','/W4','/WX','/c','/Zl','/clang:-O2','/std:c17','/clang:-ffreestanding',
           '/clang:-nostdlibinc','/clang:-march=x86-64-v3','/clang:--target=x86_64-w64-windows-gnu',
           '/clang:-fms-extensions',"/I$kmd","/clang:-isystem$mingw/include")
& $cc @flags "/Fo$Out/test.obj" "$PSScriptRoot/inventory_report_test.c"
if ($LASTEXITCODE) { throw 'Cannot compile the inventory test' }
foreach ($name in @($mutations.Keys) + 'clean') {
    $file = "$kmd/inventory_report.c"
    if ($name -ne 'clean') {
        $edit = $mutations[$name]
        $file = "$Out/control-$name.c"
        [IO.File]::WriteAllText($file, $source.Replace($edit[0], $edit[1]))
    }
    & $cc @flags "/Fo$Out/$name.obj" $file
    if ($LASTEXITCODE) { throw "Cannot compile $name" }
    & "$mingw/bin/clang.exe" -fuse-ld=lld '-Wl,--threads=1' -o "$Out/$name.exe" "$Out/$name.obj" "$Out/test.obj"
    if ($LASTEXITCODE) { throw "Cannot link $name" }
    $lines = @(& "$Out/$name.exe" "$Out/$name.bin")
    $code = $LASTEXITCODE
    $lines | Tee-Object -FilePath "$Out/$name.log"
    if ($name -eq 'clean') {
        if ($code -ne 0 -or $lines -notcontains 'PASS inventory packer') { throw 'Packer test failed' }
    } else {
        $witness = [regex]::Escape($edit[2])
        if ($code -ne 1 -or !($lines -match "^FAIL \d+ .*$witness")) { throw "Unexpected result for $name" }
        "PASS caught $name"
    }
}
& python -I -B "$trace/test_inventory_report.py" "$Out/clean.bin"
if ($LASTEXITCODE) { throw 'Inventory reader test failed' }
exit 0
