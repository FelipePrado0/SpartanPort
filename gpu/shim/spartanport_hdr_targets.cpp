// SPDX-FileCopyrightText: Copyright 2026 SpartanPort contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_hdr_targets.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_set>

namespace SpartanHdr {
namespace {
std::atomic<bool> targets_active{false};
std::atomic<int> targets_off_reason{int(TargetsOff::Disabled)};
// Tagged guest addresses: a handful (the scene image, the display buffers, the motion blur's images), set
// once, read on every pipeline selection.
constexpr std::size_t MaxTags = 16;
std::array<std::atomic<uint64_t>, MaxTags> tags{};
std::array<std::atomic<int>, MaxTags> tag_kinds{};
std::atomic<uint32_t> tag_count{0};
std::mutex tag_mutex;
std::mutex log_mutex;
std::unordered_set<uint64_t> logged;
thread_local uint64_t current_shader = 0;
} // namespace

void SetTargetsActive(bool active) {
    if (targets_active.exchange(active, std::memory_order_relaxed) != active) {
        std::printf("HDR: float scene targets %s\n", active ? "on" : "off");
    }
}

bool TargetsActive() {
    return targets_active.load(std::memory_order_relaxed);
}

void SetTargetsOffReason(TargetsOff reason) {
    targets_off_reason.store(int(reason), std::memory_order_relaxed);
}

TargetsOff TargetsOffReason() {
    return TargetsOff(targets_off_reason.load(std::memory_order_relaxed));
}

TargetKind TagsTarget(uint64_t pgm_hash) {
    switch (pgm_hash) {
    case 0x475a4146e3a74097ull: // the resolve
    case 0x4add57aa5eec8eb1ull: // the resolve (second variant)
    case 0x6d2dc8a47f6d9c23ull: // the frame copy (scene -> display buffer, before the HUD)
        return TargetKind::Scene;
    case 0xabd418f2b4587d5dull: // the motion blur's downsample
    case 0x107d87f9d56574cfull: // the motion blur
        return TargetKind::MotionBlur;
    default:
        return TargetKind::None;
    }
}

bool FloatDraw(TargetKind kind, uint64_t pgm_hash) {
    return kind == TargetKind::Scene || (kind == TargetKind::MotionBlur && TagsTarget(pgm_hash) == kind);
}

void TagTarget(uint64_t address, uint32_t width, uint32_t height, TargetKind kind) {
    const TargetKind current = TargetKindOf(address);
    if (current == kind || current == TargetKind::Scene) {
        return;
    }
    std::scoped_lock lock{tag_mutex};
    const uint32_t count = tag_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < count; ++i) {
        if (tags[i].load(std::memory_order_relaxed) == address) {
            // The motion blur's write-back draws into the scene image too and can tag it before the
            // resolve does: a scene tag always wins, or the resolve and every effect would stay 8-bit.
            if (kind == TargetKind::Scene) {
                tag_kinds[i].store(int(kind), std::memory_order_release);
                std::printf("HDR: float target %#llx is a scene target\n", static_cast<unsigned long long>(address));
            }
            return;
        }
    }
    if (count == MaxTags) {
        LogOnce(0x7A6Full, "HDR: more float scene targets than expected; the rest stay 8-bit", 0);
        return;
    }
    tags[count].store(address, std::memory_order_relaxed);
    tag_kinds[count].store(int(kind), std::memory_order_relaxed);
    tag_count.store(count + 1, std::memory_order_release);
    std::printf("HDR: float %s target %#llx (%ux%u)\n", kind == TargetKind::MotionBlur ? "motion blur" : "scene",
                static_cast<unsigned long long>(address), width, height);
}

TargetKind TargetKindOf(uint64_t address) {
    const uint32_t count = tag_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < count; ++i) {
        if (tags[i].load(std::memory_order_relaxed) == address) {
            return TargetKind(tag_kinds[i].load(std::memory_order_relaxed));
        }
    }
    return TargetKind::None;
}

bool TaggedTarget(uint64_t address) {
    return TargetKindOf(address) != TargetKind::None;
}

uint32_t TaggedTargets() {
    return tag_count.load(std::memory_order_acquire);
}

void SetCurrentShader(uint64_t pgm_hash) {
    current_shader = pgm_hash;
}

uint64_t CurrentShader() {
    return current_shader;
}

void LogOnce(uint64_t key, const char* what, uint64_t pgm_hash) {
    std::scoped_lock lock{log_mutex};
    if (logged.insert(key ^ pgm_hash * 0x9E3779B97F4A7C15ull).second) {
        if (pgm_hash) {
            std::printf("%s (ps %016llx)\n", what, static_cast<unsigned long long>(pgm_hash));
        } else {
            std::printf("%s\n", what);
        }
    }
}

namespace {
std::array<std::atomic<uint64_t>, 16> video_frames{};
std::atomic<uint32_t> video_next{0};
std::atomic<uint64_t> video_generation{0};
std::mutex video_mutex;
} // namespace

void TagVideoFrame(uint64_t address) {
    if (address == 0 || IsVideoFrame(address)) {
        return;
    }
    std::scoped_lock lock{video_mutex};
    if (IsVideoFrame(address)) {
        return;
    }
    const uint32_t slot = video_next.fetch_add(1, std::memory_order_relaxed) % video_frames.size();
    video_frames[slot].store(address, std::memory_order_relaxed);
    video_generation.fetch_add(1, std::memory_order_release);
    char line[64];
    std::snprintf(line, sizeof(line), "HDR: video frame image %#llx", static_cast<unsigned long long>(address));
    LogOnce(address, line, 0);
}

void UntagVideoFrame(uint64_t address) {
    if (!IsVideoFrame(address)) {
        return;
    }
    for (auto& slot : video_frames) {
        uint64_t tagged = address;
        slot.compare_exchange_strong(tagged, 0, std::memory_order_relaxed);
    }
    video_generation.fetch_add(1, std::memory_order_release);
}

uint64_t VideoFrameGeneration() {
    return video_generation.load(std::memory_order_acquire);
}

bool IsVideoFrame(uint64_t address) {
    if (address == 0) {
        return false;
    }
    for (const auto& slot : video_frames) {
        if (slot.load(std::memory_order_relaxed) == address) {
            return true;
        }
    }
    return false;
}

} // namespace SpartanHdr
