// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Board envelope from the driver's software-only capability query. No legacy-driver defaults.
using System;
using System.Linq;

namespace AmdgpuWddmControl
{
    public sealed class BoardCapabilities
    {
        public const int Bytes = 1312;
        public const int Abi4Bytes = 1280;
        public const int Abi3Bytes = 768;
        public const uint Fan = 2, Gpu = 4, Cpu = 8, Memory = 16;
        public const uint WideGpu = 1, WideCpu = 2, WidePowerCap = 4;
        readonly uint[] words;
        readonly DriverFamilyPciEntry board;
        BoardCapabilities(uint[] value, DriverFamilyPciEntry entry = null) { words = value; board = entry; }
        // The board in force for the whole process. A decision reads several of its values, so it changes only between two
        // decisions: on the thread of the window (MainForm.Apply), or before the work of a run without a window.
        // Other threads (the support report) can read it at that time: one read of Current for each decision there, or Decide.
        static volatile BoardCapabilities current = new BoardCapabilities(new uint[328]);
        // The board of the decision that runs on this thread, or null.
        [ThreadStatic] static BoardCapabilities held;
        public static BoardCapabilities Current { get { return held ?? current; } }
        // One decision for one board: everything that it reads here is of the board in force at its start. A Replace in the
        // middle, on any thread, is for the next decision. The result must not read Current later.
        public static T Decide<T>(Func<T> decision)
        {
            var outer = held;
            held = Current;
            try { return decision(); }
            finally { held = outer; }
        }
        public static void Replace(BoardCapabilities value) { current = value ?? new BoardCapabilities(new uint[328]); }
        public uint this[int i] { get { return words[i]; } }
        // Only the KMD can confirm BC250_BOARD_MEMORY_PROVIDER_BC250_ABL (1).
        // Its active interface flags and the manifest must both allow the operation.
        bool Active(uint permission) { return words[5] == 1 && words[7] == 0 && (words[6] & (1 | permission)) == (1 | permission); }
        internal bool HasFunction(string name, uint permission)
        {
            return Active(permission) && board != null && board.Functions.Contains(name);
        }
        public bool Allows(uint permission)
        {
            return Active(permission) && board != null &&
                ((permission & Fan) == 0 || board.Functions.Contains("fan")) &&
                ((permission & Memory) == 0 || board.Functions.Contains("uma")) &&
                ((permission & (Gpu | Cpu)) == 0 || (board.Functions.Contains("clocks") && board.Functions.Contains("voltage"))) &&
                ((permission & Cpu) == 0 || board.Functions.Contains("cores"));
        }

