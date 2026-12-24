// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shared Windows host orchestration for the Nagi USB Windows 11 Installer Builder
// (docs/design/nagi-usb-installer.md).
//
// Compiled by both amdgpu_wddm_setup.exe and amdgpu_wddm_control.exe and by NagiUsbTests.exe
// (/warnaserror+, C# 5 compatible, pure ASCII, .NET Framework 4.x).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Management;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;
using Microsoft.Win32;

namespace AmdgpuWddm
{
    public sealed class NagiUsbAssetPaths
    {
        public string EfiKitDir { get; set; }
        public string PackageDir { get; set; }
        public string WinPeExe { get; set; }
        public string BuilderScript { get; set; }
    }

    public sealed class NagiUsbProgressEvent
    {
        public int Percent { get; set; }
        public string StageId { get; set; }
        public string RawLine { get; set; }
    }

    public sealed class NagiUsbBuildRequest
    {
        public string BuilderScript { get; set; }
        public string IsoPath { get; set; }
        public int DiskNumber { get; set; }
        public string EfiKitDir { get; set; }
        public string PackageDir { get; set; }
        public string WinPeExe { get; set; }
        public string Version { get; set; }
        public string ExpectedUniqueId { get; set; }
        public string ExpectedSerial { get; set; }
        public ulong ExpectedSizeBytes { get; set; }
        public string ExpectedFriendlyName { get; set; }
        public bool AllowLargeUsb { get; set; }
        public bool DryRun { get; set; }
        public bool ConfirmErase { get; set; }
        public string OutJsonPath { get; set; }
        // Where RunBuild writes the builder log. Empty means the stable place NagiUsbHost.ResolveBuildLogPath names.
        public string LogPath { get; set; }

        public NagiUsbBuildRequest()
        {
            DiskNumber = -1;
        }
    }

    public sealed class NagiUsbBuildResult
    {
        public bool Ok { get; set; }
        public bool Cancelled { get; set; }
        public int ExitCode { get; set; }
        public string RefusalCode { get; set; }
        // The build step that did not finish ("format", "copy-iso", "split-image", "stage-efi", "stage-driver").
        public string FailedStep { get; set; }
        public string UsbRoot { get; set; }
        public string Output { get; set; }
        public string JsonText { get; set; }
        // The log file this build wrote, or null when none could be written.
        public string LogPath { get; set; }
    }

    public static class NagiUsbHost
    {
        public const string Bc250PciHardwareIdPrefix = @"PCI\VEN_1002&DEV_13FE";
        const string ReleaseRegistrySubKey = @"SOFTWARE\amdgpu-wddm\Release";
        const string ProgressPrefix = "NAGI-PROGRESS:";
        public const string ProgramDataDirName = "amdgpu-wddm";
        public const string BuildLogFileName = "nagi-usb-build.log";

        // ---- Win32 SetupAPI PCI presence check (fast, read-only, no admin required) -------------------------------

        const uint DigcfPresent = 0x00000002u;
        const uint DigcfAllClasses = 0x00000004u;

        [StructLayout(LayoutKind.Sequential)]
        struct SpDevinfoData
        {
            public uint cbSize;
            public Guid ClassGuid;
            public uint DevInst;
            public IntPtr Reserved;
        }

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr SetupDiGetClassDevsW(IntPtr classGuid, string enumerator, IntPtr hwndParent, uint flags);

        [DllImport("setupapi.dll", SetLastError = true)]
        static extern bool SetupDiEnumDeviceInfo(IntPtr deviceInfoSet, uint memberIndex, ref SpDevinfoData deviceInfoData);

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool SetupDiGetDeviceInstanceIdW(
            IntPtr deviceInfoSet,
            ref SpDevinfoData deviceInfoData,
            StringBuilder deviceInstanceId,
            uint deviceInstanceIdSize,
            out uint requiredSize);

        [DllImport("setupapi.dll", SetLastError = true)]
        static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);

        // Fast read-only UI hint for whether this PC has an ASRock BC-250 graphics chip present.
        // Local-OS driver installation still enforces its own strict preflight refusal in install.ps1.
        public static bool HasBc250Hardware()
        {
            try
            {
                IntPtr hDevInfo = SetupDiGetClassDevsW(IntPtr.Zero, "PCI", IntPtr.Zero, DigcfPresent | DigcfAllClasses);
                if (hDevInfo == IntPtr.Zero || hDevInfo == new IntPtr(-1)) return false;
                try
                {
                    var devData = new SpDevinfoData { cbSize = (uint)Marshal.SizeOf(typeof(SpDevinfoData)) };
                    var sb = new StringBuilder(512);
                    for (uint i = 0; SetupDiEnumDeviceInfo(hDevInfo, i, ref devData); i++)
                    {
                        sb.Length = 0;
                        uint reqSize;
                        if (SetupDiGetDeviceInstanceIdW(hDevInfo, ref devData, sb, (uint)sb.Capacity, out reqSize))
                        {
                            if (sb.ToString().StartsWith(Bc250PciHardwareIdPrefix, StringComparison.OrdinalIgnoreCase))
                                return true;
                        }
                    }
                    return false;
                }
                finally
                {
                    SetupDiDestroyDeviceInfoList(hDevInfo);
                }
            }
            catch (Exception)
            {
                return false;
            }
        }

