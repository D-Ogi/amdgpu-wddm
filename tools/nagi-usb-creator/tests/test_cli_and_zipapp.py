# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline end-to-end tests for CLI, Linux/macOS disk backends, and reproducible .pyz zipapp."""

from __future__ import annotations

import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import shutil
import unittest
from unittest.mock import patch
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from build_zipapp import build_zipapp
from nagi_usb_creator.backend_linux import (
    build_linux_format_commands,
    device_matches_partition,
    execute_linux_usb_build,
)
from nagi_usb_creator.backend_macos import build_macos_format_commands, execute_macos_usb_build
from nagi_usb_creator.cli import run_cli
from nagi_usb_creator.iso_inspect import EditionInfo, IsoInfo, build_x509_esl
from nagi_usb_creator.layout import DEFAULT_CKS_POLICY_FILENAME, load_efi_payload, plan_build
from nagi_usb_creator.usb_devices import GIB, UsbDiskInfo

CREATOR_ROOT = Path(__file__).resolve().parents[1]


def _make_kit(kit_dir: Path) -> Path:
    kit_dir.mkdir(parents=True, exist_ok=True)
    db_esl = build_x509_esl(b"TEST_CERT_DER", uuid.UUID("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"))
    (kit_dir / "bc250-stage.efi").write_bytes(b"STAGE_BYTES")
    (kit_dir / "pk.esl").write_bytes(db_esl)
    (kit_dir / "kek.esl").write_bytes(db_esl)
    (kit_dir / "db.esl").write_bytes(db_esl)
    (kit_dir / "dbx.esl").write_bytes(b"D" * 76)
    (kit_dir / DEFAULT_CKS_POLICY_FILENAME).write_bytes(b"CKS_BYTES")
    # The loader goes onto a stick only with its additional terms, so the kit carries the text.
    shutil.copyfile(CREATOR_ROOT.parents[1] / "LICENSE-EFI-TPM.md", kit_dir / "LICENSE-EFI-TPM.md")
    return kit_dir


