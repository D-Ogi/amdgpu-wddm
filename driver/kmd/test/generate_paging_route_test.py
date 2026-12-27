# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extract the paging route of the KMD for one host test: the builders of gfx.c, the page-table walk,
publication and commit of vidmm.c, the aperture capture of gart.c and the DDI of wddm.c.

The production types come from the tree as well. Only the WDK's own structures stay models in the prefix:
the KMD build checks those against the real headers. A copy of a type of ours is what let this test rot.
"""
from pathlib import Path
import re
import sys


def defines(text,names,where):
 """The exact #define lines of the tree. A name that is not defined once is an error, not a pass."""
 lines=[]
 for name in names:
  found=re.findall(r'^#define '+re.escape(name)+r'\b.*$',text,flags=re.M)
  if len(found)!=1:raise SystemExit('%s must be defined once in %s'%(name,where))
  lines.append(found[0])
 return '\n'.join(lines)


def between(text,first,last,where):
 """One text of the tree, both anchors included. Each anchor must be in it exactly one time."""
 if text.count(first)!=1 or text.count(last)!=1:
  raise SystemExit('the text from "%s" to "%s" must be in %s once'%(first[:48],last[:48],where))
 start=text.index(first)
 return text[start:text.index(last,start)+len(last)]


def function(text,signature,where):
 """One function of the tree, from its signature to the closing brace in column 1."""
 if text.count(signature)!=1:raise SystemExit('%s must be in %s once'%(signature,where))
 start=text.index(signature)
 return text[start:text.index('\n}',text.index('{',start))+2]


def fill(text,marker,content):
 if text.count(marker)!=1:raise SystemExit('the harness must hold %s once'%marker)
 return text.replace(marker,content)


root=Path(sys.argv[1]);out=Path(sys.argv[2]);here=Path(__file__).resolve().parent
s=(root/'driver/kmd/gfx.c').read_text()
a=s.index('BOOLEAN GfxPagingMdlAddress(')
b=s.index('// Shared lifetime lock excludes the first RUN',a)
actual=s[a:b]
a=s.index('NTSTATUS GfxPagingBuildUpdate(')
b=s.index('// DISPATCH_LEVEL. Validate all private records',a)
actual+=s[a:b]
vm=(root/'driver/kmd/vidmm.c').read_text()
a=vm.index('BOOLEAN VidMmRootPhysical(');b=vm.index('// PASSIVE_LEVEL page-table walk',a)
root_function=vm[a:b]
a=vm.index('BOOLEAN VidMmEncodePageTable(');b=vm.index('// A root page table address',a)
encoder=vm[a:b]
a=vm.index('static void VidMmCountEncoding(');b=vm.index('// PASSIVE_LEVEL. Immediate CPU_VIRTUAL',a)
encoder=vm[a:b]+encoder
a=vm.index('static NTSTATUS VidMmUpdatePageTableLocked(');b=vm.index('void VidMmSetRootPageTable(',a)
actual=root_function+encoder+vm[a:b]+actual
actual+=function(vm,'static NTSTATUS VidMmLargePageContext(','vidmm.c')
a=vm.index('NTSTATUS VidMmStartLayout(');b=vm.index('// Count only completely validated encodings.',a)
actual+=vm[a:b]
a=vm.index('static BOOLEAN VidMmTranslateViewLocked(');b=vm.index('// Same walk as VidMmTranslate',a)
actual+=vm[a:b].replace('VidMmTranslate','VidMmTranslateRetained')
a=vm.index('static BOOLEAN VidMmProbeIbLocked(');b=vm.index('void VidMmSummary(',a)
actual+=vm[a:b]
actual+=function(vm,'BOOLEAN VidMmPagingRootTracked(','vidmm.c')
vram=(root/'driver/kmd/vram.c').read_text()
# The firmware framebuffer range the memory layout carves around, from the file that owns it.
actual+=function(vram,'BOOLEAN VramFramebufferOffset(','vram.c')
actual+=function(vram,'BOOLEAN VramFramebufferExtent(','vram.c')
gs=(root/'driver/kmd/gart.c').read_text()
a=gs.index('NTSTATUS GartCaptureAperture(');b=gs.index('// ---- start and stop',a)
actual+=gs[a:b]
ws=(root/'driver/kmd/wddm.c').read_text()
xfer=between(ws,'typedef enum _BC250_WDDM_XFER {','} BC250_WDDM_XFER;','wddm.c')
a=ws.index('static BOOLEAN WddmMemoryLayout(',ws.index('// The one part of VRAM'))
b=ws.index('// Two passes, as documented:',a)
actual+=ws[a:b]
a=ws.index('static BC250_WDDM_OBJECT* WddmNewObjectPrepared(');b=ws.index('static BC250_WDDM_OBJECT* WddmObject(',a)
actual+=ws[a:b]

