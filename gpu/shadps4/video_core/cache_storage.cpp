// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/polyfill_thread.h"
#include "common/thread.h"
#include "core/emulator_settings.h"

#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"

#include <miniz.h>
#include <xxhash.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <condition_variable>
#include <cstring>
// spartanport: callbacks report write exceptions instead of hiding them in unused futures.
#include <exception>
#include <functional>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace {

// spartanport: one mutex guards queued and active writes, avoiding a racing request count.
std::condition_variable_any request_cv{};
std::condition_variable idle_cv{};
std::queue<std::function<void()>> req_queue{};
bool io_busy{};
std::mutex m_request{};

mz_zip_archive zip_ar{};
bool ar_is_read_only{true};

// spartanport: shader metas and binaries are read from one pack file instead of one file each.
// An antivirus inspects every file the first time it is opened after a signature update (~3.5 ms
// a file, ~10 ms beside the prefetch threads), and the GPU thread opened two per permutation.
// shaders.pidx lists name, offset, size and hash per record; the newest record of a name wins.
// Metas are also kept as loose files, never read while playing: the launcher's shader export
// takes them, dated by when each was recorded.
struct PackEntry {
    u64 offset;
    u32 size;
    u64 hash;
};
std::shared_mutex pack_mutex;  // pack_index, pack_reader
std::mutex pack_write_mutex;   // pack_writer, index_writer, pack_path
std::unordered_map<std::string, PackEntry> pack_index;
std::atomic<bool> pack_ready{};
std::filesystem::path pack_path, index_path;
Common::FS::IOFile pack_writer, index_writer;
#ifdef _WIN32
HANDLE pack_reader = INVALID_HANDLE_VALUE;
#else
int pack_reader = -1;
#endif

bool Packed(Storage::BlobType type) {
    return (type == Storage::BlobType::ShaderMeta || type == Storage::BlobType::ShaderBinary) &&
           pack_ready && !EmulatorSettings.IsPipelineCacheArchived();
}

bool ReadAt(u64 offset, void* data, u32 size) {
#ifdef _WIN32
    OVERLAPPED at{};
    at.Offset = DWORD(offset);
    at.OffsetHigh = DWORD(offset >> 32);
    DWORD read = 0;
    return ReadFile(pack_reader, data, size, &read, &at) && read == size;
#else
    return pread(pack_reader, data, size, off_t(offset)) == ssize_t(size);
#endif
}

void ClosePack() {
    pack_ready = false;
    pack_index.clear();
    pack_writer.Close();
    index_writer.Close();
#ifdef _WIN32
    if (pack_reader != INVALID_HANDLE_VALUE) {
        CloseHandle(pack_reader);
        pack_reader = INVALID_HANDLE_VALUE;
    }
#else
    if (pack_reader >= 0) {
        close(pack_reader);
        pack_reader = -1;
    }
#endif
}

