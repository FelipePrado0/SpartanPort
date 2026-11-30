// SPDX-FileCopyrightText: Copyright 2026 SpartanPort contributors
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
//
// spartanport: native HDR (docs/HDR.md). GLSL ports of the RenoDX functions the native-HDR passes use,
// with RenoDX's names and defaults, so each pass reads like the RenoDX code it follows.
//
// Ported from RenoDX, https://github.com/clshortfuse/renodx (src/shaders, commit bfdb52d3, 2026-11-11):
// Copyright (c) 2025 Carlos Lopez Jr., MIT License; the full notice is in gpu/third_party/renodx/LICENSE.
// Sources: color/srgb.hlsl, color/gamma.hlsl, colorcorrect.hlsl (Gamma, GammaSafe, Luminance, HueOKLab),
// color/oklab.hlsl, color/rgb.hlsl, colorgrade.hlsl (UserColorGrading, versions 4), tonemap.hlsl
// (UpgradeToneMap, ExponentialRollOff), inverse_tonemap.hlsl (bt2446a), draw.hlsl
// (ComputeUntonemappedGraded, RenderIntermediatePass, UpscaleVideoPass, GamutCompress).
// Each port was checked against RenoDX's HLSL compiled for the CPU (docs/HDR.md, "Credits").

#ifndef SPARTANPORT_HDR_RENODX_GLSL
#define SPARTANPORT_HDR_RENODX_GLSL

// RenoDX's gamma-correction choices (draw.hlsl GAMMA_CORRECTION_*): 0 none, 1 gamma 2.2, 2 gamma 2.4.
const float RENODX_GAMMA_NONE = 0.0;
const float RENODX_GAMMA_2_2 = 1.0;
const float RENODX_GAMMA_2_4 = 2.0;

const vec3 RENODX_BT709_Y = vec3(0.2126390059, 0.7151686788, 0.0721923154);
const vec3 RENODX_BT2020_Y = vec3(0.2627002120, 0.6779980715, 0.0593017165);

// RenoDX's row-major matrices as written; GLSL fills columns, so they multiply from the right (v * M).
const mat3 RENODX_BT709_TO_BT2020 = mat3(0.6274038959, 0.3292830384, 0.0433130657,
                                         0.0690972894, 0.9195403951, 0.0113623156,
                                         0.0163914389, 0.0880133079, 0.8955952532);
const mat3 RENODX_BT2020_TO_BT709 = mat3(1.6604910021, -0.5876411388, -0.0728498633,
                                         -0.1245504745, 1.1328998971, -0.0083494226,
                                         -0.0181507634, -0.1005788980, 1.1187296614);
const mat3 RENODX_BT709_TO_OKLAB_LMS = mat3(0.4122214708, 0.5363325363, 0.0514459929,
                                            0.2119034982, 0.6806995451, 0.1073969566,
                                            0.0883024619, 0.2817188376, 0.6299787005);
const mat3 RENODX_OKLAB_LMS_TO_OKLAB = mat3(0.2104542553, 0.7936177850, -0.0040720468,
                                            1.9779984951, -2.4285922050, 0.4505937099,
                                            0.0259040371, 0.7827717662, -0.8086757660);
const mat3 RENODX_OKLAB_TO_OKLAB_LMS = mat3(1.0, 0.3963377774, 0.2158037573,
                                            1.0, -0.1055613458, -0.0638541728,
                                            1.0, -0.0894841775, -1.2914855480);
const mat3 RENODX_OKLAB_LMS_TO_BT709 = mat3(4.0767416621, -3.3077115913, 0.2309699292,
                                            -1.2684380046, 2.6097574011, -0.3413193965,
                                            -0.0041960863, -0.7034186147, 1.7076147010);
const mat3 RENODX_BT709_TO_AP1 = mat3(0.6130974024, 0.3395231462, 0.0473794514,
                                      0.0701937225, 0.9163538791, 0.0134523985,
                                      0.0206155929, 0.1095697729, 0.8698146342);
const mat3 RENODX_AP1_TO_BT709 = mat3(1.7050509927, -0.6217921207, -0.0832588720,
                                      -0.1302564175, 1.1408047366, -0.0105483191,
                                      -0.0240033568, -0.1289689761, 1.1529723329);

float renodx_sign_pow(float x, float e) {
    return sign(x) * pow(abs(x), e);
}
vec3 renodx_sign_pow(vec3 v, float e) {
    return sign(v) * pow(abs(v), vec3(e));
}
float renodx_divide_safe(float a, float b, float fallback) {
    return b == 0.0 ? fallback : a / b;
}

