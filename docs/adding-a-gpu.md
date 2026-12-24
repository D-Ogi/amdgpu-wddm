<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Adding an AMD GPU, APU, or board

Nagi (`amdgpu-wddm`) targets every AMD GPU generation through per-IP capability tables.
Standard desktop GPUs, APUs, and handhelds (such as Legion Go) use only those per-IP silicon tables and do not need a board provider.
Board-specific logic stays behind positive board identification for custom-firmware boards such as BC-250 or PS5.
Do not place board addresses, carveout assumptions, or clock tables inside shared WDDM, GFX, or DCN paths.
Unknown PCI devices and unknown boards fail closed with zero per-IP or board capabilities.
The driver refuses an unknown PCI device in `AddDevice`, before the first access to it (`driver/kmd/device_admission.c`).

A device with block versions that the driver does not have is a new family.
[ADR 0022](adr/0022-more-gpu-families-in-one-driver.md) gives the design for it.
It uses the complete AMD block files in a library of their own, admission in three steps, and one inventory object for each adapter.
The tables below describe the present code.

## Architecture boundaries

Keep these two layers separate in every change:

1. **Per-IP silicon tables (shared across AMD GPUs):**
   - `driver/kmd/device_profile.h`: unified PCI `(VendorId, DeviceId)` table (`BC250_DEVICE_PROFILE`) naming IP versions, shader topology bounds, display route, memory budget policy, and CU unlock policy.
   - `driver/kmd/device_admission.h`: the decision which PCI function may start, from the hardware ID that Windows gives.
   - `driver/kmd/inventory.c`: the hardware blocks that the driver has code for, with their versions and register bases. The start compares them with the IP discovery table of the chip.
   - `driver/kmd/asic_ip.h`: per-device `GC` and `SDMA` IP versions and measured queue-reset capability bits (`BC250_QRESET_CAP_*`).
   - `driver/kmd/dcn_caps.h`: per-DCN display plane, pipe, scaler, and surface limits (`BC250_DCN_CAPS`).
   - `driver/kmd/gpu_capabilities.h`: per-device feature capability table (`BC250_GPU_CAPABILITY`, including `Fsr4Claim`).
   - `driver/kmd/chip_table_gen.h`: generated from Linux `amdgpu` by `tools/hwinfo/gen_chip_table.py`.
2. **Optional board provider (only for custom-firmware boards):**
   - `driver/common/board/board_identity.c` and `driver/kmd/board_memory_identity.c`: positive PCI and SMBIOS matching that sets `BoardMemoryProviderId`.
   - `driver/kmd/board_provider.c`: gates platform services (`Hwmon.BoardAllowed`, `Smu.BoardAllowed`, `BC250_ESCAPE_BOARD_CAPS`) on that provider ID.
   - `driver/shim/include/bc250_board_envelope.h` and `driver/shim/bc250_board_gpu_points.inc`: compiled safety limits and operating points for a positively identified board.
   - Standard retail AMD GPUs, laptops, and handhelds (such as Legion Go) skip this layer and use per-IP tables alone.

## Step-by-step checklist

### 1. Capture hardware evidence first

Read [docs/01-evidence-rules.md](01-evidence-rules.md) and [CLAUDE.md](../CLAUDE.md) before changing driver code.

- Capture a Linux `amdgpu` baseline on the target unit and run `tools/diagusb` in read-only mode first.
- Record measured hardware facts in `docs/facts/data/*.yaml` with links to raw dumps under `evidence/`.
- Run `python tools/facts/gen_facts.py --write` and `python tools/facts/gen_facts.py --check`.
- Never copy register offsets from notes or memory. Look up every `mm*` name with `tools/regcalc/regcalc.py`. Import upstream AMD MIT register headers into `third_party/linux-amdgpu/` and IP-block sources into `driver/amdgpu-import/`.

### 2. Add the device and IP table rows

