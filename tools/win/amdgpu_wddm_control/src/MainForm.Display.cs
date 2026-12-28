// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Display page's choices (WU-031): resolution, refresh rate and GPU scaling of each monitor, from the modes
// Windows lists. Edits stay in the window until Apply; Apply changes the monitor at once and asks to keep the new
// settings (KeepDisplayDialog, 15 s), as Windows does. DisplayModes.cs makes the change.
// The page draws here and decides nothing: its lists, its picks and what a pick records are in ScreenPage.cs.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        // ---- Screen model: the place holds it (ScreenPage.cs) ----
        readonly ScreenPicks _screen = new ScreenPicks();

        string ScalingNow(string device)
        {
            var raw = DisplayModes.ReadScaling(device);
            return raw == null ? null : DisplayInfo.ScalingOf(raw.Value);
        }

        // The gates draw this page on a build machine, which has another graphics card.
        List<DisplayMode> Monitors() { var all = DisplayInfo.Current(); return _smoke ? all : DisplayInfo.Ours(all); }

        bool DisplayDirty() { return ScreenPage.Dirty(_screen, Monitors(), ScalingNow); }

        // The rows of one monitor's card: resolution, refresh rate, scaling, and Apply / Discard for this monitor.
        // The picture on the start screen (BootLogoSetting.cs). The driver reads the
        // setting when it starts, so the card says that a new choice works after the next restart of Windows.
        CardPanel BuildBootLogo(int width)
        {
            var card = new CardPanel(Strings.T("display.boot-logo.title"), width);
            // A value that cannot be read is not shown as "on", and the app does not change it (BootLogoSetting.Fill).
            bool unreadable = BootLogoSetting.Unreadable(_snap);
            bool on = !unreadable && BootLogoSetting.On(_snap.P(BootLogoSetting.ValueName));
            var box = Ui.Check(Strings.T("display.boot-logo"), card.Inner - Theme.S(40));
            box.Checked = on;
            box.Enabled = !unreadable;
            box.CheckedChanged += (s, e) =>
            {
                if (box.Checked == on) return;
                RunAction(box.Checked ? BootLogoSetting.ActionOn : BootLogoSetting.ActionOff);
            };
            card.Add(box);
            Mark(BootLogoSetting.SearchId, box);
            card.Add(Ui.Dim(Strings.T("display.boot-logo.help"), card.Inner));
            card.Add(Ui.Label(BootLogoSetting.StateText(_snap), null, unreadable ? Theme.Warn : (System.Drawing.Color?)null, card.Inner));
            return card;
        }

        void AddDisplayChoices(CardPanel c, DisplayMode m, int number, string title)
        {
            var modes = DisplayInfo.Modes(m.Device);
            string scalingNow = ScalingNow(m.Device);
            var choices = ScreenPage.Choices(m, modes, scalingNow, _screen.Of(m.Device));
            int max = ChoiceMax(c.Inner);
            if (choices.NoModes)
            {
                c.Pair(Strings.T("display.resolution"), Strings.T("display.size", m.Width, m.Height));
                c.Pair(Strings.T("display.refresh"), m.RefreshHz > 1 ? Strings.T("display.rate", m.RefreshHz) : Strings.T("perf.no-reading"));
                c.Add(Ui.Dim(Strings.T("display.modes.none"), c.Inner));
            }
            else
            {
                var sizes = choices.Sizes;
                var res = Choices(sizes.Select(s => Strings.T("display.size", s.Width, s.Height)).ToList(), Strings.T("display.resolution") + ": " + title, max);
                res.SelectedIndex = choices.SizeIndex;
                res.SelectionChangeCommitted += (o, e) =>
                {
                    if (res.SelectedIndex < 0) return;
                    ScreenPage.PickSize(_screen, m, modes, scalingNow, sizes[res.SelectedIndex]);
                    BeginInvoke((Action)(() => ShowPage(_page, null, false)));
                };
                if (number == 1) Mark("display.resolution", res);
                c.Add(Ui.WrapRow(c.Inner, RowLabel(Strings.T("display.resolution"), c.Inner), res, Explain("resolution", Strings.T("search.display.resolution"))));

                var rates = choices.Rates;
                var rate = Choices(rates.Select(r => r > 1 ? Strings.T("display.rate", r) : Strings.T("perf.no-reading")).ToList(), Strings.T("display.refresh") + ": " + title, max);
                rate.SelectedIndex = choices.RateIndex;
                rate.SelectionChangeCommitted += (o, e) =>
                {
                    if (rate.SelectedIndex < 0) return;
                    ScreenPage.PickRate(_screen, m, scalingNow, rates[rate.SelectedIndex]);
                    BeginInvoke((Action)(() => ShowPage(_page, null, false)));
                };
                c.Add(Ui.WrapRow(c.Inner, RowLabel(Strings.T("display.refresh"), c.Inner), rate));
            }
            AddFullResolution(c, m, modes);

            if (choices.Scalings.Count == 0) c.Add(Ui.Dim(Strings.T("display.scaling.unknown"), c.Inner));
            else
            {
                var values = choices.Scalings;
                var scale = Choices(values.Select(v => Strings.T("display.scaling." + v)).ToList(), Strings.T("search.display.scaling") + ": " + title, max);
                scale.SelectedIndex = choices.ScalingIndex;
                scale.SelectionChangeCommitted += (o, e) =>
                {
                    if (scale.SelectedIndex < 0) return;
                    ScreenPage.PickScaling(_screen, m, scalingNow, values[scale.SelectedIndex]);
                    BeginInvoke((Action)(() => ShowPage(_page, null, false)));
                };
                if (number == 1) Mark("display.scaling", scale);
                c.Add(Ui.WrapRow(c.Inner, RowLabel(Strings.T("search.display.scaling"), c.Inner), scale, Explain("scaling", Strings.T("search.display.scaling"))));
                c.Add(RowDetail(Strings.T("display.scaling.note"), c.Inner));
            }

            if (choices.Changed)
            {
                c.Add(Ui.Label(Strings.T("display.changed", ModeText(m)), null, Theme.Warn, c.Inner));
                var apply = Ui.Button(Strings.T("ui.apply"), (o, e) => ApplyDisplay(m.Device), true);
                apply.AccessibleName = Strings.T("ui.apply") + ": " + title;
                var discard = Ui.Button(Strings.T("ui.discard"), (o, e) => { _screen.Forget(m.Device); ShowPage(_page, null, false); });
                discard.AccessibleName = Strings.T("ui.discard") + ": " + title;
                c.Add(Ui.WrapRow(c.Inner, apply, discard));
            }
        }

        // BD-196 (ScaledStart.cs): the monitor started in a small mode that it stretches, so Windows offers that one mode.
        // The row says so in plain words and offers the one action that makes the next start use the full mode.
        void AddFullResolution(CardPanel c, DisplayMode m, List<DisplayChoice> modes)
        {
            if (!ScaledStart.Shown(_snap)) return;
            var native = DisplayInfo.EdidNativeSize(m.Device);
            var signal = ScaledStart.Detect(m, modes, native, _snap.Bcd);
            if (signal == ScaledSignal.None) return;
            c.Add(Ui.Label(signal == ScaledSignal.OneModeBelowNative
                ? Strings.T("display.full-res.small", Strings.T("display.size", m.Width, m.Height), Strings.T("display.size", native.Value.Width, native.Value.Height))
                : Strings.T("display.full-res.fixed"), null, Theme.Warn, c.Inner));
            c.Add(Ui.Dim(Strings.T("display.full-res.help"), c.Inner));
            var fix = Ui.Button(Strings.T("display.full-res.button"), (o, e) => RunAction(ScaledStart.Action), true);
            c.Add(Ui.Row(fix));
        }

        // Applies the choices of one monitor (device) or of every monitor (null), one monitor at a time, each with
        // its own "keep these settings?" question. False when a change was refused or taken back.
        bool ApplyDisplay(string device = null)
        {
            if (_smoke) return false;
            bool all = true;
            foreach (var m in Monitors())
            {
                if (device != null && !m.Device.Equals(device, StringComparison.OrdinalIgnoreCase)) continue;
                var e = _screen.Of(m.Device);
                if (e == null) continue;
                string now = ScalingNow(m.Device);
                bool mode = ScreenPage.ModeChanged(m, e), scaling = ScreenPage.ScalingChanged(e, now);
                _screen.Forget(m.Device);
                if (!mode && !scaling) continue;
                string error;
                var change = DisplayModes.Apply(m.Device, mode ? new DisplayChoice { Width = e.Width, Height = e.Height, RefreshHz = e.RefreshHz } : null,
                    scaling ? (uint?)DisplayInfo.ScalingValue(e.Scaling) : null, out error);
                if (change == null) { Result(Strings.T("display.result.failed"), false); all = false; break; }
                bool keep = KeepDisplayDialog.Ask(this);
                string after = keep ? DisplayModes.Keep(change) : DisplayModes.Revert(change);
                if (keep && after == null) { Result(Strings.T("display.result.kept"), true); continue; }
                Result(Strings.T(keep ? "display.result.keep-failed" : after == null ? "display.result.reverted" : "display.result.revert-failed"), false);
                all = false;
                break;
            }
            ShowPage(_page, null, false);
            return all;
        }
    }
}
