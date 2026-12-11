// Shared Nagi USB Windows 11 installer builder library (docs/design/nagi-usb-installer.md).
//
// Compiled with Add-Type by Windows PowerShell 5.1 (C# 5) and directly by the Control App build (/warnaserror+).
// Pure ASCII and C# 5 syntax only. Reuses AmdgpuWddm.EfiStage, EfiStagePayload, EfiStageOptions, and
// EfiStageConstants from tools/release/installer/EfiStage.cs with zero duplication.
//
// Single supported trust policy: Nagi EFI + Secure Boot + Custom Kernel Signers (CKS) + TPM 2.0 + 8C/16T + IOMMU
// for Windows 11 Pro / Enterprise / Education / Pro for Workstations / IoT Enterprise (24H2 or newer).
// Windows Test Mode and Windows 11 Home editions are refused.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography.Pkcs;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.RegularExpressions;

namespace AmdgpuWddm
{
    public enum NagiUsbImageKind
    {
        None = 0,
        Wim = 1,
        Esd = 2,
        Swm = 3
    }

    public enum NagiUsbImageCopyMode
    {
        None = 0,
        DirectCopy = 1,
        SplitWim = 2,
        ExportAndSplitEsd = 3,
        CopySplitSwm = 4
    }

    public static class NagiUsbConstants
    {
        public const ulong GiB = 1024UL * 1024UL * 1024UL;
        public const ulong TiB = 1024UL * GiB;
        public const ulong MinDiskBytes = 12UL * GiB;
        public const ulong MaxFat32PartitionBytes = 32UL * GiB;
        public const ulong DefaultMaxUsbBytes = 2UL * TiB;
        public const ulong Fat32MaxFileBytes = 4294967295UL;
        public const int SwmSplitChunkMb = 3800;
        public const int MinDbxEslBytes = 76;
        public const int MinSupportedBuild = 26100;
        public const byte MbrFat32LbaType = 0x0C;

        public const string DefaultCksPolicyFileName = "{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip";
        public const string UsbPayloadRelDir = "nagi-usb";
        public const string UsbEfiPayloadRelDir = @"nagi-usb\efi";
        public const string UsbDriverSetupRelDir = @"nagi-usb\amdgpu-wddm-setup";
        public const string UsbManifestFileName = "nagi-usb.json";
        public const string UsbWinPeExeFileName = "nagi-winpe.exe";
        public const string UsbWinPeLauncherFileName = "winpe-launch.cmd";
        public const string AutounattendFileName = "autounattend.xml";
        public const string UsbVolumeLabel = "NAGI_WIN11";

        public const string CksHomeRefusalMessage =
            "Microsoft Custom Kernel Signers (CKS) requires Windows 11 Pro, Enterprise, Education, " +
            "Pro for Workstations, or IoT Enterprise (24H2 or newer). Windows 11 Home is not supported.";

        public static readonly Guid EfiCertX509Guid = new Guid("A5C059A1-94E4-4AA7-87B5-AB155C2BF072");
        public static readonly Guid EfiCertSha256Guid = new Guid("C1C41626-504C-4092-ACA9-41F936934328");
    }

    public sealed class NagiUsbDiskInfo
    {
        public int DiskNumber { get; set; }
        public string FriendlyName { get; set; }
        public string BusType { get; set; }
        public ulong SizeBytes { get; set; }
        public string UniqueId { get; set; }
        public string SerialNumber { get; set; }
        public string PartitionStyle { get; set; }
        public bool IsSystem { get; set; }
        public bool IsBoot { get; set; }
        public bool IsOsDisk { get; set; }
        public bool IsReadOnly { get; set; }
        public bool IsOffline { get; set; }

        public NagiUsbDiskInfo()
        {
            DiskNumber = -1;
        }

        public string FormatLabel()
        {
            var sb = new StringBuilder();
            if (DiskNumber >= 0) sb.Append("Disk ").Append(DiskNumber.ToString(CultureInfo.InvariantCulture));
            else sb.Append("Disk");
            if (!string.IsNullOrWhiteSpace(FriendlyName)) sb.Append(" - ").Append(FriendlyName.Trim());
            var tags = new List<string>();
            if (SizeBytes > 0UL)
            {
                double gb = SizeBytes / (1024.0 * 1024.0 * 1024.0);
                tags.Add(gb >= 100.0
                    ? Math.Round(gb).ToString(CultureInfo.InvariantCulture) + " GB"
                    : gb.ToString("0.0", CultureInfo.InvariantCulture) + " GB");
            }
            if (!string.IsNullOrWhiteSpace(BusType)) tags.Add(BusType.Trim());
            if (tags.Count > 0) sb.Append(" (").Append(string.Join(", ", tags.ToArray())).Append(')');
            return sb.ToString();
        }
    }

    public sealed class NagiUsbDiskValidation
    {
        public bool Ok { get; set; }
        public string Refusal { get; set; }
        public ulong Fat32PartitionBytes { get; set; }
    }

    public static class NagiUsbDiskPolicy
    {
        public static ulong ComputeFat32PartitionBytes(ulong diskSizeBytes)
        {
            return diskSizeBytes <= NagiUsbConstants.MaxFat32PartitionBytes
                ? diskSizeBytes
                : NagiUsbConstants.MaxFat32PartitionBytes;
        }

