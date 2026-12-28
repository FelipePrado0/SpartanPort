/* SPDX-License-Identifier: GPL-2.0-or-later */
/* New Game+ (src/runtime_new_game.c) against a fake Kratos. */
#undef NDEBUG
#include "../src/new_game_hook.h"
#include <assert.h>
#include <stdio.h>

int spartanport_new_game_install(uintptr_t set, uintptr_t player, uintptr_t playing);
uintptr_t spartanport_new_game_damage(int which, uintptr_t user);
int spartanport_new_game_choose(int kind);
void spartanport_new_game_tick(int live);
int spartanport_new_game_file_opened(const char *guest);
int spartanport_new_game_language(void);

static unsigned char kratos[0x240], *player = kratos;
static unsigned given;
static uint8_t playing;
/* The last story's save: only difficulty 1 has one. */
static unsigned char story[SPARTAN_PLAYER_SAVED_SIZE];
int runtime_savedata_last_story(int difficulty, unsigned char *block, char *name, size_t size) {
    if (difficulty != 1) return 0;
    memcpy(block, story, sizeof(story));
    snprintf(name, size, "test");
    return 1;
}
static void __attribute__((sysv_abi)) set(void *object, uint32_t number, uint64_t value, uint32_t index) {
    assert(object && !index);
    ++given;
    if (number == 0x77) kratos[0x1fe] = (unsigned char)value;
    else if (number == 0x7a) kratos[0x1ff] = (unsigned char)value;
    else for (unsigned i = 0; i < 7; ++i) {
        const SpartanGear gear = spartanport_new_game_owned[i];
        if (gear.number == number) kratos[SPARTAN_PLAYER_OWNED + gear.at / 8] |= (unsigned char)(1u << gear.at % 8);
    }
}

