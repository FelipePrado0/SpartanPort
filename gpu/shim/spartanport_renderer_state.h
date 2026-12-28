// SPDX-License-Identifier: GPL-2.0-or-later
// Which renderer draws the game now, by the draws themselves and not by the launcher's switch:
// the native renderer, or the emulation of the PS4 GPU.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace SpartanRenderer {

enum class State { Unknown, Native, Emulated };

/// Frames per decision, and the draws they need: videos, loadings and logos draw less and keep the
/// last state.
inline constexpr std::uint64_t Window = 30, MinimumDraws = Window * 50;

/// Native when most draws of the window were.
inline State Next(State now, std::uint64_t draws, std::uint64_t native) {
    if (draws < MinimumDraws) return now;
    return native * 2 >= draws ? State::Native : State::Emulated;
}

inline std::atomic<State> state{State::Unknown};
/// English, in the menu's tables: why the native renderer does not draw; null when not known.
inline std::atomic<const char*> refusal{nullptr};

/// The launcher's "Native renderer" switch.
inline bool Wanted() {
    static const bool wanted = [] {
        const char* value = std::getenv("SPARTAN_NATIVE_RENDERER");
        return value && std::string_view(value) == "1";
    }();
    return wanted;
}

inline const char* Refusal() {
    const char* why = refusal.load(std::memory_order_relaxed);
    return why ? why : "it did not start on this PC";
}

} // namespace SpartanRenderer
