<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The pre-OS TPM

## What it is

The TPM servicer (`driver/tpm`) gives Windows a TPM 2.0 after Windows starts: the stage publishes a CRB device
(`ACPI\MSFT0101`), the filter `tpmserv.sys` polls its page, and the user-mode core `tpmcored.exe` runs libtpms.
That TPM does not exist while the Windows Boot Manager runs. BitLocker unlocks the operating system volume in the
Boot Manager, through `EFI_TCG2_PROTOCOL`, so a TPM protector on `C:` needs a TPM before Windows.

The pre-OS TPM is the same TPM, started earlier. The stage runs libtpms itself, offers `EFI_TCG2_PROTOCOL` with a
TCG event log, measures the boot path, and at `ExitBootServices` hands the TPM state to the Windows core. The core
continues that state. Windows sees one TPM with one set of PCRs from the stage to the desktop.

## What it gives, and what it does not give

- BitLocker on `C:` with a TPM protector unlocks without a prompt when the boot path is unchanged, and asks for the
  recovery key when the measured path changes (another boot manager, another stage).
- It is not a hardware root of trust. The measurements start at the stage, not at the firmware, and the TPM state is
  a file on the EFI system partition. A person who has the disk and the board has the key. The state file is
  encrypted with a key derived from the board identity (see "The state on the EFI system partition"), so the disk
  alone does not give the key.
- A change of the stage image changes PCR 0. A stage update therefore suspends BitLocker for one restart first, the
  same rule that Windows uses for a firmware update.

## The parts

| Part | Where | Job |
|---|---|---|
| The C runtime of the stage | `tools/efi/tpm/crt` | The freestanding C library that libtpms and OpenSSL need: memory from one arena, strings, time, entropy |
| The TPM engine | `tools/efi/tpm/engine` | libtpms and OpenSSL built for the stage target, behind `tpm_engine.h` (start, process, get and set state) |
| The event log | `tools/efi/tpm/src/tl_log.c` | The crypto-agile TCG event log and the final events table (pure code, host tested) |
| The measurements | `tools/efi/tpm/src/tl_measure.c` | What the stage measures, into which PCR, in which order, including PCR 7 `EV_EFI_VARIABLE_AUTHORITY` (pure code, host tested) |
| The pre-OS NV store | `tools/efi/tpm/src/tl_nvstore.c` | Atomic A/B persistent state commits on dirty pre-OS NV changes (pure code, host tested) |
| The TCG2 protocol | `tools/efi/tpm/src/tpm_module.c` | The UEFI binding: the module, `EFI_TCG2_PROTOCOL`, `TPM2_Startup(TPM_SU_CLEAR)`, the `ExitBootServices` event |
| The handoff record | `driver/tpm/handoff.h` | The format that the stage writes and the filter reads (shared header, host tested on both sides) |
| The filter | `driver/tpm/filter` | Maps the handoff range, gives it to the core once through an IOCTL, then clears it |
| The core | `driver/tpm/core` | Continues the handed state, keeps the state files on the EFI system partition |

The stage module `tpm` (load option `tpm=0` turns it off) runs after the Secure Boot module (so any `sb.windows`
`GetVariable` filter is active when PCR 7 policy variables are read) and before the ACPI repair.

## The sequence of one start