// srgb::Encode / Decode (unsafe: no sign handling, as RenoDX's).
vec3 renodx_srgb_encode(vec3 c) {
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThanEqual(c, vec3(0.0031308)));
}
vec3 renodx_srgb_decode(vec3 c) {
    return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, lessThanEqual(c, vec3(0.04045)));
}
float renodx_srgb_encode(float c) {
    return renodx_srgb_encode(vec3(c)).x;
}
// srgb::EncodeSafe / DecodeSafe: the sign kept, the curve continued above 1.
vec3 renodx_srgb_encode_safe(vec3 c) {
    return sign(c) * renodx_srgb_encode(abs(c));
}
vec3 renodx_srgb_decode_safe(vec3 c) {
    return sign(c) * renodx_srgb_decode(abs(c));
}

// correct::GammaSafe: from the sRGB curve to a pure power (pow_to_srgb false), or back (true).
vec3 renodx_gamma_safe(vec3 c, bool pow_to_srgb, float gamma) {
    const vec3 a = abs(c);
    const vec3 r = pow_to_srgb ? renodx_srgb_decode(pow(a, vec3(1.0 / gamma))) : pow(renodx_srgb_encode(a), vec3(gamma));
    return sign(c) * r;
}
// correct::Gamma (scalar, no sign handling).
float renodx_gamma(float c, bool pow_to_srgb, float gamma) {
    return pow_to_srgb ? renodx_srgb_decode(vec3(pow(c, 1.0 / gamma))).x : pow(renodx_srgb_encode(c), gamma);
}
// The gamma correction a RenoDX setting selects (none, 2.2, 2.4), from sRGB-linear to display-linear.
vec3 renodx_correct_gamma(vec3 c, float gamma_correction) {
    if (gamma_correction == RENODX_GAMMA_2_2) {
        return renodx_gamma_safe(c, false, 2.2);
    }
    if (gamma_correction == RENODX_GAMMA_2_4) {
        return renodx_gamma_safe(c, false, 2.4);
    }
    return c;
}
vec3 renodx_uncorrect_gamma(vec3 c, float gamma_correction) {
    if (gamma_correction == RENODX_GAMMA_2_2) {
        return renodx_gamma_safe(c, true, 2.2);
    }
    if (gamma_correction == RENODX_GAMMA_2_4) {
        return renodx_gamma_safe(c, true, 2.4);
    }
    return c;
}

vec3 renodx_oklab_from_bt709(vec3 c) {
    const vec3 lms = c * RENODX_BT709_TO_OKLAB_LMS;
    return renodx_sign_pow(lms, 1.0 / 3.0) * RENODX_OKLAB_LMS_TO_OKLAB;
}
vec3 renodx_bt709_from_oklab(vec3 lab) {
    const vec3 lms = lab * RENODX_OKLAB_TO_OKLAB_LMS;
    return (lms * lms * lms) * RENODX_OKLAB_LMS_TO_BT709;
}
// bt709::clamp::AP1.
vec3 renodx_clamp_ap1(vec3 c) {
    return max(c * RENODX_BT709_TO_AP1, 0.0) * RENODX_AP1_TO_BT709;
}

// correct::Hue (HueOKLab) at strength 1: `incorrect`'s lightness and chrominance, `correct`'s hue.
vec3 renodx_hue_oklab(vec3 incorrect, vec3 correct) {
    vec3 incorrect_lab = renodx_oklab_from_bt709(incorrect);
    const vec3 correct_lab = renodx_oklab_from_bt709(correct);
    const float pre = length(incorrect_lab.yz);
    vec2 ab = correct_lab.yz;
    const float post = length(ab);
    ab *= post == 0.0 ? 1.0 : pre / post;
    incorrect_lab.yz = ab;
    return renodx_clamp_ap1(renodx_bt709_from_oklab(incorrect_lab));
}

// tonemap::UpgradeToneMap, no auto-correction.
vec3 renodx_upgrade_tone_map(vec3 untonemapped, vec3 tonemapped, vec3 graded, float strength) {
    const float y_untonemapped = dot(untonemapped, RENODX_BT709_Y);
    const float y_tonemapped = dot(tonemapped, RENODX_BT709_Y);
    const float y_graded = dot(graded, RENODX_BT709_Y);
    float ratio;
    if (y_untonemapped < y_tonemapped) {
        ratio = y_untonemapped / y_tonemapped;
    } else {
        const float y_delta = max(0.0, y_untonemapped - y_tonemapped);
        ratio = y_graded > 0.0 ? (y_graded + y_delta) / y_graded : 0.0;
    }
    return mix(untonemapped, renodx_hue_oklab(graded * ratio, graded), strength);
}

