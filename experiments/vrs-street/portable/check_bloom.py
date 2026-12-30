# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Model the four bloom draws with ideal filtering and a half-float target.

Inputs are synthetic post-DoF highlights. Use the street night settings,
the SDR composite and no HUD. This does not execute D3D12 or predict FPS.
"""

import numpy as np


def half(image):
    return image.astype(np.float16).astype(np.float32)


def extract(image):
    h, w, _ = image.shape
    color = image.reshape(h // 2, 2, w // 2, 2, 3).mean(axis=(1, 3))
    lum = color @ np.array([.2126, .7152, .0722], np.float32)
    excess = lum - 1.38
    soft = np.clip(excess + .45, 0, .9) ** 2 / 1.80001
    gain = np.maximum(soft, excess) / np.maximum(.0001, lum)
    return half(np.minimum(10, color * np.clip(gain, 0, 1)[:, :, None]))


def blur(src, horizontal, rate):
    # Rotate the blur axis to dimension zero. Sample at the center of the
    # entire coarse block. Clamp the footprint even on a partial last pair.
    along, across = rate if horizontal else rate[::-1]
    data = src.transpose(1, 0, 2) if horizontal else src
    rows, cols = data.shape[:2]
    if across == 2:
        other = np.minimum(np.arange(0, cols, 2) + 1, cols - 1)
        data = (data[:, ::2] + data[:, other]) * .5
    center = np.arange(0, rows, along, dtype=np.float32) + .5 * (along - 1)

    def sample(offset):
        pos = np.clip(center + offset, 0, rows - 1)
        lo = pos.astype(np.int32)
        weight = (pos - lo).astype(np.float32)[:, None, None]
        return data[lo] * (1 - weight) + data[np.minimum(lo + 1, rows - 1)] * weight

    # BlurSeparable in shaders_post_concert.hlsl. The night scale is 0.81.
    offsets = (1.384615, 3.230769, 5.076923, 6.923077, 8.769231, 10.615385)
    weights = (.148, .118, .082, .048, .024, .010)
    result = sample(0) * .165
    for offset, weight in zip(offsets, weights):
        result += sample(offset * .81) * weight
        result += sample(-offset * .81) * weight
    result = half(result.repeat(along, 0).repeat(across, 1)[:rows, :cols])
    return result.transpose(1, 0, 2) if horizontal else result


def display(image, bloom):
    for _ in range(2):
        i = np.arange(2 * len(bloom))
        near = i // 2
        far = np.clip(near + 2 * (i % 2) - 1, 0, len(bloom) - 1)
        bloom = (.75 * bloom[near] + .25 * bloom[far]).transpose(1, 0, 2)
    color = image + bloom * .235
    t = np.clip((np.max(color, axis=2, keepdims=True) - .005) / .215, 0, 1)
    color *= .54 + .46 * t * t * (3 - 2 * t)
    y, x = [((np.arange(n, dtype=np.float32) + .5) / n - .5) ** 2 for n in image.shape[:2]]
    color *= np.clip(1.06 - (y[:, None] + x) * .44, 0, 1)[:, :, None] * 1.08
    mapped = color * (2.51 * color + .03) / (color * (2.43 * color + .59) + .14)
    return np.rint(255 * np.clip(mapped, 0, 1) ** (1 / 2.2))


def check(width, height):
    y, x = np.indices((height, width))
    image = np.full((height, width, 3), .003, np.float32)
    image[(y % 81 < 9) & (x % 63 < 15)] = [4, 3.3, 1.8]
    image[(x % 187 < 3) & (y % 91 < 34)] = [1.2, 6, 9]
    image[np.random.default_rng(42).uniform(size=x.shape) < .002] = [20, 12, 8]
    image[-2:, -2:] = [6, 4, 2]
    image = half(image)
    source = extract(image)

    def apply(rates):
        out = source
        for i, rate in enumerate(rates):
            out = blur(out, i % 2 == 0, rate)
        return out

    full = (1, 1)
    reference = apply([full] * 4)
    directional = apply([(2, 1), (1, 2), full, full])
    proposed = apply([(2, 1), (2, 2), (1, 2), full])
    # The extra savings only reuse pairs replicated in the preceding draw.
    np.testing.assert_array_equal(proposed, directional)
    error = np.abs(display(image, proposed) - display(image, reference))
    if not error.any():
        raise AssertionError("The highlight fixture must distinguish coarse and full shading")
    print(f"{width}x{height} matched directional blur, RGB MAE {error.mean():.4f}, peak {error.max():.0f}")


if __name__ == "__main__":
    check(640, 360)
    check(642, 362)  # 321x181 half-resolution target with partial coarse pixels
