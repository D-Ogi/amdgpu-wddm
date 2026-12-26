// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// "Create bug report": collect everything in memory, redact it, show the tester the file list, then write one zip to
// the Desktop. Sources: the KMD's log ring and software snapshots (no Level Two escape), the installed files with
// versions and SHA-256, the driver's registry settings, dxdiag /t, System events of the last 24 hours from the display
// stack, every application crash and hang record of the same 24 hours, and the D3D12 and Vulkan capability tools when
// they are present. No network.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.Eventing.Reader;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed class ReportEntry
    {
        public string Name, Description;
        public byte[] Data;
    }

    public sealed class BugReport
    {
        public readonly List<ReportEntry> Entries = new List<ReportEntry>();
        readonly Redactor _redact;

        public BugReport(Redactor redact) { _redact = redact; }

        public void AddStartupDiagnostics(string text)
        {
            string clean = StartupDiagnosticData.Fit(_redact.Apply(text), StartupDiagnosticData.Limit);
            Entries.Add(new ReportEntry { Name = "startup-diagnostics.txt", Description = "Automatic start and stop diagnostics", Data = Encoding.UTF8.GetBytes(clean) });
        }

        void Add(string name, string description, string text)
        {
            Entries.Add(new ReportEntry { Name = name, Description = description, Data = Encoding.UTF8.GetBytes(_redact.Apply(text)) });
        }

        public static string DefaultPath(DateTime now)
        {
            var desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
            return Path.Combine(desktop, "amdgpu-wddm-report-" + now.ToString("yyyyMMdd-HHmmss") + ".zip");
        }

        public void Collect(bool dxdiag, bool caps, bool events, Action<string> progress, bool startup = true)
        {
            if (startup) AddStartupDiagnostics(StartupDiagnostics.Collect());
            progress("Reading the driver state");
            Add("driver-state.txt", "Driver snapshots: clocks, temperature, DPM, desktop composition, start health", DriverState());
            Add("recovery-states.txt", "The Recovery states, with the DWM replacements seen in this session (BD-060)", RecoveryStates());
            progress("Reading the driver log");
            Add("driver-log.txt", "The kernel driver's log ring", DriverLog());
            progress("Reading installed files");
            var inventory = Inventory.Read(true);
            Add("installed-files.txt", "Driver files with versions and SHA-256", Inventory.Report(inventory));
            Add("manifest-check.txt", "Installed files against the release manifest (SHA-256)", Manifest(inventory));
            Add("settings.txt", "Driver settings in the registry, D3D12 application profiles and the graphics settings for games", Settings());
            progress("Reading the release logs");
            AddReleaseLogs();
            progress("Reading the game logs");
            AddGameLogs();
            // BD-174: what this application recorded when a background step failed, and what any thread recorded
            // before a process-fatal exception ended it. A report made after the window vanished carries it.
            Add("control-crash.log", "Background failures and process-fatal exceptions of this application (BD-174)",
                Tail(Crash.LogPath()) ?? "No crash.log: this application has recorded no background failure for this account.");
            Add("system.txt", "Windows version, test signing, this application's version", SystemInfo());
            if (events)
            {
                progress("Reading the event logs");
                Add("events.txt", "System events of the last 24 hours from the display drivers, and every application crash and hang record of the same 24 hours", Events(TimeSpan.FromHours(24)));
            }
            if (dxdiag) { progress("Running dxdiag (up to 2 minutes)"); Add("dxdiag.txt", "DirectX diagnostic report (dxdiag /t)", DxDiag()); }
            if (caps)
            {
                progress("Running the capability checks");
                Add("d3d12-caps.json", "D3D12 and DXGI capabilities (amdgpu_wddm_d3d12caps)", D3d12Caps());
                Add("vulkan-summary.txt", "Vulkan devices (vulkaninfo --summary)", VulkanSummary());
            }
            progress("Ready");
        }

        public void Write(string path)
        {
            var temp = path + ".partial";
            using (var file = new FileStream(temp, FileMode.Create, FileAccess.Write))
            using (var zip = new ZipArchive(file, ZipArchiveMode.Create))
                foreach (var e in Entries)
                    using (var s = zip.CreateEntry(e.Name, CompressionLevel.Optimal).Open())
                        s.Write(e.Data, 0, e.Data.Length);
            if (File.Exists(path)) File.Delete(path);
            File.Move(temp, path);
        }

        // ---- sources -------------------------------------------------------------------------------------------

        public static string DriverState()
        {
            var w = new StringBuilder();
            var dpm = Kmd.Dpm();
            if (dpm.Value == null) w.AppendLine("dpm: " + dpm.Error + " (0x" + ((uint)dpm.Status).ToString("X8") + ")");
            else
            {
                var d = dpm.Value;
                w.AppendLine("kmd version: " + KmdReply.VersionText(d.Version) + " (0x" + d.Version.ToString("X8") + ")");
                w.AppendLine(string.Format("dpm: flags 0x{0:X} mode {1} requested {2} reason {3} throttle {4} max {5} cap {6} target {7} want {8} current {9} MHz {10} mV observed {11} MHz vid {12} temperature_mc {13} busy {14}/{15} permille thermal_events {16} errors {17} uptime_ms {18} generation {19}",
                    d.Flags, d.Mode, d.Requested, d.Reason, d.Throttle, d.MaxMHz, d.CapMHz, d.TargetMHz, d.WantMHz, d.CurrentMHz, d.CurrentMv,
                    d.ObservedMHz, d.ObservedVid, d.TemperatureMc, d.BusyPermille, d.BusyAvgPermille, d.ThermalEvents, d.Errors, d.UptimeMs, d.Generation));
                // The SMU metrics table (RUN_DPM ABI 3, KMD 0.7.215); an older driver answers ABI 1 and has none.
                if (d.AbiVersion != 3) w.AppendLine("smu metrics: n/a (RUN_DPM ABI " + d.AbiVersion + ")");
                else w.AppendLine(string.Format("smu metrics: state {0} age_ms {1} fresh {2} socket_mw {3} socket_avg_mw {4} gfx_mw {5} soc_mw {6} gfx_mv {7} soc_mv {8}",
                    d.MetricsState, d.MetricsAgeMs, d.Has(DpmState.FlagPower) ? 1 : 0, d.SocketPowerMw, d.SocketPowerAvgMw, d.GfxPowerMw, d.SocPowerMw, d.GfxMv, d.SocMv));
            }
            var hwmon = Kmd.Hwmon();
            if (hwmon.Value == null) w.AppendLine("fan: " + hwmon.Error + " (0x" + ((uint)hwmon.Status).ToString("X8") + ")");
            else
            {
                var f = hwmon.Value;
                w.AppendLine(string.Format("fan: flags 0x{0:X} reason {1} base 0x{2:X4} customer 0x{3:X4} ec 0x{4:X4} build 0x{5:X6} "
                    + "fans 0x{6:X2} duties 0x{7:X2} mode 0x{8:X2} engine 0x{18:X2} rpm_valid 0x{19:X2} duty_valid 0x{20:X2} "
                    + "rpm [{9}] duty_permille [{10}] temperature_mc [{11}] sources [{12}] "
                    + "age_ms {13} samples {14} errors {15} retries {16} refusals {21} generation {17}",
                    f.Flags, f.Reason, f.BasePort, f.CustomerId, f.EcVersion, f.EcBuild, f.FanPresentMask, f.DutyPresentMask,
                    f.ModeMask, string.Join(" ", f.Rpm), string.Join(" ", f.DutyPermille), string.Join(" ", f.TemperatureMc),
                    string.Join(" ", f.TemperatureSource.Select(x => "0x" + x.ToString("X2"))),
                    f.AgeMs, f.Samples, f.Errors, f.Retries, f.Generation, f.Engine, f.RpmValidMask, f.DutyValidMask,
                    f.Refusals));
            }
            // The fan control: who ran the fan when the report was made, and why the driver last gave it back.
            var fanCtl = Kmd.Fan();
            w.AppendLine(fanCtl.Value == null ? "fan control: " + fanCtl.Error + " (0x" + ((uint)fanCtl.Status).ToString("X8") + ")"
                : FanCurves.ReportLine(fanCtl.Value));
            var health = Kmd.StartHealth();
            w.AppendLine(health.Value == null ? "start health: " + health.Error :
                string.Format("start health: flags 0x{0:X} generation {1} completed {2} ready_age_ms {3}", health.Value.Flags, health.Value.Generation, health.Value.Completed, health.Value.ReadyAgeMs));
            var interop = Kmd.Interop();
            w.AppendLine(interop.Value == null ? "interop: " + interop.Error :
                string.Format("interop: flags 0x{0:X} requested {1} effective {2} reason {3} closed_reason {4} users {5} ({6})", interop.Value.Flags, interop.Value.Requested,
                    interop.Value.Effective, interop.Value.Reason, interop.Value.ClosedReason, interop.Value.Users, KmdReply.CompositionText(interop.Value)));
            // The tuning surfaces: what the operator set, what is on trial and what the chip answered. A support
            // report of a machine that hangs under load has to say whether a curve or a processor setting was in
            // force, so these lines come before any guessing (docs/design/tuner.md).
            var curve = Kmd.Curve();
            var cpu = Kmd.Cpu();
            if (curve.Value == null) w.AppendLine("voltage curve: " + curve.Error);
            if (cpu.Value == null) w.AppendLine("processor tuning: " + cpu.Error);
            foreach (var line in MainForm.TuningReport(curve.Value, cpu.Value)) w.AppendLine(line);
            var vram = Kmd.VideoMemory();
            w.AppendLine(vram.Value == null ? "video memory: " + vram.Error :
                string.Format("video memory: segments {0} local resident {1} committed {2} limit {3} aperture resident {4} limit {5} dedicated {6}", vram.Value.Segments,
                    vram.Value.LocalResident, vram.Value.LocalCommitted, vram.Value.LocalLimit, vram.Value.ApertureResident, vram.Value.ApertureLimit, vram.Value.Dedicated));
            return w.ToString();
        }

        public static string DriverLog()
        {
            var w = new StringBuilder();
            uint from = 0;
            int pages = 0, lines = 0;
            while (pages++ < 64)        // the ring is 1024 lines, 64 a page: 16 pages, the rest is a live stream
            {
                var page = Kmd.LogPage(from);
                if (page.Value == null)
                {
                    w.AppendLine("log read stopped: " + page.Error + " (0x" + ((uint)page.Status).ToString("X8") + ")");
                    // The log ring names physical addresses, so the driver gives it to administrators only
                    // (driver/kmd/display.c LogEscape). Say what to do instead of leaving a bare status (BD-168).
                    if ((uint)page.Status == 0xC0000022u) w.AppendLine("# the driver log needs administrator rights: start this application with Run as administrator and create the report again");
                    break;
                }
                if (pages == 1) w.AppendLine(string.Format("# {0} lines since the driver loaded, {1} lost to the wrap, {2} dropped above DISPATCH_LEVEL", page.Value.Total, page.Value.Lost, page.Value.Above));
                foreach (var l in page.Value.Lines) { w.AppendLine(string.Format("{0,6} {1,6}.{2:000} {3}", l.Sequence, l.Milliseconds / 1000, l.Milliseconds % 1000, l.Text)); lines++; }
                if (page.Value.Returned == 0 || page.Value.Next <= from) break;
                from = page.Value.Next;
            }
            w.AppendLine("# " + lines + " lines read");
            return w.ToString();
        }

        static string Manifest(InventoryState inventory)
        {
            if (inventory.ReleaseDir.Length == 0) return "The release installer did not install this driver (no HKLM\\SOFTWARE\\amdgpu-wddm\\Release InstallDir).";
            var path = Path.Combine(inventory.ReleaseDir, "manifest.json");
            if (!File.Exists(path)) return "No manifest: " + path;
            try
            {
                return ManifestCheck.Report(ManifestCheck.Parse(File.ReadAllText(path)), inventory.ReleaseDir, inventory.KmdImage,
                    Environment.ExpandEnvironmentVariables, File.Exists, Inventory.Sha256, StoreCertificates);
            }
            catch (Exception e) { return "The manifest cannot be read: " + e.Message; }
        }

        // (thumbprint, SHA-256 of the DER bytes) of every certificate in a LocalMachine store, opened read-only.
        static IEnumerable<KeyValuePair<string, string>> StoreCertificates(string name)
        {
            var list = new List<KeyValuePair<string, string>>();
            var store = new System.Security.Cryptography.X509Certificates.X509Store(name, System.Security.Cryptography.X509Certificates.StoreLocation.LocalMachine);
            try
            {
                store.Open(System.Security.Cryptography.X509Certificates.OpenFlags.ReadOnly | System.Security.Cryptography.X509Certificates.OpenFlags.OpenExistingOnly);
                using (var sha = System.Security.Cryptography.SHA256.Create())
                    foreach (var c in store.Certificates)
                        list.Add(new KeyValuePair<string, string>(c.Thumbprint, BitConverter.ToString(sha.ComputeHash(c.RawData)).Replace("-", "")));
            }
            finally { store.Close(); }
            return list;
        }

        public const int LogBytesLimit = 2 << 20;

        // The tail of a text file, at most limit bytes (LogBytesLimit by default); null when the file is absent or
        // unreadable.
        static string Tail(string path, long limit = LogBytesLimit)
        {
            try
            {
                using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    long skip = Math.Max(0, f.Length - limit);
                    f.Seek(skip, SeekOrigin.Begin);
                    using (var r = new StreamReader(f, Encoding.UTF8, true))
                        return (skip > 0 ? "[... first " + skip + " bytes left out ...]\n" : "") + r.ReadToEnd();
                }
            }
            catch (Exception) { return null; }
        }

        // The release's own records under %ProgramData%\amdgpu-wddm: the start-confirm task's log, the installer's
        // state and its three newest install logs and verify results.
        void AddReleaseLogs()
        {
            var root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "amdgpu-wddm");
            var confirm = Tail(Path.Combine(root, "start-confirm.log"));
            Add("release/start-confirm.log", "The start confirmation task's log", confirm ?? "No start-confirm.log in " + root);
            var installer = Path.Combine(root, "installer");
            var state = Tail(Path.Combine(installer, "state.json"));
            if (state != null) Add("release/installer-state.json", "The installer's state", state);
            foreach (var pattern in new[] { new[] { installer, "install-*.log" }, new[] { Path.Combine(installer, "verify"), "verify-*.json" } })
            {
                if (!Directory.Exists(pattern[0])) continue;
                foreach (var file in new DirectoryInfo(pattern[0]).GetFiles(pattern[1]).OrderByDescending(f => f.LastWriteTimeUtc).Take(3))
                {
                    var text = Tail(file.FullName);
                    if (text != null) Add("release/" + file.Name, "Installer record " + file.Name, text);
                }
            }
        }

        // The game logs of the timed switch (GameLog.cs): the newest GameLog.ReportFileCount files, at most
        // GameLog.ReportBytesLimit in total, newest first, each one redacted like every other entry. A whole log
        // and not its tail: a cut log reads as a game that stopped where the cut is. A report of a machine that
        // never recorded carries the note instead, so the reader knows the switch exists.
        void AddGameLogs()
        {
            var folder = RecoveryProbe.GameLogFolder;
            var files = RecoveryProbe.GameLogFiles();
            var taken = GameLog.PlanReport(files, GameLog.ReportFileCount, GameLog.ReportBytesLimit);
            var note = new StringBuilder();
            note.AppendLine("The driver's game logs come from the control application's \"Record game logs\" switch (HKLM\\" +
                GameLog.RegistryPath + " " + GameLog.ValueName + "), which records for a few minutes at a time. They are written to");
            note.AppendLine(folder + ".");
            note.AppendLine();
            note.AppendLine(files.Count + " file(s) there, " + files.Sum(f => f.Bytes) + " bytes in total; this report carries the newest " +
                taken.Count + " of them (at most " + GameLog.ReportFileCount + " files and " + (GameLog.ReportBytesLimit >> 20) + " MiB).");
            foreach (var f in files.OrderByDescending(f => f.WrittenUtc))
                note.AppendLine((taken.Any(t => t.Name == f.Name) ? "  in this report: " : "  left out:       ") + f.Name + "  " +
                    f.Bytes + " bytes  " + f.WrittenUtc.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture));
            Add("game-logs/README.txt", "What the game logs are, and which of them this report carries", note.ToString());
            foreach (var f in taken)
            {
                var text = Tail(Path.Combine(folder, f.Name), GameLog.ReportBytesLimit);
                if (text != null) Add("game-logs/" + f.Name, "A game's driver log, recorded by the \"Record game logs\" switch", text);
            }
        }

        static string Settings()
        {
            var w = new StringBuilder();
            // The hang record is a SUBKEY of Parameters (driver/kmd/guard.c GuardRecordHangRecovery), so reading
            // the values of Parameters alone never showed it. A field report of a DWM crash needs it: it says
            // whether the driver attempted a stage-1 hang recovery in this boot, and when (BD-168). How its
            // values are printed is src/HangRecord.cs, which the unit tests compile.
            foreach (var key in new[] { DpmSettings.RegistryPath, DpmSettings.RegistryPath + "\\" + HangRecord.SubKey })
            {
                w.AppendLine("[HKLM\\" + key + "]");
                try
                {
                    var values = SettingsStore.ReadAll(key);
                    foreach (var kv in values.OrderBy(k => k.Key)) w.AppendLine(kv.Key + " = " + HangRecord.Value(kv.Key, kv.Value));
                    // An absent key reads as no values, and that is the answer to "did the driver ever
                    // attempt a hang recovery here": say it, so the empty heading is not read as a failure.
                    if (values.Count == 0) w.AppendLine("# no values: the key does not exist");
                }
                catch (Exception e) { w.AppendLine("unreadable: " + e.Message); }
            }
            w.AppendLine("[HKLM\\" + Profiles.RegistryPath + "]");
            IDictionary<string, string> profiles = null;
            try { profiles = SettingsStore.ReadProfiles(); foreach (var kv in profiles) w.AppendLine(kv.Key + " Experiment = " + kv.Value); }
            catch (Exception e) { w.AppendLine("unreadable: " + e.Message); }
            // The graphics and Vulkan settings for games: every stored value as it is, then the value in force for all
            // games and for each game with its own key, and where it comes from (GraphicsSettings.Report).
            w.AppendLine();
            try { w.Append(GraphicsSettings.Report(SettingsStore.ReadGfxKeys(), profiles)); }
            catch (Exception e) { w.AppendLine("graphics settings unreadable: " + e.Message); }
            w.AppendLine();
            w.AppendLine(AudioInterrupt());
            return w.ToString();
        }

        // The one setting of a device that is not ours: MSISupported of the GPU's HD Audio function (BD-092). The
        // installer writes 1 there, because on a line interrupt the DisplayPort audio of this board plays at a third
        // of its rate. "absent" is the inbox state, which is what a computer looks like before the install.
        const string AudioEnum = "SYSTEM\\CurrentControlSet\\Enum";
        static string AudioInterrupt()
        {
            var w = new StringBuilder();
            var prefixes = DriverFamilies.ReleaseAudioPrefixes;
            string label = prefixes.Count > 0 ? string.Join(", ", prefixes) : "(none declared)";
            w.AppendLine("HD Audio function of the GPU (" + label + "*), MSISupported:");
            try
            {
                var found = 0;
                if (prefixes.Count > 0)
                    using (var root = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(AudioEnum + "\\PCI"))
                        if (root != null)
                            foreach (var device in root.GetSubKeyNames())
                            {
                                if (!DriverFamilies.MatchesAudioSubKey(device)) continue;
                                using (var instances = root.OpenSubKey(device))
                                    if (instances != null)
                                        foreach (var instance in instances.GetSubKeyNames())
                                        {
                                            found++;
                                            var path = AudioEnum + "\\PCI\\" + device + "\\" + instance
                                                     + "\\Device Parameters\\Interrupt Management\\MessageSignaledInterruptProperties";
                                            var value = SettingsStore.ReadDword(path, "MSISupported");
                                            w.AppendLine("PCI\\" + device + "\\" + instance + " = "
                                                         + (value.HasValue ? value.Value.ToString() : "absent"));
                                        }
                            }
                if (found == 0) w.AppendLine("no such function on this computer");
            }
            catch (Exception e) { w.AppendLine("unreadable: " + e.Message); }
            return w.ToString();
        }

        static string RecoveryStates()
        {
            try { return RecoveryProbe.StatusText(RecoveryProbe.Read("report")); }
            catch (Exception e) { return "The states cannot be read: " + e.Message; }
        }

        static string SystemInfo()
        {
            var w = new StringBuilder();
            w.AppendLine("os: " + Environment.OSVersion.VersionString + (Environment.Is64BitOperatingSystem ? " x64" : ""));
            try
            {
                using (var k = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion"))
                    if (k != null) w.AppendLine("build: " + k.GetValue("CurrentBuild") + "." + k.GetValue("UBR") + " " + k.GetValue("DisplayVersion"));
            }
            catch (Exception) { }
            var ts = Kmd.TestSigning();
            w.AppendLine("test signing: " + (ts == null ? "unknown" : ts.Value ? "on" : "off"));
            w.AppendLine("control application: " + Program.VersionText);
            w.AppendLine("report time (UTC): " + DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ"));
            return w.ToString();
        }

        public static readonly string[] SystemProviders =
        {
            "bc250kmd", "Display", "Microsoft-Windows-DxgKrnl", "Microsoft-Windows-Dwm-Core",
            "Microsoft-Windows-WER-SystemErrorReporting", "Microsoft-Windows-Kernel-Power", "Microsoft-Windows-Kernel-PnP",
            // An undervolt that is one step too deep shows up here, as a corrected or uncorrected machine check, and
            // nowhere else: the driver never sees it.
            "Microsoft-Windows-WHEA-Logger",
        };

        // System: the providers above. Application: every crash and hang record (Application Error, Application
        // Hang, Windows Error Reporting) of the window, whatever module it names. A game that crashes in its own code
        // after a driver call names no module of the display stack, and the keyword filter that stood here dropped
        // exactly those records (field report, 2026-10-13: the zip had none of the crashes it was sent for). The
        // profile path and user name inside the records go through the report's Redactor like every other entry.
        public static string Events(TimeSpan window)
        {
            var w = new StringBuilder();
            long ms = (long)window.TotalMilliseconds;
            string providers = string.Join(" or ", SystemProviders.Select(p => "@Name='" + p + "'"));
            Query(w, "System", "*[System[Provider[" + providers + "] and TimeCreated[timediff(@SystemTime) <= " + ms + "]]]", 2000);
            Query(w, "Application", "*[System[Provider[@Name='Application Error' or @Name='Application Hang' or @Name='Windows Error Reporting'] and TimeCreated[timediff(@SystemTime) <= " + ms + "]]]", 500);
            return w.ToString();
        }

        // Newest first and at most limit records, so a crash loop cannot make the report unbounded.
        static void Query(StringBuilder w, string log, string xpath, int limit)
        {
            w.AppendLine("==== " + log);
            int n = 0;
            try
            {
                using (var reader = new EventLogReader(new EventLogQuery(log, PathType.LogName, xpath) { ReverseDirection = true }))
                    for (EventRecord r = reader.ReadEvent(); r != null && n < limit; r = reader.ReadEvent())
                        using (r)
                        {
                            string text;
                            try { text = r.FormatDescription(); } catch (Exception) { text = null; }
                            if (text == null) text = string.Join(" | ", r.Properties.Select(p => Convert.ToString(p.Value)));
                            w.AppendLine(string.Format("{0:yyyy-MM-ddTHH:mm:ss.fffZ} {1} id {2} level {3}: {4}", r.TimeCreated.HasValue ? r.TimeCreated.Value.ToUniversalTime() : DateTime.MinValue,
                                r.ProviderName, r.Id, r.Level, text.Replace("\r", "").Replace("\n", " / ")));
                            n++;
                        }
            }
            catch (Exception e) { w.AppendLine("query failed: " + e.Message); }
            w.AppendLine("(" + n + " events)");
        }

        static string Run(string exe, string args, int timeoutMs, out int exitCode)
        {
            var psi = new ProcessStartInfo(exe, args)
            {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
            };
            using (var p = Process.Start(psi))
            {
                var stdout = p.StandardOutput.ReadToEndAsync();
                var stderr = p.StandardError.ReadToEndAsync();
                if (!p.WaitForExit(timeoutMs)) { try { p.Kill(); } catch (Exception) { } exitCode = -1; return "timed out after " + timeoutMs / 1000 + " s\n" + stderr.Result; }
                exitCode = p.ExitCode;
                return stdout.Result + (stderr.Result.Length > 0 ? "\n[stderr]\n" + stderr.Result : "");
            }
        }

        static string DxDiag()
        {
            var temp = Path.Combine(Path.GetTempPath(), "amdgpu-wddm-dxdiag-" + Guid.NewGuid().ToString("N") + ".txt");
            try
            {
                int code;
                var exe = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "dxdiag.exe");
                var output = Run(exe, "/t \"" + temp + "\"", 120000, out code);
                // dxdiag may return before the file is complete; wait for it to stop growing, bounded.
                long last = -1;
                for (int i = 0; i < 60; i++)
                {
                    long now = File.Exists(temp) ? new FileInfo(temp).Length : -1;
                    if (now > 0 && now == last) break;
                    last = now;
                    System.Threading.Thread.Sleep(1000);
                }
                return File.Exists(temp) ? File.ReadAllText(temp) : "dxdiag wrote no file (exit " + code + ")\n" + output;
            }
            catch (Exception e) { return "dxdiag failed: " + e.Message; }
            finally { try { File.Delete(temp); } catch (Exception) { } }
        }

        // A tool next to this program, else in the release's tools directory (HKLM\SOFTWARE\amdgpu-wddm\Release InstallDir).
        static string FindTool(string name)
        {
            var local = Path.Combine(Program.AppDirectory, name);
            if (File.Exists(local)) return local;
            try
            {
                using (var k = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SOFTWARE\amdgpu-wddm\Release"))
                {
                    var dir = k == null ? null : k.GetValue("InstallDir") as string;
                    if (!string.IsNullOrEmpty(dir) && File.Exists(Path.Combine(dir, "tools", name))) return Path.Combine(dir, "tools", name);
                }
            }
            catch (Exception) { }
            return null;
        }

        static string D3d12Caps()
        {
            var tool = FindTool("amdgpu_wddm_d3d12caps.exe");
            if (tool == null) return "{\"error\": \"amdgpu_wddm_d3d12caps.exe was not found next to the control application or in the release's tools directory\"}";
            try { int code; return Run(tool, "0", 60000, out code); }
            catch (Exception e) { return "{\"error\": \"" + e.Message.Replace("\"", "'") + "\"}"; }
        }

        static string VulkanSummary()
        {
            foreach (var candidate in new[] { FindTool("vulkaninfo.exe"), Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "vulkaninfo.exe") })
                if (candidate != null && File.Exists(candidate))
                {
                    try { int code; return Run(candidate, "--summary", 60000, out code); }
                    catch (Exception e) { return "vulkaninfo failed: " + e.Message; }
                }
            return "vulkaninfo.exe was not found (next to the control application or in System32).";
        }
    }
}
