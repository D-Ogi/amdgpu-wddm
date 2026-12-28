// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host tests of the Games place without a window (src/GamesPage.cs): which games the list holds and in which order,
// which of them are hidden, which pick becomes which action, and what the two reset buttons pick. The window held
// these decisions before, where no test could reach them.
using System;
using System.Collections.Generic;
using System.Linq;
using AmdgpuWddmControl;

static partial class UnitTests
{
    const string WindowsDir = @"C:\Windows";

    static RecentLaunch GameLaunch(string image, string path, int daysAgo, bool d3d12 = false)
    {
        return new RecentLaunch
        {
            Image = image,
            Path = path,
            LastLaunchUtc = new DateTime(2026, 12, 1, 12, 0, 0, DateTimeKind.Utc).AddDays(-daysAgo),
            Apis = d3d12 ? RecentLaunches.ApiD3D12 : 0u,
        };
    }

    static AppPrefs GamePrefs(bool supportOptions = false, string[] hidden = null, string[] shown = null)
    {
        var prefs = new AppPrefs(new MemoryPrefStore());
        if (supportOptions) prefs.ShowSupportOptions = true;
        if (hidden != null) prefs.HiddenGames = new HashSet<string>(hidden, StringComparer.OrdinalIgnoreCase);
        if (shown != null) prefs.ShownGames = new HashSet<string>(shown, StringComparer.OrdinalIgnoreCase);
        return prefs;
    }

    static string Images(IEnumerable<GameEntry> list) { return string.Join(",", list.Select(e => e.Image)); }

    static void GamesPageTests()
    {
        Strings.Language = "en";
        GamesList();
        GamesHidden();
        GamesPendings();
        GamesEditing();
    }

    // ---- the list ------------------------------------------------------------------------------------------------

