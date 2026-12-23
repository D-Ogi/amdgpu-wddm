// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
using System.Runtime.InteropServices;
using System.Security.Cryptography;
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
        public const ulong MiB = 1024UL * 1024UL;
        public const ulong GiB = 1024UL * MiB;
        public const ulong MinDiskBytes = 12UL * GiB;
        public const ulong MaxFat32PartitionBytes = 32UL * GiB;
        public const ulong Fat32FormatCapBytes = (32UL * GiB) - MiB;
        public const ulong DefaultMaxUsbBytes = 128UL * GiB;
        public const ulong Fat32MaxFileBytes = 4294967295UL;
        public const int SwmSplitChunkMb = 3800;
        public const int MinDbxEslBytes = 76;
        public const int MinSupportedBuild = 26100;
        public const byte MbrFat32LbaType = 0x0C;

        public const string NestedSignatureOid = "1.3.6.1.4.1.311.2.4.1";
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
        public string RefusalCode { get; set; }
        public string Refusal { get; set; }
        public ulong Fat32PartitionBytes { get; set; }
        public bool UseMaximumSize { get; set; }
        public ulong FormatPartitionBytes { get; set; }
    }

    public static class NagiUsbDiskPolicy
    {
        public static ulong ComputeFat32PartitionBytes(ulong diskSizeBytes)
        {
            return diskSizeBytes <= NagiUsbConstants.MaxFat32PartitionBytes
                ? diskSizeBytes
                : NagiUsbConstants.MaxFat32PartitionBytes;
        }

        // Sticks strictly under 32 GiB must use New-Partition -UseMaximumSize (MBR takes ~1 MiB alignment);
        // sticks of 32 GiB or larger use 32 GiB - 1 MiB to stay within the Windows FAT32 formatter limit.
        public static bool UseMaximumPartitionSize(ulong diskSizeBytes)
        {
            return diskSizeBytes < NagiUsbConstants.MaxFat32PartitionBytes;
        }

        public static ulong ComputeFormatPartitionBytes(ulong diskSizeBytes)
        {
            if (UseMaximumPartitionSize(diskSizeBytes)) return 0UL;
            return NagiUsbConstants.Fat32FormatCapBytes;
        }

        public static NagiUsbDiskValidation ValidateTarget(NagiUsbDiskInfo disk, bool allowLargeUsb)
        {
            var res = new NagiUsbDiskValidation();
            if (disk == null)
            {
                res.RefusalCode = "disk-missing";
                res.Refusal = "no target disk selected";
                return res;
            }
            if (disk.DiskNumber < 0)
            {
                res.RefusalCode = "disk-missing";
                res.Refusal = "invalid physical disk number";
                return res;
            }
            if (disk.IsSystem || disk.IsBoot || disk.IsOsDisk)
            {
                res.RefusalCode = "disk-system";
                res.Refusal = "refusing system, boot, or running OS disk (Disk " +
                    disk.DiskNumber.ToString(CultureInfo.InvariantCulture) + ")";
                return res;
            }
            if (!string.Equals(disk.BusType, "USB", StringComparison.OrdinalIgnoreCase))
            {
                res.RefusalCode = "disk-not-usb";
                res.Refusal = "target disk BusType must be USB (found '" + (disk.BusType ?? "unknown") + "')";
                return res;
            }
            if (disk.IsOffline)
            {
                res.RefusalCode = "disk-offline";
                res.Refusal = "target USB disk is offline";
                return res;
            }
            if (disk.IsReadOnly)
            {
                res.RefusalCode = "disk-readonly";
                res.Refusal = "target USB disk is read-only";
                return res;
            }
            if (disk.SizeBytes < NagiUsbConstants.MinDiskBytes)
            {
                res.RefusalCode = "disk-too-small";
                res.Refusal = "target USB disk is smaller than 12 GiB";
                return res;
            }
            if (disk.SizeBytes > NagiUsbConstants.DefaultMaxUsbBytes && !allowLargeUsb)
            {
                res.RefusalCode = "disk-too-large";
                res.Refusal = "target USB disk exceeds 128 GiB safety limit (pass -AllowLargeUsb to override)";
                return res;
            }
            res.Ok = true;
            res.Fat32PartitionBytes = ComputeFat32PartitionBytes(disk.SizeBytes);
            res.UseMaximumSize = UseMaximumPartitionSize(disk.SizeBytes);
            res.FormatPartitionBytes = ComputeFormatPartitionBytes(disk.SizeBytes);
            return res;
        }

        // TOCTOU identity guard: re-verify disk identity immediately before Clear-Disk (including cross-UAC handoff).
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
            if (current.IsSystem || current.IsBoot || current.IsOsDisk || current.IsReadOnly || current.IsOffline)
            {
                mismatch = "disk became system, boot, OS, read-only, or offline before erase";
                return false;
            }
            return true;
        }
    }

    public sealed class NagiUsbBootloaderTrustResult
    {
        public bool Signed { get; set; }
        public bool IntegrityValid { get; set; }
        public bool TrustedByDb { get; set; }
        public int NestedSignatureCount { get; set; }
        public string MatchedCertSha256 { get; set; }
        public List<string> ChainCertSha256 { get; set; }
        public int DbCertificateCount { get; set; }
        public string Detail { get; set; }

        public NagiUsbBootloaderTrustResult()
        {
            ChainCertSha256 = new List<string>();
        }
    }

    // Parses UEFI EFI_SIGNATURE_LIST (EFI_CERT_X509_GUID) buffers and verifies PE Authenticode integrity,
    // primary + nested PKCS#7 signatures (OID 1.3.6.1.4.1.311.2.4.1), and signer chains against db.esl.
    public static class NagiUsbEslReader
    {
        const int EslHeaderBytes = 28;
        const int GuidBytes = 16;

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct WinTrustFileInfo
        {
            public uint cbStruct;
            public string pcwszFilePath;
            public IntPtr hFile;
            public IntPtr pgKnownSubject;
        }

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct WinTrustData
        {
            public uint cbStruct;
            public IntPtr pPolicyCallbackData;
            public IntPtr pSIPClientData;
            public uint dwUIChoice;
            public uint fdwRevocationChecks;
            public uint dwUnionChoice;
            public IntPtr pFile;
            public uint dwStateAction;
            public IntPtr hWVTStateData;
            public IntPtr pwszURLReference;
            public uint dwProvFlags;
            public uint dwUIContext;
            public IntPtr pSignatureSettings;
        }

        [DllImport("wintrust.dll", ExactSpelling = true, SetLastError = false, CharSet = CharSet.Unicode)]
        static extern uint WinVerifyTrust(IntPtr hWnd, ref Guid pgActionID, ref WinTrustData pWVTData);

        static readonly Guid WinTrustActionGenericVerifyV2 = new Guid("00AAC56B-CD44-11d0-8CC2-00C04FC295EE");

        // Checks PE Authenticode file-hash and signature integrity via WinVerifyTrust (no network revocation).
        // Untrusted-root / chaining statuses are allowed because UEFI db.esl (not Windows Root store) is the anchor;
        // HashMismatch / bad digest / corrupt signature / unsigned files are strictly refused.
        public static bool VerifyPeAuthenticodeIntegrity(string peFilePath, out string detail)
        {
            detail = null;
            if (string.IsNullOrEmpty(peFilePath) || !File.Exists(peFilePath))
            {
                detail = "PE file not found";
                return false;
            }

            var fileInfo = new WinTrustFileInfo
            {
                cbStruct = (uint)Marshal.SizeOf(typeof(WinTrustFileInfo)),
                pcwszFilePath = peFilePath,
                hFile = IntPtr.Zero,
                pgKnownSubject = IntPtr.Zero
            };
            IntPtr pFileInfo = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(WinTrustFileInfo)));
            try
            {
                Marshal.StructureToPtr(fileInfo, pFileInfo, false);
                var data = new WinTrustData
                {
                    cbStruct = (uint)Marshal.SizeOf(typeof(WinTrustData)),
                    dwUIChoice = 2u,          // WTD_UI_NONE
                    fdwRevocationChecks = 0u, // WTD_REVOKE_NONE
                    dwUnionChoice = 1u,       // WTD_CHOICE_FILE
                    pFile = pFileInfo,
                    dwStateAction = 1u,       // WTD_STATEACTION_VERIFY
                    dwProvFlags = 0x00001000u // WTD_CACHE_ONLY_URL_RETRIEVAL
                };
                Guid action = WinTrustActionGenericVerifyV2;
                uint status = WinVerifyTrust(IntPtr.Zero, ref action, ref data);
                try
                {
                    if (status == 0u)
                    {
                        detail = "Authenticode digest and signature verified";
                        return true;
                    }
                    // Allow chain-root/expiry statuses whose PE digest and cryptographic signature ARE valid;
                    // UEFI db.esl enforces the actual trust anchor next.
                    if (status == 0x800B0109u || // CERT_E_UNTRUSTEDROOT
                        status == 0x800B010Au || // CERT_E_CHAINING
                        status == 0x800B0101u || // CERT_E_EXPIRED
                        status == 0x800B0110u || // CERT_E_WRONG_USAGE
                        status == 0x800B010Du || // CERT_E_UNTRUSTEDTESTROOT
                        status == 0x800B010Cu)   // CERT_E_REVOKED (offline cache)
                    {
                        detail = "Authenticode digest valid (trust anchor checked against db.esl)";
                        return true;
                    }
                    if (status == 0x80096010u || status == 0x80091007u)
                    {
                        detail = "PE Authenticode HashMismatch (0x" + status.ToString("X8", CultureInfo.InvariantCulture) + ")";
                        return false;
                    }
                    detail = "PE Authenticode verification failed (0x" + status.ToString("X8", CultureInfo.InvariantCulture) + ")";
                    return false;
                }
                finally
                {
                    data.dwStateAction = 2u; // WTD_STATEACTION_CLOSE
                    WinVerifyTrust(IntPtr.Zero, ref action, ref data);
                }
            }
            finally
            {
                Marshal.DestroyStructure(pFileInfo, typeof(WinTrustFileInfo));
                Marshal.FreeHGlobal(pFileInfo);
            }
        }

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

        // Extracts certificates from a PKCS#7 Authenticode blob AND all nested signatures (OID 1.3.6.1.4.1.311.2.4.1),
        // verifying cryptographic signature integrity on every SignedCms via CheckSignature(true).
        public static List<byte[]> ExtractAllSignerCertificatesFromPkcs7(
            byte[] pkcs7,
            out bool signatureValid,
            out int nestedCount,
            out string detail)
        {
            signatureValid = false;
            nestedCount = 0;
            detail = null;
            var result = new List<byte[]>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (pkcs7 == null || pkcs7.Length == 0)
            {
                detail = "PKCS#7 blob is empty";
                return result;
            }
            CollectCmsCertificatesRecursive(pkcs7, 0, result, seen, ref signatureValid, ref nestedCount, out detail);
            return result;
        }

        static void CollectCmsCertificatesRecursive(
            byte[] pkcs7,
            int depth,
            List<byte[]> dest,
            HashSet<string> seen,
            ref bool anyValidSig,
            ref int nestedCount,
            out string detail)
        {
            detail = null;
            if (depth > 4) return;
            try
            {
                var cms = new SignedCms();
                cms.Decode(pkcs7);
                try
                {
                    cms.CheckSignature(true);
                    anyValidSig = true;
                }
                catch (CryptographicException ex)
                {
                    detail = "PKCS#7 signature verification failed: " + ex.Message;
                    return;
                }

                for (int i = 0; i < cms.Certificates.Count; i++)
                {
                    byte[] der = cms.Certificates[i].RawData;
                    string sha = EfiStage.Sha256Bytes(der);
                    if (der != null && der.Length > 0 && seen.Add(sha))
                    {
                        dest.Add(der);
                    }
                }

                // Walk nested Authenticode signatures (Microsoft dual-signing: 2011 + 2023 UEFI CAs).
                for (int i = 0; i < cms.SignerInfos.Count; i++)
                {
                    var signer = cms.SignerInfos[i];
                    if (signer == null || signer.UnsignedAttributes == null) continue;
                    for (int j = 0; j < signer.UnsignedAttributes.Count; j++)
                    {
                        var attr = signer.UnsignedAttributes[j];
                        if (attr == null || attr.Oid == null ||
                            !string.Equals(attr.Oid.Value, NagiUsbConstants.NestedSignatureOid, StringComparison.Ordinal))
                            continue;
                        for (int k = 0; k < attr.Values.Count; k++)
                        {
                            byte[] nestedRaw = attr.Values[k].RawData;
                            if (nestedRaw == null || nestedRaw.Length == 0) continue;
                            nestedCount++;
                            string nestedDetail;
                            CollectCmsCertificatesRecursive(nestedRaw, depth + 1, dest, seen, ref anyValidSig, ref nestedCount, out nestedDetail);
                        }
                    }
                }
                detail = "verified " + dest.Count.ToString(CultureInfo.InvariantCulture) + " Authenticode certificate(s)";
            }
            catch (Exception ex)
            {
                detail = "PKCS#7 decode failed: " + ex.Message;
            }
        }

        // Extracts all verified X.509 certificates embedded in a PE file's primary and nested Authenticode signatures.
        public static List<byte[]> ExtractPeAuthenticodeCertificates(string peFilePath, out bool signatureValid, out int nestedCount, out string detail)
        {
            signatureValid = false;
            nestedCount = 0;
            detail = null;
            if (string.IsNullOrEmpty(peFilePath) || !File.Exists(peFilePath))
            {
                detail = "PE file not found";
                return new List<byte[]>();
            }
            byte[] pe = File.ReadAllBytes(peFilePath);
            byte[] pkcs7 = TryReadPeSecurityPkcs7(pe);
            if (pkcs7 == null || pkcs7.Length == 0)
            {
                detail = "no Authenticode PKCS#7 signature found in PE security directory";
                return new List<byte[]>();
            }
            return ExtractAllSignerCertificatesFromPkcs7(pkcs7, out signatureValid, out nestedCount, out detail);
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
            res.IntegrityValid = true;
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
            int dbCount = ExtractX509Certificates(dbEslBytes).Count;
            string integrityDetail;
            if (!VerifyPeAuthenticodeIntegrity(bootEfiPath, out integrityDetail))
            {
                return new NagiUsbBootloaderTrustResult
                {
                    Signed = false,
                    IntegrityValid = false,
                    TrustedByDb = false,
                    DbCertificateCount = dbCount,
                    Detail = integrityDetail ?? "PE Authenticode integrity check failed"
                };
            }

            bool sigValid;
            int nestedCount;
            string extractDetail;
            var certs = ExtractPeAuthenticodeCertificates(bootEfiPath, out sigValid, out nestedCount, out extractDetail);
            if (!sigValid || certs.Count == 0)
            {
                return new NagiUsbBootloaderTrustResult
                {
                    Signed = false,
                    IntegrityValid = false,
                    TrustedByDb = false,
                    NestedSignatureCount = nestedCount,
                    DbCertificateCount = dbCount,
                    Detail = extractDetail ?? "bootloader PKCS#7 signature is invalid or absent"
                };
            }
            var res = VerifyCertificatesTrustedByDb(certs, dbEslBytes);
            res.NestedSignatureCount = nestedCount;
            return res;
        }
    }

    public sealed class NagiUsbEditionInfo
    {
        public int Index { get; set; }
        public string Name { get; set; }
        public string EditionId { get; set; }
        public string Description { get; set; }
        public string Version { get; set; }
        public int BuildNumber { get; set; }
        public bool CksSupported { get; set; }
        public string RefusalReason { get; set; }
    }

    // Edition policy: Windows 11 Pro / Enterprise / Education / Pro for Workstations / IoT Enterprise (24H2+).
    // Refuses Windows 11 Home (Core / CoreSingleLanguage / CoreN) and fails closed on missing or < 26100 builds.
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
            return EvaluateEdition(editionName, null, NagiUsbConstants.MinSupportedBuild, out ignored);
        }

        public static bool EvaluateEdition(string editionName, int buildNumber, out string refusalReason)
        {
            return EvaluateEdition(editionName, null, buildNumber, out refusalReason);
        }

        public static bool EvaluateEdition(string editionName, string editionId, int buildNumber, out string refusalReason)
        {
            refusalReason = null;
            string checkLabel = !string.IsNullOrWhiteSpace(editionId) ? editionId : editionName;
            if (string.IsNullOrWhiteSpace(checkLabel))
            {
                refusalReason = "edition name is empty";
                return false;
            }
            string combined = ((editionId ?? "") + " " + (editionName ?? "")).Trim().ToLowerInvariant();
            string[] words = Regex.Split(combined, @"[^a-z0-9]+");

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

            // Fail CLOSED when build number is unknown (<= 0) or older than Windows 11 24H2 (26100).
            if (buildNumber < NagiUsbConstants.MinSupportedBuild)
            {
                refusalReason = buildNumber <= 0
                    ? "Windows build number could not be verified (requires Windows 11 24H2 build 26100 or newer). " + NagiUsbConstants.CksHomeRefusalMessage
                    : "Windows build " + buildNumber.ToString(CultureInfo.InvariantCulture) +
                      " is older than Windows 11 24H2 (build 26100). " + NagiUsbConstants.CksHomeRefusalMessage;
                return false;
            }

            bool matched = false;
            if (combined.IndexOf("pro for workstations", StringComparison.Ordinal) >= 0 ||
                combined.IndexOf("iot enterprise", StringComparison.Ordinal) >= 0 ||
                combined.IndexOf("professionalworkstation", StringComparison.Ordinal) >= 0 ||
                combined.IndexOf("iotenterprise", StringComparison.Ordinal) >= 0 ||
                combined.IndexOf("professionaleducation", StringComparison.Ordinal) >= 0)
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
                refusalReason = "edition '" + checkLabel.Trim() + "' is not eligible. " + NagiUsbConstants.CksHomeRefusalMessage;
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
        public string RefusalCode { get; set; }
        public string Refusal { get; set; }
        public NagiUsbDiskInfo Disk { get; set; }
        public ulong Fat32PartitionBytes { get; set; }
        public bool UseMaximumSize { get; set; }
        public ulong FormatPartitionBytes { get; set; }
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

        // Exits immediately after invoking the first found winpe-launch.cmd so multiple sticks cannot run twice.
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
            sb.Append("          <Path>cmd.exe /c for %d in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do @if exist %d:\\nagi-usb\\winpe-launch.cmd (call %d:\\nagi-usb\\winpe-launch.cmd %d: &amp; exit /b)</Path>\r\n");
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

        public static bool ValidateEfiPayload(EfiStagePayload payload, out string refusalCode, out string refusal)
        {
            refusalCode = null;
            refusal = null;
            if (payload == null)
            {
                refusalCode = "efi-kit-missing";
                refusal = "EFI stage payload is missing";
                return false;
            }
            if (string.IsNullOrEmpty(payload.StageFilePath) || !File.Exists(payload.StageFilePath))
            {
                refusalCode = "efi-kit-missing";
                refusal = "bc250-stage.efi is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.PkEslPath) || !File.Exists(payload.PkEslPath))
            {
                refusalCode = "efi-kit-missing";
                refusal = "pk.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.KekEslPath) || !File.Exists(payload.KekEslPath))
            {
                refusalCode = "efi-kit-missing";
                refusal = "kek.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.DbEslPath) || !File.Exists(payload.DbEslPath))
            {
                refusalCode = "efi-kit-missing";
                refusal = "db.esl is missing from the EFI kit";
                return false;
            }
            if (string.IsNullOrEmpty(payload.DbxEslPath) || !File.Exists(payload.DbxEslPath))
            {
                refusalCode = "efi-kit-missing";
                refusal = "dbx.esl is missing from the EFI kit";
                return false;
            }
            // The additional terms of the loader go onto the stick with it: whoever gets a copy of the loader
            // must also get that file (LICENSE-EFI-TPM.md, "Additional terms for the Nagi EFI loader and the
            // Nagi TPM module"). A stick that holds the loader without the terms is not built.
            // The code is the one of an incomplete kit, because the window has a sentence for it in each
            // language. The text below names the file for the log and for the command line.
            if (string.IsNullOrEmpty(payload.TermsFilePath) || !File.Exists(payload.TermsFilePath))
            {
                refusalCode = "efi-kit-missing";
                refusal = EfiStageConstants.TermsFileName + " is not in the EFI kit. The loader goes onto a " +
                    "stick only together with its additional terms, which the kit carries beside it.";
                return false;
            }
            if (!EfiStage.TermsFileIsTheTerms(payload.TermsFilePath))
            {
                refusalCode = "efi-kit-missing";
                refusal = EfiStageConstants.TermsFileName + " does not hold the additional terms of the loader: " +
                    "the bytes of " + payload.TermsFilePath + " are not the text that this release carries.";
                return false;
            }
            var dbxInfo = new FileInfo(payload.DbxEslPath);
            if (dbxInfo.Length < NagiUsbConstants.MinDbxEslBytes)
            {
                refusalCode = "efi-dbx-invalid";
                refusal = "dbx.esl is smaller than 76 bytes (BD-386 non-empty invariant violated)";
                return false;
            }
            byte[] dbBytes = File.ReadAllBytes(payload.DbEslPath);
            if (NagiUsbEslReader.ExtractCertificateThumbprints(dbBytes).Count == 0)
            {
                refusalCode = "efi-db-invalid";
                refusal = "db.esl contains no valid EFI_CERT_X509_GUID certificates";
                return false;
            }
            if (string.IsNullOrEmpty(payload.CksPolicyPath) || !File.Exists(payload.CksPolicyPath))
            {
                refusalCode = "efi-cks-missing";
                refusal = "signed Custom Kernel Signers policy (.cip) is missing from the EFI kit";
                return false;
            }
            string cksName = string.IsNullOrEmpty(payload.CksPolicyFileName)
                ? Path.GetFileName(payload.CksPolicyPath)
                : payload.CksPolicyFileName;
            if (!EfiStage.IsValidCksPolicyFileName(cksName))
            {
                refusalCode = "efi-cks-missing";
                refusal = "invalid CKS policy filename (expected {GUID}.cip): " + (cksName ?? "");
                return false;
            }
            string usbOptErr = CreateUsbStageOptions().Validate(true, true);
            if (usbOptErr != null) { refusalCode = "efi-kit-missing"; refusal = usbOptErr; return false; }
            string nvmeOptErr = CreateNvmeStageOptions().Validate(true, true);
            if (nvmeOptErr != null) { refusalCode = "efi-kit-missing"; refusal = nvmeOptErr; return false; }
            return true;
        }

        public static bool ValidateEfiPayload(EfiStagePayload payload, out string refusal)
        {
            string code;
            return ValidateEfiPayload(payload, out code, out refusal);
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
            // The additional terms of the loader travel with it, so the manifest names them too: the
            // deployer copies every file of the manifest to the ESP and compares it with its record.
            entries.Add(new[] { EfiStageConstants.TermsFileName, EfiStage.Sha256File(payload.TermsFilePath), new FileInfo(payload.TermsFilePath).Length.ToString(CultureInfo.InvariantCulture) });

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
                plan.RefusalCode = diskCheck.RefusalCode;
                plan.Refusal = diskCheck.Refusal;
                return plan;
            }
            plan.Fat32PartitionBytes = diskCheck.Fat32PartitionBytes;
            plan.UseMaximumSize = diskCheck.UseMaximumSize;
            plan.FormatPartitionBytes = diskCheck.FormatPartitionBytes;

            // 2. Validate EFI stage + Secure Boot ESL + CKS .cip payload.
            string payloadCode, payloadRefusal;
            if (!ValidateEfiPayload(payload, out payloadCode, out payloadRefusal))
            {
                plan.RefusalCode = payloadCode;
                plan.Refusal = payloadRefusal;
                return plan;
            }

            // 3. Validate ISO bootloader Authenticode integrity and trust against db.esl.
            if (iso == null)
            {
                plan.RefusalCode = "iso-missing";
                plan.Refusal = "Windows 11 ISO inspection data is missing";
                return plan;
            }
            if (iso.BootloaderTrustChecked)
            {
                if (!iso.BootloaderTrustedByDb)
                {
                    plan.RefusalCode = "iso-bootloader-untrusted";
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
                    plan.RefusalCode = "iso-bootloader-untrusted";
                    plan.Refusal = "ISO bootloader efi\\boot\\bootx64.efi is not trusted by db.esl: " + trust.Detail;
                    return plan;
                }
            }
            else
            {
                plan.RefusalCode = "iso-bootloader-untrusted";
                plan.Refusal = "ISO bootloader efi\\boot\\bootx64.efi was not verified against db.esl";
                return plan;
            }

            // 4. Filter editions: require at least one CKS-supported Windows 11 24H2+ (build >= 26100) edition.
            if (iso.Editions == null || iso.Editions.Count == 0)
            {
                plan.RefusalCode = "iso-no-supported-edition";
                plan.Refusal = "ISO contains no readable Windows editions";
                return plan;
            }
            for (int i = 0; i < iso.Editions.Count; i++)
            {
                var ed = iso.Editions[i];
                if (ed == null) continue;
                int build = ed.BuildNumber > 0 ? ed.BuildNumber : NagiUsbEditionPolicy.ParseBuildNumber(ed.Version);
                string edRefusal;
                bool ok = NagiUsbEditionPolicy.EvaluateEdition(ed.Name, ed.EditionId, build, out edRefusal);
                ed.CksSupported = ok;
                ed.RefusalReason = edRefusal;
                if (ok) plan.SupportedEditions.Add(ed);
                else plan.RefusedEditions.Add(ed);
            }
            if (plan.SupportedEditions.Count == 0)
            {
                plan.RefusalCode = "iso-no-supported-edition";
                plan.Refusal = "ISO has no CKS-supported Windows 11 edition. " + NagiUsbConstants.CksHomeRefusalMessage;
                return plan;
            }

            // 5. Plan FAT32 install image copy / split strategy.
            NagiUsbImageCopyMode copyMode;
            string copyRefusal;
            if (!PlanImageCopy(iso, out copyMode, out copyRefusal))
            {
                plan.RefusalCode = "iso-image-invalid";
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
            plan.Steps.Add("Format MBR partition type 0x0C (FAT32 LBA), " +
                (plan.UseMaximumSize
                    ? "full disk capacity (" + partGib.ToString("0.0", CultureInfo.InvariantCulture) + " GiB)"
                    : "capped at 32.0 GiB"));
            plan.Steps.Add("Copy Windows 11 ISO files (install image mode: " + copyMode.ToString() + ")");
            plan.Steps.Add("Install ISO \\efi\\boot\\bootx64.efi as \\EFI\\Microsoft\\Boot\\bootmgfw.efi");
            plan.Steps.Add("Install signed bc250-stage.efi as \\EFI\\Boot\\bootx64.efi with pk/kek/db/dbx.esl and USB bc250-stage.cfg (unlock=0, tpm=0)");
            plan.Steps.Add("Stage \\nagi-usb\\efi\\* (NVMe bc250-stage.cfg unlock=1 tpm=1, CKS " + cksName + "), \\nagi-usb\\nagi-usb.json, and \\nagi-usb\\nagi-winpe.exe");
            plan.Steps.Add("Stage \\nagi-usb\\amdgpu-wddm-setup\\ driver package and \\autounattend.xml");
            plan.Steps.Add("Write " + EfiStageConstants.TermsFileName + " next to the loader in \\EFI\\Boot and \\nagi-usb\\efi");
            // The table of what is on the stick. With a driver package it is the table of that package,
            // and for a stick of the EFI kit alone it is the table of the kit.
            plan.Steps.Add("Write CONTENTS.md, the table of what is on the stick, in its root");

            plan.Ok = true;
            return plan;
        }
    }
}
