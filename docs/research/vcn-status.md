<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# VCN 2.0.3 on BC-250: research status and next steps

Research summary, 2026-12-10. This page records what is measured on unit A, what is closed or hardware-gated, what third-party interposer reports show, and where new work should start.

Facts measured on unit A link to `docs/facts/` and `evidence/`. Unarchived local lab tests, private local static analysis, and third-party reports are labeled as such and separated from archived facts.

Register naming note: `UVD0` segment bases come from `third_party/linux-amdgpu/cyan_skillfish_ip_offset.h` through `tools/regcalc/regcalc.py`. Because `third_party/linux-amdgpu/` omits `vcn_2_0_0_offset.h`, VCN and JPEG BAR5 names (`mmUVD_*`, `mmJPEG_*`, `mmCC_UVD_*`) cite AMD's upstream `vcn_2_0_0_offset.h`. Names absent from `vcn_2_0_0_offset.h` and `RSMU_*` SMN names come from the November 2026 third-party interposer reports.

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
| Stock PSP `LOAD_IP_FW` for VCN | Refused by PSP | Unarchived local lab test: `0xFFFF0008` (`fw_location false`) with IOMMU off |
| Static SPI flash patch of SMU or PSP | Fails RSA and POST | Offline checks reject edits ([M965](../facts/hardware.md#m965)). Unarchived board test fails POST |
| Porting 4700S SMU, ABL, or TOS into stock P3 BIOS | Blocked by key check | Private static BIOS analysis: donor signer IDs absent from `0x50` key DB |
| Stock SMU mailbox VCN power-up | No handler, gated | Stock P3 `smu_v11_8` (88.6.0) has no `PowerUpVcn`. Queue 3 `0x2A` returns `0xFD` |
| UEFI-stage or runtime SMU-only `RSMU_UVD` unlock | Dropped by RSMU | Third-party reports and static analysis: `RSMU_UVD` requires PSP `SVC #0x7C` |
| PS5 direct-load firmware (`ps5_vcn.bin`) | Decode gated | Enumerates on BC-250 without hang, but RSMU and VCPU gates stay active |

Details for each route:

- **Stock PSP `LOAD_IP_FW` for VCN**. Archived fact [M34](../facts/hardware.md#m34) measures Windows PSP loading of 10 non-VCN firmwares on unit A with status `0`. In an unarchived local lab test (not yet in `docs/facts/` or `evidence/`) with IOMMU disabled in Setup, `SDMA0` loaded with status `0`. Under that same setup, stock PSP rejected VCN firmware (`fw_type` 13) with `0xFFFF0008` (`fw_location false`). That aligns with the third-party `ITEM_NOT_FOUND` report in [M787](../facts/hardware.md#m787).
- **Static SPI flash patching of SMU or PSP blobs**. Archived unit A inspection ([M965](../facts/hardware.md#m965), [SPI flash unit A](../../evidence/windows/2026-11-16-spi-flash-unitA/RESULT.md)) checks RSA signatures on stock P3 SMU entries `0x08` and `0x12`. All eight single-byte negative controls reject. In an unarchived local lab test (not yet in `evidence/`), a single-byte edit inside the signed SMU type `0x08` body caused the board to fail POST.
- **Porting 4700S Desktop Kit SMU, ABL, or TOS into stock P3 BIOS**. Private local static BIOS image analysis (not archived in `evidence/`) shows that donor signer IDs are absent from the stock `0x50` bootloader key database. Adding a signer to that database requires the AMD vendor root key.
- **Stock SMU mailbox VCN power-up**. Private local static analysis of stock P3 SMU (`smu_v11_8`, version `88.6.0`, `0x00580600`) finds no `PowerUpVcn` message. Community `0x2A` and `0x2B` labels came from Navi 10 (`smu_v11_0`). On unit A, [C103](../../evidence/linux/2026-11-17-C103-q3-refusal/RESULT.md) ([M969](../facts/hardware.md#m969)) issued stock P3 queue 3 register-read command `0x2A`, not Navi 10 `PowerUpVcn`, with no unlock attempted. It returned `0xFD`, and linking `0xFD` to a dispatcher permission gate comes from private local static P3 firmware analysis. Earlier SMU transport baseline checks live in [M967](../facts/hardware.md#m967) and [C100](../../evidence/linux/2026-11-17-C100-smu-transfer/RESULT.md).
- **UEFI-stage or runtime SMU-only unlock of `RSMU_UVD`**. Third-party reports and private static BIOS analysis trace the UVD gate to signed PSP `SEC_GASKET` (type `0x24`) and an `RSMU_UVD` security register at SMN `0x0900C914`. Public AMD headers and third-party reports do not name SMN `0x0900C914`, reporting only its `RSMU_UVD` security role and `0x0001FDFF` value. Together they restrict `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900C920`) and `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900C930`) to the PSP. Because the PSP runs before x86 reset, neither UEFI code nor an OS driver can run PSP `SVC #0x7C`. Community tests on stock P5 also checked runtime SMU debug unlock (`rw-r-r-0644/bc250-smu-unlock`). Even after unlock, RSMU silently drops SMU queue 3 writes to `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900C920`) and `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900C930`).
- **PS5 direct-load firmware (`ps5-linux/ps5-linux-patches`, `ps5_vcn.bin`)**. Direct load (`AMDGPU_FW_LOAD_DIRECT`) works on retail PS5 boards, where BC-250's PSP `SEC_GASKET` and `RSMU_UVD` defaults do not block VCN. On BC-250 (`Shalasere/bc250-vcn-research`), direct load enumerates without hanging the board, but decode stays gated behind the `RSMU_UVD` and VCPU reset blocks.

## 3. Third-party SPI TOCTOU interposer reports (November 2026)

All findings in this section are third-party community reports on stock P5 BIOS. None of them are yet reproduced on unit A.

A boot-time RP2350 SPI time-of-check to time-of-use (TOCTOU) interposer can run two PSP `SVC #0x7C` writes during boot:

- `RSMU_SEC_DEFAULT_RD_MASK_UVD` (`0x0900C920`) = `0x000003FF`
- `RSMU_SEC_ACCESS_CONTROL_GROUP_DEFAULT_UVD` (`0x0900C930`) = `0x00000036`

Those two writes open Host BAR5 access to the JPEG aperture (`0x1E200` to `0x1E7FC`) and the `mmUVD_PGFSM_*` power-status window (`0x1F800` to `0x1F828`). No runtime interposer link is required after boot.

Powering only tile 11 (`UVDJ`) with `mmUVD_PGFSM_CONFIG` (`0x1F800`) = `0x006AAAAA` turns on both Baseline JPEG hardware decoder cores:

- Core 0 (`JPEG_DEC`): `mmUVD_JPEG_CNTL` at `0x1E200` (`vcn_2_0_0_offset.h`).
- Core 1 (`JPEG2_DEC`, absent from `vcn_2_0_0_offset.h`): `CNTL` at `0x1E244` (third-party report).

This tile-11 path requires zero VCN firmware and avoids the thermal sensor (TSEN) shift observed when all 12 tiles power on. With `HUFF_SPEED_EN` enabled (`mmUVD_JPEG_CNTL` = `0x0E` instead of Mesa's `0x06`), third-party tests report `727 MP/s` dual-core throughput on 12 MP photos across all five Baseline subsampling formats.

Even from the PSP (`SVC #0x7C` and `SVC #0x7B`), third-party reports observe three remaining limits:

- **`JPEG_ENC` is reported absent in silicon**. The `JPEG_ENC` window (`0x1E300` to `0x1E3FC`, including `mmUVD_JPEG_ENC_SCRATCH0` at `0x1E3D8`) reads `0` and ignores writes. `mmJPEG_CGC_STATUS` (`0x1E788`) bits 4 to 5 stay `0`.
- **`JRBC` does not respond in those tests**. The `JRBC` window (`0x1E400` to `0x1E4FC`, including `mmUVD_JRBC_SOFT_RESET` at `0x1E420` and `mmUVD_JRBC_SCRATCH0` at `0x1E450`) reads `0` and drops writes. This holds both before and after authenticated VCN firmware (`fw_type` 13) load. Standard Linux `jpeg_v2_0` ring submission times out, so the reported Linux driver writes `JPEG_DEC` and `JPEG2_DEC` registers directly.
- **The VCN Xtensa video VCPU stays in reset in those tests**. `UVD_PSP_SOFT_RESET` (`0x1F920`, absent from `vcn_2_0_0_offset.h`, third-party report name) stays `0x0C` and `mmCC_UVD_HARVESTING` (`0x1F81C`) stays `0x3`. This path does not enable H.264, HEVC, or VP9 hardware decode.

**Safety warning**. With tiles 0 to 10 off (`mmUVD_PGFSM_CONFIG` = `0x006AAAAA`), restrict Host BAR5 access to the JPEG aperture (`0x1E200` to `0x1E7FC`) and `mmUVD_PGFSM_*` window (`0x1F800` to `0x1F828`). Do not sweep the unpowered VCN range (`0x1E800` to `0x23FFC`), because access to unpowered VCN tiles stalls PCIe MMIO.

## 4. Where to start next

Two tracks remain open. Pick Path 1 for driver work that helps every BC-250 user without hardware changes. Pick Path 2 only if you have an RP2350 or Pico SPI interposer for silicon research.

### Path 1: software GPU compute video (primary driver track)

This path requires no hardware change, works on every BC-250, and fits our multi-GPU driver design.

1. **Build on the existing H.264 compute encoder**. [`driver/umd/mft-h264/`](../../driver/umd/mft-h264/README.md) already implements our H.264 GPU compute encoder MFT and passes its bit-exact conformance suite on unit A ([M801](../facts/d3d.md#m801)).
2. **Add D3D12 Video Processing on GPU compute**. Implement D3D12 Video Processing shaders in [`driver/umd/d3d12/`](../../driver/umd/d3d12/README.md). This automatically serves D3D9 DXVA-HD and D3D11 Video through `D3D9On12` and `D3D11On12`.
3. **Add hybrid GPU compute decode later**. Run entropy decoding on the CPU and run pixel stages (inverse transform, motion compensation, intra prediction, deblocking) in GPU compute shaders. Output directly to GPU-resident `NV12` or `P010` surfaces.
4. **Keep the backend behind one per-IP capability table**. Select the `Compute` video backend on BC-250 where VCN is unavailable. On newer AMD GPUs with working VCN, select hardware `Vulkan Video` (`VK_KHR_video_decode_queue` and `VK_KHR_video_encode_queue`).

### Path 2: hardware VCN research (interposer only)

This path applies only to researchers who boot a BC-250 with an RP2350 or Pico SPI interposer.

- **Optional JPEG driver probe**. When an interposer boot opens the `RSMU_UVD` aperture, a driver may probe `mmUVD_PGFSM_STATUS` (`0x1F804` != `0xFFFFFFFF`). When that register returns a valid status, the driver can expose dual-core hardware Baseline JPEG decode while stock boards stay inside the deny band.
- **Open VCPU and `JRBC` reset question**. No public route clears `UVD_PSP_SOFT_RESET` (`0x1F920` = `0x0C`, absent from `vcn_2_0_0_offset.h`, third-party report name). Likewise, no public route brings `JRBC` (`0x1E400` to `0x1E4FC`) or the VCN Xtensa VCPU out of reset. Finding what controls those reset bits is the main open hardware question.
