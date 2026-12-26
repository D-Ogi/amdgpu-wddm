// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The planned actions of the tuning page: the GPU voltage curve and the processor settings. One place for every
// refusal, so the window and the elevated helper refuse for the same reason, and the dialog can show what is about
// to happen before anything is sent (Recovery.Plan calls Fill).
//
// Two things make these actions different from the rest of this application:
//   - Only "turn processor tuning on" and the first step of a processor speed write the registry. The others send one
//     escape, and the driver owns the trial window and the revert. No tuning value survives a restart until a Keep,
//     which is also the only step that stores one.
//   - Their bounds are the driver's bounds. This file refuses early for the message; the driver refuses again and is
//     the authority (docs/design/tuner.md, driver/shim/bc250_clock.c, driver/shim/include/bc250_cpu.h).
//
// Title, Change, Effect, Notes and Refusal are English: they go to the log, the dry run and the support report. What
// a person reads is Preview and PlainRefusal, which are translated (G-NOINT: no internals in either).
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;

namespace AmdgpuWddmControl
{
    // What one tuning action asks the driver for. Kind is the escape operation; the helper sends exactly this.
    public sealed class TuneRequest
    {
        public string Kind;                     // curve-trial, curve-keep, curve-stop, curve-reset,
                                                // cpu-readback, cpu-trial, cpu-keep, cpu-stop, cpu-reset, core-mask
        public uint[] Mv;                       // curve-trial: the 11 values
        public uint WindowMs;                   // curve-trial, cpu-trial: 0 = the driver's own window
        public uint? MaxMHz, UvSteps, TempC;    // cpu-trial: what it carries, each one optional
        public uint CoreMask;                   // core-mask
        public uint FanProfile;                 // fan-curve: enum bc250_fan_profile (FanState.Profile*)
        public uint[] FanC, FanPct;             // fan-curve with the custom profile: the points
        public uint FixedPct, LeaseMs, TestMs;  // fan-fixed: the duty, the lease, and how long the helper holds it
        public TuneRequest Then;                // fan-fixed: what the helper sends when the test ends
    }

    public static class TunerPlan
    {
        // The window the application asks for. Long enough that a person can read the result and press Keep with a
        // second administrator prompt in between, and well inside the driver's own 10 s to 180 s.
        public const uint DefaultWindowMs = 120000;
        public const uint MinWindowMs = 10000, MaxWindowMs = 180000;

        public static readonly string[] Actions = { "tune-trial", "tune-keep", "tune-stop", "tune-reset",
            "cpu-enable", "cpu-disable", "cpu-readback", "cpu-trial", "cpu-keep", "cpu-stop", "cpu-reset", "core-mask", CpuSpeed.Action };

        public static bool Owns(string action) { return Actions.Contains(action); }

        // The 11 values as the command line carries them: "820,835,...". Null when the text is not 11 numbers in the
        // admitted range, so a malformed argument is a refusal and never a partial curve.
        public static uint[] ParseCurve(string text)
        {
            if (text == null) return null;
            var parts = text.Split(',');
            if (parts.Length != Tuner.Points) return null;
            var mv = new uint[Tuner.Points];
            for (int i = 0; i < parts.Length; i++)
            {
                uint v;
                if (!uint.TryParse(parts[i], NumberStyles.None, CultureInfo.InvariantCulture, out v)) return null;
                if (v < Tuner.FloorMv || v > Tuner.CeilingMv) return null;
                mv[i] = v;
            }
            return mv;
        }

        public static string CurveText(uint[] mv)
        {
            return mv == null ? null : string.Join(",", mv.Select(v => v.ToString(CultureInfo.InvariantCulture)));
        }

