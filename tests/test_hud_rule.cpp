// The HUD hiding rule (gpu/shim/spartanport_hud_rule.h): no GPU or game dump needed.
#include <cassert>
#include <cstdio>
#include "spartanport_hud_rule.h"

int main() {
    using SpartanHud::FrameCopyProgram;
    using SpartanHud::HiddenNow;
    constexpr std::uint64_t Scene = 0x1234, Hud = 0x5678;

    // The request yields to a menu or a prompt.
    assert(HiddenNow(true, false));
    assert(!HiddenNow(true, true) && !HiddenNow(false, false) && !HiddenNow(false, true));

    {
        // Shown: nothing is skipped.
        SpartanHud::Rule rule;
        assert(!rule.Skip(Scene, false, false));
        assert(!rule.Skip(FrameCopyProgram, true, false));
        assert(!rule.Skip(Hud, true, false));
    }
    {
        // Hidden: the scene, the copy and anything not in a display buffer stay; the draws into the
        // display buffer after the copy go.
        SpartanHud::Rule rule;
        assert(!rule.Skip(Scene, false, true));
        assert(!rule.Skip(Hud, true, true));  // before the copy: not HUD yet
        assert(!rule.Skip(FrameCopyProgram, true, true));
        assert(rule.Skip(Hud, true, true));
        assert(rule.Skip(Scene, true, true));
        assert(!rule.Skip(Hud, false, true));  // an offscreen target is not the display buffer
        assert(rule.Skip(Hud, true, true));    // and does not end the HUD
        assert(!rule.Skip(FrameCopyProgram, true, true));  // a second copy is still drawn
    }
    {
        // A copy outside a display buffer (an intermediate target) does not start the HUD.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, false, true));
        assert(!rule.Skip(Hud, true, true));
    }
    {
        // The flip ends the frame: a frame without a copy (a menu drawn straight to the buffer)
        // is drawn whole, hidden or not.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, true, true));
        assert(rule.Skip(Hud, true, true));
        rule.EndFrame();
        assert(!rule.Skip(Hud, true, true));
        assert(!rule.Skip(FrameCopyProgram, true, true));
        assert(rule.Skip(Hud, true, true));
    }
    {
        // Turned back on mid frame: the rest of the frame is drawn at once.
        SpartanHud::Rule rule;
        assert(!rule.Skip(FrameCopyProgram, true, true));
        assert(rule.Skip(Hud, true, true));
        assert(!rule.Skip(Hud, true, false));
        assert(rule.Skip(Hud, true, true));
    }
    std::puts("PASS: hud rule");
    return 0;
}
