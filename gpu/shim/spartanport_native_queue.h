/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Native draws. The engine hook
 * (src/native_mesh_hook.h, game threads) copies what a native draw needs into an entry and puts
 * the entry's sequence number in the NOP before the draw's commands; stage A (the GPU command
 * thread) reads the entry when it reaches that NOP, in command order. Entries are reused around
 * the ring: an entry whose sequence no longer matches the NOP was overwritten, and that draw goes
 * through the emulation. C and C++. */
#ifndef SPARTANPORT_NATIVE_QUEUE_H
#define SPARTANPORT_NATIVE_QUEUE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    SPARTAN_NATIVE_QUEUE_SIZE = 16384,     /* entries: every engine mesh call of a frame or more (~1,800 per frame) */
    SPARTAN_NATIVE_VERTEX_BYTES = 0x60,    /* the rectangle funnel's vertex data */
};

/* NOP payload magics around a native rectangle draw (SPARTAN_FUNNEL_AUTO_RECT); the next two
 * dwords hold the entry's sequence + 1. */
enum { SPARTAN_RECT_BEGIN_MAGIC = 0x53505242u, SPARTAN_RECT_END_MAGIC = 0x53505245u };
/* The same around a native mesh call (SPARTAN_FUNNEL_MESH, path B): the entry holds what the engine
 * knows of the draw (its kind from the material's shaders, its bone palette). */
enum { SPARTAN_NMESH_BEGIN_MAGIC = 0x53504e42u, SPARTAN_NMESH_END_MAGIC = 0x53504e45u };
/* The same around a marked mesh range (SPARTAN_NATIVE_MESH=1); the dwords hold the draw's key. */
enum { SPARTAN_MESH_BEGIN_MAGIC = 0x53504d42u, SPARTAN_MESH_END_MAGIC = 0x53504d45u };
/* A NOP before an engine indexed draw that carries the draw's state as the engine context holds
 * it (SPARTAN_ENGINE_DRAW_CHECK=1, src/native_mesh_hook.h); stage A compares it with the
 * registers it decoded. Payload: the magic, then SPARTAN_EDRAW_WORDS - 1 state dwords. */
enum { SPARTAN_EDRAW_MAGIC = 0x53504544u, SPARTAN_EDRAW_STATE_WORDS = 20 + 12 + 7 + 2 + 6 + 3 + 1 + 33 + 2 * 17 + 2 };
/* The last two state dwords: the render control (0xa000) a full-screen record carries (bit 128 of
 * word 46), then a spare. */
enum { SPARTAN_EDRAW_RENDER_WORD = SPARTAN_EDRAW_STATE_WORDS - 2 };
/* After the state: the dword distance from the NOP's header to its draw packet when the NOP was
 * reserved before the draw's occlusion begin or flush (0: written right before the draw), then the
 * number of occlusion dumps (EventWrite 0x139) in between and up to 2 of their addresses (lo, hi):
 * stage A writes the dumps itself when it jumps over them. */
enum {
    SPARTAN_EDRAW_SKIP_WORD = SPARTAN_EDRAW_STATE_WORDS,
    SPARTAN_EDRAW_DUMP_WORD = SPARTAN_EDRAW_STATE_WORDS + 1,
    SPARTAN_EDRAW_MAX_DUMPS = 2,
    SPARTAN_EDRAW_WORDS = SPARTAN_EDRAW_STATE_WORDS + 2 + 2 * SPARTAN_EDRAW_MAX_DUMPS
};
/* A record reserved with room for register pairs (the depth funnel's): after SPARTAN_EDRAW_WORDS,
 * the pair count, then (register word offset, value) pairs applied in order. Bit 512 of word 46:
 * only the pairs are the draw's state (the funnel writes all of it itself). */
