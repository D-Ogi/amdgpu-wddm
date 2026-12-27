// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Non-BC-250 Welcome flow and Create Nagi Windows 11 USB wizard inside Nagi Setup
// (docs/design/nagi-usb-installer.md). Shares all host discovery, ISO inspection, build execution,
// and compliant 3-option ISO acquisition logic with AmdgpuWddm.NagiUsbHost and NagiUsbIsoAcquire.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;
using AmdgpuWddm;

namespace AmdgpuWddmSetup
{
    public sealed partial class SetupForm
    {
        static readonly string[] UsbBuildStepIds =
        {
            "verify", "format", "copy-iso", "split-image", "stage-efi", "stage-driver"
        };

        UsbSubState _usbState = UsbSubState.Select;
        bool _usbFromWelcome;
        bool _usbInspecting;
        bool _usbDownloading;
        bool _usbBuilding;
        bool _usbConfirmAck;
        bool _usbBuildOk = true;
        bool _usbBrowserOpenFailed;

        string _usbIsoPath = "";
        string _usbLinkUrl = "";
        string _usbChecksumInput = "";
        string _usbGetIsoError;
        string _usbGetIsoInfo;
        string _usbDownloadFileName = "";
        string _usbDownloadStage = "connecting";
        long _usbDownloadReceived;
        long _usbDownloadTotal;
        double _usbDownloadMbps;
        string _usbBuildStage = "verify";
        int _usbBuildPercent;
        string _usbBuildRefusalCode;
        string _usbBuildFailedStep;
        string _usbBuildLogPath;

        NagiUsbAssetPaths _usbAssets;
        List<NagiUsbDiskInfo> _usbDisks = new List<NagiUsbDiskInfo>();
        int _usbSelectedDiskIndex;
        NagiUsbIsoInfo _usbIsoInfo;
        NagiUsbBuildPlan _usbPlan;
        string _usbInspectErrorCode;

        IsoDownloadsWatcher _usbWatcher;
        System.Windows.Forms.Timer _usbWatchTimer;
        CancellationTokenSource _usbDownloadCts;
        CancellationTokenSource _usbBuildCts;

        // Live-updated controls during download/progress (cleared on screen rebuild).
        IconRow _usbDownloadStatusRow;
        IconRow _usbWatchStatusRow;
        readonly List<IconRow> _usbStepRows = new List<IconRow>();

        void ClearUsbUiRefs()
        {
            _usbDownloadStatusRow = null;
            _usbWatchStatusRow = null;
            _usbStepRows.Clear();
        }

        void DisposeUsb()
        {
            StopUsbWatcher();
            if (_usbDownloadCts != null)
            {
                try { _usbDownloadCts.Cancel(); _usbDownloadCts.Dispose(); } catch (Exception) { }
                _usbDownloadCts = null;
            }
            if (_usbBuildCts != null)
            {
                try { _usbBuildCts.Cancel(); _usbBuildCts.Dispose(); } catch (Exception) { }
                _usbBuildCts = null;
            }
        }

        string ResolveUsbDownloadsDir()
        {
            if (!string.IsNullOrWhiteSpace(_args.UserDownloads)) return _args.UserDownloads;
            return NagiUsbIsoAcquire.ResolveKnownDownloadsFolder() ?? Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        }

        NagiUsbAssetPaths EnsureUsbAssets()
        {
            if (_usbAssets != null) return _usbAssets;
            string exePath = Assembly.GetExecutingAssembly().Location;
            string appDir = Path.GetDirectoryName(exePath);
            _usbAssets = NagiUsbHost.ResolveAssets(appDir, _ownPackage, exePath);
            return _usbAssets;
        }

        void EnterCreateUsb()
        {
            _usbState = UsbSubState.Select;
            _usbConfirmAck = false;
            _usbGetIsoError = null;
            _usbGetIsoInfo = null;
            if (!_smoke)
            {
                _usbAssets = null;
                EnsureUsbAssets();
                ReloadUsbDisksInternal();
            }
            Show(Screen.CreateUsb);
        }

        // ---- Non-BC-250 Welcome Screen ----------------------------------------------------------------------------
        // Strictly preserves local-OS driver install refusal on non-BC-250 hosts while making
        // "Create Nagi Windows 11 USB" the prominent one-click primary action.
        void BuildWelcomeNonBc250(bool ownMissing)
        {
            Title(Strings.T("welcome.non-bc250.title"));
            var version = PackageVersion(_ownPackage);
            if (version != null) Status(Strings.T("welcome.version", version), StatusLine.State.Info);
            Status(Strings.T("welcome.non-bc250.notice"), StatusLine.State.Warn);
            if (ownMissing) Line(Icons.Warning, Theme.Warn, Strings.T("welcome.files-missing"), Theme.Warn);
            Line(Icons.Download, Theme.Teal, Strings.T("welcome.non-bc250.promise.usb"));
            Line(Icons.Shield, Theme.Teal, Strings.T("welcome.non-bc250.promise.efi"));
            Line(Icons.Lock, Theme.Teal, Strings.T("welcome.non-bc250.promise.safe")).Margin = Theme.Pad(0, 3, 0, 18);

            if (!ownMissing)
            {
                _content.Controls.Add(Ui.Quiet(Strings.T("welcome.prepare-link"), Icons.Folder, (s, e) =>
                {
                    _prepFromWelcome = true;
                    _flow = "prepare";
                    Show(Screen.Prepare);
                }));
            }

            var createUsb = AddButton("usb.welcome.cta", (s, e) =>
            {
                _usbFromWelcome = true;
                _flow = "usb";
                EnterCreateUsb();
            }, true, true);
            createUsb.Enabled = !ownMissing;
            CancelButton = AddButton("ui.close", (s, e) => Close());
        }

