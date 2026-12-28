/* Free camera (src/camera_hook.h): the gameplay view's camera, orbited by the shared state before
 * the game derives the frame's matrices and culling from it.
 *
 * SPARTAN_FREE_CAMERA_DEBUG=yaw,pitch[,distance]: a fixed offset in degrees around a pivot
 * `distance` game units ahead of the camera (0, the default: in place), without any input.
 * SPARTAN_FREE_CAMERA_UP=x,y,z: the world's vertical axis (default 0,1,0).
 * SPARTAN_FREE_CAMERA_LOG=1: prints a table of the views the hook saw (which one it turns, their
 * cameras, positions and projections) every few seconds. */
#define _GNU_SOURCE
#include "runtime.h"
#include "camera_hook.h"
#include "scenery_hook.h"
#include "target_hook.h"
#include "actor_hook.h"
#include "gpu/spartanportgpu.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static SpartanCameraState camera_state;
static float camera_up[3] = {0, 1, 0};
static int camera_log;

/* The pivot: SPARTAN_FREE_CAMERA_DISTANCE (or the debug offset's third number) when given, a point
 * that far ahead; else Kratos (the player's object, src/camera_hook.h) while he is near the
 * camera; else the point the game's camera looks at, whose distance is the manager's +0xa4, read
 * whenever the controller writes the camera. */
static float camera_target_distance;
static int camera_fixed_distance;
static SpartanCameraState camera_orbit_state(void) {
    SpartanCameraState state = camera_state;
    if (!camera_fixed_distance) state.distance = camera_target_distance;
    return state;
}

/* Back to the game's framing (a cut, another camera); the debug offset stays. */
static int camera_debug;
static void camera_recenter(void) {
    if (!camera_debug) camera_state.yaw = camera_state.pitch = 0;
}

enum { CAMERA_SHOULDER_FAR = 50, CAMERA_SHOULDER_NEAR = 45 };  /* past this the shoulder camera gives the picture back */
enum { CAMERA_PLAYER_REACH = 60 };  /* farther than this from the camera, the camera is not following him */
static const uint64_t *camera_player_global;
void spartanport_camera_set_player_global(uintptr_t address) { camera_player_global = (const uint64_t *)address; }

/* Kratos's position when the player's object is there and he is within reach of the camera. */
static int camera_player(const float *eye, float *position) {
    if (!camera_player_global || camera_fixed_distance) return 0;
    const uint64_t player = *camera_player_global;
    if (player < 0x10000 || player & 0xf) return 0;
    memcpy(position, (const unsigned char *)(uintptr_t)player + SPARTAN_CAMERA_PLAYER_POSITION, 3 * sizeof(float));
    const float d[3] = {position[0] - eye[0], position[1] - eye[1], position[2] - eye[2]};
    const float distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    return distance > 0.5f && distance < CAMERA_PLAYER_REACH;  /* also false for NaN */
}

/* The title screen is the Shell level (Kratos is there too, on his rock): from the game opening
 * SHELL.WAD until it opens a level of play, named by three letters and three digits (OLY150.WAD,
 * BAS400AI1CENT.WAD; HDS675SHELL.WAD belongs to the title) or CHALLENGE01.WAD and the like. Its
 * menu takes the sticks as they are and its camera stays the game's. runtime_file.c tells. */
static volatile int camera_title;
/* A new game opens its level while the title still shows (the difficulty, the opening film): until
 * Kratos leaves the title's rock the camera stays the game's. */
static const float CAMERA_TITLE_ROCK = 20;
static volatile int camera_on_rock;
static float camera_rock[3];
static int camera_body_position(float *position);
static int camera_upper(char c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }
static int camera_name_has(const char *name, const char *word) {
    for (; *name; ++name) {
        size_t i = 0;
        while (word[i] && camera_upper(name[i]) == word[i]) ++i;
        if (!word[i]) return 1;
    }
    return 0;
}
void spartanport_camera_file_opened(const char *guest) {
    const char *slash = strrchr(guest, '/');
    const char *name = slash ? slash + 1 : guest;
    const size_t n = strlen(name);
    if (n < 5 || !camera_name_has(name + n - 4, ".WAD")) return;
    if (camera_log) { printf("Free camera: level file %s\n", guest); fflush(stdout); }
    int title = -1;
    if (camera_name_has(name, "SHELL")) title = camera_name_has(name, "SHELL.WAD") && n == 9 ? 1 : -1;
    else if (camera_name_has(name, "CHALLENGE")) title = 0;
    else if (n >= 10) {
        int level = 1;
        for (int i = 0; i < 6; ++i) {
            const char c = (char)camera_upper(name[i]);
            if (i < 3 ? c < 'A' || c > 'Z' : c < '0' || c > '9') level = 0;
        }
        if (level) title = 0;
    }
    if (title < 0 || title == camera_title) return;
    camera_on_rock = !title && camera_body_position(camera_rock);
    camera_title = title;
    printf("Free camera: %s (%s)\n", title ? "title screen, the game's camera" : "in play", name);
    fflush(stdout);
    spartanportgpu_fov_title(title);
}
int spartanport_camera_live(void) {
    if (camera_title) return 0;
    if (!camera_on_rock) return 1;
    float at[3];
    if (!camera_body_position(at)) return 0;
    const float d[3] = {at[0] - camera_rock[0], at[1] - camera_rock[1], at[2] - camera_rock[2]};
    if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < CAMERA_TITLE_ROCK * CAMERA_TITLE_ROCK) return 0;
    camera_on_rock = 0;
    return 1;
}

/* The player has the controls: no scene, door or script took them and the game is in play (src/camera_hook.h). */
static const volatile int *control_locked, *control_state;
void spartanport_camera_set_control(uintptr_t locked, uintptr_t state) {
    control_locked = (const volatile int *)locked;
    control_state = (const volatile int *)state;
}
/* The game's own menu flags (src/graphics_hook.h): the shell, the pause menu and the upgrades. */
static const volatile int *control_menus[3];
void spartanport_camera_set_menus(const uintptr_t menus[3]) {
    for (int i = 0; i < 3; ++i) control_menus[i] = (const volatile int *)menus[i];
}
static int camera_menu(void) {
    for (int i = 0; i < 3; ++i) if (control_menus[i] && *control_menus[i]) return 1;
    return 0;
}
static int camera_controlled(void) {
    return !control_locked || (!*control_locked && *control_state == SPARTAN_CAMERA_STATE_PLAY);
}

uintptr_t spartanport_camera_state_address(void) { return (uintptr_t)&camera_state; }

static void camera_configure_stick(void);
static float shoulder_side_clear = 1, shoulder_back_clear = 1;  /* the share of each way the walls leave */
static float shoulder_lens, shoulder_lens_written;  /* degrees: the game's own and the one in its camera */
static void camera_watch(uint64_t node);
static void camera_watch_report(void);

/* Reads the variables; 1 when the debug offset turned the camera on. */
int spartanport_camera_configure(void) {
    const char *up = getenv("SPARTAN_FREE_CAMERA_UP");
    float x, y, z;
    if (up && sscanf(up, "%f,%f,%f", &x, &y, &z) == 3) {
        const float length = sqrtf(x * x + y * y + z * z);
        if (length > 0) { camera_up[0] = x / length; camera_up[1] = y / length; camera_up[2] = z / length; }
    }
    const char *log = getenv("SPARTAN_FREE_CAMERA_LOG");
    camera_log = log && *log && strcmp(log, "0");
    camera_configure_stick();
    const char *debug = getenv("SPARTAN_FREE_CAMERA_DEBUG");
    float yaw, pitch, distance = camera_state.distance;
    const int numbers = debug ? sscanf(debug, "%f,%f,%f", &yaw, &pitch, &distance) : 0;
    if (numbers < 2) return 0;
    camera_debug = 1;
    if (numbers == 3) camera_fixed_distance = 1;
    camera_state.yaw = yaw * 0.017453292f;
    camera_state.pitch = pitch * 0.017453292f;
    camera_state.distance = distance;
    camera_state.enabled = 1;
    return 1;
}

/* The right stick turns the camera (runtime_pad.c) while the menu's or the launcher's Free camera is on
 * (free_camera in spartanport.ini, SPARTAN_FREE_CAMERA) and the hook is in.
 * SPARTAN_FREE_CAMERA_DISTANCE: the pivot's distance ahead of the camera, in game units (0: in
 * place); by default the camera turns around the point it looks at (Kratos in play).
 * SPARTAN_FREE_CAMERA_LIMITS=yaw,pitch: the most it turns from the game's camera, in degrees; a
 * yaw of 180 or more (the default) turns all the way around Kratos; the pitch goes up to 70 by
 * default, short of looking straight down (the floor stops it first going down).
 * SPARTAN_FREE_CAMERA_RAY=kinds,excluded (hex): the walls' raycast filter (src/camera_hook.h).
 * SPARTAN_FREE_CAMERA_FLOOR: how far above Kratos's feet the camera stays when it orbits him, in
 * game units (default 0.5; negative: no floor). Until the port knows the level's collision, his feet
 * stand for the ground under the camera. */
/* SPARTAN_SHOULDER_CAMERA_PLACE=height,side,distance: the shoulder camera's framing, in game units. */
static SpartanCameraShoulder shoulder_place = {0.45f, 0.6f, 2.8f};
enum { CAMERA_YAW_SPEED = 120, CAMERA_PITCH_SPEED = 80 };  /* degrees per second at full tilt */
static const float CAMERA_RECENTER_SECONDS = 0.3f;
static int camera_stick;
static float camera_limits[2] = {180, 70};
static float camera_floor = 0.5f;
static uint32_t camera_ray_kinds = SPARTAN_CAMERA_RAY_KINDS, camera_ray_excluded = SPARTAN_CAMERA_RAY_EXCLUDED;

int spartanport_camera_stick_enabled(void) { return camera_stick; }

/* The player's switch (G, a tap of L3: runtime_pad.c), for the boss fights: off, the camera goes
 * back to the game's and the right stick is the game's again. */
static int camera_off;
int spartanport_camera_on(void) {
    return (spartanportgpu_free_camera() || spartanportgpu_shoulder_camera()) && !camera_off;
}
/* The turn from the game's camera around the vertical axis, radians (positive: to the left). */
float spartanport_camera_yaw(void) { return camera_state.yaw; }
void spartanport_camera_toggle(void) {
    if (!spartanportgpu_free_camera() && !spartanportgpu_shoulder_camera()) return;  /* off in the menu: nothing to switch */
    camera_off = !camera_off;
    printf("Free camera: %s\n", camera_off ? "off (the game's camera)" : "on");
    fflush(stdout);
}

static void camera_configure_stick(void) {
    camera_stick = 1;
    const char *distance = getenv("SPARTAN_FREE_CAMERA_DISTANCE");
    if (distance) {
        camera_state.distance = strtof(distance, NULL);
        camera_fixed_distance = 1;
    }
    const char *limits = getenv("SPARTAN_FREE_CAMERA_LIMITS");
    float yaw, pitch;
    if (limits && sscanf(limits, "%f,%f", &yaw, &pitch) == 2 && yaw >= 0 && pitch >= 0) {
        camera_limits[0] = yaw;
        camera_limits[1] = pitch;
    }
    const char *ray = getenv("SPARTAN_FREE_CAMERA_RAY");
    unsigned kinds, excluded;
    if (ray && sscanf(ray, "%x,%x", &kinds, &excluded) == 2) {
        camera_ray_kinds = kinds;
        camera_ray_excluded = excluded;
    }
    const char *place = getenv("SPARTAN_SHOULDER_CAMERA_PLACE");
    SpartanCameraShoulder wanted;
    if (place && sscanf(place, "%f,%f,%f", &wanted.height, &wanted.side, &wanted.distance) == 3 && wanted.distance > 0)
        shoulder_place = wanted;
    const char *floor = getenv("SPARTAN_FREE_CAMERA_FLOOR");
    if (floor) camera_floor = strtof(floor, NULL);
    camera_state.enabled = 1;
}

