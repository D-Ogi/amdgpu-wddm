# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Check invalid inputs and the representable values around each threshold."""

import numpy as np
from runner import ultra


def grid(values):
    # Each pair of values covers 5x5 tiles, leaving the center free of edges.
    return values.repeat(40, 0).repeat(40, 1)


def offset(values, steps):
    # Positive finite half and single precision values have ordered bit patterns.
    integer = np.int16 if values.dtype == np.float16 else np.int32
    return (values.view(integer) + np.asarray(steps, integer)).view(values.dtype)


def stress_cases(check):
    rng = np.random.default_rng(8149)
    for t in (8, 16, 32):
        for pos in [(0, 0), (1, 3), (t//2, t//2), (t-1, t-1)]:
            for v in [np.nan, np.inf, -np.inf]:
                for channel in range(5):
                    frame, hdr, depth = ultra(t, t)
                    if channel == 4:
                        depth[pos] = v
                    else:
                        hdr[pos + (channel,)] = v
                    check(f'invalid {pos} {v} {channel}', t, frame, hdr, depth, expected=0)
            for alpha in [-.50048828125, -.5, -.499755859375]:
                frame, hdr, depth = ultra(t, t)
                hdr[pos + (3,)] = alpha
                check(f'alpha {pos} {alpha}', t, frame, hdr, depth, expected=int(alpha >= -.5))
        for w, h in [(63, 68), (203, 237), (65, 319)]:
            for i in range(-2, 3):
                frame, hdr, depth = ultra(w, h)
                frame[37, 0] = offset(np.float32(t/w), i)
                check(f'motion {i}', t, frame, hdr, depth)

    for start in [0, .05, .5, 2., 4., 8., 12.]:
        frame, hdr, depth = ultra(1280, 1280)
        low = rng.uniform(start, min(start + 1, 12.25), (32, 32)).astype(np.float16)
        a = low.astype(np.float32)
        tone = a / (1 + a) + .075
        high = (tone / (1 - tone)).astype(np.float16)
        hdr[:, :, 0] = grid(low)
        for i in (-1, 0, 1):
            hdr[1::2, 1::2, 0] = grid(offset(high, i))[1::2, 1::2]
            check(f'color {start} {i}', 8, frame, hdr, depth)

    for near, far in [(.15, 520.), (.1, 1000.)]:
        def project(z):
            return np.asarray((far - near*far/z) / (far - near), np.float32)

        frame, hdr, depth = ultra(1280, 1280)
        frame[39, 1:3] = near, far
        z = rng.uniform(14, far*.9, (32, 32))
        depth[:] = grid(project(z))
        for i in range(-3, 4):
            high = offset(project(z*1.1), i)
            depth[1::2, 1::2] = grid(high)[1::2, 1::2]
            check(f'depth {near} {i}', 8, frame, hdr, depth)
        for focus in [1, 4, 8, 10, 20]:
            frame[38, 0] = focus
            deadzone = .55 + 2.65*min(max(0, (focus-4)/6), 1)
            z = (focus + deadzone) / (1 - .015/(.045*2.4))
            steps = rng.integers(-3, 4, (32, 32), dtype=np.int32)
            depth[:] = grid(offset(project(z), steps))
            check(f'blur {near} {focus}', 8, frame, hdr, depth)
