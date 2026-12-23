# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The licence gate of the Direct3D 12 engine, for a release build.

Point 2 of the GNU LGPL 2.1 asks that the whole of a work under that licence is under its terms, so
no source file of ours under the project licence alone may be in `amdgpu_wddm_vkd3d.dll`. Check 3 of
P008 revision 3 asks for that check on the real inputs of the finished binary, for each architecture.

The step reads the sources record of the build, which names each built file and the directory it came
from. The PDB of the engine stands next to its DLL and holds the source file of each object file, so
it says what the linker took. `pdb_sources.py` turns that into one record for each file: the work
tree, the path in it, the chain of submodules that the build path names, and the commit of each pin.
`licence_tags.engine_check` then reads each file at that commit.

The step refuses, with the name of the file or of the repository:

- a PDB that is not next to the DLL of the engine, or a selection with no engine in it at all.
- an input whose pinned commit no work tree holds, because then nothing can say what the binary
  holds.
- a source file of ours under the project licence alone, or one with a change line of ours that names
  the project licence.

    python tools/quality/engine_licence.py --sources <selection.json> --workspace <BC250_ROOT>
        --repo <repository root> [--out <records.json>]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import licence_tags as lt  # noqa: E402
import pdb_sources as ps  # noqa: E402

ENGINE_DLL = "amdgpu_wddm_vkd3d.dll"
ENGINE_PDB = "amdgpu_wddm_vkd3d.pdb"


def engine_pdbs(sources: dict, workspace: Path) -> tuple[list[Path], list[str]]:
    """The PDB of each built engine binary of this selection, one for each architecture."""
    problems: list[str] = []
    found: list[Path] = []
    for entry in sources.get("files", []):
        path = str(entry.get("path", ""))
        source = str(entry.get("source", ""))
        if not path.endswith(ENGINE_DLL) or not source:
            continue
        built = workspace / source.replace("/", "\\")
        pdb = built.parent / ENGINE_PDB
        if not pdb.is_file():
            problems.append(f"{path}: no {ENGINE_PDB} next to {built}, so the inputs of the engine "
                            f"are unknown")
            continue
        if pdb not in found:
            found.append(pdb)
    if not found and not problems:
        problems.append(f"the sources record names no {ENGINE_DLL}, so this step has nothing to read")
    return found, problems


def engine_trees(sources: dict, workspace: Path, names: list[str]) -> tuple[list[Path], list[str]]:
    """The work tree of each repository that the engine is built from."""
    problems: list[str] = []
    trees: list[Path] = []
    repositories = sources.get("repositories", {})
    for name in names:
        record = repositories.get(name)
        if not record:
            problems.append(f"the sources record names no repository {name}, which the engine holds")
            continue
        here = [workspace / str(where).replace("/", "\\") for where in record.get("checkouts", [])]
        live = [path for path in here if (path / ".git").exists()]
        if not live:
            problems.append(f"{name}: no checkout of it in this workspace "
                            f"({', '.join(str(path) for path in here) or 'none named'})")
            continue
        trees.append(live[0].resolve())
    return trees, problems


def records_of(pdbs: list[Path], trees: list[Path], tool: str) -> list[dict]:
    """One record for each source file of the given work trees that a PDB names."""
    indexed = [(tree, ps.index_of(tree)) for tree in trees]
    found: dict[tuple[str, str, str], dict] = {}
    for pdb in pdbs:
        for line in ps.dump(tool, pdb):
            source = ps.SOURCE_LINE.match(line)
            if not source:
                continue
            text = source.group(1)
            if not text.lower().endswith(ps.SOURCE_SUFFIXES):
                continue
            hit = ps.tail_match(text, indexed)
            if not hit:
                continue
            tree = next(tree for tree, _ in indexed if str(hit).startswith(str(tree)))
            rel = hit.relative_to(tree).as_posix()
            chain = ps.chain_of(text, Path(rel))
            key = (tree.name, rel, "/".join(chain))
            record = found.setdefault(key, {
                "repo": tree.name,
                "tree": str(tree),
                "rel": rel,
                "chain": chain,
                "commit": ps.pin_of(chain, indexed),
                "binaries": [],
            })
            if pdb.parent.name not in record["binaries"]:
                record["binaries"].append(pdb.parent.name)
    return [found[key] for key in sorted(found)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sources", required=True, help="the sources record of this build")
    parser.add_argument("--workspace", required=True, help="the workspace root that the paths are under")
    parser.add_argument("--repo", required=True, help="the root of this repository")
    parser.add_argument("--out", default="", help="where to write the records of the inputs")
    parser.add_argument("--pdbutil", default="", help="the llvm-pdbutil to call")
    args = parser.parse_args(argv)

    workspace = Path(args.workspace).resolve()
    repo = Path(args.repo).resolve()
    data = lt.load_data(repo / "tools" / "quality" / "licence_tags.toml")
    sources = json.loads(Path(args.sources).read_text(encoding="utf-8"))

    pdbs, problems = engine_pdbs(sources, workspace)
    trees, more = engine_trees(sources, workspace, data["engine"]["repos"])
    problems += more
    if problems:
        for problem in problems:
            print(f"FAIL engine-licence: {problem}")
        return 1

    records = records_of(pdbs, trees, args.pdbutil or ps.pdbutil())
    out = Path(args.out) if args.out else Path(args.sources).with_name("engine-inputs.json")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(records, indent=1) + "\n", encoding="utf-8", newline="\n")

    for pdb in pdbs:
        here = [record for record in records if pdb.parent.name in record["binaries"]]
        print(f"engine-licence: {pdb.parent.name}: {len(here)} source file(s) of ours")
    for tree in trees:
        here = [record for record in records if record["repo"] == tree.name]
        pins = sorted({record["commit"][:12] for record in here if record["chain"]})
        print(f"  {tree.name}: {len(here)} file(s)" + (f", pinned at {', '.join(pins)}" if pins else ""))

    problems = lt.engine_check(out, data)
    for problem in problems:
        print(f"FAIL engine-licence: {problem}")
    if problems:
        return 1
    print(f"engine-licence: {len(records)} input(s) of the engine, none under "
          f"{data['identifier']['polyform']} alone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
