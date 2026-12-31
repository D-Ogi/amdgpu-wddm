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

# package_contents puts tools/quality on the path, so the real data file is read from one place.
import licence_tags  # noqa: E402

DATA = {
    # The two tables of the data file: the identifiers of this project, and the identifiers of other
    # people. The fixture holds the same split, so that a test reads what the real tool reads.
    "identifier": {"polyform": "PolyForm-Noncommercial-1.0.0", "lgpl": "LGPL-2.1-or-later",
                   "marks": "LicenseRef-Nagi-Marks",
                   "efi_tpm": "PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM"},
    "other_identifier": {"mit": "MIT", "zlib": "Zlib"},
    "repo": {
        "main": {"release_name": "amdgpu-wddm", "ours": "polyform",
                 "area": [{"paths": ["tools/efi/**", "driver/tpm/**"], "ours": "efi_tpm"}]},
        "mesa": {"release_name": "mesa-amdgpu-wddm", "ours": "polyform", "terms_before": "mit"},
        "vkd3d-proton": {"release_name": "vkd3d-proton", "ours": "lgpl", "terms_before": "lgpl"},
    },
}

SOURCES = {
    "repositories": {
        "amdgpu-wddm": {"url": "https://github.com/D-Ogi/amdgpu-wddm"},
        "mesa-amdgpu-wddm": {"url": "https://github.com/D-Ogi/mesa-amdgpu-wddm"},
        "vkd3d-proton": {"url": "https://github.com/D-Ogi/vkd3d-proton"},
    },
    "files": [
        {"path": "payload/kmd/bc250kmd.sys", "source": "out/release/kmd/bc250kmd.sys",
         "built_from": {"repo": "amdgpu-wddm", "commit": "a" * 40,
                        "recipe": "driver/kmd/build.ps1"}},
        {"path": "payload/d3d12/amdgpu_wddm_vkd3d.dll",
         "source": "out/release/engine12/amdgpu_wddm_vkd3d.dll",
         "built_from": {"repo": "vkd3d-proton", "commit": "b" * 40,
                        "recipe": "tools/build/build-umd-d3d12.ps1"}},
        {"path": "payload/d3d12/amdgpu_wddm_vkd3d.dll",
         "source": "out/lab/engine12/amdgpu_wddm_vkd3d.dll",
         "built_from": {"repo": "vkd3d-proton", "commit": "c" * 40,
                        "recipe": "tools/build/build-umd-d3d12.ps1"}},
        # The same engine for x86: the package holds it under another name.
        {"path": "payload/wow64/d3d12/amdgpu_wddm_vkd3d.dll",
         "source": "out/release/engine12-x86/amdgpu_wddm_vkd3d.dll",
         "built_from": {"repo": "vkd3d-proton", "commit": "b" * 40,
                        "recipe": "tools/build/build-umd-d3d12.ps1"}},
        {"path": "payload/efi/bc250-stage.efi", "source": "out/release/efi/bc250-stage.efi",
         "built_from": {"repo": "amdgpu-wddm", "commit": "a" * 40,
                        "recipe": "tools/efi/stage/build.ps1"}},
        {"path": "payload/d3d12/amdgpu_wddm_radv.dll", "source": "out/release/icd/radv.dll",
         "built_from": {"repo": "mesa-amdgpu-wddm", "commit": "e" * 40,
                        "recipe": "tools/build/build-mesa.ps1"}},
        # An upstream tool that this release copies: a source and no build of ours.
        {"path": "payload/tools/vulkaninfo.exe", "source": "scratch/vulkaninfo.exe"},
    ],
}

