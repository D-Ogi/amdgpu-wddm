# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Cross-check parity tests against Windows NagiUsb.cs, New-NagiUsb.ps1, EfiStage.cs, and winpe-launch.cmd."""

from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import shutil
import unittest
import uuid
import xml.etree.ElementTree as ET
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from nagi_usb_creator.iso_inspect import (
    EditionInfo,
    IsoInfo,
    build_x509_esl,
    evaluate_edition,
    extract_esl_thumbprints,
    parse_wimlib_xml,
)
from nagi_usb_creator.layout import (
    DEFAULT_CKS_POLICY_FILENAME,
    FAT32_MAX_FILE_BYTES,
    MIN_DBX_ESL_BYTES,
    SWM_SPLIT_CHUNK_MB,
    USB_VOLUME_LABEL,
    build_autounattend_xml,
    build_nvme_stage_cfg_text,
    build_usb_stage_cfg_text,
    build_winpe_launch_cmd,
    load_efi_payload,
    plan_build,
    resolve_release_assets,
    stage_usb_tree,
    terms_file_is_the_terms,
    validate_efi_payload,
    verify_staged_manifest,
)
from nagi_usb_creator.usb_devices import GIB, UsbDiskInfo

REPO_ROOT = Path(__file__).resolve().parents[3]
WIN_NAGI_USB_DIR = REPO_ROOT / "tools" / "win" / "nagi-usb"
EFI_STAGE_CS = REPO_ROOT / "tools" / "release" / "installer" / "EfiStage.cs"


def _make_synthetic_efi_kit(kit_dir: Path, dbx_len: int = 76, cks_name: str = DEFAULT_CKS_POLICY_FILENAME) -> Path:
    kit_dir.mkdir(parents=True, exist_ok=True)
    db_esl = build_x509_esl(b"SYNTHETIC_DB_X509_CERT_PAYLOAD", uuid.UUID("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"))
    (kit_dir / "bc250-stage.efi").write_bytes(b"MZ_STAGE_BINARY_PAYLOAD")
    (kit_dir / "pk.esl").write_bytes(db_esl)
    (kit_dir / "kek.esl").write_bytes(db_esl)
    (kit_dir / "db.esl").write_bytes(db_esl)
    (kit_dir / "dbx.esl").write_bytes(b"X" * dbx_len)
    if cks_name:
        (kit_dir / cks_name).write_bytes(b"SIGNED_CKS_POLICY_BYTES")
    (kit_dir / "kit-manifest.json").write_text('{"version":"39v5"}\n', encoding="utf-8")
    # The additional terms of the loader belong in the kit: the plan refuses a kit without them.
    shutil.copyfile(REPO_ROOT / "LICENSE-EFI-TPM.md", kit_dir / "LICENSE-EFI-TPM.md")
    # Every kit holds the table of what is in it, which a stick of the kit alone carries.
    (kit_dir / "CONTENTS.md").write_text("# What is in this kit\n", encoding="utf-8")
    return kit_dir


