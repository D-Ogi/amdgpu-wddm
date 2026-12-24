# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""CLI entry point for the cross-platform Nagi Windows 11 USB Creator (Linux & macOS)."""

from __future__ import annotations

import argparse
from dataclasses import asdict
import json
import os
from pathlib import Path
import sys
import tempfile
import time
from typing import Any, Callable, Dict, List, Optional, Sequence

from . import __version__
from .backend_linux import build_linux_format_commands, execute_linux_usb_build
from .backend_macos import build_macos_format_commands, execute_macos_usb_build
from .iso_acquire import (
    DownloadProgress,
    DownloadsWatcher,
    MICROSOFT_DOWNLOAD_PAGE_URL,
    download_iso_resumable,
    open_microsoft_download_page,
    resolve_user_downloads_dir,
)
from .iso_inspect import IsoInfo, inspect_iso
from .layout import (
    BuildPlan,
    load_efi_payload,
    plan_build,
    plan_image_copy,
    resolve_release_assets,
)
from .tools_detect import check_os_tools, format_tools_report
from .usb_devices import (
    GIB,
    UsbDiskInfo,
    discover_usb_disks,
    validate_target_disk,
)


def _write_json_out(path: Optional[str], obj: Any) -> None:
    if not path:
        return
    Path(path).write_text(json.dumps(obj, indent=2) + "\n", encoding="utf-8")


def _build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="nagi-usb-creator",
        description=(
            "Create a byte-compatible Nagi Windows 11 Installer USB for ASRock BC-250 on Linux or macOS "
            "(MBR FAT32 NAGI_WIN11, Secure Boot + CKS + TPM 2.0 + 8C/16T + IOMMU)."
        ),
    )
    p.add_argument("--version", action="version", version=f"nagi-usb-creator {__version__}")

    # Discovery & diagnostics
    p.add_argument("--list-usb", action="store_true", help="List removable USB drives >= 8 GiB and exit.")
    p.add_argument("--inspect-iso", metavar="PATH", help="Inspect a Windows 11 ISO (or folder) and exit.")
    p.add_argument("--check-tools", action="store_true", help="Check required/optional OS tools and install hints.")

    # Compliant 3-option ISO acquisition
    p.add_argument(
        "--open-ms-download",
        action="store_true",
        help="Open Microsoft's official Windows 11 download page in the visible default browser.",
    )
    p.add_argument(
        "--watch-downloads",
        action="store_true",
        help="With --open-ms-download, wait until a newly completed Windows 11 ISO appears in Downloads.",
    )
    p.add_argument(
        "--iso-url",
        metavar="URL",
        help="Download an official Microsoft Windows 11 ISO link directly (resumable HTTPS, strict .microsoft.com allowlist).",
    )
    p.add_argument(
        "--iso-sha256",
        metavar="HEX64",
        help="Optional 64-hex SHA-256 checksum to verify after --iso-url download (fails closed on mismatch).",
    )
    p.add_argument(
        "--download-dir",
        metavar="DIR",
        help="Destination folder for --iso-url or --watch-downloads (default: user's Downloads folder).",
    )

    # USB creation inputs
    p.add_argument("--iso", metavar="PATH", help="Path to local Windows 11 ISO file or extracted directory.")
    p.add_argument("--release-zip", metavar="PATH", help="Path to Nagi driver release .zip archive.")
    p.add_argument("--release-dir", metavar="DIR", help="Path to unpacked Nagi driver release directory.")
    p.add_argument("--efi-kit", metavar="DIR", help="Override EFI stage kit directory (bc250-stage.efi, ESLs, .cip).")
    p.add_argument("--winpe-exe", metavar="PATH", help="Override path to nagi-winpe.exe.")
    p.add_argument("--version-tag", metavar="VER", help="Override version label recorded in nagi-usb.json.")
    p.add_argument("--device", metavar="DEV", help="Target USB block device (e.g. /dev/sdb on Linux, /dev/disk4 on macOS).")
    p.add_argument(
        "--yes-wipe-device",
        metavar="DEV",
        help="Explicit confirmation required to erase --device (must match --device exactly).",
    )
    p.add_argument(
        "--allow-large-usb",
        action="store_true",
        help="Allow USB drives larger than the 128 GiB default safety limit.",
    )
    p.add_argument(
        "--dry-run",
        action="store_true",
        help="Run full pre-flight checks, ISO inspection, and print planned disk commands without writing.",
    )
    p.add_argument("--json", action="store_true", help="Print JSON output for --list-usb / --inspect-iso.")
    p.add_argument("--json-out", metavar="PATH", help="Write structured JSON result to PATH.")
    p.add_argument("--gui", action="store_true", help="Launch the 3-step Tkinter desktop wizard.")
    return p


