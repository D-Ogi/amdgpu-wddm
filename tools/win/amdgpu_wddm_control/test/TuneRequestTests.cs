// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the tuning requests (src/TuneRequest.cs, src/KmdRequests.cs): the structures against the DLL's source,
// the requests that cannot be made, the copies of the arrays, the fields that each command sends, and the state that
// each command takes as its result.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using AmdgpuWddmControl;

static partial class UnitTests
{
    const ulong AskedGeneration = 77;
    static readonly TrialId Ninth = new TrialId(41, 9);

    static void TuneRequestTests(string root, string header)
    {
        Strings.Language = "en";
        RequestLayouts(root, header);
        ReleasedLayouts();
        RequestsThatCannotBe();
        RequestsKeepTheirArrays();
        CurveFields();
        CpuFields();
        FanFields();
        RequestTexts();
        CurveResults();
        CpuResults();
        FanResults();
        FanInForce();
    }

    // What a processor trial carries, for the tests of the plans.
    static bool Asks(TuneRequest t, uint? maxMHz, uint? uvSteps, uint? tempC)
    {
        var c = t as CpuTrial;
        return c != null && c.MaxMHz == maxMHz && c.UvSteps == uvSteps && c.TempC == tempC;
    }

    // Whether a request puts this fan curve in force; points is null for a curve of the driver.
    static bool Runs(TuneRequest t, uint profile, string points)
    {
        var c = t as FanCurve;
        return c != null && c.Profile == profile && c.Points == points;
    }

    // The structures as the marshaller lays them out, against the text of the C structure: name, offset and size of
    // each field. The operation numbers come from the escape header.
    static void RequestLayouts(string root, string header)
    {
        var cli = File.ReadAllText(Path.Combine(root, @"tools\win\bc250kmd_cli\bc250kmd_cli.c"));
        Layout(cli, "BC250_CPU_REQUEST", typeof(Kmd.CpuRequest), 56);
        Layout(cli, "BC250_FAN_REQUEST", typeof(Kmd.FanRequest), 104);
        Operations(header, "BC250_DPM_CURVE_OP_", new Dictionary<string, uint> { { "READ", Kmd.CurveOpRead }, { "SET", Kmd.CurveOpSet },
            { "KEEP", Kmd.CurveOpKeep }, { "CANCEL", Kmd.CurveOpCancel }, { "RESET", Kmd.CurveOpReset } });
        Operations(header, "BC250_CPU_OP_", new Dictionary<string, uint> { { "READ", Kmd.CpuOpRead }, { "READBACK", Kmd.CpuOpReadback },
            { "SET", Kmd.CpuOpSet }, { "KEEP", Kmd.CpuOpKeep }, { "CANCEL", Kmd.CpuOpCancel }, { "RESET", Kmd.CpuOpReset },
            { "CORES", Kmd.CpuOpCores }, { "SEARCH_BEGIN", Kmd.CpuOpSearchBegin }, { "SEARCH_STEP", Kmd.CpuOpSearchStep } });
        Operations(header, "BC250_FAN_OP_", new Dictionary<string, uint> { { "READ", Kmd.FanOpRead }, { "BOARD", Kmd.FanOpBoard },
            { "CURVE", Kmd.FanOpCurve }, { "FIXED", Kmd.FanOpFixed }, { "RENEW", Kmd.FanOpRenew } });
    }

