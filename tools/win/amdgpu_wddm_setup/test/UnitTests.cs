// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of the setup window's pure parts. Arguments: <repo root> <strings dir>. Exit 0 = all passed.
// G-STR (string tables), G-NOINT (tables), the engine contract (every check id, stage and message id the engine
// scripts emit has its words here), the event model and result binding (A2), the A3 texts, the settings-impact
// lines, release notes, prepared folders, the guide ranks, argument parsing and command-line quoting.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using AmdgpuWddm;
using AmdgpuWddmSetup;

static partial class UnitTests
{
    static int _failed, _passed;

    static void Check(bool ok, string what)
    {
        if (ok) _passed++;
        else { _failed++; Console.WriteLine("FAIL " + what); }
    }

    static void Equal<T>(T want, T got, string what) { Check(Equals(want, got), what + " (want " + want + ", got " + got + ")"); }

    static int Main(string[] args)
    {
        var repo = args[0];
        Strings.Directory = args[1];
        try
        {
            StringTables();
            EngineContract(repo);
            Model();
            ResultBinding();
            Views();
            RailSteps();
            Settings();
            Notes(repo);
            Prepared();
            Guide();
            HelpCardTests();
            Arguments();
            SmallScreens();
            NoConfirmations(repo);
            SingleFile();
            StartTests(repo);
            WorkingViews();
            LocaleContracts();
            Quoting();
            NativeLayout();
            Redaction();
            SupportFileTests();
            ApplyTests(repo);
            CreateUsbTests(repo);
        }
        catch (Exception e) { _failed++; Console.WriteLine("FAIL exception: " + e); }
        Console.WriteLine(_passed + " passed, " + _failed + " failed");
        return _failed == 0 ? 0 : 1;
    }

    static void StringTables()
    {
        var problems = Strings.Validate(Strings.Tables);
        foreach (var p in problems.Take(40)) Console.WriteLine("G-STR: " + p);
        Equal(0, problems.Count, "G-STR: setup string tables complete, fresh and consistent");
        foreach (var lang in Strings.Languages)
            foreach (var e in Strings.Tables[lang].Entries.Values)
            {
                var hits = NoInternals.Find(e.Text);
                Check(hits.Count == 0, "G-NOINT: " + lang + " " + e.Id + " has no internals (" + string.Join(",", hits) + ")");
            }
        Check(NoInternals.Find("the KMD fence 0x1F failed, see install.ps1").Count == 4, "G-NOINT catches KMD, fence, a hex code and a script name");
        Check(NoInternals.Find("amdgpu-wddm Control").Count == 0 && NoInternals.Find("Nagi Control App").Count == 0, "G-NOINT allows the product names");
        // The Nagi naming.
        foreach (var lang in Strings.Languages)
        {
            Check(Strings.In(lang, "ui.window-title").StartsWith("Nagi Setup", StringComparison.Ordinal), "Nagi: the window title of " + lang + " starts with Nagi Setup");
            // The card the shortcuts live in names the product, in its title or in its note. It was the title
            // until 2026-10-14, when the card took the wallpaper and the start-screen picture as well and was
            // renamed for what it now holds; the name moved to the note, which is where it says what the
            // shortcuts open. One of the two must carry it, so the name cannot fall out of the screen.
            Check((Strings.In(lang, "shortcuts.title").Contains("Nagi Control App") ||
                   Strings.In(lang, "shortcuts.note").Contains("Nagi Control App")) &&
                  Strings.In(lang, "result.verified.body").Contains("Nagi Control App"),
                "Nagi: " + lang + " names the control app on the card its shortcuts are on");
            Equal("Nagi's AMD Graphics Infrastructure", Strings.In(lang, "brand.expansion"), "Nagi: the meaning of the name is the same English phrase in " + lang);
            Check(Strings.In(lang, SetupGuide.NameTipId).Contains("{0}"), "Nagi: the name tip of " + lang + " takes the phrase as its argument");
            foreach (var t in Strings.Tables[lang].Entries.Values)
                if (t.Text.Contains("amdgpu-wddm")) Check(false, "Nagi: " + lang + " " + t.Id + " still names amdgpu-wddm");
        }
        // G-LANG: every language of the list shows its own name in its own script under every current language, the
        // label of the choice keeps the English word, and Windows' language maps every pt-* and es-* culture.
        var endonyms = new[] { "English", "Polski", "Português (Brasil)", "Español", "日本語", "한국어" };
        var languageBefore = Strings.Language;
        foreach (var ui in Strings.Languages)
        {
            Strings.Language = ui;
            Check(Strings.Languages.Select(Strings.Endonym).SequenceEqual(endonyms), "G-LANG: under " + ui + " every language shows its own name");
            var label = Strings.LanguageLabel();
            Check(label.Contains("Language") && (ui == "en" || label.Contains(" / ")), "G-LANG: under " + ui + " the language label keeps the English word (" + label + ")");
        }
        Strings.Language = languageBefore;
        var cultureBefore = System.Threading.Thread.CurrentThread.CurrentUICulture;
        try
        {
            foreach (var pair in new[] { "pt-BR:pt", "pt-PT:pt", "es-ES:es", "es-MX:es", "es-419:es", "es-AR:es", "pl-PL:pl", "ja-JP:ja", "ko-KR:ko", "en-GB:en", "de-DE:en", "fr-FR:en" })
            {
                var p = pair.Split(':');
                System.Threading.Thread.CurrentThread.CurrentUICulture = System.Globalization.CultureInfo.GetCultureInfo(p[0]);
                Equal(p[1], Strings.SystemLanguage(), "G-LANG: Windows in " + p[0] + " opens in " + p[1]);
            }
        }
        finally { System.Threading.Thread.CurrentThread.CurrentUICulture = cultureBefore; }
        // Every listed language has a table that holds every English id, and the gate fails a listed language whose
        // table is missing or lacks an id.
        foreach (var lang in Strings.Languages)
            Check(Strings.Tables.ContainsKey(lang) && Strings.Tables[lang].Errors.Count == 0 && Strings.Tables["en"].Entries.Keys.All(Strings.Tables[lang].Entries.ContainsKey),
                "G-STR: " + lang + " has a table with every English id");
        var probeEn = Strings.Parse("en", "a.b|src|-|One\nc.d|src|-|Two\n");
        var probe = new System.Collections.Generic.Dictionary<string, StringTable> { { "en", probeEn } };
        foreach (var lang in Strings.Languages.Where(l => l != "en" && l != "pt"))
            probe[lang] = Strings.Parse(lang, "a.b|mt|" + Strings.Hash8("One") + "|1\n" + (lang == "es" ? "" : "c.d|mt|" + Strings.Hash8("Two") + "|2\n"));
        var probeFound = Strings.Validate(probe);
        Check(probeFound.Contains("pt: table missing"), "G-STR: a listed language without a table fails");
        Check(probeFound.Contains("es: c.d missing"), "G-STR: a listed language without an id fails");
        Equal(2, probeFound.Count, "G-STR: only the missing table and the missing id fail (" + string.Join("; ", probeFound) + ")");
        var queue = Strings.ReviewQueue(Strings.Tables);
        Console.WriteLine("G-STR review queue: " + queue.Count + " translations not reviewed");
    }

    // Every id the engine scripts can emit has its words in the window, and every message id is one ResultView knows.
    static void EngineContract(string repo)
    {
        var dir = Path.Combine(repo, "tools", "release", "installer");
        var install = File.ReadAllText(Path.Combine(dir, "install.ps1"));
        var prepare = File.ReadAllText(Path.Combine(dir, "prepare-offline.ps1"));
        var checkIds = new HashSet<string>();
        foreach (Match m in Regex.Matches(install, @"Add-Check\s+'[^']*'\s+'(ok|warn|fail)'[^\r\n]*?'([a-z0-9-]+\.[a-z0-9-]+)'\s*\)?\s*\}?\s*(?:else|$)", RegexOptions.Multiline)) checkIds.Add(m.Groups[2].Value);
        foreach (Match m in Regex.Matches(install, @"'(testsigning\.(active|inactive))'")) checkIds.Add(m.Groups[1].Value);
        foreach (Match m in Regex.Matches(prepare, @"Stop-Refused\s+'([a-z0-9-]+\.[a-z0-9-]+)'")) checkIds.Add(m.Groups[1].Value);
        // A refusal of the run after the preflight names its check without a preflight line (smartappcontrol.not-off).
        foreach (Match m in Regex.Matches(install, @"EngineFailedChecks\s*=\s*@\('([a-z0-9-]+\.[a-z0-9-]+)'\)")) checkIds.Add(m.Groups[1].Value);
        Check(checkIds.Contains("smartappcontrol.not-off"), "engine contract: the run's Smart App Control refusal is a check id the window knows");
        Check(checkIds.Count >= 30, "engine contract: check ids found in the scripts (" + checkIds.Count + ")");
        foreach (var id in checkIds) Check(Strings.Has("check." + id), "engine contract: check." + id + " has words");
        foreach (Match m in Regex.Matches(install + prepare, @"Enter-Stage\s+'([a-z-]+)'")) Check(Strings.Has("stage." + m.Groups[1].Value), "engine contract: stage." + m.Groups[1].Value + " has words");
        var known = new HashSet<string>(ResultView.KnownMessageIds);
        var engine = File.ReadAllText(Path.Combine(dir, "engine.ps1"));
        foreach (Match m in Regex.Matches(install + prepare + engine, @"'(result\.[a-z-]+)'"))
            Check(known.Contains(m.Groups[1].Value), "engine contract: " + m.Groups[1].Value + " is a known message id");
        foreach (var id in known)
        {
            Check(Strings.Has(id + ".title"), id + ".title has words");
            Check(Strings.Has(id + ".body"), id + ".body has words");
        }
        // Every warning id the engine can put in its result is one the window knows, with words of its own.
        var warningIds = Regex.Matches(install + prepare + engine, @"Add-EngineWarning\s+'([^']*)'").Cast<Match>().Select(m => m.Groups[1].Value).Distinct().ToList();
        Check(warningIds.Contains("efi-stage.not-staged"), "engine contract: the warning ids of the scripts are found (" + string.Join(",", warningIds) + ")");
        var knownWarnings = new HashSet<string>(ResultView.KnownWarningIds);
        foreach (var id in warningIds) Check(knownWarnings.Contains(id), "engine contract: warning " + id + " is one the window knows");
        foreach (var id in knownWarnings) Check(Strings.Has("warning." + id), "engine contract: warning." + id + " has words");
        Check(Strings.Has("warning.other"), "engine contract: warning.other has words");
        foreach (Match m in Regex.Matches(install, @"Exit-Engine\s+-Code\s+(\d+)\s+-Outcome\s+'([a-z-]+)'"))
        {
            var outcome = m.Groups[2].Value;
            Check(new[] { "planned", "completed", "already", "restart-required", "verified", "refused", "needs-consent", "verify-failed", "failed", "cancelled", "prepared" }.Contains(outcome), "engine contract: outcome " + outcome + " is one the window handles");
        }
    }

    const string Id = "run-1";

    static string Ev(int seq, string type, string fields, string invocation = Id, string schema = EngineRun.EventSchema)
    {
        return "{\"schema\":\"" + schema + "\",\"invocation\":\"" + invocation + "\",\"seq\":" + seq + ",\"utc\":\"x\",\"type\":\"" + type + "\"" + (fields.Length > 0 ? "," + fields : "") + "}";
    }

    static void Model()
    {
        var r = new EngineRun(Id);
        r.Apply(Ev(1, "start", "\"mode\":\"run\",\"gui\":true,\"dry_run\":false,\"package\":\"P\",\"contract\":\"" + EngineRun.Contract + "\",\"phase\":null"));
        r.Apply(Ev(2, "stage", "\"id\":\"preflight\",\"text\":\"x\""));
        r.Apply(Ev(3, "check", "\"id\":\"gpu.ok\",\"result\":\"ok\",\"name\":\"n\",\"detail\":\"d\""));
        r.Apply(Ev(4, "decision", "\"action\":\"upgrade\",\"installed_version\":\"0.7.198\",\"package_version\":\"0.7.199\",\"phase\":\"verified\",\"consents\":[\"test-signing\",\"bitlocker\"],\"restarts\":2,\"firmware_source\":\"package-folder\",\"notes\":[\"RELEASE-NOTES.md\"],\"compatibility\":{\"ok\":true,\"reasons\":[]}"));
        r.Apply(Ev(5, "cancel", "\"available\":true,\"where\":\"before-changes\""));
        Check(r.CancelAvailable, "model: cancel offered");
        r.Apply(Ev(6, "cancel", "\"available\":false,\"where\":\"driver-install\""));
        r.Apply(Ev(7, "step", "\"description\":\"x\",\"dry_run\":true"));
        Check(!r.MayHaveChanged, "model: a dry-run step is not a change");
        r.Apply(Ev(8, "install-action", "\"action\":\"upgrade\",\"boot_id\":4"));
        r.Apply(Ev(9, "step", "\"description\":\"x\",\"dry_run\":false"));
        r.Apply(Ev(9, "step", "\"description\":\"x\",\"dry_run\":false", "other-run"));
        r.Apply(Ev(10, "stage", "\"id\":\"files\",\"text\":\"x\"", Id, "amdgpu-wddm.engine-event/2"));
        r.Apply("{not json");
        r.Apply(Ev(10, "restart-required", "\"reason_id\":\"restart.driver-package\",\"continuation\":\"c\""));
        r.Apply(Ev(10, "result", "\"outcome\":\"restart-required\",\"exit_code\":3010,\"message_id\":\"result.restart-driver\",\"mutated\":true"));
        Equal("run", r.Mode, "model: mode");
        Equal("upgrade", r.Decision.Action, "model: decision action");
        Equal(2, r.Decision.Consents.Length, "model: consents");
        Equal("package-folder", r.Decision.FirmwareSource, "model: firmware source");
        Check(r.Decision.CompatibilityOk, "model: compatibility");
        Check(r.Decision.StartMenuShortcut && r.Decision.DesktopShortcut, "model: an engine that says nothing about the shortcuts means both of them");
        var shRun = new EngineRun(Id);
        shRun.Apply(Ev(1, "start", "\"mode\":\"run\",\"gui\":true,\"dry_run\":false,\"package\":\"P\",\"contract\":\"" + EngineRun.Contract + "\",\"phase\":null"));
        shRun.Apply(Ev(2, "decision", "\"action\":\"resume\",\"start_menu_shortcut\":true,\"desktop_shortcut\":false"));
        Check(shRun.Decision.StartMenuShortcut && !shRun.Decision.DesktopShortcut, "model: the decision carries the two shortcut answers of this run");
        Check(!r.CancelAvailable, "model: cancel withdrawn");
        shRun.Apply(Ev(3, "pending-removals-cancelled", "\"count\":4"));
        Equal(4, shRun.PendingRemovalsCancelled, "BD-146: the window records the cancelled removals");
        shRun.Apply(Ev(4, "pending-removals-cancelled", "\"count\":-1"));
        Equal(4, shRun.PendingRemovalsCancelled, "BD-146: an invalid count cannot erase the notice");
        Check(r.MayHaveChanged && r.InstallActionSeen && r.RealSteps == 1, "model: the install action and the real step count");
        Equal(3, r.Ignored, "model: other run, other schema and broken line ignored");
        Check(r.Problems.Count == 1, "model: a repeated sequence number is recorded");
        Equal("restart.driver-package", r.RestartReason, "model: restart reason");
        Equal("preflight", string.Join(",", r.Stages), "model: stages of this run only");
        Equal("restart-required", r.ResultOutcome, "model: result event");
        Check(EngineRun.ExpectedStages("prepare-offline", null).SequenceEqual(new[] { "prepare-check", "firmware", "copy", "finish" }), "model: prepare stages");
    }

    static string Result(string invocation, string outcome, int exit, string message, bool mutated, string extra = "", string schema = EngineRun.ResultSchema)
    {
        return "{\"schema\":\"" + schema + "\",\"invocation\":\"" + invocation + "\",\"engine\":{\"contract\":\"c\",\"package_version\":\"v\"},\"mode\":\"run\",\"dry_run\":false,\"outcome\":\"" + outcome +
            "\",\"exit_code\":" + exit + ",\"mutated\":" + (mutated ? "true" : "false") + ",\"nothing_changed\":" + (mutated ? "false" : "true") + ",\"message_id\":\"" + message + "\"" + extra + "}";
    }

