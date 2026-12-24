# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Byte-compatible Nagi Windows 11 USB layout planner and stager.

Produces the EXACT partition policy, UEFI boot files, bc250-stage.cfg (USB & NVMe),
bc250-stage.json, autounattend.xml, winpe-launch.cmd, nagi-usb.json manifest, and
staged directory layout expected by tools/win/nagi-usb/New-NagiUsb.ps1, NagiUsb.cs,
EfiStage.cs, and nagi-winpe.exe.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from typing import Callable, Dict, List, Optional, Tuple
import zipfile

from .iso_inspect import (
    CKS_HOME_REFUSAL_MESSAGE,
    EditionInfo,
    IsoInfo,
    evaluate_edition,
    extract_esl_thumbprints,
    parse_build_number,
    sha256_bytes,
    sha256_file,
    verify_bootloader_trusted_by_db,
)
from .usb_devices import (
    GIB,
    UsbDiskInfo,
    validate_target_disk,
)

# Exact constants matching NagiUsbConstants & EfiStageConstants.
USB_VOLUME_LABEL = "NAGI_WIN11"
MBR_FAT32_LBA_TYPE = 0x0C
FAT32_MAX_FILE_BYTES = 4294967295
SWM_SPLIT_CHUNK_MB = 3800
MIN_DBX_ESL_BYTES = 76
DEFAULT_CKS_POLICY_FILENAME = "{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip"

USB_PAYLOAD_REL_DIR = "nagi-usb"
USB_EFI_PAYLOAD_REL_DIR = "nagi-usb/efi"
USB_DRIVER_SETUP_REL_DIR = "nagi-usb/amdgpu-wddm-setup"
USB_MANIFEST_FILENAME = "nagi-usb.json"
USB_WINPE_EXE_FILENAME = "nagi-winpe.exe"
USB_WINPE_LAUNCHER_FILENAME = "winpe-launch.cmd"
AUTOUNATTEND_FILENAME = "autounattend.xml"

STAGE_FILENAME = "bc250-stage.efi"
STAGE_CFG_FILENAME = "bc250-stage.cfg"
STAGE_META_FILENAME = "bc250-stage.json"
PK_ESL_FILENAME = "pk.esl"
KEK_ESL_FILENAME = "kek.esl"
DB_ESL_FILENAME = "db.esl"
DBX_ESL_FILENAME = "dbx.esl"
# The additional terms of the loader and of the TPM module travel with every copy of the
# loader, so this wizard puts the file beside it and reads the bytes first. The kit carries
# the file and is the one source of it (EfiStage.TermsFileInKit parity). The hash is of the
# text with LF line endings, and tools/quality/licence_tags.py keeps the line in step with
# LICENSE-EFI-TPM.md of the repository.
TERMS_FILENAME = "LICENSE-EFI-TPM.md"
TERMS_SHA256 = "f9d2f1556e84698bb55998ecaf16811f1ff3c6622fec6ebd3b5d90ad5538ac58"
# The table of the package: a reader of the stick sees what is on it and under which terms.
CONTENTS_FILENAME = "CONTENTS.md"

NVME_STAGE_LOAD_OPTIONS = "acpi.ssdt.tpm=1 sb.mode=enforce sb.windows=1"

_CKS_POLICY_NAME_RE = re.compile(
    r"^\{[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\}\.cip$"
)

ProgressCallback = Callable[[int, str, str], None]


@dataclass
class EfiStagePayload:
    version: str = "unknown"
    stage_file_path: Optional[str] = None
    pk_esl_path: Optional[str] = None
    kek_esl_path: Optional[str] = None
    db_esl_path: Optional[str] = None
    dbx_esl_path: Optional[str] = None
    cks_policy_path: Optional[str] = None
    cks_policy_filename: Optional[str] = None
    # The additional terms of the loader and of the TPM module (EfiStage.TermsFileInKit parity).
    terms_file_path: Optional[str] = None


@dataclass
class ResolvedReleaseAssets:
    efi_kit_dir: Optional[str] = None
    driver_package_dir: Optional[str] = None
    winpe_exe_path: Optional[str] = None
    winpe_launcher_path: Optional[str] = None
    version: str = "unknown"


@dataclass
class BuildPlan:
    ok: bool = False
    refusal_code: Optional[str] = None
    refusal: Optional[str] = None
    disk: Optional[UsbDiskInfo] = None
    fat32_partition_bytes: int = 0
    use_maximum_size: bool = False
    format_partition_bytes: int = 0
    image_copy_mode: str = "None"  # "None", "DirectCopy", "SplitWim", "ExportAndSplitEsd", "CopySplitSwm"
    split_chunk_mb: int = SWM_SPLIT_CHUNK_MB
    usb_stage_cfg_text: str = ""
    nvme_stage_cfg_text: str = ""
    nvme_stage_metadata_json: str = ""
    autounattend_xml: str = ""
    manifest_json: str = ""
    cks_policy_filename: str = ""
    supported_editions: List[EditionInfo] = field(default_factory=list)
    refused_editions: List[EditionInfo] = field(default_factory=list)
    steps: List[str] = field(default_factory=list)


def is_valid_cks_policy_filename(name: Optional[str]) -> bool:
    return bool(name) and bool(_CKS_POLICY_NAME_RE.match(name))


def _json_escape(value: Optional[str]) -> str:
    if value is None:
        return ""
    return value.replace("\\", "\\\\").replace('"', '\\"').replace("\r", "").replace("\n", "\\n")


def build_usb_stage_cfg_text() -> str:
    """Exact USB bc250-stage.cfg matching NagiUsbPlanner.BuildUsbStageCfgText() (ASCII, LF)."""
    return (
        "sb=1\n"
        "sb.mode=enforce\n"
        "sb.windows=1\n"
        "tpm=0\n"
        "unlock=0\n"
        "acpi=1\n"
        "iommu=1\n"
        "log=1\n"
        "ui.splash=1\n"
        "ui.timeout_ms=1500\n"
        "ui.holiday=0\n"
        "ui.mascot=1\n"
    )


