<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# SetTimingsFromVidPn and the connection change queue

Status: implemented for lab witness, 2026-12-08. Branch `t39/set-timings-from-vidpn`. Steps 1 to 5 of the
order below are in the tree and pass their host tests. No lab run has happened yet. The DCN 2.01 display IP
row marks `SetTimings` as `WITNESS` (`driver/kmd/dcn_caps.h`), so the three table entries are wired in the lab
flavour only until a lab run promotes the row to `PROVEN`.

The marks after a statement give its source:

- *Source.* Read in this tree.
- *Contract.* Read in a WDK 10.0.26100 header or in a Microsoft page under `ref/`.
- *Binary.* Read in `dxgkrnl.sys` 26100.9974 of the development PC. This is not the file of the lab unit.
- *Inferred.* A conclusion from the other marks, not read and not measured.

## Why

HLK job 600982b2, "Check Driver SetTimings Support", says that the DDI is optional for WDDM 2.2 and
required from WDDM 2.3. *Contract.* The default level of the driver is 2.9 (`wddm_level.h`). The release
table of `WddmBuildTable` has no `DxgkDdiSetTimingsFromVidPn` while the DCN 2.01 row is `WITNESS`. *Source.*
The job thus fails on the release candidate of today. *Inferred.*

## The contract in short

### The entries that belong together

| Entry | Kind | IRQL | Threading class |
|---|---|---|---|
| `DxgkDdiSetTimingsFromVidPn` | driver DDI, replaces `DxgkDdiCommitVidPn` | `PASSIVE_LEVEL` | Level Two |
| `DxgkDdiDisplayDetectControl` | driver DDI | `PASSIVE_LEVEL` | Level One, child I/O |
| `DxgkDdiQueryConnectionChange` | driver DDI | `PASSIVE_LEVEL` | Level One, child I/O |
| `DxgkCbIndicateConnectorChange` | callback of `DXGKRNL_INTERFACE` | at most `DISPATCH_LEVEL` | not applicable |

*Contract* for the four rows: `d3dkmddi.h` 8322, 9221-9418, and the two threading pages. The callback
replaces `DxgkCbIndicateChildStatus` for the report of a connection. `DxgkDdiQueryChildStatus` stays, because
the boot sequence still calls it for each child (`automatic-display-switch.md`, step 11). *Contract.*

dxgkrnl uses the two connection entries as a pair. If one of them is `NULL`, dxgkrnl turns off its
connection change model, logs code point 0x3d82 and continues the start. Without that model it needs
`DxgkDdiQueryChildStatus`, or the start fails with 0xC0000059. *Binary* (`DpiFdoStartAdapter`).

### How dxgkrnl selects the model

There is no capability bit. `DXGADAPTER::DriverSupportSetTimingsFromVidPn` is true when all of these hold.
*Binary.*

- The reported WDDM level is 0x2200 or higher.
- `DRIVER_INITIALIZATION_DATA.Version` is 0x7007 or higher.
- The `DxgkDdiSetTimingsFromVidPn` pointer is not `NULL`.
- The adapter renders, or the `DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3` pointer is not `NULL`.

`UsingSetTimingsFromVidPn` adds one flag of unknown source. When the result is true,
`VIDPN_MGR::SetTimingsFromVidPn` calls the new DDI. Otherwise it calls `CommitVidPnOnAdapter`, which calls
`DxgkDdiCommitVidPn`. `VIDPN_MGR::CommitVidPn` has no other caller. *Binary.* With the new DDI,
`CommitVidPn` may be `NULL` (`CreateDisplayCore`). *Binary.*

The selection is a decision of each start, because the level is a decision of each start
(`WddmVersionCap`, `wddm_level.h`). The table is fixed at `DriverEntry`. *Source.* The driver thus carries
both entries, and the start decides which one dxgkrnl calls. *Inferred.*

The model needs none of the other target entries of WDDM 2.2. *Binary.*

- `CreateDisplayCore` puts a function that returns `STATUS_NOT_SUPPORTED` in place of a `NULL`
  `DxgkDdiSetTargetGamma`, `DxgkDdiSetTargetContentType` or `DxgkDdiSetTargetAnalogCopyProtection`.
- The wrapper of `DxgkDdiSetTargetAdjustedColorimetry` returns `STATUS_NOT_SUPPORTED` when the pointer is
  `NULL`.
- The only check that names them with `DxgkDdiSetTimingsFromVidPn` is for an adapter without display:
  there, every display entry must be `NULL`, or the start fails with 0xC0000059.
