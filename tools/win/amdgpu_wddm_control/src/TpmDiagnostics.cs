// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pure read-only TPM 2.0 / pre-OS handoff diagnostics summary for the optional Windows Control App viewer
// (docs/design/tpm-preos.md). Parses only cleartext BCTS state-file headers (48 bytes; never touches keys or
// encrypted TPM blobs) and bounded stage log lines. No WinForms, file I/O, or Win32 calls here.
using System;
using System.Globalization;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public sealed class TpmStateSlotHeader
    {
        public bool Present { get; set; }
        public bool Valid { get; set; }
        public ulong Sequence { get; set; }
        public uint BlobBytes { get; set; }
    }

    public sealed class TpmStageLogInfo
    {
        public bool HasBootRecord { get; set; }
        public bool Pcr7AuthorityMeasured { get; set; }
        public string StartupMode { get; set; } = "unknown";   // "state", "clear", "unknown"
    }

    public sealed class TpmDiagnosticsSummary
    {
        public string HandoffKind { get; set; } = "unavailable"; // "confirmed", "ready", "pending", "bad", "not-active", "needs-admin", "unavailable"
        public uint HandoffBytes { get; set; }
        public string ActiveSlot { get; set; } = "unknown";      // "A", "B", "none", "invalid", "unknown"
        public ulong ActiveSequence { get; set; }
        public bool SlotAValid { get; set; }
        public bool SlotBValid { get; set; }
        public ulong SequenceA { get; set; }
        public ulong SequenceB { get; set; }
        public string StartupMode { get; set; } = "unknown";     // "state", "clear", "unknown"
        public string Pcr7AuthorityKind { get; set; } = "unknown"; // "measured", "enforce-configured", "audit", "off", "unknown"
    }

    public static class TpmDiagnostics
    {
        // Matches driver/tpm/statefile.h cleartext header constants.
        public const uint StatefileMagic = 0x53544342u;       // "BCTS"
        public const ushort StatefileVersion = 1;
        public const ushort StatefileHeaderBytes = 48;
        public const uint StatefileTagBytes = 16u;
        public const uint StatefileMaxBlobBytes = 512u * 1024u;

        // Parses the 48-byte cleartext BCTS header of state-a.bin or state-b.bin without decrypting any payload.
        public static TpmStateSlotHeader ParseStateHeader(byte[] header, long fileLength)
        {
            if (header == null || fileLength <= 0)
                return new TpmStateSlotHeader { Present = false, Valid = false };
            var info = new TpmStateSlotHeader { Present = true, Valid = false };
            if (header.Length < StatefileHeaderBytes) return info;

            uint magic = BitConverter.ToUInt32(header, 0);
            ushort version = BitConverter.ToUInt16(header, 4);
            ushort headerBytes = BitConverter.ToUInt16(header, 6);
            ulong sequence = BitConverter.ToUInt64(header, 8);
            uint blobBytes = BitConverter.ToUInt32(header, 16);

            if (magic != StatefileMagic || version != StatefileVersion || headerBytes != StatefileHeaderBytes)
                return info;
            if (sequence == 0UL || blobBytes == 0u || blobBytes > StatefileMaxBlobBytes)
                return info;
            long expectedLength = (long)StatefileHeaderBytes + (long)blobBytes + (long)StatefileTagBytes;
            if (fileLength != expectedLength)
                return info;

            info.Valid = true;
            info.Sequence = sequence;
            info.BlobBytes = blobBytes;
            return info;
        }

        // Parses the last boot section of bc250-stage.log (after the last "BC-250 stage, version" marker).
        public static TpmStageLogInfo ParseStageLog(string logText)
        {
            var info = new TpmStageLogInfo();
            if (string.IsNullOrEmpty(logText)) return info;

            int lastStart = logText.LastIndexOf("BC-250 stage, version", StringComparison.Ordinal);
            string section = lastStart >= 0 ? logText.Substring(lastStart) : logText;
            info.HasBootRecord = lastStart >= 0;

            if (section.IndexOf("PCR 7 authority measured", StringComparison.Ordinal) >= 0)
                info.Pcr7AuthorityMeasured = true;

            if (section.IndexOf("Startup(STATE) succeeded", StringComparison.Ordinal) >= 0)
                info.StartupMode = "state";
            else if (section.IndexOf("Startup(CLEAR)", StringComparison.Ordinal) >= 0 ||
                     section.IndexOf("TCG2 protocol installed:", StringComparison.Ordinal) >= 0)
                info.StartupMode = "clear";

            return info;
        }

        public static TpmDiagnosticsSummary Build(
            TpmWitnessReading witness,
            EfiStageFileState files,
            TpmStateSlotHeader slotA,
            TpmStateSlotHeader slotB,
            string stageLogTail)
        {
            var d = new TpmDiagnosticsSummary();

            if (witness != null)
            {
                d.HandoffBytes = witness.HandoffBytes;
                if (witness.StageBootConfirmed) d.HandoffKind = "confirmed";
                else if (!witness.Available && witness.Win32Error == 5) d.HandoffKind = "needs-admin";
                else if (witness.Available)
                {
                    switch (witness.Handoff)
                    {
                        case TpmHandoffState.Taken: d.HandoffKind = "confirmed"; break;
                        case TpmHandoffState.Ready: d.HandoffKind = "ready"; break;
                        case TpmHandoffState.Pending: d.HandoffKind = "pending"; break;
                        case TpmHandoffState.Bad: d.HandoffKind = "bad"; break;
                        default: d.HandoffKind = "not-active"; break;
                    }
                }
            }

            if (slotA != null || slotB != null)
            {
                bool aPresent = slotA != null && slotA.Present;
                bool bPresent = slotB != null && slotB.Present;
                bool aValid = slotA != null && slotA.Valid;
                bool bValid = slotB != null && slotB.Valid;
                d.SlotAValid = aValid;
                d.SlotBValid = bValid;
                d.SequenceA = aValid ? slotA.Sequence : 0UL;
                d.SequenceB = bValid ? slotB.Sequence : 0UL;

                if (aValid && bValid)
                {
                    // Matches driver/tpm/statefile.c tpm_statefile_choose: higher sequence wins, tie -> A.
                    if (slotB.Sequence > slotA.Sequence)
                    {
                        d.ActiveSlot = "B";
                        d.ActiveSequence = slotB.Sequence;
                    }
                    else
                    {
                        d.ActiveSlot = "A";
                        d.ActiveSequence = slotA.Sequence;
                    }
                }
                else if (aValid)
                {
                    d.ActiveSlot = "A";
                    d.ActiveSequence = slotA.Sequence;
                }
                else if (bValid)
                {
                    d.ActiveSlot = "B";
                    d.ActiveSequence = slotB.Sequence;
                }
                else if (aPresent || bPresent)
                {
                    d.ActiveSlot = "invalid";
                }
                else
                {
                    d.ActiveSlot = "none";
                }
            }
            else if (files != null)
            {
                bool anyPresent = files.TpmDirPresent && (files.TpmStateAPresent || files.TpmStateBPresent);
                d.ActiveSlot = anyPresent ? "unknown" : "none";
            }

            var logInfo = ParseStageLog(stageLogTail);
            d.StartupMode = logInfo.StartupMode;

            string sbMode = files != null && files.RecordedOptions != null ? files.RecordedOptions.SbMode : null;
            string sbWin = files != null && files.RecordedOptions != null ? files.RecordedOptions.SbWindows : null;
            if (logInfo.Pcr7AuthorityMeasured)
            {
                d.Pcr7AuthorityKind = "measured";
            }
            else if (string.Equals(sbWin, "off", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(sbMode, "off", StringComparison.OrdinalIgnoreCase))
            {
                d.Pcr7AuthorityKind = "off";
            }
            else if (string.Equals(sbMode, "enforce", StringComparison.OrdinalIgnoreCase))
            {
                d.Pcr7AuthorityKind = "enforce-configured";
            }
            else if (string.Equals(sbMode, "audit", StringComparison.OrdinalIgnoreCase))
            {
                d.Pcr7AuthorityKind = "audit";
            }
            else
            {
                d.Pcr7AuthorityKind = "unknown";
            }

            return d;
        }

        // Plain-word localized UI formatters (G-NOINT safe).
        public static string HandoffText(TpmDiagnosticsSummary d)
        {
            if (d == null) return Strings.T("efi.tpm.unavailable");
            switch (d.HandoffKind)
            {
                case "confirmed": return Strings.T("efi.tpm.confirmed");
                case "ready": return Strings.T("efi.tpm.ready");
                case "pending": return Strings.T("efi.tpm.pending");
                case "bad": return Strings.T("efi.tpm.bad");
                case "not-active": return Strings.T("efi.tpm.not-active");
                case "needs-admin": return Strings.T("efi.tpm.needs-admin");
                default: return Strings.T("efi.tpm.unavailable");
            }
        }

        public static string StateSlotText(TpmDiagnosticsSummary d)
        {
            if (d == null) return Strings.T("efi.tpm.slot.unknown");
            if ((d.ActiveSlot == "A" || d.ActiveSlot == "B") && d.ActiveSequence > 0UL)
                return Strings.T("efi.tpm.slot.active", d.ActiveSlot, d.ActiveSequence.ToString(CultureInfo.InvariantCulture));
            if (d.ActiveSlot == "invalid") return Strings.T("efi.tpm.slot.invalid");
            if (d.ActiveSlot == "none") return Strings.T("efi.tpm.slot.none");
            return Strings.T("efi.tpm.slot.unknown");
        }

        public static string AuthorityText(TpmDiagnosticsSummary d)
        {
            if (d == null) return Strings.T("efi.tpm.authority.unknown");
            switch (d.Pcr7AuthorityKind)
            {
                case "measured": return Strings.T("efi.tpm.authority.measured");
                case "enforce-configured": return Strings.T("efi.tpm.authority.enforce");
                case "audit": return Strings.T("efi.tpm.authority.audit");
                case "off": return Strings.T("efi.tpm.authority.off");
                default: return Strings.T("efi.tpm.authority.unknown");
            }
        }

        public static string FormatTechnical(TpmDiagnosticsSummary d)
        {
            if (d == null) return "handoff=unavailable";
            var sb = new StringBuilder();
            sb.Append("handoff=").Append(d.HandoffKind ?? "unavailable");
            sb.Append(", slot=").Append(d.ActiveSlot ?? "unknown");
            if (d.ActiveSequence > 0UL)
                sb.Append(", seq=").Append(d.ActiveSequence.ToString(CultureInfo.InvariantCulture));
            if (!string.IsNullOrEmpty(d.StartupMode) && d.StartupMode != "unknown")
                sb.Append(", startup=").Append(d.StartupMode);
            sb.Append(", pcr7-authority=").Append(d.Pcr7AuthorityKind ?? "unknown");
            return sb.ToString();
        }
    }
}