/* Within the limit; with no limit (180 degrees or more) wrapped into -180..180 instead, so the
 * camera goes on around and a return to the game's camera takes the short way. */
static float clamp_angle(float value, float limit_degrees) {
    const float pi = 3.14159265f;
    if (limit_degrees >= 180) return value > pi ? value - 2 * pi : value < -pi ? value + 2 * pi : value;
    const float limit = limit_degrees * 0.017453292f;
    return value > limit ? limit : value < -limit ? -limit : value;
}

/* The shoulder camera (shoulder_camera in spartanport.ini, SPARTAN_SHOULDER_CAMERA): the player owns
 * where it looks, so the game's own camera turning does not turn it. shoulder_share goes from the
 * game's framing (0) to the shoulder's (1); it gives the picture back while a prompt is up, while
 * something other than the camera controller moves the camera (a scripted scene), while the player does
 * not have the controls and while the game's camera stands far away to show something large. */
static const float SHOULDER_UP = 1.3f, SHOULDER_DOWN = -1.2f, SHOULDER_START = -0.12f, SHOULDER_SECONDS = 0.5f,
                   SHOULDER_SIDE_LEAST = 0.5f;
static float shoulder_share, shoulder_heading, shoulder_elevation;
static volatile int shoulder_scripted = 1, shoulder_far, shoulder_staged;
static int shoulder_active(void) { return spartanportgpu_shoulder_camera() || shoulder_share > 0; }
static uint64_t shoulder_body(void);
/* On a wall or a ceiling the shoulder's place is in the rock: the game's camera shows the climb. */
static unsigned shoulder_move(void) {
    const uint64_t body = shoulder_body();
    return body < 0x10000 || body & 0xf ? 0 : *(const uint16_t *)(uintptr_t)(body + SPARTAN_CAMERA_BODY_MOVE);
}
static const uint64_t *shoulder_kratos_global;
static uint32_t shoulder_flags(void) {
    const uint64_t kratos = shoulder_kratos_global ? *shoulder_kratos_global : 0;
    return kratos >= 0x10000 && !(kratos & 7) ? *(const uint32_t *)(uintptr_t)(kratos + SPARTAN_CAMERA_KRATOS_FLAGS) : 0;
}
/* He flies up or falls down a shaft, dodging what is in the way. */
static int shoulder_shaft(void) {
    return shoulder_kratos_global && shoulder_move() & SPARTAN_CAMERA_MOVE_FLY && !(shoulder_flags() & SPARTAN_CAMERA_KRATOS_GLIDE);
}
static float shoulder_shaft_for;  /* seconds: the wings open a moment before the game marks a glide */
/* An animation carries him: a scene acted in the level (his own moves, blows and spells never do). */
static int shoulder_carried(void) {
    const uint64_t body = shoulder_kratos_global ? shoulder_body() : 0;
    return body >= 0x10000 && !(body & 0xf) &&
           (*(const uint32_t *)(uintptr_t)(body + SPARTAN_CAMERA_BODY_FLAGS) & SPARTAN_CAMERA_BODY_CARRIED) == SPARTAN_CAMERA_BODY_CARRIED;
}
static float shoulder_carried_for;  /* seconds */
static int shoulder_acting(void) {
    return shoulder_carried() && (shoulder_carried_for > 0.25f ||  /* less can be an enemy's blow */
                                  shoulder_flags() & SPARTAN_CAMERA_KRATOS_UNHURT);
}
/* A scene's move plays on him. The game's thread only: the list changes under any other. */
static int shoulder_stage(void) {
    const uint64_t body = shoulder_kratos_global ? shoulder_body() : 0;
    const uint64_t animator = body >= 0x10000 && !(body & 0xf) ? spartanport_target_at(body, SPARTAN_CAMERA_BODY_ANIMATOR) : 0;
    if (!animator) return 0;
    uint64_t node = spartanport_target_at(animator, SPARTAN_CAMERA_ANIMATOR_MOVES);
    for (int i = 0; i < 8 && node && node != animator + SPARTAN_CAMERA_ANIMATOR_MOVES; ++i) {
        const uint64_t move = spartanport_target_at(node, SPARTAN_CAMERA_MOVE_NODE);
        uint32_t flags;
        if (!move || !spartanport_target_copy(&flags, move + SPARTAN_CAMERA_MOVE_FLAGS, sizeof(flags))) flags = 0;
        const uint32_t scene = shoulder_staged ? SPARTAN_CAMERA_MOVE_STAGED : SPARTAN_CAMERA_MOVE_SCENE;
        if ((flags & scene) == scene && !(flags & SPARTAN_CAMERA_MOVE_BLOW)) return 1;
        node = spartanport_target_at(node, 0);
    }
    return 0;
}
/* A scene where Kratos stands and listens (Daedalus) gives none of those signs, but the game's camera
 * cuts from shot to shot while he does not move, or as he is put in his place: in play it never does.
 * From such a cut the picture is the game's until he walks away. A level that just loaded does not count. */
static int camera_body_position(float *position);
static volatile int shoulder_shots, shoulder_cut_seen;
static void shoulder_watch_shots(float seconds) {
    static const float STANDING = 0.3f, PLACED = 0.3f, SETTLED = 2, STEP = 0.1f, WALKED = 0.5f, PUT = 2;
    static float last[3], anchor[3], shot[3], standing, settled, placed, cut;
    float at[3];
    const int seen = __atomic_exchange_n(&shoulder_cut_seen, 0, __ATOMIC_RELAXED);
    if (!camera_body_position(at)) { shoulder_shots = 0; standing = settled = placed = cut = 0; return; }
    const float moved = hypotf(hypotf(at[0] - last[0], at[1] - last[1]), at[2] - last[2]);
    memcpy(last, at, sizeof(last));
    settled = camera_controlled() ? settled + seconds : 0;
    placed = moved > PUT ? PLACED : placed - seconds;
    cut = seen ? PLACED : cut - seconds;
    const int stood = standing >= STANDING;
    if (hypotf(hypotf(at[0] - anchor[0], at[1] - anchor[1]), at[2] - anchor[2]) > STEP) {
        memcpy(anchor, at, sizeof(anchor));
        standing = 0;
    } else standing += seconds;
    if (settled > SETTLED && ((seen && stood) || (cut > 0 && placed > 0))) {
        if (!shoulder_shots && camera_log) { printf("Shoulder camera: the game cut to a shot, its framing until he walks\n"); fflush(stdout); }
        shoulder_shots = 1;
        shoulder_share = 0;
        memcpy(shot, at, sizeof(shot));
    } else if (shoulder_shots && hypotf(hypotf(at[0] - shot[0], at[1] - shot[1]), at[2] - shot[2]) > WALKED) {
        shoulder_shots = 0;
        if (camera_log) { printf("Shoulder camera: he walks, the shots are over\n"); fflush(stdout); }
    }
}
/* The picture belongs to the game now. */
static int shoulder_away(void) {
    return shoulder_shots || shoulder_scripted || shoulder_far || shoulder_staged || (shoulder_move() & SPARTAN_CAMERA_MOVE_CLIMB) || shoulder_shaft_for > 0.05f || shoulder_acting() || !camera_controlled() || !spartanportgpu_shoulder_camera();
}
/* The target lock (a tap of R3 or its key: runtime_pad.c; target_lock in spartanport.ini): the camera
 * keeps a creature in the middle of the picture and Kratos beside it. The pad's thread asks; the
 * game's, which moves the creatures, answers in target_step. */
static volatile int target_asked, target_side, target_held;
static float target_push;  /* how far the player pushed the view to a side for another target */
void spartanport_camera_target(void) {
    if (spartanportgpu_shoulder_camera() && spartanportgpu_target_lock() && !camera_off) target_asked = 1;
}
static void shoulder_look(float left, float up) {
    if (target_held) {
        /* The view is the lock's: a push to a side of TARGET_PUSH in one go asks for the next target there. */
        static const float TARGET_PUSH = 0.35f, TARGET_REST = 0.02f;
        static int spent;
        if (fabsf(left) < 1e-5f) { target_push *= 0.8f; if (fabsf(target_push) < TARGET_REST) spent = 0; return; }
        if (target_push * left < 0) { target_push = 0; spent = 0; }
        target_push += left;
        if (!spent && fabsf(target_push) > TARGET_PUSH) { target_side = left > 0 ? 1 : -1; spent = 1; }
        return;
    }
    shoulder_heading = clamp_angle(shoulder_heading + left, 180);
    const float elevation = shoulder_elevation + up;
    shoulder_elevation = elevation > SHOULDER_UP ? SHOULDER_UP : elevation < SHOULDER_DOWN ? SHOULDER_DOWN : elevation;
}

/* x, y: the stick in -1..1 (right, down), past its dead zone; seconds since the last read.
 * recenter: back to the game's camera over CAMERA_RECENTER_SECONDS (a stick prompt). */
void spartanport_camera_steer(float x, float y, float seconds, int recenter) {
    if (shoulder_active()) {
        /* Between two shots of a scene the game looks in play for a moment: only a whole second of it counts. */
        static const float SHOULDER_REST = 1;
        static float rest;
        shoulder_carried_for = shoulder_carried() ? shoulder_carried_for + seconds : 0;
        shoulder_shaft_for = shoulder_shaft() ? shoulder_shaft_for + seconds : 0;
        shoulder_watch_shots(seconds);
        const int gone = recenter || shoulder_away();
        rest = gone ? SHOULDER_REST : rest - seconds;
        const int away = gone || rest > 0;
        const float share = shoulder_share + (away ? -1 : 1) * seconds / SHOULDER_SECONDS;
        if (!away) shoulder_look(-x * CAMERA_YAW_SPEED * 0.017453292f * seconds, -y * CAMERA_PITCH_SPEED * 0.017453292f * seconds);
        shoulder_share = share > 1 ? 1 : share < 0 ? 0 : share;
        if (shoulder_share <= 0) camera_state.yaw = camera_state.pitch = 0;  /* nothing left for the free camera */
        return;
    }
    if (recenter) {
        const float keep = seconds >= CAMERA_RECENTER_SECONDS ? 0 : 1 - seconds / CAMERA_RECENTER_SECONDS;
        camera_state.yaw *= keep;
        camera_state.pitch *= keep;
        return;
    }
    /* Right turns the camera right (a negative turn around the vertical axis), up looks up. */
    camera_state.yaw = clamp_angle(camera_state.yaw - x * CAMERA_YAW_SPEED * 0.017453292f * seconds, camera_limits[0]);
    camera_state.pitch = clamp_angle(camera_state.pitch - y * CAMERA_PITCH_SPEED * 0.017453292f * seconds,
                                     camera_limits[1]);
}

