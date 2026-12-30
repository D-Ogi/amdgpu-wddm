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

# One definition of "this path is in that area of the repository" for the whole project: the
# quality tool holds it, and the areas that it reads are the areas of licence_tags.toml.
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "quality"))

import licence_tags  # noqa: E402

# One rule for the name of a payload file in THIRD-PARTY.md, which that tool holds and checks.
sys.path.insert(0, str(Path(__file__).resolve().parent))

import third_party_doc  # noqa: E402

HEADER = "# What is in this package"
# The licence cell of a file that is not work of this project. The document says where to read the
# terms of such a file, and the check needs the package to name it in THIRD-PARTY.md.
FOREIGN = "see `THIRD-PARTY.md`"
ROW = re.compile(r"^\| `([^`]+)` \| ([^|]*) \| ([^|]*) \| ([^|]*) \| ([^|]*) \|$")
REPO_ROW = re.compile(r"^\| `([^`]+)` \| <(https://[^>]+)> \| `([0-9a-f]{7,40})` \|$")
# The last cell of a row of a file that this project built: the repository and the commit together.
SOURCE_CELL = re.compile(r"^`([^`]+)` `([0-9a-f]{7,40})`$")
LICENCE_FILE = re.compile(r"^\| `licenses/([\w.+-]+)` \|", re.M)


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def read_data(path: Path) -> dict:
    return tomllib.loads(path.read_text(encoding="utf-8"))


def short(commit: str) -> str:
    return commit[:12]


def package_rule(path: str) -> tuple[str, str]:
    """What a file of the package is, and the licence key of the work of this project in it.

    A release puts more in the package than the files that it builds: the installer, the documents,
    the command files, the signing certificate and the records of the build itself. Each of them is
    work of this project. The rules here name them, and the second half of a rule names a licence
    key when the file is not under the licence of the repository alone. The loader and the TPM
    programs are such files: they carry the additional terms of LICENSE-EFI-TPM.md.

    A file that no rule and no build record covers gives ("", ""). The caller stops the build then,
    because a row without a source says nothing to a reader.
    """
    rules = (
        ("payload/efi/", "a file of the EFI loader kit", "efi_tpm"),
        ("payload/tpm/", "a file of the TPM module", "efi_tpm"),
        ("payload/tools/", "a program or a script of this project", ""),
        ("payload/cert/", "the signing certificate of this release", ""),
        ("payload/system-tuning/", "a script of the system tuning", ""),
        ("payload/control/nagi-wallpaper", "a picture of this project", "marks"),
        ("payload/control/", "a file of the control application", ""),
        ("installer/", "a file of the installer", ""),
    )
    for prefix, role, licence in rules:
        if path.startswith(prefix):
            return role, licence
    if path == "../setup.exe":
        return "the setup window of this release", ""
    if path == "../setup.exe.config":
        return "the settings of the setup window", ""
    if path == "CONTENTS.md":
        return "the table of this package", ""
    if path == "manifest.json":
        return "the record of the files of this package", ""
    if path == "compatibility.json":
        return "the compatibility record of this package", ""
    if path.startswith("payload/kmd/") and path.endswith(".inf"):
        return "the setup information of a driver set", ""
    if path.endswith(".cat"):
        return "the catalogue of a driver set", ""
    if path.endswith(".cmd"):
        return "a command file of this package", ""
    if path == "NOTICE" or path.endswith(".md"):
        return "a document of this package", ""
    return "", ""


def prior_identifier(data: dict, key: str) -> str:
    """The identifier of the terms that a fork stated before the change of terms.

    The key is read from both tables of the data file, because the terms of a fork can be a licence
    that this project also uses now: vkd3d-proton stated LGPL-2.1-or-later, which is the licence of
    the Direct3D 12 engine of this project as well, so that identifier stands in the table of ours.
    The two tables stay apart for the question they answer, which is whether a licence line in a file
    is a line of ours or the line of an author, and that question reads the table of ours alone.
    """
    for table in ("identifier", "other_identifier"):
        if key in data.get(table, {}):
            return str(data[table][key])
    raise KeyError(f"licence_tags.toml holds no identifier '{key}' "
                   f"in [identifier] or in [other_identifier]")


