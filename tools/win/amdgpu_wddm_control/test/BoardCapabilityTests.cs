// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
using System;
using System.IO;
using AmdgpuWddmControl;

partial class UnitTests
{
    static void BoardCapabilityTests(string repo, string header)
    {
        int size;
        string flatHeader = header.Replace("BC250_BOARD_GPU_POINT GpuPoints[16]", "unsigned long GpuPoints[48]")
            .Replace("BC250_BOARD_FAN_POINT FanPresets[3][8]", "unsigned long FanPresets[48]")
            .Replace("BC250_BOARD_OC_TIER OcTiers[3]", "unsigned long OcTiers[12]").Replace("BC250_BOARD_GPU_POINT OcPoints[3]", "unsigned long OcPoints[9]")
            .Replace("BC250_BOARD_GPU_POINT FineGpuPoints[BC250_BOARD_CAPS_FINE_GPU_MAX]", "unsigned long FineGpuPoints[96]")
            .Replace("BC250_BOARD_GPU_POINT FineOcPoints[BC250_BOARD_CAPS_FINE_OC_MAX]", "unsigned long FineOcPoints[24]");
        var layout = Layout(flatHeader, "BC250_ESCAPE_BOARD_CAPS", out size);
        Equal(BoardCapabilities.Bytes, size, "board capability ABI size");
        string[] fields = ("Magic Command Status NtStatus AbiVersion ProviderId Flags Reason " +
            "GpuMinMHz GpuFloorMHz GpuMaxMHz GpuStepMHz GpuPointCount GpuMinMv GpuMaxMv GpuUndervoltMv GpuHotMc " +
            "CpuMinMHz CpuMaxMHz CpuLabMaxMHz CpuStepMHz CpuUvMaxSteps CpuTempMinC CpuTempMaxC CpuRefuseMv CpuStockMask CpuFullMask CpuCoreCount " +
            "FanMinC FanMaxC FanFloorPct FanFullPct FanEmergencyMc FanPointMin FanPointMax FanLeaseMinMs FanLeaseMaxMs FanLeaseDefaultMs").Split(' ');
        for (int i = 0; i < fields.Length; i++) Equal(i * 4, layout[fields[i]], "capability offset " + fields[i]);
        Equal(152, layout["GpuPoints"], "capability GPU vector offset");
        Equal(344, layout["FanPresetCounts"], "capability preset counts offset");
        Equal(356, layout["FanPresets"], "capability preset vector offset");
        Equal(548, layout["GpuDefaultMaxMHz"], "capability default ceiling offset");
        Equal(552, layout["CpuStockCoreCount"], "capability stock count offset");
        Equal(556, layout["OcTier"], "capability overclock tier offset");
        Equal(576, layout["OcTiers"], "capability overclock envelope offset");
        Equal(624, layout["OcPoints"], "capability overclock point offset");
        Equal(660, layout["OcCpuMinUvSteps"], "capability overclock undervolt offset");
        Equal(684, layout["CpuDefaultTempC"], "capability default CPU cap offset");
        Equal(688, layout["Reserved"], "capability reserved offset");
        Equal(768, layout["FineGpuStepMHz"], "capability ABI 4 fine step offset");
        Equal(784, layout["FineGpuPoints"], "capability ABI 4 fine GPU points offset");
        Equal(1168, layout["FineOcPoints"], "capability ABI 4 fine OC points offset");
        Equal(1264, layout["ReservedV4"], "capability ABI 4 reserved offset");
        Equal(1280, layout["GpuWideMinMv"], "capability ABI 5 wide GPU min offset");
        Equal(1284, layout["GpuWideUndervoltMv"], "capability ABI 5 wide GPU depth offset");
        Equal(1288, layout["CpuWideUvMaxSteps"], "capability ABI 5 wide CPU steps offset");
        Equal(1292, layout["PowerCapMinW"], "capability ABI 5 power cap min offset");
        Equal(1296, layout["PowerCapMaxW"], "capability ABI 5 power cap max offset");
        Equal(1300, layout["PowerCapStepW"], "capability ABI 5 power cap step offset");
        Equal(1304, layout["WideFlags"], "capability ABI 5 wide flags offset");
        Equal(1308, layout["ReservedV5"], "capability ABI 5 reserved offset");
        var raw = File.ReadAllBytes(Environment.GetEnvironmentVariable("AMDGPU_WDDM_BOARD_FIXTURE"));
        var valid = BoardCapabilities.Parse(raw);
        FamilyFunctionTests(raw);
        BoardCapabilities.Replace(null);
        Check(!BoardCapabilities.Current.Allows(BoardCapabilities.Fan), "no implicit legacy board admission");
        Check(Tuner.Points == 0 && DpmSettings.CeilingChoices.Length == 0, "no fallback ranges");
        foreach (string action in new[] { "fan-auto", "fan-boost-off", "tune-reset", "cpu-disable", "core-mask", "set-clocks", "cu-confirm", "undo", "reset-defaults" })
            Check(BoardCapabilities.ActionPermission(action) != 0, "elevated action gated " + action);
        var snapshot = new RecoverySnapshot { DriverInstalled = true };
        foreach (string action in new[] { "fan-auto", "fan-test", "cpu-enable", "core-mask", "set-clocks", "tune-reset", "undo", "reset-defaults" })
            Check(Recovery.Plan(action, snapshot).Refusal != null, "unknown board refuses actual plan " + action);
        Check(!CpuTuning.ValidClock(2800) && !CpuTuning.ValidSteps(0) && !CpuTuning.ValidMask(0), "unknown CPU range never admits zero");
        int rejectedPoint;
        Check(Tuner.Check(new uint[0], null, out rejectedPoint) != CurveError.Ok, "unknown empty curve refused");
        Check(FanCurves.Check(new uint[0], new uint[0], out rejectedPoint) != FanCurveError.Ok, "unknown empty fan refused");
        for (int i = 0; i < 192; i++) {
            // Word 142 is the board fingerprint: any value is a valid one.
            if (i < 139 && i != 4 && i != 5 && i != 6 && i != 12 && i != 86 || i == 142) continue;
            byte[] bad = (byte[])raw.Clone();
            Array.Copy(BitConverter.GetBytes(uint.MaxValue), 0, bad, i*4, 4);
            bool refused = false;
            try { BoardCapabilities.Parse(bad); } catch (FormatException) { refused = true; }
            Check(refused, "malformed capability word " + i);
        }
        var unknown = new byte[BoardCapabilities.Bytes];
        Array.Copy(raw, unknown, 20);
        Array.Copy(BitConverter.GetBytes(1u), 0, unknown, 28, 4);
        Check(!BoardCapabilities.Parse(unknown).Allows(BoardCapabilities.Memory), "unknown board unsupported");
        var inactive = (byte[])raw.Clone();
        Array.Copy(BitConverter.GetBytes(1u), 0, inactive, 24, 4);
        Array.Copy(BitConverter.GetBytes(2u), 0, inactive, 28, 4);
        Check(!BoardCapabilities.Parse(inactive).Allows(BoardCapabilities.Gpu), "inactive board cannot mutate");
        BoardCapabilities.Replace(valid);
        Check(valid.Allows(30), "actual provider fixture allows supported controls");
        Equal(1000u, DpmSettings.MinMHz, "provider keeps the fixed-start operating floor at 1000 MHz");
        Equal(2000u, DpmSettings.DefaultMaxMHz, "provider advertises a 2000 MHz automatic ceiling");
        Equal(500u, valid[8], "provider includes the 500 MHz idle operating point");
        Check(Tuner.Table().Length == valid.GpuVoltages.Length && Tuner.Table().Length == 11 && Tuner.FloorMv == valid[13], "curve uses 100 MHz provider anchors");
        Equal(21, valid.GpuClocks.Length, "ABI 4 provider advertises 21 qualified 50 MHz clocks (1000..2000)");
        Equal(50u, valid.GpuFineStepMHz, "ABI 4 provider advertises 50 MHz fine step");
        Check(CpuTuning.MinMHz == valid[17] && FanCurves.FloorPct == valid[30], "CPU/fan use provider");
        // ABI 5: carries ABI 4 fine clock grid plus opt-in wide-UV and software power-cap envelope bounds.
        Equal(5u, valid[4], "provider answers board-caps ABI 5");
        Equal(700u, valid.GpuWideMinMv, "ABI 5 advertises 700 mV wide GPU floor");
        Equal(300u, valid.GpuWideUndervoltMv, "ABI 5 advertises 300 mV wide GPU undervolt depth");
        Equal(40u, valid.CpuWideUvMaxSteps, "ABI 5 advertises 40 wide CPU CO steps");
        Equal(60u, valid.PowerCapMinW, "ABI 5 advertises 60 W power-cap min");
        Equal(150u, valid.PowerCapMaxW, "ABI 5 advertises 150 W power-cap max");
        Equal(5u, valid.PowerCapStepW, "ABI 5 advertises 5 W power-cap step");
        Check(!valid.WideGpuActive && !valid.WideCpuActive && !valid.PowerCapActive, "ABI 5 stock start has wide flags clear");
        Equal(87u, CpuTuning.DefaultTempC, "provider advertises the 87 C default CPU cap");
        Check(CpuTuning.ValidTemp(CpuTuning.DefaultTempC) && CpuTuning.DefaultTempC < CpuTuning.MaxTempC, "default cap inside the band, below the firmware cap");
        // An ABI 4 driver (1280 bytes) keeps the 50 MHz fine grid and has wide flags clear.
        var abi4 = new byte[BoardCapabilities.Abi4Bytes];
        Array.Copy(raw, abi4, BoardCapabilities.Abi4Bytes);
        Array.Copy(BitConverter.GetBytes(4u), 0, abi4, 16, 4);
        var parsedAbi4 = BoardCapabilities.Parse(abi4);
        Equal(21, parsedAbi4.GpuClocks.Length, "ABI 4 1280-byte reply keeps 50 MHz grid (21 clocks)");
        Check(!parsedAbi4.WideGpuActive && !parsedAbi4.WideCpuActive && parsedAbi4.PowerCapMinW == 0, "ABI 4 has no wide envelope");
        // An ABI 3 driver (768 bytes) falls back cleanly to the 100 MHz anchor grid.
        var abi3 = new byte[BoardCapabilities.Abi3Bytes];
        Array.Copy(raw, abi3, BoardCapabilities.Abi3Bytes);
        Array.Copy(BitConverter.GetBytes(3u), 0, abi3, 16, 4);
        var parsedAbi3 = BoardCapabilities.Parse(abi3);
        Equal(11, parsedAbi3.GpuClocks.Length, "ABI 3 768-byte reply uses 100 MHz grid (11 clocks)");
        Equal(100u, parsedAbi3.GpuFineStepMHz, "ABI 3 fine step falls back to 100 MHz");
        // An ABI 2 driver (tester.36 and older) applies no default cap: the firmware's own stays in force.
        var abi2 = new byte[BoardCapabilities.Abi3Bytes];
        Array.Copy(raw, abi2, BoardCapabilities.Abi3Bytes);
        Array.Copy(BitConverter.GetBytes(2u), 0, abi2, 16, 4);
        Array.Copy(BitConverter.GetBytes(0u), 0, abi2, 171 * 4, 4);
        BoardCapabilities.Replace(BoardCapabilities.Parse(abi2));
        Equal(CpuTuning.MaxTempC, CpuTuning.DefaultTempC, "ABI 2 default cap is the firmware cap");
        // ABI 5 wide-UV active: unlocks 700 mV GPU curve floor and 40 CPU CO steps on stock OcTier=0.
        {
            var wide = (byte[])raw.Clone();
            Array.Copy(BitConverter.GetBytes(BoardCapabilities.WideGpu | BoardCapabilities.WideCpu | BoardCapabilities.WidePowerCap), 0, wide, 326 * 4, 4);
            var parsedWide = BoardCapabilities.Parse(wide);
            BoardCapabilities.Replace(parsedWide);
            Check(parsedWide.WideGpuActive && parsedWide.WideCpuActive && parsedWide.PowerCapActive, "ABI 5 wide flags active");
            Equal(700u, Tuner.FloorMv, "wide GPU UV lowers Tuner.FloorMv to 700 mV");
            Equal(300u, Tuner.BandMv, "wide GPU UV expands Tuner.BandMv to 300 mV");
            Equal(40u, CpuTuning.MaxSteps, "wide CPU UV raises CpuTuning.MaxSteps to 40 at OcTier=0");
            int wideLvl;
            var wideCurve = new uint[] { 700, 720, 740, 760, 780, 800, 820, 840, 860, 880, 900 };
            Equal(CurveError.Ok, Tuner.Check(wideCurve, null, out wideLvl), "wide GPU UV admits 700..900 mV curve");
            wideCurve[0] = 699;
            Equal(CurveError.Range, Tuner.Check(wideCurve, null, out wideLvl), "wide GPU UV refuses 699 mV");
            wideCurve[0] = 825;
            Equal(CurveError.Floor, Tuner.Check(wideCurve, null, out wideLvl), "wide GPU UV refuses 1000 MHz above 820 mV");
            // Removing an OC tier preserves stored wide CPU CO steps (<= 40) when CpuWideUv is active.
            var widePlans = OcUnlock.PlanWrites(1, 0x1234, 2200, OcUnlock.None, 0x1234, 3900, 30);
            Check(!widePlans.Exists(w => w.Name == OcUnlock.CpuUvName), "wide CPU UV: OcUnlock.PlanWrites preserves 30 CO steps when removing OC tier");
        }
        BoardCapabilities.Replace(valid);
        foreach (var w in new[] { new[] { 4u, 2u, 171u, 87u }, new[] { 4u, 3u, 171u, 0u }, new[] { 4u, 3u, 171u, 84u }, new[] { 4u, 3u, 171u, 101u }, new[] { 4u, 6u, 171u, 87u } }) {
            byte[] bad = w[1] <= 3 ? (byte[])abi3.Clone() : (byte[])raw.Clone();
            Array.Copy(BitConverter.GetBytes(w[1]), 0, bad, (int)w[0] * 4, 4);
            Array.Copy(BitConverter.GetBytes(w[3]), 0, bad, (int)w[2] * 4, 4);
            bool refused = false;
            try { BoardCapabilities.Parse(bad); } catch (FormatException) { refused = true; }
            Check(refused, "default cap refused: ABI " + w[1] + " word 171 = " + w[3]);
        }
        // ABI 4/5 negative controls: size mismatch, non-zero reserved words, bad fine step, falling voltage, anchor mismatch, bad wide bounds.
        {
            var shortAbi4 = (byte[])abi3.Clone();
            Array.Copy(BitConverter.GetBytes(4u), 0, shortAbi4, 16, 4);
            bool refused = false;
            try { BoardCapabilities.Parse(shortAbi4); } catch (FormatException) { refused = true; }
            Check(refused, "ABI 4 refused when buffer is only 768 bytes");
            var shortAbi5 = (byte[])abi4.Clone();
            Array.Copy(BitConverter.GetBytes(5u), 0, shortAbi5, 16, 4);
            refused = false;
            try { BoardCapabilities.Parse(shortAbi5); } catch (FormatException) { refused = true; }
            Check(refused, "ABI 5 refused when buffer is only 1280 bytes");
        }
        foreach (var badWord in new[] {
            new[] { 195u, 1u },        // FineReserved0 non-zero
            new[] { 316u, 1u },        // ReservedV4[0] non-zero
            new[] { 192u, 0u },        // FineGpuStepMHz == 0
            new[] { 192u, 30u },       // FineGpuStepMHz does not divide GpuStepMHz
            new[] { 192u, 200u },      // FineGpuStepMHz > GpuStepMHz
            new[] { 230u, 819u },      // FineGpuPoints[11].Mv (1050 MHz) falls below 820 mV
            new[] { 227u, 825u },      // FineGpuPoints[10].Mv (1000 MHz anchor) disagrees with GpuPoints[5] (820 mV)
            new[] { 296u, 1040u },     // FineOcPoints[1].Mv (2100 MHz anchor) disagrees with OcPoints[0] (1050 mV)
            new[] { 320u, 825u },      // GpuWideMinMv > GpuMinMv
            new[] { 321u, 10u },       // GpuWideUndervoltMv < GpuUndervoltMv
            new[] { 322u, 10u },       // CpuWideUvMaxSteps < CpuUvMaxSteps
            new[] { 325u, 7u },        // PowerCapStepW does not divide max - min
            new[] { 326u, 8u },        // unknown WideFlags bit
            new[] { 327u, 1u },        // ReservedV5 non-zero
        }) {
            var bad = (byte[])raw.Clone();
            Array.Copy(BitConverter.GetBytes(badWord[1]), 0, bad, (int)badWord[0] * 4, 4);
            if (badWord[0] == 227u || badWord[0] == 296u) {
                uint vid = (1550u - badWord[1]) * 160u / 1000u;
                Array.Copy(BitConverter.GetBytes(vid), 0, bad, ((int)badWord[0] + 1) * 4, 4);
            }
            bool refused = false;
            try { BoardCapabilities.Parse(bad); } catch (FormatException) { refused = true; }
            Check(refused, "ABI 4 fine-grid bad word " + badWord[0] + " = " + badWord[1] + " refused");
        }
    }
}
