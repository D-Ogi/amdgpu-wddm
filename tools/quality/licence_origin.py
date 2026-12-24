# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Origin scan of a fork: which files hold our content, foreign content, or both.

The scan reads one Git repository. It compares the fork head with the upstream base and
puts each added or changed file in one class:

  ours     only our content
  mixed    our content and content of somebody else
  foreign  nothing of ours

Two tests decide the class:

1. Authors. The scan reads the author of each commit that touches the file between the
   base and the head. A file with no commit of ours is foreign. A file with a commit of
   ours and a commit of another person is mixed.
2. Content. A changed file keeps lines of the upstream version, so it is mixed. An added
   file is mixed when a block of its lines comes from the upstream tree. An added file
   whose bytes are the bytes of an upstream version of the same path is foreign.

The scan writes one JSON file for each repository. `licence_tags.py` reads that file and
never repeats this work, because a scan of a large tree needs minutes and a gate needs
seconds.

The content test ignores boilerplate. It compares windows of normalized lines and counts
a window only when the window holds enough text to be code and not a licence header, an
include list or a row of braces.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

# A window of this many normalized lines is the unit of the content test.
WINDOW = 10
# A window counts only with this many substantial lines and this much text in it.
MIN_SUBSTANTIAL = 6
MIN_CHARS = 250

# Lines that say nothing about the origin of a file.
BOILERPLATE = {
    "{", "}", "};", "})", "}),", "*/", "/*", "/**", "*", "//", "#endif", "#else",
    "#pragma once", "return;", "break;", "continue;", "else", "#if 0", "public:",
    "private:", "protected:", "end", "fi", "done", "'''", '"""', "[", "]", "(", ")",
}

# File name ends that the content test reads. Other files hold data, not code.
TEXT_SUFFIXES = {
    ".c", ".h", ".cpp", ".hpp", ".cc", ".cxx", ".hh", ".inc", ".m", ".mm",
    ".py", ".rs", ".go", ".java", ".cs", ".sh", ".ps1", ".psm1", ".cmd", ".bat",
    ".build", ".am", ".ac", ".mk", ".cmake", ".txt", ".md", ".rst", ".yml", ".yaml",
    ".json", ".xml", ".def", ".in", ".comp", ".frag", ".vert", ".rgen", ".glsl",
    ".hlsl", ".vk", ".cl", ".l", ".y", ".ll", ".td", ".rb", ".pl", ".conf", ".ini",
    ".wrap", ".toml", ".cfg", ".gitignore", ".gitattributes", ".rc", ".manifest",
}


def git(repo: str, *args: str, binary: bool = False):
    """Run one Git command in `repo` and return its output."""
    out = subprocess.run(
        ("git", "-C", repo) + args,
        check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ).stdout
    if binary:
        return out
    return out.decode("utf-8", "replace")


def is_text_path(path: str) -> bool:
    name = path.rsplit("/", 1)[-1]
    if name.startswith(".") and "." not in name[1:]:
        return name in (".gitignore", ".gitattributes", ".editorconfig")
    dot = name.rfind(".")
    if dot < 0:
        return name in ("meson", "Makefile", "COPYING", "LICENSE", "NOTICE", "README")
    return name[dot:].lower() in TEXT_SUFFIXES


# The line beginnings of the leading comment region. The region holds the licence header, and the
# licence header of two files says nothing about a copied block: the MIT text of Mesa alone filled
# a window of 10 substantial lines and made each new file of the WDDM2 winsys look copied.
COMMENT_STARTS = ("/*", "*", "//", "#", ";", "<!--", "--", "@rem", "rem ", "'''", '"""', "::")

# Words of a notice. A line with one of them belongs to a licence statement, not to code.
NOTICE_WORDS = ("Copyright", "SPDX-License-Identifier", "copyright notice")


def strip_header(lines: list[str]) -> list[str]:
    """Drop the leading comment region, where the licence header of a file stands."""
    index = 0
    while index < len(lines):
        stripped = lines[index].strip()
        if stripped == "" or stripped.startswith(COMMENT_STARTS):
            index += 1
            continue
        break
    return lines[index:]


