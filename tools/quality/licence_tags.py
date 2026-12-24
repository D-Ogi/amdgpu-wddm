# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Licence tags, notices and licence texts of this project and of its forks.

One tool for six repositories. `apply` writes the headers, the NOTICE file and the licence texts of
one repository. `check` reads the same repository and fails when a file of ours has no licence, has
the wrong identifier, is declared in REUSE.toml without a file behind it, or is a file under the
project licence alone inside the Direct3D 12 engine.

Every text and every comment form comes from tools/quality/licence_tags.toml. The tool holds no
text of its own, so one edit of that file and one `apply` run bring each repository to the new
wording. A second run changes nothing: the tool finds the lines that it wrote before, by the marker
of the repository, and writes the current lines in their place.

The class of each file comes from tools/quality/licence_origin/<repo>.json, which
tools/quality/licence_origin.py writes. A file of a fork that the origin file does not name holds
only our content. Three classes:

  ours     the file gets the identifier of the repository on its first line
  mixed    the file keeps every notice that it has, and gets our lines under them
  foreign  the file is not ours and the tool never touches it

Files without a comment form (JSON, pictures, golden data, anything that a hash pins) carry no
header. REUSE.toml at the root of the repository declares them by path, as REUSE 3.3 asks.

Rules that each comment form follows:

  the bytes of a line ending and a byte order mark stay as they are
  a Python shebang and a coding line stay first, and so does an XML declaration
  a .cmd file takes `@rem`, because a plain `rem` before `@echo off` is echoed
  comment-based help of PowerShell still works behind one comment line
