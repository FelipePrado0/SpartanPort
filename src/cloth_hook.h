/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_CLOTH_HOOK_H
#define SPARTAN_CLOTH_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* Cloth above 120 FPS (Kratos's skirt and every other cloth). The game runs one cloth step a frame when the
 * frame is shorter than its own 1/60 s step. Gravity moves a particle by g * dt^2 in a step, but the links
 * and the body's spheres push it by an amount that does not depend on dt: at 400 FPS gravity is 44 times
 * weaker against them than at 60, and a skirt thrown up by a jump or a blow stays folded. It already happens
 * at times under a 240 FPS limit.
 *
 * So above SPARTAN_CLOTH_FRAME the cloth advances in steps of SPARTAN_CLOTH_STEP or a little more. The frames
 * in between show the step under way, from the last whole one: the solver runs with the time gathered so far
 * and the particles then go back. Gravity in those has the weight of a whole step, or the cloth at rest
 * would tremble. Up to 120 FPS nothing changes.
 *
 * Offsets as found in the v01.02 build (6e72). 0x2c46b0 is the job of one cloth: rdi points at the object
 * and its time step. Replaced whole: it only calls the solver (0x1e4660, its one call) and keeps the time
 * step. */
enum { SPARTAN_CLOTH_JOB_CALL = 57, SPARTAN_CLOTH_JOB_LENGTH = 14, SPARTAN_CLOTH_FRAME_LEA = 4 };
static const SpartanSignature spartanport_cloth_job_site = {
    "55 48 89 e5 53 50 48 8b 1f c5 fa 10 47 08 c5 fa 11 45 f4 48 8b bb e8 00 00 00 48 8b 43 08 8b 73 10 "
    "48 c1 e6 06 48 03 70 20 c5 fa 10 8b 14 01 00 00 c5 fa 10 93 18 01 00 00 e8 ?? ?? ?? ?? c5 fa 10 45 f4", 0};
/* The engine rate setter: 1 / rate goes to the frame's time step, which the frame timing then writes. */
static const SpartanSignature spartanport_cloth_frame_site = {
    "c5 f2 5e c0 48 8d 05 ?? ?? ?? ?? c5 fa 11 00 48 8d 05", 0};

#define SPARTAN_CLOTH_FRAME (1.0f / 124.0f) /* clear of a 120 FPS limit's rounding */
#define SPARTAN_CLOTH_STEP (1.0f / 100.0f)  /* at 1/120 the front skirt still catches at times */
#define SPARTAN_CLOTH_JUMP 0.35f            /* the solver's own: farther than this in a frame is a teleport */

/* The object: the time gathered since the last whole step goes in its unused last bytes. */
enum { SPARTAN_CLOTH_MODEL = 0x08, SPARTAN_CLOTH_JOINT = 0x10, SPARTAN_CLOTH_DATA = 0xe8, SPARTAN_CLOTH_LAST = 0x114,
       SPARTAN_CLOTH_GAME_STEP = 0x118, SPARTAN_CLOTH_WAITED = 0x124, SPARTAN_CLOTH_MODEL_JOINTS = 0x20 };
/* Its data. The particles (position, previous position, 4 floats each) start at a distance from +0xd08 kept
 * there. +0x40 is how the root moved in this frame, a matrix with row vectors. */
enum { SPARTAN_CLOTH_MOVED = 0x40, SPARTAN_CLOTH_PUSH = 0x80, SPARTAN_CLOTH_GRAVITY = 0xce0, SPARTAN_CLOTH_COUNT = 0xcf0,
       SPARTAN_CLOTH_PARTICLES = 0xd08, SPARTAN_CLOTH_LAG_SIDE = 0xd30, SPARTAN_CLOTH_LAG_UP = 0xd34,
       SPARTAN_CLOTH_MOST = 1024 /* what the solver's own buffers hold */ };

typedef __attribute__((sysv_abi)) void (*SpartanClothSolver)(unsigned char *data, unsigned char *joints, float seconds,
                                                              float last, float step);