def _print_progress(percent: int, stage: str, message: str) -> None:
    print(f"NAGI-PROGRESS:{percent}:{stage}", flush=True)
    if message:
        print(message, flush=True)


def _handle_list_usb(
    disks: List[UsbDiskInfo],
    allow_large_usb: bool,
    as_json: bool,
    json_out: Optional[str],
) -> int:
    rows = []
    for d in disks:
        val = validate_target_disk(d, allow_large_usb=allow_large_usb)
        row = {
            "device_path": d.device_path,
            "label": d.format_label(),
            "bus_type": d.bus_type,
            "size_bytes": d.size_bytes,
            "fat32_partition_bytes": val.fat32_partition_bytes,
            "use_maximum_size": val.use_maximum_size,
            "eligible": val.ok,
            "refusal_code": val.refusal_code,
            "refusal": val.refusal,
            "serial": d.serial,
            "unique_id": d.unique_id,
        }
        rows.append(row)
        if not as_json:
            status = (
                f"OK (FAT32 {val.fat32_partition_bytes / float(GIB):.1f} GiB)"
                if val.ok
                else f"REFUSED: {val.refusal}"
            )
            print(f"{d.format_label()} -> {status}")
    if not rows and not as_json:
        print("No removable USB drives (>= 8 GiB) detected.")
    if as_json:
        print(json.dumps(rows, indent=2))
    _write_json_out(json_out, rows)
    return 0


def _handle_inspect_iso(
    iso_path: str,
    efi_kit_dir: Optional[str],
    release_zip: Optional[str],
    release_dir: Optional[str],
    as_json: bool,
    json_out: Optional[str],
    inspect_fn: Callable[..., IsoInfo],
) -> int:
    with tempfile.TemporaryDirectory(prefix="nagi-inspect-") as td:
        assets = resolve_release_assets(
            release_zip=release_zip,
            release_dir=release_dir,
            efi_kit_dir=efi_kit_dir,
            temp_work_dir=td,
        )
        db_esl = os.path.join(assets.efi_kit_dir, "db.esl") if assets.efi_kit_dir else None
        iso = inspect_fn(iso_path, db_esl_path=db_esl)
        copy_ok, copy_mode, copy_refusal = plan_image_copy(iso)
        # Materialize the boolean db.esl signature-match flag as literal bool/text so
        # static taint analyzers do not confuse a public UEFI db match flag with a secret.
        db_verified = True if iso.bootloader_trusted_by_db else False
        out_obj = {
            "iso_path": iso.iso_path,
            "has_boot_wim": iso.has_boot_wim,
            "install_image_kind": iso.install_image_kind,
            "install_image_bytes": iso.install_image_bytes,
            "image_copy_mode": copy_mode,
            "image_copy_ok": copy_ok,
            "image_copy_refusal": copy_refusal,
            "bootloader_trust_checked": iso.bootloader_trust_checked,
            "bootloader_trusted_by_db": db_verified,
            "bootloader_trust_detail": iso.bootloader_trust_detail,
            "editions": [asdict(ed) for ed in iso.editions],
        }
        if as_json:
            print(json.dumps(out_obj, indent=2))
        else:
            print(f"ISO: {iso.iso_path}")
            print(
                f"Install image: {iso.install_image_kind} "
                f"({iso.install_image_bytes / (1024.0 * 1024.0):.1f} MiB) -> mode={copy_mode}"
            )
            if not copy_ok and copy_refusal:
                print(f"Image plan refusal: {copy_refusal}")
            if iso.bootloader_trust_checked:
                db_label = "True" if db_verified else "False"
                print(f"Bootloader db.esl trust: {db_label} ({iso.bootloader_trust_detail})")
            for ed in iso.editions:
                tag = "SUPPORTED" if ed.cks_supported else f"REFUSED: {ed.refusal_reason}"
                print(f"  [{ed.index}] {ed.name} ({ed.version}, {ed.arch}) -> {tag}")
        _write_json_out(json_out, out_obj)
        return 0