def normalize(text: str) -> list[str]:
    """Return the lines of `text` that can show where the text comes from."""
    kept = []
    for line in strip_header(text.splitlines()):
        stripped = line.strip()
        if len(stripped) <= 3:
            continue
        if stripped in BOILERPLATE:
            continue
        if any(word in stripped for word in NOTICE_WORDS):
            continue
        kept.append(stripped)
    return kept


def substantial(line: str) -> bool:
    return len(line) >= 15 and not line.startswith("#include")


def windows_of(lines: list[str]):
    """Yield (start, window) for each window that holds enough text to count."""
    for start in range(0, max(0, len(lines) - WINDOW + 1)):
        window = tuple(lines[start:start + WINDOW])
        if sum(1 for line in window if substantial(line)) < MIN_SUBSTANTIAL:
            continue
        if sum(len(line) for line in window) < MIN_CHARS:
            continue
        yield start, window


def read_blobs(repo: str, specs: list[str]) -> dict[str, bytes]:
    """Read many blobs with one `git cat-file --batch` call."""
    if not specs:
        return {}
    request = "".join(spec + "\n" for spec in specs).encode()
    proc = subprocess.run(
        ("git", "-C", repo, "cat-file", "--batch"),
        input=request, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    data = proc.stdout
    result: dict[str, bytes] = {}
    pos = 0
    for spec in specs:
        end = data.find(b"\n", pos)
        if end < 0:
            break
        header = data[pos:end].decode("utf-8", "replace")
        pos = end + 1
        parts = header.split()
        if len(parts) < 3 or parts[1] != "blob":
            continue
        size = int(parts[2])
        result[spec] = data[pos:pos + size]
        pos += size + 1
    return result


def blob_ids(repo: str, specs: list[str]) -> dict[str, str]:
    """Return the object name of each spec that exists, with one Git call."""
    if not specs:
        return {}
    request = "".join(spec + "\n" for spec in specs).encode()
    proc = subprocess.run(
        ("git", "-C", repo, "cat-file", "--batch-check"),
        input=request, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    result: dict[str, str] = {}
    for line, spec in zip(proc.stdout.decode("utf-8", "replace").splitlines(), specs):
        parts = line.split()
        if len(parts) >= 2 and parts[1] == "blob":
            result[spec] = parts[0]
    return result


def authors_by_path(repo: str, base: str, head: str, ours: set[str]) -> dict[str, set[str]]:
    """Return the set of commit authors of each path between the base and the head."""
    log = git(
        repo, "log", "--no-merges", "--no-renames", "--name-only",
        "--format=%x01%an", f"{base}..{head}",
    )
    table: dict[str, set[str]] = {}
    author = ""
    for line in log.splitlines():
        if line.startswith("\x01"):
            author = line[1:].strip()
            continue
        path = line.strip()
        if path:
            table.setdefault(path, set()).add(author)
    return table


def imports_by_path(repo: str, base: str, head: str, ours: set[str]) -> dict[str, dict]:
    """The first commit of another person that brings the content of each path into the fork.

    A port into this fork carries its source and its terms in the message of its commit, as
    CONTRIBUTING asks: "PROVENANCE: <project>, <licence>". The history then says more than who
    pushed a file: it says that the content of the file is the content of another project under
    those terms. Where the message says nothing, the file itself does: the licence that it stated
    at that commit is the licence of the content that came in. The record keeps both, so a later
    run does not have to read the history again.
    """
    log = git(repo, "log", "--no-merges", "--no-renames", "--name-only", "--date=short",
              "--format=%x01%H%x02%an%x02%ad%x02%s%x02%b%x03", f"{base}..{head}")
    table: dict[str, dict] = {}
    for block in log.split("\x01")[1:]:
        header, _, names = block.partition("\x03")
        parts = header.split("\x02")
        if len(parts) < 5:
            continue
        commit, author, date, subject, body = parts[0], parts[1], parts[2], parts[3], parts[4]
        if author.strip() in ours:
            continue
        message = f"{subject}\n{body}"
        said = PROVENANCE_LICENCE.search(message) if PROVENANCE_WORDS.search(message) else None
        # "PROVENANCE: <work>, <licence>." of the message names the work that the content comes
        # from, and a file of that work can then name it.
        source = ""
        for line in message.splitlines():
            if line.strip().upper().startswith("PROVENANCE:"):
                source = line.split(":", 1)[1].strip().rstrip(".")
                break
        for name in names.splitlines():
            path = name.strip()
            if path:
                # The log runs from the head backwards, so the last entry of a path is the first
                # commit of another person that brought its content in.
                table[path] = {"commit": commit[:12], "author": author.strip(), "date": date,
                               "licence": said.group(1) if said else "", "source": source,
                               "said_then": ""}
    for path, entry in table.items():
        if not entry["licence"]:
            # The message says nothing about the terms, so the file at that commit does: the
            # identifier that it stated then is the licence of the content that came in.
            entry["said_then"] = stated_licence(repo, entry["commit"], path)
    return table


def stated_licence(repo: str, tree: str, path: str) -> str:
    """The licence identifier that a file of a tree states in its own first lines."""
    found = read_blobs(repo, [f"{tree}:{path}"])
    data = found.get(f"{tree}:{path}")
    if not data:
        return ""
    for line in data.decode("utf-8", "replace").splitlines()[:40]:
        if "SPDX-License-Identifier:" in line:
            said = line.split("SPDX-License-Identifier:", 1)[1]
            for mark in ("*/", "-->", "#>"):
                said = said.replace(mark, " ")
            return said.strip()
    return ""


def is_upstream(repo: str, base: str, commit: str, ours: set[str], seen: dict[str, bool]) -> bool:
    """True when a commit holds no work of ours over the base: the other side of our fork.

    A merge of ours can join our own branch, and the content of that side is ours. Only a side
    without one commit of ours is the side of the upstream project.
    """
    if commit not in seen:
        authors = git(repo, "log", "--format=%an", f"{base}..{commit}").splitlines()
        seen[commit] = not any(name.strip() in ours for name in authors)
    return seen[commit]


def merge_parents(repo: str, base: str, head: str, ours: set[str]) -> list[str]:
    """The upstream side of each merge of ours: a parent after the first with no work of ours."""
    out: list[str] = []
    seen: dict[str, bool] = {}
    log = git(repo, "log", "--merges", "--format=%H%x01%an", f"{base}..{head}")
    for line in log.splitlines():
        commit, _, author = line.partition("\x01")
        if author.strip() not in ours or not commit.strip():
            continue
        for parent in git(repo, "log", "-1", "--format=%P", commit.strip()).split()[1:]:
            if is_upstream(repo, base, parent, ours, seen):
                out.append(parent)
    return out


def merge_credits(repo: str, base: str, head: str, ours: set[str]) -> dict[str, list[str]]:
    """The paths whose content a merge commit of ours wrote itself, and the dates of it.

    `git log --no-merges` does not see what a merge itself writes. Our forks carry such content: a
    merge that brings a newer upstream version in can hold a version of a file that stands in no
    parent, because the resolution joined the two sides by hand. Such a path is work of that day.

    A path whose result equals one of the parents is not that: the merge took one side whole, and
    the day of the work on it is the day of the commit that wrote it. An earlier rule compared the
    merge with the upstream side alone, so every path that our own side had ever changed looked like
    work of the merge day, and the dates of 54 paths in vkd3d-proton and 36 in dxil-spirv moved to
    the day of an upstream integration that had not touched them.

    `git diff-tree -c` answers the right question: it names the paths whose result differs from
    every parent, and nothing else.
    """
    table: dict[str, list[str]] = {}
    log = git(repo, "log", "--merges", "--format=%H%x01%an%x02%ad", "--date=short",
              f"{base}..{head}")
    for line in log.splitlines():
        if not line.strip():
            continue
        commit, _, rest = line.partition("\x01")
        author, _, date = rest.partition("\x02")
        if author.strip() not in ours:
            continue
        names = git(repo, "diff-tree", "-c", "-r", "--no-renames", "--no-commit-id",
                    "--name-only", commit.strip())
        for path in names.splitlines():
            path = path.strip()
            if path:
                table.setdefault(path, []).append(date.strip())
    return table


LICENCE_WORDS = ("SPDX-License-Identifier", "Nagi (amdgpu-wddm)", "Copyright (c) 2026 D-Ogi")


def licence_line(text: str) -> bool:
    """True when a line of a patch is a licence line of ours, and not work on the file."""
    stripped = text.strip()
    if stripped == "":
        return True
    return any(word in stripped for word in LICENCE_WORDS)


def content_dates(repo: str, base: str, head: str, ours: set[str]) -> dict[str, tuple[str, str]]:
    """The dates of our changes of the content of each path, licence lines left out.

    Point 2b of the LGPL asks when a file was changed. A run of the licence tool changes every file,
    so a date that counts such a run would move with each run and would say nothing about the work.
    This reads the patch of each commit of ours and keeps a commit for a path only when it changes a
    line that is not a licence line.
    """
    import io
    table: dict[str, list[str]] = {}
    proc = subprocess.Popen(
        ("git", "-C", repo, "log", "--no-merges", "--no-renames", "-U0", "--format=%x01%an%x02%ad",
         "--date=short", "-p", f"{base}..{head}"),
        stdout=subprocess.PIPE,
    )
    assert proc.stdout is not None
    stream = io.TextIOWrapper(proc.stdout, encoding="utf-8", errors="replace")
    keep = False
    date = ""
    path = ""
    for line in stream:
        line = line.rstrip("\n")
        if line.startswith("\x01"):
            author, _, date = line[1:].partition("\x02")
            keep = author.strip() in ours
            date = date.strip()
            path = ""
            continue
        if line.startswith("diff --git "):
            path = line.split(" b/", 1)[-1].strip()
            continue
        if not keep or not path or not date:
            continue
        if line.startswith(("+++", "---", "@@", "index ", "new file", "deleted file", "old mode",
                            "new mode", "similarity", "Binary files")):
            continue
        if line[:1] in "+-" and not licence_line(line[1:]):
            table.setdefault(path, []).append(date)
            path = ""          # one line of work is enough for this commit and this file
    stream.close()
    proc.wait()
    return {path: (min(dates), max(dates)) for path, dates in table.items()}


def older_same_path_blob(repo: str, base: str, paths: list[str]) -> dict[str, set[str]]:
    """For each path, the object names it had in upstream history before the base.

    An added path with the object name of an upstream version of the same path is a
    restored upstream file. The d3d10umd files of the Mesa fork are such files.
    """
    result: dict[str, set[str]] = {}
    for path in paths:
        commits = git(
            repo, "rev-list", "--max-count=4", base, "--", path
        ).split()
        specs = []
        for commit in commits:
            specs.append(f"{commit}:{path}")
            specs.append(f"{commit}^:{path}")
        found = blob_ids(repo, specs)
        if found:
            result[path] = set(found.values())
    return result


def scan_tree_for_windows(repo: str, tree: str, wanted: dict[tuple[str, ...], set[str]],
                          skip_paths: set[str], hits: dict[str, dict[str, int]]) -> int:
    """Read every text blob of `tree` and record which wanted windows it holds."""
    listing = git(repo, "ls-tree", "-r", "--full-tree", "--name-only", "-z", tree)
    paths = [p for p in listing.split("\0") if p and is_text_path(p)]
    read = 0
    step = 400
    for start in range(0, len(paths), step):
        chunk = paths[start:start + step]
        blobs = read_blobs(repo, [f"{tree}:{path}" for path in chunk])
        for spec, data in blobs.items():
            source = spec.split(":", 1)[1]
            if source in skip_paths:
                continue
            if b"\0" in data[:4096]:
                continue
            read += 1
            lines = normalize(data.decode("utf-8", "replace"))
            for _, window in windows_of(lines):
                owners = wanted.get(window)
                if not owners:
                    continue
                for owner in owners:
                    if owner == source:
                        continue
                    counts = hits.setdefault(owner, {})
                    counts[source] = counts.get(source, 0) + 1
    return read


def apply_overrides(files: dict[str, dict], overrides: dict) -> None:
    """The decisions that a person made about single paths, over what the scan reads.

    The scan reads history and bytes. Neither says which licence a block of another project carries
    when the file of that project names none: DXVK states its licence once, in LICENSE, and a file
    copied out of it says nothing. A person reads the source and writes the answer here, with the
    reason. An override of a path that this scan does not hold is a fault of the inputs and stops
    the tool: a decision that reaches no file would be lost in silence.
    """
    for path, note in sorted(overrides.items()):
        record = files.get(path)
        if record is None:
            raise SystemExit(f"licence_origin: the override of {path!r} names a path that this "
                             "scan does not hold")
        if "class" in note:
            record["class"] = note["class"]
            # The decision replaces the answer of the scan for this path, so a licence that the
            # scan read for another class does not stay behind it.
            record.pop("licence", None)
            record.pop("licence_from", None)
        if "licence" in note:
            record["licence"] = note["licence"]
        record["reason"] = note.get("reason", record.get("reason", "")) + " (reviewed by hand)"


def scan(repo: str, base: str, head: str, ours: list[str], extra_trees: list[str],
         overrides: dict | None = None) -> dict:
    overrides = overrides or {}
    ours_set = set(ours)
    name_status = git(
        repo, "diff", "--no-renames", "--diff-filter=AM", "--name-status", base, head
    )
    added: list[str] = []
    changed: list[str] = []
    for line in name_status.splitlines():
        if not line.strip():
            continue
        state, _, path = line.partition("\t")
        (added if state.strip() == "A" else changed).append(path.strip())

    authors = authors_by_path(repo, base, head, ours_set)
    imports = imports_by_path(repo, base, head, ours_set)
    dates = content_dates(repo, base, head, ours_set)
    merged = merge_credits(repo, base, head, ours_set)
    # A merge of ours is a change of ours for every file whose lines it writes.
    for path, days in merged.items():
        first, last = dates.get(path, (min(days), max(days)))
        dates[path] = (min([first] + days), max([last] + days))

    # The content test asks only about added files. A changed file keeps upstream lines.
    added_text = [p for p in added if is_text_path(p)]
    blobs = read_blobs(repo, [f"{head}:{path}" for path in added_text])
    wanted: dict[tuple[str, ...], set[str]] = {}
    sizes: dict[str, int] = {}
    for spec, data in blobs.items():
        path = spec.split(":", 1)[1]
        if b"\0" in data[:4096]:
            continue
        lines = normalize(data.decode("utf-8", "replace"))
        sizes[path] = len(lines)
        for _, window in windows_of(lines):
            wanted.setdefault(window, set()).add(path)

    hits: dict[str, dict[str, int]] = {}
    scanned = {}
    for tree in [base] + extra_trees:
        scanned[tree] = scan_tree_for_windows(repo, tree, wanted, set(added), hits)

    # A changed file whose bytes are the bytes of an upstream version that we merged holds nothing
    # of ours, whatever the history of the merge says.
    parents = merge_parents(repo, base, head, ours_set)
    upstream_now: dict[str, set[str]] = {}
    if parents and changed:
        specs = [f"{commit}:{path}" for commit in parents for path in changed]
        for spec, name in blob_ids(repo, specs).items():
            upstream_now.setdefault(spec.split(":", 1)[1], set()).add(name)
    changed_ids = {
        spec.split(":", 1)[1]: name
        for spec, name in blob_ids(repo, [f"{head}:{path}" for path in changed]).items()
    }

    restored = older_same_path_blob(repo, base, added)
    # blob_ids answers with the spec as the key. The rest of this function reads paths.
    head_ids = {
        spec.split(":", 1)[1]: name
        for spec, name in blob_ids(repo, [f"{head}:{path}" for path in added]).items()
    }

    head_blobs = {spec.split(":", 1)[1]: data for spec, data in blobs.items()}

    files = {}
    for path in added + changed:
        file_authors = sorted(authors.get(path, set()))
        theirs = [a for a in file_authors if a not in ours_set]
        mine = [a for a in file_authors if a in ours_set]
        if not mine and path in merged:
            mine = [OURS_NAME]
            file_authors = sorted(set(file_authors) | {OURS_NAME})
        state = "added" if path in set(added) else "changed"
        record = {
            "state": state,
            "authors": file_authors,
            "foreign_authors": theirs,
        }
        if path in dates:
            record["first_change"], record["last_change"] = dates[path]
        if path in merged:
            record["merge_change"] = True
        copied = hits.get(path, {})
        if copied:
            record["copied_from"] = dict(sorted(copied.items(), key=lambda kv: -kv[1])[:4])
            # The licence of the lines that we copied is the licence that their file states. The
            # scan reads it from the upstream version of that file and never invents a name.
            said = stated_licence(repo, base, next(iter(record["copied_from"])))
            if said:
                record["licence"] = said
                record["licence_from"] = next(iter(record["copied_from"]))
        if state == "added":
            same = head_ids.get(path) in restored.get(path, set())
        else:
            same = changed_ids.get(path) in upstream_now.get(path, set())
        if same:
            record["restored_upstream_blob"] = True

        if same or not mine:
            record["class"] = "foreign"
            record["reason"] = (
                "the bytes are an upstream version of the same path" if same
                else "no commit of ours changes the file between the base and the head"
            )
        elif path not in dates and (theirs or state == "changed"):
            # The content of the file is the content of another person, and no commit of ours
            # changes its substance: a licence line, a notice or a blank line is not a change of
            # the work. Such a file keeps the notice that it has, and this project states nothing
            # over it. The history alone cannot say this, because a run of the licence tool is a
            # commit of ours over every file that it touches.
            record["class"] = "foreign"
            came = imports.get(path)
            where = f", {came['commit']} of {came['author']}," if came else ""
            if came:
                record["content_from"] = f"{came['commit']} of {came['author']}"
            record["reason"] = (f"the content comes from another person{where} and no commit of "
                                "ours changes the substance of the file")
        elif theirs:
            record["class"] = "mixed"
            record["reason"] = "a commit of another person touches the file"
            brought = imports.get(path)
            if brought and "licence" not in record:
                # That commit says where the content comes from and under which terms, in its
                # message or in the licence line of the file at that commit, so the file names
                # both licences and the author of the content.
                said = brought["licence"] or brought["said_then"]
                if said:
                    record["licence"] = said
                    record["licence_from"] = f"{brought['commit']} of {brought['author']}"
                    if brought["source"]:
                        record["source"] = brought["source"]
                    record["reason"] = (
                        f"{brought['commit']} of {brought['author']} brings the content of "
                        f"another project into this fork, {said}")
        elif state == "changed":
            record["class"] = "mixed"
            record["reason"] = "the file keeps lines of the upstream version"
        elif copied:
            record["class"] = "mixed"
            record["reason"] = "a block of lines comes from the upstream tree"
        elif not is_text_path(path):
            record["class"] = "ours"
            record["reason"] = "added by us, no comment form for this file type"
        else:
            record["class"] = "ours"
            record["reason"] = "added by us, no block from the upstream tree"

        # The history says who put a file into the fork, not who wrote the lines in it. A file that
        # names another author in its own text holds something of that author: the header of the
        # file that its author started from, with the notice and often the grant of that author.
        # Such a file is mixed, whatever the history says, and it keeps every notice that it has.
        if record["class"] == "ours" and is_text_path(path):
            text = (head_blobs.get(path) or b"").decode("utf-8", "replace")
            named, said = names_another_author(text)
            if named:
                record["class"] = "mixed"
                record["reason"] = f"the file itself names another author: {said}"
        files[path] = record

    apply_overrides(files, overrides)
    counts: dict[str, int] = {}
    for record in files.values():
        counts[record["class"]] = counts.get(record["class"], 0) + 1
    return {
        "base": git(repo, "rev-parse", base).strip(),
        "head": git(repo, "rev-parse", head).strip(),
        "window": WINDOW,
        "min_substantial": MIN_SUBSTANTIAL,
        "min_chars": MIN_CHARS,
        "upstream_trees_read": scanned,
        "added": len(added),
        "changed": len(changed),
        "counts": counts,
        "files": dict(sorted(files.items())),
    }


# ---------------------------------------------------------------------------
# A repository without an upstream: the main repository
# ---------------------------------------------------------------------------
# There is no base to compare with, so the text of each file decides. A file that carries the
# notice and the permission grant of another author is an import, and the project licence does not
# reach it. A file that names another project as the source of a block is mixed.

OURS_NAME = "D-Ogi"
# The names that this project writes in its own copyright lines. Every other name in a copyright
# line belongs to somebody else.
OUR_NAMES = (OURS_NAME, "amdgpu-wddm", "BC-250 Windows driver", "Nagi", "bc250-win")
GRANT_WORDS = (
    "Permission is hereby granted",
    "Redistribution and use in source and binary forms",
    "This software is provided 'as-is'",
    'This software is provided "as-is"',
    "GNU General Public License",
    "Apache License",
)
# The words of a comment that says where a block of a file comes from. A sentence that denies a
# source ("it is not copied from ...") says the opposite and is not one of them.
PROVENANCE_WORDS = re.compile(
    r"(?<!not )(?<!never )\b(PROVENANCE|ported from|derived from|copied from|taken from|"
    r"imported from|adapted from|copied unchanged from|come from|comes from)",
    re.I,
)
PROVENANCE_LICENCE = re.compile(r"\b(MIT|CC-BY|zlib|Apache|BSD|GPL|LGPL)\b")
# How far from those words the terms of the source can stand, in characters of the comment.
PROVENANCE_REACH = 240
COPYRIGHT_LINE = re.compile(r"^\W*copyright\b", re.I)


# A record names its sources, and that says nothing about the licence of the record. The provenance
# test therefore reads code and not a document.
DOCUMENT_SUFFIXES = (".md", ".rst", ".txt", ".json", ".yaml", ".yml", ".patch")


def names_another_author(text: str) -> tuple[bool, str]:
    """Whether the start of a file names an author who is not this project, and the line that does.

    A copyright line of somebody else, or a permission grant, says that the file holds the header of
    the file that its author started from. The grant alone counts: a file can carry the terms of
    another project without a name, as a copy of a licence block.
    """
    head = text[:4000]
    for line in head.splitlines()[:60]:
        stripped = line.strip()
        if COPYRIGHT_LINE.match(stripped) and not any(name in stripped for name in OUR_NAMES):
            return True, " ".join(stripped.split())[:80]
    for word in GRANT_WORDS:
        if word in head:
            return True, word
    return False, ""


SPDX_NAMES = {"MIT": "MIT", "ZLIB": "Zlib", "APACHE": "Apache-2.0", "BSD": "BSD-3-Clause",
              "CC-BY": "CC-BY-4.0", "GPL": "GPL-2.0-only", "LGPL": "LGPL-2.1-or-later"}


def in_a_string(line: str) -> bool:
    """Whether the words of this line stand inside a string of code and not in a comment.

    A line of a comment is prose, whatever punctuation it holds: "AMD's header" is not a string. A
    line of code with a quote on it is the line of a generator that writes words into another file.
    """
    stripped = line.strip()
    if stripped.startswith(COMMENT_STARTS):
        return False
    return "'" in stripped or '"' in stripped


def copied_block(text: str) -> tuple[str, str]:
    """What the comment at the head of a file says about a block that comes from somewhere else.

    The answer is the licence in the SPDX spelling and the words that say it. The comment of a
    person runs over several lines, and the words that say where the block comes from and the words
    that name the terms of it often stand on different lines, so the check reads the comment as one
    sentence. A generator writes such a comment into the file that it makes, and those words stand
    inside a string of the generator, where they say nothing about the generator itself.

    Prose alone cannot say whether a file holds a copy. The two statements together, where a block
    comes from and under which terms, are the signal that this check reads. Everything else that a
    comment says about another project is a question for a person, who writes the answer and the
    reason into the file of hand decisions.
    """
    flat = " ".join(line.strip().strip("*/#;-") for line in text.splitlines()
                    if not in_a_string(line))
    for found in PROVENANCE_WORDS.finditer(flat):
        window = flat[max(0, found.start() - PROVENANCE_REACH):found.end() + PROVENANCE_REACH]
        said = PROVENANCE_LICENCE.search(window)
        if said:
            return (SPDX_NAMES.get(said.group(1).upper(), ""),
                    " ".join(flat[found.start():found.end() + PROVENANCE_REACH].split())[:120])
    return "", ""


def classify_tracked(text: str, path: str = "") -> tuple[str, str]:
    """Return the class and the reason of one file of a repository without an upstream."""
    head = text[:4000]
    lines = head.splitlines()
    region = strip_header_region(lines)
    foreign_copyright = [
        line.strip() for line in region
        if COPYRIGHT_LINE.match(line.strip())
        and not any(name in line for name in OUR_NAMES)
    ]
    grant = any(word in head for word in GRANT_WORDS)
    if foreign_copyright and grant:
        return "foreign", f"the notice and the grant of another author: {foreign_copyright[0][:70]}"
    if foreign_copyright:
        return "mixed", f"a copyright line of another author: {foreign_copyright[0][:70]}"
    # A record names its sources, and that says nothing about the licence of the record, so the
    # comment of a document says nothing here.
    if not path.endswith(DOCUMENT_SUFFIXES):
        _, words = copied_block(head)
        if words:
            return "mixed", f"a comment names the source of a block and its terms: {words[:70]}"
    return "ours", "no sign of content of another author"


def strip_header_region(lines: list[str]) -> list[str]:
    """The leading comment region, where a notice stands."""
    out = []
    for line in lines:
        stripped = line.strip()
        if stripped == "" or stripped.startswith(COMMENT_STARTS):
            out.append(line)
            continue
        break
    return out


def scan_tracked(repo: str, exclude: list[str], overrides: dict) -> dict:
    listing = git(repo, "ls-files", "-z")
    files = {}
    counts: dict[str, int] = {}
    for path in [p for p in listing.split("\0") if p]:
        if any(path.startswith(prefix) for prefix in exclude):
            continue
        full = Path(repo) / path
        if not full.is_file():
            continue
        raw = full.read_bytes()
        if b"\0" in raw[:4096]:
            continue
        kind, reason = classify_tracked(raw.decode("utf-8", "replace"), path)
        # Every file gets a record, the files of ours as well. licence_tags.py stops with an error
        # on a file that has no record, so that no file ever takes the licence of this project
        # because the scan did not look at it.
        record = {"state": "tracked", "class": kind, "reason": reason}
        if kind == "mixed":
            said, _ = copied_block(raw.decode("utf-8", "replace")[:4000])
            if said:
                record["licence"] = said
        files[path] = record
    # One place reads the hand decisions, for a repository with an upstream and for this one: a
    # decision names a class, it can name a licence, and it stops the tool when it reaches no file.
    apply_overrides(files, overrides)
    for record in files.values():
        counts[record["class"]] = counts.get(record["class"], 0) + 1
    return {
        "base": "",
        "head": git(repo, "rev-parse", "HEAD").strip(),
        "scope": "tracked",
        "exclude": exclude,
        "counts": counts,
        "files": dict(sorted(files.items())),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", required=True, help="the Git work tree to read")
    parser.add_argument("--base", default="", help="the upstream base commit")
    parser.add_argument("--head", default="", help="the fork head commit")
    parser.add_argument("--tracked", action="store_true",
                        help="a repository without an upstream: read the text of each file")
    parser.add_argument("--exclude", action="append", default=[],
                        help="a path prefix outside the scan")
    parser.add_argument("--overrides", default="",
                        help="a JSON file with a reviewed class and reason for single paths")
    parser.add_argument("--ours", default="D-Ogi", help="our author names, separated by a comma")
    parser.add_argument("--extra-tree", action="append", default=[],
                        help="another tree to read for copied blocks")
    parser.add_argument("--out", required=True, help="the JSON file to write")
    args = parser.parse_args(argv)

    overrides = (json.loads(Path(args.overrides).read_text(encoding="utf-8"))
                 if args.overrides else {})
    if args.tracked:
        report = scan_tracked(args.repo, args.exclude, overrides)
        report["added"] = 0
        report["changed"] = 0
    else:
        if not args.base or not args.head:
            parser.error("--base and --head are needed without --tracked")
        report = scan(args.repo, args.base, args.head,
                      [name.strip() for name in args.ours.split(",")], args.extra_tree,
                      overrides)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    # newline="\n": .gitattributes keeps every JSON file of this repository with LF endings, and a
    # file written with the endings of this machine would be a change in every run.
    out.write_text(json.dumps(report, indent=1, sort_keys=False) + "\n",
                   encoding="utf-8", newline="\n")
    print(f"{args.repo}: added {report['added']}, changed {report['changed']}, "
          f"classes {report['counts']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
