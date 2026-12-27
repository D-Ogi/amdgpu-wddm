// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What one tuning action asks the driver for. There is one class for each command, and an object is a complete command
// or it does not exist: a trial without a window, a custom fan curve without its points and a fan test with no way back
// are refused by the constructors. An object does not change after that, and an array goes in and out as a copy, so the
// plan that a person agreed to is the plan that the helper sends.
//
// Each class answers two questions without a driver: what goes out (Request), and what is wrong with the state that came
// back (Wrong, null when the driver did what was asked). RecoveryActions.cs only sends and logs. The limits of the board
// stay in the plans (TunerPlan.cs, FanPlan.cs), because a plan can give the person a reason.
using System;
using System.Collections.Generic;

namespace AmdgpuWddmControl
{
    public abstract class TuneRequest
    {
        private protected TuneRequest(string kind, string part) { Kind = kind; Part = part; }

        public string Kind { get; }                                     // the command, as the log and the plan text name it
        public string Part { get; }                                     // what it changes, for the log of a reset
        public virtual string Details { get { return ""; } }            // its values, for the plan text

        private protected static uint Window(uint ms)
        {
            if (!TunerPlan.ValidWindow(ms)) throw new ArgumentOutOfRangeException(nameof(ms), ms, "a trial needs a window that the driver takes");
            return ms;
        }
    }

    // ---- the voltage curve ------------------------------------------------------------------------------------------

    public abstract class CurveCommand : TuneRequest
    {
        readonly uint _op;
        private protected CurveCommand(string kind, uint op) : base(kind, "voltage curve") { _op = op; }

        public virtual Kmd.CurveRequest Request(ulong generation) { return new Kmd.CurveRequest { Op = _op, ExpectedGeneration = generation }; }
        public abstract string Wrong(CurveState before, CurveState after);
    }

    public sealed class CurveTrial : CurveCommand
    {
        readonly uint[] _mv;
        public CurveTrial(uint[] mv, uint windowMs) : base("curve-trial", Kmd.CurveOpSet)
        {
            if (mv == null || mv.Length != KmdReply.CurvePoints) throw new ArgumentException("a curve has " + KmdReply.CurvePoints + " values", nameof(mv));
            _mv = (uint[])mv.Clone();
            WindowMs = Window(windowMs);
        }

        public uint[] Mv { get { return (uint[])_mv.Clone(); } }
        public uint WindowMs { get; }
        public override string Details { get { return ", curve " + TunerPlan.CurveText(_mv) + ", window " + WindowMs + " ms"; } }

        public override Kmd.CurveRequest Request(ulong generation)
        {
            var r = base.Request(generation);
            r.Mv = Mv; r.WindowMs = WindowMs;
            return r;
        }

        public override string Wrong(CurveState before, CurveState after)
        {
            if (!after.Has(CurveState.FlagOnTrial)) return "no trial is running after the request";
            return TunerPlan.CurveText(after.Candidate) == TunerPlan.CurveText(_mv) ? null
                : "the driver put another curve on trial: " + TunerPlan.CurveText(after.Candidate);
        }
    }

    public sealed class CurveKeep : CurveCommand
    {
        public CurveKeep() : base("curve-keep", Kmd.CurveOpKeep) { }

        // driver/kmd/dpm.c clears FlagStored when the kept curve equals the default table line (FlagDefault), so a keep
        // accepts FlagDefault as well as FlagStored, provided that Keeps advanced.
        public override string Wrong(CurveState before, CurveState after)
        {
            bool kept = after.Has(CurveState.FlagStored) || after.Has(CurveState.FlagDefault);
            return !after.Has(CurveState.FlagOnTrial) && kept && after.Keeps > before.Keeps ? null : "the curve was not stored";
        }
    }

    public sealed class CurveStop : CurveCommand
    {
        public CurveStop() : base("curve-stop", Kmd.CurveOpCancel) { }
        public override string Wrong(CurveState before, CurveState after) { return after.Has(CurveState.FlagOnTrial) ? "the trial is still running" : null; }
    }

    public sealed class CurveReset : CurveCommand
    {
        public CurveReset() : base("curve-reset", Kmd.CurveOpReset) { }
        public override string Wrong(CurveState before, CurveState after)
        {
            return after.Has(CurveState.FlagStored) || after.Has(CurveState.FlagOnTrial) ? "a stored curve is still there" : null;
        }
    }

    // ---- the processor ----------------------------------------------------------------------------------------------

    public abstract class CpuCommand : TuneRequest
    {
        readonly uint _op;
        private protected CpuCommand(string kind, uint op, string part = "processor settings") : base(kind, part) { _op = op; }

        public virtual Kmd.CpuRequest Request(ulong generation) { return new Kmd.CpuRequest { Op = _op, ExpectedGeneration = generation }; }
        public abstract string Wrong(CpuState after);
    }