    static void Layout(string cli, string name, Type type, int bytes)
    {
        var body = Regex.Match(cli, @"typedef struct _" + name + @"\s*\{(?<body>.*?)\}\s*" + name + ";", RegexOptions.Singleline);
        Check(body.Success, "bc250kmd_cli.c declares " + name);
        Check(Regex.IsMatch(cli, @"sizeof\(" + name + @"\) == " + bytes + @"\b"), "the DLL holds " + name + " at " + bytes + " bytes");
        var expected = new List<string>();
        int at = 0;
        foreach (Match line in Regex.Matches(Regex.Replace(body.Groups["body"].Value, @"//[^\n]*", ""), @"(?<type>ULONGLONG|ULONG)\s+(?<list>[^;]+);"))
            foreach (var field in line.Groups["list"].Value.Split(','))
            {
                int size = line.Groups["type"].Value == "ULONGLONG" ? 8 : 4;
                at = (at + size - 1) / size * size;
                expected.Add(field.Split('[')[0].Trim() + "@" + at);
                at += size * (field.Contains("[BC250_FAN_CURVE_SLOTS]") ? KmdReply.FanCurveSlots : 1);
            }
        var actual = type.GetFields().Select(f => f.Name + "@" + Marshal.OffsetOf(type, f.Name)).ToList();
        Equal(string.Join(" ", expected), string.Join(" ", actual), type.Name + " has the fields of " + name + " at its offsets");
        Equal(bytes, (at + 7) / 8 * 8, name + " as text gives its size");
        Equal(bytes, Marshal.SizeOf(type), type.Name + " has the size of " + name);
    }

    // The released layout of the request structures, as numbers of this test and not of any source that the
    // application and the DLL share. Source: the structures in the header of the last release, where the last change
    // of BC250_CPU_REQUEST was the Loaded group of 0.7.211. RequestLayouts above compares the application with the
    // text of the DLL, so a field that moves in both at the same time passes it. These bytes are what an installed
    // application of an earlier release writes and what a newer DLL reads, so no released field may move. A new
    // field takes padding, or the structure grows and the export takes a new name.
    static void ReleasedLayouts()
    {
        Released(typeof(Kmd.CpuRequest), 56, "Size@0 Op@4 Given@8 MaxMHz@12 UvSteps@16 TempC@20 TrialMs@24 "
            + "CoreMask@28 WheaEvents@32 ChecksumErrors@36 Loaded@40 ExpectedGeneration@48");
    }

    static void Released(Type type, int bytes, string layout)
    {
        foreach (var field in layout.Split(' '))
        {
            var parts = field.Split('@');
            Check(type.GetField(parts[0]) != null, type.Name + " keeps the released field " + parts[0]);
            if (type.GetField(parts[0]) == null) continue;
            Equal(int.Parse(parts[1]), (int)Marshal.OffsetOf(type, parts[0]),
                "the released offset of " + type.Name + "." + parts[0]);
        }
        Equal(bytes, Marshal.SizeOf(type), "the released size of " + type.Name);
    }

    static void Operations(string header, string prefix, Dictionary<string, uint> mine)
    {
        var theirs = Regex.Matches(header, @"#define " + prefix + @"(?<name>\w+) (?<value>\d+)u\b").Cast<Match>()
            .ToDictionary(m => m.Groups["name"].Value, m => uint.Parse(m.Groups["value"].Value));
        Equal(string.Join(" ", theirs.OrderBy(x => x.Value).Select(x => x.Key + "=" + x.Value)),
            string.Join(" ", mine.OrderBy(x => x.Value).Select(x => x.Key + "=" + x.Value)), "the operations " + prefix + "* of the header");
    }

