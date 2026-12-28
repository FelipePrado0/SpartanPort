// The save list: moving through it, and reading only the rows near the chosen one.
#undef NDEBUG
#include "spartanport_save_list.h"
#include <cassert>
#include <climits>
#include <cstdio>

using namespace SpartanSaveList;

int main() {
    for (const int count : {1, 2, 33, 513}) {
        assert(Moved(0, count, -1) == count - 1 && Moved(count - 1, count, 1) == 0);
        assert(Moved(0, count, -Jump) == 0 && Moved(count - 1, count, Jump) == count - 1);
        assert(Moved(count / 2, count, -INT_MAX) == 0 && Moved(count / 2, count, INT_MAX) == count - 1);
    }
    assert(Moved(0, 0, 1) == 0 && Moved(0, 0, Jump) == 0 && Moved(5, 513, Jump) == 15);

    // From top to bottom by jumps, by rows and end to end: what is loaded stays bounded and what is on the
    // screen (nine rows around the chosen one, or at an end) is read.
    for (const int count : {0, 1, 9, 33, 513}) {
        std::vector<char> loaded(count);
        int index = 0;
        const auto settle = [&] {
            for (int row = 0; row < count; ++row)
                if (!Kept(index, row)) loaded[row] = 0;
            for (std::vector<int> rows; !(rows = ToRead(index, loaded)).empty();) {
                assert(int(rows.size()) <= Batch && (loaded[index] || rows[0] == index));
                for (const int row : rows) {
                    assert(!loaded[row] && Kept(index, row));
                    loaded[row] = 1;
                }
            }
            assert(std::count(loaded.begin(), loaded.end(), 1) <= 2 * Keep + 1);
            const int first = std::clamp(index - 4, 0, std::max(count - 9, 0));
            for (int row = first; row < std::min(first + 9, count); ++row) assert(loaded[row]);
        };
        settle();
        for (int i = 0; i < 60; ++i) index = Moved(index, count, Jump), settle();
        for (int i = 0; i < 40; ++i) index = Moved(index, count, -1), settle();
        for (int i = 0; i < 6; ++i) index = Moved(index, count, i % 2 ? INT_MAX : -INT_MAX), settle();
    }
    std::puts("save list test: ok");
}
