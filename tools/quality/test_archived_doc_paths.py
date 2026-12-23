# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-test of the archived-doc-paths gate (tools/quality/archived_doc_paths.py).

    python -m unittest discover -s tools/quality      # the 'quality-controls' gate of quick.ps1

The first negative control is the defect this gate exists for: after 47d8f3198 moved the DPM design record to the
archive, a unit test of the control application still read its old path in a C# verbatim string. The others
are the slash form, a C string, a regular expression, a relative link, a path below bc250-win, a variable that
holds the root in front of the path ($repo, $Root, ${REPO}, {root}, %REPO%), the relative links of a document
(../, ./, a name in the same directory and /docs from the root) and a pending release-notes line. The positive
controls are the new path, another name, another tree's path, a record that is back at its old path, a relative
link that resolves outside docs/ or to a living page, a URL, a bare name in prose, a published release note, the
directories that the gate does not read, a file that .gitattributes keeps byte for byte, and the index of the
archive, which is no moved record.
"""
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import archived_doc_paths  # noqa: E402

GIT = shutil.which("git")
RECORDS = ["docs/archive/design/rec.md", "docs/archive/research/audit.md", "docs/archive/design/back.md",
           "docs/archive/README.md"]
LIVING = ["docs/design/back.md"]

# Each file must give exactly the findings listed: (line, old path).
FAILS = {
    "tools/app/UnitTests.cs": ('var doc = File.ReadAllText(Path.Combine(root, @"docs\\design\\rec.md"));\n',
                               [(1, "docs/design/rec.md")]),
    "driver/kmd/smu.c": ("// The DPM table (docs/design/rec.md).\n", [(1, "docs/design/rec.md")]),
    "driver/kmd/strings.c": ('puts("see docs\\\\design\\\\rec.md");\n', [(1, "docs/design/rec.md")]),
    "tools/release/test.ps1": ("Check ($t -match 'docs/design/rec\\.md') 'names the design'\n",
                               [(1, "docs/design/rec.md")]),
    "tools/README.md": ("text\n[the record](../docs/research/audit.md)\n", [(2, "docs/research/audit.md")]),
    "tools/run.ps1": ("$d = 'P:\\BC-250\\bc250-win\\docs\\design\\rec.md'\n", [(1, "docs/design/rec.md")]),
    "tools/two.txt": ("docs/design/rec.md and docs/research/audit.md\n",
                      [(1, "docs/design/rec.md"), (1, "docs/research/audit.md")]),
    # A variable that holds the root of the repository, in front of the path (quick.ps1 passes
    # --document "$repo\docs\design\direct-flip-handshake.md").
    "tools/var.ps1": ('$doc = "$repo\\docs\\design\\rec.md"\n', [(1, "docs/design/rec.md")]),
    "tools/root.ps1": ('Get-Content "$Root/docs/research/audit.md"\n', [(1, "docs/research/audit.md")]),
    "tools/braced.sh": ('cat "${REPO}/docs/design/rec.md"\n', [(1, "docs/design/rec.md")]),
    "tools/fstring.py": ('p = f"{root}/docs/design/rec.md"\n', [(1, "docs/design/rec.md")]),
    "tools/env.cmd": ("type %REPO%\\docs\\design\\rec.md\n", [(1, "docs/design/rec.md")]),
    # A relative link of a document resolves against the directory of that document.
    "docs/testing/plan.md": ("text\n[the record](../design/rec.md)\n", [(2, "docs/design/rec.md")]),
    "docs/design/note.md": ("[the audit](../research/audit.md#scope) and [the record](rec.md)\n",
                            [(1, "docs/research/audit.md"), (1, "docs/design/rec.md")]),
    "docs/research/page.html": ('<a href="./audit.md">audit</a>\n', [(1, "docs/research/audit.md")]),
    "docs/testing/rooted.md": ("[the record](/docs/design/rec.md)\n", [(1, "docs/design/rec.md")]),
    # Lines that wait for the next release are not published yet.
    "docs/testing/release-notes/pending/next.md": ("- see docs/design/rec.md\n", [(1, "docs/design/rec.md")]),
}
# These must give no finding.
PASSES = {
    "tools/new.c": "// docs/archive/design/rec.md, ../archive/design/rec.md\n",
    "tools/other.c": "// docs/design/dpm-table.md, docs/design/rec.mdx, docs/design/xrec.md\n",
    "tools/ref.c": "// ref/windows-docs/docs/design/rec.md is another tree\n",
    "tools/back.c": "// docs/design/back.md is back at its old path\n",
    "tools/index.c": "// docs/archive/README.md is the index of the archive, and no docs/README.md is there\n",
    "tools/varnew.ps1": '$doc = "$repo\\docs\\archive\\design\\rec.md"; $x = "$repo\\tools\\docs\\design\\rec.md"\n',
    "tools/x/README.md": "[not the docs tree](../design/rec.md), [the same](./rec.md)\n",
    "docs/testing/living.md": ("[back](../design/back.md), [new](../archive/design/rec.md), "
                               "[web](https://example.org/docs/design/rec.md), [root](/docs/design/back.md)\n"),
    "docs/design/prose.md": "rec.md and audit.md are only words here, and ../../../up.md is above the root\n",
    "docs/testing/release-notes/0.7.1.1-tester.1.md": "Known issue: docs/design/rec.md.\n",
    "evidence/run/notes.txt": "docs/design/rec.md\n",
    "experiments/E1/README.md": "docs/design/rec.md\n",
    "third_party/lib/README.md": "docs/design/rec.md\n",
    "docs/archive/design/audit-note.md": "docs/design/rec.md\n",
}


@unittest.skipUnless(GIT, "git is not on PATH")
class ArchivedDocPathsGate(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="archived-doc-paths-"))
        subprocess.run([GIT, "init", "-q", str(self.root)], check=True)

    def tearDown(self):
        # git writes its object files read-only, and Windows does not delete a read-only file.
        def writable(func, path, _exc):
            os.chmod(path, stat.S_IWRITE)
            func(path)
        shutil.rmtree(self.root, onexc=writable)

    def plant(self, files):
        for rel, text in files.items():
            p = self.root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(text.encode("utf-8") if isinstance(text, str) else text)
        subprocess.run([GIT, "-C", str(self.root), "add", "--", *files], check=True)

    def base(self):
        self.plant({p: "# record\n" for p in RECORDS + LIVING})

    def test_each_negative_control_gives_its_findings(self):
        self.base()
        self.plant({rel: text for rel, (text, _) in FAILS.items()})
        found, moved = archived_doc_paths.findings(self.root)
        self.assertEqual(moved, {"docs/design/rec.md": "docs/archive/design/rec.md",
                                 "docs/research/audit.md": "docs/archive/research/audit.md"})
        for rel, (_, want) in FAILS.items():
            with self.subTest(rel=rel):
                got = [(line, old) for path, line, old, _ in found if path == rel]
                self.assertEqual(got, want)
        self.assertEqual(len(found), sum(len(w) for _, w in FAILS.values()))
        self.assertTrue(all(new == "docs/archive/" + old[len("docs/"):] for _, _, old, new in found))

    def test_positive_controls_give_no_finding(self):
        self.base()
        self.plant(PASSES)
        found, _ = archived_doc_paths.findings(self.root)
        for rel in PASSES:
            with self.subTest(rel=rel):
                self.assertEqual([f for f in found if f[0] == rel], [])
        self.assertEqual(found, [])

    def test_files_kept_byte_for_byte_are_not_read(self):
        # A hash pins such a file, as compute/hip/tests/data/PROVENANCE.txt pins the fixtures next to it.
        self.base()
        self.plant({".gitattributes": "tools/data/** -text\ntools/media/** binary\n",
                    "tools/data/golden.txt": "# docs/design/rec.md states the packets\n",
                    "tools/media/PROVENANCE.md": "docs/design/rec.md\n",
                    "tools/data-not-pinned.txt": "docs/design/rec.md\n"})
        found, _ = archived_doc_paths.findings(self.root)
        self.assertEqual([(p, line, old) for p, line, old, _ in found],
                         [("tools/data-not-pinned.txt", 1, "docs/design/rec.md")])

    def test_untracked_and_binary_files_are_not_read(self):
        self.base()
        self.plant({"tools/blob.bin": b"\0\0docs/design/rec.md\n"})
        (self.root / "tools" / "untracked.c").write_text("// docs/design/rec.md\n", encoding="utf-8")
        found, _ = archived_doc_paths.findings(self.root)
        self.assertEqual(found, [])

    def test_exit_codes_and_report(self):
        self.base()
        out = self.root.parent / (self.root.name + "-out")
        try:
            self.assertEqual(archived_doc_paths.main(["--root", str(self.root), "--out", str(out)]), 0)
            self.plant({"driver/kmd/smu.c": FAILS["driver/kmd/smu.c"][0]})
            self.assertEqual(archived_doc_paths.main(["--root", str(self.root), "--out", str(out)]), 1)
            report = (out / "findings.txt").read_text(encoding="utf-8")
            self.assertEqual(report, "driver/kmd/smu.c:1: docs/design/rec.md is docs/archive/design/rec.md\n")
        finally:
            shutil.rmtree(out, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
