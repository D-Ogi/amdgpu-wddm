# VCN 2.0.3 on BC-250: research status and next steps

Research summary, 2026-12-10. This page records what is measured on unit A, what is closed or hardware-gated, what third-party interposer reports show, and where new work should start.

Facts measured on unit A link to `docs/facts/` and `evidence/`. Third-party reports are labeled as such and are not yet reproduced on unit A.

Register naming note: `UVD0` segment bases come from `third_party/linux-amdgpu/cyan_skillfish_ip_offset.h` through `tools/regcalc/regcalc.py`. Because `third_party/linux-amdgpu/` does not import `vcn_2_0_0_offset.h`, VCN and JPEG BAR5 register names (`UVD_*`, `JPEG_*`) cite AMD's upstream `vcn_2_0_0_offset.h` and the November 2026 third-party interposer reports. RSMU UVD SMN names (`RSMU_*`) come from those same third-party reports.

## 1. Hardware baseline on BC-250

Unit A carries VCN 2.0.3 (IP discovery hardware ID 12, instance 0, `harvest 0x0`) with dword base addresses `0x00007800`, `0x00007E00`, and `0x02403000` ([M804](../facts/hardware.md#m804), [L1006 visit 1](../../evidence/linux/2026-10-06-L1006-fan-vcn-membw/README.md)).

Under Linux, `amdgpu` adds no VCN or JPEG IP block for `IP_VERSION(2, 0, 3)` ([M46](../facts/linux.md#m46), [M804](../facts/hardware.md#m804)). Firmware info reports VCN, UVD, and VCE firmware version `0`, and `amdgpu_pm_info` reports `VCN: Powered down`.

Stock BIOS leaves the VCN power island off and gated. Community reports show that host MMIO access to the unpowered VCN window stalls or hangs the board ([M787](../facts/hardware.md#m787)).

Our tools deny the `UVD0` BAR5 byte range `0x1E000` to `0x23FFF` by rule, computed from `cyan_skillfish_ip_offset.h`:

- [`tools/diagusb/gen_probes.py`](../../tools/diagusb/gen_probes.py) excludes `UVD0` from diagnostic probes.
- [`tools/win/bc250rd/gen_allowlist.py`](../../tools/win/bc250rd/gen_allowlist.py) excludes `UVD0` from the Windows register reader allow-list.

## 2. Closed or hardware-gated routes

Do not repeat these routes without new silicon or firmware evidence.

| Route | Status | Evidence or reason |
|---|---|---|
| Stock PSP `LOAD_IP_FW` for VCN | Refused by PSP | Fails with `0xFFFF0008` (`fw_location false`) even with IOMMU off |
| Static SPI flash patch of SMU or PSP | Fails to POST | PSP RSA check rejects a one-byte edit in signed SMU type `0x08` |
| Porting 4700S SMU, ABL, or TOS into stock P3 BIOS | Blocked by key check | Donor signer IDs are absent from stock `0x50` bootloader key DB |
| Stock SMU mailbox VCN power-up | No handler, gated | Stock P3 `smu_v11_8` (88.6.0) has no `PowerUpVcn`. Queue 3 `0x2A` returns `0xFD` |
| UEFI-stage or runtime SMU-only `RSMU_UVD` unlock | Dropped by RSMU | `RSMU_UVD` security gates require PSP `SVC #0x7c` before x86 reset |
| PS5 direct-load firmware (`ps5_vcn.bin`) | Decode gated | Enumerates on BC-250 without hang, but RSMU and VCPU gates stay active |

Details for each route:

- **Stock PSP `LOAD_IP_FW` for VCN**. With IOMMU disabled in Setup, positive control `SDMA0` loads with status `0` (compare [M34](../facts/hardware.md#m34)). Under the same setup, stock PSP rejects VCN firmware (`fw_type` 13) with `0xFFFF0008` (`fw_location false`), which matches the third-party `ITEM_NOT_FOUND` report in [M787](../facts/hardware.md#m787).
- **Static SPI flash patching of SMU or PSP blobs**. A one-byte change inside the signed SMU type `0x08` body causes the board to fail POST. The PSP checks RSA signatures on signed firmware blobs before x86 starts.
- **Porting 4700S Desktop Kit SMU, ABL, or TOS into stock P3 BIOS**. The donor signer IDs do not appear in the stock `0x50` bootloader key database. Adding a signer to that database requires the AMD vendor root key.
- **Stock SMU mailbox VCN power-up**. Static analysis of stock P3 SMU (`smu_v11_8`, version `88.6.0`, `0x00580600`) finds no `PowerUpVcn` message. Community `0x2A` and `0x2B` names came from Navi 10 (`smu_v11_0`). On unit A, queue 3 message `0x2A` returns `0xFD` before unlock ([M969](../facts/hardware.md#m969), [C103](../../evidence/linux/2026-11-17-C103-q3-refusal/RESULT.md)). Earlier SMU transport baseline checks are recorded in [M967](../facts/hardware.md#m967) and [C100](../../evidence/linux/2026-11-17-C100-smu-transfer/RESULT.md).
- **UEFI-stage or runtime SMU-only unlock of `RSMU_UVD`**. Signed PSP `SEC_GASKET` (PSP entry type `0x24`) and the `RSMU_UVD` security register at SMN `0x0900c914` (`0x0001FDFF`, third-party report) gate the UVD aperture. Together they restrict `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900c920`) and `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900c930`) to the PSP. Because the PSP runs before x86 reset, neither UEFI code nor an OS driver can issue PSP `SVC #0x7c`. Community tests on stock P5 also checked runtime SMU debug unlock (`rw-r-r-0644/bc250-smu-unlock`). Even after unlock, RSMU silently drops SMU queue 3 writes to `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900c920`) and `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900c930`).
- **PS5 direct-load firmware (`ps5-linux/ps5-linux-patches`, `ps5_vcn.bin`)**. Direct load (`AMDGPU_FW_LOAD_DIRECT`) works on retail PS5 boards, where BC-250's PSP `SEC_GASKET` and `RSMU_UVD` defaults do not block VCN. On BC-250 (`Shalasere/bc250-vcn-research`), direct load enumerates without hanging the board, but decode stays gated behind the `RSMU_UVD` and VCPU reset blocks.

## 3. Third-party SPI TOCTOU interposer reports (November 2026)

All findings in this section are third-party community reports on stock P5 BIOS. None of them are yet reproduced on unit A.

A boot-time RP2350 SPI time-of-check to time-of-use (TOCTOU) interposer can run two PSP `SVC #0x7c` writes during boot:

- `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900c920`) = `0x000003FF`
- `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900c930`) = `0x00000036`

Those two writes open Host BAR5 access to the JPEG aperture (`0x1e200` to `0x1e7fc`) and the `UVD_PGFSM_*` power-status window (`0x1f800` to `0x1f828`). No runtime interposer link is required after boot.

Powering only tile 11 (`UVDJ`) with `UVD_PGFSM_CONFIG` (`0x1f800`) = `0x006AAAAA` turns on both Baseline JPEG hardware decoder cores:

- Core 0 (`JPEG_DEC`): `UVD_JPEG_CNTL` at `0x1e200` (`vcn_2_0_0_offset.h`).
- Core 1 (`JPEG2_DEC`, absent from `vcn_2_0_0_offset.h`): `CNTL` at `0x1e244` (third-party report).

This tile-11 path requires zero VCN firmware and avoids the thermal sensor (TSEN) shift observed when all 12 tiles power on. With `HUFF_SPEED_EN` enabled (`UVD_JPEG_CNTL` = `0x0E` instead of Mesa's `0x06`), third-party tests report `727 MP/s` dual-core throughput on 12 MP photos across all five Baseline subsampling formats.

Even from the PSP (`SVC #0x7c` and `SVC #0x7b`), three silicon or firmware limits still hold:

- **`JPEG_ENC` is absent in silicon**. The `JPEG_ENC` window (`0x1e300` to `0x1e3fc`, including `UVD_JPEG_ENC_SCRATCH0` at `0x1e3d8`) reads `0` and ignores writes. `JPEG_CGC_STATUS` (`0x1e788`) bits 4 to 5 stay `0`.
- **`JRBC` does not respond**. The `JRBC` window (`0x1e400` to `0x1e4fc`, including `UVD_JRBC_SOFT_RESET` at `0x1e420` and `UVD_JRBC_SCRATCH0` at `0x1e450`) reads `0` and drops writes. This holds both before and after authenticated VCN firmware (`fw_type` 13) load. Standard Linux `jpeg_v2_0` ring submission times out, so the working Linux driver writes `JPEG_DEC` and `JPEG2_DEC` registers directly.
- **The VCN Xtensa video VCPU stays in reset**. `UVD_PSP_SOFT_RESET` (`0x1f920`) stays `0x0c` and `CC_UVD_HARVESTING` (`0x1f81c`) stays `0x3`. This path does not enable H.264, HEVC, or VP9 hardware decode.

**Safety warning**. With tiles 0 to 10 off (`UVD_PGFSM_CONFIG` = `0x006AAAAA`), restrict Host BAR5 access to the JPEG aperture (`0x1e200` to `0x1e7fc`) and `UVD_PGFSM_*` window (`0x1f800` to `0x1f828`). Do not sweep the unpowered VCN range (`0x1e800` to `0x23ffc`), because access to unpowered VCN tiles stalls PCIe MMIO.

## 4. Where to start next

Two tracks remain open. Pick Path 1 for driver work that helps every BC-250 user without hardware changes. Pick Path 2 only if you have an RP2350 or Pico SPI interposer for silicon research.

### Path 1: software GPU compute video (primary driver track)

This path requires no hardware change, works on every BC-250, and fits our multi-GPU driver design.

1. **Build on the existing H.264 compute encoder**. [`driver/umd/mft-h264/`](../../driver/umd/mft-h264/README.md) already implements our H.264 GPU compute encoder MFT and passes conformance on unit A ([M801](../facts/d3d.md#m801)).
2. **Add D3D12 Video Processing on GPU compute**. Implement D3D12 Video Processing shaders in [`driver/umd/d3d12/`](../../driver/umd/d3d12/README.md). This automatically serves D3D9 DXVA-HD and D3D11 Video through `D3D9On12` and `D3D11On12`.
3. **Add hybrid GPU compute decode later**. Run entropy decoding on the CPU and run pixel stages (inverse transform, motion compensation, intra prediction, deblocking) in GPU compute shaders. Output directly to GPU-resident `NV12` or `P010` surfaces.
4. **Keep the backend behind one per-IP capability table**. Select the `Compute` video backend on BC-250 where VCN is unavailable. On newer AMD GPUs with working VCN, select hardware `Vulkan Video` (`VK_KHR_video_decode_queue` and `VK_KHR_video_encode_queue`).

### Path 2: hardware VCN research (interposer only)

This path applies only to researchers who boot a BC-250 with an RP2350 or Pico SPI interposer.

- **Optional JPEG driver probe**. When an interposer boot opens the `RSMU_UVD` aperture, a driver may probe `UVD_PGFSM_STATUS` (`0x1f804` != `0xFFFFFFFF`). When that register returns a valid status, the driver can expose dual-core hardware Baseline JPEG decode while stock boards stay inside the deny band.
- **Open VCPU and `JRBC` reset question**. No public route clears `UVD_PSP_SOFT_RESET` (`0x1f920` = `0x0c`). Likewise, no public route brings `JRBC` (`0x1e400` to `0x1e4fc`) or the VCN Xtensa VCPU out of reset. Finding what controls those reset bits is the main open hardware question.