        // Checks the driver's post-op curve reply against what the action asked for (RecoveryActions.RunCurve).
        // driver/kmd/dpm.c clears FlagStored whenever the kept curve equals the default table line (FlagDefault),
        // so curve-keep accepts FlagDefault as well as FlagStored provided Keeps actually advanced.
        public static string VerifyCurveResult(string kind, TuneRequest t, CurveState before, CurveState c)
        {
            if (c == null) return "no voltage-curve reply";
            switch (kind)
            {
                case "curve-trial":
                    if (!c.Has(CurveState.FlagOnTrial)) return "no trial is running after the request";
                    if (t != null && CurveText(c.Candidate) != CurveText(t.Mv)) return "the driver put another curve on trial: " + CurveText(c.Candidate);
                    return null;
                case "curve-keep":
                    if (c.Has(CurveState.FlagOnTrial) ||
                        (!c.Has(CurveState.FlagStored) && !c.Has(CurveState.FlagDefault)) ||
                        (before != null && c.Keeps <= before.Keeps))
                        return "the curve was not stored";
                    return null;
                case "curve-stop":
                    if (c.Has(CurveState.FlagOnTrial)) return "the trial is still running";
                    return null;
                default:
                    if (c.Has(CurveState.FlagStored) || c.Has(CurveState.FlagOnTrial)) return "a stored curve is still there";
                    return null;
            }
        }

        // One refusal in both languages at once: the English sentence is the return value (log, support report), the
        // translated one goes into the plan for the dialog.
        static string No(ActionPlan p, string english, string plainId, params object[] a)
        {
            p.PlainRefusal = Strings.T(plainId, a);
            return english;
        }

        static uint Seconds(uint ms) { return (ms + 999) / 1000; }

        // Fills the plan for one of these actions. The return value is the refusal, or null when the plan stands.
        public static string Fill(string action, RecoverySnapshot s, Recovery.PlanArgs more, ActionPlan p)
        {
            more = more ?? new Recovery.PlanArgs();
            p.Undoable = false;                 // a trial is undone by its own window, not by a backup
            p.Effect = "at once";
            switch (action)
            {
                case "cpu-enable":
                case "cpu-disable":
                    return Enable(action == "cpu-enable", s, p);
                case "tune-trial":
                case "tune-keep":
                case "tune-stop":
                case "tune-reset":
                    return Curve(action, s, more, p);
                case CpuSpeed.Action:
                    return Speed(s, more, p);
                default:
                    return Cpu(action, s, more, p);
            }
        }

        // The one registry switch of this page: the processor surface is off per machine until somebody turns it on,
        // and the driver reads it at the next start. Everything else on the processor card needs it on.
        static string Enable(bool on, RecoverySnapshot s, ActionPlan p)
        {
            p.Title = on ? "Turn processor tuning on" : "Turn processor tuning off";
            p.Change = on ? "the driver takes the processor surface at its next start"
                : "the driver leaves the processor alone from its next start";
            p.Effect = "at the next restart of Windows";
            p.Undoable = true;
            long now;
            bool stored = s.Parameters != null && s.Parameters.TryGetValue("CpuTune", out now) && now == 1;
            if (on == stored)
                return No(p, on ? "Processor tuning is on already." : "Processor tuning is off already.",
                    on ? "tuner.refuse.cpu-enable-already" : "tuner.refuse.cpu-disable-already");
            if (on) p.Writes.Add(RegWrite.Dword(Recovery.ParametersPath, "CpuTune", 1));
            else p.Writes.Add(RegWrite.Dword(Recovery.ParametersPath, "CpuTune", 0));
            p.Preview.Add(Strings.T(on ? "plan.line.cpu-tune-on" : "plan.line.cpu-tune-off"));
            if (on) p.Notes.Add("The processor numbers come from community reports and are measured by nobody on this part. "
                + "Every change is then a trial that the driver reverts by itself.");
            p.OfferRestart = true;
            return null;
        }

