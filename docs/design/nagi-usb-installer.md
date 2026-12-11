# Nagi USB Windows 11 installer builder

The Nagi USB builder creates one bootable Windows 11 installation USB stick for the ASRock BC-250.
It stages the signed Nagi EFI stage, the Secure Boot databases, the Custom Kernel Signers (CKS) policy, and the Nagi driver package.
A user starts the board from this stick to install Windows 11.
Secure Boot, TPM 2.0, 8 cores and 16 threads, and IOMMU are active before the first Windows start.

## Trust policy and supported editions

Windows Test Mode is not supported.
The USB builder prepares only the Nagi EFI, Secure Boot, CKS, TPM 2.0, 8C/16T, and IOMMU route.

Microsoft restricts Custom Kernel Signers policies to specific Windows 11 editions.
Both the host builder and the WinPE deployer accept only Windows 11 build 24H2 or newer in these editions:

- Windows 11 Pro
- Windows 11 Pro for Workstations
- Windows 11 Enterprise
- Windows 11 IoT Enterprise
- Windows 11 Education

Both tools refuse Windows 11 Home editions (`Core`, `CoreSingleLanguage`, `CoreN`).
When a user selects a Home edition, the tool stops and explains that Microsoft CKS requires Windows 11 Pro or Enterprise 24H2 or newer.

## USB partition and image layout

The builder writes one MBR partition table on the USB stick.
It creates one primary partition of type `0x0C` (FAT32 LBA) for stock AMI UEFI firmware compatibility.
The partition size equals `min(diskSize, 32 GiB)`.
This cap keeps the volume within the native Windows FAT32 format limit on 64 GB and 128 GB sticks.

FAT32 files cannot exceed 4 GiB minus 1 byte.
The builder inspects `sources\install.wim`, `sources\install.esd`, or `sources\install.swm` inside the ISO and picks one copy plan:

- Pre-split `install*.swm` files: copy each chunk directly.
- `install.wim` or `install.esd` at or under 4 GiB: copy the file directly.
- `install.wim` over 4 GiB: split with native `dism /Split-Image` into 3800 MB `.swm` chunks.
- `install.esd` over 4 GiB: export with `dism /Export-Image` to a temporary `.wim` file and split into 3800 MB `.swm` chunks.

## USB boot layout and pre-flight checks

Before erasing the USB stick, the host builder inspects the ISO and the EFI kit.
It parses `EFI_SIGNATURE_LIST` (`EFI_CERT_X509_GUID`) entries from `db.esl` and checks the Authenticode signer chain of the ISO file `\efi\boot\bootx64.efi` against those certificates.
It refuses the build when the bootloader signer is absent from `db.esl`.
It also refuses `dbx.esl` files smaller than 76 bytes (the BD-386 non-empty invariant) and refuses missing or malformed `{GUID}.cip` CKS policies.

The USB stick carries these boot files:

