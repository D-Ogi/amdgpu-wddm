// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The driver's start and recovery states and the five safe actions on them, as pure functions over one snapshot:
// what each state means in plain English, the one action recommended for it, and for every action either a refusal
// or the exact registry writes it makes. The window, the dry run (--action X --dry-run) and the elevated helper
// (--action X) all plan through this file, so what a tester confirms, what a dry run prints and what the helper
// writes are the same list. RecoveryActions.cs reads the snapshot and executes a plan; nothing here touches the
// registry, the driver or a process.
//
// Sources of the rules (KMD 0.7.197, driver/kmd):
//   interop.c / interop_policy.c   EnableGpuPresentBlit, EnableCddDwmInterop (absent = 1), InteropClosedReason,
//                                  InteropLastState (effective | requested << 8), read at the next driver start
//   guard.c                        UnconfirmedStarts: at BC250_MAX_UNCONFIRMED_STARTS (2) the driver refuses to start
//                                  (a record in the driver state store, DriverStateOpenData, not the raw Parameters key)
//   dpm.c                          DpmMode, DpmMaxMHz, DpmPending/DpmConfirmed, read at the next driver start
//   start_health.c                 the confirmation milestone; the release's start-confirm-core.ps1
//                                  (Test-StartConfirmEligible) is the rule this app applies before it confirms
// and the release's desktop router (HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter): with RequireKmdSwitches 1 DWM loads
// the GPU desktop UMD only when DwmForceCpu is 0 and InteropLastState has both effective bits.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using AmdgpuWddm;

namespace AmdgpuWddmControl
{
    // Everything the rules look at, read once. Serializable (JavaScriptSerializer) for --snapshot and the dry run.
    public sealed class RecoverySnapshot
    {
        public bool DriverInstalled { get; set; }                   // the driver state store opens (DriverState.cs)
        public bool RouterInstalled { get; set; }                   // SOFTWARE\amdgpu-wddm\DesktopRouter exists
        public Dictionary<string, long> Parameters { get; set; }    // DWORD values at the root of the driver state store (absent: not listed)
        public int StateSchema { get; set; }                        // 2: common service state; 0: old saved snapshot
        public Dictionary<string, long> ParameterOverrides { get; set; } // raw values, distinct from effective defaults
        public long? DwmForceCpu { get; set; }
        // BD-296: the driver's copy of the kill switch (Parameters DwmForceCpu, RouteSwitch.cs). DriverRouteCopy says
        // what the probe found: "absent", "dword" (the number is in DwmForceCpuDriver), "no-key" (no Parameters key),
        // "type <kind>" or "error: <text>". Null: an older recorded snapshot that did not read it; the plans then
        // judge the router's copy alone, as before BD-296.
        public string DriverRouteCopy { get; set; }
        public long? DwmForceCpuDriver { get; set; }
        public long? RequireKmdSwitches { get; set; }
        public string DriverError { get; set; }                     // null when the escapes answered
        public bool ReadFailed { get; set; }                        // the probe itself failed: nothing is known (497.4)
        public InteropState Interop { get; set; }
        public StartHealthState Health { get; set; }
        public DpmState Dpm { get; set; }
        public string DwmRoute { get; set; }                        // gpu, cpu or unknown
        public string DwmRouteDetail { get; set; }
        public bool GpuDesktopModules { get; set; }                 // the GPU route's UMDs are installed
        public bool TaskFound { get; set; }
        // BD-141: why the start-confirm task could not be read, when no source found it and at least one source was
        // refused or failed (an app without administrator rights is refused a task that runs as Local System).
        // Null: every source answered, so TaskFound false means the task is absent. An older snapshot has no
        // member, which reads as answered.
        public string TaskReadError { get; set; }
        public long? TaskResult { get; set; }
        public string TaskLastRun { get; set; }
        public string ConfirmLogLast { get; set; }
        // The newest "exit N:" line of start-confirm.log, which every user can read: its time (UTC, as the log
        // writes it) and its exit code. The task's own evidence when the task itself cannot be read (BD-141).
        public string ConfirmLogRunUtc { get; set; }
        public long? ConfirmLogExit { get; set; }
        public Dictionary<string, long> DefaultParameters { get; set; }     // manifest.json "defaults"; null: none
        public Dictionary<string, long> DefaultRouter { get; set; }
        public Dictionary<string, long> DefaultGraphicsDrivers { get; set; }
        public string DefaultsError { get; set; }
        // How long Windows waits for the graphics before it resets them (TdrSetting.cs): the stored number of seconds,
        // null when nothing is stored (Windows waits TdrSetting.WindowsDefault then). TdrError names why the value
        // could not be read; null means it was read. An old recorded snapshot has neither member, which reads as
        // "nothing stored, read without trouble" and plans the release default, as a fresh machine does.
        public long? TdrDelay { get; set; }
        public string TdrError { get; set; }
        // The hardware mouse pointer (HardwarePointerSetting.cs): EnableHardwarePointer as stored in the Parameters
        // key, read raw (it is not a setting of the state catalog); null when nothing is stored. HardwarePointerError
        // names why it could not be read. An old recorded snapshot has neither member, which reads as "nothing stored".
        public long? HardwarePointerValue { get; set; }
        public string HardwarePointerError { get; set; }

        // "Record game logs" (GameLog.cs): the stored instant at which recording stops, as a UTC FILETIME, or null
        // when nothing is stored (recording is off). GameLogError names why the value could not be read.
        public long? GameLogUntil { get; set; }
        public string GameLogError { get; set; }
        // How many log files the folder holds and how many bytes they are, for the window and the support report.
        public int GameLogFiles { get; set; }
        public long GameLogBytes { get; set; }
        // The desktop compositor of the active interactive session (BD-060): what is running now, and every DWM the
        // observers saw in this session of this boot, this reading included.
        public DwmReading DwmNow { get; set; }
        public DwmObservations DwmHistory { get; set; }
        // The newest DwmForceCpu write that read back (route-written.json, written by the helper after the read-back):
        // its time and the value written (null: removed). A backup alone is an attempt, not a write.
        public string RouteWrittenUtc { get; set; }
        public long? RouteWrittenValue { get; set; }
        // The CU snapshot of this start (null: READ failed).
        public CuModeState Cu { get; set; }
        // The values of the driver state that the snapshot could not read, so that such a value is unreadable, never
        // absent (Parameters lists readable DWORDs only): every value whose read failed, a CU value that exists with
        // another type than REG_DWORD, and one marker line when the whole store cannot be read (RecoveryProbe.Read).
        public List<string> UnreadableValues { get; set; }
        // The tuning surfaces of this start (null: the read failed). Both are read on every poll, because a trial's
        // countdown runs in the driver and the window only reports what it reads.
        public CurveState Curve { get; set; }
        public CpuState Cpu { get; set; }
        // The case fan control of this start (null: the read failed or the driver has none).
        public FanState Fan { get; set; }
        // A setter run of this boot could not flush or verify its writes (cu-unflushed.json): no next-start prediction.
        public bool CuNotDurable { get; set; }
        // Per-game switches: image -> Experiment as stored ("" for a key without the value), and the release's
        // recommended ones (manifest.json defaults.d3d12_applications; null: none).
        public Dictionary<string, string> GameProfiles { get; set; }
        public Dictionary<string, string> DefaultApplications { get; set; }
        // The Graphics and Vulkan settings keys (GraphicsSettings.cs): every existing key of the two roots and of their
        // games, with all their values. Null: the read failed.
        public List<GfxKey> GfxKeys { get; set; }
        // What the driver wrote at this start about its own switches (DriverFeatures.cs): the volatile records under
        // Features, absent when the driver wrote none. An older snapshot has no member, which reads as none.
        public Dictionary<string, long> Features { get; set; }
        // The boot settings of Windows that the full-resolution start changes (ScaledStart.cs, BD-196). Null: not read,
        // which is every reading without administrator rights; the helper reads them for that action only.
        public BcdGlobalSettings Bcd { get; set; }
        // EFI stage state (EfiStageControl.cs, docs/design/efi-stage-management.md). Null: not read.
        public EfiStageSnapshot EfiStage { get; set; }

        public RecoverySnapshot() { Parameters = new Dictionary<string, long>(); DwmRoute = "unknown"; }

        public uint? Feature(string name)
        {
            long v;
            return Features != null && Features.TryGetValue(name, out v) ? (uint?)(uint)v : null;
        }

        // The marker line of UnreadableValues when the probe cannot open or list the driver state (RecoveryProbe.Read).
        public const string StoreUnreadableMarker = "(the driver's settings key cannot be read)";

        // True when the snapshot read no value of the driver state, so that no value is known, its absence included:
        // the probe failed before the driver state (WindowReading.Read: ReadFailed, no driver, no list), or it could
        // not open or list the store (ReadFailed and the marker line).
        public bool StoreUnreadable()
        {
            return ReadFailed && (!DriverInstalled || (UnreadableValues != null && UnreadableValues.Contains(StoreUnreadableMarker)));
        }

        // True when the snapshot could not read the value of that name: the name is in UnreadableValues, or no value
        // of the store was read (StoreUnreadable). A recorded snapshot without the list and without ReadFailed reads as
        // one that read every value.
        public bool Unreadable(string name)
        {
            return StoreUnreadable() || (UnreadableValues != null && UnreadableValues.Contains(name));
        }

        public CuStored StoredCu()
        {
            if (UnreadableValues != null && UnreadableValues.Count > 0) return new CuStored { Unreadable = true };
            return new CuStored { Mode = P("CuMode"), Disable = P("CuDisableWgp"), Confirmed = P("CuModeConfirmed"), Pending = P("CuModePending"),
                Closed = P("CuModeClosedReason"), Chosen = P("CuModeChosen"), NotDurable = CuNotDurable };
        }

        public uint? P(string name)
        {
            long v;
            return Parameters != null && Parameters.TryGetValue(name, out v) ? (uint?)(uint)v : null;
        }

        // The stored waiting time for the graphics as a DWORD, or null when nothing is stored or the number is outside
        // the DWORD range (a value of another type is reported through TdrError instead).
        public uint? Tdr()
        {
            return TdrDelay != null && TdrDelay.Value >= 0 && TdrDelay.Value <= uint.MaxValue ? (uint?)(uint)TdrDelay.Value : null;
        }

        // The stored hardware pointer switch as a DWORD, or null when nothing is stored.
        public uint? HardwarePointer()
        {
            return HardwarePointerValue != null && HardwarePointerValue.Value >= 0 && HardwarePointerValue.Value <= uint.MaxValue
                ? (uint?)(uint)HardwarePointerValue.Value : null;
        }

        public bool DriverRunning { get { return DriverError == null && (Interop != null || Health != null || Dpm != null); } }
    }

    public sealed class RegWrite
    {
        public string Path { get; set; }
        public string Name { get; set; }
        public bool Delete { get; set; }
        public string Kind { get; set; }        // DWord, String (the Vulkan settings and an undo) or QWord (the game-log switch and an undo)
        public long Number { get; set; }
        public string Text { get; set; }
        // Removes the key Path itself (Name null). Only a game's empty Graphics or Vulkan key; the helper checks that it
        // has no value and no subkey before it removes it.
        public bool DeleteKey { get; set; }

        public static RegWrite Dword(string path, string name, uint value) { return new RegWrite { Path = path, Name = name, Kind = "DWord", Number = value }; }
        public static RegWrite Qword(string path, string name, long value) { return new RegWrite { Path = path, Name = name, Kind = "QWord", Number = value }; }
        public static RegWrite Str(string path, string name, string value) { return new RegWrite { Path = path, Name = name, Kind = "String", Text = value }; }
        public static RegWrite Remove(string path, string name) { return new RegWrite { Path = path, Name = name, Delete = true }; }
        public static RegWrite RemoveKey(string path) { return new RegWrite { Path = path, DeleteKey = true }; }

        public override string ToString()
        {
            if (ScaledStart.Owns(Path)) return ScaledStart.CommandText(this);
            if (DeleteKey) return @"delete key HKLM\" + Path + " (empty)";
            string where = @"HKLM\" + Path + " " + Name;
            if (Delete) return "delete " + where;
            return "set " + where + " = " + (Kind == "String" ? "\"" + Text + "\"" : Number.ToString(CultureInfo.InvariantCulture)) + " (" + Kind + ")";
        }
    }

    public sealed class ActionPlan
    {
        public string Action, Refusal, Title, Change, Effect;
        // The same refusal in the window's language. Refusal is English for the log and the support report; this one
        // is what the dialog shows. Null: PlainPlan.Refusal maps the English sentence as before.
        public string PlainRefusal;
        public readonly List<RegWrite> Writes = new List<RegWrite>();
        public readonly List<string> Notes = new List<string>();
        public bool ConfirmStart, OfferRestart, RestartCompositor, Undoable = true;
        // enable-driver: clear the driver's count of unconfirmed starts; the driver starts at the next restart of
        // Windows (RecoveryActions.EnableDriver, BD-093). It writes no value of Writes, because the count is outside the allow-list
        // of the actions and of the undo on purpose (StartNotice.cs, GuardReset).
        public bool EnableDriver;
        // game-log-on: the helper also prepares %ProgramData%\amdgpu-wddm\logs\games (its access list) and prunes
        // the folder to GameLog.FolderBytesLimit. No registry value of its own, so it is a flag and not a write.
        public bool GameLogFolder;
        // The plan of a cooler profile also lowers values that the person saved before (OcUnlock.NoteLowered).
        public bool LowersSaved;
        public uint Board;                      // the card that this plan is for: OcUnlock.Board when the plan was made
        public string UndoOf;                  // undo: the backup file it restores
        // The CU setter's steps (section 7 S1-S6), run after Writes, never restored; CuConfirm: the CU CONFIRM escape.
        public CuSetterPlan Cu;
        public bool CuConfirm;
        // The tuning request of this plan (the voltage curve or the processor). It writes no registry value: the
        // helper sends one escape and the driver owns the trial window and the revert (docs/design/tuner.md).
        public TuneRequest Tune;
        // More than one tuning step, in order, for an action that is not itself a tuning action: reset-defaults
        // takes the stored curve, the stored processor settings and the core mask back as well (WU-042). These run
        // after the registry writes and the CU steps, and a refusal of one stops the rest.
        public readonly List<TuneRequest> TuneSteps = new List<TuneRequest>();
        // Only requests to the driver: there is no old value to save, and an empty backup would take the place of the last
        // real one in "Undo".
        public bool OnlySteps { get { return TuneSteps.Count > 0 && Writes.Count == 0 && GameWrites.Count == 0 && Cu == null && !ConfirmStart && !GameLogFolder; } }
        // The notes of this plan in the window's language, for the confirmation dialog. Notes is English for the log and
        // the support report. The risk of a tuning change stands on its card, because its button asks no second time.
        public readonly List<string> PlainNotes = new List<string>();
        // Per-game switches: image -> new Experiment value, "" = remove the game's key. Backed up and undoable per game.
        public readonly SortedDictionary<string, string> GameWrites = new SortedDictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        // The game a game-profile, game-undo or game-redo plan is about (its Graphics and Vulkan writes are in Writes).
        public string GameImage;
        // What the dialog shows (in the window's language): one line per change, then the notes.
        public readonly List<string> Preview = new List<string>();

        public bool Refused { get { return Refusal != null; } }

