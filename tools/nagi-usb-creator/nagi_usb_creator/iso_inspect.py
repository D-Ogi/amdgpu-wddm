# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Windows 11 ISO inspection, edition policy, ESL parsing, and bootloader trust checks.

Matches NagiUsbEditionPolicy, NagiUsbEslReader, and Inspect-IsoSource from tools/win/nagi-usb/NagiUsb.cs.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
from typing import Callable, Dict, List, Optional, Sequence, Tuple
import uuid
import xml.etree.ElementTree as ET

MIN_SUPPORTED_BUILD = 26100
EFI_CERT_X509_GUID = uuid.UUID("A5C059A1-94E4-4AA7-87B5-AB155C2BF072")
EFI_CERT_SHA256_GUID = uuid.UUID("C1C41626-504C-4092-ACA9-41F936934328")
ESL_HEADER_BYTES = 28
GUID_BYTES = 16

CKS_HOME_REFUSAL_MESSAGE = (
    "Microsoft Custom Kernel Signers (CKS) requires Windows 11 Pro, Enterprise, Education, "
    "Pro for Workstations, or IoT Enterprise (24H2 or newer). Windows 11 Home is not supported."
)

_BUILD_RE = re.compile(r"^\s*\d+\.\d+\.(\d+)(?:\.\d+)?\s*$")
_WORD_SPLIT_RE = re.compile(r"[^a-z0-9]+")

_REFUSED_HOME_TOKENS = frozenset(
    ("home", "core", "coresinglelanguage", "coren", "corecountryspecific")
)
_SUPPORTED_EDITION_TOKENS = frozenset(
    ("pro", "professional", "enterprise", "education", "workstation", "iotenterprise")
)

# WIM XML <ARCH> integer codes (Windows Image File Format): 0=x86, 5=ARM, 9=x64 (amd64), 12=ARM64.
WIM_ARCH_X64 = 9


@dataclass
class EditionInfo:
    index: int
    name: str = ""
    edition_id: str = ""
    description: str = ""
    version: str = ""
    build_number: int = 0
    arch: str = "x64"
    cks_supported: bool = False
    refusal_reason: Optional[str] = None


@dataclass
class BootloaderTrustResult:
    signed: bool = False
    integrity_valid: bool = False
    trusted_by_db: bool = False
    matched_cert_sha256: Optional[str] = None
    db_certificate_count: int = 0
    detail: str = ""


@dataclass
class IsoInfo:
    iso_path: str
    has_boot_wim: bool = False
    boot_efi_path: Optional[str] = None
    install_image_path: Optional[str] = None
    install_image_kind: str = "None"  # "None", "Wim", "Esd", "Swm"
    install_image_bytes: int = 0
    pre_split_swm_files: List[str] = field(default_factory=list)
    editions: List[EditionInfo] = field(default_factory=list)
    bootloader_trust_checked: bool = False
    bootloader_trusted_by_db: bool = False
    bootloader_signer_sha256: Optional[str] = None
    bootloader_trust_detail: str = ""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().upper()


def parse_build_number(version_text: Optional[str]) -> int:
    if not version_text or not version_text.strip():
        return 0
    m = _BUILD_RE.match(version_text)
    if not m:
        return 0
    try:
        return int(m.group(1), 10)
    except ValueError:
        return 0


