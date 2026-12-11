// Pure Control App contract for the Windows 11 Installer USB builder (docs/design/nagi-usb-installer.md).
// No WinForms or Win32 calls here; CLI argument parsing, elevated command generation, preflight summaries,
// and plain-word localized UI formatting are deterministic and unit-tested.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed class NagiUsbCliRequest
    {
        public string Verb { get; set; }       // "list-usb", "inspect-iso", "build"
        public string IsoPath { get; set; }
        public int? DiskNumber { get; set; }
        public string EfiKitDir { get; set; }
        public string PackageDir { get; set; }
        public string WinPeExe { get; set; }
        public string OutFile { get; set; }
        public bool AllowLargeUsb { get; set; }
        public bool DryRun { get; set; }
        public bool ConfirmErase { get; set; }
    }

    public sealed class NagiUsbPreflightSummary
    {
        public bool Ok { get; set; }
        public string Refusal { get; set; }
        public ulong Fat32PartitionBytes { get; set; }
        public NagiUsbImageCopyMode ImageCopyMode { get; set; }
        public int SupportedEditionCount { get; set; }
        public int RefusedEditionCount { get; set; }
        public bool BootloaderTrusted { get; set; }
        public NagiUsbBuildPlan Plan { get; set; }
    }

    public static class NagiUsbControl
    {
        public const string CliSwitch = "--nagi-usb";

        public static readonly string[] ValidVerbs = { "list-usb", "inspect-iso", "build" };

        public static bool TryParseCli(string[] args, out NagiUsbCliRequest req, out string error)
        {
            req = null;
            error = null;
            if (args == null || args.Length < 2 || args[0] != CliSwitch)
            {
                error = "usage: --nagi-usb <list-usb|inspect-iso|build> [--iso <path>] [--disk <N>] [--efi-kit <dir>] [--package <dir>] [--winpe <exe>] [--allow-large-usb] [--dry-run] [--confirm-erase] [--out <file>]";
                return false;
            }
            string verb = args[1];
            bool known = false;
            for (int i = 0; i < ValidVerbs.Length; i++)
                if (ValidVerbs[i] == verb) { known = true; break; }
            if (!known)
            {
                error = "unknown --nagi-usb verb: " + verb;
                return false;
            }
            var r = new NagiUsbCliRequest { Verb = verb };
            for (int i = 2; i < args.Length; i++)
            {
                string a = args[i];
                if (a == "--dry-run") r.DryRun = true;
                else if (a == "--confirm-erase") r.ConfirmErase = true;
                else if (a == "--allow-large-usb") r.AllowLargeUsb = true;
                else if (a == "--iso" && i + 1 < args.Length) r.IsoPath = args[++i];
                else if (a == "--efi-kit" && i + 1 < args.Length) r.EfiKitDir = args[++i];
                else if (a == "--package" && i + 1 < args.Length) r.PackageDir = args[++i];
                else if (a == "--winpe" && i + 1 < args.Length) r.WinPeExe = args[++i];
                else if (a == "--out" && i + 1 < args.Length) r.OutFile = args[++i];
                else if (a == "--disk" && i + 1 < args.Length)
                {
                    int dn;
                    if (!int.TryParse(args[++i], NumberStyles.Integer, CultureInfo.InvariantCulture, out dn) || dn < 0)
                    {
                        error = "--disk must be a non-negative physical disk number";
                        return false;
                    }
                    r.DiskNumber = dn;
                }
                else
                {
                    error = "unknown or incomplete option: " + a;
                    return false;
                }
            }
            if (r.Verb == "inspect-iso" && string.IsNullOrWhiteSpace(r.IsoPath))
            {
                error = "inspect-iso requires --iso <path>";
                return false;
            }
            if (r.Verb == "build")
            {
                if (string.IsNullOrWhiteSpace(r.IsoPath))
                {
                    error = "build requires --iso <path>";
                    return false;
                }
                if (!r.DiskNumber.HasValue)
                {
                    error = "build requires --disk <N>";
                    return false;
                }
            }
            req = r;
            return true;
        }

        public static string[] BuildElevatedArgs(NagiUsbCliRequest req)
        {
            if (req == null) throw new ArgumentNullException("req");
            var args = new List<string> { CliSwitch, req.Verb };
            if (!string.IsNullOrWhiteSpace(req.IsoPath)) { args.Add("--iso"); args.Add(req.IsoPath); }
            if (req.DiskNumber.HasValue) { args.Add("--disk"); args.Add(req.DiskNumber.Value.ToString(CultureInfo.InvariantCulture)); }
            if (!string.IsNullOrWhiteSpace(req.EfiKitDir)) { args.Add("--efi-kit"); args.Add(req.EfiKitDir); }
            if (!string.IsNullOrWhiteSpace(req.PackageDir)) { args.Add("--package"); args.Add(req.PackageDir); }
            if (!string.IsNullOrWhiteSpace(req.WinPeExe)) { args.Add("--winpe"); args.Add(req.WinPeExe); }
            if (!string.IsNullOrWhiteSpace(req.OutFile)) { args.Add("--out"); args.Add(req.OutFile); }
            if (req.AllowLargeUsb) args.Add("--allow-large-usb");
            if (req.DryRun) args.Add("--dry-run");
            if (req.ConfirmErase) args.Add("--confirm-erase");
            return args.ToArray();
        }

        public static NagiUsbPreflightSummary SummarizePreflight(
            NagiUsbDiskInfo disk,
            NagiUsbIsoInfo iso,
            EfiStagePayload payload,
            bool allowLargeUsb)
        {
            var plan = NagiUsbPlanner.BuildPlan(disk, iso, payload, allowLargeUsb);
            return new NagiUsbPreflightSummary
            {
                Ok = plan.Ok,
                Refusal = plan.Refusal,
                Fat32PartitionBytes = plan.Fat32PartitionBytes,
                ImageCopyMode = plan.ImageCopyMode,
                SupportedEditionCount = plan.SupportedEditions.Count,
                RefusedEditionCount = plan.RefusedEditions.Count,
                BootloaderTrusted = iso != null && iso.BootloaderTrustChecked && iso.BootloaderTrustedByDb,
                Plan = plan
            };
        }

        public static string FormatCopyModeText(NagiUsbImageCopyMode mode)
        {
            switch (mode)
            {
                case NagiUsbImageCopyMode.DirectCopy: return Strings.T("usb.copy.direct");
                case NagiUsbImageCopyMode.SplitWim: return Strings.T("usb.copy.split-wim");
                case NagiUsbImageCopyMode.ExportAndSplitEsd: return Strings.T("usb.copy.split-esd");
                case NagiUsbImageCopyMode.CopySplitSwm: return Strings.T("usb.copy.pre-split");
                default: return Strings.T("usb.copy.unknown");
            }
        }

        public static string FormatPreflightText(NagiUsbPreflightSummary s)
        {
            if (s == null) return Strings.T("usb.preflight.idle");
            if (!s.Ok) return Strings.T("usb.preflight.blocked", s.Refusal ?? Strings.T("usb.preflight.unknown-error"));
            double partGib = s.Fat32PartitionBytes / (double)NagiUsbConstants.GiB;
            var sb = new StringBuilder();
            sb.AppendLine(Strings.T("usb.preflight.ready",
                partGib.ToString("0.0", CultureInfo.InvariantCulture),
                s.SupportedEditionCount.ToString(CultureInfo.InvariantCulture),
                FormatCopyModeText(s.ImageCopyMode)));
            if (s.RefusedEditionCount > 0)
            {
                sb.Append(Strings.T("usb.preflight.skipped-home",
                    s.RefusedEditionCount.ToString(CultureInfo.InvariantCulture)));
            }
            return sb.ToString().TrimEnd();
        }

        public static List<NagiUsbDiskInfo> FixtureDisks()
        {
            return new List<NagiUsbDiskInfo>
            {
                new NagiUsbDiskInfo
                {
                    DiskNumber = 2,
                    FriendlyName = "SanDisk Extreme",
                    BusType = "USB",
                    SizeBytes = 64UL * NagiUsbConstants.GiB,
                    UniqueId = "FIXTURE-USB-2",
                    SerialNumber = "FIXTURE-SN-2",
                    PartitionStyle = "MBR"
                }
            };
        }

        public static NagiUsbIsoInfo FixtureIso()
        {
            var iso = new NagiUsbIsoInfo
            {
                IsoPath = @"D:\Win11_24H2_English_x64.iso",
                BootEfiPath = @"D:\efi\boot\bootx64.efi",
                InstallImagePath = @"D:\sources\install.wim",
                InstallImageKind = NagiUsbImageKind.Wim,
                InstallImageBytes = 5UL * NagiUsbConstants.GiB,
                BootloaderTrustChecked = true,
                BootloaderTrustedByDb = true,
                BootloaderTrustDetail = "matched"
            };
            iso.Editions.Add(new NagiUsbEditionInfo
            {
                Index = 1,
                Name = "Windows 11 Home",
                Version = "10.0.26100.1742",
                BuildNumber = 26100,
                CksSupported = false,
                RefusalReason = NagiUsbConstants.CksHomeRefusalMessage
            });
            iso.Editions.Add(new NagiUsbEditionInfo
            {
                Index = 2,
                Name = "Windows 11 Pro",
                Version = "10.0.26100.1742",
                BuildNumber = 26100,
                CksSupported = true
            });
            return iso;
        }
    }
}
