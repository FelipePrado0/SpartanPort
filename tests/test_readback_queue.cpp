#include <cstdint>
#include <cassert>
#include <vector>
#include "video_core/texture_cache/readback_queue.h"

int main() {
    VideoCore::ReadbackQueue<int> queue;
    std::vector<int> published;
    auto complete = [&](auto& entry) {
        if (entry.valid) published.push_back(entry.payload);
    };
    queue.Push(0x1000, 4096, 3, 1);
    queue.Push(0x1000, 4096, 4, 2);
    assert(queue.RequiredTick(0x1fff, 8) == 4);
    assert(queue.RequiredTick(0x2000, 8) == 0);
    queue.Retire([](auto tick) { return tick <= 2; }, complete);
    assert(published.empty());
    queue.Retire([](auto tick) { return tick <= 3; }, complete);
    assert((published == std::vector<int>{1}));
    unsigned canceled = 0;
    queue.Cancel(0x1001, 1, [&](auto&) { ++canceled; });
    queue.Cancel(0x1001, 1, [&](auto&) { ++canceled; });
    assert(canceled == 1);
    queue.Push(0x1000, 4096, 5, 3);
    queue.Retire([](auto) { return true; }, complete);
    assert((published == std::vector<int>{1, 3}));
    assert(queue.Bytes() == 0);
    assert(!queue.CanFit(65ull << 20));
    for (int i = 0; i < 64; ++i) queue.Push(0x1000, 1, 6, i);
    assert(!queue.CanFit(1));
    assert(queue.RequiredTick(0x1ff0, 1) == 6);
    assert(queue.RequiredTick(0x3000, 1) == 0);
    queue.Retire([](auto) { return true; }, [](auto&) {});
    queue.Push(0x1000, 64ull << 20, 7, 4);
    assert(!queue.CanFit(1));
    assert(queue.RequiredTick(0x1000, 0) == 0);
    queue.Retire([](auto) { return true; }, [](auto&) {});
    assert(queue.CanFit(64ull << 20));

    // OnlyFrom: pending copies of the same bytes by another image count, page neighbors do not.
    assert(queue.OnlyFrom(1, 0x1000, 4));
    queue.Push(0x1000, 4, 8, 5, 1);
    queue.Push(0x1100, 4, 8, 6, 2);
    assert(queue.OnlyFrom(1, 0x1000, 4));
    assert(!queue.OnlyFrom(2, 0x1000, 4));
    queue.Push(0x1002, 4, 8, 7, 2);
    assert(!queue.OnlyFrom(1, 0x1000, 4));
    queue.Retire([](auto) { return true; }, [](auto&) {});

    // Byte rule: a CPU write next to a small pending copy, on the same page but outside its
    // bytes, releases that copy's page protection instead of waiting for the GPU.
    std::vector<std::uint64_t> released;
    auto release = [&](auto& entry) { released.push_back(entry.address); };
    queue.Push(0x10000c00, 4, 8, 5);            // 1x1 image
    queue.Push(0x10001000, 4096, 9, 6);         // a page fully covered by a copy
    queue.Push(0x20000000, 1u << 20, 10, 7);    // large copy
    assert(queue.ReleaseOutside(0x10000100, 8, 64 << 10, release) == 1);
    assert((released == std::vector<std::uint64_t>{0x10000c00}));
    assert(queue.RequiredTick(0x10000100, 8) == 0);   // nothing left to wait for there
    assert(queue.RequiredTick(0x10000c00, 4) == 0);   // released copies never block page-wide
    assert(queue.RequiredTick(0x10000c00, 4, true) == 8); // exact-byte consumers still wait
    assert(queue.RequiredTick(0x10000100, 8, true) == 0);
    assert(queue.ReleaseOutside(0x10001010, 8, 64 << 10, release) == 0);  // inside the bytes
    assert(queue.RequiredTick(0x10001010, 8) == 9);
    assert(queue.ReleaseOutside(0x20000008, 8, 64 << 10, release) == 0);  // too large
    assert(queue.RequiredTick(0x20000008, 8) == 10);
    unsigned watched = 0, published_released = 0;
    queue.Retire([](auto) { return true; }, [&](auto& entry) {
        watched += entry.watched;
        published_released += entry.valid && !entry.watched;  // still published, no watcher left
    });
    assert(watched == 2 && published_released == 1);

    // Exact overlap: an image upload or free next to a pending copy, on a shared page but not
    // its bytes, neither waits for nor cancels it.
    queue.Push(0x30000c00, 256, 11, 8);         // 8x8 image at the end of a page
    assert(queue.RequiredTick(0x30000000, 0xc00) == 11);
    assert(queue.RequiredTick(0x30000000, 0xc00, true) == 0);
    assert(queue.RequiredTick(0x30000000, 0xc01, true) == 11);
    canceled = 0;
    queue.Cancel(0x30000000, 0xc00, [&](auto&) { ++canceled; }, true);
    assert(canceled == 0);
    published.clear();
    queue.Retire([](auto) { return true; }, complete);
    assert((published == std::vector<int>{8}));

    // Two copies of one range in flight, released by one CPU write beside them: the first one's
    // publication is no CPU write to the second. A real one still drops both, or only the second.
    for (const int cpu_write : {0, 1, 2}) {
        std::uint64_t memory = 100; // stands for the bytes and their hash
        std::vector<int> kept;
        const auto retire = [&](auto& entry) {
            if (entry.has_release_hash && entry.release_hash != memory) return;
            memory = entry.payload;
            kept.push_back(entry.payload);
            queue.Republish(entry, memory);
        };
        queue.Push(0x40000c00, 512, 12, 201);
        queue.Push(0x40000c00, 512, 13, 202);
        queue.Push(0x40000e00, 512, 13, 203); // another image: its own hash stays
        queue.ReleaseOutside(0x40000100, 8, 64 << 10, [&](auto& entry) {
            entry.release_hash = 100;
            entry.has_release_hash = true;
        });
        if (cpu_write == 1) memory = 7;
        queue.Retire([](auto tick) { return tick <= 12; }, retire);
        if (cpu_write == 2) memory = 7;
        queue.Retire([](auto) { return true; }, [&](auto& entry) {
            if (entry.address == 0x40000c00) retire(entry);
            else assert(entry.release_hash == 100);
        });
        assert((kept == (cpu_write == 0   ? std::vector<int>{201, 202}
                         : cpu_write == 1 ? std::vector<int>{}
                                          : std::vector<int>{201})));
    }

    // On demand again after a touch: 2 s, then twice as long each time, up to 64 s.
    VideoCore::LazyTouch touch;
    VideoCore::LazyTouch::Clock::time_point now{};
    assert(!touch.Eager(now));
    for (const unsigned seconds : {2u, 4u, 8u, 16u, 32u, 64u, 64u}) {
        assert(touch.Touch(now) == seconds);
        assert(touch.Eager(now + std::chrono::seconds(seconds) - std::chrono::milliseconds(1)));
        now += std::chrono::seconds(seconds);
        assert(!touch.Eager(now));
    }
}
