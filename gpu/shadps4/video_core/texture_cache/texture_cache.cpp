// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <filesystem>
#include <map>
#include <memory>
#include <string_view>
#include <xxhash.h>
#include "video_core/amdgpu/liverpool.h"

#include "spartanport_toggles.h"
#include "spartanport_settings.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "video_core/texture_cache/aliasing.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/texture_cache.h"
#include <vulkan/vulkan_format_traits.hpp>
#include "video_core/texture_cache/tile_manager.h"

namespace VideoCore {

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache.GetStreamBuffer()},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    std::printf("GPU: deferred image readback %s (64 copies, 64 MiB pending limit)%s%s\n",
                deferred_readbacks ? "enabled" : "disabled",
                stale_readbacks ? "; CPU reads use the previous frame's copy" : "",
                lazy_readbacks ? "; on demand (SPARTAN_NATIVE_READBACK=1)" : "");

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(instance.GetTotalMemoryBudget());
    const s64 min_spacing_expected = device_local_memory - 1_GB;
    const s64 min_spacing_critical = device_local_memory - 512_MB;
    const s64 mem_threshold = std::min<s64>(device_local_memory, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    // spartanport: scale GC floors to avoid oversized defaults on small device budgets.
    const s64 min_pressure_floor =
        std::clamp<s64>(device_local_memory / 4, 256_MB, DEFAULT_PRESSURE_GC_MEMORY);
    const s64 min_critical_floor =
        std::clamp<s64>(device_local_memory / 2, 512_MB, DEFAULT_CRITICAL_GC_MEMORY);
    pressure_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                      min_pressure_floor));
    critical_gc_memory = static_cast<u64>(
        std::max<s64>(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                      min_critical_floor));
    // spartanport: below an 8 GiB budget, leave textures more room before pressure GC, capped at
    // critical. SPARTAN_GC_PRESSURE_PERCENT defaults to 60 (clamped to 10-75).
    if (device_local_memory < TARGET_GC_THRESHOLD) {
        static const s64 percent = [] {
            const char* env = std::getenv("SPARTAN_GC_PRESSURE_PERCENT");
            return std::clamp<s64>(env ? std::strtoll(env, nullptr, 10) : 60, 10, 75);
        }();
        pressure_gc_memory =
            std::min(std::max<u64>(pressure_gc_memory,
                                   static_cast<u64>(device_local_memory / 100 * percent)),
                     critical_gc_memory);
    }
    trigger_gc_memory = static_cast<u64>((device_local_memory - mem_threshold) / 2);
}

TextureCache::~TextureCache() {
    if (deferred_readbacks) {
        scheduler.Finish();
        std::scoped_lock lock{readback_mutex};
        RetireReadbacks();
    }
}

bool TextureCache::ReadbackBlocksRead(VAddr address, u64 size) {
    // Stale readbacks only watch writes: reads of a pending page see the previous copy.
    if (!deferred_readbacks || stale_readbacks ||
        !has_pending_readbacks.load(std::memory_order_acquire)) {
        return false;
    }
    if (!SpartanToggle::Disabled(SpartanToggle::ReadbackBounds) &&
        readback_bounds.Outside(address, size)) {
        return false;
    }
    std::scoped_lock lock{readback_mutex};
    return pending_readbacks.RequiredTick(address, size) != 0;
}

u64 TextureCache::ReadbackGeneration() const {
    if (!deferred_readbacks || stale_readbacks) {
        return 0;
    }
    return readback_generation.load(std::memory_order_acquire);
}

template <bool track>
void TextureCache::WatchReadback(VAddr address, u64 size) {
    if (stale_readbacks) {
        tracker.UpdatePageWatchers<track, false>(address, size);
    } else {
        tracker.UpdatePageWatchers<track, true>(address, size);
    }
}

void TextureCache::RetireReadbacks() {
    auto* mem = Core::Memory::Instance();
    pending_readbacks.Retire([this](u64 tick) { return scheduler.IsFree(tick); },
        [this, mem](auto& entry) {
            if (entry.valid) {
                bool cpu_overwrote = false;
                if (!entry.watched && entry.has_release_hash) {
                    if (mem->ClampRangeSize(entry.address, entry.size) != entry.size ||
                        XXH3_64bits(std::bit_cast<const u8*>(entry.address), entry.size) !=
                            entry.release_hash) {
                        cpu_overwrote = true;
                    }
                }
                bool written = false;
                if (!cpu_overwrote) {
                    entry.payload.Invalidate();
                    written = mem->TryWriteBacking(std::bit_cast<u8*>(entry.address),
                                                   entry.payload.mapped, entry.size);
                    ++readbacks_completed;
                }
                if (written && entry.size <= 64_KB) {
                    const u64 hash = XXH3_64bits(entry.payload.mapped, entry.size);
                    published_copies[entry.address] = {entry.size, entry.owner, hash};
                    // Without this a second copy in flight took this one for a CPU write and was
                    // dropped, and the image's next refresh waited for the GPU.
                    pending_readbacks.Republish(entry, hash);
                } else {
                    published_copies.erase(entry.address);
                }
                if (entry.watched) WatchReadback<false>(entry.address, entry.size);
            }
            runtime.GetStagingPool().FreeDeferred(entry.payload);
        });
    const bool pending = pending_readbacks.Bytes() != 0;
    if (!pending) {
        readback_bounds.Reset();
    }
    has_pending_readbacks.store(pending, std::memory_order_release);
}

bool TextureCache::ResolveReadbacks(VAddr address, u64 size, bool assume_locks,
                                    ReadbackSource source) {
    if (!deferred_readbacks || !has_pending_readbacks.load(std::memory_order_acquire)) return false;
    // A CPU write may still release a copy whose page it touches (below): only the others skip.
    if (source != ReadbackSource::CpuWrite &&
        !SpartanToggle::Disabled(SpartanToggle::ReadbackBounds) &&
        readback_bounds.Outside(address, size)) {
        return false;
    }
    // spartanport: image uploads read, and frees drop, exactly the image's bytes. A copy of a
    // neighboring image that only shares a page is published later over other bytes. Only with
    // stale readbacks: otherwise pending pages are read-protected and the copy threads fault.
    const bool exact = ExactReadbackWaits() &&
        (source == ReadbackSource::ImageRefresh || source == ReadbackSource::BufferForImage ||
         source == ReadbackSource::ImageFree);
    {
        std::scoped_lock lock{readback_mutex};
        // Stale mode, byte rule: SpartanPort writes every frame to the page that holds a
        // 1x1 exposure copy, but not to its bytes. That write need not wait for the GPU: the
        // copy only stops protecting its page and is still published when the GPU is done.
        if (stale_readbacks && source == ReadbackSource::CpuWrite) {
            auto* mem = Core::Memory::Instance();
            readbacks_released += pending_readbacks.ReleaseOutside(address, size, 64_KB,
                [this, mem](auto& entry) {
                    if (mem->ClampRangeSize(entry.address, entry.size) == entry.size) {
                        entry.release_hash =
                            XXH3_64bits(std::bit_cast<const u8*>(entry.address), entry.size);
                        entry.has_release_hash = true;
                    }
                    WatchReadback<false>(entry.address, entry.size);
                });
        }
        if (!pending_readbacks.RequiredTick(address, size, exact)) {
            if (exact && pending_readbacks.RequiredTick(address, size)) ++readbacks_neighbors;
            return false;
        }
        // A buffer beside a pending copy: guest memory is read only for its CPU-modified pages. With
        // none, its bytes are already in the arena and the copy's publication changes none of them.
        // Two 64x32x16 volumes that share a page, one read back every other frame, waited here for
        // the GPU each time the other was published on demand (PublishLazily).
        if (source == ReadbackSource::BufferObtain && ExactReadbackWaits() &&
            !pending_readbacks.RequiredTick(address, size, true) &&
            !buffer_cache.IsRegionCpuModified(address, size)) {
            ++readbacks_neighbors;
            return false;
        }
    }
    const auto resolve = [this, address, size, source, exact] {
        const bool diag = Vulkan::WaitDiagnostics::Enabled();
        std::scoped_lock lock{readback_mutex};
        bool waited = false;
        u64 wait_ns = 0;
        if (diag && (source == ReadbackSource::CpuRead || source == ReadbackSource::CpuWrite)) {
            // Which copied image the CPU touched while its copy was pending.
            for (auto& image : readback_images) {
                if (image.copies && address < image.address + image.Bytes() && image.address < address + size) {
                    ++image.cpu_accesses;
                }
            }
        }
        SpartanStats::Timer readback_timer{SpartanStats::t_readback_wait};
        if (const u64 tick = pending_readbacks.RequiredTick(address, size, exact)) {
            ++readbacks_waited;
            waited = !scheduler.IsFree(tick);
            const auto start = diag ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            scheduler.Wait(tick);
            if (diag) {
                wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - start).count();
            }
            RetireReadbacks();
        }
        if (diag) readback_sources.Record(source, waited, wait_ns, size);
    };
    if (assume_locks) resolve();
    else liverpool->SendCommand<true>(resolve);
    return true;
}

void TextureCache::CancelReadbacks(VAddr address, u64 size, bool exact) {
    if (!deferred_readbacks) return;
    std::scoped_lock lock{readback_mutex};
    pending_readbacks.Cancel(address, size, [this](auto& entry) {
        if (entry.watched) WatchReadback<false>(entry.address, entry.size);
        ++readbacks_canceled;
    }, exact);
}