// draw::ComputeUntonemappedGraded(untonemapped, graded, neutral) with RenoDX's defaults (no per-channel
// corrections, no auto-correction); strength is Scene Grading Strength.
vec3 renodx_compute_untonemapped_graded(vec3 untonemapped, vec3 graded, vec3 neutral, float strength) {
    if (strength == 0.0) {
        return untonemapped;
    }
    return renodx_upgrade_tone_map(untonemapped, neutral, graded, strength);
}

// tonemap::ExponentialRollOff: x above `start` approaches `peak`, slope 1 at `start`.
float renodx_exponential_roll_off(float x, float start, float peak) {
    const float range = peak - start;
    return x <= start ? x : start + range * (1.0 - exp(-(x - start) / range));
}

// colorgrade.hlsl, versions 4 (RenoDX's defaults), mid grey 0.18.
float renodx_grade_contrast(float x, float contrast) {
    return pow(x / 0.18, contrast) * 0.18;
}
float renodx_grade_smoothstep5(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}
float renodx_grade_highlights(float x, float highlights) {
    const float mid_gray = 0.18;
    if (highlights == 1.0) {
        return x;
    }
    float t = 0.0;
    if (x > mid_gray) {
        t = clamp(log2(x / mid_gray) / log2(1.0 / mid_gray), 0.0, 1.0);
    }
    t = renodx_grade_smoothstep5(t);
    if (highlights > 1.0) {
        return mix(x, mid_gray * pow(x / mid_gray, highlights), t);
    }
    const float b = mid_gray * pow(x / mid_gray, 2.0 - highlights);
    return renodx_divide_safe(x * x, mix(x, b, t), x);
}
float renodx_grade_shadows(float x, float shadows) {
    const float mid_gray = 0.18;
    if (shadows == 1.0) {
        return x;
    }
    const float ratio = max(renodx_divide_safe(x, mid_gray, 0.0), 0.0);
    const float base_term = x * mid_gray;
    const float base_scale = renodx_divide_safe(base_term, ratio, 0.0);
    const float shadow_floor = mid_gray / 16.0;
    float t = 1.0;
    if (x > shadow_floor) {
        t = clamp(log2(x / mid_gray) / log2(shadow_floor / mid_gray), 0.0, 1.0);
    }
    t = renodx_grade_smoothstep5(t);
    if (shadows > 1.0) {
        const float raised = x * (1.0 + renodx_divide_safe(base_term, pow(ratio, shadows), 0.0));
        const float reference = x * (1.0 + base_scale);
        return x + (raised - reference) * t;
    }
    const float lowered = x * (1.0 - renodx_divide_safe(base_term, pow(ratio, 2.0 - shadows), 0.0));
    const float reference = x * (1.0 - base_scale);
    return x + (lowered - reference) * t;
}

// grade::UserColorGrading(color, exposure, highlights, shadows, contrast, saturation) as RenoDX's tone-map
// pass calls it for a non-RenoDRT tone mapper: hue correction to the input at strength 1, no dechroma. At
// the defaults (all 1) the colour is returned as it is, as the game drew it.
vec3 renodx_user_color_grading(vec3 bt709, float exposure, float highlights, float shadows, float contrast,
                               float saturation) {
    if (exposure == 1.0 && highlights == 1.0 && shadows == 1.0 && contrast == 1.0 && saturation == 1.0) {
        return bt709;
    }
    vec3 color = bt709 * exposure;
    const float y = dot(color, RENODX_BT709_Y);
    const float y_final =
        renodx_grade_shadows(renodx_grade_highlights(renodx_grade_contrast(y, contrast), highlights), shadows);
    color *= renodx_divide_safe(y_final, y, 1.0);
    vec3 perceptual_new = renodx_oklab_from_bt709(color);
    const vec3 perceptual_old = renodx_oklab_from_bt709(bt709);
    const float chrominance_pre = length(perceptual_new.yz);
    perceptual_new.yz = perceptual_old.yz;
    const float chrominance_post = length(perceptual_new.yz);
    perceptual_new.yz *= renodx_divide_safe(chrominance_pre, chrominance_post, 1.0);
    perceptual_new.yz *= saturation;
    return renodx_clamp_ap1(renodx_bt709_from_oklab(perceptual_new));
}

// draw::RenderIntermediatePass with linear intermediate encoding: the game's picture from Game Brightness
// to UI Brightness units (scaling = game nits / UI nits), through the gamma correction.
vec3 renodx_render_intermediate(vec3 linear, float scaling, float gamma_correction) {
    return renodx_uncorrect_gamma(renodx_correct_gamma(linear, gamma_correction) * scaling, gamma_correction);
}