- Add the PCI device row to `driver/kmd/device_profile.h` with `BC250_PLATFORM_GENERIC_AMD` (or the matching platform kind) and exact IP versions. Keep `BC250_CU_UNLOCK_NONE` unless the part requires a tested CU unlocker.
- When the row is for one board only, set `MatchFlags`, `Subsystem`, and `Revision` in it. Then no other board of the same chip starts.
- The driver takes the first row that matches. Of two rows that can match the same function, put the narrower one first. It must have each condition of the other row and at least one more. The host test of the device admission checks this order.
- Set `Inventory` in the row. `BC250_INVENTORY_TABLE` (the default) is for a chip with an IP discovery table. `BC250_INVENTORY_FIXED` is only for a chip for which `amdgpu` has a fixed list in its source.
- A chip with a table starts only when its blocks are the ones in `g_Known` (`driver/kmd/inventory.c`). Without that, `StartDevice` refuses the device with the step `DeviceInventory`, and the start record names the block.
- `g_Known` is the list of one chip, the one of the BC-250. A second chip with a table needs its own list first, and its row must select that list. Change these two checks with it: `TestRows` in `driver/kmd/test/inventory_test.c`, and the count of 12 blocks in `driver/kmd/test/run_inventory.ps1`.
- A row alone does not start a device. `Bc250StartProcedureOf` (`driver/kmd/device_profile.h`) must have a start procedure for the block versions of the row. Until then `AddDevice` refuses the device with the step `StartProcedure`. It does the same for a row where `ShaderEngines`, `ShPerSe`, or `WgpsPerSa` is 0.
- `StartDevice` checks the function again before the first mapping. With `EnableMmio` = 1, as the INF sets it, Windows must give a memory range of 512 KiB (`BC250_BAR5_LENGTH`). This is the length of the register BAR of the BC-250. A GPU with a different length needs a change of this check first. After the range, the function itself must give the vendor and the device of the row. The revision and the subsystem must match only when the row names them with `MatchFlags`.
- Add the matching row in `driver/kmd/asic_ip.h`. Keep `MeasuredCaps` and `QueueResetMeasuredCaps` (`device_profile.h`) in sync at `0u` until queue reset passes on that exact PCI ID.
- Map the PCI `DeviceId` in `Bc250DcnCapsForPci` (`driver/kmd/dcn_caps.h`). If the part adds a new display IP version, add its `BC250_DCN_VERSION` value and `BC250_DCN_CAPS` row from upstream Linux `dc/resource/` sources.
- Keep every unmeasured display capability (`Nv12`, `Primary32`, `Primary64`, `SetTimings`, `ScaledPlane0`) at `NONE` or `WITNESS` until real hardware tests pass.
- Add the matching row in `driver/kmd/gpu_capabilities.h` with `Fsr4Claim = BC250_FSR4_CLAIM_NONE` until measured.
- Refresh `driver/kmd/chip_table_gen.h` with `python tools/hwinfo/gen_chip_table.py --linux-src <linux-src> --out driver/kmd/chip_table_gen.h`. Run the same command with `--check` instead of `--out`.
- Add the PCI hardware ID (`PCI\VEN_1002&DEV_*`) to `driver/kmd/bc250kmd.inf` when ready for Windows lab testing.

### 3. Add a board provider only when required

Only custom-firmware boards with special power, thermal, fan, or memory rules need a board provider.

- Perform positive PCI and SMBIOS matching in `driver/common/board/board_identity.c` and `driver/kmd/board_memory_identity.c`. Gate board services in `driver/kmd/board_provider.c` on the resulting provider ID.
- Return `BC250_BOARD_CAPS_REASON_BOARD` with zeroed capability fields when the board does not match.
- Keep SMU message allow-lists explicit and bounded (`driver/kmd/smu.c`). Never send unmeasured SMU messages or write unknown registers.

### 4. Run host tests and quality gates

