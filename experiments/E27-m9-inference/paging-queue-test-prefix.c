/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdarg.h>
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define TRUE 1
#define FALSE 0
#define BC250_WDDM_NODE_COPY 1
#define BC250_WDDM_NODE_COUNT_MAX 2
#define BC250_WDDM_SUBMIT_TIMEOUT_MS 500
#define BC250_WDDM_TAG 1
#include "paging_private.h"
#include "paging_drain.h"
#include "progress.h"
/* C48: the ring-gap accounting is plain integer arithmetic over a counter, so the harness can include it
 * as the driver does. A tree whose wddm.c has no gap edges yet simply never calls into it. */
#include "ring_gap.h"
#define C_ASSERT(e) typedef char assert_job_fits[(e)?1:-1]
#define RtlZeroMemory(p,n) memset(p,0,n)
typedef unsigned char UCHAR;
#define POOL_FLAG_NON_PAGED 1
#define NT_SUCCESS(s) ((s)>=0)
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define RtlCopyMemory memcpy
typedef unsigned long ULONG;
/* BD-085: UINT is unsigned int, as the SDK declares it (wtypes.h:142), not a second name for ULONG. Both are
 * 32 bits here, so nothing the harness computes changes; but a UINT* and an unsigned int* are different types,
 * and a harness that includes a driver header taking unsigned* (hang_recovery.h) fails /W4 /WX on the mismatch. */
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef size_t SIZE_T;
typedef unsigned char BOOLEAN;
typedef int KIRQL;
typedef long NTSTATUS,LONG;
typedef long long LONGLONG;
typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef void KDPC;
typedef void* PVOID;
/* ACTUAL_JOB_TYPE */
typedef struct {
 BC250_PAGING_JOB *PagingHead,*PagingTail;
 LONG PagingDiagnosticTaken;
 /* Queue-only recovery input; the preemption harness substitutes the real state type. */
 struct {BOOLEAN ResetActive;} Recovery[2];
 ULONGLONG PagingDeadline,PagingHwEpoch;
 /* FENCE_LEDGER_FIELD */
 int Stopping,WatchdogFaulted[2],PagingHwPending,PagingDeferredValid,PreemptionPending[2];
 ULONG PagingHwSeq;
 /* BD-114 7.1: the watchdog budget node 1 shares with node 0. The driver prices it from TdrDelay once, at
  * WddmStart (submit_watchdog.h, Bc250SubmitBudgetMs); this harness never runs WddmStart, so each fixture sets
  * it with budget_ms() below - deliberately not to BC250_WDDM_SUBMIT_TIMEOUT_MS, so that a deadline or a timer
  * priced from the old flat constant again is caught by a CHECK and not by a passing test. */
 ULONG SubmitBudgetMs;
 UINT PagingHwFence;
 /* Timer and DPC stand-ins count arms; PagingDrainDpc keeps the drain timer's last due time. */
 int Lock,PagingSubmitTimer,PagingSubmitDpc,PagingDrainTimer,PagingDrainDpc;
 /* RING_GAP_FIELD */
 LONG PagingQueueBorrowed,PagingHwSubmitted,PagingHwCompleted,PagingHwRefused,PagingHwTimeouts;
} BC250_WDDM;
typedef struct { void* Wddm; } BC250_DEVICE;
static int checks,failures,allocated,lockHeld,submitted,completionCount,reports,failureCount,allocationCalls,immediateFence;
static ULONG nextSeq,activeSeq,arrived;
static ULONGLONG now;
static unsigned char submittedBytes[256];
static UINT fences[256];
static void check(int yes,const char*n){checks++;if(!yes){failures++;printf("FAIL %s\n",n);}}
static void KeAcquireSpinLock(int*l,KIRQL*i){(void)l;*i=0;check(!lockHeld,"nonrecursive lock");lockHeld=1;}
static void KeReleaseSpinLock(int*l,KIRQL i){(void)l;(void)i;lockHeld=0;}
static ULONGLONG KeQueryInterruptTime(void){return now;}
static int KeCancelTimer(int*t){(void)t;return 0;}
static int KeSetTimer(int*t,LARGE_INTEGER d,int*p)
{check(lockHeld,"timers armed under Lock");(*t)++;*p=(int)d.QuadPart;return 0;}
static LONG InterlockedIncrement(LONG*p){return ++*p;}
/* C48: the ring-gap edges of node 1 run inside the drain, under Lock. The stand-in counter is the same 100 ns
 * clock KeQueryInterruptTime uses, and it reports its frequency through the optional argument - which the
 * generator makes the extracted edge pass, because the driver reads that frequency once at a WddmStart this
 * harness never runs. With the substitution a gap the harness drives is as long as the time it let pass; without
 * it every gap would measure 0 us. What this harness proves is that both edges run under Lock on every drain
 * path; the arithmetic itself is driven by test/ring_gap_test.c against the bucket edges. */
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER*f)
{LARGE_INTEGER q;q.QuadPart=(long long)now;if(f)f->QuadPart=10000000ll;return q;}
static long long InterlockedCompareExchange64(volatile long long*p,long long x,long long c)
{long long v=*p;if(v==c)*p=x;return v;}
static void GuardLog(const char*f,...){(void)f;}
/* KMD180 paging journal: the drain stamps each hardware submit's sequence; memory only, nothing to check here. */
static void PagingJournalStampSeq(const void* adapter,ULONG fence,ULONG seq){(void)adapter;(void)fence;(void)seq;}
/* KMD172 progress recorders: sites must balance; the drain's own summary is kept for the quota checks. */
static int progressOpen,quotaExits;
static ULONG drainExit,drainRetired;
static void ProgressEnter(BC250_PROGRESS_SITE_ID s){(void)s;progressOpen++;}
static void ProgressExit(BC250_PROGRESS_SITE_ID s,LONG v){(void)s;(void)v;progressOpen--;}
static void ProgressDrainDone(ULONG it,ULONG ret,ULONG ex)
{(void)it;drainRetired=ret;drainExit=ex;if(ex==PagingDrainExitQuota)quotaExits++;}
static BC250_PAGING_JOB* completionSlots[256];
static int RecordWord(void* unused,const PAGING_PRIVATE_SPAN* span)
{
 (void)unused;submittedBytes[submitted++]=(unsigned char)(span->Kind==PAGING_PRIVATE_NATIVE ? 77u : span->Words[0]);return 1;
}
static BOOLEAN GfxPagingFenceArrived(BC250_DEVICE*d,ULONG s)
{(void)d;if(arrived!=s)return FALSE;activeSeq=0;return TRUE;}
static NTSTATUS GfxSubmitPaging(BC250_DEVICE*d,const void*p,ULONG b,ULONGLONG start,ULONG count,BOOLEAN va,ULONG*seq)
{
 (void)d;(void)b;(void)start;(void)count;(void)va;
 check(!activeSeq,"never dispatch onto occupied ring");
 if(activeSeq)return -1;
 check(PagingPrivateVisitMixed(p,b,start,count,va,RecordWord,NULL),"real parser dispatch");
 activeSeq=++nextSeq;*seq=activeSeq;if(immediateFence)arrived=activeSeq;return 0;
}
static void WddmRecordCompletionLocked(BC250_WDDM*w,UINT fence,UINT node)
{
 unsigned i;unsigned char* slot=(unsigned char*)completionSlots[fence];
 (void)w;(void)node;check(lockHeld,"completion published under lock");
 if(slot) {
  for(i=0;i<PAGING_PRIVATE_JOB_BYTES;i++)check(slot[i]==0,"slot released before completion");
  /* OS may reuse/rewrite its storage as soon as completion is published. */
  memset(slot,0xa5,PAGING_PRIVATE_JOB_BYTES);completionSlots[fence]=NULL;
 }
 fences[completionCount++]=fence;
}
/* The second caller. A report runs with Lock released, between two passes of the drain that retired;
 * another processor's drain (the IH DPC, the watchdog, a submit) can run exactly there. While helperBudget lasts,
 * the actual drain runs once more as that caller: it finds the hardware idle and publishes the head, and the GPU
 * finishes the packet at once, so the first caller's next pass has one more retirement. */
void WddmGpuFencePaging(BC250_DEVICE* Device);
static BC250_DEVICE* helperDevice;
static int helperBudget,inHelper,helperRuns,stopAtReport;
static void WddmQueueReport(BC250_WDDM*w)
{
 check(!lockHeld,"report outside lock");reports++;
 if(stopAtReport && reports==stopAtReport)w->Stopping=1;   /* WddmStop sets it under Lock, from another CPU */
 if(helperBudget>0 && !inHelper && helperDevice) {
  helperBudget--;helperRuns++;inHelper=1;
  WddmGpuFencePaging(helperDevice);
  inHelper=0;
  if(activeSeq)arrived=activeSeq;
 }
}
static void WddmFailSubmission(BC250_DEVICE*d,UINT fence,UINT node)
{(void)d;(void)fence;(void)node;failureCount++;}
static void GfxPagingSubmitFail(BC250_DEVICE*d){(void)d;failureCount++;}
