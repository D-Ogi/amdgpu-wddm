// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The "Processor speed" card of the Graphics page. CpuSpeed.cs decides what it says and what its one button does; this
// file draws it and runs the action.
using System.Drawing;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        uint? _cpuSpeedPick;            // null: follow the speed in force, or the one that waits for its test

        // Null where the board has no such card.
        CardPanel BuildCpuSpeedCard(int width)
        {
            var v = CpuSpeed.View(_snap, _cpuSpeedPick, _prefs.CpuSpeedWanted, _trials.Cpu);
            if (v == null) return null;
            var card = new CardPanel(Strings.T("speed.title"), width);
            Mark("graphics.cpu-speed", card);
            card.Add(Ui.Dim(Strings.T("speed.intro"), card.Inner));
            if (v.Card != TuneCard.Ready)
            {
                card.Add(Ui.Dim(Strings.T(v.Card == TuneCard.NotInstalled ? "graphics.not-installed" : "perf.no-reading"), card.Inner));
                return card;
            }
            if (v.RevertOwed != null) card.Add(Ui.Label(v.RevertOwed, Theme.Bold, Theme.Warn, card.Inner));
            var status = Ui.Label(v.Status, Theme.Bold, v.StatusWarn ? Theme.Warn : (Color?)null, card.Inner);
            if (v.OnTrial) _live["tuner.speed.status"] = status;
            card.Add(status);
            if (v.Outcome != null) card.Add(Ui.Label(v.Outcome, Theme.Bold, v.OutcomeGood ? Theme.Good : Theme.Warn, card.Inner));
            if (v.GuardNote != null) card.Add(Ui.Label(v.GuardNote, null, Theme.Warn, card.Inner));

            // While a test runs, the only answers are keep and go back, so the list is not there.
            if (!v.OnTrial)
            {
                var heading = Ui.Label(Strings.T("speed.choice"), Theme.Bold, null, card.Inner - Theme.S(40));
                heading.Margin = Theme.Pad(0, 7, 0, 0);
                card.Add(Ui.Row(heading, Explain("cpu-speed", Strings.T("speed.title"))));
                var list = Ui.WrapRow(card.Inner);
                foreach (var choice in v.Choices)
                {
                    uint mhz = choice;
                    var r = Segment(Strings.T(mhz == CpuSpeed.Standard ? "speed.choice.standard" : "tuner.cpu.mhz-list", mhz));
                    r.Checked = v.Pick == mhz;
                    r.CheckedChanged += (s, e) =>
                    {
                        if (!r.Checked || v.Pick == mhz) return;
                        _cpuSpeedPick = mhz;
                        _trials.Forget(false, true);
                        ShowPage(_page, null, false);
                    };
                    list.Controls.Add(r);
                }
                card.Add(list);
            }
            card.Add(Ui.Label(v.Needs, null, null, card.Inner));
            if (v.ProfileNote != null) card.Add(Ui.Label(v.ProfileNote, null, Theme.Warn, card.Inner));
            card.Add(Ui.Label(v.Next, null, v.OnTrial ? Theme.Warn : Theme.Dim, card.Inner));

            var row = Ui.WrapRow(card.Inner);
            if (v.OnTrial)
            {
                var uNow = CpuNow;
                var keep = Ui.Button(Strings.T("graphics.tuning.keep"), (s, e) => RunAction("cpu-keep", Trial(uNow), null, null, false, SpeedDone, "cpu-speed"), true);
                keep.Enabled = v.KeepEnabled && !ReadOnlyProbe;
                row.Controls.Add(keep);
                var stop = Ui.Button(Strings.T("graphics.tuning.stop"), (s, e) => RunAction("cpu-stop", null, null, null, false,
                    ok => { if (ok) _trials.Did(true, TrialEnd.Stopped); SpeedDone(ok); }, "cpu-speed"));
                stop.Enabled = v.StopEnabled && !ReadOnlyProbe;
                row.Controls.Add(stop);
            }
            else if (v.Button != null)
            {
                var next = Ui.Button(v.Button, (s, e) => RunSpeedStep(v), true);
                next.Enabled = v.ButtonEnabled && !ReadOnlyProbe;
                row.Controls.Add(next);
            }
            if (row.Controls.Count > 0) card.Add(row);
            var result = ResultLine(card.Inner, "cpu-speed");
            if (result != null) card.Add(result);
            return card;
        }

        void RunSpeedStep(CpuSpeedView v)
        {
            var more = new Recovery.PlanArgs { CpuClock = v.Pick, Step = v.Step };
            switch (v.Step)
            {
                case SpeedStep.Standard:
                    RunAction("cpu-reset", null, null, null, false, ok => { if (ok) _trials.Did(true, TrialEnd.Reset); SpeedDone(ok); }, "cpu-speed");
                    break;
                case SpeedStep.Restart:
                    OfferRestartNow();
                    break;
                case SpeedStep.Prepare:
                    if (v.AsksCooler)
                    {
                        more.OcTier = OcDialog.Ask(this, v.Pick);
                        if (more.OcTier == OcUnlock.None) { Result(Strings.T("oc.stopped"), true, "cpu-speed"); return; }
                    }
                    // The note goes in before RunAction offers the restart, so the card opens at this speed after it.
                    RunAction(CpuSpeed.Action, more, null, null, false, ok => { if (ok) _prefs.CpuSpeedWanted = v.Pick; }, "cpu-speed");
                    break;
                case SpeedStep.Test:
                    // The note goes away before the test: a speed that stops the computer is not offered again by itself.
                    _cpuSpeedPick = v.Pick;
                    _prefs.CpuSpeedWanted = null;
                    more.Window = TunerPlan.DefaultWindowMs;
                    RunAction(CpuSpeed.Action, more, null, null, false, SpeedDone, "cpu-speed");
                    break;
            }
        }

        // The step ran: the card follows the speed in force again, and no speed waits for a test.
        void SpeedDone(bool ok)
        {
            if (!ok) return;
            _cpuSpeedPick = null;
            _prefs.CpuSpeedWanted = null;
            ShowPage(_page, null, false);
        }
    }
}
