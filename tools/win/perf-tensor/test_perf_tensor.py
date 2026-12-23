# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Host unit tests for tools/win/perf-tensor/perf_tensor.py."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import perf_tensor as pt  # noqa: E402


class ResolutionVTests(unittest.TestCase):
    def test_design_has_16_orthogonal_runs_exact_relation_and_merged_env_keys(self):
        runs = pt.generate_resolution_v_design()
        self.assertEqual(len(runs), 16)
        ids = [k["id"] for k in pt.DEFAULT_KNOBS]
        vectors = [tuple(r["levels"][kid] for kid in ids) for r in runs]
        self.assertEqual(len(set(vectors)), 16)
        for vec in vectors:
            prod = 1
            for v in vec:
                prod *= v
            self.assertEqual(prod, 1)

        # Verify shared env keys (RADV_PERFTEST=cswave32,pswave32) are comma-merged with no duplicate keys.
        merged_count = 0
        for r in runs:
            keys = [ov.split("=", 1)[0] for ov in r["env_overrides"]]
            self.assertEqual(len(keys), len(set(keys)), r["env_overrides"])
            if r["levels"]["cswave32"] == 1 and r["levels"]["pswave32"] == 1:
                self.assertEqual(r["env_map"]["RADV_PERFTEST"], "cswave32,pswave32")
                self.assertIn("RADV_PERFTEST=cswave32,pswave32", r["env_overrides"])
                merged_count += 1
            if r["levels"]["deferred_replay_off"] == 1:
                self.assertEqual(r["env_map"]["AMDGPU_WDDM_D3D12_EXPERIMENT"], "deferred-replay-off")
        self.assertEqual(merged_count, 4)

        # Main effects and 2FIs are mutually orthogonal across all 16 runs (Resolution V).
        cols = [[v[i] for v in vectors] for i in range(5)]
        for i in range(5):
            for j in range(i + 1, 5):
                cols.append([v[i] * v[j] for v in vectors])
        for a in range(len(cols)):
            self.assertEqual(sum(cols[a]), 0)
            for b in range(a + 1, len(cols)):
                self.assertEqual(sum(x * y for x, y in zip(cols[a], cols[b])), 0)

    def test_default_knobs_are_immutable(self):
        with self.assertRaises(TypeError):
            pt.DEFAULT_KNOBS[0]["id"] = "mutated"  # type: ignore[index]

    def test_recovers_planted_main_effects_and_two_factor_interactions_and_flags_saturation(self):
        runs = pt.generate_resolution_v_design()
        ids = [k["id"] for k in pt.DEFAULT_KNOBS]
        mu = 52.0
        beta_main = [3.5, -1.25, 2.0, 0.75, -0.5]
        beta_01 = 1.5
        beta_02 = -0.8
        beta_34 = 0.6
        measured = []
        for r in runs:
            lv = [r["levels"][kid] for kid in ids]
            y = (
                mu
                + sum(b * x for b, x in zip(beta_main, lv))
                + beta_01 * lv[0] * lv[1]
                + beta_02 * lv[0] * lv[2]
                + beta_34 * lv[3] * lv[4]
            )
            measured.append({"run_id": r["run_id"], "levels": r["levels"], "metrics": {"avg_fps": y}})

        res = pt.analyze_resolution_v(measured, "avg_fps")
        self.assertTrue(res["saturated"])
        self.assertEqual(res["residual_df"], 0)
        self.assertIn("Resolution V", res["design"])
        self.assertAlmostEqual(res["grand_mean"], mu, places=12)
        for idx, kid in enumerate(ids):
            self.assertAlmostEqual(res["main_effects"][kid]["effect"], 2.0 * beta_main[idx], places=12)
        self.assertAlmostEqual(res["two_factor_interactions"][f"{ids[0]}*{ids[1]}"]["effect"], 2.0 * beta_01, places=12)
        self.assertAlmostEqual(res["two_factor_interactions"][f"{ids[0]}*{ids[2]}"]["effect"], 2.0 * beta_02, places=12)
        self.assertAlmostEqual(res["two_factor_interactions"][f"{ids[3]}*{ids[4]}"]["effect"], 2.0 * beta_34, places=12)
        self.assertEqual(res["ranked_effects"][0]["term"], ids[0])

    def test_rejects_incomplete_duplicate_bad_relation_nan_and_overflow(self):
        runs = pt.generate_resolution_v_design()
        good = [{"levels": dict(r["levels"]), "metrics": {"avg_fps": 40.0}} for r in runs]
        with self.assertRaises(pt.PerfTensorError):
            pt.analyze_resolution_v(good[:-1], "avg_fps")
        dup = list(good)
        dup[-1] = dict(good[0])
        with self.assertRaises(pt.PerfTensorError):
            pt.analyze_resolution_v(dup, "avg_fps")
        bad_rel = [dict(r, levels=dict(r["levels"])) for r in good]
        bad_rel[0]["levels"][pt.DEFAULT_KNOBS[4]["id"]] *= -1
        with self.assertRaises(pt.PerfTensorError):
            pt.analyze_resolution_v(bad_rel, "avg_fps")
        bad_nan = [dict(r, metrics=dict(r["metrics"])) for r in good]
        bad_nan[3]["metrics"]["avg_fps"] = float("nan")
        with self.assertRaises(pt.PerfTensorError):
            pt.analyze_resolution_v(bad_nan, "avg_fps")
        bad_ovf = [dict(r, metrics={"avg_fps": 1e200 if i == 0 else 0.0}) for i, r in enumerate(good)]
        with self.assertRaises(pt.PerfTensorError):
            pt.analyze_resolution_v(bad_ovf, "avg_fps")