class TestTheTermsOfTheLoader(unittest.TestCase):
    """A stick carries the loader only with the text of its additional terms."""

    def test_a_kit_without_the_terms_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            kit = _make_synthetic_efi_kit(Path(temp) / "kit")
            (kit / "LICENSE-EFI-TPM.md").unlink()
            payload = load_efi_payload(str(kit))
            ok, code, said = validate_efi_payload(payload)
            self.assertFalse(ok)
            self.assertIn("LICENSE-EFI-TPM.md", said or "")

    def test_a_title_alone_is_not_the_terms(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            kit = _make_synthetic_efi_kit(Path(temp) / "kit")
            (kit / "LICENSE-EFI-TPM.md").write_text("# Additional terms\n", encoding="utf-8")
            ok, code, said = validate_efi_payload(load_efi_payload(str(kit)))
            self.assertFalse(ok)
            self.assertIn("are not the text", said or "")

    def test_the_terms_above_the_kit_are_not_the_terms_of_the_kit(self) -> None:
        """A copy in the root of a package says nothing about the loader of the kit under it."""
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "package" / "files"
            kit = _make_synthetic_efi_kit(root / "payload" / "efi")
            (kit / "LICENSE-EFI-TPM.md").unlink()
            shutil.copyfile(REPO_ROOT / "LICENSE-EFI-TPM.md", root / "LICENSE-EFI-TPM.md")
            payload = load_efi_payload(str(kit))
            self.assertIsNone(payload.terms_file_path)
            ok, _, said = validate_efi_payload(payload)
            self.assertFalse(ok)
            self.assertIn("LICENSE-EFI-TPM.md", said or "")

    def test_the_same_text_with_lf_line_endings_is_the_terms(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "LICENSE-EFI-TPM.md"
            raw = (REPO_ROOT / "LICENSE-EFI-TPM.md").read_bytes()
            path.write_bytes(raw.replace(b"\r\n", b"\n"))
            self.assertTrue(terms_file_is_the_terms(str(path)))


class TestWindowsContractParity(unittest.TestCase):
    def test_constants_match_nagi_usb_cs(self) -> None:
        cs_text = (WIN_NAGI_USB_DIR / "NagiUsb.cs").read_text(encoding="utf-8")
        self.assertIn(f'public const string UsbVolumeLabel = "{USB_VOLUME_LABEL}";', cs_text)
        self.assertIn(f"public const int SwmSplitChunkMb = {SWM_SPLIT_CHUNK_MB};", cs_text)
        self.assertIn(f"public const int MinDbxEslBytes = {MIN_DBX_ESL_BYTES};", cs_text)
        self.assertIn(f"public const ulong Fat32MaxFileBytes = {FAT32_MAX_FILE_BYTES}UL;", cs_text)
        self.assertIn(f'public const string DefaultCksPolicyFileName = "{DEFAULT_CKS_POLICY_FILENAME}";', cs_text)

    def test_winpe_launch_cmd_matches_source_byte_for_byte(self) -> None:
        win_launcher = (WIN_NAGI_USB_DIR / "winpe" / "winpe-launch.cmd").read_bytes()
        gen_launcher = build_winpe_launch_cmd().encode("ascii")
        self.assertEqual(gen_launcher.replace(b"\r\n", b"\n"), win_launcher.replace(b"\r\n", b"\n"))

    def test_autounattend_xml_matches_nagi_usb_cs_contract(self) -> None:
        cs_text = (WIN_NAGI_USB_DIR / "NagiUsb.cs").read_text(encoding="utf-8")
        xml_text = build_autounattend_xml()
        # Verify valid XML and exact RunSynchronous command matching NagiUsb.cs.
        root = ET.fromstring(xml_text)
        self.assertIn("unattend", root.tag)
        self.assertIn("&amp; exit /b)", xml_text)
        self.assertIn("winpe-launch.cmd", xml_text)
        self.assertTrue(xml_text.endswith("</unattend>\r\n"))
        # Cross-check exact Path line exists in NagiUsb.cs.
        m = re.search(r"<Path>(.*?)</Path>", xml_text)
        self.assertIsNotNone(m)
        expected_in_cs = m.group(1).replace("\\", "\\\\")
        self.assertIn(expected_in_cs, cs_text)

    def test_stage_cfg_and_metadata_match_efi_stage_cs(self) -> None:
        efi_cs = EFI_STAGE_CS.read_text(encoding="utf-8")
        self.assertIn('sb.Append("ui.timeout_ms=")', efi_cs)
        self.assertIn(r'\"media_route\":', efi_cs)
        self.assertIn(r'\"load_options\":', efi_cs)

        usb_cfg = build_usb_stage_cfg_text()
        self.assertEqual(
            usb_cfg,
            "sb=1\n"
            "sb.mode=enforce\n"
            "sb.windows=1\n"
            "tpm=0\n"
            "unlock=0\n"
            "acpi=1\n"
            "iommu=1\n"
            "log=1\n"
            "ui.splash=1\n"
            "ui.timeout_ms=1500\n"
            "ui.holiday=0\n"
            "ui.mascot=1\n",
        )
        nvme_cfg = build_nvme_stage_cfg_text()
        self.assertEqual(
            nvme_cfg,
            "sb=1\n"
            "sb.mode=enforce\n"
            "sb.windows=1\n"
            "tpm=1\n"
            "unlock=1\n"
            "acpi=1\n"
            "iommu=1\n"
            "log=1\n"
            "ui.splash=1\n"
            "ui.timeout_ms=4000\n"
            "ui.holiday=0\n"
            "ui.mascot=1\n",
        )

    def test_wimlib_xml_and_edition_policy_parity(self) -> None:
        sample_xml = """<?xml version="1.0"?>
<WIM>
  <IMAGE INDEX="1">
    <NAME>Windows 11 Home</NAME>
    <WINDOWS><ARCH>9</ARCH><EDITIONID>Core</EDITIONID><VERSION><MAJOR>10</MAJOR><MINOR>0</MINOR><BUILD>26100</BUILD><SPBUILD>1742</SPBUILD></VERSION></WINDOWS>
  </IMAGE>
  <IMAGE INDEX="2">
    <NAME>Windows 11 Pro</NAME>
    <WINDOWS><ARCH>9</ARCH><EDITIONID>Professional</EDITIONID><VERSION><MAJOR>10</MAJOR><MINOR>0</MINOR><BUILD>26100</BUILD><SPBUILD>1742</SPBUILD></VERSION></WINDOWS>
  </IMAGE>
  <IMAGE INDEX="3">
    <NAME>Windows 11 Pro</NAME>
    <WINDOWS><ARCH>12</ARCH><EDITIONID>Professional</EDITIONID><VERSION><MAJOR>10</MAJOR><MINOR>0</MINOR><BUILD>26100</BUILD><SPBUILD>1742</SPBUILD></VERSION></WINDOWS>
  </IMAGE>
</WIM>"""
        eds = parse_wimlib_xml(sample_xml)
        self.assertEqual(len(eds), 3)
        self.assertFalse(eds[0].cks_supported)  # Home refused
        self.assertTrue(eds[1].cks_supported)   # Pro 26100 x64 accepted
        self.assertFalse(eds[2].cks_supported)  # ARM64 refused

        ok_old, _ = evaluate_edition("Windows 11 Pro", "Professional", 22631)
        self.assertFalse(ok_old)
        ok_zero, _ = evaluate_edition("Windows 11 Pro", "Professional", 0)
        self.assertFalse(ok_zero)
        ok_ent, _ = evaluate_edition("Windows 11 Enterprise", "Enterprise", 26200)
        self.assertTrue(ok_ent)

    def test_full_usb_staging_layout_and_manifest_verification(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir = _make_synthetic_efi_kit(root / "efi-kit")
            payload = load_efi_payload(str(kit_dir))
            self.assertIsNotNone(payload)
            assert payload is not None
            self.assertEqual(len(extract_esl_thumbprints((kit_dir / "db.esl").read_bytes())), 1)

            # Synthetic ISO directory with >4 GiB simulated WIM via plan override + real bootx64.efi.
            iso_dir = root / "iso-src"
            (iso_dir / "efi" / "boot").mkdir(parents=True)
            (iso_dir / "sources").mkdir(parents=True)
            (iso_dir / "efi" / "boot" / "bootx64.efi").write_bytes(b"MS_BOOTX64_EFI_BYTES")
            (iso_dir / "sources" / "boot.wim").write_bytes(b"BOOT_WIM")
            (iso_dir / "sources" / "install.wim").write_bytes(b"INSTALL_WIM_DATA")

            winpe_exe = root / "nagi-winpe.exe"
            winpe_exe.write_bytes(b"MZ_WINPE")

            drv_dir = root / "driver-pkg"
            (drv_dir / "files").mkdir(parents=True)
            (drv_dir / "setup.exe").write_bytes(b"MZ_SETUP")
            (drv_dir / "files" / "manifest.json").write_text('{"version":"39v5"}\n', encoding="utf-8")
            # Every package holds the table of its files, and the stick carries it as well.
            (drv_dir / "files" / "CONTENTS.md").write_text("# What is in this package\n", encoding="utf-8")

            usb_disk = UsbDiskInfo(
                device_path="/dev/sdb",
                name="sdb",
                model="SanDisk",
                size_bytes=64 * GIB,
                bus_type="USB",
                removable=True,
            )
            iso_info = IsoInfo(
                iso_path=str(iso_dir),
                has_boot_wim=True,
                boot_efi_path=str(iso_dir / "efi" / "boot" / "bootx64.efi"),
                install_image_path=str(iso_dir / "sources" / "install.wim"),
                install_image_kind="Wim",
                install_image_bytes=5 * GIB,
                editions=[
                    EditionInfo(index=1, name="Windows 11 Home", edition_id="Core", version="10.0.26100", build_number=26100),
                    EditionInfo(index=2, name="Windows 11 Pro", edition_id="Professional", version="10.0.26100", build_number=26100),
                ],
                bootloader_trust_checked=True,
                bootloader_trusted_by_db=True,
            )
            plan = plan_build(usb_disk, iso_info, payload, updated_utc=datetime(2026, 12, 13, 0, 0, 0, tzinfo=timezone.utc))
            self.assertTrue(plan.ok, f"plan failed: {plan.refusal}")
            self.assertEqual(plan.image_copy_mode, "SplitWim")
            self.assertEqual(plan.split_chunk_mb, 3800)

            usb_out = root / "usb-out"
            usb_out.mkdir()
            wimlib_calls = []
            progress_events = []

            def fake_wimlib(args):
                wimlib_calls.append(args)
                # Simulate wimlib-imagex split creating install.swm + install2.swm.
                Path(args[2]).write_bytes(b"SWM_CHUNK_1")
                Path(args[2].replace(".swm", "2.swm")).write_bytes(b"SWM_CHUNK_2")

            stage_usb_tree(
                usb_root=str(usb_out),
                iso_root_dir=str(iso_dir),
                plan=plan,
                payload=payload,
                winpe_exe_path=str(winpe_exe),
                driver_package_dir=str(drv_dir),
                progress_cb=lambda pct, st, msg: progress_events.append((pct, st)),
                wimlib_runner=fake_wimlib,
            )

            # Assert exact wimlib split invocation (3800 MB).
            self.assertEqual(len(wimlib_calls), 1)
            self.assertEqual(wimlib_calls[0][0], "split")
            self.assertEqual(wimlib_calls[0][3], "3800")
            self.assertFalse((usb_out / "sources" / "install.wim").exists())
            self.assertTrue((usb_out / "sources" / "install.swm").is_file())

            # Assert exact UEFI boot layout expected by BC-250 firmware + bc250-stage.efi.
            self.assertEqual((usb_out / "EFI" / "Microsoft" / "Boot" / "bootmgfw.efi").read_bytes(), b"MS_BOOTX64_EFI_BYTES")
            self.assertEqual((usb_out / "EFI" / "Boot" / "bootx64.efi").read_bytes(), b"MZ_STAGE_BINARY_PAYLOAD")
            self.assertIn("unlock=0\n", (usb_out / "EFI" / "Boot" / "bc250-stage.cfg").read_text(encoding="ascii"))
            self.assertIn("tpm=0\n", (usb_out / "EFI" / "Boot" / "bc250-stage.cfg").read_text(encoding="ascii"))

            # Assert exact /nagi-usb/ payload expected by nagi-winpe.exe.
            self.assertTrue((usb_out / "nagi-usb" / "nagi-winpe.exe").is_file())
            self.assertTrue((usb_out / "nagi-usb" / "winpe-launch.cmd").is_file())
            self.assertTrue((usb_out / "nagi-usb" / "amdgpu-wddm-setup" / "setup.exe").is_file())
            self.assertTrue((usb_out / "nagi-usb" / "amdgpu-wddm-setup" / "files" / "manifest.json").is_file())
            self.assertTrue((usb_out / "autounattend.xml").is_file())
            self.assertIn("unlock=1\n", (usb_out / "nagi-usb" / "efi" / "bc250-stage.cfg").read_text(encoding="ascii"))
            self.assertIn("tpm=1\n", (usb_out / "nagi-usb" / "efi" / "bc250-stage.cfg").read_text(encoding="ascii"))

            # The additional terms of the loader lie beside it in both places, and the table of the
            # package lies in the root of the stick.
            for where in (usb_out / "EFI" / "Boot", usb_out / "nagi-usb" / "efi"):
                self.assertTrue(terms_file_is_the_terms(str(where / "LICENSE-EFI-TPM.md")),
                                f"the terms of the loader are not in {where}")
            self.assertEqual((usb_out / "CONTENTS.md").read_text(encoding="utf-8"),
                             "# What is in this package\n")

            # Verify manifest JSON matches the verifier of nagi-winpe-core.c: the seven core files, the
            # additional terms of the loader and the signed policy.
            ok_v, msg_v = verify_staged_manifest(str(usb_out))
            self.assertTrue(ok_v, msg_v)
            manifest = json.loads((usb_out / "nagi-usb" / "nagi-usb.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["schema"], 1)
            self.assertEqual(len(manifest["files"]), 9)
            self.assertIn("LICENSE-EFI-TPM.md", [f["name"] for f in manifest["files"]])

            # A stick whose terms somebody took away does not pass the check of the manifest.
            kept = (usb_out / "nagi-usb" / "efi" / "LICENSE-EFI-TPM.md").read_bytes()
            (usb_out / "nagi-usb" / "efi" / "LICENSE-EFI-TPM.md").unlink()
            gone_ok, gone_msg = verify_staged_manifest(str(usb_out))
            self.assertFalse(gone_ok)
            self.assertIn("LICENSE-EFI-TPM.md", gone_msg)
            (usb_out / "nagi-usb" / "efi" / "LICENSE-EFI-TPM.md").write_bytes(kept)

            # Negative controls: bad dbx (< 76 bytes) and malformed CKS filename refused.
            bad_dbx = load_efi_payload(str(_make_synthetic_efi_kit(root / "kit-baddbx", dbx_len=75)))
            p_baddbx = plan_build(usb_disk, iso_info, bad_dbx)
            self.assertFalse(p_baddbx.ok)
            self.assertEqual(p_baddbx.refusal_code, "efi-dbx-invalid")

            bad_cks = load_efi_payload(str(_make_synthetic_efi_kit(root / "kit-badcks", cks_name="bad.cip")))
            p_badcks = plan_build(usb_disk, iso_info, bad_cks)
            self.assertFalse(p_badcks.ok)
            self.assertEqual(p_badcks.refusal_code, "efi-cks-missing")

            # Verify progress events reached 100:done.
            self.assertEqual(progress_events[-1], (100, "done"))

    def test_release_zip_auto_discovery_and_zip_slip_refusal(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir = _make_synthetic_efi_kit(root / "kit")
            good_zip = root / "nagi-release.zip"
            with zipfile.ZipFile(good_zip, "w") as zf:
                zf.writestr("amdgpu-wddm-39v5/setup.exe", b"MZ")
                zf.writestr("amdgpu-wddm-39v5/files/manifest.json", '{"version":"39v5"}')
                for f in kit_dir.iterdir():
                    zf.write(f, f"amdgpu-wddm-39v5/files/payload/efi/{f.name}")
                zf.writestr("amdgpu-wddm-39v5/files/payload/control/nagi-usb/nagi-winpe.exe", b"MZ_WINPE")
                zf.writestr("amdgpu-wddm-39v5/files/payload/control/nagi-usb/winpe-launch.cmd", build_winpe_launch_cmd())

            work = root / "work"
            assets = resolve_release_assets(release_zip=str(good_zip), temp_work_dir=str(work))
            self.assertIsNotNone(assets.efi_kit_dir)
            self.assertIsNotNone(assets.driver_package_dir)
            self.assertIsNotNone(assets.winpe_exe_path)
            self.assertIsNotNone(assets.winpe_launcher_path)
            self.assertEqual(assets.version, "39v5")

            # Zip-slip path traversal must be refused.
            evil_zip = root / "evil.zip"
            with zipfile.ZipFile(evil_zip, "w") as zf:
                zf.writestr("../escape.txt", b"EVIL")
            with self.assertRaises(ValueError):
                resolve_release_assets(release_zip=str(evil_zip), temp_work_dir=str(root / "work-evil"))

    def test_readonly_iso_files_stage_and_overwrite_cleanly(self) -> None:
        """Regression test (audit MUST-FIX-1): 0o444 ISO files including bootx64.efi must overwrite cleanly."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir = _make_synthetic_efi_kit(root / "efi-kit")
            payload = load_efi_payload(str(kit_dir))
            assert payload is not None

            iso_dir = root / "iso-ro"
            (iso_dir / "EFI" / "Boot").mkdir(parents=True)
            (iso_dir / "sources").mkdir(parents=True)
            ro_boot = iso_dir / "EFI" / "Boot" / "bootx64.efi"
            ro_wim = iso_dir / "sources" / "install.wim"
            ro_boot.write_bytes(b"ISO_RO_BOOTX64")
            ro_wim.write_bytes(b"SMALL_INSTALL_WIM")
            os.chmod(ro_boot, 0o444)
            os.chmod(ro_wim, 0o444)

            winpe_exe = root / "nagi-winpe.exe"
            winpe_exe.write_bytes(b"MZ_WINPE")

            usb_disk = UsbDiskInfo(
                device_path="/dev/sdb",
                name="sdb",
                model="SanDisk",
                size_bytes=16 * GIB,
                bus_type="USB",
                removable=True,
            )
            iso_info = IsoInfo(
                iso_path=str(iso_dir),
                has_boot_wim=True,
                boot_efi_path=str(ro_boot),
                install_image_path=str(ro_wim),
                install_image_kind="Wim",
                install_image_bytes=len(b"SMALL_INSTALL_WIM"),
                editions=[
                    EditionInfo(index=1, name="Windows 11 Pro", edition_id="Professional", version="10.0.26100", build_number=26100),
                ],
                bootloader_trust_checked=True,
                bootloader_trusted_by_db=True,
            )
            plan = plan_build(usb_disk, iso_info, payload)
            self.assertTrue(plan.ok, plan.refusal)

            usb_out = root / "usb-ro-out"
            usb_out.mkdir()
            try:
                stage_usb_tree(
                    usb_root=str(usb_out),
                    iso_root_dir=str(iso_dir),
                    plan=plan,
                    payload=payload,
                    winpe_exe_path=str(winpe_exe),
                )
                self.assertEqual((usb_out / "EFI" / "Microsoft" / "Boot" / "bootmgfw.efi").read_bytes(), b"ISO_RO_BOOTX64")
                self.assertEqual((usb_out / "EFI" / "Boot" / "bootx64.efi").read_bytes(), b"MZ_STAGE_BINARY_PAYLOAD")
                # Also simulate re-overwriting a read-only file already on the USB target.
                os.chmod(usb_out / "EFI" / "Boot" / "bootx64.efi", 0o444)
                stage_usb_tree(
                    usb_root=str(usb_out),
                    iso_root_dir=str(iso_dir),
                    plan=plan,
                    payload=payload,
                    winpe_exe_path=str(winpe_exe),
                )
                self.assertEqual((usb_out / "EFI" / "Boot" / "bootx64.efi").read_bytes(), b"MZ_STAGE_BINARY_PAYLOAD")
            finally:
                for p in (ro_boot, ro_wim, usb_out / "EFI" / "Boot" / "bootx64.efi"):
                    if p.exists():
                        os.chmod(p, 0o644)


class TestTheTableOfTheStick(unittest.TestCase):
    """A stick says what is on it and under which terms, and it says so before it is written."""

    def _sources(self, root: Path):
        kit_dir = _make_synthetic_efi_kit(root / "efi-kit")
        payload = load_efi_payload(str(kit_dir))
        assert payload is not None
        iso_dir = root / "iso"
        (iso_dir / "EFI" / "Boot").mkdir(parents=True)
        (iso_dir / "sources").mkdir(parents=True)
        (iso_dir / "EFI" / "Boot" / "bootx64.efi").write_bytes(b"ISO_BOOTX64")
        (iso_dir / "sources" / "install.wim").write_bytes(b"SMALL_INSTALL_WIM")
        winpe_exe = root / "nagi-winpe.exe"
        winpe_exe.write_bytes(b"MZ_WINPE")
        usb_disk = UsbDiskInfo(
            device_path="/dev/sdb", name="sdb", model="SanDisk",
            size_bytes=16 * GIB, bus_type="USB", removable=True,
        )
        iso_info = IsoInfo(
            iso_path=str(iso_dir),
            has_boot_wim=True,
            boot_efi_path=str(iso_dir / "EFI" / "Boot" / "bootx64.efi"),
            install_image_path=str(iso_dir / "sources" / "install.wim"),
            install_image_kind="Wim",
            install_image_bytes=len(b"SMALL_INSTALL_WIM"),
            editions=[EditionInfo(index=1, name="Windows 11 Pro", edition_id="Professional",
                                  version="10.0.26100", build_number=26100)],
            bootloader_trust_checked=True,
            bootloader_trusted_by_db=True,
        )
        plan = plan_build(usb_disk, iso_info, payload)
        self.assertTrue(plan.ok, plan.refusal)
        usb_out = root / "usb-out"
        usb_out.mkdir()
        return kit_dir, iso_dir, payload, plan, winpe_exe, usb_out

    def test_a_stick_of_the_kit_alone_carries_the_table_of_the_kit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir, iso_dir, payload, plan, winpe_exe, usb_out = self._sources(root)
            stage_usb_tree(usb_root=str(usb_out), iso_root_dir=str(iso_dir), plan=plan,
                           payload=payload, winpe_exe_path=str(winpe_exe))
            self.assertEqual((usb_out / "CONTENTS.md").read_text(encoding="utf-8"),
                             (kit_dir / "CONTENTS.md").read_text(encoding="utf-8"))

    def test_a_kit_without_a_table_is_refused_before_any_write(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir, iso_dir, payload, plan, winpe_exe, usb_out = self._sources(root)
            (kit_dir / "CONTENTS.md").unlink()
            with self.assertRaises(RuntimeError) as caught:
                stage_usb_tree(usb_root=str(usb_out), iso_root_dir=str(iso_dir), plan=plan,
                               payload=payload, winpe_exe_path=str(winpe_exe))
            self.assertIn("CONTENTS.md", str(caught.exception))
            self.assertEqual(sorted(path.name for path in usb_out.iterdir()), [])

    def test_a_package_without_a_table_is_refused_before_any_write(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit_dir, iso_dir, payload, plan, winpe_exe, usb_out = self._sources(root)
            package = root / "package"
            (package / "files").mkdir(parents=True)
            (package / "setup.exe").write_bytes(b"MZ_SETUP")
            with self.assertRaises(RuntimeError) as caught:
                stage_usb_tree(usb_root=str(usb_out), iso_root_dir=str(iso_dir), plan=plan,
                               payload=payload, winpe_exe_path=str(winpe_exe),
                               driver_package_dir=str(package))
            self.assertIn("CONTENTS.md", str(caught.exception))
            self.assertEqual(sorted(path.name for path in usb_out.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
