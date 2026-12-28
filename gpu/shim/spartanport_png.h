// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: PNG and JPEG pictures for the overlay (save list icons, the loading screen's art),
// decoded by FFmpeg to RGBA8.

#pragma once

#include <cstddef>
#include <vector>

namespace SpartanPng {

struct Image {
    int width = 0, height = 0;
    std::vector<unsigned char> rgba; // width * height * 4, rows top to bottom
};

/// False (and `out` empty) when the data is not a PNG FFmpeg can decode.
bool DecodeRgba(const unsigned char* data, size_t size, Image& out);
/// Reads the file and decodes it; false when it is missing or bad.
bool LoadRgba(const char* path, Image& out);
/// The middle 16:9 of an RGBA8 frame as a JPEG of at most 1920x1080; false when it cannot be encoded.
bool EncodePhoto(const unsigned char* rgba, int width, int height, std::vector<unsigned char>& out);
/// A small picture enlarged to about 1080 lines with a Lanczos filter; empty when it fails.
Image Enlarge(const Image& small);

} // namespace SpartanPng