"""

from __future__ import annotations

import argparse
import contextlib
import difflib
import hashlib
import io
import json
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
# The scan and the gate read the same words of a comment that says where a block comes from. One
# definition of them stands in the scan, and the gate uses it.
import licence_origin  # noqa: E402
DATA = HERE / "licence_tags.toml"
ORIGIN_DIR = HERE / "licence_origin"

TAG = "SPDX-License-Identifier:"
# How many lines at the start of a file `check` reads. Comment-based help of PowerShell can fill
# most of them, and the identifier of such a script stands under that block.
HEAD_LINES = 40
# A Python coding line, as PEP 263 writes it.
CODING = re.compile(r"^#.*coding[:=]\s*[-\w.]+")


class Problem(Exception):
    pass


def load_data(path: Path) -> dict:
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    for key in ("identifier", "style", "suffix", "repo", "notice", "sentence", "text"):
        if key not in data:
            raise Problem(f"{path}: the section [{key}] is missing")
    return data


def repo_config(data: dict, name: str) -> dict:
    if name not in data["repo"]:
        known = ", ".join(sorted(data["repo"]))
        raise Problem(f"unknown repository {name!r}; the data file knows {known}")
    return data["repo"][name]


# ---------------------------------------------------------------------------
# Files
# ---------------------------------------------------------------------------

def git(tree: str, *args: str) -> str:
    return subprocess.run(
        ("git", "-C", tree) + args,
        check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    ).stdout.decode("utf-8", "replace")


def glob_to_regex(pattern: str) -> re.Pattern:
    """Translate a REUSE path pattern. `**` crosses a directory, `*` does not."""
    out = []
    index = 0
    while index < len(pattern):
        char = pattern[index]
        if char == "*":
            if pattern.startswith("**", index):
                out.append(".*")
                index += 2
                continue
            out.append("[^/]*")
        elif char == "?":
            out.append("[^/]")
        else:
            out.append(re.escape(char))
        index += 1
    return re.compile("^" + "".join(out) + "$")


def text_hash(path: Path) -> str:
    """The hash of a text file, with one line ending everywhere.

    A copy of a licence text travels to a medium that a program of this project writes, and the
    program compares the bytes with this hash. A checkout on Linux holds LF where a checkout on
    Windows holds CRLF, and both are the same text, so the hash is of the text with LF.
    """
    body = path.read_bytes().replace(b"\r\n", b"\n")
    return hashlib.sha256(body).hexdigest()


def matches_any(path: str, patterns: list[str]) -> bool:
    return any(glob_to_regex(pattern).match(path) for pattern in patterns)


def scope_files(tree: str, config: dict, base: str = "", head: str = "") -> list[str]:
    """The files of the repository that need a licence statement."""
    if config["scope"] == "tracked":
        paths = [line for line in git(tree, "ls-files", "-z").split("\0") if line]
    elif config["scope"] == "fork":
        if not base or not head:
            raise Problem("a fork needs --base and --head, or an origin file that holds them")
        paths = []
        text = git(tree, "diff", "--no-renames", "--diff-filter=AM", "--name-status", base, head)
        for line in text.splitlines():
            if not line.strip():
                continue
            state, _, path = line.partition("\t")
            paths.append(path.strip())
    else:
        raise Problem(f"unknown scope {config['scope']!r}")
    exclude = config.get("exclude", [])
    return sorted(path for path in paths if not matches_any(path, exclude))


def style_of(path: str, data: dict) -> dict | None:
    name = path.rsplit("/", 1)[-1]
    by_name = data.get("name", {}).get(name)
    if by_name:
        return data["style"][by_name]
    dot = name.rfind(".")
    if dot <= 0:
        return None
    key = data["suffix"].get(name[dot:].lower())
    return data["style"][key] if key else None


# ---------------------------------------------------------------------------
# One file
# ---------------------------------------------------------------------------

class Lines:
    """The lines of one file, with the bytes that must not change."""

    def __init__(self, raw: bytes):
        self.bom = raw.startswith(b"\xef\xbb\xbf")
        body = raw[3:] if self.bom else raw
        text = body.decode("utf-8")
        self.crlf = text.count("\r\n") * 2 > text.count("\n")
        self.dominant = "\r\n" if self.crlf else "\n"
        self.final_newline = text.endswith("\n")
        # Each line keeps the ending that it has. Some upstream files hold both kinds of ending, and
        # a file that this tool does not change must come back with the bytes that it had.
        pieces = text.splitlines(keepends=True)
        self.lines = [piece.rstrip("\r\n") for piece in pieces]
        self.ends = [piece[len(piece.rstrip("\r\n")):] for piece in pieces]
        self.original = list(self.lines)

    def endings(self) -> list[str]:
        """The ending of each line now: the one it had, or the dominant one for a new line."""
        ends: list[str] = []
        for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(
            None, self.original, self.lines, autojunk=False
        ).get_opcodes():
            if tag == "equal" or (tag == "replace" and i2 - i1 == j2 - j1):
                ends.extend(self.ends[i1:i2])
            elif tag in ("insert", "replace"):
                ends.extend([self.dominant] * (j2 - j1))
        while len(ends) < len(self.lines):
            ends.append(self.dominant)
        if self.final_newline and ends and ends[-1] == "":
            ends[-1] = self.dominant
        return ends[: len(self.lines)]

    def to_bytes(self) -> bytes:
        text = "".join(line + end for line, end in zip(self.lines, self.endings()))
        raw = text.encode("utf-8")
        return b"\xef\xbb\xbf" + raw if self.bom else raw


def comment(style: dict, text: str) -> str:
    return f"{style['prefix']}{text}{style['suffix']}"


def is_comment(line: str, style: dict) -> bool:
    stripped = line.strip()
    return bool(stripped) and any(stripped.startswith(s) for s in style["starts"])


def prologue_length(lines: list[str], style: dict) -> int:
    """How many lines must stay before anything that the tool writes."""
    length = 0
    if lines and lines[0].startswith("#!"):
        length = 1
        if len(lines) > 1 and CODING.match(lines[1]):
            length = 2
    elif lines and CODING.match(lines[0]) and style["prefix"].startswith("#"):
        length = 1
    elif lines and lines[0].lstrip().startswith("<?xml"):
        length = 1
    # Comment-based help of PowerShell works only when its block is the first thing in the script.
    # One comment line before it switches the help off, so the block is part of the prologue and
    # the identifier goes under it.
    if style["prefix"].startswith("#"):
        at = length
        while at < len(lines) and lines[at].strip() == "":
            at += 1
        if at < len(lines) and lines[at].lstrip().startswith("<#"):
            while at < len(lines) and "#>" not in lines[at]:
                at += 1
            if at < len(lines):
                return at + 1
    return length


def block_close(lines: list[str], index: int, style: dict) -> int:
    """The line after the comment that starts at `index`, a block of several lines included.

    A comment of one line ends on that line. A comment that opens a block ends at the marker that
    closes it, and the lines between the two are inside the comment: a line of ours between them
    would close that comment early and leave its end in the text of the file.
    """
    closer = style.get("suffix", "").strip()
    opener = style["prefix"].strip()
    at = lines[index].find(opener)
    if not closer or at < 0 or closer in lines[index][at + len(opener):]:
        return index + 1
    stop = index
    while stop < len(lines) and closer not in lines[stop]:
        stop += 1
    return min(stop + 1, len(lines))


def region_end(lines: list[str], start: int, style: dict) -> int:
    """The end of the leading comment region, counted from `start`."""
    index = start
    end = start
    while index < len(lines):
        if is_comment(lines[index], style):
            index = block_close(lines, index, style)
            end = index
            continue
        if lines[index].strip() == "":
            look = index
            while look < len(lines) and lines[look].strip() == "":
                look += 1
            if look < len(lines) and is_comment(lines[look], style):
                index = look
                continue
        break
    return end


def notice_prologue(lines: list[str], start: int, style: dict) -> int:
    """Where the tool may write when the notice of an author stands under the first code lines.

    A few files of another project begin with an include and carry the notice of their author under
    it. That notice is the licence header of the file, so the tool writes under it and not above the
    include: a declaration of ours above the include would read as a statement over the whole file,
    and the file would carry two headers.
    """
    if region_end(lines, start, style) > start:
        return start
    at = start
    while at < len(lines) and (lines[at].strip() == ""
                               or lines[at].lstrip().startswith(("#include", "#pragma"))):
        at += 1
    end = region_end(lines, at, style)
    if end > at and any("Copyright" in lines[index] for index in range(at, end)):
        return at
    return start


def tag_value(line: str) -> str:
    """The identifier that a line states, without the end of its comment."""
    said = line.partition(TAG)[2]
    for mark in ("*/", "-->"):
        said = said.replace(mark, "")
    return said.strip()


def our_identifiers(data: dict) -> set[str]:
    return set(data["identifier"].values())


def says_our_licence(value: str, data: dict) -> bool:
    """True when an identifier line is a line of ours and not the line of the author.

    Only this project writes the PolyForm identifier and the reference to its additional terms, so
    such a value is always ours. The LGPL identifier alone is also the identifier of vkd3d-proton
    and of dxil-spirv, so it belongs to the author, unless it stands in an expression that names a
    licence of ours. An earlier form of this tool wrote such expressions, for example
    `LGPL-2.1-or-later OR PolyForm-Noncommercial-1.0.0`, and ADR 0023 asks for one licence instead.
    """
    parts = [part.strip() for part in value.replace("(", " ").replace(")", " ").split()]
    only_ours = {text for text in our_identifiers(data)
                 if "PolyForm" in text or "LicenseRef-Nagi" in text}
    if any(part in only_ours for part in parts):
        return True
    if len(parts) > 1:          # an expression, which the author of the original did not write
        return any(part in our_identifiers(data) for part in parts)
    return False


def strip_our_block(lines: list[str], start: int, config: dict, data: dict, style: dict) -> list[str]:
    """Remove the lines that an earlier run wrote, so this run can write the current ones.

    `markers` holds the marker of the line that the tool writes now and the markers of earlier
    forms, because a repository can still carry the lines of an earlier run. An earlier form wrote
    an identifier line of ours next to its marker line, over it or under it; such a line goes too.
    """
    markers = config["markers"]
    out: list[str] = []
    index = 0
    while index < len(lines):
        line = lines[index]
        if index >= start and is_comment(line, style) and any(mark in line for mark in markers):
            while (out and is_comment(out[-1], style) and TAG in out[-1]
                   and says_our_licence(tag_value(out[-1]), data)):
                out.pop()
            index += 1
            while (index < len(lines) and is_comment(lines[index], style)
                   and TAG in lines[index] and says_our_licence(tag_value(lines[index]), data)):
                index += 1
            continue
        out.append(line)
        index += 1
    return out


def mit_grant_lines(data: dict) -> list[str]:
    return [line.strip() for line in data["text"]["mit"]["grant"].strip().splitlines() if line.strip()]


def strip_mit_grant(lines: list[str], start: int, end: int, style: dict, grant: list[str]) -> list[str]:
    """Remove the MIT permission grant from the leading region. A copyright line stays."""
    def bare(line: str) -> str:
        text = line.strip()
        for mark in ("/*", "*/", "//", "<!--", "-->", "@rem", "#", ";", "*"):
            while text.startswith(mark):
                text = text[len(mark):].strip()
            while text.endswith(mark):
                text = text[: -len(mark)].strip()
        return " ".join(text.split())

    wanted = {bare(line) for line in grant}
    kept = []
    removed = 0
    for index, line in enumerate(lines):
        if start <= index < end and bare(line) and bare(line) in wanted:
            removed += 1
            continue
        kept.append(line)
    if removed < len(grant) // 2:
        # Not the grant, only a sentence that looks like one of its lines.
        return lines
    # An empty comment line that the removal left behind, inside the region, goes too.
    out = []
    for index, line in enumerate(kept):
        if start <= index < end and is_comment(line, style) and not bare(line):
            continue
        out.append(line)
    return out


def set_identifier(line: str, identifier: str) -> str:
    head, _, _ = line.partition(TAG)
    tail = line.partition(TAG)[2]
    suffix = ""
    for mark in (" */", "*/", " -->", "-->"):
        if tail.rstrip().endswith(mark.strip()):
            suffix = mark
            break
    return f"{head}{TAG} {identifier}{suffix}"


def identifier_of(config: dict, data: dict, path: str) -> str:
    """The identifier of a file of ours: the one of the repository, or the one of its area.

    The EFI loader and the TPM module carry additional terms, so a file of ours there states the
    project licence and those terms together.
    """
    for area in config.get("area", []):
        if matches_any(path, area["paths"]):
            return data["identifier"][area["ours"]]
    return data["identifier"][config["ours"]]


def change_line(config: dict, record: dict, path: str) -> str:
    """The one line that a file of the original gets under the notice of its author."""
    text = config["mixed_line"]
    if "{first}" in text or "{last}" in text:
        first = record.get("first_change", "")
        last = record.get("last_change", "")
        if not first or not last:
            raise Problem(
                f"{path}: this repository writes the dates of our changes into the line, and the "
                "classification holds no date for the file; run licence_origin.py again"
            )
        text = text.format(first=first, last=last)
    return text


def source_line(data: dict, record: dict) -> str:
    """The sentence that names the work and the commit that a part of this file comes from."""
    source = str(record.get("source", ""))
    commit = str(record.get("licence_from", "")).split(" of ")[0]
    if not source or not commit or "{source}" not in str(data.get("source_line", "")):
        return ""
    return str(data["source_line"]).format(source=source, commit=commit)


def foreign_licence(lines: list[str], start: int, end: int, text: str, data: dict,
                    record: dict) -> str:
    """The licence of the other author in a file of ours, or an empty string.

    The tool never invents the name of a licence. It reads the identifier that the file states, the
    permission grant that stands in it, or the name that the classification gives by hand.
    """
    if record.get("licence"):
        return str(record["licence"])
    mine = our_identifiers(data)
    for index in range(start, end):
        if TAG in lines[index]:
            said = tag_value(lines[index])
            if not said:
                continue
            # An expression that a run before wrote: the licence of the other author is the part of
            # it that is not ours.
            parts = [part for part in said.split(" AND ") if part not in mine]
            if parts:
                return " AND ".join(parts)
    if holds_mit_grant(text, data):
        return "MIT"
    return ""


def names_other_party(lines: list[str], start: int, end: int, text: str, own_name: str,
                      data: dict, record: dict) -> bool:
    """Whether a file that holds a block of another project credits that project in its own bytes.

    ADR 0023 asks that such a file names this project and the author of the other part. The credit is
    the notice of that author, the grant of that author, or a comment that says where the block
    comes from. One of the three is in the file; which one depends on what the other project gives.

    A person who sends a change to a fork of ours is not the other party of this rule. What they
    send stays under the terms of the file, as CONTRIBUTING.md says, and NOTICE credits them. The
    rule holds where the classification shows content of another project: a licence of that project
    or the upstream file that a block comes from.
    """
    if not record.get("licence") and not record.get("copied_from"):
        return True
    for index in range(start, end):
        if "Copyright" in lines[index] and own_name not in lines[index]:
            return True
    if holds_mit_grant(text, data):
        return True
    return bool(licence_origin.PROVENANCE_WORDS.search(plain_words(text[:4000])))


def plain_words(text: str) -> str:
    """The text of a comment without its marks, its line breaks and its case."""
    out = []
    for line in text.replace("\r\n", "\n").split("\n"):
        word = line.strip()
        for mark in ("/*", "*/", "//", "<!--", "-->", "@rem", "#", ";", "*"):
            while word.startswith(mark):
                word = word[len(mark):].strip()
            while word.endswith(mark):
                word = word[: -len(mark)].strip()
        out.append(word)
    return " ".join(" ".join(out).lower().split())


# The start of the MIT grant, which every version of it holds in the same words. The lines of a
# grant break where the file of its author broke them, so the comparison reads words and not lines.
GRANT_PROBE = 120


def holds_mit_grant(text: str, data: dict) -> bool:
    """Does the text carry the MIT permission grant, however its lines are broken?"""
    grant = plain_words(data["text"]["mit"]["grant"])
    return bool(grant) and grant[:GRANT_PROBE] in plain_words(text)


def form_of(kind: str, record: dict) -> str:
    """Which form a file of class `mixed` takes.

    `change-line`  a file of the original that we changed: its header stays byte for byte and one
                   line under it names our changes, as ADR 0023 asks
    `expression`   a file of ours that carries a block of another author: the notice and the grant
                   of that author stay, and one expression names both licences
    """
    if kind != "mixed":
        return ""
    return "change-line" if record.get("state") == "changed" else "expression"


def rewrite(raw: bytes, kind: str, style: dict, config: dict, data: dict, path: str,
            record: dict) -> bytes:
    """Return the bytes of the file with the licence lines of its class."""
    if kind == "foreign":
        return raw
    doc = Lines(raw)
    lines = doc.lines
    identifier = identifier_of(config, data, path)

    start = notice_prologue(lines, prologue_length(lines, style), style)
    lines = strip_our_block(lines, start, config, data, style)
    # The line of an earlier run can be the first line of the file, with a blank line under it. The
    # removal of that line leaves the blank line at the start of the file, where it was never part
    # of the file of its author.
    while len(lines) > 1 and not lines[0].strip() and raw[:1] not in (b"\n", b"\r"):
        del lines[0]
    start = notice_prologue(lines, prologue_length(lines, style), style)
    end = region_end(lines, start, style)
    form = form_of(kind, record)
    if form == "expression" and not foreign_licence(
            lines, start, end, raw.decode("utf-8", "replace"), data, record):
        # No licence of another author stands in the file, so there is nothing to join. The file is
        # ours for its terms, and the comment that names where a part of it comes from stays.
        form = "identifier"

    own = config.get("own_copyright", "")
    if form == "change-line":
        at = notice_end(lines, start, end, style, own.split()[-1] if own else "D-Ogi")
        lines = put_block(lines, at, [change_line(config, record, path)], style)
    elif form == "expression":
        other = foreign_licence(lines, start, end, raw.decode("utf-8", "replace"), data, record)
        # The notice of the other author stays first and our line stands under it, over the
        # expression that names both licences. Without it the file says that a part of it is ours
        # and never says whose part that is. A line of ours over that notice is a line that states
        # the terms of this project over the name of somebody else, so it goes down with the rest.
        name = own.split()[-1] if own else "D-Ogi"
        under = author_block_end(lines, start, end, name, style)
        if under > start:
            lines, under = drop_our_copyright(lines, start, under, name, style)
            end = region_end(lines, start, style)
        lines = put_identifier(lines, start, end, f"{other} AND {identifier}", style, "end", under)
        said = source_line(data, record)
        if said:
            lines = put_source_line(lines, start, region_end(lines, start, style), said, style)
        if own:
            lines = put_own_copyright(lines, start, region_end(lines, start, style), own, style)
    else:
        if kind == "ours":
            lines = strip_mit_grant(lines, start, end, style, mit_grant_lines(data))
            end = region_end(lines, start, style)
        lines = put_identifier(lines, start, end, identifier, style)
        if own:
            lines = put_own_copyright(lines, start, region_end(lines, start, style), own, style)

    doc.lines = lines
    return doc.to_bytes()


def notice_end(lines: list[str], start: int, end: int, style: dict, own_name: str) -> int:
    """Where the notice of a change goes: under the header of the author of the file.

    The header of that author is normally the leading comment region. A file can carry a line of
    code over it, and then the region at the start of the file is not the header. Our notice must
    still stand under the header and never over it, so the tool looks for the first comment block
    of the head of the file that names an author.
    """
    def names_author(block: list[str]) -> bool:
        return any("Copyright" in line and own_name not in line for line in block)

    if names_author(lines[start:end]):
        return end
    index = end
    while index < min(len(lines), HEAD_LINES):
        if not is_comment(lines[index], style):
            index += 1
            continue
        stop = index
        while stop < len(lines) and is_comment(lines[stop], style):
            stop = block_close(lines, stop, style)
        if names_author(lines[index:stop]):
            return stop
        index = stop
    return end


def last_author_line(lines: list[str], start: int, end: int, name: str, style: dict) -> int:
    """The last line of the region that names an author who is not us, or -1."""
    last = -1
    for index in range(start, min(end, len(lines))):
        line = lines[index]
        if is_comment(line, style) and "Copyright" in line and name not in line:
            last = index
    return last


def author_block_end(lines: list[str], start: int, end: int, name: str, style: dict) -> int:
    """Where the comment that names the other author ends.

    Our licence lines stand under the whole comment of that author, the permission grant of it
    included. They never break it in two, so the end of the comment is the end of the lines that
    the tool can write over.
    """
    last = last_author_line(lines, start, end, name, style)
    if last < 0:
        return start
    stop = last + 1
    while stop < len(lines) and is_comment(lines[stop], style):
        stop += 1
    return stop


def drop_our_copyright(lines: list[str], start: int, under: int, name: str,
                       style: dict) -> tuple[list[str], int]:
    """Remove our copyright line where it stands over the notice of the other author."""
    out = []
    moved = under
    for index, line in enumerate(lines):
        if (start <= index < under and is_comment(line, style)
                and "Copyright" in line and name in line):
            moved -= 1
            continue
        out.append(line)
    return out, moved


def put_source_line(lines: list[str], start: int, end: int, text: str, style: dict) -> list[str]:
    """The line that names where the part of another project in this file comes from.

    A file of a port carries no notice of its author: the project that it comes from states its
    licence in one file of its own and writes nothing in each source file. The expression of such a
    file would then name a licence and no author, so this line names the work and the commit of
    this fork that brought it in. It stands over the identifier, with our copyright line.
    """
    if any(text in line for line in lines[start:end]):
        return lines
    at = next((index for index in range(start, end) if TAG in lines[index]), start)
    lines = list(lines)
    lines.insert(at, comment(style, text))
    return lines


def put_own_copyright(lines: list[str], start: int, end: int, own: str, style: dict) -> list[str]:
    """Our copyright line in the leading region, over the licence identifier.

    A file of ours and a file of ours that carries a block of another author both name the licensor,
    because a file travels alone and the identifier alone does not say who gives the licence. The
    notice of the other author keeps its place above.
    """
    name = own.split()[-1]
    if any("Copyright" in lines[index] and name in lines[index] for index in range(start, end)):
        return lines
    at = next((index for index in range(start, end) if TAG in lines[index]), start)
    lines = list(lines)
    lines.insert(at, comment(style, own))
    return lines


def put_block(lines: list[str], at: int, texts: list[str], style: dict,
              blank: bool = True) -> list[str]:
    """Put our comment lines in the file, and one blank line under them when `blank` asks for it.

    The notice of a change stands under the header of the author and over the code, so a blank line
    separates it from the code. A licence identifier takes the place of a header line and needs no
    blank line of its own.
    """
    block = [comment(style, text) for text in texts]
    if blank and at < len(lines) and lines[at].strip() != "":
        block = block + [""]
    return lines[:at] + block + lines[at:]


def put_identifier(lines: list[str], start: int, end: int, identifier: str, style: dict,
                   where: str = "start", under: int | None = None) -> list[str]:
    """One identifier line in the leading region: the first one takes the value, the rest go.

    A file without such a line gets one. The licence of a file of ours stands at its start, and
    the expression of a file that carries a block of another author stands under the notice of
    that author. `under` is the line of the region where that notice ends: an identifier over it
    does not stay there, because the file would state the terms over the name of its author.
    """
    if under is not None and under > start:
        tagged = [index for index in range(start, end) if TAG in lines[index]]
        keep = [index for index in tagged if index >= under]
        drop = [index for index in tagged if index < under]
        lines = list(lines)
        if keep:
            lines[keep[0]] = set_identifier(lines[keep[0]], identifier)
            for index in sorted(keep[1:] + drop, reverse=True):
                del lines[index]
            return lines
        for index in reversed(drop):
            del lines[index]
        return put_block(lines, under - len(drop), [f"{TAG} {identifier}"], style, blank=False)
    tagged = [index for index in range(start, end) if TAG in lines[index]]
    if not tagged:
        at = end if where == "end" else start
        return put_block(lines, at, [f"{TAG} {identifier}"], style, blank=False)
    lines = list(lines)
    lines[tagged[0]] = set_identifier(lines[tagged[0]], identifier)
    for index in reversed(tagged[1:]):
        del lines[index]
    return lines


# A document names a licence to tell the reader about it, and a script that writes a licence line
# holds that line in a string. Neither states the licence of the file that holds it.
PROSE_SUFFIXES = (".md", ".rst", ".txt", ".html")
# A word of an SPDX expression: a licence name, a reference to one, or a version of it.
EXPRESSION_WORD = re.compile(r"[A-Za-z0-9.+-]+")


def stale_identifier(text: str, path: str, said: str) -> str:
    """A second identifier further down the file, whether or not it agrees with the one at its start.

    A file states its licence once. A second identifier deeper in the file is what is left of an
    earlier licence of the project, or of a block that came from another file, and a reader cannot
    tell which of the two holds, nor which part of the file each one covers. A second line of the
    same words is such a line as well: four headers of this project stated the licence again under
    an include line. The tool writes in the leading region only, so it reports such a line and a
    person removes it.
    """
    if path.endswith(PROSE_SUFFIXES):
        return ""
    quoted = 0
    seen = 0
    for line in text.replace("\r\n", "\n").split("\n"):
        if TAG not in line:
            quoted += line.count('"""') + line.count("'''")
            continue
        before = line.split(TAG, 1)[0]
        if "'" in before or '"' in before or quoted % 2:
            # A script that writes a licence line for the files it generates holds that line in a
            # string. The line states the licence of the output and not of the script.
            quoted += line.count('"""') + line.count("'''")
            continue
        value = tag_value(line)
        if not value or not is_expression(value):
            continue
        if value == said:
            # The first line of these words is the declaration of the file. Another one says the
            # same thing twice, and the reader cannot tell what the second line is for.
            seen += 1
            if seen > 1:
                return value
            continue
        return value
    return ""


