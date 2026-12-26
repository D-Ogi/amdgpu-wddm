# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
from pathlib import Path
import argparse
p=argparse.ArgumentParser();p.add_argument('--source',type=Path,required=True);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
s=a.source.read_text()
def function(sig):
 start=s.index(sig);return s[start:s.index('\n}\n',start)+3]
body='\n'.join(function(sig) for sig in ['static BOOLEAN IhHaltRetained(', 'static BOOLEAN Fini(', 'static void IhMergeEnableWrites(', 'static NTSTATUS IhPowerRetainedLocked(', 'NTSTATUS IhSetPowerRetained('])
header=(Path(__file__).parents[2]/'shim/include/bc250_ih.h').read_text()
writes=next(l for l in header.splitlines() if l.startswith('#define BC250_IH_ENABLE_WRITES'))
test=Path(__file__).with_name('ih_retained_test.c').read_text()
a.out.write_text(test.replace('/* ENABLE_WRITES */',writes).replace('/* ACTUAL_SOURCE */',body))