- `DXGADAPTER::Initialize` turns on the target path properties when `DxgkDdiSetTargetGamma` is present
  or `DxgkDdiUpdateActiveVidPnPresentPath` is `NULL`. The table keeps
  `DxgkDdiUpdateActiveVidPnPresentPath` (*Source*), so without `DxgkDdiSetTargetGamma` these properties
  keep the route of today. *Inferred.*

### What the HLK job reads

The job page names no interface. `D3DKMT_ADAPTERTYPE.SupportSetTimingsFromVidPn` is the public flag of
WDDM 2.3. *Contract.* `DXGADAPTER::Initialize` stores the result of `DriverSupportSetTimingsFromVidPn` in a
byte of the adapter type. *Binary.* The job thus reads bit 0x200 of `KMTQAITYPE_ADAPTERTYPE`. *Inferred.*

### What dxgkrnl checks after each call

`VIDPN_MGR::CheckDdiSetTimingsViolationOnPathInfo` reads each path after a successful return. *Binary.*

- The target, the colour space, the wire format and the input flags must be unchanged.
- The output flags must be 0 or 1. Only `RecheckMPO` is defined.
- `TargetState.ConnectionChangeId` must not be 0.
- The status must be 12, 13 or 14, which are the three `LinkConfiguration` values.
- A path with `DXGK_PATH_UPDATE_REMOVED` must report 14, `LinkConfigurationSucceeded`.
- The reserved bits must be 0. A violation of this rule is only logged.

A violation makes dxgkrnl restore the input, force `LinkConfigurationFailed` and record 0xC0000183 for
the source. A reported 13 records 0xC000013E. *Binary.* A scan of the path builder found no store to
`TargetState` before the call. The driver thus fills it on every path of every call. *Inferred.*

For a driver with `CommitVidPn`, dxgkrnl fills the same fields itself. *Binary* (`CommitVidPnOnAdapter`).

- Each path gets a new identifier from a global counter. A path that succeeded gets status 14.
- A changed path gets `TIMING_CHANGE`, `SYNC_LOSS` and `MULTI_FRAME`.
- An unchanged path gets the three `NONE` values (255).

### The visibility after the call

After the DDI, dxgkrnl reads one byte of each target. If the byte is set and the status is not 14, or the
glitch cause is not 255, it calls `SetVidPnSourceVisibility` with `FALSE`. The path builder copies the same
byte into the `PreserveInherited` input flag. *Binary.* The byte is thus the preserve request.
*Inferred.* A preserved path must thus report a write-free success as 14 and cause 255, and must report
any write as a glitch. *Inferred.*

The adapter never reports 12, `LinkConfigurationStarted`. Each request completes inside the call.
dxgkrnl has a timeout path for a link that stays at 12 (`HandleLinkTrainingTimeout`). *Binary* for the
path, *Inferred* for the rule.

dxgkrnl still calls `DxgkDdiSetVidPnSourceVisibility` with this model. The callers include
`VIDPN_MGR::SetTimingsFromVidPn`, `PresentCddPrimary` and `UpdateTargetLinkTrainingStatus`. *Binary.*

### Which change arrives as MODIFIED

The path builder, `VIDPN_MGR::BuildSetTimingsPathInfoFromClientVidPn`, runs in
`VIDPN_MGR::SetTimingsFromVidPn` before the DDI. It compares the old path and the new path with
`IsVidPnPathModeMatch`. *Binary.*

- The function compares the rotation, one more path field, the target mode and the source mode.
- The source mode equality compares the type and the eight words of the graphics format. These words
  include the stride and `PixelFormat`.
- A difference writes `DXGK_PATH_UPDATE_MODIFIED`. The value is `ADDED` when a status that dxgkrnl keeps
  for the target is 13.

A change of the source format alone, at the same timing, thus arrives as `MODIFIED`. *Binary.* The adapter
treats `ADDED` and `MODIFIED` the same. If the OS changes the source mode at all for an FP16 switch is not
known. It can also flip another format through the multiplane overlay entry. *Inferred.*

### What else changes with the model

- **Target modes.** With the model, the target mode set keeps the whole `WireFormatAndPreference` word of
  an offered mode. Without it, dxgkrnl keeps only the two preference bits. *Binary* (`AddModeImpl`). The
  driver offers RGB at 8 bits a component in both offer functions. *Source* (`driver/kmd/display.c`). The
  wire format of each path is thus RGB 8, and the adapter must not change it. *Inferred.*
