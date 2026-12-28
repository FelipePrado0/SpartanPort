// The game's side of the damage numbers (src/runtime_health.c) on made-up bodies and stack frames: whose
// blow it was, what is told, and that nothing outside them is touched. With an eboot (ELF, or its flat
// image) as argument: every signature of src/health_hook.h is there exactly once.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#include "../src/health_hook.h"
#include "../src/actor_hook.h"
#include "../src/cheat_hook.h"
#include "../src/orb_hook.h"
#include "../src/camera_hook.h"
#include "../src/target_hook.h"

extern "C" __attribute__((sysv_abi)) void spartanport_health_hit(uint64_t body, uint64_t frame);
extern "C" void spartanport_health_configure(uintptr_t image, uintptr_t strike, int combo, int names, int limits);
extern "C" int spartanport_health_enter(void);
extern "C" void spartanport_health_leave(void);
extern "C" void spartanport_health_view(const unsigned char* render_view, uint64_t kratos, const float* at, uint64_t table,
                                        uint32_t locked, float seconds, int play);
extern "C" int spartanport_health_ray(float* to, uint32_t* number);
extern "C" void spartanport_health_ray_result(uint32_t number, float share, float length, double took);

static int wanted = 1, hits, views, faults;
static SpartanHit hit;
static SpartanHealthView view;
extern "C" int spartanportgpu_health_wanted(void) { return wanted; }
extern "C" void spartanportgpu_health_language_file(const char*) {}
extern "C" void spartanportgpu_health_hit(const SpartanHit* told) { hit = *told; ++hits; }
extern "C" void spartanportgpu_health_view(const SpartanHealthView* told) { view = *told; ++views; }

// The game's memory: only what the test put there can be read.
static std::vector<std::pair<uint64_t, size_t>> memory;
extern "C" int spartanport_target_copy(void* to, uint64_t from, size_t bytes) {
    for (const auto& [start, size] : memory)
        if (from >= start && from + bytes <= start + size) {
            std::memcpy(to, reinterpret_cast<const void*>(from), bytes);
            return 1;
        }
    ++faults;
    return 0;
}
template <typename T>
static uint64_t Here(T& thing) {
    memory.push_back({reinterpret_cast<uint64_t>(&thing), sizeof(thing)});
    return reinterpret_cast<uint64_t>(&thing);
}
template <typename T>
static void Put(uint64_t at, T value) { std::memcpy(reinterpret_cast<void*>(at), &value, sizeof(value)); }

static const uint64_t Image = 0x12340000, Strike = 0x12345678;
alignas(16) static unsigned char stack[0x800], body[0x300], kratos[0x300], enemy[0x300], object[0x100];
alignas(16) static uint64_t blow[8];

// The routine's frame, `between` others over it, then the caller that returns to `back`.
static uint64_t Stack(uint64_t back, int between, uint64_t attacker) {
    const uint64_t frame = reinterpret_cast<uint64_t>(stack) + 0x100;
    uint64_t at = frame;
    for (int i = 0; i < between; ++i) {
        Put(at, at + 0x100);
        Put(at + 8, uint64_t(0x1111));
        at += 0x100;
    }
    Put(at, at + 0x100);
    Put(at + 8, back);
    Put(at + 0x100 - SPARTAN_STRIKE_BLOW, reinterpret_cast<uint64_t>(blow));
    Put(at + 0x100, uint64_t(0));
    Put(at + 0x108, uint64_t(0));
    blow[SPARTAN_STRIKE_ATTACKER / 8] = attacker;
    return frame;
}
static void Tell(uint64_t frame, float before, float after) {
    Put(frame - SPARTAN_HIT_BEFORE, before);
    Put(reinterpret_cast<uint64_t>(body) + SPARTAN_BODY_HEALTH, after);
    spartanport_health_hit(reinterpret_cast<uint64_t>(body), frame);
}

