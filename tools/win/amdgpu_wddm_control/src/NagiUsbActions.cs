// Elevated CLI runner and live Windows providers for the Nagi USB Windows 11 Installer Builder
// (docs/design/nagi-usb-installer.md). Invokes colocated nagi-usb\New-NagiUsb.ps1 with validated arguments.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Management;
using System.Text;
using System.Web.Script.Serialization;
using Microsoft.Win32;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public static class NagiUsbActions
    {
        const string ReleaseRegistrySubKey = @"SOFTWARE\amdgpu-wddm\Release";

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

        // BLOCKER-4: Check HKLM\SOFTWARE\amdgpu-wddm\Release\InstallRoot\efi (safe across InstallRoot\control -> apps\<ver> junction),
        // then relative ..\efi and .\efi fallbacks.
        public static string FindBundledEfiKitDir()
        {
            var candidates = new List<string>();
            string installRoot = ReadReleaseRegistryValue("InstallRoot");
            if (!string.IsNullOrWhiteSpace(installRoot))
                candidates.Add(Path.Combine(installRoot, "efi"));
            candidates.Add(Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "efi")));
            candidates.Add(Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "..", "efi")));
            candidates.Add(Path.Combine(Program.AppDirectory, "efi"));

            for (int i = 0; i < candidates.Count; i++)
                if (File.Exists(Path.Combine(candidates[i], EfiStageConstants.StageFileName))) return candidates[i];
            return null;
        }

        // BLOCKER-4: Check HKLM\SOFTWARE\amdgpu-wddm\Release\RepairSetup (written by install.ps1) first, then ..\setup.exe.
        public static string FindBundledPackageDir()
        {
            string repairSetup = ReadReleaseRegistryValue("RepairSetup");
            if (!string.IsNullOrWhiteSpace(repairSetup) && File.Exists(repairSetup))
            {
                string dir = Path.GetDirectoryName(repairSetup);
                if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir)) return dir;
            }
            string parent = Path.GetFullPath(Path.Combine(Program.AppDirectory, ".."));
            if (File.Exists(Path.Combine(parent, "setup.exe"))) return parent;
            return null;
        }

        public static string FindBundledWinPeExe()
        {
            string[] candidates =
            {
                Path.Combine(Program.AppDirectory, "nagi-usb", "nagi-winpe.exe"),
                Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "tools", "nagi-usb", "nagi-winpe.exe")),
                Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "nagi-usb", "nagi-winpe.exe"))
            };
            for (int i = 0; i < candidates.Length; i++)
                if (File.Exists(candidates[i])) return candidates[i];
            return null;
        }

        public static string FindBuilderScript()
        {
            string[] candidates =
            {
                Path.Combine(Program.AppDirectory, "nagi-usb", "New-NagiUsb.ps1"),
                Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "tools", "nagi-usb", "New-NagiUsb.ps1")),
                Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "nagi-usb", "New-NagiUsb.ps1"))
            };
            for (int i = 0; i < candidates.Length; i++)
                if (File.Exists(candidates[i])) return candidates[i];
            return null;
        }

        static string QuoteArg(string s)
        {
            return NagiUsbControl.QuoteWin32Arg(s);
        }

        static int RunPowerShellBuilder(string scriptPath, List<string> psArgs, out string output)
        {
            output = "";
            string psExe = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),
                @"WindowsPowerShell\v1.0\powershell.exe");
            var argLine = new StringBuilder();
            argLine.Append("-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ").Append(QuoteArg(scriptPath));
            for (int i = 0; i < psArgs.Count; i++)
            {
                argLine.Append(' ').Append(psArgs[i]);
            }

            var psi = new ProcessStartInfo(psExe, argLine.ToString())
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8
            };
            using (var p = Process.Start(psi))
            {
                var stdout = p.StandardOutput.ReadToEndAsync();
                var stderr = p.StandardError.ReadToEndAsync();
                p.WaitForExit();
                output = (stdout.Result ?? "") + (stderr.Result ?? "");
                return p.ExitCode;
            }
        }

        public static NagiUsbIsoInfo InspectIsoLive(string isoPath, string efiKitDir, out string error)
        {
            error = null;
            string script = FindBuilderScript();
            if (string.IsNullOrEmpty(script))
            {
                error = Strings.T("usb.err.no-builder");
                return null;
            }
            string tmpJson = Path.Combine(Path.GetTempPath(), "nagi-usb-iso-" + Guid.NewGuid().ToString("N") + ".json");
            try
            {
                var psArgs = new List<string> { "-InspectIso", "-IsoPath", QuoteArg(isoPath), "-JsonOut", QuoteArg(tmpJson) };
                if (!string.IsNullOrEmpty(efiKitDir)) { psArgs.Add("-EfiKitDir"); psArgs.Add(QuoteArg(efiKitDir)); }
                string output;
                int code = RunPowerShellBuilder(script, psArgs, out output);
                if (code != 0 || !File.Exists(tmpJson))
                {
                    error = string.IsNullOrWhiteSpace(output) ? "ISO inspection failed" : output.Trim();
                    return null;
                }
                string json = File.ReadAllText(tmpJson, Encoding.UTF8);
                var ser = new JavaScriptSerializer();
                var root = ser.DeserializeObject(json) as Dictionary<string, object>;
                if (root == null) { error = "invalid ISO inspection output"; return null; }

                var info = new NagiUsbIsoInfo
                {
                    IsoPath = isoPath,
                    BootloaderTrustChecked = Convert.ToBoolean(root["BootloaderTrustChecked"], CultureInfo.InvariantCulture),
                    BootloaderTrustedByDb = Convert.ToBoolean(root["BootloaderTrustedByDb"], CultureInfo.InvariantCulture),
                    BootloaderTrustDetail = Convert.ToString(root["BootloaderTrustDetail"] ?? "", CultureInfo.InvariantCulture),
                    InstallImageBytes = Convert.ToUInt64(root["InstallImageBytes"] ?? 0UL, CultureInfo.InvariantCulture)
                };
                string kindStr = Convert.ToString(root["InstallImageKind"] ?? "None", CultureInfo.InvariantCulture);
                NagiUsbImageKind parsedKind;
                if (Enum.TryParse(kindStr, true, out parsedKind)) info.InstallImageKind = parsedKind;
                if (info.InstallImageKind == NagiUsbImageKind.Swm) info.PreSplitSwmFiles.Add("install.swm");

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
                            string ver = Convert.ToString(edMap["Version"] ?? "", CultureInfo.InvariantCulture);
                            info.Editions.Add(new NagiUsbEditionInfo
                            {
                                Index = Convert.ToInt32(edMap["Index"], CultureInfo.InvariantCulture),
                                Name = Convert.ToString(edMap["Name"] ?? "", CultureInfo.InvariantCulture),
                                EditionId = edId,
                                Version = ver,
                                BuildNumber = NagiUsbEditionPolicy.ParseBuildNumber(ver),
                                CksSupported = Convert.ToBoolean(edMap["CksSupported"], CultureInfo.InvariantCulture),
                                RefusalReason = Convert.ToString(edMap["RefusalReason"] ?? "", CultureInfo.InvariantCulture)
                            });
                        }
                    }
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

        public static int Run(string[] args)
        {
            NagiUsbCliRequest req;
            string parseErr;
            if (!NagiUsbControl.TryParseCli(args, out req, out parseErr))
            {
                Console.WriteLine(parseErr);
                return 2;
            }
            if (req.Verb == "list-usb")
            {
                var disks = DiscoverUsbDisks();
                var sb = new StringBuilder();
                foreach (var d in disks)
                {
                    var val = NagiUsbDiskPolicy.ValidateTarget(d, req.AllowLargeUsb);
                    sb.AppendLine(d.FormatLabel() + " -> " + (val.Ok ? "OK" : "REFUSED: " + val.Refusal));
                }
                WriteOut(req.OutFile, sb.ToString());
                return 0;
            }
            if (req.Verb == "inspect-iso")
            {
                string efiKit = string.IsNullOrEmpty(req.EfiKitDir) ? FindBundledEfiKitDir() : req.EfiKitDir;
                string err;
                var info = InspectIsoLive(req.IsoPath, efiKit, out err);
                if (info == null)
                {
                    WriteOut(req.OutFile, "error: " + (err ?? "unknown"));
                    return 1;
                }
                WriteOut(req.OutFile, "iso: " + info.IsoPath + ", editions=" + info.Editions.Count.ToString(CultureInfo.InvariantCulture));
                return 0;
            }
            if (req.Verb == "build")
            {
                if (!req.DryRun && !Program.IsElevated())
                {
                    Console.WriteLine("administrator rights are required for --nagi-usb build");
                    return Program.NotElevated;
                }
                if (!req.DryRun && !req.ConfirmErase)
                {
                    WriteOut(req.OutFile, "{\"Ok\":false,\"RefusalCode\":\"confirm-required\"}");
                    return 3;
                }
                string script = FindBuilderScript();
                if (string.IsNullOrEmpty(script))
                {
                    WriteOut(req.OutFile, "{\"Ok\":false,\"RefusalCode\":\"winpe-missing\"}");
                    return 1;
                }
                string efiKit = string.IsNullOrEmpty(req.EfiKitDir) ? FindBundledEfiKitDir() : req.EfiKitDir;
                string pkgDir = string.IsNullOrEmpty(req.PackageDir) ? FindBundledPackageDir() : req.PackageDir;
                string winPe = string.IsNullOrEmpty(req.WinPeExe) ? FindBundledWinPeExe() : req.WinPeExe;

                var psArgs = new List<string>
                {
                    "-IsoPath", QuoteArg(req.IsoPath),
                    "-DiskNumber", req.DiskNumber.Value.ToString(CultureInfo.InvariantCulture),
                    "-Version", QuoteArg(Program.VersionText)
                };
                if (!string.IsNullOrEmpty(efiKit)) { psArgs.Add("-EfiKitDir"); psArgs.Add(QuoteArg(efiKit)); }
                if (!string.IsNullOrEmpty(pkgDir)) { psArgs.Add("-PackageDir"); psArgs.Add(QuoteArg(pkgDir)); }
                if (!string.IsNullOrEmpty(winPe)) { psArgs.Add("-WinPeExe"); psArgs.Add(QuoteArg(winPe)); }
                if (!string.IsNullOrEmpty(req.ExpectedUniqueId)) { psArgs.Add("-ExpectedUniqueId"); psArgs.Add(QuoteArg(req.ExpectedUniqueId)); }
                if (!string.IsNullOrEmpty(req.ExpectedSerial)) { psArgs.Add("-ExpectedSerial"); psArgs.Add(QuoteArg(req.ExpectedSerial)); }
                if (req.ExpectedSizeBytes > 0UL) { psArgs.Add("-ExpectedSizeBytes"); psArgs.Add(req.ExpectedSizeBytes.ToString(CultureInfo.InvariantCulture)); }
                if (!string.IsNullOrEmpty(req.ExpectedFriendlyName)) { psArgs.Add("-ExpectedFriendlyName"); psArgs.Add(QuoteArg(req.ExpectedFriendlyName)); }
                if (!string.IsNullOrEmpty(req.OutFile)) { psArgs.Add("-JsonOut"); psArgs.Add(QuoteArg(req.OutFile)); }
                if (req.AllowLargeUsb) psArgs.Add("-AllowLargeUsb");
                if (req.DryRun) psArgs.Add("-DryRun");
                if (req.ConfirmErase) psArgs.Add("-ConfirmErase");

                string output;
                int code = RunPowerShellBuilder(script, psArgs, out output);
                if (string.IsNullOrEmpty(req.OutFile)) Console.WriteLine(output);
                else if (!File.Exists(req.OutFile)) WriteOut(req.OutFile, "{\"Ok\":false,\"RefusalCode\":\"unknown\"}");
                return code;
            }
            return 2;
        }

        static void WriteOut(string path, string text)
        {
            if (!string.IsNullOrEmpty(path)) File.WriteAllText(path, text ?? "", new UTF8Encoding(false));
            else Console.WriteLine(text ?? "");
        }
    }
}