/* The mouse turns the camera by an angle, not a speed: right turns it right, down looks down. */
void spartanport_camera_look(float right_degrees, float down_degrees) {
    if (shoulder_active()) {
        shoulder_look(-right_degrees * 0.017453292f, -down_degrees * 0.017453292f);
        return;
    }
    camera_state.yaw = clamp_angle(camera_state.yaw - right_degrees * 0.017453292f, camera_limits[0]);
    camera_state.pitch = clamp_angle(camera_state.pitch - down_degrees * 0.017453292f, camera_limits[1]);
}

/* The game's global that holds the view the camera stack attaches to (probe.c). */
static const uint64_t *camera_view_global;
void spartanport_camera_set_view_global(uintptr_t address) { camera_view_global = (const uint64_t *)address; }

/* The priority of the camera driving the view (the head of its list), or -1 without one. */
static int camera_priority(const unsigned char *render_view, uint64_t *node) {
    const uint64_t head = (uint64_t)(uintptr_t)(render_view + SPARTAN_CAMERA_LIST);
    const uint64_t first = *(const uint64_t *)(render_view + SPARTAN_CAMERA_LIST);
    if (!first || first == head) return -1;
    *node = *(const uint64_t *)(uintptr_t)(first + SPARTAN_CAMERA_LIST_NODE);
    return (int)*(const uint32_t *)(uintptr_t)(first + SPARTAN_CAMERA_LIST_PRIORITY);
}

/* SPARTAN_FREE_CAMERA_LOG: every view (and the caller that updated it) the hook saw in the last
 * CAMERA_LOG_SECONDS, as a table. */
enum { CAMERA_LOG_VIEWS = 48, CAMERA_LOG_SECONDS = 3 };
static struct {
    uint64_t view, caller, node;
    uint32_t updates;
    int priority, target;
    float position[3], projection, axis[3];
} camera_views[CAMERA_LOG_VIEWS];
static time_t camera_log_last;
static void camera_note(const unsigned char *render_view, uint64_t caller, int priority, uint64_t node, int target) {
    const uint64_t view = (uint64_t)(uintptr_t)render_view;
    for (int i = 0; i < CAMERA_LOG_VIEWS; ++i) {
        if (camera_views[i].view && (camera_views[i].view != view || camera_views[i].caller != caller)) continue;
        const float *w = (const float *)(render_view + SPARTAN_CAMERA_WORLD);
        camera_views[i].view = view;
        camera_views[i].caller = caller;
        camera_views[i].node = node;
        camera_views[i].priority = priority;
        camera_views[i].target = target;
        ++camera_views[i].updates;
        memcpy(camera_views[i].position, w + 12, sizeof(camera_views[i].position));
        memcpy(camera_views[i].axis, w + 8, sizeof(camera_views[i].axis));
        camera_views[i].projection = ((const float *)(render_view + SPARTAN_CAMERA_PROJECTION))[11];
        break;
    }
    const time_t now = time(NULL);
    if (now - camera_log_last < CAMERA_LOG_SECONDS) return;
    camera_log_last = now;
    const uint64_t global = camera_view_global ? *camera_view_global : 0;
    float kratos[3] = {0, 0, 0};
    const float *eye = (const float *)(render_view + SPARTAN_CAMERA_WORLD) + 12;
    const int pivot = camera_player(eye, kratos);
    const float to[3] = {kratos[0] - eye[0], kratos[1] - eye[1], kratos[2] - eye[2]};
    printf("Free camera: views in the last %d s (yaw %.1f pitch %.1f focus %.1f, Kratos %.1f %.1f %.1f %.1f away%s)\n",
           CAMERA_LOG_SECONDS, camera_state.yaw * 57.29578f, camera_state.pitch * 57.29578f,
           camera_orbit_state().distance, kratos[0], kratos[1], kratos[2],
           sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]), pivot ? ", the pivot" : "");
    printf("Shoulder camera: share %.2f heading %.1f elevation %.1f clear %.2f %.2f lens %.1f of %.1f controls %d state %d move %#x, "
           "%u writes in %u views%s%s\n", shoulder_share,
           shoulder_heading * 57.29578f, shoulder_elevation * 57.29578f, shoulder_side_clear, shoulder_back_clear,
           shoulder_lens_written, shoulder_lens, control_locked ? !*control_locked : -1, control_state ? *control_state : -1, shoulder_move(),
           spartanport_camera_writes(), camera_state.heartbeat, shoulder_scripted ? ", scripted" : shoulder_shots ? ", shots" : "", shoulder_staged ? ", staged" : shoulder_far ? ", far" : "");
    for (int i = 0; i < CAMERA_LOG_VIEWS && camera_views[i].view; ++i) {
        printf("  view %#llx%s%s caller %#llx updates %u camera %#llx priority %#x projection[2][3] %.2f "
               "position %.1f %.1f %.1f axis %.2f %.2f %.2f\n", (unsigned long long)camera_views[i].view,
               camera_views[i].view == global ? " (global)" : "", camera_views[i].target ? " (target)" : "",
               (unsigned long long)camera_views[i].caller, camera_views[i].updates,
               (unsigned long long)camera_views[i].node, camera_views[i].priority, camera_views[i].projection,
               camera_views[i].position[0], camera_views[i].position[1], camera_views[i].position[2],
               camera_views[i].axis[0], camera_views[i].axis[1], camera_views[i].axis[2]);
    }
    camera_watch_report();
    fflush(stdout);
    memset(camera_views, 0, sizeof(camera_views));
}

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
int spartanport_target_copy(void *to, uint64_t from, size_t bytes) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)from, to, bytes, &got) && got == bytes;
}
#else
#include <sys/uio.h>
#include <unistd.h>
int spartanport_target_copy(void *to, uint64_t from, size_t bytes) {
    const struct iovec local = {to, bytes}, remote = {(void *)(uintptr_t)from, bytes};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)bytes;
}
#endif
#ifdef _WIN32
/* SPARTAN_FREE_CAMERA_WATCH=1 (reverse engineering): once the gameplay view is known, hardware
 * data breakpoints on its camera node (the local matrix at +0x40 and its position row +0x70, the
 * world matrix at +0x90 and its position row +0xc0, 8 bytes each, read or write) in every thread
 * of the process; each instruction that touched them is counted and listed with the view table.
 * The address printed is the instruction after the access (a data breakpoint traps after it).
 * SPARTAN_FREE_CAMERA_WATCH=player: writes to Kratos's position (the player's object +0x70 and
 * +0x78) instead, each site with the return addresses of its first hit (the rbp chain): the code
 * that moves him, which asks the level's collision where he may go.
 * SPARTAN_FREE_CAMERA_WATCH=actor: the player's object turned out to be the camera's target, not
 * Kratos. Once Kratos has been hit (the damage hook records his actor, src/actor_hook.h) the actor,
 * and the objects its first ACTOR_BYTES point at, are searched for three floats that follow the
 * target as he moves; the place that matched every look is watched for writes as above.
 * SPARTAN_FREE_CAMERA_WATCH=actor:a0 watches that place of the actor (hex) at once: +0xa0 is his
 * position row, the one the scene node is built from (0x44fa60). */
enum { WATCH_SITES = 64, WATCH_FRAMES = 8 };
static const unsigned watch_camera_offsets[4] = {0x40, 0x70, 0x90, 0xc0};
static const unsigned watch_player_offsets[4] = {0x70, 0x78, 0x70, 0x78};
static const unsigned watch_actor_offsets[4] = {0, 8, 0, 8};
static const unsigned *watch_offsets = watch_camera_offsets;
static struct {
    uint64_t rip;
    unsigned slot;
    volatile LONG hits;
    uint64_t frames[WATCH_FRAMES];
} watch_sites[WATCH_SITES];
static volatile LONG watch_count;
static uint64_t watch_node;
static int watch_player;

/* The return addresses up the rbp chain, while it stays inside this thread's stack. */
static void watch_backtrace(const CONTEXT *c, uint64_t *frames) {
    const uint64_t base = __readgsqword(0x08), limit = __readgsqword(0x10);
    uint64_t rbp = c->Rbp;
    for (int i = 0; i < WATCH_FRAMES; ++i) {
        if (rbp < limit || rbp + 16 > base || rbp & 7) break;
        frames[i] = ((const uint64_t *)(uintptr_t)rbp)[1];
        const uint64_t next = ((const uint64_t *)(uintptr_t)rbp)[0];
        if (next <= rbp) break;
        rbp = next;
    }
}

static LONG CALLBACK watch_handler(EXCEPTION_POINTERS *info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = info->ContextRecord;
    const DWORD64 status = c->Dr6 & 0xf;
    if (!status) return EXCEPTION_CONTINUE_SEARCH;
    const unsigned slot = status & 1 ? 0 : status & 2 ? 1 : status & 4 ? 2 : 3;
    const uint64_t rip = c->Rip;
    int i = 0;
    for (; i < watch_count; ++i)
        if (watch_sites[i].rip == rip && watch_sites[i].slot == slot) break;
    if (i == watch_count && i < WATCH_SITES) {
        watch_sites[i].slot = slot;
        watch_backtrace(c, watch_sites[i].frames);
        watch_sites[i].rip = rip;  /* a race between threads may list a site twice: harmless */
        InterlockedIncrement(&watch_count);
    }
    if (i < WATCH_SITES) InterlockedIncrement(&watch_sites[i].hits);
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* Sets the four breakpoints in every other thread (suspended while their context changes). */
static DWORD WINAPI watch_arm(void *unused) {
    (void)unused;
    const DWORD self = GetCurrentThreadId(), process = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 entry = {.dwSize = sizeof(entry)};
    unsigned armed = 0;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self) continue;
        HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE,
                                   entry.th32ThreadID);
        if (!thread) continue;
        if (SuspendThread(thread) != (DWORD)-1) {
            CONTEXT c = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
            if (GetThreadContext(thread, &c)) {
                c.Dr0 = watch_node + watch_offsets[0];
                c.Dr1 = watch_node + watch_offsets[1];
                c.Dr2 = watch_node + watch_offsets[2];
                c.Dr3 = watch_node + watch_offsets[3];
                c.Dr6 = 0;
                /* L0-L3 on; each RW = 11 (read or write), LEN = 10 (8 bytes). The player: L0-L1,
                 * RW = 01 (write). */
                c.Dr7 = watch_player ? 0x5 | 0x99ull << 16 : 0x55 | 0xbbbbull << 16;
                armed += SetThreadContext(thread, &c) != 0;
            }
            ResumeThread(thread);
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    printf("Free camera: watching %s %#llx in %u threads\n", watch_player ? "the player's object" : "camera node",
           (unsigned long long)watch_node, armed);
    fflush(stdout);
    return 0;
}

extern uintptr_t spartanport_actor_slots_address(void);
static int scan_read(uint64_t address, void *out, size_t size);

/* Places (actor +a, or actor +a -> +b) holding the target's position: x and z within ACTOR_REACH,
 * y within ACTOR_HEIGHT (the target may sit above his feet). */
enum { ACTOR_BYTES = 0x800, ACTOR_POINTED = 0x200, ACTOR_PLACES = 256, ACTOR_LOOKS = 6, ACTOR_FRAMES = 90 };
static const float ACTOR_REACH = 1.5f, ACTOR_HEIGHT = 4.0f;
static struct { uint16_t outer, inner; unsigned char pointed; unsigned hits; } actor_places[ACTOR_PLACES];
static unsigned actor_place_count, actor_looks;
static float actor_first[3];

static int actor_near(const float *v, const float *target) {
    return fabsf(v[0] - target[0]) < ACTOR_REACH && fabsf(v[2] - target[2]) < ACTOR_REACH &&
           fabsf(v[1] - target[1]) < ACTOR_HEIGHT;
}

