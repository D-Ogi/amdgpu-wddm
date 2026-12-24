# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import sys
root=Path(sys.argv[1]);out=Path(sys.argv[2]);here=Path(__file__).resolve().parent
def function(file,marker):
 s=(root/file).read_text();a=s.index(marker);b=s.index('{',a);depth=1;i=b+1
 while depth:
  if s[i]=='{':depth+=1
  elif s[i]=='}':depth-=1
  i+=1
 return s[a:i]+'\n'
code=('#define HAS_MAPPING_RETIREMENT 1\n' if 'static BOOLEAN HaltForMappingRetirement(' in (root/'driver/kmd/gfx.c').read_text() else '')+(here/'stop-chain-test-prefix.c').read_text()
# Historical negative control predates the helper extraction.
gfx_source=(root/'driver/kmd/gfx.c').read_text()
if 'bc250_sdma_reset_for_reload(Adev)' in gfx_source:code+='#define HAS_SDMA_RELOAD 1\n'
for marker in ('static BOOLEAN HaltEngines(', 'static BOOLEAN HaltForMappingRetirement(', 'static void ReleaseStoppedStorage('):
 if marker in gfx_source:code+=function('driver/kmd/gfx.c',marker)
if 'static BOOLEAN HaltEngines(' in gfx_source:code+='#define HAS_HALT_PHASE 1\n'
for file,marker in [('driver/kmd/gfx.c','static BOOLEAN Fini('),('driver/kmd/gfx.c','void GfxPrepareStop('),('driver/kmd/gfx.c','void GfxStop('),('driver/kmd/psp.c','void PspStop('),('driver/kmd/gart.c','void GartPrepareStop('),('driver/kmd/gart.c','void GartStop(')]:
 if marker in (root/file).read_text():code+=function(file,marker)
if 'void GfxPrepareStop(' in gfx_source:code+='#define HAS_PHASED_STOP 1\n'
code+=(here/'stop-chain-test-suffix.c').read_text()
if '--restore-full-snapshot' in sys.argv:code=code.replace('gart->Enabled && !Device->FullWddm','gart->Enabled')
out.write_text(code)
