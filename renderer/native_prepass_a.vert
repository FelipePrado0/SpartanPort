// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the depth pre-pass, pair A (docs/plans, section 9.2, N2). Position
// with up to four bones: each bone is four rows of a 3x4 matrix (16 floats); without bones the
// world matrix comes from the constants. The operations keep the order the game's shader uses,
// so the depth comes out the same.
// ALPHA: the alpha-tested pre-pass (pair 71f89d93): the same depth with "has bones" in constant 72,
// two texture coordinates before the bones (inputs 1 and 2), and the first one with the alpha scale
// (1 - constant 32) out for native_prepass_alpha.frag.
#version 450

layout(location = 0) in vec4 position;
#ifdef ALPHA
layout(location = 1) in vec4 uv;
layout(location = 0) out vec4 attr0;
#define BONE_LOCATION 3
#define HAS_BONES_CONSTANT 72u
#else
#define BONE_LOCATION 1
#define HAS_BONES_CONSTANT 32u
#endif
layout(location = BONE_LOCATION) in vec4 weights;
#ifdef BONE_INDICES_FLOAT
layout(location = BONE_LOCATION + 1) in vec4 bone_bits; // integer bits stored in float components
uvec4 BoneIndices() { return floatBitsToUint(bone_bits); }
#else
layout(location = BONE_LOCATION + 1) in ivec4 bone_ints;
uvec4 BoneIndices() { return uvec4(bone_ints); }
#endif

layout(std430, set = 0, binding = 0) readonly buffer Bones { float bones[]; };
// 0..15 view-projection (columns), 16 + 4k: row k of the world matrix, 32: "has bones".
layout(std430, set = 0, binding = 1) readonly buffer Constants { float constants[]; };

float C(uint i) {
    return constants[i];
}

vec3 Row(uint bone, uint k) {
    const uint at = bone * 16u + k * 4u;
    return vec3(bones[at], bones[at + 1u], bones[at + 2u]);
}

precise vec3 Blend(uvec4 b, uint k) {
    precise vec3 t = weights.x * Row(b.x, k) + weights.y * Row(b.y, k);
    t = weights.z * Row(b.z, k) + t;
    return weights.w * Row(b.w, k) + t;
}

void main() {
    vec3 r[4];
    if (floatBitsToUint(C(HAS_BONES_CONSTANT)) != 0u) {
        const uvec4 b = BoneIndices();
        for (uint k = 0u; k < 4u; ++k) {
            r[k] = Blend(b, k);
        }
    } else {
        for (uint k = 0u; k < 4u; ++k) {
            r[k] = vec3(C(16u + k * 4u), C(17u + k * 4u), C(18u + k * 4u));
        }
    }
    precise vec3 world = r[3] + r[2] * position.z;
    world = r[1] * position.y + world;
    world = r[0] * position.x + world;
    precise vec4 clip = vec4(C(8u), C(9u), C(10u), C(11u)) * world.z + vec4(C(12u), C(13u), C(14u), C(15u));
    clip = vec4(C(4u), C(5u), C(6u), C(7u)) * world.y + clip;
    clip = vec4(C(0u), C(1u), C(2u), C(3u)) * world.x + clip;
    gl_Position = clip;
#ifdef ALPHA
    const float u = uv.x, v = uv.y;
    precise float s = C(36u) * u + (C(40u) * v + C(44u));
    precise float t = C(37u) * u + (C(41u) * v + C(45u));
    attr0 = vec4(s, t, 1.0 - C(32u), 1.0);
#endif
}