MANIFEST = {
    "name": "amdgpu-wddm-tester-1.2.3",
    "version": "1.2.3",
    "flavour": "release",
    "built_utc": "2026-12-23T00:00:00Z",
    "recipe": {"repo": "amdgpu-wddm", "commit": "f" * 40},
    "components": [
        {"role": "kmd", "package_path": "payload/kmd/bc250kmd.sys",
         "source_path": "payload/kmd/bc250kmd.sys", "version": "41.1.2.3", "sha256": "00"},
        {"role": "d3d12-engine", "package_path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d.dll",
         "source_path": "payload/d3d12/amdgpu_wddm_vkd3d.dll",
         "version": "41.1.2.3", "sha256": "11"},
        {"role": "d3d12-engine", "package_path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d32.dll",
         "source_path": "payload/wow64/d3d12/amdgpu_wddm_vkd3d.dll",
         "version": "41.1.2.3", "sha256": "12"},
        {"role": "d3d12-icd", "package_path": "payload/kmd/d3d12/amdgpu_wddm_radv.dll",
         "source_path": "payload/d3d12/amdgpu_wddm_radv.dll", "version": "41.1.2.3",
         "sha256": "13"},
        {"role": "efi-stage", "package_path": "payload/efi/bc250-stage.efi",
         "source_path": "payload/efi/bc250-stage.efi", "version": None, "sha256": "14"},
        {"role": "tool", "package_path": "payload/tools/vulkaninfo.exe",
         "source_path": "payload/tools/vulkaninfo.exe", "version": None, "sha256": "15"},
        {"role": "tool", "package_path": "payload/tools/helper.ps1",
         "source_path": "payload/tools/helper.ps1", "version": None, "sha256": "22"},
        {"role": "firmware", "package_path": None,
         "install_path": "DriverStore (bc250kmd.inf)\\cyan_skillfish2_ce.bin",
         "version": None, "sha256": "33"},
    ],
    "files": [
        {"path": "payload/kmd/bc250kmd.sys", "sha256": "00", "size": 1},
        {"path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d.dll", "sha256": "11", "size": 1},
        {"path": "payload/kmd/d3d12/amdgpu_wddm_vkd3d32.dll", "sha256": "12", "size": 1},
        {"path": "payload/kmd/d3d12/amdgpu_wddm_radv.dll", "sha256": "13", "size": 1},
        {"path": "payload/efi/bc250-stage.efi", "sha256": "14", "size": 1},
        {"path": "payload/tools/vulkaninfo.exe", "sha256": "15", "size": 1},
        {"path": "payload/tools/helper.ps1", "sha256": "22", "size": 1},
        {"path": "installer/install.ps1", "sha256": "23", "size": 1},
        {"path": "install.cmd", "sha256": "24", "size": 1},
        {"path": "NOTICE", "sha256": "25", "size": 1},
        {"path": "CONTENTS.md", "sha256": "26", "size": 1},
    ],
    # The setup window of the top folder of the unpacked release, and the settings beside it.
    "setup": {"file": "setup.exe", "sha256": "77", "size": 1,
              "config": {"file": "setup.exe.config", "sha256": "78", "size": 1}},
    "licenses": [
        {"file": "licenses/vkd3d-proton-LGPL-2.1.txt", "repository": "D-Ogi/vkd3d-proton",
         "path": "LICENSE", "ref": "d" * 40, "sha256": "44"},
        # The two documents of this repository that the package carries in licenses/ as well.
        {"file": "licenses/amdgpu-wddm-LICENSE.md", "repository": "amdgpu-wddm",
         "path": "LICENSE.md", "ref": "f" * 40, "sha256": "45"},
        {"file": "licenses/amdgpu-wddm-NOTICE.txt", "repository": "amdgpu-wddm",
         "path": "NOTICE", "ref": "f" * 40, "sha256": "46"},
    ],
    "sources": {"kmd": "amdgpu-wddm at the release commit"},
}

# The document names a payload file as the real document does: the path under payload/, with
# backslashes. A row of the firmware names the file alone, because the installer downloads it.
THIRD_PARTY = ("# Third-party components\n\n"
               "| `tools\\vulkaninfo.exe` | the Vulkan tool of LunarG | Apache-2.0 |\n"
               "| `cyan_skillfish2_ce.bin` | AMD firmware | LICENSE.amdgpu |\n")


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
    (files / "THIRD-PARTY.md").write_text(THIRD_PARTY, encoding="utf-8")
    # The top folder of the unpacked release, beside files/: what a reader starts.
    for record in (said.get("setup") or {}, (said.get("setup") or {}).get("config") or {}):
        if record.get("file"):
            (root / record["file"]).write_bytes(b"x")
    return files


def table(manifest: dict = None, sources: dict = None, data: dict = None) -> tuple:
    return pc.document(sources or SOURCES, manifest or MANIFEST, data or DATA, "release")