// spartanport (SPARTAN_FRAME_STATS): what touches the memory of image readbacks after them
// (NoteReadbackTouch).
namespace {
struct ReadbackWatch {
    u64 size;
    u32 width, height;
    vk::Format format;
    u32 accesses; ///< since its last readback
    u32 lines;    ///< printed for it
};
std::mutex readback_watch_mutex;
std::map<VAddr, ReadbackWatch> readback_watches;
std::unordered_set<u64> readback_touches_said;
u32 readback_touch_lines = 0;
u64 readback_watch_max_size = 0; ///< how far before an address a watch can start and reach it
// 1 MiB granules holding a watched readback (hashed: a collision only costs a lookup).
std::array<std::atomic<bool>, 4096> readback_watch_granules{};

std::atomic<bool>& WatchGranule(VAddr granule) {
    return readback_watch_granules[(granule * 0x9e3779b97f4a7c15ull) >> 52];
}

// A readback was queued: its accesses are counted again from zero.
void WatchReadbackTouches(const ImageInfo& info, u64 size) {
    if (size == 0) {
        return;
    }
    std::scoped_lock lock{readback_watch_mutex};
    auto it = readback_watches.find(info.guest_address);
    if (it == readback_watches.end()) {
        if (readback_watches.size() >= 512) {
            return;
        }
        it = readback_watches
                 .emplace(info.guest_address, ReadbackWatch{0, info.size.width, info.size.height,
                                                            info.pixel_format, 0, 0})
                 .first;
    }
    if (size > it->second.size) {
        it->second.size = size;
        readback_watch_max_size = std::max(readback_watch_max_size, size);
        for (VAddr g = info.guest_address >> 20; g <= (info.guest_address + size - 1) >> 20; ++g) {
            WatchGranule(g).store(true, std::memory_order_relaxed);
        }
    }
    it->second.accesses = 0;
}

// "void Vulkan::Rasterizer::BindBuffers(const Shader::Info&, ...)" -> "Vulkan::Rasterizer::BindBuffers";
// a plain label stays as it is.
std::string_view ShortFunction(std::string_view name) {
    const auto paren = name.find('(');
    if (paren == std::string_view::npos) {
        return name;
    }
    name = name.substr(0, paren);
    if (const auto space = name.rfind(' '); space != std::string_view::npos) {
        name = name.substr(space + 1);
    }
    return name;
}
} // namespace

void TextureCache::NoteReadbackTouch(VAddr address, u64 size, const char* what, const char* where,
                                     u32 line, const Image* image) {
    if (!SpartanStats::enabled || size == 0) {
        return;
    }
    const VAddr first = address >> 20, last = (address + size - 1) >> 20;
    bool watched = last - first > 64; // a huge range is looked up
    for (VAddr g = first; g <= last && !watched; ++g) {
        watched = WatchGranule(g).load(std::memory_order_relaxed);
    }
    if (!watched) {
        return;
    }
    std::scoped_lock lock{readback_watch_mutex};
    auto it = readback_watches.lower_bound(address - std::min(address, readback_watch_max_size));
    for (; it != readback_watches.end() && it->first < address + size; ++it) {
        auto& watch = it->second;
        if (it->first + watch.size <= address) {
            continue;
        }
        ++watch.accesses;
        u64 key = it->first * 0x9e3779b97f4a7c15ull ^ reinterpret_cast<uintptr_t>(what) * 31 ^
                  reinterpret_cast<uintptr_t>(where) * 0xbf58476d1ce4e5b9ull ^ u64(line) << 40;
        if (image) {
            key ^= image->info.guest_address * 7 ^ u64(image->info.pixel_format) << 20 ^
                   u64(image->info.size.height) << 48;
        }
        if (watch.lines >= 6 || readback_touch_lines >= 600 || !readback_touches_said.insert(key).second) {
            continue;
        }
        ++watch.lines;
        ++readback_touch_lines;
        char image_text[192] = "";
        if (image) {
            const auto& info = image->info;
            const bool same = info.guest_address == it->first && info.pixel_format == watch.format &&
                              info.size.width == watch.width && info.size.height == watch.height;
            std::snprintf(image_text, sizeof(image_text), ", %s %#llx %ux%u %s tile %u",
                          same ? "the same image" : "another image",
                          (unsigned long long)info.guest_address, info.size.width, info.size.height,
                          vk::to_string(info.pixel_format).c_str(), u32(info.tile_mode));
        }
        char line_text[16] = "";
        if (line) {
            std::snprintf(line_text, sizeof(line_text), ":%u", line);
        }
        const auto function = ShortFunction(where);
        std::printf("Readback touch: %#llx %ux%u %s, access %u since its last readback: %s by %.*s%s, "
                    "%#llx + %llu bytes%s\n",
                    (unsigned long long)it->first, watch.width, watch.height,
                    vk::to_string(watch.format).c_str(), watch.accesses, what, int(function.size()),
                    function.data(), line_text, (unsigned long long)address, (unsigned long long)size,
                    image_text);
    }
}

// spartanport (SPARTAN_PERF_DIAG): a request PartialHeightViews answered with a taller cached image.
void TextureCache::NotePartialView(const ImageInfo& request, const ImageInfo& used,
                                   BindingType binding) {
    ++partial_views;
    const auto same = [&](const PartialViewStat& s) {
        return s.address == request.guest_address && s.format == request.pixel_format &&
               s.used_format == used.pixel_format && s.used_height == used.size.height &&
               s.binding == binding;
    };
    auto slot = std::ranges::find_if(partial_view_stats, same);
    if (slot == partial_view_stats.end()) {
        slot = std::ranges::min_element(partial_view_stats, {}, &PartialViewStat::count);
        *slot = {request.guest_address, request.pixel_format, used.pixel_format, used.size.width,
                 used.size.height, request.size.height, request.size.height, 0, binding};
    }
    slot->min_height = std::min(slot->min_height, request.size.height);
    slot->max_height = std::max(slot->max_height, request.size.height);
    ++slot->count;
}

// spartanport (SPARTAN_PERF_DIAG): every 5 s, the images FindImage created most often. Takes `mutex`
// (held by FindImage), so it runs before ProcessDownloadImages takes readback_mutex.
void TextureCache::ReportImageCreates() {
    const auto now = std::chrono::steady_clock::now();
    if (now - create_report < std::chrono::seconds(5)) {
        return;
    }
    create_report = now;
    std::scoped_lock lock{mutex};
    static constexpr const char* bindings[] = {"texture", "storage", "render target",
                                               "depth target", "video out"};
    std::printf("Image creates: %llu in 5 s\n", static_cast<unsigned long long>(images_created));
    std::ranges::sort(create_stats, std::greater{}, &CreateStat::count);
    for (u32 i = 0; i < 8 && create_stats[i].count; ++i) {
        const auto& s = create_stats[i];
        std::printf("  %u x %#llx %ux%u %s pitch %u tile %u as %s%s: %s", s.count,
                    static_cast<unsigned long long>(s.address), s.width, s.height,
                    vk::to_string(s.format).c_str(), s.pitch, s.tile, bindings[u32(s.binding)],
                    s.needs_native ? "" : " (sampled)", s.reason);
        if (s.overlaps) {
            std::printf(" (%u cached; was %#llx %ux%u %s pitch %u tile %u)", s.overlaps,
                        static_cast<unsigned long long>(s.prev_address), s.prev_width,
                        s.prev_height, vk::to_string(s.prev_format).c_str(), s.prev_pitch,
                        s.prev_tile);
        }
        std::printf("\n");
    }
    create_stats = {};
    images_created = 0;
    std::printf("Partial height views: %llu in 5 s\n", static_cast<unsigned long long>(partial_views));
    std::ranges::sort(partial_view_stats, std::greater{}, &PartialViewStat::count);
    for (u32 i = 0; i < 8 && partial_view_stats[i].count; ++i) {
        const auto& s = partial_view_stats[i];
        std::printf("  %u x %#llx %s rows %u-%u as %s, on %ux%u %s\n", s.count,
                    static_cast<unsigned long long>(s.address), vk::to_string(s.format).c_str(),
                    s.min_height, s.max_height, bindings[u32(s.binding)], s.used_width,
                    s.used_height, vk::to_string(s.used_format).c_str());
    }
    partial_view_stats = {};
    partial_views = 0;
}

// The bytes a readback of the image writes at its address: mip 0 of every layer.
static u64 DownloadSize(const ImageInfo& info) {
    const u64 size = u64{info.pitch} * info.size.height * info.size.depth * info.resources.layers *
                     (info.num_bits / 8);
    ASSERT(size <= info.guest_size);
    return size;
}

