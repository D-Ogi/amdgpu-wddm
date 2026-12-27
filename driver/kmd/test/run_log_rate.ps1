# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\log-rate",[switch]$NoGapReset,[switch]$FanBlockGrow,[switch]$SignedCount,[switch]$RawCount,[switch]$RawVariable,[switch]$RawLimit)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
# How much the periodic telemetry block costs the log ring is the other half of BD-097, so the fan's share of it
# is counted here instead of being left to a reader's memory. FanLogLine (driver\kmd\fan.c) emits four lines
# every time; the load feed-forward's pair joins them only in a start that boosted, behind its own early return.
# A fifth line that comes every 5 s shortens what the ring's 768 rotating lines hold of a session, so it fails
# this gate. -FanBlockGrow is the control: it adds such a line to a COPY, never to the tree.
# The test-start and test-end lines mark the source checks as a test step: a negative control that must fail here
# names this step in tools\quality\quick.ps1 (Step), and gate_cache.py accepts only that failure (BD-237).
Write-Output 'test-start: source checks'
$fan=Get-Content "$repo\driver\kmd\fan.c" -Raw
$quiet='if (!snap.Ctl.boost && snap.Ctl.boosts == 0) return;'
if($FanBlockGrow){
    if(!$fan.Contains($quiet)){throw 'negative control: the fan telemetry block has no boost early return'}
    $fan=$fan.Replace($quiet,'GuardLog("fan: %s one line too many", What);'+"`r`n    "+$quiet)
}
$block=[regex]::Match($fan,'(?ms)^void FanLogLine\(.*?\r?\n\}')
if(!$block.Success){throw 'driver\kmd\fan.c: FanLogLine was not found'}
$halves=$block.Value -split [regex]::Escape($quiet)
if($halves.Count -ne 2){throw 'driver\kmd\fan.c: the fan telemetry block lost its boost early return'}
$always=[regex]::Matches($halves[0],'GuardLog\(').Count
$boost=[regex]::Matches($halves[1],'GuardLog\(').Count
if($always -ne 4 -or $boost -ne 2){
    Write-Host "FAIL fan telemetry block: $always lines every 5 s and $boost after a boost, 4 and 2 expected (BD-097)"
    Write-Output 'test-end: source checks exit 1'
    exit 1
}
# A counter that only its first calls log goes through Bc250LogFirst (log_rate.h): the plain comparison is signed and
# lets every call through after 2^31 of them. An index from such a counter is worse: it goes negative. The rule reads
# three forms, and each has a control that adds it to the text that is read, never to the tree:
#   -RawCount      the counter in the comparison itself
#   -RawVariable   the counter in a signed variable, which the same function then compares
#   -RawLimit      any value against a limit whose name says that it counts log lines
# A 64-bit counter does not wrap, so a LONG64 of the same function may be compared. Two sites are no log rule. CompletionRetries is a retry budget that a delivered report sets back to 0. The Next
# index of access_record.c stops at the capacity before it is incremented.
$direct=[regex]'InterlockedIncrement\((?:[^()]|\([^()]*\))*\)\s*<=?'
$stored=[regex]'(?<![\w.>])(\w+)\s*=\s*(?!=)(?![^;]*\(ULONG\)\s*Interlocked)[^;]*?InterlockedIncrement\((?:[^()]|\([^()]*\))*\)'
$limit=[regex]'(?<![\w.>])(\w+)\s*<=?\s*BC250_\w*LOG_(?:CALLS|LINES)\b'
$control=@(
    if($RawCount){'if (InterlockedIncrement(&wddm->BlitSkips) <= 8) return;'}
    if($RawVariable){'LONG placed = wddm ? InterlockedIncrement(&wddm->BlitSkips) : 1;'+"`n    if (placed <= 8) return;"}
    if($RawLimit){'if (Note <= BC250_WDDM_MPO3_LOG_CALLS) return;'}
)
$sources=@(Get-ChildItem "$repo\driver\kmd\*" -File -Include *.c,*.h,*.inc)
if($sources.Count -lt 50){throw "driver\kmd: only $($sources.Count) source files were found"}
$found=@(foreach($file in $sources){
    $text=[IO.File]::ReadAllText($file.FullName).Replace("`r`n","`n")
    if($file.Name -eq 'wddm.c'){foreach($line in $control){$text+="`n{`n    $line`n}`n"}}
    foreach($hit in $direct.Matches($text)){
        if($hit.Value -notmatch 'CompletionRetries'){"$($file.Name): $($hit.Value)"}
    }
    foreach($hit in $limit.Matches($text)){
        $head=$text.Substring(0,$hit.Index)
        $head=$head.Substring([Math]::Max(0,$head.LastIndexOf("`n{")))
        if($head -notmatch "\bLONG64\s+$($hit.Groups[1].Value)\b"){"$($file.Name): $($hit.Value)"}
    }
    foreach($hit in $stored.Matches($text)){
        if($hit.Value -match 'g_Access\.Next'){continue}
        $from=$hit.Index+$hit.Length
        $end=$text.IndexOf("`n}",$from)
        $body=if($end -lt 0){$text.Substring($from)}else{$text.Substring($from,$end-$from)}
        $name=$hit.Groups[1].Value
        foreach($use in [regex]::Matches($body,"(?<![\w.>)])$name\s*(?:<=?|>=)\s*[\w()]+")){
            # Two blocks of one function can each have a counter of this name. The nearest declaration counts.
            $own=[regex]::Matches($body.Substring(0,$use.Index),"\b(LONG64|LONG|ULONG|UINT)\s+$name\b")
            if($own.Count -and $own[$own.Count-1].Groups[1].Value -ne 'LONG'){continue}
            "$($file.Name): $($use.Value.Trim())"
            break
        }
    }
})
if($found.Count){
    Write-Host "FAIL signed comparison of a counter that wraps, use Bc250LogFirst or a cast to ULONG: $($found -join '; ')"
    Write-Output 'test-end: source checks exit 1'
    exit 1
}
Write-Output 'test-end: source checks exit 0'
Write-Host "fan telemetry block: $always lines every 5 s, $boost more only after a boost (BD-097)"
# The header under test is copied next to the build, so that the negative control changes the copy and never the
# tree (/I$Out comes first, so the copy wins). -NoGapReset is that control: a rate limit that does not notice a
# quiet gap. The line then stays silent for up to one whole interval after the path starts working again, and the
# model's gap cases must fail - which is the half of BD-097 that matters, because the work the lab looks for is
# exactly the first work after an idle desktop.
$rate=Get-Content "$repo\driver\kmd\log_rate.h" -Raw
if($NoGapReset){
    $live='else if (since >= (unsigned long long)BC250_LOG_RATE_GAP_MS &&'
    if(!$rate.Contains($live)){throw 'negative control: the gap clause moved'}
    $rate=$rate.Replace($live,'else if (0 &&')
}
# -SignedCount is the control of the first-calls rule: the signed comparison, which a wrapped counter always passes.
if($SignedCount){
    $live='return (unsigned long)Count - 1u < Lines;'
    if(!$rate.Contains($live)){throw 'negative control: the first-calls comparison moved'}
    $rate=$rate.Replace($live,'return Count <= (long)Lines;')
}
[IO.File]::WriteAllText((Join-Path $Out 'log_rate.h'),$rate)
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4127 /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\log_rate_test.exe" "$PSScriptRoot\log_rate_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'log rate host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\log_rate_test.exe"
