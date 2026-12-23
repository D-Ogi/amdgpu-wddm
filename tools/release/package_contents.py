# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The table "what is in this package" of the driver package, and its check.

A reader of the zip or of the USB stick asks three questions about each file: which version is it,
under which licence does it come, and where is the source. THIRD-PARTY.md answers a different
question, which is which code of another project is in a file and under which terms. This tool
writes the first answer as files/CONTENTS.md of the package, out of two records that the release
already has: tools/release/release-sources.json of the repository, which names the repository and
the commit of each built file, and files/manifest.json of the package, which names the version and
the hash of each file that the package holds.

`write` needs the repository, because only the repository holds release-sources.json.
`check` needs nothing but the package: it reads CONTENTS.md and manifest.json beside it, and it
makes no network request. A link in the document is good when the file is in the package and in the
manifest, when a licence text is in licenses/ of the package, and when a commit stands in the
repository table of the same document. The commit itself is not asked of GitHub: a check that needs
the network is a check that fails on a train.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import tomllib
from pathlib import Path, PurePosixPath

HEADER = "# What is in this package"
ROW = re.compile(r"^\| `([^`]+)` \| ([^|]*) \| ([^|]*) \| ([^|]*) \| ([^|]*) \|$")
REPO_ROW = re.compile(r"^\| `([^`]+)` \| <(https://[^>]+)> \| `([0-9a-f]{7,40})` \|$")
COMMIT = re.compile(r"`([0-9a-f]{7,40})`")
LICENCE_FILE = re.compile(r"^\| `licenses/([\w.+-]+)` \|", re.M)


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def read_data(path: Path) -> dict:
    return tomllib.loads(path.read_text(encoding="utf-8"))


def short(commit: str) -> str:
    return commit[:12]


def source_entry(path: str, built: dict[str, list[dict]]) -> dict:
    """The record of release-sources.json for one file of the package.

    The package holds a file under its install path and release-sources.json under its payload
    path, and the two differ by a folder: payload/kmd/d3d12/x.dll against payload/d3d12/x.dll. The
    longest common tail of the two paths decides, as it does in pdb_sources.py, so neither tool
    needs a table of pairs that a new folder would make stale.
    """
    parts = path.split("/")
    best: dict = {}
    best_depth = 0
    for entry in built.get(parts[-1], []):
        want = entry["path"].split("/")
        depth = 0
        while depth < min(len(want), len(parts)) and want[-1 - depth] == parts[-1 - depth]:
            depth += 1
        if depth > best_depth:
            best, best_depth = entry, depth
    return best


def rows_of(sources: dict, manifest: dict, data: dict, flavour: str) -> list[dict]:
    """One row for each file of the package, in the order of the manifest."""
    built: dict[str, list[dict]] = {}
    for entry in sources.get("files", []):
        if flavour == "release" and "/lab/" in entry.get("source", ""):
            continue
        built.setdefault(entry["path"].split("/")[-1], []).append(entry)
    version = {component["package_path"]: component.get("version")
               for component in manifest.get("components", [])}
    licence_of = licence_table(data)

    out = []
    for component in manifest.get("components", []):
        # A file that the installer downloads, such as an AMD firmware blob, has no path in the
        # package. Its row names the install path and says where the file comes from.
        path = component["package_path"] or component.get("install_path", "").replace("\\", "/")
        in_package = bool(component["package_path"])
        entry = source_entry(path, built) if in_package else {}
        origin = entry.get("built_from", {})
        repo = origin.get("repo", "")
        out.append({
            "path": path,
            "role": component.get("role", ""),
            "version": version.get(path) or manifest.get("version", ""),
            "licence": licence_of.get(repo, licence_of.get("", "")),
            "repo": repo,
            "commit": origin.get("commit", ""),
            "sha256": component.get("sha256", ""),
            "in_package": in_package,
        })
    return out


def licence_table(data: dict) -> dict[str, str]:
    """The licence of the work of this project in each repository, by its release name.

    tools/quality/licence_tags.toml holds the identifier of each repository, and this tool reads it
    from there. A second list of licence names would be a second place to be wrong.
    """
    out: dict[str, str] = {}
    for name, entry in data["repo"].items():
        key = entry.get("release_name", name)
        out[key] = data["identifier"][entry["ours"]]
        if name == "main":
            out[""] = out[key]
    return out