    static void ResultBinding()
    {
        string problem;
        Check(EngineResult.Read(Result(Id, "verified", 0, "result.verified", false), Id, out problem) != null, "A2: a result of this run is believed");
        Check(EngineResult.Read(Result("stale", "verified", 0, "result.verified", false), Id, out problem) == null && problem.Contains("another run"), "A2: a stale result of another run is not");
        Check(EngineResult.Read(Result(Id, "verified", 0, "result.verified", false,
            ",\"started_utc\":\"2026-10-13T08:00:00Z\",\"ended_utc\":\"2026-10-13T01:00:00Z\""), Id, out problem) != null,
            "BD-138 setup accepts its invocation after the clock moves back");
        Check(EngineResult.Read(Result("stale", "verified", 0, "result.verified", false,
            ",\"ended_utc\":\"2099-10-13T08:00:00Z\""), Id, out problem) == null,
            "BD-138 future UTC cannot make another invocation current");
        Check(EngineResult.Read(Result(Id, "verified", 0, "result.verified", false, "", "amdgpu-wddm.engine-result/9"), Id, out problem) == null, "A2: an unknown result schema is not");
        Check(EngineResult.Read(null, Id, out problem) == null, "A2: no result file, no result");
        Check(EngineResult.Read("{\"schema\":\"" + EngineRun.ResultSchema + "\",\"invocation\":\"" + Id + "\"}", Id, out problem) == null, "A2: a result without an outcome is not");
        var r = EngineResult.Read(Result(Id, "restart-required", 3010, "result.restart-test-signing", true, ",\"restart\":{\"required\":true,\"reason_id\":\"restart.test-signing\",\"continuation\":{\"command\":\"x\"}},\"consents_needed\":[],\"failed_checks\":[\"gpu.missing\"]"), Id, out problem);
        Check(r.RestartRequired && r.RestartReason == "restart.test-signing" && r.ContinuationCommand == "x" && r.FailedChecks.Length == 1, "A2: restart and continuation read");
        // The engine's automatic diagnostics of a driver start that did not pass: the window only carries the
        // path, and the support file adds that file as run-<n>-diagnostics.txt.
        var d = EngineResult.Read(Result(Id, "verify-failed", 3, "result.verify-failed", false, ",\"diagnostics\":\"C:\\\\ProgramData\\\\amdgpu-wddm\\\\installer\\\\diagnostics-x.txt\""), Id, out problem);
        Check(d.Diagnostics == @"C:\ProgramData\amdgpu-wddm\installer\diagnostics-x.txt", "A2: the diagnostics path of a failed start is read");
        Check(EngineResult.Read(Result(Id, "verified", 0, "result.verified", false), Id, out problem).Diagnostics == null, "A2: a run that collected nothing names no diagnostics file");
        // The parts of a completed run that did not complete: their ids are read, and a result without them has none.
        var w = EngineResult.Read(Result(Id, "restart-required", 3010, "result.installed-restart", true, ",\"warnings\":[\"efi-stage.not-staged\"]"), Id, out problem);
        Check(w != null && w.Warnings.SequenceEqual(new[] { "efi-stage.not-staged" }), "A2: the warnings of the result are read");
        Check(EngineResult.Read(Result(Id, "verified", 0, "result.verified", false), Id, out problem).Warnings.Length == 0, "A2: a result without warnings has none");
    }

    static ResultView V(string outcome, int exit, string message, bool mutated, string extra = "")
    {
        string problem;
        return ResultView.For(EngineResult.Read(Result(Id, outcome, exit, message, mutated, extra), Id, out problem), new EngineRun(Id));
    }

    static void Views()
    {
        var v = V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"gpu.missing\"]");
        Check(v.Kind == ViewKind.Problem && v.NothingChanged && !v.ChangesMade && v.FailedChecks.Length == 1 && v.OfferRetry, "A3: a pre-mutation refusal says nothing was changed and names the checks");
        v = V("failed", 6, "result.step-failed", true);
        Check(v.Kind == ViewKind.Problem && !v.NothingChanged && v.ChangesMade, "A3: a failure after changes never says nothing was changed");
        v = V("cancelled", 8, "result.cancelled-after-changes", true);
        Check(v.Kind == ViewKind.Cancelled && !v.NothingChanged && v.ChangesMade, "A3: cancelled after changes");
        v = V("cancelled", 8, "result.cancelled", false);
        Check(v.Kind == ViewKind.Cancelled && v.NothingChanged, "A3: cancelled before changes");
        var run = new EngineRun(Id);
        run.Apply(Ev(1, "install-action", "\"action\":\"install\",\"boot_id\":1"));
        v = ResultView.For(null, run);
        Check(v.Kind == ViewKind.Problem && v.ChangesUnknown && v.ChangesMade && !v.NothingChanged, "A3: no bound result: setup cannot tell, never 'nothing was changed'");
        v = V("restart-required", 3010, "result.restart-driver", true);
        Check(v.Kind == ViewKind.Restart && v.OfferRestart && !v.NothingChanged, "C17: the window offers the restart");
        v = V("restart-required", 5, "result.testsigning-secureboot", false);
        Check(v.Kind == ViewKind.Problem && !v.OfferRestart, "Secure Boot on: no restart offered");
        v = V("restart-required", 7, "result.restart-still-pending", false);
        Check(v.Kind == ViewKind.Restart && v.OfferRestart, "same boot: restart offered again");
        v = V("needs-consent", 4, "result.needs-consent", false, ",\"consents_needed\":[\"bitlocker\"]");
        Check(v.Kind == ViewKind.Plan && v.ConsentsNeeded.Contains("bitlocker"), "needs-consent goes back to the plan");
        Check(V("verified", 0, "result.verified", false).Kind == ViewKind.Success, "verified is a success");
        Check(V("already", 0, "result.already", false).OfferRepair, "already offers a repair");
        Check(V("verify-failed", 3, "result.verify-failed", false).OfferRepair, "verify-failed offers a repair");
        Equal("result.other.title", V("refused", 2, "result.some-future-id", false).TitleId, "an unknown message id has a generic text");
        Check(V("prepared", 0, "result.offline-prepared", false).Kind == ViewKind.Success, "prepared is a success");

