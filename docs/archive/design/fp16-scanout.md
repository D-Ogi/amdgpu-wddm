<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# FP16 scan-out: the plan for a 64-bit primary

BD-407. This page is a design. FP16 scan-out is not implemented, and no part of it is measured on a lab
unit. Two parts have code. The display planner accepts a 64-bit source format
(`driver/shim/bc250_dml201.h`), and no caller sets it. The source mode list follows the format clause and
the plane format rule of the flip (`driver/kmd/display_modes.h`), so the driver offers no FP16 source mode
and no mode in a format that the flip of the start refuses.

Each statement of this page has one of four origins. *Source* is a statement that was read in the source
at the named revision. *Host* is a result of a host test on the development PC. *Record* is a statement of
a commit message, a defect record or a log of an earlier lab run. *Inferred* is a conclusion that no test
and no source line confirms yet.

- Driver source: `main` at `ca95cf88e`.
- AMD Display Core: Linux revision `7d0a66e4bb9081d75c82ec4957c50034cb0ea449`, paths under
  `drivers/gpu/drm/amd/display/`.
- Register names: `python tools/regcalc/regcalc.py --ip DMU --reg-header
  third_party/linux-amdgpu/dcn_2_0_1_offset.h lookup <name>`.

## The defect

The HLK job FSPresentMS fails in four cases on unit A. All four cases use a full-screen swap chain with the
format `R16G16B16A16_FLOAT`. From 0.7.201 the kernel driver offered `A16B16G16R16F` source modes, so that
DXGI has a mode list for the format. The flip admission then refuses the 64-bit primary, and DXGI fails
`SetFullscreenState` with `0x80004005`.

`DxgkDdiSetVidPnSourceAddress` gets only primaries that agree with the committed VidPN. A source mode that
the driver offers and a flip that the driver refuses for that mode are a contradiction in the driver.
BD-170 and BD-339 are defects of the same class.

The answer has two steps. The first step is built: the driver offers a source mode only in a format that
the flip admission takes, so it offers no FP16 source mode. The section "The answer until FP16 scan-out
exists" gives the reasons and the open risk for 3DMark. The second step is scan-out of the FP16 primary on
the connector route. It gives the FP16 source mode back, and the other sections of this page are its plan.

## The answer until FP16 scan-out exists

### Why a start runs the static route

*Source.* `ConnectorStart` (`driver/kmd/connector.c`) selects the owner of the display one time for each
start. The connector route needs a full WDDM start with a firmware display. It needs `EnableDisplayModes`
not 0, the register block and the display writes, and a valid EDID. It needs a known link: a DPCD answer,
or a TMDS sink behind an identified dual-mode adapter. It needs three dxgkrnl callbacks and a firmware
tuple whose surface size is the active size of the signal. `ConnectorLinkPrepare` must then accept one
target or more, and the hot-plug interrupt must arm.

An HDMI sink is not a reason for the static route. The connector route has the sink kind HDMI, with a
TMDS limit of 300 MHz and the limit of the adapter.

The static route has two forms.

- **By selection.** One condition of the list above is absent (`ConnectorNeedsInherited`). The start
  offers one mode and sets `InheritedFixed`. The flip then takes the firmware's plane format only
  (`DcnFlipSourceAddressShaped`, `driver/kmd/dcn.c`). The log has the line `connector: inherited-only child`.
- **After a refused connector start.** The plan or the arm failed, and the firmware stream is intact
  (`ConnectorRefusalKeepsDisplay`). `InheritedFixed` stays clear. The log has the line `connector: start
  refused` with the text `the static inherited path keeps the firmware stream`.

The line `connector: start armed generation` and `enabled 1` in the line `connector: child summary` are
the signs of the connector route. Three lines are not a sign of a route, because each TMDS start writes them before
`ConnectorStart`: `inherited: source`, `display modes: EDID HDMI` and `hdmilink: inherited DW`.

### What 3DMark needs

*Record.* The commit of 0.7.201 says that 3DMark Steel Nomad stopped with "Display mode list not found for
given format". At that time the source mode set held `A8R8G8B8` only. A capability record of 2026-10-02
(`evidence/windows/2026-10-02-E50-native-d3d12-system-runtime/caps-system-309.json`) has the DXGI lists of
that state: one mode for `B8G8R8A8_UNORM`, and no mode for `R8G8B8A8_UNORM`, `R8G8B8A8_UNORM_SRGB`,
`R10G10B10A2_UNORM` and `R16G16B16A16_FLOAT`.

Steel Nomad thus needs modes in the list of one of those four formats. No record names the format. Steel
Nomad does not need FP16 scan-out: the change of 0.7.201 did not change the scan-out, and the workload ran
after it. BD-339 (3DMark Speed Way, a D3D12 swap chain of `R10G10B10A2_UNORM`) and BD-170 (Direct3D 11
exclusive full screen) do not name an FP16 mode list.

*Inferred.* If the format of Steel Nomad is `R16G16B16A16_FLOAT`, the first step brings the stop back on
each start. The lab control of this step is thus a Steel Nomad start before each other test.

### What the HLK job does

*Record.* The HLK result of 2026-11-26 on unit A has 16 cases: four formats, two modes and two sample
counts. The formats are `R16G16B16A16_FLOAT`, `R10G10B10A2_UNORM`, `R8G8B8A8_UNORM` and
`R8G8B8A8_UNORM_SRGB`. The modes are 1280x720 at 60.00 Hz and 1920x1200 at 59.95 Hz. Twelve cases pass.
The four FP16 cases fail with the text "SetFullscreenState on multisampled swap chain failed with error
0x80004005". Three mode groups have the message "ModeListTransform returned 0 modes", and the total does
not count them. The log does not name those groups.

*Inferred.* The two modes of that result have two different target timings, so that run used the connector
route. The job makes its cases from the modes that the output lists for each format. With no FP16 mode in
the list, the job has no FP16 case, and the expected total on that monitor is 12. The log does not prove
this: it does not name the condition that gives a group of 0 modes. The other possible result is that DXGI
gives the closest mode of a different format and the four cases run through a copy.

### The choices

**(a) No FP16 source mode.** *Source.* The flip admission refuses the FP16 format on each start
(`Bc250ScanoutAdmit`, the format clause). The refusal does not depend on the route. So the removal is not
a rule of the static route: it is the rule "a mode only in a format that the admission takes". The HLK
job then has no FP16 case, or DXGI gives it a mode that the plane can read. 3DMark keeps its list if its
format is one of the three others. This choice changes the kernel driver only.

**(b) The FP16 source mode stays, and the present needs no FP16 scan-out.** *Source.* The DXGI DDI lets a
driver present by copy. `DXGI_DDI_PRIMARY_OPTIONAL` lets the driver prevent the flip "from optional primary
to regular primary". `DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT` tells the runtime to use no flip. But the
committed source mode names the format of the regular primary, and the flip of that primary comes to
`DxgkDdiSetVidPnSourceAddress`. The plane must read that surface, or the driver must refuse it. The driver
can only pass with a private 32-bit surface in the place of the FP16 primary. Each present then converts
linear values to sRGB, and each read of the front buffer converts back. That is a user-mode feature with
three readers of the shared rule and colour tests of its own. It is not contained, and it tells an
application that the output has an FP16 mode when it does not.

**(c) The connector route as the owner for an HDMI sink.** *Source.* This is the state of today for a sink
behind an identified adapter. It does not make an FP16 flip pass. The connector commit has no source
format input, and the result of 2026-11-26 failed the four cases on that route. A sink behind an adapter
that the driver cannot identify stays on the static route. The driver has the TMDS limit of an adapter only
when it identifies the adapter (`bc250_ddc_decode_adapter`, `driver/shim/bc250_dual_mode.c`).

The decision is (a) now, and the plan of this page for (c). Choice (b) stays possible if the Steel Nomad
control finds that 3DMark needs the FP16 list before the plan is built.

### What is built, and what is open

*Source.* `Bc250PlaneScanoutBytes` (`driver/kmd/plane_format.h`) is the format clause: a `SCANOUT_PRIMARY`
row of the shared table with a plane encoding of the same size. `Bc250ScanoutAdmit` calls it, and
`Bc250SourceModeFormats` and the two stride functions of `driver/kmd/display_modes.h` call it. The static
offer, the connector offer, `IsSupportedVidPn` and `CommitVidPn` use that list. *Host.* The gate
`scanout-admit` holds each offered format against the admission, and the gate `display-modes` holds the
list.

The clause is necessary for a source mode. It is not the full rule. The second part is the plan class.

### The one rule of the source formats

A source mode is offered and admitted only in a format that the owner of the pipe can plan. The display
plan depends on the pixel size of the plane and not on the format, so the rule has two plan classes: the
32-bit class and the 64-bit class (`BC250_SOURCE_PLAN_32`, `BC250_SOURCE_PLAN_64`,
`driver/kmd/display_modes.h`). The firmware's format needs no class, because each owner scans it out.

*Source.* The flip has a plane format rule: it programs a format other than the firmware's when the
start decoded the firmware's format, and a runtime mode with its surface is on screen or the inherited
pipe is not the fixed one. The rule is one function, `Bc250PlaneFormatsOpen`
(`driver/kmd/plane_format.h`). Three readers use it:

- The flip admission and the scan-out capabilities for user mode read it at the moment of the flip
  (`DcnPlaneFormatsOpen`, `driver/kmd/dcn.c`).
- The source mode list reads it for each steady state of the start: the inherited mode on screen, and a
  runtime mode with its surface on screen (`Bc250PlaneFormatsOffered`). A yes in each state gives the
  32-bit class. A runtime mode with no valid surface is not a steady state: the flip refuses each format
  there, the firmware's too.
- `DxgkDdiIsSupportedVidPn` and `DxgkDdiCommitVidPn` read the answer of the list. The static route reads
  the classes of the start (`DisplaySourcePlanned`, `driver/kmd/display.c`). The connector route reads the
  classes of the target timing (`ConnectorTargetPlanned`).

The answer for each route:

| Start | Fixed inherited pipe | List, with the firmware's format decoded |
|---|---|---|
| Connector route | Never | `A8R8G8B8`, `A8B8G8R8`, `A2B10G10R10` |
| Static route after a refused connector start | No | `A8R8G8B8`, `A8B8G8R8`, `A2B10G10R10` |
| Static route by selection | Yes | `A8R8G8B8` |
| Display-only table, or `OfferComposedSourceModes` 0 | Not read | `A8R8G8B8` |

A start that did not decode the firmware's format has `A8R8G8B8` only on each route. That start has
`EnableScanoutPlaneFormats` 0, a firmware plane that is not ARGB8888, or no proven row of the display IP
(the capability table of this page). A start that did not read its PCI identity has no row.

On the connector route a plan class is a property of one target timing. The planner can give a timing a
valid plan for a plane of 4 bytes a pixel and no valid plan for a plane of 8 bytes. *Source.* The discovery
of the link plans each timing of the sink (`ConnectorLinkPrepare`, `driver/kmd/connector_link.c`). It keeps
a timing that has the 32-bit plan, and it writes the classes of the timing to the sink (`TargetPlans`,
`driver/shim/bc250_sink.h`). On a start that plans the 64-bit class, it plans each kept timing a second
time with the clocks of the first plan. The offers, the pivot, the check and the commit of the connector
route read the classes of the timing. A source size gets the formats of each of its timings, and a pinned
source mode keeps the timings that have its plan.

