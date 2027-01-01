# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import argparse
p=argparse.ArgumentParser();p.add_argument('--source',type=Path,required=True);p.add_argument('--out',type=Path,required=True)
# BD-188 negative controls: the pre-fix behaviour, one per requirement.
p.add_argument('--old-display-gate',action='store_true',help='a failed display step returns before the engines are saved')
p.add_argument('--old-post-gate',action='store_true',help='a refused POST ownership at D0 keeps the engines suspended')
# BD-188 D-2 negative controls.
p.add_argument('--forced-d1',action='store_true',help='the forced way down also for D1 without a sleep action')
p.add_argument('--witness-ignored',action='store_true',help='the restore after an unsaved way down ignores the witness')
p.add_argument('--failed-restore-active',action='store_true',help='a failed restore ends in ACTIVE')
p.add_argument('--lost-before-witness',action='store_true',help='the blocks take the power-lost state before the witness proves it')
# BD-341 negative control: a firmware pipe lit at D0 on a start without a firmware display keeps showing.
p.add_argument('--no-firmware-hold',action='store_true',help='a firmware display found at D0 on a NO_POST start is not held black')
# Multi-GPU power guards negative controls: each removes one profile/display-backend/board guard.
p.add_argument('--no-profile-guard',action='store_true',help='GpuSetPowerRetained runs Cyan Skillfish sequence on non-GC10.1.3 profiles')
p.add_argument('--no-down-profile-guard',action='store_true',help='PowerAdapterDown touches DCN 2.01 / bridge before checking GC 10.1.3 profile')
p.add_argument('--no-down-display-guard',action='store_true',help='PowerAdapterDown runs DCN 2.01 display suspend when DisplayBackend is not DCN 2.01')
p.add_argument('--no-restore-display-guard',action='store_true',help='PowerRestoreDisplay runs DCN 2.01 display restore when DisplayBackend is not DCN 2.01')
p.add_argument('--no-resume-notify-guard',action='store_true',help='GpuSetPowerRetained calls ConnectorResumeNotifications when DisplayBackend is not DCN 2.01')
p.add_argument('--no-thermal-board-guard',action='store_true',help='PowerFailedThermal runs SMU/CPU recovery when Smu.BoardAllowed is FALSE')
a=p.parse_args()
s=a.source.read_text()
def function(sig):
 start=s.index(sig);return s[start:s.index('\n}\n',start)+3]
def mutate(text,old,new):
 if text.count(old)!=1:raise SystemExit('Mutation anchor missing or ambiguous: '+old)
 return text.replace(old,new)
body='\n'.join(function(sig) for sig in ['static void PowerWitnessArm(', 'static ULONG PowerWitnessTake(', 'static BOOLEAN PowerDownStepFailed(', 'static void PowerHoldFirmwarePipe(', 'static NTSTATUS PowerRestoreDisplay(', 'static NTSTATUS PowerResumeClock(', 'NTSTATUS GpuSetPowerRetained(', 'void PowerFailedThermal(', 'NTSTATUS PowerAdapterDown('])
if a.forced_d1:
 body=mutate(body,'BOOLEAN lossExpected=Bc250PowerLossExpected((unsigned)State,(unsigned)Action) ? TRUE : FALSE;','BOOLEAN lossExpected=TRUE;')
if a.witness_ignored:
 # A condition that never holds and that cl /W4 does not take as a constant (C4127 under /WX stops the build).
 body=mutate(body,'if (verdict!=BC250_POWER_WITNESS_LOST && unsaved) {','if (unsaved && !unsaved) {')
if a.failed_restore_active:
 body=mutate(body,'InterlockedExchange(&Device->RetainedPowerPhase,BC250_POWER_FAILED);\nDone:','InterlockedExchange(&Device->RetainedPowerPhase,BC250_POWER_ACTIVE);\nDone:')
if a.lost_before_witness:
 anchor='    verdict=PowerWitnessTake(Device,unsaved);'
 body=mutate(body,anchor,'    if (unsaved) {IhPowerLost(Device);GfxPowerLost(Device);PspPowerLost(Device);GartPowerLost(Device);}\n'+anchor)
if a.no_firmware_hold:
 body=mutate(body,'    blank=DcnBeginStartVisibility(Device,&touched);\n','    blank=STATUS_SUCCESS;\n')
if a.old_display_gate:
 body=mutate(body,'    return GpuSetPowerRetained(Device,State,Action);\n','    if (!NT_SUCCESS(display)) return display;\n    return GpuSetPowerRetained(Device,State,Action);\n')
if a.old_post_gate:
 body=mutate(body,'DxgkCbAcquirePostDisplayOwnership(Device->Dxgk.DeviceHandle,&post);\n','DxgkCbAcquirePostDisplayOwnership(Device->Dxgk.DeviceHandle,&post);\n    if (!NT_SUCCESS(status)) return status;\n')
if a.no_profile_guard:
 body=mutate(body,'if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {\n        GuardLog("power: state %u unsupported for non-GC10.1.3 profile",(ULONG)State);','if (Device->Profile == NULL && Device->Profile != NULL) {\n        GuardLog("power: state %u unsupported for non-GC10.1.3 profile",(ULONG)State);')
if a.no_down_profile_guard:
 body=mutate(body,'if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {\n        GuardLog("power: adapter down state %u unsupported for non-GC10.1.3 profile",(ULONG)State);','if (Device->Profile == NULL && Device->Profile != NULL) {\n        GuardLog("power: adapter down state %u unsupported for non-GC10.1.3 profile",(ULONG)State);')
if a.no_down_display_guard:
 body=mutate(body,'if (Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) {','if (Device->Started || !Device->Started) {')
if a.no_restore_display_guard:
 body=mutate(body,'if (!Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) {','if (Device->Started && !Device->Started) {')
if a.no_resume_notify_guard:
 body=mutate(body,'if (Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend) && ConnectorIsEnabled(Device)) {','if (ConnectorIsEnabled(Device)) {')
if a.no_thermal_board_guard:
 body=mutate(body,'if (!Device || !Device->Smu.BoardAllowed) return;','if (!Device) return;')
a.out.write_text(Path(__file__).with_name('power_coordinator_test.c').read_text().replace('/* ACTUAL_SOURCE */',body))