    // The readback is what admits every later write: without an answer from the processor's own queue nothing else on
    // this card may run (docs/design/tuner.md).
    public sealed class CpuReadback : CpuCommand
    {
        public CpuReadback() : base("cpu-readback", Kmd.CpuOpReadback) { }
        public override string Wrong(CpuState after) { return after.Has(CpuState.FlagQueue3Proven) ? null : "the processor did not answer its getters"; }
    }

    // A trial carries one value or more. A value that is not given stays as it is.
    public sealed class CpuTrial : CpuCommand
    {
        public CpuTrial(uint? maxMHz, uint? uvSteps, uint? tempC, uint windowMs) : base("cpu-trial", Kmd.CpuOpSet)
        {
            if (maxMHz == null && uvSteps == null && tempC == null) throw new ArgumentException("a processor trial carries at least one value");
            MaxMHz = maxMHz; UvSteps = uvSteps; TempC = tempC;
            WindowMs = Window(windowMs);
        }

        public uint? MaxMHz { get; }
        public uint? UvSteps { get; }
        public uint? TempC { get; }
        public uint WindowMs { get; }

        public override string Details { get { return ", window " + WindowMs + " ms" + (MaxMHz != null ? ", clock " + MaxMHz + " MHz" : "") +
            (UvSteps != null ? ", undervolt " + UvSteps + " steps" : "") + (TempC != null ? ", cap " + TempC + " C" : ""); } }

        // What the trial carries, for the sentence of the plan.
        public string Given { get
        {
            var v = new List<string>();
            if (MaxMHz != null) v.Add(MaxMHz + " MHz");
            if (UvSteps != null) v.Add(UvSteps + " undervolt steps");
            if (TempC != null) v.Add(TempC + " C cap");
            return string.Join(", ", v);
        } }

        public override Kmd.CpuRequest Request(ulong generation)
        {
            var r = base.Request(generation);
            r.Given = (MaxMHz != null ? CpuState.GivenMax : 0) | (UvSteps != null ? CpuState.GivenUv : 0) | (TempC != null ? CpuState.GivenTemp : 0);
            r.MaxMHz = MaxMHz ?? 0; r.UvSteps = UvSteps ?? 0; r.TempC = TempC ?? 0;
            r.TrialMs = WindowMs;
            return r;
        }

        public override string Wrong(CpuState after) { return after.Has(CpuState.FlagOnTrial) ? null : "no trial is running after the request"; }
    }

    public sealed class CpuKeep : CpuCommand
    {
        public CpuKeep() : base("cpu-keep", Kmd.CpuOpKeep) { }
        public override string Wrong(CpuState after)
        {
            return !after.Has(CpuState.FlagOnTrial) && after.Has(CpuState.FlagStored) ? null : "the processor settings were not stored";
        }
    }

    public sealed class CpuStop : CpuCommand
    {
        public CpuStop() : base("cpu-stop", Kmd.CpuOpCancel) { }
        public override string Wrong(CpuState after) { return after.Has(CpuState.FlagOnTrial) ? "the trial is still running" : null; }
    }

    public sealed class CpuReset : CpuCommand
    {
        public CpuReset() : base("cpu-reset", Kmd.CpuOpReset) { }
        public override string Wrong(CpuState after)
        {
            return after.Has(CpuState.FlagStored) || after.Has(CpuState.FlagOnTrial) ? "stored processor settings are still there" : null;
        }
    }

    public sealed class CoreMaskChoice : CpuCommand
    {
        public CoreMaskChoice(uint mask) : base("core-mask", Kmd.CpuOpCores, "core mask")
        {
            if (mask == 0) throw new ArgumentOutOfRangeException(nameof(mask), mask, "a processor has at least one core");
            Mask = mask;
            Details = ", cores " + CpuTuning.CoresFor(mask);
        }

        public uint Mask { get; }
        public override string Details { get; }
        public override Kmd.CpuRequest Request(ulong generation) { var r = base.Request(generation); r.CoreMask = Mask; return r; }
        public override string Wrong(CpuState after) { return after.CoreMaskStored == Mask ? null : "the core count was not written"; }
    }

    // ---- the case fan -----------------------------------------------------------------------------------------------

    // Who runs the fan after the request: the board, or the driver by a curve. The driver stores the choice (store), or
    // only applies it: a test gives back a choice that is stored already.
    public abstract class FanChoice : TuneRequest
    {
        readonly uint _op, _mode;
        private protected FanChoice(string kind, uint op, uint mode) : base(kind, "fan choice") { _op = op; _mode = mode; }

        // For the sentence of a test plan.
        public abstract string Runs { get; }
        // What runs the fan instead of this choice, or null.
        protected abstract string NotRunning(FanState after);

        public virtual Kmd.FanRequest Request(ulong generation, bool store)
        {
            var r = Kmd.NewFanRequest(_op);
            r.ExpectedGeneration = generation; r.Store = store ? 1u : 0;
            return r;
        }

        public string Wrong(FanState after)
        {
            if (!after.Has(FanState.FlagStored)) return "the choice was not stored";
            return after.StoredMode != _mode ? "another fan choice is stored" : NotRunning(after);
        }

