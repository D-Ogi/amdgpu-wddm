<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# ADR 0024: variable refresh follows the immediate flips

Status: Accepted, 2026-12-23.

This decision defines which flips open the refresh range of a monitor, and how the driver tells Windows about the range.
Two of its rules are deviations from the text of the DDI reference.

## Context

A monitor with variable refresh accepts frames of different lengths.
The display controller holds a frame in its vertical blank until the next flip, or until the longest permitted frame ends.
The driver gives it the shortest and the longest frame in `OTG_V_TOTAL_MIN` and `OTG_V_TOTAL_MAX`.
When both are equal, the refresh rate is fixed.

Windows gives a frame time in the field `Duration` of `DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3`.
The DDI reference says about it: "If zero, the refresh rate should be the default rate based on the current mode."
The WDK header has a name for the largest value, 4294967295.
This name is `DXGK_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3_DURATION_MAX`, and the DDI reference does not explain it.

Windows 11 26200 gave these values with the immediate flips of two full-screen programs:

| Program | `VariableRefresh` in the answer of the driver | `Duration` |
|---|---|---|
| Rise of the Tomb Raider, Direct3D 12 | Set | The largest value ([M988](../facts/display.md#m988)) |
| Rise of the Tomb Raider, Direct3D 12 | Not set, in the release `0.7.216.122-tester.39v10` | 0 ([M988](../facts/display.md#m988)) |
| The test program, Direct3D 11 | Set | 0 ([M985](../facts/display.md#m985)) |

The cause of the difference between the two programs is not known.
With the rule of the reference, the test program gets no variable refresh ([M986](../facts/display.md#m986)).
But the flags of a flip say if it must wait. The test program gave these results:

| Test program | Flip that the driver receives |
|---|---|
| Sync interval 0 with permitted tearing, borderless | Immediate |
| Sync interval 0 in exclusive full screen | Immediate |
| Sync interval 0 without permitted tearing, borderless | On the next vertical blank |
| Sync interval 1 | On the next vertical blank |

## Decision

### The frame time of a flip

| Flip | `Duration` | Refresh range |
|---|---|---|
| Each | The largest value | The full range of the monitor |
| Each | Another value that is not 0 | The frame time that Windows gives |
| Immediate | 0 | The full range of the monitor |
| On the next vertical blank | 0 | The rate of the mode |

The first row is our reading of the name in the header.
The third row is the first deviation.
`driver/kmd/vrr_policy.h` holds this table in `Bc250VrrFlipFrameTime` and `Bc250VrrComputeVTotalForDuration`.
`Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3` calls the first of the two functions one time for each flip.

An immediate flip has the flag `FlipImmediate` or `FlipImmediateNoTearing`.
The DDI reference permits a flip with `FlipImmediateNoTearing` in a vertical blank only.
The driver gives it to the hardware as a flip on the next vertical blank.
In the open range, this flip ends the blank of the old frame at once.

The driver then sets the output flag `HsyncInterruptCompletion`, because the flip is not complete when the DDI returns.
The DDI reference says about this flag: "The driver must only set this flag for immediate flips."
A flip with `FlipImmediateNoTearing` alone does not have the flag `FlipImmediate`, so this is the second deviation.
The reason is a static reading of `dxgmms2.sys` 10.0.26100.9549.
Without the output flag, it takes such a flip as complete when the DDI returns.
The old surface would then go back to the program while it is still on the screen.
No measurement confirms this reading, because Windows did not send `FlipImmediateNoTearing` ([M985](../facts/display.md#m985)).

### What the driver tells Windows

The driver sets `VariableRefresh` in the answer to `DxgkDdiUpdateMonitorLinkInfo` when all of these conditions are true:

- The row of the display controller in `driver/kmd/dcn_caps.h` permits variable refresh in this flavour. Today, only the lab flavour has this permission.
- The driver controls the connector of the monitor (`ConnectorIsEnabled`).
- The WDDM level of the driver is 2.9 or higher.
- The EDID of the monitor gives a refresh range. A DisplayPort monitor must also support this function in its DPCD. `Bc250SinkSupportsVrr` in `driver/kmd/vrr_policy.h` makes this check.

The driver does not set `VirtualRefreshRateSupport`, and it leaves `MinimumVSyncFreq` of each target mode as Windows gave it.
A virtual refresh rate is a function of virtual display modes, and the driver does not have these.
An earlier version of the driver wrote a minimum rate without this support.
Then dxgkrnl refused each mode with status `0xC01E030A`, and the monitor had no mode.

## Alternatives

| Alternative | Why not |
|---|---|
| The rule of the reference for each flip | A program gets no variable refresh when Windows gives it `Duration` 0 ([M986](../facts/display.md#m986)) |
| An open range at all times | A desktop without a change sends no flip. The monitor falls to its lowest rate, and the hardware pointer moves at this rate |
| An open range for each flip of a full-screen program | A program with sync interval 1 can count vertical blanks as time. The reference gives it the rate of the mode. Linux also opens the range only when the user mode asks for it (`VRR_ENABLED`) |
| Virtual refresh rates | They need virtual display modes, which are a separate and much larger change |

## Consequences

- A full-screen program with sync interval 0 gets variable refresh in exclusive full screen, or when it permits tearing. The first game with this result is Rise of the Tomb Raider ([M988](../facts/display.md#m988)).
- A program with sync interval 1 and a borderless program without permitted tearing keep the rate of the mode. The Windows setting "Variable refresh rate" does not change this ([M985](../facts/display.md#m985)).
- When a program is faster than the highest rate, the frame ends at the shortest time. An immediate flip can then tear, as at a fixed rate.
- When a program is slower than the lowest rate, the monitor gets the old frame again. A flip in this repeated frame can tear. The benchmark of the game has such frames ([M988](../facts/display.md#m988)). Linux prevents this with `apply_below_the_range`. The driver does not have this function.
- Only a mode set arms the range or starts HDMI audio on an inherited picture. A start with a running picture of the wanted timing makes one mode set for lab VRR or HDMI audio (`InheritedPictureLacks`).
- When this mode set fails and the old mode is on the monitor, the picture stays as inherited, without variable refresh or HDMI audio. The driver then answers the request of Windows as without the mode set. After a mode set that the driver took back, it does not try again for this picture.
- When the driver cannot set the old mode again, the commit fails as with each other mode set, and the output is dark. The commit also fails when the monitor or the register access goes away.
- The release flavour does not arm the variable refresh range. It still performs that one mode set when an HDMI monitor needs audio. It arms the range when the row of the display controller in `driver/kmd/dcn_caps.h` is `PROVEN`.
- Examine this decision again when a document explains the largest `Duration`, or when Windows sends `FlipImmediateNoTearing`. Do so too when the driver supports virtual display modes.

## Contract sources

- DDI reference, `MicrosoftDocs/windows-driver-docs-ddi` at `7515063cea4c`:
  - `ns-d3dkmddi-_dxgkarg_setvidpnsourceaddresswithmultiplaneoverlay3.md`, field `Duration`
  - `ns-d3dkmddi-_dxgk_plane_specific_input_flags.md`, field `FlipImmediateNoTearing`
  - `ns-d3dkmddi-_dxgk_plane_specific_output_flags.md`, field `HsyncInterruptCompletion`
  - `ns-d3dkmddi-_dxgk_display_drivercaps_extension.md`, fields `VirtualModeSupport` and `VirtualRefreshRateSupport`
  - `ns-d3dkmdt-_d3dkmdt_vidpn_target_mode.md`, field `MinimumVSyncFreq`
- WDK 10.0.26100, `shared/d3dkmddi.h`: `FlipImmediateNoTearing` (line 6297), `HsyncInterruptCompletion` (line 6316), the name of the largest `Duration` (line 6478) and `Duration` (line 6551).
- Linux 7.3, for the registers: `optc1_set_drr` in `dcn10_optc.c` and `optc2_setup_manual_trigger` in `dcn20_optc.c`.
- Linux 7.3, for the rules: `apply_below_the_range` in `freesync.c`, and the text about `VRR_ENABLED` in `drm_connector.c`.
- Measurements: [variable refresh on an LG FHD monitor](../../evidence/windows/2026-12-23-variable-refresh-lg-fhd/README.md).