        public static NagiUsbDiskValidation ValidateTarget(NagiUsbDiskInfo disk, bool allowLargeUsb)
        {
            var res = new NagiUsbDiskValidation();
            if (disk == null)
            {
                res.Refusal = "no target disk selected";
                return res;
            }
            if (disk.DiskNumber < 0)
            {
                res.Refusal = "invalid physical disk number";
                return res;
            }
            if (disk.IsSystem || disk.IsBoot || disk.IsOsDisk)
            {
                res.Refusal = "refusing system, boot, or running OS disk (Disk " +
                    disk.DiskNumber.ToString(CultureInfo.InvariantCulture) + ")";
                return res;
            }
            if (!string.Equals(disk.BusType, "USB", StringComparison.OrdinalIgnoreCase))
            {
                res.Refusal = "target disk BusType must be USB (found '" + (disk.BusType ?? "unknown") + "')";
                return res;
            }
            if (disk.IsReadOnly)
            {
                res.Refusal = "target USB disk is read-only";
                return res;
            }
            if (disk.SizeBytes < NagiUsbConstants.MinDiskBytes)
            {
                res.Refusal = "target USB disk is smaller than 12 GiB";
                return res;
            }
            if (disk.SizeBytes > NagiUsbConstants.DefaultMaxUsbBytes && !allowLargeUsb)
            {
                res.Refusal = "target USB disk exceeds 2 TiB safety limit (pass -AllowLargeUsb to override)";
                return res;
            }
            res.Ok = true;
            res.Fat32PartitionBytes = ComputeFat32PartitionBytes(disk.SizeBytes);
            return res;
        }

        // TOCTOU identity guard: re-verify disk identity immediately before Clear-Disk.
        public static bool VerifyDiskUnchanged(NagiUsbDiskInfo expected, NagiUsbDiskInfo current, out string mismatch)
        {
            mismatch = null;
            if (expected == null || current == null)
            {
                mismatch = "disk identity snapshot is missing";
                return false;
            }
            if (expected.DiskNumber != current.DiskNumber)
            {
                mismatch = "disk number changed from " + expected.DiskNumber.ToString(CultureInfo.InvariantCulture) +
                    " to " + current.DiskNumber.ToString(CultureInfo.InvariantCulture);
                return false;
            }
            if (!string.Equals(expected.BusType ?? "", current.BusType ?? "", StringComparison.OrdinalIgnoreCase))
            {
                mismatch = "disk BusType changed from '" + (expected.BusType ?? "") + "' to '" + (current.BusType ?? "") + "'";
                return false;
            }
            if (expected.SizeBytes != current.SizeBytes)
            {
                mismatch = "disk size changed from " + expected.SizeBytes.ToString(CultureInfo.InvariantCulture) +
                    " to " + current.SizeBytes.ToString(CultureInfo.InvariantCulture);
                return false;
            }
            if (!string.Equals((expected.FriendlyName ?? "").Trim(), (current.FriendlyName ?? "").Trim(), StringComparison.OrdinalIgnoreCase))
            {
                mismatch = "disk FriendlyName changed";
                return false;
            }
            if (!string.Equals((expected.UniqueId ?? "").Trim(), (current.UniqueId ?? "").Trim(), StringComparison.OrdinalIgnoreCase))
            {
                mismatch = "disk UniqueId changed";
                return false;
            }
            if (!string.Equals((expected.SerialNumber ?? "").Trim(), (current.SerialNumber ?? "").Trim(), StringComparison.OrdinalIgnoreCase))
            {
                mismatch = "disk SerialNumber changed";
                return false;
            }
            if (current.IsSystem || current.IsBoot || current.IsOsDisk || current.IsReadOnly)
            {
                mismatch = "disk became system, boot, OS, or read-only before erase";
                return false;
            }
            return true;
        }
    }

    public sealed class NagiUsbBootloaderTrustResult
    {
        public bool Signed { get; set; }
        public bool TrustedByDb { get; set; }
        public string MatchedCertSha256 { get; set; }
        public List<string> ChainCertSha256 { get; set; }
        public int DbCertificateCount { get; set; }
        public string Detail { get; set; }

        public NagiUsbBootloaderTrustResult()
        {
            ChainCertSha256 = new List<string>();
        }
    }

    // Parses UEFI EFI_SIGNATURE_LIST (EFI_CERT_X509_GUID) buffers and verifies Authenticode signers against db.esl.
    public static class NagiUsbEslReader
    {
        const int EslHeaderBytes = 28;
        const int GuidBytes = 16;

        public static List<byte[]> ExtractX509Certificates(byte[] eslBytes)
        {
            var certs = new List<byte[]>();
            if (eslBytes == null || eslBytes.Length < EslHeaderBytes) return certs;

            int offset = 0;
            while (offset + EslHeaderBytes <= eslBytes.Length)
            {
                byte[] guidBuf = new byte[GuidBytes];
                Array.Copy(eslBytes, offset, guidBuf, 0, GuidBytes);
                var sigType = new Guid(guidBuf);

                uint listSize = BitConverter.ToUInt32(eslBytes, offset + 16);
                uint headerSize = BitConverter.ToUInt32(eslBytes, offset + 20);
                uint sigSize = BitConverter.ToUInt32(eslBytes, offset + 24);

                if (listSize < (uint)EslHeaderBytes) break;
                long listEndLong = (long)offset + (long)listSize;
                if (listEndLong > eslBytes.Length) break;
                int listEnd = (int)listEndLong;

                long dataStartLong = (long)offset + EslHeaderBytes + (long)headerSize;
                if (dataStartLong > listEnd) break;

                if (sigType == NagiUsbConstants.EfiCertX509Guid && sigSize > (uint)GuidBytes)
                {
                    int entryOffset = (int)dataStartLong;
                    int sigSizeInt = (int)sigSize;
                    while (entryOffset + sigSizeInt <= listEnd)
                    {
                        int certLen = sigSizeInt - GuidBytes;
                        byte[] certDer = new byte[certLen];
                        Array.Copy(eslBytes, entryOffset + GuidBytes, certDer, 0, certLen);
                        certs.Add(certDer);
                        entryOffset += sigSizeInt;
                    }
                }

                offset = listEnd;
            }
            return certs;
        }