        static string Curve(string action, RecoverySnapshot s, Recovery.PlanArgs more, ActionPlan p)
        {
            var c = s.Curve;
            p.Title = action == "tune-trial" ? "Try a voltage curve" : action == "tune-keep" ? "Keep the voltage curve"
                : action == "tune-stop" ? "End the voltage trial" : "Back to the default voltage curve";
            if (!s.DriverRunning) return No(p, "The graphics driver is not running.", "tuner.refuse.not-running");
            if (c == null) return No(p, "The driver did not answer the curve read.", "tuner.refuse.no-read");
            if (!c.Has(CurveState.FlagValid)) return No(p, "This driver start does not carry the curve surface.", "tuner.refuse.not-valid");
            if (!c.Has(CurveState.FlagGoverning)) return No(p, "The driver does not govern the clock in this start.", "tuner.refuse.not-governing");
            var request = new TuneRequest { Kind = action == "tune-trial" ? "curve-trial" : action == "tune-keep" ? "curve-keep"
                : action == "tune-stop" ? "curve-stop" : "curve-reset" };
            switch (action)
            {
                case "tune-trial":
                    var mv = ParseCurve(more.Curve);
                    if (mv == null) return No(p, "The curve is not 11 values in the admitted range.", "tuner.refuse.bad-values");
                    int level;
                    var error = Tuner.Check(mv, c.Floor, out level);
                    if (error != CurveError.Ok)
                    {
                        uint mhz = c.FirstMHz + (uint)Math.Max(0, level) * c.StepMHz;
                        p.PlainRefusal = Tuner.ErrorText(error, mhz);
                        return "The curve breaks rule " + error + " at " + mhz + " MHz.";
                    }
                    if (!mv.Where((v, i) => v != c.Active[i]).Any())
                        return No(p, "That curve is the one in use.", "tuner.refuse.same");
                    request.Mv = mv;
                    request.WindowMs = more.Window ?? DefaultWindowMs;
                    if (request.WindowMs < MinWindowMs || request.WindowMs > MaxWindowMs)
                        return No(p, "The trial window must be " + MinWindowMs + " to " + MaxWindowMs + " ms.", "tuner.refuse.bad-window");
                    p.Change = "the driver applies the curve for " + Seconds(request.WindowMs)
                        + " s and reverts it by itself unless it is kept";
                    p.Preview.Add(Summary(mv, c.Default));
                    p.Preview.Add(Strings.T("tuner.curve.preview.revert", Seconds(request.WindowMs)));
                    p.Notes.Add("A voltage that is too low shows as a hang or a reset under load, not as a refusal. "
                        + "The driver reverts the curve when the window passes, and after a reset the stored curve comes back.");
                    p.PlainNotes.Add(Strings.T("tuner.note.curve-risk"));
                    break;
                case "tune-keep":
                    if (!c.Has(CurveState.FlagOnTrial)) return No(p, "No curve trial is running.", "tuner.refuse.no-trial");
                    // A curve the governor has not put into the chip has proved nothing, and storing it would run
                    // it at every later start. The driver refuses the same case with CurveError.Untried.
                    if (!c.Has(CurveState.FlagApplied))
                        return No(p, "The governor has not applied the candidate yet.", "tuner.refuse.curve-not-applied");
                    p.Change = "the curve on trial is stored and used at every start";
                    p.Preview.Add(Summary(c.Candidate, c.Default));
                    p.Preview.Add(Strings.T("tuner.curve.preview.keep"));
                    p.Notes.Add("The next start marks the curve pending, and the start after it confirms. "
                        + "A start that does not reach the mark falls back to the default curve.");
                    break;
                case "tune-stop":
                    if (!c.Has(CurveState.FlagOnTrial)) return No(p, "No curve trial is running.", "tuner.refuse.no-trial");
                    p.Change = "the trial ends now and the stored curve comes back";
                    p.Preview.Add(Summary(c.Stored, c.Default));
                    break;
                default:
                    if (c.Has(CurveState.FlagDefault) && !c.Has(CurveState.FlagStored) && !c.Has(CurveState.FlagOnTrial))
                        return No(p, "The default curve is in use already.", "tuner.refuse.already-default");
                    p.Change = "the stored curve is removed and the table's own line comes back";
                    p.Preview.Add(Summary(c.Default, c.Default));
                    break;
            }
            p.Tune = request;
            return null;
        }

