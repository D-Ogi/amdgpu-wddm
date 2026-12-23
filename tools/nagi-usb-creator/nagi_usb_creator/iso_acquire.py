# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compliant Windows 11 ISO acquisition helper (1:1 security parity with NagiUsbIsoAcquire.cs).

Strictly user-initiated and compliant:
  - Never scrapes Microsoft web pages, never runs headless browsers, never bypasses CAPTCHA or anti-bot checks.
  - Option 1: Pick an existing local ISO file.
  - Option 2: Open Microsoft's official download page in the user's visible default browser + DownloadsWatcher.
  - Option 3: Resumable HTTPS ISO download from a user-copied official Microsoft direct link, enforcing strict
    HTTPS-only, port 443, DNS label-boundary .microsoft.com allowlist on the initial URL and EVERY redirect hop,
    P1 link expiry refusal, pre-download free-space guard, Range/If-Range resume, optional streaming SHA-256
    verification (fail closed on mismatch), and atomic os.replace rename.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import http.client
import ipaddress
import os
from pathlib import Path
import re
import shutil
import ssl
import subprocess
import sys
import threading
import time
from typing import Callable, Dict, List, Optional, Tuple
from urllib.parse import unquote, urljoin, urlsplit

MICROSOFT_DOWNLOAD_PAGE_URL = "https://www.microsoft.com/software-download/windows11"
DEFAULT_MIN_ISO_BYTES = 1024 * 1024 * 1024          # 1 GiB
DEFAULT_MAX_ISO_BYTES = 16 * 1024 * 1024 * 1024     # 16 GiB
DEFAULT_FREE_SPACE_BUFFER_BYTES = 512 * 1024 * 1024  # 512 MiB
DEFAULT_MAX_REDIRECTS = 5
USER_AGENT = "NagiSetup/1.0"

BROWSER_TEMP_EXTENSIONS = (
    ".crdownload",
    ".part",
    ".tmp",
    ".download",
    ".opdownload",
    ".aria2",
)

_REDIRECT_STATUSES = (301, 302, 303, 307, 308)
_ALLOWED_FILENAME_CHARS = frozenset(
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-() "
)

UrlValidatorFn = Callable[
    [str, Optional[datetime]],
    Tuple[bool, Optional[str], Optional[str], Optional[str]],
]


@dataclass
class DownloadOptions:
    min_iso_bytes: int = DEFAULT_MIN_ISO_BYTES
    max_iso_bytes: int = DEFAULT_MAX_ISO_BYTES
    free_space_buffer_bytes: int = DEFAULT_FREE_SPACE_BUFFER_BYTES
    max_redirects: int = DEFAULT_MAX_REDIRECTS
    timeout_seconds: float = 60.0
    url_validator: Optional[UrlValidatorFn] = None
    free_space_provider: Optional[Callable[[str], int]] = None
    utc_now_provider: Optional[Callable[[], datetime]] = None
    ssl_context: Optional[ssl.SSLContext] = None


@dataclass
class DownloadProgress:
    bytes_received: int
    total_bytes: int
    percent: float
    megabytes_per_second: float
    stage: str  # "connecting", "downloading", "verifying"


@dataclass
class DownloadResult:
    ok: bool = False
    cancelled: bool = False
    refusal_code: Optional[str] = None
    detail: Optional[str] = None
    final_path: Optional[str] = None
    computed_sha256: Optional[str] = None


def is_allowed_microsoft_iso_host(host: Optional[str]) -> bool:
    """Strict DNS label-boundary allowlist for official Microsoft ISO delivery hosts.

    Accepts true subdomains of microsoft.com (for example software.download.prss.microsoft.com,
    software-static.download.prss.microsoft.com, software.download.microsoft.com, download.microsoft.com).
    Rejects bare microsoft.com, evil-microsoft.com, microsoft.com.attacker.tld, IP literals,
    empty labels, underscores, and trailing dots.
    """
    if not host or not host.strip():
        return False
    h = host.strip().lower()
    if len(h) > 253:
        return False
    if h[0] == "." or h[-1] == ".":
        return False
    try:
        ipaddress.ip_address(h.strip("[]"))
        return False
    except ValueError:
        pass
    suffix = ".microsoft.com"
    if not h.endswith(suffix) or len(h) <= len(suffix):
        return False
    labels = h.split(".")
    if len(labels) < 3:
        return False
    for lbl in labels:
        if not lbl or len(lbl) > 63:
            return False
        if lbl[0] == "-" or lbl[-1] == "-":
            return False
        for ch in lbl:
            if not (("a" <= ch <= "z") or ("0" <= ch <= "9") or ch == "-"):
                return False
    return True


def sanitize_iso_file_name(raw_name: Optional[str]) -> Optional[str]:
    """Validate and sanitize an ISO filename to a safe basename ending in .iso."""
    if not raw_name or not raw_name.strip():
        return None
    name = raw_name.strip()
    if len(name) <= 4 or len(name) > 180:
        return None
    if not name.lower().endswith(".iso"):
        return None
    if ".." in name or ":" in name or "\\" in name or "/" in name:
        return None
    for ch in name:
        if ord(ch) < 0x20 or ord(ch) == 0x7F:
            return None
        if ch not in _ALLOWED_FILENAME_CHARS:
            return None
    clean = name.strip()
    if len(clean) <= 4 or not clean.lower().endswith(".iso"):
        return None
    if os.path.basename(clean) != clean:
        return None
    return clean


