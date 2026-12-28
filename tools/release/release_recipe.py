#!/usr/bin/env python3
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The manifest of a release, composed from the one recipe and the pins of that release.

release-recipe.json says how every component is built, tested and packed, and which fixes a build must contain. It names no
release and no commit that a release chooses. pins/<version>.json says only what a release chooses: its name, one
commit for each repository, and each row or input that stays at another commit, with the reason. The pins carry the
digest of the recipe that they belong to, so a later recipe cannot change what an old release contained.

  release_recipe.py compose --pins <pins.json> --write <manifest.json> [--recipe <recipe.json>] [--receipt <file>]
      Writes the manifest that build_release_set.py plans from. A fault in the recipe or in the pins writes nothing.
      The receipt holds the digest of the recipe and of the pins and the SHA-256 of the manifest.
  release_recipe.py digest [--recipe <recipe.json>]
      The digest that new pins must carry.
"""
import argparse
import copy
import hashlib
import json
import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import build_release_set  # noqa: E402

RECIPE = HERE / "release-recipe.json"
PINS_SCHEMA = HERE / "release-pins.schema.json"
# A release chooses these fields, so the recipe never has them.
RELEASE_FIELDS = ("release", "version", "note", "recipe_commit")
ROW_FIELDS = ("commit", "recipe_commit")


def digest(document):
    """The content of a JSON document, whatever its line endings, indent and key order are."""
    text = json.dumps(document, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def load_strict(path):
    """json.loads keeps the last of two equal keys in silence, and it takes NaN and numbers without an end. Two commits for
    one repository and a number that no limit can compare are faults here."""
    def pairs(items):
        table = dict(items)
        if len(table) != len(items):
            names = [name for name, _ in items]
            raise ValueError(f"{path}: the key {next(n for n in names if names.count(n) > 1)!r} is written twice")
        return table

    def finite(text):
        if not math.isfinite(float(text)):
            raise ValueError(f"{path}: {text} is not a finite number")
        return float(text)
    return json.loads(Path(path).read_text(encoding="utf-8-sig"), object_pairs_hook=pairs, parse_float=finite,
                      parse_constant=finite)


def recipe_faults(recipe):
    faults = [f"recipe: '{name}' belongs to the pins" for name in RELEASE_FIELDS if name in recipe]
    for name, repo in recipe["repositories"].items():
        if "commit" in (repo.get("upstream") or {}):
            faults.append(f"recipe: the upstream commit of {name} belongs to the pins")
    for row in recipe["rows"]:
        faults += [f"recipe: '{name}' of row {row['id']} belongs to the pins" for name in ROW_FIELDS if name in row]
        faults += [f"recipe: the commit of input {name} of row {row['id']} belongs to the pins"
                   for name, spec in (row.get("inputs") or {}).items() if "commit" in spec]
    return faults


def exceptions(pins, rows, errors):
    """The rows and the inputs that do not follow the commit of their repository, each named one time."""
    held, moved = {}, {}
    for entry in pins.get("held", []):
        for rid in entry["rows"]:
            if rid not in rows:
                errors.append(f"pins held: the recipe has no row {rid!r}")
            elif rid in held:
                errors.append(f"pins held: row {rid} is named twice")
            held[rid] = entry
    for entry in pins.get("inputs", []):
        for rid in entry["rows"]:
            key = (rid, entry["input"])
            if "repo" not in (rows.get(rid, {}).get("inputs") or {}).get(entry["input"], {}):
                errors.append(f"pins inputs: row {rid!r} has no input {entry['input']!r} from a repository")
            elif key in moved:
                errors.append(f"pins inputs: input {entry['input']} of row {rid} is named twice")
            moved[key] = entry["commit"]
    return held, moved


def compose(recipe, pins):
    """(manifest, errors). The manifest is None when anything is wrong."""
    schema = build_release_set.load_json(PINS_SCHEMA)
    errors = build_release_set.validate(pins, schema, schema, "pins") or recipe_faults(recipe)
    if errors:
        return None, errors
    if pins["recipe_sha256"] != digest(recipe):
        return None, [f"pins: they belong to the recipe {pins['recipe_sha256'][:16]}, and this recipe is "
                      f"{digest(recipe)[:16]}. Build an old release from the checkout of its own time."]
    manifest = copy.deepcopy(recipe)
    manifest.update({name: pins[name] for name in RELEASE_FIELDS if name in pins})
    table, commits, used = manifest["repositories"], pins["commits"], set()
    forks = {name for name, repo in table.items() if "upstream" in repo}
    errors += [f"pins commits: the recipe has no repository {name!r}" for name in commits if name not in table]
    errors += [f"pins upstream: {name!r} is not a fork of the recipe" for name in pins["upstream"] if name not in forks]
    errors += [f"pins upstream: {name} has no commit" for name in sorted(forks - set(pins["upstream"]))]
    held, moved = exceptions(pins, {row["id"]: row for row in manifest["rows"]}, errors)
    if errors:
        return None, errors

    def default(repo, where):
        used.add(repo)
        if repo not in commits:
            errors.append(f"{where}: the pins have no commit for repository {repo!r}")
        return commits.get(repo)

    for name in forks:
        table[name]["upstream"]["commit"] = pins["upstream"][name]
    for row in manifest["rows"]:
        hold = held.get(row["id"], {})
        row["commit"] = hold.get("commit") or default(row["repo"], f"row {row['id']}")
        if "recipe_commit" in hold:
            row["recipe_commit"] = hold["recipe_commit"]
        for name, spec in (row.get("inputs") or {}).items():
            if "repo" in spec:
                spec["commit"] = (moved.get((row["id"], name)) or
                                  default(spec["repo"], f"row {row['id']} input {name}"))
    errors += [f"pins commits: no row and no input takes the commit of {name}" for name in commits if name not in used]
    errors = errors or build_release_set.check_manifest(manifest)
    return (None, errors) if errors else (manifest, [])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    c = sub.add_parser("compose")
    c.add_argument("--pins", required=True)
    c.add_argument("--write", required=True)
    c.add_argument("--receipt")
    d = sub.add_parser("digest")
    for p in (c, d):
        p.add_argument("--recipe", default=str(RECIPE))
    args = parser.parse_args()
    try:
        recipe = load_strict(args.recipe)
        if args.command == "digest":
            print(digest(recipe))
            return 0
        pins = load_strict(args.pins)
    except (OSError, ValueError) as e:
        print(f"FAIL {e}")
        return 1
    manifest, errors = compose(recipe, pins)
    for e in errors:
        print(f"FAIL {e}")
    if errors:
        return 1
    build_release_set.write_json(args.write, manifest)
    if args.receipt:
        build_release_set.write_json(args.receipt, {"tool": "release_recipe", "version": pins["version"],
                                                    "recipe_sha256": digest(recipe), "pins_sha256": digest(pins),
                                                    "manifest_sha256": build_release_set.sha256_file(args.write)})
    print(f"composed {pins['version']}: {len(manifest['rows'])} rows -> {args.write}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