static void actor_note(unsigned outer, unsigned inner, int pointed) {
    for (unsigned i = 0; i < actor_place_count; ++i)
        if (actor_places[i].outer == outer && actor_places[i].inner == inner && actor_places[i].pointed == pointed) {
            ++actor_places[i].hits;
            return;
        }
    if (actor_looks || actor_place_count == ACTOR_PLACES) return;  /* only places seen on the first look */
    actor_places[actor_place_count].outer = (uint16_t)outer;
    actor_places[actor_place_count].inner = (uint16_t)inner;
    actor_places[actor_place_count].pointed = (unsigned char)pointed;
    actor_places[actor_place_count++].hits = 1;
}

/* One look at the actor; after ACTOR_LOOKS with the target moved, the address to watch (0: not yet). */
static uint64_t actor_find(uint64_t actor, const float *target) {
    static unsigned char bytes[ACTOR_BYTES], pointed[ACTOR_POINTED];
    if (!scan_read(actor, bytes, sizeof(bytes))) return 0;
    if (!actor_looks) memcpy(actor_first, target, sizeof(actor_first));
    for (unsigned a = 0; a + 12 <= ACTOR_BYTES; a += 4) {
        float v[3];
        memcpy(v, bytes + a, sizeof(v));
        if (actor_near(v, target)) actor_note(a, 0, 0);
        uint64_t pointer;
        if (a & 7 || (memcpy(&pointer, bytes + a, 8), pointer < 0x100000000ull || pointer & 0xf)) continue;
        if (!scan_read(pointer, pointed, sizeof(pointed))) continue;
        for (unsigned b = 0; b + 12 <= ACTOR_POINTED; b += 4) {
            memcpy(v, pointed + b, sizeof(v));
            if (actor_near(v, target)) actor_note(a, b, 1);
        }
    }
    ++actor_looks;
    const float moved[3] = {target[0] - actor_first[0], target[1] - actor_first[1], target[2] - actor_first[2]};
    if (actor_looks < ACTOR_LOOKS || sqrtf(moved[0] * moved[0] + moved[2] * moved[2]) < 3 * ACTOR_REACH) return 0;
    printf("Free camera: Kratos's actor %#llx, places following the target (%u looks):\n", (unsigned long long)actor,
           actor_looks);
    uint64_t chosen = 0;
    for (unsigned i = 0; i < actor_place_count; ++i) {
        if (actor_places[i].hits != actor_looks) continue;
        uint64_t at = actor + actor_places[i].outer;
        if (actor_places[i].pointed) {
            uint64_t pointer = 0;
            scan_read(at, &pointer, 8);
            at = pointer + actor_places[i].inner;
            printf("  +%#x -> +%#x\n", actor_places[i].outer, actor_places[i].inner);
        } else {
            printf("  +%#x\n", actor_places[i].outer);
        }
        if (!chosen && !(at & 7)) chosen = at;
    }
    if (!chosen) {  /* nothing kept up: start again */
        actor_place_count = actor_looks = 0;
        printf("  none; looking again\n");
    }
    fflush(stdout);
    return chosen;
}

static void camera_watch(uint64_t node) {
    static int checked, wanted, actor_mode;
    static unsigned actor_offset;
    if (!checked) {
        const char *watch = getenv("SPARTAN_FREE_CAMERA_WATCH");
        wanted = watch && *watch && strcmp(watch, "0");
        watch_player = wanted && !strcmp(watch, "player");
        actor_mode = wanted && !strncmp(watch, "actor", 5);
        if (actor_mode && watch[5] == ':') actor_offset = (unsigned)strtoul(watch + 6, NULL, 16) & ~7u;
        checked = 1;
    }
    if (!wanted || watch_node || !node || node & 7) return;
    if (actor_mode) {
        static unsigned frames;
        const SpartanActorSlot *slots = (const SpartanActorSlot *)spartanport_actor_slots_address();
        const uint64_t player = camera_player_global ? *camera_player_global : 0;
        if (++frames % ACTOR_FRAMES || !slots || !slots[0].actor || player < 0x10000 || player & 0xf) return;
        float target[3];
        memcpy(target, (const unsigned char *)(uintptr_t)player + SPARTAN_CAMERA_PLAYER_POSITION, sizeof(target));
        node = actor_offset ? slots[0].actor + actor_offset : actor_find(slots[0].actor, target);
        if (!node) return;
        watch_player = 1;  /* the same write watch, at the found place */
        watch_offsets = watch_actor_offsets;
    } else if (watch_player) {
        const uint64_t player = camera_player_global ? *camera_player_global : 0;
        if (player < 0x10000 || player & 0xf) return;
        node = player;
        watch_offsets = watch_player_offsets;
    }
    watch_node = node;
    AddVectoredExceptionHandler(1, watch_handler);
    HANDLE thread = CreateThread(NULL, 0, watch_arm, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
}

static void camera_watch_report(void) {
    if (!watch_node) return;
    printf("Free camera: %s %#llx accesses (instruction after; +offset; callers)\n",
           watch_player ? "player's object" : "camera node", (unsigned long long)watch_node);
    for (int i = 0; i < watch_count && i < WATCH_SITES; ++i) {
        printf("  %#llx +%#x hits %ld <-", (unsigned long long)watch_sites[i].rip, watch_offsets[watch_sites[i].slot],
               (long)watch_sites[i].hits);
        for (int f = 0; f < WATCH_FRAMES && watch_sites[i].frames[f]; ++f)
            printf(" %#llx", (unsigned long long)watch_sites[i].frames[f]);
        printf("\n");
    }
}

/* SPARTAN_FREE_CAMERA_SCAN=1 (reverse engineering): looks for the camera's target (Kratos) in the
 * objects the camera manager points at, two levels deep. Every SCAN_SECONDS a host thread reads
 * them (ReadProcessMemory: a stale pointer fails instead of faulting) and counts every place
 * (manager +a -> +b -> +c) holding three floats within SCAN_RADIUS of the point the game's camera
 * looks at; the places that keep matching while Kratos moves are listed. */
enum { SCAN_SECONDS = 4, SCAN_OBJECT = 0x600, SCAN_POINTERS = 0x200, SCAN_PATHS = 512 };
static const float SCAN_RADIUS = 8.0f;
static struct { uint16_t offsets[3]; unsigned char depth; uint32_t hits; float distance; } scan_paths[SCAN_PATHS];
static unsigned scan_count, scan_rounds;

static int scan_read(uint64_t address, void *out, size_t size) {
    SIZE_T done = 0;
    return address > 0x10000 && ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)address, out, size, &done) &&
           done == size;
}

static void scan_note(const uint16_t *offsets, unsigned depth, float distance) {
    for (unsigned i = 0; i < scan_count; ++i) {
        if (scan_paths[i].depth != depth || memcmp(scan_paths[i].offsets, offsets, depth * sizeof(*offsets))) continue;
        ++scan_paths[i].hits;
        scan_paths[i].distance = distance;
        return;
    }
    if (scan_count == SCAN_PATHS) return;
    memcpy(scan_paths[scan_count].offsets, offsets, depth * sizeof(*offsets));
    scan_paths[scan_count].depth = (unsigned char)depth;
    scan_paths[scan_count].hits = 1;
    scan_paths[scan_count].distance = distance;
    ++scan_count;
}

/* Float triples near the focus in one object; pointers go one level deeper while depth allows (all
 * of the manager's, the first SCAN_POINTERS bytes of the objects it points at). */
static void scan_object(uint64_t object, uint16_t *offsets, unsigned depth, const float *focus) {
    static unsigned char buffers[3][SCAN_OBJECT];
    unsigned char *bytes = buffers[depth - 1];
    if (!scan_read(object, bytes, SCAN_OBJECT)) return;
    for (unsigned at = 0; at + 12 <= SCAN_OBJECT; at += 4) {
        float v[3];
        memcpy(v, bytes + at, sizeof(v));
        const float dx = v[0] - focus[0], dy = v[1] - focus[1], dz = v[2] - focus[2];
        const float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d < SCAN_RADIUS) {
            offsets[depth - 1] = (uint16_t)at;
            scan_note(offsets, depth, d);
        }
    }
    if (depth == 3) return;
    unsigned char copy[SCAN_OBJECT];
    const unsigned span = depth == 1 ? SCAN_OBJECT : SCAN_POINTERS;
    memcpy(copy, bytes, span);
    for (unsigned at = 0; at < span; at += 8) {
        uint64_t pointer;
        memcpy(&pointer, copy + at, 8);
        if (pointer < 0x100000000ull || pointer > 0x7fffffffffffull || pointer & 7) continue;
        offsets[depth - 1] = (uint16_t)at;
        scan_object(pointer, offsets, depth + 1, focus);
    }
}

static volatile uint64_t scan_manager;
static float scan_focus[3];
static DWORD WINAPI scan_thread(void *unused) {
    (void)unused;
    for (;;) {
        Sleep(SCAN_SECONDS * 1000);
        const uint64_t manager = scan_manager;
        float focus[3];
        memcpy(focus, scan_focus, sizeof(focus));
        if (!manager) continue;
        uint16_t offsets[3] = {0};
        scan_object(manager, offsets, 1, focus);
        ++scan_rounds;
        printf("Free camera: target scan %u, focus %.2f %.2f %.2f, places matched (manager path: hits, last distance)\n",
               scan_rounds, focus[0], focus[1], focus[2]);
        unsigned listed = 0;
        for (uint32_t floor = scan_rounds; floor && listed < 40; --floor) {
            for (unsigned i = 0; i < scan_count && listed < 40; ++i) {
                if (scan_paths[i].hits != floor) continue;
                ++listed;
                printf("  +%#x", scan_paths[i].offsets[0]);
                for (unsigned d = 1; d < scan_paths[i].depth; ++d) printf(" -> +%#x", scan_paths[i].offsets[d]);
                printf(": %u, %.2f\n", (unsigned)scan_paths[i].hits, scan_paths[i].distance);
            }
        }
        fflush(stdout);
    }
    return 0;
}