// The copy of those bytes into a buffer, at `offset`.
static vk::BufferImageCopy DownloadCopy(const ImageInfo& info, u64 offset) {
    return {
        .bufferOffset = offset,
        .bufferRowLength = info.pitch,
        .bufferImageHeight = info.size.height,
        .imageSubresource =
            {
                .aspectMask = info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                  : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {info.size.width, info.size.height, info.size.depth},
    };
}

void TextureCache::PublishLazily() {
    boost::container::small_vector<std::pair<ImageId, u64>, 8> lazy;
    {
        std::scoped_lock lock{download_images_mutex, lazy_mutex, readback_mutex};
        const auto now = LazyTouch::Clock::now();
        // A touched address goes back on demand only once no eager copy of it is pending: that copy
        // protects its pages and writes them when it retires, over what the CPU would read by then.
        const auto eager = [&](VAddr address, u64 size) {
            const auto touch = lazy_cpu_touched.find(address);
            return touch != lazy_cpu_touched.end() &&
                   (!lazy_retry || touch->second.Eager(now) || pending_readbacks.RequiredTick(address, size) ||
                    pending_readbacks.RequiredTick(address, size, true));
        };
        for (auto it = download_images.begin(); it != download_images.end();) {
            const Image& image = slot_images[*it];
            // Sized only when it would be read back, as RecordImageDownload does.
            const u64 size =
                True(image.flags & ImageFlagBits::GpuModified) ? DownloadSize(image.info) : 0;
            if (size != 0 && !eager(image.info.guest_address, size) &&
                Core::Memory::Instance()->ClampRangeSize(image.info.guest_address, size) == size) {
                lazy.emplace_back(*it, size);
                it = download_images.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& item : lazy) {
        const ImageId image_id = item.first;
        const u64 size = item.second;
        Image& image = slot_images[image_id];
        const VAddr address = image.info.guest_address;
        const auto [arena, offset] = buffer_cache.ObtainBuffer(address, u32(size), true);
        const vk::BufferImageCopy copy = DownloadCopy(image.info, offset);
        runtime.DownloadImage(&image, arena, std::span{&copy, 1});
        {
            // As ApplyBackingWrites after an eager readback, but the texels are in the buffer.
            std::scoped_lock lock{mutex};
            ForEachImageInRegion(address, size, [&](ImageId other_id, Image& other) {
                if (other_id != image_id &&
                    False(other.flags & (ImageFlagBits::GpuModified | ImageFlagBits::Aliased))) {
                    other.flags |= ImageFlagBits::GpuDirty;
                    other.Unsteady();
                }
            });
            invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
        }
        std::scoped_lock lock{lazy_mutex};
        auto [entry, added] = lazy_published.try_emplace(address, size);
        if (!added && entry->second != size) {
            tracker.UpdatePageWatchers<false, true>(address, entry->second);
            entry->second = size;
            added = true;
        }
        if (added) {
            tracker.UpdatePageWatchers<true, true>(address, size);
            static u32 said = 0;
            if (said < 64) {
                ++said;
                std::printf("Readback on demand: %#llx %ux%u %s, %llu bytes\n",
                            static_cast<unsigned long long>(address), image.info.size.width,
                            image.info.size.height, vk::to_string(image.info.pixel_format).c_str(),
                            static_cast<unsigned long long>(size));
            }
        }
        has_lazy_readbacks.store(true, std::memory_order_release);
    }
}

void TextureCache::ReleaseLazyReadbacks(VAddr address, u64 size, bool assume_locks) {
    if (!has_lazy_readbacks.load(std::memory_order_acquire)) {
        return;
    }
    // Whole pages are protected: a touch of other bytes on them counts too.
    const auto touches = [address, size](const std::pair<const VAddr, u64>& entry) {
        const VAddr first = PageManager::GetPageAddr(entry.first);
        const VAddr end = PageManager::GetNextPageAddr(entry.first + entry.second - 1);
        return address < end && first < address + size;
    };
    if (!assume_locks) {
        // The command below blocks the caller while the GPU thread waits for the draw recording
        // thread: only for a touch of a published page, as ResolveReadbacks tests first.
        std::scoped_lock lock{lazy_mutex};
        if (std::ranges::none_of(lazy_published, touches)) {
            return;
        }
    }
    const auto release = [this, touches] {
        boost::container::small_vector<std::pair<VAddr, u64>, 4> touched;
        {
            std::scoped_lock lock{lazy_mutex};
            for (auto it = lazy_published.begin(); it != lazy_published.end();) {
                if (touches(*it)) {
                    touched.emplace_back(*it);
                    auto& touch = lazy_cpu_touched[it->first];
                    const u32 before = touch.touches;
                    const u32 seconds = touch.Touch(LazyTouch::Clock::now());
                    if (touch.touches != before) { // once per length
                        std::printf("Readback on demand: the CPU touched %#llx (%llu bytes), read back "
                                    "eagerly %s (%u s)\n",
                                    static_cast<unsigned long long>(it->first),
                                    static_cast<unsigned long long>(it->second),
                                    lazy_retry ? "for a while" : "from now on", lazy_retry ? seconds : 0u);
                    }
                    it = lazy_published.erase(it);
                } else {
                    ++it;
                }
            }
            has_lazy_readbacks.store(!lazy_published.empty(), std::memory_order_release);
        }
        for (const auto& [lazy_address, lazy_size] : touched) {
            // Memory gets the texels from the buffer (waits for the GPU), then the CPU its access.
            buffer_cache.ReadMemory(lazy_address, lazy_size, false, true);
            tracker.UpdatePageWatchers<false, true>(lazy_address, lazy_size);
        }
    };
    if (assume_locks) {
        release();
    } else {
        liverpool->SendCommand<true>(release);
    }
}

// spartanport: every copy is recorded first and the GPU is waited for once. A wait per image (as
// before) left the GPU mostly idle in the game's gameplay, at about 2 FPS.
void TextureCache::ProcessDownloadImages() {
    if (Vulkan::WaitDiagnostics::Enabled()) {
        ReportImageCreates();
    }
    if (deferred_readbacks) {
        // Upload workers must finish reading RAM before these pages become inaccessible.
        scheduler.WaitHostCopies();
        if (lazy_readbacks) {
            PublishLazily();
        }
        std::scoped_lock readback_lock{readback_mutex};
        RetireReadbacks();
        std::unique_lock lock{download_images_mutex};
        for (const ImageId image_id : download_images) {
            const auto& image = slot_images[image_id];
            if (False(image.flags & ImageFlagBits::GpuModified)) continue;
            const u64 size = DownloadSize(image.info);
            if (!pending_readbacks.CanFit(size)) {
                ++readbacks_waited;
                scheduler.Finish();
                RetireReadbacks();
            }
            if (auto copy = RecordImageDownload(image_id)) {
                if (!pending_readbacks.CanFit(copy->size)) {
                    scheduler.Finish();
                    copy->staging.Invalidate();
                    Core::Memory::Instance()->TryWriteBacking(
                        std::bit_cast<u8*>(copy->guest_address), copy->staging.mapped, copy->size);
                    runtime.GetStagingPool().FreeDeferred(copy->staging);
                } else {
                    WatchReadback<true>(copy->guest_address, copy->size);
                    if (Vulkan::WaitDiagnostics::Enabled()) {
                        // Which images go back to RAM each frame (the report lists the busiest).
                        auto* slot = std::ranges::find(readback_images, image.info.guest_address,
                                                       &ReadbackImageStat::address);
                        if (slot == readback_images.end()) {
                            slot = std::ranges::find(readback_images, VAddr{0}, &ReadbackImageStat::address);
                        }
                        if (slot != readback_images.end()) {
                            *slot = {image.info.guest_address, image.info.size.width,
                                     image.info.size.height, image.info.num_bits, slot->copies + 1,
                                     slot->cpu_accesses, image.info.pixel_format};
                        }
                    }
                    pending_readbacks.Push(copy->guest_address, copy->size,
                        scheduler.CurrentTick(), copy->staging, image.image_uid);
                    readback_bounds.Add(copy->guest_address, copy->size);
                    has_pending_readbacks.store(true, std::memory_order_release);
                    readback_generation.fetch_add(1, std::memory_order_release);
                    ++readbacks_queued;
                    SpartanStats::Count(SpartanStats::coverage.readbacks);
                    // Once per image (at most 256 lines): the emulation reads linear images the GPU
                    // wrote back to memory, for the CPU (download_images: FindTexture as storage,
                    // FindRenderTarget).
                    if (SpartanStats::enabled) {
                        WatchReadbackTouches(image.info, copy->size);
                        static std::unordered_set<u64> said;
                        const u64 key = image.info.guest_address ^ u64(image.info.pixel_format) << 48;
                        if (said.size() < 256 && said.insert(key).second) {
                            std::printf("Readback: %#llx %ux%u %s tile %u, %llu bytes, written as %s\n",
                                        (unsigned long long)image.info.guest_address, image.info.size.width,
                                        image.info.size.height, vk::to_string(image.info.pixel_format).c_str(),
                                        u32(image.info.tile_mode), (unsigned long long)copy->size,
                                        image.usage.render_target ? "render target"
                                        : image.usage.storage     ? "storage image"
                                                                  : "other");
                        }
                    }
                    readbacks_peak_bytes = std::max(readbacks_peak_bytes, pending_readbacks.Bytes());
                }
            }
        }
        download_images.clear();
        if (Vulkan::WaitDiagnostics::Enabled()) {
            const auto now = std::chrono::steady_clock::now();
            if (now - readback_report >= std::chrono::seconds(5)) {
                std::printf("Readback profile: queued %llu, completed %llu, demand/budget waits %llu, canceled %llu, pending %.2f MiB, peak %.2f MiB\n",
                    static_cast<unsigned long long>(readbacks_queued),
                    static_cast<unsigned long long>(readbacks_completed),
                    static_cast<unsigned long long>(readbacks_waited),
                    static_cast<unsigned long long>(readbacks_canceled),
                    pending_readbacks.Bytes() / 1048576.0, readbacks_peak_bytes / 1048576.0);
                readbacks_queued = readbacks_completed = readbacks_waited = readbacks_canceled = 0;
                readbacks_peak_bytes = pending_readbacks.Bytes();
                readback_sources.Report(stdout);
                if (stale_readbacks) {
                    std::printf("Readback byte rule: %llu CPU writes went on without waiting\n",
                                static_cast<unsigned long long>(readbacks_released));
                    std::printf("Readback exact waits: %llu buffers/image uploads/frees skipped a copy "
                                "on a shared page\n",
                                static_cast<unsigned long long>(readbacks_neighbors));
                    std::printf("Readback own copies: %llu image refreshes spared\n",
                                static_cast<unsigned long long>(readbacks_own));
                    readbacks_released = readbacks_neighbors = readbacks_own = 0;
                }
                std::ranges::sort(readback_images, std::greater{}, &ReadbackImageStat::copies);
                for (u32 i = 0; i < 4 && readback_images[i].copies; ++i) {
                    const auto& r = readback_images[i];
                    std::printf("Readback image %#llx: %ux%u, %u bits, %s, %u copies, %u CPU accesses "
                                "while pending\n",
                                static_cast<unsigned long long>(r.address), r.width, r.height, r.bits,
                                vk::to_string(r.format).c_str(), r.copies, r.cpu_accesses);
                }
                readback_images = {};
                readback_report = now;
            }
        }
        return;
    }
    std::unique_lock lk{download_images_mutex};
    boost::container::small_vector<PendingDownload, 16> pending;
    for (const ImageId image_id : download_images) {
        if (auto download = RecordImageDownload(image_id)) {
            pending.push_back(*download);
        }
    }
    download_images.clear();
    if (pending.empty()) {
        return;
    }
    scheduler.Finish();
    for (const PendingDownload& download : pending) {
        download.staging.Invalidate();
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(download.guest_address),
                                                  download.staging.mapped, download.size);
        runtime.GetStagingPool().FreeDeferred(download.staging);
    }
}

std::optional<TextureCache::PendingDownload> TextureCache::RecordImageDownload(ImageId image_id) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return std::nullopt;
    }
    const u32 download_size = u32(DownloadSize(image.info));
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, true);
    const vk::BufferImageCopy image_download = DownloadCopy(image.info, download.offset);
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    return PendingDownload{image.info.guest_address, download_size, download};
}

