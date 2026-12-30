# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extract the actual DCN observation helpers and hardware GetScanLine DDI."""
from pathlib import Path
import argparse
p=argparse.ArgumentParser()
p.add_argument('--dcn',type=Path,default=Path(__file__).resolve().parents[1]/'dcn.c')
p.add_argument('--wddm',type=Path,default=Path(__file__).resolve().parents[1]/'wddm.c')
p.add_argument('--header',type=Path,default=Path(__file__).resolve().parents[1]/'bc250kmd.h')
p.add_argument('--out',type=Path,required=True)
a=p.parse_args()
def function(s, signature):
    start=s.index(signature)
    return s[start:s.index('\n}\n',start)+3]
dcn=a.dcn.read_text();wddm=a.wddm.read_text();header=a.header.read_text()
body='\n'.join(function(dcn,x) for x in (
    'int DcnPlaneBlanked(', 'int DcnPlaneBlankedForOtg(',
    'static NTSTATUS DcnReadScanoutPhysical(', 'NTSTATUS DcnReadScanoutAddress(',
    'NTSTATUS DcnReadScanoutAddressForOtg(', 'BOOLEAN DcnFlipPending(', 'BOOLEAN DcnFlipPendingForOtg(',
    'NTSTATUS DcnReadScanLineForOtg(', 'NTSTATUS DcnReadScanLine('))
# The scan line of a second OTG comes from the mode of the scan-out source that drives it, so the record lookup
# and the mode reader of wddm.c come out with the DDI, over the committed source height of bc250kmd.h.
body+='\n'+function(header,'static __inline ULONG DisplaySourceHeight(')
body+='\n'+'\n'.join(function(wddm,x) for x in (
    'static BC250_SOURCE_SCANOUT* WddmSource(', 'static ULONG WddmSourceModeHeight(',
    'static NTSTATUS Bc250WddmGetScanLine('))
fixture=Path(__file__).with_name('dcn_observation_test.c').read_text()
assert fixture.count('/* ACTUAL_SOURCE */')==1
a.out.write_text(fixture.replace('/* ACTUAL_SOURCE */',body))
print('Extracted DCN observation helpers and hardware GetScanLine DDI')