/* The manager and the point its camera looks at, from the controller's stub. */
static void camera_scan(uint64_t manager, const float *focus) {
    static int checked, wanted;
    if (!checked) {
        const char *scan = getenv("SPARTAN_FREE_CAMERA_SCAN");
        wanted = scan && *scan && strcmp(scan, "0");
        checked = 1;
    }
    if (!wanted) return;
    memcpy(scan_focus, focus, sizeof(scan_focus));
    if (!scan_manager) {
        scan_manager = manager;
        HANDLE thread = CreateThread(NULL, 0, scan_thread, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
    }
    scan_manager = manager;
}

/* SPARTAN_FREE_CAMERA_FIND=1 (reverse engineering): looks for Kratos's position in the whole guest
 * memory. A first pass keeps every 16-byte aligned float triple in front of the camera (along its
 * axis FIND_NEAR..FIND_FAR, within FIND_WIDTH of it); later passes, every FIND_SECONDS, keep only
 * those still in front of it, and the ones that also moved are listed, each with the globals of the
 * image that point into the FIND_BACK bytes before it (a stable way back to the object). */
enum { FIND_SECONDS = 3, FIND_CANDIDATES = 1 << 20, FIND_LISTED = 24, FIND_BACK = 0x1000, FIND_CHUNK = 1 << 20 };
static const float FIND_NEAR = 1, FIND_FAR = 40, FIND_WIDTH = 3;
static struct { uint64_t address; float first[3]; } *find_candidates;
static unsigned find_count, find_round;
static float find_eye[3], find_forward[3];
static uint64_t find_image, find_image_size;
static unsigned char find_chunk[FIND_CHUNK];

void spartanport_camera_set_image(uintptr_t image, uint64_t size) { find_image = image; find_image_size = size; }

/* Distance along the camera's axis and away from it. */
static int find_in_front(const float *v, const float *eye, const float *forward, float *along, float *away) {
    const float r[3] = {v[0] - eye[0], v[1] - eye[1], v[2] - eye[2]};
    *along = r[0] * forward[0] + r[1] * forward[1] + r[2] * forward[2];
    if (!(*along >= FIND_NEAR && *along <= FIND_FAR)) return 0;
    const float p[3] = {r[0] - forward[0] * *along, r[1] - forward[1] * *along, r[2] - forward[2] * *along};
    *away = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    return *away < FIND_WIDTH;
}

/* The guest's CPU heap, the first direct memory mapping (the GPU's comes after it). Pages the GPU
 * tracks are write-protected, so any readable page counts. */
static const uint64_t FIND_HEAP = 0x1000000000ull, FIND_HEAP_END = 0x10b0000000ull;
static uint64_t find_bytes;
static void find_first_pass(const float *eye, const float *forward) {
    find_count = 0;
    find_bytes = 0;
    MEMORY_BASIC_INFORMATION region;
    for (uint64_t at = FIND_HEAP; at < FIND_HEAP_END && find_count < FIND_CANDIDATES;
         at = (uint64_t)(uintptr_t)region.BaseAddress + region.RegionSize) {
        if (!VirtualQuery((const void *)(uintptr_t)at, &region, sizeof(region))) break;
        const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                               PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (region.State != MEM_COMMIT || !(region.Protect & readable) || region.Protect & PAGE_GUARD) continue;
        const uint64_t start = (uint64_t)(uintptr_t)region.BaseAddress, end = start + region.RegionSize;
        for (uint64_t chunk = start; chunk < end && find_count < FIND_CANDIDATES; chunk += FIND_CHUNK) {
            const size_t size = end - chunk < FIND_CHUNK ? (size_t)(end - chunk) : FIND_CHUNK;
            if (!scan_read(chunk, find_chunk, size)) continue;
            find_bytes += size;
            for (size_t i = 0; i + 12 <= size && find_count < FIND_CANDIDATES; i += 16) {
                float v[3], along, away;
                memcpy(v, find_chunk + i, sizeof(v));
                if (!find_in_front(v, eye, forward, &along, &away)) continue;
                find_candidates[find_count].address = chunk + i;
                memcpy(find_candidates[find_count].first, v, sizeof(v));
                ++find_count;
            }
        }
    }
}

static void find_report(const float *eye, const float *forward) {
    unsigned listed = 0;
    for (unsigned i = 0; i < find_count && listed < FIND_LISTED; ++i) {
        float v[3], along, away;
        if (!scan_read(find_candidates[i].address, v, sizeof(v))) continue;
        const float dx = v[0] - find_candidates[i].first[0], dy = v[1] - find_candidates[i].first[1],
                    dz = v[2] - find_candidates[i].first[2];
        const float moved = sqrtf(dx * dx + dy * dy + dz * dz);
        if (moved < 2 || !find_in_front(v, eye, forward, &along, &away)) continue;
        ++listed;
        printf("  %#llx: %.2f %.2f %.2f (ahead %.2f, off axis %.2f, moved %.2f)", (unsigned long long)find_candidates[i].address,
               v[0], v[1], v[2], along, away, moved);
        /* Globals of the image pointing into the object before it. */
        unsigned globals = 0;
        for (uint64_t at = 0; at < find_image_size && globals < 3; at += FIND_CHUNK) {
            const size_t size = find_image_size - at < FIND_CHUNK ? (size_t)(find_image_size - at) : FIND_CHUNK;
            if (!scan_read(find_image + at, find_chunk, size)) continue;
            for (size_t j = 0; j + 8 <= size && globals < 3; j += 8) {
                uint64_t pointer;
                memcpy(&pointer, find_chunk + j, 8);
                if (pointer > find_candidates[i].address || find_candidates[i].address - pointer >= FIND_BACK) continue;
                printf(" [image %#llx -> +%#llx]", (unsigned long long)(at + j),
                       (unsigned long long)(find_candidates[i].address - pointer));
                ++globals;
            }
        }
        printf("\n");
    }
}

static DWORD WINAPI find_thread(void *unused) {
    (void)unused;
    find_candidates = malloc(sizeof(*find_candidates) * FIND_CANDIDATES);
    if (!find_candidates) return 0;
    for (;;) {
        Sleep(FIND_SECONDS * 1000);
        float eye[3], forward[3];
        memcpy(eye, find_eye, sizeof(eye));
        memcpy(forward, find_forward, sizeof(forward));
        /* A new scene (the camera jumped): what was in front of the old camera means nothing. */
        static float first_eye[3];
        const float jump[3] = {eye[0] - first_eye[0], eye[1] - first_eye[1], eye[2] - first_eye[2]};
        const int jumped = sqrtf(jump[0] * jump[0] + jump[1] * jump[1] + jump[2] * jump[2]) > 200;
        if (!find_count || (jumped && find_round)) {
            memcpy(first_eye, eye, sizeof(first_eye));
            find_first_pass(eye, forward);
            find_round = 1;
            printf("Free camera: find, first pass: %u places in front of the camera in %llu MB (eye %.1f %.1f %.1f)\n",
                   find_count, (unsigned long long)(find_bytes >> 20), eye[0], eye[1], eye[2]);
            fflush(stdout);
            continue;
        }
        unsigned kept = 0;
        for (unsigned i = 0; i < find_count; ++i) {
            float v[3], along, away;
            if (!scan_read(find_candidates[i].address, v, sizeof(v)) || !find_in_front(v, eye, forward, &along, &away))
                continue;
            find_candidates[kept++] = find_candidates[i];
        }
        find_count = kept;
        ++find_round;
        printf("Free camera: find, pass %u: %u places still in front of the camera (eye %.1f %.1f %.1f)\n", find_round,
               find_count, eye[0], eye[1], eye[2]);
        if (find_count <= 4096) find_report(eye, forward);
        fflush(stdout);
    }
    return 0;
}

/* The game's camera, from the controller's stub: its position and the way it looks. */
static void camera_find(const float *game) {
    static int checked, wanted, started;
    if (!checked) {
        const char *find = getenv("SPARTAN_FREE_CAMERA_FIND");
        wanted = find && *find && strcmp(find, "0");
        checked = 1;
    }
    if (!wanted) return;
    const float length = sqrtf(game[8] * game[8] + game[9] * game[9] + game[10] * game[10]);
    if (!(length > 0)) return;
    for (int i = 0; i < 3; ++i) {
        find_eye[i] = game[12 + i];
        find_forward[i] = -game[8 + i] / length;  /* the gameplay camera looks down its third axis */
    }
    if (!started) {
        started = 1;
        HANDLE thread = CreateThread(NULL, 0, find_thread, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
    }
}
#else
static void camera_watch(uint64_t node) { (void)node; }
static void camera_watch_report(void) {}
static void camera_scan(uint64_t manager, const float *focus) { (void)manager; (void)focus; }
static void camera_find(const float *game) { (void)game; }
void spartanport_camera_set_image(uintptr_t image, uint64_t size) { (void)image; (void)size; }
#endif

/* The gameplay camera's node and matrices. clean: the game's own matrix (what the controller last
 * wrote, or what the node held when the port first saw it); written: what the port left in the
 * node (clean, turned). A node still holding `written` was not moved by the game since. */
static uint64_t camera_node;
static float camera_sign = -1;
static float camera_clean[16], camera_written[16];
static int camera_has_written;

static int camera_node_free(const unsigned char *node) {
    int16_t parent;
    memcpy(&parent, node + SPARTAN_CAMERA_NODE_PARENT, sizeof(parent));
    return parent == -1;  /* no parent: the local matrix is the world one */
}

/* The clean matrix turned by the state into `world` and into the node, marked changed (its cached
 * view recomputed) when that differs from what it holds. */
/* Walls: the level's raycast (src/camera_hook.h) from Kratos's chest (CAMERA_RAY_RISE above the
 * pivot, his feet) to the orbited camera; a hit brings the camera in to CAMERA_RAY_MARGIN short of
 * it on that line. The game's own raycasts share the filter and hit globals, so they are kept as
 * they were around the port's, which runs only where the camera controller runs (node_written,
 * inside the game's update) and not from the render view's update. The other frames reuse its
 * answer. Coming in is at once, going
 * back out eases over CAMERA_RAY_EASE of the remaining way per cast, without popping. */
typedef float camera_v4 __attribute__((vector_size(16)));
typedef ABI int (*camera_ray_fn)(camera_v4 start, camera_v4 end);
static camera_ray_fn camera_ray;
static unsigned char *camera_ray_filter, *camera_ray_hit;
static const float CAMERA_RAY_RISE = 1.5f, CAMERA_RAY_MARGIN = 0.4f, CAMERA_RAY_NEAREST = 1.0f, CAMERA_RAY_EASE = 0.15f;
static float camera_pull = 1;  /* the share of the way from the chest to the camera it may go */
static unsigned camera_ray_logged;

void spartanport_camera_set_ray(uintptr_t function, uintptr_t filter, uintptr_t hit) {
    camera_ray = (camera_ray_fn)function;
    camera_ray_filter = (unsigned char *)filter;
    camera_ray_hit = (unsigned char *)hit;
}

/* The share of from → to that is clear: 1, or where the first wall or floor is. */
static float camera_cast(const float *from, const float *to) {
    unsigned char filter[SPARTAN_CAMERA_RAY_FILTER_SIZE], hit[SPARTAN_CAMERA_RAY_RESULT_SIZE], ours[SPARTAN_CAMERA_RAY_FILTER_SIZE];
    memcpy(filter, camera_ray_filter, sizeof(filter));
    memcpy(hit, camera_ray_hit, sizeof(hit));
    memset(ours, 0, sizeof(ours));
    memcpy(ours, &camera_ray_kinds, 4);
    memcpy(ours + 4, &camera_ray_excluded, 4);
    memcpy(ours + 8, &SPARTAN_CAMERA_RAY_CLOSEST, 4);
    memcpy(camera_ray_filter, ours, sizeof(ours));
    const camera_v4 start = {from[0], from[1], from[2], 1}, end = {to[0], to[1], to[2], 1};
    const int touched = camera_ray(start, end);
    float point[3], distance;
    memcpy(point, camera_ray_hit, sizeof(point));
    memcpy(&distance, camera_ray_hit + 0x20, sizeof(distance));
    memcpy(camera_ray_filter, filter, sizeof(filter));
    memcpy(camera_ray_hit, hit, sizeof(hit));
    if (!touched) return 1;
    float share = spartanport_camera_hit_fraction(from, to, point, 0.5f);
    if (share < 0) {  /* not a point on the way: the distance, as a share or in units */
        const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
        const float length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        share = distance >= 0 && distance <= 1 ? distance : distance > 0 && distance < length ? distance / length : 1;
    }
    if (camera_log && camera_ray_logged < 24) {
        ++camera_ray_logged;
        printf("Free camera: ray %.1f %.1f %.1f -> %.1f %.1f %.1f hit %.1f %.1f %.1f distance %.2f share %.2f\n", from[0],
               from[1], from[2], to[0], to[1], to[2], point[0], point[1], point[2], distance, share);
    }
    return share;
}

/* The orbited camera brought in on the line from Kratos's chest when a wall stands between them;
 * cast: ask the level now (the controller's thread), else keep the last answer. */
static void camera_keep_clear(float *world, const float *kratos, int cast) {
    float chest[3];
    for (int i = 0; i < 3; ++i) chest[i] = kratos[i] + camera_up[i] * CAMERA_RAY_RISE;
    float *eye = world + 12;
    const float d[3] = {eye[0] - chest[0], eye[1] - chest[1], eye[2] - chest[2]};
    const float length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(length > CAMERA_RAY_NEAREST)) return;
    if (cast && camera_ray) {
        const float clear = camera_cast(chest, eye);
        float wanted = clear >= 1 ? 1 : (clear * length - CAMERA_RAY_MARGIN) / length;
        if (wanted < CAMERA_RAY_NEAREST / length) wanted = CAMERA_RAY_NEAREST / length;
        camera_pull = wanted < camera_pull ? wanted : camera_pull + (wanted - camera_pull) * CAMERA_RAY_EASE;
    }
    if (camera_pull >= 1) return;
    for (int i = 0; i < 3; ++i) eye[i] = chest[i] + d[i] * camera_pull;
}

/* Up against a wall the line from his chest is short and the camera would sit on his back: then
 * it rises over him instead (the pitch that raises it, CAMERA_LIFT_STEP at a time, within the
 * pitch limit) until CAMERA_LIFT_ROOM of the way is clear, and looks down at him. The rise eases
 * there and back by CAMERA_LIFT_EASE of the way per cast; the other frames keep it. */
static const float CAMERA_LIFT_ROOM = 4.0f, CAMERA_LIFT_STEP = 0.17453292f, CAMERA_LIFT_EASE = 0.25f;
enum { CAMERA_LIFT_STEPS = 6 };
static float camera_lift, camera_lift_wanted;  /* radians, upward */

/* How much the pitch must rise for the way from the chest to be clear enough. */
static float camera_find_lift(const float *clean, const float *kratos, const SpartanCameraState *state, float rising,
                              float limit) {
    float chest[3];
    for (int i = 0; i < 3; ++i) chest[i] = kratos[i] + camera_up[i] * CAMERA_RAY_RISE;
    for (int step = 0; step <= CAMERA_LIFT_STEPS; ++step) {
        SpartanCameraState probe = *state;
        probe.pitch += rising * step * CAMERA_LIFT_STEP;
        if (fabsf(probe.pitch) > limit) return fabsf(limit - fabsf(state->pitch));
        float world[16];
        memcpy(world, clean, sizeof(world));
        spartanport_camera_orbit_about(world, kratos, &probe, camera_up);
        const float d[3] = {world[12] - chest[0], world[13] - chest[1], world[14] - chest[2]};
        const float length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const float room = length * camera_cast(chest, world + 12);
        if (room >= CAMERA_LIFT_ROOM || room >= length - CAMERA_RAY_MARGIN) return step * CAMERA_LIFT_STEP;
    }
    return CAMERA_LIFT_STEPS * CAMERA_LIFT_STEP;
}

/* The state's pitch raised by the lift (found when cast). */
static void camera_rise(const float *clean, const float *kratos, SpartanCameraState *state, int cast) {
    const float limit = camera_limits[1] * 0.017453292f;
    /* Which way of the pitch raises the camera here. */
    const float rising = spartanport_camera_orbit_height(clean, kratos, state, state->pitch + 0.01f, camera_up) >=
                                 spartanport_camera_orbit_height(clean, kratos, state, state->pitch, camera_up)
                             ? 1.0f : -1.0f;
    if (cast && camera_ray) camera_lift_wanted = camera_find_lift(clean, kratos, state, rising, limit);
    camera_lift += (camera_lift_wanted - camera_lift) * CAMERA_LIFT_EASE;
    if (camera_lift < 0.001f) camera_lift = 0;
    float pitch = state->pitch + rising * camera_lift;
    state->pitch = pitch > limit ? limit : pitch < -limit ? -limit : pitch;
}

/* Kratos's body, from the game's global for him; without that one, the mover src/player_hook.h saw. */
void spartanport_camera_set_kratos(uintptr_t global) { shoulder_kratos_global = (const uint64_t *)global; }
static uint64_t shoulder_body(void) {
    const uint64_t kratos = shoulder_kratos_global ? *shoulder_kratos_global : 0;
    if (kratos >= 0x10000 && !(kratos & 7)) return *(const uint64_t *)(uintptr_t)(kratos + SPARTAN_CAMERA_KRATOS_BODY);
    return __atomic_load_n(&runtime_player_object, __ATOMIC_RELAXED);
}
static int camera_body_position(float *position) {
    const uint64_t body = shoulder_kratos_global ? shoulder_body() : 0;
    if (body < 0x10000 || body & 0xf) return 0;
    memcpy(position, (const unsigned char *)(uintptr_t)body + SPARTAN_CAMERA_ACTOR_MATRIX + 12 * sizeof(float), 3 * sizeof(float));
    return 1;
}
/* Where the shoulder camera follows him: his body, not the game's aim, which leaves him in a fight. */
static int shoulder_kratos(const float *eye, float *position) {
    if (!camera_body_position(position)) return camera_player(eye, position);
    float distance = 0;
    for (int i = 0; i < 3; ++i) {
        position[i] += camera_up[i] * SPARTAN_CAMERA_KRATOS_AIM;
        distance += (position[i] - eye[i]) * (position[i] - eye[i]);
    }
    return distance > 0.25f && distance < CAMERA_PLAYER_REACH * CAMERA_PLAYER_REACH;  /* also false for NaN */
}

/* The way Kratos faces, from his own object (src/player_hook.h; its matrix at +0x70, looking down its
 * third axis) when that is the one the camera follows; else 0 and the heading is left alone. */
static int shoulder_facing(const float *kratos, float *heading) {
    const uint64_t actor = shoulder_body();
    if (actor < 0x10000 || actor & 0xf) return 0;
    float matrix[16];
    memcpy(matrix, (const unsigned char *)(uintptr_t)actor + SPARTAN_CAMERA_ACTOR_MATRIX, sizeof(matrix));
    const float d[3] = {matrix[12] - kratos[0], matrix[13] - kratos[1], matrix[14] - kratos[2]};
    if (!(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 9)) return 0;
    *heading = atan2f(-matrix[8], -matrix[10]);
    return 1;
}

/* Over the shoulder, with the walls: one cast from over his head to the side, one from there back,
 * so with his back to a wall the camera ends beside his head, not inside him. */
static const float SHOULDER_HOLD = 0.4f, SHOULDER_IN = 0.05f, SHOULDER_OUT = 0.35f;
static float shoulder_ease(float clear, float length, float now, float seconds, float *hold) {
    const float room = clear >= 1 ? length : clear * length - CAMERA_RAY_MARGIN;
    const float wanted = room > 0 ? room / length : 0;
    /* In fast, but not in one frame, which jolts; out only after the way stayed clear a while: a wall's
     * edge would pump the camera. */
    if (wanted <= now) { *hold = SHOULDER_HOLD; return wanted + (now - wanted) * expf(-seconds / SHOULDER_IN); }
    if ((*hold -= seconds) > 0) return now;
    return now + (wanted - now) * (1 - expf(-seconds / SHOULDER_OUT));
}
/* Seconds since the last frame. The camera itself is held to his body with no lag: any lag shows as him
 * shaking in the picture when he runs, as his steps are uneven, and barely calms the scenery. */
static float shoulder_seconds, shoulder_side_hold, shoulder_back_hold;
static void shoulder_clock(void) {
    static struct timespec last;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    shoulder_seconds = (float)(now.tv_sec - last.tv_sec) + (float)(now.tv_nsec - last.tv_nsec) * 1e-9f;
    if (!(shoulder_seconds < 0.1f)) shoulder_seconds = 0.1f;
    last = now;
}
static float shoulder_smooth(void) { return shoulder_share * shoulder_share * (3 - 2 * shoulder_share); }
/* The lens. The game narrows or widens its own to suit where its camera stands (a fight seen from afar):
 * right behind Kratos that would fill the picture with his back. The shoulder's framing brings its own,
 * SHOULDER_LENS, and gives the game's back with the picture. The player's field of view setting still counts. */
static const float SHOULDER_LENS = 1.0f;  /* radians, as the game's: 0.9 in most places */
static void shoulder_zoom(unsigned char *node) {
    float *lens;
    memcpy(&lens, node + SPARTAN_CAMERA_NODE_LENS, sizeof(lens));
    if ((uintptr_t)lens < 0x10000 || (uintptr_t)lens & 3) return;
    static const unsigned char *known;
    if (node != known || *lens != shoulder_lens_written) shoulder_lens = *lens;  /* the game's */
    known = node;
    const float share = spartanport_camera_live() ? shoulder_smooth() : 0;
    shoulder_lens_written = share > 0 && shoulder_lens > 0.05f && shoulder_lens < 3
                                ? shoulder_lens + (SHOULDER_LENS - shoulder_lens) * share : shoulder_lens;
    if (*lens != shoulder_lens_written) *lens = shoulder_lens_written;
}
static const uint64_t *target_table;
void spartanport_camera_set_targets(uintptr_t global) { target_table = (const uint64_t *)global; }
static SpartanTarget target_now;
static float target_room;  /* how much farther back the camera stands for a large creature */
static const float TARGET_REACH = 30, TARGET_KEEP = 45, TARGET_SIDEWAYS = 1.2f;
static float target_angle(float angle) { return atan2f(sinf(angle), cosf(angle)); }
static void target_way(const float *from, const float *to, float *heading, float *elevation) {
    const float d[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
    *heading = atan2f(d[0], d[2]);
    *elevation = atan2f(d[1], sqrtf(d[0] * d[0] + d[2] * d[2]));
}
/* The best creature to lock on: side 0, the nearest to where the camera looks; else the next one to
 * that side of the target held. Also tells the size of the largest one near him. */
static int target_find(uint64_t table, const float *kratos, int side, uint32_t not_this, SpartanTarget *best, float *largest) {
    float least = 1e9f;
    int found = 0;
    *largest = 0;
    for (unsigned place = 0; place < SPARTAN_TARGET_PLACES; ++place) {
        SpartanTarget one;
        if (!spartanport_target_read(table, place, kratos, TARGET_KEEP, &one)) continue;
        const float d[3] = {one.aim[0] - kratos[0], one.aim[1] - kratos[1], one.aim[2] - kratos[2]};
        const float away = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) - one.size;
        if (away < 12 && one.size > *largest) *largest = one.size;
        if (!best || one.number == not_this || !(away < TARGET_REACH)) continue;
        float heading, elevation;
        target_way(kratos, one.aim, &heading, &elevation);
        const float turn = target_angle(heading - shoulder_heading);
        if (side ? turn * (float)side <= 0.02f || fabsf(turn) > 2.6f : fabsf(turn) > TARGET_SIDEWAYS && away > 6) continue;
        const float cost = fabsf(turn) + (side ? 0.01f : 0.04f) * away;
        /* What a wall hides is no target; the largest stand behind bits of the level all the time. */
        if (cost >= least || (camera_ray && one.size < 1.5f && camera_cast(kratos, one.aim) < 0.9f)) continue;
        least = cost;
        *best = one;
        found = 1;
    }
    return found;
}
static void target_let_go(const char *why) {
    if (target_held && camera_log) { printf("Target lock: off (%s)\n", why); fflush(stdout); }
    target_held = target_asked = target_side = 0;
    target_push = 0;
}
/* Once a frame while the shoulder camera has the picture. */
static void target_step(const float *kratos) {
    const uint64_t table = target_table && *target_table >= 0x10000 && !(*target_table & 7) ? *target_table : 0;
    static float since, largest;
    since += shoulder_seconds;
    if (!table || !spartanportgpu_target_lock()) { target_let_go("not available"); largest = 0; }
    else {
        int look = 0;
        uint32_t not_this = 0;
        if (target_asked && target_held) target_let_go("the player");
        else if (target_asked) look = 1;
        target_asked = 0;
        if (target_held) {
            const uint32_t number = target_now.number;
            if (!spartanport_target_read(table, number >> 23, kratos, TARGET_KEEP + target_now.size, &target_now) || target_now.number != number) {
                target_held = 0;  /* dead or gone: the next one */
                not_this = number;
                look = 1;
            } else if (target_side) {
                SpartanTarget next;
                if (target_find(table, kratos, target_side, number, &next, &largest)) {
                    target_now = next;
                    if (camera_log) { printf("Target lock: creature %#x to the %s\n", next.number, target_side > 0 ? "left" : "right"); fflush(stdout); }
                }
            }
        }
        target_side = 0;
        if (look || since > 0.25f) {
            since = 0;
            if (target_find(table, kratos, 0, not_this, look ? &target_now : NULL, &largest)) {
                target_held = 1;
                target_push = 0;
                if (camera_log) {
                    printf("Target lock: creature %#x, size %.2f, aim %.1f %.1f %.1f, Kratos %.1f %.1f %.1f\n", target_now.number,
                           target_now.size, target_now.aim[0], target_now.aim[1], target_now.aim[2], kratos[0], kratos[1], kratos[2]);
                    fflush(stdout);
                }
            } else if (look) target_let_go("none near");
        }
    }
    const float size = target_held && target_now.size > largest ? target_now.size : largest;
    target_room += (spartanport_target_room(size) - target_room) * (1 - expf(-shoulder_seconds / 0.6f));
    if (!target_held) return;
    /* From beside his head, where the camera's line starts, so the target ends in the middle. */
    float from[3], heading, elevation;
    const float side = shoulder_place.side * shoulder_side_clear;
    from[0] = kratos[0] - cosf(shoulder_heading) * side;
    from[1] = kratos[1] + shoulder_place.height;
    from[2] = kratos[2] + sinf(shoulder_heading) * side;
    target_way(from, target_now.aim, &heading, &elevation);
    const float flat = hypotf(target_now.aim[0] - from[0], target_now.aim[2] - from[2]);
    const float ease = 1 - expf(-shoulder_seconds / 0.12f);
    if (flat > 0.8f) shoulder_heading = target_angle(shoulder_heading + target_angle(heading - shoulder_heading) * ease);
    if (target_now.size > SPARTAN_TARGET_COLOSSUS)
        elevation = spartanport_target_pitch(elevation, hypotf(flat, target_now.aim[1] - from[1]),
                                             (shoulder_place.distance + target_room) * shoulder_back_clear,
                                             atanf(tanf(SHOULDER_LENS / 2) * 9 / 16));
    elevation = elevation > SHOULDER_UP ? SHOULDER_UP : elevation < -0.6f ? -0.6f : elevation;
    shoulder_elevation += (elevation - shoulder_elevation) * ease;
}
/* Magic fills the picture with its light and its blows: the camera stands back while it lasts, told by
 * the magic he has (+0x1d0 of him) going down.
 * shortcut: with the infinite magic cheat it never goes down, so the camera stays; read the spell itself if asked. */
static const float SPELL_ROOM = 7, SPELL_SECONDS = 3.5f;
static float spell_room;
static void spell_step(void) {
    static float before, left;
    static uint64_t whose;
    const uint64_t kratos = shoulder_kratos_global ? *shoulder_kratos_global : 0;
    float magic = 0;
    if (kratos >= 0x10000 && !(kratos & 7)) memcpy(&magic, (const unsigned char *)(uintptr_t)kratos + SPARTAN_CAMERA_KRATOS_MAGIC, sizeof(magic));
    if (kratos == whose && magic < before - 0.01f) {  /* not another Kratos: a level loaded */
        if (left <= 0 && camera_log) { printf("Shoulder camera: magic %.1f to %.1f, farther back\n", before, magic); fflush(stdout); }
        left = SPELL_SECONDS;
    } else left -= shoulder_seconds;
    before = magic;
    whose = kratos;
    spell_room += ((left > 0 ? SPELL_ROOM : 0) - spell_room) * (1 - expf(-shoulder_seconds / (left > 0 ? 0.2f : 0.5f)));
}

/* The mark on the target: where it is in the picture, as shares of the lens' tangent. */
static void target_mark(const float *world) {
    const float d[3] = {target_now.aim[0] - world[12], target_now.aim[1] - world[13], target_now.aim[2] - world[14]};
    const float ahead = (d[0] * world[8] + d[1] * world[9] + d[2] * world[10]) * camera_sign, lens = tanf(shoulder_lens_written / 2);
    const int seen = target_held && shoulder_share > 0.9f && ahead > 0.1f && lens > 0.01f;
    spartanportgpu_target_mark(seen, seen ? (d[0] * world[0] + d[1] * world[1] + d[2] * world[2]) / ahead / lens : 0,
                               seen ? (d[0] * world[4] + d[1] * world[5] + d[2] * world[6]) / ahead / lens : 0);
}

static void shoulder_turn(float *world, int cast) {
    float heading, elevation, kratos[3];
    spartanport_camera_look_angles(world, camera_sign, &heading, &elevation);
    const int player = shoulder_kratos(world + 12, kratos);
    shoulder_staged = shoulder_stage();
    if (shoulder_share <= 0) {  /* the next time it starts behind him */
        if (!player || !shoulder_facing(kratos, &shoulder_heading)) shoulder_heading = heading;
        shoulder_elevation = SHOULDER_START;
        shoulder_side_clear = shoulder_back_clear = 1;
    }
    const float share = player ? shoulder_smooth() : 0;
    camera_state.yaw = clamp_angle(shoulder_heading - heading, 180) * share;
    camera_state.pitch = (shoulder_elevation - elevation) * share;
    if (!player) { shoulder_far = 1; return; }  /* the game's camera left him: its picture, and its lens */
    const float away[3] = {world[12] - kratos[0], world[13] - kratos[1], world[14] - kratos[2]};
    const float distance = sqrtf(away[0] * away[0] + away[1] * away[1] + away[2] * away[2]);
    shoulder_far = distance > (shoulder_far ? CAMERA_SHOULDER_NEAR : CAMERA_SHOULDER_FAR);
    if (cast) shoulder_clock();
    if (share <= 0) return;
    if (cast) { spell_step(); target_step(kratos); }
    const SpartanCameraShoulder place = {shoulder_place.height + target_room * 0.1f + spell_room * 0.2f, shoulder_place.side + target_room * 0.1f,
                                         shoulder_place.distance + target_room + spell_room};
    spartanport_camera_level(world, camera_up, share);  /* the game leans its camera; the player's stands level */
    const SpartanCameraState state = camera_state;
    spartanport_camera_orbit_about(world, kratos, &state, camera_up);
    float head[3], beside[3], eye[3];
    spartanport_camera_shoulder_places(world, camera_sign, kratos, camera_up, &place, head, beside, eye);
    if (cast && camera_ray)
        shoulder_side_clear = shoulder_ease(camera_cast(head, beside), fabsf(place.side), shoulder_side_clear,
                                            shoulder_seconds, &shoulder_side_hold);
    const float kept = place.side * (1 - shoulder_side_clear);
    for (int i = 0; i < 3; ++i) { beside[i] -= world[i] * kept; eye[i] -= world[i] * kept; }
    if (cast && camera_ray)
        shoulder_back_clear = shoulder_ease(camera_cast(beside, eye), place.distance, shoulder_back_clear,
                                            shoulder_seconds, &shoulder_back_hold);
    /* Closer to him, less to the side, or he would leave the picture; never inside him. */
    const float inward = place.side * shoulder_side_clear * (1 - fmaxf(shoulder_back_clear, SHOULDER_SIDE_LEAST));
    for (int i = 0; i < 3; ++i) {
        const float at = beside[i] + (eye[i] - beside[i]) * shoulder_back_clear - world[i] * inward;
        world[12 + i] += (at - world[12 + i]) * share;
    }
    if (cast) target_mark(world);
}

static void camera_turn_node(unsigned char *node, float *world, int cast) {
    memcpy(world, camera_clean, sizeof(camera_clean));
    if (shoulder_active() && spartanport_camera_live()) shoulder_turn(world, cast);
    else if ((camera_state.yaw != 0 || camera_state.pitch != 0) && spartanport_camera_live()) {
        SpartanCameraState state = camera_orbit_state();
        float kratos[3];
        if (camera_player(world + 12, kratos)) {
            /* Not below the floor: the stick's pitch stops there too, so turning back answers at once. */
            if (camera_floor >= 0) {
                const float floor = kratos[0] * camera_up[0] + kratos[1] * camera_up[1] + kratos[2] * camera_up[2] +
                                    camera_floor;
                state.pitch = camera_state.pitch = spartanport_camera_floor_pitch(world, kratos, &state, camera_up, floor);
            }
            camera_rise(world, kratos, &state, cast);
            spartanport_camera_orbit_about(world, kratos, &state, camera_up);
            camera_keep_clear(world, kratos, cast);
        } else {
            spartanport_camera_orbit_world(world, camera_sign, &state, camera_up);
        }
    } else {
        camera_pull = 1;  /* the game's own camera: nothing to keep clear */
        camera_lift = camera_lift_wanted = 0;
    }
    unsigned char *matrix = node + SPARTAN_CAMERA_NODE_MATRIX;
    if (memcmp(matrix, world, sizeof(camera_clean))) {
        memcpy(matrix, world, sizeof(camera_clean));
        memset(node + SPARTAN_CAMERA_NODE_STALE, 0, 8);
        node[SPARTAN_CAMERA_NODE_FLAGS] |= 1;
    }
    memcpy(camera_written, world, sizeof(camera_written));
    camera_has_written = 1;
    if (shoulder_active() || shoulder_lens_written != shoulder_lens) shoulder_zoom(node);
    if (!spartanport_camera_live()) target_let_go("not in play");
    spartanportgpu_shoulder_picture(shoulder_share > 0 && spartanport_camera_live());
}

/* The game's camera has a new matrix. A cut (it jumped CAMERA_CUT_DISTANCE or turned more than
 * CAMERA_CUT_DEGREES at once: a new scene, a scripted camera) starts again from the game's framing. */
enum { CAMERA_CUT_DISTANCE = 4, CAMERA_CUT_DEGREES = 30 };
static int camera_has_clean;
static void camera_take_clean(const unsigned char *matrix) {
    float next[16];
    memcpy(next, matrix, sizeof(next));
    if (camera_has_clean) {
        const float d[3] = {next[12] - camera_clean[12], next[13] - camera_clean[13], next[14] - camera_clean[14]};
        const float a = sqrtf(next[8] * next[8] + next[9] * next[9] + next[10] * next[10]);
        const float b = sqrtf(camera_clean[8] * camera_clean[8] + camera_clean[9] * camera_clean[9] +
                              camera_clean[10] * camera_clean[10]);
        const float turn = (next[8] * camera_clean[8] + next[9] * camera_clean[9] + next[10] * camera_clean[10]) / (a * b);
        if (sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) > CAMERA_CUT_DISTANCE ||
            !(turn > cosf(CAMERA_CUT_DEGREES * 0.017453292f))) {
            camera_recenter();
            shoulder_cut_seen = 1;
            if (shoulder_away()) shoulder_share = 0;  /* a scene's cut: its framing at once, not a flight to it */
        }
    }
    memcpy(camera_clean, next, sizeof(camera_clean));
    camera_has_clean = 1;
}

