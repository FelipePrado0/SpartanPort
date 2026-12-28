// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
// spartanport: expose dirty words for a sparse scan on every standard library.
#include <array>
#include <bit>
#include <bitset>
#include <memory>
#include <cstring>
#include <vector>
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/regs_texture.h"
#include "video_core/amdgpu/regs_vertex.h"

namespace AmdGpu {

#define DO_CONCAT2(x, y) x##y
#define CONCAT2(x, y) DO_CONCAT2(x, y)
#define INSERT_PADDING_WORDS(num_words)                                                            \
    [[maybe_unused]] std::array<u32, num_words> CONCAT2(pad, __LINE__)

union Regs {
    static constexpr u32 NumRegs = 0xD000;
    static constexpr u32 UconfigRegWordOffset = 0xC000;
    static constexpr u32 ContextRegWordOffset = 0xA000;
    static constexpr u32 ConfigRegWordOffset = 0x2000;
    static constexpr u32 ShRegWordOffset = 0x2C00;

    struct {
        INSERT_PADDING_WORDS(11272);
        ShaderProgram ps_program;
        INSERT_PADDING_WORDS(44);
        ShaderProgram vs_program;
        INSERT_PADDING_WORDS(44);
        ShaderProgram gs_program;
        INSERT_PADDING_WORDS(44);
        ShaderProgram es_program;
        INSERT_PADDING_WORDS(44);
        ShaderProgram hs_program;
        INSERT_PADDING_WORDS(44);
        ShaderProgram ls_program;
        INSERT_PADDING_WORDS(164);
        ComputeProgram cs_program;
        INSERT_PADDING_WORDS(29104);
        DepthRenderControl depth_render_control;
        INSERT_PADDING_WORDS(1);
        DepthView depth_view;
        DepthRenderOverride depth_render_override;
        INSERT_PADDING_WORDS(1);
        Address depth_htile_data_base;
        INSERT_PADDING_WORDS(2);
        float depth_bounds_min;
        float depth_bounds_max;
        u32 stencil_clear;
        float depth_clear;
        Scissor screen_scissor;
        INSERT_PADDING_WORDS(2);
        DepthBuffer depth_buffer;
        INSERT_PADDING_WORDS(8);
        BorderColorBuffer ta_bc_base;
        INSERT_PADDING_WORDS(94);
        WindowOffset window_offset;
        ViewportScissor window_scissor;
        INSERT_PADDING_WORDS(11);
        ColorBufferMask color_target_mask;
        ColorBufferMask color_shader_mask;
        ViewportScissor generic_scissor;
        INSERT_PADDING_WORDS(2);
        std::array<ViewportScissor, NUM_VIEWPORTS> viewport_scissors;
        std::array<ViewportDepth, NUM_VIEWPORTS> viewport_depths;
        INSERT_PADDING_WORDS(46);
        u32 index_offset;
        u32 primitive_restart_index;
        INSERT_PADDING_WORDS(1);
        BlendConstants blend_constants;
        INSERT_PADDING_WORDS(2);
        StencilControl stencil_control;
        StencilRefMask stencil_ref_front;
        StencilRefMask stencil_ref_back;
        INSERT_PADDING_WORDS(1);
        std::array<ViewportBounds, NUM_VIEWPORTS> viewports;
        std::array<ClipUserData, NUM_CLIP_PLANES> clip_user_data;
        INSERT_PADDING_WORDS(10);
        std::array<PsInputControl, 32> ps_inputs;
        VsOutputConfig vs_output_config;
        INSERT_PADDING_WORDS(1);
        PsInput ps_input_ena;
        PsInput ps_input_addr;
        INSERT_PADDING_WORDS(1);
        u32 num_interp : 6;
        INSERT_PADDING_WORDS(1);
        BarycentricControl barycentric_control;
        INSERT_PADDING_WORDS(10);
        ShaderPosFormat shader_pos_format;
        ShaderExportFormat z_export_format;
        ColorExportFormat color_export_format;
        INSERT_PADDING_WORDS(26);
        std::array<BlendControl, NUM_COLOR_BUFFERS> blend_control;
        INSERT_PADDING_WORDS(17);
        IndexBufferBase index_base_address;
        INSERT_PADDING_WORDS(1);
        u32 draw_initiator;
        INSERT_PADDING_WORDS(3);
        DepthControl depth_control;
        INSERT_PADDING_WORDS(1);
        ColorControl color_control;
        DepthShaderControl depth_shader_control;
        ClipperControl clipper_control;
        PolygonControl polygon_control;
        ViewportControl viewport_control;
        VsOutputControl vs_output_control;
        INSERT_PADDING_WORDS(122);
        LineControl line_control;
        INSERT_PADDING_WORDS(4);
        TessFactorClamp hs_clamp;
        INSERT_PADDING_WORDS(7);
        GsMode vgt_gs_mode;
        GsOnchip vgt_gs_onchip_control;
        ModeControl mode_control;
        INSERT_PADDING_WORDS(5);
        RingOffset vgt_gsvs_ring_offset_1;
        RingOffset vgt_gsvs_ring_offset_2;
        RingOffset vgt_gsvs_ring_offset_3;
        GsOutPrimitiveType vgt_gs_out_prim_type;
        INSERT_PADDING_WORDS(1);
        u32 index_size;
        u32 max_index_size;
        IndexBufferType index_buffer_type;
        INSERT_PADDING_WORDS(1);
        u32 enable_primitive_id;
        INSERT_PADDING_WORDS(3);
        u32 enable_primitive_restart;
        INSERT_PADDING_WORDS(2);
        u32 vgt_instance_step_rate_0;
        u32 vgt_instance_step_rate_1;
        INSERT_PADDING_WORDS(1);
        u32 vgt_esgs_ring_itemsize;
        u32 vgt_gsvs_ring_itemsize;
        INSERT_PADDING_WORDS(33);
        u32 vgt_gs_max_vert_out : 11;
        INSERT_PADDING_WORDS(6);
        ShaderStageEnable stage_enable;
        LsHsConfig ls_hs_config;
        u32 vgt_gs_vert_itemsize[4];
        TessellationConfig tess_config;
        INSERT_PADDING_WORDS(3);
        PolygonOffset poly_offset;
        GsInstances vgt_gs_instance_cnt;
        StreamOutConfig vgt_strmout_config;
        StreamOutBufferConfig vgt_strmout_buffer_config;
        INSERT_PADDING_WORDS(17);
        AaConfig aa_config;
        INSERT_PADDING_WORDS(31);
        ColorBuffer color_buffers[NUM_COLOR_BUFFERS];
        INSERT_PADDING_WORDS(7343);
        StreamOutControl cp_strmout_cntl;
        INSERT_PADDING_WORDS(512);
        u32 vgt_esgs_ring_size;
        u32 vgt_gsvs_ring_size;
        PrimitiveType primitive_type;
        INSERT_PADDING_WORDS(9);
        u32 num_indices;
        VgtNumInstances num_instances;
        INSERT_PADDING_WORDS(2);
        TessFactorMemoryBase vgt_tf_memory_base;
    };
    std::array<u32, NumRegs> reg_array;

