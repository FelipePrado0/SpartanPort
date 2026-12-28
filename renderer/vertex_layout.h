// SPDX-License-Identifier: GPL-2.0-or-later
// The vertex input layout of the native mesh draws, 8 bytes per input: the draw's command carries
// the keys, and the thread that records it makes Vulkan's 64 bytes of descriptions from them.
#pragma once

#include <span>

#include <boost/container/static_vector.hpp>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Native {

/// Everything the mesh draws' inputs differ in: input i always reads binding i, once per vertex,
/// from offset 0. A stride has 14 bits (a V#'s), a location 5.
constexpr u64 VertexInputKey(vk::Format format, u32 stride, u32 location) {
    return u64(u32(format)) << 32 | u64(stride) << 8 | location;
}

struct VertexInputDescriptions {
    boost::container::static_vector<vk::VertexInputBindingDescription2EXT, 16> bindings;
    boost::container::static_vector<vk::VertexInputAttributeDescription2EXT, 16> attributes;

    explicit VertexInputDescriptions(std::span<const u64> keys) {
        for (u32 i = 0; i < keys.size(); ++i) {
            bindings.push_back({.binding = i,
                                .stride = u32(keys[i]) >> 8,
                                .inputRate = vk::VertexInputRate::eVertex,
                                .divisor = 1});
            attributes.push_back({.location = u32(keys[i] & 0xff),
                                  .binding = i,
                                  .format = vk::Format(u32(keys[i] >> 32)),
                                  .offset = 0});
        }
    }
};

inline void SetVertexInput(vk::CommandBuffer cmd, std::span<const u64> keys) {
    const VertexInputDescriptions in{keys};
    cmd.setVertexInputEXT(vk::ArrayProxy<const vk::VertexInputBindingDescription2EXT>(
                              u32(in.bindings.size()), in.bindings.data()),
                          vk::ArrayProxy<const vk::VertexInputAttributeDescription2EXT>(
                              u32(in.attributes.size()), in.attributes.data()));
}

} // namespace Native
