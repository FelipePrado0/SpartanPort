// When the hidden HUD (F7) shows anyway (gpu/shim/spartanport_hud_rule.h): no GPU or game dump needed.
#include <cassert>
#include <cstdio>
#include "spartanport_hud_rule.h"

int main() {
    using SpartanHud::HiddenNow;
    // The request yields to the overlay or a QTE prompt.
    assert(HiddenNow(true, false));
    assert(!HiddenNow(true, true) && !HiddenNow(false, false) && !HiddenNow(false, true));
    std::puts("PASS: hud rule");
}
