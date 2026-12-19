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
        var raw = File.ReadAllBytes(Environment.GetEnvironmentVariable("AMDGPU_WDDM_BOARD_FIXTURE"));
        var valid = BoardCapabilities.Parse(raw);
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
        // ABI 4: carries ABI 3 default CPU temperature cap plus the 50 MHz fine clock grid.
        Equal(4u, valid[4], "provider answers board-caps ABI 4");
        Equal(87u, CpuTuning.DefaultTempC, "provider advertises the 87 C default CPU cap");
        Check(CpuTuning.ValidTemp(CpuTuning.DefaultTempC) && CpuTuning.DefaultTempC < CpuTuning.MaxTempC, "default cap inside the band, below the firmware cap");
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
        BoardCapabilities.Replace(valid);
        foreach (var w in new[] { new[] { 4u, 2u, 171u, 87u }, new[] { 4u, 3u, 171u, 0u }, new[] { 4u, 3u, 171u, 84u }, new[] { 4u, 3u, 171u, 101u }, new[] { 4u, 5u, 171u, 87u } }) {
            byte[] bad = w[1] <= 3 ? (byte[])abi3.Clone() : (byte[])raw.Clone();
            Array.Copy(BitConverter.GetBytes(w[1]), 0, bad, (int)w[0] * 4, 4);
            Array.Copy(BitConverter.GetBytes(w[3]), 0, bad, (int)w[2] * 4, 4);
            bool refused = false;
            try { BoardCapabilities.Parse(bad); } catch (FormatException) { refused = true; }
            Check(refused, "default cap refused: ABI " + w[1] + " word 171 = " + w[3]);
        }
        // ABI 4 negative controls: size mismatch, non-zero reserved words, bad fine step, falling voltage, anchor mismatch.
        {
            var shortAbi4 = (byte[])abi3.Clone();
            Array.Copy(BitConverter.GetBytes(4u), 0, shortAbi4, 16, 4);
            bool refused = false;
            try { BoardCapabilities.Parse(shortAbi4); } catch (FormatException) { refused = true; }
            Check(refused, "ABI 4 refused when buffer is only 768 bytes");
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
