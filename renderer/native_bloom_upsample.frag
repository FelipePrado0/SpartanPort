// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the bloom upsample. Reads the smaller bloom level at a texel
// coordinate; the pipeline blends it into the larger level. The target's component swap (CB
// COMP_SWAP) picks which color component each output channel takes.
#version 450

layout(constant_id = 0) const uint out_r = 0;
layout(constant_id = 1) const uint out_g = 1;
layout(constant_id = 2) const uint out_b = 2;
layout(constant_id = 3) const uint out_a = 3;

layout(set = 0, binding = 0) uniform sampler2D source;

layout(location = 0) in vec2 texel;
layout(location = 0) out vec4 color;

void main() {
    const vec4 value = texture(source, texel / vec2(textureSize(source, 0)));
    color = vec4(value[out_r], value[out_g], value[out_b], value[out_a]);
}