a=ws.index('static NTSTATUS WddmReserveCaptures(');b=ws.index('static void WddmReleaseCaptures(',a)
actual+=ws[a:b]

a=ws.index('static NTSTATUS WddmPublishPagingRecordCore(');b=ws.index('static DXGKDDI_BUILDPAGINGBUFFER',a)
actual+=ws[a:b]

for marker in ['static NTSTATUS WddmQuerySegment4(', 'static NTSTATUS WddmPageTableLevelDesc(']:
 a=ws.index(marker);b=ws.index('{',a);depth=1;i=b+1
 while depth:
  if ws[i]=='{':depth+=1
  if ws[i]=='}':depth-=1
  i+=1
 actual+=ws[a:i]+'\n'
header=(root/'driver/kmd/bc250kmd.h').read_text()
# The state of vidmm.c as one text: its constants, the C_ASSERTs that tie them to bc250_pte.h, and BC250_VIDMM,
# with the page sizes of bc250kmd.h those checks name. Nothing of it is restated in the harness.
state='\n'.join([
 defines(header,['BC250_VIDMM_HUGE_PAGE_BYTES','BC250_VIDMM_GIANT_PAGE_BYTES','BC250_VIDMM_PAGE_64K_BYTES',
                 'BC250_VIDMM_PAGE_64K_SLOTS','BC250_LARGE_PAGE_LAYOUT_NONE','BC250_LARGE_PAGE_LAYOUT_GIANT',
                 'BC250_LARGE_PAGE_LAYOUT_HUGE'],'bc250kmd.h'),
 between(vm,'#define BC250_VIDMM_LEVELS 4u','} BC250_VIDMM;','vidmm.c'),
])
generation='\n'.join([function(header,'static FORCEINLINE LONG64 VidMmBumpPteGen(','bc250kmd.h'),
                      function(header,'static FORCEINLINE LONG64 VidMmReadPteGen(','bc250kmd.h')])