No start plans the 64-bit class today, because the row of DCN 2.0.1 does not have it (the capability table
of this page). The static route does not get the class: the retained pipe keeps the 32-bit plan of the
firmware.

*Host.* The gate `display-modes` holds the rule for each value of its four facts. The gate `dcn-flip` holds
it against the flip code of `dcn.c`: a format of the list is a format that the flip programs in each state
with a surface. The gates `display-timing` and `connector-modes` hold the list, the check and the commit of
`display.c` on each route. The gate `connector-link` holds the classes of each timing, with a planner
model that refuses the 64-bit plan of one pixel clock. The gate `connector-modes` holds the readers of the
classes, with a model of the mode sets of dxgkrnl. The host cases use the 32-bit class for a timing with
no plan, because no format of 8 bytes a pixel is a source mode yet. The gate `connector-modes` has five
mutation controls, and each must fail it:

- a check that reads the `OfferComposedSourceModes` switch alone
- a reader that takes the classes of the start for each timing
- an offer that gives a source size the classes of its first timing only
- an offer that does not apply the pinned target mode
- a signal check that does not compare the pixel clock

Before this rule the list held `A8B8G8R8` and `A2B10G10R10` on each start of the full table, and the flip
refused the two formats on three kinds of start: the static route by selection, a start that did not
decode the firmware's format, and a start with `EnableScanoutPlaneFormats` 0. That was the defect class of
BD-407 in two other formats.

The rule has one cost. On those three kinds of start the list is now the list of 0.7.200.1, where Steel
Nomad stopped. *Inferred.* Steel Nomad stops on such a start. Before the rule it got the list there, and a
full-screen swap chain of `R8G8B8A8_UNORM` then met the refused flip. Neither behaviour has a measurement
on such a start. Unit A can make two of the states: `EnableScanoutPlaneFormats` 0 gives a start that does
not decode the format, and `EnableDisplayModes` 0 gives the static route by selection. They are
measurements 0c and 0d of this page.

The fix of the cause is a later step. *Source.* The static route by selection sets the fixed pipe for
each of its conditions (`ConnectorNeedsInherited`, `driver/kmd/connector.c`). These conditions leave a
firmware pipe with no scaler and with a flip path: `EnableDisplayModes` 0, an EDID that is not valid, and
an adapter with no identification and no DPCD. The static route after a refused connector start has the
same kind of pipe, and the flip programs the 4-byte formats on it. *Inferred.* A flip that programs the
formats on the pipe of those conditions opens the rule for those starts. That change of the flip needs a
lab run. A scaled firmware mode keeps the list of one format. A start with no register access or no DCN
write has no flip.

## What the driver has today

*Source.*

- **The format values.** `dpp201_cnv_setup` (`dc/dpp/dcn201/dcn201_dpp.c`) has the pixel format 25 for
  `ABGR16161616F`. The HUBP surface format is 24. The driver does not have these values in
  `driver/kmd/plane_format.h`.
- **The planner.** AMD's DML 2.0.1 runs in the kernel driver (`driver/shim/bc250_dml201.c`). The connector
  commit uses it for each timing change (`ConnectorLinkCommit`, `driver/kmd/connector_link.c`). The scaled
  plane uses it for each plane shape (`DcnPlaneCheck`, `driver/kmd/dcn.c`). Both callers ask for a 32-bit
  plane.
- **The admission.** `Bc250ScanoutAdmit` refuses a format whose row of the shared format table has no
  `SCANOUT_PRIMARY` flag. The RGBA16F row does not have the flag.
- **The output gamma.** The driver does not write `MPCC_OGAM0_MPCC_OGAM_MODE` or the gamma RAM.

## The display plan of a 64-bit plane

`dcn20_populate_dml_pipes_from_context` (`dc/dml/dcn20/dcn20_fpu.c:1699-1704`) gives the four
16-bit-per-channel surface formats the source format `dm_444_64`. Each other format of the RGB group gets
`dm_444_32` (lines 1715-1717). No other source parameter of that function depends on the format. *Source.*

`Bc250Dml201Plan` has the input `SourceFormat` for this. The value 0 is `BC250_DML201_SOURCE_RGB32`, which
is the plan that the function always made. `BC250_DML201_SOURCE_RGB64` is `dm_444_64`.
`driver/shim/test/dml201_fp16_test.c` holds the two plans for four timings, gate `dml201`.

### The numbers

*Host.* The table gives each value for the 32-bit plan, then for the 64-bit plan. The timings are 1920x1080 at 60 Hz
(CEA), 1920x1200 at 60 Hz and 2560x1440 at 60 Hz (CVT with reduced blanking), and 1920x1080 at 75 Hz with
the totals and the clock of the second lab monitor.

| Value | 1080p60 | 1200p60 | 1080p75 | 1440p60 |
|---|---|---|---|---|
| `VSTARTUP` (lines) | 20, 20 | 22, 22 | 24, 24 | 26, 25 |
| `VUPDATE` offset (pixels) | 550, 550 | 520, 520 | 520, 520 | 680, 680 |
| `VREADY` offset (pixels) | 340, 195 | 340, 195 | 340, 195 | 340, 195 |
| `VUPDATE` width (pixels) | 255, 153 | 255, 153 | 255, 153 | 255, 153 |
| Request delivery (reference clock cycles) | 20500, 10418 | 19767, 10045 | 17445, 8865 | 12708, 6432 |
| Deep-sleep DCFCLK (kHz) | 10210, 20419 | 10588, 21175 | 11997, 23994 | 16604, 33207 |
| DRAM clock change watermark (ns) | 280360, 255360 | 280360, 255360 | 280360, 255360 | 255360, 255360 |
| Lines of prefetch | 8, 9 | 10, 10 | 8, 8 | 11, 8 |

The table has the DCHUB reference of the test fixture, 48000 kHz. Unit A has 50000 kHz under amdgpu. The
request delivery is a count of reference cycles, so it is higher on unit A. The four sync values of the
table do not depend on the reference.

These values are the same for the two formats at each timing: the plan is valid, the voltage level is 0,
DISPCLK, DPPCLK and DCFCLK, the support of a memory clock change, the request sizes, the line delivery time
and the urgent watermark.

The differences have one cause. A 256-byte request holds 64 pixels of 4 bytes or 32 pixels of 8 bytes. A
line of the 64-bit surface thus has two times the requests, and each request has half the time. The pipe
reads two times the bytes, so the deep-sleep DCFCLK of the plan is two times as high. `VREADY` and the
`VUPDATE` width are counts of periods of that clock (`CalculatePrefetchSchedule`,
`driver/shim/dml201/dcn20/display_mode_vba_20.c`).

The DCN 2.0.1 clock manager does not program the deep-sleep DCFCLK. It keeps the value only
(`dc/clk_mgr/dcn201/dcn201_clk_mgr.c:123-128`). This driver does not use the value either. *Source.*

### The pitch

A row of a scan-out surface is a whole number of 256-byte blocks (`bc250_scanout_primary_pitch`,
`driver/contract/bc250_scanout_primary.h`). The planner thus accepts an RGB64 pitch that is a multiple of
32 pixels. The RGB32 pitch stays a multiple of 64 pixels. The widths 800, 1366, 1440 and 1680 have an RGB64
pitch that is not a multiple of 64 pixels. *Host.*

*Source.* `Bc250SourceModeStride` (`driver/kmd/display_modes.h`) multiplies the 4-byte pitch of the
firmware. A 64-bit source mode at 1366 pixels would have a stride of 11264 bytes there, and the scan-out
primary of that mode has 11008 bytes. The static route keeps that function, because it has no 64-bit
class. The connector route takes the stride from the pitch rule of the primary, with the pixel size of the
format (`Bc250SourceModePrimaryStride`). The link plan takes the pitch of its 64-bit class from the same
rule (`PlanDisplay`, `driver/kmd/connector_link.c`). The host test of the pipe policy uses that rule too.
*Host.* The gate `display-modes` compares the two stride functions for each 4-byte row at each width to
16400 pixels, and they agree.

The pitch of a link mode (`LINK_MODE.Pitch`) is not the pitch of the plan. It is the pitch of the bridge
surface of the driver, which has 4 bytes a pixel in the firmware's format for each plan class. The commit
and the recovery put that surface on the plane. *Source.*

### The comparison with Linux on unit A

The visit of 2026-11-01 read the plane registers under amdgpu for an `XRGB8888` and an `XBGR16161616F`
framebuffer at 1920x1200 (fact M955, `evidence/linux/2026-11-01-L1031-visit/`). These registers are
different between the two dumps:

| Register | 8-bit | FP16 |
|---|---|---|
| `HUBP0_DCSURF_SURFACE_CONFIG` | `0x00000008` | `0x00000018` |
| `CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT` | `0x00000008` | `0x00000019` |
| `HUBPRET0_HUBPRET_CONTROL` | `0x00E40000` | `0x00B40000` |
| `HUBPREQ0_DCN_SURF0_TTU_CNTL0` | `0x08009BD8` | `0x0800506F` |
| `HUBPREQ0_DCN_SURF0_TTU_CNTL1` | `0x00004DB0` | `0x00002818` |
| `HUBPREQ0_DCN_GLOBAL_TTU_CNTL` | `0xE0003284` | `0xE0003279` |
| `HUBPREQ0_PER_LINE_DELIVERY_PRE` | `0x0000014B` | `0x00000141` |
| `HUBPREQ0_VBLANK_PARAMETERS_1` | `0x000001FA` | `0x000000FD` |
| `OTG0_OTG_VREADY_PARAM` | `0x0000018B` | `0x0000016E` |
| `OTG0_OTG_VUPDATE_PARAM` | `0x012F0208` | `0x011B0208` |

`OTG0_OTG_VSTARTUP_PARAM` is `0x00000017` in the two dumps. `CNVC_CFG0_FORMAT_CONTROL` is `0x02000101` in
the two dumps, and `MPCC_OGAM0_MPCC_OGAM_MODE` is 0. The address registers, the status registers and
`OTG0_PIXEL_RATE_CNTL` are also different, and this page does not use them.

The direction agrees with the one-pipe plan of the host: the request delivery time is half, `VREADY` and
the `VUPDATE` width go down, and `VSTARTUP` and the `VUPDATE` offset stay. The values are not those of the
one-pipe plan, because amdgpu had the plane on two pipes with a viewport of 960 pixels each. The two-pipe
plan of the host is equal to them in each compared value (the section of the pipe policy). The dump does
not have pipe 3, the watermark registers or the clock registers. A dump with one pipe is row L60 of
`docs/linux-session-wishlist.md`.

The clock line of the DTN logs of that visit agrees with the host plan where the split permits a
comparison:

| Clock (kHz) | amdgpu, 8-bit | amdgpu, FP16 | Host plan, one pipe |
|---|---|---|---|
| DCFCLK | 1000000 | 1000000 | 1000000 |
| DISPCLK | 156006 | 156006 | 156007 |
| DPPCLK | 77231 | 77231 | 154462, which is two times 77231 |
| Deep-sleep DCFCLK | 9625 | 10587 | 10588 for 32 bits, 21175 for 64 bits |

A pipe of 960 pixels with 8 bytes a pixel reads the bytes of a pipe of 1920 pixels with 4 bytes a pixel.
The deep-sleep value 10587 of amdgpu for the FP16 half is thus the value 10588 of the host plan for the
full 32-bit pipe. The value 9625 is the pixel clock divided by 16, which is the lower limit of that clock in
DML. *Inferred from the two sets of values.*

## Which component owns the pipe at a full-screen mode change

*Source.* The start of the driver selects the owner (`ConnectorIsEnabled`, `driver/kmd/connector.c`).

- **The connector route.** With a full WDDM start, a firmware display, a valid EDID and a known link, each
  `DxgkDdiCommitVidPn` goes to `ConnectorLinkCommit`. Its `Apply` function runs the planner and programs
  the full pipe, but only for a timing change. `ConnectorLinkCommit` has no source format input. A commit
  that changes only the source format returns success with no hardware work.
- **The static route.** `ModesetCommit` (`driver/kmd/modeset.c`) writes the scaler only. The firmware's
  request settings stay. This route does not run the planner.

Thus neither owner programs a register for an FP16 source mode today. The first hardware work for the new
format is the flip.

The flip has two entries. `DxgkDdiSetVidPnSourceAddress` has no colour space and no check call before it.
`DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3` is in the two flavours of the driver. The OS can call
it for plane 0 with or without a check call, and its plane attributes have a colour space. A full-size
plane gets no planner step in the two entries.

*Record.* The lab read of 2026-12-07 (release bytes of 0.7.216.113, not yet a fact) names the owner on
unit A. The summary has `connector: child summary display-start inherited enabled 1`, so the connector
route owns the pipe. The sink is an HDMI capture adapter behind a dual-mode adapter of type 2. In HLK
result 2762 the job asked for `R16G16B16A16_FLOAT` at 1280x720 at 60 Hz and at 3840x2160 at 30 Hz. Four
cases failed, and the count of format refusals of the flip admission went from 0 to 4. Flips of the
`A8B8G8R8` and `A2B10G10R10` formats passed in the same job.

The connector lines of a start are not in the kept head of the guard log, because the head has 256 lines
and the start writes more. The summary line is the witness that stays. *Source.*

### The consequence for the plan of the fix

The flip path can carry part of a 64-bit plan. `Bc250OptcGlobalSyncLocked` moves `VREADY` and the `VUPDATE`
width on a running OTG. It refuses a change of `VSTARTUP` or of the `VUPDATE` offset, because a new
`VSTARTUP` also needs the `VTG0_FP2` field of `VTG0_CONTROL`, and the flip does not program the VTG
(`driver/shim/bc250_optc.h`). *Source.*

At the three timings of the lab monitors, the 64-bit plan keeps `VSTARTUP` and the `VUPDATE` offset. At
2560x1440 at 60 Hz, `VSTARTUP` goes from 26 to 25. The table of the pipe policy section has 21 timings,
and `VSTARTUP` moves at 3 of them. *Host.*

A fix that changes the plan only at the flip is thus sufficient for some timings and not for others. The
owner of the 64-bit plan must be the connector commit: `Apply` gets the source format as an input and
programs the plan of that format, `VSTARTUP` included. The flip then writes only the format registers, as
it does for the 10-bit format today. *Inferred.*

amdgpu changes the plan and the format in one locked update of the pipe. For DCN 2.0.1 the pipe function
of that update is `dcn10_program_pipe` (`dc/hwss/dcn201/dcn201_init.c:101`, called from
`dcn20_program_front_end_for_ctx`). It programs the global sync and the VTG of the top pipe in each call
(`dc/hwss/dcn10/dcn10_hwseq.c:3208-3220`). *Source.* The driver gets the same result if the plane is blank
from the commit to the first flip of the new primary. The order of the commit, the first flip and the
visibility call for a format-only change is a measurement of the Windows run. *Inferred.*

## One pipe or two for one plane

On unit A, amdgpu had each plane of the 2026-11-01 visit on two pipes. This driver plans one pipe for each
plane. This section gives the cause of the two pipes of amdgpu and the pipe policy of this driver.

### Why amdgpu had two pipes

*Source.* Five steps of amdgpu decide the pipe count of a plane.

1. **The pool.** `dcn201_resource_construct` gives DML the pipe count 4 as `max_num_dpp` and the count 2
   as `max_num_otg` (`dc/resource/dcn201/dcn201_resource.c:1194-1195`).
2. **The need.** The mode-support pass makes two variants for each voltage level
   (`dml20_ModeSupportAndSystemConfigurationFull`, `display_mode_vba_20.c:3909-3919`). Variant 0 gives a
   plane two DPPs for three causes only. The DPPCLK of one DPP is above the limit of the level, the swath
   is wider than the maximum swath, or ODM is on.
3. **The spare pipes.** Variant 1 gives a free DPP to the unsplit plane of the highest bandwidth, while a
   DPP is free (lines 3932-3951). No limit is an input of that step.
4. **The selection.** The pass selects variant 1 when the two variants are supported and the input
   `WhenToDoMPCCombine` is `dm_mpc_always_when_possible` (lines 5073-5095). No file of `dc/` writes that
   input. Its zero value is `dm_mpc_always_when_possible` (`display_mode_enums.h:149-154`).
5. **The veto.** `dcn20_validate_apply_pipe_split_flags` (`dc/resource/dcn20/dcn20_resource.c:1815-2000`)
   can refuse the split. The policy of DCN 2.0.1 is `MPC_SPLIT_DYNAMIC`, and
   `force_single_disp_pipe_split` is false (`dcn201_resource.c:600-611`). With one stream and one plane,
   this policy does not refuse the split and does not force it. The function splits the pipe because DML
   has two DPPs for the plane.

The module parameter `amdgpu.dcdebugmask=0x1` sets the policy `MPC_SPLIT_AVOID`
(`amdgpu_dm/amdgpu_dm.c:2085`). The function then uses the lowest level at which variant 0 has one DPP.

*Host.* `driver/shim/test/dml201_pipe_policy_test.c` (gate `dml201`) runs steps 1 to 4 with the pipe input
of this driver at 1920x1200 at 60 Hz. The two variants are supported at level 0. The swath is 1920 pixels,
and the maximum swath is 8192 pixels. The DPPCLK of one DPP is 154462 kHz, and the limit of level 0 is
300000 kHz. DML selects variant 1. The result is the same for the 32-bit and the 64-bit plane.

The two pipes of that visit were thus the default of DML. No limit asked for them, and the FP16 format did
not ask for them.

### The control

*Host, against the values of fact M955.* The same test makes the two-pipe plan with the steps of amdgpu:
`dcn20_split_stream_for_mpc`, `dcn20_calculate_wm` and `dcn20_calculate_dlg_params`. For the two
framebuffer formats of the visit, these values are equal to the values of unit A:

- the four watermark sets, in cycles of the DCHUB reference clock
- DISPCLK, DPPCLK, DCFCLK, the deep-sleep DCFCLK, FCLK and SOCCLK
- `VSTARTUP`, `VREADY`, the `VUPDATE` offset and the `VUPDATE` width
- the request fields that `hubp201_program_requestor` writes
- each field of the DLG row and of the TTU row of the DTN log

The one-pipe plan of the driver for the same input has other values. `VSTARTUP` is 22 and not 23, `VREADY`
and the `VUPDATE` width are different, and DPPCLK is 154462 kHz and not 77231 kHz. The test checks that
difference, so the control can fail. Three changed inputs make the test fail: a reference of 48000 kHz,
two pipes that are not one split group, and a pool of one DPP.

The DCHUB reference of unit A under amdgpu is 50000 kHz. The DLG row gives it: `refcyc_per_htotal` is
`0x2A353`, which is 256 x 2080 x 50000 / 154000. The other host tests use 48000 kHz, which is a value of
their fixture. The validity, the voltage level and the global sync of the plans are the same at the two
values.

The result of the control: the planner input of this driver for the 64-bit source format gives the plan
of amdgpu. It is not a control of the one-pipe plan on hardware. Row L60 of
`docs/linux-session-wishlist.md` is that measurement.

### The plans of the modes

*Host.* The same test has the one-pipe plan and the split plan for 21 timings and the two pixel sizes. The
reference is 50000 kHz, and the cursor is 256 pixels wide. Most timings are CEA-861 timings and the
timings of the host test of the admission (`driver/kmd/test/mode_admit_test.c`). Two timings are from
`drm_dmt_modes` of `drm_edid.c`. 640x480 at 60 Hz is the lowest timing over the clock floor of `Plan`,
which is 25000 kHz. 1366x768 at 60 Hz has a pitch that is wider than the width: 1408 pixels at 4 bytes and
1376 pixels at 8 bytes. The last timing is the corner of the admission of `Plan`: the extent 4096x2160 at
the DP pixel clock limit.

Each plan of the table is valid for the two pixel sizes. A `VSTARTUP` cell with two numbers gives the
32-bit plan, then the 64-bit plan. The split plan has one `VSTARTUP` for the two pixel sizes.

| Timing | Pixel clock (kHz) | One pipe valid | Split valid | Level | `VSTARTUP`, one pipe | `VSTARTUP`, split | Chosen | Why |
|---|---|---|---|---|---|---|---|---|
| 640x480 at 60 Hz, TMDS | 25175 | Yes | Yes | 0 | 13, 13 | 13 | One pipe | P |
| 1280x720 at 60 Hz, TMDS | 74250 | Yes | Yes | 0 | 15, 14 | 15 | One pipe | P, V |
| 1366x768 at 60 Hz, TMDS | 85500 | Yes | Yes | 0 | 15, 15 | 16 | One pipe | P |
| 1920x1080 at 60 Hz, TMDS | 148500 | Yes | Yes | 0 | 20, 20 | 21 | One pipe | P |
| 1920x1200 at 60 Hz, DP | 154000 | Yes | Yes | 0 | 22, 22 | 23 | One pipe | P |
| 1920x1080 at 75 Hz, TMDS | 174500 | Yes | Yes | 0 | 24, 24 | 25 | One pipe | P |
| 1920x1080 at 100 Hz, TMDS | 228800 | Yes | Yes | 0 | 13, 13 | 13 | One pipe | P, M |
| 2560x1440 at 60 Hz, DP | 241500 | Yes | Yes | 0 | 26, 25 | 26 | One pipe | P, V |
| 3840x2160 at 30 Hz, TMDS | 297000 | Yes | Yes | 1 | 20, 20 | 21 | One pipe | P |
| 4096x2160 at 30 Hz, TMDS | 297000 | Yes | Yes | 1 | 20, 20 | 21 | One pipe | P |
| 2560x1440 at 75 Hz, DP | 304250 | Yes | Yes | 1 | 31, 31 | 32 | One pipe | P |
| 2560x1440 at 120 Hz, DP | 497750 | Yes | Yes | 1 | 50, 49 | 50 | One pipe | P, V |
| 3840x2160 at 60 Hz, reduced blanking, DP | 533250 | Yes | Yes | 1 | 37, 37 | 37 | One pipe | P |
| 2560x1440 at 144 Hz, DP | 586600 | Yes | Yes | 1 | 59, 59 | 60 | One pipe | P |
| 3840x2160 at 60 Hz, DP | 594000 | Yes | Yes | 1 | 37, 37 | 38 | One pipe | P |
| 4096x2160 at 60 Hz, DP | 594000 | Yes | Yes | 1 | 37, 37 | 38 | One pipe | P |
| 2560x1440 at 165 Hz, DP | 645100 | Yes | Yes | 1 | 13, 13 | 13 | One pipe | P, M |
| 2560x1440 at 180 Hz, DP | 708048 | Yes | Yes | 1 | 13, 13 | 13 | One pipe | P, M |
| 1920x1080 at 360 Hz, DP | 799920 | Yes | Yes | 1 | 13, 13 | 13 | One pipe | P, M |
| 2560x1440 at 240 Hz, DP | 966240 | Yes | Yes | 1 | 13, 13 | 13 | One pipe | P, M |
| 4096x2160 at the DP limit | 1080000 | Yes | Yes | 1 | 13, 13 | 13 | One pipe | P, M |