static void Hits() {
    for (auto* it : {body, enemy}) it[SPARTAN_BODY_KIND] = 1;
    const uint64_t victim = Here(body), hero = Here(kratos), other = Here(enemy);
    Here(stack);
    Here(blow);
    Put(victim + SPARTAN_BODY_HEALTH + 4, 500.0f);
    const float place[3] = {10, 20, 30};
    std::memcpy(body + SPARTAN_BODY_PLACE, place, sizeof(place));
    spartanport_health_configure(Image, Strike, 1, 1, 1);
    const uint32_t his = SPARTAN_HIT_WEAPON | SPARTAN_HIT_BY_KRATOS;

    uint64_t frame = Stack(Strike, 0, hero);
    Tell(frame, 200, 150);
    assert(hits == 1 && hit.body == victim && hit.before == 200 && hit.after == 150 && hit.most == 500 && hit.flags == his);
    assert(hit.at[0] == 10 && hit.at[1] > 20 && hit.at[2] == 30);
    Tell(frame, 30, 0);                                      // the last blow is told too
    assert(hits == 2 && hit.after == 0 && hit.flags == his);
    Tell(Stack(Strike, 2, hero), 200, 150);                  // through the creature's own damage function
    assert(hits == 3 && hit.flags == his);
    Tell(Stack(Strike, 0, other), 200, 150);                 // another enemy's weapon
    assert(hits == 4 && hit.flags == SPARTAN_HIT_WEAPON);
    Tell(Stack(0x2222, 0, hero), 200, 150);                  // not a blow
    assert(hits == 5 && hit.flags == 0);
    Tell(Stack(Strike, 5, hero), 200, 150);                  // too far up: not his, and no endless walk
    assert(hits == 6 && hit.flags == 0);
    Tell(frame, 150, 200);                                   // negative damage heals
    Tell(frame, 150, 150);
    Tell(frame, NAN, 150);
    assert(hits == 6);

    body[SPARTAN_BODY_KIND] = 0;                             // Kratos is hurt
    Tell(Stack(Strike, 0, other), 200, 150);
    assert(hits == 7 && hit.flags == (SPARTAN_HIT_WEAPON | SPARTAN_HIT_ON_KRATOS));
    body[SPARTAN_BODY_KIND] = 1;

    assert(!faults);
    Tell(Stack(Strike, 0, 0xdead0000), 200, 150);            // an attacker that is gone
    assert(hits == 8 && hit.flags == SPARTAN_HIT_WEAPON && faults);
    frame = Stack(Strike, 0, hero);
    Put(frame, frame - 0x40);                                // a chain that goes down
    Tell(frame, 200, 150);
    assert(hits == 9 && hit.flags == 0);
    spartanport_health_hit(0xdead0000, frame);               // a body that is gone
    assert(hits == 9);
    spartanport_health_configure(Image, 0, 0, 0, 0);                      // the blow's function was not found
    Tell(Stack(Strike, 0, hero), 200, 150);
    assert(hits == 10 && hit.flags == 0);

    wanted = 0;                                              // off: nothing read, nothing told
    faults = 0;
    memory.clear();
    spartanport_health_hit(victim, frame);
    assert(hits == 10 && !faults);
    wanted = 1;
}

