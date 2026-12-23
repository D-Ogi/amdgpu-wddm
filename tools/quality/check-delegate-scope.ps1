# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#Requires -Version 7.0
# A script block that a function converts to a .NET delegate reads no variable of that function.
#
# The delegate is not a closure. When C# calls it, PowerShell looks up each variable in the scopes of the code that
# runs at that time, not in the scopes of the function that wrote the block. That function has usually returned by
# then, so its variable is $null, or a variable of the same name in a caller is read in its place (names ignore
# case). The stage signature verifier of the installer read the firmware provider of New-LiveStageSignatureVerifier
# that way, got $null, and every upgrade with Secure Boot on stopped with "You cannot call a method on a null-valued
# expression".
#
# The rule applies to a block inside a function that is written at a place where it is kept for a later call:
#   cast         [Func[...]]{ ... }, [Action]{ ... } or any other type that is not ScriptBlock
#   constructor  an argument of [Type]::new(...)
#   member       the value of an assignment to a member ($object.Callback = { ... })
#   New-Object   an argument of New-Object
# Such a block may read its parameters, the variables that it writes itself (assignments and foreach variables),
# automatic variables, and variables with a scope or drive ($script:, $global:, $env:). A value that the delegate needs
# goes into a parameter, a field of the C# object that holds the delegate, or a closure that captures it
# ({ ... }.GetNewClosure()). A cast block is reported also when the call that gets it runs it at once: the gate cannot
# see when C# calls a delegate, and a parameter costs nothing.
# Not examined: a block at the top level of a script (the variables of the script live as long as the script runs), a
# block that a method call converts without a cast ([regex]::Replace($s, $p, { ... }), $ast.FindAll({ ... }, $true);
# these calls run the block before they return, while the variables of the function still exist), and a block that is
# kept in a variable and converted later.
#
# ERROR (exit 1):
#   parse     the file does not parse.
#   delegate  a kept block inside a function reads a variable that it does not write.
# Exit 2: no file to examine.
#
# The files are the tracked .ps1 and .psm1 files under tools/ and driver/ of the repository, or the files given on
# the command line. The 'delegate-scope' gate of quick.ps1 runs it over the repository; its planted controls are in
# test_check_delegate_scope.py beside it.
#
#   pwsh -NoProfile -File check-delegate-scope.ps1 <file> [<file> ...]
#   pwsh -NoProfile -File check-delegate-scope.ps1 -Repo <repo>
param([Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Files,
      [string]$Repo = '')
$ErrorActionPreference = 'Stop'
$roots = @('tools', 'driver')

if (-not $Files -or -not $Files.Count) {
    if (-not $Repo) { $Repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path }
    $listed = @(& git -C $Repo ls-files -z -- @roots)
    if ($LASTEXITCODE -ne 0) { Write-Host "check-delegate-scope: git ls-files failed in $Repo"; exit 2 }
    $Files = @(($listed -join '') -split "`0" | Where-Object { $_ -match '\.psm?1$' } | ForEach-Object { Join-Path $Repo $_ })
    if (-not $Files.Count) { Write-Host "check-delegate-scope: no PowerShell file found under $Repo"; exit 2 }
}

$automatic = [Collections.Generic.HashSet[string]]::new([string[]]@(
    '_', 'args', 'error', 'false', 'true', 'null', 'host', 'home', 'pwd', 'pid', 'psscriptroot', 'pscommandpath',
    'psitem', 'matches', 'lastexitcode', 'psversiontable', 'myinvocation', 'input', 'psboundparameters',
    'executioncontext', 'stacktrace', 'switch', 'this', 'foreach', 'pshome', 'erroractionpreference', 'pscmdlet'),
    [StringComparer]::OrdinalIgnoreCase)

function Get-FreeReads([Management.Automation.Language.ScriptBlockAst]$Block) {
    $own = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($p in $Block.FindAll({ param($n) $n -is [Management.Automation.Language.ParameterAst] }, $true)) {
        [void]$own.Add($p.Name.VariablePath.UserPath)
    }
    foreach ($a in $Block.FindAll({ param($n) $n -is [Management.Automation.Language.AssignmentStatementAst] }, $true)) {
        $left = $a.Left
        while ($left -is [Management.Automation.Language.ConvertExpressionAst]) { $left = $left.Child }
        if ($left -is [Management.Automation.Language.VariableExpressionAst]) { [void]$own.Add($left.VariablePath.UserPath) }
    }
    foreach ($f in $Block.FindAll({ param($n) $n -is [Management.Automation.Language.ForEachStatementAst] }, $true)) {
        [void]$own.Add($f.Variable.VariablePath.UserPath)
    }
    $reads = [ordered]@{}
    foreach ($v in $Block.FindAll({ param($n) $n -is [Management.Automation.Language.VariableExpressionAst] }, $true)) {
        if (-not $v.VariablePath.IsUnqualified) { continue }
        $name = $v.VariablePath.UserPath
        if ($own.Contains($name) -or $automatic.Contains($name) -or $reads.Contains($name)) { continue }
        $reads[$name] = $v.Extent.StartLineNumber
    }
    return $reads
}

# The place of a block that is kept for a later call, as the report names it, or $null.
function Get-KeptSite([Management.Automation.Language.ScriptBlockExpressionAst]$Block) {
    $parent = $Block.Parent
    if ($parent -is [Management.Automation.Language.ConvertExpressionAst]) {
        $type = $parent.Type.TypeName.FullName
        if ($type -match '^(System\.Management\.Automation\.)?ScriptBlock$') { return $null }
        return "[$type]"
    }
    if ($parent -is [Management.Automation.Language.InvokeMemberExpressionAst] -and $parent.Static -and
        $parent.Member.Extent.Text -eq 'new' -and @($parent.Arguments) -contains $Block) {
        return "constructor argument of $($parent.Expression.Extent.Text)::new"
    }
    if ($parent -is [Management.Automation.Language.CommandExpressionAst] -and
        $parent.Parent -is [Management.Automation.Language.AssignmentStatementAst] -and
        $parent.Parent.Left -is [Management.Automation.Language.MemberExpressionAst]) {
        return "assigned to $($parent.Parent.Left.Extent.Text)"
    }
    # New-Object T { ... }, New-Object T ({ ... }), New-Object T -ArgumentList $a, { ... }
    $command = $parent
    while ($command -is [Management.Automation.Language.CommandExpressionAst] -or $command -is [Management.Automation.Language.PipelineAst] -or
           $command -is [Management.Automation.Language.ParenExpressionAst] -or $command -is [Management.Automation.Language.ArrayLiteralAst]) {
        $command = $command.Parent
    }
    if ($command -is [Management.Automation.Language.CommandAst] -and $command.GetCommandName() -ieq 'New-Object') {
        return 'argument of New-Object'
    }
    return $null
}

$errorCount = 0
$blocks = 0
foreach ($file in $Files) {
    $path = [IO.Path]::GetFullPath($file)
    if (-not [IO.File]::Exists($path)) { Write-Host "check-delegate-scope: no file $file"; exit 2 }
    $tokens = $null
    $errors = $null
    $ast = [Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
    foreach ($e in @($errors)) {
        Write-Host ('{0}:{1}: ERROR parse {2}' -f $path, $e.Extent.StartLineNumber, $e.Message)
        $errorCount++
    }
    if (@($errors).Count) { continue }
    foreach ($b in $ast.FindAll({ param($n) $n -is [Management.Automation.Language.ScriptBlockExpressionAst] }, $true)) {
        $site = Get-KeptSite $b
        if (-not $site) { continue }
        $function = $null
        for ($p = $b.Parent; $null -ne $p; $p = $p.Parent) {
            if ($p -is [Management.Automation.Language.FunctionDefinitionAst]) { $function = $p; break }
        }
        if ($null -eq $function) { continue }
        $blocks++
        $reads = Get-FreeReads $b.ScriptBlock
        foreach ($name in $reads.Keys) {
            Write-Host ('{0}:{1}: ERROR delegate {2} block of function {3} reads ${4}, which it does not write: C# can call it after {3} returned, and the read then finds $null or a variable of a caller' -f
                $path, $reads[$name], $site, $function.Name, $name)
            $errorCount++
        }
    }
}
Write-Host ('check-delegate-scope: {0} file(s), {1} delegate block(s) inside functions, {2} error(s)' -f $Files.Count, $blocks, $errorCount)
exit ($errorCount -gt 0 ? 1 : 0)
