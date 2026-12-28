// spartanport: marked mesh ranges. With
// toggle bit 31 the engine's mesh funnel (src/native_mesh_hook.h) writes a NOP before and after
// the commands of each mesh draw, tagged with the draw's key (material, mesh part, render state).
// This first step only measures how much of a range repeats for the same key: whole ranges that
// are identical, and which registers change from one draw of a key to the next.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace SpartanMeshRanges {
/// Where a dword of a range sits: the packet's opcode and, for register writes, the register.
inline std::uint32_t Slot(std::uint32_t opcode, std::uint32_t reg) {
    return opcode << 16 | (reg & 0xffff);
}

struct Analysis {
    std::uint64_t ranges = 0, identical = 0, same_length = 0, dwords = 0, changed_dwords = 0,
                  new_keys = 0, draws = 0, unpaired = 0;
    std::unordered_map<std::uint32_t, std::uint64_t> changed_slots;

    /// One range (the packets between the begin and end markers) of the draw with `key`.
    void Observe(std::uint64_t key, const std::uint32_t* words, std::size_t count) {
        ++ranges;
        dwords += count;
        auto [it, inserted] = last.try_emplace(key);
        auto& previous = it->second;
        if (inserted) {
            ++new_keys;
        } else if (previous.size() == count) {
            ++same_length;
            if (std::memcmp(previous.data(), words, count * 4) == 0) {
                ++identical;
            } else {
                Diff(previous.data(), words, count);
            }
        }
        CountDraws(words, count);
        previous.assign(words, words + count);
    }

    std::size_t Keys() const {
        return last.size();
    }

    void ResetCounters() {
        auto keep = std::move(last);
        *this = Analysis{};
        last = std::move(keep);
    }

private:
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> last;

    template <typename F>
    static void Walk(const std::uint32_t* words, std::size_t count, F&& packet) {
        std::size_t i = 0;
        while (i < count) {
            const std::uint32_t header = words[i];
            if ((header >> 30) != 3) { // type 2 padding (and anything else: one dword)
                packet(0xffffu, 0u, i, std::size_t{1});
                ++i;
                continue;
            }
            const std::size_t size = std::min<std::size_t>(((header >> 16) & 0x3fff) + 2, count - i);
            const std::uint32_t opcode = (header >> 8) & 0xff;
            packet(opcode, size > 1 ? words[i + 1] & 0xffff : 0u, i, size);
            i += size;
        }
    }

    static bool SetsRegisters(std::uint32_t opcode) {
        return opcode == 0x68 || opcode == 0x69 || opcode == 0x76 || opcode == 0x79; // config, context, SH, uconfig
    }

    void Diff(const std::uint32_t* before, const std::uint32_t* words, std::size_t count) {
        Walk(words, count, [&](std::uint32_t opcode, std::uint32_t reg, std::size_t at, std::size_t size) {
            for (std::size_t k = 0; k < size; ++k) {
                if (before[at + k] == words[at + k]) {
                    continue;
                }
                ++changed_dwords;
                const bool reg_word = SetsRegisters(opcode) && k >= 2;
                ++changed_slots[Slot(opcode, reg_word ? reg + std::uint32_t(k - 2) : 0xffffu)];
            }
        });
    }

    void CountDraws(const std::uint32_t* words, std::size_t count) {
        Walk(words, count, [&](std::uint32_t opcode, std::uint32_t, std::size_t, std::size_t) {
            draws += opcode == 0x27 || opcode == 0x2d || opcode == 0x35; // DrawIndex2, Auto, Offset2
        });
    }
};

/// Frames of the window the frame stats thread asks a report for; the GPU command thread prints
/// it at the next range (it owns the tracker).
inline std::atomic<std::uint64_t> pending_report{0};

/// Stage A side: pairs the markers of the buffer being decoded (GPU command thread only).
struct Tracker {
    Analysis analysis;
    const std::uint32_t* open = nullptr; ///< first dword after the open begin marker
    const std::uint32_t* open_base = nullptr;
    std::uint64_t open_key = 0;

    void Begin(const std::uint32_t* after_marker, const std::uint32_t* base, std::uint64_t key) {
        if (open) {
            ++analysis.unpaired;
        }
        open = after_marker;
        open_base = base;
        open_key = key;
    }

    void End(const std::uint32_t* marker, const std::uint32_t* base, std::uint64_t key) {
        // A range split by a command buffer block change, or a lost marker, is not measured.
        if (!open || open_base != base || open_key != key || marker < open) {
            ++analysis.unpaired;
        } else {
            analysis.Observe(key, open, std::size_t(marker - open));
        }
        open = nullptr;
        if (const auto frames = pending_report.exchange(0, std::memory_order_relaxed)) {
            Report(stdout, frames);
        }
    }

    void Report(std::FILE* out, std::uint64_t frames);
};

inline Tracker& Instance() {
    static Tracker tracker;
    return tracker;
}

/// Two lines for the frame stats window; resets the counters, keeps the per-key ranges.
inline void Tracker::Report(std::FILE* out, std::uint64_t frames) {
    auto& a = analysis;
    if (!a.ranges || !frames) {
        return;
    }
    std::vector<std::pair<std::uint64_t, std::uint32_t>> top;
    for (const auto& [slot, n] : a.changed_slots) {
        top.emplace_back(n, slot);
    }
    std::sort(top.rbegin(), top.rend());
    std::fprintf(out,
                 "Mesh ranges per frame: %.1f (draws %.1f, %.1f dwords each); keys %zu, new %.1f; "
                 "identical %.1f%%, same length %.1f%%, changed dwords per repeat %.2f; unpaired %llu\n",
                 double(a.ranges) / frames, double(a.draws) / frames, double(a.dwords) / a.ranges,
                 a.Keys(), double(a.new_keys) / frames, 100.0 * a.identical / a.ranges,
                 100.0 * a.same_length / a.ranges,
                 a.same_length ? double(a.changed_dwords) / a.same_length : 0.0,
                 static_cast<unsigned long long>(a.unpaired));
    std::fprintf(out, "Mesh range changes (opcode:register per repeat):");
    for (std::size_t i = 0; i < top.size() && i < 12; ++i) {
        std::fprintf(out, " %02x:%04x %.2f", top[i].second >> 16, top[i].second & 0xffff,
                     a.same_length ? double(top[i].first) / a.same_length : 0.0);
    }
    std::fprintf(out, "\n");
    a.ResetCounters();
}
} // namespace SpartanMeshRanges