def second_identifier_reason(stale: str, said: str) -> str:
    """Why a second identifier in a file is a fault, in the words of the case."""
    if stale == said:
        return (f"the file states {said!r} twice: the declaration at its start is the statement, "
                f"so the second line says nothing and a reader cannot tell what it is for")
    return f"the file states {stale!r} further down and {said!r} at its start"


def is_expression(value: str) -> bool:
    """Is this the value of an identifier line, and not a sentence that holds those words?

    A document of this project writes the words of an identifier in prose, and so does the data file
    of this tool. An SPDX expression is a list of licence names with AND, OR and WITH between them,
    and nothing else.
    """
    words = value.replace("(", " ").replace(")", " ").split()
    if not words or len(words) > 8:
        return False

    def licence_name(word: str) -> bool:
        # Every licence identifier carries a capital letter or a digit: MIT, Zlib, Apache-2.0,
        # LGPL-2.1-or-later. A word of plain lowercase letters belongs to a sentence.
        return bool(EXPRESSION_WORD.fullmatch(word)) and any(
            letter.isupper() or letter.isdigit() for letter in word)

    return all(word in ("AND", "OR", "WITH") or licence_name(word) for word in words)


def file_report(raw: bytes, kind: str, style: dict, config: dict, data: dict, path: str,
                record: dict) -> list[str]:
    """The reasons why one file fails `check`. An empty list means that it passes."""
    identifier = identifier_of(config, data, path)
    mine = our_identifiers(data)
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        return ["the file is not UTF-8 text and needs an entry in REUSE.toml"]
    head = text.replace("\r\n", "\n").split("\n")[:HEAD_LINES]
    if kind == "foreign":
        if any(mark in text for mark in config["markers"]):
            return ["a file with no content of ours carries our licence lines"]
        for line in head:
            if TAG in line and says_our_licence(tag_value(line), data):
                return [f"a file with no content of ours carries the identifier {tag_value(line)!r}"]
        return []
    form = form_of(kind, record)
    if form == "change-line":
        want = change_line(config, record, path)
        if want not in text:
            dated = [line for line in head if config["markers"][0] in line]
            if dated:
                return [f"the change notice says {dated[0].strip()!r} and not {want!r}"]
            return [f"the change notice is missing: {want}"]
        for line in head:
            if TAG in line and says_our_licence(tag_value(line), data):
                return ["a file of the original carries an identifier of ours under its notice"]
        return []
    own = config.get("own_copyright", "")
    name = own.split()[-1] if own else ""
    named = any("Copyright" in line and name in line for line in head) if name else True
    if form == "expression":
        doc = Lines(raw)
        start = notice_prologue(doc.lines, prologue_length(doc.lines, style), style)
        end = region_end(doc.lines, start, style)
        other = foreign_licence(doc.lines, start, end, text, data, record)
        if other:
            want = f"{other} AND {identifier}"
            said = [tag_value(line) for line in head if TAG in line]
            if want not in said:
                return [f"the identifier is {said[0]!r} and not {want!r}" if said
                        else f"no licence identifier in the first {HEAD_LINES} lines"]
            if not named:
                return [f"no copyright line of ours in the first {HEAD_LINES} lines"]
            if not names_other_party(doc.lines, start, end, text, name or "D-Ogi", data, record):
                return ["a file with a block of another project does not name the author of it"]
            stale = stale_identifier(text, path, want)
            if stale:
                return [second_identifier_reason(stale, want)]
            author = last_author_line(doc.lines, start, end, name or "D-Ogi", style)
            first = next((index for index in range(start, end) if TAG in doc.lines[index]), None)
            if author >= 0 and first is not None and first < author:
                return ["the licence identifier stands over the notice of the other author"]
            return []
    found = [line for line in head if TAG in line]
    if not found:
        return [f"no licence identifier in the first {HEAD_LINES} lines"]
    said = tag_value(found[0])
    if said != identifier:
        return [f"the identifier is {said!r} and not {identifier!r}"]
    stale = stale_identifier(text, path, said)
    if stale:
        return [second_identifier_reason(stale, said)]
    # A file of ours and a file of ours with a block of another author both name the licensor. A
    # file of the original with a change line of ours is named in that line and needs nothing more.
    if not named:
        return [f"no copyright line of ours in the first {HEAD_LINES} lines"]
    return []


