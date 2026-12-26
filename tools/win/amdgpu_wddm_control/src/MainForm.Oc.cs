// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The overclock unlock card of the tuning section (OcUnlock.cs): what this start runs, a button that asks for the
// cooler and shows the risks, and a button that takes the unlock away. The answer is the gate, and no second question
// comes after it, except when the plan lowers saved values (PlainPlan.AsksFirst).
using System;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    // The one dialog before a higher limit: the cooler on the board, three facts about the risk, and one box for all of
    // them. "Continue" opens when both answers are there and the cooler is enough for the processor speed that the
    // person picked (cpuMHz, 0: none). It starts at "not sure" with an empty box, and Enter and Escape both cancel.
    sealed class OcDialog : ThemedDialog
    {
        readonly OcUnlock.Answers _answers = new OcUnlock.Answers();
        readonly uint _cpuMHz;
        readonly Label _short;
        readonly Button _go;

        OcDialog(uint cpuMHz) : base(Strings.T("oc.q.title"), 720)
        {
            _cpuMHz = cpuMHz;
            Line(Strings.T("oc.q.cooling"), null, Theme.Bold);
            Cooler(OcUnlock.None, Strings.T("oc.q.stock.text"));
            Cooler(OcUnlock.Air, Strings.T("oc.q.air.text", OcUnlock.GpuMaxMHz(OcUnlock.Air), OcUnlock.CpuMaxMHz(OcUnlock.Air)));
            Cooler(OcUnlock.Liquid, Strings.T("oc.q.liquid.text", OcUnlock.GpuMaxMHz(OcUnlock.Liquid), OcUnlock.CpuMaxMHz(OcUnlock.Liquid)));
            _short = Line(Strings.T(CpuSpeed.CoolerFor(cpuMHz) == OcUnlock.Liquid ? "oc.q.needs-liquid" : "oc.q.needs-air", cpuMHz), Theme.Warn, Theme.Bold);
            Line(Strings.T("oc.warn.title"), null, Theme.Bold).Margin = Theme.Pad(0, 12, 0, 0);
            foreach (var id in new[] { "oc.warn.1", "oc.warn.2", "oc.warn.3" }) Line(Strings.T(id)).Margin = Theme.Pad(0, 4, 0, 4);
            Line(Strings.T("oc.warn.safety"), Theme.Dim).Margin = Theme.Pad(0, 4, 0, 0);
            var accept = Ui.Check(Strings.T("oc.accept"), Inner);
            accept.Margin = Theme.Pad(0, 12, 0, 0);
            accept.CheckedChanged += (s, e) => { _answers.Accepted = accept.Checked; Changed(); };
            Body.Controls.Add(accept);
            _go = Add(Strings.T("ui.continue"), DialogResult.OK, true);
            var cancel = Add(Strings.T("ui.cancel"), DialogResult.Cancel);
            CancelButton = cancel;
            AcceptButton = cancel;         // Enter never accepts a risk by accident
            Changed();
        }

        void Cooler(uint tier, string text)
        {
            var r = Ui.Radio(text, Inner);
            r.Font = Theme.Body;
            r.Checked = tier == _answers.Tier;
            r.CheckedChanged += (s, e) => { if (r.Checked) { _answers.Tier = tier; Changed(); } };
            Body.Controls.Add(r);
        }

        void Changed()
        {
            _short.Visible = _answers.Tier != OcUnlock.None && !_answers.Reaches(_cpuMHz);
            _go.Enabled = _answers.Complete && _answers.Reaches(_cpuMHz);
        }

        // The cooler, or None when the person did not answer everything.
        public static uint Ask(IWin32Window owner, uint cpuMHz = 0)
        {
            using (var d = new OcDialog(cpuMHz)) return d.ShowDialog(owner) == DialogResult.OK ? d._answers.Tier : OcUnlock.None;
        }

        // With the air cooler and a speed above it, so that the line about a cooler that is not enough shows.
        internal static Form Sample()
        {
            var d = new OcDialog(OcUnlock.CpuMaxMHz(OcUnlock.Liquid));
            d._answers.Tier = OcUnlock.Air;
            d.Changed();
            return d;
        }
    }

    public sealed partial class MainForm
    {
        CardPanel BuildOcCard(int width, bool installed)
        {
            var card = new CardPanel(Strings.T("oc.title"), width);
            Mark("graphics.tuning.oc", card);
            if (!OcUnlock.Available)
            {
                // A board the driver does not identify as a BC-250, or a driver older than the tiers: no control.
                card.Add(Ui.Dim(Strings.T(installed ? "board.unsupported" : "oc.not-installed"), card.Inner));
                return card;
            }
            uint? stored = _snap != null ? _snap.P(OcUnlock.TierName) : null;
            card.Pair(Strings.T("oc.now"), OcUnlock.StateText(_snap != null ? _snap.P(OcUnlock.LastReasonName) : null));
            if ((stored ?? OcUnlock.None) != OcUnlock.Effective)
            {
                card.Pair(Strings.T("oc.next"), OcUnlock.TierText(stored ?? OcUnlock.None));
                if (stored != null && stored != OcUnlock.None) card.Add(Ui.Label(Strings.T("oc.note.limits"), null, null, card.Inner));
            }
            card.Add(Ui.Dim(Strings.T("oc.intro", OcUnlock.GpuMaxMHz(OcUnlock.None), OcUnlock.CpuMaxMHz(OcUnlock.None)), card.Inner));
            card.Add(Ui.Dim(Strings.T("oc.lock.short"), card.Inner));
            var unlock = Ui.Button(Strings.T("oc.unlock"), (s, e) => RunOcUnlock());
            unlock.Enabled = !ReadOnlyProbe && installed;
            var off = Ui.Button(Strings.T("oc.off"), (s, e) => RunAction(OcUnlock.Action, new Recovery.PlanArgs { OcTier = OcUnlock.None }, resultCard: "oc"));
            off.Enabled = !ReadOnlyProbe && installed && (stored != null || OcUnlock.Effective != OcUnlock.None);
            card.Add(Ui.WrapRow(card.Inner, unlock, off));
            var result = ResultLine(card.Inner, "oc");
            if (result != null) card.Add(result);
            return card;
        }

        // The answer, then the ordinary plan. A cancel writes nothing.
        void RunOcUnlock()
        {
            uint tier = OcDialog.Ask(this);
            if (tier == OcUnlock.None) { Result(Strings.T("oc.stopped"), true, "oc"); return; }
            RunAction(OcUnlock.Action, new Recovery.PlanArgs { OcTier = tier }, resultCard: "oc");
        }
    }
}