        internal bool AllowsAction(string action)
        {
            uint permission = ActionPermission(action ?? "");
            if (permission == 0) return true;
            // These actions share a GPU interface but each uses only one function.
            if (action == "enable-dpm" || action == "set-clocks") return HasFunction("clocks", permission);
            if (action.StartsWith("cu-", StringComparison.Ordinal)) return HasFunction("cu-mode", permission);
            if (action == "undo" || action == "reset-defaults") return Allows(permission) && HasFunction("cu-mode", Gpu);
            return Allows(permission);
        }
        public bool WideGpuActive { get { return words[4] >= 5 && (words[326] & WideGpu) != 0; } }
        public bool WideCpuActive { get { return words[4] >= 5 && (words[326] & WideCpu) != 0; } }
        public bool PowerCapActive { get { return words[4] >= 5 && (words[326] & WidePowerCap) != 0; } }
        public uint GpuWideMinMv { get { return words[4] >= 5 && words[320] > 0 ? words[320] : words[13]; } }
        public uint GpuWideUndervoltMv { get { return words[4] >= 5 && words[321] > 0 ? words[321] : words[15]; } }
        public uint CpuWideUvMaxSteps { get { return words[4] >= 5 && words[322] > 0 ? words[322] : words[21]; } }
        public uint PowerCapMinW { get { return words[4] >= 5 ? words[323] : 0; } }
        public uint PowerCapMaxW { get { return words[4] >= 5 ? words[324] : 0; } }
        public uint PowerCapStepW { get { return words[4] >= 5 ? words[325] : 0; } }
        // V/F curve anchor points (100 MHz grid from the lab floor up, matching BC250_ESCAPE_DPM_CURVE).
        public uint[] GpuVoltages { get { return Enumerable.Range(0, (int)words[12]).Where(i => words[38 + i * 3] >= words[9]).Select(i => words[39 + i * 3]).ToArray(); } }
        // Qualified GPU clocks from the lab floor up: ABI 4 fine grid (50 MHz) when advertised, else ABI 1..3 100 MHz grid.
        public uint[] GpuClocks
        {
            get
            {
                if (words[4] >= 4 && words[193] > 0)
                    return Enumerable.Range(0, (int)words[193]).Where(i => words[196 + i * 3] >= words[9]).Select(i => words[196 + i * 3]).ToArray();
                return Enumerable.Range(0, (int)words[12]).Where(i => words[38 + i * 3] >= words[9]).Select(i => words[38 + i * 3]).ToArray();
            }
        }
        public uint GpuFineStepMHz { get { return words[4] >= 4 && words[192] > 0 ? words[192] : words[11]; } }
        public bool FanPreset(uint profile, out uint[] c, out uint[] pct)
        {
            c = pct = null;
            if (profile < 1 || profile > 3 || !Allows(Fan)) return false;
            int n = (int)words[85 + profile], start = 89 + ((int)profile - 1) * 16;
            c = Enumerable.Range(0, n).Select(i => words[start + 2 * i]).ToArray();
            pct = Enumerable.Range(0, n).Select(i => words[start + 2 * i + 1]).ToArray();
            return true;
        }
        public static uint ActionPermission(string action)
        {
            if (action.StartsWith("fan-", StringComparison.Ordinal)) return Fan;
            // Both store a cooler profile, which sets the envelope of the graphics and the processor.
            if (action == OcUnlock.Action || action == CpuSpeed.Action) return Gpu | Cpu;
            if (action.StartsWith("cpu-", StringComparison.Ordinal) || action == "core-mask") return Cpu;
            if (action.StartsWith("tune-", StringComparison.Ordinal) || action.StartsWith("cu-", StringComparison.Ordinal) || action == "enable-dpm" || action == "set-clocks") return Gpu;
            // These broad operations can restore/remove board policy and need all policy owners admitted.
            if (action == "undo" || action == "reset-defaults") return Fan | Gpu | Cpu;
            return 0;
        }
        // What a card or a setting of the window needs is the Needs column of SettingsSearch.Index, and
        // SettingsSearch.AllowedHere answers it for the board in force.
        static void Require(bool condition) { if (!condition) throw new FormatException("Invalid board capabilities"); }
        public static BoardCapabilities Parse(byte[] b)
        {
            return Parse(b, DriverFamilies.Manifest);
        }

