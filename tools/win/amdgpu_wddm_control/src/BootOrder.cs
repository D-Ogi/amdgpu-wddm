// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pure UEFI boot order model, locale-independent parser, validation, immutable reordering,
// mismatch/reminder diagnosis and rollback snapshot serialization for Nagi Control App.
// No WinForms or Win32 calls here; all BCD mutations run through IEfiBcdRunner for offline host testing.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed class BootOrderEntry
    {
        public string Id { get; set; }
        public string Description { get; set; }
        public string Path { get; set; }
        public bool IsNagiEfi { get; set; }
        public bool IsWindowsBootManager { get; set; }
        public bool IsCurrent { get; set; }
    }

    public sealed class BootOrderRawEntry
    {
        public string Id { get; set; }
        public string Description { get; set; }
        public string Path { get; set; }
    }

    public sealed class BootOrderSnapshot
    {
        public bool Readable { get; set; }
        public bool NeedsAdmin { get; set; }
        public string Error { get; set; }
        public List<BootOrderEntry> Entries { get; set; } = new List<BootOrderEntry>();
        public List<string> BootSequence { get; set; } = new List<string>();
        public List<string> PreviousOrder { get; set; } = new List<string>();
        public string PreviousSavedUtc { get; set; }
    }

    public sealed class BootOrderBackup
    {
        public int Schema { get; set; } = 1;
        public string SavedUtc { get; set; }
        public List<string> DisplayOrder { get; set; } = new List<string>();
    }

    public enum BootOrderReminderKind
    {
        None = 0,
        NotBootedViaNagi = 1,
        NotFirstInOrder = 2,
        NoNagiEntry = 3
    }

    public sealed class BootOrderDiagnosis
    {
        public bool StageInstalled { get; set; }
        public bool BootedViaNagiEfi { get; set; }
        public bool BootWitnessKnown { get; set; }
        public bool HasNagiEntry { get; set; }
        public bool NagiIsFirst { get; set; }
        public bool IsUsbMedia { get; set; }
        public bool ShowUsbBiosHint { get; set; }
        public bool ShowHomeReminder { get; set; }
        public BootOrderReminderKind Reminder { get; set; }
        public string FirstEntryName { get; set; }
    }

    public static class BootOrder
    {
        public const string WindowsBootMgrAlias = "{bootmgr}";
        public const string WindowsBootMgrGuid = "{9dea862c-5cdd-4e70-acc1-f32b344d4795}";
        public const string FirmwareBootMgrAlias = "{fwbootmgr}";
        public const string FirmwareBootMgrGuid = "{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}";

        static readonly Regex StrictGuidRegex = new Regex(
            @"\A\{[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\}\z",
            RegexOptions.CultureInvariant);

        static readonly Regex AnyTokenRegex = new Regex(
            @"\{[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\}|\{bootmgr\}|\{fwbootmgr\}",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

        static readonly Regex KeyValueLineRegex = new Regex(
            @"^(?<k>\S+(?:\s\S+)*)\s{2,}(?<v>\S.*)$",
            RegexOptions.CultureInvariant);

        static readonly Regex LocaleValueRegex = new Regex(
            @"^[a-zA-Z]{2,3}-[a-zA-Z0-9]{2,8}$",
            RegexOptions.CultureInvariant);

        static readonly HashSet<string> DescriptionKeyHints = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        {
            "description", "opis", "descripci\u00f3n", "descripcion", "descri\u00e7\u00e3o", "descricao",
            "\u8aac\u660e", "\uc124\uba85"
        };

        static readonly HashSet<string> PathKeyHints = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        {
            "path", "\u015bcie\u017cka", "sciezka", "ruta", "caminho", "\u30d1\u30b9", "\uacbd\ub85c"
        };

        // ---- Strict ID validation & normalization -----------------------------------------------------------------

        public static bool IsFirmwareBootMgrId(string id)
        {
            if (string.IsNullOrEmpty(id)) return false;
            string low = id.ToLowerInvariant();
            return low == FirmwareBootMgrAlias || low == FirmwareBootMgrGuid;
        }

        public static bool IsWindowsBootMgrId(string id)
        {
            if (string.IsNullOrEmpty(id)) return false;
            string low = id.ToLowerInvariant();
            return low == WindowsBootMgrAlias || low == WindowsBootMgrGuid;
        }

        public static bool IsValidId(string id)
        {
            if (string.IsNullOrEmpty(id)) return false;
            if (IsFirmwareBootMgrId(id)) return false;
            if (string.Equals(id, WindowsBootMgrAlias, StringComparison.OrdinalIgnoreCase)) return true;
            return StrictGuidRegex.IsMatch(id);
        }

        public static string NormalizeId(string id)
        {
            if (string.IsNullOrEmpty(id)) return "";
            return id.ToLowerInvariant();
        }

        // Canonical identity for equality & deduplication: treats {bootmgr} and its GUID identically.
        public static string CanonicalKey(string id)
        {
            string low = NormalizeId(id);
            return low == WindowsBootMgrGuid ? WindowsBootMgrAlias : low;
        }

        public static bool ValidateOrder(IList<string> ids, out string[] normalized, out string error)
        {
            normalized = null;
            error = null;
            if (ids == null || ids.Count == 0)
            {
                error = "boot order list must contain at least one entry";
                return false;
            }
            var result = new string[ids.Count];
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            for (int i = 0; i < ids.Count; i++)
            {
                string raw = ids[i];
                if (!IsValidId(raw))
                {
                    error = "invalid boot entry identifier at position " + (i + 1).ToString(CultureInfo.InvariantCulture);
                    return false;
                }
                string norm = NormalizeId(raw);
                string key = CanonicalKey(norm);
                if (!seen.Add(key))
                {
                    error = "duplicate boot entry identifier: " + norm;
                    return false;
                }
                result[i] = norm;
            }
            normalized = result;
            return true;
        }

        public static bool ParseOrderCsv(string csv, out string[] normalized, out string error)
        {
            normalized = null;
            error = null;
            if (string.IsNullOrEmpty(csv))
            {
                error = "boot order argument is empty";
                return false;
            }
            string[] parts = csv.Split(',');
            return ValidateOrder(parts, out normalized, out error);
        }

        public static string FormatOrderCsv(IList<string> ids)
        {
            if (ids == null || ids.Count == 0) return "";
            return string.Join(",", ids.Select(NormalizeId).ToArray());
        }

        // ---- Pure immutable reorder operations --------------------------------------------------------------------

        public static BootOrderEntry[] MoveUp(IList<BootOrderEntry> entries, int index)
        {
            if (entries == null || entries.Count == 0) return new BootOrderEntry[0];
            var copy = entries.ToArray();
            if (index <= 0 || index >= copy.Length) return copy;
            var tmp = copy[index - 1];
            copy[index - 1] = copy[index];
            copy[index] = tmp;
            return copy;
        }

        public static BootOrderEntry[] MoveDown(IList<BootOrderEntry> entries, int index)
        {
            if (entries == null || entries.Count == 0) return new BootOrderEntry[0];
            var copy = entries.ToArray();
            if (index < 0 || index >= copy.Length - 1) return copy;
            var tmp = copy[index + 1];
            copy[index + 1] = copy[index];
            copy[index] = tmp;
            return copy;
        }

        public static BootOrderEntry[] PromoteNagiEfiFirst(IList<BootOrderEntry> entries)
        {
            if (entries == null || entries.Count == 0) return new BootOrderEntry[0];
            int idx = -1;
            for (int i = 0; i < entries.Count; i++)
            {
                if (entries[i] != null && entries[i].IsNagiEfi) { idx = i; break; }
            }
            if (idx <= 0) return entries.ToArray();
            var list = new List<BootOrderEntry>(entries.Count);
            list.Add(entries[idx]);
            for (int i = 0; i < entries.Count; i++)
            {
                if (i != idx) list.Add(entries[i]);
            }
            return list.ToArray();
        }

        public static bool SameOrder(IList<BootOrderEntry> a, IList<BootOrderEntry> b)
        {
            if (a == null && b == null) return true;
            if (a == null || b == null || a.Count != b.Count) return false;
            for (int i = 0; i < a.Count; i++)
            {
                string ka = a[i] == null ? "" : CanonicalKey(a[i].Id);
                string kb = b[i] == null ? "" : CanonicalKey(b[i].Id);
                if (!string.Equals(ka, kb, StringComparison.OrdinalIgnoreCase)) return false;
            }
            return true;
        }

        // The order after a restore: the saved ids that still have an entry, then the entries that the saved order does
        // not name. The window asks for the first entry before the change and shows the order after it.
        public static List<BootOrderEntry> Restored(IList<BootOrderEntry> entries, IList<string> previous)
        {
            var live = (entries ?? new BootOrderEntry[0]).Where(e => e != null).ToList();
            var order = new List<BootOrderEntry>();
            var placed = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var id in previous ?? new string[0])
            {
                var match = live.FirstOrDefault(e => string.Equals(CanonicalKey(e.Id), CanonicalKey(id), StringComparison.OrdinalIgnoreCase));
                if (match != null && placed.Add(CanonicalKey(match.Id))) order.Add(match);
            }
            order.AddRange(live.Where(e => placed.Add(CanonicalKey(e.Id))));
            return order;
        }

        public static bool SameOrderIds(IList<string> a, IList<string> b)
        {
            if (a == null && b == null) return true;
            if (a == null || b == null || a.Count != b.Count) return false;
            for (int i = 0; i < a.Count; i++)
            {
                if (!string.Equals(CanonicalKey(a[i]), CanonicalKey(b[i]), StringComparison.OrdinalIgnoreCase))
                    return false;
            }
            return true;
        }

        // ---- Entry classification & structured assembly -----------------------------------------------------------

        public static bool IsNagiEfiEntry(string path, string description)
        {
            if (!string.IsNullOrEmpty(path) &&
                path.IndexOf(EfiStageConstants.StageFileName, StringComparison.OrdinalIgnoreCase) >= 0)
                return true;
            if (!string.IsNullOrEmpty(description) &&
                (description.IndexOf(EfiStageConstants.BootEntryDescription, StringComparison.OrdinalIgnoreCase) >= 0 ||
                 description.IndexOf("Nagi EFI", StringComparison.OrdinalIgnoreCase) >= 0))
                return true;
            return false;
        }

        public static bool IsWindowsBootManagerEntry(string id, string path, string description)
        {
            if (IsWindowsBootMgrId(id)) return true;
            if (!string.IsNullOrEmpty(path) &&
                path.IndexOf("bootmgfw.efi", StringComparison.OrdinalIgnoreCase) >= 0)
                return true;
            return false;
        }

        public static BootOrderSnapshot FromStructuredEntries(
            IList<string> displayOrder,
            IList<string> bootSequence,
            IDictionary<string, BootOrderRawEntry> details,
            bool bootedViaNagiEfi)
        {
            var snap = new BootOrderSnapshot { Readable = true };
            if (bootSequence != null)
            {
                foreach (var seqId in bootSequence)
                {
                    if (IsValidId(seqId)) snap.BootSequence.Add(NormalizeId(seqId));
                }
            }
            if (displayOrder == null || displayOrder.Count == 0)
            {
                snap.Readable = false;
                snap.Error = "no firmware displayorder entries found";
                return snap;
            }

            var lookup = new Dictionary<string, BootOrderRawEntry>(StringComparer.OrdinalIgnoreCase);
            if (details != null)
            {
                foreach (var kv in details)
                {
                    if (kv.Value == null) continue;
                    string key = CanonicalKey(kv.Key);
                    if (!lookup.ContainsKey(key)) lookup[key] = kv.Value;
                }
            }

            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var rawId in displayOrder)
            {
                if (!IsValidId(rawId)) continue;
                string id = NormalizeId(rawId);
                string key = CanonicalKey(id);
                if (!seen.Add(key)) continue;

                BootOrderRawEntry raw;
                lookup.TryGetValue(key, out raw);
                string path = raw != null && !string.IsNullOrWhiteSpace(raw.Path) ? raw.Path.Trim() : null;
                string desc = raw != null && !string.IsNullOrWhiteSpace(raw.Description) ? raw.Description.Trim() : null;

                bool isNagi = IsNagiEfiEntry(path, desc);
                bool isWin = !isNagi && IsWindowsBootManagerEntry(id, path, desc);
                if (string.IsNullOrEmpty(desc))
                {
                    if (isNagi) desc = EfiStageConstants.BootEntryDescription;
                    else if (isWin) desc = "Windows Boot Manager";
                }

                snap.Entries.Add(new BootOrderEntry
                {
                    Id = id,
                    Description = desc,
                    Path = path,
                    IsNagiEfi = isNagi,
                    IsWindowsBootManager = isWin,
                    IsCurrent = bootedViaNagiEfi ? isNagi : isWin
                });
            }

            if (snap.Entries.Count == 0)
            {
                snap.Readable = false;
                snap.Error = "no valid firmware boot entries parsed";
            }
            return snap;
        }

        // ---- Locale-independent bcdedit output parser -------------------------------------------------------------

        sealed class RawBcdBlock
        {
            public readonly List<KeyValuePair<string, List<string>>> Fields = new List<KeyValuePair<string, List<string>>>();

            public List<string> FindKey(string key)
            {
                for (int i = 0; i < Fields.Count; i++)
                    if (string.Equals(Fields[i].Key, key, StringComparison.OrdinalIgnoreCase))
                        return Fields[i].Value;
                return null;
            }
        }

        static List<RawBcdBlock> ParseRawBlocks(string text)
        {
            var blocks = new List<RawBcdBlock>();
            if (string.IsNullOrWhiteSpace(text)) return blocks;
            RawBcdBlock cur = null;
            List<string> lastVals = null;

            foreach (var raw in text.Replace("\r", "").Split('\n'))
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    cur = null;
                    lastVals = null;
                    continue;
                }
                if (raw.StartsWith("---", StringComparison.Ordinal))
                {
                    cur = new RawBcdBlock();
                    blocks.Add(cur);
                    lastVals = null;
                    continue;
                }
                if (cur == null)
                {
                    // Allow blocks without a dashed header when a key-value line starts directly.
                    var direct = KeyValueLineRegex.Match(raw);
                    if (direct.Success && ExtractSingleIdToken(direct.Groups["v"].Value) != null)
                    {
                        cur = new RawBcdBlock();
                        blocks.Add(cur);
                    }
                    else continue;
                }
                if (char.IsWhiteSpace(raw[0]))
                {
                    if (lastVals != null) lastVals.Add(raw.Trim());
                    continue;
                }
                var m = KeyValueLineRegex.Match(raw);
                if (m.Success)
                {
                    string k = m.Groups["k"].Value.Trim();
                    string v = m.Groups["v"].Value.Trim();
                    var vals = new List<string> { v };
                    cur.Fields.Add(new KeyValuePair<string, List<string>>(k, vals));
                    lastVals = vals;
                }
                else
                {
                    lastVals = null;
                }
            }
            return blocks;
        }

        static string ExtractSingleIdToken(string value)
        {
            if (string.IsNullOrWhiteSpace(value)) return null;
            string trimmed = value.Trim();
            var m = AnyTokenRegex.Match(trimmed);
            if (!m.Success) return null;
            return string.Equals(m.Value, trimmed, StringComparison.Ordinal) ? trimmed.ToLowerInvariant() : null;
        }

        static List<string> ExtractIdTokens(IList<string> values)
        {
            var list = new List<string>();
            if (values == null) return list;
            for (int i = 0; i < values.Count; i++)
            {
                string line = values[i];
                if (string.IsNullOrWhiteSpace(line)) continue;
                foreach (Match m in AnyTokenRegex.Matches(line))
                {
                    string tok = m.Value.ToLowerInvariant();
                    if (IsValidId(tok)) list.Add(tok);
                }
            }
            return list;
        }

        static string ResolveBlockId(RawBcdBlock b, out int idFieldIndex)
        {
            idFieldIndex = -1;
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (string.Equals(b.Fields[i].Key, "identifier", StringComparison.OrdinalIgnoreCase) &&
                    b.Fields[i].Value.Count > 0)
                {
                    string tok = ExtractSingleIdToken(b.Fields[i].Value[0]);
                    if (tok != null) { idFieldIndex = i; return tok; }
                }
            }
            // Localized fallback: the first single-value field whose value is a GUID/{bootmgr}/{fwbootmgr}.
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (b.Fields[i].Value.Count == 1)
                {
                    string tok = ExtractSingleIdToken(b.Fields[i].Value[0]);
                    if (tok != null) { idFieldIndex = i; return tok; }
                }
            }
            return null;
        }

        static string ResolveEntryPath(RawBcdBlock b)
        {
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (PathKeyHints.Contains(b.Fields[i].Key) && b.Fields[i].Value.Count > 0)
                    return b.Fields[i].Value[0].Trim();
            }
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (b.Fields[i].Value.Count == 0) continue;
                string v = b.Fields[i].Value[0].Trim();
                if (v.IndexOf(".efi", StringComparison.OrdinalIgnoreCase) >= 0 ||
                    v.StartsWith(@"\EFI\", StringComparison.OrdinalIgnoreCase))
                    return v;
            }
            return null;
        }

        static string ResolveEntryDescription(RawBcdBlock b, int idFieldIndex, string resolvedPath)
        {
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (DescriptionKeyHints.Contains(b.Fields[i].Key) && b.Fields[i].Value.Count > 0)
                    return b.Fields[i].Value[0].Trim();
            }
            // Localized fallback: choose a non-ID, non-path, non-device, non-locale text field.
            for (int i = 0; i < b.Fields.Count; i++)
            {
                if (i == idFieldIndex || b.Fields[i].Value.Count != 1) continue;
                string k = b.Fields[i].Key;
                string v = b.Fields[i].Value[0].Trim();
                if (string.IsNullOrEmpty(v)) continue;
                if (!string.IsNullOrEmpty(resolvedPath) && string.Equals(v, resolvedPath, StringComparison.OrdinalIgnoreCase)) continue;
                if (ExtractSingleIdToken(v) != null) continue;
                if (v.StartsWith("partition=", StringComparison.OrdinalIgnoreCase) ||
                    v.StartsWith("locate=", StringComparison.OrdinalIgnoreCase) ||
                    v.StartsWith("vhd=", StringComparison.OrdinalIgnoreCase) ||
                    v.StartsWith("ramdisk=", StringComparison.OrdinalIgnoreCase) ||
                    v.StartsWith(@"\EFI\", StringComparison.OrdinalIgnoreCase) ||
                    v.IndexOf(".efi", StringComparison.OrdinalIgnoreCase) >= 0)
                    continue;
                if (LocaleValueRegex.IsMatch(v)) continue;
                if (string.Equals(k, "device", StringComparison.OrdinalIgnoreCase) ||
                    string.Equals(k, "locale", StringComparison.OrdinalIgnoreCase) ||
                    string.Equals(k, "loadoptions", StringComparison.OrdinalIgnoreCase) ||
                    string.Equals(k, "timeout", StringComparison.OrdinalIgnoreCase))
                    continue;
                int numeric;
                if (int.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out numeric)) continue;
                return v;
            }
            return null;
        }

        // Parses `bcdedit /enum {fwbootmgr}` and/or `bcdedit /enum firmware` output without assuming English labels.
        public static BootOrderSnapshot ParseBcdOutput(string fwBootMgrOutput, string firmwareEnumOutput, bool bootedViaNagiEfi)
        {
            var allBlocks = new List<RawBcdBlock>();
            if (!string.IsNullOrWhiteSpace(fwBootMgrOutput)) allBlocks.AddRange(ParseRawBlocks(fwBootMgrOutput));
            if (!string.IsNullOrWhiteSpace(firmwareEnumOutput)) allBlocks.AddRange(ParseRawBlocks(firmwareEnumOutput));

            if (allBlocks.Count == 0)
                return new BootOrderSnapshot { Readable = false, Error = "no firmware boot blocks found in bcdedit output" };

            var displayOrder = new List<string>();
            var bootSequence = new List<string>();
            var details = new Dictionary<string, BootOrderRawEntry>(StringComparer.OrdinalIgnoreCase);

            for (int i = 0; i < allBlocks.Count; i++)
            {
                var b = allBlocks[i];
                int idIdx;
                string id = ResolveBlockId(b, out idIdx);
                if (string.IsNullOrEmpty(id)) continue;

                if (IsFirmwareBootMgrId(id))
                {
                    if (displayOrder.Count == 0)
                    {
                        var engOrder = b.FindKey("displayorder");
                        if (engOrder != null)
                        {
                            displayOrder.AddRange(ExtractIdTokens(engOrder));
                        }
                        else
                        {
                            // Localized key fallback: first non-identifier, non-bootsequence GUID-list field.
                            for (int f = 0; f < b.Fields.Count; f++)
                            {
                                if (f == idIdx) continue;
                                if (string.Equals(b.Fields[f].Key, "bootsequence", StringComparison.OrdinalIgnoreCase)) continue;
                                var toks = ExtractIdTokens(b.Fields[f].Value);
                                if (toks.Count > 0 && toks.Count >= b.Fields[f].Value.Count)
                                {
                                    displayOrder.AddRange(toks);
                                    break;
                                }
                            }
                        }
                    }
                    if (bootSequence.Count == 0)
                    {
                        var engSeq = b.FindKey("bootsequence");
                        if (engSeq != null) bootSequence.AddRange(ExtractIdTokens(engSeq));
                    }
                    continue;
                }

                if (!IsValidId(id)) continue;
                string key = CanonicalKey(id);
                string path = ResolveEntryPath(b);
                string desc = ResolveEntryDescription(b, idIdx, path);

                BootOrderRawEntry existing;
                if (!details.TryGetValue(key, out existing))
                {
                    details[key] = new BootOrderRawEntry { Id = id, Description = desc, Path = path };
                }
                else
                {
                    if (string.IsNullOrEmpty(existing.Description) && !string.IsNullOrEmpty(desc)) existing.Description = desc;
                    if (string.IsNullOrEmpty(existing.Path) && !string.IsNullOrEmpty(path)) existing.Path = path;
                }
            }

            return FromStructuredEntries(displayOrder, bootSequence, details, bootedViaNagiEfi);
        }

        // ---- Diagnosis & plain-word display helpers (G-NOINT safe) ------------------------------------------------

        public static string EntryDisplayName(BootOrderEntry entry, int oneBasedPosition)
        {
            if (entry == null) return Strings.T("efi.bootorder.entry-fallback", oneBasedPosition);
            if (!string.IsNullOrWhiteSpace(entry.Description))
            {
                string d = entry.Description.Trim();
                if (!AnyTokenRegex.IsMatch(d) &&
                    d.IndexOf(".efi", StringComparison.OrdinalIgnoreCase) < 0 &&
                    !PlainWords.Findings(new[] { d }).Any())
                    return d;
            }
            if (entry.IsNagiEfi) return EfiStageConstants.BootEntryDescription;
            if (entry.IsWindowsBootManager) return "Windows Boot Manager";
            return Strings.T("efi.bootorder.entry-fallback", oneBasedPosition);
        }

        public static string FormatEntryRow(BootOrderEntry entry, int oneBasedPosition)
        {
            string name = EntryDisplayName(entry, oneBasedPosition);
            string line = oneBasedPosition.ToString(CultureInfo.InvariantCulture) + ". " + name;
            if (entry != null && entry.IsCurrent) line += " " + Strings.T("efi.bootorder.current-tag");
            return line;
        }

        public static BootOrderDiagnosis Diagnose(EfiStageSnapshot snap)
        {
            var d = new BootOrderDiagnosis();
            if (snap == null) return d;

            d.StageInstalled = snap.StageInstalled;
            d.IsUsbMedia = string.Equals(snap.MediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase) ||
                           string.Equals(snap.MediaRoute, "gpt-usb", StringComparison.OrdinalIgnoreCase);
            d.ShowUsbBiosHint = d.IsUsbMedia;

            d.BootedViaNagiEfi = snap.TpmWitnessConfirmed;
            // Witness state is known when confirmed, or when Pre-OS TPM is enabled and witness was not blocked by admin rights.
            // If Pre-OS TPM is disabled, absence of TPM witness does not imply the stage was bypassed; fall through to order check.
            d.BootWitnessKnown = snap.TpmWitnessConfirmed ||
                                 (snap.PreOsTpmEnabled && (snap.TpmWitnessAvailable || !snap.TpmWitnessNeedsAdmin));

            var bo = snap.BootOrder;
            if (bo != null && bo.Readable && bo.Entries != null && bo.Entries.Count > 0)
            {
                d.FirstEntryName = EntryDisplayName(bo.Entries[0], 1);
                d.HasNagiEntry = bo.Entries.Any(e => e != null && e.IsNagiEfi);
                d.NagiIsFirst = bo.Entries[0] != null && bo.Entries[0].IsNagiEfi;
            }
            else
            {
                d.HasNagiEntry = snap.BootRoute == "stage-permanent" ||
                                 snap.BootRoute == "stage-onetime" ||
                                 snap.BootRoute == "needs-repair";
                d.NagiIsFirst = snap.BootRoute == "stage-permanent";
            }

            if (!d.StageInstalled)
            {
                d.Reminder = BootOrderReminderKind.None;
                d.ShowHomeReminder = false;
                return d;
            }

            if (d.BootWitnessKnown && !d.BootedViaNagiEfi)
            {
                d.Reminder = BootOrderReminderKind.NotBootedViaNagi;
                d.ShowHomeReminder = true;
            }
            else if ((bo != null && bo.Readable && d.HasNagiEntry && !d.NagiIsFirst) || snap.NeedsRouteRepair)
            {
                d.Reminder = BootOrderReminderKind.NotFirstInOrder;
                d.ShowHomeReminder = true;
            }
            else if (bo != null && bo.Readable && !d.IsUsbMedia && !d.HasNagiEntry)
            {
                d.Reminder = BootOrderReminderKind.NoNagiEntry;
                d.ShowHomeReminder = false;
            }
            else
            {
                d.Reminder = BootOrderReminderKind.None;
                d.ShowHomeReminder = false;
            }

            return d;
        }

        public static string FirstEntryText(EfiStageSnapshot snap, BootOrderDiagnosis diag)
        {
            if (diag != null && !string.IsNullOrEmpty(diag.FirstEntryName)) return diag.FirstEntryName;
            if (snap != null && snap.BootOrder != null && snap.BootOrder.NeedsAdmin)
                return Strings.T("efi.tpm.needs-admin");
            return Strings.T("efi.route.unknown");
        }

        // ---- Rollback backup & snapshot JSON serialization --------------------------------------------------------

        public static string SerializeBackup(BootOrderBackup backup)
        {
            if (backup == null) throw new ArgumentNullException("backup");
            string[] valid;
            string err;
            if (!ValidateOrder(backup.DisplayOrder, out valid, out err))
                throw new ArgumentException("invalid boot order backup: " + err);
            var clean = new BootOrderBackup
            {
                Schema = 1,
                SavedUtc = string.IsNullOrEmpty(backup.SavedUtc)
                    ? DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture)
                    : backup.SavedUtc,
                DisplayOrder = new List<string>(valid)
            };
            return new JavaScriptSerializer().Serialize(clean);
        }

        public static bool TryParseTrustedBackup(string json, bool isTrustedOwner, out BootOrderBackup backup)
        {
            backup = null;
            if (!isTrustedOwner || string.IsNullOrWhiteSpace(json)) return false;
            try
            {
                var parsed = new JavaScriptSerializer().Deserialize<BootOrderBackup>(json);
                if (parsed == null || parsed.Schema != 1) return false;
                string[] valid;
                string err;
                if (!ValidateOrder(parsed.DisplayOrder, out valid, out err)) return false;
                backup = new BootOrderBackup
                {
                    Schema = 1,
                    SavedUtc = parsed.SavedUtc ?? "",
                    DisplayOrder = new List<string>(valid)
                };
                return true;
            }
            catch (Exception)
            {
                return false;
            }
        }

        public static string SerializeSnapshot(BootOrderSnapshot snap)
        {
            return new JavaScriptSerializer().Serialize(snap ?? new BootOrderSnapshot());
        }

        public static bool TryParseSnapshot(string json, out BootOrderSnapshot snap)
        {
            snap = null;
            if (string.IsNullOrWhiteSpace(json)) return false;
            try
            {
                var parsed = new JavaScriptSerializer().Deserialize<BootOrderSnapshot>(json);
                if (parsed == null) return false;
                if (parsed.Entries == null) parsed.Entries = new List<BootOrderEntry>();
                if (parsed.BootSequence == null) parsed.BootSequence = new List<string>();
                if (parsed.PreviousOrder == null) parsed.PreviousOrder = new List<string>();
                snap = parsed;
                return true;
            }
            catch (Exception)
            {
                return false;
            }
        }

        // ---- Safe reorder & rollback execution (never deletes any firmware entry) ---------------------------------

        static List<string> ReadCurrentDisplayOrder(IEfiBcdRunner bcd, out string error)
        {
            error = null;
            if (bcd == null) { error = "no bcdedit runner"; return null; }
            var r = bcd.Run("/enum {fwbootmgr}");
            if (r == null || r.ExitCode != 0)
            {
                r = bcd.Run("/enum firmware");
                if (r == null || r.ExitCode != 0)
                {
                    error = "cannot read current firmware boot order";
                    return null;
                }
            }
            var parsed = ParseBcdOutput(r.Output, null, false);
            if (!parsed.Readable || parsed.Entries.Count == 0)
            {
                error = parsed.Error ?? "firmware boot order is empty";
                return null;
            }
            return parsed.Entries.Select(e => e.Id).ToList();
        }

        public static EfiActionResult ApplyOrder(
            IList<string> requestedIds,
            IEfiBcdRunner bcd,
            Action<BootOrderBackup> saveBackup,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "efi-boot-order", DryRun = dryRun };
            string[] valid;
            string err;
            if (!ValidateOrder(requestedIds, out valid, out err))
            {
                res.Refusal = "invalid boot order: " + err;
                return res;
            }

            string readErr;
            var current = ReadCurrentDisplayOrder(bcd, out readErr);
            if (current == null)
            {
                res.Refusal = readErr;
                return res;
            }

            // Safety invariant: strictly reorder existing firmware entries; never drop or fabricate entries.
            var currentSet = new HashSet<string>(current.Select(CanonicalKey), StringComparer.OrdinalIgnoreCase);
            var reqSet = new HashSet<string>(valid.Select(CanonicalKey), StringComparer.OrdinalIgnoreCase);
            if (currentSet.Count != reqSet.Count || !currentSet.SetEquals(reqSet))
            {
                res.Refusal = "requested boot order must match the exact set of existing firmware entries (reordering never deletes entries)";
                return res;
            }

            string bcdArgs = "/set {fwbootmgr} displayorder " + string.Join(" ", valid);
            res.Steps.Add("save previous firmware displayorder snapshot (" + current.Count.ToString(CultureInfo.InvariantCulture) + " entries)");
            res.Steps.Add("bcdedit " + bcdArgs);
            res.Commands.Add("bcdedit " + bcdArgs);

            if (dryRun)
            {
                res.Ok = true;
                return res;
            }

            var run = bcd.Run(bcdArgs);
            if (run == null || run.ExitCode != 0)
            {
                res.Refusal = "bcdedit failed (exit " + (run == null ? -1 : run.ExitCode).ToString(CultureInfo.InvariantCulture) + ")";
                return res;
            }
            if (saveBackup != null)
            {
                saveBackup(new BootOrderBackup
                {
                    Schema = 1,
                    SavedUtc = DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture),
                    DisplayOrder = new List<string>(current)
                });
            }
            res.Ok = true;
            res.Mutated = true;
            return res;
        }

        public static EfiActionResult RestoreOrder(
            BootOrderBackup backup,
            IEfiBcdRunner bcd,
            Action<BootOrderBackup> saveBackup,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "efi-boot-order-restore", DryRun = dryRun };
            if (backup == null || backup.DisplayOrder == null || backup.DisplayOrder.Count == 0)
            {
                res.Refusal = "no saved previous boot order backup found";
                return res;
            }
            string[] savedValid;
            string err;
            if (!ValidateOrder(backup.DisplayOrder, out savedValid, out err))
            {
                res.Refusal = "saved previous boot order backup is invalid: " + err;
                return res;
            }

            string readErr;
            var current = ReadCurrentDisplayOrder(bcd, out readErr);
            if (current == null)
            {
                res.Refusal = readErr;
                return res;
            }

            // Reconstruct order using saved entries that still exist, preserving any entries added since backup.
            var currentByKey = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var curId in current)
            {
                string key = CanonicalKey(curId);
                if (!currentByKey.ContainsKey(key)) currentByKey[key] = NormalizeId(curId);
            }

            var restored = new List<string>();
            var placed = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var savedId in savedValid)
            {
                string key = CanonicalKey(savedId);
                string liveId;
                if (currentByKey.TryGetValue(key, out liveId) && placed.Add(key))
                    restored.Add(liveId);
            }
            foreach (var curId in current)
            {
                string key = CanonicalKey(curId);
                if (placed.Add(key)) restored.Add(NormalizeId(curId));
            }
            if (restored.Count == 0)
            {
                res.Refusal = "none of the current firmware boot entries could be ordered";
                return res;
            }

            string bcdArgs = "/set {fwbootmgr} displayorder " + string.Join(" ", restored.ToArray());
            res.Steps.Add("restore previous firmware displayorder (" + restored.Count.ToString(CultureInfo.InvariantCulture) + " entries)");
            res.Steps.Add("bcdedit " + bcdArgs);
            res.Commands.Add("bcdedit " + bcdArgs);

            if (dryRun)
            {
                res.Ok = true;
                return res;
            }

            var run = bcd.Run(bcdArgs);
            if (run == null || run.ExitCode != 0)
            {
                res.Refusal = "bcdedit failed (exit " + (run == null ? -1 : run.ExitCode).ToString(CultureInfo.InvariantCulture) + ")";
                return res;
            }
            if (saveBackup != null)
            {
                saveBackup(new BootOrderBackup
                {
                    Schema = 1,
                    SavedUtc = DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture),
                    DisplayOrder = new List<string>(current)
                });
            }
            res.Ok = true;
            res.Mutated = true;
            return res;
        }

        // Deterministic fixture for --smoke and --smoke-render (no disk/WMI/bcdedit access).
        public static BootOrderSnapshot Fixture()
        {
            return new BootOrderSnapshot
            {
                Readable = true,
                Entries = new List<BootOrderEntry>
                {
                    new BootOrderEntry
                    {
                        Id = "{aaaaaaaa-1111-2222-3333-444444444444}",
                        Description = EfiStageConstants.BootEntryDescription,
                        Path = EfiStageConstants.StageEfiPath,
                        IsNagiEfi = true,
                        IsWindowsBootManager = false,
                        IsCurrent = true
                    },
                    new BootOrderEntry
                    {
                        Id = WindowsBootMgrAlias,
                        Description = "Windows Boot Manager",
                        Path = EfiStageConstants.WindowsBootMgrEfiPath,
                        IsNagiEfi = false,
                        IsWindowsBootManager = true,
                        IsCurrent = false
                    },
                    new BootOrderEntry
                    {
                        Id = "{bbbbbbbb-1111-2222-3333-444444444444}",
                        Description = "UEFI USB Drive",
                        Path = EfiStageConstants.UsbDefaultBootEfiPath,
                        IsNagiEfi = false,
                        IsWindowsBootManager = false,
                        IsCurrent = false
                    }
                },
                PreviousOrder = new List<string>
                {
                    WindowsBootMgrAlias,
                    "{aaaaaaaa-1111-2222-3333-444444444444}",
                    "{bbbbbbbb-1111-2222-3333-444444444444}"
                },
                PreviousSavedUtc = "2026-12-01T10:00:00Z"
            };
        }
    }
}