/* Who moved the gameplay camera: the game's controller (0) or a scripted scene (1), which gets its
 * own framing back at once: it starts with a cut. */
static void shoulder_note(int scripted) {
    if (scripted == shoulder_scripted) return;
    shoulder_scripted = scripted;
    if (scripted) shoulder_share = 0;
    if (camera_log) { printf("Shoulder camera: %s\n", scripted ? "scripted camera, the game's framing" : "in play"); fflush(stdout); }
}

/* Walls between the camera and the creatures with bars (src/runtime_health.c): a few rays per write. */
int spartanport_health_ray(float *to, uint32_t *number);
void spartanport_health_ray_result(uint32_t number, float share, float length, double took);
int spartanport_health_logging(void);
int spartanport_health_enter(void);
void spartanport_health_leave(void);
static void health_cast(const float *eye) {
    enum { RAYS = 2 };
    if (!camera_ray || !spartanportgpu_health_wanted()) return;
    for (int i = 0; i < RAYS; ++i) {
        float to[3];
        uint32_t number;
        const int whom = spartanport_health_ray(to, &number);
        if (!whom || (whom == 2 && !camera_body_position(to))) return;
        if (whom == 2) for (int axis = 0; axis < 3; ++axis) to[axis] += camera_up[axis] * CAMERA_RAY_RISE;
        const float d[3] = {to[0] - eye[0], to[1] - eye[1], to[2] - eye[2]};
        const float length = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!(length > 0.1f && length < 1000)) continue;
        struct timespec from = {0}, now = {0};
        const int log = spartanport_health_logging();
        if (log) clock_gettime(CLOCK_MONOTONIC, &from);
        const float share = camera_cast(eye, to);
        if (log) clock_gettime(CLOCK_MONOTONIC, &now);
        spartanport_health_ray_result(number, share, length,
                                      (double)(now.tv_sec - from.tv_sec) * 1e6 + (double)(now.tv_nsec - from.tv_nsec) * 1e-3);
    }
}