        public string Text()
        {
            var w = new StringBuilder();
            w.AppendLine("action: " + Action);
            if (Refused) { w.AppendLine("refused: " + Refusal); return w.ToString(); }
            w.AppendLine("change: " + Change);
            w.AppendLine("takes effect: " + Effect);
            foreach (var x in Writes) w.AppendLine("  " + x);
            foreach (var g in GameWrites)
                w.AppendLine("  " + (g.Value.Length == 0 ? "delete HKLM\\" + Profiles.RegistryPath + "\\" + g.Key
                    : "set HKLM\\" + Profiles.RegistryPath + "\\" + g.Key + " " + Profiles.ValueName + " = \"" + g.Value + "\" (String)"));
            foreach (var t in TuneSteps) w.AppendLine("  tuning step " + t.Kind +
                (t.CoreMask != 0 ? ", mask " + t.CoreMask : ""));
            if (Tune != null)
            {
                w.Append("  tuning request " + Tune.Kind);
                if (Tune.Mv != null) w.Append(", curve " + TunerPlan.CurveText(Tune.Mv));
                if (Tune.WindowMs != 0) w.Append(", window " + Tune.WindowMs + " ms");
                if (Tune.MaxMHz != null) w.Append(", clock " + Tune.MaxMHz.Value + " MHz");
                if (Tune.UvSteps != null) w.Append(", undervolt " + Tune.UvSteps.Value + " steps");
                if (Tune.TempC != null) w.Append(", cap " + Tune.TempC.Value + " C");
                if (Tune.CoreMask != 0) w.Append(", cores " + CpuTuning.CoresFor(Tune.CoreMask));
                if (Tune.Kind == "fan-curve") w.Append(", fan profile " + FanCurves.NameOf(Tune.FanProfile) +
                    (Tune.FanC != null ? ", curve " + FanCurves.CurveText(Tune.FanC, Tune.FanPct) : ""));
                if (Tune.Kind == "fan-fixed") w.Append(", fixed " + Tune.FixedPct + " % for " + Tune.TestMs + " ms, lease " + Tune.LeaseMs + " ms, then " + Tune.Then.Kind +
                    (Tune.Then.Kind == "fan-curve" ? " profile " + FanCurves.NameOf(Tune.Then.FanProfile) : "") +
                    (Tune.Then.FanC != null ? " curve " + FanCurves.CurveText(Tune.Then.FanC, Tune.Then.FanPct) : ""));
                w.AppendLine();
            }
            if (Cu != null)
            {
                w.AppendLine("  CU setter, target " + Cu.Target + ", stored before: " + Cu.Before + "; backup for diagnosis only, never restored");
                foreach (var s in Cu.Steps) w.AppendLine("  " + s);
            }
            if (CuConfirm) w.AppendLine("  confirm the 40-core start (CU CONFIRM with the Generation of a fresh READ), then READ again");
            if (ConfirmStart) w.AppendLine("  confirm this driver start (start-health CONFIRM with this start's generation and epoch)");
            if (EnableDriver)
            {
                // Not "HKLM\...\Parameters": the helper writes the driver state store (Win32RegApi), and a reader who
                // copied a raw Parameters path from this line reset a value that the driver does not read (BD-257).
                w.AppendLine("  set " + GuardReset.ValueName + " = 0 (DWord) in the driver state store (" + GuardReset.StoreLocation +
                    ", the value the driver's guard reads), flushed and read back");
                w.AppendLine("  then a kernel restart of the graphics device, a bounded wait for the device and the driver,");
                w.AppendLine("  then the start-health CONFIRM of the new start, and the count to 0 again if it stays unconfirmed");
            }
            if (GameLogFolder)
            {
                w.AppendLine("  prepare %ProgramData%\\" + GameLog.FolderBelowProgramData +
                    " (Administrators and SYSTEM full, Users create files, the creator owns what it wrote)");
                w.AppendLine("  then prune that folder to " + (GameLog.FolderBytesLimit >> 20) + " MiB, oldest first, never the newest file");
            }
            if (RestartCompositor) w.AppendLine("  stop DWM in the active session; Windows starts a new one (operator escape)");
            foreach (var n in Notes) w.AppendLine("note: " + n);
            w.AppendLine("undo: " + (Undoable ? "yes (Undo last action)" : "no"));
            return w.ToString();
        }
    }

    public sealed class StateLine
    {
        public string Topic, Text, Severity, Action, ActionLabel;   // Severity ok | info | warn; Action null: none
    }

    // One backup file, %ProgramData%\amdgpu-wddm\control\backup-<utc>.json: the values an action found before its
    // writes. Undo restores them.
    public sealed class BackupValue
    {
        public string Path { get; set; }
        public string Name { get; set; }
        public bool Existed { get; set; }
        public string Kind { get; set; }
        public long Number { get; set; }
        public string Text { get; set; }
    }

    public sealed class BackupRecord
    {
        public int Schema { get; set; }
        public string Action { get; set; }
        public string[] Args { get; set; }
        public string Utc { get; set; }
        public string RunId { get; set; }
        public bool Undoable { get; set; }
        public bool RestartsDwm { get; set; }    // written by 0.3 and earlier, which restarted DWM; not used now
        public string Undoes { get; set; }      // the backup file an undo restored
        public List<BackupValue> Values { get; set; }
        // Values saved for diagnosis only (the CU setter's, section 7 S6): never restored, never offered by undo.
        public List<BackupValue> Diagnosis { get; set; }
        public string File { get; set; }        // set when read, not stored

        public BackupRecord() { Schema = 1; Values = new List<BackupValue>(); Diagnosis = new List<BackupValue>(); }
    }

    // One DWM process: its id and creation time (a reused id has another creation time), and who saw it first.
    public sealed class DwmInstance
    {
        public int Pid { get; set; }
        public string CreatedUtc { get; set; }      // yyyy-MM-ddTHH:mm:ss.fffZ, so that ordinal order is time order
        public string FirstSeenUtc { get; set; }
        public string Observer { get; set; }        // window, status, report, helper, escape
    }

    // What an observer reads now: the boot (BootId), the active interactive session, the session's start (the
    // creation time of its winlogon) and the session's DWM. A null member was not readable.
    public sealed class DwmReading
    {
        public long? BootId { get; set; }
        public int? Session { get; set; }
        public string SessionStartUtc { get; set; }
        public int? Pid { get; set; }
        public string CreatedUtc { get; set; }
        // The epoch of the installer's record: the boot time and the session's logon time (WTSSessionInfo).
        public string BootUtc { get; set; }
        public string LogonUtc { get; set; }
    }

    // One record of the installer's %ProgramData%\amdgpu-wddm\dwm-baseline.json (tools\release\installer\dwm-session.ps1):
    // the DWM the start-confirm task saw at a logon, keyed by boot time, session and logon time. This app only reads it.
    public sealed class DwmBaselineRecord
    {
        public string BootUtc, LogonUtc, CreatedUtc, RecordedUtc, RecordedBy;
        public int Session, Pid;
    }

    // The DWM instances observers saw in one session of one boot (BD-060). Only a replacement an observer saw counts
    // as a restart; before the first observation the history is unknown. A new boot or session starts a new record.
    public sealed class DwmObservations
    {
        public int Schema { get; set; }
        public long BootId { get; set; }
        public int Session { get; set; }
        public string SessionStartUtc { get; set; }
        public List<DwmInstance> Instances { get; set; }

        public DwmObservations() { Schema = 1; Instances = new List<DwmInstance>(); }
    }

    // dwm-observations.json: one record per session epoch, the newest 8 (another user's session must not erase this
    // one's history).
    public sealed class DwmObservationsFile
    {
        public int Schema { get; set; }
        public List<DwmObservations> Records { get; set; }

        public DwmObservationsFile() { Schema = 2; Records = new List<DwmObservations>(); }
    }

    // route-written.json: the newest DwmForceCpu write that read back. The helper removes it before such a write and
    // writes it after the read-back, so a failed or rolled-back attempt leaves none.
    public sealed class RouteRecord
    {
        public int Schema { get; set; }
        public string Utc { get; set; }
        public long? Value { get; set; }      // null: the value was removed
        public string Action { get; set; }
        public string RunId { get; set; }
    }

    // cu-unflushed.json: the boot in which a CU setter run could not flush or verify its writes (plan 497 decision 1).
    public sealed class CuUnflushedRecord
    {
        public int Schema { get; set; }
        public long BootId { get; set; }
        public string Utc { get; set; }
        public string RunId { get; set; }
    }

    // What one write of dwm-observations.json does: the merged history of this session, the file to write (only valid
    // epochs and instances, this one last) and whether to write it.
    public sealed class CommitPlan
    {
        public DwmObservations Merged;
        public DwmObservationsFile File;
        public bool Write;
    }

    // Lists one process's modules into the buffer and reports the bytes the full list needs (EnumProcessModulesEx).
    public delegate bool EnumModules(IntPtr[] buffer, out int neededBytes);

    // One source's reading of the start-confirm task's last run: local time (before 2000 = never) and result.
    public sealed class TaskRun
    {
        public DateTime? LastRun;
        public long? Result;
        public string Source;
    }

    // One source's answer to "is the start-confirm task there" (BD-141): the task, "no such task" (HRESULT
    // 0x80070002 or 0x80070003, the answer of a reader who may see the folder), "access denied" (0x80070005: a task
    // whose security descriptor gives this reader nothing, which is every task the installer registers for Local
    // System, seen from an app without administrator rights) or any other failure.
    public enum TaskAnswer { Found, Absent, Refused, Failed }

    public sealed class TaskQuery
    {
        public string Source;               // com, wmi
        public TaskAnswer Answer;
        public string Detail;               // the HRESULT and the exception type of a refusal or a failure
    }

    // What the window and the report say about the task, from all sources together.
    public enum TaskPresence { Found, Absent, Unknown }

    public static class Recovery
    {
        public const string ParametersPath = DpmSettings.RegistryPath;
        public const string RouterPath = KmdReply.DesktopRouterPath;
        public const uint MaxUnconfirmedStarts = 2;         // BC250_MAX_UNCONFIRMED_STARTS, driver/kmd/bc250kmd.h
        // StageGuardRefused, enum _BC250_STAGE of driver/kmd/bc250kmd.h: the start the driver's own guard refused
        // (guard.c GuardCheckAndCountStart, STATUS_DEVICE_CONFIGURATION_ERROR). Windows uses Microsoft Basic Display
        // from there, so this is the one stage the sign-in notice and the Home banner act on.
        public const uint StageGuardRefused = 90;
        // start-confirm-core.ps1: $StartConfirmMinReadyMs, $StartConfirmFreshMs, Test-StartConfirmEligible. The unit
        // tests compare these with that file when the build is given it.
        public const ulong ConfirmMinReadyMs = 60000, ConfirmFreshMs = 5000;
        public const uint ConfirmRequiredFlags = 7;         // BC250_START_HEALTH_REQUIRED (FULL | READY | VISIBLE)
        // Why no action restarts the desktop compositor (DWM) any more.
        public const string Bd060Note = "The app does not restart the desktop compositor (DWM): on Windows 11 a DWM restart leaves some apps, for example the Explorer command bar and Task Manager, ignoring mouse clicks until Windows restarts (BD-060).";

        // The only values an action or an undo may write. Never: the temperature limits, firmware paths, the other
        // KMD service values, BIOS or firmware settings, test signing.
        // InteropClosedReason is a driver record that an administrator may delete and nobody but the driver writes
        // (driver/state/catalog.json, access admin_clear); a plan only ever deletes it. DpmClosedReason is not here:
        // its access is "driver", the state client refuses a delete from user mode, and the driver deletes it by
        // itself at the next start that reads a DpmMode other than 0 (driver/kmd/dpm.c, clear_closed). The catalog
        // test (ClosureTests) holds this list to the catalog's access rules.
        public static readonly string[] ParameterNames = new[] { "EnableGpuPresentBlit", "EnableCddDwmInterop", "InteropClosedReason", "DpmMode", "DpmMaxMHz", "CpuTune", "FanLoadBoost", BootLogoSetting.ValueName,
            OcUnlock.TierName, OcUnlock.BoardName, OcUnlock.CpuMaxName, OcUnlock.CpuUvName }
            .Concat(DriverFeatures.ValueNames).ToArray();
        public static readonly string[] RouterNames = { "DwmForceCpu" };
        // Defaults the reset takes from manifest.json (the rest of the release's table is not the app's to touch).
        public static readonly string[] DefaultParameterNames = { "EnableGpuPresentBlit", "EnableCddDwmInterop", "DpmMode", "DpmMaxMHz" };
        // Defaults of the same table that the reset applies through a setter of its own instead of a plain write
        // (BD-077): the graphics cores go through the CU setter, which also clears an old confirmation and mask.
        // CpuTune goes with the tuning page's standard steps (TunerPlan.StandardSteps), which write it only when
        // the stored value differs. They are release defaults all the same, so the note about the settings
        // left to the installer leaves them out, and a release that names none of them keeps the old behaviour of
        // the action.
        public static readonly string[] SetterParameterNames = { "CuMode", "CpuTune" };

        // Not offered in the window, refused without --accept-bd060: for a desktop that does not respond.
        public const string OperatorEscape = "restart-compositor";

        public static readonly string[] Actions = { "reopen-gpu-path", "desktop-gpu", "desktop-cpu", "confirm-start", "enable-dpm", "set-clocks", "reset-defaults", "undo",
            // The one click back from everything the driver closed by itself after an unclean end (BD-181): the same
            // set a repair install reopens, in one action. The single actions above stay as they are.
            ClosureNotice.ActionName,
            // The one click back from Microsoft Basic Display after the driver's guard refused a start: the count of
            // unconfirmed starts to zero; the driver starts at the next restart of Windows (RecoveryActions.EnableDriver).
            "enable-driver",
            "cu-mode", "cu-confirm", "game-profile", "game-undo", "game-redo",
            // The tuning page. cpu-enable and cpu-disable write a value; the next ten send one escape each. cpu-clock is
            // the speed card (CpuSpeed.cs): its first step writes the profile, its second one sends the trial.
            "tune-trial", "tune-keep", "tune-stop", "tune-reset", "cpu-enable", "cpu-disable", "cpu-readback",
            "cpu-trial", "cpu-keep", "cpu-stop", "cpu-reset", "core-mask", CpuSpeed.Action,
            // The case fan card of the Performance page: one escape each, and the driver stores the choice.
            // fan-boost-on and fan-boost-off are the card's one registry switch (FanLoadBoost, fan.md rule 10).
            "fan-auto", "fan-curve", "fan-test", "fan-boost-on", "fan-boost-off",
            // The picture on the start screen (BootLogoSetting.cs).
            BootLogoSetting.ActionOn, BootLogoSetting.ActionOff,
            // The graphics settings for all games (the Graphics page); a game's own ones go with game-profile.
            "graphics-defaults",
            // How long Windows waits for the graphics before it resets them (TdrSetting.cs, BD-079).
            "tdr-delay",
            // The overclock unlock by cooling type (OcUnlock.cs): the tier and the board it belongs to.
            OcUnlock.Action,
            // "Record game logs" (GameLog.cs): the timed diagnostic switch of the Help page.
            "game-log-on", "game-log-off",
            // The driver's own switches of the Graphics page (DriverFeatures.cs): the second queue for calculations
            // and the hardware acceleration of classic Windows drawing.
            "compute-queue-on", "compute-queue-off", "gdi-accel-on", "gdi-accel-off",
            // The hardware mouse pointer (HardwarePointerSetting.cs), a raw value of the Parameters key.
            HardwarePointerSetting.ActionOn, HardwarePointerSetting.ActionOff,
            // The full resolution after a scaled start of the screen (ScaledStart.cs, BD-196): two boot settings.
            ScaledStart.Action };

        public static bool Allowed(string path, string name)
        {
            if (RouteSwitch.Owns(path, name)) return true;
            if (HardwarePointerSetting.Allowed(path, name)) return true;
            if (ScaledStart.Allowed(path, name)) return true;
            if (string.Equals(path, ParametersPath, StringComparison.OrdinalIgnoreCase)) return ParameterNames.Contains(name);
            if (string.Equals(path, RouterPath, StringComparison.OrdinalIgnoreCase)) return RouterNames.Contains(name);
            if (TdrSetting.Allowed(path, name)) return true;
            if (GameLog.Allowed(path, name)) return true;
            return GraphicsSettings.Allowed(path, name);
        }

        // ---- the desktop route's kill switch (BD-296) ----------------------------------------------------------
        // DwmForceCpu has two copies, the router's and the driver's (RouteSwitch.cs). A plan never names one copy
        // alone: every plan that changes the route adds both through RouteWrites, the router's copy first, and the
        // helper writes the pair with one RouteSwitch.Write call (RecoveryActions.Apply). RoutePairError is the
        // rule; the helper checks it before it writes anything, and the unit tests check it over every plan.
        public static RegWrite[] RouteWrites(uint? value)
        {
            return RouteSwitch.Paths.Select(path => value == null ? RegWrite.Remove(path, RouteSwitch.ValueName)
                : RegWrite.Dword(path, RouteSwitch.ValueName, value.Value)).ToArray();
        }

        public static bool IsRouteWrite(RegWrite w) { return w != null && !w.DeleteKey && RouteSwitch.Owns(w.Path, w.Name); }

