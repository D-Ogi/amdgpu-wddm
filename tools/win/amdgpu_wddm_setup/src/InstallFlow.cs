// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the installer does without asking.
//
// Pressing Install in the window, or running install.cmd on the command line, IS the consent for what an
// installation of this driver needs: Windows test mode, and a pause of BitLocker protection for the restarts the
// install makes. The window has no check box, no option button and no greyed-out Install waiting for an answer; the
// plan screen states these changes as information, and the engine does them by itself.
//
// This file holds the rules of that behaviour as plain functions, so the unit tests hold them too: which arguments a
// run carries, which sentences the plan screen states, and how long the countdown of the restart screen is. The
// engine's own side of the same decision is Get-BitLockerPlan in tools/release/installer/common.ps1.
using System.Collections.Generic;
using System.Globalization;
using System.Text.RegularExpressions;

namespace AmdgpuWddmSetup
{
    public static class InstallFlow
    {
        // The countdown of the restart screen, in seconds: it runs down and Windows restarts at its end, whether
        // anybody presses anything or not. "Restart now" shortens it, "Later" calls it off; neither is required.
        public const int RestartCountdownSeconds = 15;

        // The BitLocker states the engine reports in its decision ('off', 'on', 'suspended', 'unknown').
        public const string BitLockerOn = "on", BitLockerUnknown = "unknown";

        // Protection that has to be paused before the start options change. Only a state that was read and says
        // "on": 'off' and 'suspended' need nothing, and a state nobody could read is not pausable (the engine says
        // so in one line and goes on, because a person who cannot read the state cannot answer a question about it
        // either).
        public static bool SuspendBitLocker(string state) { return state == BitLockerOn; }

        // The arguments of an install run that used to carry the user's answers. They are given on every run now:
        // the engine of this package no longer needs them, and an engine of an older release - which a repair set
        // kept on the PC may still hold - reads them and asks nothing either.
        public static string[] ConsentArguments(string bitLockerState)
        {
            var args = new List<string> { "-AcceptTestSigning" };
            if (SuspendBitLocker(bitLockerState)) { args.Add("-BitLocker"); args.Add("Suspend"); }
            return args.ToArray();
        }

        // The sentences the plan screen states about the way Windows starts, in the order it shows them. Information,
        // never a question.
        //   testModeOff: the plan found Windows test mode off, so the install turns it on (check testsigning.inactive)
        //   bitLockerState: the state the engine's decision reports
        //   smartAppControlOff: the plan found Smart App Control on or in evaluation mode, so the install turns it
        //                       off before its first program runs (checks smartappcontrol.on and .evaluation;
        //                       install.ps1, Invoke-SmartAppControlOff). It is the first change of the run, so its
        //                       line comes first.
        //   kernelSigners: Secure Boot is on and a signed Code Integrity policy is active (check KernelSignersCheck;
        //                  install.ps1, Read-KernelTrustRoute). The install does not touch test mode or the start
        //                  options, so one line replaces the test mode and BitLocker lines.
        // No line names the Microsoft Visual C++ runtime: the driver does not need it (BD-389). The llama.cpp extra
        // needs it, and the window never chooses an extra.
        public static string[] PlanChangeIds(bool testModeOff, string bitLockerState, bool smartAppControlOff = false, bool kernelSigners = false, bool efiStage = false, bool cksCode52 = false)
        {
            var ids = new List<string>();
            if (smartAppControlOff) ids.Add("plan.change.smartappcontrol");
            if (cksCode52) ids.Add("plan.change.kernel-signers.code52");
            else if (kernelSigners) ids.Add("plan.change.kernel-signers");
            else if (efiStage)
            {
                ids.Add("plan.change.efi-cks");
                if (bitLockerState == BitLockerOn) ids.Add("plan.change.bitlocker");
                else if (bitLockerState == BitLockerUnknown) ids.Add("plan.change.bitlocker.unknown");
            }
            else if (!testModeOff) ids.Add("plan.change.test-mode.on");
            else
            {
                ids.Add("plan.change.test-mode");
                if (bitLockerState == BitLockerOn) ids.Add("plan.change.bitlocker");
                else if (bitLockerState == BitLockerUnknown) ids.Add("plan.change.bitlocker.unknown");
            }
            return ids.ToArray();
        }

        // The preflight line of the custom kernel signers route.
        public const string KernelSignersCheck = "secureboot.kernel-signers";

        // The preflight lines that make the install turn Smart App Control off.
        public static readonly string[] SmartAppControlOffChecks = { "smartappcontrol.on", "smartappcontrol.evaluation" };

