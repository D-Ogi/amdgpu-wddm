// Elevated CLI runner and live Windows providers for EFI stage management in the Control App
// (docs/design/efi-stage-management.md). Calls the shared AmdgpuWddm.EfiStage library so the Installer and the
// Control App execute identical ESP, TPM witness, Secure Boot and firmware boot-entry logic.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Management;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    public static class EfiStageActions
    {
        sealed class LiveBcdRunner : IEfiBcdRunner
        {
            readonly BcdeditProcess _proc = new BcdeditProcess();

            public EfiBcdRun Run(string arguments)
            {
                var r = _proc.Run(arguments);
                return new EfiBcdRun { ExitCode = r.Exit, Output = r.Output };
            }
        }

        sealed class LiveSignatureVerifier : IStageSignatureVerifier
        {
            readonly IFirmwareVariableProvider _fw;
            public LiveSignatureVerifier(IFirmwareVariableProvider fw) { _fw = fw; }

            public StageSignatureCheck Verify(string stageFilePath, FirmwareSecureBootReading firmware)
            {
                var chk = new StageSignatureCheck();
                try
                {
                    using (var cert = new X509Certificate2(X509Certificate.CreateFromSignedFile(stageFilePath)))
                    {
                        byte[] der = cert.RawData;
                        chk.Signed = der != null && der.Length > 0;
                        chk.SignerSha256 = EfiStage.Sha256Bytes(der);
                        var db = _fw.Read("db", EfiStageConstants.EfiImageSecurityDatabaseGuid);
                        chk.TrustedByDb = chk.Signed && db != null && db.Bytes != null && EfiStage.BytesContainPattern(db.Bytes, der);
                        chk.Detail = chk.TrustedByDb ? "signed and trusted in UEFI db" : "signed but signer certificate not found in UEFI db";
                        return chk;
                    }
                }
                catch (Exception ex)
                {
                    chk.Signed = false;
                    chk.TrustedByDb = false;
                    chk.Detail = "unsigned or unreadable Authenticode signature: " + ex.Message;
                    return chk;
                }
            }
        }

        sealed class LiveBitLockerSuspender : IBitLockerSuspender
        {
            public string ReadState()
            {
                if (!Program.IsElevated()) return "unknown";
                try
                {
                    string sysDrive = Environment.GetEnvironmentVariable("SystemDrive");
                    if (string.IsNullOrEmpty(sysDrive) || sysDrive.Length != 2 || sysDrive[1] != ':') return "unknown";
                    var scope = new ManagementScope(@"\\.\root\CIMV2\Security\MicrosoftVolumeEncryption");
                    scope.Connect();
                    using (var q = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT * FROM Win32_EncryptableVolume WHERE DriveLetter='" + sysDrive + "'")))
                    using (var col = q.Get())
                    {
                        ManagementObject vol = null;
                        int count = 0;
                        foreach (ManagementObject o in col) { vol = o; count++; }
                        if (count != 1 || vol == null) return "unknown";
                        var prot = vol.InvokeMethod("GetProtectionStatus", null, null);
                        if (prot == null || Convert.ToUInt32(prot["ReturnValue"], CultureInfo.InvariantCulture) != 0u) return "unknown";
                        uint ps = Convert.ToUInt32(prot["ProtectionStatus"], CultureInfo.InvariantCulture);
                        if (ps == 1u) return "on";
                        if (ps == 0u)
                        {
                            var inP = vol.GetMethodParameters("GetConversionStatus");
                            inP["PrecisionFactor"] = 0u;
                            var conv = vol.InvokeMethod("GetConversionStatus", inP, null);
                            if (conv == null || Convert.ToUInt32(conv["ReturnValue"], CultureInfo.InvariantCulture) != 0u) return "unknown";
                            uint cs = Convert.ToUInt32(conv["ConversionStatus"], CultureInfo.InvariantCulture);
                            if (cs == 0u) return "off";
                            if (cs == 1u) return "suspended";
                        }
                        return "unknown";
                    }
                }
                catch (Exception) { return "unknown"; }
            }

            public bool Suspend(int rebootCount, out string error)
            {
                error = null;
                try
                {
                    string sysDrive = Environment.GetEnvironmentVariable("SystemDrive");
                    var scope = new ManagementScope(@"\\.\root\CIMV2\Security\MicrosoftVolumeEncryption");
                    scope.Connect();
                    using (var q = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT * FROM Win32_EncryptableVolume WHERE DriveLetter='" + sysDrive + "'")))
                    using (var col = q.Get())
                    {
                        ManagementObject vol = null;
                        foreach (ManagementObject o in col) { vol = o; break; }
                        if (vol == null) { error = "system volume not found in BitLocker provider"; return false; }
                        var inP = vol.GetMethodParameters("DisableKeyProtectors");
                        inP["RebootCount"] = (uint)Math.Max(1, Math.Min(15, rebootCount));
                        var outP = vol.InvokeMethod("DisableKeyProtectors", inP, null);
                        uint rv = outP == null ? 1u : Convert.ToUInt32(outP["ReturnValue"], CultureInfo.InvariantCulture);
                        if (rv != 0u) { error = "DisableKeyProtectors returned 0x" + rv.ToString("X8", CultureInfo.InvariantCulture); return false; }
                        return true;
                    }
                }
                catch (Exception ex) { error = ex.Message; return false; }
            }
        }

        // Discovers live FAT32 GPT ESP / MBR USB candidates via MSFT_Disk / MSFT_Partition / MSFT_Volume (Storage WMI).
        public static List<EspCandidate> DiscoverLiveEspCandidates()
        {
            var list = new List<EspCandidate>();
            try
            {
                var scope = new ManagementScope(@"\\.\root\Microsoft\Windows\Storage");
                scope.Connect();
                var diskMap = new Dictionary<uint, ManagementBaseObject>();
                using (var dq = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT Number, FriendlyName, Size, PartitionStyle, Signature, LogicalSectorSize, BusType, IsSystem, IsBoot FROM MSFT_Disk")))
                using (var dc = dq.Get())
                    foreach (ManagementObject d in dc) diskMap[Convert.ToUInt32(d["Number"], CultureInfo.InvariantCulture)] = d;

                int osDiskNum = -1;
                try
                {
                    string sysDrive = Environment.GetEnvironmentVariable("SystemDrive");
                    if (!string.IsNullOrEmpty(sysDrive) && sysDrive.Length >= 1 && char.IsLetter(sysDrive[0]))
                    {
                        char dl = char.ToUpperInvariant(sysDrive[0]);
                        using (var oq = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT DiskNumber FROM MSFT_Partition WHERE DriveLetter='" + dl + "'")))
                        using (var oc = oq.Get())
                            foreach (ManagementObject op in oc) { osDiskNum = Convert.ToInt32(op["DiskNumber"], CultureInfo.InvariantCulture); break; }
                    }
                }
                catch (Exception) { }

                using (var pq = new ManagementObjectSearcher(scope, new ObjectQuery("SELECT DiskNumber, PartitionNumber, Offset, Guid, GptType, MbrType, AccessPaths FROM MSFT_Partition")))
                using (var pc = pq.Get())
                {
                    foreach (ManagementObject p in pc)
                    {
                        uint diskNum = Convert.ToUInt32(p["DiskNumber"], CultureInfo.InvariantCulture);
                        ManagementBaseObject disk;
                        if (!diskMap.TryGetValue(diskNum, out disk)) continue;
                        uint styleCode = Convert.ToUInt32(disk["PartitionStyle"], CultureInfo.InvariantCulture); // 1=MBR, 2=GPT
                        string[] paths = p["AccessPaths"] as string[];
                        string volRoot = null;
                        if (paths != null)
                            foreach (var ap in paths)
                                if (ap != null && ap.StartsWith(@"\\?\Volume{", StringComparison.OrdinalIgnoreCase)) { volRoot = ap; break; }
                        if (string.IsNullOrEmpty(volRoot)) continue;

                        uint sectorSize = Convert.ToUInt32(disk["LogicalSectorSize"] ?? 512u, CultureInfo.InvariantCulture);
                        if (sectorSize == 0u) sectorSize = 512u;
                        EfiVolumeIdentity id = null;
                        Guid gptType = Guid.Empty;
                        byte mbrType = 0;
                        if (styleCode == 2u)
                        {
                            Guid g;
                            if (!Guid.TryParse(Convert.ToString(p["Guid"] ?? "", CultureInfo.InvariantCulture), out g)) continue;
                            Guid.TryParse(Convert.ToString(p["GptType"] ?? "", CultureInfo.InvariantCulture), out gptType);
                            id = EfiVolumeIdentity.FromGpt(g);
                        }
                        else if (styleCode == 1u)
                        {
                            mbrType = Convert.ToByte(p["MbrType"] ?? 0, CultureInfo.InvariantCulture);
                            uint sig = Convert.ToUInt32(disk["Signature"] ?? 0u, CultureInfo.InvariantCulture);
                            ulong off = Convert.ToUInt64(p["Offset"] ?? 0UL, CultureInfo.InvariantCulture);
                            uint pnum = Convert.ToUInt32(p["PartitionNumber"] ?? 0u, CultureInfo.InvariantCulture);
                            try { id = EfiVolumeIdentity.FromMbrByteOffset(sig, off, sectorSize, pnum); }
                            catch (ArgumentException) { continue; }
                        }
                        else continue;

                        uint busCode = Convert.ToUInt32(disk["BusType"] ?? 0u, CultureInfo.InvariantCulture);
                        string bus = busCode == 7u ? "USB" : busCode == 17u ? "NVMe" : busCode.ToString(CultureInfo.InvariantCulture);
                        var cand = new EspCandidate
                        {
                            VolumeRoot = volRoot,
                            Identity = id,
                            DiskNumber = (int)diskNum,
                            FriendlyName = Convert.ToString(disk["FriendlyName"] ?? "", CultureInfo.InvariantCulture),
                            DiskSizeBytes = Convert.ToUInt64(disk["Size"] ?? 0UL, CultureInfo.InvariantCulture),
                            IsOsBootDisk = osDiskNum >= 0 && (int)diskNum == osDiskNum,
                            PartitionStyle = styleCode == 2u ? "GPT" : "MBR",
                            PartitionTypeGuid = gptType,
                            MbrPartitionType = mbrType,
                            FileSystem = "FAT32",
                            BusType = bus,
                            IsSystem = Convert.ToBoolean(disk["IsSystem"] ?? false, CultureInfo.InvariantCulture),
                            IsBoot = Convert.ToBoolean(disk["IsBoot"] ?? false, CultureInfo.InvariantCulture)
                        };
                        try
                        {
                            cand.HasWindowsBootManager = File.Exists(EfiStage.CombineEspPath(volRoot, @"EFI\Microsoft\Boot\bootmgfw.efi"));
                            cand.HasStage = File.Exists(EfiStage.CombineEspPath(volRoot, @"EFI\BC250\bc250-stage.efi"));
                        }
                        catch (Exception) { }
                        list.Add(cand);
                    }
                }
            }
            catch (Exception) { }
            return list;
        }

        public static EfiStageSnapshot ReadSnapshot(string espOverride = null, int targetDisk = -1)
        {
            var witness = EfiStage.ReadTpmWitness(new NativeTpmWitnessProvider());
            EspResolution esp;
            if (!string.IsNullOrEmpty(espOverride))
            {
                esp = new EspResolution
                {
                    Ok = Directory.Exists(espOverride),
                    MediaRoute = "gpt-nvme",
                    Selected = new EspCandidate
                    {
                        VolumeRoot = espOverride,
                        Identity = EfiVolumeIdentity.FromGpt(new Guid("11111111-2222-3333-4444-555555555555")),
                        PartitionStyle = "GPT",
                        PartitionTypeGuid = EfiStageConstants.GptEspPartitionTypeGuid,
                        FileSystem = "FAT32",
                        BusType = "NVMe",
                        IsSystem = true
                    },
                    Reason = Directory.Exists(espOverride) ? "explicit --esp directory" : "explicit --esp directory does not exist"
                };
            }
            else
            {
                esp = EfiStage.SelectTargetEsp(DiscoverLiveEspCandidates(), witness.WitnessVolume, targetDisk);
            }
            var fw = EfiStage.InspectFirmware(new NativeFirmwareVariableProvider(), null, null, null, null);
            EfiStageFileState files = null;
            TpmStateSlotHeader slotA = null, slotB = null;
            string stageLogTail = null;
            if (esp.Ok && esp.Selected != null)
            {
                try { files = EfiStage.InspectEspFiles(esp.Selected.VolumeRoot); } catch (Exception) { }
                slotA = ReadStateSlotHeader(esp.Selected.VolumeRoot, @"EFI\BC250\tpm\state-a.bin");
                slotB = ReadStateSlotHeader(esp.Selected.VolumeRoot, @"EFI\BC250\tpm\state-b.bin");
                stageLogTail = ReadBoundedTextTail(esp.Selected.VolumeRoot, @"EFI\BC250\bc250-stage.log", 64 * 1024);
            }
            EfiFirmwareBootState boot = null;
            if (Program.IsElevated() && esp.MediaRoute != "mbr-usb")
            {
                try { boot = EfiStage.ReadFirmwareBootState(new LiveBcdRunner()); } catch (Exception) { }
            }
            return EfiStageControl.BuildSnapshot(esp, files, fw, boot, witness, slotA, slotB, stageLogTail);
        }

        static TpmStateSlotHeader ReadStateSlotHeader(string espRoot, string relativePath)
        {
            try
            {
                string full = EfiStage.CombineEspPath(espRoot, relativePath);
                if (!File.Exists(full)) return new TpmStateSlotHeader { Present = false, Valid = false };
                using (var fs = new FileStream(full, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                {
                    var hdr = new byte[TpmDiagnostics.StatefileHeaderBytes];
                    int got = fs.Read(hdr, 0, hdr.Length);
                    if (got < hdr.Length) return new TpmStateSlotHeader { Present = true, Valid = false };
                    return TpmDiagnostics.ParseStateHeader(hdr, fs.Length);
                }
            }
            catch (Exception) { return null; }
        }

        static string ReadBoundedTextTail(string espRoot, string relativePath, int maxBytes)
        {
            try
            {
                string full = EfiStage.CombineEspPath(espRoot, relativePath);
                if (!File.Exists(full)) return null;
                using (var fs = new FileStream(full, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                {
                    long len = fs.Length;
                    int count = (int)Math.Min(len, maxBytes);
                    if (count <= 0) return null;
                    fs.Seek(len - count, SeekOrigin.Begin);
                    var buf = new byte[count];
                    int got = 0, n;
                    while (got < count && (n = fs.Read(buf, got, count - got)) > 0) got += n;
                    return Encoding.UTF8.GetString(buf, 0, got);
                }
            }
            catch (Exception) { return null; }
        }

        static void LogLine(string line)
        {
            try
            {
                Directory.CreateDirectory(RecoveryProbe.ControlDirectory);
                File.AppendAllText(RecoveryProbe.ActionsLog,
                    DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture) + " [efi-stage] " + line + Environment.NewLine,
                    new UTF8Encoding(false));
            }
            catch (Exception) { }
        }

        static EfiStagePayload LoadPayload(string sourceDir)
        {
            if (string.IsNullOrEmpty(sourceDir))
            {
                string installed = Path.GetFullPath(Path.Combine(Program.AppDirectory, "..", "efi"));
                if (Directory.Exists(installed)) sourceDir = installed;
            }
            if (string.IsNullOrEmpty(sourceDir) || !Directory.Exists(sourceDir)) return null;
            string stage = Path.Combine(sourceDir, EfiStageConstants.StageFileName);
            if (!File.Exists(stage)) return null;
            var p = new EfiStagePayload
            {
                Version = Program.VersionText,
                StageFilePath = stage
            };
            string db = Path.Combine(sourceDir, EfiStageConstants.DbEslFileName);
            string dbx = Path.Combine(sourceDir, EfiStageConstants.DbxEslFileName);
            if (File.Exists(db)) p.DbEslPath = db;
            if (File.Exists(dbx)) p.DbxEslPath = dbx;
            return p;
        }

        public static int Run(string[] args)
        {
            EfiStageCliRequest req;
            string parseErr;
            if (!EfiStageControl.TryParseCli(args, out req, out parseErr))
            {
                Console.WriteLine(parseErr);
                return 2;
            }
            if (req.Verb == "status")
            {
                var snap = ReadSnapshot(req.EspRoot, req.TargetDisk ?? -1);
                string text = "efi-stage: " + EfiStageControl.StatusText(snap) + Environment.NewLine;
                if (!string.IsNullOrEmpty(req.OutFile)) File.WriteAllText(req.OutFile, text, new UTF8Encoding(false));
                else Console.Write(text);
                return 0;
            }
            if (!req.DryRun && !Program.IsElevated())
            {
                Console.WriteLine("administrator rights are required for --efi-stage " + req.Verb);
                return Program.NotElevated;
            }

            var witness = EfiStage.ReadTpmWitness(new NativeTpmWitnessProvider());
            EspResolution esp;
            if (!string.IsNullOrEmpty(req.EspRoot))
            {
                esp = new EspResolution
                {
                    Ok = Directory.Exists(req.EspRoot),
                    MediaRoute = "gpt-nvme",
                    Selected = new EspCandidate { VolumeRoot = req.EspRoot },
                    Reason = Directory.Exists(req.EspRoot) ? "explicit --esp" : "explicit --esp directory not found"
                };
            }
            else
            {
                esp = EfiStage.SelectTargetEsp(DiscoverLiveEspCandidates(), witness.WitnessVolume, req.TargetDisk ?? -1);
            }

            if (!esp.Ok)
            {
                WriteOut(req.OutFile, "refused: " + esp.Reason);
                return 3;
            }

            var fwProv = new NativeFirmwareVariableProvider();
            var fw = EfiStage.InspectFirmware(fwProv, null, null, null, null);
            var bcd = new LiveBcdRunner();
            var sig = new LiveSignatureVerifier(fwProv);
            var bl = new LiveBitLockerSuspender();
            var files = EfiStage.InspectEspFiles(esp.Selected.VolumeRoot);
            var opts = (files.RecordedOptions ?? new EfiStageOptions()).Clone();
            if (req.CoreUnlock.HasValue) opts.CoreUnlock = req.CoreUnlock.Value;
            if (req.PreOsTpm.HasValue) opts.PreOsTpm = req.PreOsTpm.Value;
            if (!string.IsNullOrEmpty(req.SbMode)) opts.SbMode = req.SbMode;
            if (!string.IsNullOrEmpty(req.SbWindows)) opts.SbWindows = req.SbWindows;
            if (!string.IsNullOrEmpty(req.ResetMethod)) opts.ResetMethod = req.ResetMethod;

            EfiActionResult result;
            switch (req.Verb)
            {
                case "repair-files":
                case "update-files":
                    var payload = LoadPayload(req.SourceDir);
                    bool activeEntry = false;
                    if (esp.MediaRoute != "mbr-usb")
                    {
                        var bs = EfiStage.ReadFirmwareBootState(bcd);
                        activeEntry = bs.Readable && bs.StageEntry != null;
                    }
                    result = EfiStage.ApplyLayer1Files(esp.Selected.VolumeRoot, payload, opts, esp.MediaRoute, req.DryRun, activeEntry, bl, "");
                    break;
                case "enable-boot":
                    string partDev = (esp.Selected != null && !esp.Selected.IsOsBootDisk && !string.IsNullOrEmpty(esp.Selected.VolumeRoot))
                        ? esp.Selected.VolumeRoot.TrimEnd('\\') : null;
                    result = EfiStage.EnableBootEntry(esp.Selected.VolumeRoot, esp.MediaRoute, opts, fw, sig, bcd, bl, "", req.Consent, req.DryRun, partDev, false);
                    break;
                case "promote-boot":
                    result = EfiStage.PromoteBootEntryPermanent(esp.MediaRoute, witness, bcd, req.DryRun);
                    break;
                case "repair-boot":
                    result = EfiStage.RepairBootEntry(esp.Selected.VolumeRoot, esp.MediaRoute, opts, fw, witness, sig, bcd, bl, "", req.Consent, req.DryRun);
                    break;
                case "remove-boot":
                    result = EfiStage.RemoveBootEntry(esp.MediaRoute, bcd, req.DryRun);
                    break;
                case "configure":
                    result = EfiStage.ConfigureStageOptions(esp.Selected.VolumeRoot, esp.MediaRoute, opts, bcd, req.DryRun);
                    break;
                case "revert-files":
                    result = EfiStage.RevertLayer1Files(esp.Selected.VolumeRoot, req.DryRun);
                    break;
                case "remove-tpm-state":
                    result = EfiStage.RemoveTpmState(esp.Selected.VolumeRoot, req.ConfirmRemoveTpm, req.DryRun);
                    break;
                default:
                    WriteOut(req.OutFile, "unknown verb: " + req.Verb);
                    return 2;
            }

            var sb = new StringBuilder();
            sb.AppendLine("action: " + result.Action + (result.DryRun ? " (dry-run)" : ""));
            foreach (var step in result.Steps) sb.AppendLine("  " + step);
            if (!result.Ok) sb.AppendLine("refused: " + result.Refusal);
            else sb.AppendLine("result: ok");
            if (!req.DryRun) LogLine(result.Action + " ok=" + result.Ok + (result.Ok ? "" : " refusal=" + result.Refusal));
            WriteOut(req.OutFile, sb.ToString());
            return result.Ok ? 0 : 3;
        }

        static void WriteOut(string path, string text)
        {
            if (!string.IsNullOrEmpty(path)) File.WriteAllText(path, text, new UTF8Encoding(false));
            else Console.WriteLine(text);
        }
    }
}