        public static List<string> ExtractCertificateThumbprints(byte[] eslBytes)
        {
            var hashes = new List<string>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var certs = ExtractX509Certificates(eslBytes);
            for (int i = 0; i < certs.Count; i++)
            {
                string sha = EfiStage.Sha256Bytes(certs[i]);
                if (!string.IsNullOrEmpty(sha) && seen.Add(sha))
                {
                    hashes.Add(sha);
                }
            }
            return hashes;
        }

        // Builds a minimal single-entry EFI_SIGNATURE_LIST (EFI_CERT_X509_GUID) from one X.509 DER certificate.
        public static byte[] BuildX509Esl(byte[] certDer, Guid ownerGuid)
        {
            if (certDer == null || certDer.Length == 0)
                throw new ArgumentException("certificate bytes must not be empty");
            uint sigSize = (uint)(GuidBytes + certDer.Length);
            uint listSize = (uint)EslHeaderBytes + sigSize;
            byte[] buf = new byte[listSize];
            Array.Copy(NagiUsbConstants.EfiCertX509Guid.ToByteArray(), 0, buf, 0, GuidBytes);
            Array.Copy(BitConverter.GetBytes(listSize), 0, buf, 16, 4);
            Array.Copy(BitConverter.GetBytes(0u), 0, buf, 20, 4);
            Array.Copy(BitConverter.GetBytes(sigSize), 0, buf, 24, 4);
            Array.Copy(ownerGuid.ToByteArray(), 0, buf, EslHeaderBytes, GuidBytes);
            Array.Copy(certDer, 0, buf, EslHeaderBytes + GuidBytes, certDer.Length);
            return buf;
        }

        // Extracts all X.509 certificates embedded in a PE file's Authenticode WIN_CERTIFICATE PKCS#7 blob.
        public static List<byte[]> ExtractPeAuthenticodeCertificates(string peFilePath, out string detail)
        {
            detail = null;
            var result = new List<byte[]>();
            if (string.IsNullOrEmpty(peFilePath) || !File.Exists(peFilePath))
            {
                detail = "PE file not found";
                return result;
            }

            byte[] pe = File.ReadAllBytes(peFilePath);
            byte[] pkcs7 = TryReadPeSecurityPkcs7(pe);
            if (pkcs7 != null && pkcs7.Length > 0)
            {
                try
                {
                    var cms = new SignedCms();
                    cms.Decode(pkcs7);
                    var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                    for (int i = 0; i < cms.Certificates.Count; i++)
                    {
                        byte[] der = cms.Certificates[i].RawData;
                        string sha = EfiStage.Sha256Bytes(der);
                        if (der != null && der.Length > 0 && seen.Add(sha))
                        {
                            result.Add(der);
                        }
                    }
                    if (result.Count > 0)
                    {
                        detail = "extracted " + result.Count.ToString(CultureInfo.InvariantCulture) + " Authenticode certificate(s)";
                        return result;
                    }
                }
                catch (Exception ex)
                {
                    detail = "PKCS#7 decode failed: " + ex.Message;
                }
            }

            // Fallback to Win32 leaf signer extraction when PKCS#7 blob is unavailable.
            try
            {
                using (var cert = new X509Certificate2(X509Certificate.CreateFromSignedFile(peFilePath)))
                {
                    if (cert.RawData != null && cert.RawData.Length > 0)
                    {
                        result.Add(cert.RawData);
                        detail = "extracted leaf Authenticode certificate";
                        return result;
                    }
                }
            }
            catch (Exception ex)
            {
                if (string.IsNullOrEmpty(detail))
                    detail = "unsigned or unreadable Authenticode signature: " + ex.Message;
            }

            if (string.IsNullOrEmpty(detail)) detail = "no Authenticode signature found";
            return result;
        }

        static byte[] TryReadPeSecurityPkcs7(byte[] pe)
        {
            if (pe == null || pe.Length < 0x40) return null;
            if (pe[0] != (byte)'M' || pe[1] != (byte)'Z') return null;
            int eLfanew = BitConverter.ToInt32(pe, 0x3C);
            if (eLfanew < 0 || eLfanew + 24 > pe.Length) return null;
            if (pe[eLfanew] != (byte)'P' || pe[eLfanew + 1] != (byte)'E' || pe[eLfanew + 2] != 0 || pe[eLfanew + 3] != 0)
                return null;
            int optOffset = eLfanew + 24;
            if (optOffset + 2 > pe.Length) return null;
            ushort magic = BitConverter.ToUInt16(pe, optOffset);
            int ddOffset;
            if (magic == 0x20B) ddOffset = optOffset + 112;       // PE32+
            else if (magic == 0x10B) ddOffset = optOffset + 96;   // PE32
            else return null;

            // IMAGE_DIRECTORY_ENTRY_SECURITY is index 4 (offset + 4*8 = +32).
            int secEntryOffset = ddOffset + 32;
            if (secEntryOffset + 8 > pe.Length) return null;
            uint certTableOffset = BitConverter.ToUInt32(pe, secEntryOffset);
            uint certTableSize = BitConverter.ToUInt32(pe, secEntryOffset + 4);
            if (certTableOffset == 0u || certTableSize < 8u) return null;
            if ((ulong)certTableOffset + (ulong)certTableSize > (ulong)pe.Length) return null;

            // WIN_CERTIFICATE: uint32 dwLength, uint16 wRevision, uint16 wCertificateType (2 = PKCS_SIGNED_DATA).
            uint offset = certTableOffset;
            uint end = certTableOffset + certTableSize;
            while (offset + 8u <= end)
            {
                uint dwLength = BitConverter.ToUInt32(pe, (int)offset);
                ushort wCertType = BitConverter.ToUInt16(pe, (int)(offset + 6u));
                if (dwLength < 8u || offset + dwLength > end) break;
                if (wCertType == 2)
                {
                    int blobLen = (int)(dwLength - 8u);
                    byte[] blob = new byte[blobLen];
                    Array.Copy(pe, (int)(offset + 8u), blob, 0, blobLen);
                    return blob;
                }
                uint step = (dwLength + 7u) & ~7u;
                if (step == 0u) break;
                offset += step;
            }
            return null;
        }