static const float Origin[3] = {};
// The level's table with made-up creatures: a skeleton of 24 joints around (x, y + 1, z), a named model.
struct Creature {
    alignas(16) unsigned char body[0x2a0], node[0x200], pose[0x80], model[0x40];
    alignas(16) float joints[24][16];
};
alignas(16) static unsigned char table[SPARTAN_TARGET_PLACES * SPARTAN_TARGET_ENTRY];
static Creature creature[24];
static void Stand(unsigned place, uint32_t again, const char* name, float x, float z, float health, float wide = 0.6f) {
    Creature& c = creature[place];
    std::memset(&c, 0, sizeof(c));
    const auto at = [](auto& thing) { return reinterpret_cast<uint64_t>(&thing); };
    Put(at(c.body) + SPARTAN_BODY_NODE, at(c.node));
    Put(at(c.node) + SPARTAN_NODE_POSE, at(c.pose));
    Put(at(c.node) + SPARTAN_CREATURE_MODEL, at(c.model));
    Put(at(c.pose) + SPARTAN_POSE_NODE, at(c.node));
    Put(at(c.pose) + SPARTAN_POSE_JOINTS, at(c.joints));
    Put(at(c.pose) + SPARTAN_POSE_COUNT, uint16_t(24));
    std::snprintf(reinterpret_cast<char*>(c.model) + SPARTAN_CREATURE_NAME, 32, "%s", name);
    c.body[SPARTAN_BODY_KIND] = 1;
    const float where[3] = {x, 0, z}, life[2] = {health, 100};
    std::memcpy(c.body + SPARTAN_BODY_PLACE, where, sizeof(where));
    std::memcpy(c.body + SPARTAN_BODY_HEALTH, life, sizeof(life));
    for (int j = 0; j < 24; ++j) {
        c.joints[j][12] = x;
        c.joints[j][13] = 1 + wide * (j % 2 ? 0.5f : -0.5f);
        c.joints[j][14] = z;
    }
    unsigned char* entry = table + place * SPARTAN_TARGET_ENTRY;
    Put(reinterpret_cast<uint64_t>(entry) + SPARTAN_TARGET_NUMBER, uint32_t(place << 23 | again));
    Put(reinterpret_cast<uint64_t>(entry) + SPARTAN_TARGET_BODY, at(c.body));
}
static const SpartanCreature* Find(unsigned place) {
    for (int i = 0; i < view.count; ++i)
        if (view.creatures[i].number >> 23 == place) return &view.creatures[i];
    return nullptr;
}

