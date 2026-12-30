# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Offline check of the r3 D3D12 diagnostic report before hardware review."""
import json
import math
import sys
from copy import deepcopy
from statistics import median


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


SCENE_FLAGS = ("traffic_shadows", "no_car_beads", "previous_body", "car_finish",
               "street_surfaces", "glass_facades", "road_filter", "wet_asphalt",
               "night_light", "traffic_lights", "tire_spray", "rail_brackets",
               "no_motion", "no_paint_reflection")
OPAQUE_FIELDS = ("vrs_opaque_ps_invocations", "vrs_map_interval_us")
BLOOM_FIELDS = ("vrs_bloom_ps_invocations", "vrs_bloom_interval_us")


def check(report):
    off, requested = report["results"]
    bloom = off.get("vrs_target") == "bloom"
    counter_key, timer_key = BLOOM_FIELDS if bloom else OPAQUE_FIELDS
    other_fields = OPAQUE_FIELDS if bloom else BLOOM_FIELDS
    prefix = "diagnostic_bloom_" if bloom else "diagnostic_"
    control = bloom and requested["segment"] == prefix + "1x1"
    second = "1x1" if control else "requested"
    for key in ("api", "gpu", "vendor_id", "device_id", "width", "height",
                "preset", "shader_model", "suite_hash"):
        require(key in off and key in requested and off[key] == requested[key], key)
    require(off.get("foliage") in ("off", "a", "b") and
            off["foliage"] == requested.get("foliage"), "foliage")
    require(isinstance(off.get("time_of_day"), str) and off["time_of_day"] and
            off["time_of_day"] == requested.get("time_of_day"), "time of day")
    for key in SCENE_FLAGS:
        require(type(off.get(key)) is bool and off[key] is requested.get(key), key)
    require(off["api"].lower() == "d3d12", "api")
    for run, enabled in ((off, False), (requested, True)):
        require(run["ok"] is True and run["valid"] is True, "invalid pass")
        require(run.get("vrs_target") == "bloom" if bloom else "vrs_target" not in run, "target")
        require(run["segment"] == prefix + (second if enabled else "off"), "order")
        require(run["vrs_requested"] is enabled and run["vrs_diagnostics"] is True, "mode")
        require(run["vrs_outside_release_score"] is True, "score")
        require(run["vrs_fps_change_percent"] is None, "claim")
        require(run["avg_fps"] is None and all(s["avg_fps"] is None for s in run["scenes"]), "fps")
        require(run["fixed_step"] is True and run["drive_frames"] == 180 and
                run["from_seconds"] == 0, "route")
        require(all(type(f["step"]) is int and f["step"] == f["frame"] and
                    f["capture"] is False for f in run["frames"]), "camera or capture")
        require(run["vrs_first_frame"] == 60 and run["vrs_measured_frames"] == 120, "window")
        require([f["frame"] for f in run["frames"]] == list(range(60, 180)), "frames")
        image = run["vrs_image_comparison"]
        if enabled:
            require(isinstance(image, dict) and image["frames"] == [60, 120, 179], "sample frames")
            require(image["worst_frame"] in image["frames"], "worst frame")
            mean, worst = image["mean_rgb_mae_8bit"], image["worst_rgb_mae_8bit"]
            require(all(type(v) in (float, int) for v in (mean, worst)) and
                    0 <= mean <= worst <= 255, "image error")
            if bloom or "max_channel_error_8bit" in image or "max_channel_frame" in image:
                peak = image.get("max_channel_error_8bit")
                require(type(peak) is int and worst <= peak <= 255 and
                        image.get("max_channel_frame") in image["frames"], "peak channel error")
                require(not control or peak == 0, "1x1 RGB mismatch")
        else:
            require(image is None, "unexpected comparison")
        require(run["vrs_execution"] == "unknown", "unproven implementation")
        require(run["vrs_map_cost_included"] is (enabled and not bloom), "map cost")
        require(all(key not in run for key in other_fields), "mixed counters")
        counts = run.get(counter_key)
        require(isinstance(counts, list) and len(counts) == 120, "counter length")
        require(all(type(n) is int and 0 < n < 2**64 for n in counts), "counter value")
        intervals = run.get(timer_key)  # Optional for older runs and devices without timers.
        if intervals is not None:
            require(isinstance(intervals, list) and len(intervals) == 120, "interval length")
            require(all(type(t) in (float, int) and 0 <= t < math.inf for t in intervals),
                    "interval value")
        w, h = run["width"], run["height"]
        require(all(type(d) is int and d > 0 for d in (w, h)), "extent")
        tile = run["vrs_tile_size_px"]
        coarse = run["vrs_requested_2x2_tiles"]
        masks = run["vrs_opaque_rate_masks"]
        samples = run["vrs_2x2_sample_xy"]
        if bloom:
            # A per-draw request provides no rate image or shader observations.
            require(all(v is None for v in (tile, coarse, masks, samples)), "unexpected map evidence")
            require(run["vrs_usage_verified"] is False, "shader claim")
            require(run["vrs_usage"] == ("unverified" if enabled else "off"), "usage")
            continue
        if enabled:
            require(type(tile) is int and tile > 0, "tile size")
            limit = ((w + tile - 1) // tile) * ((h + tile - 1) // tile)
            require(isinstance(coarse, list) and len(coarse) == 120, "map length")
            require(all(type(n) is int and 0 <= n <= limit for n in coarse), "tile count")
        else:
            require(tile is None and coarse is None, "unexpected rate map")
        require(isinstance(masks, list) and len(masks) == 120, "shader observations")
        require(isinstance(samples, list) and len(samples) == 120, "sample length")
        for i, mask in enumerate(masks):
            require(type(mask) is int and mask in (1, 2, 3), "missing or unknown shader rate")
            require(mask == 1 or (enabled and coarse[i] > 0), "unexpected 2x2")
            point = samples[i]
            if mask & 2:
                require(isinstance(point, list) and len(point) == 2 and
                        all(type(d) is int for d in point) and
                        0 <= point[0] < w and 0 <= point[1] < h, "sample position")
            else:
                require(point is None, "unexpected position")
        require(run["vrs_usage_verified"] is any(m & 2 for m in masks), "shader claim")
        usage = ("off" if not enabled else "observed_2x2" if run["vrs_usage_verified"]
                 else "requested_but_unobserved" if any(coarse) else "full_rate_only")
        require(run["vrs_usage"] == usage, "usage")

    return [sum(r[counter_key]) for r in (off, requested)]


def ps_reduction_percent(off, requested):
    return 100 * (off - requested) / off


def paired_counts(report):
    """Report observed counters, without attributing a change to VRS."""
    totals = check(report)
    off, requested = report["results"]
    bloom = off.get("vrs_target") == "bloom"
    counter_key, timer_key = BLOOM_FIELDS if bloom else OPAQUE_FIELDS
    rows = []
    timings_off = off.get(timer_key)
    timings_on = requested.get(timer_key)
    for i, (before, after) in enumerate(zip(off[counter_key], requested[counter_key])):
        row = dict(frame=i + 60, ps_off=before, ps_requested=after, ps_change=after - before)
        if not bloom:
            mask = requested["vrs_opaque_rate_masks"][i]
            row.update(requested_2x2_tiles=requested["vrs_requested_2x2_tiles"][i],
                       observed_2x2=bool(mask & 2), observed_1x1=bool(mask & 1))
        if timings_off and timings_on:
            row.update(interval_off_us=timings_off[i], interval_requested_us=timings_on[i],
                       interval_change_us=timings_on[i] - timings_off[i])
        rows.append(row)
    if bloom:
        return dict(frames=rows, vrs_target="bloom", usage_verified=False, execution="unknown",
                    segment=requested["segment"],
                    ps_off=totals[0], ps_requested=totals[1],
                    ps_reduction_percent=ps_reduction_percent(*totals),
                    median_interval_change_us=median(r["interval_change_us"] for r in rows)
                    if timings_off and timings_on else None,
                    vrs_image_comparison=requested["vrs_image_comparison"])
    return dict(frames=rows,
                frames_observing_2x2=sum(r["observed_2x2"] for r in rows),
                requested_but_unobserved=[r["frame"] for r in rows
                                          if r["requested_2x2_tiles"] and not r["observed_2x2"]],
                frames_requesting_2x2=sum(r["requested_2x2_tiles"] > 0 for r in rows),
                fewer_ps_with_request=sum(r["requested_2x2_tiles"] > 0 and
                                          r["ps_change"] < 0 for r in rows),
                changed_ps_without_request=[r["frame"] for r in rows
                                              if not r["requested_2x2_tiles"] and r["ps_change"]],
                usage_verified=requested["vrs_usage_verified"], execution="unknown")


def expect_invalid(pair, changes):
    off, on = pair["results"]
    for key, value in changes:
        trial = on.copy()
        trial[key] = value
        try:
            check(dict(results=[off, trial]))
        except ValueError:
            continue
        raise RuntimeError(key)


def test_bloom(pair):
    bloom = deepcopy(pair)
    off, on = bloom["results"]
    for run, label, usage in ((off, "off", "off"), (on, "requested", "unverified")):
        run.update(vrs_target="bloom", segment="diagnostic_bloom_" + label,
                   vrs_usage=usage, vrs_map_cost_included=False,
                   vrs_bloom_ps_invocations=run.pop("vrs_opaque_ps_invocations"),
                   vrs_bloom_interval_us=None, vrs_opaque_rate_masks=None, vrs_2x2_sample_xy=None,
                   vrs_tile_size_px=None, vrs_requested_2x2_tiles=None)
    original = on["vrs_image_comparison"]
    on["vrs_image_comparison"] = dict(original, max_channel_error_8bit=5, max_channel_frame=120)
    equal = paired_counts(bloom)
    require(equal["ps_reduction_percent"] == 0 and equal["median_interval_change_us"] is None,
            "equal bloom counts without timers")
    off["vrs_bloom_interval_us"] = [5]*120
    on["vrs_bloom_interval_us"] = [3.5]*119 + [10]
    on["vrs_bloom_ps_invocations"] = [5]*119 + [17]
    counts = paired_counts(bloom)
    require(counts["ps_off"] == 1200 and counts["ps_requested"] == 612 and
            counts["ps_reduction_percent"] == 49 and counts["median_interval_change_us"] == -1.5,
            "bloom totals and paired median")
    last = counts["frames"][-1]
    require(last["ps_change"] == 7 and last["interval_change_us"] == 5 and
            "observed_2x2" not in last and not counts["usage_verified"], "bloom evidence")
    image = on["vrs_image_comparison"]
    bad = [("vrs_image_comparison", original),
           ("vrs_image_comparison", dict(image, max_channel_error_8bit=256, max_channel_frame=60)),
           ("vrs_image_comparison", dict(image, max_channel_error_8bit=5, max_channel_frame=61)),
           ("vrs_target", "opaque"), ("segment", "diagnostic_requested"),
           ("vrs_usage_verified", True), ("vrs_usage", "observed_2x2"),
           ("vrs_map_cost_included", True), ("vrs_opaque_ps_invocations", None),
           ("vrs_map_interval_us", None), ("vrs_tile_size_px", 8),
           ("vrs_requested_2x2_tiles", [0]*120), ("vrs_opaque_rate_masks", [1]*120),
           ("vrs_2x2_sample_xy", [None]*120), ("vrs_bloom_interval_us", [-1]*120),
           ("vrs_bloom_interval_us", [1]*119), ("vrs_bloom_ps_invocations", [0]*120),
           ("vrs_bloom_ps_invocations", [True]*120), ("vrs_bloom_ps_invocations", [1]*121)]
    expect_invalid(bloom, bad)
    on["segment"] = "diagnostic_bloom_1x1"
    zero = dict(image, mean_rgb_mae_8bit=0, worst_rgb_mae_8bit=0, max_channel_error_8bit=0)
    on["vrs_image_comparison"] = zero
    on["vrs_bloom_ps_invocations"] = off["vrs_bloom_ps_invocations"]
    require(paired_counts(bloom)["segment"] == on["segment"], "1x1 control")
    expect_invalid(bloom, [("vrs_image_comparison", dict(zero, max_channel_error_8bit=1))])
    print("PASS 3 valid bloom pairs,", len(bad) + 1, "invalid bloom pairs")


def test():
    base = dict(api="D3D12", gpu="fixture", vendor_id=1, device_id=2, width=1280, height=720,
                preset="ultra", shader_model="SM6.8", suite_hash="fixture",
                ok=True, valid=True, vrs_diagnostics=True, vrs_outside_release_score=True,
                vrs_usage_verified=False, vrs_fps_change_percent=None, avg_fps=None,
                scenes=[dict(avg_fps=None)], vrs_first_frame=60, vrs_measured_frames=120,
                fixed_step=True, drive_frames=180, from_seconds=0,
                frames=[dict(frame=i, step=i, capture=False) for i in range(60, 180)],
                vrs_2x2_sample_xy=[None]*120,
                vrs_opaque_rate_masks=[1]*120, vrs_opaque_ps_invocations=[10]*120)
    base.update(foliage="off", time_of_day="night")
    base.update(dict.fromkeys(SCENE_FLAGS, False))
    pair = dict(results=[dict(deepcopy(base), segment="diagnostic_"+name, vrs_requested=bool(i))
                         for i, name in enumerate(("off", "requested"))])
    for i, run in enumerate(pair["results"]):
        run.update(vrs_usage="full_rate_only" if i else "off", vrs_execution="unknown",
                   vrs_map_cost_included=bool(i))
    pair["results"][0].update(vrs_tile_size_px=None, vrs_requested_2x2_tiles=None)
    pair["results"][1].update(vrs_tile_size_px=16, vrs_requested_2x2_tiles=[0]*120)
    pair["results"][0]["vrs_image_comparison"] = None
    image = dict(frames=[60, 120, 179], worst_frame=120, mean_rgb_mae_8bit=0.1, worst_rgb_mae_8bit=0.25)
    pair["results"][1]["vrs_image_comparison"] = image
    edge = deepcopy(pair)
    for run in edge["results"]:
        run.update(width=1281, height=721, vrs_map_interval_us=None)
    edge["results"][1]["vrs_requested_2x2_tiles"] = [81*46]*120
    edge["results"][1]["vrs_usage"] = "requested_but_unobserved"
    require(check(edge) == [1200, 1200], "partial edge tiles")
    edge_on = edge["results"][1]
    edge_on.update(vrs_usage="observed_2x2", vrs_usage_verified=True)
    edge_on["vrs_opaque_rate_masks"][0] = 3
    edge_on["vrs_2x2_sample_xy"][0] = [1280, 720]
    require(check(edge) == [1200, 1200], "last pixel of partial 2x2 block")
    require(check(pair) == [1200, 1200], "equal counts allowed")
    mixed = deepcopy(pair)
    on = mixed["results"][1]
    mixed["results"][0]["vrs_map_interval_us"] = [0]*120
    on["vrs_map_interval_us"] = [12.5]*120
    mixed["results"][0]["vrs_map_interval_us"][-1] = 26
    on["vrs_requested_2x2_tiles"][:3] = [1, 2, 3]
    on["vrs_opaque_ps_invocations"][:4] = [8, 10, 12, 9]
    on["vrs_opaque_ps_invocations"][-1] = 11
    on["vrs_opaque_rate_masks"][:3] = [3, 1, 2]
    on["vrs_2x2_sample_xy"][:3] = [[0, 0], None, [1279, 719]]
    on["vrs_usage_verified"] = True
    on["vrs_usage"] = "observed_2x2"
    observed = paired_counts(mixed)
    require(observed["frames"][0]["interval_change_us"] == 12.5 and
            observed["frames"][-1]["interval_change_us"] == -13.5, "paired GPU intervals")
    require("interval_change_us" not in paired_counts(edge)["frames"][0], "missing timers")
    require(observed["frames_observing_2x2"] == 2, "shader rate count")
    require(observed["requested_but_unobserved"] == [61], "unobserved request")
    require(observed["frames_requesting_2x2"] == 3, "request count")
    require(observed["fewer_ps_with_request"] == 1, "decrease count")
    require(observed["changed_ps_without_request"] == [63, 179], "negative controls")
    require(observed["frames"][0]["ps_change"] == -2 and
            observed["frames"][-1]["ps_change"] == 1, "signed deltas")
    require(observed["usage_verified"] and observed["execution"] == "unknown", "no attribution")
    invalid_points = [None, [-1, 0], [0, -1], [1280, 0], [0, 720], [True, 1], [1], [0, 0, 0]]
    for point in invalid_points:
        trial = deepcopy(mixed)
        trial["results"][1]["vrs_2x2_sample_xy"][0] = point
        try:
            check(trial)
        except ValueError:
            continue
        raise RuntimeError(point)
    bad = [("preset", "low"), ("shader_model", "SM5.0"), ("suite_hash", "different"),
           ("width", 800), ("valid", False), ("avg_fps", 0), ("vrs_usage_verified", True),
           ("vrs_fps_change_percent", 0), ("scenes", [dict(avg_fps=20)]),
           ("vrs_opaque_ps_invocations", [1]*119), ("vrs_opaque_ps_invocations", [True]*120),
           ("vrs_opaque_ps_invocations", [0]*120), ("frames", base["frames"][:-1]),
           ("frames", base["frames"][:-1]+[dict(frame=179, step=0)])]
    bad.extend([("vrs_usage", "observed_2x2"), ("vrs_usage", "requested_but_unobserved"),
                ("vrs_execution", "hardware"), ("vrs_execution", "software"),
                ("vrs_map_cost_included", False)])
    bad.extend(("vrs_map_interval_us", times) for times in
               (0, [0]*119, [0]*121, [False]*120, [-1]*120, [math.inf]*120, [math.nan]*120))
    bad.extend(("vrs_2x2_sample_xy", points) for points in
               (None, [], [None]*119, [None]*121, [[0, 0]]+[None]*119))
    bad.extend(("vrs_opaque_rate_masks", masks) for masks in
               (None, [], [1]*119, [1]*121, [False]*120, [0]*120, [4]*120,
                [1]*119+[2], [3]+[1]*119))
    bad.extend([("fixed_step", False), ("drive_frames", 120), ("from_seconds", 1),
                ("frames", [dict(f, capture=True) for f in base["frames"]]),
                ("frames", [dict(frame=i, step=i, capture=False) for i in range(180)])])
    bad.extend([("foliage", "b"), ("time_of_day", "day")])
    bad.extend((key, True) for key in SCENE_FLAGS)
    bad.extend((key, 0) for key in SCENE_FLAGS)
    bad.extend([("vrs_tile_size_px", 0), ("vrs_tile_size_px", True),
                ("vrs_requested_2x2_tiles", None), ("vrs_requested_2x2_tiles", [1]*119),
                ("vrs_requested_2x2_tiles", [0]*119 + [3601]),
                ("vrs_requested_2x2_tiles", [-1]*120), ("vrs_requested_2x2_tiles", [False]*120)])
    for change in (dict(frames=[60, 120]), dict(worst_frame=180), dict(mean_rgb_mae_8bit=-1),
                   dict(worst_rgb_mae_8bit=0), dict(worst_rgb_mae_8bit=256),
                   dict(mean_rgb_mae_8bit=float("nan"))):
        bad.append(("vrs_image_comparison", dict(image, **change)))
    expect_invalid(pair, bad)
    print("PASS 4 valid pairs,", len(bad) + len(invalid_points), "invalid pairs")
    test_bloom(pair)


if __name__ == "__main__":
    if len(sys.argv) == 1:
        test()
    else:
        with open(sys.argv[1], encoding="utf-8-sig") as src:
            report = json.load(src)
            if sys.argv[2:] == ["--per-frame"]:
                print(json.dumps(paired_counts(report), indent=2))
            else:
                totals = check(report)
                requested = report["results"][1]
                bloom = requested.get("vrs_target") == "bloom"
                if bloom:
                    print("Bloom comparison:", requested["segment"])
                    print("Bloom PS totals (off, requested):", totals)
                    print("Bloom PS reduction (%):", ps_reduction_percent(*totals))
                else:
                    print("Opaque PS totals (off, requested):", totals)
                image = requested["vrs_image_comparison"]
                print("RGB MAE in 8-bit levels (mean, worst, worst frame):",
                      image["mean_rgb_mae_8bit"], image["worst_rgb_mae_8bit"], image["worst_frame"])
                if "max_channel_error_8bit" in image:
                    print("Peak channel error (8-bit levels, frame):",
                          image["max_channel_error_8bit"], image["max_channel_frame"])
                if not bloom:
                    tiles = requested["vrs_requested_2x2_tiles"]
                    print("Requested 2x2 tiles (min, median, max):", min(tiles), median(tiles), max(tiles))
                timer_key = "vrs_bloom_interval_us" if bloom else "vrs_map_interval_us"
                off, on = (run.get(timer_key) for run in report["results"])
                if off and on:
                    print("Median GPU interval in us (off, requested, paired difference):",
                          median(off), median(on), median(b - a for a, b in zip(off, on)))
