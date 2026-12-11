// Offline host unit tests for tools/win/nagi-usb/NagiUsb.cs (positive and negative controls).
// Compiled with csc /warnaserror+ against tools/release/installer/EfiStage.cs and tools/win/nagi-usb/NagiUsb.cs.
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Cryptography.Pkcs;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Xml;
using AmdgpuWddm;

static class NagiUsbTests
{
    static int _passed;
    static int _failed;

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

        File.WriteAllBytes(stage, Encoding.ASCII.GetBytes("FAKE_SIGNED_STAGE_BINARY"));
        File.WriteAllBytes(pk, dbEslBytes);
        File.WriteAllBytes(kek, dbEslBytes);
        File.WriteAllBytes(db, dbEslBytes);
        byte[] dbxData = new byte[dbxLen];
        for (int i = 0; i < dbxLen; i++) dbxData[i] = (byte)(0xA0 + (i & 0x0F));
        File.WriteAllBytes(dbx, dbxData);
        File.WriteAllBytes(cip, Encoding.ASCII.GetBytes("SIGNED_CKS_POLICY_BYTES"));

        return new EfiStagePayload
        {
            Version = "39v5",
            StageFilePath = stage,
            PkEslPath = pk,
            KekEslPath = kek,
            DbEslPath = db,
            DbxEslPath = dbx,
            CksPolicyPath = cip,
            CksPolicyFileName = cksName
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
              planWim.ManifestJson.Contains(NagiUsbConstants.DefaultCksPolicyFileName),
              "nagi-usb.json manifest contains stage, cfg, metadata, and CKS policy");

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

        Console.WriteLine("NagiUsbTests: " + _passed + " passed, " + _failed + " failed");
        return _failed == 0 ? 0 : 1;
    }
}