        // Null when every route write of the list is a pair: the router's copy, then at once the driver's copy with
        // the same change. Else the reason.
        public static string RoutePairError(IList<RegWrite> writes)
        {
            for (int i = 0; i < writes.Count; i++)
            {
                var w = writes[i];
                if (!IsRouteWrite(w)) continue;
                if (RouteSwitch.IsDriverCopy(w.Path))
                    return "the driver's copy of " + RouteSwitch.ValueName + " is planned without the router's copy before it";
                var twin = i + 1 < writes.Count ? writes[i + 1] : null;
                if (!IsRouteWrite(twin) || !RouteSwitch.IsDriverCopy(twin.Path))
                    return "the router's copy of " + RouteSwitch.ValueName + " is planned without the driver's copy after it";
                if (twin.Delete != w.Delete || (!w.Delete && (twin.Kind != "DWord" || w.Kind != "DWord" || twin.Number != w.Number)))
                    return "the two copies of " + RouteSwitch.ValueName + " are planned with different changes (" + w + "; " + twin + ")";
                i++;
            }
            return null;
        }

        // The value an undo or a rollback puts back into both copies, from the backup of the router's copy (the
        // driver's copy when a backup has no router copy). Absent stays absent; a DWORD stays itself; a value of
        // another type was the CPU route for the router, so it comes back as 1.
        public static uint? RouteBackupValue(IEnumerable<BackupValue> values)
        {
            var copies = values.Where(v => RouteSwitch.Owns(v.Path, v.Name)).ToList();
            var v0 = copies.FirstOrDefault(v => !RouteSwitch.IsDriverCopy(v.Path)) ?? copies.FirstOrDefault();
            if (v0 == null || !v0.Existed) return null;
            return v0.Kind == "DWord" && v0.Number >= 0 && v0.Number <= uint.MaxValue ? (uint)v0.Number : 1u;
        }

        // The driver's copy holds value (null: absent). An older snapshot that did not read the copy answers yes, so
        // its plans judge the router's copy alone.
        static bool DriverCopyHolds(RecoverySnapshot s, uint? value)
        {
            if (s.DriverRouteCopy == null) return true;
            if (value == null) return s.DriverRouteCopy == "absent";
            return s.DriverRouteCopy == "dword" && s.DwmForceCpuDriver == value.Value;
        }

        // The two copies differ (BD-296). Null when the snapshot did not read the driver's copy.
        public static bool? RouteCopiesDiffer(RecoverySnapshot s)
        {
            if (s.DriverRouteCopy == null) return null;
            return !DriverCopyHolds(s, s.DwmForceCpu == null ? (uint?)null : (uint)s.DwmForceCpu.Value);
        }

        public static string DriverRouteCopyText(RecoverySnapshot s)
        {
            if (s.DriverRouteCopy == null) return "not read";
            if (s.DriverRouteCopy == "dword") return (s.DwmForceCpuDriver ?? 0).ToString(CultureInfo.InvariantCulture);
            if (s.DriverRouteCopy == "no-key") return "no Parameters key";
            return s.DriverRouteCopy;
        }

        // The CU setter's set only (G-PLAN): CuMode written as 40 or as 24, and CuDisableWgp, CuModeConfirmed and
        // CuModeClosedReason removed. CuMode is never removed: the stock choice is written out (BD-077).
        public static bool CuAllowed(RegWrite w)
        {
            if (!string.Equals(w.Path, ParametersPath, StringComparison.OrdinalIgnoreCase)) return false;
            if (w.Name == "CuMode") return !w.Delete && w.Kind == "DWord" && (w.Number == CuMode.Full || w.Number == CuMode.Stock);
            return (w.Name == "CuDisableWgp" || w.Name == "CuModeConfirmed" || w.Name == "CuModeClosedReason") && w.Delete;
        }

        // A game's Experiment value (WU-015, WU-020a): HKLM\SOFTWARE\amdgpu-wddm\D3D12\Applications\<image> only.
        public static bool GameAllowed(string image, string value)
        {
            return Profiles.IsValidImage(image) && (value.Length == 0 || Profiles.IsValidValue(value));
        }

        public static string GamePath(string image) { return Profiles.RegistryPath + "\\" + image; }

        // The actions about ONE game's settings: they take --image and nothing else does. The name of an action is
        // not the test (game-log-on and game-log-off also begin with "game-", and the prefix test used to make the
        // helper demand an image for them).
        public static readonly string[] GameImageActions = { "game-profile", "game-undo", "game-redo" };

        public static bool AboutOneGame(string action) { return GameImageActions.Contains(action); }

        // ---- the decision rules ----------------------------------------------------------------------------------

        // Test-StartConfirmEligible of start-confirm-core.ps1, field for field, display branch only. The task's
        // no-output branch (BD-343) is not offered here: a start this window can show on has a display.
        // KMD 0.7.198 (BC250_KMD_VERSION 0x000700C6) fixed BD-059: a normal restart keeps the GPU desktop path open,
        // so a close mark from it means the last session really ended unclean. null: no driver reply gives the version.
        public const uint Bd059FixedVersion = 0x000700C6;

        public static bool? Bd059Fixed(RecoverySnapshot s)
        {
            uint v = s.Interop != null && s.Interop.Version != 0 ? s.Interop.Version
                : s.Health != null && s.Health.Version != 0 ? s.Health.Version
                : s.Dpm != null ? s.Dpm.Version : 0;
            if (v == 0) return null;
            return v >= Bd059FixedVersion;
        }

        public static bool ConfirmEligible(StartHealthState h)
        {
            return h != null && (h.Flags & ConfirmRequiredFlags) == ConfirmRequiredFlags && h.Completed > 0 &&
                h.ReadyAgeMs >= ConfirmMinReadyMs && (h.LastCompletionAgeMs <= ConfirmFreshMs || (h.Flags & StartHealthState.Quiet) != 0);
        }

        public static bool Confirmed(StartHealthState h)
        {
            return h != null && (h.Flags & (StartHealthState.Full | StartHealthState.Confirmed)) == (StartHealthState.Full | StartHealthState.Confirmed);
        }

        // Whether this start needs a confirmation from the person. The KMD's confirmed flag belongs to one epoch of
        // the start health, and the epoch moves on with every change of the picture's visibility (a monitor that
        // sleeps, a mode change), so a start the logon task confirmed reads as unconfirmed again later (b21, lab
        // 2026-10-07: confirmed at epoch 5, flags 7 at epoch 7). The boot-loop guard is what decides whether the
        // next start runs: the driver adds one at every start and only a confirmation clears it. A running driver
        // with UnconfirmedStarts 0 and no clock trial pending was confirmed, so the window does not ask again.
        public static bool StartConfirmed(RecoverySnapshot s)
        {
            if (s == null) return false;
            if (Confirmed(s.Health)) return true;
            return s.DriverRunning && s.P("UnconfirmedStarts") == 0u && s.P("DpmPending") == null;
        }

        // The driver's own guard refused this start, so Windows draws the screen with Microsoft Basic Display: the
        // driver gives no answer and either the count of unconfirmed starts has reached the limit or the last stage
        // the driver recorded is the refusal itself. One rule for the sign-in notice (StartNotice.Decide), the Home
        // banner and the support view, so the three never disagree about the same machine.
        public static bool GuardRefused(RecoverySnapshot s)
        {
            if (s == null || s.ReadFailed || !s.DriverInstalled) return false;
            return StartNotice.Decide(new StartReading
            {
                Read = true, Installed = true, Running = s.DriverRunning,
                UnconfirmedStarts = s.P("UnconfirmedStarts"), LastStage = s.P("LastStage"), DriverError = s.DriverError,
            }) == StartNoticeCase.Guard;
        }

        // Why a reading is not eligible; null when it is. requireFresh false: the window's check, where the last
        // presentation may be a few seconds old; the helper applies the full rule (and waits briefly for freshness).
        public static string ConfirmBlocker(StartHealthState h, bool requireFresh)
        {
            if (h == null) return "the driver gave no start reading";
            if ((h.Flags & StartHealthState.Full) == 0) return "this is not a full driver start (flags " + h.Flags + ")";
            if ((h.Flags & StartHealthState.Ready) == 0) return "the driver start has not finished";
            if ((h.Flags & StartHealthState.Visible) == 0)
                return (h.Flags & StartHealthState.NoOutput) != 0
                    ? "this start has no output (no firmware display and no monitor connected); the start-confirm task confirms such a start after 60 seconds of a ready driver"
                    : "no picture has reached the screen through the driver yet";
            if (h.Completed == 0) return "the GPU has not completed any work yet";
            if (h.ReadyAgeMs < ConfirmMinReadyMs)
                return "the driver must run for 60 seconds first (" + ((ConfirmMinReadyMs - h.ReadyAgeMs + 999) / 1000) + " s left)";
            if (requireFresh && h.LastCompletionAgeMs > ConfirmFreshMs && (h.Flags & StartHealthState.Quiet) == 0)
                return "the GPU has not completed work in the last 5 seconds (last " + (h.LastCompletionAgeMs / 1000) + " s ago); move the mouse or open a window and try again";
            return null;
        }

        // Both interop switches open for the start that runs now: the escape when the driver answers (a decided
        // start), and the value the router itself reads (InteropLastState). Either one closed is closed.
        public static bool SwitchesOpenNow(RecoverySnapshot s)
        {
            uint both = InteropState.SwitchBlit | InteropState.SwitchCdd;
            var last = s.P("InteropLastState");
            if (last == null || (last.Value & both) != both) return false;
            if (s.Interop != null && ((s.Interop.Flags & InteropState.FlagValid) == 0 || (s.Interop.Effective & both) != both)) return false;
            return true;
        }

        // The switches as the next start will read them: absent = 1, 1 = on.
        public static bool SwitchesRequested(RecoverySnapshot s)
        {
            var blit = s.P("EnableGpuPresentBlit");
            var cdd = s.P("EnableCddDwmInterop");
            return (blit == null || blit == 1) && (cdd == null || cdd == 1);
        }

        public static string InteropReasonText(uint reason)
        {
            switch (reason)
            {
                case 0: return "open as requested";
                case 1: return "switched off in the settings";
                case 2: return "a switch holds an invalid value";
                case 4: return "closed by the driver after a shutdown it took as unclean";
                case 5: return "a setting could not be read";
                case 6: return "open as requested, after one shutdown the driver took as unclean";
                case 7: return "no full driver start";
                default: return "reason " + reason;
            }
        }

        public static string InteropEndText(uint end)
        {
            return end == 1 ? "the device stopped with the path in use" : end == 2 ? "the last desktop device on the path closed" : "none recorded";
        }

        // enum _BC250_STAGE, driver/kmd/bc250kmd.h.
        public static string StageText(uint stage)
        {
            switch (stage)
            {
                case 0: return "none";
                case 10: return "driver loaded";
                case 20: return "device added";
                case 30: return "start begun";
                case 31: return "start: boot-loop guard passed";
                case 32: return "start: device information";
                case 33: return "start: display taken over from the firmware";
                case 34: return "start: frame buffer mapped";
                case 35: return "start: registers mapped";
                case 39: return "start finished";
                case 50: return "first display mode set";
                case 60: return "first frame presented";
                case 61: return "first frame finished";
                case 70: return "stop begun";
                case 79: return "stopped";
                case 90: return "refused to start (boot-loop guard)";
                case 91: return "start failed";
                default: return "stage " + stage;
            }
        }

        // LastTaskResult of the release's "amdgpu-wddm start confirm" task (start-confirm-core.ps1 exit codes).
        // The newest run that any source reports. On the lab (678e770c, --status elevated from an SSH shell in session 0)
        // the Task Scheduler COM object said "never, 0x41303" for the task (a group principal, Administrators) that had
        // run, while Get-ScheduledTaskInfo (the WMI provider) reported the run; a source without a run must not hide one.
        public static TaskRun NewestTaskRun(IEnumerable<TaskRun> readings)
        {
            var list = (readings ?? Enumerable.Empty<TaskRun>()).Where(r => r != null).ToList();
            return list.Where(r => r.LastRun != null && r.LastRun.Value.Year >= 2000).OrderBy(r => r.LastRun.Value).LastOrDefault() ?? list.FirstOrDefault();
        }

        // BD-141: an HRESULT of the Task Scheduler (ITaskFolder.GetTask through the COM object, error_Code of the WMI
        // provider's MSFT_WmiError) as one source's answer. Measured on Windows 11 26200 from a session without
        // administrator rights: a task name that does not exist gives 0x80070002 and a task the reader may not see
        // (the root folder's inheritable entries grant tasks to Administrators, SYSTEM and the creator owner only)
        // gives 0x80070005, from both sources alike.
        public static TaskAnswer TaskAnswerOf(int hresult)
        {
            switch (unchecked((uint)hresult))
            {
                case 0: return TaskAnswer.Found;
                case 0x80070002: case 0x80070003: return TaskAnswer.Absent;
                case 0x80070005: return TaskAnswer.Refused;
                default: return TaskAnswer.Failed;
            }
        }

        // Found when any source has the task. Absent only when a source answered "no such task" and none was
        // refused: a refusal means the task may be there unseen. Everything else is unknown, never "not installed".
        public static TaskPresence Presence(IEnumerable<TaskQuery> queries)
        {
            var list = (queries ?? Enumerable.Empty<TaskQuery>()).Where(q => q != null).ToList();
            if (list.Any(q => q.Answer == TaskAnswer.Found)) return TaskPresence.Found;
            if (list.Any(q => q.Answer == TaskAnswer.Absent) && !list.Any(q => q.Answer == TaskAnswer.Refused)) return TaskPresence.Absent;
            return TaskPresence.Unknown;
        }

        // The snapshot's reading of the task: found, absent (TaskReadError null) or unknown (TaskReadError names why).
        public static TaskPresence Presence(RecoverySnapshot s)
        {
            return s.TaskFound ? TaskPresence.Found : s.TaskReadError == null ? TaskPresence.Absent : TaskPresence.Unknown;
        }

        // Why the sources could not say, for TaskReadError: each refusal or failure with its detail.
        public static string TaskReadErrorText(IEnumerable<TaskQuery> queries)
        {
            var bad = (queries ?? Enumerable.Empty<TaskQuery>()).Where(q => q != null && (q.Answer == TaskAnswer.Refused || q.Answer == TaskAnswer.Failed)).ToList();
            if (bad.Count == 0) return "no source answered";
            return string.Join("; ", bad.Select(q => q.Source + " " + (q.Answer == TaskAnswer.Refused ? "access denied" : "failed") + (string.IsNullOrEmpty(q.Detail) ? "" : " (" + q.Detail + ")")));
        }

        static readonly System.Text.RegularExpressions.Regex ConfirmExitLine = new System.Text.RegularExpressions.Regex(
            @"^(?<utc>\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d+)?Z) \+\s*[0-9.]+s exit (?<code>-?\d+): ", System.Text.RegularExpressions.RegexOptions.CultureInvariant);

        // The newest run of the task in start-confirm.log (start-confirm.ps1 writes one "exit N: reason" line at the
        // end of each run, '{utc} +{seconds}s {text}'): its time as "yyyy-MM-dd HH:mm UTC" and its exit code. Null
        // when the log has no such line.
        public static TaskRun ConfirmLogRun(IEnumerable<string> lines)
        {
            TaskRun last = null;
            foreach (var l in lines ?? Enumerable.Empty<string>())
            {
                var m = ConfirmExitLine.Match((l ?? "").Trim());
                long code;
                DateTime utc;
                if (!m.Success || !long.TryParse(m.Groups["code"].Value, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out code)) continue;
                if (!DateTime.TryParse(m.Groups["utc"].Value, CultureInfo.InvariantCulture, DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out utc)) continue;
                last = new TaskRun { LastRun = DateTime.SpecifyKind(utc, DateTimeKind.Utc), Result = code, Source = "log" };
            }
            return last;
        }

        public static string ConfirmLogRunText(TaskRun r)
        {
            return r == null || r.LastRun == null ? null : r.LastRun.Value.ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture) + " UTC";
        }

