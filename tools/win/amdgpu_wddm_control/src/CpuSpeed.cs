// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The "Processor speed" card: a person picks one speed, and the app finds the rest (docs/design/tuner.md, "Processor
// speed"). Each speed above the standard one needs a cooler profile (OcUnlock.cs) and an undervolt; both come from the
// driver's own tables. No WinForms here: MainForm.CpuSpeed.cs draws the view, TunerPlan.cs plans the cpu-clock action,
// and both ask Next below for the step, so the button and its plan cannot disagree.
//
//   pick a speed -> Prepare (cooler question, profile, restart) -> Restart -> Test (clock and undervolt) -> keep
//
// The expert values (own undervolt, 50 MHz steps, speeds below the standard one) stay on the processor card.
using System;
using System.Collections.Generic;
using System.Linq;

namespace AmdgpuWddmControl
{
    // What has to happen next for the picked speed.
    public enum SpeedStep { InUse, Standard, Prepare, Restart, Test }

    public sealed class CpuSpeedView
    {
        public TuneCard Card;                   // NotInstalled, NoReading or Ready
        public uint[] Choices;
        public uint Pick;
        public SpeedStep Step;
        public string Status, Needs, Next, Button, ProfileNote, GuardNote, RevertOwed, Outcome;
        public bool StatusWarn, OutcomeGood, OnTrial, AsksCooler;
        public bool ButtonEnabled, KeepEnabled, StopEnabled;
    }

    public static class CpuSpeed
    {
        public const string Action = "cpu-clock";
        // BC250_CLOCK_HOT_MC: at or above it the driver refuses every change that does not cool the part.
        public const int HotMc = 87000;
        const uint StepMHz = 100;               // one undervolt value of the driver's table for each 100 MHz

        public static uint Standard { get { return OcUnlock.CpuMaxMHz(OcUnlock.None); } }

        // The standard speed, then every 100 MHz to the top of the best cooler. Empty: this board takes no profile.
        public static uint[] Choices()
        {
            var v = new List<uint>();
            if (OcUnlock.Available)
                for (uint mhz = Standard; mhz <= OcUnlock.CpuMaxMHz(OcUnlock.Liquid); mhz += StepMHz) v.Add(mhz);
            return v.ToArray();
        }

        public static uint CoolerFor(uint mhz)
        {
            return mhz <= Standard ? OcUnlock.None : mhz <= OcUnlock.CpuMaxMHz(OcUnlock.Air) ? OcUnlock.Air : OcUnlock.Liquid;
        }

        // The speed in force, or null when the values are a person's own and not one of the choices.
        public static uint? InForce(CpuState u)
        {
            uint mhz = u.AppliedMaxMHz != 0 ? u.AppliedMaxMHz : Standard;
            return Choices().Contains(mhz) && u.AppliedUvSteps == OcUnlock.CpuMinUvSteps(mhz) ? (uint?)mhz : null;
        }

        // The stored profile belongs to this board and reaches the speed.
        public static bool CoolerStored(RecoverySnapshot s, uint mhz)
        {
            uint? tier = s.P(OcUnlock.TierName);
            return tier != null && OcUnlock.IsTier(tier.Value) && s.P(OcUnlock.BoardName) == OcUnlock.Board && OcUnlock.CpuMaxMHz(tier.Value) >= mhz;
        }

        public static SpeedStep Next(RecoverySnapshot s, uint mhz)
        {
            var u = s.Cpu;
            if (InForce(u) == mhz) return SpeedStep.InUse;
            if (mhz <= Standard) return SpeedStep.Standard;
            if (u.Has(CpuState.FlagTuneOn) && OcUnlock.CpuMaxMHz(OcUnlock.Effective) >= mhz) return SpeedStep.Test;
            return CoolerStored(s, mhz) && s.P("CpuTune") == 1 ? SpeedStep.Restart : SpeedStep.Prepare;
        }

