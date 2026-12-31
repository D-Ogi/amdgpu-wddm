# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Check driver/families.json against every release INF, device_profile.h, and shipping tools.

Enforces P007 section 12:
  1. driver/families.json is the single declarative source of truth for supported GPU families,
     PCI IDs, INF ownership, and positive board-feature eligibility.
  2. Each release INF's [Manufacturer] -> Models sections contain strictly and exactly the PCI IDs
     declared as status == "release" for that INF (no unlisted, duplicate, or lab-only PCI IDs),
     and match the declared service name, display ClassGuid, and model tokens.
  3. Every release PCI ID in driver/families.json has a matching row with a non-zero GC IP version
     in driver/kmd/device_profile.h.
  4. No hardcoded family GPU or audio PCI device ID literals remain in the shipping packagecheck,
     installer, Control App, or Setup App source files (they must read driver/families.json).
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "packagecheck"))
try:
    from family_functions import function_errors
finally:
    sys.path.pop(0)

TOOL_FILES_EXPLICIT = (
    "tools/packagecheck/packagecheck.py",
    "tools/packagecheck/family_functions.py",
    "tools/release/installer/common.ps1",
    "tools/release/installer/diagnostics.ps1",
    "tools/release/installer/efi-stage.ps1",
    "tools/release/installer/families.ps1",
    "tools/release/installer/install.ps1",
    "tools/release/installer/start-confirm.ps1",
    "tools/release/installer/tpm-servicer.ps1",
    "tools/release/installer/uninstall.ps1",
)
TOOL_GLOB_DIRS = (
    ("tools/win/amdgpu_wddm_control/src", "*.cs"),
    ("tools/win/amdgpu_wddm_setup/src", "*.cs"),
)

VALID_STATUSES = {"release", "lab-only"}
HEX2_RE = re.compile(r"^[0-9A-F]{2}$")
HEX4_RE = re.compile(r"^[0-9A-F]{4}$")
HEX8_RE = re.compile(r"^[0-9A-F]{8}$")
HWID_RE = re.compile(
    r"PCI\\VEN_([0-9A-Fa-f]{4})&DEV_([0-9A-Fa-f]{4})(?:&SUBSYS_([0-9A-Fa-f]{8})&REV_([0-9A-Fa-f]{2}))?",
    re.IGNORECASE,
)
ZERO_INT_RE = re.compile(r"^(?:0|0x0+)[uUlL]*$", re.IGNORECASE)
IP_VERSION_RE = re.compile(r"^BC250_IP_VERSION\s*\(\s*([^,]+),\s*([^,]+),\s*([^)]+)\)$")


def _fmt_hwid_tuple(hwid: tuple[str, str, str, str]) -> str:
    ven, dev, sub, rev = hwid
    return f"{ven}:{dev}:{sub}:{rev}" if sub else f"{ven}:{dev}"


def _is_nonempty_str(value: object) -> bool:
    return isinstance(value, str) and len(value.strip()) > 0


def _split_c_fields(text: str) -> list[str]:
    """Split a C struct initializer body on top-level commas, respecting () and string literals."""
    fields: list[str] = []
    buf: list[str] = []
    depth = 0
    in_str = False
    escaped = False
    for ch in text:
        if in_str:
            buf.append(ch)
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
            buf.append(ch)
        elif ch == "(":
            depth += 1
            buf.append(ch)
        elif ch == ")":
            depth = max(0, depth - 1)
            buf.append(ch)
        elif ch == "," and depth == 0:
            tok = "".join(buf).strip()
            if tok:
                fields.append(tok)
            buf = []
        else:
            buf.append(ch)
    tail = "".join(buf).strip()
    if tail:
        fields.append(tail)
    return fields


def _gc_token_is_nonzero(tok: str) -> bool:
    t = tok.strip()
    if not t or ZERO_INT_RE.fullmatch(t):
        return False
    m = IP_VERSION_RE.fullmatch(t)
    if m:
        parts = [p.strip() for p in m.groups()]
        if all(ZERO_INT_RE.fullmatch(p) for p in parts):
            return False
        return True
    return True


