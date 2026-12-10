// Pure Control App contract for EFI stage management (docs/design/efi-stage-management.md).
// No WinForms, file I/O, or Win32 calls here; all state mapping, CLI argument parsing and plain-word views are
// deterministic and unit-tested.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed class EfiDiskItem
    {
        public int DiskNumber { get; set; }
        public string Label { get; set; }
        public bool IsOsBootDisk { get; set; }
    }

    public sealed class EfiStageSnapshot
    {
        public bool ReadOk { get; set; }
        public bool StageInstalled { get; set; }
        public string InstalledVersion { get; set; }
        public string MediaRoute { get; set; }         // "gpt-nvme", "mbr-usb", "gpt-usb", "unknown"
        public string BootRoute { get; set; }          // "stage-permanent", "stage-onetime", "windows-direct", "usb-default", "needs-repair", "unknown"
        public string FirmwareKind { get; set; }       // "p6-setup", "p6-user-project", "p6-user-other", "stock", "legacy", "unknown"
        public bool? SecureBootOn { get; set; }
        public bool TpmWitnessAvailable { get; set; }
        public bool TpmWitnessNeedsAdmin { get; set; }
        public bool TpmWitnessConfirmed { get; set; }
        public uint TpmHandoffState { get; set; }
        public bool TpmStatePresent { get; set; }
        public bool CoreUnlockEnabled { get; set; }
        public bool PreOsTpmEnabled { get; set; }
        public string SbMode { get; set; }
        public string SbWindows { get; set; }
        public bool FilesHealthy { get; set; }
        public bool NeedsRouteRepair { get; set; }
        public string EspIdentity { get; set; }
        public int SelectedDiskNumber { get; set; } = -1;
        public List<EfiDiskItem> Disks { get; set; } = new List<EfiDiskItem>();
        public string StageGuid { get; set; }
        public string Error { get; set; }
        public TpmDiagnosticsSummary TpmDiagnostics { get; set; }
        public BootOrderSnapshot BootOrder { get; set; }
    }

    public sealed class EfiStageCliRequest
    {
        public string Verb { get; set; }               // status, repair-files, update-files, enable-boot, promote-boot, repair-boot, remove-boot, configure, revert-files, remove-tpm-state
        public bool DryRun { get; set; }
        public bool Consent { get; set; }
        public bool ConfirmRemoveTpm { get; set; }
        public string EspRoot { get; set; }
        public int? TargetDisk { get; set; }
        public string SourceDir { get; set; }
        public string OutFile { get; set; }
        public bool? CoreUnlock { get; set; }
        public bool? PreOsTpm { get; set; }
        public string SbMode { get; set; }
        public string SbWindows { get; set; }
        public string ResetMethod { get; set; }
        public string BootOrderCsv { get; set; }
    }

    public static class EfiStageControl
    {
        public const string CliSwitch = "--efi-stage";

        public static readonly string[] ValidVerbs =
        {
            "status", "repair-files", "update-files", "enable-boot", "promote-boot",
            "repair-boot", "remove-boot", "configure", "revert-files", "remove-tpm-state",
            "boot-order-read", "efi-boot-order", "efi-boot-order-restore"
        };

        public static string FirmwareKindKey(FirmwareSecureBootKind kind)
        {
            switch (kind)
            {
                case FirmwareSecureBootKind.P6SetupMode: return "p6-setup";
                case FirmwareSecureBootKind.P6UserModeProjectPk: return "p6-user-project";
                case FirmwareSecureBootKind.P6UserModeOtherPk: return "p6-user-other";
                case FirmwareSecureBootKind.StockNoSecureBoot: return "stock";
                case FirmwareSecureBootKind.LegacyBios: return "legacy";
                default: return "unknown";
            }
        }

        // Classifies the active boot route from the ESP media route, Layer 1 files, Layer 2 firmware boot state and
        // TPM servicer witness (docs/design/efi-stage-management.md).
        public static EfiStageSnapshot BuildSnapshot(
            EspResolution esp,
            EfiStageFileState files,
            FirmwareSecureBootReading firmware,
            EfiFirmwareBootState boot,
            TpmWitnessReading witness)
        {
            return BuildSnapshot(esp, files, firmware, boot, witness, null, null, null);
        }

        public static EfiStageSnapshot BuildSnapshot(
            EspResolution esp,
            EfiStageFileState files,
            FirmwareSecureBootReading firmware,
            EfiFirmwareBootState boot,
            TpmWitnessReading witness,
            TpmStateSlotHeader slotA,
            TpmStateSlotHeader slotB,
            string stageLogTail)
        {
            return BuildSnapshot(esp, files, firmware, boot, witness, slotA, slotB, stageLogTail, null);
        }

        public static EfiStageSnapshot BuildSnapshot(
            EspResolution esp,
            EfiStageFileState files,
            FirmwareSecureBootReading firmware,
            EfiFirmwareBootState boot,
            TpmWitnessReading witness,
            TpmStateSlotHeader slotA,
            TpmStateSlotHeader slotB,
            string stageLogTail,
            BootOrderSnapshot bootOrder)
        {
            var s = new EfiStageSnapshot
            {
                ReadOk = true,
                MediaRoute = esp != null && !string.IsNullOrEmpty(esp.MediaRoute) ? esp.MediaRoute : "unknown",
                FirmwareKind = firmware != null ? FirmwareKindKey(firmware.Kind) : "unknown",
                SecureBootOn = firmware != null ? firmware.SecureBootOn : null,
                BootRoute = "unknown",
                CoreUnlockEnabled = true,
                PreOsTpmEnabled = true,
                SbMode = "audit",
                SbWindows = "0"
            };

            if (esp != null && esp.Candidates != null)
            {
                foreach (var cand in esp.Candidates)
                {
                    if (cand == null || cand.DiskNumber < 0) continue;
                    s.Disks.Add(new EfiDiskItem
                    {
                        DiskNumber = cand.DiskNumber,
                        Label = cand.FormatDiskLabel(),
                        IsOsBootDisk = cand.IsOsBootDisk
                    });
                }
            }
            if (esp != null && esp.Ok && esp.Selected != null)
            {
                if (esp.Selected.Identity != null) s.EspIdentity = esp.Selected.Identity.Format();
                s.SelectedDiskNumber = esp.Selected.DiskNumber;
            }
            else if (esp != null && !esp.Ok)
                s.Error = esp.Reason;

            if (files != null)
            {
                s.StageInstalled = files.StagePresent;
                s.InstalledVersion = files.InstalledVersion;
                s.FilesHealthy = files.FilesHealthy;
                s.TpmStatePresent = files.TpmDirPresent && (files.TpmStateAPresent || files.TpmStateBPresent);
                if (files.RecordedOptions != null)
                {
                    s.CoreUnlockEnabled = files.RecordedOptions.CoreUnlock;
                    s.PreOsTpmEnabled = files.RecordedOptions.PreOsTpm;
                    s.SbMode = files.RecordedOptions.SbMode;
                    s.SbWindows = files.RecordedOptions.SbWindows;
                }
            }

            if (witness != null)
            {
                s.TpmWitnessAvailable = witness.Available;
                s.TpmWitnessNeedsAdmin = !witness.Available && witness.Win32Error == 5;
                s.TpmWitnessConfirmed = witness.StageBootConfirmed;
                s.TpmHandoffState = (uint)witness.Handoff;
            }
            s.TpmDiagnostics = AmdgpuWddmControl.TpmDiagnostics.Build(witness, files, slotA, slotB, stageLogTail);
            s.BootOrder = bootOrder;

            if (s.MediaRoute == "mbr-usb")
            {
                s.BootRoute = "usb-default";
            }
            else if (boot != null && boot.Readable)
            {
                if (boot.StageEntry != null)
                {
                    s.StageGuid = boot.StageEntry.Guid;
                    if (boot.StageIsFirstInDisplayOrder)
                    {
                        s.BootRoute = "stage-permanent";
                    }
                    else if (boot.StageInBootSequence)
                    {
                        s.BootRoute = "stage-onetime";
                    }
                    else
                    {
                        // Entry exists but Windows Boot Manager is ahead of it (e.g. after Windows Setup rewrite).
                        s.BootRoute = "needs-repair";
                        s.NeedsRouteRepair = true;
                    }
                }
                else
                {
                    s.BootRoute = s.StageInstalled ? "windows-direct" : "windows-direct";
                }
            }
            return s;
        }

        public static bool TryParseCli(string[] args, out EfiStageCliRequest req, out string error)
        {
            req = null;
            error = null;
            if (args == null || args.Length < 2 || args[0] != CliSwitch)
            {
                error = "usage: --efi-stage <verb> [--dry-run] [--consent] [--esp <dir>] [--source <dir>] [--out <file>]";
                return false;
            }
            string verb = args[1];
            bool known = false;
            for (int i = 0; i < ValidVerbs.Length; i++)
                if (ValidVerbs[i] == verb) { known = true; break; }
            if (!known)
            {
                error = "unknown --efi-stage verb: " + verb;
                return false;
            }
            var r = new EfiStageCliRequest { Verb = verb };
            for (int i = 2; i < args.Length; i++)
            {
                string a = args[i];
                if (a == "--dry-run") r.DryRun = true;
                else if (a == "--consent") r.Consent = true;
                else if (a == "--confirm-remove-tpm") r.ConfirmRemoveTpm = true;
                else if (a == "--esp" && i + 1 < args.Length) r.EspRoot = args[++i];
                else if (a == "--disk" && i + 1 < args.Length)
                {
                    int dn;
                    if (!int.TryParse(args[++i], NumberStyles.Integer, CultureInfo.InvariantCulture, out dn) || dn < 0)
                    {
                        error = "--disk must be a non-negative physical disk number";
                        return false;
                    }
                    r.TargetDisk = dn;
                }
                else if (a == "--source" && i + 1 < args.Length) r.SourceDir = args[++i];
                else if (a == "--out" && i + 1 < args.Length) r.OutFile = args[++i];
                else if (a == "--unlock" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    if (v != "0" && v != "1") { error = "--unlock must be 0 or 1"; return false; }
                    r.CoreUnlock = (v == "1");
                }
                else if (a == "--tpm" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    if (v != "0" && v != "1") { error = "--tpm must be 0 or 1"; return false; }
                    r.PreOsTpm = (v == "1");
                }
                else if (a == "--sb-mode" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    if (v != "audit" && v != "enforce" && v != "off") { error = "--sb-mode must be audit, enforce or off"; return false; }
                    r.SbMode = v;
                }
                else if (a == "--sb-windows" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    if (v != "0" && v != "1" && v != "off") { error = "--sb-windows must be 0, 1 or off"; return false; }
                    r.SbWindows = v;
                }
                else if (a == "--reset" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    if (v != "warm" && v != "fadt" && v != "none") { error = "--reset must be warm, fadt or none"; return false; }
                    r.ResetMethod = v;
                }
                else if (a == "--order" && i + 1 < args.Length)
                {
                    string v = args[++i];
                    string[] parsed;
                    string orderErr;
                    if (!BootOrder.ParseOrderCsv(v, out parsed, out orderErr))
                    {
                        error = "--order invalid: " + orderErr;
                        return false;
                    }
                    r.BootOrderCsv = BootOrder.FormatOrderCsv(parsed);
                }
                else
                {
                    error = "unknown or incomplete option: " + a;
                    return false;
                }
            }
            if (r.Verb == "efi-boot-order" && string.IsNullOrEmpty(r.BootOrderCsv))
            {
                error = "efi-boot-order requires --order <id1>,<id2>,...";
                return false;
            }
            req = r;
            return true;
        }

        // Plain-word UI formatters (G-NOINT safe: only fixed localized strings and plain version numbers).
        public static string VersionText(EfiStageSnapshot s)
        {
            if (s == null || !s.StageInstalled) return Strings.T("efi.version.none");
            return string.IsNullOrWhiteSpace(s.InstalledVersion) ? Strings.T("efi.version.unknown") : s.InstalledVersion;
        }

        public static string RouteText(EfiStageSnapshot s)
        {
            if (s == null) return Strings.T("efi.route.unknown");
            switch (s.BootRoute)
            {
                case "stage-permanent": return Strings.T("efi.route.stage-permanent");
                case "stage-onetime": return Strings.T("efi.route.stage-onetime");
                case "windows-direct": return Strings.T("efi.route.windows-direct");
                case "usb-default": return Strings.T("efi.route.usb-default");
                case "needs-repair": return Strings.T("efi.route.needs-repair");
                default: return Strings.T("efi.route.unknown");
            }
        }

        public static string SecureBootText(EfiStageSnapshot s)
        {
            if (s == null) return Strings.T("efi.sb.unknown");
            switch (s.FirmwareKind)
            {
                case "p6-user-project": return Strings.T("efi.sb.p6-user-project");
                case "p6-setup": return Strings.T("efi.sb.p6-setup");
                case "p6-user-other": return Strings.T("efi.sb.p6-user-other");
                case "stock": return Strings.T("efi.sb.stock");
                case "legacy": return Strings.T("efi.sb.legacy");
                default: return Strings.T("efi.sb.unknown");
            }
        }

        public static string TpmWitnessText(EfiStageSnapshot s)
        {
            if (s == null) return Strings.T("efi.tpm.unavailable");
            if (s.TpmDiagnostics != null) return AmdgpuWddmControl.TpmDiagnostics.HandoffText(s.TpmDiagnostics);
            if (s.TpmWitnessConfirmed) return Strings.T("efi.tpm.confirmed");
            if (s.TpmWitnessNeedsAdmin) return Strings.T("efi.tpm.needs-admin");
            if (s.TpmWitnessAvailable) return Strings.T("efi.tpm.not-active");
            return Strings.T("efi.tpm.unavailable");
        }

        // Technical single-line summary for --status, logs, and support reports.
        public static string StatusText(EfiStageSnapshot s)
        {
            if (s == null) return "not read";
            if (!s.ReadOk && !string.IsNullOrEmpty(s.Error)) return "error: " + s.Error;
            var sb = new StringBuilder();
            sb.Append(s.StageInstalled ? "installed" : "absent");
            if (!string.IsNullOrEmpty(s.InstalledVersion)) sb.Append(" (" + s.InstalledVersion + ")");
            sb.Append(", media=" + (s.MediaRoute ?? "unknown"));
            sb.Append(", route=" + (s.BootRoute ?? "unknown"));
            sb.Append(", firmware=" + (s.FirmwareKind ?? "unknown"));
            sb.Append(", tpm-witness=" + (s.TpmWitnessConfirmed ? "confirmed" : s.TpmWitnessNeedsAdmin ? "needs-admin" : "none"));
            sb.Append(", tpm-state=" + (s.TpmStatePresent ? "present" : "absent"));
            if (s.TpmDiagnostics != null)
                sb.Append(", " + AmdgpuWddmControl.TpmDiagnostics.FormatTechnical(s.TpmDiagnostics));
            if (s.BootOrder != null)
                sb.Append(", boot-order=" + (s.BootOrder.Readable ? s.BootOrder.Entries.Count.ToString(CultureInfo.InvariantCulture) + "-entries" : s.BootOrder.NeedsAdmin ? "needs-admin" : "unreadable"));
            return sb.ToString();
        }

        // Deterministic fixture for --smoke, --smoke-render, and --smoke-labels (no disk/BCD/UEFI access).
        public static EfiStageSnapshot Fixture()
        {
            return new EfiStageSnapshot
            {
                ReadOk = true,
                StageInstalled = true,
                InstalledVersion = "0.7.216.100-tester.28",
                MediaRoute = "gpt-nvme",
                BootRoute = "stage-permanent",
                FirmwareKind = "p6-user-project",
                SecureBootOn = true,
                TpmWitnessAvailable = true,
                TpmWitnessConfirmed = true,
                TpmHandoffState = (uint)TpmHandoffState.Taken,
                TpmStatePresent = true,
                CoreUnlockEnabled = true,
                PreOsTpmEnabled = true,
                SbMode = "enforce",
                SbWindows = "0",
                FilesHealthy = true,
                NeedsRouteRepair = false,
                TpmDiagnostics = new TpmDiagnosticsSummary
                {
                    HandoffKind = "confirmed",
                    HandoffBytes = 2048u,
                    ActiveSlot = "A",
                    ActiveSequence = 4UL,
                    SlotAValid = true,
                    SequenceA = 4UL,
                    StartupMode = "clear",
                    Pcr7AuthorityKind = "measured"
                },
                BootOrder = BootOrder.Fixture()
            };
        }
    }
}
