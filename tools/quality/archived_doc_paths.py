# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
r"""No file names the old path of a record that moved to docs/archive.

docs/archive/README.md: "Move a record here with `git mv`. Change every reference to its old path in the same
commit." The archive commit 47d8f3198 changed the Markdown links of the records it moved and left their old
paths in code, tests and comments. Two unit tests of the control application read an old path, and the unit
test step of the control application build stopped at the missing file. doclint reads the words of a
document and not the paths in it, so no gate stopped that commit.

Each tracked file docs/archive/<sub-path>, except the index README.md, had the old path docs/<sub-path>. The
check reports every line of a tracked text file that names such an old path while no file is at the old path.
It finds the slash form, the backslash form, the doubled backslash of a C string, a regular expression with an
escaped dot, a path after ../ or below bc250-win, and a path after a variable that holds the root of a tree
($repo\docs\..., ${REPO}/docs/..., $env:ROOT\docs\..., {root}/docs/... of a Python f-string, %REPO%\docs\...).
A relative path (./x, ../x, and a Markdown link target such as x.md or /docs/x.md) also resolves against the
directory of its file (/ is the root of the repository), so the link ../design/x.md of a page in docs/testing/
names docs/design/x.md. A bare file name in prose is not a link. Not found: a path that code joins from separate
parts (Join-Path $repo 'docs' ...), the target of a reference-style link definition ([x]: x.md), and a bare name in
an HTML attribute (href="x.md"; href="./x.md" is found).

It does not read docs/archive/ (records do not change), evidence/ (immutable), experiments/ (the record of one
run each), third_party/ (vendored text), a release note in docs/testing/release-notes/ (the record of what a
published release said; the lines in pending/ wait for the next release and are read), and a file that
.gitattributes keeps byte for byte (-text or binary): a hash pins such a file, as a measured fixture.

    python tools/quality/archived_doc_paths.py --root <repo> [--out <dir>]

Exit 0: no finding. Exit 1: one line for each finding, "<file>:<line>: <old path> is <new path>".
Exit 2: git failed.
"""
import argparse
from pathlib import Path
import posixpath
import re
import subprocess
import sys

ARCHIVE = "docs/archive/"
INDEX = "docs/archive/README.md"  # the rules and the contents of the archive, not a moved record
NOT_READ = ("docs/archive/", "evidence/", "experiments/", "third_party/")
PUBLISHED_NOTE = re.compile(r"docs/testing/release-notes/[^/]+$")
SEP = r"(?:/|\\{1,2})"
# A variable that holds the root of a tree: $repo, ${REPO}, $env:ROOT, {root} or {self.root}, %REPO%.
VARIABLE = r"(?:\$\{?[\w:]+\}?|\{[\w.]+\}|%\w+%)"
# The old path starts a token, or follows ../, bc250-win/ or a variable and a separator, in either separator form.
# A path of another tree (ref/docs/design/x.md) is not this repository's path. The variable and its separator are
# part of the match and outside group 1.
START = r"(?:(?<![\w.\-/\\])|(?<=\.\./)|(?<=\.\.\\)|(?<=bc250-win/)|(?<=bc250-win\\)|" + VARIABLE + SEP + ")"
END = r"(?![\w\-])"
# The relative paths that resolve against the directory of their file: a Markdown link target, and a token that
# starts with ./ or ../.
LINK = re.compile(r"\]\(\s*<?([^()\s<>]+)")
RELATIVE = re.compile(r"(?<![\w.\-/\\])((?:\.{1,2}(?:/|\\{1,2}))+[\w.\-/\\]+)")
SCHEME = re.compile(r"[A-Za-z][\w+.\-]*:")


