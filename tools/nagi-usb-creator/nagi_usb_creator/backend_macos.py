# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fail-closed macOS USB formatting, mounting, and staging backend.

Uses `diskutil` to create an MBR partition table with a primary MS-DOS FAT32 partition
labeled NAGI_WIN11 (capped at 32 GiB - 1 MiB on disks >= 32 GiB), mounts the ISO read-only
with `hdiutil`, stages the byte-compatible Nagi USB tree, flushes, and cleanly ejects.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import os
import plistlib
import shutil
import subprocess
import tempfile
from typing import Callable, List, Optional

from .layout import (
    BuildPlan,
    EfiStagePayload,
    ProgressCallback,
    USB_VOLUME_LABEL,
    stage_usb_tree,
)
from .usb_devices import (
    UsbDiskInfo,
    discover_usb_disks_macos,
    validate_target_disk,
    verify_disk_unchanged,
)

CommandRunner = Callable[[List[str]], subprocess.CompletedProcess]


@dataclass
class MacosFormatResult:
    ok: bool = False
    dry_run: bool = False
    refusal_code: Optional[str] = None
    refusal: Optional[str] = None
    device_path: str = ""
    partition_path: str = ""
    mount_point: str = ""
    commands: List[List[str]] = field(default_factory=list)


def macos_first_partition_path(device_path: str) -> str:
    """Compute macOS partition 1 node path (/dev/disk4 -> /dev/disk4s1)."""
    return f"{device_path}s1"


def build_macos_format_commands(device_path: str, plan: BuildPlan) -> List[List[str]]:
    """Build exact macOS diskutil MBR MS-DOS FAT32 commands matching Windows NagiUsb.cs policy."""
    cmds: List[List[str]] = [["diskutil", "unmountDisk", "force", device_path]]
    if plan.use_maximum_size:
        cmds.append(
            [
                "diskutil",
                "partitionDisk",
                device_path,
                "1",
                "MBR",
                "MS-DOS FAT32",
                USB_VOLUME_LABEL,
                "R",
            ]
        )
    else:
        # Cap FAT32 partition at 32 GiB - 1 MiB (32767 MiB) matching NagiUsbConstants.Fat32FormatCapBytes.
        cmds.append(
            [
                "diskutil",
                "partitionDisk",
                device_path,
                "2",
                "MBR",
                "MS-DOS FAT32",
                USB_VOLUME_LABEL,
                "32767M",
                "Free Space",
                "%noformat%",
                "R",
            ]
        )
    return cmds


