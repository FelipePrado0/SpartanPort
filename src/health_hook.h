/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_HEALTH_HOOK_H
#define SPARTAN_HEALTH_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* What the damage numbers, the combo's total and the bars over the enemies read of the game
 * (src/runtime_health.c), and what the game's thread hands the overlay (gpu/shim/spartanport_health.h).
 * Each signature is one part: the part is off in a build where it is not found exactly once. */

/* The damage routine around the damage hook (src/actor_hook.h): the health before is at [rbp-0x5c] and the
 * new one, max(before - damage, 0) up to the most, was stored just before the hook's site. */
enum { SPARTAN_HIT_BEFORE = 0x5c };
static const SpartanSignature spartanport_hit_frame_site = {
    "c5 fa 10 45 a4 c5 fa 5c 45 a0 c5 f0 57 c9 c5 fa 5f c1 c4 c1 7a 5d 85 d0 01 00 00 c4 c1 7a 11 85 cc 01 00 00 "
    "49 8b 45 00 4c 89 ef ff 90 f8 00 00 00 85 c0 74 76", 36};

/* A weapon's blow is the one caller of the damage routine that returns to the first site. Its function keeps
 * the blow at [rbp-0x70], whose attacker's body is at +0x20. */
enum { SPARTAN_STRIKE_BLOW = 0x70, SPARTAN_STRIKE_ATTACKER = 0x20, SPARTAN_STRIKE_REACH = 0x900 };
static const SpartanSignature spartanport_strike_return_site = {
    "48 8b 07 c5 fa 10 45 8c ff 50 58 8b 9d 6c ff ff ff 89 d9 83 c9 06 85 c0 0f 45 d9 49 8b 46 20", 11};
static const SpartanSignature spartanport_strike_entry_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 78 48 89 95 78 ff ff ff 48 89 75 90 48 89 7d 80", 0};

/* The game's own hit counter, in Kratos's object (src/camera_hook.h): how many hits, a float that goes back to
 * 0 when the time at +0x38 runs out. */
enum { SPARTAN_COMBO_HITS = 0x30 };
static const SpartanSignature spartanport_combo_site = {
    "48 89 83 68 01 00 00 48 8d 05 ?? ?? ?? ?? 48 8b 00 c5 f8 2e 40 28 0f 83 ?? ?? ?? ?? c5 fa 10 43 30 "
    "c5 fa 10 4b 34", 0};

/* One change of somebody's health. */
enum { SPARTAN_HIT_WEAPON = 1, SPARTAN_HIT_BY_KRATOS = 2, SPARTAN_HIT_ON_KRATOS = 4 };
typedef struct SpartanHit {
    uint64_t body;
    float at[3];  /* in the world: over whom it happened to */
    float before, after, most;
    uint32_t flags;
} SpartanHit;

/* What the game calls a creature: its node's model at +0x30 has the object's name at +0x10. */
enum { SPARTAN_CREATURE_MODEL = 0x30, SPARTAN_CREATURE_NAME = 0x10, SPARTAN_CREATURE_NAME_SIZE = 32 };
static const SpartanSignature spartanport_creature_name_site = {
    "4c 8b 7c c8 10 4d 85 ff 0f 84 ?? ?? ?? ?? 49 8b 77 30 48 83 c6 10 48 8d 7d a0 ba 38 00 00 00 e8", 0};

/* The healths at which something happens to a creature (another phase, a scene): the damage routine looks
 * through them. body+0x250 is an object whose +0x38 is their table: how many at +0x14, and at +0x10 how far from
 * there a list is, of how far from each of its places the limit is: a float. The two signatures are the reading of
 * it, one after the other. */
enum { SPARTAN_BODY_LIMITS = 0x250, SPARTAN_LIMITS_TABLE = 0x38, SPARTAN_LIMITS_LIST = 0x10, SPARTAN_LIMITS_COUNT = 0x14,
       SPARTAN_LIMITS_MOST = 64, SPARTAN_LIMITS_LOOP = 0x56, SPARTAN_LIMITS = 8 };
static const SpartanSignature spartanport_limits_site = {
    "4d 8b a5 50 02 00 00 4d 85 e4 0f 84 ?? ?? ?? ?? 49 8b 44 24 38 8b 58 14 85 db 0f 8e ?? ?? ?? ?? c5 fa 10 45 a4", 0};
