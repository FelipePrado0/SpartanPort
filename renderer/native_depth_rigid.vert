// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the depth pass of shader pair a80c854a (the shadow maps:
// orthographic, w = 1). World matrix in constants 0..15 (column k at 4k), light matrix rows in
// 16..30 (column k at 16 + 4k). SKINNED (constant 36 != 0): the world matrix is the blend of up to
// four bones, each 16 floats laid out as constants 0..15. The operations keep the order the game's
// shader uses, so the depth comes out the same.
// ALPHA: the alpha-tested shadow pass (pair abe92835, "has bones" in constant 60): the same depth,
// plus the texture coordinate (input 1; the bone inputs move to 2 and 3) and alpha scale for
// native_depth_alpha.frag.
#version 450

layout(location = 0) in vec4 position;
#ifdef ALPHA
layout(location = 1) in vec4 uv;
layout(location = 0) out vec4 attr0;
#endif
#ifdef ALPHA
#define BONE_LOCATION 2
#else
#define BONE_LOCATION 1
#endif
#ifdef SKINNED
layout(location = BONE_LOCATION) in vec4 weights;
#ifdef BONE_INDICES_FLOAT
layout(location = BONE_LOCATION + 1) in vec4 bone_bits; // integer bits stored in float components
uvec4 BoneIndices() { return floatBitsToUint(bone_bits); }
#else
layout(location = BONE_LOCATION + 1) in ivec4 bone_ints;
uvec4 BoneIndices() { return uvec4(bone_ints); }
#endif
layout(std430, set = 0, binding = 0) readonly buffer Bones { float bones[]; };
#endif

layout(std430, set = 0, binding = 1) readonly buffer Constants { float constants[]; };

float C(uint i) {
    return constants[i];
}

#ifdef SKINNED
float B(uint bone, uint m) {
    return bones[bone * 16u + m];
}
// World element m: w * Bw + (z * Bz + (x * Bx + y * By)), as the game's shader sums it.
float M(uvec4 b, uint m) {
    precise float t = weights.x * B(b.x, m) + weights.y * B(b.y, m);
    t = weights.z * B(b.z, m) + t;
    precise float r = weights.w * B(b.w, m) + t;
    return r;
}
#endif

void main() {
    const float x = position.x, y = position.y, z = position.z;
    float w[16];
#ifdef SKINNED
    const uvec4 b = BoneIndices();
    for (uint m = 0u; m < 16u; ++m) w[m] = M(b, m);
#else
    for (uint m = 0u; m < 16u; ++m) w[m] = C(m);
#endif
    // World: one row per output, summed from the w term up (w[12 + r] + w[8 + r] z + ...).
    precise float a = w[3] * x + (w[7] * y + (w[11] * z + w[15]));
    precise float bb = w[2] * x + (w[6] * y + (w[10] * z + w[14]));
    precise float c = w[1] * x + (w[5] * y + (w[9] * z + w[13]));
    precise float d = w[0] * x + (w[4] * y + (w[8] * z + w[12]));
    // Light: from the last world row up.
    precise float px = C(16u) * d + (C(20u) * c + (C(24u) * bb + C(28u) * a));
    precise float py = C(17u) * d + (C(21u) * c + (C(25u) * bb + C(29u) * a));
    precise float pz = C(18u) * d + (C(22u) * c + (C(26u) * bb + C(30u) * a));
    gl_Position = vec4(px, py, pz, 1.0);
#ifdef ALPHA
    // Texture coordinate (constants 36..45) and alpha scale (1 - constant 32), as the game sums them.
    const float u = uv.x, v = uv.y;
    precise float s = C(36u) * u + (C(40u) * v + C(44u));
    precise float t = C(37u) * u + (C(41u) * v + C(45u));
    attr0 = vec4(s, t, 1.0 - C(32u), 1.0);
#endif
}