def evaluate_edition(
    edition_name: Optional[str],
    edition_id: Optional[str] = None,
    build_number: int = 0,
    arch: Optional[str] = "x64",
) -> Tuple[bool, Optional[str]]:
    """Evaluate Windows 11 edition eligibility against CKS policy (exact NagiUsb.cs parity)."""
    check_label = (edition_id or "").strip() or (edition_name or "").strip()
    if not check_label:
        return False, "edition name is empty"

    if arch is not None and arch.strip() and arch.strip().lower() not in ("x64", "amd64", "9"):
        return False, f"architecture '{arch}' is not x64 (BC-250 requires x64 Windows 11)"

    combined = f"{edition_id or ''} {edition_name or ''}".strip().lower()
    words = [w for w in _WORD_SPLIT_RE.split(combined) if w]

    for w in words:
        if w in _REFUSED_HOME_TOKENS:
            return False, CKS_HOME_REFUSAL_MESSAGE

    # Fail CLOSED when build number is missing (<= 0) or older than Windows 11 24H2 (26100).
    if build_number < MIN_SUPPORTED_BUILD:
        if build_number <= 0:
            return (
                False,
                "Windows build number could not be verified (requires Windows 11 24H2 build 26100 or newer). "
                + CKS_HOME_REFUSAL_MESSAGE,
            )
        return (
            False,
            f"Windows build {build_number} is older than Windows 11 24H2 (build 26100). "
            + CKS_HOME_REFUSAL_MESSAGE,
        )

    matched = False
    if (
        "pro for workstations" in combined
        or "iot enterprise" in combined
        or "professionalworkstation" in combined
        or "iotenterprise" in combined
        or "professionaleducation" in combined
    ):
        matched = True
    else:
        for w in words:
            if w in _SUPPORTED_EDITION_TOKENS or w.startswith("enterprise") or w.startswith("professional"):
                matched = True
                break

    if not matched:
        return False, f"edition '{check_label}' is not eligible. {CKS_HOME_REFUSAL_MESSAGE}"
    return True, None


def _arch_code_to_name(raw_arch: str) -> str:
    s = raw_arch.strip().lower()
    mapping = {
        "0": "x86",
        "5": "arm",
        "9": "x64",
        "12": "arm64",
        "x86": "x86",
        "i386": "x86",
        "x86_64": "x64",
        "x64": "x64",
        "amd64": "x64",
        "arm64": "arm64",
        "aarch64": "arm64",
    }
    return mapping.get(s, s or "unknown")


def parse_wimlib_xml(xml_text: str) -> List[EditionInfo]:
    """Parse `wimlib-imagex info --xml <wim>` output into evaluated EditionInfo entries."""
    editions: List[EditionInfo] = []
    if not xml_text or not xml_text.strip():
        return editions
    # wimlib-imagex may output UTF-16 BOM or leading garbage before <WIM>.
    start = xml_text.find("<WIM")
    if start < 0:
        return editions
    cleaned = xml_text[start:].strip()
    try:
        root = ET.fromstring(cleaned)
    except ET.ParseError:
        return editions

    for img in root.findall("IMAGE"):
        idx_str = img.attrib.get("INDEX", "").strip()
        if not idx_str.isdigit():
            continue
        idx = int(idx_str, 10)
        name = (img.findtext("NAME") or "").strip()
        desc = (img.findtext("DESCRIPTION") or "").strip()
        win_el = img.find("WINDOWS")
        edition_id = ""
        version = ""
        build_num = 0
        arch = "unknown"
        if win_el is not None:
            edition_id = (win_el.findtext("EDITIONID") or "").strip()
            raw_arch = (win_el.findtext("ARCH") or "").strip()
            if raw_arch:
                arch = _arch_code_to_name(raw_arch)
            ver_el = win_el.find("VERSION")
            if ver_el is not None:
                maj = (ver_el.findtext("MAJOR") or "0").strip()
                mn = (ver_el.findtext("MINOR") or "0").strip()
                bld = (ver_el.findtext("BUILD") or "0").strip()
                sp = (ver_el.findtext("SPBUILD") or "0").strip()
                if bld.isdigit() and int(bld, 10) > 0:
                    build_num = int(bld, 10)
                    version = f"{maj}.{mn}.{bld}.{sp}" if sp.isdigit() else f"{maj}.{mn}.{bld}"
        ok, refusal = evaluate_edition(name, edition_id, build_num, arch=arch)
        editions.append(
            EditionInfo(
                index=idx,
                name=name,
                edition_id=edition_id,
                description=desc,
                version=version,
                build_number=build_num,
                arch=arch,
                cks_supported=ok,
                refusal_reason=refusal,
            )
        )
    return editions


