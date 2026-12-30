# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Count logical HDR and depth fetches, excluding mask operations."""

import numpy as np
from runner import check_control, dispatch, ultra
from street import street_cases


def counts(cfg, t, f, hdr, d):
    _, rates, counters = dispatch(cfg, t, f, hdr, d)
    return rates, int((counters & 0xffff).sum()), int((counters >> 16).sum())


def check(name, t, f, hdr, d):
    h, w = d.shape
    r, h0, d0 = counts(0, t, f, hdr, d)
    rn, h1, d1 = counts(1, t, f, hdr, d)
    # The original reads the full tile, overlaps both sides of each interior
    # boundary and issues one extra depth lookup at each tile centre.
    orig = (w + 2*((w-1)//t)) * (h + 2*((h-1)//t))
    assert h0 == orig and d0 == orig + r.size, (h0, d0, orig, r.size)
    np.testing.assert_array_equal(r, rn)
    delta = ((8*h1 + 4*d1)/(8*h0 + 4*d0) - 1)*100
    print(f"{name:15s} {w:4d}x{h:4d} tile {t:2d} coarse {np.count_nonzero(r):5d}/{r.size:5d} "
          f"HDR {h0:8d} -> {h1:8d}, depth {d0:8d} -> {d1:8d}, "
          f"logical fetch bytes {delta:+6.2f}%")


rng = np.random.default_rng(8149)
w, h, t = (1920, 1080, 8)

f, hdr, d = ultra(w, h)
check('flat-far', t, f, hdr, d)
d[:] = 0.94
check('flat-near', t, f, hdr, d)

f, hdr, d = ultra(w, h)
f[37, 0] = 1.05 * t / w
check('fast-motion', t, f, hdr, d)

f, hdr, d = ultra(w, h)
hdr[:, :, 1] = np.indices((h, w)).sum(0) % 2
check('checkerboard', t, f, hdr, d)

f, hdr, d = ultra(w, h)
hdr[:, :, :3] = rng.random((h, w, 3))
check('random', t, f, hdr, d)

f, hdr, d = ultra(w, h)
hdr[:, :, :3] = np.linspace(0, 6, w, dtype='f')[None, :, None]
hdr[h // 3:, w // 3:, 1] = rng.uniform(0.15, 2, (h - h // 3, w - w // 3))
d[:, w // 3:2 * w // 3] = np.linspace(0.9, 0.999, h, dtype='f')[:, None]
hdr[h // 2:h // 2 + 2, ::2, 3] = -1
check('mixed', t, f, hdr, d)

f, hdr, d = ultra(w, h)
for y in range(0, h, 3 * t):
    hdr[y + 3, 3::3 * t, 3] = -1
check('sparse-cars', t, f, hdr, d)

street_cases(check)
check_control()