        // Verifies that the provided certificate chain (leaf + optional intermediates) matches or chains cryptographically
        // to an X.509 certificate present in db.esl.
        public static NagiUsbBootloaderTrustResult VerifyCertificatesTrustedByDb(IList<byte[]> chainCertsDer, byte[] dbEslBytes)
        {
            var res = new NagiUsbBootloaderTrustResult();
            var dbCerts = ExtractX509Certificates(dbEslBytes);
            res.DbCertificateCount = dbCerts.Count;
            if (dbCerts.Count == 0)
            {
                res.Detail = "db.esl contains no X.509 certificates";
                return res;
            }
            if (chainCertsDer == null || chainCertsDer.Count == 0)
            {
                res.Detail = "bootloader has no Authenticode signer certificates";
                return res;
            }

            res.Signed = true;
            var dbThumbprints = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var dbX509 = new List<X509Certificate2>();
            try
            {
                for (int i = 0; i < dbCerts.Count; i++)
                {
                    string h = EfiStage.Sha256Bytes(dbCerts[i]);
                    if (!string.IsNullOrEmpty(h)) dbThumbprints.Add(h);
                    try { dbX509.Add(new X509Certificate2(dbCerts[i])); }
                    catch (Exception) { }
                }

                // 1. Direct match: any certificate in the PE Authenticode chain appears verbatim in db.esl.
                var chainX509 = new List<X509Certificate2>();
                try
                {
                    for (int i = 0; i < chainCertsDer.Count; i++)
                    {
                        byte[] der = chainCertsDer[i];
                        if (der == null || der.Length == 0) continue;
                        string sha = EfiStage.Sha256Bytes(der);
                        res.ChainCertSha256.Add(sha);
                        if (dbThumbprints.Contains(sha))
                        {
                            res.TrustedByDb = true;
                            res.MatchedCertSha256 = sha;
                            res.Detail = "bootloader certificate matches db.esl (" + sha.Substring(0, 12) + ")";
                            return res;
                        }
                        try { chainX509.Add(new X509Certificate2(der)); }
                        catch (Exception) { }
                    }

                    // 2. Cryptographic chain build against db.esl certificates as extra anchors (e.g. Microsoft UEFI CA in db.esl).
                    for (int i = 0; i < chainX509.Count; i++)
                    {
                        using (var chain = new X509Chain())
                        {
                            chain.ChainPolicy.RevocationMode = X509RevocationMode.NoCheck;
                            chain.ChainPolicy.VerificationFlags =
                                X509VerificationFlags.AllowUnknownCertificateAuthority |
                                X509VerificationFlags.IgnoreNotTimeValid |
                                X509VerificationFlags.IgnoreWrongUsage;
                            for (int j = 0; j < chainX509.Count; j++) chain.ChainPolicy.ExtraStore.Add(chainX509[j]);
                            for (int j = 0; j < dbX509.Count; j++) chain.ChainPolicy.ExtraStore.Add(dbX509[j]);
                            chain.Build(chainX509[i]);
                            for (int k = 0; k < chain.ChainElements.Count; k++)
                            {
                                var el = chain.ChainElements[k];
                                if (el == null || el.Certificate == null || el.Certificate.RawData == null) continue;
                                string elSha = EfiStage.Sha256Bytes(el.Certificate.RawData);
                                if (dbThumbprints.Contains(elSha))
                                {
                                    // Verify no cryptographic signature corruption on chain elements.
                                    bool sigError = false;
                                    for (int s = 0; s < chain.ChainStatus.Length; s++)
                                    {
                                        if (chain.ChainStatus[s].Status == X509ChainStatusFlags.NotSignatureValid)
                                        {
                                            sigError = true;
                                            break;
                                        }
                                    }
                                    if (!sigError)
                                    {
                                        res.TrustedByDb = true;
                                        res.MatchedCertSha256 = elSha;
                                        res.Detail = "bootloader signer chains to db.esl CA (" + elSha.Substring(0, 12) + ")";
                                        return res;
                                    }
                                }
                            }
                        }
                    }
                }
                finally
                {
                    for (int i = 0; i < chainX509.Count; i++) chainX509[i].Dispose();
                }
            }
            finally
            {
                for (int i = 0; i < dbX509.Count; i++) dbX509[i].Dispose();
            }

            res.Detail = "bootloader signer chain does not match any certificate in db.esl";
            return res;
        }

        public static NagiUsbBootloaderTrustResult VerifyBootloaderTrustedByDb(string bootEfiPath, byte[] dbEslBytes)
        {
            string extractDetail;
            var certs = ExtractPeAuthenticodeCertificates(bootEfiPath, out extractDetail);
            if (certs.Count == 0)
            {
                return new NagiUsbBootloaderTrustResult
                {
                    Signed = false,
                    TrustedByDb = false,
                    DbCertificateCount = ExtractX509Certificates(dbEslBytes).Count,
                    Detail = extractDetail ?? "bootloader is unsigned or unreadable"
                };
            }
            return VerifyCertificatesTrustedByDb(certs, dbEslBytes);
        }
    }

