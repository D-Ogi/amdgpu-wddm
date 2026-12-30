// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for shared EFI stage management (tools/release/installer/EfiStage.cs) and Control App
// integration (EfiStageControl.cs). Uses fake ESP directories, fake BCD outputs, fake UEFI firmware variables,
// fake TPM witness replies, and fake BitLocker state; never touches real ESP, BCD, NVRAM, or drivers.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using AmdgpuWddm;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void EfiStageTests(string repo)
    {
        // 1. Cross-check IOCTL and struct tpmserv_status constants against driver/tpm/tpmserv_ioctl.h.
        string ioctlHeader = File.ReadAllText(Path.Combine(repo, @"driver\tpm\tpmserv_ioctl.h"));
        Check(ioctlHeader.Contains("TPMSERV_DEVICE_TYPE\t0x8BC2u"), "efi-stage: TPMSERV_DEVICE_TYPE matches header");
        Check(ioctlHeader.Contains("TPMSERV_STATUS_VERSION\t3u"), "efi-stage: TPMSERV_STATUS_VERSION matches header");
        Check(ioctlHeader.Contains("TPMSERV_HANDOFF_TAKEN\t3u"), "efi-stage: TPMSERV_HANDOFF_TAKEN matches header");
        Equal(EfiStageConstants.TpmServStatusBytes, Marshal.SizeOf(typeof(TpmServicerStatusRaw)), "efi-stage: tpmserv_status raw struct size is 64 bytes");
        Equal(0x8BC2600Cu, EfiStageConstants.IoctlTpmServGetStatus, "efi-stage: IOCTL_TPMSERV_GET_STATUS CTL_CODE matches");

        // 2. Volume identity: GPT and MBR (including Windows byte offset -> LBA conversion and refusals).
        var gptGuid = new Guid("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE");
        var gptId = EfiVolumeIdentity.FromGpt(gptGuid);
        Check(gptId.IsValid && gptId.Kind == EfiVolumeKind.Gpt, "efi-stage: GPT identity valid");
        Check(gptId.Format().StartsWith("GPT:{AAAAAAAA-", StringComparison.Ordinal), "efi-stage: GPT identity format");
        Throws<ArgumentException>(() => EfiVolumeIdentity.FromGpt(Guid.Empty), "efi-stage: empty GPT GUID refused");

        var mbrId = EfiVolumeIdentity.FromMbrByteOffset(0x12345678u, 2048UL * 512UL, 512u, 1u);
        Check(mbrId.IsValid && mbrId.Kind == EfiVolumeKind.Mbr, "efi-stage: MBR identity valid");
        Equal(2048UL, mbrId.MbrStartLba, "efi-stage: MBR start LBA = offset / sectorSize");
        Equal("MBR:12345678:lba=2048:part=1", mbrId.Format(), "efi-stage: MBR identity text format");
        Throws<ArgumentException>(() => EfiVolumeIdentity.FromMbrByteOffset(1u, 1024UL, 0u, 1u), "efi-stage: zero sector size refused");
        Throws<ArgumentException>(() => EfiVolumeIdentity.FromMbrByteOffset(1u, 513UL, 512u, 1u), "efi-stage: unaligned MBR offset refused");
        Throws<ArgumentException>(() => EfiVolumeIdentity.FromMbr(1u, 2048UL, 0u), "efi-stage: partition number 0 refused");

        // 3. ESP detection: GPT NVMe vs MBR USB, BD-393 witness volume precedence, ambiguous refusal.
        var nvmeEsp = new EspCandidate
        {
            VolumeRoot = @"\\?\Volume{nvme}\",
            Identity = gptId,
            PartitionStyle = "GPT",
            PartitionTypeGuid = EfiStageConstants.GptEspPartitionTypeGuid,
            FileSystem = "FAT32",
            BusType = "NVMe",
            IsSystem = true,
            IsBoot = true,
            HasWindowsBootManager = true
        };
        var usbEsp = new EspCandidate
        {
            VolumeRoot = @"\\?\Volume{usb}\",
            Identity = mbrId,
            PartitionStyle = "MBR",
            MbrPartitionType = EfiStageConstants.MbrFat32LbaType,
            FileSystem = "FAT32",
            BusType = "USB",
            IsSystem = true,
            IsBoot = false,
            HasWindowsBootManager = true
        };
        var selGpt = EfiStage.SelectTargetEsp(new[] { nvmeEsp }, null);
        Check(selGpt.Ok && selGpt.MediaRoute == "gpt-nvme", "efi-stage: selects single GPT NVMe ESP");

        var selUsb = EfiStage.SelectTargetEsp(new[] { usbEsp }, null);
        Check(selUsb.Ok && selUsb.MediaRoute == "mbr-usb", "efi-stage: selects single MBR USB type-12 partition");

        // BD-393 special case: both NVMe and USB stick present; witness volume picks the USB stick unambiguously!
        var selAmbig = EfiStage.SelectTargetEsp(new[] { nvmeEsp, usbEsp }, null);
        Check(!selAmbig.Ok && selAmbig.Ambiguous, "efi-stage: refuses ambiguous dual system ESP without witness");
        var selWitnessUsb = EfiStage.SelectTargetEsp(new[] { nvmeEsp, usbEsp }, mbrId);
        Check(selWitnessUsb.Ok && selWitnessUsb.MatchedByWitness && selWitnessUsb.MediaRoute == "mbr-usb", "efi-stage: witness selects MBR USB over NVMe ESP (BD-393)");

        var badFs = new EspCandidate
        {
            VolumeRoot = @"\\?\Volume{ntfs}\",
            Identity = gptId,
            PartitionStyle = "GPT",
            PartitionTypeGuid = EfiStageConstants.GptEspPartitionTypeGuid,
            FileSystem = "NTFS",
            IsSystem = true
        };
        Check(!EfiStage.SelectTargetEsp(new[] { badFs }, null).Ok, "efi-stage: rejects non-FAT32 partition");

        // 4. TPM servicer witness parsing.
        var rawStatus = new byte[EfiStageConstants.TpmServStatusBytes];
        BitConverter.GetBytes(3u).CopyTo(rawStatus, 0);    // version
        BitConverter.GetBytes(1u).CopyTo(rawStatus, 4);    // attached
        BitConverter.GetBytes((uint)TpmHandoffState.Taken).CopyTo(rawStatus, 56);
        BitConverter.GetBytes(2048u).CopyTo(rawStatus, 60);
        var witnessOk = EfiStage.ParseTpmServicerStatus(rawStatus);
        Check(witnessOk.StageBootConfirmed, "efi-stage: TPMSERV_HANDOFF_TAKEN + attached + sound size confirms stage boot");

        BitConverter.GetBytes((uint)TpmHandoffState.None).CopyTo(rawStatus, 56);
        Check(!EfiStage.ParseTpmServicerStatus(rawStatus).StageBootConfirmed, "efi-stage: TPMSERV_HANDOFF_NONE does not confirm");
        BitConverter.GetBytes((uint)TpmHandoffState.Bad).CopyTo(rawStatus, 56);
        Check(!EfiStage.ParseTpmServicerStatus(rawStatus).StageBootConfirmed, "efi-stage: TPMSERV_HANDOFF_BAD does not confirm");
        BitConverter.GetBytes((uint)TpmHandoffState.Taken).CopyTo(rawStatus, 56);
        BitConverter.GetBytes(40u).CopyTo(rawStatus, 60); // shorter than header (80 bytes)
        Check(!EfiStage.ParseTpmServicerStatus(rawStatus).StageBootConfirmed, "efi-stage: truncated handoff bytes does not confirm");
        Check(!EfiStage.ParseTpmServicerStatus(new byte[16]).Available, "efi-stage: short status buffer rejected");

        // 5. Load options validation and round-trip.
        var opts = new EfiStageOptions();
        Equal("acpi.ssdt.tpm=1", opts.ToLoadOptions(), "efi-stage: default options enable pre-OS TPM ACPI HID");
        opts.CoreUnlock = false;
        opts.PreOsTpm = false;
        opts.SbMode = "enforce";
        Check(opts.Validate(false, false) != null, "efi-stage: sb.mode=enforce refused without db.esl and dbx.esl");
        Check(opts.Validate(true, true) == null, "efi-stage: sb.mode=enforce valid with db.esl and dbx.esl");
        opts.SbWindows = "1";
        opts.SbMode = "audit";
        Check(opts.Validate(true, true) != null, "efi-stage: sb.windows=1 refused without sb.mode=enforce");
        opts.SbMode = "enforce";
        Check(opts.Validate(true, true) == null, "efi-stage: sb.windows=1 valid with sb.mode=enforce + databases");
        string encoded = opts.ToLoadOptions();
        var parsed = EfiStageOptions.ParseLoadOptions(encoded);
        Check(!parsed.CoreUnlock && !parsed.PreOsTpm && parsed.SbMode == "enforce" && parsed.SbWindows == "1", "efi-stage: load options round-trip");

        var sbOffOpts = new EfiStageOptions { SbMode = "enforce", SbWindows = "off" };
        string sbOffStr = sbOffOpts.ToLoadOptions();
        Check(sbOffStr.Contains("sb.windows=off") && !sbOffStr.Contains("sb.mode="), "efi-stage: sb.windows=off omits sb.mode");

        // 6. Layer 1 filesystem staging, repair, rollback, and revert preserving \EFI\BC250\tpm.
        string tmp = NewTempDir("efi-stage-ut-");
        string fakeEsp = Path.Combine(tmp, "esp");
        string pkgDir = Path.Combine(tmp, "pkg");
        Directory.CreateDirectory(fakeEsp);
        Directory.CreateDirectory(pkgDir);
        try
        {
            string srcStage = Path.Combine(pkgDir, "bc250-stage.efi");
            string srcDb = Path.Combine(pkgDir, "db.esl");
            string srcDbx = Path.Combine(pkgDir, "dbx.esl");
            File.WriteAllBytes(srcStage, Encoding.ASCII.GetBytes("MZ-FAKE-STAGE-V1"));
            File.WriteAllBytes(srcDb, Encoding.ASCII.GetBytes("DB-ESL-V1"));
            File.WriteAllBytes(srcDbx, Encoding.ASCII.GetBytes("DBX-ESL-V1"));

            // Seed pre-OS TPM state on ESP that MUST survive install, update, and standard revert.
            string tpmDir = Path.Combine(fakeEsp, @"EFI\BC250\tpm");
            Directory.CreateDirectory(tpmDir);
            string stateA = Path.Combine(tpmDir, "state-a.bin");
            File.WriteAllBytes(stateA, Encoding.ASCII.GetBytes("SEALED-TPM-STATE-A"));

            // Every kit carries the additional terms of the loader, and the staging reads their bytes, so
            // the kit of this test holds the text of the repository.
            string srcTerms = Path.Combine(pkgDir, EfiStageConstants.TermsFileName);
            File.Copy(Path.Combine(repo, EfiStageConstants.TermsFileName), srcTerms, true);

            var payload = new EfiStagePayload
            {
                Version = "0.7.250-test",
                StageFilePath = srcStage,
                StageSha256 = EfiStage.Sha256File(srcStage),
                DbEslPath = srcDb,
                DbxEslPath = srcDbx,
                TermsFilePath = srcTerms
            };

            // A kit without those terms: the loader is not staged, and nothing of this system changes
            // for it. The state of BitLocker is one of the things that stay as they were.
            int noTermsSuspends = 0;
            var noTermsBl = new DelegateBitLockerSuspender(() => "on", r => { noTermsSuspends++; return ""; });
            var noTerms = new EfiStagePayload
            {
                Version = "0.7.250-test",
                StageFilePath = srcStage,
                StageSha256 = EfiStage.Sha256File(srcStage),
                DbEslPath = srcDb,
                DbxEslPath = srcDbx
            };
            var noTermsRes = EfiStage.ApplyLayer1Files(fakeEsp, noTerms, new EfiStageOptions(), "gpt-nvme", false, true, noTermsBl, "", null, null, false);
            Check(!noTermsRes.Ok && !noTermsRes.Mutated && noTermsSuspends == 0 &&
                  !File.Exists(Path.Combine(fakeEsp, @"EFI\BC250\bc250-stage.efi")),
                  "efi-stage: a kit without the additional terms is refused before anything changes");

            // Dry run writes nothing.
            var dry = EfiStage.ApplyLayer1Files(fakeEsp, payload, new EfiStageOptions(), "gpt-nvme", true, false, null, "", null, null, false);
            Check(dry.Ok && !dry.Mutated && !File.Exists(Path.Combine(fakeEsp, @"EFI\BC250\bc250-stage.efi")), "efi-stage: Layer 1 dry-run writes nothing");

            // Real Layer 1 install.
            var l1 = EfiStage.ApplyLayer1Files(fakeEsp, payload, new EfiStageOptions(), "gpt-nvme", false, false, null, "", null, null, false);
            Check(l1.Ok && l1.Mutated, "efi-stage: Layer 1 applies cleanly");
            var inspected = EfiStage.InspectEspFiles(fakeEsp);
            Check(inspected.FilesHealthy && inspected.InstalledVersion == "0.7.250-test" && inspected.TpmStateAPresent, "efi-stage: Layer 1 verified and TPM state preserved");

            // Update with BitLocker on suspends BitLocker for PCR 0.
            int blSuspendCount = 0;
            var blProv = new DelegateBitLockerSuspender(() => "on", r => { blSuspendCount++; return ""; });
            var l1Upd = EfiStage.ApplyLayer1Files(fakeEsp, payload, new EfiStageOptions(), "gpt-nvme", false, true, blProv, "", null, null, false);
            Check(l1Upd.Ok && blSuspendCount == 1, "efi-stage: active stage update suspends BitLocker for PCR 0");

            // Bad manifest hash refuses before touching disk.
            // The terms are in this kit, so the refusal below can only be the hash of the loader.
            var badPayload = new EfiStagePayload { Version = "0.7.251", StageFilePath = srcStage, StageSha256 = new string('0', 64), TermsFilePath = srcTerms };
            var badRes = EfiStage.ApplyLayer1Files(fakeEsp, badPayload, new EfiStageOptions(), "gpt-nvme", false, false, null, "", null, null, false);
            Check(!badRes.Ok && badRes.Refusal.IndexOf("SHA-256", StringComparison.OrdinalIgnoreCase) >= 0, "efi-stage: manifest SHA-256 mismatch refused");

            // Revert Layer 1 removes stage files but PRESERVES \EFI\BC250\tpm\state-a.bin!
            var rev = EfiStage.RevertLayer1Files(fakeEsp, false);
            Check(rev.Ok && !File.Exists(Path.Combine(fakeEsp, @"EFI\BC250\bc250-stage.efi")) && File.Exists(stateA), "efi-stage: Layer 1 revert preserves \\EFI\\BC250\\tpm");

            // Separate TPM removal refuses without explicit confirmation, succeeds with it.
            Check(!EfiStage.RemoveTpmState(fakeEsp, false, false).Ok && File.Exists(stateA), "efi-stage: TPM state removal refused without explicit confirm");
            Check(EfiStage.RemoveTpmState(fakeEsp, true, false).Ok && !Directory.Exists(tpmDir), "efi-stage: TPM state removal succeeds with explicit confirm");

            // Re-stage for Layer 2 tests.
            Check(EfiStage.ApplyLayer1Files(fakeEsp, payload, new EfiStageOptions(), "gpt-nvme", false, false, null, "", null, null, false).Ok, "efi-stage: re-staged for Layer 2");

            // 7. Layer 2 boot entry tests (consent, MBR refusal, SB db trust check, one-time -> promote, repair, remove).
            string fakeBcdEnum =
                "Firmware Boot Manager\n---------------------\n" +
                "identifier              {fwbootmgr}\n" +
                "displayorder            {bootmgr}\n" +
                "                        {11111111-1111-1111-1111-111111111111}\n\n" +
                "Windows Boot Manager\n--------------------\n" +
                "identifier              {bootmgr}\n" +
                "path                    \\EFI\\Microsoft\\Boot\\bootmgfw.efi\n" +
                "description             Windows Boot Manager\n";
            var bcdCalls = new List<string>();
            string createdGuid = "{aaaaaaaa-1111-2222-3333-444444444444}";
            var bcdFake = new DelegateBcdRunner(a =>
            {
                bcdCalls.Add(a);
                if (a == "/enum firmware") return new EfiBcdRun { ExitCode = 0, Output = fakeBcdEnum };
                if (a.StartsWith("/copy {bootmgr}", StringComparison.Ordinal))
                    return new EfiBcdRun { ExitCode = 0, Output = "The entry was successfully copied to " + createdGuid + "." };
                return new EfiBcdRun { ExitCode = 0, Output = "The operation completed successfully." };
            });

            var fwSbOn = new FirmwareSecureBootReading { Kind = FirmwareSecureBootKind.P6UserModeProjectPk, SecureBootOn = true, DbTrustsStageCert = true };
            var sigBad = new DelegateSignatureVerifier((f, fw) => new StageSignatureCheck { Signed = false, TrustedByDb = false, Detail = "unsigned" });
            var sigGood = new DelegateSignatureVerifier((f, fw) => new StageSignatureCheck { Signed = true, TrustedByDb = true, Detail = "trusted" });

            Check(!EfiStage.EnableBootEntryOneTime(fakeEsp, "gpt-nvme", null, fwSbOn, sigGood, bcdFake, null, "", false, false).Ok, "efi-stage: Layer 2 refused without consent");
            Check(!EfiStage.EnableBootEntryOneTime(fakeEsp, "mbr-usb", null, fwSbOn, sigGood, bcdFake, null, "", true, false).Ok, "efi-stage: Layer 2 refused on MBR USB (no NVRAM write)");
            Check(!EfiStage.EnableBootEntryOneTime(fakeEsp, "gpt-nvme", null, fwSbOn, sigBad, bcdFake, null, "", true, false).Ok, "efi-stage: Layer 2 refused when SB on and stage untrusted");

            bcdCalls.Clear();
            var l2 = EfiStage.EnableBootEntryOneTime(fakeEsp, "gpt-nvme", new EfiStageOptions(), fwSbOn, sigGood, bcdFake, null, "", true, false);
            Check(l2.Ok && l2.StageGuid == createdGuid, "efi-stage: Layer 2 creates one-time boot entry");
            Check(bcdCalls.Any(c => c.StartsWith("/set " + createdGuid + " path \\EFI\\BC250\\bc250-stage.efi", StringComparison.Ordinal)), "efi-stage: Layer 2 sets stage path on copy");
            Check(bcdCalls.Any(c => c == "/set {fwbootmgr} bootsequence " + createdGuid), "efi-stage: Layer 2 uses one-time bootsequence");
            Check(!bcdCalls.Any(c => c.Contains("{bootmgr} path")), "efi-stage: Layer 2 never modifies {bootmgr} path");

            // Promote to permanent requires confirmed TPM witness.
            fakeBcdEnum += "\nFirmware Application (101fffff)\n-------------------------------\n" +
                "identifier              " + createdGuid + "\n" +
                "path                    \\EFI\\BC250\\bc250-stage.efi\n" +
                "description             BC-250 EFI Stage\n";
            var unconfirmed = new TpmWitnessReading { Available = true, Version = 3, Attached = true, Handoff = TpmHandoffState.None };
            Check(!EfiStage.PromoteBootEntryPermanent("gpt-nvme", unconfirmed, bcdFake, false).Ok, "efi-stage: promote refused without TPM TAKEN witness");
            bcdCalls.Clear();
            var promo = EfiStage.PromoteBootEntryPermanent("gpt-nvme", witnessOk, bcdFake, false);
            Check(promo.Ok && bcdCalls.Contains("/set {fwbootmgr} displayorder " + createdGuid + " /addfirst"), "efi-stage: promote sets displayorder /addfirst after confirmed witness");

            // Remove boot entry deletes stage GUID only.
            bcdCalls.Clear();
            var rem = EfiStage.RemoveBootEntry("gpt-nvme", bcdFake, false);
            Check(rem.Ok && bcdCalls.Contains("/delete " + createdGuid + " /f"), "efi-stage: remove deletes stage entry");
        }
        finally { try { Directory.Delete(tmp, true); } catch { } }

        // 8. Layer 3 firmware inspection & key enrollment order (db -> KEK -> PK).
        var stageCert = Encoding.ASCII.GetBytes("STAGE-CERT-DER");
        var pkBytes = Encoding.ASCII.GetBytes("PROJECT-PK-ESL");
        string pkHash = EfiStage.Sha256Bytes(pkBytes);
        var stockProv = new DelegateFirmwareVariableProvider((n, g) => new FirmwareVariableResult { Bytes = null, Win32Error = 203 });
        var fwStock = EfiStage.InspectFirmware(stockProv, pkHash, null, null, stageCert);
        Equal(FirmwareSecureBootKind.StockNoSecureBoot, fwStock.Kind, "efi-stage: SetupMode 203 classifies stock firmware");
        Check(!EfiStage.PlanKeyEnrollment(fwStock, true, "off", "").Allowed, "efi-stage: Layer 3 not available on stock firmware");

        var setupProv = new DelegateFirmwareVariableProvider((n, g) =>
        {
            if (n == "SetupMode") return new FirmwareVariableResult { Bytes = new byte[] { 1 } };
            if (n == "SecureBoot") return new FirmwareVariableResult { Bytes = new byte[] { 0 } };
            return new FirmwareVariableResult { Bytes = null, Win32Error = 203 };
        });
        var fwSetup = EfiStage.InspectFirmware(setupProv, pkHash, null, null, stageCert);
        Equal(FirmwareSecureBootKind.P6SetupMode, fwSetup.Kind, "efi-stage: SetupMode=1 classifies P6 Setup Mode");
        var writeSeq = new List<string>();
        var writer = new DelegateKeyWriter((name, data) => { writeSeq.Add(name); return ""; });
        var blobs = new Dictionary<string, byte[]> { { "db", new byte[] { 1 } }, { "KEK", new byte[] { 2 } }, { "PK", new byte[] { 3 } } };
        var l3 = EfiStage.ApplyKeyEnrollment(fwSetup, true, blobs, writer, null, "", false);
        Check(l3.Ok && writeSeq.SequenceEqual(new[] { "db", "KEK", "PK" }), "efi-stage: Layer 3 writes db -> KEK -> PK in strict order");

        var otherPkProv = new DelegateFirmwareVariableProvider((n, g) =>
        {
            if (n == "SetupMode") return new FirmwareVariableResult { Bytes = new byte[] { 0 } };
            if (n == "SecureBoot") return new FirmwareVariableResult { Bytes = new byte[] { 1 } };
            if (n == "PK") return new FirmwareVariableResult { Bytes = Encoding.ASCII.GetBytes("OTHER-PK") };
            return new FirmwareVariableResult { Bytes = null, Win32Error = 203 };
        });
        var fwOther = EfiStage.InspectFirmware(otherPkProv, pkHash, null, null, stageCert);
        Equal(FirmwareSecureBootKind.P6UserModeOtherPk, fwOther.Kind, "efi-stage: non-project PK classified as P6UserModeOtherPk");
        Check(!EfiStage.PlanKeyEnrollment(fwOther, true, "off", "").Allowed, "efi-stage: non-project PK enrollment refused");

        // 9. Multi-disk ESP selection (booted OS disk default, explicit targetDisk, promoted boot entry, cross-disk device).
        var osNvme = new EspCandidate
        {
            VolumeRoot = @"\\?\Volume{os-nvme}\",
            Identity = gptId,
            DiskNumber = 0,
            FriendlyName = "NVMe SSD 500GB",
            DiskSizeBytes = 500UL * 1024UL * 1024UL * 1024UL,
            IsOsBootDisk = true,
            PartitionStyle = "GPT",
            PartitionTypeGuid = EfiStageConstants.GptEspPartitionTypeGuid,
            FileSystem = "FAT32",
            BusType = "NVMe",
            IsSystem = true,
            IsBoot = true,
            HasWindowsBootManager = true
        };
        var extraUsb = new EspCandidate
        {
            VolumeRoot = @"\\?\Volume{extra-usb}\",
            Identity = EfiVolumeIdentity.FromGpt(new Guid("22222222-3333-4444-5555-666666666666")),
            DiskNumber = 2,
            FriendlyName = "USB Stick 64GB",
            DiskSizeBytes = 64UL * 1024UL * 1024UL * 1024UL,
            IsOsBootDisk = false,
            PartitionStyle = "GPT",
            PartitionTypeGuid = EfiStageConstants.GptEspPartitionTypeGuid,
            FileSystem = "FAT32",
            BusType = "USB",
            IsSystem = false,
            IsBoot = false,
            HasWindowsBootManager = true
        };
        var selDefaultOs = EfiStage.SelectTargetEsp(new[] { extraUsb, osNvme }, null, -1);
        Check(selDefaultOs.Ok && selDefaultOs.Selected.DiskNumber == 0 && selDefaultOs.Candidates.Count == 2 && selDefaultOs.Candidates[0].IsOsBootDisk,
            "efi-stage: multi-disk defaults to booted OS disk and lists OS disk first");
        var selExplicit = EfiStage.SelectTargetEsp(new[] { extraUsb, osNvme }, null, 2);
        Check(selExplicit.Ok && selExplicit.SelectedByUser && selExplicit.Selected.DiskNumber == 2 && selExplicit.MediaRoute == "gpt-usb",
            "efi-stage: explicit targetDisk selects user-chosen secondary disk");
        var selMissing = EfiStage.SelectTargetEsp(new[] { extraUsb, osNvme }, null, 9);
        Check(!selMissing.Ok && selMissing.Candidates.Count == 2, "efi-stage: nonexistent targetDisk is refused");
        var snapMulti = EfiStageControl.BuildSnapshot(selDefaultOs, null, fwStock, null, null);
        Check(snapMulti.Disks.Count == 2 && snapMulti.SelectedDiskNumber == 0 && snapMulti.Disks[0].IsOsBootDisk,
            "efi-stage: snapshot exposes multi-disk list and selected OS disk");

        // 10. Control App CLI parsing + PlainWords G-NOINT check on all new efi.* UI strings.
        EfiStageCliRequest req; string cliErr;
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "status", "--dry-run" }, out req, out cliErr) && req.Verb == "status" && req.DryRun, "efi-stage: CLI parses status --dry-run");
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "status", "--disk", "2" }, out req, out cliErr) && req.TargetDisk == 2, "efi-stage: CLI parses --disk");
        Check(!EfiStageControl.TryParseCli(new[] { "--efi-stage", "status", "--disk", "-1" }, out req, out cliErr) && cliErr != null, "efi-stage: CLI rejects negative --disk");
        Check(EfiStageControl.HasActionTarget(snapMulti, -1) && EfiStageControl.HasActionTarget(snapMulti, 0) &&
              !EfiStageControl.HasActionTarget(snapMulti, 2) && !EfiStageControl.HasActionTarget(null, -1) &&
              !EfiStageControl.HasActionTarget(EfiStageControl.BuildSnapshot(selMissing, null, fwStock, null, null), 9),
              "efi-stage: only act on a resolved disk matching the selection");
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "repair-files", "--expect-esp", "0", snapMulti.EspIdentity }, out req, out cliErr) &&
              !req.TargetDisk.HasValue && EfiStageControl.MatchesExpectedEsp(req, osNvme) &&
              !EfiStageControl.MatchesExpectedEsp(req, extraUsb) && !EfiStageControl.MatchesExpectedEsp(req, null) &&
              !EfiStageControl.MatchesExpectedEsp(req, new EspCandidate { DiskNumber = 0, Identity = extraUsb.Identity }) &&
              !EfiStageControl.MatchesExpectedEsp(req, new EspCandidate { DiskNumber = 2, Identity = osNvme.Identity }),
              "efi-stage: reject a changed default, replaced disk or renumbered partition after elevation");
        Check(!EfiStageControl.TryParseCli(new[] { "--efi-stage", "repair-files", "--expect-esp", "0" }, out req, out cliErr),
              "efi-stage: reject an incomplete partition expectation");
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "configure", "--unlock", "0", "--tpm", "1", "--sb-windows", "off" }, out req, out cliErr) &&
              req.CoreUnlock == false && req.PreOsTpm == true && req.SbWindows == "off", "efi-stage: CLI parses configure toggles");
        Check(!EfiStageControl.TryParseCli(new[] { "--efi-stage", "bogus" }, out req, out cliErr) && cliErr != null, "efi-stage: CLI rejects unknown verb");

        var efiUiTexts = Strings.Tables["en"].Entries.Where(kv => kv.Key.StartsWith("efi.", StringComparison.Ordinal)).Select(kv => kv.Value.Text).ToList();
        Check(efiUiTexts.Count >= 49, "efi-stage: localized efi.* strings loaded (" + efiUiTexts.Count + ")");
        var noInt = PlainWords.Findings(efiUiTexts).ToList();
        Equal(0, noInt.Count, "efi-stage: all efi.* UI strings pass PlainWords G-NOINT (" + string.Join("; ", noInt) + ")");

        // 11. Read-only TPM 2.0 / pre-OS handoff diagnostics (TpmDiagnostics.cs).
        string stateHeader = File.ReadAllText(Path.Combine(repo, @"driver\tpm\statefile.h"));
        Check(stateHeader.Contains("TPM_STATEFILE_MAGIC\t\t0x53544342u"), "tpm-diag: BCTS magic matches driver/tpm/statefile.h");
        Check(stateHeader.Contains("TPM_STATEFILE_HEADER_BYTES\t48u"), "tpm-diag: BCTS header size matches statefile.h");
        Check(stateHeader.Contains("TPM_STATEFILE_TAG_BYTES\t\t16u"), "tpm-diag: BCTS tag size matches statefile.h");

        Func<ulong, uint, byte[]> makeBcts = (seq, blobLen) =>
        {
            var h = new byte[48];
            BitConverter.GetBytes(TpmDiagnostics.StatefileMagic).CopyTo(h, 0);
            BitConverter.GetBytes(TpmDiagnostics.StatefileVersion).CopyTo(h, 4);
            BitConverter.GetBytes(TpmDiagnostics.StatefileHeaderBytes).CopyTo(h, 6);
            BitConverter.GetBytes(seq).CopyTo(h, 8);
            BitConverter.GetBytes(blobLen).CopyTo(h, 16);
            return h;
        };

        var slotA = TpmDiagnostics.ParseStateHeader(makeBcts(4UL, 32000u), 48L + 32000L + 16L);
        var slotB = TpmDiagnostics.ParseStateHeader(makeBcts(7UL, 32000u), 48L + 32000L + 16L);
        Check(slotA.Present && slotA.Valid && slotA.Sequence == 4UL && slotA.BlobBytes == 32000u, "tpm-diag: parses valid BCTS slot A header");
        Check(slotB.Present && slotB.Valid && slotB.Sequence == 7UL, "tpm-diag: parses valid BCTS slot B header");
        Check(!TpmDiagnostics.ParseStateHeader(makeBcts(0UL, 32000u), 48L + 32000L + 16L).Valid, "tpm-diag: rejects zero sequence");
        Check(!TpmDiagnostics.ParseStateHeader(makeBcts(4UL, 32000u), 48L + 32000L + 15L).Valid, "tpm-diag: rejects truncated file length");
        var badMagic = makeBcts(4UL, 32000u); badMagic[0] ^= 1;
        Check(!TpmDiagnostics.ParseStateHeader(badMagic, 48L + 32000L + 16L).Valid, "tpm-diag: rejects bad BCTS magic");
        Check(!TpmDiagnostics.ParseStateHeader(null, 0).Present, "tpm-diag: absent slot reported as not present");

        // Stage log parser isolates the last boot section only.
        string multiBootLog =
            "bc250-stage: BC-250 stage, version 4\n" +
            "bc250-stage: tpm: Startup(STATE) succeeded: resumed saved TPM state\n" +
            "bc250-stage: secure-boot: PCR 7 authority measured (1024 bytes, EV_EFI_VARIABLE_AUTHORITY)\n" +
            "bc250-stage: BC-250 stage, version 4\n" +
            "bc250-stage: tpm: Startup(CLEAR) after Startup(STATE) rc 0x184\n" +
            "bc250-stage: tpm: TCG2 protocol installed: the stored TPM\n";
        var logLatest = TpmDiagnostics.ParseStageLog(multiBootLog);
        Check(logLatest.HasBootRecord && logLatest.StartupMode == "clear" && !logLatest.Pcr7AuthorityMeasured,
            "tpm-diag: log parser inspects only the last boot section");

        string enforceLog =
            "bc250-stage: BC-250 stage, version 4\n" +
            "bc250-stage: tpm: Startup(STATE) succeeded: resumed saved TPM state\n" +
            "bc250-stage: secure-boot: PCR 7 authority measured (1152 bytes, EV_EFI_VARIABLE_AUTHORITY)\n";
        var logS4 = TpmDiagnostics.ParseStageLog(enforceLog);
        Check(logS4.StartupMode == "state" && logS4.Pcr7AuthorityMeasured, "tpm-diag: log parser detects S4 Startup(STATE) and PCR 7 authority");

        // Summary selection: B(7) beats A(4), tie prefers A, damaged A falls back to B, both invalid -> invalid, both absent -> none.
        var filesEnforce = new EfiStageFileState { RecordedOptions = new EfiStageOptions { SbMode = "enforce", SbWindows = "0" } };
        var diagB = TpmDiagnostics.Build(witnessOk, filesEnforce, slotA, slotB, enforceLog);
        Equal("confirmed", diagB.HandoffKind, "tpm-diag: confirmed handoff mapped");
        Equal("B", diagB.ActiveSlot, "tpm-diag: higher sequence slot B chosen");
        Equal(7UL, diagB.ActiveSequence, "tpm-diag: active sequence is 7");
        Equal("state", diagB.StartupMode, "tpm-diag: S4 startup mode captured");
        Equal("measured", diagB.Pcr7AuthorityKind, "tpm-diag: PCR 7 authority measured captured");
        Check(TpmDiagnostics.FormatTechnical(diagB).Contains("slot=B, seq=7") && TpmDiagnostics.FormatTechnical(diagB).Contains("pcr7-authority=measured"),
            "tpm-diag: technical format includes slot, sequence and PCR 7 authority");

        var slotA7 = TpmDiagnostics.ParseStateHeader(makeBcts(7UL, 32000u), 48L + 32000L + 16L);
        Equal("A", TpmDiagnostics.Build(witnessOk, filesEnforce, slotA7, slotB, null).ActiveSlot, "tpm-diag: equal sequence tie picks slot A");
        Equal("enforce-configured", TpmDiagnostics.Build(witnessOk, filesEnforce, slotA7, slotB, null).Pcr7AuthorityKind, "tpm-diag: enforce without log shows enforce-configured");

        var slotBad = TpmDiagnostics.ParseStateHeader(badMagic, 48L + 32000L + 16L);
        Equal("B", TpmDiagnostics.Build(witnessOk, filesEnforce, slotBad, slotB, null).ActiveSlot, "tpm-diag: damaged A falls back to valid B");
        Equal("invalid", TpmDiagnostics.Build(witnessOk, filesEnforce, slotBad, slotBad, null).ActiveSlot, "tpm-diag: both slots invalid reported as invalid");
        var slotAbsent = TpmDiagnostics.ParseStateHeader(null, 0);
        Equal("none", TpmDiagnostics.Build(witnessOk, filesEnforce, slotAbsent, slotAbsent, null).ActiveSlot, "tpm-diag: both slots absent reported as none");

        var filesAudit = new EfiStageFileState { RecordedOptions = new EfiStageOptions { SbMode = "audit", SbWindows = "0" } };
        Equal("audit", TpmDiagnostics.Build(witnessOk, filesAudit, slotAbsent, slotAbsent, null).Pcr7AuthorityKind, "tpm-diag: audit mode mapped");
        var filesOff = new EfiStageFileState { RecordedOptions = new EfiStageOptions { SbMode = "enforce", SbWindows = "off" } };
        Equal("off", TpmDiagnostics.Build(witnessOk, filesOff, slotAbsent, slotAbsent, null).Pcr7AuthorityKind, "tpm-diag: sb.windows=off mapped as off");

        var wReady = new TpmWitnessReading { Available = true, Handoff = TpmHandoffState.Ready };
        var wBad = new TpmWitnessReading { Available = true, Handoff = TpmHandoffState.Bad };
        var wAdmin = new TpmWitnessReading { Available = false, Win32Error = 5 };
        Equal("ready", TpmDiagnostics.Build(wReady, null, null, null, null).HandoffKind, "tpm-diag: ready handoff mapped");
        Equal("bad", TpmDiagnostics.Build(wBad, null, null, null, null).HandoffKind, "tpm-diag: bad handoff mapped");
        Equal("needs-admin", TpmDiagnostics.Build(wAdmin, null, null, null, null).HandoffKind, "tpm-diag: admin-required handoff mapped");

        // All 6 languages format slot/sequence cleanly without missing keys or placeholders.
        string savedLang = Strings.Language;
        try
        {
            foreach (var lang in Strings.Languages)
            {
                Strings.Language = lang;
                string slotText = TpmDiagnostics.StateSlotText(diagB);
                string authText = TpmDiagnostics.AuthorityText(diagB);
                string handoffText = TpmDiagnostics.HandoffText(diagB);
                Check(slotText.Contains("B") && slotText.Contains("7") && !slotText.StartsWith("[", StringComparison.Ordinal),
                    "tpm-diag: " + lang + " formats active slot and sequence (" + slotText + ")");
                Check(!authText.StartsWith("[", StringComparison.Ordinal) && !handoffText.StartsWith("[", StringComparison.Ordinal),
                    "tpm-diag: " + lang + " resolves authority and handoff text");
            }
        }
        finally { Strings.Language = savedLang; }

        // 12. Control App CLI action dispatch & payload loading (EfiStageControl.LoadPayloadFromDirectory + ExecuteAction).
        string actTmp = NewTempDir("efi-stage-act-ut-");
        string actEsp = Path.Combine(actTmp, "esp");
        string actSrc = Path.Combine(actTmp, "src");
        string actDupSrc = Path.Combine(actTmp, "src-dup");
        Directory.CreateDirectory(actEsp);
        Directory.CreateDirectory(actSrc);
        Directory.CreateDirectory(actDupSrc);
        try
        {
            string cipGuidName = "{11223344-5566-7788-99AA-BBCCDDEEFF00}.cip";
            string cipGuidName2 = "{AABBCCDD-1122-3344-5566-778899001122}.cip";
            File.WriteAllBytes(Path.Combine(actSrc, "bc250-stage.efi"), Encoding.ASCII.GetBytes("MZ-CTRL-STAGE"));
            File.WriteAllBytes(Path.Combine(actSrc, "pk.esl"), Encoding.ASCII.GetBytes("PK-ESL"));
            File.WriteAllBytes(Path.Combine(actSrc, "kek.esl"), Encoding.ASCII.GetBytes("KEK-ESL"));
            File.WriteAllBytes(Path.Combine(actSrc, "db.esl"), Encoding.ASCII.GetBytes("DB-ESL"));
            File.WriteAllBytes(Path.Combine(actSrc, "dbx.esl"), Encoding.ASCII.GetBytes("DBX-ESL"));
            File.WriteAllBytes(Path.Combine(actSrc, cipGuidName), Encoding.ASCII.GetBytes("SIGNED-CKS-POLICY"));
            File.WriteAllBytes(Path.Combine(actSrc, "{not-a-guid}.cip"), Encoding.ASCII.GetBytes("IGNORE-INVALID"));
            // A kit of the Control App carries the additional terms of the loader, as every kit does.
            File.Copy(Path.Combine(repo, EfiStageConstants.TermsFileName),
                Path.Combine(actSrc, EfiStageConstants.TermsFileName), true);

            var loadedPayload = EfiStageControl.LoadPayloadFromDirectory(actSrc, "0.7.216.116-tester.39v4");
            Check(loadedPayload != null &&
                  !string.IsNullOrEmpty(loadedPayload.PkEslPath) &&
                  !string.IsNullOrEmpty(loadedPayload.KekEslPath) &&
                  !string.IsNullOrEmpty(loadedPayload.DbEslPath) &&
                  !string.IsNullOrEmpty(loadedPayload.DbxEslPath) &&
                  loadedPayload.CksPolicyFileName == cipGuidName &&
                  !string.IsNullOrEmpty(loadedPayload.CksPolicyPath),
                "efi-stage: LoadPayloadFromDirectory loads pk/kek/db/dbx and single valid {GUID}.cip");

            // Multiple valid .cip files in one directory are refused (ambiguous -> CksPolicyPath remains null).
            File.WriteAllBytes(Path.Combine(actDupSrc, "bc250-stage.efi"), Encoding.ASCII.GetBytes("MZ-CTRL-STAGE"));
            File.WriteAllBytes(Path.Combine(actDupSrc, cipGuidName), Encoding.ASCII.GetBytes("CIP-1"));
            File.WriteAllBytes(Path.Combine(actDupSrc, cipGuidName2), Encoding.ASCII.GetBytes("CIP-2"));
            var dupPayload = EfiStageControl.LoadPayloadFromDirectory(actDupSrc, "0.7.216.116-tester.39v4");
            Check(dupPayload != null && string.IsNullOrEmpty(dupPayload.CksPolicyPath),
                "efi-stage: LoadPayloadFromDirectory leaves CksPolicyPath null when multiple valid .cip files exist");

            var actBcdCalls = new List<string>();
            string actBcdEnum =
                "Firmware Boot Manager\n---------------------\n" +
                "identifier              {fwbootmgr}\n" +
                "displayorder            {bootmgr}\n\n" +
                "Windows Boot Manager\n--------------------\n" +
                "identifier              {bootmgr}\n" +
                "path                    \\EFI\\Microsoft\\Boot\\bootmgfw.efi\n" +
                "description             Windows Boot Manager\n";
            string actCreatedGuid = "{bbbbbbbb-1111-2222-3333-444444444444}";
            var actBcd = new DelegateBcdRunner(a =>
            {
                actBcdCalls.Add(a);
                if (a == "/enum firmware") return new EfiBcdRun { ExitCode = 0, Output = actBcdEnum };
                if (a.StartsWith("/copy {bootmgr}", StringComparison.Ordinal))
                    return new EfiBcdRun { ExitCode = 0, Output = "The entry was successfully copied to " + actCreatedGuid + "." };
                return new EfiBcdRun { ExitCode = 0, Output = "The operation completed successfully." };
            });
            var actEspRes = new EspResolution
            {
                Ok = true,
                MediaRoute = "gpt-usb",
                Selected = new EspCandidate { VolumeRoot = actEsp, DiskNumber = 1, IsOsBootDisk = false }
            };
            var actOpts = new EfiStageOptions { SbMode = "enforce", SbWindows = "1" };
            var actFw = new FirmwareSecureBootReading { Kind = FirmwareSecureBootKind.StockNoSecureBoot, SecureBootOn = false };
            var actSig = new DelegateSignatureVerifier((f, fw) => new StageSignatureCheck { Signed = true, TrustedByDb = true, Detail = "ok" });

            // repair-files dry-run writes nothing, including .cip.
            EfiStageCliRequest repDryReq; string actParseErr;
            Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "repair-files", "--source", actSrc, "--dry-run" }, out repDryReq, out actParseErr),
                "efi-stage: CLI parses repair-files --dry-run");
            var repDryRes = EfiStageControl.ExecuteAction(repDryReq, actEspRes, actOpts, actFw, null, actSig, actBcd, null,
                d => EfiStageControl.LoadPayloadFromDirectory(d, "0.7.216.116-tester.39v4"));
            string stagedCip = Path.Combine(actEsp, @"EFI\Microsoft\Boot\CiPolicies\Active", cipGuidName);
            Check(repDryRes.Ok && repDryRes.DryRun && !repDryRes.Mutated && !File.Exists(stagedCip) &&
                  repDryRes.Steps.Any(s => s.Contains(cipGuidName)),
                "efi-stage: repair-files --dry-run plans CKS .cip without writing files");

            // repair-files real run stages pk.esl, kek.esl, db.esl, dbx.esl AND CKS .cip.
            EfiStageCliRequest repReq;
            Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "repair-files", "--source", actSrc }, out repReq, out actParseErr),
                "efi-stage: CLI parses repair-files");
            var repRes = EfiStageControl.ExecuteAction(repReq, actEspRes, actOpts, actFw, null, actSig, actBcd, null,
                d => EfiStageControl.LoadPayloadFromDirectory(d, "0.7.216.116-tester.39v4"));
            Check(repRes.Ok && repRes.Mutated &&
                  File.Exists(Path.Combine(actEsp, @"EFI\BC250\pk.esl")) &&
                  File.Exists(Path.Combine(actEsp, @"EFI\BC250\kek.esl")) &&
                  File.Exists(stagedCip),
                "efi-stage: repair-files stages pk.esl, kek.esl, and CKS .cip policy");

            // update-files also re-applies CKS .cip when missing on ESP.
            File.Delete(stagedCip);
            EfiStageCliRequest updReq;
            Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "update-files", "--source", actSrc }, out updReq, out actParseErr),
                "efi-stage: CLI parses update-files");
            var updRes = EfiStageControl.ExecuteAction(updReq, actEspRes, actOpts, actFw, null, actSig, actBcd, null,
                d => EfiStageControl.LoadPayloadFromDirectory(d, "0.7.216.116-tester.39v4"));
            Check(updRes.Ok && File.Exists(stagedCip), "efi-stage: update-files stages CKS .cip policy");

            // An unreadable reading of the firmware entries does not show that no entry starts the stage: the update
            // of the stage on the ESP suspends BitLocker first, as for an active entry (PCR 0).
            int unreadSuspends = 0;
            var unreadBl = new DelegateBitLockerSuspender(() => "on", n => { unreadSuspends++; return ""; });
            var unreadBcd = new DelegateBcdRunner(a => new EfiBcdRun { ExitCode = 1, Output = "" });
            var unreadRes = EfiStageControl.ExecuteAction(updReq, actEspRes, actOpts, actFw, null, actSig, unreadBcd, unreadBl,
                d => EfiStageControl.LoadPayloadFromDirectory(d, "0.7.216.116-tester.39v4"));
            Check(unreadRes.Ok && unreadSuspends == 1 && unreadRes.Steps.Contains("suspend BitLocker for 1 restart before updating bc250-stage.efi (PCR 0)"),
                "efi-stage: update-files with an unreadable boot entry reading suspends BitLocker before the stage update (" + unreadSuspends + " suspends)");

            // Secure Boot on and an entry that can start the stage: an untrusted new stage is refused before BitLocker
            // is suspended and before the stage on the ESP changes.
            string ctrlEspStage = Path.Combine(actEsp, @"EFI\BC250\bc250-stage.efi");
            byte[] ctrlStagedBytes = File.ReadAllBytes(ctrlEspStage);
            File.WriteAllBytes(ctrlEspStage, Encoding.ASCII.GetBytes("MZ-CTRL-OLD"));
            int sbSuspends = 0;
            var sbBl = new DelegateBitLockerSuspender(() => "on", n => { sbSuspends++; return ""; });
            var sbOnFw = new FirmwareSecureBootReading { SecureBootOn = true };
            var unsignedSig = new DelegateSignatureVerifier((f, fw) => new StageSignatureCheck { Signed = false, TrustedByDb = false, Detail = "unsigned" });
            var sbRes = EfiStageControl.ExecuteAction(updReq, actEspRes, actOpts, sbOnFw, null, unsignedSig, unreadBcd, sbBl,
                d => EfiStageControl.LoadPayloadFromDirectory(d, "0.7.216.116-tester.39v4"));
            Check(!sbRes.Ok && !sbRes.Mutated && sbSuspends == 0 && File.ReadAllText(ctrlEspStage) == "MZ-CTRL-OLD" &&
                  sbRes.Refusal != null && sbRes.Refusal.Contains("the stage that a boot entry starts is kept"),
                "efi-stage: update-files with Secure Boot on refuses an untrusted new stage before BitLocker and the ESP change (" + sbRes.Refusal + ")");
            File.WriteAllBytes(ctrlEspStage, ctrlStagedBytes);   // the staged file again, for the boot entry cases below

            // CRITICAL #2: --efi-stage enable-boot --dry-run MUST pass dryRun=true and promoteDisplayOrder=false (zero mutating BCD calls).
            actBcdCalls.Clear();
            EfiStageCliRequest enDryReq;
            Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "enable-boot", "--consent", "--dry-run" }, out enDryReq, out actParseErr),
                "efi-stage: CLI parses enable-boot --consent --dry-run");
            var enDryRes = EfiStageControl.ExecuteAction(enDryReq, actEspRes, actOpts, actFw, null, actSig, actBcd, null, null);
            Check(enDryRes.Ok && enDryRes.DryRun && !enDryRes.Mutated &&
                  enDryRes.Action == "layer2-enable-onetime" &&
                  actBcdCalls.Count == 1 && actBcdCalls[0] == "/enum firmware" &&
                  enDryRes.Commands.Any(c => c.Contains("bootsequence")) &&
                  !enDryRes.Commands.Any(c => c.Contains("displayorder")),
                "efi-stage: enable-boot --dry-run passes dryRun=true, promoteDisplayOrder=false, and executes zero mutating BCD calls");

            // Multi-disk enable-boot on non-OS disk passes "partition=<vol>" and uses one-time bootsequence (promoteDisplayOrder=false).
            actBcdCalls.Clear();
            EfiStageCliRequest enRealReq;
            Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "enable-boot", "--consent" }, out enRealReq, out actParseErr),
                "efi-stage: CLI parses enable-boot --consent");
            var enRealRes = EfiStageControl.ExecuteAction(enRealReq, actEspRes, actOpts, actFw, null, actSig, actBcd, null, null);
            string expectedPartArg = "/set " + actCreatedGuid + " device partition=" + actEsp.TrimEnd('\\');
            Check(enRealRes.Ok && enRealRes.Mutated &&
                  enRealRes.Action == "layer2-enable-onetime" &&
                  actBcdCalls.Contains(expectedPartArg) &&
                  actBcdCalls.Contains("/set {fwbootmgr} bootsequence " + actCreatedGuid) &&
                  !actBcdCalls.Any(c => c.Contains("displayorder")),
                "efi-stage: enable-boot on secondary disk passes partition=<vol> and promoteDisplayOrder=false");
        }
        finally { try { Directory.Delete(actTmp, true); } catch { } }
    }
}
