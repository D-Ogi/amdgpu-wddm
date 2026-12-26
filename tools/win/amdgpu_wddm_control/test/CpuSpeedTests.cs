// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the "Processor speed" card (src/CpuSpeed.cs, the cpu-clock action of src/TunerPlan.cs): the speeds it
// offers, the one next step of every state, the plan behind that step, and the rule that the button and its plan agree.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using AmdgpuWddmControl;

static partial class UnitTests
{
    // A board with this tier in force, and the values that this start of the driver found stored.
    static RecoverySnapshot SpeedState(byte[] raw, uint tierNow, uint? tierStored, uint? boardStored, CpuState u = null)
    {
        BoardCapabilities.Replace(BoardCapabilities.Parse(OcCaps(raw, tierNow, tierNow, tierNow == 0 ? 0u : 1u, 0x1234)));
        var s = Tuned(null, u);
        s.Dpm = new DpmState { Mode = 1, MaxMHz = 1500, Flags = DpmState.FlagTemperature, TemperatureMc = 60000 };
        if (tierStored != null) s.Parameters["OcTier"] = tierStored.Value;
        if (boardStored != null) s.Parameters["OcTierBoard"] = boardStored.Value;
        return s;
    }

    static ActionPlan SpeedPlan(RecoverySnapshot s, uint mhz, uint? cooler = null)
    {
        return TunePlan(CpuSpeed.Action, s, new Recovery.PlanArgs { CpuClock = mhz, OcTier = cooler, Window = TunerPlan.DefaultWindowMs });
    }

    static CpuState SpeedCpu(uint mhz, uint steps, uint flags = 0)
    {
        var u = CpuFixture(CpuState.FlagValid | CpuState.FlagTuneOn | CpuState.FlagQueue3Proven | flags);
        u.AppliedMaxMHz = mhz; u.AppliedUvSteps = steps; u.AppliedTempC = CpuTuning.DefaultTempC;
        return u;
    }

