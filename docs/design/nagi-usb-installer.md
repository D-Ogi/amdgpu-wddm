<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Nagi USB Windows 11 installer builder

The Nagi USB builder creates one bootable Windows 11 installation USB stick for the ASRock BC-250.
It stages the signed Nagi EFI stage, the Secure Boot databases, the Custom Kernel Signers (CKS) policy, and the Nagi driver package.
A user starts the board from this stick to install Windows 11.
Secure Boot, TPM 2.0, 8 cores and 16 threads, and IOMMU are active before the first Windows start.

## Trust policy and supported editions

Windows Test Mode is not supported.
The USB builder prepares only the Nagi EFI, Secure Boot, CKS, TPM 2.0, 8C/16T, and IOMMU route.

Microsoft restricts Custom Kernel Signers policies to specific Windows 11 editions.
Both the host builder and the WinPE deployer accept only Windows 11 build 24H2 (build 26100) or newer in these editions:

- Windows 11 Pro
- Windows 11 Pro for Workstations
- Windows 11 Enterprise
- Windows 11 IoT Enterprise
- Windows 11 Education

Both tools refuse Windows 11 Home editions (`Core`, `CoreSingleLanguage`, `CoreN`) and builds older than 26100.
When a build number is missing or unreadable, the deployer fails closed.
When a user selects a Home edition, the tool stops and explains that Microsoft CKS requires Windows 11 Pro or Enterprise 24H2 or newer.

## USB partition and image layout

The builder writes one MBR partition table on the USB stick.
It creates one primary partition of type `0x0C` (FAT32 LBA) for stock AMI UEFI firmware compatibility.
On sticks smaller than 32 GiB, the builder uses the full aligned disk capacity.
On sticks of 32 GiB or larger, the builder caps the partition at 32 GiB minus 1 MiB for native Windows FAT32 compatibility.

FAT32 files cannot exceed 4 GiB minus 1 byte.
The builder inspects `sources\install.wim`, `sources\install.esd`, or `sources\install.swm` inside the ISO and picks one copy plan:

- Pre-split `install*.swm` files: copy each chunk directly.
- `install.wim` or `install.esd` at or under 4 GiB: copy the file directly.
- `install.wim` over 4 GiB: split with native `dism /Split-Image` into 3800 MB `.swm` chunks.
- `install.esd` over 4 GiB: export with `dism /Export-Image` to a temporary `.wim` file and split into 3800 MB `.swm` chunks.

## How the builder prepares the stick

A removable stick can start in any state: RAW, MBR or GPT, with partitions or without them.
`Clear-Disk` erases the partition information, but it does not promise a partition style on removable media.
`Initialize-Disk` accepts a RAW disk only, and some USB drives cannot be initialized at all.
The builder therefore reads the disk again after each change, and acts on the state that it finds:

1. Read the partition style and the partitions.
   Run `Clear-Disk` when the disk is not RAW, or when it holds a partition.
   A stick that refuses `Clear-Disk` continues at step 2.
2. Erase each partition that is still there.
3. Set the partition style to MBR.
   Use `Initialize-Disk` on a RAW disk, and `Set-Disk -PartitionStyle MBR` on a disk that is already initialized.
   A removable stick can answer `Initialize-Disk` with "The disk has already been initialized" although the disk
   was read as RAW, because that read was stale.
   Keep the answer and continue at step 4, which decides.
4. Read the partition style again, for up to 5 seconds, because the storage provider can report the state from
   before the change.
   Stop the build when the style is still not MBR, and give the answers of `Clear-Disk` and `Initialize-Disk`
   with the refusal.
5. Create the FAT32 partition and format it.
6. Read the partition again until Windows reports its drive letter.
   The mount manager gives the letter after `New-Partition` returns, so the object that `New-Partition` returns
   frequently has no letter.
   Assign a free letter when no letter comes.
   The free letter is the first letter from D that is not in the list of logical drives.
   A card reader with no card, an optical drive with no disc and a locked BitLocker volume each keep their
   letter while `Test-Path` for it is false, and `Set-Partition` then refuses that letter.
7. Make sure that the root directory of the new volume is available.

## Failure reports and the build log