/* Called by the controller's stub after it wrote a camera node: the gameplay camera's new matrix
 * is the clean one, and the node is turned at once, before anything reads it. */
static volatile unsigned camera_writes;
/* How many times the game's controller wrote the gameplay camera: it stops while the game is paused. */
unsigned spartanport_camera_writes(void) { return camera_writes; }

ABI void spartanport_camera_node_written(unsigned char *node, const unsigned char *manager) {
    if ((uint64_t)(uintptr_t)node == camera_node) ++camera_writes;
    float distance;
    memcpy(&distance, manager + SPARTAN_CAMERA_MANAGER_DISTANCE, sizeof(distance));
    if ((uint64_t)(uintptr_t)node == camera_node) {
        float game[16], focus[3];  /* the point the game's camera looks at, as 0x3f214 puts its target */
        memcpy(game, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(game));
        for (int i = 0; i < 3; ++i) focus[i] = game[12 + i] - game[8 + i] * distance;
        camera_scan((uint64_t)(uintptr_t)manager, focus);
        camera_find(game);
    }
    if (!camera_state.enabled || (uint64_t)(uintptr_t)node != camera_node || !camera_node_free(node)) return;
    if (distance > 0 && distance < 100000) camera_target_distance = distance;  /* also false for NaN */
    camera_take_clean(node + SPARTAN_CAMERA_NODE_MATRIX);
    shoulder_note(0);
    float world[16];
    camera_turn_node(node, world, 1);
    health_cast(world + 12);
}

