# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the package table.

Each test builds a small package on disk, with the files, the manifest and the licence texts that a
real package has, writes the table into it and reads it back. The check makes no network request,
so a test needs none either.
"""

import json
import os
import tempfile
import unittest
import zipfile
from pathlib import Path

import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import package_contents as pc  # noqa: E402

DATA = {
    "identifier": {"polyform": "PolyForm-Noncommercial-1.0.0", "lgpl": "LGPL-2.1-or-later"},
    "repo": {
        "main": {"release_name": "amdgpu-wddm", "ours": "polyform"},
        "vkd3d-proton": {"release_name": "vkd3d-proton", "ours": "lgpl"},
    },
}

SOURCES = {
    "repositories": {
        "amdgpu-wddm": {"url": "https://github.com/D-Ogi/amdgpu-wddm"},
        "vkd3d-proton": {"url": "https://github.com/D-Ogi/vkd3d-proton"},
    },
    "files": [
        {"path": "payload/kmd/bc250kmd.sys", "source": "out/release/kmd/bc250kmd.sys",
         "built_from": {"repo": "amdgpu-wddm", "commit": "a" * 40}},
        {"path": "payload/d3d12/amdgpu_wddm_vkd3d.dll",
         "source": "out/release/engine12/amdgpu_wddm_vkd3d.dll",
         "built_from": {"repo": "vkd3d-proton", "commit": "b" * 40}},
        {"path": "payload/d3d12/amdgpu_wddm_vkd3d.dll",
         "source": "out/lab/engine12/amdgpu_wddm_vkd3d.dll",
         "built_from": {"repo": "vkd3d-proton", "commit": "c" * 40}},
    ],
}

MANIFEST = {
    "name": "amdgpu-wddm-tester-1.2.3",
    "version": "1.2.3",
    "flavour": "release",
    "built_utc": "2026-12-23T00:00:00Z",
    "components": [
        {"role": "kmd", "package_path": "payload/kmd/bc250kmd.sys", "version": "41.1.2.3",
         "sha256": "00"},
        {"role": "d3d12-engine", "package_path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d.dll",
         "version": "41.1.2.3", "sha256": "11"},
        {"role": "tool", "package_path": "payload/tools/helper.ps1", "version": None,
         "sha256": "22"},
        {"role": "firmware", "package_path": None,
         "install_path": "DriverStore (bc250kmd.inf)\\cyan_skillfish2_ce.bin",
         "version": None, "sha256": "33"},
    ],
    "files": [
        {"path": "payload/kmd/bc250kmd.sys", "sha256": "00", "size": 1},
        {"path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d.dll", "sha256": "11", "size": 1},
        {"path": "payload/tools/helper.ps1", "sha256": "22", "size": 1},
    ],
    "licenses": [
        {"file": "licenses/vkd3d-proton-LGPL-2.1.txt", "repository": "D-Ogi/vkd3d-proton",
         "path": "LICENSE", "ref": "d" * 40, "sha256": "44"},
    ],
    "sources": {"kmd": "amdgpu-wddm at the release commit"},
}


def a_package(root: Path, manifest: dict = None) -> Path:
    """The files folder of a package: the payload, the manifest, the licence texts, the list."""
    files = root / "files"
    said = json.loads(json.dumps(manifest or MANIFEST))
    for entry in said["files"]:
        path = files / entry["path"]
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"x")
    (files / "licenses").mkdir(parents=True, exist_ok=True)
    for entry in said["licenses"]:
        (files / entry["file"]).write_text("a licence text\n", encoding="utf-8")
    (files / "manifest.json").write_text(json.dumps(said), encoding="utf-8")
    (files / "THIRD-PARTY.md").write_text(
        "# Third-party components\n\n| `helper.ps1` | a script of this project |\n",
        encoding="utf-8")
    return files


class TheTable(unittest.TestCase):
    def test_each_file_of_the_package_has_a_row_with_its_licence_and_its_source(self):
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text = pc.document(SOURCES, MANIFEST, DATA, "release")
            self.assertIn("| `payload/kmd/bc250kmd.sys` | kmd | 41.1.2.3 | "
                          "PolyForm-Noncommercial-1.0.0 | `amdgpu-wddm` `aaaaaaaaaaaa` |", text)
            self.assertIn("LGPL-2.1-or-later", text)
            self.assertIn("<https://github.com/D-Ogi/vkd3d-proton>", text)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            self.assertEqual(pc.check(files, files / "CONTENTS.md"), [])

    def test_the_lab_build_of_the_same_file_is_not_the_source_of_a_release_package(self):
        text = pc.document(SOURCES, MANIFEST, DATA, "release")
        self.assertIn("b" * 40, text)
        self.assertNotIn("c" * 40, text)

    def test_a_file_that_the_installer_downloads_has_a_row_and_needs_no_file(self):
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text = pc.document(SOURCES, MANIFEST, DATA, "release")
            self.assertIn("cyan_skillfish2_ce.bin` (downloaded)", text)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            self.assertEqual(pc.check(files, files / "CONTENTS.md"), [])


class TheCheck(unittest.TestCase):
    def one(self, change) -> list[str]:
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text = change(pc.document(SOURCES, MANIFEST, DATA, "release"), files)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            return pc.check(files, files / "CONTENTS.md")

    def test_a_row_for_a_file_that_the_package_does_not_hold_fails(self):
        def change(text, files):
            row = next(line for line in text.splitlines() if "payload/tools/helper.ps1" in line)
            return text.replace(row, row.replace("helper.ps1", "gone.ps1") + "\n" + row, 1)
        out = self.one(change)
        self.assertTrue(any("gone.ps1" in problem for problem in out), out)

    def test_a_file_of_the_package_without_a_row_fails(self):
        def change(text, files):
            return "\n".join(line for line in text.splitlines()
                             if "payload/tools/helper.ps1" not in line) + "\n"
        out = self.one(change)
        self.assertTrue(any("has no row" in problem for problem in out), out)

    def test_a_licence_text_that_the_package_does_not_hold_fails(self):
        def change(text, files):
            (files / "licenses" / "vkd3d-proton-LGPL-2.1.txt").unlink()
            return text
        out = self.one(change)
        self.assertTrue(any("is not in the package" in problem for problem in out), out)

    def test_a_commit_that_no_repository_of_the_document_names_fails(self):
        def change(text, files):
            return text.replace("`aaaaaaaaaaaa`", "`9999999999ff`", 1)
        out = self.one(change)
        self.assertTrue(any("9999999999ff" in problem for problem in out), out)

    def test_a_file_without_a_build_record_and_without_a_record_in_the_package_fails(self):
        def change(text, files):
            (files / "THIRD-PARTY.md").write_text("# Third-party components\n", encoding="utf-8")
            said = json.loads((files / "manifest.json").read_text(encoding="utf-8"))
            said["files"] = [entry for entry in said["files"]
                             if entry["path"] != "payload/tools/helper.ps1"]
            (files / "manifest.json").write_text(json.dumps(said), encoding="utf-8")
            return text
        out = self.one(change)
        self.assertTrue(any("records the file neither" in problem for problem in out), out)


class AFinishedPackage(unittest.TestCase):
    """The check on a package that a release built, unpacked from its zip.

    BC250_TEST_PACKAGE_ZIP names the zip. Without it the test is skipped, because a gate run holds
    no package of a release: the tests above keep the rule, and build-release.ps1 runs this same
    check on every package that it writes.
    """

    def test_every_link_of_the_table_of_a_finished_package(self):
        name = os.environ.get("BC250_TEST_PACKAGE_ZIP", "")
        if not name or not Path(name).is_file():
            self.skipTest("BC250_TEST_PACKAGE_ZIP names no zip of a package")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            with zipfile.ZipFile(name) as archive:
                archive.extractall(root)
            found = [path for path in root.rglob("manifest.json") if path.parent.name == "files"]
            self.assertEqual(len(found), 1, f"one files/manifest.json, found {len(found)}")
            package = found[0].parent
            self.assertTrue((package / "CONTENTS.md").is_file(),
                            "the package holds no CONTENTS.md")
            self.assertEqual(pc.check(package, package / "CONTENTS.md"), [])


if __name__ == "__main__":
    unittest.main()
