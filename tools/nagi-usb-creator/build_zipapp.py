# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reproducible single-file zipapp builder for nagi-usb-creator.pyz (Python 3.9+ stdlib only)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import stat
import sys
import zipfile

FIXED_ZIP_TIME = (2026, 1, 1, 0, 0, 0)
SHEBANG = b"#!/usr/bin/env python3\n"
MAIN_STUB = (
    "# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0\n"
    "import sys\n"
    "from nagi_usb_creator.cli import main\n"
    "if __name__ == '__main__':\n"
    "    sys.exit(main())\n"
)


def build_zipapp(output_path: Path, package_root: Path) -> Path:
    """Create a deterministic, executable nagi-usb-creator.pyz archive."""
    pkg_dir = package_root / "nagi_usb_creator"
    if not pkg_dir.is_dir():
        raise FileNotFoundError(f"package directory not found: {pkg_dir}")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    source_files = sorted(
        p for p in pkg_dir.rglob("*.py")
        if "__pycache__" not in p.parts and "tests" not in p.parts
    )
    if not source_files:
        raise RuntimeError(f"no Python source files found under {pkg_dir}")

    tmp_path = output_path.with_suffix(output_path.suffix + ".tmp")
    try:
        with open(tmp_path, "wb") as raw_fh:
            raw_fh.write(SHEBANG)
            with zipfile.ZipFile(raw_fh, mode="w", compression=zipfile.ZIP_DEFLATED) as zf:
                main_info = zipfile.ZipInfo("__main__.py", date_time=FIXED_ZIP_TIME)
                main_info.compress_type = zipfile.ZIP_DEFLATED
                main_info.external_attr = 0o644 << 16
                zf.writestr(main_info, MAIN_STUB.encode("utf-8"))

                for src in source_files:
                    rel = src.relative_to(package_root).as_posix()
                    zi = zipfile.ZipInfo(rel, date_time=FIXED_ZIP_TIME)
                    zi.compress_type = zipfile.ZIP_DEFLATED
                    zi.external_attr = 0o644 << 16
                    zf.writestr(zi, src.read_bytes())

        os.replace(tmp_path, output_path)
        try:
            mode = output_path.stat().st_mode
            output_path.chmod(mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        except OSError:
            pass
    finally:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass

    return output_path


def main(argv: list[str] | None = None) -> int:
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description="Build reproducible single-file nagi-usb-creator.pyz zipapp.")
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        default=here / "dist" / "nagi-usb-creator.pyz",
        help="Destination path for nagi-usb-creator.pyz.",
    )
    args = parser.parse_args(argv)
    out = build_zipapp(args.output.resolve(), here)
    print(f"Built {out} ({out.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