        // The lines of a log another process may be writing (start-confirm.log: the task appends with
        // File.AppendAllText, which opens the file for writing and shares Read only). File.ReadAllLines asks for
        // FileShare.Read, which does not admit that writer, so it fails with a sharing violation while the task runs;
        // FileShare.ReadWrite | Delete does not conflict with it. At most the last limit bytes; null when the file is
        // absent or cannot be read.
        public static List<string> SharedLogLines(string path, int limit = 256 * 1024)
        {
            try
            {
                using (var f = new System.IO.FileStream(path, System.IO.FileMode.Open, System.IO.FileAccess.Read, System.IO.FileShare.ReadWrite | System.IO.FileShare.Delete))
                {
                    long skip = Math.Max(0, f.Length - limit);
                    f.Seek(skip, System.IO.SeekOrigin.Begin);
                    var lines = new List<string>();
                    using (var r = new System.IO.StreamReader(f, Encoding.UTF8, true))
                        for (string l; (l = r.ReadLine()) != null; ) lines.Add(l);
                    if (skip > 0 && lines.Count > 0) lines.RemoveAt(0);         // the first line was cut by the seek
                    return lines;
                }
            }
            catch (Exception) { return null; }
        }

        public static string LastLine(IEnumerable<string> lines)
        {
            var kept = (lines ?? Enumerable.Empty<string>()).Where(l => l != null && l.Trim().Length > 0).ToArray();
            return kept.Length == 0 ? null : kept[kept.Length - 1].Trim();
        }

