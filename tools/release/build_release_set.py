#!/usr/bin/env python3
"""The plan, the gates and the release-sources.json rows of a release set build.

tools/release/build-release-set.ps1 is the tool a person runs. It calls this script for everything that is data and runs
the builds itself. The release manifest has one row per component build; release-manifest.schema.json is its contract
and release-tester.32.json an example.

  build_release_set.py plan    --manifest <release.json> --root <BC250_ROOT> --repo <recipe repository> --out <dir>
                         --work <dir> [--sources <release-sources.json>] [--only <id or pattern>,...] [--version <v>]
                         [--max-parallel <n>] [--jobs <n>] [--logical <n>] --write <plan.json>
      The manifest against the schema and its own rules; the builds in dependency order with their directories,
      jobs, disk peaks and payload inputs. With --only, the rows that are not rebuilt and that a selected row needs
      come from the artifacts of an earlier run in --out, each checked against its recorded SHA-256.
  build_release_set.py gates   --plan <plan.json> --recipe-params <json> [--allow-unpushed] --write <gates.json>
      commits: every commit is in a checkout. published: a remote-tracking branch of the repository's URL holds it
      (--allow-unpushed makes this a warning, for a local dry run). attribution: no commit message, author or
      committer from the base to the commit names an AI agent or model (ATTRIBUTION), and no message quotes the
      repository owner or attributes a rule to the owner with a date (OWNER_RX; in a commit that the fork already
      holds, a warning only). A repository with an 'upstream' commit leaves the history that commit reaches out of
      the scan, when a remote of the upstream URL holds it, and the report counts what it left out. compiler: each
      row names its compiler on the recipe's command line, and the compiler policy allows it (compiler_findings).
  build_release_set.py collect --job <job.json>
      Inside one build: copies each output and the PDB its image names into the artifact directory, with the
      build's recipe.json and the files of 'keep', and writes collect.json (SHA-256, size, PDB identity).
  build_release_set.py rows    --plan <plan.json> --write <rows.json> [--compare <release-sources.json>]
                         [--merge <release-sources.json> --merged <release-sources.json>]
      The release-sources.json rows of every output that a build of this run or an earlier one made; --compare
      holds them against registered rows (acceptance: the same bytes where the row claims a deterministic
      build), --merge writes a copy of a release-sources.json with these rows in place of the old ones.
"""
import argparse
import copy
import fnmatch
import hashlib
import heapq
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import provenance  # noqa: E402
import containment  # noqa: E402
import build_context  # noqa: E402
sys.path.insert(0, str(HERE.parent / "state"))
import check_history  # noqa: E402

SCHEMA = HERE / "release-manifest.schema.json"
PLACEHOLDER = re.compile(r"\{([a-z_]+)(?::([^}]+))?\}")
# The placeholders of a recipe's arguments. {jobs}, {version} and {flavour} become their values in the written rows,
# because provenance.py accepts no placeholder for them; the others stay, so that rebuild-check.ps1 can expand them.
ARG_PLACEHOLDERS = {"src", "out", "tmp", "root", "jobs", "version", "flavour", "input", "payload", "tool"}
LITERAL_PLACEHOLDERS = ("jobs", "version", "flavour")
# A test may also name its own output directory and the recipe tree.
TEST_PLACEHOLDERS = ARG_PLACEHOLDERS | {"testout", "recipe"}
# The compilers each kind of build may name (the compiler policy): clang-cl is the default of user-mode code, msvc and
# llvm-mingw in user mode need a reason in the row, and the kernel driver is evaluated on its own (WDK, msvc).
KIND_COMPILERS = {"user": ("clang-cl", "msvc", "llvm-mingw"), "kernel": ("msvc",), "managed": ("csc",), "data": ("none",)}
# Words that say an AI agent or model wrote or co-wrote a commit. No AI agent appears as author or co-author in the
# public repositories. Qwen and Llama are left out on purpose: they are the models this project
# runs on the GPU, so their names are the subject of a measurement, not an author. The file name CLAUDE.md is the
# repository's own tracked working rules: a commit that names that file names a document, not an author (the push
# gate of the workspace reads it the same way).
ATTRIBUTION = [
    ("Co-Authored-By", r"co-authored-by"),
    ("Claude", r"\bclaude\b(?!\.md\b)"), ("Anthropic", r"\banthropic\b"), ("Opus", r"\bopus\b"), ("Sonnet", r"\bsonnet\b"),
    ("Haiku", r"\bhaiku\b"), ("Fable", r"\bfable\b"), ("Codex", r"\bcodex\b"), ("OpenAI", r"\bopen\s?ai\b"),
    # Disk partition table terms ("GPT partition", "GPT disk", "GPT node", "GPT and MBR", "GPT/MBR", ...) are GUID Partition Table, not an LLM.
    ("GPT", r"\b(?:chat)?gpt(?:-?[0-9][\w.]*)?\b(?!(?:\s+(?:partition|disk|header|table|guid|layout|protective|mbr|node|volume|entry|and\s+mbr)|/mbr)\b)"), ("Gemini", r"\bgemini\b"), ("Grok", r"\bgrok\b"),
    ("Copilot", r"\bcopilot\b"), ("DeepSeek", r"\bdeepseek\b"),
]
ATTRIBUTION_RX = [(word, re.compile(rx, re.I)) for word, rx in ATTRIBUTION]
# These model names are also English words or other products (a poem, an operating system, a story). In a message line
# they are a hit only in an attribution context: a trailer line ("<Something>-by:"), a line that names the vendor or
# its product, or a line with an authorship phrase ("written by", "generated with", ...). Mesa's util code names the
# Haiku operating system beside Windows and macOS, and that is not an author. The author and committer fields are an
# attribution context by themselves, so these words are always a hit there. The gate checks these documented
# patterns; it is no general detector of authorship in prose.
CONTEXT_WORDS = {"Opus", "Sonnet", "Haiku", "Fable"}
CONTEXT_RX = re.compile(r"^\s*[a-z][a-z-]*-by\s*:|\bclaude\b(?!\.md\b)|\banthropic\b"
                        r"|\b(?:written|generated|authored|recorded|assisted|created)\s+(?:by|with)\b", re.I)
# A commit message states a requirement as the project's own, never as a quote of the repository owner or an
# attribution with a date. The push gate of the workspace refuses such a message with this same pattern, so a
# release set that names such a commit could not be pushed. Technical owners (SMU owner, file owner, owner lock)
# do not match.
OWNER_RX = re.compile(
    r'\(owner\b(?:,?\s*\d{4}-\d\d-\d\d|\s*:\s*["“„])|\bowner,?\s+\d{4}-\d\d-\d\d|'
    r'\bowner\'s\s+(rule|instruction|decision|request|requirement|direction|answer|consent|wish|order|'
    r'words|message|question|observation|feedback|brand|image|fork|release gate)\b|'
    r'\bthe owner\s+(said|asks|asked|wrote|decided|decides|approved|approves|wants|wanted|requested|chose|'
    r'insisted|agreed|consented|gave|reported|reports|saw|confirmed|confirms|allowed|accepts|accepted)\b|'
    r'\bowner\s+(said|asked|wrote|decided|approved|requested|reports|reported|confirms|confirmed|decision|rule|gate)\b',
    re.I)
REPORT = "release-report.json"


def load_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))


def write_json(path, data):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")


def sha256_file(path):
    return provenance.sha256_file(path)


# ---------------------------------------------------------------------------------------------------------------
# The schema. A small validator for the keywords release-manifest.schema.json uses, so the schema file is the one
# copy of the rules; a keyword it does not know is an error, not a silent pass.

KNOWN = {"$schema", "$id", "$defs", "$ref", "title", "description", "type", "required", "additionalProperties",
         "properties", "const", "enum", "pattern", "minLength", "minItems", "minProperties", "items", "minimum",
         "exclusiveMinimum", "oneOf"}
TYPES = {"object": dict, "array": list, "string": str, "boolean": bool}


def type_ok(value, name):
    if name == "integer":
        return isinstance(value, int) and not isinstance(value, bool)
    if name == "number":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    return isinstance(value, TYPES[name])


def validate(value, schema, root, where="$"):
    unknown = set(schema) - KNOWN
    if unknown:
        return [f"schema at {where}: unknown keyword(s) {sorted(unknown)}"]
    if "$ref" in schema:
        target = root
        for part in schema["$ref"][2:].split("/"):
            target = target[part]
        merged = dict(target)
        merged.update({k: v for k, v in schema.items() if k != "$ref"})
        if "$ref" in target:
            merged["$ref"] = target["$ref"]
        else:
            merged.pop("$ref", None)
        return validate(value, merged, root, where)
    if "oneOf" in schema:
        fits = [s for s in schema["oneOf"] if not validate(value, s, root, where)]
        if len(fits) != 1:
            return [f"{where}: fits {len(fits)} of the {len(schema['oneOf'])} forms it may take (exactly one)"]
        return []
    errors = []
    if "const" in schema and value != schema["const"]:
        errors.append(f"{where}: must be {schema['const']!r}")
    if "enum" in schema and value not in schema["enum"]:
        errors.append(f"{where}: {value!r} is not one of {schema['enum']}")
    if "type" in schema and not type_ok(value, schema["type"]):
        return errors + [f"{where}: must be of type {schema['type']}"]
    if isinstance(value, str):
        if len(value) < schema.get("minLength", 0):
            errors.append(f"{where}: shorter than {schema['minLength']} characters")
        if "pattern" in schema and not re.search(schema["pattern"], value):
            errors.append(f"{where}: {value[:60]!r} does not match {schema['pattern']}")
    if type_ok(value, "number"):
        if "minimum" in schema and value < schema["minimum"]:
            errors.append(f"{where}: below {schema['minimum']}")
        if "exclusiveMinimum" in schema and value <= schema["exclusiveMinimum"]:
            errors.append(f"{where}: must be above {schema['exclusiveMinimum']}")
    if isinstance(value, list):
        if len(value) < schema.get("minItems", 0):
            errors.append(f"{where}: needs at least {schema['minItems']} item(s)")
        if "items" in schema:
            for i, item in enumerate(value):
                errors += validate(item, schema["items"], root, f"{where}[{i}]")
    if isinstance(value, dict):
        for key in schema.get("required", []):
            if key not in value:
                errors.append(f"{where}: needs '{key}'")
        if len(value) < schema.get("minProperties", 0):
            errors.append(f"{where}: needs at least {schema['minProperties']} entr(ies)")
        props = schema.get("properties", {})
        extra = schema.get("additionalProperties", True)
        for key, item in value.items():
            if key in props:
                errors += validate(item, props[key], root, f"{where}.{key}")
            elif extra is False:
                errors.append(f"{where}: unknown field '{key}'")
            elif isinstance(extra, dict):
                errors += validate(item, extra, root, f"{where}.{key}")
    return errors


def _ci_get(mapping, key):
    """Case-insensitive dictionary lookup (PowerShell switches and config/variant names are case-insensitive)."""
    if not isinstance(mapping, dict) or key is None:
        return None
    if key in mapping:
        return mapping[key]
    low = str(key).lower()
    for k, v in mapping.items():
        if str(k).lower() == low:
            return v
    return None


def _apply_meson_arguments(options, name, words):
    """Append words to -D<name>=..., matching Add-MesonArguments in tools/build/common.ps1."""
    prefix = f"-D{name}="
    for i, existing in enumerate(options):
        if existing.startswith(prefix):
            options[i] = f"{existing} {words}"
            return
    options.append(f"{prefix}{words}")


def _apply_meson_option_change(options, block):
    """Apply one compiler or variant option block, matching Add-MesonOptionChange in tools/build/common.ps1."""
    if not isinstance(block, dict):
        return
    for opt in block.get("options") or []:
        if "=" in opt:
            prefix = opt.split("=", 1)[0] + "="
            replaced = False
            for i, existing in enumerate(options):
                if existing.startswith(prefix):
                    options[i] = opt
                    replaced = True
                    break
            if not replaced:
                options.append(opt)
        else:
            options.append(opt)
    for opt in block.get("default_options") or []:
        if "=" in opt:
            prefix = opt.split("=", 1)[0] + "="
            if not any(existing.startswith(prefix) for existing in options):
                options.append(opt)
        elif opt not in options:
            options.append(opt)
    for key, names in (("c_args", ("c_args", "cpp_args")), ("link_args", ("c_link_args", "cpp_link_args"))):
        words = " ".join(str(x) for x in (block.get(key) or []) if str(x).strip())
        if words:
            for name in names:
                _apply_meson_arguments(options, name, words)


