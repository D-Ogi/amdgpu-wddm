# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the licence tag tool.

The tests give the tool bytes and read the bytes that come back. They cover each comment form, the
bytes that must not change (a byte order mark, a line ending, a shebang), the second run that
changes nothing, the run after a changed text, the forms that P008 r3 asks for, and each refusal of
`check`.
"""

import contextlib
import io
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
# The root of this repository: a test of REUSE.toml reads the real file.
REPO = HERE.parent.parent
sys.path.insert(0, str(HERE))

import licence_tags as lt  # noqa: E402

DATA = lt.load_data(lt.DATA)
MAIN = DATA["repo"]["main"]
MESA = DATA["repo"]["mesa"]
VKD3D = DATA["repo"]["vkd3d-proton"]
DXVK = DATA["repo"]["dxvk"]
POLYFORM = DATA["identifier"]["polyform"]
OWN = MAIN["own_copyright"]
LGPL = DATA["identifier"]["lgpl"]
MAIN_ROOT = HERE.parent.parent


def style(name):
    return DATA["style"][name]


def a_record(kind, state=None):
    """The classification record of one file, as licence_origin.py writes it."""
    return {
        "state": state or ("changed" if kind == "mixed" else "added"),
        "class": kind,
        "first_change": "2026-10-01",
        "last_change": "2026-12-20",
    }


def apply_bytes(raw, kind, style_name, config=MAIN, record=None, path="a.c"):
    return lt.rewrite(raw, kind, style(style_name), config, DATA, path,
                      record or a_record(kind))


def report_of(raw, kind, style_name, config=MAIN, record=None, path="a.c"):
    return lt.file_report(raw, kind, style(style_name), config, DATA, path,
                          record or a_record(kind))


class HeaderForms(unittest.TestCase):
    def test_c_header_takes_a_block_comment_on_the_first_line(self):
        out = apply_bytes(b"#include <stdio.h>\n", "ours", "block_c")
        self.assertEqual(
            out,
            (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
             "#include <stdio.h>\n").encode(),
        )

    def test_cpp_file_takes_a_line_comment(self):
        out = apply_bytes(b"int main() {}\n", "ours", "line_cpp")
        self.assertTrue(out.startswith(
            f"// {OWN}\n// SPDX-License-Identifier: {POLYFORM}\n".encode()))

    def test_markdown_takes_an_html_comment(self):
        out = apply_bytes(b"# Title\n", "ours", "html")
        self.assertEqual(
            out,
            (f"<!-- {OWN} -->\n<!-- SPDX-License-Identifier: {POLYFORM} -->\n"
             "# Title\n").encode(),
        )

    def test_cmd_file_takes_at_rem_before_echo_off(self):
        out = apply_bytes(b"@echo off\r\ndir\r\n", "ours", "rem")
        self.assertEqual(out.split(b"\r\n")[:2],
                         [f"@rem {OWN}".encode(),
                          f"@rem SPDX-License-Identifier: {POLYFORM}".encode()])

    def test_inf_file_takes_a_semicolon(self):
        out = apply_bytes(b"[Version]\r\n", "ours", "semicolon")
        self.assertTrue(out.startswith(f"; {OWN}".encode()))
        self.assertIn(b"; SPDX-License-Identifier:", out.splitlines()[1])


class BytesThatMustNotChange(unittest.TestCase):
    def test_a_shebang_stays_first(self):
        out = apply_bytes(b"#!/usr/bin/env python3\n'''Doc.'''\n", "ours", "hash")
        self.assertEqual(out.splitlines()[0], b"#!/usr/bin/env python3")
        self.assertIn(OWN.encode(), out.splitlines()[1])
        self.assertIn(b"# SPDX-License-Identifier:", out.splitlines()[2])

    def test_a_coding_line_stays_behind_the_shebang(self):
        raw = b"#!/usr/bin/env python3\n# -*- coding: utf-8 -*-\nimport os\n"
        out = apply_bytes(raw, "ours", "hash")
        self.assertEqual(out.splitlines()[:2], raw.splitlines()[:2])
        self.assertIn(OWN.encode(), out.splitlines()[2])
        self.assertIn(b"SPDX-License-Identifier:", out.splitlines()[3])

    def test_a_coding_line_without_a_shebang_stays_first(self):
        out = apply_bytes(b"# coding=utf-8\nimport os\n", "ours", "hash")
        self.assertEqual(out.splitlines()[0], b"# coding=utf-8")

    def test_a_byte_order_mark_stays(self):
        out = apply_bytes("\ufeffint a;\n".encode("utf-8"), "ours", "block_c")
        self.assertTrue(out.startswith(b"\xef\xbb\xbf"))
        self.assertIn(b"SPDX-License-Identifier:", out)

    def test_crlf_stays_crlf(self):
        out = apply_bytes(b"int a;\r\nint b;\r\n", "ours", "block_c")
        self.assertTrue(out.startswith(f"/* {OWN} */\r\n".encode()))
        self.assertIn(b"/* SPDX-License-Identifier:", out.splitlines()[1])
        self.assertEqual(out.count(b"\r\n"), 4)

    def test_a_file_without_a_last_newline_keeps_that(self):
        out = apply_bytes(b"int a;", "ours", "block_c")
        self.assertFalse(out.endswith(b"\n"))

    def test_powershell_comment_based_help_stays_the_first_block(self):
        raw = b"<#\n.SYNOPSIS\nDoes one thing.\n#>\nparam()\n"
        out = apply_bytes(raw, "ours", "hash")
        self.assertTrue(out.startswith(b"<#\n"))
        self.assertIn(f"#>\n# {OWN}\n# SPDX-License-Identifier:".encode(), out)

    def test_only_licence_lines_are_added(self):
        raw = b"/* The volume identity. */\nint a;\n"
        out = apply_bytes(raw, "ours", "block_c")
        added = [line for line in out.split(b"\n") if line not in raw.split(b"\n")]
        self.assertEqual(added, [f"/* {OWN} */".encode(),
                                 f"/* SPDX-License-Identifier: {POLYFORM} */".encode()])


class OwnFiles(unittest.TestCase):
    """A file that we added: the copyright line of the licensor and one identifier (P008 r3)."""

    def test_a_fork_file_of_ours_takes_the_copyright_line_and_one_identifier(self):
        out = apply_bytes(b"int a;\n", "ours", "block_c", MESA).decode()
        self.assertEqual(out.splitlines()[0], "/* Copyright (c) 2026 D-Ogi */")
        self.assertEqual(out.splitlines()[1], f"/* SPDX-License-Identifier: {POLYFORM} */")
        self.assertEqual(out.count("SPDX-License-Identifier"), 1)

    def test_a_copyright_line_that_is_there_already_is_not_written_twice(self):
        raw = b"/* Copyright (c) 2024 D-Ogi */\nint a;\n"
        out = apply_bytes(raw, "ours", "block_c", MESA).decode()
        self.assertEqual(out.count("Copyright"), 1)
        self.assertIn("2024 D-Ogi", out)

    def test_the_main_repository_writes_the_copyright_line_as_well(self):
        """P008 r3 asks for the line in a file of ours of every repository.

        A file travels alone, away from LICENSE.md and from NOTICE, and then the identifier alone
        does not say who gives the licence.
        """
        out = apply_bytes(b"int a;\n", "ours", "block_c", MAIN).decode()
        self.assertEqual(out.splitlines()[0], f"/* {OWN} */")
        self.assertEqual(out.splitlines()[1], f"/* SPDX-License-Identifier: {POLYFORM} */")

    def test_a_copyright_line_of_ours_is_not_written_a_second_time(self):
        raw = f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n".encode()
        self.assertEqual(apply_bytes(raw, "ours", "block_c", MAIN), raw)

    def test_a_file_of_ours_in_an_lgpl_fork_takes_the_lgpl_identifier(self):
        out = apply_bytes(b"int a;\n", "ours", "block_c", VKD3D).decode()
        self.assertIn(f"SPDX-License-Identifier: {LGPL}", out)
        self.assertNotIn(POLYFORM, out)

    def test_a_file_of_the_efi_loader_takes_the_additional_terms(self):
        out = apply_bytes(b"int a;\n", "ours", "block_c", MAIN,
                          path="tools/efi/stage/src/stage_ui.c").decode()
        self.assertIn(DATA["identifier"]["efi_tpm"], out)

    def test_a_file_outside_the_two_directories_keeps_the_project_identifier(self):
        out = apply_bytes(b"int a;\n", "ours", "block_c", MAIN,
                          path="driver/kmd/display.c").decode()
        self.assertIn(f"SPDX-License-Identifier: {POLYFORM}", out)
        self.assertNotIn("LicenseRef", out)


class ChangedFilesOfTheOriginal(unittest.TestCase):
    """A file of the original with our changes: its header stays, one line comes under it."""

    def test_the_header_stays_and_one_line_comes_under_it(self):
        raw = (b"/*\n * Copyright 2016 Red Hat.\n *\n * SPDX-License-Identifier: MIT\n */\n"
               b"\n#include \"radv.h\"\n")
        out = apply_bytes(raw, "mixed", "block_c", MESA).decode()
        self.assertIn("Copyright 2016 Red Hat.", out)
        self.assertIn("SPDX-License-Identifier: MIT", out)
        self.assertEqual(out.count("SPDX-License-Identifier"), 1)
        self.assertIn("/* Changes for Nagi (amdgpu-wddm): Copyright (c) 2026 D-Ogi. "
                      "PolyForm Noncommercial License 1.0.0, see NOTICE. */", out)
        self.assertEqual(raw.decode().split("*/")[0], out.split("*/")[0])

    def test_an_lgpl_fork_writes_the_two_dates_of_that_file(self):
        raw = b"/*\n * Copyright 2016 Jozef.\n */\n\nvoid f(void);\n"
        out = apply_bytes(raw, "mixed", "block_c", VKD3D).decode()
        self.assertIn("Changes for Nagi (amdgpu-wddm), 2026-10-01 to 2026-12-20: "
                      "Copyright (c) 2026 D-Ogi. GNU LGPL 2.1 or later, see NOTICE.", out)
        self.assertNotIn("SPDX-License-Identifier", out)

    def test_a_repository_without_the_dates_of_a_file_stops_the_tool(self):
        raw = b"/* Copyright 2016 Jozef. */\nvoid f(void);\n"
        with self.assertRaises(lt.Problem) as caught:
            apply_bytes(raw, "mixed", "block_c", VKD3D,
                        record={"state": "changed", "class": "mixed"})
        self.assertIn("no date", str(caught.exception))

    def test_the_lines_of_the_first_version_are_replaced(self):
        raw = (b"/* Copyright 2016 Red Hat. */\n"
               b"/* Changes for Nagi (amdgpu-wddm), see NOTICE: Copyright (c) 2026 D-Ogi. */\n"
               + f"/* SPDX-License-Identifier: {POLYFORM} */\n".encode()
               + b"\nint a;\n")
        out = apply_bytes(raw, "mixed", "block_c", MESA).decode()
        self.assertEqual(out.count("Changes for Nagi"), 1)
        self.assertEqual(out.count("SPDX-License-Identifier"), 0)
        self.assertIn("PolyForm Noncommercial License 1.0.0, see NOTICE.", out)

    def test_a_foreign_file_is_not_touched(self):
        raw = b"/* SPDX-License-Identifier: MIT */\nint a;\n"
        self.assertEqual(apply_bytes(raw, "foreign", "block_c", MESA), raw)


class ACommentBlockOfSeveralLines(unittest.TestCase):
    """A comment that a marker closes: a line of ours inside it would close it early."""

    def test_the_line_of_ours_stands_under_the_block_of_the_template(self):
        raw = (b"<!--\nPlease describe the intent of your contribution.\n\nAI slop will be "
               b"ignored.\n-->\n## Description\n")
        out = apply_bytes(raw, "mixed", "html", DXVK, record=a_record("mixed", "changed"),
                          path=".github/pull_request_template.md").decode()
        self.assertLess(out.index("-->"), out.index("Changes for Nagi"))
        self.assertIn("AI slop will be ignored.\n-->", out)

    def test_a_block_of_a_c_file_keeps_its_text_together(self):
        raw = (b"/*\n The order of the fields follows the Linux driver.\n Two lines, no star.\n*/\n"
               b"int a;\n")
        out = apply_bytes(raw, "mixed", "block_c", MESA,
                          record=a_record("mixed", "changed")).decode()
        self.assertIn(" Two lines, no star.\n*/", out)
        self.assertLess(out.index("*/"), out.index("Changes for Nagi"))


class TheDocumentsOfOneRepository(unittest.TestCase):
    """A document of ours states the terms of the repository that it stands in (P008, D020)."""

    def text(self, config, key="contributing", path="CONTRIBUTING-amdgpu-wddm.md"):
        return lt.document_text(DATA, key, config, path)

    def test_a_fork_under_the_lgpl_states_that_licence(self):
        self.assertIn(f"<!-- SPDX-License-Identifier: {LGPL} -->", self.text(VKD3D))
        self.assertNotIn(POLYFORM, self.text(VKD3D).splitlines()[1])

    def test_a_fork_under_the_project_licence_states_that_licence(self):
        self.assertIn(f"<!-- SPDX-License-Identifier: {POLYFORM} -->", self.text(MESA))

    def test_every_contribution_document_names_the_licensor(self):
        for name in ("main", "mesa", "dxvk", "vkd3d-proton", "dxil-spirv", "dxbc-spirv"):
            config = DATA["repo"][name]
            for entry in config.get("document", []):
                if entry["mode"] != "whole":
                    continue
                with self.subTest(repository=name, document=entry["path"]):
                    said = self.text(config, entry["text"], entry["path"])
                    self.assertIn(config["own_copyright"], said)

    def test_the_part_of_a_template_carries_no_licence_line(self):
        """It stands in a file of another project, which states its own licence."""
        said = self.text(MAIN, "pull_request", ".github/pull_request_template.md")
        self.assertNotIn(lt.TAG, said)
        self.assertNotIn("Copyright", said)


class TheNoticeOfOneRepository(unittest.TestCase):
    """The notice of a repository names the files of that repository, and its own terms.

    A fork holds no SECURITY.md and no picture of the mascot, so a sentence of its notice that
    names such a file says where it stands. The licence of a fork also adds no condition of ours:
    the two forks of the engine are under the GNU LGPL 2.1, which permits none.
    """

    PATH = re.compile(r"(?<![\w/.-])((?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+"
                      r"\.(?:md|txt|json|c|h|py|ps1))(?![\w/.-])")

    def notices(self):
        for name in ("main", "mesa", "dxvk", "vkd3d-proton", "dxil-spirv", "dxbc-spirv"):
            yield name, lt.notice_text(DATA, name)

    def test_every_file_that_a_notice_names_is_there_or_says_where_it_is(self):
        for name, text in self.notices():
            tree = REPO if name == "main" else REPO.parent / name
            if not (tree / "NOTICE").is_file():
                self.skipTest(f"the work tree of {name} is not beside this one")
            for sentence in text.replace("\n", " ").split(". "):
                if "D-Ogi/amdgpu-wddm" in sentence or "that repository" in sentence:
                    continue
                for said in self.PATH.findall(sentence):
                    with self.subTest(repository=name, path=said):
                        self.assertTrue((tree / said).exists(),
                                        f"{name}: the notice names {said} and the repository "
                                        f"holds no such file: {sentence.strip()}")

    def test_only_the_main_repository_states_a_condition_of_its_own(self):
        for name, text in self.notices():
            with self.subTest(repository=name):
                if name == "main":
                    self.assertIn("Required Notice: Unofficial community project", text)
                    continue
                self.assertNotIn("Required Notice: Unofficial community project", text)
                self.assertIn("not as a condition of this fork", text)


class OurFileWithAForeignBlock(unittest.TestCase):
    """Our own file that carries a block of another author: one expression (P008 r3, line 148)."""

    def test_the_identifier_of_the_other_author_joins_ours(self):
        raw = b"/* Copyright 2016 AMD\n * SPDX-License-Identifier: MIT\n */\nint a;\n"
        out = apply_bytes(raw, "mixed", "block_c", MAIN, record=a_record("mixed", "added")).decode()
        self.assertIn(f"SPDX-License-Identifier: MIT AND {POLYFORM}", out)
        self.assertEqual(out.count("SPDX-License-Identifier"), 1)
        self.assertIn("Copyright 2016 AMD", out)

    def test_the_grant_of_the_other_author_names_the_licence(self):
        grant = DATA["text"]["mit"]["grant"].strip().splitlines()
        body = "".join(f" * {line}\n" for line in grant)
        raw = ("/*\n * Copyright 2020 Valve Corporation\n *\n" + body + " */\nint a;\n").encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, record=a_record("mixed", "added")).decode()
        self.assertIn("Permission is hereby granted", out)
        self.assertIn(f"SPDX-License-Identifier: MIT AND {POLYFORM}", out)

    def test_a_file_that_names_no_licence_of_the_other_author_keeps_our_identifier(self):
        raw = b"/* The order of the fields follows the Linux driver. */\nint a;\n"
        out = apply_bytes(raw, "mixed", "block_c", MAIN, record=a_record("mixed", "added")).decode()
        self.assertIn(f"SPDX-License-Identifier: {POLYFORM}", out)
        self.assertIn("follows the Linux driver", out)

    def test_the_classification_can_name_the_licence_by_hand(self):
        raw = b"/* Tables from the AMD display code. */\nint a;\n"
        record = a_record("mixed", "added")
        record["licence"] = "MIT"
        out = apply_bytes(raw, "mixed", "block_c", MAIN, record=record).decode()
        self.assertIn(f"SPDX-License-Identifier: MIT AND {POLYFORM}", out)

    def test_our_part_of_such_a_file_names_the_licensor(self):
        """The notice of the other author says nothing about the part that is ours."""
        raw = b"/* Copyright 2016 AMD\n * SPDX-License-Identifier: MIT\n */\nint a;\n"
        record = a_record("mixed", "added")
        out = apply_bytes(raw, "mixed", "block_c", MAIN, record=record).decode()
        self.assertIn("Copyright 2016 AMD", out)
        self.assertIn(f"/* {OWN} */", out)
        self.assertLess(out.index("Copyright 2016 AMD"), out.index(OWN))
        self.assertLess(out.index(OWN), out.index("SPDX-License-Identifier: MIT AND"))

    def test_our_part_of_a_file_with_no_other_licence_names_the_licensor(self):
        raw = b"/* The order of the fields follows the Linux driver. */\nint a;\n"
        out = apply_bytes(raw, "mixed", "block_c", MAIN,
                          record=a_record("mixed", "added")).decode()
        self.assertIn(f"/* {OWN} */", out)
        self.assertIn("follows the Linux driver", out)

    def test_the_file_names_the_work_that_a_part_of_it_comes_from(self):
        """A port carries no notice of its author, so the line names the work and the commit."""
        raw = b"/* SPDX-License-Identifier: MIT */\nint a;\n"
        record = a_record("mixed", "added")
        record["licence"] = "MIT"
        record["licence_from"] = "5e247e4c165d of lonewolf0622"
        record["source"] = "lonewolf0622/bc250meshtaskwork, MIT"
        out = apply_bytes(raw, "mixed", "block_c", MESA, record=record).decode()
        self.assertIn("Parts of this file come from lonewolf0622/bc250meshtaskwork, MIT, "
                      "which commit 5e247e4c165d of this fork brought in.", out)
        self.assertEqual(report_of(out.encode(), "mixed", "block_c", MESA, record=record), [])

    def test_a_record_that_names_no_work_writes_no_such_line(self):
        raw = b"/* Copyright 2016 AMD\n * SPDX-License-Identifier: MIT\n */\nint a;\n"
        out = apply_bytes(raw, "mixed", "block_c", MESA,
                          record=a_record("mixed", "added")).decode()
        self.assertNotIn("Parts of this file come from", out)

    def test_a_notice_under_the_first_include_keeps_the_lines_of_ours_below_it(self):
        raw = (b"#include <stdlib.h>\n\n/*\n * Copyright 2020 Valve Corporation\n"
               b" * SPDX-License-Identifier: MIT\n */\nint a;\n")
        out = apply_bytes(raw, "mixed", "block_c", MESA,
                          record=a_record("mixed", "added")).decode()
        self.assertLess(out.index("#include <stdlib.h>"), out.index("Copyright 2020 Valve"))
        self.assertLess(out.index("Copyright 2020 Valve"), out.index(OWN))
        self.assertEqual(out.count("SPDX-License-Identifier"), 1)

    def test_a_file_of_class_mixed_without_the_copyright_line_fails(self):
        raw = f"/* SPDX-License-Identifier: MIT AND {POLYFORM} */\nint a;\n".encode()
        out = report_of(raw, "mixed", "block_c", MAIN, record=a_record("mixed", "added"))
        self.assertEqual(len(out), 1)
        self.assertIn("copyright line", out[0])


class SecondRun(unittest.TestCase):
    def test_a_second_run_changes_nothing_for_a_file_of_ours(self):
        once = apply_bytes(b"int a;\n", "ours", "block_c", MESA)
        self.assertEqual(apply_bytes(once, "ours", "block_c", MESA), once)

    def test_a_second_run_changes_nothing_for_a_changed_file(self):
        raw = b"/* SPDX-License-Identifier: MIT */\n/* Copyright 2016 Red Hat. */\n\nint a;\n"
        once = apply_bytes(raw, "mixed", "block_c", MESA)
        self.assertEqual(apply_bytes(once, "mixed", "block_c", MESA), once)

    def test_a_second_run_changes_nothing_for_an_expression(self):
        raw = b"/* Copyright 2016 AMD\n * SPDX-License-Identifier: MIT\n */\nint a;\n"
        record = a_record("mixed", "added")
        once = apply_bytes(raw, "mixed", "block_c", MAIN, record=record)
        self.assertEqual(apply_bytes(once, "mixed", "block_c", MAIN, record=record), once)

    def test_a_changed_text_replaces_the_line_of_the_run_before(self):
        raw = b"/* SPDX-License-Identifier: MIT */\n\nint a;\n"
        once = apply_bytes(raw, "mixed", "block_c", MESA)
        changed = dict(MESA)
        changed["mixed_line"] = ("Changes for Nagi (amdgpu-wddm): Copyright (c) 2027 D-Ogi. "
                                "PolyForm Noncommercial License 1.0.0, see NOTICE.")
        twice = lt.rewrite(once, "mixed", style("block_c"), changed, DATA, "a.c", a_record("mixed"))
        self.assertIn(b"2027", twice)
        self.assertNotIn(b"2026 D-Ogi", twice)
        self.assertEqual(twice.count(b"Changes for Nagi"), 1)

    def test_a_wrong_identifier_of_an_earlier_run_is_corrected(self):
        raw = b"/* SPDX-License-Identifier: MIT */\nint a;\n"
        out = apply_bytes(raw, "ours", "block_c")
        self.assertEqual(out, (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
                               "int a;\n").encode())


class MixedLineEndings(unittest.TestCase):
    """A file with both kinds of line ending keeps the ending of every line that stays."""

    def test_only_the_new_line_takes_the_dominant_ending(self):
        raw = (b"/* SPDX-License-Identifier: MIT */\r\n"
               b"#ifndef GUARD\r\n"
               b"#define GUARD\n"          # one line with a bare newline
               b"int a;\r\n")
        out = apply_bytes(raw, "ours", "block_c")
        self.assertEqual(out.count(b"\r\n"), raw.count(b"\r\n") + 1)
        self.assertEqual(out.count(b"\n") - out.count(b"\r\n"), 1)
        self.assertIn(f"/* SPDX-License-Identifier: {POLYFORM} */\r\n".encode(), out)
        self.assertIn(f"/* {OWN} */\r\n".encode(), out)

    def test_a_file_of_bare_newlines_keeps_them(self):
        raw = b"/* SPDX-License-Identifier: MIT */\nint a;\n"
        out = apply_bytes(raw, "ours", "block_c")
        self.assertEqual(out.count(b"\r"), 0)


class BlankLines(unittest.TestCase):
    """The blank lines of the file itself, which a second run must not eat."""

    def test_two_blank_lines_under_a_foreign_header_stay_two(self):
        raw = (b"/* Copyright 2021 Another Author\n * SPDX-License-Identifier: MIT\n */\n"
               b"\n\n#ifndef GUARD\n")
        once = apply_bytes(raw, "mixed", "block_c")
        twice = apply_bytes(once, "mixed", "block_c")
        self.assertEqual(once, twice)
        self.assertEqual(once.count(b"\n\n\n"), 1)
        self.assertIn(b"*/\n/* Changes for Nagi", once)


class MitGrant(unittest.TestCase):
    def test_the_full_mit_text_of_a_file_of_ours_becomes_the_project_tag(self):
        grant = DATA["text"]["mit"]["grant"].strip().splitlines()
        body = "".join(f" * {line}\n" for line in grant)
        raw = ("/*\n * Copyright (c) 2026 D-Ogi\n *\n" + body + " */\nint a;\n").encode()
        out = apply_bytes(raw, "ours", "block_c").decode()
        self.assertIn("Copyright (c) 2026 D-Ogi", out)
        self.assertNotIn("Permission is hereby granted", out)
        self.assertIn(f"SPDX-License-Identifier: {POLYFORM}", out)

    def test_a_sentence_that_looks_like_one_grant_line_stays(self):
        raw = (b"/* The above copyright notice and this permission notice shall be included in */"
               b"\nint a;\n")
        out = apply_bytes(raw, "ours", "block_c").decode()
        self.assertIn("The above copyright notice", out)


class Check(unittest.TestCase):
    def test_a_file_of_ours_without_a_tag_fails(self):
        self.assertEqual(
            report_of(b"int a;\n", "ours", "block_c"),
            [f"no licence identifier in the first {lt.HEAD_LINES} lines"],
        )

    def test_a_wrong_identifier_fails(self):
        out = report_of(b"/* SPDX-License-Identifier: MIT */\n", "ours", "block_c")
        self.assertEqual(len(out), 1)
        self.assertIn("'MIT'", out[0])

    def test_a_correct_file_passes(self):
        raw = f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n".encode()
        self.assertEqual(report_of(raw, "ours", "block_c"), [])

    def test_a_file_of_ours_without_the_copyright_line_fails(self):
        raw = f"/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n".encode()
        out = report_of(raw, "ours", "block_c")
        self.assertEqual(len(out), 1)
        self.assertIn("copyright line", out[0])

    def test_a_fork_file_of_ours_without_the_copyright_line_fails(self):
        raw = f"/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n".encode()
        out = report_of(raw, "ours", "block_c", MESA)
        self.assertEqual(len(out), 1)
        self.assertIn("copyright line", out[0])

    def test_a_changed_file_without_the_change_notice_fails(self):
        raw = b"/* SPDX-License-Identifier: MIT */\nint a;\n"
        out = report_of(raw, "mixed", "block_c", MESA)
        self.assertEqual(len(out), 1)
        self.assertIn("the change notice is missing", out[0])

    def test_a_changed_file_with_an_identifier_of_ours_fails(self):
        raw = (b"/* Copyright 2016 Red Hat. */\n"
               b"/* Changes for Nagi (amdgpu-wddm): Copyright (c) 2026 D-Ogi. PolyForm "
               b"Noncommercial License 1.0.0, see NOTICE. */\n"
               + f"/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n".encode())
        out = report_of(raw, "mixed", "block_c", MESA)
        self.assertEqual(len(out), 1)
        self.assertIn("identifier of ours under its notice", out[0])

    def test_a_date_older_than_our_last_change_fails(self):
        raw = (b"/* Copyright 2016 Jozef. */\n"
               b"/* Changes for Nagi (amdgpu-wddm), 2026-10-01 to 2026-11-02: Copyright (c) 2026 "
               b"D-Ogi. GNU LGPL 2.1 or later, see NOTICE. */\nvoid f(void);\n")
        out = report_of(raw, "mixed", "block_c", VKD3D)
        self.assertEqual(len(out), 1)
        self.assertIn("2026-12-20", out[0])

    def test_a_foreign_file_with_our_lines_fails(self):
        raw = b"/* Changes for Nagi (amdgpu-wddm): Copyright (c) 2026 D-Ogi. */\n"
        self.assertEqual(len(report_of(raw, "foreign", "block_c", MESA)), 1)

    def test_a_tag_deeper_than_the_window_fails(self):
        raw = ((b"int a;\n" * (lt.HEAD_LINES + 1))
               + f"/* SPDX-License-Identifier: {POLYFORM} */\n".encode())
        self.assertEqual(len(report_of(raw, "ours", "block_c")), 1)

    def test_the_same_identifier_a_second_time_fails(self):
        """Four headers of this project declared the licence again under an include line."""
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
               f'#include "other.h"\n/* SPDX-License-Identifier: {POLYFORM} */\n'
               f"int a;\n").encode()
        out = report_of(raw, "ours", "block_c")
        self.assertEqual(len(out), 1)
        self.assertIn("twice", out[0])

    def test_one_identifier_under_an_include_line_passes(self):
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
               f'#include "other.h"\nint a;\n').encode()
        self.assertEqual(report_of(raw, "ours", "block_c"), [])


class AGrantWithOtherLineBreaks(unittest.TestCase):
    """The author of a file broke the lines of the MIT grant where the file needed it.

    The grant is the licence of that author, and a file that holds it must state MIT beside our
    licence. A comparison of whole lines misses the grant of such a file and the file then states
    our licence alone over the text of somebody else.
    """

    WRAPPED = (
        "/*\n * Copyright 2020 Intel Corporation\n *\n"
        " * Permission is hereby granted, free of charge, to any person obtaining a\n"
        " * copy of this software and associated documentation files (the\n"
        " * \"Software\"), to deal in the Software without restriction, including\n"
        " * without limitation the rights to use, copy, modify, merge, publish,\n"
        " * distribute, sub license, and/or sell copies of the Software, and to\n"
        " * permit persons to whom the Software is furnished to do so, subject to\n"
        " * the following conditions:\n */\n"
    )

    def test_the_file_takes_the_joint_expression(self):
        raw = (f"/* SPDX-License-Identifier: {POLYFORM} */\n" + self.WRAPPED + "void f(void);\n"
               ).encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, record=a_record("mixed", "added"),
                          path="a.c").decode()
        self.assertIn(f"MIT AND {POLYFORM}", out)
        self.assertIn("Copyright 2020 Intel Corporation", out)
        self.assertIn(OWN, out)

    def test_the_expression_and_our_line_go_under_the_notice(self):
        raw = (f"/* SPDX-License-Identifier: {POLYFORM} */\n" + self.WRAPPED + "void f(void);\n"
               ).encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, record=a_record("mixed", "added"),
                          path="a.c").decode()
        lines = out.split("\n")
        notice = next(index for index, line in enumerate(lines) if "Intel Corporation" in line)
        self.assertLess(notice, lines.index(f"/* {OWN} */"))
        self.assertLess(notice, next(index for index, line in enumerate(lines)
                                     if "SPDX-License-Identifier" in line))

    def test_the_check_refuses_an_identifier_over_the_notice(self):
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: MIT AND {POLYFORM} */\n"
               + self.WRAPPED + "void f(void);\n").encode()
        out = report_of(raw, "mixed", "block_c", MESA, record=a_record("mixed", "added"),
                        path="a.c")
        self.assertEqual(len(out), 1)
        self.assertIn("over the notice", out[0])

    def test_the_check_refuses_our_identifier_alone_on_such_a_file(self):
        raw = (f"/* SPDX-License-Identifier: {POLYFORM} */\n" + self.WRAPPED + "void f(void);\n"
               ).encode()
        out = report_of(raw, "mixed", "block_c", MESA, record=a_record("mixed", "added"),
                        path="a.c")
        self.assertEqual(len(out), 1)
        self.assertIn("MIT AND", out[0])


class ANoticeUnderTheHeaderOfTheAuthor(unittest.TestCase):
    """A file of the original can carry a line of code over the header of its author."""

    def test_the_change_notice_goes_under_the_header_and_not_over_the_file(self):
        raw = ("#include \"util/bootstrap.h\"\n/*\n * Copyright 2020 Intel Corporation\n"
               " * SPDX-License-Identifier: MIT\n */\nvoid f(void);\n").encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, path="a.c").decode()
        lines = out.split("\n")
        self.assertTrue(lines[0].startswith("#include"))
        self.assertLess(lines.index(" */"), next(
            index for index, line in enumerate(lines) if "Changes for Nagi" in line))

    def test_no_blank_line_stays_at_the_start_of_the_file(self):
        raw = ("/* Changes for Nagi (amdgpu-wddm): Copyright (c) 2026 D-Ogi. PolyForm "
               "Noncommercial License 1.0.0, see NOTICE. */\n\n#include \"util/bootstrap.h\"\n"
               "/*\n * Copyright 2020 Intel Corporation\n * SPDX-License-Identifier: MIT\n */\n"
               "void f(void);\n").encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, path="a.c").decode()
        self.assertTrue(out.startswith("#include"))
        self.assertEqual(out.count("Changes for Nagi"), 1)

    def test_a_header_that_stands_first_keeps_the_notice_under_it(self):
        raw = ("/*\n * Copyright 2020 Intel Corporation\n * SPDX-License-Identifier: MIT\n */\n"
               "void f(void);\n").encode()
        out = apply_bytes(raw, "mixed", "block_c", MESA, path="a.c").decode()
        lines = out.split("\n")
        self.assertLess(lines.index(" */"), next(
            index for index, line in enumerate(lines) if "Changes for Nagi" in line))


class TwoCommentFormsInOneFile(unittest.TestCase):
    """A C file holds both comment forms, and the tool must read the region to the end of it.

    The project wrote its first licence lines as `//` comments. The lines of today are `/* */`
    blocks, and a region that stops at the first `//` line leaves the old identifier in the file,
    under the new one. The file then states two licences and a reader cannot tell which holds.
    """

    def test_an_old_identifier_in_the_other_comment_form_goes(self):
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
               "// SPDX-License-Identifier: MIT\n#pragma once\n").encode()
        out = apply_bytes(raw, "ours", "block_c", path="a.h").decode()
        self.assertEqual(out.count("SPDX-License-Identifier:"), 1)
        self.assertIn(POLYFORM, out)
        self.assertIn("#pragma once", out)

    def test_such_a_file_fails_the_check(self):
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
               "// SPDX-License-Identifier: MIT\n#pragma once\n").encode()
        out = report_of(raw, "ours", "block_c", path="a.h")
        self.assertEqual(len(out), 1)
        self.assertIn("MIT", out[0])

    def test_a_licence_line_in_a_string_of_a_generator_is_not_a_second_licence(self):
        raw = (f"# Copyright (c) 2026 D-Ogi\n# SPDX-License-Identifier: {POLYFORM}\n"
               "\"\"\"A generator.\"\"\"\n\nBANNER = \"\"\"\\\n"
               "/* SPDX-License-Identifier: MIT */\n\"\"\"\n").encode()
        self.assertEqual(report_of(raw, "ours", "hash", path="a.py"), [])

    def test_a_sentence_that_holds_the_words_of_an_identifier_is_not_one(self):
        raw = (f"# Copyright (c) 2026 D-Ogi\n# SPDX-License-Identifier: {POLYFORM}\n"
               f"# SPDX-License-Identifier: {POLYFORM}. A file of Mesa keeps the notice of its\n"
               "# author.\n").encode()
        self.assertEqual(report_of(raw, "ours", "hash", path="a.toml"), [])

    def test_a_comment_line_that_is_not_a_licence_line_stays(self):
        raw = (f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\n"
               "// Optional trailer of the caps blob.\n#pragma once\n").encode()
        out = apply_bytes(raw, "ours", "block_c", path="a.h").decode()
        self.assertIn("// Optional trailer of the caps blob.", out)
        self.assertEqual(out.count("SPDX-License-Identifier:"), 1)


class Patterns(unittest.TestCase):
    def test_two_stars_cross_a_directory_and_one_star_does_not(self):
        self.assertTrue(lt.matches_any("a/b/c.json", ["a/**"]))
        self.assertFalse(lt.matches_any("a/b/c.json", ["a/*.json"]))
        self.assertTrue(lt.matches_any("a/c.json", ["a/*.json"]))

    def test_a_style_comes_from_the_suffix_or_the_name(self):
        self.assertEqual(lt.style_of("x/y.ps1", DATA)["prefix"], "# ")
        self.assertEqual(lt.style_of("x/meson.build", DATA)["prefix"], "# ")
        self.assertIsNone(lt.style_of("x/data.json", DATA))
        self.assertIsNone(lt.style_of("x/picture.png", DATA))


class Sidecar(unittest.TestCase):
    """A file whose format holds no comment: the line stands in <name>.license beside it."""

    def test_a_file_of_ours_gets_the_copyright_line_and_the_identifier(self):
        text = lt.sidecar_text("ours", MESA, DATA, "data.json", a_record("ours"))
        self.assertEqual(text, f"Copyright (c) 2026 D-Ogi\nSPDX-License-Identifier: {POLYFORM}\n")

    def test_a_changed_file_of_the_original_gets_the_change_line(self):
        text = lt.sidecar_text("mixed", VKD3D, DATA, "x.json", a_record("mixed"))
        self.assertEqual(
            text,
            "Changes for Nagi (amdgpu-wddm), 2026-10-01 to 2026-12-20: Copyright (c) 2026 D-Ogi. "
            "GNU LGPL 2.1 or later, see NOTICE.\n",
        )


class EngineInputs(unittest.TestCase):
    def test_a_file_under_the_project_licence_alone_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            alone = root / "alone.cpp"
            alone.write_text(f"// SPDX-License-Identifier: {POLYFORM}\n", encoding="utf-8")
            both = root / "both.cpp"
            both.write_text(f"// SPDX-License-Identifier: {LGPL}\n", encoding="utf-8")
            listing = root / "inputs.txt"
            listing.write_text(f"{alone}\n{both}\n", encoding="utf-8")
            out = lt.engine_check(listing, DATA)
            self.assertEqual(len(out), 1)
            self.assertIn("alone.cpp", out[0])

    def test_a_file_of_another_author_with_a_noncommercial_change_fails(self):
        """The identifier of such a file stays MIT, and the terms of our change stand in words.

        Such a file would reach an LGPL binary with no wrong identifier in it, which is why the
        check reads the words of the change line too. The Direct3D 12 engine takes dxbc-spirv
        through the submodule of dxil-spirv, and that submodule is pinned at a commit of the
        authors of dxbc-spirv today, so no change of ours is in that binary now.
        """
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            mixed = root / "mixed.cpp"
            mixed.write_text(
                "// Copyright (c) 2024 Another Author\n"
                "// SPDX-License-Identifier: MIT\n"
                f"// {DATA['repo']['dxbc-spirv']['mixed_line']}\n",
                encoding="utf-8")
            listing = root / "inputs.txt"
            listing.write_text(f"{mixed}\n", encoding="utf-8")
            out = lt.engine_check(listing, DATA)
            self.assertEqual(len(out), 1)
            self.assertIn("the change line names", out[0])

    def test_a_file_of_another_author_with_an_lgpl_change_passes(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            mixed = root / "mixed.cpp"
            line = DATA["repo"]["dxil-spirv"]["mixed_line"].format(first="2026-10-01",
                                                                   last="2026-12-20")
            mixed.write_text(
                "// Copyright (c) 2024 Another Author\n"
                "// SPDX-License-Identifier: MIT\n"
                f"// {line}\n",
                encoding="utf-8")
            listing = root / "inputs.txt"
            listing.write_text(f"{mixed}\n", encoding="utf-8")
            self.assertEqual(lt.engine_check(listing, DATA), [])

    def test_a_file_that_the_binary_takes_through_a_submodule_is_read_at_the_pin(self):
        """The work tree of a fork and the pin of its submodule hold other bytes.

        A change of ours in the work tree is not in the binary while the pin stands at a commit
        without it. A check that reads the work tree says the opposite, which is a false alarm
        about an LGPL binary.
        """
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            tree = root / "fork"
            tree.mkdir()
            lt.git_init(tree)
            source = tree / "ir" / "ir.h"
            source.parent.mkdir()
            source.write_text("// SPDX-License-Identifier: MIT\n", encoding="utf-8", newline="\n")
            lt.commit(tree, "the version of the author", "Another Author")
            pin = lt.git(str(tree), "rev-parse", "HEAD").strip()
            source.write_text(
                "// SPDX-License-Identifier: MIT\n"
                f"// {DATA['repo']['dxbc-spirv']['mixed_line']}\n",
                encoding="utf-8", newline="\n")
            lt.commit(tree, "a change of ours", "D-Ogi")

            record = {"repo": "fork", "tree": str(tree), "rel": "ir/ir.h",
                      "chain": ["fork"], "commit": pin, "binaries": ["engine12-x64-rel"]}
            listing = root / "inputs.json"
            listing.write_text(json.dumps([record]), encoding="utf-8")
            self.assertEqual(lt.engine_check(listing, DATA), [])

            record["commit"] = lt.git(str(tree), "rev-parse", "HEAD").strip()
            listing.write_text(json.dumps([record]), encoding="utf-8")
            out = lt.engine_check(listing, DATA)
            self.assertEqual(len(out), 1)
            self.assertIn("the change line names", out[0])

    def test_an_input_whose_pin_is_unknown_is_a_problem(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            listing = root / "inputs.json"
            listing.write_text(json.dumps([{
                "repo": "fork", "tree": str(root), "rel": "ir/ir.h",
                "chain": ["dxil-spirv", "dxbc-spirv"], "commit": "", "binaries": ["x"],
            }]), encoding="utf-8")
            out = lt.engine_check(listing, DATA)
            self.assertEqual(len(out), 1)
            self.assertIn("unknown", out[0])


class Texts(unittest.TestCase):
    def test_the_licence_text_is_the_plain_file_of_the_main_repository(self):
        text = lt.licence_text(DATA, MAIN_ROOT, "polyform")
        plain = MAIN_ROOT / "docs" / "licenses" / "PolyForm-Noncommercial-1.0.0.txt"
        self.assertEqual(text, plain.read_text(encoding="utf-8"))

    def test_the_licence_file_of_the_repository_begins_with_that_text(self):
        """LICENSE.md may hold a note of ours under the licence, and nothing above or inside it."""
        here = (MAIN_ROOT / "LICENSE.md").read_text(encoding="utf-8").replace("\r\n", "\n")
        want = lt.licence_text(DATA, MAIN_ROOT, "polyform").replace("\r\n", "\n")
        self.assertTrue(here.startswith(want))
        self.assertIn("LICENSE-EFI-TPM.md", here[len(want):])

    def test_the_efi_and_tpm_terms_come_from_the_data_file(self):
        text = lt.licence_text(DATA, MAIN_ROOT, "efi_tpm")
        self.assertIn("Additional terms for the Nagi EFI loader", text)
        self.assertIn("Nagi EFI / TPM by D-Ogi, github.com/D-Ogi/amdgpu-wddm", text)

    def test_every_notice_is_complete_and_names_the_project(self):
        for name in DATA["notice"]:
            with self.subTest(name=name):
                text = lt.notice_text(DATA, name)
                self.assertNotIn("{", text)
                self.assertIn("Nagi (amdgpu-wddm)", text)

    def test_the_main_notice_holds_the_texts_that_the_decision_names(self):
        text = lt.notice_text(DATA, "main")
        self.assertIn("Additional permission for the Direct3D 12 engine", text)
        self.assertIn("amdgpu_wddm_vkd3d32.dll", text)
        self.assertIn("https://github.com/D-Ogi", text)
        self.assertIn("LICENSE-EFI-TPM.md", text)
        self.assertIn("Name, logo and mascot", text)
        self.assertNotIn("@", text.replace("github.com", ""))

    def test_a_polyform_fork_notice_begins_with_the_scope(self):
        for name in ("mesa", "dxvk", "dxbc-spirv"):
            with self.subTest(name=name):
                text = lt.notice_text(DATA, name)
                self.assertIn("All other parts of this repository keep their own licenses", text)


class Submodules(unittest.TestCase):
    def test_the_notice_names_each_pointer_with_its_commit(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            lt.git_init(root)
            (root / "a.c").write_text("int a;\n", encoding="utf-8")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            lines = lt.submodule_lines(str(root))
            self.assertEqual(lines, [])
            self.assertIn("no submodule", lt.submodule_text(str(root)))


class Annotations(unittest.TestCase):
    """What an annotation of REUSE.toml must say about a file whose bytes cannot change.

    Such a file carries no comment, so the annotation is the whole statement: the licence of its
    class, the licensor, and the dates of our changes where the file is one of another project.
    """

    def report(self, note, config=MAIN, record=None, path="data.json"):
        return lt.annotation_report(path, note, config, DATA, record or a_record("ours"))

    def an_annotation(self, identifier, copyright_text="2026 D-Ogi"):
        return {"paths": ["data.json"], "copyright": copyright_text, "identifier": identifier}

    def test_a_correct_annotation_passes(self):
        self.assertEqual(self.report(self.an_annotation(POLYFORM)), [])

    def test_a_choice_of_two_licences_fails(self):
        """The one fault of dxil-spirv: an annotation that leaves the licence to the reader."""
        out = self.report(self.an_annotation(f"{LGPL} OR {POLYFORM}"), VKD3D)
        self.assertEqual(len(out), 1)
        self.assertIn("and not", out[0])
        self.assertIn(LGPL, out[0])

    def test_an_annotation_that_does_not_name_the_licensor_fails(self):
        out = self.report(self.an_annotation(POLYFORM, "2026 somebody"))
        self.assertEqual(len(out), 1)
        self.assertIn("SPDX-FileCopyrightText", out[0])

    def test_a_changed_file_of_another_project_needs_the_dates(self):
        record = a_record("mixed", "changed")
        out = self.report(self.an_annotation(LGPL, "2026 D-Ogi"), VKD3D, record)
        self.assertEqual(len(out), 1)
        self.assertIn("2026-10-01 to 2026-12-20", out[0])

    def test_such_a_file_passes_with_the_dates_in_the_annotation(self):
        record = a_record("mixed", "changed")
        note = self.an_annotation(LGPL, lt.change_line(VKD3D, record, "data.json"))
        self.assertEqual(self.report(note, VKD3D, record), [])

    def test_one_date_in_the_text_does_not_answer_for_two_equal_dates(self):
        """A change of one day gives the record two equal dates.

        Each date was read as a part of the text of its own, so one date in the annotation answered
        for both, and a wrong end date passed. The line of the record holds the two dates in order,
        so the whole line is what the annotation must carry.
        """
        record = a_record("mixed", "changed")
        record["first_change"] = "2026-10-01"
        record["last_change"] = "2026-10-01"
        said = lt.change_line(VKD3D, dict(record, last_change="2020-01-01"), "data.json")
        out = self.report(self.an_annotation(LGPL, said), VKD3D, record)
        self.assertEqual(len(out), 1)
        self.assertIn("2026-10-01 to 2026-10-01", out[0])

    def test_an_annotation_of_a_file_of_another_author_alone_fails(self):
        out = self.report(self.an_annotation(POLYFORM), MAIN, a_record("foreign"))
        self.assertEqual(len(out), 1)
        self.assertIn("no content of ours", out[0])

    def test_a_path_with_no_annotation_at_all_fails(self):
        out = self.report(None)
        self.assertEqual(len(out), 1)
        self.assertIn("no annotation", out[0])

    def test_a_file_without_text_in_an_area_with_other_terms_needs_them(self):
        """A picture has no class: the scan finds the work of other projects in text alone.

        The licence of the area comes from the path, so the annotation is read against it. Without
        this the licence of the repository, or any other licence, would pass for such a file.
        """
        path = "tools/efi/stage/picture.png"
        note = {"paths": [path], "copyright": "2026 D-Ogi", "identifier": POLYFORM}
        out = lt.annotation_report(path, note, MAIN, DATA, None)
        self.assertEqual(len(out), 1)
        self.assertIn("LicenseRef-Nagi-EFI-TPM", out[0])
        self.assertIn("the licence of this area", out[0])

    def test_such_a_file_passes_with_the_terms_of_its_area(self):
        path = "tools/efi/stage/picture.png"
        area = lt.identifier_of(MAIN, DATA, path)
        note = {"paths": [path], "copyright": "2026 D-Ogi", "identifier": area}
        self.assertEqual(lt.annotation_report(path, note, MAIN, DATA, None), [])

    def test_a_file_without_text_still_names_the_licensor(self):
        note = {"paths": ["docs/media/a.png"], "copyright": "2026 somebody",
                "identifier": POLYFORM}
        out = lt.annotation_report("docs/media/a.png", note, MAIN, DATA, None)
        self.assertEqual(len(out), 1)
        self.assertIn("SPDX-FileCopyrightText", out[0])

    def test_the_last_table_that_matches_a_path_states_its_licence(self):
        """REUSE 3.3: the last table wins, so the general entries of REUSE.toml stand first."""
        general = {"paths": ["**.svg"], "copyright": "2026 D-Ogi", "identifier": POLYFORM}
        one = {"paths": ["docs/media/nagi-*"], "copyright": "2026 D-Ogi",
               "identifier": "LicenseRef-Nagi-Marks"}
        found = lt.annotation_of([general, one], "docs/media/nagi-mark.svg")
        self.assertIsNotNone(found)
        self.assertEqual(found["identifier"], "LicenseRef-Nagi-Marks")
        self.assertIsNone(lt.annotation_of([general, one], "docs/other/picture.png"))

    def test_the_real_file_of_this_repository_reads_the_same_way_as_a_reuse_tool(self):
        """Each entry of REUSE.toml stands after every entry that its paths also match."""
        notes = lt.reuse_annotations(REPO)
        for later, note in enumerate(notes):
            for path in note["paths"]:
                if "*" in path:
                    continue
                for earlier, other in enumerate(notes):
                    if earlier > later and lt.matches_any(path, other["paths"]):
                        self.fail(f"{path}: the entry of line order {later + 1} states its licence, "
                                  f"but the entry {earlier + 1} matches it as well and stands "
                                  f"after it, so a REUSE tool reads another licence")

    def credit_report(self, text, record):
        return report_of(text.encode(), "mixed", "block_c", MAIN, record)

    def test_a_mixed_file_without_the_credit_of_the_other_author_fails(self):
        record = a_record("mixed", "tracked")
        record["licence"] = "MIT"
        out = self.credit_report(
            f"/* {OWN} */\n/* SPDX-License-Identifier: MIT AND {POLYFORM} */\nint a;\n", record)
        self.assertEqual(len(out), 1)
        self.assertIn("does not name the author", out[0])

    def test_such_a_file_passes_when_a_comment_names_the_source(self):
        record = a_record("mixed", "tracked")
        record["licence"] = "MIT"
        out = self.credit_report(
            "/* The queue functions are copied from amdgpu_ring.c (MIT). */\n"
            f"/* {OWN} */\n/* SPDX-License-Identifier: MIT AND {POLYFORM} */\nint a;\n", record)
        self.assertEqual(out, [])

    def test_a_change_of_another_person_asks_for_no_credit_of_a_project(self):
        """A person who sends a change to a fork of ours is not another project."""
        record = a_record("mixed", "tracked")
        record["foreign_authors"] = ["somebody"]
        out = self.credit_report(
            f"/* {OWN} */\n/* SPDX-License-Identifier: MIT AND {POLYFORM} */\nint a;\n", record)
        self.assertEqual(out, [])

    def kept_record(self):
        """Test data: a file of ours that keeps the terms that it was published under."""
        record = a_record("ours")
        record["licence"] = "MIT"
        return record

    def test_a_file_that_keeps_its_old_terms_passes_with_those_terms(self):
        self.assertEqual(self.report(self.an_annotation("MIT"), MAIN, self.kept_record()), [])

    def test_such_a_file_fails_with_the_licence_of_the_project(self):
        out = self.report(self.an_annotation(POLYFORM), MAIN, self.kept_record())
        self.assertEqual(len(out), 1)
        self.assertIn("keeps 'MIT'", out[0])

    def test_such_a_file_still_needs_the_licensor(self):
        out = self.report(self.an_annotation("MIT", "2026 somebody"), MAIN, self.kept_record())
        self.assertEqual(len(out), 1)
        self.assertIn("SPDX-FileCopyrightText", out[0])


class TheGeneratorsAndTheFilesTheyWrite(unittest.TestCase):
    """A generated file states a licence, and its generator writes those words.

    A correction of the file alone does not hold: the next run of the generator writes the old
    words again. The check reads the two lines at the start of each generated file and asks the
    generator for them.
    """

    GENERATORS = {
        "tools/build/gen-ddi-ladder.py": "driver/umd/d3d12/ddi-ladder.h",
        "driver/umd/d3d12/engine-ddi/format-list.py":
            "driver/umd/d3d12/engine-ddi/format-list.h",
        "tools/efi/stage/gen_nagi_art.py": "tools/efi/stage/src/stage_ui_art.generated.h",
    }

    def test_each_generator_writes_the_lines_of_its_file(self):
        for generator, generated in self.GENERATORS.items():
            with self.subTest(generator=generator):
                source = (MAIN_ROOT / generator).read_text(encoding="utf-8", errors="replace")
                head = (MAIN_ROOT / generated).read_text(
                    encoding="utf-8", errors="replace").splitlines()[:2]
                for line in head:
                    words = line.strip().strip("/*").strip()
                    self.assertTrue(words in source,
                                    f"{generator} does not write {words!r} into {generated}")


class TheEffectiveLicenceOfAPath(unittest.TestCase):
    """Which licence the rules give one path of the main repository.

    The logo and the pictures of the mascot stand outside the licence of the code, as decision D020
    point C.4 says, and a datum of the project stands under it.
    """

    def identifier(self, path):
        return lt.identifier_of(MAIN, DATA, path)

    def test_the_mark_is_not_under_the_licence_of_the_code(self):
        self.assertEqual(self.identifier("docs/media/nagi-mark.svg"), "LicenseRef-Nagi-Marks")

    def test_a_picture_of_the_mascot_is_not_either(self):
        self.assertEqual(
            self.identifier("tools/win/amdgpu_wddm_control/art/nagi/sheet-happy.png"),
            "LicenseRef-Nagi-Marks")

    def test_a_datum_of_the_project_is_under_the_licence_of_the_code(self):
        self.assertEqual(self.identifier("docs/status/status.json"), POLYFORM)

    def test_a_file_of_the_loader_carries_the_additional_terms(self):
        self.assertEqual(self.identifier("tools/efi/stage/src/stage_bar.c"),
                         f"{POLYFORM} AND LicenseRef-Nagi-EFI-TPM")


class Gate(unittest.TestCase):
    """The gate controls of quick.ps1, on a small repository that the test makes."""

    def repository(self, temp, records=None):
        root = Path(temp)
        lt.git_init(root)
        (root / "a.c").write_text(
            f"/* {OWN} */\n/* SPDX-License-Identifier: {POLYFORM} */\nint a;\n",
            encoding="utf-8"
        )
        (root / "data.json").write_text("{}\n", encoding="utf-8")
        # The classification stays outside the tree of this test repository.
        (root / ".git" / "info").mkdir(parents=True, exist_ok=True)
        (root / ".git" / "info" / "exclude").write_text("origin.json\n", encoding="utf-8")
        (root / "REUSE.toml").write_text(
            'version = 1\n\n[[annotations]]\npath = ["data.json"]\n'
            'SPDX-FileCopyrightText = "2026 D-Ogi"\n'
            f'SPDX-License-Identifier = "{POLYFORM}"\n',
            encoding="utf-8",
        )
        (root / "NOTICE").write_text(lt.notice_text(DATA, "main", str(root)),
                                     encoding="utf-8", newline="\n")
        # Every licence text that the repository carries, by the data file and not by a name here.
        for name, key in MAIN.get("licence_files", {}).items():
            target = root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(lt.licence_text(DATA, MAIN_ROOT, key), encoding="utf-8",
                              newline="\n")
        # The licence file of the repository: the text of the licence, and under it a note of ours
        # that names every other text of terms that the repository carries.
        pointers = "".join(f"See {name}.\n" for name in MAIN.get("licence_files", {}))
        (root / "LICENSE.md").write_text(
            lt.licence_text(DATA, MAIN_ROOT, "polyform") + "\n---\n\nA note of ours.\n" + pointers,
            encoding="utf-8", newline="\n"
        )
        # A document that the tool writes whole states the licence in its own text. A document that
        # is one part of a longer file keeps its class, so that file needs a record like any other.
        documents = {}
        for entry in MAIN.get("document", []):
            target = root / entry["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            body = lt.document_text(DATA, entry["text"], MAIN, entry["path"])
            if entry["mode"] != "whole":
                here = lt.style_of(entry["path"], DATA) or style("block_c")
                said = lt.identifier_of(MAIN, DATA, entry["path"])
                body = (lt.comment(here, OWN) + "\n"
                        + lt.comment(here, lt.TAG + " " + said) + "\n" + body)
                documents[entry["path"]] = a_record("ours")
            target.write_text(body, encoding="utf-8", newline="\n")
        # Each program that compares a licence text with its hash: the gate keeps that line in step
        # with the text, so the repository of this test carries the line and a record for the file.
        pins = {}
        for pin in MAIN.get("hash_pin", []):
            target = root / pin["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            style = lt.style_of(pin["path"], DATA)
            mark = style["prefix"]
            tail = style["suffix"]
            line = pin["line"].replace("{hash}", lt.text_hash(root / pin["of"]))
            # A pinned program can lie in an area with other terms, as the installer of the loader
            # does, so its header carries the identifier of its own area.
            said = lt.identifier_of(MAIN, DATA, pin["path"])
            target.write_text(f"{mark}{OWN}{tail}\n{mark}{lt.TAG} {said}{tail}\n{line}\n",
                              encoding="utf-8", newline="\n")
            pins[pin["path"]] = a_record("ours")
        self.records(root, {**documents, **pins, **(records or {})})
        subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                       stdout=subprocess.DEVNULL)
        return root

    def records(self, root, extra):
        files = {"a.c": a_record("ours"), "data.json": a_record("ours")}
        files.update(extra)
        (root / "origin.json").write_text(
            json.dumps({"files": files}), encoding="utf-8", newline="\n"
        )

    def check(self, root):
        return lt.main([
            "check", "--repo", "main", "--tree", str(root), "--main-root", str(MAIN_ROOT),
            "--origin", str(root / "origin.json"),
        ])

    def test_a_clean_repository_passes(self):
        with tempfile.TemporaryDirectory() as temp:
            self.assertEqual(self.check(self.repository(temp)), 0)

    def test_a_licence_file_without_a_pointer_to_the_other_terms_fails(self):
        """The note about the additional terms of the loader and of the TPM module must stay."""
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            text = (root / "LICENSE.md").read_text(encoding="utf-8")
            (root / "LICENSE.md").write_text(
                text.replace("See LICENSE-EFI-TPM.md.\n", ""), encoding="utf-8", newline="\n")
            self.assertEqual(self.check(root), 1)

    def test_a_contribution_document_without_the_grant_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            target = root / "CONTRIBUTING.md"
            target.write_text("# Contributing\n\nSend a pull request.\n", encoding="utf-8",
                              newline="\n")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)

    def test_an_older_version_of_our_part_is_named_and_not_written_twice(self):
        """Two sections of the same name leave the reader to guess which one holds."""
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            entry = next(entry for entry in MAIN.get("document", [])
                         if entry["mode"] == "part")
            target = root / entry["path"]
            want = lt.document_text(DATA, entry["text"], MAIN, entry["path"])
            older = lt.part_marker(want) + "\n\nThe words of an earlier version.\n"
            target.write_text(older, encoding="utf-8", newline="\n")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)
            lt.main(["apply", "--repo", "main", "--tree", str(root),
                     "--main-root", str(MAIN_ROOT), "--origin", str(root / "origin.json")])
            # The tool adds no second copy of our part. The file is a file of ours and takes the
            # header of its class, which is the one change that `apply` makes here.
            now = target.read_text(encoding="utf-8")
            self.assertTrue(now.endswith(older), now)
            self.assertEqual(now.count(lt.part_marker(want)), 1)

    def test_a_document_of_ours_with_the_line_endings_of_windows_passes(self):
        """A checkout on Windows holds CRLF, and the same text is the same text."""
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            parts = [entry for entry in MAIN.get("document", []) if entry["mode"] == "part"]
            self.assertTrue(parts, "the data file names no document that is written in part")
            for entry in parts:
                target = root / entry["path"]
                target.write_bytes(target.read_text(encoding="utf-8").replace("\n", "\r\n")
                                   .encode("utf-8"))
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 0)

    def test_a_new_file_of_ours_without_a_tag_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp, {"b.c": a_record("ours")})
            (root / "b.c").write_text("int b;\n", encoding="utf-8")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)

    def test_a_file_without_a_record_stops_the_tool(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            (root / "b.c").write_text(
                f"/* SPDX-License-Identifier: MIT */\nint b;\n", encoding="utf-8"
            )
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = self.check(root)
            self.assertEqual(code, 2)
            self.assertIn("no record in the classification", said.getvalue())

    def test_a_file_without_a_comment_form_and_without_a_sidecar_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp, {"other.json": a_record("ours")})
            (root / "other.json").write_text("{}\n", encoding="utf-8")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = self.check(root)
            self.assertEqual(code, 1)
            self.assertIn("other.json.license", said.getvalue())

    def test_a_sidecar_without_its_file_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            (root / "gone.json.license").write_text(
                f"SPDX-License-Identifier: {POLYFORM}\n", encoding="utf-8"
            )
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)

    def test_an_annotation_that_leaves_the_licence_to_the_reader_fails(self):
        """The whole gate, not the reader alone: only the expression of the annotation changes."""
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            text = (root / "REUSE.toml").read_text(encoding="utf-8")
            (root / "REUSE.toml").write_text(
                text.replace(f'"{POLYFORM}"', f'"{POLYFORM} OR MIT"'), encoding="utf-8"
            )
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = self.check(root)
            self.assertEqual(code, 1)
            self.assertIn("data.json", said.getvalue())

    def test_an_annotation_without_the_licensor_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            text = (root / "REUSE.toml").read_text(encoding="utf-8")
            (root / "REUSE.toml").write_text(
                text.replace('"2026 D-Ogi"', '"2026 the authors"'), encoding="utf-8"
            )
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)

    def test_an_entry_of_reuse_toml_without_a_file_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            with (root / "REUSE.toml").open("a", encoding="utf-8") as handle:
                handle.write('\n[[annotations]]\npath = ["golden/*.bin"]\n'
                             f'SPDX-License-Identifier = "{POLYFORM}"\n')
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 1)

    def test_a_notice_that_is_not_the_text_of_the_data_file_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp)
            (root / "NOTICE").write_text("Something else.\n", encoding="utf-8", newline="\n")
            self.assertEqual(self.check(root), 1)

    def test_every_control_of_the_gate_fails_for_its_own_fault(self):
        with tempfile.TemporaryDirectory() as temp:
            for name in lt.CONTROLS:
                with self.subTest(control=name):
                    said = io.StringIO()
                    with contextlib.redirect_stdout(said):
                        code = lt.control(name, Path(temp), DATA, MAIN_ROOT)
                    self.assertEqual(code, 1, said.getvalue())
                    self.assertIn(lt.CONTROLS[name], said.getvalue())

    def test_apply_then_check_passes_and_apply_again_writes_nothing(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp, {"b.c": a_record("ours"),
                                          "other.json": a_record("ours")})
            (root / "b.c").write_text("int b;\n", encoding="utf-8")
            (root / "other.json").write_text("{}\n", encoding="utf-8")
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            argv = ["apply", "--repo", "main", "--tree", str(root),
                    "--main-root", str(MAIN_ROOT), "--origin", str(root / "origin.json")]
            self.assertEqual(lt.main(argv), 0)
            before = (root / "b.c").read_bytes()
            self.assertTrue((root / "other.json.license").is_file())
            self.assertEqual(lt.main(argv), 0)
            self.assertEqual((root / "b.c").read_bytes(), before)
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            self.assertEqual(self.check(root), 0)

    def test_a_declared_file_keeps_its_bytes_even_with_a_comment_form(self):
        with tempfile.TemporaryDirectory() as temp:
            root = self.repository(temp, {"golden.h": a_record("ours")})
            golden = root / "golden.h"
            golden.write_text("static const int data[] = { 1, 2 };\n", encoding="utf-8")
            with (root / "REUSE.toml").open("a", encoding="utf-8") as handle:
                handle.write('\n[[annotations]]\npath = ["golden.h"]\n'
                             'SPDX-FileCopyrightText = "2026 D-Ogi"\n'
                             f'SPDX-License-Identifier = "{POLYFORM}"\n')
            subprocess.run(("git", "-C", str(root), "add", "-A"), check=True,
                           stdout=subprocess.DEVNULL)
            before = golden.read_bytes()
            self.assertEqual(lt.main([
                "apply", "--repo", "main", "--tree", str(root), "--main-root", str(MAIN_ROOT),
                "--origin", str(root / "origin.json"),
            ]), 0)
            self.assertEqual(golden.read_bytes(), before)
            self.assertEqual(self.check(root), 0)

    def test_the_class_of_a_file_comes_from_the_origin_file(self):
        origin = {"files": {"a.c": {"class": "foreign", "reason": "a test"}}}
        self.assertEqual(lt.record_of(origin, "a.c")["class"], "foreign")
        with self.assertRaises(lt.Problem):
            lt.record_of(origin, "b.c")


if __name__ == "__main__":
    unittest.main()