def _default_run(cmd: List[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True)


def _require_cmd(runner: CommandRunner, cmd: List[str]) -> subprocess.CompletedProcess:
    proc = runner(cmd)
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace") if isinstance(proc.stderr, bytes) else (proc.stderr or "")
        out = proc.stdout.decode("utf-8", errors="replace") if isinstance(proc.stdout, bytes) else (proc.stdout or "")
        raise RuntimeError(f"command failed ({' '.join(cmd)}, exit {proc.returncode}): {(err or out).strip()}")
    return proc


def _query_mount_point(part_path: str, runner: CommandRunner) -> str:
    proc = _require_cmd(runner, ["diskutil", "info", "-plist", part_path])
    raw = proc.stdout if isinstance(proc.stdout, bytes) else (proc.stdout or "").encode("utf-8")
    info = plistlib.loads(raw)
    mp = str(info.get("MountPoint") or "").strip()
    if not mp:
        _require_cmd(runner, ["diskutil", "mount", part_path])
        proc2 = _require_cmd(runner, ["diskutil", "info", "-plist", part_path])
        raw2 = proc2.stdout if isinstance(proc2.stdout, bytes) else (proc2.stdout or "").encode("utf-8")
        info2 = plistlib.loads(raw2)
        mp = str(info2.get("MountPoint") or "").strip()
    if not mp:
        raise RuntimeError(f"Partition {part_path} did not mount after diskutil partitionDisk")
    return mp


def execute_macos_usb_build(
    target_disk: UsbDiskInfo,
    iso_path: str,
    plan: BuildPlan,
    payload: EfiStagePayload,
    winpe_exe_path: str,
    winpe_launcher_path: Optional[str] = None,
    driver_package_dir: Optional[str] = None,
    allow_large_usb: bool = False,
    dry_run: bool = False,
    confirm_wipe_device: Optional[str] = None,
    progress_cb: Optional[ProgressCallback] = None,
    runner: Optional[CommandRunner] = None,
    rediscover_fn: Optional[Callable[[], List[UsbDiskInfo]]] = None,
) -> MacosFormatResult:
    """Execute (or dry-run) Nagi Windows 11 USB creation on macOS."""
    res = MacosFormatResult(
        dry_run=dry_run,
        device_path=target_disk.device_path,
        partition_path=macos_first_partition_path(target_disk.device_path),
    )
    if not plan.ok:
        res.refusal_code = plan.refusal_code or "plan-invalid"
        res.refusal = plan.refusal or "build plan failed validation"
        return res

    cmds = build_macos_format_commands(target_disk.device_path, plan)
    res.commands = cmds

    if dry_run:
        res.ok = True
        return res

    if not confirm_wipe_device or confirm_wipe_device.strip() != target_disk.device_path:
        res.refusal_code = "confirm-required"
        res.refusal = (
            f"Refusing to erase {target_disk.device_path} without explicit confirmation "
            f"(--yes-wipe-device {target_disk.device_path})."
        )
        return res

    if not winpe_exe_path or not os.path.isfile(winpe_exe_path):
        res.refusal_code = "winpe-missing"
        res.refusal = f"WinPE deployer binary not found: {winpe_exe_path}"
        return res

    for tool in ("diskutil", "hdiutil"):
        if runner is None and not shutil.which(tool):
            res.refusal_code = "tool-missing"
            res.refusal = f"Required macOS tool '{tool}' is not available."
            return res

    # TOCTOU re-verification right before wiping the disk.
    discover = rediscover_fn if rediscover_fn is not None else discover_usb_disks_macos
    fresh_list = discover()
    fresh = next((d for d in fresh_list if d.device_path == target_disk.device_path), None)
    unchanged, mismatch = verify_disk_unchanged(target_disk, fresh)
    if not unchanged or fresh is None:
        res.refusal_code = "disk-toctou"
        res.refusal = f"TOCTOU safety refusal before erase: {mismatch or 'disk disappeared'}"
        return res
    recheck = validate_target_disk(fresh, allow_large_usb=allow_large_usb)
    if not recheck.ok:
        res.refusal_code = recheck.refusal_code
        res.refusal = f"Pre-erase validation refusal: {recheck.refusal}"
        return res

    run_cmd = runner if runner is not None else _default_run

    if progress_cb is not None:
        progress_cb(10, "format", f"Erasing and formatting {fresh.device_path} (MBR FAT32, {USB_VOLUME_LABEL})...")

    for cmd in cmds:
        _require_cmd(run_cmd, cmd)

    usb_mount = _query_mount_point(res.partition_path, run_cmd)
    res.mount_point = usb_mount

    with tempfile.TemporaryDirectory(prefix="nagi-iso-mnt-") as iso_mnt:
        iso_attached = False
        try:
            if os.path.isdir(iso_path):
                iso_source_dir = iso_path
            else:
                _require_cmd(run_cmd, ["hdiutil", "attach", "-readonly", "-nobrowse", "-mountpoint", iso_mnt, iso_path])
                iso_attached = True
                iso_source_dir = iso_mnt

            stage_usb_tree(
                usb_root=usb_mount,
                iso_root_dir=iso_source_dir,
                plan=plan,
                payload=payload,
                winpe_exe_path=winpe_exe_path,
                winpe_launcher_path=winpe_launcher_path,
                driver_package_dir=driver_package_dir,
                progress_cb=progress_cb,
            )
            run_cmd(["sync"])
            _require_cmd(run_cmd, ["diskutil", "eject", fresh.device_path])
            res.ok = True
            return res
        finally:
            if iso_attached:
                run_cmd(["hdiutil", "detach", iso_mnt, "-force"])