The letters of the last column:

- **P**: one pipe is valid, and the second pipe stays free for an overlay plane. This is the cause of the
  selection in each row.
- **V**: with one pipe, `VSTARTUP` is one line less for the 64-bit plan. The split plan does not have this
  difference.
- **M**: the one-pipe plan has no support of a memory clock change, for the two pixel sizes. The split
  plan has the support.

Each row is a full-size plane with no scaling. That is each plan of the connector route: its path admits
identity scaling only (`ConnectorPathValid`, `driver/kmd/display.c`), and `Plan` plans the scaler at
identity. An FP16 source mode is thus offered at the size of its target mode only.

The plan of the row with the wider pitch has the width as its swath, not the pitch. The planner gets the
pitch in pixels, and the viewport is the source of the swath.

The table is a result of the AMD code on the host. It does not close the hardware question. No lab run
has a 64-bit plane on one pipe, under Windows or under Linux. Rows L60 and L63 of
`docs/linux-session-wishlist.md` are the measurements, and the first Windows run of the fix is one more.

### The four criteria

**1. Valid at each offered mode.** The source format list asks the planner for each target mode (part 1
of the work that the fix needs). A mode with no valid 64-bit plan thus gets no FP16 source mode. In the
table, the 64-bit one-pipe plan is valid at each timing at which the 32-bit plan is valid. *Host.*

The swath does not limit a 64-bit plane on this IP. The scan-out surface is linear, and the maximum swath
of a linear surface is 8192 pixels for the two pixel sizes. The DET buffer holds 20992 pixels of 4 bytes
or 10496 pixels of 8 bytes, and the line buffer holds 16448 pixels. The widest mode of the admission has
4096 pixels. *Host*, and `display_mode_vba_20.c:3811-3869`.

**2. The second pipe.** The pool has four pipes. The pipe layer of the driver programs HUBP0 and HUBP1
only (`driver/shim/bc250_dcn201_pipe.h`), and the overlay plane of the MPO path uses pipe 1
(`driver/kmd/dcn_overlay.h`). A split
primary uses the two pipes. The overlay then has two options, and each is a cost:

- The driver programs pipes 2 and 3 also. That is new work in the pipe layer and in the overlay planner.
- The primary goes back to one pipe when an overlay starts. That is a change of the primary plan at each
  start and each end of an overlay. It moves `VSTARTUP` at 10 of the 21 timings.

*Source.*

**3. Clocks and voltage level.** The level is the same for one pipe and for the split at each timing.
*Host.* The cause is in the source. For a plane with no scaling, DISPCLK is the pixel clock with the
down-spread and the ramp margin, and the DPPCLK of one DPP is the pixel clock with the down-spread only
(`display_mode_vba_20.c:3682-3692`, `3883-3884` and `3913-3914`). The limits of the two clocks are equal
in each state of `dcn201_soc`. DISPCLK thus sets the level, and a split does not change DISPCLK.

The level is 0 up to 241500 kHz and 1 from 297000 kHz, where DISPCLK is above 300000 kHz. The clock
manager of DCN 2.0.1 programs DISPCLK and DPPCLK with the dividers of the DENTIST. It sends no voltage
request and no SMU message (`dc/clk_mgr/dcn201/dcn201_clk_mgr.c`). The level is thus an index of the
bounding box on this part, not a rail voltage. *Source.*

A split makes DPPCLK half on two DPPs: 77231 kHz and not 154462 kHz at 1920x1200 at 60 Hz, 297890 kHz
and not 595782 kHz at 3840x2160 at 60 Hz. The power of two DPPs at half the clock against one DPP is not
measured. Row L63 is that measurement.

The support of a memory clock change is the second difference (the letter M). It has no relation to the
pixel size. The 32-bit plan of today has the same value at those timings. The flag changes the wait time
of the DLG calculation (`display_rq_dlg_calc_20.c:1078-1086`). The clock manager of DCN 2.0.1 keeps the
flag and sends no request (`dcn201_clk_mgr.c:134-137`). *Source.* No reading on record has a change of
the memory clock on unit A (fact M833). The missing support thus has no known cost on this board.
*Inferred.*

**4. The change between the 32-bit and the 64-bit plan.** DML finds `VSTARTUP` with a search up from 13
lines. It takes the first value that has a valid prefetch schedule (`display_mode_vba_20.c:2021`,
`2157-2159` and `2330-2334`). The value thus depends on the planes of the plan. The input
`use_maximum_vstartup` does not change it, because no code writes `VTotal_Max` (line 2702). *Source.*

| Policy | Timings of the 21 at which the change moves `VSTARTUP` |
|---|---|
| One pipe for the two pixel sizes | 3: 1280x720 at 60 Hz, 2560x1440 at 60 Hz and at 120 Hz |
| A split for the 64-bit plane only | 10 |
| A split for the two pixel sizes | 0 |

*Host.* The first implementation of the format change is the full `Apply`. It programs the VTG with the
timing generator stopped, so each policy has the same blank period there. The locked update of a later
step can use `Bc250OptcGlobalSyncLocked` as it is at 18 timings with one pipe. At the other 3 timings it
needs the VTG write on the running timing generator, or the full `Apply`. The result field `Picture` tells
the caller which of the two the commit used: the value for a stopped timing generator, or the value for a
timing that ran on.

A third way is one `VSTARTUP` for the two pixel sizes of a timing. DML has no input for that value, so
this way is a change of imported AMD code. This design does not use it.

### The decision

The primary plane has one pipe at each mode, for the two pixel sizes. The causes, in the order of the
criteria:

1. One pipe is valid at each timing of the table, and the source format list keeps that true for each
   offered mode.
2. One pipe keeps the second pipe for the overlay plane. A split takes it, or it makes each overlay start
   a change of the primary plan.
3. A split does not lower the voltage level. It makes DPPCLK half, and the power effect of that is not
   measured.
4. A split for the 64-bit plane only is the worst policy for the format change. A split for the two
   pixel sizes is the best one, but it has the cost of criterion 2 at each moment.

The split has three advantages, and this design does not use them: half the DPPCLK, the support of a
memory clock change at the timings with a short blank, and one `VSTARTUP` for the two pixel sizes. A lab
result can change the decision. An underflow of one pipe with an 8-byte pixel is such a result. The pipe
count is thus an output of the planner and not a constant (`PrimaryPipes`).

### What a two-pipe plan costs

*Source.* The planner part is small. `planPipes` (`driver/shim/bc250_dml201.c`) gives DML one pipe for
each plane, sets `max_num_dpp` to the plane count and refuses a plan with two DPPs for a plane. In the
host test, the AMD code gives the two-pipe plan when it gets two pipes of one split group. The work
is a second pipe entry with half the viewport, and a pipe budget that is an input.

The pipe part is the cost. In amdgpu a split pipe is a full second pipe:

- its own HUBP, DPP and MPCC (`dcn20_split_stream_for_mpc`, `dcn20_resource.c:1533`), with half the
  viewport
- a DPPCLK DTO for each DPP (`dcn10_update_dchubp_dpp`, `dc/hwss/dcn10/dcn10_hwseq.c:3035`)
- the two MPCCs in one blend tree (`dcn201_update_mpcc`)
- one lock of the timing generator for the pipes of a flip (`dcn201_pipe_control_lock`), and the surface
  address in each HUBP (`dcn201_update_plane_addr`)
- the cursor on each pipe that it touches (`dcn10_set_cursor_position`)

The driver has none of these for a second pipe of one plane. The flip is the path with the most calls, and
it would write two HUBPs in each call. This design does not build the two-pipe plan. The comparison of
this section did not need it, because the host test makes the plan with the AMD code.

### The capability table of the display IP

The driver has a table of the display IP: `BC250_DCN_CAPS` in `driver/kmd/dcn_caps.h`. The key is the DC
version that Linux derives from the PCI device ID, and a device with no row gets no overlay. The row of
DCN 2.0.1 has the pipe count 4, the count of timing generators 2 and the scaling limits of the 32-bit and
the NV12 plane. The overlay path reads it (`driver/kmd/dcn_overlay.c`). *Source.*

The row also has the state of a primary plane in a format other than the firmware's, one state for each
plan class: `Primary32` and `Primary64`. A state has the three values that the `Nv12` field has: none,
admitted for the lab witness only, and proven by a passed hardware witness. *Source.* The row of
DCN 2.0.1 has the 32-bit class as proven and the 64-bit class as none.

The first fact of the plane format rule reads the 32-bit state. The start decodes the firmware's format
only when the row of the device proves the 32-bit class (`DcnCaptureFirmwareFormat`, `driver/kmd/dcn.c`).
A device with no row keeps the firmware's format, and so does a start that did not read its PCI identity.
The flip, the scan-out capabilities for user mode and the source mode list follow, because they read the
one rule. The log line of such a start is `dcnflip: plane format: no display IP row ...`. *Host.* The gate
`dcn-flip` holds this for four identities with no row, and its control `dcn-flip-ip-row` fails when the
start ignores the row.

The witness of the 32-bit class on unit A is an `R8G8B8A8_UNORM` swap chain that the pipe scans out by
independent flip: fact M844 on the inherited mode, and fact M909 also on a runtime mode. The state is for
the plan class. The two facts are not a witness of each format of the class.

The 64-bit state has its reader. The start records whether the row admits the 64-bit class
(`DcnPrimary64`, set in `DcnCaptureFirmwareFormat`), and the discovery of the link plans the class only on
such a start. The question is one function, `Bc250DcnCapsPrimaryPlanned`, and the lab witness is one of
its inputs. No caller gives the witness yet. The second state thus admits nothing until the 64-bit plan
has its lab switch. *Host.* The gate `overlay-group` holds the function for each state. The gate
`dcn-flip` holds that the start fact is clear for unit A and for four identities with no row. No host case
holds a set fact through the start, because the real row gives none. That case, with a control that must
fail, comes with the state of the lab witness.