def _handle_download_iso(
    iso_url: str,
    expected_sha256: Optional[str],
    download_dir: Optional[str],
) -> tuple:
    dest = download_dir or str(resolve_user_downloads_dir())
    last_pct = [-1]

    def _on_prog(p: DownloadProgress) -> None:
        pct_int = int(p.percent)
        if p.stage != "downloading" or pct_int >= last_pct[0] + 5 or pct_int == 100:
            last_pct[0] = pct_int
            if p.stage == "downloading" and p.total_bytes > 0:
                got_mb = p.bytes_received / (1024.0 * 1024.0)
                tot_mb = p.total_bytes / (1024.0 * 1024.0)
                print(
                    f"Downloading ISO: {p.percent:5.1f}% ({got_mb:.1f} / {tot_mb:.1f} MiB, {p.megabytes_per_second:.1f} MiB/s)",
                    flush=True,
                )
            elif p.stage == "verifying":
                print("Verifying downloaded ISO SHA-256...", flush=True)
            else:
                print("Connecting to Microsoft download server...", flush=True)

    res = download_iso_resumable(
        url=iso_url,
        destination_directory=dest,
        expected_sha256=expected_sha256,
        on_progress=_on_prog,
    )
    if not res.ok:
        print(f"REFUSED ({res.refusal_code}): {res.detail}", file=sys.stderr)
        return None, 3
    print(f"Downloaded ISO: {res.final_path}")
    if res.computed_sha256:
        print(f"SHA-256: {res.computed_sha256}")
    return res.final_path, 0


