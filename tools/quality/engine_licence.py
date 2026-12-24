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
DXVK_DLL = "amdgpu_wddm_dxvk.dll"
DXVK_PDB = "amdgpu_wddm_dxvk.pdb"


def architecture_of(path: str) -> str:
    """Which architecture a built file belongs to, from the path that the build record names."""
    lowered = path.lower().replace("\\", "/")
    for mark in ("/wow64/", "-x86", "/x86/", "32.dll", "-win32"):
        if mark in lowered:
            return "x86"
    return "x64"


def engine_pdbs(sources: dict, workspace: Path, dll: str = ENGINE_DLL,
                pdb_name: str = ENGINE_PDB) -> tuple[dict[str, list[Path]], list[str]]:
    """The PDB of each built engine binary of this selection, by architecture.

    A release holds the engine for both architectures, and the licence of a file is a question of
    the bytes of each binary. A run that reads one of them and says nothing about the other reads
    half of the release, so the caller refuses an answer that names fewer than two.
    """
    problems: list[str] = []
    found: dict[str, list[Path]] = {}
    for entry in sources.get("files", []):
        path = str(entry.get("path", ""))
        source = str(entry.get("source", ""))
        if not path.endswith(dll) or not source:
            continue
        built = workspace / source.replace("/", "\\")
        pdb = built.parent / pdb_name
        if not pdb.is_file():
            problems.append(f"{path}: no {pdb_name} next to {built}, so the inputs of the engine "
                            f"are unknown")
            continue
        here = found.setdefault(architecture_of(path), [])
        if pdb not in here:
            here.append(pdb)
    if not found and not problems:
        problems.append(f"the sources record names no {dll}, so this step has nothing to read")
    return found, problems


def built_commit(sources: dict, dll: str, repo: str) -> tuple[str, list[str]]:
    """The commit that this build of the engine was made from, out of the build record.

    A package holds the engine for both architectures, and each of them has its own record. The two
    come from one commit of the fork: the inventory of the inputs reads every file at that commit,
    so two commits would give two inventories for one engine. The tool names that and gives no
    commit, instead of taking the first record in the list.
    """
    seen: dict[str, list[str]] = {}
    for entry in sources.get("files", []):
        path = str(entry.get("path", ""))
        if not path.endswith(dll):
            continue
        origin = entry.get("built_from") or {}
        if str(origin.get("repo", "")) == repo and origin.get("commit"):
            seen.setdefault(str(origin["commit"]), []).append(path)
    if len(seen) > 1:
        where = "; ".join(f"{commit[:12]} for {', '.join(sorted(paths))}"
                          for commit, paths in sorted(seen.items()))
        return "", [f"{dll} was built from {len(seen)} commits of {repo} ({where}), and one "
                    f"package holds one commit of a fork"]
    return (next(iter(seen)), []) if seen else ("", [])


def holds_commit(tree: Path, commit: str) -> bool:
    return bool(ps.git(tree, "cat-file", "-e", f"{commit}^{{commit}}")) or ps.git(
        tree, "rev-parse", "--verify", "--quiet", f"{commit}^{{commit}}").strip() != ""


def pins_of(sources: dict, workspace: Path, root: str, head: str,
            names: list[str]) -> tuple[dict[str, str], list[str]]:
    """The commit of each repository of this engine, from the commit of the build and the gitlinks.

    The build record names the commit of the repository that the engine belongs to. Every other
    repository comes in as a submodule of that one, or of one of its submodules, and a submodule
    stands at the commit that its holder records. The walk starts at the commit of the build and
    follows the submodule map of the build record, so the answer is the state of that build and not
    the state of a branch today.
    """
    problems: list[str] = []
    commits = {root: head}
    repositories = sources.get("repositories", {})
    walking = [root]
    while walking:
        holder = walking.pop(0)
        record = repositories.get(holder) or {}
        tree, trouble = checkout_of(workspace, record, commits[holder], holder)
        problems += trouble
        if tree is None:
            continue
        # The map of the build record names the repository of a submodule path. A record that names
        # one level only still answers, because a submodule of a commit carries its path, and the
        # last segment of that path is the name of the repository.
        named = {str(where): str(name) for where, name in (record.get("submodules") or {}).items()}
        pins = dict(ps.gitlinks_of(tree, commits[holder]))
        for where, name in named.items():
            if where not in pins and name in names:
                problems.append(f"{holder} at {commits[holder][:12]} records no commit for "
                                f"{where}, so the bytes of {name} in the binary are unknown")
        for where, pin in pins.items():
            name = named.get(where, where.rsplit("/", 1)[-1])
            if name in commits or name not in repositories:
                continue
            commits[name] = pin
            walking.append(name)
    for name in names:
        if name not in commits:
            problems.append(f"{name}: no submodule of this build names it, so nothing says which "
                            f"of its files the binary holds")
    return commits, problems


