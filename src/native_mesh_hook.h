/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_NATIVE_MESH_HOOK_H
#define SPARTAN_NATIVE_MESH_HOOK_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "draw_funnel_hook.h"
#include "../gpu/shim/spartanport_native_queue.h"

/* Marked mesh ranges. The engine's mesh
 * funnel (SPARTAN_FUNNEL_MESH) runs whole, so the engine context it updates stays right; around
 * it, while toggle bit 31 is set, a NOP with the draw's key goes into the command buffer before and
 * after its commands. The context is the Gnm DrawCommandBuffer: end at +0x08, cursor at +0x10,
 * the space callback at +0x18 (called with the context, the dwords needed and +0x20). */
#define SPARTAN_NATIVE_MESH_BIT (1ull << 31)
enum {
    SPARTAN_MESH_STACK_ARGS = 5, /* the mesh funnel's 7th to 11th arguments */
    SPARTAN_RECT_PS = 0x98,      /* the engine context's current pixel shader object */
};
#ifdef __cplusplus
extern "C" uint64_t runtime_disabled_optimizations;
#else
extern uint64_t runtime_disabled_optimizations;
#endif

typedef char(__attribute__((sysv_abi)) * SpartanCbSpace)(uintptr_t cb, uint32_t dwords, uintptr_t arg);

/* Writes NOP(magic, key) at the command buffer's cursor; no room and no new block: nothing. */
static inline void spartanport_mesh_marker(uintptr_t cb, uint32_t magic, uint64_t key) {
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < 4) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, 4, *(uintptr_t *)(cb + 0x20))) {
            static unsigned said; /* a lost end marker would leave its range open: say it happened */
            if (said < 8) {
                said++;
                printf("Native mesh: no command buffer room for marker %#x\n", magic);
            }
            return;
        }
        cursor = *(uint32_t **)(cb + 0x10);
    }
    cursor[0] = 0xc0021000u; /* type 3 NOP, 3 payload dwords */
    cursor[1] = magic;
    cursor[2] = (uint32_t)key;
    cursor[3] = (uint32_t)(key >> 32);
    *(uint32_t **)(cb + 0x10) = cursor + 4;
}

/* The key of a mesh draw: the mesh part, the material and the render state (all static engine
 * data; the instance changes per draw and is not part of it). */
static inline uint64_t spartanport_mesh_key(uintptr_t part, uintptr_t material, uintptr_t state) {
    uint64_t h = part * 0x9e3779b97f4a7c15ull;
    h ^= (material + (h << 6) + (h >> 2)) * 0xbf58476d1ce4e5b9ull;
    h ^= (state + (h << 6) + (h >> 2)) * 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}

/* The stub keeps the key between the two calls on its own frame. */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_mesh_begin(
    uintptr_t cb, uintptr_t part, uintptr_t instance, uintptr_t material, uintptr_t state) {
    (void)instance;
    if (!(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT)) return 0;
    const uint64_t key = spartanport_mesh_key(part, material, state) | 1; /* 0: no range open */
    spartanport_mesh_marker(cb, SPARTAN_MESH_BEGIN_MAGIC, key);
    return key;
}

/* The rectangle funnel (context, primitive type, vertex data, vertex bytes) draws full-screen and
 * post-processing passes. The context is the command buffer as well. Engine context fields: the
 * pixel and vertex stages at +0x98 and +0x260: the shader object first (code address >> 8 at
 * +0x8, bits 40 and up at +0xc), the resource table's size in dwords at +0x8, its sub-table
 * offsets at +0x1e..+0x24 and the table at +0x1a8 (0x1a24c0 copies it to the GPU before a draw).
 * The pixel stage's user data starts at SPI_SHADER_USER_DATA_PS_0, the vertex stage's at _VS_0.
 * Only the pixel shader object (SPARTAN_RECT_PS) is read here. */
/* The footer hash of a shader's code (s_mov_b32 vcc_hi, n at the start; the OrbShdr footer
 * (n + 1) * 8 bytes in, its hash at +16), or 0. */
static inline uint64_t spartanport_shader_hash(uintptr_t code) {
    const uint32_t *words = (const uint32_t *)code;
    if (!code || words[0] != 0xbeeb03ffu || words[1] >= 0x10000) return 0;
    const unsigned char *footer = (const unsigned char *)code + ((uintptr_t)words[1] + 1) * 8;
    if (memcmp(footer, "OrbShdr", 7)) return 0;
    uint64_t hash;
    memcpy(&hash, footer + 16, 8);
    return hash;
}

static inline uint64_t spartanport_object_hash(uintptr_t field) {
    const int32_t rel = *(const int32_t *)field;
    if (!rel) return 0;
    const uintptr_t obj = field + rel;
    const uintptr_t code = (uintptr_t)*(const uint32_t *)(obj + 8) << 8 | (uintptr_t)*(const uint32_t *)(obj + 0xc) << 40;
    return spartanport_shader_hash(code);
}
/* Path B (SPARTAN_NATIVE_MESH=engine): the engine's mesh call of a native kind gets an entry with
 * what the engine knows: the kind from the material's shaders (vertex at +0x84, pixel at +0x88,
 * relative offsets to the shader objects) and the bone palette from the instance (its +0x68 points
 * to the skeleton: palette at +0xa0, bone count at +0x11e; 0x1a6d50 makes the two bone V#s from
 * them, the previous frame's bones first). Other mesh calls are left exactly as the engine writes
 * them. */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_nmesh_begin(
    uintptr_t cb, uintptr_t part, uintptr_t instance, uintptr_t material, uintptr_t state) {
    (void)part;
    (void)state;
    if (!(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT)) return 0;
    if (!material) return 0;
    const uint64_t vs = spartanport_object_hash(material + 0x84), ps = spartanport_object_hash(material + 0x88);
    /* Any other mesh call is marked as a material call: its draws' own shaders decide (stage A),
     * since a material's passes use shaders the material object does not point to. */
    const unsigned depth = spartanport_native_depth_kind(ps, vs);
    const unsigned kind = spartanport_native_velocity_pair(ps, vs) ? (unsigned)SPARTAN_NATIVE_VELOCITY
                          : depth != SPARTAN_DEPTH_NONE           ? depth
                                                                   : (unsigned)SPARTAN_NATIVE_MATERIAL;
    const uintptr_t skeleton = instance ? *(const uintptr_t *)(instance + 0x68) : 0;
    uint64_t seq;
    SpartanNativeRect *e = spartanport_native_reserve(&spartanport_native_queue, &seq);
    e->mesh_kind = kind;
    e->bone_count = skeleton ? *(const uint16_t *)(skeleton + 0x11e) : 0;
    e->bones = e->bone_count ? *(const uint64_t *)(skeleton + 0xa0) : 0;
    spartanport_native_publish(e, seq);
    spartanport_mesh_marker(cb, SPARTAN_NMESH_BEGIN_MAGIC, seq + 1);
    return seq + 1;
}

static __attribute__((noinline, sysv_abi, unused)) void spartanport_nmesh_end(uintptr_t cb, uint64_t key) {
    if (key) spartanport_mesh_marker(cb, SPARTAN_NMESH_END_MAGIC, key);
}

static __attribute__((noinline, sysv_abi, unused)) void spartanport_mesh_end(uintptr_t cb, uint64_t key) {
    if (key) spartanport_mesh_marker(cb, SPARTAN_MESH_END_MAGIC, key);
}

/* Stage 2 of the phase 4 and 5b spec, check mode: on
 * entry to the Gnm drawIndex (0x23a110: context, index count, index address; called by the
 * engine's indexed draw 0x1a4960 and, for a mesh part's later submeshes, by 0x1a6d50) the engine
 * context holds the draw's whole state; 0x1a2bf0 wrote only what changed. The NOP carries that
 * state for stage A to compare with what it decoded. Engine context: +0x4c polygon control, +0x54
 * depth control, +0x58 stencil reference and masks, +0x60 stencil control, +0x68 target mask
 * (times the byte at +0x6c), +0x70 primitive, +0x71 index size, the pixel and vertex shader objects
 * at +0x98 and +0x260 (code address >> 8 at +0x8 and +0xc). Masks are the Gnm writers' ones. */
static const SpartanSignature spartanport_gnm_draw_index_site = {
    "55 48 89 e5 41 57 41 56 53 50 49 89 d7 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 07",
    0};
enum { SPARTAN_GNM_DRAW_INDEX_LENGTH = 13 }; /* push rbp .. push rax; mov r15, rdx */
/* The index offset (0xa102) has no copy in the engine context: only 0x239fe0 writes it, called only
 * by 0x1a6d50 around a mesh part's submesh draws, and that call sets it back to 0 before returning,
 * so a per-thread copy follows the register exactly. */
static const SpartanSignature spartanport_gnm_index_offset_site = {
    "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? "
    "48 8b 53 20 be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c7 00 00 69 01 c0 c7 40 04 02 01",
    0};
enum { SPARTAN_GNM_INDEX_OFFSET_LENGTH = 7 }; /* push rbp; mov rbp, rsp; push r14; push rbx */
static __thread uint32_t spartanport_edraw_index_offset;
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eoffset_begin(uintptr_t cb, uintptr_t offset) {
    (void)cb;
    spartanport_edraw_index_offset = (uint32_t)offset;
    return 0;
}

/* The occlusion count control (0xa001) has no copy in the engine context: only 0x23ae80 writes it,
 * called by 0x1a4e10 (query begin, 0x11000102) and 0x1a4e50 (query end, 0x11000100). */
static const SpartanSignature spartanport_gnm_occlusion_site = {
    "55 48 89 e5 41 57 41 56 53 50 89 d3 41 89 f7 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29 c1 48 c1 e9 02 "
    "83 f9 02 77 ?? 49 8b 56 20 be 03 00 00 00 4c 89 f7 41 ff 56 18 84 c0 74 ?? 49 8b 46 10 45 01 ff 41 "
    "83 e7 02 c1 e3 04 83 e3 70",
    0};
enum { SPARTAN_GNM_OCCLUSION_LENGTH = 8 }; /* push rbp; mov rbp, rsp; push r15; push r14 */
static __thread uint32_t spartanport_edraw_occlusion, spartanport_edraw_late_known;
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eocc_begin(uintptr_t cb, uintptr_t on,
                                                                                    uintptr_t zpass) {
    (void)cb;
    spartanport_edraw_occlusion = ((uint32_t)zpass & 7) << 4 | ((uint32_t)on * 2 & 2) | 0x11000100u;
    spartanport_edraw_late_known |= 1;
    return 0;
}

/* The instance count (NUM_INSTANCES packet) has no copy in the engine context: 0x1a4960 computes it
 * (1, or the submesh count over the flush's result) and passes it to 0x23a650. */
static const SpartanSignature spartanport_gnm_instances_site = {
    "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 01 77 ?? "
    "48 8b 53 20 be 02 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c7 00 00 2f",
    0};
enum { SPARTAN_GNM_INSTANCES_LENGTH = 7 }; /* push rbp; mov rbp, rsp; push r14; push rbx */
static __thread uint32_t spartanport_edraw_instances;
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_einst_begin(uintptr_t cb, uintptr_t count) {
    (void)cb;
    spartanport_edraw_instances = (uint32_t)count;
    spartanport_edraw_late_known |= 4;
    return 0;
}

/* The clip control (0xa204) has no copy in the engine context: 0x23af00 writes its argument masked
 * with 0xf7fe03f, called by the material state setup 0x1aa4e0 and by 0x1ae710. */
static const SpartanSignature spartanport_gnm_clip_site = {
    "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? "
    "48 8b 53 20 be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 81 e6 3f e0 7f 0f",
    0};
enum { SPARTAN_GNM_CLIP_LENGTH = 7 }; /* push rbp; mov rbp, rsp; push r14; push rbx */
static __thread uint32_t spartanport_edraw_clip;
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eclip_begin(uintptr_t cb, uintptr_t value) {
    (void)cb;
    spartanport_edraw_clip = (uint32_t)value & 0xf7fe03fu;
    spartanport_edraw_late_known |= 8;
    return 0;
}

/* The pixel shader's input controls (0xa191..) have no copy either: the flush 0x1a2bf0 builds them
 * on the stack from the shader pair's semantics and 0x23a370(ctx, values, count) writes them. */
static const SpartanSignature spartanport_gnm_ps_inputs_site = {
    "55 48 89 e5 41 57 41 56 41 54 53 89 d3 49 89 f4 49 89 ff 44 8d 73 02 49 8b 4f 08 49 8b 47 10 48 29 "
    "c1 48 c1 e9 02 44 39 f1 73 ?? 49 8b 57 20 4c 89 ff 44 89 f6 41 ff 57 18 84 c0 0f 84",
    0};
enum { SPARTAN_GNM_PS_INPUTS_LENGTH = 8 }; /* push rbp; mov rbp, rsp; push r15; push r14 */
static __thread uint32_t spartanport_edraw_ps_inputs[33]; /* the count, then the values */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_einputs_begin(uintptr_t cb, uintptr_t values,
                                                                                       uintptr_t count) {
    (void)cb;
    const uint32_t n = (uint32_t)count < 32 ? (uint32_t)count : 32;
    spartanport_edraw_ps_inputs[0] = n;
    memcpy(spartanport_edraw_ps_inputs + 1, (const void *)values, n * 4);
    spartanport_edraw_late_known |= 16;
    return 0;
}

