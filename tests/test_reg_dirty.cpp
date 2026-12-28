// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdio>
#include <vector>
#include "video_core/amdgpu/regs.h"

int main() {
    using namespace AmdGpu;
    Regs regs{};
    RegDirty dirty;
    std::vector<u32> visited;
    auto scan = [&] {
        visited.clear();
        dirty.ForEach([&](u32 block) { visited.push_back(block); });
    };
    scan();
    assert(visited.empty());
    dirty.Mark(0, 0);
    dirty.Mark(Regs::NumRegs, 1);
    scan();
    assert(visited.empty());
    // A range crossing bits 63/64, duplicate marks, and a clamped final block.
    dirty.Mark(63 * RegDirty::BlockWords + 31, 2);
    dirty.Mark(64 * RegDirty::BlockWords, 1);
    dirty.Mark(Regs::NumRegs - 1, 100);
    dirty.Mark(0, 1);
    scan();
    assert((visited == std::vector<u32>{0, 63, 64, RegDirty::NumBlocks - 1}));
    dirty.reset = true;
    dirty.Clear();
    scan();
    assert(visited.empty() && !dirty.reset);
    // Full coverage must visit every block once and in increasing order.
    dirty.Mark(0, Regs::NumRegs);
    scan();
    assert(visited.size() == RegDirty::NumBlocks);
    for (u32 block = 0; block < RegDirty::NumBlocks; ++block) assert(visited[block] == block);
    dirty.Clear();
    dirty.MarkField(regs, regs.primitive_type);
    scan();
    const auto word = (reinterpret_cast<const u8*>(&regs.primitive_type) -
                       reinterpret_cast<const u8*>(regs.reg_array.data())) / sizeof(u32);
    assert((visited == std::vector<u32>{u32(word / RegDirty::BlockWords)}));

    // A reset that knows the blocks written leaves what a whole one does, the first time and later.
    {
        static Regs partial, whole;
        partial.reg_array.fill(0xdeadbeefu);
        RegDirty written;
        written.Mark(0, Regs::NumRegs);
        whole.SetDefaults();
        for (u32 round = 0; round < 3; ++round) {
            SetDefaults(partial, written);
            assert(partial.reg_array == whole.reg_array);
            visited.clear();
            written.ForEach([&](u32 block) { visited.push_back(block); });
            assert(visited.empty());
            for (const u32 at : {0u, 0x2C08u, Regs::ContextRegWordOffset + 0x80u, Regs::NumRegs - 1}) {
                partial.reg_array[at] = 7 + round;
                written.Mark(at, 1);
            }
        }
    }

    // A scan does not know the registers before the buffer: only the words written may leave it.
    static Regs scanned, target, expected;
    for (u32 word = 0; word < Regs::NumRegs; ++word) {
        scanned.reg_array[word] = 0xdead0000u + word;
        target.reg_array[word] = expected.reg_array[word] = word * 7;
    }
    static RegWrites all, writes;
    PacketSteps steps;
    const auto write = [&](u32 word, u32 count, u32 value, u32 stride = 1) {
        for (u32 i = 0; i < count; ++i) {
            scanned.reg_array[word + i] = expected.reg_array[word + i] = value + i * stride;
        }
        writes.Mark(word, count);
    };
    const auto step = [&](size_t offset, bool acts) {
        steps.Add(offset, offset + 100, scanned, acts ? &writes : nullptr, false);
        if (acts) {
            all.Add(writes);
            writes.Clear();
        }
    };
    write(5, 1, 50);
    write(30, 70, 1000); // blocks 0 to 3
    write(31, 1, 9);
    step(10, false); // its registers come with the next step
    write(64, 32, 64 * 7, 7); // all of block 2, back to the values it had
    step(20, true);
    write(5, 1, 51);
    write(Regs::NumRegs - 1, 1, 77);
    step(30, true);
    PacketSteps kept;
    kept.Assign(steps);
    PacketSteps::Reader reader{&kept};
    u64 checksum = 0;
    const Regs before = target;
    dirty.Clear();
    assert(reader.Next(target, checksum, &dirty).offset == 10 && checksum == 110);
    scan();
    assert(visited.empty() && target.reg_array == before.reg_array);
    reader.Next(target, checksum, &dirty);
    scan();
    assert((visited == std::vector<u32>{0, 1, 3}));
    assert(target.reg_array[5] == 50 && target.reg_array[31] == 9 && target.reg_array[6] == 42);
    reader.Next(target, checksum, &dirty);
    assert(target.reg_array == expected.reg_array && checksum == 130);
    RegDelta delta;
    delta.Capture(scanned, all);
    Regs whole = before;
    delta.Apply(whole);
    assert(!delta.reset && whole.reg_array == expected.reg_array);
    // A reset drops everything written before it.
    writes.reset = true;
    expected.SetDefaults();
    write(300, 1, 5);
    all.Add(writes);
    delta.Capture(scanned, all);
    delta.Apply(whole);
    assert(delta.reset && whole.reg_array == expected.reg_array);
    // The words two blocks differ in, against the words of single fields that share a block (the
    // draw pipe's dynamic state groups).
    static RegWrites depth, viewport;
    depth.MarkField(regs, regs.depth_control);
    viewport.MarkField(regs, regs.clipper_control);
    const auto block_of = [&](const auto& field) {
        return u32((reinterpret_cast<const u8*>(&field) - reinterpret_cast<const u8*>(regs.reg_array.data())) /
                   sizeof(u32) / RegDirty::BlockWords);
    };
    const u32 shared = block_of(regs.depth_control);
    assert(shared == block_of(regs.clipper_control));
    static Regs changed = regs;
    const u32* now = regs.reg_array.data() + shared * RegDirty::BlockWords;
    const u32* then = changed.reg_array.data() + shared * RegDirty::BlockWords;
    assert(ChangedWords(now, then) == 0);
    changed.depth_control.depth_write_enable = ~regs.depth_control.depth_write_enable;
    assert((ChangedWords(now, then) & depth.words[shared]) && !(ChangedWords(now, then) & viewport.words[shared]));
    changed.reg_array[shared * RegDirty::BlockWords + 31] ^= 1;
    assert(ChangedWords(now, then) >> 31 == 1);
    std::puts("dirty register iteration, steps and delta OK");
}
