// spartanport: mirror of the engine's frame arenas (src/arena_hook.h).
// The pass submit hands over the arenas the pass
// wrote; their used parts are copied in one go into a GPU-visible ring, before the game can reset
// them. The pass's submissions are tagged with that copy (NoteSubmit), and stage A binds native
// constants, bones and palettes inside the arenas straight from it (Lookup).
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

namespace SpartanArena {

/// The engine's arena table: the two halves' descriptors, then the 1 MB one (src/probe.c).
inline std::atomic<const uint64_t*> table{nullptr};

/// The GPU-visible ring the copies go to (the rasterizer's arena mirror buffer); null: no mirror.
/// Published last with a release store (the render thread), after capacity and flush.
inline std::atomic<uint8_t*> ring{nullptr};
inline uint64_t ring_capacity = 0;
inline void (*flush)(void* owner, uint64_t offset, uint64_t size) = nullptr;
inline void* flush_owner = nullptr;

/// One arena of one copy: [base, base + front) at ring offset lo, [base + back, end) at hi.
struct Arena {
    uint64_t base = 0, front = 0, back = 0, end = 0, lo = 0, hi = 0;
};
struct Copy {
    Arena arenas[3];
};
/// shortcut: a copy's ring bytes are reused ~ring_capacity / 4 MB passes later and its record 64
/// passes later, both far beyond the GPU's lag (frames queued 1); a fence per copy if this changes.
inline Copy copies[64];
inline uint32_t next_copy = 0;            // the game's thread only
inline uint64_t ring_position = 0;        // the game's thread only
inline uint32_t current = UINT32_MAX;     // the game's thread only: the copy of the pass being sent
inline std::atomic<uint32_t> by_submit[1024]; // submission sequence % 1024 -> copy, UINT32_MAX none

/// A descriptor {u32 front, u32 back, u64 base, u64 end}: [base, base + front) and
/// [base + back, end) are in use.
inline bool Read(uint64_t descriptor, Arena& out) {
    if (!descriptor) {
        return false;
    }
    uint32_t front, back;
    std::memcpy(&front, reinterpret_cast<const void*>(descriptor), 4);
    std::memcpy(&back, reinterpret_cast<const void*>(descriptor + 4), 4);
    const uint64_t base = *reinterpret_cast<const uint64_t*>(descriptor + 8);
    const uint64_t end = *reinterpret_cast<const uint64_t*>(descriptor + 16);
    if (end <= base || front > back || back > end - base) {
        return false;
    }
    out = {base, front, back, end, 0, 0};
    return true;
}

/// Ring offset for `size` bytes that keeps `address`'s position mod 256 (so the copies keep the
/// game's alignment for the GPU's offset rules), wrapping at the end of the ring.
inline uint64_t Place(uint64_t address, uint64_t size) {
    uint64_t at = (ring_position & ~uint64_t{255}) + (address & 255);
    if (at < ring_position) {
        at += 256;
    }
    if (at + size > ring_capacity) {
        at = address & 255;
    }
    ring_position = at + size;
    return at;
}

/// Captures in progress (the game's thread); Release waits for none before the ring is freed.
inline std::atomic<int> copying{0};

/// Shutdown (the render thread): no new capture reaches the ring, and the one in progress, if any,
/// finishes before the caller frees it.
inline void Release() {
    ring.store(nullptr); // seq_cst with the load below: a capture either sees null or is counted
    while (copying.load() != 0) {
        std::this_thread::yield();
    }
    flush = nullptr;
    flush_owner = nullptr;
    ring_capacity = 0;
}

/// Pass submit (the game's thread): copies the used parts of the three arenas into the ring and
/// makes it the copy of the submissions that follow. Reports the cost every 5 s.
inline void Capture() {
    // Counted while it may touch the ring: Release waits for it before the ring goes away.
    struct Busy {
        Busy() { copying.fetch_add(1); } // seq_cst: ordered against Release's store and load
        ~Busy() { copying.fetch_sub(1); }
    } busy;
    const uint64_t* t = table.load(std::memory_order_acquire);
    uint8_t* const r = ring.load();
    if (!t || !r) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    Copy& c = copies[next_copy];
    uint64_t bytes = 0;
    for (int i = 0; i < 3; ++i) {
        if (!Read(t[i], c.arenas[i])) {
            c.arenas[i] = {};
            continue;
        }
        bytes += c.arenas[i].front + (c.arenas[i].end - c.arenas[i].base - c.arenas[i].back);
    }
    // A pass larger than a quarter of the ring would overwrite the copies the GPU may still read:
    // no copy, its draws take today's path.
    if (bytes > ring_capacity / 4) {
        current = UINT32_MAX;
        return;
    }
    for (int i = 0; i < 3; ++i) {
        Arena& a = c.arenas[i];
        if (!a.end) {
            continue;
        }
        const uint64_t tail = a.end - a.base - a.back;
        a.lo = Place(a.base, a.front);
        std::memcpy(r + a.lo, reinterpret_cast<const void*>(a.base), a.front);
        a.hi = Place(a.base + a.back, tail);
        std::memcpy(r + a.hi, reinterpret_cast<const void*>(a.base + a.back), tail);
        if (flush) {
            flush(flush_owner, a.lo, a.front);
            flush(flush_owner, a.hi, tail);
        }
    }
    current = next_copy;
    next_copy = (next_copy + 1) % 64;
    static uint64_t passes = 0, total = 0, ns = 0, worst = 0;
    static auto window = start;
    const uint64_t took = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    ++passes;
    total += bytes;
    ns += took;
    worst = std::max(worst, took);
    const double seconds = std::chrono::duration<double>(Clock::now() - window).count();
    if (seconds >= 5.0) {
        std::printf("Arena mirror: %.0f passes/s, %.0f KB per pass, %.1f us per pass (worst %.1f us)\n",
                    passes / seconds, total / 1024.0 / passes, ns / 1e3 / passes, worst / 1e3);
        passes = total = ns = worst = 0;
        window = Clock::now();
    }
}

/// Pass submit's end (the game's thread): submissions after the pass are not its own, so they
/// take today's path (their arena bytes may already be the next pass's).
inline void EndPass() {
    current = UINT32_MAX;
}

/// SubmitGfx (the game's thread, right after numbering): this submission reads the pass's copy.
inline void NoteSubmit(uint64_t seq) {
    by_submit[seq % 1024].store(ring.load(std::memory_order_relaxed) ? current : UINT32_MAX,
                                std::memory_order_release);
}

/// Stage A, at a submission's start: its copy, or null.
inline const Copy* For(uint64_t seq) {
    if (!ring.load(std::memory_order_relaxed)) {
        return nullptr;
    }
    const uint32_t c = by_submit[seq % 1024].load(std::memory_order_acquire);
    return c < 64 ? &copies[c] : nullptr;
}

/// The ring offset of [address, address + size) when it lies whole in one used part of an arena.
inline bool Lookup(const Copy& c, uint64_t address, uint64_t size, uint64_t& offset) {
    for (const Arena& a : c.arenas) {
        if (!a.end || address < a.base || address + size > a.end) {
            continue;
        }
        const uint64_t at = address - a.base;
        if (at + size <= a.front) {
            offset = a.lo + at;
            return true;
        }
        if (at >= a.back) {
            offset = a.hi + (at - a.back);
            return true;
        }
        return false;
    }
    return false;
}

} // namespace SpartanArena
