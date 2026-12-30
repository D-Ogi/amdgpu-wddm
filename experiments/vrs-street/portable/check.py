# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compare complete rate images. Also check the pre-expansion candidate masks."""

import sys
import numpy as np
from runner import check_control, dispatch, inputs
from stress import stress_cases
from street import street_cases

pairs = tiles = candidate_diff = rate_diff = coarse = newly_coarse = 0


def check(name, t, f, hdr, d, reset=0, expected=None):
    global pairs, tiles, candidate_diff, rate_diff, coarse, newly_coarse
    c, r, _ = dispatch(0, t, f, hdr, d, reset)
    if expected is not None:
        np.testing.assert_array_equal(c, expected)
    cn, rn, _ = dispatch(1, t, f, hdr, d, reset)
    cd = np.count_nonzero(c != cn)
    rd = np.count_nonzero(r != rn)
    if rd or cd:
        print(f'{name:17s} {d.shape[1]:4d}x{d.shape[0]:4d} tile {t:2d} total={c.size:5d}, '
              f'coarse={np.count_nonzero(r):5d}/{np.count_nonzero(rn):5d}, '
              f'candidate changes={cd:5d}, rate changes={rd:5d}')
    if rd:
        print('First differences at row, column:', np.argwhere(r != rn)[:3])
    pairs += 1
    tiles += c.size
    candidate_diff += cd
    rate_diff += rd
    coarse += np.count_nonzero(r)
    newly_coarse += np.count_nonzero(rn > r)


rng = np.random.default_rng(8149)
for t in [8, 16, 32]:
    for w, h in [(1, 1), (t - 1, t + 1), (t, t), (2 * t + 1, 2 * t + 1), (19 * t - 1, 13 * t + 1)]:
        f, hdr, d = inputs(w, h)
        check('flat', t, f, hdr, d, expected=1)
        check('reset', t, f, hdr, d, reset=1, expected=0)
        hdr[-1, -1, 3] = -1
        check('last-alpha', t, f, hdr, d)
    w = 19 * t + 1
    h = 13 * t - 1

    f, hdr, d = inputs(w, h)
    d[:] = 0.94
    check('near', t, f, hdr, d, expected=0)
    d[:] = 1.0
    check('sky', t, f, hdr, d, expected=1)

    f, hdr, d = inputs(w, h)
    f[37, 0] = 1.05 * t / w
    check('camera-fast', t, f, hdr, d, expected=0)
    f[37, 0] = 0.95 * t / w
    check('camera-slow', t, f, hdr, d, expected=1)
    f[37, 3] = -1
    check('behind', t, f, hdr, d, expected=0)

    f, hdr, d = inputs(w, h)
    f[38, 1] = 0
    check('no-blur', t, f, hdr, d, expected=0)

    f, hdr, d = inputs(w, h)
    hdr[:, w // 2:, 0] = 2.0
    check('vertical-edge', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[6 * t:, :, 1] = 3.0
    expected = np.ones(((h + t - 1) // t, (w + t - 1) // t), np.uint32)
    expected[5:7, :] = 0
    check('tile-edge', t, f, hdr, d, expected=expected)

    f, hdr, d = inputs(w, h)
    hdr[5 * t, 6 * t, 3] = -1
    expected[:] = 1
    expected[4:6, 5:7] = 0
    check('car-corner', t, f, hdr, d, expected=expected)

    f, hdr, d = inputs(w, h)
    hdr[:, 5 * t + 1, 3] = -1
    check('car-stripe', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    d[:4 * t + 3, :] = 0.99
    check('depth-step', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    d[4 * t + 3, 4 * t + 6] = 0.9
    check('depth-single', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[4 * t + 3, 4 * t + 6, 3] = np.nan
    hdr[8 * t + 2, 1, 0] = np.inf
    hdr[0, -1, 1] = -np.inf
    check('nonfinite-hdr', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[:, :, 2] = np.linspace(0, 4, w)
    check('gradient', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[:, :, 2] = np.linspace(-0.8, 1, w)
    check('negative', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[:, :, :3] = rng.random((h, w, 3))
    check('random-detail', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    hdr[:, :, 1] = np.indices((h, w)).sum(0) % 2
    check('checkerboard', t, f, hdr, d)

    f, hdr, d = inputs(w, h)
    for k in range(10):
        y = rng.integers(0, h, 35)
        x = rng.integers(0, w, 35)
        hdr[y, x, 0] = rng.uniform(0.2, 1, 35)
        hdr[y[:5], x[:5], 3] = -1
        d[y[10:20], x[10:20]] = rng.uniform(0.994, 0.997, 10)
        check('sparse-' + str(k), t, f, hdr, d)
    for k in range(4):
        f, hdr, d = inputs(w, h)
        hdr[:, :, 0] = rng.uniform(0.0, 0.08108 + k * 1e-05, (h, w))
        check('colour-thresh-' + str(k), t, f, hdr, d)
    for k in range(4):
        f, hdr, d = inputs(w, h)
        d[:] = rng.uniform(0.995, 0.99546 + k * 5e-06, (h, w))
        check('depth-thresh-' + str(k), t, f, hdr, d)

for w, h in [(1280, 720), (1920, 1080), (1919, 1079)]:
    f, hdr, d = inputs(w, h)
    hdr[:, :, :3] = np.linspace(0, 6, w, dtype='f')[None, :, None]
    hdr[h // 3:, w // 3:, 1] = rng.uniform(0.15, 2, (h - h // 3, w - w // 3))
    d[:, w // 3:2 * w // 3] = np.linspace(0.9, 0.999, h, dtype='f')[:, None]
    hdr[h // 2:h // 2 + 2, ::2, 3] = -1
    check('mixed', 8, f, hdr, d)

street_cases(check)
print(f'Basic and street cases - {pairs} pairs, {tiles} tiles')
stress_cases(check)
print(f'All cases - {pairs} pairs, {tiles} tiles, {coarse} coarse, '
      f'{candidate_diff} candidate differences, {rate_diff} rate differences, '
      f'{newly_coarse} newly coarse')
check_control()
sys.exit(int(bool(rate_diff or candidate_diff)))