    public sealed class NagiUsbEditionInfo
    {
        public int Index { get; set; }
        public string Name { get; set; }
        public string Description { get; set; }
        public string Version { get; set; }
        public int BuildNumber { get; set; }
        public bool CksSupported { get; set; }
        public string RefusalReason { get; set; }
    }

    // Edition policy: Windows 11 Pro / Enterprise / Education / Pro for Workstations / IoT Enterprise (24H2+).
    // Refuses Windows 11 Home (Core / CoreSingleLanguage / CoreN) because Microsoft CKS requires Pro/Enterprise 24H2+.
    public static class NagiUsbEditionPolicy
    {
        static readonly Regex BuildRegex = new Regex(@"^\s*\d+\.\d+\.(\d+)(?:\.\d+)?\s*$");

        static readonly string[] RefusedHomeTokens =
        {
            "home", "core", "coresinglelanguage", "coren", "corecountryspecific"
        };

        static readonly string[] SupportedEditionTokens =
        {
            "pro", "professional", "enterprise", "education", "workstation", "iot enterprise", "iotenterprise"
        };

        public static int ParseBuildNumber(string versionText)
        {
            if (string.IsNullOrWhiteSpace(versionText)) return 0;
            var m = BuildRegex.Match(versionText);
            if (!m.Success) return 0;
            int build;
            return int.TryParse(m.Groups[1].Value, NumberStyles.None, CultureInfo.InvariantCulture, out build) ? build : 0;
        }

        public static bool IsCksSupportedEdition(string editionName)
        {
            string ignored;
            return EvaluateEdition(editionName, 0, out ignored);
        }

        public static bool EvaluateEdition(string editionName, int buildNumber, out string refusalReason)
        {
            refusalReason = null;
            if (string.IsNullOrWhiteSpace(editionName))
            {
                refusalReason = "edition name is empty";
                return false;
            }
            string norm = editionName.Trim().ToLowerInvariant();
            string[] words = Regex.Split(norm, @"[^a-z0-9]+");

            // Refuse Home / Core variants unconditionally.
            for (int i = 0; i < words.Length; i++)
            {
                string w = words[i];
                if (string.IsNullOrEmpty(w)) continue;
                for (int j = 0; j < RefusedHomeTokens.Length; j++)
                {
                    if (string.Equals(w, RefusedHomeTokens[j], StringComparison.Ordinal))
                    {
                        refusalReason = NagiUsbConstants.CksHomeRefusalMessage;
                        return false;
                    }
                }
            }

            // Require Windows 11 24H2+ (build >= 26100) when a build number is known.
            if (buildNumber > 0 && buildNumber < NagiUsbConstants.MinSupportedBuild)
            {
                refusalReason = "Windows build " + buildNumber.ToString(CultureInfo.InvariantCulture) +
                    " is older than Windows 11 24H2 (build 26100). " + NagiUsbConstants.CksHomeRefusalMessage;
                return false;
            }

            bool matched = false;
            if (norm.IndexOf("pro for workstations", StringComparison.Ordinal) >= 0 ||
                norm.IndexOf("iot enterprise", StringComparison.Ordinal) >= 0 ||
                norm.IndexOf("professionalworkstation", StringComparison.Ordinal) >= 0 ||
                norm.IndexOf("iotenterprise", StringComparison.Ordinal) >= 0 ||
                norm.IndexOf("professionaleducation", StringComparison.Ordinal) >= 0)
            {
                matched = true;
            }
            else
            {
                for (int i = 0; i < words.Length && !matched; i++)
                {
                    string w = words[i];
                    if (string.IsNullOrEmpty(w)) continue;
                    for (int j = 0; j < SupportedEditionTokens.Length; j++)
                    {
                        if (string.Equals(w, SupportedEditionTokens[j], StringComparison.Ordinal) ||
                            w.StartsWith("enterprise", StringComparison.Ordinal) ||
                            w.StartsWith("professional", StringComparison.Ordinal))
                        {
                            matched = true;
                            break;
                        }
                    }
                }
            }

            if (!matched)
            {
                refusalReason = "edition '" + editionName.Trim() + "' is not eligible. " + NagiUsbConstants.CksHomeRefusalMessage;
                return false;
            }
            return true;
        }
    }

    public sealed class NagiUsbIsoInfo
    {
        public string IsoPath { get; set; }
        public string BootEfiPath { get; set; }
        public string InstallImagePath { get; set; }
        public NagiUsbImageKind InstallImageKind { get; set; }
        public ulong InstallImageBytes { get; set; }
        public List<string> PreSplitSwmFiles { get; set; }
        public List<NagiUsbEditionInfo> Editions { get; set; }
        public bool BootloaderTrustChecked { get; set; }
        public bool BootloaderTrustedByDb { get; set; }
        public string BootloaderSignerSha256 { get; set; }
        public string BootloaderTrustDetail { get; set; }

        public NagiUsbIsoInfo()
        {
            PreSplitSwmFiles = new List<string>();
            Editions = new List<NagiUsbEditionInfo>();
        }
    }

