# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import sys
r=Path(sys.argv[1]);e=Path(__file__).resolve().parent
s=(r/'driver/kmd/wddm.c').read_text()
def extract(marker):
 a=s.index(marker);b=s.index('{',a);depth=1;i=b+1
 while depth:
  if s[i]=='{':depth+=1
  elif s[i]=='}':depth-=1
  i+=1
 return s[a:i]
code=(e/'paging-queue-test-prefix.c').read_text()
job_end='C_ASSERT(sizeof(BC250_PAGING_JOB)<=PAGING_PRIVATE_JOB_BYTES);'
a=s.index('typedef struct _BC250_PAGING_JOB');b=s.index(job_end,a)+len(job_end)
code=code.replace('/* ACTUAL_JOB_TYPE */',s[a:b]+'\n')
# Fence ledger (later revisions): extracted when the source has it.
if 'static void WddmRecordFenceLedgerLocked(' in s:
 code=code.replace('/* FENCE_LEDGER_FIELD */','BC250_WDDM_FENCE_LEDGER FenceLedger[2];')
 code+=extract('static void WddmRecordFenceLedgerLocked(')+'\n'
# C48 (later revisions): node 1's ring-gap edges run inside the drain. Extracted when the source has them, so
# the harness compiles the actual drain either way, and the instrument is exercised by every drain case here.
if 'static void WddmRingGapEdgeLocked(' in s:
 code=code.replace('/* RING_GAP_FIELD */',
                   'BC250_RING_GAP RingGap[BC250_WDDM_NODE_COUNT_MAX];\n'
                   ' volatile long long RingGapLastVsyncQpc;\n'
                   ' LARGE_INTEGER RingGapFrequency;')
 # One substitution, and it is the harness's own: the driver reads the counter frequency once at WddmStart and
 # passes NULL here, so in a harness that never runs WddmStart every gap would measure 0 us and the arithmetic
 # would go unexercised. The stand-in clock reports its frequency through that argument, so hand it the field.
 edge=extract('static void WddmRingGapEdgeLocked(')
 # Not an assert: python -O and PYTHONOPTIMIZE strip one, and this generator's silence is what BD-085 cost.
 if edge.count('KeQueryPerformanceCounter(NULL)')!=1:
  raise SystemExit('generate-paging-queue-test: the deadline edge no longer reads the counter exactly once')
 code+=edge.replace('KeQueryPerformanceCounter(NULL)','KeQueryPerformanceCounter(&Wddm->RingGapFrequency)')+'\n'
# KMD172: the quota requeue is called by the drain and armed on the actual timer.
code+=extract('static void WddmRequeuePagingDrain(')+'\n'
code+=extract('static void WddmGpuFencePagingCore(')+'\n'
code+=extract('void WddmGpuFencePaging(')+'\n'
# Exact stop-drain block; mocks do not claim hardware retirement.
a=s.index('    while (wddm->PagingHead) {',s.index('void WddmStop('))
b=s.index('    VidMmStop(Device);',a)
code+='static void TestStopDrain(BC250_WDDM* wddm) {\n'+s[a:b]+'}\n'
a=s.index('// Accept driver-built work')
# KMD172 split the watchdog DPC into its body and a wrapper that records the site.
if 'static void WddmPagingSubmitDpcCheck(' in s:
 code+=extract('static void WddmPagingSubmitDpcCheck(')+'\n'
code+=extract('static void WddmPagingSubmitDpcRoutine(')+'\n'
code+=extract('static void WddmPagingDrainDpcRoutine(')+'\n'
part=s[a:]
a=part.index('static BOOLEAN WddmSubmitPagingHardwareRoot(');b=part.index('// The report side,')
code+=part[a:b]
code+=(e/'paging-queue-test-suffix.c').read_text()
mutations={
 # Retirement order: completion published before the OS slot is released.
 '--late-slot-release':('            RtlZeroMemory(retired,sizeof(*retired));\n            retired=NULL;\n            WddmRecordCompletionLocked(wddm,fence,BC250_WDDM_NODE_COPY);',
                        '            WddmRecordCompletionLocked(wddm,fence,BC250_WDDM_NODE_COPY);\n            RtlZeroMemory(retired,sizeof(*retired));\n            retired=NULL;'),
 # KMD171 behaviour: no quota, a drain retires for as long as retirements keep coming.
 '--drop-quota':('next=PagingDrainNext(&retiredCount,completed,PAGING_DRAIN_QUOTA);',
                 'next=completed?PagingDrainContinue:PagingDrainReturn;'),
 # A quota without the requeue: the yield leaves the head with nothing to pick it up.
 '--drop-requeue':('            WddmRequeuePagingDrain(wddm);\n','            (void)WddmRequeuePagingDrain;\n'),
 # BD-114 7.1: node 1 prices its deadline and its timer from the flat 500 ms of every build before 0.7.216.27
 # again, instead of the budget the start latched from TdrDelay.
 '--flat-paging-budget':('wddm->PagingDeadline=KeQueryInterruptTime()+10000ull*wddm->SubmitBudgetMs;\n'
                         '                    wddm->PagingDiagnosticTaken=FALSE;\n'
                         '                    due.QuadPart=-10000ll*(LONGLONG)wddm->SubmitBudgetMs;',
                         'wddm->PagingDeadline=KeQueryInterruptTime()+10000ull*BC250_WDDM_SUBMIT_TIMEOUT_MS;\n'
                         '                    wddm->PagingDiagnosticTaken=FALSE;\n'
                         '                    due.QuadPart=-10000ll*(LONGLONG)BC250_WDDM_SUBMIT_TIMEOUT_MS;'),
}
for m in sys.argv[3:]:
 old,new=mutations[m]
 if code.count(old)!=1:
  raise SystemExit('generate-paging-queue-test: the anchor of mutation %s moved (%d hits)' % (m,code.count(old)))
 code=code.replace(old,new)
Path(sys.argv[2]).write_text(code)
