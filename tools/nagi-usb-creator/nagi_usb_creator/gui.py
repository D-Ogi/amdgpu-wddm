# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Dark-themed 3-step Tkinter desktop wizard for Linux and macOS (mirrors Windows setup.exe).

Gracefully falls back to CLI when tkinter or a graphical display is unavailable.
"""

from __future__ import annotations

import os
import sys
import tempfile
import threading
from typing import List, Optional

from . import __version__
from .backend_linux import execute_linux_usb_build
from .backend_macos import execute_macos_usb_build
from .iso_acquire import (
    DownloadProgress,
    DownloadsWatcher,
    MICROSOFT_DOWNLOAD_PAGE_URL,
    download_iso_resumable,
    open_microsoft_download_page,
    resolve_user_downloads_dir,
)
from .iso_inspect import inspect_iso
from .layout import (
    BuildPlan,
    EfiStagePayload,
    ResolvedReleaseAssets,
    load_efi_payload,
    plan_build,
    resolve_release_assets,
)
from .usb_devices import (
    GIB,
    UsbDiskInfo,
    discover_usb_disks,
    validate_target_disk,
)

# Dark palette inspired by the Windows Nagi Setup UI.
_BG = "#14161A"
_PANEL = "#1E2229"
_FG = "#E8ECF2"
_MUTED = "#9AA4B2"
_ACCENT = "#3B82F6"
_DANGER = "#EF4444"
_SUCCESS = "#22C55E"


def launch_gui(platform_name: Optional[str] = None) -> int:
    """Launch the 3-step Tkinter wizard. Returns 2 if Tkinter/GUI is unavailable."""
    try:
        import tkinter as tk
        from tkinter import filedialog, messagebox, ttk
    except ImportError:
        print(
            "Tkinter is not installed in this Python environment "
            "(Linux: 'sudo apt install python3-tk' / 'sudo dnf install python3-tkinter').",
            file=sys.stderr,
        )
        return 2

    plat = platform_name or sys.platform
    try:
        root = tk.Tk()
    except tk.TclError as exc:
        print(f"Cannot open graphical display ({exc}). Use CLI flags or --help.", file=sys.stderr)
        return 2

    root.title(f"Nagi Windows 11 USB Creator v{__version__}")
    root.geometry("760x580")
    root.minsize(700, 540)
    root.configure(bg=_BG)

    style = ttk.Style(root)
    try:
        style.theme_use("clam")
    except tk.TclError:
        pass
    style.configure("TFrame", background=_BG)
    style.configure("Card.TFrame", background=_PANEL)
    style.configure("TLabel", background=_BG, foreground=_FG, font=("TkDefaultFont", 10))
    style.configure("Card.TLabel", background=_PANEL, foreground=_FG, font=("TkDefaultFont", 10))
    style.configure("Muted.TLabel", background=_PANEL, foreground=_MUTED, font=("TkDefaultFont", 9))
    style.configure("Title.TLabel", background=_BG, foreground=_FG, font=("TkDefaultFont", 14, "bold"))
    style.configure("Accent.TButton", background=_ACCENT, foreground="#FFFFFF", padding=(12, 6))
    style.configure("Danger.TButton", background=_DANGER, foreground="#FFFFFF", padding=(12, 6))
    style.configure("Horizontal.TProgressbar", troughcolor="#2B313C", background=_ACCENT)

    state = {
        "iso_path": "",
        "bundle_path": "",
        "disks": [],  # type: List[UsbDiskInfo]
        "selected_disk": None,  # type: Optional[UsbDiskInfo]
        "plan": None,  # type: Optional[BuildPlan]
        "payload": None,  # type: Optional[EfiStagePayload]
        "assets": None,  # type: Optional[ResolvedReleaseAssets]
        "work_dir": tempfile.TemporaryDirectory(prefix="nagi-gui-"),
        "watcher": None,  # type: Optional[DownloadsWatcher]
        "dl_cancel": None,  # type: Optional[threading.Event]
    }

    def _on_close() -> None:
        if state["dl_cancel"] is not None:
            state["dl_cancel"].set()
        if state["watcher"] is not None:
            state["watcher"].stop()
        try:
            state["work_dir"].cleanup()
        except Exception:
            pass
        root.destroy()

    root.protocol("WM_DELETE_WINDOW", _on_close)

    header = ttk.Frame(root, padding=(16, 14, 16, 8))
    header.pack(fill="x")
    ttk.Label(header, text="Nagi Windows 11 USB Creator", style="Title.TLabel").pack(anchor="w")
    step_lbl = ttk.Label(header, text="Step 1 of 3 - Get Official Windows 11 ISO", foreground=_MUTED)
    step_lbl.pack(anchor="w", pady=(2, 0))

    body = ttk.Frame(root, padding=(16, 8, 16, 16))
    body.pack(fill="both", expand=True)

    frames = {}
    for name in ("step1", "step2", "step3"):
        f = ttk.Frame(body)
        frames[name] = f

    def show_step(name: str, subtitle: str) -> None:
        for f in frames.values():
            f.pack_forget()
        step_lbl.configure(text=subtitle)
        frames[name].pack(fill="both", expand=True)

    # ---- STEP 1: Get Official Windows 11 ISO (all 3 compliant options) ------------------------------------------
    f1 = frames["step1"]

    iso_var = tk.StringVar(value="")
    url_var = tk.StringVar(value="")
    sha_var = tk.StringVar(value="")
    dl_status_var = tk.StringVar(value="Choose one of the 3 official options below.")
    dl_prog_var = tk.DoubleVar(value=0.0)

    c1 = ttk.Frame(f1, style="Card.TFrame", padding=12)
    c1.pack(fill="x", pady=(0, 8))
    ttk.Label(c1, text="Option 1: Use an existing Windows 11 ISO on this computer", style="Card.TLabel").pack(anchor="w")
    r1 = ttk.Frame(c1, style="Card.TFrame")
    r1.pack(fill="x", pady=(6, 0))
    ttk.Entry(r1, textvariable=iso_var).pack(side="left", fill="x", expand=True, padx=(0, 8))

    def _browse_iso() -> None:
        p = filedialog.askopenfilename(
            title="Select Windows 11 ISO",
            filetypes=[("ISO Disk Image", "*.iso *.ISO"), ("All Files", "*.*")],
        )
        if p:
            iso_var.set(p)
            dl_status_var.set(f"Selected local ISO: {os.path.basename(p)}")

    ttk.Button(r1, text="Browse...", command=_browse_iso).pack(side="right")

    c2 = ttk.Frame(f1, style="Card.TFrame", padding=12)
    c2.pack(fill="x", pady=(0, 8))
    ttk.Label(
        c2,
        text="Option 2: Download from Microsoft in your browser (auto-detects Downloads folder)",
        style="Card.TLabel",
    ).pack(anchor="w")
    ttk.Label(
        c2,
        text=f"Opens {MICROSOFT_DOWNLOAD_PAGE_URL}. Choose 'Windows 11 (multi-edition ISO for x64 devices)'.",
        style="Muted.TLabel",
    ).pack(anchor="w", pady=(2, 6))

    def _poll_downloads() -> None:
        watcher: Optional[DownloadsWatcher] = state["watcher"]
        if watcher is None or not watcher.active:
            return
        ready = watcher.poll()
        if ready:
            iso_var.set(ready)
            dl_status_var.set(f"Detected completed ISO in Downloads: {os.path.basename(ready)}")
            return
        if watcher.has_in_progress_download:
            dl_status_var.set("Browser download in progress in Downloads folder...")
        root.after(2000, _poll_downloads)

    def _open_ms() -> None:
        dl_dir = str(resolve_user_downloads_dir(platform_name=plat))
        watcher = DownloadsWatcher(dl_dir)
        watcher.take_baseline()
        state["watcher"] = watcher
        ok, msg = open_microsoft_download_page(platform_name=plat)
        if ok:
            dl_status_var.set(f"Opened Microsoft page. Watching {dl_dir} for completed .iso...")
        else:
            dl_status_var.set(msg)
        root.after(2000, _poll_downloads)

    ttk.Button(c2, text="Open Microsoft Download Page & Watch Downloads", command=_open_ms).pack(anchor="w")

    c3 = ttk.Frame(f1, style="Card.TFrame", padding=12)
    c3.pack(fill="x", pady=(0, 8))
    ttk.Label(
        c3,
        text="Option 3: Paste an official Microsoft direct .iso link (resumable HTTPS download)",
        style="Card.TLabel",
    ).pack(anchor="w")
    ttk.Entry(c3, textvariable=url_var).pack(fill="x", pady=(6, 4))
    r3s = ttk.Frame(c3, style="Card.TFrame")
    r3s.pack(fill="x", pady=(0, 6))
    ttk.Label(r3s, text="Optional SHA-256:", style="Muted.TLabel").pack(side="left", padx=(0, 6))
    ttk.Entry(r3s, textvariable=sha_var).pack(side="left", fill="x", expand=True)

    r3b = ttk.Frame(c3, style="Card.TFrame")
    r3b.pack(fill="x")
    dl_btn = ttk.Button(r3b, text="Download ISO", style="Accent.TButton")
    cancel_dl_btn = ttk.Button(r3b, text="Cancel", state="disabled")
    dl_btn.pack(side="left", padx=(0, 8))
    cancel_dl_btn.pack(side="left")
    ttk.Progressbar(c3, variable=dl_prog_var, maximum=100.0).pack(fill="x", pady=(8, 4))
    ttk.Label(c3, textvariable=dl_status_var, style="Muted.TLabel").pack(anchor="w")

    def _start_dl() -> None:
        url = url_var.get().strip()
        if not url:
            messagebox.showwarning("Missing URL", "Paste an official Microsoft .iso download link first.")
            return
        cancel_ev = threading.Event()
        state["dl_cancel"] = cancel_ev
        dl_btn.configure(state="disabled")
        cancel_dl_btn.configure(state="normal")
        dl_prog_var.set(0.0)
        dl_status_var.set("Connecting to Microsoft...")

        def _worker() -> None:
            def _cb(p: DownloadProgress) -> None:
                def _ui() -> None:
                    dl_prog_var.set(p.percent)
                    if p.stage == "downloading" and p.total_bytes > 0:
                        dl_status_var.set(
                            f"Downloading: {p.percent:.1f}% ({p.megabytes_per_second:.1f} MiB/s)"
                        )
                    elif p.stage == "verifying":
                        dl_status_var.set("Verifying SHA-256...")

                root.after(0, _ui)

            res = download_iso_resumable(
                url=url,
                destination_directory=str(resolve_user_downloads_dir(platform_name=plat)),
                expected_sha256=sha_var.get().strip() or None,
                on_progress=_cb,
                cancel_event=cancel_ev,
            )

            def _done() -> None:
                dl_btn.configure(state="normal")
                cancel_dl_btn.configure(state="disabled")
                if res.ok and res.final_path:
                    iso_var.set(res.final_path)
                    dl_prog_var.set(100.0)
                    dl_status_var.set(f"Download complete: {os.path.basename(res.final_path)}")
                elif res.cancelled:
                    dl_status_var.set("Download cancelled. Partial file kept for resume.")
                else:
                    dl_status_var.set(f"Refused ({res.refusal_code}): {res.detail}")

            root.after(0, _done)

        threading.Thread(target=_worker, daemon=True).start()

    def _cancel_dl() -> None:
        if state["dl_cancel"] is not None:
            state["dl_cancel"].set()

    dl_btn.configure(command=_start_dl)
    cancel_dl_btn.configure(command=_cancel_dl)

    nav1 = ttk.Frame(f1)
    nav1.pack(fill="x", side="bottom", pady=(8, 0))

    def _go_step2() -> None:
        p = iso_var.get().strip()
        if not p or not os.path.exists(p):
            messagebox.showwarning("Select ISO", "Please select or download a Windows 11 ISO file first.")
            return
        state["iso_path"] = p
        _refresh_usb_drives()
        show_step("step2", "Step 2 of 3 - Choose USB Drive & Nagi Release Bundle")

    ttk.Button(nav1, text="Next ->", style="Accent.TButton", command=_go_step2).pack(side="right")

    # ---- STEP 2: Choose USB drive & Nagi Release Bundle ---------------------------------------------------------
    f2 = frames["step2"]
    bundle_var = tk.StringVar(value="")
    usb_var = tk.StringVar(value="")
    preflight_var = tk.StringVar(value="Select a Nagi release .zip (or folder) and USB stick, then click Check Plan.")

    b_card = ttk.Frame(f2, style="Card.TFrame", padding=12)
    b_card.pack(fill="x", pady=(0, 8))
    ttk.Label(b_card, text="Nagi Release Bundle (.zip or extracted folder):", style="Card.TLabel").pack(anchor="w")
    br = ttk.Frame(b_card, style="Card.TFrame")
    br.pack(fill="x", pady=(6, 0))
    ttk.Entry(br, textvariable=bundle_var).pack(side="left", fill="x", expand=True, padx=(0, 8))

    def _browse_zip() -> None:
        p = filedialog.askopenfilename(title="Select Nagi Release Zip", filetypes=[("Zip Archive", "*.zip")])
        if p:
            bundle_var.set(p)

    def _browse_dir() -> None:
        p = filedialog.askdirectory(title="Select Unpacked Nagi Release Folder")
        if p:
            bundle_var.set(p)

    ttk.Button(br, text="Zip...", command=_browse_zip).pack(side="right")
    ttk.Button(br, text="Folder...", command=_browse_dir).pack(side="right", padx=(0, 6))

    u_card = ttk.Frame(f2, style="Card.TFrame", padding=12)
    u_card.pack(fill="x", pady=(0, 8))
    ttk.Label(u_card, text="Target Removable USB Drive (12+ GiB, ALL DATA WILL BE ERASED):", style="Card.TLabel").pack(
        anchor="w"
    )
    ur = ttk.Frame(u_card, style="Card.TFrame")
    ur.pack(fill="x", pady=(6, 0))
    usb_combo = ttk.Combobox(ur, textvariable=usb_var, state="readonly")
    usb_combo.pack(side="left", fill="x", expand=True, padx=(0, 8))

    def _refresh_usb_drives() -> None:
        try:
            disks = discover_usb_disks(platform_name=plat)
        except Exception as exc:
            disks = []
            preflight_var.set(f"USB scan error: {exc}")
        state["disks"] = disks
        labels = [d.format_label() for d in disks]
        usb_combo["values"] = labels
        if labels:
            usb_combo.current(0)
        else:
            usb_var.set("")

    ttk.Button(ur, text="Refresh", command=_refresh_usb_drives).pack(side="right")

    p_card = ttk.Frame(f2, style="Card.TFrame", padding=12)
    p_card.pack(fill="both", expand=True, pady=(0, 8))
    ttk.Label(p_card, text="Pre-flight Inspection Summary:", style="Card.TLabel").pack(anchor="w")
    ttk.Label(p_card, textvariable=preflight_var, style="Muted.TLabel", wraplength=680, justify="left").pack(
        anchor="w", pady=(6, 0)
    )

    nav2 = ttk.Frame(f2)
    nav2.pack(fill="x", side="bottom", pady=(8, 0))
    next3_btn = ttk.Button(nav2, text="Next ->", style="Accent.TButton", state="disabled")

    def _run_preflight() -> None:
        idx = usb_combo.current()
        if idx < 0 or idx >= len(state["disks"]):
            messagebox.showwarning("No USB Selected", "Connect a removable USB stick (12+ GiB) and click Refresh.")
            return
        bundle = bundle_var.get().strip()
        if not bundle or not os.path.exists(bundle):
            messagebox.showwarning("Missing Bundle", "Select the Nagi driver release .zip or extracted folder.")
            return
        disk = state["disks"][idx]
        preflight_var.set("Inspecting Windows 11 ISO and EFI kit...")
        root.update_idletasks()
        try:
            assets = resolve_release_assets(
                release_zip=bundle if os.path.isfile(bundle) else None,
                release_dir=bundle if os.path.isdir(bundle) else None,
                temp_work_dir=state["work_dir"].name,
            )
            payload = load_efi_payload(assets.efi_kit_dir, explicit_version=assets.version)
            if payload is None:
                preflight_var.set("REFUSED: EFI kit not found in selected release bundle.")
                next3_btn.configure(state="disabled")
                return
            if not assets.winpe_exe_path:
                preflight_var.set("REFUSED: nagi-winpe.exe not found in selected release bundle.")
                next3_btn.configure(state="disabled")
                return
            iso_info = inspect_iso(state["iso_path"], db_esl_path=payload.db_esl_path)
            plan = plan_build(disk, iso_info, payload)
            if not plan.ok:
                preflight_var.set(f"REFUSED ({plan.refusal_code}): {plan.refusal}")
                next3_btn.configure(state="disabled")
                return
            state["selected_disk"] = disk
            state["assets"] = assets
            state["payload"] = payload
            state["plan"] = plan
            ed_names = ", ".join(e.name for e in plan.supported_editions[:4])
            preflight_var.set(
                f"READY: {disk.format_label()}\n"
                f"FAT32 partition: {plan.fat32_partition_bytes / float(GIB):.1f} GiB (MBR, label NAGI_WIN11)\n"
                f"Install image mode: {plan.image_copy_mode}\n"
                f"Supported Windows 11 24H2+ editions ({len(plan.supported_editions)}): {ed_names}\n"
                f"CKS policy: {plan.cks_policy_filename}"
            )
            next3_btn.configure(state="normal")
        except Exception as exc:
            preflight_var.set(f"Pre-flight error: {exc}")
            next3_btn.configure(state="disabled")

    def _go_step3() -> None:
        disk = state["selected_disk"]
        if disk is None or state["plan"] is None:
            return
        confirm_info_var.set(
            f"Target device: {disk.format_label()}\n"
            f"ALL DATA ON {disk.device_path} WILL BE PERMANENTLY ERASED.\n"
            "Type WIPE below to confirm."
        )
        confirm_entry_var.set("")
        build_prog_var.set(0.0)
        build_status_var.set("Waiting for wipe confirmation.")
        create_btn.configure(state="normal")
        show_step("step3", "Step 3 of 3 - Confirm Wipe & Create Nagi USB")

    ttk.Button(nav2, text="<- Back", command=lambda: show_step("step1", "Step 1 of 3 - Get Official Windows 11 ISO")).pack(
        side="left"
    )
    ttk.Button(nav2, text="Check Plan", command=_run_preflight).pack(side="left", padx=(8, 0))
    next3_btn.configure(command=_go_step3)
    next3_btn.pack(side="right")

    # ---- STEP 3: Confirm Wipe -> Progress -> Done (F11 instructions) --------------------------------------------
    f3 = frames["step3"]
    confirm_info_var = tk.StringVar(value="")
    confirm_entry_var = tk.StringVar(value="")
    build_prog_var = tk.DoubleVar(value=0.0)
    build_status_var = tk.StringVar(value="")

    w_card = ttk.Frame(f3, style="Card.TFrame", padding=14)
    w_card.pack(fill="x", pady=(0, 10))
    ttk.Label(w_card, textvariable=confirm_info_var, style="Card.TLabel", wraplength=680, justify="left").pack(anchor="w")
    ttk.Entry(w_card, textvariable=confirm_entry_var, width=20).pack(anchor="w", pady=(8, 8))

    create_btn = ttk.Button(w_card, text="Erase USB & Create Nagi Installer", style="Danger.TButton")
    create_btn.pack(anchor="w")

    pr_card = ttk.Frame(f3, style="Card.TFrame", padding=14)
    pr_card.pack(fill="both", expand=True)
    ttk.Progressbar(pr_card, variable=build_prog_var, maximum=100.0).pack(fill="x", pady=(0, 8))
    ttk.Label(pr_card, textvariable=build_status_var, style="Card.TLabel", wraplength=680, justify="left").pack(anchor="w")

    def _start_build() -> None:
        if confirm_entry_var.get().strip() != "WIPE":
            messagebox.showwarning("Confirmation Required", "Type WIPE in uppercase to confirm erasing the USB drive.")
            return
        disk: Optional[UsbDiskInfo] = state["selected_disk"]
        plan: Optional[BuildPlan] = state["plan"]
        payload: Optional[EfiStagePayload] = state["payload"]
        assets: Optional[ResolvedReleaseAssets] = state["assets"]
        if not disk or not plan or not payload or not assets or not assets.winpe_exe_path:
            return

        create_btn.configure(state="disabled")
        build_status_var.set("Starting Nagi USB creation...")

        def _worker() -> None:
            def _prog(pct: int, stage: str, msg: str) -> None:
                root.after(
                    0,
                    lambda p=pct, m=msg: (build_prog_var.set(float(p)), build_status_var.set(f"[{p}%] {m}")),
                )

            try:
                if plat == "darwin":
                    res = execute_macos_usb_build(
                        target_disk=disk,
                        iso_path=state["iso_path"],
                        plan=plan,
                        payload=payload,
                        winpe_exe_path=assets.winpe_exe_path,
                        winpe_launcher_path=assets.winpe_launcher_path,
                        driver_package_dir=assets.driver_package_dir,
                        confirm_wipe_device=disk.device_path,
                        progress_cb=_prog,
                    )
                else:
                    res = execute_linux_usb_build(
                        target_disk=disk,
                        iso_path=state["iso_path"],
                        plan=plan,
                        payload=payload,
                        winpe_exe_path=assets.winpe_exe_path,
                        winpe_launcher_path=assets.winpe_launcher_path,
                        driver_package_dir=assets.driver_package_dir,
                        confirm_wipe_device=disk.device_path,
                        progress_cb=_prog,
                    )
            except Exception as exc:
                err_msg = str(exc)
                root.after(
                    0,
                    lambda m=err_msg: (create_btn.configure(state="normal"), build_status_var.set(f"Error: {m}")),
                )
                return

            def _finish() -> None:
                if res.ok:
                    build_prog_var.set(100.0)
                    build_status_var.set(
                        "DONE! Your Nagi Windows 11 Installer USB is ready.\n\n"
                        "Next steps on your ASRock BC-250:\n"
                        "1. Safely unplug the USB stick and insert it into the BC-250.\n"
                        "2. Power on the board and tap F11 to open the UEFI Boot Menu.\n"
                        "3. Select the UEFI USB stick (NAGI_WIN11) to start Nagi WinPE Deployer."
                    )
                else:
                    create_btn.configure(state="normal")
                    build_status_var.set(f"REFUSED ({res.refusal_code}): {res.refusal}")

            root.after(0, _finish)

        threading.Thread(target=_worker, daemon=True).start()

    create_btn.configure(command=_start_build)

    nav3 = ttk.Frame(f3)
    nav3.pack(fill="x", side="bottom", pady=(8, 0))
    ttk.Button(
        nav3,
        text="<- Back",
        command=lambda: show_step("step2", "Step 2 of 3 - Choose USB Drive & Nagi Release Bundle"),
    ).pack(side="left")
    ttk.Button(nav3, text="Close", command=_on_close).pack(side="right")

    show_step("step1", "Step 1 of 3 - Get Official Windows 11 ISO")
    root.mainloop()
    return 0
