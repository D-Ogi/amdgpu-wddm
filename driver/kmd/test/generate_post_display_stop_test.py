# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extract real WddmStop, board unbind, StopDevice and post-display handover."""
from pathlib import Path
import argparse
p=argparse.ArgumentParser();p.add_argument('--source',type=Path,default=Path(__file__).resolve().parents[1]);p.add_argument('--out',type=Path,required=True)
# BD-090 negative control: the release of 8869edf5, which never gave a link that was off a target again.
p.add_argument('--skip-handoff',action='store_true')
p.add_argument('--no-render-only-stop-skip',action='store_true')
a=p.parse_args()
def function(s,sig):
    start=s.index(sig);return s[start:s.index('\n}\n',start)+3]
def block(s,marker):
    """The whole conditional block that starts at marker, up to and including its #endif.

    WddmStop calls WddmStopReleaseObject, which the Phoenix branch defines as a function and the other branch
    as a macro over the capture release. Both branches come out together, so the host build takes the branch
    of its own flavour instead of a restated one."""
    if s.count(marker)!=1:raise SystemExit('the source no longer has exactly one %r'%marker[:60])
    start=s.index(marker);return s[start:s.index('#endif\n',start)+7]
parts=[]
for file,sigs in [('wddm.c',['static const BC250_WDDM_RING* WddmRingRead(',
                             'static BOOLEAN WddmRingPendingLocked(',
                             'static void WddmRingTimerCancelLocked(',
                             '#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)\n'
                             'static BOOLEAN WddmIsVcnNodeEnabled(',
                             'void WddmStop(']),
                  ('display.c',['static BOOLEAN IsPostFormatSupported(',
                                'BOOLEAN DisplayRecordFirmwarePost(',
                                'NTSTATUS DisplayMapFramebuffer(',
                                'void DisplayLifecycleStartReset(',
                                'static NTSTATUS SystemDisplayRestorePost(', 'NTSTATUS Bc250SystemDisplayEnable(']),
                  ('board_provider.c',['void BoardProviderUnbind(']),
                  ('pnp.c',['static void IommuAdapterStop(', 'NTSTATUS Bc250StopDevice(', 'NTSTATUS Bc250StopDeviceAndReleasePostDisplayOwnership('])]:
    s=(a.source/file).read_text();parts.extend((block if sig.startswith('#if') else function)(s,sig) for sig in sigs)
if a.skip_handoff:
    needle='(void)ConnectorLinkHandoff(device,&handoff);'
    if sum(x.count(needle) for x in parts)!=1:raise SystemExit('Handoff mutation anchor changed')
    parts=[x.replace(needle,'RtlZeroMemory(&handoff,sizeof(handoff));') for x in parts]
if a.no_render_only_stop_skip:
    needle='if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) {'
    if sum(x.count(needle) for x in parts)!=1:raise SystemExit('Render-only stop skip anchor changed')
    parts=[x.replace(needle,'if (device->Started && !device->Started) {') for x in parts]
f=Path(__file__).with_name('post_display_stop_test.c').read_text();a.out.write_text(f.replace('/* ACTUAL_SOURCE */','\n'.join(parts)))
print('Extracted actual WddmStop, board unbind and both PnP stop callbacks'+('; handoff skipped' if a.skip_handoff else '')+('; render-only stop skip removed' if a.no_render_only_stop_skip else ''))
