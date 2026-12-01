// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: native-HDR float targets (vk_scene_resolution.cpp, SceneTargets::HdrCopy). Copies an
// image texel for texel between the game's 8-bit image, read or written through an R8G8B8A8_UNORM view
// (its bytes as they are), and its RGBA16F proxy. Both hold sRGB-encoded values in byte order, so no
// conversion happens; into the 8-bit image the UNORM write clips at 1.0 as the game's own would.

#version 450 core
#extension GL_EXT_samplerless_texture_functions : require

layout (binding = 0, set = 0) uniform texture2D src;

layout (location = 0) out vec4 color;

void main() {
    color = texelFetch(src, ivec2(gl_FragCoord.xy), 0);
}
