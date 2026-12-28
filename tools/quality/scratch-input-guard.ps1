# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# Refuses a build INPUT that lives in the scratch directory of the workspace.
#
#   pwsh -NoProfile -File tools\quality\scratch-input-guard.ps1 -Repo <this repository> [-Out <dir>]
#
# The scratch directory holds what a running job made and reads again in the same job. Nothing else may live there,
# because it is deleted at any time. An input that a recipe or a declaration file names under scratch therefore makes
# a build that works only on the machine where somebody once put the file there.
#
# What this guard reads (and nothing else):
#   tools\release\build-context-inputs.json             every declared input path of every recipe
#   tools\release\release-sources.json                  the checkouts of each repository, and the source of each file
#   driver\umd\d3d12\engine-ddi\engine-abi.json          the checkouts of the engine fork
#   every recipe that build-context-inputs.json names, and every script and module of tools\build, tools\release and
#   tools\quality with their subdirectories: no list says which of them name an input. Two kinds are left out,
#   because they hold paths that are planted or only compared: test-* (host tests) and this file. In each file,
#   every string that names a place under scratch, in both PowerShell forms: 'scratch\x' and "$root\scratch\x",
#   which covers "[string]$X = '...'", "if (-not $X) { $X = ... }" and a path built in the body of the script
#
# A path under scratch passes only when it is in one of the two tables below. Everything else is a finding. The guard
# reads text; it does not look at the disk, so it gives the same answer in every workspace.
param(
    [Parameter(Mandatory)][string]$Repo,
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$Repo = (Resolve-Path -LiteralPath $Repo).Path

# 1. Output classes: a recipe writes there and reads it back in the same job. A prefix, because the name of the
#    directory changes with the recipe, the row and the release.
$outputClasses = @(
    @{ prefix = 'scratch/build/'; what = 'the output directory of a recipe' }
    @{ prefix = 'scratch/tmp/'; what = 'TEMP and TMP of a build' }
    @{ prefix = 'scratch/sccache/'; what = 'the compiler cache' }
    @{ prefix = 'scratch/ccache/'; what = 'the compiler cache' }
    @{ prefix = 'scratch/repro-builds/'; what = 'the work directory and the package cache of a set build' }
    @{ prefix = 'scratch/release/out/'; what = 'the output directory of a package built by hand (build-release.ps1 -Out)' }
    @{ pattern = '^scratch/t[0-9]+/release/set-'; what = 'the output directory of a release set' }
)

# 2. Inputs that are still under scratch, each named here one by one with the place it goes to. This table is the
#    list of what remains to be moved: it shrinks to nothing, and a path that is not in it fails at once.
$pendingMoves = @(
    @{ prefix = 'scratch/ledger/'; goes = 'a tool directory of the workspace' }
    @{ prefix = 'scratch/host-slot/'; goes = 'a tool directory of the workspace' }
    @{ prefix = 'scratch/cleanup-250/'; goes = 'a tool directory of the workspace' }
    @{ prefix = 'scratch/forksync/'; goes = 'src\<fork>' }
    @{ prefix = 'scratch/fork-sync-2026-09-30/'; goes = 'src\<fork>' }
    @{ prefix = 'scratch/app-settings/'; goes = 'src\<fork>' }
    @{ prefix = 'scratch/wow64-d3d12/'; goes = 'src\<fork>' }
    @{ prefix = 'scratch/m15/vkd3d-1.3-src'; goes = 'src\<fork>' }
    @{ prefix = 'scratch/m10/wsi-final/'; goes = 'the registered source of the Vulkan ICD manifest' }
    @{ pattern = '^scratch/(\*/(release/)?)?umd-gate-\*$'; goes = 'the output directory of the release that made the tree' }
)

function Get-Normal([string]$Path) { ("$Path" -replace '\\', '/').TrimEnd('/') }

# One verdict for one input, whichever way a script writes it. "$root\scratch\x" is the ordinary PowerShell form and
# names the same place as Join-Path $root 'scratch\x', so the variables become one mark and the leading segments that
# are nothing but a mark are cut: both forms are then judged as scratch/x. A variable in the middle of the path keeps
# its place, so a path that does not start at the workspace root still reads as the absolute literal it is.
function Get-Judged([string]$Text) {
    if ($Text -notmatch '\$') { return $Text }
    # A subexpression can hold brackets of its own ("$(if ($env:X) { $env:X } else { ... })\scratch\y"), so the end of
    # one is counted, not matched by a pattern.
    $marked = New-Object Text.StringBuilder
    $i = 0
    while ($i -lt $Text.Length) {
        if ($Text[$i] -ne '$') { [void]$marked.Append($Text[$i]); $i++; continue }
        $i++
        if ($i -lt $Text.Length -and ($Text[$i] -eq '(' -or $Text[$i] -eq '{')) {
            $open = $Text[$i]; $close = if ($open -eq '(') { ')' } else { '}' }
            $depth = 0
            while ($i -lt $Text.Length) {
                if ($Text[$i] -eq $open) { $depth++ }
                elseif ($Text[$i] -eq $close) { $depth--; if ($depth -eq 0) { $i++; break } }
                $i++
            }
        } else {
            while ($i -lt $Text.Length -and ($Text[$i] -match '[A-Za-z0-9_:]')) { $i++ }
        }
        [void]$marked.Append('*')
    }
    $parts = @((Get-Normal $marked.ToString()) -split '/')
    $first = 0
    while ($first -lt $parts.Count -and ($parts[$first] -eq '' -or $parts[$first] -eq '*')) { $first++ }
    return (@($parts | Select-Object -Skip $first) -join '/')
}

function Test-ScratchPath([string]$Path) {
    # The answer for one path: $null when it is not under scratch at all, else a record with the verdict.
    $p = Get-Normal $Path
    $under = $p -eq 'scratch' -or $p.StartsWith('scratch/') -or $p -match '(^|/)scratch(/|$)'
    if (-not $under) { return $null }
    # Only a path that starts at the workspace root is judged. A path with scratch in the middle comes from an
    # absolute literal, which has no place in a recipe either, so it is a finding of its own.
    if (-not ($p -eq 'scratch' -or $p.StartsWith('scratch/'))) {
        return @{ verdict = 'FAIL'; why = 'an absolute path, not one derived from the workspace root' }
    }
    foreach ($c in $outputClasses) {
        if ($c.prefix -and ($p -eq $c.prefix.TrimEnd('/') -or $p.StartsWith($c.prefix))) { return @{ verdict = 'OUTPUT'; why = $c.what } }
        if ($c.pattern -and $p -match $c.pattern) { return @{ verdict = 'OUTPUT'; why = $c.what } }
    }
    foreach ($m in $pendingMoves) {
        $named = if ($m.pattern) { $p -match $m.pattern } else { $p -eq $m.prefix.TrimEnd('/') -or $p.StartsWith($m.prefix) }
        if ($named) { return @{ verdict = 'PENDING'; why = "goes to $($m.goes)" } }
    }
    @{ verdict = 'FAIL'; why = 'an input under scratch that no table names' }
}

$findings = New-Object Collections.Generic.List[string]
$pending = New-Object Collections.Generic.List[string]
$outputs = 0
$read = New-Object Collections.Generic.List[string]

function Add-Path([string]$Path, [string]$Where) {
    $judged = Get-Judged $Path
    $r = Test-ScratchPath $judged
    if (-not $r) { return }
    $line = "{0}: {1} ({2})" -f $Where, (Get-Normal $judged), $r.why
    switch ($r.verdict) {
        'FAIL' { $script:findings.Add($line) }
        'PENDING' { $script:pending.Add($line) }
        default { $script:outputs++ }
    }
}

# ---- the declaration files
$contextPath = Join-Path $Repo 'tools\release\build-context-inputs.json'
$context = Get-Content -LiteralPath $contextPath -Raw | ConvertFrom-Json
$read.Add('tools/release/build-context-inputs.json')
foreach ($recipe in $context.recipes) {
    foreach ($input in @($recipe.inputs)) {
        Add-Path ("$($input.path)" -replace '^\{root\}/', '') "build-context-inputs.json, $($recipe.recipe), $($input.parameter)"
    }
}

$sourcesPath = Join-Path $Repo 'tools\release\release-sources.json'
$sources = Get-Content -LiteralPath $sourcesPath -Raw | ConvertFrom-Json
$read.Add('tools/release/release-sources.json')
foreach ($name in ($sources.repositories | Get-Member -MemberType NoteProperty).Name) {
    foreach ($c in @($sources.repositories.$name.checkouts)) { Add-Path $c "release-sources.json, checkout of $name" }
}
foreach ($file in @($sources.files)) { Add-Path $file.source "release-sources.json, source of $($file.path)" }

$pinPath = Join-Path $Repo 'driver\umd\d3d12\engine-ddi\engine-abi.json'
$pin = Get-Content -LiteralPath $pinPath -Raw | ConvertFrom-Json
$read.Add('driver/umd/d3d12/engine-ddi/engine-abi.json')
foreach ($c in @($pin.source_checkouts)) { Add-Path $c 'engine-abi.json, checkout of the engine fork' }

# ---- the parameter defaults of the recipes that the build context names
# With them, every script and module of the three directories that build, gate and pack a release, at every depth:
# the installer is a subdirectory of tools/release. The directories are read, not listed by hand: a list grows only
# when somebody remembers it, and the one before this left out the module that looks for a prepared user-mode gate
# tree under scratch.
$declared = @(@($context.recipes | ForEach-Object { "$($_.recipe)" }) | Sort-Object -Unique)
$directories = 'tools/build', 'tools/release', 'tools/quality'
$scripts = @(foreach ($directory in $directories) {
        $top = (Resolve-Path -LiteralPath (Join-Path $Repo ($directory -replace '/', '\'))).Path
        $here = @(Get-ChildItem -LiteralPath $top -File -Recurse |
                Where-Object { $_.Extension -in '.ps1', '.psm1' -and $_.Name -notlike 'test-*' -and $_.Name -ne 'scratch-input-guard.ps1' })
        if (-not $here.Count) { $findings.Add("this guard found no script to read in $directory") }
        foreach ($file in $here) { "$directory/$($file.FullName.Substring($top.Length + 1) -replace '\\', '/')" }
    })
$recipes = @($declared + $scripts | Sort-Object -Unique)
$skipped = New-Object Collections.Generic.List[string]
foreach ($recipe in $recipes) {
    $path = Join-Path $Repo ($recipe -replace '/', '\')
    # The existence check comes first: a declaration that names a recipe of another kind, by a rename or a typing
    # error in the extension, must not leave the scan without a word. A recipe that is there but is not PowerShell
    # is counted as skipped, so the number of scanned recipes can be read against the number of declared ones.
    if (-not (Test-Path -LiteralPath $path)) {
        $findings.Add("build-context-inputs.json names a recipe this repository does not hold: $recipe")
        continue
    }
    if ($recipe -notlike '*.ps1' -and $recipe -notlike '*.psm1') {
        $skipped.Add($recipe)
        continue
    }
    $read.Add($recipe)
    $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$null, [ref]$errors)
    if ($errors -and $errors.Count) {
        $findings.Add("$recipe does not parse: $($errors[0].Message)")
        continue
    }
    # Both string forms of PowerShell: 'scratch\x' is a constant, "$root\scratch\x" is an expandable string whose
    # literal text is not a constant of its own. The guard read constants only, so the second form, the more natural
    # of the two, walked past it.
    foreach ($text in $ast.FindAll({ param($node)
                $node -is [Management.Automation.Language.StringConstantExpressionAst] -or
                $node -is [Management.Automation.Language.ExpandableStringExpressionAst] }, $true)) {
        Add-Path $text.Value "$recipe`:$($text.Extent.StartLineNumber)"
    }
}

# ---- the verdict
"read $($read.Count) declaration files and recipes"
if ($skipped.Count) {
    "skipped, not a PowerShell recipe ($($skipped.Count)):"
    foreach ($l in ($skipped | Sort-Object -Unique)) { "  $l" }
}
"allowed as an output of the job: $outputs path(s)"
if ($pending.Count) {
    "still to move, each named in the guard's own table ($($pending.Count)):"
    foreach ($l in ($pending | Sort-Object -Unique)) { "  $l" }
}
if ($Out) {
    New-Item -ItemType Directory -Force $Out | Out-Null
    $report = [ordered]@{ read = @($read); skipped = @($skipped | Sort-Object -Unique); outputs = $outputs
        pending = @($pending | Sort-Object -Unique); findings = @($findings | Sort-Object -Unique) }
    [IO.File]::WriteAllText((Join-Path ((Resolve-Path -LiteralPath $Out).Path) 'scratch-input-guard.json'),
        (ConvertTo-Json -Depth 5 $report))
}
if ($findings.Count) {
    # One line for each place that names the path, so the count is the count of the lines below. The same path in
    # 202 recipe rows of one declaration is one place.
    $unique = @($findings | Sort-Object -Unique)
    "REFUSED: $($unique.Count) build input(s) under scratch:"
    foreach ($l in $unique) { "  $l" }
    'The scratch directory is deleted at any time, so an input there is no input. Move the file to a place of its'
    'kind (src, toolchain, lab, firmware or the repository) and name that place, derived from the workspace root.'
    exit 1
}
# The line a log reader greps must not say the opposite of the list above it: a passing run can still have inputs
# under scratch that the guard's own table names, one by one, as the next thing to move.
if ($pending.Count) {
    "scratch-input-guard: no build input under scratch but the $($pending.Count) named above, each with the place it goes to"
} else {
    'scratch-input-guard: no build input under scratch'
}
exit 0
