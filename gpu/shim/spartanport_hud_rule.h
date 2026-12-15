// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: hiding the HUD (key F7). The game's projection hook collapses the combat HUD's camera
// while it is hidden (src/hud_hook.h); the HUD shows again while the overlay is open or a QTE prompt
// is up (HiddenNow, set by the pad in src/runtime_pad.c).

#pragma once

namespace SpartanHud {

/// Whether the HUD is hidden now: the player asked for it, and neither the overlay nor a QTE prompt is up.
inline constexpr bool HiddenNow(bool requested, bool menu_or_prompt) {
    return requested && !menu_or_prompt;
}

} // namespace SpartanHud
