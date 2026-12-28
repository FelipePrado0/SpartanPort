/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_TARGET_HOOK_H
#define SPARTAN_TARGET_HOOK_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "signature.h"

/* The creatures of the level, for the target lock (src/runtime_camera.c). The game keeps them in a
 * table, 24 bytes each: the creature's own number at +8 (its place in the top nine bits; a place used
 * again gets another number) and its body at +0x18, which is Kratos's kind of body too
 * (src/camera_hook.h). The global that points at the table comes from the damage routine (d85c:
 * image+0x501e5), whose lea is the only one that follows the health's load. */
enum { SPARTAN_TARGET_LEA = 25, SPARTAN_TARGET_ENTRY = 24, SPARTAN_TARGET_NUMBER = 8, SPARTAN_TARGET_BODY = 0x18,
       SPARTAN_TARGET_PLACES = 512 };
static const SpartanSignature spartanport_target_site = {
    "c4 c1 7a 10 85 cc 01 00 00 c5 fa 11 45 a4 41 8b 85 44 02 00 00 a8 07 75 ?? 48 8d 0d ?? ?? ?? ?? 48 8b 09 "
    "89 c2 c1 ea 17", 0};

/* A body: its skeleton's node at +8, its place at +0xa0, health and the most of it, and 0 at +0x298 for
 * the player only (src/actor_hook.h). The node's pose at +0x180 points back at the node (+0x10) and has
 * the joints' matrices in the world (+0x28, their number at +0x40). */
enum { SPARTAN_BODY_NODE = 8, SPARTAN_BODY_PLACE = 0xa0, SPARTAN_BODY_HEALTH = 0x1cc, SPARTAN_BODY_KIND = 0x298,
       SPARTAN_NODE_POSE = 0x180, SPARTAN_POSE_NODE = 0x10, SPARTAN_POSE_JOINTS = 0x28, SPARTAN_POSE_COUNT = 0x40,
       SPARTAN_JOINTS_MOST = 256, SPARTAN_JOINTS_LEAST = 20 };

/* A colossus is aimed at by the head: half of its body can be under the ground. The skeletons number
 * their joints from the hips up the back, so joint 6 is the head or the neck of the giants with a
 * man's shape; on Poseidon's horses (138 joints, 145 for the later two) 10 is the neck, 13 the jaw. */
#define SPARTAN_TARGET_COLOSSUS 4.0f
static inline unsigned spartanport_target_head(unsigned joints) { return joints == 138 || joints == 145 ? 10 : 6; }

/* aim: the chest, or the head of a colossus. size: how far half of its joints are from there (a man 0.6, the hounds
 * of Hades 2). */
typedef struct { uint32_t number; float place[3], aim[3], size; } SpartanTarget;

/* A copy of the game's memory that fails (0) where nothing is mapped (src/runtime_camera.c): the table
 * also has bodies the game has not put together yet, or takes apart, whose pointers are what was there before. */
#ifdef __cplusplus
extern "C"
#endif
int spartanport_target_copy(void *to, uint64_t from, size_t bytes);
static inline uint64_t spartanport_target_at(uint64_t at, unsigned offset) {
    uint64_t value;
    return !spartanport_target_copy(&value, at + offset, sizeof(value)) || value < 0x10000 || value & 7 ? 0 : value;
}
static int spartanport_target_order(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}
/* The middle one: a cape or a limb thrown far away, as the game leaves some, does not move it. */
static inline float spartanport_target_median(float *values, unsigned count) {
    qsort(values, count, sizeof(*values), spartanport_target_order);
    return values[count / 2];
}

/* Something to fight at this place of the table: alive, with a skeleton, and not one of the things of
 * the level (chests, doors and orbs are creatures too, of one health point or a few joints).
 * around: within `reach` of a point, asked before the joints are read; NULL: anywhere. */