    static void RequestsThatCannotBe()
    {
        uint window = TunerPlan.DefaultWindowMs;
        var curve = Tuner.Table();
        foreach (uint bad in new uint[] { 0, TunerPlan.MinWindowMs - 1, TunerPlan.MaxWindowMs + 1, uint.MaxValue })
        {
            Throws<ArgumentException>(() => new CurveTrial(curve, bad), "a curve trial with a window of " + bad + " ms");
            Throws<ArgumentException>(() => new CpuTrial(3400, null, null, bad), "a processor trial with a window of " + bad + " ms");
        }
        Throws<ArgumentException>(() => new CurveTrial(null, window), "a curve trial without a curve");
        Throws<ArgumentException>(() => new CurveTrial(curve.Take(10).ToArray(), window), "a curve trial of 10 values");
        Throws<ArgumentException>(() => new CurveTrial(curve.Concat(new uint[] { 1000 }).ToArray(), window), "a curve trial of 12 values");
        Throws<ArgumentException>(() => new CpuTrial(null, null, null, window), "a processor trial without a value");
        Throws<ArgumentException>(() => new CoreMaskChoice(0), "a processor without a core");

        foreach (uint bad in new uint[] { FanState.ProfileCustom, FanState.ProfilePerformance + 1, uint.MaxValue })
            Throws<ArgumentException>(() => FanCurve.Preset(bad), "a fan curve of the driver with the number " + bad);
        Throws<ArgumentException>(() => FanCurve.Custom(null, new uint[] { 50 }), "a custom fan curve without temperatures");
        Throws<ArgumentException>(() => FanCurve.Custom(new uint[] { 50 }, null), "a custom fan curve without speeds");
        Throws<ArgumentException>(() => FanCurve.Custom(new uint[0], new uint[0]), "a custom fan curve without points");
        Throws<ArgumentException>(() => FanCurve.Custom(new uint[] { 40, 50 }, new uint[] { 60 }), "a custom fan curve with a point without a speed");
        Throws<ArgumentException>(() => FanCurve.Custom(new uint[9], new uint[9]), "a custom fan curve of 9 points");

        var board = new FanBoard();
        foreach (uint bad in new uint[] { 0, 101 }) Throws<ArgumentException>(() => new FanTest(bad, 1000, 2000, board), "a fan test at " + bad + " %");
        Throws<ArgumentException>(() => new FanTest(60, 0, 2000, board), "a fan test without a time");
        Throws<ArgumentException>(() => new FanTest(60, 2000, 2000, board), "a lease that ends with the test");
        Throws<ArgumentException>(() => new FanTest(60, 2000, 1999, board), "a lease that ends before the test");
        Throws<ArgumentException>(() => new FanTest(60, 1000, 2000, null), "a fan test with no way back");
    }

    // The array that made a request, the array that a request gives out and the array in a structure that was sent are
    // each a copy: a change of one of them leaves the request as it is.
    static void RequestsKeepTheirArrays()
    {
        var mv = Tuner.Table();
        string before = TunerPlan.CurveText(mv);
        var trial = new CurveTrial(mv, TunerPlan.DefaultWindowMs);
        mv[0] = 1; trial.Mv[1] = 2; trial.Request(1).Mv[2] = 3;
        Equal(before, TunerPlan.CurveText(trial.Request(1).Mv), "a curve trial keeps its curve");
        Check(trial.Details.Contains(before), "and the plan text shows that curve");

        uint[] c = { 40, 80 }, pct = { 30, 100 };
        var fan = FanCurve.Custom(c, pct);
        var test = new FanTest(60, 1000, 2000, fan);
        c[0] = 99; pct[0] = 99;
        var sent = fan.Request(1, true); sent.CurveC[1] = 98; sent.CurvePct[1] = 98;
        Equal("40:30,80:100", fan.Points, "a fan curve keeps its points");
        Equal("40/80", string.Join("/", fan.Request(1, true).CurveC.Take(2)), "and sends its temperatures");
        Equal("30/100", string.Join("/", fan.Request(1, true).CurvePct.Take(2)), "and its speeds");
        Check(test.Details.EndsWith("curve 40:30,80:100", StringComparison.Ordinal), "the way back of a test is the curve that it was made with");
    }

    static string Sent(Kmd.CurveRequest r) { return r.Op + " mv " + (r.Mv == null ? "-" : TunerPlan.CurveText(r.Mv)) + " window " + r.WindowMs + " trial " + r.Serial + " gen " + r.ExpectedGeneration; }

