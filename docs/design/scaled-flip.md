<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Scaled flip of plane 0

Revision of 2026-12-14: 47d8f3198 removed this page. It is back because `driver/kmd/dcn_plane.h` names it as
the place of the design, the Microsoft contract and the stages, and no other file holds the contract table and the
list of known gaps. The text is the one of 58df3a401 (2026-12-11), and no later commit changes the scaled plane
code. Only the link to the removed display modes page changed.

This is BD-223. It is the first part of stage C of the display modes work and of
[mpo.md](mpo.md): one plane, plane 0, that is smaller than the source mode and that the display hardware scales.
The MPO3 request and flip implementation is compiled in both flavours. For a display IP row that proves scaled
plane 0 (`dcn_caps.h`, `BC250_DCN_SCALED_PLANE0_PROVEN`), `WddmScaledPlaneStart` enables single-plane scaled MPO3
by default in both flavours when the DirectFlip handshake is open and the start runs at WDDM 2.1 or later
(`CHECK` at 2.1, `CHECK | STRETCH_CAPS` from 2.2). On DCN 2.01 (`Bc250DcnCaps201`), `ScaledPlane0` is `BC250_DCN_SCALED_PLANE0_PROVEN`. DXVK WDDM 2.9 (`DwmUseDxvk`) is
the default desktop compositor, and the legacy WDDM 1.3 `bc250d3d_zink` fallback front is permanently MPO-inert
(`MaxPlanes = 1`, `NumCapabilityGroups = 0`, `S_OK`, no `D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY`). Windows 11
`dwmcore.dll` enters a black-screen device-removal loop when the kernel driver advertises `SupportMultiPlaneOverlay`
while DWM runs an MPO-inert user-mode driver. To stop that loop, `WddmStart` gates `WddmScaledPlaneStart` on
`Bc250DesktopMpoAdmitted` (`gdi_admission.h`).

`Bc250DesktopMpoAdmitted` requires the GPU desktop route (`GpuPresentGate` and `CddDwmInterop`), `DwmForceCpu` off,
and `DwmUseDxvk` on. Driver Verifier isolation rules 33 and 36 forbid opening the `SOFTWARE` hive from the kernel
driver. So `DwmUseDxvk` uses the same two-copy contract as `DwmForceCpu` (BD-296): the router reads
`HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter\DwmUseDxvk`, and `GuardReadDesktopDxvk` reads
`HKLM\SYSTEM\CurrentControlSet\Services\bc250kmd\Parameters\DwmUseDxvk` at `DriverEntry` through
`IoOpenDriverRegistryKey`. An absent `Parameters\DwmUseDxvk` admits DXVK. A `REG_DWORD` value of 0, another value
type, or a read failure suppresses `ScaledPlane` to 0 in both flavours (even when `LabScaledPlane` is set), so
`SupportMultiPlaneOverlay`, `SupportMultiPlaneOverlayImmediateFlip`, and `BC250_SCANOUT_CAPS_MPO` stay off. The
installer mirrors `DesktopRouter\DwmUseDxvk` into `Parameters\DwmUseDxvk` on install, upgrade, and repair, and
`uninstall.ps1` removes both copies.

When `SupportMultiPlaneOverlay` is active at WDDM 2.1 or later and `FlipCaps.FlipImmediateMmIo` is set, the kernel
driver also sets `SupportMultiPlaneOverlayImmediateFlip` (and `DXGK_MULTIPLANEOVERLAYCAPS.Immediate` from WDDM 2.2),
while `MaxQueuedMultiPlaneOverlayFlipVSync` stays 0. At WDDM 2.0 release keeps `ScaledPlane` at 0 because release has
no MPO1, MPO2 or MPO3 DDI. The MPO2 entry points and two-plane group preflight remain lab-only.

## The problem

A game whose flip-model swap chain is smaller than the panel mode does not get independent flip. The lab example
is Cyberpunk 2077 at 1920x1080 on a 1920x1200 panel. DWM composes the chain and stretches it with the 3D engine.
The time from present to display is 49 ms, and the frames judder. At the native size the same game gets
independent flip (M15.14, [direct-flip-handshake.md](direct-flip-handshake.md)).

The KMD gives Windows no plane that can scale. `SetVidPnSourceAddress` takes only a surface of the source mode's
size (`scanout_admit.h`, `BC250_SCANOUT_GEOMETRY`). Windows can flip a smaller chain only through the
multiplane-overlay (MPO) DDIs, which say where the plane goes on the screen.