static void Creatures() {
    alignas(16) float render[0x200 / 4] = {};
    render[SPARTAN_CAMERA_PROJECTION / 4 + 5] = 1;
    const auto* bytes = reinterpret_cast<const unsigned char*>(render);
    memory.clear();
    Here(creature);
    Here(table);
    const uint64_t at = reinterpret_cast<uint64_t>(table);
    const auto frame = [&](uint32_t locked = 0) { spartanport_health_view(bytes, 0, Origin, at, locked, 0.1f, 1); };
    std::memset(table, 0xff, sizeof(table));
    spartanport_health_configure(Image, Strike, 1, 1, 1);
    Stand(1, 7, "goArcher00", 3, 0, 60);
    Stand(2, 7, "go bad\x01name", 5, 0, 100);
    Stand(3, 7, "goZeus10", 400, 0, 100);
    Stand(4, 7, "gochest", 2, 0, 0);                         // dead: not told
    for (unsigned i = 5; i < 24; ++i) Stand(i, 7, "gosatyr00", 10.0f + i, 0, 100);
    for (int i = 0; i < 4; ++i) frame();                     // a sweep takes a quarter of a second
    assert(view.count == SPARTAN_CREATURES);
    assert(view.creatures[0].number >> 23 == 3 && !std::strcmp(view.creatures[0].name, "gozeus10")); // a boss first, far as he is
    const SpartanCreature* archer = Find(1);
    assert(archer && !std::strcmp(archer->name, "goarcher00") && archer->health == 60 && archer->most == 100 && archer->away == 3);
    assert(archer->top[0] == 3 && archer->top[1] > 1.6f && archer->top[1] < 2.6f && archer->body == reinterpret_cast<uint64_t>(creature[1].body));
    assert(Find(2) && !Find(2)->name[0] && !Find(4) && Find(5) && !Find(23)); // the nearest of the others
    const uint32_t number = archer->number;

    Put(archer->body + SPARTAN_BODY_PLACE, 8.0f);            // it walks and is hurt: told at once
    Put(archer->body + SPARTAN_BODY_HEALTH, 20.0f);
    spartanport_health_view(bytes, 0, Origin, at, number, 0.0f, 1);
    archer = Find(1);
    assert(archer->top[0] == 8 && archer->health == 20 && archer->flags == SPARTAN_CREATURE_LOCKED);

    // Walls: answers in a row for a fifth of a second hide it and show it, unless Kratos is behind one too.
    float to[3];
    uint32_t asked;
    int kratos_asked = 0, archer_asked = 0;
    for (int i = 0; i < 2 * (SPARTAN_CREATURES + 1); ++i) {
        const int whom = spartanport_health_ray(to, &asked);
        kratos_asked += whom == 2;
        archer_asked += whom == 1 && asked == number;
        if (whom == 1 && asked == number) assert(to[0] == 8);
    }
    assert(kratos_asked == 2 && archer_asked == 2);
    const auto hidden = [&] { frame(); return bool(Find(1)->flags & SPARTAN_CREATURE_HIDDEN); };
    const auto answers = [&](uint32_t whom, float share, float length = 10) {
        for (int i = 0; i < 4; ++i) { spartanport_health_ray_result(whom, share, length, 1); frame(); }
    };
    answers(0, 1.0f);
    spartanport_health_ray_result(number, 0.5f, 10, 1);
    spartanport_health_ray_result(number, 0.5f, 10, 1);
    assert(!hidden());                                       // twice, but at once
    for (int i = 0; i < 20; ++i) {                           // now so, now so: it stays as it is
        spartanport_health_ray_result(number, i % 2 ? 0.5f : 1.0f, 10, 1);
        assert(!hidden());
    }
    answers(number, 0.5f);
    assert(hidden());
    spartanport_health_ray_result(number, 1.0f, 10, 1);
    assert(hidden());
    answers(0, 0.5f);
    assert(!hidden());
    answers(0, 1.0f);
    assert(hidden());
    answers(number, 0.95f);                                  // it leans on the wall
    assert(!hidden());
    answers(number, 0.98f, 200);                             // far off the ground is in the way of the last steps
    assert(!hidden());
    answers(number, 0.5f);
    assert(hidden() && spartanport_health_enter());                 // another thread is at it: nobody waits, nothing is changed
    assert(!spartanport_health_enter() && !spartanport_health_ray(to, &asked));
    spartanport_health_leave();
    for (int i = 0; i < 12; ++i) frame();                    // nobody asks any more: an old answer hides nothing
    assert(!(Find(1)->flags & SPARTAN_CREATURE_HIDDEN));

    Stand(1, 8, "gocyclops00", 3, 0, 100, 2.0f);             // the place is used again
    frame();
    assert(!Find(1) || Find(1)->number == (1u << 23 | 8));
    for (int i = 0; i < 4; ++i) frame();
    assert(Find(1) && !std::strcmp(Find(1)->name, "gocyclops00") && Find(1)->size > 1.5f);
    spartanport_health_configure(Image, Strike, 1, 0, 0);              // no names in this build
    Stand(1, 9, "gocyclops00", 3, 0, 100);
    for (int i = 0; i < 4; ++i) frame();
    assert(Find(1) && !Find(1)->name[0]);
    memory.clear();                                          // the level is gone
    frame();
    assert(view.count == 0);
    spartanport_health_view(bytes, 0, Origin, 0, 0, 0.1f, 1);
    spartanport_health_view(bytes, 0, Origin, at, 0, 0.1f, 0); // a scene
    assert(view.count == 0 && !spartanport_health_ray(to, &asked));
}

