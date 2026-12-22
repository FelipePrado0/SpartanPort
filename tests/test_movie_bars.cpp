// SPDX-License-Identifier: GPL-2.0-or-later
// Cutscene bars (video_core/renderer_vulkan/movie_bars.h): the game draws its H.264 cutscenes in
// a centered 16:9 picture and never clears the rest of the display buffer, so at the Ultrawide
// mod's sizes the last 3D frame stayed at the sides (or at the top and bottom on 16:10). In the
// frames that draw the cutscene, everything outside that picture is black.
// No game or Vulkan device required.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "spartanport_hdr_targets.h"
#include "video_core/renderer_vulkan/movie_bars.h"

using namespace Vulkan;

static bool Near(float a, float b) {
    return std::fabs(a - b) < 1e-5f;
}

static bool Is(MovieBars::Rect r, float x0, float y0, float x1, float y1) {
    return Near(r.x0, x0) && Near(r.y0, y0) && Near(r.x1, x1) && Near(r.y1, y1);
}

int main() {
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
#endif
    // Wider than 16:9: the picture is 16:9 at full height, centered (5120x1440: 2560 wide).
    assert(Is(MovieBars::Picture(5120, 1440), 0.25f, 0.0f, 0.75f, 1.0f));
    // 3440x1440: 2560 wide, 440 pixels of bar on each side.
    assert(Is(MovieBars::Picture(3440, 1440), 440.0f / 3440, 0.0f, 3000.0f / 3440, 1.0f));
    // Taller than 16:9 (16:10): full width, 1440 of 1600 rows, 80 rows of bar above and below.
    assert(Is(MovieBars::Picture(2560, 1600), 0.0f, 0.05f, 1.0f, 0.95f));
    // 16:9 and the built-in sizes (480p is 854x480, 0.07% off 16:9) have no bars.
    assert(Is(MovieBars::Picture(1920, 1080), 0.0f, 0.0f, 1.0f, 1.0f));
    assert(Is(MovieBars::Picture(854, 480), 0.0f, 0.0f, 1.0f, 1.0f));
    assert(Is(MovieBars::Picture(3840, 2160), 0.0f, 0.0f, 1.0f, 1.0f));
    assert(Is(MovieBars::Picture(0, 0), 0.0f, 0.0f, 1.0f, 1.0f));

    const auto wide = [](MovieBars::Rect r) { return Is(r, 0.25f, 0.0f, 0.75f, 1.0f); };
    const auto whole = [](MovieBars::Rect r) { return Is(r, 0.0f, 0.0f, 1.0f, 1.0f); };
    int64_t now = 10'000;
    {
        MovieBars::Cutscene c;
        const auto flip = [&] { return c.Flip(5120, 1440, now += 16); };
        assert(whole(flip())); // no cutscene yet
        // A new game: the 24 picture buffers fill while the main menu is still on screen.
        for (int i = 0; i < 24; ++i) {
            c.NoteDecoded(now);
            assert(whole(flip()));
        }
        for (int i = 0; i < 300; ++i) {
            assert(whole(flip()));
        }
        // The cutscene is drawn: bars from its first frame, whatever the decoder does.
        for (int i = 0; i < 100; ++i) {
            c.NoteDrawn();
            if (i % 2) {
                c.NoteDecoded(now);
            }
            assert(wide(flip()));
        }
        // The decoder is done two seconds before the end, and a frame may repeat without the draw.
        for (int i = 0; i < 120; ++i) {
            if (i % 2) {
                c.NoteDrawn();
            }
            assert(wide(flip()));
        }
        // Cut to the game: one frame more, then the whole screen.
        assert(wide(flip()));
        assert(whole(flip()));
        // The next cutscene's buffers fill, again without bars.
        for (int i = 0; i < 24; ++i) {
            c.NoteDecoded(now);
            assert(whole(flip()));
        }
        // Drawn again: 16:10 has its bars above and below, 16:9 none.
        c.NoteDrawn();
        assert(Is(c.Flip(2560, 1600, now), 0.0f, 0.05f, 1.0f, 0.95f));
        c.NoteDrawn();
        assert(whole(c.Flip(1920, 1080, now)));
        c.NoteDrawn();
        assert(whole(c.Flip(3840, 2160, now)));
    }
    {
        // A cutscene whose draw is not recognised, here after one that was: the decoder's bars, once
        // the game must be showing pictures.
        MovieBars::Cutscene c;
        c.NoteDrawn();
        c.Flip(5120, 1440, now);
        c.Flip(5120, 1440, now);
        for (uint32_t i = 0; i < MovieBars::Cutscene::DecodedAhead; ++i) {
            c.NoteDecoded(now);
            assert(whole(c.Flip(5120, 1440, now)));
        }
        c.NoteDecoded(now);
        assert(wide(c.Flip(5120, 1440, now)));
        assert(wide(c.Flip(5120, 1440, now + 250)));
        assert(whole(c.Flip(5120, 1440, now + 251)));
        // Paused (its decoder waits), then on: the bars are back with the next picture.
        now += 60'000;
        assert(whole(c.Flip(5120, 1440, now)));
        c.NoteDecoded(now);
        assert(wide(c.Flip(5120, 1440, now)));
        assert(whole(c.Flip(5120, 1440, now += 1'000)));
        // The next one gets its own decoder: its buffers fill over the scene before it, without bars.
        c.NoteStart();
        for (uint32_t i = 0; i < MovieBars::Cutscene::DecodedAhead; ++i) {
            c.NoteDecoded(now);
            assert(whole(c.Flip(5120, 1440, now)));
        }
        c.NoteDecoded(now);
        assert(wide(c.Flip(5120, 1440, now)));
    }
    // The video's YUV conversion, in the game's 1.00 and 1.02 executables.
    static_assert(SpartanHdr::IsVideoConvert(0x00000000c4ac8e54ull));
    static_assert(SpartanHdr::IsVideoConvert(0x018bd0c8b46e8e4aull));
    static_assert(!SpartanHdr::IsVideoConvert(0) && !SpartanHdr::IsVideoConvert(SpartanHdr::FrameCopyProgram));
    // Its image holds the video until another program draws there.
    const uint64_t untagged = SpartanHdr::VideoFrameGeneration();
    SpartanHdr::TagVideoFrame(0x1000);
    const uint64_t tagged = SpartanHdr::VideoFrameGeneration();
    assert(tagged != untagged); // what was resolved for the image before is stale
    SpartanHdr::TagVideoFrame(0x1000);
    assert(SpartanHdr::VideoFrameGeneration() == tagged); // each frame of the video again: nothing new
    SpartanHdr::TagVideoFrame(0x2000);
    SpartanHdr::UntagVideoFrame(0x3000);
    assert(SpartanHdr::IsVideoFrame(0x1000) && SpartanHdr::IsVideoFrame(0x2000));
    const uint64_t both = SpartanHdr::VideoFrameGeneration();
    SpartanHdr::UntagVideoFrame(0x1000);
    assert(SpartanHdr::VideoFrameGeneration() != both);
    assert(!SpartanHdr::IsVideoFrame(0x1000) && SpartanHdr::IsVideoFrame(0x2000));
    SpartanHdr::TagVideoFrame(0x1000);
    assert(SpartanHdr::IsVideoFrame(0x1000) && !SpartanHdr::IsVideoFrame(0));

    std::puts("movie bars OK");
    return EXIT_SUCCESS;
}
