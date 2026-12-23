// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shared EFI stage management library for the Installer and the Control App (docs/design/efi-stage-management.md).
//
// Manages the signed bc250-stage.efi binary, its Secure Boot databases, its load options, the pre-OS TPM state
// preservation invariant (\EFI\BC250\tpm), GPT NVMe and MBR USB ESP identity resolution, Layer 2 firmware boot
// entries (one-time first start promoted only after a confirmed TPM witness), Layer 3 P6 Secure Boot key enrollment
// (db -> KEK -> PK), and BitLocker suspension decisions around PCR-0 / PCR-7 / first-boot transitions.
//
// Compiled with Add-Type by Windows PowerShell 5.1 (C# 5) and directly by the Control App build (/warnaserror+).
// Pure ASCII and C# 5 syntax only. All OS, filesystem, firmware variable, BCD, BitLocker and TPM device calls are
// behind interfaces so host tests run offline with deterministic fixtures.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32.SafeHandles;

namespace AmdgpuWddm
{
    // Matches driver/common/volume.h (BC250_VOLUME_*).
    public enum EfiVolumeKind
    {
        None = 0,
        Gpt = 1,
        Mbr = 2
    }

    // Matches driver/tpm/tpmserv_ioctl.h (TPMSERV_HANDOFF_*).
    public enum TpmHandoffState : uint
    {
        Pending = 0u,
        None = 1u,
        Ready = 2u,
        Taken = 3u,
        Bad = 4u
    }

    public enum FirmwareSecureBootKind
    {
        Unknown = 0,
        LegacyBios = 1,
        StockNoSecureBoot = 2,
        P6SetupMode = 3,
        P6UserModeProjectPk = 4,
        P6UserModeOtherPk = 5
    }

    public enum EfiBitLockerChangeKind
    {
        Layer1NoBootEntry = 0,
        KeyEnrollmentPcr7 = 1,
        FirstBootThroughStage = 2,
        StageUpdatePcr0 = 3
    }

    // Volume identity shared between GPT (partition GUID) and MBR (32-bit disk signature, start LBA, partition number).
    public sealed class EfiVolumeIdentity : IEquatable<EfiVolumeIdentity>
    {
        public EfiVolumeKind Kind { get; set; }
        public Guid PartitionGuid { get; set; }
        public uint MbrDiskSignature { get; set; }
        public ulong MbrStartLba { get; set; }
        public uint MbrPartitionNumber { get; set; }

        public bool IsValid
        {
            get
            {
                if (Kind == EfiVolumeKind.Gpt) return PartitionGuid != Guid.Empty;
                if (Kind == EfiVolumeKind.Mbr) return MbrPartitionNumber > 0u && MbrStartLba > 0UL;
                return false;
            }
        }

        public static EfiVolumeIdentity FromGpt(Guid partitionGuid)
        {
            if (partitionGuid == Guid.Empty) throw new ArgumentException("GPT partition GUID must not be empty");
            return new EfiVolumeIdentity { Kind = EfiVolumeKind.Gpt, PartitionGuid = partitionGuid };
        }

        public static EfiVolumeIdentity FromMbr(uint diskSignature, ulong startLba, uint partitionNumber)
        {
            if (partitionNumber == 0u) throw new ArgumentException("MBR partition number must start at 1");
            if (startLba == 0UL) throw new ArgumentException("MBR start LBA must be positive");
            return new EfiVolumeIdentity
            {
                Kind = EfiVolumeKind.Mbr,
                MbrDiskSignature = diskSignature,
                MbrStartLba = startLba,
                MbrPartitionNumber = partitionNumber
            };
        }

        // Converts Windows byte offset + sector size into MBR start LBA (docs/design/efi-stage-management.md).
        public static EfiVolumeIdentity FromMbrByteOffset(uint diskSignature, ulong startOffsetBytes, uint sectorSize, uint partitionNumber)
        {
            if (sectorSize == 0u || (sectorSize & (sectorSize - 1u)) != 0u)
                throw new ArgumentException("sector size must be a power of two");
            if (startOffsetBytes == 0UL || (startOffsetBytes % sectorSize) != 0UL)
                throw new ArgumentException("MBR start offset is not aligned to sector size");
            return FromMbr(diskSignature, startOffsetBytes / sectorSize, partitionNumber);
        }

        public bool Equals(EfiVolumeIdentity other)
        {
            if (ReferenceEquals(other, null)) return false;
            if (Kind != other.Kind) return false;
            if (Kind == EfiVolumeKind.Gpt) return PartitionGuid == other.PartitionGuid;
            if (Kind == EfiVolumeKind.Mbr)
                return MbrDiskSignature == other.MbrDiskSignature &&
                       MbrStartLba == other.MbrStartLba &&
                       MbrPartitionNumber == other.MbrPartitionNumber;
            return true;
        }

        public override bool Equals(object obj)
        {
            return Equals(obj as EfiVolumeIdentity);
        }

        public override int GetHashCode()
        {
            if (Kind == EfiVolumeKind.Gpt) return PartitionGuid.GetHashCode();
            if (Kind == EfiVolumeKind.Mbr)
                return unchecked((int)(MbrDiskSignature ^ (uint)(MbrStartLba & 0xFFFFFFFFUL) ^ (MbrPartitionNumber * 397u)));
            return 0;
        }

        public string Format()
        {
            if (Kind == EfiVolumeKind.Gpt)
                return "GPT:" + PartitionGuid.ToString("B").ToUpperInvariant();
            if (Kind == EfiVolumeKind.Mbr)
                return string.Format(CultureInfo.InvariantCulture, "MBR:{0:X8}:lba={1}:part={2}",
                    MbrDiskSignature, MbrStartLba, MbrPartitionNumber);
            return "NONE";
        }

        public override string ToString()
        {
            return Format();
        }
    }

    public sealed class EspCandidate
    {
        public string VolumeRoot { get; set; }
        public EfiVolumeIdentity Identity { get; set; }
        public string PartitionStyle { get; set; }         // "GPT" or "MBR"
        public Guid PartitionTypeGuid { get; set; }        // GPT: C12A7328-F81F-11D2-BA4B-00A0C93EC93B
        public byte MbrPartitionType { get; set; }         // MBR: 0x0C (12) FAT32 LBA, 0x0B (11), 0xEF
        public string FileSystem { get; set; }             // "FAT32"
        public string BusType { get; set; }                // "NVMe", "USB", etc.
        public int DiskNumber { get; set; }                // Windows physical disk number (-1 if unknown)
        public string FriendlyName { get; set; }           // Physical disk model / friendly name
        public ulong DiskSizeBytes { get; set; }           // Physical disk capacity in bytes
        public bool IsSystem { get; set; }                 // Get-Disk IsSystem
        public bool IsBoot { get; set; }                   // Get-Disk IsBoot
        public bool IsOsBootDisk { get; set; }             // True for the physical disk hosting the running OS
        public bool HasWindowsBootManager { get; set; }
        public bool HasStage { get; set; }

        public EspCandidate()
        {
            DiskNumber = -1;
        }

        public string FormatDiskLabel()
        {
            var sb = new StringBuilder();
            if (DiskNumber >= 0) sb.Append("Disk ").Append(DiskNumber.ToString(CultureInfo.InvariantCulture));
            else sb.Append("Disk");
            if (!string.IsNullOrWhiteSpace(FriendlyName)) sb.Append(" - ").Append(FriendlyName.Trim());
            var tags = new List<string>();
            if (DiskSizeBytes > 0UL)
            {
                double gb = DiskSizeBytes / (1024.0 * 1024.0 * 1024.0);
                tags.Add(gb >= 100.0
                    ? Math.Round(gb).ToString(CultureInfo.InvariantCulture) + " GB"
                    : gb.ToString("0.0", CultureInfo.InvariantCulture) + " GB");
            }
            if (!string.IsNullOrWhiteSpace(BusType)) tags.Add(BusType.Trim());
            if (!string.IsNullOrWhiteSpace(PartitionStyle)) tags.Add(PartitionStyle.Trim());
            if (tags.Count > 0) sb.Append(" (").Append(string.Join(", ", tags.ToArray())).Append(')');
            return sb.ToString();
        }
    }

    public sealed class EspResolution
    {
        public bool Ok { get; set; }
        public EspCandidate Selected { get; set; }
        public List<EspCandidate> Candidates { get; set; }
        public string MediaRoute { get; set; }             // "gpt-nvme", "gpt-usb", "mbr-usb", or "unknown"
        public string Reason { get; set; }
        public bool Ambiguous { get; set; }
        public bool MatchedByWitness { get; set; }
        public bool SelectedByUser { get; set; }

        public EspResolution()
        {
            Candidates = new List<EspCandidate>();
        }
    }

    // Matches struct tpmserv_status in driver/tpm/tpmserv_ioctl.h (version 3, 64 bytes).
    [StructLayout(LayoutKind.Sequential)]
    public struct TpmServicerStatusRaw
    {
        public uint Version;
        public uint Attached;
        public ulong Page;
        public uint Commands;
        public uint BadSize;
        public uint StartWhileIdle;
        public uint Cancels;
        public uint Ready;
        public uint Idle;
        public uint LocalityRequests;
        public uint LocalityRelinquish;
        public uint Redelivered;
        public uint Failed;
        public uint Handoff;
        public uint HandoffBytes;
    }

    public sealed class TpmWitnessReading
    {
        public bool Available { get; set; }
        public int Win32Error { get; set; }
        public string Error { get; set; }
        public uint Version { get; set; }
        public bool Attached { get; set; }
        public TpmHandoffState Handoff { get; set; }
        public uint HandoffBytes { get; set; }
        public EfiVolumeIdentity WitnessVolume { get; set; }

        // Confirmed start through the stage: status version matches, filter attached, handoff TAKEN, sound frame size.
        public bool StageBootConfirmed
        {
            get
            {
                return Available &&
                       Version == EfiStageConstants.TpmServStatusVersion &&
                       Attached &&
                       Handoff == TpmHandoffState.Taken &&
                       HandoffBytes >= EfiStageConstants.TpmHandoffHeaderBytes &&
                       HandoffBytes <= EfiStageConstants.TpmHandoffMaxBytes;
            }
        }
    }

    public sealed class FirmwareVariableResult
    {
        public byte[] Bytes { get; set; }
        public int Win32Error { get; set; }
        public int PrivilegeError { get; set; }
    }

    public sealed class FirmwareSecureBootReading
    {
        public FirmwareSecureBootKind Kind { get; set; }
        public bool? SecureBootOn { get; set; }
        public bool? SetupModeOn { get; set; }
        public bool PkPresent { get; set; }
        public string PkSha256 { get; set; }
        public bool KekHasProjectKey { get; set; }
        public bool KekHasMicrosoftKey { get; set; }
        public bool DbTrustsStageCert { get; set; }
        public string Detail { get; set; }
        public int Win32Error { get; set; }
    }

    public sealed class StageSignatureCheck
    {
        public bool Signed { get; set; }
        public bool TrustedByDb { get; set; }
        public string SignerSha256 { get; set; }
        public string Detail { get; set; }
    }

    public sealed class EfiBcdRun
    {
        public int ExitCode { get; set; }
        public string Output { get; set; }
    }

    public sealed class EfiStageOptions
    {
        public bool CoreUnlock { get; set; }
        public bool Acpi { get; set; }
        public bool PreOsTpm { get; set; }
        public bool Iommu { get; set; }
        public string SbMode { get; set; }         // "audit", "enforce", "off"
        public string SbWindows { get; set; }      // "0", "1", "off"
        public string ResetMethod { get; set; }    // "warm", "fadt", "none"
        public string LogMode { get; set; }        // "1", "0", "line"

        public EfiStageOptions()
        {
            CoreUnlock = true;
            Acpi = true;
            PreOsTpm = true;
            Iommu = true;
            SbMode = "audit";
            SbWindows = "0";
            ResetMethod = "warm";
            LogMode = "1";
        }

        public EfiStageOptions Clone()
        {
            return new EfiStageOptions
            {
                CoreUnlock = CoreUnlock,
                Acpi = Acpi,
                PreOsTpm = PreOsTpm,
                Iommu = Iommu,
                SbMode = SbMode,
                SbWindows = SbWindows,
                ResetMethod = ResetMethod,
                LogMode = LogMode
            };
        }

        // Validates invariants from docs/design/efi-resident-stage.md. Returns null when valid, else refusal reason.
        public string Validate(bool hasDbEsl, bool hasDbxEsl)
        {
            if (SbMode != "audit" && SbMode != "enforce" && SbMode != "off")
                return "sb.mode must be audit, enforce or off";
            if (SbWindows != "0" && SbWindows != "1" && SbWindows != "off")
                return "sb.windows must be 0, 1 or off";
            if (ResetMethod != "warm" && ResetMethod != "fadt" && ResetMethod != "none")
                return "reset must be warm, fadt or none";
            if (LogMode != "1" && LogMode != "0" && LogMode != "line")
                return "log must be 1, 0 or line";
            if (SbWindows == "1")
            {
                if (SbMode != "enforce")
                    return "sb.windows=1 requires sb.mode=enforce";
                if (!hasDbEsl || !hasDbxEsl)
                    return "sb.windows=1 with sb.mode=enforce requires both db.esl and dbx.esl";
            }
            if (SbMode == "enforce" && SbWindows != "off" && (!hasDbEsl || !hasDbxEsl))
                return "sb.mode=enforce requires both db.esl and dbx.esl beside the stage";
            return null;
        }

        // Canonical load options string understood by tools/efi/stage/src/stage_options.c (ASCII name=value tokens).
        public string ToLoadOptions()
        {
            var tokens = new List<string>();
            if (!CoreUnlock) tokens.Add("unlock=0");
            else if (ResetMethod != "warm") tokens.Add("reset=" + ResetMethod);
            if (!Acpi) tokens.Add("acpi=0");
            if (!Iommu) tokens.Add("iommu=0");
            if (!PreOsTpm) tokens.Add("tpm=0");
            else tokens.Add("acpi.ssdt.tpm=1");
            if (SbWindows == "off")
            {
                // Per efi-resident-stage.md: sb.windows=off reports SecureBoot=0 and does not read sb.mode.
                tokens.Add("sb.windows=off");
            }
            else if (SbMode == "off")
            {
                tokens.Add("sb=0");
            }
            else
            {
                if (SbMode == "enforce") tokens.Add("sb.mode=enforce");
                if (SbWindows == "1") tokens.Add("sb.windows=1");
            }
            if (LogMode != "1") tokens.Add("log=" + LogMode);
            return string.Join(" ", tokens.ToArray());
        }

        public static EfiStageOptions ParseLoadOptions(string text)
        {
            var o = new EfiStageOptions();
            if (string.IsNullOrWhiteSpace(text)) return o;
            var parts = text.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            foreach (var raw in parts)
            {
                int eq = raw.IndexOf('=');
                if (eq <= 0 || eq >= raw.Length - 1) continue;
                string k = raw.Substring(0, eq);
                string v = raw.Substring(eq + 1);
                if (k == "unlock") o.CoreUnlock = (v != "0");
                else if (k == "acpi") o.Acpi = (v != "0");
                else if (k == "iommu") o.Iommu = (v != "0");
                else if (k == "tpm") o.PreOsTpm = (v != "0");
                else if (k == "acpi.ssdt.tpm" && v == "1") o.PreOsTpm = true;
                else if (k == "sb" && v == "0") o.SbMode = "off";
                else if (k == "sb.mode" && (v == "audit" || v == "enforce")) o.SbMode = v;
                else if (k == "sb.windows" && (v == "0" || v == "1" || v == "off")) o.SbWindows = v;
                else if (k == "reset" && (v == "warm" || v == "fadt" || v == "none")) o.ResetMethod = v;
                else if (k == "log" && (v == "0" || v == "1" || v == "line")) o.LogMode = v;
            }
            return o;
        }

        // Returns true when existingVersion is missing/unknown or older than 39v4 (0.7.216.116),
        // where bc250-stage.cfg defaulted ui.timeout_ms to 2500 instead of 4000.
        public static bool IsLegacyUiTimeoutVersion(string existingVersion)
        {
            if (string.IsNullOrWhiteSpace(existingVersion)) return true;
            string trimmed = existingVersion.Trim();
            if (string.Equals(trimmed, "unknown", StringComparison.OrdinalIgnoreCase)) return true;
            var m = Regex.Match(trimmed, @"^(\d+)\.(\d+)(?:\.(\d+))?(?:\.(\d+))?");
            if (!m.Success) return true;
            long a, b, c = 0, d = 0;
            if (!long.TryParse(m.Groups[1].Value, NumberStyles.None, CultureInfo.InvariantCulture, out a)) return false;
            if (!long.TryParse(m.Groups[2].Value, NumberStyles.None, CultureInfo.InvariantCulture, out b)) return false;
            if (m.Groups[3].Success && !long.TryParse(m.Groups[3].Value, NumberStyles.None, CultureInfo.InvariantCulture, out c)) return false;
            if (m.Groups[4].Success && !long.TryParse(m.Groups[4].Value, NumberStyles.None, CultureInfo.InvariantCulture, out d)) return false;
            if (a != 0L) return a < 0L;
            if (b != 7L) return b < 7L;
            if (c != 216L) return c < 216L;
            return d < 116L;
        }

