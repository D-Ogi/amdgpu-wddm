# Copyright (c) 2026 D-Ogi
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

A path alone is not enough. A fork keeps its engines in submodules, so the same relative path exists
in a work tree and at the pinned commit of a submodule, and the two can hold other bytes. The build
path says which one the linker took: `s\\subprojects\\dxil-spirv\\subprojects\\dxbc-spirv\\ir\\ir.h`
is the pin of dxbc-spirv that dxil-spirv records, not the branch of our dxbc-spirv work tree. The
tool writes that chain and the commit of each pin, so that the check reads the bytes that belong to
the binary. Without the chain, a change of ours in a work tree looks like a change in the binary.

The tool answers a question about the branches, not about one finished build: the PDB says which
files the linker takes, and the branches say what those files hold today.

Example:

    python tools/quality/pdb_sources.py \
        --pdb .../amdgpu_wddm_vkd3d.pdb \
        --tree .../vkd3d-proton --tree .../dxil-spirv --tree .../dxbc-spirv \
        --out engine-inputs.json
"""

from __future__ import annotations

import argparse
import json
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


def git(tree: Path, *args: str) -> str:
    result = subprocess.run(["git", "-C", str(tree), *args],
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        return ""
    return result.stdout


def chain_of(build_path: str, rel: Path) -> list[str]:
    """The submodule names that the build path names above the matched file.

    `...\\s\\subprojects\\dxil-spirv\\subprojects\\dxbc-spirv\\ir\\ir.h` with the relative path
    `ir/ir.h` gives ['dxil-spirv', 'dxbc-spirv']. A directory of a checkout that holds submodules
    carries one of the known names, and the segment after it is the submodule.
    """
    holders = ("subprojects", "third_party", "thirdparty", "external", "khronos", "subproject")
    parts = [part for part in re.split(r"[\\/]+", build_path) if part not in ("", ".")]
    above = parts[:len(parts) - len(rel.as_posix().split("/"))]
    chain = []
    for index, part in enumerate(above):
        if part.lower() in holders and index + 1 < len(above):
            chain.append(above[index + 1])
    return chain


def submodule_pin(tree: Path, commit: str, name: str) -> str:
    """The commit that a tree records for the submodule of this name, at this commit."""
    for row in git(tree, "ls-tree", "-r", commit).splitlines():
        meta, _, path = row.partition("\t")
        fields = meta.split()
        if len(fields) == 3 and fields[1] == "commit" and path.rsplit("/", 1)[-1] == name:
            return fields[2]
    return ""


def pin_of(chain: list[str], trees: list[tuple[Path, dict[str, list[Path]]]]) -> str:
    """The commit of the last submodule of the chain, read from the branches of the work trees.

    The first name of the chain is a submodule of the repository that the binary belongs to, so the
    walk starts at the work tree that records a submodule of that name, and then follows the chain.
    An empty answer means that the walk stopped: the check must not fall back on another revision of
    the same path.
    """
    if not chain:
        return ""
    by_name = {tree.name.lower(): tree for tree, _ in trees}
    commit = ""
    holder = None
    for tree, _ in trees:
        found = submodule_pin(tree, "HEAD", chain[0])
        if found:
            holder, commit = tree, found
            break
    if not commit:
        return ""
    for previous, name in zip(chain, chain[1:]):
        holder = by_name.get(previous.lower())
        if holder is None:
            return ""
        commit = submodule_pin(holder, commit, name)
        if not commit:
            return ""
    return commit


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pdb", action="append", required=True, help="a PDB file to read")
    parser.add_argument("--tree", action="append", required=True,
                        help="a Git work tree whose files the binary may hold")
    parser.add_argument("--out", required=True,
                        help="the JSON file to write: one record for each source file")
    parser.add_argument("--pdbutil", default="", help="the llvm-pdbutil to call")
    args = parser.parse_args(argv)

    tool = args.pdbutil or pdbutil()
    trees = [(Path(name).resolve(), index_of(Path(name).resolve())) for name in args.tree]

    found: dict[tuple[str, str, str], dict] = {}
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
            if not hit:
                continue
            tree = next(tree for tree, _ in trees if str(hit).startswith(str(tree)))
            rel = hit.relative_to(tree)
            chain = chain_of(text, rel)
            key = (tree.name, rel.as_posix(), "/".join(chain))
            record = found.setdefault(key, {
                "repo": tree.name,
                "tree": str(tree),
                "rel": rel.as_posix(),
                "chain": chain,
                "commit": pin_of(chain, trees),
                "binaries": [],
            })
            if tag not in record["binaries"]:
                record["binaries"].append(tag)
        print(f"{pdb.name} of {tag}: {count} module(s)")

    records = [found[key] for key in sorted(found)]
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(records, indent=1) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(records)} source file(s) of the given work trees -> {out}")
    for tree, _ in trees:
        here = [record for record in records if record["repo"] == tree.name]
        pinned = [record for record in here if record["chain"]]
        unknown = [record for record in pinned if not record["commit"]]
        note = f", {len(pinned)} through a submodule" if pinned else ""
        if unknown:
            note += f", {len(unknown)} whose pinned commit the trees do not hold"
        print(f"  {tree.name}: {len(here)} file(s){note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