- **Primary and presentation.** The model also changes the CDD primary, the display state synchronization
  and the creation of a physical monitor. *Binary* (`UsingDelayCreateCddAllocation`,
  `DxgkpDelayPresentCddPrimary`, `PresentCddShadowBuffer`, `IsLegacyDisplayStateSynchronization`,
  `_HandleCreatePhysicalMonitor`). The effect on the order of the start is not read. *Inferred.*

### The queue contract

- `DxgkDdiQueryConnectionChange` copies the oldest change, by the lowest identifier. It returns
  `STATUS_SUCCESS`, or `STATUS_ALREADY_COMPLETE` (0xFF) when no change is left. *Contract.*
- dxgkrnl calls it again after a success, and 0xFF stops the calls. It accepts statuses 8 and 10, the three
  `TargetStatus` values and the three `LinkConfiguration` values. Status 9 gives 0xC000000D. *Binary*
  (`DxgkQueryConnectionChanges`) for the exit, one jump back and the statuses. *Inferred* for a loop over
  all changes.
- The identifier is unique on the adapter and increases with each change. *Contract.*
- `MonitorStatusUnknown` (9) is for analog targets only. *Contract.*
- An unchanged target state in `TargetState` is a copy of the last state, with the same identifier. A
  changed state is a copy of the queued change. *Contract.*
- `ConnectionStatusChanges` is set for `TargetStatus` and `MonitorStatus` changes. It is not set for
  `LinkConfiguration` changes. *Contract.*
- The DDI returns success unless a parameter is wrong or the request cannot be processed. A path that the
  driver cannot set gets its status in the output fields. *Contract.*

### Detection control

- `DXGK_DDCT_ENABLEHPD` enables reports and indicates the pending ones before the call returns. On the
  POST adapter, the firmware display must be in that set. *Contract.*
- `DXGK_DDCT_DISABLEHPD` stops new reports. A report already in progress can still arrive. *Contract.*
- `DXGK_DDCT_POLLONE` and `DXGK_DDCT_POLLALL` start a poll and return without a wait. With HPD off, the
  driver can fail them with `STATUS_INVALID_PARAMETER`. *Contract.*
- dxgkrnl calls `ENABLEHPD` for all targets in `DpiFdoStartAdapter`. It also calls the entry from the stop
  and from the two child invalidation paths. *Binary.*

## The display path of today

### The start and its routes

`Bc250StartDevice` calls `ConnectorStart` (`driver/kmd/pnp.c`, `driver/kmd/connector.c`). *Source.*

| Route | Condition | What the start does |
|---|---|---|
| Display-only | `FullWddm` is false | Nothing. The display-only table has none of the new entries |
| No firmware display | `BC250_DISPLAY_START_NO_POST` | No write, no arm. The child is polled and has no monitor |
| Static inherited | `ConnectorNeedsInherited` is true | `ConnectorStartInherited` keeps the firmware tuple and sets `InheritedFixed`. No write, no HPD |
| Kept stream | the connector start fails and `ConnectorRefusalKeepsDisplay` is true | The refusal disarms HPD. `InheritedFixed` stays clear. The firmware stream stays on the wire (`pnp.c`) |
| Connector | all prerequisites | `ConnectorLinkPrepare`, the HPD arm, the first snapshot. No pipe write |

*Source* for the table.

On the connector route the connector owns the pipe from the start. *Source* (`driver/kmd/connector_link.c`):

- `ConnectorLinkPrepare` reads the live OTG timing. It checks it against the start signal and the POST
  surface, and makes a complete plan for it.
- It then marks the link active, with the firmware timing as the current timing. It writes no pipe
  register, so the firmware stream stays on the wire.
- The start then holds the source invisible (`StartDisplayBlankConfirm` in `driver/kmd/pnp.c`).

The first commit thus changes a link that the connector already owns. *Inferred.*

### What `CommitVidPn` does on each route

`Bc250CommitVidPn` (`driver/kmd/display.c`) calls `CommitVidPnCore`. *Source.*

- A power transition without a link to power on returns success with no write. A power-on with a
  connected sink and the link off goes on to the connector commit (BD-195).
- The static route goes to `DisplayInheritedVidPn`. It accepts only the inherited tuple.
- The connector route goes to `ConnectorVidPn` and then `ConnectorLinkCommit`
  (`driver/kmd/connector_link.c`). A commit with the timing of the active link returns success with no
  write. A new timing runs `Plan` and `Apply`. A failed `Apply` replays the previous mode.
