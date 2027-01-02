#!/usr/bin/env python3
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
"""Host tests for tools/efi/stage/install-nagi-efi.sh (standalone Linux Nagi EFI installer)."""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "install-nagi-efi.sh"
# The terms that go on a disk with the loader: the script compares the bytes, so the test kit gets the real file.
TERMS = Path(__file__).resolve().parents[4] / "LICENSE-EFI-TPM.md"


def find_posix_sh() -> str:
    candidates = [
        r"C:\Program Files\Git\usr\bin\sh.exe",
        r"C:\Program Files\Git\bin\sh.exe",
        shutil.which("sh"),
    ]
    for c in candidates:
        if c and os.path.isfile(c):
            return c
    raise RuntimeError("POSIX sh not found for running install-nagi-efi.sh tests")


def to_posix(p: Path) -> str:
    s = str(p).replace("\\", "/")
    if len(s) >= 2 and s[1] == ":":
        return f"/{s[0].lower()}{s[2:]}"
    return s


def run_installer(sh: str, *args: str) -> subprocess.CompletedProcess:
    env = os.environ.copy()
    sh_dir = os.path.dirname(sh)
    if sh_dir:
        env["PATH"] = sh_dir + os.pathsep + env.get("PATH", "")
    cmd = [sh, to_posix(SCRIPT), *args]
    return subprocess.run(cmd, capture_output=True, text=True, check=False, env=env)