def _try_read_query_int(query: str, param_name: str) -> Optional[int]:
    if not query:
        return None
    q = query[1:] if query.startswith("?") else query
    target = param_name.lower()
    for pair in q.split("&"):
        eq = pair.find("=")
        if eq <= 0:
            continue
        k = pair[:eq]
        if k.lower() != target:
            continue
        v = pair[eq + 1 :]
        try:
            return int(v, 10)
        except ValueError:
            return None
    return None


def validate_microsoft_iso_url(
    url: Optional[str],
    now_utc: Optional[datetime] = None,
) -> Tuple[bool, Optional[str], Optional[str], Optional[str]]:
    """Validate a user-pasted or redirected Microsoft Windows 11 ISO download URL.

    Returns (ok, normalized_url, safe_filename, refusal_code).
    """
    if not url or not url.strip():
        return False, None, None, "url-empty"
    trimmed = url.strip()
    for ch in trimmed:
        code = ord(ch)
        if code < 0x20 or code == 0x7F:
            return False, None, None, "url-invalid"

    # Reject fragments immediately before splitting.
    if "#" in trimmed:
        return False, None, None, "url-fragment"

    # Check raw scheme first so non-HTTP schemes fail cleanly.
    scheme_sep = trimmed.find("://")
    if scheme_sep <= 0:
        return False, None, None, "url-invalid"

    try:
        parsed = urlsplit(trimmed)
    except ValueError:
        return False, None, None, "url-invalid"

    if parsed.scheme.lower() != "https":
        return False, None, None, "url-not-https"
    if parsed.username is not None or parsed.password is not None or "@" in parsed.netloc:
        return False, None, None, "url-userinfo"
    if parsed.fragment:
        return False, None, None, "url-fragment"

    try:
        port = parsed.port
    except ValueError:
        return False, None, None, "url-port"
    if port is not None and port != 443:
        return False, None, None, "url-port"

    host = parsed.hostname
    if not host or not is_allowed_microsoft_iso_host(host):
        return False, None, None, "url-host-not-allowed"

    # Raw path traversal checks BEFORE canonicalization (matches NagiUsbIsoAcquire.cs).
    q_idx = trimmed.find("?")
    raw_no_query = trimmed[:q_idx] if q_idx >= 0 else trimmed
    path_start = raw_no_query.find("/", scheme_sep + 3)
    raw_path_text = raw_no_query[path_start:] if path_start >= 0 else ""
    raw_path_lower = raw_path_text.lower()
    if (
        "\\" in raw_path_text
        or "%5c" in raw_path_lower
        or "%2f" in raw_path_lower
        or "%2e" in raw_path_lower
        or "/../" in raw_path_text
        or "/./" in raw_path_text
        or raw_path_text.endswith("/..")
        or raw_path_text.endswith("/.")
    ):
        return False, None, None, "url-not-iso"

    parsed_path = parsed.path or ""
    parsed_path_lower = parsed_path.lower()
    if "\\" in parsed_path or "%5c" in parsed_path_lower or "%2f" in parsed_path_lower:
        return False, None, None, "url-not-iso"

    segments = parsed_path.split("/")
    for seg in segments:
        decoded_seg = unquote(seg)
        if decoded_seg in ("..", ".") or "\\" in decoded_seg or "/" in decoded_seg or "\x00" in decoded_seg:
            return False, None, None, "url-not-iso"

    last_seg = segments[-1] if segments else ""
    decoded_name = unquote(last_seg)
    sanitized = sanitize_iso_file_name(decoded_name)
    if sanitized is None:
        return False, None, None, "url-not-iso"

    # Check Microsoft link expiry query parameter P1=<unix_epoch_seconds>.
    p1_epoch = _try_read_query_int(parsed.query, "P1")
    if p1_epoch is not None:
        ref_now = now_utc if now_utc is not None else datetime.now(timezone.utc)
        if ref_now.tzinfo is None:
            ref_now = ref_now.replace(tzinfo=timezone.utc)
        now_epoch = int(ref_now.timestamp())
        if p1_epoch <= now_epoch:
            return False, None, None, "url-expired"

    return True, trimmed, sanitized, None


def normalize_sha256_input(raw: Optional[str]) -> Tuple[bool, Optional[str]]:
    """Strip whitespace and dashes from a user-entered SHA-256 and validate 64 hex chars."""
    if not raw or not raw.strip():
        return False, None
    chars: List[str] = []
    for ch in raw:
        if ch.isspace() or ch == "-":
            continue
        if ("0" <= ch <= "9") or ("a" <= ch <= "f") or ("A" <= ch <= "F"):
            chars.append(ch.upper())
            if len(chars) > 64:
                return False, None
        else:
            return False, None
    if len(chars) != 64:
        return False, None
    return True, "".join(chars)


