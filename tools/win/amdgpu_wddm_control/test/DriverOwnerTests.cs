// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of src/DriverOwner.cs: the cases that the installer answers too (tools/release/test-driver-owner.ps1), one
// answer for several cards, and what the window offers for each answer.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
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
        Check(n >= 20 && seen.Count == 4, "driver owner: the shared cases (" + n + ") have every answer");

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
        Check(odd.Provider.StartsWith("Abcddd") && odd.Provider.EndsWith("...") && odd.Provider.Length == 100 && odd.Notice == Strings.T("drv.owner.foreign", odd.Provider), "driver owner: the provider is one short line: " + odd.Notice);
        const string Cat = "\U0001F408";
        foreach (var x in new[] {
            new[] { "line breaks", "a\u2028b\u2029c\u0085d\r\n\te", "abcde" }, new[] { "direction", "a\u202Eb\u2066c\u200Fd", "abcd" },
            new[] { "a hidden tag character", "a\U000E0041b", "ab" }, new[] { "halves of a character", "a\uD83Db\uDC08c", "abc" },
            new[] { "a whole character", "a" + Cat + "b", "a" + Cat + "b" },
            new[] { "100 characters", new string('d', 100), new string('d', 100) }, new[] { "101 characters", new string('d', 101), new string('d', 97) + "..." },
            new[] { "a cut inside a character", new string('d', 96) + Cat + "eeee", new string('d', 96) + "..." },
            new[] { "a cut after a character", new string('d', 95) + Cat + "eeee", new string('d', 95) + Cat + "..." } })
            Equal(x[2], DriverOwner.Decide(null, "oem12.inf", "x.inf", x[1], "x").Provider, "driver owner: the name of the provider: " + x[0]);
        // The reading of this computer. A build PC can have any card, so only the form is fixed.
        var here = DriverOwner.ReadHere();
        Check(here.Detail.Length > 0 && here.Detail != "not read", "driver owner: this computer: " + here.State);

        // Home: a verification that failed is about our package. It offers a repair only when Help offers one too.
        foreach (var stopped in new[] { false, true })
        foreach (var owner in new[] { null, ours, none, foreign, unknown })
        {
            string name = "driver owner: Home after a failed verification, " + (owner == null ? "not asked" : owner.State.ToString()) + (stopped ? ", installation stopped" : "");
            var card = HomeStatus.Compute(new StatusInputs { Driver = new DriverCardView { Verification = VerifyKind.Failed, InstallStopped = stopped }, Owner = owner });
            var line = card.Items.FirstOrDefault(i => i.Text == Strings.T("status.verification-failed"));
            string refusal = owner == null ? null : owner.RepairNotice(stopped);
            if (refusal == null) Check(line != null && line.Action == "repair" && card.Causes.Contains(GuideCause.VerificationFailed), name + ": a repair");
            else if (owner == foreign) Check(line == null, name + ": nothing about our package");
            else Check(line != null && line.Action == null && line.Next == refusal && line.Severity == "attention", name + ": the fact, no repair, and the reason");
            Check(refusal == null || card.Items.All(i => i.Action != "repair") && !card.Causes.Contains(GuideCause.VerificationFailed), name + ": Nagi sends nobody to a repair that Help refuses");
        }

        // Every place that offers an update or a repair asks first, and what starts Setup asks again right before.
        var src = Path.Combine(root, @"tools\win\amdgpu_wddm_control\src");
        Func<string, string, string> body = (file, start) => { var t = File.ReadAllText(Path.Combine(src, file)); int at = t.IndexOf(start, StringComparison.Ordinal); return at < 0 ? "" : t.Substring(at, t.IndexOf("Process.Start", at, StringComparison.Ordinal) - at); };
        Check(body("HelpGuides.cs", "string StartRepair(").Contains("RepairRefusalHere()"), "driver owner: a repair reads the driver again before it starts Setup");
        Check(body("SelfUpdate.cs", "string Launch(").Contains("DriverOwner.ReadHere().AllowsChange"), "driver owner: an update reads the driver again before it starts Setup");
        Equal(SelfUpdate.OtherDriver, new SelfUpdateResult { Outcome = "refused", Reason = "driver-owner" }.MessageId, "driver owner: both refusals of an update refresh the window");
        foreach (var file in new[] { "MainForm.cs", "MainForm.Pages.cs", "MainForm.Help.cs", "RecoveryView.cs", "SelfUpdate.cs" })
            Check(Regex.IsMatch(File.ReadAllText(Path.Combine(src, file)), "Owner|RepairRefusal"), "driver owner: " + file + " asks");
        foreach (var lang in Strings.Languages)
        {
            Strings.Language = lang;
            Check(foreign.Notice.Contains("Other Program"), "driver owner: " + lang + " names the provider");
            // The driver can also be the one of AMD. So the sentence with the provider does not speak of a virus, only the one about
            // copies of Nagi does, and the last sentence names our releases, which the button below opens.
            foreach (var p in new[] { "Other Program", "Advanced Micro Devices, Inc." })
            {
                var parts = DriverOwner.Decide(null, "oem13.inf", "u0400000.inf", p, "amdkmdag").Notice.Replace(p, "PROVIDER").Split(new[] { ". ", "\u3002" }, StringSplitOptions.RemoveEmptyEntries);
                Func<string, bool> virus = text => Regex.IsMatch(text, "virus|wirus|v\u00EDrus|\u30A6\u30A4\u30EB\u30B9|\uBC14\uC774\uB7EC\uC2A4");
                Check(parts.Length == 3 && parts[0].Contains("PROVIDER") && !virus(parts[0]) && virus(parts[1]) && parts[1].Contains("Nagi") && parts[2].Contains("Nagi") && !virus(parts[2]), "driver owner: " + lang + " warns about copies of Nagi, not about the driver of " + p);
            }
            foreach (var x in PlainWords.Findings(new[] { foreign.Notice, unknown.Notice, Strings.T("upd.self.refused-driver-owner"), Strings.T("plan.scope.shared") }))
                Check(false, "G-NOINT: " + lang + " driver owner: " + x);
        }
        Strings.Language = "en";
    }
}
