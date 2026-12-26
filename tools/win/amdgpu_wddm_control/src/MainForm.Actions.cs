// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Changes from the window: one planned action each (Recovery.Plan from a fresh reading), shown in plain words when the
// card did not show it already (PlainPlan), then the elevated helper, which plans again from its own reading and
// writes. The window shows the result in plain words; the helper's log goes to the support view and the report. A
// restart is offered after a change that needs one, with the hints of WU-060, and is never forced; "Later" leaves it
// pending on Home.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        // Runs one action. done(ok) runs on the UI thread after the helper finished (not after a refusal or a cancel).
        void RunAction(string action, Recovery.PlanArgs more = null, uint? mode = null, uint? ceiling = null, bool setClocks = false, Action<bool> done = null, string resultCard = null)
        {
            RecoverySnapshot snapshot;
            try { snapshot = RecoveryProbe.Read("window"); }
            catch (Exception) { Result(Strings.T("action.cannot-read"), false, resultCard); return; }
            var plan = Recovery.Plan(action, snapshot, mode, ceiling, RecoveryProbe.Backups(), false, more);
            // A refusal can mean that the page is out of date, so the page reads the values again.
            if (plan.Refused) { RefreshAll(); Result(PlainPlan.Refusal(plan), false, resultCard); return; }
            if (PlainPlan.AsksFirst(plan))
            {
                var dialog = PlainPlan.Describe(plan);
                var hints = dialog.Restart ? Hints.Decide(Hints.Read(_recent)) : null;
                // A cancelled dialog changes nothing, so the page is drawn again from the machine's own state: a check
                // box the person clicked (a driver switch) would otherwise keep the position of a setting that was
                // never written, until something else rebuilt its card.
                if (!ConfirmDialog.Ask(this, dialog, hints)) { ShowPage(_page, null, false); return; }
            }

            string runId = Guid.NewGuid().ToString("N").Substring(0, 12);
            var verb = new List<string> { "--action", action, "--run-id", runId };
            if (mode != null || setClocks) { verb.Add("--mode"); verb.Add(mode == null ? "unset" : mode.Value.ToString(CultureInfo.InvariantCulture)); }
            if (ceiling != null || setClocks) { verb.Add("--ceiling"); verb.Add(ceiling == null ? "unset" : ceiling.Value.ToString(CultureInfo.InvariantCulture)); }
            if (more != null)
            {
                if (more.Cu != null) { verb.Add("--cu"); verb.Add(more.Cu.Value.ToString(CultureInfo.InvariantCulture)); }
                // The set of pairs the person picked on the map, when it is not the default set of that number: the
                // helper plans again from its own reading, so the mask has to reach its command line too (G-ARG).
                if (more.CuMap != null) { verb.Add("--cu-map"); verb.Add("0x" + more.CuMap.Value.ToString("X", CultureInfo.InvariantCulture)); }
                if (more.Games != null) { verb.Add("--games"); verb.Add(more.Games); }
                if (more.Image != null) { verb.Add("--image"); verb.Add(more.Image); }
                if (more.Value != null) { verb.Add("--value"); verb.Add(more.Value); }
                if (more.Gfx != null) { verb.Add("--gfx"); verb.Add(more.Gfx); }
                // The waiting time for the graphics (TdrSetting.cs): the helper plans again from its own reading, so
                // the chosen number has to reach its command line, or it refuses the action as a usage error.
                if (more.Tdr != null) { verb.Add("--tdr"); verb.Add(more.Tdr.Value.ToString(CultureInfo.InvariantCulture)); }
                if (more.OcTier != null) { verb.Add("--oc-tier"); verb.Add(more.OcTier.Value.ToString(CultureInfo.InvariantCulture)); }
                // How long to record the game logs (GameLog.cs), for the same reason.
                if (more.Minutes != null) { verb.Add("--minutes"); verb.Add(more.Minutes.Value.ToString(CultureInfo.InvariantCulture)); }
                verb.AddRange(TunerPlan.Arguments(more));
                verb.AddRange(FanPlan.Arguments(more));
            }
            var shown = OcUnlock.Shown(plan);
            if (shown != null) { verb.Add("--shown"); verb.Add(shown); }
            _work = GuideCause.Repairing;       // a change by the recovery helper: rank 4's repair (section 6)
            ComputeStatus();
            Result(Strings.T("action.working"), true, resultCard);
            Enabled = false;
            Task.Run(() => Crash.Watched("recovery helper", () => Program.RunElevatedCode(verb.ToArray()))).ContinueWith(t =>
            {
                Enabled = true;
                _work = null;
                int code = t.Status == TaskStatus.RanToCompletion ? t.Result : RecoveryRunner.Failed;
                bool ok = code == RecoveryRunner.Done;
                // The change was made and only a restart of Windows finishes it (enable-driver, when the graphics
                // device did not come back by itself). That is not a failure: the helper has already cleared what
                // kept the driver off, so the person is told what happened and offered the restart that finishes
                // it, here as in the window at sign-in. Saying "the change was not made" here would send a person
                // whose driver is one restart away from working back to the beginning.
                bool restartNeeded = code == RecoveryRunner.RestartNeeded;
                if (action == "cu-confirm") _cuConfirmFailed = !ok;
                string text = code == Program.NotElevated ? Strings.T("action.not-elevated")
                    : code == RecoveryRunner.NotAsShown ? Strings.T("action.not-as-shown")
                    : restartNeeded ? Strings.T("notice.restart-needed") : ok ? Strings.T("action.done") : Strings.T("action.failed");
                RefreshAll();
                if (action == "cu-confirm" && ok)
                {
                    // CONFIRM may answer while the mark is not saved: the class after the re-read says what happened.
                    var view = CuMode.View(_snap.Cu, _snap.Health != null ? (ulong?)_snap.Health.Generation : null, _snap.StoredCu());
                    if (view.Class == CuClass.Waiting) { _cuConfirmFailed = true; text = Strings.T("cu.run.confirm-failed"); ok = false; ComputeStatus(); }
                }
                if (ok && plan.OfferRestart) text += " " + Strings.T("plan.when.restart");
                Result(text, ok || restartNeeded, resultCard);
                if (done != null) done(ok);
                if (restartNeeded || ok && plan.OfferRestart) OfferRestart();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void Result(string text, bool ok, string card = null)
        {
            _lastResult = text; _lastResultOk = ok; _lastResultPage = _page; _lastResultCard = card;
            ShowPage(_page, null, false);
        }

        // The result line of the page or card that ran the last action (WU-061: result and next step).
        Label ResultLine(int width, string card = null)
        {
            if (_lastResult == null || _lastResultPage != _page || _lastResultCard != card) return null;
            var l = Ui.Label(_lastResult, Theme.Bold, _lastResultOk ? Theme.Good : Theme.Warn, width);
            l.AccessibleRole = AccessibleRole.StaticText;
            return l;
        }

        void OfferRestart()
        {
            var hints = Hints.Decide(Hints.Read(_recent));
            if (RestartDialog.Ask(this, hints)) RestartWindows();
            else { _laterRestart = true; ComputeStatus(); ShowPage(_page, null, false); }
        }

        void RestartWindows()
        {
            var error = WindowsRestart.Request();
            if (error != null) Result(Strings.T("action.restart-failed"), false);
        }

        // ---- unsaved changes ---------------------------------------------------------------------------------------

        bool Dirty(string page)
        {
            if (page == "games") return GamePendings().Count > 0;
            if (page == "graphics") return ClockWrites().Count > 0 || CuChoiceChanged || GfxGlobalWrites().Count > 0;
            if (page == "display") return DisplayDirty();
            return false;
        }

        bool SavePage(string page)
        {
            bool ok = false;
            if (page == "games") ok = ApplyGames();
            else if (page == "graphics") ok = ApplyGraphics();
            else if (page == "display") ok = ApplyDisplay();
            return ok && !Dirty(page);
        }

        void DiscardPage(string page)
        {
            if (page == "games") { _gameEdits.Clear(); _gfxGameEdits.Clear(); }
            if (page == "graphics") { _autoEdit = null; _ceilEdit = null; _ceilEdited = false; _cuEdit = null; _cuMaskEdit = null; _gfxGlobalEdits.Clear(); }
            if (page == "display") _displayEdits.Clear();
        }

        // The modal helper run is synchronous for Save in the three-way dialog: it waits for the action to finish.
        bool RunActionAndWait(string action, Recovery.PlanArgs more = null, uint? mode = null, uint? ceiling = null, bool setClocks = false)
        {
            bool? result = null;
            RunAction(action, more, mode, ceiling, setClocks, ok => result = ok);
            while (result == null && !Enabled) { Application.DoEvents(); System.Threading.Thread.Sleep(20); }
            return result == true;
        }

        // ---- the update check (A5, D2) -----------------------------------------------------------------------------

        void StartUpdateCheck(bool manual)
        {
            if (_smoke) return;
            var now = DateTime.UtcNow;
            if (manual ? UpdateCheck.ManualCheckAllowed(_upd, now) : UpdateCheck.AutoCheckDue(_upd, _prefs.UpdateCheckAtStart, now))
            {
                UpdateCheck.Start(UpdateInstalled);
                if (_page == "driver") ShowPage(_page, null, false);
            }
            else if (manual) ShowPage(_page, null, false);
        }

        // ---- Install update (SelfUpdate.cs, docs/design/self-update.md) ---------------------------------------------
        // One run at a time. The line under the buttons says what it does; a ready update goes to Nagi Setup, and this
        // window closes so that Setup can replace its files.
        string _selfLine;
        bool _selfBusy;

        void StartSelfUpdate(string tag)
        {
            if (_smoke || _selfBusy || tag == null) return;
            _selfBusy = true;
            _selfLine = Strings.T("upd.self.reading");
            ShowPage(_page, null, false);
            var installed = InstalledVersion;
            Action<string> show = line =>
            {
                try { BeginInvoke((Action)(() => { if (IsDisposed) return; _selfLine = line; if (_page == "driver") ShowPage(_page, null, false); })); }
                catch (InvalidOperationException) { }
            };
            new System.Threading.Thread(() => Crash.Guard("self-update", () =>
            {
                var r = SelfUpdate.Prepare(tag, installed, show);
                try
                {
                    BeginInvoke((Action)(() =>
                    {
                        if (IsDisposed) return;
                        _selfBusy = false;
                        string line = r.Outcome == "ready" ? SelfUpdate.Launch(r.Dir) : r.MessageId;
                        _selfLine = Strings.T(line == null ? "upd.self.ready" : Strings.Has(line) ? line : "upd.self.failed");
                        if (line == null) { Close(); return; }
                        // Another driver than the one that the window read: it reads everything again.
                        if (line == SelfUpdate.OtherDriver) RefreshAll();
                        else if (_page == "driver") ShowPage(_page, null, false);
                    }));
                }
                catch (InvalidOperationException) { }
            })) { IsBackground = true, Name = "self-update" }.Start();
        }

        void OnUpdateFinished(UpdateResult r)
        {
            try
            {
                BeginInvoke((Action)(() =>
                {
                    if (IsDisposed) return;
                    _upd = UpdateCheck.LoadCache();
                    ComputeStatus();
                    if (_page == "driver" || _page == "home") ShowPage(_page, null, false); else UpdateGuide();
                }));
            }
            catch (InvalidOperationException) { }
        }
    }
}
