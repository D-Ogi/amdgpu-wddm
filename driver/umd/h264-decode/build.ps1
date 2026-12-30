# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds the host test of the H.264 decoder: the syntax library, the CPU reference reconstruction and
# h264dec_host.exe. No GPU, no WDK: headers and import libraries come from the SDK NuGet packages under -Kits,
# the compiler is explicit (clang-cl by default), and Visual Studio supplies its CRT and linker. Same flow as
# driver\umd\mft-h264\build.ps1.
#
#   pwsh driver\umd\h264-decode\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget
#
# Gates, in order, each one fatal:
#   1. every source compiles with /W4 /WX;
#   2. h264dec_host.exe imports no C runtime DLL;
#   3. h264dec_host --selftest passes;
#   4. with -Streams, every supported picture matches its reference decode. An unsupported picture
#      does not excuse a mismatch in a different picture of the same stream.
#      -Streams takes several roots, so the conformance packages and the generated streams make one verdict.
param(
    [ValidateSet('clang-cl', 'msvc')][string]$Compiler = 'clang-cl',
    [string]$MsvcReason = '',
    [string]$Kits,
    [string]$Out,
    [string]$KitVersion = '10.0.26100.0',
    [string[]]$Streams = @(),
    # Each stream's pictures are reconstructed a second time with the GPU passes and compared byte for
    # byte. Use -GpuCompare:$false only to tell a GPU difference from a decode difference.
    [bool]$GpuCompare = $true
)

$root = if ($env:BC250_ROOT) { $env:BC250_ROOT }
        else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }
if (-not $Kits) { $Kits = Join-Path $root 'toolchain\nuget' }
if (-not $Out) { $Out = Join-Path $root 'scratch\build\h264-decode' }

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$shared = (Resolve-Path (Join-Path $here '..\h264')).Path
$compilerRepo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
. (Join-Path $compilerRepo 'tools\build\umd-compiler.ps1')

$envInfo = Initialize-Bc250H264Build -Root $root -Kits $Kits -Out $Out -KitVersion $KitVersion -Compiler $Compiler -MsvcReason $MsvcReason -Repo $compilerRepo
$msvc = $envInfo.Msvc
$cl = $envInfo.Cl
$link = $envInfo.Link
$dumpbin = $envInfo.Dumpbin
$sdk = $envInfo.Sdk
$sdkLib = $envInfo.SdkLib
$fxc = $envInfo.Fxc

$inc = @("/I$(Join-Path $msvc.FullName 'include')",
         "/I$sdk\Include\$KitVersion\ucrt",
         "/I$sdk\Include\$KitVersion\um",
         "/I$sdk\Include\$KitVersion\shared",
         "/I$here\syntax", "/I$shared")
# /std:c++20, the standard the D3D11 shell builds with (tools\build\test-umd-ddi-draw.ps1). The decoder
# code builds inside that shell in the end, so the two must agree. It is also what lets dxva\ include
# dxva.h: the colour space enumerators of that header shift a negative value, which is a constant
# expression from C++20 and undefined behaviour before it, so at C++17 clang refuses the header.
$cflags = @('/nologo', '/c', '/W4', '/WX', '/O2', '/MT', '/EHsc', '/std:c++20', '/GR-', '/Z7',
            '/DWIN32_LEAN_AND_MEAN', '/DNOMINMAX', '/Brepro', '/Zc:inline', '/FC',
            "/d1trimfile:$compilerRepo")
$libpath = @("/LIBPATH:$(Join-Path $msvc.FullName 'lib\x64')",
             "/LIBPATH:$sdkLib\ucrt\x64", "/LIBPATH:$sdkLib\um\x64")
# d3d11.lib: the GPU back end's byte-equality test runs the passes on a device of this PC. The gate below
# reports the comparison. No other part of the host test uses Direct3D.
# d3dcompiler.lib: tests\submit_gate.cpp compiles its own two-line control shaders, so that a failure
# there is the submission pattern and not a shader of the decoder.
$libs = @('kernel32.lib', 'd3d11.lib', 'd3dcompiler.lib')