Each step of the write phase has an id: `verify`, `format`, `copy-iso`, `split-image`, `stage-efi` and
`stage-driver`.
The builder writes the id of the step that runs now in its progress line.
When a step stops with an error, the builder reports the refusal code `step-<id>`, the field `FailedStep` and the
text of the error.
No failure of the write phase goes to the caller as `unknown`.

After each build, the host writes the full builder output to `%ProgramData%\amdgpu-wddm\nagi-usb-build.log`.
Nagi Setup and the elevated worker of the Control App use the same path.
The log holds the step ids, the exit code, the refusal code, the partition style and the partition count of the
target disk, the drive letter of the new volume, the messages of the storage cmdlets, and the file name of the
ISO image.
The log holds no account name, no computer name, no profile path, no disk serial number and no disk unique id.
The host erases them, because a tester sends this file to the project.

The failure page of Nagi Setup gives the name of the step that did not complete, and the path of the log file.
The page tells the user to examine the USB connection only for a refusal about the stick itself.

## USB boot layout and pre-flight checks

Before erasing the USB stick, the host builder inspects the ISO and the EFI kit.
It checks the Authenticode file digest and PKCS#7 signature integrity of `\efi\boot\bootx64.efi`, including nested signatures (OID `1.3.6.1.4.1.311.2.4.1`).
It parses `EFI_SIGNATURE_LIST` (`EFI_CERT_X509_GUID`) entries from `db.esl` and matches the bootloader signer chain against those certificates.
It refuses the build when the bootloader is tampered or when its signer is absent from `db.esl`.
It also refuses `dbx.esl` files smaller than 76 bytes (the BD-386 non-empty invariant) and refuses missing or malformed `{GUID}.cip` CKS policies.

The USB stick carries these boot files:

