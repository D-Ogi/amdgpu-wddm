# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline unit tests for iso_acquire.py (URL allowlist, resumable downloader, DownloadsWatcher)."""

from __future__ import annotations

from datetime import datetime, timezone
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import os
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from nagi_usb_creator.iso_acquire import (
    DownloadOptions,
    DownloadsWatcher,
    MICROSOFT_DOWNLOAD_PAGE_URL,
    download_iso_resumable,
    is_allowed_microsoft_iso_host,
    normalize_sha256_input,
    open_microsoft_download_page,
    parse_content_range,
    resolve_user_downloads_dir,
    validate_microsoft_iso_url,
)


class TestIsoUrlAndChecksum(unittest.TestCase):
    def test_valid_microsoft_urls_accepted(self) -> None:
        now = datetime(2026, 12, 13, 12, 0, 0, tzinfo=timezone.utc)
        valid_urls = [
            "https://software.download.prss.microsoft.com/dbazure/Win11_24H2_English_x64.iso?t=abc&P1=1900000000",
            "https://software-static.download.prss.microsoft.com/db/Win11_24H2_Polish_x64.iso",
            "https://software.download.microsoft.com/pr/Win11_24H2.ISO",
            "https://download.microsoft.com/download/Win11_24H2_x64.iso",
            "https://download.microsoft.com:443/download/Win11_24H2_x64.iso",
        ]
        for url in valid_urls:
            ok, norm, fname, code = validate_microsoft_iso_url(url, now_utc=now)
            self.assertTrue(ok, f"expected valid URL: {url} (got {code})")
            self.assertIsNotNone(norm)
            self.assertIsNotNone(fname)
            self.assertTrue(fname.lower().endswith(".iso"))
            self.assertIsNone(code)

    def test_invalid_urls_refused_with_exact_codes(self) -> None:
        now = datetime(2026, 12, 13, 12, 0, 0, tzinfo=timezone.utc)
        cases = [
            ("", "url-empty"),
            ("   ", "url-empty"),
            ("https://download.microsoft.com/Win11\n.iso", "url-invalid"),
            ("http://software.download.microsoft.com/Win11_24H2.iso", "url-not-https"),
            ("ftp://software.download.microsoft.com/Win11_24H2.iso", "url-not-https"),
            ("https://user:pass@software.download.microsoft.com/Win11_24H2.iso", "url-userinfo"),
            ("https://software.download.microsoft.com/Win11_24H2.iso#frag", "url-fragment"),
            ("https://software.download.microsoft.com:8443/Win11_24H2.iso", "url-port"),
            ("https://evil-microsoft.com/Win11_24H2.iso", "url-host-not-allowed"),
            ("https://microsoft.com.attacker.tld/Win11_24H2.iso", "url-host-not-allowed"),
            ("https://software.download.microsoft.com.evil.com/Win11_24H2.iso", "url-host-not-allowed"),
            ("https://microsoft.com/Win11_24H2.iso", "url-host-not-allowed"),
            ("https://127.0.0.1/Win11_24H2.iso", "url-host-not-allowed"),
            ("https://software.download.microsoft.com/Win11_24H2.exe", "url-not-iso"),
            ("https://software.download.microsoft.com/a/..%2fWin11_24H2.iso", "url-not-iso"),
            ("https://software.download.microsoft.com/a/..%5cWin11_24H2.iso", "url-not-iso"),
            ("https://software.download.microsoft.com/a/../Win11_24H2.iso", "url-not-iso"),
            ("https://software.download.prss.microsoft.com/db/Win11_24H2.iso?P1=1700000000", "url-expired"),
        ]
        for url, expected_code in cases:
            ok, norm, fname, code = validate_microsoft_iso_url(url, now_utc=now)
            self.assertFalse(ok, f"expected refusal for {url}")
            self.assertIsNone(norm)
            self.assertIsNone(fname)
            self.assertEqual(code, expected_code, f"wrong refusal code for {url}")

    def test_host_allowlist_edge_cases(self) -> None:
        self.assertTrue(is_allowed_microsoft_iso_host("download.microsoft.com"))
        self.assertFalse(is_allowed_microsoft_iso_host("download.microsoft.com."))
        self.assertFalse(is_allowed_microsoft_iso_host(".download.microsoft.com"))
        self.assertFalse(is_allowed_microsoft_iso_host("-bad.microsoft.com"))
        self.assertFalse(is_allowed_microsoft_iso_host("bad_.microsoft.com"))

    def test_normalize_sha256_input(self) -> None:
        raw = "  ab-cd-ef-01 23456789 " + ("a" * 48) + "  "
        ok, hex64 = normalize_sha256_input(raw)
        self.assertTrue(ok)
        self.assertEqual(len(hex64 or ""), 64)
        self.assertTrue((hex64 or "").startswith("ABCDEF0123456789"))

        for bad in ("", "   ", "a" * 63, "a" * 65, "g" * 64):
            ok_b, h_b = normalize_sha256_input(bad)
            self.assertFalse(ok_b)
            self.assertIsNone(h_b)

    def test_resolve_downloads_dir_xdg_and_macos(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            home = Path(td)
            cfg = home / ".config"
            cfg.mkdir()
            (cfg / "user-dirs.dirs").write_text('XDG_DOWNLOAD_DIR="$HOME/Pobrane"\n', encoding="utf-8")
            self.assertEqual(
                resolve_user_downloads_dir(platform_name="linux", env={}, home_dir=home),
                home / "Pobrane",
            )
            self.assertEqual(
                resolve_user_downloads_dir(platform_name="darwin", env={}, home_dir=home),
                home / "Downloads",
            )

    def test_open_microsoft_download_page_uses_visible_browser(self) -> None:
        seen = []
        ok_lin, url_lin = open_microsoft_download_page(
            platform_name="linux",
            env={},
            runner=lambda cmd: seen.append(cmd),
        )
        self.assertTrue(ok_lin)
        self.assertEqual(url_lin, MICROSOFT_DOWNLOAD_PAGE_URL)
        self.assertEqual(seen[-1], ["xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL])

        ok_mac, _ = open_microsoft_download_page(
            platform_name="darwin",
            env={},
            runner=lambda cmd: seen.append(cmd),
        )
        self.assertTrue(ok_mac)
        self.assertEqual(seen[-1], ["open", MICROSOFT_DOWNLOAD_PAGE_URL])

    def test_open_microsoft_download_page_sudo_and_pkexec_uid(self) -> None:
        seen = []
        # Root + SUDO_USER drops privileges with '--' separator.
        ok1, _ = open_microsoft_download_page(
            platform_name="linux",
            env={"SUDO_USER": "alice"},
            runner=lambda cmd: seen.append(cmd),
            is_root_fn=lambda: True,
            name_validator=lambda u: u == "alice",
        )
        self.assertTrue(ok1)
        self.assertEqual(seen[-1], ["sudo", "-u", "alice", "--", "xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL])

        # Root + PKEXEC_UID resolves user via uid_resolver and drops privileges with '--'.
        ok2, _ = open_microsoft_download_page(
            platform_name="linux",
            env={"PKEXEC_UID": "1000"},
            runner=lambda cmd: seen.append(cmd),
            is_root_fn=lambda: True,
            uid_resolver=lambda uid: "bob" if uid == 1000 else None,
            name_validator=lambda u: u == "bob",
        )
        self.assertTrue(ok2)
        self.assertEqual(seen[-1], ["sudo", "-u", "bob", "--", "xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL])

        # macOS root + SUDO_USER uses '--' before 'open'.
        ok3, _ = open_microsoft_download_page(
            platform_name="darwin",
            env={"SUDO_USER": "alice"},
            runner=lambda cmd: seen.append(cmd),
            is_root_fn=lambda: True,
            name_validator=lambda u: u == "alice",
        )
        self.assertTrue(ok3)
        self.assertEqual(seen[-1], ["sudo", "-u", "alice", "--", "open", MICROSOFT_DOWNLOAD_PAGE_URL])

        # Unsafe SUDO_USER value with leading dash or unknown user is rejected (never passed to sudo -u).
        ok4, _ = open_microsoft_download_page(
            platform_name="linux",
            env={"SUDO_USER": "-evil"},
            runner=lambda cmd: seen.append(cmd),
            is_root_fn=lambda: True,
            name_validator=lambda _u: True,
        )
        self.assertTrue(ok4)
        self.assertEqual(seen[-1], ["xdg-open", MICROSOFT_DOWNLOAD_PAGE_URL])


class TestDownloadsWatcher(unittest.TestCase):
    def test_watcher_baseline_temp_files_quiescence_and_lock(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            old_iso = os.path.join(td, "OldWin11.iso")
            Path(old_iso).write_bytes(b"A" * 4096)

            locked = [False]
            watcher = DownloadsWatcher(td, min_iso_bytes=2048, can_open_fn=lambda p: not locked[0])
            watcher.take_baseline()

            self.assertIsNone(watcher.poll())

            # Browser temp file ignored and marks in-progress.
            cr = os.path.join(td, "Win11_24H2.iso.crdownload")
            Path(cr).write_bytes(b"B" * 4096)
            self.assertIsNone(watcher.poll())
            self.assertTrue(watcher.has_in_progress_download)

            # Safari .download bundle directory also ignored and marks in-progress.
            safari_bundle = os.path.join(td, "SafariWin11.iso.download")
            os.makedirs(safari_bundle)
            self.assertIsNone(watcher.poll())
            self.assertTrue(watcher.has_in_progress_download)
            os.rmdir(safari_bundle)

            # Small ISO below threshold ignored.
            tiny = os.path.join(td, "Tiny.iso")
            Path(tiny).write_bytes(b"C" * 512)
            self.assertIsNone(watcher.poll())
            os.unlink(tiny)

            # New ISO with matching .crdownload sibling ignored until temp file disappears.
            new_iso = os.path.join(td, "Win11_24H2.iso")
            Path(new_iso).write_bytes(b"D" * 4096)
            self.assertIsNone(watcher.poll())
            self.assertTrue(watcher.has_in_progress_download)
            os.unlink(cr)

            # First observation requires a second consecutive identical poll.
            self.assertIsNone(watcher.poll())

            # Growing file resets stability counter.
            Path(new_iso).write_bytes(b"E" * 8192)
            self.assertIsNone(watcher.poll())

            # Simulated write-lock still refuses selection on poll 2.
            locked[0] = True
            self.assertIsNone(watcher.poll())

            # Once unlocked and stable, auto-selects.
            locked[0] = False
            ready = watcher.poll()
            self.assertEqual(ready, os.path.abspath(new_iso))
            self.assertFalse(watcher.active)


class TestResumableDownloader(unittest.TestCase):
    def test_parse_content_range(self) -> None:
        self.assertEqual(parse_content_range("bytes 100-199/200"), (100, 199, 200))
        self.assertIsNone(parse_content_range("bytes 200-100/300"))
        self.assertIsNone(parse_content_range("bytes 0-300/300"))
        self.assertIsNone(parse_content_range("items 0-1/2"))

    def test_production_validator_refuses_loopback_http(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            res = download_iso_resumable("http://127.0.0.1:8080/Win11.iso", td)
            self.assertFalse(res.ok)
            self.assertEqual(res.refusal_code, "url-not-https")

    def test_loopback_http_resumable_matrix(self) -> None:
        payload = bytes(((i * 31 + 7) & 0xFF) for i in range(128 * 1024))
        payload_sha = hashlib.sha256(payload).hexdigest().upper()
        seen_headers = {"range": None, "if_range": None}

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format: str, *args: object) -> None:  # noqa: A002
                pass

            def do_GET(self) -> None:  # noqa: N802
                seen_headers["range"] = self.headers.get("Range")
                seen_headers["if_range"] = self.headers.get("If-Range")
                base = f"http://127.0.0.1:{self.server.server_port}"
                if self.path == "/redirect-evil.iso":
                    self.send_response(302)
                    self.send_header("Location", "https://evil.example/Win11.iso")
                    self.end_headers()
                elif self.path == "/redirect-ok.iso":
                    self.send_response(302)
                    self.send_header("Location", f"{base}/Win11_Test.iso")
                    self.end_headers()
                elif self.path == "/redirect-loop.iso":
                    self.send_response(302)
                    self.send_header("Location", f"{base}/redirect-loop.iso")
                    self.end_headers()
                elif self.path == "/bad-range.iso":
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes 0-100/{len(payload)}")
                    self.send_header("Content-Length", "101")
                    self.end_headers()
                    self.wfile.write(payload[:101])
                elif self.path == "/no-range-200.iso":
                    self.send_response(200)
                    self.send_header("ETag", '"v1"')
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                elif self.path == "/Win11_Test.iso":
                    rng = self.headers.get("Range")
                    if rng and rng.lower().startswith("bytes="):
                        start = int(rng[6:].rstrip("-"), 10)
                        body = payload[start:]
                        self.send_response(206)
                        self.send_header("ETag", '"nagi-etag-1"')
                        self.send_header("Content-Range", f"bytes {start}-{len(payload) - 1}/{len(payload)}")
                        self.send_header("Content-Length", str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                    else:
                        self.send_response(200)
                        self.send_header("ETag", '"nagi-etag-1"')
                        self.send_header("Content-Length", str(len(payload)))
                        self.end_headers()
                        self.wfile.write(payload)
                else:
                    self.send_response(404)
                    self.end_headers()

        srv = HTTPServer(("127.0.0.1", 0), Handler)
        port = srv.server_port
        base_url = f"http://127.0.0.1:{port}"
        thread = threading.Thread(target=srv.serve_forever, daemon=True)
        thread.start()

        def loopback_validator(url: str, now_utc: datetime | None):
            # Allow only this test loopback server; still refuse external non-MS hosts.
            if url.startswith(base_url + "/") and url.lower().endswith(".iso"):
                return True, url, os.path.basename(url), None
            return validate_microsoft_iso_url(url, now_utc=now_utc)

        try:
            with tempfile.TemporaryDirectory() as td:
                opts = DownloadOptions(
                    min_iso_bytes=1024,
                    max_iso_bytes=10 * 1024 * 1024,
                    free_space_buffer_bytes=1024,
                    max_redirects=3,
                    url_validator=loopback_validator,
                )

                # 1. Fresh 200 OK download + matching SHA-256.
                d1 = os.path.join(td, "ok200")
                r1 = download_iso_resumable(f"{base_url}/Win11_Test.iso", d1, expected_sha256=payload_sha, options=opts)
                self.assertTrue(r1.ok, f"200 OK failed: {r1.refusal_code} {r1.detail}")
                self.assertEqual(r1.computed_sha256, payload_sha)
                self.assertEqual(Path(r1.final_path or "").read_bytes(), payload)

                # 2. 206 Partial Content resume with Range + If-Range.
                d2 = os.path.join(td, "resume206")
                os.makedirs(d2)
                split = 40 * 1024
                Path(os.path.join(d2, "Win11_Test.iso.part")).write_bytes(payload[:split])
                Path(os.path.join(d2, "Win11_Test.iso.part.meta")).write_text(
                    f'ETag="nagi-etag-1"\nTotalBytes={len(payload)}\n', encoding="utf-8"
                )
                r2 = download_iso_resumable(f"{base_url}/Win11_Test.iso", d2, expected_sha256=payload_sha, options=opts)
                self.assertTrue(r2.ok, f"206 resume failed: {r2.refusal_code} {r2.detail}")
                self.assertEqual(seen_headers["range"], f"bytes={split}-")
                self.assertEqual(seen_headers["if_range"], '"nagi-etag-1"')
                self.assertEqual(Path(r2.final_path or "").read_bytes(), payload)

                # 3. 206 bad Content-Range start fails closed (with valid .part.meta so Range+If-Range is sent).
                d3 = os.path.join(td, "badrange")
                os.makedirs(d3)
                Path(os.path.join(d3, "bad-range.iso.part")).write_bytes(payload[:2048])
                Path(os.path.join(d3, "bad-range.iso.part.meta")).write_text(
                    f'ETag="v1"\nTotalBytes={len(payload)}\n', encoding="utf-8"
                )
                r3 = download_iso_resumable(f"{base_url}/bad-range.iso", d3, options=opts)
                self.assertFalse(r3.ok)
                self.assertEqual(r3.refusal_code, "range-mismatch")
                self.assertFalse(os.path.exists(os.path.join(d3, "bad-range.iso")))

                # 4. 200 OK fallback when resuming with valid .part.meta cleanly restarts from 0.
                d4 = os.path.join(td, "fallback200")
                os.makedirs(d4)
                Path(os.path.join(d4, "no-range-200.iso.part")).write_bytes(b"\x00" * 4096)
                Path(os.path.join(d4, "no-range-200.iso.part.meta")).write_text(
                    f'ETag="v1"\nTotalBytes={len(payload)}\n', encoding="utf-8"
                )
                r4 = download_iso_resumable(f"{base_url}/no-range-200.iso", d4, expected_sha256=payload_sha, options=opts)
                self.assertTrue(r4.ok)
                self.assertEqual(Path(r4.final_path or "").read_bytes(), payload)

                # 4b. Orphaned .part WITHOUT .part.meta (no ETag/Last-Modified) MUST NOT send Range; restarts cleanly from 0!
                d4b = os.path.join(td, "orphan-no-meta")
                os.makedirs(d4b)
                Path(os.path.join(d4b, "Win11_Test.iso.part")).write_bytes(b"\xFF" * 4096)
                seen_headers["range"] = "SENTINEL"
                seen_headers["if_range"] = "SENTINEL"
                r4b = download_iso_resumable(f"{base_url}/Win11_Test.iso", d4b, expected_sha256=payload_sha, options=opts)
                self.assertTrue(r4b.ok, f"orphan restart failed: {r4b.refusal_code} {r4b.detail}")
                self.assertIsNone(seen_headers["range"])
                self.assertIsNone(seen_headers["if_range"])
                self.assertEqual(Path(r4b.final_path or "").read_bytes(), payload)

                # 5. Redirect to allowed target succeeds.
                d5 = os.path.join(td, "redir-ok")
                r5 = download_iso_resumable(f"{base_url}/redirect-ok.iso", d5, expected_sha256=payload_sha, options=opts)
                self.assertTrue(r5.ok)

                # 6. Redirect to non-Microsoft host fails closed!
                d6 = os.path.join(td, "redir-evil")
                r6 = download_iso_resumable(f"{base_url}/redirect-evil.iso", d6, options=opts)
                self.assertFalse(r6.ok)
                self.assertEqual(r6.refusal_code, "url-host-not-allowed")

                # 7. Exceeding max redirects fails closed!
                d7 = os.path.join(td, "redir-loop")
                r7 = download_iso_resumable(f"{base_url}/redirect-loop.iso", d7, options=opts)
                self.assertFalse(r7.ok)
                self.assertEqual(r7.refusal_code, "redirect-limit")

                # 8. SHA-256 mismatch fails closed, deletes .part, NEVER renames to .iso!
                d8 = os.path.join(td, "badsha")
                r8 = download_iso_resumable(
                    f"{base_url}/Win11_Test.iso", d8, expected_sha256="0" * 64, options=opts
                )
                self.assertFalse(r8.ok)
                self.assertEqual(r8.refusal_code, "checksum-mismatch")
                self.assertFalse(os.path.exists(os.path.join(d8, "Win11_Test.iso")))
                self.assertFalse(os.path.exists(os.path.join(d8, "Win11_Test.iso.part")))

                # 9. Free-space guard refuses before writing.
                d9 = os.path.join(td, "lowspace")
                low_opts = DownloadOptions(
                    min_iso_bytes=1024,
                    max_iso_bytes=10 * 1024 * 1024,
                    free_space_buffer_bytes=1024,
                    url_validator=loopback_validator,
                    free_space_provider=lambda _dir: 1024,
                )
                r9 = download_iso_resumable(f"{base_url}/Win11_Test.iso", d9, options=low_opts)
                self.assertFalse(r9.ok)
                self.assertEqual(r9.refusal_code, "disk-space-low")

                # 10. Symlink targets (destination_directory, .part, .part.meta, .iso) fail closed!
                d10 = os.path.join(td, "symlink-check")
                os.makedirs(d10)
                for suffix in ("", "Win11_Test.iso.part", "Win11_Test.iso.part.meta", "Win11_Test.iso"):
                    target_sym = d10 if suffix == "" else os.path.abspath(os.path.join(d10, suffix))
                    with patch("os.path.islink", side_effect=lambda p, t=target_sym: os.path.abspath(p) == os.path.abspath(t)):
                        r_sym = download_iso_resumable(f"{base_url}/Win11_Test.iso", d10, options=opts)
                    self.assertFalse(r_sym.ok, f"expected symlink refusal for {suffix or 'dir'}")
                    self.assertEqual(r_sym.refusal_code, "symlink-refused")
        finally:
            srv.shutdown()
            srv.server_close()


if __name__ == "__main__":
    unittest.main()
