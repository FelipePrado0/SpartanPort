// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: helper thread sizing. Counts follow the hardware threads this process may run on
// (the affinity mask, so `taskset` can emulate a Steam Deck), and speculative helpers run as
// SCHED_IDLE: they use cores the game leaves idle and never take time from its threads.

#pragma once

#include <algorithm>
#include <map>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <bit>
#include <windows.h>
#else
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace SpartanThreads {
/// The threads a frame waits for, each always busy with the native renderer.
enum class Seat : unsigned { Commands, Recording, Vulkan, Game, Count };

struct Cpu {
    unsigned id, core, cache;
    unsigned speed;     ///< higher: a faster kind of core
    unsigned favorite;  ///< higher: Windows sends work there first (its scheduling class)
};

/// A whole physical core for each Seat (its hardware threads' ids): fast cores that share a cache.
/// Two of those threads on one core slow each other down, and Windows puts them there now and then.
/// The cores Windows favors come last: everything else on the machine runs on them (the four
/// threads there gained nothing, on the others 4.5 %).
/// Empty when the other threads would be left with fewer than four hardware threads.
inline std::vector<std::vector<unsigned>> SeatCores(const std::vector<Cpu>& cpus) {
    constexpr size_t Seats = static_cast<size_t>(Seat::Count);
    unsigned fastest = 0;
    for (const Cpu& cpu : cpus) {
        fastest = std::max(fastest, cpu.speed);
    }
    std::map<unsigned, std::map<unsigned, std::vector<unsigned>>> caches;
    for (const Cpu& cpu : cpus) {
        if (cpu.speed == fastest) {
            caches[cpu.cache][cpu.core].push_back(cpu.id);
        }
    }
    const auto most = std::ranges::max_element(caches, {}, [](const auto& cache) { return cache.second.size(); });
    if (most == caches.end() || most->second.size() < Seats) {
        return {};
    }
    std::vector<std::pair<unsigned, std::vector<unsigned>>> cores;
    for (const auto& [core, ids] : most->second) {
        const auto cpu = std::ranges::find(cpus, ids.front(), &Cpu::id);
        cores.emplace_back(cpu->favorite, ids);
    }
    std::ranges::reverse(cores); // of equal ones the last: the first runs the system's own work
    std::ranges::stable_sort(cores, {}, &decltype(cores)::value_type::first);
    std::vector<std::vector<unsigned>> seats;
    size_t left = cpus.size();
    for (size_t i = 0; i < Seats; ++i) {
        left -= cores[i].second.size();
        seats.push_back(cores[i].second);
    }
    return left >= 4 ? seats : decltype(seats){};
}

#ifdef _WIN32
/// Hardware threads available to the process (its affinity mask).
inline unsigned Available() {
    DWORD_PTR process = 0, system = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process) {
        return std::max(1, std::popcount(static_cast<unsigned long long>(process)));
    }
    return std::max(1u, std::thread::hardware_concurrency());
}

/// The calling thread only runs when cores are otherwise idle (lowest Windows priority).
inline void MakeBackground() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
}

/// The calling thread runs on its own core from now on (SeatCores), unless the user limited the
/// process to some cores.
inline void TakeSeat(Seat seat) {
    static const std::vector<std::vector<unsigned>> seats = [] {
        ULONG bytes = 0;
        GetSystemCpuSetInformation(nullptr, 0, &bytes, GetCurrentProcess(), 0);
        std::vector<unsigned char> data(bytes);
        std::vector<Cpu> cpus;
        if (!GetSystemCpuSetInformation(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(data.data()), bytes, &bytes,
                                        GetCurrentProcess(), 0)) {
            return SeatCores({});
        }
        for (ULONG at = 0; at < bytes;) {
            const auto& info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION&>(data[at]);
            const auto& cpu = info.CpuSet;
            if (info.Type == CpuSetInformation) {
                cpus.push_back({cpu.Id, cpu.CoreIndex, cpu.Group * 256u + cpu.LastLevelCacheIndex, cpu.EfficiencyClass,
                                cpu.SchedulingClass});
            }
            at += info.Size;
        }
        return cpus.size() == Available() ? SeatCores(cpus) : SeatCores({});
    }();
    if (!seats.empty()) {
        const auto& core = seats[static_cast<size_t>(seat)];
        const std::vector<ULONG> ids(core.begin(), core.end());
        SetThreadSelectedCpuSets(GetCurrentThread(), ids.data(), static_cast<ULONG>(ids.size()));
    }
}
#else

/// Measured on Windows only: Linux keeps its scheduler's choice.
inline void TakeSeat(Seat) {}

/// Hardware threads available to the process.
inline unsigned Available() {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        return std::max(1, CPU_COUNT(&set));
    }
    return std::max(1u, std::thread::hardware_concurrency());
}

/// The calling thread only runs on otherwise idle cores (falls back to the lowest nice level).
inline void MakeBackground() {
    sched_param param{};
    if (sched_setscheduler(0, SCHED_IDLE, &param) != 0) {
        setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 19);
    }
}
#endif

} // namespace SpartanThreads
