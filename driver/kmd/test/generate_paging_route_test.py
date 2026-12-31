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


class FieldForm(Exception):
 """A declaration of a structure that the field reader does not understand."""


# One declarator: a pointer to a function, or a plain name with array bounds, a bit width, or neither.
HOOK=re.compile(r'\(\s*\*\s*([A-Za-z_]\w*)\s*\)\s*\([^()]*\)\s*$')
PLAIN=re.compile(r'([A-Za-z_]\w*)(?:\s*\[[^\[\]]*\])*(?:\s*:\s*\d+)?\s*$')
# What may stand in front of a declarator: a type for the first one of a declaration, stars alone for the rest.
HEAD=re.compile(r'^[\sA-Za-z_0-9*]*$')
STARS=re.compile(r'^[\s*]*$')
# The lines of the preprocessor that declare no field. Every other directive stops the reader.
BRANCH=re.compile(r'^\s*#\s*(?:if|ifdef|ifndef|else|elif|endif)\b')


def outside(text,separator):
 """text cut at each separator that is outside () and [], so a comma inside array bounds holds together."""
 parts=[''];depth=0
 for ch in text:
  if ch in '([':depth+=1
  elif ch in ')]':depth-=1
  if ch==separator and depth==0:parts.append('')
  else:parts[-1]+=ch
 return parts


def declared_fields(text,first,last,where):
 """The names that one structure declares, read out of the tree or out of a model with the same rule.

 The comments go first, because a name in a comment declares nothing: one scan from the left with the line
 comment ahead of the block comment, so a '/*' inside a '//' comment opens nothing, which is the rule of C. The
 scan does not know a string or a character, where C sees no comment. The opening quote of one always survives the
 scan, so a quote that is left raises FieldForm. The branch lines of the preprocessor go next, because they
 declare nothing either. What is left is cut at each ';' and then at each ',', and each declarator is a pointer to
 a function, an array, a bit field or a plain name, with a type in front of the first one and stars in front of
 the rest. Another form raises FieldForm as well, so it stops the generator."""
 body=between(text,first,last,where)
 body=body[body.index('{')+1:body.rindex('}')]
 body=re.sub(r'//[^\n]*|/\*.*?\*/','',body,flags=re.S)
 if '"' in body or "'" in body:raise FieldForm('%s: a string or a character outside a comment'%where)
 kept=[]
 for line in body.split('\n'):
  if BRANCH.match(line):continue
  if line.lstrip().startswith('#'):raise FieldForm('%s: %s'%(where,line.strip()))
  kept.append(line)
 names=set()
 for declaration in outside('\n'.join(kept),';'):
  if not declaration.strip():continue
  for index,part in enumerate(outside(declaration,',')):
   match=HOOK.search(part) or PLAIN.search(part)
   head=part[:match.start()] if match else ''
   if (match is None or not HEAD.match(head) or
       (re.search(r'[A-Za-z_]',head) is None if index==0 else not STARS.match(head))):
    raise FieldForm('%s: %s'%(where,declaration.strip()))
   names.add(match.group(1))
 return names


def field_difference(model,first,last,production,where):
 """Why the model declares a field that the production structure does not, or None when it declares none."""
 try:
  mine=declared_fields(model,first,last,where)
 except FieldForm as reason:
  return 'a declaration in a form that the field reader does not understand (%s)'%reason
 extra=sorted(mine-production)
 if extra:
  return '%s of %s declares %s, which the production structure does not'%(first,where,', '.join(extra))
 return None


