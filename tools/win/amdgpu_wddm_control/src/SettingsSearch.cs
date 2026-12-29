// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Settings search (WU-009, WU-071): a setting by its name or a common term, in the window's language and in English,
// and a jump to it. The text is normalized before comparing: NFKC (full-width and half-width forms agree), the
// invariant lower case, hiragana as katakana, and no spaces or hyphens ("V-Sync" = "vsync"). Terms for features the
// driver cannot do yet ("HDR", "sharpening") lead to their "Coming later" row; they do not count as the feature.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;

namespace AmdgpuWddmControl
{
    public sealed class SearchEntry
    {
        public string Id, Page;
        public uint Needs;         // what the board must allow for this setting to exist at all; 0: nothing
        internal string Function;  // a setting that uses only one function of the interface
        public bool ComingLater;
        public string Name { get { return Strings.T("search." + Id); } }
    }

    public sealed class SearchHit
    {
        public SearchEntry Entry;
        public int Score;          // 0 name starts with the query, 1 name contains it, 2 a term matches
    }

    public static class SettingsSearch
    {
        // The board interfaces of BoardCapabilities, for the Needs column. A setting that needs one has no card and no
        // search hit on a board that does not report it.
        const uint Fan = BoardCapabilities.Fan, Gpu = BoardCapabilities.Gpu, Cpu = BoardCapabilities.Cpu;

        public static readonly SearchEntry[] Index =
        {
            E("graphics.clock-auto", "graphics", Gpu, "clocks"), E("graphics.clock-ceiling", "graphics", Gpu, "clocks"),
            E("graphics.cores", "graphics", Gpu, "cu-mode"), E("graphics.reset", "graphics"),
            // The cooler profile of these cards sets the envelope of the graphics chip and of the processor, so both
            // interfaces must be there.
            E("graphics.cpu-speed", "graphics", Gpu | Cpu), E("graphics.cpu-limit", "graphics", Gpu | Cpu),
            E("graphics.tuning", "graphics", Gpu | Cpu), E("graphics.cpu-tuning", "graphics", Gpu | Cpu), E("graphics.cpu-cores", "graphics", Gpu | Cpu),
            // The settings for all games (GraphicsSettings.cs); a game's own ones are on the Games page.
            E("graphics.fps", "graphics"), E("graphics.vsync", "graphics"), E("graphics.af", "graphics"), E("graphics.latency", "graphics"),
            // graphics.vk-memory comes back with its row (GraphicsSettings.AwaitingIcd).
            E("graphics.overlay", "graphics"), E("graphics.fsr4", "graphics"), E("graphics.linalg-emu", "graphics"), E("graphics.vk-present", "graphics"),
            // The driver's own switches (DriverFeatures.cs). The card shows them only where the driver can use them.
            E("graphics.compute", "graphics"), E("graphics.gdi", "graphics"),
            // The hardware mouse pointer (HardwarePointerSetting.cs), in the same card wherever the driver is installed.
            E("graphics.hw-pointer", "graphics"),
            E("games.rt", "games"), E("games.present", "games"), E("games.cpu", "games"), E("games.sm", "games"), E("games.cpu-render", "games"),
            E("games.undo", "games"), E("games.add", "games"),
            E("display.resolution", "display"), E("display.scaling", "display"), E("display.identify", "display"), E("display.scale", "display"),
            // The picture on the start screen (BootLogoSetting.cs): a person looks for "boot" or "logo", which are
            // not the words of the card itself. The entry is listed only where the card stands (DriverFeatures.Searchable).
            E(BootLogoSetting.SearchId, "display"),
            E("perf.sensors", "performance"), E("perf.fan", "performance"), E("perf.cache", "performance"),
            // Full fan speed under a heavy load (fan.md rule 10): on the fan card, and the words a person types
            // about it ("loud", "noise") are not the words of the card itself.
            E("perf.fan-boost", "performance", Fan),
            // The ray tracing benchmark card (src/Benchmark.cs): the words a person types when they want a number
            // for their own board ("benchmark", "fps", "score") lead to it.
            E("perf.benchmark", "performance"),
            E("driver.version", "driver"), E("driver.update", "driver"),
            E("system.background", "system"), E("system.updates", "system"), E("system.drivers", "system"), E("system.drive", "system"),
            E("settings.language", "settings"), E("settings.update-start", "settings"), E("settings.recent", "settings"), E("settings.nagi", "settings"),
            E("settings.tips", "settings"), E("settings.animations", "settings"), E("settings.support", "settings"), E("settings.data", "settings"),
            // The Nagi wallpaper (Wallpaper.cs): set it again, or put back the background this account had.
            E("settings.wallpaper", "settings"),
            E("help.repair", "help"), E("help.report", "help"), E("help.restart", "help"), E("help.guides", "help"),
            // How long Windows waits for the graphics (TdrSetting.cs): on the Help page, with the other things a
            // person reaches for when the picture broke.
            E("help.tdr", "help"),
            // "Record game logs" (GameLog.cs): on the same page, because it is what a person is asked for when
            // they report a problem with a game.
            E("help.gamelog", "help"),
            L("later.sharpen", "graphics"), L("later.aa", "graphics"),
            L("later.hdr", "display"), L("later.vrr", "display"),
            L("later.power", "performance"), L("later.cache-clear", "performance"),
        };