    static void CurveFields()
    {
        var mv = Tuner.Table();
        Equal("1 mv " + TunerPlan.CurveText(mv) + " window 45000 trial 0 gen 77", Sent(new CurveTrial(mv, 45000).Request(AskedGeneration)), "the curve trial");
        Equal("2 mv - window 0 trial 0 gen 77", Sent(new CurveKeep().Request(AskedGeneration)), "the curve keep");
        Equal("3 mv - window 0 trial 0 gen 77", Sent(new CurveStop().Request(AskedGeneration)), "the curve stop");
        Equal("4 mv - window 0 trial 0 gen 77", Sent(new CurveReset().Request(AskedGeneration)), "the curve reset");
        // A keep names the trial that it keeps, and the name reaches the request. No other operation carries one.
        // The start and the serial of a named trial leave together. The start of the reading at the time of sending does not
        // replace the start of the trial: that pair would belong to no reading.
        Equal("2 mv - window 0 trial 9 gen 41", Sent(new CurveKeep(Ninth).Request(AskedGeneration)), "the curve keep of trial 9 of start 41");
        Equal(", trial 9", new CurveKeep(Ninth).Details, "and the plan text names it");
        Equal("", new CurveKeep().Details, "a keep that names no trial says nothing about one");
    }

    static string Sent(Kmd.CpuRequest r)
    {
        return r.Op + " given " + r.Given + ": " + r.MaxMHz + "/" + r.UvSteps + "/" + r.TempC + " window " + r.TrialMs + " trial " + r.Serial + " mask " + r.CoreMask +
            " load " + r.WheaEvents + "/" + r.ChecksumErrors + "/" + r.Loaded + " gen " + r.ExpectedGeneration;
    }

    static void CpuFields()
    {
        const string end = " load 0/0/0 gen 77";
        Equal("1 given 0: 0/0/0 window 0 trial 0 mask 0" + end, Sent(new CpuReadback().Request(AskedGeneration)), "the processor reading");
        Equal("3 given 0: 0/0/0 window 0 trial 0 mask 0" + end, Sent(new CpuKeep().Request(AskedGeneration)), "the processor keep");
        Equal("4 given 0: 0/0/0 window 0 trial 0 mask 0" + end, Sent(new CpuStop().Request(AskedGeneration)), "the processor stop");
        Equal("5 given 0: 0/0/0 window 0 trial 0 mask 0" + end, Sent(new CpuReset().Request(AskedGeneration)), "the processor reset");
        Equal("6 given 0: 0/0/0 window 0 trial 0 mask 255" + end, Sent(new CoreMaskChoice(255).Request(AskedGeneration)), "the core count");
        Equal("3 given 0: 0/0/0 window 0 trial 9 mask 0" + end.Replace("gen 77", "gen 41"), Sent(new CpuKeep(Ninth).Request(AskedGeneration)),
            "the processor keep of trial 9 of start 41");
        Equal(", trial 9", new CpuKeep(Ninth).Details, "and the plan text names it");
        // Every set of values that a trial can carry. A value that is not given is not marked, and a given 0 is marked.
        var trials = new Dictionary<string, CpuTrial>
        {
            { "1: 3400/0/0", new CpuTrial(3400, null, null, 45000) }, { "2: 0/8/0", new CpuTrial(null, 8, null, 45000) },
            { "3: 3400/8/0", new CpuTrial(3400, 8, null, 45000) }, { "4: 0/0/90", new CpuTrial(null, null, 90, 45000) },
            { "5: 3400/0/90", new CpuTrial(3400, null, 90, 45000) }, { "6: 0/8/90", new CpuTrial(null, 8, 90, 45000) },
            { "7: 3400/8/90", new CpuTrial(3400, 8, 90, 45000) }, { "2: 0/0/0", new CpuTrial(null, 0, null, 45000) },
        };
        foreach (var t in trials) Equal("2 given " + t.Key + " window 45000 trial 0 mask 0" + end, Sent(t.Value.Request(AskedGeneration)), "the processor trial " + t.Key);
    }

