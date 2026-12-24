// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests for Control App Nagi USB integration (NagiUsbControl.cs, Win32 quoting, cross-UAC TOCTOU,
// localized refusal formatting across all 6 languages, and usb.* G-NOINT compliance).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using AmdgpuWddm;
using AmdgpuWddmControl;

static partial class UnitTests
{
    static void NagiUsbControlTests(string repo)
    {
        // 1. MUST-FIX-5: Win32 CommandLineToArgvW quoting (trailing backslashes and embedded quotes).
        Equal("\"\"", NagiUsbControl.QuoteWin32Arg(""), "nagi-usb: QuoteWin32Arg empty");
        Equal("\"C:\\dir\\\\\"", NagiUsbControl.QuoteWin32Arg(@"C:\dir\"), "nagi-usb: QuoteWin32Arg doubles trailing backslash");
        Equal("\"C:\\a\\\"b\\\\\"", NagiUsbControl.QuoteWin32Arg("C:\\a\"b\\"), "nagi-usb: QuoteWin32Arg escapes embedded quote and trailing backslash");
        Equal("\"plain\"", NagiUsbControl.QuoteWin32Arg("plain"), "nagi-usb: QuoteWin32Arg plain token");

        // 2. CLI parsing positive and negative controls (including cross-UAC --expected-* options).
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
        Check(!NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "build", "--disk", "2", "--iso", @"D:\Win11.iso", "--expected-size", "0" }, out req, out err),
              "nagi-usb: CLI build with zero --expected-size refused");
        Check(!NagiUsbControl.TryParseCli(new[] { "--nagi-usb", "bogus" }, out req, out err),
              "nagi-usb: CLI unknown verb refused");

        // 3. MUST-FIX-1: Cross-UAC expected disk identity arguments round-trip cleanly.
        var builtArgs = NagiUsbControl.BuildElevatedArgs(new NagiUsbCliRequest
        {
            Verb = "build",
            IsoPath = @"D:\Win11_24H2.iso",
            DiskNumber = 3,
            EfiKitDir = @"C:\Nagi\efi",
            ExpectedUniqueId = "USB-UID-42",
            ExpectedSerial = "SN-42",
            ExpectedSizeBytes = 64UL * NagiUsbConstants.GiB,
            ExpectedFriendlyName = "SanDisk Extreme",
            OutFile = @"C:\Temp\out.json",
            ConfirmErase = true
        });
        NagiUsbCliRequest rt;
        Check(NagiUsbControl.TryParseCli(builtArgs, out rt, out err) &&
              rt.Verb == "build" && rt.DiskNumber == 3 && rt.ConfirmErase &&
              rt.ExpectedUniqueId == "USB-UID-42" && rt.ExpectedSerial == "SN-42" &&
              rt.ExpectedSizeBytes == 64UL * NagiUsbConstants.GiB && rt.ExpectedFriendlyName == "SanDisk Extreme" &&
              rt.OutFile == @"C:\Temp\out.json",
              "nagi-usb: BuildElevatedArgs round-trips cross-UAC disk identity fields");

        // 4. SHOULD-FIX-4: Temp build JSON parser.
        bool outOk;
        string outCode;
        Check(NagiUsbControl.TryParseBuildOutJson("{\"Ok\":false,\"RefusalCode\":\"disk-toctou\"}", out outOk, out outCode) &&
              !outOk && outCode == "disk-toctou",
              "nagi-usb: TryParseBuildOutJson extracts RefusalCode");

        // 5. Preflight summary positive & negative controls + localized refusal formatting.
        string tmpDir = NewTempDir("nagi-usb-ctrl-ut-");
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
            // The additional terms of the loader, which the stick must carry next to it. The text itself
            // comes from the repository: a title alone is not the terms, and the preflight reads the bytes.
            string terms = Path.Combine(tmpDir, EfiStageConstants.TermsFileName);
            File.Copy(Path.Combine(repo, EfiStageConstants.TermsFileName), terms, true);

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
            Check(!badDiskSum.Ok && badDiskSum.RefusalCode == "disk-not-usb", "nagi-usb: preflight refuses NVMe disk with code");

            var hugeDisk = new NagiUsbDiskInfo { DiskNumber = 4, BusType = "USB", SizeBytes = 256UL * NagiUsbConstants.GiB };
            var hugeSum = NagiUsbControl.SummarizePreflight(hugeDisk, iso, payload, false);
            Check(!hugeSum.Ok && hugeSum.RefusalCode == "disk-too-large", "nagi-usb: preflight refuses 256 GiB USB (128 GiB cap)");

            // A kit without the additional terms of the loader: the stick would pass the loader on without the
            // file that those terms ask for, so the preflight refuses it.
            File.Delete(terms);
            var noTerms = EfiStageControl.LoadPayloadFromDirectory(tmpDir, "39v5");
            Check(string.IsNullOrEmpty(noTerms.TermsFilePath),
                  "nagi-usb: a kit without " + EfiStageConstants.TermsFileName + " loads with no terms path");
            var noTermsSum = NagiUsbControl.SummarizePreflight(disk, iso, noTerms, false);
            Check(!noTermsSum.Ok && noTermsSum.RefusalCode == "efi-kit-missing",
                  "nagi-usb: preflight refuses a kit without the additional terms of the loader");
            // A file with the name of the terms and a title alone: the preflight reads the bytes, so it
            // refuses that as well.
            File.WriteAllText(terms, "# Additional terms for the Nagi EFI loader and the Nagi TPM module\n");
            var stubTerms = EfiStageControl.LoadPayloadFromDirectory(tmpDir, "39v5");
            var stubTermsSum = NagiUsbControl.SummarizePreflight(disk, iso, stubTerms, false);
            Check(!stubTermsSum.Ok && stubTermsSum.RefusalCode == "efi-kit-missing",
                  "nagi-usb: preflight refuses a title in place of the additional terms");
            File.Copy(Path.Combine(repo, EfiStageConstants.TermsFileName), terms, true);

            // Verify localized refusal text never leaks raw English technical strings (BD-386 / db.esl) in Polish.
            string savedLang = Strings.Language;
            try
            {
                Strings.Language = "pl";
                string plDbx = NagiUsbControl.FormatRefusalText("efi-dbx-invalid");
                Check(!plDbx.Contains("BD-386") && !plDbx.Contains("dbx.esl"),
                      "nagi-usb: Polish refusal text is localized without raw BD-386/dbx.esl internals");
            }
            finally { Strings.Language = savedLang; }
        }
        finally
        {
            try { Directory.Delete(tmpDir, true); } catch (Exception) { }
        }

