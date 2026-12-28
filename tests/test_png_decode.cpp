// SPDX-License-Identifier: GPL-2.0-or-later
// Save list pictures: icon0.png decoded to RGBA, bad or missing files rejected.
#include <cassert>
#include <cstdio>
#include <vector>

#include "../gpu/shim/spartanport_png.h"

// 2x2 RGB: red, green / blue, white.
static const unsigned char kPng[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
    0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xfd,
    0xd4, 0x9a, 0x73, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8,
    0xcf, 0xc0, 0xc0, 0x00, 0xc2, 0x0c, 0xff, 0x81, 0x00, 0x00, 0x1f, 0xee, 0x05, 0xfb, 0x0b,
    0xd9, 0x68, 0x8b, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

int main() {
    SpartanPng::Image image;
    assert(SpartanPng::DecodeRgba(kPng, sizeof(kPng), image));
    assert(image.width == 2 && image.height == 2 && image.rgba.size() == 16);
    const unsigned char expected[16] = {255, 0, 0, 255, 0, 255, 0, 255,
                                        0, 0, 255, 255, 255, 255, 255, 255};
    for (int i = 0; i < 16; ++i) {
        assert(image.rgba[i] == expected[i]);
    }

    // Truncated data and data that is not a PNG fail and leave the image empty.
    SpartanPng::Image bad;
    assert(!SpartanPng::DecodeRgba(kPng, 40, bad) && bad.rgba.empty());
    const unsigned char junk[64] = {1, 2, 3};
    assert(!SpartanPng::DecodeRgba(junk, sizeof(junk), bad) && bad.rgba.empty());
    assert(!SpartanPng::DecodeRgba(nullptr, 0, bad));

    assert(!SpartanPng::LoadRgba("does/not/exist/icon0.png", bad) && bad.rgba.empty());
    // The save's photo: the middle 16:9 of the frame, at most 1920x1080, that reads back alike.
    std::vector<unsigned char> frame(size_t(3440) * 1440 * 4, 255), jpeg;
    for (int y = 0; y < 1440; ++y) {
        for (int x = 440; x < 3000; ++x) { // the kept part is red, the sides cut away are white
            unsigned char* p = &frame[(size_t(y) * 3440 + x) * 4];
            p[0] = 200, p[1] = 30, p[2] = 40;
        }
    }
    assert(SpartanPng::EncodePhoto(frame.data(), 3440, 1440, jpeg) && jpeg.size() > 1000);
    assert(SpartanPng::DecodeRgba(jpeg.data(), jpeg.size(), image) && image.width == 1920 && image.height == 1080);
    for (const size_t at : {size_t(0), size_t(1919), size_t(1080) * 1920 - 1}) {
        const unsigned char* p = &image.rgba[at * 4];
        assert(p[0] > 190 && p[0] < 210 && p[1] < 45 && p[2] < 55 && p[3] == 255);
    }
    assert(SpartanPng::EncodePhoto(frame.data(), 1280, 800, jpeg) &&
           SpartanPng::DecodeRgba(jpeg.data(), jpeg.size(), image) && image.width == 1280 && image.height == 720);
    assert(!SpartanPng::EncodePhoto(nullptr, 1920, 1080, jpeg) && jpeg.empty());

    // A save's 228x128 picture, enlarged for the large panel; an empty one stays empty.
    SpartanPng::Image small{228, 128, std::vector<unsigned char>(228 * 128 * 4, 90)};
    const SpartanPng::Image large = SpartanPng::Enlarge(small);
    assert(large.width == 228 * 8 && large.height == 1024 && large.rgba[4000] == 90);
    assert(SpartanPng::Enlarge(bad).rgba.empty());
    std::puts("png-decode-test: ok");
    return 0;
}
