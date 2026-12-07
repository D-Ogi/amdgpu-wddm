# FP16 scan-out: the plan for a 64-bit primary

BD-407. This page is a design. FP16 scan-out is not implemented, and no part of it is measured on a lab
unit. Two parts have code. The display planner accepts a 64-bit source format
(`driver/shim/bc250_dml201.h`), and no caller sets it. The source mode list follows the format clause of
the flip admission (`driver/kmd/display_modes.h`), so the driver offers no FP16 source mode.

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
`Bc250SourceModeFormats` and `Bc250SourceModeStride` (`driver/kmd/display_modes.h`) call it. The static
offer, the connector offer, `IsSupportedVidPn` and `CommitVidPn` use that list. *Host.* The gate
`scanout-admit` holds each offered format against the admission, and the gate `display-modes` holds the
list.

The clause is necessary for a source mode. It is not the full rule. When the RGBA16F row gets the
`SCANOUT_PRIMARY` flag and a plane encoding, the offer still needs a valid 64-bit plan for the target.

One part of the rule is open. *Source.* The flip programs a plane format other than the firmware's only
when the start decoded the firmware's format and `InheritedFixed` is clear (`DcnPlaneFormatsOpen`). On
each other start the flip refuses an `A8B8G8R8` and an `A2B10G10R10` primary, and the list still has the
two formats. That is the same defect class. This work does not change it. On such a start the list would
hold `A8R8G8B8` only, which is the list of 0.7.200.1 where Steel Nomad stopped. *Inferred.* What a
full-screen swap chain of `R8G8B8A8_UNORM` does on such a start today is not measured. A start with
`EnableScanoutPlaneFormats` 0 gives that state on unit A, and it is measurement 0c of this page.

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

The direction agrees with the host plan: the request delivery time is half, `VREADY` and the `VUPDATE` width
go down, and `VSTARTUP` and the `VUPDATE` offset stay. The values do not agree one to one. amdgpu had the
plane on two pipes with a viewport of 960 pixels each, and the planner of this driver makes a plan for one
pipe. The dump does not have pipe 3, the watermark registers or the clock registers. A dump with one pipe
is row L59 of `docs/linux-session-wishlist.md`.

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
2560x1440 at 60 Hz, `VSTARTUP` goes from 26 to 25. *Host.*

A fix that changes the plan only at the flip is thus sufficient for some timings and not for others. The
owner of the 64-bit plan must be the connector commit: `Apply` gets the source format as an input and
programs the plan of that format, `VSTARTUP` included. The flip then writes only the format registers, as
it does for the 10-bit format today. *Inferred.*

amdgpu changes the plan and the format in one locked update of the pipe, and it programs the timing
generator in the same update when the global sync changes (`dcn20_program_pipe`,
`dc/hwss/dcn20/dcn20_hwseq.c:1945-1947`). *Source.* The driver gets the same result if the plane is blank
from the commit to the first flip of the new primary. The order of the commit, the first flip and the
visibility call for a format-only change is a measurement of the Windows run. *Inferred.*

## The commit interface of the display path

*Draft, revision 1.* This section is the contract between the commit logic of the display path and the
DDI entries that call it. The design of `DxgkDdiSetTimingsFromVidPn` is written against this section. A
part that the pipe policy can still change has the mark *open*.

### Why an interface

*Source.* Today the commit logic is in four functions of `driver/kmd/display.c`, and each of them reads an
argument of `DxgkDdiCommitVidPn`:

- `Bc250CommitVidPn` holds the start-health record and tells the audio endpoint about a power change.
- `CommitVidPnCore` reads the flags of `DXGKARG_COMMITVIDPN` and selects the route.
- `ConnectorVidPn` reads the VidPN, finds the timing and calls `ConnectorLinkCommit`.
- `DisplayInheritedVidPn` and the last part of `CommitVidPnCore` read the VidPN and call `ModesetCommit`.

`Bc250UpdateActiveVidPnPresentPath` selects the route one more time. The two commit functions do not get
the format of the pinned source mode.

The interface has three layers. Only the first layer knows the DDI entry.

| Layer | Work | Knows |
|---|---|---|
| DDI adapter | Reads the arguments of one DDI entry and writes its outputs | `DXGKARG_COMMITVIDPN`, or `DXGKARG_SETTIMINGSFROMVIDPN` |
| VidPN decode | Makes one path request from the pinned modes of a functional VidPN | The VidPN interface of dxgkrnl |
| Path commit | Admits, plans and programs the request, and keeps the committed state | The owner of the pipe, the planner, the link |