// Both locks held. Without a usable pack every blob stays a loose file, as before.
void OpenPack(const std::filesystem::path& dir) {
    using namespace Common::FS;
    pack_path = dir / "shaders.pack";
    index_path = dir / "shaders.pidx";
    pack_writer.Open(pack_path, FileAccessMode::Append, FileType::BinaryFile,
                     FileShareFlag::ShareReadWrite);
    if (!pack_writer.IsOpen()) {
        return;
    }
#ifdef _WIN32
    pack_reader = CreateFileW(pack_path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (pack_reader == INVALID_HANDLE_VALUE) {
        ClosePack();
        return;
    }
#else
    pack_reader = open(pack_path.c_str(), O_RDONLY);
    if (pack_reader < 0) {
        ClosePack();
        return;
    }
#endif
    std::error_code error;
    const u64 pack_size = std::filesystem::file_size(pack_path, error);
    std::vector<u8> bytes;
    if (std::error_code missing; std::filesystem::exists(index_path, missing)) {
        const IOFile file{index_path, FileAccessMode::Read};
        bytes.resize(file.IsOpen() ? file.GetSize() : 0);
        bytes.resize(file.IsOpen() ? file.ReadSpan<u8>(bytes) : 0);
    }
    // A game that ended mid-write leaves a partial last entry: cut it so the next appends parse.
    size_t pos = 0;
    while (pos + 2 <= bytes.size()) {
        u16 name_size;
        std::memcpy(&name_size, &bytes[pos], 2);
        const size_t end = pos + 2 + name_size + sizeof(PackEntry::offset) +
                           sizeof(PackEntry::size) + sizeof(PackEntry::hash);
        if (end > bytes.size()) {
            break;
        }
        std::string name(reinterpret_cast<const char*>(&bytes[pos + 2]), name_size);
        PackEntry entry;
        const u8* field = &bytes[pos + 2 + name_size];
        std::memcpy(&entry.offset, field, 8);
        std::memcpy(&entry.size, field + 8, 4);
        std::memcpy(&entry.hash, field + 12, 8);
        if (!error && entry.offset + entry.size <= pack_size) {
            pack_index[std::move(name)] = entry;
        }
        pos = end;
    }
    if (pos != bytes.size()) {
        std::filesystem::resize_file(index_path, pos, error);
    }
    index_writer.Open(index_path, FileAccessMode::Append, FileType::BinaryFile,
                      FileShareFlag::ShareReadWrite);
    if (!index_writer.IsOpen() || error) {
        ClosePack();
        return;
    }
    pack_ready = true;
}

// IO thread. The record is readable (in the index) only once both files have it.
bool AppendToPack(const std::string& key, const void* data, size_t size) {
    std::scoped_lock write_lock{pack_write_mutex};
    if (!pack_ready || size > UINT32_MAX || key.size() > UINT16_MAX) {
        return false;
    }
    std::error_code error;
    const u64 offset = std::filesystem::file_size(pack_path, error);
    if (error || pack_writer.WriteRaw<u8>(data, size) != size || !pack_writer.Flush()) {
        return false;
    }
    const PackEntry entry{offset, u32(size), XXH3_64bits(data, size)};
    std::vector<u8> record(2 + key.size() + 20);
    const u16 name_size = u16(key.size());
    std::memcpy(record.data(), &name_size, 2);
    std::memcpy(record.data() + 2, key.data(), key.size());
    u8* field = record.data() + 2 + key.size();
    std::memcpy(field, &entry.offset, 8);
    std::memcpy(field + 8, &entry.size, 4);
    std::memcpy(field + 12, &entry.hash, 8);
    if (index_writer.WriteRaw<u8>(record.data(), record.size()) != record.size() ||
        !index_writer.Flush()) {
        return false;
    }
    std::unique_lock lock{pack_mutex};
    pack_index[key] = entry;
    return true;
}

// Any thread: whether `v` now holds the blob of `key` from the pack. A damaged record leaves the
// index, so the blob is read from a loose file if there is one, or compiled and saved again.
template <typename T>
bool LoadFromPack(const std::string& key, std::vector<T>& v) {
    PackEntry entry;
    {
        std::shared_lock lock{pack_mutex};
        const auto found = pack_index.find(key);
        if (found == pack_index.end()) {
            return false;
        }
        entry = found->second;
        if (entry.size % sizeof(T) == 0) {
            v.resize(entry.size / sizeof(T));
            if (ReadAt(entry.offset, v.data(), entry.size) &&
                XXH3_64bits(v.data(), entry.size) == entry.hash) {
                return true;
            }
        }
    }
    v.clear();
    std::unique_lock lock{pack_mutex};
    if (const auto found = pack_index.find(key);
        found != pack_index.end() && found->second.offset == entry.offset) {
        pack_index.erase(found);
    }
    return false;
}

bool InPack(const std::string& key) {
    std::shared_lock lock{pack_mutex};
    return pack_index.contains(key);
}

} // namespace