        // ---- Create Nagi Windows 11 USB Wizard Dispatcher ---------------------------------------------------------

        void BuildCreateUsb()
        {
            switch (_usbState)
            {
                case UsbSubState.GetIso: BuildUsbGetIso(); break;
                case UsbSubState.Downloading: BuildUsbDownloading(); break;
                case UsbSubState.Confirm: BuildUsbConfirm(); break;
                case UsbSubState.Progress: BuildUsbProgress(); break;
                case UsbSubState.Done: BuildUsbDone(); break;
                default: BuildUsbSelect(); break;
            }
        }

        static FlowLayoutPanel WrapActionRow(int width, string accessibleName, params Control[] controls)
        {
            var r = new FlowLayoutPanel
            {
                AutoSize = true,
                AutoSizeMode = AutoSizeMode.GrowAndShrink,
                WrapContents = true,
                MaximumSize = new Size(width, 0),
                Margin = Theme.Pad(0, 4, 0, 2),
                BackColor = Color.Transparent,
                AccessibleName = accessibleName ?? ""
            };
            for (int i = 0; i < controls.Length; i++)
                if (controls[i] != null) r.Controls.Add(controls[i]);
            return r;
        }

        // ---- Sub-state 1: Select ISO & Target USB Drive -----------------------------------------------------------

        void BuildUsbSelect()
        {
            StopUsbWatcher();
            Title(Strings.T("usb.title"));
            Status(Strings.T("usb.policy"), StatusLine.State.Info);

            // Card 1: Windows 11 ISO
            var isoCard = Card(Strings.T("usb.iso.card.title"), Icons.Folder);
            var isoBox = new ThemeBox(isoCard.Inner, Strings.T("usb.iso.card.title"), true);
            isoBox.Box.Text = _usbIsoPath ?? "";
            isoCard.Add(isoBox);

            var browseBtn = Ui.Button(Strings.T("usb.iso.btn.browse"), (s, e) => BrowseUsbIso());
            var getIsoBtn = Ui.Button(Strings.T("usb.iso.btn.get"), (s, e) =>
            {
                _usbGetIsoError = null;
                _usbGetIsoInfo = null;
                _usbBrowserOpenFailed = false;
                _usbState = UsbSubState.GetIso;
                Show(Screen.CreateUsb);
            });
            browseBtn.Enabled = !_usbInspecting;
            getIsoBtn.Enabled = !_usbInspecting;
            isoCard.Add(WrapActionRow(isoCard.Inner, Strings.T("usb.iso.card.title"), browseBtn, getIsoBtn));

            if (_usbInspecting)
            {
                isoCard.Row(Icons.Play, Theme.Teal, Strings.T("usb.iso.checking"));
            }
            else if (_usbInspectErrorCode != null)
            {
                isoCard.Row(Icons.Warning, Theme.Warn, FormatUsbRefusal(_usbInspectErrorCode), null, false);
            }
            else if (_usbIsoInfo != null)
            {
                int supCount = 0;
                int refCount = 0;
                for (int i = 0; i < _usbIsoInfo.Editions.Count; i++)
                {
                    if (_usbIsoInfo.Editions[i].CksSupported) supCount++;
                    else refCount++;
                }
                NagiUsbImageCopyMode mode;
                string copyRefusal;
                bool copyOk = NagiUsbPlanner.PlanImageCopy(_usbIsoInfo, out mode, out copyRefusal);
                if (supCount > 0 && copyOk && (!_usbIsoInfo.BootloaderTrustChecked || _usbIsoInfo.BootloaderTrustedByDb))
                {
                    string note = refCount > 0
                        ? Strings.T("usb.iso.skipped-home", refCount.ToString(CultureInfo.InvariantCulture))
                        : null;
                    isoCard.Row(Icons.Check, Theme.Good, Strings.T("usb.iso.ready",
                        supCount.ToString(CultureInfo.InvariantCulture),
                        FormatUsbCopyMode(mode)), note);
                }
                else
                {
                    string code = (_usbIsoInfo.BootloaderTrustChecked && !_usbIsoInfo.BootloaderTrustedByDb)
                        ? "iso-bootloader-untrusted"
                        : (supCount == 0 ? "iso-no-supported-edition" : "iso-image-invalid");
                    isoCard.Row(Icons.Warning, Theme.Warn, FormatUsbRefusal(code));
                }
            }
            else
            {
                isoCard.Row(Icons.Info, Theme.Dim, Strings.T("usb.iso.idle"));
            }

            // Card 2: Target USB Drive
            var driveCard = Card(Strings.T("usb.drive.card.title"), Icons.Download);
            if (_usbDisks == null || _usbDisks.Count == 0)
            {
                driveCard.Row(Icons.Warning, Theme.Warn, Strings.T("usb.drive.none"));
            }
            else
            {
                if (_usbSelectedDiskIndex < 0 || _usbSelectedDiskIndex >= _usbDisks.Count)
                    _usbSelectedDiskIndex = 0;
                for (int i = 0; i < _usbDisks.Count; i++)
                {
                    int diskIdx = i;
                    var radio = Ui.Radio(_usbDisks[i].FormatLabel(), driveCard.Inner);
                    radio.Checked = (i == _usbSelectedDiskIndex);
                    radio.Enabled = !_usbInspecting;
                    radio.CheckedChanged += (s, e) =>
                    {
                        if (_smoke || !radio.Checked || _usbSelectedDiskIndex == diskIdx) return;
                        _usbSelectedDiskIndex = diskIdx;
                        RecomputeUsbPlan();
                        ShowSoon(Screen.CreateUsb);
                    };
                    driveCard.Add(radio);
                }
            }

            var refreshBtn = Ui.Button(Strings.T("usb.drive.btn.refresh"), (s, e) =>
            {
                if (_smoke || _usbInspecting) return;
                ReloadUsbDisksInternal();
                Show(Screen.CreateUsb);
            });
            refreshBtn.Enabled = !_usbInspecting;
            driveCard.Add(WrapActionRow(driveCard.Inner, Strings.T("usb.drive.card.title"), refreshBtn));

            if (_usbPlan != null)
            {
                if (_usbPlan.Ok)
                {
                    double partGib = _usbPlan.Fat32PartitionBytes / (double)NagiUsbConstants.GiB;
                    driveCard.Row(Icons.Check, Theme.Good, Strings.T("usb.preflight.ready",
                        partGib.ToString("0.0", CultureInfo.InvariantCulture)));
                }
                else
                {
                    driveCard.Row(Icons.Warning, Theme.Warn, FormatUsbRefusal(_usbPlan.RefusalCode));
                }
            }
            else if (_usbDisks == null || _usbDisks.Count == 0)
            {
                driveCard.Row(Icons.Info, Theme.Dim, Strings.T("usb.drive.hint"));
            }
            else
            {
                var d = SelectedUsbDisk();
                var dVal = NagiUsbDiskPolicy.ValidateTarget(d, false);
                if (!dVal.Ok)
                    driveCard.Row(Icons.Warning, Theme.Warn, FormatUsbRefusal(dVal.RefusalCode));
                else
                    driveCard.Row(Icons.Info, Theme.Dim, Strings.T("usb.preflight.need-iso"));
            }

            var nextBtn = AddButton("usb.btn.continue", (s, e) =>
            {
                if (_usbPlan == null || !_usbPlan.Ok) return;
                _usbConfirmAck = false;
                _usbState = UsbSubState.Confirm;
                Show(Screen.CreateUsb);
            }, true, true);
            nextBtn.Enabled = !_usbInspecting && _usbPlan != null && _usbPlan.Ok;
            CancelButton = AddButton("ui.close", (s, e) => Close());
            if (_usbFromWelcome) AddButton("ui.back", (s, e) => { _flow = "install"; Show(Screen.Welcome); });
        }

