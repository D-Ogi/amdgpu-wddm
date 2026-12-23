// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the picture on the start screen (src/BootLogoSetting.cs): the rule by which the driver reads the
// value (driver/kmd/display.c) and the state catalog, the line under the check box, a value that the snapshot could
// not read, a snapshot that read no value of the driver state, where the card stands, the one write of each action,
// the refusals, the plain sentence of a write, and the texts in every language.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using AmdgpuWddmControl;

static partial class UnitTests
{
    // A snapshot of an installed driver with the given stored value (null: nothing stored). unreadable: the read of
    // the value failed, as RecoveryProbe.Read records it.
    static RecoverySnapshot LogoSnapshot(uint? stored, bool unreadable = false)
    {
        var s = Open();
        s.UnreadableValues = new List<string>();
        s.Parameters.Remove(BootLogoSetting.ValueName);
        if (stored != null) s.Parameters[BootLogoSetting.ValueName] = stored.Value;
        if (unreadable) { s.UnreadableValues.Add(BootLogoSetting.ValueName); s.ReadFailed = true; }
        return s;
    }

    static void BootLogoTests(string root)
    {
        Strings.Language = "en";
        const string name = BootLogoSetting.ValueName;

        // ---- the contract with the KMD and the state catalog ----------------------------------------------------
        var display = File.ReadAllText(Path.Combine(root, @"driver\kmd\display.c"));
        Check(Regex.IsMatch(display, @"#define BC250_BOOT_LOGO_DEFAULT " + BootLogoSetting.OnValue + @"ul\b"), "the KMD's default is the one value that draws");
        Check(Regex.IsMatch(display, @"GuardReadSetting\(L""" + name + @""",\s*BC250_BOOT_LOGO_DEFAULT\)\s*!=\s*" + BootLogoSetting.OnValue + @"\b"),
            "the KMD draws the picture only when it reads " + BootLogoSetting.OnValue);
        var guard = File.ReadAllText(Path.Combine(root, @"driver\kmd\guard.c"));
        Check(Regex.IsMatch(guard, @"if\(status==STATUS_OBJECT_NAME_NOT_FOUND\)return Default;[^}]*return 0;", RegexOptions.Singleline),
            "the KMD uses 0 after a failed read, so a value it cannot read draws no picture");
        var catalog = File.ReadAllText(Path.Combine(root, @"driver\state\catalog.json"));
        var entry = Regex.Match(catalog, @"""name"":\s*""" + name + @""".*?\}", RegexOptions.Singleline).Value;
        Check(Regex.IsMatch(entry, @"""allowed"":\s*\[\s*0,\s*1\s*\]"), "the catalog allows 0 and 1 only");
        Check(Regex.IsMatch(entry, @"""code"":\s*" + BootLogoSetting.OnValue + @"\b"), "the catalog's code default is the value that draws");
        Check(Recovery.ParameterNames.Contains(name) && DriverStateKey.IsStateValue(Recovery.ParametersPath, name), name + " goes through the state client");
        foreach (var a in BootLogoSetting.Actions) Check(Recovery.Actions.Contains(a), "the action list has " + a);

        // ---- the stored value as the driver reads it ---------------------------------------------------------
        Check(BootLogoSetting.On(null) && BootLogoSetting.On(1), "absent and 1 are on");
        Check(!BootLogoSetting.On(0) && !BootLogoSetting.On(2) && !BootLogoSetting.On(uint.MaxValue), "every value other than 1 is off, as in the KMD");

        // ---- a value that the snapshot could not read ----------------------------------------------------------
        Check(BootLogoSetting.Unreadable(LogoSnapshot(null, true)) && LogoSnapshot(null, true).Unreadable(name), "a failed read is unreadable");
        Check(!BootLogoSetting.Unreadable(LogoSnapshot(null)) && !BootLogoSetting.Unreadable(LogoSnapshot(0)), "absent and a stored 0 are readable");
        var other = LogoSnapshot(null); other.UnreadableValues.Add("CuMode");
        Check(!BootLogoSetting.Unreadable(other), "a failed read of another value leaves this one readable");
        var old = LogoSnapshot(null); old.UnreadableValues = null;
        Check(!BootLogoSetting.Unreadable(old), "a recorded snapshot without the list reads as readable");

        // ---- a snapshot that read no value of the driver state ------------------------------------------------------
        // Three shapes: the probe failed before the driver state (WindowReading.Read), the store could not be opened,
        // and the store opened but could not be listed (RecoveryProbe.Read). The KMD can still read the value then, so
        // the line says only that the setting cannot be read, and both actions are refused.
        var probeFailed = new RecoverySnapshot { DriverError = "unreadable", ReadFailed = true };
        var notOpened = new RecoverySnapshot { UnreadableValues = new List<string> { RecoverySnapshot.StoreUnreadableMarker }, ReadFailed = true };
        var notListed = LogoSnapshot(null); notListed.UnreadableValues.Add(RecoverySnapshot.StoreUnreadableMarker); notListed.ReadFailed = true;
        var storeShapes = new[] { Tuple.Create("the probe failed", probeFailed), Tuple.Create("the store could not be opened", notOpened),
            Tuple.Create("the store could not be listed", notListed) };
        foreach (var t in storeShapes)
        {
            var s = t.Item2;
            Check(s.StoreUnreadable() && BootLogoSetting.Unreadable(s), t.Item1 + ": the value is unreadable, not absent");
            Equal(Strings.T("display.boot-logo.store-unreadable"), BootLogoSetting.StateText(s), t.Item1 + ": the line says only that the setting cannot be read");
            foreach (var a in BootLogoSetting.Actions)
            {
                var p = new ActionPlan { Action = a };
                Check(BootLogoSetting.Fill(a, s, p) != null && p.Writes.Count == 0 && p.PlainRefusal == Strings.T("display.boot-logo.refuse.unreadable"),
                    t.Item1 + ": " + a + " is refused, and the refusal says why");
            }
        }
        foreach (var a in BootLogoSetting.Actions)
        {
            var p = Recovery.Plan(a, notListed);
            Check(p.Refused && p.Writes.Count == 0 && PlainPlan.Refusal(p) == Strings.T("display.boot-logo.refuse.unreadable"), "the store could not be listed: the plan of " + a + " is refused");
        }
        Check(!LogoSnapshot(null, true).StoreUnreadable(), "a failed read of this value alone is not a failed read of the store");
        Check(!new RecoverySnapshot { UnreadableValues = new List<string>() }.StoreUnreadable(), "a computer without the driver is not a failed read");
        // ---- where the card stands -----------------------------------------------------------------------------------
        Check(BootLogoSetting.Shown(LogoSnapshot(null)) && BootLogoSetting.Shown(LogoSnapshot(null, true)), "the card stands wherever the driver is installed");
        Check(!BootLogoSetting.Shown(new RecoverySnapshot { UnreadableValues = new List<string>() }) && !BootLogoSetting.Shown(null),
            "a computer without the driver has no card, so no line says that a picture is shown");
        foreach (var t in storeShapes) Check(BootLogoSetting.Shown(t.Item2), t.Item1 + ": the card stands and says that the setting cannot be read");
        var pages = Regex.Replace(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\MainForm.Pages.cs")), @"//[^\n]*", "");
        Check(pages.Contains("if (BootLogoSetting.Shown(_snap)) p.Controls.Add(BuildBootLogo(width));") && Regex.Matches(pages, @"BuildBootLogo\(").Count == 1,
            "the Display page builds the card only where it stands");
        // Settings search lists the card only where it stands, so that no search leads to a Display page without it.
        const string search = BootLogoSetting.SearchId;
        Check(SettingsSearch.Index.Any(e => e.Id == search && e.Page == "display" && !e.ComingLater), "the card is searchable on the Display page");
        Check(SettingsSearch.Find("logo", "en").Any(h => h.Entry.Id == search), "a search for the logo finds the card");
        Check(DriverFeatures.Searchable(LogoSnapshot(null), search) && DriverFeatures.Searchable(LogoSnapshot(null, true), search),
            "the search lists the card wherever the driver is installed");
        foreach (var t in storeShapes) Check(DriverFeatures.Searchable(t.Item2, search), t.Item1 + ": the search lists the card, which stands");
        Check(!DriverFeatures.Searchable(new RecoverySnapshot { UnreadableValues = new List<string>() }, search) && !DriverFeatures.Searchable(null, search),
            "a computer without the driver: no search leads to the card");
        var displayPage = Regex.Replace(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\MainForm.Display.cs")), @"//[^\n]*", "");
        Check(displayPage.Contains("Mark(BootLogoSetting.SearchId, box);") && !displayPage.Contains("Mark(\"display.boot-logo\""),
            "the check box carries the mark of the search entry, by the same constant");

        var probe = Regex.Replace(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\RecoveryActions.cs")), @"//[^\n]*", "");
        Check(probe.Contains("s.UnreadableValues.Add(RecoverySnapshot.StoreUnreadableMarker); s.ReadFailed = true;"),
            "the probe marks a store that it cannot open or list with the marker line");
        var reading = Regex.Replace(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\WindowReading.cs")), @"//[^\n]*", "");
        Check(reading.Contains("r.Snapshot = new RecoverySnapshot { DriverError = \"unreadable\", ReadFailed = true };"),
            "the window's failed probe has the shape that this test reads");

        // ---- the line under the check box ------------------------------------------------------------------------
        Equal(Strings.T("display.boot-logo.state-on"), BootLogoSetting.StateText(LogoSnapshot(null)), "nothing stored: on");
        Equal(Strings.T("display.boot-logo.state-on"), BootLogoSetting.StateText(LogoSnapshot(1)), "a stored 1: on");
        Equal(Strings.T("display.boot-logo.state-off"), BootLogoSetting.StateText(LogoSnapshot(0)), "a stored 0: off");
        Equal(Strings.T("display.boot-logo.state-off"), BootLogoSetting.StateText(LogoSnapshot(2)), "a stored 2: off, as in the KMD");
        Equal(Strings.T("display.boot-logo.unreadable"), BootLogoSetting.StateText(LogoSnapshot(null, true)), "a failed read: cannot be read, not on");

        // ---- the plans --------------------------------------------------------------------------------------------
        var off = Recovery.Plan(BootLogoSetting.ActionOff, LogoSnapshot(null));
        Check(!off.Refused && Writes(off, name + "=0"), "off writes " + name + " 0: " + off.Refusal);
        Check(off.Writes[0].Path == Recovery.ParametersPath && off.Writes[0].Kind == "DWord", "the write is a DWORD of the Parameters path");
        Check(off.OfferRestart && off.Undoable && off.Effect == "at the next restart of Windows", "off: at the next restart, undoable");
        var on = Recovery.Plan(BootLogoSetting.ActionOn, LogoSnapshot(0));
        Check(!on.Refused && Writes(on, name + "-"), "on removes the value, so the driver's default is in force: " + on.Refusal);
        var onFromTwo = Recovery.Plan(BootLogoSetting.ActionOn, LogoSnapshot(2));
        Check(!onFromTwo.Refused && Writes(onFromTwo, name + "-"), "on over a stored 2, which draws nothing: the value goes: " + onFromTwo.Refusal);
        var offFromTwo = Recovery.Plan(BootLogoSetting.ActionOff, LogoSnapshot(2));
        Check(offFromTwo.Refused && offFromTwo.Writes.Count == 0 && PlainPlan.Refusal(offFromTwo) == Strings.T("display.boot-logo.refuse.off-already"),
            "off over a stored 2: refused, it is off already");
        var onAlready = Recovery.Plan(BootLogoSetting.ActionOn, LogoSnapshot(null));
        Check(onAlready.Refused && onAlready.Writes.Count == 0 && PlainPlan.Refusal(onAlready) == Strings.T("display.boot-logo.refuse.on-already"),
            "on refused when it is on already");
        var offAlready = Recovery.Plan(BootLogoSetting.ActionOff, LogoSnapshot(0));
        Check(offAlready.Refused && PlainPlan.Refusal(offAlready) == Strings.T("display.boot-logo.refuse.off-already"), "off refused when it is off already");
        foreach (var a in BootLogoSetting.Actions)
        {
            var unreadable = Recovery.Plan(a, LogoSnapshot(null, true));
            Check(unreadable.Refused && unreadable.Writes.Count == 0 && PlainPlan.Refusal(unreadable) == Strings.T("display.boot-logo.refuse.unreadable"),
                a + ": a value that the app cannot read is not changed, and the refusal says why");
        }
        foreach (var p in new[] { off, on })
        {
            var d = PlainPlan.Describe(p);
            Check(d.Changes.SequenceEqual(new[] { Strings.T("plan.line." + p.Action) }), p.Action + ": one sentence, the one of the action");
            Check(PlainPlan.LineId(p.Writes[0]) == "plan.line." + p.Action, "G-PLAN: " + p.Action + " has its plain sentence");
        }
        // An undo writes back what a backup holds: the sentence follows the KMD's rule for that value too.
        Equal("plan.line." + BootLogoSetting.ActionOn, PlainPlan.LineId(RegWrite.Dword(Recovery.ParametersPath, name, 1)), "an undo to 1 reads as on");
        Equal("plan.line." + BootLogoSetting.ActionOff, PlainPlan.LineId(RegWrite.Dword(Recovery.ParametersPath, name, 2)), "an undo to 2 reads as off, as in the KMD");

        // ---- the card reads its state from the setting --------------------------------------------------------------
        var card = Regex.Replace(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\MainForm.Display.cs")), @"//[^\n]*", "");
        Check(card.Contains("BootLogoSetting.Unreadable(_snap)") && card.Contains("BootLogoSetting.StateText(_snap)"),
            "the card shows the line of the setting and knows a value that cannot be read");
        Check(Regex.IsMatch(card, @"bool on = !unreadable && BootLogoSetting\.On\(") && card.Contains("box.Checked = on;") && card.Contains("box.Enabled = !unreadable;"),
            "a value that cannot be read leaves the box unchecked and disabled");

        // ---- the window's texts in every language name no internals ---------------------------------------------
        var ids = new[] { "display.boot-logo.title", "display.boot-logo", "display.boot-logo.help", "display.boot-logo.state-on", "display.boot-logo.state-off",
            "display.boot-logo.unreadable", "display.boot-logo.store-unreadable", "display.boot-logo.refuse.on-already", "display.boot-logo.refuse.off-already", "display.boot-logo.refuse.unreadable",
            "plan.line.boot-logo-on", "plan.line.boot-logo-off" };
        // Strings.In falls back to English and shows an unknown id as [id], so the tables are asked directly.
        foreach (var lang in Strings.Languages)
            foreach (var id in ids)
            {
                Check(Strings.Tables[lang].Entries.ContainsKey(id), lang + " has its own text for " + id);
                foreach (var x in PlainWords.Findings(new[] { Strings.In(lang, id) })) Check(false, "G-NOINT: " + lang + " " + id + ": " + x);
            }
    }
}