static const SpartanSignature spartanport_limits_loop_site = {
    "48 63 48 10 ba 00 00 00 00 48 85 c9 74 1e 48 83 c0 10 48 01 c1 49 63 04 0f ba 00 00 00 00 48 85 c0 74 09 "
    "4c 01 f9 48 01 c8 48 89 c2 c5 fa 10 02 c5 fa 10 4d a4 c5 f8 2e c8 72 2a c5 f8 2e d0 73 24 0f be 52 04", 0};

/* One of the creatures of the level (src/target_hook.h). */
enum { SPARTAN_CREATURE_HIDDEN = 1 /* a wall stands before it */, SPARTAN_CREATURE_LOCKED = 2, SPARTAN_CREATURES = 16 };
typedef struct SpartanCreature {
    uint64_t body;
    uint32_t number, flags;
    float top[3];  /* in the world: just over its head */
    float health, most, size, away;  /* size: a man 0.6; away: from Kratos */
    char name[SPARTAN_CREATURE_NAME_SIZE];  /* the object's, in small letters; empty: not known */
    float limits[SPARTAN_LIMITS];
    int32_t limit_count;
} SpartanCreature;

/* A frame of the game: what its camera sees with (row vectors, view times projection, up positive) and the
 * creatures nearest to Kratos, bosses first. */
typedef struct SpartanHealthView {
    float matrix[16];
    int32_t play;   /* 0: a scene or a pause, nothing is drawn */
    int32_t combo;  /* the game's hit counter; -1: not known in this build */
    int32_t count;
    SpartanCreature creatures[SPARTAN_CREATURES];
} SpartanHealthView;

/* The bosses by their objects' names; a name ends where the list's does or goes on with digits (their parts
 * and phases). */
enum { SPARTAN_BOSS_NONE = -1, SPARTAN_BOSS_POSEIDON, SPARTAN_BOSS_HADES, SPARTAN_BOSS_HELIOS, SPARTAN_BOSS_HERMES,
       SPARTAN_BOSS_HERCULES, SPARTAN_BOSS_HERA, SPARTAN_BOSS_CRONOS, SPARTAN_BOSS_ZEUS, SPARTAN_BOSS_SKORPIUS,
       SPARTAN_BOSS_HEPHAESTUS, SPARTAN_BOSSES };
static inline int spartanport_boss(const char *name) {
    static const struct { const char *name; int boss; } known[] = {
        {"goposeidon", SPARTAN_BOSS_POSEIDON}, {"goposeidonmain", SPARTAN_BOSS_POSEIDON},
        {"goposeidonhorse", SPARTAN_BOSS_POSEIDON}, {"gohades", SPARTAN_BOSS_HADES}, {"goposhades", SPARTAN_BOSS_HADES}, {"gohadesbig", SPARTAN_BOSS_HADES},
        {"gohelios", SPARTAN_BOSS_HELIOS}, {"gohermes", SPARTAN_BOSS_HERMES}, {"gohercules", SPARTAN_BOSS_HERCULES},
        {"gohera", SPARTAN_BOSS_HERA}, {"gocronos", SPARTAN_BOSS_CRONOS}, {"gozeus", SPARTAN_BOSS_ZEUS},
        {"goskorpius", SPARTAN_BOSS_SKORPIUS}, {"gohephaestus", SPARTAN_BOSS_HEPHAESTUS}};
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
        const char *a = name, *b = known[i].name;
        while (*b && *a == *b) ++a, ++b;
        if (*b) continue;
        while (*a >= '0' && *a <= '9') ++a;
        if (!*a) return known[i].boss;
    }
    return SPARTAN_BOSS_NONE;
}

/* Not somebody to fight: what the level is hit by, shaken by or aimed at has a health too, most of it 10000. */
static inline int spartanport_scenery(const char *name, float health, float most) {
    static const char *const parts[] = {"passive", "rumble", "shake", "break", "trgt", "target", "gogaia"};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i)
        if (strstr(name, parts[i])) return 1;
    return most >= 10000 && (spartanport_boss(name) == SPARTAN_BOSS_NONE || !(health < most));
}
#endif
