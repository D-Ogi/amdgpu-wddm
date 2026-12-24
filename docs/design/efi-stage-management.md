<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# EFI stage management in the Installer and the Control App

The Installer and the Control App put the signed EFI stage and the pre-OS TPM state on the EFI System
Partition (ESP), keep them current, and remove them. They do this on a Windows disk with a GPT layout (NVMe)
and on the lab stick with an MBR layout (USB). This page gives the design and the trust model. The stage
itself, its modules and its load options are in [the resident stage page](efi-resident-stage.md). The pre-OS
TPM is in [the pre-OS TPM page](tpm-preos.md).

## Goal

One product path manages the stage on both media, in place of the lab steps that an operator runs by hand
today. A user with the product does not open a UEFI shell, does not start Linux from a stick, and does not
type `efibootmgr`.

## Current state

The shipped `39v4` Installer and Control App manage the stage on GPT (NVMe) and MBR (USB) media through the shared
library `tools/release/installer/EfiStage.cs` and `tools/release/installer/efi-stage.ps1`:

- By default, the Installer stages `bc250-stage.efi`, its UEFI signature databases (`pk.esl`, `kek.esl`, `db.esl`,
  `dbx.esl`) and load options (8C/16T core unlock, IOMMU, pre-OS TPM 2.0 and virtual Secure Boot `sb.windows=1`) to
  `\EFI\BC250\` on the ESP. It also stages the embedded signed Custom Kernel Signers (CKS) policy
  (`\EFI\Microsoft\Boot\CiPolicies\Active\{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip`), creates the UEFI boot entry
  through `bcdedit` and promotes it immediately in Phase 1 (`-PromoteBootEntry $true`, setting
  `boot_entry_permanent = $true` while keeping `boot_entry_pending = $true` for Phase 3 TPM witness confirmation), and
  deploys the Windows TPM 2.0 runtime servicer (`tpmserv.sys` and `Bc250TpmCore`).
- The directory `\EFI\BC250\tpm\` holds the pre-OS TPM state (`state-a.bin`, `state-b.bin`), which the TPM core
  writes. The file `bc250-stage.log` stays under a 256 KiB cap.
- Removal uses `uninstall.cmd -RemoveEfiStage`, which removes the stage files, the `.cip` policy and the UEFI boot
  entry while keeping `\EFI\BC250\tpm\`. Windows test-signing mode is no longer a supported installation route.
- The Control App (`tools/win/amdgpu_wddm_control`) shares `EfiStage.cs` to read the stage status and TPM witness,
  manage UEFI boot order, and update or repair the stage and boot entry.
- Manual lab placement (GRUB on the stick, UEFI shell, or `efibootmgr` from Linux, see `tools/efi/stage/README.md`)
  remains available for lab diagnostics and recovery.

## The firmware

The three layers below need different things from the firmware, so the Installer reads the firmware first. The
stock firmware of the board (P3 and P5) has no Secure Boot. Secure Boot exists only on the P6 image. A readable
`SetupMode` variable shows a P6 image. The read on a stock image is not measured. The stock firmware starts the
stage without a signature, measured on unit A before the P6 image.

## Architecture

The feature has three layers. Layer 1 writes ESP files only. Layer 2 manages the UEFI boot entry and one-time start.
Layer 3 manages hardware Secure Boot keys on P6 firmware. In the shipped `39v4` Installer, the supported installation
runs Layer 1 and Layer 2 together with the embedded CKS policy and `sb.windows=1`, while Layer 3 remains a separate
consented step on P6 firmware.

### Layer 1: the stage files and CKS policy on the ESP

Layer 1 copies the signed `bc250-stage.efi`, its database files (`pk.esl`, `kek.esl`, `db.esl`, `dbx.esl`), the
additional terms of the loader (`LICENSE-EFI-TPM.md`, from the kit that holds the loader) and load
options to `\EFI\BC250\` on the ESP, and copies the embedded signed CKS policy
`{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip` to `\EFI\Microsoft\Boot\CiPolicies\Active\`. By itself, Layer 1 writes no
firmware boot entry and is reversible. The Installer applies, updates and reverts these files. The Control App shows
the installed version and the state, and it repairs or updates the files.

The directory `\EFI\BC250\tpm\` holds the pre-OS TPM state. The revert (`uninstall.cmd -RemoveEfiStage`) keeps that
directory, and an update keeps it too. The Installer replaces the stage files and leaves `tpm\` as it is. The removal
of `tpm\` is a separate action with a warning, because a key that is sealed to that TPM is lost with it, and a
BitLocker protector on the TPM then asks for the recovery key at the next start.

### Layer 2: the start through the stage

In the shipped installation route, the Installer runs Layer 2 right after Layer 1 and stages the Windows TPM 2.0
servicer (`tpmserv.sys` and `Bc250TpmCore`):

- The Installer makes a new firmware entry that is a copy of the Windows Boot Manager entry (`bcdedit`: copy,
  then set the path, then set the boot order). It does not change the path of an existing entry, because a
  Windows update can restore that path.
- The stage entry comes before the Windows Boot Manager entry. The stage starts the Windows Boot Manager of its
  own volume and does not return to the firmware boot order, so an entry after the Windows Boot Manager never
  runs.
- The Windows Boot Manager entry stays. When the firmware refuses the stage image with Secure Boot on, it shows
  "Secure Boot Violation - Invalid signature detected" and then starts the next entry. Windows starts in each
  case. So the Installer checks, before the first start, that the file on the ESP is the signed image and that
  `db` trusts its certificate.
- On the CKS installation route, Phase 1 promotes the UEFI boot entry to permanent immediately on creation
  (`-PromoteBootEntry $true`, setting `boot_entry_permanent = $true`) so restarts during "Reset this PC" stay on Nagi
  EFI, while keeping `boot_entry_pending = $true` until Phase 3 confirms the TPM handoff witness. Without CKS, the
  first start uses a one-time `bcdedit` boot sequence and promotes the entry only after TPM handoff confirmation. The
  confirmation needs two things: the stage ran with its TPM module, and the handoff record was sound. The revert is the
  deletion of the entry.
- On USB, the start is the default boot loader of the medium, `\EFI\Boot\bootx64.efi`, which starts
  `\EFI\Microsoft\Boot\bootmgfw.efi` of the same volume. There is no firmware entry and no NVRAM write for a
  medium that the product makes. On the lab stick, GRUB stays the loader and starts the stage.

Windows Setup rewrote the firmware boot entries of unit A on 2026-11-24: one entry was gone, and the Windows
Boot Manager entries came first. The Control App reads the witness at each start and offers the repair.

### Layer 3: the keys in the firmware

Layer 3 needs a firmware with Secure Boot. The stock firmware has none, so the Installer reports that the key
step is not available there, and the stage runs without a signature. On a P6 image the Installer offers the key
step:

- The keys are written from Windows, in Setup Mode (no `PK`). The Installer writes `db`, then `KEK`, then `PK`
  last, with the PowerShell cmdlets `Format-SecureBootUEFI` and `Set-SecureBootUEFI`, or with
  `SetFirmwareEnvironmentVariableEx` and the same package format. This route was measured on unit A on
  2026-11-18. No EFI application and no restart are necessary for the write.
- The keys alone do not turn Secure Boot on. On the P6 image, `SecureBoot = 1` also needs the `SecureBootSetup`
  record. Windows cannot write that record: the write was refused on 2026-11-18. So the key step from Windows
  ends with Secure Boot off until that record is set. The P6 image carries the `SecureBootSetup` record from the
  factory (project decision, 2026-11-25). The first state is then Setup Mode with no `PK`, so `SecureBoot`
  is 0 and unsigned images start, and the write of `PK` from Windows turns Secure Boot on, with no SPI write on
  a user's unit. This fits "Secure Boot on by default". Trial 5 confirms it on unit A. The project requires the
  Setup page of P6 as the off-switch and the return to Setup Mode. The page can also set the record, but it is
  not the route for the key step.

## Media detection and the ESP

One body of code detects the medium and finds the ESP. It serves the stage, the TPM core, the Installer and the
Control App, so that the four do not each carry their own copy:

- On a GPT disk (NVMe), the stage volume is a GPT partition. Its identity is the partition GUID.
- On an MBR disk (USB stick), the FAT32 partition has type 12, not the type of an EFI System Partition, and it
  has no default drive letter. The library finds it by its identity, not by a letter. Its identity is the 32-bit
  disk signature, the start LBA and the partition number. The firmware names the start LBA. Windows gives the
  start offset in bytes. The library divides the offset by the sector size.
- `Get-Disk` reports the stick as `IsSystem` true and `IsBoot` false. In the storage provider, "system" is the
  partition with the boot files.

For "the ESP that started this Windows", the route from the stick is a special case. Windows mounts the BCD
store of the NVMe ESP, not the store that started the system (BD-393). The witness of the stage gives the volume
of the stage for a start through the stage. For a start without the stage, the rule is an open question.

## The shared volume code

One body of code gives the volume identity and finds the ESP, so that the stage, the TPM core, the Installer and
the Control App do not each carry their own copy. The identity is the same on the three sides:

| Layout | Identity | Firmware side | Windows side |
|---|---|---|---|
| GPT | the partition GUID (16 bytes) | hard drive node, signature type 2 | `IOCTL_DISK_GET_PARTITION_INFO_EX`, `Gpt.PartitionId` |
| MBR | the disk signature, the start LBA and the partition number | hard drive node, signature type 1 | `IOCTL_DISK_GET_DRIVE_LAYOUT_EX` and the partition fields |

The files go on a short branch from main:

- `driver/common/volume.h` and `volume.c` (new): the identity as one structure, the parser of a hard drive node,
  the pack and unpack of the handoff record, the comparison and a text form. Pure C, host tested. The TPM core,
  the stage and the library compile the same two files.
- `driver/tpm/handoff.h`: one flag, `TPM_HANDOFF_VOLUME_MBR`. With the flag, the record holds the MBR identity.
  Without it, the record is a GPT partition GUID, as before.
- `driver/common/volume_win32.c` (new): finds the Windows volume name of an identity, and gives the identity and
  the layout of a volume. The TPM core uses it in place of its private search. The library uses it to find the
  ESP.

## Trust model (P6)

The P6 target is Secure Boot on by default. The decision:

- The stage is signed by the project image certificate. The firmware trusts it through `db`.
- The key set is one, and it already exists. It is the project `PK` and `KEK`, and `db` with the Microsoft
  certificates and the project image certificate. There is no second set. The private parts are only outside the
  repository.
- The Microsoft key goes in `KEK` beside the project key, so that `dbx` updates from Windows Update still pass.
  Unit A has no Microsoft key in `KEK` today, and its Windows records that it cannot apply its Secure Boot
  updates. This is a decision and it is not measured (trial 3).

The Installer meets three states on a P6 image, and acts on each:

1. Setup Mode (no `PK`): the Installer writes the keys (see layer 3).
2. User Mode with the project `PK`: the Installer reads the keys and compares them. A certificate that is not in
   `db` goes in with a KEK-signed update from Windows, measured on 2026-11-19.
3. User Mode with other keys: the Installer reports it. The user resets to Setup Mode in the Setup page. A `PK`
   clear signed by the project `PK`, from Windows, is a second route that is not measured (trial 4).

The revert is the clearing of the keys in Setup. The clearing also changes the BitLocker measurement in PCR 7.
If the user does not do the key step, the stage does not start with Secure Boot on. The Installer says this
plainly, and it does not promise the TPM.

## BitLocker

Each change of the boot path changes the measurements of the TPM. The stage measures the Secure Boot variables
into PCR 7 and the stage file into PCR 0. Three steps change the measured boot path: the key step (PCR 7), the
first start through the stage, and each update of the stage (PCR 0). The Installer suspends BitLocker before each
of the three, and the resume comes after a start with the new path.

## Component responsibilities

- The Installer applies, updates and reverts the stage files, the embedded CKS policy and the Windows TPM 2.0
  servicer on the volume that started Windows. It runs Layer 1 and Layer 2 together (`uninstall.cmd -RemoveEfiStage`
  reverts the stage and boot entry). It runs the one-time P6 key step with the user's consent, and it suspends and
  resumes BitLocker around each change of the boot path.
- The Control App shows the installed stage version, the route, the UEFI boot order and the Secure Boot state. It
  repairs and updates the stage files, and it switches the route, which means it repairs or removes the boot entry.
  It reads the witness of a start through the stage with one call in the library, `IOCTL_TPMSERV_GET_STATUS` on
  `\\.\Bc250TpmServicer`. `TPMSERV_HANDOFF_TAKEN` at this start means the stage ran with its TPM module. The device
  admits SYSTEM and administrators, so the Control App reads it with the rights of an administrator.
- The TPM core (`tpmcored.exe` as service `Bc250TpmCore`) reads the state files on the ESP, and it confirms a start
  through the handoff record. The reader in `EfiStage.cs` is shared by the Installer and the Control App.

The boot-entry action lives in the shared library (`EfiStage.cs`). It is one function with one consent and one log.
The Installer calls it during default installation, and the Control App calls it afterward for the repair and the
removal.

## The TPM state on MBR

The first part of the shared-code work is the durability of the TPM state on the MBR stick. On the stick route,
the stage logged "no state file: a new TPM is manufactured" at each start, and the core logged "no volume has the
partition GUID of the handoff" at each start. The cause is measured: the stage reads only a hard drive node of
signature type 2 (GPT) and leaves the identity zero for an MBR node, and the core looks only for a GPT partition.
The shared volume code gives both sides the MBR identity.

A second difference is in the code: the stage reads its state from the `tpm` sub-directory of the directory of
its own image, and the core writes to `\EFI\BC250\tpm`. The two agree only when the image is in `\EFI\BC250\`.
The Installer uses that directory on both media.

`STATE.md` of 2026-11-24 says that the TPM of the stick route keeps its endorsement key over a restart. The
stage log of the same day says the opposite. The trial of two starts shows which reading holds.

## To measure on unit A before the code

Every firmware write on unit A stays with a written plan and explicit consent.

1. The three `bcdedit` operations (copy, path, boot order) and the one-time start (boot sequence). The return is
   the deletion of the entry and the old order.
2. Two starts of the stick route with the new stage: the stage log names the identity, the state files appear in
   the `tpm` directory of the stage, and the second start continues the same TPM.
3. The `KEK` content of unit A as a list, and a `dbx` update with the Microsoft `KEK` enrolled.
4. A `PK` clear signed by the project `PK`, from Windows.
5. A P6 image with the `SecureBootSetup` record set and no `PK`: unsigned images start, and the `PK` write from
   Windows turns Secure Boot on with no SPI write.
6. The read of `SetupMode` on a stock image.

## Open questions

- The rule for "the ESP that started this Windows" on a start without the stage.
- The flash of the P6 image from the Installer and the Control App (EU Right to Repair) is a separate,
  safety-critical design. It is not in this note.
