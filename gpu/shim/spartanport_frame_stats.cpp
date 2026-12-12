// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_frame_stats.h"

#include <cfloat>
#include <cstdlib>
#include <mutex>

namespace SpartanFrameStats {

namespace {

std::mutex mutex;
Window overlay_window, log_window, run_window;
Summary recent;
bool exit_line = false;

void Print(Window& window, const char* what) {
    const Summary s = window.Take();
    if (!s.frames) {
        return;
    }
    char line[256];
    Line(s, what, line, sizeof(line));
    std::fputs(line, stdout);
    std::fflush(stdout);
}

} // namespace

void Note(float ms) {
    std::scoped_lock lock{mutex};
    if (!exit_line) {
        exit_line = true;
        std::atexit(PrintRun);
    }
    if (overlay_window.Add(ms, 2000.0f)) {
        recent = overlay_window.Take();
    }
    run_window.Add(ms, FLT_MAX);
    if (log_window.Add(ms, 30000.0f)) {
        Print(log_window, "last 30 s");
    }
}

void PrintRun() {
    std::scoped_lock lock{mutex};
    Print(run_window, "whole run");
}

Summary Recent() {
    std::scoped_lock lock{mutex};
    return recent;
}

} // namespace SpartanFrameStats