enum {
    SPARTAN_EDRAW_PAIRS_MAX = 48,
    SPARTAN_EDRAW_PAIRS_WORDS = 1 + 2 * SPARTAN_EDRAW_PAIRS_MAX,
    SPARTAN_EDRAW_PAIRS_ONLY = 512,
    /* Bit 1024 of word 46: the null pixel shader (sceGnmSetPsShader(null): program address and
     * DB_SHADER_CONTROL 0, the rest of the pixel block kept). */
    SPARTAN_EDRAW_NULL_PS = 1024
};
/* A NOP a Gnm register writer wrote instead of its SetContextReg packets (stage 4,
 * SPARTAN_ENGINE_DRAW_STATE): the magic, then (register word offset, value) pairs in order. */
enum { SPARTAN_ESTATE_MAGIC = 0x53505354u };
/* The range form (the inline user data writer): the magic, the first register, then its values. */
enum { SPARTAN_ESTATE_RANGE_MAGIC = 0x53505352u };
/* Pseudo registers in a state NOP's pairs (above every real register): the resource extent hint the
 * target writer's trailing NOP carries after its SetContextReg (colour target slot 0-7, depth target). */
enum { SPARTAN_ESTATE_CB_EXTENT = 0xffff0000u, SPARTAN_ESTATE_DB_EXTENT = 0xffff0010u };
/* Stage 6 (spec 2026-12-15): an engine sync event, [magic, kind, address lo, address hi, data select or
 * command, data lo, data hi, interrupt select | event type << 8 | header bits << 16]; kind 1 = end of
 * pipe (0x23b6f0, with interrupt 0x23b7c0), 2 = end of shader (0x23bb80); 3 = wait on memory (0x23b8b0):
 * [magic, 3, address lo, address hi, function | memory space << 4, reference, mask, 0]. */
enum { SPARTAN_SYNC_MAGIC = 0x5350534eu, SPARTAN_SYNC_EOP = 1, SPARTAN_SYNC_EOS = 2, SPARTAN_SYNC_WAIT = 3, SPARTAN_SYNC_WORDS = 8 };
/* The register each shader object dword (pixel: 12 from +0x8, vertex: 7 from +0x8) is checked
 * against, by context or shader register word offset: the Gnm stage register blocks. */
static const uint32_t spartanport_edraw_ps_regs[12] = {0x2c08, 0x2c09, 0x2c0a, 0x2c0b, 0xa1c4, 0xa1c5,
                                                       0xa1b3, 0xa1b4, 0xa1b6, 0xa1b8, 0xa203, 0xa08f};
static const uint32_t spartanport_edraw_vs_regs[7] = {0x2c48, 0x2c49, 0x2c4a, 0x2c4b, 0xa1b1, 0xa1c3, 0xa207};

/* A native renderer switch's value: its variable when set (so "0" still turns it off), else `on`
 * with the launcher's native renderer switch (SPARTAN_NATIVE_RENDERER=1), else NULL. */
static inline const char *spartanport_native_switch(const char *name, const char *on) {
    const char *value = getenv(name);
    if (value) return value;
    value = getenv("SPARTAN_NATIVE_RENDERER");
    return value && !strcmp(value, "1") ? on : NULL;
}

/* Native passes; the pixel shader footer hash identifies them. */
enum { SPARTAN_NATIVE_NONE = 0, SPARTAN_NATIVE_BLOOM_UPSAMPLE = 1 };

/* Native depth draws by shader pair (pixel, vertex footer hashes): 1 the pre-pass pair A, 2 the
 * shadow pass (pair a80c854a; 3 when it has bones, decided from its constants), 0 none. */
enum { SPARTAN_DEPTH_NONE = 0, SPARTAN_DEPTH_PREPASS_A = 1, SPARTAN_DEPTH_SHADOW = 2, SPARTAN_DEPTH_SHADOW_BONES = 3 };
/* The motion blur's velocity pass (pair d0b03eeb): one color target; the fourth native mesh kind. */
enum { SPARTAN_NATIVE_VELOCITY = 4 };
/* The alpha-tested shadow pass (pair abe92835): depth with a texture's alpha test; the fifth kind,
 * and 6 when it has bones (decided from its constants, like 3). */
enum { SPARTAN_DEPTH_SHADOW_ALPHA = 5, SPARTAN_DEPTH_SHADOW_ALPHA_BONES = 6 };
/* The alpha-tested pre-pass (pair 71f89d93): pair A's depth with a texture's alpha test against a
 * reference in the pixel shader's buffer; the seventh kind. */