void TextureCache::DiagDumpImage(ImageId image_id, const char* tag) {
    Image& image = slot_images[image_id];
    const u32 bytes_per_pixel = image.info.num_bits / 8;
    if (image.info.props.is_depth || image.info.props.is_block || bytes_per_pixel == 0) {
        return;
    }
    const u32 size = image.info.pitch * image.info.size.height * bytes_per_pixel;
    const auto download = runtime.GetStagingPool().Request(size, MemoryType::HostCached, 16);
    const vk::BufferImageCopy copy = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, 1},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&copy, 1});
    scheduler.Finish();
    download.Invalidate();
    static int sequence = 0;
    const char* dir = std::getenv("SPARTAN_DIAG_DIR");
    const char* dir_path = dir && *dir ? dir : "out/diag";
    std::error_code ec;
    std::filesystem::create_directories(dir_path, ec);
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%03d_%s_%llx_%ux%u_p%u_b%u_f%d.raw", dir_path, sequence++, tag,
                  static_cast<unsigned long long>(image.info.guest_address), image.info.size.width,
                  image.info.size.height, image.info.pitch, bytes_per_pixel,
                  static_cast<int>(image.info.pixel_format));
    if (FILE* f = std::fopen(path, "wb")) {
        std::fwrite(download.mapped, 1, size, f);
        std::fclose(f);
        std::printf("Diag: %s\n", path);
    } else {
        std::printf("Diag: cannot write %s\n", path);
    }
}

// spartanport: images sharing guest memory (aliases), ported from cuesta4/shadPS4 (eltutz) commit
// 189ca3b6. A write to one is copied into the others before they are read, as on the PS4,
// where they are the same memory.
static bool Covers(const Extent3D& extent, const ImageInfo& info) {
    return extent.width == info.size.width && extent.height == info.size.height &&
           extent.depth == info.size.depth;
}

static bool CanAlias(const Image& lhs, const Image& rhs) {
    return GetAliasCopyExtent(lhs.info, rhs.info) || GetAliasCopyExtent(rhs.info, lhs.info);
}

template <typename Func>
void TextureCache::ForEachAlias(const Image& image, Func&& func) {
    const auto page = page_table.find(image.info.guest_address >> Traits::PageBits);
    if (page == nullptr) {
        return;
    }
    for (const ImageId candidate_id : *page) {
        Image& candidate = slot_images[candidate_id];
        if (&candidate != &image && candidate.info.guest_address == image.info.guest_address &&
            CanAlias(candidate, image)) {
            func(candidate_id, candidate);
        }
    }
}

void TextureCache::SynchronizeAlias(ImageId image_id) {
    Image& dst = slot_images[image_id];
    if (False(dst.flags & ImageFlagBits::Aliased)) {
        return;
    }
    const auto state_it = alias_states.find(dst.info.guest_address);
    if (state_it == alias_states.end()) {
        return;
    }
    AliasState& state = state_it.value();
    if (!IsLiveImage(state.backing, state.backing_uid)) {
        if (!IsLiveImage(state.writer, state.writer_uid)) {
            state.ResetAuthority();
            return;
        }
        state.backing = state.writer, state.backing_uid = state.writer_uid;
        state.writer = {}, state.writer_uid = 0;
    }
    if (state.writer == image_id && state.writer_uid == dst.image_uid) {
        return;
    }
    if (!CommitAliasWriter(state)) {
        state.ResetAuthority();
        return;
    }
    Image& current = slot_images[state.backing];
    const std::optional extent = GetAliasCopyExtent(current.info, dst.info);
    if (state.backing == image_id || current.alias_generation <= dst.alias_generation || !extent) {
        return;
    }
    CopyAlias(state.backing, image_id, *extent);
    dst.alias_generation = current.alias_generation;
    const std::optional reverse = GetAliasCopyExtent(dst.info, current.info);
    if (reverse && Covers(*reverse, current.info) && !Covers(*extent, dst.info)) {
        state.backing = image_id, state.backing_uid = dst.image_uid;
    }
}

bool TextureCache::CommitAliasWriter(AliasState& state) {
    if (!state.writer) {
        return true;
    }
    if (!IsLiveImage(state.writer, state.writer_uid) ||
        !IsLiveImage(state.backing, state.backing_uid)) {
        return false;
    }
    Image& writer = slot_images[state.writer];
    Image& backing = slot_images[state.backing];
    if (state.writer != state.backing && writer.alias_generation > backing.alias_generation) {
        const std::optional extent = GetAliasCopyExtent(writer.info, backing.info);
        if (!extent) {
            return false;
        }
        CopyAlias(state.writer, state.backing, *extent);
        backing.alias_generation = writer.alias_generation;
    }
    state.writer = {}, state.writer_uid = 0;
    return true;
}

void TextureCache::CopyAlias(ImageId src_id, ImageId dst_id, const Extent3D& extent) {
    Image& dst = slot_images[dst_id];
    SpartanStats::copy_origin = "texture cache: alias of the same memory (other format or tiling)";
    runtime.CopyAliasImage(&slot_images[src_id], &dst, {extent.width, extent.height, extent.depth});
    dst.flags |= ImageFlagBits::GpuModified;
    dst.flags &= ~ImageFlagBits::Dirty;
}

void TextureCache::PublishAliasWrite(ImageId image_id) {
    Image& image = slot_images[image_id];
    image.alias_generation = ++alias_generation;
    if (False(image.flags & ImageFlagBits::Aliased)) {
        return;
    }
    std::scoped_lock lock{mutex};
    AliasState& state = alias_states[image.info.guest_address];
    if (IsLiveImage(state.backing, state.backing_uid) &&
        !CanAlias(image, slot_images[state.backing])) {
        state.ResetAuthority();
    }
    state.members = std::max(state.members, 2u);
    if (state.writer == image_id && state.writer_uid == image.image_uid) {
        return;
    }
    if (IsLiveImage(state.backing, state.backing_uid)) {
        const ImageInfo& backing = slot_images[state.backing].info;
        const std::optional extent = GetAliasCopyExtent(image.info, backing);
        if (extent && Covers(*extent, backing)) {
            state.backing = image_id, state.backing_uid = image.image_uid;
        } else {
            state.writer = image_id, state.writer_uid = image.image_uid;
        }
    } else {
        state.backing = image_id, state.backing_uid = image.image_uid;
    }
}

void TextureCache::InvalidateAlias(Image& image) {
    image.alias_generation = 0;
    if (True(image.flags & ImageFlagBits::Aliased)) {
        if (const auto it = alias_states.find(image.info.guest_address); it != alias_states.end()) {
            it.value().ResetAuthority();
        }
    }
}

// spartanport: every page of the image is still write-protected.
static bool FullyTracked(const Image& image) {
    return image.track_addr == image.info.guest_address &&
           image.track_addr_end == image.info.guest_address + image.info.guest_size;
}

