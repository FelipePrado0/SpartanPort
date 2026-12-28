// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_copy.h"
#include "spartanport_threads.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "spartanport_toggles.h"
#include "common/thread.h"

namespace SpartanCopy {

struct Batch {
    std::vector<Item> items;
    unsigned long long bytes = 0;
};

namespace {

thread_local bool in_copy_thread = false;
/// Yields while waiting for copies to finish (#209 CPU report).
std::atomic<unsigned long long> yields{0};

class Pool {
public:
    Pool() {
        // Copies are on the critical path (fences wait for them): normal priority, a quarter
        // of the hardware threads available to the process (Steam Deck 2).
        unsigned count = std::clamp(SpartanThreads::Available() / 4, 1u, 4u);
        if (const char* env = std::getenv("SPARTAN_COPY_THREADS")) {
            count = static_cast<unsigned>(std::clamp(std::atoi(env), 0, 16));
        }
        epochs.emplace_back();
        for (unsigned i = 0; i < count; ++i) {
            threads.emplace_back([this, i] { Loop(i); });
        }
    }
    ~Pool() {
        {
            std::scoped_lock lk{mutex};
            stop = true;
        }
        cv.notify_all();
        for (auto& thread : threads) {
            thread.join();
        }
    }

    bool Enabled() const {
        return !threads.empty();
    }

    void Async(std::function<void()> task) {
        {
            std::scoped_lock lk{mutex};
            const u64 epoch = epoch_base + epochs.size() - 1;
            ++epochs.back().pending;
            ++pending;
            async_tasks.push_back({std::move(task), epoch});
        }
        cv.notify_one();
    }

    void AfterCopies(std::function<void()> callback) {
        {
            std::unique_lock lk{mutex};
            if (epochs.size() > 1 || epochs.back().pending != 0 || draining) {
                // Runs once every copy issued so far is done, in order with earlier ones.
                epochs.back().callbacks.push_back(std::move(callback));
                epochs.emplace_back();
                return;
            }
        }
        callback();
    }

    void WaitAll() {
        // The waiting thread helps instead of only spinning.
        while (true) {
            Task task;
            {
                std::scoped_lock lk{mutex};
                if (pending == 0 && epochs.size() == 1 && !draining) {
                    return;
                }
                if (!async_tasks.empty()) {
                    task = std::move(async_tasks.front());
                    async_tasks.pop_front();
                }
            }
            if (task.run) {
                RunAsync(task);
            } else {
                yields.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::yield();
            }
        }
    }

    void Run(std::size_t count, const std::function<void(std::size_t)>& task) {
        auto job = std::make_shared<Job>();
        job->task = &task;
        job->count = count;
        {
            std::scoped_lock lk{mutex};
            current = job;
            ++generation;
        }
        cv.notify_all();
        Work(*job);
        // Workers only call the task for indices below count, all done before this returns.
        while (job->done.load(std::memory_order_acquire) < count) {
            yields.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::yield();
        }
        std::scoped_lock lk{mutex};
        if (current == job) {
            current.reset();
        }
    }

private:
    using u64 = unsigned long long;
    struct Task {
        std::function<void()> run;
        u64 epoch{};
    };
    /// Copies issued between two AfterCopies() calls, and the callbacks waiting for them.
    struct Epoch {
        std::size_t pending = 0;
        std::vector<std::function<void()>> callbacks;
    };
    struct Job {
        const std::function<void(std::size_t)>* task{};
        std::size_t count{};
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> done{0};
    };

    void RunAsync(Task& task) {
        const bool was = in_copy_thread;
        in_copy_thread = true;
        task.run();
        in_copy_thread = was;
        Complete(task.epoch);
    }

    /// Retires a task and runs the callbacks of epochs with nothing left, oldest first. One
    /// thread drains at a time so the callbacks keep their order.
    void Complete(u64 epoch) {
        std::unique_lock lk{mutex};
        --epochs[epoch - epoch_base].pending;
        --pending;
        if (draining) {
            return;
        }
        draining = true;
        while (true) {
            std::vector<std::function<void()>> ready;
            while (epochs.size() > 1 && epochs.front().pending == 0) {
                for (auto& callback : epochs.front().callbacks) {
                    ready.push_back(std::move(callback));
                }
                epochs.pop_front();
                ++epoch_base;
            }
            if (ready.empty()) {
                break;
            }
            lk.unlock();
            for (auto& callback : ready) {
                callback();
            }
            lk.lock();
        }
        draining = false;
    }

    static void Work(Job& job) {
        const bool was = in_copy_thread;
        in_copy_thread = true;
        for (std::size_t i; (i = job.next.fetch_add(1, std::memory_order_relaxed)) < job.count;) {
            (*job.task)(i);
            job.done.fetch_add(1, std::memory_order_release);
        }
        in_copy_thread = was;
    }

    void Loop(unsigned index) {
        Common::SetCurrentThreadName(("spartanport:Copy" + std::to_string(index)).c_str());
        u64 seen = 0;
        std::unique_lock lk{mutex};
        while (true) {
            cv.wait(lk, [&] {
                return stop || !async_tasks.empty() || (generation != seen && current);
            });
            if (stop) {
                return;
            }
            if (!async_tasks.empty()) {
                Task task = std::move(async_tasks.front());
                async_tasks.pop_front();
                lk.unlock();
                RunAsync(task);
                lk.lock();
                continue;
            }
            seen = generation;
            const auto job = current;
            lk.unlock();
            Work(*job);
            lk.lock();
        }
    }