enum { SPARTAN_DEPTH_PREPASS_ALPHA = 7 };
/* Material passes drawn by the native renderer with the game's translated shaders (the emulation's
 * pipeline), bound from the engine draw: the eighth kind. Every other engine mesh call carries it;
 * stage A draws natively the materials whose pipeline only uses what the native draw binds. */
enum { SPARTAN_NATIVE_MATERIAL = 8 };

static inline int spartanport_native_velocity_pair(uint64_t ps_hash, uint64_t vs_hash) {
    return ps_hash == 0xd0b03eebc03ffde3ull && vs_hash == 0xd0b03eeba10c6e6bull;
}
static inline unsigned spartanport_native_depth_kind(uint64_t ps_hash, uint64_t vs_hash) {
    if (ps_hash == 0xaed40011d135bdf8ull && vs_hash == 0xaed40011eb5259f3ull) return SPARTAN_DEPTH_PREPASS_A;
    if (ps_hash == 0xa80c854a850abe7dull && vs_hash == 0xa80c854a2e2637eaull) return SPARTAN_DEPTH_SHADOW;
    if (ps_hash == 0xabe928354c3bfeaaull && vs_hash == 0xabe928359486ad3dull) return SPARTAN_DEPTH_SHADOW_ALPHA;
    if (ps_hash == 0x71f89d938b222cc9ull && vs_hash == 0x71f89d932abf2a24ull) return SPARTAN_DEPTH_PREPASS_ALPHA;
    return SPARTAN_DEPTH_NONE;
}

typedef struct SpartanNativeRect {
    uint64_t seq;          /* sequence + 1 once filled (release); 0 while being written */
    uint64_t ps_hash;      /* the pixel shader's footer hash */
    uint32_t pass;         /* SPARTAN_NATIVE_* */
    uint32_t primitive;    /* the funnel's primitive type */
    uint32_t vertex_bytes; /* bytes in vertices */
    uint8_t vertices[SPARTAN_NATIVE_VERTEX_BYTES];
    /* Native mesh entries: the kind (SPARTAN_NATIVE_VELOCITY), the bone palette (this frame's bones
     * right after the previous frame's, 64 bytes each) and its bone count. */
    uint32_t mesh_kind;
    uint32_t bone_count;
    uint64_t bones;
} SpartanNativeRect;

typedef struct SpartanNativeQueue {
    uint64_t next; /* atomic: sequences handed out */
    SpartanNativeRect entries[SPARTAN_NATIVE_QUEUE_SIZE];
} SpartanNativeQueue;

#ifdef __cplusplus
extern "C" SpartanNativeQueue spartanport_native_queue;
#else
extern SpartanNativeQueue spartanport_native_queue;
#endif

/* Game thread: a new entry to fill; publish it with spartanport_native_publish. */
static inline SpartanNativeRect *spartanport_native_reserve(SpartanNativeQueue *q, uint64_t *seq) {
    *seq = __atomic_fetch_add(&q->next, 1, __ATOMIC_RELAXED);
    SpartanNativeRect *e = &q->entries[*seq % SPARTAN_NATIVE_QUEUE_SIZE];
    __atomic_store_n(&e->seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return e;
}

static inline void spartanport_native_publish(SpartanNativeRect *e, uint64_t seq) {
    __atomic_store_n(&e->seq, seq + 1, __ATOMIC_RELEASE);
}

/* Stage A: a copy of entry `seq`, or 0 when it was overwritten or not filled yet. */
static inline int spartanport_native_take(SpartanNativeQueue *q, uint64_t seq, SpartanNativeRect *out) {
    SpartanNativeRect *e = &q->entries[seq % SPARTAN_NATIVE_QUEUE_SIZE];
    if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != seq + 1) return 0;
    memcpy(out, e, sizeof(*out));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    /* A writer that reserved the slot meanwhile cleared seq first: the copy may be torn. */
    return __atomic_load_n(&e->seq, __ATOMIC_RELAXED) == seq + 1;
}
#endif