1. **run.** The module reads the canonical state files under `\EFI\BC250\tpm\` on the EFI system partition and starts
   libtpms with the newer valid copy (or manufactures a new TPM when no file is there). In UEFI BDS, it always issues
   `TPM2_Startup(TPM_SU_CLEAR)`. Per the TCG PC Client PFP and TPM 2.0 Library Part 1, cold boot / unorderly shutdown
   performs TPM Reset (`SU_RESET`), while S4 Hibernate / Fast Startup after `TPM2_Shutdown(TPM_SU_STATE)` performs TPM
   Restart (`SU_RESTART`), preserving orderly NV state while resetting PCRs 0-15 to zero so pre-OS and OS measurements
   replay cleanly. It checks the active PCR banks (SHA-256 only), measures the pre-OS events (next section), installs
   `EFI_TCG2_PROTOCOL` and the final events table, and marks the stage as the TCG2 protocol owner. Because libtpms
   increments `gp.resetCount` and `gp.totalResetCount` and updates `gp.orderlyState` in persistent NV on every cold
   boot `SU_RESET` (as well as during manufacture or `PCR_Allocate`), `commit_nv_if_dirty()` writes the alternating A/B
   state file on the EFI system partition on every cold boot while boot services are active (not a no-op). Later
   commits within the same boot skip the write whenever the permanent state digest is unchanged. It allocates the
   handoff range as `EfiReservedMemoryType` and gives its address to
   the core of the stage (`stage->tpm_handoff`). The ACPI repair describes it in `Device (TPM0)`.
2. **gate.** The Secure Boot gate runs first and short-circuits on refusal (`STAGE_GATE_DENY`), so an unauthorized
   image is not measured into PCR 4. For allowed images under `sb.mode=enforce` when the stage owns
   `EFI_TCG2_PROTOCOL`, the Secure Boot module measures the authorizing `EFI_SIGNATURE_DATA` entry from `db` into PCR 7
   with `EV_EFI_VARIABLE_AUTHORITY` (deduplicated per authority entry). The TPM gate then measures the Authenticode
   digest of the next image (Windows Boot Manager, Linux `shim`/`GRUB`/`systemd-boot`/EFI stub, or any configured
   `next=` target) into PCR 4 and answers `STAGE_GATE_BIND`, so that the bytes that start are the bytes that were
   measured.
3. **The boot loader** (Windows Boot Manager, BitLocker, or a Linux loader) uses the protocol: `GetEventLog`,
   `HashLogExtendEvent`, `SubmitCommand`. Whenever `SubmitCommand` modifies persistent NV state while boot services are
   active, the module commits an atomic A/B update to the inactive state file on the EFI system partition so the update
   survives OS startup failure or a Linux-only boot without a Windows servicer.
4. **ExitBootServices.** The event of the module measures the `ExitBootServices` action into PCR 5. It writes the
   permanent and the volatile state of libtpms into the handoff range, wipes plaintext state and the board key from
   memory, and stops the protocol. The callback does not call firmware memory or file services: libtpms and OpenSSL
   allocate only from the arena of the stage C runtime.
5. **Operating system.** On Windows, the filter reads the handoff range, the core takes it, sets the two states into
   libtpms and starts without `TPM2_Startup`. `tpm.sys` finds a started TPM, as with a firmware TPM. On Linux, the
   stage works standalone without any Windows servicer: pre-OS measurements, Secure Boot enforcement, and persistent
   A/B NV state updates on the EFI system partition operate independently of Windows.

## The measurements

The order follows the TCG PC Client Platform Firmware Profile and the edk2 TCG2 driver, so that the Windows log
checks see a familiar log.

| PCR | Event | Data |
|---|---|---|
| 0 | `EV_NO_ACTION` (log only) | The Spec ID event: the algorithms and digest sizes of the active banks |
| 0 | `EV_S_CRTM_VERSION` | The stage version string, UTF-16 |
| 0 | `EV_S_CRTM_CONTENTS` | The Authenticode digest of the stage file |
| 7 | `EV_EFI_VARIABLE_DRIVER_CONFIG` | `SecureBoot`, `PK`, `KEK`, `db`, `dbx` as `GetVariable` returns them (an absent one with no data) |
| 7 | `EV_SEPARATOR` | Four zero bytes, before any image is verified |
| 4 | `EV_EFI_ACTION` | "Calling EFI Application from Boot Option" |
| 0-6 | `EV_SEPARATOR` | Four zero bytes |
| 4 | `EV_EFI_BOOT_SERVICES_APPLICATION` | The next image (gate), with `UEFI_IMAGE_LOAD_EVENT` |
| 7 | `EV_EFI_VARIABLE_AUTHORITY` | Under `sb.mode=enforce`: the authorizing `EFI_SIGNATURE_DATA` entry from `db` (deduplicated per authority) |
| 5 | `EV_EFI_ACTION` | "Exit Boot Services Invocation", "Exit Boot Services Returned with Success" |

The digest of the stage is the Authenticode digest of its file on the volume, not of the loaded image: the loaded
image holds relocations that depend on the load address, and PCR 0 must be the same at each start.

Without Secure Boot, BitLocker uses the PCR profile 0, 2, 4, 11. PCR 2 holds only its separator, PCR 11 belongs to
BitLocker.

## The handoff range

One range of `EfiReservedMemoryType` pages: a header (`handoff.h`: magic, version, length, the partition GUID of
the stage volume, the sizes of the two blobs, a SHA-256 over all of it), then the permanent state, then the volatile
state. The ACPI repair writes `Name (BCHO, Package () { address, length })` into `Device (TPM0)`. The filter reads it
with `IOCTL_ACPI_EVAL_METHOD` from the device below it. The range is not in `_CRS`, so the arbiter does not see it.

The filter maps the range cached (it is RAM, written by the processor), checks the header, copies the record for one
`IOCTL_TPMSERV_GET_HANDOFF` of the core, and then overwrites the range with zeros: the state holds the seeds of the
TPM, and no later reader must find them there.

## The state on the EFI system partition

- **Where.** `\EFI\BC250\tpm\state-a.bin` and `state-b.bin` on the volume of the stage. The core finds that volume
  by the partition GUID in the handoff header: it asks each volume for `IOCTL_DISK_GET_PARTITION_INFO_EX` and takes
  the GPT partition with that GUID (`driver/tpm/core/espstate.c`).
- **Format.** `magic | version | sequence | length | nonce | encrypted blob | tag`. The blob is the permanent state
  of libtpms. AES-256-GCM with a key that both sides derive from the board identity: SHA-256 over a constant label and
  the SMBIOS system UUID and baseboard serial. The key never goes to a file.
- **Writers.** Both the stage (during boot services, whenever pre-OS NV state changes) and the Windows core (for a TPM
  resumed from a handoff) write atomically to the inactive copy (`state-a.bin` or `state-b.bin`) with the next sequence
  number and a fresh random 96-bit nonce, then flush it. When the permanent state matches the SHA-256 digest of the
  committed copy, the write is skipped. Note that libtpms increments `gp.resetCount`/`gp.totalResetCount` and updates
  `gp.orderlyState` in NV on every cold boot `SU_RESET`, so each cold boot commits once to the alternating A/B slot.
  A power cut or write error leaves the previous active copy intact. The higher
  valid sequence wins at the next start.
- **Key.** SHA-256 over the label "BC-250 TPM state key, version 1", the 16 bytes of the SMBIOS type 1 UUID, the
  length (two bytes) and the bytes of the type 2 serial. Both sides read the same SMBIOS table: the stage from the
  configuration table, the core from `GetSystemFirmwareTable('RSMB')`. Any administrator of the running system can
  read that table, so the key protects the files on a disk away from its board, not against the system itself.
- **Reader.** The stage reads both files and takes the valid copy with the higher sequence. If an ESP write fails
  during pre-OS (for example on read-only media), the handoff flags `TPM_HANDOFF_PERMANENT_CHANGED` so the Windows
  core can retry.
- **No valid copy.** Both files absent: the stage manufactures a new TPM. One or both files present and none
  valid: the stage does not start a TPM and does not publish the device, and says why. A TPM that starts empty in
  silence would lose every sealed key without a word.

## OpenSSL UEFI Zen 2 assembly safety

`tools/efi/tpm/engine/openssl/bc250-uefi.conf` configures OpenSSL for `x86_64-unknown-windows` using the `mingw64`
perlasm scheme (Microsoft x64 ABI: no red zone, XMM6 to XMM15 callee-saved, assembled directly by clang). All C code in
the stage and engine compiles with `-mno-red-zone -mno-avx -mno-avx2 -mno-fma` so the compiler emits zero VEX or EVEX
instructions before the OS configures `XCR0`. At runtime, `tools/efi/tpm/crt/crt_stdlib.c` returns a fixed
`OPENSSL_ia32cap` mask (`~0x1800180000000000:~0xFFFFFFFFDC230020`) that clears AVX, OSXSAVE, FMA, XOP, AVX2, AVX-512,
VAES, VPCLMULQDQ, and higher extended AVX words while keeping scalar (BN, BMI1/BMI2, ADX) and 128-bit XMM (SSE2,
PCLMULQDQ, AES-NI, SHA-NI) paths active on Zen 2. Pass `-NoAsm` to `tools/efi/tpm/engine/build.ps1` for the pure-C
fallback target (`BC250-UEFI-x86_64-noasm`).

## The failure policy

The stage starts Windows on every path. A TPM that did not start means no protocol and no device. BitLocker then asks
for the recovery key, which is the right answer to a changed platform. The core without a handoff (stage with
`tpm=0`, or the stage of an earlier version) keeps the behaviour of the servicer: its own `TPM2_Startup`.

## The test plan

- **Host tests.** The event log against the TCG format (and a parser check against a real Windows measured-boot log
  as a positive control), the measurement order, the handoff record (write, check, corrupt, refuse), the state file
  (sequence choice, refusal, key derivation), and the engine: the same objects of the stage target linked into a host
  program run `TPM2_Startup`, `PCR_Extend`, `Create`, `Unseal`, `GetState` and `SetState`, and a resumed TPM answers
  the unseal of a key that was sealed before the handoff.
- **Lab steps.** (1) The stage with the module: the log shows the TPM start and the measurements. `Get-Tpm` in
  Windows is ready, and `TPM2_PCR_Read` of PCR 0 and 4 equals the replay of the Windows measured-boot log. (2) Two
  stage boots give the same PCR 0, 2 and 4. (3) BitLocker: the recovery password to `secrets\`, a TPM protector on
  `C:`, encryption of the used space, then a stage boot that unlocks without a prompt.
