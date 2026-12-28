/* SPDX-License-Identifier: GPL-2.0-or-later */
/* New Game+ (src/new_game_hook.h): the start chosen in the difficulty screen, written into the story
 * when Kratos is first in play, and what it gives: what the last story of the same difficulty ended
 * with, from its newest save. Weapons and levels are kept every frame, as the story takes them away
 * early on; orbs and finds come once. */
#include "new_game_hook.h"
#include <stdio.h>

int runtime_savedata_last_story(int difficulty, unsigned char *player, char *name, size_t size);

#define ABI __attribute__((sysv_abi))

static SpartanGearSet gear_set;
static unsigned char *const *gear_player;
/* The start chosen, -1 for none. Written by the menu's builtin, taken in play: both the game's thread. */
static int chosen = -1;
static int geared, was_live;
static const uint8_t *difficulty;
/* What is given: the saved block of the last story, and the difficulty it is of. */
static unsigned char last[SPARTAN_PLAYER_SAVED_SIZE];
static int last_difficulty = -1;
#define LAST(at) (last + (at) - SPARTAN_PLAYER_SAVED)
/* Tougher enemies: what Kratos' and the others' hits are scaled by, over the player's own multipliers. */
static const float PLUS_TAKEN = 1.5f, PLUS_DEALT = 0.75f;
static const float *user_taken, *user_dealt;
static float taken = 1, dealt = 1;

int spartanport_new_game_install(uintptr_t set, uintptr_t player, uintptr_t playing) {
    difficulty = (const uint8_t *)playing;
    gear_set = (SpartanGearSet)set;
    gear_player = (unsigned char *const *)player;
    return set && player;
}

/* The multiplier the damage hook reads (which: 1 taken, 0 dealt), kept from the player's own by the tick. */
uintptr_t spartanport_new_game_damage(int which, uintptr_t user) {
    if (!gear_set) return user;
    *(which ? &user_taken : &user_dealt) = (const float *)user;
    *(which ? &taken : &dealt) = *(const float *)user;
    return (uintptr_t)(which ? &taken : &dealt);
}

/* Playing with gear nobody earned: no trophies for it. */
int spartanport_new_game_geared(void) { return geared; }

/* From the difficulty screen: a kind of start, or -1 when the player leaves it. 0: the port cannot. */
int spartanport_new_game_choose(int kind) {
    if (!gear_set) return 0;
    chosen = kind;
    return 1;
}

/* The two letters of the language file the game opened (R_LANG_FR.WAD), for the texts of the page. */
static int language;
int spartanport_new_game_file_opened(const char *guest) {
    const char *at = strstr(guest, "R_LANG_");
    if (!at || strstr(guest, "/DLC/") || strlen(at) != 13 || strcmp(at + 9, ".WAD")) return 0;
    language = at[7] << 8 | at[8];
    return 1;
}
int spartanport_new_game_language(void) { return language; }

static void read_last_story(void) {
    char name[64];
    last_difficulty = *difficulty;
    if (runtime_savedata_last_story(last_difficulty, last, name, sizeof(name))) {
        printf("New Game+: gear from the save %s\n", name);
    } else {
        uint32_t owned = 0;
        for (unsigned i = 0; i < sizeof(spartanport_new_game_owned) / sizeof(*spartanport_new_game_owned); ++i)
            owned |= 1u << spartanport_new_game_owned[i].at;
        memset(last, 0, sizeof(last));
        memcpy(LAST(SPARTAN_PLAYER_OWNED), &owned, sizeof(owned));
        memcpy(LAST(SPARTAN_PLAYER_LEVELS), spartanport_new_game_levels, SPARTAN_PLAYER_LEVEL_COUNT);
        printf("New Game+: no save of a story in this difficulty, so all the gear\n");
    }
    fflush(stdout);
}

static void keep_gear(unsigned char *player) {
    uint32_t owned, had;
    memcpy(&owned, player + SPARTAN_PLAYER_OWNED, sizeof(owned));
    memcpy(&had, LAST(SPARTAN_PLAYER_OWNED), sizeof(had));
    for (unsigned i = 0; i < sizeof(spartanport_new_game_owned) / sizeof(*spartanport_new_game_owned); ++i) {
        const SpartanGear *gear = &spartanport_new_game_owned[i];
        if (had & ~owned & 1u << gear->at) gear_set(&gear_set, gear->number, 1, 0);
    }
    for (unsigned i = 0; i < SPARTAN_PLAYER_LEVEL_COUNT; ++i) {
        unsigned char *level = player + SPARTAN_PLAYER_LEVELS + i;
        const uint8_t kept = LAST(SPARTAN_PLAYER_LEVELS)[i];
        if (*level >= kept) continue;
        /* Health and magic also move their bars, so they go through the game. The others are written
         * here: the game's setter would give the trophies for upgrades nobody bought. */
        if (i < 2) gear_set(&gear_set, i ? 0x7a : 0x77, kept, 0);
        else *level = kept;
        player[SPARTAN_PLAYER_CHANGED] |= SPARTAN_PLAYER_CHANGED_HUD;
    }
}

/* Every frame, on the game's thread. live: in play, not the title screen. */
void spartanport_new_game_tick(int live) {
    if (!gear_set) return;
    unsigned char *player = *gear_player;
    int kind = SPARTAN_NEW_GAME_NORMAL;
    if (player) {
        unsigned char *mark = player + SPARTAN_PLAYER_MARK;
        if (chosen >= 0) {
            /* From the title on, so that the story's first checkpoint already has it. */
            *mark = chosen == SPARTAN_NEW_GAME_PLUS_GEAR ? SPARTAN_NEW_GAME_MARK_OWED
                    : chosen ? (unsigned char)(SPARTAN_NEW_GAME_MARK + chosen) : 0;
            if (live) {
                printf("New Game+: %s\n", chosen == SPARTAN_NEW_GAME_PLUS_GEAR ? "with the last story's gear"
                                          : chosen ? "from scratch" : "a normal new game");
                fflush(stdout);
                chosen = -1;
            }
        } else if (was_live && !live) {
            *mark = 0;  /* back at the title: the game clears Kratos for the next start, but not this byte */
        }
        if (live) kind = spartanport_new_game_kind(*mark);
        if (kind == SPARTAN_NEW_GAME_PLUS_GEAR) {
            if (!geared || *difficulty != last_difficulty) read_last_story();
            keep_gear(player);
            if (*mark == SPARTAN_NEW_GAME_MARK_OWED) {
                memcpy(player + SPARTAN_PLAYER_ORBS, LAST(SPARTAN_PLAYER_ORBS), SPARTAN_PLAYER_ORBS_SIZE);
                memcpy(player + SPARTAN_PLAYER_FINDS, LAST(SPARTAN_PLAYER_FINDS), SPARTAN_PLAYER_FINDS_SIZE);
                player[SPARTAN_PLAYER_CHANGED] |= SPARTAN_PLAYER_CHANGED_HUD;
                *mark = SPARTAN_NEW_GAME_MARK + SPARTAN_NEW_GAME_PLUS_GEAR;
            }
        }
    }
    was_live = live;
    geared = kind == SPARTAN_NEW_GAME_PLUS_GEAR;
    if (user_taken) taken = *user_taken * (kind ? PLUS_TAKEN : 1);
    if (user_dealt) dealt = *user_dealt * (kind ? PLUS_DEALT : 1);
}
