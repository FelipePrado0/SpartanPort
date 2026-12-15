// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#version 450

layout (location = 0) in vec2 uv;
layout (location = 0) out vec4 color;

#extension GL_GOOGLE_include_directive : require
#include "hdr/renodx.glsl"

layout (binding = 0) uniform sampler2D texSampler;

layout (push_constant) uniform settings {
    float gamma;
    // spartanport: 0 SDR; 1 the game's own HDR10, passed through; 2 the game's SDR picture expanded to
    // HDR10 by sdr_to_hdr10() below (HDR output on an SDR game); 3 native HDR: the game's picture from
    // its float scene targets, unclipped, to HDR10 by native_hdr10() below (docs/HDR.md).
    uint hdr;
    bool srgb_input;
    vec4 picture; // spartanport: x0, y0, x1, y1 of the part shown; the rest is black (cutscene bars)
    // spartanport: the player's picture controls on the SDR-encoded value (picture_adjust() below).
    float picture_power;      // display gamma / 2.2: 1 as made
    float picture_contrast;   // around mid grey: 1 as made
    float picture_brightness; // black level, -0.125 to 0.125 of the range: 0 as made
    bool picture_adjust;      // false: none of the three runs, so the neutral picture is unchanged
    float hdr_paper_white;    // spartanport: hdr 2: nits of the SDR picture's white; 3: UI Brightness
    float hdr_peak;           // spartanport: hdr 2, 3: nits the highlights roll off towards
    float hdr_scene_white;    // spartanport: hdr 3: the scene's white in UI-white units (Game / UI Brightness)
    float hdr_gamma_correction; // spartanport: hdr 3: RenoDX's gamma correction (0 none, 1 2.2, 2 2.4)
    float picture_saturation; // spartanport: SDR: 0 grey, 1 as made, 2 double colour
} pp;

const float cutoff = 0.0031308, a = 1.055, b = 0.055, d = 12.92;
vec3 gamma(vec3 rgb) {
    return mix(
        a * pow(rgb, vec3(1.0 / (2.4 + 1.0 - pp.gamma))) - b,
        d * rgb / pp.gamma,
        lessThan(rgb, vec3(cutoff))
    );
}

// Exact inverse of gamma() at unit gamma, for buffers that are sRGB encoded but must be sampled
// through a UNORM view because Vulkan has no sRGB variant of the 10-bit format.
vec3 degamma(vec3 rgb) {
    return mix(
        pow(max(rgb + b, 0.0) / a, vec3(2.4)),
        rgb / d,
        lessThan(rgb, vec3(d * cutoff))
    );
}

// spartanport: picture controls (from red1ty's Driveclub port): an SDR-encoded value in [0, 1] in,
// one out. The gamma power keeps black and white and moves the mid tones; contrast turns around
// mid grey. Brightness sets the black level as a TV's Brightness does: a positive value lifts
// black towards it and a negative one crushes the darkest values to black, and white stays white
// either way, so highlights do not clip. The input is clamped so pow() never sees a negative value.
vec3 picture_adjust(vec3 encoded) {
    vec3 v = clamp(encoded, 0.0, 1.0);
    // pow() is not exact on GPUs, so a gamma of 2.20 skips it and only brightness and contrast act.
    if (pp.picture_power != 1.0) v = pow(v, vec3(pp.picture_power));
    // Saturation blends with the pixel's own luma (Rec. 709 weights); the clamp below bounds the result.
    if (pp.picture_saturation != 1.0) v = mix(vec3(dot(v, vec3(0.2126, 0.7152, 0.0722))), v, pp.picture_saturation);
    v = clamp((v - 0.5) * pp.picture_contrast + 0.5, 0.0, 1.0);
    const float lift = pp.picture_brightness;
    v = lift >= 0.0 ? v * (1.0 - lift) + lift : max(v + lift, 0.0) / (1.0 + lift);
    return clamp(v, 0.0, 1.0);
}