/* The blend constants (0xa105..0xa108) have no copy in the engine context either: only the
 * material state setup 0x1aa4e0(ctx, material) writes them (0x239730), as material bytes
 * +0x16..+0x19 times the float 1/255, when material +0x10 or +0x11 is not 0xff. */
static const SpartanSignature spartanport_gnm_material_state_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 38 89 55 c4 49 89 f6 49 89 fd 48 8b 05 ?? ?? ?? ?? "
    "48 8b 00 48 89 45 d0 41 80 3e ff 0f 84",
    0};
enum { SPARTAN_GNM_MATERIAL_STATE_LENGTH = 8 }; /* push rbp; mov rbp, rsp; push r15; push r14 */
static __thread uint32_t spartanport_edraw_blend_constant[4];
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_emat_begin(uintptr_t cb, uintptr_t material) {
    (void)cb;
    const uint8_t *m = (const uint8_t *)material;
    if (m[0x10] == 0xff && m[0x11] == 0xff) return 0;
    for (int i = 0; i < 4; ++i) {
        const float value = (float)m[0x16 + i] * 0.003921568859368563f;
        memcpy(&spartanport_edraw_blend_constant[i], &value, 4);
    }
    spartanport_edraw_late_known |= 2;
    return 0;
}

/* The vertex shader's constant ring slot (input description +0xb) is written by 0x1a2bf0 on every
 * flush from a lock xadd on the ring (0x1a2d00) and kept nowhere: the site right after it (mov
 * [rbp-0xc0], rcx, 7 bytes; rcx the ring before, r13 the context, the stack 16-byte aligned) keeps
 * the value per thread, ring + the description's word at +0x1e (context +0x286) times 4. */
static const SpartanSignature spartanport_gnm_ring_site = {
    "41 0f b7 8d 6a 02 00 00 48 c1 e1 02 48 8d 05 ?? ?? ?? ?? f0 48 0f c1 48 50 48 89 8d 40 ff ff ff "
    "41 0f b6 9d 73 02 00 00 41 0f b7 85 86 02 00 00",
    25};
enum { SPARTAN_GNM_RING_LENGTH = 7 };
static __thread uint64_t spartanport_edraw_ring_slot;
static __attribute__((noinline, sysv_abi, unused)) void spartanport_ering_store(uintptr_t cb, uint64_t ring) {
    spartanport_edraw_ring_slot = ring + (uint64_t)*(const uint16_t *)(cb + 0x286) * 4;
}
static inline unsigned spartanport_ering_build_stub(unsigned char *out, const unsigned char *original,
                                                    uintptr_t store, uintptr_t resume) {
    static const unsigned char save[] = {
        0x50, 0x51, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, /* push rax..r11 */
        0x48, 0x83, 0xec, 0x08,                                                   /* sub rsp, 8 */
        0x4c, 0x89, 0xef,                                                         /* mov rdi, r13 */
        0x48, 0x89, 0xce,                                                         /* mov rsi, rcx */
        0x48, 0xb8};                                                              /* movabs rax, store */
    static const unsigned char restore[] = {
        0xff, 0xd0,                                                               /* call rax */
        0x48, 0x83, 0xc4, 0x08,                                                   /* add rsp, 8 */
        0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x5f, 0x5e, 0x5a, 0x59, 0x58, /* pop r11..rax */
        0xff, 0x25, 0, 0, 0, 0};                                                  /* jmp [rip+0] */
    unsigned n = 0;
    memcpy(out + n, original, SPARTAN_GNM_RING_LENGTH);
    n += SPARTAN_GNM_RING_LENGTH;
    memcpy(out + n, save, sizeof(save));
    n += sizeof(save);
    memcpy(out + n, &store, 8);
    n += 8;
    memcpy(out + n, restore, sizeof(restore));
    n += sizeof(restore);
    memcpy(out + n, &resume, 8);
    return n + 8;
}

/* 0x1a0320(context, stage, slot, count) writes the header of an inline user data write and returns
 * where its count values go; the caller fills them after the call (instance and bone V# in
 * 0x1a6d50, 0x1a5d30, 0x185680). The hook keeps the place per thread; the next draw copies the
 * values, by then written, into a per-thread mirror of the two stages' user data. */
static const SpartanSignature spartanport_gnm_user_data_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 41 89 cc 41 89 d7 41 89 f6 48 89 fb 45 89 e5 49 83 c5 02 "
    "48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 44 39 e9 73 11",
    0};
enum { SPARTAN_GNM_USER_DATA_LENGTH = 6, SPARTAN_UD_PENDING = 8 }; /* push rbp; mov rbp, rsp; push r15 */
typedef struct {
    const uint32_t *values;
    uint8_t stage, slot, count;
} SpartanUserDataWrite;
static __thread SpartanUserDataWrite spartanport_ud_pending[SPARTAN_UD_PENDING];
static __thread unsigned spartanport_ud_pending_count;
static __thread uint32_t spartanport_ud_mirror[2][16], spartanport_ud_mirror_known[2];
static uint64_t spartanport_ud_overflow;
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eud_begin(uintptr_t cb, uintptr_t stage,
                                                                                 uintptr_t slot, uintptr_t count) {
    (void)cb;
    if (stage > 1 || !count || slot + count > 16) return 0;
    return 1u | (uint32_t)stage << 1 | (uint32_t)slot << 8 | (uint32_t)count << 16;
}
static void spartanport_eud_note(uint64_t key, const uint32_t *values) {
    if (spartanport_ud_pending_count == SPARTAN_UD_PENDING) {
        __atomic_fetch_add(&spartanport_ud_overflow, 1, __ATOMIC_RELAXED);
        return;
    }
    SpartanUserDataWrite *w = &spartanport_ud_pending[spartanport_ud_pending_count++];
    w->values = values;
    w->stage = (uint8_t)(key >> 1 & 1);
    w->slot = (uint8_t)(key >> 8);
    w->count = (uint8_t)(key >> 16);
}
static __attribute__((noinline, sysv_abi, unused)) void spartanport_eud_end(uintptr_t cb, uint64_t key) {
    if (key) spartanport_eud_note(key, *(const uint32_t **)(cb + 0x10) - (uint8_t)(key >> 16));
}

/* The pixel shader's textures: 0x1a42b0(context, slot, texture) writes the texture's T# (8 dwords)
 * and S# (the 4 after them) to the slot's user data words at context +0xc2 and +0x142 (bit 15:
 * inline at user data bits 0-3), or the defaults at 0x14b9294 and 0x14b92b4 when the texture's
 * first dword is 0; 0x1a46a0(context, stage) writes the defaults to every slot neither bound
 * (stage +0x174, +0x17c) nor already written (+0x18c, +0x194). Both write the pixel shader's user
 * data whatever the stage. The values are known on entry, so the hooks fill the mirror there. */
static const SpartanSignature spartanport_gnm_texture_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 49 89 d7 41 89 f6 49 89 fd 4c 89 ff e8 ?? ?? ?? ?? "
    "49 8b 8d 40 02 00 00 4d 63 e6 43 0f b7 9c 65 c2 00",
    0};
static const SpartanSignature spartanport_gnm_texture_defaults_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 49 89 f7 49 89 fe 41 8b 87 8c 01 00 00 45 8b af 74 01 00 00 "
    "41 09 c5 41 83 fd ff 0f 84",
    0};
