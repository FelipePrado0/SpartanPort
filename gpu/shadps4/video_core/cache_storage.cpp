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

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <condition_variable>
// spartanport: callbacks report write exceptions instead of hiding them in unused futures.
#include <exception>
#include <functional>
#include <mutex>
#include <queue>

namespace {

// spartanport: one mutex guards queued and active writes, avoiding a racing request count.
std::condition_variable_any request_cv{};
std::condition_variable idle_cv{};
std::queue<std::function<void()>> req_queue{};
bool io_busy{};
std::mutex m_request{};

mz_zip_archive zip_ar{};
bool ar_is_read_only{true};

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

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u8>&& data) {
    if (!opened) {
        return false;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u32>&& data) {
    if (!opened) {
        return false;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u8>& data) {
    if (!opened) {
        return;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return LoadVector(type, path, data);
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u32>& data) {
    if (!opened) {
        return;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return LoadVector(type, path, data);
}

void DataBase::Prefetch(BlobType type, const std::string& name) {
    if (!opened || EmulatorSettings.IsPipelineCacheArchived()) {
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
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator{cache_path, error}) {
        if (entry.path().extension() == ext) {
            names.push_back(entry.path().stem().string());
        }
    }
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
    std::error_code ec;
    u64 removed = 0;
    for (const auto& entry : std::filesystem::directory_iterator(cache_path, ec)) {
        if (entry.is_regular_file(ec) && std::filesystem::remove(entry.path(), ec)) {
            ++removed;
        }
    }
    LOG_WARNING(Render, "Pipeline cache cleared ({} files): it is rebuilt for this build", removed);
}

void DataBase::FinishPreload() {
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_writer_init_from_reader(&zip_ar, cache_path.string().c_str());
        ar_is_read_only = false;
    }
}

} // namespace Storage