/* The game's step that switches the scenery parts (src/scenery_hook.h): with the camera turned by the
 * player the scenery of every loaded file is on; with the game's own framing nothing changes. */
static void (__attribute__((sysv_abi)) *scenery_step)(void);
static SpartanSceneryFile *scenery_files;
static SpartanSceneryFind scenery_find;
void spartanport_camera_set_scenery(uintptr_t step, uintptr_t files, uintptr_t find) {
    scenery_step = (void (__attribute__((sysv_abi)) *)(void))step;
    scenery_files = (SpartanSceneryFile *)files;
    scenery_find = (SpartanSceneryFind)find;
}
static void scenery_open(void) {
    /* The names are searched once per loaded file: a file of the list is told by its place and names. */
    static struct { const SpartanSceneryFile *file; const void *level, *names; uint64_t special[2]; } known[32];
    static unsigned next;
    for (SpartanSceneryFile *file = scenery_files->next; file && file != scenery_files; file = file->next) {
        unsigned i = 0;
        if (!file->names || !file->level) continue;
        while (i < 32 && (known[i].file != file || known[i].level != file->level || known[i].names != file->names)) ++i;
        if (i == 32) {
            uint32_t parts = 0;
            for (uint32_t n = 0; n < SPARTAN_SCENERY_PARTS; ++n) parts += file->part[n] != NULL;
            if (!parts) continue;
            i = next;
            known[i].file = NULL;
            if (!spartanport_scenery_find_special(file, scenery_find, known[i].special)) continue;
            known[i].file = file;
            known[i].level = file->level;
            known[i].names = file->names;
            next = (next + 1) % 32;
            if (camera_log) {
                printf("Free camera: %u scenery parts, left to the game %#llx %#llx\n", parts,
                       (unsigned long long)known[i].special[0], (unsigned long long)known[i].special[1]);
                fflush(stdout);
            }
        }
        spartanport_scenery_mark(file, known[i].special);
    }
}
void spartanport_new_game_tick(int live);  /* src/runtime_new_game.c: the same frame step serves it */
ABI void spartanport_camera_scenery(void) {
    if (camera_state.enabled && spartanport_camera_live() &&
        (shoulder_share > 0 || camera_state.yaw != 0 || camera_state.pitch != 0))
        scenery_open();
    scenery_step();
    spartanport_new_game_tick(!camera_title);
}

/* While the player turns the camera (its angles changed since the view's last update) the game's
 * camera motion blur is held: the view moves by the port's orbit, not by the game's camera. */
static float camera_blur_yaw, camera_blur_pitch;
static void camera_hold_blur(unsigned char *render_view) {
    /* Over the shoulder he fills the picture and moves with the camera: always held there. */
    if (shoulder_share <= 0 && camera_state.yaw == camera_blur_yaw && camera_state.pitch == camera_blur_pitch) return;
    camera_blur_yaw = camera_state.yaw;
    camera_blur_pitch = camera_state.pitch;
    spartanport_camera_hold_blur(render_view);
}

/* What the overlay needs of this frame (src/runtime_health.c). In play: the player has the controls, no scene's
 * move plays on Kratos, and something moves: with the game paused its camera and Kratos both stand still. */
void spartanport_health_view(const unsigned char *render_view, uint64_t kratos, const float *at, uint64_t table,
                             uint32_t locked, float seconds, int play);
static void health_tell(const unsigned char *render_view) {
    if (!spartanportgpu_health_wanted() || !spartanport_health_enter()) return;
    static const float STILL = 0.5f;
    static float last[19], still;
    static struct timespec before;
    static unsigned writes;
    float now[19] = {0};
    struct timespec clock;
    memcpy(now, render_view + SPARTAN_CAMERA_WORLD, 16 * sizeof(float));
    camera_body_position(now + 16);
    clock_gettime(CLOCK_MONOTONIC, &clock);
    const float seconds = (float)(clock.tv_sec - before.tv_sec) + (float)(clock.tv_nsec - before.tv_nsec) * 1e-9f;
    before = clock;
    still = writes == camera_writes && !memcmp(last, now, sizeof(now)) ? still + (seconds < 0.1f ? seconds : 0.1f) : 0;
    memcpy(last, now, sizeof(last));
    writes = camera_writes;
    const int menu = camera_menu();
    if (spartanport_health_logging()) {
        static int told = -1;
        const int why = (!spartanport_camera_live()) | (!camera_controlled()) << 1 | shoulder_stage() << 2 | (still >= STILL) << 3 | shoulder_scripted << 4 | menu << 5;
        if (why != told) {
            printf("Health log: scene%s%s%s%s%s%s%s\n", why & 1 ? " title" : "", why & 2 ? " no-control" : "", why & 4 ? " stage-move" : "",
                   why & 8 ? " still" : "", why & 32 ? " menu" : "", why & 16 ? " (scripted camera, bars stay)" : "",
                   why & 47 ? ": no bars" : ": play");
            fflush(stdout);
        }
        told = why;
    }
    const uint64_t kratos = shoulder_kratos_global ? *shoulder_kratos_global : 0;
    const uint64_t table = target_table && *target_table >= 0x10000 && !(*target_table & 7) ? *target_table : 0;
    spartanport_health_view(render_view, kratos >= 0x10000 && !(kratos & 7) ? kratos : 0, now + 16, table,
                            target_held ? target_now.number : 0, seconds,
                            spartanport_camera_live() && camera_controlled() && !shoulder_stage() && !menu && still < STILL);
    spartanport_health_leave();
}

/* Called by the hook's stub on every view update (shadow maps, reflections, 2D, the game's camera).
 * The gameplay view: a perspective projection driven by a camera from the gameplay stack
 * (priority 0x200, docs/plans/2026-10-26-free-camera.md). Its node is turned here too, for the
 * frames the controller leaves it alone (the stick moved, the camera did not), and the view takes
 * the same matrix. */
ABI void spartanport_camera_apply(unsigned char *render_view, uint64_t caller) {
    uint64_t node = 0;
    const int priority = camera_priority(render_view, &node);
    const float projection = ((const float *)(render_view + SPARTAN_CAMERA_PROJECTION))[11];
    const int target = priority == 0x200 && projection != 0;
    if (camera_log) camera_note(render_view, caller, priority, node, target);
    if (!target) return;
    camera_watch(node);
    ++camera_state.heartbeat;
    if (!camera_state.enabled) return;
    if (node != camera_node) {  /* another camera: start clean, from the game's framing */
        camera_node = node;
        camera_has_written = camera_has_clean = 0;
        camera_recenter();
        shoulder_note(1);
    }
    camera_sign = spartanport_camera_sign(render_view);
    unsigned char *camera = (unsigned char *)(uintptr_t)node;
    if (!camera_node_free(camera)) {  /* a parented camera: the view alone, as before */
        const SpartanCameraState state = camera_orbit_state();
        if ((state.yaw != 0 || state.pitch != 0) && spartanport_camera_live())
            spartanport_camera_orbit(render_view, &state, camera_up);
        camera_hold_blur(render_view);
        health_tell(render_view);
        return;
    }
    const unsigned char *matrix = camera + SPARTAN_CAMERA_NODE_MATRIX;
    if (!camera_has_written || memcmp(matrix, camera_written, sizeof(camera_written))) {
        camera_take_clean(matrix);
        shoulder_note(1);
    }
    float world[16];
    camera_turn_node(camera, world, 0);
    spartanport_camera_set_view(render_view, world);
    camera_hold_blur(render_view);
    health_tell(render_view);
}
