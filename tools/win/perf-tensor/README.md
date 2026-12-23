<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Multilinear tensor performance analyzer

`perf_tensor.py` plans and analyzes multi-factor GPU profiling campaigns with Python standard library code only.

## Capabilities

- **Resolution V `2^(5-1)` fractional factorial design (`plan`):** generates 16 orthogonal runs with defining relation `I = k1 * k2 * k3 * k4 * k5`.
  All five main effects and all ten two-factor interactions are mutually orthogonal.
  Shared environment keys such as `RADV_PERFTEST` merge with commas (`RADV_PERFTEST=cswave32,pswave32`).
  The 16-term model is saturated (`residual_df = 0`), so replicated baseline runs measure run-to-run noise separately.
- **Lab-flavour prerequisite:** `RADV_PERFTEST`, `RADV_BC250_SW_VRS`, and `AMDGPU_WDDM_D3D12_EXPERIMENT` apply only on lab-flavour driver packages.
  Release-flavour packages compile out diagnostic environment overrides and read explicit registry settings instead.
- **Higher-Order SVD (`hosvd`):** decomposes an order-`N` performance tensor into a core tensor and orthonormal mode factors with a deterministic cyclic Jacobi eigensolver.
  It reports mode singular values, cumulative mode energy, orthogonality error, and relative Frobenius reconstruction error.
- **Coupled telemetry variance attribution:** projects target metrics (`avg_fps`, `p1_low_fps`) onto four orthogonalized hardware and driver groups (`clock_thermal`, `cpu_submit`, `memory_paging`, `pure_gpu_efficiency`).

## Usage

```powershell
# Generate the 16-run Resolution V run matrix
python -I tools/win/perf-tensor/perf_tensor.py plan --out plan.json

# Analyze measured runs and optional Tucker ranks
python -I tools/win/perf-tensor/perf_tensor.py analyze --input measured.json --ranks 2,2,2 --out report.json

# Run host unit tests
python -I -m unittest discover -s tools/win/perf-tensor -p "test_*.py" -v
```