        // ---- Sub-state 2: Compliant 3-Option Get Official Windows 11 ISO ------------------------------------------

        void BuildUsbGetIso()
        {
            Title(Strings.T("usb.getiso.title"));
            Status(Strings.T("usb.getiso.intro"), StatusLine.State.Info);

            // Option A: Open Microsoft's official download page in visible browser + watch Downloads folder
            var browserCard = Card(Strings.T("usb.getiso.browser.title"), Icons.Globe);
            browserCard.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.getiso.browser.step1"));
            browserCard.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.getiso.browser.step2"));
            browserCard.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.getiso.browser.step3"));

            var openMsBtn = Ui.Button(Strings.T("usb.getiso.browser.btn"), (s, e) => OpenMicrosoftDownloadPage(), false, true);
            browserCard.Add(WrapActionRow(browserCard.Inner, Strings.T("usb.getiso.browser.title"), openMsBtn));

            if (_usbBrowserOpenFailed)
            {
                browserCard.Row(Icons.Warning, Theme.Warn, Strings.T("usb.getiso.browser.open-failed"));
            }
            if (_usbWatcher != null && _usbWatcher.Active)
            {
                string watchText = _usbWatcher.HasInProgressDownload
                    ? Strings.T("usb.getiso.watch.in-progress")
                    : Strings.T("usb.getiso.watch.waiting");
                _usbWatchStatusRow = browserCard.Row(Icons.Play, Theme.Teal, watchText);
            }

            // Option B: Download directly from a user-copied Microsoft ISO link (with optional verification checksum)
            var linkCard = Card(Strings.T("usb.getiso.link.title"), Icons.Download);
            linkCard.Row(Icons.Info, Theme.Dim, Strings.T("usb.getiso.link.hint"));

            var urlBox = new ThemeBox(linkCard.Inner, Strings.T("usb.getiso.link.url-label"), false);
            urlBox.Box.Text = _usbLinkUrl ?? "";
            urlBox.Box.TextChanged += (s, e) => { _usbLinkUrl = urlBox.Box.Text.Trim(); };
            linkCard.Add(urlBox);

            linkCard.Row(Icons.Lock, Theme.Dim, Strings.T("usb.getiso.link.checksum-label"), null, false, Theme.Small);
            var sumBox = new ThemeBox(linkCard.Inner, Strings.T("usb.getiso.link.checksum-label"), false);
            sumBox.Box.Text = _usbChecksumInput ?? "";
            sumBox.Box.TextChanged += (s, e) => { _usbChecksumInput = sumBox.Box.Text.Trim(); };
            linkCard.Add(sumBox);

            if (!string.IsNullOrEmpty(_usbGetIsoError))
                linkCard.Row(Icons.Warning, Theme.Warn, _usbGetIsoError);
            else if (!string.IsNullOrEmpty(_usbGetIsoInfo))
                linkCard.Row(Icons.Info, Theme.Teal, _usbGetIsoInfo);

            var downloadBtn = Ui.Button(Strings.T("usb.getiso.link.btn"), (s, e) => StartIsoLinkDownload(), true, true);
            linkCard.Add(WrapActionRow(linkCard.Inner, Strings.T("usb.getiso.link.title"), downloadBtn));
            AcceptButton = downloadBtn;

            // Bottom bar: Option C shortcut (choose existing ISO) + Back
            AddButton("usb.iso.btn.browse", (s, e) => BrowseUsbIso(), false);
            CancelButton = AddButton("ui.back", (s, e) =>
            {
                StopUsbWatcher();
                _usbState = UsbSubState.Select;
                Show(Screen.CreateUsb);
            });
        }

