// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: hiding the HUD (key F7). The game draws its HUD (health, rage, prompts, subtitles)
// into the display buffer after FrameCopyProgram, the draw that copies the finished scene there
// (spartanport_hdr_targets.h, tools/spartanport_frame_map.py). With the HUD hidden, every draw into
// that display buffer after the copy is skipped, until the frame ends. What the game draws into the
// display buffer in the same stretch (a subtitle, a pause menu) goes with it, so the hiding yields
// while the overlay is open or a QTE prompt is up (HiddenNow).
//
// The frame ends at a flip packet (EndFrame) or at the first draw into another display buffer. God
// of War III flips from the CPU (sceVideoOutSubmitFlip), so no flip packet reaches the rule, and the
// next frame renders its scene into the memory of the next display buffer before that buffer's
// copy: those draws are the picture, not HUD.

#pragma once

#include <cstdint>

namespace SpartanHud {

/// The pixel shader (as FrameCapture prints its hash) that copies the scene to the display buffer.
inline constexpr std::uint64_t FrameCopyProgram = 0x6d2dc8a47f6d9c23ull;

/// Whether the HUD is hidden now: the player asked for it, and neither the overlay nor a QTE prompt is up.
inline constexpr bool HiddenNow(bool requested, bool menu_or_prompt) {
    return requested && !menu_or_prompt;
}

class Rule {
public:
    /// Whether the next draw is skipped: its pixel shader hash, the display buffer colour target 0
    /// is (0 when it is not a display buffer), and whether the HUD is hidden (HiddenNow).
    bool Skip(std::uint64_t ps_hash, std::uint64_t display_buffer, bool hidden) {
        if (!display_buffer) {
            return false;
        }
        if (ps_hash == FrameCopyProgram) {
            copied_ = display_buffer; // always drawn: it is the picture the HUD goes over
            return false;
        }
        if (display_buffer != copied_) {
            copied_ = 0; // another buffer: the frame of the copied one is over
            return false;
        }
        return hidden;
    }

    /// The frame was flipped: the next one has no copy yet, so nothing in it is HUD.
    void EndFrame() {
        copied_ = 0;
    }

private:
    std::uint64_t copied_ = 0; ///< the display buffer of this frame's copy, 0 before it
};

} // namespace SpartanHud
