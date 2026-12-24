// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The picture on the start screen: the driver draws the mascot into the firmware's framebuffer while Windows
// starts, so the start screen is not only a spinning ring on black. The switch is the setting BootLogo of the
// driver state (driver/state/catalog.json), which DisplayDrawBootLogo reads (driver/kmd/display.c).
//
// The driver reads the value when it starts, so a change applies at the next restart of Windows. On is the
// release default, so "on" removes the value and "off" writes 0 - the same shape as FanLoadBoost, and for the
// same reason: a removed value reads as absent, which is the default, and no install can undo the person's
// choice by writing the default back over it.
//
// The driver draws the picture only when it reads exactly 1. Absent reads as the default 1. A value that the driver
// state refuses (one outside the values of the catalog) is a failed read, and the driver then uses 0
// (GuardReadSetting, driver/kmd/guard.c), so it draws no picture. The window follows the same rule. A value that the
// snapshot could not read is not "on" here: the row says that the setting cannot be read, and the app does not
// change it, because the helper cannot back up a value that it cannot read.
//
// Two failed reads give two lines. When only this value fails, the driver state refused it, and the driver refuses
// it in the same way, so the line also says that the driver draws no picture. When the snapshot read no value of
// the driver state (RecoverySnapshot.StoreUnreadable), the driver can still read it, so the line says only that the
// setting cannot be read.
//
// Pure: no registry access here. RecoveryProbe reads the value into the snapshot, Recovery.Plan plans the write,
// and the elevated helper writes it.
namespace AmdgpuWddmControl
{
    public static class BootLogoSetting
    {
        public const string ValueName = "BootLogo";
        public const string ActionOn = "boot-logo-on", ActionOff = "boot-logo-off";

        // The entry of settings search (SettingsSearch.Index) and the mark of the check box on the Display page.
        public const string SearchId = "display.boot-logo";

        // The one stored value with which the driver draws the picture (BC250_BOOT_LOGO_DEFAULT, driver/kmd/display.c).
        public const uint OnValue = 1;

        // What the driver does when the value is absent: it draws the picture.
        public const bool ReleaseDefault = true;

        // The stored value read as a yes or no, the way the driver reads it: absent or 1 is on, every other value is off.
        public static bool On(uint? stored) { return stored == null || stored.Value == OnValue; }

        // True when the snapshot could not read the stored value: this value failed, or the snapshot read no value of
        // the driver state (RecoverySnapshot.Unreadable).
        public static bool Unreadable(RecoverySnapshot s) { return s.Unreadable(ValueName); }

        // The card stands wherever the driver is installed, as the hardware pointer row does (HardwarePointerSetting.Shown):
        // a computer without the driver has no setting to show. A snapshot that read no value of the driver state does
        // not know whether the driver is installed, so the card stands and says that the setting cannot be read.
        public static bool Shown(RecoverySnapshot s) { return s != null && (s.DriverInstalled || s.StoreUnreadable()); }

        // The line under the check box: the value that is stored now.
        public static string StateText(RecoverySnapshot s)
        {
            if (s.StoreUnreadable()) return Strings.T("display.boot-logo.store-unreadable");
            if (Unreadable(s)) return Strings.T("display.boot-logo.unreadable");
            return Strings.T(On(s.P(ValueName)) ? "display.boot-logo.state-on" : "display.boot-logo.state-off");
        }

        public static readonly string[] Actions = { ActionOn, ActionOff };

        // Fills the plan for one of the two actions. The return value is the refusal, or null when the plan stands.
        public static string Fill(string action, RecoverySnapshot s, ActionPlan p)
        {
            bool on = action == ActionOn;
            p.Title = on ? "Show the picture on the start screen" : "Do not show the picture on the start screen";
            p.Change = on ? "the driver draws the picture while Windows starts, from its next start"
                : "the driver leaves the start screen as Windows draws it, from its next start";
            p.Effect = "at the next restart of Windows";
            p.Undoable = true;
            if (Unreadable(s))
            {
                p.PlainRefusal = Strings.T("display.boot-logo.refuse.unreadable");
                return "The " + ValueName + " setting cannot be read, so it is not changed.";
            }
            if (on == On(s.P(ValueName)))
            {
                p.PlainRefusal = Strings.T(on ? "display.boot-logo.refuse.on-already" : "display.boot-logo.refuse.off-already");
                return on ? "The picture is shown on the start screen already." : "The picture is not shown on the start screen already.";
            }
            if (on) p.Writes.Add(RegWrite.Remove(Recovery.ParametersPath, ValueName));
            else p.Writes.Add(RegWrite.Dword(Recovery.ParametersPath, ValueName, 0));
            p.Preview.Add(Strings.T("plan.line." + action));
            p.OfferRestart = true;
            return null;
        }
    }
}
