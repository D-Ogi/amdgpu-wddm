# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extract the actual flip path of wddm.c into the vidpn_flip_test.c fixture (BD-170 r7, docs/design/vidpn-flip.md
section 7.2): the report routine and WddmReport, the completion snapshot, the VSync switch's history, the hardware
vsync's report, the summary's record copy, the DMA-flip refusal, the whole flip state machine block (the flip DDI, its
transaction, the writers' sections, E5 and its DPC, the destroy restore), DestroyAllocation and ControlInterrupt.
Each anchor must occur exactly once, so that a renamed or duplicated function stops the extraction instead of testing
something else. The output has LF line ends, which run_vidpn_flip.ps1's mutations rely on."""
from pathlib import Path
import argparse
p=argparse.ArgumentParser()
p.add_argument('--source',type=Path,default=Path(__file__).resolve().parents[1]/'wddm.c')
p.add_argument('--out',type=Path,required=True)
a=p.parse_args(); s=a.source.read_text()
def once(text):
    count=s.count(text)
    if count!=1: raise SystemExit(f'anchor occurs {count} times in {a.source}, not once: {text!r}')
    return s.index(text)
def function(signature):
    start=once(signature)
    return s[start:s.index('\n}\n',start)+3]
def between(first,last):
    start=once(first)
    return s[start:once(last)]
dcn_source=a.source.with_name('dcn.c').read_text()
def function_from(src,path,signature):
    count=src.count(signature)
    if count!=1: raise SystemExit(f'anchor occurs {count} times in {path}, not once: {signature!r}')
    start=src.index(signature)
    return src[start:src.index('\n}\n',start)+3]
body='\n'.join([
    function_from(dcn_source,a.source.with_name('dcn.c'),'BOOLEAN DcnFlipIsAddressOnly('),
    between('typedef struct _BC250_WDDM_NOTIFY {','// The pairing counters'),
    # Shared CHECK bit and start policy, plus lab selector helpers and the planes clamp.
    between('// BD-223: the shared plane-0 path is compiled in both flavours.',
            'typedef struct _BC250_WDDM {'),
    *(function(x) for x in (
        'static BOOLEAN WddmReadCompletedPrimary(',
        'static void WddmVSyncControlNote(',
        'static void WddmVSyncDpcTick(',
        'static BOOLEAN WddmOwedUnshown(',
        'static void WddmDcnVsyncOtg(',
        'static void WddmDcnRetireStoppedRoutes(',
        'void WddmDcnVsync(',
        'static void WddmUnbindAllOtgs(',
        'static void WddmBindInitialOtg(',
        'static ULONG WddmImmediateRecordCopy(',
        'static NTSTATUS WddmPresentDmaFlip(')),
    between('typedef struct _BC250_WDDM_OTG_EPOCH {','static ULONG WddmInitialSourceCount('),
    function('static void WddmOtgInvalidateAll('),
    between('// ---- BD-170 r6: the flip state machine','// ---- interrupts'),
    *(function(x) for x in (
        'static void WddmDestroyWaitScanoutTransition(',
        'static NTSTATUS Bc250WddmDestroyAllocation(',
        'static NTSTATUS WddmControlInterruptCommon(',
        'static NTSTATUS Bc250WddmControlInterrupt(',
        'static NTSTATUS Bc250WddmControlInterrupt2(')),
    between('#if defined(AMDGPU_WDDM_LAB_FLAVOUR)\n// ---- BD-223 (lab flavour): plane 0 of the multiplane-overlay DDIs',
            '// ---- the table')])
fixture=Path(__file__).with_name('vidpn_flip_test.c').read_text()
otg_inc='#include "otg_vsync.h"    /* per-source and per-OTG VSync state, as the driver has it */'
if fixture.count(otg_inc)!=1: raise SystemExit('the fixture has no single otg_vsync.h include')
otg_header=a.source.with_name('otg_vsync.h').read_text()
if fixture.count('/* ACTUAL_SOURCE */')!=1: raise SystemExit('the fixture has no single /* ACTUAL_SOURCE */ marker')
a.out.write_text(fixture.replace(otg_inc,otg_header).replace('/* ACTUAL_SOURCE */',body),newline='\n')
print('Extracted the flip path from',a.source)
