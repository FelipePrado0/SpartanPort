/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_NEW_GAME_HOOK_H
#define SPARTAN_NEW_GAME_HOOK_H
#include <stdint.h>
#include <string.h>
#include "signature.h"

/* New Game+: a story started again from the difficulty screen (launcher-rust runner/new_game_menu.rs).
 * The game writes Kratos' gear by number through one function (d85c: image+0x1e5a0; the object it is
 * called on is only used by the numbers that forward to others, none of these). Kratos (his global is
 * what image+0x6c2f0 answers) holds what a save keeps from +0x170 to +0x220. */
enum { SPARTAN_NEW_GAME_PLAYER_CALL = 30, SPARTAN_NEW_GAME_PLAYER_DISP = 17, SPARTAN_NEW_GAME_PLAYER_NEXT = 21 };
static const SpartanSignature spartanport_new_game_set_site = {
    "55 48 89 e5 41 57 41 56 41 55 41 54 53 50 41 89 cd 49 89 d7 89 f3 49 89 fc bf ff 00 00 00 e8 ?? ?? ?? ?? "
    "49 89 c6 83 c3 8b 81 fb a1 00 00 00", 0};
typedef void(__attribute__((sysv_abi)) *SpartanGearSet)(void *object, uint32_t number, uint64_t value, uint32_t index);

/* The image offset of Kratos' global, from the setter's first call. 0: not the code expected. */
static inline uint64_t spartanport_new_game_player_at(const unsigned char *image, uint64_t size, uint64_t set) {
    static const unsigned char body[] = {0x31,0xc0,0x85,0xff,0x74,0x08,0x81,0xff,0xff,0,0,0,0x75,0x0a,0x48,0x8d,0x05};
    int32_t relative;
    memcpy(&relative, image + set + SPARTAN_NEW_GAME_PLAYER_CALL + 1, sizeof(relative));
    const uint64_t function = set + SPARTAN_NEW_GAME_PLAYER_CALL + 5 + (int64_t)relative;
    if (function > size || size - function < 32 || memcmp(image + function, body, sizeof(body))) return 0;
    memcpy(&relative, image + function + SPARTAN_NEW_GAME_PLAYER_DISP, sizeof(relative));
    return function + SPARTAN_NEW_GAME_PLAYER_NEXT + (int64_t)relative;
}

/* How the story was started. Kept in the save itself, in a padding byte of the block the game saves:
 * no code of the game touches it and it is zero in every save without New Game+, so it is right again
 * after any load and no other save is touched. (The bytes past +0x219 look free too, but the save
 * holds something else there.) */
enum { SPARTAN_NEW_GAME_NORMAL, SPARTAN_NEW_GAME_PLUS, SPARTAN_NEW_GAME_PLUS_GEAR, SPARTAN_NEW_GAME_KINDS };
/* The mark of a start with the gear whose orbs were not handed over yet: a checkpoint taken before
 * that brings it back, so they come once and are not lost. */
#define SPARTAN_NEW_GAME_MARK_OWED (SPARTAN_NEW_GAME_MARK + SPARTAN_NEW_GAME_KINDS)
enum { SPARTAN_PLAYER_OWNED = 0x1c4, SPARTAN_PLAYER_LEVELS = 0x1fe, SPARTAN_PLAYER_MARK = 0x217,
       SPARTAN_PLAYER_CHANGED = 0x168, SPARTAN_PLAYER_CHANGED_HUD = 0x10 };
#define SPARTAN_NEW_GAME_MARK 0x50u  /* and the kind */
static inline int spartanport_new_game_kind(uint8_t mark) {
    const int kind = mark == SPARTAN_NEW_GAME_MARK_OWED ? SPARTAN_NEW_GAME_PLUS_GEAR : mark - (int)SPARTAN_NEW_GAME_MARK;
    return kind > 0 && kind < SPARTAN_NEW_GAME_KINDS ? kind : SPARTAN_NEW_GAME_NORMAL;
}

/* The difficulty being played (d85c: image+0x3c2852), from where the game writes it to a save. */
static const SpartanSignature spartanport_new_game_difficulty_site = {
    "48 8d 05 ?? ?? ?? ?? 8a 00 88 47 06 48 8d 05 ?? ?? ?? ?? 8a 00 88 47 07", 0};

/* A save (SAVEDATA) is a magic and parts, each a u16 size and its bytes. Part 3 is Kratos' block, from
 * SPARTAN_PLAYER_SAVED on; part 9 has the seconds played and the difficulty. */
enum { SPARTAN_SAVE_MAGIC = (int)0xc0ed0004, SPARTAN_SAVE_PLAYER = 3, SPARTAN_SAVE_STORY = 9,
       SPARTAN_SAVE_STORY_DIFFICULTY = 6, SPARTAN_SAVE_STORY_SIZE = 7,
       SPARTAN_PLAYER_SAVED = 0x170, SPARTAN_PLAYER_SAVED_SIZE = 0xb0 };
/* What is handed over once, for the player to spend: orbs, those already put towards each next level,
 * and the eyes, feathers and horns. */
enum { SPARTAN_PLAYER_ORBS = 0x1e8, SPARTAN_PLAYER_ORBS_SIZE = 4 + 7 * 2, SPARTAN_PLAYER_FINDS = 0x20d,
       SPARTAN_PLAYER_FINDS_SIZE = 3 };
/* The story item found in the Caverns, near the end: a save with it is of a story played through. */
#define SPARTAN_PLAYER_OWNED_LATE (1u << 3)

/* What New Game+ gives, of what the last story had. Owned: the number that gives it and its bit of SPARTAN_PLAYER_OWNED. Story keys
 * (relics and what opens the way) stay with the story, which counts on when they come. */
typedef struct { uint8_t number, at; } SpartanGear;
static const SpartanGear spartanport_new_game_owned[] = {
    {0x9d, 0}, {0x9f, 2}, {0xa8, 10},    /* the bow, the head and the boots */
    {0xa0, 15}, {0xa1, 16}, {0xa3, 18},  /* the three weapons after the blades */
    {0xa7, 9},                           /* rage */
};
/* With no save of that story left, the highest level of each byte from SPARTAN_PLAYER_LEVELS: health, magic, item bars, the three
 * items, the four weapons. */
enum { SPARTAN_PLAYER_LEVEL_COUNT = 10 };
static const uint8_t spartanport_new_game_levels[SPARTAN_PLAYER_LEVEL_COUNT] = {4, 5, 5, 1, 1, 1, 4, 4, 4, 4};
#endif