    static void GamesList()
    {
        var snap = new RecoverySnapshot
        {
            DriverInstalled = true,
            GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
            {
                { "stored.exe", "raytracing-tier-off" }, { "empty.exe", "" }, { "not a game", "raytracing-tier-off" },
            },
            DefaultApplications = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "recommended.exe", "present-cached" } },
            GfxKeys = new List<GfxKey>
            {
                GKey(GraphicsSettings.AppPath(GraphicsSettings.GraphicsPath, "owngfx.exe"), 0, "FrameRateLimit", 60),
                GKey(GraphicsSettings.AppPath(GraphicsSettings.GraphicsPath, "nogfx.exe"), 0, "SomethingElse", 1),
            },
        };
        var recent = new List<RecentLaunch>
        {
            GameLaunch("old.exe", @"D:\Games\old\old.exe", 9),
            // One line for each file name: the newer launch gives the path and the API, the older one is folded in.
            GameLaunch("twice.exe", @"D:\Games\a\twice.exe", 5),
            GameLaunch("twice.exe", @"D:\Games\b\twice.exe", 1, true),
            GameLaunch("not a game", @"D:\Games\bad\x.exe", 2),
        };
        var picks = new GamePicks();
        picks.Added.Add("added.exe");
        picks.Groups["edited.exe"] = new Dictionary<string, bool> { { "rt", false } };
        picks.Gfx["gfxedited.exe"] = new Dictionary<string, string> { { "FrameRateLimit", "144" } };
        var list = GamesPage.Entries(snap, recent, GamePrefs(), picks, WindowsDir);

        Equal(1, list.Count(e => e.Image == "twice.exe"), "games: one line for each file name");
        var twice = list.First(e => e.Image == "twice.exe");
        Equal(@"D:\Games\b\twice.exe", twice.Path, "games: the newer launch gives the path");
        Check(twice.D3D12, "games: the newer launch gives the graphics interface");
        Check(!list.Any(e => e.Image == "not a game"), "games: a file name outside the contract is left out of the list");
        Check(list.Any(e => e.Image == "stored.exe" && e.Stored == "raytracing-tier-off"), "games: a stored value puts a game in the list");
        var empty = list.FirstOrDefault(e => e.Image == "empty.exe");
        Check(empty != null && empty.Stored == null, "games: an empty stored value is a line without a value");
        Check(list.Any(e => e.Image == "recommended.exe" && e.Recommended == "present-cached"), "games: a recommended value puts a game in the list");
        Check(list.Any(e => e.Image == "owngfx.exe" && e.OwnGfx), "games: a game with settings of its own is in the list");
        Check(!list.Any(e => e.Image == "nogfx.exe"), "games: a key with no setting of ours is not a game with settings");
        Check(list.Any(e => e.Image == "added.exe"), "games: a game added by hand is in the list");
        Check(list.Any(e => e.Image == "edited.exe") && list.Any(e => e.Image == "gfxedited.exe"), "games: an unsaved change keeps its game in the list");
        Equal("raytracing-tier-off", GamesPage.Stored(snap, "stored.exe"), "games: Stored reads the game's value");
        Equal(null, GamesPage.Stored(snap, "empty.exe"), "games: an empty value counts as none");
        Equal(null, GamesPage.Stored(snap, "absent.exe"), "games: a game without a value has none");
        Equal("present-cached", GamesPage.Recommended(snap, "recommended.exe"), "games: Recommended reads the release's value");
        Equal(null, GamesPage.Recommended(snap, "stored.exe"), "games: a game the release does not name has no recommended value");

        // The order: the most recent launch first, then the games without one by name.
        var order = GamesPage.Entries(snap, recent, GamePrefs(), new GamePicks(), WindowsDir);
        Equal("twice.exe,old.exe,empty.exe,owngfx.exe,recommended.exe,stored.exe", Images(order), "games: the newest launch first, then the rest by name");
        Check(order.SkipWhile(e => e.LastLaunch != null).All(e => e.LastLaunch == null), "games: every launched game stands before every other one");
        var byName = new GamePicks { SortByName = true };
        Equal("empty.exe,old.exe,owngfx.exe,recommended.exe,stored.exe,twice.exe", Images(GamesPage.Entries(snap, recent, GamePrefs(), byName, WindowsDir)),
            "games: sorted by name, the launch does not count");
    }

    // ---- what the list hides -------------------------------------------------------------------------------------

    static void GamesHidden()
    {
        var snap = new RecoverySnapshot { DriverInstalled = true };
        var recent = new List<RecentLaunch>
        {
            GameLaunch("game.exe", @"D:\Games\game.exe", 1),
            GameLaunch("msedge.exe", @"C:\Program Files\Microsoft\Edge\Application\msedge.exe", 2),
            GameLaunch("SnippingTool.exe", @"C:\Windows\System32\SnippingTool.exe", 3),
        };
        var plain = GamesPage.Entries(snap, recent, GamePrefs(), new GamePicks(), WindowsDir);
        Equal(LaunchKind.Game, plain.First(e => e.Image == "game.exe").Kind, "games: a game in any folder is a game");
        Equal(LaunchKind.Browser, plain.First(e => e.Image == "msedge.exe").Kind, "games: a web browser is no game");
        Equal(LaunchKind.Windows, plain.First(e => e.Image == "SnippingTool.exe").Kind, "games: a program below the Windows folder is no game");
        Check(!plain.First(e => e.Image == "game.exe").Hidden, "games: a game is shown");
        Check(plain.First(e => e.Image == "msedge.exe").Hidden && plain.First(e => e.Image == "SnippingTool.exe").Hidden,
            "games: what is no game is hidden until the person asks for it");

        var shown = GamesPage.Entries(snap, recent, GamePrefs(shown: new[] { "msedge.exe" }), new GamePicks(), WindowsDir);
        Check(!shown.First(e => e.Image == "msedge.exe").Hidden, "games: a browser the person asked to see is shown");
        var hidden = GamesPage.Entries(snap, recent, GamePrefs(hidden: new[] { "game.exe" }), new GamePicks(), WindowsDir);
        Check(hidden.First(e => e.Image == "game.exe").Hidden, "games: a game the person hid is hidden");

        // A game added by hand counts as a game, whatever its name says, because no path was recorded for it.
        var added = new GamePicks();
        added.Added.Add("msedge.exe");
        var byHand = GamesPage.Entries(snap, recent, GamePrefs(), added, WindowsDir);
        Equal(LaunchKind.Game, byHand.First(e => e.Image == "msedge.exe").Kind, "games: a game added by hand is a game");
        Check(!byHand.First(e => e.Image == "msedge.exe").Hidden, "games: a game added by hand is shown");
    }

    // ---- the pending actions -------------------------------------------------------------------------------------

    static RecoverySnapshot GfxSnapshot(string stored = null)
    {
        return new RecoverySnapshot
        {
            DriverInstalled = true,
            GameProfiles = stored == null ? new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
                : new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", stored } },
            GfxKeys = new List<GfxKey> { GKey(GraphicsSettings.GraphicsPath, 1, "FrameRateLimit", 60) },
        };
    }

    static void GamesPendings()
    {
        var snap = GfxSnapshot();
        var picks = new GamePicks();
        Equal(0, GamesPage.Pendings(snap, picks).Count, "games: nothing picked, nothing to do");

        // A switch alone, a setting alone, and both for one game.
        picks.Groups["witcher3.exe"] = new Dictionary<string, bool> { { "rt", false } };
        var one = GamesPage.Pendings(snap, picks);
        Equal(1, one.Count, "games: one edited game, one action");
        Check(one[0].Profile != null && one[0].Profile.Kind == ProfileWriteKind.Set && one[0].Profile.Value == "raytracing-tier-off",
            "games: a switch becomes one value of the game: " + (one[0].Profile == null ? "none" : one[0].Profile.Value));
        Check(one[0].Gfx == null, "games: a switch alone changes no registry setting");

        picks.Gfx["witcher3.exe"] = new Dictionary<string, string> { { "FrameRateLimit", "144" } };
        var both = GamesPage.Pendings(snap, picks);
        Equal(1, both.Count, "games: the switches and the settings of one game are one action");
        Check(both[0].Profile != null && both[0].Gfx != null, "games: that action carries both parts");
        Equal("FrameRateLimit=144", GraphicsSettings.FormatEdits(both[0].Gfx), "games: the action carries the picked setting");

        // A pick that equals the stored value is no change, so there is no action for it.
        var stored = GfxSnapshot("raytracing-tier-off");
        var same = new GamePicks();
        same.Groups["witcher3.exe"] = new Dictionary<string, bool> { { "rt", false } };
        Equal(0, GamesPage.Pendings(stored, same).Count, "games: a switch that is stored already is no action");

        // A setting outside the contract plans nothing instead of throwing.
        var bad = new GamePicks();
        bad.Gfx["witcher3.exe"] = new Dictionary<string, string> { { "FrameRateLimit", "7" } };
        Equal(0, GamesPage.GfxWrites(snap, bad, "witcher3.exe").Count, "games: a value outside the contract writes nothing");
        Equal(0, GamesPage.Pendings(snap, bad).Count, "games: and it is no action");
        var unreadable = new RecoverySnapshot { DriverInstalled = true };
        var readable = new GamePicks();
        readable.Gfx["witcher3.exe"] = new Dictionary<string, string> { { "FrameRateLimit", "144" } };
        Equal(0, GamesPage.GfxWrites(unreadable, readable, "witcher3.exe").Count, "games: keys that cannot be read write nothing");

        // An unknown group id is dropped, and the other games keep their actions. The list is by file name.
        var many = new GamePicks();
        many.Groups["b.exe"] = new Dictionary<string, bool> { { "rt", false } };
        many.Groups["a.exe"] = new Dictionary<string, bool> { { "no-such-group", true } };
        many.Groups["c.exe"] = new Dictionary<string, bool> { { "present", true } };
        var sorted = GamesPage.Pendings(snap, many);
        Equal("b.exe,c.exe", string.Join(",", sorted.Select(p => p.Image)), "games: the actions stand by file name, an unknown switch is dropped");
    }

    // ---- the picks a click records -------------------------------------------------------------------------------

    static void GamesEditing()
    {
        var snap = GfxSnapshot();
        var picks = new GamePicks();
        var rt = GameGroups.Find("rt");
        var present = GameGroups.Find("present");

        // Ray tracing is on while the game names no switch, so picking "on" again records nothing.
        GamesPage.EditGroup(snap, picks, "witcher3.exe", rt, true);
        Check(!picks.HasEdits && !picks.Edited("witcher3.exe"), "games: a pick that equals the stored state records nothing");
        GamesPage.EditGroup(snap, picks, "witcher3.exe", rt, false);
        Check(picks.HasEdits && picks.Edited("witcher3.exe"), "games: a pick that changes the state is recorded");
        GamesPage.EditGroup(snap, picks, "witcher3.exe", rt, true);
        Check(!picks.HasEdits, "games: picking the stored state again takes the pick away, and the empty game with it");
        Check(!picks.Groups.ContainsKey("witcher3.exe"), "games: no empty entry is left behind");

        // Two groups of one game, then one of them back.
        GamesPage.EditGroup(snap, picks, "witcher3.exe", rt, false);
        GamesPage.EditGroup(snap, picks, "witcher3.exe", present, true);
        Equal(2, picks.Groups["witcher3.exe"].Count, "games: two picks of one game stand together");
        GamesPage.EditGroup(snap, picks, "witcher3.exe", present, false);
        Equal(1, picks.Groups["witcher3.exe"].Count, "games: one pick back leaves the other one");

        // Saved and discarded.
        picks.Gfx["other.exe"] = new Dictionary<string, string> { { "VSync", "1" } };
        Check(picks.Edited("other.exe") && picks.EditedGames.Count() == 2, "games: a picked setting counts as an edit of its game");
        picks.Saved("witcher3.exe");
        Check(!picks.Edited("witcher3.exe") && picks.HasEdits, "games: a saved game loses its picks, the others keep theirs");
        picks.Discard();
        Check(!picks.HasEdits, "games: Discard drops every pick of the page");

        // "Use the recommended settings": every group follows the release's value, and the registry settings stay.
        // The game has the diagnostic switch stored, which the release does not recommend.
        var rec = new RecoverySnapshot
        {
            DriverInstalled = true,
            GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "replay-log" } },
            DefaultApplications = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "present-cached,present-noprimary" } },
            GfxKeys = new List<GfxKey> { GKey(GraphicsSettings.AppPath(GraphicsSettings.GraphicsPath, "witcher3.exe"), 0, "VSync", 1) },
        };
        var toRec = new GamePicks();
        GamesPage.Reset(rec, GamePrefs(), toRec, "witcher3.exe", true);
        Equal(true, toRec.Groups["witcher3.exe"]["present"], "games: the recommended value turns the group on");
        Check(!toRec.Gfx.ContainsKey("witcher3.exe"), "games: the recommended settings leave the registry settings of the game");

        // The diagnostic group is shown with the support options only, so without them a reset leaves it stored and
        // with them it goes, because the release does not recommend it.
        Check(!toRec.Groups["witcher3.exe"].ContainsKey("diag"), "games: without the support options a reset does not pick the diagnostic switch");
        Check(GamesPage.Pendings(rec, toRec)[0].Profile.Value.Contains("replay-log"), "games: so the stored diagnostic switch stays");
        var withSupport = new GamePicks();
        GamesPage.Reset(rec, GamePrefs(true), withSupport, "witcher3.exe", true);
        Equal(false, withSupport.Groups["witcher3.exe"]["diag"], "games: with the support options the reset takes the diagnostic switch off");
        Check(!GamesPage.Pendings(rec, withSupport)[0].Profile.Value.Contains("replay-log"), "games: and the action drops it");

        // "Use the driver defaults" puts the registry settings of the game back to "Same as all games".
        var toNone = new GamePicks();
        GamesPage.ResetGfx(rec, toNone, "witcher3.exe");
        Equal("VSync=unset", GraphicsSettings.FormatEdits(toNone.Gfx["witcher3.exe"]), "games: the driver defaults give the game's settings back");
        var nothingStored = new GamePicks();
        GamesPage.ResetGfx(GfxSnapshot(), nothingStored, "witcher3.exe");
        Check(!nothingStored.Gfx.ContainsKey("witcher3.exe"), "games: a game without settings of its own gets no pick from the reset");

        // "Use the driver defaults" puts each group in the state a game without a value of its own is in. For a group
        // whose switches take something away, that state is on. A game with no value of its own therefore has nothing
        // to do, and a game with a value has its value removed, not replaced by the off switches.
        var plainGame = new RecoverySnapshot { DriverInstalled = true, GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) };
        var defaults = new GamePicks();
        GamesPage.Reset(plainGame, GamePrefs(), defaults, "witcher3.exe", false);
        Check(!defaults.HasEdits, "games: the driver defaults on a game without a value of its own pick nothing");
        var hadValue = new RecoverySnapshot
        {
            DriverInstalled = true,
            GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "present-cached,present-noprimary" } },
        };
        var back = new GamePicks();
        GamesPage.Reset(hadValue, GamePrefs(), back, "witcher3.exe", false);
        var backPlan = GamesPage.Pendings(hadValue, back);
        Equal(1, backPlan.Count, "games: the driver defaults on a game with a value are one action");
        Equal(ProfileWriteKind.Delete, backPlan[0].Profile.Kind, "games: that action removes the value of the game, it writes no switch");

        // A name the catalog does not know stays in the value. The reset of such a game cannot remove the value: it
        // writes the value again with the unknown name, and with the known switches of the shown groups gone.
        var withUnknown = new RecoverySnapshot
        {
            DriverInstalled = true,
            GameProfiles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { { "witcher3.exe", "present-noprimary,some-future-switch" } },
        };
        var kept = new GamePicks();
        GamesPage.Reset(withUnknown, GamePrefs(), kept, "witcher3.exe", false);
        var keptPlan = GamesPage.Pendings(withUnknown, kept);
        Equal(1, keptPlan.Count, "games: the driver defaults on a game with an unknown name are one action");
        Equal(ProfileWriteKind.Set, keptPlan[0].Profile.Kind, "games: that action writes the value again, it removes nothing it does not know");
        Equal("some-future-switch", keptPlan[0].Profile.Value, "games: the unknown name is what stays in the value");
    }
}
