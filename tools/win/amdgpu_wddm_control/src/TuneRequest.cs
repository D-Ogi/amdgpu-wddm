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
using System.Globalization;

namespace AmdgpuWddmControl
{
    // Which trial a keep names: the start it belongs to, and its serial inside that start. Both halves together are
    // the name, because a serial alone is not unique over time: every start of the driver begins the curve serials
    // again at 1 (DpmInstallCurve calls bc250_dpm_curve_init, which zeroes the curve state), so the first trial of
    // one start and the first trial of the next carry the same number. A window that showed a person the first trial
    // of one start and compared the serial alone with a reading of the next start would keep a trial that nobody
    // saw. The processor serial grows across the starts of one device object, so the pair is a tighter rule there
    // and never a wrong one. Serial 0 is "no trial" and generation 0 is "no start", so a value that holds either is
    // not the name of a trial.
    public struct TrialId : IEquatable<TrialId>
    {
        readonly ulong _generation;
        readonly uint _serial;

        public TrialId(ulong generation, uint serial) { _generation = generation; _serial = serial; }

        public ulong Generation { get { return _generation; } }
        public uint Serial { get { return _serial; } }
        public bool Names { get { return _generation != 0 && _serial != 0; } }

        // The start that a request for this trial must name. A value that names no trial takes the start of the reading.
        public ulong StartOr(ulong generation) { return Names ? _generation : generation; }

        public static TrialId Of(CurveState c) { return c == null ? default(TrialId) : new TrialId(c.Generation, c.Serial); }
        public static TrialId Of(CpuState u) { return u == null ? default(TrialId) : new TrialId(u.Generation, u.Serial); }

        public bool Equals(TrialId other) { return _generation == other._generation && _serial == other._serial; }
        public override bool Equals(object other) { return other is TrialId && Equals((TrialId)other); }
        public override int GetHashCode() { return _generation.GetHashCode() ^ (int)_serial; }
        public static bool operator ==(TrialId a, TrialId b) { return a.Equals(b); }
        public static bool operator !=(TrialId a, TrialId b) { return !a.Equals(b); }

        // The one text form, which the window puts on the command line of its elevated helper and the helper reads
        // back: "<generation>:<serial>", decimal, no sign and no spaces. TryParse takes that form and nothing else,
        // so a half of it, an older form of one number, or any other text is not a trial and never reads as one.
        public override string ToString()
        {
            return _generation.ToString(CultureInfo.InvariantCulture) + ":" + _serial.ToString(CultureInfo.InvariantCulture);
        }

        public static bool TryParse(string text, out TrialId id)
        {
            id = default(TrialId);
            if (text == null) return false;
            int at = text.IndexOf(':');
            if (at <= 0 || at != text.LastIndexOf(':')) return false;
            ulong generation;
            uint serial;
            if (!ulong.TryParse(text.Substring(0, at), NumberStyles.None, CultureInfo.InvariantCulture, out generation)) return false;
            if (!uint.TryParse(text.Substring(at + 1), NumberStyles.None, CultureInfo.InvariantCulture, out serial)) return false;
            var parsed = new TrialId(generation, serial);
            if (!parsed.Names) return false;
            id = parsed;
            return true;
        }
    }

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

    // A keep names the trial that it keeps: the start and the serial of the reading whose curve a person saw. Both
    // go out as one pair, and the driver compares each under its lock: it refuses the keep when it started again or
    // another trial runs by then (STATUS_RETRY). So a second writer cannot make this application store a curve that
    // nobody agreed to. A caller that has no trial to name sends serial 0 and the start of its newest reading.
    public sealed class CurveKeep : CurveCommand
    {
        public CurveKeep(TrialId trial = default(TrialId)) : base("curve-keep", Kmd.CurveOpKeep) { Trial = trial; }

        public TrialId Trial { get; }
        public override string Details { get { return Trial.Serial != 0 ? ", trial " + Trial.Serial : ""; } }

        public override Kmd.CurveRequest Request(ulong generation)
        {
            var r = base.Request(Trial.StartOr(generation));
            r.Serial = Trial.Serial;
            return r;
        }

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

    // The same rule as CurveKeep: the trial that a person saw is the trial that the keep stores. A step of the guided
    // search also moves the serial, so a keep of the step before it is refused.
    public sealed class CpuKeep : CpuCommand
    {
        public CpuKeep(TrialId trial = default(TrialId)) : base("cpu-keep", Kmd.CpuOpKeep) { Trial = trial; }

        public TrialId Trial { get; }
        public override string Details { get { return Trial.Serial != 0 ? ", trial " + Trial.Serial : ""; } }

        public override Kmd.CpuRequest Request(ulong generation)
        {
            var r = base.Request(Trial.StartOr(generation));
            r.Serial = Trial.Serial;
            return r;
        }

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