- That test compares every timing field exactly (`Bc250TargetTimingEqual`). The offered list gets the
  firmware timing only when no EDID timing has the same geometry and a pixel clock within 0.5 % of the
  firmware pixel clock (`InheritedTarget`). The firmware timing has the measured pixel clock. *Source.* A first commit of the
  EDID timing can thus run `Apply` on the timing that is already on the wire. *Inferred.*
- The kept stream goes to the general branch. It accepts a source size of the mode list in an admitted
  format. `ModesetCommit` (`driver/kmd/modeset.c`) writes the scaler only. The timing on the wire does not
  change.

### The other display entries

- `Bc250SetVidPnSourceVisibility` takes `Connector.Operation` and calls `DcnSetSourceVisibility`. An OS
  `TRUE` is the only release of the start hold (BD-179). *Source.*
- `Bc250UpdateActiveVidPnPresentPath` accepts identity scaling and a rotation on the connector route. On
  the static route it calls `ModesetCommit` for a pinned scaling. *Source.*
- `Bc250QueryChildRelations` reports one child, `BC250_CHILD_UID`. The HPD awareness comes from
  `Bc250ChildHpd`. *Source.*
- `Bc250QueryChildStatus` answers `ConnectorChildConnected`. *Source.*

### How a hot plug reaches dxgkrnl

*Source* for each step, all in `driver/kmd/connector.c`:

1. The interrupt sets `Pending` and queues the DPC.
2. `ConnectorDpc` queues `ConnectorWorker` as a work item.
3. The worker waits for the debounce, then disables the link with `ConnectorLinkDisable`.
4. The worker publishes an empty snapshot and calls `Indicate` with `FALSE`.
5. With HPD high, the worker runs the sink discovery and `ConnectorLinkPrepare`.
6. The worker publishes the new snapshot and calls `Indicate` with `TRUE`.
7. `Indicate` calls `DxgkCbIndicateChildStatus` without a lock.

### The host tests of this path

| Runner in `driver/kmd/test` | What it holds |
|---|---|
| `run_display_timing.ps1` | `CommitVidPnCore`, the inherited route, `ModesetCommit`, `ConnectorNeedsInherited` |
| `run_display_visibility.ps1` | `SetVisibilityCore` and the DCN visibility functions |
| `run_connector_link.ps1` | `ConnectorLinkCommit`, `Plan`, `Apply`, the rollback |
| `run_connector_replug.ps1` | `ConnectorDpc`, `ConnectorReplug`, the disable decision |
| `run_connector_resume.ps1`, `run_start_record.ps1`, `run_start_health.ps1` | the start and the resume |
| `run_wddm_level.ps1` | the level of the start |

*Source.* The runners copy function bodies by their signature text. A renamed function breaks the runner.
*Source.*

## The design

### Two models on one binary

The table carries `CommitVidPn` and, when enabled by the display IP row and reported level, the three new
entries. dxgkrnl selects one model for each start. *Inferred.*

- `dcn_caps.h` carries a `SetTimings` state on each display IP row: `NONE`, `WITNESS` or `PROVEN`. *Source.*
- `WddmBuildTable` fills the three entries at reported level 2.2 or higher when a row is `PROVEN`, or in the
  lab flavour only while a row is `WITNESS`. *Source.*
- `Bc250StartDevice` reads the PCI identity before `WddmLevelStart`. A start whose display IP row is `NONE`
  caps its reported WDDM level at 2.1 (`BC250_WDDM_CLAMP_DISPLAY_IP`). A start with no display IP row (`NULL`)
  is not capped. *Source.*
- The driver latches the model of the start when the first `ENABLEHPD` or `QueryConnectionChange` arrives. The
  latch is clear at each start. *Source.*
- `Indicate` reads the latch. With the latch set, it queues a change and calls
  `DxgkCbIndicateConnectorChange`. With the latch clear, it calls `DxgkCbIndicateChildStatus` as today.
- The notifier calls `DxgkCbIndicateConnectorChange` only when dxgkrnl gave that pointer. Otherwise the
  change stays in the queue until the next `POLLALL`.
- `CommitVidPn` stays unchanged for levels 2.0 and 2.1. `SetTimingsFromVidPn` adapts the same
  `DisplayPathCommit` interface (`driver/kmd/display_path.h`). *Source.*

