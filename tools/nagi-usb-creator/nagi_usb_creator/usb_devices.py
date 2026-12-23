# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Safe removable USB device discovery and disk safety policy (Linux & macOS).

Matches NagiUsbDiskPolicy and NagiUsbHost.FilterRemovableUsbDrives from tools/win/nagi-usb/.
Fail-closed: never accepts internal NVMe/SATA/SAS/Apple internal disks, virtual/APFS disks,
root/boot/system/OS disks, read-only/offline disks, or non-removable media.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
import plistlib
import shutil
import subprocess
import sys
from typing import Callable, Dict, List, Optional, Sequence, Tuple

MIB = 1024 * 1024
GIB = 1024 * MIB
MIN_LIST_BYTES = 8 * GIB
MIN_DISK_BYTES = 12 * GIB
MAX_FAT32_PARTITION_BYTES = 32 * GIB
FAT32_FORMAT_CAP_BYTES = (32 * GIB) - MIB
DEFAULT_MAX_USB_BYTES = 128 * GIB

_SYSTEM_MOUNT_PREFIXES = (
    "/",
    "/boot",
    "/boot/efi",
    "/home",
    "/usr",
    "/var",
    "/etc",
    "/nix",
    "/System",
    "/System/Volumes/Data",
    "/System/Volumes/Preboot",
    "/System/Volumes/VM",
    "[SWAP]",
)


@dataclass
class UsbDiskInfo:
    device_path: str
    name: str = ""
    vendor: str = ""
    model: str = ""
    serial: str = ""
    unique_id: str = ""
    size_bytes: int = 0
    bus_type: str = ""
    removable: bool = False
    is_system: bool = False
    is_boot: bool = False
    is_os_disk: bool = False
    read_only: bool = False
    offline: bool = False
    mountpoints: List[str] = field(default_factory=list)
    platform: str = ""

    @property
    def friendly_name(self) -> str:
        parts = [p.strip() for p in (self.vendor, self.model) if p and p.strip()]
        if parts:
            # Avoid duplicating vendor when model already begins with vendor.
            if len(parts) == 2 and parts[1].lower().startswith(parts[0].lower()):
                return parts[1]
            return " ".join(parts)
        return self.name or self.device_path

    def format_label(self) -> str:
        gb = self.size_bytes / float(GIB) if self.size_bytes > 0 else 0.0
        size_txt = f"{round(gb):.0f} GiB" if gb >= 100.0 else f"{gb:.1f} GiB"
        tags = []
        if self.size_bytes > 0:
            tags.append(size_txt)
        if self.bus_type:
            tags.append(self.bus_type.upper())
        tag_str = f" ({', '.join(tags)})" if tags else ""
        return f"{self.device_path} - {self.friendly_name}{tag_str}"


@dataclass
class DiskValidation:
    ok: bool = False
    refusal_code: Optional[str] = None
    refusal: Optional[str] = None
    fat32_partition_bytes: int = 0
    use_maximum_size: bool = False
    format_partition_bytes: int = 0


def compute_fat32_partition_bytes(disk_size_bytes: int) -> int:
    return disk_size_bytes if disk_size_bytes <= MAX_FAT32_PARTITION_BYTES else MAX_FAT32_PARTITION_BYTES


def use_maximum_partition_size(disk_size_bytes: int) -> bool:
    return disk_size_bytes < MAX_FAT32_PARTITION_BYTES


def compute_format_partition_bytes(disk_size_bytes: int) -> int:
    if use_maximum_partition_size(disk_size_bytes):
        return 0
    return FAT32_FORMAT_CAP_BYTES


def validate_target_disk(disk: Optional[UsbDiskInfo], allow_large_usb: bool = False) -> DiskValidation:
    """Validate a candidate USB target disk against NagiUsbDiskPolicy rules."""
    res = DiskValidation()
    if disk is None or not disk.device_path:
        res.refusal_code = "disk-missing"
        res.refusal = "no target disk selected"
        return res
    if disk.is_system or disk.is_boot or disk.is_os_disk:
        res.refusal_code = "disk-system"
        res.refusal = f"refusing system, boot, or running OS disk ({disk.device_path})"
        return res
    if disk.bus_type.upper() != "USB":
        res.refusal_code = "disk-not-usb"
        res.refusal = f"target disk bus must be USB (found '{disk.bus_type or 'unknown'}')"
        return res
    if not disk.removable:
        res.refusal_code = "disk-not-removable"
        res.refusal = f"target disk {disk.device_path} is not marked removable"
        return res
    if disk.offline:
        res.refusal_code = "disk-offline"
        res.refusal = "target USB disk is offline"
        return res
    if disk.read_only:
        res.refusal_code = "disk-readonly"
        res.refusal = "target USB disk is read-only"
        return res
    if disk.size_bytes < MIN_DISK_BYTES:
        res.refusal_code = "disk-too-small"
        res.refusal = "target USB disk is smaller than 12 GiB"
        return res
    if disk.size_bytes > DEFAULT_MAX_USB_BYTES and not allow_large_usb:
        res.refusal_code = "disk-too-large"
        res.refusal = "target USB disk exceeds 128 GiB safety limit (pass --allow-large-usb to override)"
        return res

    res.ok = True
    res.fat32_partition_bytes = compute_fat32_partition_bytes(disk.size_bytes)
    res.use_maximum_size = use_maximum_partition_size(disk.size_bytes)
    res.format_partition_bytes = compute_format_partition_bytes(disk.size_bytes)
    return res