// tonemap::inverse::bt2446a::BT2020 (input: SDR at sdr_nits, BT.1886 2.4, in BT.2020).
vec3 renodx_bt2446a_inverse_bt2020(vec3 color, float sdr_nits, float target_nits) {
    const float inverse_gamma = 2.4;
    const float gamma = 1.0 / inverse_gamma;
    color = pow(color, vec3(gamma));
    const float y_tmo = dot(color, RENODX_BT2020_Y);
    const vec3 chromas_bt2020 = 2.0 - 2.0 * RENODX_BT2020_Y;
    const vec3 chromas_sdr = (color - y_tmo) / chromas_bt2020;
    const float y_sdr = y_tmo + max(0.1 * chromas_sdr.r, 0.0);
    const float p_sdr = 1.0 + 32.0 * pow(sdr_nits / 10000.0, gamma);
    const float y_c = log((y_sdr * (p_sdr - 1.0)) + 1.0) / log(p_sdr);
    const float y_p_0 = y_c / 1.0770;
    const float y_p_2 = (y_c - 0.5000) / 0.5000;
    const float y_p_1 = (-2.7811 + sqrt(4.83307641 - 4.604 * y_c)) / -2.302;
    float y_p;
    if (y_p_0 <= 0.7399) {
        y_p = y_p_0;
    } else if (y_p_1 > 0.7399 && y_p_1 < 0.9909) {
        y_p = y_p_1;
    } else if (y_p_2 >= 0.9909) {
        y_p = y_p_2;
    } else {
        y_p = y_p_1;
    }
    const float p_hdr = 1.0 + 32.0 * pow(target_nits / 10000.0, gamma);
    const float y_ = (pow(p_hdr, y_p) - 1.0) / (p_hdr - 1.0);
    const float col_scale = y_ > 0.0 ? y_sdr / (1.1 * y_) : 1.0;
    color = (chromas_bt2020 * chromas_sdr) / col_scale + y_;
    color = clamp(color, 0.0, 1.0);
    color = pow(color, vec3(inverse_gamma));
    return color * target_nits;
}

// draw::UpscaleVideoPass (RenoDX's Video AutoHDR): an SDR video colour, gamma-encoded, in and out.
// gamma_correction is the draw config's value, compared as RenoDX compares it (with its ENCODING_*
// numbers: 2 is gamma 2.2, 3 gamma 2.4).
vec3 renodx_upscale_video(vec3 color, float peak_nits, float diffuse_nits, float gamma_correction) {
    color = pow(color, vec3(2.4));
    float scaling = peak_nits / diffuse_nits;
    float video_peak = peak_nits / (diffuse_nits / 203.0);
    video_peak = renodx_gamma(video_peak, false, 2.4);
    scaling = renodx_gamma(scaling, false, 2.4);
    if (gamma_correction == 2.0) {
        video_peak = renodx_gamma(video_peak, true, 2.2);
        scaling = renodx_gamma(scaling, true, 2.2);
    } else if (gamma_correction == 3.0) {
        video_peak = renodx_gamma(video_peak, true, 2.4);
        scaling = renodx_gamma(scaling, true, 2.4);
    }
    const vec3 bt2020 = color * RENODX_BT709_TO_BT2020;
    color = renodx_bt2446a_inverse_bt2020(bt2020, 100.0, video_peak) * RENODX_BT2020_TO_BT709;
    color /= video_peak;
    color *= scaling;
    return renodx_sign_pow(color, 1.0 / 2.4);
}

// draw.hlsl's gamut compression for the swap chain: negative channels pulled towards the pixel's
// luminance, in the gamma that puts mid grey (0.18) at 50 %.
vec3 renodx_gamut_compress_bt2020(vec3 c) {
    const float mid_gray_gamma = log(1.0 / pow(10.0, 0.75)) / log(0.5);
    const float gray = dot(c, RENODX_BT2020_Y);
    const vec3 e = renodx_sign_pow(c, 1.0 / mid_gray_gamma);
    const float e_gray = renodx_sign_pow(gray, 1.0 / mid_gray_gamma);
    const float lowest = min(0.0, min(e.r, min(e.g, e.b)));
    const float distance = e_gray - lowest;
    const float scale = distance != 0.0 ? 1.0 - (-lowest / distance) : 1.0;
    return renodx_sign_pow(mix(vec3(e_gray), e, scale), mid_gray_gamma);
}

#endif
