# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runtime detection of OS tools with actionable Linux/macOS install hints."""

from __future__ import annotations

from dataclasses import dataclass
import shutil
import sys
from typing import Dict, List, Optional


@dataclass
class ToolStatus:
    name: str
    path: Optional[str]
    required_for: str
    install_hint: str

    @property
    def available(self) -> bool:
        return bool(self.path)


def _install_hint(tool: str, platform_name: str) -> str:
    if platform_name == "darwin":
        hints = {
            "wimlib-imagex": "brew install wimlib",
            "7z": "brew install sevenzip",
            "sbverify": "brew install sbsigntool (or use built-in openssl)",
            "openssl": "built into macOS or 'brew install openssl'",
            "diskutil": "built into macOS",
            "hdiutil": "built into macOS",
        }
        return hints.get(tool, f"brew install {tool}")

    hints = {
        "wimlib-imagex": "Ubuntu/Debian: sudo apt install wimtools | Fedora: sudo dnf install wimlib-utils | Arch: sudo pacman -S wimlib",
        "7z": "Ubuntu/Debian: sudo apt install p7zip-full | Fedora: sudo dnf install p7zip-plugins | Arch: sudo pacman -S 7zip",
        "parted": "Ubuntu/Debian: sudo apt install parted | Fedora: sudo dnf install parted | Arch: sudo pacman -S parted",
        "mkfs.vfat": "Ubuntu/Debian: sudo apt install dosfstools | Fedora: sudo dnf install dosfstools | Arch: sudo pacman -S dosfstools",
        "lsblk": "Ubuntu/Debian: sudo apt install util-linux | Fedora: sudo dnf install util-linux | Arch: sudo pacman -S util-linux",
        "sbverify": "Ubuntu/Debian: sudo apt install sbsigntool | Fedora: sudo dnf install sbsigntools | Arch: sudo pacman -S sbsigntools",
        "openssl": "Ubuntu/Debian: sudo apt install openssl | Fedora: sudo dnf install openssl | Arch: sudo pacman -S openssl",
    }
    return hints.get(tool, f"install package providing '{tool}'")


def check_os_tools(platform_name: Optional[str] = None) -> List[ToolStatus]:
    """Check required and optional external tools for the given OS."""
    plat = platform_name or sys.platform
    specs: List[tuple] = [
        ("wimlib-imagex", "ISO edition inspection and >4 GiB WIM/ESD splitting for FAT32"),
    ]
    if plat == "darwin":
        specs.extend(
            [
                ("diskutil", "USB discovery, MBR FAT32 formatting, and ejection"),
                ("hdiutil", "Read-only Windows 11 ISO mounting"),
                ("openssl", "Optional bootloader signature verification against db.esl"),
            ]
        )
    else:
        specs.extend(
            [
                ("lsblk", "Safe removable USB discovery"),
                ("parted", "MBR FAT32 LBA (0x0C) partitioning"),
                ("mkfs.vfat", "FAT32 formatting with volume label NAGI_WIN11"),
                ("7z", "Unprivileged ISO inspection and extraction (optional when running as root)"),
                ("sbverify", "Optional full PE Authenticode verification against db.esl"),
                ("openssl", "Optional certificate chain verification against db.esl"),
            ]
        )

    out: List[ToolStatus] = []
    for name, purpose in specs:
        found = shutil.which(name)
        if name == "7z" and not found:
            found = shutil.which("7zz")
        out.append(
            ToolStatus(
                name=name,
                path=found,
                required_for=purpose,
                install_hint=_install_hint(name, plat),
            )
        )
    return out


def format_tools_report(statuses: List[ToolStatus]) -> str:
    lines: List[str] = []
    for st in statuses:
        state = f"OK ({st.path})" if st.available else "MISSING"
        lines.append(f"  {st.name:15s} {state:30s} - {st.required_for}")
        if not st.available:
            lines.append(f"                  Install: {st.install_hint}")
    return "\n".join(lines)
