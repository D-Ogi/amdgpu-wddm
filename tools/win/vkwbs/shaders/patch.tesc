// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#version 450
// vkwbs case 4: one control point per patch, all tessellation levels 1.
layout(vertices = 1) out;
void main() {
    gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 1.0; gl_TessLevelOuter[2] = 1.0; gl_TessLevelOuter[3] = 1.0;
    gl_TessLevelInner[0] = 1.0; gl_TessLevelInner[1] = 1.0;
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
}