The primary path gets its other limits from the same row. The design adds these values to the row, and it
adds no second table:

| Value | DCN 2.0.1 | Source |
|---|---|---|
| The pipes that the pipe layer of the driver programs | 2 | `driver/shim/bc250_dcn201_pipe.h` |
| The most pipes of one plane that the pipe layer programs | 1 | This section |
| The IP can split one plane in the MPC | Yes | `dcn20_split_stream_for_mpc` |
| The IP can combine two pipes in the ODM | No | `dcn201_ip` has no `odm_capable` |
| The scaling limits of an FP16 plane, with the 64-bit state | No upscale, downscale to 1/4 | `plane_cap` of `dcn201_resource.c`, and `amdgpu_dm/amdgpu_dm_plane.c:1077` |
| The largest mode of the admission | 4096x2160 | The literal of `Plan` today |
| The planner of the IP | `Bc250Dml201Plan` | `driver/shim/bc250_dml201.c` |

The release flavour offers a proven plan class only. The 64-bit class goes to the second state, the lab
witness, with the 64-bit plan, and it stays there until the lab run of the fix passes.

The maximum swath at each pixel size is not a number of the row. The planner of the IP computes it from
the imported IP parameters of AMD (`dcn201_ip`), and a second copy in the row can disagree with them. The
planner gives the value as an output, so the admission and the diagnostics can read it. The host test
holds the values of DCN 2.0.1: 8192 pixels for a linear surface at 4 and at 8 bytes.

The planner contract has no DCN 2.0.1 name. The inputs are the timing, the planes with their format rows,
and the pipe budget of the row. The outputs are the validity, the pipe count of each plane, the clocks
and the global sync. The planner uses a split only when one pipe is not valid, which is the rule of
`MPC_SPLIT_AVOID`. The path commit refuses a plan that needs more pipes for a plane than the pipe layer
programs. The source format list uses the same answer, so that mode is not offered.

No other IP is implemented. With this design, a device with no row gets no connector route, as it gets
no overlay today. The static route does not use the planner, so it stays.

## The commit interface of the display path

*Revision 4. Steps 1 to 3 of the implementation order are built.* This section is the contract between the commit
logic of the display path and the DDI entries that call it. The design of `DxgkDdiSetTimingsFromVidPn` is
written against this section.

Revision 3 changed one part of revision 2. An adapter gives the functional VidPN to the path commit, and
the path commit reads the modes itself. Revision 2 had a decode function that the adapter called first, and
a request type with the decoded modes.

Revision 4 answers the needs of the set-timings design. It changes the result and three rules. The code of
steps 1 to 3 does not change, because step 1 has only `Status` and `Owner` of the result.

- The outcome is the whole answer of a call. A refusal has its own outcome, `BC250_PATH_REFUSED`. A failure
  after a complete change has `BC250_PATH_INCOMPLETE`.
- `Picture` replaces `Blanked`. It says what the wire has after the call.
- `SinkChanged` says that the connector got a new generation in the call.
- Rule 4 says what the plane has after a change. Rule 5 gives each outcome one meaning.
- Rule 6 is one rule for `BC250_PATH_PRESERVE_INHERITED` on each route, and it names the compare.
- The section "The kinds of the set-timings design" gives each request kind of that design its input.

### Why an interface

*Source.* Before step 1 the commit logic was in four functions of `driver/kmd/display.c`, and two of them
read an argument of `DxgkDdiCommitVidPn`:

- `Bc250CommitVidPn` held the start-health record and told the audio endpoint about a power change.
- `CommitVidPnCore` read the flags of `DXGKARG_COMMITVIDPN` and selected the route.
- `ConnectorVidPn` reads the VidPN, finds the timing and calls `ConnectorLinkCommit`.
- `DisplayInheritedVidPn` and the route work of the static route read the VidPN and call `ModesetCommit`.

`Bc250UpdateActiveVidPnPresentPath` selects the route one more time. The two commit functions do not get
the format of the pinned source mode.

The interface has two layers. Only the first layer knows the DDI entry.

| Layer | Work | Knows |
|---|---|---|
| DDI adapter | Reads the arguments of one DDI entry and writes its outputs | `DXGKARG_COMMITVIDPN`, or `DXGKARG_SETTIMINGSFROMVIDPN` |
| Path commit | Reads the functional VidPN, admits, plans and programs the path, and keeps the committed state | The VidPN interface of dxgkrnl, the owner of the pipe, the planner, the link |

### Why the path commit reads the VidPN

*Source.* Three properties of the commit code are the cause (`driver/kmd/display.c`):

- The power rule answers before a read of the VidPN. A commit that changes only the power reads the VidPN in
  one case: a power-on with the link off and a sink connected (BD-195).
- The whole commit is one start-health section. A read by the adapter is outside that section.
- Each route reads the VidPN in its own order, and a failed read has a different result on each route. The
  inherited route closes the mode before the first read, and its log names the read that failed. The
  connector route looks at its snapshot first, and it leaves the mode. The static route closes the mode after
  it has the path count.

A decoded request gives the same behaviour only when it has the values of the VidPN as dxgkrnl has them,
and the status of each read. Each route also has one function for the check, the enumeration and the
commit, so it has one admission. A commit on a decoded request makes a second admission. *Inferred.*

### The types

```c
#define BC250_PATH_ACTIVE              0x1u  // the caller wants a picture on the path after the call
#define BC250_PATH_POWER_ONLY          0x2u  // the modes are the committed ones; only the power changes
#define BC250_PATH_PRESERVE_INHERITED  0x4u  // keep the timing and the content of the firmware

typedef struct _BC250_PATH_INPUT {
    ULONG SourceId;                       // the video present source that the caller names
    ULONG TargetId;                       // the video present target
    ULONG Flags;                          // BC250_PATH_*
    ULONG WireFormat;                     // 0: the default of the route, RGB with 8 bits a colour
    ULONG OutputColorSpace;               // 0: SDR
} BC250_PATH_INPUT;

typedef enum _BC250_PATH_OUTCOME {
    // The status is a success.
    BC250_PATH_UNCHANGED,     // a success with no change; the timing and the plan are those of before the call
    BC250_PATH_PLANE_PLAN,    // the plan of the planes changed; the timing on the wire did not
    BC250_PATH_TIMING,        // a new timing is on the wire
    BC250_PATH_OFF,           // the call set the link to off: a detach
    BC250_PATH_INHERITED,     // the answer to BC250_PATH_PRESERVE_INHERITED: the state of the firmware stays
    // The status is a failure.
    BC250_PATH_REFUSED,       // the request is refused; the timing and the plan are those of before the call
    BC250_PATH_RECOVERED,     // the change failed, and the previous mode is back
    BC250_PATH_DARK,          // the change failed, and the previous mode is not back
    BC250_PATH_INCOMPLETE     // the change is on the wire, and the committed state is not that of the request
} BC250_PATH_OUTCOME;

typedef enum _BC250_PATH_PICTURE {
    BC250_PATH_PICTURE_KEPT,      // the timing ran on; the plane has the surface that it had before the call
    BC250_PATH_PICTURE_DRIVER,    // the timing ran on; the plane has the surface of the driver
    BC250_PATH_PICTURE_SYNC_LOST, // the timing generator stopped in the call; the plane has the surface of the driver
    BC250_PATH_PICTURE_OFF,       // the link is off
    BC250_PATH_PICTURE_UNKNOWN    // a write failed, and the route cannot say what the wire has
} BC250_PATH_PICTURE;

typedef struct _BC250_PATH_RESULT {
    NTSTATUS Status;
    BC250_PATH_OUTCOME Outcome;
    ULONG Owner;              // BC250_PATH_OWNER_CONNECTOR, _STATIC or _NONE
    BC250_PATH_PICTURE Picture;
    BOOLEAN PlanesChanged;    // the planes have a new plan: the OS must check its planes again
    BOOLEAN SinkChanged;      // the connector got a new generation in the call: a hot-plug report follows
    ULONG PrimaryPipes;       // the pipes of the primary plane in the committed plan; 1 on DCN 2.0.1
} BC250_PATH_RESULT;
```

The types are in `driver/kmd/display_path.h`. Step 1 has `Status` and `Owner` of the result. Each other
field of the result comes with its first reader (the order of the implementation).

The outcome is the answer of the call, and an adapter selects its own answer from the outcome. The status
is the code that an adapter returns or writes to a log. The first five outcomes have a status that is a
success, and the last four have a failure. No code gives an outcome today. Steps 4 and 5 of the
implementation order must hold that pair with a host case for each exit.

`Picture` says what the wire has after the call. An adapter that must report a glitch reads it. The path
commit does not know the glitch values of a DDI entry.

`BC250_PATH_ACTIVE` is the answer of the caller, not of the VidPN. A VidPN that has no path for the source
is a detach, and the path commit finds that in the VidPN.

`SourceId` is the source that the DDI entry names. `DXGKARG_COMMITVIDPN` can also name `D3DDDI_ID_ALL`
there (the DDI reference of Microsoft, revision 7515063 of `windows-driver-docs-ddi`). The board has one
source, so the two values name the same path. The path commit reads source 0 of the VidPN. It writes
`SourceId` to its log, and it refuses no value of it.

`WireFormat` and `OutputColorSpace` have only the value 0 today, and the path commit refuses each other
value. They are in the input because `DXGK_SET_TIMING_PATH_INFO` has them (`SelectedWireFormat`,
`OutputColorSpace`).

No type has a pipe index, a planner structure or a register value. The pipe count is an output
(`PrimaryPipes`), not an input.

### The functions

```c
NTSTATUS DisplayPathCommit(BC250_DEVICE* Device, D3DKMDT_HVIDPN VidPn, const BC250_PATH_INPUT* Paths,
                           ULONG Count, BC250_PATH_RESULT* Results);
NTSTATUS DisplayPathCheck(BC250_DEVICE* Device, D3DKMDT_HVIDPN VidPn, const BC250_PATH_INPUT* Paths,
                          ULONG Count, BC250_PATH_RESULT* Results);
ULONG DisplayPathSourceFormats(BC250_DEVICE* Device, ULONG TargetId,
                               const D3DKMDT_VIDEO_SIGNAL_INFO* Target, ULONG* Formats, ULONG Max);
```

- **`DisplayPathCommit`** makes the paths of the VidPN the committed state. The paths of one call are one
  transaction. `Count` is 1 on this board, and each other count is refused. The function also refuses a
  target that the board does not have, a wire format or a colour space that is not 0, and
  `BC250_PATH_PRESERVE_INHERITED`. Such a call changes nothing. *Built.*
- **`DisplayPathCheck`** answers whether the path commit admits the paths of the VidPN. It writes no
  hardware and changes no state. `DxgkDdiIsSupportedVidPn` and `DxgkDdiEnumVidPnCofuncModality` use it.
  *Not built: the two entries call the route functions, and the commit runs the same functions. The
  function comes with its first caller that has path inputs.*
