/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SPARTAN_HUD_HOOK_H
#define SPARTAN_HUD_HOOK_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "signature.h"

/* F7 hides the combat HUD (key F7, SpartanSettings::hud_hidden). CUSA01623 v01.02, image offset
 * 0x1cbf07, in the routine that builds a view's projection (0x1cbdf0), orthographic branch: xmm1
 * has just been loaded with the 2D camera's width ([rcx+0xd8]; the caves 0 of the wide resolution
 * patches return here with it scaled). The combat HUD's camera (CAM_HUDCombatCam) has the same
 * width as the pause, video, end and loading cameras (32.0), and the game copies the camera out of
 * its R_UI.WAD record, so the launcher marks it in its copy of the WAD: 32.0 one unit up
 * (SPARTAN_HUD_MARK, launcher-rust/src/runner/pause_menu.rs; with a HUD scale the width is 32 / scale
 * one unit up, passed as --hud-mark). While the flag is set, the stub swaps
 * the marked camera's width for 1e30: the projection scales every vertex of that camera onto the
 * centre, so meters, orbs, prompts and counters draw no pixel, while the world and the other 2D
 * cameras stay. flag[0] is the request (the pad clears it while the overlay or a QTE prompt is up),
 * flag[1] counts the widths swapped. The stub then replays the two lea it covers; rax, the second
 * one's target, is free before it. */
enum { SPARTAN_HUD_HOOK_OFFSET = 0x1cbf07, SPARTAN_HUD_HOOK_LENGTH = 14 };
#define SPARTAN_HUD_MARK 0x42000001u
static const SpartanSignature spartanport_hud_site = {
    "48 8d b3 c0 00 00 00 48 8d 05 ?? ?? ?? ?? c5 f2 5e 10 c5 fa 10 9b 80 02 00 00", 0};

static inline int spartanport_hud_signature_match(const unsigned char *code, uint64_t size) {
    static const unsigned char lea[] = {0x48,0x8d,0xb3,0xc0,0x00,0x00,0x00, 0x48,0x8d,0x05};
    return size >= SPARTAN_HUD_HOOK_LENGTH && !memcmp(code, lea, sizeof(lea));
}

/* Where the covered lea rax, [rip+disp] points. */
static inline uintptr_t spartanport_hud_table(const unsigned char *site) {
    int32_t disp;
    memcpy(&disp, site + 10, 4);
    return (uintptr_t)site + SPARTAN_HUD_HOOK_LENGTH + (intptr_t)disp;
}

/* The camera's width bits the stub looks for: --hud-mark (the launcher passes it when a HUD scale
 * resized the camera, launcher-rust/src/runner/hud_layout.rs combat_mark), else SPARTAN_HUD_MARK. */
static inline uint32_t spartanport_hud_mark_parse(const char *text) {
    char *end = NULL;
    const unsigned long bits = text && *text ? strtoul(text, &end, 0) : 0;
    return bits && bits <= 0xffffffffUL && end && !*end ? (uint32_t)bits : SPARTAN_HUD_MARK;
}

static inline unsigned spartanport_hud_build_stub(unsigned char *out, uintptr_t flag, uintptr_t table, uintptr_t resume,
                                                  uint32_t mark) {
    static const unsigned char body[] = {
        0x48,0xb8, 0,0,0,0,0,0,0,0,                         /*  0 movabs rax, flag */
        0x83,0x38,0x00,                                     /* 10 cmp dword [rax], 0 */
        0x74,0x19,                                          /* 13 je replay */
        0x81,0xb9,0xd8,0x00,0x00,0x00, 0x01,0x00,0x00,0x42, /* 15 cmp dword [rcx+0xd8], SPARTAN_HUD_MARK */
        0x75,0x0d,                                          /* 25 jne replay */
        0xf0,0xff,0x40,0x04,                                /* 27 lock inc dword [rax+4] */
        0xb8,0xca,0xf2,0x49,0x71,                           /* 31 mov eax, 1e30f */
        0xc5,0xf9,0x6e,0xc8,                                /* 36 vmovd xmm1, eax */
        0x48,0x8d,0xb3,0xc0,0x00,0x00,0x00,                 /* 40 replay: lea rsi, [rbx+0xc0] */
        0x48,0xb8, 0,0,0,0,0,0,0,0,                         /* 47 movabs rax, table */
        0xff,0x25,0,0,0,0,                                  /* 57 jmp [rip+0] */
    };
    memcpy(out, body, sizeof(body));
    memcpy(out + 2, &flag, 8);
    memcpy(out + 21, &mark, 4);
    memcpy(out + 49, &table, 8);
    memcpy(out + sizeof(body), &resume, 8);
    return sizeof(body) + 8;
}
#endif
