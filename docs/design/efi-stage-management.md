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

An operator places the stage by hand (see the stage README, `tools/efi/stage/README.md`):

- The file `bc250-stage.efi` goes to `\EFI\BC250\` on the ESP. The files beside it are `db.esl`, `dbx.esl`,
  `core-unlock.mark` and `bc250-stage.log`.
- There are three ways, and all are manual. They are a one-time start from GRUB on the stick, a one-time start
  from a UEFI shell, and a boot entry made with `efibootmgr` from Linux. The boot entry and the change of the
  boot order are NVRAM writes.

No product component manages any of this today:

- The Installer (`tools/win/amdgpu_wddm_setup`) installs the driver with `pnputil`. It does not touch the ESP,
  boot entries or Secure Boot, and it does not tell NVMe from USB.
- The Control App (`tools/win/amdgpu_wddm_control`) changes two BCD elements for the full-resolution start
  (`ScaledStart.cs`). It does not manage the stage.

## Architecture

The feature has three layers. Layer 1 writes no firmware. Layer 2 and layer 3 write firmware, and each is a
separate step with the user's consent.

### Layer 1: the stage files on the ESP

The default install writes files only. It copies the signed `bc250-stage.efi` and its database files to
`\EFI\BC250\` on the ESP of the system disk. No boot entry loads them, so this step is reversible. The
Installer applies, updates and reverts these files. The Control App shows the installed version and the state,
and repairs or updates the files.

### Layer 2: the start through the stage

The boot entry is a separate step with the user's consent:

- The Installer makes a new firmware entry that is a copy of the Windows Boot Manager entry (`bcdedit`: copy,
  then set the path, then set the boot order). It does not change the path of an existing entry, because a
  Windows update can restore that path.
- The first start is one-time (`bcdedit` boot sequence). The entry becomes permanent only after a start that
  the TPM core confirms through the handoff header from the stage. The revert is the deletion of the entry.
- On USB, the start is `\EFI\Boot\bootx64.efi` on the FAT32 partition of the stick, or the GRUB chain, as in
  the lab today.

### Layer 3: the keys in the firmware

Secure Boot is on by default on P6, so the firmware must trust the stage. This needs the project keys in the
firmware. The trust model section gives the decision and the one-time step.

## Media detection and the ESP

One body of code detects the medium and finds the ESP. It serves the stage, the TPM core, the Installer and
the Control App, so that the four do not each carry their own copy:

- On a GPT disk (NVMe), the ESP is the partition with the EFI System partition type GUID.
- On an MBR disk (USB stick), the ESP is the FAT partition that holds the boot loader.

The code reports the layout (GPT or MBR), the ESP volume and the path `\EFI\BC250\`. The first part of this
work is the durability of the TPM state on MBR.

## Trust model (P6)

This is the decision the feature records.

- The stage is signed by the project image certificate. The firmware trusts it through `db`. Secure Boot is
  on by default.
- The key set is one, and it already exists. It is the project `PK` and `KEK`, and `db` with the Microsoft
  certificates and the project image certificate. The Microsoft key is in `KEK` beside the project key, so
  that `dbx` updates from Windows Update still pass. There is no second set.
- On a machine with the Microsoft keys, the project certificate does not enter `db` without Setup mode (that
  is, without a `PK`). This is a one-time step. The user clears the keys in Setup. The machine then restarts
  to the project EFI application, which writes `KEK`, `db` and, last, `PK`. The revert is the clearing of the
  keys in Setup.
- If the user does not do the key step, the stage does not start with Secure Boot on. The Installer says this
  plainly, and it does not promise the TPM.

The write split follows from this:

- The Installer writes the stage files and the boot entry, and both are reversible.
- The keys go to the firmware one time, with the user's consent in the Installer, with a restart and a known
  revert.
- The Control App shows the state, repairs the files, updates the stage and switches the route.

## BitLocker

The firmware writes and the change of the boot path touch the measurements that BitLocker relies on. The
Installer suspends BitLocker before the key step and resumes it after.

## Component responsibilities

- The Installer applies, updates and reverts the stage files on the ESP. It makes the boot entry as a separate
  consented step. It runs the one-time key step with the user's consent, and it suspends and resumes BitLocker
  around it.
- The Control App shows the installed stage version, the route and the Secure Boot state. It repairs and
  updates the stage files, and it switches the route.
- The TPM core reads the state files on the ESP, and it confirms a start through the handoff header. This is
  in place on main.

## To measure on unit A before the code

- The three `bcdedit` operations that make the boot entry (copy, path, boot order).
- The one-time start (boot sequence).

Every firmware write on unit A stays with a written plan and explicit consent.

## Open questions

- The exact ownership of the boot entry between the Installer and the Control App.
- The behaviour when the stage is present but the firmware does not trust it (Secure Boot on, keys not
  written).
- The order of the revert when a boot entry exists and the ESP files are removed.