// The limits as the game has them: an object, its table, a list of ways to a health and what happens there.
static void Limits() {
    alignas(16) float render[0x200 / 4] = {};
    alignas(16) static unsigned char owner[0x40], block[0x200];
    const auto* bytes = reinterpret_cast<const unsigned char*>(render);
    memory.clear();
    Here(creature);
    Here(table);
    Here(owner);
    Here(block);
    std::memset(table, 0xff, sizeof(table));
    const uint64_t at = reinterpret_cast<uint64_t>(table), of = reinterpret_cast<uint64_t>(block);
    const auto sweep = [&] {
        for (int i = 0; i < 6; ++i) spartanport_health_view(bytes, 0, Origin, at, 0, 0.1f, 1);
        return Find(1);
    };
    const auto list = [&](std::initializer_list<float> limits) {
        Put(of + SPARTAN_LIMITS_LIST, int32_t(0x30));
        Put(of + SPARTAN_LIMITS_COUNT, int32_t(limits.size()));
        int i = 0;
        for (const float limit : limits) {
            const uint64_t place = of + SPARTAN_LIMITS_LIST + 0x30 + i * 4, entry = of + 0x100 + i * 8;
            Put(place, int32_t(entry - place));
            Put(entry, limit);
            Put(entry + 4, uint8_t(i++));
        }
    };
    spartanport_health_configure(Image, Strike, 1, 1, 1);
    Stand(1, 20, "gocentaur00", 3, 0, 100);
    assert(sweep() && Find(1)->limit_count == 0);            // it has none
    Put(reinterpret_cast<uint64_t>(creature[1].body) + SPARTAN_BODY_LIMITS, reinterpret_cast<uint64_t>(owner));
    assert(sweep()->limit_count == 0);
    Put(reinterpret_cast<uint64_t>(owner) + SPARTAN_LIMITS_TABLE, of);
    list({20, 79, 79, 0, -5, 100, NAN, INFINITY});
    assert(sweep()->limit_count == 2 && Find(1)->limits[0] == 79 && Find(1)->limits[1] == 20);
    list({50});                                              // it changes while the creature lives
    assert(sweep()->limit_count == 1 && Find(1)->limits[0] == 50);
    list({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    assert(sweep()->limit_count == SPARTAN_LIMITS && Find(1)->limits[0] == 10);
    for (const int32_t count : {0, -1, SPARTAN_LIMITS_MOST + 1, INT32_MAX}) {
        Put(of + SPARTAN_LIMITS_COUNT, count);
        assert(sweep()->limit_count == 0);
    }
    list({50, 40});
    Put(of + SPARTAN_LIMITS_LIST + 0x30, int32_t(0x7ffffff0)); // a way to nowhere: that one is left out
    assert(sweep()->limit_count == 1 && Find(1)->limits[0] == 40);
    Put(of + SPARTAN_LIMITS_LIST, int32_t(-0x7ffffff0));
    assert(sweep()->limit_count == 0);
    list({50});
    spartanport_health_configure(Image, Strike, 1, 1, 0);           // not this build's
    assert(sweep()->limit_count == 0);

    // What the level is made of has health too, and never a bar.
    Stand(2, 20, "gorumbler", 1, 0, 100);
    Stand(3, 20, "goaotitan3", 1, 0, 100);
    Put(reinterpret_cast<uint64_t>(creature[3].body) + SPARTAN_BODY_HEALTH + 4, 10000.0f);
    Stand(4, 20, "gohelios", 1, 0, 100);
    for (const int i : {0, 4}) Put(reinterpret_cast<uint64_t>(creature[4].body) + SPARTAN_BODY_HEALTH + i, 10000.0f);
    assert(sweep() && view.count == 1);
    Put(reinterpret_cast<uint64_t>(creature[4].body) + SPARTAN_BODY_HEALTH, 9000.0f);
    assert(sweep() && view.count == 2 && Find(4) && Find(4)->health == 9000);
    for (const char* thing : {"gologrumbleallpsv", "goscreenshakervisfile", "gopassivetargetfire", "goonyxbreakable", "goentheafirebowtrgt"})
        assert(spartanport_scenery(thing, 100, 320));
    for (const char* enemy : {"", "gocentaur00", "gozeus20", "goposeidonhorse00", "gochimera00"}) assert(!spartanport_scenery(enemy, 100, 1000));
}

static void Names() {
    assert(spartanport_boss("gozeus") == SPARTAN_BOSS_ZEUS && spartanport_boss("gozeus60") == SPARTAN_BOSS_ZEUS);
    assert(spartanport_boss("goposeidonhorse21") == SPARTAN_BOSS_POSEIDON && spartanport_boss("gohercules10") == SPARTAN_BOSS_HERCULES);
    for (const char* other : {"", "go", "gozeu", "gozeusx", "goskorpiusmini", "goskorpiusmini00", "gohadesdoorwall", "zeus", "goarcher00"})
        assert(spartanport_boss(other) == SPARTAN_BOSS_NONE);
}

static void Views() {
    alignas(16) float render[0x200 / 4] = {};
    float* v = render;
    float* p = render + SPARTAN_CAMERA_PROJECTION / 4;
    v[0] = v[5] = v[10] = 1;
    v[12] = -7;                                              // the camera at 7, 0, 0; the last column is not read
    v[3] = v[7] = v[11] = v[15] = NAN;
    p[0] = 0.5f, p[5] = 2, p[10] = p[11] = -1, p[14] = -0.1f;
    const auto* bytes = reinterpret_cast<const unsigned char*>(render);
    const uint64_t kratos_object = Here(object);
    Put(kratos_object + SPARTAN_COMBO_HITS, 12.0f);
    spartanport_health_configure(Image, Strike, 1, 1, 1);
    spartanport_health_view(bytes, kratos_object, Origin, 0, 0, 0.016f, 1);
    assert(views == 1 && view.play == 1 && view.combo == 12);
    const auto up = [](const float* at) { return (at[1] * view.matrix[5] + at[2] * view.matrix[9] + view.matrix[13]) /
                                                 (at[2] * view.matrix[11] + view.matrix[15]); };
    const float above[3] = {7, 1, -4};
    assert(std::fabs(up(above) - 0.5f) < 1e-5f && std::fabs(7 * view.matrix[0] + view.matrix[12]) < 1e-5f);
    p[5] = -2;                                               // a projection that turns the picture over
    spartanport_health_view(bytes, kratos_object, Origin, 0, 0, 0.016f, 0);
    assert(std::fabs(up(above) - 0.5f) < 1e-5f && !view.play);
    for (const float bad : {0.0f, -1.0f, NAN, INFINITY}) {
        Put(kratos_object + SPARTAN_COMBO_HITS, bad);
        spartanport_health_view(bytes, kratos_object, Origin, 0, 0, 0.016f, 1);
        assert(view.combo == 0);
    }
    spartanport_health_view(bytes, 0, Origin, 0, 0, 0.016f, 1);                    // no Kratos
    assert(view.combo == -1);
    spartanport_health_configure(Image, Strike, 0, 0, 0);                 // no counter in this build
    spartanport_health_view(bytes, kratos_object, Origin, 0, 0, 0.016f, 1);
    assert(view.combo == -1);
    const int before = views;
    wanted = 0;
    spartanport_health_view(nullptr, kratos_object, Origin, 0, 0, 0.016f, 1);
    assert(views == before);
    wanted = 1;
}

// What the loader (src/probe.c) has written into the code when it looks for these signatures: the orb
// multiplier's calls and the cheats' jumps, those that are found.
static unsigned Patch(std::vector<unsigned char>& image) {
    unsigned found = 0;
    uint64_t calls[3], at[SPARTAN_CHEAT_HOOK_COUNT];
    if (spartanport_orb_find(image.data(), image.size(), calls) != UINT64_MAX)
        for (const uint64_t call : calls) std::memset(image.data() + call + 1, 0x11, 4);
    for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i)
        at[i] = spartanport_signature_find(image.data(), image.size(), &spartanport_cheat_hooks[i].site);
    for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
        if (at[i] == UINT64_MAX) continue;
        std::memset(image.data() + at[i], 0x90, spartanport_cheat_hooks[i].length);
        image[at[i]] = 0xe9;
        std::memset(image.data() + at[i] + 1, 0x11, 4);
        ++found;
    }
    return found;
}

