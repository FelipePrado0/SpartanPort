// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: moving through the save list, and which of its rows are read (spartanport_overlay.cpp).

#pragma once

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace SpartanSaveList {

inline constexpr int Near = 9;   // rows each way that are read: the screen shows nine
inline constexpr int Keep = 14;  // rows each way whose picture stays loaded
inline constexpr int Batch = 4;  // rows read, and pictures sent to the GPU, at a time
inline constexpr int Jump = 10;

/// One row up or down goes around the ends; a longer move stops at them.
inline int Moved(int index, int count, int by) {
    if (count <= 0) return 0;
    return by == 1 || by == -1 ? (index + by + count) % count : int(std::clamp<long long>((long long)index + by, 0, count - 1));
}

/// The next rows to read, the nearest to the chosen one first.
inline std::vector<int> ToRead(int index, const std::vector<char>& loaded) {
    std::vector<int> rows;
    for (int away = 0; away <= Near; ++away)
        for (const int row : {index + away, index - away})
            if (row >= 0 && row < int(loaded.size()) && !loaded[row] && int(rows.size()) < Batch &&
                (rows.empty() || rows.back() != row))
                rows.push_back(row);
    return rows;
}

inline bool Kept(int index, int row) {
    return std::abs(index - row) <= Keep;
}

} // namespace SpartanSaveList