class TestCliAndBackends(unittest.TestCase):
    def _disk(self, dev: str = "/dev/sdb", size_gib: int = 32) -> UsbDiskInfo:
        return UsbDiskInfo(
            device_path=dev,
            name=dev.split("/")[-1],
            vendor="SanDisk",
            model="Ultra",
            serial="S1",
            unique_id="U1",
            size_bytes=size_gib * GIB,
            bus_type="USB",
            removable=True,
        )

    def _iso(self, iso_path: str = "/tmp/Win11_24H2.iso", img_bytes: int = 5 * GIB) -> IsoInfo:
        return IsoInfo(
            iso_path=iso_path,
            has_boot_wim=True,
            install_image_kind="Wim",
            install_image_bytes=img_bytes,
            editions=[
                EditionInfo(index=1, name="Windows 11 Pro", edition_id="Professional", version="10.0.26100", build_number=26100, cks_supported=True)
            ],
            bootloader_trust_checked=True,
            bootloader_trusted_by_db=True,
        )

    def test_cli_list_usb_and_inspect_iso_json(self) -> None:
        buf = io.StringIO()
        with patch("sys.stdout", buf):
            rc = run_cli(
                ["--list-usb", "--json"],
                platform_name="linux",
                discover_fn=lambda: [self._disk("/dev/sdb", 32)],
            )
        self.assertEqual(rc, 0)
        rows = json.loads(buf.getvalue())
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["device_path"], "/dev/sdb")
        self.assertTrue(rows[0]["eligible"])

        buf2 = io.StringIO()
        with patch("sys.stdout", buf2):
            rc2 = run_cli(
                ["--inspect-iso", "Win11_24H2.iso", "--json"],
                platform_name="linux",
                inspect_fn=lambda path, db_esl_path=None: self._iso(path),
            )
        self.assertEqual(rc2, 0)
        insp = json.loads(buf2.getvalue())
        self.assertEqual(insp["image_copy_mode"], "SplitWim")
        self.assertEqual(len(insp["editions"]), 1)

    def test_cli_dry_run_end_to_end_linux_and_macos(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            kit = _make_kit(Path(td) / "efi")
            out_json = Path(td) / "plan.json"
            buf = io.StringIO()
            with patch("sys.stdout", buf):
                rc = run_cli(
                    [
                        "--iso", "Win11_24H2.iso",
                        "--efi-kit", str(kit),
                        "--device", "/dev/sdb",
                        "--dry-run",
                        "--json-out", str(out_json),
                    ],
                    platform_name="linux",
                    discover_fn=lambda: [self._disk("/dev/sdb", 64)],
                    inspect_fn=lambda path, db_esl_path=None: self._iso(path),
                )
            self.assertEqual(rc, 0, buf.getvalue())
            data = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertTrue(data["ok"])
            self.assertTrue(data["dry_run"])
            self.assertEqual(data["image_copy_mode"], "SplitWim")
            self.assertIn("NAGI_WIN11", json.dumps(data["commands"]))

            # macOS dry-run produces MBR MS-DOS FAT32 NAGI_WIN11 32767M commands.
            out_mac = Path(td) / "plan-mac.json"
            with patch("sys.stdout", io.StringIO()):
                rc_mac = run_cli(
                    [
                        "--iso", "Win11_24H2.iso",
                        "--efi-kit", str(kit),
                        "--device", "/dev/disk4",
                        "--dry-run",
                        "--json-out", str(out_mac),
                    ],
                    platform_name="darwin",
                    discover_fn=lambda: [self._disk("/dev/disk4", 64)],
                    inspect_fn=lambda path, db_esl_path=None: self._iso(path),
                )
            self.assertEqual(rc_mac, 0)
            mac_data = json.loads(out_mac.read_text(encoding="utf-8"))
            self.assertTrue(mac_data["ok"])
            flat = " ".join(" ".join(c) for c in mac_data["commands"])
            self.assertIn("MBR", flat)
            self.assertIn("MS-DOS FAT32", flat)
            self.assertIn("NAGI_WIN11", flat)
            self.assertIn("32767M", flat)

    def test_backend_guards_confirm_and_toctou(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            kit = _make_kit(Path(td) / "efi")
            winpe = Path(td) / "nagi-winpe.exe"
            winpe.write_bytes(b"MZ")
            payload = load_efi_payload(str(kit))
            assert payload is not None
            disk = self._disk("/dev/sdb", 16)
            plan = plan_build(disk, self._iso(), payload)
            self.assertTrue(plan.ok)

            # 16 GiB uses full disk (100% on Linux, 1-partition R on macOS).
            lin_cmds = build_linux_format_commands("/dev/sdb", plan)
            self.assertIn("100%", lin_cmds[1])
            self.assertIn("NAGI_WIN11", lin_cmds[-1])
            mac_cmds = build_macos_format_commands("/dev/disk4", plan)
            self.assertIn("R", mac_cmds[-1])

            # Missing confirmation refused on both backends.
            r_lin = execute_linux_usb_build(
                disk, "Win11.iso", plan, payload, str(winpe),
                confirm_wipe_device="/dev/wrong",
                is_root_fn=lambda: True,
            )
            self.assertFalse(r_lin.ok)
            self.assertEqual(r_lin.refusal_code, "confirm-required")

            r_mac = execute_macos_usb_build(
                self._disk("/dev/disk4", 16), "Win11.iso", plan, payload, str(winpe),
                confirm_wipe_device=None,
            )
            self.assertFalse(r_mac.ok)
            self.assertEqual(r_mac.refusal_code, "confirm-required")

            # TOCTOU mismatch (serial changed) refused before running any disk command.
            swapped = self._disk("/dev/sdb", 16)
            swapped.serial = "SWAPPED_STICK"
            ran = []
            r_toctou = execute_linux_usb_build(
                disk, "Win11.iso", plan, payload, str(winpe),
                confirm_wipe_device="/dev/sdb",
                is_root_fn=lambda: True,
                rediscover_fn=lambda: [swapped],
                runner=lambda cmd: (ran.append(cmd), subprocess.CompletedProcess(cmd, 0, "", ""))[1],
            )
            self.assertFalse(r_toctou.ok)
            self.assertEqual(r_toctou.refusal_code, "disk-toctou")
            self.assertEqual(ran, [])

    def test_linux_partition_matcher_no_prefix_collision(self) -> None:
        """Regression test (audit SHOULD-FIX-3): /dev/sdb must NOT match /dev/sdba or /dev/sdba1."""
        self.assertTrue(device_matches_partition("/dev/sdb", "/dev/sdb"))
        self.assertTrue(device_matches_partition("/dev/sdb1", "/dev/sdb"))
        self.assertTrue(device_matches_partition("/dev/sdb12", "/dev/sdb"))
        self.assertFalse(device_matches_partition("/dev/sdba", "/dev/sdb"))
        self.assertFalse(device_matches_partition("/dev/sdba1", "/dev/sdb"))
        self.assertTrue(device_matches_partition("/dev/nvme0n1p1", "/dev/nvme0n1"))
        self.assertFalse(device_matches_partition("/dev/nvme0n10", "/dev/nvme0n1"))


class TestZipappBuildAndSmoke(unittest.TestCase):
    def test_reproducible_zipapp_build_and_cli_smoke(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pyz1 = build_zipapp(Path(td) / "a" / "nagi-usb-creator.pyz", CREATOR_ROOT)
            pyz2 = build_zipapp(Path(td) / "b" / "nagi-usb-creator.pyz", CREATOR_ROOT)
            self.assertTrue(pyz1.is_file())
            self.assertEqual(pyz1.read_bytes(), pyz2.read_bytes(), "zipapp build must be byte-reproducible")

            p_help = subprocess.run([sys.executable, str(pyz1), "--help"], capture_output=True, text=True)
            self.assertEqual(p_help.returncode, 0, p_help.stderr)
            self.assertIn("--list-usb", p_help.stdout)
            self.assertIn("--iso-url", p_help.stdout)

            p_ver = subprocess.run([sys.executable, str(pyz1), "--version"], capture_output=True, text=True)
            self.assertEqual(p_ver.returncode, 0, p_ver.stderr)
            self.assertIn("nagi-usb-creator", p_ver.stdout)


if __name__ == "__main__":
    unittest.main()