# ---------------------------------------------------------------------------
# REUSE.toml
# ---------------------------------------------------------------------------

def reuse_annotations(tree: Path) -> list[dict]:
    """Every annotation of REUSE.toml: its paths, its copyright text and its licence.

    A file whose bytes cannot change says nothing about itself, so the annotation says it all. The
    check reads the three statements, not the paths alone: a licence that is not the licence of the
    class, a copyright text that does not name the licensor, and a changed file of another project
    without the dates of our changes are each a fault that the paths alone cannot show.
    """
    path = tree / "REUSE.toml"
    if not path.exists():
        return []
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    out: list[dict] = []
    for entry in data.get("annotations", []):
        value = entry.get("path", [])
        out.append({
            "paths": [value] if isinstance(value, str) else list(value),
            "copyright": str(entry.get("SPDX-FileCopyrightText", "")),
            "identifier": str(entry.get("SPDX-License-Identifier", "")),
        })
    return out


def reuse_paths(tree: Path) -> list[str]:
    """Every path that an annotation of REUSE.toml names."""
    return [path for note in reuse_annotations(tree) for path in note["paths"]]


def annotation_of(annotations: list[dict], path: str) -> dict | None:
    """The annotation that covers one path, or None.

    REUSE 3.3 gives a path to the last table of REUSE.toml that matches it. A tool of the REUSE
    project reads the same file, so this check reads it the same way: the general entries stand
    first and an entry of one directory or one path stands after them.
    """
    found = None
    for note in annotations:
        if matches_any(path, note["paths"]):
            found = note
    return found


def annotation_report(path: str, note: dict | None, config: dict, data: dict,
                      record: dict | None) -> list[str]:
    """The reasons why the annotation of one declared file fails `check`.

    A picture or another file whose bytes hold no text has no class: the scan reads the text of a
    file to find the work of another project in it, and such a file holds none to read. The licence
    of the area that the file lies in comes from its path alone, so the annotation of such a file is
    still read against it. An annotation that names the licensor alone says little: a licence of
    another area of this repository, or of another project, would pass as well. A file that keeps
    the terms of another project needs a hand decision in the data file, which gives it a class.
    """
    if note is None:
        return ["REUSE.toml holds no annotation for it"]
    own = config.get("own_copyright", "")
    name = own.split()[-1] if own else ""
    if record is None:
        here = identifier_of(config, data, path)
        if note["identifier"] != here:
            return [f"the annotation says the licence is {note['identifier']!r} and not {here!r}, "
                    "which is the licence of this area"]
        if name and name not in note["copyright"]:
            return [f"the annotation does not name {name} in SPDX-FileCopyrightText"]
        return []
    kind = record["class"]
    said = note["identifier"]
    if kind == "foreign":
        if says_our_licence(said, data):
            return [f"the annotation gives it {said!r}, and the file holds no content of ours"]
        return []
    want = identifier_of(config, data, path)
    kept = str(record.get("licence", "")) if kind == "ours" else ""
    if kept:
        # A hand decision says that this file keeps the terms that it was published under. Test
        # data and a measurement are such files: the project does not change their bytes, so the
        # licence line that each of them already carries is the licence that the annotation states.
        if said != kept:
            return [f"the annotation says the licence is {said!r}, and this file keeps {kept!r}"]
        if name and name not in note["copyright"]:
            return [f"the annotation does not name {name} in SPDX-FileCopyrightText"]
        return []
    other = str(record.get("licence", "")) if kind == "mixed" else ""
    if other:
        want = f"{other} AND {want}"
    if kind == "mixed" and not other:
        # The classification names no licence of the other project, because the file of that
        # project names none itself: DXVK states its licence once, in LICENSE. The annotation may
        # then name that licence beside ours, and the tool does not invent the name. What it does
        # refuse is a choice: every licence of such a file holds at the same time.
        parts = [part.strip() for part in said.split(" AND ")]
        if " OR " in said or want not in parts:
            return [f"the annotation says the licence is {said!r}, and a file of this class states "
                    f"{want!r} alone or together with the licence of the other project"]
    elif said != want:
        return [f"the annotation says the licence is {said!r} and not {want!r}"]
    if name and name not in note["copyright"]:
        return [f"the annotation does not name {name} in SPDX-FileCopyrightText"]
    if form_of(kind, record) == "change-line":
        if not record.get("first_change") or not record.get("last_change"):
            return ["the classification holds no date of our changes; run licence_origin.py again"]
        # The whole line, and not the two dates one at a time: with equal dates one date in the
        # text answered for both, and a wrong end date passed.
        want = change_line(config, record, path)
        if want not in note["copyright"]:
            return [f"the annotation does not carry the line of our changes, {want!r}"]
    return []


# ---------------------------------------------------------------------------
# Origin
# ---------------------------------------------------------------------------

def load_origin(name: str, given: str) -> dict:
    path = Path(given) if given else ORIGIN_DIR / f"{name}.json"
    if not path.exists():
        return {}
    import json
    return json.loads(path.read_text(encoding="utf-8"))


def record_of(origin: dict, path: str) -> dict:
    """The classification record of one file.

    A file without a record stops the tool. The first version answered "ours" for such a file, so a
    file that the scan had not seen lost the notice of its author: the tool put the identifier of
    the project in place of it, and `check` saw nothing wrong. The origin file is the only source of
    the class, so a gap in it is a fault of the inputs and not a file of ours.
    """
    record = origin.get("files", {}).get(path)
    if record is None:
        raise Problem(
            f"{path}: no record in the classification. tools/quality/licence_origin.py writes it; "
            "run it again for this repository"
        )
    return record


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------