// spartanport: triangular dither of one 8-bit step (the SDR swapchain is R8G8B8A8 or B8G8R8A8,
// vk_swapchain.cpp), so a curve applied to an 8-bit picture does not show as bands in smooth dark
// gradients. Two independent values per pixel from the pcg2d hash (Jarzynski and Olano, "Hash
// Functions for GPU Rendering", 2020) make a triangular noise from -1 to +1 step, zero on average,
// the same in every frame. Values within half a step of black or white get none, so black and white
// stay exact (black stays black on an OLED): the sRGB encode of white is 0.99999994, not 1.0.
uvec2 pcg2d(uvec2 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * 1664525u;
    v.y += v.x * 1664525u;
    v = v ^ (v >> 16u);
    v.x += v.y * 1664525u;
    v.y += v.x * 1664525u;
    return v ^ (v >> 16u);
}

vec3 dither_8bit(vec3 v) {
    const vec2 n = vec2(pcg2d(uvec2(gl_FragCoord.xy))) * (1.0 / 4294967296.0);
    const float half_step = 0.5 / 255.0;
    const vec3 inside = vec3(greaterThan(v, vec3(half_step))) * vec3(lessThan(v, vec3(1.0 - half_step)));
    return v + inside * ((n.x + n.y - 1.0) / 255.0);
}

// spartanport: SMPTE ST 2084 (PQ): nits to the PQ value in [0, 1], and back.
const float pq_m1 = 0.1593017578125, pq_m2 = 78.84375, pq_c1 = 0.8359375, pq_c2 = 18.8515625, pq_c3 = 18.6875;
vec3 pq_encode(vec3 nits) {
    const vec3 p = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(pq_m1));
    return pow((pq_c1 + pq_c2 * p) / (1.0 + pq_c3 * p), vec3(pq_m2));
}
float pq_encode(float nits) {
    return pq_encode(vec3(nits)).x;
}
float pq_decode(float e) {
    const float p = pow(clamp(e, 0.0, 1.0), 1.0 / pq_m2);
    return 10000.0 * pow(max(p - pq_c1, 0.0) / (pq_c2 - pq_c3 * p), 1.0 / pq_m1);
}

// spartanport: the SDR picture to HDR10 (Rec.2020 primaries, SMPTE ST 2084 PQ), from AjncSystem's
// Shadow of the Colossus port. `lin` is the SDR picture in linear light, white at 1. White is shown at
// hdr_paper_white nits; the highlights get up to 1.5 times that, smoothly from 60% of white, one
// factor per pixel so the hue stays. The highlights are then fitted under hdr_peak with the EETF of
// ITU-R BT.2390 (BT.2408 Annex 5), applied to the brightest channel in PQ and turned into one factor
// for the pixel, so the hue stays: the source maximum LW is paper white x 1.5 (the brightest the
// boost makes), the target maximum is hdr_peak and black stays 0 (no black lift). In PQ normalised
// by LW, the curve is the identity up to KS = 1.5 maxLum - 0.5 and a Hermite spline above it that
// ends at exactly the peak. When LW fits under the peak (maxLum >= 1) the picture is untouched. With
// the sliders' ranges maxLum is at least 0.9, so KS stays above 0.85. vk_presenter.cpp (screenshots)
// inverts it. Last, the BT.2087 matrix takes Rec.709 to Rec.2020.
const float highlight_gain = 1.5; // SpartanGraphics::HdrHighlightGain
vec3 sdr_to_hdr10(vec3 lin) {
    lin = max(lin, 0.0);
    const float peak = max(lin.r, max(lin.g, lin.b));
    const float t = smoothstep(0.6, 1.0, peak);
    lin *= 1.0 + (highlight_gain - 1.0) * t * t;
    vec3 nits = lin * pp.hdr_paper_white;
    const float source_pq = pq_encode(pp.hdr_paper_white * highlight_gain);
    const float max_lum = pq_encode(pp.hdr_peak) / source_pq;
    const float ks = 1.5 * max_lum - 0.5;
    const float m = max(nits.r, max(nits.g, nits.b));
    const float e1 = min(pq_encode(m) / source_pq, 1.0);
    if (max_lum < 1.0 && e1 > ks) {
        const float s = (e1 - ks) / (1.0 - ks), s2 = s * s, s3 = s2 * s;
        const float e2 = (2.0 * s3 - 3.0 * s2 + 1.0) * ks + (s3 - 2.0 * s2 + s) * (1.0 - ks) +
                         (-2.0 * s3 + 3.0 * s2) * max_lum;
        nits *= pq_decode(e2 * source_pq) / m;
    }
    const mat3 to2020 = mat3(0.6274, 0.0691, 0.0164,
                             0.3293, 0.9195, 0.0880,
                             0.0433, 0.0114, 0.8956);
    return pq_encode(to2020 * nits);
}

