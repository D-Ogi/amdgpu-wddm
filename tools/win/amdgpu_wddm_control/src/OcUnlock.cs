// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The overclock unlock by cooling type (docs/design/dpm.md, "Overclock tiers"; docs/hardware.md). The person names the
// cooler on the board and accepts the risks once; the app then stores a tier, never a clock or a voltage:
// the driver takes every number from its own compiled envelope of that tier (driver/shim/include/bc250_oc.h) and
// reports the envelopes in the board capability query (ABI 2, BoardCapabilities.cs). The tier is tied to this board:
// OcTierBoard holds the board fingerprint the driver reports, and a start on another board deletes both values.
// A positively identified BC-250 only: every other device gets "not supported" and no control.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;

namespace AmdgpuWddmControl
{
    public static class OcUnlock
    {
        public const string TierName = "OcTier", BoardName = "OcTierBoard", LastReasonName = "OcTierLastReason";
        public const string CpuMaxName = "CpuMaxMHz", CpuUvName = "CpuUvSteps";
        // enum bc250_oc_reason (driver/shim/include/bc250_oc.h)
        public const uint ReasonInvalid = 2, ReasonUnbound = 4, ReasonBoardChanged = 5, ReasonUncleanStop = 6, ReasonCount = 7;
        public const uint None = 0, Air = 1, Liquid = 2;
        public const string Action = "oc-tier";

        static BoardCapabilities C { get { return BoardCapabilities.Current; } }
        // ABI 2 and later carry the overclock words (ABI 3 adds the default CPU temperature cap after them).
        static bool Abi2 { get { return C[4] >= 2; } }

        // The board can take a tier: a supported BC-250 with the GPU and CPU controls admitted, and a driver that
        // reports the overclock words and a board fingerprint.
        public static bool Available { get { return C.Allows(BoardCapabilities.Gpu | BoardCapabilities.Cpu) && Abi2 && C[142] != 0; } }
        public static uint Effective { get { return Available ? C[139] : None; } }
        public static uint Stored { get { return Abi2 ? C[140] : None; } }
        public static uint Reason { get { return Abi2 ? C[141] : 0; } }
        public static uint Board { get { return Abi2 ? C[142] : 0; } }

        public static bool IsTier(uint tier) { return tier == None || tier == Air || tier == Liquid; }

        // The envelope of a tier as the driver reports it; the plain envelope without ABI 2.
        public static uint GpuMaxMHz(uint tier) { return Abi2 && tier < 3 ? C[144 + (int)tier * 4] : C[10]; }
        public static uint GpuMaxMv(uint tier) { return Abi2 && tier < 3 ? C[145 + (int)tier * 4] : C[14]; }
        public static uint CpuMaxMHz(uint tier) { return Abi2 && tier < 3 ? C[146 + (int)tier * 4] : C[18]; }
        public static uint CpuUvMaxSteps(uint tier) { return Abi2 && tier < 3 ? C[147 + (int)tier * 4] : C[21]; }

        // The clock points above the plain ceiling that a tier admits, lowest first: ABI 4 fine grid when present.
        public static uint[] GpuClocks(uint tier)
        {
            if (!Abi2) return new uint[0];
            uint top = GpuMaxMHz(tier);
            if (C[4] >= 4 && C[194] > 0)
                return Enumerable.Range(0, (int)C[194]).Select(i => C[292 + i * 3]).Where(mhz => mhz > C[10] && mhz <= top).ToArray();
            return Enumerable.Range(0, 3).Select(i => C[156 + i * 3]).Where(mhz => mhz > C[10] && mhz <= top).ToArray();
        }

        // The least CPU undervolt, in steps, that a clock limit needs under a tier. 0 up to the release bound;
        // uint.MaxValue for a clock no tier admits. Matches bc250_oc_cpu_min_uv_steps (100 MHz ceiling buckets
        // above 3500 MHz, so 3550..3600 MHz map to the 3600 MHz bucket, 3650..3700 MHz to 3700 MHz, and so on).
        public static uint CpuMinUvSteps(uint mhz)
        {
            if (mhz <= C[18]) return 0;
            if (!Abi2 || mhz <= 3500 || mhz > 4100) return uint.MaxValue;
            return C[165 + (int)((mhz - 3501) / 100)];
        }

        // ---- the question -------------------------------------------------------------------------------------

        // The answer of the one dialog (MainForm.Oc.cs): the cooler, and the risks (oc.warn.1 to 3) accepted together.
        // Nothing is written before both are there. A board with the stock passive heatsink and no fan, or a person
        // who does not know, gets no tier. The tier stays with the board, so the next change does not ask again.
        public sealed class Answers
        {
            public uint Tier = None;
            public bool Accepted;
            public bool Complete { get { return (Tier == Air || Tier == Liquid) && Accepted; } }
            // The cooler is enough for this processor speed (0: no speed was asked for).
            public bool Reaches(uint cpuMHz) { return cpuMHz <= CpuMaxMHz(Tier); }
        }

        // ---- the writes ---------------------------------------------------------------------------------------

