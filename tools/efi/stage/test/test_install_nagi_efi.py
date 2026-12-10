#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Host tests for tools/efi/stage/install-nagi-efi.sh (standalone Linux Nagi EFI installer)."""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "install-nagi-efi.sh"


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
        cfg_text = (esp / "EFI" / "BC250" / "bc250-stage.cfg").read_text(encoding="ascii")
        check("sb.windows=0\n" in cfg_text, "Linux install sets sb.windows=0")
        check("sb.mode=audit\n" in cfg_text, "default sb.mode is audit")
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

        # 5. Configure preserves existing next= when --next is omitted.
        r = run_installer(sh, "configure", "--esp", esp_arg, "--sb-mode", "enforce", "--ui-timeout", "4000")
        check(r.returncode == 0, f"configure exited {r.returncode}: {r.stderr}")
        cfg_text = (esp / "EFI" / "BC250" / "bc250-stage.cfg").read_text(encoding="ascii")
        check("ui.timeout_ms=4000\n" in cfg_text, "configure updated ui.timeout_ms")
        check("next=\\EFI\\fedora\\grubx64.efi\n" in cfg_text, "configure preserved existing next=")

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