def parse_wimlib_text(text: str) -> List[EditionInfo]:
    """Fallback parser for plain-text `wimlib-imagex info <wim>` output."""
    editions: List[EditionInfo] = []
    cur: Optional[EditionInfo] = None
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if ":" not in line:
            continue
        k, v = line.split(":", 1)
        k = k.strip().lower()
        v = v.strip()
        if k == "index" and v.isdigit():
            cur = EditionInfo(index=int(v, 10), arch="unknown")
            editions.append(cur)
        elif cur is not None:
            if k == "name":
                cur.name = v
            elif k == "description":
                cur.description = v
            elif k in ("edition", "edition id"):
                cur.edition_id = v
            elif k == "architecture":
                cur.arch = _arch_code_to_name(v)
            elif k in ("build", "build number") and v.isdigit():
                cur.build_number = int(v, 10)
                if not cur.version:
                    cur.version = f"10.0.{cur.build_number}"
            elif k == "version":
                cur.version = v
                b = parse_build_number(v)
                if b > 0:
                    cur.build_number = b
    for ed in editions:
        ok, refusal = evaluate_edition(ed.name, ed.edition_id, ed.build_number, arch=ed.arch)
        ed.cks_supported = ok
        ed.refusal_reason = refusal
    return editions


# ---- Pure-Python EFI_SIGNATURE_LIST (db.esl) & PE Authenticode helpers ------------------------------------------


def extract_esl_x509_certs(esl_bytes: bytes) -> List[bytes]:
    """Extract X.509 DER certificates from UEFI EFI_SIGNATURE_LIST bytes (exact NagiUsbEslReader parity)."""
    certs: List[bytes] = []
    if not esl_bytes or len(esl_bytes) < ESL_HEADER_BYTES:
        return certs
    offset = 0
    total = len(esl_bytes)
    while offset + ESL_HEADER_BYTES <= total:
        sig_type = uuid.UUID(bytes_le=esl_bytes[offset : offset + GUID_BYTES])
        list_size, header_size, sig_size = struct.unpack_from("<III", esl_bytes, offset + GUID_BYTES)
        if list_size < ESL_HEADER_BYTES:
            break
        list_end = offset + list_size
        if list_end > total:
            break
        data_start = offset + ESL_HEADER_BYTES + header_size
        if data_start > list_end:
            break
        if sig_type == EFI_CERT_X509_GUID and sig_size > GUID_BYTES:
            entry_offset = data_start
            while entry_offset + sig_size <= list_end:
                cert_der = esl_bytes[entry_offset + GUID_BYTES : entry_offset + sig_size]
                certs.append(cert_der)
                entry_offset += sig_size
        offset = list_end
    return certs


def extract_esl_thumbprints(esl_bytes: bytes) -> List[str]:
    seen = set()
    out: List[str] = []
    for der in extract_esl_x509_certs(esl_bytes):
        sha = sha256_bytes(der)
        if sha not in seen:
            seen.add(sha)
            out.append(sha)
    return out


def build_x509_esl(cert_der: bytes, owner_guid: uuid.UUID) -> bytes:
    """Build a minimal single-entry EFI_SIGNATURE_LIST (EFI_CERT_X509_GUID) matching NagiUsbEslReader.BuildX509Esl."""
    if not cert_der:
        raise ValueError("certificate bytes must not be empty")
    sig_size = GUID_BYTES + len(cert_der)
    list_size = ESL_HEADER_BYTES + sig_size
    return (
        EFI_CERT_X509_GUID.bytes_le
        + struct.pack("<III", list_size, 0, sig_size)
        + owner_guid.bytes_le
        + cert_der
    )