### The types

```c
#define BC250_PATH_ACTIVE              0x1u  // the path has a picture after the call
#define BC250_PATH_POWER_ONLY          0x2u  // the modes are the committed ones; only the power changes
#define BC250_PATH_PRESERVE_INHERITED  0x4u  // keep the timing and the content of the firmware

typedef struct _BC250_PATH_REQUEST {
    ULONG SourceId;                       // video present source
    ULONG TargetId;                       // video present target
    ULONG Flags;                          // BC250_PATH_*
    D3DKMDT_VIDEO_SIGNAL_INFO Target;     // the pinned target mode
    ULONG SourceWidth, SourceHeight;      // the pinned source mode
    ULONG SourceFormat;                   // D3DDDIFORMAT of the pinned source mode
    ULONG Scaling;                        // BC250_SCALING_*
    ULONG Rotation;                       // degrees
    ULONG WireFormat;                     // 0: the default of the route, RGB with 8 bits a colour
    ULONG OutputColorSpace;               // 0: SDR
} BC250_PATH_REQUEST;

typedef enum _BC250_PATH_OUTCOME {
    BC250_PATH_UNCHANGED,     // the request is the committed state, or the call refused before a write
    BC250_PATH_PLANE_PLAN,    // the plan of the planes changed; the timing on the wire did not
    BC250_PATH_TIMING,        // a new timing is on the wire
    BC250_PATH_OFF,           // the path has no picture: a detach or a power-off
    BC250_PATH_INHERITED,     // the timing of the firmware stays
    BC250_PATH_RECOVERED,     // the change failed, and the previous mode is back
    BC250_PATH_DARK           // the change failed, and the previous mode is not back
} BC250_PATH_OUTCOME;

typedef struct _BC250_PATH_RESULT {
    NTSTATUS Status;
    BC250_PATH_OUTCOME Outcome;
    ULONG Owner;              // BC250_PATH_OWNER_CONNECTOR, _STATIC or _NONE
    BOOLEAN Blanked;          // the timing generator stopped in the call: a blank period on the wire
    BOOLEAN PlanesChanged;    // the planes have a new plan: the OS must check its planes again
    ULONG PrimaryPipes;       // open: the pipes of the primary plane in the committed plan
} BC250_PATH_RESULT;
```

`WireFormat` and `OutputColorSpace` have only the value 0 today, and the path commit refuses each other
value. They are in the request because `DXGK_SET_TIMING_PATH_INFO` has them (`SelectedWireFormat`,
`OutputColorSpace`).

No type has a pipe index, a planner structure or a register value. The pipe count is an output
(`PrimaryPipes`), not an input.

### The functions

```c
NTSTATUS DisplayPathFromVidPn(BC250_DEVICE* Device, D3DKMDT_HVIDPN VidPn, ULONG SourceId,
                              BC250_PATH_REQUEST* Request, BOOLEAN* SourcePinned, BOOLEAN* TargetPinned);
NTSTATUS DisplayPathCheck(BC250_DEVICE* Device, const BC250_PATH_REQUEST* Paths, ULONG Count,
                          BC250_PATH_RESULT* Results);
NTSTATUS DisplayPathCommit(BC250_DEVICE* Device, const BC250_PATH_REQUEST* Paths, ULONG Count,
                           BC250_PATH_RESULT* Results);
ULONG DisplayPathSourceFormats(BC250_DEVICE* Device, ULONG TargetId,
                               const D3DKMDT_VIDEO_SIGNAL_INFO* Target, ULONG* Formats, ULONG Max);
```

- **`DisplayPathFromVidPn`** reads the path of one source from a functional VidPN: the pinned source mode,
  the pinned target mode, the scaling and the rotation. It writes no hardware and keeps no state. The two
  DDI adapters use it, because the two DDI entries give a functional VidPN.
- **`DisplayPathCheck`** answers whether the path commit admits the requests. It writes no hardware and
  changes no state. `DxgkDdiIsSupportedVidPn` and `DxgkDdiEnumVidPnCofuncModality` use it.
