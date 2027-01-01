# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compile unchanged connector transactions against host boundary fakes."""
import argparse
import hashlib
import re
from pathlib import Path


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--omit-generation", action="store_true")
    p.add_argument("--omit-open-cleanup", action="store_true")
    p.add_argument("--omit-cold-recovery", action="store_true")
    p.add_argument("--omit-prepare-cleanup", action="store_true")
    p.add_argument("--omit-first-failure", action="store_true")
    p.add_argument("--nested-hdmi-stop", action="store_true")
    p.add_argument("--omit-diagnostic-replay", action="store_true")
    p.add_argument("--write-requested-value", action="store_true")
    p.add_argument("--wrong-recovery-target", action="store_true")
    p.add_argument("--omit-surface-adopt", action="store_true")
    p.add_argument("--keep-resume-suspended", action="store_true")
    p.add_argument("--omit-detached-mode", action="store_true")
    p.add_argument("--drop-optc-term", action="store_true")
    p.add_argument("--omit-rate-limit", action="store_true")
    p.add_argument("--omit-dto-check", action="store_true")
    p.add_argument("--omit-inherited-target", action="store_true")
    p.add_argument("--keep-disable-generation", action="store_true")
    p.add_argument("--class-ignores-start", action="store_true")
    p.add_argument("--class-index-uncompacted", action="store_true")
    p.add_argument("--class-pitch-scaled", action="store_true")
    p.add_argument("--inherited-class-in-current", action="store_true")
    p.add_argument("--gate-dp-stream-blank", action="store_true")
    p.add_argument("--gate-tx-disable", action="store_true")
    p.add_argument("--adopt-without-vrr", action="store_true")
    p.add_argument("--adopt-without-sound", action="store_true")
    p.add_argument("--offer-without-fallback", action="store_true")
    p.add_argument("--offer-without-end", action="store_true")
    p.add_argument("--aux-open-leave", action="store_true")
    p.add_argument("--offer-retains-failure", action="store_true")
    args = p.parse_args()
    source = Path(__file__).resolve().parents[1] / "connector_link.c"
    data = source.read_text(encoding="utf-8")
    types = data[data.index("#define LINK_TAG"):data.index("static ULONGLONG LinkNow")]
    names = (
        "LinkNow LinkOwned Begin End ClockSessionEnter ClockSessionLeave LinkStep SaveFailure RetainFailure PreviousTargetRecord RetainRecovery LogTarget LogFailure TargetRecord AtomAllowed AtomRead AtomWrite AtomNow LinkDelay LinkRead LinkWrite LinkStall DpInfoRead DpInfoWrite DpInfoStall HdmiInfoOwned HdmiInfoRead HdmiInfoWrite HdmiInfoDelay DpInfoUpdateLocked DpVrrPacketUpdateLocked HdmiVrrPacketUpdateLocked HdmiVrrStopActiveSlotsLocked DpMsaIgnore ClearDeviceVrrState WireReset SourceOff AudioSinkForget ConnectorLinkDisarmVrrLocked Protocol SignalFor LinkCaps LowerRate LinkSettingsValid PlanDisplay PlanWire Plan LogPlanRefusal PlanClasses CloseAux OpenAuxIfClosed LogOpenDiagnostic ConnectorLinkLogOpen OpenResult OpenContext TimingMatchesInherited InheritedTarget LogDownstream ConnectorLinkPrepare "
        "TrainRead TrainWrite TrainEnable TrainPattern TrainDrive TrainDisable PconCurrent PconRead PconWrite PconDelay PconIoInit PconLowerCeilingLocked ForgetPconLocked ConnectorLinkDisarmPconLocked DscRead DscWrite DscIoInit ConnectorLinkDisarmDscLocked CecRead CecWrite CecDelay CecIoInit CecSnapshotBeginLocked CecCommitDeltaLocked CecSuspendLocked CecResumeReapplyAuxLocked CecResumeReapplyLocked CecDisableOnReleaseLocked "
        "CursorPipe HardwareTxActive HardwareOutputActive DisableOwned ConnectorLinkDisable ConnectorLinkCheck TrainingResult MeasureDto WireDepth ApplyPipe PconFailed ApplyPconFrl ApplyPconColor ApplyTraining ApplySink ApplyDp ApplyHdmiStream ApplyTmds ApplyPicture ApplyVrr ApplyCommitted Apply PathAnswer CommitBridge SameWire TimingOnWire InheritedPictureLacks PreserveTiming KeepPicture AdmitTiming AdmitDetach CommitGuard CommitAdmit CommitBlank CapturePrevious CommitSwitch SaveFailedChange CommitRecover CommitChange CommitWrite CanKeepPicture CommitKept CommitLink ConnectorLinkCommitResult ConnectorLinkCommit "
        "ConnectorLinkCurrentSignal ConnectorLinkNeedsPowerOn ConnectorLinkUsesDsc SuspendStreamLocked SuspendLink ConnectorLinkSuspend ConnectorLinkSuspendLocal ConnectorLinkResume ConnectorLinkResumeChanged "
        "HandoffTarget ConnectorLinkHandoff ConnectorLinkRelease ConnectorLinkGetLimits ConnectorLinkGetPconLimits ConnectorLinkUpdateHdrMeta ConnectorLinkUpdateVrrState CecFillReplyFromState ConnectorCecRequest"
    ).split()
    chunks = []
    for name in names:
        matches = list(re.finditer(r"(?m)^(?:static )?(?:ULONGLONG|uint64_t|int|long|void|ULONG|LONG|NTSTATUS|BOOLEAN)\s+" + name + r"\([^;]*?\)\s*\{", data))
        if len(matches) != 1:
            raise SystemExit(f"Expected one definition of {name}, found {len(matches)}")
        start = matches[0].start()
        brace = data.index("{", matches[0].start())
        depth = 1
        end = brace + 1
        # These selected bodies contain no braces in string literals/comments.
        while depth:
            depth += (data[end] == "{") - (data[end] == "}")
            end += 1
        body = data[start:end]
        if args.wrong_recovery_target and name == "CommitRecover":
            needle = "Apply(c,&c->Previous,c->Caps,Surface,BlankUntilPlane)"
            if body.count(needle) != 1:
                raise SystemExit("Expected one previous-plan recovery")
            body = body.replace(needle, "Apply(c,&c->Next,c->Caps,Surface,BlankUntilPlane)")
        if args.keep_resume_suspended and name == "ConnectorLinkResumeChanged":
            # BD-188: 31v3's changed-sink resume, which left the link suspended.
            needle = "if(c)c->Suspended=FALSE;"
            if body.count(needle) != 1:
                raise SystemExit("Changed-sink resume mutation anchor changed")
            body = body.replace(needle, "(void)c;")
        if args.keep_disable_generation and name == "ConnectorLinkDisable":
            # ISM 23: the disable before the fix, which left a failed disable's generation on the active link.
            needle = "if(c->Active)c->Generation=sinkGeneration;"
            if body.count(needle) != 1:
                raise SystemExit("Disable generation mutation anchor changed")
            body = body.replace(needle, "(void)sinkGeneration;")
        if args.omit_surface_adopt and name == "ConnectorLinkDisable":
            # BD-195: 31v2's detach, which set RuntimeDisplayChanged over an empty RuntimePost.
            needle = "DcnLinkSurfaceAdopt(Device);"
            if body.count(needle) != 1:
                raise SystemExit("Surface adoption mutation anchor changed")
            body = body.replace(needle, "(void)0;")
        if args.omit_detached_mode and name == "CommitSwitch":
            # BD-090: an OS detach that forgets the mode it took down, so the release falls back to the first target.
            needle = "if(c->Previous.Valid) {c->Detached=c->Previous;c->DetachedGeneration=r->Snapshot->Generation;}"
            if body.count(needle) != 1:
                raise SystemExit("Detached mode mutation anchor changed")
            body = body.replace(needle, "(void)0;")
        # BD-177: a refusal line that keeps the check but loses the term of the OPTC gate is the mutant that
        # proves the term is read from the gate and not invented by the log.
        if args.drop_optc_term and name == "PlanDisplay":
            needle = "Refusal->Check=LINK_PLAN_OPTC;Refusal->Optc=(ULONG)result;"
            if body.count(needle) != 1:
                raise SystemExit("OPTC term mutation anchor changed")
            body = body.replace(needle, "Refusal->Check=LINK_PLAN_OPTC;")
        # BD-139: the three guards of the faster links. Without the ceiling a failed HBR2 training is retried on
        # every commit, without the measurement a DTO above its modulo goes unseen, and without the inherited target
        # the firmware timing of BD-122 leaves the mode list.
        if args.omit_rate_limit and name == "TrainingResult":
            needle = "c->RateLimit=lower;"
            if body.count(needle) != 1:
                raise SystemExit("Rate limit mutation anchor changed")
            body = body.replace(needle, "(void)lower;")
        if args.omit_dto_check and name == "Apply":
            needle = "LINK_CALL(c,BC250_LINK_OTG_ENABLE,MeasureDto(c,m));"
            if body.count(needle) != 1:
                raise SystemExit("DTO check mutation anchor changed")
            body = body.replace(needle, "(void)0;")
        if args.omit_inherited_target and name == "ConnectorLinkPrepare":
            needle = "InheritedTarget(Sink,&inherited);"
            if body.count(needle) != 1:
                raise SystemExit("Inherited target mutation anchor changed")
            body = body.replace(needle, "(void)0;")
        # BD-407: the four guards of the plan classes of a target. Without the start fact each discovery plans
        # the 64-bit class. With the index of the list before the loop, the classes of a kept target are those
        # of another one. With a scaled 4-byte pitch, the plan of 1366 pixels has 1408 pixels and not the 1376
        # of the primary. With the plan in the current mode, the mode of the firmware loses its 32-bit plan.
        if args.class_ignores_start and name == "PlanClasses":
            needle = "if(!c->Device->DcnPrimary64)return BC250_SOURCE_PLAN_32;"
            if body.count(needle) != 1:
                raise SystemExit("Plan class start mutation anchor changed")
            body = body.replace(needle, "(void)0;")
        if args.class_index_uncompacted and name == "ConnectorLinkPrepare":
            needle = "Sink->TargetPlans[count]=(UCHAR)PlanClasses(c,&c->Next,&class64);"
            if body.count(needle) != 1:
                raise SystemExit("Plan class index mutation anchor changed")
            body = body.replace(needle, "Sink->TargetPlans[i]=(UCHAR)PlanClasses(c,&c->Next,&class64);")
        if args.class_pitch_scaled and name == "PlanDisplay":
            needle = "bc250_scanout_primary_pitch(t->HActive,bytes)"
            if body.count(needle) != 1:
                raise SystemExit("Plan class pitch mutation anchor changed")
            body = body.replace(needle, "m->Pitch/4u*bytes")
        if args.inherited_class_in_current and name == "ConnectorLinkPrepare":
            needle = "c->Next=c->Current;Sink->TargetPlans[i]=(UCHAR)PlanClasses(c,&c->Next,&class64);"
            if body.count(needle) != 1:
                raise SystemExit("Inherited plan class mutation anchor changed")
            body = body.replace(needle, "Sink->TargetPlans[i]=(UCHAR)PlanClasses(c,&c->Current,&class64);")
        if args.write_requested_value and name == "AtomWrite":
            needle = "WRITE_REGISTER_ULONG(c->Device->Mmio+Dword,effective)"
            if body.count(needle) != 1:
                raise SystemExit("Expected one effective-value hardware write")
            body = body.replace(needle, "WRITE_REGISTER_ULONG(c->Device->Mmio+Dword,Value)")
        if args.omit_diagnostic_replay and name == "ConnectorLinkLogOpen":
            body = body[:body.index("{")] + "{ (void)Device; }"
        if args.nested_hdmi_stop and name == "CommitSwitch":
            needle = "HdmiLinkStopOwned(d)"
            if body.count(needle) != 1:
                raise SystemExit("Nested HDMI stop mutation anchor changed")
            body = body.replace(needle, "HdmiLinkStop(d)")
        if args.omit_generation and name == "LinkOwned":
            needle = "c->Cleanup || ConnectorGenerationCurrent(c->Device,c->Generation)"
            if body.count(needle) != 1:
                raise SystemExit("Generation negative-control anchor changed")
            body = body.replace(needle, "1")
        if args.omit_prepare_cleanup and name == "ConnectorLinkPrepare":
            needle = "Device->ConnectorLinkCleanup=ConnectorLinkRelease(Device);"
            if body.count(needle) != 1:
                raise SystemExit("Prepare cleanup propagation anchor changed")
            body = body.replace(needle, "(void)ConnectorLinkRelease(Device);")
        if args.omit_open_cleanup and name == "OpenContext":
            needle = "if(c->AtomWorkspace)ExFreePoolWithTag(c->AtomWorkspace,LINK_WORK_TAG);"
            if body.count(needle) != 1:
                raise SystemExit("Open cleanup mutation anchor changed")
            body = body.replace(needle, "(void)c->AtomWorkspace;")
        if args.omit_cold_recovery and name == "CommitChange":
            needle = "c->Previous.Valid=c->Active && c->Current.Valid;"
            if body.count(needle) != 1:
                raise SystemExit("Cold recovery mutation anchor changed")
            body = body.replace(needle, "c->Previous.Valid=c->Active && c->Current.Valid && !c->Current.Inherited;")
        if args.gate_dp_stream_blank and name == "DisableOwned":
            needle = "LINK_CALL(c,BC250_LINK_STREAM_BLANK,Bc250DpStreamBlank(&c->Io));"
            if body.count(needle) != 1:
                raise SystemExit("DP stream blank mutation anchor changed")
            body = body.replace(needle, "if(c->Protocol==BC250_LINK_DP && c->NeedsDisable) {" + needle + "}")
        if args.gate_tx_disable and name == "DisableOwned":
            needle = "if(c->NeedsDisable || hwTx)"
            if body.count(needle) != 1:
                raise SystemExit("TX disable mutation anchor changed")
            body = body.replace(needle, "if(c->NeedsDisable)")
        # Keep each negative control tied to one statement of the live transaction.
        for enabled, target, needle, change in (
            (args.adopt_without_vrr, "InheritedPictureLacks",
                "BC250_VRR_OPTC2_MAX_VTOTAL,&range))return TRUE;", "BC250_VRR_OPTC2_MAX_VTOTAL,&range) && !r->Timing)return TRUE;"),
            (args.adopt_without_sound, "InheritedPictureLacks",
                "DpAudioAwaitsModeSet(c->Device,&sink->Info)", "DpAudioAwaitsModeSet(c->Device,&sink->Info) && !r->Timing"),
            (args.offer_without_fallback, "CommitLink",
                "&& CanKeepPicture(c,r,Out)", "&& CanKeepPicture(c,r,Out) && !r->Timing"),
            (args.offer_without_end, "InheritedPictureLacks",
                "c->Current.Inherited!=LINK_INHERITED_MODE", "c->Current.Inherited==LINK_DRIVER_MODE"),
            (args.aux_open_leave, "OpenAuxIfClosed",
                "!held && c->Aux.Open", "!held && NT_SUCCESS(status) && c->Aux.Open"),
            (args.offer_retains_failure, "CommitLink",
                "status=CommitKept(c,r,Out,&back,&finish);", "RetainFailure(d,&back.Original);status=CommitKept(c,r,Out,&back,&finish);"),
        ):
            if enabled and name == target:
                if body.count(needle) != 1:
                    raise SystemExit(f"Connector mutation anchor changed in {target}")
                body = body.replace(needle, change)
        if args.omit_first_failure and name == "CommitLink":
            for value in ("&c->Failure", "&back.Original"):
                needle = f"RetainFailure(d,{value});"
                if body.count(needle) != 1:
                    raise SystemExit("Original failure mutation anchors changed")
                body = body.replace(needle, "(void)d;")
        chunks.append(f'#line {data.count(chr(10), 0, start)+1} "connector_link.c"\n{body}\n')
    args.out.mkdir(parents=True, exist_ok=True)
    psp_source=source.with_name("psp.c")
    psp=psp_source.read_text(encoding="utf-8")
    session=psp[psp.index("NTSTATUS PspSessionAcquire("):psp.index("static void PspExecutePrepared(")]
    chunks.insert(0,session)
    hdmi_source = source.with_name("hdmi_link.c")
    hdmi = hdmi_source.read_text(encoding="utf-8")
    hdmi_types = hdmi[hdmi.index("typedef struct HDMI_LINK_CONTEXT"):hdmi.index("static int Owned")]
    hdmi_bodies = []
    for name in ("HdmiLinkStopOwned", "HdmiLinkStop", "HdmiLinkGetRestoreFailure"):
        match = list(re.finditer(r"(?m)^(?:BOOLEAN|void) " + name + r"\([^;]*?\)\s*\{", hdmi))
        if len(match) != 1:
            raise SystemExit(f"Expected one {name} definition")
        start = match[0].start()
        end = hdmi.index("{", start) + 1
        depth = 1
        while depth:
            depth += (hdmi[end] == "{") - (hdmi[end] == "}")
            end += 1
        hdmi_bodies.append(hdmi[start:end])
    (args.out / "hdmi_stop_types.inc").write_text(hdmi_types, encoding="utf-8")
    (args.out / "hdmi_stop_bodies.inc").write_text("\n".join(hdmi_bodies), encoding="utf-8")
    print(f"hdmi_link.c SHA256 {hashlib.sha256(hdmi_source.read_bytes()).hexdigest()}; 3 unchanged stop/detail bodies")
    # BD-169 review: the decision a refused start makes about the hardware it touched reads the terminal
    # cleanup result that ConnectorLinkPrepare keeps on the device, so the real decision belongs with the
    # real prepare and release. It needs nothing of connector.c but the device field.
    connector_source = source.with_name("connector.c")
    connector = connector_source.read_text(encoding="utf-8")
    decisions = []
    power_source = source.with_name("power.c")
    power = power_source.read_text(encoding="utf-8")
    for name in ("ConnectorRefusalPreserved", "ConnectorBeginDrain", "ConnectorDrain",
                 "ConnectorSuspend", "PowerAdapterDown"):
        unit = power if name == "PowerAdapterDown" else connector
        match = list(re.finditer(r"(?m)^(?:static )?(?:BOOLEAN|NTSTATUS|void) " + name + r"\([^;]*?\)\s*\{", unit))
        if len(match) != 1:
            raise SystemExit(f"Expected one {name} definition")
        start = match[0].start()
        end = unit.index("{", start) + 1
        depth = 1
        while depth:
            depth += (unit[end] == "{") - (unit[end] == "}")
            end += 1
        decisions.append(unit[start:end])
    (args.out / "connector_decision.inc").write_text("\n".join(decisions), encoding="utf-8")
    print(f"connector.c SHA256 {hashlib.sha256(connector_source.read_bytes()).hexdigest()};"
          f" {len(decisions)} unchanged connector decisions")
    print(f"power.c SHA256 {hashlib.sha256(power_source.read_bytes()).hexdigest()}")
    (args.out / "connector_link_types.inc").write_text(types, encoding="utf-8")
    (args.out / "connector_link_bodies.inc").write_text("\n".join(chunks), encoding="utf-8")
    print(f"connector_link.c SHA256 {hashlib.sha256(source.read_bytes()).hexdigest()}; {len(names)} unchanged bodies"
          + ("; generation predicate mutant" if args.omit_generation else ""))


if __name__ == "__main__":
    main()

