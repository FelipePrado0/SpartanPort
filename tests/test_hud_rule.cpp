// The HUD hiding rule (gpu/shim/spartanport_hud_rule.h): no GPU or game dump needed.
#include <cassert>
#include <cstdio>
#include "spartanport_hud_rule.h"

int main() {
    using SpartanHud::FrameCopyProgram;
    using SpartanHud::HiddenNow;
    constexpr std::uint64_t Scene = 0x1234, Hud = 0x5678;
    // Display buffer addresses (0: the draw's colour target is not a display buffer).
    constexpr std::uint64_t None = 0, A = 0x10ba5d8000, B = 0x10bb1a8000, C = 0x10b9a08000;

    // The request yields to a menu or a prompt.
    assert(HiddenNow(true, false));
    assert(!HiddenNow(true, true) && !HiddenNow(false, false) && !HiddenNow(false, true));

    {
        // Shown: nothing is skipped.
        SpartanHud::Rule rule;
        assert(!rule.Skip(Scene, None, false));
        assert(!rule.Skip(FrameCopyProgram, A, false));
        assert(!rule.Skip(Hud, A, false));
    }
    {
        // Hidden: the scene, the copy and anything not in a display buffer stay; the draws into the
        // display buffer after the copy go.
        SpartanHud::Rule rule;
        assert(!rule.Skip(Scene, None, true));
        assert(!rule.Skip(Hud, A, true));  // before the copy: not HUD yet
        assert(!rule.Skip(FrameCopyProgram, A, true));
        assert(rule.Skip(Hud, A, true));
        assert(rule.Skip(Scene, A, true));
        assert(!rule.Skip(Hud, None, true));  // an offscreen target is not the display buffer
        assert(rule.Skip(Hud, A, true));      // and does not end the HUD
        assert(!rule.Skip(FrameCopyProgram, A, true));  // a second copy is still drawn
    }
    {
        // A copy outside a display buffer (an intermediate target) does not start the HUD.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, None, true));
        assert(!rule.Skip(Hud, A, true));
    }
    {
        // The flip ends the frame: a frame without a copy (a menu drawn straight to the buffer)
        // is drawn whole, hidden or not.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, A, true));
        assert(rule.Skip(Hud, A, true));
        rule.EndFrame();
        assert(!rule.Skip(Hud, A, true));
        assert(!rule.Skip(FrameCopyProgram, A, true));
        assert(rule.Skip(Hud, A, true));
    }
    {
        // No flip reaches the rule (the game flips from the CPU, sceVideoOutSubmitFlip): the next
        // frame renders its scene into the memory of the next display buffer before that buffer's
        // copy. Those draws are the picture, not HUD: skipping them left a stale buffer on screen
        // (white, black with blue patches) until the HUD came back.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, A, true));
        assert(rule.Skip(Hud, A, true));
        assert(!rule.Skip(Scene, None, true));
        assert(!rule.Skip(Scene, B, true));  // the next frame's scene in buffer B
        assert(!rule.Skip(Scene, B, true));
        assert(!rule.Skip(Hud, A, true));    // the frame of A is over
        assert(!rule.Skip(FrameCopyProgram, B, true));
        assert(rule.Skip(Hud, B, true));
        assert(!rule.Skip(Scene, C, true));  // and so on around the buffers
        assert(!rule.Skip(FrameCopyProgram, C, true));
        assert(rule.Skip(Hud, C, true));
    }
    {
        // Turned back on mid frame: the rest of the frame is drawn at once.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, A, true));
        assert(rule.Skip(Hud, A, true));
        assert(!rule.Skip(Hud, A, false));
        assert(rule.Skip(Hud, A, true));
    }
    std::puts("PASS: hud rule");
    return 0;
}
