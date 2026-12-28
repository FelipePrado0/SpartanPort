// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the alpha test of the shadow pass with pair abe92835. The texture's
// alpha times the scale, less 1/255, below zero drops the pixel, as the game's pixel shader does;
// only depth is written.
#version 450

layout(set = 0, binding = 3) uniform sampler2D alpha_map;
layout(location = 0) in vec4 attr0;

void main() {
    if (0.0 > fma(texture(alpha_map, attr0.xy).w, attr0.z, -0.0039215688593685626983642578125)) {
        discard;
    }
}
