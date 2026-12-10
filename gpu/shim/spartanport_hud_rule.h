// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: hiding the HUD (key F7). The game draws its HUD (health, rage, prompts, subtitles)
// into the display buffer after FrameCopyProgram, the draw that copies the finished scene there
// (spartanport_hdr_targets.h, tools/spartanport_frame_map.py). With the HUD hidden, every draw into
// a display buffer after that copy is skipped, until the frame is flipped. What the game draws
// into the display buffer in the same stretch (a subtitle, a pause menu) goes with it, so the
// hiding yields while a game menu or a prompt (QTE) is up (HiddenNow).

#pragma once

#include <cstdint>

namespace SpartanHud {

/// The pixel shader (as FrameCapture prints its hash) that copies the scene to the display buffer.
inline constexpr std::uint64_t FrameCopyProgram = 0x6d2dc8a47f6d9c23ull;

/// Whether the HUD is hidden now: the player asked for it, and no game menu or prompt is up.
inline constexpr bool HiddenNow(bool requested, bool menu_or_prompt) {
    return requested && !menu_or_prompt;
}

class Rule {
public:
    /// Whether the next draw is skipped: its pixel shader hash, whether colour target 0 is a display
    /// buffer, and whether the HUD is hidden (HiddenNow).
    bool Skip(std::uint64_t ps_hash, bool display_target, bool hidden) {
        if (!display_target) {
            return false;
        }
        if (ps_hash == FrameCopyProgram) {
            after_copy_ = true; // always drawn: it is the picture the HUD goes over
            return false;
        }
        return hidden && after_copy_;
    }

    /// The frame was flipped: the next one has no copy yet, so nothing in it is HUD.
    void EndFrame() {
        after_copy_ = false;
    }

private:
    bool after_copy_ = false;
};

} // namespace SpartanHud