        // ---- Sub-state 3: Resumable ISO Download Progress ---------------------------------------------------------

        void BuildUsbDownloading()
        {
            Title(Strings.T("usb.download.title"));
            Status(Strings.T("usb.download.body"), StatusLine.State.Busy);

            _progress = new ProgressStrip(_contentWidth);
            _progress.AccessibleName = Strings.T("usb.download.title");
            _content.Controls.Add(_progress);
            if (_usbDownloadStage == "downloading" && _usbDownloadTotal > 0L)
                _progress.SetDone((float)((double)_usbDownloadReceived / (double)_usbDownloadTotal));
            else
                _progress.SetDone(null);

            var card = Card(Strings.T("usb.download.status.title"), Icons.Download);
            card.Row(Icons.Folder, Theme.Teal, string.IsNullOrEmpty(_usbDownloadFileName) ? "Windows11.iso" : _usbDownloadFileName);
            _usbDownloadStatusRow = card.Row(Icons.Play, Theme.Text, FormatDownloadProgressText());

            var cancelBtn = AddButton("usb.download.cancel", (s, e) => CancelIsoDownload(), true);
            CancelButton = cancelBtn;
        }

        string FormatDownloadProgressText()
        {
            if (_usbDownloadStage == "verifying")
                return Strings.T("usb.download.verifying");
            if (_usbDownloadStage == "downloading" && _usbDownloadTotal > 0L)
            {
                double recvGb = _usbDownloadReceived / (1024.0 * 1024.0 * 1024.0);
                double totGb = _usbDownloadTotal / (1024.0 * 1024.0 * 1024.0);
                int pct = (int)Math.Round(Math.Min(100.0, (_usbDownloadReceived * 100.0) / _usbDownloadTotal));
                return Strings.T("usb.download.progress",
                    recvGb.ToString("0.00", CultureInfo.InvariantCulture),
                    totGb.ToString("0.00", CultureInfo.InvariantCulture),
                    pct.ToString(CultureInfo.InvariantCulture),
                    _usbDownloadMbps.ToString("0.0", CultureInfo.InvariantCulture));
            }
            return Strings.T("usb.download.connecting");
        }

        // ---- Sub-state 4: Explicit Two-Step Wipe Confirmation -----------------------------------------------------

        void BuildUsbConfirm()
        {
            var disk = SelectedUsbDisk();
            string driveLabel = disk != null ? disk.FormatLabel() : "";
            string isoLeaf = string.IsNullOrWhiteSpace(_usbIsoPath) ? "" : Path.GetFileName(_usbIsoPath);

            Title(Strings.T("usb.confirm.title"));
            Status(Strings.T("usb.confirm.warning"), StatusLine.State.Warn);

            var card = Card(Strings.T("usb.confirm.summary.title"), Icons.Warning);
            card.Row(Icons.Download, Theme.Warn, Strings.T("usb.confirm.drive", driveLabel), null, true);
            card.Row(Icons.Folder, Theme.Teal, Strings.T("usb.confirm.iso", isoLeaf));
            if (_usbPlan != null && _usbPlan.Ok)
            {
                double partGib = _usbPlan.Fat32PartitionBytes / (double)NagiUsbConstants.GiB;
                card.Row(Icons.Shield, Theme.Teal, Strings.T("usb.confirm.plan",
                    partGib.ToString("0.0", CultureInfo.InvariantCulture),
                    _usbPlan.SupportedEditions.Count.ToString(CultureInfo.InvariantCulture),
                    FormatUsbCopyMode(_usbPlan.ImageCopyMode)));
            }

            card.Row(Icons.Warning, Theme.Warn, Strings.T("anticheat.warning"));

            FlatButton goBtn = null;
            var ack = Ui.Check(Strings.T("usb.confirm.ack", driveLabel), card.Inner);
            ack.Checked = _usbConfirmAck;
            ack.CheckedChanged += (s, e) =>
            {
                _usbConfirmAck = ack.Checked;
                if (goBtn != null) goBtn.Enabled = _usbConfirmAck;
            };
            card.Add(ack);

            goBtn = AddButton("usb.confirm.go", (s, e) => StartUsbBuild(), true, true);
            goBtn.Enabled = _usbConfirmAck;
            CancelButton = AddButton("ui.back", (s, e) =>
            {
                _usbState = UsbSubState.Select;
                Show(Screen.CreateUsb);
            });
        }

        // ---- Sub-state 5: Live USB Creation Progress --------------------------------------------------------------

        void BuildUsbProgress()
        {
            Title(Strings.T("usb.progress.title"));
            Status(Strings.T("usb.progress.body"), StatusLine.State.Busy);

            _progress = new ProgressStrip(_contentWidth);
            _progress.AccessibleName = Strings.T("usb.progress.title");
            _content.Controls.Add(_progress);
            _progress.SetDone(_usbBuildPercent > 0 ? (float?)(_usbBuildPercent / 100f) : null);

            _elapsedRow = Line(Icons.Clock, Theme.Dim, Strings.T("working.elapsed", Elapsed()), Theme.Dim);

            var card = Card(Strings.T("usb.progress.steps.title"), Icons.Gear);
            _usbStepRows.Clear();
            int currentIdx = UsbStageIndex(_usbBuildStage);
            for (int i = 0; i < UsbBuildStepIds.Length; i++)
            {
                var row = card.Row(Icons.Ring, Theme.Dim, "");
                var mark = i < currentIdx ? StageMark.Done : i == currentIdx ? StageMark.Current : StageMark.Waiting;
                ApplyUsbStepLook(row, UsbBuildStepIds[i], mark);
                _usbStepRows.Add(row);
            }

            Line(Icons.Info, Theme.Dim, Strings.T("usb.progress.close-blocked"), Theme.Dim);
        }

