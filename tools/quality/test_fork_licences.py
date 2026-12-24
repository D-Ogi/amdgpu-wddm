# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the licence gate of the forks.

Each test builds a small repository, a build record that names a commit of it, and a classification
that names a commit. The check of the fork itself is the subject of test_licence_tags.py, so these
tests give it a reader that says yes and look at what this step does before it.
"""

import io
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import fork_licences as fl  # noqa: E402
import licence_tags as lt  # noqa: E402

REPO = Path(__file__).resolve().parent.parent.parent


def commit(tree: Path, name: str, text: str) -> str:
    path = tree / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    subprocess.run(("git", "-C", str(tree), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(tree), "-c", "user.name=Test", "-c",
                    "user.email=test@example.com", "-c", "commit.gpgsign=false",
                    "commit", "-q", "-m", name), check=True, stdout=subprocess.DEVNULL)
    return subprocess.run(("git", "-C", str(tree), "rev-parse", "HEAD"),
                          capture_output=True, text=True, check=True).stdout.strip()


def add_submodule(outer: Path, inner: Path, where: str) -> None:
    subprocess.run(("git", "-c", "protocol.file.allow=always", "-C", str(outer), "submodule",
                    "add", "-q", str(inner), where), check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(outer), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(outer), "-c", "user.name=Test", "-c",
                    "user.email=test@example.com", "-c", "commit.gpgsign=false",
                    "commit", "-q", "-m", "add the submodule"), check=True,
                   stdout=subprocess.DEVNULL)


class Fork:
    """A checkout of a fork, a build record that names one of its commits, and a classification."""

    def __init__(self, temp: str):
        self.root = Path(temp)
        self.tree = self.root / "trees" / "dxvk"
        self.tree.mkdir(parents=True)
        subprocess.run(("git", "-C", str(self.tree), "init", "-q"), check=True)
        # The line endings of the fixture stay as written, so that a change by hand is the only
        # change that the status of this repository can show.
        subprocess.run(("git", "-C", str(self.tree), "config", "core.autocrlf", "false"), check=True)
        self.first = commit(self.tree, "src/main.cpp", "// a file of the author\n")
        self.sources = self.root / "selection.json"
        self.built = self.first
        self.classified = self.first
        # The classification of each repository, by the name that this tool knows it under. A name
        # that the test does not name reads the classification of the fork itself.
        self.heads: dict[str, str] = {}
        self.submodules: dict[str, str] = {}
        self.write()

    def with_submodule(self, where: str = "subprojects/dxbc-spirv") -> str:
        """A second fork inside this one, as dxbc-spirv stands inside dxvk. Its pinned commit."""
        inner = self.root / "trees" / "dxbc-spirv"
        inner.mkdir(parents=True)
        subprocess.run(("git", "-C", str(inner), "init", "-q"), check=True)
        commit(inner, "ir/ir.h", "// a file of the author\n")
        add_submodule(self.tree, inner, where)
        self.built = subprocess.run(("git", "-C", str(self.tree), "rev-parse", "HEAD"),
                                    capture_output=True, text=True, check=True).stdout.strip()
        self.classified = self.built
        self.submodules = {where: "dxbc-spirv"}
        pin = subprocess.run(("git", "-C", str(self.tree), "rev-parse", "HEAD:" + where),
                             capture_output=True, text=True, check=True).stdout.strip()
        self.heads["dxbc-spirv"] = pin
        self.write()
        return pin

    def write(self) -> None:
        self.sources.write_text(json.dumps({
            "repositories": {"dxvk": {"checkouts": ["trees/dxvk"],
                                      "submodules": self.submodules}},
            "files": [{"component": "d3d11-umd", "path": "payload/d3d11/amdgpu_wddm_dxvk.dll",
                       "source": "artifacts/dxvk-x64-rel/amdgpu_wddm_dxvk.dll",
                       "built_from": {"repo": "dxvk", "commit": self.built}}],
        }), encoding="utf-8")

    def run(self) -> tuple[int, str, list[list[str]]]:
        said = io.StringIO()
        calls: list[list[str]] = []
        kept_origin, kept_main = lt.load_origin, lt.main
        lt.load_origin = lambda name, given: {
            "base": "upstream", "head": self.heads.get(name, self.classified), "files": {}}
        lt.main = lambda argv: calls.append(argv) or 0
        try:
            with redirect_stdout(said):
                code = fl.main(["--sources", str(self.sources), "--workspace", str(self.root),
                                "--repo", str(REPO)])
        finally:
            lt.load_origin, lt.main = kept_origin, kept_main
        return code, said.getvalue(), calls


class TheGateOfTheForks(unittest.TestCase):
    def test_a_fork_at_the_commit_of_the_build_is_checked(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            code, said, calls = fork.run()
            self.assertEqual(code, 0, said)
            self.assertEqual(len(calls), 1, said)
            self.assertIn("--repo", calls[0])
            self.assertIn("dxvk", calls[0])

    def test_a_file_added_after_the_classification_is_refused(self):
        """The fork scope check (ADR 0023): the scope of the fork is the scope of another commit."""
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            fork.built = commit(fork.tree, "src/later.cpp", "// a file of ours, added later\n")
            fork.write()
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("the classification was written at", said)
            self.assertEqual(calls, [])

    def test_a_checkout_at_another_commit_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            moved = commit(fork.tree, "src/other.cpp", "// another file\n")
            fork.classified = moved
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("stands at", said)
            self.assertEqual(calls, [])

    def test_a_change_that_is_not_committed_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            (fork.tree / "src/main.cpp").write_text("// changed by hand\n", encoding="utf-8",
                                                    newline="\n")
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("not committed", said)
            self.assertEqual(calls, [])

    def test_a_commit_that_no_checkout_holds_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            fork.built = "f" * 40
            fork.write()
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("no checkout of it holds", said)
            self.assertEqual(calls, [])

    def test_two_commits_of_one_fork_in_one_package_are_refused(self):
        """One package holds one commit of a fork, and the check runs at that commit.

        With two commits the check would run at the first one in the record and say nothing about
        the files of the other, so a part of the package would go out unchecked.
        """
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            later = commit(fork.tree, "src/later.cpp", "// a file of ours, added later\n")
            record = json.loads(fork.sources.read_text(encoding="utf-8"))
            record["files"].append({
                "component": "d3d11-umd", "path": "payload/wow64/d3d11/amdgpu_wddm_dxvk.dll",
                "source": "artifacts/dxvk-x86-rel/amdgpu_wddm_dxvk.dll",
                "built_from": {"repo": "dxvk", "commit": later}})
            fork.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("one package holds one commit of a fork", said)
            self.assertIn("wow64", said)
            self.assertEqual(calls, [])

    def test_the_classification_of_a_pinned_fork_is_read_at_the_pin(self):
        """dxil-spirv and dxbc-spirv come in as a submodule, and their files go into the binary."""
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            pin = fork.with_submodule()
            code, said, calls = fork.run()
            self.assertEqual(code, 0, said)
            self.assertIn("dxbc-spirv", said)
            self.assertIn(pin[:12], said)
            self.assertIn("2 fork(s) checked", said)

    def test_a_pinned_fork_classified_at_another_commit_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            fork.with_submodule()
            fork.heads["dxbc-spirv"] = "f" * 40
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("dxbc-spirv: the classification was written at", said)

    def test_a_submodule_that_the_commit_of_the_build_does_not_pin_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            fork.with_submodule()
            fork.submodules = {"subprojects/gone": "dxbc-spirv"}
            fork.write()
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("pins no commit at subprojects/gone", said)

    def test_a_repository_that_the_build_record_does_not_describe_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            fork = Fork(temp)
            record = json.loads(fork.sources.read_text(encoding="utf-8"))
            record["repositories"] = {}
            fork.sources.write_text(json.dumps(record), encoding="utf-8")
            code, said, calls = fork.run()
            self.assertEqual(code, 1)
            self.assertIn("names no repository of this name", said)
            self.assertEqual(calls, [])

    def test_the_names_of_the_build_record_hold_the_fork_of_mesa(self):
        data = lt.load_data(REPO / "tools" / "quality" / "licence_tags.toml")
        names = fl.fork_names(data)
        self.assertEqual(names.get("mesa-amdgpu-wddm"), "mesa")
        self.assertEqual(names.get("dxvk"), "dxvk")
        self.assertNotIn("amdgpu-wddm", names)


if __name__ == "__main__":
    unittest.main()
