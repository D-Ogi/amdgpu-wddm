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


def index_of(tree: Path, commit: str = "") -> dict[str, list[Path]]:
    """Every file of a repository by its name, so a tail match needs no walk of the tree.

    With a commit the index is the index of that commit, which is what a binary built from it
    holds. Without one it is the index of the work tree, for a reader who asks about the branch of
    today. The two differ: a file that the branch renamed or removed after the build is in the
    binary and not in the work tree, and a list made from the work tree loses it.
    """
    if commit:
        listing = subprocess.run(["git", "-C", str(tree), "ls-tree", "-r", "-z", "--name-only",
                                  commit],
                                 capture_output=True, text=True, encoding="utf-8", check=True)
    else:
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
    best_depth = 0
    for tree, index in trees:
        for rel in index.get(name, []):
            want = rel.as_posix().split("/")
            depth = len(want)
            if depth <= best_depth or depth > len(parts):
                continue
            # A file at the root of a repository has a path of one segment, which is the name of the
            # file alone and matches too easily. Such a file counts only where the directory over it
            # in the build path is the directory of that repository: `subprojects/dxil-spirv/
            # dxil_parser.cpp` is the parser of dxil-spirv, and `s/main.cpp` of a build tree is not.
            if depth == 1 and parts[-2].lower() != tree.name.lower():
                continue
            if [part.lower() for part in parts[-depth:]] == [part.lower() for part in want]:
                # The index says which files the repository holds. A file of a commit that the
                # work tree does not have is still a file of the binary, so the answer comes from
                # the index and not from the disk.
                best, best_depth = tree / rel, depth
    return best


def git(tree: Path, *args: str) -> str:
    result = subprocess.run(["git", "-C", str(tree), *args],
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        return ""
    return result.stdout


HOLDERS = ("subprojects", "third_party", "thirdparty", "external", "khronos", "subproject")


def chain_of(build_path: str, rel: Path) -> list[str]:
    """The submodule names that the build path names above the matched file.

    `...\\s\\subprojects\\dxil-spirv\\subprojects\\dxbc-spirv\\ir\\ir.h` with the relative path
    `ir/ir.h` gives ['dxil-spirv', 'dxbc-spirv']. A directory of a checkout that holds submodules
    carries one of the known names, and the segment after it is the submodule.
    """
    parts = [part for part in re.split(r"[\\/]+", build_path) if part not in ("", ".")]
    above = parts[:len(parts) - len(rel.as_posix().split("/"))]
    chain = []
    for index, part in enumerate(above):
        if part.lower() in HOLDERS and index + 1 < len(above):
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


def source_root(build_path: str, rel: str) -> str:
    """The source directory of the build that this file came in through.

    `X:\\b\\s\\src\\device.cpp` with `src/device.cpp` gives `X:\\b\\s`. A file of a project that
    the build brings in stands under a holder directory of that same source directory, so each
    holder and the name under it come off the end: `X:\\b\\s\\subprojects\\dxil-spirv` gives
    `X:\\b\\s` as well, and every file of one binary then names one root.
    """
    parts = [part for part in re.split(r"[\\/]+", build_path) if part not in ("", ".")]
    above = parts[:len(parts) - len(rel.split("/"))]
    while len(above) >= 2 and above[-2].lower() in HOLDERS:
        above = above[:-2]
    return "\\".join(above)


def under_root(path: str, root: str) -> bool:
    """Whether a source path of a PDB lies in the source directory of the build, outside a holder.

    A file under the source directory is a file of this build. A file under a holder directory of
    it, such as `subprojects`, belongs to another project that the build brings in, and the walk of
    the chain answers for those: it reads each of them at the commit that the holder pins.
    """
    parts = [part for part in re.split(r"[\\/]+", path) if part not in ("", ".")]
    head = [part for part in re.split(r"[\\/]+", root) if part not in ("", ".")]
    if len(parts) <= len(head):
        return False
    if [part.lower() for part in parts[:len(head)]] != [part.lower() for part in head]:
        return False
    return not any(part.lower() in HOLDERS for part in parts[len(head):])


def looks_ours(path: str, names: list[str]) -> bool:
    """Whether a source path of a PDB lies in a repository of this project.

    A path of the Windows SDK, of the C runtime or of a build machine holds none of our repository
    names. A path that holds one and that no work tree answers is a gap in the list, and the caller
    says so instead of passing over it.
    """
    parts = [part.lower() for part in re.split(r"[\\/]+", path) if part]
    return any(name in parts for name in names)


def gitlinks_of(tree: Path, commit: str) -> list[tuple[str, str]]:
    """Every submodule of a commit: the path in it and the commit that it stands at."""
    out = []
    for row in git(tree, "ls-tree", "-r", commit).splitlines():
        meta, _, path = row.partition("\t")
        fields = meta.split()
        if len(fields) == 3 and fields[1] == "commit" and path.strip():
            out.append((path.strip(), fields[2]))
    return out


def submodule_pin_at(tree: Path, commit: str, where: str) -> str:
    """The commit that a tree records at this commit for the submodule at this path.

    The path is the one that the build record names, such as `subprojects/dxil-spirv`. A name alone
    would answer for any submodule that carries it, and two repositories of a build can hold a
    submodule of the same name at other commits.
    """
    row = git(tree, "ls-tree", commit, where)
    meta, _, _ = row.partition("\t")
    fields = meta.split()
    if len(fields) == 3 and fields[1] == "commit":
        return fields[2]
    return ""


def pin_of(chain: list[str], trees: list[tuple[Path, dict[str, list[Path]]]],
           head: str = "", root: str = "") -> str:
    """The commit of the last submodule of the chain, read from the branches of the work trees.

    The first name of the chain is a submodule of the repository that the binary belongs to, so the
    walk starts at the commit of that repository that the build was made from, and then follows the
    chain. Without such a commit the walk starts at the branch of the work tree, which answers for
    the branch of today and not for the binary. An empty answer means that the walk stopped: the
    check must not fall back on another revision of the same path.
    """
    if not chain:
        return ""
    by_name = {tree.name.lower(): tree for tree, _ in trees}
    commit = ""
    holder = None
    start = head or "HEAD"
    if root and head:
        tree = by_name.get(root.lower())
        if tree is not None:
            found = submodule_pin(tree, start, chain[0])
            if found:
                holder, commit = tree, found
    for tree, _ in trees if not commit else ():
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