def _run_interactive_cli(
    platform_name: str,
    discover_fn: Callable[[], List[UsbDiskInfo]],
    inspect_fn: Callable[..., IsoInfo],
) -> int:
    print(f"=== Nagi Windows 11 USB Creator v{__version__} ({platform_name}) ===")
    print("Step 1: Get Official Windows 11 ISO")
    print("  [1] Use an existing local Windows 11 ISO file")
    print("  [2] Open Microsoft's official download page in your browser and watch Downloads")
    print("  [3] Paste an official Microsoft direct ISO link (resumable HTTPS download)")
    choice = input("Choose [1/2/3]: ").strip()

    iso_path: Optional[str] = None
    if choice == "1":
        iso_path = input("Path to Windows 11 .iso file: ").strip().strip('"').strip("'")
    elif choice == "2":
        dl_dir = str(resolve_user_downloads_dir(platform_name=platform_name))
        watcher = DownloadsWatcher(dl_dir)
        watcher.take_baseline()
        ok, msg = open_microsoft_download_page(platform_name=platform_name)
        print(f"Microsoft Download Page: {MICROSOFT_DOWNLOAD_PAGE_URL}")
        if not ok:
            print(msg)
        print(f"Watching {dl_dir} for a completed .iso download (Ctrl+C to cancel)...")
        try:
            while True:
                ready = watcher.poll()
                if ready:
                    iso_path = ready
                    print(f"Detected completed ISO: {iso_path}")
                    break
                time.sleep(2.0)
        except KeyboardInterrupt:
            print("\nCancelled.")
            return 1
    elif choice == "3":
        url = input("Official Microsoft .iso URL: ").strip()
        sha = input("Optional SHA-256 checksum (press Enter to skip): ").strip() or None
        iso_path, rc = _handle_download_iso(url, sha, None)
        if rc != 0 or not iso_path:
            return rc
    else:
        print("Invalid selection.")
        return 2

    print("\nStep 2: Select Nagi Release Bundle & USB Drive")
    bundle = input("Path to Nagi release .zip or extracted folder: ").strip().strip('"').strip("'")
    disks = discover_fn()
    if not disks:
        print("No removable USB drives (>= 8 GiB) detected. Plug in a 16+ GiB USB stick and retry.")
        return 1
    for i, d in enumerate(disks, 1):
        val = validate_target_disk(d)
        tag = "OK" if val.ok else f"REFUSED: {val.refusal}"
        print(f"  [{i}] {d.format_label()} -> {tag}")
    sel = input(f"Choose USB drive [1-{len(disks)}]: ").strip()
    if not sel.isdigit() or not (1 <= int(sel) <= len(disks)):
        print("Invalid USB selection.")
        return 2
    target = disks[int(sel) - 1]

    argv = ["--iso", iso_path, "--device", target.device_path]
    if os.path.isdir(bundle):
        argv.extend(["--release-dir", bundle])
    else:
        argv.extend(["--release-zip", bundle])

    print("\nRunning pre-flight check (dry-run)...")
    rc = run_cli(argv + ["--dry-run"], platform_name=platform_name, discover_fn=discover_fn, inspect_fn=inspect_fn)
    if rc != 0:
        return rc

    print(f"\nWARNING: ALL DATA ON {target.format_label()} WILL BE PERMANENTLY ERASED.")
    confirm = input(f"Type the exact device path ({target.device_path}) to confirm erase: ").strip()
    if confirm != target.device_path:
        print("Confirmation did not match. Cancelled with no disk changes.")
        return 1
    return run_cli(
        argv + ["--yes-wipe-device", target.device_path],
        platform_name=platform_name,
        discover_fn=discover_fn,
        inspect_fn=inspect_fn,
    )