- **`DisplayPathCommit`** makes the requests the committed state. The paths of one call are one
  transaction. `Count` is 1 on this board, and a larger count is refused. A VidPN with no path gives a
  request without `BC250_PATH_ACTIVE`.
- **`DisplayPathSourceFormats`** gives the source formats that the owner of the pipe can plan for one
  target mode. With `Target` equal to `NULL` it gives the formats that one target mode or more can carry.
  The source mode list, the check, the commit and the scan-out capabilities for user mode read this one
  answer.

### IRQL, locks and state

| Function | IRQL | Locks that it takes | Caller must not hold |
|---|---|---|---|
| `DisplayPathFromVidPn` | `PASSIVE_LEVEL` | None | No rule |
| `DisplayPathCheck` | `PASSIVE_LEVEL` | A reference to the connector snapshot | No rule |
| `DisplayPathSourceFormats` | `PASSIVE_LEVEL` | A reference to the connector snapshot | No rule |
| `DisplayPathCommit` | `PASSIVE_LEVEL` | Start health, then connector operation, then the exclusive primary writer | A lock of the driver |

*Source.* The order of the three locks is the order of today: `StartHealthEnter` in `Bc250CommitVidPn`,
`ConnectorOperationAcquire` and `WddmPrimaryExclusiveBegin` in `ConnectorLinkCommit`. The planner uses
floating point, and it saves and restores the extended processor state itself (`Plan`,
`driver/kmd/connector_link.c`). Register groups are written in the interrupt-synchronised section of
dxgkrnl, as today.

The path commit owns the committed state: the size and the format of the committed source mode, the
rotation, the mode-active flag and the committed plan. A DDI adapter does not write these fields. The
flip admission reads the committed plan at each IRQL that a flip can have, so the commit publishes the
plan with the interrupt lock held.

### The rules of the contract

1. **One admission.** `DisplayPathCheck` and `DisplayPathCommit` call one admission function. A request
   that the check admits is refused by the commit only for a hardware failure or a new connector
   generation.
2. **One generation.** A request is admitted against one connector snapshot. If the sink changes in the
   call, the status is `STATUS_DEVICE_BUSY`.
3. **A change of the source format is a change.** A request with the committed timing and a source format
   of another plan class gets the outcome `BC250_PATH_PLANE_PLAN`. Today such a commit does no work.
4. **Black until the first flip.** After the outcomes `BC250_PATH_PLANE_PLAN` and `BC250_PATH_TIMING` the
   picture of the path is black until the first flip of a primary of the new source mode.
5. **A failed commit says what the wire has.** The outcome is `BC250_PATH_RECOVERED` or `BC250_PATH_DARK`.
6. **The firmware timing.** With `BC250_PATH_PRESERVE_INHERITED` the commit admits only the modes of the
   firmware and writes nothing. The outcome is `BC250_PATH_INHERITED`.
7. **A power change keeps the modes.** With `BC250_PATH_POWER_ONLY` the path keeps the committed modes.
   One case reads the mode fields: a power-on when the link went off after a physical detach (BD-195).

### What each DDI adapter gives and gets

| Field | `DxgkDdiCommitVidPn` | `DxgkDdiSetTimingsFromVidPn` |
|---|---|---|
| `BC250_PATH_ACTIVE` | The VidPN has the path, and `PathPoweredOff` is 0 | `Input.Active` |
| `BC250_PATH_POWER_ONLY` | `PathPowerTransition` | The set-timings design decides |
| `BC250_PATH_PRESERVE_INHERITED` | Never | `Input.PreserveInherited` |
| Modes, scaling, rotation | `DisplayPathFromVidPn` | `DisplayPathFromVidPn` |
| `WireFormat`, `OutputColorSpace` | 0 | From `SelectedWireFormat` and `OutputColorSpace` |
| `Status` | The return value | The return value and the status of each path |
| `Blanked` | Not used | The glitch fields of `DXGK_SET_TIMING_PATH_INFO` |
| `PlanesChanged` | Not used | `Output.RecheckMPO` |

The second column is the behaviour of today. The third column names only what the path commit gives. The
set-timings design owns the mapping, the connection status of each path and the order of the paths.

### What stays outside the interface

The visibility of a source (`DxgkDdiSetVidPnSourceVisibility`), the flip entries, the plane checks, the
hot-plug reports and the bugcheck display stay where they are. They read the committed state, and they do
not write it.

### What is specific to DCN 2.0.1 today

