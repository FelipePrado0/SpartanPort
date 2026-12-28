// SPDX-License-Identifier: GPL-2.0-or-later
// SpartanPort native renderer: the motion blur's velocity pass, pair d0b03eeb (docs/plans, 9.2).
// The vertex moves from where the previous frame drew it to where this frame draws it, stretched
// along the motion on the side its normal faces away from (the game's shader, in the same order
// of operations so the result is the same). Missing vertex inputs read (0, 0, 0, 1), as the
// emulation's fetch gives them; the bone indices then read the bits of (0, 0, 0, 1.0).
#version 450

layout(location = 0) in vec4 position;
#ifdef HAS_NORMALS
layout(location = 1) in vec4 normal_in;   // w: the side of the stretch
layout(location = 2) in vec3 tangent_in;
#endif
#ifdef HAS_BONES
layout(location = 3) in vec4 weights_in;
#ifdef BONE_INDICES_FLOAT
layout(location = 4) in vec4 bone_bits; // integer bits stored in float components
#else
layout(location = 4) in ivec4 bone_ints;
#endif
#endif

layout(location = 0) out vec4 out_attr0;

layout(std430, set = 0, binding = 0) readonly buffer Bones { float bones[]; };
// 0..14: the previous world matrix rows, 16..30 this frame's, 32..47 the previous view-projection
// (columns), 48..63 this frame's, 64: stretch, 65: speed scale, 68: "has bones".
layout(std430, set = 0, binding = 1) readonly buffer Constants { float constants[]; };
layout(std430, set = 0, binding = 2) readonly buffer PrevBones { float prev_bones[]; };

float C(uint i) {
    return constants[i];
}

vec3 CRow(uint i) {
    return vec3(C(i), C(i + 1u), C(i + 2u));
}

vec3 Row(uint bone, uint k) {
    const uint at = bone * 16u + k * 4u;
    return vec3(bones[at], bones[at + 1u], bones[at + 2u]);
}

vec3 PrevRow(uint bone, uint k) {
    const uint at = bone * 16u + k * 4u;
    return vec3(prev_bones[at], prev_bones[at + 1u], prev_bones[at + 2u]);
}

// 1 / x without the exactness mark the precise results around it would pass on: the game's
// shader divides without it, and the driver may then divide another way.
float Rcp(float x) {
    return 1.0 / x;
}

// The game's multiply that gives 0 when an operand is 0 (0 * inf = 0).
float Mul0(float a, float b) {
    precise float m = a * b;
    return (a == 0.0 || b == 0.0) ? 0.0 : m;
}

// The direction rows * v, normalized as the game does it.
vec3 Normalized(vec3 v) {
    precise vec3 a = CRow(8u) * v.z;
    a = CRow(4u) * v.y + a;
    a = CRow(0u) * v.x + a;
    precise float zz = a.z * a.z;
    precise float len2 = a.y * a.y + (a.z == 0.0 ? 0.0 : zz);
    len2 = a.x * a.x + len2;
    const float inv = inversesqrt(len2);
    return vec3(Mul0(a.x, inv), Mul0(a.y, inv), Mul0(a.z, inv));
}

void main() {
#ifdef HAS_NORMALS
    const vec4 normal = normal_in;
    const vec3 tangent = tangent_in;
#else
    const vec4 normal = vec4(0.0, 0.0, 0.0, 1.0);
    const vec3 tangent = vec3(0.0);
#endif
#ifdef HAS_BONES
    const vec4 w = weights_in;
#ifdef BONE_INDICES_FLOAT
    const uvec4 b = floatBitsToUint(bone_bits);
#else
    const uvec4 b = uvec4(bone_ints);
#endif
#else
    const vec4 w = vec4(0.0, 0.0, 0.0, 1.0);
    const uvec4 b = uvec4(0u, 0u, 0u, floatBitsToUint(1.0));
#endif
    const bool has_bones = floatBitsToUint(C(68u)) != 0u;
    precise vec3 r[4], q[4];
    for (uint k = 0u; k < 4u; ++k) {
        precise vec3 t = w.x * Row(b.x, k) + w.y * Row(b.y, k);
        t = w.z * Row(b.z, k) + t;
        t = w.w * Row(b.w, k) + t;
        precise vec3 p = w.x * PrevRow(b.x, k) + w.y * PrevRow(b.y, k);
        p = w.z * PrevRow(b.z, k) + p;
        p = w.w * PrevRow(b.w, k) + p;
        r[k] = has_bones ? t : CRow(16u + 4u * k);
        q[k] = has_bones ? p : CRow(4u * k);
    }
    const vec3 pos = position.xyz;
    precise vec3 world = r[3] * 1.0;
    world = r[2] * pos.z + world;
    world = r[1] * pos.y + world;
    world = r[0] * pos.x + world;
    precise vec3 prev_world = q[3] * 1.0;
    prev_world = q[2] * pos.z + prev_world;
    prev_world = q[1] * pos.y + prev_world;
    prev_world = q[0] * pos.x + prev_world;

    // Which side of the motion the surface faces: the stretch goes forward or back.
    const vec3 n = Normalized(normal.xyz);
    const vec3 t = Normalized(tangent);
    precise vec3 c = vec3(n.y * t.z - n.z * t.y, n.z * t.x - n.x * t.z, n.x * t.y - n.y * t.x);
    c = normal.w * c;
    precise vec3 d = world - prev_world;
    precise float facing = c.z * d.z + (c.x * d.x + c.y * d.y);
    const float side = (0.0 > facing) ? 0.5 : -0.5;

    precise vec4 prev_clip = vec4(C(40u), C(41u), C(42u), C(43u)) * prev_world.z +
                             vec4(C(44u), C(45u), C(46u), C(47u));
    prev_clip = vec4(C(36u), C(37u), C(38u), C(39u)) * prev_world.y + prev_clip;
    prev_clip = vec4(C(32u), C(33u), C(34u), C(35u)) * prev_world.x + prev_clip;
    precise vec4 clip = vec4(C(56u), C(57u), C(58u), C(59u)) * world.z + vec4(C(60u), C(61u), C(62u), C(63u));
    clip = vec4(C(52u), C(53u), C(54u), C(55u)) * world.y + clip;
    clip = vec4(C(48u), C(49u), C(50u), C(51u)) * world.x + clip;
    precise vec4 stretched = (C(64u) * (clip - prev_clip)) * side + prev_clip;
    gl_Position = stretched;

    // The screen motion, limited and scaled by the speed.
    const float prev_rw = Rcp(prev_clip.w);
    const float rw = Rcp(clip.w);
    precise vec2 now = clip.xy * rw;
    precise vec2 v = prev_clip.xy * prev_rw + (-now);
    precise float len2 = v.y * v.y + v.x * v.x;
    const float len = sqrt(len2);
    vec2 motion;
    if (9.9999997473787516355514526367188e-05 < len) {
        precise float speed = 10.0 * len;
        const float m = min(1.0, C(65u) * speed);
        precise vec2 scaled = v * m;
        const float inv = Rcp(len);
        precise vec2 unit = scaled * inv;
        motion = unit;
    } else {
        motion = v;
    }
    out_attr0 = vec4(0.0, 0.0, fma(0.5, motion.x, 0.5), fma(0.5, motion.y, 0.5));
}