    static string Sent(Kmd.FanRequest r)
    {
        return r.Size + " op " + r.Op + " profile " + r.Profile + " points " + r.Points + " " + string.Join(",", r.CurveC) + " " + string.Join(",", r.CurvePct) +
            " fixed " + r.FixedPct + " lease " + r.LeaseMs + " store " + r.Store + "/" + r.Reserved + " gen " + r.ExpectedGeneration;
    }

    static void FanFields()
    {
        const string none = "0,0,0,0,0,0,0,0";
        Equal("104 op 1 profile 0 points 0 " + none + " " + none + " fixed 0 lease 0 store 1/0 gen 77", Sent(new FanBoard().Request(AskedGeneration, true)), "the board, stored");
        Equal("104 op 1 profile 0 points 0 " + none + " " + none + " fixed 0 lease 0 store 0/0 gen 77", Sent(new FanBoard().Request(AskedGeneration, false)), "the board, after a test");
        foreach (uint profile in new[] { FanState.ProfileStandard, FanState.ProfileQuiet, FanState.ProfilePerformance })
            Equal("104 op 2 profile " + profile + " points 0 " + none + " " + none + " fixed 0 lease 0 store 1/0 gen 77",
                Sent(FanCurve.Preset(profile).Request(AskedGeneration, true)), "the fan curve " + profile);
        Equal("104 op 2 profile 0 points 2 40,80,0,0,0,0,0,0 30,100,0,0,0,0,0,0 fixed 0 lease 0 store 0/0 gen 77",
            Sent(FanCurve.Custom(new uint[] { 40, 80 }, new uint[] { 30, 100 }).Request(AskedGeneration, false)), "a custom fan curve, after a test");
        Equal("104 op 3 profile 0 points 0 " + none + " " + none + " fixed 60 lease 2000 store 0/0 gen 77",
            Sent(new FanTest(60, 1000, 2000, new FanBoard()).Request(AskedGeneration)), "the fan test");
    }

    // The log line and the plan name what a request carries, and nothing that it does not carry.
    static void RequestTexts()
    {
        Action<string, string, CpuTrial> trial = (details, given, t) =>
        {
            Equal(", window 45000 ms" + details, t.Details, "the log line of the trial with " + given);
            Equal(given, t.Given, "the plan of the trial with " + given);
        };
        trial(", clock 3400 MHz", "3400 MHz", new CpuTrial(3400, null, null, 45000));
        trial(", undervolt 8 steps", "8 undervolt steps", new CpuTrial(null, 8, null, 45000));
        trial(", cap 90 C", "90 C cap", new CpuTrial(null, null, 90, 45000));
        trial(", clock 3400 MHz, undervolt 8 steps, cap 90 C", "3400 MHz, 8 undervolt steps, 90 C cap", new CpuTrial(3400, 8, 90, 45000));

        Equal(", fan profile " + FanCurves.NameOf(FanState.ProfileQuiet), FanCurve.Preset(FanState.ProfileQuiet).Details, "the log line of a curve of the driver");
        // A custom curve uses each of its places.
        uint[] c = { 30, 40, 50, 60, 70, 75, 80, 85 }, pct = { 20, 25, 30, 40, 55, 70, 85, 100 };
        Equal(KmdReply.FanCurveSlots, c.Length, "the longest custom curve");
        var full = FanCurve.Custom(c, pct);
        Equal(", fan profile " + FanCurves.NameOf(FanState.ProfileCustom) + ", curve 30:20,40:25,50:30,60:40,70:55,75:70,80:85,85:100", full.Details,
            "the log line of a custom curve");
        Equal("104 op 2 profile 0 points 8 30,40,50,60,70,75,80,85 20,25,30,40,55,70,85,100 fixed 0 lease 0 store 1/0 gen 77",
            Sent(full.Request(AskedGeneration, true)), "a custom fan curve of 8 points");
    }