def main() -> int:
    checks = 0
    failures = 0

    def check(cond: bool, msg: str) -> None:
        nonlocal checks, failures
        checks += 1
        if not cond:
            failures += 1
            print(f"FAIL: {msg}")

    # Verify LF-only line endings (no CRLF that would break Linux /bin/sh).
    raw = SCRIPT.read_bytes()
    check(b"\r" not in raw, "install-nagi-efi.sh has LF-only line endings")

    sh = find_posix_sh()
    with tempfile.TemporaryDirectory(prefix="nagi-efi-sh-test-") as td:
        root = Path(td)
        src = root / "kit"
        esp = root / "esp"
        src.mkdir()
        (esp / "EFI" / "systemd").mkdir(parents=True)
        (esp / "EFI" / "BC250" / "tpm").mkdir(parents=True)

        (src / "bc250-stage.efi").write_bytes(b"MZ-FAKE-STAGE")
        (esp / "EFI" / "systemd" / "systemd-bootx64.efi").write_bytes(b"MZ-SD-BOOT")
        tpm_state = esp / "EFI" / "BC250" / "tpm" / "state-a.bin"
        tpm_state.write_bytes(b"BCTS-SEALED-STATE-A")

        esp_arg = to_posix(esp)
        src_arg = to_posix(src)

        # 0. A kit without the additional terms of the loader is refused, and nothing is written.
        r = run_installer(sh, "install", "--esp", esp_arg, "--source", src_arg)
        check(r.returncode != 0 and "LICENSE-EFI-TPM.md not found" in r.stderr, "a kit without the terms is refused")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.efi").exists(), "a refused kit left the ESP untouched")
        shutil.copyfile(TERMS, src / TERMS.name)

        # 1. Dry-run writes nothing to ESP.
        r = run_installer(sh, "install", "--esp", esp_arg, "--source", src_arg, "--dry-run")
        check(r.returncode == 0, f"dry-run install exited {r.returncode}: {r.stderr}")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.efi").exists(), "dry-run did not write stage binary")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.cfg").exists(), "dry-run did not write cfg")
        check(r"next=\EFI\systemd\systemd-bootx64.efi" in r.stdout, "dry-run auto-detected systemd-boot")

        # 2. Enforce mode refused when db.esl / dbx.esl are absent.
        r = run_installer(sh, "install", "--esp", esp_arg, "--source", src_arg, "--sb-mode", "enforce")
        check(r.returncode != 0, "enforce mode refused without db.esl/dbx.esl")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.efi").exists(), "failed enforce left ESP untouched")

        # 3. Full standalone Linux install (auto-detected systemd-boot, sb.windows=0, TPM state preserved).
        r = run_installer(sh, "install", "--esp", esp_arg, "--source", src_arg)
        check(r.returncode == 0, f"install exited {r.returncode}: {r.stderr}")
        check((esp / "EFI" / "BC250" / "bc250-stage.efi").read_bytes() == b"MZ-FAKE-STAGE", "stage binary copied")
        check((esp / "EFI" / "BC250" / TERMS.name).exists(), "the terms are copied with the stage")
        cfg_text = (esp / "EFI" / "BC250" / "bc250-stage.cfg").read_text(encoding="ascii")
        check("sb.windows=0\n" in cfg_text, "Linux install sets sb.windows=0")
        check("sb.mode=audit\n" in cfg_text, "default sb.mode is audit")
        check("ui.timeout_ms=4000\n" in cfg_text, "default ui.timeout_ms is 4000")
        check("tpm=1\n" in cfg_text and "unlock=1\n" in cfg_text and "iommu=1\n" in cfg_text, "modules enabled")
        check("next=\\EFI\\systemd\\systemd-bootx64.efi\n" in cfg_text, "cfg records auto-detected systemd-boot")
        check(tpm_state.read_bytes() == b"BCTS-SEALED-STATE-A", "existing TPM state preserved on install")

        # 4. Enforce install with db.esl + dbx.esl and explicit --next with forward slashes.
        (src / "db.esl").write_bytes(b"FAKE-DB")
        (src / "dbx.esl").write_bytes(b"FAKE-DBX")
        r = run_installer(
            sh, "install", "--esp", esp_arg, "--source", src_arg,
            "--sb-mode", "enforce", "--next", "/EFI/fedora/grubx64.efi",
        )
        check(r.returncode == 0, f"enforce install exited {r.returncode}: {r.stderr}")
        cfg_text = (esp / "EFI" / "BC250" / "bc250-stage.cfg").read_text(encoding="ascii")
        check("sb.mode=enforce\n" in cfg_text, "enforce mode written to cfg")
        check("next=\\EFI\\fedora\\grubx64.efi\n" in cfg_text, "forward slashes normalized to UEFI backslashes")
        check((esp / "EFI" / "BC250" / "db.esl").exists() and (esp / "EFI" / "BC250" / "dbx.esl").exists(), "db/dbx copied")

        # 5. Configure preserves ALL existing unrelated keys (CRLF, whitespace, non-default toggles)
        #    and applies only the explicitly passed CLI flags (M5 regression test).
        cfg_path = esp / "EFI" / "BC250" / "bc250-stage.cfg"
        cfg_path.write_bytes(
            b"sb = 1\r\n"
            b"sb.mode = enforce\r\n"
            b"sb.windows = 0\r\n"
            b"tpm = 0\r\n"
            b"unlock = 0\r\n"
            b"acpi = 0\r\n"
            b"iommu = 0\r\n"
            b"log = line\r\n"
            b"ui.splash = 0\r\n"
            b"ui.timeout_ms = 1500\r\n"
            b"ui.holiday = 1\r\n"
            b"ui.mascot = 0\r\n"
            b"next = \\EFI\\fedora\\grubx64.efi\r\n"
        )
        r = run_installer(sh, "configure", "--esp", esp_arg, "--ui-timeout", "4000")
        check(r.returncode == 0, f"configure exited {r.returncode}: {r.stderr}")
        cfg_text = cfg_path.read_text(encoding="ascii")
        check("ui.timeout_ms=4000\n" in cfg_text, "configure updated ui.timeout_ms")
        check("sb.mode=enforce\n" in cfg_text, "configure preserved sb.mode=enforce")
        check("tpm=0\n" in cfg_text and "unlock=0\n" in cfg_text and "acpi=0\n" in cfg_text and "iommu=0\n" in cfg_text,
              "configure preserved non-default module toggles")
        check("log=line\n" in cfg_text and "ui.splash=0\n" in cfg_text, "configure preserved log and ui.splash")
        check("ui.holiday=1\n" in cfg_text and "ui.mascot=0\n" in cfg_text, "configure preserved ui.holiday and ui.mascot")
        check("next=\\EFI\\fedora\\grubx64.efi\n" in cfg_text, "configure preserved existing next=")

        # 5b. Long Linux UKI --next (>63 chars) accepted; traversal & invalid chars rejected (M3).
        long_uki = "/EFI/Linux/arch-linux-zen-6.12.1-x86_64-unified-kernel-image-fallback.efi"
        r = run_installer(sh, "configure", "--esp", esp_arg, "--next", long_uki)
        check(r.returncode == 0, f"long UKI --next accepted: {r.stderr}")
        check("next=" + long_uki.replace("/", "\\") + "\n" in cfg_path.read_text(encoding="ascii"),
              "long UKI --next written to cfg")
        for bad_next in [
            "/EFI/../evil.efi",
            "/EFI/Linux/..",
            "/EFI/./boot.efi",
            "/EFI//systemd/boot.efi",
            "/EFI/systemd/",
            "/EFI/bad:name.efi",
            "/EFI/bad*name.efi",
            "/EFI/bad?name.efi",
            "/EFI/bad<name>.efi",
            "/EFI/" + "a" * 260 + ".efi",
        ]:
            rb = run_installer(sh, "configure", "--esp", esp_arg, "--next", bad_next)
            check(rb.returncode != 0, f"rejected bad --next: {bad_next}")

        # 5c. Usage output does not include shebang, SPDX, or set -eu (S5).
        rh = run_installer(sh, "--help")
        check(rh.returncode == 0 and "#!/bin/sh" not in rh.stdout and "SPDX-License-Identifier" not in rh.stdout
              and "set -eu" not in rh.stdout and "Usage:" in rh.stdout and "--help" in rh.stdout,
              "usage() prints clean help text only")

        # 5d. Self-chainload loop protection on removable USB BOOTX64.EFI + SteamOS/distro detection (M4).
        esp_usb = root / "esp_usb"
        (esp_usb / "EFI" / "BOOT").mkdir(parents=True)
        (esp_usb / "EFI" / "Microsoft" / "Boot").mkdir(parents=True)
        # Copy identical bc250-stage.efi into BOOT/BOOTX64.EFI: auto-detect must skip it and pick Windows Boot Manager.
        (esp_usb / "EFI" / "BOOT" / "BOOTX64.EFI").write_bytes(b"MZ-FAKE-STAGE")
        (esp_usb / "EFI" / "Microsoft" / "Boot" / "bootmgfw.efi").write_bytes(b"MZ-WIN-BOOTMGR")
        r = run_installer(sh, "install", "--esp", to_posix(esp_usb), "--source", src_arg, "--dry-run")
        check(r.returncode == 0 and r"next=\EFI\Microsoft\Boot\bootmgfw.efi" in r.stdout,
              "auto-detect skips BOOT/BOOTX64.EFI when identical to bc250-stage.efi")

        esp_steam = root / "esp_steam"
        (esp_steam / "EFI" / "steamos").mkdir(parents=True)
        (esp_steam / "EFI" / "steamos" / "steamcl.efi").write_bytes(b"MZ-STEAMOS")
        r = run_installer(sh, "install", "--esp", to_posix(esp_steam), "--source", src_arg, "--dry-run")
        check(r.returncode == 0 and r"next=\EFI\steamos\steamcl.efi" in r.stdout,
              "auto-detect recognizes SteamOS steamcl.efi")

        # 6. Status reports installed stage and TPM state.
        r = run_installer(sh, "status", "--esp", esp_arg)
        check(r.returncode == 0, f"status exited {r.returncode}: {r.stderr}")
        check("stage: installed" in r.stdout and "state-a.bin=present" in r.stdout, "status shows stage and TPM state")

        # 7. Uninstall removes stage files but PRESERVES EFI/BC250/tpm/state-a.bin by default.
        r = run_installer(sh, "uninstall", "--esp", esp_arg)
        check(r.returncode == 0, f"uninstall exited {r.returncode}: {r.stderr}")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.efi").exists(), "uninstall removed stage binary")
        check(not (esp / "EFI" / "BC250" / "bc250-stage.cfg").exists(), "uninstall removed cfg")
        check(tpm_state.read_bytes() == b"BCTS-SEALED-STATE-A", "uninstall preserved TPM state by default")

        # 8. Uninstall with --remove-tpm-state removes TPM directory.
        r = run_installer(sh, "uninstall", "--esp", esp_arg, "--remove-tpm-state")
        check(r.returncode == 0, f"uninstall --remove-tpm-state exited {r.returncode}: {r.stderr}")
        check(not (esp / "EFI" / "BC250" / "tpm").exists(), "--remove-tpm-state removed TPM directory")

    print(f"install-nagi-efi.sh tests: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