def checkout_of(workspace: Path, record: dict, commit: str,
                name: str) -> tuple[Path | None, list[str]]:
    """A checkout of this repository that holds the given commit."""
    here = [workspace / str(where).replace("/", "\\") for where in record.get("checkouts", [])]
    live = [path for path in here if (path / ".git").exists()]
    if not live:
        return None, [f"{name}: no checkout of it in this workspace "
                      f"({', '.join(str(path) for path in here) or 'none named'})"]
    holding = [path for path in live if holds_commit(path, commit)]
    if not holding:
        return None, [f"{name}: no checkout of it holds {commit[:12]}, the commit that this build "
                      f"holds of it"]
    return holding[0].resolve(), []


def engine_trees(sources: dict, workspace: Path, names: list[str],
                 commits: dict[str, str]) -> tuple[list[tuple[Path, str]], list[str]]:
    """The checkout of each repository of the engine, with the commit that the binary holds of it."""
    problems: list[str] = []
    trees: list[tuple[Path, str]] = []
    repositories = sources.get("repositories", {})
    for name in names:
        record = repositories.get(name)
        if not record:
            problems.append(f"the sources record names no repository {name}, which the engine holds")
            continue
        if name not in commits:
            continue
        tree, trouble = checkout_of(workspace, record, commits[name], name)
        problems += trouble
        if tree is not None:
            trees.append((tree, commits[name]))
    return trees, problems


def records_of(pdbs: list[Path], trees: list[tuple[Path, str]],
               tool: str) -> tuple[list[dict], list[str]]:
    """One record for each source file of the given work trees that a PDB names.

    The second answer holds the problems of the reading itself: a binary whose PDB names no file of
    ours at all, a source path that lies in a repository of ours and that no work tree answers, and
    a source path under the sources of that build that no work tree answers. Each of them means
    that the list is not the list of the binary, and a list that is not complete says nothing about
    the licence of what the linker took.

    Every source path that no work tree answers is kept with the reason why, and the reasons are
    counted for each binary. One name that a work tree answers said nothing about the rest before:
    a file beside it, under the same sources of the build, was left out without a word.
    """
    indexed = [(tree, ps.index_of(tree, commit)) for tree, commit in trees]
    at = {tree: commit for tree, commit in trees}
    names = [tree.name.lower() for tree, _ in trees]
    found: dict[tuple[str, str, str], dict] = {}
    problems: list[str] = []
    for pdb in pdbs:
        mine = 0
        roots: list[str] = []
        left_out: list[str] = []
        for line in ps.dump(tool, pdb):
            source = ps.SOURCE_LINE.match(line)
            if not source:
                continue
            text = source.group(1)
            if not text.lower().endswith(ps.SOURCE_SUFFIXES):
                continue
            hit = ps.tail_match(text, indexed)
            if not hit:
                left_out.append(text)
                continue
            mine += 1
            tree = next(tree for tree, _ in indexed if str(hit).startswith(str(tree)))
            rel = hit.relative_to(tree).as_posix()
            chain = ps.chain_of(text, Path(rel))
            roots.append(ps.source_root(text, rel))
            key = (tree.name, rel, "/".join(chain))
            record = found.setdefault(key, {
                "repo": tree.name,
                "tree": str(tree),
                "rel": rel,
                "chain": chain,
                "commit": at[tree],
                "binaries": [],
            })
            if pdb.parent.name not in record["binaries"]:
                record["binaries"].append(pdb.parent.name)
        problems += left_out_report(pdb.parent.name, left_out, roots, names)
        if not mine:
            problems.append(f"{pdb.parent.name}: {pdb.name} names no source file of ours, so this "
                            f"run says nothing about the binary")
    return [found[key] for key in sorted(found)], problems


