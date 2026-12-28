// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Games place without a window: which games the list holds, in which order, which of them are hidden, what a
// person picked and has not saved, and which action each pick becomes. MainForm.Games.cs draws the result and sends
// the clicks back; it decides nothing. The switches of one game are in GameGroups.cs and its registry settings in
// GraphicsSettings.cs; this class joins them for one page. Pure: it reads the snapshot and the preferences, knows no
// window class, and writes nothing.
using System;
using System.Collections.Generic;
using System.Linq;

namespace AmdgpuWddmControl
{
    // One line of the list. There is one line for each file name, because a profile is per file name: two folders
    // with the same program share one line.
    public sealed class GameEntry
    {
        public string Image, Path, Stored, Recommended;
        public DateTime? LastLaunch;
        public bool D3D12;
        public bool Hidden;
        public bool OwnGfx;                         // has graphics or Vulkan settings of its own
        public LaunchKind Kind;                     // what its last recorded launch is; Game when it has none
    }

    // The changes of one game that Apply sends as one game-profile action: its switches, its graphics settings or both.
    public sealed class GamePending
    {
        public string Image;
        public ProfileWrite Profile;                // null: the switches do not change
        public Dictionary<string, string> Gfx;      // null: the graphics settings do not change
    }

    // What a person picked on the Games page and has not saved yet. The place holds these values, not the window, so
    // that another window draws the same page without fields of its own.
    public sealed class GamePicks
    {
        // game -> group id -> on. A group that is in that state already is not in the map, so nothing is rewritten.
        public readonly Dictionary<string, Dictionary<string, bool>> Groups =
            new Dictionary<string, Dictionary<string, bool>>(StringComparer.OrdinalIgnoreCase);
        // game -> setting name -> the chosen value, null for "Same as all games".
        public readonly Dictionary<string, Dictionary<string, string>> Gfx =
            new Dictionary<string, Dictionary<string, string>>(StringComparer.OrdinalIgnoreCase);
        // The games a person added by hand: they have no recorded launch and no stored value yet.
        public readonly HashSet<string> Added = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        public string Shown;                        // the game the editor shows; null: none
        public bool SortByName;                     // false: the game with the most recent launch first
        public bool ShowHidden;

        public bool Edited(string image) { return Groups.ContainsKey(image) || Gfx.ContainsKey(image); }
        public bool HasEdits { get { return Groups.Count > 0 || Gfx.Count > 0; } }
        public IEnumerable<string> EditedGames { get { return Groups.Keys.Concat(Gfx.Keys); } }
        public void Discard() { Groups.Clear(); Gfx.Clear(); }
        public void Saved(string image) { Groups.Remove(image); Gfx.Remove(image); }
    }

    public static class GamesPage
    {
        // The value this game has stored, or null when it has none. An empty value counts as none.
        public static string Stored(RecoverySnapshot s, string image)
        {
            string v;
            return s != null && s.GameProfiles != null && s.GameProfiles.TryGetValue(image, out v) && v.Length > 0 ? v : null;
        }

        // The value the installed release recommends for this game, or null when it recommends none.
        public static string Recommended(RecoverySnapshot s, string image)
        {
            string v;
            return s != null && s.DefaultApplications != null && s.DefaultApplications.TryGetValue(image, out v) ? v : null;
        }

        // One registry setting of one game, with the value that an earlier release stored as a D3D12 switch.
        public static GfxView ViewOf(RecoverySnapshot s, GfxSetting setting, string image)
        {
            return GraphicsSettings.View(setting, s.GfxKeys, image, OldShaderModel.Limit(setting, Stored(s, image)));
        }

        // The list: every game that has a recorded launch, a stored value, a recommended value, settings of its own,
        // an entry a person added, or an unsaved change. windowsDir is the Windows folder, which decides what counts
        // as a part of Windows.
        public static List<GameEntry> Entries(RecoverySnapshot s, IList<RecentLaunch> recent, AppPrefs prefs, GamePicks picks, string windowsDir)
        {
            var map = new Dictionary<string, GameEntry>(StringComparer.OrdinalIgnoreCase);
            Func<string, GameEntry> get = image =>
            {
                GameEntry e;
                if (!map.TryGetValue(image, out e)) map[image] = e = new GameEntry { Image = image };
                return e;
            };
            foreach (var r in recent ?? new List<RecentLaunch>())
            {
                if (!Profiles.IsValidImage(r.Image)) continue;
                var e = get(r.Image);
                if (e.LastLaunch == null || r.LastLaunchUtc > e.LastLaunch) { e.LastLaunch = r.LastLaunchUtc; e.Path = r.Path; e.D3D12 = r.D3D12; }
            }
            if (s.GameProfiles != null) foreach (var kv in s.GameProfiles) if (Profiles.IsValidImage(kv.Key)) get(kv.Key).Stored = kv.Value.Length == 0 ? null : kv.Value;
            if (s.DefaultApplications != null) foreach (var kv in s.DefaultApplications) if (Profiles.IsValidImage(kv.Key)) get(kv.Key).Recommended = kv.Value;
            if (s.GfxKeys != null)
                foreach (var image in GraphicsSettings.Games(s.GfxKeys)) if (GraphicsSettings.HasOwn(s.GfxKeys, image)) get(image).OwnGfx = true;
            foreach (var a in picks.Added) get(a);
            foreach (var g in picks.EditedGames) get(g);
            // A web browser, a part of Windows or a game store's client is not offered as a game, unless the person
            // asked to see it (ShownGames) or added it by hand. Only the recorded path decides (LaunchKinds).
            var hidden = prefs.HiddenGames;
            var shownAnyway = prefs.ShownGames;
            foreach (var e in map.Values)
            {
                e.Kind = e.Path == null || picks.Added.Contains(e.Image) ? LaunchKind.Game : LaunchKinds.Of(e.Path, windowsDir);
                e.Hidden = LaunchKinds.Hidden(e.Image, e.Kind, hidden, shownAnyway);
            }
            var list = map.Values.ToList();
            if (picks.SortByName) list.Sort((a, b) => string.Compare(a.Image, b.Image, StringComparison.OrdinalIgnoreCase));
            else list = list.OrderByDescending(e => e.LastLaunch ?? DateTime.MinValue).ThenBy(e => e.Image, StringComparer.OrdinalIgnoreCase).ToList();
            return list;
        }