        // A tier and the board it belongs to, both or neither. A lower tier also brings the stored values above its
        // own limits down to them: the GPU ceiling, so the automatic clocks stay on with a value the driver takes as
        // written, and the processor limit and undervolt, which the driver refuses as a whole set at its next start
        // when one of them is above the tier of that start.
        public static List<RegWrite> PlanWrites(uint? storedTier, uint? storedBoard, uint? storedCeiling, uint tier, uint board,
            uint? storedCpuMHz = null, uint? storedCpuUv = null)
        {
            var writes = new List<RegWrite>();
            if (tier == None)
            {
                if (storedTier != null) writes.Add(RegWrite.Remove(DpmSettings.RegistryPath, TierName));
                if (storedBoard != null) writes.Add(RegWrite.Remove(DpmSettings.RegistryPath, BoardName));
            }
            else
            {
                if (storedTier != tier) writes.Add(RegWrite.Dword(DpmSettings.RegistryPath, TierName, tier));
                if (storedBoard != board) writes.Add(RegWrite.Dword(DpmSettings.RegistryPath, BoardName, board));
            }
            uint top = GpuMaxMHz(tier);
            if (storedCeiling != null && storedCeiling.Value > top) writes.Add(RegWrite.Dword(DpmSettings.RegistryPath, "DpmMaxMHz", top));
            uint cpu = CpuMaxMHz(tier), uv = Math.Max(CpuUvMaxSteps(tier), C.WideCpuActive ? C.CpuWideUvMaxSteps : 0u);
            if (storedCpuMHz != null && storedCpuMHz.Value > cpu) writes.Add(RegWrite.Dword(DpmSettings.RegistryPath, CpuMaxName, cpu));
            if (storedCpuUv != null && storedCpuUv.Value > uv) writes.Add(RegWrite.Dword(DpmSettings.RegistryPath, CpuUvName, uv));
            return writes;
        }

        // The writes of PlanWrites that lower a stored value to the new limits. The card does not show them, so the plan
        // says so and the window asks before it (PlainPlan.AsksFirst).
        public static void NoteLowered(ActionPlan p)
        {
            var lowered = Lowered(p);
            if (lowered.Count == 0) return;
            p.LowersSaved = true;
            p.Notes.Add("Stored values above the limits of the new choice are lowered to those limits: " + string.Join(", ", lowered) + ".");
            p.PlainNotes.Add(Strings.T("oc.note.lowered"));
        }

        static List<string> Lowered(ActionPlan p)
        {
            return p.Writes.Where(w => !w.Delete && (w.Name == "DpmMaxMHz" || w.Name == CpuMaxName || w.Name == CpuUvName))
                .Select(w => w.Name + "=" + w.Number.ToString(CultureInfo.InvariantCulture)).ToList();
        }

        // What the person agreed to: the card, and for an action with a cooler everything that the plan does on it. The
        // window sends it to the helper (--shown), which plans again from its own reading: numbers chosen for one card are
        // not for another one. A reading before a trial changes nothing, so it does not count. Null: an action that needs no
        // control of the card.
        public static string Shown(ActionPlan p)
        {
            if (BoardCapabilities.ActionPermission(p.Action) == 0) return null;
            if (p.Action != Action && p.Action != CpuSpeed.Action) return p.Board.ToString("X8", CultureInfo.InvariantCulture);
            var writes = p.Writes.Select(w => w.Name + (w.Delete ? "-" : "=" + w.Number.ToString(CultureInfo.InvariantCulture)));
            // Nothing but a processor trial follows a reading here. Another request would stop the plan at this cast.
            var requests = p.TuneSteps.Concat(new[] { p.Tune }).Where(t => t != null && !(t is CpuReadback)).Cast<CpuTrial>()
                .Select(t => string.Format(CultureInfo.InvariantCulture, "{0}={1}/{2}", t.Kind, t.MaxMHz, t.UvSteps));
            return string.Join(",", new[] { p.Board.ToString("X8", CultureInfo.InvariantCulture) }.Concat(writes).Concat(requests));
        }

        public static bool IsShown(string text) { return text != null && Regex.IsMatch(text, @"\A[0-9A-F]{8}(,([A-Za-z]+(=[0-9]+|-)|cpu-trial=[0-9]+/[0-9]+))*\z"); }

        // Why the plan of the helper is not the one that the window showed, or null.
        public static string NotAsShown(ActionPlan p, string shown)
        {
            var now = Shown(p);
            return shown == null || shown == now ? null
                : "This is not the change that the window showed (" + shown + ", now " + now + ").";
        }

        // ---- the texts ----------------------------------------------------------------------------------------

        public static string TierText(uint tier)
        {
            return Strings.T(tier == Air ? "oc.tier.air" : tier == Liquid ? "oc.tier.liquid" : "oc.tier.none");
        }

        // Why this start does not run the tier that was chosen, or null. lastReason is the driver's record
        // OcTierLastReason: the start that deletes a tier after an unexpected stop writes it, and a later start with
        // nothing stored leaves it as it is, so the notice stays until the person chooses again.
        public static string ProblemText(uint? lastReason)
        {
            uint r = Reason;
            if (r == ReasonUncleanStop || (r == 0 && Stored == None && lastReason == ReasonUncleanStop)) return Strings.T("oc.state.unclean");
            if (r == ReasonBoardChanged) return Strings.T("oc.state.board-changed");
            if (r == ReasonUnbound) return Strings.T("oc.state.unbound");
            return r == ReasonInvalid ? Strings.T("oc.state.invalid") : null;
        }

        // What this start runs, or why that is not what was chosen.
        public static string StateText(uint? lastReason = null)
        {
            if (!Available) return Strings.T("board.unsupported");
            uint e = Effective;
            return ProblemText(lastReason) ??
                Strings.T("oc.state.runs", TierText(e), GpuMaxMHz(e), CpuMaxMHz(e)) + (Stored != e ? " " + Strings.T("oc.state.pending") : "");
        }

        // The text of the plan's one write of the tier (PlainPlan.LineId).
        public static string LineId(RegWrite w)
        {
            if (w.Name == TierName) return w.Delete || w.Number == None ? "plan.line.oc-off" : w.Number == Liquid ? "plan.line.oc-liquid" : "plan.line.oc-air";
            if (w.Name == BoardName) return w.Delete ? "plan.line.oc-off" : "plan.line.oc-board";
            return null;
        }
    }
}