int main(void) {
    const float user_taken = 2, user_dealt = 1;
    assert(!spartanport_new_game_choose(2));
    assert(spartanport_new_game_damage(1, (uintptr_t)&user_taken) == (uintptr_t)&user_taken);
    assert(spartanport_new_game_install((uintptr_t)set, (uintptr_t)&player, (uintptr_t)&playing));
    const float *taken = (const float *)spartanport_new_game_damage(1, (uintptr_t)&user_taken);
    const float *dealt = (const float *)spartanport_new_game_damage(0, (uintptr_t)&user_dealt);

    /* No choice: nothing of the game's is touched. */
    static const unsigned char zero[sizeof(kratos)];
    spartanport_new_game_tick(1);
    assert(!memcmp(kratos, zero, sizeof(kratos)) && *taken == 2 && *dealt == 1 && !given);

    /* One taken back is forgotten. */
    assert(spartanport_new_game_choose(SPARTAN_NEW_GAME_PLUS_GEAR));
    spartanport_new_game_choose(-1);
    spartanport_new_game_tick(1);
    assert(!memcmp(kratos, zero, sizeof(kratos)));

    /* All the gear, once and only in play; and again after the story takes it. */
    spartanport_new_game_choose(SPARTAN_NEW_GAME_PLUS_GEAR);
    spartanport_new_game_tick(0);
    assert(kratos[SPARTAN_PLAYER_MARK] == SPARTAN_NEW_GAME_MARK_OWED && !given);
    spartanport_new_game_tick(1);
    assert(kratos[SPARTAN_PLAYER_MARK] == SPARTAN_NEW_GAME_MARK + SPARTAN_NEW_GAME_PLUS_GEAR);
    uint32_t owned;
    memcpy(&owned, kratos + SPARTAN_PLAYER_OWNED, 4);
    assert(owned == 0x58605u && given == 9 && !memcmp(kratos + 0x1fe, spartanport_new_game_levels, 10));
    assert(*taken == 3 && *dealt == 0.75f && kratos[SPARTAN_PLAYER_CHANGED] == SPARTAN_PLAYER_CHANGED_HUD);
    spartanport_new_game_tick(1);
    assert(given == 9);
    memset(kratos + 0x1c4, 0, 4);
    memset(kratos + 0x1fe, 0, 10);
    spartanport_new_game_tick(1);
    assert(given == 18 && !memcmp(kratos + 0x1fe, spartanport_new_game_levels, 10));
    spartanport_new_game_tick(0);
    assert(*taken == 2 && *dealt == 1 && !kratos[SPARTAN_PLAYER_MARK]);

    /* A save loaded from the title brings its mark before play. */
    kratos[SPARTAN_PLAYER_MARK] = SPARTAN_NEW_GAME_MARK + SPARTAN_NEW_GAME_PLUS;
    spartanport_new_game_tick(0);
    spartanport_new_game_tick(1);
    assert(*taken == 3 && given == 18);

    /* Another save loaded: its own mark counts, and a level above ours stays. */
    memset(kratos, 0, sizeof(kratos));
    spartanport_new_game_tick(1);
    assert(given == 18 && *taken == 2);
    spartanport_new_game_choose(SPARTAN_NEW_GAME_PLUS);
    spartanport_new_game_tick(1);
    assert(given == 18 && *taken == 3);
    spartanport_new_game_choose(SPARTAN_NEW_GAME_PLUS_GEAR);
    kratos[0x206] = 5;
    spartanport_new_game_tick(1);
    assert(kratos[0x206] == 5);
    spartanport_new_game_choose(SPARTAN_NEW_GAME_NORMAL);
    spartanport_new_game_tick(1);
    assert(*taken == 2 && spartanport_new_game_kind(SPARTAN_NEW_GAME_MARK + 4) == SPARTAN_NEW_GAME_NORMAL);

    /* With a save of that difficulty: what it had and no more, and its orbs and finds once. */
    memset(kratos, 0, sizeof(kratos));
    spartanport_new_game_tick(0);
    playing = 1;
    const float orbs = 1234;
    float have;
    const uint32_t had = 1u << 2 | 1u << 3 | 1u << 16;  /* the head, a story item, the whip */
    static const uint8_t levels[10] = {1, 2, 2, 1, 1, 1, 4, 2, 0, 3};
    memcpy(story + 0x1e8 - 0x170, &orbs, 4);
    story[0x1ec - 0x170] = 17;
    memcpy(story + 0x1c4 - 0x170, &had, 4);
    memcpy(story + 0x1fe - 0x170, levels, 10);
    memcpy(story + 0x20d - 0x170, "\5\4\3", 3);
    given = 0;
    spartanport_new_game_choose(SPARTAN_NEW_GAME_PLUS_GEAR);
    spartanport_new_game_tick(1);
    memcpy(&owned, kratos + SPARTAN_PLAYER_OWNED, 4);
    memcpy(&have, kratos + 0x1e8, 4);
    assert(owned == (1u << 2 | 1u << 16) && !memcmp(kratos + 0x1fe, levels, 10));
    assert(have == 1234 && kratos[0x1ec] == 17 && !memcmp(kratos + 0x20d, "\5\4\3", 3));
    memset(kratos + 0x1e8, 0, 4);  /* spent */
    kratos[0x207] = 4;             /* on this */
    kratos[0x206] = 0;             /* and the story takes that */
    spartanport_new_game_tick(1);
    memcpy(&have, kratos + 0x1e8, 4);
    assert(!have && kratos[0x207] == 4 && kratos[0x206] == 0 && kratos[0x204] == 4);
    /* A checkpoint from before they came owes them again. */
    kratos[SPARTAN_PLAYER_MARK] = SPARTAN_NEW_GAME_MARK_OWED;
    spartanport_new_game_tick(1);
    memcpy(&have, kratos + 0x1e8, 4);
    assert(have == 1234);
    /* The page speaks the game's language: its own language file says which, not a DLC's or another one. */
    assert(spartanport_new_game_file_opened("/app0/EXEC/WAD/PS4_LE/R_LANG_BR.WAD"));
    assert(!spartanport_new_game_file_opened("/app0/EXEC/DLC/DLC6/WAD/PS4_LE/R_LANG_EN.WAD"));
    assert(!spartanport_new_game_file_opened("/app0/EXEC/WAD/PS4_LE/R_LANG_EN.LOG"));
    assert(!spartanport_new_game_file_opened("/app0/EXEC/WAD/PS4_LE/SHELL.WAD"));
    assert(spartanport_new_game_language() == ('B' << 8 | 'R'));
    puts("new-game-test: OK");
    return 0;
}
