# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Stage and verify pinned MIT Linux v7.3 AMD Phoenix block files from ref/linux-src.

Reads driver/phoenix/vendor_manifest.json, verifies every file against torvalds/linux v7.3
(c03c1a14507dfaf8b856c2608f9ac216021fc222) for exact SHA-256 and MIT / GPL-2.0 OR MIT license,
forbids any include/linux/* or excluded file, writes the staged tree, and applies explicit
patches from driver/phoenix/patches/ with verification.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path, PurePosixPath

FORBIDDEN_BASENAMES = {
    "amdgpu_vkms.c",
    "amdgpu_vkms.h",
    "amdgpu_atpx_handler.c",
    "dmub_abm_cacp.c",
    "dmub_abm_cacp.h",
    "dmub_dcn401.c",
    "dcn_4_1_0_sh_mask.h",
    "mod_power.h",
}

PHOENIX_BLOCK_SOURCES = [
    "drivers/gpu/drm/amd/amdgpu/gfxhub_v3_0.c",
    "drivers/gpu/drm/amd/amdgpu/mmhub_v3_0_1.c",
    "drivers/gpu/drm/amd/amdgpu/hdp_v5_2.c",
    "drivers/gpu/drm/amd/amdgpu/nbio_v7_7.c",
    "drivers/gpu/drm/amd/amdgpu/gmc_v11_0.c",
    "drivers/gpu/drm/amd/amdgpu/ih_v6_0.c",
    "drivers/gpu/drm/amd/amdgpu/psp_v13_0_4.c",
    "drivers/gpu/drm/amd/amdgpu/imu_v11_0.c",
    "drivers/gpu/drm/amd/amdgpu/sdma_v6_0.c",
    "drivers/gpu/drm/amd/amdgpu/gfx_v11_0.c",
    "drivers/gpu/drm/amd/amdgpu/mes_v11_0.c",
    "drivers/gpu/drm/amd/amdgpu/soc21.c",
    "drivers/gpu/drm/amd/amdgpu/athub_v3_0.c",
    "drivers/gpu/drm/amd/amdgpu/lsdma_v6_0.c",
    "drivers/gpu/drm/amd/amdgpu/smuio_v13_0_6.c",
    "drivers/gpu/drm/amd/amdgpu/vcn_v4_0.c",
    "drivers/gpu/drm/amd/amdgpu/amdgpu_vcn.c",
    "drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0_4_ppt.c",
    "drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0.c",
    "drivers/gpu/drm/amd/pm/swsmu/smu_cmn.c",
]

PHOENIX_DISPLAY_SOURCES = [
    "drivers/gpu/drm/amd/display/dmub/src/dmub_dcn31.c",
    "drivers/gpu/drm/amd/display/dmub/src/dmub_dcn314.c",
    "drivers/gpu/drm/amd/display/dmub/src/dmub_reg.c",
    "drivers/gpu/drm/amd/display/dmub/src/dmub_srv.c",
    "drivers/gpu/drm/amd/display/dmub/src/dmub_srv_stat.c",
    "drivers/gpu/drm/amd/display/dc/dml/dcn314/display_mode_vba_314.c",
    "drivers/gpu/drm/amd/display/dc/dml/dcn314/display_rq_dlg_calc_314.c",
    "drivers/gpu/drm/amd/display/dc/dml/display_mode_vba.c",
    "drivers/gpu/drm/amd/display/dc/dml/display_rq_dlg_helpers.c",
    "drivers/gpu/drm/amd/display/dc/dml/calcs/dcn_calc_math.c",
]


def normalize_rel_path(path: str) -> str:
    if "\\" in path or path.startswith("/"):
        raise RuntimeError(f"Non-normalized manifest path: {path!r}")
    parts = PurePosixPath(path).parts
    if not parts or any(p in ("", ".", "..") for p in parts):
        raise RuntimeError(f"Invalid manifest path: {path!r}")
    return "/".join(parts)


def check_license(path: str, blob: bytes) -> str:
    norm = normalize_rel_path(path)
    if norm.startswith("include/linux/") or norm.startswith("include/uapi/linux/"):
        raise RuntimeError(f"FORBIDDEN Linux kernel header: {norm}")
    if PurePosixPath(norm).name in FORBIDDEN_BASENAMES:
        raise RuntimeError(f"FORBIDDEN file by ADR 0022: {norm}")
    head = blob[:2500].decode("latin1")
    if "SPDX-License-Identifier: MIT" in head:
        return "MIT"
    if "GPL-2.0 OR MIT" in head or "GPL-2.0-only OR MIT" in head or "MIT OR GPL-2.0" in head:
        return "GPL-2.0 OR MIT"
    if "Permission is hereby granted, free of charge" in head or "Permission to use, copy, modify" in head:
        return "MIT"
    raise RuntimeError(f"Non-MIT or missing license notice: {norm}")


def apply_unified_patch(staged_root: Path, patch_path: Path, allowed_paths: set[str] | None = None) -> None:
    """Apply a simple single-file unified diff patch cleanly without external patch.exe."""
    text = patch_path.read_text(encoding="utf-8")
    lines = text.splitlines(keepends=True)
    target_rel = None
    hunks: list[tuple[int, int, list[str]]] = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("+++ "):
            raw = line[4:].strip().split("\t")[0]
            if raw.startswith("b/"):
                raw = raw[2:]
            target_rel = normalize_rel_path(raw)
            i += 1
        elif line.startswith("@@ "):
            m = re.match(r"@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", line)
            if not m:
                raise RuntimeError(f"Invalid hunk header in {patch_path}: {line}")
            old_start = int(m.group(1))
            old_cnt = int(m.group(2)) if m.group(2) is not None else 1
            i += 1
            hunk_lines: list[str] = []
            while i < len(lines) and not lines[i].startswith(("@@ ", "--- ", "+++ ", "diff ")):
                hunk_lines.append(lines[i])
                i += 1
            hunks.append((old_start, old_cnt, hunk_lines))
        else:
            i += 1

    if not target_rel or not hunks:
        raise RuntimeError(f"Patch has no target or hunks: {patch_path}")
    if allowed_paths is not None and target_rel not in allowed_paths:
        raise RuntimeError(f"Patch target {target_rel!r} is not in vendor_manifest.json: {patch_path}")
    target = staged_root / target_rel
    if not target.is_file():
        raise RuntimeError(f"Patch target missing in staged tree: {target}")

    src_lines = target.read_bytes().decode("latin1").splitlines(keepends=True)
    out_lines: list[str] = []
    cursor = 0  # 0-based index into src_lines
    for old_start, old_cnt, hunk_lines in hunks:
        idx = old_start - 1
        if idx < cursor:
            raise RuntimeError(f"Overlapping hunks in {patch_path}")
        out_lines.extend(src_lines[cursor:idx])
        cursor = idx
        for hl in hunk_lines:
            if not hl:
                continue
            tag = hl[0]
            body = hl[1:]
            if tag == " ":
                if cursor >= len(src_lines) or src_lines[cursor] != body:
                    raise RuntimeError(
                        f"Patch context mismatch in {patch_path} at line {cursor + 1}: "
                        f"expected {body!r}, got {src_lines[cursor] if cursor < len(src_lines) else None!r}"
                    )
                out_lines.append(src_lines[cursor])
                cursor += 1
            elif tag == "-":
                if cursor >= len(src_lines) or src_lines[cursor] != body:
                    raise RuntimeError(
                        f"Patch delete mismatch in {patch_path} at line {cursor + 1}: "
                        f"expected {body!r}, got {src_lines[cursor] if cursor < len(src_lines) else None!r}"
                    )
                cursor += 1
            elif tag == "+":
                out_lines.append(body)
            elif tag == "\\":
                pass
            else:
                raise RuntimeError(f"Unexpected hunk line tag {tag!r} in {patch_path}")
    out_lines.extend(src_lines[cursor:])
    target.write_bytes("".join(out_lines).encode("latin1"))


def resolve_linux_repo(arg_repo: str | None) -> Path:
    if arg_repo:
        p = Path(arg_repo)
        if p.is_dir():
            return p
    env_root = os.environ.get("BC250_ROOT")
    if env_root:
        p = Path(env_root) / "ref" / "linux-src"
        if p.is_dir():
            return p
    raise RuntimeError("Cannot find ref/linux-src (set --linux-repo or BC250_ROOT)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", default=str(Path(__file__).resolve().parent.parent / "vendor_manifest.json"))
    ap.add_argument("--linux-repo", default=None)
    ap.add_argument("--out", default=None, help="Output directory for staged tree")
    ap.add_argument("--check", action="store_true", help="Verify manifest, hashes, licenses, and compat directory")
    args = ap.parse_args()

    phx_dir = Path(__file__).resolve().parent.parent
    manifest_path = Path(args.manifest)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    commit = manifest["upstream_commit"]
    files = manifest["files"]
    if not files:
        raise RuntimeError("Manifest contains 0 files (fail-closed)")

    # Verify all 18 required Phoenix block sources and 10 required DCN 3.1.4 display sources are present.
    manifest_paths = {normalize_rel_path(f["path"]) for f in files}
    missing_blocks = [b for b in PHOENIX_BLOCK_SOURCES + PHOENIX_DISPLAY_SOURCES if b not in manifest_paths]
    if missing_blocks:
        raise RuntimeError(f"Missing Phoenix blocks/display sources in manifest: {missing_blocks}")

    # Purge any stale / unmanifested files already present in out_dir so old files never linger.
    out_dir = Path(args.out) if args.out else None
    if out_dir is not None and out_dir.is_dir():
        for existing in list(out_dir.rglob("*")):
            if existing.is_file():
                rel_ex = existing.relative_to(out_dir).as_posix()
                if rel_ex not in manifest_paths:
                    existing.unlink()
        for existing_dir in sorted((p for p in out_dir.rglob("*") if p.is_dir()), reverse=True):
            try:
                existing_dir.rmdir()
            except OSError:
                pass

    # Verify compat/fwd/ has zero Linux-copied headers (every forwarder must be <= 128 B).
    compat_fwd = phx_dir / "compat" / "fwd"
    if compat_fwd.is_dir():
        for p in compat_fwd.rglob("*.h"):
            if p.stat().st_size > 128:
                raise RuntimeError(f"Non-stub header under compat/fwd: {p} ({p.stat().st_size} B)")

    linux_repo = resolve_linux_repo(args.linux_repo)

    patches_dir = phx_dir / "patches"
    patch_files = sorted(patches_dir.glob("*.patch")) if patches_dir.is_dir() else []
    patched_targets: set[str] = set()
    for pf in patch_files:
        for ln in pf.read_text(encoding="utf-8").splitlines():
            if ln.startswith("+++ "):
                rel_t = ln[4:].strip().split("\t")[0]
                if rel_t.startswith("b/"):
                    rel_t = rel_t[2:]
                rel_t = normalize_rel_path(rel_t)
                if rel_t not in manifest_paths:
                    raise RuntimeError(f"Patch target {rel_t!r} not in vendor_manifest.json: {pf}")
                patched_targets.add(rel_t)

    checked = 0
    for entry in files:
        rel = entry["path"]
        expected_sha = entry["sha256"]
        dst = (out_dir / rel) if out_dir is not None else None
        # Fast path: if unpatched file already exists in out_dir with exact SHA-256, verify without git spawn
        if dst is not None and dst.is_file() and rel not in patched_targets:
            blob = dst.read_bytes()
            if hashlib.sha256(blob).hexdigest() == expected_sha:
                lic = check_license(rel, blob)
                if lic == entry["license"]:
                    checked += 1
                    continue
        blob = subprocess.check_output(
            ["git", "-C", str(linux_repo), "show", f"{commit}:{rel}"],
            timeout=15,
        )
        got_sha = hashlib.sha256(blob).hexdigest()
        if got_sha != expected_sha:
            raise RuntimeError(f"SHA-256 mismatch for {rel}: expected {expected_sha}, got {got_sha}")
        lic = check_license(rel, blob)
        if lic != entry["license"]:
            raise RuntimeError(f"License mismatch for {rel}: expected {entry['license']}, got {lic}")
        if dst is not None:
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(blob)
        checked += 1

    if out_dir is not None:
        for pf in patch_files:
            apply_unified_patch(out_dir, pf, manifest_paths)
            print(f"APPLIED PATCH: {pf.name}")
    elif args.check and patch_files:
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for pf in patch_files:
                # Extract target file from linux_repo and verify patch applies cleanly
                for ln in pf.read_text(encoding="utf-8").splitlines():
                    if ln.startswith("+++ "):
                        rel = ln[4:].strip().split("\t")[0]
                        if rel.startswith("b/"):
                            rel = rel[2:]
                        rel = normalize_rel_path(rel)
                        if rel not in manifest_paths:
                            raise RuntimeError(f"Patch target {rel!r} not in vendor_manifest.json: {pf}")
                        dst = td_path / rel
                        if not dst.is_file():
                            blob = subprocess.check_output(["git", "-C", str(linux_repo), "show", f"{commit}:{rel}"], timeout=15)
                            dst.parent.mkdir(parents=True, exist_ok=True)
                            dst.write_bytes(blob)
                        break
                apply_unified_patch(td_path, pf, manifest_paths)
                print(f"VERIFIED PATCH: {pf.name}")

    print(f"STAGE OK: {checked} files verified from {manifest['upstream_repo']} {manifest['upstream_tag']} ({commit[:12]}), 0 GPL-only, 0 include/linux, {len(patch_files)} patch(es)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