CONFIG_RECIPES = {
    "tools/build/build-mesa.ps1": "tools/build/mesa-configs.json",
    "tools/build/build-dxvk.ps1": "tools/build/dxvk-configs.json",
    "tools/build/build-vkd3d.ps1": "tools/build/vkd3d-configs.json",
}
LEGACY_TESTER_RX = re.compile(r"^tester\.(\d+)(?:v(\d+))?$", re.I)
MESA_REPO_NAMES = frozenset({"mesa-amdgpu-wddm", "mesa-wddm"})
MESA_REPO_TAILS = frozenset({"mesa-amdgpu-wddm", "mesa-wddm", "mesa"})


def is_legacy_release(doc):
    """Historical manifests up to tester.39v10 predate the One Mesa and duplicate-row unity rules."""
    m = LEGACY_TESTER_RX.match(str((doc or {}).get("release") or ""))
    if not m:
        return False
    major = int(m.group(1))
    rev = int(m.group(2)) if m.group(2) is not None else 0
    return major < 39 or (major == 39 and rev <= 10)


def _normalize_repo_url(url):
    text = str(url or "").strip().replace("\\", "/").lower().rstrip("/")
    if text.endswith(".git"):
        text = text[:-4]
    return text


def _is_mesa_repo(name, repositories=None):
    """True when repository `name` is the Mesa repository (by name or normalized repository URL)."""
    if not name:
        return False
    low = str(name).strip().lower()
    if low in MESA_REPO_NAMES:
        return True
    spec = _ci_get(repositories, name)
    if isinstance(spec, dict) and spec.get("url"):
        url = _normalize_repo_url(spec["url"])
        tail = url.rsplit("/", 1)[-1]
        if tail in MESA_REPO_TAILS:
            return True
    return False


def _canonical_repo_key(name, repositories=None):
    """Canonical repository identity for duplicate-row detection across repository aliases."""
    if _is_mesa_repo(name, repositories):
        return "mesa-amdgpu-wddm"
    spec = _ci_get(repositories, name)
    if isinstance(spec, dict) and spec.get("url"):
        norm = _normalize_repo_url(spec["url"])
        if norm:
            return norm
    return str(name or "").strip().lower()


def resolve_row_options(row, repo=None):
    """Canonical build-option identity of a row, expanding -Config/-Variant through tools/build/*-configs.json."""
    recipe = str(row.get("recipe") or "").replace("\\", "/").lower()
    args = list(row.get("args") or [])
    config_name = None
    variants = []
    has_lab = False
    arg_arch = None
    arg_flavour = None
    arg_compiler = None
    extra = []
    i = 0
    while i < len(args):
        tok = str(args[i])
        low = tok.lower()
        if low == "-config" and i + 1 < len(args):
            config_name = str(args[i + 1])
            i += 2
        elif low == "-variant" and i + 1 < len(args):
            variants.extend(v.strip() for v in str(args[i + 1]).split(",") if v.strip())
            i += 2
        elif low == "-jobs" and i + 1 < len(args):
            i += 2
        elif low == "-lab":
            has_lab = True
            i += 1
        elif low == "-arch" and i + 1 < len(args):
            arg_arch = str(args[i + 1]).strip().lower()
            i += 2
        elif low == "-flavour" and i + 1 < len(args):
            arg_flavour = str(args[i + 1]).strip().lower()
            i += 2
        elif low == "-compiler" and i + 1 < len(args):
            arg_compiler = str(args[i + 1]).strip().lower()
            i += 2
        elif low.startswith("-") and i + 1 < len(args) and not str(args[i + 1]).startswith("-"):
            extra.append((low, str(args[i + 1])))
            i += 2
        else:
            extra.append((low, None))
            i += 1
    arch = arg_arch or str(row.get("arch") or "x64").strip().lower()
    base_flavour = arg_flavour or str(row.get("flavour") or "release").strip().lower()
    flavour = "lab" if (has_lab or base_flavour == "lab") else base_flavour
    compiler = arg_compiler or str(row.get("compiler") or "").strip().lower()
    repo_root = Path(repo) if repo is not None else HERE.parents[1]
    cfg_rel = CONFIG_RECIPES.get(recipe)
    if cfg_rel and config_name is not None:
        cfg_path = repo_root / cfg_rel
        if cfg_path.is_file():
            doc = load_json(cfg_path)
            entry = _ci_get(doc.get("configs"), config_name)
            if isinstance(entry, dict):
                options = list(entry.get("options") or [])
                if flavour == "lab":
                    options.append("-Damdgpu-wddm-lab-flavour=true")
                    options.extend(entry.get("lab_options") or [])
                else:
                    options.extend(entry.get("release_options") or [])
                comp_opts = _ci_get(entry.get("compiler_options"), compiler)
                if comp_opts:
                    options.extend(comp_opts)
                _apply_meson_option_change(options, _ci_get(doc.get("compilers"), compiler))
                wanted_variants = {v.lower() for v in variants}
                matched_variants = set()
                for vname, vblock in (doc.get("variants") or {}).items():
                    if vname.lower() not in wanted_variants:
                        continue
                    matched_variants.add(vname.lower())
                    if isinstance(vblock, dict):
                        _apply_meson_option_change(options, vblock)
                        _apply_meson_option_change(options, _ci_get(vblock, compiler))
                unknown_variants = sorted(wanted_variants - matched_variants)
                kv, positional = {}, []
                for opt in options:
                    if opt.startswith("-D") and "=" in opt:
                        k, v = opt[2:].split("=", 1)
                        if k in ("c_args", "cpp_args", "c_link_args", "cpp_link_args"):
                            v = " ".join(sorted(v.split()))
                        kv[k] = v
                    else:
                        positional.append(opt)
                return json.dumps({
                    "arch": arch,
                    "flavour": flavour,
                    "compiler": compiler,
                    "meson": sorted(kv.items()),
                    "positional": sorted(positional),
                    "unknown_variants": unknown_variants,
                    "extra": sorted(extra),
                }, sort_keys=True)
    fallback = list(extra)
    if config_name is not None:
        fallback.append(("-config", config_name.lower()))
    if variants:
        fallback.append(("-variant", ",".join(sorted({v.lower() for v in variants}))))
    return json.dumps({
        "arch": arch,
        "flavour": flavour,
        "compiler": compiler,
        "raw_args": sorted(fallback),
    }, sort_keys=True)


def unity_findings(rows, repositories=None, repo=None):
    """Enforce no duplicate build rows and one mesa-amdgpu-wddm commit across the full manifest row list."""
    errors = []
    seen = {}
    mesa_commits = {}
    for row in rows:
        rid = row["id"]
        recipe = str(row.get("recipe") or "").replace("\\", "/").lower()
        inputs_key = json.dumps(row.get("inputs") or {}, sort_keys=True)
        resolved = resolve_row_options(row, repo=repo)
        arch = str(row.get("arch") or "x64").strip().lower()
        flavour = str(row.get("flavour") or "release").strip().lower()
        compiler = str(row.get("compiler") or "").strip().lower()
        repo_key = _canonical_repo_key(row.get("repo"), repositories)
        key = (repo_key, row["commit"], recipe, arch, flavour, compiler, inputs_key, resolved)
        if key in seen:
            errors.append(
                f"row {rid}: duplicate build row of {seen[key]} (identical repo, commit, recipe, arch, flavour, "
                f"compiler, inputs and resolved options)"
            )
        else:
            seen[key] = rid
        if _is_mesa_repo(row.get("repo"), repositories):
            mesa_commits.setdefault(row["commit"], []).append(f"row {rid}")
        for name, spec in (row.get("inputs") or {}).items():
            if isinstance(spec, dict) and _is_mesa_repo(spec.get("repo"), repositories) and spec.get("commit"):
                mesa_commits.setdefault(spec["commit"], []).append(f"row {rid} input {name}")
    if len(mesa_commits) > 1:
        detail = "; ".join(f"{c[:8]} ({', '.join(wheres)})" for c, wheres in sorted(mesa_commits.items()))
        errors.append(f"mesa-amdgpu-wddm must use one commit per release, found {len(mesa_commits)}: {detail}")
    return errors


def check_manifest(manifest, repo=None):
    """The schema, then the rules that a schema cannot say."""
    schema = load_json(SCHEMA)
    errors = validate(manifest, schema, schema)
    if errors:
        return errors
    table = manifest["repositories"]
    if manifest["recipe_repository"] not in table:
        errors.append(f"recipe_repository {manifest['recipe_repository']!r} is not in 'repositories'")
    for i, entry in enumerate(manifest.get("containment") or []):
        if entry["repo"] not in table:
            errors.append(f"containment[{i}] {entry['defect']}: repository {entry['repo']!r} is not in 'repositories'")
    ids, slots = set(), {}
    for row in manifest["rows"]:
        rid = row["id"]
        where = f"row {rid}"
        if rid in ids:
            errors.append(f"{where}: the id is used twice")
        ids.add(rid)
        if row["repo"] not in table:
            errors.append(f"{where}: repository {row['repo']!r} is not in 'repositories'")
        for name, spec in (row.get("inputs") or {}).items():
            if "repo" in spec and spec["repo"] not in table:
                errors.append(f"{where} input {name}: repository {spec['repo']!r} is not in 'repositories'")
        if row["deterministic"] == ("unverified" in row):
            errors.append(f"{where}: a row that claims a deterministic build has no 'unverified', and a row that "
                          f"does not claim one says in 'unverified' why")
        files = {}
        for out in row["outputs"]:
            is_internal = bool(out.get("internal"))
            if is_internal != out["path"].startswith("internal/"):
                errors.append(f"{where}: output {out['path']} must set 'internal': true if and only if its path "
                              f"starts with 'internal/'")
            key = (out["path"], out.get("flavour", row["flavour"]))
            if key in slots:
                errors.append(f"{where}: {key[0]} ({key[1]}) is also an output of row {slots[key]}")
            slots[key] = rid
            base = out["file"].replace("\\", "/").rsplit("/", 1)[-1].lower()
            if files.get(base, out["file"]) != out["file"]:
                errors.append(f"{where}: {out['file']} and {files[base]} have one file name; the artifact folder "
                              f"holds a build's outputs side by side")
            files.setdefault(base, out["file"])
        for text, allowed, what in ([(a, ARG_PLACEHOLDERS, "argument") for a in row["args"]] +
                                    [(t, TEST_PLACEHOLDERS, "test argument") for t in test_texts(row)]):
            for m in PLACEHOLDER.finditer(text):
                kind, arg = m.group(1), m.group(2)
                if kind not in allowed:
                    errors.append(f"{where}: {what} {text!r} has the unknown placeholder {m.group(0)}")
                elif kind == "input" and arg not in (row.get("inputs") or {}):
                    errors.append(f"{where}: {what} {text!r} names an input the row does not declare")
                elif kind in ("input", "payload", "tool") and not arg:
                    errors.append(f"{where}: {what} {text!r}: {{{kind}}} needs a name")
    if not is_legacy_release(manifest):
        errors += unity_findings(manifest["rows"], repositories=manifest.get("repositories"), repo=repo)
    return errors


def test_texts(row):
    out = []
    for t in row.get("tests") or []:
        out += [t["run"]] + list(t.get("args", [])) + [t.get("cwd", ""), t.get("requires", "")]
        out += list((t.get("env") or {}).values())
    return [x for x in out if x]


# ---------------------------------------------------------------------------------------------------------------
# The plan.

def source_rows(sources_path):
    """(path, flavour) -> release-sources.json row; a row without a flavour (schema 3) answers for both."""
    rows = {}
    if not sources_path:
        return rows
    doc = load_json(sources_path)
    for f in list(doc.get("files") or []) + list(doc.get("build_artifacts") or []):
        tag = f.get("flavour")
        for flavour in ([tag] if tag in ("release", "lab") else ["release", "lab"]):
            rows.setdefault((f["path"], flavour), f)
    return rows


def short_key(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:8]


def previous_builds(out):
    """The builds of an earlier run in this output directory that ended well: id -> report entry."""
    path = Path(out) / REPORT
    if not path.is_file():
        return {}
    try:
        report = load_json(path)
    except ValueError:
        return {}
    return {b["id"]: b for b in report.get("builds", []) if b.get("status") == "ok" and b.get("outputs")}


def previous_report_context(out):
    """The full reuse_context receipt of an earlier run in `out`, or None."""
    if not out:
        return None
    for candidate, nested in ((Path(out) / REPORT, True), (Path(out) / "build-context.json", False)):
        if not candidate.is_file():
            continue
        try:
            doc = load_json(candidate)
            ctx = doc.get("reuse_context") if nested else doc
            if isinstance(ctx, dict) and ctx.get("inputs"):
                return ctx
        except ValueError:
            pass
    return None


