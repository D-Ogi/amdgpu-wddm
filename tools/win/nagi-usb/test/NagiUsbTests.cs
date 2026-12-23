// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Offline host unit tests for tools/win/nagi-usb/NagiUsb.cs (positive and negative controls).
// Compiled with csc /warnaserror+ against tools/release/installer/EfiStage.cs and tools/win/nagi-usb/NagiUsb.cs.
using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Cryptography.Pkcs;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Threading;
using System.Xml;
using AmdgpuWddm;

static class NagiUsbTests
{
    static int _passed;
    static int _failed;

    // The text of LICENSE-EFI-TPM.md, which the planner compares with its hash. The runner names the
    // file of the repository in NAGI_TERMS_FILE; without it a kit of a test cannot be built.
    static byte[] TermsBytes()
    {
        string path = Environment.GetEnvironmentVariable("NAGI_TERMS_FILE");
        if (string.IsNullOrEmpty(path) || !File.Exists(path))
            throw new InvalidOperationException("NAGI_TERMS_FILE does not name LICENSE-EFI-TPM.md of the repository");
        return File.ReadAllBytes(path);
    }

    static void Check(bool cond, string name)
    {
        if (cond) _passed++;
        else { _failed++; Console.WriteLine("FAIL: " + name); }
    }

    static NagiUsbDiskInfo MakeUsb(int num, ulong gib)
    {
        return new NagiUsbDiskInfo
        {
            DiskNumber = num,
            FriendlyName = "SanDisk Extreme",
            BusType = "USB",
            SizeBytes = gib * NagiUsbConstants.GiB,
            UniqueId = "USBSTOR-UID-001",
            SerialNumber = "SN123456",
            PartitionStyle = "MBR",
            IsSystem = false,
            IsBoot = false,
            IsOsDisk = false,
            IsReadOnly = false,
            IsOffline = false
        };
    }

    static EfiStagePayload MakeSyntheticPayload(string dir, byte[] dbEslBytes, int dbxLen, string cksName)
    {
        Directory.CreateDirectory(dir);
        string stage = Path.Combine(dir, "bc250-stage.efi");
        string pk = Path.Combine(dir, "pk.esl");
        string kek = Path.Combine(dir, "kek.esl");
        string db = Path.Combine(dir, "db.esl");
        string dbx = Path.Combine(dir, "dbx.esl");
        string cip = Path.Combine(dir, cksName);
        // Every kit carries the additional terms of the loader beside it. A kit of a
        // test holds its own copy, because the planner refuses a kit without them.
        string terms = Path.Combine(dir, EfiStageConstants.TermsFileName);

        File.WriteAllBytes(stage, Encoding.ASCII.GetBytes("FAKE_SIGNED_STAGE_BINARY"));
        File.WriteAllBytes(terms, TermsBytes());
        File.WriteAllBytes(pk, dbEslBytes);
        File.WriteAllBytes(kek, dbEslBytes);
        File.WriteAllBytes(db, dbEslBytes);
        byte[] dbxData = new byte[dbxLen];
        for (int i = 0; i < dbxLen; i++) dbxData[i] = (byte)(0xA0 + (i & 0x0F));
        File.WriteAllBytes(dbx, dbxData);
        File.WriteAllBytes(cip, Encoding.ASCII.GetBytes("SIGNED_CKS_POLICY_BYTES"));
        // Every kit carries the table of what is in it, which a stick of the kit alone takes to its root.
        File.WriteAllText(Path.Combine(dir, "CONTENTS.md"), "# What is in this kit\r\n");

        return new EfiStagePayload
        {
            Version = "39v5",
            StageFilePath = stage,
            PkEslPath = pk,
            KekEslPath = kek,
            DbEslPath = db,
            DbxEslPath = dbx,
            CksPolicyPath = cip,
            CksPolicyFileName = cksName,
            TermsFilePath = terms
        };
    }

    static NagiUsbIsoInfo MakeIso(NagiUsbImageKind kind, ulong sizeBytes, bool trusted, params string[] editionNames)
    {
        var iso = new NagiUsbIsoInfo
        {
            IsoPath = @"X:\Win11_24H2.iso",
            BootEfiPath = @"X:\efi\boot\bootx64.efi",
            InstallImagePath = @"X:\sources\install.wim",
            InstallImageKind = kind,
            InstallImageBytes = sizeBytes,
            BootloaderTrustChecked = true,
            BootloaderTrustedByDb = trusted,
            BootloaderTrustDetail = trusted ? "matched db.esl" : "signer not in db.esl"
        };
        if (kind == NagiUsbImageKind.Swm)
        {
            iso.PreSplitSwmFiles.Add(@"X:\sources\install.swm");
            iso.PreSplitSwmFiles.Add(@"X:\sources\install2.swm");
        }
        for (int i = 0; i < editionNames.Length; i++)
        {
            iso.Editions.Add(new NagiUsbEditionInfo
            {
                Index = i + 1,
                Name = editionNames[i],
                Version = "10.0.26100.1742",
                BuildNumber = 26100
            });
        }
        return iso;
    }

    // ---- Ephemeral in-memory self-signed X.509 certificate helper (zero cert-store writes) ----
    [StructLayout(LayoutKind.Sequential)]
    struct CryptoApiBlob
    {
        public uint cbData;
        public IntPtr pbData;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct CryptKeyProvInfo
    {
        public string pwszContainerName;
        public string pwszProvName;
        public uint dwProvType;
        public uint dwFlags;
        public uint cProvParam;
        public IntPtr rgProvParam;
        public uint dwKeySpec;
    }

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CertStrToNameW(uint dwCertEncodingType, string pszX500, uint dwStrType, IntPtr pvReserved, byte[] pbEncoded, ref uint pcbEncoded, IntPtr ppszError);

    [DllImport("crypt32.dll", SetLastError = true)]
    static extern IntPtr CertCreateSelfSignCertificate(IntPtr hCryptProvOrNCryptKey, ref CryptoApiBlob pSubjectIssuerBlob, uint dwFlags, ref CryptKeyProvInfo pKeyProvInfo, IntPtr pSignatureAlgorithm, IntPtr pStartTime, IntPtr pEndTime, IntPtr pExtensions);

    [DllImport("crypt32.dll", SetLastError = true)]
    static extern bool CertFreeCertificateContext(IntPtr pCertContext);

    static X509Certificate2 CreateEphemeralSelfSignedCert(string subject, out RSACryptoServiceProvider rsa, out string containerName)
    {
        containerName = "NagiUsbTest-" + Guid.NewGuid().ToString("N");
        var csp = new CspParameters(24, "Microsoft Enhanced RSA and AES Cryptographic Provider", containerName)
        {
            KeyNumber = (int)KeyNumber.Signature
        };
        rsa = new RSACryptoServiceProvider(2048, csp);
        rsa.PersistKeyInCsp = true;

        uint cb = 0;
        CertStrToNameW(1u, subject, 3u, IntPtr.Zero, null, ref cb, IntPtr.Zero);
        byte[] nameBytes = new byte[cb];
        CertStrToNameW(1u, subject, 3u, IntPtr.Zero, nameBytes, ref cb, IntPtr.Zero);

        GCHandle pin = GCHandle.Alloc(nameBytes, GCHandleType.Pinned);
        IntPtr ctx = IntPtr.Zero;
        try
        {
            var blob = new CryptoApiBlob { cbData = cb, pbData = pin.AddrOfPinnedObject() };
            var kpi = new CryptKeyProvInfo
            {
                pwszContainerName = containerName,
                pwszProvName = "Microsoft Enhanced RSA and AES Cryptographic Provider",
                dwProvType = 24u,
                dwKeySpec = 2u // AT_SIGNATURE
            };
            ctx = CertCreateSelfSignCertificate(IntPtr.Zero, ref blob, 0u, ref kpi, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
            if (ctx == IntPtr.Zero) throw new InvalidOperationException("CertCreateSelfSignCertificate failed");
            return new X509Certificate2(ctx);
        }
        finally
        {
            if (ctx != IntPtr.Zero) CertFreeCertificateContext(ctx);
            pin.Free();
        }
    }

    static void CleanupKey(RSACryptoServiceProvider rsa)
    {
        if (rsa == null) return;
        try { rsa.PersistKeyInCsp = false; rsa.Clear(); rsa.Dispose(); } catch (Exception) { }
    }

    static void TestDiskSafetyPolicy()
    {
        // BLOCKER-2: < 32 GiB uses UseMaximumSize=true; >= 32 GiB uses 32 GiB - 1 MiB cap.
        var v16 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 16UL), false);
        Check(v16.Ok && v16.Fat32PartitionBytes == 16UL * NagiUsbConstants.GiB && v16.UseMaximumSize,
            "16 GiB USB accepted with UseMaximumSize=true");

