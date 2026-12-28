#pragma once

#include <algorithm>
#include <cstdint>
#include <cassert>
#include <chrono>
#include <deque>
#include <utility>

namespace VideoCore {

/// spartanport: an address the CPU touched while its image was kept on the GPU (readback on demand):
/// it is read back eagerly for 2 s after the first touch, twice as long after each later one, up to
/// 64 s. An image the CPU reads all the time soon costs one touch a minute.
struct LazyTouch {
    using Clock = std::chrono::steady_clock;
    Clock::time_point retry_at{};
    std::uint32_t touches = 0;
    /// Returns the seconds it is read back eagerly for.
    std::uint32_t Touch(Clock::time_point now) {
        touches = std::min(touches + 1, 6u);
        retry_at = now + std::chrono::seconds(1u << touches);
        return 1u << touches;
    }
    bool Eager(Clock::time_point now) const {
        return now < retry_at;
    }
};

// Copies retire in submission order, including overlapping guest ranges.
template <typename Payload>
class ReadbackQueue {
public:
    struct Entry {
        std::uint64_t address, size, tick;
        Payload payload;
        bool valid = true;
        bool watched = true; ///< still protects its pages (see ReleaseOutside)
        std::uint64_t release_hash = 0;
        bool has_release_hash = false;
        std::uint64_t owner = 0; ///< the image copied (its uid)
    };
    bool CanFit(std::uint64_t size) const {
        return entries.size() < 64 && size <= MaxBytes && bytes <= MaxBytes - size;
    }
    void Push(std::uint64_t address, std::uint64_t size, std::uint64_t tick, Payload payload,
              std::uint64_t owner = 0) {
        assert(CanFit(size));
        entries.push_back({address, size, tick, std::move(payload)});
        entries.back().owner = owner;
        bytes += size;
    }
    /// `exact`: only copies sharing bytes with the range, not just a page (spartanport: for consumers
    /// that read or drop exactly those bytes, e.g. an image upload).
    std::uint64_t RequiredTick(std::uint64_t address, std::uint64_t size, bool exact = false) const {
        std::uint64_t tick = 0;
        for (const auto& entry : entries) {
            if (entry.valid && (exact || entry.watched) && Overlaps(entry, address, size, exact)) {
                tick = entry.tick;
            }
        }
        return tick;
    }
    /// Every pending copy sharing bytes with the range is `owner`'s.
    bool OnlyFrom(std::uint64_t owner, std::uint64_t address, std::uint64_t size) const {
        for (const auto& entry : entries) {
            if (entry.valid && entry.owner != owner && Overlaps(entry, address, size, true)) {
                return false;
            }
        }
        return true;
    }
    template <typename Callback>
    void Cancel(std::uint64_t address, std::uint64_t size, Callback&& cancel, bool exact = false) {
        for (auto& entry : entries) {
            if (entry.valid && Overlaps(entry, address, size, exact)) {
                cancel(entry);
                entry.valid = false;
            }
        }
    }
    /// spartanport: a CPU access to [address, address + size) that shares pages with small copies but
    /// not their bytes stops waiting for them: each such copy is unwatched (`release` drops its
    /// page protection) and still published when the GPU is done. Returns the copies released.
    template <typename Release>
    unsigned ReleaseOutside(std::uint64_t address, std::uint64_t size, std::uint64_t max_size,
                            Release&& release) {
        unsigned released = 0;
        for (auto& entry : entries) {
            if (entry.valid && entry.watched && entry.size <= max_size &&
                OverlapsPage(entry, address, size) &&
                !(address < entry.address + entry.size && entry.address < address + size)) {
                release(entry);
                entry.watched = false;
                ++released;
            }
        }
        return released;
    }
    /// spartanport: `published` was just written over the bytes its release hash covers. Later copies of
    /// the same range released with it expect those new bytes (`hash`) now, not a CPU write.
    void Republish(const Entry& published, std::uint64_t hash) {
        if (!published.has_release_hash) return;
        const auto before = published.release_hash;
        for (auto& entry : entries) {
            if (&entry != &published && entry.has_release_hash && entry.release_hash == before &&
                entry.address == published.address && entry.size == published.size) {
                entry.release_hash = hash;
            }
        }
    }
    template <typename Ready, typename Complete>
    void Retire(Ready&& ready, Complete&& complete) {
        while (!entries.empty() && ready(entries.front().tick)) {
            complete(entries.front());
            bytes -= entries.front().size;
            entries.pop_front();
        }
    }
    std::uint64_t Bytes() const { return bytes; }

private:
    static bool OverlapsPage(const Entry& entry, std::uint64_t address, std::uint64_t size) {
        if (!size) return false;
        const auto begin = entry.address & ~std::uint64_t{4095};
        const auto end = (entry.address + entry.size + 4095) & ~std::uint64_t{4095};
        return address < end && begin < address + size;
    }
    static bool Overlaps(const Entry& entry, std::uint64_t address, std::uint64_t size, bool exact) {
        if (!exact) return OverlapsPage(entry, address, size);
        return size && address < entry.address + entry.size && entry.address < address + size;
    }
    static constexpr std::uint64_t MaxBytes = 64ull << 20;
    std::deque<Entry> entries;
    std::uint64_t bytes = 0;
};
} // namespace VideoCore