        // Canonical bc250-stage.cfg key=value text matching tools/efi/stage/src/stage_cfg.c.
        // Preserves user-chosen ui.* lines from existingCfg when present.
        public string ToStageCfgText(string existingCfg)
        {
            return ToStageCfgText(existingCfg, null);
        }

        public string ToStageCfgText(string existingCfg, string existingMetadataVersion)
        {
            var uiLines = new Dictionary<string, string>(StringComparer.Ordinal);
            uiLines["ui.splash"] = "1";
            uiLines["ui.timeout_ms"] = "4000";
            uiLines["ui.holiday"] = "0";
            uiLines["ui.mascot"] = "1";
            string preservedNext = null;
            if (!string.IsNullOrEmpty(existingCfg))
            {
                string[] lines = existingCfg.Replace("\r", "").Split('\n');
                for (int i = 0; i < lines.Length; i++)
                {
                    string line = lines[i].Trim();
                    if (line.Length == 0 || line[0] == '#') continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0 || eq >= line.Length - 1) continue;
                    string k = line.Substring(0, eq).Trim();
                    string v = line.Substring(eq + 1).Trim();
                    if (uiLines.ContainsKey(k)) uiLines[k] = v;
                    else if (string.Equals(k, "next", StringComparison.Ordinal) && !string.IsNullOrEmpty(v)) preservedNext = v;
                }
            }
            if (string.Equals(uiLines["ui.timeout_ms"], "2500", StringComparison.Ordinal) &&
                IsLegacyUiTimeoutVersion(existingMetadataVersion))
            {
                uiLines["ui.timeout_ms"] = "4000";
            }
            var sb = new StringBuilder();
            sb.Append("sb=").Append(SbMode == "off" ? "0" : "1").Append('\n');
            sb.Append("sb.mode=").Append(SbMode == "enforce" ? "enforce" : "audit").Append('\n');
            sb.Append("sb.windows=").Append(SbWindows == "1" ? "1" : (SbWindows == "off" ? "off" : "0")).Append('\n');
            sb.Append("tpm=").Append(PreOsTpm ? "1" : "0").Append('\n');
            sb.Append("unlock=").Append(CoreUnlock ? "1" : "0").Append('\n');
            sb.Append("acpi=").Append(Acpi ? "1" : "0").Append('\n');
            sb.Append("iommu=").Append(Iommu ? "1" : "0").Append('\n');
            sb.Append("log=").Append(LogMode == "0" || LogMode == "line" ? LogMode : "1").Append('\n');
            sb.Append("ui.splash=").Append(uiLines["ui.splash"]).Append('\n');
            sb.Append("ui.timeout_ms=").Append(uiLines["ui.timeout_ms"]).Append('\n');
            sb.Append("ui.holiday=").Append(uiLines["ui.holiday"]).Append('\n');
            sb.Append("ui.mascot=").Append(uiLines["ui.mascot"]).Append('\n');
            if (!string.IsNullOrEmpty(preservedNext))
            {
                sb.Append("next=").Append(preservedNext).Append('\n');
            }
            return sb.ToString();
        }
    }

    public sealed class EfiStageFileState
    {
        public string EspRoot { get; set; }
        public string StageDir { get; set; }
        public bool StagePresent { get; set; }
        public string StageSha256 { get; set; }
        public bool PkEslPresent { get; set; }
        public string PkEslSha256 { get; set; }
        public bool KekEslPresent { get; set; }
        public string KekEslSha256 { get; set; }
        public bool DbEslPresent { get; set; }
        public string DbEslSha256 { get; set; }
        public bool DbxEslPresent { get; set; }
        public string DbxEslSha256 { get; set; }
        public bool StageCfgPresent { get; set; }
        public bool MbrBootX64Staged { get; set; }
        public bool MbrBootX64BackupPresent { get; set; }
        public bool MetadataPresent { get; set; }
        public string InstalledVersion { get; set; }
        public string RecordedStageSha256 { get; set; }
        public string RecordedMediaRoute { get; set; }
        public string RecordedCksPolicyFileName { get; set; }
        public EfiStageOptions RecordedOptions { get; set; }
        public bool TpmDirPresent { get; set; }
        public bool TpmStateAPresent { get; set; }
        public bool TpmStateBPresent { get; set; }
        public bool CoreUnlockMarkPresent { get; set; }
        public bool StageLogPresent { get; set; }
        public long StageLogBytes { get; set; }
        public bool HashMismatch { get; set; }

        public bool FilesHealthy
        {
            get { return StagePresent && !HashMismatch; }
        }
    }

    public sealed class EfiBootEntryInfo
    {
        public string Guid { get; set; }
        public string Description { get; set; }
        public string Path { get; set; }
        public string LoadOptions { get; set; }
    }

    public sealed class EfiFirmwareBootState
    {
        public bool Readable { get; set; }
        public string Error { get; set; }
        public string BootMgrGuid { get; set; }
        public string BootMgrPath { get; set; }
        public EfiBootEntryInfo StageEntry { get; set; }
        public List<string> DisplayOrder { get; set; }
        public List<string> BootSequence { get; set; }

        public EfiFirmwareBootState()
        {
            DisplayOrder = new List<string>();
            BootSequence = new List<string>();
        }

        public bool StageIsFirstInDisplayOrder
        {
            get
            {
                return StageEntry != null && DisplayOrder.Count > 0 &&
                       string.Equals(DisplayOrder[0], StageEntry.Guid, StringComparison.OrdinalIgnoreCase);
            }
        }

        public bool StageInBootSequence
        {
            get
            {
                if (StageEntry == null) return false;
                for (int i = 0; i < BootSequence.Count; i++)
                    if (string.Equals(BootSequence[i], StageEntry.Guid, StringComparison.OrdinalIgnoreCase))
                        return true;
                return false;
            }
        }

        public bool BootMgrInDisplayOrder
        {
            get
            {
                if (string.IsNullOrEmpty(BootMgrGuid)) return false;
                for (int i = 0; i < DisplayOrder.Count; i++)
                    if (string.Equals(DisplayOrder[i], BootMgrGuid, StringComparison.OrdinalIgnoreCase))
                        return true;
                return false;
            }
        }
    }

    public sealed class EfiActionResult
    {
        public bool Ok { get; set; }
        public bool DryRun { get; set; }
        public bool Mutated { get; set; }
        public string Action { get; set; }
        public string StageGuid { get; set; }
        public string Refusal { get; set; }
        public List<string> Steps { get; set; }
        public List<string> Commands { get; set; }

        public EfiActionResult()
        {
            Steps = new List<string>();
            Commands = new List<string>();
        }
    }

    public sealed class EfiBitLockerDecision
    {
        public bool SuspendRequired { get; set; }
        public string Action { get; set; }       // "none", "suspend", "have-key", "unknown"
        public int RebootCount { get; set; }
        public string Reason { get; set; }
    }

    public sealed class EfiKeyEnrollmentPlan
    {
        public bool Allowed { get; set; }
        public string Mode { get; set; }         // "none", "setup-full", "kek-db-append", "already-enrolled", "refused"
        public string Refusal { get; set; }
        public bool RequiresBitLockerSuspend { get; set; }
        public List<string> WriteOrder { get; set; }  // e.g. ["db", "KEK", "PK"]
        public List<string> Notes { get; set; }

        public EfiKeyEnrollmentPlan()
        {
            WriteOrder = new List<string>();
            Notes = new List<string>();
        }
    }

    public sealed class EfiStagePayload
    {
        public string Version { get; set; }
        public string StageFilePath { get; set; }
        public string StageSha256 { get; set; }
        public string PkEslPath { get; set; }
        public string PkEslSha256 { get; set; }
        public string KekEslPath { get; set; }
        public string KekEslSha256 { get; set; }
        public string DbEslPath { get; set; }
        public string DbEslSha256 { get; set; }
        public string DbxEslPath { get; set; }
        public string DbxEslSha256 { get; set; }
        public string CksPolicyPath { get; set; }
        public string CksPolicyFileName { get; set; }
        public string CksPolicySha256 { get; set; }
        // The additional terms of the loader (LICENSE-EFI-TPM.md). Whoever gets a copy of the loader must
        // also get this file, so a tool that writes the loader to a medium writes the file next to it.
        public string TermsFilePath { get; set; }
    }

    // Injectable interfaces for 100% offline host testing.
    public interface IEfiBcdRunner
    {
        EfiBcdRun Run(string arguments);
    }

    public interface IFirmwareVariableProvider
    {
        FirmwareVariableResult Read(string name, string namespaceGuid);
    }

    public interface ITpmWitnessProvider
    {
        TpmWitnessReading Read();
    }

    public interface IStageSignatureVerifier
    {
        StageSignatureCheck Verify(string stageFilePath, FirmwareSecureBootReading firmware);
    }

    public interface ISecureBootKeyWriter
    {
        bool WriteVariable(string variableName, byte[] signedPayload, out string error);
    }

    public interface IBitLockerSuspender
    {
        string ReadState();
        bool Suspend(int rebootCount, out string error);
    }

    public static class EfiStageConstants
    {
        public const string StageRelDir = @"EFI\BC250";
        public const string TpmRelDir = @"EFI\BC250\tpm";
        public const string BootRelDir = @"EFI\Boot";
        public const string CiPoliciesActiveRelDir = @"EFI\Microsoft\Boot\CiPolicies\Active";
        public const string StageFileName = "bc250-stage.efi";
        public const string StageCfgFileName = "bc250-stage.cfg";
        public const string BootX64FileName = "bootx64.efi";
        public const string BootX64BackupFileName = "bootx64.orig.efi";
        public const string StageEfiPath = @"\EFI\BC250\bc250-stage.efi";
        public const string WindowsBootMgrEfiPath = @"\EFI\Microsoft\Boot\bootmgfw.efi";
        public const string UsbDefaultBootEfiPath = @"\EFI\Boot\bootx64.efi";
        // The additional terms of the EFI loader and of the TPM module, in the root of the repository and of
        // the package (LICENSE-EFI-TPM.md).
        public const string TermsFileName = "LICENSE-EFI-TPM.md";
        // The copy of the terms of the loader that \\EFI\\Boot held before an activation, kept beside the
        // backup of that loader (bootx64.orig.efi) so that the undo brings the pair back together.
        public const string TermsFileBackupName = "LICENSE-EFI-TPM.orig.md";
        // The hash of that text, with LF line endings. A program of this project compares the bytes of the
        // file with it before it puts the loader on a medium, so that a stub with the right name cannot go
        // in place of the terms. tools/quality/licence_tags.py keeps this line in step with the text.
        public const string TermsFileSha256 = "f9d2f1556e84698bb55998ecaf16811f1ff3c6622fec6ebd3b5d90ad5538ac58";
        public const string PkEslFileName = "pk.esl";
        public const string KekEslFileName = "kek.esl";
        public const string DbEslFileName = "db.esl";
        public const string DbxEslFileName = "dbx.esl";
        public const string MetadataFileName = "bc250-stage.json";
        public const string CoreUnlockMarkFileName = "core-unlock.mark";
        public const string StageLogFileName = "bc250-stage.log";
        public const string TpmStateAFileName = "state-a.bin";
        public const string TpmStateBFileName = "state-b.bin";
        public const string BootEntryDescription = "BC-250 EFI Stage";
        public const long StageLogMaxBytes = 256L * 1024L;

        public const string EfiGlobalVariableGuid = "{8BE4DF61-93CA-11D2-AA0D-00E098032B8C}";
        public const string EfiImageSecurityDatabaseGuid = "{D719B2CB-3D3A-4596-A3BC-DAD00E67656F}";
        public static readonly Guid GptEspPartitionTypeGuid = new Guid("C12A7328-F81F-11D2-BA4B-00A0C93EC93B");
        public const byte MbrFat32LbaType = 0x0C;
        public const byte MbrFat32ChsType = 0x0B;
        public const byte MbrEspType = 0xEF;

        // Matches driver/tpm/tpmserv_ioctl.h and driver/tpm/handoff.h.
        public const string TpmServUserPath = @"\\.\Bc250TpmServicer";
        // CTL_CODE(0x8BC2, 0x803, METHOD_BUFFERED=0, FILE_READ_ACCESS=1) = (0x8BC2<<16)|(1<<14)|(0x803<<2)|0
        public const uint IoctlTpmServGetStatus = 0x8BC2600Cu;
        public const uint TpmServStatusVersion = 3u;
        public const int TpmServStatusBytes = 64;
        public const uint TpmHandoffHeaderBytes = 80u;
        public const uint TpmHandoffMaxBytes = 1024u * 1024u;
    }

    public static class EfiStage
    {
        static readonly Regex GuidRegex = new Regex(@"\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}");
        // The identifier line of a bcdedit object: a label in the language of Windows, white space, and one identifier
        // in braces ({bootmgr}, {fwbootmgr} or a GUID) at the end of the line.
        static readonly Regex BcdIdentifierLineRegex = new Regex(@"^\S.*?\s(?<id>\{[^{}\s]+\})\s*\z", RegexOptions.CultureInvariant);
        static readonly Regex BcdBracedTokenRegex = new Regex(@"\{[^{}]*\}", RegexOptions.CultureInvariant);
        // Format characters (Unicode Cf), for example the direction marks that a label in a right-to-left language can
        // bring next to the identifier. They print nothing and are never part of an identifier, name or value.
        static readonly Regex FormatCharRegex = new Regex(@"\p{Cf}", RegexOptions.CultureInvariant);
        // An element line: the element name, which bcdedit does not translate, white space and the value. bcdedit pads
        // the name to 24 characters, so the separator can be one space.
        static readonly Regex BcdElementLineRegex = new Regex(@"^(?<k>[A-Za-z][A-Za-z0-9_:]*)\s+(?<v>\S.*)\z", RegexOptions.CultureInvariant);
        static readonly Regex CksPolicyNameRegex = new Regex(@"^\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}\.cip\z");

        public static bool IsValidCksPolicyFileName(string fileName)
        {
            return !string.IsNullOrEmpty(fileName) && CksPolicyNameRegex.IsMatch(fileName);
        }

        // The additional terms of the loader and of the TPM module. Whoever gets a copy of the loader must also
        // get that file, so every tool that reads a kit of the loader reads the terms with it. The file sits in
        // the root of the repository and of the driver package, and the kit of a package is under
        // files\payload\efi of it. Every kit holds its own copy of the terms.
        // Whether a file holds the terms themselves. A file with the right name says nothing: a title
        // alone, a part of the text or a file of another version would leave the reader of a medium
        // without the terms that the loader needs. The bytes are compared with the hash of the text,
        // with the line endings of a checkout taken out of the question.
        public static bool TermsFileIsTheTerms(string path)
        {
            string ignored;
            return TermsFileIsTheTerms(path, out ignored);
        }

        // The same read answers two questions: whether the file holds the terms, and what the bytes of
        // that file are. The copy that follows takes its expected digest from this read, so a change of
        // the file between the check and the copy cannot reach a medium.
        public static bool TermsFileIsTheTerms(string path, out string sha256)
        {
            sha256 = null;
            if (string.IsNullOrEmpty(path) || !File.Exists(path)) return false;
            byte[] raw;
            try { raw = File.ReadAllBytes(path); }
            catch (IOException) { return false; }
            catch (UnauthorizedAccessException) { return false; }
            var body = new List<byte>(raw.Length);
            for (int i = 0; i < raw.Length; i++)
            {
                if (raw[i] == 0x0D && i + 1 < raw.Length && raw[i + 1] == 0x0A) continue;
                body.Add(raw[i]);
            }
            using (var sha = SHA256.Create())
            {
                byte[] digest = sha.ComputeHash(body.ToArray());
                var said = new StringBuilder(digest.Length * 2);
                for (int i = 0; i < digest.Length; i++) said.Append(digest[i].ToString("x2", CultureInfo.InvariantCulture));
                if (!string.Equals(said.ToString(), EfiStageConstants.TermsFileSha256, StringComparison.OrdinalIgnoreCase))
                {
                    return false;
                }
            }
            using (var sha = SHA256.Create())
            {
                byte[] digest = sha.ComputeHash(raw);
                var said = new StringBuilder(digest.Length * 2);
                for (int i = 0; i < digest.Length; i++) said.Append(digest[i].ToString("x2", CultureInfo.InvariantCulture));
                sha256 = said.ToString();
            }
            return true;
        }

        // The terms are a file of the kit, which package-efi-kit.ps1 puts there and the manifest of the
        // kit holds with its hash. A program of this project takes them from the kit and from no other
        // place: a copy that somebody left in a directory above the kit says nothing about the loader
        // that this kit holds, and a reader of a medium gets the file that travelled with the loader.
        public static string TermsFileInKit(string kitDir)
        {
            if (string.IsNullOrEmpty(kitDir)) return null;
            try
            {
                string candidate = Path.GetFullPath(Path.Combine(kitDir, EfiStageConstants.TermsFileName));
                if (File.Exists(candidate)) return candidate;
            }
            catch (ArgumentException) { }
            catch (NotSupportedException) { }
            catch (PathTooLongException) { }
            return null;
        }

        public static string Sha256File(string path)
        {
            using (var sha = SHA256.Create())
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                return BitConverter.ToString(sha.ComputeHash(fs)).Replace("-", "").ToUpperInvariant();
            }
        }

        public static string Sha256Bytes(byte[] bytes)
        {
            if (bytes == null) return null;
            using (var sha = SHA256.Create())
            {
                return BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-", "").ToUpperInvariant();
            }
        }

        // ---- Media & ESP detection -----------------------------------------------------------------------------------

        public static bool IsEligibleEspCandidate(EspCandidate c)
        {
            if (c == null || string.IsNullOrEmpty(c.VolumeRoot) || c.Identity == null || !c.Identity.IsValid)
                return false;
            if (!string.Equals(c.FileSystem, "FAT32", StringComparison.OrdinalIgnoreCase))
                return false;
            if (c.Identity.Kind == EfiVolumeKind.Gpt)
                return c.PartitionTypeGuid == EfiStageConstants.GptEspPartitionTypeGuid;
            if (c.Identity.Kind == EfiVolumeKind.Mbr)
                return c.MbrPartitionType == EfiStageConstants.MbrFat32LbaType ||
                       c.MbrPartitionType == EfiStageConstants.MbrFat32ChsType ||
                       c.MbrPartitionType == EfiStageConstants.MbrEspType;
            return false;
        }

        public static string ClassifyMediaRoute(EspCandidate c)
        {
            if (c == null || c.Identity == null) return "unknown";
            if (c.Identity.Kind == EfiVolumeKind.Mbr) return "mbr-usb";
            if (c.Identity.Kind == EfiVolumeKind.Gpt)
            {
                if (string.Equals(c.BusType, "USB", StringComparison.OrdinalIgnoreCase)) return "gpt-usb";
                return "gpt-nvme";
            }
            return "unknown";
        }

        // Resolves the target ESP (docs/design/efi-stage-management.md, "Media detection and the ESP").
        // When the stage witness reports a volume identity, that exact volume wins (solves BD-393 where Windows mounts
        // the NVMe ESP even after booting from the MBR USB stick). Without a witness, selects the unique eligible
        // system FAT32 partition; refuses when none exist or when multiple system ESPs are ambiguous.
        public static EspResolution SelectTargetEsp(IList<EspCandidate> candidates, EfiVolumeIdentity witnessVolume)
        {
            return SelectTargetEsp(candidates, witnessVolume, -1);
        }

        public static EspResolution SelectTargetEsp(IList<EspCandidate> candidates, EfiVolumeIdentity witnessVolume, int requestedDiskNumber)
        {
            var r = new EspResolution { MediaRoute = "unknown" };
            var eligible = new List<EspCandidate>();
            if (candidates != null)
            {
                for (int i = 0; i < candidates.Count; i++)
                    if (IsEligibleEspCandidate(candidates[i])) eligible.Add(candidates[i]);
            }
            // Sort eligible candidates so the booted OS/system disk appears first, followed by disk number order.
            eligible.Sort((a, b) =>
            {
                int cmp = (b.IsOsBootDisk ? 1 : 0).CompareTo(a.IsOsBootDisk ? 1 : 0);
                if (cmp != 0) return cmp;
                cmp = (b.IsSystem ? 1 : 0).CompareTo(a.IsSystem ? 1 : 0);
                if (cmp != 0) return cmp;
                cmp = (b.HasWindowsBootManager ? 1 : 0).CompareTo(a.HasWindowsBootManager ? 1 : 0);
                if (cmp != 0) return cmp;
                return a.DiskNumber.CompareTo(b.DiskNumber);
            });
            r.Candidates.AddRange(eligible);

            if (eligible.Count == 0)
            {
                r.Reason = "no eligible FAT32 EFI System Partition or MBR boot partition found";
                return r;
            }
            if (requestedDiskNumber >= 0)
            {
                var diskMatches = new List<EspCandidate>();
                for (int i = 0; i < eligible.Count; i++)
                    if (eligible[i].DiskNumber == requestedDiskNumber) diskMatches.Add(eligible[i]);
                if (diskMatches.Count == 1)
                {
                    r.Ok = true;
                    r.Selected = diskMatches[0];
                    r.MediaRoute = ClassifyMediaRoute(diskMatches[0]);
                    r.SelectedByUser = true;
                    r.Reason = "selected user-chosen disk " + requestedDiskNumber.ToString(CultureInfo.InvariantCulture) + " (" + r.MediaRoute + ", " + diskMatches[0].Identity.Format() + ")";
                    return r;
                }
                if (diskMatches.Count > 1)
                {
                    var withBm = new List<EspCandidate>();
                    for (int i = 0; i < diskMatches.Count; i++)
                        if (diskMatches[i].HasWindowsBootManager) withBm.Add(diskMatches[i]);
                    if (withBm.Count == 1)
                    {
                        r.Ok = true;
                        r.Selected = withBm[0];
                        r.MediaRoute = ClassifyMediaRoute(withBm[0]);
                        r.SelectedByUser = true;
                        r.Reason = "selected user-chosen disk " + requestedDiskNumber.ToString(CultureInfo.InvariantCulture) + " with Windows Boot Manager (" + r.MediaRoute + ")";
                        return r;
                    }
                    r.Ambiguous = true;
                    r.Reason = "multiple eligible EFI partitions found on disk " + requestedDiskNumber.ToString(CultureInfo.InvariantCulture);
                    return r;
                }
                r.Reason = "no eligible FAT32 EFI partition found on disk " + requestedDiskNumber.ToString(CultureInfo.InvariantCulture);
                return r;
            }
            if (witnessVolume != null && witnessVolume.IsValid)
            {
                var matched = new List<EspCandidate>();
                for (int i = 0; i < eligible.Count; i++)
                    if (witnessVolume.Equals(eligible[i].Identity)) matched.Add(eligible[i]);
                if (matched.Count == 1)
                {
                    r.Ok = true;
                    r.Selected = matched[0];
                    r.MediaRoute = ClassifyMediaRoute(matched[0]);
                    r.MatchedByWitness = true;
                    r.Reason = "matched stage witness volume " + witnessVolume.Format();
                    return r;
                }
                if (matched.Count > 1)
                {
                    r.Ambiguous = true;
                    r.Reason = "multiple volumes matched witness identity " + witnessVolume.Format();
                    return r;
                }
                r.Reason = "no eligible volume matched stage witness identity " + witnessVolume.Format();
                return r;
            }
            // No stage witness yet: look at IsSystem candidates first (on the lab USB stick Get-Disk reports
            // IsSystem=true and IsBoot=false).
            var systemMatches = new List<EspCandidate>();
            for (int i = 0; i < eligible.Count; i++)
                if (eligible[i].IsSystem) systemMatches.Add(eligible[i]);
            if (systemMatches.Count == 1)
            {
                r.Ok = true;
                r.Selected = systemMatches[0];
                r.MediaRoute = ClassifyMediaRoute(systemMatches[0]);
                r.Reason = "selected unique system partition (" + r.MediaRoute + ", " + systemMatches[0].Identity.Format() + ")";
                return r;
            }
            if (systemMatches.Count > 1)
            {
                // Prefer the disk hosting the booted Windows installation when multiple disks have system ESPs.
                var bootDiskMatches = new List<EspCandidate>();
                for (int i = 0; i < systemMatches.Count; i++)
                    if (systemMatches[i].IsOsBootDisk) bootDiskMatches.Add(systemMatches[i]);
                if (bootDiskMatches.Count == 1)
                {
                    r.Ok = true;
                    r.Selected = bootDiskMatches[0];
                    r.MediaRoute = ClassifyMediaRoute(bootDiskMatches[0]);
                    r.Reason = "selected booted OS disk system partition (" + r.MediaRoute + ", " + bootDiskMatches[0].Identity.Format() + ")";
                    return r;
                }
                // Narrow by Windows Boot Manager presence only if unique.
                var withBootMgr = new List<EspCandidate>();
                for (int i = 0; i < systemMatches.Count; i++)
                    if (systemMatches[i].HasWindowsBootManager) withBootMgr.Add(systemMatches[i]);
                if (withBootMgr.Count == 1)
                {
                    r.Ok = true;
                    r.Selected = withBootMgr[0];
                    r.MediaRoute = ClassifyMediaRoute(withBootMgr[0]);
                    r.Reason = "selected unique system partition with Windows Boot Manager (" + r.MediaRoute + ")";
                    return r;
                }
                r.Ambiguous = true;
                r.Reason = "multiple system EFI partitions found without a stage witness; refusing to guess";
                return r;
            }
            var osBootMatches = new List<EspCandidate>();
            for (int i = 0; i < eligible.Count; i++)
                if (eligible[i].IsOsBootDisk) osBootMatches.Add(eligible[i]);
            if (osBootMatches.Count == 1)
            {
                r.Ok = true;
                r.Selected = osBootMatches[0];
                r.MediaRoute = ClassifyMediaRoute(osBootMatches[0]);
                r.Reason = "selected booted OS disk partition (" + r.MediaRoute + ", " + osBootMatches[0].Identity.Format() + ")";
                return r;
            }
            if (eligible.Count == 1)
            {
                r.Ok = true;
                r.Selected = eligible[0];
                r.MediaRoute = ClassifyMediaRoute(eligible[0]);
                r.Reason = "selected single eligible partition (" + r.MediaRoute + ", " + eligible[0].Identity.Format() + ")";
                return r;
            }
            r.Ambiguous = true;
            r.Reason = "multiple eligible partitions and none marked as system; refusing to guess";
            return r;
        }

        // ---- TPM Witness Reader --------------------------------------------------------------------------------------

        public static TpmWitnessReading ParseTpmServicerStatus(byte[] buffer)
        {
            if (buffer == null || buffer.Length < EfiStageConstants.TpmServStatusBytes)
                return new TpmWitnessReading { Available = false, Error = "tpmserv_status buffer too short" };
            uint version = BitConverter.ToUInt32(buffer, 0);
            uint attached = BitConverter.ToUInt32(buffer, 4);
            uint handoff = BitConverter.ToUInt32(buffer, 56);
            uint handoffBytes = BitConverter.ToUInt32(buffer, 60);
            if (version != EfiStageConstants.TpmServStatusVersion)
                return new TpmWitnessReading
                {
                    Available = false,
                    Version = version,
                    Error = "unexpected tpmserv_status version " + version.ToString(CultureInfo.InvariantCulture)
                };
            return new TpmWitnessReading
            {
                Available = true,
                Version = version,
                Attached = attached != 0u,
                Handoff = (TpmHandoffState)handoff,
                HandoffBytes = handoffBytes
            };
        }

        public static TpmWitnessReading ReadTpmWitness(ITpmWitnessProvider provider)
        {
            if (provider == null) provider = new NativeTpmWitnessProvider();
            return provider.Read();
        }

        // ---- Firmware & Secure Boot Inspection -----------------------------------------------------------------------

        public static bool BytesContainPattern(byte[] haystack, byte[] needle)
        {
            if (haystack == null || needle == null || needle.Length == 0 || haystack.Length < needle.Length)
                return false;
            int limit = haystack.Length - needle.Length;
            for (int i = 0; i <= limit; i++)
            {
                bool match = true;
                for (int j = 0; j < needle.Length; j++)
                {
                    if (haystack[i + j] != needle[j]) { match = false; break; }
                }
                if (match) return true;
            }
            return false;
        }

        public static FirmwareSecureBootReading InspectFirmware(
            IFirmwareVariableProvider provider,
            string expectedProjectPkSha256,
            byte[] projectKekCertDer,
            byte[] microsoftKekCertDer,
            byte[] stageSignerCertDer)
        {
            var r = new FirmwareSecureBootReading { Kind = FirmwareSecureBootKind.Unknown };
            if (provider == null)
            {
                r.Detail = "no firmware variable provider";
                return r;
            }
            var setup = provider.Read("SetupMode", EfiStageConstants.EfiGlobalVariableGuid);
            if (setup == null)
            {
                r.Detail = "SetupMode read returned null";
                return r;
            }
            if (setup.Bytes == null)
            {
                r.Win32Error = setup.Win32Error;
                if (setup.Win32Error == 1)
                {
                    r.Kind = FirmwareSecureBootKind.LegacyBios;
                    r.SecureBootOn = false;
                    r.Detail = "legacy BIOS (no UEFI variables, Win32 error 1)";
                    return r;
                }
                if (setup.Win32Error == 203)
                {
                    // Stock BC-250 firmware (P3/P5) does not define SetupMode or SecureBoot.
                    r.Kind = FirmwareSecureBootKind.StockNoSecureBoot;
                    r.SecureBootOn = false;
                    r.SetupModeOn = null;
                    r.Detail = "stock firmware without Secure Boot (SetupMode absent, Win32 error 203)";
                    return r;
                }
                r.Detail = "SetupMode read failed (Win32 error " + setup.Win32Error.ToString(CultureInfo.InvariantCulture) + ")";
                return r;
            }
            if (setup.Bytes.Length != 1)
            {
                r.Detail = "unexpected SetupMode length " + setup.Bytes.Length.ToString(CultureInfo.InvariantCulture);
                return r;
            }
            bool setupMode = setup.Bytes[0] == 1;
            r.SetupModeOn = setupMode;

            var sb = provider.Read("SecureBoot", EfiStageConstants.EfiGlobalVariableGuid);
            if (sb != null && sb.Bytes != null && sb.Bytes.Length == 1)
                r.SecureBootOn = (sb.Bytes[0] == 1);
            else if (setupMode)
                r.SecureBootOn = false;

            var pk = provider.Read("PK", EfiStageConstants.EfiGlobalVariableGuid);
            r.PkPresent = (pk != null && pk.Bytes != null && pk.Bytes.Length > 0);
            if (r.PkPresent) r.PkSha256 = Sha256Bytes(pk.Bytes);

            var kek = provider.Read("KEK", EfiStageConstants.EfiGlobalVariableGuid);
            if (kek != null && kek.Bytes != null && kek.Bytes.Length > 0)
            {
                if (projectKekCertDer != null && projectKekCertDer.Length > 0)
                    r.KekHasProjectKey = BytesContainPattern(kek.Bytes, projectKekCertDer);
                if (microsoftKekCertDer != null && microsoftKekCertDer.Length > 0)
                    r.KekHasMicrosoftKey = BytesContainPattern(kek.Bytes, microsoftKekCertDer);
            }

            var db = provider.Read("db", EfiStageConstants.EfiImageSecurityDatabaseGuid);
            if (db != null && db.Bytes != null && db.Bytes.Length > 0 && stageSignerCertDer != null && stageSignerCertDer.Length > 0)
                r.DbTrustsStageCert = BytesContainPattern(db.Bytes, stageSignerCertDer);

            if (setupMode || !r.PkPresent)
            {
                r.Kind = FirmwareSecureBootKind.P6SetupMode;
                r.Detail = "P6 firmware in Setup Mode (no PK enrolled; SecureBoot=" + (r.SecureBootOn == true ? "1" : "0") + ")";
                return r;
            }
            if (!string.IsNullOrEmpty(expectedProjectPkSha256) &&
                string.Equals(r.PkSha256, expectedProjectPkSha256, StringComparison.OrdinalIgnoreCase))
            {
                r.Kind = FirmwareSecureBootKind.P6UserModeProjectPk;
                r.Detail = "P6 firmware in User Mode with project PK (SecureBoot=" + (r.SecureBootOn == true ? "1" : "0") +
                           ", db trusts stage=" + (r.DbTrustsStageCert ? "yes" : "no") + ")";
                return r;
            }
            r.Kind = FirmwareSecureBootKind.P6UserModeOtherPk;
            r.Detail = "P6 firmware in User Mode with non-project PK (SecureBoot=" + (r.SecureBootOn == true ? "1" : "0") + ")";
            return r;
        }

        // ---- BitLocker Suspension Policy (docs/design/efi-stage-management.md, "BitLocker") --------------------------

        public static EfiBitLockerDecision PlanBitLocker(string bitLockerState, string requestedMode, EfiBitLockerChangeKind changeKind)
        {
            var d = new EfiBitLockerDecision();
            if (changeKind == EfiBitLockerChangeKind.Layer1NoBootEntry)
            {
                d.Action = "none";
                d.Reason = "Layer 1 file copy without an active boot entry does not alter the measured boot path";
                return d;
            }
            if (string.Equals(bitLockerState, "off", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(bitLockerState, "suspended", StringComparison.OrdinalIgnoreCase))
            {
                d.Action = "none";
                d.Reason = "BitLocker protection is " + bitLockerState;
                return d;
            }
            if (string.Equals(requestedMode, "HaveKey", StringComparison.OrdinalIgnoreCase))
            {
                d.Action = "have-key";
                d.Reason = "BitLocker kept active because HaveKey was requested";
                return d;
            }
            if (string.Equals(bitLockerState, "on", StringComparison.OrdinalIgnoreCase))
            {
                d.SuspendRequired = true;
                d.Action = "suspend";
                d.RebootCount = 1;
                string why = changeKind == EfiBitLockerChangeKind.KeyEnrollmentPcr7 ? "Secure Boot key enrollment changes PCR 7"
                    : changeKind == EfiBitLockerChangeKind.StageUpdatePcr0 ? "stage binary update changes PCR 0"
                    : "first start through the stage changes the measured boot path";
                d.Reason = "BitLocker is on and must be suspended for 1 restart because " + why;
                return d;
            }
            d.Action = "unknown";
            d.Reason = "BitLocker state is unknown; keep the recovery key available before restarting";
            return d;
        }

        // ---- Layer 1: ESP Stage Files (ALWAYS preserves \EFI\BC250\tpm) ----------------------------------------------

        public static string CombineEspPath(string espRoot, string relativePath)
        {
            if (string.IsNullOrEmpty(espRoot)) throw new ArgumentException("espRoot is required");
            return Path.Combine(espRoot.TrimEnd('\\') + "\\", relativePath.TrimStart('\\'));
        }

        public static EfiStageFileState InspectEspFiles(string espRoot)
        {
            var st = new EfiStageFileState
            {
                EspRoot = espRoot,
                StageDir = CombineEspPath(espRoot, EfiStageConstants.StageRelDir),
                RecordedOptions = new EfiStageOptions()
            };
            string stagePath = Path.Combine(st.StageDir, EfiStageConstants.StageFileName);
            string pkPath = Path.Combine(st.StageDir, EfiStageConstants.PkEslFileName);
            string kekPath = Path.Combine(st.StageDir, EfiStageConstants.KekEslFileName);
            string dbPath = Path.Combine(st.StageDir, EfiStageConstants.DbEslFileName);
            string dbxPath = Path.Combine(st.StageDir, EfiStageConstants.DbxEslFileName);
            string cfgPath = Path.Combine(st.StageDir, EfiStageConstants.StageCfgFileName);
            string metaPath = Path.Combine(st.StageDir, EfiStageConstants.MetadataFileName);
            string markPath = Path.Combine(st.StageDir, EfiStageConstants.CoreUnlockMarkFileName);
            string logPath = Path.Combine(st.StageDir, EfiStageConstants.StageLogFileName);
            string tpmDir = CombineEspPath(espRoot, EfiStageConstants.TpmRelDir);
            string bootX64Path = CombineEspPath(espRoot, EfiStageConstants.UsbDefaultBootEfiPath);
            string bootBackupPath = Path.Combine(st.StageDir, EfiStageConstants.BootX64BackupFileName);

            if (File.Exists(stagePath))
            {
                st.StagePresent = true;
                st.StageSha256 = Sha256File(stagePath);
            }
            if (File.Exists(pkPath))
            {
                st.PkEslPresent = true;
                st.PkEslSha256 = Sha256File(pkPath);
            }
            if (File.Exists(kekPath))
            {
                st.KekEslPresent = true;
                st.KekEslSha256 = Sha256File(kekPath);
            }
            if (File.Exists(dbPath))
            {
                st.DbEslPresent = true;
                st.DbEslSha256 = Sha256File(dbPath);
            }
            if (File.Exists(dbxPath))
            {
                st.DbxEslPresent = true;
                st.DbxEslSha256 = Sha256File(dbxPath);
            }
            st.StageCfgPresent = File.Exists(cfgPath);
            st.MbrBootX64BackupPresent = File.Exists(bootBackupPath);
            if (st.StagePresent && File.Exists(bootX64Path))
            {
                st.MbrBootX64Staged = string.Equals(Sha256File(bootX64Path), st.StageSha256, StringComparison.OrdinalIgnoreCase);
            }
            st.CoreUnlockMarkPresent = File.Exists(markPath);
            if (File.Exists(logPath))
            {
                st.StageLogPresent = true;
                st.StageLogBytes = new FileInfo(logPath).Length;
            }
            st.TpmDirPresent = Directory.Exists(tpmDir);
            if (st.TpmDirPresent)
            {
                st.TpmStateAPresent = File.Exists(Path.Combine(tpmDir, EfiStageConstants.TpmStateAFileName));
                st.TpmStateBPresent = File.Exists(Path.Combine(tpmDir, EfiStageConstants.TpmStateBFileName));
            }
            if (File.Exists(metaPath))
            {
                st.MetadataPresent = true;
                ParseMetadataText(File.ReadAllText(metaPath, Encoding.UTF8), st);
                if (st.StagePresent && !string.IsNullOrEmpty(st.RecordedStageSha256) &&
                    !string.Equals(st.StageSha256, st.RecordedStageSha256, StringComparison.OrdinalIgnoreCase))
                {
                    st.HashMismatch = true;
                }
            }
            return st;
        }

        static string JsonEscape(string s)
        {
            if (s == null) return "";
            return s.Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\r", "").Replace("\n", "");
        }

        static string ReadJsonStringField(string json, string field)
        {
            var m = Regex.Match(json ?? "", "\"" + Regex.Escape(field) + "\"\\s*:\\s*\"(?<v>(?:\\\\.|[^\"\\\\])*)\"");
            if (!m.Success) return null;
            return m.Groups["v"].Value.Replace("\\\"", "\"").Replace("\\\\", "\\");
        }

        static void ParseMetadataText(string json, EfiStageFileState st)
        {
            st.InstalledVersion = ReadJsonStringField(json, "version");
            st.RecordedStageSha256 = ReadJsonStringField(json, "stage_sha256");
            st.RecordedMediaRoute = ReadJsonStringField(json, "media_route");
            st.RecordedCksPolicyFileName = ReadJsonStringField(json, "cks_policy");
            string loadOpts = ReadJsonStringField(json, "load_options");
            if (loadOpts != null) st.RecordedOptions = EfiStageOptions.ParseLoadOptions(loadOpts);
        }

        public static string BuildMetadataJson(string version, string stageSha256, string dbSha256, string dbxSha256, string mediaRoute, EfiStageOptions options)
        {
            return BuildMetadataJson(version, stageSha256, dbSha256, dbxSha256, mediaRoute, options, null);
        }

        public static string BuildMetadataJson(string version, string stageSha256, string dbSha256, string dbxSha256, string mediaRoute, EfiStageOptions options, string cksPolicyFileName)
        {
            string opts = options != null ? options.ToLoadOptions() : "";
            string cks = IsValidCksPolicyFileName(cksPolicyFileName) ? cksPolicyFileName : "";
            var sb = new StringBuilder();
            sb.AppendLine("{");
            sb.AppendLine("  \"schema\": 1,");
            sb.AppendLine("  \"version\": \"" + JsonEscape(version ?? "unknown") + "\",");
            sb.AppendLine("  \"stage_sha256\": \"" + JsonEscape(stageSha256 ?? "") + "\",");
            sb.AppendLine("  \"db_sha256\": \"" + JsonEscape(dbSha256 ?? "") + "\",");
            sb.AppendLine("  \"dbx_sha256\": \"" + JsonEscape(dbxSha256 ?? "") + "\",");
            sb.AppendLine("  \"media_route\": \"" + JsonEscape(mediaRoute ?? "unknown") + "\",");
            sb.AppendLine("  \"load_options\": \"" + JsonEscape(opts) + "\",");
            sb.AppendLine("  \"cks_policy\": \"" + JsonEscape(cks) + "\",");
            sb.AppendLine("  \"updated_utc\": \"" + DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture) + "\"");
            sb.AppendLine("}");
            return sb.ToString();
        }

        static void CopyFileVerifiedAtomic(string sourcePath, string destPath, string expectedSha256)
        {
            string dir = Path.GetDirectoryName(destPath);
            if (!Directory.Exists(dir)) Directory.CreateDirectory(dir);
            string tmp = destPath + ".tmp-" + Guid.NewGuid().ToString("N");
            try
            {
                File.Copy(sourcePath, tmp, true);
                string actual = Sha256File(tmp);
                if (!string.IsNullOrEmpty(expectedSha256) &&
                    !string.Equals(actual, expectedSha256, StringComparison.OrdinalIgnoreCase))
                {
                    throw new InvalidOperationException("SHA-256 mismatch staging " + Path.GetFileName(destPath) +
                        ": expected " + expectedSha256 + ", got " + actual);
                }
                if (File.Exists(destPath)) File.Replace(tmp, destPath, null);
                else File.Move(tmp, destPath);
            }
            catch
            {
                try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
                throw;
            }
        }

        // Layer 1: Stages, updates, or repairs bc250-stage.efi, db.esl, dbx.esl, and bc250-stage.json on the ESP.
        // Preserves \EFI\BC250\tpm\ unconditionally and rolls back previous stage files if verification fails.
        // isUpdateWithActiveBootEntry: a boot entry can start the stage that this call replaces (or the reading of the
        // entries could not tell). Then BitLocker is suspended first (PCR 0), and with Secure Boot on the new stage
        // must pass the signature check of firmware and sigVerifier before anything changes, so that a refusal keeps
        // the stage that starts now. secureBootKeysFollow: the Secure Boot keys of the same run are written after this
        // call (Layer 3), so the new stage must be signed here and Layer 2 checks its db trust after the keys.
        public static EfiActionResult ApplyLayer1Files(
            string espRoot,
            EfiStagePayload payload,
            EfiStageOptions options,
            string mediaRoute,
            bool dryRun,
            bool isUpdateWithActiveBootEntry,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            FirmwareSecureBootReading firmware,
            IStageSignatureVerifier sigVerifier,
            bool secureBootKeysFollow)
        {
            var res = new EfiActionResult { Action = "layer1-apply", DryRun = dryRun };
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            if (payload == null || string.IsNullOrEmpty(payload.StageFilePath) || !File.Exists(payload.StageFilePath))
            {
                res.Refusal = "stage binary bc250-stage.efi is missing from the package payload";
                return res;
            }
            // Whoever gets a copy of the loader gets its additional terms, so the terms go on the medium
            // with it. A kit without them, or with a file that is not the text, is not staged. The question
            // stands here, with the other inputs of this call, before the first change of this system: a
            // suspension of BitLocker or a written file must not happen for a call that ends in a refusal.
            string termsSha;
            if (!TermsFileIsTheTerms(payload.TermsFilePath, out termsSha))
            {
                res.Refusal = string.IsNullOrEmpty(payload.TermsFilePath)
                    ? EfiStageConstants.TermsFileName + " is not in the EFI kit; the loader is " +
                      "staged only together with its additional terms"
                    : EfiStageConstants.TermsFileName + " does not hold the additional terms of the loader (" +
                      payload.TermsFilePath + ")";
                return res;
            }
            bool hasPk = !string.IsNullOrEmpty(payload.PkEslPath) && File.Exists(payload.PkEslPath);
            bool hasKek = !string.IsNullOrEmpty(payload.KekEslPath) && File.Exists(payload.KekEslPath);
            bool hasDb = !string.IsNullOrEmpty(payload.DbEslPath) && File.Exists(payload.DbEslPath);
            bool hasDbx = !string.IsNullOrEmpty(payload.DbxEslPath) && File.Exists(payload.DbxEslPath);
            if (options == null) options = new EfiStageOptions();
            string optErr = options.Validate(hasDb, hasDbx);
            if (optErr != null)
            {
                res.Refusal = "invalid EFI stage configuration: " + optErr;
                return res;
            }

            string sourceStageSha = Sha256File(payload.StageFilePath);
            if (!string.IsNullOrEmpty(payload.StageSha256) &&
                !string.Equals(sourceStageSha, payload.StageSha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source bc250-stage.efi SHA-256 does not match manifest";
                return res;
            }
            string sourcePkSha = hasPk ? Sha256File(payload.PkEslPath) : null;
            if (hasPk && !string.IsNullOrEmpty(payload.PkEslSha256) &&
                !string.Equals(sourcePkSha, payload.PkEslSha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source pk.esl SHA-256 does not match manifest";
                return res;
            }
            string sourceKekSha = hasKek ? Sha256File(payload.KekEslPath) : null;
            if (hasKek && !string.IsNullOrEmpty(payload.KekEslSha256) &&
                !string.Equals(sourceKekSha, payload.KekEslSha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source kek.esl SHA-256 does not match manifest";
                return res;
            }
            string sourceDbSha = hasDb ? Sha256File(payload.DbEslPath) : null;
            if (hasDb && !string.IsNullOrEmpty(payload.DbEslSha256) &&
                !string.Equals(sourceDbSha, payload.DbEslSha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source db.esl SHA-256 does not match manifest";
                return res;
            }
            string sourceDbxSha = hasDbx ? Sha256File(payload.DbxEslPath) : null;
            if (hasDbx && !string.IsNullOrEmpty(payload.DbxEslSha256) &&
                !string.Equals(sourceDbxSha, payload.DbxEslSha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source dbx.esl SHA-256 does not match manifest";
                return res;
            }

            if (isUpdateWithActiveBootEntry)
            {
                string untrusted = RefuseUntrustedStage(firmware, sigVerifier, payload.StageFilePath, !secureBootKeysFollow);
                if (untrusted != null)
                {
                    res.Refusal = untrusted + "; the stage that a boot entry starts is kept";
                    return res;
                }
                // The copy below checks its bytes against this hash, so the file that the check read is the file
                // that is staged.
                if (!string.Equals(Sha256File(payload.StageFilePath), sourceStageSha, StringComparison.OrdinalIgnoreCase))
                {
                    res.Refusal = "source bc250-stage.efi changed during its signature check";
                    return res;
                }
            }

            // If replacing an active stage binary, PCR 0 changes on the next boot -> suspend BitLocker first.
            if (isUpdateWithActiveBootEntry && bitLocker != null)
            {
                string blState, blErr;
                if (!ReadBitLockerState(bitLocker, out blState, out blErr))
                {
                    res.Refusal = blErr;
                    return res;
                }
                var bl = PlanBitLocker(blState, bitLockerRequestedMode, EfiBitLockerChangeKind.StageUpdatePcr0);
                if (bl.SuspendRequired)
                {
                    res.Steps.Add("suspend BitLocker for 1 restart before updating bc250-stage.efi (PCR 0)");
                    if (!dryRun)
                    {
                        if (!SuspendBitLocker(bitLocker, bl.RebootCount, out blErr))
                        {
                            res.Refusal = "failed to suspend BitLocker before stage update: " + blErr;
                            return res;
                        }
                    }
                }
            }

            string stageDir = CombineEspPath(espRoot, EfiStageConstants.StageRelDir);
            string destStage = Path.Combine(stageDir, EfiStageConstants.StageFileName);
            string destPk = Path.Combine(stageDir, EfiStageConstants.PkEslFileName);
            string destKek = Path.Combine(stageDir, EfiStageConstants.KekEslFileName);
            string destDb = Path.Combine(stageDir, EfiStageConstants.DbEslFileName);
            string destDbx = Path.Combine(stageDir, EfiStageConstants.DbxEslFileName);
            string destCfg = Path.Combine(stageDir, EfiStageConstants.StageCfgFileName);
            string destMeta = Path.Combine(stageDir, EfiStageConstants.MetadataFileName);
            string destTerms = Path.Combine(stageDir, EfiStageConstants.TermsFileName);

            res.Steps.Add("stage " + destStage + " (SHA256 " + sourceStageSha.Substring(0, 12) + ")");
            if (hasPk) res.Steps.Add("stage " + destPk);
            if (hasKek) res.Steps.Add("stage " + destKek);
            if (hasDb) res.Steps.Add("stage " + destDb);
            if (hasDbx) res.Steps.Add("stage " + destDbx);
            res.Steps.Add("write " + destCfg);
            res.Steps.Add("write " + destMeta + " (preserve \\EFI\\BC250\\tpm)");
            res.Steps.Add("write " + destTerms + " (the additional terms of the loader)");

            if (dryRun)
            {
                res.Ok = true;
                return res;
            }

            // Capture backups of previous files for atomic rollback if any copy fails.
            var backups = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
            var createdFiles = new List<string>();
            string[] managedPaths = { destStage, destPk, destKek, destDb, destDbx, destCfg, destMeta, destTerms };
            foreach (var p in managedPaths)
            {
                if (File.Exists(p)) backups[p] = File.ReadAllBytes(p);
            }

            try
            {
                if (!Directory.Exists(stageDir)) Directory.CreateDirectory(stageDir);
                if (!File.Exists(destStage)) createdFiles.Add(destStage);
                CopyFileVerifiedAtomic(payload.StageFilePath, destStage, sourceStageSha);
                if (hasPk)
                {
                    if (!File.Exists(destPk)) createdFiles.Add(destPk);
                    CopyFileVerifiedAtomic(payload.PkEslPath, destPk, sourcePkSha);
                }
                if (hasKek)
                {
                    if (!File.Exists(destKek)) createdFiles.Add(destKek);
                    CopyFileVerifiedAtomic(payload.KekEslPath, destKek, sourceKekSha);
                }
                if (hasDb)
                {
                    if (!File.Exists(destDb)) createdFiles.Add(destDb);
                    CopyFileVerifiedAtomic(payload.DbEslPath, destDb, sourceDbSha);
                }
                if (hasDbx)
                {
                    if (!File.Exists(destDbx)) createdFiles.Add(destDbx);
                    CopyFileVerifiedAtomic(payload.DbxEslPath, destDbx, sourceDbxSha);
                }
                string existingVersion = null;
                string existingCksPolicy = null;
                if (File.Exists(destMeta))
                {
                    try
                    {
                        string prevMeta = File.ReadAllText(destMeta, Encoding.UTF8);
                        existingVersion = ReadJsonStringField(prevMeta, "version");
                        existingCksPolicy = ReadJsonStringField(prevMeta, "cks_policy");
                    }
                    catch (Exception) { }
                }
                string existingCfg = File.Exists(destCfg) ? File.ReadAllText(destCfg, Encoding.ASCII) : null;
                string cfgText = options.ToStageCfgText(existingCfg, existingVersion);
                string cfgTmp = destCfg + ".tmp-" + Guid.NewGuid().ToString("N");
                File.WriteAllText(cfgTmp, cfgText, Encoding.ASCII);
                if (File.Exists(destCfg)) File.Replace(cfgTmp, destCfg, null);
                else { createdFiles.Add(destCfg); File.Move(cfgTmp, destCfg); }

                string payloadCks = !string.IsNullOrEmpty(payload.CksPolicyFileName)
                    ? payload.CksPolicyFileName
                    : (!string.IsNullOrEmpty(payload.CksPolicyPath) ? Path.GetFileName(payload.CksPolicyPath) : null);
                string metaCksPolicy = IsValidCksPolicyFileName(payloadCks)
                    ? payloadCks
                    : (IsValidCksPolicyFileName(existingCksPolicy) ? existingCksPolicy : null);
                string metaJson = BuildMetadataJson(payload.Version, sourceStageSha, sourceDbSha, sourceDbxSha, mediaRoute, options, metaCksPolicy);
                string metaTmp = destMeta + ".tmp-" + Guid.NewGuid().ToString("N");
                File.WriteAllText(metaTmp, metaJson, new UTF8Encoding(false));
                if (File.Exists(destMeta)) File.Replace(metaTmp, destMeta, null);
                else { createdFiles.Add(destMeta); File.Move(metaTmp, destMeta); }

                if (!File.Exists(destTerms)) createdFiles.Add(destTerms);
                CopyFileVerifiedAtomic(payload.TermsFilePath, destTerms, termsSha);

                TrimStageLogIfNeeded(stageDir);
                res.Ok = true;
                res.Mutated = true;
                return res;
            }
            catch (Exception ex)
            {
                // Roll back to pre-update files while never touching \EFI\BC250\tpm.
                foreach (var kv in backups)
                {
                    try { File.WriteAllBytes(kv.Key, kv.Value); } catch { }
                }
                foreach (var c in createdFiles)
                {
                    try { if (!backups.ContainsKey(c) && File.Exists(c)) File.Delete(c); } catch { }
                }
                res.Refusal = "Layer 1 staging failed and rolled back: " + ex.Message;
                return res;
            }
        }

        // Keeps bc250-stage.log under 256 KiB (docs/design/efi-stage-management.md & efi-resident-stage.md).
        public static bool TrimStageLogIfNeeded(string stageDir)
        {
            string logPath = Path.Combine(stageDir, EfiStageConstants.StageLogFileName);
            if (!File.Exists(logPath)) return false;
            var fi = new FileInfo(logPath);
            if (fi.Length <= EfiStageConstants.StageLogMaxBytes) return false;
            byte[] all = File.ReadAllBytes(logPath);
            int keep = (int)(EfiStageConstants.StageLogMaxBytes / 2);
            int start = all.Length - keep;
            while (start < all.Length && all[start] != (byte)'\n') start++;
            if (start < all.Length) start++;
            int len = all.Length - start;
            if (len < 0) len = 0;
            byte[] trimmed = new byte[len];
            Array.Copy(all, start, trimmed, 0, len);
            File.WriteAllBytes(logPath, trimmed);
            return true;
        }

        // Layer 1 revert: removes stage files and metadata, ALWAYS keeps \EFI\BC250\tpm\ intact.
        public static EfiActionResult RevertLayer1Files(string espRoot, bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer1-revert", DryRun = dryRun };
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            string stageDir = CombineEspPath(espRoot, EfiStageConstants.StageRelDir);
            if (!Directory.Exists(stageDir))
            {
                res.Steps.Add("no \\EFI\\BC250 directory present; nothing to remove");
                res.Ok = true;
                return res;
            }
            string recordedCksPolicy = null;
            string metaPath = Path.Combine(stageDir, EfiStageConstants.MetadataFileName);
            if (File.Exists(metaPath))
            {
                try
                {
                    string metaText = File.ReadAllText(metaPath, Encoding.UTF8);
                    string candidate = ReadJsonStringField(metaText, "cks_policy");
                    if (IsValidCksPolicyFileName(candidate)) recordedCksPolicy = candidate;
                }
                catch (Exception) { }
            }
            if (!string.IsNullOrEmpty(recordedCksPolicy))
            {
                string cksPath = Path.Combine(CombineEspPath(espRoot, EfiStageConstants.CiPoliciesActiveRelDir), recordedCksPolicy);
                if (File.Exists(cksPath))
                {
                    res.Steps.Add("remove " + cksPath);
                    if (!dryRun)
                    {
                        File.Delete(cksPath);
                        res.Mutated = true;
                    }
                }
            }
            string[] names =
            {
                EfiStageConstants.StageFileName,
                EfiStageConstants.PkEslFileName,
                EfiStageConstants.KekEslFileName,
                EfiStageConstants.DbEslFileName,
                EfiStageConstants.DbxEslFileName,
                EfiStageConstants.StageCfgFileName,
                EfiStageConstants.MetadataFileName,
                EfiStageConstants.CoreUnlockMarkFileName,
                EfiStageConstants.StageLogFileName
            };
            foreach (var name in names)
            {
                string path = Path.Combine(stageDir, name);
                if (!File.Exists(path)) continue;
                res.Steps.Add("remove " + path);
                if (!dryRun)
                {
                    File.Delete(path);
                    res.Mutated = true;
                }
            }
            string tpmDir = CombineEspPath(espRoot, EfiStageConstants.TpmRelDir);
            if (Directory.Exists(tpmDir))
            {
                res.Steps.Add("preserve " + tpmDir + " (pre-OS TPM state kept across stage revert)");
            }
            else if (!dryRun && Directory.GetFileSystemEntries(stageDir).Length == 0)
            {
                res.Steps.Add("remove empty " + stageDir);
                Directory.Delete(stageDir, false);
                res.Mutated = true;
            }
            res.Ok = true;
            return res;
        }

        // Separate explicit action with warning (docs/design/efi-stage-management.md lines 57-59):
        // removing \EFI\BC250\tpm destroys keys sealed to that TPM and makes BitLocker ask for its recovery key.
        public static EfiActionResult RemoveTpmState(string espRoot, bool confirmTpmStateRemoval, bool dryRun)
        {
            var res = new EfiActionResult { Action = "remove-tpm-state", DryRun = dryRun };
            if (!confirmTpmStateRemoval)
            {
                res.Refusal = "explicit confirmation is required to remove \\EFI\\BC250\\tpm: keys sealed to this TPM will be lost and BitLocker will ask for its recovery key at the next start";
                return res;
            }
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            string tpmDir = CombineEspPath(espRoot, EfiStageConstants.TpmRelDir);
            if (!Directory.Exists(tpmDir))
            {
                res.Steps.Add("no \\EFI\\BC250\\tpm directory present");
                res.Ok = true;
                return res;
            }
            res.Steps.Add("remove " + tpmDir + " (state-a.bin, state-b.bin)");
            if (!dryRun)
            {
                Directory.Delete(tpmDir, true);
                res.Mutated = true;
                string stageDir = CombineEspPath(espRoot, EfiStageConstants.StageRelDir);
                if (Directory.Exists(stageDir) && Directory.GetFileSystemEntries(stageDir).Length == 0)
                    Directory.Delete(stageDir, false);
            }
            res.Ok = true;
            return res;
        }

        // ---- Layer 2: Firmware Boot Entry (shared between Installer and Control App) ---------------------------------

        static List<string> ExtractGuids(string text)
        {
            var list = new List<string>();
            if (string.IsNullOrEmpty(text)) return list;
            foreach (Match m in GuidRegex.Matches(text))
                list.Add(m.Value.ToLowerInvariant());
            return list;
        }

        static bool IsReservedBcdId(string id)
        {
            if (string.IsNullOrEmpty(id)) return true;
            string low = id.Trim().ToLowerInvariant();
            return low == "{bootmgr}" || low == "{fwbootmgr}" || low == "{current}" || low == "{default}" ||
                   low == "{9dea862c-5cdd-4e70-acc1-f32b344d4795}" || // GUID_WINDOWS_BOOTMGR
                   low == "{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}";   // GUID_FIRMWARE_BOOTMGR
        }

        // Parser of `bcdedit /enum firmware`. Each object is a heading, a line of dashes and element lines, and the
        // first line under the dashes is the identifier of the object. bcdedit translates the label of that line (the
        // en-US resource string is "identifier              %1") and the headings. It does not translate the element
        // names (path, description, displayorder, bootsequence, loadoptions) or the values (GUIDs, the well-known
        // aliases, paths). So the parser finds the identifier by its position and its value, never by its label. When
        // the line under the dashes is not one identifier, the whole reading is unreadable: no caller may act on a
        // partial list of firmware entries, because a missing entry looks like "no stage entry" to the callers.
        public static EfiFirmwareBootState ParseBcdFirmwareEnum(string output)
        {
            var blocks = new List<KeyValuePair<string, Dictionary<string, List<string>>>>();
            Dictionary<string, List<string>> cur = null;
            bool expectIdentifier = false;
            string lastKey = null;
            int lineNumber = 0;

            foreach (var printed in (output ?? "").Replace("\r", "").Split('\n'))
            {
                string raw = FormatCharRegex.Replace(printed, "");
                lineNumber++;
                if (string.IsNullOrWhiteSpace(raw))
                {
                    if (expectIdentifier) return UnreadableBootState(lineNumber, "an empty line where the object identifier must be");
                    cur = null;
                    lastKey = null;
                    continue;
                }
                if (raw.StartsWith("---", StringComparison.Ordinal))
                {
                    if (expectIdentifier) return UnreadableBootState(lineNumber, "a second line of dashes where the object identifier must be");
                    cur = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
                    expectIdentifier = true;
                    lastKey = null;
                    continue;
                }
                if (expectIdentifier)
                {
                    var idLine = BcdIdentifierLineRegex.Match(raw);
                    if (!idLine.Success || BcdBracedTokenRegex.Matches(raw).Count != 1)
                        return UnreadableBootState(lineNumber, "the line under the dashes is not one object identifier");
                    blocks.Add(new KeyValuePair<string, Dictionary<string, List<string>>>(idLine.Groups["id"].Value.ToLowerInvariant(), cur));
                    expectIdentifier = false;
                    continue;
                }
                if (cur == null) continue;
                if (char.IsWhiteSpace(raw[0]))
                {
                    if (lastKey != null) cur[lastKey].Add(raw.Trim());
                    continue;
                }
                var m = BcdElementLineRegex.Match(raw);
                if (!m.Success)
                {
                    lastKey = null;
                    continue;
                }
                lastKey = m.Groups["k"].Value;
                if (!cur.ContainsKey(lastKey)) cur[lastKey] = new List<string>();
                cur[lastKey].Add(m.Groups["v"].Value.Trim());
            }
            if (expectIdentifier) return UnreadableBootState(lineNumber, "the output ends where the object identifier must be");
            if (blocks.Count == 0) return UnreadableBootState(lineNumber, "no firmware object");

            var st = new EfiFirmwareBootState { Readable = true };
            for (int i = 0; i < blocks.Count; i++)
            {
                string idLow = blocks[i].Key;
                var b = blocks[i].Value;

                if (idLow == "{fwbootmgr}" || idLow == "{a5a30fa2-3d06-4e9f-b5f4-a01df9d1fcba}")
                {
                    List<string> order;
                    if (b.TryGetValue("displayorder", out order))
                    {
                        foreach (var item in order)
                        {
                            string tok = item.Trim().ToLowerInvariant();
                            if (tok.StartsWith("{", StringComparison.Ordinal) && tok.EndsWith("}", StringComparison.Ordinal))
                                st.DisplayOrder.Add(tok);
                        }
                    }
                    List<string> seq;
                    if (b.TryGetValue("bootsequence", out seq))
                    {
                        foreach (var item in seq)
                        {
                            string tok = item.Trim().ToLowerInvariant();
                            if (tok.StartsWith("{", StringComparison.Ordinal) && tok.EndsWith("}", StringComparison.Ordinal))
                                st.BootSequence.Add(tok);
                        }
                    }
                    continue;
                }

                string path = b.ContainsKey("path") && b["path"].Count > 0 ? b["path"][0] : null;
                string desc = b.ContainsKey("description") && b["description"].Count > 0 ? b["description"][0] : null;
                string loadOpts = b.ContainsKey("loadoptions") && b["loadoptions"].Count > 0 ? b["loadoptions"][0] : null;

                if (idLow == "{bootmgr}" || idLow == "{9dea862c-5cdd-4e70-acc1-f32b344d4795}")
                {
                    // Windows Boot Manager always has a path. Without one, the element names of this output are not the
                    // ones this parser knows (a bcdedit that translates them), and a stage entry would not be found
                    // either: a missing entry must not look like "no stage entry" to the callers.
                    if (string.IsNullOrEmpty(path))
                        return new EfiFirmwareBootState { Readable = false, Error = "unexpected bcdedit /enum firmware output: the Windows Boot Manager object has no path element" };
                    st.BootMgrGuid = idLow;
                    st.BootMgrPath = path;
                    continue;
                }

                if (!string.IsNullOrEmpty(path) &&
                    string.Equals(path.Trim(), EfiStageConstants.StageEfiPath, StringComparison.OrdinalIgnoreCase))
                {
                    st.StageEntry = new EfiBootEntryInfo
                    {
                        Guid = idLow,
                        Description = desc,
                        Path = path.Trim(),
                        LoadOptions = loadOpts
                    };
                }
            }
            return st;
        }

        static EfiFirmwareBootState UnreadableBootState(int lineNumber, string why)
        {
            return new EfiFirmwareBootState
            {
                Readable = false,
                Error = "unexpected bcdedit /enum firmware output at line " + lineNumber.ToString(CultureInfo.InvariantCulture) + ": " + why
            };
        }

        public static EfiFirmwareBootState ReadFirmwareBootState(IEfiBcdRunner bcd)
        {
            if (bcd == null) return new EfiFirmwareBootState { Readable = false, Error = "no bcdedit runner" };
            EfiBcdRun r;
            try
            {
                r = bcd.Run("/enum firmware");
            }
            catch (Exception ex)
            {
                return new EfiFirmwareBootState { Readable = false, Error = "the bcdedit runner failed: " + ex.Message };
            }
            if (r == null || r.ExitCode != 0)
            {
                return new EfiFirmwareBootState
                {
                    Readable = false,
                    Error = "bcdedit /enum firmware failed (exit " + (r == null ? -1 : r.ExitCode).ToString(CultureInfo.InvariantCulture) + ")"
                };
            }
            return ParseBcdFirmwareEnum(r.Output);
        }

        // The bcdedit runner, the signature verifier, the BitLocker suspender and the key writer are host code: in the
        // installer they are PowerShell script blocks. When one of them throws, the step ends with a refusal that names
        // it, so the layer methods report the failure in their result and do not throw past their caller.

        // Secure Boot safety check (docs/design/efi-stage-management.md lines 71-74): with Secure Boot on, the stage
        // may start only when its image is signed and UEFI db trusts the signer certificate. Returns null when the
        // stage may start, otherwise the refusal. requireDbTrust false: the image must be signed, and its db trust is
        // checked later, after the Secure Boot keys of the same run (Layer 3) are written.
        static string RefuseUntrustedStage(FirmwareSecureBootReading firmware, IStageSignatureVerifier sigVerifier, string imagePath, bool requireDbTrust)
        {
            if (firmware == null || firmware.SecureBootOn != true) return null;
            if (sigVerifier == null) return "Secure Boot is on, but no signature verifier is available to confirm db trust";
            StageSignatureCheck sig;
            try
            {
                sig = sigVerifier.Verify(imagePath, firmware);
            }
            catch (Exception ex)
            {
                return "Secure Boot is on, and the signature check of bc250-stage.efi failed: " + ex.Message;
            }
            if (sig == null || !sig.Signed)
            {
                return "Secure Boot is on and bc250-stage.efi is not signed" + (requireDbTrust ? " by a certificate trusted in UEFI db" : "") +
                       " (" + (sig == null ? "no verdict" : sig.Detail) + ")";
            }
            if (requireDbTrust && !sig.TrustedByDb)
            {
                return "Secure Boot is on and bc250-stage.efi is not signed by a certificate trusted in UEFI db (" + sig.Detail + ")";
            }
            return null;
        }

        static bool ReadBitLockerState(IBitLockerSuspender bitLocker, out string state, out string error)
        {
            state = null;
            error = null;
            try
            {
                state = bitLocker.ReadState();
                return true;
            }
            catch (Exception ex)
            {
                error = "the BitLocker state could not be read: " + ex.Message;
                return false;
            }
        }

        static bool SuspendBitLocker(IBitLockerSuspender bitLocker, int rebootCount, out string error)
        {
            try
            {
                return bitLocker.Suspend(rebootCount, out error);
            }
            catch (Exception ex)
            {
                error = "the BitLocker suspender failed: " + ex.Message;
                return false;
            }
        }

        static string RunBcdStep(IEfiBcdRunner bcd, string args, bool dryRun, EfiActionResult res)
        {
            res.Commands.Add("bcdedit " + args);
            res.Steps.Add("bcdedit " + args);
            if (dryRun) return "";
            var r = bcd.Run(args);
            if (r == null || r.ExitCode != 0)
                throw new InvalidOperationException("bcdedit " + args + " failed (exit " +
                    (r == null ? -1 : r.ExitCode).ToString(CultureInfo.InvariantCulture) + "): " + (r == null ? "" : r.Output));
            res.Mutated = true;
            return r.Output ?? "";
        }

        // Layer 2: Creates/updates the stage firmware boot entry for a one-time first start (bootsequence).
        // Refuses without consent, refuses on MBR USB (no NVRAM write), refuses when Secure Boot is ON and stage
        // is unsigned or not trusted by db, and never modifies {bootmgr} path.
        public static EfiActionResult EnableBootEntryOneTime(
            string espRoot,
            string mediaRoute,
            EfiStageOptions options,
            FirmwareSecureBootReading firmware,
            IStageSignatureVerifier sigVerifier,
            IEfiBcdRunner bcd,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            bool consentGranted,
            bool dryRun)
        {
            return EnableBootEntry(espRoot, mediaRoute, options, firmware, sigVerifier, bcd, bitLocker, bitLockerRequestedMode, consentGranted, false, null, dryRun);
        }

        // Layer 2: Creates/updates the stage firmware boot entry. When promoteDisplayOrder is true (used for CKS
        // bootstrap where core-unlock performs a warm reset that consumes one-time bootsequence on Stock P3.00),
        // places the stage entry first in displayorder while keeping Windows Boot Manager untouched behind it.
        // targetPartitionDevice, when non-empty, points the entry at an explicitly selected disk's ESP volume.
        public static EfiActionResult EnableBootEntry(
            string espRoot,
            string mediaRoute,
            EfiStageOptions options,
            FirmwareSecureBootReading firmware,
            IStageSignatureVerifier sigVerifier,
            IEfiBcdRunner bcd,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            bool consentGranted,
            bool promoteDisplayOrder,
            string targetPartitionDevice,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = promoteDisplayOrder ? "layer2-enable-permanent" : "layer2-enable-onetime", DryRun = dryRun };
            if (!consentGranted)
            {
                res.Refusal = "explicit user consent is required before writing a firmware boot entry";
                return res;
            }
            if (string.Equals(mediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "USB MBR media uses \\EFI\\Boot\\bootx64.efi or GRUB; no firmware NVRAM boot entry is written";
                return res;
            }
            if (firmware != null && firmware.Kind == FirmwareSecureBootKind.LegacyBios)
            {
                res.Refusal = "firmware boot entry requires UEFI firmware";
                return res;
            }
            var files = InspectEspFiles(espRoot);
            if (!files.StagePresent)
            {
                res.Refusal = "bc250-stage.efi is not staged on the ESP; run Layer 1 first";
                return res;
            }
            if (files.HashMismatch)
            {
                res.Refusal = "bc250-stage.efi on the ESP failed SHA-256 verification; repair Layer 1 files first";
                return res;
            }
            if (options == null) options = files.RecordedOptions ?? new EfiStageOptions();
            string optErr = options.Validate(files.DbEslPresent, files.DbxEslPresent);
            if (optErr != null)
            {
                res.Refusal = "invalid stage load options: " + optErr;
                return res;
            }

            string untrusted = RefuseUntrustedStage(firmware, sigVerifier, Path.Combine(files.StageDir, EfiStageConstants.StageFileName), true);
            if (untrusted != null)
            {
                res.Refusal = untrusted;
                return res;
            }

            var bootState = ReadFirmwareBootState(bcd);
            if (!bootState.Readable)
            {
                res.Refusal = "cannot read firmware boot entries: " + bootState.Error;
                return res;
            }
            if (string.IsNullOrEmpty(bootState.BootMgrGuid))
            {
                res.Refusal = "Windows Boot Manager ({bootmgr}) entry not found in firmware store";
                return res;
            }

            // First start through the stage changes measured boot path -> suspend BitLocker if on.
            if (bitLocker != null)
            {
                string blState, blErr;
                if (!ReadBitLockerState(bitLocker, out blState, out blErr))
                {
                    res.Refusal = blErr;
                    return res;
                }
                var bl = PlanBitLocker(blState, bitLockerRequestedMode, EfiBitLockerChangeKind.FirstBootThroughStage);
                if (bl.SuspendRequired)
                {
                    res.Steps.Add("suspend BitLocker for 1 restart before first start through the EFI stage");
                    if (!dryRun)
                    {
                        if (!SuspendBitLocker(bitLocker, bl.RebootCount, out blErr))
                        {
                            res.Refusal = "failed to suspend BitLocker before boot-entry change: " + blErr;
                            return res;
                        }
                    }
                }
            }

            try
            {
                string stageGuid = bootState.StageEntry != null ? bootState.StageEntry.Guid : null;
                if (string.IsNullOrEmpty(stageGuid))
                {
                    string copyOut = RunBcdStep(bcd, "/copy {bootmgr} /d \"" + EfiStageConstants.BootEntryDescription + "\"", dryRun, res);
                    if (dryRun)
                    {
                        stageGuid = "{00000000-0000-0000-0000-000000000000}";
                    }
                    else
                    {
                        var guids = ExtractGuids(copyOut);
                        if (guids.Count == 0 || IsReservedBcdId(guids[0]))
                            throw new InvalidOperationException("bcdedit /copy {bootmgr} did not return a new entry GUID");
                        stageGuid = guids[0];
                    }
                }
                res.StageGuid = stageGuid;
                if (!string.IsNullOrWhiteSpace(targetPartitionDevice))
                    RunBcdStep(bcd, "/set " + stageGuid + " device " + targetPartitionDevice.Trim(), dryRun, res);
                RunBcdStep(bcd, "/set " + stageGuid + " path " + EfiStageConstants.StageEfiPath, dryRun, res);
                string loadOpts = options.ToLoadOptions();
                if (!string.IsNullOrEmpty(loadOpts))
                    RunBcdStep(bcd, "/set " + stageGuid + " loadoptions \"" + loadOpts + "\"", dryRun, res);
                else
                    RunBcdStep(bcd, "/deletevalue " + stageGuid + " loadoptions", dryRun, res);
                if (promoteDisplayOrder)
                    RunBcdStep(bcd, "/set {fwbootmgr} displayorder " + stageGuid + " /addfirst", dryRun, res);
                RunBcdStep(bcd, "/set {fwbootmgr} bootsequence " + stageGuid, dryRun, res);
                res.Ok = true;
                return res;
            }
            catch (Exception ex)
            {
                res.Refusal = ex.Message;
                return res;
            }
        }

        // Layer 2: Promotes the stage entry to permanent first entry in displayorder ONLY after TPM witness confirms
        // the stage ran with its TPM module and a sound handoff record (docs/design/efi-stage-management.md lines 75-77).
        public static EfiActionResult PromoteBootEntryPermanent(
            string mediaRoute,
            TpmWitnessReading witness,
            IEfiBcdRunner bcd,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer2-promote-permanent", DryRun = dryRun };
            if (string.Equals(mediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "USB MBR media uses no firmware NVRAM boot order";
                return res;
            }
            if (witness == null || !witness.StageBootConfirmed)
            {
                string why = witness == null ? "witness not read"
                    : !witness.Available ? "TPM servicer witness unavailable (" + witness.Error + ")"
                    : "TPM handoff state is " + witness.Handoff.ToString() + " (requires TAKEN with sound record)";
                res.Refusal = "refusing to make boot entry permanent before confirmed start through the stage: " + why;
                return res;
            }
            var bootState = ReadFirmwareBootState(bcd);
            if (!bootState.Readable)
            {
                res.Refusal = "cannot read firmware boot entries: " + bootState.Error;
                return res;
            }
            if (bootState.StageEntry == null || IsReservedBcdId(bootState.StageEntry.Guid))
            {
                res.Refusal = "no BC-250 EFI stage firmware boot entry found to promote";
                return res;
            }
            res.StageGuid = bootState.StageEntry.Guid;
            if (bootState.StageIsFirstInDisplayOrder)
            {
                res.Steps.Add("stage entry " + res.StageGuid + " is already first in firmware displayorder");
                res.Ok = true;
                return res;
            }
            try
            {
                RunBcdStep(bcd, "/set {fwbootmgr} displayorder " + res.StageGuid + " /addfirst", dryRun, res);
                res.Ok = true;
                return res;
            }
            catch (Exception ex)
            {
                res.Refusal = ex.Message;
                return res;
            }
        }

        // Layer 2: Repairs a deleted or demoted boot entry (e.g., after Windows Setup rewrote firmware entries).
        // If this boot already has a confirmed TPM witness, restores permanent displayorder; otherwise sets one-time bootsequence.
        public static EfiActionResult RepairBootEntry(
            string espRoot,
            string mediaRoute,
            EfiStageOptions options,
            FirmwareSecureBootReading firmware,
            TpmWitnessReading witness,
            IStageSignatureVerifier sigVerifier,
            IEfiBcdRunner bcd,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            bool consentGranted,
            bool dryRun)
        {
            var r = EnableBootEntryOneTime(espRoot, mediaRoute, options, firmware, sigVerifier, bcd, bitLocker, bitLockerRequestedMode, consentGranted, dryRun);
            r.Action = "layer2-repair";
            if (!r.Ok) return r;
            if (witness != null && witness.StageBootConfirmed && !string.IsNullOrEmpty(r.StageGuid))
            {
                try
                {
                    RunBcdStep(bcd, "/set {fwbootmgr} displayorder " + r.StageGuid + " /addfirst", dryRun, r);
                }
                catch (Exception ex)
                {
                    r.Ok = false;
                    r.Refusal = ex.Message;
                }
            }
            return r;
        }

        // Layer 2: Updates load options on an existing stage firmware boot entry and metadata file.
        public static EfiActionResult ConfigureStageOptions(
            string espRoot,
            string mediaRoute,
            EfiStageOptions options,
            IEfiBcdRunner bcd,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "configure-options", DryRun = dryRun };
            if (options == null)
            {
                res.Refusal = "options are required";
                return res;
            }
            var files = InspectEspFiles(espRoot);
            if (!files.StagePresent)
            {
                res.Refusal = "bc250-stage.efi is not staged on the ESP";
                return res;
            }
            string optErr = options.Validate(files.DbEslPresent, files.DbxEslPresent);
            if (optErr != null)
            {
                res.Refusal = "invalid EFI stage configuration: " + optErr;
                return res;
            }
            // The firmware entry carries the same options as its load options. Read it before the first write: when
            // the reading fails, nothing changes, so the ESP files and the entry cannot get different options.
            EfiBootEntryInfo stageEntry = null;
            if (!string.Equals(mediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase) && bcd != null)
            {
                var bootState = ReadFirmwareBootState(bcd);
                if (!bootState.Readable)
                {
                    res.Refusal = "cannot read firmware boot entries: " + bootState.Error;
                    return res;
                }
                if (bootState.StageEntry != null && !IsReservedBcdId(bootState.StageEntry.Guid)) stageEntry = bootState.StageEntry;
            }
            string loadOpts = options.ToLoadOptions();
            string cfgPath = Path.Combine(files.StageDir, EfiStageConstants.StageCfgFileName);
            string metaPath = Path.Combine(files.StageDir, EfiStageConstants.MetadataFileName);
            res.Steps.Add("update " + cfgPath);
            res.Steps.Add("update " + metaPath + " load_options=\"" + loadOpts + "\"");
            if (!dryRun)
            {
                string existingCfg = File.Exists(cfgPath) ? File.ReadAllText(cfgPath, Encoding.ASCII) : null;
                string cfgText = options.ToStageCfgText(existingCfg, files.InstalledVersion);
                string cfgTmp = cfgPath + ".tmp-" + Guid.NewGuid().ToString("N");
                File.WriteAllText(cfgTmp, cfgText, Encoding.ASCII);
                if (File.Exists(cfgPath)) File.Replace(cfgTmp, cfgPath, null);
                else File.Move(cfgTmp, cfgPath);

                if (files.MbrBootX64Staged)
                {
                    string bootCfg = Path.Combine(CombineEspPath(espRoot, EfiStageConstants.BootRelDir), EfiStageConstants.StageCfgFileName);
                    string bootCfgTmp = bootCfg + ".tmp-" + Guid.NewGuid().ToString("N");
                    File.WriteAllText(bootCfgTmp, cfgText, Encoding.ASCII);
                    if (File.Exists(bootCfg)) File.Replace(bootCfgTmp, bootCfg, null);
                    else File.Move(bootCfgTmp, bootCfg);
                }

                string json = BuildMetadataJson(files.InstalledVersion, files.StageSha256, files.DbEslSha256,
                    files.DbxEslSha256, mediaRoute ?? files.RecordedMediaRoute, options, files.RecordedCksPolicyFileName);
                string tmp = metaPath + ".tmp-" + Guid.NewGuid().ToString("N");
                File.WriteAllText(tmp, json, new UTF8Encoding(false));
                if (File.Exists(metaPath)) File.Replace(tmp, metaPath, null);
                else File.Move(tmp, metaPath);
                res.Mutated = true;
            }
            if (stageEntry != null)
            {
                res.StageGuid = stageEntry.Guid;
                try
                {
                    if (!string.IsNullOrEmpty(loadOpts))
                        RunBcdStep(bcd, "/set " + res.StageGuid + " loadoptions \"" + loadOpts + "\"", dryRun, res);
                    else
                        RunBcdStep(bcd, "/deletevalue " + res.StageGuid + " loadoptions", dryRun, res);
                }
                catch (Exception ex)
                {
                    res.Refusal = ex.Message;
                    return res;
                }
            }
            res.Ok = true;
            return res;
        }

        // Layer 2 revert: deletes ONLY the stage firmware entry and never touches Windows Boot Manager ({bootmgr}).
        public static EfiActionResult RemoveBootEntry(string mediaRoute, IEfiBcdRunner bcd, bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer2-remove", DryRun = dryRun };
            if (string.Equals(mediaRoute, "mbr-usb", StringComparison.OrdinalIgnoreCase))
            {
                res.Steps.Add("USB MBR media uses no firmware NVRAM boot entry; nothing to remove");
                res.Ok = true;
                return res;
            }
            var bootState = ReadFirmwareBootState(bcd);
            if (!bootState.Readable)
            {
                res.Refusal = "cannot read firmware boot entries: " + bootState.Error;
                return res;
            }
            if (bootState.StageEntry == null)
            {
                res.Steps.Add("no BC-250 EFI stage boot entry present");
                res.Ok = true;
                return res;
            }
            if (IsReservedBcdId(bootState.StageEntry.Guid))
            {
                res.Refusal = "refusing to delete reserved firmware boot entry " + bootState.StageEntry.Guid;
                return res;
            }
            res.StageGuid = bootState.StageEntry.Guid;
            try
            {
                RunBcdStep(bcd, "/set {fwbootmgr} displayorder " + res.StageGuid + " /remove", dryRun, res);
                RunBcdStep(bcd, "/delete " + res.StageGuid + " /f", dryRun, res);
                res.Ok = true;
                return res;
            }
            catch (Exception ex)
            {
                res.Refusal = ex.Message;
                return res;
            }
        }

        // ---- Signed Custom Kernel Signers (CKS) Policy & MBR USB Fallback Boot Loader --------------------------------

        public static EfiActionResult ApplyCksPolicy(string espRoot, EfiStagePayload payload, bool dryRun)
        {
            var res = new EfiActionResult { Action = "cks-policy-apply", DryRun = dryRun };
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            if (payload == null || string.IsNullOrEmpty(payload.CksPolicyPath) || !File.Exists(payload.CksPolicyPath))
            {
                res.Refusal = "signed Custom Kernel Signers policy (.cip) is missing from payload";
                return res;
            }
            string fileName = string.IsNullOrEmpty(payload.CksPolicyFileName)
                ? Path.GetFileName(payload.CksPolicyPath)
                : payload.CksPolicyFileName;
            if (string.IsNullOrEmpty(fileName) || !CksPolicyNameRegex.IsMatch(fileName))
            {
                res.Refusal = "invalid CKS policy filename (expected {GUID}.cip): " + (fileName ?? "");
                return res;
            }
            string sourceSha = Sha256File(payload.CksPolicyPath);
            if (!string.IsNullOrEmpty(payload.CksPolicySha256) &&
                !string.Equals(sourceSha, payload.CksPolicySha256, StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "source CKS policy SHA-256 does not match manifest";
                return res;
            }
            string activeDir = CombineEspPath(espRoot, EfiStageConstants.CiPoliciesActiveRelDir);
            string dest = Path.Combine(activeDir, fileName);
            res.Steps.Add("stage signed CKS policy " + dest + " (SHA256 " + sourceSha.Substring(0, 12) + ")");
            if (dryRun)
            {
                res.Ok = true;
                return res;
            }
            try
            {
                CopyFileVerifiedAtomic(payload.CksPolicyPath, dest, sourceSha);
                string metaPath = Path.Combine(CombineEspPath(espRoot, EfiStageConstants.StageRelDir), EfiStageConstants.MetadataFileName);
                if (File.Exists(metaPath))
                {
                    string metaTmp = null;
                    try
                    {
                        var files = InspectEspFiles(espRoot);
                        if (!string.Equals(files.RecordedCksPolicyFileName, fileName, StringComparison.Ordinal))
                        {
                            string json = BuildMetadataJson(files.InstalledVersion, files.StageSha256, files.DbEslSha256,
                                files.DbxEslSha256, files.RecordedMediaRoute, files.RecordedOptions, fileName);
                            metaTmp = metaPath + ".tmp-" + Guid.NewGuid().ToString("N");
                            File.WriteAllText(metaTmp, json, new UTF8Encoding(false));
                            File.Replace(metaTmp, metaPath, null);
                        }
                    }
                    catch (Exception)
                    {
                        try { if (!string.IsNullOrEmpty(metaTmp) && File.Exists(metaTmp)) File.Delete(metaTmp); } catch (Exception) { }
                    }
                }
                res.Ok = true;
                res.Mutated = true;
                return res;
            }
            catch (Exception ex)
            {
                res.Refusal = "failed to stage CKS policy: " + ex.Message;
                return res;
            }
        }

        // Detects GRUB-managed lab USB sticks so the product installer never overwrites GRUB bootx64.efi.
        public static bool IsGrubLabEsp(string espRoot)
        {
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot)) return false;
            string[] markers = { @"EFI\BOOT\grub.cfg", @"EFI\BOOT\grubenv", @"boot\grub\grub.cfg", @"boot\grub\grubenv" };
            for (int i = 0; i < markers.Length; i++)
            {
                if (File.Exists(CombineEspPath(espRoot, markers[i]))) return true;
            }
            string bootX64 = CombineEspPath(espRoot, EfiStageConstants.UsbDefaultBootEfiPath);
            if (File.Exists(bootX64))
            {
                try
                {
                    byte[] bytes = File.ReadAllBytes(bootX64);
                    if (BytesContainPattern(bytes, Encoding.ASCII.GetBytes("GRUB ")) ||
                        BytesContainPattern(bytes, Encoding.ASCII.GetBytes("grub.cfg")))
                        return true;
                }
                catch { }
            }
            return false;
        }

        // Activates bc250-stage.efi as \EFI\Boot\bootx64.efi on clean Windows MBR USB media (zero NVRAM writes).
        // Refuses GRUB lab sticks, backs up existing bootx64.efi to \EFI\BC250\bootx64.orig.efi without overwriting
        // an existing backup, and stages sibling .esl databases + bc250-stage.cfg beside bootx64.efi.
        public static EfiActionResult EnableMbrUsbBootLoader(
            string espRoot,
            EfiStageOptions options,
            FirmwareSecureBootReading firmware,
            IStageSignatureVerifier sigVerifier,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            bool consentGranted,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer2-mbr-usb-enable", DryRun = dryRun };
            if (!consentGranted)
            {
                res.Refusal = "explicit user consent is required before activating the USB MBR EFI stage boot loader";
                return res;
            }
            if (firmware != null && firmware.Kind == FirmwareSecureBootKind.LegacyBios)
            {
                res.Refusal = "EFI stage boot loader requires UEFI firmware";
                return res;
            }
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            if (IsGrubLabEsp(espRoot))
            {
                res.Refusal = "GRUB boot loader detected on USB MBR media; refusing to replace \\EFI\\Boot\\bootx64.efi (no firmware NVRAM boot entry is written)";
                return res;
            }
            string winBootMgr = CombineEspPath(espRoot, EfiStageConstants.WindowsBootMgrEfiPath);
            if (!File.Exists(winBootMgr))
            {
                res.Refusal = "Windows Boot Manager (\\EFI\\Microsoft\\Boot\\bootmgfw.efi) not found on USB MBR volume; refusing to replace \\EFI\\Boot\\bootx64.efi";
                return res;
            }
            var files = InspectEspFiles(espRoot);
            if (!files.StagePresent)
            {
                res.Refusal = "bc250-stage.efi is not staged on the ESP; run Layer 1 first";
                return res;
            }
            if (files.HashMismatch)
            {
                res.Refusal = "bc250-stage.efi on the ESP failed SHA-256 verification; repair Layer 1 files first";
                return res;
            }
            // The loader goes to \EFI\Boot as bootx64.efi, so its additional terms go with it: a reader of
            // the medium finds them beside the file that boots. A stage directory of an older release can
            // hold none, and the activation refuses then, as the staging itself does. The question stands
            // with the other inputs, before BitLocker is suspended or a file is written.
            string stageTerms = Path.Combine(files.StageDir, EfiStageConstants.TermsFileName);
            string stageTermsSha;
            if (!TermsFileIsTheTerms(stageTerms, out stageTermsSha))
            {
                res.Refusal = EfiStageConstants.TermsFileName + " is not beside the loader on the ESP (" +
                    stageTerms + "); stage the loader again to put the additional terms there";
                return res;
            }
            if (options == null) options = files.RecordedOptions ?? new EfiStageOptions();
            string optErr = options.Validate(files.DbEslPresent, files.DbxEslPresent);
            if (optErr != null)
            {
                res.Refusal = "invalid stage load options: " + optErr;
                return res;
            }
            string untrusted = RefuseUntrustedStage(firmware, sigVerifier, Path.Combine(files.StageDir, EfiStageConstants.StageFileName), true);
            if (untrusted != null)
            {
                res.Refusal = untrusted;
                return res;
            }
            if (bitLocker != null)
            {
                string blState, blErr;
                if (!ReadBitLockerState(bitLocker, out blState, out blErr))
                {
                    res.Refusal = blErr;
                    return res;
                }
                var bl = PlanBitLocker(blState, bitLockerRequestedMode, EfiBitLockerChangeKind.FirstBootThroughStage);
                if (bl.SuspendRequired)
                {
                    res.Steps.Add("suspend BitLocker for 1 restart before activating USB MBR EFI stage");
                    if (!dryRun)
                    {
                        if (!SuspendBitLocker(bitLocker, bl.RebootCount, out blErr))
                        {
                            res.Refusal = "failed to suspend BitLocker before USB MBR activation: " + blErr;
                            return res;
                        }
                    }
                }
            }

            string bootDir = CombineEspPath(espRoot, EfiStageConstants.BootRelDir);
            string bootX64 = Path.Combine(bootDir, EfiStageConstants.BootX64FileName);
            string backupPath = Path.Combine(files.StageDir, EfiStageConstants.BootX64BackupFileName);
            string stageSrc = Path.Combine(files.StageDir, EfiStageConstants.StageFileName);
            bool needBackup = File.Exists(bootX64) && !File.Exists(backupPath) &&
                !string.Equals(Sha256File(bootX64), files.StageSha256, StringComparison.OrdinalIgnoreCase);
            // The loader that boots now and the terms beside it belong together. When the loader goes to a
            // backup, the terms of that loader go to one as well, and the undo brings the pair back.
            string bootTerms = Path.Combine(bootDir, EfiStageConstants.TermsFileName);
            string termsBackupPath = Path.Combine(files.StageDir, EfiStageConstants.TermsFileBackupName);
            bool needTermsBackup = needBackup && File.Exists(bootTerms) && !File.Exists(termsBackupPath);

            if (needBackup) res.Steps.Add("backup " + bootX64 + " -> " + backupPath);
            if (needTermsBackup) res.Steps.Add("backup " + bootTerms + " -> " + termsBackupPath);
            res.Steps.Add("stage " + bootX64 + " from " + stageSrc + " (zero NVRAM writes)");
            string[] siblings =
            {
                EfiStageConstants.PkEslFileName,
                EfiStageConstants.KekEslFileName,
                EfiStageConstants.DbEslFileName,
                EfiStageConstants.DbxEslFileName,
                EfiStageConstants.StageCfgFileName,
                EfiStageConstants.TermsFileName
            };
            for (int i = 0; i < siblings.Length; i++)
            {
                string s = Path.Combine(files.StageDir, siblings[i]);
                if (File.Exists(s)) res.Steps.Add("stage " + Path.Combine(bootDir, siblings[i]));
            }

            if (dryRun)
            {
                res.Ok = true;
                return res;
            }

            try
            {
                if (!Directory.Exists(bootDir)) Directory.CreateDirectory(bootDir);
                if (needBackup)
                {
                    string origSha = Sha256File(bootX64);
                    CopyFileVerifiedAtomic(bootX64, backupPath, origSha);
                }
                if (needTermsBackup)
                {
                    CopyFileVerifiedAtomic(bootTerms, termsBackupPath, Sha256File(bootTerms));
                }
                CopyFileVerifiedAtomic(stageSrc, bootX64, files.StageSha256);
                for (int i = 0; i < siblings.Length; i++)
                {
                    string src = Path.Combine(files.StageDir, siblings[i]);
                    if (!File.Exists(src)) continue;
                    string dst = Path.Combine(bootDir, siblings[i]);
                    // The terms carry the digest of the read that checked them, not of a later read.
                    string want = siblings[i] == EfiStageConstants.TermsFileName ? stageTermsSha : Sha256File(src);
                    CopyFileVerifiedAtomic(src, dst, want);
                }
                res.Ok = true;
                res.Mutated = true;
                return res;
            }
            catch (Exception ex)
            {
                res.Refusal = "failed to activate USB MBR EFI stage: " + ex.Message;
                return res;
            }
        }

        // Reverts USB MBR \EFI\Boot\bootx64.efi activation by restoring \EFI\BC250\bootx64.orig.efi and removing
        // sibling stage files in \EFI\Boot\. Preserves \EFI\BC250\tpm unconditionally.
        public static EfiActionResult RevertMbrUsbBootLoader(string espRoot, bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer2-mbr-usb-revert", DryRun = dryRun };
            if (string.IsNullOrEmpty(espRoot) || !Directory.Exists(espRoot))
            {
                res.Refusal = "ESP root directory is missing or inaccessible";
                return res;
            }
            string stageDir = CombineEspPath(espRoot, EfiStageConstants.StageRelDir);
            string bootDir = CombineEspPath(espRoot, EfiStageConstants.BootRelDir);
            string bootX64 = Path.Combine(bootDir, EfiStageConstants.BootX64FileName);
            string backupPath = Path.Combine(stageDir, EfiStageConstants.BootX64BackupFileName);
            var files = InspectEspFiles(espRoot);

            if (!File.Exists(backupPath) && !files.MbrBootX64Staged)
            {
                res.Steps.Add("no USB MBR EFI stage boot loader installed; nothing to restore");
                res.Ok = true;
                return res;
            }
            if (File.Exists(backupPath))
            {
                res.Steps.Add("restore " + backupPath + " -> " + bootX64);
                if (!dryRun)
                {
                    string bakSha = Sha256File(backupPath);
                    CopyFileVerifiedAtomic(backupPath, bootX64, bakSha);
                    File.Delete(backupPath);
                    res.Mutated = true;
                }
            }
            else if (files.MbrBootX64Staged && File.Exists(bootX64))
            {
                res.Steps.Add("remove staged " + bootX64 + " (no original backup was present)");
                if (!dryRun)
                {
                    File.Delete(bootX64);
                    res.Mutated = true;
                }
            }
            // The additional terms of our loader go away with it, and the terms of the loader that was
            // there before come back from the backup that the activation made.
            string bootTerms = Path.Combine(bootDir, EfiStageConstants.TermsFileName);
            string termsBackupPath = Path.Combine(stageDir, EfiStageConstants.TermsFileBackupName);
            if (File.Exists(termsBackupPath))
            {
                res.Steps.Add("restore " + termsBackupPath + " -> " + bootTerms);
                if (!dryRun)
                {
                    CopyFileVerifiedAtomic(termsBackupPath, bootTerms, Sha256File(termsBackupPath));
                    File.Delete(termsBackupPath);
                    res.Mutated = true;
                }
            }
            else if (File.Exists(bootTerms))
            {
                res.Steps.Add("remove " + bootTerms);
                if (!dryRun)
                {
                    File.Delete(bootTerms);
                    res.Mutated = true;
                }
            }
            string[] bootSiblings =
            {
                EfiStageConstants.PkEslFileName,
                EfiStageConstants.KekEslFileName,
                EfiStageConstants.DbEslFileName,
                EfiStageConstants.DbxEslFileName,
                EfiStageConstants.StageCfgFileName,
                EfiStageConstants.CoreUnlockMarkFileName,
                EfiStageConstants.StageLogFileName
            };
            for (int i = 0; i < bootSiblings.Length; i++)
            {
                string p = Path.Combine(bootDir, bootSiblings[i]);
                if (!File.Exists(p)) continue;
                res.Steps.Add("remove " + p);
                if (!dryRun)
                {
                    File.Delete(p);
                    res.Mutated = true;
                }
            }
            res.Ok = true;
            return res;
        }

        // ---- Layer 3: Secure Boot Key Enrollment (P6 only; strict order db -> KEK -> PK) -----------------------------

        public static EfiKeyEnrollmentPlan PlanKeyEnrollment(
            FirmwareSecureBootReading firmware,
            bool consentGranted,
            string bitLockerState,
            string bitLockerRequestedMode)
        {
            var plan = new EfiKeyEnrollmentPlan();
            if (firmware == null)
            {
                plan.Mode = "refused";
                plan.Refusal = "firmware Secure Boot state could not be read";
                return plan;
            }
            if (firmware.Kind == FirmwareSecureBootKind.LegacyBios)
            {
                plan.Mode = "refused";
                plan.Refusal = "legacy BIOS has no UEFI Secure Boot";
                return plan;
            }
            if (firmware.Kind == FirmwareSecureBootKind.StockNoSecureBoot)
            {
                plan.Mode = "none";
                plan.Refusal = "stock BC-250 firmware (P3/P5) has no Secure Boot; key enrollment is not available and the stage runs unsigned";
                return plan;
            }
            if (firmware.Kind == FirmwareSecureBootKind.Unknown)
            {
                plan.Mode = "refused";
                plan.Refusal = "firmware Secure Boot state is unknown: " + firmware.Detail;
                return plan;
            }
            if (firmware.Kind == FirmwareSecureBootKind.P6UserModeOtherPk)
            {
                plan.Mode = "refused";
                plan.Refusal = "firmware is in User Mode with non-project Secure Boot keys; reset to Setup Mode in firmware Setup before enrolling keys (the stage will not start with Secure Boot on and TPM is not promised)";
                return plan;
            }
            if (!consentGranted)
            {
                plan.Mode = "refused";
                plan.Refusal = "explicit user consent is required to write Secure Boot keys to firmware NVRAM";
                return plan;
            }
            var bl = PlanBitLocker(bitLockerState, bitLockerRequestedMode, EfiBitLockerChangeKind.KeyEnrollmentPcr7);
            plan.RequiresBitLockerSuspend = bl.SuspendRequired;

            if (firmware.Kind == FirmwareSecureBootKind.P6SetupMode)
            {
                plan.Allowed = true;
                plan.Mode = "setup-full";
                // Strict UEFI enrollment order: db first, then KEK (project + Microsoft), then PK last.
                plan.WriteOrder.Add("db");
                plan.WriteOrder.Add("KEK");
                plan.WriteOrder.Add("PK");
                plan.Notes.Add("KEK includes both the project key and the Microsoft KEK so Windows Update dbx updates still pass");
                plan.Notes.Add("Writing PK last transitions P6 from Setup Mode to User Mode and activates Secure Boot");
                return plan;
            }
            if (firmware.Kind == FirmwareSecureBootKind.P6UserModeProjectPk)
            {
                if (firmware.DbTrustsStageCert)
                {
                    plan.Allowed = true;
                    plan.Mode = "already-enrolled";
                    plan.RequiresBitLockerSuspend = false;
                    plan.Notes.Add("Project PK is enrolled and UEFI db already trusts the stage certificate");
                    return plan;
                }
                plan.Allowed = true;
                plan.Mode = "kek-db-append";
                plan.WriteOrder.Add("db");
                plan.Notes.Add("Appends the stage certificate to UEFI db via a KEK-signed authenticated update");
                return plan;
            }
            plan.Mode = "refused";
            plan.Refusal = "unhandled firmware Secure Boot state";
            return plan;
        }

        public static EfiActionResult ApplyKeyEnrollment(
            FirmwareSecureBootReading firmware,
            bool consentGranted,
            IDictionary<string, byte[]> keyPayloads,
            ISecureBootKeyWriter keyWriter,
            IBitLockerSuspender bitLocker,
            string bitLockerRequestedMode,
            bool dryRun)
        {
            var res = new EfiActionResult { Action = "layer3-enroll-keys", DryRun = dryRun };
            string blState = "off";
            string blErr;
            if (bitLocker != null && !ReadBitLockerState(bitLocker, out blState, out blErr))
            {
                res.Refusal = blErr;
                return res;
            }
            var plan = PlanKeyEnrollment(firmware, consentGranted, blState, bitLockerRequestedMode);
            if (!plan.Allowed)
            {
                res.Refusal = plan.Refusal;
                return res;
            }
            if (plan.Mode == "already-enrolled")
            {
                res.Steps.Add("project Secure Boot keys and stage db entry are already enrolled");
                res.Ok = true;
                return res;
            }
            if (keyPayloads == null)
            {
                res.Refusal = "missing signed Secure Boot key packages";
                return res;
            }
            foreach (var varName in plan.WriteOrder)
            {
                byte[] bytes;
                if (!keyPayloads.TryGetValue(varName, out bytes) || bytes == null || bytes.Length == 0)
                {
                    res.Refusal = "missing Secure Boot payload for variable " + varName;
                    return res;
                }
            }
            if (plan.RequiresBitLockerSuspend && bitLocker != null)
            {
                res.Steps.Add("suspend BitLocker for 1 restart before Secure Boot key enrollment (PCR 7)");
                if (!dryRun)
                {
                    if (!SuspendBitLocker(bitLocker, 1, out blErr))
                    {
                        res.Refusal = "failed to suspend BitLocker before key enrollment: " + blErr;
                        return res;
                    }
                }
            }
            foreach (var varName in plan.WriteOrder)
            {
                res.Steps.Add("enroll UEFI variable " + varName + " (" + keyPayloads[varName].Length.ToString(CultureInfo.InvariantCulture) + " bytes)");
                if (!dryRun)
                {
                    if (keyWriter == null)
                    {
                        res.Refusal = "no Secure Boot key writer configured";
                        return res;
                    }
                    string wErr;
                    bool written;
                    try
                    {
                        written = keyWriter.WriteVariable(varName, keyPayloads[varName], out wErr);
                    }
                    catch (Exception ex)
                    {
                        written = false;
                        wErr = "the key writer failed: " + ex.Message;
                    }
                    if (!written)
                    {
                        res.Refusal = "failed writing UEFI variable " + varName + ": " + wErr;
                        return res;
                    }
                    res.Mutated = true;
                }
            }
            res.Ok = true;
            return res;
        }
    }

    // Live Win32 TPM servicer witness reader: one DeviceIoControl(IOCTL_TPMSERV_GET_STATUS) call on \\.\Bc250TpmServicer.
    public sealed class NativeTpmWitnessProvider : ITpmWitnessProvider
    {
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern SafeFileHandle CreateFileW(string path, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool DeviceIoControl(SafeFileHandle device, uint ioControlCode, IntPtr inBuffer, uint inSize,
            byte[] outBuffer, uint outSize, out uint bytesReturned, IntPtr overlapped);

        public TpmWitnessReading Read()
        {
            // GENERIC_READ (0x80000000), FILE_SHARE_READ|FILE_SHARE_WRITE (3), OPEN_EXISTING (3).
            using (var h = CreateFileW(EfiStageConstants.TpmServUserPath, 0x80000000u, 3u, IntPtr.Zero, 3u, 0u, IntPtr.Zero))
            {
                if (h.IsInvalid)
                {
                    int err = Marshal.GetLastWin32Error();
                    return new TpmWitnessReading
                    {
                        Available = false,
                        Win32Error = err,
                        Error = err == 2 ? "TPM servicer device not present"
                            : err == 5 ? "access denied (requires administrator)"
                            : "open " + EfiStageConstants.TpmServUserPath + " failed (Win32 error " + err.ToString(CultureInfo.InvariantCulture) + ")"
                    };
                }
                var buf = new byte[EfiStageConstants.TpmServStatusBytes];
                uint returned;
                if (!DeviceIoControl(h, EfiStageConstants.IoctlTpmServGetStatus, IntPtr.Zero, 0u, buf, (uint)buf.Length, out returned, IntPtr.Zero))
                {
                    int err = Marshal.GetLastWin32Error();
                    return new TpmWitnessReading
                    {
                        Available = false,
                        Win32Error = err,
                        Error = "IOCTL_TPMSERV_GET_STATUS failed (Win32 error " + err.ToString(CultureInfo.InvariantCulture) + ")"
                    };
                }
                if (returned < (uint)EfiStageConstants.TpmServStatusBytes)
                    return new TpmWitnessReading { Available = false, Error = "short IOCTL_TPMSERV_GET_STATUS reply (" + returned.ToString(CultureInfo.InvariantCulture) + " bytes)" };
                return EfiStage.ParseTpmServicerStatus(buf);
            }
        }
    }

    // Live Win32 UEFI firmware variable reader (SeSystemEnvironmentPrivilege enabled around the call).
    public sealed class NativeFirmwareVariableProvider : IFirmwareVariableProvider
    {
        [StructLayout(LayoutKind.Sequential, Pack = 4)]
        struct TokenPrivilege { public uint Count; public long Luid; public uint Attributes; }

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        static extern bool LookupPrivilegeValue(string system, string name, out long luid);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool AdjustTokenPrivileges(IntPtr token, bool disableAll, ref TokenPrivilege state, uint length, out TokenPrivilege previous, out uint returned);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        static extern uint GetFirmwareEnvironmentVariableExW(string name, string guid, byte[] buffer, uint size, out uint attributes);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll")]
        static extern IntPtr GetCurrentProcess();

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);

        public FirmwareVariableResult Read(string name, string namespaceGuid)
        {
            IntPtr token = IntPtr.Zero;
            var previous = new TokenPrivilege();
            bool adjusted = false;
            int privErr = 0;
            if (!OpenProcessToken(GetCurrentProcess(), 0x28u, out token))
            {
                privErr = Marshal.GetLastWin32Error();
                token = IntPtr.Zero;
            }
            try
            {
                if (token != IntPtr.Zero)
                {
                    var p = new TokenPrivilege { Count = 1u, Attributes = 2u };
                    uint returned;
                    if (!LookupPrivilegeValue(null, "SeSystemEnvironmentPrivilege", out p.Luid))
                        privErr = Marshal.GetLastWin32Error();
                    else if (!AdjustTokenPrivileges(token, false, ref p, (uint)Marshal.SizeOf(typeof(TokenPrivilege)), out previous, out returned))
                        privErr = Marshal.GetLastWin32Error();
                    else
                    {
                        privErr = Marshal.GetLastWin32Error();
                        adjusted = (privErr == 0);
                    }
                }
                int cap = 1024;
                for (int attempt = 0; attempt < 6; attempt++)
                {
                    var buf = new byte[cap];
                    uint attrs;
                    uint got = GetFirmwareEnvironmentVariableExW(name, namespaceGuid, buf, (uint)buf.Length, out attrs);
                    if (got > 0u)
                    {
                        Array.Resize(ref buf, (int)got);
                        return new FirmwareVariableResult { Bytes = buf, Win32Error = 0, PrivilegeError = privErr };
                    }
                    int err = Marshal.GetLastWin32Error();
                    if (err == 122) // ERROR_INSUFFICIENT_BUFFER
                    {
                        cap *= 4;
                        continue;
                    }
                    return new FirmwareVariableResult { Bytes = null, Win32Error = err, PrivilegeError = privErr };
                }
                return new FirmwareVariableResult { Bytes = null, Win32Error = 122, PrivilegeError = privErr };
            }
            finally
            {
                if (adjusted && previous.Count != 0u)
                {
                    TokenPrivilege ignored;
                    uint returned;
                    AdjustTokenPrivileges(token, false, ref previous, (uint)Marshal.SizeOf(typeof(TokenPrivilege)), out ignored, out returned);
                }
                if (token != IntPtr.Zero) CloseHandle(token);
            }
        }
    }

    // Delegate-backed provider adapters for PowerShell 5.1 and host unit tests.
    public sealed class DelegateBcdRunner : IEfiBcdRunner
    {
        readonly Func<string, EfiBcdRun> _fn;
        public DelegateBcdRunner(Func<string, EfiBcdRun> fn) { _fn = fn; }
        public EfiBcdRun Run(string arguments) { return _fn(arguments); }
    }

    public sealed class DelegateFirmwareVariableProvider : IFirmwareVariableProvider
    {
        readonly Func<string, string, FirmwareVariableResult> _fn;
        public DelegateFirmwareVariableProvider(Func<string, string, FirmwareVariableResult> fn) { _fn = fn; }
        public FirmwareVariableResult Read(string name, string namespaceGuid) { return _fn(name, namespaceGuid); }
    }

    public sealed class DelegateTpmWitnessProvider : ITpmWitnessProvider
    {
        readonly Func<TpmWitnessReading> _fn;
        public DelegateTpmWitnessProvider(Func<TpmWitnessReading> fn) { _fn = fn; }
        public TpmWitnessReading Read() { return _fn(); }
    }

    public sealed class DelegateSignatureVerifier : IStageSignatureVerifier
    {
        readonly Func<string, FirmwareSecureBootReading, StageSignatureCheck> _fn;
        public DelegateSignatureVerifier(Func<string, FirmwareSecureBootReading, StageSignatureCheck> fn) { _fn = fn; }
        public StageSignatureCheck Verify(string stageFilePath, FirmwareSecureBootReading firmware) { return _fn(stageFilePath, firmware); }
    }

    // What an Authenticode reader reports about one file: whether the file carries an intact signature, and the DER
    // bytes of the signer certificate. Windows certificate trust does not matter here: UEFI db decides.
    public sealed class StageAuthenticodeReading
    {
        public bool Signed { get; set; }
        public byte[] SignerCertificateDer { get; set; }
        public string Detail { get; set; }
    }

    // Stage signature verifier with UEFI db as the trust root. The host gives the Authenticode reader (the installer
    // gives Get-AuthenticodeSignature); this class reads db through its own firmware variable provider. It keeps both
    // collaborators itself, so the reader needs no state of the code that made it. A PowerShell script block finds a
    // variable of the function that made it only while that function runs, and the verifier runs later.
    public sealed class FirmwareDbSignatureVerifier : IStageSignatureVerifier
    {
        readonly Func<string, StageAuthenticodeReading> _readSignature;
        readonly IFirmwareVariableProvider _firmwareVariables;

        public FirmwareDbSignatureVerifier(Func<string, StageAuthenticodeReading> readSignature, IFirmwareVariableProvider firmwareVariables)
        {
            _readSignature = readSignature;
            _firmwareVariables = firmwareVariables;
        }

        public StageSignatureCheck Verify(string stageFilePath, FirmwareSecureBootReading firmware)
        {
            var chk = new StageSignatureCheck();
            if (_readSignature == null)
            {
                chk.Detail = "no Authenticode reader is available";
                return chk;
            }
            if (_firmwareVariables == null)
            {
                chk.Detail = "no UEFI variable provider is available to read db";
                return chk;
            }
            StageAuthenticodeReading sig;
            try
            {
                sig = _readSignature(stageFilePath);
            }
            catch (Exception ex)
            {
                chk.Detail = "the Authenticode signature could not be read: " + ex.Message;
                return chk;
            }
            if (sig == null)
            {
                chk.Detail = "the Authenticode reader gave no result";
                return chk;
            }
            byte[] der = sig.SignerCertificateDer;
            bool hasCertificate = der != null && der.Length > 0;
            if (hasCertificate) chk.SignerSha256 = EfiStage.Sha256Bytes(der);
            chk.Signed = sig.Signed && hasCertificate;
            if (!chk.Signed)
            {
                chk.Detail = string.IsNullOrEmpty(sig.Detail) ? "stage image has no Authenticode signature" : sig.Detail;
                return chk;
            }
            string signer = "signed by " + chk.SignerSha256.Substring(0, 12);
            FirmwareVariableResult db;
            try
            {
                db = _firmwareVariables.Read("db", EfiStageConstants.EfiImageSecurityDatabaseGuid);
            }
            catch (Exception ex)
            {
                chk.Detail = signer + ", UEFI db could not be read: " + ex.Message;
                return chk;
            }
            if (db == null || db.Bytes == null)
            {
                // A read that failed (no privilege, no UEFI, no db variable) says nothing about the certificate.
                chk.Detail = signer + ", UEFI db could not be read (" +
                    (db == null ? "no result" : "Win32 error " + db.Win32Error.ToString(CultureInfo.InvariantCulture)) + ")";
                return chk;
            }
            chk.TrustedByDb = EfiStage.BytesContainPattern(db.Bytes, der);
            chk.Detail = signer + (chk.TrustedByDb ? ", certificate present in UEFI db" : ", certificate NOT found in UEFI db");
            return chk;
        }
    }

    public sealed class DelegateKeyWriter : ISecureBootKeyWriter
    {
        readonly Func<string, byte[], string> _fn;
        // Return null or empty string on success, else error message.
        public DelegateKeyWriter(Func<string, byte[], string> fn) { _fn = fn; }
        public bool WriteVariable(string variableName, byte[] signedPayload, out string error)
        {
            error = _fn(variableName, signedPayload);
            return string.IsNullOrEmpty(error);
        }
    }

    public sealed class DelegateBitLockerSuspender : IBitLockerSuspender
    {
        readonly Func<string> _read;
        readonly Func<int, string> _suspend;
        public DelegateBitLockerSuspender(Func<string> read, Func<int, string> suspend) { _read = read; _suspend = suspend; }
        public string ReadState() { return _read(); }
        public bool Suspend(int rebootCount, out string error)
        {
            error = _suspend(rebootCount);
            return string.IsNullOrEmpty(error);
        }
    }
}
