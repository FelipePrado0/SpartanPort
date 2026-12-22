// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>

// spartanport: the game draws its H.264 cutscenes (libSceVideodec) in a centered 16:9 picture, as it
// fits its 2D layer to the display aspect ratio, and never clears the rest of the display buffer:
// at 16:9 the picture covers all of it. At the Ultrawide mod's sizes the last 3D frame stayed
// around the picture, so the presenter draws it black in the frames that show the cutscene.
namespace Vulkan::MovieBars {

// Normalized coordinates of the display buffer.
struct Rect {
    float x0, y0, x1, y1;
};

constexpr Rect Whole{0.0f, 0.0f, 1.0f, 1.0f};

// The 16:9 picture centered in a width x height display buffer; the whole buffer when it is
// 16:9 within 1% (the built-in sizes: 480p is 854x480).
inline Rect Picture(uint32_t width, uint32_t height) {
    if (!width || !height) {
        return Whole;
    }
    const float aspect = float(width) / float(height), wide = 16.0f / 9.0f;
    if (std::abs(aspect / wide - 1.0f) < 0.01f) {
        return Whole;
    }
    if (aspect > wide) {
        const float side = (1.0f - wide / aspect) / 2.0f;
        return {side, 0.0f, 1.0f - side, 1.0f};
    }
    const float top = (1.0f - aspect / wide) / 2.0f;
    return {0.0f, top, 1.0f, 1.0f - top};
}

// Whether the frame being presented shows a cutscene, and the part of the display buffer to show.
//
// The decoder alone does not tell: the game decodes ahead, so it fills its picture buffers while the
// scene before the cutscene still plays (a new game: the main menu), and hands out the last picture
// up to two seconds before the cutscene ends. The bars follow the draw that puts the picture on the
// screen instead (Rasterizer::BindTextures).
class Cutscene {
public:
    // Flips without that draw before the cutscene counts as over.
    static constexpr uint32_t HoldFlips = 1;
    // A cutscene whose draw is not recognised (another build of the game) keeps the decoder's bars:
    // until this long after a picture (they come 30 a second), once more of its own were decoded
    // without the draw than the game can hold back (it has 24 buffers).
    static constexpr int64_t HoldMs = 250;
    static constexpr uint32_t DecodedAhead = 32;

    /// The game created a decoder, as it does for each cutscene (any thread).
    void NoteStart() {
        started.store(decoded.load(std::memory_order_relaxed), std::memory_order_release);
    }

    /// The decoder handed the game a picture (any thread).
    void NoteDecoded(int64_t now_ms) {
        decoded_ms.store(now_ms, std::memory_order_relaxed);
        decoded.fetch_add(1, std::memory_order_relaxed);
    }

    /// A draw of the current frame samples the cutscene's picture (any thread that records draws).
    void NoteDrawn() {
        drawn.store(true, std::memory_order_relaxed);
    }

    /// Once per flip, after the frame's draws (presenter).
    Rect Flip(uint32_t width, uint32_t height, int64_t now_ms) {
        const uint32_t start = started.load(std::memory_order_acquire); // before `decoded`: never past it
        const uint32_t pictures = decoded.load(std::memory_order_relaxed);
        if (drawn.exchange(false, std::memory_order_relaxed)) {
            ++draws;
            gaps += flips_since_draw;
            flips_since_draw = 0;
            pictures_at_draw = pictures;
        } else if (flips_since_draw <= HoldFlips) {
            ++flips_since_draw;
        }
        const bool by_draw = flips_since_draw <= HoldFlips;
        const bool by_decoder = pictures - std::max(pictures_at_draw, start) > DecodedAhead &&
                                now_ms - decoded_ms.load(std::memory_order_relaxed) <= HoldMs;
        if (showing != (by_draw || by_decoder)) {
            showing = !showing;
            if (showing) {
                draws = by_draw;
                gaps = 0;
                std::printf("Cutscene: on screen (%u pictures decoded%s)\n", pictures,
                            by_decoder ? ", its draw is not recognised" : "");
            } else {
                std::printf("Cutscene: over (%u pictures decoded, drawn in %u frames, missing in %u between them)\n",
                            pictures, draws, gaps);
            }
        }
        return showing ? Picture(width, height) : Whole;
    }

private:
    std::atomic<int64_t> decoded_ms{0};
    std::atomic<uint32_t> decoded{0};
    std::atomic<uint32_t> started{0}; ///< `decoded` when the decoder was created
    std::atomic<bool> drawn{false};
    // The presenter's.
    bool showing = false;
    uint32_t flips_since_draw = HoldFlips + 1; ///< up to HoldFlips + 1: none lately
    uint32_t pictures_at_draw = 0;
    uint32_t draws = 0, gaps = 0; ///< of the cutscene on the screen, for the log
};

inline int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// The game's cutscenes: the video decoder and the rasterizer note them, the presenter reads the bars.
inline Cutscene& Cutscenes() {
    static Cutscene cutscene;
    return cutscene;
}

} // namespace Vulkan::MovieBars
