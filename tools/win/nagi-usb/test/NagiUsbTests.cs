// Offline host unit tests for tools/win/nagi-usb/NagiUsb.cs (positive and negative controls).
// Compiled with csc /warnaserror+ against tools/release/installer/EfiStage.cs and tools/win/nagi-usb/NagiUsb.cs.
using System;
using System.Collections.Generic;
using System.IO;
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
            IsReadOnly = false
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

    static void TestDiskSafetyPolicy()
    {
        // Positive controls + 32 GiB FAT32 cap.
        var v16 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 16UL), false);
        Check(v16.Ok && v16.Fat32PartitionBytes == 16UL * NagiUsbConstants.GiB, "16 GiB USB accepted with 16 GiB partition");

        var v64 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 64UL), false);
        Check(v64.Ok && v64.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB, "64 GiB USB capped at 32 GiB FAT32");

        var v128 = NagiUsbDiskPolicy.ValidateTarget(MakeUsb(2, 128UL), false);
        Check(v128.Ok && v128.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB, "128 GiB USB capped at 32 GiB FAT32");

        // Negative controls: NVMe, SATA, OS/system/boot, readonly, <12 GiB, >2 TiB without override.
        var nvme = MakeUsb(0, 512UL); nvme.BusType = "NVMe";
        Check(!NagiUsbDiskPolicy.ValidateTarget(nvme, false).Ok, "NVMe disk refused");

        var sata = MakeUsb(1, 512UL); sata.BusType = "SATA";
        Check(!NagiUsbDiskPolicy.ValidateTarget(sata, false).Ok, "SATA disk refused");

        var osd = MakeUsb(2, 64UL); osd.IsOsDisk = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(osd, false).Ok, "OS disk refused");

        var sysd = MakeUsb(2, 64UL); sysd.IsSystem = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(sysd, false).Ok, "system disk refused");

        var bootd = MakeUsb(2, 64UL); bootd.IsBoot = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(bootd, false).Ok, "boot disk refused");

        var rod = MakeUsb(2, 64UL); rod.IsReadOnly = true;
        Check(!NagiUsbDiskPolicy.ValidateTarget(rod, false).Ok, "read-only USB disk refused");

        var small = MakeUsb(2, 8UL);
        Check(!NagiUsbDiskPolicy.ValidateTarget(small, false).Ok, "8 GiB USB refused (<12 GiB)");

        var huge = MakeUsb(2, 3072UL);
        Check(!NagiUsbDiskPolicy.ValidateTarget(huge, false).Ok, "3 TiB USB refused without -AllowLargeUsb");
        var hugeAllow = NagiUsbDiskPolicy.ValidateTarget(huge, true);
        Check(hugeAllow.Ok && hugeAllow.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB,
            "3 TiB USB accepted with -AllowLargeUsb and 32 GiB FAT32 cap");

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

        string reason;
        Check(!NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Pro", 22631, out reason) && reason.Contains("24H2"),
            "Windows 11 23H2 build 22631 refused");
        Check(NagiUsbEditionPolicy.EvaluateEdition("Windows 11 Pro", 26100, out reason),
            "Windows 11 24H2 build 26100 accepted");
    }

    static void TestEslAndBootloaderTrust(string realKitDir)
    {
        // Synthetic ESL parsing positive & negative controls.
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

        // Real 39v4 kit db.esl + signed bc250-stage.efi verification when fixture directory is passed.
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
                    Check(realTrust.Signed && realTrust.TrustedByDb,
                        "real signed bc250-stage.efi trusted by real db.esl (" + realTrust.Detail + ")");

                    // Negative control: verify signed stage against synthetic ESL without its signer -> refused.
                    var negTrust = NagiUsbEslReader.VerifyBootloaderTrustedByDb(realStage, eslA);
                    Check(negTrust.Signed && !negTrust.TrustedByDb,
                        "real signed bc250-stage.efi refused by mismatched db.esl");
                }
            }
        }
    }

    static void TestPlannerAndConfigs(string tmpDir)
    {
        byte[] fakeCert = Encoding.ASCII.GetBytes("SYNTHETIC_DB_X509_CERT_PAYLOAD");
        byte[] dbEsl = NagiUsbEslReader.BuildX509Esl(fakeCert, new Guid("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"));
        var payload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-ok"), dbEsl, 76, NagiUsbConstants.DefaultCksPolicyFileName);

        // 1. >4 GiB WIM -> SplitWim (3800 MB), 64 GiB USB -> 32 GiB FAT32 cap, mixed Home + Pro ISO.
        var planWim = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 64UL),
            MakeIso(NagiUsbImageKind.Wim, 5UL * NagiUsbConstants.GiB, true, "Windows 11 Home", "Windows 11 Pro"),
            payload, false);
        Check(planWim.Ok, "valid >4 GiB WIM plan succeeds: " + (planWim.Refusal ?? ""));
        Check(planWim.ImageCopyMode == NagiUsbImageCopyMode.SplitWim && planWim.SplitChunkMb == 3800,
            ">4 GiB WIM selects SplitWim (3800 MB)");
        Check(planWim.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB, "64 GiB USB capped at 32 GiB");
        Check(planWim.SupportedEditions.Count == 1 && planWim.RefusedEditions.Count == 1,
            "mixed ISO keeps Pro and refuses Home");

        // USB vs NVMe bc250-stage.cfg invariants.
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

        // autounattend.xml must be well-formed XML referencing winpe-launch.cmd.
        var xmlDoc = new XmlDocument();
        xmlDoc.LoadXml(planWim.AutounattendXml);
        Check(planWim.AutounattendXml.Contains("windowsPE") && planWim.AutounattendXml.Contains("winpe-launch.cmd"),
            "autounattend.xml is valid XML invoking winpe-launch.cmd");

        // Manifest JSON lists all 8 staged files.
        Check(planWim.ManifestJson.Contains("bc250-stage.efi") &&
              planWim.ManifestJson.Contains("bc250-stage.cfg") &&
              planWim.ManifestJson.Contains("bc250-stage.json") &&
              planWim.ManifestJson.Contains(NagiUsbConstants.DefaultCksPolicyFileName),
              "nagi-usb.json manifest contains stage, cfg, metadata, and CKS policy");

        // 2. >4 GiB ESD -> ExportAndSplitEsd; <=4 GiB ESD -> DirectCopy; pre-split SWM -> CopySplitSwm.
        var planEsdBig = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Esd, 4500000000UL, true, "Windows 11 Enterprise"), payload, false);
        Check(planEsdBig.Ok && planEsdBig.ImageCopyMode == NagiUsbImageCopyMode.ExportAndSplitEsd,
            ">4 GiB ESD selects ExportAndSplitEsd");

        var planEsdSmall = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Esd, 3800000000UL, true, "Windows 11 Pro"), payload, false);
        Check(planEsdSmall.Ok && planEsdSmall.ImageCopyMode == NagiUsbImageCopyMode.DirectCopy,
            "<=4 GiB ESD selects DirectCopy");

        var planSwm = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Swm, 2000000000UL, true, "Windows 11 Pro"), payload, false);
        Check(planSwm.Ok && planSwm.ImageCopyMode == NagiUsbImageCopyMode.CopySplitSwm,
            "pre-split SWM selects CopySplitSwm");

        // 3. Negative controls: Home-only ISO, empty/short dbx.esl (<76 B), untrusted bootloader, bad CKS name.
        var planHomeOnly = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Home", "CoreSingleLanguage"), payload, false);
        Check(!planHomeOnly.Ok && planHomeOnly.Refusal.Contains("CKS"), "Home-only ISO refused");

        var planUntrusted = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, false, "Windows 11 Pro"), payload, false);
        Check(!planUntrusted.Ok && planUntrusted.Refusal.Contains("db.esl"), "untrusted ISO bootloader refused");

        var badDbxPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-baddbx"), dbEsl, 0, NagiUsbConstants.DefaultCksPolicyFileName);
        var planEmptyDbx = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), badDbxPayload, false);
        Check(!planEmptyDbx.Ok && planEmptyDbx.Refusal.Contains("76 bytes"), "empty dbx.esl refused (BD-386)");

        var shortDbxPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-shortdbx"), dbEsl, 75, NagiUsbConstants.DefaultCksPolicyFileName);
        var planShortDbx = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), shortDbxPayload, false);
        Check(!planShortDbx.Ok && planShortDbx.Refusal.Contains("76 bytes"), "75-byte dbx.esl refused (BD-386)");

        var badCksPayload = MakeSyntheticPayload(Path.Combine(tmpDir, "kit-badcks"), dbEsl, 76, "not-a-guid.cip");
        var planBadCks = NagiUsbPlanner.BuildPlan(
            MakeUsb(2, 32UL), MakeIso(NagiUsbImageKind.Wim, 3000000000UL, true, "Windows 11 Pro"), badCksPayload, false);
        Check(!planBadCks.Ok && planBadCks.Refusal.Contains("CKS"), "malformed CKS filename refused");
    }

    static int Main(string[] args)
    {
        string tmpDir = args.Length >= 1 ? args[0] : Path.Combine(Path.GetTempPath(), "nagi-usb-tests");
        string realKitDir = args.Length >= 2 ? args[1] : "";
        Directory.CreateDirectory(tmpDir);

        TestDiskSafetyPolicy();
        TestEditionPolicy();
        TestEslAndBootloaderTrust(realKitDir);
        TestPlannerAndConfigs(tmpDir);

        Console.WriteLine("NagiUsbTests: " + _passed + " passed, " + _failed + " failed");
        return _failed == 0 ? 0 : 1;
    }
}
