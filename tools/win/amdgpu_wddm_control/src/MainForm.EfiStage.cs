// Driver page card for EFI stage management (docs/design/efi-stage-management.md).
// Displays installed stage version, start route, Secure Boot state and pre-start TPM witness in plain words,
// and triggers elevated --efi-stage operations after explicit confirmation.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        EfiStageSnapshot _efiStage;
        int _efiSelectedDisk = -1;
        bool _efiReading, _efiChanging, _efiReadFailed;

        bool EfiFixture { get { return _smoke || ReadOnlyProbe || _fixture; } }

        void ReadEfiStage()
        {
            if (EfiFixture) { _efiStage = EfiStageControl.Fixture(); return; }
            if (_efiReading || _efiChanging || !IsHandleCreated) return;
            _efiReading = true;
            int disk = _efiSelectedDisk;
            if (_page == "driver") ShowPage(_page, null, false);
            Task.Run(() => Crash.Watched("EFI stage read", () => EfiStageActions.ReadSnapshot(null, disk))).ContinueWith(task =>
            {
                if (IsDisposed || Disposing) return;
                _efiReading = false;
                _efiReadFailed = task.Status != TaskStatus.RanToCompletion || task.Result == null;
                _efiStage = _efiReadFailed ? null : task.Result;
                if (_page == "driver") ShowPage(_page, null, false);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        CardPanel BuildEfiStageCard(int width)
        {
            if (EfiFixture && _efiStage == null) _efiStage = EfiStageControl.Fixture();
            var card = new CardPanel(Strings.T("efi.title"), width);
            Mark("driver.efi-stage", card);
            card.Add(Ui.Dim(Strings.T("efi.intro"), card.Inner));
            if (_efiReadFailed)
                card.Add(Ui.Label(Strings.T("efi.read-failed"), Theme.Bold, Theme.Warn, card.Inner));
            else if (_efiReading && _efiStage == null)
                card.Add(Ui.Dim(Strings.T("efi.reading"), card.Inner));

            var snap = _efiStage;
            if (snap != null && snap.Disks != null && snap.Disks.Count > 1)
            {
                card.Add(Ui.Dim(Strings.T("efi.disk"), card.Inner));
                var diskCombo = new ComboBox
                {
                    DropDownStyle = ComboBoxStyle.DropDownList,
                    Width = card.Inner,
                    Font = Theme.Body,
                    Enabled = !_efiReading && !_efiChanging && !EfiFixture
                };
                int wanted = _efiSelectedDisk >= 0 ? _efiSelectedDisk : snap.SelectedDiskNumber;
                int sel = 0;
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
            repairFiles.Enabled = !busy;

            bool needsRepair = snap != null && snap.NeedsRouteRepair;
            bool canSwitchRoute = snap != null && snap.StageInstalled && snap.MediaRoute != "mbr-usb";
            bool stageActive = snap != null && (snap.BootRoute == "stage-permanent" || snap.BootRoute == "stage-onetime");

            var buttons = Ui.WrapRow(card.Inner, refresh, repairFiles);
            if (needsRepair)
            {
                var repairRoute = Ui.Button(Strings.T("efi.btn.repair-route"), (s, e) => RunEfiStageAction("repair-boot", "efi.plan.repair-route", true), true);
                repairRoute.Enabled = !busy;
                buttons.Controls.Add(repairRoute);
            }
            else if (canSwitchRoute && !stageActive)
            {
                var enableRoute = Ui.Button(Strings.T("efi.btn.enable-route"), (s, e) => RunEfiStageAction("enable-boot", "efi.plan.enable-route", true));
                enableRoute.Enabled = !busy;
                buttons.Controls.Add(enableRoute);
            }
            if (canSwitchRoute && (stageActive || needsRepair))
            {
                var removeRoute = Ui.Button(Strings.T("efi.btn.remove-route"), (s, e) => RunEfiStageAction("remove-boot", "efi.plan.remove-route", false));
                removeRoute.Enabled = !busy;
                buttons.Controls.Add(removeRoute);
            }
            card.Add(buttons);
            return card;
        }

        void RunEfiStageAction(string verb, string planKey, bool includeConsent)
        {
            if (EfiFixture || _efiChanging || _efiReading) return;
            var plan = new PlainDialog { Title = Strings.T("efi.plan.title") };
            plan.Changes.Add(Strings.T(planKey));
            plan.Notes.Add(Strings.T("efi.plan.restart"));
            if (!ConfirmDialog.Ask(this, plan, null)) return;

            var cli = new List<string> { EfiStageControl.CliSwitch, verb };
            if (includeConsent) cli.Add("--consent");
            if (_efiSelectedDisk >= 0) { cli.Add("--disk"); cli.Add(_efiSelectedDisk.ToString(CultureInfo.InvariantCulture)); }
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