def left_out_report(binary: str, left_out: list[str], roots: list[str],
                    names: list[str]) -> list[str]:
    """The reason for each source path of a binary that no work tree answers.

    Two reasons are a problem of this run, and the message names the binary, which names the
    architecture. A path of the Windows SDK, of the C runtime or of the toolchain is counted under
    its reason and printed as a count: such a file is not a file of this build.
    """
    root = min(roots, key=len) if roots else ""
    problems: list[str] = []
    counted: dict[str, int] = {}
    for path in left_out:
        if ps.looks_ours(path, names):
            problems.append(f"{binary}: {path} lies in a repository of ours and no work tree of "
                            f"this run answers for it")
        elif root and ps.under_root(path, root):
            problems.append(f"{binary}: {path} lies in the sources of this build and no work tree "
                            f"of this run answers for it")
        elif root and path.lower().startswith(root.lower()):
            counted["in a project that these sources bring in"] = counted.get(
                "in a project that these sources bring in", 0) + 1
        else:
            counted["outside the sources of this build"] = counted.get(
                "outside the sources of this build", 0) + 1
    if counted:
        print(f"engine-licence: {binary}: left out "
              + ", ".join(f"{count} {reason}" for reason, count in sorted(counted.items())))
    return problems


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

    tool = args.pdbutil or ps.pdbutil()
    out = Path(args.out) if args.out else Path(args.sources).with_name("engine-inputs.json")
    problems: list[str] = []

    # The engine of Direct3D 12: the inventory of its inputs, and the rule of the GNU LGPL on them.
    found, trouble = engine_pdbs(sources, workspace)
    problems += trouble
    problems += both_architectures(found, ENGINE_DLL)
    root = data["engine"]["root_repo"]
    head, trouble = built_commit(sources, ENGINE_DLL, root)
    problems += trouble
    if not head and not trouble:
        problems.append(f"the build record names no commit of {root} for {ENGINE_DLL}, so nothing "
                        f"says which bytes the engine was built from")
    commits, trouble = pins_of(sources, workspace, root, head, data["engine"]["repos"])
    problems += trouble
    trees, trouble = engine_trees(sources, workspace, data["engine"]["repos"], commits)
    problems += trouble
    if problems:
        for problem in problems:
            print(f"FAIL engine-licence: {problem}")
        return 1

    pdbs = [pdb for arch in sorted(found) for pdb in found[arch]]
    records, trouble = records_of(pdbs, trees, tool)
    problems += trouble
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(records, indent=1) + "\n", encoding="utf-8", newline="\n")
    report(found, records, trees, ENGINE_DLL)
    problems += lt.engine_check(out, data)

    # The engine of Direct3D 11: the same inventory for both architectures. Its files may carry the
    # project licence, so the list is the answer and not a refusal.
    dxvk_found, trouble = engine_pdbs(sources, workspace, DXVK_DLL, DXVK_PDB)
    problems += trouble
    problems += both_architectures(dxvk_found, DXVK_DLL)
    dxvk_root = data["engine"]["dxvk_root_repo"]
    dxvk_head, trouble = built_commit(sources, DXVK_DLL, dxvk_root)
    problems += trouble
    if not dxvk_head and not trouble:
        problems.append(f"the build record names no commit of {dxvk_root} for {DXVK_DLL}")
    dxvk_commits, trouble = pins_of(sources, workspace, dxvk_root, dxvk_head,
                                    data["engine"]["dxvk_repos"]) if dxvk_head else ({}, [])
    problems += trouble
    dxvk_trees, more = engine_trees(sources, workspace, data["engine"]["dxvk_repos"], dxvk_commits)
    problems += more
    if not trouble and not more and dxvk_found and dxvk_head:
        dxvk_pdbs = [pdb for arch in sorted(dxvk_found) for pdb in dxvk_found[arch]]
        dxvk_records, trouble = records_of(dxvk_pdbs, dxvk_trees, tool)
        problems += trouble
        problems += [f"the inventory of {DXVK_DLL} cannot say which bytes "
                     f"{record['repo']}/{record['rel']} has in the binary"
                     for record in dxvk_records if not record["commit"]]
        dxvk_out = out.with_name(out.name.replace(".json", "") + "-d3d11.json")
        dxvk_out.write_text(json.dumps(dxvk_records, indent=1) + "\n", encoding="utf-8",
                            newline="\n")
        report(dxvk_found, dxvk_records, dxvk_trees, DXVK_DLL)

    for problem in problems:
        print(f"FAIL engine-licence: {problem}")
    if problems:
        return 1
    print(f"engine-licence: {len(records)} input(s) of the engine, none that holds "
          f"{data['identifier']['polyform']}")
    return 0


def both_architectures(found: dict[str, list[Path]], dll: str) -> list[str]:
    """A release holds a binary for x64 and one for x86, and the licence asks about both."""
    if not found:
        return []
    missing = [arch for arch in ("x64", "x86") if arch not in found]
    if missing:
        return [f"the build record names {dll} for {', '.join(sorted(found))} and not for "
                f"{', '.join(missing)}, so this run reads a part of the release"]
    return []


def report(found: dict[str, list[Path]], records: list[dict], trees: list[tuple[Path, str]],
           dll: str) -> None:
    for arch in sorted(found):
        for pdb in found[arch]:
            here = [record for record in records if pdb.parent.name in record["binaries"]]
            print(f"engine-licence: {dll} {arch} ({pdb.parent.name}): {len(here)} source file(s) "
                  f"of ours")
    for tree, commit in trees:
        here = [record for record in records if record["repo"] == tree.name]
        print(f"  {tree.name}: {len(here)} file(s), read at {commit[:12]}")


if __name__ == "__main__":
    sys.exit(main())