## The contract

The sources are the WDK 10.0.26100 headers (`shared/d3dkmddi.h`, `km/dispmprt.h`) and the Microsoft pages
`display/multiplane-overlay-vidpn-presentation.md` and `display/multiplane-overlay-hardware-requirements.md`
(windows-driver-docs, staging 110f60ea).

This design is of `WDDMVersion` 2.0 (ADR 0019 B1), where the MPO DDIs are the "2" family. Since ADR 0019 stage B4
(BD-307), the level of a start is the `WddmVersionCap` setting, default 2.9. From 2.1, dxgkrnl flips plane 0
through the MPO3 DDI ([mpo.md](mpo.md)). The lab has no scaled-flip result at 2.9 yet. The two "2" family DDIs are
in the WDDM 2.0 block of `DRIVER_INITIALIZATION_DATA`, before `SetVideoProtectedRegion`, so `WddmCheckReserved` accepts
them. The "3" family of [mpo.md](mpo.md) is after that block and needs a later `WDDMVersion`.

| Item | What the lab flavour does |
| --- | --- |
| `DXGK_DRIVERCAPS` | `SupportMultiPlaneOverlay` TRUE and `MaxOverlayPlanes` 1 (the count includes the primary) when bit 0 is on |
| `DxgkDdiCheckMultiPlaneOverlaySupport2` | PASSIVE_LEVEL. `Supported` TRUE only for the plane that this document admits and that DML fits into the clocks that run |
| `DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay2` | Up to DIRQL. Programs plane 0 through the same transaction as `SetVidPnSourceAddress` |
| `SetVidPnSourceAddress` | "The driver should disable all non-primary overlay planes": there is no other plane. The primary keeps its shape when `hAllocation` is NULL |
| VSync report | `CRTC_VSYNC` by default. With bit 1, `DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY` with one `DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO` for layer 0 |
| `SetVidPnSourceVisibility` FALSE | Blanks the pipe, as today. That disables plane 0, the only plane |

The register writes of one flip post at one vertical blank: the shape and the address are written inside one
`OTG_MASTER_UPDATE_LOCK` (`dcn.c` `DcnFlipWriteSequence`). That is the atomic-post rule of the hardware
requirements page.

## The switch

`LabScaledPlane` is a REG_DWORD under the driver's Parameters key. The lab KMD reads it once at `DriverEntry`, and
`WddmStart` latches it. It is open only while the DirectFlip handshake is on and the display IP row is `WITNESS` or
`PROVEN` (`Bc250DcnCapsScaledPlane0State`), because the plane needs the flip path and the scan-out rule. On a
`WITNESS` row, an absent `LabScaledPlane` keeps `ScaledPlane` at `0` in both flavours and an explicit
`LabScaledPlane` opts in on lab builds. On a `PROVEN` row (DCN 2.01), absent `LabScaledPlane` uses the release
default (`0x9` from WDDM 2.2, `0x1` at 2.1, `0` at 2.0) and an explicit `LabScaledPlane = 0` overrides it to `0`
for A/B controls. The release flavour never reads `LabScaledPlane`.

The switch is not a setting of the state catalog (`driver/state/catalog.json`), for the same reason as
`LabGdiHwAccel`. A new catalog entry changes the catalog identity, and `DriverStateInit` refuses a KMD image whose
catalog is not the catalog of the installed package. A lab arm changes only the KMD image, so the switch must not
change the catalog. The start log has a line for the read: `lab: scaled plane selector ...`.

