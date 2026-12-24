# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Multilinear tensor performance analysis for GPU driver profiling.

Pure Python standard library tool with three capabilities:
1. Resolution V 2^(5-1) fractional factorial experiment planning and exact
   orthogonal ANOVA (all 5 main effects and all 10 two-factor interactions are
   mutually orthogonal; 16-run model is saturated with residual_df = 0).
2. General N-mode Higher-Order SVD (Tucker / HOSVD) using a deterministic
   cyclic Jacobi symmetric eigensolver with relative off-diagonal tolerance.
3. Coupled GPU telemetry variance attribution separating clock/thermal effects
   from CPU submission overhead, memory/paging stalls, and pure GPU efficiency.
"""

from __future__ import annotations

import argparse
import itertools
import json
import math
from pathlib import Path
import sys
from types import MappingProxyType
from typing import Any, Dict, List, Mapping, Optional, Sequence, Tuple

DEFAULT_KNOBS: Tuple[Mapping[str, str], ...] = (
    MappingProxyType({
        "id": "no_descriptor_heap",
        "env": "VKD3D_CONFIG=no_descriptor_heap",
        "desc": "Fallback from VK_EXT_descriptor_heap to descriptor buffer",
    }),
    MappingProxyType({
        "id": "sw_vrs_off",
        "env": "RADV_BC250_SW_VRS=0",
        "desc": "Disable software VRS lazy NIR retention and per-draw checks (lab flavour)",
    }),
    MappingProxyType({
        "id": "deferred_replay_off",
        "env": "AMDGPU_WDDM_D3D12_EXPERIMENT=deferred-replay-off",
        "desc": "Direct command list recording without background replay threads (lab flavour)",
    }),
    MappingProxyType({
        "id": "cswave32",
        "env": "RADV_PERFTEST=cswave32",
        "desc": "Use Wave32 compute shaders on GFX10+ (lab flavour)",
    }),
    MappingProxyType({
        "id": "pswave32",
        "env": "RADV_PERFTEST=pswave32",
        "desc": "Use Wave32 pixel shaders on GFX10+ (lab flavour)",
    }),
)

TELEMETRY_METRICS: Tuple[str, ...] = (
    "avg_fps",
    "p1_low_fps",
    "fps_per_mhz",
    "mean_gfx_mhz",
    "grbm_busy_pct",
    "cp_idle_pct",
    "tctl_c",
    "smu_gfx_c",
    "socket_w",
    "ddi_cpu_ms",
    "submits_per_frame",
    "page_faults_per_s",
)

BOTTLENECK_GROUPS: Tuple[Tuple[str, Tuple[str, ...]], ...] = (
    ("clock_thermal", ("mean_gfx_mhz", "tctl_c", "smu_gfx_c", "socket_w")),
    ("cpu_submit", ("cp_idle_pct", "ddi_cpu_ms", "submits_per_frame")),
    ("memory_paging", ("page_faults_per_s",)),
    ("pure_gpu_efficiency", ("fps_per_mhz", "grbm_busy_pct")),
)


class PerfTensorError(ValueError):
    """Raised when experiment designs, tensors, or telemetry inputs are invalid."""


def _require_seq(value: Any, label: str) -> Sequence[Any]:
    if isinstance(value, (str, bytes, bytearray)) or not isinstance(value, Sequence):
        raise PerfTensorError(f"{label}: expected list/sequence, got {type(value).__name__}")
    return value


def _require_mapping(value: Any, label: str) -> Mapping[str, Any]:
    if not isinstance(value, Mapping):
        raise PerfTensorError(f"{label}: expected object/mapping, got {type(value).__name__}")
    return value


def _check_mode(mode: Any, order: int) -> int:
    if isinstance(mode, bool) or not isinstance(mode, int):
        raise PerfTensorError(f"mode must be an integer, got {type(mode).__name__}")
    if not (0 <= mode < order):
        raise PerfTensorError(f"mode {mode} out of range for order-{order} tensor")
    return mode


def _check_finite(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise PerfTensorError(f"{label}: expected finite number, got {type(value).__name__}")
    try:
        fval = float(value)
    except OverflowError as exc:
        raise PerfTensorError(f"{label}: value overflows float64") from exc
    if not math.isfinite(fval):
        raise PerfTensorError(f"{label}: non-finite number {value!r}")
    return fval


def _safe_sum_sq(values: Sequence[float], label: str) -> float:
    acc = 0.0
    for v in values:
        try:
            sq = v * v
        except OverflowError as exc:
            raise PerfTensorError(f"{label}: floating-point overflow") from exc
        acc += sq
        if not math.isfinite(acc):
            raise PerfTensorError(f"{label}: floating-point overflow")
    return acc


def _prod(dims: Sequence[int]) -> int:
    _require_seq(dims, "shape")
    total = 1
    for d in dims:
        if isinstance(d, bool) or not isinstance(d, int) or d <= 0:
            raise PerfTensorError(f"tensor shape dimensions must be positive integers, got {dims!r}")
        total *= d
    return total


def _strides(shape: Sequence[int]) -> Tuple[int, ...]:
    out = [1] * len(shape)
    for i in range(len(shape) - 2, -1, -1):
        out[i] = out[i + 1] * shape[i + 1]
    return tuple(out)


def _validate_tensor(values: Any, shape: Any) -> Tuple[List[float], Tuple[int, ...]]:
    seq_shape = _require_seq(shape, "shape")
    seq_values = _require_seq(values, "values")
    if not seq_shape:
        raise PerfTensorError("tensor shape must have at least one mode")
    norm_shape = tuple(seq_shape)
    expected = _prod(norm_shape)
    if len(seq_values) != expected:
        raise PerfTensorError(f"tensor length {len(seq_values)} does not match shape {norm_shape} (expected {expected})")
    clean = [_check_finite(v, f"tensor[{i}]") for i, v in enumerate(seq_values)]
    return clean, norm_shape


def unfold(values: Sequence[float], shape: Sequence[int], mode: int) -> List[List[float]]:
    """Return the mode-n matricization Y_(mode) of row-major flat tensor values."""
    clean, dims = _validate_tensor(values, shape)
    mode = _check_mode(mode, len(dims))
    rows = dims[mode]
    cols = _prod(dims) // rows
    other_modes = [i for i in range(len(dims)) if i != mode]
    other_dims = [dims[i] for i in other_modes]
    other_strides = _strides(other_dims) if other_dims else ()
    src_strides = _strides(dims)

    mat = [[0.0] * cols for _ in range(rows)]
    for flat_idx, val in enumerate(clean):
        rem = flat_idx
        coords = [0] * len(dims)
        for m, st in enumerate(src_strides):
            coords[m] = rem // st
            rem %= st
        r = coords[mode]
        c = 0
        for idx_other, m in enumerate(other_modes):
            c += coords[m] * other_strides[idx_other]
        mat[r][c] = val
    return mat


def fold(matrix: Sequence[Sequence[float]], shape: Sequence[int], mode: int) -> List[float]:
    """Invert unfold() back into a flat row-major tensor of the given shape."""
    seq_shape = _require_seq(shape, "shape")
    if not seq_shape:
        raise PerfTensorError("tensor shape must have at least one mode")
    dims = tuple(seq_shape)
    total = _prod(dims)
    mode = _check_mode(mode, len(dims))
    rows = dims[mode]
    cols = total // rows
    seq_mat = _require_seq(matrix, "matrix")
    if len(seq_mat) != rows:
        raise PerfTensorError(f"matrix dimensions do not match mode-{mode} unfolding ({rows}x{cols})")
    for r, row in enumerate(seq_mat):
        if len(_require_seq(row, f"matrix[{r}]")) != cols:
            raise PerfTensorError(f"matrix dimensions do not match mode-{mode} unfolding ({rows}x{cols})")

    other_modes = [i for i in range(len(dims)) if i != mode]
    other_dims = [dims[i] for i in other_modes]
    other_strides = _strides(other_dims) if other_dims else ()
    dst_strides = _strides(dims)

    out = [0.0] * total
    for r in range(rows):
        for c in range(cols):
            val = _check_finite(seq_mat[r][c], f"matrix[{r}][{c}]")
            coords = [0] * len(dims)
            coords[mode] = r
            rem = c
            for idx_other, m in enumerate(other_modes):
                st = other_strides[idx_other]
                coords[m] = rem // st
                rem %= st
            flat = sum(coords[m] * dst_strides[m] for m in range(len(dims)))
            out[flat] = val
    return out


def _matmul(a: Sequence[Sequence[float]], b: Sequence[Sequence[float]]) -> List[List[float]]:
    if not a or not b or not a[0] or not b[0]:
        raise PerfTensorError("cannot multiply empty matrices")
    m, k = len(a), len(a[0])
    if len(b) != k:
        raise PerfTensorError(f"matrix multiply shape mismatch: {m}x{k} vs {len(b)}x{len(b[0])}")
    n = len(b[0])
    out = [[0.0] * n for _ in range(m)]
    for i in range(m):
        ai = a[i]
        oi = out[i]
        for p in range(k):
            aip = ai[p]
            if aip == 0.0:
                continue
            bp = b[p]
            for j in range(n):
                val = oi[j] + aip * bp[j]
                if not math.isfinite(val):
                    raise PerfTensorError("matrix multiply overflowed float64")
                oi[j] = val
    return out


def _transpose(a: Sequence[Sequence[float]]) -> List[List[float]]:
    if not a or not a[0]:
        raise PerfTensorError("cannot transpose empty matrix")
    rows, cols = len(a), len(a[0])
    return [[a[r][c] for r in range(rows)] for c in range(cols)]


def mode_product(
    values: Sequence[float],
    shape: Sequence[int],
    matrix: Sequence[Sequence[float]],
    mode: int,
) -> Tuple[List[float], Tuple[int, ...]]:
    """Compute the n-mode product Y x_mode M for M of shape (J, shape[mode])."""
    clean, dims = _validate_tensor(values, shape)
    mode = _check_mode(mode, len(dims))
    seq_mat = _require_seq(matrix, "matrix")
    if not seq_mat:
        raise PerfTensorError("factor matrix must be non-empty")
    first_row = _require_seq(seq_mat[0], "matrix[0]")
    if not first_row:
        raise PerfTensorError("factor matrix must be non-empty")
    out_dim = len(seq_mat)
    in_dim = len(first_row)
    if in_dim != dims[mode]:
        raise PerfTensorError(f"factor matrix shape {out_dim}x{in_dim} does not match mode-{mode} size {dims[mode]}")
    clean_mat: List[List[float]] = []
    for r, row in enumerate(seq_mat):
        srow = _require_seq(row, f"matrix[{r}]")
        if len(srow) != in_dim:
            raise PerfTensorError(f"factor matrix row {r} length {len(srow)} != {in_dim}")
        clean_mat.append([_check_finite(v, f"M[{r}][{c}]") for c, v in enumerate(srow)])
    unfolded = unfold(clean, dims, mode)
    product = _matmul(clean_mat, unfolded)
    new_shape = list(dims)
    new_shape[mode] = out_dim
    return fold(product, new_shape, mode), tuple(new_shape)


def jacobi_eigh(
    sym: Sequence[Sequence[float]],
    tol: float = 1e-12,
    max_sweeps: int = 100,
) -> Tuple[List[float], List[List[float]]]:
    """Deterministic cyclic Jacobi eigendecomposition of a real symmetric matrix.

    Uses a scale-relative pair threshold tol * sqrt(|a_pp * a_qq|) so small
    eigenvalue blocks are resolved accurately even under large dynamic range.
    Raises PerfTensorError if tol <= 0, max_sweeps <= 0, or convergence fails.
    """
    tol = _check_finite(tol, "tol")
    if tol <= 0.0:
        raise PerfTensorError(f"tol must be positive, got {tol!r}")
    if isinstance(max_sweeps, bool) or not isinstance(max_sweeps, int) or max_sweeps <= 0:
        raise PerfTensorError(f"max_sweeps must be a positive integer, got {max_sweeps!r}")
    seq_sym = _require_seq(sym, "sym")
    n = len(seq_sym)
    if n == 0:
        raise PerfTensorError("jacobi_eigh requires a non-empty square matrix")
    for i, row in enumerate(seq_sym):
        if len(_require_seq(row, f"sym[{i}]")) != n:
            raise PerfTensorError("jacobi_eigh requires a non-empty square matrix")

    a = [
        [
            0.5 * (_check_finite(seq_sym[i][j], f"A[{i}][{j}]") + _check_finite(seq_sym[j][i], f"A[{j}][{i}]"))
            for j in range(n)
        ]
        for i in range(n)
    ]
    v = [[1.0 if i == j else 0.0 for j in range(n)] for i in range(n)]

    scale = max((abs(a[i][j]) for i in range(n) for j in range(n)), default=0.0)
    if scale > 0.0 and n > 1:
        abs_floor = 1e-300 * scale
        converged = False
        for _ in range(max_sweeps):
            rotated = False
            for p in range(n - 1):
                for q in range(p + 1, n):
                    apq = a[p][q]
                    if apq == 0.0:
                        continue
                    pair_scale = math.sqrt(abs(a[p][p])) * math.sqrt(abs(a[q][q]))
                    pair_tol = max(tol * pair_scale, abs_floor)
                    if abs(apq) <= pair_tol:
                        continue
                    rotated = True
                    app = a[p][p]
                    aqq = a[q][q]
                    tau = (aqq - app) / (2.0 * apq)
                    t = (1.0 / (tau + math.hypot(1.0, tau))) if tau >= 0.0 else (-1.0 / (-tau + math.hypot(1.0, tau)))
                    c = 1.0 / math.hypot(1.0, t)
                    s = t * c
                    a[p][p] = app - t * apq
                    a[q][q] = aqq + t * apq
                    a[p][q] = 0.0
                    a[q][p] = 0.0
                    for r in range(n):
                        if r == p or r == q:
                            continue
                        arp = a[r][p]
                        arq = a[r][q]
                        a[r][p] = a[p][r] = c * arp - s * arq
                        a[r][q] = a[q][r] = s * arp + c * arq
                    for r in range(n):
                        vrp = v[r][p]
                        vrq = v[r][q]
                        v[r][p] = c * vrp - s * vrq
                        v[r][q] = s * vrp + c * vrq
            if not rotated:
                converged = True
                break
        if not converged:
            # Verify whether the final sweep left all off-diagonals within tolerance.
            still_large = any(
                abs(a[p][q]) > max(tol * (math.sqrt(abs(a[p][p])) * math.sqrt(abs(a[q][q]))), abs_floor)
                for p in range(n - 1)
                for q in range(p + 1, n)
            )
            if still_large:
                raise PerfTensorError(f"jacobi_eigh failed to converge within {max_sweeps} sweeps")

    pairs = [(a[i][i], i) for i in range(n)]
    pairs.sort(key=lambda item: (-item[0], item[1]))
    eigvals = [p[0] for p in pairs]
    q_mat = [[0.0] * n for _ in range(n)]
    for col_out, (_, col_in) in enumerate(pairs):
        col = [v[r][col_in] for r in range(n)]
        pivot_idx = max(range(n), key=lambda r: abs(col[r]))
        sign = -1.0 if col[pivot_idx] < 0.0 else 1.0
        for r in range(n):
            q_mat[r][col_out] = sign * col[r]
    return eigvals, q_mat


def _frobenius_norm(values: Sequence[float]) -> float:
    return math.sqrt(_safe_sum_sq(values, "frobenius_norm"))


def _orthogonality_error(u: Sequence[Sequence[float]]) -> float:
    ut_u = _matmul(_transpose(u), u)
    r = len(ut_u)
    acc = 0.0
    for i in range(r):
        for j in range(r):
            diff = ut_u[i][j] - (1.0 if i == j else 0.0)
            acc += diff * diff
    return math.sqrt(acc)


def hosvd(
    values: Sequence[float],
    shape: Sequence[int],
    ranks: Optional[Sequence[int]] = None,
) -> Dict[str, Any]:
    """Compute exact or truncated Tucker/HOSVD decomposition Y ~= G x_1 U_1 ... x_N U_N."""
    clean, dims = _validate_tensor(values, shape)
    order = len(dims)
    if ranks is None:
        target_ranks = dims
    else:
        seq_ranks = _require_seq(ranks, "ranks")
        if len(seq_ranks) != order:
            raise PerfTensorError(f"ranks length {len(seq_ranks)} does not match tensor order {order}")
        target_ranks = tuple(seq_ranks)
        for m, r in enumerate(target_ranks):
            if isinstance(r, bool) or not isinstance(r, int) or not (1 <= r <= dims[m]):
                raise PerfTensorError(f"rank {r!r} for mode {m} must be in 1..{dims[m]}")

    factors: List[List[List[float]]] = []
    singular_values: List[List[float]] = []
    mode_energy_ratios: List[List[float]] = []
    max_ortho_err = 0.0

    for mode in range(order):
        ym = unfold(clean, dims, mode)
        gram = _matmul(ym, _transpose(ym))
        eigvals, q_full = jacobi_eigh(gram)
        svals = [math.sqrt(max(ev, 0.0)) for ev in eigvals]
        total_energy = _safe_sum_sq(svals, f"hosvd.mode{mode}.energy")
        if total_energy > 0.0:
            cum = []
            running = 0.0
            for sv in svals:
                running += sv * sv
                cum.append(min(1.0, running / total_energy))
        else:
            cum = [1.0 for _ in svals]
        r = target_ranks[mode]
        u_trunc = [[q_full[row][col] for col in range(r)] for row in range(dims[mode])]
        max_ortho_err = max(max_ortho_err, _orthogonality_error(u_trunc))
        factors.append(u_trunc)
        singular_values.append(svals)
        mode_energy_ratios.append(cum)

    core = list(clean)
    core_shape = dims
    for mode in range(order):
        core, core_shape = mode_product(core, core_shape, _transpose(factors[mode]), mode)

    reconstructed = list(core)
    rec_shape = core_shape
    for mode in range(order):
        reconstructed, rec_shape = mode_product(reconstructed, rec_shape, factors[mode], mode)

    orig_norm = _frobenius_norm(clean)
    diff_norm = _frobenius_norm([a - b for a, b in zip(clean, reconstructed)])
    rel_err = (diff_norm / orig_norm) if orig_norm > 0.0 else diff_norm

    return {
        "shape": list(dims),
        "ranks": list(target_ranks),
        "core_shape": list(core_shape),
        "core": core,
        "factors": factors,
        "singular_values": singular_values,
        "mode_cumulative_energy": mode_energy_ratios,
        "reconstructed": reconstructed,
        "frobenius_norm": orig_norm,
        "relative_frobenius_error": rel_err,
        "orthogonality_error": max_ortho_err,
    }


def _validate_knobs(knobs: Any) -> Tuple[List[Dict[str, str]], List[str]]:
    seq = _require_seq(knobs, "knobs")
    if len(seq) != 5:
        raise PerfTensorError(f"Resolution V 2^(5-1) design requires exactly 5 knobs, got {len(seq)}")
    normalized: List[Dict[str, str]] = []
    ids: List[str] = []
    for idx, entry in enumerate(seq):
        m = _require_mapping(entry, f"knobs[{idx}]")
        kid = m.get("id")
        if not isinstance(kid, str) or not kid.strip():
            raise PerfTensorError(f"knobs[{idx}].id must be a non-empty string")
        env_raw = m.get("env", "")
        if env_raw is None:
            env_raw = ""
        if not isinstance(env_raw, str):
            raise PerfTensorError(f"knobs[{idx}].env must be a string")
        desc_raw = m.get("desc", "")
        if desc_raw is None:
            desc_raw = ""
        if not isinstance(desc_raw, str):
            raise PerfTensorError(f"knobs[{idx}].desc must be a string")
        normalized.append({"id": kid, "env": env_raw, "desc": desc_raw})
        ids.append(kid)
    if len(set(ids)) != 5:
        raise PerfTensorError("knob ids must be 5 distinct non-empty strings")
    return normalized, ids


def _merge_env_overrides(raw_overrides: Sequence[str]) -> Tuple[Dict[str, str], List[str]]:
    """Merge env assignments sharing a key (e.g. RADV_PERFTEST=cswave32,pswave32)."""
    merged: Dict[str, List[str]] = {}
    order: List[str] = []
    for item in raw_overrides:
        if not item:
            continue
        if "=" not in item:
            raise PerfTensorError(f"env override must be KEY=VALUE, got {item!r}")
        key, val = item.split("=", 1)
        if not key:
            raise PerfTensorError(f"env override missing variable name: {item!r}")
        if key not in merged:
            merged[key] = []
            order.append(key)
        if val not in merged[key]:
            merged[key].append(val)
    env_map = {k: ",".join(merged[k]) for k in order}
    env_list = [f"{k}={env_map[k]}" for k in order]
    return env_map, env_list


def generate_resolution_v_design(
    knobs: Sequence[Mapping[str, str]] = DEFAULT_KNOBS,
) -> List[Dict[str, Any]]:
    """Generate the canonical 16-run Resolution V 2^(5-1) fractional factorial design.

    Defining relation: I = k1 * k2 * k3 * k4 * k5 (word length 5, so k5 = k1*k2*k3*k4).
    All 5 main effects and all 10 two-factor interactions are mutually orthogonal
    (main effects alias with 4FIs; 2FIs alias with 3FIs).
    """
    norm_knobs, ids = _validate_knobs(knobs)
    runs: List[Dict[str, Any]] = []
    for run_idx, base in enumerate(itertools.product((-1, 1), repeat=4)):
        k1, k2, k3, k4 = base
        k5 = k1 * k2 * k3 * k4
        levels = (k1, k2, k3, k4, k5)
        enabled = [ids[i] for i in range(5) if levels[i] == 1]
        raw_env = [norm_knobs[i]["env"] for i in range(5) if levels[i] == 1 and norm_knobs[i]["env"]]
        env_map, env_overrides = _merge_env_overrides(raw_env)
        runs.append({
            "run_id": f"r{run_idx:02d}",
            "levels": {ids[i]: levels[i] for i in range(5)},
            "enabled_knobs": enabled,
            "env_map": env_map,
            "env_overrides": env_overrides,
        })
    return runs


def analyze_resolution_v(
    runs: Sequence[Mapping[str, Any]],
    metric: str,
    knobs: Sequence[Mapping[str, str]] = DEFAULT_KNOBS,
) -> Dict[str, Any]:
    """Compute exact orthogonal main effects and 2-factor interactions for a 2^(5-1)_V design.

    Note: 1 grand mean + 5 main effects + 10 2FIs = 16 orthogonal contrasts on 16 runs,
    so the model is saturated (residual_df = 0; unexplained noise enters higher-order contrasts).
    """
    if not isinstance(metric, str) or not metric:
        raise PerfTensorError("metric name must be a non-empty string")
    norm_knobs, knob_ids = _validate_knobs(knobs)
    seq_runs = _require_seq(runs, "factorial_runs")
    if len(seq_runs) != 16:
        raise PerfTensorError(f"Resolution V 2^(5-1) analysis requires 16 runs, got {len(seq_runs)}")

    expected = {
        tuple(r["levels"][kid] for kid in knob_ids)
        for r in generate_resolution_v_design(norm_knobs)
    }

    seen: Dict[Tuple[int, ...], float] = {}
    for i, run in enumerate(seq_runs):
        rmap = _require_mapping(run, f"run[{i}]")
        levels_map = _require_mapping(rmap.get("levels"), f"run[{i}].levels")
        vec = []
        for kid in knob_ids:
            lvl = levels_map.get(kid)
            if isinstance(lvl, bool) or lvl not in (-1, 1):
                raise PerfTensorError(f"run[{i}]: level for '{kid}' must be -1 or 1, got {lvl!r}")
            vec.append(int(lvl))
        key = tuple(vec)
        if key not in expected:
            raise PerfTensorError(f"run[{i}]: level vector {key} violates defining relation I = k1*k2*k3*k4*k5")
        if key in seen:
            raise PerfTensorError(f"run[{i}]: duplicate level vector {key}")
        metrics_map = _require_mapping(rmap.get("metrics"), f"run[{i}].metrics")
        if metric not in metrics_map:
            raise PerfTensorError(f"run[{i}]: missing metric '{metric}'")
        seen[key] = _check_finite(metrics_map[metric], f"run[{i}].metrics.{metric}")

    ordered_keys = sorted(seen.keys())
    y = [seen[k] for k in ordered_keys]
    n = len(y)
    grand_mean = sum(y) / n
    if not math.isfinite(grand_mean):
        raise PerfTensorError("grand_mean overflowed float64")
    total_ss = _safe_sum_sq([val - grand_mean for val in y], "total_ss")

    main_effects: Dict[str, Dict[str, Any]] = {}
    explained_ss = 0.0
    for idx, kid in enumerate(knob_ids):
        half = sum(k[idx] * val for k, val in zip(ordered_keys, y)) / n
        ss = _safe_sum_sq([half], f"main_ss[{kid}]") * n
        explained_ss += ss
        alias_4fi = "*".join(knob_ids[j] for j in range(5) if j != idx)
        main_effects[kid] = {
            "effect": 2.0 * half,
            "half_effect": half,
            "sum_of_squares": ss,
            "variance_share": (ss / total_ss) if total_ss > 0.0 else 0.0,
            "aliased_with": alias_4fi,
        }

    two_factor: Dict[str, Dict[str, Any]] = {}
    for i, j in itertools.combinations(range(5), 2):
        half = sum((k[i] * k[j]) * val for k, val in zip(ordered_keys, y)) / n
        pair_name = f"{knob_ids[i]}*{knob_ids[j]}"
        ss = _safe_sum_sq([half], f"two_factor_ss[{pair_name}]") * n
        explained_ss += ss
        alias_3fi = "*".join(knob_ids[m] for m in range(5) if m not in (i, j))
        two_factor[pair_name] = {
            "effect": 2.0 * half,
            "half_effect": half,
            "sum_of_squares": ss,
            "variance_share": (ss / total_ss) if total_ss > 0.0 else 0.0,
            "aliased_with": alias_3fi,
        }

    residual_ss = max(0.0, total_ss - explained_ss)
    ranked_effects = sorted(
        [(name, info["effect"], info["variance_share"], "main") for name, info in main_effects.items()]
        + [(name, info["effect"], info["variance_share"], "2fi") for name, info in two_factor.items()],
        key=lambda item: (-abs(item[1]), item[0]),
    )
    return {
        "metric": metric,
        "design": "Resolution V 2^(5-1) (I = k1*k2*k3*k4*k5)",
        "runs": n,
        "saturated": True,
        "residual_df": 0,
        "grand_mean": grand_mean,
        "total_ss": total_ss,
        "explained_ss": explained_ss,
        "residual_ss": residual_ss,
        "main_effects": main_effects,
        "two_factor_interactions": two_factor,
        "ranked_effects": [
            {"term": t, "effect": e, "variance_share": s, "kind": k}
            for t, e, s, k in ranked_effects
        ],
    }


def _standardize(vec: Sequence[float], label: str) -> Tuple[List[float], float]:
    n = len(vec)
    mean = sum(vec) / n
    if not math.isfinite(mean):
        raise PerfTensorError(f"{label}: mean overflowed float64")
    centered = [v - mean for v in vec]
    ss = _safe_sum_sq(centered, label)
    norm = math.sqrt(ss)
    if norm == 0.0:
        return [0.0] * n, 0.0
    return [v / norm for v in centered], norm


def _dot(a: Sequence[float], b: Sequence[float]) -> float:
    return sum(x * y for x, y in zip(a, b))


def _project_subspace_r2(target_unit: Sequence[float], basis_cols: Sequence[Sequence[float]]) -> Tuple[float, int]:
    """Return (R^2, subspace_rank) via two-pass reorthogonalized modified Gram-Schmidt (DGKS)."""
    ortho: List[List[float]] = []
    for col in basis_cols:
        v = list(col)
        for _ in range(2):
            for q in ortho:
                proj = _dot(q, v)
                if proj != 0.0:
                    for idx in range(len(v)):
                        v[idx] -= proj * q[idx]
        norm = math.sqrt(_safe_sum_sq(v, "subspace_basis"))
        if norm > 1e-10:
            ortho.append([x / norm for x in v])
    r2 = sum(_dot(q, target_unit) ** 2 for q in ortho)
    return min(1.0, max(0.0, r2)), len(ortho)


def attribute_telemetry_variance(
    samples: Sequence[Mapping[str, Any]],
    targets: Sequence[str] = ("avg_fps", "p1_low_fps"),
) -> Dict[str, Any]:
    """Attribute target metric variance across clock/thermal, CPU/submit, paging, and GPU efficiency."""
    seq_samples = _require_seq(samples, "samples")
    seq_targets = _require_seq(targets, "targets")
    if len(seq_samples) < 2:
        raise PerfTensorError(f"telemetry attribution requires at least 2 samples, got {len(seq_samples)}")
    sample_maps = [_require_mapping(s, f"samples[{i}]") for i, s in enumerate(seq_samples)]
    target_names: List[str] = []
    for idx, t in enumerate(seq_targets):
        if not isinstance(t, str) or not t:
            raise PerfTensorError(f"targets[{idx}] must be a non-empty string")
        target_names.append(t)

    cols: Dict[str, List[float]] = {}
    all_keys = set(target_names)
    for _, names in BOTTLENECK_GROUPS:
        all_keys.update(names)

    for key in sorted(all_keys):
        present = [i for i, s in enumerate(sample_maps) if key in s]
        if len(present) == len(sample_maps):
            cols[key] = [_check_finite(s[key], f"samples[{i}].{key}") for i, s in enumerate(sample_maps)]
        elif present:
            raise PerfTensorError(f"telemetry metric '{key}' is missing in some samples")

    unit_cols: Dict[str, Tuple[List[float], float]] = {k: _standardize(v, f"telemetry.{k}") for k, v in cols.items()}
    result: Dict[str, Any] = {"sample_count": len(sample_maps), "targets": {}}

    for target in target_names:
        if target not in unit_cols:
            continue
        t_unit, t_norm = unit_cols[target]
        if t_norm == 0.0:
            result["targets"][target] = {
                "variance": 0.0,
                "full_explained_r2": 0.0,
                "active_predictor_rank": 0,
                "residual_df": len(sample_maps) - 1,
                "metric_correlations": {},
                "group_marginal_r2": {g: 0.0 for g, _ in BOTTLENECK_GROUPS},
                "group_unique_r2": {g: 0.0 for g, _ in BOTTLENECK_GROUPS},
                "dominant_group": "constant",
            }
            continue

        correlations: Dict[str, float] = {}
        group_vecs: Dict[str, List[List[float]]] = {}
        for gname, members in BOTTLENECK_GROUPS:
            gcols: List[List[float]] = []
            for m in members:
                if m == target:
                    continue  # Never regress a target onto itself.
                if m in unit_cols:
                    u, norm = unit_cols[m]
                    correlations[m] = _dot(t_unit, u) if norm > 0.0 else 0.0
                    if norm > 0.0:
                        gcols.append(u)
            group_vecs[gname] = gcols

        marginal: Dict[str, float] = {}
        for g, vecs in group_vecs.items():
            r2_g, _ = _project_subspace_r2(t_unit, vecs)
            marginal[g] = r2_g
        all_vecs = [vec for _, vecs in group_vecs.items() for vec in vecs]
        full_r2, full_rank = _project_subspace_r2(t_unit, all_vecs)
        unique: Dict[str, float] = {}
        for gname, _ in BOTTLENECK_GROUPS:
            others = [vec for og, vecs in group_vecs.items() if og != gname for vec in vecs]
            other_r2, _ = _project_subspace_r2(t_unit, others)
            unique[gname] = max(0.0, full_r2 - other_r2)

        best_marginal = max(marginal.values()) if marginal else 0.0
        if best_marginal <= 1e-12:
            dominant = "unexplained"
        else:
            dominant = max(marginal.items(), key=lambda item: (item[1], unique[item[0]]))[0]

        variance = (t_norm * t_norm) / len(sample_maps)
        if not math.isfinite(variance):
            raise PerfTensorError(f"variance for target '{target}' overflowed float64")
        result["targets"][target] = {
            "variance": variance,
            "full_explained_r2": full_r2,
            "active_predictor_rank": full_rank,
            "residual_df": max(0, len(sample_maps) - 1 - full_rank),
            "metric_correlations": correlations,
            "group_marginal_r2": marginal,
            "group_unique_r2": unique,
            "dominant_group": dominant,
        }
    return result


def analyze_document(doc: Mapping[str, Any], ranks: Optional[Sequence[int]] = None) -> Dict[str, Any]:
    """Run all applicable multilinear analyses on a profiling input JSON document."""
    dmap = _require_mapping(doc, "input")
    out: Dict[str, Any] = {}
    if "factorial_runs" in dmap:
        knobs = dmap["knobs"] if "knobs" in dmap else DEFAULT_KNOBS
        raw_metrics = dmap["factorial_metrics"] if "factorial_metrics" in dmap else ["avg_fps", "p1_low_fps", "fps_per_mhz"]
        metrics = list(_require_seq(raw_metrics, "factorial_metrics"))
        if not metrics:
            raise PerfTensorError("factorial_metrics must be a non-empty list of metric names")
        out["factorial"] = {
            m: analyze_resolution_v(dmap["factorial_runs"], m, knobs=knobs)
            for m in metrics
        }
        fac_samples = [
            r["metrics"]
            for r in _require_seq(dmap["factorial_runs"], "factorial_runs")
            if isinstance(r, Mapping) and isinstance(r.get("metrics"), Mapping)
        ]
        if len(fac_samples) >= 2:
            attr_key = "factorial_telemetry_attribution" if "samples" in dmap else "telemetry_attribution"
            out[attr_key] = attribute_telemetry_variance(fac_samples)
    if "samples" in dmap:
        out["telemetry_attribution"] = attribute_telemetry_variance(dmap["samples"])
    if "tensor" in dmap:
        t = _require_mapping(dmap["tensor"], "tensor")
        if "values" not in t or "shape" not in t:
            raise PerfTensorError("'tensor' must be an object with 'values' and 'shape'")
        out["hosvd"] = hosvd(t["values"], t["shape"], ranks=ranks if ranks is not None else t.get("ranks"))
    if not out:
        raise PerfTensorError("input document contains none of 'factorial_runs', 'samples', or 'tensor'")
    return out


def _parse_ranks(raw: Optional[str]) -> Optional[List[int]]:
    if raw is None:
        return None
    parts = raw.split(",")
    if not parts or any(not p.strip() for p in parts):
        raise PerfTensorError(f"invalid --ranks value {raw!r}: expected comma-separated positive integers")
    ranks: List[int] = []
    for p in parts:
        try:
            val = int(p.strip())
        except ValueError as exc:
            raise PerfTensorError(f"invalid --ranks value {raw!r}: expected positive integers") from exc
        if val <= 0:
            raise PerfTensorError(f"invalid --ranks value {raw!r}: ranks must be positive integers")
        ranks.append(val)
    return ranks


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_plan = sub.add_parser("plan", help="Emit the 16-run Resolution V 2^(5-1) profiling matrix")
    p_plan.add_argument("--out", help="Optional output JSON path")

    p_analyze = sub.add_parser("analyze", help="Analyze factorial runs, telemetry samples, and/or tensor data")
    p_analyze.add_argument("--input", required=True, help="Input JSON file")
    p_analyze.add_argument("--ranks", help="Optional comma-separated positive Tucker ranks for HOSVD")
    p_analyze.add_argument("--out", help="Optional output JSON path")

    args = parser.parse_args(argv)
    try:
        if args.cmd == "plan":
            payload = {
                "design": "Resolution V 2^(5-1)",
                "defining_relation": "I = k1*k2*k3*k4*k5",
                "knobs": [dict(k) for k in DEFAULT_KNOBS],
                "telemetry_metrics": list(TELEMETRY_METRICS),
                "runs": generate_resolution_v_design(DEFAULT_KNOBS),
            }
            rendered = json.dumps(payload, indent=2, sort_keys=False, allow_nan=False) + "\n"
            if args.out:
                out_path = Path(args.out)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(rendered, encoding="utf-8")
            else:
                sys.stdout.write(rendered)
            return 0

        raw_text = Path(args.input).read_text(encoding="utf-8")
        doc = json.loads(raw_text)
        ranks = _parse_ranks(args.ranks)
        report = analyze_document(doc, ranks=ranks)
        rendered = json.dumps(report, indent=2, sort_keys=False, allow_nan=False) + "\n"
        if args.out:
            out_path = Path(args.out)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(rendered, encoding="utf-8")
        else:
            sys.stdout.write(rendered)
        return 0
    except (OSError, json.JSONDecodeError, PerfTensorError, ValueError, OverflowError) as exc:
        sys.stderr.write(f"perf_tensor: error: {exc}\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
