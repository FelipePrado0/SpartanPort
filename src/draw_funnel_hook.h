/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_DRAW_FUNNEL_HOOK_H
#define SPARTAN_DRAW_FUNNEL_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* The engine functions every draw goes through on its way to the static Gnm DrawCommandBuffer
 * (drawIndexAuto 0x23a050, drawIndex 0x23a110 in the reference build), found by signature. The
 * native renderer takes draws here; for now
 * SPARTAN_DRAW_FUNNELS=1 only counts the calls of each (spartanport_draw_funnel_counts). Offsets
 * are the reference build's (eboot.bin d85c8135...). */
enum {
    SPARTAN_FUNNEL_MESH,       /* 0x1a6d50: mesh part with material, instance and vertex streams */
    SPARTAN_FUNNEL_INDEXED,    /* 0x1a4960: indexed draw with the context's state */
    SPARTAN_FUNNEL_AUTO,       /* 0x1a48c0: non-indexed draw (movie frames and others) */
    SPARTAN_FUNNEL_AUTO_RECT,  /* 0x1a4a30: non-indexed draw of a rectangle */
    SPARTAN_FUNNEL_FULLSCREEN, /* 0x1a3430: full-screen effect */
    SPARTAN_FUNNEL_DEPTH_RECT, /* 0x1a3bf0: depth-only rectangle with a label wait */
    SPARTAN_FUNNEL_COUNT
};
#ifdef __cplusplus
static_assert(SPARTAN_FUNNEL_COUNT == 6, "spartanport_draw_funnel_counts[6] in gpu/shim/spartanport_settings.cpp and driver.cpp");
#else
_Static_assert(SPARTAN_FUNNEL_COUNT == 6, "spartanport_draw_funnel_counts[6] in gpu/shim/spartanport_settings.cpp and driver.cpp");
#endif

/* Each entry: the prologue the stub moves (no RIP-relative bytes), then bytes that make the
 * signature unique. */
static const SpartanSignature spartanport_draw_funnel_sites[SPARTAN_FUNNEL_COUNT] = {
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 98 00 00 00 4c 89 4d 90 49 89 d7 49 89 fd", 0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 50 4c 89 45 d0 41 89 ce 41 89 d7", 0},
    {"55 48 89 e5 41 57 41 56 41 54 53 41 89 ce 41 89 f4 48 89 fb 44 89 f6 e8", 0},
    {"55 48 89 e5 41 57 41 56 41 54 53 41 89 cf 41 89 f6 49 89 fc 45 89 f8 41 c1 e8", 0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 18 41 89 f6 49 89 fd 48 8b 05", 0},
    {"55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec 98 00 00 00 48 89 cb 49 89 d6 49 89 f7 49 89 fc", 0},
};
/* Prologue bytes moved into each stub (whole instructions, at least the 5 of the jump). */
static const unsigned char spartanport_draw_funnel_lengths[SPARTAN_FUNNEL_COUNT] = {20, 14, 14, 14, 17, 20};
static const uint64_t spartanport_draw_funnel_reference[SPARTAN_FUNNEL_COUNT] = {
    0x1a6d50, 0x1a4960, 0x1a48c0, 0x1a4a30, 0x1a3430, 0x1a3bf0};

enum { SPARTAN_FUNNEL_COUNT_PREFIX = 14 }; /* the counting increment; the moved prologue follows */
/* Counting stub: rax is free at a function entry (no varargs), the flags are clobbered by every
 * prologue's sub or push sequence anyway. movabs rax, counter; lock inc qword [rax]; the moved
 * prologue; jmp [rip+0] resume. Returns the stub's size. */
static inline unsigned spartanport_draw_funnel_build_stub(unsigned char *out, uintptr_t counter,
                                                          const unsigned char *prologue, unsigned length,
                                                          uintptr_t resume) {
    static const unsigned char count[SPARTAN_FUNNEL_COUNT_PREFIX] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
                                                                     0xf0, 0x48, 0xff, 0x00};
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    unsigned n = 0;
    memcpy(out, count, sizeof(count));
    memcpy(out + 2, &counter, 8);
    n += sizeof(count);
    memcpy(out + n, prologue, length);
    n += length;
    memcpy(out + n, jump, sizeof(jump));
    n += sizeof(jump);
    memcpy(out + n, &resume, 8);
    return n + 8;
}
#endif
