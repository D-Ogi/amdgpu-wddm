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


if __name__ == "__main__":
    unittest.main()