        static int UsbStageIndex(string stageId)
        {
            for (int i = 0; i < UsbBuildStepIds.Length; i++)
                if (string.Equals(UsbBuildStepIds[i], stageId, StringComparison.OrdinalIgnoreCase)) return i;
            if (string.Equals(stageId, "done", StringComparison.OrdinalIgnoreCase)) return UsbBuildStepIds.Length;
            return 0;
        }

        static void ApplyUsbStepLook(IconRow row, string stepId, StageMark mark)
        {
            row.Head = Strings.T("usb.step." + stepId);
            row.Glyph = mark == StageMark.Done ? Icons.Check : mark == StageMark.Current ? Icons.Play : Icons.Ring;
            row.GlyphColor = mark == StageMark.Done ? Theme.Good : mark == StageMark.Current ? Theme.Teal : Theme.Dim;
            row.HeadColor = mark == StageMark.Waiting ? Theme.Dim : Theme.Text;
            row.Strong = mark == StageMark.Current;
            row.Done();
        }

        void UpdateUsbProgressInPlace(int percent, string stageId)
        {
            _usbBuildPercent = percent;
            _usbBuildStage = stageId;
            if (_progress != null && !_progress.IsDisposed)
                _progress.SetDone(percent > 0 ? (float?)(percent / 100f) : null);
            int cur = UsbStageIndex(stageId);
            for (int i = 0; i < _usbStepRows.Count && i < UsbBuildStepIds.Length; i++)
            {
                var row = _usbStepRows[i];
                if (row == null || row.IsDisposed) continue;
                var mark = i < cur ? StageMark.Done : i == cur ? StageMark.Current : StageMark.Waiting;
                ApplyUsbStepLook(row, UsbBuildStepIds[i], mark);
                row.Invalidate();
            }
        }

        // ---- Sub-state 6: Done (Success with 3-Step Boot Instructions or Failure) ---------------------------------

        void BuildUsbDone()
        {
            _centreContent = true;
            if (_usbBuildOk)
            {
                _resultMark = NewResultMark(Theme.Good, Icons.Check);
                _content.Controls.Add(_resultMark);
                Title(Strings.T("usb.done.title"));
                Para(Strings.T("usb.done.body"), Theme.Dim);

                var card = Card(Strings.T("usb.done.steps.title"), Icons.Flag);
                card.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.done.step1"));
                card.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.done.step2"));
                card.Row(Icons.Chevron, Theme.Teal, Strings.T("usb.done.step3"));

                var closeBtn = AddButton("ui.close", (s, e) => Close(), true);
                CancelButton = closeBtn;
                AddButton("usb.done.another", (s, e) =>
                {
                    _usbConfirmAck = false;
                    _usbState = UsbSubState.Select;
                    if (!_smoke) ReloadUsbDisksInternal();
                    Show(Screen.CreateUsb);
                });
            }
            else
            {
                _resultMark = NewResultMark(Theme.Accent, Icons.Cancel);
                _content.Controls.Add(_resultMark);
                Title(Strings.T("usb.failed.title"));
                Para(FormatUsbRefusal(_usbBuildRefusalCode), Theme.Dim);

                // The step that did not finish, and the log file a tester sends with the report. The window shows
                // no error text of its own: the log carries it, scrubbed of this PC's and the stick's identifiers.
                if (!string.IsNullOrEmpty(_usbBuildFailedStep) || !string.IsNullOrEmpty(_usbBuildLogPath))
                {
                    var failCard = Card(Strings.T("usb.failed.details.title"), Icons.Info);
                    if (!string.IsNullOrEmpty(_usbBuildFailedStep))
                        failCard.Row(Icons.Warning, Theme.Warn, Strings.T("usb.failed.step", FormatUsbStepName(_usbBuildFailedStep)));
                    if (!string.IsNullOrEmpty(_usbBuildLogPath))
                        failCard.Row(Icons.Folder, Theme.Teal, Strings.T("usb.failed.log", _usbBuildLogPath), null, false);
                }

                // Only a refusal about the stick itself sends the user to the USB connection.
                Status(NagiUsbHost.IsDiskRefusal(_usbBuildRefusalCode)
                    ? Strings.T("usb.failed.hint")
                    : Strings.T("usb.failed.hint.log"), StatusLine.State.Warn);

                AddButton("result.retry", (s, e) =>
                {
                    _usbState = UsbSubState.Select;
                    if (!_smoke) ReloadUsbDisksInternal();
                    Show(Screen.CreateUsb);
                }, true, true);
                CancelButton = AddButton("ui.close", (s, e) => Close());
            }
        }

        // ---- Live Actions & Background Tasks ----------------------------------------------------------------------

        NagiUsbDiskInfo SelectedUsbDisk()
        {
            if (_usbDisks == null || _usbSelectedDiskIndex < 0 || _usbSelectedDiskIndex >= _usbDisks.Count) return null;
            return _usbDisks[_usbSelectedDiskIndex];
        }