    std::vector<std::thread> threads;
    std::mutex mutex;
    std::condition_variable cv;
    std::shared_ptr<Job> current;
    u64 generation = 0;
    bool stop = false;
    std::deque<Task> async_tasks;
    std::deque<Epoch> epochs; ///< back() is open for new copies
    u64 epoch_base = 0;       ///< epoch number of epochs.front()
    std::size_t pending = 0;
    bool draining = false;
};

Pool& GetPool() {
    static Pool pool;
    return pool;
}

thread_local Batch batch;

struct Diag {
    bool on = false;
    std::vector<std::pair<unsigned long long, unsigned long long>> ranges;
    std::atomic<unsigned long long> seq{0};
    std::atomic<long long> batched{0};
    std::atomic<unsigned> threads{0};
    Diag() {
        const char* env = std::getenv("SPARTAN_DIAG_COPIES");
        if (!env || !*env || (env[0] == '0' && !env[1])) {
            return;
        }
        on = true;
        for (const char* at = env; *at;) {
            char* end = nullptr;
            const unsigned long long first = std::strtoull(at, &end, 16);
            if (*end != '-') {
                break; // "1": the checks alone, no range is followed
            }
            const unsigned long long last = std::strtoull(end + 1, &end, 16);
            ranges.emplace_back(first, last);
            at = *end == ',' ? end + 1 : end;
            if (*at && end == at) {
                break;
            }
        }
        std::printf("Copy diag: on, %zu guest ranges followed\n", ranges.size());
    }
};
Diag& GetDiag() {
    static Diag diag;
    return diag;
}

} // namespace

bool DiagOn() {
    return GetDiag().on;
}

bool DiagWatched(unsigned long long address, unsigned long long size) {
    for (const auto& [first, last] : GetDiag().ranges) {
        if (address < last && first < address + size) {
            return true;
        }
    }
    return false;
}

unsigned long long DiagSeq() {
    return GetDiag().seq.fetch_add(1, std::memory_order_relaxed);
}

unsigned DiagThread() {
    thread_local const unsigned id = [] {
        const unsigned mine = GetDiag().threads.fetch_add(1, std::memory_order_relaxed);
        std::printf("Copy diag: thread %u is %s\n", mine, Common::GetCurrentThreadName().c_str());
        return mine;
    }();
    return id;
}

long long DiagBatched() {
    return GetDiag().on ? GetDiag().batched.load(std::memory_order_acquire) : 0;
}

unsigned long long Yields() {
    return yields.load(std::memory_order_relaxed);
}

bool Enabled() {
    return GetPool().Enabled() && !SpartanToggle::Disabled(SpartanToggle::ParallelCopies);
}

void Async(std::function<void()> task) {
    if (!Enabled()) {
        task();
        return;
    }
    GetPool().Async(std::move(task));
}

static void Start(Batch& queued) {
    if (queued.items.empty()) {
        return;
    }
    auto items = std::make_shared<std::vector<Item>>(std::move(queued.items));
    if (DiagOn()) {
        GetDiag().batched.fetch_sub(static_cast<long long>(items->size()), std::memory_order_release);
    }
    queued.items = {};
    queued.items.reserve(256);
    queued.bytes = 0;
    Async([items] {
        for (const auto& item : *items) {
            item.run(item);
        }
    });
}

// Smaller batches (32 items / 64 KiB, done before the next fence) measured slower.
static bool Full(const Batch& queued) {
    return queued.bytes >= 512 * 1024 || queued.items.size() >= 256;
}

void FlushBatch() {
    Start(batch);
}

Batch* ThreadBatch() {
    return &batch;
}

void MoveBatch(Batch& from, Batch& to) {
    if (from.items.empty()) {
        return;
    }
    to.items.insert(to.items.end(), from.items.begin(), from.items.end());
    to.bytes += from.bytes;
    from.items.clear();
    from.bytes = 0;
    if (Full(to)) {
        Start(to);
    }
}

void QueueCopy(const Item& item) {
    if (!Enabled()) {
        item.run(item);
        return;
    }
    batch.items.push_back(item);
    batch.bytes += item.size;
    if (DiagOn()) {
        GetDiag().batched.fetch_add(1, std::memory_order_release);
    }
    if (Full(batch)) {
        FlushBatch();
    }
}

void AfterCopies(std::function<void()> callback) {
    FlushBatch();
    GetPool().AfterCopies(std::move(callback));
}

void WaitAsync() {
    // The caller's own batch runs here: handing it over only to wait for it costs a wakeup.
    if (!batch.items.empty()) {
        for (const auto& item : batch.items) {
            item.run(item);
        }
        if (DiagOn()) {
            GetDiag().batched.fetch_sub(static_cast<long long>(batch.items.size()),
                                        std::memory_order_release);
        }
        batch.items.clear();
        batch.bytes = 0;
    }
    GetPool().WaitAll();
}

void ParallelFor(std::size_t count, const std::function<void(std::size_t)>& task) {
    if (count <= 1 || in_copy_thread || !Enabled()) {
        for (std::size_t i = 0; i < count; ++i) {
            task(i);
        }
        return;
    }
    GetPool().Run(count, task);
}

} // namespace SpartanCopy