- **`DisplayPathSourceFormats`** gives the source formats that the owner of the pipe can plan for one
  target mode. With `Target` equal to `NULL` it gives the formats that one target mode or more can carry.
  The source mode list, the check, the commit and the scan-out capabilities for user mode read this one
  answer. *Built as two functions of `display.c`: `DisplaySourcePlanned` gives the plan classes of a start,
  and `ConnectorTargetPlanned` gives those of one target timing of the connector route. The function of
  this signature comes with its first reader outside `display.c`, which is the scan-out capabilities for
  user mode.*

### IRQL, locks and state

| Function | IRQL | Locks that it takes | Caller must not hold |
|---|---|---|---|
| `DisplayPathCheck` | `PASSIVE_LEVEL` | A reference to the connector snapshot | No rule |
| `DisplayPathSourceFormats` | `PASSIVE_LEVEL` | A reference to the connector snapshot | No rule |
| `DisplayPathCommit` | `PASSIVE_LEVEL` | Start health, then connector operation, then the exclusive primary writer | A lock of the driver |

*Source.* The order of the three locks is the order of today: `StartHealthEnter` in `DisplayPathCommit`,
`ConnectorOperationAcquire` and `WddmPrimaryExclusiveBegin` in `ConnectorLinkCommit`. The planner uses
floating point, and it saves and restores the extended processor state itself (`PlanDisplay`,
`driver/kmd/connector_link.c`). Register groups are written in the interrupt-synchronised section of
dxgkrnl, as today.

Each adapter calls `DisplayPathCommit` at `PASSIVE_LEVEL` with no lock of the driver. `DxgkDdiCommitVidPn`
and `DxgkDdiSetTimingsFromVidPn` are such callers. A lock of an adapter, such as the lock of a connection
change queue, is below the three locks: the adapter takes it after the call returns. The path commit calls
no function of an adapter.

The path commit owns the committed state: the size and the format of the committed source mode, the
rotation, the mode-active flag and the committed plan. A DDI adapter does not write these fields. The
flip admission reads the committed plan at each IRQL that a flip can have. The commit writes the plan
record while it holds the exclusive primary writer, and a flip is refused in that time.

### The rules of the contract

1. **One admission.** `DisplayPathCheck` and `DisplayPathCommit` call one admission function of the route.
   A path that the check admits is refused by the commit only for a hardware failure or a new connector
   generation.
2. **One generation.** A path is admitted against one connector snapshot. If the sink changes in the
   call, the status is `STATUS_DEVICE_BUSY`, and `SinkChanged` is true.
3. **A change of the source format is a change.** A path with the committed timing and a source format
   of another plan class gets the outcome `BC250_PATH_PLANE_PLAN`. Today such a commit does no work.
4. **The surface of the driver until the first flip.** After the outcomes `BC250_PATH_PLANE_PLAN` and
   `BC250_PATH_TIMING` the plane has the reserved surface of the driver. It has that surface until the first
   flip of a primary of the new source mode. The commit does not write the pixels of that surface
   (`DcnReservedSurfaceCore`, `driver/kmd/dcn.c`). *Source.* The set-timings contract asks for more: for an
   added and for a modified path "the driver must scan out black until the OS associates one or more planes"
   (`DXGK_PATH_UPDATE`, revision 7515063 of `windows-driver-docs-ddi`). *Open: the set-timings entry needs a
   black surface, or a blank plane, from the path commit. That work comes with the entry.*
5. **The outcome is the whole answer.** A call that the path commit refuses has `BC250_PATH_REFUSED`: the
   timing and the plan are those of before. `BC250_PATH_UNCHANGED` is a success with no change. A change
   that fails has `BC250_PATH_RECOVERED` or `BC250_PATH_DARK`. A call that fails after a complete change
   has `BC250_PATH_INCOMPLETE`: the wire has the change, and the committed state is not that of the
   request. Two exits of the connector route do that (the table of the exits). An adapter does not read
   the status to select its answer.
6. **The state of the firmware.** `BC250_PATH_PRESERVE_INHERITED` asks the commit to keep the timing and
   the content of the firmware. The flag has an effect only while the path has the state that the firmware
   gave it. The commit then compares the request with that state:
   - The source size and the source format are those of the firmware.
   - The target timing is the timing of the firmware by the rule of the inherited target: the same active
     and blank sizes, and a pixel clock within 0.5 % (`InheritedTarget`, `driver/kmd/connector_link.c`).

   If the two agree, the commit writes nothing, and the outcome is `BC250_PATH_INHERITED`. The timing of
   the request is then the committed timing of the path, and the wire has the timing of the firmware. A
   later call that has this timing again is "the committed timing again", with the flag or without it. The
   state ends when the path gets another timing, and when the link goes off.

   If the two do not agree, the call is an ordinary commit of the request, with its ordinary outcome. The
   flag is never a cause of a refusal. On the static route with the scaler, a source of another size is
   thus a new shape on the timing of the firmware (`BC250_PATH_PLANE_PLAN`). On the fixed pipe it is the
   refusal of that route.

   A call without the flag, on a path that has no `BC250_PATH_INHERITED` answer, uses the exact compare
   of today (`Bc250TargetTimingEqual` in `ConnectorLinkCommit`). The commit of `DxgkDdiCommitVidPn` does
   not change.

   *Inferred.* The reasons are three. The DDI reference says that the driver "should preserve the timings
   and content", which is a request, not a bound on the modes (`Input.PreserveInherited` of
   `DXGK_SET_TIMING_PATH_INFO`). A refusal of the first call of a start gives a start with no picture. The
   discovery uses the rule of the inherited target to decide that an EDID timing is the timing of the
   firmware, and it then offers the EDID timing and not the measured one. A commit of that EDID timing
   with the flag is thus a request for the firmware timing. With the exact compare, that commit programs
   the link again when the pixel clock of the EDID differs from the measured clock by its rounding.

   Step 1 refuses the flag, because `DxgkDdiCommitVidPn` does not set it. The flag gets its code with the
   set-timings entry. *Not measured: whether dxgkrnl sets the flag in the first call of a start.*
7. **A power change keeps the modes.** With `BC250_PATH_POWER_ONLY` the path keeps the committed modes.
   One case reads the mode fields: a power-on when the link went off after a physical detach (BD-195).

### The exits of the commit

*Source.* The table has each exit of the commit code of today (`driver/kmd/display.c`,
`driver/kmd/connector_link.c`, `driver/kmd/modeset.c`). "No write" means that the call wrote no register
of the path. The last column is the outcome of the exit. No code gives the outcome today.

| Route | Exit | Status | The wire after the call | Mode-active flag | Outcome |
|---|---|---|---|---|---|
| Entry | A call outside the bounds | Failure | No write | As before | `REFUSED` |
| Power rule | A power-off | Success | No write | As before | `UNCHANGED` |
| Power rule | A power-on with an active link, with no sink, in D3, or on the static route | Success | No write | As before | `UNCHANGED` |
| Power rule | A power-on with the link off and a sink that admits the path | As the connector route | As the connector route | As the connector route | As the connector route |
| Power rule | A power-on with the link off and a sink that does not admit the path | Success | No write. The link stays off | As before | `UNCHANGED` |
| Static, fixed pipe | No VidPN handle, or no path | Success | No write | Off | `UNCHANGED` |
| Static, fixed pipe | A failed read, or a mode that is not the mode of the firmware | Failure | No write | Off | `REFUSED` |
| Static, fixed pipe | The mode of the firmware | Success | No write | On | `UNCHANGED` |
| Static, scaler | A failed read of the interface, the topology or the path count | Failure | No write | As before | `REFUSED` |
| Static, scaler | No path, or no pinned source mode | Success | No write | Off | `UNCHANGED` |
| Static, scaler | A failed read of a mode, a refused mode, or a refused path | Failure | No write | Off | `REFUSED` |
| Static, scaler | A refused start of the primary transaction | Failure | The timing and the shape of before. A write to the plane is possible | Off | `REFUSED` |
| Static, scaler | The committed shape again | Success | No write | On | `UNCHANGED` |
| Static, scaler | A new shape in D3 | Success | No write. D0 programs the shape | On | `UNCHANGED` |
| Static, scaler | A new shape | Success | The new shape, on the timing of the firmware | On | `PLANE_PLAN` |
| Static, scaler | A failed write of the shape | Failure | Not known. This route has no recovery | Off | `DARK` |
| Connector | No snapshot, a failed read, or a VidPN that the sink does not admit | Failure | No write | As before | `REFUSED` |
| Connector | No pinned source mode | Success | No write, and no link commit | As before | `UNCHANGED` |
| Connector | The link commit refuses before the primary transaction | Failure | No write | As before | `REFUSED` |
| Connector | A refused start of the primary transaction | Failure | The timing of before. A write to the plane is possible | As before | `REFUSED` |
| Connector | The link commit refuses in the primary transaction, before the change | Failure | The timing of before. A write to the plane is possible | As before | `REFUSED` |
| Connector | The committed timing again | Success | No write | On | `UNCHANGED` |
| Connector | A new timing | Success | The new timing | On | `TIMING` |
| Connector | No path | Success | The link is off | Off | `OFF` |
| Connector | A failed change, and the previous mode is applied again | Failure | The previous timing | As before | `RECOVERED` |
| Connector | A failed change, with no previous mode or with a failed recovery | Failure | The link is off, and the plane is blank | Off | `DARK` |
| Connector | A failed end of the primary transaction after a change | Failure | That of the change | That of the change | `INCOMPLETE` |
| Connector | A new connector generation in the call | `STATUS_DEVICE_BUSY` | That of the route work | Off | `REFUSED` when the route work changed nothing. `INCOMPLETE` after a complete change. `RECOVERED` or `DARK` when the route work gave that outcome |

Eight properties of these exits are not in the columns.

- **A refusal can come after a write to the plane.** Each route starts the primary transaction before it
  changes the pipe (`WddmPrimaryExclusiveBegin`, `driver/kmd/wddm.c`). The start of the transaction moves
  the plane to the bridge surface of the driver. It does that only with flips enabled and with a surface
  of an application on the plane. Two kinds of refusal can come after that write. The first is a refused
  start: the bridge write failed, or the plane did not retire the surface of the application. The driver
  records a flip fault for it. The second is a refusal of the link commit in the transaction, before the
  change: a failed capture of the surface, a failed start of the clock session, or an audio stream that is
  not quiet. The end of the transaction selects the surface of the application again there. In each case
  the timing and the plan are those of before, so the outcome is `REFUSED`.

- **A power-off writes nothing.** The path commit closes the presentation in the start-health record and
  tells the audio endpoint. It does not blank the plane, and it does not set the link to off.
- **A power-on that the sink does not admit is a success.** The status "modality not supported" of the
  connector route becomes a success, and the link stays off (BD-195). The outcome is `UNCHANGED`, so that
  the pair of the outcome and the status holds.
- **The static route keeps the wire at a detach.** A VidPN with no path closes the presentation, and the
  pipe of the firmware scans on.
