# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# Host test of scratch-input-guard.ps1. It builds small repositories under -Out, each with the four declaration files
# the guard reads and one recipe, and checks the verdict:
#   a planted input under scratch, in each of the five places the guard reads   REFUSED, one finding that names it
#   each allowed output class                                                   no finding
#   a path that is still to move                                                no finding, listed as pending
#   an absolute path with scratch in the middle                                 REFUSED as an absolute path
#   pwsh -File tools\quality\test-scratch-input-guard.ps1 -Out <dir>
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
$guard = Join-Path $PSScriptRoot 'scratch-input-guard.ps1'
$passed = 0
function Assert([bool]$Ok, [string]$What) { if (-not $Ok) { throw "FAIL: $What" }; $script:passed++ }

$root = Join-Path ([IO.Path]::GetFullPath($Out)) ('scratch-guard-' + [guid]::NewGuid().ToString('N').Substring(0, 8))

function New-Repo {
    # One repository with the four declaration files and one recipe. Each argument names what that place holds.
    # -RecipeLine writes the whole default line of the recipe, for the forms a path can be written in.
    # -GateScriptInput plants a path in build-release.ps1, one of the scripts the guard reads beside the recipes.
    param([string]$ContextInput = '{root}/toolchain/nuget', [string]$Checkout = 'src/fork',
          [string]$FileSource = 'toolchain/dist/a.exe', [string]$EngineCheckout = 'src/vkd3d-proton',
          [string]$RecipeDefault = 'toolchain/build-py', [string]$RecipeName = 'tools/build/one.ps1',
          [string]$RecipeLine = '', [string]$GateScriptInput = '')
    $dir = Join-Path $root ([guid]::NewGuid().ToString('N').Substring(0, 8))
    foreach ($sub in 'tools\release', 'tools\quality', 'driver\umd\d3d12\engine-ddi', 'tools\build') {
        New-Item -ItemType Directory -Force (Join-Path $dir $sub) | Out-Null
    }
    $context = [ordered]@{ schema = 1; recipes = @([ordered]@{ recipe = $RecipeName
                inputs = @([ordered]@{ path = $ContextInput; required = $true; parameter = 'Kits' }) }) }
    [IO.File]::WriteAllText((Join-Path $dir 'tools\release\build-context-inputs.json'), (ConvertTo-Json -Depth 6 $context))
    $sources = [ordered]@{ schema = 4
        repositories = [ordered]@{ fork = [ordered]@{ url = 'https://example.invalid/fork'; checkouts = @($Checkout) } }
        files = @([ordered]@{ path = 'payload/a.exe'; source = $FileSource; sha256 = ('0' * 64) }) }
    [IO.File]::WriteAllText((Join-Path $dir 'tools\release\release-sources.json'), (ConvertTo-Json -Depth 6 $sources))
    $pin = [ordered]@{ schema = 3; source_checkouts = @($EngineCheckout); commit = ('a' * 40)
        header_path = 'libs/ddi/h.h'; vulkan_headers_path = 'khronos/Vulkan-Headers/include' }
    [IO.File]::WriteAllText((Join-Path $dir 'driver\umd\d3d12\engine-ddi\engine-abi.json'), (ConvertTo-Json -Depth 6 $pin))
    # Every script of the three directories is read with the recipes, so each directory holds one at least.
    [IO.File]::WriteAllText((Join-Path $dir 'tools\quality\quick.ps1'), "param([string]`$Workspace)`n")
    [IO.File]::WriteAllText((Join-Path $dir 'tools\build\run-radv-meson-tests.ps1'), "param([string]`$Build)`n")
    $releaseBody = "param([string]`$Root)`n"
    if ($GateScriptInput) { $releaseBody += "`$tool = Join-Path `$Root '$GateScriptInput'`n" }
    [IO.File]::WriteAllText((Join-Path $dir 'tools\release\build-release.ps1'), $releaseBody)
    $line = if ($RecipeLine) { $RecipeLine } else { "if (-not `$PythonPath) { `$PythonPath = Join-Path `$root '$RecipeDefault' }" }
    New-Item -ItemType Directory -Force (Join-Path $dir (Split-Path ($RecipeName -replace '/', '\'))) | Out-Null
    [IO.File]::WriteAllText((Join-Path $dir ($RecipeName -replace '/', '\')), "param([string]`$PythonPath)`n$line`n")
    $dir
}

function Invoke-Guard([string]$Dir) {
    $text = @(& pwsh -NoProfile -File $guard -Repo $Dir 2>&1 | ForEach-Object { [string]$_ })
    [ordered]@{ exit = $LASTEXITCODE; text = $text; joined = ($text -join ' | ') }
}

# 1. A clean repository: nothing under scratch at all.
$g = Invoke-Guard (New-Repo)
Assert ($g.exit -eq 0) "a repository with no scratch path passes: $($g.joined)"
Assert ($g.joined -match 'no build input under scratch') "the clean verdict says so: $($g.joined)"

# 2. A planted input, one place at a time. Each place must be named in the finding.
$planted = 'scratch/m99/planted/header.h'
$places = @(
    @{ args = @{ ContextInput = "{root}/$planted" }; names = 'build-context-inputs.json' }
    @{ args = @{ Checkout = 'scratch/m99/planted' }; names = 'checkout of fork' }
    @{ args = @{ FileSource = $planted }; names = 'source of payload/a.exe' }
    @{ args = @{ EngineCheckout = 'scratch/m99/planted' }; names = 'checkout of the engine fork' }
    @{ args = @{ RecipeDefault = 'scratch\m99\planted' }; names = 'tools/build/one.ps1' }
)
foreach ($place in $places) {
    $args1 = @($place.args)[0]
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 1) "a planted input in $($place.names) is refused: $($g.joined)"
    Assert ($g.joined -match 'REFUSED: 1 build input') "one planted input is one finding: $($g.joined)"
    Assert ($g.joined -match [regex]::Escape($place.names)) "the finding names the place $($place.names): $($g.joined)"
    Assert ($g.joined -match 'scratch/m99/planted') "the finding names the path: $($g.joined)"
}

# 3. Each allowed output class, in the place a recipe writes it: the output directory of a recipe.
foreach ($class in 'scratch/build/tpm-engine', 'scratch/build/efi-stage/stage.lib', 'scratch/tmp',
    'scratch/sccache', 'scratch/ccache', 'scratch/repro-builds/bt', 'scratch/repro-builds/packagecache',
    'scratch/t39/release/set-39v10/artifacts/release/kmd-rel/bc250kmd.sys') {
    $args1 = @{ RecipeDefault = ($class -replace '/', '\') }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 0) "the output class $class is allowed in a recipe: $($g.joined)"
    Assert ($g.joined -match 'output of the job: 1 path') "the output class $class is counted once: $($g.joined)"
}
# The release set output class also appears as the source of a registered file.
$args1 = @{ FileSource = 'scratch/t39/release/set-39v10/artifacts/release/kmd-rel/bc250kmd.sys' }
$g = Invoke-Guard (New-Repo @args1)
Assert ($g.exit -eq 0) "a registered source in the set output directory is allowed: $($g.joined)"

# 4. A path that is still to move: no finding, and the guard lists it.
foreach ($later in 'scratch/forksync/dxvk', 'scratch/ledger/ledger.py', 'scratch/cleanup-250/size-guard.py',
    'scratch/m10/wsi-final/radeon_icd.json') {
    $args1 = @{ Checkout = $later }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 0) "$later is still to move, not a finding: $($g.joined)"
    Assert ($g.joined -match 'still to move') "the guard lists $later as still to move: $($g.joined)"
    Assert ($g.joined -match [regex]::Escape($later)) "the pending line names $later`: $($g.joined)"
}

# 5. An absolute path with scratch in the middle: refused, and for its own reason.
$args1 = @{ RecipeDefault = 'P:\BC-250\scratch\t39\tpm-core-check\src' }
$g = Invoke-Guard (New-Repo @args1)
Assert ($g.exit -eq 1) "an absolute scratch literal is refused: $($g.joined)"
Assert ($g.joined -match 'an absolute path, not one derived from the workspace root') "the reason is the absolute path: $($g.joined)"

# 6. A declaration that names a recipe the repository does not hold is a finding of its own, so the guard cannot
#    pass by reading nothing.
$dir = New-Repo
Remove-Item -LiteralPath (Join-Path $dir 'tools\build\one.ps1') -Force
$g = Invoke-Guard $dir
Assert ($g.exit -eq 1 -and $g.joined -match 'does not hold: tools/build/one.ps1') "an absent recipe is a finding: $($g.joined)"

# 7. One input, both forms of a PowerShell string: the constant and the expandable string with the workspace root in
#    front. Both name the same place, so both get the same verdict. The guard read constants only, and the form that
#    passed was the more natural of the two.
$constant = "if (-not `$PythonPath) { `$PythonPath = Join-Path `$root 'scratch\m99\planted\py' }"
$expandable = "if (-not `$PythonPath) { `$PythonPath = `"`$root\scratch\m99\planted\py`" }"
$verdicts = @()
foreach ($form in @(@{ what = 'a constant string'; line = $constant }, @{ what = 'an expandable string'; line = $expandable })) {
    $args1 = @{ RecipeLine = $form.line }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 1) "a planted input written as $($form.what) is refused: $($g.joined)"
    Assert ($g.joined -match 'REFUSED: 1 build input') "$($form.what) is one finding: $($g.joined)"
    Assert ($g.joined -match 'scratch/m99/planted/py \(an input under scratch that no table names\)') `
        "$($form.what) gets the input verdict, not the absolute-path one: $($g.joined)"
    $verdicts += @($g.text | Where-Object { $_ -match 'scratch/m99/planted/py' }) -join ''
}
Assert ($verdicts.Count -eq 2 -and $verdicts[0] -eq $verdicts[1]) "one input gets one verdict, whichever form writes it: $($verdicts -join ' VERSUS ')"
# The same two forms for an output: an expandable string, and one whose root is a subexpression with brackets of its
# own, the form the two window tools of tools\win use.
foreach ($line in "if (-not `$Out) { `$Out = `"`$root\scratch\build\one`" }",
    "if (-not `$Out) { `$Out = `"`$(if (`$env:BC250_ROOT) { `$env:BC250_ROOT } else { (Resolve-Path '..').Path })\scratch\build\one`" }") {
    $args1 = @{ RecipeLine = $line }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 0) "an output written with a variable in front is allowed: $($g.joined)"
    Assert ($g.joined -match 'output of the job: 1 path') "it is counted as one output: $($g.joined)"
}

# 8. An output prefix matches a directory, not any name that starts with its letters. scratch\tmpdata is not TEMP.
foreach ($class in 'scratch/tmp', 'scratch/tmp/vs', 'scratch/sccache/clang') {
    $args1 = @{ RecipeDefault = ($class -replace '/', '\') }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 0) "$class is the output class itself: $($g.joined)"
}
foreach ($near in 'scratch/tmpdata/in.json', 'scratch/tmp-inputs/in.json', 'scratch/sccache-fixtures/in.json') {
    $args1 = @{ ContextInput = "{root}/$near" }
    $g = Invoke-Guard (New-Repo @args1)
    Assert ($g.exit -eq 1) "$near is an input beside an output class, not the class: $($g.joined)"
    Assert ($g.joined -match 'an input under scratch that no table names') "the reason for $near is the input one: $($g.joined)"
}

# 9. A recipe of another kind. The existence check comes first, so a rename to another language or a typing error in
#    the extension is a finding; a recipe that is there but is not PowerShell is counted, with its name.
$args1 = @{ RecipeName = 'tools/build/one.py' }
$g = Invoke-Guard (New-Repo @args1)
Assert ($g.exit -eq 0) "a recipe that is not PowerShell does not refuse the gate: $($g.joined)"
Assert ($g.joined -match 'skipped, not a PowerShell recipe \(1\)' -and $g.joined -match 'tools/build/one\.py') `
    "the guard says which recipe it did not read: $($g.joined)"
$dir = New-Repo -RecipeName 'tools/build/one.py'
Remove-Item -LiteralPath (Join-Path $dir 'tools\build\one.py') -Force
$g = Invoke-Guard $dir
Assert ($g.exit -eq 1 -and $g.joined -match 'does not hold: tools/build/one\.py') `
    "a recipe of another kind that is not there at all is still a finding: $($g.joined)"

# 10. Every script and module of the three directories is read, whatever its name: nobody has to list it.
$args1 = @{ GateScriptInput = 'scratch\m99\planted\ledger.py' }
$g = Invoke-Guard (New-Repo @args1)
Assert ($g.exit -eq 1 -and $g.joined -match 'tools/release/build-release\.ps1') `
    "a path in the script that every flavour package runs is refused: $($g.joined)"

foreach ($place in 'tools\build\common.ps1', 'tools\release\Any.psm1', 'tools\quality\any.ps1', 'tools\release\installer\any.ps1') {
    $dir = New-Repo
    $null = New-Item -ItemType Directory -Force (Split-Path (Join-Path $dir $place))
    [IO.File]::WriteAllText((Join-Path $dir $place), "`$x = Join-Path `$Root 'scratch\m99\planted'`n")
    $g = Invoke-Guard $dir
    Assert ($g.exit -eq 1 -and $g.joined -match [regex]::Escape(($place -replace '\\', '/'))) `
        "a path in $place, which no list names, is refused: $($g.joined)"
}
# A host test holds planted paths, so it is left out by its name; as a declared recipe it is read.
$dir = New-Repo
[IO.File]::WriteAllText((Join-Path $dir 'tools\build\test-any.ps1'), "`$x = 'scratch\m99\planted'`n")
$g = Invoke-Guard $dir
Assert ($g.exit -eq 0) "a host test beside the recipes is not read: $($g.joined)"
$g = Invoke-Guard (New-Repo -RecipeName 'tools/build/test-any.ps1' -RecipeDefault 'scratch\m99\planted')
Assert ($g.exit -eq 1 -and $g.joined -match 'tools/build/test-any\.ps1') "a declared recipe is read whatever its name: $($g.joined)"
# A directory with nothing to read is a finding, so the guard cannot pass by reading nothing.
$dir = New-Repo
Remove-Item -LiteralPath (Join-Path $dir 'tools\quality\quick.ps1') -Force
$g = Invoke-Guard $dir
Assert ($g.exit -eq 1 -and $g.joined -match 'no script to read in tools/quality') "an empty directory is a finding: $($g.joined)"

# 11. The last line of a passing run does not say the opposite of the list above it.
$args1 = @{ Checkout = 'scratch/forksync/dxvk' }
$g = Invoke-Guard (New-Repo @args1)
Assert ($g.exit -eq 0 -and $g.text[-1] -match 'no build input under scratch but the 1 named above') `
    "the last line of a run with pending inputs names them: $($g.text[-1])"
$g = Invoke-Guard (New-Repo)
Assert ($g.text[-1] -eq 'scratch-input-guard: no build input under scratch') "a clean run ends with the clean line: $($g.text[-1])"

Remove-Item -LiteralPath $root -Recurse -Force
Write-Host "PASS: $passed checks (a planted input in each of the five places and in both string forms, each allowed output class and the names beside it, the paths still to move, an absolute literal, a recipe of another kind, a path in any script of the three directories, and the last line of a passing run)"