    const ShaderProgram* ProgramForStage(u32 index) const {
        switch (index) {
        case 0:
            return &ps_program;
        case 1:
            return &vs_program;
        case 2:
            return &gs_program;
        case 3:
            return &es_program;
        case 4:
            return &hs_program;
        case 5:
            return &ls_program;
        }
        return nullptr;
    }

    bool IsClipDisabled() const {
        return clipper_control.clip_disable || primitive_type == PrimitiveType::RectList;
    }

    void SetDefaults();
};

// spartanport: register blocks written by a stretch of packets, and their values at its end. The
// draw-preparation scanner records one per submission so a worker reaches the state at the
// start of any later submission without replaying the packets in between.
struct RegDirty {
    static constexpr u32 BlockWords = 32;
    static constexpr u32 NumBlocks = Regs::NumRegs / BlockWords;
    // spartanport: scan 64 blocks at a time instead of testing every block per draw.
    static constexpr u32 NumWords = (NumBlocks + 63) / 64;
    std::array<u64, NumWords> bits{};
    bool reset = false; ///< ClearState: defaults, then only the blocks marked after it
    u32* masks = nullptr; ///< RegWrites: per block, a bit for each word written

    void Mark(u32 word, u32 count) {
        if (count == 0 || word >= Regs::NumRegs) {
            return;
        }
        const u32 last = std::min(word + count, Regs::NumRegs) - 1;
        for (u32 block = word / BlockWords; block <= last / BlockWords; ++block) {
            // spartanport: mark the word used by the sparse iterator.
            bits[block / 64] |= u64{1} << (block % 64);
            if (masks) {
                const u32 first = std::max(word, block * BlockWords) % BlockWords;
                const u32 end = std::min(last, block * BlockWords + BlockWords - 1) % BlockWords;
                masks[block] |= (~0u >> (BlockWords - 1 - end)) & (~0u << first);
            }
        }
    }
    // spartanport: visit only marked blocks, in register order.
    template <typename Func>
    void ForEach(Func&& func) const {
        for (u32 index = 0; index < NumWords; ++index) {
            for (u64 word = bits[index]; word; word &= word - 1) {
                func(index * 64 + u32(std::countr_zero(word)));
            }
        }
    }
    template <typename T>
    void MarkField(const Regs& regs, const T& field) {
        const auto offset = reinterpret_cast<const u8*>(&field) -
                            reinterpret_cast<const u8*>(regs.reg_array.data());
        Mark(u32(offset / sizeof(u32)), u32((sizeof(T) + sizeof(u32) - 1) / sizeof(u32)));
    }
    void Clear() {
        // spartanport: clear the word-backed dirty set.
        if (masks) {
            ForEach([&](u32 block) { masks[block] = 0; });
        }
        bits.fill(0);
        reset = false;
    }
};

/// spartanport: Regs::SetDefaults for registers whose blocks written since the last call are in
/// `written` (all of them before the first call). The whole file is 212 KB, a game writes a few KB of it.
inline void SetDefaults(Regs& regs, RegDirty& written) {
    static const auto defaults = [] {
        auto made = std::make_unique<Regs>();
        made->SetDefaults();
        return made;
    }();
    written.ForEach([&](u32 block) {
        const u32 at = block * RegDirty::BlockWords;
        std::copy_n(defaults->reg_array.data() + at, RegDirty::BlockWords, regs.reg_array.data() + at);
    });
    written.Clear();
}

/// spartanport: a bit for each word that differs between two register blocks.
inline u32 ChangedWords(const u32* a, const u32* b) {
    u32 changed = 0;
    for (u32 i = 0; i < RegDirty::BlockWords; ++i) {
        changed |= u32(a[i] != b[i]) << i;
    }
    return changed;
}

// spartanport: the registers a stretch of packets wrote, word by word: it needs no knowledge of the
// state before it, so buffers can be decoded in any order.
struct RegWrites : RegDirty {
    RegWrites() {
        masks = words.data();
    }
    RegWrites(const RegWrites&) = delete;
    RegWrites& operator=(const RegWrites&) = delete;