def verify_disk_unchanged(expected: Optional[UsbDiskInfo], current: Optional[UsbDiskInfo]) -> Tuple[bool, Optional[str]]:
    """TOCTOU identity guard: re-verify target USB disk immediately before wipe."""
    if expected is None or current is None:
        return False, "disk identity snapshot is missing"
    if expected.device_path != current.device_path:
        return False, f"device path changed from '{expected.device_path}' to '{current.device_path}'"
    if expected.bus_type.lower() != current.bus_type.lower():
        return False, f"disk bus changed from '{expected.bus_type}' to '{current.bus_type}'"
    if expected.size_bytes != current.size_bytes:
        return False, f"disk size changed from {expected.size_bytes} to {current.size_bytes}"
    if expected.friendly_name.strip().lower() != current.friendly_name.strip().lower():
        return False, "disk model/vendor changed"
    if expected.unique_id.strip().lower() != current.unique_id.strip().lower():
        return False, "disk unique identifier changed"
    if expected.serial.strip().lower() != current.serial.strip().lower():
        return False, "disk serial number changed"
    if current.is_system or current.is_boot or current.is_os_disk or current.read_only or current.offline or not current.removable:
        return False, "disk became system, boot, OS, non-removable, read-only, or offline before erase"
    return True, None


def _is_system_mountpoint(mp: Optional[str]) -> bool:
    if not mp:
        return False
    m = mp.strip()
    if not m:
        return False
    if m in _SYSTEM_MOUNT_PREFIXES:
        return True
    if m.startswith("/boot/") or m.startswith("/System/"):
        return True
    return False


def _collect_lsblk_mountpoints(node: Dict) -> List[str]:
    found: List[str] = []
    mp = node.get("mountpoint")
    if isinstance(mp, str) and mp.strip():
        found.append(mp.strip())
    mps = node.get("mountpoints")
    if isinstance(mps, list):
        for item in mps:
            if isinstance(item, str) and item.strip() and item.strip() not in found:
                found.append(item.strip())
    children = node.get("children")
    if isinstance(children, list):
        for ch in children:
            if isinstance(ch, dict):
                for cm in _collect_lsblk_mountpoints(ch):
                    if cm not in found:
                        found.append(cm)
    return found


def _parse_bool_flag(val: object) -> bool:
    if isinstance(val, bool):
        return val
    if isinstance(val, (int, float)):
        return bool(val)
    if isinstance(val, str):
        return val.strip().lower() in ("1", "true", "yes")
    return False


def _parse_int(val: object) -> int:
    if isinstance(val, int):
        return val
    if isinstance(val, str) and val.strip().isdigit():
        return int(val.strip(), 10)
    return 0


def parse_lsblk_json(
    json_text: str,
    root_device_names: Optional[Sequence[str]] = None,
) -> List[UsbDiskInfo]:
    """Parse `lsblk -J -b` JSON and return only safe removable USB disks >= 8 GiB.

    Strict filters:
      - type == "disk"
      - tran == "usb" (case-insensitive)
      - rm == True
      - size >= 8 GiB
      - Not hosting /, /boot, /boot/efi, /home, /usr, /var, [SWAP], or any root_device_names.
    """
    if not json_text or not json_text.strip():
        return []
    data = json.loads(json_text)
    devices = data.get("blockdevices")
    if not isinstance(devices, list):
        return []

    root_set = {r.strip() for r in (root_device_names or ()) if r and r.strip()}
    result: List[UsbDiskInfo] = []

    for dev in devices:
        if not isinstance(dev, dict):
            continue
        if str(dev.get("type") or "").strip().lower() != "disk":
            continue
        tran = str(dev.get("tran") or "").strip().lower()
        if tran != "usb":
            continue
        rm = _parse_bool_flag(dev.get("rm"))
        if not rm:
            continue
        size = _parse_int(dev.get("size"))
        if size < MIN_LIST_BYTES:
            continue

        name = str(dev.get("name") or "").strip()
        path = str(dev.get("path") or (f"/dev/{name}" if name else "")).strip()
        if not path:
            continue

        mps = _collect_lsblk_mountpoints(dev)
        is_os = (
            name in root_set
            or path in root_set
            or any(_is_system_mountpoint(mp) for mp in mps)
        )
        if is_os:
            continue

        result.append(
            UsbDiskInfo(
                device_path=path,
                name=name,
                vendor=str(dev.get("vendor") or "").strip(),
                model=str(dev.get("model") or "").strip(),
                serial=str(dev.get("serial") or "").strip(),
                unique_id=str(dev.get("wwn") or dev.get("serial") or "").strip(),
                size_bytes=size,
                bus_type="USB",
                removable=True,
                is_system=False,
                is_boot=False,
                is_os_disk=False,
                read_only=_parse_bool_flag(dev.get("ro")),
                offline=False,
                mountpoints=mps,
                platform="linux",
            )
        )

    result.sort(key=lambda d: d.device_path)
    return result


