// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Loads the declarative GPU family manifest (driver/families.json, embedded at build time)
// so Inventory, BugReport, and startup diagnostics share one source of truth with the driver INF and installer.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Web.Script.Serialization;

namespace AmdgpuWddmControl
{
    public sealed class DriverFamilyPciEntry
    {
        public readonly string FamilyId;
        public readonly string Status;
        public readonly string Vendor;
        public readonly string Device;
        public readonly string Subsystem;
        public readonly string Revision;
        public readonly string AudioDevice;
        public readonly string Name;
        public readonly bool BoardFeatures;
        public readonly string BoardProvider;
        public readonly IList<string> Functions;
        public readonly string HardwareIdPrefix;
        public readonly string HardwareIdPrefixLower;
        public readonly string AudioIdPrefix;
        public readonly string AudioSubKeyToken;

        public DriverFamilyPciEntry(string familyId, string status, string vendor, string device,
            string audioDevice, string name, bool boardFeatures, string boardProvider = "", string[] functions = null,
            string subsystem = "", string revision = "")
        {
            FamilyId = familyId ?? "";
            Status = status ?? "";
            Vendor = vendor ?? "";
            Device = device ?? "";
            Subsystem = subsystem ?? "";
            Revision = revision ?? "";
            AudioDevice = audioDevice ?? "";
            Name = name ?? "";
            BoardFeatures = boardFeatures;
            BoardProvider = boardProvider;
            Functions = Array.AsReadOnly(functions == null ? new string[0] : (string[])functions.Clone());
            HardwareIdPrefix = @"PCI\VEN_" + Vendor + "&DEV_" + Device +
                (string.IsNullOrEmpty(Subsystem) ? "" : "&SUBSYS_" + Subsystem + "&REV_" + Revision);
            HardwareIdPrefixLower = HardwareIdPrefix.ToLowerInvariant();
            AudioIdPrefix = string.IsNullOrEmpty(AudioDevice) ? "" : (@"PCI\VEN_" + Vendor + "&DEV_" + AudioDevice);
            AudioSubKeyToken = string.IsNullOrEmpty(AudioDevice) ? "" : ("VEN_" + Vendor + "&DEV_" + AudioDevice);
        }
    }

    public sealed class DriverFamilyManifest
    {
        public readonly string Service;
        public readonly string DisplayClassGuid;
        public readonly IList<DriverFamilyPciEntry> ReleaseEntries;
        internal readonly DriverFamilyPciEntry Bc250;
        internal readonly IList<string> OwnerOnlyPrefixes;
        public readonly IList<string> ReleaseAudioPrefixes;
        public readonly IList<string> ReleaseAudioSubKeyTokens;

        public DriverFamilyManifest(string service, string displayClassGuid,
            DriverFamilyPciEntry[] entries, string[] audioPrefixes, string[] audioTokens, string[] ownerOnly = null)
        {
            Service = service ?? "";
            DisplayClassGuid = displayClassGuid ?? "";
            ReleaseEntries = Array.AsReadOnly(entries ?? new DriverFamilyPciEntry[0]);
            // The capability reply identifies a provider. It does not identify a PCI row.
            // Do not guess if two rows claim the same provider.
            var boards = ReleaseEntries.Where(e => e.BoardFeatures && e.BoardProvider == "asrock-bc250").ToArray();
            if (boards.Length == 1) Bc250 = boards[0];
            OwnerOnlyPrefixes = Array.AsReadOnly(ownerOnly ?? new string[0]);
            ReleaseAudioPrefixes = Array.AsReadOnly(audioPrefixes ?? new string[0]);
            ReleaseAudioSubKeyTokens = Array.AsReadOnly(audioTokens ?? new string[0]);
        }
    }

    public static class DriverFamilies
    {
        const string ResourceName = "families.json";
        internal static readonly DriverFamilyManifest Manifest = LoadManifest();

        public static string ServiceName { get { return Manifest.Service; } }
        public static string DisplayClassGuid { get { return Manifest.DisplayClassGuid; } }
        public static IList<DriverFamilyPciEntry> ReleasePciEntries { get { return Manifest.ReleaseEntries; } }
        public static IList<string> ReleaseAudioPrefixes { get { return Manifest.ReleaseAudioPrefixes; } }
        public static IList<string> ReleaseAudioSubKeyTokens { get { return Manifest.ReleaseAudioSubKeyTokens; } }

        public static string PrimaryHardwareId
        {
            get { return Manifest.ReleaseEntries.Count > 0 ? Manifest.ReleaseEntries[0].HardwareIdPrefix : ""; }
        }