# Typical wall-clock cost (seconds) per recipe for Longest-Processing-Time / critical-path scheduling when no earlier
# report provides measured timings. Unknown recipes (including test stubs) score 0 and stay in exact manifest order.
RECIPE_ESTIMATED_SECONDS = {
    "tools/build/build-umd-d3d12.ps1": 480,
    "driver/kmd/build.ps1": 360,
    "compute/hip/build-rocm-payload.ps1": 300,
    "compute/hip/build-runtime.ps1": 290,
    "tools/build/build-mesa.ps1": 260,
    "tools/build/build-umd-dxvk.ps1": 240,
    "tools/build/build-vkd3d.ps1": 220,
    "tools/build/build-dxvk.ps1": 160,
    "tools/build/build-umd-router.ps1": 50,
    "tools/win/amdgpu_wddm_control/build.ps1": 40,
    "tools/efi/stage/build.ps1": 25,
    "driver/state/installer-build.ps1": 20,
    "tools/build/build-umd-adl.ps1": 15,
}


def estimate_row_seconds(row, historical_seconds=None):
    """Estimate duration in seconds for scheduling priority (measured history first, then recipe heuristic)."""
    if historical_seconds and row["id"] in historical_seconds:
        sec = historical_seconds[row["id"]]
        if isinstance(sec, (int, float)) and sec > 0:
            return int(sec)
    recipe = str(row.get("recipe", "")).replace("\\", "/")
    base = RECIPE_ESTIMATED_SECONDS.get(recipe, 0)
    if recipe == "tools/build/build-mesa.ps1" and float(row.get("disk_peak_gb", 2)) >= 4.0:
        return 320
    return base


def schedule_order(selected_ids, by_id, deps, manifest_index, max_parallel=3, historical_seconds=None):
    """Return a dependency-valid critical-path / LPT order over `selected_ids`.

    Multi-slot exclusive rows run first (avoiding mid-run slot drains and warming shared quality cache for subsequent
    KMD rows), followed by heavy critical-path 1-slot rows so lightweight rows backfill tail slots. Ties break by
    manifest order, so equal-weight rows keep their exact manifest sequence.
    """
    selected_set = set(selected_ids)
    sub_deps = {rid: [d for d in deps.get(rid, ()) if d in selected_set] for rid in selected_set}
    children = {rid: [] for rid in selected_set}
    indegree = {}
    for rid, dlist in sub_deps.items():
        indegree[rid] = len(dlist)
        for d in dlist:
            children[d].append(rid)

    est = {rid: estimate_row_seconds(by_id[rid], historical_seconds) for rid in selected_set}
    cp = {}

    def critical_path(rid):
        if rid not in cp:
            cp[rid] = est[rid] + max((critical_path(c) for c in children[rid]), default=0)
        return cp[rid]

    for rid in selected_set:
        critical_path(rid)

    def priority(rid):
        slots = min(by_id[rid].get("slots", 1), max_parallel)
        return (-slots, -cp[rid], -est[rid], manifest_index[rid])

    heap = [(*priority(rid), rid) for rid, deg in indegree.items() if deg == 0]
    heapq.heapify(heap)
    result = []
    while heap:
        _, _, _, _, rid = heapq.heappop(heap)
        result.append(rid)
        for child in children[rid]:
            indegree[child] -= 1
            if indegree[child] == 0:
                heapq.heappush(heap, (*priority(child), child))
    return result, est, cp


def recipe_checkout(root, table, name, repo):
    """The first checkout of repository `name` that exists, or None. A checkout is a path under root, or "{repo}" for
    the repository of the tree that runs this tool (BD-326: the release manifests name amdgpu-wddm so, and a join of
    "{repo}" to root found nothing, so every row whose recipe commit moved was built again)."""
    if name not in table:
        return None
    for path in provenance.Repositories(table, root, repo).checkouts(name):
        if path.exists():
            return path
    return None


def recipe_paths(recipe):
    """The paths of the recipe repository that a recipe change is read from: the recipe's own directory (the whole
    tree for a recipe at its root)."""
    parent = Path(recipe).parent.as_posix()
    return [parent if parent not in ("", ".") else "."]


def recipe_difference(checkout, old, new, recipe):
    """None when the recipe paths are the same at the two commits, else the reason they are not the same."""
    if checkout is None:
        return "no checkout of the recipe repository"
    paths = recipe_paths(recipe)
    done = subprocess.run(["git", "-C", str(checkout), "diff", "--quiet", old, new, "--", *paths],
                          capture_output=True, text=True)
    if done.returncode == 0:
        return None
    if done.returncode == 1:
        return f"{', '.join(paths)} differ between the recipe commits {old[:8]} and {new[:8]}"
    return f"git diff {old[:8]} {new[:8]} failed: {done.stderr.strip()}"


def rebase_entry(entry, src, dst):
    """A copy of a report entry whose artifact paths under `src` name the same files under `dst`."""
    entry = copy.deepcopy(entry)
    src = Path(src)

    def move(path):
        return str(Path(dst) / Path(path).relative_to(src))
    for o in entry.get("outputs") or []:
        o["artifact"] = move(o["artifact"])
        for k in ("pdb", "unsigned"):
            if isinstance(o.get(k), dict) and o[k].get("artifact"):
                o[k]["artifact"] = move(o[k]["artifact"])
    return entry


def entry_artifacts(entry):
    """(path, sha256) of every file that a report entry names."""
    files = []
    for o in entry.get("outputs") or []:
        files.append((o["artifact"], o["sha256"]))
        for k in ("pdb", "unsigned"):
            if isinstance(o.get(k), dict) and o[k].get("artifact"):
                files.append((o[k]["artifact"], o[k]["sha256"]))
    return files


# The recipes that compile their version resources into the image (versioninfo.json "built") are never stamped again:
# a build for another release builds the row.
NO_RESTAMP_RECIPES = ("driver/kmd/build.ps1", "driver/tpm/filter/build.ps1")


def restamp_refusal(row):
    """None when a build of this row for another release version can take this version by a new stamp of its
    version resources (tools/build/versionstamp.py), else the reason it cannot. The stamp is the last step of every
    recipe that writes one, it changes no code, data, debug directory or PDB identity, and a stamp of the same image
    gives the same bytes. A row with an output that is not a PE image (a record that can name a hash or the version)
    or with a signed output is built again."""
    if row["recipe"] in NO_RESTAMP_RECIPES:
        return f"its recipe {row['recipe']} compiles the version into the image"
    for o in row["outputs"]:
        if not o["file"].lower().endswith((".dll", ".exe")):
            return f"its output {o['file']} is not a PE image"
        if o.get("unsigned"):
            return f"its output {o['file']} is signed by the build"
    return None


def restamp_files(entry, repo, version, flavour):
    """Writes the version resource of `version` into each PE file of a kept entry that carries one, under the file
    name that its resource gives, and updates the entry's digests. Returns the errors."""
    spec = importlib.util.spec_from_file_location("versionstamp", Path(repo) / "tools/build/versionstamp.py")
    vs = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(vs)
    inf = Path(repo) / "driver/kmd/bc250kmd.inf"
    company, table = vs.inf_provider(inf), vs.load_table(Path(repo) / "tools/build/versioninfo.json")
    errors, done = [], {}
    for o in entry.get("outputs") or []:
        path = o["artifact"]
        if path not in done:
            try:
                found = [leaf for leaf in vs.read_resources(vs.Image(Path(path).read_bytes()))
                         if leaf[0] == vs.RT_VERSION]
                name = vs.parse_version_resource(found[0][4])[3].get("OriginalFilename") if found else None
            except vs.StampError as exc:
                errors.append(f"{path}: {exc}")
                continue
            if not name:
                done[path] = None                                 # no version resource: the file stays as built
            else:
                before, after = vs.stamp_file(path, version, company, table, file_name=name, flavour=flavour)
                done[path] = {"from_sha256": before, "sha256": after, "size": Path(path).stat().st_size,
                              "image_sha256": provenance.authenticode_digest(path)}
        stamped = done[path]
        if stamped:
            o["restamped_from_sha256"] = stamped["from_sha256"]
            o.update(sha256=stamped["sha256"], size=stamped["size"], image_sha256=stamped["image_sha256"])
            if "authenticode_sha256" in o:
                o["authenticode_sha256"] = stamped["image_sha256"]
    return errors


def import_kept(plan):
    """Copies the artifact folder of each kept build that the plan imports from another -Out (--keep-from) into
    this run's artifact folder, then checks every copied file against the SHA-256 that the earlier report gives it.
    A build of another release version then gets this version's resources (restamp_files). Returns the errors."""
    errors = []
    for k in plan["kept"]:
        imp = k.get("imported_from")
        if not imp:
            continue
        src, dst = Path(imp["artifact"]), Path(k["definition"]["artifact"])
        if dst.exists():
            shutil.rmtree(dst)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(src, dst)
        for path, digest in entry_artifacts(k):
            if not Path(path).is_file() or sha256_file(path) != digest:
                errors.append(f"row {k['id']}: the copy {path} from {src} does not have SHA-256 {digest}")
        restamp = k["definition"].get("restamp")
        if restamp and not errors:
            errors += [f"row {k['id']}: {e}" for e in
                       restamp_files(k, plan["repo"], restamp["to"], k["definition"]["flavour"])]
    return errors


