# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The licence gate of the forks, at the commits that a release is built from.

`licence_tags.py check --repo <fork>` reads the classification of a fork from
`tools/quality/licence_origin/<fork>.json`, which names the commit that the classification was
written at. Nothing made that commit the commit of the package. A branch that moves on after the
classification keeps the gate green: a file that somebody added later has no record, and the check
never looks at it, because the check reads the scope of the stored commit. P008 revision 3 asks for
the scope and the dates of the fork at the commit that supplies the package.

The step reads the build record of the release. For each repository that a built component comes
from it finds a checkout that holds the commit of that build, and refuses:

- a repository of a built component that the build record does not describe, or that no checkout of
  this workspace holds.
- a checkout that stands at another commit than the build, because then the files on disk are not
  the files of the package.
- a checkout with a change that is not committed, for the same reason.
- a classification that was written at another commit than the build.

Then it runs the check of that fork on that checkout. The forks that come in as a submodule of
another fork (dxil-spirv and dxbc-spirv) are not here: the engine gate reads each of their files at
the commit that the pin of the build names (tools/quality/engine_licence.py).

    python tools/quality/fork_licences.py --sources <selection.json> --workspace <BC250_ROOT>
        --repo <repository root>
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import licence_tags as lt  # noqa: E402
import pdb_sources as ps  # noqa: E402


def git(tree: Path, *args: str) -> str:
    """Git in a work tree, with an empty answer when the question has none.

    A question about a commit that a checkout does not hold is a question with an answer, and that
    answer is "no". `licence_tags.git` stops on it, because every question that it asks is a
    question about the tree in hand.
    """
    done = subprocess.run(("git", "-C", str(tree), *args),
                          capture_output=True, text=True, encoding="utf-8", errors="replace")
    return done.stdout if done.returncode == 0 else ""


def built_repos(sources: dict) -> tuple[dict[str, str], list[str]]:
    """Each repository that a built file of this package comes from, with the commit of the build.

    One package states one commit of a fork. Two files of one fork built from two commits would
    give the package two sets of sources, and the notice, the classification and this check each
    name one of them, so the tool refuses the record instead of taking the first commit in it.
    """
    seen: dict[str, dict[str, list[str]]] = {}
    for entry in sources.get("files", []):
        origin = entry.get("built_from") or {}
        repo = str(origin.get("repo", ""))
        commit = str(origin.get("commit", ""))
        if repo and commit:
            seen.setdefault(repo, {}).setdefault(commit, []).append(str(entry.get("path", "")))
    found: dict[str, str] = {}
    problems: list[str] = []
    for repo, commits in sorted(seen.items()):
        if len(commits) > 1:
            where = "; ".join(f"{commit[:12]} for {', '.join(sorted(paths))}"
                              for commit, paths in sorted(commits.items()))
            problems.append(f"{repo}: this package was built from {len(commits)} commits of it "
                            f"({where}), and one package holds one commit of a fork")
            continue
        found[repo] = next(iter(commits))
    return found, problems


def fork_names(data: dict) -> dict[str, str]:
    """The name of each fork in a build record, by the name that this tool knows it under."""
    names = {}
    for name, config in data["repo"].items():
        if config.get("scope") != "fork":
            continue
        names[str(config.get("release_name", name))] = name
    return names


def checkout_of(workspace: Path, record: dict, commit: str) -> tuple[Path | None, list[str]]:
    """A checkout of this repository that holds the commit of the build."""
    here = [workspace / str(where).replace("/", "\\") for where in record.get("checkouts", [])]
    live = [path for path in here if (path / ".git").exists()]
    if not live:
        return None, [f"no checkout of it in this workspace "
                      f"({', '.join(str(path) for path in here) or 'none named'})"]
    holding = [path for path in live
               if git(path, "rev-parse", "--verify", "--quiet", f"{commit}^{{commit}}").strip()]
    if not holding:
        return None, [f"no checkout of it holds {commit[:12]}, the commit of this build"]
    return holding[0].resolve(), []