        public static string PrimaryHardwareIdLower
        {
            get { return Manifest.ReleaseEntries.Count > 0 ? Manifest.ReleaseEntries[0].HardwareIdPrefixLower : ""; }
        }

        public static bool IsHex4(string value)
        {
            if (string.IsNullOrEmpty(value) || value.Length != 4) return false;
            for (int i = 0; i < 4; i++)
            {
                char c = value[i];
                bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
                if (!ok) return false;
            }
            return true;
        }

        static bool HasHardwareIdBoundary(string text, int endIndex)
        {
            if (endIndex >= text.Length) return true;
            char c = text[endIndex];
            return c == '&' || c == '\\' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
        }

        public static bool MatchesHardwareId(string id)
        {
            if (string.IsNullOrEmpty(id)) return false;
            var entries = Manifest.ReleaseEntries;
            for (int i = 0; i < entries.Count; i++)
            {
                string prefix = entries[i].HardwareIdPrefix;
                if (id.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) &&
                    HasHardwareIdBoundary(id, prefix.Length))
                    return true;
            }
            return false;
        }

        // A lab package can share the service. Check ownership without adding a release target.
        internal static bool MatchesOwnerOnly(string id)
        {
            return !string.IsNullOrEmpty(id) && Manifest.OwnerOnlyPrefixes.Any(prefix =>
                id.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) && HasHardwareIdBoundary(id, prefix.Length));
        }

        public static bool ContainsAnyHardwareId(string text)
        {
            if (string.IsNullOrEmpty(text)) return false;
            var entries = Manifest.ReleaseEntries;
            for (int i = 0; i < entries.Count; i++)
            {
                string prefix = entries[i].HardwareIdPrefix;
                int pos = 0;
                while (pos < text.Length)
                {
                    int idx = text.IndexOf(prefix, pos, StringComparison.OrdinalIgnoreCase);
                    if (idx < 0) break;
                    if (HasHardwareIdBoundary(text, idx + prefix.Length)) return true;
                    pos = idx + 1;
                }
            }
            return false;
        }

        public static bool MatchesAudioSubKey(string subKeyName)
        {
            if (string.IsNullOrEmpty(subKeyName)) return false;
            var tokens = Manifest.ReleaseAudioSubKeyTokens;
            for (int i = 0; i < tokens.Count; i++)
            {
                string tok = tokens[i];
                int idx = subKeyName.IndexOf(tok, StringComparison.OrdinalIgnoreCase);
                if (idx >= 0 && HasHardwareIdBoundary(subKeyName, idx + tok.Length))
                    return true;
            }
            return false;
        }

        public static string BuildPnpWqlWhere()
        {
            var entries = Manifest.ReleaseEntries;
            if (entries.Count == 0)
                throw new InvalidOperationException("families.json manifest has no release PCI entries for WQL query.");
            return "(" + string.Join(" OR ", entries.Select(e =>
                "PNPDeviceID LIKE '" + e.HardwareIdPrefix.Replace(@"\", @"\\") + "%'")) + ")";
        }

        static DriverFamilyManifest LoadManifest()
        {
            string json = ReadEmbeddedResource();
            return ParseManifest(json);
        }

        static string ReadEmbeddedResource()
        {
            var asm = Assembly.GetExecutingAssembly();
            using (Stream s = asm.GetManifestResourceStream(ResourceName))
            {
                if (s == null) throw new InvalidOperationException("Embedded resource '" + ResourceName + "' is missing.");
                using (var r = new StreamReader(s, Encoding.UTF8))
                    return r.ReadToEnd();
            }
        }

        public static DriverFamilyPciEntry[] ParseReleaseEntries(string json)
        {
            return ParseManifest(json).ReleaseEntries.ToArray();
        }

        static string[] ReadFunctions(IDictionary<string, object> family)
        {
            object value;
            if (family == null || !family.TryGetValue("functions", out value) || !(value is object[]))
                throw new InvalidOperationException("Expected a functions array in families.json.");
            var known = new[] { "sensors", "clocks", "fan", "voltage", "cu-mode", "cores", "efi-stage", "tpm", "uma" };
            var names = new List<string>();
            foreach (object item in (object[])value)
            {
                string name = item as string;
                if (!known.Contains(name) || names.Contains(name))
                    throw new InvalidOperationException("Unknown or repeated function in families.json.");
                names.Add(name);
            }
            return names.ToArray();
        }

        public static DriverFamilyManifest ParseManifest(string json)
        {
            var root = new JavaScriptSerializer { MaxJsonLength = 4 << 20 }.DeserializeObject(json ?? "") as IDictionary<string, object>;
            if (root == null || !root.ContainsKey("families"))
                throw new InvalidOperationException("Invalid families.json manifest: missing 'families'.");
            string service = root.ContainsKey("service") ? Convert.ToString(root["service"]) : "";
            string displayClassGuid = root.ContainsKey("display_class_guid") ? Convert.ToString(root["display_class_guid"]) : "";
            if (string.IsNullOrEmpty(service))
                throw new InvalidOperationException("Invalid families.json manifest: missing 'service'.");
            if (string.IsNullOrEmpty(displayClassGuid) || !displayClassGuid.StartsWith("{", StringComparison.Ordinal))
                throw new InvalidOperationException("Invalid families.json manifest: missing 'display_class_guid'.");
            var families = root["families"] as object[];
            if (families == null || families.Length == 0)
                throw new InvalidOperationException("Invalid families.json manifest: empty 'families'.");

            var list = new List<DriverFamilyPciEntry>();
            var audioPrefixes = new List<string>();
            var audioTokens = new List<string>();
            var ownerOnly = new List<string>();
            foreach (object famObj in families)
            {
                var fam = famObj as IDictionary<string, object>;
                var functions = ReadFunctions(fam);
                string provider = fam.ContainsKey("board_provider") ? fam["board_provider"] as string : null;
                string status = fam.ContainsKey("status") ? Convert.ToString(fam["status"]) : "";
                if (status != "release" && status != "lab-only") continue;
                string fid = fam.ContainsKey("id") ? Convert.ToString(fam["id"]) : "";
                var pciList = fam.ContainsKey("pci_ids") ? fam["pci_ids"] as object[] : null;
                if (pciList == null) continue;
                foreach (object pciObj in pciList)
                {
                    var pci = pciObj as IDictionary<string, object>;
                    if (pci == null) continue;
                    string ven = pci.ContainsKey("vendor") ? Convert.ToString(pci["vendor"]).ToUpperInvariant() : "";
                    string dev = pci.ContainsKey("device") ? Convert.ToString(pci["device"]).ToUpperInvariant() : "";
                    if (!IsHex4(ven) || !IsHex4(dev))
                        throw new InvalidOperationException("Invalid PCI ID in families.json: " + ven + ":" + dev);
                    bool hasSub = pci.ContainsKey("subsystem") && pci["subsystem"] != null;
                    bool hasRev = pci.ContainsKey("revision") && pci["revision"] != null;
                    if (hasSub != hasRev)
                        throw new InvalidOperationException("Invalid PCI subsystem or revision in families.json.");
                    string sub = "";
                    string rev = "";
                    if (hasSub)
                    {
                        string rawSub = pci["subsystem"] as string;
                        string rawRev = pci["revision"] as string;
                        if (rawSub == null || rawRev == null || rawSub.Length != 8 || !IsHex4(rawSub.Substring(0, 4)) || !IsHex4(rawSub.Substring(4)) ||
                            rawRev.Length != 2 || !IsHex4("00" + rawRev))
                            throw new InvalidOperationException("Invalid PCI subsystem or revision in families.json.");
                        sub = rawSub.ToUpperInvariant();
                        rev = rawRev.ToUpperInvariant();
                    }
                    if (status == "lab-only")
                    {
                        // Only an explicit subsystem and revision participate in the ownership check.
                        if (!hasSub) continue;
                        ownerOnly.Add(@"PCI\VEN_" + ven + "&DEV_" + dev + "&SUBSYS_" + sub + "&REV_" + rev);
                        continue;
                    }
                    string aud = "";
                    if (pci.ContainsKey("audio_device") && pci["audio_device"] != null)
                    {
                        aud = Convert.ToString(pci["audio_device"]).ToUpperInvariant();
                        if (!IsHex4(aud))
                            throw new InvalidOperationException("Invalid audio_device in families.json: " + aud);
                    }
                    bool bf = pci.ContainsKey("board_features") && pci["board_features"] is bool && (bool)pci["board_features"];
                    var entry = new DriverFamilyPciEntry(
                        fid, status, ven, dev, aud,
                        pci.ContainsKey("name") ? Convert.ToString(pci["name"]) : "",
                        bf, provider, functions, sub, rev);
                    list.Add(entry);
                    if (!string.IsNullOrEmpty(entry.AudioIdPrefix))
                    {
                        audioPrefixes.Add(entry.AudioIdPrefix);
                        audioTokens.Add(entry.AudioSubKeyToken);
                    }
                }
            }
            if (list.Count == 0)
                throw new InvalidOperationException("Invalid families.json manifest: no release PCI IDs declared.");
            return new DriverFamilyManifest(service, displayClassGuid, list.ToArray(), audioPrefixes.ToArray(), audioTokens.ToArray(), ownerOnly.ToArray());
        }
    }
}
