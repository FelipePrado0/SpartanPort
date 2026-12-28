// SPDX-License-Identifier: GPL-2.0-or-later
// The mesh draws' packed vertex inputs (renderer/vertex_layout.h): the descriptions made from the
// keys are the ones the inputs were described with. No Vulkan device.
#include <array>
#include <cassert>
#include <cstdio>

#include "../renderer/vertex_layout.h"

int main() {
    struct Input {
        vk::Format format;
        u32 stride, location;
    };
    // The largest stride and location, a format past 16 bits, and inputs that differ in one field.
    constexpr std::array<Input, 5> inputs{{
        {vk::Format::eR32G32B32Sfloat, 0x3fff, 31},
        {vk::Format::eA4R4G4B4UnormPack16, 0, 0},
        {vk::Format::eR32G32B32Sfloat, 12, 0},
        {vk::Format::eR32G32B32Sfloat, 12, 1},
        {vk::Format::eR32G32B32Sfloat, 16, 0},
    }};
    std::array<u64, inputs.size()> keys{};
    for (u32 i = 0; i < inputs.size(); ++i) {
        keys[i] = Native::VertexInputKey(inputs[i].format, inputs[i].stride, inputs[i].location);
        for (u32 j = 0; j < i; ++j) {
            assert(keys[i] != keys[j]);
        }
    }
    const Native::VertexInputDescriptions made{keys};
    assert(made.bindings.size() == inputs.size() && made.attributes.size() == inputs.size());
    for (u32 i = 0; i < inputs.size(); ++i) {
        const vk::VertexInputBindingDescription2EXT binding{
            .binding = i, .stride = inputs[i].stride, .inputRate = vk::VertexInputRate::eVertex, .divisor = 1};
        const vk::VertexInputAttributeDescription2EXT attribute{
            .location = inputs[i].location, .binding = i, .format = inputs[i].format, .offset = 0};
        assert(made.bindings[i] == binding && made.attributes[i] == attribute);
    }
    const Native::VertexInputDescriptions none{std::span<const u64>{}};
    assert(none.bindings.empty() && none.attributes.empty());
    std::printf("vertex layout: ok\n");
}