        public static string TaskLastRunText(TaskRun r)
        {
            return r == null || r.LastRun == null ? null : r.LastRun.Value.Year < 2000 ? "never" : r.LastRun.Value.ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture);
        }

        public static string TaskResultText(long? result)
        {
            if (result == null) return "unknown";
            switch (result.Value)
            {
                case 0: return "confirmed the start";
                case 1: return "gave up after 2 minutes without a healthy start reading";
                case 2: return "left the start to a lab kit";
                case 3: return "the driver restarted while it waited";
                case 4: return "stopped by the operator";
                case 5: return "found no full driver start";
                case 6: return "reset the boot-loop guard only (fallback); the automatic clock stays unconfirmed";
                case 0x41300: return "ready, has not run yet";
                case 0x41301: return "running now";
                case 0x41303: return "has not run yet";
                default: return "result 0x" + result.Value.ToString("X", CultureInfo.InvariantCulture);
            }
        }

        // The route of a running DWM, from the modules it loaded (DXVK in d3d11\ or hosted zink/RADV in desktop\).
        public static string RouteFromModules(IEnumerable<string> modules)
        {
            bool gpu = false, cpu = false;
            foreach (var m in modules ?? new string[0])
            {
                var file = System.IO.Path.GetFileName(m ?? "").ToLowerInvariant();
                var dir = System.IO.Path.GetFileName(System.IO.Path.GetDirectoryName(m ?? "") ?? "").ToLowerInvariant();
                if (file == "amdgpu_wddm_d3d11.dll" || file == "bc250d3d_zink.dll" || (file == "amdgpu_wddm_radv.dll" && dir == "desktop")) gpu = true;
                if (file == "bc250d3d.dll") cpu = true;
            }
            return gpu ? "gpu" : cpu ? "cpu" : "unknown";
        }

        // ---- the desktop compositor (BD-060) ----------------------------------------------------------------------

        // A reading counts only when every identity field is valid: boot, a session above 0, a session start and a
        // creation time that parse, a process id above 0.
        public static bool Complete(DwmReading r)
        {
            return r != null && r.BootId != null && r.Session != null && r.Session.Value > 0 && Utc(r.SessionStartUtc) != null &&
                r.Pid != null && r.Pid.Value > 0 && Utc(r.CreatedUtc) != null;
        }

        // A stored instance counts only with a process id above 0 and creation and first-seen times that parse: a
        // damaged entry can never make a second instance (reviewer 911).
        public static bool Valid(DwmInstance i)
        {
            return i != null && i.Pid > 0 && Utc(i.CreatedUtc) != null && Utc(i.FirstSeenUtc) != null;
        }

        static bool SameSession(DwmObservations o, DwmReading r)
        {
            return o != null && Complete(r) && o.BootId == r.BootId.Value && o.Session == r.Session.Value && o.SessionStartUtc == r.SessionStartUtc;
        }

        // The stored records (the user's and the machine's) merged for this reading's session, with this reading
        // added. Records of another boot or session are dropped: a new session starts a new baseline. Null without a
        // complete reading.
        public static DwmObservations Observe(IEnumerable<DwmObservations> records, DwmReading now, string observer, string nowUtc)
        {
            if (!Complete(now)) return null;
            var o = new DwmObservations { BootId = now.BootId.Value, Session = now.Session.Value, SessionStartUtc = now.SessionStartUtc };
            foreach (var r in (records ?? Enumerable.Empty<DwmObservations>()).Where(r => SameSession(r, now)))
                foreach (var i in r.Instances ?? new List<DwmInstance>())
                    if (Valid(i)) AddInstance(o, i);
            AddInstance(o, new DwmInstance { Pid = now.Pid.Value, CreatedUtc = now.CreatedUtc, FirstSeenUtc = nowUtc, Observer = observer });
            o.Instances = o.Instances.OrderBy(i => i.CreatedUtc, StringComparer.Ordinal).ToList();
            return o;
        }

        // A stored epoch with only its valid instances; null when its identity is damaged or no instance is valid.
        public static DwmObservations Sanitize(DwmObservations r)
        {
            if (r == null || r.Session <= 0 || Utc(r.SessionStartUtc) == null || r.Instances == null) return null;
            var valid = r.Instances.Where(Valid).ToList();
            if (valid.Count == 0) return null;
            var o = new DwmObservations { BootId = r.BootId, Session = r.Session, SessionStartUtc = r.SessionStartUtc };
            o.Instances.AddRange(valid.Select(i => new DwmInstance { Pid = i.Pid, CreatedUtc = i.CreatedUtc, FirstSeenUtc = i.FirstSeenUtc, Observer = i.Observer }));
            return o;
        }

        static bool SameEpoch(DwmObservations a, DwmObservations b)
        {
            return a.BootId == b.BootId && a.Session == b.Session && a.SessionStartUtc == b.SessionStartUtc;
        }

        // One write of dwm-observations.json, from what the file holds now (as read, damaged entries included). Every
        // epoch and instance is sanitized before anything is ordered or kept, so a damaged entry is dropped instead of
        // stopping every later write (reviewer 914); a file that held one is rewritten. Other epochs: the 7 newest.
        public static CommitPlan PlanCommit(IEnumerable<DwmObservations> stored, DwmObservations history, DwmReading now, string observer, string nowUtc)
        {
            var raw = (stored ?? Enumerable.Empty<DwmObservations>()).ToList();
            var clean = raw.Select(Sanitize).Where(r => r != null).ToList();
            bool damaged = clean.Count != raw.Count || raw.Any(r => r.Instances.Count != r.Instances.Count(Valid));     // raw.Count == clean.Count: none is null
            var merged = Observe(clean.Concat(new[] { history }), now, observer, nowUtc);
            if (merged == null) return null;
            // At most 64 instances: a DWM that restarts in a loop is a defect, and the first and the last tell it.
            if (merged.Instances.Count > 64) merged.Instances.RemoveRange(1, merged.Instances.Count - 64);
            var plan = new CommitPlan { Merged = merged, File = new DwmObservationsFile() };
            plan.File.Records.AddRange(clean.Where(r => !SameEpoch(r, merged)).OrderBy(r => r.Instances.Max(i => i.FirstSeenUtc), StringComparer.Ordinal)
                .Reverse().Take(7).Reverse());
            plan.File.Records.Add(merged);
            var mine = clean.FirstOrDefault(r => SameEpoch(r, merged));
            var json = new System.Web.Script.Serialization.JavaScriptSerializer();
            plan.Write = damaged || mine == null || json.Serialize(mine) != json.Serialize(merged);
            return plan;
        }

        // The complete module list of a process, or null: the buffer grows to the size the system reports (at most 4
        // tries, at most 16384 modules), and an enumeration that fails or a name that cannot be read makes the list
        // incomplete. A partial list never decides a route (reviewer 914).
        public static List<string> CompleteModuleList(EnumModules enumerate, Func<IntPtr, string> name, int pointerSize)
        {
            int count = 1024;
            for (int attempt = 0; attempt < 4; attempt++)
            {
                var buffer = new IntPtr[count];
                int needed;
                if (!enumerate(buffer, out needed) || needed <= 0 || needed % pointerSize != 0) return null;
                int n = needed / pointerSize;
                if (n > 16384) return null;
                if (n > buffer.Length) { count = n + 64; continue; }      // more modules than the buffer: again, with the reported size
                var list = new List<string>(n);
                for (int i = 0; i < n; i++)
                {
                    var file = name(buffer[i]);
                    if (string.IsNullOrEmpty(file)) return null;
                    list.Add(file);
                }
                return list;
            }
            return null;
        }

        // The same process: the same id and creation times at most 1 s apart (the installer reads the creation time
        // through WMI, at another precision).
        public static bool SameDwm(int pidA, string createdA, int pidB, string createdB)
        {
            var a = Utc(createdA); var b = Utc(createdB);
            return pidA == pidB && a != null && b != null && Math.Abs((a.Value - b.Value).TotalSeconds) <= 1;
        }

        static void AddInstance(DwmObservations o, DwmInstance i)
        {
            var known = o.Instances.FirstOrDefault(x => SameDwm(x.Pid, x.CreatedUtc, i.Pid, i.CreatedUtc));
            if (known == null)
                o.Instances.Add(new DwmInstance { Pid = i.Pid, CreatedUtc = i.CreatedUtc, FirstSeenUtc = i.FirstSeenUtc, Observer = i.Observer });
            else if (string.CompareOrdinal(i.FirstSeenUtc ?? "", known.FirstSeenUtc ?? "") < 0) { known.FirstSeenUtc = i.FirstSeenUtc; known.Observer = i.Observer; }
        }

        // The installer's records, parsed. A damaged file gives none; a damaged record (a missing or invalid process id,
        // session or time) is skipped, so it reads as no record (unknown history), never as a replacement.
        public static List<DwmBaselineRecord> ParseBaseline(string json)
        {
            var list = new List<DwmBaselineRecord>();
            object root;
            try { root = new System.Web.Script.Serialization.JavaScriptSerializer().DeserializeObject(json ?? ""); }
            catch (Exception) { return list; }
            var d = root as IDictionary<string, object>;
            object records;
            if (d == null || !d.ContainsKey("schema") || Convert.ToString(d["schema"], CultureInfo.InvariantCulture) != "1" || !d.TryGetValue("records", out records)) return list;
            var items = records is object[] ? (object[])records : records is System.Collections.ArrayList ? ((System.Collections.ArrayList)records).ToArray() : new[] { records };
            foreach (var item in items)
                try
                {
                    var r = item as IDictionary<string, object>;
                    if (r == null) continue;
                    Func<string, string> text = k => r.ContainsKey(k) && r[k] is string ? (string)r[k] : null;
                    // Whole JSON numbers only: a missing, null, text, fractional or out-of-range id is a damaged record.
                    Func<string, int> number = k => !r.ContainsKey(k) ? 0 : r[k] is int ? (int)r[k] : r[k] is long && (long)r[k] > 0 && (long)r[k] <= int.MaxValue ? (int)(long)r[k] : 0;
                    var x = new DwmBaselineRecord
                    {
                        BootUtc = text("boot_utc"), LogonUtc = text("logon_utc"), CreatedUtc = text("dwm_created_utc"), RecordedUtc = text("recorded_utc"),
                        RecordedBy = text("recorded_by"), Session = number("session"), Pid = number("dwm_pid"),
                    };
                    if (Utc(x.BootUtc) == null || Utc(x.LogonUtc) == null || Utc(x.CreatedUtc) == null || Utc(x.RecordedUtc) == null || x.Pid <= 0 || x.Session <= 0) continue;
                    list.Add(x);
                }
                catch (Exception) { }
            return list;
        }

        // The installer's record of this reading's epoch (the same session, boot and logon times within 2 s, the
        // installer's own rule) as an observation of this session; null when none matches. Another epoch is never a
        // replacement.
        public static DwmObservations FromBaseline(IEnumerable<DwmBaselineRecord> records, DwmReading now)
        {
            var boot = Utc(now != null ? now.BootUtc : null);
            var logon = Utc(now != null ? now.LogonUtc : null);
            if (!Complete(now) || boot == null || logon == null || records == null) return null;
            var r = records.FirstOrDefault(x => x != null && x.Session == now.Session.Value &&
                Math.Abs((Utc(x.BootUtc).Value - boot.Value).TotalSeconds) <= 2 && Math.Abs((Utc(x.LogonUtc).Value - logon.Value).TotalSeconds) <= 2);
            if (r == null) return null;
            var o = new DwmObservations { BootId = now.BootId.Value, Session = now.Session.Value, SessionStartUtc = now.SessionStartUtc };
            o.Instances.Add(new DwmInstance { Pid = r.Pid, CreatedUtc = Stamp(Utc(r.CreatedUtc)), FirstSeenUtc = Stamp(Utc(r.RecordedUtc)), Observer = "start-confirm" });
            return o;
        }

        public static string Stamp(DateTime? utc)
        {
            return utc == null ? null : utc.Value.ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss.fff'Z'", CultureInfo.InvariantCulture);
        }

        // observed: an observer saw more than one DWM in this session. unknown-history: one DWM seen so far; a
        // replacement before its first observation would not be seen. unknown: no complete reading.
        public static string DwmVerdict(RecoverySnapshot s)
        {
            var h = s.DwmHistory;
            if (h == null || !SameSession(h, s.DwmNow) || h.Instances == null || h.Instances.Count == 0 || !h.Instances.All(Valid)) return "unknown";
            return h.Instances.Count > 1 ? "observed" : "unknown-history";
        }

        public static DateTime? Utc(string text)
        {
            DateTime t;
            return text != null && DateTime.TryParse(text, CultureInfo.InvariantCulture, DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out t) ? (DateTime?)t : null;
        }

        static string Show(string utc)
        {
            var t = Utc(utc);
            return t == null ? "an unknown time" : t.Value.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture) + " UTC";
        }

        static string Duration(double seconds)
        {
            Func<double, string> n = v => Math.Round(v).ToString(CultureInfo.InvariantCulture);
            return seconds < 120 ? n(seconds) + " s" : seconds < 7200 ? n(seconds / 60) + " min"
                : seconds < 172800 ? n(seconds / 3600) + " h" : n(seconds / 86400) + " days";
        }

        static string ObserverText(string observer)
        {
            switch (observer)
            {
                case "window": return "this app's window";
                case "status": return "--status";
                case "report": return "a bug report";
                case "helper": return "a Recovery action";
                case "escape": return "the operator escape";
                case "start-confirm": return "the installer's start-confirm task at logon";
                default: return observer ?? "an observer";
            }
        }

        // The compositor state of the Recovery page, --status and the bug report. It helps to attribute a failure: a
        // DWM crash can still be a driver defect, so it never says the driver is not involved.
        public static string CompositorText(RecoverySnapshot s)
        {
            switch (DwmVerdict(s))
            {
                case "observed":
                {
                    var list = s.DwmHistory.Instances;
                    var now = list[list.Count - 1];
                    int n = list.Count - 1;
                    return "The desktop compositor (DWM) was replaced in this session: " + n + (n == 1 ? " replacement" : " replacements") +
                        " seen; the DWM now running (process " + now.Pid + ") started " + Show(now.CreatedUtc) + ". After a DWM restart some Windows 11 apps, " +
                        "for example the Explorer command bar and Task Manager, can ignore mouse clicks until Windows restarts (BD-060): restart Windows. " +
                        "If nobody restarted DWM on purpose, create a bug report: a DWM crash can be a driver defect.";
                }
                case "unknown-history":
                {
                    var only = s.DwmHistory.Instances[0];
                    var seen = Utc(only.FirstSeenUtc);
                    var start = Utc(s.DwmHistory.SessionStartUtc);
                    string after = seen != null && start != null && seen.Value >= start.Value ? ", " + Duration((seen.Value - start.Value).TotalSeconds) + " after the session began" : "";
                    return "No replacement of the desktop compositor (DWM) seen since " + Show(only.FirstSeenUtc) + " (first seen by " + ObserverText(only.Observer) + after +
                        "). A replacement before that would not be seen.";
                }
                default:
                    return "The desktop compositor (DWM) of the active session cannot be read.";
            }
        }

        // One line for scripts (the installer's verify): observed, unknown-history or unknown, then the readings.
        public static string CompositorStatusLine(RecoverySnapshot s)
        {
            var r = s.DwmNow ?? new DwmReading();
            var h = DwmVerdict(s) == "unknown" ? null : s.DwmHistory;
            Func<object, string> v = x => x == null ? "-" : Convert.ToString(x, CultureInfo.InvariantCulture);
            return "dwm-restart: " + DwmVerdict(s) + " (boot " + v(r.BootId) + ", session " + v(r.Session) + ", session start " + v(r.SessionStartUtc) +
                ", DWM process " + v(r.Pid) + " started " + v(r.CreatedUtc) + ", instances seen " + (h == null ? "-" : h.Instances.Count.ToString(CultureInfo.InvariantCulture)) +
                ", watched since " + (h == null ? "-" : h.Instances[0].FirstSeenUtc + " by " + h.Instances[0].Observer) + ")";
        }

        // ---- the states ------------------------------------------------------------------------------------------

        public static List<StateLine> Describe(RecoverySnapshot s)
        {
            var lines = new List<StateLine>();
            Func<string, string, string, string, string, StateLine> add = (topic, text, severity, action, label) =>
            {
                var l = new StateLine { Topic = topic, Text = text, Severity = severity, Action = action, ActionLabel = label };
                lines.Add(l);
                return l;
            };
            // The desktop compositor first: it matters with or without the driver (BD-060).
            bool replaced = DwmVerdict(s) == "observed";
            add("Desktop compositor", CompositorText(s), replaced ? "warn" : "info", replaced ? "restart" : null, replaced ? "Restart Windows" : null);
            if (!s.DriverInstalled)
            {
                add("Driver", "The bc250kmd driver is not installed on this PC. There is nothing to recover.", "info", null, null);
                return lines;
            }

            // Driver start and the boot-loop guard.
            uint starts = s.P("UnconfirmedStarts") ?? 0;
            uint stage = s.P("LastStage") ?? 0;
            string guard = "Unconfirmed starts: " + starts + " of " + MaxUnconfirmedStarts + ". Last driver step: " + StageText(stage) + ".";
            if (!s.DriverRunning)
            {
                if (GuardRefused(s))
                    // The way back is this app's own action now (enable-driver): the count to 0, and the driver
                    // starts at the next restart of Windows (BD-093), without the installer. Up to this release
                    // the only advice here was to run the release installer again, which a person on Microsoft
                    // Basic Display has to find and download first.
                    add("Driver start", "The driver refused to start: " + starts + " starts in a row were not confirmed, so Windows uses Microsoft Basic Display. " + guard +
                        " Create a bug report first if the developers should see why, then \"Turn the graphics driver back on\" in Support: actions below.", "warn", "enable-driver", "Turn the graphics driver back on");
                else
                    add("Driver start", "The driver is not running (" + (s.DriverError ?? "no answer") + "). " + guard, "warn", null, null);
            }
            else if (StartConfirmed(s))
                add("Driver start", "This start is confirmed. " + guard, "ok", null, null);
            else
            {
                var blocker = ConfirmBlocker(s.Health, false);
                if (blocker == null)
                    add("Driver start", "This start is healthy but not confirmed yet. After " + MaxUnconfirmedStarts +
                        " unconfirmed starts the driver refuses to start and Windows falls back to Microsoft Basic Display. " + guard, "warn", "confirm-start", "Confirm this start");
                else
                    add("Driver start", "This start is not confirmed yet: " + blocker + ". The logon task confirms it by itself. " + guard, "info", null, null);
            }

            // The GPU desktop path (interop switches).
            bool requested = SwitchesRequested(s), openNow = SwitchesOpenNow(s);
            var closed = s.P("InteropClosedReason");
            string session = "";
            if (s.Interop != null)
                session = " Desktop devices on the path: " + s.Interop.Users + (s.Interop.LastEnd != 0 ? ", last session end: " + InteropEndText(s.Interop.LastEnd) : "") + ".";
            else if (s.P("InteropLastEnd") != null)
                session = " Last session end: " + InteropEndText(s.P("InteropLastEnd").Value) + ".";
            if (openNow && requested && closed == null)
                add("GPU desktop path", "Open: both switches are on for this start." + session, "ok", null, null);
            else if (requested && closed == null)
                add("GPU desktop path", "Reopened in the settings; the driver opens it at the next restart of Windows." + session, "info", "restart", "Restart Windows");
            else if (closed != null)
            {
                var fixedNow = Bd059Fixed(s);
                add("GPU desktop path", (fixedNow == true ? "Closed by the driver: the last session ended without a clean shutdown (power loss, crash or reset; reason " + closed + ")."
                    : fixedNow == false ? "Closed by the driver: it took the last shutdown as unclean (reason " + closed + "). A normal restart can cause this (BD-059)."
                    : "Closed by the driver: the last session ended without a clean shutdown (reason " + closed + "): power loss, crash or reset, or with a driver before 0.7.198 also a normal restart (BD-059).") + session,
                    "warn", "reopen-gpu-path", "Reopen the GPU desktop path");
            }
            else
            {
                uint reason = s.Interop != null ? s.Interop.Reason : (s.P("InteropLastReason") ?? 1);
                add("GPU desktop path", "Closed: " + InteropReasonText(reason == 0 ? 1 : reason) + "." + session, "info", "reopen-gpu-path", "Reopen the GPU desktop path");
            }

            // Desktop composition: the selected route (DwmForceCpu, read by the router when DWM starts) and the active
            // route (the modules the running DWM loaded) are separate. A change is pending until the next restart; a
            // DWM that started after the change shows whether it took.
            string seen = s.DwmRoute == "unknown" ? "" : " Active now: the " + s.DwmRoute.ToUpperInvariant() + " route" + (string.IsNullOrEmpty(s.DwmRouteDetail) ? "" : " (" + s.DwmRouteDetail + ")") + ".";
            string selected = (s.DwmForceCpu ?? 0) != 0 ? "cpu" : "gpu";
            var dwmStart = Utc(s.DwmNow != null ? s.DwmNow.CreatedUtc : null);
            // Timing only from a write that read back the value selected now; anything else: no timing (unknown).
            var written = s.RouteWrittenValue == s.DwmForceCpu ? Utc(s.RouteWrittenUtc) : null;
            bool pending = dwmStart != null && written != null && written.Value > dwmStart.Value;      // written after this DWM started
            bool afterWrite = dwmStart != null && written != null && dwmStart.Value > written.Value;   // this DWM started after the write
            string sel = selected.ToUpperInvariant(), act = s.DwmRoute.ToUpperInvariant();
            if (!s.RouterInstalled)
                add("Desktop composition", "The release's desktop router is not installed." + seen, "info", null, null);
            else if (s.DwmRoute != "unknown" && s.DwmRoute != selected && (selected == "cpu" || openNow))
            {
                if (pending)
                    add("Desktop composition", "Selected for the next start: the " + sel + " route, pending until Windows restarts." + seen, "info", "restart", "Restart Windows");
                else if (afterWrite)
                    add("Desktop composition", "The " + sel + " route was selected at " + Show(s.RouteWrittenUtc) + ", but the DWM that started after it loaded the " + act +
                        " route." + seen + " Create a bug report.", "warn", null, null);
                else
                    add("Desktop composition", "Selected: the " + sel + " route; the running DWM loaded the " + act + " route. A route chosen in this session applies at the next restart of Windows." + seen,
                        "info", "restart", "Restart Windows");
            }
            else if (pending && s.DwmRoute == "unknown")
                add("Desktop composition", "Selected for the next start: the " + sel + " route, pending until Windows restarts. The active route cannot be read.", "info", "restart", "Restart Windows");
            else if ((s.DwmForceCpu ?? 0) != 0)
            {
                // The release's own choice comes from manifest.json, never from this app.
                long def;
                bool releaseCpu = s.DefaultRouter != null && s.DefaultRouter.TryGetValue("DwmForceCpu", out def) && def != 0;
                bool releaseGpu = s.DefaultRouter != null && s.DefaultRouter.TryGetValue("DwmForceCpu", out def) && def == 0;
                string verified = afterWrite && s.DwmRoute == "cpu" ? " The DWM that started after the change loaded it." : "";
                if (releaseCpu)
                    add("Desktop composition", "CPU route (GPU route disabled, BD-058). This is the release default." + seen + verified, "ok", null, null);
                else
                    add("Desktop composition", "CPU route (DwmForceCpu 1)." + (releaseGpu ? " The release default is the GPU route." : "") + seen + verified, "info",
                        releaseGpu && openNow ? "desktop-gpu" : null, releaseGpu && openNow ? "Desktop on the GPU route" : null);
            }
            else if (!openNow)
                add("Desktop composition", "GPU route selected, but the GPU desktop path is closed, so DWM stays on the CPU route." + seen, "warn",
                    requested && closed == null ? "restart" : "reopen-gpu-path", requested && closed == null ? "Restart Windows" : "Reopen the GPU desktop path");
            else if (DwmVerdict(s) == "observed")
                // The one sign of a failing GPU route this app can see: a DWM replaced in this session on that route.
                add("Desktop composition", (s.DwmRoute == "gpu" ? "GPU route: selected and active" : "GPU route selected; the active route cannot be read") +
                    ", and the desktop compositor (DWM) was replaced in this session. If nobody restarted it on purpose, the GPU route may be failing: " +
                    "put the desktop on the CPU route and restart Windows." + seen, "warn", "desktop-cpu", "Desktop on the CPU route");
            else
                // A healthy state recommends nothing; the CPU route stays an available action on the Actions page.
                add("Desktop composition", (s.DwmRoute == "gpu" ? "GPU route: selected and active" + (afterWrite ? " (the DWM that started after the change loaded it)" : "") + "."
                    : "GPU route selected; the active route cannot be read.") +
                    " If the desktop goes black or restarts, put it back on the CPU route (desktop-cpu) and restart Windows." + seen, "info", null, null);

            // BD-296: the two copies of the kill switch. The router reads its own copy; the driver reads its copy at
            // its start and reports no GDI hardware acceleration while it is on. A difference has one repair: the
            // route action of the router's choice, which writes both copies.
            var differ = RouteCopiesDiffer(s);
            if (s.RouterInstalled && differ != null)
            {
                string routerCopy = s.DwmForceCpu == null ? "absent" : s.DwmForceCpu.Value.ToString(CultureInfo.InvariantCulture);
                string copies = "DwmForceCpu: router copy " + routerCopy + ", driver copy " + DriverRouteCopyText(s) + ".";
                bool routerCpu = (s.DwmForceCpu ?? 0) != 0;
                if (differ == true)
                    add("Desktop route switch", copies + " The two copies differ: the desktop follows the router's copy, and the driver " +
                        (routerCpu ? "keeps GDI hardware acceleration on although the desktop is on the CPU route." : "turns GDI hardware acceleration off at its next start.") +
                        " Write the router's choice into both copies.", "warn", routerCpu ? "desktop-cpu" : "desktop-gpu",
                        routerCpu ? "Desktop on the CPU route" : "Desktop on the GPU route");
                else
                    add("Desktop route switch", copies + " Both copies agree.", "ok", null, null);
            }

            // Clock control.
            uint? mode = s.P("DpmMode"), max = s.P("DpmMaxMHz"), lastMode = s.P("DpmLastMode"), lastReason = s.P("DpmLastReason");
            uint runReason = s.Dpm != null ? s.Dpm.Reason : lastReason ?? 0;
            // KMD 0.7.208 keeps a fallback in DpmClosedReason until a start asks for the automatic clock again. One start
            // after the fallback, the live reason and DpmLastReason only say "fixed clock requested" (BD-069).
            uint closedReason = s.P("DpmClosedReason") ?? 0;
            uint fallReason = closedReason != 0 ? closedReason : runReason;
            string stored = "Setting for the next start: " + (s.StateSchema == 2 ? DpmSettings.Describe(mode, max, s.ParameterOverrides)
                : DpmSettings.Describe(mode, max)) + ".";
            bool fellBack = mode != 1 && (closedReason != 0 || runReason == 3 || runReason == 4 || runReason == 8);
            if (fellBack)
                add("Clock control", "The driver went back to the fixed clock: " + KmdReply.ReasonText(fallReason) + ". " + stored, "warn", "enable-dpm", "Re-enable automatic clocks");
            else if (mode == 1 && s.P("DpmPending") != null && s.P("DpmConfirmed") == null)
                add("Clock control", "Automatic clocks are on trial for this start; confirming the start keeps them. " + stored, "info",
                    s.DriverRunning && !Confirmed(s.Health) && ConfirmBlocker(s.Health, false) == null ? "confirm-start" : null,
                    s.DriverRunning && !Confirmed(s.Health) && ConfirmBlocker(s.Health, false) == null ? "Confirm this start" : null);
            else if (s.Dpm != null && s.Dpm.Mode == 1)
                add("Clock control", "Automatic clocks, ceiling " + s.Dpm.MaxMHz + " MHz. " + stored, "ok", null, null);
            else
                add("Clock control", (s.Dpm != null ? KmdReply.ModeText(s.Dpm.Mode) + ": " + KmdReply.ReasonText(runReason) + ". " :
                    lastMode != null ? "Last start: " + KmdReply.ModeText(lastMode.Value) + ". " : "") + stored, "info", null, null);

            // Graphics cores (CU mode, plan v7 section 7): the running start, the stored choice and the next start apart.
            var cuView = CuMode.View(s.Cu, s.Health != null ? (ulong?)s.Health.Generation : null, s.StoredCu());
            bool cuWarn = cuView.Class == CuClass.Fallback || cuView.Class == CuClass.NotSaved || cuView.Class == CuClass.Waiting ||
                (cuView.Class == CuClass.Unknown && cuView.ChoiceMode == CuMode.Full);
            add("Graphics cores", cuView.Running + " " + cuView.Choice + " " + cuView.NextStart +
                (s.Cu != null ? " (snapshot: applied " + s.Cu.Applied + ", flags " + s.Cu.Flags + ", reason " + CuMode.ReasonName(s.Cu.Reason) + ", active " + s.Cu.ActiveCus +
                    ", mask 0x" + s.Cu.DisableMask.ToString("X", CultureInfo.InvariantCulture) + ", generation " + s.Cu.Generation + ")" : ""),
                cuWarn ? "warn" : cuView.Class == CuClass.Standard || cuView.Class == CuClass.Confirmed ? "ok" : "info",
                cuView.OfferConfirm ? "cu-confirm" : null, cuView.OfferConfirm ? "Confirm now" : null);

            // How long Windows waits for the graphics before it resets them (TdrSetting.cs, BD-079). No action is
            // offered here, because the action carries the chosen number; the Help page's card does that.
            long tdrWanted = 0;
            bool tdrKnown = s.DefaultGraphicsDrivers != null && s.DefaultGraphicsDrivers.TryGetValue(TdrSetting.ValueName, out tdrWanted);
            string tdrRelease = tdrKnown ? " The release writes " + tdrWanted + "." : "";
            if (s.TdrError != null)
                add("Graphics waiting time", "The waiting time cannot be read: " + s.TdrError + "." + tdrRelease, "warn", null, null);
            else if (s.Tdr() == null)
                add("Graphics waiting time", TdrSetting.ValueName + " is absent, so Windows waits " + TdrSetting.WindowsDefault + " s." + tdrRelease,
                    tdrKnown && tdrWanted > TdrSetting.WindowsDefault ? "warn" : "info", null, null);
            else
                add("Graphics waiting time", TdrSetting.ValueName + " " + s.Tdr().Value + " s." + tdrRelease,
                    tdrKnown && s.Tdr().Value < tdrWanted ? "warn" : "ok", null, null);

            // "Record game logs" (GameLog.cs): whether the switch is on, and what the folder holds. A report of a
            // machine that was recording has to say so, because the lines in it came from this switch and not from
            // an AMDGPU_WDDM_LOG somebody set.
            string files = s.GameLogFiles + " file" + (s.GameLogFiles == 1 ? "" : "s") + ", " + (s.GameLogBytes >> 20) + " MiB in " +
                GameLog.FolderBelowProgramData + ".";
            var until = GameLog.Until(s.GameLogUntil);
            if (s.GameLogError != null)
                add("Game logs", "The recording switch cannot be read: " + s.GameLogError + ". " + files, "warn", null, null);
            else if (until == null)
                add("Game logs", GameLog.ValueName + " is absent: recording is off. " + files, "ok", null, null);
            else
                add("Game logs", GameLog.ValueName + " " + Stamp(until) + " (" + (until.Value > DateTime.UtcNow ? "recording, " +
                    GameLog.MinutesLeft(s.GameLogUntil, DateTime.UtcNow) + " min left" : "over") + "). " + files,
                    until.Value > DateTime.UtcNow ? "info" : "ok", until.Value > DateTime.UtcNow ? "game-log-off" : null,
                    until.Value > DateTime.UtcNow ? "Stop now" : null);

            // The installer's start-confirm task: found, absent, or unknown when the Task Scheduler refused this reader
            // (BD-141: the task runs as Local System, and an app without administrator rights may not read it). For
            // unknown, the task's own log, which every user can read, is its evidence.
            var presence = Presence(s);
            if (presence == TaskPresence.Absent)
                add("Start confirmation task", "The release's logon task is not installed. Run the release installer again.", "warn", null, null);
            else if (presence == TaskPresence.Unknown)
            {
                string why = "The release's logon task cannot be read from here (" + s.TaskReadError + "): it runs as Local System, which an app without administrator rights may not read.";
                if (s.ConfirmLogRunUtc == null)
                    add("Start confirmation task", why + " Its log (start-confirm.log) records no run of it either: if the driver's start stays unconfirmed, run the release installer again.",
                        "warn", null, null);
                else
                    add("Start confirmation task", why + " Its log records the last run: " + s.ConfirmLogRunUtc + ": " + TaskResultText(s.ConfirmLogExit) + ".",
                        s.ConfirmLogExit == 0 ? "ok" : "warn", null, null);
            }
            else
                add("Start confirmation task", "Last run " + (s.TaskLastRun ?? "unknown") + ": " + TaskResultText(s.TaskResult) + "." +
                    (string.IsNullOrEmpty(s.ConfirmLogLast) ? "" : " Log: " + s.ConfirmLogLast), s.TaskResult == 0 || s.TaskResult >= 0x41300 ? "ok" : "warn", null, null);
            return lines;
        }

        // ---- the plans -------------------------------------------------------------------------------------------

        static ActionPlan Refuse(ActionPlan p, string why) { p.Refusal = why; p.Writes.Clear(); return p; }

        static bool Same(RecoverySnapshot s, RegWrite w)
        {
            if (IsRouteWrite(w) && RouteSwitch.IsDriverCopy(w.Path))
                return DriverCopyHolds(s, w.Delete ? (uint?)null : (uint)w.Number);
            if (!string.Equals(w.Path, ParametersPath, StringComparison.OrdinalIgnoreCase))
                return w.Name == "DwmForceCpu" && !w.Delete && s.DwmForceCpu == w.Number;
            var now = s.P(w.Name);
            if (s.StateSchema == 2 && w.Delete)
                return s.ParameterOverrides != null && !s.ParameterOverrides.ContainsKey(w.Name);
            return w.Delete ? now == null : now != null && now.Value == w.Number;
        }

        // The plan of one action. ceiling: enable-dpm and set-clocks; mode: set-clocks; backups: undo, game-undo,
        // game-redo; more: cu-mode (Cu), reset-defaults (Games), game-* (Image, Value, Gfx), graphics-defaults (Gfx).
        public static ActionPlan Plan(string action, RecoverySnapshot s, uint? mode = null, uint? ceiling = null, IEnumerable<BackupRecord> backups = null, bool operatorAccepted = false,
            PlanArgs more = null)
        {
            more = more ?? new PlanArgs();
            var p = new ActionPlan { Action = action, Board = OcUnlock.Board };
            uint permission = BoardCapabilities.ActionPermission(action ?? "");
            if (permission != 0 && !BoardCapabilities.Current.Allows(permission))
                return Refuse(p, Strings.T("board.unsupported"));
            if (action == OperatorEscape)
            {
                // The operator escape for a desktop that does not respond: not in Actions, so the window never offers it.
                p.Title = "Restart the desktop compositor (operator escape)";
                p.Change = "Stops the desktop compositor (DWM) of the active session; Windows starts a new one. Only for a desktop that does not respond when Windows cannot be restarted normally.";
                p.Effect = "at once";
                p.Undoable = false;
                if (!operatorAccepted)
                    return Refuse(p, "restart-compositor is an operator escape for a desktop that does not respond; the window does not offer it. Add --accept-bd060 to confirm the warning: after a DWM restart some Windows 11 apps can ignore mouse clicks until Windows restarts (BD-060).");
                p.Notes.Add("After a DWM restart some Windows 11 apps, for example the Explorer command bar and Task Manager, can ignore mouse clicks until Windows restarts (BD-060). Restart Windows as soon as you can.");
                p.Notes.Add("No setting changes. For the CPU route after the restart, run desktop-cpu first.");
                p.RestartCompositor = true;
                return p;
            }
            if (!Actions.Contains(action)) return Refuse(p, "unknown action " + action);
            if (!s.DriverInstalled) return Refuse(p, "The bc250kmd driver is not installed: there are no settings to change.");
            switch (action)
            {
                case "reopen-gpu-path":
                    p.Title = "Reopen the GPU desktop path";
                    p.Change = "Turns both GPU desktop switches on (EnableGpuPresentBlit 1, EnableCddDwmInterop 1) and removes the driver's close mark (InteropClosedReason).";
                    p.Effect = "at the next restart of Windows";
                    if (SwitchesRequested(s) && s.P("InteropClosedReason") == null)
                        return Refuse(p, SwitchesOpenNow(s) ? "The GPU desktop path is open already." : "The GPU desktop path is reopened already: restart Windows to use it.");
                    p.Writes.Add(RegWrite.Dword(ParametersPath, "EnableGpuPresentBlit", 1));
                    p.Writes.Add(RegWrite.Dword(ParametersPath, "EnableCddDwmInterop", 1));
                    if (s.P("InteropClosedReason") != null) p.Writes.Add(RegWrite.Remove(ParametersPath, "InteropClosedReason"));
                    p.OfferRestart = true;
                    var bd059 = Bd059Fixed(s);
                    if (bd059 == true)
                        p.Notes.Add("If a normal restart closes the path again, create a bug report on the Diagnostics page.");
                    else
                        p.Notes.Add((bd059 == false ? "Known issue BD-059" : "Known issue BD-059 of drivers before 0.7.198") +
                            ": a restart while the desktop runs on the GPU route can close the path again. The desktop stays on the route set under Desktop composition.");
                    break;

                case ClosureNotice.ActionName:
                    // BD-181: everything the driver closed by itself after an unclean end, in one action. The set
                    // and the rule are the repair install's (ClosureNotice.cs): only a value with the driver's own
                    // record next to it, only a value the installed release names a default for, and nothing more.
                    p.Title = "Reopen what the driver closed";
                    p.Effect = "at the next restart of Windows";
                    if (s.DefaultParameters == null)
                        return Refuse(p, "The installed release has no list of default settings" + (s.DefaultsError != null ? " (" + s.DefaultsError + ")" : "") +
                            ". Run the release installer again to reopen them.");
                    var shut = ClosureNotice.Find(s);
                    if (shut.Count == 0) return Refuse(p, "The driver has closed nothing by itself: there is nothing to reopen.");
                    var marks = new List<string>();
                    foreach (var c in shut)
                    {
                        if (!p.Writes.Any(w => string.Equals(w.Name, c.Name, StringComparison.Ordinal)))
                            p.Writes.Add(RegWrite.Dword(ParametersPath, c.Name, c.Default));
                        foreach (var m in c.Clear)
                            if (s.P(m) != null && !marks.Contains(m)) marks.Add(m);
                    }
                    // Every value first, then the records: a write that fails leaves its record where it is, so the
                    // closure is still readable afterwards and the next install still offers the repair (BD-069).
                    foreach (var m in marks) p.Writes.Add(RegWrite.Remove(ParametersPath, m));
                    p.Change = "Puts back " + string.Join(", ", shut.Select(c => c.Name + " " + c.Default)) +
                        (marks.Count > 0 ? ", and removes the driver's close " + (marks.Count == 1 ? "mark " : "marks ") + string.Join(", ", marks) : "") +
                        ". Closed by the driver: " + ClosureNotice.Text(shut) + ".";
                    if (shut.Any(c => c.Subject == ClosureNotice.Desktop))
                    {
                        var closedBd059 = Bd059Fixed(s);
                        if (closedBd059 == true)
                            p.Notes.Add("If a normal restart closes the path again, create a bug report on the Diagnostics page.");
                        else
                            p.Notes.Add((closedBd059 == false ? "Known issue BD-059" : "Known issue BD-059 of drivers before 0.7.198") +
                                ": a restart while the desktop runs on the GPU route can close the path again. The desktop stays on the route set under Desktop composition.");
                    }
                    p.OfferRestart = true;
                    break;

                case "desktop-gpu":
                case "desktop-cpu":
                    bool gpu = action == "desktop-gpu";
                    p.Title = gpu ? "Desktop composition on the GPU" : "Desktop composition on the CPU";
                    p.Change = "Sets DwmForceCpu " + (gpu ? 0 : 1) + " in both copies (the router's and the driver's): the desktop (DWM) uses the " + (gpu ? "GPU" : "CPU") +
                        " route from the next restart of Windows.";
                    p.Effect = "at the next restart of Windows";
                    if (!s.RouterInstalled) return Refuse(p, "The release's desktop router is not installed.");
                    if (gpu)
                    {
                        if (!s.DriverRunning) return Refuse(p, "The driver is not running, so the GPU route cannot start.");
                        if (!SwitchesOpenNow(s))
                            return Refuse(p, "The GPU desktop path is closed for this start. Use \"Reopen the GPU desktop path\" first, then restart Windows.");
                        if (!s.GpuDesktopModules) return Refuse(p, "The GPU desktop files of the release are missing. Run the release installer again.");
                    }
                    // Both copies (BD-296). A plan with the router's copy right but the driver's copy wrong is not
                    // refused: it writes both, which puts the two copies back in step.
                    p.Writes.AddRange(RouteWrites(gpu ? 0u : 1u));
                    bool selectedAlready = p.Writes.All(w => Same(s, w));
                    if (selectedAlready && s.DwmRoute == (gpu ? "gpu" : "cpu"))
                        return Refuse(p, "The desktop already runs on the " + (gpu ? "GPU" : "CPU") + " route.");
                    if (selectedAlready)
                        return Refuse(p, "The " + (gpu ? "GPU" : "CPU") + " route is selected already: restart Windows to use it.");
                    if (Same(s, p.Writes[0]))
                        p.Notes.Add("The router's copy of DwmForceCpu already selects this route; the driver's copy (" + DriverRouteCopyText(s) + ") differs, and this action writes both.");
                    p.Notes.Add(Bd060Note);
                    p.OfferRestart = true;
                    break;

                case "confirm-start":
                    p.Title = "Confirm this start";
                    p.Change = "Tells the driver that this start is healthy. The driver resets its unconfirmed-start counter and keeps automatic clocks if they are on trial.";
                    p.Effect = "at once";
                    if (!s.DriverRunning) return Refuse(p, "The driver is not running: there is no start to confirm.");
                    if (StartConfirmed(s)) return Refuse(p, "This start is confirmed already.");
                    var blocker = ConfirmBlocker(s.Health, false);
                    if (blocker != null) return Refuse(p, "This start cannot be confirmed now: " + blocker + ".");
                    p.ConfirmStart = true; p.Undoable = false;
                    p.Notes.Add("A confirmation cannot be undone: it only clears the driver's own counter.");
                    break;

                case "enable-driver":
                    // The way back from Microsoft Basic Display: the count of starts that nothing confirmed goes to
                    // zero, so the guard lets the next start through, and the driver starts at the next restart of
                    // Windows. The graphics device is never started in the running session (BD-093: a driver that
                    // starts there can leave the processor slow until the next restart). Offered only for the
                    // state it repairs: with the driver running there is nothing to turn on, and a start that
                    // failed for another reason is not a refusal of the guard, so clearing the count would hide
                    // the real reason instead of fixing it.
                    p.Title = "Turn the graphics driver back on";
                    p.Change = "Sets the count of unconfirmed starts to 0. The graphics driver starts at the next restart of Windows.";
                    p.Effect = "at the next restart of Windows";
                    p.OfferRestart = true;
                    p.Undoable = false;
                    if (s.DriverRunning)
                    {
                        p.PlainRefusal = Strings.T("plan.refuse.driver-on");
                        return Refuse(p, "The graphics driver is running already.");
                    }
                    if (!GuardRefused(s))
                    {
                        p.PlainRefusal = Strings.T("plan.refuse.not-guard");
                        return Refuse(p, "No start was refused by the driver's own guard (unconfirmed starts " + (s.P("UnconfirmedStarts") ?? 0) +
                            " of " + MaxUnconfirmedStarts + ", last step " + StageText(s.P("LastStage") ?? 0) + "), so this action would change nothing that is wrong.");
                    }
                    p.EnableDriver = true;
                    p.Preview.Add(Strings.T("plan.line.enable-driver"));
                    p.Preview.Add(Strings.T("plan.line.enable-driver-confirm"));
                    p.Notes.Add("The window then offers to restart Windows now or later; the count stays at 0 either way.");
                    p.PlainNotes.Add(Strings.T("plan.enable-driver.restart"));
                    break;

                case "enable-dpm":
                case "set-clocks":
                    // set-clocks: the Performance page's two boxes, mode 1 or null (unchecked: removed), ceiling a
                    // grid value or null (unchecked: removed). enable-dpm: DpmMode 1, and the ceiling only when chosen.
                    bool automatic = action == "enable-dpm" || mode == 1;
                    p.Title = automatic ? "Automatic clocks" : "Clock settings";
                    if (action == "set-clocks" && mode != null && mode != 1)
                        return Refuse(p, "Only DpmMode 1 is written; leave automatic clocks unchecked for the fixed clock (driver default).");
                    if (ceiling != null && !DpmSettings.IsValidCeiling(ceiling.Value))
                        return Refuse(p, "The ceiling " + ceiling + " MHz is not one of " + DpmSettings.MinMHz + ", " +
                            (DpmSettings.MinMHz + BoardCapabilities.Current.GpuFineStepMHz) + " ... " + DpmSettings.HardMaxMHz + " MHz.");
                    var stored = s.P("DpmMaxMHz");
                    var clock = DpmSettings.PlanWrites(s.P("DpmMode"), stored, automatic, action == "enable-dpm" ? ceiling ?? stored : ceiling, s.StateSchema == 2);
                    if (action == "enable-dpm" && ceiling == null) clock.RemoveAll(w => w.Name == "DpmMaxMHz");
                    p.Writes.AddRange(clock);
                    if (p.Writes.Count == 0) return Refuse(p, "These clock settings are stored already.");
                    p.Change = string.Join(" ", p.Writes.Select(w => w.Name == "DpmMode" ? (w.Delete ? "Removes DpmMode: the fixed clock of 1000 MHz (driver default)." : w.Number == 0 ? "Fixed clock of 1000 MHz (DpmMode 0)." : "Automatic clocks (DpmMode 1).")
                        : w.Delete ? "Removes the clock ceiling: " + DpmSettings.DefaultMaxMHz + " MHz (driver default)." : "Clock ceiling " + w.Number + " MHz (DpmMaxMHz)."));
                    p.Effect = "at the next restart of Windows";
                    if (ceiling > DpmSettings.DefaultMaxMHz && automatic) p.Notes.Add("A ceiling above " + DpmSettings.DefaultMaxMHz + " MHz makes the GPU hotter and uses more power. Make sure the case has good air flow.");
                    p.OfferRestart = true;
                    break;

                case "reset-defaults":
                    p.Title = "Reset driver settings to the release defaults";
                    p.Effect = "at the next restart of Windows";
                    if (s.StateSchema == 2 && s.ParameterOverrides == null)
                        return Refuse(p, "The stored driver settings could not be read. No settings were changed.");
                    if (s.DefaultParameters == null || s.DefaultRouter == null)
                        return Refuse(p, "The installed release has no list of default settings" + (s.DefaultsError != null ? " (" + s.DefaultsError + ")" : "") + ". Run the release installer again to reset.");
                    foreach (var name in DefaultParameterNames)
                    {
                        long v;
                        if (!s.DefaultParameters.TryGetValue(name, out v)) return Refuse(p, "The release defaults do not name " + name + ".");
                        bool ok = name == "DpmMaxMHz" ? DpmSettings.IsValidCeiling((uint)v) : v == 0 || v == 1;
                        if (v < 0 || v > uint.MaxValue || !ok) return Refuse(p, "The release default " + name + " = " + v + " is out of range.");
                        p.Writes.Add(s.StateSchema == 2 ? RegWrite.Remove(ParametersPath, name) : RegWrite.Dword(ParametersPath, name, (uint)v));
                    }
                    long cpu;
                    if (!s.DefaultRouter.TryGetValue("DwmForceCpu", out cpu) || (cpu != 0 && cpu != 1)) return Refuse(p, "The release defaults have no valid DwmForceCpu.");
                    p.Writes.AddRange(RouteWrites((uint)cpu));          // both copies (BD-296)
                    if (s.DefaultParameters["EnableGpuPresentBlit"] == 1 && s.DefaultParameters["EnableCddDwmInterop"] == 1 && s.P("InteropClosedReason") != null)
                        p.Writes.Add(RegWrite.Remove(ParametersPath, "InteropClosedReason"));
                    // The waiting time for the graphics, when the installed release names one (manifest.json
                    // defaults.graphics_drivers). A release that names none, or a number outside the range this app
                    // accepts, leaves the value as it is: the reset never writes a waiting time nobody chose.
                    long tdrDefault;
                    if (s.DefaultGraphicsDrivers != null && s.DefaultGraphicsDrivers.TryGetValue(TdrSetting.ValueName, out tdrDefault) &&
                        tdrDefault >= 0 && tdrDefault <= uint.MaxValue && TdrSetting.IsValid((uint)tdrDefault) && s.TdrError == null)
                        p.Writes.AddRange(TdrSetting.PlanWrites(s.Tdr(), (uint)tdrDefault));
                    // The driver's own switches (DriverFeatures.cs) go back to the installation default the way their
                    // "on" action does: the person's value is removed. A value that is not there needs no step.
                    foreach (var name in DriverFeatures.ValueNames)
                        if (s.StateSchema == 2 && s.P(name) != null) p.Writes.Add(RegWrite.Remove(ParametersPath, name));
                    int others = s.DefaultParameters.Keys.Count(k => !DefaultParameterNames.Contains(k) && !SetterParameterNames.Contains(k) &&
                        !(s.StateSchema == 2 && DriverFeatures.ValueNames.Contains(k)));
                    if (others > 0) p.Notes.Add("The other " + others + " driver settings of the release are left to the installer: run it again to reset them.");
                    // The tuning page's settings are not in manifest.json, because the driver stores them itself
                    // (DpmCurve*, CpuMaxMHz, CpuUvSteps, CpuTempC, CoreMask). WU-042 asks for one control that puts
                    // the standard settings back, so this action carries those steps as well. CpuTune, the switch of
                    // the processor surface, is in manifest.json (1 from 0.7.216): the steps put it back to that
                    // number, not off, and a number other than 0 or 1 refuses the action, as the other
                    // defaults out of range do. A release that names none keeps the old step, which removes it.
                    // The cooling type of the overclock unlock is a choice of a person, never a release default: the
                    // reset takes it away with its board binding (OcUnlock.cs).
                    p.Writes.AddRange(OcUnlock.PlanWrites(s.P(OcUnlock.TierName), s.P(OcUnlock.BoardName), null, OcUnlock.None, 0));
                    long cpuTuneDefault;
                    bool cpuTuneNamed = s.DefaultParameters.TryGetValue("CpuTune", out cpuTuneDefault);
                    if (cpuTuneNamed && cpuTuneDefault != 0 && cpuTuneDefault != 1)
                        return Refuse(p, "The release default CpuTune = " + cpuTuneDefault + " is out of range.");
                    var left = TunerPlan.StandardSteps(s, p, cpuTuneNamed ? (uint?)cpuTuneDefault : null);
                    if (left != null) p.Notes.Add(left);
                    left = FanPlan.StandardSteps(s, p);
                    if (left != null) p.Notes.Add(left);
                    // The CU part goes through the same setter as the Graphics page (WU-042, WU-055), and it sets
                    // the release default of the manifest, not the firmware's 24 (BD-077): with 40 as the default,
                    // a reset to "Standard (24)" would take the cores away that an install gives. A release that
                    // names no CuMode gets 24, which is what the driver runs when the value is absent.
                    // The run records no choice of a person (Plan record: false). The state catalog does not let the
                    // admin clear an earlier record (CuModeChosen), so a record of another request is overwritten
                    // with the release's number, and a key without a record gets none (BD-270).
                    long cuDefault;
                    bool cuNamed = s.DefaultParameters.TryGetValue("CuMode", out cuDefault);
                    if (!cuNamed) cuDefault = CuMode.Stock;
                    else if (cuDefault != CuMode.Stock && cuDefault != CuMode.Full)
                        return Refuse(p, "The release default CuMode = " + cuDefault + " is out of range.");
                    var storedCu = s.StoredCu();
                    var cu = CuMode.Plan(storedCu, (uint)cuDefault, 0, false);
                    // The setter writes the stock choice out as CuMode = 24 (BD-077). Under a release that names no
                    // number, an explicit 24 is not a default of that release: a key with no number is then left
                    // without one, and the setter runs only for the work that remains (a stored number to change, a
                    // leftover confirmation or mask, the driver's own record, a record of a person's choice).
                    bool writesStockOnly = !cuNamed && storedCu.Mode == null && cu.Steps.Where(x => x.Changes).All(x => x.Kind == "write-24");
                    if (!cu.Refused && !writesStockOnly) { p.Cu = cu; p.Preview.AddRange(cu.Preview); }
                    else if (storedCu.Unreadable) p.Notes.Add("The graphics-core setting cannot be read and is left as it is.");
                    // The graphics settings for all games go back to "Application decides"; a game's own ones go with
                    // the per-game switches.
                    int gfxFrom = p.Writes.Count;
                    if (s.GfxKeys != null) p.Writes.AddRange(GraphicsSettings.ResetWrites(s.GfxKeys, more.Games == "reset"));
                    else p.Notes.Add("The graphics settings for games cannot be read and are left as they are.");
                    int gfxCount = p.Writes.Count - gfxFrom;
                    // Per-game switches: kept unless the user asked to reset them too (WU-055).
                    if (more.Games == "reset")
                    {
                        if (s.DefaultApplications == null) return Refuse(p, "The installed release has no list of recommended game settings. Keep the game settings or run the release installer again.");
                        foreach (var g in (s.GameProfiles ?? new Dictionary<string, string>()))
                        {
                            string def;
                            bool recommended = s.DefaultApplications.TryGetValue(g.Key, out def);
                            if (recommended && !SameSet(g.Value, def)) p.GameWrites[g.Key] = def;
                            else if (!recommended) p.GameWrites[g.Key] = "";
                        }
                        foreach (var d in s.DefaultApplications)
                            if (s.GameProfiles == null || !s.GameProfiles.ContainsKey(d.Key)) p.GameWrites[d.Key] = d.Value;
                    }
                    else p.Notes.Add("Per-game settings are kept.");
                    if (p.Writes.All(w => Same(s, w)) && p.Cu == null && p.GameWrites.Count == 0 && p.TuneSteps.Count == 0)
                        return Refuse(p, "All these settings have their release defaults already.");
                    // The driver's copy of DwmForceCpu goes with the router's and is not named twice.
                    p.Change = "Sets " + string.Join(", ", p.Writes.Take(gfxFrom).Where(w => !(IsRouteWrite(w) && RouteSwitch.IsDriverCopy(w.Path)))
                        .Select(w => w.Delete ? "removes " + w.Name : w.Name + " " + w.Number)) +
                        (gfxCount > 0 ? "; graphics settings for games: " + gfxCount + " changes back to \"Application decides\"" : "") +
                        (p.Cu != null ? "; graphics cores: " + (p.Cu.Target == CuMode.Full ? "All (40)" : "Standard (24)") : "") +
                        (p.GameWrites.Count > 0 ? "; game settings: " + p.GameWrites.Count + " games" : "") +
                        (p.TuneSteps.Count > 0 ? "; tuning: " + string.Join(", ", p.TuneSteps.Select(t => t.Kind)) : "") + ".";
                    if (p.Cu != null) p.Notes.Add("The graphics-core part cannot be undone: its old values are kept for diagnosis only.");
                    p.OfferRestart = true;
                    break;

                case "undo":
                    var target = UndoTarget(backups ?? new BackupRecord[0]);
                    p.Title = "Undo last action";
                    p.Undoable = false;
                    if (target == null) return Refuse(p, "There is no action to undo.");
                    p.UndoOf = target.File;
                    bool routeDone = false;
                    foreach (var v in target.Values)
                    {
                        string image = GameImage(v.Path);
                        if (image != null && v.Name == Profiles.ValueName) { p.GameWrites[image] = v.Existed ? v.Text ?? "" : ""; continue; }
                        if (!Allowed(v.Path, v.Name)) return Refuse(p, "The backup names " + v.Name + ", which this app does not change.");
                        // BD-296: the kill switch goes back into both copies, at the place of its first copy in the
                        // backup. A backup of a release before BD-296 holds the router's copy only.
                        if (RouteSwitch.Owns(v.Path, v.Name))
                        {
                            if (!routeDone) p.Writes.AddRange(RouteWrites(RouteBackupValue(target.Values)));
                            routeDone = true;
                            continue;
                        }
                        p.Writes.Add(v.Existed ? new RegWrite { Path = v.Path, Name = v.Name, Kind = v.Kind, Number = v.Number, Text = v.Text } : RegWrite.Remove(v.Path, v.Name));
                    }
                    if (s.GfxKeys != null) GraphicsSettings.AddKeyRemovals(p.Writes, s.GfxKeys);
                    if (p.Writes.Count > 0 && p.Writes.All(GraphicsSettings.Owns) && p.GameWrites.Count == 0 && (target.Diagnosis == null || target.Diagnosis.Count == 0))
                    {
                        // Only graphics settings for games: they apply when a game starts, no restart needed.
                        p.Change = "Restores the values found before \"" + target.Action + "\" of " + target.Utc + ".";
                        p.Effect = "the next time a game starts";
                        break;
                    }
                    p.Change = "Restores the values found before \"" + target.Action + "\" of " + target.Utc + ".";
                    var router = p.Writes.FirstOrDefault(w => w.Name == "DwmForceCpu");
                    if (router != null && (router.Delete || router.Number == 0) && !SwitchesOpenNow(s))
                        return Refuse(p, "Undo would put the desktop on the GPU route, but the GPU desktop path is closed for this start.");
                    if (router != null) p.Notes.Add(Bd060Note);
                    if (target.Diagnosis != null && target.Diagnosis.Count > 0) p.Notes.Add("The graphics-core part of that action is not undone (S6).");
                    p.Effect = "at the next restart of Windows";
                    p.OfferRestart = true;
                    break;

                case "cu-mode":
                    p.Title = "Graphics cores";
                    p.Effect = "at the next restart of Windows";
                    p.Undoable = false;
                    if (more.Cu == null) return Refuse(p, "No graphics-core choice given (--cu 24 to 40 in twos).");
                    {
                        // The number alone takes the default set of that number; with --cu-map the person's own set,
                        // which has to give exactly that number of cores. The WGPs a mask may name come from the
                        // start's own stock registers, so a mask the driver would refuse (INVALID_DISABLE) is
                        // refused here, before anything is written.
                        var stockActive = CuMode.StockActive(s.Cu);
                        uint cuTarget, cuDisable;
                        if (more.CuMap != null)
                        {
                            if (stockActive == null) return Refuse(p, "The graphics cores of this PC cannot be read, so a chosen set of cores cannot be checked. Use --cu without --cu-map.");
                            cuDisable = more.CuMap.Value;
                            if ((cuDisable & ~CuMode.Maskable(stockActive)) != 0)
                                return Refuse(p, "CuDisableWgp 0x" + cuDisable.ToString("X", CultureInfo.InvariantCulture) + " names cores the firmware of this board keeps on; only 0x"
                                    + CuMode.Maskable(stockActive).ToString("X", CultureInfo.InvariantCulture) + " may be turned off.");
                            if (CuMode.ActiveCus(cuDisable) != more.Cu.Value)
                                return Refuse(p, "CuDisableWgp 0x" + cuDisable.ToString("X", CultureInfo.InvariantCulture) + " leaves " + CuMode.ActiveCus(cuDisable)
                                    + " graphics cores, not the " + more.Cu.Value + " of --cu.");
                            cuTarget = cuDisable == CuMode.Maskable(stockActive) ? CuMode.Stock : CuMode.Full;
                            if (cuTarget == CuMode.Stock) cuDisable = 0;
                        }
                        else if (!CuMode.RequestFor(more.Cu.Value, stockActive ?? CuMode.DocumentedStockActive(), out cuTarget, out cuDisable))
                            return Refuse(p, "The number of graphics cores has to be 24 to 40 in twos.");
                        p.Cu = CuMode.Plan(s.StoredCu(), cuTarget, cuDisable);
                        if (p.Cu.Refused) { var why = p.Cu.Refusal; p.Cu = null; return Refuse(p, why); }
                        p.Preview.AddRange(p.Cu.Preview);
                        p.Change = string.Join(" ", p.Cu.Preview);
                        if (cuTarget == CuMode.Full) { p.Preview.Add(CuMode.EffectText()); p.Notes.Add("Effect: more power and heat, reference about +30 W at 1500 MHz on the lab unit, not a promise."); }
                        if (cuDisable != 0) p.Notes.Add("CuDisableWgp 0x" + cuDisable.ToString("X", CultureInfo.InvariantCulture) + " keeps " + CuMode.MaskText(cuDisable)
                            + " masked, which leaves " + p.Cu.Cores + " of the 40 graphics cores.");
                        else if (p.Cu.Before.Disable != null) p.Notes.Add("CuDisableWgp was 0x" + p.Cu.Before.Disable.Value.ToString("X", CultureInfo.InvariantCulture) + " and is removed.");
                        if (stockActive == null) p.Notes.Add("The cores of this PC cannot be read, so the default set of that number is used.");
                    }
                    p.Notes.Add("The old values are saved for diagnosis only; they are never restored and undo does not offer them (S6).");
                    p.OfferRestart = true;
                    break;

                case "cu-confirm":
                    p.Title = "Confirm 40 graphics cores";
                    p.Change = "Tells the driver that this 40-core start is healthy, so the next start keeps 40 cores.";
                    p.Effect = "at once";
                    p.Undoable = false;
                    if (!s.DriverRunning) return Refuse(p, "The driver is not running: there is no start to confirm.");
                    if (CuMode.Classify(s.Cu, s.Health != null ? (ulong?)s.Health.Generation : null) != CuClass.Waiting)
                        return Refuse(p, "No 40-core start is waiting for confirmation.");
                    p.CuConfirm = true;
                    break;

                case "game-profile":
                {
                    p.Title = "Game settings";
                    p.Undoable = true;
                    if (more.Image == null || !GameAllowed(more.Image, more.Value ?? "")) return Refuse(p, "Not a game file name or not a valid list of switches.");
                    p.GameImage = more.Image;
                    p.Effect = "the next time " + more.Image + " starts";
                    // A game's graphics and Vulkan settings (--gfx), with or without its switches (--value).
                    string gfxChange = null;
                    if (more.Gfx != null)
                    {
                        var edits = GraphicsSettings.ParseEdits(more.Gfx);
                        if (edits == null) return Refuse(p, "Not a valid list of graphics settings.");
                        if (s.GfxKeys == null) return Refuse(p, "The graphics settings cannot be read, so they are not changed.");
                        try { p.Writes.AddRange(GraphicsSettings.PlanWrites(s.GfxKeys, more.Image, edits)); }
                        catch (ArgumentException e) { return Refuse(p, e.Message); }
                        if (p.Writes.Count > 0) gfxChange = GraphicsSettings.Describe(p.Writes);
                    }
                    if (more.Value == null)
                    {
                        if (more.Gfx == null) return Refuse(p, "No game settings given (--value or --gfx).");
                        if (p.Writes.Count == 0) return Refuse(p, "These settings of " + more.Image + " are stored already.");
                        p.Change = gfxChange;
                        p.Notes.Add("These settings are shared by every game named " + more.Image + " on this PC.");
                        break;
                    }
                    string current = null;
                    if (s.GameProfiles != null) s.GameProfiles.TryGetValue(more.Image, out current);
                    var names = (more.Value ?? "").Split(new[] { ',' }, StringSplitOptions.RemoveEmptyEntries);
                    ProfileWrite pw;
                    try { pw = Profiles.PlanWrite(more.Image, string.IsNullOrEmpty(current) ? null : current, names); }
                    catch (ArgumentException e) { return Refuse(p, e.Message); }
                    if (pw.Kind == ProfileWriteKind.None && p.Writes.Count == 0) return Refuse(p, "These settings of " + more.Image + " are stored already.");
                    if (pw.Kind != ProfileWriteKind.None) p.GameWrites[more.Image] = pw.Kind == ProfileWriteKind.Set ? pw.Value : "";
                    p.Change = (pw.Kind == ProfileWriteKind.None ? "" : pw.Kind == ProfileWriteKind.Set ? "Sets the switches of " + more.Image + " to " + pw.Value + "." : "Removes the settings of " + more.Image + ".") +
                        (gfxChange != null ? (pw.Kind == ProfileWriteKind.None ? "" : " ") + gfxChange : "");
                    p.Notes.Add("These settings are shared by every game named " + more.Image + " on this PC.");
                    break;
                }

                case "graphics-defaults":
                {
                    p.Title = "Settings for all games";
                    p.Undoable = true;
                    p.Effect = "the next time a game starts";
                    var edits = GraphicsSettings.ParseEdits(more.Gfx);
                    if (edits == null) return Refuse(p, "Not a valid list of graphics settings.");
                    if (s.GfxKeys == null) return Refuse(p, "The graphics settings cannot be read, so they are not changed.");
                    try { p.Writes.AddRange(GraphicsSettings.PlanWrites(s.GfxKeys, null, edits)); }
                    catch (ArgumentException e) { return Refuse(p, e.Message); }
                    if (p.Writes.Count == 0) return Refuse(p, "These settings for all games are stored already.");
                    p.Change = GraphicsSettings.Describe(p.Writes);
                    p.Notes.Add("A game's own setting wins over the setting for all games.");
                    break;
                }

                case OcUnlock.Action:
                {
                    // The overclock unlock (OcUnlock.cs). The window asked for the cooler and showed the risks before it
                    // planned this; the plan writes the tier and this board's fingerprint as the driver reports it now,
                    // never a number the window chose. The driver reads both at its next start.
                    p.Title = "Higher clocks for the cooling";
                    p.Effect = "at the next restart of Windows";
                    p.Undoable = true;
                    if (more.OcTier == null || !OcUnlock.IsTier(more.OcTier.Value)) return Refuse(p, "No cooling type given.");
                    if (!OcUnlock.Available) return Refuse(p, "This board does not take a cooling type: the driver does not identify it as a BC-250.");
                    uint tier = more.OcTier.Value;
                    p.Writes.AddRange(OcUnlock.PlanWrites(s.P(OcUnlock.TierName), s.P(OcUnlock.BoardName), s.P("DpmMaxMHz"), tier, OcUnlock.Board,
                        s.P(OcUnlock.CpuMaxName), s.P(OcUnlock.CpuUvName)));
                    if (p.Writes.Count == 0) return Refuse(p, "This cooling type is stored already.");
                    OcUnlock.NoteLowered(p);
                    p.Change = tier == OcUnlock.None ? "Removes the cooling type: the standard limits of " + OcUnlock.GpuMaxMHz(0) + " MHz (graphics) and "
                        + OcUnlock.CpuMaxMHz(0) + " MHz (processor) apply." : "Cooling type " + tier + " (OcTier) on board " + OcUnlock.Board.ToString("X8") + ": up to "
                        + OcUnlock.GpuMaxMHz(tier) + " MHz graphics at " + OcUnlock.GpuMaxMv(tier) + " mV and " + OcUnlock.CpuMaxMHz(tier) + " MHz processor.";
                    if (tier != OcUnlock.None)
                    {
                        p.Notes.Add("The higher limits are a choice, not a default: the clock ceiling and the processor limit stay where they are until they are raised.");
                        p.PlainNotes.Add(Strings.T("oc.note.limits"));
                    }
                    p.OfferRestart = true;
                    break;
                }

                case "tdr-delay":
                {
                    // How long Windows waits for the graphics before it resets them (TdrSetting.cs, BD-079). Windows
                    // reads the value when it starts, so the change applies at the next restart of Windows. The
                    // driver does not have to be running for this: it is a Windows setting, and a tester whose
                    // picture already broke must be able to lengthen the wait.
                    p.Title = "Waiting time for the graphics";
                    p.Effect = "at the next restart of Windows";
                    p.Undoable = true;
                    if (more.Tdr == null) return Refuse(p, "No waiting time given.");
                    if (!TdrSetting.IsValid(more.Tdr.Value))
                        return Refuse(p, "The waiting time must be between " + TdrSetting.Min + " and " + TdrSetting.Max + " seconds.");
                    if (s.TdrError != null) return Refuse(p, "The waiting time for the graphics cannot be read, so it is not changed: " + s.TdrError);
                    p.Writes.AddRange(TdrSetting.PlanWrites(s.Tdr(), more.Tdr.Value));
                    if (p.Writes.Count == 0) return Refuse(p, "Windows waits " + more.Tdr.Value + " seconds for the graphics already.");
                    p.Change = TdrSetting.Describe(s.Tdr(), more.Tdr.Value);
                    p.OfferRestart = true;
                    break;
                }

                case "game-log-on":
                {
                    // "Record game logs" (GameLog.cs). The driver does not have to be running: the shells and the
                    // engines read the switch themselves, and a person whose game does not start at all is exactly
                    // the person who needs the log. It takes effect the next time a game starts, because a shell
                    // reads the switch once, when it loads.
                    p.Title = "Record game logs";
                    p.Effect = "the next time a game starts";
                    p.Undoable = true;
                    if (more.Minutes == null) return Refuse(p, "No recording time given.");
                    if (!GameLog.IsValidMinutes(more.Minutes.Value))
                        return Refuse(p, "The recording time must be between " + GameLog.MinMinutes + " and " + GameLog.MaxMinutes + " minutes.");
                    if (s.GameLogError != null) return Refuse(p, "The recording switch cannot be read, so it is not changed: " + s.GameLogError);
                    // The instant is this reading's clock. The helper plans again from its own snapshot before it
                    // writes, so the number that is written is never older than that run.
                    var startedAt = DateTime.UtcNow;
                    try { p.Writes.AddRange(GameLog.PlanOn(more.Minutes.Value, startedAt)); }
                    catch (ArgumentException e) { return Refuse(p, e.Message); }
                    p.GameLogFolder = true;
                    p.Change = GameLog.DescribeOn(more.Minutes.Value, startedAt);
                    p.Notes.Add("The logs name the games that run while recording is on, and they go into a folder every user of this computer can read.");
                    break;
                }

                case "game-log-off":
                {
                    p.Title = "Record game logs";
                    p.Effect = "the next time a game starts";
                    p.Undoable = true;
                    if (more.Minutes != null) return Refuse(p, "Stopping the recording takes no recording time.");
                    if (s.GameLogError != null) return Refuse(p, "The recording switch cannot be read, so it is not changed: " + s.GameLogError);
                    p.Writes.AddRange(GameLog.PlanOff(s.GameLogUntil));
                    if (p.Writes.Count == 0) return Refuse(p, "The game logs are not being recorded.");
                    p.Change = GameLog.DescribeOff();
                    break;
                }

                case "tune-trial":
                case "tune-keep":
                case "tune-stop":
                case "tune-reset":
                case "cpu-enable":
                case "cpu-disable":
                case "cpu-readback":
                case "cpu-trial":
                case "cpu-keep":
                case "cpu-stop":
                case "cpu-reset":
                case "core-mask":
                case CpuSpeed.Action:
                {
                    var why = TunerPlan.Fill(action, s, more, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case "fan-auto":
                case "fan-curve":
                case "fan-test":
                case "fan-boost-on":
                case "fan-boost-off":
                {
                    var why = FanPlan.Fill(action, s, more, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case BootLogoSetting.ActionOn:
                case BootLogoSetting.ActionOff:
                {
                    var why = BootLogoSetting.Fill(action, s, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case "compute-queue-on":
                case "compute-queue-off":
                case "gdi-accel-on":
                case "gdi-accel-off":
                {
                    var why = DriverFeatures.Fill(action, s, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case HardwarePointerSetting.ActionOn:
                case HardwarePointerSetting.ActionOff:
                {
                    var why = HardwarePointerSetting.Fill(action, s, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case ScaledStart.Action:
                {
                    var why = ScaledStart.Fill(s, p);
                    if (why != null) return Refuse(p, why);
                    break;
                }

                case "game-undo":
                case "game-redo":
                {
                    bool redo = action == "game-redo";
                    p.Title = redo ? "Redo the game change" : "Undo the game change";
                    p.Undoable = true;
                    if (more.Image == null || !Profiles.IsValidImage(more.Image)) return Refuse(p, "Not a game file name.");
                    var t = redo ? GameRedoTarget(backups ?? new BackupRecord[0], more.Image) : GameUndoTarget(backups ?? new BackupRecord[0], more.Image);
                    if (t == null) return Refuse(p, redo ? "There is no undone change of " + more.Image + " to redo." : "There is no change of " + more.Image + " to undo.");
                    p.UndoOf = t.File;
                    p.GameImage = more.Image;
                    var v = t.Values.FirstOrDefault(x => GameImage(x.Path) != null && string.Equals(GameImage(x.Path), more.Image, StringComparison.OrdinalIgnoreCase) && x.Name == Profiles.ValueName);
                    if (v != null) p.GameWrites[more.Image] = v.Existed ? v.Text ?? "" : "";
                    // The game's graphics and Vulkan values of that change, and its keys left empty by the restore.
                    foreach (var g in t.Values.Where(x => string.Equals(GraphicsSettings.AppImage(x.Path), more.Image, StringComparison.OrdinalIgnoreCase)))
                    {
                        if (!Allowed(g.Path, g.Name)) return Refuse(p, "The saved change names " + g.Name + ", which this app does not change.");
                        p.Writes.Add(g.Existed ? new RegWrite { Path = g.Path, Name = g.Name, Kind = g.Kind, Number = g.Number, Text = g.Text } : RegWrite.Remove(g.Path, g.Name));
                    }
                    if (v == null && p.Writes.Count == 0) return Refuse(p, "The saved change does not name " + more.Image + ".");
                    if (s.GfxKeys != null) GraphicsSettings.AddKeyRemovals(p.Writes, s.GfxKeys);
                    p.Effect = "the next time " + more.Image + " starts";
                    p.Change = (redo ? "Restores the settings of " + more.Image + " from before the undo of " : "Restores the settings of " + more.Image + " from before the change of ") + t.Utc + ".";
                    break;
                }
            }
            foreach (var w in p.Writes)
            {
                if (w.DeleteKey ? !GraphicsSettings.KeyRemovalAllowed(w.Path) : !Allowed(w.Path, w.Name))
                    return Refuse(p, "internal: " + (w.DeleteKey ? "the key " + w.Path : w.Name) + " is not on the list of values this app may write");
                // A boot setting is checked for its value too: an undo takes the value from a backup file.
                if (ScaledStart.Owns(w.Path) && !ScaledStart.Valid(w))
                    return Refuse(p, "internal: the boot setting write \"" + w.Name + "\" is not one this app may make");
            }
            foreach (var g in p.GameWrites)
                if (!GameAllowed(g.Key, g.Value)) return Refuse(p, "internal: " + g.Key + " is not a game this app may change");
            if (p.Cu != null && !p.Cu.Steps.All(CuMode.Allowed)) return Refuse(p, "internal: a graphics-core step is not allowed");
            return p;
        }

        public sealed class PlanArgs
        {
            public uint? Cu;                    // the graphics cores a person asked for: 24 to 40 in twos
            public uint? CuMap;                 // the CuDisableWgp mask of a hand-picked set, instead of the default set of that number
            public string Games, Image, Value;
            // The graphics settings (GraphicsSettings.ParseEdits): graphics-defaults for all games, game-profile for
            // its game. "FrameRateLimit=60,VSync=unset".
            public string Gfx;
            // The tuning page: the curve as 11 values ("820,840,..."), the trial window in ms, and the processor's
            // clock, undervolt steps, temperature cap and core count.
            public string Curve;
            public uint? Window, CpuClock, CpuUv, CpuTemp, Cores;
            // tdr-delay: the waiting time in seconds that the person chose (TdrSetting.Choices).
            public uint? Tdr;
            // oc-tier and cpu-clock: the cooling type the person chose (OcUnlock.None, Air, Liquid).
            public uint? OcTier;
            // cpu-clock from the card: the step that its button named. The window plans from a new reading, and a plan with
            // another step is refused. The helper compares the whole plan (OcUnlock.Shown), so it does not need this.
            public SpeedStep? Step;
            // game-log-on: how many minutes of game logs to record (GameLog.Choices).
            public uint? Minutes;
            // The fan card: the choice (standard, quiet, performance, custom) and a custom curve as "40:50,60:70,...".
            public string FanProfile, FanCurve;
            public uint? FanTestPct;            // fan-test: the duty of the short test
        }

        static bool SameSet(string a, string b)
        {
            Func<string, HashSet<string>> set = x => new HashSet<string>((x ?? "").Split(new[] { ',' }, StringSplitOptions.RemoveEmptyEntries), StringComparer.Ordinal);
            return set(a).SetEquals(set(b));
        }

        // The image of a per-game backup value's path, or null for any other path.
        public static string GameImage(string path)
        {
            var prefix = Profiles.RegistryPath + "\\";
            if (path == null || !path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) return null;
            var image = path.Substring(prefix.Length);
            return Profiles.IsValidImage(image) ? image : null;
        }

        static bool IsGameRecord(BackupRecord b) { return b.Action == "game-profile" || b.Action == "game-undo" || b.Action == "game-redo"; }

        static List<BackupRecord> GameRecords(IEnumerable<BackupRecord> backups, string image)
        {
            return backups.Where(b => IsGameRecord(b) && b.File != null && b.Args != null && b.Args.Any(a => string.Equals(a, "image=" + image, StringComparison.OrdinalIgnoreCase)))
                .OrderByDescending(b => b.Utc, StringComparer.Ordinal).ThenByDescending(b => b.File, StringComparer.Ordinal).ToList();
        }

        // Undo: the newest change (or redo) of this game not undone yet.
        public static BackupRecord GameUndoTarget(IEnumerable<BackupRecord> backups, string image)
        {
            var list = GameRecords(backups, image);
            var undone = new HashSet<string>(list.Where(b => b.Undoes != null).Select(b => b.Undoes), StringComparer.OrdinalIgnoreCase);
            return list.FirstOrDefault(b => (b.Action == "game-profile" || b.Action == "game-redo") && !undone.Contains(b.File));
        }

        // Redo: the newest undo of this game not redone yet, when no change came after it (a new change clears the redo).
        public static BackupRecord GameRedoTarget(IEnumerable<BackupRecord> backups, string image)
        {
            var list = GameRecords(backups, image);
            var undone = new HashSet<string>(list.Where(b => b.Undoes != null).Select(b => b.Undoes), StringComparer.OrdinalIgnoreCase);
            foreach (var b in list)
            {
                if (b.Action == "game-profile") return null;
                if (b.Action == "game-undo" && !undone.Contains(b.File)) return b;
            }
            return null;
        }

        // The newest backup an undo has not restored yet, among the undoable ones. Per-game changes have their own undo.
        public static BackupRecord UndoTarget(IEnumerable<BackupRecord> backups)
        {
            var list = backups.ToList();
            var undone = new HashSet<string>(list.Where(b => b.Undoes != null).Select(b => b.Undoes), StringComparer.OrdinalIgnoreCase);
            return list.Where(b => b.Undoable && b.File != null && !undone.Contains(b.File) && !IsGameRecord(b))
                .OrderByDescending(b => b.Utc, StringComparer.Ordinal).ThenByDescending(b => b.File, StringComparer.Ordinal).FirstOrDefault();
        }

        public static string BackupFileName(DateTime utc)
        {
            return "backup-" + utc.ToString("yyyyMMdd'T'HHmmssfff'Z'", CultureInfo.InvariantCulture) + ".json";
        }
    }
}
