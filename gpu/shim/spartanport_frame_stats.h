// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: frame times grouped in windows, for the overlay's lows and the log's "Perf:" line
// every 30 s. One add per presented frame is two counters and a histogram slot: nothing is
// written or sorted per frame.

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>

namespace SpartanFrameStats {

struct Summary {
    uint32_t frames = 0;
    float seconds = 0.0f, avg_fps = 0.0f, low1_fps = 0.0f, low01_fps = 0.0f, worst_ms = 0.0f;
    uint32_t hitches = 0; ///< frames over HitchMs
};

inline constexpr float HitchMs = 50.0f;

/// Frame times in 0.1 ms buckets up to 100 ms; slower frames share the last bucket.
class Window {
public:
    /// Adds one frame (times outside 0..1000 ms are ignored); true once the window holds
    /// `window_ms` of frames.
    bool Add(float ms, float window_ms) {
        if (ms > 0.0f && ms < 1000.0f) {
            ++buckets[std::min(size_t(ms * 10.0f), Buckets - 1)];
            ++frames;
            total_ms += ms;
            worst_ms = std::max(worst_ms, ms);
            hitches += ms > HitchMs;
        }
        return total_ms >= window_ms;
    }

    /// The summary of the frames added since the last Take, and an empty window.
    Summary Take() {
        Summary s;
        s.frames = frames;
        if (frames) {
            s.seconds = float(total_ms / 1000.0);
            s.avg_fps = float(frames * 1000.0 / total_ms);
            s.low1_fps = 1000.0f / SlowestShare(100);
            s.low01_fps = 1000.0f / SlowestShare(1000);
            s.worst_ms = worst_ms;
            s.hitches = hitches;
        }
        *this = Window{};
        return s;
    }

private:
    static constexpr size_t Buckets = 1001;

    /// The fastest frame time among the slowest frames/divisor frames (at least one).
    float SlowestShare(uint32_t divisor) const {
        const uint32_t rank = frames - std::max(frames / divisor, 1u) + 1; // 1-based, ascending
        uint32_t seen = 0;
        for (size_t i = 0; i < Buckets; ++i) {
            seen += buckets[i];
            if (seen >= rank) {
                return i == Buckets - 1 ? worst_ms : (float(i) + 0.5f) / 10.0f;
            }
        }
        return worst_ms;
    }

    std::array<uint32_t, Buckets> buckets{};
    uint32_t frames = 0, hitches = 0;
    double total_ms = 0.0;
    float worst_ms = 0.0f;
};

/// The log line for `s` ("Perf: <what>: ...\n").
inline void Line(const Summary& s, const char* what, char* out, size_t size) {
    std::snprintf(out, size,
                  "Perf: %s: %.0f FPS avg (%.2f ms), 1%% low %.0f FPS, 0.1%% low %.0f FPS, worst %.1f ms, "
                  "%u hitch%s over %.0f ms\n",
                  what, s.avg_fps, s.avg_fps > 0.0f ? 1000.0f / s.avg_fps : 0.0f, s.low1_fps, s.low01_fps,
                  s.worst_ms, s.hitches, s.hitches == 1 ? "" : "es", HitchMs);
}

/// Present thread, once per presented frame: feeds the overlay's 2 s window, the log's 30 s
/// window (a "Perf:" line each time it fills) and the whole run (one line at exit).
void Note(float ms);
/// The last full 2 s window, for the overlay's lows (zero frames before the first one).
Summary Recent();
/// The whole run's "Perf:" line, once (the game's exit paths and atexit).
void PrintRun();

} // namespace SpartanFrameStats