# The compute shaders of the GPU back end, compiled offline with fxc of the same SDK package, as the
# encoder does it. /I $shared resolves h264/h264_norm.hlsli and h264/h264_intra.hlsli.
$shaderDir = Join-Path $here 'gpu\shaders'
$gen = Join-Path $shaderDir 'gen'
New-Item -ItemType Directory -Force $gen | Out-Null
$shaders = @(
    @{ File = 'cs_intra.hlsl'; Entry = 'CSIntra'; Header = 'cs_intra.h' },
    @{ File = 'cs_deblock.hlsl'; Entry = 'CSDeblock'; Header = 'cs_deblock.h' },
    @{ File = 'cs_inter.hlsl'; Entry = 'CSInter'; Header = 'cs_inter.h' },
    @{ File = 'cs_export.hlsl'; Entry = 'CSExport'; Header = 'cs_export.h' },
    @{ File = 'cs_upload_export.hlsl'; Entry = 'CSUploadExport'; Header = 'cs_upload_export.h' }
)
foreach ($s in $shaders) {
    Invoke-Bc250H264FxcShader -Fxc $fxc -Target 'cs_5_0' -Entry $s.Entry `
        -Source (Join-Path $shaderDir $s.File) -OutHeader (Join-Path $gen $s.Header) `
        -IncludeDir $shared -StripListing
}

function Invoke-Tool([string]$exe, [string[]]$toolArgs, [string]$what) {
    Invoke-Bc250H264Tool -Exe $exe -CompilerExe $cl -Repo $compilerRepo -ToolArgs $toolArgs -What $what
}

$sources = @((Join-Path $shared 'h264_tables.cpp'), (Join-Path $shared 'cabac_tables.cpp')) +
           (@('syntax\bitreader.cpp', 'syntax\slice_header.cpp', 'syntax\cavlc.cpp', 'syntax\cavlc_reader.cpp',
              'syntax\cabac_reader.cpp', 'syntax\ref_lists.cpp', 'syntax\scaling.cpp',
              'syntax\picture_decoder.cpp', 'reference\reconstruct.cpp',
              'cpu\cpu_store.cpp', 'cpu\avx2_kernels.cpp', 'cpu\row_reconstructor.cpp', 'cpu\row_pipeline.cpp',
              'gpu\passes.cpp',
              'gpu\picture_store.cpp', 'gpu\pass_runner.cpp', 'gpu\export_pass.cpp', 'gpu\upload_export.cpp', 'gpu\decoder.cpp',
              'gpu\d3d11_executor.cpp', 'dxva\picture_params.cpp', 'dxva\frame_decoder.cpp',
              'tests\gpu_gate.cpp', 'tests\submit_gate.cpp', 'tests\host_model.cpp', 'tests\dxva_frames.cpp',
              'tests\h264dec_host.cpp') |
              ForEach-Object { Join-Path $here $_ })
$objs = @()
foreach ($c in $sources) {
    $obj = Join-Path $Out ([IO.Path]::GetFileNameWithoutExtension($c) + '.obj')
    Invoke-Tool $cl ($cflags + $inc + @("/Fo$obj", $c)) "cl $([IO.Path]::GetFileName($c))"
    $objs += $obj
}
$exe = Join-Path $Out 'h264dec_host.exe'
Invoke-Tool $link (@('/nologo', '/Brepro', '/INCREMENTAL:NO', "/OUT:$exe") + $objs + $libpath + $libs) 'link h264dec_host'

Assert-Bc250NoCrtImport -Dumpbin $dumpbin -Binary $exe

& $exe --selftest
if ($LASTEXITCODE -ne 0) { throw "h264dec_host --selftest failed ($LASTEXITCODE)" }

