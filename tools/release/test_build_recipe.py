# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The composition of a release manifest from the recipe and the pins (release_recipe.py).

Each refusal starts from the real recipe and the real pins with one change, so a rule that stops working shows here
and not in a release."""
import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import build_release_set  # noqa: E402
import release_recipe  # noqa: E402

PINS = sorted((HERE / "pins").glob("*.json"))
OTHER = "0123456789abcdef0123456789abcdef01234567"
REASON = "This row waits for the next signed kit of the package."


class ComposeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.recipe = release_recipe.load_strict(release_recipe.RECIPE)
        cls.newest = release_recipe.load_strict(PINS[-1])

    def setUp(self):
        self.pins = copy.deepcopy(self.newest)
        self.pins["recipe_sha256"] = release_recipe.digest(self.recipe)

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

    # The result ----------------------------------------------------------------------------------------------

    def test_the_manifest_is_the_recipe_with_the_commits_of_the_pins(self):
        manifest, errors = release_recipe.compose(self.recipe, self.pins)
        self.assertEqual(errors, [])
        self.assertEqual(build_release_set.check_manifest(manifest), [])
        self.assertEqual([r["id"] for r in manifest["rows"]], [r["id"] for r in self.recipe["rows"]])
        self.assertEqual(manifest["containment"], self.recipe["containment"])
        held = {rid: e for e in self.pins["held"] for rid in e["rows"]}
        for row in manifest["rows"]:
            entry = held.get(row["id"], {"commit": self.pins["commits"][row["repo"]]})
            self.assertEqual((row["commit"], row.get("recipe_commit")), (entry["commit"], entry.get("recipe_commit")))
            for spec in (row.get("inputs") or {}).values():
                if "repo" in spec:
                    self.assertEqual(spec["commit"], self.pins["commits"][spec["repo"]])

    def test_the_arguments_stay_as_they_were(self):
        before = copy.deepcopy((self.recipe, self.pins))
        release_recipe.compose(self.recipe, self.pins)
        self.assertEqual((self.recipe, self.pins), before)

    def test_a_moved_input_changes_that_input_only(self):
        plain, _ = release_recipe.compose(self.recipe, self.pins)
        row = next(r for r in self.recipe["rows"] if any("repo" in s for s in (r.get("inputs") or {}).values()))
        name = next(n for n, s in row["inputs"].items() if "repo" in s)
        self.pins["inputs"] = [{"rows": [row["id"]], "input": name, "commit": OTHER, "reason": REASON}]
        moved, errors = release_recipe.compose(self.recipe, self.pins)
        self.assertEqual(errors, [])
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

    # The files -----------------------------------------------------------------------------------------------

    def test_a_key_written_twice(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("BC250_TEST_TMP")) as tmp:
            path = Path(tmp) / "pins.json"
            path.write_text('{"commits": {"dxvk": "a", "dxvk": "b"}}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "'dxvk' is written twice"):
                release_recipe.load_strict(path)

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


if __name__ == "__main__":
    unittest.main()
