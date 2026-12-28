/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_ARENA_HOOK_H
#define SPARTAN_ARENA_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* The engine's frame arenas. The pass submit
 * (0x1f08d0 in the reference build) sends a pass's command buffers once the pass has written its
 * arenas; the arena flip (0x1f0de0, called at the start of the frame loop) starts each pass on the
 * other half and resets it and the 1 MB arena. The table holds the two halves' descriptors, then the
 * 1 MB one; a descriptor is {u32 front, u32 back, u64 base, u64 end}: [base, base + front) and
 * [base + back, end) are in use. */
static const SpartanSignature spartanport_pass_submit_site = {
    "55 48 89 e5 41 57 41 56 41 54 53 48 8d 1d ?? ?? ?? ?? ff 03 31 ff e8", 0};
enum { SPARTAN_PASS_SUBMIT_LENGTH = 11 }; /* push rbp .. push rbx: no RIP-relative bytes */
static const SpartanSignature spartanport_arena_flip_site = {
    "55 48 89 e5 41 57 41 56 41 54 53 4c 8d 35 ?? ?? ?? ?? b8 01 00 00 00 41 2b 06 41 89 06 48 98 4c 8d 3d",
    0};

/* The table's image offset, from the flip's lea r15, [rip + disp] (disp at +0x22, next at +0x26). */
static inline uint64_t spartanport_arena_table(const unsigned char *image, uint64_t flip) {
    int32_t disp;
    memcpy(&disp, image + flip + 0x22, 4);
    return flip + 0x26 + (int64_t)disp;
}
#endif