        // Above the standard limit the driver enforces bc250_oc_cpu_min_uv_steps at two stages: driver/kmd/cpu.c checks
        // the raw escape request with bc250_cpu_settings_check_ex before bc250_cpu_plan_ex merges unedited fields from
        // what is applied and checks the merged state again. Both TunerPlan.Cpu and TunerView.Cpu call this so the
        // button state and refusal rule cannot drift; TunerPlan.Cpu also forwards u.AppliedUvSteps when only the clock
        // is edited above the standard limit so the first-stage raw-request check passes without a redundant UV write.
        public static bool CpuNeedsUndervolt(CpuState u, uint? clockEdit, uint? uvEdit, out uint clock, out uint need)
        {
            clock = clockEdit ?? (u != null ? u.AppliedMaxMHz : 0u);
            need = 0;
            if (OcUnlock.Effective == OcUnlock.None || clock <= OcUnlock.CpuMaxMHz(OcUnlock.None)) return false;
            need = OcUnlock.CpuMinUvSteps(clock);
            uint effectiveUv = uvEdit ?? (u != null ? u.AppliedUvSteps : 0u);
            return effectiveUv < need;
        }

        // One processor speed from the "Processor speed" card (CpuSpeed.cs), which decides the step. The first step
        // stores what a driver start has to read: the switch of processor tuning and the cooler profile. The second one
        // is a trial of the clock together with the undervolt of the driver's table: no plan here carries one alone.
        static string Speed(RecoverySnapshot s, Recovery.PlanArgs more, ActionPlan p)
        {
            p.Title = "Set the processor speed";
            uint mhz = more.CpuClock ?? 0;
            if (mhz <= CpuSpeed.Standard || !CpuSpeed.Choices().Contains(mhz))
                return No(p, mhz + " MHz is not a speed of this list.", "tuner.refuse.cpu-bad-clock", CpuSpeed.Standard, OcUnlock.CpuMaxMHz(OcUnlock.Liquid));
            if (s.Cpu == null) return No(p, "The driver did not answer the processor read.", "tuner.refuse.no-read");
            switch (CpuSpeed.Next(s, mhz))
            {
                case SpeedStep.InUse:
                    return No(p, "The processor has this speed already.", "speed.next.in-use");
                case SpeedStep.Restart:
                    return No(p, "The profile for this speed waits for a restart of Windows.", "speed.next.restart");
                case SpeedStep.Prepare:
                    bool stored = CpuSpeed.CoolerStored(s, mhz);
                    if (!stored && (more.OcTier == null || !OcUnlock.IsTier(more.OcTier.Value) || OcUnlock.CpuMaxMHz(more.OcTier.Value) < mhz))
                        return No(p, "The cooler given is not enough for " + mhz + " MHz.", CpuSpeed.CoolerFor(mhz) == OcUnlock.Liquid ? "oc.q.needs-liquid" : "oc.q.needs-air", mhz);
                    if (s.P("CpuTune") != 1) p.Writes.Add(RegWrite.Dword(Recovery.ParametersPath, "CpuTune", 1));
                    if (!stored)
                        p.Writes.AddRange(OcUnlock.PlanWrites(s.P(OcUnlock.TierName), s.P(OcUnlock.BoardName), s.P("DpmMaxMHz"), more.OcTier.Value, OcUnlock.Board,
                            s.P(OcUnlock.CpuMaxName), s.P(OcUnlock.CpuUvName)));
                    p.Change = "the driver admits " + mhz + " MHz from its next start; the trial of the speed comes after it";
                    p.Effect = "at the next restart of Windows";
                    p.Undoable = true;
                    p.OfferRestart = true;
                    p.PlainNotes.Add(Strings.T("speed.note.after-restart", mhz));
                    return null;
            }
            // The driver refuses a step that does not cool a hot part, and its answer would reach the person as a
            // failure without a reason.
            if (s.Dpm != null && s.Dpm.Has(DpmState.FlagTemperature) && s.Dpm.TemperatureMc >= CpuSpeed.HotMc)
                return No(p, "The part is too hot for another processor speed.", "tuner.refuse.speed-hot", s.Dpm.TemperatureMc / 1000);
            bool read = s.Cpu.Has(CpuState.FlagQueue3Proven);
            var why = Cpu("cpu-trial", s, new Recovery.PlanArgs { CpuClock = mhz, CpuUv = OcUnlock.CpuMinUvSteps(mhz), Window = more.Window }, p, !read);
            if (why != null || read) return why;
            p.TuneSteps.Add(new TuneRequest { Kind = "cpu-readback" });
            p.TuneSteps.Add(p.Tune);
            p.Tune = null;
            return null;
        }