def same_text(target: Path, want: str) -> bool:
    """Compare two texts without their line endings.

    A checkout with core.autocrlf writes CRLF into the work tree. The licence text and the notice
    are then the same text with other bytes, and a gate that compares the bytes would fail on every
    such machine and a second `apply` run would rewrite the file each time.
    """
    if not target.exists():
        return False
    have = target.read_text(encoding="utf-8").replace("\r\n", "\n")
    return have == want.replace("\r\n", "\n")


def licence_text(data: dict, main_root: Path, key: str) -> str:
    """The text of one licence: a file of the main repository, or a text of ours in the data file."""
    entry = data["text"][key]
    if "source" in entry:
        return (main_root / entry["source"]).read_text(encoding="utf-8")
    if "sentence" in entry:
        # The terms stand in NOTICE as well, and NOTICE is built from the same sentence. One
        # sentence in the data file is the only place where these words are written.
        return data["sentence"][entry["sentence"]].strip("\n") + "\n"
    return entry["body"].strip("\n") + "\n"


def licence_source(data: dict, key: str) -> str:
    entry = data["text"][key]
    return entry.get("source", "the data file")


def submodule_lines(tree: str) -> list[tuple[str, str, str]]:
    """Each submodule pointer of the tree: its path, the repository behind it, and its commit."""
    out = []
    urls = {}
    config = Path(tree) / ".gitmodules"
    if config.exists():
        path = ""
        for line in config.read_text(encoding="utf-8", errors="replace").splitlines():
            text = line.strip()
            if text.startswith("path"):
                path = text.partition("=")[2].strip()
            elif text.startswith("url") and path:
                urls[path] = text.partition("=")[2].strip()
    for line in git(tree, "ls-files", "-s").splitlines():
        head, _, path = line.partition("\t")
        parts = head.split()
        if parts and parts[0] == "160000":
            out.append((path.strip(), urls.get(path.strip(), ""), parts[1]))
    return sorted(out)


def submodule_text(tree: str) -> str:
    """The paragraph of the NOTICE that names each submodule pointer.

    A pointer holds no content, so it gets no notice of its own. The reader of the fork still has to
    know which revision of the other repository belongs to this one.
    """
    rows = submodule_lines(tree)
    if not rows:
        return "This repository has no submodule."
    lines = ["Submodules of this repository, which carry their own licenses and notices:"]
    for path, url, commit in rows:
        where = f" ({url})" if url else ""
        lines.append(f"  {path}{where} at commit {commit}")
    return "\n".join(lines)


def notice_text(data: dict, name: str, tree: str = "") -> str:
    body = data["notice"][name]["body"].strip("\n")
    sentence = data["sentence"]
    facts = sentence["notice2_body"]
    return body.format(
        notice1=sentence["required_notice_1"],
        notice2=sentence["required_notice_2"].format(notice2_body=facts),
        notice2_information=sentence["notice2_information"].format(notice2_body=facts),
        engine_notice=sentence["engine_notice"],
        fork_scope=sentence["fork_scope"].strip("\n"),
        additional_permission=sentence["additional_permission"].strip("\n"),
        media_permission=sentence["media_permission"].strip("\n"),
        name_and_marks=sentence["name_and_marks"].strip("\n"),
        lgpl_contact=sentence["lgpl_contact"].strip("\n"),
        efi_tpm_pointer=sentence["efi_tpm_pointer"],
        submodules=submodule_text(tree) if tree else "",
    ) + "\n"


def part_marker(want: str) -> str:
    """The line that says that our part of a document is in the file.

    A document of another project carries a part of ours at its end. The heading of that part is the
    line that a reader sees, so it is the line that answers whether the part is there, also when the
    words under it are of an earlier version.
    """
    lines = [line.strip() for line in want.strip("\n").splitlines() if line.strip()]
    for line in lines:
        if line.startswith("#"):
            return line
    return lines[0] if lines else ""


def document_text(data: dict, key: str, config: dict, path: str) -> str:
    """The text of a document that the tool writes: the contribution terms and the pull request box.

    A document of this project states the terms of the repository that it stands in, and not the
    terms of the main repository: our parts of a fork under the GNU LGPL are under that licence, so
    a document of ours in such a fork says so. The identifier and the copyright line therefore come
    from the repository and from the path of the document, as they do for every other file of ours.
    """
    body = data["document"][key]["body"].strip("\n")
    fields = {name: text.strip("\n") for name, text in data["sentence"].items()}
    fields["identifier"] = identifier_of(config, data, path)
    fields["own_copyright"] = config.get("own_copyright", "")
    return body.format(**fields) + "\n"


def sidecar_text(kind: str, config: dict, data: dict, path: str, record: dict) -> str:
    """The text of a `<name>.license` file, for a file whose format holds no comment.

    REUSE reads such a file in place of a header. ADR 0023 asks for the same line that a file with a
    comment carries.
    """
    identifier = identifier_of(config, data, path)
    if form_of(kind, record) == "change-line":
        return change_line(config, record, path) + "\n"
    own = config.get("own_copyright", "")
    lines = [own] if own else []
    lines.append(f"{TAG} {identifier}")
    return "\n".join(lines) + "\n"


