# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline unit tests for Linux lsblk JSON and macOS diskutil plist USB discovery and safety policy."""

from __future__ import annotations

import json
from pathlib import Path
import plistlib
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from nagi_usb_creator.usb_devices import (
    FAT32_FORMAT_CAP_BYTES,
    GIB,
    UsbDiskInfo,
    parse_diskutil_plists,
    parse_lsblk_json,
    validate_target_disk,
    verify_disk_unchanged,
)


class TestLinuxLsblkDiscovery(unittest.TestCase):
    def test_accepts_only_safe_removable_usb_disks(self) -> None:
        sample = {
            "blockdevices": [
                # Internal NVMe OS disk -> refused
                {
                    "name": "nvme0n1",
                    "path": "/dev/nvme0n1",
                    "size": 512 * GIB,
                    "tran": "nvme",
                    "rm": False,
                    "ro": False,
                    "type": "disk",
                    "model": "Samsung 990 PRO",
                    "children": [{"name": "nvme0n1p2", "mountpoint": "/"}],
                },
                # Internal SATA disk -> refused
                {
                    "name": "sda",
                    "path": "/dev/sda",
                    "size": 1000 * GIB,
                    "tran": "sata",
                    "rm": False,
                    "ro": False,
                    "type": "disk",
                    "model": "Example SATA disk",
                },
                # Fixed USB enclosure (rm=False) -> refused
                {
                    "name": "sdb",
                    "path": "/dev/sdb",
                    "size": 64 * GIB,
                    "tran": "usb",
                    "rm": False,
                    "ro": False,
                    "type": "disk",
                    "model": "External Fixed SSD",
                },
                # Tiny 4 GiB removable USB -> refused (< 8 GiB)
                {
                    "name": "sdc",
                    "path": "/dev/sdc",
                    "size": 4 * GIB,
                    "tran": "usb",
                    "rm": True,
                    "ro": False,
                    "type": "disk",
                    "model": "Tiny Stick",
                },
                # Live USB hosting /boot/efi -> refused!
                {
                    "name": "sdd",
                    "path": "/dev/sdd",
                    "size": 32 * GIB,
                    "tran": "usb",
                    "rm": True,
                    "ro": False,
                    "type": "disk",
                    "model": "Ubuntu Live USB",
                    "children": [{"name": "sdd1", "mountpoint": "/boot/efi"}],
                },
                # Safe 32 GiB removable USB -> ACCEPTED!
                {
                    "name": "sde",
                    "path": "/dev/sde",
                    "size": 32 * GIB,
                    "tran": "usb",
                    "rm": True,
                    "ro": False,
                    "type": "disk",
                    "vendor": "SanDisk",
                    "model": "Ultra Fit",
                    "serial": "SN12345",
                    "children": [{"name": "sde1", "mountpoint": "/media/user/USB"}],
                },
            ]
        }
        disks = parse_lsblk_json(json.dumps(sample))
        self.assertEqual(len(disks), 1)
        d = disks[0]
        self.assertEqual(d.device_path, "/dev/sde")
        self.assertEqual(d.bus_type, "USB")
        self.assertTrue(d.removable)
        self.assertEqual(d.serial, "SN12345")
        self.assertEqual(d.mountpoints, ["/media/user/USB"])

    def test_root_device_names_blocks_usb_root(self) -> None:
        sample = {
            "blockdevices": [
                {
                    "name": "sda",
                    "path": "/dev/sda",
                    "size": 64 * GIB,
                    "tran": "usb",
                    "rm": True,
                    "ro": False,
                    "type": "disk",
                    "model": "USB Root OS",
                }
            ]
        }
        self.assertEqual(parse_lsblk_json(json.dumps(sample), root_device_names=["sda"]), [])