        // ---- Win32 CommandLineToArgvW quoting ---------------------------------------------------------------------

        public static string QuoteWin32Arg(string s)
        {
            if (string.IsNullOrEmpty(s)) return "\"\"";
            var sb = new StringBuilder();
            sb.Append('"');
            int backslashes = 0;
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (c == '\\')
                {
                    backslashes++;
                }
                else if (c == '"')
                {
                    sb.Append('\\', backslashes * 2 + 1);
                    sb.Append('"');
                    backslashes = 0;
                }
                else
                {
                    if (backslashes > 0) { sb.Append('\\', backslashes); backslashes = 0; }
                    sb.Append(c);
                }
            }
            if (backslashes > 0) sb.Append('\\', backslashes * 2);
            sb.Append('"');
            return sb.ToString();
        }

        // ---- Asset resolution for both amdgpu_wddm_setup (SFX/unpacked) and amdgpu_wddm_control (installed) -------

        static string ReadReleaseRegistryValue(string valueName)
        {
            try
            {
                using (var key = Registry.LocalMachine.OpenSubKey(ReleaseRegistrySubKey))
                {
                    return key == null ? null : key.GetValue(valueName) as string;
                }
            }
            catch (Exception) { return null; }
        }

        static bool HasFile(string dir, string fileName)
        {
            if (string.IsNullOrEmpty(dir)) return false;
            try { return File.Exists(Path.Combine(dir, fileName)); }
            catch (Exception) { return false; }
        }

        static string TryFullPath(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return null;
            try { return Path.GetFullPath(path); }
            catch (Exception) { return null; }
        }

        // Resolves EFI kit, driver package root (for \nagi-usb\amdgpu-wddm-setup\ so nagi-winpe.exe finds setup.exe + files\),
        // nagi-winpe.exe, and New-NagiUsb.ps1 from either an unpacked setup package or an installed Control App.
        public static NagiUsbAssetPaths ResolveAssets(string appDir, string packageDir, string runningExePath)
        {
            return new NagiUsbAssetPaths
            {
                EfiKitDir = ResolveEfiKitDir(appDir, packageDir),
                PackageDir = ResolveDriverPackageDir(appDir, packageDir, runningExePath),
                WinPeExe = ResolveWinPeExe(appDir, packageDir),
                BuilderScript = ResolveBuilderScript(appDir, packageDir)
            };
        }

        public static string ResolveEfiKitDir(string appDir, string packageDir)
        {
            var candidates = new List<string>();
            if (!string.IsNullOrWhiteSpace(packageDir))
            {
                candidates.Add(TryFullPath(Path.Combine(packageDir, "payload", "efi")));
                candidates.Add(TryFullPath(Path.Combine(packageDir, "efi")));
            }
            string installRoot = ReadReleaseRegistryValue("InstallRoot");
            if (!string.IsNullOrWhiteSpace(installRoot))
                candidates.Add(TryFullPath(Path.Combine(installRoot, "efi")));
            if (!string.IsNullOrWhiteSpace(appDir))
            {
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "efi")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "..", "efi")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "efi")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "files", "payload", "efi")));
            }
            for (int i = 0; i < candidates.Count; i++)
                if (HasFile(candidates[i], EfiStageConstants.StageFileName)) return candidates[i];
            return null;
        }

        // nagi-winpe.exe copies \nagi-usb\amdgpu-wddm-setup\ -> C:\amdgpu-wddm-setup\ and checks for setup.exe
        // before wiring RunOnce\NagiDriverSetup. Payload.Extract() returns <unpackedRoot>\files while setup.exe
        // sits in <unpackedRoot>\setup.exe alongside <unpackedRoot>\files\. Prefer <unpackedRoot> whenever both exist.
        public static string ResolveDriverPackageDir(string appDir, string packageDir, string runningExePath)
        {
            if (!string.IsNullOrWhiteSpace(packageDir))
            {
                string fullPkg = TryFullPath(packageDir);
                if (!string.IsNullOrEmpty(fullPkg))
                {
                    string parent = Path.GetDirectoryName(fullPkg.TrimEnd('\\'));
                    if (!string.IsNullOrEmpty(parent) &&
                        HasFile(parent, "setup.exe") &&
                        HasFile(Path.Combine(parent, "files"), "manifest.json"))
                    {
                        return parent;
                    }
                    if (HasFile(fullPkg, "setup.exe") && HasFile(fullPkg, "manifest.json"))
                    {
                        return fullPkg;
                    }
                }
            }
            if (!string.IsNullOrWhiteSpace(runningExePath))
            {
                string exeDir = TryFullPath(Path.GetDirectoryName(runningExePath));
                if (!string.IsNullOrEmpty(exeDir) &&
                    HasFile(exeDir, "setup.exe") &&
                    HasFile(Path.Combine(exeDir, "files"), "manifest.json"))
                {
                    return exeDir;
                }
            }
            string repairSetup = ReadReleaseRegistryValue("RepairSetup");
            if (!string.IsNullOrWhiteSpace(repairSetup) && File.Exists(repairSetup))
            {
                string dir = TryFullPath(Path.GetDirectoryName(repairSetup));
                if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir)) return dir;
            }
            if (!string.IsNullOrWhiteSpace(appDir))
            {
                string parent = TryFullPath(Path.Combine(appDir, ".."));
                if (HasFile(parent, "setup.exe")) return parent;
            }
            return null;
        }

        public static string ResolveWinPeExe(string appDir, string packageDir)
        {
            var candidates = new List<string>();
            if (!string.IsNullOrWhiteSpace(packageDir))
            {
                candidates.Add(TryFullPath(Path.Combine(packageDir, "payload", "control", "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
                candidates.Add(TryFullPath(Path.Combine(packageDir, "control", "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
            }
            if (!string.IsNullOrWhiteSpace(appDir))
            {
                candidates.Add(TryFullPath(Path.Combine(appDir, "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
                candidates.Add(TryFullPath(Path.Combine(appDir, "files", "payload", "control", "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "tools", "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "nagi-usb", NagiUsbConstants.UsbWinPeExeFileName)));
            }
            for (int i = 0; i < candidates.Count; i++)
                if (!string.IsNullOrEmpty(candidates[i]) && File.Exists(candidates[i])) return candidates[i];
            return null;
        }

        public static string ResolveBuilderScript(string appDir, string packageDir)
        {
            var candidates = new List<string>();
            if (!string.IsNullOrWhiteSpace(packageDir))
            {
                candidates.Add(TryFullPath(Path.Combine(packageDir, "payload", "control", "nagi-usb", "New-NagiUsb.ps1")));
                candidates.Add(TryFullPath(Path.Combine(packageDir, "control", "nagi-usb", "New-NagiUsb.ps1")));
            }
            if (!string.IsNullOrWhiteSpace(appDir))
            {
                candidates.Add(TryFullPath(Path.Combine(appDir, "nagi-usb", "New-NagiUsb.ps1")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "files", "payload", "control", "nagi-usb", "New-NagiUsb.ps1")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "tools", "nagi-usb", "New-NagiUsb.ps1")));
                candidates.Add(TryFullPath(Path.Combine(appDir, "..", "nagi-usb", "New-NagiUsb.ps1")));
            }
            for (int i = 0; i < candidates.Count; i++)
                if (!string.IsNullOrEmpty(candidates[i]) && File.Exists(candidates[i])) return candidates[i];
            return null;
        }

        public static EfiStagePayload LoadEfiPayloadFromDirectory(string dir, string version)
        {
            if (string.IsNullOrWhiteSpace(dir) || !Directory.Exists(dir)) return null;
            var p = new EfiStagePayload { Version = string.IsNullOrWhiteSpace(version) ? "unknown" : version.Trim() };
            string stage = Path.Combine(dir, EfiStageConstants.StageFileName);
            string pk = Path.Combine(dir, EfiStageConstants.PkEslFileName);
            string kek = Path.Combine(dir, EfiStageConstants.KekEslFileName);
            string db = Path.Combine(dir, EfiStageConstants.DbEslFileName);
            string dbx = Path.Combine(dir, EfiStageConstants.DbxEslFileName);
            if (File.Exists(stage)) p.StageFilePath = stage;
            if (File.Exists(pk)) p.PkEslPath = pk;
            if (File.Exists(kek)) p.KekEslPath = kek;
            if (File.Exists(db)) p.DbEslPath = db;
            if (File.Exists(dbx)) p.DbxEslPath = dbx;
            try
            {
                var cips = new List<string>();
                string[] files = Directory.GetFiles(dir, "*.cip", SearchOption.TopDirectoryOnly);
                Array.Sort(files, StringComparer.OrdinalIgnoreCase);
                for (int i = 0; i < files.Length; i++)
                {
                    string leaf = Path.GetFileName(files[i]);
                    if (EfiStage.IsValidCksPolicyFileName(leaf)) cips.Add(files[i]);
                }
                if (cips.Count == 1)
                {
                    p.CksPolicyPath = cips[0];
                    p.CksPolicyFileName = Path.GetFileName(cips[0]);
                }
            }
            catch (Exception) { }
            p.TermsFilePath = EfiStage.TermsFileInKit(dir);
            return p;
        }

        // ---- USB disk discovery -----------------------------------------------------------------------------------

        public static List<NagiUsbDiskInfo> DiscoverUsbDisks()
        {
            var list = new List<NagiUsbDiskInfo>();
            try
            {
                var scope = new ManagementScope(@"\\.\root\Microsoft\Windows\Storage");
                scope.Connect();

                int osDiskNum = -1;
                try
                {
                    string sysDrive = Environment.GetEnvironmentVariable("SystemDrive");
                    if (!string.IsNullOrEmpty(sysDrive) && sysDrive.Length >= 1 && char.IsLetter(sysDrive[0]))
                    {
                        char dl = char.ToUpperInvariant(sysDrive[0]);
                        using (var oq = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT DiskNumber FROM MSFT_Partition WHERE DriveLetter='" + dl + "'")))
                        using (var oc = oq.Get())
                            foreach (ManagementObject op in oc) { osDiskNum = Convert.ToInt32(op["DiskNumber"], CultureInfo.InvariantCulture); break; }
                    }
                }
                catch (Exception) { }

                using (var dq = new ManagementObjectSearcher(scope, new ObjectQuery(
                    "SELECT Number, FriendlyName, BusType, Size, UniqueId, SerialNumber, PartitionStyle, IsSystem, IsBoot, IsReadOnly, IsOffline FROM MSFT_Disk")))
                using (var dc = dq.Get())
                {
                    foreach (ManagementObject d in dc)
                    {
                        uint busCode = Convert.ToUInt32(d["BusType"] ?? 0u, CultureInfo.InvariantCulture);
                        if (busCode != 7u) continue;
                        int num = Convert.ToInt32(d["Number"], CultureInfo.InvariantCulture);
                        uint styleCode = Convert.ToUInt32(d["PartitionStyle"] ?? 0u, CultureInfo.InvariantCulture);
                        list.Add(new NagiUsbDiskInfo
                        {
                            DiskNumber = num,
                            FriendlyName = Convert.ToString(d["FriendlyName"] ?? "", CultureInfo.InvariantCulture),
                            BusType = "USB",
                            SizeBytes = Convert.ToUInt64(d["Size"] ?? 0UL, CultureInfo.InvariantCulture),
                            UniqueId = Convert.ToString(d["UniqueId"] ?? "", CultureInfo.InvariantCulture),
                            SerialNumber = Convert.ToString(d["SerialNumber"] ?? "", CultureInfo.InvariantCulture),
                            PartitionStyle = styleCode == 2u ? "GPT" : styleCode == 1u ? "MBR" : "RAW",
                            IsSystem = Convert.ToBoolean(d["IsSystem"] ?? false, CultureInfo.InvariantCulture),
                            IsBoot = Convert.ToBoolean(d["IsBoot"] ?? false, CultureInfo.InvariantCulture),
                            IsOsDisk = osDiskNum >= 0 && num == osDiskNum,
                            IsReadOnly = Convert.ToBoolean(d["IsReadOnly"] ?? false, CultureInfo.InvariantCulture),
                            IsOffline = Convert.ToBoolean(d["IsOffline"] ?? false, CultureInfo.InvariantCulture)
                        });
                    }
                }
                list.Sort((a, b) => a.DiskNumber.CompareTo(b.DiskNumber));
            }
            catch (Exception) { }
            return list;
        }

        // Returns non-system, non-boot, non-OS removable USB drives (filtering out fixed/system/OS disks).
        // Retains small (<12 GiB) and large (>128 GiB) USB sticks when >= 8 GiB so preflight explains the exact limit.
        public static List<NagiUsbDiskInfo> ListRemovableUsbDrives()
        {
            return FilterRemovableUsbDrives(DiscoverUsbDisks());
        }

        public static List<NagiUsbDiskInfo> FilterRemovableUsbDrives(IList<NagiUsbDiskInfo> allDisks)
        {
            var safe = new List<NagiUsbDiskInfo>();
            if (allDisks == null) return safe;
            const ulong minListBytes = 8UL * NagiUsbConstants.GiB;
            for (int i = 0; i < allDisks.Count; i++)
            {
                var d = allDisks[i];
                if (d == null) continue;
                if (!string.Equals(d.BusType, "USB", StringComparison.OrdinalIgnoreCase)) continue;
                if (d.IsSystem || d.IsBoot || d.IsOsDisk) continue;
                if (d.SizeBytes < minListBytes) continue;
                safe.Add(d);
            }
            safe.Sort((a, b) => a.DiskNumber.CompareTo(b.DiskNumber));
            return safe;
        }

        // ---- Pure parsers (unit-tested offline) -------------------------------------------------------------------

        public static bool ParseProgressLine(string line, out int percent, out string stageId)
        {
            percent = 0;
            stageId = null;
            if (string.IsNullOrEmpty(line)) return false;
            string trimmed = line.Trim();
            if (!trimmed.StartsWith(ProgressPrefix, StringComparison.Ordinal)) return false;
            string rest = trimmed.Substring(ProgressPrefix.Length);
            int sep = rest.IndexOf(':');
            if (sep <= 0 || sep >= rest.Length - 1) return false;
            int p;
            if (!int.TryParse(rest.Substring(0, sep), NumberStyles.None, CultureInfo.InvariantCulture, out p)) return false;
            if (p < 0) p = 0;
            if (p > 100) p = 100;
            string stage = rest.Substring(sep + 1).Trim();
            if (stage.Length == 0) return false;
            percent = p;
            stageId = stage;
            return true;
        }

        public static bool TryParseBuildOutJson(string json, out bool ok, out string refusalCode, out string usbRoot)
        {
            string ignoredStep;
            return TryParseBuildOutJson(json, out ok, out refusalCode, out usbRoot, out ignoredStep);
        }

        public static bool TryParseBuildOutJson(
            string json, out bool ok, out string refusalCode, out string usbRoot, out string failedStep)
        {
            ok = false;
            refusalCode = null;
            usbRoot = null;
            failedStep = null;
            if (string.IsNullOrWhiteSpace(json)) return false;
            try
            {
                var ser = new JavaScriptSerializer();
                var map = ser.DeserializeObject(json) as Dictionary<string, object>;
                if (map == null) return false;
                object okObj;
                if (map.TryGetValue("Ok", out okObj) && okObj != null)
                    ok = Convert.ToBoolean(okObj, CultureInfo.InvariantCulture);
                object codeObj;
                if (map.TryGetValue("RefusalCode", out codeObj) && codeObj != null)
                    refusalCode = Convert.ToString(codeObj, CultureInfo.InvariantCulture);
                object rootObj;
                if (map.TryGetValue("UsbRoot", out rootObj) && rootObj != null)
                    usbRoot = Convert.ToString(rootObj, CultureInfo.InvariantCulture);
                object stepObj;
                if (map.TryGetValue("FailedStep", out stepObj) && stepObj != null)
                    failedStep = Convert.ToString(stepObj, CultureInfo.InvariantCulture);
                return true;
            }
            catch (Exception) { return false; }
        }

        // ---- Build log (BD-604) -----------------------------------------------------------------------------------

        // Refusals a user can act on by checking the stick itself. Every other refusal points at the ISO file,
        // the release package, or the PC, so the window must not send the user to the USB cable.
        static readonly string[] DiskRefusalCodes =
        {
            "disk-missing", "disk-system", "disk-not-usb", "disk-offline", "disk-readonly",
            "disk-too-small", "disk-too-large", "disk-toctou", "step-format"
        };

        public static bool IsDiskRefusal(string refusalCode)
        {
            if (string.IsNullOrWhiteSpace(refusalCode)) return false;
            string code = refusalCode.Trim();
            for (int i = 0; i < DiskRefusalCodes.Length; i++)
                if (string.Equals(code, DiskRefusalCodes[i], StringComparison.OrdinalIgnoreCase)) return true;
            return false;
        }

        // One stable place for every build of this PC, readable without administrator rights, so a user finds the
        // same path whether the build ran from Nagi Setup or from the Control App's elevated worker.
        public static string ResolveBuildLogPath()
        {
            try
            {
                string root = Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData);
                if (!string.IsNullOrEmpty(root))
                    return Path.Combine(Path.Combine(root, ProgramDataDirName), BuildLogFileName);
            }
            catch (Exception) { }
            try { return Path.Combine(Path.GetTempPath(), BuildLogFileName); }
            catch (Exception) { return BuildLogFileName; }
        }

        static string ReplaceOrdinal(string text, string find, string replacement)
        {
            if (string.IsNullOrEmpty(text) || string.IsNullOrEmpty(find)) return text;
            var sb = new StringBuilder();
            int from = 0;
            while (true)
            {
                int at = text.IndexOf(find, from, StringComparison.OrdinalIgnoreCase);
                if (at < 0) { sb.Append(text, from, text.Length - from); break; }
                sb.Append(text, from, at - from).Append(replacement);
                from = at + find.Length;
            }
            return sb.ToString();
        }

        // Removes from the log what a tester must not post: the identifiers of the target stick, the account name,
        // the profile path and the computer name. Drive letters, step names, exit codes and cmdlet messages stay,
        // because a report without them says nothing. Pure, so the offline tests cover it.
        public static string ScrubLogText(string text, string uniqueId, string serialNumber,
            string userName, string machineName, string userProfile)
        {
            if (string.IsNullOrEmpty(text)) return text ?? "";
            string s = text;
            if (!string.IsNullOrWhiteSpace(userProfile) && userProfile.Trim().Length > 3)
                s = ReplaceOrdinal(s, userProfile.Trim(), "%USERPROFILE%");
            if (!string.IsNullOrWhiteSpace(uniqueId) && uniqueId.Trim().Length >= 4)
                s = ReplaceOrdinal(s, uniqueId.Trim(), "<usb-id>");
            if (!string.IsNullOrWhiteSpace(serialNumber) && serialNumber.Trim().Length >= 4)
                s = ReplaceOrdinal(s, serialNumber.Trim(), "<usb-serial>");
            s = Regex.Replace(s, @"(?<=\\Users\\)[^\\\r\n""<>/]+", "<user>",
                RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
            if (!string.IsNullOrWhiteSpace(userName) && userName.Trim().Length >= 3)
                s = Regex.Replace(s, @"(?<![A-Za-z0-9])" + Regex.Escape(userName.Trim()) + @"(?![A-Za-z0-9])",
                    "<user>", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
            if (!string.IsNullOrWhiteSpace(machineName) && machineName.Trim().Length >= 3)
                s = Regex.Replace(s, @"(?<![A-Za-z0-9])" + Regex.Escape(machineName.Trim()) + @"(?![A-Za-z0-9])",
                    "<computer>", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
            return s;
        }

        // Builds the text of the log. Separate from the file write so the offline tests read it without a file.
        public static string FormatBuildLog(NagiUsbBuildRequest req, NagiUsbBuildResult res, DateTime utcNow)
        {
            var sb = new StringBuilder();
            sb.AppendLine("Nagi USB builder log");
            sb.AppendLine("written (UTC): " + utcNow.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            if (req != null)
            {
                sb.AppendLine("disk number: " + req.DiskNumber.ToString(CultureInfo.InvariantCulture));
                sb.AppendLine("iso file: " + SafeFileName(req.IsoPath));
                sb.AppendLine("dry run: " + (req.DryRun ? "yes" : "no"));
            }
            if (res != null)
            {
                sb.AppendLine("result: " + (res.Ok ? "ok" : (res.Cancelled ? "cancelled" : "failed")));
                sb.AppendLine("exit code: " + res.ExitCode.ToString(CultureInfo.InvariantCulture));
                sb.AppendLine("refusal code: " + (string.IsNullOrEmpty(res.RefusalCode) ? "-" : res.RefusalCode));
                sb.AppendLine("failed step: " + (string.IsNullOrEmpty(res.FailedStep) ? "-" : res.FailedStep));
            }
            sb.AppendLine();
            sb.AppendLine("---- builder output ----");
            sb.AppendLine(res == null ? "" : (res.Output ?? ""));
            if (res != null && !string.IsNullOrEmpty(res.JsonText))
            {
                sb.AppendLine("---- builder result ----");
                sb.AppendLine(res.JsonText);
            }
            return ScrubLogText(sb.ToString(),
                req == null ? null : req.ExpectedUniqueId,
                req == null ? null : req.ExpectedSerial,
                Environment.UserName, Environment.MachineName,
                SafeUserProfile());
        }

        static string SafeFileName(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return "-";
            try { return Path.GetFileName(path); }
            catch (Exception) { return "-"; }
        }

        static string SafeUserProfile()
        {
            try { return Environment.GetFolderPath(Environment.SpecialFolder.UserProfile); }
            catch (Exception) { return null; }
        }

        // Writes the whole builder output to the log file. Returns its path, or null when nothing could be written.
        public static string WriteBuildLog(NagiUsbBuildRequest req, NagiUsbBuildResult res)
        {
            string path = (req != null && !string.IsNullOrWhiteSpace(req.LogPath)) ? req.LogPath : ResolveBuildLogPath();
            try
            {
                string dir = Path.GetDirectoryName(path);
                if (!string.IsNullOrEmpty(dir) && !Directory.Exists(dir)) Directory.CreateDirectory(dir);
                File.WriteAllText(path, FormatBuildLog(req, res, DateTime.UtcNow), new UTF8Encoding(false));
                return path;
            }
            catch (Exception) { return null; }
        }

        public static bool TryParseInspectIsoJson(string json, string isoPath, out NagiUsbIsoInfo info, out string error)
        {
            info = null;
            error = null;
            if (string.IsNullOrWhiteSpace(json))
            {
                error = "ISO inspection returned no output";
                return false;
            }
            try
            {
                var ser = new JavaScriptSerializer();
                var root = ser.DeserializeObject(json) as Dictionary<string, object>;
                if (root == null)
                {
                    error = "invalid ISO inspection output";
                    return false;
                }
                var parsed = new NagiUsbIsoInfo
                {
                    IsoPath = isoPath,
                    BootloaderTrustChecked = root.ContainsKey("BootloaderTrustChecked") && Convert.ToBoolean(root["BootloaderTrustChecked"], CultureInfo.InvariantCulture),
                    BootloaderTrustedByDb = root.ContainsKey("BootloaderTrustedByDb") && Convert.ToBoolean(root["BootloaderTrustedByDb"], CultureInfo.InvariantCulture),
                    BootloaderTrustDetail = root.ContainsKey("BootloaderTrustDetail") ? Convert.ToString(root["BootloaderTrustDetail"] ?? "", CultureInfo.InvariantCulture) : "",
                    InstallImageBytes = root.ContainsKey("InstallImageBytes") ? Convert.ToUInt64(root["InstallImageBytes"] ?? 0UL, CultureInfo.InvariantCulture) : 0UL
                };
                string kindStr = root.ContainsKey("InstallImageKind") ? Convert.ToString(root["InstallImageKind"] ?? "None", CultureInfo.InvariantCulture) : "None";
                NagiUsbImageKind parsedKind;
                if (Enum.TryParse(kindStr, true, out parsedKind)) parsed.InstallImageKind = parsedKind;
                if (parsed.InstallImageKind == NagiUsbImageKind.Swm) parsed.PreSplitSwmFiles.Add("install.swm");

                object edsObj;
                if (root.TryGetValue("Editions", out edsObj))
                {
                    var arr = edsObj as object[];
                    if (arr != null)
                    {
                        for (int i = 0; i < arr.Length; i++)
                        {
                            var edMap = arr[i] as Dictionary<string, object>;
                            if (edMap == null) continue;
                            object edIdObj;
                            string edId = edMap.TryGetValue("EditionId", out edIdObj) && edIdObj != null
                                ? Convert.ToString(edIdObj, CultureInfo.InvariantCulture) : "";
                            string ver = edMap.ContainsKey("Version") ? Convert.ToString(edMap["Version"] ?? "", CultureInfo.InvariantCulture) : "";
                            parsed.Editions.Add(new NagiUsbEditionInfo
                            {
                                Index = edMap.ContainsKey("Index") ? Convert.ToInt32(edMap["Index"], CultureInfo.InvariantCulture) : 0,
                                Name = edMap.ContainsKey("Name") ? Convert.ToString(edMap["Name"] ?? "", CultureInfo.InvariantCulture) : "",
                                EditionId = edId,
                                Version = ver,
                                BuildNumber = NagiUsbEditionPolicy.ParseBuildNumber(ver),
                                CksSupported = edMap.ContainsKey("CksSupported") && Convert.ToBoolean(edMap["CksSupported"], CultureInfo.InvariantCulture),
                                RefusalReason = edMap.ContainsKey("RefusalReason") ? Convert.ToString(edMap["RefusalReason"] ?? "", CultureInfo.InvariantCulture) : ""
                            });
                        }
                    }
                }
                info = parsed;
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                return false;
            }
        }

        // ---- Hidden PowerShell builder execution with streaming progress & cancellation ---------------------------

        static string PowerShellExePath
        {
            get
            {
                return Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.System),
                    @"WindowsPowerShell\v1.0\powershell.exe");
            }
        }

        public static List<string> BuildPowerShellArguments(NagiUsbBuildRequest req, string outJsonPath)
        {
            if (req == null) throw new ArgumentNullException("req");
            var psArgs = new List<string>
            {
                "-IsoPath", QuoteWin32Arg(req.IsoPath ?? ""),
                "-DiskNumber", req.DiskNumber.ToString(CultureInfo.InvariantCulture)
            };
            if (!string.IsNullOrWhiteSpace(req.Version)) { psArgs.Add("-Version"); psArgs.Add(QuoteWin32Arg(req.Version)); }
            if (!string.IsNullOrWhiteSpace(req.EfiKitDir)) { psArgs.Add("-EfiKitDir"); psArgs.Add(QuoteWin32Arg(req.EfiKitDir)); }
            if (!string.IsNullOrWhiteSpace(req.PackageDir)) { psArgs.Add("-PackageDir"); psArgs.Add(QuoteWin32Arg(req.PackageDir)); }
            if (!string.IsNullOrWhiteSpace(req.WinPeExe)) { psArgs.Add("-WinPeExe"); psArgs.Add(QuoteWin32Arg(req.WinPeExe)); }
            if (!string.IsNullOrWhiteSpace(req.ExpectedUniqueId)) { psArgs.Add("-ExpectedUniqueId"); psArgs.Add(QuoteWin32Arg(req.ExpectedUniqueId)); }
            if (!string.IsNullOrWhiteSpace(req.ExpectedSerial)) { psArgs.Add("-ExpectedSerial"); psArgs.Add(QuoteWin32Arg(req.ExpectedSerial)); }
            if (req.ExpectedSizeBytes > 0UL) { psArgs.Add("-ExpectedSizeBytes"); psArgs.Add(req.ExpectedSizeBytes.ToString(CultureInfo.InvariantCulture)); }
            if (!string.IsNullOrWhiteSpace(req.ExpectedFriendlyName)) { psArgs.Add("-ExpectedFriendlyName"); psArgs.Add(QuoteWin32Arg(req.ExpectedFriendlyName)); }
            if (!string.IsNullOrWhiteSpace(outJsonPath)) { psArgs.Add("-JsonOut"); psArgs.Add(QuoteWin32Arg(outJsonPath)); }
            if (req.AllowLargeUsb) psArgs.Add("-AllowLargeUsb");
            if (req.DryRun) psArgs.Add("-DryRun");
            if (req.ConfirmErase) psArgs.Add("-ConfirmErase");
            return psArgs;
        }

        public static int RunPowerShellScript(
            string scriptPath,
            IList<string> psArgs,
            Action<string> onLine,
            CancellationToken cancel,
            out string combinedOutput)
        {
            combinedOutput = "";
            if (string.IsNullOrWhiteSpace(scriptPath) || !File.Exists(scriptPath))
            {
                combinedOutput = "USB builder script not found";
                return 1;
            }
            var argLine = new StringBuilder();
            argLine.Append("-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ").Append(QuoteWin32Arg(scriptPath));
            if (psArgs != null)
            {
                for (int i = 0; i < psArgs.Count; i++)
                {
                    argLine.Append(' ').Append(psArgs[i]);
                }
            }

            var psi = new ProcessStartInfo(PowerShellExePath, argLine.ToString())
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                WindowStyle = ProcessWindowStyle.Hidden,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                RedirectStandardInput = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8
            };

            var gate = new object();
            var sb = new StringBuilder();
            using (var p = new Process { StartInfo = psi })
            {
                p.OutputDataReceived += (s, e) =>
                {
                    if (e.Data == null) return;
                    lock (gate) sb.AppendLine(e.Data);
                    if (onLine != null) onLine(e.Data);
                };
                p.ErrorDataReceived += (s, e) =>
                {
                    if (e.Data == null) return;
                    lock (gate) sb.AppendLine(e.Data);
                    if (onLine != null) onLine(e.Data);
                };
                p.Start();
                try { p.StandardInput.Close(); } catch (Exception) { }
                p.BeginOutputReadLine();
                p.BeginErrorReadLine();

                while (!p.WaitForExit(200))
                {
                    if (cancel.IsCancellationRequested)
                    {
                        try { if (!p.HasExited) p.Kill(); } catch (Exception) { }
                        break;
                    }
                }
                try { p.WaitForExit(2000); } catch (Exception) { }
                lock (gate) combinedOutput = sb.ToString();
                if (cancel.IsCancellationRequested) return -1;
                return p.HasExited ? p.ExitCode : 1;
            }
        }

        public static NagiUsbIsoInfo InspectIso(
            string builderScriptPath,
            string isoPath,
            string efiKitDir,
            CancellationToken cancel,
            out string error)
        {
            error = null;
            if (string.IsNullOrWhiteSpace(builderScriptPath) || !File.Exists(builderScriptPath))
            {
                error = "USB builder script is missing";
                return null;
            }
            string tmpJson = Path.Combine(Path.GetTempPath(), "nagi-usb-iso-" + Guid.NewGuid().ToString("N") + ".json");
            try
            {
                var psArgs = new List<string>
                {
                    "-InspectIso",
                    "-IsoPath", QuoteWin32Arg(isoPath ?? ""),
                    "-JsonOut", QuoteWin32Arg(tmpJson)
                };
                if (!string.IsNullOrWhiteSpace(efiKitDir))
                {
                    psArgs.Add("-EfiKitDir");
                    psArgs.Add(QuoteWin32Arg(efiKitDir));
                }
                string output;
                int code = RunPowerShellScript(builderScriptPath, psArgs, null, cancel, out output);
                if (cancel.IsCancellationRequested)
                {
                    error = "cancelled";
                    return null;
                }
                if (code != 0 || !File.Exists(tmpJson))
                {
                    error = string.IsNullOrWhiteSpace(output) ? "ISO inspection failed" : output.Trim();
                    return null;
                }
                string json = File.ReadAllText(tmpJson, Encoding.UTF8);
                NagiUsbIsoInfo info;
                string parseErr;
                if (!TryParseInspectIsoJson(json, isoPath, out info, out parseErr))
                {
                    error = parseErr;
                    return null;
                }
                return info;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                return null;
            }
            finally
            {
                try { if (File.Exists(tmpJson)) File.Delete(tmpJson); } catch (Exception) { }
            }
        }

        public static NagiUsbBuildResult RunBuild(
            NagiUsbBuildRequest req,
            Action<NagiUsbProgressEvent> onProgress,
            CancellationToken cancel)
        {
            var res = new NagiUsbBuildResult();
            if (req == null || string.IsNullOrWhiteSpace(req.BuilderScript) || !File.Exists(req.BuilderScript))
            {
                res.Ok = false;
                res.ExitCode = 1;
                res.RefusalCode = "winpe-missing";
                res.Output = "USB builder script is missing";
                res.LogPath = WriteBuildLog(req, res);
                return res;
            }

            bool ownsTempJson = string.IsNullOrWhiteSpace(req.OutJsonPath);
            string jsonPath = ownsTempJson
                ? Path.Combine(Path.GetTempPath(), "nagi-usb-build-" + Guid.NewGuid().ToString("N") + ".json")
                : req.OutJsonPath;

            try
            {
                var psArgs = BuildPowerShellArguments(req, jsonPath);
                Action<string> lineHandler = null;
                if (onProgress != null)
                {
                    lineHandler = line =>
                    {
                        int pct;
                        string stage;
                        if (ParseProgressLine(line, out pct, out stage))
                        {
                            onProgress(new NagiUsbProgressEvent { Percent = pct, StageId = stage, RawLine = line });
                        }
                    };
                }

                string output;
                int code = RunPowerShellScript(req.BuilderScript, psArgs, lineHandler, cancel, out output);
                res.ExitCode = code;
                res.Output = output;
                if (cancel.IsCancellationRequested)
                {
                    res.Cancelled = true;
                    res.Ok = false;
                    res.RefusalCode = "cancelled";
                    res.LogPath = WriteBuildLog(req, res);
                    return res;
                }

                if (File.Exists(jsonPath))
                {
                    res.JsonText = File.ReadAllText(jsonPath, Encoding.UTF8);
                    bool jsonOk;
                    string refusalCode;
                    string usbRoot;
                    string failedStep;
                    if (TryParseBuildOutJson(res.JsonText, out jsonOk, out refusalCode, out usbRoot, out failedStep))
                    {
                        res.Ok = code == 0 && jsonOk;
                        res.RefusalCode = refusalCode;
                        res.UsbRoot = usbRoot;
                        res.FailedStep = failedStep;
                        res.LogPath = WriteBuildLog(req, res);
                        return res;
                    }
                }
                res.Ok = code == 0;
                if (!res.Ok && string.IsNullOrEmpty(res.RefusalCode)) res.RefusalCode = "unknown";
                res.LogPath = WriteBuildLog(req, res);
                return res;
            }
            catch (Exception ex)
            {
                res.Ok = false;
                res.ExitCode = 1;
                res.RefusalCode = "unknown";
                res.Output = ex.Message;
                res.LogPath = WriteBuildLog(req, res);
                return res;
            }
            finally
            {
                if (ownsTempJson)
                {
                    try { if (File.Exists(jsonPath)) File.Delete(jsonPath); } catch (Exception) { }
                }
            }
        }
    }
}