        // After a test this choice runs the fan again, and not under the lease of the test.
        public string WrongAfterTest(FanState after) { return after.Has(FanState.FlagLeased) ? "a lease still holds the fan" : NotRunning(after); }

        // The choice in force now, as a request that brings it back. Null when the driver reports a choice that no
        // request can carry.
        public static FanChoice InForce(FanState f)
        {
            if (f.Mode != FanState.ModeCurve) return new FanBoard();
            if (FanCurve.IsPreset(f.Profile)) return FanCurve.Preset(f.Profile);
            var c = FanCurves.ShownC(f);
            return f.Profile == FanState.ProfileCustom && c.Length != 0 ? FanCurve.Custom(c, FanCurves.ShownPct(f)) : null;
        }
    }

    public sealed class FanBoard : FanChoice
    {
        public FanBoard() : base("fan-board", Kmd.FanOpBoard, FanState.ModeBoard) { }
        public override string Runs { get { return "the board runs it again"; } }
        protected override string NotRunning(FanState after) { return after.Mode == FanState.ModeBoard ? null : "the board does not have the fan"; }
    }

    // A curve of the driver by its number, or a curve of the person by its points: never a number with points, and never
    // a custom curve without them.
    public sealed class FanCurve : FanChoice
    {
        readonly uint[] _c, _pct;
        FanCurve(uint profile, uint[] c, uint[] pct) : base("fan-curve", Kmd.FanOpCurve, FanState.ModeCurve) { Profile = profile; _c = c; _pct = pct; }

        public static bool IsPreset(uint profile)
        {
            return profile == FanState.ProfileStandard || profile == FanState.ProfileQuiet || profile == FanState.ProfilePerformance;
        }

        public static FanCurve Preset(uint profile)
        {
            if (!IsPreset(profile)) throw new ArgumentOutOfRangeException(nameof(profile), profile, "the driver has no such fan curve");
            return new FanCurve(profile, null, null);
        }

        public static FanCurve Custom(uint[] c, uint[] pct)
        {
            if (c == null || pct == null || c.Length != pct.Length || c.Length == 0 || c.Length > KmdReply.FanCurveSlots)
                throw new ArgumentException("a fan curve is 1 to " + KmdReply.FanCurveSlots + " pairs of a temperature and a speed");
            return new FanCurve(FanState.ProfileCustom, (uint[])c.Clone(), (uint[])pct.Clone());
        }

        public uint Profile { get; }
        // The points as text, null for a curve of the driver.
        public string Points { get { return FanCurves.CurveText(_c, _pct); } }
        public override string Runs { get { return "the curve in force runs it again"; } }
        public override string Details { get { return ", fan profile " + FanCurves.NameOf(Profile) + (_c != null ? ", curve " + Points : ""); } }

        public override Kmd.FanRequest Request(ulong generation, bool store)
        {
            var r = base.Request(generation, store);
            r.Profile = Profile;
            if (_c == null) return r;
            r.Points = (uint)_c.Length;
            _c.CopyTo(r.CurveC, 0);
            _pct.CopyTo(r.CurvePct, 0);
            return r;
        }

        protected override string NotRunning(FanState after)
        {
            if (after.Mode != FanState.ModeCurve || after.Profile != Profile) return "another fan choice is in force";
            return _c == null || FanCurves.ShownText(after) == Points ? null : "the driver runs another curve: " + FanCurves.ShownText(after);
        }
    }

    // One speed under a lease for a short time, then Then. The lease outlives the test, so a helper that stops in the
    // middle leaves the fan with the board.
    public sealed class FanTest : TuneRequest
    {
        public FanTest(uint pct, uint testMs, uint leaseMs, FanChoice then) : base("fan-fixed", "fan choice")
        {
            if (pct == 0 || pct > 100) throw new ArgumentOutOfRangeException(nameof(pct), pct, "a fan speed is 1 to 100 percent");
            if (testMs == 0 || leaseMs <= testMs) throw new ArgumentException("the lease must be longer than the test");
            if (then == null) throw new ArgumentNullException(nameof(then));
            Pct = pct; TestMs = testMs; LeaseMs = leaseMs; Then = then;
        }

        public uint Pct { get; }
        public uint TestMs { get; }
        public uint LeaseMs { get; }
        public FanChoice Then { get; }

        public override string Details { get
        {
            var curve = Then as FanCurve;
            return ", fixed " + Pct + " % for " + TestMs + " ms, lease " + LeaseMs + " ms, then " + Then.Kind +
                (curve != null ? " profile " + FanCurves.NameOf(curve.Profile) + (curve.Points != null ? " curve " + curve.Points : "") : "");
        } }

        public Kmd.FanRequest Request(ulong generation)
        {
            var r = Kmd.NewFanRequest(Kmd.FanOpFixed);
            r.ExpectedGeneration = generation; r.FixedPct = Pct; r.LeaseMs = LeaseMs;
            return r;
        }

        // held: a reading during the test showed the fixed speed.
        public string Wrong(bool held, FanState after) { return held ? Then.WrongAfterTest(after) : "the test speed never ran"; }
    }
}
