/* The game's side of the damage numbers and the bars over the enemies (src/health_hook.h): reads the game on
 * its own thread, always through spartanport_target_copy, and hands copies to the overlay.
 *
 * SPARTAN_HEALTH_LOG=1: writes "Health log:" lines of what play has to prove, with the bars on or off.
 *   new, gone: each creature's object, health, size and head; whether a blow the hook saw killed it
 *   hit: who, how much, the calls it came from, the attacker, and where Kratos is in their frames
 *   silent: health lost without the hook; combo; scene: why play is not play; walls: the raycast's answers
 *   thread: which one each part runs on; frame: which of the views the picture was drawn with (needs an upscaler)
 *   left out: how often two threads met; boss: what the boss bar adds up; time: what the raycast and the reading cost */
#define _GNU_SOURCE
#include "runtime.h"
#include "actor_hook.h"
#include "camera_hook.h"
#include "health_hook.h"
#include "target_hook.h"
#include "gpu/spartanportgpu.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static uint64_t strike_return, health_image;
static int combo_known, names_known, limits_known, health_log;

enum { LOG_THREAD_VIEW, LOG_THREAD_HIT, LOG_THREAD_WALLS, LOG_THREADS };
static unsigned log_lines;
static __attribute__((format(printf, 1, 2))) void log_line(const char *format, ...) {
    enum { MOST = 6000 };  /* a session, not a disk */
    if (++log_lines > MOST) return;
    char text[640];
    va_list list;
    va_start(list, format);
    vsnprintf(text, sizeof(text), format, list);
    va_end(list);
    printf("Health log: %s%s\n", text, log_lines == MOST ? " (last line)" : "");
    fflush(stdout);
}
static void log_thread(int part) {
    static const char *const names[LOG_THREADS] = {"view", "hit", "walls"};
    static uint64_t seen[LOG_THREADS];
    static unsigned changes[LOG_THREADS];
    const uint64_t self = (uint64_t)(uintptr_t)pthread_self();
    if (seen[part] == self || changes[part] > 20) return;
    seen[part] = self;
    ++changes[part];
    log_line("thread %s %#llx", names[part], (unsigned long long)self);
}
static double log_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1e6 + (double)now.tv_nsec * 1e-3;
}
int spartanport_health_logging(void) { return health_log; }

/* The game updates its views on whichever of its threads is free. What is kept here has one user at a time, and
 * nobody waits: whoever comes second leaves this frame out. */
static atomic_flag in_use = ATOMIC_FLAG_INIT;
static atomic_uint left_out;
int spartanport_health_enter(void) {
    if (!atomic_flag_test_and_set_explicit(&in_use, memory_order_acquire)) return 1;
    atomic_fetch_add_explicit(&left_out, 1, memory_order_relaxed);
    return 0;
}
void spartanport_health_leave(void) { atomic_flag_clear_explicit(&in_use, memory_order_release); }
void spartanport_health_configure(uintptr_t image, uintptr_t strike, int combo, int names, int limits) {
    const char *log = getenv("SPARTAN_HEALTH_LOG");
    health_log = log && *log && strcmp(log, "0");
    health_image = image;
    if (health_log) log_line("on; blow %#llx, combo %d, names %d, limits %d", (unsigned long long)(strike ? strike - image : 0),
                             combo, names, limits);
    strike_return = strike;
    combo_known = combo;
    names_known = names;
    limits_known = limits;
}

void spartanport_health_language_file(const char *path) { spartanportgpu_health_language_file(path); }

/* The creatures of the level by their place in the table: a sweep of it finds and measures them (four times a
 * second, a share of it each frame), and each frame reads where the ones it tells about are now. */