        // readsFirst: the plan of the caller sends the readback before this request.
        static string Cpu(string action, RecoverySnapshot s, Recovery.PlanArgs more, ActionPlan p, bool readsFirst = false)
        {
            var u = s.Cpu;
            p.Title = action == "cpu-readback" ? "Read the processor" : action == "cpu-trial" ? "Try processor settings"
                : action == "cpu-keep" ? "Keep the processor settings" : action == "cpu-stop" ? "End the processor trial"
                : action == "core-mask" ? "Change the core count" : "Back to the default processor settings";
            if (!s.DriverRunning) return No(p, "The graphics driver is not running.", "tuner.refuse.not-running");
            if (u == null) return No(p, "The driver did not answer the processor read.", "tuner.refuse.no-read");
            if (!u.Has(CpuState.FlagValid)) return No(p, "This driver start does not carry the processor surface.", "tuner.refuse.not-valid");
            if (!u.Has(CpuState.FlagTuneOn)) return No(p, "Processor tuning is off in this start.", "tuner.refuse.cpu-off");
            if (u.Has(CpuState.FlagBusy)) return No(p, "The processor surface is busy with another request.", "tuner.refuse.cpu-busy");
            var request = new TuneRequest { Kind = action == "cpu-readback" ? "cpu-readback" : action == "cpu-trial" ? "cpu-trial"
                : action == "cpu-keep" ? "cpu-keep" : action == "cpu-stop" ? "cpu-stop" : action == "core-mask" ? "core-mask" : "cpu-reset" };
            // Nothing is sent to the processor's own mailbox queue until one readback has answered on this start: the
            // queue is a community report, so the window proves it before it writes (docs/design/tuner.md).
            if (action != "cpu-readback" && !readsFirst && !u.Has(CpuState.FlagQueue3Proven))
                return No(p, "The processor surface has not answered a readback on this start.", "tuner.refuse.cpu-not-proven");
            switch (action)
            {
                case "cpu-readback":
                    p.Change = "the driver reads the processor's voltage, clock and temperature cap";
                    p.Preview.Add(Strings.T("tuner.cpu.preview.readback"));
                    break;
                case "cpu-trial":
                    if (more.CpuClock == null && more.CpuUv == null && more.CpuTemp == null)
                        return No(p, "The request carries no processor value.", "tuner.refuse.cpu-nothing");
                    if (more.CpuClock != null && !CpuTuning.ValidClock(more.CpuClock.Value))
                        return No(p, "The processor clock must be " + CpuTuning.MinMHz + " to " + CpuTuning.MaxMHz
                            + " MHz on the " + CpuTuning.ClockStepMHz + " MHz grid.", "tuner.refuse.cpu-bad-clock", CpuTuning.MinMHz, CpuTuning.MaxMHz);
                    if (more.CpuUv != null && !CpuTuning.ValidSteps(more.CpuUv.Value))
                        return No(p, "The undervolt must be " + CpuTuning.MaxSteps + " steps or fewer.",
                            "tuner.refuse.cpu-bad-uv", CpuTuning.MaxSteps);
                    // Above the standard limit both the raw escape check (driver/kmd/cpu.c) and the merged plan check
                    // (bc250_cpu_plan_ex) require at least bc250_oc_cpu_min_uv_steps for the effective clock.
                    uint needClock, needUv;
                    if (CpuNeedsUndervolt(u, more.CpuClock, more.CpuUv, out needClock, out needUv))
                        return No(p, "A processor clock of " + needClock + " MHz needs an undervolt of at least "
                            + needUv + " steps.", "tuner.refuse.cpu-needs-uv", needClock, needUv);
                    if (more.CpuTemp != null && !CpuTuning.ValidTemp(more.CpuTemp.Value))
                        return No(p, "The processor temperature cap must be " + CpuTuning.MinTempC + " to "
                            + CpuTuning.MaxTempC + " C.", "tuner.refuse.cpu-bad-temp", CpuTuning.MinTempC, CpuTuning.MaxTempC);
                    // When only an OC clock is edited while an adequate undervolt is already applied, carry that
                    // undervolt in the escape so cpu.c's raw bc250_cpu_settings_check_ex passes; bc250_cpu_plan_ex
                    // sees from->uv_steps == want.uv_steps and emits no redundant mailbox write.
                    uint? sendUv = more.CpuUv;
                    if (sendUv == null && more.CpuClock != null && OcUnlock.Effective != OcUnlock.None &&
                        more.CpuClock.Value > OcUnlock.CpuMaxMHz(OcUnlock.None))
                        sendUv = u.AppliedUvSteps;
                    request.MaxMHz = more.CpuClock; request.UvSteps = sendUv; request.TempC = more.CpuTemp;
                    request.WindowMs = more.Window ?? DefaultWindowMs;
                    if (request.WindowMs < MinWindowMs || request.WindowMs > MaxWindowMs)
                        return No(p, "The trial window must be " + MinWindowMs + " to " + MaxWindowMs + " ms.", "tuner.refuse.bad-window");
                    p.Change = "the driver applies " + Given(request) + " for " + Seconds(request.WindowMs)
                        + " s and reverts by itself unless it is kept";
                    if (more.CpuClock != null) p.Preview.Add(Strings.T("tuner.cpu.preview.clock", more.CpuClock.Value));
                    if (more.CpuUv != null) p.Preview.Add(Strings.T("tuner.cpu.preview.uv", more.CpuUv.Value));
                    if (more.CpuTemp != null) p.Preview.Add(Strings.T("tuner.cpu.preview.temp", more.CpuTemp.Value));
                    p.Preview.Add(Strings.T("tuner.curve.preview.revert", Seconds(request.WindowMs)));
                    p.Notes.Add("Every bound here is a community report, measured by nobody on this part. The driver "
                        + "reads the voltage back after each write and undoes a change that raises it over the refusal line.");
                    p.PlainNotes.Add(Strings.T("tuner.note.cpu-risk"));
                    break;
                case "cpu-keep":
                    if (!u.Has(CpuState.FlagOnTrial)) return No(p, "No processor trial is running.", "tuner.refuse.no-trial");
                    p.Change = "the processor settings on trial are stored and applied at every start";
                    p.Preview.Add(Strings.T("tuner.cpu.preview.keep"));
                    p.Notes.Add("The next start marks the settings pending, and the start after it confirms. "
                        + "A start that does not reach the mark drops them.");
                    break;
                case "cpu-stop":
                    if (!u.Has(CpuState.FlagOnTrial)) return No(p, "No processor trial is running.", "tuner.refuse.no-trial");
                    p.Change = "the trial ends now and the stored processor settings come back";
                    p.Preview.Add(Strings.T("tuner.cpu.preview.stop"));
                    break;
                case "core-mask":
                    if (more.Cores == null || !CpuTuning.ValidCores(more.Cores.Value))
                        return No(p, "The core count must be " + CpuTuning.StockCores + " or " + CpuTuning.FullCores + ".",
                            "tuner.refuse.cpu-bad-cores");
                    request.CoreMask = CpuTuning.MaskFor(more.Cores.Value);
                    if (request.CoreMask == (u.CoreMaskStored != 0 ? u.CoreMaskStored : u.CoreMask))
                        return No(p, "That core count is chosen already.", "tuner.refuse.cpu-cores-already");
                    p.Change = "the processor is asked for " + CpuTuning.CoresFor(request.CoreMask) + " cores";
                    p.Preview.Add(Strings.T(request.CoreMask == CpuTuning.MaskFull ? "graphics.cpu.cores.8" : "graphics.cpu.cores.6"));
                    p.Notes.Add("The two extra cores were measured on one board only. If Windows does not reach the desktop, "
                        + "power the computer off and on: it starts with six cores, and the driver stores the stock count.");
                    if (request.CoreMask == CpuTuning.MaskFull) p.PlainNotes.Add(Strings.T("tuner.note.cores-risk"));
                    p.Effect = "at the next restart of Windows";
                    p.OfferRestart = true;
                    break;
                default:
                    // The default temperature cap in force is a default setting: a start applies it with nothing stored.
                    if (!u.Has(CpuState.FlagStored) && !u.Has(CpuState.FlagOnTrial) && u.AppliedMaxMHz == 0 &&
                        u.AppliedUvSteps == 0 && (u.AppliedTempC == 0 || u.AppliedTempC == CpuTuning.DefaultTempC))
                        return No(p, "The processor has its default settings already.", "tuner.refuse.cpu-already-standard");
                    p.Change = "the stored processor settings are removed, the recorded clock comes back and the temperature cap goes to its default of "
                        + CpuTuning.DefaultTempC + " C";
                    p.Preview.Add(Strings.T("tuner.cpu.preview.reset"));
                    break;
            }
            p.Tune = request;
            return null;
        }

