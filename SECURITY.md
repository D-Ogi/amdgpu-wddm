<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Security and authenticity

A GPU driver runs in the Windows kernel. The BC-250 community has already seen fake "drivers" that were malware (`docs/prior-art.md`). A license does not stop people who ignore licenses, so this project relies on verifiability.

## What counts as genuine

- The source in the author's repository, and releases cut from it by the author (D-Ogi).
- Every release lists SHA-256 checksums of its files, and the checksum file is signed with the author's key. The key fingerprint is published in the repository README once the first release exists.
- The project does not distribute Windows images, activators, "all-in-one" installers, modified BIOS files or AMD firmware. Anything bundling our name with those is not ours.

## What users should do

- Build from source, or verify the signature and checksums before installing anything.
- Install the driver only from the releases of this repository. This project does not verify a driver build that another program, loader or site carries, also when it comes from this source code. Such a build can contain malware.
- Never disable driver signature enforcement or enable Windows Test Mode for a binary whose source you cannot inspect. Preview releases are catalog-signed and run with UEFI Secure Boot on and Windows Test Mode off via Microsoft Custom Kernel Signers (CKS). Full Windows 11 25H2 HLK verification proceeds toward Microsoft WHQL signing.
- Treat any "BC-250 Windows driver" executable from chats, file hosts or video descriptions as hostile.

## Use of the project name

The license grants copyright permissions only. It does not grant permission to present a modified or repackaged version as the original. Forks must use a different name and must keep the `Required Notice` lines from `NOTICE`.

## Reporting a vulnerability or an impersonation

Open a private security advisory on the repository hosting service. Please do not open a public issue for an exploitable bug in kernel code.

## Safety of the tools in this repository

- `tools/diagusb` writes to two GPU registers only (documented in its README) and has a strictly read-only mode.
- `tools/diagusb/write_usb.ps1` erases a disk. It refuses to run without an explicit disk number, a matching device name, and an acknowledgement switch. Read it before running it.
- `tools/spiflash` can write the BIOS flash chip of a board through an external programmer. It is a tool for developers and not a part of a release. It writes only pinned images and reads the whole chip back. Nothing else in this repository flashes firmware or BIOS.