static inline int spartanport_target_read(uint64_t table, unsigned place, const float *around, float reach, SpartanTarget *target) {
    const uint64_t entry = table + (uint64_t)place * SPARTAN_TARGET_ENTRY;
    memcpy(&target->number, (const unsigned char *)(uintptr_t)entry + SPARTAN_TARGET_NUMBER, sizeof(target->number));
    if (target->number >> 23 != place) return 0;
    const uint64_t body = spartanport_target_at(entry, SPARTAN_TARGET_BODY);
    unsigned char its[SPARTAN_BODY_KIND + 1];
    if (!body || !spartanport_target_copy(its, body, sizeof(its)) || !its[SPARTAN_BODY_KIND]) return 0;
    float health[2];
    memcpy(health, its + SPARTAN_BODY_HEALTH, sizeof(health));
    memcpy(target->place, its + SPARTAN_BODY_PLACE, sizeof(target->place));
    if (!(health[0] > 0 && health[1] > 1)) return 0;
    /* At the origin: not in the level yet, or a colossus that only its joints place (the second horse). */
    const int unplaced = target->place[0] == 0 && target->place[1] == 0 && target->place[2] == 0;
    if (around && !unplaced) {
        const float d[3] = {target->place[0] - around[0], target->place[1] - around[1], target->place[2] - around[2]};
        if (!(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < reach * reach)) return 0;
    }
    const uint64_t node = spartanport_target_at(body, SPARTAN_BODY_NODE);
    const uint64_t pose = node ? spartanport_target_at(node, SPARTAN_NODE_POSE) : 0;
    const uint64_t joints = pose && spartanport_target_at(pose, SPARTAN_POSE_NODE) == node ? spartanport_target_at(pose, SPARTAN_POSE_JOINTS) : 0;
    uint16_t count;
    if (!joints || !spartanport_target_copy(&count, pose + SPARTAN_POSE_COUNT, sizeof(count))) return 0;
    if (count < SPARTAN_JOINTS_LEAST) return 0;
    if (count > SPARTAN_JOINTS_MOST) count = SPARTAN_JOINTS_MOST;
    float matrix[SPARTAN_JOINTS_MOST][16], at[SPARTAN_JOINTS_MOST][3], values[SPARTAN_JOINTS_MOST];
    if (!spartanport_target_copy(matrix, joints, count * sizeof(matrix[0]))) return 0;
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        memcpy(at[n], matrix[i] + 12, sizeof(at[n]));
        if (isfinite(at[n][0]) && isfinite(at[n][1]) && isfinite(at[n][2])) ++n;
    }
    if (n < SPARTAN_JOINTS_LEAST) return 0;
    for (int axis = 0; axis < 3; ++axis) {
        for (unsigned i = 0; i < n; ++i) values[i] = at[i][axis];
        target->aim[axis] = spartanport_target_median(values, n);
    }
    for (unsigned i = 0; i < n; ++i) {
        const float d[3] = {at[i][0] - target->aim[0], at[i][1] - target->aim[1], at[i][2] - target->aim[2]};
        values[i] = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    }
    target->size = spartanport_target_median(values, n);
    /* The ground can be one of these too: Gaia, whom he climbs, measures about 150; the horse, 18. */
    if (unplaced && !(target->size > SPARTAN_TARGET_COLOSSUS && target->size < 60)) return 0;
    if (target->size > SPARTAN_TARGET_COLOSSUS) {
        float head[3];
        memcpy(head, matrix[spartanport_target_head(count)] + 12, sizeof(head));
        const float d[3] = {head[0] - target->aim[0], head[1] - target->aim[1], head[2] - target->aim[2]};
        if (sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) < target->size * 6) {  /* false for NaN */
            memcpy(target->aim, head, sizeof(head));
            if (!unplaced) return 1;
            memcpy(target->place, head, sizeof(head));
            if (!around) return 1;
            const float r[3] = {head[0] - around[0], head[1] - around[1], head[2] - around[2]};
            return r[0] * r[0] + r[1] * r[1] + r[2] * r[2] < reach * reach;
        }
        if (unplaced) return 0;
    }
    /* The middle of the joints is the hips: up to the chest of a man, no more on a large one. */
    target->aim[1] += target->size * 0.6f < 0.5f ? target->size * 0.6f : 0.5f;
    return 1;
}

/* Where the camera looks (elevation, radians, up) to show Kratos and a colossus together, instead of
 * putting the target in the middle, which would leave him under the picture. up and away: the target's
 * elevation and distance from beside his head; back: how far behind that the camera stands; half: half
 * of the picture's height as an angle. The target ends at three quarters of the way to the top. */
static inline float spartanport_target_pitch(float up, float away, float back, float half) {
    const float over = 0.75f * half, reach = sinf(over) * back / (away > 0.1f ? away : 0.1f);
    const float pitch = up - over - asinf(reach < 0.95f ? reach : 0.95f), least = up < -0.12f ? up : -0.12f;
    return pitch < least ? least : pitch > 0.25f ? 0.25f : pitch;
}

/* How much farther back than usual the camera stands for a creature of this size. */
static inline float spartanport_target_room(float size) {
    const float room = (size - 1.2f) * 2.2f;
    return room > 0 ? room < 12 ? room : 12 : 0;  /* also 0 for NaN */
}
#endif
