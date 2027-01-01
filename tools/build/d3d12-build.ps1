# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Derive names from the recipes. A build directory can also hold unrelated files.
function Get-Bc250BuildObjects($Tests) {
    foreach ($test in $Tests) {
        # A split link command has no sources. The original recipe owns its files.
        $sources = @($test.Flags -match '\.c(pp)?$')
        if (!$sources.Count) { continue }
        $name = $test.Name
        "$name.pdb"
        "test-objects\$name\compiler.pdb"
        foreach ($source in $sources) {
            "test-objects\$name\" + [IO.Path]::GetFileNameWithoutExtension($source) + '.obj'
        }
    }
}

# Keep the DLL's own PDB for the symbol archive. Only consider files named by
# this build. Never follow a link, expand a wildcard, or remove a directory.
function Remove-Bc250BuildObjects([string]$Directory, [string[]]$Files, [datetime]$Started) {
    $root = [IO.DirectoryInfo]::new($Directory)
    $remove = foreach ($name in $Files) {
        if ($name -notmatch '^(?:engine-ddi\\)?(?:(?:test-objects\\[\w-]+|analysis|native|generic-signatures)\\)?[\w-]+\.(obj|pdb|lib)\z' -or
            $name -ieq 'amdgpu_wddm_d3d12.pdb') { throw "Unexpected intermediate: $name" }
        $file = [IO.FileInfo]::new([IO.Path]::Combine($root.FullName, $name))
        if (!$file.Exists -or $file.LastWriteTimeUtc -lt $Started) { continue }
        for ($dir = $file.Directory; $dir; $dir = $dir.Parent) {
            if ($dir.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked directory: $dir" }
            if ($dir.FullName -eq $root.FullName) { break }
        }
        if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked file: $name" }
        $file.FullName
    }
    foreach ($path in ($remove | Sort-Object -Unique)) {
        try {
            Remove-Item -LiteralPath $path -ErrorAction Stop
        } catch [IO.IOException] {
            # Only sharing and lock violations can leave a busy file after a successful build.
            if ($_.Exception.HResult -notin 0x80070020, 0x80070021) { throw }
            Write-Warning "Kept busy build file: $path"
        }
    }
}

# Compile in the original working directory. Each test has private objects and a private
# compiler PDB. The program and linker PDB keep the names that the host tests expect.
function New-Bc250TestBuild {
    $target = @($args | Where-Object { $_ -like '/Fe:*.exe' })
    if ($target.Count -ne 1) { throw 'Expected one test executable' }
    $name = [IO.Path]::GetFileNameWithoutExtension($target[0].Substring(4))
    $dir = "test-objects\$name"
    [IO.Directory]::CreateDirectory((Join-Path $PWD $dir)) | Out-Null
    [pscustomobject]@{
        Name = $name
        Exe = $args[0]
        Flags = @("/Fo:$dir\", "/Fd:$dir\compiler.pdb") + $args[1..($args.Count-1)]
    }
}

# Each of these CL tests has one library and no explicit linker options.
# Build its private objects while the library is still being built.
function Split-Bc250TestBuild($Test, $Library) {
    $flags = $Test.Flags
    $src = @($flags -like '*.cpp')
    if ($Test.Exe -ne 'cl.exe' -or !$src.Count -or $flags -contains '/link' -or
        $flags[-1] -ne $Library) { throw "Unexpected test recipe: $($Test.Name)" }
    $compile = @($flags | Where-Object { $_ -notlike '/Fe:*' -and $_ -ne $Library })
    $objects = @($src | ForEach-Object {
        "test-objects\$($Test.Name)\" + [IO.Path]::ChangeExtension([IO.Path]::GetFileName($_), 'obj')
    })
    $link = @($flags | Where-Object {
        $_ -like '/Fe:*' -or $_ -in '/nologo','/Zi','/Brepro','/WX','/GL'
    })
    [pscustomobject]@{
        Compile = [pscustomobject]@{Name=$Test.Name; Exe=$Test.Exe; Flags=$compile + '/c'}
        Link = [pscustomobject]@{Name="$($Test.Name) link"; Exe=$Test.Exe; Flags=$link + $objects + $Library}
    }
}

function Start-Bc250Compile($Command) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Command.Exe
    $info.WorkingDirectory = $PWD.Path
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    if ([IO.Path]::GetFileName($Command.Exe) -ieq 'clang-cl.exe') {
        # Same policy as Invoke-Bc250UmdCompiler. Do not change the parent's environment.
        [void]$info.Environment.Remove('CL')
        [void]$info.Environment.Remove('_CL_')
    }
    foreach ($flag in $Command.Flags) { $info.ArgumentList.Add([string]$flag) }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        try { $process.PriorityClass = 'BelowNormal' } catch { if (!$process.HasExited) { throw } }
        [pscustomobject]@{ Process=$process; Name=$Command.Name; Timer=$timer; Out=$stdout; Err=$stderr }
    } catch {
        $process.WaitForExit()
        $process.Dispose()
        throw
    }
}