    void Add(const RegWrites& later) {
        if (later.reset) {
            Clear();
            reset = true;
        }
        later.ForEach([&](u32 block) {
            bits[block / 64] |= u64{1} << (block % 64);
            words[block] |= later.words[block];
        });
    }

    std::array<u32, NumBlocks> words{};
};

// spartanport: register values in runs that stay inside a block: a word with the first register and
// the count, then the values. Not a vector: it appends word by word and clears its room first.
class RegRuns {
public:
    [[nodiscard]] size_t Size() const {
        return size;
    }
    void Clear() {
        size = 0;
    }
    void Assign(const RegRuns& other) {
        if (other.size > capacity) {
            data = std::make_unique_for_overwrite<u32[]>(other.size);
            capacity = other.size;
        }
        size = other.size;
        std::copy_n(other.data.get(), size, data.get());
    }
    void Add(const Regs& regs, const RegWrites& writes) {
        writes.ForEach([&](u32 block) {
            // At most every other word starts a run: a block takes no more than this.
            constexpr size_t Most = RegDirty::BlockWords + RegDirty::BlockWords / 2;
            if (size + Most > capacity) {
                capacity = std::max<size_t>(1024, capacity * 2);
                auto larger = std::make_unique_for_overwrite<u32[]>(capacity);
                std::copy_n(data.get(), size, larger.get());
                data = std::move(larger);
            }
            for (u32 mask = writes.words[block]; mask;) {
                const u32 first = u32(std::countr_zero(mask));
                const u32 count = u32(std::countr_one(mask >> first));
                const u32 reg = block * RegDirty::BlockWords + first;
                data[size++] = reg | count << 16;
                std::copy_n(regs.reg_array.data() + reg, count, data.get() + size);
                size += count;
                mask = first + count >= 32 ? 0 : mask & (~0u << (first + count));
            }
        });
    }
    /// Writes the runs in [at, end) and marks the blocks they change.
    void Apply(size_t at, size_t end, Regs& regs, RegDirty* dirty) const {
        while (at < end) {
            const u32 reg = data[at] & 0xffff;
            const u32 count = data[at++] >> 16;
            u32* const now = regs.reg_array.data() + reg;
            u32 changed = 0;
            for (u32 i = 0; i < count; ++i) {
                changed |= now[i] ^ data[at + i];
                now[i] = data[at + i];
            }
            at += count;
            if (dirty && changed) {
                const u32 block = reg / RegDirty::BlockWords;
                dirty->bits[block / 64] |= u64{1} << (block % 64);
            }
        }
    }

private:
    std::unique_ptr<u32[]> data;
    size_t size = 0, capacity = 0;
};

// spartanport: a command buffer reduced to the packets the GPU thread has to act on, each with the
// registers written since the one before. Decoding the buffer took a third of the GPU thread, which
// holds the frame.
struct PacketSteps {
    struct Step {
        u32 offset;   ///< of the packet, in words; the buffer's size in the last step
        u32 runs_end; ///< of the registers written up to and including the packet
        u64 checksum; ///< Liverpool::gfx_reg_checksum after the packet
        u64 entry;    ///< of the native queue, sequence + 1; 0: none
        bool reset;   ///< the registers go back to their defaults first
        bool record;  ///< an engine record whose draw is the next step (Liverpool::RecordJump)
    };
    std::vector<Step> steps; ///< empty: the buffer has to be decoded
    RegRuns runs;