        // pick: what the person selected on the card. wanted: the speed that waited for a restart (AppPrefs). Null: this
        // board has no such card.
        public static CpuSpeedView View(RecoverySnapshot s, uint? pick, uint? wanted, TrialEnd end)
        {
            var v = new CpuSpeedView { Choices = Choices() };
            if (v.Choices.Length == 0) return null;
            if (!s.DriverInstalled) { v.Card = TuneCard.NotInstalled; return v; }
            var u = s.Cpu;
            if (u == null || !u.Has(CpuState.FlagValid)) { v.Card = TuneCard.NoReading; return v; }
            v.Card = TuneCard.Ready;
            uint? now = InForce(u);
            v.OnTrial = u.Has(CpuState.FlagOnTrial);
            uint? chosen = v.OnTrial ? now : pick ?? wanted;
            v.Pick = chosen != null && v.Choices.Contains(chosen.Value) ? chosen.Value : now ?? Standard;
            v.Step = Next(s, v.Pick);

            string runs = now == null ? Strings.T("speed.now.own", u.AppliedMaxMHz != 0 ? u.AppliedMaxMHz : Standard, u.AppliedUvSteps)
                : Strings.T(now == Standard ? "speed.now.standard" : "speed.now", now);
            v.Status = v.OnTrial ? Strings.T("graphics.tuning.running", Tuner.Countdown(u.TrialRemainingMs)) : runs;
            v.StatusWarn = v.OnTrial;
            if (u.Has(CpuState.FlagRevertOwed)) v.RevertOwed = Strings.T("graphics.cpu.revert-owed");
            v.GuardNote = TunerView.CpuGuardNote(s.P("CpuLastReason"));
            if (!v.OnTrial && pick == null) { v.Outcome = TunerView.EndText(end, true); v.OutcomeGood = end == TrialEnd.Kept; }

            bool free = !v.OnTrial && !u.Has(CpuState.FlagBusy);
            if (v.OnTrial)
            {
                v.KeepEnabled = v.StopEnabled = u.Has(CpuState.FlagQueue3Proven) && !u.Has(CpuState.FlagBusy);
                v.Needs = runs;
                v.Next = Strings.T("graphics.tuning.unsaved");
                return v;
            }
            uint cooler = CoolerFor(v.Pick);
            v.Needs = cooler == OcUnlock.None ? Strings.T("speed.needs.standard")
                : Strings.T(cooler == OcUnlock.Air ? "speed.needs.air" : "speed.needs.liquid", v.Pick, OcUnlock.CpuMinUvSteps(v.Pick));
            switch (v.Step)
            {
                case SpeedStep.InUse:
                    v.Next = Strings.T("speed.next.in-use");
                    break;
                case SpeedStep.Standard:
                    // The reset takes the whole processor set back, so an own temperature limit is named before it goes.
                    v.Next = u.AppliedTempC != 0 && u.AppliedTempC != CpuTuning.DefaultTempC ? Strings.T("speed.next.standard.limit", CpuTuning.DefaultTempC) : Strings.T("speed.next.standard");
                    v.Button = Strings.T("speed.button.standard");
                    v.ButtonEnabled = free && u.Has(CpuState.FlagTuneOn) && u.Has(CpuState.FlagQueue3Proven);
                    break;
                case SpeedStep.Prepare:
                    v.AsksCooler = !CoolerStored(s, v.Pick);
                    v.ProfileNote = OcUnlock.ProblemText(s.P(OcUnlock.LastReasonName));
                    v.Next = Strings.T(v.AsksCooler ? "speed.next.prepare" : "speed.next.prepare.no-question");
                    v.Button = Strings.T("speed.button.prepare", v.Pick);
                    v.ButtonEnabled = free;
                    break;
                case SpeedStep.Restart:
                    v.Next = Strings.T("speed.next.restart");
                    v.Button = Strings.T("status.action.restart");
                    v.ButtonEnabled = free;
                    break;
                case SpeedStep.Test:
                    v.Next = Strings.T("speed.next.test", TunerPlan.DefaultWindowMs / 60000);
                    v.Button = Strings.T("speed.button.test", v.Pick);
                    v.ButtonEnabled = free;
                    break;
            }
            return v;
        }
    }
}