        internal static BoardCapabilities Parse(byte[] b, DriverFamilyManifest manifest)
        {
            Require(b != null && (b.Length == Bytes || b.Length == Abi4Bytes || b.Length == Abi3Bytes));
            int nWords = b.Length / 4;
            var w = new uint[328];
            for (int i = 0; i < nWords; ++i) w[i] = BitConverter.ToUInt32(b, i * 4);
            // ABI 1 is a driver older than the overclock tiers: words 139 and up are zero. ABI 2 carries them
            // (driver/kmd/bc250kmd_escape.h, OcTier .. OcCpuMinUvSteps) and keeps 171 and up zero. ABI 3 adds the
            // default CPU temperature cap in word 171 (CpuDefaultTempC) and keeps 172 and up zero. ABI 4 appends the
            // 50 MHz fine GPU clock grid at word 192 (bytes 768..1279). ABI 5 appends wide-UV and software power-cap
            // bounds at word 320 (bytes 1280..1311).
            Require(w[0] == KmdReply.Magic && w[1] == 33 && w[2] == 0 && w[3] == 0 && w[4] >= 1 && w[4] <= 5);
            Require(b.Length >= Abi4Bytes || w[4] <= 3);
            Require(b.Length == Bytes || w[4] <= 4);
            Require((w[6] & ~31u) == 0 && w[7] <= 2);
            if (w[4] < 4) Require(w.Skip(w[4] == 1 ? 139 : w[4] == 2 ? 171 : 172).All(x => x == 0));
            else Require(w.Skip(172).Take(20).All(x => x == 0));
            if (w[4] < 5) Require(w.Skip(320).All(x => x == 0));
            if (w[5] == 0) { Require(w[6] == 0 && w[7] == 1 && w.Skip(8).All(x => x == 0)); return new BoardCapabilities(w); }
            Require(w[5] == 1 && (w[6] & 1) != 0 && w[7] != 1 && (w[7] == 0 || w[6] == 1));
            Require(w[8] > 0 && w[8] <= w[9] && w[9] <= w[10] && w[11] > 0 && w[12] > 0 && w[12] <= 16);
            Require(w[13] > 0 && w[13] <= w[14] && w[14] <= 1550 && w[15] <= w[14] && w[16] > 0);
            Require(w[18] <= int.MaxValue && w[18] - w[17] <= 102400 && w[23] <= int.MaxValue && w[23] - w[22] <= 256);
            Require(w[17] > 0 && w[17] <= w[18] && w[18] <= w[19] && w[20] > 0 && w[22] <= w[23] && w[24] > 0);
            Require(w[25] != 0 && (w[25] & ~w[26]) == 0 && w[27] > 0 && w[27] <= 32 && w[138] > 0 && w[138] <= w[27]);
            Require(w[29] <= int.MaxValue && w[29] - w[28] <= 256);
            Require(w[28] < w[29] && w[30] <= w[31] && w[31] <= 100 && w[32] > 0 && w[33] >= 2 && w[33] <= w[34] && w[34] <= 8);
            Require(w[35] > 0 && w[35] <= w[37] && w[37] <= w[36]);
            for (int i = 0; i < 16; i++) {
                int o = 38 + i * 3;
                if (i >= w[12]) { Require(w[o] == 0 && w[o+1] == 0 && w[o+2] == 0); continue; }
                Require(w[o] == (ulong)w[8] + (ulong)i * w[11] && w[o] <= w[10] && w[o+1] >= w[13] && w[o+1] <= w[14]);
                Require(w[o+2] == (1550 - w[o+1]) * 160 / 1000);
                if (i != 0) Require(w[o+1] >= w[o-2]);
            }
            Require(w[38 + ((int)w[12]-1)*3] == w[10] && w[137] >= w[9] && w[137] <= w[10] && (w[137] - w[8]) % w[11] == 0 && (w[9] - w[8]) % w[11] == 0);
            if (w[4] >= 2) ParseOverclock(w);
            // The cap that the driver applies when no CpuTempC is stored: a value of the band above.
            if (w[4] >= 3) Require(w[171] >= w[22] && w[171] <= w[23]);
            if (w[4] >= 4) ParseFineGrid(w);
            if (w[4] == 5) ParseWideEnvelope(w);
            for (int p = 0; p < 3; p++) {
                Require(w[86+p] >= w[33] && w[86+p] <= w[34]);
                for (int i = 0; i < 8; i++) {
                    int o = 89 + p*16 + i*2;
                    if (i >= w[86+p]) { Require(w[o] == 0 && w[o+1] == 0); continue; }
                    Require(w[o] >= w[28] && w[o] <= w[29] && w[o+1] >= w[30] && w[o+1] <= w[31]);
                    if (i != 0) Require(w[o] > w[o-2] && w[o+1] >= w[o-1]);
                }
            }
            return new BoardCapabilities(w, manifest.Bc250);
        }