def git_files(root):
    """The tracked files, each with True when .gitattributes keeps it byte for byte (-text or binary)."""
    r = subprocess.run(["git", "-C", str(root), "ls-files", "--eol", "-z"], capture_output=True)
    if r.returncode != 0:
        raise RuntimeError("git ls-files failed: " + r.stderr.decode("utf-8", "replace").strip())
    files = []
    for entry in r.stdout.decode("utf-8").split("\0"):
        if not entry:
            continue
        info, path = entry.split("\t", 1)
        files.append((path, "attr/-text" in info))
    return files


def moved_records(root, files):
    """Map each old path to its archive path, for the old paths that no file holds now."""
    tracked = {path for path, _ in files}
    moved = {}
    for path in sorted(tracked):
        if not path.startswith(ARCHIVE) or path == INDEX:
            continue
        old = "docs/" + path[len(ARCHIVE):]
        if old in tracked or (root / old).exists():
            continue
        moved[old] = path
    return moved


def path_pattern(old):
    parts = [re.escape(part).replace(r"\.", r"\\?\.") for part in old.split("/")]
    return SEP.join(parts)


def old_path_regex(moved):
    # The longest path first, so that one old path that is the prefix of another does not hide it.
    alternatives = sorted(moved, key=len, reverse=True)
    return re.compile(START + "(" + "|".join(path_pattern(p) for p in alternatives) + ")" + END)


def normalized(match):
    return re.sub(r"\\{1,2}", "/", match).replace("/.", ".")


def resolved(path, target):
    """The repository path that the relative target of the file at path names, or None (a URL, above the root)."""
    target = target.split("#", 1)[0].split("?", 1)[0]
    if not target or SCHEME.match(target):
        return None
    target = re.sub(r"\\{1,2}", "/", target).rstrip(".,;:")
    if target.startswith("/"):
        joined = target.lstrip("/")
    else:
        joined = posixpath.join(posixpath.dirname(path), target)
    result = posixpath.normpath(joined)
    if result == ".." or result.startswith("../"):
        return None
    return result


def line_findings(path, line, regex, moved):
    """The (column, old path) pairs of one line. A relative path that holds a named old path counts once."""
    hits = [(m.start(1), m.end(1), normalized(m.group(1))) for m in regex.finditer(line)]
    if "](" not in line and "./" not in line and ".\\" not in line:
        return [(start, old) for start, _, old in hits]
    for m in list(LINK.finditer(line)) + list(RELATIVE.finditer(line)):
        start, end = m.span(1)
        if any(start < e and s < end for s, e, _ in hits):
            continue
        old = resolved(path, m.group(1))
        if old in moved:
            hits.append((start, end, old))
    return [(start, old) for start, _, old in sorted(hits)]


def findings(root):
    files = git_files(root)
    moved = moved_records(root, files)
    if not moved:
        return [], moved
    regex = old_path_regex(moved)
    found = []
    for path, byte_for_byte in files:
        if byte_for_byte or path.startswith(NOT_READ) or PUBLISHED_NOTE.fullmatch(path):
            continue
        full = root / path
        try:
            data = full.read_bytes()
        except OSError:
            continue
        # Outside docs/, a path that names a file of docs/ has the word docs in it.
        if b"\0" in data[:8192] or (b"docs" not in data and not path.startswith("docs/")):
            continue
        text = data.decode("utf-8", "replace")
        for number, line in enumerate(text.splitlines(), 1):
            for _, old in line_findings(path, line, regex, moved):
                found.append((path, number, old, moved.get(old, "?")))
    return found, moved


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--out", type=Path)
    args = parser.parse_args(argv)
    root = args.root.resolve()
    try:
        found, moved = findings(root)
    except RuntimeError as e:
        print("archived-doc-paths: " + str(e), file=sys.stderr)
        return 2
    lines = ["%s:%d: %s is %s" % f for f in found]
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        (args.out / "findings.txt").write_text("".join(l + "\n" for l in lines), encoding="utf-8")
    for line in lines:
        print(line)
    print("archived-doc-paths: %d moved records, %d findings in %d files"
          % (len(moved), len(found), len({f[0] for f in found})))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