        // The registry writes of one game's picked settings. Empty when nothing is picked, when the keys could not be
        // read, or when a pick is outside the contract.
        public static List<RegWrite> GfxWrites(RecoverySnapshot s, GamePicks picks, string image)
        {
            Dictionary<string, string> edits;
            if (s.GfxKeys == null || !picks.Gfx.TryGetValue(image, out edits) || edits.Count == 0) return new List<RegWrite>();
            try { return GraphicsSettings.PlanWrites(s.GfxKeys, image, edits); }
            catch (ArgumentException) { return new List<RegWrite>(); }
        }

        // The pending changes of the page, one for each edited game that changes something, by file name.
        public static List<GamePending> Pendings(RecoverySnapshot s, GamePicks picks)
        {
            var list = new List<GamePending>();
            var images = new HashSet<string>(picks.EditedGames, StringComparer.OrdinalIgnoreCase);
            foreach (var image in images.OrderBy(i => i, StringComparer.OrdinalIgnoreCase))
            {
                var g = new GamePending { Image = image };
                Dictionary<string, bool> changes;
                picks.Groups.TryGetValue(image, out changes);
                Dictionary<string, string> gfx;
                picks.Gfx.TryGetValue(image, out gfx);
                try
                {
                    var w = GameGroups.Plan(image, Stored(s, image), changes ?? new Dictionary<string, bool>(), OldShaderModel.Edited(gfx));
                    if (w.Kind != ProfileWriteKind.None) g.Profile = w;
                }
                catch (ArgumentException) { }
                if (GfxWrites(s, picks, image).Count > 0) g.Gfx = picks.Gfx[image];
                if (g.Profile != null || g.Gfx != null) list.Add(g);
            }
            return list;
        }

        // Records one switch of one game. A choice that equals the stored state is no change, so the pick goes away
        // again and the value is never rewritten by looking at it.
        public static void EditGroup(RecoverySnapshot s, GamePicks picks, string image, GameGroup g, bool on)
        {
            Dictionary<string, bool> changes;
            if (!picks.Groups.TryGetValue(image, out changes)) picks.Groups[image] = changes = new Dictionary<string, bool>();
            var stored = GameGroups.State(g, Stored(s, image));
            if (stored == (on ? GroupState.On : GroupState.Off)) changes.Remove(g.Id); else changes[g.Id] = on;
            if (changes.Count == 0) picks.Groups.Remove(image);
        }

        // "Recommended" or "the driver defaults" for one game: every group the page shows follows the choice. The
        // driver defaults are the state of a game that has no value of its own, which is on for a group whose
        // switches take something away (GameGroups.Default). They also put the game's registry settings back to
        // "Same as all games"; "Recommended" leaves them, because the installer recommends none.
        public static void Reset(RecoverySnapshot s, AppPrefs prefs, GamePicks picks, string image, bool recommended)
        {
            string rec = recommended ? Recommended(s, image) : null;
            foreach (var g in GameGroups.All.Where(x => !x.SupportOnly || prefs.ShowSupportOptions))
                EditGroup(s, picks, image, g, rec != null ? GameGroups.State(g, rec) != GroupState.Off : GameGroups.Default(g) == GroupState.On);
            if (!recommended) ResetGfx(s, picks, image);
        }

        // Every graphics and Vulkan setting of one game back to "Same as all games".
        public static void ResetGfx(RecoverySnapshot s, GamePicks picks, string image)
        {
            if (s.GfxKeys == null) return;
            var edits = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (var setting in GraphicsSettings.All.Where(x => !x.GlobalOnly))
                if (ViewOf(s, setting, image).Game.State != GfxState.Absent) edits[setting.Name] = null;
            if (edits.Count > 0) picks.Gfx[image] = edits; else picks.Gfx.Remove(image);
        }
    }
}