# One optional producer builds the library. It has its own compile budget. As soon as
# it succeeds, release that budget.
function Invoke-Bc250BuildBatch([object[]]$Commands, [int]$Jobs, $Producer) {
    if (!$Commands.Count -or $Jobs -lt 1) { throw 'Empty build or invalid job count' }
    $running = [Collections.Generic.List[object]]::new()
    $next = 0
    $limit = $Jobs
    try {
        $pending = $null
        if ($Producer) {
            if ($Producer.Jobs -lt 1 -or $Producer.Jobs -gt $Jobs) { throw 'Invalid producer budget' }
            $pending = Start-Bc250Compile $Producer
            $running.Add($pending)
            $limit = $Jobs - $Producer.Jobs + 1
        }
        # spawn-loop-ok: a work queue; it starts each command one time and only waits for the ones that run
        while ($next -lt $Commands.Count -or $running.Count) {
            for ($i = $running.Count-1; $i -ge 0; --$i) {
                $job = $running[$i]
                if (!$job.Process.HasExited) { continue }
                $code = $job.Process.ExitCode
                $text = $job.Out.GetAwaiter().GetResult() + $job.Err.GetAwaiter().GetResult()
                $job.Process.Dispose()
                $running.RemoveAt($i)
                Write-Host ("compile {0} {1} ms" -f $job.Name, $job.Timer.ElapsedMilliseconds)
                if ($text) { Write-Host $text.TrimEnd() }
                if ($code) { throw "Compile failed ($code): $($job.Name)" }
                if ($job -eq $pending) {
                    $pending = $null
                    $limit = $Jobs
                }
            }
            while ($next -lt $Commands.Count -and $running.Count -lt $limit) {
                $command = $Commands[$next++]
                try { $running.Add((Start-Bc250Compile $command)) }
                catch { throw "Cannot start $($command.Name): $_" }
            }
            if ($running.Count) { Start-Sleep -Milliseconds 25 }
        }
        $global:LASTEXITCODE = 0
    } finally {
        # After an error do not start more compilers. Wait for the writers already
        # active before returning their directory to the next build.
        foreach ($job in $running) {
            $job.Process.WaitForExit()
            $job.Process.Dispose()
        }
    }
}

function New-Bc250ObjectBuild($CompilerPath, [string[]]$Options, [string[]]$Sources) {
    foreach ($source in $Sources) {
        [pscustomobject]@{ Name=$source; Exe=$CompilerPath; Flags=$Options + @('/c', $source) }
    }
}

function New-Bc250AdapterBuild {
    # Keep one source list for the build and the reachability test.
    $exe = $args[0]
    $first = [Array]::FindIndex([string[]]$args, [Predicate[string]]{param($s) $s.EndsWith('.cpp')})
    $link = [Array]::IndexOf($args, '/link')
    if ($first -lt 2 -or $link -lt $first+2) { throw 'Missing adapter sources or link arguments' }
    $sources = $args[$first..($link-2)]
    $objects = @($sources | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) + '.obj' })
    $flags = $args[1..($first-1)]
    $compile = @($flags | Where-Object { $_ -notlike '/Fe:*' -and $_ -ne '/LD' })
    if ([IO.Path]::GetFileName($exe) -ieq 'clang-cl.exe') {
        $flags = @($flags | Where-Object { $_ -like '--target=*' -or $_ -like '/Fe:*' -or
            $_ -in '/LD','/nologo','/Brepro','/Zi','/WX' })
    } else {
        $compile += '/FS'
    }

    $tail = $args[($link-1)..($args.Count-1)]
    [pscustomobject]@{
        Compile = @(New-Bc250ObjectBuild $exe $compile $sources)
        Link = @($flags) + $objects + $tail
    }
}
