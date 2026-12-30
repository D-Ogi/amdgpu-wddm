# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Generate HDR, depth and camera inputs for a synthetic street. No scene assets."""
import numpy as np


def street(width=1920, height=1080, step=0.16, yaw=0.0, phase=0.0):
    """Intersect camera rays with a road, windowed walls and moving rectangles."""
    near, far, aspect = 0.15, 520.0, width / height
    scale = 1 / np.tan(np.deg2rad(60.0) / 2)
    q = far / (far - near)
    projection = np.array([[scale / aspect, 0, 0, 0], [0, scale, 0, 0],
                           [0, 0, q, 1], [0, 0, -near * q, 0]], dtype=np.float32)
    c, s = np.cos(yaw), np.sin(yaw)
    prev = np.array([[c, 0, -s, 0], [0, 1, 0, 0], [s, 0, c, 0],
                     [0, 0, step, 1]], dtype=np.float32)
    frame = np.zeros((40, 4), dtype=np.float32)
    frame[4:8] = np.linalg.inv(projection)
    frame[34:38] = prev @ projection
    frame[38, :2] = [8, 0.045]
    frame[39, 1:3] = [near, far]

    rx = (((np.arange(width) + 0.5) * 2 / width - 1) * aspect / scale)[None, :]
    ry = ((1 - (np.arange(height) + 0.5) * 2 / height) / scale)[:, None]
    ground_z = 1.65 / np.maximum(-ry, 1e-8)
    wall_z = 8.0 / np.maximum(np.abs(rx), 1e-8)
    wall_y = ry * wall_z + 1.65
    height_m = 9 + 3 * (np.floor((wall_z + phase) / 15) % 4)
    wall = (wall_y < height_m) & (wall_z < ground_z) & (wall_z < far)
    ground = (ground_z < wall_z) & (ground_z < far)
    z = np.where(wall, wall_z, np.where(ground, ground_z, far))
    hdr = np.zeros((height, width, 4), dtype=np.float16)
    hdr[:] = (0.15, 0.26, 0.44, 1.0)
    hdr[wall] = (0.24, 0.19, 0.15, 1.0)
    glass = wall & ((wall_z + phase) % 3 < 1.7) & (wall_y % 3.6 < 1.8)
    hdr[glass] = (0.62, 0.85, 1.35, 1.0)
    hdr[ground] = (0.06, 0.07, 0.08, 1.0)
    stripe = (np.abs(rx * ground_z) % 3.6 < 0.14) & ((ground_z + phase) % 6 < 3)
    hdr[ground & stripe] = (1.2, 1.2, 1.1, 1.0)
    for x, distance in ((-3.5, 28), (3.4, 17), (0, 8)):
        inside = ((np.abs(rx * distance - x) < 0.94) & (ry * distance > -1.65)
                  & (ry * distance < -0.22) & (distance < z))
        hdr[inside] = (0.54, 0.02, 0.04, -1.0)
        z[inside] = distance
    depth = np.clip(q - near * q / z, 0, 1).astype(np.float32)
    return frame, hdr, depth


def street_cases(check):
    for name, step, yaw, phase in [('street-still', 0, 0, 0), ('street-drive', 0.16, 0, 0.16),
                                   ('street-turn', 0.16, 0.003, 2.1), ('street-fast', 0.16, 0.005, 3.8)]:
        check(name, 8, *street(step=step, yaw=yaw, phase=phase))
