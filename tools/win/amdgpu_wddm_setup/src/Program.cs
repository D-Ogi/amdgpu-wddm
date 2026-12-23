// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Nagi Setup: the setup window for the Nagi graphics driver, amdgpu-wddm (GUI plan v7 phase 1, WU-001, WU-044, WU-047,
// WU-048, WU-051, WU-058). Arguments: SetupArgs.cs. The window runs as the invoking user and starts itself again as
// administrator for an install, an update, a repair or a continuation (one UAC prompt); preparing an offline folder
// needs no administrator. A small loading window is on the screen from the start, through the administrator prompt and
// the unpacking of a single file, until the setup window opens (LoadingWindow.cs). The headless entries
// (--smoke-render, --smoke-engine, --smoke-payload, --smoke-loading) never show a window.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace AmdgpuWddmSetup
{
    public static class Program
    {
        public static string VersionText { get { return Assembly.GetExecutingAssembly().GetName().Version.ToString(); } }

        // The name a person reads (Nagi is the main brand of everything the package shows). The
        // title bar draws it; the window's own title (task bar, Alt+Tab) is the string ui.window-title. Files,
        // folders, registry keys and the support file's schema keep the technical name amdgpu-wddm.
        public const string ProductName = "Nagi Setup";

        [STAThread]
        static int Main(string[] argv)
        {
            var a = SetupArgs.Parse(argv);
            if (a.Error != null) { Console.Error.WriteLine("amdgpu_wddm_setup: " + a.Error); return 2; }
            if (a.Mode == "version") { Console.WriteLine(ProductName + " " + VersionText); return 0; }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (a.Mode == "smoke-render") return SmokeRender(a);
            if (a.Mode == "smoke-engine") return SmokeEngine(a);
            if (a.Mode == "smoke-start-failure") return SmokeStartFailure(a);
            if (a.Mode == "smoke-payload") return SmokePayload(a);
            if (a.Mode == "smoke-loading") return SmokeLoading(a);
            if (a.Mode == "smoke-progress") return SmokeProgress(a);

            // Nothing in a window may end setup with the crash dialog of .NET: every widget draws itself, and a GDI+
            // failure in any of them reaches the message loop. The detail goes into a file the support file carries,
            // the user is told in plain words, and the window ends. The engine is not killed: a tool stopped in the
            // middle of a change is worse than a window that is gone, and the engine writes its own result.
            Application.ThreadException += (s, e) => Unexpected(a, e.Exception);
            AppDomain.CurrentDomain.UnhandledException += (s, e) => Unexpected(a, e.ExceptionObject as Exception);
            Strings.Language = Native.ChosenLanguage() ?? Strings.SystemLanguage();
            // An update the control application downloaded (docs/design/self-update.md): its own small window.
            if (a.Mode == "apply") return ApplyWindow.Run(a, argv);
            Theme.Fonts();
            // The loading window first, before anything reads the file or asks Windows for anything (StartSequence.cs,
            // LoadingWindow.cs). Then, as before: a single file that carries the whole package (Payload.cs, owner
            // 2026-10-12) has to unpack itself into a folder only administrators may write, so it needs the
            // administrator prompt whatever it was started for; a setup.exe that has its files\ folder beside it
            // carries no payload and is unchanged. --package names another release than the one in the file, and a
            // folder beside the exe is the zip layout: in both cases the payload is not used, because the layout the
            // user prepared is the one they asked for ("behaves as today"). One unpacking at a time
            // (Payload.RunMutexName): a second copy of the same file would reset the folder the first one is
            // installing from, and the first install would die on a missing file.
            var start = new SetupStart(a, argv);
            Application.Run(start);
            return start.ExitCode;
        }

        // A detail no screen shows, in the file the support file carries.
        public static void Problem(SetupArgs a, string text)
        {
            try
            {
                var dir = a.RunRoot ?? Path.Combine(Path.GetTempPath(), "amdgpu-wddm-setup");
                Directory.CreateDirectory(dir);
                File.AppendAllText(Path.Combine(dir, "setup-window-problem.txt"),
                    DateTime.UtcNow.ToString("o") + " " + VersionText + " " + text + Environment.NewLine, new UTF8Encoding(false));
            }
            catch (Exception) { }
        }

        // --smoke-loading: the loading window in each stage, the six languages, 96 to 192 DPI, the text of Windows
        // at 100 to 225 % and a 1024x768 and a large screen, built without being shown (LoadingWindow.Findings).
        // loading.txt: "ok: <n> windows" or the findings. The first line also says how long this process took to its
        // first loading window built: the part of a start the person waits for with nothing on the screen.
        // --smoke-progress: an install run and a plan run played against the setup window, which is never shown
        // (SetupForm.ProgressGate). progress.txt: what the strip did, then "ok" or the findings.
        static int SmokeProgress(SetupArgs a)
        {
            var report = Path.Combine(a.SmokeDir, "progress.txt");
            var w = new StringBuilder();
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                var findings = SetupForm.ProgressGate(Path.Combine(a.SmokeDir, "runs"), w);
                w.AppendLine(findings.Count == 0 ? "ok" : string.Join(Environment.NewLine, findings));
                File.WriteAllText(report, w.ToString(), new UTF8Encoding(false));
                return findings.Count == 0 ? 0 : 1;
            }
            catch (Exception e)
            {
                try { File.WriteAllText(report, w + "smoke progress failed: " + e); } catch (Exception) { }
                return 1;
            }
        }

        static int SmokeLoading(SetupArgs a)
        {
            var report = Path.Combine(a.SmokeDir, "loading.txt");
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                var w = new StringBuilder();
                var screens = new[] { new System.Drawing.Size(1024, 728), new System.Drawing.Size(1920, 1032) };
                int built = 0;
                long firstMs = -1;
                foreach (var lang in Strings.Languages)
                    foreach (var scale in new[] { 1f, 1.25f, 1.5f, 2f })
                        foreach (var textScale in new[] { 1f, 1.5f, 2.25f })
                            foreach (var screen in screens)
                                foreach (var stage in LoadingWindow.Stages)
                                {
                                    Strings.Language = lang;
                                    Theme.Init(scale, textScale, false);
                                    w.Append(LoadingWindow.Findings(stage, screen));
                                    if (firstMs < 0)
                                        using (var p = Process.GetCurrentProcess())
                                            firstMs = (long)(DateTime.Now - p.StartTime).TotalMilliseconds;
                                    built++;
                                }
                File.WriteAllText(report, (w.Length == 0 ? "ok: " + built + " windows" : w.ToString()) + Environment.NewLine +
                    "first-window-ms: " + firstMs + Environment.NewLine, new UTF8Encoding(false));
                return w.Length == 0 ? 0 : 1;
            }
            catch (Exception e)
            {
                try { File.WriteAllText(report, "smoke loading failed: " + e); } catch (Exception) { }
                return 1;
            }
        }

        // --smoke-payload: the package this exe carries, read and checked exactly as an install reads it, and
        // unpacked into a plain folder so that the whole reader can be tested without administrator rights (the
        // permission list of the real folder is checked by the unit tests, Payload.Access). The summary says what
        // was found; a payload that does not match its own file list ends this with a non-zero exit and the reason.
        static int SmokePayload(SetupArgs a)
        {
            var report = Path.Combine(a.SmokeDir, "payload.txt");
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                var head = Payload.ReadHead(Assembly.GetExecutingAssembly().Location);
                if (head == null) { File.WriteAllText(report, "no payload" + Environment.NewLine); Console.Error.WriteLine("no payload"); return 3; }
                // The progress the loading window shows: every step counted, never backwards, and the last step at
                // the size of the whole work.
                long steps = 0, last = 0, size = 0;
                bool forward = true;
                var package = Payload.Extract(Path.Combine(a.SmokeDir, "unpacked"), false, (done, total) =>
                {
                    steps++;
                    if (done < last) forward = false;
                    last = done;
                    size = total;
                });
                var files = Directory.GetFiles(Path.GetDirectoryName(package.TrimEnd('\\')), "*", SearchOption.AllDirectories);
                var w = new StringBuilder();
                w.AppendLine("payload ok");
                w.AppendLine("progress " + steps + " steps, " + last + " of " + size + " bytes" + (forward ? "" : ", backwards"));
                w.AppendLine("package " + package);
                w.AppendLine("files " + files.Length);
                w.AppendLine("payload-sha256 " + head.PayloadSha256);
                w.AppendLine("list-sha256 " + head.ListSha256);
                w.AppendLine("payload-bytes " + head.PayloadLength);
                File.WriteAllText(report, w.ToString(), new UTF8Encoding(false));
                Console.WriteLine(w.ToString().Trim());
                return 0;
            }
            catch (Exception e)
            {
                try { Directory.CreateDirectory(a.SmokeDir); File.WriteAllText(report, "payload refused: " + e.Message + Environment.NewLine); } catch (Exception) { }
                Console.Error.WriteLine("payload refused: " + e.Message);
                return 4;
            }
        }

        static int _unexpected;

        // An exception no screen caught. It is written where this run keeps its files, said in words a tester can
        // read, and the process ends; a second one never opens a second message box.
        static void Unexpected(SetupArgs a, Exception e)
        {
            if (System.Threading.Interlocked.Exchange(ref _unexpected, 1) != 0) return;
            try
            {
                var dir = a.RunRoot ?? Path.Combine(Path.GetTempPath(), "amdgpu-wddm-setup");
                Directory.CreateDirectory(dir);
                File.AppendAllText(Path.Combine(dir, "setup-window-problem.txt"),
                    DateTime.UtcNow.ToString("o") + " " + VersionText + Environment.NewLine + e + Environment.NewLine, new UTF8Encoding(false));
            }
            catch (Exception) { }
            try { MessageBox.Show(Strings.T("ui.unexpected"), ProductName, MessageBoxButtons.OK, MessageBoxIcon.Warning); }
            catch (Exception) { }
            Environment.Exit(9);
        }

        // Every fixture screen drawn at one scale and language: <dir>\<screen>.png, <dir>\<screen>.txt (its text) and
        // <dir>\layout.txt (overlaps, overflow, G-A11Y and G-NOINT findings; "ok" when there are none).
        static int SmokeRender(SetupArgs a)
        {
            var layout = Path.Combine(a.SmokeDir, "layout.txt");
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                Strings.Language = a.Language;
                Theme.Init(a.Scale, a.TextScale, a.HighContrast ? (bool?)true : null);
                var w = new StringBuilder();
                int screens = 0;
                foreach (var f in Fixtures.All())
                {
                    using (var form = new SetupForm(a, true))
                    {
                        form.ShowFixture(f);
                        foreach (var line in form.Render(Path.Combine(a.SmokeDir, f.Name + ".png")).Split(new[] { "\r\n", "\n" }, StringSplitOptions.RemoveEmptyEntries)) w.AppendLine(f.Name + ": " + line);
                        foreach (var p in form.Accessibility()) w.AppendLine(f.Name + ": G-A11Y " + p);
                        // G-BACKDROP (BD-137): every control clears its own background, which the picture above
                        // cannot show because there the parent painted the pixels under it first.
                        foreach (var p in form.Backdrops()) w.AppendLine(f.Name + ": G-BACKDROP " + p);
                        // The guide character: her picture shows on every screen unless --no-nagi, and never with it.
                        if (form.GuideArtWanted != form.GuideArtShown)
                            w.AppendLine(f.Name + ": G-ART the guide art " + (form.GuideArtShown ? "shows but was not wanted" : "is wanted but does not show") +
                                " (cause " + form.GuideCause + ", expression " + SetupGuide.Expression(form.GuideCause) + ")");
                        if (form.GuidePanelShown && a.NoNagi == form.GuideArtShown)
                            w.AppendLine(f.Name + ": G-ART the guide art " + (form.GuideArtShown ? "shows with --no-nagi" : "does not show although the guide character is on"));
                        // G-SMALL, the rule: no guide panel at all on a small screen
                        // (--work-area), the panel with its card on a screen that has room for it, and the page
                        // column inside the room the window really has.
                        foreach (var p in form.SmallScreenFindings()) w.AppendLine(f.Name + ": G-SMALL " + p);
                        // G-CONSENT, the instruction: no screen asks the user for a
                        // permission, and the primary action is never off waiting for one.
                        foreach (var p in form.ConsentFindings()) w.AppendLine(f.Name + ": G-CONSENT " + p);
                        // G-SHORTCUT, the instruction: the plan screen offers the Start menu
                        // and the desktop shortcut, and both are on when it opens.
                        foreach (var p in form.ShortcutFindings()) w.AppendLine(f.Name + ": G-SHORTCUT " + p);
                        var text = form.VisibleText(false);
                        foreach (var hit in NoInternals.Find(text)) w.AppendLine(f.Name + ": G-NOINT \"" + hit + "\"");
                        if (text.Contains("[")) foreach (var m in System.Text.RegularExpressions.Regex.Matches(text, @"\[[a-z0-9.-]+\]")) w.AppendLine(f.Name + ": missing string " + m);
                        File.WriteAllText(Path.Combine(a.SmokeDir, f.Name + ".txt"), form.VisibleText(true), new UTF8Encoding(false));
                        screens++;
                    }
                }
                File.WriteAllText(layout, w.Length == 0 ? "ok: " + screens + " screens\r\n" : w.ToString(), new UTF8Encoding(false));
                return w.Length == 0 ? 0 : 1;
            }
            catch (Exception e)
            {
                try { File.WriteAllText(layout, "render failed: " + e); } catch (Exception) { }
                return 1;
            }
        }

        // An engine that cannot start, for plan, install and prepare: a run folder that cannot be made (the run root is
        // under a file) and a package folder that is gone. Each must end on the result screen and stay there, never on
        // an endless Checking or Working screen. summary.txt: one line per case, then "ok" or the count of wrong ones.
        static int SmokeStartFailure(SetupArgs a)
        {
            var w = new StringBuilder();
            var summary = Path.Combine(a.SmokeDir, "summary.txt");
            int bad = 0;
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                Strings.Language = "en";
                var file = Path.Combine(a.SmokeDir, "run-root-is-a-file");
                File.WriteAllText(file, "not a folder");
                var gone = Path.Combine(a.SmokeDir, "package-that-is-gone");
                foreach (var cause in new[] { "run-root", "package" })
                    foreach (var kind in new[] { "plan", "install", "prepare" })
                    {
                        var root = cause == "run-root" ? Path.Combine(file, "runs") : Path.Combine(a.SmokeDir, "runs");
                        var b = SetupArgs.Parse(new[] { "--run-root", root, "--package", gone });
                        using (var form = new SetupForm(b, true))
                        {
                            form.StartForTest(kind);
                            var v = form.View;
                            var ok = form.Current == Screen.Result && v != null && v.Kind == ViewKind.Problem && v.ChangesUnknown;
                            if (!ok) bad++;
                            w.AppendLine(kind + " " + cause + ": " + form.Current + " " + (v != null ? v.Kind.ToString() : "-") + (ok ? "" : " WRONG"));
                        }
                    }
                w.AppendLine(bad == 0 ? "ok" : bad + " wrong");
                File.WriteAllText(summary, w.ToString(), new UTF8Encoding(false));
                return bad == 0 ? 0 : 1;
            }
            catch (Exception e)
            {
                try { File.WriteAllText(summary, w + "failed: " + e); } catch (Exception) { }
                return 1;
            }
        }

        // One engine run without a window: the client, the model and the screen the window would show (in all four
        // languages, checked for internals), and the support file. summary.txt is what the build and the release
        // tests read.
        static int SmokeEngine(SetupArgs a)
        {
            var w = new StringBuilder();
            var summary = Path.Combine(a.SmokeDir, "summary.txt");
            try
            {
                Directory.CreateDirectory(a.SmokeDir);
                Strings.Language = "en";
                var client = new EngineClient(a.SmokeDir, false);
                client.Start(Path.Combine(Path.GetFullPath(a.Package), "installer", a.Script), a.EngineArgs);
                var clock = Stopwatch.StartNew();
                bool cancelAsked = false, timedOut = false;
                while (!client.Finished)
                {
                    client.Poll();
                    if (a.Cancel && !cancelAsked && client.Run.CancelAvailable) cancelAsked = client.RequestCancel();
                    if (clock.Elapsed > TimeSpan.FromMinutes(15)) { timedOut = true; break; }
                    Thread.Sleep(100);
                }
                var run = client.Run;
                var result = client.Result;
                var view = ResultView.For(result, run);
                w.AppendLine("invocation: " + client.Invocation);
                w.AppendLine("exit: " + (client.ExitCode.HasValue ? client.ExitCode.Value.ToString() : timedOut ? "timeout" : "-"));
                w.AppendLine("result: " + (result != null ? "bound" : "none (" + client.ResultProblem + ")"));
                if (result != null)
                {
                    w.AppendLine("outcome: " + result.Outcome);
                    w.AppendLine("message: " + result.MessageId);
                    w.AppendLine("mutated: " + result.Mutated.ToString().ToLowerInvariant());
                    w.AppendLine("restart: " + (result.RestartRequired ? result.RestartReason : "no"));
                }
                w.AppendLine("view: " + view.Kind + " " + view.TitleId + (view.NothingChanged ? " nothing-changed" : "") + (view.ChangesMade ? " changes-made" : "") + (view.ChangesUnknown ? " changes-unknown" : "") +
                    (view.OfferRestart ? " offer-restart" : "") + (view.OfferRetry ? " offer-retry" : "") + (view.OfferRetry && !view.RetryHelps ? " retry-secondary" : "") + (view.OfferRepair ? " offer-repair" : "") +
                    (view.AlreadyInstalled ? " already-installed" : ""));
                w.AppendLine("events: " + run.LastSeq + " ignored " + run.Ignored + " problems " + run.Problems.Count + (run.Problems.Count > 0 ? " (" + string.Join("; ", run.Problems) + ")" : ""));
                w.AppendLine("mode: " + run.Mode);
                w.AppendLine("stages: " + string.Join(",", run.Stages));
                w.AppendLine("checks: " + string.Join(",", run.Checks.Select(c => c.Id + ":" + c.Result)));
                w.AppendLine("unknown checks: " + string.Join(",", run.Checks.Where(c => c.Id == null || !Strings.Has("check." + c.Id)).Select(c => c.Id ?? "-")));
                if (run.Decision != null)
                    w.AppendLine("decision: " + run.Decision.Action + " restarts " + run.Decision.Restarts + " consents " + string.Join("+", run.Decision.Consents) +
                        " firmware " + run.Decision.FirmwareSource + " notes " + string.Join("+", run.Decision.Notes) + " compatibility " + (run.Decision.CompatibilityOk ? "ok" : "no"));
                if (run.Settings != null)
                    w.AppendLine("settings: rows " + run.Settings.Rows.Count + " lines " + SettingsView.Lines(run.Settings).Count + " kept " + run.Settings.Kept + " added " + run.Settings.Added + " updated " + run.Settings.Updated);
                w.AppendLine("cancel: " + (cancelAsked ? "requested" : "not requested"));
                w.AppendLine("steps: " + run.Steps + " real " + run.RealSteps + (run.RestartReason != null ? "; restart event " + run.RestartReason : ""));

                using (var form = new SetupForm(a, true))
                {
                    form.Adopt(client, a.PlanRun ? "plan" : a.Script == "prepare-offline.ps1" ? "prepare" : "install");
                    foreach (var lang in Strings.Languages)
                    {
                        Strings.Language = lang;
                        var text = form.VisibleText(false);
                        var hits = NoInternals.Find(text);
                        var missing = System.Text.RegularExpressions.Regex.Matches(text, @"\[[a-z0-9.-]+\]").Cast<System.Text.RegularExpressions.Match>().Select(m => m.Value).ToList();
                        w.AppendLine("screen " + lang + ": " + form.Current + "; internals " + (hits.Count == 0 ? "none" : string.Join(",", hits)) + "; missing strings " + (missing.Count == 0 ? "none" : string.Join(",", missing)));
                        if (lang == "en") w.AppendLine("text en: " + text.Replace("\r\n", " | ").Replace("\n", " | "));
                    }
                    Strings.Language = "en";
                    var zip = Path.Combine(a.SmokeDir, "support.zip");
                    w.AppendLine("support: " + (form.WriteSupport(zip) ? zip : "failed"));
                }
                File.WriteAllText(summary, w.ToString(), new UTF8Encoding(false));
                return 0;
            }
            catch (Exception e)
            {
                try { File.WriteAllText(summary, w + "smoke-engine failed: " + e); } catch (Exception) { }
                return 1;
            }
        }
    }
}