def _resolve_invoking_user_home(env: Optional[Dict[str, str]] = None) -> Path:
    """Resolve the invoking non-root user's home directory when running under sudo or pkexec."""
    env_map = env if env is not None else dict(os.environ)
    sudo_user = env_map.get("SUDO_USER", "").strip()
    pkexec_uid = env_map.get("PKEXEC_UID", "").strip()

    if sudo_user or pkexec_uid:
        try:
            import pwd  # type: ignore[import-not-found]

            if sudo_user:
                return Path(pwd.getpwnam(sudo_user).pw_dir)
            if pkexec_uid.isdigit():
                return Path(pwd.getpwuid(int(pkexec_uid)).pw_dir)
        except (ImportError, KeyError, ValueError):
            pass

    if "HOME" in env_map and env_map["HOME"].strip():
        return Path(env_map["HOME"].strip())
    return Path.home()


def _parse_xdg_user_dirs_download(config_text: str, home_dir: Path) -> Optional[Path]:
    for raw_line in config_text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if not line.startswith("XDG_DOWNLOAD_DIR="):
            continue
        val = line[len("XDG_DOWNLOAD_DIR=") :].strip()
        if len(val) >= 2 and val[0] == '"' and val[-1] == '"':
            val = val[1:-1]
        if not val:
            return None
        val = val.replace("$HOME", str(home_dir))
        return Path(val)
    return None


def resolve_user_downloads_dir(
    platform_name: Optional[str] = None,
    env: Optional[Dict[str, str]] = None,
    home_dir: Optional[Path] = None,
) -> Path:
    """Resolve the invoking user's Downloads directory on Linux, macOS, or Windows."""
    plat = platform_name or sys.platform
    env_map = env if env is not None else dict(os.environ)
    home = home_dir if home_dir is not None else _resolve_invoking_user_home(env_map)

    if plat.startswith("linux"):
        xdg_config = env_map.get("XDG_CONFIG_HOME", "").strip()
        config_dir = Path(xdg_config) if xdg_config and not env_map.get("SUDO_USER") else (home / ".config")
        user_dirs = config_dir / "user-dirs.dirs"
        if user_dirs.is_file():
            try:
                parsed = _parse_xdg_user_dirs_download(user_dirs.read_text(encoding="utf-8", errors="ignore"), home)
                if parsed is not None:
                    return parsed
            except OSError:
                pass
        return home / "Downloads"

    return home / "Downloads"


_SAFE_USERNAME_RE = re.compile(r"^[a-zA-Z0-9_][a-zA-Z0-9._-]*$")


def _resolve_invoking_desktop_user(
    env_map: Dict[str, str],
    uid_resolver: Optional[Callable[[int], Optional[str]]] = None,
    name_validator: Optional[Callable[[str], bool]] = None,
) -> Optional[str]:
    """Resolve and validate the invoking non-root desktop username (SUDO_USER or PKEXEC_UID)."""
    sudo_user = env_map.get("SUDO_USER", "").strip()
    pkexec_uid = env_map.get("PKEXEC_UID", "").strip()

    candidate: Optional[str] = None
    if sudo_user and sudo_user != "root":
        candidate = sudo_user
    elif pkexec_uid and pkexec_uid.isdigit():
        uid_int = int(pkexec_uid, 10)
        if uid_int > 0:
            if uid_resolver is not None:
                candidate = uid_resolver(uid_int)
            else:
                try:
                    import pwd  # type: ignore[import-not-found]

                    candidate = pwd.getpwuid(uid_int).pw_name
                except (ImportError, KeyError, ValueError):
                    candidate = None

    if not candidate or candidate == "root" or not _SAFE_USERNAME_RE.match(candidate):
        return None

    if name_validator is not None:
        return candidate if name_validator(candidate) else None

    try:
        import pwd  # type: ignore[import-not-found]

        pwd.getpwnam(candidate)
        return candidate
    except ImportError:
        return candidate
    except KeyError:
        return None


def _chown_to_invoking_user(path: str, env: Optional[Dict[str, str]] = None) -> None:
    """When running elevated as root on POSIX, hand ownership of downloaded files back to the invoking user."""
    if not (hasattr(os, "geteuid") and os.geteuid() == 0 and hasattr(os, "chown")):
        return
    env_map = env if env is not None else dict(os.environ)
    uid: Optional[int] = None
    gid: Optional[int] = None

    sudo_uid = env_map.get("SUDO_UID", "").strip()
    sudo_gid = env_map.get("SUDO_GID", "").strip()
    pkexec_uid = env_map.get("PKEXEC_UID", "").strip()

    if sudo_uid.isdigit():
        uid = int(sudo_uid, 10)
        if sudo_gid.isdigit():
            gid = int(sudo_gid, 10)
    elif pkexec_uid.isdigit():
        uid = int(pkexec_uid, 10)

    if uid is None or uid <= 0:
        return
    if gid is None:
        try:
            import pwd  # type: ignore[import-not-found]

            gid = pwd.getpwuid(uid).pw_gid
        except (ImportError, KeyError, ValueError):
            gid = -1
    try:
        os.chown(path, uid, gid)
    except OSError:
        pass


