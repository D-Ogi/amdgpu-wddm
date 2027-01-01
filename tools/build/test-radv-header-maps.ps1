# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# Run with -Out <new test directory>. No SDK or compiler is necessary.
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
$root = (New-Item -ItemType Directory -Path $Out).FullName
$src = Join-Path $root 'mesa'
$build = (New-Item -ItemType Directory -Path "$root\build").FullName
$db = Join-Path $build 'compile_commands.json'
$absolute = "/clang:-fdebug-prefix-map=$src\include\vulkan/vulkan_core.h=$src\include\vulkan\vulkan_core.h"
$relative = "/clang:-fdebug-prefix-map=..\mesa\include\vulkan/vulkan_core.h=$src\include\vulkan\vulkan_core.h"
$base = "/clang:-fdebug-prefix-map=..\mesa=$src"
$radv = @{output='src/amd/vulkan/radv.obj'; command="clang-cl $base $absolute $relative"}
$vulkan = @{output='src\vulkan\runtime\vk.obj'; command=('clang-cl "{0}" "{1}" "{2}"' -f $base,$absolute,$relative)}
function Assert-Refused($Rows, $Pattern) {
    ConvertTo-Json -InputObject $Rows | Set-Content -LiteralPath $db
    try { $null = Test-RadvHeaderMaps $src $build }
    catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw }
        return
    }
    throw "Accepted an invalid configuration ($Pattern)"
}
Assert-Refused @($radv,$vulkan) 'No vulkan_core.h'
$null = New-Item -ItemType File -Path "$src\include\vulkan\vulkan_core.h" -Force
foreach ($key in '-Dc_args=', '-Dcpp_args=') {
    $argsList = Add-ReproducibleMesonOptions @() $src $build -Compiler clang-cl
    $option = @($argsList | Where-Object { $_.StartsWith($key) })
    if ($option.Count -ne 1 -or !$option[0].EndsWith("$base $absolute $relative")) {
        throw "Unexpected map order for $key"
    }
}
$result = Test-RadvHeaderMaps $src $build
if ($result.commands.radv -ne 1 -or $result.commands.vulkan -ne 1) { throw 'Wrong command count' }
Assert-Refused @() 'Missing RADV'
Assert-Refused @($radv) 'Missing RADV'
Assert-Refused @($vulkan) 'Missing RADV'
foreach ($bad in @($base, "$base $absolute", "$base $relative", "$absolute $relative", "$absolute $relative $base",
                   "$base $absolute $relative.bad")) {
    $broken = @{output='src/amd/vulkan/other.obj'; command="clang-cl $bad"}
    Assert-Refused @($vulkan,$radv,$broken) 'debug path map for src/amd/vulkan/other.obj'
}
Write-Output 'PASS RADV header maps'