namespace Storage {

void ProcessIO(const std::stop_token& stoken) {
    Common::SetCurrentThreadName("shadPS4:PipelineCacheIO");

    // spartanport: a stop drains accepted writes; idle includes the callback currently running.
    for (;;) {
        std::function<void()> request;
        {
            std::unique_lock lk{m_request};
            io_busy = false;
            idle_cv.notify_all();
            Common::CondvarWait(request_cv, lk, stoken, [&] { return !req_queue.empty(); });
            if (req_queue.empty()) {
                return;
            }
            request = std::move(req_queue.front());
            req_queue.pop();
            io_busy = true;
        }
        try {
            request();
        } catch (const std::exception& e) {
            LOG_ERROR(Render, "Cache write failed: {}", e.what());
        }
    }
}

constexpr std::string GetBlobFileExtension(BlobType type) {
    switch (type) {
    case BlobType::ShaderMeta: {
        return "meta";
    }
    case BlobType::ShaderBinary: {
        return "spv";
    }
    case BlobType::PipelineKey: {
        return "key";
    }
    case BlobType::ShaderProfile: {
        return "bin";
    }
    default:
        UNREACHABLE();
    }
}

void DataBase::Open() {
    if (opened) {
        return;
    }

    const auto& game_info = Common::ElfInfo::Instance();

    using namespace Common::FS;
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_zero_struct(&zip_ar);

        cache_path = GetUserPath(PathType::CacheDir) /
                     std::filesystem::path{game_info.GameSerial()}.replace_extension(".zip");

        if (!mz_zip_reader_init_file(&zip_ar, cache_path.string().c_str(),
                                     MZ_ZIP_FLAG_READ_ALLOW_WRITING) ||
            !mz_zip_validate_archive(&zip_ar, 0)) {
            LOG_INFO(Render, "Cache archive {} is not found or archive is corrupted",
                     cache_path.string().c_str());
            mz_zip_reader_end(&zip_ar);
            mz_zip_writer_init_file(&zip_ar, cache_path.string().c_str(), 0);
        }
    } else {
        cache_path = GetUserPath(PathType::CacheDir) / game_info.GameSerial();
        // spartanport: disable caching on directory errors so startup does not throw.
        std::error_code error;
        std::filesystem::create_directories(cache_path, error);
        if (error) {
            LOG_WARNING(Render, "Shader cache unavailable at {}: {}", cache_path.string(),
                        error.message());
            return;
        }
        std::scoped_lock lock{pack_write_mutex, pack_mutex};
        OpenPack(cache_path);
    }

    io_worker = std::jthread{ProcessIO};
    opened = true;
}

void DataBase::Close() {
    if (!IsOpened()) {
        return;
    }

    io_worker.request_stop();
    io_worker.join();

    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_writer_finalize_archive(&zip_ar);
        mz_zip_writer_end(&zip_ar);
    }
    {
        std::scoped_lock lock{pack_write_mutex, pack_mutex};
        ClosePack();
    }

    opened = false;
    LOG_INFO(Render, "Cache dumped");
}

// spartanport: bound exit waits without joining a worker that may be blocked on disk IO.
bool DataBase::Flush(std::chrono::milliseconds timeout) {
    if (!IsOpened()) {
        return true;
    }
    std::unique_lock lk{m_request};
    return idle_cv.wait_for(lk, timeout, [] { return req_queue.empty() && !io_busy; });
}

bool DataBase::Flush(std::chrono::milliseconds timeout,
                     const std::function<bool(u32 done, u32 total)>& progress) {
    if (!IsOpened()) {
        return true;
    }
    if (!progress) {
        return Flush(timeout);
    }
    std::unique_lock lk{m_request};
    const size_t initial_queued = req_queue.size() + (io_busy ? 1 : 0);
    if (initial_queued == 0) {
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!req_queue.empty() || io_busy) {
        idle_cv.wait_for(lk, std::chrono::milliseconds(33),
                         [] { return req_queue.empty() && !io_busy; });
        const size_t remaining = req_queue.size() + (io_busy ? 1 : 0);
        const size_t done = initial_queued > remaining ? initial_queued - remaining : 0;
        lk.unlock();
        const bool keep_going = progress(u32(done), u32(initial_queued));
        lk.lock();
        if (!keep_going) {
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return req_queue.empty() && !io_busy;
        }
    }
    return true;
}

template <typename T>
bool WriteVector(const BlobType type, std::filesystem::path&& path_, std::vector<T>&& v) {
    {
        // spartanport: move the payload into the queue to avoid copying it on the GPU thread.
        std::function<void()> request = [type, path_ = std::move(path_), v = std::move(v)]() {
            auto path{path_};
            path.replace_extension(GetBlobFileExtension(type));
            if (EmulatorSettings.IsPipelineCacheArchived()) {
                ASSERT_MSG(!ar_is_read_only,
                           "The archive is read-only. Did you forget to call `FinishPreload`?");
                if (!mz_zip_writer_add_mem(&zip_ar, path.string().c_str(), v.data(),
                                           v.size() * sizeof(T), MZ_BEST_COMPRESSION)) {
                    LOG_ERROR(Render, "Failed to add {} to the archive", path.string().c_str());
                }
            } else {
                // spartanport: write beside and rename into place, so a game that ends during the
                // write (an exit flush may time out) never leaves a truncated blob that
                // the next start would load.
                using namespace Common::FS;
                auto temp{path};
                temp += ".tmp";
                {
                    const auto file = IOFile{temp, FileAccessMode::Create};
                    if (!file.IsOpen() || file.Write(v) != v.size()) {
                        return;
                    }
                }
                std::error_code error;
                std::filesystem::rename(temp, path, error);
            }
        };
        std::scoped_lock lock{m_request};
        req_queue.emplace(std::move(request));
    }

    // spartanport: queue insertion and the worker predicate now share m_request.
    request_cv.notify_one();
    return true;
}

