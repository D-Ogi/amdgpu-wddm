# FP16 scan-out: the plan for a 64-bit primary

BD-407. This page is a design. FP16 scan-out is not implemented, and no part of it is measured on a lab
unit. One part has code: the display planner accepts a 64-bit source format (`driver/shim/bc250_dml201.h`),
and no caller sets it.

Each statement of this page has one of three origins. *Source* is a statement that was read in the source
at the named revision. *Host* is a result of a host test on the development PC. *Inferred* is a conclusion
that no test and no source line confirms yet.

- Driver source: `main` at `ca95cf88e`.
- AMD Display Core: Linux revision `7d0a66e4bb9081d75c82ec4957c50034cb0ea449`, paths under
  `drivers/gpu/drm/amd/display/`.
- Register names: `python tools/regcalc/regcalc.py --ip DMU --reg-header
  third_party/linux-amdgpu/dcn_2_0_1_offset.h lookup <name>`.

## The defect

The HLK job FSPresentMS fails in four cases on unit A. All four cases use a full-screen swap chain with the
format `R16G16B16A16_FLOAT`. The kernel driver offers `A16B16G16R16F` source modes, because 3DMark needs
them in the mode list. The flip admission then refuses the 64-bit primary, and DXGI fails
`SetFullscreenState` with `0x80004005`.

`DxgkDdiSetVidPnSourceAddress` gets only primaries that agree with the committed VidPN. A source mode that
the driver offers and a flip that the driver refuses for that mode are a contradiction in the driver.
BD-170 and BD-339 are defects of the same class.

The decided fix is scan-out of the FP16 primary. The removal of the source modes is not a fix.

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

The route of unit A in the failed HLK run is not known from a log. The 26200 system of unit A ran at
1920x1200 at 59.95 Hz on 2026-11-24, which is the connector route or the firmware mode. The first read of
the Windows run must be the connector start line of the guard log.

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

## The work that the fix needs

The design note of 2026-11-25 had the planner input, the admission and the output gamma. A read of `main`
found four more parts. Each of them changes an interface, so they are a refactor and not an addition.

1. **The source format is an input of the connector VidPN path.** The plan of the FP16 format is computed
   at `PASSIVE_LEVEL` when the mode list is made. `ConnectorOfferSources` offers an FP16 source mode only
   when that plan is valid. `IsSupportedVidPn` uses the same answer. `ConnectorLinkCommit` gets the format,
   and a commit that changes only the format programs the plan. A refusal at the commit is the same defect
   class as the refusal at the flip.
2. **The static route has no planner.** FP16 scan-out is possible on the connector route only. On the
   static route the driver keeps the FP16 source modes as they are today, or it removes them. That decision
   is open, because 3DMark needs the list.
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
shared primary of the OS, or a primary of the shell that is a composed allocation. The kernel driver refuses
the two at the format clause. Only the first becomes readable with a change in the kernel driver alone.
The Windows run measures this before each other step.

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

No measurement of this list is done.

| # | System | Measurement | Pass rule |
|---|---|---|---|
| 0 | Windows, today's files | Which allocation the refused FP16 flip names, and the route of the connector start | A record, no rule |
| 1 | Linux | The registers of one pipe for 8-bit and FP16 at each lab timing (row L59) | The planner's values agree with the dump for the two formats |
| 2 | Linux | The OTG CRC of one pattern as 8-bit and as FP16, output gamma in bypass (row L60) | The CRC values are equal |
| 2b | Linux | The output gamma registers of amdgpu for an sRGB curve, and the result of values below 0 and above 1 (row L61) | A record. It is the control for the generated table and the answer for the clamp |
| 3 | Host | The planner against the dump of measurement 1 | Each RQ, DLG, TTU and sync value agrees |
| 4 | Windows | The OTG CRC (`OTG0_OTG_CRC_CNTL`, `OTG0_OTG_CRC0_DATA_RG`, `OTG0_OTG_CRC0_DATA_B`) of one pattern as linear FP16 and as 8-bit sRGB | Equal, or a difference of one code that the curve explains |
| 5 | Windows | `HUBP_UNDERFLOW_STATUS` of `HUBP0_DCHUBP_CNTL` in 10 minutes of FP16 full screen | No underflow |
| 6 | Windows | The cursor, and the changes to and from FP16 full screen, with the order of commit, flip and visibility | No black frame that stays, no wrong colour after the return |
| 7 | Windows | HLK FSPresentMS, the other DXGI full-screen jobs, 3DMark, Quake II RTX, Rise of the Tomb Raider | The four cases pass, and no other result gets worse |