def run(command: str, args) -> int:
    data = load_data(Path(args.data))
    config = repo_config(data, args.repo)
    origin = load_origin(args.repo, args.origin)
    tree = Path(args.tree).resolve()
    main_root = Path(args.main_root).resolve() if args.main_root else HERE.parent.parent
    base = args.base or origin.get("base", "")
    head = args.head or origin.get("head", "")

    paths = scope_files(str(tree), config, base, head)
    annotations = reuse_annotations(tree)
    declared = [path for note in annotations for path in note["paths"]]
    # The files that this tool writes carry the licence statement of the repository in their own
    # text, so they need no comment and no entry: REUSE.toml itself, NOTICE, and each licence text.
    own = {"REUSE.toml"}
    if args.repo in data["notice"]:
        own.add(data["notice"][args.repo]["path"])
    own.update(config.get("licence_files", {}))
    own.update(config.get("licence_prefix", {}))
    # A document that the tool writes whole states the licence in its own text. A document that is
    # one part of a longer file does not: that file keeps its class, and the file pass gives it the
    # header of its class, which is the change line of point 2b in a file of another project.
    own.update(entry["path"] for entry in config.get("document", []) if entry["mode"] == "whole")
    own.update(entry["source"] for entry in data["text"].values() if "source" in entry)
    changed: list[str] = []
    problems: list[str] = []
    counts = {"ours": 0, "mixed": 0, "foreign": 0, "declared": 0, "absent": 0}
    forms = {"change-line": 0, "expression": 0, "identifier": 0, "sidecar": 0, "untouched": 0}
    by_hand: list[str] = []
    # What the tool decided for each path, for the count against `git diff --name-status`.
    decided: dict[str, str] = {}

    for path in paths:
        full = tree / path
        # A submodule is a Git link, not a file. Nothing of ours is in it, and it holds no place for
        # a notice: the NOTICE of this repository names it with the commit that it has.
        if not full.is_file():
            counts["absent"] += 1
            decided[path] = "pointer"
            continue
        # A `.license` file is the header of the file beside it, in the REUSE form. It is ours and
        # carries the statement itself, so it needs no statement of its own.
        if path.endswith(".license"):
            counts["declared"] += 1
            decided[path] = "licence file"
            continue
        # A file that REUSE.toml declares keeps its bytes. Golden data, a file that a hash pins and
        # a generated reference output are such files, and some of them have a comment form. The
        # annotation carries what such a file cannot say itself, so the check reads it.
        if matches_any(path, declared):
            counts["declared"] += 1
            decided[path] = "declared"
            if matches_any(path, config.get("keep_bytes", [])):
                # Two statements for one file: a reader must then read both and say which one
                # holds. The file beside it is the statement, so the entry here must go.
                problems.append(f"{path}: REUSE.toml declares it and the data file asks for the "
                                "statement in the file beside it")
            if command == "check":
                note = annotation_of(annotations, path)
                here = origin.get("files", {}).get(path)
                for reason in annotation_report(path, note, config, data, here):
                    problems.append(f"{path}: {reason}")
            continue
        # A file that this tool writes states the licence in its own words. A licence text takes no
        # comment at all: a copy of it must stay the text that its project publishes, byte for byte.
        if path in own:
            counts["declared"] += 1
            decided[path] = "own text"
            continue
        record = record_of(origin, path)
        kind = record["class"]
        style = style_of(path, data)
        if style is not None and matches_any(path, config.get("keep_bytes", [])):
            # Another program writes the bytes of this file and would take a line of ours away at
            # its next run. The statement stands beside the file, in the form that REUSE reads.
            style = None
        if style is None:
            # The format of the file holds no comment. REUSE reads a `<name>.license` file beside it.
            if kind == "foreign":
                counts["declared"] += 1
                decided[path] = "untouched"
                continue
            counts[kind] += 1
            forms["sidecar"] += 1
            decided[path] = "sidecar"
            want = sidecar_text(kind, config, data, path, record)
            target = tree / (path + ".license")
            if command == "apply":
                if not same_text(target, want):
                    target.write_text(want, encoding="utf-8", newline="\n")
                    changed.append(path + ".license")
            elif not target.exists():
                problems.append(f"{path}: no comment form and no file {path}.license beside it")
            elif not same_text(target, want):
                problems.append(f"{path}.license: the line is not the line of the data file")
            continue
        counts[kind] += 1
        raw = full.read_bytes()
        form = form_of(kind, record)
        if form == "expression":
            doc = Lines(raw)
            at = prologue_length(doc.lines, style)
            if not foreign_licence(doc.lines, at, region_end(doc.lines, at, style),
                                   raw.decode("utf-8", "replace"), data, record):
                form = "identifier"
                by_hand.append(path)
        decided[path] = "untouched" if kind == "foreign" else (form or "identifier")
        forms[decided[path]] += 1
        if command == "apply":
            new = rewrite(raw, kind, style, config, data, path, record)
            if new != raw:
                full.write_bytes(new)
                changed.append(path)
        else:
            for reason in file_report(raw, kind, style, config, data, path, record):
                problems.append(f"{path}: {reason}")

    # Every `.license` file has the file that it belongs to beside it.
    tracked = [line for line in git(str(tree), "ls-files", "-z").split("\0") if line]
    for path in tracked:
        if path.endswith(".license") and not (tree / path[: -len(".license")]).is_file():
            problems.append(f"{path}: no file beside it that this licence line belongs to")

    # NOTICE and the licence texts.
    notice = data["notice"].get(args.repo)
    if notice:
        want = notice_text(data, args.repo, str(tree))
        target = tree / notice["path"]
        if command == "apply":
            if not same_text(target, want):
                target.write_text(want, encoding="utf-8", newline="\n")
                changed.append(notice["path"])
        elif not same_text(target, want):
            problems.append(f"{notice['path']}: the notice is not the text of the data file")

    # The documents of the contribution terms: a file of ours, or a paragraph in a file of another
    # project. The paragraph form adds the text once and changes nothing else in that file.
    for entry in config.get("document", []):
        want = document_text(data, entry["text"], config, entry["path"])
        target = tree / entry["path"]
        if entry["mode"] == "whole":
            if command == "apply":
                if not same_text(target, want):
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_text(want, encoding="utf-8", newline="\n")
                    changed.append(entry["path"])
            elif not same_text(target, want):
                problems.append(f"{entry['path']}: not the text of the data file")
            continue
        here = target.read_text(encoding="utf-8") if target.is_file() else ""
        # A checkout on Windows holds CRLF where the tool writes LF, and both are the same text.
        # Without this the tool reads its own text as missing and writes it a second time.
        if want.strip().replace("\r\n", "\n") in here.replace("\r\n", "\n"):
            continue
        # An older version of our part stands in the file: adding the new one would leave the reader
        # with two, and a person must read the two and say which one holds. A tool that writes the
        # second one quietly is worse than a tool that stops.
        if part_marker(want) and part_marker(want) in here:
            problems.append(f"{entry['path']}: it holds an older version of our part "
                            f"({part_marker(want)!r}): bring that part to the text of the data file")
            continue
        if command == "apply":
            target.parent.mkdir(parents=True, exist_ok=True)
            with target.open("a", encoding="utf-8", newline="\n") as handle:
                if here and not here.endswith("\n"):
                    handle.write("\n")
                handle.write(want if here else want.lstrip("\n"))
            changed.append(entry["path"])
        else:
            problems.append(f"{entry['path']}: the contribution terms are missing")

    # A file that holds a licence text and a note of ours under it: the text itself must stand at
    # its start, word for word.
    for rel, key in config.get("licence_prefix", {}).items():
        want = licence_text(data, main_root, key)
        target = tree / rel
        here = target.read_text(encoding="utf-8") if target.is_file() else ""
        if not here.replace("\r\n", "\n").lstrip("\ufeff").startswith(want.replace("\r\n", "\n")):
            problems.append(f"{rel}: does not begin with the text of {licence_source(data, key)}")
        # A reader of the licence file learns about every other text of terms that the repository
        # carries: the additional terms of the loader and of the TPM module, and the terms of the
        # name, the logo and the mascot. A note that falls out of this file leaves them unseen.
        for name in config.get("licence_files", {}):
            if name not in here:
                problems.append(f"{rel}: does not name {name}")

    for rel, key in config.get("licence_files", {}).items():
        want = licence_text(data, main_root, key)
        target = tree / rel
        if command == "apply":
            if not same_text(target, want):
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(want, encoding="utf-8", newline="\n")
                changed.append(rel)
        elif not target.exists():
            problems.append(f"{rel}: the licence text is missing")
        elif not same_text(target, want):
            problems.append(f"{rel}: the licence text is not the text of {licence_source(data, key)}")

    # The programs that write a medium check the bytes of a licence text before the first write.
    # Each of them holds the hash of that text in one line, and this keeps the line in step with
    # the text: a change of the terms that forgets a writer fails here.
    for pin in config.get("hash_pin", []):
        source = tree / pin["of"]
        if not source.is_file():
            problems.append(f"{pin['path']}: {pin['of']} is not in the repository")
            continue
        want = pin["line"].replace("{hash}", text_hash(source))
        target = tree / pin["path"]
        here = target.read_text(encoding="utf-8") if target.is_file() else ""
        if want in here:
            continue
        head = pin["line"].split("{hash}")[0]
        lines = [line for line in here.splitlines() if line.startswith(head)]
        if command == "apply" and len(lines) == 1:
            target.write_text(here.replace(lines[0], want, 1), encoding="utf-8", newline="")
            changed.append(pin["path"])
        else:
            problems.append(f"{pin['path']}: does not hold the hash of {pin['of']}")

    # Every entry of REUSE.toml names a file that exists.
    if command == "check" and declared:
        present = set(line for line in git(str(tree), "ls-files", "-z").split("\0") if line)
        for pattern in declared:
            if (tree / pattern).is_file():
                continue
            if not any(glob_to_regex(pattern).match(path) for path in present):
                problems.append(f"REUSE.toml: the entry {pattern!r} matches no file")

    # No file under the project licence alone goes into the LGPL engine.
    if command == "check" and args.engine_inputs:
        problems.extend(engine_check(Path(args.engine_inputs), data))

    # A fork: the header of each file of the original stays byte for byte, and the counts of this
    # tool and of `git diff --name-status` against the upstream base agree.
    audit: dict[str, int] = {}
    if command == "check" and config["scope"] == "fork":
        found, audit = fork_audit(str(tree), base, head, origin, data, paths, decided)
        problems.extend(found)

    if command == "apply":
        print(f"{args.repo}: {len(changed)} file(s) written, classes {counts}")
        for path in changed[:20]:
            print(f"  {path}")
        if len(changed) > 20:
            print(f"  ... and {len(changed) - 20} more")
        return 0

    print(f"{args.repo}: {len(paths)} file(s) in scope, classes {counts}, {len(problems)} problem(s)")
    print(f"  forms {forms}")
    # `declared` holds four kinds of file: a path that an annotation of REUSE.toml names, a
    # document that the tool writes whole, a `<name>.license` file, and a file of another person
    # that the tool does not touch. A reader who counts the annotations needs them apart.
    kinds = {kind: sum(1 for said in decided.values() if said == kind)
             for kind in ("declared", "own text", "licence file", "untouched", "pointer")}
    print(f"  of those, without a licence comment of their own {kinds}")
    if audit:
        print(f"  against the upstream base {audit}")
    if by_hand:
        print(f"  {len(by_hand)} file(s) of class mixed name no licence of another author in their "
              "own text and keep the identifier of the repository:")
        for path in by_hand:
            print(f"    {path}")
    for problem in problems:
        print(f"  {problem}")
    return 1 if problems else 0


def read_blobs(tree: str, specs: list[str]) -> dict[str, bytes]:
    """The bytes of several `<commit>:<path>` objects, in one call of git."""
    if not specs:
        return {}
    request = "\n".join(specs) + "\n"
    done = subprocess.run(
        ("git", "-C", tree, "cat-file", "--batch"),
        input=request.encode("utf-8"), stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True,
    ).stdout
    out: dict[str, bytes] = {}
    at = 0
    for spec in specs:
        end = done.find(b"\n", at)
        if end < 0:
            break
        header = done[at:end].decode("utf-8", "replace").split()
        if len(header) < 3:          # "<spec> missing"
            at = end + 1
            continue
        size = int(header[2])
        out[spec] = done[end + 1: end + 1 + size]
        at = end + 1 + size + 1
    return out


def first_block(lines: list[str], style: dict) -> tuple[int, list[str]]:
    """The first comment block of a file: where it starts and the lines of it.

    The block stops at the first line that is not a comment, a blank line included. The notice of
    the author of a file of the original stands in that block and must not change.
    """
    start = prologue_length(lines, style)
    end = start
    while end < len(lines) and is_comment(lines[end], style):
        end += 1
    return start, lines[start:end]