class HosvdTests(unittest.TestCase):
    def test_unfold_fold_roundtrip_on_4th_order_tensor_and_bool_mode_rejected(self):
        shape = (2, 3, 2, 4)
        values = [float(i + 1) * 0.25 for i in range(2 * 3 * 2 * 4)]
        for mode in range(len(shape)):
            mat = pt.unfold(values, shape, mode)
            rebuilt = pt.fold(mat, shape, mode)
            self.assertEqual(rebuilt, values)
        with self.assertRaises(pt.PerfTensorError):
            pt.unfold(values, shape, True)  # type: ignore[arg-type]
        with self.assertRaises(pt.PerfTensorError):
            pt.fold([[1.0, 2.0]], (1, 2), False)  # type: ignore[arg-type]
        with self.assertRaises(pt.PerfTensorError):
            pt.mode_product([1.0, 2.0], (2,), [[1.0, 0.0]], False)  # type: ignore[arg-type]

    def test_jacobi_resolves_scale_disparate_blocks_and_raises_on_non_convergence(self):
        mat = [
            [1e13, 0.0, 0.0],
            [0.0, 1.0, 0.5],
            [0.0, 0.5, 1.0],
        ]
        eigvals, _ = pt.jacobi_eigh(mat)
        self.assertAlmostEqual(eigvals[0], 1e13, delta=1e1)
        self.assertAlmostEqual(eigvals[1], 1.5, places=10)
        self.assertAlmostEqual(eigvals[2], 0.5, places=10)
        big_vals, _ = pt.jacobi_eigh([[1e200, 0.5e200], [0.5e200, 1e200]])
        self.assertAlmostEqual(big_vals[0] / 1e200, 1.5, places=10)
        self.assertAlmostEqual(big_vals[1] / 1e200, 0.5, places=10)
        with self.assertRaises(pt.PerfTensorError):
            pt.jacobi_eigh(mat, tol=0.0)
        with self.assertRaises(pt.PerfTensorError):
            pt.jacobi_eigh(mat, max_sweeps=0)
        hard = [
            [1.0, 0.9, 0.8, 0.7],
            [0.9, 2.0, 0.6, 0.5],
            [0.8, 0.6, 3.0, 0.4],
            [0.7, 0.5, 0.4, 4.0],
        ]
        with self.assertRaises(pt.PerfTensorError):
            pt.jacobi_eigh(hard, tol=1e-14, max_sweeps=1)

    def test_exact_rank1_4th_order_tensor_and_orthonormality(self):
        a = [1.0, 2.0]
        b = [3.0, -1.0, 2.0]
        c = [0.5, 1.5, -0.5, 1.0]
        d = [2.0, -3.0]
        shape = (len(a), len(b), len(c), len(d))
        values = [ai * bj * ck * dl for ai in a for bj in b for ck in c for dl in d]
        res = pt.hosvd(values, shape, ranks=(1, 1, 1, 1))
        self.assertLess(res["orthogonality_error"], 1e-11)
        self.assertLess(res["relative_frobenius_error"], 1e-11)
        for svals in res["singular_values"]:
            self.assertGreater(svals[0], 0.0)
            for tail in svals[1:]:
                self.assertLess(tail, 1e-6 * svals[0])

    def test_full_rank_and_truncated_coupled_tensor_monotonic_error(self):
        shape = (3, 3, 4)
        values = [
            3.0 * (i + 1) * (j + 1) * (k + 1)
            + 0.7 * math.sin(i * 1.3 + k * 0.9)
            + 0.25 * math.cos(j * 1.7 - k * 0.5)
            for i in range(shape[0])
            for j in range(shape[1])
            for k in range(shape[2])
        ]
        full = pt.hosvd(values, shape)
        self.assertLess(full["orthogonality_error"], 1e-11)
        self.assertLess(full["relative_frobenius_error"], 1e-11)
        r2 = pt.hosvd(values, shape, ranks=(2, 2, 2))
        r1 = pt.hosvd(values, shape, ranks=(1, 1, 1))
        self.assertLessEqual(full["relative_frobenius_error"], r2["relative_frobenius_error"] + 1e-12)
        self.assertLess(r2["relative_frobenius_error"], r1["relative_frobenius_error"])
        self.assertEqual(r2, pt.hosvd(values, shape, ranks=(2, 2, 2)))

    def test_hosvd_rejects_bad_shape_ranks_and_nonfinite(self):
        with self.assertRaises(pt.PerfTensorError):
            pt.hosvd([1.0, 2.0, 3.0], (2, 2))
        with self.assertRaises(pt.PerfTensorError):
            pt.hosvd([1.0, 2.0, 3.0, 4.0], (2, 2), ranks=(3, 2))
        with self.assertRaises(pt.PerfTensorError):
            pt.hosvd([1.0, float("inf"), 3.0, 4.0], (2, 2))