def pinned_forks(tree: Path, commit: str, record: dict, names: dict[str, str]) -> list[tuple[str, str, str]]:
    """Each fork that this one brings in as a submodule: its name here, its name and its commit.

    The engine gate reads the files of such a fork at the commit that the holder pins. The
    classification of that fork is read here, because a classification of another commit describes
    another set of files, and then nothing says what the files in the package are.
    """
    out = []
    for where, called in sorted(record.get("submodules", {}).items()):
        name = names.get(str(called))
        if not name:
            continue
        pin = ps.submodule_pin_at(tree, commit, str(where))
        out.append((str(where), name, pin))
    return out


def problems_of(tree: Path, commit: str, origin: dict) -> list[str]:
    """What stands between this checkout and an answer about the files of the package."""
    problems = []
    head = git(tree, "rev-parse", "HEAD").strip()
    if head != commit:
        problems.append(f"{tree} stands at {head[:12]} and the package is built from {commit[:12]}")
    # A submodule of the fork stands at its own commit, and the engine gate reads the files of that
    # commit. The question here is about the files of this repository.
    dirty = [line[3:] for line in git(tree, "status", "--porcelain",
                                      "--ignore-submodules=all").splitlines()
             if line and not line.startswith("??")]
    if dirty:
        problems.append(f"{tree} holds {len(dirty)} file(s) that are not committed, the first is "
                        f"{dirty[0]}")
    stored = str(origin.get("head", ""))
    if stored != commit:
        problems.append(f"the classification was written at {stored[:12] or 'no commit'} and the "
                        f"package is built from {commit[:12]}: write it again for this commit "
                        f"(tools/quality/licence_origin.py)")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sources", required=True, help="the build record of this release")
    parser.add_argument("--workspace", required=True, help="the workspace root of the checkouts")
    parser.add_argument("--repo", required=True, help="the root of this repository")
    args = parser.parse_args(argv)

    workspace = Path(args.workspace).resolve()
    repo = Path(args.repo).resolve()
    data = lt.load_data(repo / "tools" / "quality" / "licence_tags.toml")
    sources = json.loads(Path(args.sources).read_text(encoding="utf-8"))

    names = fork_names(data)
    repositories = sources.get("repositories", {})
    built, problems = built_repos(sources)
    checked = 0
    for where, commit in sorted(built.items()):
        name = names.get(where)
        if not name:
            continue
        record = repositories.get(where)
        if not record:
            problems.append(f"{where}: the build record names no repository of this name")
            continue
        tree, trouble = checkout_of(workspace, record, commit)
        problems += [f"{where}: {line}" for line in trouble]
        if tree is None:
            continue
        origin = lt.load_origin(name, "")
        here = problems_of(tree, commit, origin)
        problems += [f"{where}: {line}" for line in here]
        if here:
            continue
        print(f"fork-licences: {where} at {commit[:12]} ({tree})")
        if lt.main(["check", "--repo", name, "--tree", str(tree), "--main-root", str(repo)]):
            problems.append(f"{where}: the licence check of this commit failed (see above)")
        checked += 1
        # The forks that come in as a submodule of this one. Their files go into the same binaries,
        # so the classification of each of them must describe the commit that the build pins.
        for at, called, pin in pinned_forks(tree, commit, record, names):
            if not pin:
                problems.append(f"{where}: {commit[:12]} pins no commit at {at}, and the build "
                                f"record names {called} there")
                continue
            stored = str(lt.load_origin(called, "").get("head", ""))
            if stored != pin:
                problems.append(f"{called}: the classification was written at "
                                f"{stored[:12] or 'no commit'} and this package holds {pin[:12]}, "
                                f"the commit that {where} pins at {at}: write it again for that "
                                f"commit (tools/quality/licence_origin.py)")
                continue
            print(f"fork-licences: {called} at {pin[:12]} (pinned by {where} at {at})")
            checked += 1

    for problem in problems:
        print(f"FAIL fork-licences: {problem}")
    if problems:
        return 1
    print(f"fork-licences: {checked} fork(s) checked at the commit of this build")
    return 0


if __name__ == "__main__":
    sys.exit(main())