template <typename T>
void LoadVector(BlobType type, std::filesystem::path& path, std::vector<T>& v) {
    using namespace Common::FS;
    path.replace_extension(GetBlobFileExtension(type));
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        int index{-1};
        index = mz_zip_reader_locate_file(&zip_ar, path.string().c_str(), nullptr, 0);
        if (index < 0) {
            LOG_WARNING(Render, "File {} is not found in the archive", path.string().c_str());
            return;
        }
        mz_zip_archive_file_stat stat{};
        mz_zip_reader_file_stat(&zip_ar, index, &stat);
        v.resize(stat.m_uncomp_size / sizeof(T));
        mz_zip_reader_extract_to_mem(&zip_ar, index, v.data(), stat.m_uncomp_size, 0);
    } else {
        // spartanport: clear failed loads so partial words and short reads remain cache misses.
        v.clear();
        const auto file = IOFile{path, FileAccessMode::Read};
        if (!file.IsOpen()) {
            return;
        }
        const auto bytes = file.GetSize();
        if (bytes % sizeof(T) != 0) {
            return;
        }
        v.resize(bytes / sizeof(T));
        if (file.Read(v) != v.size()) {
            v.clear();
            return;
        }
    }
}

// spartanport: queues `data` into the pack; a loose binary of the name (an older build's, or the
// one just read) goes once the pack holds the blob. `keep_newer`: a blob already packed stays.
template <typename T>
bool QueuePack(BlobType type, const std::filesystem::path& dir, const std::string& name,
               std::vector<T>&& data, bool keep_newer) {
    std::function<void()> request = [type, dir, name, data = std::move(data), keep_newer] {
        const auto key = name + "." + GetBlobFileExtension(type);
        if (((keep_newer && InPack(key)) || AppendToPack(key, data.data(), data.size() * sizeof(T))) &&
            type == BlobType::ShaderBinary) {
            std::error_code error;
            std::filesystem::remove(dir / key, error);
        }
    };
    {
        std::scoped_lock lock{m_request};
        req_queue.emplace(std::move(request));
    }
    request_cv.notify_one();
    return true;
}

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u8>&& data) {
    if (!opened) {
        return false;
    }
    if (Packed(type)) {
        QueuePack(type, cache_path, name, std::vector<u8>(data), false);
        if (type == BlobType::ShaderBinary) {
            return true;
        }
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u32>&& data) {
    if (!opened) {
        return false;
    }
    if (Packed(type)) {
        return QueuePack(type, cache_path, name, std::move(data), false);
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

template <typename T>
void LoadBlob(BlobType type, const std::filesystem::path& dir, const std::string& name,
              std::vector<T>& data) {
    if (Packed(type)) {
        if (LoadFromPack(name + "." + GetBlobFileExtension(type), data)) {
            return;
        }
        auto path = dir / name;
        LoadVector(type, path, data);
        if (!data.empty()) {
            QueuePack(type, dir, name, std::vector<T>(data), true);
        }
        return;
    }
    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : dir / name;
    LoadVector(type, path, data);
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u8>& data) {
    if (!opened) {
        return;
    }
    LoadBlob(type, cache_path, name, data);
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u32>& data) {
    if (!opened) {
        return;
    }
    LoadBlob(type, cache_path, name, data);
}

void DataBase::Prefetch(BlobType type, const std::string& name) {
    if (!opened || EmulatorSettings.IsPipelineCacheArchived()) {
        return;
    }
    if (Packed(type)) {
        // Read once from its loose file, which moves it into the pack (PrefetchPack warms that).
        if (!InPack(name + "." + GetBlobFileExtension(type))) {
            std::vector<u8> data;
            LoadBlob(type, cache_path, name, data);
        }
        return;
    }

    auto path = cache_path / name;
    path.replace_extension(GetBlobFileExtension(type));
#ifdef _WIN32
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        char buf[4096];
        DWORD read_bytes = 0;
        while (ReadFile(h, buf, sizeof(buf), &read_bytes, nullptr) && read_bytes > 0) {}
        CloseHandle(h);
    }
#else
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd >= 0) {
#ifdef __linux__
        posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
#endif
        char buf[4096];
        while (read(fd, buf, sizeof(buf)) > 0) {}
        close(fd);
    }
#endif
}

void DataBase::PrefetchPack(const std::function<bool()>& stop) {
    if (!opened || !Packed(BlobType::ShaderBinary)) {
        return;
    }
    // One sequential pass puts the pack in the system's file cache before the GPU thread asks.
    const Common::FS::IOFile file{pack_path, Common::FS::FileAccessMode::Read,
                                  Common::FS::FileType::BinaryFile,
                                  Common::FS::FileShareFlag::ShareReadWrite};
    std::vector<u8> chunk(1 << 20);
    while (file.IsOpen() && !stop() && file.ReadSpan<u8>(chunk) == chunk.size()) {
    }
}

size_t DataBase::CountBlobs(BlobType type) {
    const auto& ext = GetBlobFileExtension(type);
    size_t count = 0;
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        const auto num_files = mz_zip_reader_get_num_files(&zip_ar);
        for (int index = 0; index < num_files; ++index) {
            std::array<char, MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE> file_name{};
            mz_zip_reader_get_filename(&zip_ar, index, file_name.data(), file_name.size());
            count += std::string{file_name.data()}.ends_with(ext);
        }
        return count;
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator{cache_path, error}) {
        count += entry.path().extension().string().ends_with(ext);
    }
    return count;
}