| Bit | Meaning |
| --- | --- |
| 0 | The MPO caps and the Check answer. Without this bit, Check says "not supported" and the caps stay as before |
| 1 | The VSync goes to the OS as the MPO type |
| 2 | `MaxOverlayPlanes` 2 in place of 1, and `MPO_PLANE1` in the caps trailer, so that the front of the compositor also reports 2. A lab question only: Check still refuses a second plane. Only on a start below WDDM 2.2 (the planes clamp, below) |
| 3 | `STRETCH_CAPS` (0x8). The caps DDI `DxgkDdiGetMultiPlaneOverlayCaps` ([mpo.md](mpo.md#the-caps-of-a-22-and-later-driver)) answers `StretchRGB`, both filters, a stretch of 16.0 and a shrink of 4.0. It has an effect only with bit 0 |

`WddmStart` delegates to `WddmScaledPlaneStart`, which masks an explicit lab value with 0xF
(`BC250_WDDM_SCALED_PLANE_MASK`, `WddmScaledPlaneLatch`), keeping only the four bits above. It stores 0 when bit 0
is clear, the handshake is off, `Bc250DesktopMpoAdmitted` is false, or the display IP row is `NONE` (and in release
whenever the row is not `PROVEN`). When the desktop route suppresses MPO, `WddmStart` logs
`wddm: scaled plane MPO suppressed by desktop route (gpu <0|1>, kill <0|1>, dxvk <0|1>)`. The start log also has
`wddm: scaled plane 0x<stored> (LabScaledPlane 0x<raw> set <0|1>, handshake <0|1>, ip <0|1|2>, lvl 0x<level>)` in lab
and `wddm: scaled plane 0x<stored> (handshake <0|1>, ip <0|1|2>, level 0x<level>)` in release, where `ip` is the
`BC250_DCN_SCALED_PLANE0` state (`0` = `NONE`, `1` = `WITNESS`, `2` = `PROVEN`). An unknown bit in an explicit lab
override is visible as the difference between the stored value and the raw value.

The planes clamp: from WDDM 2.2 the graphics kernel also reads the plane count of
`DxgkDdiGetMultiPlaneOverlayCaps`, which answers `MaxPlanes` 1. On such a start, `WddmMpoFlags` ignores bit 2, so
that `MaxOverlayPlanes` and the front of the compositor also say 1, and the start log has
`wddm: scaled plane bit 2 clamped at level 0x<level>: 1 plane, the count of the caps DDI`. On 2026-11-06 (kit-s2d-r3,
`LabScaledPlane` 5 at 2.9, before the caps DDI), a `MaxOverlayPlanes` of 2 lost the native DirectFlip. A second
plane comes back with the commit that makes the check and the caps DDI admit it (Part Y).

## What the KMD admits

`dcn_plane.c` (`Bc250PlanePrepare`) decides without register access or floating point. `wddm.c` translates the
DDI's plane into `BC250_PLANE_REQUEST`. Each refusal has a verdict number, which the log and the summary carry
(`enum bc250_plane_verdict`, append only).

| Rule | Verdict | Why |
| --- | --- | --- |
| One plane, layer 0, enabled | `count`, `layer`, `disabled` | This stage has pipe 0 only |
| The source mode is the timing's active area | `source-mode` | A source mode that stage A scales would need the post-composition step, and DCN has no scaler after the blend |
| No mirror, rotation, alpha blend, interlace or stereo | `mirror`, `rotation`, `blend`, `interlaced`, `stereo` | Not programmed here |
| sRGB colour space (`RGB_FULL_G22_NONE_P709`) | `color-space` | No input CSC is programmed |
| Stretch quality BILINEAR or HIGH | `stretch-quality` | The 4-tap polyphase upscale filter meets both |
| ARGB8888, ABGR8888 when the plane formats are open, no 10-bit | `format` | The rows of the scan-out rule (`bc250_scanout_caps.h`). DCN 2.0.1 cannot scale FP16 |
| The allocation passes the scan-out rule at its own size | `scanout` | `Bc250ScanoutAdmit`. The flip checks residency and the address again |
| 64x64 to 16383x16383 | `surface` | The plane caps of Linux `dcn201_resource.c`, and the 14-bit viewport fields |
| Any pitch (stage S2) | - | The flip programs the plane's own display plan. See below. `pitch` is the verdict of stage S1 and is not given now |
| `SrcRect` is the whole allocation | `src-crop` | A crop needs the viewport start and the init phases of a clipped source |
| `DstRect` inside the source mode, `ClipRect` contains `DstRect` | `dst-bounds`, `clip` | The `ClipRect` text says "relative to the DstRect". A clip that cuts the plane is refused, so both readings give the same answer |
| At most 4 times down and 16 times up in each direction. A downscaled source wider than the timing is at most 3840 wide | `downscale`, `upscale` | `max_downscale_factor` 250, `max_upscale_factor` 16000 and `max_downscale_src_width` 3840 of `dcn201_resource.c`. Downscale is from stage S2 |
| The scaler plan | `scaler` | `Bc250ScalerPlanRecout` (`dcn_scale.c`) |
| DML fits the scaled pipe into the clocks that run | `dml`, `clocks` | The flip changes no clock. The DENTIST belongs to the commit |
| The plan's VSTARTUP and VUPDATE offset are the ones of OTG0 | `global-sync` | See below |
| The plan passes the range checks of the requestor writes | `dml` | `Bc250Dcn201RequestorValidate`: a plan that Check approves is one the flip can write |

A plane of the source mode's size at the origin, at the committed pipe's pitch, is the identity plane. It is the
full-size flip of today and needs no DML. The same geometry at another pitch is a plane: a 1:1 scaler and its own
display plan.

### The display plan of a plane (stage S2)

Stage S1 kept the request (RQ) and delivery (DLG, TTU) registers of the commit, so a plane needed the pitch of the
committed pipe. The S2 probe on the lab timing found that this was not safe even at that pitch: DML gives another
VREADY and VUPDATE width for every scaled plane (369 and 275 for 1280x720 against 340 and 255 for the mode). So from
stage S2 the flip programs the whole display plan of the plane, at the plane's own pitch.

Inside the acknowledged OTG0 lock the order is the order of Linux for DCN 2.0.1 (`dcn20_prepare_bandwidth`, then
`dcn10_program_pipe` with `dcn10_update_dchubp_dpp`, the `program_pipe` of `dcn201_init.c`). AMD `hubp201_setup` says that OTG is locked when it is called
and that its registers are double-buffered. The steps are:

1. The watermarks, raised only (`hubbub201_program_watermarks` with `safe_to_lower` false).
2. The global sync (`optc1_program_global_sync`): VREADY and the VUPDATE width of the plan.
3. The requestor (`hubp201_setup`): the RQ, DLG and TTU registers of the plan.
4. The scaler, as in stage S1.
5. The format, the pitch and the address, as before.

The first plane flip saves the mode's global sync (`Bc250OptcReadGlobalSync`) and the fields that the requestor
setters write (`BC250_DCN201_REQUESTOR_SAVE`: the AMD setters run once in capture mode, which reads and records and
writes nothing). A flip from one plane to another keeps that save. The next full-size flip writes the saved global
sync, then the saved requestor fields, then the 1:1 shape, in its own lock. `DcnPlaneShapeModeset` does the same in
its own lock for a mode program of `modeset.c`, which writes only the scaler. A commit of `connector_link.c` writes
the whole pipe, so there the save is old and is dropped.

These are the deviations from Linux:

| Linux | This driver | Why |
| --- | --- | --- |
| `dcn20_optimize_bandwidth` lowers the watermarks after the frame | The watermarks stay raised until the next commit | A flip cannot wait for that frame. A raised watermark is safe for the requestor on the pipe now |
| The watermark cache of `hubbub` | The cache is what the registers hold now (`floor(register * 1000 / MHz)`) | No cache lives across the owners of the pipe (the firmware, a commit, a plane). `convert_and_clamp` truncates, so AMD writes exactly the watermarks that are not lower |
| `dcn10_program_pipe` can write a new VSTARTUP, then calls `set_vtg_params`, which moves `VTG0_FP2` with it | VSTARTUP and the VUPDATE offset must equal OTG0's (verdict `global-sync`) | The flip does not program the VTG. DCN 2.0.1 plans VSTARTUP at its maximum for the timing (`use_maximum_vstartup`), so a plane on the committed timing has the committed VSTARTUP. The VUPDATE offset is where the flip latches |
| The pipe's state is the new context | The way back is the saved register fields | No second context exists in the flip |
| `DET_BUF_PLANE1_BASE_ADDRESS` of the plan | The format registers keep the commit's value (`DcnPlaneFormatRegisters`) | Plane 1 holds chroma only. For an RGB plane the field has no effect. The YUV step (S4) must write the plan's value |

On the lab timing (1920x1200, HTotal 2080, VTotal 1235, 154000 kHz, DP x4, DCHUB reference 50000 kHz) every plane of
this stage gives VSTARTUP 22 and VUPDATE offset 520, the values of the mode. The DPP clock is 154462 kHz for 1:1, for up and for a downscale to a half in each direction (2560x1440 and
3840x2400 on the mode). DML multiplies the pixel clock by the product of the two ratios over 4. A 4 times downscale in
both directions thus needs 617848 kHz, more than the budget, so it is refused with `clocks`.

### DML

Check runs DML201 (`ConnectorLinkPlaneDml`) at PASSIVE_LEVEL under `Connector.Operation`, with the floating-point
state saved. The input is the committed timing, output, lanes and clocks of the link, with the plane's pitch,
viewport, recout and taps. The budget is the clocks that run: the firmware's clocks for an inherited link, the
commit's DML clocks for an applied one. For the lab case the host test gives DISPCLK 156007 kHz and DPPCLK
154462 kHz, the same as the full-size pipe.

DML cannot run in the flip DDI, which can be at DIRQL. Check (`DcnPlaneCheck`, `dcn.c`) therefore keeps the last four
approved planes in a table, each with its shape, its pitch, its whole DML plan and the mode stamp that was current
before DML ran. The flip DDI plans the plane again (integer only) and asks `DcnPlaneApproved`. In the transaction,
before any write, `DcnPlaneShapeAdmit` copies the plan of the same shape and pitch under the same stamp, because
Check can replace the entry before the locked step runs. Each entry has a sequence count, odd while Check writes it,
so a reader takes no lock. A plane that is on the pipe now stays admitted after its entry is replaced. Every program
of the pipe by a mode increments the stamp (`DcnPlaneShapeModeset`), so an approval does not survive a mode change.
A plane that is not in the table is refused with `STATUS_INVALID_PARAMETER` and counted as `unapproved`.

## The flip

`SetVidPnSourceAddressWithMultiPlaneOverlay2` converts plane 0 into a `DXGKARG_SETVIDPNSOURCEADDRESS` (segment,
address, allocation, contexts, flags, duration) and calls `WddmFlipEntry` with the shape. That is the entry of
`SetVidPnSourceAddress`: the same two entries (above and below DISPATCH_LEVEL), the same transaction, the same
writer rules and the same E5 path ([vidpn-flip.md](vidpn-flip.md) section 7.2). The transaction changes in four
points:

1. The surface checks use the shape's source size.
2. A shape needs an allocation and an open flip gate. Otherwise the answer is `STATUS_NOT_SUPPORTED`.
3. A different shape is a change, also at the same address. A full-size flip after a scaled one is a change.
4. A flip with no allocation keeps the current shape (`DcnPlaneShapeCurrent`), because its surface is the same.

`DcnFlipSourceAddressShaped` checks the shape against the source mode (`DcnPlaneShapeAdmit`) before any write. A
plane takes any pitch. A full-size flip keeps the pitch rule of the pipe. In the acknowledged lock it writes the
plane's display plan and shape before the address (`DcnPlaneShapeLocked`, in the order of the section above). A plane
that is on the pipe at the same pitch is not written again, so a run of game frames writes the plan once. The same
shape at another pitch writes the global sync and the requestor, not the scaler. Every write sequence without a shape
puts the mode's registers back first, so the next desktop flip, a restore or a writer always ends a plane in its own
update. A failed write counts the pipe as neither the plane's nor the mode's, so the next flip writes again: a plane
writes its plan, and a full-size flip writes the saved fields that are still on record.

A shape change at the same address is retired by the pending bit of that address, which the hardware clears at
the VUPDATE that also takes the shape, because both are in one lock. The BD-223 transaction audit of 2026-10-22
notes that an equal address does not prove new attributes in general. The lab check therefore compares the
shape counters with the flips, and a later step reads the scaler back.

The CPU copy of the present path (`DcnScanoutMapping`) is refused while the plane is scaled. Its copy has the
source mode's size and would run past the smaller allocation.

## Deviations from the Microsoft requirements

The HLK MPO tests are not expected to pass at this stage. These are the known gaps:

| Requirement | This stage |
| --- | --- |
| At least one plane can shrink and stretch | Both from stage S2. Shrink to a quarter, if DML fits the DPP clock in the clocks that run |
| More than one plane | Plane 0 only (`MaxOverlayPlanes` 1) |
| Any `SrcRect` | The whole allocation only |
| Any pitch of the plane | Any pitch from stage S2 |
| A plane at any VSTARTUP | The committed VSTARTUP and VUPDATE offset only (`global-sync`). DML gives them for every plane of this stage on the lab timing |
| MPO immediate flip | Enabled at WDDM 2.1+ when `SupportMultiPlaneOverlay` and `FlipImmediateMmIo` are set (`WddmMpoImmediateFlipSupported`). Address-only flips execute immediate. Any shape, display-plan, pitch or format change demotes to next-VSync (`WddmFlipTransaction` and `DcnFlipSourceAddressShaped`) with `HsyncInterruptCompletion` at WDDM 2.2+ |
| `ClipRect` that cuts `DstRect` | Refused (`clip`) |

Each refusal is a "not supported" answer of Check, so DWM composes that case as before. Only a plane that Check
approved reaches the hardware.

## What else must exist before DWM uses the plane

The KMD part alone does not give a game the scaled flip. The user-mode half is the contract in
[mpo.md](mpo.md):

- The default desktop compositor is the DXVK WDDM 2.9 D3D11 UMD (`driver/umd/dxvk/ddi-dxgi-table.h`), which
  publishes MPO3 capabilities while the KMD scan-out caps trailer has `BC250_SCANOUT_CAPS_MPO`. The legacy WDDM
  1.3 Zink fallback front (`front-dxgi.cpp`) is permanently MPO-inert (`MaxPlanes = 1`, `NumCapabilityGroups = 0`,
  `S_OK`, no `D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY`), and setting both `DesktopRouter\DwmUseDxvk = 0` and
  `Parameters\DwmUseDxvk = 0` suppresses KMD MPO so hosted Zink stays black-screen-free.
- The shells ask for scan-out only for a swap chain of a source mode's size. `Bc250ScanoutAdmit` refuses an
  application allocation that did not ask for scan-out (`not-requested`). `bc250_scanout_primary_rule` admits a
  1920x1080 chain on the 1920x1200 mode while the trailer has `MPO` (`bc250_scanout_mpo_geometry`). The shells
  must call it with the new header before such a chain is a scan-out candidate.

Until both lanes exist, the lab trial of this stage measures the caps, the Check calls that DWM makes, and the
absence of a regression. It cannot measure the Cyberpunk case.

The lab trials of 2026-10-29 ran both lanes. DWM made no Check call with `MaxOverlayPlanes` 1 or 2, so no chain flips
scaled yet. The results and the next question are in [mpo.md](mpo.md#lab-status).

## Host tests

| Test | What it proves |
| --- | --- |
| `dcn_scale_test.c` (run_modeset.ps1) | `Bc250ScalerPlanRecout` and `Bc250ScalerProgramLocked`: the register file equals the one of `Bc250ScalerProgram` for the same plan, and nothing is written outside a held lock |
| `dcn_plane_test.c` (run_modeset.ps1) | Every verdict, the lab case, the DML verdict against the budget, and the global sync verdict, with DML201 itself |
| `dcn201_pipe_test.c` (run_dcn201_pipe.ps1) | `Bc250Dcn201RequestorLocked` over a running mode: the capture, the watermarks raised only and the checks before any MMIO. After every MMIO failure, the restore gives the register file of the mode back |
| `optc_test.c` (run_modeset.ps1) | `Bc250OptcReadGlobalSync` and `Bc250OptcGlobalSyncLocked`: VREADY and the VUPDATE width move, the rest refused before any write, every access failure |
| `dcn_plane_state_test.c` (run_dcn_plane_state.ps1) | The plane state of `dcn.c`: the approvals, the stamp and the order of the locked steps. Also the save at the first plane flip, the way back, the failures and the mode programs. Six negative controls |
| `dcn_flip_test.c` (run_dcn_flip.ps1) | `DcnFlipSourceAddressShaped`: the plane's size, the admission before any write, the shape inside the lock before the address, and the refusals |
| `vidpn_flip_test.c` (run_vidpn_flip.ps1) | `PlaneShapeFlips` at both levels: the shape as a change, the kept shape of a NULL allocation, the end of a shape, and the refusals. Three negative controls: `shape-not-a-change`, `null-drops-shape`, `shape-without-allocation` |
| `connector_link_test.c` | The commit forgets the plane's shape before its scaler step |

The lab-flavour code of `wddm.c` (the DDI translation and the MPO VSync report) compiles in both flavours and has no
host test yet.

## The lab plan

The lab trials are in the BD-223 hand-over to the lead (local). In short: a three-minute check with the switch at
0, 1 and 3 (the caps, the Check log lines, no regression of the desktop and of independent flip at the native
size, the shape counters, no HUBP underflow), and a Cyberpunk 2077 session of at most 1200 s after the UMD lanes
exist.