def fork_audit(tree: str, base: str, head: str, origin: dict, data: dict,
               paths: list[str], decided: dict[str, str]) -> tuple[list[str], dict[str, int]]:
    """Check a fork against its upstream base: headers byte for byte, and the counts.

    ADR 0023 asks that a file of the original keeps the header of its author. The classification says
    which files those are; this reads the bytes of the base and compares.
    """
    problems: list[str] = []
    files = origin.get("files", {})
    changed = [path for path in paths
               if files.get(path, {}).get("state") == "changed"
               and files.get(path, {}).get("class") != "foreign"]
    blobs = read_blobs(tree, [f"{base}:{path}" for path in changed])
    same = 0
    no_header = 0
    for path in changed:
        raw = blobs.get(f"{base}:{path}")
        full = Path(tree) / path
        style = style_of(path, data)
        if raw is None or style is None or not full.is_file():
            continue
        was = Lines(raw)
        now = Lines(full.read_bytes())
        _, block_was = first_block(was.lines, style)
        if not block_was:
            no_header += 1
            continue
        # The header of the author stands in the file, line by line and in its order. Our change can
        # put a line over it, so the comparison does not ask for the same place in the file.
        width = len(block_was)
        found = any(now.lines[at: at + width] == block_was
                    for at in range(0, max(1, len(now.lines) - width + 1)))
        if not found:
            problems.append(f"{path}: the header of the author is not the header of the base")
            continue
        same += 1
    name_status = git(tree, "diff", "--no-renames", "--diff-filter=AM", "--name-status", base, head)
    states: dict[str, str] = {}
    for line in name_status.splitlines():
        state, _, path = line.partition("\t")
        if path.strip():
            states[path.strip()] = "added" if state.strip() == "A" else "changed"
    added_paths = sum(1 for state in states.values() if state == "added")
    changed_paths = sum(1 for state in states.values() if state == "changed")
    if added_paths + changed_paths != len(paths):
        problems.append(
            f"the diff against the base names {added_paths + changed_paths} path(s) and the tool "
            f"reads {len(paths)}"
        )
    # Each changed file of the original carries one line of ours, in its own text or in a
    # `<name>.license` file beside it. Each added file of ours carries its own licence line. The
    # count of each form and the count of the diff must be the same number.
    out = {"added paths": added_paths, "changed paths": changed_paths,
           "changed with the header of the base": same,
           "changed with no comment in the base": no_header}
    for state in ("added", "changed"):
        for path, form in decided.items():
            if states.get(path) == state:
                key = f"{state}: {form}"
                out[key] = out.get(key, 0) + 1
    for state, total in (("added", added_paths), ("changed", changed_paths)):
        counted = sum(value for key, value in out.items() if key.startswith(f"{state}: "))
        if counted != total:
            problems.append(f"the tool decided {counted} {state} path(s) and the diff names {total}")
    return problems, out


def engine_inputs(listing: Path) -> list[tuple[str, str, str]]:
    """The engine inputs as (name, text, trouble), from the list that `pdb_sources.py` writes.

    A record of that list names the work tree, the path in it, and the commit of the submodule pin
    when the binary takes the file through a submodule. A plain list of paths, one a line, is read
    too: a control writes one.
    """
    raw = listing.read_text(encoding="utf-8")
    if not raw.lstrip().startswith("["):
        answers = []
        for line in raw.splitlines():
            path = line.strip()
            if not path or path.startswith("#"):
                continue
            source = Path(path)
            if not source.is_file():
                answers.append((path, "", f"engine input {path}: the file is not there"))
                continue
            answers.append((path, source.read_text(encoding="utf-8", errors="replace"), ""))
        return answers

    answers = []
    for record in json.loads(raw):
        tree = Path(record["tree"])
        rel = record["rel"]
        chain = record.get("chain") or []
        commit = record.get("commit") or ""
        name = f"{record['repo']}/{rel}" + (f" ({'/'.join(chain)} pin {commit[:12]})" if chain else "")
        if not commit:
            where = f"{'/'.join(chain)} is pinned at" if chain else "this build was made from"
            answers.append((name, "", f"engine input {name}: no tree holds the commit that "
                                      f"{where}, so the bytes in the binary are unknown"))
            continue
        if commit:
            shown = subprocess.run(["git", "-C", str(tree), "show", f"{commit}:{rel}"],
                                   capture_output=True, text=True, encoding="utf-8",
                                   errors="replace")
            if shown.returncode != 0:
                answers.append((name, "", f"engine input {name}: {shown.stderr.strip()[:160]}"))
                continue
            answers.append((name, shown.stdout, ""))
            continue
        source = tree / rel
        if not source.is_file():
            answers.append((name, "", f"engine input {name}: the file is not there"))
            continue
        answers.append((name, source.read_text(encoding="utf-8", errors="replace"), ""))
    return answers


def engine_check(listing: Path, data: dict) -> list[str]:
    """Fail when a source file of the Direct3D 12 engine carries terms of ours that the LGPL forbids.

    Two faults end in the same place. A file of ours under the project licence alone cannot go into
    a binary under the GNU LGPL, and a file of another author with a change of ours under the
    project licence cannot either: point 2 of the LGPL asks that the whole of the work is under the
    terms of the LGPL. The second fault hides better, because such a file keeps the identifier of
    its author and says the terms of our change in words.

    `pdb_sources.py` writes the list. A file that the binary takes through a submodule is read at the
    commit that the branch pins, and never from a work tree of the same name: the two hold other
    bytes, and a change of ours in a work tree is not a change in the binary. An input whose pinned
    commit no tree holds is a problem of its own, because then the check cannot say what the binary
    holds.
    """
    alone = data["identifier"]["polyform"]
    forbidden = [data["repo"][name]["mixed_line"]
                 for name in data["engine"]["noncommercial_repos"]]
    problems = []
    for path, text, trouble in engine_inputs(listing):
        if trouble:
            problems.append(trouble)
            continue
        said = [want for want in forbidden if want in text]
        if said:
            problems.append(
                f"engine input {path}: the change line names {alone} and cannot go into an "
                f"LGPL binary"
            )
            continue
        tags = [line.partition(TAG)[2] for line in text.splitlines() if TAG in line]
        if not tags:
            continue
        cleaned = [tag.replace("*/", "").replace("-->", "").strip() for tag in tags]
        # A member of an expression is enough. "MIT AND PolyForm-Noncommercial-1.0.0" says that the
        # whole file is under both, and the noncommercial part is the one that point 2 of the LGPL
        # refuses. A file of another author with a change of ours reads exactly like that.
        if any(alone in tag for tag in cleaned):
            said = next(tag for tag in cleaned if alone in tag)
            problems.append(
                f"engine input {path}: {said} holds {alone}, which cannot go into an LGPL binary"
            )
    return problems


# Each control holds one fault, and the words that `check` must say about that fault. A control
# that fails for another reason is not a control, so the words are part of it.
CONTROLS = {
    "missing-tag": "b.c: no licence identifier",
    "wrong-identifier": "b.c: the identifier is 'MIT'",
    "missing-copyright": "b.c: no copyright line of ours",
    "missing-record": "b.c: no record in the classification",
    "mixed-without-line": "m.c: the change notice is missing",
    "old-date": "m.c: the change notice says",
    "stale-entry": "the entry 'golden/*.bin' matches no file",
    "orphan-license": "gone.json.license: no file beside it",
    "engine-polyform": "cannot go into an LGPL binary",
    "area-tag": "LicenseRef-Nagi-EFI-TPM",
    "area-annotation": "which is the licence of this area",
    "two-statements": "REUSE.toml declares it and the data file asks for the statement",
}

# Which repository of the data file each control uses. The dates of a change notice are in the two
# LGPL forks only, so the control of a wrong date uses one of them.
CONTROL_REPO = {"old-date": "vkd3d-proton", "missing-copyright": "mesa",
                "two-statements": "dxvk"}


def writable(func, path, error):
    """Remove a file that Git made read only, which rmtree cannot remove on Windows."""
    if Path(path).exists():
        Path(path).chmod(0o700)
        func(path)