// The infinite health cheat writes its jump inside the damage routine's signature: that one is looked for
// before the cheats, and still names the place the damage hook finds after them.
static void Order() {
    int bytes[SPARTAN_SIGNATURE_MAX];
    const unsigned n = spartanport_signature_parse(spartanport_hit_frame_site.pattern, bytes);
    std::vector<unsigned char> image(256, 0xcc);
    for (unsigned i = 0; i < n; ++i) image[100 + i] = (unsigned char)bytes[i];
    const auto find = [&](const SpartanSignature& s) { return spartanport_signature_find(image.data(), image.size(), &s); };
    const uint64_t frame = find(spartanport_hit_frame_site);
    assert(frame == 100 + spartanport_hit_frame_site.at && Patch(image) == 1);
    assert(find(spartanport_hit_frame_site) == UINT64_MAX && find(spartanport_actor_site) == frame);
}

static void Reference(const char* path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    std::vector<unsigned char> image{std::istreambuf_iterator<char>(file), {}};
    if (image.size() > 64 && !std::memcmp(image.data(), "\x7f" "ELF", 4)) {
        const std::vector<unsigned char> elf = std::move(image);
        image.clear();
        const auto read64 = [&](size_t at) { uint64_t v; assert(at + 8 <= elf.size()); std::memcpy(&v, elf.data() + at, 8); return v; };
        uint16_t stride, count;
        std::memcpy(&stride, elf.data() + 0x36, 2);
        std::memcpy(&count, elf.data() + 0x38, 2);
        for (unsigned i = 0; i < count; ++i) {
            const size_t at = size_t(read64(0x20)) + i * stride;
            if ((read64(at) & 0xffffffff) != 1) continue;
            const size_t offset = read64(at + 8), address = read64(at + 16), size = read64(at + 32);
            assert(offset <= elf.size() && size <= elf.size() - offset && address + size <= 512u << 20);
            if (image.size() < address + size) image.resize(address + size);
            std::memcpy(image.data() + address, elf.data() + offset, size);
        }
    }
    const auto find = [&](const SpartanSignature& s) { return spartanport_signature_find(image.data(), image.size(), &s); };
    const uint64_t frame = find(spartanport_hit_frame_site), strike = find(spartanport_strike_return_site),
                   entry = find(spartanport_strike_entry_site), combo = find(spartanport_combo_site);
    assert(frame != UINT64_MAX && frame == find(spartanport_actor_site));
    assert(strike != UINT64_MAX && entry < strike && strike - entry < SPARTAN_STRIKE_REACH && combo != UINT64_MAX);
    assert(find(spartanport_creature_name_site) != UINT64_MAX && find(spartanport_target_site) != UINT64_MAX);
    assert(find(spartanport_limits_site) != UINT64_MAX && find(spartanport_limits_loop_site) == find(spartanport_limits_site) + SPARTAN_LIMITS_LOOP);
    assert(Patch(image) == SPARTAN_CHEAT_HOOK_COUNT);
    assert(find(spartanport_actor_site) == frame && find(spartanport_strike_return_site) == strike);
    assert(find(spartanport_strike_entry_site) == entry && find(spartanport_combo_site) == combo);
    assert(find(spartanport_creature_name_site) != UINT64_MAX && find(spartanport_target_site) != UINT64_MAX);
    assert(find(spartanport_limits_site) != UINT64_MAX && find(spartanport_limits_loop_site) == find(spartanport_limits_site) + SPARTAN_LIMITS_LOOP);
    std::printf("health-hook-test: %s: damage %#llx, blow %#llx, combo %#llx\n", path, (unsigned long long)frame,
                (unsigned long long)strike, (unsigned long long)combo);
}

int main(int argc, char** argv) {
    Hits();
    Views();
    Creatures();
    Limits();
    Names();
    Order();
    for (int i = 1; i < argc; ++i) Reference(argv[i]);
    std::puts("health-hook-test: OK");
}