def parse_diskutil_plists(
    list_plist_bytes: bytes,
    info_plists_by_id: Dict[str, bytes],
) -> List[UsbDiskInfo]:
    """Parse macOS `diskutil list -plist external physical` + per-disk `diskutil info -plist` outputs.

    Strict filters:
      - WholeDisk == True
      - Internal == False
      - VirtualOrPhysical == "Physical" (refuses Virtual / APFS Container / disk images)
      - BusProtocol contains "USB"
      - RemovableMediaOrExternalDevice == True (or RemovableMedia / Removable)
      - Not system/boot/OS mount (never /)
      - TotalSize >= 8 GiB
    """
    if not list_plist_bytes:
        return []
    listed = plistlib.loads(list_plist_bytes)
    disk_ids: List[str] = []

    whole_disks = listed.get("WholeDisks")
    if isinstance(whole_disks, list):
        for item in whole_disks:
            if isinstance(item, str) and item.strip():
                disk_ids.append(item.strip())
    if not disk_ids:
        all_parts = listed.get("AllDisksAndPartitions")
        if isinstance(all_parts, list):
            for entry in all_parts:
                if isinstance(entry, dict) and isinstance(entry.get("DeviceIdentifier"), str):
                    disk_ids.append(entry["DeviceIdentifier"].strip())

    # Collect partition mountpoints from list output too.
    mounts_by_whole: Dict[str, List[str]] = {}
    all_parts = listed.get("AllDisksAndPartitions")
    if isinstance(all_parts, list):
        for entry in all_parts:
            if not isinstance(entry, dict):
                continue
            did = str(entry.get("DeviceIdentifier") or "").strip()
            if not did:
                continue
            mps: List[str] = []
            if isinstance(entry.get("MountPoint"), str) and entry["MountPoint"].strip():
                mps.append(entry["MountPoint"].strip())
            for part in entry.get("Partitions") or ():
                if isinstance(part, dict) and isinstance(part.get("MountPoint"), str) and part["MountPoint"].strip():
                    mps.append(part["MountPoint"].strip())
            for vol in entry.get("APFSVolumes") or ():
                if isinstance(vol, dict) and isinstance(vol.get("MountPoint"), str) and vol["MountPoint"].strip():
                    mps.append(vol["MountPoint"].strip())
            mounts_by_whole[did] = mps

    result: List[UsbDiskInfo] = []
    seen = set()
    for did in disk_ids:
        if did in seen:
            continue
        seen.add(did)
        raw_info = info_plists_by_id.get(did) or info_plists_by_id.get(f"/dev/{did}")
        if not raw_info:
            continue
        info = plistlib.loads(raw_info)

        if not bool(info.get("WholeDisk", False)):
            continue
        if bool(info.get("Internal", True)):
            continue
        vop = str(info.get("VirtualOrPhysical") or "").strip().lower()
        if vop != "physical":
            continue
        content = str(info.get("Content") or "").strip().lower()
        if "apple_apfs_container" in content or "apfs container" in str(info.get("MediaName") or "").lower():
            continue
        bus = str(info.get("BusProtocol") or info.get("Protocol") or "").strip()
        if "usb" not in bus.lower():
            continue
        removable = bool(
            info.get("RemovableMediaOrExternalDevice")
            or info.get("RemovableMedia")
            or info.get("Removable")
        )
        if not removable:
            continue

        size = _parse_int(info.get("TotalSize") or info.get("Size"))
        if size < MIN_LIST_BYTES:
            continue

        mps = list(mounts_by_whole.get(did, []))
        info_mp = str(info.get("MountPoint") or "").strip()
        if info_mp and info_mp not in mps:
            mps.append(info_mp)

        is_os = bool(info.get("OSInternal", False)) or any(_is_system_mountpoint(mp) for mp in mps)
        if is_os:
            continue

        dev_node = str(info.get("DeviceNode") or f"/dev/{did}").strip()
        writable = info.get("WritableMedia", info.get("Writable", True))
        model = str(info.get("MediaName") or info.get("IORegistryEntryName") or did).strip()
        vendor = str(info.get("Vendor") or "").strip()
        serial = str(info.get("DeviceSerialNumber") or info.get("SerialNumber") or "").strip()
        uid = str(info.get("DiskUUID") or info.get("MediaUUID") or serial or dev_node).strip()

        result.append(
            UsbDiskInfo(
                device_path=dev_node,
                name=did,
                vendor=vendor,
                model=model,
                serial=serial,
                unique_id=uid,
                size_bytes=size,
                bus_type="USB",
                removable=True,
                is_system=False,
                is_boot=False,
                is_os_disk=False,
                read_only=not bool(writable),
                offline=False,
                mountpoints=mps,
                platform="darwin",
            )
        )

    result.sort(key=lambda d: d.device_path)
    return result