    void Clear() {
        steps.clear();
        runs.Clear();
    }
    void Assign(const PacketSteps& other) {
        steps = other.steps;
        runs.Assign(other.runs);
    }
    /// `writes` null: the packet does not read the registers, the next step brings them.
    void Add(size_t offset, u64 checksum, const Regs& regs, const RegWrites* writes, bool record,
             u64 entry = 0) {
        if (writes) {
            runs.Add(regs, *writes);
        }
        steps.push_back({u32(offset), u32(runs.Size()), checksum, entry, writes && writes->reset, record});
    }

    /// Goes through the steps in order.
    struct Reader {
        const PacketSteps* list{};
        size_t step = 0, run = 0;

        /// Writes the next step's registers and returns the step.
        const Step& Next(Regs& regs, u64& checksum, RegDirty* dirty) {
            const Step& now = list->steps[step++];
            if (now.reset) {
                regs.SetDefaults();
                if (dirty) {
                    dirty->Clear();
                    dirty->reset = true;
                }
            }
            list->runs.Apply(run, now.runs_end, regs, dirty);
            run = now.runs_end;
            checksum = now.checksum;
            return now;
        }
    };
};

// spartanport: what a whole command buffer leaves in the registers.
struct RegDelta {
    bool reset = false;
    RegRuns runs;

    void Capture(const Regs& regs, const RegWrites& writes) {
        reset = writes.reset;
        runs.Clear();
        runs.Add(regs, writes);
    }
    void Apply(Regs& regs) const {
        if (reset) {
            regs.SetDefaults();
        }
        runs.Apply(0, runs.Size(), regs, nullptr);
    }
};

#undef DO_CONCAT2
#undef CONCAT2
#undef INSERT_PADDING_WORDS

} // namespace AmdGpu