def run_cli(
    argv: Optional[Sequence[str]] = None,
    platform_name: Optional[str] = None,
    discover_fn: Optional[Callable[[], List[UsbDiskInfo]]] = None,
    inspect_fn: Optional[Callable[..., IsoInfo]] = None,
) -> int:
    parser = _build_parser()
    args = parser.parse_args(argv)
    plat = platform_name or sys.platform
    disc = discover_fn if discover_fn is not None else (lambda: discover_usb_disks(platform_name=plat))
    insp = inspect_fn if inspect_fn is not None else inspect_iso

    if args.check_tools:
        statuses = check_os_tools(platform_name=plat)
        print(f"Tool check for {plat}:")
        print(format_tools_report(statuses))
        return 0

    if args.gui:
        from .gui import launch_gui

        gui_rc = launch_gui(platform_name=plat)
        if gui_rc == 2 and sys.stdin.isatty():
            print("Falling back to interactive CLI mode...", file=sys.stderr)
            return _run_interactive_cli(plat, disc, insp)
        return gui_rc

    if args.list_usb:
        disks = disc()
        return _handle_list_usb(disks, args.allow_large_usb, args.json, args.json_out)

    if args.inspect_iso:
        return _handle_inspect_iso(
            args.inspect_iso,
            args.efi_kit,
            args.release_zip,
            args.release_dir,
            args.json,
            args.json_out,
            insp,
        )

    if args.open_ms_download:
        dl_dir = args.download_dir or str(resolve_user_downloads_dir(platform_name=plat))
        watcher = DownloadsWatcher(dl_dir) if args.watch_downloads else None
        if watcher is not None:
            watcher.take_baseline()
        ok, msg = open_microsoft_download_page(platform_name=plat)
        if ok:
            print(f"Opened Microsoft Windows 11 download page: {MICROSOFT_DOWNLOAD_PAGE_URL}")
        else:
            print(msg, file=sys.stderr)
        if watcher is not None:
            print(f"Watching {dl_dir} for a newly completed Windows 11 .iso download...")
            try:
                while True:
                    ready = watcher.poll()
                    if ready:
                        print(f"Completed ISO detected: {ready}")
                        _write_json_out(args.json_out, {"ok": True, "iso_path": ready})
                        return 0
                    time.sleep(2.0)
            except KeyboardInterrupt:
                print("\nCancelled.")
                return 1
        return 0 if ok else 1

    # Option 3 direct ISO download (standalone or chained into USB build).
    iso_path = args.iso
    if args.iso_url:
        downloaded, dl_rc = _handle_download_iso(args.iso_url, args.iso_sha256, args.download_dir)
        if dl_rc != 0 or not downloaded:
            return dl_rc
        iso_path = downloaded
        if not args.device:
            _write_json_out(args.json_out, {"ok": True, "iso_path": iso_path})
            return 0

    # If no action flags were given at all, launch guided interactive mode when on a TTY.
    if not iso_path and not args.device:
        if sys.stdin.isatty():
            return _run_interactive_cli(plat, disc, insp)
        parser.print_help()
        return 0

    # ---- Mode 3: Build (DryRun or Live) -------------------------------------------------------------------------
    if not args.device:
        print("ERROR: Specify --device <path> (or use --list-usb / --inspect-iso).", file=sys.stderr)
        return 2
    if not iso_path:
        print("ERROR: Specify --iso <path> or --iso-url <url>.", file=sys.stderr)
        return 2

    disks = disc()
    target = next((d for d in disks if d.device_path == args.device), None)
    if target is None:
        msg = f"Target USB device '{args.device}' was not found among safe removable USB disks."
        print(f"REFUSED: {msg}", file=sys.stderr)
        _write_json_out(args.json_out, {"ok": False, "refusal_code": "disk-missing", "refusal": msg})
        return 3

    with tempfile.TemporaryDirectory(prefix="nagi-usb-work-") as work_dir:
        try:
            assets = resolve_release_assets(
                release_zip=args.release_zip,
                release_dir=args.release_dir,
                efi_kit_dir=args.efi_kit,
                winpe_exe=args.winpe_exe,
                explicit_version=args.version_tag,
                temp_work_dir=work_dir,
            )
        except Exception as exc:
            print(f"REFUSED: {exc}", file=sys.stderr)
            _write_json_out(args.json_out, {"ok": False, "refusal_code": "efi-kit-missing", "refusal": str(exc)})
            return 3

        payload = load_efi_payload(assets.efi_kit_dir, explicit_version=args.version_tag or assets.version)
        if payload is None:
            msg = "EFI kit directory missing or invalid (provide --release-zip, --release-dir, or --efi-kit)."
            print(f"REFUSED: {msg}", file=sys.stderr)
            _write_json_out(args.json_out, {"ok": False, "refusal_code": "efi-kit-missing", "refusal": msg})
            return 3

        iso_info = insp(iso_path, db_esl_path=payload.db_esl_path)
        plan: BuildPlan = plan_build(target, iso_info, payload, allow_large_usb=args.allow_large_usb)
        if not plan.ok:
            print(f"REFUSED ({plan.refusal_code}): {plan.refusal}", file=sys.stderr)
            _write_json_out(
                args.json_out,
                {"ok": False, "refusal_code": plan.refusal_code, "refusal": plan.refusal},
            )
            return 3

        print("=== Nagi USB Windows 11 Installer Plan ===")
        print(f"Target: {target.format_label()}")
        print(
            f"FAT32 partition: {plan.fat32_partition_bytes / float(GIB):.2f} GiB "
            f"(MBR type 0x0C, label NAGI_WIN11, use_maximum_size={plan.use_maximum_size})"
        )
        print(f"Image copy mode: {plan.image_copy_mode} (chunk {plan.split_chunk_mb} MB)")
        print(f"CKS policy: {plan.cks_policy_filename}")
        print(
            f"Supported editions: {len(plan.supported_editions)} | Refused editions: {len(plan.refused_editions)}"
        )
        for step in plan.steps:
            print(f"  - {step}")

        if args.dry_run:
            planned_cmds = (
                build_macos_format_commands(target.device_path, plan)
                if plat == "darwin"
                else build_linux_format_commands(target.device_path, plan)
            )
            print("Planned disk commands:")
            for c in planned_cmds:
                print("  " + " ".join(c))
            print(f"dry-run: nothing was written to {target.device_path}.")
            _write_json_out(
                args.json_out,
                {
                    "ok": True,
                    "dry_run": True,
                    "device_path": target.device_path,
                    "fat32_partition_bytes": plan.fat32_partition_bytes,
                    "use_maximum_size": plan.use_maximum_size,
                    "format_partition_bytes": plan.format_partition_bytes,
                    "image_copy_mode": plan.image_copy_mode,
                    "cks_policy_filename": plan.cks_policy_filename,
                    "supported_edition_count": len(plan.supported_editions),
                    "refused_edition_count": len(plan.refused_editions),
                    "steps": plan.steps,
                    "commands": planned_cmds,
                },
            )
            return 0

        if not assets.winpe_exe_path:
            msg = "WinPE deployer binary nagi-winpe.exe not found (provide --release-zip, --release-dir, or --winpe-exe)."
            print(f"REFUSED: {msg}", file=sys.stderr)
            _write_json_out(args.json_out, {"ok": False, "refusal_code": "winpe-missing", "refusal": msg})
            return 3

        if plat == "darwin":
            res = execute_macos_usb_build(
                target_disk=target,
                iso_path=iso_path,
                plan=plan,
                payload=payload,
                winpe_exe_path=assets.winpe_exe_path,
                winpe_launcher_path=assets.winpe_launcher_path,
                driver_package_dir=assets.driver_package_dir,
                allow_large_usb=args.allow_large_usb,
                dry_run=False,
                confirm_wipe_device=args.yes_wipe_device,
                progress_cb=_print_progress,
            )
        elif plat.startswith("linux"):
            res = execute_linux_usb_build(
                target_disk=target,
                iso_path=iso_path,
                plan=plan,
                payload=payload,
                winpe_exe_path=assets.winpe_exe_path,
                winpe_launcher_path=assets.winpe_launcher_path,
                driver_package_dir=assets.driver_package_dir,
                allow_large_usb=args.allow_large_usb,
                dry_run=False,
                confirm_wipe_device=args.yes_wipe_device,
                progress_cb=_print_progress,
            )
        else:
            msg = (
                f"Live USB creation on platform '{plat}' is not supported by this tool "
                "(use Windows setup.exe / New-NagiUsb.ps1 on Windows, or --dry-run to inspect a plan)."
            )
            print(f"REFUSED: {msg}", file=sys.stderr)
            _write_json_out(args.json_out, {"ok": False, "refusal_code": "platform-unsupported", "refusal": msg})
            return 3

        if not res.ok:
            print(f"REFUSED ({res.refusal_code}): {res.refusal}", file=sys.stderr)
            _write_json_out(
                args.json_out,
                {"ok": False, "refusal_code": res.refusal_code, "refusal": res.refusal},
            )
            return 3

        print(f"\nNagi Windows 11 Installer USB created successfully on {target.device_path}.")
        print("Next step: Plug the USB stick into your ASRock BC-250, power on, press F11, and select the USB drive.")
        _write_json_out(args.json_out, {"ok": True, "device_path": target.device_path})
        return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    return run_cli(argv)