*Source.* These parts are behind the interface, and no type of the interface has them:

- `LINK_MODE` (`driver/kmd/connector_link.c`) holds a `BC250_DML201_PLAN`. `Plan` and `Apply` call
  `Bc250Dml201Plan`, `Bc250Dcn201PipeApply` and `Bc250Dcn201OutputProgram`.
- The plan has one pipe, and each writer of the plane uses pipe 0.
- `Plan` has three literals: the TMDS limit of 300000 kHz, the extent of 4096x2160 and the 32-bit pitch.
- The driver has one source and one target (`BC250_CHILD_UID`).

The section of the pipe policy moves these parts behind a capability table of the display IP. *Open.*

### The order of the implementation

1. The types, `DisplayPathFromVidPn` and `DisplayPathCommit` around the code of today. No behaviour
   changes, and the host tests of the VidPN path hold that.
2. `DisplayPathCheck` and `DisplayPathSourceFormats`, with the source format as an input of the plan.
3. The plan of a 64-bit source format in the commit (the next section).

## The work that the fix needs

The design note of 2026-11-25 had the planner input, the admission and the output gamma. A read of `main`
found four more parts. Each of them changes an interface, so they are a refactor and not an addition.

1. **The source format is an input of the connector VidPN path.** The plan of the FP16 format is computed
   at `PASSIVE_LEVEL` when the mode list is made. `ConnectorOfferSources` offers an FP16 source mode only
   when that plan is valid. `IsSupportedVidPn` uses the same answer. `ConnectorLinkCommit` gets the format,
   and a commit that changes only the format programs the plan. A refusal at the commit is the same defect
   class as the refusal at the flip.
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
running timing generator, as `dcn20_program_pipe` does: the global sync with `VSTARTUP`, the `VTG0_FP2`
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

## The measurements

No measurement of this list is done. Measurements 0a to 0c are the control of the first step. The others
are for FP16 scan-out.

| # | System | Measurement | Pass rule |
|---|---|---|---|
| 0 | Windows, the files before the first step | Which allocation the refused FP16 flip names, and the route of the connector start | A record, no rule |
| 0a | Windows, the first step | `tools/win/dxgimodes` and a 3DMark Steel Nomad start, before each other test | The DXGI list of `R16G16B16A16_FLOAT` is empty, the three other lists keep their counts, and Steel Nomad starts. A stop with "Display mode list not found for given format" means that 3DMark needs the FP16 list: the step is then not the answer |
| 0b | Windows, the first step | HLK FSPresentMS, the 64-bit job and the WoW64 job | No failed case, and the count of format refusals in the `wddm summary` line of the guard log does not go up in the job |
| 0c | Windows, a start with `EnableScanoutPlaneFormats` 0 | `tools/win/dxgimodes`, the `R8G8B8A8_UNORM` cases of HLK FSPresentMS and a Steel Nomad start | A record, no rule. It decides the open part of the rule |
| 1 | Linux | The registers of one pipe for 8-bit and FP16 at each lab timing (row L59) | The planner's values agree with the dump for the two formats |
| 2 | Linux | The OTG CRC of one pattern as 8-bit and as FP16, output gamma in bypass (row L60) | The CRC values are equal |
| 2b | Linux | The output gamma registers of amdgpu for an sRGB curve, and the result of values below 0 and above 1 (row L61) | A record. It is the control for the generated table and the answer for the clamp |
| 3 | Host | The planner against the dump of measurement 1 | Each RQ, DLG, TTU and sync value agrees |
| 4 | Windows | The OTG CRC (`OTG0_OTG_CRC_CNTL`, `OTG0_OTG_CRC0_DATA_RG`, `OTG0_OTG_CRC0_DATA_B`) of one pattern as linear FP16 and as 8-bit sRGB | Equal, or a difference of one code that the curve explains |
| 5 | Windows | `HUBP_UNDERFLOW_STATUS` of `HUBP0_DCHUBP_CNTL` in 10 minutes of FP16 full screen | No underflow |
| 6 | Windows | The cursor, and the changes to and from FP16 full screen, with the order of commit, flip and visibility | No black frame that stays, no wrong colour after the return |
| 7 | Windows | HLK FSPresentMS, the other DXGI full-screen jobs, 3DMark, Quake II RTX, Rise of the Tomb Raider | The four cases pass, and no other result gets worse |
