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
}
