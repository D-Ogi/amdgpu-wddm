// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the clock card without a window (src/ClockCard.cs): what the card says the GPU clock does now and
// after the next restart, what the check mark and the ceiling picker record, and what Apply would write. The window
// held these decisions before, where no test could reach them.
using System.Collections.Generic;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    // A board with the driver, which stores an automatic clock with a ceiling and runs it.
    static RecoverySnapshot ClockBoard(uint? storedMode = 1, uint? storedMax = 2000, uint runMode = 1, uint runMax = 2000, bool installed = true)
    {
        var p = new Dictionary<string, long>();
        if (storedMode != null) p["DpmMode"] = storedMode.Value;
        if (storedMax != null) p["DpmMaxMHz"] = storedMax.Value;
        return new RecoverySnapshot
        {
            DriverInstalled = installed,
            Parameters = p,
            Dpm = new DpmState { Version = 0x000700D7, Mode = runMode, Requested = runMode, MaxMHz = runMax },
        };
    }

    static string ClockPlan(ClockCardView v)
    {
        return string.Join(",", v.Writes.Select(w => w.Name + "=" + (w.Delete ? "remove" : w.Number.ToString())));
    }

    static void ClockCardTests()
    {
        Strings.Language = "en";
        ClockCardReading();
        ClockCardPicking();
    }

    // What the two lines of the card say, with nothing picked.
    static void ClockCardReading()
    {
        var picks = new ClockPicks();
        var v = ClockCard.View(ClockBoard(), picks);
        Equal(Strings.T("graphics.clock.auto-up-to", 2000u), v.Now, "clock: the driver chooses the clock up to the stored ceiling");
        Equal(v.Now, v.After, "clock: the next start does the same, because nothing is picked");
        Check(v.Automatic && !v.AfterWarn, "clock: the card has nothing to apply");
        Equal(2000u, v.Ceiling ?? 0u, "clock: the stored ceiling is the one chosen");
        Equal("", ClockPlan(v), "clock: and Apply writes nothing");

        // A fixed clock, which the card names in words of its own.
        var fixedClock = ClockCard.View(ClockBoard(0, 2000, 0, 2000), picks);
        Equal(Strings.T("graphics.clock.fixed"), fixedClock.Now, "clock: a fixed clock has no number");
        Equal(Strings.T("graphics.clock.fixed"), fixedClock.After, "clock: and the next start keeps it");

        // The driver gives no reading, or there is no driver: the card says so and asks for no write.
        var quiet = ClockBoard();
        quiet.Dpm = null;
        Equal(Strings.T("perf.no-reading"), ClockCard.View(quiet, picks).Now, "clock: no reading of the clock in force");
        var unknown = ClockCard.View(ClockBoard(1, 2000, 2, 2000), picks);
        Equal(Strings.T("perf.no-reading"), unknown.Now, "clock: a mode that is neither fixed nor automatic is no reading");
        var none = ClockCard.View(ClockBoard(null, null, 1, 2000, false), picks);
        Equal(Strings.T("perf.no-reading"), none.Now, "clock: without the driver the card reads nothing");
        Equal("", ClockPlan(none), "clock: and asks for no write");

        // A board that stores no ceiling has none chosen, so the card offers no ceiling and the sentence of the next
        // start names the driver's own number.
        var bare = ClockCard.View(ClockBoard(1, null), picks);
        Check(bare.Ceiling == null, "clock: a board without a stored ceiling has none chosen");
        Equal(Strings.T("graphics.clock.auto-up-to", DpmSettings.DefaultMaxMHz), bare.After, "clock: the next start says the driver's own ceiling");
    }

    // What each control records, and what Apply would write for it.
    static void ClockCardPicking()
    {
        var s = ClockBoard();
        var picks = new ClockPicks();

        // The check mark off: the driver stops choosing the clock. The stored mode stays in the registry as a number,
        // so the write is a zero and not a removal.
        ClockCard.PickAutomatic(s, picks, false);
        var off = ClockCard.View(s, picks);
        Check(!off.Automatic && off.AfterWarn, "clock: the card waits for Apply after the check mark goes off");
        Equal(Strings.T("graphics.clock.fixed"), off.After, "clock: and the next start has a fixed clock");
        Equal("DpmMode=0", ClockPlan(off), "clock: which is one write");

        // The check mark back on is the stored value again, so the card holds no pick at all.
        ClockCard.PickAutomatic(s, picks, true);
        Check(!picks.HasPicks, "clock: the stored value again is no pick");
        Equal("", ClockPlan(ClockCard.View(s, picks)), "clock: and Apply writes nothing");

        // A ceiling of its own.
        ClockCard.PickCeiling(s, picks, 1800);
        var lower = ClockCard.View(s, picks);
        Equal(1800u, lower.Ceiling ?? 0u, "clock: the picked ceiling is the one chosen");
        Equal(Strings.T("graphics.clock.auto-up-to", 1800u), lower.After, "clock: the next start uses it");
        Equal("DpmMaxMHz=1800", ClockPlan(lower), "clock: which is one write");

        // The check mark of the ceiling off: the driver's own ceiling comes back, which is a removal of the value.
        ClockCard.PickCeiling(s, picks, null);
        var away = ClockCard.View(s, picks);
        Check(away.Ceiling == null && picks.Edited, "clock: no ceiling is a pick of its own");
        Equal(Strings.T("graphics.clock.auto-up-to", DpmSettings.DefaultMaxMHz), away.After, "clock: the next start names the driver's own ceiling again");
        Equal("DpmMaxMHz=remove", ClockPlan(away), "clock: and Apply removes the stored one");

        // The stored ceiling again: no pick, no write.
        ClockCard.PickCeiling(s, picks, 2000);
        Check(!picks.HasPicks, "clock: the stored ceiling again is no pick");

        // Both controls together, and what Apply and leaving the page do with them.
        ClockCard.PickAutomatic(s, picks, false);
        ClockCard.PickCeiling(s, picks, 1800);
        Equal("DpmMode=0,DpmMaxMHz=1800", ClockPlan(ClockCard.View(s, picks)), "clock: two picks are two writes, the mode first");
        picks.Discard();
        Check(!picks.HasPicks, "clock: leaving the page drops both picks");
        Equal("", ClockPlan(ClockCard.View(s, picks)), "clock: and the card shows the stored values again");

        // A board that stores no ceiling: the first pick of one is a write of that number.
        var bare = ClockBoard(1, null);
        var barePicks = new ClockPicks();
        ClockCard.PickCeiling(bare, barePicks, DpmSettings.DefaultMaxMHz);
        Equal("DpmMaxMHz=" + DpmSettings.DefaultMaxMHz, ClockPlan(ClockCard.View(bare, barePicks)),
            "clock: a ceiling of the driver's own number is still a write when nothing is stored");
    }
}