        // Try again is the default only when a new try can help (gui-L4 trials: a development installation).
        Check(!V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"lab-install.present\"]").RetryHelps, "retry: a development installation is not fixed by a new try");
        Check(!V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"gpu.missing\",\"secureboot.on\"]").RetryHelps, "retry: no BC-250 and Secure Boot on");
        Check(V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"gpu.missing\",\"space.low\"]").RetryHelps, "retry: one fixable check keeps Try again the default");
        // Smart App Control that did not turn off: the user turns it off in Windows Security while the window stays
        // open, so a new try helps.
        Check(V("refused", 2, "result.preflight-refused", true, ",\"failed_checks\":[\"smartappcontrol.not-off\"]").RetryHelps, "retry: Smart App Control that did not turn off keeps Try again the default");
        Check(!ResultView.RetryCannotFix.Contains("smartappcontrol.not-off"), "retry: smartappcontrol.not-off is not a check a new try cannot fix");
        Check(V("refused", 2, "result.firmware-unreachable", false, ",\"failed_checks\":[\"firmware.unreachable\"]").RetryHelps, "retry: an unreachable download can work on a new try");
        Check(V("refused", 2, "result.preflight-error", false).RetryHelps, "retry: an error without failed checks keeps Try again");
        Check(!V("refused", 2, "result.package-damaged", false).RetryHelps, "retry: damaged setup files need a new download");
        Check(ResultView.For(null, new EngineRun(Id)).RetryHelps, "retry: no bound result keeps Try again");
        foreach (var id in ResultView.RetryCannotFix) Check(Strings.Has("check." + id), "retry: check." + id + " is a check id the window knows");

        // The engine planned "already" but refused: the page says that this version is installed.
        v = V("refused", 2, "result.preflight-refused", false, ",\"action\":\"already\",\"failed_checks\":[\"lab-install.present\"]");
        Check(v.AlreadyInstalled && v.PackageVersion == "v", "already: a refusal of an installed version says so");
        Check(!V("already", 0, "result.already", false, ",\"action\":\"already\"").AlreadyInstalled, "already: the already result has its own title");
        Check(!V("refused", 2, "result.preflight-refused", false, ",\"action\":\"install\"").AlreadyInstalled, "already: not for an install");
        Check(Strings.Has("result.already-installed"), "already: result.already-installed has words");

        // A warning does not change what the screen is: the driver is installed and the restart is offered. Each id
        // gives one line; an id newer than the window gives the general words, once.
        v = V("restart-required", 3010, "result.installed-restart", true, ",\"warnings\":[\"efi-stage.not-staged\"]");
        Check(v.Kind == ViewKind.Restart && v.OfferRestart && v.WarningTextIds().SequenceEqual(new[] { "warning.efi-stage.not-staged" }), "warnings: the EFI step that did not complete gives its line on the restart screen");
        Check(V("completed", 0, "result.dry-run-complete", false, ",\"warnings\":[\"x.future\",\"y.future\"]").WarningTextIds().SequenceEqual(new[] { "warning.other" }), "warnings: unknown ids give the general words once");
        Check(!V("verified", 0, "result.verified", false).WarningTextIds().Any(), "warnings: a result without warnings gives no line");
    }

    static string Rails(RailState[] s) { return string.Join(",", s.Select(x => x.ToString())); }

    static void RailSteps()
    {
        var refused = V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"lab-install.present\"]");
        Equal("Done,Failed,Pending,Pending,Pending", Rails(Rail.States(5, 4, refused, "plan")), "rail: a refusal at Check (gui-L4 trials)");
        Equal("Done,Done,Done,Failed,Pending", Rails(Rail.States(5, 4, V("failed", 6, "result.step-failed", true), "install")), "rail: a failure during Install");
        Equal("Done,Done,Done,Current,Pending", Rails(Rail.States(5, 4, V("cancelled", 8, "result.cancelled", false), "install")), "rail: a cancel during Install is current, not failed");
        Equal("Done,Done,Done,Done,Current", Rails(Rail.States(5, 4, V("verified", 0, "result.verified", false), "install")), "rail: success at Finish");
        Equal("Done,Failed,Pending", Rails(Rail.States(3, 2, V("refused", 2, "result.prepare-destination", false), "prepare")), "rail: a prepare refusal");
        Equal("Done,Done,Current,Pending,Pending", Rails(Rail.States(5, 2, null, "plan")), "rail: the Review screen");
        Equal("Done,Failed,Pending,Pending,Pending", Rails(Rail.States(5, 4, ResultView.For(null, new EngineRun(Id)), "plan")), "rail: a plan without a result");
        foreach (var id in new[] { "rail.done", "rail.failed", "rail.current", "check.mark.ok", "check.mark.warn", "check.mark.fail", "guide.checking" }) Check(Strings.Has(id), id + " has words");
        // The words of the window frame and of the screens the new layout added: the title bar glyphs, the three
        // promises of the welcome screen, the count of checks that need attention and the elapsed time of a run.
        foreach (var id in new[] { "ui.minimise", "ui.close-window", "welcome.promise.driver", "welcome.promise.shown", "welcome.promise.offline", "plan.checks.attention", "working.elapsed" })
            Check(Strings.Has(id), id + " has words");
        Check(Strings.In("en", "plan.checks.attention", 2).Contains("2"), "the count of checks that need attention reaches the sentence");
        Check(Strings.In("en", "working.elapsed", "1:05").Contains("1:05"), "the elapsed time reaches the sentence");
    }

    static void Settings()
    {
        var plan = new SettingsPlan();
        plan.Rows.Add(new SettingRow { Group = "parameters", Name = "DpmMaxMHz", Decision = "kept", Current = 1700, Value = 1500 });
        plan.Rows.Add(new SettingRow { Group = "parameters", Name = "CuMode", Decision = "kept", Current = 40 });
        plan.Rows.Add(new SettingRow { Group = "parameters", Name = "DpmMode", Decision = "set", Value = 0 });
        plan.Rows.Add(new SettingRow { Group = "desktop_router", Name = "DwmForceCpu", Decision = "same", Current = 1, Value = 1 });
        plan.Rows.Add(new SettingRow { Group = "d3d12:witcher3.exe", Name = "Experiment", Decision = "update", Value = "a,b" });
        plan.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableMmio", Decision = "same", Value = 1 });
        plan.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableFullWddm", Decision = "update", Value = 2 });
        plan.Rows.Add(new SettingRow { Group = "app_router", Name = "Mode", Decision = "update", Current = "allowlist", Value = "gpu-default" });
        plan.Rows.Add(new SettingRow { Group = "app_router", Name = "Allow", Decision = "same", Value = "dxdiag.exe" });
        var lines = SettingsView.Lines(plan);
        Equal(7, lines.Count, "settings: six named lines and one for the rest");
        var text = string.Join("\n", lines.Select(l => Strings.In("en", l.TextId, l.Args) + (l.DecisionId != null ? ": " + Strings.In("en", l.DecisionId) : "")));
        Check(text.Contains("Graphics clock limit: 1700 MHz: your value is kept"), "settings: a kept value shows the user's value");
        Check(text.Contains("Automatic graphics clock: off") && text.Contains("Graphics cores: 40") && text.Contains("processor (safe mode)") && text.Contains("witcher3.exe"), "settings: the named settings in plain words");
        Check(text.Contains("3 other driver settings, 1 of them new or changed"), "settings: the rest counted");
        Check(text.Contains("Direct3D 11 and 10.1 games and apps drawn by the graphics chip") && !text.Contains("gpu-default"), "settings: the D3D11 route of tester.11 in plain words (GPU, Windows' own apps on the processor)");
        // BD-077: the graphics cores carry a driver closure of their own, and the window says what happened to
        // them, not "switched off".
        var cores = new SettingsPlan();
        cores.Rows.Add(new SettingRow { Group = "parameters", Name = "CuMode", Decision = "driver-closed", Current = 24, Value = 40 });
        var coresLine = SettingsView.Lines(cores)[0];
        Equal("settings.decision.cores-driver-closed", coresLine.DecisionId, "settings: the cores have their own closure words");
        Check(Strings.In("en", coresLine.TextId, coresLine.Args) == "Graphics cores: 24" &&
            Strings.In("en", coresLine.DecisionId).Contains("the driver went back to this number itself"), "settings: the closed cores show the number the driver left");
        cores.Rows[0].Decision = "reopened";
        coresLine = SettingsView.Lines(cores)[0];
        Equal("settings.decision.cores-reopened", coresLine.DecisionId, "settings: a repair of the cores says so");
        Equal("Graphics cores: 40", Strings.In("en", coresLine.TextId, coresLine.Args), "settings: a repair shows the number of the release");
        var old = new SettingsPlan();
        old.Rows.Add(new SettingRow { Group = "app_router", Name = "Mode", Decision = "kept", Current = "allowlist", Value = "gpu-default" });
        Check(SettingsView.Lines(old)[0].TextId == "settings.d3d11.listed", "settings: a kept allowlist route says so");
        Check(!Regex.IsMatch(text, "Dpm|Enable|Dwm|Experiment|parameters"), "settings: no registry names in the window");
        foreach (var d in new[] { "set", "same", "update", "kept", "command", "reopened", "driver-closed" }) Check(Strings.Has("settings.decision." + d), "settings: decision " + d + " has words");
        // BD-069: a switch the driver closed itself is the driver's act, not the user's choice, and this install
        // changes nothing by keeping it. A repair sets it back. The closed desktop path gets a line of its own,
        // because the user has to read there why the desktop stays on the processor and what sets it back.
        var closed = new SettingsPlan();
        closed.Rows.Add(new SettingRow { Group = "parameters", Name = "DpmMode", Decision = "driver-closed", Current = 0, Value = 0, Default = 1 });
        closed.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableGpuPresentBlit", Decision = "driver-closed", Current = 0, Value = 0, Default = 1 });
        closed.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableCddDwmInterop", Decision = "driver-closed", Current = 0, Value = 0, Default = 1 });
        closed.Rows.Add(new SettingRow { Group = "desktop_router", Name = "DwmForceCpu", Decision = "same", Current = 0, Value = 0 });
        var closedLines = SettingsView.Lines(closed);
        var closedText = string.Join("\n", closedLines.Select(l => Strings.In("en", l.TextId, l.Args) + (l.DecisionId != null ? ": " + Strings.In("en", l.DecisionId) : "")));
        Check(closedText.Contains("Automatic graphics clock: off: switched off by the driver. A repair sets it back"), "settings: a driver closure is reported as the driver's own act");
        Check(closedText.Contains("Desktop on the graphics chip: switched off by the driver. A repair sets it back"), "settings: a closed desktop path is named, with the repair as its remedy");
        Check(closedText.Contains("Desktop drawn by the processor until the driver draws it again") && !closedText.Contains("Desktop drawn by the graphics chip"), "settings: a closed desktop path does not promise the graphics chip");
        Equal(3, closedLines.Count, "settings: the two switches of the desktop path make one line, and none is left for the rest");
        Check(!Regex.IsMatch(closedText, "Dpm|Enable|Dwm|Interop|parameters"), "settings: no registry names in a closure line");
        var reopened = new SettingsPlan();
        reopened.Rows.Add(new SettingRow { Group = "parameters", Name = "DpmMode", Decision = "reopened", Current = 0, Value = 1, Default = 1 });
        reopened.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableCddDwmInterop", Decision = "reopened", Current = 0, Value = 1, Default = 1 });
        reopened.Rows.Add(new SettingRow { Group = "desktop_router", Name = "DwmForceCpu", Decision = "same", Current = 0, Value = 0 });
        var reopenedText = string.Join("\n", SettingsView.Lines(reopened).Select(l => Strings.In("en", l.TextId, l.Args) + (l.DecisionId != null ? ": " + Strings.In("en", l.DecisionId) : "")));
        Check(reopenedText.Contains("Automatic graphics clock: on: set back by this repair"), "settings: a repair reports the value it sets back");
        Check(reopenedText.Contains("Desktop on the graphics chip: set back by this repair") && reopenedText.Contains("Desktop drawn by the graphics chip"), "settings: a reopened desktop path says so, and the desktop line promises the graphics chip again");
        // A switch of the desktop path that nobody closed stays among the other settings, as before.
        var open = new SettingsPlan();
        open.Rows.Add(new SettingRow { Group = "parameters", Name = "EnableGpuPresentBlit", Decision = "same", Current = 1, Value = 1 });
        var openLines = SettingsView.Lines(open);
        Equal(1, openLines.Count, "settings: an open desktop path adds no line of its own");
        Check(openLines[0].TextId == "settings.other", "settings: an untouched switch of the desktop path is counted among the rest");
    }

    static void Notes(string repo)
    {
        var md = "# amdgpu-wddm 1\n\nIntro text.\n\n## New\n\n- One `thing`\n  continued here.\n- **Two**\n\n## Fixed\n\n## Known issues\n\n## Settings affected\n";
        var plain = ReleaseNotes.Plain(md);
        Check(plain.Contains("\u2022 One thing continued here.") && plain.Contains("\u2022 Two") && !plain.Contains("#") && !plain.Contains("`"), "notes: plain text with bullets");
        Equal(0, ReleaseNotes.MissingSections(md).Count, "notes: the four sections found");
        Equal("Known issues", ReleaseNotes.MissingSections("## New\n## Fixed\n## Settings affected").Single(), "notes: a missing section named");
        var real = Directory.GetFiles(Path.Combine(repo, "docs", "testing", "release-notes"), "*.md");
        Check(real.Length > 0, "notes: release notes in the repository");
        foreach (var f in real) Equal(0, ReleaseNotes.MissingSections(File.ReadAllText(f)).Count, "notes: " + Path.GetFileName(f) + " has the four sections");
        // The window draws the notes as blocks, so the page shows headings, bullets and paragraphs, not a raw file.
        var blocks = NotesDoc.Parse(md);
        Equal(NoteKind.Title, blocks[0].Kind, "notes: the first heading is the title of the notes");
        Equal("amdgpu-wddm 1", blocks[0].Text, "notes: the title text");
        Equal(NoteKind.Paragraph, blocks[1].Kind, "notes: the text under the title is a paragraph");
        Equal(NoteKind.Heading, blocks[2].Kind, "notes: a section heading");
        var bullets = blocks.Where(b => b.Kind == NoteKind.Bullet).ToList();
        Equal(2, bullets.Count, "notes: the bullets of the section");
        Equal("One thing continued here.", bullets[0].Text, "notes: a bullet joins its wrapped line");
        Check(bullets.All(b => !b.Text.Contains("`") && !b.Text.Contains("*")), "notes: code marks and emphasis are gone");
        Check(blocks.All(b => !b.Text.StartsWith("#", StringComparison.Ordinal)), "notes: no heading marks in the text");
        Equal(0, NotesDoc.Parse(null).Count, "notes: no notes, no blocks");

        var dir = Path.Combine(Path.GetTempPath(), "amdgpu-wddm-setup-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            File.WriteAllText(Path.Combine(dir, "RELEASE-NOTES.md"), md);
            var n = ReleaseNotes.Load(dir, "ja");
            Check(n.EnglishFallback && n.Language == "en", "C16: no Japanese notes: English, labelled");
            Check(n.Source == md && NotesDoc.Parse(n.Source).Count == blocks.Count, "notes: the window gets the notes as they are written, for its own blocks");
            File.WriteAllText(Path.Combine(dir, "RELEASE-NOTES.ja.md"), "## New\n- x\n");
            n = ReleaseNotes.Load(dir, "ja");
            Check(!n.EnglishFallback && n.Language == "ja", "C16: a localized notes file is used");
            Check(!ReleaseNotes.Load(dir, "en").EnglishFallback, "C16: English is not labelled in English");
        }
        finally { Directory.Delete(dir, true); }
    }

    static void Prepared()
    {
        var dir = Path.Combine(Path.GetTempPath(), "amdgpu-wddm-setup-test-" + Guid.NewGuid().ToString("N"));
        string version;
        Equal("folder.missing", PreparedFolder.Check(dir, out version), "prepared: a missing folder");
        Directory.CreateDirectory(Path.Combine(dir, "installer"));
        try
        {
            Equal("folder.not-prepared", PreparedFolder.Check(dir, out version), "prepared: a folder without offline-set.json");
            File.WriteAllText(Path.Combine(dir, "offline-set.json"), "{\"schema\":\"amdgpu-wddm.offline-set/9\"}");
            Equal("folder.unknown", PreparedFolder.Check(dir, out version), "prepared: an unknown schema");
            File.WriteAllText(Path.Combine(dir, "offline-set.json"), "{\"schema\":\"" + PreparedFolder.Schema + "\",\"version\":\"0.7.199\"}");
            Equal("folder.incomplete", PreparedFolder.Check(dir, out version), "prepared: without its installer");
            File.WriteAllText(Path.Combine(dir, "manifest.json"), "{}");
            File.WriteAllText(Path.Combine(dir, "installer", "install.ps1"), "");
            Check(PreparedFolder.Check(dir, out version) == null && version == "0.7.199", "prepared: a complete folder and its version");
            foreach (var id in new[] { "folder.missing", "folder.not-prepared", "folder.unknown", "folder.incomplete" }) Check(Strings.Has(id), id + " has words");
        }
        finally { Directory.Delete(dir, true); }
    }

    static void Guide()
    {
        Equal(SetupCause.InstallStopped, SetupGuide.Pick(new[] { SetupCause.Welcome, SetupCause.PendingRestart, SetupCause.InstallStopped }), "guide: a problem wins");
        Equal(SetupCause.PendingRestart, SetupGuide.Pick(new[] { SetupCause.UpgradeDone, SetupCause.WorkInProgress, SetupCause.PendingRestart }), "guide: a pending restart wins over work and done");
        Equal(SetupCause.InstallStopped, SetupGuide.Pick(new[] { SetupCause.VerificationFailed, SetupCause.InstallStopped }), "guide: inside rank 1 the plan's order");
        Equal("07-hopeful", SetupGuide.Expression(SetupCause.PendingRestart), "guide: expression of a pending restart");
        foreach (SetupCause c in Enum.GetValues(typeof(SetupCause))) Check(Strings.Has(SetupGuide.TextId(c)), "guide: " + c + " has words");
        // The Working screen's two tips take turns; every other cause keeps its one tip whatever the turn.
        Equal("guide.work-in-progress", SetupGuide.TipId(SetupCause.WorkInProgress, 0), "guide: the first turn of the Working screen is the working tip");
        Equal(SetupGuide.NameTipId, SetupGuide.TipId(SetupCause.WorkInProgress, 1), "guide: the second turn is the name of Nagi");
        Equal("guide.work-in-progress", SetupGuide.TipId(SetupCause.WorkInProgress, 2), "guide: and then the working tip again");
        foreach (SetupCause c in Enum.GetValues(typeof(SetupCause)))
            if (c != SetupCause.WorkInProgress) Equal(SetupGuide.TextId(c), SetupGuide.TipId(c, 1), "guide: " + c + " has one tip");
        Check(Strings.Has(SetupGuide.NameTipId) && SetupGuide.TipSeconds == 15, "guide: the name tip has words and turns every 15 s");
        Check(Strings.In("en", "checking.body").Contains("up to a minute") && Strings.In("en", "guide.checking").Contains("up to a minute"), "guide: the Checking page and its tip give the same time");
        // The art the build embeds: every expression a cause can ask for, and nothing else. build.ps1 reads the line
        // below and embeds exactly these, so an expression that a new cause introduces is embedded by that alone.
        foreach (SetupCause c in Enum.GetValues(typeof(SetupCause)))
            Check(SetupGuide.ArtExpressions.Contains(SetupGuide.Expression(c)), "guide: the art of " + c + " (" + SetupGuide.Expression(c) + ") is embedded");
        foreach (var e in SetupGuide.ArtExpressions)
            Check(Enum.GetValues(typeof(SetupCause)).Cast<SetupCause>().Any(c => SetupGuide.Expression(c) == e), "guide: no expression is embedded that no cause asks for (" + e + ")");
        Console.WriteLine("guide art expressions: " + string.Join(" ", SetupGuide.ArtExpressions));
        // The picture never grows past 1.25 times the @256 art, at any screen scale, and the welcome panel gives her
        // more room than the other screens.
        foreach (var scale in new[] { 1f, 1.25f, 1.5f, 2f })
        {
            Check(SetupGuide.ArtBox(scale, true) <= SetupGuide.MaxArtPixels && SetupGuide.ArtBox(scale, false) <= SetupGuide.MaxArtPixels, "guide: the art stays within 1.25 x @256 at scale " + scale);
            Check(SetupGuide.ArtBox(scale, true) >= SetupGuide.ArtBox(scale, false), "guide: the welcome panel is not smaller at scale " + scale);
            Equal(256, SetupGuide.ArtSize(scale), "guide: the @256 art fills the slot at scale " + scale);
            Check(SetupGuide.ArtBox(scale, false) > 128, "guide: the smallest slot is larger than the @128 picture at scale " + scale + ", so only the @256 art is embedded");
        }
        Equal(SetupGuide.MaxArtPixels, SetupGuide.ArtBox(4f, true), "guide: a very large screen still draws the art at 1.25 x @256");
    }

    // The help card of Smart App Control (HelpCards.cs): a card for each of its check ids, words for everything it
    // names in the six languages, at most three pictures, the refusal before the notes, and the pictures the build
    // embeds, printed for build.ps1 as the guide art is.
    static void HelpCardTests()
    {
        foreach (var id in HelpCards.CheckIds)
        {
            var c = HelpCards.For(id);
            Check(c != null && c.CheckId == id, "help: " + id + " has a card");
            if (c == null) continue;
            Check(Strings.Has("check." + id), "help: check." + id + " has words");
            foreach (var s in HelpCards.StringIds(c)) Check(Strings.Has(s), "help: " + id + " names " + s + ", which has words");
            Check(c.Images.Count() <= HelpCards.MaxImages, "help: " + id + " shows at most " + HelpCards.MaxImages + " pictures (" + c.Images.Count() + ")");
            Check(c.Steps.Length >= 3 && c.Steps.Last().Image == null, "help: " + id + " ends with the step back to this window, without a picture");
            Equal("windowsdefender://smartapp", c.ActionUri, "help: " + id + " opens Windows Security on its Smart App Control page");
            Check(Strings.Has(c.ActionId) && Strings.In("en", c.ActionId) == "Open Smart App Control settings", "help: the button of " + id + " says what it opens");
            // The steps of the measured way (26100): the page, Off, the question of Windows and the administrator
            // prompt, the page with Off selected. The pictures are the ones of the guide.
            Equal("help.sac.step.open help.sac.step.off help.sac.step.confirm help.sac.step.done", string.Join(" ", c.Steps.Take(4).Select(s => s.TextId)), "help: " + id + " walks the measured steps in order");
            Equal("sac-3-settings.png sac-4-confirm.png sac-5-off.png", string.Join(" ", c.Images), "help: " + id + " shows the page, the question and the result");
        }
        // The words of the question and its answer are the ones Windows shows, and the note states the measured
        // consequence without a hedge.
        Check(Strings.In("en", "help.sac.step.confirm").Contains("\"Are you sure?\"") && Strings.In("en", "help.sac.step.confirm").Contains("\"Yes, I'm sure\""), "help: the confirm step quotes the question and the button of Windows");
        Check(Strings.In("en", "help.sac.note").Contains("reset this PC from the Windows recovery options") && !Strings.In("en", "help.sac.note").Contains("some versions"), "help: the note states the reset of Windows without a hedge");
        // The check line above the card says what Windows blocks; the card's body does not repeat it.
        Check(Strings.In("en", "check.smartappcontrol.not-off").Contains("Windows blocks this setup program and the programs of the graphics driver"), "help: a change that did not hold says what Windows blocks");
        Check(!Strings.In("en", "help.sac.not-off.body").Contains("programs of the graphics driver"), "help: help.sac.not-off.body does not repeat the check line");
        // The refusal ends with Try again, the note of an unread state with going on: the button each screen has.
        Equal("help.sac.step.retry", HelpCards.For("smartappcontrol.not-off").Steps.Last().TextId, "help: the refusal's last step is Try again");
        Check(Strings.In("en", "help.sac.step.retry").Contains(Strings.In("en", "result.retry")), "help: the refusal's last step names the Try again button by its own words");
        Equal("help.sac.step.install", HelpCards.For("smartappcontrol.unknown").Steps.Last().TextId, "help: an unread state's last step is to go on");
        Check(Strings.In("en", "help.sac.step.open").Contains(Strings.In("en", "help.sac.open")), "help: the first step names the button by its own words");
        Equal("smartappcontrol.not-off", HelpCards.ForChecks(new[] { "space.low", "smartappcontrol.unknown", "smartappcontrol.not-off" }).CheckId, "help: one card for a screen, the refusal first");
        Equal("smartappcontrol.unknown", HelpCards.ForChecks(new[] { "bitlocker.unknown", "smartappcontrol.unknown" }).CheckId, "help: the plan screen's note has its card");
        Check(HelpCards.ForChecks(new[] { "secureboot.on", "gpu.missing" }) == null, "help: no card for checks without one");
        Check(HelpCards.ForChecks(null) == null && HelpCards.For("smartappcontrol.off") == null, "help: no card for nothing, or for Smart App Control off");
        // Smart App Control on or in evaluation mode: the install turns it off. The plan states
        // it as information in plain words, with no card and no question, and the check line says so.
        foreach (var id in InstallFlow.SmartAppControlOffChecks)
        {
            Check(HelpCards.For(id) == null && HelpCards.ForChecks(new[] { id }) == null, "sac off: " + id + " has no help card");
            Check(Strings.In("en", "check." + id).Contains("Setup turns it off before it installs the driver"), "sac off: check." + id + " says that setup turns it off");
        }
        Equal("Smart App Control will be turned off. Windows can turn it back on only by a reset of the system.", Strings.In("en", "plan.change.smartappcontrol"), "sac off: the plan line is the owner's sentence");
        foreach (var lang in Strings.Languages)
            Check(Strings.In(lang, "plan.change.smartappcontrol") != Strings.In("en", "plan.change.smartappcontrol") || lang == "en", "sac off: the plan line has its own words in " + lang);
        Check(InstallFlow.PlanChangeIds(true, "off", true).SequenceEqual(new[] { "plan.change.smartappcontrol", "plan.change.test-mode" }), "sac off: the plan states the turn-off first, the first change of the run");
        Check(InstallFlow.PlanChangeIds(false, "on", true).SequenceEqual(new[] { "plan.change.smartappcontrol", "plan.change.test-mode.on" }), "sac off: the line also comes with test mode on");
        Check(!InstallFlow.PlanChangeIds(true, "off").Contains("plan.change.smartappcontrol"), "sac off: a PC with Smart App Control off reads no line about it");
        // Every picture is a PNG under the build's size limits, and the ones a card cannot do without are named.
        Check(HelpCards.Images.All(i => Regex.IsMatch(i, @"^[a-z0-9-]+\.png$")), "help: picture names are plain PNG names");
        Check(HelpCards.RequiredImages.All(i => HelpCards.Images.Contains(i)) && HelpCards.RequiredImages.Any(), "help: the required pictures are pictures of a card");
        Equal("help.sac-3-settings.png", HelpCards.Resource("sac-3-settings.png"), "help: the resource name of a picture");
        Check(HelpCards.ShotWidth * 3 / 2 <= HelpCards.ImagePixels, "help: the embedded width is enough for 150 % scaling");
        Console.WriteLine("help images: " + string.Join(" ", HelpCards.Images));
        Console.WriteLine("help images required: " + string.Join(" ", HelpCards.RequiredImages));
        Console.WriteLine("help image limits: " + HelpCards.ImagePixels + " " + HelpCards.ImageBytes);
    }

    // setup.exe --apply (ApplyUpdate.cs, docs/design/self-update.md): the arguments, the script it runs, the result of
    // installer\apply.ps1 and its words. Every message id and refusal reason the engine can write has words in the four
    // languages; a result that is not the engine's own, or names an id with no words, reads as a failed update.
    static void ApplyTests(string repo)
    {
        var a = SetupArgs.Parse(new[] { "--apply", @"C:\Users\x\AppData\Local\amdgpu-wddm\update\0.7.216.110-tester.38", "--wait-pid", "4242" });
        Check(a.Error == null && a.Mode == "apply" && a.WaitPid == 4242 && a.UpdateDir.EndsWith("tester.38", StringComparison.Ordinal) && !a.Headless, "apply args: --apply <dir> --wait-pid <n>");
        Check(SetupArgs.Parse(new[] { "--apply" }).Error != null, "apply args: --apply needs a folder");
        Check(SetupArgs.Parse(new[] { "--apply", @"relative\dir" }).Error != null, "apply args: a relative folder is refused");
        Check(SetupArgs.Parse(new[] { "--wait-pid", "12" }).Error != null, "apply args: --wait-pid only with --apply");
        Check(SetupArgs.Parse(new[] { "--apply", @"C:\u", "--wait-pid", "-3" }).Error != null, "apply args: a bad process id is refused");
        Check(SetupArgs.Parse(new[] { "--apply", @"C:\u", "--repair" }).Error != null, "apply args: --apply and --repair together are refused");
        Check(SetupArgs.Parse(new[] { "--apply", @"C:\u", "--dry-run" }).Error != null, "apply args: --apply takes no --dry-run");

        // The script: --package first, then the package root beside a kept repair set's setup.exe, then the unpacked release.
        var have = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { @"D:\rel\files\installer\apply.ps1", @"P:\set\installer\apply.ps1" };
        Equal(@"D:\rel\files\installer\apply.ps1", ApplyUpdate.FindScript(@"D:\rel", null, have.Contains), "apply script: the unpacked release");
        Equal(@"P:\set\installer\apply.ps1", ApplyUpdate.FindScript(@"P:\set", null, have.Contains), "apply script: a kept repair set");
        Equal(@"P:\set\installer\apply.ps1", ApplyUpdate.FindScript(@"D:\rel", @"P:\set", have.Contains), "apply script: --package first");
        Equal<string>(null, ApplyUpdate.FindScript(@"E:\none", null, have.Contains), "apply script: none");
        var args = ApplyUpdate.EngineArguments(@"C:\Program Data\a.ps1", @"C:\u d", @"C:\r.json");
        Check(args.StartsWith("-NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"C:\\Program Data\\a.ps1\"", StringComparison.Ordinal) &&
            args.Contains("-UpdateDir \"C:\\u d\"") && args.EndsWith("-ResultFile C:\\r.json", StringComparison.Ordinal), "apply engine arguments: " + args);

        // The result file.
        var r = ApplyUpdate.ParseResult("{\"schema\":\"nagi.apply-result/1\",\"outcome\":\"handoff\",\"message\":\"apply.driver-handoff\",\"restart\":true," +
            "\"handoff_setup\":\"C:\\\\ProgramData\\\\amdgpu-wddm\\\\update\\\\driver\\\\0.7.216.110-tester.38\\\\amdgpu-wddm-tester-0.7.216.110-tester.38\\\\setup.exe\"}");
        Check(r != null && r.Outcome == "handoff" && r.Restart && ApplyUpdate.ExitCodeOf(r) == 0, "apply result: a driver handoff");
        Check(ApplyUpdate.HandoffAllowed(r, @"C:\ProgramData\amdgpu-wddm\update"), "apply result: the handoff setup under the update folder is started");
        Check(!ApplyUpdate.HandoffAllowed(r, @"C:\ProgramData\elsewhere"), "apply result negative control: a handoff setup outside the update folder is not started");
        var evil = ApplyUpdate.ParseResult("{\"schema\":\"nagi.apply-result/1\",\"outcome\":\"handoff\",\"handoff_setup\":\"C:\\\\ProgramData\\\\amdgpu-wddm\\\\update\\\\driver\\\\..\\\\..\\\\x\\\\setup.exe\"}");
        Check(evil != null && !ApplyUpdate.HandoffAllowed(evil, @"C:\ProgramData\amdgpu-wddm\update"), "apply result negative control: a handoff setup that climbs out of the update folder is not started");
        Equal<ApplyResult>(null, ApplyUpdate.ParseResult("{\"schema\":\"nagi.apply-result/2\",\"outcome\":\"applied\"}"), "apply result: another schema is no result");
        Equal<ApplyResult>(null, ApplyUpdate.ParseResult("{\"schema\":\"nagi.apply-result/1\",\"outcome\":\"installed\"}"), "apply result: an unknown outcome is no result");
        Equal<ApplyResult>(null, ApplyUpdate.ParseResult("not json"), "apply result: not JSON is no result");
        Equal(6, ApplyUpdate.ExitCodeOf(null), "apply result: no result is a failed update");
        Equal("apply.failed", ApplyUpdate.MessageOf(null), "apply words: no result reads as a failed update");
        Equal("apply.failed", ApplyUpdate.MessageOf(new ApplyResult { Outcome = "refused", MessageId = "apply.refused-nonsense" }), "apply words: an id without words reads as a failed update");
        Equal("apply.failed", ApplyUpdate.MessageOf(new ApplyResult { Outcome = "refused", MessageId = "result.verified" }), "apply words: an id of another family reads as a failed update");
        Equal("apply.busy", ApplyUpdate.MessageOf(new ApplyResult { Outcome = "refused", MessageId = "apply.busy" }), "apply words: an id with words is used");
        foreach (var o in new[] { "refused", "rolled-back", "failed", "applied", "up-to-date" })
            Equal(o == "refused" ? 2 : o == "rolled-back" ? 3 : o == "failed" ? 6 : 0, ApplyUpdate.ExitCodeOf(new ApplyResult { Outcome = o }), "apply exit code of " + o);

        // Every id the engine writes has words in every language, and no internals: the literal ids of apply.ps1 and
        // apply.refused-<reason> for each refusal reason of the plan (nagi-update.ps1).
        var dir = Path.Combine(repo, "tools", "release", "installer");
        var apply = File.ReadAllText(Path.Combine(dir, "apply.ps1"));
        var lib = File.ReadAllText(Path.Combine(dir, "nagi-update.ps1"));
        var ids = new HashSet<string>(Regex.Matches(apply, @"'(apply\.[a-z-]+)'").Cast<Match>().Select(m => m.Groups[1].Value));
        Check(apply.Contains("\"apply.refused-$($plan.reason)\""), "apply words: apply.ps1 names a refusal by the plan's reason");
        foreach (Match m in Regex.Matches(lib, @"Plan 'refused' '([a-z-]+)'")) ids.Add("apply.refused-" + m.Groups[1].Value);
        Check(ids.Count >= 10, "apply words: ids found in the engine (" + ids.Count + ")");
        foreach (var id in ids.Concat(new[] { "apply.working" }))
            foreach (var lang in Strings.Languages)
                foreach (var part in new[] { ".title", ".body" })
                {
                    var text = Strings.In(lang, id + part);
                    Check(!string.IsNullOrEmpty(text) && !text.StartsWith("[", StringComparison.Ordinal), "apply words: " + lang + " " + id + part);
                    Check(NoInternals.Find(text).Count == 0, "apply words: G-NOINT " + lang + " " + id + part);
                }
    }

    static void Arguments()
    {
        Check(!SetupArgs.Parse(new string[0]).ApplySystemTuning, "tuning: absent is not consent");
        Check(SetupArgs.Parse(new[] { "--apply-system-tuning" }).ApplySystemTuning, "tuning: explicit opt-in");
        Equal(0, SetupArgs.TuningArguments(null).Length, "tuning: continuation retains saved choice");
        Equal("-ApplySystemTuning", SetupArgs.TuningArguments(true)[0], "tuning: selected argument");
        Equal("-SkipSystemTuning", SetupArgs.TuningArguments(false)[0], "tuning: explicit deselection overrides resume");
        Equal("welcome", SetupArgs.Parse(new string[0]).Mode, "args: none = welcome");
        Equal("continue", SetupArgs.Parse(new[] { "--continue" }).Mode, "args: --continue");
        var a = SetupArgs.Parse(new[] { "--repair", "--package", @"C:\x y" });
        Check(a.Mode == "repair" && a.Package == @"C:\x y" && a.Error == null, "args: --repair --package");
        Check(SetupArgs.Parse(new[] { "--repair", "--continue" }).Error != null, "args: two modes refused");
        Check(SetupArgs.Parse(new[] { "--bogus" }).Error != null, "args: unknown refused");
        Check(SetupArgs.Parse(new[] { "--continue", "--dry-run" }).Error != null, "args: --dry-run only for welcome or repair");
        a = SetupArgs.Parse(new[] { "--smoke-render", "d", "1.5", "ja", "--text-scale", "1.5" });
        Check(a.Mode == "smoke-render" && a.Scale == 1.5f && a.Language == "ja" && a.TextScale == 1.5f && a.Error == null, "args: --smoke-render");
        Check(SetupArgs.Parse(new[] { "--smoke-render", "d", "1", "xx" }).Error != null, "args: unknown language refused");
        a = SetupArgs.Parse(new[] { "--smoke-engine", "p", "o", "--cancel", "--", "-DryRun", "-FirmwareDir", "f" });
        Check(a.Mode == "smoke-engine" && a.Cancel && a.EngineArgs.SequenceEqual(new[] { "-DryRun", "-FirmwareDir", "f" }), "args: --smoke-engine with engine arguments");
        Check(SetupArgs.Parse(new[] { "--", "-Force" }).Error != null, "args: engine arguments refused for the window");
        a = SetupArgs.Parse(new[] { "--smoke-render", "d", "1", "en", "--work-area", "800x600" });
        Check(a.WorkWidth == 800 && a.WorkHeight == 600 && a.Error == null, "args: --work-area 800x600");
        foreach (var bad in new[] { "800", "800x", "x600", "0x600", "800x0", "100x100", "abcxdef", "99999x600" })
            Check(SetupArgs.Parse(new[] { "--smoke-render", "d", "1", "en", "--work-area", bad }).Error != null, "args: --work-area refuses " + bad);
        Check(SetupArgs.Parse(new[] { "--repair", "--work-area", "800x600" }).Error != null, "args: --work-area only with --smoke-render");
    }

    // The rule: on a 1024x768 or 800x600 working area, and on every smaller one, the guide
    // character and the whole right-hand panel she sits in do not show (GitHub #38: on the tester's 800x600 screen the
    // panel covered the text of the screen). The screen comes in through the rule's arguments, so these cases never
    // read the screen this test runs on; the window's own side of it is a render finding (--smoke-render G-SMALL, at
    // the same five working areas).
    static void SmallScreens()
    {
        foreach (var c in new[] {
                new { W = 800, H = 600, Small = true },
                new { W = 1024, H = 768, Small = true },
                new { W = 1280, H = 720, Small = true },       // 720 high: under the 768 of the rule
                new { W = 1366, H = 768, Small = true },       // exactly 768 high
                new { W = 1920, H = 1080, Small = false },
                new { W = 640, H = 480, Small = true },
                new { W = 1024, H = 1200, Small = true },      // exactly 1024 wide
                new { W = 1025, H = 769, Small = false } })    // one pixel over the rule in both directions
            Check(SmallScreen.Is(c.W, c.H) == c.Small, "small screen: " + c.W + "x" + c.H + " is " + (c.Small ? "small" : "not small"));
        Check(!SmallScreen.Is(0, 0) && !SmallScreen.Is(-1, 600) && !SmallScreen.Is(800, 0),
            "small screen: a working area that is not known is not small, so the panel stays where it was");
        // Logical units, not device pixels: the same monitor is a small screen at a large text size.
        Check(!SmallScreen.IsDevice(1920, 1032, 1f), "small screen: 1920x1032 at 100 % is not small");
        Check(SmallScreen.IsDevice(1920, 1032, 1.5f), "small screen: 1920x1032 at 150 % is 1280x688 logical, which is small");
        Check(SmallScreen.IsDevice(1600, 1200, 2f), "small screen: 1600x1200 at 200 % is 800x600 logical, which is small");
        Check(SmallScreen.IsDevice(2048, 1536, 2f), "small screen: 2048x1536 at 200 % is 1024x768 logical, which is small");
        Check(!SmallScreen.IsDevice(2100, 1600, 2f), "small screen: 2100x1600 at 200 % is 1050x800 logical, which is not small");
        Check(!SmallScreen.IsDevice(1920, 1080, 0f), "small screen: a scale that is not known decides nothing");
        Equal(1024, SmallScreen.MaxWidth, "small screen: the width of the rule");
        Equal(768, SmallScreen.MaxHeight, "small screen: the height of the rule");
    }

    // The instruction: the installer asks the user for nothing. No test-mode check box, no
    // BitLocker option buttons, no Install button that waits for an answer, and no "type YES" on the command line.
    // Pressing Install is the consent. These cases hold the rules of InstallFlow.cs, the words of the four tables,
    // and the absence of the words the removed controls used. The window's own side of it is a render finding
    // (--smoke-render G-CONSENT), and the engine's side is tools/release/test-engine-units.ps1.
    static void NoConfirmations(string repo)
    {
        // Every run carries the switches that used to carry the answers, so an older engine asks nothing either.
        Check(InstallFlow.ConsentArguments(null).SequenceEqual(new[] { "-AcceptTestSigning" }),
            "no confirmations: a PC without BitLocker protection installs with the test-signing switch alone");
        foreach (var state in new[] { "off", "suspended", "unknown", "", null })
            Check(!InstallFlow.ConsentArguments(state).Contains("-BitLocker"),
                "no confirmations: BitLocker state '" + (state ?? "null") + "' is not suspended");
        Check(InstallFlow.ConsentArguments("on").SequenceEqual(new[] { "-AcceptTestSigning", "-BitLocker", "Suspend" }),
            "no confirmations: protection that is on is suspended for the restarts, without being asked about");
        Check(InstallFlow.SuspendBitLocker("on") && !InstallFlow.SuspendBitLocker("unknown") && !InstallFlow.SuspendBitLocker("off"),
            "no confirmations: only a state that was read and says on is suspendable");
        // What the plan screen states instead of asking.
        Check(InstallFlow.PlanChangeIds(true, "off").SequenceEqual(new[] { "plan.change.test-mode" }),
            "no confirmations: the plan states the test mode change");
        Check(InstallFlow.PlanChangeIds(true, "on").SequenceEqual(new[] { "plan.change.test-mode", "plan.change.bitlocker" }),
            "no confirmations: the plan states the BitLocker pause as information");
        Check(InstallFlow.PlanChangeIds(true, "unknown").SequenceEqual(new[] { "plan.change.test-mode", "plan.change.bitlocker.unknown" }),
            "no confirmations: a state that could not be read is one information line, not a question");
        Check(InstallFlow.PlanChangeIds(false, "on").SequenceEqual(new[] { "plan.change.test-mode.on" }),
            "no confirmations: test mode already on says so and nothing about the start options");
        foreach (var on in new[] { true, false })
            foreach (var state in new[] { "off", "on", "unknown", "suspended", null })
                foreach (var sac in new[] { true, false })
                    foreach (var signers in new[] { true, false })
                        foreach (var id in InstallFlow.PlanChangeIds(on, state, sac, signers))
                            Check(Strings.Has(id), "no confirmations: " + id + " has words");
        // Custom kernel signers (Secure Boot on, a signed Code Integrity policy active): test mode stays off, and the
        // start options do not change, so there is no BitLocker pause either.
        Check(InstallFlow.PlanChangeIds(false, "on", false, true).SequenceEqual(new[] { "plan.change.kernel-signers" }),
            "kernel signers: the plan states that test mode stays off, and nothing about BitLocker");
        Check(InstallFlow.PlanChangeIds(true, "on", true, true).SequenceEqual(new[] { "plan.change.smartappcontrol", "plan.change.kernel-signers" }),
            "kernel signers: the line takes the place of the test mode lines, in the same order");
        Check(InstallFlow.KernelSignersCheck == "secureboot.kernel-signers" && Strings.Has("check." + InstallFlow.KernelSignersCheck) && Strings.Has("check.testsigning.not-needed"),
            "kernel signers: the two preflight lines of that route have words");
        // BD-389: the driver does not need the Microsoft Visual C++ runtime. Only the llama.cpp extra needs it, and the
        // window never chooses an extra, so the engine's plan has no runtime check and the plan screen no runtime line.
        // No string table keeps words for a check or a step that the window cannot show.
        Check(typeof(InstallFlow).GetMethod("PlanChangeIds").GetParameters().All(p => p.Name.IndexOf("vcRuntime", StringComparison.OrdinalIgnoreCase) < 0),
            "runtime: the plan rule of the window has no input about the Visual C++ runtime");
        foreach (var lang in Strings.Languages)
            foreach (var id in new[] { "plan.change.vcruntime", "check.vcruntime.ok", "check.vcruntime.missing", "check.vcruntime.no-installer" })
                Check(!Strings.Tables[lang].Entries.ContainsKey(id), "runtime: the " + lang + " table has no words for " + id);
        Check(!ResultView.RetryCannotFix.Contains("vcruntime.no-installer"), "runtime: no check of the runtime is a refusal that a new try cannot fix");
        // The shortcuts of the control application: both on, and the switches only leave one out.
        Check(InstallFlow.ShortcutArguments(true, true).SequenceEqual(new[] { "-StartMenuShortcut", "-DesktopShortcut" }), "shortcuts: both places, the default, stated on the command line");
        Check(InstallFlow.ShortcutArguments(false, true).SequenceEqual(new[] { "-NoStartMenuShortcut", "-DesktopShortcut" }), "shortcuts: no Start menu entry");
        Check(InstallFlow.ShortcutArguments(true, false).SequenceEqual(new[] { "-StartMenuShortcut", "-NoDesktopShortcut" }), "shortcuts: no desktop icon");
        Check(InstallFlow.ShortcutArguments(false, false).SequenceEqual(new[] { "-NoStartMenuShortcut", "-NoDesktopShortcut" }), "shortcuts: neither place");
        // An answer nobody stated passes no switch, so the engine keeps the answer of the first run of this install.
        // The run that continues an install after a restart is exactly this case: it has no screen and no answer.
        Check(InstallFlow.ShortcutArguments(null, null).Length == 0, "shortcuts: an answer nobody stated passes no switch");
        Check(InstallFlow.ShortcutArguments(null, false).SequenceEqual(new[] { "-NoDesktopShortcut" }), "shortcuts: one answer stated passes one switch");
        Check(InstallFlow.ShortcutArguments(true, null).SequenceEqual(new[] { "-StartMenuShortcut" }), "shortcuts: the other answer alone passes its own switch");
        var cont = SetupArgs.Parse(new[] { "--continue" });
        Check(cont.Mode == "continue" && InstallFlow.ShortcutArguments(cont.StartMenuShortcut, cont.DesktopShortcut).Length == 0,
            "shortcuts: the run that continues after a restart states no answer, so a desktop icon turned off stays off");
        var contNo = SetupArgs.Parse(new[] { "--continue", "--no-desktop-shortcut" });
        Check(InstallFlow.ShortcutArguments(contNo.StartMenuShortcut, contNo.DesktopShortcut).SequenceEqual(new[] { "-NoDesktopShortcut" }),
            "shortcuts: a continuation started with the switch still states it");
        foreach (var id in InstallFlow.PlanOptionIds) Check(Strings.Has(id), "shortcuts: the plan option " + id + " has words");
        foreach (var id in new[] { "shortcuts.title", "shortcuts.note" }) Check(Strings.Has(id), "shortcuts: " + id + " has words");
        foreach (var id in InstallFlow.PlanOptionsOnByDefault) Check(InstallFlow.PlanOptionIds.Contains(id), "shortcuts: " + id + " is one of the plan options");
        Check(!InstallFlow.PlanOptionsOnByDefault.Contains("tuning.opt-in"), "shortcuts: the optional Windows tuning stays off by default");
        // The window's own switches, so a scripted run can preset the two options.
        Check(!SetupArgs.Parse(new string[0]).StartMenuShortcut.HasValue && !SetupArgs.Parse(new string[0]).DesktopShortcut.HasValue,
            "shortcuts: a window started with no argument states no answer and offers both");
        Check(SetupArgs.Parse(new[] { "--no-start-menu-shortcut" }).StartMenuShortcut == false && !SetupArgs.Parse(new[] { "--no-start-menu-shortcut" }).DesktopShortcut.HasValue,
            "shortcuts: --no-start-menu-shortcut turns one option off and leaves the other alone");
        Check(SetupArgs.Parse(new[] { "--no-desktop-shortcut" }).DesktopShortcut == false, "shortcuts: --no-desktop-shortcut turns the desktop option off");
        Check(SetupArgs.Parse(new[] { "--start-menu-shortcut", "--desktop-shortcut" }).StartMenuShortcut == true && SetupArgs.Parse(new[] { "--start-menu-shortcut", "--desktop-shortcut" }).DesktopShortcut == true,
            "shortcuts: the positive switches state the answer explicitly");
        Check(SetupArgs.Parse(new[] { "--no-desktop-shortcut" }).Error == null, "shortcuts: the switch is accepted by the welcome mode");
        // The Nagi wallpaper: a third box of the same card, on by default, with the same
        // "not stated yet" rule as the two shortcuts. The engine only records the answer for the control application.
        Check(InstallFlow.PlanOptionIds.Contains("shortcuts.wallpaper") && InstallFlow.PlanOptionsOnByDefault.Contains("shortcuts.wallpaper"),
            "wallpaper: the box is a plan option, on by default");
        Check(InstallFlow.WallpaperArguments(null).Length == 0, "wallpaper: an answer nobody stated passes no switch");
        Check(InstallFlow.WallpaperArguments(true).SequenceEqual(new[] { "-Wallpaper" }), "wallpaper: the box on states -Wallpaper");
        Check(InstallFlow.WallpaperArguments(false).SequenceEqual(new[] { "-NoWallpaper" }), "wallpaper: the box off states -NoWallpaper");
        Check(!SetupArgs.Parse(new string[0]).Wallpaper.HasValue, "wallpaper: a window started with no argument states no answer");
        Check(SetupArgs.Parse(new[] { "--no-wallpaper" }).Wallpaper == false && SetupArgs.Parse(new[] { "--no-wallpaper" }).Error == null, "wallpaper: --no-wallpaper clears the box");
        Check(SetupArgs.Parse(new[] { "--wallpaper" }).Wallpaper == true, "wallpaper: --wallpaper states the default");
        Check(InstallFlow.WallpaperArguments(SetupArgs.Parse(new[] { "--continue" }).Wallpaper).Length == 0,
            "wallpaper: the run that continues after a restart states no answer, so a cleared box stays cleared");
        var wpOn = new EngineRun(Id);
        wpOn.Apply(Ev(1, "decision", "\"action\":\"install\""));
        var wpOff = new EngineRun(Id);
        wpOff.Apply(Ev(1, "decision", "\"action\":\"install\",\"wallpaper\":false"));
        Check(wpOn.Decision != null && wpOn.Decision.Wallpaper && wpOff.Decision != null && !wpOff.Decision.Wallpaper,
            "wallpaper: the decision event reports the answer, on where it reports none");
        foreach (var lang in Strings.Languages)
            foreach (var id in new[] { "shortcuts.wallpaper", "shortcuts.wallpaper.note" })
                Check(Strings.In(lang, id).Trim().Length > 0 && Strings.In(lang, id).Contains("Nagi"), "wallpaper: " + lang + " " + id + " names Nagi");
        // The picture on the start screen (on by default in the installer, like the wallpaper):
        // a fourth box of the same card, the same "not stated yet" rule, and that rule is what carries an earlier
        // choice over a reinstall or an upgrade.
        Check(InstallFlow.PlanOptionIds.Contains("shortcuts.boot-logo") && InstallFlow.PlanOptionsOnByDefault.Contains("shortcuts.boot-logo"),
            "start screen: the box is a plan option, on by default");
        Check(InstallFlow.BootLogoArguments(null).Length == 0, "start screen: an answer nobody stated passes no switch");
        Check(InstallFlow.BootLogoArguments(true).SequenceEqual(new[] { "-BootLogo" }), "start screen: the box on states -BootLogo");
        Check(InstallFlow.BootLogoArguments(false).SequenceEqual(new[] { "-NoBootLogo" }), "start screen: the box off states -NoBootLogo");
        Check(!SetupArgs.Parse(new string[0]).BootLogo.HasValue, "start screen: a window started with no argument states no answer");
        Check(SetupArgs.Parse(new[] { "--no-boot-logo" }).BootLogo == false && SetupArgs.Parse(new[] { "--no-boot-logo" }).Error == null, "start screen: --no-boot-logo clears the box");
        Check(SetupArgs.Parse(new[] { "--boot-logo" }).BootLogo == true, "start screen: --boot-logo states the default");
        Check(InstallFlow.BootLogoArguments(SetupArgs.Parse(new[] { "--continue" }).BootLogo).Length == 0,
            "start screen: the run that continues after a restart states no answer, so an earlier choice stays");
        var blOn = new EngineRun(Id);
        blOn.Apply(Ev(1, "decision", "\"action\":\"install\""));
        var blOff = new EngineRun(Id);
        blOff.Apply(Ev(1, "decision", "\"action\":\"upgrade\",\"boot_logo\":false"));
        Check(blOn.Decision != null && blOn.Decision.BootLogo && blOff.Decision != null && !blOff.Decision.BootLogo,
            "start screen: the decision event reports the answer, on where it reports none, so an upgrade opens the box on the installed answer");
        foreach (var lang in Strings.Languages)
            foreach (var id in new[] { "shortcuts.boot-logo", "shortcuts.boot-logo.note" })
                Check(Strings.In(lang, id).Trim().Length > 0 && Strings.In(lang, id).Contains("Nagi"), "start screen: " + lang + " " + id + " names Nagi");
        // The window keeps the two answers as "not stated yet" until a switch or the plan screen states one: a plain
        // bool would be true again in the run that continues the install, which would put back a shortcut that was
        // turned off.
        var formSource = File.ReadAllText(Path.Combine(repo, "tools", "win", "amdgpu_wddm_setup", "src", "SetupForm.cs"));
        Check(Regex.IsMatch(formSource, @"bool\?\s+_startMenuShortcut,\s*_desktopShortcut;"), "shortcuts: the window holds both answers as \"not stated yet\" until one is given");
        Check(Regex.IsMatch(formSource, @"_startMenuShortcut\s*\?\?\s*\(d == null \|\| d\.StartMenuShortcut\)") &&
              Regex.IsMatch(formSource, @"_desktopShortcut\s*\?\?\s*\(d == null \|\| d\.DesktopShortcut\)"),
            "shortcuts: the boxes open on the answer the engine reports, both on where it reports none");
        Check(Regex.IsMatch(formSource, @"bool\?\s+_wallpaper;") && Regex.IsMatch(formSource, @"_wallpaper\s*\?\?\s*\(d == null \|\| d\.Wallpaper\)") &&
              formSource.Contains("InstallFlow.WallpaperArguments(_wallpaper)"),
            "wallpaper: the box holds \"not stated yet\", opens on the engine's answer and reaches the engine");
        Check(Regex.IsMatch(formSource, @"bool\?\s+_bootLogo;") && Regex.IsMatch(formSource, @"_bootLogo\s*\?\?\s*\(d == null \|\| d\.BootLogo\)") &&
              formSource.Contains("InstallFlow.BootLogoArguments(_bootLogo)"),
            "start screen: the box holds \"not stated yet\", opens on the engine's answer and reaches the engine");
        // Nagi EFI pre-OS stage option on the plan screen (on by default when the package carries the kit, with optional multi-disk target).
        Check(InstallFlow.PlanOptionIds.Contains("efi.stage") && InstallFlow.PlanOptionsOnByDefault.Contains("efi.stage"),
            "efi-stage: the box is a plan option and is on by default");
        Check(InstallFlow.PlanChangeIds(true, "off", false, false, true).SequenceEqual(new[] { "plan.change.efi-cks" }),
            "efi-stage: plan change reports Nagi EFI instead of test mode when selected with test mode off");
        Check(InstallFlow.PlanChangeIds(false, "off", false, false, true).SequenceEqual(new[] { "plan.change.efi-cks" }),
            "efi-stage: plan change reports Nagi EFI instead of test-mode-on when selected with test mode active");
        Check(InstallFlow.PlanChangeIds(true, "on", false, false, true).SequenceEqual(new[] { "plan.change.efi-cks", "plan.change.bitlocker" }),
            "efi-stage: plan change includes BitLocker pause alongside Nagi EFI");
        Check(InstallFlow.PlanChangeIds(true, "off", false, false, false).SequenceEqual(new[] { "plan.change.test-mode" }),
            "efi-stage: unchecking Nagi EFI restores the Windows test mode notice");
        Check(InstallFlow.PlanChangeIds(false, "off", false, false, false).SequenceEqual(new[] { "plan.change.test-mode.on" }),
            "efi-stage: unchecking Nagi EFI restores the test-mode-already-on notice");
        Check(InstallFlow.PlanChangeIds(false, "off", false, true, true, false).SequenceEqual(new[] { "plan.change.kernel-signers" }),
            "efi-stage: healthy Custom Kernel Signers emits plan.change.kernel-signers");
        foreach (var efiSel in new[] { true, false })
        {
            var c52 = InstallFlow.PlanChangeIds(false, "off", false, true, efiSel, true);
            Check(c52.SequenceEqual(new[] { "plan.change.kernel-signers.code52" }) && !c52.Contains("plan.change.kernel-signers"),
                "efi-stage: Custom Kernel Signers with Code 52 (efiStage=" + efiSel + ") emits plan.change.kernel-signers.code52 and never plan.change.kernel-signers");
        }
        var cks52Run = new EngineRun(Id);
        cks52Run.Apply(Ev(1, "decision", "\"action\":\"repair\",\"efi_stage\":false,\"efi_cks_code52\":true,\"efi_requires_reset_warning\":true"));
        Check(cks52Run.Decision != null && cks52Run.Decision.EfiCksCode52 && cks52Run.Decision.EfiRequiresResetWarning && !cks52Run.Decision.EfiStage,
            "efi-stage: decision event carries independent efi_cks_code52 and efi_requires_reset_warning even when efi_stage is false");
        Check(InstallFlow.EfiStageArguments(null).Length == 0, "efi-stage: an answer nobody stated passes no switch");
        Check(InstallFlow.EfiStageArguments(true).SequenceEqual(new[] { "-EfiStage" }), "efi-stage: the box on states -EfiStage");
        Check(InstallFlow.EfiStageArguments(false).SequenceEqual(new[] { "-NoEfiStage" }), "efi-stage: the box off states -NoEfiStage");
        Check(InstallFlow.EfiTargetDiskArguments(null, null).Length == 0, "efi-stage: no disk chosen passes no -EfiTargetDisk");
        Check(InstallFlow.EfiTargetDiskArguments(true, 1).SequenceEqual(new[] { "-EfiTargetDisk", "1" }), "efi-stage: chosen disk passes -EfiTargetDisk 1");
        Check(InstallFlow.EfiTargetDiskArguments(false, 1).Length == 0, "efi-stage: disabled box omits -EfiTargetDisk");
        Check(!SetupArgs.Parse(new string[0]).EfiStage.HasValue, "efi-stage: a window started with no argument states no answer");
        Check(SetupArgs.Parse(new[] { "--efi-stage" }).EfiStage == true && SetupArgs.Parse(new[] { "--efi-stage" }).Error == null, "efi-stage: --efi-stage ticks the box");
        Check(SetupArgs.Parse(new[] { "--no-efi-stage" }).EfiStage == false && SetupArgs.Parse(new[] { "--no-efi-stage" }).Error == null, "efi-stage: --no-efi-stage clears the box");
        Check(SetupArgs.Parse(new[] { "--efi-disk", "2" }).EfiTargetDisk == 2 && SetupArgs.Parse(new[] { "--efi-disk", "2" }).Error == null, "efi-stage: --efi-disk parses target disk");
        Check(SetupArgs.Parse(new[] { "--efi-disk", "-1" }).Error != null, "efi-stage: --efi-disk rejects negative disk number");
        var efiOn = new EngineRun(Id);
        efiOn.Apply(Ev(1, "decision", "\"action\":\"install\",\"efi_stage\":true,\"efi_selected_disk\":0,\"efi_disks\":[{\"disk_number\":0,\"label\":\"Disk 0: NVMe (OS)\",\"bus_type\":\"NVMe\",\"partition_style\":\"GPT\",\"is_os_boot_disk\":true},{\"disk_number\":1,\"label\":\"Disk 1: USB\",\"bus_type\":\"USB\",\"partition_style\":\"GPT\",\"is_os_boot_disk\":false}]"));
        efiOn.Apply(Ev(2, "efi-stage", "\"staged\":true,\"media_route\":\"gpt-nvme\""));
        var efiOff = new EngineRun(Id);
        efiOff.Apply(Ev(1, "decision", "\"action\":\"install\""));
        Check(efiOn.Decision != null && efiOn.Decision.EfiStage && efiOn.Decision.EfiSelectedDisk == 0 && efiOn.Decision.EfiDisks.Count == 2 &&
              efiOn.Decision.EfiDisks[0].IsOsBootDisk && !efiOn.Decision.EfiDisks[1].IsOsBootDisk && efiOn.EfiStageStaged &&
              efiOff.Decision != null && !efiOff.Decision.EfiStage && efiOff.Decision.EfiSelectedDisk == -1 && efiOff.Decision.EfiDisks.Count == 0 && !efiOff.EfiStageStaged,
            "efi-stage: the decision and efi-stage events report efi_stage, efi_selected_disk, efi_disks and staged flag");
        // Finish / restart screen UEFI Boot Order reminder when Nagi EFI + CKS was staged.
        Check(InstallFlow.ShowEfiBootOrderReminder(true, null, "result.installed-restart", ViewKind.Restart),
            "efi-stage: restart screen shows UEFI boot order reminder when EFI stage was staged");
        Check(InstallFlow.ShowEfiBootOrderReminder(false, "restart.efi-cks", "result.restart-efi-cks", ViewKind.Restart),
            "efi-stage: Phase 1 EFI+CKS restart screen shows UEFI boot order reminder");
        Check(InstallFlow.ShowEfiBootOrderReminder(true, null, "result.verified", ViewKind.Success),
            "efi-stage: finish success screen shows UEFI boot order reminder when EFI stage was staged");
        Check(!InstallFlow.ShowEfiBootOrderReminder(false, "restart.test-signing", "result.restart-test-signing", ViewKind.Restart),
            "efi-stage: test-signing restart screen does not show EFI boot order reminder");
        Check(!InstallFlow.ShowEfiBootOrderReminder(true, null, "result.step-failed", ViewKind.Problem),
            "efi-stage: failure screen does not show EFI boot order reminder");
        Check(!InstallFlow.ShowEfiBootOrderReminder(false, null, "result.verified", ViewKind.Success),
            "efi-stage: finish screen without EFI stage does not show EFI boot order reminder");
        foreach (var lang in Strings.Languages)
        {
            foreach (var id in new[] { "efi.title", "efi.stage", "efi.stage.note", "efi.disk", "plan.change.efi-cks", "plan.change.efi-cks.note" })
                Check(Strings.In(lang, id).Trim().Length > 0 && Strings.In(lang, id).Contains("Nagi EFI"), "efi-stage: " + lang + " " + id + " names Nagi EFI");
            var c52Text = Strings.In(lang, "plan.change.kernel-signers.code52");
            Check(c52Text.Trim().Length > 0 && c52Text.Contains("Custom Kernel Signers") && c52Text.Contains("52") &&
                  !c52Text.Contains("lets Windows load the driver") && NoInternals.Find(c52Text).Count == 0,
                "efi-stage: " + lang + " plan.change.kernel-signers.code52 warns about Code 52 under Custom Kernel Signers without internals");
            var c52Note = Strings.In(lang, "plan.change.kernel-signers.code52.note");
            Check(c52Note.Trim().Length > 0 && c52Note.Contains("Nagi Windows 11 USB") &&
                  !c52Note.Contains("keep Windows test mode") && !c52Note.Contains("zachować tryb testowy") && NoInternals.Find(c52Note).Count == 0,
                "efi-stage: " + lang + " plan.change.kernel-signers.code52.note warns without claiming test mode is already active");
            var efiNote = Strings.In(lang, "plan.change.efi-cks.note");
            string testModeWord = lang == "en" ? "test mode"
                                : lang == "es" ? "modo de prueba"
                                : lang == "ja" ? "テスト モード"
                                : lang == "ko" ? "테스트 모드"
                                : lang == "pl" ? "tryb testowy"
                                : "modo de teste";
            string resetWord = lang == "en" ? "Reset this PC"
                             : lang == "es" ? "Restablecer este equipo"
                             : lang == "ja" ? "この PC を初期状態に戻す"
                             : lang == "ko" ? "이 PC 초기화"
                             : lang == "pl" ? "Resetuj ustawienia do stanu początkowego"
                             : "Restaurar o PC";
            string backupWord = lang == "en" ? "backup"
                              : lang == "es" ? "copia de seguridad"
                              : lang == "ja" ? "バックアップ"
                              : lang == "ko" ? "백업"
                              : lang == "pl" ? "kopię zapasową"
                              : "backup";
            int tmIdx = c52Note.IndexOf(testModeWord, StringComparison.OrdinalIgnoreCase);
            int rsIdx = c52Note.IndexOf(resetWord, StringComparison.OrdinalIgnoreCase);
            Check(tmIdx >= 0 && rsIdx > tmIdx && c52Note.IndexOf(backupWord, StringComparison.OrdinalIgnoreCase) >= 0,
                "efi-stage: " + lang + " plan.change.kernel-signers.code52.note puts test mode before reset and warns to make a backup");
            int efiLastTmIdx = efiNote.LastIndexOf(testModeWord, StringComparison.OrdinalIgnoreCase);
            int efiResetAfterTmIdx = efiLastTmIdx >= 0 ? efiNote.IndexOf(resetWord, efiLastTmIdx, StringComparison.OrdinalIgnoreCase) : -1;
            Check(efiNote.IndexOf(backupWord, StringComparison.OrdinalIgnoreCase) >= 0 &&
                  efiLastTmIdx >= 0 && efiResetAfterTmIdx > efiLastTmIdx && NoInternals.Find(efiNote).Count == 0,
                "efi-stage: " + lang + " plan.change.efi-cks.note names reset again after test mode and warns to make a backup");
            var rem = Strings.In(lang, "efi.boot-order.reminder");
            Check(rem.Contains("BC-250 EFI Stage") && rem.Contains("Boot Option #1") && rem.Contains("F11") && NoInternals.Find(rem).Count == 0,
                "efi-stage: " + lang + " efi.boot-order.reminder names BC-250 EFI Stage, Boot Option #1, F11 and has no internals");
        }
        Check(Strings.In("en", "plan.change.efi-cks.note").Contains("Reset this PC") &&
              Strings.In("en", "plan.change.efi-cks.note").Contains("Nagi Windows 11 USB") &&
              formSource.Contains("d.EfiCksCode52") && formSource.Contains("d.EfiRequiresResetWarning") &&
              formSource.Contains("\"plan.change.kernel-signers.code52\"") &&
              formSource.Contains("\"plan.change.kernel-signers.code52.note\""),
            "efi-stage: plan.change.efi-cks.note and plan.change.kernel-signers.code52 warn about Reset this PC / fresh Nagi USB and CKS Code 52");
        Check(Regex.IsMatch(formSource, @"bool\?\s+_efiStage;") && Regex.IsMatch(formSource, @"_efiStage\s*\?\?\s*\(d != null && d\.EfiStage\)") &&
              Regex.IsMatch(formSource, @"bool\s+testModeOff\s*=\s*!efiSelected\s*&&") &&
              Regex.IsMatch(formSource, @"efiBox\.CheckedChanged\s*\+=\s*\(s,\s*e\)\s*=>\s*\{[^}]*ShowSoon\(Screen\.Plan\);") &&
              formSource.Contains("EfiBootOrderNotice();") &&
              formSource.Contains("InstallFlow.EfiStageArguments(_efiStage)") &&
              formSource.Contains("InstallFlow.EfiTargetDiskArguments(_efiStage, _efiTargetDisk)"),
            "efi-stage: the box holds \"not stated yet\", suppresses test mode when checked, refreshes Plan on toggle, renders boot-order reminder, and reaches the engine");
        // BD-359: the run that RunOnce starts tells the engine so; a run that a person starts does not.
        Check(InstallFlow.ContinuationArguments("continue").SequenceEqual(new[] { "-LogonContinuation" }), "continuation: the --continue run passes -LogonContinuation");
        foreach (var flow in new[] { "install", "repair", "prepare" })
            Check(InstallFlow.ContinuationArguments(flow).Length == 0, "continuation: a " + flow + " run that a person starts passes no -LogonContinuation");
        // The driver that the plan screen showed reaches the engine, and nothing else can come in with it.
        string seenDriver = new string('a', 60) + "0129";
        Check(InstallFlow.SeenDriverArguments(seenDriver).SequenceEqual(new[] { "-SeenDriverOwner", seenDriver }), "driver owner: the driver of the plan screen goes to the install run");
        foreach (var bad in new[] { null, "", "ours", seenDriver + "0", seenDriver.ToUpperInvariant(), seenDriver + "\n", new string('a', 60) + "\" -F" })
            Check(InstallFlow.SeenDriverArguments(bad).Length == 0, "driver owner: no argument for '" + bad + "'");
        Check(formSource.Contains("InstallFlow.SeenDriverArguments(_plan"), "driver owner: the install run passes it");
        Check(SetupArgs.Parse(new[] { "--continue" }).Mode == "continue", "continuation: --continue is the continue flow");
        Check(formSource.Contains("InstallFlow.ContinuationArguments(_flow)"), "continuation: the switch reaches the engine of the install run");
        // The words of the removed controls are gone from every table, so neither can come back by itself.
        foreach (var id in InstallFlow.RemovedConsentIds)
            Check(!Strings.Has(id), "no confirmations: " + id + " is gone from the string tables");
        // The countdown of the restart screen: 15 s, one sentence with the seconds in it, in all six languages.
        Equal(15, InstallFlow.RestartCountdownSeconds, "no confirmations: the countdown");
        foreach (var lang in Strings.Languages)
        {
            Equal("0", Strings.Placeholders(Strings.In(lang, "restart.countdown")), "no confirmations: " + lang + " restart.countdown names the seconds");
            Check(Strings.In(lang, "restart.countdown.over").Trim().Length > 0, "no confirmations: " + lang + " says when the countdown is over");
            // The line is drawn with every number down to 1, so the unit cannot be a plural form: "in 1 seconds"
            // was on the last second of every English countdown. The short unit reads right at any number.
            Check(!Strings.In(lang, "restart.countdown").Contains("seconds"),
                "no confirmations: " + lang + " restart.countdown says the unit in a form that fits the last second");
        }
        // The restart screen keeps both offers, and neither is required: the countdown ends in a restart by itself.
        foreach (var id in new[] { "restart.now", "restart.later", "restart.countdown", "restart.countdown.over" })
            Check(Strings.Has(id), "no confirmations: the restart screen keeps " + id);
    }

    // The single-file installer. The reader's
    // own end-to-end run is --smoke-payload, driven by tools/release/test-setup-exe.ps1 with a packed exe and with
    // a damaged one; these cases hold the parts a test can hold without a package: the file list, the paths it is
    // allowed to name, and the permission list of the folder the package is unpacked into.
    // BD-160: the release signs the single file after make-setup-exe.ps1 writes it, so an Authenticode certificate
    // table follows the trailer. A minimal PE32+ header of 1024 bytes stands in for the program image: the reader
    // only reads data directory 4 of it. The test signing itself, with signtool, is in tools/release/test-setup-exe.ps1.
    static byte[] FakeSingleFile(int padding)
    {
        var program = new byte[1024];
        program[0] = 0x4D; program[1] = 0x5A;
        BitConverter.GetBytes(0x80).CopyTo(program, 0x3C);
        BitConverter.GetBytes(0x00004550u).CopyTo(program, 0x80);
        BitConverter.GetBytes((ushort)0x20B).CopyTo(program, 0x98);
        BitConverter.GetBytes(16u).CopyTo(program, 0x98 + 108);
        var payload = new byte[64];
        var list = new byte[40];
        var trailer = new byte[Payload.TrailerSize];
        Payload.Magic.CopyTo(trailer, 0);
        BitConverter.GetBytes(Payload.Format).CopyTo(trailer, 16);
        BitConverter.GetBytes((long)program.Length).CopyTo(trailer, 24);
        BitConverter.GetBytes((long)payload.Length).CopyTo(trailer, 32);
        BitConverter.GetBytes((long)(program.Length + payload.Length)).CopyTo(trailer, 40);
        BitConverter.GetBytes((long)list.Length).CopyTo(trailer, 48);
        var all = new List<byte>();
        all.AddRange(program); all.AddRange(payload); all.AddRange(list); all.AddRange(new byte[padding]); all.AddRange(trailer);
        return all.ToArray();
    }

    static byte[] SignFake(byte[] unsigned, int tableOffset, int tableSize, int filler)
    {
        var all = new List<byte>(unsigned);
        while (all.Count < tableOffset) all.Add(0);
        for (int i = 0; i < tableSize; i++) all.Add(0xC5);
        for (int i = 0; i < filler; i++) all.Add(0x11);
        var b = all.ToArray();
        int entry = 0x98 + 112 + 4 * 8;
        BitConverter.GetBytes((uint)tableOffset).CopyTo(b, entry);
        BitConverter.GetBytes((uint)tableSize).CopyTo(b, entry + 4);
        return b;
    }

    static Payload.Head HeadOf(byte[] bytes) { using (var m = new MemoryStream(bytes, false)) return Payload.ReadHead(m); }
    static long DataEndOf(byte[] bytes) { using (var m = new MemoryStream(bytes, false)) return Payload.DataEnd(m); }

    static void SignedSingleFile()
    {
        var plain = FakeSingleFile(0);
        var head = HeadOf(plain);
        Check(head != null, "signed single file: the unsigned layout still reads its trailer at the end of the file");
        if (head != null) Equal(1024L, head.PayloadOffset, "signed single file: the unsigned payload offset");
        Equal((long)plain.Length, DataEndOf(plain), "signed single file: an unsigned file ends its data at its end");
        // The file signed as signtool signs it: a certificate table at the end, named by the security directory.
        var signed = SignFake(plain, plain.Length, 1976, 0);
        head = HeadOf(signed);
        Check(head != null, "signed single file: the trailer is read in front of the certificate table");
        if (head != null)
        {
            Equal(1024L, head.PayloadOffset, "signed single file: the payload offset of the signed file");
            Equal(1024L + 64, head.ListOffset, "signed single file: the list offset of the signed file");
        }
        Equal((long)plain.Length, DataEndOf(signed), "signed single file: the data ends where the certificate table begins");
        // A table that is not the end of the file: not a layout the release writes, so no package.
        var trailing = SignFake(plain, plain.Length, 1976, 8);
        Check(HeadOf(trailing) == null, "signed single file: bytes after the certificate table mean no package");
        Equal(-1L, DataEndOf(trailing), "signed single file: a table in the middle is refused");
        // Padding between the trailer and the table: the trailer is then not directly in front of the table.
        Check(HeadOf(SignFake(plain, plain.Length + 8, 1976, 0)) == null, "signed single file: a trailer that is not directly in front of the table is not read");
        // The tester.35 layout: the window's own certificate table in the middle of the single file.
        Check(HeadOf(SignFake(plain, 512, 64, 0).Take(512 + 64).Concat(plain.Skip(512 + 64)).ToArray()) == null,
            "signed single file: a window signature in the middle of the file means no package");
    }

    static void SingleFile()
    {
        Equal(120, Payload.TrailerSize, "single file: the trailer is 120 bytes");
        Equal(16, Payload.Magic.Length, "single file: the magic is 16 bytes");
        Equal("files", Payload.FilesDir, "single file: the package sits in files\\ beside setup.exe");
        // A file with no trailer, and a file too short to hold one: no payload, no exception.
        var tmp = Path.Combine(Path.GetTempPath(), "amdgpu-wddm-setup-tests");
        Directory.CreateDirectory(tmp);
        var plain = Path.Combine(tmp, "plain.bin");
        File.WriteAllBytes(plain, new byte[500]);
        Check(Payload.ReadHead(plain) == null, "single file: a file without the trailer carries no package");
        var tiny = Path.Combine(tmp, "tiny.bin");
        File.WriteAllBytes(tiny, new byte[8]);
        Check(Payload.ReadHead(tiny) == null, "single file: a file shorter than a trailer carries no package");
        Check(Payload.ReadHead(Path.Combine(tmp, "absent.bin")) == null, "single file: a file that is not there carries no package");
        SignedSingleFile();
        // The file list.
        string version;
        var list = Payload.ParseList("version\t1.2.3\nfile\t" + new string('A', 64) + "\t7\tsetup.exe\n"
            + "file\t" + new string('B', 64) + "\t9\tfiles/installer/install.ps1\n", out version);
        Equal("1.2.3", version, "single file: the list names the release");
        Equal(2, list.Count, "single file: the list holds both files");
        Equal(@"files\installer\install.ps1", list[1].Path, "single file: a path of the list uses the separator of this system");
        foreach (var bad in new[] {
                "file\t" + new string('A', 64) + "\t7\tsetup.exe\n",                      // no version
                "version\t1.2.3\n",                                                        // no file
                "version\t1.2.3\nfile\t" + new string('A', 63) + "\t7\tsetup.exe\n",     // hash too short
                "version\t1.2.3\nfile\t" + new string('A', 64) + "\tx\tsetup.exe\n",     // size not a number
                "version\t1.2.3\nfile\t" + new string('A', 64) + "\t-1\tsetup.exe\n",    // negative size
                "version\t1.2.3\nfile\t" + new string('A', 64) + "\t7\t..\\evil.exe\n",  // outside the folder
                "version\t1.2.3\nsomething\telse\n" })                                    // a line this version does not know
        {
            string v;
            bool refused = false;
            try { Payload.ParseList(bad, out v); } catch (InvalidDataException) { refused = true; }
            Check(refused, "single file: the list is refused: " + bad.Replace("\n", " / ").Replace("\t", " "));
        }
        // The paths a payload may name. A zip entry's name decides where a file is written, so this is the rule
        // that keeps a doctored package inside its own folder.
        foreach (var ok in new[] { "setup.exe", @"files\manifest.json", @"files\installer\install.ps1" })
            Check(Payload.SafeRelative(ok), "single file: " + ok + " is a path inside the folder");
        foreach (var bad in new[] { "", @"\setup.exe", @"C:\setup.exe", @"..\setup.exe", @"files\..\..\x.exe",
                @"files\\x.exe", @"files\.\x.exe", "x:y" })
            Check(!Payload.SafeRelative(bad), "single file: " + (bad.Length == 0 ? "(empty)" : bad) + " is refused");
        // The second check, on the path that Windows opens. It knows no list of names: the full path of the file
        // must begin with the full path of the folder and a separator.
        Equal(@"C:\pd\amdgpu\1.2.3\files\a.inf", Payload.FullInside(@"C:\pd\amdgpu\1.2.3", @"files\a.inf"), "single file: the full path of a file of the folder");
        Equal(@"C:\pd\amdgpu\1.2.3\setup.exe", Payload.FullInside(@"C:\pd\amdgpu\1.2.3\", "setup.exe"), "single file: a folder that is named with a separator at its end");
        Equal(@"C:\pd\amdgpu\1.2.3\y.dll", Payload.FullInside(@"C:\pd\amdgpu\1.2.3", @"files\..\y.dll"), "single file: a path that goes up and stays inside is inside");
        foreach (var bad in new[] { @"..\x.exe", @"files\..\..\x.exe", @"C:\x.exe", @"\x.exe",
                @"..\1.2.3x\x.exe" })  // a folder beside ours whose name begins with the name of ours
        {
            bool refused = false;
            try { Payload.FullInside(@"C:\pd\amdgpu\1.2.3", bad); } catch (InvalidDataException) { refused = true; }
            Check(refused, "single file: a full path outside the folder is refused: " + bad);
        }
        foreach (var bad in new[] { @"..\x.exe", @"files\.\x.exe", "x:y" })
        {
            bool refused = false;
            try { Payload.TargetInside(@"C:\pd\amdgpu\1.2.3", bad); } catch (InvalidDataException) { refused = true; }
            Check(refused, "single file: the unpacking refuses the name " + bad);
        }
        Equal(@"C:\pd\amdgpu\1.2.3\files\installer\install.ps1", Payload.TargetInside(@"C:\pd\amdgpu\1.2.3", @"files\installer\install.ps1"), "single file: the unpacking gives the full path of a good name");
        // The permission list of the unpacked folder: administrators and SYSTEM may do anything, Users may read and
        // run and nothing more, nobody else is on it, and it is not inherited from %ProgramData% (where a standard
        // user may create folders). The files run elevated after the restarts of the install.
        var rules = Payload.Access.Rules();
        Check(rules.AreAccessRulesProtected, "single file: the folder does not inherit permissions");
        var aces = rules.GetAccessRules(true, false, typeof(System.Security.Principal.SecurityIdentifier))
            .Cast<System.Security.AccessControl.FileSystemAccessRule>().ToList();
        Equal(3, aces.Count, "single file: three entries on the folder");
        foreach (var ace in aces)
        {
            var sid = (System.Security.Principal.SecurityIdentifier)ace.IdentityReference;
            Check(ace.AccessControlType == System.Security.AccessControl.AccessControlType.Allow, "single file: no deny entry is needed");
            Check(ace.InheritanceFlags == (System.Security.AccessControl.InheritanceFlags.ObjectInherit | System.Security.AccessControl.InheritanceFlags.ContainerInherit),
                "single file: the entry reaches the files inside");
            bool admins = sid.IsWellKnown(System.Security.Principal.WellKnownSidType.BuiltinAdministratorsSid);
            bool system = sid.IsWellKnown(System.Security.Principal.WellKnownSidType.LocalSystemSid);
            bool users = sid.IsWellKnown(System.Security.Principal.WellKnownSidType.BuiltinUsersSid);
            Check(admins || system || users, "single file: only administrators, SYSTEM and Users are on the list");
            if (admins || system) Check(ace.FileSystemRights.HasFlag(System.Security.AccessControl.FileSystemRights.FullControl), "single file: full control for " + (admins ? "administrators" : "SYSTEM"));
            if (users)
            {
                // Windows adds Synchronize to every allow entry of its own; what matters is that nothing else is in it.
                var granted = ace.FileSystemRights & ~System.Security.AccessControl.FileSystemRights.Synchronize;
                Check(granted == System.Security.AccessControl.FileSystemRights.ReadAndExecute, "single file: Users may read and run, no more (" + granted + ")");
                foreach (var right in new[] { System.Security.AccessControl.FileSystemRights.WriteData,
                        System.Security.AccessControl.FileSystemRights.AppendData,
                        System.Security.AccessControl.FileSystemRights.CreateFiles,
                        System.Security.AccessControl.FileSystemRights.Delete,
                        System.Security.AccessControl.FileSystemRights.WriteAttributes })
                    Check(!ace.FileSystemRights.HasFlag(right), "single file: Users may not " + right);
            }
        }
        // Cleanup removes the version folder of the setup root and refuses anything else, whatever it is asked.
        // The root of these checks is a folder of this test, never %ProgramData%\amdgpu-wddm\setup: a test leaves
        // nothing of its own on the computer it runs on (BD-163, where exactly such a folder stayed behind).
        var testRoot = Path.Combine(tmp, "setup-root");
        foreach (var outside in new[] { null, "", @"C:\Windows\System32", Path.Combine(Path.GetTempPath(), "x"), testRoot })
            Payload.Cleanup(outside, testRoot);
        Check(Directory.Exists(Path.GetTempPath()), "single file: Cleanup leaves a folder outside its own root alone");
        var fake = Path.Combine(testRoot, "0.0.0-unit-test");
        var inside = Path.Combine(fake, Payload.FilesDir);
        Directory.CreateDirectory(inside);
        File.WriteAllText(Path.Combine(inside, "manifest.json"), "{}");
        Payload.Cleanup(inside, testRoot);
        Check(!Directory.Exists(fake), "single file: Cleanup removes the version folder it unpacked");
        // BD-163: and the folder that held it, when that version was the last. Every install from a single file
        // takes this branch while its window is still open, and this branch alone never removed the folder: an
        // empty %ProgramData%\amdgpu-wddm\setup stayed on the computer after every one of those installs.
        Check(!Directory.Exists(testRoot), "single file: Cleanup removes the setup root with the last version folder");
        // The same removal by version name, which is what the window that finishes an install after the restart has
        // in its hand (the folder was unpacked by a window that is long gone). Anything that is not a plain version
        // name is left alone.
        foreach (var outside in new[] { null, "", ".", "..", @"..\..\Windows", @"x\y", "C:", @"C:\Windows" })
            Payload.CleanupVersion(outside, testRoot);
        Check(Directory.Exists(Path.GetTempPath()), "single file: CleanupVersion touches nothing outside its own root");
        Directory.CreateDirectory(inside);
        File.WriteAllText(Path.Combine(inside, "manifest.json"), "{}");
        Payload.CleanupVersion("0.0.0-unit-test", testRoot);
        Check(!Directory.Exists(fake), "single file: CleanupVersion removes the folder of the version it is given");
        Check(!Directory.Exists(testRoot), "single file: CleanupVersion removes the setup root with the last version folder");
        // A root that still holds the folder of another version stays: that install is not finished, and its files
        // are what it installs from.
        var other = Path.Combine(testRoot, "0.0.0-other-run");
        Directory.CreateDirectory(inside);
        Directory.CreateDirectory(other);
        Payload.CleanupVersion("0.0.0-unit-test", testRoot);
        Check(!Directory.Exists(fake) && Directory.Exists(other),
            "single file: a setup root that still holds another version stays");
        Directory.Delete(testRoot, true);
        // BD-163, the folder a run makes for itself, through the calls an unpacking really makes: the version folder
        // is created inside it and both go at the cleanup that ends an install. Without the account of this run on
        // the list of the root (Access.RootRules below) ResetFolder cannot even create the version folder here,
        // because this test does not run elevated.
        var ourRoot = Path.Combine(tmp, "setup-root-ours");
        Payload.Access.PrepareRoot(ourRoot);
        Payload.Access.ResetFolder(Path.Combine(ourRoot, "0.0.0-unit-test"));
        Check(Directory.Exists(Path.Combine(ourRoot, "0.0.0-unit-test")), "single file: the version folder is made with its own permission list");
        Payload.CleanupVersion("0.0.0-unit-test", ourRoot);
        Check(!Directory.Exists(ourRoot), "single file: the root a run made for itself goes with its last version folder");
        // The permission list of a root we create carries the account that created it, so that a run without
        // administrator rights can remove the folder it made. The entry is not inherited: the version folders
        // and their files stay administrators, SYSTEM and read-only Users.
        var rootRules = Payload.Access.RootRules();
        var rootAces = rootRules.GetAccessRules(true, false, typeof(System.Security.Principal.SecurityIdentifier))
            .Cast<System.Security.AccessControl.FileSystemAccessRule>().ToList();
        var mine = System.Security.Principal.WindowsIdentity.GetCurrent().User;
        var mineAces = rootAces.Where(a => ((System.Security.Principal.SecurityIdentifier)a.IdentityReference).Equals(mine)).ToList();
        Equal(1, mineAces.Count, "single file: the root carries the account that created it");
        Check(mineAces[0].FileSystemRights.HasFlag(System.Security.AccessControl.FileSystemRights.Delete),
            "single file: the account that created the root may remove it");
        Check(mineAces[0].InheritanceFlags == System.Security.AccessControl.InheritanceFlags.None,
            "single file: that entry does not reach the version folders");
        Equal(3, Payload.Access.Rules().GetAccessRules(true, false, typeof(System.Security.Principal.SecurityIdentifier)).Count,
            "single file: the version folder keeps its three entries");
        // Which package a run installs from. A layout the person prepared always wins over the payload.
        Check(Payload.Carries(true, null, false), "single file: a file with a payload and nothing beside it installs from the payload");
        Check(!Payload.Carries(false, null, false), "single file: a file without a payload installs from the folder beside it");
        Check(!Payload.Carries(true, null, true), "single file: a release folder beside the exe wins over the payload");
        foreach (var named in new[] { @"D:\amdgpu-wddm-offline", @"D:\empty" })
        {
            Check(!Payload.Carries(true, named, false), "single file: --package " + named + " wins over the payload");
            Check(!Payload.Carries(true, named, true), "single file: --package " + named + " wins over both");
        }
        // One unpacking at a time, for the whole computer: a second copy of the same file would reset the folder the
        // first one installs from.
        Check(Payload.RunMutexName.StartsWith(@"Global\"), "single file: the run is held against every session, not only this one");
        // The accounts a folder on the way to the unpacked package may belong to.
        var owners = Payload.Access.TrustedOwners();
        foreach (var sid in new[] { "S-1-5-18", "S-1-5-32-544" })
            Check(owners.Contains(sid), "single file: " + sid + " may own the setup folder");
        Check(owners.Any(s => s.StartsWith("S-1-5-80-")), "single file: TrustedInstaller may own the setup folder");
        Check(owners.Contains(System.Security.Principal.WindowsIdentity.GetCurrent().User.Value),
            "single file: the account that runs setup may own the setup folder");
        // A folder that is not there, and one that is: the first is refused, the second is accepted because this
        // account owns it. A folder of somebody else cannot be made in a unit test, and the refusal of one is the
        // same code path as the refusal below.
        var missing = Path.Combine(tmp, "not-there");
        bool refusedMissing = false;
        try { Payload.Access.AssertLocation(missing); } catch (Payload.FolderException) { refusedMissing = true; }
        Check(refusedMissing, "single file: a setup folder that is not a folder is refused");
        var ours = Path.Combine(tmp, "ours");
        Directory.CreateDirectory(ours);
        bool accepted = true;
        try { Payload.Access.AssertLocation(ours); } catch (Payload.FolderException) { accepted = false; }
        Check(accepted, "single file: a setup folder this account owns is accepted");
        try { Directory.Delete(tmp, true); } catch (Exception) { }
    }

    static void LocaleContracts()
    {
        var before = System.Threading.Thread.CurrentThread.CurrentCulture;
        var beforeUi = System.Threading.Thread.CurrentThread.CurrentUICulture;
        try
        {
            foreach (var name in new[] { "en-US", "pl-PL", "pt-BR", "pt-PT", "es-ES", "es-MX", "ja-JP", "ko-KR" })
            {
                System.Threading.Thread.CurrentThread.CurrentCulture = System.Globalization.CultureInfo.GetCultureInfo(name);
                System.Threading.Thread.CurrentThread.CurrentUICulture = System.Globalization.CultureInfo.GetCultureInfo(name);
                var args = SetupArgs.Parse(new[] { "--smoke-render", "d", "1.25", "en", "--text-scale", "1.5" });
                Check(args.Error == null && args.Scale == 1.25f && args.TextScale == 1.5f, name + ": invariant command-line decimals");
                Check(SetupArgs.Parse(new[] { "--smoke-render", "d", "1,25", "en" }).Error != null, name + ": comma decimal is not a machine argument");
                var json = Json.Parse("{\"fraction\":1.25,\"count\":42,\"enabled\":true}");
                Equal("1.25", Json.Str(json, "fraction"), name + ": JSON decimal stays invariant");
                Equal(42, Json.Int(json, "count"), name + ": JSON integer");
                Check(Json.Bool(json, "enabled"), name + ": JSON boolean");
            }
        }
        finally { System.Threading.Thread.CurrentThread.CurrentCulture = before; System.Threading.Thread.CurrentThread.CurrentUICulture = beforeUi; }
    }

    [DllImport("shell32.dll", SetLastError = true)]
    static extern IntPtr CommandLineToArgvW([MarshalAs(UnmanagedType.LPWStr)] string cmd, out int count);

    [DllImport("kernel32.dll")]
    static extern IntPtr LocalFree(IntPtr p);

    static void Quoting()
    {
        var args = new[] { "plain", "with space", @"C:\Program Files\x\", "quote\"inside", @"back\\slashes\", "", @"tail\\", "-EventsFile", @"C:\Users\a b\AppData\Local\Temp\amdgpu-wddm-setup\x\events.jsonl" };
        var line = "prog.exe " + CommandLine.Join(args);
        int n;
        var p = CommandLineToArgvW(line, out n);
        var back = new List<string>();
        for (int i = 1; i < n; i++) back.Add(Marshal.PtrToStringUni(Marshal.ReadIntPtr(p, i * IntPtr.Size)));
        LocalFree(p);
        Check(back.SequenceEqual(args), "quoting: CommandLineToArgvW reads back every argument (" + string.Join(" | ", back) + ")");
    }

    // TOKEN_PRIVILEGES with one LUID_AND_ATTRIBUTES as winnt.h lays it out (SDK 10.0.26100): PrivilegeCount at 0, the
    // LUID at 4, its Attributes at 12, 16 bytes. The planned restart enables SeShutdownPrivilege through it.
    static void NativeLayout()
    {
        var t = typeof(Native.TokenPrivileges);
        Equal(16, Marshal.SizeOf(t), "TOKEN_PRIVILEGES size");
        Equal(0, (int)Marshal.OffsetOf(t, "Count"), "TOKEN_PRIVILEGES PrivilegeCount offset");
        Equal(4, (int)Marshal.OffsetOf(t, "Luid"), "TOKEN_PRIVILEGES Privileges[0].Luid offset");
        Equal(12, (int)Marshal.OffsetOf(t, "Attributes"), "TOKEN_PRIVILEGES Privileges[0].Attributes offset");
    }

    // The support file goes through Redactor (SupportFile.Write), and run-<n>-diagnostics.txt of the installer is
    // one of its files: every line of it carries a prefix with a colon of its own (a setupapi line, an event line
    // with its timestamp, a record line), which the serial and machine-id rule has to see past. The same test is in
    // the control application, which compiles the same shared Redactor.cs.
    static void Redaction()
    {
        var r = new Redactor("tester", "BENCH-PC", @"C:\Users\tester");
        Check(r.Apply("System Serial Number: ABC123XYZ") == "System Serial Number: <redacted>", "a serial at the start of the line");
        Check(r.Apply("     dvi: Device serial: SN-ABC123456789") == "     dvi: Device serial: <redacted>", "a serial behind a setupapi prefix");
        Check(r.Apply("  2026-10-12T01:59:48.123Z level 2 id 411 Device serial number: SN-ABC123456789")
            == "  2026-10-12T01:59:48.123Z level 2 id 411 Device serial number: <redacted>", "a serial in an event line of the diagnostics file");
        Check(r.Apply("StartRecord log: MachineGuid: 11111111-2222-3333-4444-555555555555")
            == "StartRecord log: MachineGuid: <redacted>", "a machine id in a record line");
        // One record of an event is ONE line of XML, so a keyword anywhere in it used to let the rule run
        // to the end of the line and take the message with it. The value of the element that names the
        // keyword goes; every other element of the same line stays.
        const string xml = "<Event><EventData><Data Name=\"AdapterUuid\">1234abcd</Data>"
            + "<Data Name=\"Reason\">the GPU was reset</Data></EventData></Event>";
        var oneLine = r.Apply(xml);
        Check(!oneLine.Contains("1234abcd"), "the UUID of a one-line event record goes");
        Check(oneLine.Contains("<Data Name=\"Reason\">the GPU was reset</Data></EventData></Event>"),
            "and the rest of that line, the reading the report was collected for, stays");
        Check(r.Apply("<Data Name=\"SerialNumber\">SN-ABC123456789</Data><Data Name=\"Code\">43</Data>")
            == "<Data Name=\"SerialNumber\"><redacted></Data><Data Name=\"Code\">43</Data>",
            "a serial in markup goes by itself, and the code beside it stays");
        Check(r.Apply("driver INF: oem42.inf") == "driver INF: oem42.inf", "a line that names no personal value is left alone");
        // The whole file at once, with the line ending it is written with: a rule anchored with $ matches
        // nothing before a carriage return, so the same lines in one CRLF text are the case that matters.
        var text = string.Join("\r\n", new[] {
            "schema amdgpu-wddm.diagnostics/1",
            "     dvi: Device serial: SN-ABC123456789",
            "  2026-10-12T01:59:48.123Z level 4 id 100 MachineGuid: 11111111-2222-3333-4444-555555555555",
            @"device instance: PCI\VEN_1002&DEV_13FE&SUBSYS_13FE1002&REV_C1",
        });
        var done = r.Apply(text);
        Check(!done.Contains("SN-ABC123456789") && !done.Contains("11111111-2222-3333-4444-555555555555"),
            "a CRLF text has its serial and its machine id removed");
        Check(done.Contains("Device serial: <redacted>\r\n") && done.Contains("MachineGuid: <redacted>\r\n"),
            "and keeps the label and the line ending");
        Check(done.Contains("PCI\\VEN_1002&DEV_13FE"), "while the hardware id of that text stays");
        Check(r.Apply(@"device instance: PCI\VEN_1002&DEV_13FE&SUBSYS_13FE1002&REV_C1")
            == @"device instance: PCI\VEN_1002&DEV_13FE&SUBSYS_13FE1002&REV_C1", "the hardware id of the report stays");
        // Train b31: a collected log can name ANOTHER account of the same computer. The shared Redactor.cs rules
        // take those out, so the three cases are checked here as well.
        Check(r.Apply(@"      cmd: C:\Users\otherperson\Downloads\install.cmd")
            == @"      cmd: C:\Users\<user>\Downloads\install.cmd", "another account's profile name goes, and the rest of the path stays");
        Check(r.Apply("      sid: S-1-5-21-3623811015-3361044348-30300820-1013")
            == "      sid: <sid>", "a security identifier goes");
        Check(r.Apply("      <Computer>SOMEBODY-ELSE-PC</Computer>")
            == "      <Computer><computer></Computer>", "the computer of an event entry goes");
        // Generic hardware/product hostnames such as "BC-250" must not corrupt product tokens in diagnostics,
        // while structured hostname fields (XML, UNC paths, labeled Host/Computer fields) are still redacted.
        var generic = new Redactor("tester", "BC-250", @"C:\Users\tester");
        Check(generic.Apply("found (ASRock BC-250), BC-250 EFI Stage, BC-250 GPU")
            == "found (ASRock BC-250), BC-250 EFI Stage, BC-250 GPU",
            "generic BC-250 hostname preserves technical product tokens");
        Check(generic.Apply(@"\\BC-250\share <Computer>BC-250</Computer> {""host"":""BC-250""} {""host_name"":""BC-250""} {""machine-name"":""BC-250""} ComputerName: BC-250")
            == @"\\<computer>\share <Computer><computer></Computer> {""host"":""<computer>""} {""host_name"":""<computer>""} {""machine-name"":""<computer>""} ComputerName: <computer>",
            "generic BC-250 hostname still redacts UNC, XML and labeled/snake_case/kebab-case host fields");
        Check(generic.Apply("host:\r\nBC-250 GPU") == "host:\r\nBC-250 GPU",
            "labeled host rule does not cross newlines");
        var padded = new Redactor("tester", " BC-250 ", @"C:\Users\tester");
        Check(padded.Apply(@"\\BC-250\share ASRock BC-250") == @"\\<computer>\share ASRock BC-250",
            "whitespace-padded generic hostname is trimmed before building rules");
        var blanks = new Redactor("tester", "   ", @"C:\Users\tester");
        Check(blanks.Apply(@"host:   keep") == @"host:   keep",
            "whitespace-only hostname registers no host rules");
        var asrock = new Redactor("tester", "ASRock", @"C:\Users\tester");
        Check(asrock.Apply("found (ASRock BC-250) ComputerName: ASRock") == "found (ASRock BC-250) ComputerName: <computer>",
            "ASRock generic hostname preserves product name while redacting labeled fields");
    }

    static void SupportFileTests()
    {
        var work = Path.Combine(Path.GetTempPath(), "setup-support-test-" + Guid.NewGuid().ToString("N"));
        try
        {
            var pd = Path.Combine(work, "ProgramData");
            var app = Path.Combine(pd, "amdgpu-wddm");
            var tpm = Path.Combine(pd, "BC250", "tpm");
            Directory.CreateDirectory(app);
            Directory.CreateDirectory(tpm);
            File.WriteAllText(Path.Combine(app, "start-confirm.log"), "init: user tester on BENCH-PC\r\n");
            File.WriteAllText(Path.Combine(app, "start-confirm-run.json"), "{\"host\":\"BENCH-PC\",\"exit\":0}\n");
            File.WriteAllText(Path.Combine(app, "dwm-baseline.json"), "{\"schema\":1,\"user\":\"tester\"}\n");
            File.WriteAllText(Path.Combine(tpm, "core.log"), "tpm ready on BENCH-PC for C:\\Users\\tester\r\n");
            var zipPath = Path.Combine(work, "support.zip");
            var r = new Redactor("tester", "BENCH-PC", @"C:\Users\tester");
            SupportFile.Write(zipPath, new EngineClient[0], "summary for BENCH-PC", r, pd);
            using (var z = ZipFile.OpenRead(zipPath))
            {
                foreach (var name in new[] { "setup.txt", "start-confirm.log", "start-confirm-run.json", "dwm-baseline.json", "tpm-core.log" })
                {
                    var e = z.GetEntry(name);
                    Check(e != null, "support file includes " + name);
                    if (e != null)
                    {
                        using (var sr = new StreamReader(e.Open()))
                        {
                            var body = sr.ReadToEnd();
                            Check(!body.Contains("BENCH-PC") && !body.Contains("tester"), "support file redacts " + name);
                        }
                    }
                }
            }
            // Missing files are skipped cleanly without creating empty entries or throwing.
            var emptyPd = Path.Combine(work, "EmptyProgramData");
            Directory.CreateDirectory(emptyPd);
            var zipEmpty = Path.Combine(work, "support-empty.zip");
            SupportFile.Write(zipEmpty, new EngineClient[0], "summary", r, emptyPd);
            using (var z = ZipFile.OpenRead(zipEmpty))
            {
                Equal(1, z.Entries.Count, "support file omits absent ProgramData logs cleanly");
            }
        }
        finally
        {
            try { Directory.Delete(work, true); } catch (Exception) { }
        }
    }

    static void CreateUsbTests(string repo)
    {
        // 1. SetupArgs: --create-usb and --user-downloads positive & negative controls.
        var aUsb = SetupArgs.Parse(new[] { "--create-usb" });
        Check(aUsb.Error == null && aUsb.Mode == "create-usb" && !aUsb.Headless, "create-usb: --create-usb selects create-usb mode");

        var aDl = SetupArgs.Parse(new[] { "--create-usb", "--user-downloads", @"C:\Users\Tester\Downloads" });
        Check(aDl.Error == null && aDl.Mode == "create-usb" && aDl.UserDownloads == @"C:\Users\Tester\Downloads",
            "create-usb: --user-downloads forwards rooted path across UAC");

        Check(SetupArgs.Parse(new[] { "--user-downloads", @"relative\Downloads" }).Error != null,
            "create-usb: --user-downloads refuses relative path");
        Check(SetupArgs.Parse(new[] { "--user-downloads" }).Error != null,
            "create-usb: --user-downloads refuses missing folder");
        Check(SetupArgs.Parse(new[] { "--smoke-loading", "d", "--user-downloads", @"C:\Users\Tester\Downloads" }).Error != null,
            "create-usb: --user-downloads refused with headless mode");
        Check(SetupArgs.Parse(new[] { "--create-usb", "--repair" }).Error != null,
            "create-usb: --create-usb combined with --repair refused");

        // 2. Non-BC-250 local-OS driver install refusal remains strictly enforced!
        var gpuMissing = V("refused", 2, "result.preflight-refused", false, ",\"failed_checks\":[\"gpu.missing\"]");
        Check(gpuMissing.Kind == ViewKind.Problem && gpuMissing.NothingChanged && !gpuMissing.RetryHelps &&
              gpuMissing.FailedChecks.Contains("gpu.missing"),
            "create-usb: non-BC-250 local-OS driver install refusal (gpu.missing) stays strictly enforced");

        string usbFormSrc = File.ReadAllText(Path.Combine(repo, "tools", "win", "amdgpu_wddm_setup", "src", "SetupForm.NagiUsb.cs"));
        int b0 = usbFormSrc.IndexOf("void BuildWelcomeNonBc250(", StringComparison.Ordinal);
        int b1 = b0 >= 0 ? usbFormSrc.IndexOf("void BuildCreateUsb()", b0, StringComparison.Ordinal) : -1;
        string nonBc250Body = b0 >= 0 && b1 > b0 ? usbFormSrc.Substring(b0, b1 - b0) : "";
        Check(nonBc250Body.Length > 0 && !nonBc250Body.Contains("RunPlan") && !nonBc250Body.Contains("RunInstall") &&
              nonBc250Body.Contains("usb.welcome.cta"),
            "create-usb: non-BC-250 welcome screen never offers local driver install and offers Create Nagi Windows 11 USB");

        // 3. LoadingWindow forwards --user-downloads across UAC elevation.
        string loadingSrc = File.ReadAllText(Path.Combine(repo, "tools", "win", "amdgpu_wddm_setup", "src", "LoadingWindow.cs"));
        Check(loadingSrc.Contains("--user-downloads") && loadingSrc.Contains("ResolveKnownDownloadsFolder"),
            "create-usb: LoadingWindow forwards real user Downloads folder across UAC");

        // 4. All usb.* string tables pass G-NOINT and have translations across all 6 languages.
        foreach (var lang in Strings.Languages)
        {
            int usbCount = 0;
            foreach (var kv in Strings.Tables[lang].Entries)
            {
                if (!kv.Key.StartsWith("usb.", StringComparison.Ordinal)) continue;
                usbCount++;
                var hits = NoInternals.Find(kv.Value.Text);
                Check(hits.Count == 0, "create-usb G-NOINT: " + lang + " " + kv.Key + " (" + string.Join(",", hits) + ")");
            }
            Check(usbCount >= 100, "create-usb: " + lang + " has all usb.* strings (" + usbCount + ")");
        }
    }
}
