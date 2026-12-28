/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_DRAW_BLOCK_HOOK_H
#define SPARTAN_DRAW_BLOCK_HOOK_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "signature.h"

/* A draw may carry a block of material parameters: count at +2, entries at +4, values at +6. The
 * engine writes one pointer per entry into a table on the stack and never checks the index. While a
 * save loads, the block of a draw still in flight can already hold other data: the index runs past
 * the table and the game stops ("write access" at 0x1a640d). Each site's loop runs here instead,
 * inside the table's bounds; a block with a bad index is ignored as if the draw had none. */
enum { SPARTAN_DRAW_BLOCK_SITES = 2, SPARTAN_DRAW_BLOCK_STUB_SIZE = 64 };
typedef struct {
    SpartanSignature site;
    unsigned char length, resume; /* bytes replaced by the jump; the first byte after the loop */
    unsigned char load[17];       /* rdi = table, rsi = block, rdx = the shader pair (table size at +0x1ab) */
    unsigned char load_size;
} SpartanDrawBlockHook;
static const SpartanDrawBlockHook spartanport_draw_block_hooks[SPARTAN_DRAW_BLOCK_SITES] = {
    /* mesh part (0x1a63dc): mov rdi, r13; mov rsi, [rbx+0x40]; mov rsi, [rsi+0x58]; mov rdx, [rbx+0x48] */
    {{"48 8b 43 40 48 8b 40 58 48 85 c0 74 31 0f b7 48 02 85 c9 74 29 44 0f b7 40 06 0f b7 70 04 48 8d 74 06 02 "
      "90 0f b7 3e 4c 01 c7 48 01 c7 0f b7 56 fe 49 89 7c d5 00 48 83 c6 04 ff c9 75 e6 4c 89 6b 50 48 8b 43 48", 0},
     8, 0x3e, {0x4c,0x89,0xef,0x48,0x8b,0x73,0x40,0x48,0x8b,0x76,0x58,0x48,0x8b,0x53,0x48}, 15},
    /* effect (0x1a82d1): mov rdi, r12; mov rsi, [r14+0x58]; mov rdx, [rbx+0x58] */
    {{"49 8b 46 58 48 85 c0 74 2f 0f b7 48 02 85 c9 74 27 44 0f b7 40 06 0f b7 70 04 48 8d 74 06 02 "
      "0f b7 3e 4c 01 c7 48 01 c7 0f b7 56 fe 49 89 3c d4 48 83 c6 04 ff c9 75 e7", 0},
     7, 0x38, {0x4c,0x89,0xe7,0x49,0x8b,0x76,0x58,0x48,0x8b,0x53,0x58}, 11},
};
static uint32_t spartanport_draw_blocks_ignored;

static inline uint16_t spartanport_draw_block_u16(uintptr_t at) { return *(const volatile uint16_t *)at; }
/* The second pass checks again: the block may change between the two. */
static __attribute__((noinline, sysv_abi, unused)) void spartanport_draw_block(uint64_t *table, uintptr_t block,
                                                                             uintptr_t pair) {
    if (!block) return;
    const unsigned slots = *(const volatile uint8_t *)(pair + 0x1ab), count = spartanport_draw_block_u16(block + 2);
    const uintptr_t entries = block + spartanport_draw_block_u16(block + 4);
    const uintptr_t values = block + spartanport_draw_block_u16(block + 6);
    for (unsigned i = 0; i < count; ++i) {
        const unsigned slot = spartanport_draw_block_u16(entries + i * 4);
        if (slot < slots) continue;
        if (__atomic_fetch_add(&spartanport_draw_blocks_ignored, 1, __ATOMIC_RELAXED) < 8)
            printf("Load crash fix: ignored a draw's parameters (index %u of %u, %u entries)\n", slot, slots, count);
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        const unsigned slot = spartanport_draw_block_u16(entries + i * 4);
        if (slot < slots) table[slot] = values + spartanport_draw_block_u16(entries + i * 4 + 2);
    }
}
/* The engine calls memset right before the loop and nothing volatile outlives it, so the stub only
 * loads the arguments (rsp is 16-byte aligned there), calls the helper and jumps past the loop. */
static inline unsigned spartanport_draw_block_stub(unsigned char *out, const SpartanDrawBlockHook *hook,
                                                   uintptr_t helper, uintptr_t resume) {
    static const unsigned char call[] = {0xff,0xd0,0xff,0x25,0,0,0,0}; /* call rax; jmp [rip+0] */
    unsigned n = hook->load_size;
    memcpy(out, hook->load, n);
    out[n++] = 0x48; out[n++] = 0xb8;
    memcpy(out + n, &helper, 8); n += 8;
    memcpy(out + n, call, sizeof(call)); n += sizeof(call);
    memcpy(out + n, &resume, 8);
    return n + 8;
}
#endif
