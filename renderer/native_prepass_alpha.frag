// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the alpha test of the pre-pass with pair 71f89d93. The texture's
// alpha times the scale, at or below the reference (the pixel shader's buffer), drops the pixel, as
// the game's pixel shader does; only depth is written.
#version 450

layout(set = 0, binding = 3) uniform sampler2D alpha_map;
layout(push_constant) uniform Reference {
    layout(offset = 0) float alpha_ref;
} reference;
layout(location = 0) in vec4 attr0;

void main() {
    precise float alpha = texture(alpha_map, attr0.xy).w * attr0.z;
    if (reference.alpha_ref >= alpha) {
        discard;
    }
}
