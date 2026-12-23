# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Assemble only. No network or lab mutation. Requires committed runner sources."""
import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--rollback', type=Path, required=True)
    parser.add_argument('--helper', type=Path, required=True)
    parser.add_argument('--selector', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--same-package-control', action='store_true')
    modes.add_argument('--deploy-candidate', action='store_true')
    args = parser.parse_args()
    dirty = subprocess.check_output(['git', '-C', str(REPO), 'status', '--porcelain', '--', str(HERE), str(HERE.parent / 'kmd168-transition')], text=True)
    if dirty.strip():
        raise SystemExit('Commit runner changes before staging')
    revision = subprocess.check_output(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], text=True).strip()
    pins = json.loads((HERE / 'package-hashes.json').read_text())
    if args.same_package_control:
        pins['candidate170'] = dict(pins['rollback169'])
    packages = {'candidate170': args.rollback if args.same_package_control else args.candidate, 'rollback169': args.rollback}
    for label, source in packages.items():
        for name, expected in pins[label].items():
            if digest(source / name) != expected:
                raise SystemExit(f'Package mismatch: {label}/{name}')
    if args.out.exists():
        raise SystemExit('Use a fresh stage directory')
    args.out.mkdir(parents=True)
    for label, source in packages.items():
        destination = args.out / label
        destination.mkdir()
        for name in pins[label]:
            shutil.copyfile(source / name, destination / name)
    for source in (HERE, HERE.parent / 'kmd168-transition'):
        destination = args.out / source.name
        destination.mkdir()
        for item in source.glob('*.ps1'):
            shutil.copyfile(item, destination / item.name)
    (args.out / 'package-hashes.json').write_text(json.dumps(pins, indent=2) + '\n')
    (args.out / 'transition-policy.json').write_text(json.dumps({'schema': 1, 'mode': 'same169' if args.same_package_control else ('deploy170' if args.deploy_candidate else 'candidate170')}) + '\n')
    shutil.copyfile(args.helper, args.out / 'bounded-child.exe')
    shutil.copyfile(args.selector, args.out / 'select-driver.exe')
    files = {f.relative_to(args.out).as_posix(): digest(f) for f in sorted(args.out.rglob('*')) if f.is_file()}
    manifest = {'schema': 1, 'runner_revision': revision, 'files': files}
    path = args.out / 'stage-manifest.json'
    path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({'manifest_sha256': digest(path), 'file_count': len(files), 'runner_revision': revision}))

if __name__ == '__main__':
    main()