class TelemetryAttributionTests(unittest.TestCase):
    def test_identifies_clock_bound_and_paging_bound_targets(self):
        samples = []
        for i in range(16):
            mhz = 1200.0 + 40.0 * i
            faults = 25000.0 if (i % 4 == 0) else 500.0
            ddi_ms = 2.0 + 0.05 * (i % 3)
            eff = 0.0325
            avg_fps = mhz * eff
            p1_low = 35.0 - 0.0006 * faults + 0.001 * mhz
            samples.append({
                "avg_fps": avg_fps,
                "p1_low_fps": p1_low,
                "fps_per_mhz": eff,
                "mean_gfx_mhz": mhz,
                "grbm_busy_pct": 98.0,
                "cp_idle_pct": 1.0,
                "tctl_c": 70.0 + 0.5 * i,
                "smu_gfx_c": 60.0 + 0.4 * i,
                "socket_w": 75.0 + 1.5 * i,
                "ddi_cpu_ms": ddi_ms,
                "submits_per_frame": 12.0,
                "page_faults_per_s": faults,
            })
        attr = pt.attribute_telemetry_variance(samples)
        self.assertEqual(attr["targets"]["avg_fps"]["dominant_group"], "clock_thermal")
        self.assertGreater(attr["targets"]["avg_fps"]["group_marginal_r2"]["clock_thermal"], 0.99)
        self.assertEqual(attr["targets"]["p1_low_fps"]["dominant_group"], "memory_paging")
        self.assertGreater(attr["targets"]["p1_low_fps"]["group_unique_r2"]["memory_paging"], 0.90)

    def test_unexplained_constant_and_self_predictor_exclusion(self):
        # Zero explained variance must report 'unexplained', never blame 'clock_thermal'.
        attr_none = pt.attribute_telemetry_variance([{"avg_fps": 50.0}, {"avg_fps": 60.0}])
        self.assertEqual(attr_none["targets"]["avg_fps"]["dominant_group"], "unexplained")
        self.assertEqual(attr_none["targets"]["avg_fps"]["full_explained_r2"], 0.0)

        # Constant target keeps consistent schema including full_explained_r2.
        attr_const = pt.attribute_telemetry_variance([{"avg_fps": 50.0}, {"avg_fps": 50.0}])
        self.assertEqual(attr_const["targets"]["avg_fps"]["dominant_group"], "constant")
        self.assertIn("full_explained_r2", attr_const["targets"]["avg_fps"])

        # Self-predictor (fps_per_mhz as target) must not regress against itself.
        attr_self = pt.attribute_telemetry_variance(
            [{"fps_per_mhz": 0.030, "grbm_busy_pct": 98.0}, {"fps_per_mhz": 0.035, "grbm_busy_pct": 98.0}],
            targets=("fps_per_mhz",),
        )
        self.assertNotIn("fps_per_mhz", attr_self["targets"]["fps_per_mhz"]["metric_correlations"])
        self.assertEqual(attr_self["targets"]["fps_per_mhz"]["dominant_group"], "unexplained")

        # Overflowing telemetry variance must fail closed.
        with self.assertRaises(pt.PerfTensorError):
            pt.attribute_telemetry_variance([{"avg_fps": 0.0}, {"avg_fps": 1e155}])


