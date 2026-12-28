# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The composition of a release manifest from the recipe and the pins (release_recipe.py).

Each refusal starts from the real recipe and example pins with one change, so a rule that stops working shows here and
not in a release. The example pins are made from the recipe, so no test depends on a release."""
import copy
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import build_release_set  # noqa: E402
import release_recipe  # noqa: E402

OTHER = "0123456789abcdef0123456789abcdef01234567"
REASON = "This row waits for the next signed kit of the package."
RELEASE_NAME = re.compile(r"tester\W?\d|\b\d+v\d+\b|\brc\d", re.I)


def example_pins(recipe):
    """Pins of no release: a commit of its own for each repository that the recipe takes, and one held row."""
    def commit(name):
        return hashlib.sha1(name.encode("utf-8")).hexdigest()
    rows = recipe["rows"]
    taken = {r["repo"] for r in rows} | {s["repo"] for r in rows for s in (r.get("inputs") or {}).values() if "repo" in s}
    held = next(r["id"] for r in rows if sum(x["repo"] == r["repo"] for x in rows) > 1)
    return {"schema": 1, "release": "example", "version": "1.2.3.4-example", "note": "Pins of no release.",
            "recipe_sha256": release_recipe.digest(recipe), "recipe_commit": commit("the recipe"),
            "commits": {name: commit(name) for name in sorted(taken)},
            "upstream": {name: commit(f"upstream of {name}") for name, r in recipe["repositories"].items() if "upstream" in r},
            "held": [{"rows": [held], "commit": commit("held"), "recipe_commit": commit("held recipe"), "reason": REASON}]}


def release_copies(files):
    """What makes a recipe of one release again: a second document with build rows, a script that is named after a
    release, and a release that the recipe names. files: name -> text."""
    found = []
    for name, text in files.items():
        if name.endswith(".json"):
            rows = json.loads(text)
            rows = rows.get("rows") if isinstance(rows, dict) else None
            if name == release_recipe.RECIPE.name:
                found += [f"{name} names the release {word}" for word in sorted(set(RELEASE_NAME.findall(text)))]
            elif isinstance(rows, list) and any(isinstance(r, dict) and {"recipe", "args"} <= set(r) for r in rows):
                found.append(f"{name} is a second recipe")
        elif RELEASE_NAME.search(name):
            found.append(f"{name} is a script of one release")
    return found


def recipe_of(pins_file):
    """The recipe at the commit that wrote the pins, or the present one while the pins are not committed."""
    def git(*args):
        return subprocess.run(["git", "-C", str(HERE), *args], capture_output=True, text=True,
                              encoding="utf-8").stdout.strip()
    if git("rev-parse", "--is-shallow-repository") != "false":
        raise unittest.SkipTest("this copy has no history, so nothing says which recipe the pins were written with")
    if git("status", "--porcelain", "--", str(pins_file)):
        return release_recipe.load_strict(release_recipe.RECIPE)
    return json.loads(git("show", git("log", "-1", "--format=%H", "--", str(pins_file)) + ":./" + release_recipe.RECIPE.name))


class ComposeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.recipe = release_recipe.load_strict(release_recipe.RECIPE)

    def setUp(self):
        self.pins = example_pins(self.recipe)

    def refuse(self, word, recipe=None, pins=None):
        manifest, errors = release_recipe.compose(recipe or self.recipe, pins or self.pins)
        self.assertIsNone(manifest)
        self.assertTrue(any(word in e for e in errors), f"no error says {word!r}: {errors}")

    def changed(self, change):
        recipe = copy.deepcopy(self.recipe)
        change(recipe)
        self.pins["recipe_sha256"] = release_recipe.digest(recipe)
        return recipe

    def rows_of(self, repo):
        held = {rid for entry in self.pins.get("held", []) for rid in entry["rows"]}
        return [r["id"] for r in self.recipe["rows"] if r["repo"] == repo and r["id"] not in held]

    def accept(self, pins):
        """The manifest is the recipe, and each commit in it is the one that the pins give."""
        manifest, errors = release_recipe.compose(self.recipe, pins)
        self.assertEqual(errors, [])
        self.assertEqual(build_release_set.check_manifest(manifest), [])
        self.assertEqual([r["id"] for r in manifest["rows"]], [r["id"] for r in self.recipe["rows"]])
        self.assertEqual(manifest["containment"], self.recipe["containment"])
        held = {rid: e for e in pins.get("held", []) for rid in e["rows"]}
        moved = {(rid, e["input"]): e["commit"] for e in pins.get("inputs", []) for rid in e["rows"]}
        for row in manifest["rows"]:
            entry = held.get(row["id"]) or {"commit": pins["commits"][row["repo"]]}
            self.assertEqual((row["commit"], row.get("recipe_commit")), (entry["commit"], entry.get("recipe_commit")))
            for name, spec in (row.get("inputs") or {}).items():
                if "repo" in spec:
                    self.assertEqual(spec["commit"], moved.get((row["id"], name)) or pins["commits"][spec["repo"]])
        return manifest

    # The result ----------------------------------------------------------------------------------------------

    def test_the_manifest_is_the_recipe_with_the_commits_of_the_pins(self):
        self.accept(self.pins)

    def test_the_pins_of_each_release(self):
        """The files as they are. A release keeps its pins while the recipe goes on, so a file belongs to the recipe of
        the commit that wrote it, and only the pins of the present recipe give a manifest here."""
        files = sorted((HERE / "pins").glob("*.json"))
        self.assertNotEqual(files, [])
        for path in files:
            with self.subTest(path.name):
                pins, recipe = release_recipe.load_strict(path), recipe_of(path)
                self.assertEqual(path.name, f"{pins['version']}.json")
                self.assertEqual(pins["recipe_sha256"], release_recipe.digest(recipe))
                if recipe == self.recipe:
                    self.accept(pins)

    def test_the_arguments_stay_as_they_were(self):
        before = copy.deepcopy((self.recipe, self.pins))
        release_recipe.compose(self.recipe, self.pins)
        self.assertEqual((self.recipe, self.pins), before)

    def test_a_moved_input_changes_that_input_only(self):
        plain, _ = release_recipe.compose(self.recipe, self.pins)
        row = next(r for r in self.recipe["rows"] if any("repo" in s for s in (r.get("inputs") or {}).values()))
        name = next(n for n, s in row["inputs"].items() if "repo" in s)
        self.pins["inputs"] = [{"rows": [row["id"]], "input": name, "commit": OTHER, "reason": REASON}]
        moved = self.accept(self.pins)
        next(r for r in plain["rows"] if r["id"] == row["id"])["inputs"][name]["commit"] = OTHER
        self.assertEqual(moved, plain)

    def test_the_digest_reads_the_content_and_not_the_layout(self):
        turned = json.loads(json.dumps(dict(reversed(list(self.recipe.items()))), indent=7))
        self.assertEqual(release_recipe.digest(turned), release_recipe.digest(self.recipe))
        turned["rows"].reverse()
        self.assertNotEqual(release_recipe.digest(turned), release_recipe.digest(self.recipe))

    # What the pins cannot do ---------------------------------------------------------------------------------

    def test_pins_of_another_recipe(self):
        recipe = copy.deepcopy(self.recipe)
        recipe["containment"][0]["commit"] = OTHER
        self.refuse("they belong to the recipe", recipe=recipe)

    def test_pins_have_no_field_for_the_recipe(self):
        for name, value in (("containment", []), ("rows", []), ("args", []), ("repositories", {})):
            with self.subTest(name):
                self.refuse(f"unknown field '{name}'", pins={**self.pins, name: value})
        self.pins["held"][0]["args"] = ["-Flavour", "lab"]
        self.refuse("unknown field 'args'")

    def test_a_commit_is_a_full_hash(self):
        self.pins["commits"]["dxvk"] = OTHER[:12]
        self.refuse("does not match")

    def test_a_value_ends_where_its_pattern_ends(self):
        for place in (("release",), ("version",), ("recipe_sha256",), ("recipe_commit",), ("commits", "dxvk"),
                      ("upstream", "dxvk"), ("held", 0, "commit"), ("held", 0, "recipe_commit"), ("held", 0, "rows", 0)):
            with self.subTest(place):
                pins = copy.deepcopy(self.pins)
                *way, last = place
                inner = pins
                for step in way:
                    inner = inner[step]
                inner[last] += "\n"
                self.refuse("does not match", pins=pins)

    def test_the_schema_number_is_a_number(self):
        self.refuse("pins.schema: must be 1", pins={**self.pins, "schema": True})

    def test_every_repository_that_a_row_takes_has_a_commit(self):
        del self.pins["commits"]["dxvk"]
        self.refuse("no commit for repository 'dxvk'")

    def test_a_repository_that_only_an_input_takes_has_a_commit(self):
        rows = {r["repo"] for r in self.recipe["rows"]}
        repo = next(s["repo"] for r in self.recipe["rows"] for s in (r.get("inputs") or {}).values()
                    if "repo" in s and s["repo"] not in rows)
        del self.pins["commits"][repo]
        self.refuse(f"no commit for repository '{repo}'")

    def test_a_commit_that_nothing_takes(self):
        self.pins["commits"]["dxbc-spirv"] = OTHER
        self.refuse("no row and no input takes the commit of dxbc-spirv")

    def test_an_unknown_repository(self):
        self.pins["commits"]["dvxk"] = OTHER
        self.refuse("no repository 'dvxk'")

    def test_the_upstream_commit_of_every_fork(self):
        self.pins["upstream"]["amdgpu-wddm"] = OTHER
        self.refuse("'amdgpu-wddm' is not a fork")
        del self.pins["upstream"]["amdgpu-wddm"], self.pins["upstream"]["dxvk"]
        self.refuse("dxvk has no commit")

    def test_a_held_row_is_in_the_recipe_and_named_once(self):
        first = self.pins["held"][0]["rows"][0]
        entry = {"commit": OTHER, "reason": REASON}
        for rows, word in ((["no-such-row"], "no row 'no-such-row'"), ([first], f"row {first} is named twice")):
            with self.subTest(word):
                pins = copy.deepcopy(self.pins)
                pins["held"].append({"rows": rows, **entry})
                self.refuse(word, pins=pins)
        free = self.rows_of("dxvk")[0]
        self.pins["held"].append({"rows": [free, free], **entry})
        self.refuse(f"row {free} is named twice")

    def test_a_held_row_is_no_pattern(self):
        self.pins["held"].append({"rows": ["dxvk-*"], "commit": OTHER, "reason": REASON})
        self.refuse("does not match")

    def test_an_exception_has_a_reason(self):
        moved = {"rows": ["d3d12-x64-rel"], "input": "engine", "commit": OTHER}
        for reason in ("", " " * 60, "later"):
            with self.subTest(reason):
                pins = copy.deepcopy(self.pins)
                pins["held"][0]["reason"] = reason
                self.refuse("reason", pins=pins)
                self.refuse("reason", pins={**self.pins, "inputs": [{**moved, "reason": reason}]})

    def test_a_moved_input_exists_and_comes_from_a_repository(self):
        entry = {"input": "engine", "commit": OTHER, "reason": REASON}
        inline = next((r["id"], n) for r in self.recipe["rows"] for n, s in (r.get("inputs") or {}).items()
                      if "repo" not in s)
        for rows, name in ((["kmd-rel"], "engine"), (["no-such-row"], "engine"), ([inline[0]], inline[1])):
            with self.subTest((rows, name)):
                self.pins["inputs"] = [{**entry, "rows": rows, "input": name}]
                self.refuse("from a repository")
        self.pins["inputs"] = [{**entry, "rows": ["d3d12-x64-rel"]}, {**entry, "rows": ["d3d12-x64-rel"]}]
        self.refuse("input engine of row d3d12-x64-rel is named twice")

    # What the recipe cannot have -----------------------------------------------------------------------------

    def test_a_recipe_with_a_choice_of_a_release(self):
        def upstream(r):
            r["repositories"]["dxvk"]["upstream"]["commit"] = OTHER

        def an_input(r):
            row = next(x for x in r["rows"] if x["id"] == "d3d12-x64-rel")
            row["inputs"]["engine"]["commit"] = OTHER
        cases = [(lambda r, n=n: r.update({n: "x"}), f"'{n}' belongs") for n in release_recipe.RELEASE_FIELDS]
        cases += [(lambda r, n=n: r["rows"][0].update({n: OTHER}), f"'{n}' of row") for n in release_recipe.ROW_FIELDS]
        cases += [(upstream, "upstream commit of dxvk"), (an_input, "commit of input engine")]
        for change, word in cases:
            with self.subTest(word):
                self.refuse(word, recipe=self.changed(change))

    def test_a_recipe_that_breaks_the_manifest_rules(self):
        def twice(r):
            r["rows"][1]["id"] = r["rows"][0]["id"]
        self.refuse("used twice", recipe=self.changed(twice))

    # One recipe for every release ----------------------------------------------------------------------------

    def test_no_release_has_a_recipe_of_its_own(self):
        files = {p.relative_to(HERE).as_posix(): p.read_text(encoding="utf-8-sig") for p in HERE.rglob("*")
                 if p.suffix in (".json", ".py", ".ps1", ".psm1") and "__pycache__" not in p.parts}
        self.assertIn(release_recipe.RECIPE.name, files)
        self.assertEqual(release_copies(files), [])
        manifest, _ = release_recipe.compose(self.recipe, self.pins)
        named = copy.deepcopy(self.recipe)
        named["rows"][0]["role"] = "The line of tester.33 with one repair."
        for name, text, word in (("release-next.json", json.dumps(manifest), "is a second recipe"),
                                 ("make-39v11.py", "", "is a script of one release"),
                                 ("build-tester.40.ps1", "", "is a script of one release"),
                                 (release_recipe.RECIPE.name, json.dumps(named), "names the release tester.3")):
            with self.subTest(name):
                self.assertEqual(release_copies({**files, name: text}), [f"{name} {word}"])

    # The files -----------------------------------------------------------------------------------------------

    def test_a_key_written_twice(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("BC250_TEST_TMP")) as tmp:
            path = Path(tmp) / "pins.json"
            path.write_text('{"commits": {"dxvk": "a", "dxvk": "b"}}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "'dxvk' is written twice"):
                release_recipe.load_strict(path)

    def test_a_number_without_an_end(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("BC250_TEST_TMP")) as tmp:
            path = Path(tmp) / "recipe.json"
            for text in ("NaN", "Infinity", "-Infinity", "1e999", "-1e999"):
                path.write_text(f'{{"disk_peak_gb": {text}}}', encoding="utf-8")
                with self.subTest(text), self.assertRaisesRegex(ValueError, f"{text} is not a finite number"):
                    release_recipe.load_strict(path)
            path.write_text('{"disk_peak_gb": 1.5, "rows": 2}', encoding="utf-8")
            self.assertEqual(release_recipe.load_strict(path), {"disk_peak_gb": 1.5, "rows": 2})

    def test_the_program(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("BC250_TEST_TMP")) as tmp:
            pins, out, receipt = (Path(tmp) / n for n in ("pins.json", "manifest.json", "receipt.json"))

            def run():
                if self.pins:
                    build_release_set.write_json(pins, self.pins)
                return subprocess.run([sys.executable, str(HERE / "release_recipe.py"), "compose", "--pins", str(pins),
                                       "--write", str(out), "--receipt", str(receipt)], capture_output=True, text=True)
            chosen, self.pins = self.pins, None
            result = run()
            self.assertEqual((result.returncode, result.stderr), (1, ""))
            self.assertIn("FAIL ", result.stdout)
            self.assertIn("pins.json", result.stdout)
            self.pins = chosen
            good, wrong = self.pins["commits"]["dxvk"], OTHER[:12]
            self.pins["commits"]["dxvk"] = wrong
            result = run()
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("FAIL pins.commits.dxvk", result.stdout)
            self.assertFalse(out.exists() or receipt.exists())
            self.pins["commits"]["dxvk"] = good
            self.assertEqual(run().returncode, 0)
            self.assertEqual(build_release_set.load_json(out), release_recipe.compose(self.recipe, self.pins)[0])
            written = build_release_set.load_json(receipt)
            self.assertEqual(written["manifest_sha256"], build_release_set.sha256_file(out))
            self.assertEqual(written["pins_sha256"], release_recipe.digest(self.pins))
            self.assertEqual(written["recipe_sha256"], release_recipe.digest(self.recipe))
            # The files of the good run are still there. A caller that saw success now would build from them.
            for text in ("null", "", "[]"):
                pins.write_text(text, encoding="utf-8")
                self.pins = None
                with self.subTest(text):
                    result = run()
                    self.assertEqual((result.returncode, result.stderr), (1, ""), result.stdout)
                    self.assertIn("FAIL ", result.stdout)


if __name__ == "__main__":
    unittest.main()
