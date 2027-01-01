// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Per-application D3D12 profiles: the REG_SZ value "Experiment" of HKLM\SOFTWARE\amdgpu-wddm\D3D12\Applications\
// <image file name>, read by the D3D12 shell once per process when the process has no AMDGPU_WDDM_D3D12_EXPERIMENT
// (driver/umd/d3d12/ddi-trace.h). Syntax: lower-case letters, digits, hyphens and commas, at most 255 characters;
// unknown names are ignored by the shell. This file is pure (no registry): ProfileStore does the I/O.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;

namespace AmdgpuWddmControl
{
    public sealed class ProfileSwitch
    {
        public string Token, Title, Description;
        public ProfileSwitch(string token, string title, string description) { Token = token; Title = title; Description = description; }
    }

    public enum ProfileWriteKind { None, Set, Delete }

    public sealed class ProfileWrite
    {
        public string Image, Value;
        public ProfileWriteKind Kind;
    }

    public sealed class ProfileValue
    {
        public readonly List<string> Known = new List<string>();     // catalog switches, in catalog order
        public readonly List<string> Unknown = new List<string>();   // other names: shown as their own check boxes
    }

    public static class Profiles
    {
        public const string RegistryPath = @"SOFTWARE\amdgpu-wddm\D3D12\Applications";
        public const string ValueName = "Experiment";
        public const int MaxLength = 255;

        // The switches of the shell that this application offers. The shell declares every name that it reads in
        // one table with a class per name (driver/umd/d3d12/ddi-trace.h, kD3D12Switches, and experiment-class.h).
        // This catalog holds Feature names only: with such a switch set the driver still obeys its contracts. A
        // Lab name is never here, because it turns off a protection and only a lab build of the shell honours it.
        // The gate is ShellTokens in test/UnitTests.cs. Keep in catalog order.
        //
        // Every behaviour the lab validated is the driver's default, so most of these names end in "-off" and
        // only ever subtract from the default (driver/umd/d3d12/ddi-trace.h). A group of GameGroups.cs that
        // carries such names is an Invert group: the box is checked while none of them is in the value. The
        // positive names raytracing-tier, recording-bind, retire-handoff and deferred-replay are still accepted
        // by the shell and do nothing, so they are not in this catalog: an older value that names them keeps
        // them as unknown names, which the support view shows and no edit drops.
        //
        // import-residency-release-on was in this catalog. With it on, 3DMark Time Spy faults the GPU and the
        // system stops with 0x116. The other Lab names were here also: release-two-phase-off,
        // import-progress-gate-off, import-quarantine-off, shared-create-retry-off and fence-wait-accept-off. A
        // stored value that still names one keeps it as an unknown name, which a release shell drops.
        public static readonly ProfileSwitch[] Catalog =
        {
            new ProfileSwitch("raytracing-tier-off", "Do not report ray tracing support",
                "The driver tells the game that DirectX Raytracing is not available. The default reports the tier the engine computed."),
            new ProfileSwitch("present-noprimary", "Present without a primary surface",
                "Swap chain buffers are normal GPU allocations. This removes a copy in the desktop compositor."),
            new ProfileSwitch("present-cached", "Cached present buffers",
                "Swap chain buffers use cached CPU memory. Use together with \"Present without a primary surface\"."),
            new ProfileSwitch("recording-bind-off", "Do not bind command recording early",
                "Command lists read their recording state per call. The default binds it when the device is created, which costs less CPU time per draw."),
            new ProfileSwitch("retire-handoff-off", "Do not release resources on submission",
                "Submissions keep the release sequence. The default leaves it to the resource DDIs."),
            new ProfileSwitch("deferred-replay-off", "Do not record commands on worker threads",
                "Command list calls go to the GPU driver in line. The default sends them through a queue and worker threads, which can raise the frame rate in CPU-limited games."),
            new ProfileSwitch("async-pso-off", "Do not compile shaders on worker threads",
                "Shaders are compiled when the game asks for them, one at a time. The default compiles them on every core, which shortens the pauses when a scene is drawn for the first time."),
            new ProfileSwitch("direct-entry-off", "Do not let the engine record value-only calls",
                "The shell keeps its own entry for the value-only recording calls. The default gives it to the engine, which writes their queue entries itself."),
            new ProfileSwitch("replay-log", "Write a replay log (diagnostic)",
                "The replay lines also go to a file of their own. This changes no behaviour; it costs the writes."),
            // The setting ShaderModelLimit has replaced these two (GameGroups.cs OldShaderModel). They are here for the
            // values that earlier releases stored.
            new ProfileSwitch("shader-model-68-off", "Highest shader model 6.7",
                "The adapter reports shader model 6.7 at most."),
            new ProfileSwitch("shader-model-67-off", "Highest shader model 6.6",
                "The adapter reports shader model 6.6 at most. Wins over shader-model-68-off."),
        };