def load_manifest(path: Path) -> tuple[dict | None, list[str]]:
    errors: list[str] = []
    if not path.is_file():
        return None, [f"missing manifest: {path}"]
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        return None, [f"invalid JSON in {path}: {exc}"]

    if not isinstance(data, dict):
        return None, [f"{path}: root must be a JSON object"]
    schema = data.get("schema")
    if isinstance(schema, bool) or not isinstance(schema, int) or schema != 1:
        errors.append(f"{path}: schema must be integer 1, got {schema!r}")
    if not _is_nonempty_str(data.get("service")):
        errors.append(f"{path}: service must be a non-empty string")
    guid = data.get("display_class_guid")
    if not _is_nonempty_str(guid) or not str(guid).startswith("{") or not str(guid).endswith("}"):
        errors.append(f"{path}: display_class_guid must be a braced GUID string")

    families = data.get("families")
    if not isinstance(families, list) or not families:
        errors.append(f"{path}: families must be a non-empty list")
        return data, errors

    seen_family_ids: set[str] = set()
    seen_pci: set[tuple[str, str, str, str]] = set()
    for idx, fam in enumerate(families):
        if not isinstance(fam, dict):
            errors.append(f"{path}: families[{idx}] must be an object")
            continue
        fid = fam.get("id")
        if not _is_nonempty_str(fid):
            errors.append(f"{path}: families[{idx}].id must be a non-empty string")
        elif fid in seen_family_ids:
            errors.append(f"{path}: duplicate family id {fid!r}")
        else:
            seen_family_ids.add(fid)

        status = fam.get("status")
        if status not in VALID_STATUSES:
            errors.append(f"{path}: family {fid!r} invalid status {status!r}")
        inf_rel = fam.get("inf")
        if not _is_nonempty_str(inf_rel) or not str(inf_rel).lower().endswith(".inf"):
            errors.append(f"{path}: family {fid!r} invalid inf path {inf_rel!r}")
        board_provider = fam.get("board_provider")
        if not _is_nonempty_str(board_provider):
            errors.append(f"{path}: family {fid!r} board_provider must be a non-empty string")
        board_smbios = fam.get("board_smbios")

        pci_ids = fam.get("pci_ids")
        if not isinstance(pci_ids, list) or not pci_ids:
            errors.append(f"{path}: family {fid!r} pci_ids must be a non-empty list")
            continue
        for pidx, entry in enumerate(pci_ids):
            if not isinstance(entry, dict):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}] must be an object")
                continue
            ven = entry.get("vendor")
            dev = entry.get("device")
            if not isinstance(ven, str) or not HEX4_RE.match(ven):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].vendor invalid: {ven!r}")
                continue
            if not isinstance(dev, str) or not HEX4_RE.match(dev):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].device invalid: {dev!r}")
                continue
            sub = entry.get("subsystem")
            rev = entry.get("revision")
            if (sub is None) != (rev is None):
                errors.append(
                    f"{path}: family {fid!r} pci_ids[{pidx}] must declare both subsystem and revision or neither"
                )
                continue
            sub_norm = ""
            rev_norm = ""
            if sub is not None:
                if not isinstance(sub, str) or not HEX8_RE.match(sub):
                    errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].subsystem invalid: {sub!r}")
                    continue
                if not isinstance(rev, str) or not HEX2_RE.match(rev):
                    errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].revision invalid: {rev!r}")
                    continue
                sub_norm = sub.upper()
                rev_norm = rev.upper()
            hwid_key = (ven.upper(), dev.upper(), sub_norm, rev_norm)
            if hwid_key in seen_pci:
                errors.append(f"{path}: duplicate PCI ID {_fmt_hwid_tuple(hwid_key)}")
            seen_pci.add(hwid_key)
            audio = entry.get("audio_device")
            if audio is not None and (not isinstance(audio, str) or not HEX4_RE.match(audio)):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].audio_device invalid: {audio!r}")
            model = entry.get("model")
            if model is not None and not _is_nonempty_str(model):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].model must be a non-empty string")
            bf = entry.get("board_features")
            if not isinstance(bf, bool):
                errors.append(f"{path}: family {fid!r} pci_ids[{pidx}].board_features must be boolean")
            elif bf:
                if board_provider == "none":
                    errors.append(
                        f"{path}: family {fid!r} PCI {ven}:{dev} sets board_features=true with board_provider='none'"
                    )
                if (
                    not isinstance(board_smbios, dict)
                    or not _is_nonempty_str(board_smbios.get("manufacturer"))
                    or not _is_nonempty_str(board_smbios.get("product"))
                ):
                    errors.append(
                        f"{path}: family {fid!r} PCI {ven}:{dev} sets board_features=true without board_smbios manufacturer/product"
                    )
                else:
                    subsys = board_smbios.get("subsystem")
                    if subsys is not None and (not isinstance(subsys, str) or not HEX8_RE.match(subsys)):
                        errors.append(
                            f"{path}: family {fid!r} board_smbios.subsystem must be 8 uppercase hex chars, got {subsys!r}"
                        )
                    bvend = board_smbios.get("bios_vendor")
                    if bvend is not None and not _is_nonempty_str(bvend):
                        errors.append(f"{path}: family {fid!r} board_smbios.bios_vendor must be non-empty string")
                    bvers = board_smbios.get("bios_versions")
                    if bvers is not None and (
                        not isinstance(bvers, list) or not bvers or not all(_is_nonempty_str(v) for v in bvers)
                    ):
                        errors.append(f"{path}: family {fid!r} board_smbios.bios_versions must be a non-empty string list")

    return data, errors