/* What the solver does to the particles before its steps: they follow the root by 1 - lag. */
static inline void spartanport_cloth_follow(float *particles, uint32_t count, const float *moved, float side, float up) {
    for (uint32_t i = 0; i < count; ++i, particles += 8) {
        float delta[2][3], distance = 0;
        for (int p = 0; p < 2; ++p) {
            const float *v = particles + p * 4;
            for (int c = 0; c < 3; ++c)
                delta[p][c] = v[0] * moved[c] + v[1] * moved[4 + c] + v[2] * moved[8 + c] + moved[12 + c] - v[c];
        }
        for (int c = 0; c < 3; ++c) distance += delta[0][c] * delta[0][c];
        const int jump = distance > SPARTAN_CLOTH_JUMP * SPARTAN_CLOTH_JUMP;
        for (int p = 0; p < 2; ++p)
            for (int c = 0; c < 3; ++c) particles[p * 4 + c] += delta[p][c] * (jump ? 1.0f : 1.0f - (c == 1 ? up : side));
    }
}

/* One cloth, one frame. seconds: the cloth's time step (slow motion included); frame: the engine's.
 * saved: room for SPARTAN_CLOTH_MOST particles. */
static inline void spartanport_cloth_run(unsigned char *object, float seconds, float frame, float *saved,
                                         SpartanClothSolver solver) {
    unsigned char *data, *model, *joints;
    uint32_t joint, count;
    int32_t offset;
    float last, step, waited;
    memcpy(&data, object + SPARTAN_CLOTH_DATA, 8);
    memcpy(&model, object + SPARTAN_CLOTH_MODEL, 8);
    memcpy(&joints, model + SPARTAN_CLOTH_MODEL_JOINTS, 8);
    memcpy(&joint, object + SPARTAN_CLOTH_JOINT, 4);
    memcpy(&last, object + SPARTAN_CLOTH_LAST, 4);
    memcpy(&step, object + SPARTAN_CLOTH_GAME_STEP, 4);
    memcpy(&waited, object + SPARTAN_CLOTH_WAITED, 4);
    memcpy(&count, data + SPARTAN_CLOTH_COUNT, 4);
    memcpy(&offset, data + SPARTAN_CLOTH_PARTICLES, 4);
    joints += (uint64_t)joint * 64;
    if (!(waited > 0 && waited < SPARTAN_CLOTH_STEP)) waited = 0; /* the game never sets these bytes */
    const float total = waited + seconds;
    const int fast = frame > 0 && frame < SPARTAN_CLOTH_FRAME && offset && count <= SPARTAN_CLOTH_MOST;
    if (!fast || total >= SPARTAN_CLOTH_STEP * 0.9999f) {
        solver(data, joints, total, last, step);
        waited = 0;
        memcpy(object + SPARTAN_CLOTH_LAST, &total, 4);
        memcpy(object + SPARTAN_CLOTH_WAITED, &waited, 4);
        return;
    }
    if (!(total > 0)) { /* stopped time: the solver only places the joints */
        solver(data, joints, total, last, step);
        return;
    }
    if (!(last > 0)) last = SPARTAN_CLOTH_STEP;
    const float whole = last < SPARTAN_CLOTH_STEP * 2 ? last : SPARTAN_CLOTH_STEP * 2;
    const float weight = whole * whole / (total * total);
    float *particles = (float *)(data + SPARTAN_CLOTH_PARTICLES + offset);
    float *push = (float *)(data + SPARTAN_CLOTH_PUSH), *gravity = (float *)(data + SPARTAN_CLOTH_GRAVITY);
    const float kept[4] = {push[0], push[1], push[2], *gravity};
    float side, up;
    memcpy(&side, data + SPARTAN_CLOTH_LAG_SIDE, 4);
    memcpy(&up, data + SPARTAN_CLOTH_LAG_UP, 4);
    memcpy(saved, particles, (size_t)count * 32);
    spartanport_cloth_follow(saved, count, (const float *)(data + SPARTAN_CLOTH_MOVED), side, up);
    for (int i = 0; i < 3; ++i) push[i] = kept[i] * weight;
    *gravity = kept[3] * weight;
    solver(data, joints, total, last, step);
    memcpy(push, kept, 12);
    *gravity = kept[3];
    memcpy(particles, saved, (size_t)count * 32);
    memcpy(object + SPARTAN_CLOTH_LAST, &last, 4);
    memcpy(object + SPARTAN_CLOTH_WAITED, &total, 4);
}

/* jmp [rip+0]: the job's caller expects a System V function, which `job` is. */
static inline unsigned spartanport_cloth_stub(unsigned char *out, uintptr_t job) {
    static const unsigned char jump[] = {0xff,0x25,0,0,0,0};
    memcpy(out, jump, sizeof(jump));
    memcpy(out + sizeof(jump), &job, 8);
    return sizeof(jump) + 8;
}
#endif
