// SPDX-License-Identifier: GPL-2.0-or-later
// Which cores the frame's four threads take (SpartanThreads::SeatCores), per kind of processor.
#include <cassert>
#include <cstdio>
#include <set>

#include "spartanport_threads.h"

using SpartanThreads::Cpu;
using SpartanThreads::SeatCores;

// `cores` cores of `threads` hardware threads each, from id `first`.
static void Add(std::vector<Cpu>& cpus, unsigned cores, unsigned threads, unsigned cache, unsigned speed) {
    for (unsigned i = 0; i < cores * threads; ++i) {
        const unsigned id = static_cast<unsigned>(cpus.size());
        cpus.push_back({id, 1000 * cache + id / threads, cache, speed, 0});
    }
}

int main() {
    std::vector<Cpu> six;
    Add(six, 6, 2, 0, 0);
    const auto seats = SeatCores(six);
    assert((seats == std::vector<std::vector<unsigned>>{{10, 11}, {8, 9}, {6, 7}, {4, 5}}));

    const unsigned favorites[] = {2, 3, 0, 1, 4, 4}; // as Windows ranks a Ryzen 5 5600X
    for (Cpu& cpu : six) {
        cpu.favorite = favorites[cpu.core];
    }
    assert((SeatCores(six) == std::vector<std::vector<unsigned>>{{4, 5}, {6, 7}, {0, 1}, {2, 3}}));

    std::vector<Cpu> four; // the Steam Deck, i7-4770: no room for the other threads
    Add(four, 4, 2, 0, 0);
    assert(SeatCores(four).empty());
    std::vector<Cpu> six_single; // i5-9600K: two threads left
    Add(six_single, 6, 1, 0, 0);
    assert(SeatCores(six_single).empty());
    std::vector<Cpu> four_single;
    Add(four_single, 4, 1, 0, 0);
    assert(SeatCores(four_single).empty());
    assert(SeatCores({}).empty());

    std::vector<Cpu> hybrid; // 6 fast cores and 8 slow ones: only fast ones
    Add(hybrid, 6, 2, 0, 1);
    Add(hybrid, 8, 1, 0, 0);
    for (const auto& core : SeatCores(hybrid)) {
        assert(core.size() == 2 && core[1] < 12);
    }
    assert(SeatCores(hybrid).size() == 4);

    std::vector<Cpu> split; // two dies: all four on one
    Add(split, 6, 2, 0, 0);
    Add(split, 6, 2, 1, 0);
    std::set<unsigned> caches;
    for (const auto& core : SeatCores(split)) {
        caches.insert(split[core[0]].cache);
    }
    assert(caches.size() == 1);

    std::vector<Cpu> small_dies; // 3 cores per cache: never across caches
    Add(small_dies, 3, 2, 0, 0);
    Add(small_dies, 3, 2, 1, 0);
    assert(SeatCores(small_dies).empty());
    std::puts("seats ok");
}