    // Each set of the flags given, as the state that came back. The text names the accepted sets, all others must fail.
    static void Accepts(string what, uint[] flags, Func<uint, bool> accepted, params string[] sets)
    {
        for (int i = 0; i < 1 << flags.Length; i++)
        {
            uint f = 0;
            for (int b = 0; b < flags.Length; b++) if ((i >> b & 1) != 0) f |= flags[b];
            string set = string.Concat(Enumerable.Range(0, flags.Length).Select(b => (i >> b & 1) != 0 ? "x" : "-"));
            Equal(sets.Contains(set), accepted(f), what + " with the flags " + set);
        }
    }

    static void CurveResults()
    {
        uint[] flags = { CurveState.FlagOnTrial, CurveState.FlagStored, CurveState.FlagDefault };
        uint[] mild = Tuner.Preset("mild", Tuner.Table(), Tuner.Floors()), deep = Tuner.Preset("deep", Tuner.Table(), Tuner.Floors());
        var before = new CurveState { Keeps = 4 };
        Func<uint, uint, uint[], CurveState> after = (f, keeps, candidate) => new CurveState { Flags = f, Keeps = keeps, Candidate = candidate };
        var trial = new CurveTrial(mild, TunerPlan.DefaultWindowMs);
        Accepts("a curve trial", flags, f => trial.Wrong(before, after(f, 4, mild)) == null, "x--", "xx-", "x-x", "xxx");
        Accepts("another curve on trial", flags, f => trial.Wrong(before, after(f, 4, deep)) == null);
        Accepts("a curve keep", flags, f => new CurveKeep().Wrong(before, after(f, 5, mild)) == null, "-x-", "--x", "-xx");
        Accepts("a curve keep that the driver did not count", flags, f => new CurveKeep().Wrong(before, after(f, 4, mild)) == null);
        Accepts("a curve stop", flags, f => new CurveStop().Wrong(before, after(f, 4, mild)) == null, "---", "-x-", "--x", "-xx");
        Accepts("a curve reset", flags, f => new CurveReset().Wrong(before, after(f, 4, mild)) == null, "---", "--x");
    }

    static void CpuResults()
    {
        uint[] flags = { CpuState.FlagOnTrial, CpuState.FlagStored, CpuState.FlagQueue3Proven };
        Action<string, CpuCommand, string[]> check = (what, t, sets) => Accepts(what, flags, f => t.Wrong(new CpuState { Flags = f }) == null, sets);
        check("a processor reading", new CpuReadback(), new[] { "--x", "x-x", "-xx", "xxx" });
        check("a processor trial", new CpuTrial(3400, null, null, TunerPlan.DefaultWindowMs), new[] { "x--", "xx-", "x-x", "xxx" });
        check("a processor keep", new CpuKeep(), new[] { "-x-", "-xx" });
        check("a processor stop", new CpuStop(), new[] { "---", "-x-", "--x", "-xx" });
        check("a processor reset", new CpuReset(), new[] { "---", "--x" });
        Equal(null, new CoreMaskChoice(255).Wrong(new CpuState { CoreMask = 119, CoreMaskStored = 255 }), "the stored core count is the one asked for");
        Check(new CoreMaskChoice(255).Wrong(new CpuState { CoreMask = 255, CoreMaskStored = 119 }) != null, "the running core count is not the stored one");
    }