enum { SWEEPS = 4, WALLS_AGREE = 2 };
static const float WALL_BEFORE = 1.0f, WALL_FAR = 0.03f;  /* a wall this far before it, and this share of the way: the ground there */
static const float WALL_FRESH = 1.0f, WALL_STAYS = 0.2f;  /* an answer this old counts; the others agree this long */
/* What the raycast says: it changes when answers in a row say so. */
typedef struct {
    int covered, others;
    float since;
} Walls;
typedef struct {
    SpartanCreature told;
    float place[3], over[3], goal[3];  /* where it is; from there to over its head, eased to the last measure */
    int known, boss;
    Walls walls;
    float struck;  /* the log's: its health after the last blow; -1: none yet */
} Creature;
static Creature creatures[SPARTAN_TARGET_PLACES];
static float health_clock, walls_at = -1e9f;  /* seconds of play */
static Walls kratos_walls;
static uint32_t near_now[SPARTAN_CREATURES];
static int near_count;

static void creature_name(char *name, uint64_t body) {
    const uint64_t node = names_known ? spartanport_target_at(body, SPARTAN_BODY_NODE) : 0;
    const uint64_t model = node ? spartanport_target_at(node, SPARTAN_CREATURE_MODEL) : 0;
    if (!model || !spartanport_target_copy(name, model + SPARTAN_CREATURE_NAME, SPARTAN_CREATURE_NAME_SIZE)) name[0] = 0;
    name[SPARTAN_CREATURE_NAME_SIZE - 1] = 0;
    for (char *c = name; *c; ++c) {
        if (*c >= 'A' && *c <= 'Z') *c += 'a' - 'A';
        else if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) { name[0] = 0; return; }
    }
}

static int before_limit(const void *a, const void *b) {
    const float x = *(const float *)a, y = *(const float *)b;
    return (x < y) - (x > y);
}
/* The highest first, those of a health it can still cross. */
static void creature_limits(SpartanCreature *told, float most) {
    float found[SPARTAN_LIMITS_MOST];
    int32_t table[2], step;
    int count = 0;
    told->limit_count = 0;
    const uint64_t owner = limits_known ? spartanport_target_at(told->body, SPARTAN_BODY_LIMITS) : 0;
    const uint64_t at = owner ? spartanport_target_at(owner, SPARTAN_LIMITS_TABLE) : 0;
    if (!at || !spartanport_target_copy(table, at + SPARTAN_LIMITS_LIST, sizeof(table)) || !table[0] || table[1] <= 0 ||
        table[1] > SPARTAN_LIMITS_MOST) return;
    const uint64_t list = at + SPARTAN_LIMITS_LIST + (uint64_t)(int64_t)table[0];
    for (int i = 0; i < table[1]; ++i) {
        const uint64_t place = list + (uint64_t)i * sizeof(step);
        float limit;
        if (!spartanport_target_copy(&step, place, sizeof(step)) || !step ||
            !spartanport_target_copy(&limit, place + (uint64_t)(int64_t)step, sizeof(limit))) continue;
        if (limit > 0 && limit < most) found[count++] = limit;  /* not for NaN */
    }
    qsort(found, (size_t)count, sizeof(found[0]), before_limit);
    for (int i = 0; i < count && told->limit_count < SPARTAN_LIMITS; ++i)
        if (!i || found[i] != found[i - 1]) told->limits[told->limit_count++] = found[i];
}

static void creature_gone(Creature *one) {
    if (health_log)
        log_line("gone %#x %s: health %.1f of %.0f, last blow left %.1f%s", one->told.number, one->told.name, one->told.health,
                 one->told.most, one->struck, one->struck != 0 ? ", not killed by a blow the hook saw" : "");
    one->known = 0;
}
/* Its head: ours against the highest joint and the two the colossi are aimed at by. */
static void log_creature(const Creature *one, const SpartanTarget *found) {
    float joint[SPARTAN_JOINTS_MOST][16], highest = -1e9f;
    uint16_t count = 0;
    const uint64_t node = spartanport_target_at(one->told.body, SPARTAN_BODY_NODE);
    const uint64_t pose = node ? spartanport_target_at(node, SPARTAN_NODE_POSE) : 0;
    const uint64_t joints = pose ? spartanport_target_at(pose, SPARTAN_POSE_JOINTS) : 0;
    float health[2] = {0};
    if (!joints || !spartanport_target_copy(&count, pose + SPARTAN_POSE_COUNT, sizeof(count))) return;
    const unsigned all = count < SPARTAN_JOINTS_MOST ? count : SPARTAN_JOINTS_MOST;
    if (all <= 10 || !spartanport_target_copy(joint, joints, all * sizeof(joint[0]))) return;
    spartanport_target_copy(health, one->told.body + SPARTAN_BODY_HEALTH, sizeof(health));
    for (unsigned i = 0; i < all; ++i) if (joint[i][13] > highest && joint[i][13] < 1e6f) highest = joint[i][13];
    const float foot = one->place[1];
    log_line("new %#x \"%s\" boss %d: health %.1f of %.0f, %u joints, size %.2f, at %.1f %.1f %.1f; heights over its place: "
             "bar %.2f, highest joint %.2f, joint 6 %.2f, joint 10 %.2f; %d limits from %.0f%s", one->told.number, one->told.name, one->boss, health[0],
             health[1], count, found->size, one->place[0], foot, one->place[2], one->goal[1], highest - foot, joint[6][13] - foot,
             joint[10][13] - foot, one->told.limit_count, one->told.limit_count ? one->told.limits[0] : 0,
             spartanport_scenery(one->told.name, health[0], health[1]) ? "; scenery, no bar" : "");
}