template=(root/'driver/shim/test/paging_packets.c').read_text()
prefix=fill((here/'paging_route_test_prefix.c').read_text(),'/* VIDMM_STATE */',state)
prefix=fill(prefix,'/* PTE_GENERATION */',generation)
prefix=fill(prefix,'/* WDDM_XFER_KINDS */',xfer)
suffix=(here/'paging_route_test_suffix.c').read_text()
a=template.index('int main(int argc, char **argv)')
template=template[:a]+prefix+actual+suffix+template[a:]
# The route cases, in the order main() calls them. One name a line, so that a case can be added or
# removed without rewriting a long string, and so that --trace-cases can wrap each call.
cases=['case_kmd_routes()','case_kmd_flush()','case_kmd_updates()','case_cpu_updates()',
       'case_pte_observations()','case_retained_mapping()','case_queued_pte_ordering()',
       'case_copy_range_builder()','case_copy_publication()','case_copy_real_walk()',
       'case_separate_table_extent()','case_wddm_memory_layout()','case_wddm_segment_queries()',
       'case_probe_physical_copy()','case_mdl_address()','case_physical_stream()',
       'case_physical_fill_ddi()','case_native_paging_packets()','case_native_paging_real_mapping()',
       'case_virtual_fill_publication()','case_virtual_fill_real_walk()','case_prepare_transfer()',
       'case_copy_slice_identity()','case_transfer_publication()','case_virtual_transfer_real_walk()',
       'case_aperture_partition()','case_aperture_ddi()','case_aperture_state_lifetime()',
       'case_aperture_transfer()','case_indirect_multipass_bytes()',
       'case_permutation_packets(0)','case_permutation_packets(1)','case_permutation_packets(2)',
       'case_permutation_multipass(0)','case_permutation_multipass(1)',
       'case_virtual_alias_ordering(0)','case_virtual_alias_ordering(1)','case_virtual_alias_ordering(2)',
       'case_graph_shadow_publication()','case_retained_graph_capture(0)','case_retained_graph_capture(1)',
       'case_retained_graph_capture(2)','case_retained_graph_capture(3)','case_context_capture_admission()',
       'case_monotone_alias_direction()','case_unequal_virtual_alias(0,1)','case_unequal_virtual_alias(1,1)',
       'case_unequal_virtual_alias(0,2)','case_unequal_virtual_alias(1,2)','case_unequal_virtual_alias(2,2)',
       'case_unequal_virtual_alias(3,2)','case_unequal_virtual_alias(4,2)',
       'case_fill_page_rows()','case_native_rows()','case_update_rows()',
       'case_copy_range_rows()','case_flush_rows()','case_physical_rows()',
       'case_virtual_graph_rows()','case_page_graph_rows()','case_aperture_rows()','case_capture_rows()','case_endpoint_rows()']
# Each case runs under a fault handler. A pool overrun faults on the guard page behind the block, and
# the run must name the case and keep its own verdict instead of ending with a bare exception code.
def guarded(call):
 return '\t__try { %s;RoutePoolIntact(); } __except(RouteFault("%s",GetExceptionCode())) { }\n'%(call,call)


if '--trace-cases' in sys.argv:
 # Name each case on stderr before it runs, to place a crash inside the route.
 body=''.join('\tfprintf(stderr,"[%s]\\n");%s'%(c,guarded(c)) for c in cases)
else:
 body=''.join(guarded(c) for c in cases)
if template.count('\tcase_mapped_copy();\n')!=1:raise SystemExit('main() must call case_mapped_copy once')
template=template.replace('\tcase_mapped_copy();\n','\tcase_mapped_copy();\n'+body)
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--queued-pte-ordering")==0) { case_queued_pte_ordering(); printf("queued PTE ordering: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--pte-observations")==0) { case_pte_observations(); printf("PTE observations: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--virtual-alias-ordering")==0) { case_virtual_alias_ordering(0);case_virtual_alias_ordering(1);case_virtual_alias_ordering(2); printf("virtual alias ordering: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--graph-shadow-publication")==0) { case_graph_shadow_publication(); printf("graph shadow publication: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--retained-graph-capture")==0) { case_retained_graph_capture(0);case_retained_graph_capture(1);case_retained_graph_capture(2);case_retained_graph_capture(3);case_context_capture_admission();case_monotone_alias_direction();case_unequal_virtual_alias(0,1);case_unequal_virtual_alias(1,1);case_unequal_virtual_alias(0,2);case_unequal_virtual_alias(1,2);case_unequal_virtual_alias(2,2);case_unequal_virtual_alias(3,2);case_unequal_virtual_alias(4,2); printf("retained graph packets: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')
template=template.replace('\tcase_transfer_three_pages();', '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "--unequal-virtual-alias")==0) { case_unequal_virtual_alias(0,2);case_unequal_virtual_alias(1,2);case_unequal_virtual_alias(2,2);case_unequal_virtual_alias(3,2);case_unequal_virtual_alias(4,2); printf("unequal virtual alias: %u checks, %u failures\\n",g_checks,g_failures); return g_failures ? 1 : 0; }\n\tcase_transfer_three_pages();')

