// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Driver page card and modal dialog for the Windows 11 Installer USB builder (docs/design/nagi-usb-installer.md).
// Launches elevated --nagi-usb build with cross-UAC disk identity pinning and explicit two-step erase confirmation.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed partial class MainForm
    {
        CardPanel BuildNagiUsbCard(int width)
        {
            var card = new CardPanel(Strings.T("usb.title"), width);
            Mark("driver.nagi-usb", card);
            card.Add(Ui.Dim(Strings.T("usb.intro"), card.Inner));
            card.Add(Ui.Dim(Strings.T("usb.policy"), card.Inner));
            var openBtn = Ui.Button(Strings.T("usb.btn.open"), (s, e) => OpenNagiUsbDialog(), true);
            openBtn.Enabled = !EfiFixture;
            card.Add(Ui.WrapRow(card.Inner, openBtn));
            return card;
        }

        void OpenNagiUsbDialog()
        {
            if (EfiFixture) return;
            using (var dlg = new NagiUsbDialog(false))
            {
                dlg.ShowDialog(this);
            }
        }
    }

    sealed class NagiUsbDialog : ThemedDialog
    {
        readonly bool _sample;
        readonly TextBox _isoBox;
        readonly ComboBox _usbCombo;
        readonly Label _statusLabel;
        readonly CheckBox _eraseAck;
        readonly Button _browseBtn, _refreshBtn, _closeBtn, _buildBtn;

        List<NagiUsbDiskInfo> _disks = new List<NagiUsbDiskInfo>();
        NagiUsbIsoInfo _isoInfo;
        NagiUsbPreflightSummary _preflight;
        string _efiKitDir;
        bool _busy;

        public NagiUsbDialog(bool sample) : base(Strings.T("usb.dialog.title"), 540)
        {
            _sample = sample;
            _efiKitDir = sample ? null : NagiUsbActions.FindBundledEfiKitDir();

            Line(Strings.T("usb.dialog.intro"), Theme.Dim);
            Line(Strings.T("usb.policy"), Theme.Warn);

            Line(Strings.T("usb.field.iso"), null, Theme.Bold);
            _isoBox = new TextBox
            {
                ReadOnly = true,
                Width = Inner,
                BackColor = Theme.Nav,
                ForeColor = Theme.Text,
                BorderStyle = BorderStyle.FixedSingle,
                Font = Theme.Body,
                TabStop = true,
                AccessibleName = Strings.T("usb.field.iso")
            };
            Body.Controls.Add(_isoBox);

            _browseBtn = Ui.Button(Strings.T("usb.btn.browse"), (s, e) => BrowseIso());
            Body.Controls.Add(Ui.WrapRow(Inner, _browseBtn));

            Line(Strings.T("usb.field.drive"), null, Theme.Bold);
            _usbCombo = new ComboBox
            {
                DropDownStyle = ComboBoxStyle.DropDownList,
                Width = Inner,
                Font = Theme.Body,
                TabStop = true,
                AccessibleName = Strings.T("usb.field.drive")
            };
            _usbCombo.SelectedIndexChanged += (s, e) => RefreshPreflight();
            Body.Controls.Add(_usbCombo);

            _refreshBtn = Ui.Button(Strings.T("usb.btn.refresh"), (s, e) => ReloadDisks());
            Body.Controls.Add(Ui.WrapRow(Inner, _refreshBtn));

            Line(Strings.T("usb.field.preflight"), null, Theme.Bold);
            _statusLabel = Line(Strings.T("usb.preflight.idle"), Theme.Dim);

            _eraseAck = new CheckBox
            {
                Text = Strings.T("usb.erase.ack"),
                AutoSize = true,
                MaximumSize = new Size(Inner, 0),
                ForeColor = Theme.Warn,
                BackColor = Theme.Back,
                Font = Theme.Body,
                TabStop = true,
                AccessibleName = Strings.T("usb.erase.ack"),
                Margin = Theme.Pad(0, 8, 0, 4)
            };
            _eraseAck.CheckedChanged += (s, e) => UpdateBuildEnabled();
            Body.Controls.Add(_eraseAck);

            _closeBtn = Add(Strings.T("ui.cancel"), DialogResult.Cancel);
            _buildBtn = Ui.Button(Strings.T("usb.btn.create"), (s, e) => StartUsbBuild(), true);
            _buildBtn.Margin = Theme.Pad(10, 0, 0, 0);
            _buildBtn.Enabled = false;
            Buttons.Controls.Add(_buildBtn);

            CancelButton = _closeBtn;
            ActiveControl = _closeBtn;

            if (_sample)
            {
                _disks = NagiUsbControl.FixtureDisks();
                PopulateDiskCombo();
                _isoBox.Text = NagiUsbControl.FixtureIso().IsoPath;
                _statusLabel.Text = Strings.T("usb.preflight.idle");
            }
            else
            {
                ReloadDisks();
            }
        }

        internal static Form Sample() { return new NagiUsbDialog(true); }

        // SHOULD-FIX-4: Never allow closing the dialog while an active USB inspection or write is running.
        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (_busy)
            {
                e.Cancel = true;
                _statusLabel.ForeColor = Theme.Warn;
                _statusLabel.Text = Strings.T("usb.busy.close-blocked");
                return;
            }
            base.OnFormClosing(e);
        }

        void PopulateDiskCombo()
        {
            _usbCombo.Items.Clear();
            if (_disks == null || _disks.Count == 0)
            {
                _usbCombo.Items.Add(Strings.T("usb.drive.none"));
                _usbCombo.SelectedIndex = 0;
                _usbCombo.Enabled = false;
                return;
            }
            for (int i = 0; i < _disks.Count; i++)
                _usbCombo.Items.Add(_disks[i].FormatLabel());
            _usbCombo.SelectedIndex = 0;
            _usbCombo.Enabled = !_busy;
        }

        NagiUsbDiskInfo SelectedDisk()
        {
            int idx = _usbCombo.SelectedIndex;
            if (_disks == null || idx < 0 || idx >= _disks.Count) return null;
            return _disks[idx];
        }

        void ReloadDisks()
        {
            if (_sample || _busy) return;
            _disks = NagiUsbActions.DiscoverUsbDisks();
            PopulateDiskCombo();
            RefreshPreflight();
        }

        void BrowseIso()
        {
            if (_sample || _busy) return;
            using (var ofd = new OpenFileDialog
            {
                Title = Strings.T("usb.browse.title"),
                Filter = Strings.T("usb.browse.filter"),
                CheckFileExists = true
            })
            {
                if (ofd.ShowDialog(this) != DialogResult.OK) return;
                _isoBox.Text = ofd.FileName;
                InspectSelectedIso(ofd.FileName);
            }
        }

        void InspectSelectedIso(string isoPath)
        {
            _busy = true;
            _isoInfo = null;
            _preflight = null;
            _statusLabel.ForeColor = Theme.Dim;
            _statusLabel.Text = Strings.T("usb.preflight.checking");
            UpdateBuildEnabled();

            string kit = _efiKitDir;
            Task.Run(() => Crash.Watched("Nagi USB ISO inspect", () =>
            {
                string err;
                var info = NagiUsbActions.InspectIsoLive(isoPath, kit, out err);
                return new KeyValuePair<NagiUsbIsoInfo, string>(info, err);
            })).ContinueWith(t =>
            {
                if (IsDisposed || Disposing) return;
                _busy = false;
                if (t.Status == TaskStatus.RanToCompletion && t.Result.Key != null)
                {
                    _isoInfo = t.Result.Key;
                    RefreshPreflight();
                }
                else
                {
                    _statusLabel.ForeColor = Theme.Warn;
                    _statusLabel.Text = Strings.T("usb.preflight.blocked", Strings.T("usb.preflight.unknown-error"));
                    UpdateBuildEnabled();
                }
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void RefreshPreflight()
        {
            if (_sample) return;
            var disk = SelectedDisk();
            if (disk == null || _isoInfo == null)
            {
                _preflight = null;
                _statusLabel.ForeColor = Theme.Dim;
                _statusLabel.Text = Strings.T("usb.preflight.idle");
                UpdateBuildEnabled();
                return;
            }
            var payload = EfiStageControl.LoadPayloadFromDirectory(_efiKitDir, Program.VersionText);
            _preflight = NagiUsbControl.SummarizePreflight(disk, _isoInfo, payload, false);
            _statusLabel.ForeColor = _preflight.Ok ? Theme.Good : Theme.Warn;
            _statusLabel.Text = NagiUsbControl.FormatPreflightText(_preflight);
            UpdateBuildEnabled();
        }

        void UpdateBuildEnabled()
        {
            _browseBtn.Enabled = !_busy;
            _refreshBtn.Enabled = !_busy;
            _closeBtn.Enabled = !_busy;
            _usbCombo.Enabled = !_busy && _disks != null && _disks.Count > 0;
            _eraseAck.Enabled = !_busy;
            _buildBtn.Enabled = !_sample && !_busy && _preflight != null && _preflight.Ok && _eraseAck.Checked;
        }

        void StartUsbBuild()
        {
            if (_sample || _busy || _preflight == null || !_preflight.Ok || !_eraseAck.Checked) return;
            var disk = SelectedDisk();
            if (disk == null) return;

            // Step 2 of two-step erase confirmation before UAC elevation.
            var plan = new PlainDialog { Title = Strings.T("usb.confirm.title") };
            plan.Changes.Add(Strings.T("usb.confirm.erase", disk.FormatLabel()));
            plan.Changes.Add(Strings.T("usb.confirm.stage"));
            plan.Notes.Add(Strings.T("usb.confirm.note"));
            if (!ConfirmDialog.Ask(this, plan, Hints.AntiCheat())) return;

            string tempOut = Path.Combine(Path.GetTempPath(), "nagi-usb-build-" + Guid.NewGuid().ToString("N") + ".json");
            var req = new NagiUsbCliRequest
            {
                Verb = "build",
                IsoPath = _isoBox.Text,
                DiskNumber = disk.DiskNumber,
                EfiKitDir = _efiKitDir,
                PackageDir = NagiUsbActions.FindBundledPackageDir(),
                WinPeExe = NagiUsbActions.FindBundledWinPeExe(),
                ExpectedUniqueId = disk.UniqueId,
                ExpectedSerial = disk.SerialNumber,
                ExpectedSizeBytes = disk.SizeBytes,
                ExpectedFriendlyName = disk.FriendlyName,
                OutFile = tempOut,
                ConfirmErase = true
            };
            string[] cliArgs = NagiUsbControl.BuildElevatedArgs(req);

            _busy = true;
            _statusLabel.ForeColor = Theme.Dim;
            _statusLabel.Text = Strings.T("usb.building");
            UpdateBuildEnabled();

            Task.Run(() => Crash.Watched("Nagi USB build", () =>
            {
                int code = Program.RunElevatedCode(cliArgs);
                string outJson = null;
                try
                {
                    if (File.Exists(tempOut)) outJson = File.ReadAllText(tempOut, Encoding.UTF8);
                }
                catch (Exception) { }
                finally
                {
                    try { if (File.Exists(tempOut)) File.Delete(tempOut); } catch (Exception) { }
                }
                return new KeyValuePair<int, string>(code, outJson);
            })).ContinueWith(t =>
            {
                if (IsDisposed || Disposing) return;
                _busy = false;
                int code = t.Status == TaskStatus.RanToCompletion ? t.Result.Key : 1;
                string outJson = t.Status == TaskStatus.RanToCompletion ? t.Result.Value : null;
                if (code == 0)
                {
                    _statusLabel.ForeColor = Theme.Good;
                    _statusLabel.Text = Strings.T("usb.done");
                    _eraseAck.Checked = false;
                }
                else if (code == Program.NotElevated)
                {
                    _statusLabel.ForeColor = Theme.Warn;
                    _statusLabel.Text = Strings.T("efi.cancelled");
                }
                else
                {
                    bool parsedOk;
                    string refusalCode;
                    _statusLabel.ForeColor = Theme.Warn;
                    // The refusal code of a write step names the step in plain words, and the log file the
                    // elevated worker wrote carries the error text a tester sends on.
                    string text = NagiUsbControl.TryParseBuildOutJson(outJson, out parsedOk, out refusalCode) &&
                                  !string.IsNullOrWhiteSpace(refusalCode)
                        ? Strings.T("usb.preflight.blocked", NagiUsbControl.FormatRefusalText(refusalCode))
                        : Strings.T("usb.failed");
                    _statusLabel.Text = text + "\n" + Strings.T("usb.failed.log", NagiUsbHost.ResolveBuildLogPath());
                }
                UpdateBuildEnabled();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }
    }
}