    public sealed class NagiUsbBuildPlan
    {
        public bool Ok { get; set; }
        public string Refusal { get; set; }
        public NagiUsbDiskInfo Disk { get; set; }
        public ulong Fat32PartitionBytes { get; set; }
        public NagiUsbImageCopyMode ImageCopyMode { get; set; }
        public int SplitChunkMb { get; set; }
        public string UsbStageCfgText { get; set; }
        public string NvmeStageCfgText { get; set; }
        public string NvmeStageMetadataJson { get; set; }
        public string AutounattendXml { get; set; }
        public string ManifestJson { get; set; }
        public string CksPolicyFileName { get; set; }
        public List<NagiUsbEditionInfo> SupportedEditions { get; set; }
        public List<NagiUsbEditionInfo> RefusedEditions { get; set; }
        public List<string> Steps { get; set; }

        public NagiUsbBuildPlan()
        {
            SupportedEditions = new List<NagiUsbEditionInfo>();
            RefusedEditions = new List<NagiUsbEditionInfo>();
            Steps = new List<string>();
        }
    }

    public static class NagiUsbPlanner
    {
        // USB boot configuration: unlock=0 avoids F11 warm-reset discarding one-time USB boot;
        // tpm=0 because stock WinPE has no tpmserv.
        public static EfiStageOptions CreateUsbStageOptions()
        {
            return new EfiStageOptions
            {
                CoreUnlock = false,
                PreOsTpm = false,
                Acpi = true,
                Iommu = true,
                SbMode = "enforce",
                SbWindows = "1",
                ResetMethod = "warm",
                LogMode = "1"
            };
        }

        // Permanent NVMe configuration staged by nagi-winpe.exe before Boot #1.
        public static EfiStageOptions CreateNvmeStageOptions()
        {
            return new EfiStageOptions
            {
                CoreUnlock = true,
                PreOsTpm = true,
                Acpi = true,
                Iommu = true,
                SbMode = "enforce",
                SbWindows = "1",
                ResetMethod = "warm",
                LogMode = "1"
            };
        }

        public static string BuildUsbStageCfgText()
        {
            return CreateUsbStageOptions().ToStageCfgText("ui.timeout_ms=1500\n");
        }

        public static string BuildNvmeStageCfgText()
        {
            return CreateNvmeStageOptions().ToStageCfgText(null);
        }

        public static string BuildAutounattendXml()
        {
            var sb = new StringBuilder();
            sb.Append("<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n");
            sb.Append("<unattend xmlns=\"urn:schemas-microsoft-com:unattend\">\r\n");
            sb.Append("  <settings pass=\"windowsPE\">\r\n");
            sb.Append("    <component name=\"Microsoft-Windows-Setup\" processorArchitecture=\"amd64\" publicKeyToken=\"31bf3856ad364e35\" language=\"neutral\" versionScope=\"nonSxS\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\">\r\n");
            sb.Append("      <RunSynchronous>\r\n");
            sb.Append("        <RunSynchronousCommand wcm:action=\"add\">\r\n");
            sb.Append("          <Order>1</Order>\r\n");
            sb.Append("          <Description>Nagi WinPE Deployer</Description>\r\n");
            sb.Append("          <Path>cmd.exe /c for %d in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do @if exist %d:\\nagi-usb\\winpe-launch.cmd call %d:\\nagi-usb\\winpe-launch.cmd %d:</Path>\r\n");
            sb.Append("        </RunSynchronousCommand>\r\n");
            sb.Append("      </RunSynchronous>\r\n");
            sb.Append("    </component>\r\n");
            sb.Append("  </settings>\r\n");
            sb.Append("</unattend>\r\n");
            return sb.ToString();
        }

        public static bool PlanImageCopy(NagiUsbIsoInfo iso, out NagiUsbImageCopyMode mode, out string refusal)
        {
            mode = NagiUsbImageCopyMode.None;
            refusal = null;
            if (iso == null || iso.InstallImageKind == NagiUsbImageKind.None)
            {
                refusal = "ISO contains no sources\\install.wim, install.esd, or install.swm";
                return false;
            }
            if (iso.InstallImageKind == NagiUsbImageKind.Swm)
            {
                if (iso.PreSplitSwmFiles == null || iso.PreSplitSwmFiles.Count == 0)
                {
                    refusal = "pre-split install.swm list is empty";
                    return false;
                }
                mode = NagiUsbImageCopyMode.CopySplitSwm;
                return true;
            }
            if (iso.InstallImageBytes == 0UL)
            {
                refusal = "install image size is zero";
                return false;
            }
            if (iso.InstallImageBytes <= NagiUsbConstants.Fat32MaxFileBytes)
            {
                mode = NagiUsbImageCopyMode.DirectCopy;
                return true;
            }
            if (iso.InstallImageKind == NagiUsbImageKind.Wim)
            {
                mode = NagiUsbImageCopyMode.SplitWim;
                return true;
            }
            if (iso.InstallImageKind == NagiUsbImageKind.Esd)
            {
                mode = NagiUsbImageCopyMode.ExportAndSplitEsd;
                return true;
            }
            refusal = "unsupported install image kind";
            return false;
        }