def open_microsoft_download_page(
    platform_name: Optional[str] = None,
    env: Optional[Dict[str, str]] = None,
    runner: Optional[Callable[[List[str]], None]] = None,
    is_root_fn: Optional[Callable[[], bool]] = None,
    uid_resolver: Optional[Callable[[int], Optional[str]]] = None,
    name_validator: Optional[Callable[[str], bool]] = None,
) -> Tuple[bool, str]:
    """Open Microsoft's official Windows 11 download page in the visible default browser.

    Never uses a headless browser or web scraper. Honors SUDO_USER and PKEXEC_UID on
    Linux/macOS so the browser launches in the desktop user's session rather than as root.
    """
    plat = platform_name or sys.platform
    env_map = env if env is not None else dict(os.environ)
    is_root = is_root_fn() if is_root_fn is not None else (hasattr(os, "geteuid") and os.geteuid() == 0)
    desktop_user = (
        _resolve_invoking_desktop_user(env_map, uid_resolver=uid_resolver, name_validator=name_validator)
        if is_root
        else None
    )

    if plat == "darwin":
        cmd = ["open", MICROSOFT_DOWNLOAD_PAGE_URL]
        if desktop_user:
            cmd = ["sudo", "-u", desktop_user, "--", "open", MICROSOFT_DOWNLOAD_PAGE_URL]
    elif plat.startswith("linux"):
        cmd = ["xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL]
        if desktop_user:
            cmd = ["sudo", "-u", desktop_user, "--", "xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL]
    else:
        if runner is None:
            try:
                import webbrowser

                webbrowser.open(MICROSOFT_DOWNLOAD_PAGE_URL, new=2)
                return True, MICROSOFT_DOWNLOAD_PAGE_URL
            except Exception as exc:
                return False, str(exc)
        cmd = ["open", MICROSOFT_DOWNLOAD_PAGE_URL]

    try:
        if runner is not None:
            runner(cmd)
        else:
            subprocess.Popen(
                cmd,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
        return True, MICROSOFT_DOWNLOAD_PAGE_URL
    except OSError as exc:
        return False, f"Could not launch browser ({exc}). Open manually: {MICROSOFT_DOWNLOAD_PAGE_URL}"


def is_browser_temp_file(path: str) -> bool:
    """Return True for browser in-progress temporary files or Safari .download bundles."""
    if not path:
        return False
    low = path.lower()
    if low.endswith(".part.meta"):
        return True
    for ext in BROWSER_TEMP_EXTENSIONS:
        if low.endswith(ext):
            return True
    return False


def has_browser_temp_sibling(iso_path: str) -> bool:
    """Return True if an adjacent browser temp file or Safari .download bundle exists."""
    if not iso_path:
        return False
    for ext in BROWSER_TEMP_EXTENSIONS:
        if os.path.exists(iso_path + ext):
            return True
    parent = os.path.dirname(iso_path)
    stem, _ = os.path.splitext(os.path.basename(iso_path))
    if parent and stem:
        for ext in BROWSER_TEMP_EXTENSIONS:
            if os.path.exists(os.path.join(parent, stem + ext)):
                return True
    return False


def can_open_readable(path: str) -> bool:
    """Verify the candidate ISO file is non-empty and readable."""
    try:
        with open(path, "rb") as fh:
            fh.seek(0, os.SEEK_END)
            return fh.tell() > 0
    except OSError:
        return False


@dataclass
class _FileStamp:
    size: int
    mtime_ns: int
    stable_polls: int = 0


class DownloadsWatcher:
    """Watch a Downloads directory for a newly completed Windows 11 ISO.

    - Takes a baseline snapshot of existing *.iso files so old ISOs are ignored.
    - Ignores browser temp files (.crdownload, .part, .tmp, .download, .opdownload, .aria2)
      and Safari .download bundles.
    - Ignores ISOs smaller than min_iso_bytes (default 1 GiB) or with active temp siblings.
    - Requires 2 consecutive identical (size, mtime_ns) polls plus a readable check before
      auto-selecting.
    """

    def __init__(
        self,
        directory: str,
        min_iso_bytes: int = DEFAULT_MIN_ISO_BYTES,
        can_open_fn: Optional[Callable[[str], bool]] = None,
    ) -> None:
        self.directory = directory
        self.min_iso_bytes = min_iso_bytes if min_iso_bytes > 0 else DEFAULT_MIN_ISO_BYTES
        self._can_open = can_open_fn if can_open_fn is not None else can_open_readable
        self._baseline: Dict[str, _FileStamp] = {}
        self._observed: Dict[str, _FileStamp] = {}
        self.active: bool = False
        self.has_in_progress_download: bool = False

    def take_baseline(self) -> None:
        self._baseline.clear()
        self._observed.clear()
        self.has_in_progress_download = False
        self.active = True
        if not self.directory or not os.path.isdir(self.directory):
            return
        try:
            for entry in os.scandir(self.directory):
                if not entry.name.lower().endswith(".iso"):
                    continue
                try:
                    if not entry.is_file():
                        continue
                    st = entry.stat()
                    self._baseline[os.path.abspath(entry.path)] = _FileStamp(
                        size=st.st_size,
                        mtime_ns=st.st_mtime_ns,
                    )
                except OSError:
                    continue
        except OSError:
            pass

    def stop(self) -> None:
        self.active = False
        self.has_in_progress_download = False

    def poll(self) -> Optional[str]:
        """Poll once. Returns full path to a newly completed ISO, or None if not ready."""
        self.has_in_progress_download = False
        if not self.active or not self.directory or not os.path.isdir(self.directory):
            return None

        try:
            entries = sorted(os.scandir(self.directory), key=lambda e: e.name.lower())
        except OSError:
            return None

        seen_now = set()
        for entry in entries:
            full_path = os.path.abspath(entry.path)
            # Detect both temp files and Safari .download bundle directories.
            if is_browser_temp_file(entry.name):
                self.has_in_progress_download = True
                continue
            if not entry.name.lower().endswith(".iso"):
                continue
            try:
                if not entry.is_file():
                    continue
                st = entry.stat()
            except OSError:
                continue

            base = self._baseline.get(full_path)
            if base is not None and base.size == st.st_size and base.mtime_ns == st.st_mtime_ns:
                continue

            seen_now.add(full_path)

            if st.st_size < self.min_iso_bytes:
                self.has_in_progress_download = True
                self._observed.pop(full_path, None)
                continue

            if has_browser_temp_sibling(full_path):
                self.has_in_progress_download = True
                self._observed.pop(full_path, None)
                continue

            obs = self._observed.get(full_path)
            if obs is None:
                self._observed[full_path] = _FileStamp(
                    size=st.st_size,
                    mtime_ns=st.st_mtime_ns,
                    stable_polls=1,
                )
                self.has_in_progress_download = True
                continue

            if obs.size != st.st_size or obs.mtime_ns != st.st_mtime_ns:
                obs.size = st.st_size
                obs.mtime_ns = st.st_mtime_ns
                obs.stable_polls = 1
                self.has_in_progress_download = True
                continue

            obs.stable_polls += 1
            if obs.stable_polls >= 2:
                if self._can_open(full_path):
                    self.active = False
                    self.has_in_progress_download = False
                    return full_path
                self.has_in_progress_download = True
            else:
                self.has_in_progress_download = True

        for stale in list(self._observed.keys()):
            if stale not in seen_now:
                del self._observed[stale]
        return None


@dataclass
class _PartMeta:
    etag: Optional[str] = None
    last_modified: Optional[str] = None
    total_bytes: int = 0


def _read_part_meta(meta_path: str) -> Optional[_PartMeta]:
    if not os.path.isfile(meta_path):
        return None
    try:
        meta = _PartMeta()
        with open(meta_path, "r", encoding="utf-8") as fh:
            for line in fh:
                if "=" not in line:
                    continue
                k, v = line.split("=", 1)
                k = k.strip()
                v = v.strip()
                if k == "ETag":
                    meta.etag = v
                elif k == "LastModified":
                    meta.last_modified = v
                elif k == "TotalBytes":
                    try:
                        meta.total_bytes = int(v, 10)
                    except ValueError:
                        pass
        return meta
    except OSError:
        return None


def _open_nofollow(path: str, append: bool = False):
    """Open a regular file for binary writing without following symlinks (O_NOFOLLOW on POSIX)."""
    if os.path.islink(path):
        raise PermissionError(f"refusing to write through symlink: {path}")
    flags = os.O_WRONLY | os.O_CREAT | (os.O_APPEND if append else os.O_TRUNC)
    flags |= getattr(os, "O_NOFOLLOW", 0)
    flags |= getattr(os, "O_BINARY", 0)
    fd = os.open(path, flags, 0o644)
    try:
        return os.fdopen(fd, "ab" if append else "wb")
    except Exception:
        os.close(fd)
        raise


def _write_part_meta(meta_path: str, meta: _PartMeta) -> None:
    if os.path.islink(meta_path):
        raise PermissionError(f"refusing to write metadata through symlink: {meta_path}")
    lines: List[str] = []
    if meta.etag:
        lines.append(f"ETag={meta.etag}\n")
    if meta.last_modified:
        lines.append(f"LastModified={meta.last_modified}\n")
    lines.append(f"TotalBytes={meta.total_bytes}\n")
    with _open_nofollow(meta_path, append=False) as fh:
        fh.write("".join(lines).encode("utf-8"))
    _chown_to_invoking_user(meta_path)


def parse_content_range(header: Optional[str]) -> Optional[Tuple[int, int, int]]:
    """Parse an HTTP Content-Range header of the form 'bytes start-end/total'."""
    if not header or not header.strip():
        return None
    s = header.strip()
    if not s.lower().startswith("bytes "):
        return None
    rest = s[6:].strip()
    if "/" not in rest:
        return None
    range_part, total_part = rest.split("/", 1)
    if "-" not in range_part:
        return None
    start_s, end_s = range_part.split("-", 1)
    try:
        start = int(start_s.strip(), 10)
        end = int(end_s.strip(), 10)
        total = int(total_part.strip(), 10)
    except ValueError:
        return None
    if start < 0 or end < start or total <= end:
        return None
    return start, end, total


def _ensure_path_inside(directory: str, filename: str) -> str:
    full_dir = os.path.abspath(directory)
    target = os.path.abspath(os.path.join(full_dir, filename))
    if os.path.commonpath([full_dir, target]) != full_dir or target == full_dir:
        raise ValueError("download path escapes destination directory")
    return target


def _default_free_space(directory: str) -> int:
    return shutil.disk_usage(directory).free


def _try_unlink(path: str) -> None:
    try:
        if path and os.path.exists(path):
            os.unlink(path)
    except OSError:
        pass


def _compute_sha256_streaming(
    file_path: str,
    cancel_event: Optional[threading.Event],
) -> Optional[str]:
    h = hashlib.sha256()
    try:
        with open(file_path, "rb") as fh:
            while True:
                if cancel_event is not None and cancel_event.is_set():
                    return None
                chunk = fh.read(1024 * 1024)
                if not chunk:
                    break
                h.update(chunk)
        return h.hexdigest().upper()
    except OSError:
        return None


def _open_http_request(
    url: str,
    headers: Dict[str, str],
    timeout: float,
    ssl_context: Optional[ssl.SSLContext],
) -> Tuple[http.client.HTTPConnection, http.client.HTTPResponse]:
    parts = urlsplit(url)
    host = parts.hostname or ""
    path_and_query = parts.path or "/"
    if parts.query:
        path_and_query = f"{path_and_query}?{parts.query}"
    if parts.scheme.lower() == "https":
        ctx = ssl_context if ssl_context is not None else ssl.create_default_context()
        port = parts.port or 443
        conn: http.client.HTTPConnection = http.client.HTTPSConnection(
            host, port, timeout=timeout, context=ctx
        )
    elif parts.scheme.lower() == "http":
        port = parts.port or 80
        conn = http.client.HTTPConnection(host, port, timeout=timeout)
    else:
        raise ValueError(f"unsupported scheme: {parts.scheme}")
    try:
        conn.request("GET", path_and_query, headers=headers)
        resp = conn.getresponse()
        return conn, resp
    except Exception:
        try:
            conn.close()
        except Exception:
            pass
        raise


def _report_progress(
    on_progress: Optional[Callable[[DownloadProgress], None]],
    received: int,
    total: int,
    mbps: float,
    stage: str,
) -> None:
    if on_progress is None:
        return
    pct = min(100.0, max(0.0, (received * 100.0) / total)) if total > 0 else 0.0
    on_progress(
        DownloadProgress(
            bytes_received=received,
            total_bytes=total,
            percent=pct,
            megabytes_per_second=mbps,
            stage=stage,
        )
    )


def download_iso_resumable(
    url: str,
    destination_directory: str,
    expected_sha256: Optional[str] = None,
    on_progress: Optional[Callable[[DownloadProgress], None]] = None,
    cancel_event: Optional[threading.Event] = None,
    options: Optional[DownloadOptions] = None,
) -> DownloadResult:
    """Resumable, fail-closed HTTPS downloader for user-copied official Microsoft ISO links."""
    opts = options if options is not None else DownloadOptions()
    validator = opts.url_validator if opts.url_validator is not None else validate_microsoft_iso_url
    free_space_fn = opts.free_space_provider if opts.free_space_provider is not None else _default_free_space
    now_fn = opts.utc_now_provider if opts.utc_now_provider is not None else (lambda: datetime.now(timezone.utc))

    res = DownloadResult()
    ok, current_url, safe_name, refusal_code = validator(url, now_fn())
    if not ok or not current_url or not safe_name:
        res.refusal_code = refusal_code or "url-invalid"
        res.detail = f"URL failed validation: {res.refusal_code}"
        return res

    normalized_expected_sha: Optional[str] = None
    if expected_sha256 and expected_sha256.strip():
        sha_ok, hex64 = normalize_sha256_input(expected_sha256)
        if not sha_ok or not hex64:
            res.refusal_code = "checksum-invalid"
            res.detail = "verification checksum must be 64 hexadecimal characters"
            return res
        normalized_expected_sha = hex64

    if not destination_directory or not destination_directory.strip():
        res.refusal_code = "download-dir-invalid"
        res.detail = "destination directory is missing"
        return res
    if os.path.islink(destination_directory):
        res.refusal_code = "symlink-refused"
        res.detail = "refusing to write into symlinked destination directory"
        return res
    try:
        os.makedirs(destination_directory, exist_ok=True)
    except OSError as exc:
        res.refusal_code = "download-dir-invalid"
        res.detail = str(exc)
        return res
    if os.path.islink(destination_directory):
        res.refusal_code = "symlink-refused"
        res.detail = "refusing to write into symlinked destination directory"
        return res

    try:
        final_path = _ensure_path_inside(destination_directory, safe_name)
        part_path = _ensure_path_inside(destination_directory, safe_name + ".part")
        meta_path = _ensure_path_inside(destination_directory, safe_name + ".part.meta")
    except ValueError as exc:
        res.refusal_code = "url-not-iso"
        res.detail = str(exc)
        return res

    for candidate_path in (final_path, part_path, meta_path):
        if os.path.islink(candidate_path):
            res.refusal_code = "symlink-refused"
            res.detail = f"refusing symlinked download target: {os.path.basename(candidate_path)}"
            return res

    _report_progress(on_progress, 0, 0, 0.0, "connecting")

    conn: Optional[http.client.HTTPConnection] = None
    resp: Optional[http.client.HTTPResponse] = None
    retried_range = False
    active_conn_lock = threading.Lock()
    active_conn_ref: List[Optional[http.client.HTTPConnection]] = [None]
    watcher_stop = threading.Event()

    def _set_active_conn(c: Optional[http.client.HTTPConnection]) -> None:
        with active_conn_lock:
            active_conn_ref[0] = c

    def _cancel_watcher() -> None:
        assert cancel_event is not None
        while not watcher_stop.is_set():
            if cancel_event.wait(0.1):
                with active_conn_lock:
                    c = active_conn_ref[0]
                if c is not None:
                    try:
                        c.close()
                    except Exception:
                        pass
                return

    if cancel_event is not None:
        threading.Thread(target=_cancel_watcher, daemon=True).start()

    try:
        while True:
            resume_offset = 0
            saved_meta: Optional[_PartMeta] = None
            if os.path.islink(part_path) or os.path.islink(meta_path):
                res.refusal_code = "symlink-refused"
                res.detail = "refusing symlinked partial download file"
                return res
            if os.path.isfile(part_path):
                size_on_disk = os.path.getsize(part_path)
                cand_meta = _read_part_meta(meta_path)
                # Only resume with Range when we have a validator (ETag or Last-Modified) for If-Range.
                if size_on_disk > 0 and cand_meta is not None and (cand_meta.etag or cand_meta.last_modified):
                    resume_offset = size_on_disk
                    saved_meta = cand_meta
                else:
                    _try_unlink(part_path)
                    _try_unlink(meta_path)

            hop_url = current_url
            hops = 0
            conn = None
            resp = None

            while True:
                if cancel_event is not None and cancel_event.is_set():
                    res.cancelled = True
                    res.refusal_code = "cancelled"
                    return res

                # Re-validate EVERY hop against the strict Microsoft allowlist and P1 expiry!
                hop_ok, checked_url, _ignored_name, hop_refusal = validator(hop_url, now_fn())
                if not hop_ok or not checked_url:
                    res.refusal_code = hop_refusal or "url-host-not-allowed"
                    res.detail = f"redirect target refused: {res.refusal_code}"
                    return res

                req_headers = {"User-Agent": USER_AGENT}
                if resume_offset > 0 and saved_meta is not None and (saved_meta.etag or saved_meta.last_modified):
                    req_headers["Range"] = f"bytes={resume_offset}-"
                    if saved_meta.etag:
                        req_headers["If-Range"] = saved_meta.etag
                    elif saved_meta.last_modified:
                        req_headers["If-Range"] = saved_meta.last_modified

                try:
                    hop_conn, hop_resp = _open_http_request(
                        checked_url, req_headers, opts.timeout_seconds, opts.ssl_context
                    )
                    _set_active_conn(hop_conn)
                except OSError as exc:
                    if cancel_event is not None and cancel_event.is_set():
                        res.cancelled = True
                        res.refusal_code = "cancelled"
                        return res
                    res.refusal_code = "network-error"
                    res.detail = str(exc)
                    return res

                if hop_resp.status in _REDIRECT_STATUSES:
                    location = hop_resp.getheader("Location")
                    _set_active_conn(None)
                    hop_conn.close()
                    if not location or not location.strip():
                        res.refusal_code = "redirect-invalid"
                        res.detail = "redirect response had no Location header"
                        return res
                    if hops >= opts.max_redirects:
                        res.refusal_code = "redirect-limit"
                        res.detail = "too many redirects"
                        return res
                    hop_url = urljoin(checked_url, location.strip())
                    hops += 1
                    continue

                conn = hop_conn
                resp = hop_resp
                break

            if resp.status == 416 and not retried_range:
                _set_active_conn(None)
                conn.close()
                conn = None
                resp = None
                retried_range = True
                _try_unlink(part_path)
                _try_unlink(meta_path)
                continue
            break

        assert resp is not None and conn is not None

        if resp.status == 206:
            if resume_offset <= 0:
                res.refusal_code = "range-mismatch"
                res.detail = "server returned 206 Partial Content without a range request"
                return res
            cr = parse_content_range(resp.getheader("Content-Range"))
            if cr is None or cr[0] != resume_offset:
                res.refusal_code = "range-mismatch"
                res.detail = "server Content-Range did not match requested resume offset"
                return res
            cr_start, _cr_end, cr_total = cr
            if saved_meta is not None and saved_meta.total_bytes > 0 and cr_total != saved_meta.total_bytes:
                res.refusal_code = "range-mismatch"
                res.detail = "remote file size changed since partial download started"
                return res
            total_bytes = cr_total
            appending = True
        elif resp.status == 200:
            resume_offset = 0
            cl_header = resp.getheader("Content-Length")
            try:
                total_bytes = int(cl_header, 10) if cl_header is not None else -1
            except ValueError:
                total_bytes = -1
            appending = False
        else:
            res.refusal_code = "http-error"
            res.detail = f"HTTP {resp.status}"
            return res

        if total_bytes < opts.min_iso_bytes:
            res.refusal_code = "size-too-small"
            res.detail = "file size is smaller than minimum expected ISO size"
            return res
        if total_bytes > opts.max_iso_bytes:
            res.refusal_code = "size-too-large"
            res.detail = "file size exceeds maximum expected ISO size"
            return res

        remaining_bytes = total_bytes - resume_offset
        if remaining_bytes < 0:
            remaining_bytes = total_bytes
        need_free = remaining_bytes + opts.free_space_buffer_bytes
        try:
            avail_free = free_space_fn(destination_directory)
        except OSError as exc:
            res.refusal_code = "disk-space-low"
            res.detail = str(exc)
            return res
        if avail_free < need_free:
            res.refusal_code = "disk-space-low"
            res.detail = "insufficient free disk space for ISO download"
            return res

        try:
            _write_part_meta(
                meta_path,
                _PartMeta(
                    etag=resp.getheader("ETag"),
                    last_modified=resp.getheader("Last-Modified"),
                    total_bytes=total_bytes,
                ),
            )
        except PermissionError as exc:
            res.refusal_code = "symlink-refused"
            res.detail = str(exc)
            return res

        received = resume_offset
        session_bytes = 0
        start_time = time.monotonic()
        last_report = start_time - 1.0

        try:
            fh_ctx = _open_nofollow(part_path, append=appending)
        except (PermissionError, OSError) as exc:
            if os.path.islink(part_path) or getattr(exc, "errno", None) == getattr(os, "ELOOP", -1):
                res.refusal_code = "symlink-refused"
                res.detail = str(exc)
                return res
            raise

        with fh_ctx as fh:
            _chown_to_invoking_user(part_path)
            while True:
                if cancel_event is not None and cancel_event.is_set():
                    res.cancelled = True
                    res.refusal_code = "cancelled"
                    return res
                try:
                    chunk = resp.read(256 * 1024)
                except OSError as exc:
                    if cancel_event is not None and cancel_event.is_set():
                        res.cancelled = True
                        res.refusal_code = "cancelled"
                        return res
                    res.refusal_code = "network-error"
                    res.detail = str(exc)
                    return res
                if not chunk:
                    break
                fh.write(chunk)
                received += len(chunk)
                session_bytes += len(chunk)
                if received > total_bytes:
                    res.refusal_code = "size-too-large"
                    res.detail = "response exceeded declared Content-Length"
                    return res
                now_t = time.monotonic()
                if (now_t - last_report) >= 0.2 or received == total_bytes:
                    last_report = now_t
                    elapsed = now_t - start_time
                    mbps = (session_bytes / (1024.0 * 1024.0)) / elapsed if elapsed > 0 else 0.0
                    _report_progress(on_progress, received, total_bytes, mbps, "downloading")
            fh.flush()

        _set_active_conn(None)
        conn.close()
        conn = None
        resp = None

        if not os.path.isfile(part_path) or os.path.getsize(part_path) != total_bytes:
            res.refusal_code = "download-incomplete"
            res.detail = "downloaded file size did not match expected total"
            return res

        _report_progress(on_progress, total_bytes, total_bytes, 0.0, "verifying")
        actual_sha = _compute_sha256_streaming(part_path, cancel_event)
        if actual_sha is None:
            if cancel_event is not None and cancel_event.is_set():
                res.cancelled = True
                res.refusal_code = "cancelled"
                return res
            res.refusal_code = "checksum-failed"
            res.detail = "could not hash downloaded file"
            return res
        res.computed_sha256 = actual_sha

        if normalized_expected_sha is not None and actual_sha.upper() != normalized_expected_sha.upper():
            # Fail CLOSED: delete .part and .part.meta, NEVER rename to .iso!
            _try_unlink(part_path)
            _try_unlink(meta_path)
            res.refusal_code = "checksum-mismatch"
            res.detail = "downloaded file checksum did not match expected value"
            return res

        if os.path.islink(final_path) or os.path.islink(part_path):
            res.refusal_code = "symlink-refused"
            res.detail = "refusing atomic rename involving symlink"
            return res
        os.replace(part_path, final_path)
        _chown_to_invoking_user(final_path)
        _try_unlink(meta_path)
        res.ok = True
        res.final_path = final_path
        return res
    except Exception as exc:
        if cancel_event is not None and cancel_event.is_set():
            res.cancelled = True
            res.refusal_code = "cancelled"
            return res
        res.refusal_code = "network-error"
        res.detail = str(exc)
        return res
    finally:
        watcher_stop.set()
        _set_active_conn(None)
        if conn is not None:
            try:
                conn.close()
            except Exception:
                pass