def fork_licence(data: dict, manifest: dict, repo: str, commit: str, entry: dict) -> str:
    """The licence of the work of this project in a file of a fork, at the commit of the build.

    A fork states the terms of this project from the commit that adds its NOTICE file, and the
    release pulls that NOTICE into licenses/ of the package at the same commit. A build from an
    earlier commit of the fork therefore carries no such NOTICE, and the work of this project in it
    keeps the terms that the fork stated then. The package itself answers the question, so this
    needs neither the network nor a checkout of the fork.
    """
    for text in manifest.get("licenses", []):
        named = str(text.get("repository", "")).split("/")[-1]
        if named == repo and PurePosixPath(text.get("path", "")).name == "NOTICE":
            if str(text.get("ref", "")) == commit:
                return data["identifier"][entry["ours"]]
    return prior_identifier(data, entry["terms_before"])


def repo_entry(data: dict, repo: str) -> dict:
    for name, entry in data["repo"].items():
        if entry.get("release_name", name) == repo:
            return entry
    return {}


def licence_of(data: dict, manifest: dict, repo: str, commit: str, recipe: str,
               path: str) -> tuple[str, str]:
    """The licence of one row, and a problem when no record of this project answers for it."""
    main = repo_entry(data, data["repo"]["main"].get("release_name", "main"))
    if repo and repo != main.get("release_name"):
        entry = repo_entry(data, repo)
        if not entry or "terms_before" not in entry:
            return "", f"the repository {repo} has no licence record in licence_tags.toml"
        return fork_licence(data, manifest, repo, commit, entry), ""
    if repo:
        # A file that this repository builds: the area of its recipe answers, so the loader and the
        # TPM programs get the terms of LICENSE-EFI-TPM.md and not the project licence alone.
        for area in data["repo"]["main"].get("area", []):
            if recipe and licence_tags.matches_any(recipe, area["paths"]):
                return data["identifier"][area["ours"]], ""
        return data["identifier"][main["ours"]], ""
    role, key = package_rule(path)
    if not role:
        return "", (f"{path} has no build record and no rule of this tool names it, "
                    f"so its source is not known")
    return data["identifier"][key or main["ours"]], ""