`ConnectorStart` arms HPD inside `DxgkDdiStartDevice`. dxgkrnl sends `ENABLEHPD` later in
`DpiFdoStartAdapter`. *Source* for the arm, *Inferred* for the order. A hot plug in that window finds the
latch clear, so `Indicate` calls `DxgkCbIndicateChildStatus` and ignores a failure status. `ENABLEHPD`
then queues the present state from the snapshot. A change in the window is thus not lost with either
model. *Inferred.*

`WddmVersionCap 0x2100` then stays a fallback on the same files. At 2.1 dxgkrnl calls `CommitVidPn`.
*Inferred.*

### Module layout

| File | Content | Kernel calls |
|---|---|---|
| `driver/kmd/connection_change.h` | the queue: ring, identifier, duplicate rule, overflow rule, last state of each target | none |
| `driver/kmd/connection_change.c` | the lock, the model latch, the notifier, the detection control and query entries | yes |
| `driver/kmd/set_timings.h` | the decision of one path: request, target state, glitch values, output flags | none |
| `driver/kmd/set_timings.c` | the DDI adapter: the path walk, the VidPN reads, the call to the commit interface | yes |
| `driver/kmd/wddm.c` | three table members (by display IP row and flavour), traced wrappers, reserved-member exemptions, display-IP cap in `WddmLevelStart` | yes |
| `driver/kmd/dcn_caps.h` | `BC250_DCN_SET_TIMINGS` (`NONE`/`WITNESS`/`PROVEN`) on each display IP row | none |
| `driver/kmd/wddm_level.h` | `BC250_WDDM_CLAMP_DISPLAY_IP` and `Bc250WddmLevelCap` | none |
| `driver/kmd/connector.c` | `Indicate` calls the notifier, plus `ConnectorPollHpd` and `ConnectorSnapshotLinkType` | yes |
| `driver/kmd/pnp.c` | the identifier seed in `AddDevice`, the latch reset in the start, PCI identity read before `WddmLevelStart` | yes |

The two headers take target identifiers and statuses as data. They have no BC-250 constant and no DCN
constant. The one target of the BC-250 stays in `connector.c`, behind the board identification of today.
*Inferred.*

### The DDI adapter

The adapter reads `pResultsFlags` and the `PathCount` structures of `pSetTimingPathInfo`. The header says
"array of pointers" in a comment, but the type is an array of structures. *Contract.* The adapter
handles each path in four steps.

1. It refuses a target that the driver did not report, with `STATUS_INVALID_PARAMETER`.
2. It maps the path flags, wire format and colour space into one `BC250_PATH_INPUT` record and passes the
   functional VidPN handle (`hFunctionalVidPn`) to `DisplayPathCommit`. The adapter decodes no mode itself.
   `DisplayPathCommit` reads the pinned modes of the VidPN handle. *Source.*
3. It maps the `BC250_PATH_RESULT` (`Outcome`, `Picture`, `PlanesChanged`, `SinkChanged`) into a
   `WDDM_TIMING_OUTCOME` record:
   - `BC250_PATH_INCOMPLETE` maps to status 13 (`LinkConfigurationFailed`) with the glitch of the change, and
     the adapter forgets its cached active state for the path so the next call does not rely on stale state.
   - `BC250_PATH_UNCHANGED` with `BC250_PICTURE_OFF` on an active path request maps to refused (status 13).
   - An added or modified path with `Active 1` sets `BC250_PATH_BLANK_UNTIL_PLANE` so the display stays black
     until the OS associates a plane. An added or modified path with `Active 0` records the modes and drives
     no signal (`BC250_PICTURE_OFF`).
4. It writes `TargetState`, the glitch values, `RecheckMPO` and `ConnectionStatusChanges` from the outcome
   record.

The DDI returns success when the parameters are valid. A refused or failed path reports 13. *Contract.*
The C build has no enumerators of the new types, so `set_timings.h` defines its own named values.
*Contract* (`d3dkmddi.h` 9100-9154).

### The mapping of the path fields

