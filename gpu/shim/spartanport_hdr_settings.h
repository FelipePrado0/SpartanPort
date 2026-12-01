// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: native HDR settings (docs/HDR.md), one table in the shape of RenoDX's
// src/templates/settings.hpp: the same keys, labels, ranges, defaults and parse rules as RenoDX's own
// addons, so a value means what it means there. Peak and Game Brightness are the HDR page's
// "HDR peak brightness" and "HDR brightness" (SpartanSettings::hdr_peak, hdr_paper_white), shared with
// the SDR expansion and "Match Windows HDR settings". The ini stores each slider as hdr_<Key>.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <string_view>

namespace SpartanHdrSettings {

enum class Section { ToneMapping, SceneGrading, ColorGrading, Video };
inline constexpr const char* SectionNames[] = {"Tone Mapping", "Scene Grading", "Color Grading",
                                               "Cutscene Videos"};

enum class Parse { None, Percent, TwoPercent };

struct Setting {
    const char* key;
    const char* label;
    Section section;
    float default_value;
    float min = 0.0f;
    float max = 100.0f;
    const char* format = "%.0f";
    std::array<const char*, 4> labels{}; ///< an integer choice when labels[0] is set
    Parse parse = Parse::None;
    const char* tooltip = "";
    /// Acts only with native HDR on (float scene targets); greyed out otherwise.
    bool native = true;

    [[nodiscard]] constexpr bool IsChoice() const noexcept {
        return labels[0] != nullptr;
    }
    [[nodiscard]] constexpr int ChoiceCount() const noexcept {
        int n = 0;
        while (n < int(labels.size()) && labels[n] != nullptr) {
            ++n;
        }
        return n;
    }
};

enum Id : std::size_t {
    ToneMapUINits,
    ToneMapGammaCorrection,
    SceneGradeStrength,
    ColorGradeExposure,
    ColorGradeHighlights,
    ColorGradeShadows,
    ColorGradeContrast,
    ColorGradeSaturation,
    VideoUpscaling,
    VideoAutoHDR,
    ToneMapVideoNits,
    Count
};

// RenoDX's template settings that act on Vanilla+ (the tone mapper upstream uses; docs/HDR.md). RenoDRT's
// own controls (scaling, working colour space, hue processor, white clip, hue correction, highlight
// saturation, blowout, flare) have no effect on it and are left out.
inline constexpr std::array<Setting, Count> Settings{{
    {.key = "ToneMapUINits", .label = "UI Brightness", .section = Section::ToneMapping, .default_value = 200.0f,
     .min = 80.0f, .max = 500.0f,
     .tooltip = "Sets the brightness of UI and HUD elements in nits. With \"Match Windows HDR settings\" it "
                "follows HDR brightness."},
    {.key = "ToneMapGammaCorrection", .label = "Gamma Correction", .section = Section::ToneMapping,
     .default_value = 1.0f, .max = 2.0f, .labels = {"Off", "2.2", "BT.1886"},
     .tooltip = "Emulates a display EOTF. 2.2: mid tones as on a PC monitor (the game's look in SDR)."},
    {.key = "SceneGradeStrength", .label = "Strength", .section = Section::SceneGrading,
     .default_value = 100.0f, .parse = Parse::Percent,
     .tooltip = "How much of the game's own colour grade (its LUT) is applied. 0: the ungraded scene."},
    {.key = "ColorGradeExposure", .label = "Exposure", .section = Section::ColorGrading, .default_value = 1.0f,
     .max = 2.0f, .format = "%.2f"},
    {.key = "ColorGradeHighlights", .label = "Highlights", .section = Section::ColorGrading,
     .default_value = 50.0f, .parse = Parse::TwoPercent},
    {.key = "ColorGradeShadows", .label = "Shadows", .section = Section::ColorGrading, .default_value = 50.0f,
     .parse = Parse::TwoPercent},
    {.key = "ColorGradeContrast", .label = "Contrast", .section = Section::ColorGrading,
     .default_value = 50.0f, .parse = Parse::TwoPercent},
    {.key = "ColorGradeSaturation", .label = "Saturation", .section = Section::ColorGrading,
     .default_value = 50.0f, .parse = Parse::TwoPercent},
    // Not RenoDX template settings: upscaling is a SpartanPort addition; Video AutoHDR and Video
    // Brightness are as RenoDX's released mods name them ("VideoAutoHDR", "ToneMapVideoNits", 500 nits),
    // off by default (the videos are SDR; AutoHDR expands them).
    {.key = "VideoUpscaling", .label = "Video Upscaling", .section = Section::Video, .default_value = 0.0f,
     .max = 2.0f, .labels = {"Original", "Lanczos", "FSR 1"},
     .tooltip = "How the 1080p prerendered videos are scaled to the screen. Original: the game's bilinear "
                "stretch. Lanczos: a sharper filter. FSR 1: AMD's edge-adaptive upscaler (EASU). None adds "
                "detail the video does not have.",
     .native = false},
    {.key = "VideoAutoHDR", .label = "Video AutoHDR", .section = Section::Video, .default_value = 0.0f,
     .max = 1.0f, .labels = {"Off", "On"},
     .tooltip = "Upgrades the SDR prerendered videos to HDR (RenoDX's UpscaleVideoPass). Off shows them as "
                "made."},
    {.key = "ToneMapVideoNits", .label = "Video Brightness", .section = Section::Video, .default_value = 500.0f,
     .min = 48.0f, .max = 1000.0f, .tooltip = "Sets the peak brightness for video content in nits"},
}};

[[nodiscard]] constexpr float ParseValue(const Setting& s, float value) noexcept {
    switch (s.parse) {
    case Parse::Percent:
        return value * 0.01f;
    case Parse::TwoPercent:
        return value * 0.02f;
    case Parse::None:
        break;
    }
    return value;
}

[[nodiscard]] constexpr float Clamp(const Setting& s, float value) noexcept {
    return value < s.min ? s.min : value > s.max ? s.max : value;
}

/// The setting whose ini key is "hdr_<key>", or Count.
[[nodiscard]] constexpr Id FromIniKey(std::string_view ini_key) noexcept {
    constexpr std::string_view prefix = "hdr_";
    if (!ini_key.starts_with(prefix)) {
        return Count;
    }
    ini_key.remove_prefix(prefix.size());
    for (std::size_t i = 0; i < Settings.size(); ++i) {
        if (ini_key == Settings[i].key) {
            return Id(i);
        }
    }
    return Count;
}

/// The slider values, live: the menu writes, the presenter and the rasterizer's passes read.
struct Values {
    std::array<std::atomic<float>, Count> value;
    Values() {
        Reset();
    }
    void Reset() {
        for (std::size_t i = 0; i < Count; ++i) {
            value[i] = Settings[i].default_value;
        }
    }
    [[nodiscard]] float operator[](std::size_t i) const noexcept {
        return value[i].load(std::memory_order_relaxed);
    }
    /// The value as the shaders use it (Parse applied).
    [[nodiscard]] float Parsed(Id id) const noexcept {
        return ParseValue(Settings[id], (*this)[id]);
    }
};

} // namespace SpartanHdrSettings