        static SearchEntry E(string id, string page, uint needs = 0, string function = null)
        {
            return new SearchEntry { Id = id, Page = page, Needs = needs, Function = function };
        }
        static SearchEntry L(string id, string page) { return new SearchEntry { Id = id, Page = page, ComingLater = true }; }

        // Whether this board has what a setting needs. The card, the search and the keyboard or pad stop ask this one
        // question, so no search hit and no focus stop leads to a setting that the window does not draw on this board.
        // An id that the list does not have needs nothing from the board.
        public static bool AllowedHere(string id)
        {
            var e = Index.FirstOrDefault(x => x.Id == id);
            if (e == null || e.Needs == 0) return true;
            var board = BoardCapabilities.Current;
            return e.Function == null ? board.Allows(e.Needs) : board.HasFunction(e.Function, e.Needs);
        }

        public static string Normalize(string text)
        {
            var s = (text ?? "").Normalize(NormalizationForm.FormKC).ToLowerInvariant();
            var w = new StringBuilder(s.Length);
            foreach (var c in s)
            {
                if (char.IsWhiteSpace(c) || c == '-' || c == '_' || c == '・' || c == '·') continue;
                // Hiragana U+3041-U+3096 -> katakana U+30A1-U+30F6.
                w.Append(c >= 'ぁ' && c <= 'ゖ' ? (char)(c + 0x60) : c);
            }
            return w.ToString();
        }

        static IEnumerable<string> Terms(string language, string id)
        {
            var t = Strings.In(language, "search." + id + ".terms");
            return t.StartsWith("[", StringComparison.Ordinal) ? Enumerable.Empty<string>() : t.Split('|');
        }

        public static List<SearchHit> Find(string query, string language)
        {
            var q = Normalize(query);
            var hits = new List<SearchHit>();
            if (q.Length == 0) return hits;
            foreach (var e in Index)
            {
                int score = int.MaxValue;
                foreach (var lang in new[] { language, "en" }.Distinct())
                {
                    var name = Normalize(Strings.In(lang, "search." + e.Id));
                    if (name.StartsWith(q, StringComparison.Ordinal)) score = Math.Min(score, 0);
                    else if (name.Contains(q)) score = Math.Min(score, 1);
                    else
                    {
                        // A term that contains the whole query beats a query that only contains a term ("FPS limit"
                        // is the frame-rate limit, not every setting with "limit" among its terms).
                        var terms = Terms(lang, e.Id).Select(Normalize).Where(t => t.Length > 0).ToList();
                        if (terms.Any(t => t.Contains(q))) score = Math.Min(score, 2);
                        else if (q.Length >= 3 && terms.Any(t => q.Contains(t))) score = Math.Min(score, 3);
                    }
                }
                if (score != int.MaxValue) hits.Add(new SearchHit { Entry = e, Score = score });
            }
            return hits.OrderBy(h => h.Score).ThenBy(h => Array.IndexOf(Index, h.Entry)).ToList();
        }
    }
}