def rows_of(sources: dict, manifest: dict, data: dict,
            flavour: str) -> tuple[list[dict], list[str]]:
    """One row for each file of the package, in the order of the manifest.

    A component of the manifest names the payload path that the build took the file from, so the
    build record of release-sources.json is found by that path and not by the name of the file. A
    renamed file keeps its source this way: amdgpu_wddm_vkd3d32.dll is the x86 engine under another
    name, and a search by name would give it the x64 record or none.
    """
    built = {entry["path"]: entry for entry in sources.get("files", [])
             if not (flavour == "release" and "/lab/" in entry.get("source", ""))}
    recipe = manifest.get("recipe", {})
    problems: list[str] = []

    out = []
    seen = set()
    for component in manifest.get("components", []):
        # A file that the installer downloads, such as an AMD firmware blob, has no path in the
        # package. Its row names the install path and says where the file comes from.
        path = component["package_path"] or component.get("install_path", "").replace("\\", "/")
        in_package = bool(component["package_path"])
        source = component.get("source_path") or ""
        entry = built.get(source, {}) if in_package else {}
        if in_package and source and source not in built and source != path:
            problems.append(f"the build record of {source} is not in release-sources.json, "
                            f"and the package holds that file as {path}")
        # A file that this release copies from another project, such as a redistributable or an
        # upstream tool, has a record with a source and no build of ours. It gets no licence of
        # this project: THIRD-PARTY.md of the package holds its terms.
        origin = entry.get("built_from", {})
        foreign = not in_package or (bool(entry) and not origin)
        if foreign:
            licence, problem = FOREIGN, ""
            repo, commit = "", ""
        else:
            # A component that this build copies instead of building, such as a script of the
            # installer, comes from the repository of the recipe at the commit of this build.
            repo = origin.get("repo", "") or recipe.get("repo", "")
            commit = origin.get("commit", "") or recipe.get("commit", "")
            licence, problem = licence_of(data, manifest, origin.get("repo", ""), commit,
                                          origin.get("recipe", ""), path)
        if problem:
            problems.append(problem)
        if in_package:
            seen.add(path)
        out.append({
            "path": path,
            "role": component.get("role", ""),
            "version": component.get("version") or manifest.get("version", ""),
            "licence": licence,
            "repo": repo,
            "commit": commit,
            "sha256": component.get("sha256", ""),
            "in_package": in_package,
        })

    # The rest of the package: every file that the build puts there and no component names.
    for record in manifest.get("files", []):
        path = record["path"]
        if path in seen or path.startswith("licenses/"):
            continue
        seen.add(path)
        role, _ = package_rule(path)
        licence, problem = licence_of(data, manifest, "", "", "", path)
        if problem:
            problems.append(problem)
        out.append({
            "path": path,
            "role": role,
            # A file of the package that has no version of its own goes out with the package, so
            # the version of the package is its version. A dash said nothing to a reader.
            "version": manifest.get("version", ""),
            "licence": licence,
            "repo": recipe.get("repo", ""),
            "commit": recipe.get("commit", ""),
            "sha256": record.get("sha256", ""),
            "in_package": True,
        })

    # This document and manifest.json are the last files that the build writes, so no file list of
    # the build holds them. The table still names them: they are in the package that a reader has.
    for late in ("CONTENTS.md", "manifest.json"):
        if late in seen:
            continue
        out.append({"path": late, "role": package_rule(late)[0],
                    "version": manifest.get("version", ""),
                    "licence": data["identifier"][data["repo"]["main"]["ours"]],
                    "repo": recipe.get("repo", ""), "commit": recipe.get("commit", ""),
                    "sha256": "", "in_package": True})

    # The files of the top folder of the unpacked release, beside this one. The setup window is
    # what a reader starts, so the table of the package names it and the settings beside it. Their
    # path begins with `../`, which is where a reader of this folder finds them.
    setup = manifest.get("setup") or {}
    for record in (setup, setup.get("config") or {}):
        name = str(record.get("file", ""))
        if not name:
            continue
        path = "../" + name
        out.append({"path": path, "role": package_rule(path)[0],
                    "version": manifest.get("version", ""),
                    "licence": data["identifier"][data["repo"]["main"]["ours"]],
                    "repo": recipe.get("repo", ""), "commit": recipe.get("commit", ""),
                    "sha256": str(record.get("sha256", "")), "in_package": True})
    return out, problems