    static void FanResults()
    {
        var board = new FanBoard();
        var quiet = FanCurve.Preset(FanState.ProfileQuiet);
        var own = FanCurve.Custom(new uint[] { 40, 80 }, new uint[] { 30, 100 });
        var choices = new FanChoice[] { board, quiet, own };
        // The states that the driver reports with a choice in force, and one that no choice asks for.
        Func<uint, uint, uint, uint[], uint[], FanState> state = (stored, mode, profile, c, pct) => new FanState
        {
            Flags = FanState.FlagEnabled | FanState.FlagStored, StoredMode = stored, Mode = mode, Profile = profile, Points = (uint)c.Length,
            CurveC = c.Concat(new uint[KmdReply.FanCurveSlots - c.Length]).ToArray(), CurvePct = pct.Concat(new uint[KmdReply.FanCurveSlots - pct.Length]).ToArray(),
        };
        uint[] q, qp, s, sp;
        FanCurves.Preset(FanState.ProfileQuiet, out q, out qp); FanCurves.Preset(FanState.ProfileStandard, out s, out sp);
        Func<int, FanState> inForce = i => i == 0 ? state(0, 0, 0, new uint[0], new uint[0]) : i == 1 ? state(1, 1, FanState.ProfileQuiet, q, qp)
            : i == 2 ? state(1, 1, FanState.ProfileCustom, new uint[] { 40, 80 }, new uint[] { 30, 100 }) : state(1, 1, FanState.ProfileStandard, s, sp);
        for (int asked = 0; asked < 3; asked++)
            for (int now = 0; now < 4; now++)
            {
                string what = choices[asked].Kind + " " + asked + " with the state " + now;
                Equal(asked == now, choices[asked].Wrong(inForce(now)) == null, what);
                Equal(asked == now, choices[asked].WrongAfterTest(inForce(now)) == null, what + " after a test");
                var f = inForce(now); f.Flags &= ~FanState.FlagStored;
                Equal("the choice was not stored", choices[asked].Wrong(f), what + " and nothing stored");
                Equal(asked == now, choices[asked].WrongAfterTest(f) == null, what + " after a test, with nothing stored before it");
                f = inForce(now); f.StoredMode ^= 1;
                Check(choices[asked].Wrong(f) != null, what + " and another stored mode");
            }
        var points = inForce(2); points.CurvePct[0] = 35;
        Check(own.Wrong(points) != null, "a custom curve with another speed");
        Check(own.WrongAfterTest(points) != null, "a custom curve with another speed after a test");
        var leased = inForce(1); leased.Flags |= FanState.FlagLeased;
        Check(quiet.WrongAfterTest(leased) != null, "a curve under a lease is not back");
        leased = inForce(1); leased.Mode = FanState.ModeFixed;
        Check(quiet.WrongAfterTest(leased) != null, "the test speed still runs");

        var test = new FanTest(60, 1000, 2000, quiet);
        Equal(null, test.Wrong(true, inForce(1)), "a test that ran and gave the fan back");
        Equal("the test speed never ran", test.Wrong(false, inForce(1)), "a test whose speed no reading showed");
        Check(test.Wrong(true, inForce(0)) != null, "a test after which another choice runs the fan");
    }

    static void FanInForce()
    {
        var f = FanFixture();
        foreach (uint profile in new[] { FanState.ProfileStandard, FanState.ProfileQuiet, FanState.ProfilePerformance })
        {
            f.Profile = profile;
            Check(Runs(FanChoice.InForce(f), profile, null), "the curve " + profile + " in force");
        }
        f.Mode = FanState.ModeBoard;
        Check(FanChoice.InForce(f) is FanBoard, "the board in force");
        f.Mode = FanState.ModeFixed;
        Check(FanChoice.InForce(f) is FanBoard, "a fixed speed ends with the board");
        f = FanFixture(); f.Profile = FanState.ProfileCustom; f.Points = 2; f.CurveC[0] = 40; f.CurvePct[0] = 30; f.CurveC[1] = 80; f.CurvePct[1] = 100;
        Check(Runs(FanChoice.InForce(f), FanState.ProfileCustom, "40:30,80:100"), "a custom curve in force, with the points in use only");
        f.Points = 0;
        Equal(null, FanChoice.InForce(f), "a custom curve without points");
        f.Profile = FanState.ProfilePerformance + 1; f.Points = 2;
        Equal(null, FanChoice.InForce(f), "a curve with a number that this app does not know");
    }
}
