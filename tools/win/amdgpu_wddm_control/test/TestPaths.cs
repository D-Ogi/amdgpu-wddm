// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The paths of the unit tests below the output directory. build.ps1 sets TEMP to <Out>\obj\tmp and writes the system
// tuning fixtures to <Out>\obj\system-tuning-fixtures, so these paths are as deep as the output directory of the build.
// The tests use them in the extended-length form (\\?\C:\... or \\?\UNC\server\share\...), in which MAX_PATH does not
// apply to the file operations of the tests and of the code that they test. The app reaches the ESP in the same form,
// through its volume root \\?\Volume{GUID}\. The form needs the .NET Framework 4.8 path rules, which AssemblyInfo.cs
// declares for the app and for this test program (build.ps1). A child process is different: CreateProcess refuses a
// working directory of MAX_PATH or more (ERROR_DIRECTORY), so the start window runs, which start powershell.exe in
// their directory, still need that directory to be shorter than MAX_PATH.
using System;
using System.IO;

static partial class UnitTests
{
    // A new path under TEMP, unique to one test, in the extended-length form. The caller creates the directory.
    static string NewTempDir(string prefix)
    {
        return ExtendedTempPath(prefix + Guid.NewGuid().ToString("N"));
    }

    // The path TEMP\name in the extended-length form.
    static string ExtendedTempPath(string name)
    {
        return ExtendedPath(Path.Combine(Path.GetTempPath(), name));
    }

    // The full path of a path, in the extended-length form.
    static string ExtendedPath(string path)
    {
        if (path.StartsWith(@"\\?\", StringComparison.Ordinal)) return path;
        string full = Path.GetFullPath(path);
        if (full.StartsWith(@"\\", StringComparison.Ordinal)) return @"\\?\UNC\" + full.Substring(2);
        return @"\\?\" + full;
    }
}