# Negative controls of the rule above: one added field each, in the forms that a harness model can take. The
# rule must refuse every one of them, or the comment beside the model is not true. The first control is the
# field that this suite once modelled and the driver never had. Each one goes in right behind the opening brace,
# so a control whose form needs text in front of the field carries that text itself: the last two do.
FIELD_CONTROLS=[
 ('a field the driver does not declare','unsigned VmidMembers;'),
 ('a name that only a comment of the driver holds','unsigned GfxSubmitIbs;'),
 ('a bit field','unsigned NoSuchBit:1;'),
 ('a pointer to a function','void (*NoSuchHook)(void);'),
 ('an array','ULONG NoSuchArray[4];'),
 ('a nested structure','struct {ULONG NoSuchInner;} NoSuchNest;'),
 ('a line of the preprocessor','\n#define NO_SUCH_MACRO 1\n'),
 ('a field behind a line comment that opens a block comment',
  '\n// open /*\nunsigned NoSuchHidden;\n/* close */\n'),
 ('a field between two strings that hold the two ends of a comment',
  'ULONG VmidClaims[sizeof("/*")];unsigned NoSuchBetween;ULONG VmidReuses[sizeof("*/")];'),
]


def same_fields(model,first,last,production,where):
 """Every field that the model declares must be declared in the production structure as well.

 A structure of the WDK stays a model, because the KMD build checks those against the real headers. A
 structure of ours that the harness cannot compile whole states only what the tree states."""
 problem=field_difference(model,first,last,production,where)
 if problem:raise SystemExit(problem)
 opening=model.index('{',model.index(first))
 for title,added in FIELD_CONTROLS:
  grown=model[:opening+1]+added+model[opening+1:]
  if field_difference(grown,first,last,production,where) is None:
   raise SystemExit('the field rule accepts %s ("%s"): it no longer holds the model to the tree'
                    %(title,' '.join(added.split())))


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

a=ws.index('static NTSTATUS WddmPublishPagingRecordCore(');b=ws.index('static void WddmLogBuildPagingBuffer(',a)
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
                 'BC250_LARGE_PAGE_LAYOUT_HUGE','BC250_TABLE_BUDGET_CAP'],'bc250kmd.h'),
 between(vm,'#define BC250_VIDMM_LEVELS 4u','} BC250_VIDMM;','vidmm.c'),
])
generation='\n'.join([function(header,'static FORCEINLINE LONG64 VidMmBumpPteGen(','bc250kmd.h'),
                      function(header,'static FORCEINLINE LONG64 VidMmReadPteGen(','bc250kmd.h')])
template=(root/'driver/shim/test/paging_packets.c').read_text()
prefix=(here/'paging_route_test_prefix.c').read_text()
same_fields(prefix,'/* GFX_MODEL_BEGIN */','/* GFX_MODEL_END */',
            declared_fields(s,'typedef struct _BC250_GFX {','} BC250_GFX;','gfx.c'),'the harness')
prefix=fill(prefix,'/* VIDMM_STATE */',state)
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
# Opt-in selectors: one switch runs one part of the set alone and the program ends with that part's own
# count. They are a debugging aid, not a gate row. Three of them are named in the write-up of the
# experiment this test came from (experiments/E27-m9-inference/README.md), so the names stay.
selectors={
 '--queued-pte-ordering':('queued PTE ordering',['case_queued_pte_ordering()']),
 '--pte-observations':('PTE observations',['case_pte_observations()']),
 '--virtual-alias-ordering':('virtual alias ordering',
  ['case_virtual_alias_ordering(%u)'%k for k in range(3)]),
 '--graph-shadow-publication':('graph shadow publication',['case_graph_shadow_publication()']),
 '--retained-graph-capture':('retained graph packets',
  ['case_retained_graph_capture(%u)'%k for k in range(4)]+
  ['case_context_capture_admission()','case_monotone_alias_direction()',
   'case_unequal_virtual_alias(0,1)','case_unequal_virtual_alias(1,1)']+
  ['case_unequal_virtual_alias(%u,2)'%k for k in range(5)]),
 '--unequal-virtual-alias':('unequal virtual alias',
  ['case_unequal_virtual_alias(%u,2)'%k for k in range(5)]),
}
template=fill(template,'\tcase_transfer_three_pages();',''.join(
 '\tfor (i=1;i<argc;i++) if (strcmp(argv[i], "%s")==0) { %s printf("%s: %%u checks, %%u failures\\n",'
 'g_checks,g_failures); return g_failures ? 1 : 0; }\n'
 %(switch,''.join(call+';' for call in calls),label)
 for switch,(label,calls) in selectors.items())+'\tcase_transfer_three_pages();')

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
