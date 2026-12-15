/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_FOV_HOOK_H
#define SPARTAN_FOV_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* Live field of view (docs/ultrawide.md). CUSA01623 v01.02, image offset 0x1cc0ef, in the routine
 * that builds a view's projection (0x1cbdf0), the perspective branch: xmm0 holds sin/cos of half
 * the camera's angle and this divides it into tan(fov/2), which the code then broadcasts and turns
 * into the projection and the culling extents. The stub replays the division and multiplies the
 * tangent by a float the port owns (SpartanSettings::fov_world), so the world camera widens on the
 * next frame while the orthographic cameras (HUD, menus, videos) never come here. rax is dead: the
 * code rewrites it with a lea before reading it. The resolution patches used to divert these same
 * bytes (a cave multiplying by their K); one that still does makes the signature fail. */
enum { SPARTAN_FOV_HOOK_OFFSET = 0x1cc0ef, SPARTAN_FOV_HOOK_LENGTH = 8 };
static const unsigned char spartanport_fov_original[SPARTAN_FOV_HOOK_LENGTH] = {
    0xc5,0xfa,0x5e,0x85,0x2c,0xff,0xff,0xff  /* vdivss xmm0, xmm0, [rbp-0xd4] */
};
static const SpartanSignature spartanport_fov_site = {"e8 ?? ?? ?? ?? c5 fa 5e 85 2c ff ff ff c5 f9 70 c0 00", 5};
/* The same place once a patch put a jmp into a cave there (5-byte jmp, 3-byte nop). */
static const SpartanSignature spartanport_fov_patched_site = {"e8 ?? ?? ?? ?? e9 ?? ?? ?? ?? 0f 1f 00 c5 f9 70 c0 00", 5};
/* The video mode's aspect ratio, movabs rax, <aspect, aspect> (16/9 as made): the resolution patch
 * writes the picture's shape there, so it reads back the shape the game draws at. */
static const SpartanSignature spartanport_fov_aspect_site = {"48 b8 ?? ?? ?? ?? ?? ?? ?? ?? 49 89 45 00 b9 00 00 01 00", 2};

static inline int spartanport_fov_signature_match(const unsigned char *code, uint64_t size) {
    return size >= SPARTAN_FOV_HOOK_LENGTH && !memcmp(code, spartanport_fov_original, SPARTAN_FOV_HOOK_LENGTH);
}

/* k of the shape: the tangent factor that keeps the 16:9 vertical view on a wider picture; 1 on
 * 16:9 and on taller pictures (they keep the horizontal view and show more at the top and bottom).
 * Not a sane aspect (NaN, zero, a patch that wrote something else): 1. */
static inline float spartanport_fov_shape(float aspect) {
    const float k = aspect / (16.0f / 9.0f);
    return k > 1.0f && k < 8.0f ? k : 1.0f;
}

static inline unsigned spartanport_fov_build_stub(unsigned char *out, uintptr_t factor, uintptr_t resume) {
    static const unsigned char body[] = {
        0x48,0xb8, 0,0,0,0,0,0,0,0,  /* movabs rax, factor */
        0xc5,0xfa,0x59,0x00,         /* vmulss xmm0, xmm0, [rax] */
    };
    static const unsigned char jump[] = {0xff,0x25,0,0,0,0}; /* jmp [rip+0] */
    unsigned n = 0;
    memcpy(out, spartanport_fov_original, SPARTAN_FOV_HOOK_LENGTH);
    n += SPARTAN_FOV_HOOK_LENGTH;
    memcpy(out + n, body, sizeof(body));
    memcpy(out + n + 2, &factor, 8);
    n += sizeof(body);
    memcpy(out + n, jump, sizeof(jump));
    n += sizeof(jump);
    memcpy(out + n, &resume, 8);
    return n + 8;
}
#endif
