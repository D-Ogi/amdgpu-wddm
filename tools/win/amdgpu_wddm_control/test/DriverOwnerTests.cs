// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of src/DriverOwner.cs: the cases that the installer answers too (tools/release/test-driver-owner.ps1), one
// answer for several cards, and what the window offers for each answer.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void DriverOwnerTests(string root)
    {
        Strings.Language = "en";
        var cases = SelfUpdate.Parse(File.ReadAllText(Path.Combine(root, @"tools\release\test-driver-owner-cases.json")));
        var seen = new HashSet<DriverOwnerState>();
        int n = 0;
        foreach (var o in SelfUpdate.Arr(cases, "cases"))
        {
            var c = (IDictionary<string, object>)o;
            var r = SelfUpdate.Obj(c, "reading");
            var a = DriverOwner.Decide(SelfUpdate.Str(r, "error"), SelfUpdate.Str(r, "published"), SelfUpdate.Str(r, "original"), SelfUpdate.Str(r, "provider"), SelfUpdate.Str(r, "service"));
            Equal(SelfUpdate.Str(c, "want"), a.State.ToString().ToLowerInvariant(), "driver owner: " + SelfUpdate.Str(c, "name"));
            Check(a.Detail.Length > 0, "driver owner: " + SelfUpdate.Str(c, "name") + ": the report says why");
            seen.Add(a.State);
            n++;
        }
        Check(n >= 18 && seen.Count == 4, "driver owner: the shared cases (" + n + ") have every answer");

        var ours = DriverOwner.Decide(null, "oem11.inf", "bc250kmd.inf", "amdgpu-wddm", "bc250kmd");
        var foreign = DriverOwner.Decide(null, "oem12.inf", "ps5gpu.inf", "Other Program", "bc250kmd");
        var none = DriverOwner.Decide(null, "display.inf", "", "Microsoft", "BasicDisplay");
        var unknown = DriverOwner.Decide("synthetic", null, null, null, null);
        Equal(DriverOwnerState.None, DriverOwner.Of(new DriverOwner[0]).State, "driver owner: no card is no driver");
        Equal(DriverOwnerState.Ours, DriverOwner.Of(new[] { none, ours }).State, "driver owner: our driver on one of two cards");
        Equal(DriverOwnerState.Foreign, DriverOwner.Of(new[] { ours, foreign, none }).State, "driver owner: ours on one card does not speak for the other one");
        Equal(DriverOwnerState.Unknown, DriverOwner.Of(new[] { ours, foreign, unknown }).State, "driver owner: one failed reading decides");
        Equal(DriverOwnerState.Unknown, new DriverOwner().State, "driver owner: nothing was read yet");

        Check(ours.AllowsChange && none.AllowsChange && ours.Notice == null && none.Notice == null, "driver owner: ours and none: an update and a repair");
        Check(!foreign.AllowsChange && foreign.Notice.Contains("Other Program"), "driver owner: a foreign package: the window names the provider");
        Check(!unknown.AllowsChange && unknown.Notice == Strings.T("drv.owner.unknown"), "driver owner: a failed reading: no change, with the reason");
        Check(foreign.RepairNotice(false) == foreign.Notice && foreign.RepairNotice(true) == null && ours.RepairNotice(false) == null, "driver owner: our installation that stopped in the middle stays repairable");
        var odd = DriverOwner.Decide(null, "oem12.inf", "x.inf", "A\u202Eb\r\nc" + new string('d', 200), "x");
        Check(odd.Notice.Contains("Abcddd") && odd.Notice.Contains("...") && odd.Notice.Length < 180, "driver owner: the provider is one short line: " + odd.Notice);
        // The reading of this computer. A build PC can have any card, so only the form is fixed.
        var here = DriverOwner.ReadHere();
        Check(here.Detail.Length > 0 && here.Detail != "not read", "driver owner: this computer: " + here.State);

        // Every place that offers an update or a repair asks first.
        var src = Path.Combine(root, @"tools\win\amdgpu_wddm_control\src");
        foreach (var file in new[] { "MainForm.cs", "MainForm.Pages.cs", "MainForm.Help.cs", "RecoveryView.cs", "SelfUpdate.cs" })
            Check(File.ReadAllText(Path.Combine(src, file)).Contains("Owner"), "driver owner: " + file + " asks");
        foreach (var lang in Strings.Languages)
        {
            Strings.Language = lang;
            Check(foreign.Notice.Contains("Other Program"), "driver owner: " + lang + " names the provider");
            foreach (var x in PlainWords.Findings(new[] { foreign.Notice, unknown.Notice, Strings.T("upd.self.refused-driver-owner"), Strings.T("plan.scope.shared") }))
                Check(false, "G-NOINT: " + lang + " driver owner: " + x);
        }
        Strings.Language = "en";
    }
}