def parse_inf_details(inf_path: Path) -> tuple[dict, list[str]]:
    """Parse an INF following [Manufacturer] -> models sections, plus ClassGuid and AddService."""
    empty = {"hwids": [], "models_by_hwid": {}, "class_guid": None, "services": set()}
    if not inf_path.is_file():
        return empty, [f"missing INF: {inf_path}"]

    sections: dict[str, list[tuple[int, str, str]]] = {}
    current: str | None = None
    for lineno, raw in enumerate(inf_path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        line = raw.split(";", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            current = line[1:-1].strip().lower()
            sections.setdefault(current, [])
            continue
        if current is None or "=" not in line:
            continue
        lhs, rhs = line.split("=", 1)
        sections[current].append((lineno, lhs.strip(), rhs.strip()))

    errors: list[str] = []
    class_guid = None
    for _ln, k, v in sections.get("version", []):
        if k.lower() == "classguid":
            class_guid = v.strip().strip('"')
            break

    # Follow [Manufacturer] to resolve exact models sections.
    models_sections: list[str] = []
    for _ln, _k, rhs in sections.get("manufacturer", []):
        parts = [p.strip() for p in rhs.split(",") if p.strip()]
        if not parts:
            continue
        base = parts[0].lower()
        for dec in parts[1:]:
            cand = f"{base}.{dec.lower()}"
            if cand in sections and cand not in models_sections:
                models_sections.append(cand)
        if base in sections and base not in models_sections:
            models_sections.append(base)
    if not models_sections:
        errors.append(f"{inf_path}: [Manufacturer] names no models section present in this INF")

    hwids: list[tuple[str, str, str, str]] = []
    models_by_hwid: dict[tuple[str, str, str, str], str] = {}
    install_bases: set[str] = set()
    for sec in models_sections:
        for lineno, lhs, rhs in sections.get(sec, []):
            parts = [p.strip() for p in rhs.split(",")]
            if len(parts) < 2:
                errors.append(f"{inf_path}:{lineno}: [{sec}] entry missing hardware ID")
                continue
            install_bases.add(parts[0].lower())
            model_tok = lhs.strip().strip("%")
            for hwid in parts[1:]:
                m = HWID_RE.fullmatch(hwid)
                if not m:
                    errors.append(f"{inf_path}:{lineno}: unsupported hardware ID form {hwid!r}")
                    continue
                key = (
                    m.group(1).upper(),
                    m.group(2).upper(),
                    (m.group(3) or "").upper(),
                    (m.group(4) or "").upper(),
                )
                hwids.append(key)
                models_by_hwid[key] = model_tok

    services: set[str] = set()
    for sec_name, entries in sections.items():
        if not sec_name.endswith(".services"):
            continue
        prefix = sec_name[: -len(".services")]
        if any(prefix == b or prefix.startswith(b + ".") for b in install_bases):
            for _ln, k, rhs in entries:
                if k.lower() == "addservice":
                    svc = rhs.split(",", 1)[0].strip()
                    if svc:
                        services.add(svc)

    return {
        "hwids": hwids,
        "models_by_hwid": models_by_hwid,
        "class_guid": class_guid,
        "services": services,
    }, errors


def parse_inf_models(inf_path: Path) -> tuple[list[tuple[str, str, str, str]], list[str]]:
    details, errors = parse_inf_details(inf_path)
    return details["hwids"], errors


def parse_device_profiles(header_path: Path) -> tuple[
    dict[tuple[str, str], bool], dict[tuple[str, str], set[bool]], list[str]
]:
    """Return release GC availability and board eligibility across all profile variants."""
    if not header_path.is_file():
        return {}, {}, [f"missing device profile header: {header_path}"]
    text = header_path.read_text(encoding="utf-8", errors="replace")
    m = re.search(r"g_Bc250DeviceProfiles\s*\[\s*\]\s*=\s*\{(.*?)\n\};", text, re.DOTALL)
    if not m:
        return {}, {}, [f"{header_path}: could not locate g_Bc250DeviceProfiles[]"]
    body = m.group(1)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.DOTALL)
    body = re.sub(r"//[^\n]*", "", body)
    # Strip #ifdef AMDGPU_WDDM_LAB_FLAVOUR ... #elif/#else/#endif arms with a preprocessor
    # stack so release manifest checks never mistake a lab-only row for a release profile row.
    filtered_lines: list[str] = []
    # Each stack entry is [is_lab_guard, emit_this_arm].
    pp_stack: list[list[bool]] = []
    lab_if_re = re.compile(
        r"^#\s*(?:ifdef\s+AMDGPU_WDDM_LAB_FLAVOUR\b|if\s+defined(?:\s*\(\s*AMDGPU_WDDM_LAB_FLAVOUR\s*\)|\s+AMDGPU_WDDM_LAB_FLAVOUR\b))"
    )
    lab_ifndef_re = re.compile(
        r"^#\s*(?:ifndef\s+AMDGPU_WDDM_LAB_FLAVOUR\b|if\s+!\s*defined(?:\s*\(\s*AMDGPU_WDDM_LAB_FLAVOUR\s*\)|\s+AMDGPU_WDDM_LAB_FLAVOUR\b))"
    )
    for line in body.splitlines():
        stripped = line.strip()
        if lab_if_re.match(stripped):
            pp_stack.append([True, False])
            continue
        if lab_ifndef_re.match(stripped):
            pp_stack.append([True, True])
            continue
        if re.match(r"^#\s*if(?:def|ndef)?\b", stripped):
            pp_stack.append([False, True])
            continue
        if re.match(r"^#\s*elif\b", stripped):
            if pp_stack and pp_stack[-1][0]:
                # Release view: #elif after #ifdef LAB is active unless it is itself a LAB guard.
                is_lab_elif = bool(re.search(r"\bdefined(?:\s*\(\s*AMDGPU_WDDM_LAB_FLAVOUR\s*\)|\s+AMDGPU_WDDM_LAB_FLAVOUR\b)", stripped))
                pp_stack[-1][1] = not is_lab_elif
            continue
        if re.match(r"^#\s*else\b", stripped):
            if pp_stack and pp_stack[-1][0]:
                pp_stack[-1][1] = not pp_stack[-1][1]
            continue
        if re.match(r"^#\s*endif\b", stripped):
            if pp_stack:
                pp_stack.pop()
            continue
        if all(arm[1] for arm in pp_stack):
            filtered_lines.append(line)
    release_gc = {pair: _gc_token_is_nonzero(fields[4]) for pair, fields in _profile_rows("\n".join(filtered_lines))}
    # One PCI ID can have different rows in different lab builds. Check PlatformKind
    # in every row, including inventory-only rows with a zero GC version.
    eligibility: dict[tuple[str, str], set[bool]] = {}
    for pair, fields in _profile_rows(body):
        eligibility.setdefault(pair, set()).add(len(fields) > 12 and fields[12] == "BC250_PLATFORM_BC250")
    return release_gc, eligibility, []


def _profile_rows(body: str):
    for row_match in re.finditer(r"\{([^{}]+)\}", body):
        fields = _split_c_fields(row_match.group(1))
        if len(fields) < 5:
            continue
        vendor_tok = fields[0]
        if vendor_tok == "BC250_PCI_VENDOR_AMD":
            ven = "1002"
        else:
            vm = re.fullmatch(r"0x([0-9A-Fa-f]{4})[uUlL]*", vendor_tok)
            if not vm:
                continue
            ven = vm.group(1).upper()
        dm = re.fullmatch(r"0x([0-9A-Fa-f]{4})[uUlL]*", fields[1])
        if not dm:
            continue
        dev = dm.group(1).upper()
        yield (ven, dev), fields


def _collect_tool_files(root: Path) -> list[str]:
    files: list[str] = list(TOOL_FILES_EXPLICIT)
    seen = set(files)
    for rel_dir, pattern in TOOL_GLOB_DIRS:
        base = root / rel_dir
        if base.is_dir():
            for p in sorted(base.glob(pattern)):
                rel = p.relative_to(root).as_posix()
                if rel not in seen:
                    seen.add(rel)
                    files.append(rel)
    return files


def _build_hardcoded_pci_regex(data: dict) -> re.Pattern[str] | None:
    dev_ids: set[str] = set()
    for fam in data.get("families", []):
        for entry in fam.get("pci_ids", []):
            dev = entry.get("device")
            if isinstance(dev, str) and HEX4_RE.match(dev):
                dev_ids.add(dev.upper())
            aud = entry.get("audio_device")
            if isinstance(aud, str) and HEX4_RE.match(aud):
                dev_ids.add(aud.upper())
    if not dev_ids:
        return None
    alt = "|".join(sorted(dev_ids))
    return re.compile(rf"(?<![0-9A-Fa-f])(0x|DEV_)?(?:{alt})(?![0-9A-Fa-f])", re.IGNORECASE)


def check_repo(root: Path, check_hardcoded: bool = True, board_caps: Path | None = None) -> list[str]:
    manifest_path = root / "driver" / "families.json"
    data, errors = load_manifest(manifest_path)
    if data is None or errors:
        return errors

    # The provider host test passes the binary reply produced by BoardProviderCaps.
    try:
        reply = board_caps.read_bytes() if board_caps is not None else None
        errors.extend(f"{manifest_path}: {e}" for e in function_errors(data["families"], reply))
    except (OSError, ValueError) as exc:
        errors.append(f"{manifest_path}: cannot compare functions: {exc}")

    # 1. Every release INF matches its declared release PCI IDs, service, ClassGuid, and models.
    release_by_inf: dict[str, list[dict]] = {}
    all_release: list[tuple[str, str]] = []
    for fam in data["families"]:
        if fam["status"] == "release":
            for entry in fam["pci_ids"]:
                pair = (entry["vendor"].upper(), entry["device"].upper())
                all_release.append(pair)
                release_by_inf.setdefault(fam["inf"], []).append(entry)

    if not release_by_inf:
        errors.append(f"{manifest_path}: no release families declared")

    expected_service = str(data["service"]).lower()
    expected_guid = str(data["display_class_guid"]).lower()
    for inf_rel, entries in sorted(release_by_inf.items()):
        expected_keys = [
            (
                e["vendor"].upper(),
                e["device"].upper(),
                (e.get("subsystem") or "").upper(),
                (e.get("revision") or "").upper(),
            )
            for e in entries
        ]
        details, inf_errors = parse_inf_details(root / inf_rel)
        errors.extend(inf_errors)
        inf_hwids: list[tuple[str, str, str, str]] = details["hwids"]
        seen_in_inf: set[tuple[str, str, str, str]] = set()
        dups: set[tuple[str, str, str, str]] = set()
        for key in inf_hwids:
            if key in seen_in_inf:
                dups.add(key)
            seen_in_inf.add(key)
        if dups:
            errors.append(
                f"{inf_rel}: duplicate PCI ID(s) in INF: " + ", ".join(_fmt_hwid_tuple(k) for k in sorted(dups))
            )
        if set(inf_hwids) != set(expected_keys):
            extra = sorted(set(inf_hwids) - set(expected_keys))
            missing = sorted(set(expected_keys) - set(inf_hwids))
            if extra:
                errors.append(
                    f"{inf_rel}: unlisted or non-release PCI ID(s) in release INF: "
                    + ", ".join(_fmt_hwid_tuple(k) for k in extra)
                )
            if missing:
                errors.append(
                    f"{inf_rel}: missing declared release PCI ID(s) from INF: "
                    + ", ".join(_fmt_hwid_tuple(k) for k in missing)
                )
        if details["class_guid"] is not None and details["class_guid"].lower() != expected_guid:
            errors.append(
                f"{inf_rel}: ClassGuid {details['class_guid']!r} disagrees with manifest {data['display_class_guid']!r}"
            )
        if details["services"] and expected_service not in {s.lower() for s in details["services"]}:
            errors.append(
                f"{inf_rel}: AddService {sorted(details['services'])!r} disagrees with manifest service {data['service']!r}"
            )
        for e in entries:
            want_model = e.get("model")
            key = (
                e["vendor"].upper(),
                e["device"].upper(),
                (e.get("subsystem") or "").upper(),
                (e.get("revision") or "").upper(),
            )
            if want_model and key in details["models_by_hwid"] and details["models_by_hwid"][key] != want_model:
                errors.append(
                    f"{inf_rel}: PCI {_fmt_hwid_tuple(key)} model token {details['models_by_hwid'][key]!r} "
                    f"disagrees with manifest {want_model!r}"
                )

    # 2. Every release PCI ID exists in device_profile.h with a non-zero GC IP version.
    release_gc, eligibility, prof_errors = parse_device_profiles(root / "driver" / "kmd" / "device_profile.h")
    errors.extend(prof_errors)
    for pair in all_release:
        if pair not in release_gc:
            errors.append(f"driver/kmd/device_profile.h: missing profile row for release PCI {pair[0]}:{pair[1]}")
        elif not release_gc[pair]:
            errors.append(f"driver/kmd/device_profile.h: release PCI {pair[0]}:{pair[1]} has GcVersion == 0")

    for fam in data["families"]:
        for entry in fam["pci_ids"]:
            pair = (entry["vendor"], entry["device"])
            if eligibility.get(pair, {False}) != {entry["board_features"]}:
                errors.append(f"{manifest_path}: {pair[0]}:{pair[1]} board_features disagrees with device_profile.h")

    # 3. No hardcoded family GPU or audio PCI device ID literals in shipping tool files.
    if check_hardcoded:
        hardcoded_re = _build_hardcoded_pci_regex(data)
        if hardcoded_re is not None:
            for rel in _collect_tool_files(root):
                p = root / rel
                if not p.is_file():
                    errors.append(f"missing tool file for hardcoded-PCI check: {rel}")
                    continue
                for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                    m = hardcoded_re.search(line)
                    if m:
                        errors.append(
                            f"{rel}:{lineno}: hardcoded PCI device ID literal {m.group(0)!r} "
                            "(must read driver/families.json)"
                        )

    return errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--skip-hardcoded-check", action="store_true")
    ap.add_argument("--board-caps", type=Path, help="active ABI 5 reply from the board provider host test")
    args = ap.parse_args(argv)
    errors = check_repo(args.root, check_hardcoded=not args.skip_hardcoded_check, board_caps=args.board_caps)
    if errors:
        for e in errors:
            print(f"FAIL: {e}", file=sys.stderr)
        print(f"family_manifest_check: {len(errors)} error(s)", file=sys.stderr)
        return 1
    print("family_manifest_check: PASS (0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
