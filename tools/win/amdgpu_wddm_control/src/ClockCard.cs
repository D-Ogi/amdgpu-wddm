// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The clock card of the Graphics page without a window: what the GPU clock does now, what it will do after the next
// restart, what each of the two controls records, and what Apply would write. The driver reads DpmMode and DpmMaxMHz
// when it starts, so a change is a registry write that takes effect at the next start (Profiles.cs, DpmSettings).
// No WinForms here: MainForm.Games.cs draws the view and sends the picks back.
using System.Collections.Generic;

namespace AmdgpuWddmControl
{
    // What a person picked on the card and has not saved yet. The place holds these values, not the window.
    public sealed class ClockPicks
    {
        public bool? Automatic;             // null: as stored
        public uint? Ceiling;               // the picked ceiling, null: no ceiling. It counts only while Edited.
        public bool Edited;                 // whether Ceiling counts

        public bool HasPicks { get { return Automatic != null || Edited; } }

        // After Apply, and when a person leaves the page without saving: the card shows the stored values again.
        public void Discard()
        {
            Automatic = null;
            Ceiling = null;
            Edited = false;
        }
    }

    public sealed class ClockCardView
    {
        public string Now, After;           // the clock in force, and the clock after the next restart
        public bool AfterWarn;              // the line after the restart is not the stored one, so it stands out
        public bool Automatic;              // the driver chooses the clock
        public uint? Ceiling;               // the ceiling chosen, null: no ceiling of ours
        public List<RegWrite> Writes = new List<RegWrite>();
    }

    public static class ClockCard
    {
        public static uint? StoredMode(RecoverySnapshot s) { return s.P("DpmMode"); }
        public static uint? StoredMax(RecoverySnapshot s) { return s.P("DpmMaxMHz"); }

        // The clock the driver runs now, from its own reading.
        public static string NowText(RecoverySnapshot s)
        {
            var d = s.Dpm;
            if (d == null) return Strings.T("perf.no-reading");
            return d.Mode == 1 ? Strings.T("graphics.clock.auto-up-to", d.MaxMHz) : d.Mode == 0 ? Strings.T("graphics.clock.fixed") : Strings.T("perf.no-reading");
        }

        public static string AfterText(bool automatic, uint maxMHz)
        {
            return automatic ? Strings.T("graphics.clock.auto-up-to", maxMHz) : Strings.T("graphics.clock.fixed");
        }

        public static ClockCardView View(RecoverySnapshot s, ClockPicks picks)
        {
            var v = new ClockCardView();
            v.Automatic = picks.Automatic ?? StoredMode(s) == 1;
            v.Ceiling = picks.Edited ? picks.Ceiling : StoredMax(s);
            v.Now = s.DriverInstalled ? NowText(s) : Strings.T("perf.no-reading");
            // Without a ceiling of ours the sentence names the driver's own one.
            v.After = AfterText(v.Automatic, v.Ceiling ?? DpmSettings.DefaultMaxMHz);
            // A board without the driver stores nothing, so the card asks for no write.
            if (s.DriverInstalled) v.Writes = DpmSettings.PlanWrites(StoredMode(s), StoredMax(s), v.Automatic, v.Ceiling, true);
            v.AfterWarn = v.Writes.Count > 0;
            return v;
        }

        // The check mark that lets the driver choose the clock. A pick that is the stored value again is no pick.
        public static void PickAutomatic(RecoverySnapshot s, ClockPicks picks, bool on)
        {
            picks.Automatic = on == (StoredMode(s) == 1) ? (bool?)null : on;
        }

        // The ceiling check mark and its number, which are one value: no ceiling is null. The stored value again is no
        // pick, so the card goes back to the stored ceiling instead of planning a write of the same number.
        public static void PickCeiling(RecoverySnapshot s, ClockPicks picks, uint? value)
        {
            picks.Edited = value != StoredMax(s);
            picks.Ceiling = picks.Edited ? value : null;
        }
    }
}