| Field | Connector route | Static route | Kept stream | No firmware display |
|---|---|---|---|---|
| `ADDED`, `MODIFIED` | request "set" with the pinned source and target modes | the inherited tuple only, else 13 | request "set": a size of the mode list, scaler only, the firmware timing only, else 13 | 13 |
| `UNMODIFIED` | no request unless `Active` changed | the same | the same | the same |
| `REMOVED` | request "detach" | no write, source not active | no write, source not active | no write |
| `Active` from 1 to 0 | request "power off" | request "power off", no write | request "power off", no write | not applicable |
| `Active` from 0 to 1 | request "power on" | request "power on", no write | request "power on", no write | not applicable |
| `PreserveInherited` | request "keep" for the adopted firmware timing | the normal first call | request "keep": no write at the firmware size, else a scaler write with a glitch | not applicable |
| `IgnoreConnectivity` | no analog target, 13 with no sink | ignored | ignored | 13 |
| `SyncLockGroup`, `SyncLockStyle` | ignored, one target | ignored | ignored | ignored |
| wire format, colour space | inputs of the request | must equal the firmware output, else 13 | must equal the firmware output, else 13 | 13 |

*Inferred* for the table. The power requests keep the behaviour of today: a power-off writes nothing, and
the DP audio endpoint follows the path power (`DpAudioPathPower`). *Source.*

The outputs come from the outcome record. *Inferred.*

- `TargetState`. Each path with a request queues a new link change, also when the commit writes nothing.
  A request is `ADDED`, `MODIFIED`, `REMOVED`, a change of `Active` or `PreserveInherited`. The field gets
  a copy of the new change. An `UNMODIFIED` path with no change of `Active` gets a copy of the last link
  change. *Contract* for the rule: "Any update to an active path requires that a LinkConfiguration*
  change be reported" (`d3dkmddi.md`, `ConnectionStatusChanges`). dxgkrnl itself gives a new identifier
  to each path of a call for a driver with `CommitVidPn`. *Binary.*
- The glitch values. An outcome with no write gives 255, 255 and 255. An outcome with a write gives the
  values that the commit interface returns. If it returns none, the path gets `TIMING_CHANGE`,
  `SYNC_LOSS` and `MULTI_FRAME`, which dxgkrnl itself gives a changed path of a `CommitVidPn` driver
  (*Binary*). A detach or a power-off with a write gets `BLACK_CONTENT` and `INDEFINITE`. A failed write
  gets `DRIVER_ERROR`.
- `RecheckMPO`. It is 1 only when the outcome says that the plane capabilities of the source changed.
- `ConnectionStatusChanges`. It is 1 only when the commit saw a sink change and queued a monitor change.

### The connection change queue

**Owner.** Each adapter owns one queue in `BC250_DEVICE`. The queue is generic. It holds no hardware state.

**Lock.** One `KSPIN_LOCK` protects the ring, the counter and the last states. It is a leaf lock. The code
takes it after `StartHealth` and after `Connector.Operation`, and never holds it across a callback.
`DxgkCbIndicateConnectorChange` runs after the release, as `Indicate` does today. *Inferred.*

**IRQL.** An append runs at `DISPATCH_LEVEL` or lower, so that a later DPC can be a producer. The
query and the detection control run at `PASSIVE_LEVEL`. *Contract.*

**Identifier.** One 64-bit counter of the adapter gives each change its identifier, under the lock.
*Inferred.*

- `AddDevice` seeds the counter from `KeQueryInterruptTime`. A second instance of the driver in the same
  boot thus starts above the identifiers of the first one.
- A stop, a start and a reset do not set the counter back.
- Monitor changes and link changes take their identifiers from the same counter.

**Start.** Each start empties the ring, clears the latch and the reporting flag, and sets the last reported
state of each target to "none". The counter keeps its value. The first `ENABLEHPD` of the new start thus
queues the monitor again, also when the monitor did not change. *Inferred.*

**What goes into the queue.**

| Producer | Change | Notification |
|---|---|---|
| `ENABLEHPD` at the start, static route or kept stream | `MonitorStatusConnected` for the firmware display | callback before the return |
| `ENABLEHPD` at the start, connector route | `MonitorStatusConnected` when the snapshot has a sink | callback before the return |
| `ENABLEHPD`, no firmware display | nothing | none |
| hot plug, the worker | `MonitorStatusDisconnected`, then `MonitorStatusConnected` | callback after each append |
| `SetTimingsFromVidPn` | `LinkConfigurationSucceeded` or `LinkConfigurationFailed` | none |

*Inferred* for the table, from the contract rows above. A monitor change that equals the last reported
monitor state of the target is not queued. Two disconnected states are equal for all link types. The queue
never holds status 9. It has no producer of `TargetStatus` values, because the driver reports fixed
targets. A display core with targets that come and go adds that producer. `MonitorConnect.LinkTargetType`
comes from the sink kind of the snapshot. *Inferred.*

**The query.** It copies the oldest change and removes it, or it returns 0xFF. *Contract.*