- Copy the ISO file `\efi\boot\bootx64.efi` to `\EFI\Microsoft\Boot\bootmgfw.efi` on the USB stick.
- Copy signed `bc250-stage.efi` to `\EFI\Boot\bootx64.efi`.
- Copy `pk.esl`, `kek.esl`, `db.esl`, and `dbx.esl` into `\EFI\Boot\`.
- Write `\EFI\Boot\bc250-stage.cfg` with `unlock=0`, `tpm=0`, `sb=1`, `sb.mode=enforce`, `sb.windows=1`, `acpi=1`, `iommu=1`, `log=1`, `ui.splash=1`, and `ui.timeout_ms=1500`.

The USB configuration sets `unlock=0` so the stage does not trigger a warm reset that discards a firmware F11 one-time USB boot choice.
It sets `tpm=0` because stock WinPE has no `tpmserv` driver.

The builder also stages payload files under `\nagi-usb\`:

- `\nagi-usb\efi\` holds `bc250-stage.efi`, `pk.esl`, `kek.esl`, `db.esl`, `dbx.esl`, the signed `{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip` policy, the NVMe `bc250-stage.cfg` (`unlock=1`, `tpm=1`, `sb=1`, `sb.mode=enforce`, `sb.windows=1`, `acpi=1`, `iommu=1`, `log=1`, `ui.splash=1`, `ui.timeout_ms=4000`), and `bc250-stage.json`.
- `\nagi-usb\amdgpu-wddm-setup\` holds the Nagi driver release package (`setup.exe` and payload).
- `\nagi-usb\nagi-winpe.exe` and `\nagi-usb\winpe-launch.cmd` provide the WinPE deployment tool.
- `\nagi-usb\nagi-usb.json` records the SHA-256 hash of every staged EFI and CKS file.
- `\autounattend.xml` triggers `\nagi-usb\winpe-launch.cmd` during the `windowsPE` pass via `<RunSynchronous>`.

## Native WinPE deployer

The deployer binary `nagi-winpe.exe` is a standalone x64 Win32 C program built with `clang-cl`.
It requires no `.NET` runtime and no PowerShell runtime in WinPE.
When WinPE starts, `\autounattend.xml` runs `winpe-launch.cmd`, which locates the USB volume and starts `nagi-winpe.exe`.

The deployer runs these steps in order:

1. Enumerate fixed internal disks and exclude every USB or removable disk.
2. Enumerate editions in `\sources\install.wim`, `\sources\install.swm`, or `\sources\install.esd` and reject Windows 11 Home editions.
3. Ask the user to select the target disk and edition, or run automatically under `--unattended` for lab tests.
4. Offer `[A]` to write `LabConfig` bypass values and start the standard Windows Setup window as an escape hatch.
5. Partition the target disk with `diskpart` into GPT layout: 300 MB FAT32 ESP (`S:`), 16 MB MSR, Windows NTFS (`W:`), and 1024 MB Recovery.
6. Apply the selected Windows image with `dism /Apply-Image` and write UEFI boot files with `bcdboot W:\Windows /s S: /f UEFI`.
7. Check SHA-256 hashes from `\nagi-usb\nagi-usb.json`, stage `S:\EFI\BC250\*` with the NVMe `bc250-stage.cfg`, and stage `S:\EFI\Microsoft\Boot\CiPolicies\Active\{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip`.
8. Register the permanent UEFI firmware boot entry `"BC-250 EFI Stage"` first in `BootOrder` via `bcdedit /store S:\EFI\Microsoft\Boot\BCD`.
9. Copy `\nagi-usb\amdgpu-wddm-setup\` to `W:\amdgpu-wddm-setup\`, inject offline `RunOnce` (`NagiDriverSetup`) for `"C:\amdgpu-wddm-setup\setup.exe"`, set offline `PreventDeviceEncryption = 1`, and create `W:\Users\Public\Desktop\Install Nagi Driver.cmd`.
10. Keep `W:\Windows\Panther\unattend.xml` absent so Windows OOBE runs natively, flush volumes, and run `wpeutil reboot`.

Staging `S:\EFI\BC250\*`, the CKS `.cip` policy, and the `BootOrder` entry happens before Boot 1.
Windows then starts through Nagi EFI with Secure Boot, CKS, TPM 2.0, 8C/16T, and IOMMU active from the first start.
Setting `PreventDeviceEncryption = 1` prevents automatic BitLocker encryption from locking the volume before driver and TPM setup complete.

## Host disk safety policy

Erasing the wrong disk destroys user data.
The host builder enforces a fail-closed disk safety policy in `NagiUsbDiskPolicy`:

- Accept only disks with `BusType` equal to `USB`.
- Refuse every system disk, boot disk, or running OS disk.
- Refuse every disk smaller than 12 GiB.
- Refuse every disk larger than 2 TiB unless the caller supplies an explicit `-AllowLargeUsb` override.
- Require two-step erase confirmation before mutating the disk.
- Re-read the physical disk identity (number, bus type, size, friendly name, unique ID, system flags) immediately before `Clear-Disk` to prevent time-of-check to time-of-use mismatches.

## Shared architecture and UI integration

Core validation, ESL certificate parsing, disk policy, edition filtering, and build planning live in `tools/win/nagi-usb/NagiUsb.cs`.
This file compiles with C# 5 syntax so both Windows PowerShell 5.1 (`New-NagiUsb.ps1`) and the Control App (`csc /warnaserror+`) run the same rules.
It reuses `AmdgpuWddm.EfiStage`, `EfiStagePayload`, and `EfiStageOptions` from `tools/release/installer/EfiStage.cs` without duplicating stage logic.

The Control App adds a compact `"Windows 11 Installer USB"` card on the `Driver` page below the EFI stage card.
The card opens a modal dialog for ISO selection, USB drive selection, pre-flight summary, and two-step erase confirmation.
Confirmed builds run through an elevated `--nagi-usb` worker invocation so the main window stays non-elevated.