class TheTable(unittest.TestCase):
    def test_each_file_of_the_package_has_a_row_with_its_licence_and_its_source(self):
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text, problems = table()
            self.assertEqual(problems, [])
            self.assertIn("| `payload/kmd/bc250kmd.sys` | kmd | 41.1.2.3 | "
                          "PolyForm-Noncommercial-1.0.0 | `amdgpu-wddm` `aaaaaaaaaaaa` |", text)
            self.assertIn("LGPL-2.1-or-later", text)
            self.assertIn("<https://github.com/D-Ogi/vkd3d-proton>", text)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            self.assertEqual(pc.check(files, files / "CONTENTS.md"), [])

    def test_the_lab_build_of_the_same_file_is_not_the_source_of_a_release_package(self):
        text, _ = table()
        self.assertIn("b" * 40, text)
        self.assertNotIn("c" * 40, text)

    def test_a_file_that_the_installer_downloads_has_a_row_and_needs_no_file(self):
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text, _ = table()
            self.assertIn("cyan_skillfish2_ce.bin` | firmware (downloaded)", text)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            self.assertEqual(pc.check(files, files / "CONTENTS.md"), [])

    def test_a_file_that_the_package_renames_keeps_the_source_it_was_built_from(self):
        """The x86 engine is the same build under another name, and its row says so."""
        text, problems = table()
        self.assertEqual(problems, [])
        row = next(line for line in text.splitlines() if "amdgpu_wddm_vkd3d32.dll" in line)
        self.assertIn("`vkd3d-proton` `bbbbbbbbbbbb`", row)
        self.assertIn("LGPL-2.1-or-later", row)

    def test_the_loader_carries_the_additional_terms_with_the_project_licence(self):
        text, _ = table()
        row = next(line for line in text.splitlines() if "bc250-stage.efi" in line)
        self.assertIn("PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM", row)

    def test_every_file_of_the_package_has_a_row_and_not_only_the_components(self):
        text, _ = table()
        for path in ("installer/install.ps1", "install.cmd", "NOTICE", "CONTENTS.md"):
            self.assertIn(f"| `{path}` |", text, path)

    def test_a_file_of_another_project_gets_no_licence_of_this_project(self):
        text, _ = table()
        for name in ("vulkaninfo.exe", "cyan_skillfish2_ce.bin"):
            row = next(line for line in text.splitlines() if name in line)
            self.assertIn(pc.FOREIGN, row, row)
            self.assertNotIn("PolyForm", row, row)

    def test_a_fork_built_before_its_change_of_terms_keeps_the_terms_it_stated_then(self):
        text, _ = table()
        row = next(line for line in text.splitlines() if "amdgpu_wddm_radv.dll" in line)
        self.assertIn("| MIT |", row, row)
        self.assertNotIn("PolyForm", row, row)

    def test_a_fork_that_carries_its_notice_at_that_commit_has_the_new_terms(self):
        said = json.loads(json.dumps(MANIFEST))
        said["licenses"].append({"file": "licenses/mesa-amdgpu-wddm-NOTICE.txt",
                                 "repository": "D-Ogi/mesa-amdgpu-wddm", "path": "NOTICE",
                                 "ref": "e" * 40, "sha256": "45"})
        text, _ = table(said)
        row = next(line for line in text.splitlines() if "amdgpu_wddm_radv.dll" in line)
        self.assertIn("PolyForm-Noncommercial-1.0.0", row, row)

    def test_the_table_names_the_setup_window_of_the_top_folder(self):
        """A reader starts setup.exe, and the table of the package must say what it is.

        The window and the settings beside it lie in the top folder of the unpacked release, which
        is outside the folder that manifest.json describes, so the table passed over both.
        """
        text, problems = table()
        self.assertEqual(problems, [])
        self.assertIn("| `../setup.exe` | the setup window of this release | 1.2.3 |", text)
        self.assertIn("| `../setup.exe.config` | the settings of the setup window | 1.2.3 |", text)
        self.assertIn("A path that begins with `../`", text)

    def test_a_release_without_a_settings_file_names_the_window_alone(self):
        said = json.loads(json.dumps(MANIFEST))
        said["setup"].pop("config")
        text, problems = table(said)
        self.assertEqual(problems, [])
        self.assertIn("| `../setup.exe` |", text)
        self.assertNotIn("setup.exe.config", text)

    def test_every_row_of_the_table_names_a_version(self):
        """A dash in the version column said nothing: such a file goes out with the package."""
        text, problems = table()
        self.assertEqual(problems, [])
        rows = [line for line in text.splitlines() if line.startswith("| `")]
        dashes = [line for line in rows if line.split("|")[3].strip() == "-"]
        self.assertEqual(dashes, [], "a row of the table has no version")
        self.assertTrue(any("| 1.2.3 |" in line for line in rows))

    def test_the_licence_table_names_the_two_documents_of_this_repository(self):
        text, problems = table()
        self.assertEqual(problems, [])
        self.assertIn("| `licenses/amdgpu-wddm-LICENSE.md` | `amdgpu-wddm` `LICENSE.md` |", text)
        self.assertIn("| `licenses/amdgpu-wddm-NOTICE.txt` | `amdgpu-wddm` `NOTICE` |", text)

    def test_a_file_of_the_package_that_no_record_names_stops_the_build(self):
        said = json.loads(json.dumps(MANIFEST))
        said["files"].append({"path": "payload/mystery/thing.bin", "sha256": "99", "size": 1})
        text, problems = table(said)
        self.assertTrue(any("thing.bin" in problem for problem in problems), problems)

    def test_write_makes_no_document_when_a_file_has_no_known_source(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            said = json.loads(json.dumps(MANIFEST))
            said["files"].append({"path": "payload/mystery/thing.bin", "sha256": "99", "size": 1})
            files = a_package(root, said)
            (root / "sources.json").write_text(json.dumps(SOURCES), encoding="utf-8")
            (root / "data.toml").write_text(_toml(DATA), encoding="utf-8")
            code = pc.main(["write", "--package", str(files),
                            "--sources", str(root / "sources.json"),
                            "--data", str(root / "data.toml")])
            self.assertEqual(code, 1)
            self.assertEqual((files / "CONTENTS.md").read_bytes(), b"x")


def _toml(data: dict) -> str:
    """The licence data as a file, so that a test can run the tool itself."""
    lines = ["[identifier]"]
    for name, value in data["identifier"].items():
        lines.append(f'{name} = "{value}"')
    lines.append("[other_identifier]")
    for name, value in data.get("other_identifier", {}).items():
        lines.append(f'{name} = "{value}"')
    for name, entry in data["repo"].items():
        lines.append(f"[repo.{name}]")
        for key, value in entry.items():
            if key == "area":
                continue
            lines.append(f'{key} = "{value}"')
        for area in entry.get("area", []):
            lines.append(f"[[repo.{name}.area]]")
            lines.append("paths = [" + ", ".join(f'"{p}"' for p in area["paths"]) + "]")
            lines.append(f'ours = "{area["ours"]}"')
    return "\n".join(lines) + "\n"


class TheTermsOfEachFork(unittest.TestCase):
    """A package built before a fork stated the new terms, for every fork of the data file.

    The row of such a file says the terms that the fork stated then, and the data file holds that
    identifier under a key. The keys do not stand in one table: the terms of a fork can be a licence
    that this project also uses now. This test asks the question for every fork, so that no key of
    the data file is read from one table alone.
    """

    def forks(self) -> list[tuple[str, dict]]:
        data = licence_tags.load_data(licence_tags.DATA)
        main_name = data["repo"]["main"].get("release_name", "main")
        return [(name, entry) for name, entry in data["repo"].items()
                if entry.get("release_name", name) != main_name and "terms_before" in entry]

    def test_each_fork_of_the_data_file_gives_the_terms_it_stated_then(self):
        data = licence_tags.load_data(licence_tags.DATA)
        every = {**data.get("identifier", {}), **data.get("other_identifier", {})}
        forks = self.forks()
        self.assertEqual(len(forks), 5, "the data file describes the five forks of this project")
        for name, entry in forks:
            with self.subTest(fork=name):
                licence, problem = pc.licence_of(
                    data, {"licenses": []}, entry.get("release_name", name), "a" * 40,
                    "tools/build/build-umd-d3d12.ps1", "payload/d3d12/engine.dll")
                self.assertEqual(problem, "")
                self.assertEqual(licence, every[entry["terms_before"]])
                self.assertNotIn("PolyForm", licence,
                                 f"{name}: the terms before the change are not the terms of today")

    def test_a_key_that_no_table_holds_says_so(self):
        data = licence_tags.load_data(licence_tags.DATA)
        with self.assertRaises(KeyError) as caught:
            pc.prior_identifier(data, "no_such_licence")
        self.assertIn("no_such_licence", str(caught.exception))
        self.assertIn("other_identifier", str(caught.exception))


class TheNameOfAFileInTheThirdPartyDocument(unittest.TestCase):
    """The document of other projects names a payload file by one rule, which both checks read.

    The document names `tools\\vulkaninfo.exe`, not `vulkaninfo.exe`: the directory is part of the
    name, because two files of the payload can have the same name. The test reads the document of
    this repository and the file list that the release records, so it asks the question of the real
    names and not of a fixture.
    """

    def repository(self) -> Path:
        return Path(__file__).resolve().parent.parent.parent

    def test_the_document_of_this_repository_names_every_file_of_the_record(self):
        repo = self.repository()
        sources = json.loads((repo / "tools/release/release-sources.json")
                             .read_text(encoding="utf-8"))
        paths = sorted({str(entry.get("path", "")) for entry in sources.get("files", [])
                        if str(entry.get("path", "")).startswith("payload/")})
        self.assertGreater(len(paths), 40, "the record names the files of the payload")
        with tempfile.TemporaryDirectory() as temp:
            package = Path(temp)
            (package / "THIRD-PARTY.md").write_bytes(
                (repo / "docs/testing/THIRD-PARTY.md").read_bytes())
            missing = [path for path in paths if not pc.third_party_names(package, path)]
            self.assertEqual(missing, [], "THIRD-PARTY.md names no row for these files")

    def test_a_file_of_another_project_is_found_by_the_path_of_its_source(self):
        """The three files of other projects of the release, as the package holds them."""
        repo = self.repository()
        with tempfile.TemporaryDirectory() as temp:
            package = Path(temp)
            (package / "THIRD-PARTY.md").write_bytes(
                (repo / "docs/testing/THIRD-PARTY.md").read_bytes())
            for package_path, source in (
                    ("payload/kmd/tools/vulkaninfo.exe", "payload/tools/vulkaninfo.exe"),
                    ("payload/redist/vc_redist.x64.exe", "payload/redist/vc_redist.x64.exe"),
                    ("payload/redist/VulkanRT-X64-1.4.363.0-Installer.exe",
                     "payload/redist/VulkanRT-X64-1.4.363.0-Installer.exe")):
                with self.subTest(file=package_path):
                    self.assertTrue(pc.third_party_names(package, package_path, source))
            self.assertFalse(pc.third_party_names(package, "payload/tools/no-such-tool.exe"))


class TheCheck(unittest.TestCase):
    def one(self, change) -> list[str]:
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp))
            text, _ = table()
            text = change(text, files)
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

    def test_a_document_of_the_package_without_a_row_fails(self):
        def change(text, files):
            return "\n".join(line for line in text.splitlines()
                             if "| `NOTICE` |" not in line) + "\n"
        out = self.one(change)
        self.assertTrue(any("NOTICE of this package has no row" in problem for problem in out), out)

    def test_two_rows_for_the_same_file_fail(self):
        def change(text, files):
            row = next(line for line in text.splitlines() if "payload/tools/helper.ps1" in line)
            return text.replace(row, row + "\n" + row, 1)
        out = self.one(change)
        self.assertTrue(any("more than one row" in problem for problem in out), out)

    def test_a_setup_window_that_the_top_folder_does_not_hold_fails(self):
        def change(text, files):
            (files.parent / "setup.exe").unlink()
            return text
        out = self.one(change)
        self.assertTrue(any("../setup.exe" in problem and "does not hold" in problem
                            for problem in out), out)

    def test_a_row_of_the_top_folder_that_the_manifest_does_not_name_fails(self):
        def change(text, files):
            row = next(line for line in text.splitlines() if "`../setup.exe`" in line)
            return text.replace(row, row.replace("setup.exe", "other.exe") + "\n" + row, 1)
        out = self.one(change)
        self.assertTrue(any("other.exe" in problem for problem in out), out)

    def test_a_row_with_the_role_of_another_file_fails(self):
        """The path was the whole identity of a row, so the other cells could say anything."""
        def change(text, files):
            row = next(line for line in text.splitlines() if "payload/tools/helper.ps1" in line)
            return text.replace(row, row.replace("| tool |", "| kmd |"), 1)
        out = self.one(change)
        self.assertTrue(any("says the role is" in problem for problem in out), out)

    def test_a_row_with_another_version_fails(self):
        def change(text, files):
            row = next(line for line in text.splitlines() if "payload/kmd/bc250kmd.sys" in line)
            return text.replace(row, row.replace("41.1.2.3", "41.9.9.9"), 1)
        out = self.one(change)
        self.assertTrue(any("says the version is" in problem for problem in out), out)

    def test_a_row_that_names_the_commit_of_another_repository_fails(self):
        """Both the repository and the commit are known to the document, but not together."""
        def change(text, files):
            row = next(line for line in text.splitlines()
                       if "payload/kmd/d3d12/amdgpu_wddm_radv.dll" in line)
            said = row.replace("`" + "e" * 12 + "`", "`" + "b" * 12 + "`")
            return text.replace(row, said, 1)
        out = self.one(change)
        self.assertTrue(any("names that repository at that commit" in problem
                            for problem in out), out)

    def test_a_row_that_says_a_file_of_the_package_is_downloaded_fails(self):
        def change(text, files):
            row = next(line for line in text.splitlines() if "payload/tools/helper.ps1" in line)
            return text.replace(row, row.replace("| tool |", "| tool (downloaded) |"), 1)
        out = self.one(change)
        self.assertTrue(any("says the role is" in problem for problem in out), out)

    def test_a_row_that_hides_a_download_of_the_manifest_fails(self):
        """manifest.json holds no file for such a row, and the role of the row must say why."""
        def change(text, files):
            row = next(line for line in text.splitlines() if "(downloaded)" in line)
            return text.replace(row, row.replace(" (downloaded)", ""), 1)
        out = self.one(change)
        self.assertTrue(any("says the role is" in problem and "(downloaded)" in problem
                            for problem in out), out)

    def test_a_licence_text_of_the_manifest_without_a_row_fails(self):
        def change(text, files):
            return "\n".join(line for line in text.splitlines()
                             if "licenses/amdgpu-wddm-NOTICE.txt" not in line) + "\n"
        out = self.one(change)
        self.assertTrue(any("names no source of it" in problem for problem in out), out)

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

    def test_a_link_of_a_licence_document_that_answers_nothing_fails(self):
        def change(text, files):
            (files / "LICENSE.md").write_text(
                "# License\n\nThe additional terms are [LICENSE-EFI-TPM.md](LICENSE-EFI-TPM.md).\n",
                encoding="utf-8")
            return text
        out = self.one(change)
        self.assertTrue(any("answers nothing" in problem for problem in out), out)

    def test_a_link_of_a_licence_document_that_answers_passes(self):
        def change(text, files):
            (files / "LICENSE.md").write_text(
                "# License\n\nThe notices are [NOTICE](NOTICE).\n", encoding="utf-8")
            return text
        out = self.one(change)
        self.assertEqual([p for p in out if "answers nothing" in p], [])

    def test_a_file_of_another_project_that_third_party_does_not_name_fails(self):
        def change(text, files):
            (files / "THIRD-PARTY.md").write_text("# Third-party components\n", encoding="utf-8")
            return text
        out = self.one(change)
        self.assertTrue(any("THIRD-PARTY.md of the package has no row" in problem
                            for problem in out), out)

    def test_a_repo_copied_release_inf_without_build_record_gets_project_licence(self):
        said = json.loads(json.dumps(MANIFEST))
        said["components"].append({
            "role": "kmd",
            "package_path": "payload/kmd/bc250kmd_phoenix.inf",
            "source_path": "payload/kmd/bc250kmd_phoenix.inf",
            "version": None,
            "sha256": "27",
        })
        said["files"].append({
            "path": "payload/kmd/bc250kmd_phoenix.inf",
            "sha256": "27",
            "size": 1,
        })
        with tempfile.TemporaryDirectory() as temp:
            files = a_package(Path(temp), said)
            text, problems = table(said)
            self.assertEqual(problems, [])
            row = next(line for line in text.splitlines()
                       if "payload/kmd/bc250kmd_phoenix.inf" in line)
            self.assertIn("PolyForm-Noncommercial-1.0.0", row)
            self.assertIn("`amdgpu-wddm` `" + "f" * 12 + "`", row)
            (files / "CONTENTS.md").write_text(text, encoding="utf-8")
            self.assertEqual(pc.check(files, files / "CONTENTS.md"), [])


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