enum { SPARTAN_GNM_TEXTURE_LENGTH = 6 }; /* both: push rbp; mov rbp, rsp; push r15 */
static uintptr_t spartanport_edraw_image;
static inline void spartanport_ud_mirror_put(uint16_t word, const void *from, unsigned count) {
    if (word == 0xffff || !(word & 0x8000) || (word & 0xf) + count > 16) return;
    memcpy(&spartanport_ud_mirror[0][word & 0xf], from, count * 4);
    spartanport_ud_mirror_known[0] |= ((1u << count) - 1) << (word & 0xf);
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_etex_begin(uintptr_t cb, uintptr_t slot,
                                                                                  uintptr_t texture) {
    const int32_t k = (int32_t)slot;
    if (k < 0 || k > 15 || !texture) return 0;
    const int valid = *(const uint32_t *)texture != 0;
    spartanport_ud_mirror_put(*(const uint16_t *)(cb + 0xc2 + 2 * k),
                              valid ? (const void *)texture : (const void *)(spartanport_edraw_image + 0x14b9294), 8);
    spartanport_ud_mirror_put(*(const uint16_t *)(cb + 0x142 + 2 * k),
                              valid ? (const void *)(texture + 0x20) : (const void *)(spartanport_edraw_image + 0x14b92b4),
                              4);
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_etexdef_begin(uintptr_t cb, uintptr_t stage) {
    (void)cb;
    const uint32_t textures = ~(*(const uint32_t *)(stage + 0x174) | *(const uint32_t *)(stage + 0x18c));
    const uint32_t samplers = ~(*(const uint32_t *)(stage + 0x17c) | *(const uint32_t *)(stage + 0x194));
    for (int k = 0; k < 32; ++k) {
        if (textures >> k & 1) {
            spartanport_ud_mirror_put(*(const uint16_t *)(stage + 0x2a + 2 * k),
                                      (const void *)(spartanport_edraw_image + 0x14b9294), 8);
        }
        if (samplers >> k & 1) {
            spartanport_ud_mirror_put(*(const uint16_t *)(stage + 0xaa + 2 * k),
                                      (const void *)(spartanport_edraw_image + 0x14b92b4), 4);
        }
    }
    return 0;
}

/* A stage's user data as the engine left it, for the slots whose value the context still holds:
 * 16 values, then the mask of known slots (0x1a03d0, 0x1a2bf0). */
static inline void spartanport_edraw_put64(uint32_t *ud, uint32_t *known, unsigned slot, uint64_t value) {
    if (slot > 14) return;
    ud[slot] = (uint32_t)value;
    ud[slot + 1] = (uint32_t)(value >> 32);
    *known |= 3u << slot;
}
static inline void spartanport_edraw_put_vsharp(uint32_t *ud, uint32_t *known, uint16_t slot, uintptr_t from) {
    if (slot == 0xffff || !(slot & 0x8000) || (slot & 0xf) > 12) return;
    memcpy(ud + (slot & 0xf), (const void *)from, 16);
    *known |= 0xfu << (slot & 0xf);
}
static inline void spartanport_edraw_user_data(uintptr_t cb, uint32_t *out) {
    uint32_t *vs = out, *ps = out + 17;
    const uintptr_t vd = cb + 0x268, pd = cb + 0xa0, vo = *(const uintptr_t *)(cb + 0x260);
    const uint64_t vt = *(const uint64_t *)(cb + 0x408), pt = *(const uint64_t *)(cb + 0x240);
    for (unsigned i = 0; i < spartanport_ud_pending_count; ++i) {
        const SpartanUserDataWrite *w = &spartanport_ud_pending[i];
        memcpy(&spartanport_ud_mirror[w->stage][w->slot], w->values, (size_t)w->count * 4);
        spartanport_ud_mirror_known[w->stage] |= ((1u << w->count) - 1) << w->slot;
    }
    spartanport_ud_pending_count = 0;
    /* Stage 0 is the pixel shader, 1 the vertex shader (0x1a0320's numbering). */
    memcpy(vs, spartanport_ud_mirror[1], 64);
    vs[16] = spartanport_ud_mirror_known[1];
    memcpy(ps, spartanport_ud_mirror[0], 64);
    ps[16] = spartanport_ud_mirror_known[0];
    if (*(const uint8_t *)(vd + 0xd) != 0xff) spartanport_edraw_put64(vs, &vs[16], *(const uint8_t *)(vd + 0xd), vt);
    if (*(const uint8_t *)(vd + 0xb) != 0xff) {
        spartanport_edraw_put64(vs, &vs[16], *(const uint8_t *)(vd + 0xb), spartanport_edraw_ring_slot);
    }
    if (vo && *(const uint8_t *)(vd + 0xe) != 0xff) {
        /* The fetch shader's address, as 0x1a2bf0 computes it from the vertex shader object. */
        const uint32_t at = ((uint32_t)*(const uint8_t *)(vo + 0x24) + *(const uint8_t *)(vo + 3)) * 4 + 0x2b +
                            (uint32_t)*(const uint8_t *)(vo + 0x25) * 2;
        const uintptr_t header = *(const uint32_t *)(vo + (at & ~3u)) == 0xbeeb03ffu
                                     ? vo + (at & ~3u)
                                     : (uintptr_t)(*(const uint64_t *)(vo + 8) << 8);
        const uint64_t code = (uint64_t)*(const uint32_t *)(vo + 8) << 8 | (uint64_t)*(const uint32_t *)(vo + 0xc) << 40;
        spartanport_edraw_put64(vs, &vs[16], *(const uint8_t *)(vd + 0xe),
                                code + (uint64_t)*(const uint16_t *)(vo + 4) * 16 +
                                    (uint32_t)(*(const int32_t *)(header + 4) * 8 + 0x24));
    }
    spartanport_edraw_put_vsharp(vs, &vs[16], *(const uint16_t *)(vd + 0xe2), cb + 0x418);
    if (*(const uint8_t *)(pd + 0xd) != 0xff) spartanport_edraw_put64(ps, &ps[16], *(const uint8_t *)(pd + 0xd), pt);
    /* The four sub-tables (+0x7..+0xa, offsets in words at +0x16..+0x1c) inside each stage's table. */
    for (int k = 0; k < 4; ++k) {
        if (*(const uint8_t *)(pd + 7 + k) != 0xff) {
            spartanport_edraw_put64(ps, &ps[16], *(const uint8_t *)(pd + 7 + k),
                                    pt + (uint64_t)*(const uint16_t *)(pd + 0x16 + 2 * k) * 4);
        }
        if (*(const uint8_t *)(vd + 7 + k) != 0xff) {
            spartanport_edraw_put64(vs, &vs[16], *(const uint8_t *)(vd + 7 + k),
                                    vt + (uint64_t)*(const uint16_t *)(vd + 0x16 + 2 * k) * 4);
        }
    }
    spartanport_edraw_put_vsharp(ps, &ps[16], *(const uint16_t *)(pd + 0xe2), cb + 0x250);
}
/* Survey (check mode): how often each user data source of the stage input description is in use
 * (0x1a03d0 and 0x1a2bf0 write them): +0xd table, +0xf global, +0x7..+0xa sub-tables, +0x13 inline
 * constants, +0x100 shader buffer, +0xb constant ring, +0xe fetch shader, +0xe2 constant buffer
 * V#, +0x122 the 16 vertex V# slots. Bit 15 of a 16-bit slot word: written inline in user data. */
enum { SPARTAN_UD_SURVEY_FIELDS = 16 };
static uint64_t spartanport_ud_survey[2][SPARTAN_UD_SURVEY_FIELDS];
static void spartanport_edraw_survey(uintptr_t cb) {
    for (int s = 0; s < 2; ++s) {
        const uintptr_t d = cb + (s ? 0x268 : 0xa0), o = *(const uintptr_t *)(cb + (s ? 0x260 : 0x98));
        uint64_t *c = spartanport_ud_survey[s];
        const uint16_t buffer = *(const uint16_t *)(d + 0x100), cbuf = *(const uint16_t *)(d + 0xe2);
        const int hit[SPARTAN_UD_SURVEY_FIELDS] = {
            1,
            *(const uint8_t *)(d + 0xd) != 0xff,
            *(const uint8_t *)(d + 0xf) != 0xff,
            *(const uint8_t *)(d + 7) != 0xff,
            *(const uint8_t *)(d + 8) != 0xff,
            *(const uint8_t *)(d + 9) != 0xff,
            *(const uint8_t *)(d + 10) != 0xff,
            *(const uint8_t *)(d + 0x13) != 0xff,
            o && *(const uint16_t *)(o + 4) && buffer != 0xffff,
            o && *(const uint16_t *)(o + 4) && buffer != 0xffff && (buffer & 0x8000),
            *(const uint8_t *)(d + 0xb) != 0xff,
            *(const uint8_t *)(d + 0xe) != 0xff,
            cbuf != 0xffff,
            cbuf != 0xffff && (cbuf & 0x8000),
            0,
            0,
        };
        int slots = 0, inline_slots = 0;
        for (int k = 0; k < 16; ++k) {
            const uint16_t v = *(const uint16_t *)(d + 0x122 + 2 * k);
            slots += v != 0xffff;
            inline_slots += v != 0xffff && (v & 0x8000);
        }
        for (int i = 0; i < 14; ++i) {
            if (hit[i]) __atomic_fetch_add(&c[i], 1, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&c[14], (uint64_t)slots, __ATOMIC_RELAXED);
        __atomic_fetch_add(&c[15], (uint64_t)inline_slots, __ATOMIC_RELAXED);
    }
    if ((spartanport_ud_survey[1][0] & ((1u << 22) - 1)) == 0) {
        for (int s = 0; s < 2; ++s) {
            const uint64_t *c = spartanport_ud_survey[s];
            printf("Engine user data survey: %s draws %llu table %llu global %llu sub %llu/%llu/%llu/%llu inline "
                   "constants %llu shader buffer %llu (inline %llu) ring %llu fetch %llu constant V# %llu "
                   "(inline %llu) vertex V# slots %llu (inline %llu)\n",
                   s ? "vs" : "ps", (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
                   (unsigned long long)c[3], (unsigned long long)c[4], (unsigned long long)c[5],
                   (unsigned long long)c[6], (unsigned long long)c[7], (unsigned long long)c[8],
                   (unsigned long long)c[9], (unsigned long long)c[10], (unsigned long long)c[11],
                   (unsigned long long)c[12], (unsigned long long)c[13], (unsigned long long)c[14],
                   (unsigned long long)c[15]);
        }
        fflush(stdout);
    }
}
/* The engine's indexed draw (0x1a4960: flush 0x1a2bf0, then the index type, primitive and instance
 * packets, then drawIndex) gets its record NOP reserved on entry, before the flush; drawIndex fills
 * it with the dword distance to its draw packet, so stage A can apply the record and jump over the
 * flush's packets. A buffer switch in between (its end moved) leaves the reservation a plain NOP. */
static const SpartanSignature spartanport_gnm_indexed_draw_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 4c 89 45 d0 41 89 ce 41 89 d7 41 89 f5 48 89 fb 45 85 c9 "
    "45 0f 44 cf 44 89 ce",
    0};
enum { SPARTAN_GNM_INDEXED_DRAW_LENGTH = 6 }; /* push rbp; mov rbp, rsp; push r15 */
static __thread uint32_t *spartanport_edraw_slot;
static __thread uintptr_t spartanport_edraw_slot_cb, spartanport_edraw_slot_end;
/* The occlusion begins before a mesh part's draw (0x1a6d50: query 0x1a4e10 or predication 0x23b460,
 * then the index offset, then 0x1a4960 or drawIndex) reserve too, so the jump also covers them. */
static const SpartanSignature spartanport_gnm_query_begin_site = {
    "55 48 89 e5 53 50 48 89 f2 48 89 fb 31 c0 b9 10 00 00 00 48 89 d7 f3 48 ab be 02 00 00 00", 0};
static const SpartanSignature spartanport_gnm_predication_begin_site = {
    "55 48 89 e5 41 57 41 56 41 54 53 41 89 cf 89 d3 49 89 f4 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29", 0};
enum { SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH = 6 }; /* both: push rbp; mov rbp, rsp; one more push */
static __thread uint32_t spartanport_edraw_slot_auto; /* reserved by the rectangle funnel */
static uint64_t spartanport_eslot_reserve(uintptr_t cb, uint32_t extra);
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eslot_begin(uintptr_t cb) {
    return spartanport_eslot_reserve(cb, 0);
}
/* extra: dwords after the record (the depth funnel's register pairs). */
static uint64_t spartanport_eslot_reserve(uintptr_t cb, uint32_t extra) {
    spartanport_edraw_slot_auto = 0;
    if (!(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT)) return 0;
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    /* A slot reserved a few packets ago (the occlusion begin of this draw) is kept. */
    if (!extra && spartanport_edraw_slot && spartanport_edraw_slot_cb == cb &&
        *(uintptr_t *)(cb + 0x08) == spartanport_edraw_slot_end && cursor >= spartanport_edraw_slot &&
        cursor - spartanport_edraw_slot <= 1 + SPARTAN_EDRAW_WORDS + 64)
        return 0;
    spartanport_edraw_slot = NULL;
    const uint32_t words = SPARTAN_EDRAW_WORDS + extra;
    /* Room for the funnel's packets up to its draw too: a buffer switch in between would leave the
     * reservation a plain NOP (1024 dwords: shortcut, sized by eye from the flush, raise if the
     * switch count stays high). */
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < words + 1 + 1024) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, words + 1 + 1024, *(uintptr_t *)(cb + 0x20))) return 0;
        cursor = *(uint32_t **)(cb + 0x10);
    }
    cursor[0] = 0xc0001000u | (words - 1) << 16; /* type 3 NOP */
    cursor[1] = 0;                               /* not a record until filled */
    *(uint32_t **)(cb + 0x10) = cursor + 1 + words;
    spartanport_edraw_slot = cursor;
    spartanport_edraw_slot_cb = cb;
    spartanport_edraw_slot_end = *(uintptr_t *)(cb + 0x08);
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) void spartanport_eslot_end(uintptr_t cb, uint64_t unused) {
    (void)cb;
    (void)unused;
    spartanport_edraw_slot = NULL;
    spartanport_edraw_slot_auto = 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eslot_auto_begin(uintptr_t cb) {
    spartanport_eslot_begin(cb);
    spartanport_edraw_slot_auto = spartanport_edraw_slot != NULL;
    return 0;
}
/* Stage 3, full-screen funnel (0x1a3430(context, flags)): no flush, it writes its state with the Gnm
 * writers directly (pixel shader 0x23a6a0, vertex shader 0x23a710, target mask 0x239650, blend
 * 0x2396c0, render control 0x23ae10, depth control 0x2398d0), none of it kept in the context. While
 * its reservation is open those writers note their arguments here, and the draw's record takes
 * them. Bit 0 of the known mask: pixel shader, 1 vertex shader, 2 mask, 3 and 4 blend of targets 0
 * and 1, 5 render control, 6 depth control; bit 31: something the record cannot carry (decoded). */
static __thread uint32_t spartanport_efs_open, spartanport_efs_known;
static __thread uintptr_t spartanport_efs_ps, spartanport_efs_vs;
static __thread uint32_t spartanport_efs_mask, spartanport_efs_blend[2], spartanport_efs_render, spartanport_efs_depth;
static const SpartanSignature spartanport_gnm_set_ps_site = {
    "55 48 89 e5 41 56 53 49 89 f6 48 89 fb 48 8b 43 08 48 8b 7b 10 48 29 f8 48 c1 e8 02 83 f8 27 77 ?? "
    "48 8b 53 20 be 28 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 7b 10 be 28 00 00 00 4c 89 f2 e8",
    0};
static const SpartanSignature spartanport_gnm_set_vs_site = {
    "55 48 89 e5 41 57 41 56 53 50 41 89 d6 49 89 f7 48 89 fb 48 8b 43 08 48 8b 7b 10 48 29 f8 48 c1 e8 02 "
    "83 f8 1c 77 ?? 48 8b 53 20 be 1d 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 7b 10 be 1d 00 00 00 "
    "4c 89 fa 44 89 f1 e8",
    0};
#define SPARTAN_GNM_ONE_REG_HEAD                                                                                 \
    "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? "        \
    "48 8b 53 20 be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 "
static const SpartanSignature spartanport_gnm_target_mask_site = {
    SPARTAN_GNM_ONE_REG_HEAD "c7 00 00 69 01 c0 c7 40 04 8e 00 00 00 44 89 70 08", 0};
static const SpartanSignature spartanport_gnm_depth_control_site = {
    SPARTAN_GNM_ONE_REG_HEAD "41 81 e6 ff 07 70 c0 c7 00 00 69 01 c0 c7 40 04 00 02 00 00", 0};
static const SpartanSignature spartanport_gnm_render_control_site = {
    SPARTAN_GNM_ONE_REG_HEAD "41 81 e6 ff 0f 00 00 c7 00 00 69 01 c0 c7 40 04 00 00 00 00", 0};
static const SpartanSignature spartanport_gnm_blend_site = {
    "55 48 89 e5 41 57 41 56 53 50 41 89 d6 41 89 f7 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 "
    "83 f9 02 77 ?? 48 8b 53 20 be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 81 e6 ff 1f ff ff "
    "c7 00 00 69 01 c0 41 81 c7 e0 01",
    0};
enum { SPARTAN_GNM_WRITER_LENGTH = 6 }; /* all six: push rbp; mov rbp, rsp; push r14 or r15 */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_ps_begin(uintptr_t cb, uintptr_t regs) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    /* The null pixel shader (depth-only full-screen draws): bit 8, the record's bit 1024. */
    spartanport_efs_ps = regs;
    spartanport_efs_known = (spartanport_efs_known & ~257u) | (regs ? 1u : 256u);
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_vs_begin(uintptr_t cb, uintptr_t regs,
                                                                                    uintptr_t modifier) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    spartanport_efs_vs = regs;
    spartanport_efs_known |= regs && !(uint32_t)modifier ? 2u : 1u << 31;
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_mask_begin(uintptr_t cb, uintptr_t mask) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    spartanport_efs_mask = (uint32_t)mask;
    spartanport_efs_known |= 4;
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_blend_begin(uintptr_t cb, uintptr_t target,
                                                                                       uintptr_t value) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    if ((uint32_t)target < 2) {
        spartanport_efs_blend[(uint32_t)target] = (uint32_t)value & 0xffff1fffu;
        spartanport_efs_known |= 8u << (uint32_t)target;
    } else {
        spartanport_efs_known |= 1u << 31;
    }
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_render_begin(uintptr_t cb, uintptr_t value) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    spartanport_efs_render = (uint32_t)value & 0xfffu;
    spartanport_efs_known |= 32;
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_depth_begin(uintptr_t cb, uintptr_t value) {
    (void)cb;
    if (!spartanport_efs_open) return 0;
    spartanport_efs_depth = (uint32_t)value & 0xc07007ffu;
    spartanport_efs_known |= 64;
    return 0;
}
static __thread uint32_t spartanport_efs_color[4], spartanport_efs_color_slot;
/* The funnel's entry: the reservation, then the pixel user data slot at 0x14b976a (bit 15: inline)
 * that gets its clear color's buffer V# when flags & 0xf (0x237eb0, the color copied to the ring). */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_begin(uintptr_t cb, uintptr_t flags) {
    spartanport_eslot_auto_begin(cb);
    spartanport_efs_open = spartanport_edraw_slot != NULL;
    spartanport_efs_known = 0;
    /* The V# itself comes from the builder's hook: the ring cursor moves under other threads. */
    spartanport_efs_color_slot = 0xff;
    if (spartanport_efs_open && (flags & 0xf)) {
        const uint16_t word = *(const uint16_t *)(spartanport_edraw_image + 0x14b976a);
        if (word != 0xffff && (word & 0x8000) && (word & 0xf) <= 12) spartanport_efs_color_slot = word & 0xf;
    }
    return 0;
}
/* 0x237eb0(dst, address, size): the buffer V# builder (also called per draw by 0x1a03d0 and
 * 0x1a23d0, hence the cheap test first). */
static const SpartanSignature spartanport_gnm_buffer_vsharp_site = {
    "89 37 48 c1 ee 20 81 e6 ff 0f 00 00 81 ce 00 00 10 00 89 77 04 c7 47 0c ac 7f 07 20 83 c2 0f c1 ea 04 "
    "89 57 08 c3",
    0};
enum { SPARTAN_GNM_BUFFER_VSHARP_LENGTH = 6 }; /* mov [rdi], esi; shr rsi, 32 */
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_efs_vsharp_begin(uintptr_t dst, uintptr_t at,
                                                                                        uintptr_t size) {
    (void)dst;
    if (!spartanport_efs_open || spartanport_efs_color_slot == 0xff) return 0;
    spartanport_efs_color[0] = (uint32_t)at;
    spartanport_efs_color[1] = ((uint32_t)((uint64_t)at >> 32) & 0xfff) | 0x100000u;
    spartanport_efs_color[2] = ((uint32_t)size + 0xf) >> 4;
    spartanport_efs_color[3] = 0x20077facu;
    spartanport_efs_known |= 128;
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) void spartanport_efs_end(uintptr_t cb, uint64_t unused) {
    spartanport_eslot_end(cb, unused);
    spartanport_efs_open = 0;
}
/* Stage 3, depth funnel 0x1a3bf0(context, depth object, depth target, rectangle): every register it
 * writes before its draw follows from its arguments and its constants (0x35a924..0x35a970), so its
 * entry computes them as its Gnm writers would and the record carries them as pairs (pairs only,
 * bit 512): the metadata flush EventWrite 0x2c, ignored by decoding too, the depth control 0, the
 * depth target (0x239dd0), viewport (0x23ac00), 0xa206, guard band (0x239b30, 0x239bb0, 0x239c30),
 * screen scissor (0x23ad00), render control (0x23ae10), override (0x23a580, only when the target is
 * not the object), color control (0x239850), the null pixel shader, the vertex shader at
 * *0x14b9368 + 8 and the primitive (0x239f80). Its EOP and wait come after the draw (decoded). */
static __thread uint32_t spartanport_edepth_open, spartanport_edepth_pairs[SPARTAN_EDRAW_PAIRS_WORDS];
static inline void spartanport_edepth_put(uint32_t reg, uint32_t value) {
    uint32_t *p = spartanport_edepth_pairs;
    if (p[0] < SPARTAN_EDRAW_PAIRS_MAX) {
        p[1 + 2 * p[0]] = reg;
        p[2 + 2 * p[0]] = value;
        ++p[0];
    }
}
static inline float spartanport_image_float(uint64_t at) {
    float f;
    memcpy(&f, (const void *)(spartanport_edraw_image + at), 4);
    return f;
}
static inline uint32_t spartanport_float_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static inline float spartanport_bits_float(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_edepth_begin(uintptr_t cb, uintptr_t object,
                                                                                     uintptr_t target, uintptr_t rect) {
    spartanport_eslot_reserve(cb, SPARTAN_EDRAW_PAIRS_WORDS);
    spartanport_edraw_slot_auto = spartanport_edraw_slot != NULL;
    spartanport_edepth_open = spartanport_edraw_slot != NULL;
    if (!spartanport_edepth_open) return 0;
    spartanport_edepth_pairs[0] = 0;
    spartanport_edepth_put(0xa200, 0);
    uint32_t t[13];
    memcpy(t, (const void *)target, sizeof(t));
    t[4] = *(const uint32_t *)(object + 8);
    t[5] = *(const uint32_t *)(object + 0xc);
    if (t[2] || t[3]) {
        for (uint32_t i = 0; i < 8; ++i) spartanport_edepth_put(0xa010 + i, t[i]);
        spartanport_edepth_put(0xa00f, t[11]);
        spartanport_edepth_put(0xa002, t[8]);
        spartanport_edepth_put(0xa005, t[9]);
        spartanport_edepth_put(0xa2af, t[10]);
    } else {
        spartanport_edepth_put(0xa010, 0);
        spartanport_edepth_put(0xa011, 0);
    }
    const int16_t *r = (const int16_t *)rect;
    const int32_t x = r[0], y = r[1];
    const uint32_t w = (uint16_t)r[2], h = (uint16_t)r[3];
    /* One operation per statement: no contraction into FMA, as the engine's code has none. */
    const float half = spartanport_image_float(0x35a924), one = spartanport_image_float(0x35a928);
    const float sixteenth = spartanport_image_float(0x35a92c), sixteen = spartanport_image_float(0x35a930);
    const float limit = spartanport_image_float(0x35a934), adjust = spartanport_image_float(0x35a938);
    const uint32_t abs_mask = *(const uint32_t *)(spartanport_edraw_image + 0x35a970);
    float sx = (float)w;
    sx = sx * half;
    float sy = (float)h;
    sy = sy * half;
    float ox = (float)(uint32_t)x; /* movsx into eax, then cvtsi2ss from rax: unsigned 32 bits */
    ox = ox + sx;
    float oy = (float)(uint32_t)y;
    oy = oy + sy;
    spartanport_edepth_put(0xa0b4, 0);
    spartanport_edepth_put(0xa0b5, spartanport_float_bits(one));
    spartanport_edepth_put(0xa10f, spartanport_float_bits(sx));
    spartanport_edepth_put(0xa110, spartanport_float_bits(ox));
    spartanport_edepth_put(0xa111, spartanport_float_bits(sy));
    spartanport_edepth_put(0xa112, spartanport_float_bits(oy));
    spartanport_edepth_put(0xa113, 0x3f000000u);
    spartanport_edepth_put(0xa114, 0x3f000000u);
    spartanport_edepth_put(0xa206, 0x43fu & 0xf3fu);
    float rx = sixteenth * ox;
    rx = rx + half;
    rx = __builtin_floorf(rx);
    float ry = sixteenth * oy;
    ry = ry + half;
    ry = __builtin_floorf(ry);
    spartanport_edepth_put(0xa08d, ((uint32_t)(int32_t)ry & 0x1fc) << 16 | ((uint32_t)(int32_t)rx & 0x1fc));
    float gx = rx * sixteen;
    gx = ox - gx;
    gx = spartanport_bits_float(spartanport_float_bits(gx) & abs_mask);
    gx = limit - gx;
    gx = gx / spartanport_bits_float(spartanport_float_bits(sx) & abs_mask);
    gx = gx + adjust;
    float gy = ry * sixteen;
    gy = oy - gy;
    gy = spartanport_bits_float(spartanport_float_bits(gy) & abs_mask);
    gy = limit - gy;
    gy = gy / spartanport_bits_float(spartanport_float_bits(sy) & abs_mask);
    gy = gy + adjust;
    spartanport_edepth_put(0xa2fa, spartanport_float_bits(gy));
    spartanport_edepth_put(0xa2fc, spartanport_float_bits(gx));
    spartanport_edepth_put(0xa2fb, spartanport_float_bits(one));
    spartanport_edepth_put(0xa2fd, spartanport_float_bits(one));
    spartanport_edepth_put(0xa00c, (uint32_t)y << 16 | ((uint32_t)x & 0xffff));
    spartanport_edepth_put(0xa00d, h << 16 | (w & 0xffff));
    spartanport_edepth_put(0xa000, 0x60u & 0xfffu);
    if (target != object) spartanport_edepth_put(0xa003, 0xf8000000u & 0xf8000040u);
    spartanport_edepth_put(0xa202, 0xccu << 16);
    spartanport_edepth_put(0x2c08, 0); /* sceGnmSetPsShader(null) */
    spartanport_edepth_put(0x2c09, 0);
    spartanport_edepth_put(0xa203, 0);
    const uintptr_t vs_object = *(const uintptr_t *)(spartanport_edraw_image + 0x14b9368);
    const uint32_t *vs = (const uint32_t *)(vs_object + 8);
    if (!vs_object || vs[1]) { /* no record: the slot stays a plain NOP, the draw is decoded */
        spartanport_edepth_open = 0;
        return 0;
    }
    spartanport_edepth_put(0x2c48, vs[0]); /* sceGnmSetVsShader, modifier 0 */
    spartanport_edepth_put(0x2c49, 0);
    spartanport_edepth_put(0x2c4a, vs[2]);
    spartanport_edepth_put(0x2c4b, vs[3]);
    spartanport_edepth_put(0xa207, vs[6]);
    spartanport_edepth_put(0xa1b1, vs[4]);
    spartanport_edepth_put(0xa1c3, vs[5]);
    spartanport_edepth_put(0xc242, 0x11u & 0x3fu);
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) void spartanport_edepth_end(uintptr_t cb, uint64_t unused) {
    spartanport_eslot_end(cb, unused);
    spartanport_edepth_open = 0;
}
/* Stage 4: the Gnm register writers called outside the funnels (polygon offset clamp 0x23b040,
 * front 0x23b110, back 0x23b180, viewport 0x23ac00, VTE control 0x23adb0, guard band offset
 * 0x239b30 and clips 0x239bb0/0x239c30, screen scissor 0x23ad00, render override 0x23a580, color
 * control 0x239850; then AA config 0x23b270, mode control 0x23b1f0, 0xa2de 0x23b0a0, 0xa205 0x23afb0, 0xa200
 * zero 0x2399a0; then AA sample locations 0x23b310, colour target 0x239cd0, depth target 0x239dd0).
 * SPARTAN_ENGINE_DRAW_STATE=1: each writes a state NOP (the magic, then the
 * (register, value) pairs it would write) and the original is skipped; "check": the original runs
 * after the NOP too, and stage A compares the two. Not while a record is open on that buffer: only
 * held packets may lie between a reservation and its draw. */
static uint32_t spartanport_estate_mode; /* 0 off, 1 replace, 2 check */
enum { SPARTAN_ESTATE_WRITERS = 31 };
static uint64_t spartanport_estate_put(uintptr_t cb, const uint32_t *pairs, uint32_t n) {
    if (!spartanport_estate_mode || !(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT) ||
        spartanport_efs_open || spartanport_edepth_open ||
        (spartanport_edraw_slot && spartanport_edraw_slot_cb == cb))
        return 0;
    const uint32_t words = 1 + 2 * n;
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    /* 32 more: the original's packets in check mode stay right after the NOP. */
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < 1 + words + 32) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, 1 + words + 32, *(uintptr_t *)(cb + 0x20))) return 0;
        cursor = *(uint32_t **)(cb + 0x10);
    }
    cursor[0] = 0xc0001000u | (words - 1) << 16; /* type 3 NOP */
    cursor[1] = SPARTAN_ESTATE_MAGIC;
    memcpy(cursor + 2, pairs, 8 * n);
    *(uint32_t **)(cb + 0x10) = cursor + 1 + words;
    return spartanport_estate_mode == 1;
}
#define SPARTAN_ESTATE_HOOK __attribute__((noinline, sysv_abi, unused)) uint64_t
static SPARTAN_ESTATE_HOOK spartanport_estate_clamp(uintptr_t cb, float f) {
    const uint32_t p[] = {0xa2df, spartanport_float_bits(f)};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_front(uintptr_t cb, float a, float b) {
    const uint32_t p[] = {0xa2e0, spartanport_float_bits(a), 0xa2e1, spartanport_float_bits(b)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_back(uintptr_t cb, float a, float b) {
    const uint32_t p[] = {0xa2e2, spartanport_float_bits(a), 0xa2e3, spartanport_float_bits(b)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_viewport(uintptr_t cb, uint32_t i, const uint32_t *scale,
                                                       const uint32_t *offset, float zmin, float zmax) {
    const uint32_t p[] = {0xa0b4 + 2 * i, spartanport_float_bits(zmin), 0xa0b5 + 2 * i, spartanport_float_bits(zmax),
                          0xa10f + 6 * i, scale[0], 0xa110 + 6 * i, offset[0], 0xa111 + 6 * i, scale[1],
                          0xa112 + 6 * i, offset[1], 0xa113 + 6 * i, scale[2], 0xa114 + 6 * i, offset[2]};
    return spartanport_estate_put(cb, p, 8);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_vte(uintptr_t cb, uint32_t v) {
    const uint32_t p[] = {0xa206, v & 0xf3fu};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_guard_offset(uintptr_t cb, uint32_t x, uint32_t y) {
    const uint32_t p[] = {0xa08d, (y & 0x1fcu) << 16 | (x & 0x1fcu)};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_clip_a(uintptr_t cb, float x0, float x1) {
    const uint32_t p[] = {0xa2fa, spartanport_float_bits(x1), 0xa2fc, spartanport_float_bits(x0)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_clip_b(uintptr_t cb, float x0, float x1) {
    const uint32_t p[] = {0xa2fb, spartanport_float_bits(x1), 0xa2fd, spartanport_float_bits(x0)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_scissor(uintptr_t cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    const uint32_t p[] = {0xa00c, b << 16 | (a & 0xffffu), 0xa00d, d << 16 | (c & 0xffffu)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_override(uintptr_t cb, uint32_t v) {
    const uint32_t p[] = {0xa003, v & 0xf8000040u};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_color(uintptr_t cb, uint32_t a, uint32_t b) {
    const uint32_t p[] = {0xa202, (a & 7u) << 4 | (b & 0xffu) << 16};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_aa_config(uintptr_t cb, uint32_t a, uint32_t b) {
    const uint32_t p[] = {0xa2f8, (a & 7u) << 20 | (a & 7u) | (b & 0xfu) << 13};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_mode_control(uintptr_t cb, uint32_t a, uint32_t b) {
    const uint32_t p[] = {0xa292, (b * 2u & 2u) | (a & 1u)};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_table_2de(uintptr_t cb, uint32_t i) {
    uint32_t v; /* the writer's table at 0x3668e0, indexed by its argument */
    memcpy(&v, (const void *)(spartanport_edraw_image + 0x3668e0 + (uint64_t)i * 4), 4);
    const uint32_t p[] = {0xa2de, v};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_a205(uintptr_t cb, uint32_t v) {
    const uint32_t p[] = {0xa205, v & 0x393fffu};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_a200_zero(uintptr_t cb) {
    const uint32_t p[] = {0xa200, 0};
    return spartanport_estate_put(cb, p, 1);
}
/* The target writers check their target with engine functions first (the callees of their calls,
 * read from the code at install: 0x202ad0 colour, 0x1f5950 and 0x213ad0 depth); the hooks call the
 * same. Both also write a NOP with one target dword after the registers, the extent hint stage A
 * sizes the target with (last_cb_extent, last_db_extent): it goes in the NOP as a pseudo register. */
typedef int(__attribute__((sysv_abi)) * SpartanTargetCheck)(const void *target);
static SpartanTargetCheck spartanport_estate_color_valid, spartanport_estate_depth_valid[2];
static SPARTAN_ESTATE_HOOK spartanport_estate_aa_locations(uintptr_t cb, const uint32_t *v) {
    uint32_t p[36];
    for (uint32_t i = 0; i < 16; ++i) {
        p[2 * i] = 0xa2fe + i;
        p[2 * i + 1] = v[i];
    }
    p[32] = 0xa2f5, p[33] = v[16], p[34] = 0xa2f6, p[35] = v[17];
    return spartanport_estate_put(cb, p, 18);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_color_target(uintptr_t cb, uint32_t slot, const uint32_t *t) {
    uint32_t p[24];
    if (!t || !spartanport_estate_color_valid(t)) {
        p[0] = 0xa31c + 15 * slot, p[1] = 0;
        return spartanport_estate_put(cb, p, 1);
    }
    for (uint32_t i = 0; i < 11; ++i) {
        p[2 * i] = 0xa318 + 15 * slot + i;
        p[2 * i + 1] = t[i];
    }
    /* the original's trailing NOP: the target's extent hint, which stage A sizes the image with */
    p[22] = SPARTAN_ESTATE_CB_EXTENT + (slot & 7), p[23] = t[6];
    return spartanport_estate_put(cb, p, 12);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_depth_target(uintptr_t cb, const uint32_t *t) {
    uint32_t p[26];
    if (!t || (!spartanport_estate_depth_valid[0](t) && !spartanport_estate_depth_valid[1](t))) {
        p[0] = 0xa010, p[1] = 0, p[2] = 0xa011, p[3] = 0, p[4] = SPARTAN_ESTATE_DB_EXTENT, p[5] = 0;
        return spartanport_estate_put(cb, p, 3);
    }
    for (uint32_t i = 0; i < 8; ++i) {
        p[2 * i] = 0xa010 + i;
        p[2 * i + 1] = t[i];
    }
    p[16] = 0xa00f, p[17] = t[11], p[18] = 0xa002, p[19] = t[8];
    p[20] = 0xa005, p[21] = t[9], p[22] = 0xa2af, p[23] = t[10];
    p[24] = SPARTAN_ESTATE_DB_EXTENT, p[25] = t[12]; /* the original's trailing NOP: the extent hint */
    return spartanport_estate_put(cb, p, 13);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_blend_constant(uintptr_t cb, float r, float g, float b, float a) {
    const uint32_t p[] = {0xa105, spartanport_float_bits(r), 0xa106, spartanport_float_bits(g),
                          0xa107, spartanport_float_bits(b), 0xa108, spartanport_float_bits(a)};
    return spartanport_estate_put(cb, p, 4);
}
/* The clip control writer 0x23af00 keeps its conference hook (the record's clip) and writes the NOP too. */
static SPARTAN_ESTATE_HOOK spartanport_estate_clip(uintptr_t cb, uint32_t v) {
    spartanport_eclip_begin(cb, v);
    const uint32_t p[] = {0xa204, v & 0xf7fe03fu};
    return spartanport_estate_put(cb, p, 1);
}
/* The pixel shader's texture binder 0x1a42b0(context, slot, texture), done here whole: the T# (or the
 * defaults at 0x14b9294 when the engine check 0x202ad0 says no) and the S# (or 0x14b92b4) go to the
 * slot's user data words: memory slots (bit 15 clear) written as the engine does, inline ones (bit
 * 15, user data bits 0-3) as pairs of the pixel shader's user data 0x2c0c..; then the bound masks at
 * context +0x224 and +0x22c. The conference mirror (spartanport_etex_begin) is noted first. */
static SpartanTargetCheck spartanport_estate_texture_valid;
static SPARTAN_ESTATE_HOOK spartanport_estate_texture(uintptr_t cb, uint32_t slot, const uint32_t *texture) {
    spartanport_etex_begin(cb, slot, (uintptr_t)texture);
    const int valid = spartanport_estate_texture_valid(texture);
    const int k = (int32_t)slot;
    uint32_t p[24], n = 0;
    const uint16_t words[2] = {*(const uint16_t *)(cb + 0xc2 + 2 * k), *(const uint16_t *)(cb + 0x142 + 2 * k)};
    const uint32_t *from[2] = {valid ? texture : (const uint32_t *)(spartanport_edraw_image + 0x14b9294),
                               valid ? texture + 8 : (const uint32_t *)(spartanport_edraw_image + 0x14b92b4)};
    for (int s = 0; s < 2; ++s) {
        const uint16_t w = words[s];
        const uint32_t count = s ? 4 : 8;
        if (w == 0xffff) {
            if (s) break;
            continue;
        }
        if (!(w & 0x8000)) {
            uint32_t *dst = (uint32_t *)(*(uintptr_t *)(cb + 0x240) + (uintptr_t)(w & 0x3fff) * 4);
            if (!dst) {
                if (s) break;
                continue;
            }
            memcpy(dst, from[s], count * 4);
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                p[2 * n] = 0x2c0c + (w & 0xfu) + i;
                p[2 * n + 1] = from[s][i];
                ++n;
            }
        }
        *(uint32_t *)(cb + (s ? 0x22c : 0x224)) |= 1u << (k & 31);
    }
    return spartanport_estate_put(cb, p, n);
}
/* The inline user data writer 0x1a0320(context, stage, slot, count) as a range NOP: [magic, first
 * register, count values], returning where the caller puts the values, as the original does. Replace
 * mode only (in check mode nothing would compare the values). On refusal the original writes at the
 * cursor once it has the space, so the space is made here and the mirror notes cursor + 2. */
static SPARTAN_ESTATE_HOOK spartanport_estate_user_data(uintptr_t cb, uintptr_t stage, uintptr_t slot, uintptr_t count) {
    const uint64_t key = spartanport_eud_begin(cb, stage, slot, count);
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    const uint32_t words = 2 + (uint32_t)count;
    if (key && spartanport_estate_mode == 1 &&
        (__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT) &&
        !spartanport_efs_open && !spartanport_edepth_open && !(spartanport_edraw_slot && spartanport_edraw_slot_cb == cb)) {
        if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < 1 + words) {
            if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, 1 + words, *(uintptr_t *)(cb + 0x20))) return 0;
            cursor = *(uint32_t **)(cb + 0x10);
        }
        cursor[0] = 0xc0001000u | (words - 1) << 16; /* type 3 NOP */
        cursor[1] = SPARTAN_ESTATE_RANGE_MAGIC;
        cursor[2] = (stage ? 0x2c4cu : 0x2c0cu) + (uint32_t)slot; /* user data VS_0 / PS_0 */
        *(uint32_t **)(cb + 0x10) = cursor + 1 + words;
        spartanport_eud_end(cb, key);
        return (uint64_t)(uintptr_t)(cursor + 3);
    }
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < words) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, words, *(uintptr_t *)(cb + 0x20))) return 0;
        cursor = *(uint32_t **)(cb + 0x10);
    }
    if (key) spartanport_eud_note(key, cursor + 2);
    return 0;
}
/* The full-screen funnel's one-register writers keep their record notes (spartanport_efs_*_begin;
 * inside the funnel the put refuses and the original writes) and write the NOP outside it. */
static SPARTAN_ESTATE_HOOK spartanport_estate_target_mask(uintptr_t cb, uint32_t v) {
    spartanport_efs_mask_begin(cb, v);
    const uint32_t p[] = {0xa08e, v};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_blend_control(uintptr_t cb, uint32_t target, uint32_t v) {
    spartanport_efs_blend_begin(cb, target, v);
    const uint32_t p[] = {0xa1e0 + target, v & 0xffff1fffu};
    return target < 8 ? spartanport_estate_put(cb, p, 1) : 0;
}
/* Depth bounds 0x239a00(cb, min, max), depth clear 0x239a70(cb, depth), stencil clear 0x239ad0(cb, s). */
static SPARTAN_ESTATE_HOOK spartanport_estate_depth_bounds(uintptr_t cb, float min, float max) {
    const uint32_t p[] = {0xa008, spartanport_float_bits(min), 0xa009, spartanport_float_bits(max)};
    return spartanport_estate_put(cb, p, 2);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_depth_clear(uintptr_t cb, float depth) {
    const uint32_t p[] = {0xa00b, spartanport_float_bits(depth)};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_stencil_clear(uintptr_t cb, uint32_t v) {
    const uint32_t p[] = {0xa00a, v & 0xffu};
    return spartanport_estate_put(cb, p, 1);
}
/* The compute program 0x23a7f0(cb, registers): sceGnmSetCsShader writes the shader's COMPUTE_PGM_LO/HI,
 * RSRC1/2 and NUM_THREAD_X/Y/Z (its 25 dwords end in a NOP); the NOP's pairs instead (stage A sends
 * them to cs_state). A shader address above 40 bits: the original (which refuses it). */
static SPARTAN_ESTATE_HOOK spartanport_estate_cs_program(uintptr_t cb, const uint32_t *r) {
    if (r[1]) return 0;
    const uint32_t p[] = {0x2e0c, r[0], 0x2e0d, 0, 0x2e12, r[2], 0x2e13, r[3],
                          0x2e07, r[4], 0x2e08, r[5], 0x2e09, r[6]};
    return spartanport_estate_put(cb, p, 7);
}
/* The user data binder 0x1a03d0(cb, slots, shader, stage, memory, inline values) for compute (stage 6,
 * user data 0x2e40..; other stages: the original). Its SetShReg packets as pairs: +0xd the memory
 * address, +0xf the global at 0x14b92c8, +0x7..+0xa memory + offset (+0x16..+0x1c), the shader's
 * buffer V# (0x237eb0's form) at +0x100 (bit 15 clear: into memory, done after the NOP), +0x13 the
 * +0x14 inline values. */
static SPARTAN_ESTATE_HOOK spartanport_estate_cs_user_data(uintptr_t cb, uintptr_t slots, uintptr_t shader,
                                                           uint32_t stage, uint64_t memory, const uint32_t *values) {
    if (stage != 6) return 0;
    const uint8_t *b = (const uint8_t *)slots;
    uint32_t p[2 * 32], n = 0;
#define SPARTAN_UD_PUT(reg, v) do { p[2 * n] = 0x2e40u + (reg); p[2 * n + 1] = (v); ++n; } while (0)
#define SPARTAN_UD_PUT64(reg, v) do { SPARTAN_UD_PUT(reg, (uint32_t)(v)); SPARTAN_UD_PUT((reg) + 1, (uint32_t)((v) >> 32)); } while (0)
    if (b[0xd] != 0xff) SPARTAN_UD_PUT64(b[0xd], memory);
    if (b[0xf] != 0xff) SPARTAN_UD_PUT64(b[0xf], *(const uint64_t *)(spartanport_edraw_image + 0x14b92c8));
    for (int k = 0; k < 4; ++k)
        if (b[7 + k] != 0xff) SPARTAN_UD_PUT64(b[7 + k], memory + (uint64_t)*(const uint16_t *)(slots + 0x16 + 2 * k) * 4);
    uint32_t vsharp[4], *vdst = NULL;
    const uint16_t vcount = *(const uint16_t *)(shader + 4), w = *(const uint16_t *)(slots + 0x100);
    if (vcount && w != 0xffff) {
        const uint64_t object = *(const uint64_t *)(shader + 8) * 0x100;
        const uint64_t at = object + (uint32_t)(*(const int32_t *)(object + 4) * 8 + 0x24);
        vsharp[0] = (uint32_t)at;
        vsharp[1] = ((uint32_t)(at >> 32) & 0xfff) | 0x100000u;
        vsharp[2] = ((uint32_t)vcount * 16 + 0xf) >> 4;
        vsharp[3] = 0x20077facu;
        if (w & 0x8000)
            for (uint32_t i = 0; i < 4; ++i) SPARTAN_UD_PUT((w & 0xfu) + i, vsharp[i]);
        else
            vdst = (uint32_t *)(uintptr_t)(memory + (uint64_t)(w & 0x3fff) * 4);
    }
    if (b[0x13] != 0xff) {
        const uint32_t c = b[0x14];
        if (!c || c > 16) return 0;
        for (uint32_t i = 0; i < c; ++i) SPARTAN_UD_PUT(b[0x13] + i, values[i]);
    }
#undef SPARTAN_UD_PUT64
#undef SPARTAN_UD_PUT
    if (!n || !spartanport_estate_put(cb, p, n)) return 0;
    if (vdst) memcpy(vdst, vsharp, 16);
    return 1;
}
/* Stage 6: the sync writers as sync NOPs (SPARTAN_ENGINE_SYNC=1: their packets are skipped and stage A
 * signals from the NOP; "check": the packet follows and stage A compares): end of pipe 0x23b6f0(cb,
 * event, cache, address, data select, data) and with interrupt 0x23b7c0 (same arguments), end of
 * shader 0x23bb80(cb, event, address, data). Refused like the state NOPs (records open on the buffer). */
static uint32_t spartanport_esync_mode; /* 0 off, 1 replace, 2 check */
static uint64_t spartanport_esync_put(uintptr_t cb, const uint32_t *w, uint32_t packet_words) {
    if (!spartanport_esync_mode || !(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT) ||
        spartanport_efs_open || spartanport_edepth_open || (spartanport_edraw_slot && spartanport_edraw_slot_cb == cb))
        return 0;
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    /* packet_words more: the original's packet in check mode stays right after the NOP. */
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < 1 + SPARTAN_SYNC_WORDS + packet_words) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, 1 + SPARTAN_SYNC_WORDS + packet_words, *(uintptr_t *)(cb + 0x20))) return 0;
        cursor = *(uint32_t **)(cb + 0x10);
    }
    cursor[0] = 0xc0001000u | (SPARTAN_SYNC_WORDS - 1) << 16; /* type 3 NOP */
    cursor[1] = SPARTAN_SYNC_MAGIC;
    memcpy(cursor + 2, w, 4 * (SPARTAN_SYNC_WORDS - 1));
    *(uint32_t **)(cb + 0x10) = cursor + 1 + SPARTAN_SYNC_WORDS;
    return spartanport_esync_mode == 1;
}
static uint64_t spartanport_esync_eop_any(uintptr_t cb, uint32_t event, uint64_t address, uint32_t data_sel,
                                          uint64_t data, uint32_t int_sel) {
    const uint32_t w[] = {SPARTAN_SYNC_EOP, (uint32_t)address & 0xfffffff8u, (uint32_t)(address >> 32) & 0xffffu,
                          data_sel & 7u, (uint32_t)data, (uint32_t)(data >> 32), int_sel | (event & 0x3fu) << 8};
    return spartanport_esync_put(cb, w, 6);
}
static SPARTAN_ESTATE_HOOK spartanport_esync_eop(uintptr_t cb, uint32_t event, uint32_t cache, uint64_t address,
                                                 uint32_t data_sel, uint64_t data) {
    (void)cache;
    return spartanport_esync_eop_any(cb, event, address, data_sel, data, 0);
}
static SPARTAN_ESTATE_HOOK spartanport_esync_eop_irq(uintptr_t cb, uint32_t event, uint32_t cache, uint64_t address,
                                                     uint32_t data_sel, uint64_t data) {
    (void)cache;
    return spartanport_esync_eop_any(cb, event, address, data_sel, data, 2); /* interrupt when written */
}
static SPARTAN_ESTATE_HOOK spartanport_esync_eos(uintptr_t cb, uint32_t event, uint64_t address, uint32_t data) {
    const uint32_t w[] = {SPARTAN_SYNC_EOS, (uint32_t)address & 0xfffffffcu, (uint32_t)(address >> 32) & 0xffu,
                          2 /* signal fence */, data, 0, (event & 0x3fu) << 8 | (*(uint32_t *)(cb + 0x28) & 2u) << 16};
    return spartanport_esync_put(cb, w, 5);
}
/* WAIT_REG_MEM 0x23b8b0(cb, address, mask, function, reference): an address above 0xffff is memory. */
static SPARTAN_ESTATE_HOOK spartanport_esync_wait(uintptr_t cb, uint64_t address, uint32_t mask, uint32_t function,
                                                  uint32_t reference) {
    const uint32_t memory = address > 0xffff;
    const uint32_t w[] = {SPARTAN_SYNC_WAIT, (uint32_t)address & (memory ? 0xfffffffcu : 0xffffu),
                          (uint32_t)(address >> 32) & 0xffffu, memory << 4 | (function & 7u), reference, mask, 0};
    return spartanport_esync_put(cb, w, 7);
}
/* ACQUIRE_MEM 0x23b9c0(cb, flags, size, ...) and 0x23a940 (with base and size): stage A ignores the
 * packet, so replace mode drops it. */
static SPARTAN_ESTATE_HOOK spartanport_esync_acquire(uintptr_t cb) {
    (void)cb;
    return spartanport_esync_mode == 1 && (__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_render_control(uintptr_t cb, uint32_t v) {
    spartanport_efs_render_begin(cb, v);
    const uint32_t p[] = {0xa000, v & 0xfffu};
    return spartanport_estate_put(cb, p, 1);
}
static SPARTAN_ESTATE_HOOK spartanport_estate_depth_control(uintptr_t cb, uint32_t v) {
    spartanport_efs_depth_begin(cb, v);
    const uint32_t p[] = {0xa200, v & 0xc07007ffu};
    return spartanport_estate_put(cb, p, 1);
}
#undef SPARTAN_ESTATE_HOOK
static const SpartanSignature spartanport_estate_sites[SPARTAN_ESTATE_WRITERS] = {
    {"55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? c5 fa 11 45 f4 48 8b 53 20 be 03 "
     "00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 45 f4 c7 00 00 69 01 c0 c7 40 04 df 02 00 00 c5 fa 11 40 08",
     0},
    {"5d c3 66 66 66 66 66 2e 0f 1f 84 00 00 00 00 00 55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 "
     "83 f9 03 77 ?? c5 fa 11 45 f0 c5 fa 11 4d f4 48 8b 53 20 be 04 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa",
     16},
    {"5b 5d c3 0f 1f 44 00 00 55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 03 77 ?? c5 fa 11 "
     "45 f0 c5 fa 11 4d f4 48 8b 53 20 be 04 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 4d f4 c5 fa 10 45 f0",
     8},
    {"55 48 89 e5 41 57 41 56 41 54 53 48 83 ec 10 49 89 cf 49 89 d4 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 "
     "e9 02 83 f9 0b 77 ?? c5 fa 11 45 d8 c5 fa 11 4d dc 48 8b 53 20 be 0c 00 00 00 48 89 df ff 53 18 84 c0 0f 84 ?? ?? ?? ??",
     0},
    {"55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 8b 53 20 be 03 00 "
     "00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 81 e6 3f 0f 00 00 c7 00 00 69 01 c0 c7 40 04 06 02 00 00 44 89 70 08",
     0},
    {"55 48 89 e5 41 57 41 56 53 50 89 d3 41 89 f7 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 49 8b "
     "56 20 be 03 00 00 00 4c 89 f7 41 ff 56 18 84 c0 74 ?? 49 8b 46 10 41 81 e7 fc 01 00 00 c1 e3 10 81 e3 00 00 fc 01 44 09",
     0},
    {"0f 1f 84 00 00 00 00 00 55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 05 77 ?? c5 fa 11 "
     "4d f0 c5 fa 11 45 f4 48 8b 53 20 be 06 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 45 f4 c5 fa 10 4d f0",
     8},
    {"08 5b 5d c3 0f 1f 40 00 55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 05 77 ?? c5 fa 11 "
     "4d f0 c5 fa 11 45 f4 48 8b 53 20 be 06 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 45 f4 c5 fa 10 4d f0",
     8},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 45 89 c6 41 89 cc 41 89 d7 41 89 f5 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 "
     "48 c1 e9 02 83 f9 03 77 ?? 48 8b 53 20 be 04 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 0f b7 cd 41 c1 e7 10",
     0},
    {"55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 8b 53 20 be 03 00 "
     "00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 81 e6 40 00 00 f8 c7 00 00 69 01 c0 c7 40 04 03 00 00 00 44 89 70 08",
     0},
    {"55 48 89 e5 41 57 41 56 53 50 41 89 d7 89 f3 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 49 8b "
     "56 20 be 03 00 00 00 4c 89 f7 41 ff 56 18 84 c0 74 ?? 49 8b 46 10 41 c1 e7 10 41 81 e7 00 00 ff 00 c1 e3 04 83 e3 70 44",
     0},
    {"55 48 89 e5 41 57 41 56 53 50 41 89 d6 41 89 f7 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 "
     "8b 53 20 be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 83 e7 07 41 83 e6 0f 41 c1 e6 0d 44 89 f9 c1 e1 14",
     0},
    {"55 48 89 e5 41 57 41 56 53 50 89 d3 41 89 f7 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 49 8b "
     "56 20 be 03 00 00 00 4c 89 f7 41 ff 56 18 84 c0 74 ?? 49 8b 46 10 41 83 e7 01 01 db 83 e3 02 44 09 fb c7 00 00 69 01 c0",
     0},
    {"55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 8b 53 20 be 03 00 "
     "00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 44 89 f1 48 8d 15 ?? ?? ?? ?? 8b 0c 8a c7 00 00 69 01 c0 c7 40 04 de 02",
     0},
    {"55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 8b 53 20 be 03 00 "
     "00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 41 81 e6 ff 3f 39 00 c7 00 00 69 01 c0 c7 40 04 05 02 00 00 44 89 70 08",
     0},
    {"55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? 48 8b 53 20 be 03 00 00 00 48 89 "
     "df ff 53 18 84 c0 74 ?? 48 8b 43 10 c7 00 00 69 01 c0 c7 40 04 00 02 00 00 c7 40 08 00 00 00 00 48 83 c0 0c 48 89 43 10",
     0},
    {"55 48 89 e5 41 56 53 48 89 f3 49 89 fe 49 8b 4e 08 49 8b 46 10 48 29 c1 48 c1 e9 02 83 f9 15 77 ?? 49 8b 56 20 be 16 "
     "00 00 00 4c 89 f7 41 ff 56 18 84 c0 0f 84 ?? ?? ?? ?? 49 8b 46 10 48 b9 00 69 10 c0 fe 02 00 00 48 89 08 48 8b 4b 38 48 89",
     0},
    {"55 48 89 e5 41 57 41 56 53 50 48 89 d3 41 89 f7 49 89 fe be 03 00 00 00 48 85 db 74 ?? 48 89 df e8 ?? ?? ?? ?? 85 c0 b8 "
     "0f 00 00 00 be 03 00 00 00 0f 45 f0 49 8b 46 08 49 2b 46 10 48 c1 e8 02 39 f0 73 ?? 49 8b 56 20 4c 89 f7 41 ff 56 18 84",
     0},
    {"55 48 89 e5 41 56 53 48 89 f3 49 89 fe be 06 00 00 00 48 85 db 74 ?? 48 89 df e8 ?? ?? ?? ?? be 18 00 00 00 85 c0 75 ?? "
     "48 89 df e8 ?? ?? ?? ?? 85 c0 b8 18 00 00 00 be 06 00 00 00 0f 45 f0 49 8b 46 08 49 2b 46 10 48 c1 e8 02 39 f0 73 ?? 49",
     0},
    {"55 48 89 e5 53 48 83 ec 18 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 05 77 ?? c5 fa 11 45 e8 c5 fa 11 "
     "4d ec c5 fa 11 55 f0 c5 fa 11 5d f4 48 8b 53 20 be 06 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 5d f4",
     0},
    /* depth bounds: its own bytes match the polygon offset writers up to the 80-byte limit, so the
     * pattern starts in the function before it */
    {"48 83 c4 08 5b 5d c3 66 0f 1f 84 00 00 00 00 00 55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 "
     "48 c1 e9 02 83 f9 03 77 ?? c5 fa 11 45 f0 c5 fa 11 4d f4 48 8b 53 20 be 04 00 00 00 48 89 df ff 53 18 84 c0 "
     "74 ?? 48 8b 43 10",
     16},
    {"55 48 89 e5 53 50 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 02 77 ?? c5 fa 11 45 f4 48 8b 53 20 "
     "be 03 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 c5 fa 10 45 f4 c7 00 00 69 01 c0 c7 40 04 0b 00 00 00",
     0},
    {SPARTAN_GNM_ONE_REG_HEAD "41 0f b6 ce c7 00 00 69 01 c0 c7 40 04 0a 00 00 00", 0},
    {"55 48 89 e5 41 56 53 49 89 f6 48 89 fb 48 8b 43 08 48 8b 7b 10 48 29 f8 48 c1 e8 02 83 f8 18 77 ?? 48 8b 53 20 "
     "be 19 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 7b 10 be 19 00 00 00 4c 89 f2 e8",
     0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 38 4c 89 4d a8 41 89 ce 48 89 55 b0 49 89 f7 49 89 fd "
     "41 0f b6 5f 0d 81 fb ff 00 00 00 74 ?? 49 8b 4d 08 49 8b 45 10 48 29 c1 48 c1 e9 02 83 f9 03 77 ?? "
     "49 8b 55 20 be 04 00 00 00 4c 89 ef",
     0},
    /* EOP 0x23b6f0; the one with the interrupt (0x23b7c0) differs at the jz (74 7a). */
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 44 89 c3 49 89 cd 41 89 d4 41 89 f6 49 89 ff 49 8b 4f 08 "
     "49 8b 47 10 48 29 c1 48 c1 e9 02 83 f9 05 77 ?? 4c 89 4d d0 49 8b 57 20 be 06 00 00 00 4c 89 ff "
     "41 ff 57 18 84 c0 74 74",
     0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 44 89 c3 49 89 cd 41 89 d4 41 89 f6 49 89 ff 49 8b 4f 08 "
     "49 8b 47 10 48 29 c1 48 c1 e9 02 83 f9 05 77 ?? 4c 89 4d d0 49 8b 57 20 be 06 00 00 00 4c 89 ff "
     "41 ff 57 18 84 c0 74 7a",
     0},
    /* EOS 0x23bb80 and ACQUIRE_MEM 0x23b9c0 */
    {"55 48 89 e5 41 57 41 56 41 54 53 41 89 ce 49 89 d4 41 89 f7 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 "
     "48 c1 e9 02 83 f9 04 77 ?? 48 8b 53 20 be 05 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 "
     "8b 4b 28 83 e1 02 81 c9 00 48 03 c0",
     0},
    {"55 48 89 e5 41 57 41 56 41 54 53 41 89 ce 89 d3 41 89 f4 49 89 ff 49 8b 4f 08 49 8b 47 10 48 29 c1 "
     "48 c1 e9 02 83 f9 06 77 ?? 49 8b 57 20 be 07 00 00 00 4c 89 ff 41 ff 57 18 84 c0 74 ?? 49 8b 47 10 "
     "44 89 e1 83 e1 0b c1 e1 0f",
     0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 45 89 cd 44 89 c3 41 89 ce 41 89 d4 49 89 ff 49 8b 4f 08 "
     "49 8b 47 10 48 29 c1 48 c1 e9 02 83 f9 06 77 ?? 89 75 d4 49 8b 57 20 be 07 00 00 00 4c 89 ff "
     "41 ff 57 18 84 c0 74",
     0},
    /* WAIT_REG_MEM 0x23b8b0 */
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 45 89 c6 41 89 cd 41 89 d7 49 89 f4 48 89 fb 48 8b 4b 08 "
     "48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 06 77 ?? 48 8b 53 20 be 07 00 00 00 48 89 df ff 53 18 84 c0 "
     "74 ?? 48 8b 43 10",
     0}};
static const uintptr_t spartanport_estate_hooks[SPARTAN_ESTATE_WRITERS] = {
    (uintptr_t)spartanport_estate_clamp,   (uintptr_t)spartanport_estate_front,
    (uintptr_t)spartanport_estate_back,    (uintptr_t)spartanport_estate_viewport,
    (uintptr_t)spartanport_estate_vte,     (uintptr_t)spartanport_estate_guard_offset,
    (uintptr_t)spartanport_estate_clip_a,  (uintptr_t)spartanport_estate_clip_b,
    (uintptr_t)spartanport_estate_scissor, (uintptr_t)spartanport_estate_override,
    (uintptr_t)spartanport_estate_color,       (uintptr_t)spartanport_estate_aa_config,
    (uintptr_t)spartanport_estate_mode_control, (uintptr_t)spartanport_estate_table_2de,
    (uintptr_t)spartanport_estate_a205,         (uintptr_t)spartanport_estate_a200_zero,
    (uintptr_t)spartanport_estate_aa_locations, (uintptr_t)spartanport_estate_color_target,
    (uintptr_t)spartanport_estate_depth_target, (uintptr_t)spartanport_estate_blend_constant,
    (uintptr_t)spartanport_estate_depth_bounds, (uintptr_t)spartanport_estate_depth_clear,
    (uintptr_t)spartanport_estate_stencil_clear, (uintptr_t)spartanport_estate_cs_program,
    (uintptr_t)spartanport_estate_cs_user_data, (uintptr_t)spartanport_esync_eop,
    (uintptr_t)spartanport_esync_eop_irq,       (uintptr_t)spartanport_esync_eos,
    (uintptr_t)spartanport_esync_acquire,       (uintptr_t)spartanport_esync_acquire,
    (uintptr_t)spartanport_esync_wait};
/* The rel32 calls of the colour and depth target writers (offsets from their entries). */
enum { SPARTAN_ESTATE_COLOR = 17, SPARTAN_ESTATE_DEPTH = 18, SPARTAN_ESTATE_BLEND = 19 };
static inline uintptr_t spartanport_call_target(const unsigned char *call) {
    int32_t rel;
    memcpy(&rel, call + 1, 4);
    return (uintptr_t)(call + 5) + (intptr_t)rel;
}
/* All but the blend constant writer: push rbp; mov rbp, rsp; then push rbx; push rax, or one push of
 * r14 or r15. The blend constant writer: push rbp; mov rbp, rsp; push rbx (5 bytes). */
enum { SPARTAN_ESTATE_LENGTH = 6 };
/* Wrapper that may skip the original: saves the arguments, calls hook(same arguments); rax != 0:
 * return it (the hook wrote the state), else restore and jump to the original (trampoline).
 *   push rbp; mov rbp, rsp; push rdi..r9; sub rsp, 128; save xmm0..7; call hook; restore
 *   add rsp, 128; pop r9..rdi; pop rbp; test rax, rax; jnz ret; jmp [rip] original; ret */
static inline void spartanport_skip_wrapper(unsigned char *out, unsigned char *trampoline, const unsigned char *prologue,
                                            unsigned length, uintptr_t resume, uintptr_t hook) {
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(trampoline, prologue, length);
    memcpy(trampoline + length, jump, sizeof(jump));
    memcpy(trampoline + length + sizeof(jump), &resume, 8);
    unsigned n = 0;
#define EMIT(...) do { const unsigned char b[] = {__VA_ARGS__}; memcpy(out + n, b, sizeof(b)); n += sizeof(b); } while (0)
#define EMIT64(v) do { const uintptr_t v64 = (v); memcpy(out + n, &v64, 8); n += 8; } while (0)
    EMIT(0x55, 0x48, 0x89, 0xe5);
    EMIT(0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51);
    EMIT(0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00);
    for (unsigned x = 0; x < 8; ++x) EMIT(0xf3, 0x0f, 0x7f, (unsigned char)(0x44 | x << 3), 0x24, (unsigned char)(16 * x));
    EMIT(0x48, 0xb8); EMIT64(hook); EMIT(0xff, 0xd0);
    for (unsigned x = 0; x < 8; ++x) EMIT(0xf3, 0x0f, 0x6f, (unsigned char)(0x44 | x << 3), 0x24, (unsigned char)(16 * x));
    EMIT(0x48, 0x81, 0xc4, 0x80, 0x00, 0x00, 0x00);
    EMIT(0x41, 0x59, 0x41, 0x58, 0x59, 0x5a, 0x5e, 0x5f, 0x5d);
    EMIT(0x48, 0x85, 0xc0, 0x75, 0x0e);                               /* test rax, rax; jnz +14 */
    EMIT(0xff, 0x25, 0, 0, 0, 0); EMIT64((uintptr_t)trampoline);      /* jmp [rip]: the original */
    EMIT(0xc3);
#undef EMIT
#undef EMIT64
}
/* Stage 3: the rectangle funnel (0x1a4a30) has the indexed draw's shape (the flush 0x1a2bf0, 0x1a46a0,
 * primitive, instance count) but ends in the Gnm drawIndexAuto 0x23a050(context, count). Its entry
 * reserves the record like 0x1a4960; the draw fills it, never inline (no reservation: plain decoding). */
static const SpartanSignature spartanport_gnm_draw_auto_site = {
    "55 48 89 e5 41 56 53 41 89 f6 48 89 fb 48 8b 4b 08 48 8b 43 10 48 29 c1 48 c1 e9 02 83 f9 04 77 ?? "
    "48 8b 53 20 be 05 00 00 00 48 89 df ff 53 18 84 c0 74 ?? 48 8b 43 10 8b 4b 28 83 e1 01 81 c9 00 2d 01 c0",
    0};
enum { SPARTAN_GNM_DRAW_AUTO_LENGTH = 7 }; /* push rbp; mov rbp, rsp; push r14; push rbx */
static uint64_t spartanport_edraw_fill(uintptr_t cb, uintptr_t indices, int inline_fallback);
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_eauto_begin(uintptr_t cb, uintptr_t count) {
    (void)count;
    return spartanport_edraw_slot && spartanport_edraw_slot_auto ? spartanport_edraw_fill(cb, 0, 0) : 0;
}
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_edraw_begin(
    uintptr_t cb, uintptr_t count, uintptr_t indices) {
    (void)count;
    spartanport_edraw_survey(cb);
    return spartanport_edraw_fill(cb, indices, 1);
}
static uint64_t spartanport_edraw_fill(uintptr_t cb, uintptr_t indices, int inline_fallback) {
    const uint32_t primitive = *(const uint8_t *)(cb + 0x70), index_size = *(const uint8_t *)(cb + 0x71);
    if (!(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT)) return 0;
    const uintptr_t ps = *(const uintptr_t *)(cb + 0x98), vs = *(const uintptr_t *)(cb + 0x260);
    uint32_t words[SPARTAN_EDRAW_WORDS] = {
        SPARTAN_EDRAW_MAGIC,
        *(const uint32_t *)(cb + 0x4c) & 0x393fffu,
        *(const uint32_t *)(cb + 0x54) & 0xc07007ffu,
        *(const uint32_t *)(cb + 0x58),
        *(const uint32_t *)(cb + 0x60) & 0xffffffu,
        *(const uint8_t *)(cb + 0x6c) * *(const uint32_t *)(cb + 0x68),
        primitive & 0x3f,
        index_size,
        ps ? *(const uint32_t *)(ps + 8) : 0,
        ps ? *(const uint32_t *)(ps + 0xc) : 0,
        vs ? *(const uint32_t *)(vs + 8) : 0,
        vs ? *(const uint32_t *)(vs + 0xc) : 0,
        (uint32_t)indices & ~1u,
        (uint32_t)(indices >> 32),
        /* The resource table's user data slot (0xff: none) and address, per stage: the stage's
         * input description at +0xa0 (pixel) and +0x268 (vertex), slot byte at +0xd; the table
         * at +0x240 and +0x408 (0x1a03d0 writes them). */
        *(const uint8_t *)(cb + 0xa0 + 0xd),
        (uint32_t)*(const uint64_t *)(cb + 0x240),
        (uint32_t)(*(const uint64_t *)(cb + 0x240) >> 32),
        *(const uint8_t *)(cb + 0x268 + 0xd),
        (uint32_t)*(const uint64_t *)(cb + 0x408),
        (uint32_t)(*(const uint64_t *)(cb + 0x408) >> 32),
    };
    /* The shader objects' Gnm stage register blocks (spartanport_edraw_ps_regs and _vs_regs). */
    if (ps) memcpy(words + 20, (const void *)(ps + 8), 12 * 4);
    if (vs) memcpy(words + 32, (const void *)(vs + 8), 7 * 4);
    /* Target 0's blend control as 0x1a2bf0 writes it: +0x48 with the enable bit (30) from bit 0 of
     * +0x6d. */
    words[39] = ((*(const uint32_t *)(cb + 0x48) & ~(1u << 30)) | (uint32_t)(*(const uint8_t *)(cb + 0x6d) & 1) << 30) &
                0xffff1fffu;
    words[40] = spartanport_edraw_index_offset;
    words[41] = spartanport_edraw_occlusion;
    memcpy(words + 42, spartanport_edraw_blend_constant, 16);
    /* The flush writes the blend of every target in +0x68 even when +0x6c turns color writes off
     * (target mask 0): bits 32 and 64 say targets 0 and 1 were written anyway. */
    words[46] = spartanport_edraw_late_known | (*(const uint32_t *)(cb + 0x68) ? 32u : 0u) |
                (*(const uint32_t *)(cb + 0x68) >> 4 ? 64u : 0u);
    /* Target 1's blend (0x2396c0 in the same loop, enable from bit 1 of +0x6d) and the back stencil
     * reference (0x2397c0 writes +0x58 to 0xa10c and 0xa10d). */
    words[47] = ((*(const uint32_t *)(cb + 0x48) & ~(1u << 30)) | (uint32_t)(*(const uint8_t *)(cb + 0x6d) >> 1 & 1) << 30) &
                0xffff1fffu;
    words[48] = *(const uint32_t *)(cb + 0x58);
    words[49] = spartanport_edraw_instances;
    words[50] = spartanport_edraw_clip;
    memcpy(words + 51, spartanport_edraw_ps_inputs, sizeof(spartanport_edraw_ps_inputs));
    spartanport_edraw_user_data(cb, words + 84);
    if (spartanport_efs_open) {
        /* A full-screen draw: the state its writers noted replaces the context's. */
        const uint32_t k = spartanport_efs_known;
        spartanport_efs_open = 0;
        if (k & 1u << 31 || !(k & 2) || !(k & 257)) {
            spartanport_edraw_slot = NULL;
            spartanport_edraw_slot_auto = 0;
            return 0;
        }
        if (k & 1) memcpy(words + 20, (const void *)spartanport_efs_ps, 12 * 4);
        memcpy(words + 32, (const void *)spartanport_efs_vs, 7 * 4);
        if (k & 4) words[5] = spartanport_efs_mask;
        if (k & 8) words[39] = spartanport_efs_blend[0];
        if (k & 16) words[47] = spartanport_efs_blend[1];
        if (k & 64) words[2] = spartanport_efs_depth;
        words[SPARTAN_EDRAW_RENDER_WORD] = spartanport_efs_render;
        if (k & 128) {
            memcpy(words + 84 + 17 + spartanport_efs_color_slot, spartanport_efs_color, 16); /* pixel user data */
            words[84 + 17 + 16] |= 0xfu << spartanport_efs_color_slot;
        }
        words[46] = (spartanport_edraw_late_known & ~96u) | (k & 8 ? 32u : 0u) | (k & 16 ? 64u : 0u) |
                    (k & 32 ? 128u : 0u) | (k & 256 ? (uint32_t)SPARTAN_EDRAW_NULL_PS : 0u);
    }
    /* The depth funnel's record: only its pairs (computed at its entry) are the draw's state. */
    const uint32_t depth = spartanport_edepth_open;
    spartanport_edepth_open = 0;
    if (depth) words[46] = SPARTAN_EDRAW_PAIRS_ONLY;
    uint32_t *cursor = *(uint32_t **)(cb + 0x10);
    uint32_t *slot = spartanport_edraw_slot;
    spartanport_edraw_slot = NULL;
    spartanport_edraw_slot_auto = 0;
    if (slot && spartanport_edraw_slot_cb == cb && *(uintptr_t *)(cb + 0x08) == spartanport_edraw_slot_end &&
        cursor > slot && cursor - slot < 0x10000 &&
        (!depth || (slot[0] >> 16 & 0x3fff) + 1 >= (uint32_t)SPARTAN_EDRAW_WORDS + (uint32_t)SPARTAN_EDRAW_PAIRS_WORDS)) {
        /* Only packets stage A may jump over lie between: the held state packets, plain NOPs, the
         * predication (ignored there) and the occlusion control and dumps (the record carries the
         * dumps' addresses). Anything else keeps the record right before the draw. */
        const uint32_t *p = slot + 1 + (slot[0] >> 16 & 0x3fff) + 1;
        uint32_t dumps = 0, ok = 1;
        while (ok && p < cursor) {
            const uint32_t header = p[0], op = header >> 8 & 0xff, size = (header >> 16 & 0x3fff) + 2;
            if (header >> 30 != 3) break;
            switch (op) {
            case 0x69: case 0x76: case 0x79: case 0x2a: case 0x2f: case 0x20: /* registers, predication */
                break;
            case 0x10: /* NOP: not a SpartanPort marker */
                ok = size < 2 || p[1] >> 16 != 0x5350;
                break;
            case 0x46: /* EventWrite: occlusion control 0x138, dump 0x139 */
                if (size == 4 && p[1] == 0x139 && dumps < SPARTAN_EDRAW_MAX_DUMPS) {
                    words[SPARTAN_EDRAW_DUMP_WORD + 1 + 2 * dumps] = p[2];
                    words[SPARTAN_EDRAW_DUMP_WORD + 2 + 2 * dumps] = p[3];
                    ++dumps;
                } else {
                    ok = (size == 4 && p[1] == 0x138) || (depth && size == 2 && (p[1] & 0x3f) == 0x2c);
                }
                break;
            default:
                ok = 0;
            }
            p += size;
        }
        if (ok && p == cursor) {
            words[SPARTAN_EDRAW_SKIP_WORD] = (uint32_t)(cursor - slot);
            words[SPARTAN_EDRAW_DUMP_WORD] = dumps;
            memcpy(slot + 1, words, sizeof(words));
            if (depth) memcpy(slot + 1 + SPARTAN_EDRAW_WORDS, spartanport_edepth_pairs, sizeof(spartanport_edepth_pairs));
            return 0;
        }
        for (uint32_t i = 0; i < 1 + 2 * SPARTAN_EDRAW_MAX_DUMPS; ++i) words[SPARTAN_EDRAW_DUMP_WORD + i] = 0;
    }
    if (!inline_fallback) return 0;
    if ((uint64_t)(*(uint32_t **)(cb + 0x08) - cursor) < SPARTAN_EDRAW_WORDS + 1) {
        if (!(*(SpartanCbSpace *)(cb + 0x18))(cb, SPARTAN_EDRAW_WORDS + 1, *(uintptr_t *)(cb + 0x20))) return 0;
        cursor = *(uint32_t **)(cb + 0x10);
    }
    cursor[0] = 0xc0001000u | (uint32_t)(SPARTAN_EDRAW_WORDS - 1) << 16; /* type 3 NOP */
    memcpy(cursor + 1, words, sizeof(words));
    *(uint32_t **)(cb + 0x10) = cursor + 1 + SPARTAN_EDRAW_WORDS;
    return 0;
}

static inline uint32_t spartanport_native_pass(uint64_t ps_hash) {
    return ps_hash == 0xd19858a2525ec988ull ? SPARTAN_NATIVE_BLOOM_UPSAMPLE : SPARTAN_NATIVE_NONE;
}

/* Marks the draws of a native pass; any other draw is left exactly as the engine writes it. */
/* SPARTAN_NATIVE_SURVEY=rect (measurement, roadmap 9.3 phase 1): the rectangle funnel's calls by
 * pixel shader, with their primitive and vertex bytes, every 2^16 calls. The funnel runs on the
 * game's render thread only. */
static void spartanport_rect_survey(uint64_t ps_hash, uintptr_t primitive, uintptr_t bytes) {
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("SPARTAN_NATIVE_SURVEY");
        on = v && !strcmp(v, "rect");
    }
    if (!on) return;
    enum { SLOTS = 256 };
    static struct { uint64_t hash, calls; uint32_t primitive, bytes; } slots[SLOTS];
    static uint64_t total;
    unsigned i = (unsigned)(ps_hash * 0x9e3779b97f4a7c15ull >> 56);
    for (unsigned n = 0; n < SLOTS && slots[i].calls && slots[i].hash != ps_hash; ++n) i = (i + 1) % SLOTS;
    if (!slots[i].calls) {
        slots[i].hash = ps_hash;
        slots[i].primitive = (uint32_t)primitive;
        slots[i].bytes = (uint32_t)bytes;
    }
    if (slots[i].hash == ps_hash) ++slots[i].calls;
    if (++total & 0xffff) return;
    printf("Native rect survey: %llu calls;", (unsigned long long)total);
    for (unsigned k = 0; k < SLOTS; ++k) {
        if (slots[k].calls) {
            printf(" ps %016llx x%llu prim %u bytes %u,", (unsigned long long)slots[k].hash,
                   (unsigned long long)slots[k].calls, slots[k].primitive, slots[k].bytes);
        }
    }
    printf("\n");
}

static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_rect_begin(
    uintptr_t cb, uintptr_t primitive, uintptr_t vertices, uintptr_t bytes) {
    if (!(__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & SPARTAN_NATIVE_MESH_BIT)) return 0;
    const uintptr_t ps = *(const uintptr_t *)(cb + SPARTAN_RECT_PS);
    if (!ps) return 0;
    const uintptr_t code = (uintptr_t)*(const uint32_t *)(ps + 8) << 8 | (uintptr_t)*(const uint32_t *)(ps + 0xc) << 40;
    const uint64_t ps_hash = spartanport_shader_hash(code);
    spartanport_rect_survey(ps_hash, primitive, bytes);
    if (bytes > SPARTAN_NATIVE_VERTEX_BYTES) return 0;
    const uint32_t pass = spartanport_native_pass(ps_hash);
    if (pass == SPARTAN_NATIVE_NONE) return 0;
    uint64_t seq;
    SpartanNativeRect *e = spartanport_native_reserve(&spartanport_native_queue, &seq);
    e->ps_hash = ps_hash;
    e->pass = pass;
    e->primitive = (uint32_t)primitive;
    e->vertex_bytes = (uint32_t)bytes;
    memcpy(e->vertices, (const void *)vertices, bytes);
    spartanport_native_publish(e, seq);
    spartanport_mesh_marker(cb, SPARTAN_RECT_BEGIN_MAGIC, seq + 1);
    return seq + 1;
}

static __attribute__((noinline, sysv_abi, unused)) void spartanport_rect_end(uintptr_t cb, uint64_t key) {
    if (key) spartanport_mesh_marker(cb, SPARTAN_RECT_END_MAGIC, key);
}

/* Wrapper that replaces a funnel's entry. On entry rsp is 8 mod 16.
 *   push rbp; mov rbp, rsp; push rdi..r9; save xmm0..7 (float arguments, if any);
 *   begin(rdi..r8); restore xmm0..7; pop r9..rdi
 *   push rdi; push rax (key)                           [rbp-8] cb, [rbp-16] key
 *   sub rsp, 8 when the stack arguments are odd (alignment)
 *   push the stack arguments again; call the original (moved prologue, then jmp back)
 *   add rsp, their size; mov rdi, [rbp-8]; mov rsi, [rbp-16]; push rax; push rax; end(rdi, rsi)
 *   pop rax; pop rax; leave; ret
 * Returns the stub's size; the trampoline is built at `trampoline`. */
static inline unsigned spartanport_funnel_wrapper(unsigned char *out, unsigned char *trampoline,
                                                  const unsigned char *prologue, unsigned length,
                                                  uintptr_t resume, uintptr_t begin, uintptr_t end,
                                                  unsigned stack_args) {
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(trampoline, prologue, length);
    memcpy(trampoline + length, jump, sizeof(jump));
    memcpy(trampoline + length + sizeof(jump), &resume, 8);
    const uintptr_t original = (uintptr_t)trampoline;
    unsigned n = 0;
#define EMIT(...) do { const unsigned char b[] = {__VA_ARGS__}; memcpy(out + n, b, sizeof(b)); n += sizeof(b); } while (0)
#define EMIT64(v) do { const uintptr_t v64 = (v); memcpy(out + n, &v64, 8); n += 8; } while (0)
    EMIT(0x55, 0x48, 0x89, 0xe5);                                     /* push rbp; mov rbp, rsp */
    EMIT(0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51);             /* push rdi rsi rdx rcx r8 r9 */
    EMIT(0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00);                   /* sub rsp, 128 */
    for (unsigned x = 0; x < 8; ++x) {                                /* movdqu [rsp+16x], xmmx */
        EMIT(0xf3, 0x0f, 0x7f, (unsigned char)(0x44 | x << 3), 0x24, (unsigned char)(16 * x));
    }
    EMIT(0x48, 0xb8); EMIT64(begin); EMIT(0xff, 0xd0);                /* call begin */
    for (unsigned x = 0; x < 8; ++x) {                                /* movdqu xmmx, [rsp+16x] */
        EMIT(0xf3, 0x0f, 0x6f, (unsigned char)(0x44 | x << 3), 0x24, (unsigned char)(16 * x));
    }
    EMIT(0x48, 0x81, 0xc4, 0x80, 0x00, 0x00, 0x00);                   /* add rsp, 128 */
    EMIT(0x41, 0x59, 0x41, 0x58, 0x59, 0x5a, 0x5e, 0x5f);             /* pop r9 r8 rcx rdx rsi rdi */
    const unsigned pad = stack_args & 1 ? 8 : 0;
    EMIT(0x57, 0x50);                                                 /* push rdi; push rax */
    if (pad) EMIT(0x48, 0x83, 0xec, 0x08);                            /* sub rsp, 8 */
    for (unsigned i = stack_args; i > 0; --i) {
        EMIT(0xff, 0x75, (unsigned char)(0x10 + 8 * (i - 1)));        /* push [rbp+0x10+8*(i-1)] */
    }
    EMIT(0x48, 0xb8); EMIT64(original); EMIT(0xff, 0xd0);             /* call the original */
    if (8 * stack_args + pad) EMIT(0x48, 0x83, 0xc4, (unsigned char)(8 * stack_args + pad)); /* add rsp */
    EMIT(0x48, 0x8b, 0x7d, 0xf8, 0x48, 0x8b, 0x75, 0xf0);             /* mov rdi, [rbp-8]; mov rsi, [rbp-16] */
    EMIT(0x50, 0x50);                                                 /* push rax twice (alignment) */
    EMIT(0x48, 0xb8); EMIT64(end); EMIT(0xff, 0xd0);                  /* call end */
    EMIT(0x58, 0x58, 0xc9, 0xc3);                                     /* pop rax twice; leave; ret */
#undef EMIT
#undef EMIT64
    return n;
}
#endif
