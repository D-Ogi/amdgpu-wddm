# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import argparse
p=argparse.ArgumentParser();p.add_argument('--source',type=Path,required=True);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
s=a.source.read_text()
def function(sig):
 start=s.index(sig);return s[start:s.index('\n}\n',start)+3]
def between(first,last):
 start=s.index(first);return s[start:s.index(last)]
body='\n'.join([
 between('typedef struct _BC250_WDDM_OTG_EPOCH {','static ULONG WddmInitialSourceCount('),
 *(function(sig) for sig in ['static void WddmOtgInvalidateAll(', 'static ULONG WddmActiveSources(', 'static BOOLEAN WddmPrimaryRetireOwed(', 'static BOOLEAN WddmHasOwedFlip(', 'static BOOLEAN WddmAnyOwedFlip(', 'static void WddmRingTimerCancelLocked(', 'static ULONG WddmPowerBusyLocked(', 'static BOOLEAN WddmClearStoppedRoutesLocked(', 'static void WddmClearStoppedRoutes(', 'static void WddmRetainedPauseTail(', 'NTSTATUS WddmSuspendRetained(', 'void WddmPauseForPowerLoss(', 'NTSTATUS WddmResumeRetained('])])
a.out.write_text(Path(__file__).with_name('retained_power_test.c').read_text().replace('/* ACTUAL_SOURCE */',body))
