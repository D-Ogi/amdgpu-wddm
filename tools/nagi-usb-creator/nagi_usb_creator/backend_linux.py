# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fail-closed Linux USB formatting, mounting, and staging backend.

Writes an MBR (msdos) partition table with a single primary active FAT32 LBA (0x0C)
partition labeled NAGI_WIN11 (capped at 32 GiB - 1 MiB on disks >= 32 GiB), matching
Windows New-NagiUsb.ps1 byte-for-byte.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import os
import re
import shutil
import subprocess
import tempfile
import time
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
    discover_usb_disks_linux,
    validate_target_disk,
    verify_disk_unchanged,
)

CommandRunner = Callable[[List[str]], subprocess.CompletedProcess]


@dataclass
class LinuxFormatResult:
    ok: bool = False
    dry_run: bool = False
    refusal_code: Optional[str] = None
    refusal: Optional[str] = None
    device_path: str = ""
    partition_path: str = ""
    commands: List[List[str]] = field(default_factory=list)


def linux_first_partition_path(device_path: str) -> str:
    """Compute partition 1 node path (/dev/sdX -> /dev/sdX1, /dev/mmcblk0 -> /dev/mmcblk0p1)."""
    if re.search(r"[0-9]$", device_path):
        return f"{device_path}p1"
    return f"{device_path}1"


def build_linux_format_commands(device_path: str, plan: BuildPlan) -> List[List[str]]:
    """Build exact MBR FAT32 LBA (0x0C) partitioning and mkfs.vfat commands for Linux."""
    part1 = linux_first_partition_path(device_path)
    # Match NagiUsb.cs: < 32 GiB uses full disk (100%); >= 32 GiB caps at 32 GiB - 1 MiB (32767MiB, starting at 1MiB -> end 32768MiB).
    part_end = "100%" if plan.use_maximum_size else "32768MiB"
    return [
        ["parted", "-s", device_path, "mklabel", "msdos"],
        ["parted", "-s", "-a", "optimal", device_path, "mkpart", "primary", "fat32", "1MiB", part_end],
        ["parted", "-s", device_path, "set", "1", "boot", "on"],
        ["parted", "-s", device_path, "set", "1", "lba", "on"],
        ["mkfs.vfat", "-F", "32", "-n", USB_VOLUME_LABEL, part1],
    ]


def _default_run(cmd: List[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True)


def _require_cmd(runner: CommandRunner, cmd: List[str]) -> None:
    proc = runner(cmd)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise RuntimeError(f"command failed ({' '.join(cmd)}, exit {proc.returncode}): {detail}")


def device_matches_partition(mount_dev: str, device_path: str) -> bool:
    """Match exact block device or its numbered partitions (/dev/sdb -> /dev/sdb1, NOT /dev/sdba1 or /dev/nvme0n10)."""
    if not mount_dev or not device_path:
        return False
    suffix = r"(?:p\d+)?" if device_path[-1].isdigit() else r"(?:\d+)?"
    return bool(re.match(rf"^{re.escape(device_path)}{suffix}$", mount_dev))


def _unmount_all_partitions(device_path: str, mountpoints: List[str], runner: CommandRunner) -> None:
    # Unmount any known mountpoints deepest-first.
    for mp in sorted(mountpoints, key=len, reverse=True):
        if mp:
            runner(["umount", mp])
    # Also unmount any exact partitions of device_path reported by /proc/mounts.
    if os.path.isfile("/proc/mounts"):
        try:
            with open("/proc/mounts", "r", encoding="utf-8", errors="ignore") as fh:
                for line in fh:
                    cols = line.split()
                    if cols and device_matches_partition(cols[0], device_path):
                        runner(["umount", cols[0]])
        except OSError:
            pass


def execute_linux_usb_build(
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
    is_root_fn: Optional[Callable[[], bool]] = None,
) -> LinuxFormatResult:
    """Execute (or dry-run) Nagi Windows 11 USB creation on Linux."""
    res = LinuxFormatResult(
        dry_run=dry_run,
        device_path=target_disk.device_path,
        partition_path=linux_first_partition_path(target_disk.device_path),
    )
    if not plan.ok:
        res.refusal_code = plan.refusal_code or "plan-invalid"
        res.refusal = plan.refusal or "build plan failed validation"
        return res

    cmds = build_linux_format_commands(target_disk.device_path, plan)
    res.commands = cmds

    if dry_run:
        res.ok = True
        return res

    # Fail-closed checks before touching any block device.
    root_check = is_root_fn if is_root_fn is not None else (lambda: hasattr(os, "geteuid") and os.geteuid() == 0)
    if not root_check():
        res.refusal_code = "root-required"
        res.refusal = (
            f"Root privileges are required to partition and format {target_disk.device_path}. "
            "Re-run with sudo."
        )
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

    for tool in ("parted", "mkfs.vfat", "mount", "umount"):
        if runner is None and not shutil.which(tool):
            res.refusal_code = "tool-missing"
            res.refusal = f"Required Linux tool '{tool}' is not installed."
            return res

    # TOCTOU re-verification right before wiping the block device.
    discover = rediscover_fn if rediscover_fn is not None else discover_usb_disks_linux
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
        progress_cb(10, "format", f"Unmounting and formatting {fresh.device_path} (MBR FAT32 LBA, {USB_VOLUME_LABEL})...")

    _unmount_all_partitions(fresh.device_path, fresh.mountpoints, run_cmd)

    # Partition (first 4 commands), settle kernel partition table, then format partition 1.
    for cmd in cmds[:-1]:
        _require_cmd(run_cmd, cmd)

    if shutil.which("partprobe"):
        run_cmd(["partprobe", fresh.device_path])
    if shutil.which("udevadm"):
        run_cmd(["udevadm", "settle", "--timeout=10"])

    part1 = res.partition_path
    if runner is None:
        for _ in range(20):
            if os.path.exists(part1):
                break
            time.sleep(0.25)
        if not os.path.exists(part1):
            res.refusal_code = "partition-missing"
            res.refusal = f"Partition node {part1} did not appear after partitioning"
            return res

    _require_cmd(run_cmd, cmds[-1])

    # Mount formatted FAT32 partition + ISO (loop-mount or directory) and stage files.
    with tempfile.TemporaryDirectory(prefix="nagi-usb-mnt-") as usb_mnt, tempfile.TemporaryDirectory(
        prefix="nagi-iso-mnt-"
    ) as iso_mnt:
        usb_mounted = False
        iso_mounted = False
        try:
            _require_cmd(run_cmd, ["mount", "-t", "vfat", "-o", "rw,utf8,shortname=mixed,quiet", part1, usb_mnt])
            usb_mounted = True

            if os.path.isdir(iso_path):
                iso_source_dir = iso_path
            else:
                _require_cmd(run_cmd, ["mount", "-o", "loop,ro", iso_path, iso_mnt])
                iso_mounted = True
                iso_source_dir = iso_mnt

            stage_usb_tree(
                usb_root=usb_mnt,
                iso_root_dir=iso_source_dir,
                plan=plan,
                payload=payload,
                winpe_exe_path=winpe_exe_path,
                winpe_launcher_path=winpe_launcher_path,
                driver_package_dir=driver_package_dir,
                progress_cb=progress_cb,
            )
            run_cmd(["sync"])
            res.ok = True
            return res
        finally:
            if iso_mounted:
                run_cmd(["umount", iso_mnt])
            if usb_mounted:
                run_cmd(["sync"])
                run_cmd(["umount", usb_mnt])