# The negative controls. Each switch breaks one rule that the cases state, in the extracted text only and
# never in the tree, and the run must then fail. An anchor that is not in the route is an error of its own:
# a control that changes nothing would report a pass and prove nothing. Every occurrence is rewritten, so a
# rule that the driver checks in more than one place is broken in all of them.
controls={
 # A leaf without write permission satisfies a write request.
 '--omit-native-write-permission':[
  ('(RequireWrite && !fields.writeable)','(RequireWrite && 0)')],
 # Hand out the context reservation whatever is attached to it, so two live captures share one span.
 '--single-capture-reservation':[
  ('storage=PagingCaptureStorage(Owner,(ULONGLONG)needed);',
   'storage=(ULONGLONG)needed<=Owner->StorageBytes?Owner->Storage:NULL;')],
 # Publish a record without the logical effect it describes.
 '--omit-logical-commit':[
  ('status=VidMmCommitPagingUpdate(Device,&Build->UpdatePageTable,Start,Next-Start);',
   'status=STATUS_SUCCESS;'),
  ('status=VidMmCommitPagingCopy(Device,CopySource,CopyDestination,CopyCount);',
   '(void)CopySource;(void)CopyDestination;status=STATUS_SUCCESS;'),
  ('status=VidMmCommitPagingFill(Device,FillPhysical,FillBytes,FillPattern);',
   '(void)FillPhysical;(void)FillPattern;status=STATUS_SUCCESS;'),
  ('status=VidMmCommitPagingTransfer(Device,Transfer);','status=STATUS_SUCCESS;'),
  ('status=VidMmCommitPagingGraph(Device,Graph);','status=STATUS_SUCCESS;')],
 # Map or unmap aperture pages without recording the logical access they give or take away.
 '--omit-aperture-commit':[
  ('status=VidMmCommitPagingAperture(Device,Build,Start,Next);','status=STATUS_SUCCESS;')],
 # Read every page of a source MDL at the first page's offset.
 '--repeat-mdl-source-page':[
  ('return PagingResolvePhysical(stream,stream->Source,Address,Bytes,Mc);',
   'return PagingResolvePhysical(stream,stream->Source,stream->Source->Mdl ? (Address & 4095) : Address,'
   'Bytes,Mc);')],
 # Restore a cycle from the original page instead of the staging copy of it.
 '--break-cycle-restore':[
  ('PAGING_U64 from=moves[i].source==PAGING_PERMUTATION_SCRATCH ? gfx->PagingCopyStaging.mc :',
   'PAGING_U64 from=moves[i].source==PAGING_PERMUTATION_SCRATCH ? sources[0]|PAGING_SYSTEM_ADDRESS :'),
  ('if(ids[side]==PAGING_PERMUTATION_SCRATCH)mc[side]=gfx->PagingCopyStaging.mc;',
   'if(ids[side]==PAGING_PERMUTATION_SCRATCH)mc[side]=side?gfx->PagingCopyStaging.mc:'
   '(Capture->SystemPages[0]?(Capture->Pages[0]|PAGING_SYSTEM_ADDRESS):'
   'Capture->Pages[0]-Capture->VramPhysical+Capture->VramMcBase);')],
 # Plan the captured graph again on every DMA buffer, not once per byte band.
 '--force-graph-replan':[('if(Capture->PlannedBand!=Band) {','if(1) {')],
 # Traverse an unequal alias forwards, whichever direction the capture asked for.
 '--force-forward-alias':[('c->Backward=(unsigned)backward;','c->Backward=0;')],
}
for switch,edits in controls.items():
 if switch not in sys.argv:continue
 for old,new in edits:
  if template.count(old)<1:
   raise SystemExit('%s: the route does not hold "%s"'%(switch,old[:64]))
  template=template.replace(old,new)
out.write_text(template)
