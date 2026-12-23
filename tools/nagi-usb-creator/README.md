<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Nagi USB creator for Linux and macOS

This tool creates one bootable Windows 11 installation USB stick for the ASRock BC-250 from Linux or macOS.
It uses only the Python 3.9+ standard library and creates the same USB layout as the Windows installer.

## Requirements

- Python 3.9 or newer.
- A removable USB drive with 12 GiB or more capacity (16 GiB recommended).
- A Nagi release zip archive or unpacked release folder.
- An official Windows 11 24H2 or newer x64 ISO (Pro, Enterprise, Education, Pro for Workstations, or IoT Enterprise).
- Required OS utilities:
  - Linux: `lsblk`, `parted`, `mkfs.vfat`, `wimlib-imagex`, and optional `7z` or `sbverify`.
  - macOS: `diskutil`, `hdiutil`, `wimlib-imagex`, and optional `openssl`.

Run the tool check to see which utilities are present on your host:

```bash
python3 nagi-usb-creator.pyz --check-tools
```

## Official Windows 11 ISO options

The creator supports three ways to supply an official Windows 11 ISO:

1. Select an existing local `.iso` file with `--iso PATH`.
2. Open the official Microsoft download page in your default browser with `--open-ms-download --watch-downloads`.
3. Download a direct official Microsoft `.iso` link with `--iso-url URL` and optional `--iso-sha256 HEX64`.

The downloader enforces HTTPS on port 443 and a strict `.microsoft.com` host allowlist on every redirect hop.
It also checks link expiry, free disk space, resume ranges, and fail-closed SHA-256 verification.

## Usage

Build the single-file zipapp:

```bash
python3 tools/nagi-usb-creator/build_zipapp.py -o dist/nagi-usb-creator.pyz
```

List eligible removable USB drives:

```bash
python3 dist/nagi-usb-creator.pyz --list-usb
```

Run a dry-run pre-flight check without modifying the drive:

```bash
python3 dist/nagi-usb-creator.pyz \
  --iso ~/Downloads/Win11_24H2_English_x64.iso \
  --release-zip ~/Downloads/amdgpu-wddm-release.zip \
  --device /dev/sdb \
  --dry-run
```

Create the USB drive on Linux (replace `/dev/sdb` with your USB device):

```bash
sudo python3 dist/nagi-usb-creator.pyz \
  --iso ~/Downloads/Win11_24H2_English_x64.iso \
  --release-zip ~/Downloads/amdgpu-wddm-release.zip \
  --device /dev/sdb \
  --yes-wipe-device /dev/sdb
```

Open the three-step desktop wizard:

```bash
python3 dist/nagi-usb-creator.pyz --gui
```

## Layout compatibility

The created USB stick matches `tools/win/nagi-usb/New-NagiUsb.ps1` byte for byte:

- MBR partition table with one active FAT32 LBA (`0x0C`) partition labeled `NAGI_WIN11`.
- Partition size capped at 32 GiB minus 1 MiB on drives of 32 GiB or larger.
- Automatic `wimlib-imagex split` into 3800 MB `.swm` chunks when `install.wim` or `install.esd` exceeds 4 GiB.
- Signed `bc250-stage.efi` at `\EFI\Boot\bootx64.efi` with USB `bc250-stage.cfg` (`unlock=0`, `tpm=0`) and ISO bootloader at `\EFI\Microsoft\Boot\bootmgfw.efi`.
- Verified `\nagi-usb\efi\` NVMe payload, `\nagi-usb\nagi-usb.json`, `\nagi-usb\nagi-winpe.exe`, `\nagi-usb\winpe-launch.cmd`, `\nagi-usb\amdgpu-wddm-setup\`, and `\autounattend.xml`.

## Offline tests

Run the offline unit test suite from the repository root:

```bash
python3 -m unittest discover -s tools/nagi-usb-creator/tests -v
```
