// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the Screen place without a window (src/ScreenPage.cs): which resolutions, refresh rates and scaling
// values a monitor offers, which of them is selected, what a pick records, and when a monitor has an unsaved change.
// The window held these decisions before, where no test could reach them.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    const string Screen1 = @"\\.\DISPLAY1", Screen2 = @"\\.\DISPLAY2";

    static DisplayMode OneMonitor(string device, int width, int height, int hz)
    {
        return new DisplayMode { Device = device, Width = width, Height = height, RefreshHz = hz };
    }

    static DisplayChoice ScreenMode(int width, int height, int hz)
    {
        return new DisplayChoice { Width = width, Height = height, RefreshHz = hz };
    }

    // The three modes of a monitor that takes two refresh rates at its full resolution and one below it.
    static List<DisplayChoice> ThreeModes()
    {
        return new List<DisplayChoice> { ScreenMode(1920, 1080, 120), ScreenMode(1920, 1080, 60), ScreenMode(1280, 720, 60) };
    }

    static string SizeList(IEnumerable<Size> list) { return string.Join(",", list.Select(s => s.Width + "x" + s.Height)); }

    static string RateList(IEnumerable<int> list) { return string.Join(",", list); }

    static void ScreenPageTests()
    {
        Strings.Language = "en";
        ScreenLists();
        ScreenPicking();
        ScreenDirty();
    }

    // What each list of one monitor's card holds, and which entry stands selected.
    static void ScreenLists()
    {
        var modes = ThreeModes();
        var m = OneMonitor(Screen1, 1920, 1080, 120);
        var c = ScreenPage.Choices(m, modes, "full", null);
        Equal("1920x1080,1280x720", SizeList(c.Sizes), "screen: the resolutions, largest first");
        Equal(0, c.SizeIndex, "screen: the resolution in force is the selected one");
        Equal("120,60", RateList(c.Rates), "screen: the refresh rates of that resolution, highest first");
        Equal(0, c.RateIndex, "screen: the refresh rate in force is the selected one");
        Equal("full,aspect,center", string.Join(",", c.Scalings), "screen: the three scaling values the page writes");
        Equal(0, c.ScalingIndex, "screen: the scaling in force is the selected one");
        Check(!c.Changed && !c.NoModes, "screen: a monitor without a pick has no unsaved change");

        // A monitor that runs a mode which Windows does not list keeps it in the list, so the card never shows a
        // resolution or a refresh rate that the monitor does not use.
        var odd = ScreenPage.Choices(OneMonitor(Screen1, 1600, 900, 75), modes, "full", null);
        Equal("1600x900,1920x1080,1280x720", SizeList(odd.Sizes), "screen: the mode in force stands in the list too");
        Equal(0, odd.SizeIndex, "screen: and it is the selected one");
        Equal("75", RateList(odd.Rates), "screen: its refresh rate is the only one of that resolution");
        Equal(0, odd.RateIndex, "screen: and it is the selected one");

        // Windows lists no mode for this monitor: the card says so and offers nothing to pick.
        var none = ScreenPage.Choices(m, new List<DisplayChoice>(), "full", null);
        Check(none.NoModes, "screen: a monitor without modes offers no resolution");
        Equal(-1, none.SizeIndex, "screen: and nothing is selected");
        Equal(0, none.Rates.Count, "screen: and no refresh rate");
        Equal(3, none.Scalings.Count, "screen: its scaling is still a choice");

        // The scaling cannot be read: no list at all, and the card says so in place of it.
        var unread = ScreenPage.Choices(m, modes, null, null);
        Equal(0, unread.Scalings.Count, "screen: an unreadable scaling offers no choice");
        Equal(-1, unread.ScalingIndex, "screen: and nothing is selected");

        // Windows chose the scaling by itself. The page shows that value and never writes it, so it is an entry only
        // while the monitor is in it.
        var chosen = ScreenPage.Choices(m, modes, "windows", null);
        Equal("full,aspect,center,windows", string.Join(",", chosen.Scalings), "screen: the scaling Windows chose stands last");
        Equal(3, chosen.ScalingIndex, "screen: and it is the selected one");

        // With a pick, the lists follow the pick: the refresh rates are those of the picked resolution.
        var picks = new ScreenPicks();
        picks.Monitors[Screen1] = new ScreenPick { Width = 1280, Height = 720, RefreshHz = 60, Scaling = "center" };
        var p = ScreenPage.Choices(m, modes, "full", picks.Of(Screen1));
        Equal(1, p.SizeIndex, "screen: the picked resolution is the selected one");
        Equal("60", RateList(p.Rates), "screen: the refresh rates are those of the picked resolution");
        Equal(2, p.ScalingIndex, "screen: the picked scaling is the selected one");
        Check(p.ModeChanged && p.ScalingChanged && p.Changed, "screen: the monitor has an unsaved change, so it offers Apply");
    }

    // What each pick records, and when a pick goes away again.
    static void ScreenPicking()
    {
        var modes = ThreeModes();
        var m = OneMonitor(Screen1, 1920, 1080, 120);
        var picks = new ScreenPicks();

        // A resolution that does not take the refresh rate in use moves to the highest rate it does take.
        ScreenPage.PickSize(picks, m, modes, "full", new Size(1280, 720));
        Equal("1280x720 60", picks.Of(Screen1).Width + "x" + picks.Of(Screen1).Height + " " + picks.Of(Screen1).RefreshHz,
            "screen: a smaller resolution takes the refresh rate it has");

        // Back to the resolution in force: the refresh rate stays where the first pick left it, so the monitor still
        // has an unsaved change.
        ScreenPage.PickSize(picks, m, modes, "full", new Size(1920, 1080));
        Equal(60, picks.Of(Screen1).RefreshHz, "screen: the refresh rate stays after the resolution goes back");
        Check(ScreenPage.ModeChanged(m, picks.Of(Screen1)), "screen: so the mode is still a change");

        // A pick that is the mode in force again goes away, and the card loses its Apply.
        ScreenPage.PickRate(picks, m, "full", 120);
        Check(!picks.HasPicks, "screen: a pick equal to the mode in force goes away");

        // The first pick of a monitor starts from the mode in force, so one list does not move the others.
        ScreenPage.PickScaling(picks, m, "full", "aspect");
        var one = picks.Of(Screen1);
        Equal("1920x1080 120 aspect", one.Width + "x" + one.Height + " " + one.RefreshHz + " " + one.Scaling,
            "screen: a scaling pick keeps the mode in force");
        Check(!ScreenPage.ModeChanged(m, one) && ScreenPage.ScalingChanged(one, "full"), "screen: and only the scaling is a change");

        // The scaling in force, and the one Windows chose by itself, record nothing: the pick goes away.
        ScreenPage.PickScaling(picks, m, "full", "full");
        Check(!picks.HasPicks, "screen: the scaling in force is no change");
        ScreenPage.PickScaling(picks, m, "windows", "windows");
        Check(!picks.HasPicks, "screen: the scaling Windows chose is no change");

        // A scaling that cannot be read is no measure of a change, so nothing is written over it.
        Check(!ScreenPage.ScalingChanged(new ScreenPick { Scaling = "center" }, null), "screen: an unreadable scaling is no change");
        Check(!ScreenPage.ModeChanged(m, null) && !ScreenPage.Changed(m, null, "full"), "screen: a monitor without a pick has nothing to apply");

        // Discard and Apply of one monitor leave the other monitor's pick alone.
        var two = new ScreenPicks();
        ScreenPage.PickRate(two, m, "full", 60);
        ScreenPage.PickRate(two, OneMonitor(Screen2, 1280, 720, 60), "full", 50);
        two.Forget(Screen1);
        Equal(1, two.Monitors.Count, "screen: Discard of one monitor keeps the pick of the other");
        Equal(50, two.Of(Screen2).RefreshHz, "screen: and keeps its value");
        two.Discard();
        Check(!two.HasPicks, "screen: leaving the page drops every pick");
    }

    // Whether the page has an unsaved change, which decides the question before a person leaves it.
    static void ScreenDirty()
    {
        var m = OneMonitor(Screen1, 1920, 1080, 120);
        var other = OneMonitor(Screen2, 1280, 720, 60);
        var picks = new ScreenPicks();
        var asked = new List<string>();
        Func<string, string> scaling = d => { asked.Add(d); return "full"; };

        Check(!ScreenPage.Dirty(picks, new[] { m, other }, scaling), "screen: no pick is no unsaved change");
        Equal(0, asked.Count, "screen: and nothing is read from the monitors");

        ScreenPage.PickRate(picks, other, "full", 50);
        Check(ScreenPage.Dirty(picks, new[] { m, other }, scaling), "screen: a pick of the second monitor is an unsaved change");
        Equal(Screen2, string.Join(",", asked), "screen: the scaling is read only for the monitor that has a pick");

        // A pick of a monitor that is gone (unplugged, or not ours) holds nobody back.
        Check(!ScreenPage.Dirty(picks, new[] { m }, scaling), "screen: a pick of a monitor that is gone is no unsaved change");

        // A pick that changes nothing is no unsaved change either, which the page reaches when the monitor changed
        // under it.
        var same = new ScreenPicks();
        same.Monitors[Screen1] = new ScreenPick { Width = m.Width, Height = m.Height, RefreshHz = m.RefreshHz };
        Check(!ScreenPage.Dirty(same, new[] { m }, scaling), "screen: a pick equal to the mode in force is no unsaved change");
    }
}
