# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit tests of the classification scan, for the dates that a merge of ours gives a path.

Point 2b of the GNU LGPL 2.1 asks when a file was changed, and the change line of a fork carries
that date. A merge that takes one side of a path whole changed nothing in that path, so its day is
not the day of the work on it.
"""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import licence_origin as lo  # noqa: E402

OURS = {"D-Ogi"}


def run(root: Path, *args: str, day: str = "", author: str = "Upstream Dev") -> str:
    env = dict(os.environ)
    if day:
        stamp = f"{day}T12:00:00+00:00"
        env["GIT_AUTHOR_DATE"] = stamp
        env["GIT_COMMITTER_DATE"] = stamp
    env["GIT_AUTHOR_NAME"] = env["GIT_COMMITTER_NAME"] = author
    env["GIT_AUTHOR_EMAIL"] = env["GIT_COMMITTER_EMAIL"] = "test@example.com"
    env["GIT_CONFIG_GLOBAL"] = str(root / "no-such-config")
    out = subprocess.run(("git", "-C", str(root)) + args, capture_output=True, text=True, env=env)
    if out.returncode != 0 and args[0] not in ("merge",):
        raise AssertionError(f"git {' '.join(args)}: {out.stderr}")
    return out.stdout


def write(root: Path, name: str, text: str) -> None:
    (root / name).write_text(text, encoding="utf-8", newline="\n")


class MergeDates(unittest.TestCase):
    """A fork with one merge of an upstream version into our own branch."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        root = Path(self.temp.name)
        self.root = root
        run(root, "init", "-q")
        run(root, "symbolic-ref", "HEAD", "refs/heads/main")
        run(root, "config", "commit.gpgsign", "false")
        for name in ("ours.txt", "theirs.txt", "both.txt"):
            write(root, name, "the first version\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "the upstream base", day="2026-01-01")
        self.base = run(root, "rev-parse", "HEAD").strip()

        # Our own work: one path of ours and one that the upstream side also changes.
        write(root, "ours.txt", "our version\n")
        write(root, "both.txt", "our version\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "work of ours", day="2026-02-01", author="D-Ogi")

        # The upstream side, with no work of ours in it.
        run(root, "checkout", "-q", "-b", "upstream", self.base)
        write(root, "theirs.txt", "the newer version\n")
        write(root, "both.txt", "the newer version\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "work of the upstream project", day="2026-03-01")

        # The merge of ours: it takes each side whole where it can and resolves both.txt by hand.
        run(root, "checkout", "-q", "main")
        run(root, "merge", "--no-commit", "--no-ff", "upstream")
        write(root, "both.txt", "our version, over the newer one\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "merge the upstream project", day="2026-04-01",
            author="D-Ogi")
        self.head = run(root, "rev-parse", "HEAD").strip()

    def tearDown(self):
        self.temp.cleanup()

    def test_a_path_that_the_merge_took_whole_is_not_work_of_the_merge_day(self):
        credits = lo.merge_credits(str(self.root), self.base, self.head, OURS)
        self.assertNotIn("ours.txt", credits,
                         "the merge took our own version of this path whole")
        self.assertNotIn("theirs.txt", credits,
                         "the merge took the upstream version of this path whole")

    def test_a_path_that_the_merge_resolved_by_hand_is_work_of_that_day(self):
        credits = lo.merge_credits(str(self.root), self.base, self.head, OURS)
        self.assertEqual(credits.get("both.txt"), ["2026-04-01"])

    def test_the_last_date_of_a_path_is_the_day_of_the_commit_that_wrote_it(self):
        dates = lo.content_dates(str(self.root), self.base, self.head, OURS)
        credits = lo.merge_credits(str(self.root), self.base, self.head, OURS)
        for path, days in credits.items():
            first, last = dates.get(path, (min(days), max(days)))
            dates[path] = (min([first] + days), max([last] + days))
        self.assertEqual(dates["ours.txt"], ("2026-02-01", "2026-02-01"))
        self.assertEqual(dates["both.txt"], ("2026-02-01", "2026-04-01"))


class ACommentAboutAnotherProject(unittest.TestCase):
    """What the comment at the head of a file says about the origin of the content in it.

    Two statements together, where a block comes from and under which terms, say that the file
    holds a copy. One statement alone, or a sentence that denies the copy, does not.
    """

    def classify(self, text, path="a.c"):
        return lo.classify_tracked(text, path)[0]

    def test_a_comment_that_says_where_a_block_comes_from_and_its_terms(self):
        text = ("/* Copyright (c) 2026 D-Ogi */\n"
                "/*\n * The ring functions are copied from amdgpu_ring.c of the Linux kernel\n"
                " * at tag v6.18 (MIT, Copyright Advanced Micro Devices, Inc.).\n */\n"
                "int a;\n")
        self.assertEqual(self.classify(text), "mixed")
        self.assertEqual(lo.copied_block(text)[0], "MIT")

    def test_a_sentence_with_no_copy_in_it_leaves_the_file_ours(self):
        text = ("/* Copyright (c) 2026 D-Ogi */\n"
                "/* The structures are not copied from the MIT header of another project. */\n"
                "int a;\n")
        self.assertEqual(self.classify(text), "ours")

    def test_the_words_of_a_generator_say_nothing_about_the_generator(self):
        text = ("# Copyright (c) 2026 D-Ogi\n"
                "out.write('// SPDX-License-Identifier: MIT\\n')\n"
                "out.write('// PROVENANCE: the table of another project (MIT).\\n')\n")
        self.assertEqual(self.classify(text, "gen.py"), "ours")

    def test_a_document_that_names_a_source_stays_ours(self):
        text = "# A note\n\nThe tables are copied from the MIT headers of another project.\n"
        self.assertEqual(self.classify(text, "notes.md"), "ours")


class ContentOfAnotherPerson(unittest.TestCase):
    """A fork where a commit of another person brings the content of a file in.

    The author of a commit says who wrote the content of the file. A file that another person
    brought in, and that no commit of ours changes in substance, is the file of that person: it
    keeps the notice and the licence that it had. A file that we then change holds the work of
    both, and the record says which licence came in and where it came from.
    """

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        root = Path(self.temp.name)
        self.root = root
        run(root, "init", "-q")
        run(root, "symbolic-ref", "HEAD", "refs/heads/main")
        run(root, "config", "commit.gpgsign", "false")
        write(root, "base.c", "/* SPDX-License-Identifier: MIT */\nint base;\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "the upstream base", day="2026-01-01")
        self.base = run(root, "rev-parse", "HEAD").strip()

        # One person who is not us brings two files of their own work into the fork.
        write(root, "port.c", "/* SPDX-License-Identifier: MIT */\nint port;\n")
        write(root, "kept.c", "/* SPDX-License-Identifier: MIT */\nint kept;\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m",
            "the mesh work of another project\n\nPROVENANCE: outside/meshwork, MIT.",
            day="2026-02-01", author="Outside Dev")
        self.port = run(root, "rev-parse", "HEAD").strip()[:12]

        # Our own work: one line of code in one of them, one comment line in the other.
        write(root, "port.c", "/* SPDX-License-Identifier: MIT */\nint port;\nint more_of_ours;\n")
        write(root, "kept.c", "/* Copyright (c) 2026 D-Ogi */\n"
                              "/* SPDX-License-Identifier: MIT */\nint kept;\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "work of ours", day="2026-03-01", author="D-Ogi")
        self.head = run(root, "rev-parse", "HEAD").strip()

    def tearDown(self):
        self.temp.cleanup()

    def records(self):
        return lo.scan(str(self.root), self.base, self.head, ["D-Ogi"], [])["files"]

    def test_a_file_that_no_change_of_ours_touches_in_substance_stays_theirs(self):
        record = self.records()["kept.c"]
        self.assertEqual(record["class"], "foreign")
        self.assertIn("no commit of ours", record["reason"])

    def test_a_file_that_we_changed_holds_the_work_of_both(self):
        record = self.records()["port.c"]
        self.assertEqual(record["class"], "mixed")
        self.assertEqual(record.get("licence"), "MIT")
        self.assertEqual(record.get("source"), "outside/meshwork, MIT")
        self.assertEqual(record.get("licence_from"), f"{self.port} of Outside Dev")

    def test_the_commit_of_the_other_person_stands_in_the_reason(self):
        self.assertIn(self.port, self.records()["port.c"]["reason"])


class HandDecisions(unittest.TestCase):
    """A repository without an upstream, where a person decides about single paths.

    The scan reads the text of each file. It cannot read which terms a file of fixed test data
    keeps, so a hand decision says the class and the licence, and both reach the record.
    """

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        root = Path(self.temp.name)
        self.root = root
        run(root, "init", "-q")
        run(root, "symbolic-ref", "HEAD", "refs/heads/main")
        run(root, "config", "commit.gpgsign", "false")
        write(root, "fixture.h", "// SPDX-License-Identifier: MIT\nstatic const int data[] = {1};\n")
        run(root, "add", "-A")
        run(root, "commit", "-q", "-m", "the test data", day="2026-05-01", author="D-Ogi")

    def tearDown(self):
        self.temp.cleanup()

    def test_a_decision_carries_the_licence_into_the_record(self):
        overrides = {"fixture.h": {"class": "ours", "licence": "MIT", "reason": "test data"}}
        out = lo.scan_tracked(str(self.root), [], overrides)
        record = out["files"]["fixture.h"]
        self.assertEqual(record["class"], "ours")
        self.assertEqual(record.get("licence"), "MIT")
        self.assertIn("reviewed by hand", record["reason"])

    def test_a_decision_that_reaches_no_file_stops_the_scan(self):
        overrides = {"absent.h": {"class": "ours", "reason": "test data"}}
        with self.assertRaises(SystemExit):
            lo.scan_tracked(str(self.root), [], overrides)


if __name__ == "__main__":
    unittest.main()