**Overflow.** The table has 16 targets, and the ring has two entries for each target. When the ring is full,
the oldest link change is removed first, because `TargetState` already returned it. If no link change is in
the ring, the new monitor change is refused and counted, and the queue forgets the last monitor state of
that target. The next `ENABLEHPD`, `POLLALL` or hot plug report then queues the current state again. A new
link change with no room keeps its identifier as the last link change of the target, for `TargetState`.
*Inferred.*

### Detection control

- `ENABLEHPD` sets the latch and the reporting flag. It queues the state of each target as in the table
  above. It does not arm the HPD hardware, because `ConnectorStart` arms it today.
- `DISABLEHPD` clears the reporting flag. The worker continues to disable the link at an unplug. Changes
  go into the queue, but no callback runs.
- `POLLONE` and `POLLALL` return `STATUS_INVALID_PARAMETER` with the reporting flag clear. On the connector
  route they read the HPD sense with no write. A sense that differs from the snapshot sets `Pending` and
  queues the DPC. On the other routes they do nothing.

*Inferred* for the list.

### What happens to `CommitVidPn` and the child entries

- `DxgkDdiCommitVidPn` stays in the table for levels 2.0 and 2.1. It becomes a thin adapter over the
  commit interface. It maps the outcome record to the status codes of today.
- `DxgkDdiQueryChildRelations` and `DxgkDdiQueryChildStatus` do not change. They read
  `ConnectorChildConnected`, which is also the source of the monitor changes.
- `DxgkCbIndicateChildStatus` runs only with the latch clear.
- `DxgkDdiSetVidPnSourceVisibility` and `DxgkDdiUpdateActiveVidPnPresentPath` do not change.

*Inferred* for the list.

### What the adapter needs from the commit interface

The lane `t39/fp16-scanout` owns the commit interface. Its design page has no interface section yet.
*Source.* The adapter needs these items. *Inferred.*

1. **Input.** One request a path: the target, the source, the kind ("set", "keep", "detach", "power on",
   "power off"), the source mode with size, stride and format, the target timing, the scaling, the
   rotation, the wire format and the colour space.
2. **Output.** An outcome record, not only an `NTSTATUS`. The record says if the hardware changed, if the
   request was refused with no change, and if a failure recovered the old mode or left the link off. It
   gives the three glitch values, the change of the plane capabilities and the change of the sink
   generation.
3. **IRQL.** `PASSIVE_LEVEL`. The call can block.
4. **Locks.** The adapter holds no lock at the call. The commit takes `StartHealth` and then
   `Connector.Operation`, in the order of today. The queue lock is below the two.
5. **Keep.** The kind "keep" writes nothing when the timing and the format are those of the firmware, on
   all routes. Otherwise it reports the write. On the connector route, "keep" compares the pinned target
   with the adopted timing by the rule of `InheritedTarget`, not by the exact compare. With the exact
   compare, the first call can write when the OS pins the EDID timing.
6. **Format.** The source format is an input of the connector commit (item R1 of that lane). A change of
   the format alone thus reaches the owner of the hardware.

## Host tests that must fail first

Each new runner gets a mutation switch, in the form of `-OldPowerReturn` in `run_display_timing.ps1`. The
switch puts back the old behaviour, and the run must then fail.

1. `tools/wddm_contract_check`: rule R55 (`R55-SETTIMINGS-FROM-2-2`) in the form of R46 and R49. At a level
   of 0x2200 or higher, the table carries the three entries. Rule R54 (`R54-COLLECTDIAGNOSTICINFO-FROM-2-6`)
   holds `DxgkDdiCollectDiagnosticInfo` from 2.6, matching the comment in `wddm.c`. *Source.*
2. `run_connection_change.ps1`: the identifier increases over a stop and a start, the order is oldest first,
   an empty queue gives nothing (0xFF in the DDI), an equal monitor state is not queued, status 9 is never
   queued, and the overflow rule holds. After a stop and a start, `ENABLEHPD` queues the unchanged monitor
   again. The mutations set the counter back at the start (`-CounterReset`), and keep the last states over
   the start (`-KeepLastStates`).
3. `run_set_timings.ps1`: one case for each row of the mapping table, including `WDDM_TIMING_INCOMPLETE`. A
   target state with identifier 0, or with a status outside 12 to 14, fails the case, as in dxgkrnl. `REMOVED`
   gives 14. A power-off with no write gets a new identifier. No case reports 12. The mutations report a write
   as glitch 255 (`-WriteSeamless`), and copy the last identifier for a request with no write
   (`-CopyOnNoWrite`).
