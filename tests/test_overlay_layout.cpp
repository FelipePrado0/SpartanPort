// The overlay in windows of every shape (gpu/shim/spartanport_overlay_layout.h).
#include <cassert>
#include <cmath>
#include <initializer_list>

#include "spartanport_overlay_layout.h"

using namespace SpartanLayout;

static bool Near(float a, float b, float by = 1e-3f) {
    return std::abs(a - b) <= by;
}

int main() {
    struct Size {
        float w, h;
    };
    // 4:3 and wider: by the height, as always.
    for (const auto [w, h] : {Size{854, 480}, {1280, 720}, {1920, 1080}, {3840, 2160}, {7680, 4320}, {1280, 800},
                              {1920, 1200}, {1280, 960}, {2560, 1920}, {1080, 810}, {3440, 1440}, {5120, 1440}, {11520, 2160}}) {
        assert(Near(FitScale(w, h), h / 1080.0f));
        assert(Near(UiScale(w, h), std::max(h / 1080.0f, 0.75f)));
    }
    // Narrower, or too small for 0.75: by the width, so the tabs and the texts have their room.
    for (const auto [w, h] : {Size{1080, 1920}, {1200, 1920}, {1080, 1440}, {800, 1280}, {640, 360}, {640, 480}, {360, 640}}) {
        assert(w / UiScale(w, h) >= 1137.0f);
        assert(w / FitScale(w, h) >= 1439.0f && h / FitScale(w, h) >= 1079.0f);
    }
    assert(Near(UiScale(1080, 1920), 1080 / 1138.0f)); // large enough to read on a screen stood up

    // The lens' tangent is half the picture's width in 16:9 and in narrower ones, which show more above
    // and below; a wider one has its factor in the lens.
    const auto [r43, u43] = InPicture(0.5f, 0.5f, 1.0f, 4.0f / 3);
    assert(Near(r43, 0.5f) && Near(u43, 0.5f * 4 / 3));
    const auto [r32, u32] = InPicture(0.5f, 0.5f, 2.0f, 32.0f / 9);
    assert(Near(r32, 0.25f) && Near(u32, 0.5f * 16 / 9));
}