Set `$env:BC250_ROOT` to the workspace root holding `toolchain\nuget` and `scratch\` (see [docs/build.md](build.md)).
Every pull request that adds or edits board or per-IP tables must pass the relevant host checks before hardware testing:

```powershell
pwsh driver\kmd\test\run_device_profile.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-device-profile
pwsh driver\kmd\test\run_device_admission.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-device-admission
pwsh driver\kmd\test\run_start_admission.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-start-admission
pwsh driver\kmd\test\run_ip_discovery.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-ip-discovery
pwsh driver\kmd\test\run_inventory.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-inventory
pwsh driver\kmd\test\run_board_identity.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-board-identity
pwsh driver\kmd\test\run_board_provider.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-board-provider
pwsh driver\kmd\test\run_board_provider.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-board-provider-mut -Mutation admission
pwsh driver\kmd\test\run_escape_admission.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-escape-admission
pwsh driver\shim\test\run_board_sequence.ps1 -Root $env:BC250_ROOT -Out $env:BC250_ROOT\scratch\out-board-seq
python tools\quality\kmd_nx.py --root . --out $env:BC250_ROOT\scratch\out-kmd-nx
python tools\quality\escape_commands.py --root . --out $env:BC250_ROOT\scratch\out-escape-cmds
python tools\quality\doclint.py --files docs/adding-a-gpu.md
```

Also run `pwsh driver/kmd/build.ps1 -Kits <kits> -Out <out> -Flavour release -CompileOnly` (and `-Flavour lab`) to check `stackbudget.py`, `flavour_gate.py`, and `kmd_pe.py`.

### 5. Record the hardware accesses of the first start

The lab flavour of the kernel driver can record each access to the hardware (`driver/kmd/access_record.c`).
Use the recording to prove that a refused device gets no access.
Use it also to prove that a first start writes nothing outside of its list.

- Before the trial, record the initial settings of `LabAccessRecord` in the `Parameters` key of the driver service and in its `DefaultsV2` subkey.
- Set the REG_DWORD value `LabAccessRecord` to 1 in `Parameters`.
- Start Windows again.
- The driver reads the value in `Parameters` when it loads. It reads `DefaultsV2` only if the value is absent from `Parameters`. Only a REG_DWORD value of 1 enables recording.
- The driver writes one `access-*.bin` file to its `Logs` directory for each `AddDevice`, `StartDevice`, `StopDevice`, and `RemoveDevice`. The file of a stop that gives the display back to Windows has the name `release`.
- Read the lines of the driver log with the prefix `access:`. They tell if a file is missing or is not complete. The table after this list gives the causes.
- Print a file with `python tools/trace/access_record.py summary <file>`.
- Check a file against a list of permitted places with `python tools/trace/access_record.py check <file> --allow <list>`. A register has the same form in the files of all calls, for example `BAR5+0x1234`. For a refused device, use `--none`.
- The recording contains the accesses of the whole driver, also those for another device. So use `--none` only when this driver has no started device in the machine.
- After a move of code, compare two recordings with `python tools/trace/access_record.py compare <before> <after>`. It ignores the stalls and the sleeps, because their number depends on the time. The option `--waits` compares the ones outside of a poll too.
- After the trial, set `LabAccessRecord` to 0 in `Parameters`. Save a copy of the files.
- Start Windows again. Until the driver loads again, it can still write files when Windows stops or removes a device.
- Save the remaining files. Delete only the files of this trial from the log directory. The driver does not delete them.
- Restore the initial setting in `DefaultsV2`.
- Restore the initial setting in `Parameters` or leave `LabAccessRecord` at 0 there to keep recording disabled. If you delete this value, a value of 1 in `DefaultsV2` enables recording at the next load.

| What can be missing | Cause | Line in the driver log |
|---|---|---|
| The file of a call | A different recording is open. The accesses of the call are in that recording. | `access: no recording of <call>, another one has the buffer` |
| The file of a call | The driver gets no memory for the recording. | `access: no recording of <call>, no memory for it` |
| The file of a call, or a part of it | The write of the file fails. | `access: <call> ...`, and the status after `file` is not 0 |
| Accesses in a file | The recording has more than 262144 records. Or an access from before the recording, or one of its own, does not end in a second or more. | The same line, and the number before `lost` is not 0 |
| The address range of an older mapping | More than 128 mappings existed at the same time before the recording. Or `dxgkrnl` refused the unmap of a mapping before it. | The same line, and the number before `mappings without a place` is not 0 |
| The files of all later calls | A thread does not leave the recorder. | `access: a thread stays in the recorder, no more recordings until the driver is loaded again`. Each later call then has the first line of this table. |

`compare` and `check` do not accept a file with lost records or with mappings without a place.

The recording contains each mapping of device memory. It does not contain each word of a copy through a mapping of VRAM.
It also does not contain the packets of the rings, the queue descriptors, and the page tables.
The mappings from before the recording are in it too, as context.
The accesses of an interrupt have no thread. `compare` checks only their kinds and places, because their order changes from start to start.
`tools/quality/access_forms.py` fails when a source uses an access function that the recorder does not see.
It also fails when a source uses the pointer to the register file directly.

### 6. Promote capabilities only after hardware proof

- Move a capability from `NONE` to `WITNESS` for lab runs. Promote it to `PROVEN` only after a passing run on that exact PCI ID with zero dumps, zero TDRs, and a recorded fact in `docs/facts/data/`.
- Never enable an unmeasured workaround, clock point, or reset path by default for another GPU generation.