        public static bool ValidateEfiPayload(EfiStagePayload payload, out string refusal)
        {
            refusal = null;
            if (payload == null)
            {
                refusal = "EFI stage payload is missing";
                return false;
            }
            if (string.IsNullOrEmpty(payload.StageFilePath) || !File.Exists(payload.StageFilePath))
            {
                refusal = "bc250-stage.efi is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.PkEslPath) || !File.Exists(payload.PkEslPath))
            {
                refusal = "pk.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.KekEslPath) || !File.Exists(payload.KekEslPath))
            {
                refusal = "kek.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.DbEslPath) || !File.Exists(payload.DbEslPath))
            {
                refusal = "db.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.DbxEslPath) || !File.Exists(payload.DbxEslPath))
            {
                refusal = "dbx.esl is missing from the EFI kit";
                return false;
            }
            var dbxInfo = new FileInfo(payload.DbxEslPath);
            if (dbxInfo.Length < NagiUsbConstants.MinDbxEslBytes)
            {
                refusal = "dbx.esl is smaller than 76 bytes (BD-386 non-empty invariant violated)";
                return false;
            }
            byte[] dbBytes = File.ReadAllBytes(payload.DbEslPath);
            if (NagiUsbEslReader.ExtractCertificateThumbprints(dbBytes).Count == 0)
            {
                refusal = "db.esl contains no valid EFI_CERT_X509_GUID certificates";
                return false;
            }
            if (string.IsNullOrEmpty(payload.CksPolicyPath) || !File.Exists(payload.CksPolicyPath))
            {
                refusal = "signed Custom Kernel Signers policy (.cip) is missing from the EFI kit";
                return false;
            }
            string cksName = string.IsNullOrEmpty(payload.CksPolicyFileName)
                ? Path.GetFileName(payload.CksPolicyPath)
                : payload.CksPolicyFileName;
            if (!EfiStage.IsValidCksPolicyFileName(cksName))
            {
                refusal = "invalid CKS policy filename (expected {GUID}.cip): " + (cksName ?? "");
                return false;
            }
            string usbOptErr = CreateUsbStageOptions().Validate(true, true);
            if (usbOptErr != null) { refusal = usbOptErr; return false; }
            string nvmeOptErr = CreateNvmeStageOptions().Validate(true, true);
            if (nvmeOptErr != null) { refusal = nvmeOptErr; return false; }
            return true;
        }

        static string JsonEscape(string value)
        {
            if (value == null) return "";
            return value.Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\r", "").Replace("\n", "\\n");
        }

        public static string BuildManifestJson(EfiStagePayload payload, string nvmeStageCfgText, string nvmeStageMetaJson)
        {
            string cksName = string.IsNullOrEmpty(payload.CksPolicyFileName)
                ? Path.GetFileName(payload.CksPolicyPath)
                : payload.CksPolicyFileName;

            var entries = new List<string[]>();
            entries.Add(new[] { EfiStageConstants.StageFileName, EfiStage.Sha256File(payload.StageFilePath), new FileInfo(payload.StageFilePath).Length.ToString(CultureInfo.InvariantCulture) });
            entries.Add(new[] { EfiStageConstants.PkEslFileName, EfiStage.Sha256File(payload.PkEslPath), new FileInfo(payload.PkEslPath).Length.ToString(CultureInfo.InvariantCulture) });
            entries.Add(new[] { EfiStageConstants.KekEslFileName, EfiStage.Sha256File(payload.KekEslPath), new FileInfo(payload.KekEslPath).Length.ToString(CultureInfo.InvariantCulture) });
            entries.Add(new[] { EfiStageConstants.DbEslFileName, EfiStage.Sha256File(payload.DbEslPath), new FileInfo(payload.DbEslPath).Length.ToString(CultureInfo.InvariantCulture) });
            entries.Add(new[] { EfiStageConstants.DbxEslFileName, EfiStage.Sha256File(payload.DbxEslPath), new FileInfo(payload.DbxEslPath).Length.ToString(CultureInfo.InvariantCulture) });
            byte[] cfgBytes = Encoding.ASCII.GetBytes(nvmeStageCfgText ?? "");
            entries.Add(new[] { EfiStageConstants.StageCfgFileName, EfiStage.Sha256Bytes(cfgBytes), cfgBytes.Length.ToString(CultureInfo.InvariantCulture) });
            byte[] metaBytes = new UTF8Encoding(false).GetBytes(nvmeStageMetaJson ?? "");
            entries.Add(new[] { EfiStageConstants.MetadataFileName, EfiStage.Sha256Bytes(metaBytes), metaBytes.Length.ToString(CultureInfo.InvariantCulture) });
            entries.Add(new[] { cksName, EfiStage.Sha256File(payload.CksPolicyPath), new FileInfo(payload.CksPolicyPath).Length.ToString(CultureInfo.InvariantCulture) });

            var sb = new StringBuilder();
            sb.Append("{\n");
            sb.Append("  \"schema\": 1,\n");
            sb.Append("  \"version\": \"").Append(JsonEscape(payload.Version ?? "unknown")).Append("\",\n");
            sb.Append("  \"cks_policy\": \"").Append(JsonEscape(cksName)).Append("\",\n");
            sb.Append("  \"files\": [\n");
            for (int i = 0; i < entries.Count; i++)
            {
                sb.Append("    {\"name\": \"").Append(JsonEscape(entries[i][0]))
                  .Append("\", \"sha256\": \"").Append(entries[i][1])
                  .Append("\", \"bytes\": ").Append(entries[i][2]).Append("}");
                if (i + 1 < entries.Count) sb.Append(",");
                sb.Append("\n");
            }
            sb.Append("  ]\n");
            sb.Append("}\n");
            return sb.ToString();
        }

        public static NagiUsbBuildPlan BuildPlan(
            NagiUsbDiskInfo disk,
            NagiUsbIsoInfo iso,
            EfiStagePayload payload,
            bool allowLargeUsb)
        {
            var plan = new NagiUsbBuildPlan
            {
                Disk = disk,
                SplitChunkMb = NagiUsbConstants.SwmSplitChunkMb
            };

            // 1. Validate target USB disk (fail-closed).
            var diskCheck = NagiUsbDiskPolicy.ValidateTarget(disk, allowLargeUsb);
            if (!diskCheck.Ok)
            {
                plan.Refusal = diskCheck.Refusal;
                return plan;
            }
            plan.Fat32PartitionBytes = diskCheck.Fat32PartitionBytes;

            // 2. Validate EFI stage + Secure Boot ESL + CKS .cip payload.
            string payloadRefusal;
            if (!ValidateEfiPayload(payload, out payloadRefusal))
            {
                plan.Refusal = payloadRefusal;
                return plan;
            }

            // 3. Validate ISO bootloader Authenticode trust against db.esl.
            if (iso == null)
            {
                plan.Refusal = "Windows 11 ISO inspection data is missing";
                return plan;
            }
            if (iso.BootloaderTrustChecked)
            {
                if (!iso.BootloaderTrustedByDb)
                {
                    plan.Refusal = "ISO bootloader efi\\boot\\bootx64.efi is not trusted by db.esl: " +
                        (iso.BootloaderTrustDetail ?? "untrusted signer");
                    return plan;
                }
            }
            else if (!string.IsNullOrEmpty(iso.BootEfiPath) && File.Exists(iso.BootEfiPath))
            {
                var trust = NagiUsbEslReader.VerifyBootloaderTrustedByDb(iso.BootEfiPath, File.ReadAllBytes(payload.DbEslPath));
                iso.BootloaderTrustChecked = true;
                iso.BootloaderTrustedByDb = trust.TrustedByDb;
                iso.BootloaderSignerSha256 = trust.MatchedCertSha256;
                iso.BootloaderTrustDetail = trust.Detail;
                if (!trust.TrustedByDb)
                {
                    plan.Refusal = "ISO bootloader efi\\boot\\bootx64.efi is not trusted by db.esl: " + trust.Detail;
                    return plan;
                }
            }
            else
            {
                plan.Refusal = "ISO bootloader efi\\boot\\bootx64.efi was not verified against db.esl";
                return plan;
            }

            // 4. Filter editions: require at least one CKS-supported Windows 11 24H2+ Pro/Enterprise/Education edition.
            if (iso.Editions == null || iso.Editions.Count == 0)
            {
                plan.Refusal = "ISO contains no readable Windows editions";
                return plan;
            }
            for (int i = 0; i < iso.Editions.Count; i++)
            {
                var ed = iso.Editions[i];
                if (ed == null) continue;
                int build = ed.BuildNumber > 0 ? ed.BuildNumber : NagiUsbEditionPolicy.ParseBuildNumber(ed.Version);
                string edRefusal;
                bool ok = NagiUsbEditionPolicy.EvaluateEdition(ed.Name, build, out edRefusal);
                ed.CksSupported = ok;
                ed.RefusalReason = edRefusal;
                if (ok) plan.SupportedEditions.Add(ed);
                else plan.RefusedEditions.Add(ed);
            }
            if (plan.SupportedEditions.Count == 0)
            {
                plan.Refusal = "ISO has no CKS-supported Windows 11 edition. " + NagiUsbConstants.CksHomeRefusalMessage;
                return plan;
            }

            // 5. Plan FAT32 install image copy / split strategy.
            NagiUsbImageCopyMode copyMode;
            string copyRefusal;
            if (!PlanImageCopy(iso, out copyMode, out copyRefusal))
            {
                plan.Refusal = copyRefusal;
                return plan;
            }
            plan.ImageCopyMode = copyMode;

            // 6. Generate USB and NVMe stage configurations, metadata, autounattend.xml, and SHA-256 manifest.
            string cksName = string.IsNullOrEmpty(payload.CksPolicyFileName)
                ? Path.GetFileName(payload.CksPolicyPath)
                : payload.CksPolicyFileName;
            plan.CksPolicyFileName = cksName;
            plan.UsbStageCfgText = BuildUsbStageCfgText();
            plan.NvmeStageCfgText = BuildNvmeStageCfgText();
            string stageSha = EfiStage.Sha256File(payload.StageFilePath);
            string dbSha = EfiStage.Sha256File(payload.DbEslPath);
            string dbxSha = EfiStage.Sha256File(payload.DbxEslPath);
            plan.NvmeStageMetadataJson = EfiStage.BuildMetadataJson(
                payload.Version,
                stageSha,
                dbSha,
                dbxSha,
                "gpt-nvme",
                CreateNvmeStageOptions(),
                cksName);
            plan.AutounattendXml = BuildAutounattendXml();
            plan.ManifestJson = BuildManifestJson(payload, plan.NvmeStageCfgText, plan.NvmeStageMetadataJson);

            double partGib = plan.Fat32PartitionBytes / (double)NagiUsbConstants.GiB;
            plan.Steps.Add("Verify target USB identity (TOCTOU guard) for " + disk.FormatLabel());
            plan.Steps.Add("Format MBR partition type 0x0C (FAT32 LBA), size " +
                partGib.ToString("0.0", CultureInfo.InvariantCulture) + " GiB (32 GiB cap)");
            plan.Steps.Add("Copy Windows 11 ISO files (install image mode: " + copyMode.ToString() + ")");
            plan.Steps.Add("Install ISO \\efi\\boot\\bootx64.efi as \\EFI\\Microsoft\\Boot\\bootmgfw.efi");
            plan.Steps.Add("Install signed bc250-stage.efi as \\EFI\\Boot\\bootx64.efi with pk/kek/db/dbx.esl and USB bc250-stage.cfg (unlock=0, tpm=0)");
            plan.Steps.Add("Stage \\nagi-usb\\efi\\* (NVMe bc250-stage.cfg unlock=1 tpm=1, CKS " + cksName + "), \\nagi-usb\\nagi-usb.json, and \\nagi-usb\\nagi-winpe.exe");
            plan.Steps.Add("Stage \\nagi-usb\\amdgpu-wddm-setup\\ driver package and \\autounattend.xml");

            plan.Ok = true;
            return plan;
        }
    }
}
