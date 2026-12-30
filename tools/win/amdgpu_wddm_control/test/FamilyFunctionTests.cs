// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
using System;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void FamilyFunctionTests(byte[] raw)
    {
        const string row = "{\"id\":\"a\",\"status\":\"release\",\"board_provider\":\"asrock-bc250\",\"functions\":[\"fan\",\"clocks\"]," +
            "\"pci_ids\":[{\"vendor\":\"1002\",\"device\":\"13FE\",\"board_features\":true}]}";
        const string lab = "{\"id\":\"b\",\"status\":\"lab-only\",\"functions\":[],\"pci_ids\":[]}";
        Func<string, DriverFamilyManifest> parse = rows => DriverFamilies.ParseManifest(
            "{\"service\":\"test\",\"display_class_guid\":\"{test}\",\"families\":[" + rows + "]}");
        var known = BoardCapabilities.Parse(raw);
        var noProvider = new byte[BoardCapabilities.Bytes];
        Array.Copy(raw, noProvider, 20);
        Array.Copy(BitConverter.GetBytes(1u), 0, noProvider, 28, 4);
        foreach (string id in new[] { "15BF", "13FC", "FFFF" })
        {
            var other = parse(row.Replace("13FE", id).Replace("true", "false"));
            // Both a refusal and a misplaced positive reply must fail on another adapter.
            CheckEfiRefusal(BoardCapabilities.Parse(noProvider, other), id);
            CheckEfiRefusal(BoardCapabilities.Parse(raw, other), id + " with unrelated reply");
        }
        CheckEfiRefusal(null, "unavailable driver");
        CheckEfiRefusal(BoardCapabilities.Parse(noProvider), "no live provider");
        CheckEfiRefusal(BoardCapabilities.Parse(raw, parse(row.Replace("\"fan\"", "\"efi-stage\""))), "missing TPM");
        CheckEfiRefusal(BoardCapabilities.Parse(raw, parse(row.Replace("\"fan\"", "\"tpm\""))), "missing EFI");
        var noCores = BoardCapabilities.Parse(raw, parse(row.Replace("\"fan\",\"clocks\"", "\"efi-stage\",\"tpm\"")));
        var noCpu = (byte[])raw.Clone();
        noCpu[24] &= 0xf7;
        foreach (var gated in new[] { noCores, BoardCapabilities.Parse(noCpu) })
        {
            Check(EfiStageControl.CanRead(gated), "EFI status does not unlock cores");
            Check(!EfiStageControl.CanUseSavedOptions(gated), "disable EFI buttons that can unlock cores");
            foreach (var verb in new[] { "repair-files", "update-files", "enable-boot", "repair-boot", "configure" })
            {
                var request = new EfiStageCliRequest { Verb = verb };
                CheckEfiDispatch(gated, request, false);
                request.CoreUnlock = true;
                CheckEfiDispatch(gated, request, false);
                request.CoreUnlock = false;
                CheckEfiDispatch(gated, request, true);
            }
        }
        Check(EfiStageControl.CanRead(known), "confirmed board can show the EFI card");
        Check(EfiStageControl.IsCurrentRead(known, 7, 1, 7, 1), "EFI read still matches the selection");
        Check(!EfiStageControl.IsCurrentRead(known, 7, 1, -1, 1), "discard EFI read after disk selection changes");
        Check(!EfiStageControl.IsCurrentRead(known, -1, 1, -1, 2), "discard default disk read after board eligibility returns");
        Check(EfiStageControl.IsCurrentRead(known, -1, 2, -1, 2), "accept the replacement default disk read");
        Check(EfiStageControl.CanUseSavedOptions(known), "confirmed board allows the saved EFI options");
        foreach (var verb in EfiStageControl.ValidVerbs)
            CheckEfiDispatch(known, new EfiStageCliRequest { Verb = verb }, true);
        foreach (var name in "sensors clocks fan voltage cu-mode cores efi-stage tpm uma".Split(' '))
            Check(known.HasFunction(name, 0), "confirmed board has " + name);
        Check(!known.HasFunction("Fan", BoardCapabilities.Fan) && !known.HasFunction(null, 0), "only exact function names");
        Check(DriverFamilies.ReleasePciEntries.Single(e => e.BoardFeatures).Functions.IsReadOnly, "immutable function list");

        foreach (var value in new[] { "null", "true", "42", "{}", "\"fan\"", "[1]", "[null]", "[\"Fan\"]", "[\"other\"]", "[\"fan\",\"fan\"]" })
            Throws<InvalidOperationException>(() => parse(row + "," + lab.Replace("\"functions\":[]", "\"functions\":" + value)),
                "invalid lab functions " + value);
        Throws<InvalidOperationException>(() => parse(row.Replace("functions", "missing")), "missing functions");
        foreach (string rows in new[] { row.Replace("true", "false"), row.Replace("asrock-bc250", "none"),
            row + "," + row.Replace("\"a\"", "\"c\"").Replace("13FE", "13FC"), row.Replace("\"fan\",\"clocks\"", "") })
            Check(!BoardCapabilities.Parse(raw, parse(rows)).Allows(BoardCapabilities.Fan), "no unique declaration of fan control");

        var limited = BoardCapabilities.Parse(raw, parse(row + "," + lab));
        var noGpu = (byte[])raw.Clone();
        noGpu[24] &= 0xfb;
        var withoutGpu = BoardCapabilities.Parse(noGpu);
        Check(!withoutGpu.AllowsAction("set-clocks") && !withoutGpu.AllowsAction("cu-confirm"),
            "neither function can bypass the GPU flag");
        Check(limited.AllowsAction("fan-auto") && limited.AllowsAction("set-clocks"), "declared functions remain independent");
        Check(!limited.AllowsAction("cu-confirm") && !limited.AllowsAction("tune-trial") &&
            !limited.AllowsAction("core-mask") && !limited.AllowsAction("undo") &&
            !limited.Allows(BoardCapabilities.Memory), "a live interface cannot add an undeclared function");
        var saved = BoardCapabilities.Current;
        try
        {
            BoardCapabilities.Replace(limited);
            Check(SettingsSearch.AllowedHere("graphics.clock-auto") && SettingsSearch.AllowedHere("graphics.clock-ceiling") &&
                SettingsSearch.AllowedHere("perf.fan-boost") && !SettingsSearch.AllowedHere("graphics.cores") &&
                !SettingsSearch.AllowedHere("graphics.tuning"), "settings follow the same functions as the actions");
            BoardCapabilities.Replace(withoutGpu);
            Check(!SettingsSearch.AllowedHere("graphics.clock-auto") && !SettingsSearch.AllowedHere("graphics.cores"),
                "declared functions still need an active interface");
        }
        finally { BoardCapabilities.Replace(saved); }
        var inactive = (byte[])raw.Clone();
        Array.Copy(BitConverter.GetBytes(1u), 0, inactive, 24, 4);
        Array.Copy(BitConverter.GetBytes(2u), 0, inactive, 28, 4);
        Check(!BoardCapabilities.Parse(inactive).HasFunction("fan", BoardCapabilities.Fan), "a declaration cannot activate a board");
        var noFan = (byte[])raw.Clone();
        noFan[24] &= 0xfd;
        Check(!BoardCapabilities.Parse(noFan).AllowsAction("fan-auto"), "the driver can withhold the fan");
    }

    static void CheckEfiRefusal(BoardCapabilities board, string name)
    {
        Check(!EfiStageControl.CanRead(board), name + " hides the EFI card");
        Check(!EfiStageControl.IsCurrentRead(board, -1, 1, -1, 1), name + " discards a pending EFI read");
        Check(!EfiStageControl.CanUseSavedOptions(board), name + " cannot use saved EFI options");
        foreach (var verb in EfiStageControl.ValidVerbs)
            foreach (bool dry in new[] { false, true })
                CheckEfiDispatch(board, new EfiStageCliRequest { Verb = verb, DryRun = dry }, false);
    }

    static void CheckEfiDispatch(BoardCapabilities board, EfiStageCliRequest request, bool allowed)
    {
        int calls = 0;
        string refusal = null;
        int status = EfiStageControl.Dispatch(board, request, r => { calls++; return 0; }, reason => refusal = reason);
        Check(allowed ? calls == 1 && status == 0 && refusal == null :
            calls == 0 && status == 3 && !string.IsNullOrEmpty(refusal), "EFI dispatch " + request.Verb);
    }
}