def document(sources: dict, manifest: dict, data: dict, flavour: str) -> str:
    rows = rows_of(sources, manifest, data, flavour)
    repos = sources.get("repositories", {})
    used = sorted({row["repo"] for row in rows if row["repo"]})

    lines = [HEADER, ""]
    lines.append(f"Package `{manifest.get('name', '')}`, version `{manifest.get('version', '')}`, "
                 f"flavour `{manifest.get('flavour', '')}`, built `{manifest.get('built_utc', '')}`.")
    lines.append("")
    lines.append("Each row names one file of this package: what it is, its version, the licence of "
                 "the work of this project in it, and the source it was built from.")
    lines.append("The licence text of each row is in `licenses/` of this package. `THIRD-PARTY.md` "
                 "names the code of other projects inside these files and the terms of that code.")
    lines.append("")
    lines.append("| File | Role | Version | Licence | Built from |")
    lines.append("|---|---|---|---|---|")
    for row in rows:
        origin = f"`{row['repo']}` `{short(row['commit'])}`" if row["commit"] else "-"
        name = f"`{row['path']}`" if row["in_package"] else f"`{row['path']}` (downloaded)"
        lines.append(f"| {name} | {row['role']} | {row['version'] or '-'} | "
                     f"{row['licence']} | {origin} |")
    lines.append("")
    lines.append("## Where the sources are")
    lines.append("")
    lines.append("| Repository | Address | Commit |")
    lines.append("|---|---|---|")
    for name in used:
        entry = repos.get(name, {})
        commits = sorted({row["commit"] for row in rows if row["repo"] == name})
        for commit in commits:
            lines.append(f"| `{name}` | <{entry.get('url', '')}> | `{commit}` |")
    lines.append("")
    lines.append("## Where a file without a build record comes from")
    lines.append("")
    lines.append("A file that the release copies instead of building, such as a script or a "
                 "redistributable of another project, has no build commit of its own.")
    lines.append("The sentence of its role says where it comes from, and `THIRD-PARTY.md` holds "
                 "its terms and its licence text.")
    lines.append("")
    lines.append("| Role | Source |")
    lines.append("|---|---|")
    for role in sorted({row["role"] for row in rows if not row["commit"]}):
        said = manifest.get("sources", {}).get(role.replace("-", "_"), "")
        lines.append(f"| {role} | {said or 'see THIRD-PARTY.md of this package'} |")
    lines.append("")
    lines.append("## The licence texts of this package")
    lines.append("")
    lines.append("| Text | From | Commit |")
    lines.append("|---|---|---|")
    for entry in manifest.get("licenses", []):
        name = PurePosixPath(entry["file"]).name
        lines.append(f"| `licenses/{name}` | `{entry.get('repository', '')}` "
                     f"`{entry.get('path', '')}` | `{entry.get('ref', '')}` |")
    lines.append("")
    return "\n".join(lines)


def third_party_names(package: Path, path: str) -> bool:
    """Whether THIRD-PARTY.md of the package holds a row for this file.

    A file without a build record must have one: that document names the code of other projects in
    it and the licence text that applies. build-release.ps1 refuses a package whose THIRD-PARTY.md
    has no row for a payload file, so this is a check of the two documents against each other.
    """
    document = package / "THIRD-PARTY.md"
    if not document.is_file():
        return False
    return f"`{PurePosixPath(path).name}`" in document.read_text(encoding="utf-8", errors="replace")


def check(package: Path, contents: Path) -> list[str]:
    """Every link of the document, without the network."""
    problems: list[str] = []
    manifest = read_json(package / "manifest.json")
    text = contents.read_text(encoding="utf-8")
    if not text.startswith(HEADER):
        problems.append(f"{contents.name}: the first line is not {HEADER!r}")

    known_files = {entry["path"] for entry in manifest.get("files", [])}
    known_components = {component["package_path"] for component in manifest.get("components", [])
                        if component["package_path"]}
    repo_commits = {match.group(3) for match in
                    (REPO_ROW.match(line) for line in text.splitlines()) if match}
    licence_files = {PurePosixPath(entry["file"]).name for entry in manifest.get("licenses", [])}

    seen = set()
    for line in text.splitlines():
        row = ROW.match(line)
        if row and row.group(1) not in ("File", "Text", "Repository"):
            path = row.group(1)
            if path.endswith(".md") or path.startswith("licenses/"):
                continue
            if "(downloaded)" in line:
                # A file that the installer downloads is not in the package; manifest.json names
                # it by its install path and the row says so.
                seen.add(path)
                continue
            seen.add(path)
            if path not in known_components and path not in known_files:
                problems.append(f"the row of {path} names a file that manifest.json does not hold")
            elif not (package / path.replace("/", "\\")).is_file():
                problems.append(f"the row of {path} names a file that the package does not hold")
            if (" | - |" in line and not third_party_names(package, path)
                    and path not in known_files):
                problems.append(f"the row of {path} names no build commit, and the package records "
                                f"the file neither in THIRD-PARTY.md nor in manifest.json")
            for commit in COMMIT.findall(line):
                if not any(known.startswith(commit) for known in repo_commits):
                    problems.append(f"the row of {path} names the commit {commit}, "
                                    f"which no repository of this document names")
    for name in LICENCE_FILE.findall(text):
        if name not in licence_files:
            problems.append(f"licenses/{name} is not a licence text of manifest.json")
        elif not (package / "licenses" / name).is_file():
            problems.append(f"licenses/{name} is not in the package")
    for path in sorted(known_components - seen):
        problems.append(f"{path} of manifest.json has no row")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("write", "check"))
    parser.add_argument("--package", required=True,
                        help="the files/ folder of an unpacked package")
    parser.add_argument("--sources", default="", help="tools/release/release-sources.json")
    parser.add_argument("--manifest", default="",
                        help="the manifest to read, manifest.json of the package by default; the "
                             "release writes the table before the file list of the manifest is "
                             "made, so that the package records the table like every other file")
    parser.add_argument("--contents", default="",
                        help="the document to write or to read, CONTENTS.md of the package by "
                             "default")
    parser.add_argument("--data", default="",
                        help="tools/quality/licence_tags.toml, which holds the licence names")
    parser.add_argument("--flavour", default="release")
    args = parser.parse_args(argv)

    package = Path(args.package)
    contents = Path(args.contents) if args.contents else package / "CONTENTS.md"

    if args.command == "write":
        if not args.sources or not args.data:
            parser.error("write needs --sources and --data")
        manifest = Path(args.manifest) if args.manifest else package / "manifest.json"
        text = document(read_json(Path(args.sources)), read_json(manifest),
                        read_data(Path(args.data)), args.flavour)
        contents.parent.mkdir(parents=True, exist_ok=True)
        contents.write_text(text, encoding="utf-8", newline="\r\n")
        print(f"package_contents: {contents} written, "
              f"{len([l for l in text.splitlines() if l.startswith('| `')])} row(s)")
        return 0

    problems = check(package, contents)
    for problem in problems:
        print(f"  {problem}")
    print(f"package_contents: {len(problems)} problem(s) in {contents}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
