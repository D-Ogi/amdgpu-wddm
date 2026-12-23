// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The few Windows calls of the setup window: a planned restart (R3, C17: ExitWindowsEx with a planned reason, never
// EWX_FORCE, so programs are asked to close and may keep unsaved work), the elevation check and relaunch, and the
// control app's display preferences (HKCU\Software\amdgpu-wddm\Control, docs/gui/interfaces.md section 5), read only
// except the language that the person chooses in setup's own list.
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Principal;
using Microsoft.Win32;

namespace AmdgpuWddmSetup
{
    public static class Native
    {
        const uint EWX_REBOOT = 0x00000002;
        // SHTDN_REASON_FLAG_PLANNED | SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_RECONFIG, as common.ps1's
        // Request-PlannedRestart passes it.
        const uint PlannedReason = 0x80000000 | 0x00040000 | 0x00000004;
        const uint TOKEN_ADJUST_PRIVILEGES = 0x20, TOKEN_QUERY = 0x8, SE_PRIVILEGE_ENABLED = 0x2;

        // TOKEN_PRIVILEGES with one LUID_AND_ATTRIBUTES (winnt.h): both structures are 4-byte packed, so the LUID sits
        // at offset 4 and its attributes at 12, 16 bytes in all. Without Pack = 4 the long's alignment moves them to 8
        // and 16 and AdjustTokenPrivileges reads another privilege. The host gate checks size and offsets.
        [StructLayout(LayoutKind.Sequential, Pack = 4)]
        public struct TokenPrivileges { public uint Count; public long Luid; public uint Attributes; }

        // RECT (windef.h): the rectangle WM_DPICHANGED suggests for the window on its new screen.
        [StructLayout(LayoutKind.Sequential)]
        public struct Rect { public int Left, Top, Right, Bottom; }

        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);

        [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        static extern bool LookupPrivilegeValue(string system, string name, out long luid);

        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool AdjustTokenPrivileges(IntPtr token, bool disableAll, ref TokenPrivileges state, uint length, IntPtr previous, IntPtr returnLength);

        [DllImport("kernel32.dll")]
        static extern IntPtr GetCurrentProcess();

        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);

        [DllImport("user32.dll", SetLastError = true)]
        static extern bool ExitWindowsEx(uint flags, uint reason);

        // null when Windows accepted the request, else the reason (for the support file; the window says "restart
        // the computer yourself").
        public static string RequestPlannedRestart()
        {
            IntPtr token;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, out token)) return "OpenProcessToken: " + new Win32Exception().Message;
            try
            {
                var tp = new TokenPrivileges { Count = 1, Attributes = SE_PRIVILEGE_ENABLED };
                if (!LookupPrivilegeValue(null, "SeShutdownPrivilege", out tp.Luid)) return "LookupPrivilegeValue: " + new Win32Exception().Message;
                if (!AdjustTokenPrivileges(token, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero)) return "AdjustTokenPrivileges: " + new Win32Exception().Message;
                int e = Marshal.GetLastWin32Error();
                if (e != 0) return "this account may not restart Windows (error " + e + ")";
            }
            finally { CloseHandle(token); }
            return ExitWindowsEx(EWX_REBOOT, PlannedReason) ? null : "ExitWindowsEx: " + new Win32Exception().Message;
        }

        public static bool IsElevated()
        {
            using (var id = WindowsIdentity.GetCurrent())
                return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }

        // Starts this program again as administrator with the same arguments (one UAC prompt). Null when the user
        // declined the prompt, else the new process, which the caller disposes. owner: the loading window, so the
        // prompt belongs to a window the person sees (LoadingWindow.cs); .NET hands the shell that window only with
        // ErrorDialog on, and a declined prompt shows no dialog of the shell. It may be called from any thread:
        // Process.Start runs the shell's call on a thread of its own when the caller's is not a single-threaded one.
        public static Process RelaunchElevated(string[] args, IntPtr owner)
        {
            var psi = new ProcessStartInfo(Assembly.GetExecutingAssembly().Location, CommandLine.Join(args))
            {
                UseShellExecute = true, Verb = "runas", ErrorDialog = owner != IntPtr.Zero, ErrorDialogParentHandle = owner,
            };
            try { return Process.Start(psi); }
            catch (Win32Exception) { return null; }
        }

        // Opens a page of a Windows app by its protocol (the help card's page of Windows Security). False when Windows
        // has no handler for the protocol or did not start it; the caller says so on the screen.
        public static bool OpenUri(string uri)
        {
            try
            {
                using (Process.Start(new ProcessStartInfo(uri) { UseShellExecute = true })) { }
                return true;
            }
            catch (Win32Exception) { return false; }
            catch (InvalidOperationException) { return false; }
        }

        const string ControlKey = @"Software\amdgpu-wddm\Control";

        // "Show Nagi" of the control app, with the control app's own rule (AppSettings.OnUnlessZero): on unless the
        // value is the DWORD 0, so a PC that never ran the control app shows her. Setup never writes it.
        public static bool ShowNagi()
        {
            try
            {
                using (var k = Registry.CurrentUser.OpenSubKey(ControlKey))
                {
                    var v = k == null ? null : k.GetValue("ShowNagi");
                    return !(v is int) || (int)v != 0;
                }
            }
            catch (Exception) { return true; }
        }

        // The language chosen in the control app, if any; else null (setup then uses Windows' language).
        public static string ChosenLanguage()
        {
            try { using (var k = Registry.CurrentUser.OpenSubKey(ControlKey)) { var v = k == null ? null : k.GetValue("Language") as string; return Array.IndexOf(Strings.Languages, v) >= 0 ? v : null; } }
            catch (Exception) { return null; }
        }

        // A language the person chose in setup's own list: written to the same value the control app reads and writes
        // (AppPrefs.Language, a string), so both windows speak the language chosen last. Only on a choice: a setup that
        // only follows Windows' language writes nothing. A failure keeps the choice for this window only.
        public static void SaveChosenLanguage(string language)
        {
            if (Array.IndexOf(Strings.Languages, language) < 0) return;
            try { using (var k = Registry.CurrentUser.CreateSubKey(ControlKey)) if (k != null) k.SetValue("Language", language, RegistryValueKind.String); }
            catch (Exception) { }
        }
    }
}