def _detect_linux_root_disks() -> List[str]:
    """Identify the parent block device backing / via findmnt + lsblk (defense in depth)."""
    found: List[str] = []
    if not shutil.which("findmnt") or not shutil.which("lsblk"):
        return found
    try:
        src = subprocess.run(
            ["findmnt", "-no", "SOURCE", "/"],
            capture_output=True,
            text=True,
        )
        if src.returncode == 0 and src.stdout.strip():
            dev = src.stdout.strip().splitlines()[0].split("[")[0]
            pk = subprocess.run(
                ["lsblk", "-no", "PKNAME", dev],
                capture_output=True,
                text=True,
            )
            if pk.returncode == 0:
                for line in pk.stdout.splitlines():
                    val = line.strip()
                    if val:
                        found.append(val)
                        found.append(f"/dev/{val}")
    except OSError:
        pass
    return found


def discover_usb_disks_linux(
    lsblk_runner: Optional[Callable[[], str]] = None,
    root_device_names: Optional[Sequence[str]] = None,
) -> List[UsbDiskInfo]:
    if lsblk_runner is not None:
        raw = lsblk_runner()
        return parse_lsblk_json(raw, root_device_names=root_device_names)
    lsblk = shutil.which("lsblk")
    if not lsblk:
        raise RuntimeError("lsblk is required on Linux (package: util-linux)")
    cmd = [
        lsblk,
        "-J",
        "-b",
        "-o",
        "NAME,PATH,SIZE,TRAN,RM,RO,TYPE,MODEL,VENDOR,SERIAL,WWN,MOUNTPOINT,PKNAME",
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"lsblk failed (exit {proc.returncode}): {proc.stderr.strip()}")
    roots = list(root_device_names) if root_device_names is not None else _detect_linux_root_disks()
    return parse_lsblk_json(proc.stdout, root_device_names=roots)


def discover_usb_disks_macos(
    list_runner: Optional[Callable[[], bytes]] = None,
    info_runner: Optional[Callable[[str], bytes]] = None,
) -> List[UsbDiskInfo]:
    if list_runner is not None and info_runner is not None:
        list_bytes = list_runner()
        listed = plistlib.loads(list_bytes) if list_bytes else {}
        ids = [d for d in (listed.get("WholeDisks") or []) if isinstance(d, str)]
        infos = {did: info_runner(did) for did in ids}
        return parse_diskutil_plists(list_bytes, infos)

    diskutil = shutil.which("diskutil")
    if not diskutil:
        raise RuntimeError("diskutil is required on macOS")
    lp = subprocess.run([diskutil, "list", "-plist", "external", "physical"], capture_output=True)
    if lp.returncode != 0:
        raise RuntimeError(f"diskutil list failed (exit {lp.returncode})")
    listed = plistlib.loads(lp.stdout) if lp.stdout else {}
    ids = [d for d in (listed.get("WholeDisks") or []) if isinstance(d, str)]
    infos: Dict[str, bytes] = {}
    for did in ids:
        ip = subprocess.run([diskutil, "info", "-plist", did], capture_output=True)
        if ip.returncode == 0 and ip.stdout:
            infos[did] = ip.stdout
    return parse_diskutil_plists(lp.stdout, infos)


def discover_usb_disks(platform_name: Optional[str] = None) -> List[UsbDiskInfo]:
    """Discover removable USB target disks >= 8 GiB on the current OS."""
    plat = platform_name or sys.platform
    if plat.startswith("linux"):
        return discover_usb_disks_linux()
    if plat == "darwin":
        return discover_usb_disks_macos()
    return []
