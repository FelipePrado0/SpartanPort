/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_SCENERY_HOOK_H
#define SPARTAN_SCENERY_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* Each loaded level file is cut in scenery parts (its CXT_BVS... contexts), with boxes that say from
 * where each part can be seen by the game's own camera. Every frame the game marks the parts of the
 * boxes the camera is in, then one function (d85c: image+0x181530) switches the marked ones on and
 * all others off. A camera the player turns looks where no box expected it: there the walls and the
 * floor are switched off, and only the sky is left. */
enum { SPARTAN_SCENERY_HOOK_LENGTH = 14, SPARTAN_SCENERY_PARTS = 128, SPARTAN_SCENERY_LIST_DISP = 30, SPARTAN_SCENERY_LIST_NEXT = 34 };
static const SpartanSignature spartanport_scenery_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 48 8d 05 ?? ?? ?? ?? c7 00 01 00 00 00 4c 8d 3d ?? ?? ?? ?? 49 8b 1f 4c 39 fb", 0};

static inline void spartanport_scenery_jump(unsigned char *out, uintptr_t to) {
    static const unsigned char jump[6] = {0xff, 0x25, 0, 0, 0, 0}; /* jmp [rip]: no register touched */
    memcpy(out, jump, sizeof(jump));
    memcpy(out + sizeof(jump), &to, sizeof(to));
}
/* out: the jump to the port's function; out + 32: the game's own function (its first pushes, which
 * the hook overwrote, then the rest of it). */
static inline void spartanport_scenery_build_stub(unsigned char *out, const unsigned char *site, uintptr_t port) {
    spartanport_scenery_jump(out, port);
    memcpy(out + 32, site, SPARTAN_SCENERY_HOOK_LENGTH);
    spartanport_scenery_jump(out + 32 + SPARTAN_SCENERY_HOOK_LENGTH, (uintptr_t)(site + SPARTAN_SCENERY_HOOK_LENGTH));
}

/* One level file's parts, in a circular list whose head is a global. */
typedef struct SpartanSceneryFile {
    struct SpartanSceneryFile *next;
    void *previous, *level;
    const unsigned char *names;  /* a count, then 0x38 bytes each */
    uint32_t in_use, highest, highest_before, pad;
    uint64_t marked[2];
    void *part[SPARTAN_SCENERY_PARTS];
} SpartanSceneryFile;

/* The list's image offset, from the site's second lea. */
static inline uint64_t spartanport_scenery_list_at(const unsigned char *site, uint64_t at) {
    int32_t disp;
    memcpy(&disp, site + SPARTAN_SCENERY_LIST_DISP, sizeof(disp));
    return at + SPARTAN_SCENERY_LIST_NEXT + (int64_t)disp;
}

/* Its names and the game's search of a name in a level file (d85c: image+0x1f5dc0, as image+0x181830
 * calls it): the part's definition, which the part keeps at +0x50. */
typedef void *(__attribute__((sysv_abi)) *SpartanSceneryFind)(void *level, const char *name);
enum { SPARTAN_SCENERY_FIND_DISP = 7, SPARTAN_SCENERY_FIND_NEXT = 11, SPARTAN_SCENERY_NAME_SIZE = 0x38, SPARTAN_SCENERY_DEFINITION = 0x50 };
static const SpartanSignature spartanport_scenery_find_site = {
    "4c 01 fe 4c 89 f7 e8 ?? ?? ?? ?? 48 89 c7 e8 ?? ?? ?? ?? 48 8b 48 48 80 79 19 00 75 0d", 0};
static inline uint64_t spartanport_scenery_find_at(const unsigned char *site, uint64_t at) {
    int32_t disp;
    memcpy(&disp, site + SPARTAN_SCENERY_FIND_DISP, sizeof(disp));
    return at + SPARTAN_SCENERY_FIND_NEXT + (int64_t)disp;
}

/* Parts that are no scenery to walk around in stay as the game decides, by the words its artists
 * named them with: far stand-ins that would cover the real thing, blocks that hide what is behind
 * them, shadow casters, and what only a scene shows. */
static inline int spartanport_scenery_special(const char *name) {
    static const char *const words[] = {"LOD", "PROX", "OCC", "OCL", "SHAD", "SHDW", "ONLY", "CINE"};
    for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        if (strstr(name, words[i])) return 1;
    return 0;
}

/* Which parts of a file those are. 0 when a name is not there yet: ask again. */
static inline int spartanport_scenery_find_special(const SpartanSceneryFile *file, SpartanSceneryFind find, uint64_t *special) {
    uint32_t count;
    special[0] = special[1] = 0;
    memcpy(&count, file->names, sizeof(count));
    for (uint32_t n = 0; n < count && n < 2 * SPARTAN_SCENERY_PARTS; ++n) {
        char name[SPARTAN_SCENERY_NAME_SIZE + 1] = {0};
        const char *entry = (const char *)file->names + 4 + n * SPARTAN_SCENERY_NAME_SIZE;
        memcpy(name, entry, SPARTAN_SCENERY_NAME_SIZE);
        if (!spartanport_scenery_special(name)) continue;
        const void *definition = find(file->level, entry);
        if (!definition) return 0;
        for (uint32_t i = 0; i < SPARTAN_SCENERY_PARTS; ++i) {
            const void *of;
            if (!file->part[i]) continue;
            memcpy(&of, (const unsigned char *)file->part[i] + SPARTAN_SCENERY_DEFINITION, sizeof(of));
            if (of == definition) special[i / 64] |= 1ull << (i % 64);
        }
    }
    return 1;
}

/* Marks a file's parts except `special`; what is outside the picture is still left out by the
 * game's own view test, object by object. */
static inline void spartanport_scenery_mark(SpartanSceneryFile *file, const uint64_t *special) {
    for (uint32_t i = 0; i < SPARTAN_SCENERY_PARTS; ++i)
        if (file->part[i] && !(special[i / 64] >> (i % 64) & 1)) {
            file->marked[i / 64] |= 1ull << (i % 64);
            if ((int32_t)file->highest < (int32_t)i) file->highest = i;
        }
}
#endif
