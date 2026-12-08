# DCN201 mode planner

PROVENANCE: Linux AMD Display Core, MIT, revision `7d0a66e4bb9081d75c82ec4957c50034cb0ea449`.

The [pinned AMD Display Core sources](https://github.com/torvalds/linux/tree/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/gpu/drm/amd/display/dc)
contain the original contracts listed below.

`reference/manifest.json` records the original paths and SHA-256 values. Run
`python tools/import/extract_dml201.py --check` to verify the originals and generated files.
The numerical sources remain unchanged. Two platform adaptations are generated:
portable variadic logging macros, and a NaN result for the math helpers' zero-divisor assertion.
The planner rejects non-finite outputs. Other AMD assertions record a failure in the caller's workspace.

`Bc250Dml201Plan` admits one progressive, full-size linear RGB8 plane with physical addressing and no DCC.
It has no MMIO, allocation, firmware call or global mutable state. The caller supplies an aligned heap
workspace and protects floating-point state. A successful plan does not prove a hardware mode change.
The caller must program clocks, watermarks, RQ/DLG/TTU and OTG sync before unblanking.

## Inputs and their origin

- Timing, pixel clock and output type come from the selected target mode and detected link.
- Pitch is the scanout allocation's pitch in pixels, not bytes. The plane uses 32 storage bits per pixel,
  or 64 bits with the 64-bit source format (see below).
- DCHUB reference clock comes from the firmware crystal, `REFCLK_CNTL` and
  `DCHUBBUB_GLOBAL_TIMER_CNTL`. AMD accepts an enabled global timer and a 40-60 MHz result.
- Dentist VCO comes from `CLK4_CLK_PLL_REQ.FbMult_int`, multiplied by 100000 kHz.
  The planner requires this input. It does not silently substitute the upstream 3 GHz fallback.
- DCN201 IP limits and SoC clock/latency bounds come from `dcn201_resource.c`.
  `BboxDefaults=1` records this origin. They are not measurements of the current hardware.
  The single-plane entry changes the available DPP/OTG count to one. The group
  entry permits one DPP per supplied plane and one OTG for the whole group.
  It does not change the numerical algorithms.

Native Linux selects DML20 for DCN201. Its DCN201 clock manager does not use the `pp_smu` argument or
refresh this bounding box from SMU clock tables. It programs DISPCLK/DPPCLK through dentist and
caches the requested DCF/SOC/DRAM values. Those cached values are not hardware readback.
The DCN201 DPP DTO callback is a no-op because firmware manages that block.
The KMD must establish its actual operating clock contract before applying a computed plan.
C-state is disabled, matching the explicit DCN201 branch in `dcn20_calculate_dlg_params`.

## Source references

All paths below are under `drivers/gpu/drm/amd/display/dc/` in the pinned revision.

| Contract | Source |
| --- | --- |
| DCN201 IP and SoC bounds | `resource/dcn201/dcn201_resource.c:76-233` |
| DCN201 uses DML20 | `dml/display_mode_lib.c:44-49,102-104` |
| Native clock sources and programming | `clk_mgr/dcn201/dcn201_clk_mgr.c:84-217` |
| Crystal and DCHUB reference | `hwss/dcn201/dcn201_hwseq.c:239-255`, `hubbub/dcn20/dcn20_hubbub.c:560-589` |
| Pipe input mapping | `dml/dcn20/dcn20_fpu.c:1314-1727` |
| Watermarks, then sync and RQ/DLG/TTU | `dml/dcn20/dcn20_fpu.c:1140-1246,1730-1844` |

The isolated host test covers admitted modes, reference-clock changes, bounds and unsupported plans.
It verifies timing-dependent register values so that inherited DLG values cannot stand in for a new calculation.
It does not test register programming, memory-service latency, clock transitions or display output.

The same runner uses explicit clang-cl 23.1.4 and also runs `dml201_mpo_test.c`.
That separate host experiment supplies two synthetic RGB pipes to the original
numerical code. It verifies shared versus separate timing and insufficient DPP/OTG
counts. It is separate from the public adapter test, `dml201_group_test.c`.
The latter binds actual scaler preparation to `Bc250Dml201PlanGroup`. That
entry keeps per-plane RQ/DLG/TTU and shared watermarks together. It supports
one or two unsplit linear RGB32 or NV12 planes and an 8-bpc RGB output.
Its geometry uses the same quantized ratios and final taps as the scaler plan.
Format admission, cursor placement, the hardware clock/service contract and
complete MPO transactions remain the caller's responsibility. Cursors are
budgeted on each RGB pipe and disabled on each video pipe as in AMD's population
function. No hardware or
capability admission follows from this numerical result.

NV12 uses the separate component fields in `dcn20_fpu.c:1615-1694`. The
chroma-pitch unit follows `amdgpu_dm/amdgpu_dm_plane.c:889-890`, relative to
`drivers/gpu/drm/amd/display/`: framebuffer byte pitch divided by component
bytes per pixel. For NV12 this is a two-byte UV sample. The adapter verifies
even surface dimensions and separate 256-byte row alignment before numerical
evaluation. It retains original source extents and actual prepared component
viewports, quantized ratios and taps. Subsampled chroma enables scaling even
when luma is 1:1. The numerical AMD files remain unchanged.

`dml201_nv12_test.c` includes the real adapter for mapping controls and tests
the public group entry with real scaler preparation. It does not establish
NV12 surface addresses, chroma siting, CSC correctness or hardware admission.
See the [MPO requirements](../../../docs/design/multiplane-overlay-requirements.md)
for results and the remaining integration work.

The single-pipe entry `Bc250Dml201Plan` has a source format input. Zero is the 32-bit format (`dm_444_32`),
which is the only format the entry had before. The 64-bit format (`dm_444_64`) is the mapping of
`dcn20_fpu.c:1699-1704` for the four 16-bit-per-channel surface formats, fixed and floating point.
The pitch of a 64-bit row is a multiple of 32 pixels, which is one 256-byte block.
The group entry refuses the 64-bit format, because each of its planes names its own storage.
`dml201_fp16_test.c` compares the two plans at four timings and holds their values.
It does not establish a 64-bit surface format, a colour pipeline or a hardware admission.
See the [FP16 scan-out design](../../../docs/design/fp16-scanout.md) for the use of this input.

## Hardware application

`bc250_dcn201_pipe.c` imports the DCN201 hardware hooks through `extract_dcn201_pipe.py`.
`reference/pipe/manifest.json` pins the originals. The extractor also emits register lists through
`tools/regcalc`. `pipe_registers_readonly.json` separates status and clock-source reads from writes.

The original modeset entry uses HUBP0, DPP0, MPC0, OPP0, OTG0 and DIG0. It verifies all field ranges before
the first write. The caller blanks and drains the plane, serializes the full mode change, and supplies
the ATOM crystal clock. A failed write requires a full replay of the previous plan.
The wrapper preserves the first I/O error and restores the FIFO override even after a clock error.
All polls consume the caller's bounded stall budget.

The following adaptations are explicit:

- Output array selectors are fixed to OTG/OPP zero. HUBP-local registers can
  select slice zero or one through `pipe_hubp_remap.inc`. The generator resolves
  each name through regcalc and verifies that the field masks match. No register
  stride is assumed and no global/output register is remapped.
- DCN201 omits VM-only NOM0-3 and cursor1. An absent field accepts only a zero payload.
- The wrapper rejects a power-gated HUBP instead of treating its skipped drain wait as success.
- The wrapper has no 3 GHz or 600 MHz fallback when a clock-source read is invalid.
- It disables stutter to match the computed plan, which has no C-state admission.
- Only RGB8 video and black output are exposed. Other imported test-pattern branches have no public entry point.

`Bc250Dcn201GroupProgramBlanked` programs separate RQ/DLG/TTU plans for unique
HUBP0/HUBP1 selections and then writes the shared watermarks once. It verifies
the complete group before MMIO. Both physical HUBPs must be powered, blanked
and drained, including when the new group contains only one active plane.
Read-back DISP/DPP clocks must satisfy every plane. This entry changes no
clocks and does not establish the DCF/SOC/DRAM service contract. The caller
owns that contract, the stopped/locked OTG and replay after an attempted-write
failure. The function does not unblank, trigger or release a lock. It is a
setup/recovery building block, not the live independent-plane update path.

| Hardware contract | Source |
| --- | --- |
| HUBP blank and drain | `hubp/dcn10/dcn10_hubp.c:41-68` |
| DCN201 RQ, DLG and TTU hooks | `hubp/dcn201/dcn201_hubp.c:66-110`, `hubp/dcn20/dcn20_hubp.c:246-295` |
| DCN201 watermark programming | `hubbub/dcn201/dcn201_hubbub.c:53-75` |
| Dentist divider transitions and FIFO workaround | `clk_mgr/dcn20/dcn20_clk_mgr.c:73-213` |
| No DPP DTO write on DCN201 | `dccg/dcn201/dcn201_dccg.c:46-55` |
| MPC flow count, OPP clock and black output order | `hwss/dcn20/dcn20_hwseq.c:777-797,922-966` |
| DCN201 MPC and OPP hooks | `dcn201/dcn201_mpc.c:42-60`, `dcn201/dcn201_opp.c:42-57` |
| Stream attributes before link enable and unblank | `link/link_dpms.c:2506-2650` |
| OTG and DIG front/back routing | `dio/dcn10/dcn10_stream_encoder.c:1489-1496`, `dio/dcn10/dcn10_link_encoder.c:1344-1363` |

`run_dcn201_pipe.ps1` links the real display accessors and tests the generated allowlist.
It verifies exact timing-dependent values, both special dentist transitions, and injected MMIO failures.
Mock MMIO proves sequencing and error handling. It does not prove physical clocks or a visible image.
