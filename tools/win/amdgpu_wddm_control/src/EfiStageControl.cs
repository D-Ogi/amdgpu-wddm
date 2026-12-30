// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pure Control App contract for EFI stage management (docs/design/efi-stage-management.md).
// No WinForms or Win32 calls here; all state mapping, CLI argument parsing, action dispatch and plain-word views are
// deterministic and unit-tested.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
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
        internal int? ExpectedDisk { get; set; }
        internal string ExpectedEsp { get; set; }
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

        // Status also reads the TPM witness to find the volume that started Windows.
        internal static bool CanRead(BoardCapabilities board)
        {
            return board != null && board.HasFunction("efi-stage", 0) && board.HasFunction("tpm", 0);
        }

        // A temporary loss of board eligibility invalidates even a read of the default disk (-1).
        internal static bool IsCurrentRead(BoardCapabilities board, int disk, int epoch, int selectedDisk, int currentEpoch)
        {
            return disk == selectedDisk && epoch == currentEpoch && CanRead(board);
        }

        internal static bool HasActionTarget(EfiStageSnapshot snapshot, int selectedDisk)
        {
            return snapshot != null && snapshot.ReadOk && snapshot.SelectedDiskNumber >= 0 &&
                (selectedDisk < 0 || selectedDisk == snapshot.SelectedDiskNumber) &&
                !string.IsNullOrEmpty(snapshot.EspIdentity);
        }

        // Elevation can make the TPM witness readable and change the default choice.
        // Removable disks can also reuse the same number while confirmation is open.
        internal static bool MatchesExpectedEsp(EfiStageCliRequest request, EspCandidate selected)
        {
            if (!request.ExpectedDisk.HasValue) return true;
            return selected != null && selected.DiskNumber == request.ExpectedDisk.Value &&
                selected.Identity != null && selected.Identity.IsValid &&
                string.Equals(selected.Identity.Format(), request.ExpectedEsp, StringComparison.Ordinal);
        }

        // The window uses the saved options or the default. It never forces unlock off.
        internal static bool CanUseSavedOptions(BoardCapabilities board)
        {
            return CanRead(board) && board.HasFunction("cores", BoardCapabilities.Cpu);
        }

        internal static int Dispatch(BoardCapabilities board, EfiStageCliRequest request,
            Func<EfiStageCliRequest, int> run, Action<string> refuse)
        {
            if (!CanRead(board))
            {
                refuse("EFI stage requires a confirmed BC-250 with EFI stage and TPM support.");
                return 3;
            }
            // These operations can use the saved options or the default (unlock on).
            // Decide before reading those options from the system partition.
            string verb = request.Verb;
            bool usesOptions = verb == "configure" || verb == "repair-files" || verb == "update-files" ||
                verb == "enable-boot" || verb == "repair-boot";
            if ((request.CoreUnlock ?? usesOptions) && !CanUseSavedOptions(board))
            {
                refuse("Core unlock requires active CPU control and core support on this board.");
                return 3;
            }
            return run(request);
        }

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
                else if (a == "--expect-esp" && i + 2 < args.Length)
                {
                    int disk;
                    if (r.ExpectedDisk.HasValue || !int.TryParse(args[++i], NumberStyles.None, CultureInfo.InvariantCulture, out disk) ||
                        string.IsNullOrWhiteSpace(args[i + 1]))
                    {
                        error = "--expect-esp requires a disk number and partition identity";
                        return false;
                    }
                    r.ExpectedDisk = disk;
                    r.ExpectedEsp = args[++i];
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

        // Loads bc250-stage.efi, Secure Boot ESL databases (pk, kek, db, dbx), and a single valid {GUID}.cip policy
        // from sourceDir. Returns null when sourceDir or bc250-stage.efi is missing.
        public static EfiStagePayload LoadPayloadFromDirectory(string sourceDir, string versionText)
        {
            if (string.IsNullOrEmpty(sourceDir) || !Directory.Exists(sourceDir)) return null;
            string stage = Path.Combine(sourceDir, EfiStageConstants.StageFileName);
            if (!File.Exists(stage)) return null;
            var p = new EfiStagePayload
            {
                Version = versionText,
                StageFilePath = stage
            };
            string pk = Path.Combine(sourceDir, EfiStageConstants.PkEslFileName);
            string kek = Path.Combine(sourceDir, EfiStageConstants.KekEslFileName);
            string db = Path.Combine(sourceDir, EfiStageConstants.DbEslFileName);
            string dbx = Path.Combine(sourceDir, EfiStageConstants.DbxEslFileName);
            if (File.Exists(pk)) p.PkEslPath = pk;
            if (File.Exists(kek)) p.KekEslPath = kek;
            if (File.Exists(db)) p.DbEslPath = db;
            if (File.Exists(dbx)) p.DbxEslPath = dbx;
            var validCips = new List<string>();
            foreach (var f in Directory.GetFiles(sourceDir, "{*}.cip"))
            {
                if (EfiStage.IsValidCksPolicyFileName(Path.GetFileName(f))) validCips.Add(f);
            }
            validCips.Sort(StringComparer.Ordinal);
            if (validCips.Count == 1)
            {
                p.CksPolicyPath = validCips[0];
                p.CksPolicyFileName = Path.GetFileName(validCips[0]);
            }
            p.TermsFilePath = EfiStage.TermsFileInKit(sourceDir);
            return p;
        }

        // Dispatches one validated --efi-stage action against injected providers (live in EfiStageActions, fake in tests).
        public static EfiActionResult ExecuteAction(
            EfiStageCliRequest req,
            EspResolution esp,
            EfiStageOptions opts,
            FirmwareSecureBootReading fw,
            TpmWitnessReading witness,
            IStageSignatureVerifier sig,
            IEfiBcdRunner bcd,
            IBitLockerSuspender bl,
            Func<string, EfiStagePayload> loadPayload)
        {
            if (req == null) return null;
            switch (req.Verb)
            {
                case "repair-files":
                case "update-files":
                {
                    var payload = loadPayload != null ? loadPayload(req.SourceDir) : null;
                    // A reading of the firmware entries that is not readable does not show that no entry starts the
                    // stage: it counts as an entry, so that the update suspends BitLocker first (PCR 0).
                    bool activeEntry = false;
                    if (esp.MediaRoute != "mbr-usb")
                    {
                        var bs = EfiStage.ReadFirmwareBootState(bcd);
                        activeEntry = !bs.Readable || bs.StageEntry != null;
                    }
                    var l1 = EfiStage.ApplyLayer1Files(esp.Selected.VolumeRoot, payload, opts, esp.MediaRoute, req.DryRun, activeEntry, bl, "", fw, sig, false);
                    if (l1.Ok && payload != null && !string.IsNullOrEmpty(payload.CksPolicyPath))
                    {
                        var cks = EfiStage.ApplyCksPolicy(esp.Selected.VolumeRoot, payload, req.DryRun);
                        foreach (var step in cks.Steps) l1.Steps.Add(step);
                        if (cks.Mutated) l1.Mutated = true;
                        if (!cks.Ok)
                        {
                            l1.Ok = false;
                            l1.Refusal = cks.Refusal;
                        }
                    }
                    return l1;
                }
                case "enable-boot":
                {
                    string partDev = (esp.Selected != null && !esp.Selected.IsOsBootDisk && !string.IsNullOrEmpty(esp.Selected.VolumeRoot))
                        ? esp.Selected.VolumeRoot.TrimEnd('\\') : null;
                    string targetPartDev = partDev != null ? "partition=" + partDev : null;
                    return EfiStage.EnableBootEntry(esp.Selected.VolumeRoot, esp.MediaRoute, opts, fw, sig, bcd, bl, "", req.Consent, false, targetPartDev, req.DryRun);
                }
                case "promote-boot":
                    return EfiStage.PromoteBootEntryPermanent(esp.MediaRoute, witness, bcd, req.DryRun);
                case "repair-boot":
                    return EfiStage.RepairBootEntry(esp.Selected.VolumeRoot, esp.MediaRoute, opts, fw, witness, sig, bcd, bl, "", req.Consent, req.DryRun);
                case "remove-boot":
                    return EfiStage.RemoveBootEntry(esp.MediaRoute, bcd, req.DryRun);
                case "configure":
                    return EfiStage.ConfigureStageOptions(esp.Selected.VolumeRoot, esp.MediaRoute, opts, bcd, req.DryRun);
                case "revert-files":
                    return EfiStage.RevertLayer1Files(esp.Selected.VolumeRoot, req.DryRun);
                case "remove-tpm-state":
                    return EfiStage.RemoveTpmState(esp.Selected.VolumeRoot, req.ConfirmRemoveTpm, req.DryRun);
                default:
                    return null;
            }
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