    static void CpuSpeedTests(string root)
    {
        Strings.Language = "en";
        var raw = File.ReadAllBytes(Environment.GetEnvironmentVariable("AMDGPU_WDDM_BOARD_FIXTURE"));
        var fixture = BoardCapabilities.Parse(raw);
        const uint Board = 0x1234;

        // The hot limit is the driver's: a change on a part at or above it is refused there (driver/kmd/smu.c).
        var clockH = File.ReadAllText(Path.Combine(root, @"driver\shim\include\bc250_board_envelope.h"));
        Check(Regex.IsMatch(clockH, @"#define\s+BC250_CLOCK_HOT_MC\s+\(?" + CpuSpeed.HotMc + @"\b"), "the hot limit is BC250_CLOCK_HOT_MC");

        // No fingerprint, or no BC-250: no card.
        BoardCapabilities.Replace(fixture);
        Check(CpuSpeed.Choices().Length == 0 && CpuSpeed.View(Tuned(), null, null, TrialEnd.None) == null, "a board without tiers has no speed card");

        // The speeds: the standard one, then every 100 MHz to the top of the best cooler, each with its cooler and voltage.
        var s = SpeedState(raw, OcUnlock.None, null, null);
        Check(CpuSpeed.Choices().SequenceEqual(new uint[] { 3500, 3600, 3700, 3800, 3900, 4000, 4100 }), "the speeds: " + string.Join(" ", CpuSpeed.Choices()));
        Check(CpuSpeed.Choices().Select(CpuSpeed.CoolerFor).SequenceEqual(new[] { OcUnlock.None, OcUnlock.Air, OcUnlock.Air, OcUnlock.Air, OcUnlock.Air, OcUnlock.Liquid, OcUnlock.Liquid }), "the cooler of each speed");

        // Nothing changed yet: the card shows the standard speed, and nothing is to be done.
        var v = CpuSpeed.View(s, null, null, TrialEnd.None);
        Check(v.Card == TuneCard.Ready && v.Pick == 3500 && v.Step == SpeedStep.InUse && !v.ButtonEnabled, "standard is in use");
        // A higher speed without the profile: two steps, and the app asks for the cooler.
        v = CpuSpeed.View(s, 3900, null, TrialEnd.None);
        Check(v.Step == SpeedStep.Prepare && v.AsksCooler && v.ButtonEnabled, "3900 MHz without a profile: get ready first");
        Check(v.Needs.Contains("3900") && v.Needs.Contains("24"), "the card names the voltage steps: " + v.Needs);
        Refused(SpeedPlan(s, 3900), "cooler", "no answer about the cooler");
        Refused(SpeedPlan(s, 3900, OcUnlock.None), "cooler", "not sure about the cooler");
        Refused(SpeedPlan(s, 4000, OcUnlock.Air), "cooler", "4000 MHz with an air cooler");
        var p = SpeedPlan(s, 3900, OcUnlock.Air);
        Check(!p.Refused && Writes(p, "OcTier=1", "OcTierBoard=4660"), "air: the profile and this board: " + p.Refusal);
        Check(p.OfferRestart && p.Undoable && p.Tune == null && p.TuneSteps.Count == 0, "the profile waits for a restart and sends nothing to the processor");
        Check(p.Effect == "at the next restart of Windows", "the profile applies at the next restart");
        Check(PlainPlan.Describe(p).Notes.Contains(Strings.T("speed.note.after-restart", 3900)), "the dialog says that the test comes after the restart");
        Check(!PlainPlan.AsksFirst(p), "the cooler was the whole question");
        // A smaller cooler than before: the saved graphics ceiling comes down with it. The card does not show that, so the app asks.
        var small = SpeedState(raw, OcUnlock.None, null, null);
        small.Parameters["DpmMaxMHz"] = 2300;
        var lower = SpeedPlan(small, 3700, OcUnlock.Air);
        Check(Writes(lower, "OcTier=1", "OcTierBoard=4660", "DpmMaxMHz=2200") && PlainPlan.AsksFirst(lower), "a saved ceiling of 2300 MHz comes down to 2200 MHz: " + lower.Refusal);
        Check(PlainPlan.Describe(lower).Notes.Contains(Strings.T("oc.note.lowered")), "the dialog says why the ceiling comes down");
        // The cooler that the person has is stored, not the least one for this speed.
        Check(Writes(SpeedPlan(s, 3700, OcUnlock.Liquid), "OcTier=2", "OcTierBoard=4660"), "a liquid cooler stays a liquid cooler");
        // Processor tuning off as well: one plan and one restart for both.
        s.Parameters["CpuTune"] = 0; s.Cpu = CpuFixture(CpuState.FlagValid);
        Check(Writes(SpeedPlan(s, 3900, OcUnlock.Air), "CpuTune=1", "OcTier=1", "OcTierBoard=4660"), "tuning off: one plan turns it on and stores the profile");

        // The profile is stored and this start does not run it yet: only the restart is missing.
        s = SpeedState(raw, OcUnlock.None, OcUnlock.Air, Board);
        v = CpuSpeed.View(s, 3900, null, TrialEnd.None);
        Check(v.Step == SpeedStep.Restart && v.ButtonEnabled && !v.AsksCooler, "the profile waits for the restart");
        Refused(SpeedPlan(s, 3900), "restart", "a stored profile before the restart");
        // It does not reach 4100 MHz, and it does not belong to another board.
        Check(CpuSpeed.View(s, 4100, null, TrialEnd.None).AsksCooler, "4100 MHz asks for the cooler again");
        s.Parameters["OcTierBoard"] = 0x9999;
        Check(CpuSpeed.View(s, 3900, null, TrialEnd.None).AsksCooler, "the profile of another board asks again");
        // The profile is stored and only processor tuning is off: no question.
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, CpuFixture(CpuState.FlagValid));
        s.Parameters["CpuTune"] = 0;
        v = CpuSpeed.View(s, 3900, null, TrialEnd.None);
        Check(v.Step == SpeedStep.Prepare && !v.AsksCooler, "only processor tuning is missing: no question about the cooler");
        Check(Writes(SpeedPlan(s, 3900), "CpuTune=1"), "only processor tuning is written");

