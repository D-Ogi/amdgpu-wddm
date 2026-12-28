# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import sys
root=Path(sys.argv[1]);out=Path(sys.argv[2])
def function(source,marker):
    a=source.index(marker);b=source.index('{',a);depth=1;i=b+1
    while depth:
        if source[i]=='{':depth+=1
        elif source[i]=='}':depth-=1
        i+=1
    return source[a:i]+'\n'
psp=(root/'driver/kmd/psp.c').read_text()
code=function(psp,'static NTSTATUS ReadFirmwareMetadata(')+function(psp,'NTSTATUS PspReadFirmware(')
a=psp.index('            psp->Loaded = (result == 0 && Data->CommandsDone')
b=psp.index('            break;',a)
code+='static void CompleteLoad(BC250_PSP* psp, int result, unsigned done, unsigned total, struct bc250_umd_firmware firmware) {\n struct counters {unsigned CommandsDone;} counters={done};\n struct counters* Data=&counters;\n psp->CommandCount=total;\n'+psp[a:b]+'}\n'
# BD-197: the PLANE_FORMATS rule the branch asks, dcn.c's own, renamed so the fixture can count its questions.
dcn=(root/'driver/kmd/dcn.c').read_text()
open_rule=function(dcn,'BOOLEAN DcnPlaneFormatsOpen(')
assert open_rule.startswith('BOOLEAN DcnPlaneFormatsOpen(')
code+='static '+open_rule.replace('DcnPlaneFormatsOpen(','DcnPlaneFormatsOpenActual(',1)
wddm=(root/'driver/kmd/wddm.c').read_text()
# BD-223 Part S: the trailer now emits WddmMpoFlags in release too; extract the actual helper from wddm.c.
mpo_a=wddm.index('#define BC250_WDDM_SCALED_PLANE_CHECK ')
mpo_b=wddm.index('static ULONG WddmScaledPlaneStart(',mpo_a)
code+=wddm[mpo_a:mpo_b]+'\n'
code+=function(wddm,'static int WddmDesktopOnGpu(')
# The scan-out caps trailer of the branch is its own function in wddm.c; the branch only calls it.
code+=function(wddm,'static void WddmWriteScanoutCapsTrailer(')
a=wddm.index('    case DXGKQAITYPE_UMDRIVERPRIVATE:');b=wddm.index('    default:',a)
code+='static NTSTATUS QueryCaps(BC250_DEVICE* device, QUERY* QueryAdapterInfo) {\n NTSTATUS status=STATUS_INVALID_PARAMETER;\n switch(DXGKQAITYPE_UMDRIVERPRIVATE) {\n'+wddm[a:b]+' }\n return status;\n}\n'
if '--omit-runtime-firmware' in sys.argv[3:]:
    line='            RtlCopyMemory(reply+UMD_CAPS_FIRMWARE_OFFSET,&firmware,sizeof(firmware));'
    assert line in code
    code=code.replace(line,'            (void)firmware; /* negative control: stale historical replies */')
out.write_text(code)