std::vector<std::string> DataBase::ListBlobs(BlobType type) {
    std::vector<std::string> names;
    if (!opened || EmulatorSettings.IsPipelineCacheArchived()) {
        return names;
    }
    const auto ext = "." + GetBlobFileExtension(type);
    std::unordered_set<std::string> packed;
    if (Packed(type)) {
        std::shared_lock lock{pack_mutex};
        for (const auto& [key, entry] : pack_index) {
            if (key.ends_with(ext)) {
                packed.insert(key.substr(0, key.size() - ext.size()));
            }
        }
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator{cache_path, error}) {
        if (entry.path().extension() == ext && !packed.contains(entry.path().stem().string())) {
            names.push_back(entry.path().stem().string());
        }
    }
    names.insert(names.end(), packed.begin(), packed.end());
    return names;
}

bool DataBase::ConcurrentReads() const {
    return !EmulatorSettings.IsPipelineCacheArchived();
}

void DataBase::ForEachBlob(BlobType type, const std::function<void(std::vector<u8>&& data)>& func,
                           const std::function<bool()>& stop) {
    const auto& ext = GetBlobFileExtension(type);
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        const auto num_files = mz_zip_reader_get_num_files(&zip_ar);
        for (int index = 0; index < num_files; ++index) {
            std::array<char, MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE> file_name{};
            file_name.fill(0);
            mz_zip_reader_get_filename(&zip_ar, index, file_name.data(), file_name.size());
            if (std::string{file_name.data()}.ends_with(ext)) {
                mz_zip_archive_file_stat stat{};
                mz_zip_reader_file_stat(&zip_ar, index, &stat);
                std::vector<u8> data(stat.m_uncomp_size);
                mz_zip_reader_extract_to_mem(&zip_ar, index, data.data(), data.size(), 0);
                func(std::move(data));
            }
        }
    } else {
        for (const auto& file_name : std::filesystem::directory_iterator{cache_path}) {
            if (stop && stop()) {
                return;
            }
            if (file_name.path().extension().string().ends_with(ext)) {
                using namespace Common::FS;
                const auto& file = IOFile{file_name, FileAccessMode::Read};
                if (file.IsOpen()) {
                    std::vector<u8> data(file.GetSize());
                    file.Read(data);
                    func(std::move(data));
                }
            }
        }
    }
}

void DataBase::Clear() {
    if (!opened || EmulatorSettings.IsPipelineCacheArchived()) {
        return;
    }
    std::scoped_lock lock{pack_write_mutex, pack_mutex};
    ClosePack();
    std::error_code ec;
    u64 removed = 0;
    for (const auto& entry : std::filesystem::directory_iterator(cache_path, ec)) {
        if (entry.is_regular_file(ec) && std::filesystem::remove(entry.path(), ec)) {
            ++removed;
        }
    }
    OpenPack(cache_path);
    LOG_WARNING(Render, "Pipeline cache cleared ({} files): it is rebuilt for this build", removed);
}

void DataBase::FinishPreload() {
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_writer_init_from_reader(&zip_ar, cache_path.string().c_str());
        ar_is_read_only = false;
    }
}

} // namespace Storage