// spartanport: marking and refresh must hash identical bytes. Unmapped images still upload
// through sparse memory; a missing hash must never turn that upload into a cache hit.
// A GPU-dirty image's guest pages may be read-protected (SPARTAN_READBACKS=2): reading them
// would force a synchronous download, and its contents come from the buffer anyway.
std::optional<u64> TextureCache::MaybeDirtyHash(const Image& image) {
    if (True(image.flags & ImageFlagBits::GpuDirty)) {
        return std::nullopt;
    }
    const auto address = image.info.guest_address;
    const auto size = image.info.guest_size;
    if (Core::Memory::Instance()->ClampRangeSize(address, size) != size) {
        return std::nullopt;
    }
    // Through the backing view: another image on the same page may keep it read-protected. A guest
    // thread faulting here holds the cache mutex and would wait for the GPU thread, which waits for
    // the draw recording thread, which waits for that mutex (a freeze).
    const auto bytes = std::make_unique_for_overwrite<u8[]>(size);
    Core::Memory::Instance()->CopySparseMemory(address, bytes.get(), size);
    return XXH3_64bits(bytes.get(), size);
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    // spartanport: a full upload changes the reference; refresh it before the next CPU write.
    // Once a boundary page is unprotected, writes there no longer fault: keep the reference
    // UntrackImageHead/Tail recorded while the whole image was watched.
    const bool clean = False(image.flags & ImageFlagBits::Dirty);
    if (FullyTracked(image) && (image.hash == 0 || clean)) {
        image.hash = MaybeDirtyHash(image).value_or(0);
    }
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
    image.Unsteady();
    invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    // Most faults are on pages without images (vertices, constants): those unsettle no set.
    bool any = false;
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        any = true;
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            InvalidateAlias(image);
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
        image.Unsteady();
    });
    if (any) {
        invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
    }
}

void TextureCache::NoteBackingWrite(VAddr address, u64 size) {
    std::scoped_lock lock{backing_writes_mutex};
    backing_writes.emplace_back(address, size);
    has_backing_writes.store(true, std::memory_order_release);
}

void TextureCache::ApplyBackingWrites() {
    if (!has_backing_writes.load(std::memory_order_acquire)) {
        return;
    }
    std::vector<std::pair<VAddr, u64>> writes;
    {
        std::scoped_lock lock{backing_writes_mutex};
        writes.swap(backing_writes);
        has_backing_writes.store(false, std::memory_order_release);
    }
    // SpartanPort streams textures with GPU copies through large storage images over the
    // texture pool; their readbacks put the new texels in memory without a fault. Textures
    // there kept the old contents (yellow ground #138, missing textures #194) until a restart.
    for (const auto& [address, size] : writes) {
        ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
            // Images sharing memory with a GPU writer are synchronized by SynchronizeAlias.
            if (True(image.flags & (ImageFlagBits::GpuModified | ImageFlagBits::Aliased))) {
                return;
            }
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
            image.Unsteady();
        });
    }
    invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size) {
    // Partial buffer writes still need the image's untouched bytes in guest memory.
    ResolveReadbacks(address, max_size, true, ReadbackSource::GpuPartialWrite);
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, max_size, [&](ImageId image_id, Image& image) {
        // Only consider images that match base address.
        // TODO: Maybe also consider subresources
        if (image.info.guest_address != address) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        InvalidateAlias(image);
        image.flags |= ImageFlagBits::GpuDirty;
        image.Unsteady();
    });
    invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
}

bool TextureCache::HasGpuOnlyTexels(VAddr address, size_t size) {
    std::scoped_lock lock{mutex};
    bool found = false;
    ForEachImageInRegion(address, size, [&found](ImageId, Image& image) {
        found |= image.SafeToDownload();
        return found;
    });
    return found;
}

void TextureCache::InvalidateOverlapsFromGPU(VAddr address, size_t size) {
    ResolveReadbacks(address, size, true, ReadbackSource::GpuPartialWrite);
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, size, [&](ImageId, Image& image) {
        InvalidateAlias(image);
        image.flags |= ImageFlagBits::GpuDirty;
        image.Unsteady();
    });
    invalidation_generation.fetch_add(2, std::memory_order_acq_rel);
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    CancelReadbacks(cpu_addr, size);
    if (has_lazy_readbacks.load(std::memory_order_acquire)) {
        std::scoped_lock lock{lazy_mutex};
        std::erase_if(lazy_published, [&](const auto& entry) {
            if (entry.first >= cpu_addr + size || cpu_addr >= entry.first + entry.second) {
                return false;
            }
            tracker.UpdatePageWatchers<false, true>(entry.first, entry.second);
            return true;
        });
    }
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    // spartanport: recreate if either dimension is too small for the requested subresources.
    bool recreate = !cache_image.info.resources.Contains(requested_info.resources);

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        auto new_info = requested_info;
        // spartanport: take the larger count per dimension; the ordered max could keep the cached
        // image's extra mips and still drop a requested layer.
        new_info.resources = {
            .levels = std::max(requested_info.resources.levels, cache_image.info.resources.levels),
            .layers = std::max(requested_info.resources.layers, cache_image.info.resources.layers),
        };
        new_info.UpdateSize();
        const auto new_image_id = slot_images.insert(instance, runtime, slot_image_views, new_info);
        RegisterImage(new_image_id);

        // spartanport: reacquire the old image after insert before inheriting or copying it.
        auto& old_image = slot_images[cache_image_id];

        // Inherit image usage
        auto& new_image = slot_images[new_image_id];
        new_image.usage = old_image.usage;
        // spartanport: initialize added layers/mips before copying; track before uploading.
        if (new_info.num_samples == 1 &&
            (new_info.resources.layers > old_image.info.resources.layers ||
             new_info.resources.levels > old_image.info.resources.levels)) {
            TrackImage(new_image_id);
            RefreshImage(new_image);
        }
        new_image.flags &= ~ImageFlagBits::Dirty;
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;
        SpartanStats::copy_origin = "texture cache: color and depth image over the same memory";
        runtime.CopyColorAndDepth(&old_image, &new_image);

        // Free the cache image.
        FreeImage(cache_image_id);
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

// spartanport: the top rows of a cached image with the same layout. SpartanPort reads its
// frame buffers as R8G8B8A8Uint with a height that changes every frame during Rage of
// Sparta and weapon effects; as a "pool allocation" (ResolveOverlap), each read created and
// uploaded a new ~8 MB image (FPS 120 -> 40). Whether request `a` can be a view of image `b`:
// - Only an integer view of another format: same-format requests here are real pool
//   reuse (with them, normalized sampling read the wrong rows and blew out exposure).
// - Only for shaders that read with integer coordinates (ImageResource::needs_native):
//   normalized sampling of the taller image would read and clamp at the wrong rows.
// - The request's width can be the pitch: at 3440x1440 the reads are 3456 wide (pitch
//   3456) against a 3440-wide frame buffer; the extra columns are padding.
// - Known limit: the view keeps the cached size. A size query sees it, and accesses past
//   the requested extent but inside the cached one reach the frame buffer instead of
//   being dropped (robustImageAccess2 bounds by the taller image).
static bool PartialHeightView(const ImageInfo& a, const ImageInfo& b,
                              TextureCache::BindingType binding, bool native_reads) {
    using BindingType = TextureCache::BindingType;
    const auto is_integer = [](vk::Format format) {
        const std::string_view numeric = vk::componentNumericFormat(format, 0);
        return numeric == "UINT" || numeric == "SINT";
    };
    // Launcher: Performance, "Fast screen effects" (SPARTAN_PARTIAL_HEIGHT_VIEWS=0 turns it off).
    static const bool partial_views_enabled = [] {
        const char* value = std::getenv("SPARTAN_PARTIAL_HEIGHT_VIEWS");
        return !value || value[0] != '0';
    }();
    return partial_views_enabled && !SpartanToggle::Disabled(SpartanToggle::PartialHeightViews) &&
           a.guest_address == b.guest_address &&
           (binding == BindingType::Texture || binding == BindingType::Storage) && native_reads &&
           a.pixel_format != b.pixel_format && is_integer(a.pixel_format) &&
           a.num_bits * a.guest_samples == b.num_bits * b.guest_samples && a.pitch == b.pitch &&
           a.tile_mode == b.tile_mode && a.type == b.type && a.size.width <= b.pitch &&
           a.size.height < b.size.height && a.size.depth == 1 && b.size.depth == 1 &&
           a.resources.levels == 1 && a.resources.layers == 1 && b.resources.levels == 1 &&
           b.resources.layers == 1 && !a.props.is_block && !b.props.is_block &&
           !a.props.is_depth && !b.props.is_depth &&
           IsVulkanFormatCompatible(b.pixel_format, a.pixel_format);
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id,
                                                           bool native_reads) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NumFramesBeforeRemoval;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.guest_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.guest_samples;
        if (PartialHeightView(image_info, cache_image.info, binding, native_reads)) {
            // With partial images left from before at this address, FindImage's later iterations
            // compare the merged image against the taller ones, so the loop ends on the full
            // image (a taller non-integer image falls to the pool path and keeps the merged one).
            // Counted only on the request's own comparison (a is the merged image afterwards).
            if (Vulkan::WaitDiagnostics::Enabled() && !merged_image_id) {
                NotePartialView(image_info, cache_image.info, binding);
            }
            return {cache_image_id, -1, -1};
        }
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // spartanport: reuse identical single-level surfaces when only tiler padding differs.
        const bool padding_only =
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1 &&
            (image_info.props.is_pow2 != cache_image.info.props.is_pow2 ||
             image_info.type == cache_image.info.type);

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        // spartanport: expand if either dimension is missing, regardless of mip ordering.
        if (image_info.type == cache_image.info.type &&
            !cache_image.info.resources.Contains(image_info.resources)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // spartanport: create the parent now so GPU-written child texels survive;
                // creating it later from guest memory would lose those texels.
                if (!merged_image_id) {
                    merged_image_id =
                        slot_images.insert(instance, runtime, slot_image_views, image_info);
                    RegisterImage(merged_image_id);
                    // Track before the upload reads guest memory, as UpdateImage does, so a
                    // CPU write during the upload marks the parent dirty.
                    TrackImage(merged_image_id);
                    RefreshImage(slot_images[merged_image_id]);
                }
                auto& merged_image = slot_images[merged_image_id];
                // spartanport: preserve a maybe-dirty child only if its guest bytes are unchanged.
                if (True(cache_image.flags & ImageFlagBits::MaybeCpuDirty)) {
                    const auto hash = MaybeDirtyHash(cache_image);
                    if (hash && cache_image.hash == *hash) {
                        cache_image.flags &= ~ImageFlagBits::MaybeCpuDirty;
                    }
                }
                // spartanport: copy only GPU-written child texels the parent's fresh upload
                // lacks; a dirty or CPU-only child would overwrite it with stale data. A
                // multisampled child is never uploaded (it stays Dirty); its texels are GPU-only.
                if (cache_image.SafeToDownload() || cache_image.info.guest_samples > 1) {
                    // spartanport: large parents may not have upload hashes yet. Record the
                    // copied mip's mapped guest baseline before preserving GPU-only child data.
                    // Skip a GPU-dirty parent, as MaybeDirtyHash does: its guest pages may be
                    // read-protected, and reading them forces a synchronous download.
                    if (merged_image.mip_hashes[mip] == 0 &&
                        False(merged_image.flags & ImageFlagBits::GpuDirty)) {
                        const auto& layout = merged_image.info.mips_layout[mip];
                        const VAddr address = merged_image.info.guest_address + layout.offset;
                        if (Core::Memory::Instance()->ClampRangeSize(address, layout.size) ==
                            layout.size) {
                            merged_image.mip_hashes[mip] =
                                XXH3_64bits(std::bit_cast<const u8*>(address), layout.size);
                        }
                    }
                    SpartanStats::copy_origin = "texture cache: mip merged into a larger image";
                    runtime.CopyMip(&cache_image, &merged_image, mip, slice);
                }
                // spartanport: a descriptor bound to the retired child must move to the parent.
                if (cache_image.binding.is_bound) {
                    cache_image.binding.needs_rebind = 1u;
                }
                FreeImage(cache_image_id);
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    const auto new_image_id = slot_images.insert(instance, runtime, slot_image_views, info);
    RegisterImage(new_image_id);
    // spartanport: protect guest bytes before validating the untracked maybe-dirty source.
    TrackImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    // spartanport: a neighboring CPU write may leave the source's GPU-only texels valid.
    if (True(src_image.flags & ImageFlagBits::MaybeCpuDirty)) {
        const auto hash = MaybeDirtyHash(src_image);
        if (hash && src_image.hash == *hash) {
            src_image.flags &= ~ImageFlagBits::MaybeCpuDirty;
        }
    }
    // spartanport: a CPU write to one mip marks the whole image dirty. Refreshing a GPU-written
    // source uploads only the mips whose guest bytes changed and keeps the other GPU-written
    // mips, so the source becomes clean and its full copy below loses none of them.
    if (True(src_image.flags & ImageFlagBits::GpuModified)) {
        RefreshImage(src_image);
    }
    // spartanport: copy only GPU-written data absent from guest memory; a dirty source would
    // overwrite the replacement's fresh upload with stale texels. RefreshImage never uploads a
    // multisampled image (it stays Dirty), so its only contents are the GPU copy.
    const bool src_has_gpu_data = src_image.SafeToDownload() || src_image.info.guest_samples > 1;
    RefreshImage(new_image);
    if (src_has_gpu_data) {
        SpartanStats::copy_origin = "texture cache: image expanded (more layers or mips)";
        runtime.CopyImage(&src_image, &new_image);
    }

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);
    return new_image_id;
}