// spartanport: native HDR (hdr 3; docs/HDR.md). `encoded` is the game's picture as its 8-bit display
// buffer would hold it (sRGB-encoded), but from float targets: highlights above white are kept. Its white
// is UI Brightness: the scene in it was scaled from Game Brightness when the game copied it into the
// display buffer (hdr_intermediate.comp), before the HUD was drawn. The steps are RenoDX's SwapChainPass
// for an HDR10 output (draw.hlsl), with RenoDX's "Vanilla+" highlight roll-off in front of its scaling:
//   1. sRGB decode, then the selected gamma correction (2.2 by default: mid tones as on a PC monitor);
//   2. above the scene's white, luminance rolls off towards the peak (ExponentialRollOff), one factor
//      per pixel, so hue and saturation stay; the scene's white and everything below are untouched;
//   3. to Rec.2020, RenoDX's gamut compression and its clamp of the brightest channel to the peak; PQ.
// GLSL ports of the RenoDX functions: hdr/renodx.glsl (MIT, gpu/third_party/renodx/LICENSE).
vec3 native_hdr10(vec3 encoded) {
    vec3 lin = renodx_correct_gamma(renodx_srgb_decode_safe(encoded), pp.hdr_gamma_correction);
    // The scene's white in UI-white units, corrected like the picture (never below the UI's white).
    const float game_white =
        max(1.0, renodx_correct_gamma(vec3(pp.hdr_scene_white), pp.hdr_gamma_correction).x);
    const float peak = pp.hdr_peak / pp.hdr_paper_white;
    const float y = dot(lin, RENODX_BT709_Y);
    if (peak <= game_white) {
        lin *= y > peak ? peak / y : 1.0;
    } else if (y > game_white) {
        lin *= renodx_exponential_roll_off(y, game_white, peak) / y;
    }
    vec3 nits = renodx_gamut_compress_bt2020(lin * RENODX_BT709_TO_BT2020) * pp.hdr_paper_white;
    const float max_channel = max(max(nits.r, max(nits.g, nits.b)), pp.hdr_peak);
    nits *= pp.hdr_peak / max_channel;
    return pq_encode(nits);
}

void main() {
    if (any(lessThan(uv, pp.picture.xy)) || any(greaterThan(uv, pp.picture.zw))) {
        color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec4 color_linear = texture(texSampler, uv);
    if (pp.hdr == 1u) {
        color = color_linear;
    } else if (pp.hdr == 3u) {
        // spartanport: native HDR. srgb_input: the texel holds the encoded value (a float target, or a
        // 10-bit sRGB buffer through a UNORM view); otherwise an sRGB view decoded it. The picture
        // controls work on a clipped SDR value, so they do not apply here.
        const vec3 encoded = pp.srgb_input ? color_linear.rgb : renodx_srgb_encode_safe(color_linear.rgb);
        color = vec4(native_hdr10(encoded), 1.0);
    } else if (pp.hdr == 2u) {
        // spartanport: encoded as for an SDR display, with the game's own gamma and the player's
        // picture controls (no dither: the output has 10 bits), then decoded with the 2.2 power of a
        // PC monitor. picture_power is display gamma / 2.2, so the Gamma control means the same here
        // as in SDR. Alpha 1: NVIDIA's DXGI-layered present blends a borderless window with the
        // desktop by the frame's alpha (MMadmer's Shadow of the Colossus port).
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        vec3 encoded = gamma(color_linear.rgb);
        if (pp.picture_adjust) encoded = picture_adjust(encoded);
        color = vec4(sdr_to_hdr10(pow(clamp(encoded, 0.0, 1.0), vec3(2.2))), 1.0);
    } else {
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        vec3 encoded = gamma(color_linear.rgb);
        if (pp.picture_adjust) encoded = dither_8bit(picture_adjust(encoded));
        color = vec4(encoded, color_linear.a);
    }
}
