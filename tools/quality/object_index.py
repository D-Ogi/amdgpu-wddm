# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compile/run the KMD object index (driver/kmd/object_index.h) against its host test."""
import argparse, pathlib, subprocess
p=argparse.ArgumentParser();p.add_argument('--out',required=True);a=p.parse_args()
out=pathlib.Path(a.out).resolve();out.mkdir(parents=True,exist_ok=True)
source=pathlib.Path(__file__).resolve().parents[2]/'driver/kmd/test/object_index_test.c'
exe=out/'object_index_test.exe'
cmd=['cl','/nologo','/TC','/W4','/WX','/Od',str(source),'/Fe'+str(exe),'/Fo'+str(out/'test.obj')]
r=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT);(out/'build.log').write_bytes(r.stdout)
print(r.stdout.decode(errors='replace'));r.check_returncode()
r=subprocess.run([str(exe)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT);(out/'run.log').write_bytes(r.stdout)
print(r.stdout.decode(errors='replace'));r.check_returncode()