        // ABI 4 fine GPU clock grid (words 192..319): FineGpuStepMHz, FineGpuPointCount, FineOcPointCount,
        // FineReserved0, FineGpuPoints[32], FineOcPoints[8], ReservedV4[4].
        static void ParseFineGrid(uint[] w)
        {
            Require(w[195] == 0 && w[316] == 0 && w[317] == 0 && w[318] == 0 && w[319] == 0);
            Require(w[192] > 0 && w[192] <= w[11] && w[11] % w[192] == 0);
            Require(w[193] > 0 && w[193] <= 32 && w[194] > 0 && w[194] <= 8);
            Require((w[9] - w[8]) % w[192] == 0 && (w[137] - w[8]) % w[192] == 0);
            uint stride = w[11] / w[192];
            Require((w[12] - 1) * stride + 1 == w[193] && 3 * stride == w[194]);
            for (int i = 0; i < 32; i++) {
                int o = 196 + i * 3;
                if (i >= w[193]) { Require(w[o] == 0 && w[o+1] == 0 && w[o+2] == 0); continue; }
                Require(w[o] == (ulong)w[8] + (ulong)i * w[192] && w[o] <= w[10] && w[o+1] >= w[13] && w[o+1] <= w[14]);
                Require(w[o+2] == (1550 - w[o+1]) * 160 / 1000);
                if (i != 0) Require(w[o+1] >= w[o-2]);
            }
            Require(w[196 + ((int)w[193] - 1) * 3] == w[10]);
            for (int i = 0; i < (int)w[12]; i++) {
                int a = 38 + i * 3, f = 196 + i * (int)stride * 3;
                Require(w[f] == w[a] && w[f+1] == w[a+1] && w[f+2] == w[a+2]);
            }
            for (int i = 0; i < 8; i++) {
                int o = 292 + i * 3;
                if (i >= w[194]) { Require(w[o] == 0 && w[o+1] == 0 && w[o+2] == 0); continue; }
                uint before = i == 0 ? w[197 + ((int)w[193] - 1) * 3] : w[o - 2];
                Require(w[o] == (ulong)w[10] + (ulong)(i + 1) * w[192] && w[o+1] >= before && w[o+1] <= 1550);
                Require(w[o+2] == (1550 - w[o+1]) * 160 / 1000);
            }
            Require(w[292 + ((int)w[194] - 1) * 3] == w[162]);
            for (int i = 0; i < 3; i++) {
                int a = 156 + i * 3, f = 292 + ((i + 1) * (int)stride - 1) * 3;
                Require(w[f] == w[a] && w[f+1] == w[a+1] && w[f+2] == w[a+2]);
            }
            for (int t = 1; t < 3; t++) {
                int o = 144 + t * 4;
                if (w[o] > w[10]) {
                    Require((w[o] - w[10]) % w[192] == 0);
                    Require(w[292 + ((int)((w[o] - w[10]) / w[192]) - 1) * 3 + 1] <= w[o+1]);
                }
            }
        }

        // ABI 5 wide-UV and software socket-power ceiling bounds (words 320..327).
        static void ParseWideEnvelope(uint[] w)
        {
            Require(w[320] > 0 && w[320] <= w[13]);
            Require(w[321] >= w[15] && w[321] <= w[14]);
            Require(w[322] >= w[21] && w[322] <= 255);
            Require(w[323] > 0 && w[323] <= w[324] && w[325] > 0 && (w[324] - w[323]) % w[325] == 0);
            Require((w[326] & ~(WideGpu | WideCpu | WidePowerCap)) == 0 && w[327] == 0);
        }

        // The overclock words of ABI 2 (OcUnlock.cs): the tier of this start, the three envelopes (tier 0 is the
        // plain envelope above), the clock points above the plain ceiling and the least CPU undervolt per clock.
        static void ParseOverclock(uint[] w)
        {
            Require(w[143] == 3 && w[139] < 3 && w[140] <= int.MaxValue && w[141] < OcUnlock.ReasonCount && (w[139] == 0 || w[142] != 0));
            Require(w[144] == w[10] && w[145] == w[14] && w[146] == w[18] && w[147] == w[21]);
            for (int i = 0; i < 3; i++) {
                int o = 156 + i * 3;
                uint before = i == 0 ? w[39 + ((int)w[12] - 1) * 3] : w[o - 2];
                Require(w[o] == (ulong)w[10] + (ulong)(i + 1) * w[11] && w[o+1] >= before && w[o+1] <= 1550);
                Require(w[o+2] == (1550 - w[o+1]) * 160 / 1000);
            }
            for (int t = 1; t < 3; t++) {
                int o = 144 + t * 4;
                Require(w[o] >= w[o-4] && w[o+1] >= w[o-3] && w[o+1] <= 1550 && w[o+2] >= w[o-2] && w[o+3] >= w[o-1]);
                Require(w[o] <= w[162] && (w[o] - w[10]) % w[11] == 0 && w[o+2] - w[17] <= 102400 && w[o+3] <= 255);
                if (w[o] > w[10]) Require(w[156 + ((int)((w[o] - w[10]) / w[11]) - 1) * 3 + 1] <= w[o+1]);
            }
            for (int i = 0; i < 6; i++) Require(w[165+i] <= w[155] && (i == 0 || w[165+i] >= w[164+i]));
        }
    }
}