def document(sources: dict, manifest: dict, data: dict, flavour: str) -> tuple[str, list[str]]:
    rows, problems = rows_of(sources, manifest, data, flavour)
    repos = sources.get("repositories", {})
    used = sorted({row["repo"] for row in rows if row["repo"]})

    lines = [HEADER, ""]
    lines.append(f"Package `{manifest.get('name', '')}`, version `{manifest.get('version', '')}`, "
                 f"flavour `{manifest.get('flavour', '')}`, built `{manifest.get('built_utc', '')}`.")
    lines.append("")
    lines.append("Each row names one file of this package: what it is, its version, the licence of "
                 "the work of this project in it, and the source it was built from.")
    lines.append("The licence text of each row is in `licenses/` of this package, and the last "
                 "table of this document names the source of each text.")
    lines.append("`THIRD-PARTY.md` names the code of other projects inside these files and the "
                 "terms of that code.")
    lines.append("A path that begins with `../` lies in the top folder of the unpacked release, "
                 "beside the folder that this document is in.")
    lines.append("")
    lines.append("| File | Role | Version | Licence | Built from |")
    lines.append("|---|---|---|---|---|")
    for row in rows:
        origin = f"`{row['repo']}` `{short(row['commit'])}`" if row["commit"] else "-"
        role = row["role"] if row["in_package"] else f"{row['role']} (downloaded)"
        lines.append(f"| `{row['path']}` | {role} | {row['version'] or '-'} | "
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
    return "\n".join(lines), problems


def third_party_names(package: Path, path: str, source: str = "") -> bool:
    """Whether THIRD-PARTY.md of the package holds a row for this file.

    A file without a build record must have one: that document names the code of other projects in
    it and the licence text that applies. The document names a file by the rule of
    third_party_doc.document_token, and it names the file as the build takes it, which is the source
    path of the component: the package puts the same file under another path, and for some files
    under another name as well.
    """
    document = package / "THIRD-PARTY.md"
    if not document.is_file():
        return False
    text = document.read_text(encoding="utf-8", errors="replace")
    return any(f"`{third_party_doc.document_token(name)}`" in text
               for name in (source, path) if name)


# The documents of terms that every package carries. A reader opens them where they lie, so each
# link in them must answer from there.
TERMS_DOCUMENTS = ("LICENSE.md", "LICENSE-EFI-TPM.md", "NOTICE", "THIRD-PARTY.md", "CONTENTS.md")
LINK = re.compile(r"\[[^\]]*\]\(([^)\s]+)\)")


def link_check(package: Path) -> list[str]:
    """Each link of a document of terms answers from the folder that the document lies in.

    The release puts the same text in more than one folder: LICENSE.md in the root of the package
    and again in licenses/. A link that answers in the repository leads nowhere from the second
    copy, and the reader of that copy is the one who needs the terms it points at.
    """
    problems: list[str] = []
    files = [package / name for name in TERMS_DOCUMENTS]
    files += sorted(package.glob("licenses/*.md"))
    for document in files:
        if not document.is_file():
            continue
        text = document.read_text(encoding="utf-8", errors="replace")
        for target in LINK.findall(text):
            if target.startswith(("http://", "https://", "#", "mailto:")):
                continue
            if not (document.parent / target.split("#")[0]).exists():
                problems.append(f"{document.name}: the link to {target} answers nothing from "
                                f"{document.parent.name or 'the root of the package'}")
    return problems


def file_of(package: Path, path: str) -> Path:
    """Where a path of the table lies. A path that begins with `../` is in the top folder."""
    if path.startswith("../"):
        return package.parent / path[3:].replace("/", "\\")
    return package / path.replace("/", "\\")


def top_files(manifest: dict) -> list[str]:
    """The paths of the table for the files of the top folder of the unpacked release."""
    setup = manifest.get("setup") or {}
    return ["../" + str(record.get("file", ""))
            for record in (setup, setup.get("config") or {}) if record.get("file")]


def expected_rows(manifest: dict) -> dict[str, dict]:
    """What the table must say about each file, out of manifest.json.

    The path alone was the whole identity of a row, so a row with the role, the version or the
    source of another file passed. The record of a file here holds what the writer of the table
    puts in its row, except the licence, which comes from the data file of the licences.
    """
    version = str(manifest.get("version", ""))
    out: dict[str, dict] = {}
    for component in manifest.get("components", []):
        in_package = bool(component["package_path"])
        path = component["package_path"] or component.get("install_path", "").replace("\\", "/")
        role = str(component.get("role", ""))
        out[path] = {"role": role if in_package else f"{role} (downloaded)",
                     "version": str(component.get("version") or version),
                     "downloaded": not in_package}
    for entry in manifest.get("files", []):
        path = entry["path"]
        if path in out or path.startswith("licenses/"):
            continue
        out[path] = {"role": package_rule(path)[0], "version": version, "downloaded": False}
    for path in ["CONTENTS.md", "manifest.json", *top_files(manifest)]:
        out.setdefault(path, {"role": package_rule(path)[0], "version": version,
                              "downloaded": False})
    return out


def check(package: Path, contents: Path) -> list[str]:
    """Every link of the document, without the network."""
    problems: list[str] = link_check(package)
    manifest = read_json(package / "manifest.json")
    text = contents.read_text(encoding="utf-8")
    if not text.startswith(HEADER):
        problems.append(f"{contents.name}: the first line is not {HEADER!r}")

    known_files = {entry["path"] for entry in manifest.get("files", [])}
    known_components = {component["package_path"] for component in manifest.get("components", [])
                        if component["package_path"]}
    repo_commits = {(match.group(1), match.group(3)) for match in
                    (REPO_ROW.match(line) for line in text.splitlines()) if match}
    wanted = expected_rows(manifest)
    licence_files = {PurePosixPath(entry["file"]).name for entry in manifest.get("licenses", [])}
    # The path that the build took each file from: THIRD-PARTY.md names a file that way, and the
    # package holds it under its install path, sometimes under another name as well.
    source_of = {component["package_path"]: str(component.get("source_path", ""))
                 for component in manifest.get("components", []) if component["package_path"]}

    # The whole set of rows against the whole package, in both directions: a row that names no file
    # of the package, and a file of the package that no row names. The table answers "what is in
    # this package", so a file that it passes over is as bad as a row that invents one.
    expected = {component["package_path"] or component.get("install_path", "").replace("\\", "/")
                for component in manifest.get("components", [])}
    expected |= {entry["path"] for entry in manifest.get("files", [])
                 if not entry["path"].startswith("licenses/")}
    expected.add("manifest.json")
    # The setup window and the settings beside it: manifest.json names them, and they lie in the
    # top folder of the unpacked release, outside the folder that the rest of the manifest holds.
    expected |= set(top_files(manifest))

    seen = set()
    for line in text.splitlines():
        row = ROW.match(line)
        if row and row.group(1) not in ("File", "Text", "Repository"):
            path = row.group(1)
            if path.startswith("licenses/"):
                continue
            if path in seen:
                problems.append(f"the table has more than one row for {path}")
            seen.add(path)
            # What the row says of the file, against the record of manifest.json. This stands
            # before the rest: a row that said "(downloaded)" of a file of the package was read no
            # further, and the role of that row is the one thing that gives it away.
            problems += row_says(path, row, wanted.get(path), repo_commits)
            if "(downloaded)" in line:
                # A file that the installer downloads is not in the package; manifest.json names
                # it by its install path and the row says so.
                continue
            if (path not in known_components and path not in known_files
                    and path != "manifest.json" and path not in top_files(manifest)):
                problems.append(f"the row of {path} names a file that manifest.json does not hold")
            elif not file_of(package, path).is_file():
                problems.append(f"the row of {path} names a file that the package does not hold")
            if (FOREIGN in line
                    and not third_party_names(package, path, source_of.get(path, ""))):
                problems.append(f"the row of {path} says that the file is not work of this "
                                f"project, and THIRD-PARTY.md of the package has no row for it")
    for name in LICENCE_FILE.findall(text):
        if name not in licence_files:
            problems.append(f"licenses/{name} is not a licence text of manifest.json")
        elif not (package / "licenses" / name).is_file():
            problems.append(f"licenses/{name} is not in the package")
    # The licence texts in the other direction: a text of the package that the last table of the
    # document passes over leaves a reader with a file in licenses/ and no word of where it is from.
    named = set(LICENCE_FILE.findall(text))
    for name in sorted(licence_files - named):
        problems.append(f"licenses/{name} is a licence text of manifest.json and the document "
                        f"names no source of it")
    for path in sorted(expected - seen):
        problems.append(f"{path} of this package has no row")
    return problems


def row_says(path: str, row: re.Match, wanted: dict | None,
             repo_commits: set[tuple[str, str]]) -> list[str]:
    """Whether one row says of a file what manifest.json says of it.

    The source of a row is read as a pair: a commit of another repository of the same document
    passed when the two were read one at a time. A row of the table that names no repository names
    a file that this project did not build, and the role of the file says where it comes from.
    """
    problems = []
    role, version = row.group(2).strip(), row.group(3).strip()
    if wanted is None:
        return problems
    if role != wanted["role"]:
        problems.append(f"the row of {path} says the role is {role!r} and manifest.json says "
                        f"{wanted['role']!r}")
    if version != (wanted["version"] or "-"):
        problems.append(f"the row of {path} says the version is {version!r} and manifest.json says "
                        f"{wanted['version'] or '-'!r}")
    source = row.group(5).strip()
    pair = SOURCE_CELL.match(source)
    if pair:
        repo, commit = pair.group(1), pair.group(2)
        if not any(name == repo and known.startswith(commit) for name, known in repo_commits):
            problems.append(f"the row of {path} names {repo} at {commit}, and no row of the table "
                            f"of the sources names that repository at that commit")
    elif source != "-" and FOREIGN not in source:
        problems.append(f"the row of {path} says the source is {source!r}, which is neither a "
                        f"repository with a commit nor a dash")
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
        text, problems = document(read_json(Path(args.sources)), read_json(manifest),
                                  read_data(Path(args.data)), args.flavour)
        if problems:
            # No table at all is better than a table that gives a file of unknown source the
            # licence of this project. The build stops here and the package is not made.
            for problem in problems:
                print(f"  {problem}")
            print(f"package_contents: {len(problems)} file(s) of the package have no known source")
            return 1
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
