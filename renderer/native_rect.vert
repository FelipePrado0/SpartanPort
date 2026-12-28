// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: a draw of the engine's rectangle funnel (three vertices with a
// position and a texel coordinate each), transformed by the 4x4 matrix the engine binds to the
// vertex shader.
#version 450

layout(push_constant) uniform Rect {
    mat4 matrix;            // column-major, as the engine stores it
    vec4 position_u[3];     // x, y, z, texel u
    vec4 texel_v;           // texel v of the three vertices
} rect;

layout(location = 0) out vec2 texel;

void main() {
    const vec4 vertex = rect.position_u[gl_VertexIndex];
    gl_Position = rect.matrix * vec4(vertex.xyz, 1.0);
    texel = vec2(vertex.w, rect.texel_v[gl_VertexIndex]);
}