- **A refused commit closes the presentation on the static route.** The connector route keeps the mode-active
  flag at a refusal.
- **The same timing with a new source format writes nothing.** The connector route records the new format
  as the committed format, and the link commit returns before the plan (rule 3).
- **Two exits leave the committed source mode behind the wire.** After a failed end of the primary
  transaction and after a new generation, the wire can have the new timing. The status is a failure, and
  the outcome is `INCOMPLETE`. At the first of them the committed size and format are the old ones.
- **One refusal before the change stops the audio.** The link commit stops the audio stream before it reads
  that the stream is quiet. If that read fails, the call ends, and it does not start the stream again.

`Picture` follows from the outcome and the route. *Source* for the cause of each row: the link commit
blanks the plane and sets the transmitter to off before it applies a timing. A new shape of the static
route does not stop the timing: the plane has a surface of the driver in the change.

| Outcome | Route | `Picture` |
|---|---|---|
| `UNCHANGED`, `INHERITED` | Each route | `KEPT` |
| `REFUSED` before the primary transaction | Each route | `KEPT` |
| `REFUSED` at the start of the primary transaction | Static with the scaler, connector | `UNKNOWN`: a write to the plane failed, or the plane did not retire its surface |
| `REFUSED` in the primary transaction, before the change | Connector | `KEPT`. The plane can have the bridge surface of the driver for a time in the call |
| `PLANE_PLAN` | Static, scaler | `DRIVER` |
| `PLANE_PLAN` | Connector | `SYNC_LOST`: the first form of step 4 applies the whole mode again |
| `TIMING`, `RECOVERED` | Connector | `SYNC_LOST` |
| `OFF`, `DARK` | Connector | `OFF` |
| `DARK` | Static, scaler | `UNKNOWN` |
| `INCOMPLETE` | Connector | That of the change: `SYNC_LOST` or `OFF` |

### What each DDI adapter gives and gets

| Field | `DxgkDdiCommitVidPn` | `DxgkDdiSetTimingsFromVidPn` |
|---|---|---|
| The VidPN | `hFunctionalVidPn` | `hFunctionalVidPn` |
| `SourceId` | `AffectedVidPnSourceId` | The source of the path of the target, which is 0 on this board |
| `TargetId` | The one target of the board | `VidPnTargetId` |
| `BC250_PATH_ACTIVE` | `PathPoweredOff` is 0 | `Input.Active` |
| `BC250_PATH_POWER_ONLY` | `PathPowerTransition` | An unmodified path with a change of `Input.Active` |
| `BC250_PATH_PRESERVE_INHERITED` | Never | `Input.PreserveInherited` |
| `WireFormat`, `OutputColorSpace` | 0 | From `SelectedWireFormat` and `OutputColorSpace` |
| `Status` | The return value | A log line. The return value is for the parameters of the entry |
| `Outcome` | Not used | The connection state of the path |
| `Picture` | Not used | The glitch fields of `DXGK_SET_TIMING_PATH_INFO` |
| `PlanesChanged` | Not used | `Output.RecheckMPO` |
| `SinkChanged` | Not used | `ConnectionStatusChanges` of the result flags |

The second column is the adapter that is built (`Bc250CommitVidPn`). It also keeps the two power flags of
the last call for the driver summary. The third column names only what the path commit gives. The
set-timings design owns the mapping, the connection status of each path and the order of the paths.

### The kinds of the set-timings design

The set-timings design asks for a request record with a kind and with the decoded modes. This interface
does not have that record. The path commit reads the modes in the VidPN, for the three reasons of "Why the
path commit reads the VidPN". The flags and the VidPN together are the kind. An adapter does not decode a
mode.

| Kind | The path in `DXGK_SET_TIMING_PATH_INFO` | The VidPN | The flags | The path commit |
|---|---|---|---|---|
| Set | Added or modified, `Active` is 1 | Has the path | `ACTIVE` | Reads the modes and commits them |
| Keep | `PreserveInherited` is 1 | Has the path | `ACTIVE`, `PRESERVE_INHERITED` | Rule 6 |
| Detach | Removed | Has no path for the source | 0 | Finds no path. The connector route sets the link to off |
| Power off | Not modified, `Active` goes to 0 | Not read | `POWER_ONLY` | Rule 7. It writes nothing |
| Power on | Not modified, `Active` goes to 1 | Read only in the case of BD-195 | `ACTIVE`, `POWER_ONLY` | Rule 7 |
| None | Not modified, `Active` as before | No call | No call | No call |

Four properties follow from the table.

- **A change of the format alone is one call.** A modified path with the committed timing and a new source
  format is the kind "set". The path commit reads the format of the pinned source mode, and the outcome is
  `BC250_PATH_PLANE_PLAN` (rule 3). Step 4 builds that for the connector route.
- **"Keep" writes nothing when the stream has the timing.** While the path has the state of the firmware,
  the outcome is `BC250_PATH_INHERITED`. After a commit of this driver, the same timing again is
  `BC250_PATH_UNCHANGED`. In each case the path commit writes no register.
- **A refused parameter is `BC250_PATH_REFUSED`.** The path commit refuses a target that the board does
  not have, and a wire format or a colour space that is not 0. An adapter can refuse a parameter of its
  entry before the call.
- **A path that the VidPN has and that is not active is open.** For an added or a modified path with
  `Active` equal to 0, the flags are 0 and the VidPN has the path. The commit of today programs the mode
  for such a call, because only `BC250_PATH_POWER_ONLY` stops the route work (`DisplayPathCommitLocked`,
  `driver/kmd/display.c`). The DDI reference says for `Input.Active` that a clear flag means "the path
  should be deactivated or remain inactive". *Open: the set-timings entry needs a commit that records the
  modes and drives no signal. That work comes with the entry.*

An adapter selects its answer from the outcome. The table gives what each outcome tells it.

| Outcome | The path commit wrote the hardware | The state after the call |
|---|---|---|
| `UNCHANGED`, `INHERITED` | No | That of before |
| `PLANE_PLAN`, `TIMING`, `OFF` | Yes | That of the request |
| `REFUSED` | No. A write to the plane is possible (`Picture`) | That of before |
| `RECOVERED` | Yes | That of before |
| `DARK` | Yes | The link is off, or the wire is not known (`Picture`) |
| `INCOMPLETE` | Yes | The wire has the request. The committed state does not |

### What stays outside the interface

The visibility of a source (`DxgkDdiSetVidPnSourceVisibility`), the flip entries, the plane checks, the
hot-plug reports and the bugcheck display stay where they are. They read the committed state, and they do
not write it.

### What is specific to DCN 2.0.1 today

*Source.* These parts are behind the interface, and no type of the interface has them:

- `LINK_MODE` (`driver/kmd/connector_link.c`) holds a `BC250_DML201_PLAN`. `PlanDisplay` and `Apply` call
  `Bc250Dml201Plan`, `Bc250Dcn201PipeApply` and `Bc250Dcn201OutputProgram`.
- `planPipes` (`driver/shim/bc250_dml201.c`) sets the DPP count of DML to the plane count and the OTG
  count to 1. It refuses a plan that has two DPPs for a plane. The pool of the IP is not an input.
- The pipe layer programs HUBP0 and HUBP1 only (`driver/shim/bc250_dcn201_pipe.h`), and each writer of the
  primary uses pipe 0.
- `Plan` has three literals: the TMDS limit of 300000 kHz, the extent of 4096x2160 and the 4-byte pitch of
  the bridge surface. The pitch of the display plan is not a literal: `PlanDisplay` takes it from the plan
  class.
- The plane check and the flip logs read the fields of `BC250_DML201_PLAN` (`driver/kmd/dcn.c`,
  `driver/kmd/wddm.c`).
- The plane format values of `driver/kmd/plane_format.h` are the values of the DCN 2 HUBP and DPP.
- The row of the display IP (`driver/kmd/dcn_caps.h`) has three readers: the overlay path, the decode of
  the firmware's plane format at the start, and the start fact of the 64-bit class.
- The driver has one source and one target (`BC250_CHILD_UID`).

The capability table of the pipe policy section is the place of the limits. The planner, the pipe layer
and the format values stay DCN 2.0.1 code behind the row of that IP.

### The order of the implementation

1. The types and `DisplayPathCommit` around the code of today, with `Bc250CommitVidPn` as its adapter.
   *Built.* No behaviour changes. The commit cases of the host gate enter at the DDI entry, and their files
   are the same bytes before and after the change (`driver/kmd/test/display_commit_cases.h`).
2. Host cases for the commit branch of the connector route, through the DDI entry. *Built.* The gate
   `connector-commit` has the cases and eight mutation controls.
3. The source format as an input of the plan. *Built.* No behaviour changes, because the row of DCN 2.0.1
   has no 64-bit class. The step has three parts:
   - The stride of a source mode of the connector route comes from the pitch rule of the primary.
   - The plan class is an input of the link plan (`Plan` and `PlanDisplay`), and the discovery gives each
     target timing the classes of its plans.
   - The offers, the pivot, the check and the commit of the connector route read the classes of the
     target timing.

   The first design of this step had two more parts: `DisplayPathCheck`, and one function that selects the
   route for a call. They are not built. Each entry reads the state of the connector again, as before. The
   two parts have no reader in this step, so they come with the set-timings entry.
4. The plan of a 64-bit source format in the commit (the next section). The link commit gets the plan
   class of the source format there, and it reports its outcome through the same change of its signature.
   The result gets `Outcome`, `Picture`, `PlanesChanged`, `SinkChanged` and `PrimaryPipes` for the
   connector route. The
   row of DCN 2.0.1 gets the state of the lab witness for the 64-bit class, with the lab switch as the
   witness input.
5. The outcome of the static route, with the set-timings entry. `DxgkDdiCommitVidPn` reads no field of the
   outcome, so the set-timings adapter is its first reader.

## The work that the fix needs

The design note of 2026-11-25 had the planner input, the admission and the output gamma. A read of `main`
found four more parts. Each of them changes an interface, so they are a refactor and not an addition.

1. **The source format is an input of the connector VidPN path.** The plan of the FP16 format is computed
   at `PASSIVE_LEVEL` when the mode list is made. `ConnectorOfferSources` offers an FP16 source mode only
   when that plan is valid. `IsSupportedVidPn` uses the same answer. `ConnectorLinkCommit` gets the format,
   and a commit that changes only the format programs the plan. A refusal at the commit is the same defect
   class as the refusal at the flip. The list and the check are built for a plan class of each target
   timing (step 3 of the order of the implementation). The commit is step 4.
2. **The static route has no planner.** FP16 scan-out is possible on the connector route only. The static
   route offers no FP16 source mode, as each start does today. The list gets the mode back from part 1 only.
3. **The plane state of `dcn.c` has a key that is a scaled shape.** A `NULL` shape means "the pipe of the
   mode". A full-size FP16 plane is not a scaled shape and is not the 32-bit pipe of the mode. If a later
   design moves a 64-bit plan at the flip, the key must become a plane configuration: the shape or full
   size, the storage, and the pitch. The callers are `DcnPlaneCheck`, `DcnPlaneApproved`,
   `DcnPlaneShapeAdmit`, `DcnPlaneShapeLocked`, `DcnPlaneShapeIs`, `DcnPlaneOnPipe` and the flip
   transaction of `wddm.c`. With the commit as the owner, this change is not necessary.
