#pragma once
// Where the overlay's things go in a window of any shape (tests/test_overlay_layout.cpp).

#include <algorithm>
#include <cmath>
#include <utility>

namespace SpartanLayout {

/// Pixels per unit where all of the layout has to be in the window (the saves, the loading screen):
/// 1 at 1080p, by the width in a window narrower than 4:3.
inline float FitScale(float width, float height) {
    return std::min(height / 1080.0f, width / 1440.0f);
}

/// The scale of the menu and of what is over the game: by the height, not under 0.75 so that it can be
/// read, and by the width where the menu's tabs would not fit side by side (they do in 854x480).
inline float UiScale(float width, float height) {
    return std::min(std::max(height / 1080.0f, 0.75f), width / 1138.0f);
}

/// A place the camera sees (`right` and `up`: shares of its lens' tangent), in the picture, -1 to 1 both
/// ways. `lens`: what the picture's shape and the field of view multiply that tangent by.
inline std::pair<float, float> InPicture(float right, float up, float lens, float shape) {
    lens = std::max(lens, 0.1f);
    return {right / lens, up / lens * shape};
}

} // namespace SpartanLayout
