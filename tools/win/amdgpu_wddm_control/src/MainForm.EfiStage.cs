// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Driver page card for EFI stage management and UEFI boot order configuration
// (docs/design/efi-stage-management.md). Displays installed stage version, start route, Secure Boot state,
// pre-start TPM witness and ordered UEFI firmware entries in plain words, and triggers elevated --efi-stage
// operations after explicit confirmation.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        EfiStageSnapshot _efiStage;
        int _efiSelectedDisk = -1;
        int _efiReadEpoch;
        bool _efiReading, _efiChanging, _efiReadFailed;
        List<BootOrderEntry> _bootOrderDraft;
        int _bootOrderSelected;
        readonly List<Button> _bootOrderRows = new List<Button>();

        bool EfiFixture { get { return _smoke || ReadOnlyProbe || _fixture; } }

        void ReadEfiStage()
        {
            if (!EfiStageControl.CanRead(BoardCapabilities.Current)) return;
            if (EfiFixture) { _efiStage = EfiStageControl.Fixture(); return; }
            if (_efiReading || _efiChanging || !IsHandleCreated) return;
            _efiReading = true;
            int disk = _efiSelectedDisk, epoch = _efiReadEpoch;
            if (_page == "driver") ShowPage(_page, null, false);
            Task.Run(() => Crash.Watched("EFI stage read", () => EfiStageActions.ReadSnapshot(null, disk))).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiReading = false;
                if (!EfiStageControl.IsCurrentRead(BoardCapabilities.Current, disk, epoch, _efiSelectedDisk, _efiReadEpoch))
                {
                    ReadEfiStage();
                    return;
                }
                _efiReadFailed = task.Status != TaskStatus.RanToCompletion || task.Result == null;
                _efiStage = _efiReadFailed ? null : task.Result;
                _bootOrderDraft = null;
                _bootOrderSelected = 0;
                ComputeStatus();
                if (_page == "driver" || _page == "home") ShowPage(_page, null, false);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        CardPanel BuildEfiStageCard(int width)
        {
            if (EfiFixture && _efiStage == null) _efiStage = EfiStageControl.Fixture();
            var card = new CardPanel(Strings.T("efi.title"), width);
            Mark("driver.efi-stage", card);
            card.Add(Ui.Dim(Strings.T("efi.intro"), card.Inner));
            card.Add(Ui.Label(Strings.T("anticheat.warning"), null, Theme.Warn, card.Inner));
            if (_efiReadFailed)
                card.Add(Ui.Label(Strings.T("efi.read-failed"), Theme.Bold, Theme.Warn, card.Inner));
            else if (_efiReading && _efiStage == null)
                card.Add(Ui.Dim(Strings.T("efi.reading"), card.Inner));

            var snap = _efiStage;
            bool hasTarget = EfiStageControl.HasActionTarget(snap, _efiSelectedDisk);
            if (snap != null && snap.Disks != null && (snap.Disks.Count > 1 || (!hasTarget && snap.Disks.Count == 1)))
            {
                card.Add(Ui.Dim(Strings.T("efi.disk"), card.Inner));
                var diskCombo = new ComboBox
                {
                    DropDownStyle = ComboBoxStyle.DropDownList,
                    Width = card.Inner,
                    Font = Theme.Body,
                    Enabled = !_efiReading && !_efiChanging && !EfiFixture,
                    AccessibleName = Strings.T("efi.disk")
                };
                int wanted = _efiSelectedDisk >= 0 ? _efiSelectedDisk : snap.SelectedDiskNumber;
                int sel = -1;
                for (int i = 0; i < snap.Disks.Count; i++)
                {
                    diskCombo.Items.Add(snap.Disks[i].Label);
                    if (snap.Disks[i].DiskNumber == wanted) sel = i;
                }
                diskCombo.SelectedIndex = sel;
                var disksCopy = snap.Disks.ToArray();
                diskCombo.SelectedIndexChanged += (s, e) =>
                {
                    int idx = diskCombo.SelectedIndex;
                    if (idx >= 0 && idx < disksCopy.Length && disksCopy[idx].DiskNumber != _efiSelectedDisk)
                    {
                        _efiSelectedDisk = disksCopy[idx].DiskNumber;
                        ReadEfiStage();
                    }
                };
                card.Add(diskCombo);
            }
            card.Pair(Strings.T("efi.version"), EfiStageControl.VersionText(snap));
            card.Pair(Strings.T("efi.route"), EfiStageControl.RouteText(snap));
            card.Pair(Strings.T("efi.sb"), EfiStageControl.SecureBootText(snap));
            card.Pair(Strings.T("efi.tpm"), EfiStageControl.TpmWitnessText(snap));
            if (snap != null && (snap.StageInstalled || snap.TpmStatePresent || snap.TpmWitnessConfirmed))
            {
                card.Pair(Strings.T("efi.tpm.slot"), TpmDiagnostics.StateSlotText(snap.TpmDiagnostics));
                card.Pair(Strings.T("efi.tpm.authority"), TpmDiagnostics.AuthorityText(snap.TpmDiagnostics));
            }

            bool busy = _efiReading || _efiChanging || EfiFixture;
            var refresh = Ui.Button(Strings.T("efi.btn.refresh"), (s, e) => ReadEfiStage());
            refresh.Enabled = !_efiReading && !_efiChanging;

            var repairFiles = Ui.Button(Strings.T("efi.btn.repair-files"), (s, e) => RunEfiStageAction("repair-files", "efi.plan.repair-files", false));
            bool canUseOptions = !busy && hasTarget && EfiStageControl.CanUseSavedOptions(BoardCapabilities.Current);
            repairFiles.Enabled = canUseOptions;

            bool needsRepair = snap != null && snap.NeedsRouteRepair;
            bool canSwitchRoute = snap != null && snap.StageInstalled && snap.MediaRoute != "mbr-usb";
            bool stageActive = snap != null && (snap.BootRoute == "stage-permanent" || snap.BootRoute == "stage-onetime");

            var buttons = Ui.WrapRow(card.Inner, refresh, repairFiles);
            if (needsRepair)
            {
                var repairRoute = Ui.Button(Strings.T("efi.btn.repair-route"), (s, e) => RunEfiStageAction("repair-boot", "efi.plan.repair-route", true), true);
                repairRoute.Enabled = canUseOptions;
                buttons.Controls.Add(repairRoute);
            }
            else if (canSwitchRoute && !stageActive)
            {
                var enableRoute = Ui.Button(Strings.T("efi.btn.enable-route"), (s, e) => RunEfiStageAction("enable-boot", "efi.plan.enable-route", true));
                enableRoute.Enabled = canUseOptions;
                buttons.Controls.Add(enableRoute);
            }
            if (canSwitchRoute && (stageActive || needsRepair))
            {
                var removeRoute = Ui.Button(Strings.T("efi.btn.remove-route"), (s, e) => RunEfiStageAction("remove-boot", "efi.plan.remove-route", false));
                removeRoute.Enabled = !busy && hasTarget;
                buttons.Controls.Add(removeRoute);
            }
            card.Add(buttons);

            BuildBootOrderSection(card, snap, busy);

            var result = ResultLine(card.Inner);
            if (result != null) card.Add(result);
            return card;
        }

        void BuildBootOrderSection(CardPanel card, EfiStageSnapshot snap, bool busy)
        {
            _bootOrderRows.Clear();
            var heading = Ui.Label(Strings.T("efi.bootorder.title"), Theme.CardTitle, null, card.Inner);
            heading.Margin = Theme.Pad(0, 12, 0, 2);
            card.Add(heading);
            card.Add(Ui.Dim(Strings.T("efi.bootorder.intro"), card.Inner));

            var diag = BootOrder.Diagnose(snap);
            Color? firstColor = diag.NagiIsFirst && diag.BootedViaNagiEfi ? Theme.Good
                : diag.Reminder != BootOrderReminderKind.None ? Theme.Warn
                : (Color?)null;
            card.Pair(Strings.T("efi.bootorder.first"), BootOrder.FirstEntryText(snap, diag), firstColor);

            if (diag.Reminder == BootOrderReminderKind.NotBootedViaNagi)
                card.Add(Ui.Label(Strings.T("efi.bootorder.warn.not-booted"), Theme.Bold, Theme.Warn, card.Inner));
            else if (diag.Reminder == BootOrderReminderKind.NotFirstInOrder)
                card.Add(Ui.Label(Strings.T("efi.bootorder.warn.not-first"), Theme.Bold, Theme.Warn, card.Inner));
            else if (diag.Reminder == BootOrderReminderKind.NoNagiEntry)
                card.Add(Ui.Label(Strings.T("efi.bootorder.warn.no-entry"), Theme.Bold, Theme.Warn, card.Inner));

            if (diag.ShowUsbBiosHint)
                card.Add(Ui.Label(Strings.T("efi.bootorder.usb-hint"), null, Theme.Warn, card.Inner));

            var bo = snap != null ? snap.BootOrder : null;
            bool hasPrevious = bo != null && bo.PreviousOrder != null && bo.PreviousOrder.Count > 0;

            if (bo == null || !bo.Readable)
            {
                if (bo != null && bo.NeedsAdmin)
                {
                    card.Add(Ui.Dim(Strings.T("efi.bootorder.needs-admin"), card.Inner));
                    var loadBtn = Ui.Button(Strings.T("efi.bootorder.btn.load"), (s, e) => LoadBootOrderElevated());
                    loadBtn.Enabled = !busy;
                    var adminRow = Ui.WrapRow(card.Inner, loadBtn);
                    if (hasPrevious)
                    {
                        var restoreOnly = Ui.Button(Strings.T("efi.bootorder.btn.restore"), (s, e) => RestoreBootOrder());
                        restoreOnly.Enabled = !busy;
                        adminRow.Controls.Add(restoreOnly);
                    }
                    card.Add(adminRow);
                }
                else
                {
                    card.Add(Ui.Dim(Strings.T("efi.bootorder.unavailable"), card.Inner));
                }
                return;
            }

            var liveEntries = bo.Entries ?? new List<BootOrderEntry>();
            var working = _bootOrderDraft ?? liveEntries;
            if (working.Count == 0)
            {
                card.Add(Ui.Dim(Strings.T("efi.bootorder.empty"), card.Inner));
                return;
            }

            if (_bootOrderSelected < 0 || _bootOrderSelected >= working.Count) _bootOrderSelected = 0;

            for (int i = 0; i < working.Count; i++)
            {
                int idx = i;
                var entry = working[i];
                bool selected = idx == _bootOrderSelected;
                string displayName = BootOrder.EntryDisplayName(entry, idx + 1);
                string rowText = BootOrder.FormatEntryRow(entry, idx + 1);
                var rowBtn = new Button
                {
                    Text = rowText,
                    AutoSize = true,
                    AutoSizeMode = AutoSizeMode.GrowAndShrink,
                    MinimumSize = new Size(card.Inner, 0),
                    MaximumSize = new Size(card.Inner, 0),
                    FlatStyle = FlatStyle.Flat,
                    TextAlign = ContentAlignment.MiddleLeft,
                    ForeColor = entry != null && entry.IsNagiEfi ? Theme.Teal : Theme.Text,
                    BackColor = selected ? Theme.CardHi : Theme.Nav,
                    Font = selected || (entry != null && entry.IsNagiEfi) ? Theme.Bold : Theme.Body,
                    Padding = Theme.Pad(10, 5, 10, 5),
                    Margin = Theme.Pad(0, 2, 0, 2),
                    Cursor = Cursors.Hand,
                    UseMnemonic = false,
                    TabStop = true,
                    AccessibleName = Strings.T(selected ? "efi.bootorder.row-selected" : "efi.bootorder.row", idx + 1, displayName)
                };
                Color idleBorder = selected ? Theme.Focus : Theme.Line;
                int idleBorderSize = selected ? 2 : 1;
                rowBtn.FlatAppearance.BorderColor = idleBorder;
                rowBtn.FlatAppearance.BorderSize = idleBorderSize;
                rowBtn.GotFocus += (s, e) => { rowBtn.FlatAppearance.BorderColor = Theme.Focus; rowBtn.FlatAppearance.BorderSize = 2; };
                rowBtn.LostFocus += (s, e) => { rowBtn.FlatAppearance.BorderColor = idleBorder; rowBtn.FlatAppearance.BorderSize = idleBorderSize; };
                rowBtn.Click += (s, e) =>
                {
                    SelectBootOrderRow(idx);
                };
                rowBtn.PreviewKeyDown += (s, e) =>
                {
                    if (e.KeyCode == Keys.Up || e.KeyCode == Keys.Down) e.IsInputKey = true;
                };
                rowBtn.KeyDown += (s, e) =>
                {
                    if (e.KeyCode == Keys.Up && idx > 0)
                    {
                        e.Handled = true;
                        SelectBootOrderRow(idx - 1);
                    }
                    else if (e.KeyCode == Keys.Down && idx < working.Count - 1)
                    {
                        e.Handled = true;
                        SelectBootOrderRow(idx + 1);
                    }
                };
                _bootOrderRows.Add(rowBtn);
                card.Add(rowBtn);
            }

            bool dirty = !BootOrder.SameOrder(working, liveEntries);
            if (dirty)
                card.Add(Ui.Label(Strings.T("efi.bootorder.unsaved"), null, Theme.Teal, card.Inner));

            int nagiIdx = -1;
            for (int i = 0; i < working.Count; i++)
                if (working[i] != null && working[i].IsNagiEfi) { nagiIdx = i; break; }

            var moveUp = Ui.Button(Strings.T("efi.bootorder.btn.up"), (s, e) =>
            {
                if (_bootOrderSelected <= 0) return;
                _bootOrderDraft = new List<BootOrderEntry>(BootOrder.MoveUp(working, _bootOrderSelected));
                _bootOrderSelected--;
                ShowPage(_page, null, false);
            });
            moveUp.Enabled = !busy && _bootOrderSelected > 0;

            var moveDown = Ui.Button(Strings.T("efi.bootorder.btn.down"), (s, e) =>
            {
                if (_bootOrderSelected < 0 || _bootOrderSelected >= working.Count - 1) return;
                _bootOrderDraft = new List<BootOrderEntry>(BootOrder.MoveDown(working, _bootOrderSelected));
                _bootOrderSelected++;
                ShowPage(_page, null, false);
            });
            moveDown.Enabled = !busy && _bootOrderSelected >= 0 && _bootOrderSelected < working.Count - 1;

            var nagiFirst = Ui.Button(Strings.T("efi.bootorder.btn.nagi-first"), (s, e) =>
            {
                _bootOrderDraft = new List<BootOrderEntry>(BootOrder.PromoteNagiEfiFirst(working));
                _bootOrderSelected = 0;
                ShowPage(_page, null, false);
            });
            nagiFirst.Enabled = !busy && nagiIdx > 0;

            var applyBtn = Ui.Button(Strings.T("efi.bootorder.btn.apply"), (s, e) => ApplyBootOrder(working), dirty);
            applyBtn.Enabled = !busy && dirty;

            var restoreBtn = Ui.Button(Strings.T("efi.bootorder.btn.restore"), (s, e) => RestoreBootOrder());
            restoreBtn.Enabled = !busy && hasPrevious;

            card.Add(Ui.WrapRow(card.Inner, moveUp, moveDown, nagiFirst, applyBtn, restoreBtn));
        }

        void SelectBootOrderRow(int idx)
        {
            _bootOrderSelected = idx;
            ShowPage(_page, null, false);
            if (!_smoke && idx >= 0 && idx < _bootOrderRows.Count && !_bootOrderRows[idx].IsDisposed)
                _bootOrderRows[idx].Focus();
        }

        void LoadBootOrderElevated()
        {
            if (EfiFixture || _efiChanging || _efiReading) return;
            int disk = _efiSelectedDisk, epoch = _efiReadEpoch;
            _efiChanging = true;
            Result(Strings.T("efi.reading"), true);
            string tempOut = Path.Combine(Path.GetTempPath(), "amdgpu-wddm-boot-order-" + Guid.NewGuid().ToString("N") + ".json");
            Task.Run(() => Crash.Watched("UEFI boot order read", () =>
            {
                try
                {
                    int code = Program.RunElevatedCode(EfiStageControl.CliSwitch, "boot-order-read", "--out", tempOut);
                    BootOrderSnapshot loaded = null;
                    if (code == 0 && File.Exists(tempOut))
                    {
                        string json = File.ReadAllText(tempOut, Encoding.UTF8);
                        BootOrder.TryParseSnapshot(json, out loaded);
                    }
                    return new KeyValuePair<int, BootOrderSnapshot>(code, loaded);
                }
                finally
                {
                    try { if (File.Exists(tempOut)) File.Delete(tempOut); } catch (Exception) { }
                }
            })).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiChanging = false;
                if (!EfiStageControl.IsCurrentRead(BoardCapabilities.Current, disk, epoch, _efiSelectedDisk, _efiReadEpoch))
                {
                    ReadEfiStage();
                    return;
                }
                if (task.Status == TaskStatus.RanToCompletion)
                {
                    int code = task.Result.Key;
                    var loaded = task.Result.Value;
                    if (code == 0 && loaded != null && loaded.Readable)
                    {
                        if (_efiStage == null) _efiStage = new EfiStageSnapshot { ReadOk = true };
                        _efiStage.BootOrder = loaded;
                        _bootOrderDraft = null;
                        _bootOrderSelected = 0;
                        ComputeStatus();
                        _lastResult = null;
                        ShowPage(_page, null, false);
                        return;
                    }
                    Result(Strings.T(code == Program.NotElevated ? "efi.cancelled" : "efi.bootorder.load-failed"), false);
                    return;
                }
                Result(Strings.T("efi.bootorder.load-failed"), false);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        static void UpdateBootRouteFromOrder(EfiStageSnapshot snap, IList<BootOrderEntry> order)
        {
            if (snap == null || order == null || string.Equals(snap.MediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase))
                return;
            if (order.Count > 0 && order[0] != null && order[0].IsNagiEfi)
            {
                snap.BootRoute = "stage-permanent";
                snap.NeedsRouteRepair = false;
            }
            else if (order.Any(e => e != null && e.IsNagiEfi))
            {
                snap.BootRoute = "needs-repair";
                snap.NeedsRouteRepair = true;
            }
        }

        void ApplyBootOrder(IList<BootOrderEntry> draft)
        {
            if (EfiFixture || _efiChanging || _efiReading || draft == null || draft.Count == 0) return;
            string[] validatedIds;
            string err;
            if (!BootOrder.ValidateOrder(draft.Select(e => e.Id).ToArray(), out validatedIds, out err))
            {
                Result(Strings.T("efi.bootorder.failed"), false);
                return;
            }
            string firstLabel = BootOrder.EntryDisplayName(draft[0], 1);
            var plan = new PlainDialog { Title = Strings.T("efi.bootorder.title") };
            plan.Changes.Add(Strings.T("efi.bootorder.plan.apply", firstLabel));
            plan.Notes.Add(Strings.T("efi.plan.restart"));
            if (!ConfirmDialog.Ask(this, plan, draft[0].IsNagiEfi ? Hints.AntiCheat() : null)) return;

            string orderCsv = BootOrder.FormatOrderCsv(validatedIds);
            var snapshotDraft = draft.ToList();
            _efiChanging = true;
            Result(Strings.T("efi.bootorder.working"), true);
            Task.Run(() => Crash.Watched("UEFI boot order apply", () =>
                Program.RunElevatedCode(EfiStageControl.CliSwitch, "efi-boot-order", "--order", orderCsv))).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiChanging = false;
                int code = task.Status == TaskStatus.RanToCompletion ? task.Result : 1;
                if (code == 0)
                {
                    if (_efiStage != null && _efiStage.BootOrder != null)
                    {
                        var prev = _efiStage.BootOrder.Entries != null
                            ? _efiStage.BootOrder.Entries.Select(e => e.Id).ToList()
                            : new List<string>();
                        _efiStage.BootOrder.Entries = snapshotDraft;
                        if (prev.Count > 0) _efiStage.BootOrder.PreviousOrder = prev;
                        UpdateBootRouteFromOrder(_efiStage, snapshotDraft);
                    }
                    _bootOrderDraft = null;
                    ComputeStatus();
                    Result(Strings.T("efi.bootorder.done"), true);
                    if (Program.IsElevated()) ReadEfiStage();
                }
                else
                {
                    Result(Strings.T(code == Program.NotElevated ? "efi.cancelled" : "efi.bootorder.failed"), false);
                }
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void RestoreBootOrder()
        {
            if (EfiFixture || _efiChanging || _efiReading) return;
            var saved = _efiStage != null ? _efiStage.BootOrder : null;
            var first = saved != null ? BootOrder.Restored(saved.Entries, saved.PreviousOrder).FirstOrDefault() : null;
            var plan = new PlainDialog { Title = Strings.T("efi.bootorder.title") };
            plan.Changes.Add(first == null ? Strings.T("efi.bootorder.plan.restore")
                : Strings.T("efi.bootorder.plan.restore-first", BootOrder.EntryDisplayName(first, 1)));
            plan.Notes.Add(Strings.T("efi.plan.restart"));
            // Without administrator rights the entries are not known: the saved order can put Nagi EFI first.
            if (!ConfirmDialog.Ask(this, plan, first == null || first.IsNagiEfi ? Hints.AntiCheat() : null)) return;

            _efiChanging = true;
            Result(Strings.T("efi.bootorder.working"), true);
            Task.Run(() => Crash.Watched("UEFI boot order restore", () =>
                Program.RunElevatedCode(EfiStageControl.CliSwitch, "efi-boot-order-restore"))).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiChanging = false;
                int code = task.Status == TaskStatus.RanToCompletion ? task.Result : 1;
                if (code == 0)
                {
                    _bootOrderDraft = null;
                    _bootOrderSelected = 0;
                    if (_efiStage != null && _efiStage.BootOrder != null && _efiStage.BootOrder.PreviousOrder != null && _efiStage.BootOrder.Entries != null)
                    {
                        var prevLive = _efiStage.BootOrder.Entries.Select(e => e.Id).ToList();
                        var restored = BootOrder.Restored(_efiStage.BootOrder.Entries, _efiStage.BootOrder.PreviousOrder);
                        if (restored.Count > 0)
                        {
                            _efiStage.BootOrder.Entries = restored;
                            _efiStage.BootOrder.PreviousOrder = prevLive;
                            UpdateBootRouteFromOrder(_efiStage, restored);
                        }
                    }
                    ComputeStatus();
                    Result(Strings.T("efi.bootorder.restored"), true);
                    if (Program.IsElevated()) ReadEfiStage();
                }
                else
                {
                    Result(Strings.T(code == Program.NotElevated ? "efi.cancelled" : "efi.bootorder.failed"), false);
                }
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void RunEfiStageAction(string verb, string planKey, bool includeConsent)
        {
            if (EfiFixture || _efiChanging || _efiReading) return;
            var snapshot = _efiStage;
            int disk = _efiSelectedDisk, epoch = _efiReadEpoch;
            if (!EfiStageControl.HasActionTarget(snapshot, disk)) return;
            string target = snapshot.SelectedDiskNumber.ToString(CultureInfo.InvariantCulture);
            var plan = new PlainDialog { Title = Strings.T("efi.plan.title") };
            plan.Notes.Add(Strings.T("efi.disk") + " " + target);
            plan.Changes.Add(Strings.T(planKey));
            plan.Notes.Add(Strings.T("efi.plan.restart"));
            // The verbs with consent start the boot stage before Windows. Windows then sees its TPM and its Secure Boot state.
            if (!ConfirmDialog.Ask(this, plan, includeConsent ? Hints.AntiCheat() : null)) return;

            // The modal confirmation pumps refresh messages. Only act on the confirmed selection.
            if (_efiReading || _efiChanging || !ReferenceEquals(snapshot, _efiStage)
                || !EfiStageControl.IsCurrentRead(BoardCapabilities.Current, disk, epoch, _efiSelectedDisk, _efiReadEpoch)) return;
            var cli = new List<string> { EfiStageControl.CliSwitch, verb, "--expect-esp", target, snapshot.EspIdentity };
            if (includeConsent) cli.Add("--consent");
            if (disk >= 0) { cli.Add("--disk"); cli.Add(disk.ToString(CultureInfo.InvariantCulture)); }
            _efiChanging = true;
            Result(Strings.T("efi.working"), true);
            Task.Run(() => Crash.Watched("EFI stage change", () => Program.RunElevatedCode(cli.ToArray()))).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiChanging = false;
                int code = task.Status == TaskStatus.RanToCompletion ? task.Result : 1;
                Result(Strings.T(code == 0 ? "efi.done" : code == Program.NotElevated ? "efi.cancelled" : "efi.failed"), code == 0);
                ReadEfiStage();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }
    }
}