static float far_from(const float *a, const float *b) {
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

static void creature_find(uint64_t table, unsigned place) {
    Creature *one = &creatures[place];
    SpartanTarget found;
    if (!spartanport_target_read(table, place, NULL, 0, &found)) {
        if (one->known) creature_gone(one);
        return;
    }
    const int new = !one->known || one->told.number != found.number;
    if (new) {
        if (one->known) creature_gone(one);
        memset(one, 0, sizeof(*one));
        one->struck = -1;
        one->told.number = found.number;
        one->told.body = spartanport_target_at(table + (uint64_t)place * SPARTAN_TARGET_ENTRY, SPARTAN_TARGET_BODY);
        creature_name(one->told.name, one->told.body);
        if (!spartanport_target_copy(&one->told.health, one->told.body + SPARTAN_BODY_HEALTH, sizeof(float))) return;
        one->boss = spartanport_boss(one->told.name) != SPARTAN_BOSS_NONE;
    }
    /* From the chest to over a man's head; a colossus is measured at its head. */
    const float rise = found.size > SPARTAN_TARGET_COLOSSUS ? found.size * 0.4f : found.size * 0.8f + 0.25f;
    one->told.size = found.size;
    memcpy(one->place, found.place, sizeof(one->place));
    for (int i = 0; i < 3; ++i) one->goal[i] = found.aim[i] - found.place[i] + (i == 1 ? rise : 0);
    float health[2];
    if (spartanport_target_copy(health, one->told.body + SPARTAN_BODY_HEALTH, sizeof(health))) {
        if (spartanport_scenery(one->told.name, one->told.health, health[1])) one->told.health = health[0];  /* not followed */
        one->told.most = health[1];
        creature_limits(&one->told, health[1]);
    }
    if (health_log && new) log_creature(one, &found);
    if (new) memcpy(one->over, one->goal, sizeof(one->over));
    one->known = one->told.body != 0;
}

/* Where it is and how it is now; 0: it is gone. */
static int creature_now(Creature *one, uint64_t table, const float *kratos, float ease) {
    uint32_t number;
    float place[3], health[2];
    const uint64_t body = one->told.body;
    memcpy(&number, (const unsigned char *)(uintptr_t)table + (one->told.number >> 23) * SPARTAN_TARGET_ENTRY + SPARTAN_TARGET_NUMBER, sizeof(number));
    if (number != one->told.number || !spartanport_target_copy(place, body + SPARTAN_BODY_PLACE, sizeof(place)) ||
        !spartanport_target_copy(health, body + SPARTAN_BODY_HEALTH, sizeof(health)) || !(health[1] > 1) || !(health[0] > -1e9f))
        return 0;
    if (place[0] != 0 || place[1] != 0 || place[2] != 0) memcpy(one->place, place, sizeof(place));
    for (int i = 0; i < 3; ++i) {
        one->over[i] += (one->goal[i] - one->over[i]) * ease;
        one->told.top[i] = one->place[i] + one->over[i];
    }
    if (health_log && health[0] < one->told.health && health[0] != one->struck)
        log_line("silent %#x %s: %.1f to %.1f without a blow", one->told.number, one->told.name, one->told.health, health[0]);
    one->told.health = health[0] > 0 ? health[0] : 0;
    one->told.most = health[1];
    one->told.away = far_from(one->place, kratos);
    return 1;
}

static void creatures_tell(SpartanHealthView *view, uint64_t table, const float *kratos, uint32_t locked, float seconds) {
    static float due;
    static uint64_t last_table;
    static unsigned next;
    near_count = 0;
    if (!table) return;  /* a scene: who is still there after it is known by its number */
    if (table != last_table) memset(creatures, 0, sizeof(creatures));
    last_table = table;
    const double began = health_log ? log_now() : 0;
    due += seconds * SWEEPS * SPARTAN_TARGET_PLACES;
    for (; due >= 1; --due) creature_find(table, next++ % SPARTAN_TARGET_PLACES);
    /* The nearest by where they were last, bosses before the others. */
    Creature *chosen[SPARTAN_CREATURES];
    float cost[SPARTAN_CREATURES];
    int count = 0;
    for (unsigned place = 0; place < SPARTAN_TARGET_PLACES; ++place) {
        Creature *one = &creatures[place];
        if (!one->known || spartanport_scenery(one->told.name, one->told.health, one->told.most)) continue;
        const float its = far_from(one->place, kratos) - (one->boss ? 1e6f : 0);
        if (count == SPARTAN_CREATURES && !(its < cost[count - 1])) continue;
        int at = count < SPARTAN_CREATURES ? count++ : count - 1;
        for (; at > 0 && its < cost[at - 1]; --at) { cost[at] = cost[at - 1]; chosen[at] = chosen[at - 1]; }
        cost[at] = its;
        chosen[at] = one;
    }
    const float ease = 1 - expf(-seconds / 0.15f);
    const int walls = health_clock - walls_at < WALL_FRESH && !kratos_walls.covered;
    for (int i = 0; i < count; ++i) {
        if (!creature_now(chosen[i], table, kratos, ease)) { creature_gone(chosen[i]); continue; }
        SpartanCreature *told = &chosen[i]->told;
        told->flags = (walls && chosen[i]->walls.covered ? SPARTAN_CREATURE_HIDDEN : 0) |
                      (locked && told->number == locked ? SPARTAN_CREATURE_LOCKED : 0);
        near_now[near_count++] = told->number;
        view->creatures[view->count++] = *told;
    }
    if (!health_log) return;
    static double total, worst, printed;
    static unsigned frames;
    const double now = log_now(), took = now - began;
    total += took;
    worst = took > worst ? took : worst;
    ++frames;
    if (now - printed < 5e6) return;
    unsigned all = 0;
    for (unsigned place = 0; place < SPARTAN_TARGET_PLACES; ++place) all += creatures[place].known != 0;
    log_line("time reading: %.1f us a frame, %.1f at worst, %u frames; %u creatures, %d told, %u left out, Kratos at %.1f %.1f %.1f",
             total / frames, worst, frames, all, view->count, atomic_load(&left_out), kratos[0], kratos[1], kratos[2]);
    printed = now;
    total = worst = 0;
    frames = 0;
}

/* Which creature the level's raycast should look for from the camera now, each in turn, and Kratos too: what
 * hides him as well is no wall to who plays. 0: none. */
static int next_ray(float *to, uint32_t *number) {
    static unsigned turn;
    if (!near_count) return 0;
    const unsigned at = turn++ % (unsigned)(near_count + 1);
    if (at == (unsigned)near_count) { *number = 0; return 2; }
    const Creature *one = &creatures[near_now[at] >> 23];
    *number = near_now[at];
    for (int i = 0; i < 3; ++i) to[i] = one->told.top[i];
    return 1;
}
int spartanport_health_ray(float *to, uint32_t *number) {
    if (!spartanport_health_enter()) return 0;
    const int whom = next_ray(to, number);
    spartanport_health_leave();
    return whom;
}
static void ray_result(uint32_t number, float share, float length, double took) {
    Creature *one = &creatures[number >> 23];
    const int wall = (1 - share) * length > WALL_BEFORE + WALL_FAR * length;
    if (health_log) {
        static double total, worst, printed;
        static unsigned rays, blocked, kratos_rays, kratos_blocked;
        log_thread(LOG_THREAD_WALLS);
        total += took;
        worst = took > worst ? took : worst;
        ++*(number ? &rays : &kratos_rays);
        *(number ? &blocked : &kratos_blocked) += wall;
        if (log_now() - printed > 5e6) {
            log_line("time rays: %.2f us each, %.1f at worst; creatures covered %u of %u, Kratos %u of %u", total / (rays + kratos_rays),
                     worst, blocked, rays, kratos_blocked, kratos_rays);
            printed = log_now();
            total = worst = 0;
            rays = blocked = kratos_rays = kratos_blocked = 0;
        }
    }
    Walls *walls = number ? &one->walls : &kratos_walls;
    walls_at = health_clock;
    if (number && (!one->known || one->told.number != number)) return;
    /* A colossus is half in the ground and behind what it breaks. */
    if (number && one->told.size >= 1.5f) { memset(walls, 0, sizeof(*walls)); return; }
    if (wall == walls->covered) { walls->others = 0; return; }
    if (!walls->others++) walls->since = health_clock;
    if (walls->others < WALLS_AGREE || health_clock - walls->since < WALL_STAYS) return;
    walls->covered = wall;
    walls->others = 0;
    if (health_log && number)
        log_line("walls %#x %s: %s, %.2f of %.1f clear", number, one->told.name, wall ? "covered" : "clear", share, length);
}
/* share: how much of the way of `length` was clear. */
void spartanport_health_ray_result(uint32_t number, float share, float length, double took) {
    if (!spartanport_health_enter()) return;
    ray_result(number, share, length, took);
    spartanport_health_leave();
}

/* Whose blow this is: up the rbp chain, as a creature's own damage function can stand between. */
static uint32_t hit_origin(uint64_t frame) {
    enum { FRAMES = 4 };
    for (int i = 0; strike_return && i < FRAMES; ++i) {
        uint64_t link[2], blow;
        if (!spartanport_target_copy(link, frame, sizeof(link)) || link[0] <= frame || link[0] & 7) return 0;
        frame = link[0];
        if (link[1] != strike_return) continue;
        unsigned char kind;
        if (!(blow = spartanport_target_at(frame - SPARTAN_STRIKE_BLOW, 0)) ||
            !(blow = spartanport_target_at(blow, SPARTAN_STRIKE_ATTACKER)) ||
            !spartanport_target_copy(&kind, blow + SPARTAN_BODY_KIND, 1))
            return SPARTAN_HIT_WEAPON;
        return SPARTAN_HIT_WEAPON | (kind ? 0 : SPARTAN_HIT_BY_KRATOS);
    }
    return 0;
}

/* Everything about a loss of health that tells a weapon, an arrow, magic and an item apart. */
static void log_hit(const SpartanHit *hit, uint64_t frame) {
    enum { CALLS = 6, SLOTS = 0x500 / 8 };
    static uint64_t kratos;
    char text[400], name[SPARTAN_CREATURE_NAME_SIZE], attacker[SPARTAN_CREATURE_NAME_SIZE] = "";
    unsigned char kind = 1;
    uint64_t slots[SLOTS] = {0}, link[2], blow = 0;
    size_t n = 0;
    log_thread(LOG_THREAD_HIT);
    creature_name(name, hit->body);
    if (spartanport_target_copy(&kind, hit->body + SPARTAN_BODY_KIND, 1) && !kind) kratos = hit->body;
    for (unsigned place = 0; place < SPARTAN_TARGET_PLACES; ++place)
        if (creatures[place].known && creatures[place].told.body == hit->body) creatures[place].struck = hit->after;
    text[0] = 0;
    uint64_t at = frame;
    for (int i = 0; i < CALLS && spartanport_target_copy(link, at, sizeof(link)) && link[0] > at && !(link[0] & 7); ++i) {
        n += (size_t)snprintf(text + n, sizeof(text) - n, " %#llx", (unsigned long long)(link[1] - health_image));
        at = link[0];
        uint64_t whose;
        if (link[1] == strike_return && (blow = spartanport_target_at(at - SPARTAN_STRIKE_BLOW, 0)) &&
            (whose = spartanport_target_at(blow, SPARTAN_STRIKE_ATTACKER))) {
            creature_name(attacker, whose);
            unsigned char its = 1;
            spartanport_target_copy(&its, whose + SPARTAN_BODY_KIND, 1);
            if (!its) kratos = whose;
            n += (size_t)snprintf(text + n, sizeof(text) - n, "[by \"%s\" kind %u]", attacker, its);
        }
    }
    if (n < sizeof(text) && kratos && spartanport_target_copy(slots, frame, sizeof(slots)))
        for (int i = 0; i < SLOTS && n < sizeof(text) - 16; ++i)
            if (slots[i] == kratos) n += (size_t)snprintf(text + n, sizeof(text) - n, " Kratos+%#x", i * 8);
    log_line("hit \"%s\"%s: %.1f to %.1f of %.0f; from%s", name, kind ? "" : " (Kratos)", hit->before, hit->after, hit->most, text);
}

/* Called by the damage hook's stub: `body` has its new health, `frame` is the damage routine's rbp. */
ABI void spartanport_health_hit(uint64_t body, uint64_t frame) {
    static const float CHEST = 1.4f;
    if (!spartanportgpu_health_wanted()) return;
    SpartanHit hit = {.body = body};
    float health[2];
    unsigned char kind;
    if (!spartanport_target_copy(&hit.before, frame - SPARTAN_HIT_BEFORE, sizeof(hit.before)) ||
        !spartanport_target_copy(health, body + SPARTAN_BODY_HEALTH, sizeof(health)) ||
        !spartanport_target_copy(hit.at, body + SPARTAN_BODY_PLACE, sizeof(hit.at)) ||
        !spartanport_target_copy(&kind, body + SPARTAN_BODY_KIND, 1))
        return;
    if (!(health[0] < hit.before)) return;  /* healed (some do every frame), or not hurt at all */
    hit.after = health[0];
    hit.most = health[1];
    hit.at[1] += CHEST;
    if (health_log && spartanport_health_enter()) {
        log_hit(&hit, frame);
        spartanport_health_leave();
    }
    hit.flags = hit_origin(frame) | (kind ? 0 : SPARTAN_HIT_ON_KRATOS);
    spartanportgpu_health_hit(&hit);
}

/* Between enter and leave. Once a frame of play, with the view the frame is drawn with. at: where Kratos is; table: the creatures of the
 * level (0: not known in this build); locked: the target lock's; seconds: since the last one. */
void spartanport_health_view(const unsigned char *render_view, uint64_t kratos, const float *at, uint64_t table,
                             uint32_t locked, float seconds, int play) {
    if (!spartanportgpu_health_wanted()) return;
    const float *v = (const float *)(render_view + SPARTAN_CAMERA_VIEW);
    const float *p = (const float *)(render_view + SPARTAN_CAMERA_PROJECTION);
    SpartanHealthView view = {.play = play, .combo = -1};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) {
            float sum = row == 3 ? p[12 + column] : 0;
            for (int i = 0; i < 3; ++i) sum += v[row * 4 + i] * p[i * 4 + column];
            view.matrix[row * 4 + column] = column == 1 && p[5] < 0 ? -sum : sum;
        }
    float hits;
    if (combo_known && kratos && spartanport_target_copy(&hits, kratos + SPARTAN_COMBO_HITS, sizeof(hits)))
        view.combo = hits >= 1 && hits < 100000 ? (int32_t)hits : 0;
    if (health_log) {
        static int combo;
        log_thread(LOG_THREAD_VIEW);
        if (view.combo < combo) log_line("combo ended at %d (now %d)", combo, view.combo);
        combo = view.combo;
    }
    seconds = seconds > 0 ? seconds < 0.1f ? seconds : 0.1f : 0;
    health_clock += seconds;
    creatures_tell(&view, play ? table : 0, at, locked, seconds);
    spartanportgpu_health_view(&view);
}