4. **The user-mode half.** The pipe cannot read a composed primary. The shell must create the FP16 primary
   as a scan-out primary. The primary is created before the mode commit, so the kernel driver must
   announce FP16 scan-out as a capability in the scan-out capabilities, as it does for the 10-bit source
   mode. The shared rule (`bc250_scanout_format_admitted`) has three readers: the D3D11 shell, the D3D12
   shell and the router. A new flag on the RGBA16F row changes all three, and the user-mode files need a
   new build.

The work of step 3 found four more parts. *Source.*

5. **The standard primary of the OS has a 4-byte layout.** `Bc250StdAllocDecide`
   (`driver/kmd/gdi_admission.h`) takes the format that dxgkrnl gives for the primary. It takes the pitch
   of a surface of 4 bytes a pixel (`DcnPrimaryPitch`), and the size for that pitch (`DcnSurfaceBytes`).
   The shared primary of an FP16 mode would have half of its bytes. *Inferred.* The layout must come from
   the pitch rule of the primary, with the pixel size of the format.
6. **The flag opens three doors at one time.** A `SCANOUT_PRIMARY` flag on the RGBA16F row, with a plane
   encoding, opens the format clause for each reader: the flip admission of each route, the source mode
   list and the shared rule of user mode. The flip admission must read the plan class of the committed
   plan before the row has the flag. The scan-out capabilities for user mode must have the class at the
   same time. A row with the flag and no such readers is the defect of BD-407 on each route.
7. **The cursor answer is one of the plan class.** The link plan asks the planner for a plan with the
   cursor, and asks again with no cursor when that plan is not valid. The 64-bit plan of a timing can thus
   have another cursor answer than its 32-bit plan. The commit of a class applies the cursor answer of the
   plan of that class.
8. **The second plans use time of the discovery.** The discovery of the link has an operation deadline of
   2 s (`LINK_DEADLINE_US`), and a discovery that passes it ends with `STATUS_RETRY`. On a start that plans
   the 64-bit class, each kept timing has two planner calls and not one. The discovery writes the count
   and the time of the second plans to the log (`connector-link: class64 planned ...`). The time on unit
   A is not measured (measurement 8).

The format change itself writes the three registers of `DcnPlaneFormatRegisters`. AMD writes more at a
format change: `dpp201_cnv_setup` also writes the fields of `CNVC_CFG0_FORMAT_CONTROL` and the input
colour-space conversion. *Source.* On unit A the values of those registers are the same for the 8-bit and
the FP16 framebuffer: `CNVC_CFG0_FORMAT_CONTROL` is `0x02000101`, and no conversion register is different
between the two dumps of 2026-11-01. The three registers are thus sufficient for the two formats of that
visit. The DCN 2.0.1 function table has no bias and scale function (`dcn201_dpp.c:282`), so
`CNVC_CFG0_FCNV_FP_BIAS_R` and `CNVC_CFG0_FCNV_FP_SCALE_R` keep their values. On unit A they are 0 and
`0x0001F000` for the two formats.

A commit that changes only the format has two possible weights. The first is the full `Apply` of today,
which stops the timing generator and programs the pipe as for a new timing. It uses code that exists, and
it gives one blank period at the change to and from FP16 full screen. The second is a locked update on the
running timing generator, as `dcn10_program_pipe` does: the global sync with `VSTARTUP`, the `VTG0_FP2`
field, the request registers and the watermarks, with the plane blank. That is new code, because the writer
of today refuses a `VSTARTUP` change. The first implementation uses the full `Apply`. The locked update is
a later step that needs lab evidence. *Inferred.*

One cause is not measured. It is not known which allocation the refused flip names. It can be the FP16
standard primary of the OS, or a primary of the shell that is a composed allocation. The kernel driver
refuses the two at the format clause, and no log line of 0.7.216.113 names a refused candidate that did
not ask for scan-out (`wddm.c`, the flip transaction). *Source.* Part 4 is necessary in each case: after
the full-screen change the presents flip the primaries of the shell. *Inferred.* The first kernel driver
build of part 1 gets a summary line for the last refused candidate.

## The output gamma and the clamp

scRGB values are linear, and they can be below 0 and above 1. The 8-bit output needs the sRGB transfer
function after the blend.

*Source.*

- DCN 2.0.1 uses `dcn20_set_input_transfer_func` and `dcn20_set_output_transfer_func`
  (`dc/hwss/dcn201/dcn201_init.c:103-104`).
- The output function goes to `mpc2_set_output_gamma` (`dc/dcn201/dcn201_mpc.c:96`). There is no ROM
  curve. The driver writes a curve of points into the gamma RAM, or it sets the bypass
  (`dcn20_hwseq.c:1029-1067`).
- `cm_helper_translate_curve_to_hw_format` (`dc/dcn10/dcn10_cm_common.c:334`) makes the points. For the
  sRGB function it uses 12 regions of 16 points from 2^-12 to 1 and one region of 2 points to 2. For PQ and
  gamma 2.2 it uses 32 regions of 8 points from 2^-25 to 2^7. The slope after the last point is 0 for each
  function but PQ, so a value above the end keeps the last output value. Below the first point the curve
  is a straight line to 0.
- `dpp201_cnv_setup` writes 0 to `CLAMP_POSITIVE` and `CLAMP_POSITIVE_C` of `CNVC_CFG0_FORMAT_CONTROL`
  for each format. AMD does not use this clamp on DCN 2.0.1.
- With no colour property, amdgpu gives the plane and the CRTC the bypass
  (`amdgpu_dm/amdgpu_dm_color.c:576-599` and `1264-1265`). The dumps of unit A agree:
  `MPCC_OGAM0_MPCC_OGAM_MODE`, `CM0_CM_DGAM_CONTROL` and `CM0_CM_BLNDGAM_CONTROL` are 0 for the FP16
  framebuffer. In the Linux reference of 2026-11-01, the FP16 values are thus display values, not linear
  values.

The source does not say what the gamma RAM does with a value below 0. That is a measurement.

The plan for the driver:

1. A host tool makes the sRGB curve with the imported `cm_helper_translate_curve_to_hw_format`, and the
   result is a generated table in the repository. A host test compares the table with the curve.
2. The kernel driver writes the table with the sequence of `mpc2_set_output_gamma`: the RAM power, the
   region registers (`MPCC_OGAM0_MPCC_OGAM_RAMA_START_CNTL_B` to `MPCC_OGAM0_MPCC_OGAM_RAMA_REGION_0_1` and
   their neighbours), `MPCC_OGAM0_MPCC_OGAM_LUT_RAM_CONTROL`, `MPCC_OGAM0_MPCC_OGAM_LUT_INDEX`,
   `MPCC_OGAM0_MPCC_OGAM_LUT_DATA`, then `MPCC_OGAM0_MPCC_OGAM_MODE`.
3. A flip to a format that is not FP16 sets the bypass again in the same locked update.
4. The cursor is blended before the output gamma. A cursor over a linear plane needs the degamma that AMD
   uses for it, or the plan keeps the cursor out of the FP16 state. This is not designed yet.

## The lab switch

FP16 scan-out stays off by default until the lab measurements pass. The switch is a value of the lab
flavour in the `Parameters` key that the driver reads one time at the start, as the other experiment
switches of `driver/kmd/guard.c` do. With the switch off, the driver does not set the capability, does not
admit the format and does not write the output gamma. A host test must prove that the off state is the
state of today. The switch is not built.

The switch has one place in the kernel driver. It is the witness input of `Bc250DcnCapsPrimaryPlanned`
(`driver/kmd/dcn_caps.h`) at the start, and each other reader follows the start fact `DcnPrimary64`. The row
of DCN 2.0.1 goes to the state of the lab witness in the same change. Before that change the row has no
64-bit class, so the switch can admit nothing.

## The measurements

No measurement of this list is done. Measurements 0a to 0c are the control of the first step. The others
are for FP16 scan-out.

| # | System | Measurement | Pass rule |
|---|---|---|---|
| 0 | Windows, the files before the first step | Which allocation the refused FP16 flip names, and the route of the connector start | A record, no rule |
| 0a | Windows, the first step | `tools/win/dxgimodes` and a 3DMark Steel Nomad start, before each other test | The DXGI list of `R16G16B16A16_FLOAT` is empty, the three other lists keep their counts, and Steel Nomad starts. A stop with "Display mode list not found for given format" means that 3DMark needs the FP16 list: the step is then not the answer |
| 0b | Windows, the first step | HLK FSPresentMS, the 64-bit job and the WoW64 job | No failed case, and the count of format refusals in the `wddm summary` line of the guard log does not go up in the job |
| 0c | Windows, a start with `EnableScanoutPlaneFormats` 0, before and after the rule of the source formats | `tools/win/dxgimodes`, HLK FSPresentMS and a Steel Nomad start | A record. Expected before: three formats in the list, and failed cases in the two formats that are not the firmware's. Expected after: one format and no failed case. The Steel Nomad result is a record on each side |
| 0d | Windows, a start with `EnableDisplayModes` 0 (the static route by selection), before and after the rule | As 0c | As 0c. This record decides the step that lets the fixed identity pipe take the 4-byte formats |
| 1 | Linux | The registers of one pipe for 8-bit and FP16 at each lab timing (row L60) | The planner's values agree with the dump for the two formats |
| 2 | Linux | The OTG CRC of one pattern as 8-bit and as FP16, output gamma in bypass (row L61) | The CRC values are equal |
| 2b | Linux | The output gamma registers of amdgpu for an sRGB curve, and the result of values below 0 and above 1 (row L62) | A record. It is the control for the generated table and the answer for the clamp |
| 3 | Host | The planner against the dump of measurement 1 | Each RQ, DLG, TTU and sync value agrees |
| 4 | Windows | The OTG CRC (`OTG0_OTG_CRC_CNTL`, `OTG0_OTG_CRC0_DATA_RG`, `OTG0_OTG_CRC0_DATA_B`) of one pattern as linear FP16 and as 8-bit sRGB | Equal, or a difference of one code that the curve explains |
| 5 | Windows | `HUBP_UNDERFLOW_STATUS` of `HUBP0_DCHUBP_CNTL` in 10 minutes of FP16 full screen | No underflow |
| 6 | Windows | The cursor, and the changes to and from FP16 full screen, with the order of commit, flip and visibility | No black frame that stays, no wrong colour after the return |
| 7 | Windows | HLK FSPresentMS, the other DXGI full-screen jobs, 3DMark, Quake II RTX, Rise of the Tomb Raider | The four cases pass, and no other result gets worse |
| 8 | Windows, the lab switch on | The line `connector-link: class64 planned ...` of each discovery, with each lab monitor | A record of the count and the time. No discovery ends with `STATUS_RETRY`, and the time of the second plans is a small part of the 2 s of the operation |