        // The shortcuts of the control application. Both are on, and neither answer holds the install back: the switches
        // below only choose where the shortcuts go. An answer the window shows is stated on the command line, so
        // this run decides over the answer an earlier run of the same install saved.
        // An answer nobody stated (null) passes no switch, exactly as the Windows tuning does: the run that
        // continues an install after a restart has no screen and no answer of its own, and a positive switch would
        // clear the saved negative one, which would put back a shortcut the tester turned off.
        // Get-ControlShortcutPlan in installer\common.ps1 is the engine's side.
        public static string[] ShortcutArguments(bool? startMenu, bool? desktop)
        {
            var args = new List<string>();
            if (startMenu.HasValue) args.Add(startMenu.Value ? "-StartMenuShortcut" : "-NoStartMenuShortcut");
            if (desktop.HasValue) args.Add(desktop.Value ? "-DesktopShortcut" : "-NoDesktopShortcut");
            return args.ToArray();
        }

        // The Nagi wallpaper: set once for each person after the install is verified, unless the
        // box is cleared. The same rule as the shortcuts: an answer nobody stated passes no switch. The engine only
        // records the answer (install.ps1, Release\Wallpaper); Nagi Control App sets the picture.
        public static string[] WallpaperArguments(bool? wallpaper)
        {
            return wallpaper.HasValue ? new[] { wallpaper.Value ? "-Wallpaper" : "-NoWallpaper" } : new string[0];
        }

        // The picture on the start screen, on in the same way. The same null rule carries the
        // choice of an earlier install over a reinstall or an upgrade: an answer nobody stated passes no switch, and
        // the engine then leaves the value the installed driver already has (Get-BootLogoPlan in installer\common.ps1).
        public static string[] BootLogoArguments(bool? bootLogo)
        {
            return bootLogo.HasValue ? new[] { bootLogo.Value ? "-BootLogo" : "-NoBootLogo" } : new string[0];
        }

        // Nagi EFI pre-OS stage (TPM 2.0, Secure Boot, IOMMU, CKS): null passes no switch so a restart continuation
        // preserves the earlier choice.
        public static string[] EfiStageArguments(bool? efiStage)
        {
            return efiStage.HasValue ? new[] { efiStage.Value ? "-EfiStage" : "-NoEfiStage" } : new string[0];
        }

        // Target physical disk for Nagi EFI ESP when explicitly chosen by the user on a multi-disk system.
        public static string[] EfiTargetDiskArguments(bool? efiStage, int? targetDisk)
        {
            if (targetDisk.HasValue && targetDisk.Value >= 0 && (!efiStage.HasValue || efiStage.Value))
                return new[] { "-EfiTargetDisk", targetDisk.Value.ToString(CultureInfo.InvariantCulture) };
            return new string[0];
        }

        // Whether the restart or finish screen should show the UEFI Boot Order reminder (internal NVMe vs removable USB).
        public static bool ShowEfiBootOrderReminder(bool efiStageStaged, string restartReason, string resultMessageId, ViewKind kind)
        {
            if (kind != ViewKind.Restart && kind != ViewKind.Success) return false;
            if (efiStageStaged) return true;
            return restartReason == "restart.efi-cks" || resultMessageId == "result.restart-efi-cks";
        }

        // The run that RunOnce starts after a restart (--continue) tells the engine that nobody asked for it (BD-359):
        // a verification of that run gets a second attempt and records only a pass, so one check that reads a state
        // of the logon that is not final yet cannot mark the installation as failed. An installation replaces a driver
        // of another program only when it is the one from its start. The window passes the switch on every --continue run.
        public static string[] ContinuationArguments(string flow)
        {
            return flow == "continue" ? new[] { "-LogonContinuation" } : new string[0];
        }

        // The driver that the plan screen showed (driver_owner of the decision event). When another program installs its
        // driver between that screen and Install, the engine stops: the person did not see it. An older engine reports
        // nothing, and then the window passes nothing.
        public static string[] SeenDriverArguments(string driverOwner)
        {
            return driverOwner != null && Regex.IsMatch(driverOwner, @"\A[0-9a-f]{64}\z") ? new[] { "-SeenDriverOwner", driverOwner } : new string[0];
        }

        // The options the plan screen may carry, as string ids. They are choices between good outcomes, not
        // permissions: each has a default, and the Install button never waits for one (G-CONSENT allows exactly
        // these controls and no other).
        public static readonly string[] PlanOptionIds = new[] { "tuning.opt-in", "efi.stage", "shortcuts.start-menu", "shortcuts.desktop", "shortcuts.wallpaper", "shortcuts.boot-logo" };

        // The options that are on when the screen opens: a person who installs the driver gets Nagi EFI + CKS and
        // the control app shortcuts by default. The optional Windows tuning is not one of them.
        public static readonly string[] PlanOptionsOnByDefault = new[] { "efi.stage", "shortcuts.start-menu", "shortcuts.desktop", "shortcuts.wallpaper", "shortcuts.boot-logo" };

        // The ids of the controls the plan screen must never carry again: the test-signing check box, the two
        // BitLocker option buttons and the sentence that told the user to answer them. A table that still has words
        // for one of them is a finding of the unit tests, so the words cannot come back without the control.
        public static readonly string[] RemovedConsentIds = new[]
        {
            "consent.title", "consent.test-signing", "consent.test-signing.note",
            "consent.bitlocker", "consent.bitlocker.have-key", "consent.bitlocker.suspend",
            "plan.consent.needed",
        };
    }
}
