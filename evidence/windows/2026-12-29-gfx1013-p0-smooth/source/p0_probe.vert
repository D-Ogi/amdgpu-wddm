/*
 * Copyright (c) 2026 D-Ogi
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#version 450

layout(location=0) in vec2 in_pos;
layout(location=1) in vec3 in_smooth;
layout(location=2) in uint in_raw_bits;

layout(location=0, component=0) out vec3 out_smooth;
layout(location=0, component=3) out float out_rate;
layout(location=1, component=0) flat out uint out_ctrl;

void main() {
    gl_Position = vec4(in_pos, 0.0, 1.0);
    out_smooth = in_smooth;
    out_rate = uintBitsToFloat(in_raw_bits);
    out_ctrl = in_raw_bits;
}