        // The profile runs: one request with the clock and its voltage, as a trial.
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board);
        v = CpuSpeed.View(s, null, 3900, TrialEnd.None);
        Check(v.Pick == 3900 && v.Step == SpeedStep.Test && v.ButtonEnabled, "after the restart the card opens at the speed that waits for its test");
        p = SpeedPlan(s, 3900);
        Check(!p.Refused && p.Writes.Count == 0 && p.Tune != null && p.Tune.Kind == "cpu-trial" && p.Tune.MaxMHz == 3900 && p.Tune.UvSteps == 24 && p.Tune.TempC == null &&
            p.Tune.WindowMs == TunerPlan.DefaultWindowMs, "the test carries the clock and its voltage: " + p.Refusal);
        foreach (var mhz in CpuSpeed.Choices().Where(x => x > 3500 && x <= 3900))
            Check(SpeedPlan(s, mhz).Tune.UvSteps == OcUnlock.CpuMinUvSteps(mhz), mhz + " MHz travels with its own voltage");
        // A start whose processor has not answered yet: the reading comes first, in the same action.
        s.Cpu = CpuFixture(CpuState.FlagValid | CpuState.FlagTuneOn);
        p = SpeedPlan(s, 3900);
        Check(!p.Refused && p.Tune == null && p.TuneSteps.Select(t => t.Kind).SequenceEqual(new[] { "cpu-readback", "cpu-trial" }), "an unread processor is read first: " + p.Refusal);
        Check(p.TuneSteps.Last().UvSteps == 24 && p.TuneSteps.Last().WindowMs == TunerPlan.DefaultWindowMs, "the test after the reading is the same request");
        // One card and one stored profile, and the next step changes between the button and the plan. The person agreed to
        // the step of the button: getting ready for a restart is not a test, and a test is not getting ready.
        var ready = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, CpuFixture(CpuState.FlagValid));
        ready.Parameters["CpuTune"] = 0;
        var test = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board);
        var unread = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, CpuFixture(CpuState.FlagValid | CpuState.FlagTuneOn));
        Func<RecoverySnapshot, string> agreed = x => OcUnlock.Shown(SpeedPlan(x, 3900));
        Equal("00001234,CpuTune=1", agreed(ready), "the text of getting ready");
        Equal("00001234,cpu-trial=3900/24", agreed(test), "the text of the test");
        Equal(agreed(test), agreed(unread), "a reading before the test is the same test");
        foreach (var x in new[] { test, unread })
        {
            Check(OcUnlock.NotAsShown(SpeedPlan(x, 3900), agreed(ready)) != null, "get ready was shown, a test is next: the helper stops");
            Check(OcUnlock.NotAsShown(SpeedPlan(ready, 3900), agreed(x)) != null, "a test was shown, getting ready is next: the helper stops");
        }
        Func<RecoverySnapshot, SpeedStep, ActionPlan> button = (x, step) => TunePlan(CpuSpeed.Action, x,
            new Recovery.PlanArgs { CpuClock = 3900, Window = TunerPlan.DefaultWindowMs, Step = step });
        Check(!button(ready, SpeedStep.Prepare).Refused && !button(test, SpeedStep.Test).Refused && !button(unread, SpeedStep.Test).Refused, "the step of the button is the next step");
        foreach (var wrong in new[] { button(test, SpeedStep.Prepare), button(unread, SpeedStep.Prepare), button(ready, SpeedStep.Test) })
            Check(wrong.Refused && wrong.Writes.Count == 0 && wrong.Tune == null && wrong.TuneSteps.Count == 0 && PlainPlan.Refusal(wrong) == Strings.T("action.not-as-shown"),
                "another step than the one of the button: the window stops before it asks for permission");
        // Requests to the driver change no saved value: an empty backup would push the last real one out of "Undo".
        Check(p.OnlySteps, "a reading and a test save no backup");
        Check(!SpeedPlan(SpeedState(raw, OcUnlock.None, null, null), 3900, OcUnlock.Air).OnlySteps, "the profile of a cooler saves the old values");
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board);
        // The driver proves the processor on its own thread, so the reply to the first reading can come before the proof.
        var unproven = CpuFixture(CpuState.FlagValid | CpuState.FlagTuneOn);
        int reads = 0, slept = 0;
        var after = CpuTuning.AwaitProof(unproven, () => ++reads < 3 ? unproven : CpuFixture(), ms => slept += ms);
        Check(after.Has(CpuState.FlagQueue3Proven) && reads == 3 && slept == 3 * CpuTuning.ProofPollMs, "the proof of the driver's thread is waited for: " + reads);
        reads = 0;
        CpuTuning.AwaitProof(CpuFixture(), () => { reads++; return null; }, ms => { });
        Equal(0, reads, "a reply with the proof needs no wait");
        slept = 0;
        after = CpuTuning.AwaitProof(unproven, () => null, ms => slept += ms);
        Check(!after.Has(CpuState.FlagQueue3Proven) && slept == CpuTuning.ProofLimitMs, "without a proof the wait ends: " + slept);
        // Too hot: the driver would refuse, so the plan says it in words a person can act on.
        s.Dpm.TemperatureMc = CpuSpeed.HotMc;
        Refused(SpeedPlan(s, 3900), "too hot", "a hot processor");
        Check(PlainPlan.Refusal(SpeedPlan(s, 3900)).Contains("cooler"), "the refusal says to wait");
        s.Dpm.TemperatureMc = CpuSpeed.HotMc - 1;
        Check(!SpeedPlan(s, 3900).Refused, "just below the hot limit the test runs");
        // Speeds that the card does not offer.
        foreach (var bad in new uint[] { 0, 3400, 3500, 3650, 4200 }) Refused(SpeedPlan(s, bad), "not a speed", bad + " MHz");

        // A trial runs: keep or go back, and nothing else.
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, SpeedCpu(3900, 24, CpuState.FlagOnTrial));
        s.Cpu.TrialRemainingMs = 90000;
        v = CpuSpeed.View(s, 3700, null, TrialEnd.None);
        Check(v.OnTrial && v.Pick == 3900 && v.KeepEnabled && v.StopEnabled && !v.ButtonEnabled, "a running test: keep it or go back");
        Equal(Strings.T("speed.now", 3900u), v.Needs, "a running test: the card names the speed that runs");
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, SpeedCpu(3650, 20, CpuState.FlagOnTrial));
        v = CpuSpeed.View(s, null, null, TrialEnd.None);
        Equal(Strings.T("speed.now.own", 3650u, 20u), v.Needs, "a test of a person's own values: not called the standard speed");
        Check(!TunePlan("cpu-keep", s).Refused && !TunePlan("cpu-stop", s).Refused, "both plans stand");
        // Kept: in use at every start, and the standard speed is one step back.
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, SpeedCpu(3900, 24, CpuState.FlagStored));
        v = CpuSpeed.View(s, null, null, TrialEnd.Kept);
        Check(v.Pick == 3900 && v.Step == SpeedStep.InUse && v.Status.Contains("3900") && v.OutcomeGood && v.Outcome != null, "kept: 3900 MHz is in use");
        v = CpuSpeed.View(s, 3500, null, TrialEnd.None);
        Check(v.Step == SpeedStep.Standard && v.ButtonEnabled && !TunePlan("cpu-reset", s).Refused, "the way back to the standard speed");
        Refused(SpeedPlan(s, 3900), "already", "the speed in use");
        // A lower speed takes less undervolt with it, so the deep value of the faster one does not stay behind.
        Check(SpeedPlan(s, 3700).Tune.UvSteps == 16, "3700 MHz after 3900 MHz: 16 steps");
        // A person's own temperature limit goes back with the standard speed; the card says so before the click.
        s.Cpu.AppliedTempC = CpuTuning.DefaultTempC - 2;
        Check(CpuSpeed.View(s, 3500, null, TrialEnd.None).Next.Contains(CpuTuning.DefaultTempC.ToString()), "an own temperature limit goes back too, and the card says so");

        // Own values of the advanced card are not one of the speeds: the card says so and picks nothing for the person.
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board, SpeedCpu(3650, 20, CpuState.FlagStored));
        v = CpuSpeed.View(s, null, null, TrialEnd.None);
        Check(CpuSpeed.InForce(s.Cpu) == null && v.Status.Contains("3650") && v.Step == SpeedStep.Standard, "own settings are named, not hidden: " + v.Status);
        // The tier went away after an unexpected stop: the card says why.
        s = SpeedState(raw, OcUnlock.None, null, null);
        s.Parameters[OcUnlock.LastReasonName] = OcUnlock.ReasonUncleanStop;
        Equal(Strings.T("oc.state.unclean"), CpuSpeed.View(s, 3900, null, TrialEnd.None).ProfileNote, "an unexpected stop is named");

        // The button and its plan agree in every state: tier now, tier stored, tuning, reading, speed in force, pick.
        int states = 0;
        foreach (uint now in new[] { OcUnlock.None, OcUnlock.Air, OcUnlock.Liquid })
        foreach (uint? stored in new uint?[] { null, OcUnlock.Air, OcUnlock.Liquid })
        foreach (bool on in new[] { true, false })
        foreach (long tune in new long[] { 0, 1 })
        foreach (bool read in new[] { true, false })
        foreach (uint applied in new uint[] { 0, 3900 })
        {
            if (applied != 0 && (now == OcUnlock.None || !on)) continue;
            var u = SpeedCpu(applied, applied == 0 ? 0 : 24u, applied == 0 ? 0 : CpuState.FlagStored);
            if (!on) u.Flags &= ~CpuState.FlagTuneOn;
            if (!read) u.Flags &= ~CpuState.FlagQueue3Proven;
            s = SpeedState(raw, now, stored, stored == null ? (uint?)null : Board, u);
            s.Parameters["CpuTune"] = tune;
            foreach (var mhz in CpuSpeed.Choices())
            {
                states++;
                v = CpuSpeed.View(s, mhz, null, TrialEnd.None);
                string where = "now " + now + " stored " + stored + " on " + on + " tune " + tune + " read " + read + " applied " + applied + " pick " + mhz + ": " + v.Step;
                var plan = mhz == CpuSpeed.Standard ? null : SpeedPlan(s, mhz, v.AsksCooler ? (uint?)CpuSpeed.CoolerFor(mhz) : null);
                switch (v.Step)
                {
                    case SpeedStep.Prepare: Check(!plan.Refused && plan.Writes.Count > 0 && plan.OfferRestart && plan.TuneSteps.Count == 0 && plan.Tune == null, where + " / " + plan.Refusal); break;
                    case SpeedStep.Test: Check(!plan.Refused && plan.Writes.Count == 0 && !plan.OfferRestart && (plan.Tune != null || plan.TuneSteps.Count == 2), where + " / " + plan.Refusal); break;
                    case SpeedStep.Restart: Check(plan.Refused && plan.Refusal.Contains("restart"), where); break;
                    case SpeedStep.InUse: Check(!v.ButtonEnabled && (plan == null || plan.Refused), where); break;
                    case SpeedStep.Standard: Check(mhz == CpuSpeed.Standard && v.ButtonEnabled == (read && on), where); break;
                }
            }
        }
        Check(states > 300, "the walk covers the states: " + states);

        Check(BoardCapabilities.ActionPermission(CpuSpeed.Action) == (BoardCapabilities.Gpu | BoardCapabilities.Cpu), "the action stores the cooler profile, so it needs the graphics and processor controls");

        // The speed that waits for its test: the app's own note, removed when it is not needed.
        var store = new MemoryPrefStore();
        var prefs = new AppPrefs(store);
        Check(prefs.CpuSpeedWanted == null && store.Writes == 0, "no speed waits");
        prefs.CpuSpeedWanted = 3900;
        Check(prefs.CpuSpeedWanted == 3900 && store.Writes == 1, "3900 MHz waits");
        prefs.CpuSpeedWanted = null; prefs.CpuSpeedWanted = null;
        Check(prefs.CpuSpeedWanted == null && store.Writes == 2, "the note is removed once");
        s = SpeedState(raw, OcUnlock.Air, OcUnlock.Air, Board);
        Equal(3500u, CpuSpeed.View(s, null, 1234, TrialEnd.None).Pick, "a note that is not a speed is ignored");

        foreach (var lang in Strings.Languages)
        {
            Strings.Language = lang;
            foreach (var step in new uint[] { 3500, 3700, 3900, 4000 })
            {
                v = CpuSpeed.View(s, step, null, TrialEnd.None);
                var texts = new List<string> { v.Status, v.Needs, v.Next, v.Button }.Where(x => x != null).ToList();
                Check(texts.Count >= 3 && texts.All(x => !x.StartsWith("[", StringComparison.Ordinal)), lang + " " + step + ": every text exists");
                Check(!PlainWords.Findings(texts).Any(), "G-NOINT: " + lang + " " + step);
            }
        }
        Strings.Language = "en";
        BoardCapabilities.Replace(fixture);
    }
}