        // The steps that put the tuning settings of this machine back to standard, for an action that is not itself
        // a tuning action (reset-defaults). The driver stores these settings itself, so they are not in the
        // release's manifest.json and the installer's defaults say nothing about them: the only way back is the
        // same escapes the tuning page sends. The one exception is CpuTune, the switch of the processor surface:
        // it is in the release's table, and cpuTuneDefault is the number that table names (null when it names
        // none; Recovery refuses a number other than 0 or 1 before it gets here). The return value is the English
        // note about what this start cannot take back, or null when everything stored could be named.
        public static string StandardSteps(RecoverySnapshot s, ActionPlan p, uint? cpuTuneDefault)
        {
            var left = new List<string>();
            var c = s.Curve;
            if (c != null && (c.Has(CurveState.FlagStored) || c.Has(CurveState.FlagOnTrial)))
            {
                if (c.Has(CurveState.FlagValid) && c.Has(CurveState.FlagGoverning))
                {
                    p.TuneSteps.Add(new TuneRequest { Kind = "curve-reset" });
                    p.Preview.Add(Strings.T("tuner.curve.preview.standard"));
                }
                else left.Add("the voltage curve");
            }
            var u = s.Cpu;
            bool stored = u != null && (u.Has(CpuState.FlagStored) || u.Has(CpuState.FlagOnTrial));
            bool mask = u != null && u.CoreMaskStored != 0 && u.CoreMaskStored != CpuTuning.MaskStock;
            if (stored || mask)
            {
                if (u.Has(CpuState.FlagValid) && u.Has(CpuState.FlagTuneOn) && !u.Has(CpuState.FlagBusy))
                {
                    // The driver admits no setter before a readback has answered on this start, so the reset asks
                    // for one first instead of failing on the step after it.
                    if (!u.Has(CpuState.FlagQueue3Proven)) p.TuneSteps.Add(new TuneRequest { Kind = "cpu-readback" });
                    if (stored)
                    {
                        p.TuneSteps.Add(new TuneRequest { Kind = "cpu-reset" });
                        p.Preview.Add(Strings.T("tuner.cpu.preview.reset"));
                    }
                    if (mask)
                    {
                        p.TuneSteps.Add(new TuneRequest { Kind = "core-mask", CoreMask = CpuTuning.MaskStock });
                        p.Preview.Add(Strings.T("graphics.cpu.cores.6"));
                        p.OfferRestart = true;
                    }
                }
                else left.Add("the processor settings");
            }
            // Processor tuning goes back to what the release ships. The INF and the release's defaults write
            // CpuTune = 1 from 0.7.216, so the reset writes the table's number when the stored value is absent or
            // another number, and leaves a value that has it alone. With the surface on, settings that this start
            // could not take back apply again at the next start, which the note below says; the next reset then
            // finds the surface open and can take them back. A release whose table names no CpuTune shipped the
            // surface off: the reset then removes a stored value, as it did before.
            long now = 0;
            bool has = s.Parameters != null && s.Parameters.TryGetValue("CpuTune", out now);
            if (s.StateSchema == 2)
            {
                // Reset clears the user's override. Disable is the separate,
                // explicit zero above; deleting it must restore the package's default.
                if (s.ParameterOverrides != null && s.ParameterOverrides.ContainsKey("CpuTune"))
                {
                    p.Writes.Add(RegWrite.Remove(Recovery.ParametersPath, "CpuTune"));
                    p.Preview.Add(Strings.T(cpuTuneDefault == 1 ? "plan.line.cpu-tune-on" : "plan.line.cpu-tune-off"));
                }
            }
            else if (cpuTuneDefault != null)
            {
                if (!has || now != cpuTuneDefault.Value)
                {
                    p.Writes.Add(RegWrite.Dword(Recovery.ParametersPath, "CpuTune", cpuTuneDefault.Value));
                    p.Preview.Add(Strings.T(cpuTuneDefault.Value == 1 ? "plan.line.cpu-tune-on" : "plan.line.cpu-tune-off"));
                }
            }
            else if (has && now != 0)
            {
                p.Writes.Add(RegWrite.Remove(Recovery.ParametersPath, "CpuTune"));
                p.Preview.Add(Strings.T("plan.line.cpu-tune-off"));
            }
            if (left.Count == 0) return null;
            return "This start cannot take " + string.Join(" and ", left) + " back, so they stay stored: "
                + "restart Windows and reset again.";
        }

