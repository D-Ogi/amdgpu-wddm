// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Per-game compatibility settings in plain groups (WU-028) over the existing D3D12 switches (F-PROF), with the origin
// of each value (WU-015: driver default, recommended by the installer, this game). A group the user does not touch
// keeps its exact tokens, partial groups included, and names the app does not know are always kept (A6, G-PROF): an
// edit that changes nothing writes nothing. The diagnostic switches and unknown names are shown only with the
// support options; they are never dropped.
using System;
using System.Collections.Generic;
using System.Linq;

namespace AmdgpuWddmControl
{
    public enum GroupState { Off, On, Partial }
    public enum ValueOrigin { DriverDefault, Recommended, ThisGame }

    public sealed class GameGroup
    {
        public string Id;
        public string[] Tokens;
        public bool SupportOnly;
        // An Invert group names the off switches of behaviours the driver does by default (Profiles.cs): the box
        // is checked while the value names none of them, and turning it off writes them all. The group's title
        // keeps naming the feature, so what the user reads does not change with the name of the switch.
        public bool Invert;
        public string Title { get { return Strings.T("game.group." + Id); } }
        public string Explain { get { return Strings.T("game.group." + Id + ".explain"); } }
        public string Cost { get { return Strings.T("game.group." + Id + ".cost"); } }
    }

    public static class GameGroups
    {
        public static readonly GameGroup[] All =
        {
            new GameGroup { Id = "rt", Tokens = new[] { "raytracing-tier-off" }, Invert = true },
            new GameGroup { Id = "present", Tokens = new[] { "present-noprimary", "present-cached" } },
            // async-pso-off joins this group because it is the same kind of switch as deferred-replay-off: the
            // driver's own use of the other cores, which this one box gives up as a set (BD-158).
            new GameGroup { Id = "cpu", Tokens = new[] { "recording-bind-off", "retire-handoff-off", "deferred-replay-off", "direct-entry-off", "async-pso-off" }, Invert = true },
            new GameGroup { Id = "diag", Tokens = new[] { "replay-log" }, SupportOnly = true },
        };

        public static GameGroup Find(string id) { return All.FirstOrDefault(g => g.Id == id); }

        static List<string> Names(string value) { var v = Profiles.Parse(value); return v.Known.Concat(v.Unknown).ToList(); }

        public static GroupState State(GameGroup g, string value)
        {
            var names = new HashSet<string>(Names(value));
            int n = g.Tokens.Count(names.Contains);
            if (g.Invert) return n == 0 ? GroupState.On : n == g.Tokens.Length ? GroupState.Off : GroupState.Partial;
            return n == 0 ? GroupState.Off : n == g.Tokens.Length ? GroupState.On : GroupState.Partial;
        }

        // The state a game with no value of its own is in: Off for a group of opt-in names, On for an Invert group,
        // whose names subtract from what the driver already does.
        public static GroupState Default(GameGroup g) { return g.Invert ? GroupState.On : GroupState.Off; }

        // stored: the game's stored value, null when the game has no key; recommended: the release's value for this
        // file name (manifest defaults.d3d12_applications), null when none.
        public static ValueOrigin Origin(GameGroup g, string stored, string recommended)
        {
            if (stored == null) return ValueOrigin.DriverDefault;
            var def = Default(g);
            var now = State(g, stored);
            if (recommended != null && State(g, recommended) != def && now == State(g, recommended)) return ValueOrigin.Recommended;
            return now == def ? ValueOrigin.DriverDefault : ValueOrigin.ThisGame;
        }

        public static string OriginText(ValueOrigin o)
        {
            return Strings.T(o == ValueOrigin.DriverDefault ? "game.origin.driver" : o == ValueOrigin.Recommended ? "game.origin.recommended" : "game.origin.game");
        }

        // The names after the user's changes: untouched groups and unknown names exactly as stored, a changed group
        // fully on or fully off.
        public static List<string> Apply(string stored, IDictionary<string, bool> changes)
        {
            var names = Names(stored);
            foreach (var c in changes ?? new Dictionary<string, bool>())
            {
                var g = Find(c.Key);
                if (g == null) throw new ArgumentException("unknown group " + c.Key);
                names.RemoveAll(n => g.Tokens.Contains(n));
                if (c.Value != g.Invert) names.AddRange(g.Tokens);
            }
            return names;
        }

        // The write of an edit, or None when it changes nothing (the settings rule: no names = remove the key).
        // shaderModelEdited: the person changed the game's shader model limit, so the old switches for it go
        // (OldShaderModel).
        public static ProfileWrite Plan(string image, string stored, IDictionary<string, bool> changes, bool shaderModelEdited = false)
        {
            var names = Apply(stored, changes);
            if (shaderModelEdited) names.RemoveAll(OldShaderModel.Names.Contains);
            return Profiles.PlanWrite(image, stored, names);
        }

        // The names that only the support view shows: the diagnostic group and names outside the catalog.
        public static List<string> Hidden(string stored)
        {
            var v = Profiles.Parse(stored);
            return v.Known.Where(n => All.Any(g => g.SupportOnly && g.Tokens.Contains(n))).Concat(v.Unknown).ToList();
        }
    }

    // The two switches with which earlier releases stored the highest shader model of a game. The setting ShaderModelLimit
    // (GraphicsSettings.cs) has replaced them, and the driver still obeys them for a game without a value of its own. The
    // window shows a stored switch as the game's value of that setting. It removes both when the person chooses another
    // value, and it writes neither.
    public static class OldShaderModel
    {
        const string Setting = "ShaderModelLimit";
        public static readonly string[] Names = { "shader-model-67-off", "shader-model-68-off" };

        // The value of the setting that a game's stored switches mean; null for none, and for every other setting. The
        // first switch wins over the second one, as in the driver (driver/umd/d3d12/shader-model-limit.h).
        public static string Limit(GfxSetting s, string stored)
        {
            if (s.Name != Setting) return null;
            var names = Profiles.Parse(stored).Known;
            return names.Contains(Names[0]) ? "606" : names.Contains(Names[1]) ? "607" : null;
        }

        public static string Limit(GfxSetting s, IDictionary<string, string> profiles, string image)
        {
            string stored;
            return profiles != null && profiles.TryGetValue(image, out stored) ? Limit(s, stored) : null;
        }

        public static bool Edited(IDictionary<string, string> edits) { return edits != null && edits.ContainsKey(Setting); }
    }
}