def make_plan(manifest_path, root, repo, out, work, sources_path=None, only=None, version=None, max_parallel=3,
              jobs=0, logical=None, keep_from=None, rebuild=False, reuse_context=None, flavour="all"):
    manifest = load_json(manifest_path)
    errors = check_manifest(manifest, repo=repo)
    if errors:
        return None, errors
    if flavour not in ("all", "release", "lab"):
        return None, [f"--flavour must be one of all, release, lab (got {flavour!r})"]
    root, out, work = Path(root).resolve(), Path(out).resolve(), Path(work).resolve()
    reuse_context = reuse_context if reuse_context is not None else build_context.capture_context(root, repo, manifest=manifest)
    if not reuse_context.get('complete'):
        details='; '.join(f"{p.get('state')}: {p.get('path')}" for p in reuse_context.get('incomplete_inputs',[]))
        return None, ['build input context is incomplete; fix or audit required inputs before planning: '+details]
    context_key = {k: reuse_context.get(k) for k in ('schema', 'fingerprint', 'complete')}
    row_contexts = reuse_context.get('rows') if isinstance(reuse_context.get('rows'), dict) else None
    if not out.is_relative_to(root):
        return None, [f"--out {out} is not under BC250_ROOT {root}: a release-sources.json row names its source "
                      f"relative to that root"]
    logical = logical or os.cpu_count() or 1
    if max_parallel < 1:
        return None, ["--max-parallel must be at least 1"]
    jobs_per_slot = jobs or max(1, logical // max_parallel)
    version = version or manifest["version"]
    rows = manifest["rows"]
    by_id = {r["id"]: r for r in rows}
    manifest_index = {r["id"]: idx for idx, r in enumerate(rows)}
    input_reader = build_context.Fingerprinter()
    workspace_inputs = {}
    for row in rows:
        captured = workspace_inputs[row['id']] = {}
        for name, spec in (row.get('inputs') or {}).items():
            if not spec.get('workspace'):
                continue
            path = (root / spec['workspace']).absolute()
            if not path.resolve().is_relative_to(root):
                errors.append(f"row {row['id']}: workspace input {name} is outside --root")
                continue
            captured[name] = input_reader.capture(path)
            if captured[name]['state'] not in ('file', 'directory'):
                errors.append(f"row {row['id']}: workspace input {name} is {captured[name]['state']}: {path}")
    if errors:
        return None, errors
    producer = {}
    for r in rows:
        for o in r["outputs"]:
            producer[(o["path"], o.get("flavour", r["flavour"]))] = r["id"]
    registered = source_rows(sources_path)
    deps, payload_from = {}, {}
    for r in rows:
        deps[r["id"]], payload_from[r["id"]] = [], {}
        for text in r["args"] + test_texts(r):
            for m in PLACEHOLDER.finditer(text):
                if m.group(1) != "payload":
                    continue
                path = m.group(2)
                dep = producer.get((path, r["flavour"])) or producer.get((path, "shared"))
                if dep == r["id"]:
                    errors.append(f"row {r['id']}: names its own output {path} as an input")
                elif dep:
                    payload_from[r["id"]][path] = {"row": dep}
                    if dep not in deps[r["id"]]:
                        deps[r["id"]].append(dep)
                elif (path, r["flavour"]) in registered:
                    src = registered[(path, r["flavour"])]["source"]
                    payload_from[r["id"]][path] = {"file": str(root / src.replace("/", os.sep))}
                else:
                    errors.append(f"row {r['id']}: no row of this release set and no release-sources.json row gives "
                                  f"{path} ({r['flavour']})")
    order, state = [], {}

    def visit(rid, chain):
        if state.get(rid) == "done":
            return
        if state.get(rid) == "open":
            errors.append(f"rows {' -> '.join(chain + [rid])}: the payload inputs form a cycle")
            return
        state[rid] = "open"
        for d in deps[rid]:
            visit(d, chain + [rid])
        state[rid] = "done"
        order.append(rid)

    for r in rows:
        visit(r["id"], [])
    if flavour == "all":
        flavour_rows = set(by_id)
    else:
        flavour_rows = {rid for rid, r in by_id.items() if r["flavour"] in (flavour, "shared")}
        stack = list(flavour_rows)
        while stack:
            cur = stack.pop()
            for d in deps[cur]:
                if d not in flavour_rows:
                    flavour_rows.add(d)
                    stack.append(d)
    patterns = [p for p in (only or []) if p]
    # --keep-from without --only: the run builds only the rows that changed since that earlier release set. A row
    # whose earlier build stands for it (the same rule as below) is imported, every other row is built, and so is
    # every row that takes a payload of a row that is built (its inputs change with that build).
    if rebuild and (patterns or keep_from):
        return None, ['--rebuild cannot be combined with --only or --keep-from; omit these options for automatic '
                      'reuse, or use --rebuild alone for a clean comparison']
    auto = not rebuild and not patterns
    if patterns:
        selected = {rid for rid in flavour_rows if any(fnmatch.fnmatchcase(rid, p) for p in patterns)}
        for p in patterns:
            if not any(fnmatch.fnmatchcase(rid, p) for rid in flavour_rows):
                errors.append(f"--only {p}: no row has that id")
    else:
        selected = set(flavour_rows)
    table = manifest["repositories"]
    recipe_repo = manifest["recipe_repository"]
    shared = {}

    def shared_tree(name, commit, rid):
        key = f"{name}@{commit}"
        if key not in shared:
            shared[key] = {"key": key, "repo": name, "commit": commit, "path": str(work / f"_{short_key(key)}"),
                           "rows": []}
        if rid not in shared[key]["rows"]:
            shared[key]["rows"].append(rid)
        return shared[key]["path"]

    def row_context_key(rid):
        if row_contexts is not None and rid in row_contexts:
            rc = row_contexts[rid]
            return {"schema": rc.get("schema"), "fingerprint": rc.get("fingerprint"),
                    "complete": rc.get("complete"), "scope": "row"}
        return context_key

    def define(rid):
        r = dict(by_id[rid])
        # A build of the recipe repository itself takes its recipe from its own commit, as provenance.py reads a row
        # without recipe_commit; a recipe that compiles the tree it sits in builds nothing else.
        r["recipe_commit"] = r.get("recipe_commit") or (r["commit"] if r["repo"] == manifest["recipe_repository"]
                                                        else manifest["recipe_commit"])
        # A build that asks for more slots than the run has takes all of them, and so runs alone.
        r["slots"] = min(r.get("slots", 1), max_parallel)
        r["jobs"] = r["slots"] * jobs_per_slot
        r['tree'] = r.get('tree', 'worktree')
        r['reuse_context'] = row_context_key(rid)
        r['workspace_inputs'] = workspace_inputs[rid]
        r['base'] = r.get('base') or table[r['repo']].get('base')
        r['recipe_base'] = table[recipe_repo].get('base')
        # The version a build stamps, for a row whose arguments name it: an artifact of an earlier run that was
        # stamped for another release is not this row's build.
        r["version"] = version if any("{version}" in a for a in r["args"]) else None
        r["external_payload_sha256"] = {
            p: sha256_file(v['file']) if Path(v['file']).is_file() else None
            for p, v in payload_from[rid].items() if 'file' in v}
        return r

    own = previous_builds(out)
    earlier = own if patterns or auto else {}
    own_report_context = previous_report_context(out) if (patterns or auto) else None
    # --keep-from: the ok builds of another output directory (an earlier round), imported only by name, after a hash
    # check, and only where this directory has no build of the row that stands for it (BD-244).
    foreign = previous_builds(keep_from) if keep_from else {}
    foreign_report_context = previous_report_context(keep_from) if keep_from else None
    if foreign:
        # A round directory is often copied or moved after its run: its report names the -Out of that run.
        was = load_json(Path(keep_from) / REPORT).get("out")
        if was and Path(was).resolve() != Path(keep_from).resolve():
            for rid, entry in list(foreign.items()):
                try:
                    foreign[rid] = rebase_entry(entry, was, Path(keep_from).resolve())
                except ValueError:
                    pass                                         # a path outside that -Out stays as it is
    recipe_tree = recipe_checkout(root, table, recipe_repo, repo)
    reusable = {}

    def context_matches(old_ctx, rid, imported):
        expected = row_context_key(rid)
        if not expected.get("complete") or not isinstance(old_ctx, dict):
            return False, None
        if old_ctx == expected:
            return True, old_ctx
        # Backward compatibility: a complete legacy manifest-wide receipt (schema 2 without per-row scope)
        # can prove row-level equality when every input of this row was captured in that receipt.
        if expected.get("scope") == "row" and old_ctx.get("scope") is None and row_contexts and rid in row_contexts:
            source_ctx = foreign_report_context if imported else own_report_context
            if isinstance(source_ctx, dict) and source_ctx.get("complete"):
                source_key = {k: source_ctx.get(k) for k in ("schema", "fingerprint", "complete")}
                if old_ctx == source_key:
                    rc = row_contexts[rid]
                    derived = build_context.derive_row_context_from_receipt(
                        source_ctx, rid, rc["paths"], rc["used_tools"], rc.get("upstream_rows", ()))
                    if derived and derived.get("complete") and derived.get("fingerprint") == expected["fingerprint"]:
                        return True, expected
        return False, None

    def stands_for(entry, rid, imported=False):
        """(definition, None) when the earlier build is the build of the row now, else (None, reason). A build whose
        row differs only in the recipe commit stands for it when the recipe paths are the same at both commits; its
        definition keeps the commit that built it, so that the rows name that commit. A build that --keep-from
        imports (`imported`) and that differs also in the release version stands for the row when the row can take
        the new version by a new stamp (restamp_refusal); import_kept then writes that stamp into the copy."""
        old, new = entry.get("definition") or {}, define(rid)
        matched_ctx = old.get('reuse_context')
        if auto:
            ok_ctx, resolved_ctx = context_matches(old.get('reuse_context'), rid, imported)
            if not ok_ctx:
                return None, 'build tools or environment changed, are incomplete, or have no recorded content identity'
            matched_ctx = resolved_ctx
            if old.get('workspace_inputs', {}) != new['workspace_inputs']:
                return None, 'workspace input content changed or was not recorded'
            expected = sorted((o['path'], o.get('flavour', new['flavour']), o['file']) for o in new['outputs'])
            actual = sorted((o.get('path', ''), o.get('flavour', ''), o.get('file', ''))
                            for o in entry.get('outputs', []))
            if actual != expected:
                return None, 'the earlier receipt does not cover every declared output'
            if old.get('tests') != new.get('tests'):
                return None, 'the host test definition changed'
            for field in ('arch', 'tree', 'keep'):
                if old.get(field) != new.get(field):
                    return None, f'the {field} definition changed'
            for path, digest in entry_artifacts(entry):
                if not Path(path).is_file() or sha256_file(path) != digest:
                    return None, 'an earlier artifact is missing or changed'
            external = new['external_payload_sha256']
            if None in external.values() or old.get('external_payload_sha256', {}) != external:
                return None, 'external payload bytes changed or were not recorded'
            # The consumer must name the bytes it actually read, including when a producer was rebuilt in an
            # earlier partial/manual run. Matching source commits alone do not establish that relationship.
            consumed = {}
            for path, source in payload_from[rid].items():
                if 'file' in source:
                    consumed[path] = external[path]
                else:
                    parent = reusable.get(source['row'])
                    hit = next((o for o in (parent or {}).get('outputs', []) if o['path'] == path), None)
                    if hit:
                        consumed[path] = hit['sha256']
            if len(consumed) == len(payload_from[rid]):
                if old.get('consumed_payload_sha256', {}) != consumed:
                    return None, 'consumed payload bytes changed or were not recorded'
        restamp = None
        if imported and old.get("version") and new.get("version") and old["version"] != new["version"]:
            if build_key(dict(old, version=new["version"], recipe_commit=new["recipe_commit"])) != build_key(new):
                return None, "the manifest row changed"
            why = restamp_refusal(by_id[rid])
            if why:
                return None, f"the release version changed and {why}"
            restamp = {"from": old["version"], "to": new["version"]}
            old = dict(old, version=new["version"])
        definition = None
        if build_key(old) == build_key(new):
            definition = dict(new)
        elif old.get("recipe_commit") and build_key(dict(old, recipe_commit=new["recipe_commit"])) == build_key(new):
            if auto:
                return None, 'the recipe commit changed; helper dependencies require a new build'
            why = recipe_difference(recipe_tree, old["recipe_commit"], new["recipe_commit"], new["recipe"])
            if why:
                return None, f"the recipe commit moved and {why}"
            definition = dict(new, recipe_commit=old["recipe_commit"])
            definition["recipe_equivalent"] = {"manifest": new["recipe_commit"], "built": old["recipe_commit"],
                                               "paths": recipe_paths(new["recipe"])}
        else:
            return None, "the manifest row changed"
        if restamp:
            definition["restamp"] = restamp
        # The same bytes under today's row: its OUTPUT_NOTES reach the rows from the manifest as it is now. The jobs
        # stay those of the earlier run, so that the row gives the command line that made the artifact.
        if old.get("jobs"):
            definition["jobs"] = old["jobs"]
        # Manual selection must not upgrade a legacy or different environment to today's identity without a build.
        definition['reuse_context'] = matched_ctx if auto else old.get('reuse_context')
        if not auto:
            for field in ('tests', 'arch', 'tree', 'keep', 'external_payload_sha256', 'workspace_inputs'):
                if field in old:
                    definition[field] = old[field]
                else:
                    definition.pop(field, None)
        if 'consumed_payload_sha256' in old:
            definition['consumed_payload_sha256'] = old['consumed_payload_sha256']
        return definition, None

    changed = {}
    if auto:
        # A row that takes a payload of a row that is built, or of one that gets a new stamp, is built too: its
        # inputs are no longer the bytes that its earlier build read.
        selected, restamped = set(), set()
        for rid in order:
            if rid not in flavour_rows:
                continue
            reasons = []
            for entry, imported in ((earlier.get(rid), False), (foreign.get(rid), True)):
                if entry is not None:
                    definition, why = stands_for(entry, rid, imported)
                    if definition is not None:
                        break
                    reasons.append(why)
            else:
                selected.add(rid)
                changed[rid] = reasons[0] if reasons else "no earlier build of the row"
                continue
            fed = [d for d in deps[rid] if d in selected]
            moved = [d for d in deps[rid] if d in restamped]
            if fed or moved:
                selected.add(rid)
                changed[rid] = (f"it takes a payload of {', '.join(fed)}, which this run builds" if fed else
                                f"it takes a payload of {', '.join(moved)}, which takes a new version stamp")
            elif definition.get("restamp"):
                restamped.add(rid)
            else:
                reusable[rid] = entry

    kept, refused = [], {}
    for rid in order:
        if rid not in flavour_rows or rid in selected or (rid not in earlier and rid not in foreign):
            continue
        definition, why, source = None, None, None
        if rid in earlier:
            definition, why = stands_for(earlier[rid], rid)
            source = out
        if definition is None and rid in foreign:
            definition, foreign_why = stands_for(foreign[rid], rid, imported=True)
            why = why or foreign_why
            source = keep_from
        if definition is None:
            # The row changed since that run: its artifact is not the build the manifest describes now.
            refused[rid] = why
            if any(rid in deps[s] for s in selected):
                errors.append(f"row {rid}: {why} since the earlier run in {source}; add it to --only")
            continue
        entry = earlier[rid] if source == out else foreign[rid]
        for path, digest in entry_artifacts(entry):
            f = Path(path)
            if not f.is_file() or sha256_file(f) != digest:
                errors.append(f"row {rid}: the artifact {f} of the earlier run is gone or changed; rebuild the row")
        definition["artifact"] = str(out / "artifacts" / definition["flavour"] / rid)
        # A kept build is a build of this run's report: not carried, and not to be imported again.
        entry = {k: v for k, v in entry.items() if k not in ("carried", "carried_reason")}
        if source == out:
            if entry.get("imported_from"):
                entry["imported_earlier"] = entry.pop("imported_from")
            kept.append(dict(entry, definition=definition))
            continue
        src = Path(entry["outputs"][0]["artifact"]).parent
        moved = rebase_entry(entry, src, definition["artifact"])
        moved["imported_from"] = {"out": str(Path(keep_from).resolve()), "artifact": str(src)}
        kept.append(dict(moved, definition=definition))
    kept_ids = {k["id"] for k in kept}
    for rid in sorted(selected):
        for d in deps[rid]:
            if d not in selected and d not in kept_ids and d in refused:
                continue                                         # reported above
            if d not in selected and d not in kept_ids:
                errors.append(f"row {rid} needs the outputs of row {d}, which this run does not build and no earlier "
                              f"run in {out}{' or ' + str(keep_from) if keep_from else ''} built: add {d} to --only")
    if errors:
        return None, errors

    historical_seconds = {}
    for source_map in (foreign, own):
        for rid, entry in source_map.items():
            if isinstance(entry.get("seconds"), (int, float)) and entry["seconds"] > 0:
                historical_seconds[rid] = entry["seconds"]
    build_order, est_seconds, cp_seconds = schedule_order(
        selected, by_id, deps, manifest_index, max_parallel=max_parallel, historical_seconds=historical_seconds)

    builds = []
    for rid in build_order:
        r = define(rid)
        r["base"] = r.get("base") or table[r["repo"]].get("base")
        r["recipe_base"] = table[recipe_repo].get("base")
        r["tree"] = r.get("tree", "worktree")
        r["disk_peak_bytes"] = int(r.get("disk_peak_gb", 2) * 1e9)
        r["estimated_seconds"] = est_seconds[rid]
        r["critical_path_seconds"] = cp_seconds[rid]
        r["deps"] = deps[rid]
        r["payload_from"] = payload_from[rid]
        base = work / rid
        dirs = {"work": str(base), "out": str(base / "o"), "tmp": str(base / "t"), "inputs": str(base / "i"),
                "tests": str(base / "x")}
        dirs["src"] = shared_tree(r["repo"], r["commit"], rid) if r["tree"] == "shared" else str(base / "s")
        dirs["src_shared"] = r["tree"] == "shared"
        if r["repo"] == recipe_repo and r["recipe_commit"] == r["commit"]:
            dirs["recipe"], dirs["recipe_shared"] = dirs["src"], dirs["src_shared"]
        else:
            dirs["recipe"], dirs["recipe_shared"] = shared_tree(recipe_repo, r["recipe_commit"], rid), True
        r["dirs"] = dirs
        r["artifact"] = str(out / "artifacts" / r["flavour"] / rid)
        r["log_dir"] = str(out / "logs" / rid)
        builds.append(r)
    if errors:
        return None, errors
    recipes = sorted({(recipe_repo, b["recipe_commit"], b["recipe"])
                      for b in builds + [k['definition'] for k in kept]})
    # The earlier ok builds of the rows that this run builds again. Their artifacts stay until the build of the row
    # starts, so a run that ends before that (a failed gate, a build that did not start) reports them as they were,
    # and the next run in this directory still finds them (BD-244).
    carried = [own[b["id"]] for b in builds if b["id"] in own]
    plan = {
        "tool": "build-release-set", "schema": 1, "manifest": str(Path(manifest_path).resolve()),
        "manifest_sha256": sha256_file(manifest_path), "release": manifest["release"], "version": version,
        "root": str(root), "repo": str(Path(repo).resolve()), "out": str(out), "work": str(work),
        "sources": str(Path(sources_path).resolve()) if sources_path else None,
        "recipe_repository": recipe_repo, "recipe_commit": manifest["recipe_commit"], "repositories": table,
        "max_parallel": max_parallel, "logical_processors": logical, "jobs_per_slot": jobs_per_slot,
        "only": patterns, "flavour_filter": flavour, "incremental": auto, "rebuild": bool(rebuild), "changed": changed,
        "reuse_context": reuse_context,
        "builds": builds, "kept": kept, "carried": carried,
        "keep_from": str(Path(keep_from).resolve()) if keep_from else None, "shared_trees": list(shared.values()),
        "recipes": [{"repo": a, "commit": b, "recipe": c} for a, b, c in recipes],
        "rows_in_manifest": [r["id"] for r in rows],
        "unity_rows": [
            {k: r.get(k) for k in ("id", "repo", "commit", "recipe", "arch", "flavour", "compiler", "inputs", "args")}
            for r in rows
        ],
        # The fix commits of the release's rows and the commits of every manifest row (containment gate, G5).
        "containment": manifest.get("containment"), "containment_rows": containment.plan_rows(rows),
    }
    return plan, []


# ---------------------------------------------------------------------------------------------------------------
# The gates.

def scan_attribution(checkout, base, commit, upstream=None):
    """Every commit of base..commit whose author, committer or message names an AI agent or model. With upstream, the
    commits that the upstream commit reaches are not read: they are the upstream project's history, which a merge
    brings in with its own authors and trailers (the push gate admits them the same way)."""
    exclude = [f"^{upstream}"] if upstream else []
    r = subprocess.run(["git", "-C", str(checkout), "log", "--format=%H%x1f%an <%ae>%x1f%cn <%ce>%x1f%B%x1e",
                        f"{base}..{commit}", *exclude], capture_output=True)
    if r.returncode != 0:
        return None, [], r.stderr.decode("utf-8", "replace").strip()
    hits, count = [], 0
    for record in r.stdout.decode("utf-8", "replace").split("\x1e"):
        record = record.strip("\r\n")
        if not record.strip():
            continue
        count += 1
        sha, author, committer, body = (record.split("\x1f") + ["", "", ""])[:4]
        fields = [("author", author), ("committer", committer)]
        fields += [(f"message line {i + 1}", line) for i, line in enumerate(body.strip().splitlines())]
        for field, text in fields:
            message = field.startswith("message")
            for word, rx in ATTRIBUTION_RX:
                if rx.search(text) and (not message or word not in CONTEXT_WORDS or CONTEXT_RX.search(text)):
                    hits.append({"commit": sha.strip(), "field": field, "word": word, "text": text.strip()[:160]})
            if field.startswith("message") and OWNER_RX.search(text):
                hits.append({"commit": sha.strip(), "field": field, "word": "owner attribution",
                             "text": text.strip()[:160]})
    return count, hits, None


def excluded_identities(checkout, base, commit, upstream, identities):
    """The commits that the upstream rule leaves out of the scan, (ancestors(commit) - ancestors(base)) intersected
    with ancestors(upstream), and those of them whose author or committer email is one of the fork's own identities.
    The project sends no commit upstream, so a match means that the upstream-named history holds fork work.
    Returns (count, matches, error); a match is {commit, field, email}."""
    def revs(*spec):
        r = subprocess.run(["git", "-C", str(checkout), "rev-list", *spec], capture_output=True)
        if r.returncode != 0:
            raise RuntimeError(r.stderr.decode("utf-8", "replace").strip())
        return set(r.stdout.decode("ascii", "replace").split())
    try:
        left_out = revs(commit, f"^{base}") & revs(upstream)
    except RuntimeError as e:
        return None, [], str(e)
    own = {i.strip().lower() for i in identities}
    matches = []
    if left_out:
        r = subprocess.run(["git", "-C", str(checkout), "log", "--no-walk=unsorted", "--stdin",
                            "--format=%H%x1f%ae%x1f%ce"], input="\n".join(sorted(left_out)).encode("ascii"),
                           capture_output=True)
        if r.returncode != 0:
            return None, [], r.stderr.decode("utf-8", "replace").strip()
        for line in r.stdout.decode("utf-8", "replace").splitlines():
            sha, author, committer = (line.split("\x1f") + ["", ""])[:3]
            for field, email in (("author", author), ("committer", committer)):
                if email.strip().lower() in own:
                    matches.append({"commit": sha.strip(), "field": field, "email": email.strip()})
    return len(left_out), matches, None


def compiler_findings(build, params):
    """Why this row's compiler is not explicit, or not allowed by the compiler policy (empty: it is both).

    params: the parameter names of the recipe at its commit, as the PowerShell parser reads them (None when the
    recipe could not be read)."""
    rid, c, kind = build["id"], build["compiler"], build["kind"]
    found = []
    if c not in KIND_COMPILERS[kind]:
        found.append(f"{rid}: compiler {c} is not one of a {kind} build ({', '.join(KIND_COMPILERS[kind])})")
    if kind == "user" and c in ("msvc", "llvm-mingw") and not build.get("compiler_reason"):
        found.append(f"{rid}: a user-mode build with {c} needs 'compiler_reason': compatibility, correctness or a "
                     f"measured advantage (compiler policy)")
    args = list(build["args"])
    lower = [a.lower() for a in args]

    def value_of(flag):
        return args[lower.index(flag) + 1] if flag in lower and lower.index(flag) + 1 < len(args) else None

    if build["recipe"].lower().endswith(".ps1"):
        if params is None:
            found.append(f"{rid}: the parameters of {build['recipe']} at {build['recipe_commit'][:8]} could not be "
                         f"read, so the gate cannot tell whether the compiler is explicit")
            params = []
        names = {p.lower() for p in params}
        given = value_of("-compiler")
        if "compiler" in names:
            if given is None:
                found.append(f"{rid}: {build['recipe']} takes -Compiler and the row does not pass it, so the "
                             f"recipe's own default would choose the compiler")
            elif given.lower() != c:
                found.append(f"{rid}: the arguments say -Compiler {given}, the row says {c}")
        else:
            if given is not None:
                found.append(f"{rid}: the arguments pass -Compiler, which {build['recipe']} does not take")
            if c in ("clang-cl", "llvm-mingw"):
                found.append(f"{rid}: {c} must be named on the recipe's command line, and {build['recipe']} "
                             f"has no -Compiler parameter")
        if c == "msvc" and "msvcreason" in names and not (value_of("-msvcreason") or "").strip():
            found.append(f"{rid}: {build['recipe']} asks -MsvcReason for an msvc build, and the row passes none")
    elif c in ("clang-cl", "llvm-mingw"):
        found.append(f"{rid}: {build['recipe']} is no PowerShell recipe, so {c} cannot be named on its "
                     f"command line")
    for a in args:
        if re.search(r"-march[=:]znver2\b", a, re.I):
            found.append(f"{rid}: {a!r}: -march=znver2 emits SSE4a, which Intel CPUs lack; the baseline is "
                         f"-march=x86-64-v3 with -mtune=znver2 (CPU baseline)")
    return found


STATE_WORKER_RECIPE = "driver/state/installer-build.ps1"


def admitted_rows(plan):
    """Apply current policy to every output admitted to the set, including reused builds."""
    return plan['builds'] + [k['definition'] for k in plan.get('kept', [])]


def state_worker_commits(plan):
    """(repo, commit) -> row ids, for the rows that build the installer state worker."""
    out = {}
    for b in admitted_rows(plan):
        if b["recipe"] == STATE_WORKER_RECIPE:
            out.setdefault((b["repo"], b["commit"]), []).append(b["id"])
    return out


def run_gates(plan, recipe_params, allow_unpushed=False):
    repos = provenance.Repositories(plan["repositories"], plan["root"], plan["repo"])
    table = plan["repositories"]
    recipe_repo = plan["recipe_repository"]
    gates = []
    # Every commit the builds name: the build, the recipe, each pinned input, and each mapped submodule of a tree
    # that a build checks out whole (as provenance.py checks them: an input of listed paths has no submodules).
    named, whole = {}, set()

    def name(where, repo, commit, tree=True):
        named.setdefault((repo, commit), []).append(where)
        if tree:
            whole.add((repo, commit))

    for b in admitted_rows(plan):
        name(f"{b['id']} build", b["repo"], b["commit"])
        name(f"{b['id']} recipe", recipe_repo, b["recipe_commit"])
        for n, spec in (b.get("inputs") or {}).items():
            if "repo" in spec:
                name(f"{b['id']} input {n}", spec["repo"], spec["commit"], tree="paths" not in spec)
    missing, unpushed, lines = [], [], []
    for (repo, commit), wheres in list(named.items()):
        checkout = repos.find(repo, commit)
        if checkout is None:
            missing.append(f"{repo} {commit[:8]} ({', '.join(wheres)}) is in no checkout of "
                           f"{', '.join(str(c) for c in repos.checkouts(repo))}")
            continue
        if (repo, commit) not in whole:
            continue
        # New-Tree makes the tree from the first checkout whose module stores hold every submodule commit (BD-285):
        # a plan PASS means that each tree can be made.
        tree_checkout, refused = repos.find_tree(repo, commit)
        if tree_checkout is None:
            missing.append(f"{repo} {commit[:8]} ({', '.join(wheres)}): no checkout can make its tree with every "
                           f"submodule: {' | '.join(refused)}")
        for sub_path, sub_repo in (table[repo].get("submodules") or {}).items():
            code, text = provenance.git(checkout, "ls-tree", commit, sub_path)
            parts = text.split()
            if code != 0 or len(parts) < 3 or parts[1] != "commit":
                missing.append(f"{repo} {commit[:8]} has no submodule {sub_path}")
            elif sub_repo not in table:
                missing.append(f"{repo} maps its submodule {sub_path} to {sub_repo!r}, which is not in 'repositories'")
            else:
                named.setdefault((sub_repo, parts[2]), []).append(f"submodule {sub_path} of {repo} {commit[:8]}")
    for (repo, commit), wheres in named.items():
        if repos.find(repo, commit) is None:
            if not any(f"{repo} {commit[:8]} " in m for m in missing):
                missing.append(f"{repo} {commit[:8]} ({', '.join(wheres)}) is in no checkout")
            continue
        branches = repos.published(repo, commit)
        if branches:
            lines.append(f"{repo} {commit[:8]} on {branches[0]}{f' +{len(branches) - 1}' if len(branches) > 1 else ''}")
        else:
            unpushed.append(f"{repo} {commit[:8]} ({', '.join(sorted(set(wheres)))}) is on no remote-tracking branch "
                            f"of {table[repo]['url']} (push the branch that carries it, then fetch)")
    gates.append({"name": "commits", "status": "FAIL" if missing else "PASS", "lines": missing or
                  [f"{len(named)} commits, each in a checkout"]})
    gates.append({"name": "published",
                  "status": ("WARN" if allow_unpushed else "FAIL") if unpushed else "PASS",
                  "lines": unpushed + ([f"-AllowUnpushed: a local dry run; these commits are not pushed"]
                                       if unpushed and allow_unpushed else []) or lines,
                  "unpushed": unpushed})
    # Attribution: every commit from the base to the commit, for each build and recipe commit.
    ranges = {}
    for b in admitted_rows(plan):
        ranges.setdefault((b["repo"], b.get("base"), b["commit"]), []).append(b["id"])
        ranges.setdefault((recipe_repo, b.get("recipe_base"), b["recipe_commit"]), []).append(f"{b['id']} recipe")
    att_lines, hits, published, failed, left_out = [], [], [], False, []
    for (repo, base, commit), wheres in sorted(ranges.items(), key=lambda kv: (kv[0][0], kv[0][2])):
        if not base:
            att_lines.append(f"{repo} {commit[:8]} ({', '.join(wheres)}): no base, so the range of the scan is "
                             f"unknown; name 'base' in the repository or the row")
            failed = True
            continue
        checkout = repos.find(repo, commit)
        if checkout is None or repos.find(repo, base) is None:
            att_lines.append(f"{repo} {base[:8]}..{commit[:8]}: not both commits are in a checkout")
            failed = True
            continue
        # The upstream commit of a fork line: only a commit that a remote of the upstream project's URL holds may
        # take its history out of the scan. The check reads the checkout's own remote configuration and fetched
        # refs, offline, so it trusts the reviewed upstream URL of the manifest and the release workflow's fetch; it
        # is no authentication of the remote. The fork-identity check below refuses an excluded set that holds a
        # commit of the fork's own identities.
        upstream = table[repo].get("upstream")
        if upstream:
            if provenance.normalize_url(upstream["url"]) == provenance.normalize_url(table[repo]["url"]):
                att_lines.append(f"{repo} upstream {upstream['commit'][:8]}: its URL is the fork's own URL "
                                 f"{table[repo]['url']}, so it proves nothing about whose history it is")
                failed = True
                continue
            branches = repos.published(repo, upstream["commit"], url=upstream["url"])
            if not branches:
                att_lines.append(f"{repo} upstream {upstream['commit'][:8]} is on no remote-tracking branch of "
                                 f"{upstream['url']} (add that remote to the checkout and fetch it)")
                failed = True
                continue
        count, found, error = scan_attribution(checkout, base, commit, upstream and upstream["commit"])
        if error:
            att_lines.append(f"{repo} {base[:8]}..{commit[:8]}: git log failed: {error}")
            failed = True
            continue
        if upstream:
            skipped, own, error = excluded_identities(checkout, base, commit, upstream["commit"],
                                                      upstream["fork_identities"])
            if error:
                att_lines.append(f"{repo} {base[:8]}..{commit[:8]}: git rev-list failed: {error}")
                failed = True
                continue
            left_out.append({"repo": repo, "range": f"{base[:8]}..{commit[:8]}", "upstream": upstream["commit"],
                             "url": upstream["url"], "on": branches[0], "commits": skipped,
                             "fork_identity_commits": own})
            att_lines.append(f"{repo} {base[:8]}..{commit[:8]}: {count} commits, {len(found)} hits; {skipped} "
                             f"commits of upstream {upstream['commit'][:8]} ({branches[0]}) left out, "
                             f"{len({m['commit'] for m in own})} of them with a fork identity")
            for m in own:
                att_lines.append(f"  {repo} {m['commit'][:8]} {m['field']} {m['email']}: a fork identity in the "
                                 f"history that upstream {upstream['commit'][:8]} reaches; the scan may not leave it out")
                failed = True
        else:
            att_lines.append(f"{repo} {base[:8]}..{commit[:8]}: {count} commits, {len(found)} hits")
        for h in found:
            # The push gate checks only the commits a push adds. An owner attribution in the message of a commit
            # that the fork already holds was published before that rule, and the project does not rewrite published
            # history, so it is reported and does not stop the build. A commit that is not published still fails.
            if h["word"] == "owner attribution" and repos.published(repo, h["commit"]):
                published.append(dict(h, repo=repo, range=f"{base[:8]}..{commit[:8]}"))
                att_lines.append(f"  {repo} {h['commit'][:8]} {h['field']}: '{h['word']}' in an already published "
                                 f"commit (reported only): {h['text']!r}")
                continue
            hits.append(dict(h, repo=repo, range=f"{base[:8]}..{commit[:8]}"))
            att_lines.append(f"  {repo} {h['commit'][:8]} {h['field']}: '{h['word']}' in {h['text']!r}")
    gates.append({"name": "attribution",
                  "status": "FAIL" if failed or hits else ("WARN" if published else "PASS"), "lines": att_lines,
                  "hits": hits, "published_owner_attributions": published, "upstream_left_out": left_out})
    # The compiler of each row.
    comp = []
    for b in admitted_rows(plan):
        key = f"{b['recipe_commit']}:{b['recipe']}"
        entry = recipe_params.get(key) or {}
        comp += compiler_findings(b, entry.get("params"))
    gates.append({"name": "compiler", "status": "FAIL" if comp else "PASS",
                  "lines": comp or [f"{len(admitted_rows(plan))} rows name an allowed compiler on the command line"]})
    # The state worker of each row reads the removal record of an earlier release only when driver/state/history at
    # the row's commit holds that release's catalog (BD-262, tools/state/check_history.py): every earlier tester tag.
    hist, hist_failed = [], False
    for (repo, commit), ids in sorted(state_worker_commits(plan).items()):
        checkout = repos.find(repo, commit)
        if checkout is None:
            hist.append(f"{repo} {commit[:8]} ({', '.join(ids)}): in no checkout")
            hist_failed = True
            continue
        failures, lines = check_history.check(checkout, commit, plan["version"])
        hist += [f"{repo} {', '.join(ids)}: {l}" for l in lines] + [f"{repo} {', '.join(ids)}: FAIL {f}" for f in failures]
        hist_failed = hist_failed or bool(failures)
    gates.append({"name": "state-history", "status": "FAIL" if hist_failed else "PASS",
                  "lines": hist or [f"no row builds the state worker ({STATE_WORKER_RECIPE})"]})
    # Release unity: no duplicate build rows (after resolving -Config/-Variant) and one Mesa commit across all rows.
    unity_rows = plan.get("unity_rows") if plan.get("unity_rows") is not None else admitted_rows(plan)
    unity_errors = [] if is_legacy_release(plan) else unity_findings(
        unity_rows, repositories=plan.get("repositories"), repo=plan.get("repo"))
    gates.append({
        "name": "release-unity",
        "status": "FAIL" if unity_errors else "PASS",
        "lines": unity_errors or [f"{len(unity_rows)} manifest row(s): unique builds and single Mesa commit"],
    })
    # Every fix commit that the manifest names is an ancestor of each row commit that ships it (containment.py).
    gates.append(containment.check_plan(plan))
    status = "FAIL" if any(g["status"] == "FAIL" for g in gates) else "PASS"
    return {"status": status, "gates": gates}


# ---------------------------------------------------------------------------------------------------------------
# Inside one build: the artifact.

def find_pdb(out, image_dir, ident):
    """The symbol file of an image: beside it, else the one file of that name under the output directory whose
    identity is the image's (a KMD build leaves bc250kmd.pdb in two folders)."""
    import symbols
    beside = Path(image_dir) / ident["file"]
    found = ([beside] if beside.is_file() else []) + sorted(p for p in Path(out).rglob(ident["file"])
                                                           if p.is_file() and p != beside)
    for p in found:
        if ident["kind"] != "pdb":
            return p
        try:
            have = symbols.pdb_identity(p)
        except (ValueError, OSError, struct.error):
            continue
        if (have["guid"], have["age"]) == (ident["guid"], ident["age"]):
            return p
    return None


def collect(job):
    """Copies the outputs, their PDBs and the build records into the artifact directory. Returns (entries, errors)."""
    import symbols
    out, art = Path(job["out"]), Path(job["artifact"])
    if art.exists():
        shutil.rmtree(art)
    art.mkdir(parents=True)
    entries, errors, done = [], [], {}
    for o in job["outputs"]:
        src = out / o["file"].replace("/", os.sep)
        if o["file"] in done:
            entries.append(dict(done[o["file"]], path=o["path"], flavour=o.get("flavour", job["flavour"])))
            continue
        if not src.is_file():
            errors.append(f"the build wrote no {o['file']}")
            continue
        dst = art / src.name
        shutil.copy2(src, dst)
        entry = {"file": o["file"], "path": o["path"], "flavour": o.get("flavour", job["flavour"]),
                 "artifact": str(dst), "sha256": sha256_file(dst), "size": dst.stat().st_size, "pdb": None}
        if src.suffix.lower() in symbols.PE_SUFFIXES:
            try:
                ident = symbols.pe_symbol_identity(src)
                # The digest of the image without its signature: a registered row of a file that its build signs
                # is compared by it, because a new signature changes the file and not the image.
                entry["image_sha256"] = provenance.authenticode_digest(dst)
            except (ValueError, OSError) as exc:
                errors.append(f"{o['file']}: {exc}")
                ident = {"kind": "none"}
            if ident["kind"] in ("pdb", "debuglink"):
                # The symbol file sits beside the artifact under the name the image records, where symbols.py
                # archive looks for it when the release packages this row.
                pdb = find_pdb(out, src.parent, ident)
                if pdb is None:
                    errors.append(f"{o['file']} names the symbol file {ident['file']}, and the build left no single "
                                  f"file of that name")
                else:
                    pdst = art / ident["file"]
                    shutil.copy2(pdb, pdst)
                    entry["pdb"] = {"kind": ident["kind"], "file": ident["file"], "artifact": str(pdst),
                                    "sha256": sha256_file(pdst), "size": pdst.stat().st_size}
                    if ident["kind"] == "pdb":
                        have = symbols.pdb_identity(pdst)
                        if (have["guid"], have["age"]) != (ident["guid"], ident["age"]):
                            errors.append(f"{pdb} carries {have['guid']} age {have['age']}, the image names "
                                          f"{ident['guid']} age {ident['age']}")
                        entry["pdb"].update(guid=ident["guid"], age=ident["age"])
            else:
                entry["pdb"] = {"kind": ident["kind"]}
            if o.get("authenticode") and entry.get("image_sha256"):
                entry["authenticode_sha256"] = entry["image_sha256"]
        if o.get("unsigned"):
            u = out / o["unsigned"].replace("/", os.sep)
            if not u.is_file():
                errors.append(f"the build wrote no {o['unsigned']}")
            else:
                udst = art / u.name
                shutil.copy2(u, udst)
                entry["unsigned"] = {"file": o["unsigned"], "artifact": str(udst), "sha256": sha256_file(udst)}
                if entry.get("image_sha256"):
                    entry["authenticode_sha256"] = entry["image_sha256"]
        done[o["file"]] = entry
        entries.append(entry)
    records = []
    for pattern in ["recipe.json"] + list(job.get("keep") or []):
        for f in sorted(out.glob(pattern)):
            if f.is_file():
                rel = f.relative_to(out)
                dst = art / "record" / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(f, dst)
                records.append(str(rel).replace(os.sep, "/"))
    return {"outputs": entries, "records": records}, errors


# ---------------------------------------------------------------------------------------------------------------
# The rows.

def literal_args(build, version):
    values = {"jobs": str(build["jobs"]), "version": build.get("version") or version, "flavour": build["flavour"]}
    out = []
    for a in build["args"]:
        out.append(PLACEHOLDER.sub(lambda m: values[m.group(1)] if m.group(1) in LITERAL_PLACEHOLDERS else m.group(0), a))
    return out


# Fields of an output that only describe its row in release-sources.json, so a change of one keeps the artifact:
# texts, and 'authenticode', which the rows read from the image digest that every PE artifact carries.
OUTPUT_NOTES = ("pair_skew", "release_edits", "authenticode")


def build_key(build):
    """What decides the bytes of a build, so that an artifact of an earlier run stands for this manifest's row only
    while the row still says the same."""
    keys = ("repo", "commit", "recipe", "recipe_commit", "args", "inputs", "outputs", "compiler", "flavour", "version")
    key = {k: build.get(k) for k in keys}
    if isinstance(key["outputs"], list):
        key["outputs"] = [{k: v for k, v in o.items() if k not in OUTPUT_NOTES} if isinstance(o, dict) else o
                          for o in key["outputs"]]
    return json.dumps(key, sort_keys=True)


def make_rows(plan, results):
    """The release-sources.json rows of every output (payload outputs in rows, internal: true outputs in
    build_artifacts), and beside each row what the release does not read: the manifest row, whether its build
    claims determinism, its symbol file and the digests the comparison uses.

    results: id -> report entry of a build that ended well (this run or a kept earlier one), with its plan entry
    in 'definition'."""
    root = Path(plan["root"])
    rows, build_artifacts, details, notes = [], [], [], []
    for rid in plan["rows_in_manifest"]:
        res = results.get(rid)
        if not res:
            if any(b["id"] == rid for b in plan["builds"]):
                notes.append(f"{rid}: the build did not end well, so it has no rows")
            continue
        b = res["definition"]
        by_path = {(o["path"], o["flavour"]): o for o in res["outputs"]}
        for o in b["outputs"]:
            flavour = o.get("flavour", b["flavour"])
            art = by_path[(o["path"], flavour)]
            built = {"repo": b["repo"], "commit": b["commit"]}
            if b["repo"] != plan["recipe_repository"] or b["recipe_commit"] != b["commit"]:
                built["recipe_commit"] = b["recipe_commit"]
            built.update({"recipe": b["recipe"], "args": literal_args(b, plan["version"])})
            if b.get("inputs"):
                built["inputs"] = b["inputs"]
            built["output"] = o["file"]
            if o.get("unsigned"):
                built["unsigned_output"] = o["unsigned"]
            row = {"component": o.get("component", b["component"]), "path": o["path"],
                   "source": Path(art["artifact"]).relative_to(root).as_posix(),
                   "sha256": art["sha256"], "built_from": built, "size": art["size"]}
            if art.get("unsigned"):
                row["unsigned_sha256"] = art["unsigned"]["sha256"]
            if art.get("authenticode_sha256"):
                row["authenticode_sha256"] = art["authenticode_sha256"]
            elif o.get("authenticode") and art.get("image_sha256"):
                row["authenticode_sha256"] = art["image_sha256"]
            for k in ("release_edits", "pair_skew"):
                if o.get(k):
                    row[k] = o[k]
            if b.get("role"):
                row["role"] = b["role"]
            if not b["deterministic"]:
                row["unverified"] = b["unverified"]
            row["flavour"] = flavour
            if o.get("internal"):
                build_artifacts.append(row)
            else:
                rows.append(row)
            details.append({"path": o["path"], "flavour": flavour, "row": rid, "deterministic": b["deterministic"],
                            "sha256": art["sha256"], "size": art["size"], "image_sha256": art.get("image_sha256"),
                            "unsigned_sha256": (art.get("unsigned") or {}).get("sha256"), "pdb": art.get("pdb")})
    return rows, build_artifacts, details, notes


def compare_rows(details, sources_path):
    """Each output against the registered row of its path and flavour: match, match-image (the image without its
    signature is the registered one: the unsigned image or the Authenticode digest, as rebuild-check.ps1 reads
    them), differs, or no-row. An output whose build claims determinism must match."""
    registered = source_rows(sources_path)
    out, failed = [], 0
    for d in details:
        reg = registered.get((d["path"], "release" if d["flavour"] == "shared" else d["flavour"]))
        status = "no-row"
        if reg:
            if reg.get("sha256") == d["sha256"]:
                status = "match"
            elif ((reg.get("unsigned_sha256") and reg["unsigned_sha256"] == d.get("unsigned_sha256")) or
                  (reg.get("authenticode_sha256") and reg["authenticode_sha256"] == d.get("image_sha256"))):
                status = "match-image"
            else:
                status = "differs"
        ok = status in ("match", "match-image") or not d["deterministic"]
        failed += 0 if ok else 1
        out.append({"path": d["path"], "flavour": d["flavour"], "row": d["row"], "status": status,
                    "claimed": d["deterministic"], "sha256": d["sha256"], "registered": (reg or {}).get("sha256"),
                    "ok": ok})
    return out, failed


def merge_rows(rows, sources_path, build_artifacts=None):
    """A copy of a release-sources.json with these rows in place of the rows of the same path and flavour.

    Preserves valid `pair_skew` and `release_edits` from replaced rows, drops stale `pair_skew` when a wow64/x64
    pair converges to one commit, and merges optional `build_artifacts` without touching unrebuilt entries."""
    data = load_json(sources_path)
    files = data.setdefault("files", [])
    old_by_key = {(f.get("path"), f.get("flavour")): copy.deepcopy(f) for f in files}
    index = {(f.get("path"), f.get("flavour")): i for i, f in enumerate(files)}
    rebuilt_keys = set()
    for r in rows:
        merged = copy.deepcopy(r)
        key = (merged["path"], merged["flavour"])
        rebuilt_keys.add(key)
        if key in index:
            files[index[key]] = merged
        else:
            index[key] = len(files)
            files.append(merged)

    post = {(f.get("path"), f.get("flavour")): f for f in files}

    def built_identity(row):
        bf = row.get("built_from") if isinstance(row, dict) and isinstance(row.get("built_from"), dict) else {}
        return bf.get("repo"), bf.get("commit")

    def covers_pair(skew, a8, b8):
        return bool(isinstance(skew, str) and skew and a8 and b8 and a8 in skew and b8 in skew)

    for key in rebuilt_keys:
        merged = post[key]
        old = old_by_key.get(key)
        old_repo, old_commit = built_identity(old)
        new_repo, new_commit = built_identity(merged)
        commit_unchanged = bool(old) and new_commit is not None and old_repo == new_repo and old_commit == new_commit
        if old and old.get("release_edits") and not merged.get("release_edits") and commit_unchanged:
            merged["release_edits"] = old["release_edits"]

    for (path, flavour), row in post.items():
        if not isinstance(path, str) or not path.startswith("payload/wow64/"):
            continue
        sib_path = "payload/" + path[len("payload/wow64/"):]
        sib = post.get((sib_path, flavour)) or post.get((sib_path, "shared"))
        if sib is None:
            continue
        sib_key = (sib["path"], sib.get("flavour"))
        if (path, flavour) not in rebuilt_keys and sib_key not in rebuilt_keys:
            continue
        mine_repo, mine_commit = built_identity(row)
        sib_repo, sib_commit = built_identity(sib)
        mine8 = str(mine_commit)[:8] if isinstance(mine_commit, str) else ""
        sib8 = str(sib_commit)[:8] if isinstance(sib_commit, str) else ""
        if mine_repo == sib_repo and isinstance(mine_commit, str) and mine_commit and mine_commit == sib_commit:
            row.pop("pair_skew", None)
            continue
        old = old_by_key.get((path, flavour))
        old_sib = (old_by_key.get(sib_key) or old_by_key.get((sib_path, flavour))
                   or old_by_key.get((sib_path, "shared")))
        old_repo, old_commit = built_identity(old)
        old_sib_repo, old_sib_commit = built_identity(old_sib)
        pair_unchanged = (
            bool(old) and bool(old_sib)
            and mine_commit is not None and sib_commit is not None
            and old_repo == mine_repo and old_commit == mine_commit
            and old_sib_repo == sib_repo and old_sib_commit == sib_commit
        )
        old_skew = old.get("pair_skew") if isinstance(old, dict) and isinstance(old.get("pair_skew"), str) else ""
        if (path, flavour) not in rebuilt_keys:
            if old_skew and not pair_unchanged and not covers_pair(old_skew, mine8, sib8):
                row.pop("pair_skew", None)
            continue
        new_skew = row.get("pair_skew") if isinstance(row.get("pair_skew"), str) else ""
        if covers_pair(new_skew, mine8, sib8):
            continue
        if old_skew and ((not new_skew and pair_unchanged) or covers_pair(old_skew, mine8, sib8)):
            row["pair_skew"] = old_skew

    if build_artifacts:
        if data.get("build_artifacts") is None:
            data["build_artifacts"] = []
        artifacts = data["build_artifacts"]
        art_index = {(a.get("path"), a.get("flavour")): i for i, a in enumerate(artifacts)}
        for a in build_artifacts:
            merged_art = copy.deepcopy(a)
            akey = (merged_art["path"], merged_art["flavour"])
            if akey in art_index:
                artifacts[art_index[akey]] = merged_art
            else:
                art_index[akey] = len(artifacts)
                artifacts.append(merged_art)
    return data


# The D3D11 deployment record (amdgpu_wddm_d3d11.config, tools/build/write-umd-config.py) pins the SHA-256 of the
# engine and the ICD beside it, so a rebuilt engine or ICD needs a new record. The first 68 bytes (header and the
# capability words) stay as they are: they are not measured again here, and the row says so.
CONFIG_NAME = "amdgpu_wddm_d3d11.config"
CONFIG_SIBLINGS = (("amdgpu_wddm_dxvk.dll", "engine_sha256"), ("amdgpu_wddm_radv.dll", "icd_sha256"))


def load_config_encoder(repo):
    spec = importlib.util.spec_from_file_location("write_umd_config", Path(repo) / "tools/build/write-umd-config.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.encode


def rebind_configs(data, root, version, out_dir, encode):
    """Rebind each D3D11 record whose engine or ICD changed to the hashes of the files the rows now name.

    Returns (receipts, errors). A record whose two siblings are unchanged keeps its row."""
    root, receipts, errors = Path(root), [], []
    files = data.get("files", [])
    for row in files:
        if not row["path"].endswith("/" + CONFIG_NAME):
            continue
        where = f"{row['path']} ({row['flavour']})"
        old_path = root / row["source"]
        old = old_path.read_bytes()
        caps = copy.deepcopy(((row.get("built_from") or {}).get("inputs") or {}).get("caps", {}).get("inline"))
        if not isinstance(caps, dict):
            errors.append(f"{where}: no inline caps input, so the record cannot be rebound")
            continue
        base = row["path"].rsplit("/", 1)[0]
        siblings, changed = [], False
        for name, key in CONFIG_SIBLINGS:
            match = [f for f in files if f["path"] == f"{base}/{name}" and f["flavour"] in (row["flavour"], "shared")]
            if len(match) != 1:
                errors.append(f"{where}: {len(match)} rows of {base}/{name}, 1 expected")
                break
            path = root / match[0]["source"]
            digest = sha256_file(path)
            if digest != match[0]["sha256"].upper():
                errors.append(f"{where}: {match[0]['source']} is {digest}, its row says {match[0]['sha256']}")
                break
            siblings.append(path)
            if caps[key].upper() != digest:
                caps[key], changed = digest, True
        else:
            if not changed:
                continue
            caps["carried_from"] = (caps.get("carried_from", "") + f"; {version}: engine and ICD hashes rebound to "
                                    f"the files of this release set by build-release-set.ps1, capabilities not "
                                    f"re-measured").lstrip("; ")
            encoded = encode(caps, *siblings)
            if encoded[:68] != old[:68]:
                errors.append(f"{where}: the rebound record changes the capability words, which this step must not")
                continue
            dst = Path(out_dir) / row["flavour"] / ("x86" if "/wow64/" in row["path"] else "x64") / CONFIG_NAME
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(encoded)
            before = row["sha256"]
            row["built_from"]["inputs"]["caps"]["inline"] = caps
            row.update(source=dst.resolve().relative_to(root.resolve()).as_posix(), sha256=sha256_file(dst),
                       size=len(encoded))
            row["role"] = (f"M14C deployment record rebound to the {version} engine and ICD. The first 68 bytes "
                           f"(header and capability words) are unchanged; capabilities were not re-measured.")
            receipts.append({"path": row["path"], "flavour": row["flavour"], "before_sha256": before,
                             "sha256": row["sha256"], "source": row["source"], "engine": caps["engine_sha256"],
                             "icd": caps["icd_sha256"]})
    return receipts, errors


# The summary texts of release-sources.json 'sources' name builds as "<flavour> <path>: <repo> <commit>", and the
# texts of provenance.PARSED_SOURCES start with "bc250-win <commit>" (release-baseline.py and the provenance gate read
# that commit). A registered row moves both along, so that no text names the build it replaced.
SOURCE_ENTRY = re.compile(r"\b(release|lab|shared) (payload/[^\s:]+): ([A-Za-z0-9_.-]+) ([0-9a-f]{40})\b")
SOURCE_HEAD = re.compile(r"^Current \S+ payload sources\.")


def refresh_sources(data, version, changed):
    """Rewrites the texts of data['sources'] that name a build of `changed` ((path, flavour) pairs) and returns
    their keys."""
    texts = data.get("sources")
    if not isinstance(texts, dict):
        return []
    release = version.split("-", 1)[1] if "-" in version else version
    rows = {(f.get("path"), f.get("flavour")): f for f in data.get("files", [])}

    def built(path, flavour):
        b = (rows.get((path, flavour)) or rows.get((path, "shared")) or {}).get("built_from") or {}
        return b.get("repo"), b.get("commit")

    def entry(m):
        repo, commit = built(m.group(2), m.group(1))
        if (m.group(2), m.group(1)) not in changed or not repo or not commit:
            return m.group(0)
        return f"{m.group(1)} {m.group(2)}: {repo} {commit}"

    keys = []
    for key, text in texts.items():
        if not isinstance(text, str):
            continue
        new = SOURCE_ENTRY.sub(entry, text)
        path = provenance.PARSED_SOURCES.get(key)
        if path and any(p == path for p, _ in changed):
            _, commit = built(path, "release")
            if commit:
                new = (f"bc250-win {commit} (KMD {data.get('kmd_version')}): the {release} KMD, both flavours built "
                       f"by the release set at that commit; the rows of {path} name the recipe and its arguments.")
        if new != text:
            texts[key] = SOURCE_HEAD.sub(f"Current {release} payload sources.", new)
            keys.append(key)
    return keys


def register(rows_doc, sources_path, root, repo, version, configs_out):
    """The registered release-sources.json with this set's rows and rebound D3D11 records, and what changed."""
    data = merge_rows(rows_doc["files"], sources_path, build_artifacts=rows_doc.get("build_artifacts"))
    refresh_sources(data, version, {(r["path"], r["flavour"]) for r in rows_doc["files"]})
    receipts, errors = rebind_configs(data, root, version, configs_out, load_config_encoder(repo))
    for f in list(data.get("files") or []) + list(data.get("build_artifacts") or []):
        p = Path(root) / f["source"]
        if not p.is_file():
            errors.append(f"{f['path']} ({f.get('flavour')}): {f['source']} does not exist")
        elif sha256_file(p) != f["sha256"].upper():
            errors.append(f"{f['path']} ({f.get('flavour')}): {f['source']} does not match its sha256")
        elif "size" in f and p.stat().st_size != f["size"]:
            errors.append(f"{f['path']} ({f.get('flavour')}): {f['source']} does not match its size")
    return data, receipts, errors


# ---------------------------------------------------------------------------------------------------------------

def ledger_pins(manifest):
    """BD-326 (b): the pins of a release manifest in the shape of release-sources.json, for `ledger.py check
    --release-sources`. Before -Register the pins of the release that is being built are only in its manifest, so
    without them the ledger gate refuses every fork landing in a commit that this release builds.

    "files" carries what make_rows() writes into built_from for each output (repo, commit, the inputs when the row has
    them) and the row id; no hashes. "repositories" is the manifest's table: ledger.py reads the gitlink pins of
    submodules (dxbc-spirv in dxvk, dxil-spirv in vkd3d-proton) from its "submodules", so the gate gives the same answer
    before and after -Register. The document is not a release-sources.json for a package."""
    files = []
    for r in manifest["rows"]:
        built = {"repo": r["repo"], "commit": r["commit"], "row": r["id"]}
        if r.get("inputs"):
            built["inputs"] = copy.deepcopy(r["inputs"])
        for o in r.get("outputs") or []:
            files.append({"path": o["path"], "component": o.get("component", r.get("component")),
                          "flavour": o.get("flavour", r["flavour"]), "built_from": dict(built)})
    return {"note": f"row pins of the {manifest['version']} manifest for ledger.py --release-sources; no hashes",
            "repositories": copy.deepcopy(manifest["repositories"]), "files": files}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("plan")
    p.add_argument("--manifest", required=True)
    p.add_argument("--root", required=True)
    p.add_argument("--repo", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--work", required=True)
    p.add_argument("--sources")
    p.add_argument("--only", default="")
    p.add_argument("--flavour", choices=("all", "release", "lab"), default="all",
                   help="restrict the plan to one flavour (dev/iteration only; cannot be registered or packaged)")
    p.add_argument("--rebuild", action="store_true", help="force every row; default reuses verified outputs")
    p.add_argument("--context", help="content receipt captured by build_context.py for this invocation")
    p.add_argument("--version")
    p.add_argument("--max-parallel", type=int, default=3)
    p.add_argument("--jobs", type=int, default=0)
    p.add_argument("--logical", type=int)
    p.add_argument("--keep-from")
    p.add_argument("--write", required=True)
    imp = sub.add_parser("import")
    imp.add_argument("--plan", required=True)
    g = sub.add_parser("gates")
    g.add_argument("--plan", required=True)
    g.add_argument("--recipe-params", required=True)
    g.add_argument("--allow-unpushed", action="store_true")
    g.add_argument("--write", required=True)
    c = sub.add_parser("collect")
    c.add_argument("--job", required=True)
    r = sub.add_parser("rows")
    r.add_argument("--plan", required=True)
    r.add_argument("--report", required=True)
    r.add_argument("--write", required=True)
    r.add_argument("--compare")
    r.add_argument("--merge")
    r.add_argument("--merged")
    reg = sub.add_parser("register")
    reg.add_argument("--rows", required=True)
    reg.add_argument("--sources", required=True)
    reg.add_argument("--root", required=True)
    reg.add_argument("--repo", required=True)
    reg.add_argument("--configs-out", required=True)
    reg.add_argument("--receipt", required=True)
    lp = sub.add_parser("ledger-pins")
    lp.add_argument("--manifest", required=True)
    lp.add_argument("--write", required=True)
    args = parser.parse_args()
    if args.command == "ledger-pins":
        doc = ledger_pins(load_json(args.manifest))
        write_json(args.write, doc)
        print(f"ledger pins: {len(doc['files'])} files -> {args.write}")
        return 0
    if args.command == "register":
        rows_doc = load_json(args.rows)
        data, receipts, errors = register(rows_doc, args.sources, args.root, args.repo, rows_doc["version"],
                                          args.configs_out)
        for e in errors:
            print(f"FAIL {e}")
        if errors:
            return 1
        before = sha256_file(args.sources)
        Path(args.sources).write_bytes((json.dumps(data, indent=2) + "\n").encode("utf-8"))
        write_json(args.receipt, {"tool": "build-release-set", "version": rows_doc["version"],
                                  "sources": str(Path(args.sources).resolve()), "before_sha256": before,
                                  "sha256": sha256_file(args.sources), "rows": len(rows_doc["files"]),
                                  "rebound_configs": receipts})
        print(f"registered {len(rows_doc['files'])} rows and {len(receipts)} rebound D3D11 records in "
              f"{args.sources}")
        return 0
    if args.command == "plan":
        only = [x.strip() for x in args.only.split(",") if x.strip()]
        plan, errors = make_plan(args.manifest, args.root, args.repo, args.out, args.work, args.sources, only,
                                 args.version, args.max_parallel, args.jobs, args.logical, args.keep_from, args.rebuild,
                                 load_json(args.context) if args.context else None, flavour=args.flavour)
        for e in errors:
            print(f"FAIL {e}")
        if errors:
            return 1
        write_json(args.write, plan)
        imported = sum(1 for k in plan["kept"] if k.get("imported_from"))
        source = plan["keep_from"]
        print(f"plan: {len(plan['builds'])} builds, {len(plan['kept'])} kept from an earlier run"
              f"{f' ({imported} imported from {source})' if imported else ''}, "
              f"{len(plan['shared_trees'])} shared trees, {plan['jobs_per_slot']} jobs per slot")
        for k in plan["kept"]:
            eq = k["definition"].get("recipe_equivalent")
            if eq:
                print(f"  {k['id']}: recipe commit {eq['manifest'][:8]} in the manifest, {eq['built'][:8]} built it; "
                      f"{', '.join(eq['paths'])} are the same at both")
        return 0
    if args.command == "import":
        plan = load_json(args.plan)
        errors = import_kept(plan)
        for e in errors:
            print(f"FAIL {e}")
        if errors:
            return 1
        # The new stamps changed the digests of the kept entries: the run reads them from the plan.
        write_json(args.plan, plan)
        for k in plan["kept"]:
            if k["definition"].get("restamp"):
                r = k["definition"]["restamp"]
                print(f"  restamped {k['id']}: {r['from']} -> {r['to']}")
        return 0
    if args.command == "gates":
        result = run_gates(load_json(args.plan), load_json(args.recipe_params), args.allow_unpushed)
        write_json(args.write, result)
        for gate in result["gates"]:
            print(f"gate {gate['name']}: {gate['status']}")
            for line in gate["lines"]:
                print(f"  {line}")
        return 0 if result["status"] == "PASS" else 1
    if args.command == "collect":
        job = load_json(args.job)
        result, errors = collect(job)
        result["errors"] = errors
        write_json(Path(job["log_dir"]) / "collect.json", result)
        for e in errors:
            print(f"FAIL {e}")
        for o in result["outputs"]:
            pdb = o.get("pdb") or {}
            print(f"  {o['sha256'][:8]} {o['size']:>10} {o['path']} ({o['flavour']})"
                  f"{'  pdb ' + pdb['file'] if pdb.get('file') else ''}")
        return 1 if errors else 0
    if args.command == "rows":
        plan, report = load_json(args.plan), load_json(args.report)
        # A carried build (an earlier build of a row that this run did not build) gives no rows: the run that built
        # it gave them.
        results = {b["id"]: b for b in report.get("builds", []) if b.get("status") == "ok" and not b.get("carried")}
        rows, build_artifacts, details, notes = make_rows(plan, results)
        doc = {"tool": "build-release-set", "release": plan["release"], "version": plan["version"], "files": rows,
               "artifacts": details, "notes": notes}
        if build_artifacts:
            doc["build_artifacts"] = build_artifacts
        failed = 0
        if args.compare:
            doc["compare"], failed = compare_rows(details, args.compare)
            for c in doc["compare"]:
                tag = "OK  " if c["ok"] else "FAIL"
                print(f"{tag} {c['status']:<12} {c['sha256'][:8]} {c['path']} ({c['flavour']}, row {c['row']}"
                      f"{', claims a deterministic build' if c['claimed'] else ''}"
                      f"{', registered ' + c['registered'][:8] if c['registered'] and c['status'] == 'differs' else ''})")
            print(f"compare: {sum(c['ok'] for c in doc['compare'])} of {len(doc['compare'])} rows ok, {failed} fail")
        write_json(args.write, doc)
        if args.merge:
            write_json(args.merged, merge_rows(rows, args.merge, build_artifacts=build_artifacts))
            print(f"merged {len(rows)} rows into a copy of {args.merge}: {args.merged}")
        for n in notes:
            print(f"  note: {n}")
        return 1 if failed else 0
    return 2


if __name__ == "__main__":
    sys.exit(main())