        // Catalog switches whose shell is not on main yet. ShellTokens lets such a switch be missing from the shell and
        // fails once the shell reads it, so the entry goes away with the merge. Empty since the b23 train merged
        // m15/shader-model-68, whose shell reads shader-model-68-off and shader-model-67-off.
        public static readonly string[] AwaitingShell = { };

        // Feature names of the shell that this application does not offer, each with its reason. ShellTokens fails
        // for a Feature name that is neither in the catalog nor here, so a new one needs a decision.
        public static readonly string[] NotOffered =
        {
            "scanout-flip-off",   // a display route for a lab comparison, with no use for one game
            "engine-layout-buffers-off", // a diagnosis of a shared-buffer open, with no use for one game
            "feature-level-12-2-off", // DX12 Ultimate feature-level bisect switch, not a routine game toggle
            "vrs-tier-off", // DX12 Ultimate VRS bisect switch, not a routine game toggle
            "sampler-feedback-off", // DX12 Ultimate sampler feedback bisect switch, not a routine game toggle
            "private-tiled", // 32-bit opt-in for tiled shareable-envelope probe; 64-bit enables it by default
            "private-tiled-off", // 64-bit rollback to linear shareable-envelope surfaces (BD-217), not a routine toggle
            "private-slab-off", // 64-bit rollback disabling private committed slab suballocation, not a routine toggle
            "shadow-primary-off", // 64-bit rollback disabling OPTIMAL shadow backing for linear primaries, not a routine toggle
            "adaptive-replay-off", // A/B rollback disabling adaptive short-list inline replay (always queues to worker)
        };

        static readonly Regex Syntax = new Regex("^[a-z0-9,-]*$", RegexOptions.CultureInvariant);
        static readonly Regex ImageSyntax = new Regex(@"^[A-Za-z0-9 _.()+-]{1,96}\.exe$", RegexOptions.CultureInvariant | RegexOptions.IgnoreCase);

        public static ProfileSwitch Find(string token) { return Catalog.FirstOrDefault(s => s.Token == token); }

        public static bool IsValidImage(string image)
        {
            return image != null && ImageSyntax.IsMatch(image) && image.Trim() == image && !image.StartsWith(".");
        }

        public static bool IsValidValue(string value)
        {
            return value != null && value.Length <= MaxLength && Syntax.IsMatch(value);
        }

        // Splits a stored value. A value outside the syntax is one unknown entry, so the editor shows it and keeps it
        // out of a save (Compose refuses it) instead of half-parsing it.
        public static ProfileValue Parse(string value)
        {
            var result = new ProfileValue();
            if (string.IsNullOrEmpty(value)) return result;
            if (!IsValidValue(value)) { result.Unknown.Add(value); return result; }
            var seen = new HashSet<string>();
            foreach (var raw in value.Split(','))
            {
                if (raw.Length == 0 || raw == "none" || !seen.Add(raw)) continue;
                if (Find(raw) != null) result.Known.Add(raw); else result.Unknown.Add(raw);
            }
            result.Known.Sort((a, b) => Array.FindIndex(Catalog, s => s.Token == a).CompareTo(Array.FindIndex(Catalog, s => s.Token == b)));
            return result;
        }

        // The value to store: the chosen catalog switches in catalog order, then the unknown names as they were.
        // Throws when the result would be outside the shell's syntax (the shell would then ignore all of it).
        public static string Compose(IEnumerable<string> known, IEnumerable<string> unknown)
        {
            var chosen = new HashSet<string>(known ?? Enumerable.Empty<string>());
            foreach (var t in chosen) if (Find(t) == null) throw new ArgumentException("not a catalog switch: " + t);
            var parts = Catalog.Where(s => chosen.Contains(s.Token)).Select(s => s.Token).ToList();
            foreach (var u in unknown ?? Enumerable.Empty<string>()) if (!parts.Contains(u)) parts.Add(u);
            var value = string.Join(",", parts);
            if (!IsValidValue(value)) throw new ArgumentException("the switch list is outside the driver's syntax or longer than " + MaxLength + " characters");
            return value;
        }

