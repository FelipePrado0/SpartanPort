// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the velocity pass's pixel shader (pair d0b03eeb): the screen
// motion the vertex shader computed, as the game writes it.
#version 450

layout(location = 0) in vec4 attr0;
layout(location = 0) out vec4 color;

void main() {
    color = vec4(0.0, attr0.w, attr0.z, 1.0);
}
