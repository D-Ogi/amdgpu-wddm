/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The real ModesetCommit body runs below. A scaler transaction here is an
// observed failure, not an emulation of successful hardware programming.
typedef long LONG;
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE (-8L)
#define STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED (-9L)
static unsigned commitTransactions,commitPrograms;
static ULONG DisplaySourceWidth(const BC250_DEVICE* d){return d->Modeset.SourceWidth?(ULONG)d->Modeset.SourceWidth:d->Post.Width;}
static ULONG DisplaySourceHeight(const BC250_DEVICE* d){return d->Modeset.SourceHeight?(ULONG)d->Modeset.SourceHeight:d->Post.Height;}
static void ExAcquireFastMutex(int* lock){++*lock;}
static void ExReleaseFastMutex(int* lock){--*lock;}
static LONG InterlockedExchange(volatile LONG* value,LONG next){LONG old=*value;*value=next;return old;}
static LONG InterlockedIncrement(volatile LONG* value){return ++*value;}
#ifndef BC250_SCANOUT_SOURCE_UNBOUND
#define BC250_SCANOUT_SOURCE_UNBOUND 0u
#endif
#include "../display_lifecycle.h"
static BOOLEAN WddmPrimaryExclusiveBeginClaim(BC250_DEVICE* d,ULONG sourceId,ULONG kind,BC250_WRITER_CLAIM* claim,BOOLEAN* untouched)
{(void)d;(void)kind;if(untouched)*untouched=FALSE;if(claim){claim->SourceId=sourceId;claim->Generation=0u;claim->Epoch=1ul;}commitTransactions++;return TRUE;}
static NTSTATUS WddmPrimaryExclusiveEndClaim(BC250_DEVICE* d,const BC250_WRITER_CLAIM* claim,BOOLEAN invalid)
{(void)d;(void)claim;(void)invalid;return STATUS_SUCCESS;}
static long ProgramLocked(BC250_DEVICE* d,const BC250_SCALER_PLAN* p,BOOLEAN grow,const BC250_WRITER_CLAIM* claim,BOOLEAN* invalid)
{(void)d;(void)p;(void)grow;(void)claim;*invalid=FALSE;commitPrograms++;return STATUS_NOT_SUPPORTED;}
