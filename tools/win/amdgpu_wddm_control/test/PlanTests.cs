// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// G-PLAN additions of GUI phase 1: the CU setter as a Recovery action (cu-mode, cu-confirm), reset-defaults with its
// CU part and with or without the per-game exceptions (WU-055), per-game changes with their own undo and redo
// (WU-020a), and the allow-lists.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static RecoverySnapshot WithDefaults()
    {
        var s = Open();
        s.DefaultParameters = new Dictionary<string, long> { { "EnableGpuPresentBlit", 1 }, { "EnableCddDwmInterop", 1 }, { "DpmMode", 1 }, { "DpmMaxMHz", 1500 }, { "KeepLog", 0 } };
        s.DefaultRouter = new Dictionary<string, long> { { "DwmForceCpu", 0 }, { "RequireKmdSwitches", 1 } };
        s.DefaultApplications = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "present-noprimary,present-cached,raytracing-tier-off,recording-bind-off,retire-handoff-off,deferred-replay-off" } };
        s.GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "raytracing-tier-off" }, { "game.exe", "deferred-replay-off" } };
        s.UnreadableValues = new List<string>();
        return s;
    }

    static BackupRecord Rec(string file, string utc, string action, string image, string undoes = null)
    {
        return new BackupRecord { File = file, Utc = utc, Action = action, Args = new[] { "image=" + image }, Undoable = true, Undoes = undoes };
    }

    // Puts another board in force at one lookup of a value: a change in the middle of a decision. With Apart it comes from a
    // thread of its own, and Seen is the board that this thread then reads.
    sealed class BoardSwitch : IEqualityComparer<string>
    {
        public BoardCapabilities Next, Seen;
        public bool Apart;
        public int At, Lookups;

        public Dictionary<string, long> Watch(Dictionary<string, long> values) { return values == null ? null : new Dictionary<string, long>(values, this); }

        void Switch() { BoardCapabilities.Replace(Next); Seen = BoardCapabilities.Current; }

        public bool Equals(string x, string y) { return string.Equals(x, y, StringComparison.Ordinal); }
        public int GetHashCode(string key)
        {
            if (++Lookups == At)
            {
                if (Apart) { var t = new System.Threading.Thread(Switch); t.Start(); t.Join(); }
                else Switch();
            }
            return StringComparer.Ordinal.GetHashCode(key);
        }
    }

    static string PlanWords(ActionPlan p)
    {
        return p.Board.ToString("X8") + "\n" + p.Text() + string.Join("\n", p.Preview.Concat(p.PlainNotes)) + "\n" + OcUnlock.Shown(p);
    }

    // A plan belongs to one board: the one in force when the decision starts. Another board that comes in the middle, at
    // any value that the decision looks up, changes nothing in it and is in force for the next decision.
    static void PlanOfOneBoard(string root)
    {
        Strings.Language = "en";
        var raw = File.ReadAllBytes(Environment.GetEnvironmentVariable("AMDGPU_WDDM_BOARD_FIXTURE"));
        var saved = BoardCapabilities.Current;
        var first = BoardCapabilities.Parse(OcCaps(raw, 0, 0, 0, 0x1234));
        var second = BoardCapabilities.Parse(OcCaps(raw, 2, 2, 1, 0x5678));
        var none = BoardCapabilities.Parse(new byte[BoardCapabilities.Bytes].Select((b, i) => i < 20 ? raw[i] : i == 28 ? (byte)1 : b).ToArray());
        BoardCapabilities.Replace(first);

        Func<RecoverySnapshot> tuned = () =>
        {
            var s = WithDefaults();
            s.Parameters["DpmMode"] = 1; s.Parameters["CpuTune"] = 1; s.Parameters["DpmMaxMHz"] = 2300;
            s.Parameters["CpuMaxMHz"] = 4100; s.Parameters["CpuUvSteps"] = 40;
            s.Dpm = new DpmState { Mode = 1, MaxMHz = 1500, Flags = DpmState.FlagTemperature, TemperatureMc = 60000 };
            s.Curve = CurveFixture(); s.Cpu = CpuFixture(); s.Fan = FanFixture();
            return s;
        };
        Func<RecoverySnapshot> ready = () => { var s = tuned(); s.Parameters["OcTier"] = 1; s.Parameters["OcTierBoard"] = 0x1234; return s; };
        var cases = new[]
        {
            Tuple.Create(OcUnlock.Action, tuned, new Recovery.PlanArgs { OcTier = OcUnlock.Air }),
            Tuple.Create(OcUnlock.Action, ready, new Recovery.PlanArgs { OcTier = OcUnlock.None }),
            Tuple.Create(CpuSpeed.Action, tuned, new Recovery.PlanArgs { CpuClock = 3900, OcTier = OcUnlock.Air, Window = TunerPlan.DefaultWindowMs }),
            Tuple.Create("set-clocks", tuned, new Recovery.PlanArgs()),
            Tuple.Create("reset-defaults", ready, new Recovery.PlanArgs { Games = "keep" }),
        };
        foreach (var c in cases)
        {
            var change = new BoardSwitch();
            BoardCapabilities.Replace(first);
            var s = c.Item2();
            s.Parameters = change.Watch(s.Parameters); s.DefaultParameters = change.Watch(s.DefaultParameters); s.DefaultRouter = change.Watch(s.DefaultRouter);
            Func<BoardCapabilities, ActionPlan> plan = board =>
            {
                BoardCapabilities.Replace(board);
                change.Lookups = 0;
                return c.Item1 == "set-clocks" ? Recovery.Plan(c.Item1, s, 1, 1800, more: c.Item3) : Recovery.Plan(c.Item1, s, more: c.Item3);
            };
            string what = c.Item1 + ": ";
            var alone = plan(first);
            int lookups = change.Lookups;
            Check(!alone.Refused && lookups > 0, what + "the plan of the first board: " + alone.Refusal);
            // The change came before the decision: nothing of the first board is in the plan of the second one.
            Equal(0x5678u, plan(second).Board, what + "a board that came before the decision is the board of the plan");
            foreach (var next in new[] { second, none })
                foreach (bool apart in new[] { false, true })
                {
                    change.Next = next; change.Apart = apart;
                    int split = 0;
                    for (change.At = 1; change.At <= lookups; change.At++)
                    {
                        change.Seen = null;
                        if (PlanWords(plan(first)) != PlanWords(alone)) split++;
                        if (apart) Check(ReferenceEquals(next, change.Seen), what + "another thread reads the new board at once");
                        Check(ReferenceEquals(next, BoardCapabilities.Current), what + "the next decision reads the new board");
                    }
                    change.At = 0;
                    Equal(0, split, what + (next == none ? "no board" : "another board") + (apart ? ", from another thread," : "") + " in the middle, at each of " + lookups + " lookups: the same plan");
                }
        }

        // The words of a finished plan stay those of its board.
        BoardCapabilities.Replace(first);
        var made = cases.Select(c => c.Item1 == "set-clocks" ? Recovery.Plan(c.Item1, c.Item2(), 1, 1800, more: c.Item3) : Recovery.Plan(c.Item1, c.Item2(), more: c.Item3))
            .Concat(new[] { Recovery.Plan("core-mask", tuned(), more: new Recovery.PlanArgs { Cores = 8 }) }).ToList();
        var words = made.Select(PlanWords).ToList();
        BoardCapabilities.Replace(none);
        for (int i = 0; i < made.Count; i++) Check(!made[i].Refused && PlanWords(made[i]) == words[i], made[i].Action + ": the words of the plan after another board came: " + made[i].Refusal);

        // The window sends the board of its plan to the helper, which plans again. A plan for another board stops there,
        // for every action whose plan reads the board.
        foreach (var action in Recovery.Actions.Concat(new[] { Recovery.OperatorEscape }))
        {
            bool reads = BoardCapabilities.ActionPermission(action) != 0;
            var shown = OcUnlock.Shown(new ActionPlan { Action = action, Board = 0x1234 });
            Equal(reads ? "00001234" : null, shown, action + ": the board goes to the helper with the plan that reads it");
            Equal(null, OcUnlock.NotAsShown(new ActionPlan { Action = action, Board = 0x1234 }, shown), action + ": the same board goes on");
            Equal(reads, OcUnlock.NotAsShown(new ActionPlan { Action = action, Board = 0x5678 }, shown) != null, action + ": another board stops");
        }
        Check(File.ReadAllText(Path.Combine(root, @"tools\win\amdgpu_wddm_control\src\RecoveryActions.cs")).Contains(
            "if (o.Shown != null && BoardCapabilities.ActionPermission(o.Action) == 0) return null;"), "G-ARG: the helper takes the text of the window for the same actions");

        // A decision inside a decision has the same board, and the end of the inner one does not release the outer one. A
        // decision that fails releases the board.
        BoardCapabilities.Replace(first);
        BoardCapabilities.Decide(() =>
        {
            BoardCapabilities.Replace(second);
            Check(BoardCapabilities.Decide(() => ReferenceEquals(first, BoardCapabilities.Current)), "an inner decision has the board of the outer one");
            Check(ReferenceEquals(first, BoardCapabilities.Current), "after the inner decision: still the board of the outer one");
            return 0;
        });
        Check(ReferenceEquals(second, BoardCapabilities.Current), "after the decision: the board that came in the middle");
        bool failed = false;
        try { BoardCapabilities.Decide<int>(() => { throw new InvalidOperationException(); }); }
        catch (InvalidOperationException) { failed = true; }
        BoardCapabilities.Replace(first);
        Check(failed && ReferenceEquals(first, BoardCapabilities.Current), "a decision that failed holds no board");
        BoardCapabilities.Replace(saved);
    }

    static void PlanAdditions(string root)
    {
        Strings.Language = "en";
        var cumode = File.ReadAllText(Path.Combine(root, @"driver\kmd\cumode.c"));
        foreach (var n in new[] { "CuMode", "CuDisableWgp", "CuModePending", "CuModeConfirmed" })
            Check(cumode.Contains("L\"" + n + "\""), "cumode.c names " + n);

        // The allow-lists: Allowed is unchanged, the CU setter has its own narrow set.
        foreach (var n in CuMode.ValueNames) Check(!Recovery.Allowed(Recovery.ParametersPath, n), "Recovery.Allowed keeps " + n + " out");
        Check(Recovery.CuAllowed(RegWrite.Dword(Recovery.ParametersPath, "CuMode", 40)) && Recovery.CuAllowed(RegWrite.Dword(Recovery.ParametersPath, "CuMode", 24)) &&
            Recovery.CuAllowed(RegWrite.Remove(Recovery.ParametersPath, "CuDisableWgp")) && Recovery.CuAllowed(RegWrite.Remove(Recovery.ParametersPath, "CuModeConfirmed")) &&
            Recovery.CuAllowed(RegWrite.Remove(Recovery.ParametersPath, "CuModeClosedReason")), "CuAllowed: the setter's set");
        // BD-077: the stock choice is written out as 24, so a removal of CuMode is no longer one of the setter's own
        // operations (an absent value reads to the release installer as a key it never configured).
        Check(!Recovery.CuAllowed(RegWrite.Remove(Recovery.ParametersPath, "CuMode")), "CuAllowed refuses a removal of CuMode");
        foreach (var w in new[] { RegWrite.Dword(Recovery.ParametersPath, "CuMode", 32), RegWrite.Dword(Recovery.ParametersPath, "CuModeConfirmed", 40),
            RegWrite.Dword(Recovery.ParametersPath, "CuDisableWgp", 0), RegWrite.Remove(Recovery.ParametersPath, "CuModePending"), RegWrite.Dword(Recovery.ParametersPath, "CuModePending", 0),
            RegWrite.Remove(Recovery.ParametersPath, "CuModeLastReason"), RegWrite.Dword(Recovery.RouterPath, "CuMode", 40) })
            Check(!Recovery.CuAllowed(w), "CuAllowed refuses " + w);

        // cu-mode: preview = dry-run plan = the helper's steps.
        var s = WithDefaults(); s.Parameters["CuMode"] = 40; s.Parameters["CuDisableWgp"] = 0x21; s.Parameters["CuModeConfirmed"] = CuMode.Encode(40, 0x21);
        var p = Recovery.Plan("cu-mode", s, more: new Recovery.PlanArgs { Cu = 24 });
        Check(!p.Refused && p.Cu != null && !p.Undoable && p.OfferRestart, "cu-mode 24: planned, not undoable, restart offered");
        var text = p.Text();
        Check(text.Contains("S1 set HKLM\\" + Recovery.ParametersPath + " CuMode = 24 (DWord)") && text.Contains("S2 delete") && text.Contains("S3 delete") && text.Contains("never restored"), "cu-mode plan text names every step");
        Check(text.IndexOf("S1 set", StringComparison.Ordinal) < text.IndexOf("S1 flush", StringComparison.Ordinal) &&
            text.IndexOf("S1 flush", StringComparison.Ordinal) < text.IndexOf("S2 delete", StringComparison.Ordinal), "cu-mode 24 plan order: S1, verify, then S2");
        Equal(p.Cu.Preview.Count, p.Preview.Count, "cu-mode 24: the dialog's preview is the plan's change list");
        Check(p.Notes.Any(n => n.Contains("0x21")), "cu-mode: the exact old mask goes to the plan");
        p = Recovery.Plan("cu-mode", s, more: new Recovery.PlanArgs { Cu = 40 });
        Check(!p.Refused && p.Cu.Steps.Select(x => x.Kind).SequenceEqual(new[] { "remove-confirmed", "remove-disable", "write-chosen", "flush-readback" }), "cu-mode 40 with a mask: S2, S3, S1c, S4");
        Check(p.Preview.Contains(CuMode.EffectText()), "cu-mode 40: the effect text before the switch");
        // BD-077: with no CuMode in the key the number is not stored at all, so Standard (24) is a change to write;
        // only a stored 24 with nothing else left over is "selected already".
        var pStock = Recovery.Plan("cu-mode", WithDefaults(), more: new Recovery.PlanArgs { Cu = 24 });
        Check(!pStock.Refused && pStock.Cu.Steps.Any(x => x.Kind == "write-24"), "cu-mode 24 with no stored number: the 24 is written");
        // "Selected already" needs the record of the choice next to the 24 as well: a 24 with no
        // record is a number the installed release wrote, and the run that records it as a choice still has work.
        var stored24 = WithDefaults(); stored24.Parameters["CuMode"] = 24;
        Check(Recovery.Plan("cu-mode", stored24, more: new Recovery.PlanArgs { Cu = 24 }).Cu.Steps.Select(x => x.Kind)
            .SequenceEqual(new[] { "verify-stock", "write-chosen", "flush-readback" }), "cu-mode 24 over a 24 of the release: the choice is recorded");
        stored24.Parameters["CuModeChosen"] = CuMode.Encode(24, 0);
        Check(Recovery.Plan("cu-mode", stored24, more: new Recovery.PlanArgs { Cu = 24 }).Refusal == "Standard (24) is selected already.", "cu-mode 24 when 24 is stored and recorded: refused");
        // A 24 the driver wrote itself can be adopted: the run takes its record away, so that every later install
        // reads the 24 as a choice of the tester (review 2 finding 1).
        var driver24 = WithDefaults(); driver24.Parameters["CuMode"] = 24; driver24.Parameters["CuModeClosedReason"] = 3;
        p = Recovery.Plan("cu-mode", driver24, more: new Recovery.PlanArgs { Cu = 24 });
        Check(!p.Refused && p.Cu.Steps.Any(x => x.Kind == "remove-closed"), "cu-mode 24 over the driver's own 24: the record goes");
        Check(Recovery.Plan("cu-mode", WithDefaults()).Refused, "cu-mode without a choice: refused");
        var bad = WithDefaults(); bad.UnreadableValues.Add("CuMode");
        Check(Recovery.Plan("cu-mode", bad, more: new Recovery.PlanArgs { Cu = 40 }).Refusal == "The stored setting cannot be read.", "cu-mode with a non-DWORD value: refused");
        Check(bad.StoredCu().Unreadable && CuMode.Predict(bad.StoredCu()) == CuNext.Unknown, "a non-DWORD CU value is unreadable, never absent");

        // cu-confirm: Waiting only.
        s = WithDefaults(); s.Health.Generation = 9; s.Cu = new CuModeState { Flags = 3, Applied = 40, ActiveCus = 40, Generation = 9 };
        p = Recovery.Plan("cu-confirm", s);
        Check(!p.Refused && p.CuConfirm && !p.Undoable && p.Writes.Count == 0, "cu-confirm in Waiting: one confirm, no writes");
        s.Cu.Flags = 5;
        Check(Recovery.Plan("cu-confirm", s).Refused, "cu-confirm when confirmed already: refused");
        s.Cu.Flags = 3; s.Cu.Generation = 8;
        Check(Recovery.Plan("cu-confirm", s).Refused, "cu-confirm with another start's snapshot: refused");

        // reset-defaults: CU through the Standard (24) setter; games kept by default, reset on request.
        s = WithDefaults(); s.Parameters["CuMode"] = 40;
        p = Recovery.Plan("reset-defaults", s);
        Check(!p.Refused && p.Cu != null && p.Cu.Target == 24 && p.GameWrites.Count == 0 && p.Notes.Contains("Per-game settings are kept."), "reset keeps the game settings, CU via the setter");
        p = Recovery.Plan("reset-defaults", s, more: new Recovery.PlanArgs { Games = "reset" });
        Check(p.GameWrites["witcher3.exe"].StartsWith("present-noprimary") && p.GameWrites["game.exe"] == "", "reset with the games: the recommended profile back, others removed");
        Check(p.Text().Contains("delete HKLM\\" + Profiles.RegistryPath + "\\game.exe"), "reset with the games: the plan names each game");
        var none = WithDefaults(); none.DefaultApplications = null;
        Check(Recovery.Plan("reset-defaults", none, more: new Recovery.PlanArgs { Games = "reset" }).Refused, "reset with the games but no recommended list: refused");
        var clean = WithDefaults(); clean.Parameters["DpmMode"] = 1; clean.Parameters["DpmMaxMHz"] = 1500; clean.DwmForceCpu = 0;
        Check(Recovery.Plan("reset-defaults", clean).Refused, "reset when everything is default (CU stock, games kept): refused");
        clean.Parameters["CuModeConfirmed"] = 40;
        Check(!Recovery.Plan("reset-defaults", clean).Refused, "reset with a leftover CU confirmation: the cleanup runs");

        // BD-270: the state catalog lets the admin write CuModeChosen but not clear it, so no reset plan deletes it.
        // The lab case (CuMode 24, CuModeChosen 0x18): the CU part has nothing to do and the other settings still reset.
        var lab = WithDefaults(); lab.Parameters["CuMode"] = 24; lab.Parameters["CuModeChosen"] = CuMode.Encode(24, 0); lab.Parameters["DpmMode"] = 0;
        p = Recovery.Plan("reset-defaults", lab);
        Check(!p.Refused && p.Cu == null && !p.Text().Contains("CuModeChosen"), "BD-270 reset over a recorded 24: no CU step, the record left as it is: " + p.Text());
        // A record of 40 with a mask: the reset writes the record of the stock request over it.
        var chosen30 = WithDefaults(); chosen30.Parameters["CuMode"] = 40; chosen30.Parameters["CuDisableWgp"] = 0x84218; chosen30.Parameters["CuModeChosen"] = CuMode.Encode(40, 0x84218);
        p = Recovery.Plan("reset-defaults", chosen30);
        Check(!p.Refused && p.Cu != null && !p.Cu.Record && p.Cu.Steps.Select(x => x.Kind).SequenceEqual(new[] { "write-24", "verify-stock", "remove-disable", "write-chosen", "flush-readback" }),
            "BD-270 reset over a chosen 30: the record is overwritten");
        Check(p.Text().Contains("S1c set HKLM\\" + Recovery.ParametersPath + " CuModeChosen = 0x18 (DWord)") && !p.Text().Contains("delete HKLM\\" + Recovery.ParametersPath + " CuModeChosen")
            && !p.Text().Contains("S1c delete"), "BD-270 reset over a chosen 30: the dry-run plan sets the record to 0x18 and deletes nothing of it");
        Check(p.Preview.Contains(Strings.T("cu.preview.write-chosen")) && p.Preview.Contains(Strings.T("cu.preview.write24")), "BD-270 reset over a chosen 30: the preview names the 24 and the record");
        // No record: the reset writes none.
        var noRecord = WithDefaults(); noRecord.Parameters["CuMode"] = 40;
        p = Recovery.Plan("reset-defaults", noRecord);
        Check(!p.Refused && p.Cu != null && p.Cu.Steps.All(x => x.Name != "CuModeChosen") && !p.Text().Contains("S1c"), "BD-270 reset with no record: no record step");

        // reset-defaults with the release default of 40 graphics cores (BD-077): the setter takes the manifest's
        // CuMode, not the firmware's 24, and the cores are not counted among the settings left to the installer.
        var cu40 = WithDefaults(); cu40.DefaultParameters["CuMode"] = 40;
        p = Recovery.Plan("reset-defaults", cu40);
        Check(!p.Refused && p.Cu != null && p.Cu.Target == 40 && p.Cu.Steps.Any(x => x.Kind == "write-40"), "reset with CuMode 40 in the manifest: the setter writes 40");
        Check(p.Change.Contains("graphics cores: All (40)"), "reset names All (40) in the change: " + p.Change);
        Check(p.Notes.Any(n => n.StartsWith("The other 1 driver settings of the release", StringComparison.Ordinal)),
            "the cores are a release default of the setter, not one of the settings left to the installer");
        // A machine already at the release default: the CU setter has nothing to do, the rest of the reset runs.
        var at40 = WithDefaults(); at40.DefaultParameters["CuMode"] = 40; at40.Parameters["CuMode"] = 40;
        p = Recovery.Plan("reset-defaults", at40);
        Check(!p.Refused && p.Cu == null && !p.Change.Contains("graphics cores"), "reset with the cores at the release default: no CU part");
        // A manifest CuMode that is neither 24 nor 40 refuses the action, as the other defaults out of range do.
        var cuBad = WithDefaults(); cuBad.DefaultParameters["CuMode"] = 32;
        Check(Recovery.Plan("reset-defaults", cuBad).Refusal == "The release default CuMode = 32 is out of range.", "reset refuses a CuMode default out of range");
        // A release that names no CuMode keeps the old target: the driver runs 24 when the value is absent.
        Check(Recovery.Plan("reset-defaults", s).Cu.Target == 24, "reset with no CuMode in the manifest: the setter targets 24");

        // game-profile: the scope note, effect at the next game start, undoable.
        s = WithDefaults();
        p = Recovery.Plan("game-profile", s, more: new Recovery.PlanArgs { Image = "game.exe", Value = "deferred-replay-off,recording-bind-off" });
        Check(!p.Refused && p.GameWrites["game.exe"] == "recording-bind-off,deferred-replay-off" && p.Undoable, "game-profile writes the composed list");
        Check(p.Effect == "the next time game.exe starts" && p.Notes.Any(n => n.Contains("every game named game.exe")), "game-profile: next start of the game, file-name scope");
        Check(Recovery.Plan("game-profile", s, more: new Recovery.PlanArgs { Image = "game.exe", Value = "deferred-replay-off" }).Refused, "game-profile without a change: refused");
        Check(Recovery.Plan("game-profile", s, more: new Recovery.PlanArgs { Image = "game.exe", Value = "" }).GameWrites["game.exe"] == "", "game-profile with nothing checked removes the key");
        Check(Recovery.Plan("game-profile", s, more: new Recovery.PlanArgs { Image = "..\\x.exe", Value = "" }).Refused, "game-profile refuses a path");

        // Per-game undo and redo.
        var list = new List<BackupRecord> { Rec("b1", "1", "game-profile", "game.exe"), Rec("b2", "2", "game-profile", "game.exe"), Rec("o1", "3", "game-profile", "other.exe") };
        Equal("b2", Recovery.GameUndoTarget(list, "game.exe").File, "undo: the newest change of that game");
        Check(Recovery.GameRedoTarget(list, "game.exe") == null, "redo: nothing undone");
        list.Add(Rec("u2", "4", "game-undo", "game.exe", "b2"));
        Equal("b1", Recovery.GameUndoTarget(list, "game.exe").File, "undo after an undo: the older change");
        Equal("u2", Recovery.GameRedoTarget(list, "game.exe").File, "redo: the undo");
        list.Add(Rec("r2", "5", "game-redo", "game.exe", "u2"));
        Equal("r2", Recovery.GameUndoTarget(list, "game.exe").File, "undo after a redo: the redo");
        Check(Recovery.GameRedoTarget(list, "game.exe") == null, "redo after a redo: nothing");
        list.Add(Rec("u1", "6", "game-undo", "game.exe", "r2"));
        list.Add(Rec("b3", "7", "game-profile", "game.exe"));
        Check(Recovery.GameRedoTarget(list, "game.exe") == null, "a new change clears the redo");
        Check(Recovery.UndoTarget(list) == null, "the global undo never takes a game change");
        list[0].Values.Add(new BackupValue { Path = Recovery.GamePath("game.exe"), Name = Profiles.ValueName, Existed = false });
        p = Recovery.Plan("game-undo", WithDefaults(), backups: new[] { list[0] }, more: new Recovery.PlanArgs { Image = "game.exe" });
        Check(!p.Refused && p.GameWrites["game.exe"] == "" && p.UndoOf == "b1", "game-undo restores the absence of the profile");

        // A global undo of a reset with games restores the games, never the CU values.
        var reset = new BackupRecord { File = "r", Utc = "9", Action = "reset-defaults", Undoable = true };
        reset.Values.Add(new BackupValue { Path = Recovery.ParametersPath, Name = "DpmMode", Existed = true, Kind = "DWord", Number = 0 });
        reset.Values.Add(new BackupValue { Path = Recovery.GamePath("game.exe"), Name = Profiles.ValueName, Existed = true, Kind = "String", Text = "deferred-replay-off" });
        reset.Diagnosis.Add(new BackupValue { Path = Recovery.ParametersPath, Name = "CuModeConfirmed", Existed = true, Kind = "DWord", Number = 40 });
        p = Recovery.Plan("undo", WithDefaults(), backups: new[] { reset });
        Check(!p.Refused && p.GameWrites["game.exe"] == "deferred-replay-off" && p.Writes.All(w => w.Name != "CuModeConfirmed") && p.Notes.Any(n => n.Contains("graphics-core part")),
            "undo of a reset: games restored, CU values never");
        var forged = new BackupRecord { File = "f", Utc = "10", Action = "reopen-gpu-path", Undoable = true };
        forged.Values.Add(new BackupValue { Path = Recovery.ParametersPath, Name = "CuModeConfirmed", Existed = true, Kind = "DWord", Number = 40 });
        Check(Recovery.Plan("undo", WithDefaults(), backups: new[] { forged }).Refused, "undo refuses a backup that names CuModeConfirmed (S6)");
    }
}