class TestMacosDiskutilDiscovery(unittest.TestCase):
    def test_accepts_only_external_physical_usb_disks(self) -> None:
        list_plist = plistlib.dumps(
            {
                "WholeDisks": ["disk0", "disk3", "disk4", "disk5", "disk6"],
                "AllDisksAndPartitions": [
                    {"DeviceIdentifier": "disk0", "Partitions": [{"MountPoint": "/"}]},
                    {"DeviceIdentifier": "disk4", "Partitions": [{"MountPoint": "/Volumes/MYUSB"}]},
                ],
            }
        )
        infos = {
            # Internal Apple SSD -> refused
            "disk0": plistlib.dumps(
                {
                    "WholeDisk": True,
                    "Internal": True,
                    "VirtualOrPhysical": "Physical",
                    "BusProtocol": "Apple Fabric",
                    "RemovableMediaOrExternalDevice": False,
                    "TotalSize": 512 * GIB,
                    "DeviceNode": "/dev/disk0",
                }
            ),
            # Virtual APFS container -> refused
            "disk3": plistlib.dumps(
                {
                    "WholeDisk": True,
                    "Internal": False,
                    "VirtualOrPhysical": "Virtual",
                    "Content": "Apple_APFS_Container",
                    "BusProtocol": "USB",
                    "RemovableMediaOrExternalDevice": True,
                    "TotalSize": 64 * GIB,
                    "DeviceNode": "/dev/disk3",
                }
            ),
            # Valid 64 GiB external physical USB -> ACCEPTED!
            "disk4": plistlib.dumps(
                {
                    "WholeDisk": True,
                    "Internal": False,
                    "VirtualOrPhysical": "Physical",
                    "BusProtocol": "USB",
                    "RemovableMediaOrExternalDevice": True,
                    "WritableMedia": True,
                    "TotalSize": 64 * GIB,
                    "DeviceNode": "/dev/disk4",
                    "MediaName": "Kingston DataTraveler",
                    "DeviceSerialNumber": "KDT-999",
                }
            ),
            # Too small 4 GiB USB -> refused (< 8 GiB)
            "disk5": plistlib.dumps(
                {
                    "WholeDisk": True,
                    "Internal": False,
                    "VirtualOrPhysical": "Physical",
                    "BusProtocol": "USB",
                    "RemovableMediaOrExternalDevice": True,
                    "TotalSize": 4 * GIB,
                    "DeviceNode": "/dev/disk5",
                }
            ),
            # External Thunderbolt non-USB disk -> refused
            "disk6": plistlib.dumps(
                {
                    "WholeDisk": True,
                    "Internal": False,
                    "VirtualOrPhysical": "Physical",
                    "BusProtocol": "Thunderbolt",
                    "RemovableMediaOrExternalDevice": True,
                    "TotalSize": 64 * GIB,
                    "DeviceNode": "/dev/disk6",
                }
            ),
        }
        disks = parse_diskutil_plists(list_plist, infos)
        self.assertEqual(len(disks), 1)
        d = disks[0]
        self.assertEqual(d.device_path, "/dev/disk4")
        self.assertEqual(d.model, "Kingston DataTraveler")
        self.assertEqual(d.size_bytes, 64 * GIB)
        self.assertEqual(d.mountpoints, ["/Volumes/MYUSB"])


class TestDiskSafetyPolicyAndToctou(unittest.TestCase):
    def _usb(self, size_gib: int = 32) -> UsbDiskInfo:
        return UsbDiskInfo(
            device_path="/dev/sdb",
            name="sdb",
            vendor="SanDisk",
            model="Ultra",
            serial="ABC123",
            unique_id="WWN-1",
            size_bytes=size_gib * GIB,
            bus_type="USB",
            removable=True,
        )

    def test_size_limits_and_fat32_cap(self) -> None:
        v16 = validate_target_disk(self._usb(16))
        self.assertTrue(v16.ok)
        self.assertTrue(v16.use_maximum_size)
        self.assertEqual(v16.fat32_partition_bytes, 16 * GIB)
        self.assertEqual(v16.format_partition_bytes, 0)

        v64 = validate_target_disk(self._usb(64))
        self.assertTrue(v64.ok)
        self.assertFalse(v64.use_maximum_size)
        self.assertEqual(v64.fat32_partition_bytes, 32 * GIB)
        self.assertEqual(v64.format_partition_bytes, FAT32_FORMAT_CAP_BYTES)

        v8 = validate_target_disk(self._usb(8))
        self.assertFalse(v8.ok)
        self.assertEqual(v8.refusal_code, "disk-too-small")

        v256 = validate_target_disk(self._usb(256), allow_large_usb=False)
        self.assertFalse(v256.ok)
        self.assertEqual(v256.refusal_code, "disk-too-large")

        v256_ok = validate_target_disk(self._usb(256), allow_large_usb=True)
        self.assertTrue(v256_ok.ok)

    def test_toctou_guard_catches_swapped_stick(self) -> None:
        d1 = self._usb(32)
        d2 = self._usb(32)
        ok, err = verify_disk_unchanged(d1, d2)
        self.assertTrue(ok)
        self.assertIsNone(err)

        d2.serial = "DIFFERENT"
        ok2, err2 = verify_disk_unchanged(d1, d2)
        self.assertFalse(ok2)
        self.assertIn("serial", (err2 or "").lower())


if __name__ == "__main__":
    unittest.main()