- Copy the ISO file `\efi\boot\bootx64.efi` to `\EFI\Microsoft\Boot\bootmgfw.efi` on the USB stick.
- Copy signed `bc250-stage.efi` to `\EFI\Boot\bootx64.efi`.
- Copy `pk.esl`, `kek.esl`, `db.esl`, and `dbx.esl` into `\EFI\Boot\`.
- Copy `LICENSE-EFI-TPM.md`, the additional terms of the loader, into `\EFI\Boot\` beside it.
- Write `\EFI\Boot\bc250-stage.cfg` with `unlock=0`, `tpm=0`, `sb=1`, `sb.mode=enforce`, `sb.windows=1`, `acpi=1`, `iommu=1`, `log=1`, `ui.splash=1`, and `ui.timeout_ms=1500`.

The USB configuration sets `unlock=0` so the stage does not trigger a warm reset that discards a firmware F11 one-time USB boot choice.
It sets `tpm=0` because stock WinPE has no `tpmserv` driver.

The builder also stages payload files under `\nagi-usb\`:

- `\nagi-usb\efi\` holds `bc250-stage.efi`, `pk.esl`, `kek.esl`, `db.esl`, `dbx.esl`, `LICENSE-EFI-TPM.md`, the signed `{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip` policy, the NVMe `bc250-stage.cfg` (`unlock=1`, `tpm=1`, `sb=1`, `sb.mode=enforce`, `sb.windows=1`, `acpi=1`, `iommu=1`, `log=1`, `ui.splash=1`, `ui.timeout_ms=4000`), and `bc250-stage.json`.
- `\nagi-usb\amdgpu-wddm-setup\` holds the Nagi driver release package (`setup.exe` and payload).
- `\nagi-usb\nagi-winpe.exe` and `\nagi-usb\winpe-launch.cmd` provide the WinPE deployment tool.
- `\nagi-usb\nagi-usb.json` records the SHA-256 hash and byte size of every staged EFI and CKS file.
- `\autounattend.xml` triggers `\nagi-usb\winpe-launch.cmd` during the `windowsPE` pass via `<RunSynchronous>` and stops after the first match.

## Native WinPE deployer

The deployer binary `nagi-winpe.exe` is a standalone x64 Win32 C program built with `clang-cl`.
It requires no `.NET` runtime and no PowerShell runtime in WinPE.
When WinPE starts, `\autounattend.xml` runs `winpe-launch.cmd`, which locates the USB volume and starts `nagi-winpe.exe`.

The deployer runs these steps in order:

1. Enumerate disks via Win32 storage IOCTLs and accept only fixed internal buses (`NVMe`, `SATA`, `SAS`, `ATA`, `SCSI`, `RAID`).
   Fail closed on USB, removable, or unknown buses.
2. Enumerate editions with `dism /English /Get-WimInfo` and per-index `/Index:N` queries, rejecting Home editions and builds older than 26100.
3. Ask the user to select the target disk and edition with strict integer parsing and exact `"YES"` confirmation, or run automatically under `--unattended` for lab tests.
4. Offer `[A]` to write `LabConfig` bypass values and exit `0` so the parent Windows Setup window continues natively as an escape hatch.
5. Re-check target disk identity and pick two free drive letters (preferring `S:` and `W:`).
   Run `diskpart` GPT layout: 300 MB FAT32 ESP, 16 MB MSR, Windows NTFS, and 1024 MB Recovery.
6. Apply the selected Windows image with `dism /Apply-Image` and write UEFI boot files with `bcdboot W:\Windows /s S: /f UEFI`.
7. Check required entries, byte sizes, and SHA-256 hashes from `\nagi-usb\nagi-usb.json`, stage `S:\EFI\BC250\*` with the NVMe `bc250-stage.cfg`, and stage `S:\EFI\Microsoft\Boot\CiPolicies\Active\{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip`.
8. Register the permanent UEFI firmware boot entry `"BC-250 EFI Stage"` first in `BootOrder` via live `bcdedit.exe` (without `/store`, updating `{fwbootmgr}` NVRAM).
9. Copy `\nagi-usb\amdgpu-wddm-setup\` to `W:\amdgpu-wddm-setup\`, set offline `PreventDeviceEncryption = 1`, and inject offline `RunOnce` (`NagiDriverSetup`) plus the desktop shortcut only when `setup.exe` is present.
10. Keep `W:\Windows\Panther\unattend.xml` absent so Windows OOBE runs natively, flush volumes, and run `wpeutil reboot`.

Staging `S:\EFI\BC250\*`, the CKS `.cip` policy, and the `BootOrder` entry happens before Boot 1.
Windows then starts through Nagi EFI with Secure Boot, CKS, TPM 2.0, 8C/16T, and IOMMU active from the first start.
Setting `PreventDeviceEncryption = 1` prevents automatic BitLocker encryption from locking the volume before driver and TPM setup complete.

## Host disk safety policy

Erasing the wrong disk destroys user data.
The host builder enforces a fail-closed disk safety policy in `NagiUsbDiskPolicy`:

- Accept only online, writable disks with `BusType` equal to `USB`.
- Refuse every system disk, boot disk, or running OS disk.
- Refuse every disk smaller than 12 GiB.
- Refuse every disk larger than 128 GiB unless the caller supplies an explicit `-AllowLargeUsb` override.
- Require two-step erase confirmation before mutating the disk.
- Pass UI-confirmed disk identity across the elevation boundary and re-read physical disk identity immediately before `Clear-Disk` to prevent time-of-check to time-of-use mismatches.

## Shared architecture, packaging, and UI integration

Core validation, ESL certificate parsing, disk policy, edition filtering, and build planning live in `tools/win/nagi-usb/NagiUsb.cs`.
This file compiles with C# 5 syntax so both Windows PowerShell 5.1 (`New-NagiUsb.ps1`) and the Control App (`csc /warnaserror+`) run the same rules.
It reuses `AmdgpuWddm.EfiStage`, `EfiStagePayload`, and `EfiStageOptions` from `tools/release/installer/EfiStage.cs` without duplicating stage logic.

Release builds stage `nagi-winpe.exe`, `winpe-launch.cmd`, `New-NagiUsb.ps1`, `NagiUsb.cs`, and `EfiStage.cs` under `payload/control/nagi-usb/`.
The installer copies that directory beside the Control App so an installed release finds every builder asset locally.
The Control App adds a compact `"Windows 11 Installer USB"` card on the `Driver` page below the EFI stage card.
The card opens a modal dialog for ISO selection, USB drive selection, pre-flight summary, and two-step erase confirmation.
Confirmed builds run through an elevated `--nagi-usb` worker invocation so the main window stays non-elevated.