        void ReloadUsbDisksInternal()
        {
            var prev = SelectedUsbDisk();
            int prevNum = prev != null ? prev.DiskNumber : -1;
            _usbDisks = NagiUsbHost.ListRemovableUsbDrives();
            _usbSelectedDiskIndex = 0;
            for (int i = 0; i < _usbDisks.Count; i++)
            {
                if (_usbDisks[i].DiskNumber == prevNum) { _usbSelectedDiskIndex = i; break; }
            }
            RecomputeUsbPlan();
        }

        void RecomputeUsbPlan()
        {
            var disk = SelectedUsbDisk();
            if (disk == null || _usbIsoInfo == null)
            {
                _usbPlan = null;
                return;
            }
            var assets = EnsureUsbAssets();
            var payload = NagiUsbHost.LoadEfiPayloadFromDirectory(assets.EfiKitDir, PackageVersion(_ownPackage) ?? Program.VersionText);
            _usbPlan = NagiUsbPlanner.BuildPlan(disk, _usbIsoInfo, payload, false);
            if (_usbPlan.Ok && (string.IsNullOrEmpty(assets.WinPeExe) || !File.Exists(assets.WinPeExe)))
            {
                _usbPlan.Ok = false;
                _usbPlan.RefusalCode = "winpe-missing";
                _usbPlan.Refusal = "USB deployment helper is missing from this release package.";
            }
        }

        void BrowseUsbIso()
        {
            if (_smoke || _usbInspecting) return;
            using (var ofd = new OpenFileDialog
            {
                Title = Strings.T("usb.browse.title"),
                Filter = Strings.T("usb.browse.filter"),
                InitialDirectory = Directory.Exists(ResolveUsbDownloadsDir()) ? ResolveUsbDownloadsDir() : "",
                CheckFileExists = true
            })
            {
                if (ofd.ShowDialog(this) != DialogResult.OK) return;
                StopUsbWatcher();
                _usbState = UsbSubState.Select;
                SelectAndInspectIso(ofd.FileName);
            }
        }

