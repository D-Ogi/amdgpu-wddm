# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit and negative-control tests for tools/quality/family_manifest_check.py."""

from __future__ import annotations

import json
import shutil
import tempfile
import unittest
from pathlib import Path

import family_manifest_check as fmc

REPO = Path(__file__).resolve().parents[2]


def _copy_fixture(dst: Path) -> None:
    manifest_data = json.loads((REPO / "driver/families.json").read_text(encoding="utf-8"))
    release_infs = [
        fam["inf"] for fam in manifest_data.get("families", [])
        if fam.get("status") == "release" and fam.get("inf")
    ]
    rel_files = [
        "driver/families.json",
        *release_infs,
        "driver/kmd/device_profile.h",
        *fmc._collect_tool_files(REPO),
    ]
    for rel in dict.fromkeys(rel_files):
        src = REPO / rel
        out = dst / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, out)


class FamilyManifestCheckTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="family_manifest_test_"))
        _copy_fixture(self.tmp)

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_repo_passes(self) -> None:
        self.assertEqual(fmc.check_repo(self.tmp), [])

    def test_function_list_is_a_set_and_matches_the_provider(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = json.loads(manifest.read_text(encoding="utf-8"))
        cyan, phoenix = data["families"]
        supported = ["sensors", "clocks", "fan", "voltage", "cu-mode", "cores", "efi-stage", "tpm", "uma"]
        self.assertCountEqual(cyan["functions"], supported)
        self.assertEqual(phoenix["functions"], [])
        def check() -> list[str]:
            manifest.write_text(json.dumps(data), encoding="utf-8")
            return fmc.check_repo(self.tmp, check_hardcoded=False)
        cyan["functions"] = supported[::-1]
        self.assertEqual(check(), [])
        for bad in (None, {}, "fan", [None], [True], [[]], ["Fan"], ["other"], supported + ["fan"],
                    *(supported[:i] + supported[i+1:] for i in range(len(supported)))):
            with self.subTest(bad=bad):
                cyan["functions"] = bad
                self.assertTrue(any("functions" in e for e in check()))
        del cyan["functions"]
        self.assertTrue(any("functions" in e for e in check()))
        cyan["functions"] = supported
        for name in supported:
            phoenix["functions"] = [name]
            self.assertTrue(any("functions" in e for e in check()))
        phoenix["functions"] = []
        phoenix["board_provider"] = cyan["board_provider"]
        phoenix["functions"] = supported
        self.assertTrue(any("functions" in e for e in check()))
        phoenix["board_provider"] = "none"
        phoenix["functions"] = []
        cyan["pci_ids"][1]["board_features"] = True
        self.assertTrue(any("board_features" in e for e in check()))

    def test_board_features_cannot_move_to_another_pci_id(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = json.loads(manifest.read_text(encoding="utf-8"))
        rows = {r["device"]: r for r in data["families"][0]["pci_ids"]}
        rows["13FE"]["board_features"] = False
        rows["13FC"]["board_features"] = True
        manifest.write_text(json.dumps(data), encoding="utf-8")
        errors = fmc.check_repo(self.tmp, check_hardcoded=False)
        for device in ("13FE", "13FC"):
            self.assertTrue(any(f"1002:{device} board_features disagrees with device_profile.h" in e
                                for e in errors), errors)

    def test_platform_kind_matches_board_features_in_every_profile(self) -> None:
        header = self.tmp / "driver/kmd/device_profile.h"
        original = header.read_text(encoding="utf-8")
        for device, platform, route, replacement in (
            ("13FE", "BC250", "DIRECT_DCN", "GENERIC_AMD"),
            ("13FC", "PS5_OBERON", "EXTERNAL_BRIDGE", "BC250"),
            ("15BF", "GENERIC_AMD", "DIRECT_DCN", "BC250"),
        ):
            with self.subTest(device=device, route=route):
                old = f"BC250_PLATFORM_{platform}, BC250_DISPLAY_{route}"
                new = f"BC250_PLATFORM_{replacement}, BC250_DISPLAY_{route}"
                changed = original.replace(old, new, 1)
                self.assertNotEqual(changed, original)
                header.write_text(changed, encoding="utf-8")
                errors = fmc.check_repo(self.tmp, check_hardcoded=False)
                self.assertTrue(any(f"1002:{device} board_features disagrees with device_profile.h" in e
                                    for e in errors), errors)

    def test_driver_reply_must_agree_with_the_manifest(self) -> None:
        import struct
        path = self.tmp / "caps.bin"
        def check(flags: int, provider: int = 1, abi: int = 5, size: int = 1312) -> list[str]:
            path.write_bytes(struct.pack("<8I", 0x30353242, 33, 0, 0, abi, provider, flags, 0).ljust(size, b"\0"))
            return fmc.check_repo(self.tmp, check_hardcoded=False, board_caps=path)
        self.assertEqual(check(31), [])
        for bit in (1, 2, 4, 8, 16, 32):
            self.assertTrue(check(31 ^ bit))
        self.assertTrue(check(31, provider=0))
        self.assertTrue(check(31, abi=4))
        self.assertTrue(check(31, size=1280))
        self.assertTrue(check(31, size=1313))

    def test_boolean_schema_true_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = json.loads(manifest.read_text(encoding="utf-8"))
        data["schema"] = True
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("schema" in e for e in errs), errs)

    def test_unlisted_pci_in_release_inf_fails(self) -> None:
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        txt = inf.read_text(encoding="utf-8")
        txt = txt.replace(
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
            "%DeviceNamePhoenix% = Bc250_Install, PCI\\VEN_1002&DEV_15BF",
        )
        inf.write_text(txt, encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("1002:15BF" in e for e in errs), errs)

    def test_duplicate_pci_in_release_inf_fails(self) -> None:
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        txt = inf.read_text(encoding="utf-8")
        txt = txt.replace(
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
        )
        inf.write_text(txt, encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("duplicate PCI ID" in e and "1002:13FB" in e for e in errs), errs)

    def test_non_models_section_named_by_manufacturer_is_parsed(self) -> None:
        import re
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        txt = inf.read_text(encoding="utf-8")
        txt = re.sub(r"=\s*Models\s*,", "= CustomSection,", txt)
        txt = re.sub(r"\[Models\.", "[CustomSection.", txt)
        self.assertIn("[CustomSection.", txt)
        self.assertNotIn("[Models.", txt)
        txt = txt.replace(
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
            "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
            "%DeviceNamePhoenix% = Bc250_Install, PCI\\VEN_1002&DEV_15BF",
        )
        inf.write_text(txt, encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("1002:15BF" in e for e in errs), errs)

    def test_zero_ip_version_macro_in_device_profile_fails(self) -> None:
        hdr = self.tmp / "driver/kmd/device_profile.h"
        txt = hdr.read_text(encoding="utf-8")
        replaced = txt.replace("BC250_IP_VERSION(10, 1, 3)", "BC250_IP_VERSION(0, 0, 0)", 1)
        self.assertNotEqual(txt, replaced)
        hdr.write_text(replaced, encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("GcVersion == 0" in e for e in errs), errs)

    def _before_phoenix(self, manifest: Path) -> dict:
        # These tests supply their own Phoenix row. A duplicate would mask the intended error.
        data = json.loads(manifest.read_text(encoding="utf-8"))
        phoenix, = [f for f in data["families"] if f["id"] == "phoenix"]
        self.assertEqual(phoenix["status"], "release")
        data["families"].remove(phoenix)
        return data

    def test_phoenix_subsystem_mismatch_in_inf_fails(self) -> None:
        inf = self.tmp / "driver/phoenix/inf/bc250kmd_phoenix.inf"
        txt = inf.read_text(encoding="utf-8")
        replaced = txt.replace("SUBSYS_381217AA&REV_04", "SUBSYS_380317AA&REV_04", 1)
        self.assertNotEqual(txt, replaced)
        inf.write_text(replaced, encoding="utf-8")
        errs = fmc.check_repo(self.tmp, check_hardcoded=False)
        self.assertTrue(any("1002:15BF:380317AA:04" in e for e in errs), errs)
        self.assertTrue(any("1002:15BF:381217AA:04" in e for e in errs), errs)

    def test_phoenix_revision_mismatch_in_inf_fails(self) -> None:
        inf = self.tmp / "driver/phoenix/inf/bc250kmd_phoenix.inf"
        txt = inf.read_text(encoding="utf-8")
        replaced = txt.replace("SUBSYS_381217AA&REV_04", "SUBSYS_381217AA&REV_05", 1)
        self.assertNotEqual(txt, replaced)
        inf.write_text(replaced, encoding="utf-8")
        errs = fmc.check_repo(self.tmp, check_hardcoded=False)
        self.assertTrue(any("1002:15BF:381217AA:05" in e for e in errs), errs)

    def test_phoenix_bare_dev_id_without_subsys_rev_fails(self) -> None:
        inf = self.tmp / "driver/phoenix/inf/bc250kmd_phoenix.inf"
        txt = inf.read_text(encoding="utf-8")
        replaced = txt.replace("DEV_15BF&SUBSYS_381217AA&REV_04", "DEV_15BF", 1)
        self.assertNotEqual(txt, replaced)
        inf.write_text(replaced, encoding="utf-8")
        errs = fmc.check_repo(self.tmp, check_hardcoded=False)
        self.assertTrue(any("1002:15BF" in e for e in errs), errs)

    def test_manifest_partial_subsystem_or_revision_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        original = manifest.read_text(encoding="utf-8")
        for drop in ("revision", "subsystem"):
            with self.subTest(drop=drop):
                data = json.loads(original)
                phoenix, = [f for f in data["families"] if f["id"] == "phoenix"]
                del phoenix["pci_ids"][0][drop]
                manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
                errs = fmc.check_repo(self.tmp, check_hardcoded=False)
                self.assertTrue(any("both subsystem and revision" in e for e in errs), errs)

    def test_second_release_inf_missing_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = self._before_phoenix(manifest)
        data["families"].append(
            {
                "id": "phoenix",
                "name": "AMD Phoenix",
                "inf": "driver/kmd/nagiphx.inf",
                "status": "release",
                "board_provider": "none",
                "functions": [],
                "pci_ids": [
                    {
                        "vendor": "1002",
                        "device": "15BF",
                        "model": "DeviceNamePhoenix",
                        "name": "AMD Radeon 780M",
                        "board_features": False,
                    }
                ],
            }
        )
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("missing INF" in e and "nagiphx.inf" in e for e in errs), errs)

    def test_lab_only_pci_leaked_into_release_inf_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = self._before_phoenix(manifest)
        data["families"].append(
            {
                "id": "phoenix",
                "name": "AMD Phoenix",
                "inf": "driver/kmd/bc250kmd.inf",
                "status": "lab-only",
                "board_provider": "none",
                "functions": [],
                "pci_ids": [
                    {
                        "vendor": "1002",
                        "device": "15BF",
                        "model": "DeviceNamePhoenix",
                        "name": "AMD Radeon 780M",
                        "board_features": False,
                    }
                ],
            }
        )
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        inf.write_text(
            inf.read_text(encoding="utf-8").replace(
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
                "%DeviceNamePhoenix% = Bc250_Install, PCI\\VEN_1002&DEV_15BF",
            ),
            encoding="utf-8",
        )
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("1002:15BF" in e for e in errs), errs)

    def test_release_pci_missing_from_device_profile_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = self._before_phoenix(manifest)
        data["families"][0]["pci_ids"].append(
            {
                "vendor": "1002",
                "device": "744C",
                "model": "DeviceNameSynth",
                "name": "AMD Synthetic GPU",
                "board_features": False,
            }
        )
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        inf.write_text(
            inf.read_text(encoding="utf-8").replace(
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
                "%DeviceNameSynth% = Bc250_Install, PCI\\VEN_1002&DEV_744C",
            ),
            encoding="utf-8",
        )
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("device_profile.h" in e and "1002:744C" in e for e in errs), errs)

    def test_lab_only_profile_with_nonzero_gc_not_counted_for_release(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = self._before_phoenix(manifest)
        data["families"][0]["pci_ids"].append(
            {
                "vendor": "1002",
                "device": "744C",
                "model": "DeviceNameSynth",
                "name": "AMD Synthetic GPU",
                "board_features": False,
            }
        )
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        inf = self.tmp / "driver/kmd/bc250kmd.inf"
        inf.write_text(
            inf.read_text(encoding="utf-8").replace(
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB",
                "%DeviceNameOberon% = Bc250_Install, PCI\\VEN_1002&DEV_13FB\n"
                "%DeviceNameSynth% = Bc250_Install, PCI\\VEN_1002&DEV_744C",
            ),
            encoding="utf-8",
        )
        prof = self.tmp / "driver/kmd/device_profile.h"
        orig = prof.read_text(encoding="utf-8")
        lab_row = (
            "#ifdef AMDGPU_WDDM_LAB_FLAVOUR\n"
            "    {\n"
            '        BC250_PCI_VENDOR_AMD, 0x744Cu, "Synthetic", NULL,\n'
            "        BC250_IP_VERSION(11, 0, 0), 0u, BC250_DCN_NONE,\n"
            "        0u, 0u, 0u, 0u, 0u,\n"
            "        BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,\n"
            "        BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_NONE,\n"
            "        0u, 0x8000ul\n"
            "    },\n"
            "#endif\n"
            "};"
        )
        self.assertEqual(orig.count("\n};"), 1)
        updated = orig.replace("\n};", "\n" + lab_row, 1)
        prof.write_text(updated, encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("missing profile row" in e and "1002:744C" in e for e in errs), errs)

    def test_board_features_without_board_provider_fails(self) -> None:
        manifest = self.tmp / "driver/families.json"
        data = self._before_phoenix(manifest)
        data["families"].append(
            {
                "id": "phoenix",
                "name": "AMD Phoenix",
                "inf": "driver/kmd/bc250kmd-test-phoenix.inf",
                "status": "lab-only",
                "board_provider": "none",
                "functions": [],
                "pci_ids": [
                    {
                        "vendor": "1002",
                        "device": "15BF",
                        "model": "DeviceNamePhoenix",
                        "name": "AMD Radeon 780M",
                        "board_features": True,
                    }
                ],
            }
        )
        manifest.write_text(json.dumps(data, indent=2), encoding="utf-8")
        errs = fmc.check_repo(self.tmp)
        self.assertTrue(any("board_features=true" in e for e in errs), errs)

    def test_hardcoded_gpu_or_audio_pci_reintroduced_in_tool_fails(self) -> None:
        cases = (
            ("tools/packagecheck/packagecheck.py", "PCI\\VEN_1002&DEV_13FE"),
            ("tools/release/installer/common.ps1", "PCI\\VEN_1002&DEV_13FC"),
            ("tools/win/amdgpu_wddm_control/src/BugReport.cs", "PCI\\VEN_1002&DEV_13FF"),
            ("tools/win/amdgpu_wddm_control/src/Inventory.cs", "0x13FE"),
        )
        for rel, token in cases:
            with self.subTest(file=rel, token=token):
                p = self.tmp / rel
                orig = p.read_text(encoding="utf-8")
                try:
                    p.write_text(orig + f"\n// {token}\n", encoding="utf-8")
                    errs = fmc.check_repo(self.tmp)
                    self.assertTrue(any(rel in e and "hardcoded" in e for e in errs), errs)
                finally:
                    p.write_text(orig, encoding="utf-8")


if __name__ == "__main__":
    unittest.main()