// spartanport: clamp views to the resolved image to prevent invalid views and barrier asserts.
static void ClampViewRange(TextureCache::ImageDesc& desc, const Image& image) {
    auto& range = desc.view_info.range;
    const auto requested = range;
    if (!range.ClampTo(image.info.resources)) {
        return;
    }
    static std::atomic<u32> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::printf("Texture cache: view mips %u+%u layers %u+%u clamped to image %#llx "
                    "(%u mips, %u layers, %s; requested %s)\n",
                    requested.base.level, requested.extent.levels, requested.base.layer,
                    requested.extent.layers, (unsigned long long)image.info.guest_address,
                    std::max(image.info.resources.levels, 1u),
                    std::max(image.info.resources.layers, 1u),
                    vk::to_string(image.info.pixel_format).c_str(),
                    vk::to_string(desc.info.pixel_format).c_str());
    }
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::scoped_lock lock{mutex};

    u64 key_hash = info.guest_address ^ info.guest_size << 17 ^ u64(info.pixel_format) << 40 ^
                   u64(info.size.width) << 24 ^ info.size.height ^ u64(desc.type) << 58 ^
                   u64(exact_fmt) << 63 ^ u64(desc.needs_native) << 62;
    key_hash = (key_hash ^ key_hash >> 33) * 0xFF51AFD7ED558CCDull;
    key_hash = (key_hash ^ key_hash >> 33) * 0xC4CEB9FE1A85EC53ull;
    key_hash ^= key_hash >> 33;
    auto& cached = find_image_cache[key_hash % find_image_cache.size()];
    // An exact match stays valid while that image is registered with the same description;
    // resolved overlaps (views into other images) only until any image registration changes.
    const auto still_exact = [&] {
        if (cached.view_mip >= 0 || cached.view_slice >= 0 || !cached.image_id) {
            return false;
        }
        const Image& image = slot_images[cached.image_id];
        // An aliased image is looked up again: a taller one registered since may serve it
        // (prefer_tall below).
        return True(image.flags & ImageFlagBits::Registered) &&
               False(image.flags & ImageFlagBits::Aliased) &&
               image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.pixel_format == info.pixel_format;
    };
    if ((cached.generation == registry_generation.load(std::memory_order_relaxed) || still_exact()) &&
        cached.address == info.guest_address &&
        cached.size == info.guest_size && cached.extent == info.size &&
        cached.format == info.pixel_format && cached.type == info.type &&
        cached.exact_fmt == exact_fmt && cached.binding == desc.type &&
        cached.needs_native == desc.needs_native && cached.levels == info.resources.levels && cached.layers == info.resources.layers &&
        !SpartanToggle::Disabled(SpartanToggle::FindImageCache)) {
        Image& image = slot_images[cached.image_id];
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (cached.view_mip > 0) {
            desc.view_info.range.base.level = cached.view_mip;
        }
        if (cached.view_slice > 0) {
            desc.view_info.range.base.layer = cached.view_slice;
        }
        // spartanport: cached images must also bound descriptor mip and layer ranges.
        ClampViewRange(desc, image);
        return cached.image_id;
    }

    ImageIds image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        auto& cache_image = slot_images[cache_id];
        if (cache_image.info.guest_address != info.guest_address) {
            continue;
        }
        if (cache_image.info.guest_size != info.guest_size) {
            continue;
        }
        if (cache_image.info.size != info.size) {
            continue;
        }
        if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
            (cache_image.info.type != info.type && info.size != Extent3D{1, 1, 1})) {
            continue;
        }
        if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
            continue;
        }
        image_id = cache_id;
    }
    // SPARTAN_NATIVE_ALIAS=1: a request that a taller image at its address can serve with a
    // partial height view takes that image even when its own shorter one exists, so the two stop
    // copying into each other (e.g. a compute pass writes R8G8B8A8Uint 1920x272 into the frame
    // sampled as R8G8B8A8Unorm 1920x480). The shorter image is left unused.
    static const bool prefer_tall = [] {
        const char* value = spartanport_native_switch("SPARTAN_NATIVE_ALIAS", "1");
        return value && value[0] == '1';
    }();
    if (prefer_tall && image_id && !exact_fmt) {
        for (const auto& cache_id : image_ids) {
            const auto& tall = slot_images[cache_id].info;
            if (tall.size.height > slot_images[image_id].info.size.height &&
                PartialHeightView(info, tall, desc.type, desc.needs_native)) {
                image_id = cache_id;
            }
        }
    }

    // spartanport (SPARTAN_PERF_DIAG): what was cached here, read before overlap resolution may free it.
    const bool diag = Vulkan::WaitDiagnostics::Enabled();
    CreateStat created{info.guest_address, info.size.width, info.size.height, 1, info.pixel_format,
                       desc.type, image_ids.empty() ? "nothing cached" : "overlap unresolved"};
    if (diag && !image_id && !image_ids.empty()) {
        const auto same = std::ranges::find_if(image_ids, [&](ImageId id) {
            return slot_images[id].info.guest_address == info.guest_address;
        });
        const auto& prev = slot_images[same != image_ids.end() ? *same : image_ids.front()].info;
        created.prev_address = prev.guest_address;
        created.prev_width = prev.size.width;
        created.prev_height = prev.size.height;
        created.prev_format = prev.pixel_format;
        created.overlaps = static_cast<u32>(image_ids.size());
        created.prev_pitch = prev.pitch;
        created.prev_tile = static_cast<u32>(prev.tile_mode);
    }
    created.pitch = info.pitch;
    created.needs_native = desc.needs_native;
    created.tile = static_cast<u32>(info.tile_mode);

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            const auto& merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id, desc.needs_native);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
            created.reason = "exact format";
        } else if (!image_resolved.info.resources.Contains(info.resources)) {
            // spartanport: reject images missing mips or layers before creating an invalid view.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
            created.reason = "fewer resources";
        }
    }
    // Create and register a new image
    if (!image_id) {
        image_id = slot_images.insert(instance, runtime, slot_image_views, info);
        RegisterImage(image_id);
        if (diag) {
            ++images_created;
            const auto same = [&](const CreateStat& s) {
                return s.address == created.address && s.width == created.width &&
                       s.height == created.height && s.format == created.format &&
                       s.binding == created.binding;
            };
            auto slot = std::ranges::find_if(create_stats, same);
            if (slot != create_stats.end()) {
                created.count = slot->count + 1;
            } else {
                // A free slot, else the least seen one.
                slot = std::ranges::min_element(create_stats, {}, &CreateStat::count);
            }
            *slot = created;
        }
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    // spartanport: overlap offsets can leave the view past the resolved image.
    ClampViewRange(desc, image);

    cached = FindImageCacheEntry{
        .address = info.guest_address,
        .size = info.guest_size,
        .extent = info.size,
        .format = info.pixel_format,
        .type = info.type,
        .exact_fmt = exact_fmt,
        .binding = desc.type,
        .needs_native = desc.needs_native,
        .levels = info.resources.levels,
        .layers = info.resources.layers,
        .generation = registry_generation.load(std::memory_order_relaxed),
        .image_id = image_id,
        .view_mip = view_mip,
        .view_slice = view_slice,
    };
    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    // spartanport: exact-address candidates all occur in the first page of the range.
    ForEachImageWithAddress(address, [&](ImageId image_id, Image& image) {
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc, ViewMemo* memo,
                                     bool refresh) {
    Image& image = slot_images[image_id];
    if (desc.type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    if (refresh) {
        UpdateImage(image_id);
    }
    if (SpartanStats::enabled) {
        const char* use = desc.type == BindingType::Storage ? "storage image" : "sampled image";
        NoteReadbackTouch(image.info.guest_address, image.info.guest_size, use, "texture binding", 0,
                          &image);
    }
    if (desc.type == BindingType::Storage) {
        PublishAliasWrite(image_id);
    }
    if (memo && !SpartanToggle::Disabled(SpartanToggle::TextureViewMemo)) {
        if (memo->image_id == image_id && memo->backing == image.backing && memo->view_id) {
            return slot_image_views[memo->view_id];
        }
        ImageView& view = image.FindView(desc.view_info);
        const auto& ids = image.backing->image_view_ids;
        const u32 last = image.backing->last_view;
        memo->image_id = image_id;
        memo->backing = image.backing;
        memo->view_id = last < ids.size() && &slot_image_views[ids[last]] == &view ? ids[last]
                                                                                    : ids.back();
        return view;
    }
    return image.FindView(desc.view_info);
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    }
    if (!image.usage.render_target) {
        image.Unsteady(); // held images are no targets (HoldSteady)
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);
    if (SpartanStats::enabled) {
        NoteReadbackTouch(image.info.guest_address, image.info.guest_size, "render target",
                          "target binding", 0, &image);
    }
    PublishAliasWrite(image_id);

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        surface_metas.emplace(desc.info.meta_info.cmask_addr,
                              MetaDataInfo{.type = MetaType::CMask});
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        surface_metas.emplace(desc.info.meta_info.fmask_addr,
                              MetaDataInfo{.type = MetaType::FMask});
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    if (!image.usage.depth_target) {
        image.Unsteady(); // held images are no targets (HoldSteady)
    }
    image.usage.depth_target = 1u;
    UpdateImage(image_id);
    if (SpartanStats::enabled) {
        NoteReadbackTouch(image.info.guest_address, image.info.guest_size, "depth target",
                          "target binding", 0, &image);
    }

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        surface_metas.emplace(desc.info.meta_info.htile_addr,
                              MetaDataInfo{.type = MetaType::HTile,
                                           .clear_mask = image.info.meta_info.htile_clear_mask});
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    // If there is a stencil attachment, link depth and stencil.
    if (desc.info.stencil_addr != 0) {
        ImageId stencil_id{};
        ForEachImageInRegion(desc.info.stencil_addr, desc.info.stencil_size,
                             [&](ImageId image_id, Image& image) {
                                 if (image.info.guest_address == desc.info.stencil_addr) {
                                     stencil_id = image_id;
                                 }
                             });
        if (!stencil_id) {
            ImageInfo info{};
            info.guest_address = desc.info.stencil_addr;
            info.guest_size = desc.info.stencil_size;
            info.size = desc.info.size;
            stencil_id = slot_images.insert(instance, runtime, slot_image_views, info);
            RegisterImage(stencil_id);
        }
        Image& stencil_image = slot_images[stencil_id];
        TouchImage(stencil_image);
        // spartanport: reacquire the depth image after a possible stencil insertion.
        stencil_image.AssociateDepth(image_id, slot_images[image_id].image_uid);
    }

    // spartanport: return a view through the current slot after a possible stencil insertion.
    return slot_images[image_id].FindView(desc.view_info, false);
}

// A page neighbor of a small GPU-written image was written, and memory still holds the last copy
// published from this very image: its texels are newer than memory, nothing to upload. Without
// this the refresh waited for the GPU to publish the next copy and uploaded that back (the 1x1
// exposure, ~3 ms of the recording thread every few frames).
bool TextureCache::OwnCopyInMemory(const Image& image) {
    if (!deferred_readbacks || (image.flags & ImageFlagBits::Dirty) != ImageFlagBits::MaybeCpuDirty ||
        False(image.flags & ImageFlagBits::GpuModified) || image.info.guest_size > 64_KB) {
        return false;
    }
    std::scoped_lock lock{readback_mutex};
    const auto it = published_copies.find(image.info.guest_address);
    if (it == published_copies.end() || it->second.uid != image.image_uid ||
        it->second.size != image.info.guest_size ||
        !pending_readbacks.OnlyFrom(image.image_uid, image.info.guest_address, image.info.guest_size)) {
        return false;
    }
    const auto hash = MaybeDirtyHash(image);
    if (!hash || *hash != it->second.hash) {
        return false;
    }
    ++readbacks_own;
    return true;
}

void TextureCache::RefreshImage(Image& image) {
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.guest_samples > 1) {
        return;
    }
    if (OwnCopyInMemory(image)) {
        image.flags &= ~ImageFlagBits::MaybeCpuDirty;
        return;
    }
    ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                     ReadbackSource::ImageRefresh);
    SpartanStats::Timer timer{SpartanStats::t_refresh};

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
        False(image.flags & ImageFlagBits::CpuDirty)) {
        // spartanport: compare the whole small image, matching its pre-write reference.
        const auto hash = MaybeDirtyHash(image);
        // spartanport: unchanged guest bytes cannot rule out pending GPU buffer writes.
        if (hash && image.hash == *hash && False(image.flags & ImageFlagBits::GpuDirty)) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
        image.hash = hash.value_or(0);
    }

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);

    SpartanStats::image_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = 0; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // spartanport: record a reference on uploads that may later hold GPU-written texels.
        // Hash only fully mapped mips, matching the sparse upload's treatment of missing pages.
        // A GPU-dirty upload comes from the buffer and its guest pages may be read-protected
        // (MaybeDirtyHash): drop the reference instead of reading them.
        const u8* mip_addr = std::bit_cast<const u8*>(image.info.guest_address) + mip_offset;
        if (is_gpu_dirty) {
            image.mip_hashes[m] = 0;
        }
        const bool track =
            !is_gpu_dirty &&
            (is_gpu_modified || mip_size <= 64_KB || image.usage.storage ||
             image.usage.render_target || image.usage.depth_target) &&
            Core::Memory::Instance()->ClampRangeSize(VAddr(mip_addr), mip_size) == mip_size;
        if (track) {
            const u64 mip_hash = XXH3_64bits(mip_addr, mip_size);
            if (is_gpu_modified && image.mip_hashes[m] == mip_hash) {
                continue;
            }
            image.mip_hashes[m] = mip_hash;
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    scheduler.EndRendering();

    const auto [in_buffer, in_offset] =
        buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    const auto [buffer, offset] = tile_manager.DetileImage(in_buffer, in_offset, image.info);
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    runtime.UploadImage(&image, buffer, image_copies);
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth, float extra_lod_bias) {
    // spartanport: Options > Graphics > Texture Quality reads filtered, mipmapped textures some
    // mip levels smaller (the anisotropy override's filter: not point lookups, unmipmapped render
    // targets or depth compares). Part of the key below, so a change makes new samplers: live.
    // Not while the upgrade menu is open (the game's inPowerUpMenu script global): its red orb
    // medallion smears at the low steps. The flag is written by the game thread; read it fresh.
    const auto& spartan = SpartanSettings::Get();
    const volatile int32_t* power_up_menu = spartan.power_up_menu_global.load();
    const bool in_power_up_menu = power_up_menu && *power_up_menu != 0;
    if (!is_depth && !in_power_up_menu && sampler.xy_min_filter != AmdGpu::Filter::Point &&
        sampler.mip_filter != AmdGpu::MipFilter::None) {
        extra_lod_bias += SpartanSettings::TextureLodBias(spartan.texture_quality.load());
    }
    // Compare and plain uses of one S# need separate samplers; so do extra LOD biases.
    const u64 hash = HashCombine(HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth),
                                 u64(std::bit_cast<u32>(extra_lod_bias)));

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] = samplers.try_emplace(hash, instance, sampler, border_color_base,
                                                        is_depth, extra_lod_bias);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }

    return it->second.Handle();
}