        // The settings rule: the stored value is exactly the checked names, nothing is written for
        // an unchecked switch, and no checked name at all removes the application's key, so no empty value is left.
        // stored: the stored value, null when the key does not exist; chosen: every checked name, catalog or not.
        public static ProfileWrite PlanWrite(string image, string stored, IEnumerable<string> chosen)
        {
            var names = (chosen ?? Enumerable.Empty<string>()).Distinct().ToList();
            if (names.Count == 0)
                return new ProfileWrite { Image = image, Kind = stored == null ? ProfileWriteKind.None : ProfileWriteKind.Delete };
            var value = Compose(names.Where(n => Find(n) != null), names.Where(n => Find(n) == null));
            // The same set in another order (the installer writes its own order) is not a change.
            var before = Parse(stored);
            bool same = stored != null && IsValidValue(stored) && new HashSet<string>(before.Known.Concat(before.Unknown)).SetEquals(names);
            return new ProfileWrite { Image = image, Value = value, Kind = same ? ProfileWriteKind.None : ProfileWriteKind.Set };
        }
    }

    // DPM settings under HKLM\SYSTEM\CurrentControlSet\Services\bc250kmd\Parameters (docs/design/dpm.md, "Settings and
    // boot guard"): DpmMode 0 fixed / 1 dpm, DpmMaxMHz 1000-2000 on the board clock grid (50 MHz on ABI 4, 100 MHz on
    // older ABIs), absent = 2000. Read by the KMD at device start only.
    public static class DpmSettings
    {
        public const string RegistryPath = @"SYSTEM\CurrentControlSet\Services\bc250kmd\Parameters";
        public static uint DefaultMaxMHz { get { return BoardCapabilities.Current[137]; } }
        // The overclock tier of this start (OcUnlock.cs) raises the hard ceiling and adds its clock points; the
        // default ceiling does not move.
        public static uint HardMaxMHz { get { return OcUnlock.GpuMaxMHz(OcUnlock.Effective); } }
        public static uint MinMHz { get { return BoardCapabilities.Current[9]; } }
        public static uint[] CeilingChoices { get { return BoardCapabilities.Current.GpuClocks.Concat(OcUnlock.GpuClocks(OcUnlock.Effective)).ToArray(); } }

        public static bool IsValidCeiling(uint mhz) { return Array.IndexOf(CeilingChoices, mhz) >= 0; }

        // What the KMD will use for a stored value: absent = default, out of range = fixed clock (INVALID_SETTING).
        // An absent value is the code default (DpmMode 0, the default ceiling): the case of a driver key without the
        // installation defaults (DefaultsV2) and of an older snapshot.
        public static string Describe(uint? mode, uint? maxMHz)
        {
            string m = mode == null ? "Fixed (default)" : mode == 1 ? "Automatic" : mode == 0 ? "Fixed" : "Invalid (" + mode + ")";
            string c = maxMHz == null ? DefaultMaxMHz + " MHz (default)" : maxMHz + " MHz";
            return m + ", ceiling " + c;
        }

        // The same for the common service state (schema 2), where mode and maxMHz are the effective values: a user
        // override, else the installation default (DefaultsV2: DpmMode 1 since schema 2), else the code default. A value
        // without a user override in overrides is the default the driver will use, so it gets "(default)" whatever it is.
        // overrides null: the raw values could not be read, and no value is called a default.
        public static string Describe(uint? mode, uint? maxMHz, IDictionary<string, long> overrides)
        {
            if (overrides == null) return Describe(mode, maxMHz);
            bool modeDefault = mode == null || !overrides.ContainsKey("DpmMode");
            bool maxDefault = maxMHz == null || !overrides.ContainsKey("DpmMaxMHz");
            string m = mode == null ? "Fixed" : mode == 1 ? "Automatic" : mode == 0 ? "Fixed" : "Invalid (" + mode + ")";
            string c = (maxMHz ?? DefaultMaxMHz) + " MHz";
            return m + (modeDefault ? " (default)" : "") + ", ceiling " + c + (maxDefault ? " (default)" : "");
        }

        // The writes of the Performance page under the settings rule: DpmMode 1 only while "automatic" is checked
        // (unchecking removes it; a 0 the driver stored after a fallback means the same as no value and stays),
        // DpmMaxMHz only while a ceiling is checked (unchecking removes it).
        public static List<RegWrite> PlanWrites(uint? storedMode, uint? storedMax, bool automatic, uint? ceiling, bool factoryFallback = false)
        {
            var writes = new List<RegWrite>();
            if (automatic) { if (storedMode != 1) writes.Add(RegWrite.Dword(RegistryPath, "DpmMode", 1)); }
            else if (storedMode == 1) writes.Add(factoryFallback ? RegWrite.Dword(RegistryPath, "DpmMode", 0) : RegWrite.Remove(RegistryPath, "DpmMode"));
            if (ceiling != null) { if (storedMax != ceiling) writes.Add(RegWrite.Dword(RegistryPath, "DpmMaxMHz", ceiling.Value)); }
            else if (storedMax != null) writes.Add(RegWrite.Remove(RegistryPath, "DpmMaxMHz"));
            return writes;
        }
    }
}