        // 6. All usb.* localized strings across all 6 languages must pass G-NOINT (PlainWords.Findings).
        var usbTexts = new List<string>();
        foreach (var lang in Strings.Languages)
        {
            StringTable tbl;
            if (!Strings.Tables.TryGetValue(lang, out tbl)) continue;
            foreach (var kv in tbl.Entries)
                if (kv.Key.StartsWith("usb.", StringComparison.Ordinal)) usbTexts.Add(kv.Value.Text);
        }
        Check(usbTexts.Count >= 54 * Strings.Languages.Length, "nagi-usb: all 6 languages have all usb.* strings (" + usbTexts.Count + ")");
        var noInt = PlainWords.Findings(usbTexts).ToList();
        Equal(0, noInt.Count, "nagi-usb: all usb.* strings pass PlainWords G-NOINT (" + string.Join("; ", noInt) + ")");

        // 7. BD-604: each refusal the builder and this worker can report has a text in each language, so that
        // none of them reaches the window as the unknown-refusal sentence.
        string[] reportedCodes =
        {
            "step-verify", "step-format", "step-copy-iso", "step-split-image", "step-stage-efi",
            "step-stage-driver", "admin-required", "confirm-required", "winpe-missing"
        };
        string savedForCodes = Strings.Language;
        try
        {
            foreach (var lang in Strings.Languages)
            {
                Strings.Language = lang;
                foreach (var code in reportedCodes)
                    Check(Strings.Has("usb.refuse." + code), "nagi-usb: " + lang + " names the refusal " + code);
            }
        }
        finally { Strings.Language = savedForCodes; }

        // 8. BD-604: the worker puts a refusal code in the JSON the window reads, so only our own code shape
        // goes through, and an empty or strange value becomes the unknown code.
        Equal("step-format", NagiUsbControl.SafeRefusalCode("step-format"), "nagi-usb: SafeRefusalCode keeps our own code");
        Equal("unknown", NagiUsbControl.SafeRefusalCode(null), "nagi-usb: SafeRefusalCode of nothing is unknown");
        Equal("unknown", NagiUsbControl.SafeRefusalCode("  "), "nagi-usb: SafeRefusalCode of blank text is unknown");
        Equal("unknown", NagiUsbControl.SafeRefusalCode("step\"format"), "nagi-usb: SafeRefusalCode refuses a quote");
        Equal("unknown", NagiUsbControl.SafeRefusalCode("Step-Format"), "nagi-usb: SafeRefusalCode refuses capital letters");
    }
}
