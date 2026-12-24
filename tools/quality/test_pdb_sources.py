# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the PDB source list.

The tests need no PDB and no llvm-pdbutil: they give the parser the lines that `llvm-pdbutil dump
-files` writes, and they build small work trees for the path match.
"""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pdb_sources as ps  # noqa: E402


def a_tree(root: Path, files: list[str]) -> Path:
    """A Git work tree with the given files, because the index comes from git ls-files."""
    root.mkdir(parents=True, exist_ok=True)
    for name in files:
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("int x;\n", encoding="utf-8")
    subprocess.run(("git", "-C", str(root), "init", "-q"), check=True)
    subprocess.run(("git", "-C", str(root), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    return root


class TailMatch(unittest.TestCase):
    def test_a_source_path_of_another_machine_finds_the_file_of_the_work_tree(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = a_tree(Path(temp) / "fork", ["ir/ir_builder.cpp"])
            trees = [(tree, ps.index_of(tree))]
            hit = ps.tail_match(r"X:\build\bt\engine-x64\s\subprojects\fork\ir\ir_builder.cpp",
                                trees)
            self.assertEqual(hit, tree / "ir" / "ir_builder.cpp")

    def test_a_file_of_the_build_machine_matches_nothing(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = a_tree(Path(temp) / "fork", ["ir/ir_builder.cpp"])
            trees = [(tree, ps.index_of(tree))]
            self.assertIsNone(ps.tail_match(r"D:\sdk\um\winbase.h", trees))

    def test_the_longest_tail_decides_between_two_work_trees(self):
        """Two forks hold a file of the same name. The path of the build says which one it is."""
        with tempfile.TemporaryDirectory() as temp:
            one = a_tree(Path(temp) / "one", ["util/util_log.cpp"])
            two = a_tree(Path(temp) / "two", ["subprojects/other/util/util_log.cpp"])
            trees = [(one, ps.index_of(one)), (two, ps.index_of(two))]
            hit = ps.tail_match(r"X:\b\s\subprojects\other\util\util_log.cpp", trees)
            self.assertEqual(hit, two / "subprojects" / "other" / "util" / "util_log.cpp")

    def test_a_name_alone_is_no_match(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = a_tree(Path(temp) / "fork", ["ir.h"])
            trees = [(tree, ps.index_of(tree))]
            self.assertIsNone(ps.tail_match("ir.h", trees))

    def test_a_file_at_the_root_of_a_repository_is_found_under_its_directory(self):
        """The engine of a release holds such files, and a list without them is not the list."""
        with tempfile.TemporaryDirectory() as temp:
            tree = a_tree(Path(temp) / "dxil-spirv", ["dxil_parser.cpp"])
            trees = [(tree, ps.index_of(tree))]
            hit = ps.tail_match(r"X:\b\engine-x64\s\subprojects\dxil-spirv\dxil_parser.cpp", trees)
            self.assertEqual(hit, tree / "dxil_parser.cpp")

    def test_a_file_at_the_root_under_another_directory_is_no_match(self):
        """A name under a directory of the build machine says nothing about the repository."""
        with tempfile.TemporaryDirectory() as temp:
            tree = a_tree(Path(temp) / "dxil-spirv", ["dxil_parser.cpp"])
            trees = [(tree, ps.index_of(tree))]
            self.assertIsNone(ps.tail_match(r"X:\b\engine-x64\s\dxil_parser.cpp", trees))


class Lines(unittest.TestCase):
    def test_the_module_line_and_the_source_line_of_the_dump(self):
        module = ps.MODULE_LINE.match(r"Mod 0042 | `X:\b\sub\a.cpp.obj`: ")
        self.assertIsNotNone(module)
        self.assertTrue(module.group(1).endswith("a.cpp.obj"))
        source = ps.SOURCE_LINE.match(r"- (SHA-256: AB12) X:\b\sub\a.cpp")
        self.assertIsNotNone(source)
        self.assertEqual(source.group(1), r"X:\b\sub\a.cpp")

    def test_a_line_without_a_hash_is_read_as_well(self):
        source = ps.SOURCE_LINE.match(r"- (MD5: AB12) X:\b\sub\a.cpp")
        self.assertIsNotNone(source)
        self.assertEqual(source.group(1), r"X:\b\sub\a.cpp")


class Submodules(unittest.TestCase):
    def test_the_chain_of_the_build_path(self):
        chain = ps.chain_of(
            r"P:\b\engine12-x64-rel\s\subprojects\dxil-spirv\subprojects\dxbc-spirv\ir\ir.h",
            Path("ir/ir.h"))
        self.assertEqual(chain, ["dxil-spirv", "dxbc-spirv"])

    def test_a_file_of_the_repository_itself_has_no_chain(self):
        self.assertEqual(ps.chain_of(r"P:\b\engine12-x64-rel\s\libs\vkd3d\state.c",
                                     Path("libs/vkd3d/state.c")), [])

    def test_the_pin_of_a_submodule_comes_from_the_tree_that_records_it(self):
        """The binary holds the bytes of the pin, which are not the bytes of the work tree."""
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            inner = a_tree(root / "dxbc-spirv", ["ir/ir.h"])
            commit(inner, "the version of the author")
            pinned = run(inner, "rev-parse", "HEAD")
            outer = a_tree(root / "dxil-spirv", ["main.cpp"])
            commit(outer, "the version of the author")
            subprocess.run(("git", "-c", "protocol.file.allow=always", "-C", str(outer),
                            "submodule", "add", "-q", str(inner), "subprojects/dxbc-spirv"),
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            commit(outer, "add the submodule")
            # A change of ours in the work tree of the submodule, which the pin does not hold.
            (inner / "ir" / "ir.h").write_text("// changed\n", encoding="utf-8")
            commit(inner, "a change of ours")
            self.assertNotEqual(run(inner, "rev-parse", "HEAD"), pinned)

            trees = [(outer, ps.index_of(outer)), (inner, ps.index_of(inner))]
            self.assertEqual(ps.pin_of(["dxbc-spirv"], trees), pinned)
            self.assertEqual(ps.pin_of(["dxil-spirv", "dxbc-spirv"], trees), "")
            self.assertEqual(ps.pin_of([], trees), "")


def run(tree: Path, *args: str) -> str:
    return subprocess.run(("git", "-C", str(tree), *args), check=True, capture_output=True,
                          text=True, encoding="utf-8").stdout.strip()


def commit(tree: Path, message: str) -> None:
    subprocess.run(("git", "-C", str(tree), "add", "-A"), check=True, stdout=subprocess.DEVNULL)
    subprocess.run(("git", "-C", str(tree), "-c", "user.name=Test", "-c",
                    "user.email=test@example.com", "-c", "commit.gpgsign=false",
                    "commit", "-q", "-m", message), check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    unittest.main()
