// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Screen place without a window, which the Display page of the window draws: which resolutions, refresh rates
// and scaling values each monitor offers, which of them is selected, what a pick records, and when a monitor has an
// unsaved change. MainForm.Display.cs draws the result and sends the picks back; DisplayModes.cs makes the change.
// Pure: the modes and the current scaling come in as arguments, and nothing here reads or changes a display setting.
// The name Screen is the one of the place; the page of today's window is Display.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;

namespace AmdgpuWddmControl
{
    // One monitor's picked and not saved choice: the whole mode, and the scaling (null: as it is).
    public sealed class ScreenPick
    {
        public int Width, Height, RefreshHz;
        public string Scaling;
    }

    // What a person picked on the page, by display device. The place holds these values, not the window.
    public sealed class ScreenPicks
    {
        public readonly Dictionary<string, ScreenPick> Monitors = new Dictionary<string, ScreenPick>(StringComparer.OrdinalIgnoreCase);

        public ScreenPick Of(string device)
        {
            ScreenPick p;
            return device != null && Monitors.TryGetValue(device, out p) ? p : null;
        }

        public bool HasPicks { get { return Monitors.Count > 0; } }
        public void Forget(string device) { Monitors.Remove(device); }
        public void Discard() { Monitors.Clear(); }
    }

    // The choices of one monitor: the values each list holds and the one that is selected. The window makes the texts
    // from these values, so a list and the pick it records cannot disagree.
    public sealed class ScreenChoices
    {
        public List<Size> Sizes = new List<Size>();
        public int SizeIndex = -1;
        public List<int> Rates = new List<int>();
        public int RateIndex = -1;
        // Empty when the scaling of this monitor cannot be read: the page says so and offers no list.
        public List<string> Scalings = new List<string>();
        public int ScalingIndex = -1;
        public bool ModeChanged, ScalingChanged;

        // The monitor has an unsaved change, so it offers Apply and Discard.
        public bool Changed { get { return ModeChanged || ScalingChanged; } }
        // Windows lists no mode for this monitor: the page shows the mode in force and nothing to pick.
        public bool NoModes { get { return Sizes.Count == 0; } }
    }

    public static class ScreenPage
    {
        public static bool ModeChanged(DisplayMode m, ScreenPick p)
        {
            return p != null && (p.Width != m.Width || p.Height != m.Height || p.RefreshHz != m.RefreshHz);
        }

        // A picked scaling counts as a change only against a scaling that could be read.
        public static bool ScalingChanged(ScreenPick p, string scalingNow)
        {
            return p != null && p.Scaling != null && scalingNow != null && p.Scaling != scalingNow;
        }

        public static bool Changed(DisplayMode m, ScreenPick p, string scalingNow)
        {
            return ModeChanged(m, p) || ScalingChanged(p, scalingNow);
        }

        // Whether any monitor has an unsaved change. scalingOf gives the scaling in force of one monitor; the place
        // asks only for the monitors that have a pick, so it reads nothing for the others.
        public static bool Dirty(ScreenPicks picks, IEnumerable<DisplayMode> monitors, Func<string, string> scalingOf)
        {
            if (!picks.HasPicks) return false;
            foreach (var m in monitors ?? new List<DisplayMode>())
            {
                var p = picks.Of(m.Device);
                if (p != null && Changed(m, p, scalingOf(m.Device))) return true;
            }
            return false;
        }

        // The lists of one monitor. A mode or a scaling that is in force but not in the list of Windows stands in the
        // list anyway, so that the page always shows what the monitor does now.
        public static ScreenChoices Choices(DisplayMode m, IList<DisplayChoice> modes, string scalingNow, ScreenPick pick)
        {
            var c = new ScreenChoices { ModeChanged = ModeChanged(m, pick), ScalingChanged = ScalingChanged(pick, scalingNow) };
            int w = pick != null ? pick.Width : m.Width, h = pick != null ? pick.Height : m.Height, hz = pick != null ? pick.RefreshHz : m.RefreshHz;
            if (modes != null && modes.Count > 0)
            {
                c.Sizes = DisplayInfo.Resolutions(modes);
                if (!c.Sizes.Contains(new Size(w, h))) c.Sizes.Insert(0, new Size(w, h));
                c.SizeIndex = c.Sizes.IndexOf(new Size(w, h));
                c.Rates = DisplayInfo.Rates(modes, w, h);
                if (!c.Rates.Contains(hz)) c.Rates.Insert(0, hz);
                c.RateIndex = c.Rates.IndexOf(hz);
            }
            if (scalingNow != null)
            {
                c.Scalings = DisplayInfo.ScalingChoices.ToList();
                // Windows chose this scaling by itself (identity, custom or preferred). The page shows it and never
                // writes it, so it is an entry of the list only while it is the one in force.
                if (scalingNow == "windows") c.Scalings.Add("windows");
                string shown = pick != null && pick.Scaling != null ? pick.Scaling : scalingNow;
                c.ScalingIndex = Math.Max(0, c.Scalings.IndexOf(shown));
            }
            return c;
        }

        // The pick of one monitor, made from the mode in force when the monitor has none yet.
        public static ScreenPick Pick(ScreenPicks picks, DisplayMode m)
        {
            ScreenPick p;
            if (!picks.Monitors.TryGetValue(m.Device, out p))
                picks.Monitors[m.Device] = p = new ScreenPick { Width = m.Width, Height = m.Height, RefreshHz = m.RefreshHz };
            return p;
        }

        // A pick that changes nothing goes away again.
        public static void Settle(ScreenPicks picks, DisplayMode m, string scalingNow)
        {
            var p = picks.Of(m.Device);
            if (p != null && !Changed(m, p, scalingNow)) picks.Forget(m.Device);
        }

        // A new resolution keeps the refresh rate when the new resolution has it, else it takes the highest one of it.
        public static void PickSize(ScreenPicks picks, DisplayMode m, IList<DisplayChoice> modes, string scalingNow, Size size)
        {
            var p = Pick(picks, m);
            p.Width = size.Width;
            p.Height = size.Height;
            p.RefreshHz = DisplayInfo.RateFor(modes, size.Width, size.Height, p.RefreshHz);
            Settle(picks, m, scalingNow);
        }

        public static void PickRate(ScreenPicks picks, DisplayMode m, string scalingNow, int hz)
        {
            Pick(picks, m).RefreshHz = hz;
            Settle(picks, m, scalingNow);
        }

        // The scaling that Windows chose by itself, and the one in force, are no change: they record nothing.
        public static void PickScaling(ScreenPicks picks, DisplayMode m, string scalingNow, string value)
        {
            Pick(picks, m).Scaling = value == "windows" || value == scalingNow ? null : value;
            Settle(picks, m, scalingNow);
        }
    }
}