        void SelectAndInspectIso(string isoPath)
        {
            _usbIsoPath = isoPath ?? "";
            _usbIsoInfo = null;
            _usbPlan = null;
            _usbInspectErrorCode = null;
            _usbInspecting = true;
            Show(Screen.CreateUsb);

            var assets = EnsureUsbAssets();
            string script = assets.BuilderScript;
            string efiKit = assets.EfiKitDir;
            Task.Run(() =>
            {
                string err;
                var info = NagiUsbHost.InspectIso(script, isoPath, efiKit, CancellationToken.None, out err);
                return new KeyValuePair<NagiUsbIsoInfo, string>(info, err);
            }).ContinueWith(t =>
            {
                if (IsDisposed || Disposing) return;
                _usbInspecting = false;
                if (t.Status == TaskStatus.RanToCompletion && t.Result.Key != null)
                {
                    _usbIsoInfo = t.Result.Key;
                    RecomputeUsbPlan();
                }
                else
                {
                    _usbInspectErrorCode = string.IsNullOrEmpty(script) ? "winpe-missing" : "iso-image-invalid";
                }
                Show(Screen.CreateUsb);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void OpenMicrosoftDownloadPage()
        {
            if (_smoke) return;
            bool opened = Native.OpenUri(NagiUsbIsoAcquire.MicrosoftDownloadPageUrl);
            _usbBrowserOpenFailed = !opened;
            StartUsbWatcher();
            Show(Screen.CreateUsb);
        }

        void StartUsbWatcher()
        {
            StopUsbWatcher();
            string dlDir = ResolveUsbDownloadsDir();
            _usbWatcher = new IsoDownloadsWatcher(dlDir);
            _usbWatcher.TakeBaseline();
            _usbWatchTimer = new System.Windows.Forms.Timer { Interval = 2000 };
            _usbWatchTimer.Tick += (s, e) => PollUsbWatcher();
            _usbWatchTimer.Start();
        }

        void StopUsbWatcher()
        {
            if (_usbWatchTimer != null)
            {
                _usbWatchTimer.Stop();
                _usbWatchTimer.Dispose();
                _usbWatchTimer = null;
            }
            if (_usbWatcher != null)
            {
                _usbWatcher.Stop();
                _usbWatcher = null;
            }
        }

        void PollUsbWatcher()
        {
            if (IsDisposed || _usbWatcher == null || !_usbWatcher.Active) return;
            string readyIso;
            if (_usbWatcher.Poll(out readyIso))
            {
                StopUsbWatcher();
                _usbState = UsbSubState.Select;
                SelectAndInspectIso(readyIso);
                return;
            }
            if (_usbWatchStatusRow != null && !_usbWatchStatusRow.IsDisposed)
            {
                string text = _usbWatcher.HasInProgressDownload
                    ? Strings.T("usb.getiso.watch.in-progress")
                    : Strings.T("usb.getiso.watch.waiting");
                if (_usbWatchStatusRow.Head != text)
                {
                    _usbWatchStatusRow.Head = text;
                    _usbWatchStatusRow.Done();
                    _usbWatchStatusRow.Invalidate();
                }
            }
        }

        void StartIsoLinkDownload()
        {
            if (_smoke || _usbDownloading) return;
            _usbGetIsoError = null;
            _usbGetIsoInfo = null;

            Uri validatedUri;
            string safeName;
            string refusalCode;
            if (!NagiUsbIsoAcquire.ValidateOfficialMicrosoftIsoUrl(_usbLinkUrl, DateTime.UtcNow, out validatedUri, out safeName, out refusalCode))
            {
                _usbGetIsoError = FormatUsbRefusal(refusalCode);
                Show(Screen.CreateUsb);
                return;
            }
            if (!string.IsNullOrWhiteSpace(_usbChecksumInput))
            {
                string hex64;
                if (!NagiUsbIsoAcquire.NormalizeSha256Input(_usbChecksumInput, out hex64))
                {
                    _usbGetIsoError = FormatUsbRefusal("checksum-invalid");
                    Show(Screen.CreateUsb);
                    return;
                }
            }

            StopUsbWatcher();
            _usbDownloading = true;
            _usbDownloadFileName = safeName;
            _usbDownloadStage = "connecting";
            _usbDownloadReceived = 0L;
            _usbDownloadTotal = 0L;
            _usbDownloadMbps = 0.0;
            _usbDownloadCts = new CancellationTokenSource();
            var ct = _usbDownloadCts.Token;
            string urlCopy = _usbLinkUrl;
            string sumCopy = _usbChecksumInput;
            string destDir = ResolveUsbDownloadsDir();

            _usbState = UsbSubState.Downloading;
            Show(Screen.CreateUsb);

            Task.Run(() =>
            {
                var dl = new ResumableIsoDownloader();
                return dl.Download(urlCopy, destDir, sumCopy, p =>
                {
                    if (IsDisposed || Disposing) return;
                    try
                    {
                        BeginInvoke(new Action(() =>
                        {
                            if (IsDisposed || Current != Screen.CreateUsb || _usbState != UsbSubState.Downloading) return;
                            _usbDownloadStage = p.Stage ?? "downloading";
                            _usbDownloadReceived = p.BytesReceived;
                            _usbDownloadTotal = p.TotalBytes;
                            _usbDownloadMbps = p.MegabytesPerSecond;
                            if (_progress != null && !_progress.IsDisposed)
                                _progress.SetDone(_usbDownloadStage == "downloading" && _usbDownloadTotal > 0L
                                    ? (float?)((double)_usbDownloadReceived / (double)_usbDownloadTotal)
                                    : null);
                            if (_usbDownloadStatusRow != null && !_usbDownloadStatusRow.IsDisposed)
                            {
                                _usbDownloadStatusRow.Head = FormatDownloadProgressText();
                                _usbDownloadStatusRow.Done();
                                _usbDownloadStatusRow.Invalidate();
                            }
                        }));
                    }
                    catch (InvalidOperationException) { }
                }, ct);
            }).ContinueWith(t =>
            {
                if (IsDisposed || Disposing) return;
                _usbDownloading = false;
                if (_usbDownloadCts != null) { _usbDownloadCts.Dispose(); _usbDownloadCts = null; }
                var res = t.Status == TaskStatus.RanToCompletion ? t.Result : new IsoDownloadResult { Ok = false, RefusalCode = "network-error" };
                if (res.Ok && !string.IsNullOrEmpty(res.FinalPath))
                {
                    _usbState = UsbSubState.Select;
                    SelectAndInspectIso(res.FinalPath);
                }
                else if (res.Cancelled)
                {
                    _usbGetIsoError = null;
                    _usbGetIsoInfo = Strings.T("usb.download.cancelled");
                    _usbState = UsbSubState.GetIso;
                    Show(Screen.CreateUsb);
                }
                else
                {
                    _usbGetIsoInfo = null;
                    _usbGetIsoError = FormatUsbRefusal(res.RefusalCode);
                    _usbState = UsbSubState.GetIso;
                    Show(Screen.CreateUsb);
                }
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void CancelIsoDownload()
        {
            if (_smoke) return;
            if (_usbDownloadCts != null)
            {
                try { _usbDownloadCts.Cancel(); } catch (Exception) { }
            }
        }

        void StartUsbBuild()
        {
            if (_smoke || _usbBuilding || !_usbConfirmAck || _usbPlan == null || !_usbPlan.Ok) return;
            var disk = SelectedUsbDisk();
            if (disk == null) return;

            var assets = EnsureUsbAssets();
            var req = new NagiUsbBuildRequest
            {
                BuilderScript = assets.BuilderScript,
                IsoPath = _usbIsoPath,
                DiskNumber = disk.DiskNumber,
                Version = PackageVersion(_ownPackage) ?? Program.VersionText,
                EfiKitDir = assets.EfiKitDir,
                PackageDir = assets.PackageDir,
                WinPeExe = assets.WinPeExe,
                ExpectedUniqueId = disk.UniqueId,
                ExpectedSerial = disk.SerialNumber,
                ExpectedSizeBytes = disk.SizeBytes,
                ExpectedFriendlyName = disk.FriendlyName,
                AllowLargeUsb = false,
                DryRun = false,
                ConfirmErase = true
            };

            _usbBuilding = true;
            _usbBuildOk = false;
            _usbBuildRefusalCode = null;
            _usbBuildFailedStep = null;
            _usbBuildLogPath = null;
            _usbBuildStage = "verify";
            _usbBuildPercent = 5;
            _runStarted = DateTime.UtcNow;
            _usbBuildCts = new CancellationTokenSource();
            var ct = _usbBuildCts.Token;

            _usbState = UsbSubState.Progress;
            Show(Screen.CreateUsb);

            Task.Run(() => NagiUsbHost.RunBuild(req, ev =>
            {
                if (IsDisposed || Disposing) return;
                try
                {
                    BeginInvoke(new Action(() =>
                    {
                        if (IsDisposed || Current != Screen.CreateUsb || _usbState != UsbSubState.Progress) return;
                        UpdateUsbProgressInPlace(ev.Percent, ev.StageId);
                    }));
                }
                catch (InvalidOperationException) { }
            }, ct)).ContinueWith(t =>
            {
                if (IsDisposed || Disposing) return;
                _usbBuilding = false;
                if (_usbBuildCts != null) { _usbBuildCts.Dispose(); _usbBuildCts = null; }
                var res = t.Status == TaskStatus.RanToCompletion ? t.Result : new NagiUsbBuildResult { Ok = false, RefusalCode = "unknown" };
                _usbBuildOk = res.Ok;
                _usbBuildRefusalCode = res.RefusalCode;
                _usbBuildFailedStep = res.FailedStep;
                _usbBuildLogPath = res.LogPath ?? NagiUsbHost.ResolveBuildLogPath();
                _usbConfirmAck = false;
                _usbState = UsbSubState.Done;
                Show(Screen.CreateUsb);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        // ---- Plain-language Localized Formatting (G-NOINT compliant) ----------------------------------------------

        public static string FormatUsbCopyMode(NagiUsbImageCopyMode mode)
        {
            switch (mode)
            {
                case NagiUsbImageCopyMode.DirectCopy: return Strings.T("usb.copy.direct");
                case NagiUsbImageCopyMode.SplitWim: return Strings.T("usb.copy.split-wim");
                case NagiUsbImageCopyMode.ExportAndSplitEsd: return Strings.T("usb.copy.split-esd");
                case NagiUsbImageCopyMode.CopySplitSwm: return Strings.T("usb.copy.pre-split");
                default: return Strings.T("usb.copy.unknown");
            }
        }

        // The plain-word name of a build step, taken from the step list the progress screen shows.
        public static string FormatUsbStepName(string stepId)
        {
            if (!string.IsNullOrWhiteSpace(stepId))
            {
                string key = "usb.step." + stepId.Trim().ToLowerInvariant();
                if (Strings.Has(key)) return Strings.T(key);
            }
            return Strings.T("usb.step.unknown");
        }

        public static string FormatUsbRefusal(string refusalCode)
        {
            if (!string.IsNullOrWhiteSpace(refusalCode))
            {
                string key = "usb.refuse." + refusalCode.Trim().ToLowerInvariant();
                if (Strings.Has(key)) return Strings.T(key);
            }
            return Strings.T("usb.refuse.unknown");
        }

        // ---- Smoke-Render Fixture Loader --------------------------------------------------------------------------

        void LoadUsbFixture(Fixture f)
        {
            _usbFromWelcome = true;
            _usbState = f.UsbState;
            _usbInspecting = false;
            _usbDownloading = f.UsbState == UsbSubState.Downloading;
            _usbBuilding = f.UsbState == UsbSubState.Progress;
            _usbBuildOk = f.UsbBuildOk;
            // A failure of a write step, so the render covers the step row, the log row and the hint that no
            // longer sends the user to the USB cable.
            _usbBuildRefusalCode = f.UsbBuildOk ? null : "step-copy-iso";
            _usbBuildFailedStep = f.UsbBuildOk ? null : "copy-iso";
            _usbBuildLogPath = f.UsbBuildOk ? null : NagiUsbHost.ResolveBuildLogPath();
            _usbConfirmAck = f.UsbState == UsbSubState.Confirm;
            _usbBrowserOpenFailed = false;
            _usbInspectErrorCode = null;
            _usbGetIsoError = null;
            _usbGetIsoInfo = null;

            var sampleDisk = new NagiUsbDiskInfo
            {
                DiskNumber = 2,
                FriendlyName = "SanDisk Extreme",
                BusType = "USB",
                SizeBytes = 64UL * NagiUsbConstants.GiB,
                UniqueId = "FIXTURE-USB-2",
                SerialNumber = "FIXTURE-SN-2",
                PartitionStyle = "MBR"
            };
            _usbDisks = new List<NagiUsbDiskInfo> { sampleDisk };
            _usbSelectedDiskIndex = 0;

            _usbIsoPath = @"C:\Users\Public\Downloads\Win11_24H2_English_x64.iso";
            _usbIsoInfo = new NagiUsbIsoInfo
            {
                IsoPath = _usbIsoPath,
                InstallImageKind = NagiUsbImageKind.Wim,
                InstallImageBytes = 5UL * NagiUsbConstants.GiB,
                BootloaderTrustChecked = true,
                BootloaderTrustedByDb = true
            };
            _usbIsoInfo.Editions.Add(new NagiUsbEditionInfo
            {
                Index = 1, Name = "Windows 11 Home", Version = "10.0.26100.1742", BuildNumber = 26100, CksSupported = false
            });
            _usbIsoInfo.Editions.Add(new NagiUsbEditionInfo
            {
                Index = 2, Name = "Windows 11 Pro", Version = "10.0.26100.1742", BuildNumber = 26100, CksSupported = true
            });

            _usbPlan = new NagiUsbBuildPlan
            {
                Ok = true,
                Disk = sampleDisk,
                Fat32PartitionBytes = 32UL * NagiUsbConstants.GiB,
                ImageCopyMode = NagiUsbImageCopyMode.SplitWim
            };
            _usbPlan.SupportedEditions.Add(_usbIsoInfo.Editions[1]);
            _usbPlan.RefusedEditions.Add(_usbIsoInfo.Editions[0]);

            _usbLinkUrl = "";
            _usbChecksumInput = "";
            _usbDownloadFileName = "Win11_24H2_English_x64.iso";
            _usbDownloadStage = "downloading";
            _usbDownloadTotal = 5500000000L;
            _usbDownloadReceived = 2310000000L;
            _usbDownloadMbps = 42.5;
            _usbBuildStage = "copy-iso";
            _usbBuildPercent = 45;
        }
    }
}