        var v32 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 32UL), false);
        Check(v32.Ok && !v32.UseMaximumSize && v32.FormatPartitionBytes == NagiUsbConstants.Fat32FormatCapBytes,
            "32 GiB USB uses 32 GiB - 1 MiB format cap");

        var v64 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 64UL), false);
        Check(v64.Ok && v64.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB && !v64.UseMaximumSize,
            "64 GiB USB capped at 32 GiB FAT32");

        var v128 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 128UL), false);
        Check(v128.Ok && v128.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB,
            "128 GiB USB accepted at default 128 GiB ceiling");

        // MUST-FIX-4: > 128 GiB refused without -AllowLargeUsb, accepted with -AllowLargeUsb.
        var v256 = MakeUsb(2, 256UL);
        var r256 = NagiUsbDiskPolicy.ValidateTarget(v256, false);
        Check(!r256.Ok && r256.RefusalCode == "disk-too-large" && r256.Refusal.Contains("128 GiB"),
            "256 GiB USB refused without -AllowLargeUsb (128 GiB default cap)");
        var r256Allow = NagiUsbDiskPolicy.ValidateTarget(v256, true);
        Check(r256Allow.Ok && r256Allow.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB,
            "256 GiB USB accepted with -AllowLargeUsb and 32 GiB FAT32 cap");

        // Negative controls: NVMe, SATA, OS/system/boot, readonly, offline, <12 GiB.
        var nvme = MakeUsb(0, 64UL); nvme.BusType = "NVMe";
        Check(!NagiUsbDiskPolicy.ValidateTarget(nvme, false).Ok, "NVMe disk refused");

        var sata = MakeUsb(1, 64UL); sata.BusType = "SATA";
        Check(!NagiUsbDiskPolicy.ValidateTarget(sata, false).Ok, "SATA disk refused");

        var osd = MakeUsb(2, 64UL); osd.IsOsDisk = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(osd, false).Ok, "OS disk refused");

        var sysd = MakeUsb(2, 64UL); sysd.IsSystem = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(sysd, false).Ok, "system disk refused");

        var bootd = MakeUsb(2, 64UL); bootd.IsBoot = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(bootd, false).Ok, "boot disk refused");

        var rod = MakeUsb(2, 64UL); rod.IsReadOnly = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(rod, false).Ok, "read-only USB disk refused");

        // SHOULD-FIX-1: offline disk refused.
        var offd = MakeUsb(2, 64UL); offd.IsOffline = true;
        var roff = NagiUsbDiskPolicy.ValidateTarget(offd, false);
        Check(!roff.Ok && roff.RefusalCode == "disk-offline", "offline USB disk refused");

        var small = MakeUsb(2, 8UL);
        Check(!NagiUsbDiskPolicy.ValidateTarget(small, false).Ok, "8 GiB USB refused (<12 GiB)");

        // TOCTOU identity re-verify.
        string mismatch;
        var a = MakeUsb(2, 64UL);
        var b = MakeUsb(2, 64UL);
        Check(NagiUsbDiskPolicy.VerifyDiskUnchanged(a, b, out mismatch), "TOCTOU passes on identical snapshot");

        b.UniqueId = "DIFFERENT-UID";
        Check(!NagiUsbDiskPolicy.VerifyDiskUnchanged(a, b, out mismatch) && mismatch.Contains("UniqueId"),
            "TOCTOU refuses changed UniqueId");

        b = MakeUsb(2, 128UL);
        Check(!NagiUsbDiskPolicy.VerifyDiskUnchanged(a, b, out mismatch) && mismatch.Contains("size"),
            "TOCTOU refuses changed disk size");

        b = MakeUsb(2, 64UL); b.BusType = "NVMe";
        Check(!NagiUsbDiskPolicy.VerifyDiskUnchanged(a, b, out mismatch) && mismatch.Contains("BusType"),
            "TOCTOU refuses changed BusType");

        b = MakeUsb(2, 64UL); b.IsOffline = true;
        Check(!NagiUsbDiskPolicy.VerifyDiskUnchanged(a, b, out mismatch) && mismatch.Contains("offline"),
            "TOCTOU refuses disk that went offline");
    }

    static void TestEditionPolicy()
    {
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Pro"), "Windows 11 Pro accepted");
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Pro N"), "Windows 11 Pro N accepted");
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Pro for Workstations"), "Pro for Workstations accepted");
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Enterprise"), "Enterprise accepted");
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 IoT Enterprise"), "IoT Enterprise accepted");
        Check(NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Education"), "Education accepted");

        Check(!NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Home"), "Home refused");
        Check(!NagiUsbEditionPolicy.IsCksSupportedEdition("Windows 11 Home Single Language"), "Home Single Language refused");
        Check(!NagiUsbEditionPolicy.IsCksSupportedEdition("Core"), "Core refused");
        Check(!NagiUsbEditionPolicy.IsCksSupportedEdition("CoreSingleLanguage"), "CoreSingleLanguage refused");
        Check(!NagiUsbEditionPolicy.IsCksSupportedEdition("CoreN"), "CoreN refused");

        // BLOCKER-5: fail closed on build 0 (unknown) and build 22631 (23H2).
        string reason;
        Check(!NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Pro", 0, out reason),
            "missing/unknown build (0) refused (fail closed)");
        Check(!NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Pro", 22631, out reason) && reason.Contains("24H2"),
            "Windows 11 23H2 build 22631 refused");
        Check(NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Pro", 26100, out reason),
            "Windows 11 24H2 build 26100 accepted");
        Check(NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Localized", "Professional", 26100, out reason),
            "localized edition name accepted via invariant EditionId=Professional");
        Check(!NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Localized", "Core", 26100, out reason),
            "localized edition name refused via invariant EditionId=Core");
    }

    static void TestEslAndBootloaderTrust(string tmpDir, string realKitDir)
    {
        // 1. Synthetic ESL parsing positive & negative controls.
        byte[] fakeCertA = Encoding.ASCII.GetBytes("SYNTHETIC_X509_CERT_A_PAYLOAD_0001");
        byte[] fakeCertB = Encoding.ASCII.GetBytes("SYNTHETIC_X509_CERT_B_PAYLOAD_0002");
        byte[] eslA = NagiUsbEslReader.BuildX509Esl(fakeCertA, new Guid("11111111-2222-3333-4444-555555555555"));
        var thumbs = NagiUsbEslReader.ExtractCertificateThumbprints(eslA);
        Check(thumbs.Count == 1 && thumbs[0] == EfiStage.Sha256Bytes(fakeCertA),
            "synthetic ESL X.509 certificate thumbprint extracted");

        var trustOk = NagiUsbEslReader.VerifyCertificatesTrustedByDb(new List<byte[]> { fakeCertA }, eslA);
        Check(trustOk.Signed && trustOk.TrustedByDb && trustOk.MatchedCertSha256 == thumbs[0],
            "matching signer certificate trusted by db.esl");

        var trustBad = NagiUsbEslReader.VerifyCertificatesTrustedByDb(new List<byte[]> { fakeCertB }, eslA);
        Check(trustBad.Signed && !trustBad.TrustedByDb,
            "untrusted signer certificate refused by db.esl");

        // 2. MUST-FIX-3: Dual-signed nested PKCS#7 (OID 1.3.6.1.4.1.311.2.4.1) positive & tampered negative control.
        RSACryptoServiceProvider rsa1 = null, rsa2 = null;
        string c1, c2;
        X509Certificate2 cert1 = null, cert2 = null;
        try
        {
            cert1 = CreateEphemeralSelfSignedCert("CN=NagiPrimaryTestCA", out rsa1, out c1);
            cert2 = CreateEphemeralSelfSignedCert("CN=NagiNested2023CA", out rsa2, out c2);

            byte[] content = Encoding.ASCII.GetBytes("AUTHENTICODE_INDIRECT_DATA_PAYLOAD");
            var nestedCms = new SignedCms(new ContentInfo(content));
            var nestedSigner = new CmsSigner(SubjectIdentifierType.IssuerAndSerialNumber, cert2);
            nestedSigner.IncludeOption = X509IncludeOption.EndCertOnly;
            nestedCms.ComputeSignature(nestedSigner, true);
            byte[] nestedEncoded = nestedCms.Encode();

            var primaryCms = new SignedCms(new ContentInfo(content));
            var primarySigner = new CmsSigner(SubjectIdentifierType.IssuerAndSerialNumber, cert1);
            primarySigner.IncludeOption = X509IncludeOption.EndCertOnly;
            primarySigner.UnsignedAttributes.Add(new AsnEncodedData(new Oid(NagiUsbConstants.NestedSignatureOid), nestedEncoded));
            primaryCms.ComputeSignature(primarySigner, true);
            byte[] dualPkcs7 = primaryCms.Encode();

            bool sigValid;
            int nestedCount;
            string detail;
            var certs = NagiUsbEslReader.ExtractAllSignerCertificatesFromPkcs7(dualPkcs7, out sigValid, out nestedCount, out detail);
            Check(sigValid && nestedCount == 1 && certs.Count == 2,
                "nested PKCS#7 extracts both primary and nested signer certs (count=" + certs.Count + ", nested=" + nestedCount + ")");

            // Verify db.esl containing ONLY the nested 2023 CA trusts the dual-signed blob!
            byte[] dbNestedOnly = NagiUsbEslReader.BuildX509Esl(cert2.RawData, new Guid("22222222-3333-4444-5555-666666666666"));
            var nestedTrust = NagiUsbEslReader.VerifyCertificatesTrustedByDb(certs, dbNestedOnly);
            Check(nestedTrust.TrustedByDb, "dual-signed bootloader trusted by nested-only db.esl");

            // Negative control A: corrupt signed content inside primary PKCS#7 -> primary CheckSignature(true) must fail!
            byte[] badContentPkcs7 = (byte[])dualPkcs7.Clone();
            byte[] marker = Encoding.ASCII.GetBytes("AUTHENTICODE_INDIRECT_DATA");
            int pos = -1;
            for (int i = 0; i <= badContentPkcs7.Length - marker.Length; i++)
            {
                bool match = true;
                for (int j = 0; j < marker.Length; j++) { if (badContentPkcs7[i + j] != marker[j]) { match = false; break; } }
                if (match) { pos = i; break; }
            }
            Check(pos >= 0, "found signed content offset inside PKCS#7 blob");
            if (pos >= 0) badContentPkcs7[pos] ^= 0xFF;
            bool badValid;
            int badNested;
            string badDetail;
            NagiUsbEslReader.ExtractAllSignerCertificatesFromPkcs7(badContentPkcs7, out badValid, out badNested, out badDetail);
            Check(!badValid, "tampered primary PKCS#7 content refused by CheckSignature");

            // Negative control B: corrupt nested signature tail -> nested cert must NOT be trusted/extracted!
            byte[] badNestedPkcs7 = (byte[])dualPkcs7.Clone();
            badNestedPkcs7[badNestedPkcs7.Length - 10] ^= 0xFF;
            bool nestedOk;
            int nestedSeen;
            string nestedDet;
            var certsWithBadNested = NagiUsbEslReader.ExtractAllSignerCertificatesFromPkcs7(badNestedPkcs7, out nestedOk, out nestedSeen, out nestedDet);
            var badNestedTrust = NagiUsbEslReader.VerifyCertificatesTrustedByDb(certsWithBadNested, dbNestedOnly);
            Check(!badNestedTrust.TrustedByDb, "tampered nested PKCS#7 signature cert is rejected and not trusted");
        }
        finally
        {
            if (cert1 != null) cert1.Dispose();
            if (cert2 != null) cert2.Dispose();
            CleanupKey(rsa1);
            CleanupKey(rsa2);
        }

        // 3. Real 39v4 kit db.esl + signed bc250-stage.efi + tampered PE HashMismatch negative control.
        if (!string.IsNullOrEmpty(realKitDir) && Directory.Exists(realKitDir))
        {
            string realDb = Path.Combine(realKitDir, "db.esl");
            string realStage = Path.Combine(realKitDir, "bc250-stage.efi");
            if (File.Exists(realDb))
            {
                byte[] realDbBytes = File.ReadAllBytes(realDb);
                var realThumbs = NagiUsbEslReader.ExtractCertificateThumbprints(realDbBytes);
                Check(realThumbs.Count >= 1, "real 39v4 db.esl parsed (" + realThumbs.Count + " X.509 cert(s))");
                if (File.Exists(realStage))
                {
                    var realTrust = NagiUsbEslReader.VerifyBootloaderTrustedByDb(realStage, realDbBytes);
                    Check(realTrust.Signed && realTrust.IntegrityValid && realTrust.TrustedByDb,
                        "real signed bc250-stage.efi passes integrity + db.esl check (" + realTrust.Detail + ")");

                    var negTrust = NagiUsbEslReader.VerifyBootloaderTrustedByDb(realStage, eslA);
                    Check(negTrust.Signed && negTrust.IntegrityValid && !negTrust.TrustedByDb,
                        "real signed bc250-stage.efi refused by mismatched db.esl");

                    // MUST-FIX-3 negative control: flip 1 byte in PE body -> WinVerifyTrust MUST refuse HashMismatch!
                    string tamperedStage = Path.Combine(tmpDir, "tampered-stage.efi");
                    byte[] stageBytes = File.ReadAllBytes(realStage);
                    stageBytes[0x400] ^= 0x01;
                    File.WriteAllBytes(tamperedStage, stageBytes);
                    var tamperedTrust = NagiUsbEslReader.VerifyBootloaderTrustedByDb(tamperedStage, realDbBytes);
                    Check(!tamperedTrust.IntegrityValid && !tamperedTrust.TrustedByDb,
                        "tampered PE binary refused by Authenticode integrity check (" + tamperedTrust.Detail + ")");
                }
            }
        }
    }

    static void TestPlannerAndConfigs(string tmpDir)
    {
        byte[] fakeCert = Encoding.ASCII.GetBytes("SYNTHETIC_DB_X509_CERT_PAYLOAD");
        byte[] dbEsl = NagiUsbEslReader.BuildX509Esl(fakeCert, new Guid("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"));
        var payload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-ok"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);

        var planWim = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 64UL),
            MakeIso(NagiUsbImageKind.Wim, 5UL * NagiUsbConstants.GiB, true, "Windows 11 Home", "Windows 11 Pro"),
            payload, false);
        Check(planWim.Ok, "valid >4 GiB WIM plan succeeds: " + (planWim.Refusal ?? ""));
        Check(planWim.ImageCopyMode == NagiUsbImageCopyMode.SplitWim && planWim.SplitChunkMb == 3800,
            ">4 GiB WIM selects SplitWim (3800 MB)");
        Check(planWim.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB && !planWim.UseMaximumSize,
            "64 GiB USB capped at 32 GiB");
        Check(planWim.SupportedEditions.Count == 1 && planWim.RefusedEditions.Count == 1,
            "mixed ISO keeps Pro and refuses Home");

        Check(planWim.UsbStageCfgText.Contains("unlock=0\n") &&
              planWim.UsbStageCfgText.Contains("tpm=0\n") &&
              planWim.UsbStageCfgText.Contains("sb=1\n") &&
              planWim.UsbStageCfgText.Contains("sb.mode=enforce\n") &&
              planWim.UsbStageCfgText.Contains("sb.windows=1\n") &&
              planWim.UsbStageCfgText.Contains("acpi=1\n") &&
              planWim.UsbStageCfgText.Contains("iommu=1\n") &&
              planWim.UsbStageCfgText.Contains("ui.splash=1\n") &&
              planWim.UsbStageCfgText.Contains("ui.timeout_ms=1500\n"),
              "USB bc250-stage.cfg has unlock=0 tpm=0 sb=1 sb.mode=enforce sb.windows=1 acpi=1 iommu=1 ui.timeout_ms=1500");

        Check(planWim.NvmeStageCfgText.Contains("unlock=1\n") &&
              planWim.NvmeStageCfgText.Contains("tpm=1\n") &&
              planWim.NvmeStageCfgText.Contains("sb=1\n") &&
              planWim.NvmeStageCfgText.Contains("sb.mode=enforce\n") &&
              planWim.NvmeStageCfgText.Contains("sb.windows=1\n") &&
              planWim.NvmeStageCfgText.Contains("acpi=1\n") &&
              planWim.NvmeStageCfgText.Contains("iommu=1\n") &&
              planWim.NvmeStageCfgText.Contains("ui.timeout_ms=4000\n"),
              "NVMe bc250-stage.cfg has unlock=1 tpm=1 sb=1 sb.mode=enforce sb.windows=1 acpi=1 iommu=1 ui.timeout_ms=4000");

        // MUST-FIX-7: autounattend.xml breaks out of for loop on first match (&amp; exit /b).
        var xmlDoc = new XmlDocument();
        xmlDoc.LoadXml(planWim.AutounattendXml);
        Check(planWim.AutounattendXml.Contains("windowsPE") &&
              planWim.AutounattendXml.Contains("winpe-launch.cmd") &&
              planWim.AutounattendXml.Contains("&amp; exit /b)"),
              "autounattend.xml is valid XML invoking winpe-launch.cmd and breaking loop after first match");

        Check(planWim.ManifestJson.Contains("bc250-stage.efi") &&
              planWim.ManifestJson.Contains("bc250-stage.cfg") &&
              planWim.ManifestJson.Contains("bc250-stage.json") &&
              planWim.ManifestJson.Contains(EfiStageConstants.TermsFileName) &&
              planWim.ManifestJson.Contains(NagiUsbConstants.DefaultCksPolicyFileName),
              "nagi-usb.json manifest contains stage, cfg, metadata, the additional terms, and CKS policy");

        var planEsdBig = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Esd, 4500000000UL, true, "Windows 11 Enterprise"), payload, false);
        Check(planEsdBig.Ok && planEsdBig.ImageCopyMode == NagiUsbImageCopyMode.ExportAndSplitEsd,
            ">4 GiB ESD selects ExportAndSplitEsd");

        var planEsdSmall = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 16UL), MakeIso(NagiUsbImageKind.Esd, 3800000000UL, true, "Windows 11 Pro"), payload, false);
        Check(planEsdSmall.Ok && planEsdSmall.ImageCopyMode == NagiUsbImageCopyMode.DirectCopy && planEsdSmall.UseMaximumSize,
            "<=4 GiB ESD on 16 GiB USB selects DirectCopy and UseMaximumSize=true");

        var planSwm = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Swm, 2000000000UL, true, "Windows 11 Pro"), payload, false);
        Check(planSwm.Ok && planSwm.ImageCopyMode == NagiUsbImageCopyMode.CopySplitSwm,
            "pre-split SWM selects CopySplitSwm");

        // Negative controls with structured RefusalCode verification.
        var planHomeOnly = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Home", "CoreSingleLanguage"), payload, false);
        Check(!planHomeOnly.Ok && planHomeOnly.RefusalCode == "iso-no-supported-edition", "Home-only ISO refused");

        var planUntrusted = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, false, "Windows 11 Pro"), payload, false);
        Check(!planUntrusted.Ok && planUntrusted.RefusalCode == "iso-bootloader-untrusted", "untrusted ISO bootloader refused");

        var badDbxPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-baddbx"), dbEsl, 0, NagiUsbConstants.DefaultCksPolicyFileName);
        var planEmptyDbx = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), badDbxPayload, false);
        Check(!planEmptyDbx.Ok && planEmptyDbx.RefusalCode == "efi-dbx-invalid", "empty dbx.esl refused (BD-386)");

        var shortDbxPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-shortdbx"), dbEsl, 75, NagiUsbConstants.DefaultCksPolicyFileName);
        var planShortDbx = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), shortDbxPayload, false);
        Check(!planShortDbx.Ok && planShortDbx.RefusalCode == "efi-dbx-invalid", "75-byte dbx.esl refused (BD-386)");

        var badCksPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-badcks"), dbEsl, 76, "not-a-guid.cip");
        var planBadCks = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), badCksPayload, false);
        Check(!planBadCks.Ok && planBadCks.RefusalCode == "efi-cks-missing", "malformed CKS filename refused");

        // A kit whose additional terms are nowhere: the stick would hand the loader on without the file that
        // the terms of the loader ask for, so the build is refused before any write.
        var noTermsPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-noterms"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);
        File.Delete(noTermsPayload.TermsFilePath);
        noTermsPayload.TermsFilePath = null;
        var planNoTerms = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), noTermsPayload, false);
        Check(!planNoTerms.Ok && planNoTerms.RefusalCode == "efi-kit-missing" &&
              planNoTerms.Refusal.Contains(EfiStageConstants.TermsFileName),
            "EFI kit without " + EfiStageConstants.TermsFileName + " refused");

        var goneTermsPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-goneterms"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);
        File.Delete(goneTermsPayload.TermsFilePath);
        var planGoneTerms = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), goneTermsPayload, false);
        Check(!planGoneTerms.Ok && planGoneTerms.RefusalCode == "efi-kit-missing",
            "a path to additional terms that no file answers is refused");

        // A file with the name of the terms and a title alone: a reader of the stick would get no terms,
        // so the bytes are compared with the text that this release carries.
        var stubTermsPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-stubterms"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);
        File.WriteAllText(stubTermsPayload.TermsFilePath, "# Additional terms\r\n");
        var planStubTerms = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), stubTermsPayload, false);
        Check(!planStubTerms.Ok && planStubTerms.RefusalCode == "efi-kit-missing" &&
              planStubTerms.Refusal.Contains("not the text"),
            "a title in place of the additional terms is refused");

        // The same text with the line endings of a checkout on Linux passes.
        var lfTermsPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-lfterms"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);
        File.WriteAllBytes(lfTermsPayload.TermsFilePath,
            Encoding.UTF8.GetBytes(Encoding.UTF8.GetString(TermsBytes()).Replace("\r\n", "\n")));
        var planLfTerms = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), lfTermsPayload, false);
        Check(planLfTerms.Ok, "the additional terms with LF line endings are accepted");

        // The positive control of the same rule: the plan says that the file goes next to the loader.
        bool saysTerms = false;
        for (int i = 0; i < planWim.Steps.Count; i++)
            if (planWim.Steps[i].Contains(EfiStageConstants.TermsFileName)) saysTerms = true;
        Check(saysTerms, "the plan writes " + EfiStageConstants.TermsFileName + " next to the loader");
    }

    static int Main(string[] args)
    {
        string tmpDir = args.Length >= 1 ? args[0] : Path.Combine(Path.GetTempPath(), "nagi-usb-tests");
        string realKitDir = args.Length >= 2 ? args[1] : "";
        Directory.CreateDirectory(tmpDir);

        TestDiskSafetyPolicy();
        TestEditionPolicy();
        TestEslAndBootloaderTrust(tmpDir, realKitDir);
        TestPlannerAndConfigs(tmpDir);
        TestHostHelpers(tmpDir);
        TestBuildFailureReport(tmpDir);
        TestIsoUrlAndChecksumValidation();
        TestIsoDownloadsWatcher(tmpDir);
        TestResumableIsoDownloader(tmpDir);

        Console.WriteLine("NagiUsbTests: " + _passed + " passed, " + _failed + " failed");
        return _failed == 0 ? 0 : 1;
    }

    static void TestHostHelpers(string tmpDir)
    {
        // 1. Win32 quoting
        Check(NagiUsbHost.QuoteWin32Arg("") == "\"\"", "host: QuoteWin32Arg empty");
        Check(NagiUsbHost.QuoteWin32Arg(@"C:\dir\") == "\"C:\\dir\\\\\"", "host: QuoteWin32Arg trailing backslash");
        Check(NagiUsbHost.QuoteWin32Arg("a\"b\\") == "\"a\\\"b\\\\\"", "host: QuoteWin32Arg embedded quote");

        // 2. Progress line parsing
        int pct;
        string stage;
        Check(NagiUsbHost.ParseProgressLine("NAGI-PROGRESS:55:split-image", out pct, out stage) && pct == 55 && stage == "split-image",
            "host: ParseProgressLine parses valid marker");
        Check(NagiUsbHost.ParseProgressLine("  NAGI-PROGRESS:100:done  ", out pct, out stage) && pct == 100 && stage == "done",
            "host: ParseProgressLine trims whitespace");
        Check(!NagiUsbHost.ParseProgressLine("Copying ISO files...", out pct, out stage),
            "host: ParseProgressLine ignores non-progress text");

        // 3. FilterRemovableUsbDrives skips fixed/system/boot/OS/<8GiB disks
        var nvme = MakeUsb(0, 512UL); nvme.BusType = "NVMe";
        var osUsb = MakeUsb(1, 64UL); osUsb.IsOsDisk = true;
        var sysUsb = MakeUsb(2, 64UL); sysUsb.IsSystem = true;
        var tinyUsb = MakeUsb(3, 4UL);
        var okUsb = MakeUsb(4, 32UL);
        var filtered = NagiUsbHost.FilterRemovableUsbDrives(new List<NagiUsbDiskInfo> { nvme, osUsb, sysUsb, tinyUsb, okUsb });
        Check(filtered.Count == 1 && filtered[0].DiskNumber == 4,
            "host: FilterRemovableUsbDrives keeps only safe >= 8 GiB non-OS USB disks");

        // 4. SFX unpacked layout staging resolution: Payload.Extract() returns <unpackedRoot>\files,
        // while setup.exe sits in <unpackedRoot>\setup.exe alongside files\.
        string sfxRoot = Path.Combine(tmpDir, "sfx-unpacked");
        string sfxFiles = Path.Combine(sfxRoot, "files");
        string sfxEfi = Path.Combine(sfxFiles, "payload", "efi");
        string sfxUsb = Path.Combine(sfxFiles, "payload", "control", "nagi-usb");
        Directory.CreateDirectory(sfxEfi);
        Directory.CreateDirectory(sfxUsb);
        File.WriteAllBytes(Path.Combine(sfxRoot, "setup.exe"), Encoding.ASCII.GetBytes("MZ"));
        File.WriteAllText(Path.Combine(sfxFiles, "manifest.json"), "{\"version\":\"0.7.216\"}");
        File.WriteAllBytes(Path.Combine(sfxEfi, "bc250-stage.efi"), Encoding.ASCII.GetBytes("STAGE"));
        File.WriteAllBytes(Path.Combine(sfxUsb, "nagi-winpe.exe"), Encoding.ASCII.GetBytes("WINPE"));
        File.WriteAllText(Path.Combine(sfxUsb, "New-NagiUsb.ps1"), "# builder");

        var assets = NagiUsbHost.ResolveAssets(sfxRoot, sfxFiles, Path.Combine(sfxRoot, "setup.exe"));
        Check(string.Equals(assets.PackageDir, sfxRoot, StringComparison.OrdinalIgnoreCase),
            "host: ResolveAssets resolves <unpackedRoot> containing setup.exe + files\\ (" + (assets.PackageDir ?? "null") + ")");
        Check(string.Equals(assets.EfiKitDir, sfxEfi, StringComparison.OrdinalIgnoreCase),
            "host: ResolveAssets resolves files\\payload\\efi");
        Check(string.Equals(assets.WinPeExe, Path.Combine(sfxUsb, "nagi-winpe.exe"), StringComparison.OrdinalIgnoreCase),
            "host: ResolveAssets resolves files\\payload\\control\\nagi-usb\\nagi-winpe.exe");
        Check(string.Equals(assets.BuilderScript, Path.Combine(sfxUsb, "New-NagiUsb.ps1"), StringComparison.OrdinalIgnoreCase),
            "host: ResolveAssets resolves files\\payload\\control\\nagi-usb\\New-NagiUsb.ps1");

        // 5. Inspect & Build JSON parsers
        bool bOk;
        string bCode, bRoot;
        Check(NagiUsbHost.TryParseBuildOutJson("{\"Ok\":true,\"UsbRoot\":\"E:\\\\\"}", out bOk, out bCode, out bRoot) &&
              bOk && bRoot == @"E:\", "host: TryParseBuildOutJson parses success + UsbRoot");
        NagiUsbIsoInfo parsedIso;
        string parseErr;
        string sampleIsoJson = "{\"InstallImageKind\":\"Wim\",\"InstallImageBytes\":5368709120,\"BootloaderTrustChecked\":true,\"BootloaderTrustedByDb\":true,\"Editions\":[{\"Index\":1,\"Name\":\"Windows 11 Pro\",\"EditionId\":\"Professional\",\"Version\":\"10.0.26100.1742\",\"CksSupported\":true,\"RefusalReason\":\"\"}]}";
        Check(NagiUsbHost.TryParseInspectIsoJson(sampleIsoJson, @"D:\Win11.iso", out parsedIso, out parseErr) &&
              parsedIso.InstallImageKind == NagiUsbImageKind.Wim && parsedIso.Editions.Count == 1 && parsedIso.Editions[0].BuildNumber == 26100,
            "host: TryParseInspectIsoJson parses edition and build");
    }

    // BD-604: a failed build names the step that stopped, and the log a tester posts carries the detail
    // without the identifiers of this PC or of the stick.
    static void TestBuildFailureReport(string tmpDir)
    {
        // 1. The build result JSON of a failed write step.
        bool ok;
        string code, root, step;
        string stepJson = "{\"Ok\":false,\"RefusalCode\":\"step-format\",\"FailedStep\":\"format\"," +
            "\"Refusal\":\"The USB build stopped in step 'format'.\",\"Error\":\"The volume is write protected.\",\"UsbRoot\":\"\"}";
        Check(NagiUsbHost.TryParseBuildOutJson(stepJson, out ok, out code, out root, out step) &&
              !ok && code == "step-format" && step == "format",
            "log: TryParseBuildOutJson reads the failed step of a write-step refusal");
        Check(NagiUsbHost.TryParseBuildOutJson("{\"Ok\":true,\"UsbRoot\":\"E:\\\\\"}", out ok, out code, out root, out step) &&
              ok && step == null, "log: a successful build names no failed step");

        // 2. Only a refusal about the stick itself may send a user to the USB connection.
        Check(NagiUsbHost.IsDiskRefusal("step-format"), "log: the format step is a disk refusal");
        Check(NagiUsbHost.IsDiskRefusal("disk-offline"), "log: an offline disk is a disk refusal");
        Check(NagiUsbHost.IsDiskRefusal("disk-toctou"), "log: a changed disk is a disk refusal");
        Check(!NagiUsbHost.IsDiskRefusal("step-copy-iso"), "log: the copy step is not a disk refusal");
        Check(!NagiUsbHost.IsDiskRefusal("winpe-missing"), "log: a missing package file is not a disk refusal");
        Check(!NagiUsbHost.IsDiskRefusal("iso-image-invalid"), "log: a bad ISO is not a disk refusal");
        Check(!NagiUsbHost.IsDiskRefusal(null) && !NagiUsbHost.IsDiskRefusal(""), "log: no code is not a disk refusal");

        // 3. The scrubber: identifiers go, everything a reader needs stays.
        string raw = "Disk 2 before the erase: partition style MBR, 1 partition(s).\r\n" +
            "USBSTOR-UID-001 / SN123456 at C:\\Users\\someone\\Downloads\\Win11.iso on NAGI-TEST-PC\r\n" +
            "Formatted USB volume: E:\\\r\nFAILED in step 'format': The volume is write protected.\r\n";
        string clean = NagiUsbHost.ScrubLogText(raw, "USBSTOR-UID-001", "SN123456",
            "someone", "NAGI-TEST-PC", "C:\\Users\\someone");
        Check(!clean.Contains("USBSTOR-UID-001"), "log: the scrubber removes the disk unique id");
        Check(!clean.Contains("SN123456"), "log: the scrubber removes the disk serial number");
        Check(!clean.Contains("someone"), "log: the scrubber removes the account name");
        Check(!clean.Contains("NAGI-TEST-PC"), "log: the scrubber removes the computer name");
        Check(clean.Contains("Formatted USB volume: E:\\"), "log: the scrubber keeps the volume root");
        Check(clean.Contains("The volume is write protected."), "log: the scrubber keeps the error text");
        Check(clean.Contains("partition style MBR"), "log: the scrubber keeps the disk state");
        Check(clean.Contains("step 'format'"), "log: the scrubber keeps the step name");
        Check(NagiUsbHost.ScrubLogText("", null, null, null, null, null) == "",
            "log: the scrubber takes empty text");

        // 4. The log text names the step, the refusal code and the builder output, and carries no identifier.
        var req = new NagiUsbBuildRequest
        {
            DiskNumber = 2,
            IsoPath = "C:\\Users\\someone\\Downloads\\Win11_24H2.iso",
            ExpectedUniqueId = "USBSTOR-UID-001",
            ExpectedSerial = "SN123456"
        };
        var res = new NagiUsbBuildResult
        {
            Ok = false,
            ExitCode = 4,
            RefusalCode = "step-format",
            FailedStep = "format",
            Output = "Erasing and formatting Disk 2 (MBR FAT32 LBA)...\r\n" +
                     "USBSTOR-UID-001 SN123456\r\nFAILED in step 'format': The volume is write protected.\r\n",
            JsonText = stepJson
        };
        string log = NagiUsbHost.FormatBuildLog(req, res, new DateTime(2026, 12, 22, 9, 30, 0, DateTimeKind.Utc));
        Check(log.Contains("written (UTC): 2026-12-22 09:30:00"), "log: the log text is stamped");
        Check(log.Contains("failed step: format"), "log: the log text names the failed step");
        Check(log.Contains("refusal code: step-format"), "log: the log text names the refusal code");
        Check(log.Contains("exit code: 4"), "log: the log text names the exit code");
        Check(log.Contains("iso file: Win11_24H2.iso") && !log.Contains("Downloads\\Win11_24H2.iso"),
            "log: the log text names the ISO file and not its folder");
        Check(log.Contains("The volume is write protected."), "log: the log text carries the builder output");
        Check(!log.Contains("USBSTOR-UID-001") && !log.Contains("SN123456"),
            "log: the log text carries no identifier of the stick");

        // 5. One stable path, under ProgramData when it can be read.
        string logPath = NagiUsbHost.ResolveBuildLogPath();
        Check(!string.IsNullOrEmpty(logPath) && Path.IsPathRooted(logPath) &&
              string.Equals(Path.GetFileName(logPath), NagiUsbHost.BuildLogFileName, StringComparison.OrdinalIgnoreCase),
            "log: ResolveBuildLogPath returns one rooted path (" + (logPath ?? "null") + ")");

        // 6. A written log is the same text, at the path the result names.
        string wrote = Path.Combine(tmpDir, "build-log", NagiUsbHost.BuildLogFileName);
        req.LogPath = wrote;
        string returned = NagiUsbHost.WriteBuildLog(req, res);
        Check(string.Equals(returned, wrote, StringComparison.OrdinalIgnoreCase) && File.Exists(wrote),
            "log: WriteBuildLog writes the file the request names");
        string onDisk = File.Exists(wrote) ? File.ReadAllText(wrote, Encoding.UTF8) : "";
        Check(onDisk.Contains("failed step: format") && !onDisk.Contains("SN123456"),
            "log: the written log names the step and carries no serial number");
    }

    static void TestIsoUrlAndChecksumValidation()
    {
        var now = new DateTime(2026, 12, 13, 12, 0, 0, DateTimeKind.Utc);
        Uri uri;
        string fileName, code;

        // Valid official Microsoft ISO URLs
        string[] validUrls =
        {
            "https://software.download.prss.microsoft.com/dbazure/Win11_24H2_English_x64.iso?t=abc&P1=1900000000",
            "https://software-static.download.prss.microsoft.com/db/Win11_24H2_Polish_x64.iso",
            "https://software.download.microsoft.com/pr/Win11_24H2.ISO",
            "https://download.microsoft.com/download/Win11_24H2_x64.iso"
        };
        for (int i = 0; i < validUrls.Length; i++)
        {
            Check(NagiUsbIsoAcquire.ValidateOfficialMicrosoftIsoUrl(validUrls[i], now, out uri, out fileName, out code) &&
                  uri != null && fileName != null && fileName.EndsWith(".iso", StringComparison.OrdinalIgnoreCase),
                "iso-url: valid Microsoft URL accepted: " + validUrls[i]);
        }

        // Strict negative controls
        string[][] invalidCases =
        {
            new[] { "", "url-empty" },
            new[] { "   ", "url-empty" },
            new[] { "http://software.download.microsoft.com/Win11_24H2.iso", "url-not-https" },
            new[] { "ftp://software.download.microsoft.com/Win11_24H2.iso", "url-not-https" },
            new[] { "https://user:pass@software.download.microsoft.com/Win11_24H2.iso", "url-userinfo" },
            new[] { "https://software.download.microsoft.com/Win11_24H2.iso#frag", "url-fragment" },
            new[] { "https://software.download.microsoft.com:8443/Win11_24H2.iso", "url-port" },
            new[] { "https://evil-microsoft.com/Win11_24H2.iso", "url-host-not-allowed" },
            new[] { "https://microsoft.com.attacker.tld/Win11_24H2.iso", "url-host-not-allowed" },
            new[] { "https://software.download.microsoft.com.evil.com/Win11_24H2.iso", "url-host-not-allowed" },
            new[] { "https://microsoft.com/Win11_24H2.iso", "url-host-not-allowed" },
            new[] { "https://127.0.0.1/Win11_24H2.iso", "url-host-not-allowed" },
            new[] { "https://software.download.microsoft.com/Win11_24H2.exe", "url-not-iso" },
            new[] { "https://software.download.microsoft.com/a/..%2fWin11_24H2.iso", "url-not-iso" },
            new[] { "https://software.download.microsoft.com/a/..%5cWin11_24H2.iso", "url-not-iso" },
            new[] { "https://software.download.prss.microsoft.com/db/Win11_24H2.iso?P1=1700000000", "url-expired" }
        };
        for (int i = 0; i < invalidCases.Length; i++)
        {
            bool ok = NagiUsbIsoAcquire.ValidateOfficialMicrosoftIsoUrl(invalidCases[i][0], now, out uri, out fileName, out code);
            Check(!ok && code == invalidCases[i][1],
                "iso-url: refused '" + invalidCases[i][0] + "' with code=" + invalidCases[i][1] + " (got " + (code ?? "null") + ")");
        }

        // SHA-256 input normalization
        string hex64;
        string rawGood = "  ab-cd-ef-01 23456789 " + new string('a', 48) + "  ";
        Check(NagiUsbIsoAcquire.NormalizeSha256Input(rawGood, out hex64) && hex64.Length == 64 && hex64.StartsWith("ABCDEF01", StringComparison.Ordinal),
            "checksum: NormalizeSha256Input strips whitespace/dashes and uppercases");
        Check(!NagiUsbIsoAcquire.NormalizeSha256Input(new string('a', 63), out hex64), "checksum: 63 hex chars refused");
        Check(!NagiUsbIsoAcquire.NormalizeSha256Input(new string('a', 65), out hex64), "checksum: 65 hex chars refused");
        Check(!NagiUsbIsoAcquire.NormalizeSha256Input(new string('g', 64), out hex64), "checksum: non-hex refused");
        Check(!NagiUsbIsoAcquire.NormalizeSha256Input("", out hex64), "checksum: empty refused");
    }

    static void TestIsoDownloadsWatcher(string tmpDir)
    {
        string dlDir = Path.Combine(tmpDir, "watch-dl-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dlDir);
        string existingIso = Path.Combine(dlDir, "OldWin11.iso");
        File.WriteAllBytes(existingIso, new byte[4096]);

        var watcher = new IsoDownloadsWatcher(dlDir, 2048L, null);
        watcher.TakeBaseline();

        string ready;
        Check(!watcher.Poll(out ready), "watcher: baseline existing ISO is ignored");

        // Temp browser files ignored + reported as in-progress
        string tempCr = Path.Combine(dlDir, "Win11_24H2.iso.crdownload");
        File.WriteAllBytes(tempCr, new byte[4096]);
        Check(!watcher.Poll(out ready) && watcher.HasInProgressDownload, "watcher: .crdownload temp file ignored and marks in-progress");

        // New ISO that is too small -> ignored
        string smallIso = Path.Combine(dlDir, "Tiny.iso");
        File.WriteAllBytes(smallIso, new byte[512]);
        Check(!watcher.Poll(out ready), "watcher: ISO smaller than minIsoBytes ignored");
        File.Delete(smallIso);

        // New ISO with matching .crdownload sibling -> ignored until temp file gone
        string newIso = Path.Combine(dlDir, "Win11_24H2.iso");
        File.WriteAllBytes(newIso, new byte[4096]);
        Check(!watcher.Poll(out ready) && watcher.HasInProgressDownload, "watcher: ISO with .crdownload sibling ignored");
        File.Delete(tempCr);

        // Poll 1: first observation (not yet stable across 2 consecutive polls)
        Check(!watcher.Poll(out ready), "watcher: first stable poll waits for second consecutive poll");

        // Size change resets stability counter
        File.WriteAllBytes(newIso, new byte[8192]);
        Check(!watcher.Poll(out ready), "watcher: growing file resets stability counter");

        // Hold exclusive write lock -> second poll with same size must still refuse until handle closes!
        using (var lockFs = new FileStream(newIso, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            Check(!watcher.Poll(out ready), "watcher: file locked for writing is not selected");
        }

        // Now unlocked and stable -> auto-selected!
        Check(watcher.Poll(out ready) && string.Equals(ready, newIso, StringComparison.OrdinalIgnoreCase),
            "watcher: stable unlocked ISO auto-selected after consecutive identical polls");
    }

    static int PickLoopbackPort()
    {
        var l = new TcpListener(IPAddress.Loopback, 0);
        l.Start();
        int port = ((IPEndPoint)l.LocalEndpoint).Port;
        l.Stop();
        return port;
    }

    static void TestResumableIsoDownloader(string tmpDir)
    {
        // 1. Production default validator strictly refuses non-HTTPS / non-MS URLs before any network I/O.
        string dlDir = Path.Combine(tmpDir, "dl-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dlDir);
        var prodDl = new ResumableIsoDownloader();
        var prodRefused = prodDl.Download("http://127.0.0.1:8080/Win11.iso", dlDir, null, null, CancellationToken.None);
        Check(!prodRefused.Ok && prodRefused.RefusalCode == "url-not-https",
            "downloader: default production validator refuses http:// loopback");

        // 2. Offline loopback HttpListener test covering 200 OK, 206 resume, 200 fallback, Content-Range mismatch,
        //    redirect-to-non-MS fail-closed, redirect-limit fail-closed, SHA-256 mismatch fail-closed, and low free space.
        int port = PickLoopbackPort();
        string baseUrl = "http://127.0.0.1:" + port.ToString() + "/";
        byte[] payload = new byte[128 * 1024];
        for (int i = 0; i < payload.Length; i++) payload[i] = (byte)((i * 31 + 7) & 0xFF);
        string payloadSha = EfiStage.Sha256Bytes(payload);
        string lastRangeSeen = null;
        string lastIfRangeSeen = null;
        var releaseStall = new ManualResetEventSlim(false);
        var stallReached = new ManualResetEventSlim(false);

        using (var listener = new HttpListener())
        {
            listener.Prefixes.Add(baseUrl);
            listener.Start();
            bool stopServer = false;
            var serverThread = new Thread(() =>
            {
                while (!stopServer)
                {
                    HttpListenerContext ctx;
                    try { ctx = listener.GetContext(); }
                    catch (Exception) { break; }
                    try
                    {
                        string path = ctx.Request.Url.AbsolutePath;
                        lastRangeSeen = ctx.Request.Headers["Range"];
                        lastIfRangeSeen = ctx.Request.Headers["If-Range"];
                        if (path == "/redirect-evil.iso")
                        {
                            ctx.Response.StatusCode = 302;
                            ctx.Response.Headers["Location"] = "https://evil.example/Win11.iso";
                            ctx.Response.Close();
                        }
                        else if (path == "/redirect-loop.iso")
                        {
                            ctx.Response.StatusCode = 302;
                            ctx.Response.Headers["Location"] = baseUrl + "redirect-loop.iso";
                            ctx.Response.Close();
                        }
                        else if (path == "/bad-range.iso")
                        {
                            ctx.Response.StatusCode = 206;
                            ctx.Response.Headers["Content-Range"] = "bytes 0-100/" + payload.Length;
                            ctx.Response.ContentLength64 = 101;
                            ctx.Response.OutputStream.Write(payload, 0, 101);
                            ctx.Response.Close();
                        }
                        else if (path == "/no-range-200.iso")
                        {
                            ctx.Response.StatusCode = 200;
                            ctx.Response.Headers["ETag"] = "\"v1\"";
                            ctx.Response.ContentLength64 = payload.Length;
                            ctx.Response.OutputStream.Write(payload, 0, payload.Length);
                            ctx.Response.Close();
                        }
                        else if (path == "/stalled.iso")
                        {
                            ctx.Response.StatusCode = 200;
                            ctx.Response.Headers["ETag"] = "\"stall-1\"";
                            ctx.Response.ContentLength64 = payload.Length;
                            ctx.Response.OutputStream.Write(payload, 0, 1024);
                            ctx.Response.OutputStream.Flush();
                            stallReached.Set();
                            releaseStall.Wait(15000);
                            try { ctx.Response.Close(); } catch (Exception) { }
                        }
                        else if (path == "/Win11_Test.iso")
                        {
                            ctx.Response.Headers["ETag"] = "\"nagi-etag-1\"";
                            if (!string.IsNullOrEmpty(lastRangeSeen) && lastRangeSeen.StartsWith("bytes=", StringComparison.OrdinalIgnoreCase))
                            {
                                string spec = lastRangeSeen.Substring(6).TrimEnd('-');
                                int start = int.Parse(spec);
                                int len = payload.Length - start;
                                ctx.Response.StatusCode = 206;
                                ctx.Response.Headers["Content-Range"] = "bytes " + start + "-" + (payload.Length - 1) + "/" + payload.Length;
                                ctx.Response.ContentLength64 = len;
                                ctx.Response.OutputStream.Write(payload, start, len);
                                ctx.Response.Close();
                            }
                            else
                            {
                                ctx.Response.StatusCode = 200;
                                ctx.Response.ContentLength64 = payload.Length;
                                ctx.Response.OutputStream.Write(payload, 0, payload.Length);
                                ctx.Response.Close();
                            }
                        }
                        else
                        {
                            ctx.Response.StatusCode = 404;
                            ctx.Response.Close();
                        }
                    }
                    catch (Exception) { }
                }
            });
            serverThread.IsBackground = true;
            serverThread.Start();

            try
            {
                // Validator for loopback transport tests: allows 127.0.0.1 ONLY, delegates all other hosts to production validator!
                IsoUrlValidator loopbackValidator = delegate(string u, DateTime utcNow, out Uri parsed, out string safeName, out string refusal)
                {
                    Uri tmp;
                    if (Uri.TryCreate(u, UriKind.Absolute, out tmp) && tmp.Host == "127.0.0.1")
                    {
                        parsed = tmp;
                        safeName = NagiUsbIsoAcquire.SanitizeIsoFileName(Path.GetFileName(tmp.AbsolutePath));
                        refusal = safeName == null ? "url-not-iso" : null;
                        return safeName != null;
                    }
                    return NagiUsbIsoAcquire.ValidateOfficialMicrosoftIsoUrl(u, utcNow, out parsed, out safeName, out refusal);
                };

                var opts = new IsoDownloadOptions
                {
                    MinIsoBytes = 1024L,
                    MaxIsoBytes = 10L * 1024L * 1024L,
                    FreeSpaceBufferBytes = 1024L,
                    UrlValidator = loopbackValidator,
                    FreeSpaceProvider = d => 100L * 1024L * 1024L
                };
                var dl = new ResumableIsoDownloader(opts);

                // A. Fresh 200 OK download + matching SHA-256
                string dirA = Path.Combine(dlDir, "case-a");
                int progressHits = 0;
                var resA = dl.Download(baseUrl + "Win11_Test.iso", dirA, payloadSha, p => progressHits++, CancellationToken.None);
                Check(resA.Ok && resA.ComputedSha256 == payloadSha && File.Exists(resA.FinalPath) &&
                      !File.Exists(resA.FinalPath + ".part") && progressHits > 0,
                    "downloader: fresh 200 OK + SHA-256 match + atomic rename");

                // B. Resume 206 Partial Content with Range + If-Range
                string dirB = Path.Combine(dlDir, "case-b");
                Directory.CreateDirectory(dirB);
                string partB = Path.Combine(dirB, "Win11_Test.iso.part");
                string metaB = Path.Combine(dirB, "Win11_Test.iso.part.meta");
                byte[] half = new byte[payload.Length / 2];
                Array.Copy(payload, 0, half, 0, half.Length);
                File.WriteAllBytes(partB, half);
                File.WriteAllText(metaB, "ETag=\"nagi-etag-1\"\r\nTotalBytes=" + payload.Length + "\r\n");
                lastRangeSeen = null;
                lastIfRangeSeen = null;
                var resB = dl.Download(baseUrl + "Win11_Test.iso", dirB, payloadSha, null, CancellationToken.None);
                Check(resB.Ok && resB.ComputedSha256 == payloadSha &&
                      lastRangeSeen == ("bytes=" + half.Length + "-") && lastIfRangeSeen == "\"nagi-etag-1\"",
                    "downloader: 206 Partial Content resume sends Range + If-Range and completes cleanly");

                // C. Server ignores Range and replies 200 OK -> restarts from 0 cleanly
                string dirC = Path.Combine(dlDir, "case-c");
                Directory.CreateDirectory(dirC);
                File.WriteAllBytes(Path.Combine(dirC, "no-range-200.iso.part"), new byte[1234]);
                File.WriteAllText(Path.Combine(dirC, "no-range-200.iso.part.meta"), "ETag=\"v1\"\r\nTotalBytes=" + payload.Length + "\r\n");
                lastRangeSeen = null;
                lastIfRangeSeen = null;
                var resC = dl.Download(baseUrl + "no-range-200.iso", dirC, payloadSha, null, CancellationToken.None);
                Check(resC.Ok && resC.ComputedSha256 == payloadSha && new FileInfo(resC.FinalPath).Length == payload.Length &&
                      lastRangeSeen == "bytes=1234-" && lastIfRangeSeen == "\"v1\"",
                    "downloader: 200 OK fallback sends Range + If-Range and cleanly restarts from byte 0");

                // D. Bogus Content-Range on 206 -> fail closed (range-mismatch)
                string dirD = Path.Combine(dlDir, "case-d");
                Directory.CreateDirectory(dirD);
                File.WriteAllBytes(Path.Combine(dirD, "bad-range.iso.part"), new byte[4096]);
                File.WriteAllText(Path.Combine(dirD, "bad-range.iso.part.meta"), "ETag=\"bad-1\"\r\nTotalBytes=" + payload.Length + "\r\n");
                lastRangeSeen = null;
                var resD = dl.Download(baseUrl + "bad-range.iso", dirD, null, null, CancellationToken.None);
                Check(!resD.Ok && resD.RefusalCode == "range-mismatch" && lastRangeSeen == "bytes=4096-",
                    "downloader: mismatched Content-Range on 206 fails closed");

                // I. Orphaned .part without .part.meta (or without ETag/Last-Modified) MUST NOT send Range; restarts cleanly from byte 0
                string dirI = Path.Combine(dlDir, "case-i");
                Directory.CreateDirectory(dirI);
                byte[] garbage = new byte[4096];
                for (int i = 0; i < garbage.Length; i++) garbage[i] = 0xAA;
                File.WriteAllBytes(Path.Combine(dirI, "Win11_Test.iso.part"), garbage);
                lastRangeSeen = null;
                lastIfRangeSeen = null;
                var resI = dl.Download(baseUrl + "Win11_Test.iso", dirI, payloadSha, null, CancellationToken.None);
                Check(resI.Ok && resI.ComputedSha256 == payloadSha && lastRangeSeen == null && lastIfRangeSeen == null,
                    "downloader: orphaned .part without .part.meta restarts from byte 0 with no Range header");

                string dirI2 = Path.Combine(dlDir, "case-i2");
                Directory.CreateDirectory(dirI2);
                File.WriteAllBytes(Path.Combine(dirI2, "Win11_Test.iso.part"), garbage);
                File.WriteAllText(Path.Combine(dirI2, "Win11_Test.iso.part.meta"), "TotalBytes=" + payload.Length + "\r\n");
                lastRangeSeen = null;
                lastIfRangeSeen = null;
                var resI2 = dl.Download(baseUrl + "Win11_Test.iso", dirI2, payloadSha, null, CancellationToken.None);
                Check(resI2.Ok && resI2.ComputedSha256 == payloadSha && lastRangeSeen == null && lastIfRangeSeen == null,
                    "downloader: .part.meta without ETag/Last-Modified restarts from byte 0 with no Range header");

                // J. Prompt cancellation during stalled netStream.Read() aborts immediately (< 3 s, not 60 s read timeout)
                string dirJ = Path.Combine(dlDir, "case-j");
                Directory.CreateDirectory(dirJ);
                using (var ctsJ = new CancellationTokenSource())
                {
                    var swJ = System.Diagnostics.Stopwatch.StartNew();
                    var cancelThread = new Thread(() =>
                    {
                        if (stallReached.Wait(5000))
                        {
                            Thread.Sleep(100);
                            ctsJ.Cancel();
                        }
                    });
                    cancelThread.IsBackground = true;
                    cancelThread.Start();
                    var resJ = dl.Download(baseUrl + "stalled.iso", dirJ, null, null, ctsJ.Token);
                    swJ.Stop();
                    releaseStall.Set();
                    cancelThread.Join(2000);
                    Check(!resJ.Ok && resJ.Cancelled && resJ.RefusalCode == "cancelled" && swJ.ElapsedMilliseconds < 3000L,
                        "downloader: cancel during stalled netStream.Read aborts promptly (" + swJ.ElapsedMilliseconds + " ms)");
                }

                // K. Reparse point at .part or .part.meta target fails closed before opening for write
                string dirK = Path.Combine(dlDir, "case-k");
                string targetK = Path.Combine(dlDir, "case-k-target");
                Directory.CreateDirectory(dirK);
                Directory.CreateDirectory(targetK);
                string junctionPart = Path.Combine(dirK, "Win11_Test.iso.part");
                var mk = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
                {
                    FileName = "cmd.exe",
                    Arguments = "/c mklink /J \"" + junctionPart + "\" \"" + targetK + "\"",
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true
                });
                mk.WaitForExit(5000);
                try
                {
                    Check(ResumableIsoDownloader.IsReparsePoint(junctionPart),
                        "downloader: IsReparsePoint detects directory junction at .part");
                    var resK = dl.Download(baseUrl + "Win11_Test.iso", dirK, null, null, CancellationToken.None);
                    Check(!resK.Ok && resK.RefusalCode == "download-dir-invalid" &&
                          ResumableIsoDownloader.IsReparsePoint(junctionPart),
                        "downloader: reparse point at .part fails closed without touching target");
                }
                finally
                {
                    try { if (Directory.Exists(junctionPart)) Directory.Delete(junctionPart, false); } catch (Exception) { }
                }

                string dirK2 = Path.Combine(dlDir, "case-k2");
                Directory.CreateDirectory(dirK2);
                string junctionMeta = Path.Combine(dirK2, "Win11_Test.iso.part.meta");
                var mk2 = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
                {
                    FileName = "cmd.exe",
                    Arguments = "/c mklink /J \"" + junctionMeta + "\" \"" + targetK + "\"",
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true
                });
                mk2.WaitForExit(5000);
                try
                {
                    var resK2 = dl.Download(baseUrl + "Win11_Test.iso", dirK2, null, null, CancellationToken.None);
                    Check(!resK2.Ok && resK2.RefusalCode == "download-dir-invalid" &&
                          ResumableIsoDownloader.IsReparsePoint(junctionMeta),
                        "downloader: reparse point at .part.meta fails closed without touching target");
                }
                finally
                {
                    try { if (Directory.Exists(junctionMeta)) Directory.Delete(junctionMeta, false); } catch (Exception) { }
                }

                // E. Redirect to non-Microsoft host -> fail closed (url-host-not-allowed)
                string dirE = Path.Combine(dlDir, "case-e");
                var resE = dl.Download(baseUrl + "redirect-evil.iso", dirE, null, null, CancellationToken.None);
                Check(!resE.Ok && resE.RefusalCode == "url-host-not-allowed",
                    "downloader: redirect to non-Microsoft host fails closed");

                // F. Redirect loop > MaxRedirects -> fail closed (redirect-limit)
                string dirF = Path.Combine(dlDir, "case-f");
                var resF = dl.Download(baseUrl + "redirect-loop.iso", dirF, null, null, CancellationToken.None);
                Check(!resF.Ok && resF.RefusalCode == "redirect-limit",
                    "downloader: redirect loop refused at MaxRedirects");

                // G. SHA-256 mismatch -> fail closed, .part deleted, .iso NEVER created!
                string dirG = Path.Combine(dlDir, "case-g");
                string wrongSha = new string('0', 64);
                var resG = dl.Download(baseUrl + "Win11_Test.iso", dirG, wrongSha, null, CancellationToken.None);
                Check(!resG.Ok && resG.RefusalCode == "checksum-mismatch" &&
                      !File.Exists(Path.Combine(dirG, "Win11_Test.iso")) &&
                      !File.Exists(Path.Combine(dirG, "Win11_Test.iso.part")),
                    "downloader: SHA-256 mismatch fails closed, deletes .part, never renames to .iso");

                // H. Insufficient free disk space -> fail closed BEFORE writing .part!
                var lowSpaceOpts = new IsoDownloadOptions
                {
                    MinIsoBytes = 1024L,
                    MaxIsoBytes = 10L * 1024L * 1024L,
                    FreeSpaceBufferBytes = 64L * 1024L,
                    UrlValidator = loopbackValidator,
                    FreeSpaceProvider = d => 32L * 1024L
                };
                string dirH = Path.Combine(dlDir, "case-h");
                var resH = new ResumableIsoDownloader(lowSpaceOpts).Download(baseUrl + "Win11_Test.iso", dirH, null, null, CancellationToken.None);
                Check(!resH.Ok && resH.RefusalCode == "disk-space-low" && !File.Exists(Path.Combine(dirH, "Win11_Test.iso.part")),
                    "downloader: insufficient free space fails closed before writing");
            }
            finally
            {
                releaseStall.Set();
                stopServer = true;
                try { listener.Stop(); } catch (Exception) { }
            }
        }
    }
}