u64 TextureCache::SamplerEpoch() const noexcept {
    // What GetSampler reads besides its arguments, as it reads it, and the evictions.
    const auto& spartan = SpartanSettings::Get();
    const volatile int32_t* power_up_menu = spartan.power_up_menu_global.load();
    const bool in_power_up_menu = power_up_menu && *power_up_menu != 0;
    return sampler_evictions.load(std::memory_order_relaxed) << 32 |
           u64(u32(spartan.texture_quality.load())) << 1 | u64(in_power_up_menu);
}

void TextureCache::RegisterImage(ImageId image_id) {
    SpartanStats::images_registered.fetch_add(1, std::memory_order_relaxed);
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_generation;
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    image.lru_touched_tick = gc_tick;

    AliasState* state{};
    u32 aliases{};
    bool inserted{};
    ForEachAlias(image, [&](ImageId candidate_id, Image& candidate) {
        if (!state) {
            auto result = alias_states.try_emplace(image.info.guest_address);
            state = std::addressof(result.first.value());
            inserted = result.second;
        }
        ++aliases;
        candidate.flags |= ImageFlagBits::Aliased;
        if (!IsLiveImage(state->backing, state->backing_uid) ||
            slot_images[state->backing].alias_generation < candidate.alias_generation) {
            state->backing = candidate_id, state->backing_uid = candidate.image_uid;
        }
    });
    if (state) {
        image.flags |= ImageFlagBits::Aliased;
        state->members = inserted ? aliases + 1 : state->members + 1;
    }

    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_generation;
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers<1>(image_begin, image.info.guest_size);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers<1>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers<1>(addr, size);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers<false>(addr, size);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    // spartanport: on a two-page image, unprotecting the first boundary page lets later CPU
    // writes there in without a fault, and untracking the other page marks it maybe-dirty;
    // record the reference while every byte of the clean image is watched.
    if (FullyTracked(image) && False(image.flags & ImageFlagBits::Dirty) &&
        tracker.GetNextPageAddr(image.info.guest_address) ==
            tracker.GetPageAddr(image.info.guest_address + image.info.guest_size)) {
        image.hash = MaybeDirtyHash(image).value_or(0);
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(image_begin, size);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    // spartanport: on a two-page image, unprotecting the first boundary page lets later CPU
    // writes there in without a fault, and untracking the other page marks it maybe-dirty;
    // record the reference while every byte of the clean image is watched.
    if (FullyTracked(image) && False(image.flags & ImageFlagBits::Dirty) &&
        tracker.GetNextPageAddr(image.info.guest_address) ==
            tracker.GetPageAddr(image.info.guest_address + image.info.guest_size)) {
        image.hash = MaybeDirtyHash(image).value_or(0);
    }
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(addr, size);
}

void TextureCache::GarbageCollectImages() {
    SpartanStats::Timer gc_timer{SpartanStats::t_gc};
    if (instance.CanReportMemoryUsage()) {
        total_used_memory = instance.GetDeviceMemoryUsage();
        // spartanport: on integrated GPUs (Steam Deck) the usage covers system-memory heaps holding
        // much more than images (buffers backing guest memory), and the startup budget left
        // ~1 GB after its 8 GB system reserve: usage stayed above the critical mark, so the
        // collector evicted images used two or three frames ago on every submission and wrote
        // GPU-written ones back. Compare with the driver's current budget instead.
        // SPARTAN_GC_BUDGET_MB=N: this rule with a fixed budget on any GPU (tests on a desktop).
        static const u64 forced_budget = [] {
            const char* env = std::getenv("SPARTAN_GC_BUDGET_MB");
            return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
        }();
        if (instance.IsIntegrated() || forced_budget) {
            const u64 budget = forced_budget ? forced_budget : instance.GetDeviceMemoryBudgetNow();
            if (budget != 0) {
                trigger_gc_memory = budget / 10 * 7;
                pressure_gc_memory = budget / 100 * 85;
                critical_gc_memory = budget / 100 * 95;
            }
        }
        // spartanport: the heaps every 30 s, to follow memory use over a session in the log.
        const auto now = std::chrono::steady_clock::now();
        if (now - heap_report_time >= std::chrono::seconds(30)) {
            heap_report_time = now;
            std::printf("Memory: GPU usage %llu MiB (GC at %llu/%llu/%llu MiB); heaps:%s\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(trigger_gc_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        instance.HeapUsageText().c_str());
        }
    }
    if (total_used_memory < trigger_gc_memory) {
        return;
    }
    std::scoped_lock lock{mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;
    // spartanport: bound work even when most old images cannot be evicted.
    u32 visited = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_memory >= pressure_gc_memory;
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory;
        ticks_to_destroy = aggresive ? 16 : pressured ? 80 : 160;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 80 : pressured ? 30 : 10;
        // spartanport: each pass has its own visit limit and kept-image report.
        visited = 0;
        gc_kept = gc_kept_bytes = 0;
    };
    const auto clean_up = [&](ImageId image_id) {
        // spartanport: stop at the deletion budget or the visit limit.
        if (num_deletions == 0 || ++visited > (aggresive ? 512 : 256)) {
            return true;
        }
        auto& image = slot_images[image_id];
        // Sets that hold it touch it only every SteadyTicks: it may be in use.
        if (image.steady && gc_tick - image.lru_touched_tick < SteadyTicks) {
            return false;
        }
        ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                         ReadbackSource::CacheCleanup);
        const bool download = image.SafeToDownload();
        // spartanport: a neighboring CPU write can leave the only valid contents on the GPU.
        // GPU-dirty images are not kept; their data is in the buffer cache.
        // Keep unresolved images below critical; test usage so the first pass can free them too.
        const bool gpu_contents_unresolved =
            True(image.flags & ImageFlagBits::GpuModified) && !download &&
            False(image.flags & ImageFlagBits::GpuDirty) &&
            False(image.flags & ImageFlagBits::CpuDirty) && total_used_memory < critical_gc_memory;
        if (download || gpu_contents_unresolved) {
            // spartanport: GPU-written images stay, reported and moved behind evictable entries.
            // Writing a linear one back before evicting it corrupted textures across the game
            // under memory pressure (#1059: reproduced with a 1500 MiB budget, gone when kept).
            ++gc_kept;
            gc_kept_bytes += image.info.guest_size;
            lru_cache.Touch(image.lru_id, gc_tick);
            return false;
        }
        // spartanport: only actual evictions spend the deletion budget.
        --num_deletions;
        ++gc_evictions;
        FreeImage(image_id);
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return false;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
    // spartanport: evictions under memory pressure, at most every 5 s (SPARTAN_FRAME_STATS or not).
    if (pressured) {
        const auto now = std::chrono::steady_clock::now();
        if (now - gc_report_time >= std::chrono::seconds(5)) {
            // spartanport: expose tiled or unresolved images that the latest pass cannot evict.
            std::printf("Texture cache: memory pressure, %llu of %llu MiB (critical %llu): "
                        "%llu images evicted since the last report; "
                        "%llu old GPU-written images kept (%llu MiB)\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        (unsigned long long)gc_evictions,
                        (unsigned long long)gc_kept, (unsigned long long)(gc_kept_bytes >> 20));
            gc_report_time = now;
            gc_evictions = 0;
        }
    }
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 16 : pressured ? 80 : 160;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 80 : pressured ? 30 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        // spartanport: keep evicted samplers alive until the GPU completes their recorded work.
        auto& sampler = samplers.at(hash);
        const size_t lru_id = sampler.lru_id;
        scheduler.DeferOperation([retired = std::move(sampler)] { (void)retired; });
        samplers.erase(hash);
        sampler_lru_cache.Free(lru_id);
        sampler_evictions.fetch_add(1, std::memory_order_relaxed); // handles kept by callers are stale
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::RunGarbageCollector() {
    SCOPE_EXIT {
        ++gc_tick;
    };
    {
        std::scoped_lock lock{mutex};
        ApplyBackingWrites();
    }

    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    if (image.lru_touched_tick == gc_tick) {
        return;
    }
    image.lru_touched_tick = gc_tick;
    lru_cache.Touch(image.lru_id, gc_tick);
}

u64 TextureCache::EmergencyEvict(u64 bytes_needed) {
    std::scoped_lock lock{mutex};
    ApplyBackingWrites();
    u64 bytes_freed = 0;
    std::vector<ImageId> to_free;

    lru_cache.ForEachItemBelow(gc_tick, [&](ImageId image_id) {
        auto& image = slot_images[image_id];
        const bool download = image.SafeToDownload();
        const bool gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
        if (download || gpu_modified) {
            return false;
        }
        to_free.push_back(image_id);
        bytes_freed += image.info.guest_size;
        return bytes_freed >= bytes_needed;
    });

    for (const ImageId id : to_free) {
        FreeImage(id);
    }
    return bytes_freed;
}

void TextureCache::DeleteImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    // spartanport: only this image's bytes. FreeImage resolved its own copies; with ExactReadbackWaits,
    // copies of neighbors that only share a page are still pending and must reach RAM.
    CancelReadbacks(image.info.guest_address, image.info.guest_size, true);
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    const auto alias_it = True(image.flags & ImageFlagBits::Aliased)
                              ? alias_states.find(image.info.guest_address)
                              : alias_states.end();
    if (alias_it != alias_states.end()) {
        AliasState& state = alias_it.value();
        // ponytail: no copy here (DeleteImage also runs on guest threads through UnmapMemory,
        // which must not record commands); the aliases then re-read guest memory.
        if ((state.writer == image_id && state.writer_uid == image.image_uid) ||
            (state.backing == image_id && state.backing_uid == image.image_uid)) {
            state.ResetAuthority();
        }
        if (state.members <= 2) {
            ForEachAlias(image, [](ImageId, Image& candidate) {
                candidate.flags &= ~ImageFlagBits::Aliased;
            });
            alias_states.erase(alias_it);
        } else {
            --state.members;
        }
    }

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    scheduler.DeferOperation([this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
    });
}

} // namespace VideoCore
