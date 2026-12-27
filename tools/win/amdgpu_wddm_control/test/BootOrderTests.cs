// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for UEFI boot order model, locale-independent parser, validation,
// immutable reorder operations, mismatch/reminder diagnosis, Home status integration,
// and rollback snapshot round-trip (src/BootOrder.cs). Never touches real BCD or NVRAM.
using System;
using System.Collections.Generic;
using System.Linq;
using AmdgpuWddm;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void BootOrderTests()
    {
        const string nagiId = "{aaaaaaaa-1111-2222-3333-444444444444}";
        const string usbId = "{bbbbbbbb-1111-2222-3333-444444444444}";
        const string linuxId = "{cccccccc-1111-2222-3333-444444444444}";

        // 1. Parser tests: English bcdedit /enum {fwbootmgr} + /enum firmware.
        string enFw =
            "Firmware Boot Manager\r\n" +
            "---------------------\r\n" +
            "identifier              {fwbootmgr}\r\n" +
            "displayorder            {bootmgr}\r\n" +
            "                        " + nagiId.ToUpperInvariant() + "\r\n" +
            "                        " + usbId + "\r\n" +
            "bootsequence            " + nagiId + "\r\n" +
            "timeout                 0\r\n";

        string enAll =
            "Windows Boot Manager\r\n" +
            "--------------------\r\n" +
            "identifier              {bootmgr}\r\n" +
            "device                  partition=\\Device\\HarddiskVolume1\r\n" +
            "path                    \\EFI\\Microsoft\\Boot\\bootmgfw.efi\r\n" +
            "description             Windows Boot Manager\r\n\r\n" +
            "Firmware Application (101fffff)\r\n" +
            "-------------------------------\r\n" +
            "identifier              " + nagiId + "\r\n" +
            "path                    \\EFI\\BC250\\bc250-stage.efi\r\n" +
            "description             BC-250 EFI Stage\r\n\r\n" +
            "Firmware Application (101fffff)\r\n" +
            "-------------------------------\r\n" +
            "identifier              " + usbId + "\r\n" +
            "description             UEFI: SanDisk USB\r\n";

        var parsedEn = BootOrder.ParseBcdOutput(enFw, enAll, false);
        Check(parsedEn.Readable && parsedEn.Entries.Count == 3, "boot-order: English bcdedit parses 3 entries");
        Equal("{bootmgr}", parsedEn.Entries[0].Id, "boot-order: first entry is {bootmgr}");
        Check(parsedEn.Entries[0].IsWindowsBootManager && !parsedEn.Entries[0].IsNagiEfi && parsedEn.Entries[0].IsCurrent,
            "boot-order: Windows Boot Manager classified and marked current when not booted via Nagi");
        Equal(nagiId, parsedEn.Entries[1].Id, "boot-order: second entry GUID normalized lowercase");
        Check(parsedEn.Entries[1].IsNagiEfi && !parsedEn.Entries[1].IsWindowsBootManager && !parsedEn.Entries[1].IsCurrent,
            "boot-order: Nagi EFI entry classified");
        Equal("UEFI: SanDisk USB", parsedEn.Entries[2].Description, "boot-order: third entry description parsed");
        Equal(1, parsedEn.BootSequence.Count, "boot-order: bootsequence parsed");
        Equal(nagiId, parsedEn.BootSequence[0], "boot-order: bootsequence GUID parsed");

        var parsedEnNagiBoot = BootOrder.ParseBcdOutput(enFw, enAll, true);
        Check(!parsedEnNagiBoot.Entries[0].IsCurrent && parsedEnNagiBoot.Entries[1].IsCurrent,
            "boot-order: Nagi EFI marked current when bootedViaNagiEfi is true");

        // 2. Parser tests: Polish localized headers and localized field names.
        string plLocalized =
            "Menedzer rozruchu oprogramowania ukladowego\n" +
            "-------------------------------------------\n" +
            "identyfikator           {fwbootmgr}\n" +
            "kolejnosc               " + nagiId + "\n" +
            "                        {9dea862c-5cdd-4e70-acc1-f32b344d4795}\n\n" +
            "Aplikacja oprogramowania ukladowego (101fffff)\n" +
            "----------------------------------------------\n" +
            "identyfikator           " + nagiId + "\n" +
            "sciezka                 \\EFI\\BC250\\bc250-stage.efi\n" +
            "opis                    BC-250 EFI Stage\n\n" +
            "Menedzer rozruchu systemu Windows\n" +
            "---------------------------------\n" +
            "identyfikator           {bootmgr}\n" +
            "sciezka                 \\EFI\\Microsoft\\Boot\\bootmgfw.efi\n" +
            "opis                    Menedzer rozruchu systemu Windows\n";

        var parsedPl = BootOrder.ParseBcdOutput(plLocalized, null, true);
        Check(parsedPl.Readable && parsedPl.Entries.Count == 2, "boot-order: Polish localized output parses 2 entries");
        Check(parsedPl.Entries[0].IsNagiEfi && parsedPl.Entries[0].IsCurrent, "boot-order: Polish Nagi EFI first and current");
        Check(parsedPl.Entries[1].IsWindowsBootManager, "boot-order: Polish {9dea862c-...} matched to {bootmgr} entry");
        Equal("Menedzer rozruchu systemu Windows", parsedPl.Entries[1].Description, "boot-order: Polish description extracted");

        // 3. Parser tests: Japanese localized field names.
        string jaLocalized =
            "\u30d5\u30a1\u30fc\u30e0\u30a6\u30a7\u30a2 \u30d6\u30fc\u30c8 \u30de\u30cd\u30fc\u30b8\u30e3\u30fc\n" +
            "------------------------------\n" +
            "\u8b58\u5225\u5b50                  {fwbootmgr}\n" +
            "\u8868\u793a\u9806\u5e8f                {bootmgr}\n" +
            "                        " + nagiId + "\n\n" +
            "\u30d5\u30a1\u30fc\u30e0\u30a6\u30a7\u30a2 \u30a2\u30d7\u30ea\u30b1\u30fc\u30b7\u30e7\u30f3\n" +
            "------------------------------\n" +
            "\u8b58\u5225\u5b50                  " + nagiId + "\n" +
            "\u30d1\u30b9                    \\EFI\\BC250\\bc250-stage.efi\n" +
            "\u8aac\u660e                    BC-250 EFI Stage\n";

        var parsedJa = BootOrder.ParseBcdOutput(jaLocalized, null, false);
        Check(parsedJa.Readable && parsedJa.Entries.Count == 2 && parsedJa.Entries[1].IsNagiEfi,
            "boot-order: Japanese localized output parses cleanly");

        // 3b. Parser tests: multi-word localized key and non-matching header line before continuation.
        string multiWordLocalized =
            "Menedzer rozruchu oprogramowania\n" +
            "--------------------------------\n" +
            "identyfikator           {fwbootmgr}\n" +
            "kolejnosc wyswietlania  " + nagiId + "\n" +
            "                        {bootmgr}\n" +
            "Unmatched single-space line\n" +
            "                        " + usbId + "\n\n" +
            "Wpis oprogramowania\n" +
            "-------------------\n" +
            "identyfikator           " + nagiId + "\n" +
            "sciezka pliku           \\EFI\\BC250\\bc250-stage.efi\n" +
            "opis                    BC-250 EFI Stage\n";

        var parsedMultiWord = BootOrder.ParseBcdOutput(multiWordLocalized, null, true);
        Check(parsedMultiWord.Readable && parsedMultiWord.Entries.Count == 2 &&
              parsedMultiWord.Entries[0].Id == nagiId && parsedMultiWord.Entries[1].Id == "{bootmgr}",
            "boot-order: multi-word localized key parses cleanly and non-matching line resets continuation");

        // Empty / corrupt input fails safely without throwing.
        Check(!BootOrder.ParseBcdOutput(null, null, false).Readable, "boot-order: null output rejected");
        Check(!BootOrder.ParseBcdOutput("", "   \r\n", false).Readable, "boot-order: empty output rejected");
        Check(!BootOrder.ParseBcdOutput("not a valid bcd dump\nrandom text", null, false).Readable, "boot-order: corrupt output rejected");

        // Entry with missing, GUID, or .efi path description uses G-NOINT-safe fallback and never leaks raw GUID/path.
        var noDescEntry = new BootOrderEntry { Id = usbId, Description = null };
        string fallbackName = BootOrder.EntryDisplayName(noDescEntry, 3);
        Check(!fallbackName.Contains("bbbbbbbb") && !PlainWords.Findings(new[] { fallbackName }).Any(),
            "boot-order: missing description uses G-NOINT-safe fallback (" + fallbackName + ")");
        var upperGuidDesc = new BootOrderEntry { Id = usbId, Description = usbId.ToUpperInvariant() };
        Check(!BootOrder.EntryDisplayName(upperGuidDesc, 3).Contains("BBBBBBBB"),
            "boot-order: uppercase GUID in description falls back safely");
        var efiPathDesc = new BootOrderEntry { Id = usbId, Description = @"\EFI\Boot\bootx64.efi" };
        Check(BootOrder.EntryDisplayName(efiPathDesc, 3).IndexOf(".efi", StringComparison.OrdinalIgnoreCase) < 0,
            "boot-order: .efi path in description falls back safely");

        // 4. Pure immutable reorder operations: MoveUp, MoveDown, PromoteNagiEfiFirst.
        var orig = parsedEn.Entries.ToList();
        var origIds = orig.Select(e => e.Id).ToArray();

        var movedUp = BootOrder.MoveUp(orig, 1);
        Check(movedUp.Select(e => e.Id).SequenceEqual(new[] { nagiId, "{bootmgr}", usbId }), "boot-order: MoveUp swaps index 1 and 0");
        Check(orig.Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveUp does not mutate input list");
        Check(BootOrder.MoveUp(orig, 0).Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveUp at index 0 is safe no-op");
        Check(BootOrder.MoveUp(orig, -1).Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveUp negative index is safe no-op");
        Check(BootOrder.MoveUp(orig, 99).Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveUp out-of-range is safe no-op");
        Equal(0, BootOrder.MoveUp(null, 0).Length, "boot-order: MoveUp null returns empty");

        var movedDown = BootOrder.MoveDown(orig, 0);
        Check(movedDown.Select(e => e.Id).SequenceEqual(new[] { nagiId, "{bootmgr}", usbId }), "boot-order: MoveDown swaps index 0 and 1");
        Check(orig.Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveDown does not mutate input list");
        Check(BootOrder.MoveDown(orig, 2).Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveDown at last index is safe no-op");
        Check(BootOrder.MoveDown(orig, -1).Select(e => e.Id).SequenceEqual(origIds), "boot-order: MoveDown negative index is safe no-op");
        Equal(0, BootOrder.MoveDown(null, 0).Length, "boot-order: MoveDown null returns empty");

        var threeWay = new[]
        {
            new BootOrderEntry { Id = "{bootmgr}", IsWindowsBootManager = true },
            new BootOrderEntry { Id = usbId },
            new BootOrderEntry { Id = nagiId, IsNagiEfi = true },
            new BootOrderEntry { Id = linuxId }
        };
        var promoted = BootOrder.PromoteNagiEfiFirst(threeWay);
        Check(promoted.Select(e => e.Id).SequenceEqual(new[] { nagiId, "{bootmgr}", usbId, linuxId }),
            "boot-order: PromoteNagiEfiFirst puts Nagi EFI at index 0 preserving relative order of others");
        Check(threeWay[0].Id == "{bootmgr}" && threeWay[2].Id == nagiId, "boot-order: PromoteNagiEfiFirst does not mutate input");
        Check(BootOrder.PromoteNagiEfiFirst(promoted).Select(e => e.Id).SequenceEqual(new[] { nagiId, "{bootmgr}", usbId, linuxId }),
            "boot-order: PromoteNagiEfiFirst when already first is no-op");
        var noNagi = new[] { new BootOrderEntry { Id = "{bootmgr}" }, new BootOrderEntry { Id = usbId } };
        Check(BootOrder.PromoteNagiEfiFirst(noNagi).Select(e => e.Id).SequenceEqual(new[] { "{bootmgr}", usbId }),
            "boot-order: PromoteNagiEfiFirst without Nagi entry is no-op");

        // A restore: the saved ids that still have an entry, then the entries that the saved order does not name.
        Func<IList<string>, string[]> restored = previous => BootOrder.Restored(threeWay, previous).Select(e => e.Id).ToArray();
        Check(restored(new[] { nagiId, "{bootmgr}" }).SequenceEqual(new[] { nagiId, "{bootmgr}", usbId, linuxId }),
            "boot-order: Restored puts the saved order first and keeps the order of the others");
        Check(restored(new[] { "{99999999-9999-9999-9999-999999999999}", linuxId.ToUpperInvariant(), linuxId, null }).SequenceEqual(new[] { linuxId, "{bootmgr}", usbId, nagiId }),
            "boot-order: Restored leaves out an id without an entry and places an entry one time");
        Check(restored(new[] { BootOrder.WindowsBootMgrGuid }).SequenceEqual(threeWay.Select(e => e.Id)),
            "boot-order: Restored knows the Windows boot manager by its GUID");
        Check(restored(null).SequenceEqual(threeWay.Select(e => e.Id)), "boot-order: Restored without a saved order is the live order");
        Equal(0, BootOrder.Restored(null, new[] { nagiId }).Count, "boot-order: Restored without entries is empty");

        Check(BootOrder.SameOrderIds(new[] { "{bootmgr}", nagiId }, new[] { BootOrder.WindowsBootMgrGuid.ToUpperInvariant(), nagiId.ToUpperInvariant() }),
            "boot-order: SameOrderIds equates {bootmgr} and canonical GUID");

        // 5. ValidateOrder positive and negative controls (strict GUID/{bootmgr}, injection refusal).
        string[] norm; string valErr;
        Check(BootOrder.ValidateOrder(new[] { nagiId.ToUpperInvariant(), "{BOOTMGR}", usbId }, out norm, out valErr) &&
              norm.SequenceEqual(new[] { nagiId, "{bootmgr}", usbId }),
            "boot-order: ValidateOrder accepts valid GUIDs and {bootmgr}");

        Check(!BootOrder.ValidateOrder(null, out norm, out valErr), "boot-order: ValidateOrder rejects null");
        Check(!BootOrder.ValidateOrder(new string[0], out norm, out valErr), "boot-order: ValidateOrder rejects empty list");
        Check(!BootOrder.ValidateOrder(new[] { "" }, out norm, out valErr), "boot-order: ValidateOrder rejects empty entry");
        Check(!BootOrder.ValidateOrder(new[] { "{bootmgr}", "{bootmgr}" }, out norm, out valErr), "boot-order: ValidateOrder rejects duplicate {bootmgr}");
        Check(!BootOrder.ValidateOrder(new[] { "{bootmgr}", BootOrder.WindowsBootMgrGuid }, out norm, out valErr),
            "boot-order: ValidateOrder rejects {bootmgr} + Windows Boot Manager GUID duplicate");
        Check(!BootOrder.ValidateOrder(new[] { "{fwbootmgr}" }, out norm, out valErr), "boot-order: ValidateOrder rejects {fwbootmgr}");
        Check(!BootOrder.ValidateOrder(new[] { BootOrder.FirmwareBootMgrGuid }, out norm, out valErr), "boot-order: ValidateOrder rejects fwbootmgr GUID");
        foreach (var bad in new[]
        {
            "{bootmgr} && calc.exe",
            nagiId + "; /delete {bootmgr}",
            "{bootmgr}\n/delete {bootmgr}",
            nagiId + "\n",
            "{bootmgr}\n",
            " {bootmgr}",
            "{bootmgr} ",
            "\"{bootmgr}\"",
            "{12345678-1234-1234-1234-1234567890ab",
            "12345678-1234-1234-1234-1234567890ab}",
            "{gggggggg-1111-2222-3333-444444444444}",
            "{default}",
            "{current}",
            "/delete {bootmgr}"
        })
        {
            Check(!BootOrder.ValidateOrder(new[] { bad }, out norm, out valErr), "boot-order: ValidateOrder rejects malformed/injection token: " + bad);
        }

        // CLI verb parsing for boot-order verbs.
        EfiStageCliRequest cliReq; string cliErr;
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "boot-order-read", "--out", "out.json" }, out cliReq, out cliErr) &&
              cliReq.Verb == "boot-order-read" && cliReq.OutFile == "out.json",
            "boot-order: CLI parses boot-order-read");
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "efi-boot-order", "--order", nagiId.ToUpperInvariant() + ",{BOOTMGR}", "--dry-run" }, out cliReq, out cliErr) &&
              cliReq.Verb == "efi-boot-order" && cliReq.DryRun && cliReq.BootOrderCsv == nagiId + ",{bootmgr}",
            "boot-order: CLI parses efi-boot-order --order");
        Check(!EfiStageControl.TryParseCli(new[] { "--efi-stage", "efi-boot-order", "--dry-run" }, out cliReq, out cliErr),
            "boot-order: CLI rejects efi-boot-order without --order");
        Check(!EfiStageControl.TryParseCli(new[] { "--efi-stage", "efi-boot-order", "--order", "{bootmgr} & whoami" }, out cliReq, out cliErr),
            "boot-order: CLI rejects injection in --order");
        Check(EfiStageControl.TryParseCli(new[] { "--efi-stage", "efi-boot-order-restore", "--dry-run" }, out cliReq, out cliErr) &&
              cliReq.Verb == "efi-boot-order-restore" && cliReq.DryRun,
            "boot-order: CLI parses efi-boot-order-restore");

        // 6. Reminder diagnosis & HomeStatus integration.
        var stagedNotBooted = new EfiStageSnapshot
        {
            ReadOk = true,
            StageInstalled = true,
            PreOsTpmEnabled = true,
            MediaRoute = "gpt-nvme",
            BootRoute = "needs-repair",
            TpmWitnessAvailable = true,
            TpmWitnessConfirmed = false,
            BootOrder = parsedEn
        };
        var diagNotBooted = BootOrder.Diagnose(stagedNotBooted);
        Equal(BootOrderReminderKind.NotBootedViaNagi, diagNotBooted.Reminder, "boot-order: staged + not booted via Nagi -> NotBootedViaNagi");
        Check(diagNotBooted.ShowHomeReminder && !diagNotBooted.ShowUsbBiosHint, "boot-order: NVMe mismatch shows Home reminder without USB hint");

        // Pre-OS TPM disabled suppresses NotBootedViaNagi false positive and falls through to NotFirstInOrder / None.
        var noTpmFirst = new EfiStageSnapshot
        {
            ReadOk = true,
            StageInstalled = true,
            PreOsTpmEnabled = false,
            MediaRoute = "gpt-nvme",
            BootRoute = "stage-permanent",
            TpmWitnessAvailable = false,
            TpmWitnessConfirmed = false,
            BootOrder = parsedPl
        };
        var diagNoTpmFirst = BootOrder.Diagnose(noTpmFirst);
        Equal(BootOrderReminderKind.None, diagNoTpmFirst.Reminder, "boot-order: PreOsTpmEnabled=false + Nagi #1 suppresses NotBootedViaNagi false positive");
        Check(!diagNoTpmFirst.ShowHomeReminder, "boot-order: PreOsTpmEnabled=false + Nagi #1 hides Home reminder");

        var noTpmNotFirst = new EfiStageSnapshot
        {
            ReadOk = true,
            StageInstalled = true,
            PreOsTpmEnabled = false,
            MediaRoute = "gpt-nvme",
            BootRoute = "needs-repair",
            NeedsRouteRepair = true,
            TpmWitnessAvailable = false,
            TpmWitnessConfirmed = false,
            BootOrder = parsedEn
        };
        var diagNoTpmNotFirst = BootOrder.Diagnose(noTpmNotFirst);
        Equal(BootOrderReminderKind.NotFirstInOrder, diagNoTpmNotFirst.Reminder, "boot-order: PreOsTpmEnabled=false + Nagi not #1 falls through to NotFirstInOrder");
        Check(diagNoTpmNotFirst.ShowHomeReminder, "boot-order: PreOsTpmEnabled=false + Nagi not #1 shows Home reminder");

        var healthySnap = new RecoverySnapshot
        {
            DriverInstalled = true,
            Health = new StartHealthState { Flags = StartHealthState.Full | StartHealthState.Confirmed, Generation = 5 },
            Interop = new InteropState { Flags = InteropState.FlagValid, Requested = 3, Effective = 3 },
            Dpm = new DpmState { Mode = 1, MaxMHz = DpmSettings.DefaultMaxMHz },
            Parameters = new Dictionary<string, long> { { "DpmMode", 1 }, { "DpmMaxMHz", DpmSettings.DefaultMaxMHz }, { "InteropLastState", 0x303 } }
        };
        var homeWarn = HomeStatus.Compute(new StatusInputs { Snapshot = healthySnap, EfiStage = stagedNotBooted });
        Check(homeWarn.Items.Any(i => i.Action == "efi-stage"), "boot-order: HomeStatus shows reminder with efi-stage jump when booted without Nagi");
        Check(homeWarn.Healthy, "boot-order: HomeStatus boot reminder is non-intrusive (keeps Healthy true)");

        var stagedNotFirst = new EfiStageSnapshot
        {
            ReadOk = true,
            StageInstalled = true,
            MediaRoute = "gpt-nvme",
            BootRoute = "needs-repair",
            NeedsRouteRepair = true,
            TpmWitnessAvailable = true,
            TpmWitnessConfirmed = true,
            BootOrder = parsedEnNagiBoot
        };
        var diagNotFirst = BootOrder.Diagnose(stagedNotFirst);
        Equal(BootOrderReminderKind.NotFirstInOrder, diagNotFirst.Reminder, "boot-order: staged + booted via Nagi + not #1 -> NotFirstInOrder");
        Check(diagNotFirst.ShowHomeReminder, "boot-order: not #1 in displayorder shows Home reminder");

        var stagedOk = EfiStageControl.Fixture();
        var diagOk = BootOrder.Diagnose(stagedOk);
        Equal(BootOrderReminderKind.None, diagOk.Reminder, "boot-order: fixture (staged + active + #1) -> None");
        Check(!diagOk.ShowHomeReminder && !diagOk.ShowUsbBiosHint && diagOk.NagiIsFirst, "boot-order: fixture has no reminder and no USB hint");
        var homeOk = HomeStatus.Compute(new StatusInputs { Snapshot = WithDefaults(), EfiStage = stagedOk });
        Check(!homeOk.Items.Any(i => i.Action == "efi-stage"), "boot-order: HomeStatus hides reminder when Nagi EFI is active and #1");

        var usbSnap = new EfiStageSnapshot
        {
            ReadOk = true,
            StageInstalled = true,
            PreOsTpmEnabled = true,
            MediaRoute = "mbr-usb",
            BootRoute = "usb-default",
            TpmWitnessAvailable = true,
            TpmWitnessConfirmed = false
        };
        var diagUsb = BootOrder.Diagnose(usbSnap);
        Check(diagUsb.IsUsbMedia && diagUsb.ShowUsbBiosHint && diagUsb.Reminder == BootOrderReminderKind.NotBootedViaNagi,
            "boot-order: USB media sets IsUsbMedia and ShowUsbBiosHint");

        var gptUsbSnap = new EfiStageSnapshot { ReadOk = true, StageInstalled = true, MediaRoute = "gpt-usb", TpmWitnessConfirmed = true };
        Check(BootOrder.Diagnose(gptUsbSnap).ShowUsbBiosHint, "boot-order: gpt-usb also sets ShowUsbBiosHint");

        var notStaged = new EfiStageSnapshot { ReadOk = true, StageInstalled = false, MediaRoute = "gpt-nvme", BootOrder = parsedEn };
        var diagNotStaged = BootOrder.Diagnose(notStaged);
        Equal(BootOrderReminderKind.None, diagNotStaged.Reminder, "boot-order: not staged -> None");
        Check(!diagNotStaged.ShowHomeReminder, "boot-order: not staged -> no Home reminder");
        Check(!HomeStatus.Compute(new StatusInputs { Snapshot = WithDefaults(), EfiStage = notStaged }).Items.Any(i => i.Action == "efi-stage"),
            "boot-order: HomeStatus hides reminder when not staged");

        // 7. Rollback backup & snapshot round-trip tests.
        var backupIn = new BootOrderBackup
        {
            Schema = 1,
            SavedUtc = "2026-12-10T15:00:00Z",
            DisplayOrder = new List<string> { "{BOOTMGR}", nagiId.ToUpperInvariant(), usbId }
        };
        string backupJson = BootOrder.SerializeBackup(backupIn);
        BootOrderBackup backupOut;
        Check(BootOrder.TryParseTrustedBackup(backupJson, true, out backupOut), "boot-order: backup JSON round-trip succeeds");
        Equal("2026-12-10T15:00:00Z", backupOut.SavedUtc, "boot-order: backup timestamp preserved");
        Check(backupOut.DisplayOrder.SequenceEqual(new[] { "{bootmgr}", nagiId, usbId }), "boot-order: backup IDs normalized and preserved");
        BootOrderBackup badBackup;
        Check(!BootOrder.TryParseTrustedBackup(backupJson, false, out badBackup), "boot-order: untrusted owner backup rejected");
        Check(BootOrder.TryParseTrustedBackup(backupJson, true, out badBackup) && badBackup != null, "boot-order: trusted owner backup accepted");
        Check(!BootOrder.TryParseTrustedBackup("{\"Schema\":1,\"DisplayOrder\":[\"{bootmgr} & calc\"]}", true, out badBackup), "boot-order: tampered trusted backup rejected");
        Check(!BootOrder.TryParseTrustedBackup("{\"Schema\":2,\"DisplayOrder\":[\"{bootmgr}\"]}", true, out badBackup), "boot-order: backup rejects wrong schema");
        Check(!BootOrder.TryParseTrustedBackup("not json", true, out badBackup), "boot-order: backup rejects corrupt JSON");

        string snapJson = BootOrder.SerializeSnapshot(parsedEn);
        BootOrderSnapshot snapOut;
        Check(BootOrder.TryParseSnapshot(snapJson, out snapOut) && snapOut.Readable && snapOut.Entries.Count == 3,
            "boot-order: snapshot JSON round-trip succeeds");

        // 8. Safe ApplyOrder & RestoreOrder execution with fake IEfiBcdRunner.
        var calls = new List<string>();
        BootOrderBackup savedBackup = null;
        string liveFw = enFw;
        var fakeBcd = new DelegateBcdRunner(a =>
        {
            calls.Add(a);
            if (a == "/enum {fwbootmgr}" || a == "/enum firmware") return new EfiBcdRun { ExitCode = 0, Output = liveFw };
            return new EfiBcdRun { ExitCode = 0, Output = "The operation completed successfully." };
        });

        // Dry run writes nothing and saves no backup.
        var dryRes = BootOrder.ApplyOrder(new[] { nagiId, "{bootmgr}", usbId }, fakeBcd, b => savedBackup = b, true);
        Check(dryRes.Ok && !dryRes.Mutated && savedBackup == null, "boot-order: ApplyOrder dry-run writes nothing");
        Check(dryRes.Commands.Single() == "bcdedit /set {fwbootmgr} displayorder " + nagiId + " {bootmgr} " + usbId,
            "boot-order: ApplyOrder dry-run plans exact displayorder command");

        // Refuses dropping an entry (never deletes firmware entries).
        var dropRes = BootOrder.ApplyOrder(new[] { nagiId, "{bootmgr}" }, fakeBcd, b => savedBackup = b, false);
        Check(!dropRes.Ok && savedBackup == null, "boot-order: ApplyOrder refuses dropping existing firmware entry");

        // Live apply saves prior order backup and executes exact /set {fwbootmgr} displayorder without /delete.
        calls.Clear();
        var liveRes = BootOrder.ApplyOrder(new[] { nagiId, "{bootmgr}", usbId }, fakeBcd, b => savedBackup = b, false);
        Check(liveRes.Ok && liveRes.Mutated && savedBackup != null, "boot-order: ApplyOrder live succeeds and saves backup");
        Check(savedBackup.DisplayOrder.SequenceEqual(new[] { "{bootmgr}", nagiId, usbId }),
            "boot-order: ApplyOrder saved previous order before writing");
        Check(calls.Contains("/set {fwbootmgr} displayorder " + nagiId + " {bootmgr} " + usbId),
            "boot-order: ApplyOrder ran exact displayorder command");
        Check(!calls.Any(c => c.IndexOf("/delete", StringComparison.OrdinalIgnoreCase) >= 0),
            "boot-order: ApplyOrder never calls /delete");

        // RestoreOrder handles unplugged USB entry + newly added Linux entry safely without dropping anything.
        liveFw =
            "Firmware Boot Manager\r\n" +
            "---------------------\r\n" +
            "identifier              {fwbootmgr}\r\n" +
            "displayorder            " + nagiId + "\r\n" +
            "                        {bootmgr}\r\n" +
            "                        " + linuxId + "\r\n";

        // Failed bcd.Run during RestoreOrder must NOT overwrite the existing backup.
        BootOrderBackup overwrittenOnFail = null;
        var failingBcd = new DelegateBcdRunner(a =>
        {
            if (a == "/enum {fwbootmgr}" || a == "/enum firmware") return new EfiBcdRun { ExitCode = 0, Output = liveFw };
            return new EfiBcdRun { ExitCode = 1, Output = "Access is denied." };
        });
        var failedRestore = BootOrder.RestoreOrder(savedBackup, failingBcd, b => overwrittenOnFail = b, false);
        Check(!failedRestore.Ok && !failedRestore.Mutated && overwrittenOnFail == null,
            "boot-order: failed RestoreOrder preserves existing backup intact");

        calls.Clear();
        BootOrderBackup postRestoreBackup = null;
        var restoreRes = BootOrder.RestoreOrder(savedBackup, fakeBcd, b => postRestoreBackup = b, false);
        Check(restoreRes.Ok && restoreRes.Mutated && postRestoreBackup != null, "boot-order: RestoreOrder succeeds and updates backup only after success");
        Check(calls.Contains("/set {fwbootmgr} displayorder {bootmgr} " + nagiId + " " + linuxId),
            "boot-order: RestoreOrder puts saved order back and preserves newly added entries");
        Check(!BootOrder.RestoreOrder(null, fakeBcd, null, false).Ok, "boot-order: RestoreOrder refuses missing backup");

        // 9. All 6 languages format boot-order rows cleanly without missing keys or G-NOINT findings.
        string prevLang = Strings.Language;
        try
        {
            foreach (var lang in Strings.Languages)
            {
                Strings.Language = lang;
                string row1 = BootOrder.FormatEntryRow(stagedOk.BootOrder.Entries[0], 1);
                string first = BootOrder.FirstEntryText(stagedOk, diagOk);
                string usbHint = Strings.T("efi.bootorder.usb-hint");
                Check(!row1.StartsWith("[", StringComparison.Ordinal) && !first.StartsWith("[", StringComparison.Ordinal) &&
                      !usbHint.StartsWith("[", StringComparison.Ordinal),
                    "boot-order: " + lang + " resolves boot-order UI strings");
                Check(usbHint.Contains("Boot Option #1") && usbHint.Contains("F11"),
                    "boot-order: " + lang + " USB hint mentions Boot Option #1 and F11");
                Equal(0, PlainWords.Findings(new[] { row1, first, usbHint }).Count(),
                    "boot-order: " + lang + " passes PlainWords G-NOINT");
            }
        }
        finally { Strings.Language = prevLang; }
    }
}
