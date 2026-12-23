// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Elevated CLI runner and live Windows providers for the Nagi USB Windows 11 Installer Builder
// (docs/design/nagi-usb-installer.md). Delegates shared host orchestration to AmdgpuWddm.NagiUsbHost.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public static class NagiUsbActions
    {
        public static List<NagiUsbDiskInfo> DiscoverUsbDisks()
        {
            return NagiUsbHost.DiscoverUsbDisks();
        }

        public static string FindBundledEfiKitDir()
        {
            return NagiUsbHost.ResolveEfiKitDir(Program.AppDirectory, null);
        }

        public static string FindBundledPackageDir()
        {
            return NagiUsbHost.ResolveDriverPackageDir(Program.AppDirectory, null, null);
        }

        public static string FindBundledWinPeExe()
        {
            return NagiUsbHost.ResolveWinPeExe(Program.AppDirectory, null);
        }

        public static string FindBuilderScript()
        {
            return NagiUsbHost.ResolveBuilderScript(Program.AppDirectory, null);
        }

        public static NagiUsbIsoInfo InspectIsoLive(string isoPath, string efiKitDir, out string error)
        {
            string script = FindBuilderScript();
            if (string.IsNullOrEmpty(script))
            {
                error = Strings.T("usb.err.no-builder");
                return null;
            }
            return NagiUsbHost.InspectIso(script, isoPath, efiKitDir, CancellationToken.None, out error);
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
                    // The window reads the out file, so it must name this refusal and not fall back to "unknown".
                    WriteOut(req.OutFile, "{\"Ok\":false,\"RefusalCode\":\"admin-required\"}");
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
                var buildReq = new NagiUsbBuildRequest
                {
                    BuilderScript = script,
                    IsoPath = req.IsoPath,
                    DiskNumber = req.DiskNumber.Value,
                    Version = Program.VersionText,
                    EfiKitDir = string.IsNullOrEmpty(req.EfiKitDir) ? FindBundledEfiKitDir() : req.EfiKitDir,
                    PackageDir = string.IsNullOrEmpty(req.PackageDir) ? FindBundledPackageDir() : req.PackageDir,
                    WinPeExe = string.IsNullOrEmpty(req.WinPeExe) ? FindBundledWinPeExe() : req.WinPeExe,
                    ExpectedUniqueId = req.ExpectedUniqueId,
                    ExpectedSerial = req.ExpectedSerial,
                    ExpectedSizeBytes = req.ExpectedSizeBytes,
                    ExpectedFriendlyName = req.ExpectedFriendlyName,
                    AllowLargeUsb = req.AllowLargeUsb,
                    DryRun = req.DryRun,
                    ConfirmErase = req.ConfirmErase,
                    OutJsonPath = req.OutFile
                };
                var res = NagiUsbHost.RunBuild(buildReq, null, CancellationToken.None);
                if (string.IsNullOrEmpty(req.OutFile)) Console.WriteLine(res.Output ?? "");
                // The builder writes this file itself for each of its own results. A missing file means the
                // script could not run at all, and then the host's own code says more than "unknown".
                else if (!File.Exists(req.OutFile))
                    WriteOut(req.OutFile, "{\"Ok\":false,\"RefusalCode\":\"" + NagiUsbControl.SafeRefusalCode(res.RefusalCode) + "\"}");
                return res.ExitCode;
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
