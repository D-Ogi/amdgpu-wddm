<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# ADR 0022: more GPU families in one driver

Status: Accepted, 2026-12-22.

This decision defines how a second AMD GPU family enters the driver.
It adds no PCI ID to a release and makes no claim of support for a second device.
It changes two rules of [ADR 0021](0021-board-chip-adapter-separation.md) and keeps the others.

## Context

The driver supports one chip, Cyan Skillfish, on one board, the BC-250.
The first new family is Phoenix: GC 11.0.1, SDMA 6.0.1, MMHUB 3.0.1 and DCN 3.1.4.
Each of these blocks has another version than the BC-250, and the display has its own microcontroller.

The Linux driver amdgpu has one file for each version of a block, under the MIT licence.
Our code for the BC-250 is a transcription of such files.
A transcription can lose a step or a bit, and some of our defects came from this.

On the host, the complete AMD files for Phoenix compile with the WDK and link next to our code.
This test proves no behavior on a device.

## Decision

### One driver, one boundary

One kernel driver binary and one user-mode package serve all families.
Each family has its own INF and its own firmware list.

The internal boundary is at the request of Windows, not at a hardware block.
Six owners stand below the Windows part:

| Owner | Content |
|---|---|
| Order | One ordered procedure for each family and transition: start, failed start, stop, sleep, wake, reset |
| Graphics core | Power, GFXOFF, the graphics hub, the queue firmware, engine reset, snapshot |
| Address space | Page tables, entry format, VMIDs, invalidation, the flush of the host data path |
| Queue | Create, submit, suspend, resume, reset, progress |
| Display | Mode, flip, vertical sync, pointer, output power |
| Inventory | Block versions, exceptions, firmware list, register allow-lists, capabilities for user mode |

Each operation of an interface states the highest IRQL of its caller and if it can wait.
It also states its answer when the hardware has no power.
"Not readable now" is a valid answer, and no code reads it as "idle".

### A new family uses the complete AMD files

A new family uses the unmodified MIT block files of AMD with the MIT headers of AMD, in a library of its own.
We write the services below them.
The list of services is closed, and each service has an owner, a stated IRQL, a stated wait and a test.
A missing service stops with its name. It never reports a success.

The code of the BC-250 stays.
It moves behind an interface only with a proof that its register, packet and page table output did not change.

These rules apply to the imported files:

- All files of one library come from one Linux version, and a necessary change is a patch file with its reason.
- Only MIT, or "GPL-2.0 OR MIT", is permitted. `PROVENANCE.md` has a row for each file.
- No source file includes both layouts of `struct amdgpu_device`. Only plain C types cross the edge of the library.
- The symbols of the library have a prefix, and a gate fails when a name of one side resolves to the other side.
- The files compile without AVX and x87 code, and no stack frame is larger than 4,096 bytes.
- A test substitute never goes into an image for a device.
- Each global variable is constant after the start, or it becomes state of an adapter.

A file goes back to our own code when it fails one of these rules.

### Cold hardware paths and hot rendering paths

Cold hardware paths stay on the isolated AMD block files: startup, reset, power transitions, and mode changes.
Hot per-frame paths stay in Windows-native code: submission, synchronization, memory management, and presentation.
Replace a shimmed path with Windows-specialized code only when hardware profiling measures a real cost, and do not rewrite cold paths without measurement.

### Admission has three steps

1. The driver compares the PCI identity and the resources from Windows with its table. An unknown device fails here, with no access from us.
2. The table names the accesses that read the IP table: the transport, the range and the length. No other access happens in this step.
3. The driver compares the block versions with the family. An unknown combination, a missing table and a damaged table are three different refusals. Each refusal comes before the first programming write.

After these steps, all code asks the inventory. No other place looks at a PCI ID.

### Limits that stay

One adapter is active at a time.
Board functions need the positive identification of the board, in the driver and in each tool.
A release INF contains only PCI IDs that we tested on a device.

### Display of the first new family

Three candidates exist:

- the complete display core of AMD
- a hybrid: the firmware interface and the mode calculation of AMD with our own Windows code
- our own code

The hybrid is the first candidate, and the complete display core is the reference.
The same tasks on the device decide:

- take over the internal panel
- change the mode
- deliver a flip
- sleep and wake
- measure the cost of the same work

## Order of work and acceptance

| Step | Result | Required proof |
|---|---|---|
| M1 | Recording of all hardware accesses, inventory, board gates in the driver and the tools | Host tests, and a run on the BC-250 for each change of the kernel driver |
| M2 | The Phoenix library with real services | Link gate without test substitutes, fake registers, two simulated adapters |
| M3 | The first start on the new device reads the inventory and then ends on purpose | A report equal to the independent reading, and no write outside the list |
| M4 | Memory, interrupts, firmware, graphics core and the first copy, without an output | Data read back, a fence, and a tested undo after each failure |
| M5 | Graphics and compute, without an output | Data read back, and a working engine reset |
| M6 | Display | The tasks of the display section, seen from outside |
| M7 | Desktop, sleep, reset | HLK tests and application gates on the device |

Each step on the new device has its own plan with the exact operations, the stop rule and a tested recovery.
The author of a plan does not approve it.
The BC-250 keeps its release gates at each step.
A release for a new family is a separate decision.

## Alternatives

| Alternative | Why not |
|---|---|
| One interface for each hardware block | One job crosses six interfaces, and nobody owns the flush |
| One driver for each family | Each fix of the Windows part is necessary several times |
| Version conditions in the present code | Each later device can break the BC-250 |
| A complete Linux layer with its memory manager and scheduler | Windows does this work itself |
| Our own transcription for each family | Steps and bits get lost, and each new Linux version needs a manual comparison |

## Consequences

The driver holds two sets of block code: ours for the BC-250 and AMD's for a new family.
A fix in AMD's files comes with a new Linux version. A fix for the BC-250 stays manual.
Concurrent adapters, desktop cards, video decode of the new family and hardware scheduling are not part of this decision.
