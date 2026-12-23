# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The source files of a built binary, read from its PDB.

`licence_tags.py check --engine-inputs` needs to know which files are in the Direct3D 12 engine,
because a file under the project licence alone must not be in a binary under the GNU LGPL. A list
made from the Meson files of the fork answers a different question: it says what the build system
could compile, not what the linker took. The PDB of the finished binary holds the object files and
the source file of each one, so it answers the question that the licence asks.

The tool does not need to know where the build ran. For each source path of the PDB it looks for the
longest tail of that path that is a file of one of the given work trees. A source file of the build
machine, of the Windows SDK or of the C runtime has no such tail and stays out of the list.

Example:

    python tools/quality/pdb_sources.py \
        --pdb .../amdgpu_wddm_vkd3d.pdb \
        --tree .../vkd3d-proton --tree .../dxil-spirv --tree .../dxbc-spirv \
        --out engine-inputs.txt
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

# A source line of `llvm-pdbutil dump -files`:
#   - (SHA-256: ...) X:\some\path\file.cpp
SOURCE_LINE = re.compile(r"^- \([^)]*\)\s+(.+?)\s*$")
# The head of one module: Mod 0000 | `path\to\file.obj`:
MODULE_LINE = re.compile(r"^Mod \d+ \| `([^`]+)`")

SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".inc", ".py", ".rs")


def pdbutil() -> str:
    """The llvm-pdbutil of the toolchain, from the environment or from PATH."""
    named = os.environ.get("LLVM_PDBUTIL", "")
    if named:
        return named
    found = shutil.which("llvm-pdbutil")
    if found:
        return found
    raise SystemExit("llvm-pdbutil is not in PATH. Set LLVM_PDBUTIL to its path.")


def dump(tool: str, pdb: Path) -> list[str]:
    result = subprocess.run([tool, "dump", "-files", str(pdb)],
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        raise SystemExit(f"{pdb}: llvm-pdbutil failed: {result.stderr.strip()[:300]}")
    return result.stdout.splitlines()


def index_of(tree: Path) -> dict[str, list[Path]]:
    """Every file of a work tree by its name, so a tail match needs no walk of the tree."""
    listing = subprocess.run(["git", "-C", str(tree), "ls-files", "-z"],
                             capture_output=True, text=True, encoding="utf-8", check=True)
    index: dict[str, list[Path]] = defaultdict(list)
    for rel in [name for name in listing.stdout.split("\0") if name]:
        index[rel.rsplit("/", 1)[-1].lower()].append(Path(rel))
    return index


def tail_match(path: str, trees: list[tuple[Path, dict[str, list[Path]]]]) -> Path | None:
    """The file of a work tree whose path is the longest tail of this source path."""
    parts = [part for part in re.split(r"[\\/]+", path) if part not in ("", ".")]
    if len(parts) < 2:
        return None
    name = parts[-1].lower()
    best: Path | None = None
    best_depth = 1
    for tree, index in trees:
        for rel in index.get(name, []):
            want = rel.as_posix().split("/")
            depth = len(want)
            if depth <= best_depth or depth > len(parts):
                continue
            if [part.lower() for part in parts[-depth:]] == [part.lower() for part in want]:
                full = tree / rel
                if full.is_file():
                    best, best_depth = full, depth
    return best


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pdb", action="append", required=True, help="a PDB file to read")
    parser.add_argument("--tree", action="append", required=True,
                        help="a Git work tree whose files the binary may hold")
    parser.add_argument("--out", required=True, help="the file to write, one path a line")
    parser.add_argument("--pdbutil", default="", help="the llvm-pdbutil to call")
    args = parser.parse_args(argv)

    tool = args.pdbutil or pdbutil()
    trees = [(Path(name).resolve(), index_of(Path(name).resolve())) for name in args.tree]

    found: dict[Path, set[str]] = defaultdict(set)
    modules: dict[str, int] = {}
    for name in args.pdb:
        pdb = Path(name)
        tag = pdb.parent.name
        count = 0
        for line in dump(tool, pdb):
            module = MODULE_LINE.match(line)
            if module:
                count += 1
                continue
            source = SOURCE_LINE.match(line)
            if not source:
                continue
            text = source.group(1)
            if not text.lower().endswith(SOURCE_SUFFIXES):
                continue
            hit = tail_match(text, trees)
            if hit:
                found[hit].add(tag)
        modules[tag] = count
        print(f"{pdb.name} of {tag}: {count} module(s)")

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(sorted(str(path) for path in found)) + "\n",
                   encoding="utf-8", newline="\n")
    print(f"{len(found)} source file(s) of the given work trees -> {out}")
    for tree, _ in trees:
        here = [path for path in found if str(path).startswith(str(tree))]
        print(f"  {tree.name}: {len(here)} file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