        // What a processor trial carries, for the log line.
        static string Given(TuneRequest r)
        {
            var v = new List<string>();
            if (r.MaxMHz != null) v.Add(r.MaxMHz.Value + " MHz");
            if (r.UvSteps != null) v.Add(r.UvSteps.Value + " undervolt steps");
            if (r.TempC != null) v.Add(r.TempC.Value + " C cap");
            return v.Count == 0 ? "nothing" : string.Join(", ", v);
        }

        // One line for the dialog: how deep the curve goes and where, in plain words.
        public static string Summary(uint[] mv, uint[] line)
        {
            if (mv == null || line == null || mv.Length != Tuner.Points || line.Length != Tuner.Points)
                return Strings.T("perf.no-reading");
            uint deepest = 0, atMHz = 0;
            int changed = 0;
            for (int i = 0; i < Tuner.Points; i++)
            {
                if (mv[i] == line[i]) continue;
                changed++;
                if (line[i] > mv[i] && line[i] - mv[i] > deepest) { deepest = line[i] - mv[i]; atMHz = Tuner.MHzAt(i); }
            }
            if (changed == 0) return Strings.T("tuner.curve.summary.line");
            return Strings.T("tuner.curve.summary", changed, deepest, atMHz);
        }

        // The command-line arguments the window gives the elevated helper, so that the helper plans the same action
        // from its own reading. Numbers only, and the curve as 11 values: nothing here is a path or a name.
        public static List<string> Arguments(Recovery.PlanArgs more)
        {
            var v = new List<string>();
            if (more == null) return v;
            if (more.Curve != null) { v.Add("--curve"); v.Add(more.Curve); }
            if (more.Window != null) { v.Add("--window"); v.Add(more.Window.Value.ToString(CultureInfo.InvariantCulture)); }
            if (more.CpuClock != null) { v.Add("--cpu-clock"); v.Add(more.CpuClock.Value.ToString(CultureInfo.InvariantCulture)); }
            if (more.CpuUv != null) { v.Add("--cpu-uv"); v.Add(more.CpuUv.Value.ToString(CultureInfo.InvariantCulture)); }
            if (more.CpuTemp != null) { v.Add("--cpu-temp"); v.Add(more.CpuTemp.Value.ToString(CultureInfo.InvariantCulture)); }
            if (more.Cores != null) { v.Add("--cores"); v.Add(more.Cores.Value.ToString(CultureInfo.InvariantCulture)); }
            return v;
        }
    }
}
