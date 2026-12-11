// Unit tests for Control App Nagi USB integration (NagiUsbControl.cs + usb.* localized strings G-NOINT).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using AmdgpuWddm;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void NagiUsbControlTests()
    {
        // 1. CLI parsing positive and negative controls.
        NagiUsbCliRequest req;
        string err;
        Check(NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "list-usb" }, out req, out err) &&
              req.Verb == "list-usb", "nagi-usb: CLI parses list-usb");
        Check(NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "inspect-iso", "--iso", @"D:\Win11.iso" }, out req, out err) &&
              req.Verb == "inspect-iso" && req.IsoPath == @"D:\Win11.iso", "nagi-usb: CLI parses inspect-iso");
        Check(NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "build", "--iso", @"D:\Win11.iso", "--disk", "2", "--dry-run" }, out req, out err) &&
              req.Verb == "build" && req.DiskNumber == 2 && req.DryRun, "nagi-usb: CLI parses build --dry-run");
        Check(!NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "build", "--iso", @"D:\Win11.iso" }, out req, out err),
              "nagi-usb: CLI build without --disk refused");
        Check(!NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "build", "--disk", "-1", "--iso", @"D:\Win11.iso" }, out req, out err),
              "nagi-usb: CLI build with negative disk refused");
        Check(!NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "bogus" }, out req, out err),
              "nagi-usb: CLI unknown verb refused");

        // 2. Elevated argument builder round-trips through TryParseCli.
        var builtArgs = NagiUsbControl.BuildElevatedArgs(new NagiUsbCliRequest
        {
            Verb = "build",
            IsoPath = @"D:\Win11_24H2.iso",
            DiskNumber = 3,
            EfiKitDir = @"C:\Nagi\efi",
            ConfirmErase = true
        });
        NagiUsbCliRequest rt;
        Check(NagiUsbControl.TryParseCli(builtArgs, out rt, out err) &&
              rt.Verb == "build" && rt.DiskNumber == 3 && rt.ConfirmErase && rt.EfiKitDir == @"C:\Nagi\efi",
              "nagi-usb: BuildElevatedArgs round-trips through TryParseCli");

        // 3. Preflight summary positive & negative controls using temp synthetic kit.
        string tmpDir = Path.Combine(Path.GetTempPath(), "nagi-usb-ctrl-ut-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tmpDir);
        try
        {
            byte[] cert = Encoding.ASCII.GetBytes("CONTROL_APP_TEST_X509_CERT");
            byte[] esl = NagiUsbEslReader.BuildX509Esl(cert, new Guid("12345678-1111-2222-3333-444455556666"));
            string stage = Path.Combine(tmpDir, "bc250-stage.efi");
            string pk = Path.Combine(tmpDir, "pk.esl");
            string kek = Path.Combine(tmpDir, "kek.esl");
            string db = Path.Combine(tmpDir, "db.esl");
            string dbx = Path.Combine(tmpDir, "dbx.esl");
            string cip = Path.Combine(tmpDir, NagiUsbConstants.DefaultCksPolicyFileName);
            File.WriteAllBytes(stage, Encoding.ASCII.GetBytes("STAGE"));
            File.WriteAllBytes(pk, esl);
            File.WriteAllBytes(kek, esl);
            File.WriteAllBytes(db, esl);
            File.WriteAllBytes(dbx, new byte[76]);
            File.WriteAllBytes(cip, Encoding.ASCII.GetBytes("CIP"));

            var payload = EfiStageControl.LoadPayloadFromDirectory(tmpDir, "39v5");
            var disk = NagiUsbControl.FixtureDisks()[0];
            var iso = NagiUsbControl.FixtureIso();

            var okSum = NagiUsbControl.SummarizePreflight(disk, iso, payload, false);
            Check(okSum.Ok && okSum.Fat32PartitionBytes == 32UL * NagiUsbConstants.GiB &&
                  okSum.SupportedEditionCount == 1 && okSum.RefusedEditionCount == 1 &&
                  okSum.ImageCopyMode == NagiUsbImageCopyMode.SplitWim,
                  "nagi-usb: preflight succeeds on 64 GiB USB + mixed Pro/Home ISO");

            var nvmeDisk = new NagiUsbDiskInfo { DiskNumber = 0, BusType = "NVMe", SizeBytes = 512UL * NagiUsbConstants.GiB };
            var badDiskSum = NagiUsbControl.SummarizePreflight(nvmeDisk, iso, payload, false);
            Check(!badDiskSum.Ok, "nagi-usb: preflight refuses NVMe disk");
        }
        finally
        {
            try { Directory.Delete(tmpDir, true); } catch (Exception) { }
        }

        // 4. All usb.* localized strings across all 6 languages must pass G-NOINT (PlainWords.Findings).
        var usbTexts = new List<string>();
        foreach (var lang in Strings.Languages)
        {
            StringTable tbl;
            if (!Strings.Tables.TryGetValue(lang, out tbl)) continue;
            foreach (var kv in tbl.Entries)
                if (kv.Key.StartsWith("usb.", StringComparison.Ordinal)) usbTexts.Add(kv.Value.Text);
        }
        Check(usbTexts.Count >= 18 * Strings.Languages.Length, "nagi-usb: all 6 languages have usb.* strings (" + usbTexts.Count + ")");
        var noInt = PlainWords.Findings(usbTexts).ToList();
        Equal(0, noInt.Count, "nagi-usb: all usb.* strings pass PlainWords G-NOINT (" + string.Join("; ", noInt) + ")");
    }
}
