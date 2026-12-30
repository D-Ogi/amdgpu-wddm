# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Run the original and new map passes. Check the 3x3 neighborhood rule."""

import atexit
import ctypes as C
import sys
import numpy as np

if not __debug__:
    raise SystemExit("Run without Python optimization so that assertions are enabled")

vk = C.CDLL("./dispatch.so")
vk.init.argtypes = [C.c_char_p] * 2
vk.init.restype = None
vk.run.argtypes = [C.c_uint] * 6 + [C.c_void_p] * 5
vk.run.restype = None
vk.init(sys.argv[1].encode(), sys.argv[2].encode())
vk.stopDispatch.restype = None
atexit.register(vk.stopDispatch)


def inputs(w, h):
    # FrameCB uses float4 offsets. Identity transforms mean no camera motion.
    frame = np.zeros((40, 4), np.float32)
    frame[4:8] = frame[34:38] = np.eye(4)
    frame[38, :2] = [4, .3]
    frame[39, 1:3] = [.1, 1000]
    hdr = np.empty((h, w, 4), np.float16)
    hdr[:] = [.375, .5, .75, 1]
    depth = np.full((h, w), .995, np.float32)
    return frame, hdr, depth


def ultra(w, h):
    f, hdr, d = inputs(w, h)
    f[38, :2] = [8, .045]
    f[39, 1:3] = [.15, 520.]
    return f, hdr, d


def dispatch(cfg, t, frame, hdr, depth, reset=0, coarse_code=5):
    assert cfg in (0, 1) and t in (8, 16, 32) and coarse_code in (0, 5)
    h, w = depth.shape
    assert frame.shape == (40, 4) and frame.dtype == np.float32
    assert hdr.shape == (h, w, 4) and hdr.dtype == np.float16
    assert depth.dtype == np.float32
    rates = np.empty(((h+t-1)//t, (w+t-1)//t), np.uint32)
    outputs = np.empty((2, *rates.shape), np.uint32)
    buffers = [frame, hdr, depth, outputs, rates]
    assert all(a.flags.c_contiguous for a in buffers)
    vk.run(cfg, w, h, t, reset, coarse_code, *(a.ctypes.data for a in buffers))
    candidates, counters = outputs
    assert np.all(candidates <= 1), "Invalid or unwritten candidates"
    assert np.all((rates == 0) | (rates == 5)), "Invalid or unwritten rates"
    pad = np.pad(candidates, 1, mode='edge')
    rows, cols = candidates.shape
    expected = np.minimum.reduce([pad[i:i+rows, j:j+cols] for i in range(3) for j in range(3)]) * coarse_code
    np.testing.assert_array_equal(rates, expected)
    return candidates, rates, counters


def check_control():
    # The same pipelines must give both rates before the 1x1 override.
    frame, hdr, depth = inputs(79, 65)
    hdr[28, 28, 3] = -1
    args = (1, 8, frame, hdr, depth)
    candidates, rates, reads = dispatch(*args)
    assert np.any(rates == 5) and np.any(rates == 0)
    mask, control, control_reads = dispatch(*args, coarse_code=0)
    np.testing.assert_array_equal(mask, candidates)
    np.testing.assert_array_equal(control_reads, reads)
    np.testing.assert_array_equal(control, 0)
    print(f"1x1 control passed, {np.count_nonzero(rates)} of {rates.size} rates changed to 1x1")
