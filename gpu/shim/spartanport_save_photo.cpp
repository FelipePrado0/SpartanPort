// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_save_photo.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>

#include "spartanport_png.h"

namespace SpartanSavePhoto {

namespace {
std::mutex mutex;
std::condition_variable taken;
std::atomic<bool> requested{false}; // the presenter has to copy a frame
bool pending = false;               // asked for, not captured yet
std::vector<unsigned char> photo;   // the list's photo, until a save uses it
std::string target;                 // a save waiting for the frame

bool Write(const std::string& path, const std::vector<unsigned char>& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    ok = std::fclose(file) == 0 && ok;
    if (!ok) std::remove(path.c_str()); // the save list falls back to the game's own picture
    return ok;
}

void Save(const std::string& path, const std::vector<unsigned char>& bytes) {
    std::printf("Save photo: %s (%zu KB)\n", Write(path, bytes) ? "stored" : "could not be written", bytes.size() / 1024);
}

// mutex held.
void Request() {
    photo.clear();
    target.clear();
    pending = true;
    requested.store(true, std::memory_order_release);
}
} // namespace

void Take() {
    std::scoped_lock lock{mutex};
    Request();
}

void Store(const std::string& path, bool fresh) {
    std::scoped_lock lock{mutex};
    std::remove(path.c_str()); // never the previous save's place
    if (!fresh && !photo.empty()) {
        Save(path, photo);
        photo.clear();
        return;
    }
    if (fresh || !pending) Request();
    target = path;
}

bool ConsumeRequest() {
    return requested.load(std::memory_order_relaxed) && requested.exchange(false, std::memory_order_acquire);
}

void Captured(const unsigned char* rgba, int width, int height) {
    // A black frame (a fade, a loading screen) says less than the game's own picture.
    const size_t pixels = size_t(width) * height, step = pixels / 4096 + 1;
    size_t light = 0, seen = 0;
    for (size_t i = 0; i < pixels; i += step, ++seen) {
        light += rgba[i * 4] + rgba[i * 4 + 1] + rgba[i * 4 + 2];
    }
    std::vector<unsigned char> jpeg;
    if (light > seen * 3 * 4) SpartanPng::EncodePhoto(rgba, width, height, jpeg);

    std::scoped_lock lock{mutex};
    pending = false;
    if (!target.empty()) {
        if (!jpeg.empty()) Save(target, jpeg);
        target.clear();
    } else {
        photo = std::move(jpeg);
    }
    taken.notify_all();
}

std::vector<unsigned char> Current() {
    std::unique_lock lock{mutex};
    taken.wait_for(lock, std::chrono::milliseconds(500), [] { return !pending; });
    return photo;
}

} // namespace SpartanSavePhoto