class CliTests(unittest.TestCase):
    def test_cli_plan_analyze_both_samples_and_malformed_inputs(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("BC250_TEST_OUT")) as tmp:
            plan_path = Path(tmp) / "plan.json"
            in_path = Path(tmp) / "input.json"
            out_path = Path(tmp) / "report.json"

            done = subprocess.run(
                [sys.executable, "-I", str(HERE / "perf_tensor.py"), "plan", "--out", str(plan_path)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(done.returncode, 0, done.stderr)
            plan = json.loads(plan_path.read_text(encoding="utf-8"))
            self.assertEqual(len(plan["runs"]), 16)

            for idx, r in enumerate(plan["runs"]):
                k1 = r["levels"]["no_descriptor_heap"]
                k2 = r["levels"]["sw_vrs_off"]
                mhz = 1800.0
                avg = 55.0 + 2.5 * k1 + 1.0 * k2 + 0.5 * k1 * k2
                r["metrics"] = {
                    "avg_fps": avg,
                    "p1_low_fps": avg - 10.0,
                    "fps_per_mhz": avg / mhz,
                    "mean_gfx_mhz": mhz,
                    "grbm_busy_pct": 98.0,
                    "cp_idle_pct": 2.0 - 0.2 * k1,
                    "tctl_c": 78.0 + 0.1 * idx,
                    "smu_gfx_c": 68.0,
                    "socket_w": 95.0,
                    "ddi_cpu_ms": 3.0 - 0.3 * k1,
                    "submits_per_frame": 14.0,
                    "page_faults_per_s": 400.0,
                }
            payload = {
                "factorial_runs": plan["runs"],
                "samples": [
                    {"avg_fps": 40.0, "mean_gfx_mhz": 1200.0},
                    {"avg_fps": 60.0, "mean_gfx_mhz": 1800.0},
                ],
                "tensor": {
                    "shape": [2, 2, 4],
                    "values": [float(r["metrics"]["avg_fps"]) for r in plan["runs"]],
                },
            }
            in_path.write_text(json.dumps(payload), encoding="utf-8")

            done2 = subprocess.run(
                [
                    sys.executable, "-I", str(HERE / "perf_tensor.py"),
                    "analyze", "--input", str(in_path), "--ranks", "2,2,2", "--out", str(out_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(done2.returncode, 0, done2.stderr)
            rep = json.loads(out_path.read_text(encoding="utf-8"))
            self.assertAlmostEqual(rep["factorial"]["avg_fps"]["main_effects"]["no_descriptor_heap"]["effect"], 5.0, places=9)
            self.assertAlmostEqual(
                rep["factorial"]["avg_fps"]["two_factor_interactions"]["no_descriptor_heap*sw_vrs_off"]["effect"],
                1.0,
                places=9,
            )
            self.assertIn("factorial_telemetry_attribution", rep)
            self.assertEqual(rep["telemetry_attribution"]["sample_count"], 2)
            self.assertLess(rep["hosvd"]["orthogonality_error"], 1e-11)

            # Every malformed JSON shape must exit 1 with clean error message (never raw traceback).
            malformed_cases = [
                ({"tensor": {"shape": 4, "values": [1, 2, 3, 4]}}, []),
                ({"tensor": {"shape": [2, 2], "values": 4}}, []),
                ({"tensor": {"shape": [2, 2], "values": [1, 2, 3, 4], "ranks": 2}}, []),
                ({"factorial_runs": [], "knobs": 123}, []),
                ({"factorial_runs": [], "knobs": [{}, {}, {}, {}, {}]}, []),
                ({"factorial_runs": [], "knobs": [1, 2, 3, 4, 5]}, []),
                ({"factorial_runs": [], "knobs": [{"id": None}, {"id": "b"}, {"id": "c"}, {"id": "d"}, {"id": "e"}]}, []),
                ({"factorial_runs": None}, []),
                ({"factorial_runs": [None] * 16}, []),
                ({"factorial_runs": plan["runs"], "factorial_metrics": "avg_fps"}, []),
                ({"samples": 123}, []),
                ({"samples": [None, None]}, []),
                ({"samples": [{"avg_fps": 1.0}, {"avg_fps": 2.0}]}, ["--ranks", "2,,2"]),
                ({"samples": [{"avg_fps": 1.0}, {"avg_fps": 2.0}]}, ["--ranks", "0,-1"]),
            ]
            for idx, (bad_doc, extra_args) in enumerate(malformed_cases):
                bad_path = Path(tmp) / f"bad_{idx}.json"
                bad_path.write_text(json.dumps(bad_doc), encoding="utf-8")
                fail = subprocess.run(
                    [sys.executable, "-I", str(HERE / "perf_tensor.py"), "analyze", "--input", str(bad_path), *extra_args],
                    capture_output=True, text=True, check=False,
                )
                self.assertNotEqual(fail.returncode, 0, f"case {idx} unexpectedly succeeded")
                self.assertIn("perf_tensor: error:", fail.stderr, f"case {idx} leaked traceback: {fail.stderr}")
                self.assertNotIn("Traceback", fail.stderr, f"case {idx} leaked traceback: {fail.stderr}")


if __name__ == "__main__":
    unittest.main()