if ($Streams) {
    # A stream directory holds one bitstream and a decode of it: ref.yuv, or the files of an ITU-T H.264.1
    # conformance package. There the cropped (nogray) or the no-repetition (norpt) file is the decoder output,
    # and *_rec.* or *_dec.yuv is the next choice.
    $results = @()
    $dirs = @()
    foreach ($root in $Streams) { $dirs += Get-ChildItem -LiteralPath $root -Directory | Sort-Object Name }
    foreach ($d in $dirs) {
        $files = Get-ChildItem -LiteralPath $d.FullName -File -Recurse
        $stream = $files | Where-Object { $_.Extension -in '.264', '.jsv', '.h264', '.26l', '.avc', '.jvt' } | Select-Object -First 1
        $ref = $files | Where-Object { $_.Name -eq 'ref.yuv' } | Select-Object -First 1
        if (-not $ref) { $ref = $files | Where-Object { $_.Name -match '(nogray|norpt)\.yuv$' } | Select-Object -First 1 }
        if (-not $ref) { $ref = $files | Where-Object { $_.Name -match '(_rec\.(qcif|yuv)|_dec\.yuv)$' } | Select-Object -First 1 }
        if (-not $ref) { $ref = $files | Where-Object { $_.Extension -eq '.yuv' } | Select-Object -First 1 }
        if (-not $stream -or -not $ref) { continue }
        $decodeArgs = @('--decode', $stream.FullName, '--ref', $ref.FullName)
        if ($GpuCompare) { $decodeArgs += '--gpu' }
        $log = & $exe @decodeArgs 2>&1
        $code = $LASTEXITCODE
        # The host excludes unsupported pictures from every comparison. A reported difference
        # therefore fails the stream even if a regressed host also returns the unsupported code.
        $mismatch = $log -match '^(compare: .*fail |(gpu|store|export|dxva|cpu|pipe): .*differ )[1-9]'
        $state = if ($mismatch) { 'FAIL' } else {
            switch ($code) { 0 { 'pass' } 3 { 'not implemented yet' } default { 'FAIL' } }
        }
        $compare = ($log | Select-String '^compare:' | Select-Object -Last 1).Line
        $problem = ($log | Select-String '^first problem:' | Select-Object -First 1).Line
        $gpuLine = ($log | Select-String '^gpu:' | Select-Object -Last 1).Line
        $gpuProblem = ($log | Select-String '^first gpu problem:' | Select-Object -First 1).Line
        Write-Host ("  {0,-24} {1,-20} {2} {3}" -f $d.Name, $state, $compare, $problem)
        if ($gpuLine) { Write-Host ("  {0,-24} {1} {2}" -f '', $gpuLine, $gpuProblem) }
        $storeLine = ($log | Select-String '^store:' | Select-Object -Last 1).Line
        $storeProblem = ($log | Select-String '^first store problem:' | Select-Object -First 1).Line
        if ($storeLine) { Write-Host ("  {0,-24} {1} {2}" -f '', $storeLine, $storeProblem) }
        $exportLine = ($log | Select-String '^export:' | Select-Object -Last 1).Line
        $exportProblem = ($log | Select-String '^first export problem:' | Select-Object -First 1).Line
        if ($exportLine) { Write-Host ("  {0,-24} {1} {2}" -f '', $exportLine, $exportProblem) }
        $dxvaLine = ($log | Select-String '^dxva:' | Select-Object -Last 1).Line
        $dxvaProblem = ($log | Select-String '^first dxva problem:' | Select-Object -First 1).Line
        if ($dxvaLine) { Write-Host ("  {0,-24} {1} {2}" -f '', $dxvaLine, $dxvaProblem) }
        $dxvaEqual = 0; $dxvaDiffer = 0
        if ($dxvaLine -match 'byte-equal (\d+), differ (\d+)') {
            $dxvaEqual = [int]$Matches[1]; $dxvaDiffer = [int]$Matches[2]
        }
        $gpuEqual = 0; $gpuDiffer = 0; $gpuMissing = 0
        if ($gpuLine -match 'byte-equal (\d+), differ (\d+), passes missing (\d+)') {
            $gpuEqual = [int]$Matches[1]; $gpuDiffer = [int]$Matches[2]; $gpuMissing = [int]$Matches[3]
        }
        $storeEqual = 0; $storeDiffer = 0; $storeUploaded = 0
        if ($storeLine -match 'byte-equal (\d+), differ (\d+), uploaded (\d+)') {
            $storeEqual = [int]$Matches[1]; $storeDiffer = [int]$Matches[2]; $storeUploaded = [int]$Matches[3]
        }
        $exportEqual = 0; $exportDiffer = 0
        if ($exportLine -match 'byte-equal (\d+), differ (\d+)') {
            $exportEqual = [int]$Matches[1]; $exportDiffer = [int]$Matches[2]
        }
        $results += [pscustomobject]@{ Name = $d.Name; State = $state
                                       GpuEqual = $gpuEqual; GpuDiffer = $gpuDiffer; GpuMissing = $gpuMissing
                                       StoreEqual = $storeEqual; StoreDiffer = $storeDiffer
                                       StoreUploaded = $storeUploaded
                                       ExportEqual = $exportEqual; ExportDiffer = $exportDiffer
                                       DxvaEqual = $dxvaEqual; DxvaDiffer = $dxvaDiffer }
    }
    $failed = @($results | Where-Object State -eq 'FAIL')
    Write-Host ("streams: pass {0}, fail {1}, not implemented yet {2}" -f @($results | Where-Object State -eq 'pass').Count,
                $failed.Count, @($results | Where-Object State -eq 'not implemented yet').Count)
    if ($GpuCompare) {
        $sum = $results | Measure-Object -Property GpuEqual, GpuDiffer, GpuMissing -Sum
        Write-Host ("gpu pictures: byte-equal {0}, differ {1}, passes missing {2}" -f
                    ($sum | Where-Object Property -eq 'GpuEqual').Sum,
                    ($sum | Where-Object Property -eq 'GpuDiffer').Sum,
                    ($sum | Where-Object Property -eq 'GpuMissing').Sum)
        # The same pictures with the store resident on the GPU, which is what the driver does.
        # Uploaded counts the pictures this path could not produce and took from the CPU reference, so
        # that one of them does not write off the rest of a stream.
        $store = $results | Measure-Object -Property StoreEqual, StoreDiffer, StoreUploaded -Sum
        Write-Host ("store pictures: byte-equal {0}, differ {1}, uploaded {2}" -f
                    ($store | Where-Object Property -eq 'StoreEqual').Sum,
                    ($store | Where-Object Property -eq 'StoreDiffer').Sum,
                    ($store | Where-Object Property -eq 'StoreUploaded').Sum)
        # The export of those pictures into an NV12 surface, which is how a picture leaves the
        # decoder. Only a slot that already matched the reference is exported.
        $export = $results | Measure-Object -Property ExportEqual, ExportDiffer -Sum
        Write-Host ("export pictures: byte-equal {0}, differ {1}" -f
                    ($export | Where-Object Property -eq 'ExportEqual').Sum,
                    ($export | Where-Object Property -eq 'ExportDiffer').Sum)
        # The whole frame path of the driver: the DXVA buffers through dxva::FrameDecoder, recorded on
        # a deferred context, run with RestoreContextState TRUE, and compared at the NV12 surface.
        $dxva = $results | Measure-Object -Property DxvaEqual, DxvaDiffer -Sum
        Write-Host ("dxva pictures: byte-equal {0}, differ {1}" -f
                    ($dxva | Where-Object Property -eq 'DxvaEqual').Sum,
                    ($dxva | Where-Object Property -eq 'DxvaDiffer').Sum)
    }
    if ($failed) { throw "streams that do not match: $(($failed | ForEach-Object Name) -join ', ')" }
}

Get-Item $exe | ForEach-Object { '{0,9}  {1,-20}  sha256 {2}' -f $_.Length, $_.Name, (Get-FileHash -LiteralPath $_.FullName).Hash }