def extract_pe_security_pkcs7(pe_bytes: bytes) -> Optional[bytes]:
    """Extract the first WIN_CERT_TYPE_PKCS_SIGNED_DATA (type 2) blob from a PE file's Security Directory."""
    if not pe_bytes or len(pe_bytes) < 0x40:
        return None
    if pe_bytes[0:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", pe_bytes, 0x3C)[0]
    if e_lfanew + 24 > len(pe_bytes):
        return None
    if pe_bytes[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        return None
    opt_offset = e_lfanew + 24
    if opt_offset + 2 > len(pe_bytes):
        return None
    magic = struct.unpack_from("<H", pe_bytes, opt_offset)[0]
    if magic == 0x20B:  # PE32+
        dd_offset = opt_offset + 112
    elif magic == 0x10B:  # PE32
        dd_offset = opt_offset + 96
    else:
        return None
    sec_entry_offset = dd_offset + 32  # IMAGE_DIRECTORY_ENTRY_SECURITY = index 4
    if sec_entry_offset + 8 > len(pe_bytes):
        return None
    cert_off, cert_size = struct.unpack_from("<II", pe_bytes, sec_entry_offset)
    if cert_off == 0 or cert_size < 8 or cert_off + cert_size > len(pe_bytes):
        return None
    offset = cert_off
    end = cert_off + cert_size
    while offset + 8 <= end:
        dw_length, _w_rev, w_cert_type = struct.unpack_from("<IHH", pe_bytes, offset)
        if dw_length < 8 or offset + dw_length > end:
            break
        if w_cert_type == 2:
            return pe_bytes[offset + 8 : offset + dw_length]
        step = (dw_length + 7) & ~7
        if step == 0:
            break
        offset += step
    return None


def _der_to_pem(der: bytes) -> str:
    import base64

    b64 = base64.encodebytes(der).decode("ascii")
    return f"-----BEGIN CERTIFICATE-----\n{b64}-----END CERTIFICATE-----\n"


def verify_bootloader_trusted_by_db(
    boot_efi_path: str,
    db_esl_bytes: bytes,
    sbverify_bin: Optional[str] = None,
    openssl_bin: Optional[str] = None,
) -> BootloaderTrustResult:
    """Verify PE Authenticode signature presence and trust against db.esl certificates.

    Uses `sbverify` when available on Linux/macOS for full PE Authenticode digest + chain check
    against every X.509 certificate in db.esl, or falls back to `openssl pkcs7` certificate
    extraction + DER thumbprint matching against db.esl.
    """
    db_certs = extract_esl_x509_certs(db_esl_bytes)
    res = BootloaderTrustResult(db_certificate_count=len(db_certs))
    if not db_certs:
        res.detail = "db.esl contains no X.509 certificates"
        return res
    if not boot_efi_path or not os.path.isfile(boot_efi_path):
        res.detail = "PE bootloader file not found"
        return res

    pe_bytes = Path(boot_efi_path).read_bytes()
    pkcs7 = extract_pe_security_pkcs7(pe_bytes)
    if not pkcs7:
        res.detail = "no Authenticode PKCS#7 signature found in PE security directory"
        return res
    res.signed = True

    sbverify = sbverify_bin if sbverify_bin is not None else shutil.which("sbverify")
    if sbverify:
        with tempfile.TemporaryDirectory(prefix="nagi-sbverify-") as td:
            for idx, cert_der in enumerate(db_certs):
                pem_path = os.path.join(td, f"db-{idx}.pem")
                Path(pem_path).write_text(_der_to_pem(cert_der), encoding="ascii")
                proc = subprocess.run(
                    [sbverify, "--cert", pem_path, boot_efi_path],
                    capture_output=True,
                    text=True,
                )
                if proc.returncode == 0:
                    sha = sha256_bytes(cert_der)
                    res.integrity_valid = True
                    res.trusted_by_db = True
                    res.matched_cert_sha256 = sha
                    res.detail = f"sbverify verified bootloader against db.esl ({sha[:12]})"
                    return res
        res.detail = "sbverify failed: bootloader is tampered or not signed by any certificate in db.esl"
        return res

    # Fallback when sbverify is unavailable (e.g. macOS): check CA chain match against db.esl,
    # keeping integrity_valid=False because full PE Authenticode digest verification requires sbverify
    # (runtime enforcement still occurs in bc250-stage.efi on boot).
    db_hashes = {sha256_bytes(c): c for c in db_certs}
    for sha, cert_der in db_hashes.items():
        if cert_der in pkcs7:
            res.integrity_valid = False
            res.trusted_by_db = True
            res.matched_cert_sha256 = sha
            res.detail = (
                f"bootloader embedded signer matches db.esl ({sha[:12]}); "
                "full PE Authenticode digest check requires sbverify (enforced at boot by bc250-stage.efi)"
            )
            return res

    openssl = openssl_bin if openssl_bin is not None else shutil.which("openssl")
    if openssl:
        with tempfile.TemporaryDirectory(prefix="nagi-ossl-") as td:
            p7_path = os.path.join(td, "sig.p7")
            Path(p7_path).write_bytes(pkcs7)
            ca_bundle = os.path.join(td, "db-bundle.pem")
            Path(ca_bundle).write_text("".join(_der_to_pem(c) for c in db_certs), encoding="ascii")
            extract = subprocess.run(
                [openssl, "pkcs7", "-inform", "DER", "-print_certs", "-in", p7_path],
                capture_output=True,
                text=True,
            )
            if extract.returncode == 0 and "BEGIN CERTIFICATE" in extract.stdout:
                certs_pem = extract.stdout
                blocks = re.findall(
                    r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----",
                    certs_pem,
                    flags=re.DOTALL,
                )
                chain_path = os.path.join(td, "chain.pem")
                Path(chain_path).write_text("\n".join(blocks) + "\n", encoding="ascii")
                for bi, block in enumerate(blocks):
                    leaf_path = os.path.join(td, f"leaf-{bi}.pem")
                    Path(leaf_path).write_text(block + "\n", encoding="ascii")
                    ver = subprocess.run(
                        [
                            openssl,
                            "verify",
                            "-no_check_time",
                            "-CAfile",
                            ca_bundle,
                            "-untrusted",
                            chain_path,
                            leaf_path,
                        ],
                        capture_output=True,
                        text=True,
                    )
                    if ver.returncode == 0:
                        res.integrity_valid = False
                        res.trusted_by_db = True
                        res.detail = (
                            "openssl verified bootloader signer chain against db.esl; "
                            "full PE Authenticode digest check requires sbverify (enforced at boot by bc250-stage.efi)"
                        )
                        return res

    res.detail = "bootloader signer chain does not match any certificate in db.esl (install sbsigntools/openssl for full verification)"
    return res


# ---- ISO Archive / Directory Inspection -------------------------------------------------------------------------


def _find_case_insensitive_file(root_dir: str, rel_parts: Sequence[str]) -> Optional[str]:
    cur = root_dir
    for part in rel_parts:
        if not os.path.isdir(cur):
            return None
        target_low = part.lower()
        found = None
        for name in os.listdir(cur):
            if name.lower() == target_low:
                found = os.path.join(cur, name)
                break
        if found is None:
            return None
        cur = found
    return cur if os.path.isfile(cur) else None


def _find_case_insensitive_dir(root_dir: str, rel_parts: Sequence[str]) -> Optional[str]:
    cur = root_dir
    for part in rel_parts:
        if not os.path.isdir(cur):
            return None
        target_low = part.lower()
        found = None
        for name in os.listdir(cur):
            if name.lower() == target_low:
                found = os.path.join(cur, name)
                break
        if found is None:
            return None
        cur = found
    return cur if os.path.isdir(cur) else None


def _run_wimlib_info(wim_path: str, wimlib_bin: Optional[str] = None) -> List[EditionInfo]:
    exe = wimlib_bin if wimlib_bin is not None else shutil.which("wimlib-imagex")
    if not exe:
        raise RuntimeError(
            "wimlib-imagex is required to inspect Windows 11 ISO editions. "
            "Install wimtools (Linux: 'sudo apt install wimtools' / 'sudo dnf install wimlib-utils' / "
            "'sudo pacman -S wimlib'; macOS: 'brew install wimlib')."
        )
    xml_proc = subprocess.run([exe, "info", "--xml", wim_path], capture_output=True)
    if xml_proc.returncode == 0 and xml_proc.stdout:
        raw = xml_proc.stdout
        if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
            xml_text = raw.decode("utf-16", errors="replace")
        else:
            xml_text = raw.decode("utf-8", errors="replace")
        editions = parse_wimlib_xml(xml_text)
        if editions:
            return editions
    txt_proc = subprocess.run([exe, "info", wim_path], capture_output=True, text=True)
    if txt_proc.returncode != 0:
        raise RuntimeError(f"wimlib-imagex info failed (exit {txt_proc.returncode}): {txt_proc.stderr.strip()}")
    return parse_wimlib_text(txt_proc.stdout)


def _list_iso_entries_7z(seven_z: str, iso_path: str) -> Dict[str, Tuple[str, int]]:
    """List ISO files via `7z l -slt <iso>` returning lower_rel_path -> (orig_rel_path, size)."""
    proc = subprocess.run([seven_z, "l", "-slt", iso_path], capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"7z failed to list ISO (exit {proc.returncode}): {proc.stderr.strip()}")
    entries: Dict[str, Tuple[str, int]] = {}
    cur_path: Optional[str] = None
    cur_size = 0
    is_folder = False
    for raw_line in proc.stdout.splitlines():
        line = raw_line.strip()
        if not line:
            if cur_path and not is_folder:
                norm = cur_path.replace("\\", "/").lstrip("/")
                entries[norm.lower()] = (norm, cur_size)
            cur_path = None
            cur_size = 0
            is_folder = False
            continue
        if line.startswith("Path = "):
            cur_path = line[7:].strip()
        elif line.startswith("Size = "):
            val = line[7:].strip()
            cur_size = int(val, 10) if val.isdigit() else 0
        elif line.startswith("Folder = "):
            is_folder = line[9:].strip() == "+"
    if cur_path and not is_folder:
        norm = cur_path.replace("\\", "/").lstrip("/")
        entries[norm.lower()] = (norm, cur_size)
    return entries


def _extract_iso_member_7z(seven_z: str, iso_path: str, member_path: str, out_dir: str) -> Optional[str]:
    proc = subprocess.run(
        [seven_z, "x", "-y", f"-o{out_dir}", iso_path, member_path],
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        return None
    parts = [p for p in member_path.replace("\\", "/").split("/") if p]
    return _find_case_insensitive_file(out_dir, parts)


def inspect_iso_directory(
    root_dir: str,
    iso_label: str,
    db_esl_path: Optional[str] = None,
    editions_reader: Optional[Callable[[str], List[EditionInfo]]] = None,
    trust_verifier: Optional[Callable[[str, bytes], BootloaderTrustResult]] = None,
) -> IsoInfo:
    """Inspect an extracted or mounted Windows 11 ISO directory."""
    info = IsoInfo(iso_path=iso_label)
    info.boot_efi_path = _find_case_insensitive_file(root_dir, ("efi", "boot", "bootx64.efi"))
    boot_wim = _find_case_insensitive_file(root_dir, ("sources", "boot.wim"))
    info.has_boot_wim = boot_wim is not None

    sources_dir = _find_case_insensitive_dir(root_dir, ("sources",))
    if sources_dir:
        swm_first = _find_case_insensitive_file(sources_dir, ("install.swm",))
        wim_path = _find_case_insensitive_file(sources_dir, ("install.wim",))
        esd_path = _find_case_insensitive_file(sources_dir, ("install.esd",))
        if swm_first:
            info.install_image_kind = "Swm"
            info.install_image_path = swm_first
            info.install_image_bytes = os.path.getsize(swm_first)
            swms = sorted(
                os.path.join(sources_dir, f)
                for f in os.listdir(sources_dir)
                if f.lower().startswith("install") and f.lower().endswith(".swm")
            )
            info.pre_split_swm_files = swms
        elif wim_path:
            info.install_image_kind = "Wim"
            info.install_image_path = wim_path
            info.install_image_bytes = os.path.getsize(wim_path)
        elif esd_path:
            info.install_image_kind = "Esd"
            info.install_image_path = esd_path
            info.install_image_bytes = os.path.getsize(esd_path)

    if info.install_image_path:
        reader = editions_reader if editions_reader is not None else _run_wimlib_info
        info.editions = reader(info.install_image_path)

    if info.boot_efi_path and db_esl_path and os.path.isfile(db_esl_path):
        db_bytes = Path(db_esl_path).read_bytes()
        verifier = trust_verifier if trust_verifier is not None else verify_bootloader_trusted_by_db
        trust = verifier(info.boot_efi_path, db_bytes)
        info.bootloader_trust_checked = True
        info.bootloader_trusted_by_db = True if trust.trusted_by_db else False
        info.bootloader_signer_sha256 = trust.matched_cert_sha256
        info.bootloader_trust_detail = trust.detail

    return info


def inspect_iso(
    iso_path: str,
    db_esl_path: Optional[str] = None,
    editions_reader: Optional[Callable[[str], List[EditionInfo]]] = None,
    trust_verifier: Optional[Callable[[str, bytes], BootloaderTrustResult]] = None,
) -> IsoInfo:
    """Inspect a Windows 11 ISO file or extracted ISO directory.

    On macOS, prefers `hdiutil attach -readonly -nobrowse -mountpoint ...`.
    On Linux (or anywhere `7z` is installed), supports `7z` inspection without requiring root mount!
    """
    if not iso_path or not os.path.exists(iso_path):
        raise FileNotFoundError(f"ISO path not found: {iso_path}")
    if os.path.isdir(iso_path):
        return inspect_iso_directory(
            iso_path,
            iso_path,
            db_esl_path=db_esl_path,
            editions_reader=editions_reader,
            trust_verifier=trust_verifier,
        )

    # macOS native read-only mount (instant, zero disk extraction).
    if os.name == "posix" and os.uname().sysname == "Darwin" and shutil.which("hdiutil"):
        with tempfile.TemporaryDirectory(prefix="nagi-iso-mnt-") as mnt:
            att = subprocess.run(
                ["hdiutil", "attach", "-readonly", "-nobrowse", "-mountpoint", mnt, iso_path],
                capture_output=True,
                text=True,
            )
            if att.returncode == 0:
                try:
                    return inspect_iso_directory(
                        mnt,
                        iso_path,
                        db_esl_path=db_esl_path,
                        editions_reader=editions_reader,
                        trust_verifier=trust_verifier,
                    )
                finally:
                    subprocess.run(["hdiutil", "detach", mnt, "-force"], capture_output=True)

    # Linux loop mount when running as root.
    if os.name == "posix" and os.uname().sysname == "Linux" and hasattr(os, "geteuid") and os.geteuid() == 0:
        with tempfile.TemporaryDirectory(prefix="nagi-iso-mnt-") as mnt:
            mproc = subprocess.run(["mount", "-o", "loop,ro", iso_path, mnt], capture_output=True, text=True)
            if mproc.returncode == 0:
                try:
                    return inspect_iso_directory(
                        mnt,
                        iso_path,
                        db_esl_path=db_esl_path,
                        editions_reader=editions_reader,
                        trust_verifier=trust_verifier,
                    )
                finally:
                    subprocess.run(["umount", mnt], capture_output=True)

    # Unprivileged archive inspection via 7z (extracts only bootx64.efi + install image header/file as needed).
    seven_z = shutil.which("7z") or shutil.which("7zz")
    if not seven_z:
        raise RuntimeError(
            "Cannot inspect ISO file without root mount or 7z. "
            "Install p7zip (Linux: 'sudo apt install p7zip-full' / 'sudo dnf install p7zip-plugins'; "
            "macOS: 'brew install sevenzip') or mount the ISO first."
        )

    entries = _list_iso_entries_7z(seven_z, iso_path)
    info = IsoInfo(iso_path=iso_path)
    info.has_boot_wim = "sources/boot.wim" in entries

    swm_keys = sorted(
        k for k in entries if k.startswith("sources/install") and k.endswith(".swm")
    )
    target_install_member: Optional[str] = None
    if "sources/install.swm" in entries:
        orig, sz = entries["sources/install.swm"]
        info.install_image_kind = "Swm"
        info.install_image_path = orig
        info.install_image_bytes = sz
        info.pre_split_swm_files = [entries[k][0] for k in swm_keys]
        target_install_member = orig
    elif "sources/install.wim" in entries:
        orig, sz = entries["sources/install.wim"]
        info.install_image_kind = "Wim"
        info.install_image_path = orig
        info.install_image_bytes = sz
        target_install_member = orig
    elif "sources/install.esd" in entries:
        orig, sz = entries["sources/install.esd"]
        info.install_image_kind = "Esd"
        info.install_image_path = orig
        info.install_image_bytes = sz
        target_install_member = orig

    with tempfile.TemporaryDirectory(prefix="nagi-iso-inspect-") as td:
        if "efi/boot/bootx64.efi" in entries:
            boot_member = entries["efi/boot/bootx64.efi"][0]
            extracted_boot = _extract_iso_member_7z(seven_z, iso_path, boot_member, td)
            info.boot_efi_path = extracted_boot
            if extracted_boot and db_esl_path and os.path.isfile(db_esl_path):
                db_bytes = Path(db_esl_path).read_bytes()
                verifier = trust_verifier if trust_verifier is not None else verify_bootloader_trusted_by_db
                trust = verifier(extracted_boot, db_bytes)
                info.bootloader_trust_checked = True
                info.bootloader_trusted_by_db = True if trust.trusted_by_db else False
                info.bootloader_signer_sha256 = trust.matched_cert_sha256
                info.bootloader_trust_detail = trust.detail

        if target_install_member:
            extracted_img = _extract_iso_member_7z(seven_z, iso_path, target_install_member, td)
            if extracted_img:
                reader = editions_reader if editions_reader is not None else _run_wimlib_info
                info.editions = reader(extracted_img)

    return info