4. `run_connector_commit.ps1`: outcome and `Picture` on connector and static routes, `PRESERVE_INHERITED` with
   the `InheritedTarget` compare, `BLANK_UNTIL_PLANE`, and `Active 0` recording modes with no signal.
5. `run_connector_replug.ps1`: with the latch set, the worker queues two changes and calls the new
   callback. With the latch clear, it calls `DxgkCbIndicateChildStatus`.
6. `run_wddm_level.ps1`: the `NONE` / `WITNESS` / `PROVEN` display IP row state, `Bc250DcnCapsSetTimingsCap21`
   (including `NULL` not capped), and `Bc250WddmLevelCap`.

Tests 1 to 6 are in the tree and pass on the host. *Source.*

## The build and lab run sheet, in outline

1. The host tests of the new and the changed runners.
2. The build by `docs/build-playbook.md`: the plan first, the same output directory, `-KeepFrom`.
3. A connector route start at level 2.9: the start log has the first call with `PreserveInherited`, status
   14 and cause 255. The desktop is visible. Then the same with the setting `EnableDisplayModes` at the
   value of `BC250_DISPLAY_MODES_OFF`, which selects the static inherited route.
4. `redirblt-probe` prints bit 0x200 of `ADAPTERTYPE`. The positive control is a vendor driver.
5. A connector route start with an EDID: a mode change, a change back, and a replug with
   `ConnectorReplug`. The log has the queue and each query result.
6. A monitor power-off and power-on: the `Active` requests.
7. `WddmVersionCap 0x2100` on the same files: `CommitVidPn` as before. The traced count of
   `DisplayDetectControl` says if dxgkrnl uses the connection model at 2.1.
8. HLK job 600982b2, then the OS matrix 22631, 26100, 26200 and 26300.

Steps 3 to 8 run on the lab unit inside the lab rules.

## The order of the steps

Each step leaves a driver that works.

1. `connection_change.h` with its host test. Done.
2. `set_timings.h` with its host test. Done.
3. The commit interface with its outcome record, `PRESERVE_INHERITED`, `BLANK_UNTIL_PLANE` and `Active 0`
   support in `DisplayPathCommit`, leaving `DxgkDdiCommitVidPn` unchanged. Done.
4. `connection_change.c`, `set_timings.c` and the latch in `Indicate`. Done.
5. The three table members (by display IP row and flavour), the traced wrappers, the exemptions of
   `WddmCheckReserved`, the display IP cap in `WddmLevelStart`, contract rules R54 and R55, and the
   regenerated status pages. Done on the host. Lab steps 3 to 7 remain.
6. The HLK job and the OS matrix. Remains.

## What the design does not know

1. The dxgkrnl of the lab unit. The reading used 26100.9974 of the development PC. A read of the same functions
   in the files of the OS matrix closes it.
2. What job 600982b2 reads. Lab step 4 and the job log close it.
3. If the OS changes the source mode for an FP16 switch. A trace of a full-screen switch closes it.
4. If dxgkrnl also reads a link change that `TargetState` returned. A log of each query answer in lab
   step 5 closes it.
5. If the visibility `TRUE` arrives at the start with this model, which the start hold needs. Lab step 3
   closes it.
6. If dxgkrnl still calls `UpdateActiveVidPnPresentPath` with this model. The traced counts of lab step 5
   close it.
7. The flag of unknown source in `UsingSetTimingsFromVidPn`. If the log of lab step 3 has `CommitVidPn` at 2.9,
   the flag is set.
8. The value of `LinkTargetType` for the static route and for HDMI behind the DP port. Lab step 3 closes
   it.
9. The memory of dxgkrnl for identifiers over a new instance of the driver. A disable and an enable of the
   adapter in lab step 5 close it.
10. If the first commit on the connector route writes today. The log of the first commit says if `ConnectorLinkCommit`
    returned at its equal-timing test or ran `Plan` and `Apply`.
11. The order of the start with the model. The start logs of the first primary allocation, the first
    `SetVidPnSourceAddress` and the first visibility `TRUE`, at 2.9 and at `0x2100` on the same files,
    close it (lab steps 3 and 7).
12. If dxgkrnl accepts `DxgkCbIndicateChildStatus` from a driver of the model, and if it uses the
    connection model at 2.1. The logged status of each callback and the traced count of lab step 7
    close it.