def control(name: str, out: Path, data: dict, main_root: Path) -> int:
    """Build one situation that the gate must refuse, and run `check` on it.

    Each control is a row of quick.ps1 that must fail. A control that passes says that `check` no
    longer finds the fault that the control holds. The control gives the row a failure only when
    `check` names that fault, and not when something else goes wrong.
    """
    if name not in CONTROLS:
        raise Problem(f"unknown control {name!r}: one of {', '.join(CONTROLS)}")
    polyform = data["identifier"]["polyform"]
    style = data["style"]["block_c"]
    root = out / name
    shutil.rmtree(root, onexc=writable)
    root.mkdir(parents=True)

    if name == "engine-polyform":
        source = root / "engine_input.cpp"
        source.write_text(
            f"// {TAG} {polyform}\nint engine(void);\n", encoding="utf-8", newline="\n"
        )
        listing = root / "inputs.txt"
        listing.write_text(f"{source}\n", encoding="utf-8", newline="\n")
        problems = engine_check(listing, data)
        for problem in problems:
            print(f"  {problem}")
        return verdict(name, "\n".join(problems))

    repo_name = CONTROL_REPO.get(name, "main")
    config = repo_config(data, repo_name)
    identifier = data["identifier"][config["ours"]]
    own = config.get("own_copyright", "")
    git_init(root)
    (root / "NOTICE").write_text(notice_text(data, repo_name, str(root)),
                                 encoding="utf-8", newline="\n")
    for rel, key in config.get("licence_files", {}).items():
        target = root / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(licence_text(data, main_root, key), encoding="utf-8", newline="\n")
    # The licence file of the repository and the contribution documents: a control holds everything
    # that a right repository holds, so that `check` names the planted fault and nothing else.
    for rel, key in config.get("licence_prefix", {}).items():
        target = root / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(licence_text(data, main_root, key) + "\nA note of ours.\n",
                          encoding="utf-8", newline="\n")
    # A document that the tool writes whole states the licence in its own text. A document that is
    # one part of a longer file keeps its class, so such a file carries the header of its class and
    # the classification of this control holds a record for it.
    documents = {}
    for entry in config.get("document", []):
        target = root / entry["path"]
        target.parent.mkdir(parents=True, exist_ok=True)
        body = document_text(data, entry["text"], config, entry["path"])
        if entry["mode"] != "whole":
            here = style_of(entry["path"], data) or style
            head = [comment(here, own)] if own else []
            head.append(comment(here, f"{TAG} {identifier_of(config, data, entry['path'])}"))
            body = "\n".join(head) + "\n" + body
            documents[entry["path"]] = {"state": "added", "class": "ours"}
        target.write_text(body, encoding="utf-8", newline="\n")

    # The file of another author, which our commit changes. Its header must stay as it is.
    header = comment(style, "Copyright (c) 2019 Another Author")
    (root / "m.c").write_text(f"{header}\nint m;\n", encoding="utf-8", newline="\n")
    (root / "data.json").write_text("{}\n", encoding="utf-8", newline="\n")
    commit(root, "the version of the other author", "Another Author")
    base = git(str(root), "rev-parse", "HEAD").strip()

    good_own = "\n".join(
        [comment(style, own)] if own else []) + ("\n" if own else "")
    (root / "a.c").write_text(
        f"{good_own}{comment(style, f'{TAG} {identifier}')}\nint a;\n",
        encoding="utf-8", newline="\n",
    )
    line = change_line(config, {"first_change": "2026-10-01", "last_change": "2026-12-20"}, "m.c")
    (root / "m.c").write_text(
        f"{header}\n{comment(style, line)}\n\nint m;\nint m2;\n", encoding="utf-8", newline="\n"
    )
    entries = ['version = 1\n\n[[annotations]]\npath = ["data.json"]\n'
               f'SPDX-License-Identifier = "{identifier}"\n']
    records = {
        **documents,
        "a.c": {"state": "added", "class": "ours"},
        "m.c": {"state": "changed", "class": "mixed",
                "first_change": "2026-10-01", "last_change": "2026-12-20"},
        "data.json": {"state": "added", "class": "ours"},
    }
    if name in ("missing-tag", "wrong-identifier", "missing-copyright", "missing-record"):
        records["b.c"] = {"state": "added", "class": "ours"}
        body = {
            "missing-tag": "int b;\n",
            "wrong-identifier": f"{comment(style, f'{TAG} MIT')}\nint b;\n",
            "missing-copyright": f"{comment(style, f'{TAG} {identifier}')}\nint b;\n",
            "missing-record": f"{good_own}{comment(style, f'{TAG} {identifier}')}\nint b;\n",
        }[name]
        (root / "b.c").write_text(body, encoding="utf-8", newline="\n")
        if name == "missing-record":
            del records["b.c"]
    elif name == "mixed-without-line":
        (root / "m.c").write_text(f"{header}\nint m;\nint m2;\n", encoding="utf-8", newline="\n")
    elif name == "old-date":
        stale = change_line(config, {"first_change": "2026-10-01", "last_change": "2026-11-02"},
                            "m.c")
        (root / "m.c").write_text(
            f"{header}\n{comment(style, stale)}\n\nint m;\nint m2;\n",
            encoding="utf-8", newline="\n",
        )
    elif name == "stale-entry":
        entries.append('\n[[annotations]]\npath = ["golden/*.bin"]\n'
                       f'SPDX-License-Identifier = "{identifier}"\n')
    elif name == "area-tag":
        # A file of ours in an area with other terms, with the identifier of the repository alone.
        # ADR 0023 asks for the additional terms of the EFI loader and of the TPM module there.
        area = config["area"][0]
        folder = area["paths"][0].split("*")[0].rstrip("/")
        rel = f"{folder}/b.c"
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_text(
            f"{good_own}{comment(style, f'{TAG} {identifier}')}\nint b;\n",
            encoding="utf-8", newline="\n",
        )
        records[rel] = {"state": "added", "class": "ours"}
    elif name == "area-annotation":
        # A file whose bytes hold no text, in an area with other terms. The annotation is the only
        # statement that such a file has, and it gives the identifier of the repository alone.
        area = config["area"][0]
        folder = area["paths"][0].split("*")[0].rstrip("/")
        rel = f"{folder}/picture.png"
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        (root / rel).write_bytes(b"\x89PNG\r\n\x1a\n\x00 eight bytes and a hole\n")
        entries.append(f'\n[[annotations]]\npath = ["{rel}"]\n'
                       f'SPDX-FileCopyrightText = "{own}"\n'
                       f'SPDX-License-Identifier = "{identifier}"\n')
    elif name == "two-statements":
        # The submodule list of this fork states our changes in the file beside it. An entry here
        # for the same path is a second statement, and a reader cannot tell which one holds.
        keep = config["keep_bytes"][0]
        (root / keep).write_text("[submodule \"a\"]\n", encoding="utf-8", newline="\n")
        (root / f"{keep}.license").write_text(
            change_line(config, {"first_change": "2026-10-01", "last_change": "2026-12-20"},
                        keep) + "\n", encoding="utf-8", newline="\n")
        entries.append(f'\n[[annotations]]\npath = ["{keep}"]\n'
                       f'SPDX-FileCopyrightText = "2026 D-Ogi"\n'
                       f'SPDX-License-Identifier = "{identifier}"\n')
        records[keep] = {"state": "changed", "class": "mixed",
                         "first_change": "2026-10-01", "last_change": "2026-12-20"}
    elif name == "orphan-license":
        (root / "gone.json.license").write_text(
            f"{TAG} {identifier}\n", encoding="utf-8", newline="\n"
        )
    (root / "REUSE.toml").write_text("".join(entries), encoding="utf-8", newline="\n")
    commit(root, "the version of this project", "D-Ogi")
    head = git(str(root), "rev-parse", "HEAD").strip()

    said = io.StringIO()
    with contextlib.redirect_stdout(said):
        try:
            run("check", argparse.Namespace(
                repo=repo_name, tree=str(root), data=str(DATA), origin=str(write_records(
                    root, base, head, records)), main_root=str(main_root),
                base=base, head=head, engine_inputs="",
            ))
        except Problem as error:
            print(f"licence_tags: {error}")
    print(said.getvalue(), end="")
    return verdict(name, said.getvalue())


def git_init(root: Path) -> None:
    subprocess.run(("git", "init", "-q", str(root)), check=True)
    for key, value in (("user.name", "Control"), ("user.email", "control@example.com"),
                       ("commit.gpgsign", "false"), ("core.autocrlf", "false")):
        subprocess.run(("git", "-C", str(root), "config", key, value), check=True)


def commit(root: Path, message: str, author: str) -> None:
    subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(
        ("git", "-C", str(root), "-c", f"user.name={author}",
         "-c", "user.email=author@example.com", "commit", "-q", "-m", message),
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )


def write_records(root: Path, base: str, head: str, records: dict) -> Path:
    """The classification file of a control repository, in the form that licence_origin.py writes."""
    import json
    path = root / "origin.json"
    path.write_text(
        json.dumps({"base": base, "head": head, "files": records}, indent=1),
        encoding="utf-8", newline="\n",
    )
    return path


def controls(out: Path, data: dict, main_root: Path) -> int:
    """Run every control. 0 when each one refused its repository, 1 when one of them did not."""
    missed = []
    for name in CONTROLS:
        if control(name, out, data, main_root) != 1:
            missed.append(name)
    if missed:
        print(f"licence_tags: the check passed {len(missed)} control(s): {', '.join(missed)}")
        return 1
    print(f"licence_tags: the check refused each of the {len(CONTROLS)} controls")
    return 0


def verdict(name: str, said: str) -> int:
    """1 when the check named the fault of this control, 0 when it did not."""
    if CONTROLS[name] in said:
        print(f"control {name}: the check named the fault, as it must")
        return 1
    print(f"control {name}: the check did not name '{CONTROLS[name]}'")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("apply", "check", "control", "controls"))
    parser.add_argument("--repo", default="main")
    parser.add_argument("--tree", default="", help="the work tree of that repository")
    parser.add_argument("--data", default=str(DATA))
    parser.add_argument("--origin", default="", help="the origin file; the default is by repository")
    parser.add_argument("--main-root", default="", help="the main repository, for the licence texts")
    parser.add_argument("--base", default="")
    parser.add_argument("--head", default="")
    parser.add_argument("--engine-inputs", default="",
                        help="a file with one source path of the engine for each line")
    parser.add_argument("--name", default="", choices=("", *CONTROLS),
                        help="which control to build, for the command `control`")
    parser.add_argument("--out", default="", help="where a control builds its repository")
    args = parser.parse_args(argv)
    try:
        if args.command in ("control", "controls"):
            if not args.out or (args.command == "control" and not args.name):
                raise Problem("a control needs --out, and `control` also needs --name")
            data = load_data(Path(args.data))
            main_root = Path(args.main_root or HERE.parent.parent)
            if args.command == "controls":
                return controls(Path(args.out), data, main_root)
            return control(args.name, Path(args.out), data, main_root)
        if not args.tree:
            raise Problem("--tree is required")
        return run(args.command, args)
    except Problem as error:
        print(f"licence_tags: {error}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