def build_nvme_stage_cfg_text() -> str:
    """Exact NVMe bc250-stage.cfg matching NagiUsbPlanner.BuildNvmeStageCfgText() (ASCII, LF)."""
    return (
        "sb=1\n"
        "sb.mode=enforce\n"
        "sb.windows=1\n"
        "tpm=1\n"
        "unlock=1\n"
        "acpi=1\n"
        "iommu=1\n"
        "log=1\n"
        "ui.splash=1\n"
        "ui.timeout_ms=4000\n"
        "ui.holiday=0\n"
        "ui.mascot=1\n"
    )


def build_nvme_stage_metadata_json(
    version: Optional[str],
    stage_sha256: str,
    db_sha256: str,
    dbx_sha256: str,
    cks_policy_filename: Optional[str],
    updated_utc: Optional[datetime] = None,
) -> str:
    """Exact bc250-stage.json matching EfiStage.BuildMetadataJson(..., 'gpt-nvme', ...)."""
    now = updated_utc if updated_utc is not None else datetime.now(timezone.utc)
    ts = now.astimezone(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    cks = cks_policy_filename if is_valid_cks_policy_filename(cks_policy_filename) else ""
    lines = [
        "{",
        '  "schema": 1,',
        f'  "version": "{_json_escape(version or "unknown")}",',
        f'  "stage_sha256": "{_json_escape(stage_sha256)}",',
        f'  "db_sha256": "{_json_escape(db_sha256)}",',
        f'  "dbx_sha256": "{_json_escape(dbx_sha256)}",',
        '  "media_route": "gpt-nvme",',
        f'  "load_options": "{_json_escape(NVME_STAGE_LOAD_OPTIONS)}",',
        f'  "cks_policy": "{_json_escape(cks)}",',
        f'  "updated_utc": "{ts}"',
        "}",
    ]
    return "\n".join(lines) + "\n"


def build_autounattend_xml() -> str:
    """Byte-identical autounattend.xml matching NagiUsbPlanner.BuildAutounattendXml() (CRLF, UTF-8)."""
    return (
        '<?xml version="1.0" encoding="utf-8"?>\r\n'
        '<unattend xmlns="urn:schemas-microsoft-com:unattend">\r\n'
        '  <settings pass="windowsPE">\r\n'
        '    <component name="Microsoft-Windows-Setup" processorArchitecture="amd64" '
        'publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS" '
        'xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State">\r\n'
        "      <RunSynchronous>\r\n"
        '        <RunSynchronousCommand wcm:action="add">\r\n'
        "          <Order>1</Order>\r\n"
        "          <Description>Nagi WinPE Deployer</Description>\r\n"
        "          <Path>cmd.exe /c for %d in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) "
        "do @if exist %d:\\nagi-usb\\winpe-launch.cmd "
        "(call %d:\\nagi-usb\\winpe-launch.cmd %d: &amp; exit /b)</Path>\r\n"
        "        </RunSynchronousCommand>\r\n"
        "      </RunSynchronous>\r\n"
        "    </component>\r\n"
        "  </settings>\r\n"
        "</unattend>\r\n"
    )


def build_winpe_launch_cmd() -> str:
    """Byte-identical winpe-launch.cmd matching tools/win/nagi-usb/winpe/winpe-launch.cmd (CRLF)."""
    lines = [
        # The file of the repository carries the licensor and the identifier, and so does the copy
        # that this wizard writes: the two must stay the same file, byte for byte.
        "@rem Copyright (c) 2026 D-Ogi",
        "@rem SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0",
        "@echo off",
        "setlocal",
        'set "USB=%~1"',
        'if "%USB%"=="" set "USB=%~d0"',
        "echo Starting Nagi WinPE Deployer from %USB%\\nagi-usb\\nagi-winpe.exe ...",
        'if not exist "%USB%\\nagi-usb\\nagi-winpe.exe" (',
        "    echo ERROR: %USB%\\nagi-usb\\nagi-winpe.exe not found.",
        "    pause",
        "    exit /b 1",
        ")",
        '"%USB%\\nagi-usb\\nagi-winpe.exe" --usb "%USB%" %2 %3 %4 %5 %6 %7 %8 %9',
        'set "RC=%ERRORLEVEL%"',
        'if not "%RC%"=="0" (',
        "    echo.",
        "    echo Nagi WinPE Deployer exited with code %RC%.",
        '    echo %* | find /i "--unattended" >nul 2>&1',
        "    if errorlevel 1 pause",
        ")",
        "exit /b %RC%",
    ]
    return "\r\n".join(lines) + "\r\n"


def build_manifest_json(
    payload: EfiStagePayload,
    nvme_stage_cfg_text: str,
    nvme_stage_meta_json: str,
) -> str:
    """Exact nagi-usb.json matching NagiUsbPlanner.BuildManifestJson() and nagi-winpe-core.c."""
    assert payload.stage_file_path and payload.pk_esl_path and payload.kek_esl_path
    assert payload.db_esl_path and payload.dbx_esl_path and payload.cks_policy_path
    assert payload.terms_file_path

    cks_name = payload.cks_policy_filename or os.path.basename(payload.cks_policy_path)
    cfg_bytes = (nvme_stage_cfg_text or "").encode("ascii")
    meta_bytes = (nvme_stage_meta_json or "").encode("utf-8")

    entries: List[Tuple[str, str, int]] = [
        (STAGE_FILENAME, sha256_file(payload.stage_file_path), os.path.getsize(payload.stage_file_path)),
        (PK_ESL_FILENAME, sha256_file(payload.pk_esl_path), os.path.getsize(payload.pk_esl_path)),
        (KEK_ESL_FILENAME, sha256_file(payload.kek_esl_path), os.path.getsize(payload.kek_esl_path)),
        (DB_ESL_FILENAME, sha256_file(payload.db_esl_path), os.path.getsize(payload.db_esl_path)),
        (DBX_ESL_FILENAME, sha256_file(payload.dbx_esl_path), os.path.getsize(payload.dbx_esl_path)),
        (STAGE_CFG_FILENAME, sha256_bytes(cfg_bytes), len(cfg_bytes)),
        (STAGE_META_FILENAME, sha256_bytes(meta_bytes), len(meta_bytes)),
        (cks_name, sha256_file(payload.cks_policy_path), os.path.getsize(payload.cks_policy_path)),
        # The additional terms of the loader travel with it, so the manifest names them too: the
        # deployer copies every file of the manifest to the ESP and compares it with its record.
        (TERMS_FILENAME, sha256_file(payload.terms_file_path), os.path.getsize(payload.terms_file_path)),
    ]

    lines = [
        "{",
        '  "schema": 1,',
        f'  "version": "{_json_escape(payload.version or "unknown")}",',
        f'  "cks_policy": "{_json_escape(cks_name)}",',
        '  "files": [',
    ]
    for i, (name, digest, size) in enumerate(entries):
        comma = "," if i + 1 < len(entries) else ""
        lines.append(f'    {{"name": "{_json_escape(name)}", "sha256": "{digest}", "bytes": {size}}}{comma}')
    lines.append("  ]")
    lines.append("}")
    return "\n".join(lines) + "\n"


def resolve_kit_version(kit_dir: str, explicit_version: Optional[str] = None) -> str:
    if explicit_version and explicit_version.strip():
        return explicit_version.strip()
    manifest_file = os.path.join(kit_dir, "kit-manifest.json")
    if os.path.isfile(manifest_file):
        try:
            data = json.loads(Path(manifest_file).read_text(encoding="utf-8"))
            ver = str(data.get("version") or "").strip()
            if ver:
                return ver
            created = str(data.get("created_utc") or "").strip()
            if created:
                return f"kit-{created}"
        except (OSError, ValueError):
            pass
    return "unknown"


def load_efi_payload(kit_dir: Optional[str], explicit_version: Optional[str] = None) -> Optional[EfiStagePayload]:
    """Load an EFI stage kit directory (bc250-stage.efi, pk/kek/db/dbx.esl, {GUID}.cip)."""
    if not kit_dir or not os.path.isdir(kit_dir):
        return None
    p = EfiStagePayload(version=resolve_kit_version(kit_dir, explicit_version))

    def _opt(filename: str) -> Optional[str]:
        cand = os.path.join(kit_dir, filename)
        return cand if os.path.isfile(cand) else None

    p.stage_file_path = _opt(STAGE_FILENAME)
    p.terms_file_path = _opt(TERMS_FILENAME)
    p.pk_esl_path = _opt(PK_ESL_FILENAME)
    p.kek_esl_path = _opt(KEK_ESL_FILENAME)
    p.db_esl_path = _opt(DB_ESL_FILENAME)
    p.dbx_esl_path = _opt(DBX_ESL_FILENAME)

    cips = sorted(
        f for f in os.listdir(kit_dir)
        if os.path.isfile(os.path.join(kit_dir, f)) and is_valid_cks_policy_filename(f)
    )
    if len(cips) == 1:
        p.cks_policy_filename = cips[0]
        p.cks_policy_path = os.path.join(kit_dir, cips[0])
    return p


def terms_file_is_the_terms(path: Optional[str]) -> bool:
    """Whether the bytes of a file are the terms themselves (EfiStage.TermsFileIsTheTerms parity).

    A file with the right name and a title alone would leave the reader of a stick without the
    terms. The hash is of the text with LF line endings, so a copy from a checkout on Windows and
    one from a checkout on Linux both pass.
    """
    if not path or not os.path.isfile(path):
        return False
    try:
        raw = Path(path).read_bytes()
    except OSError:
        return False
    return hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() == TERMS_SHA256


def find_package_contents(package_dir: Optional[str]) -> Optional[str]:
    """The table of the driver package, which says what is on the stick and under which terms.

    A package holds it in files/, beside manifest.json, and a folder that somebody unpacked by
    hand can hold it at its own root.
    """
    if not package_dir:
        return None
    for rel in (os.path.join("files", CONTENTS_FILENAME), CONTENTS_FILENAME):
        candidate = os.path.join(package_dir, rel)
        if os.path.isfile(candidate):
            return candidate
    return None


def resolve_contents_source(
    package_dir: Optional[str], kit_dir: Optional[str]
) -> Tuple[Optional[str], Optional[str]]:
    """The table that goes to the root of the stick, and a reason when there is none.

    A reader of a stick sees what is on it and under which terms (ADR 0023). With a driver package
    the table of that package answers for the whole stick; a stick of the kit alone carries the
    table of the kit. The answer comes before the first write, so a stick is never erased for a
    source set that cannot make a complete stick.
    """
    if package_dir:
        found = find_package_contents(package_dir)
        if not found:
            return None, (
                f"the driver package {package_dir} holds no {CONTENTS_FILENAME}: a stick says "
                f"what is on it and under which terms, so the table of the package goes onto it"
            )
        return found, None
    if kit_dir:
        candidate = os.path.join(kit_dir, CONTENTS_FILENAME)
        if os.path.isfile(candidate):
            return candidate, None
        return None, (
            f"the EFI kit {kit_dir} holds no {CONTENTS_FILENAME}: a stick says what is on it and "
            f"under which terms, so the table of the kit goes onto it"
        )
    return None, "no EFI kit and no driver package: a stick needs a table of what is on it"


def validate_efi_payload(payload: Optional[EfiStagePayload]) -> Tuple[bool, Optional[str], Optional[str]]:
    """Validate EFI stage payload (exact NagiUsbPlanner.ValidateEfiPayload parity)."""
    if payload is None:
        return False, "efi-kit-missing", "EFI stage payload is missing"
    required = [
        (payload.stage_file_path, "bc250-stage.efi"),
        (payload.pk_esl_path, "pk.esl"),
        (payload.kek_esl_path, "kek.esl"),
        (payload.db_esl_path, "db.esl"),
        (payload.dbx_esl_path, "dbx.esl"),
    ]
    for fpath, label in required:
        if not fpath or not os.path.isfile(fpath):
            return False, "efi-kit-missing", f"{label} is missing from the EFI kit"

    # Whoever gets a copy of the loader gets its additional terms, so a stick with the loader and
    # without the terms is not written.
    if not payload.terms_file_path or not os.path.isfile(payload.terms_file_path):
        return (
            False,
            "efi-kit-missing",
            f"{TERMS_FILENAME} is not in the EFI kit. The loader goes onto a stick only together "
            f"with its additional terms, which the kit carries beside it",
        )
    if not terms_file_is_the_terms(payload.terms_file_path):
        return (
            False,
            "efi-kit-missing",
            f"{TERMS_FILENAME} does not hold the additional terms of the loader: the bytes of "
            f"{payload.terms_file_path} are not the text that this release carries",
        )

    assert payload.dbx_esl_path and payload.db_esl_path
    if os.path.getsize(payload.dbx_esl_path) < MIN_DBX_ESL_BYTES:
        return (
            False,
            "efi-dbx-invalid",
            "dbx.esl is smaller than 76 bytes (BD-386 non-empty invariant violated)",
        )
    db_bytes = Path(payload.db_esl_path).read_bytes()
    if len(extract_esl_thumbprints(db_bytes)) == 0:
        return False, "efi-db-invalid", "db.esl contains no valid EFI_CERT_X509_GUID certificates"

    if not payload.cks_policy_path or not os.path.isfile(payload.cks_policy_path):
        return False, "efi-cks-missing", "signed Custom Kernel Signers policy (.cip) is missing from the EFI kit"
    cks_name = payload.cks_policy_filename or os.path.basename(payload.cks_policy_path)
    if not is_valid_cks_policy_filename(cks_name):
        return False, "efi-cks-missing", f"invalid CKS policy filename (expected {{GUID}}.cip): {cks_name}"
    return True, None, None


def plan_image_copy(iso: Optional[IsoInfo]) -> Tuple[bool, str, Optional[str]]:
    """Plan FAT32 install image strategy (exact NagiUsbPlanner.PlanImageCopy parity)."""
    if iso is None or iso.install_image_kind == "None":
        return False, "None", "ISO contains no sources/install.wim, install.esd, or install.swm"
    if iso.install_image_kind == "Swm":
        if not iso.pre_split_swm_files:
            return False, "None", "pre-split install.swm list is empty"
        return True, "CopySplitSwm", None
    if iso.install_image_bytes <= 0:
        return False, "None", "install image size is zero"
    if iso.install_image_bytes <= FAT32_MAX_FILE_BYTES:
        return True, "DirectCopy", None
    if iso.install_image_kind == "Wim":
        return True, "SplitWim", None
    if iso.install_image_kind == "Esd":
        return True, "ExportAndSplitEsd", None
    return False, "None", f"unsupported install image kind: {iso.install_image_kind}"


def plan_build(
    disk: Optional[UsbDiskInfo],
    iso: Optional[IsoInfo],
    payload: Optional[EfiStagePayload],
    allow_large_usb: bool = False,
    updated_utc: Optional[datetime] = None,
) -> BuildPlan:
    """Build and validate a complete Nagi USB build plan (exact NagiUsbPlanner.BuildPlan parity)."""
    plan = BuildPlan(disk=disk, split_chunk_mb=SWM_SPLIT_CHUNK_MB)

    # 1. Target USB disk validation (fail closed).
    disk_check = validate_target_disk(disk, allow_large_usb=allow_large_usb)
    if not disk_check.ok:
        plan.refusal_code = disk_check.refusal_code
        plan.refusal = disk_check.refusal
        return plan
    assert disk is not None
    plan.fat32_partition_bytes = disk_check.fat32_partition_bytes
    plan.use_maximum_size = disk_check.use_maximum_size
    plan.format_partition_bytes = disk_check.format_partition_bytes

    # 2. EFI stage + Secure Boot ESL + CKS .cip payload validation.
    ok_efi, efi_code, efi_refusal = validate_efi_payload(payload)
    if not ok_efi or payload is None:
        plan.refusal_code = efi_code
        plan.refusal = efi_refusal
        return plan

    # 3. ISO bootloader trust against db.esl.
    if iso is None:
        plan.refusal_code = "iso-missing"
        plan.refusal = "Windows 11 ISO inspection data is missing"
        return plan
    if iso.bootloader_trust_checked:
        if not iso.bootloader_trusted_by_db:
            plan.refusal_code = "iso-bootloader-untrusted"
            plan.refusal = (
                "ISO bootloader efi/boot/bootx64.efi is not trusted by db.esl: "
                + (iso.bootloader_trust_detail or "untrusted signer")
            )
            return plan
    elif iso.boot_efi_path and os.path.isfile(iso.boot_efi_path) and payload.db_esl_path:
        trust = verify_bootloader_trusted_by_db(iso.boot_efi_path, Path(payload.db_esl_path).read_bytes())
        iso.bootloader_trust_checked = True
        iso.bootloader_trusted_by_db = True if trust.trusted_by_db else False
        iso.bootloader_signer_sha256 = trust.matched_cert_sha256
        iso.bootloader_trust_detail = trust.detail
        if not trust.trusted_by_db:
            plan.refusal_code = "iso-bootloader-untrusted"
            plan.refusal = f"ISO bootloader efi/boot/bootx64.efi is not trusted by db.esl: {trust.detail}"
            return plan
    else:
        plan.refusal_code = "iso-bootloader-untrusted"
        plan.refusal = "ISO bootloader efi/boot/bootx64.efi was not verified against db.esl"
        return plan

    # 4. Editions filter: require >= 1 CKS-supported Windows 11 24H2+ x64 edition.
    if not iso.editions:
        plan.refusal_code = "iso-no-supported-edition"
        plan.refusal = "ISO contains no readable Windows editions"
        return plan
    for ed in iso.editions:
        build = ed.build_number if ed.build_number > 0 else parse_build_number(ed.version)
        ed_ok, ed_refusal = evaluate_edition(ed.name, ed.edition_id, build, arch=ed.arch)
        ed.cks_supported = ed_ok
        ed.refusal_reason = ed_refusal
        if ed_ok:
            plan.supported_editions.append(ed)
        else:
            plan.refused_editions.append(ed)
    if not plan.supported_editions:
        plan.refusal_code = "iso-no-supported-edition"
        plan.refusal = f"ISO has no CKS-supported Windows 11 edition. {CKS_HOME_REFUSAL_MESSAGE}"
        return plan

    # 5. FAT32 install image copy/split strategy.
    copy_ok, copy_mode, copy_refusal = plan_image_copy(iso)
    if not copy_ok:
        plan.refusal_code = "iso-image-invalid"
        plan.refusal = copy_refusal
        return plan
    plan.image_copy_mode = copy_mode

    # 6. Generate byte-identical USB/NVMe stage configs, metadata, autounattend.xml, and nagi-usb.json.
    assert payload.stage_file_path and payload.db_esl_path and payload.dbx_esl_path and payload.cks_policy_path
    cks_name = payload.cks_policy_filename or os.path.basename(payload.cks_policy_path)
    plan.cks_policy_filename = cks_name
    plan.usb_stage_cfg_text = build_usb_stage_cfg_text()
    plan.nvme_stage_cfg_text = build_nvme_stage_cfg_text()
    plan.nvme_stage_metadata_json = build_nvme_stage_metadata_json(
        payload.version,
        sha256_file(payload.stage_file_path),
        sha256_file(payload.db_esl_path),
        sha256_file(payload.dbx_esl_path),
        cks_name,
        updated_utc=updated_utc,
    )
    plan.autounattend_xml = build_autounattend_xml()
    plan.manifest_json = build_manifest_json(payload, plan.nvme_stage_cfg_text, plan.nvme_stage_metadata_json)

    part_gib = plan.fat32_partition_bytes / float(GIB)
    plan.steps = [
        f"Verify target USB identity (TOCTOU guard) for {disk.format_label()}",
        "Format MBR partition type 0x0C (FAT32 LBA, label NAGI_WIN11), "
        + (f"full disk capacity ({part_gib:.1f} GiB)" if plan.use_maximum_size else "capped at 32.0 GiB"),
        f"Copy Windows 11 ISO files (install image mode: {copy_mode})",
        "Install ISO /efi/boot/bootx64.efi as /EFI/Microsoft/Boot/bootmgfw.efi",
        "Install signed bc250-stage.efi as /EFI/Boot/bootx64.efi with pk/kek/db/dbx.esl and USB bc250-stage.cfg (unlock=0, tpm=0)",
        f"Stage /nagi-usb/efi/* (NVMe bc250-stage.cfg unlock=1 tpm=1, CKS {cks_name}), /nagi-usb/nagi-usb.json, and /nagi-usb/nagi-winpe.exe",
        "Stage /nagi-usb/amdgpu-wddm-setup/ driver package and /autounattend.xml",
    ]
    plan.ok = True
    return plan


# ---- Safe Release Bundle Extraction & Asset Auto-Discovery ------------------------------------------------------


def safe_extract_zip(zip_path: str, dest_dir: str) -> str:
    """Safely extract a zip archive while refusing zip-slip path traversal and symlinks."""
    dest_abs = os.path.abspath(dest_dir)
    os.makedirs(dest_abs, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            member = info.filename.replace("\\", "/")
            if member.startswith("/") or ".." in member.split("/"):
                raise ValueError(f"unsafe path in zip archive: {info.filename}")
            # Reject POSIX symlinks (mode 0120000).
            unix_mode = (info.external_attr >> 16) & 0xF000
            if unix_mode == 0xA000:
                raise ValueError(f"refusing symlink entry in zip archive: {info.filename}")
            target = os.path.abspath(os.path.join(dest_abs, member))
            if os.path.commonpath([dest_abs, target]) != dest_abs:
                raise ValueError(f"zip entry escapes target directory: {info.filename}")
            if info.is_dir():
                os.makedirs(target, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with zf.open(info, "r") as src, open(target, "wb") as dst:
                    shutil.copyfileobj(src, dst, length=256 * 1024)
    return dest_abs


def _first_existing_dir(candidates: List[str], marker_file: str) -> Optional[str]:
    for c in candidates:
        if c and os.path.isdir(c) and os.path.isfile(os.path.join(c, marker_file)):
            return os.path.abspath(c)
    return None


def _first_existing_file(candidates: List[str]) -> Optional[str]:
    for c in candidates:
        if c and os.path.isfile(c):
            return os.path.abspath(c)
    return None


def resolve_release_assets(
    release_zip: Optional[str] = None,
    release_dir: Optional[str] = None,
    efi_kit_dir: Optional[str] = None,
    winpe_exe: Optional[str] = None,
    winpe_launcher: Optional[str] = None,
    explicit_version: Optional[str] = None,
    temp_work_dir: Optional[str] = None,
) -> ResolvedReleaseAssets:
    """Resolve EFI kit, driver package directory, nagi-winpe.exe, and winpe-launch.cmd.

    Accepts a release .zip (extracted safely into temp_work_dir), an unpacked release directory,
    or explicit overrides for each component.
    """
    assets = ResolvedReleaseAssets()
    root_dir = os.path.abspath(release_dir) if release_dir and os.path.isdir(release_dir) else None

    if release_zip:
        if not os.path.isfile(release_zip):
            raise FileNotFoundError(f"release zip not found: {release_zip}")
        if not temp_work_dir:
            raise ValueError("temp_work_dir is required to extract release_zip")
        extract_root = os.path.join(temp_work_dir, "release-unpacked")
        if os.path.exists(extract_root):
            shutil.rmtree(extract_root, ignore_errors=True)
        safe_extract_zip(release_zip, extract_root)
        # Unwrap single top-level directory if the zip contains one folder.
        top_entries = [e for e in os.listdir(extract_root) if e != "__MACOSX"]
        if len(top_entries) == 1 and os.path.isdir(os.path.join(extract_root, top_entries[0])):
            root_dir = os.path.join(extract_root, top_entries[0])
        else:
            root_dir = extract_root

    efi_candidates: List[str] = []
    winpe_candidates: List[str] = []
    launcher_candidates: List[str] = []
    pkg_candidates: List[str] = []

    if efi_kit_dir:
        efi_candidates.append(efi_kit_dir)
    if winpe_exe:
        winpe_candidates.append(winpe_exe)
    if winpe_launcher:
        launcher_candidates.append(winpe_launcher)

    if root_dir:
        efi_candidates.extend(
            [
                os.path.join(root_dir, "files", "payload", "efi"),
                os.path.join(root_dir, "payload", "efi"),
                os.path.join(root_dir, "efi"),
            ]
        )
        winpe_candidates.extend(
            [
                os.path.join(root_dir, "files", "payload", "control", "nagi-usb", USB_WINPE_EXE_FILENAME),
                os.path.join(root_dir, "payload", "control", "nagi-usb", USB_WINPE_EXE_FILENAME),
                os.path.join(root_dir, "control", "nagi-usb", USB_WINPE_EXE_FILENAME),
                os.path.join(root_dir, "nagi-usb", USB_WINPE_EXE_FILENAME),
                os.path.join(root_dir, USB_WINPE_EXE_FILENAME),
            ]
        )
        launcher_candidates.extend(
            [
                os.path.join(root_dir, "files", "payload", "control", "nagi-usb", USB_WINPE_LAUNCHER_FILENAME),
                os.path.join(root_dir, "payload", "control", "nagi-usb", USB_WINPE_LAUNCHER_FILENAME),
                os.path.join(root_dir, "control", "nagi-usb", USB_WINPE_LAUNCHER_FILENAME),
                os.path.join(root_dir, "nagi-usb", USB_WINPE_LAUNCHER_FILENAME),
                os.path.join(root_dir, USB_WINPE_LAUNCHER_FILENAME),
            ]
        )
        # Match NagiUsbHost.ResolveDriverPackageDir: prefer root with setup.exe + files/manifest.json.
        if os.path.isfile(os.path.join(root_dir, "setup.exe")):
            pkg_candidates.append(root_dir)
        elif os.path.isfile(os.path.join(root_dir, "manifest.json")):
            pkg_candidates.append(root_dir)

    assets.efi_kit_dir = _first_existing_dir(efi_candidates, STAGE_FILENAME)
    assets.winpe_exe_path = _first_existing_file(winpe_candidates)
    assets.winpe_launcher_path = _first_existing_file(launcher_candidates)
    assets.driver_package_dir = pkg_candidates[0] if pkg_candidates else None

    if explicit_version and explicit_version.strip():
        assets.version = explicit_version.strip()
    elif assets.efi_kit_dir:
        assets.version = resolve_kit_version(assets.efi_kit_dir)
    if assets.version == "unknown" and root_dir:
        for mf in (os.path.join(root_dir, "files", "manifest.json"), os.path.join(root_dir, "manifest.json")):
            if os.path.isfile(mf):
                try:
                    ver = str(json.loads(Path(mf).read_text(encoding="utf-8")).get("version") or "").strip()
                    if ver:
                        assets.version = ver
                        break
                except (OSError, ValueError):
                    pass
    return assets


# ---- Staging & Verification on Mounted FAT32 USB Root -----------------------------------------------------------


def _emit_progress(cb: Optional[ProgressCallback], percent: int, stage: str, message: str) -> None:
    if cb is not None:
        cb(percent, stage, message)


def _find_ci_file(root: str, parts: Tuple[str, ...]) -> Optional[str]:
    cur = root
    for part in parts:
        if not os.path.isdir(cur):
            return None
        low = part.lower()
        match = None
        for entry in os.listdir(cur):
            if entry.lower() == low:
                match = os.path.join(cur, entry)
                break
        if match is None:
            return None
        cur = match
    return cur if os.path.isfile(cur) else None


def _prepare_usb_dest(dst: str) -> None:
    """Ensure an existing file on FAT32/POSIX is writable and removed before overwriting."""
    if os.path.lexists(dst):
        try:
            os.chmod(dst, 0o644)
        except OSError:
            pass
        os.unlink(dst)


def _copy_file_to_usb(src: str, dst: str) -> None:
    """Copy file contents onto FAT32 without preserving read-only ISO modes or chflags."""
    _prepare_usb_dest(dst)
    shutil.copyfile(src, dst)


def _write_bytes_to_usb(dst: str, data: bytes) -> None:
    """Write raw bytes onto FAT32, clearing any pre-existing read-only destination first."""
    _prepare_usb_dest(dst)
    Path(dst).write_bytes(data)


def _copy_tree_excluding(src_root: str, dst_root: str, exclude_basenames_lower: frozenset) -> None:
    for dirpath, dirnames, filenames in os.walk(src_root):
        rel = os.path.relpath(dirpath, src_root)
        target_dir = dst_root if rel == "." else os.path.join(dst_root, rel)
        os.makedirs(target_dir, exist_ok=True)
        for fname in filenames:
            if fname.lower() in exclude_basenames_lower:
                continue
            src_f = os.path.join(dirpath, fname)
            dst_f = os.path.join(target_dir, fname)
            _copy_file_to_usb(src_f, dst_f)


def verify_staged_manifest(usb_root: str) -> Tuple[bool, str]:
    """Verify /nagi-usb/nagi-usb.json against all staged files in /nagi-usb/efi/ (matches nagi-winpe-core.c)."""
    manifest_path = os.path.join(usb_root, USB_PAYLOAD_REL_DIR, USB_MANIFEST_FILENAME)
    efi_dir = os.path.join(usb_root, USB_PAYLOAD_REL_DIR, "efi")
    if not os.path.isfile(manifest_path):
        return False, "nagi-usb.json is missing on USB"
    try:
        data = json.loads(Path(manifest_path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return False, f"failed to parse nagi-usb.json: {exc}"
    if data.get("schema") != 1:
        return False, "manifest schema must be 1"
    cks_policy = str(data.get("cks_policy") or "")
    if not is_valid_cks_policy_filename(cks_policy):
        return False, "manifest cks_policy is invalid"
    files = data.get("files")
    if not isinstance(files, list) or not files:
        return False, "manifest files array is empty"

    by_name = {str(f.get("name") or ""): f for f in files if isinstance(f, dict)}
    required = (
        STAGE_FILENAME,
        PK_ESL_FILENAME,
        KEK_ESL_FILENAME,
        DB_ESL_FILENAME,
        DBX_ESL_FILENAME,
        STAGE_CFG_FILENAME,
        STAGE_META_FILENAME,
        TERMS_FILENAME,
        cks_policy,
    )
    for req in required:
        if req not in by_name:
            return False, f"manifest missing required entry: {req}"

    for entry in files:
        name = str(entry.get("name") or "")
        if not name or "/" in name or "\\" in name or ".." in name:
            return False, f"unsafe manifest filename: {name}"
        fpath = os.path.join(efi_dir, name)
        if not os.path.isfile(fpath):
            return False, f"missing staged EFI file: {name}"
        actual_bytes = os.path.getsize(fpath)
        if actual_bytes != int(entry.get("bytes", -1)):
            return False, f"byte length mismatch for {name}"
        actual_sha = sha256_file(fpath)
        if actual_sha.upper() != str(entry.get("sha256", "")).upper():
            return False, f"SHA-256 mismatch for {name}"
    return True, f"verified {len(files)} staged EFI/CKS files against nagi-usb.json"


def stage_usb_tree(
    usb_root: str,
    iso_root_dir: str,
    plan: BuildPlan,
    payload: EfiStagePayload,
    winpe_exe_path: str,
    winpe_launcher_path: Optional[str] = None,
    driver_package_dir: Optional[str] = None,
    progress_cb: Optional[ProgressCallback] = None,
    wimlib_runner: Optional[Callable[[List[str]], None]] = None,
) -> None:
    """Populate a mounted FAT32 USB root with byte-compatible Nagi Windows 11 layout."""
    if not plan.ok:
        raise ValueError(f"cannot stage invalid build plan: {plan.refusal}")
    if not winpe_exe_path or not os.path.isfile(winpe_exe_path):
        raise FileNotFoundError(f"WinPE deployer binary not found: {winpe_exe_path}")
    assert payload.stage_file_path and payload.pk_esl_path and payload.kek_esl_path
    assert payload.db_esl_path and payload.dbx_esl_path and payload.cks_policy_path
    # Every source of a complete stick is in hand before the first write to it: the table that the
    # root of the stick carries is one of them.
    contents_source, contents_refusal = resolve_contents_source(
        driver_package_dir, os.path.dirname(payload.stage_file_path)
    )
    if contents_refusal:
        raise RuntimeError(contents_refusal)

    def _run_wimlib(args: List[str]) -> None:
        if wimlib_runner is not None:
            wimlib_runner(args)
            return
        exe = shutil.which("wimlib-imagex")
        if not exe:
            raise RuntimeError(
                "wimlib-imagex is required to split >4 GiB Windows install images for FAT32. "
                "Install wimtools / wimlib."
            )
        proc = subprocess.run([exe] + args, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(f"wimlib-imagex {' '.join(args)} failed (exit {proc.returncode}): {proc.stderr.strip()}")

    # 1. Copy ISO contents (excluding >4 GiB install.wim / install.esd).
    _emit_progress(progress_cb, 25, "copy-iso", f"Copying Windows 11 ISO files to {usb_root}...")
    exclude = (
        frozenset(("install.wim", "install.esd"))
        if plan.image_copy_mode in ("SplitWim", "ExportAndSplitEsd")
        else frozenset()
    )
    _copy_tree_excluding(iso_root_dir, usb_root, exclude)

    usb_sources = os.path.join(usb_root, "sources")
    os.makedirs(usb_sources, exist_ok=True)

    # 2. Split >4 GiB WIM or export+split >4 GiB ESD into 3800 MB .swm chunks.
    if plan.image_copy_mode == "SplitWim":
        src_wim = _find_ci_file(iso_root_dir, ("sources", "install.wim"))
        if not src_wim:
            raise FileNotFoundError("sources/install.wim not found in ISO")
        dst_swm = os.path.join(usb_sources, "install.swm")
        _emit_progress(progress_cb, 55, "split-image", f"Splitting >4 GiB install.wim into {plan.split_chunk_mb} MB chunks...")
        _run_wimlib(["split", src_wim, dst_swm, str(plan.split_chunk_mb)])
    elif plan.image_copy_mode == "ExportAndSplitEsd":
        src_esd = _find_ci_file(iso_root_dir, ("sources", "install.esd"))
        if not src_esd:
            raise FileNotFoundError("sources/install.esd not found in ISO")
        need_bytes = os.path.getsize(src_esd) + GIB
        if shutil.disk_usage(tempfile.gettempdir()).free < need_bytes:
            raise RuntimeError(
                f"Insufficient temporary disk space for ESD export (need {need_bytes / float(GIB):.1f} GiB)"
            )
        _emit_progress(progress_cb, 55, "split-image", "Exporting supported editions from >4 GiB install.esd and splitting...")
        with tempfile.TemporaryDirectory(prefix="nagi-esd-export-") as td:
            tmp_wim = os.path.join(td, "install-export.wim")
            for ed in plan.supported_editions:
                _run_wimlib(["export", src_esd, str(ed.index), tmp_wim, "--compress=LZX"])
            dst_swm = os.path.join(usb_sources, "install.swm")
            _run_wimlib(["split", tmp_wim, dst_swm, str(plan.split_chunk_mb)])

    # 3. USB UEFI boot layout: ISO /efi/boot/bootx64.efi -> /EFI/Microsoft/Boot/bootmgfw.efi,
    #    signed bc250-stage.efi -> /EFI/Boot/bootx64.efi + ESLs + USB bc250-stage.cfg.
    _emit_progress(progress_cb, 80, "stage-efi", "Staging Nagi UEFI boot stage, Secure Boot databases, and CKS policy...")
    iso_boot_efi = _find_ci_file(iso_root_dir, ("efi", "boot", "bootx64.efi"))
    if not iso_boot_efi:
        raise FileNotFoundError("efi/boot/bootx64.efi not found in ISO")

    usb_ms_boot = os.path.join(usb_root, "EFI", "Microsoft", "Boot")
    usb_efi_boot = os.path.join(usb_root, "EFI", "Boot")
    os.makedirs(usb_ms_boot, exist_ok=True)
    os.makedirs(usb_efi_boot, exist_ok=True)

    _copy_file_to_usb(iso_boot_efi, os.path.join(usb_ms_boot, "bootmgfw.efi"))
    _copy_file_to_usb(payload.stage_file_path, os.path.join(usb_efi_boot, "bootx64.efi"))
    _copy_file_to_usb(payload.pk_esl_path, os.path.join(usb_efi_boot, PK_ESL_FILENAME))
    _copy_file_to_usb(payload.kek_esl_path, os.path.join(usb_efi_boot, KEK_ESL_FILENAME))
    _copy_file_to_usb(payload.db_esl_path, os.path.join(usb_efi_boot, DB_ESL_FILENAME))
    _copy_file_to_usb(payload.dbx_esl_path, os.path.join(usb_efi_boot, DBX_ESL_FILENAME))
    _write_bytes_to_usb(os.path.join(usb_efi_boot, STAGE_CFG_FILENAME), plan.usb_stage_cfg_text.encode("ascii"))
    _copy_file_to_usb(payload.terms_file_path, os.path.join(usb_efi_boot, TERMS_FILENAME))

    # 4. Stage /nagi-usb/efi/* (NVMe payload + CKS .cip), nagi-winpe.exe, winpe-launch.cmd, nagi-usb.json, autounattend.xml.
    usb_payload = os.path.join(usb_root, USB_PAYLOAD_REL_DIR)
    usb_payload_efi = os.path.join(usb_payload, "efi")
    os.makedirs(usb_payload_efi, exist_ok=True)

    _copy_file_to_usb(payload.stage_file_path, os.path.join(usb_payload_efi, STAGE_FILENAME))
    _copy_file_to_usb(payload.pk_esl_path, os.path.join(usb_payload_efi, PK_ESL_FILENAME))
    _copy_file_to_usb(payload.kek_esl_path, os.path.join(usb_payload_efi, KEK_ESL_FILENAME))
    _copy_file_to_usb(payload.db_esl_path, os.path.join(usb_payload_efi, DB_ESL_FILENAME))
    _copy_file_to_usb(payload.dbx_esl_path, os.path.join(usb_payload_efi, DBX_ESL_FILENAME))
    _copy_file_to_usb(payload.cks_policy_path, os.path.join(usb_payload_efi, plan.cks_policy_filename))
    _write_bytes_to_usb(os.path.join(usb_payload_efi, STAGE_CFG_FILENAME), plan.nvme_stage_cfg_text.encode("ascii"))
    _write_bytes_to_usb(os.path.join(usb_payload_efi, STAGE_META_FILENAME), plan.nvme_stage_metadata_json.encode("utf-8"))
    _copy_file_to_usb(payload.terms_file_path, os.path.join(usb_payload_efi, TERMS_FILENAME))

    _copy_file_to_usb(winpe_exe_path, os.path.join(usb_payload, USB_WINPE_EXE_FILENAME))
    if winpe_launcher_path and os.path.isfile(winpe_launcher_path):
        _copy_file_to_usb(winpe_launcher_path, os.path.join(usb_payload, USB_WINPE_LAUNCHER_FILENAME))
    else:
        _write_bytes_to_usb(os.path.join(usb_payload, USB_WINPE_LAUNCHER_FILENAME), build_winpe_launch_cmd().encode("ascii"))

    _write_bytes_to_usb(os.path.join(usb_payload, USB_MANIFEST_FILENAME), plan.manifest_json.encode("utf-8"))
    _write_bytes_to_usb(os.path.join(usb_root, AUTOUNATTEND_FILENAME), plan.autounattend_xml.encode("utf-8"))

    # The table travels with the files: a reader of the stick sees every file on it, its version
    # and the licence of the work of this project in it. The source was read before the first write.
    _copy_file_to_usb(contents_source, os.path.join(usb_root, CONTENTS_FILENAME))

    # 5. Stage /nagi-usb/amdgpu-wddm-setup/ driver package when present.
    if driver_package_dir and os.path.isdir(driver_package_dir):
        _emit_progress(progress_cb, 90, "stage-driver", "Staging Nagi graphics driver package...")
        dst_drv = os.path.join(usb_payload, "amdgpu-wddm-setup")
        os.makedirs(dst_drv, exist_ok=True)
        _copy_tree_excluding(driver_package_dir, dst_drv, frozenset())

    # 6. Post-stage SHA-256 & byte-length verification against nagi-usb.json.
    _emit_progress(progress_cb, 95, "verify", "Verifying staged EFI and CKS hashes against nagi-usb.json...")
    ver_ok, ver_msg = verify_staged_manifest(usb_root)
    if not ver_ok:
        raise RuntimeError(f"Post-stage verification failed: {ver_msg}")

    _emit_progress(progress_cb, 100, "done", "Nagi Windows 11 Installer USB staged and verified.")
