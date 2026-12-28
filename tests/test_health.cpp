// The damage numbers and the combo's total without the game (gpu/shim/spartanport_health.h): the queue between
// the threads, the projection, what a hit becomes, and the total under a clock of the test's.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>
#include "spartanport_health.h"
#include "spartanport_health_names.h"

using namespace SpartanHealth;
static const uint32_t His = SPARTAN_HIT_WEAPON | SPARTAN_HIT_BY_KRATOS;
static SpartanHit Blow(uint64_t body, float before, float after, uint32_t flags = His) {
    return {body, {1, 2, 3}, before, after, 1000, flags};
}
static SpartanHealthView Seen(int combo) {
    SpartanHealthView view{};
    view.play = 1;
    view.combo = combo;
    return view;
}
static bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// A camera at the origin looking down -z, with the game's row vectors.
static void Lens(float* m, float vertical, float shape) {
    std::memset(m, 0, 16 * sizeof(float));
    const float f = 1 / std::tan(vertical / 2);
    m[0] = f / shape;
    m[5] = f;
    m[10] = -1;
    m[11] = -1;
    m[14] = -0.1f;
}

static void Projection() {
    float m[16], x, y;
    for (const float shape : {16.0f / 9, 16.0f / 10, 21.0f / 9, 32.0f / 9}) {
        for (const float vertical : {0.5f, 0.9f, 1.6f}) {
            Lens(m, vertical, shape);
            const float middle[3] = {0, 0, -5}, behind[3] = {0, 0, 5}, beside[3] = {0, 0, 0};
            assert(Project(m, middle, x, y) && Near(x, 0) && Near(y, 0));
            assert(!Project(m, behind, x, y) && !Project(m, beside, x, y));
            const float up = 5 * std::tan(vertical / 2), corner[3] = {up * shape, up, -5}, out[3] = {up * shape * 1.1f, 0, -5};
            assert(Project(m, corner, x, y) && Near(x, 1) && Near(y, 1)); // the picture's corner at any shape and lens
            assert(Project(m, out, x, y) && x > 1);
        }
    }
    const float nowhere[3] = {NAN, 0, -5};
    assert(!Project(m, nowhere, x, y));
}

static void Queue() {
    auto exchange = std::make_unique<Exchange>();
    SpartanHealthView view;
    SpartanHit hit;
    double at;
    uint64_t next = 0;
    assert(!exchange->View(0, view, at) && !exchange->View(1, view, at) && !exchange->Take(~0ull, next, hit));
    exchange->Publish(Seen(1), 10);
    exchange->Push(Blow(1, 10, 5)); // after view 1: view 2 is the first picture that has it
    assert(!exchange->Take(1, next, hit));
    exchange->Publish(Seen(2), 20);
    assert(exchange->Take(2, next, hit) && hit.body == 1 && !exchange->Take(2, next, hit));

    exchange->FlipQueued(3);
    exchange->Publish(Seen(3), 30);
    assert(exchange->Pinned(3) == 2 && exchange->View(2, view, at) && view.combo == 2 && at == 20);
    assert(!exchange->Pinned(4) && !exchange->Pinned(-1) && !exchange->Pinned(Buffers));
    exchange->FlipQueued(-1);
    exchange->FlipQueued(Buffers);
    // Frame generation shows a picture many views late, and its generated frames need the view before it too.
    for (int i = 0; i < Buffers; ++i) exchange->Publish(Seen(0), 35);
    assert(exchange->View(3, view, at) && view.combo == 3 && exchange->View(2, view, at) && view.combo == 2);
    for (int i = 0; i < Views; ++i) exchange->Publish(Seen(0), 40);
    assert(!exchange->View(2, view, at)); // too old: nothing, never another view's

    // Full: the oldest are lost, the newest Hits come in order.
    for (int i = 0; i < Hits * 2 + 5; ++i) exchange->Push(Blow(100 + i, 10, 5));
    exchange->Publish(Seen(0), 50);
    for (int i = 0; i < Hits; ++i) assert(exchange->Take(~0ull, next, hit) && hit.body == uint64_t(100 + Hits + 5 + i));
    assert(!exchange->Take(~0ull, next, hit));

    // Several writers and a reader: every hit read is whole.
    auto shared = std::make_unique<Exchange>();
    std::vector<std::thread> writers;
    for (int w = 1; w <= 4; ++w)
        writers.emplace_back([&, w] {
            for (int i = 1; i <= 20000; ++i) shared->Push(Blow(uint64_t(w), float(w * 1000 + i % 1000), float(w)));
        });
    uint64_t place = 0;
    unsigned read = 0;
    const auto drain = [&] {
        while (shared->Take(~0ull, place, hit)) {
            ++read;
            assert(hit.body >= 1 && hit.body <= 4 && hit.after == float(hit.body) && int(hit.before) / 1000 == int(hit.body));
        }
    };
    for (int i = 0; i < 2000; ++i) drain();
    for (auto& writer : writers) writer.join();
    drain();
    assert(read >= unsigned(Hits) && read <= 80000 && place == 80000);
}

static int Count(const Tracker& t, double now) {
    int n = 0;
    for (int i = 0; i < Tracker::Numbers; ++i) n += Tracker::Alive(t.All()[i], now);
    return n;
}

static void Numbers() {
    Tracker t;
    t.Hit(Blow(1, 100, 60), 0);
    assert(Count(t, 1) == 1 && t.All()[0].amount == 40 && !t.All()[0].strong && t.All()[0].at[1] == 2);
    t.Hit(Blow(1, 60, 60), 1);                                  // nothing lost
    t.Hit(Blow(1, 60, 80), 1);                                  // healed
    t.Hit(Blow(1, 60, 20, SPARTAN_HIT_WEAPON), 1);              // another's weapon
    t.Hit(Blow(1, 60, 20, SPARTAN_HIT_BY_KRATOS), 1);           // not a blow
    t.Hit(Blow(1, 60, 20, His | SPARTAN_HIT_ON_KRATOS), 1);     // on himself
    t.Hit(Blow(1, NAN, 20), 1);
    t.Hit(Blow(1, INFINITY, 20), 1);
    assert(Count(t, 1) == 1);
    t.Hit(Blow(1, 60, -40), 2);                                 // more than was left: what was left
    assert(Count(t, 2) == 2 && t.All()[1].amount == 60 && t.All()[1].strong && t.All()[1].lane != t.All()[0].lane);
    t.Hit(Blow(2, 1000, 750), 3);
    assert(t.All()[2].strong && t.All()[2].lane == 0);          // a quarter of the whole; another enemy, the middle
    assert(!t.AnyNumber(3 + Tracker::NumberMs));
    for (int i = 0; i < 1000; ++i) t.Hit(Blow(3, 10, 5), 5000);
    assert(Count(t, 5000) == Tracker::Numbers);
    t.Clear();
    assert(!t.AnyNumber(5000));
}

static void Combo() {
    Tracker t;
    double now = 0;
    const auto frame = [&](int combo) { t.View(Seen(combo), now += 16); };
    frame(0);
    t.Hit(Blow(1, 100, 90), now);
    frame(0); // the game counts it a frame later
    assert(t.ComboTotal() == 0);
    frame(1);
    assert(t.ComboTotal() == 10 && t.ComboHits() == 1);
    t.Hit(Blow(2, 100, 75), now); // another enemy counts too
    frame(2);
    t.Hit(Blow(2, 75, 90), now);  // a heal takes nothing back
    for (int i = 0; i < 200; ++i) frame(2); // as long as the game's own counter lasts, not the port's clock
    assert(t.ComboTotal() == 35);
    frame(0);
    assert(t.ComboTotal() == 0 && t.ComboHits() == 0);
    now += 1000;
    t.Hit(Blow(1, 90, 85), now);
    frame(1);
    assert(t.ComboTotal() == 5);
    t.Hit(Blow(1, 85, 80), now);
    frame(2);
    t.Hit(Blow(1, 80, 77), now); // a new combo while no picture showed the end of the last one
    frame(1);
    assert(t.ComboTotal() == 3);
    frame(0);
    t.Hit(Blow(1, 77, 70), now); // a hit the game never counts is not left for the next combo
    frame(0);
    now += Tracker::ComboRestMs;
    frame(0);
    frame(1);
    assert(t.ComboTotal() == 0);
    t.Hit(Blow(1, 70, 60), now);
    frame(-1); // not known in this build: no total
    assert(t.ComboTotal() == 0);
}

static void Generated() {
    SpartanHealthView a = Seen(1), b = Seen(2);
    a.matrix[12] = 2;
    b.matrix[12] = 4;
    assert(Near(Between(a, b, 0.5f).matrix[12], 3) && Between(a, b, 0.5f).combo == 2);
    a.play = 0;
    assert(Near(Between(a, b, 0.5f).matrix[12], 4)); // a scene before: no way between the two
}

static SpartanHealthView Creatures(std::initializer_list<SpartanCreature> list) {
    SpartanHealthView view = Seen(0);
    for (const SpartanCreature& creature : list) view.creatures[view.count++] = creature;
    return view;
}
static SpartanCreature One(uint32_t number, float health, const char* name = "goarcher00", uint32_t flags = 0, float away = 5) {
    SpartanCreature one{number, number, flags, {}, health, 100, 0.6f, away, {}, {}, 0};
    std::snprintf(one.name, sizeof(one.name), "%s", name);
    return one;
}
static const Bar* Of(Tracker& tracker, uint32_t number) {
    for (const Bar& bar : tracker.AllBars())
        if (bar.used && bar.creature.number == number) return &bar;
    return nullptr;
}

static void EnemyBars() {
    auto tracker = std::make_unique<Tracker>();
    double now = 1000;
    const auto run = [&](const SpartanHealthView& view, double ms, const BarRules& rules = {}) {
        for (const double end = now + ms; now < end;) tracker->View(view, now += 16, rules);
    };
    run(Creatures({One(1, 100), One(2, 80)}), 1000);
    assert(!tracker->AnyBar() && Of(*tracker, 1) && Of(*tracker, 2)); // nobody was hit yet
    run(Creatures({One(1, 60), One(2, 80)}), 300);
    const Bar* bar = Of(*tracker, 1);
    assert(bar->shown == 1 && Of(*tracker, 2)->shown == 0 && Near(bar->Fraction(), 0.6f) && Near(bar->trail.At(now), 1));
    run(Creatures({One(1, 60), One(2, 80)}), 600);
    assert(Near(bar->trail.At(now), 0.6f));
    run(Creatures({One(1, 70)}), 100);                       // healed: the trail starts over there
    assert(Near(bar->trail.At(now), 0.7f) && bar->shown == 1);
    run(Creatures({One(1, 70)}), 5000);
    assert(!tracker->AnyBar());                              // some seconds after the hit it goes
    run(Creatures({One(1, 50)}), 200);
    SpartanHit last = Blow(1, 50, 0);
    tracker->Hit(last, now);                                 // the last blow, and the next view has it no more
    run(Creatures({}), 200);
    assert(bar->shown == 1 && bar->creature.health == 0 && Near(bar->trail.At(now), 0.7f));
    run(Creatures({}), 1200);
    assert(!tracker->AnyBar());
    run(Creatures({}), 1500);
    assert(!Of(*tracker, 1));

    run(Creatures({One(1, 30)}), 100);                       // the first blow is the last one
    last.before = 30;
    tracker->Hit(last, now);
    run(Creatures({}), 200);
    assert(Of(*tracker, 1)->shown == 1);
    run(Creatures({}), 3000);

    run(Creatures({One(3, 100), One(4, 100, "gozeus00"), One(5, 100, "", SPARTAN_CREATURE_LOCKED), One(6, 100, "", 0, 30),
                   One(7, 100, "", SPARTAN_CREATURE_HIDDEN)}), 400, {.when = BarRules::Always, .reach = 20, .boss_bar = true});
    assert(Of(*tracker, 3)->shown == 1 && Of(*tracker, 4)->shown == 0 && Of(*tracker, 5)->shown == 1 && Of(*tracker, 6)->shown == 0 &&
           Of(*tracker, 7)->shown == 0);
    const auto same = Creatures({One(3, 100), One(4, 100, "gozeus00"), One(5, 100, "", SPARTAN_CREATURE_LOCKED)});
    run(same, 500, {.when = BarRules::Locked});
    assert(Of(*tracker, 3)->shown == 0 && Of(*tracker, 5)->shown == 1);
    run(same, 500, {.when = BarRules::Bosses});
    assert(Of(*tracker, 4)->shown == 1 && Of(*tracker, 5)->shown == 0);
    run(same, 500, {.when = BarRules::Always, .reach = -1});
    assert(!tracker->AnyBar());                              // the bar is at the top
    auto bad = Creatures({One(8, NAN), One(9, 5)});
    bad.creatures[1].most = 0;
    bad.count = 99;                                          // never past the array
    run(bad, 100, {.when = BarRules::Always});
    assert(!Of(*tracker, 8) && !Of(*tracker, 9));
    for (uint32_t i = 100; i < 200; ++i) run(Creatures({One(i, 100)}), 20, {.when = BarRules::Always}); // more than are kept
    assert(Of(*tracker, 199));
    tracker->Clear();
    assert(!tracker->AnyBar());

    // A generated frame has them between the real ones.
    auto a = Creatures({One(1, 100), One(2, 100)}), b = Creatures({One(2, 100), One(3, 100)});
    a.creatures[1].top[0] = 2, b.creatures[0].top[0] = 4, b.creatures[1].top[0] = 9;
    const auto half = Between(a, b, 0.5f);
    assert(half.creatures[0].top[0] == 3 && half.creatures[1].top[0] == 9 && half.count == 2);
}

static void Lag() {
    auto exchange = std::make_unique<Exchange>();
    float pictures[9][16];
    for (int i = 1; i <= 8; ++i) {
        SpartanHealthView view = Seen(0);
        Lens(view.matrix, 0.8f, 16.0f / 9);
        view.matrix[12] = float(i) * 0.1f;
        exchange->Publish(view, i);
        std::memcpy(pictures[i], view.matrix, sizeof(view.matrix));
        pictures[i][10] = 77;                                // another depth
        pictures[i][5] = -pictures[i][5];                    // and up turned over
        pictures[i][0] *= 1.0002f;                           // an upscaler's jitter
    }
    int lag = 99;
    assert(PictureLag(*exchange, 7, pictures[7], lag) && lag == 0);
    assert(PictureLag(*exchange, 7, pictures[5], lag) && lag == 2 && PictureLag(*exchange, 7, pictures[8], lag) && lag == -1);
    float other[16];
    Lens(other, 1.4f, 1.0f);
    assert(!PictureLag(*exchange, 7, other, lag));
    for (int i = 0; i < 8; ++i) exchange->Publish(Seen(0), 9); // nothing moves: nobody can tell
    std::memset(other, 0, sizeof(other));
    assert(!PictureLag(*exchange, 12, other, lag));
}

static void Bosses() {
    auto tracker = std::make_unique<Tracker>();
    double now = 1000;
    const BarRules rules{.boss_bar = true};
    const auto run = [&](const SpartanHealthView& view, double ms, const BarRules& its) {
        for (const double end = now + ms; now < end;) tracker->View(view, now += 16, its);
    };
    const auto main = [](float health) { return One(1, health, "goposeidonhorse00"); };
    const auto horse = [](uint32_t number, float health) { return One(number, health, "goposeidonhorse00"); };
    run(Creatures({One(9, 100)}), 500, rules);
    assert(tracker->Boss().shown == 0);
    const BossBar& boss = tracker->Boss();
    run(Creatures({main(100), horse(2, 100), horse(3, 100), One(9, 100)}), 500, rules);
    assert(boss.shown == 0);                                 // he is there, but nobody fights him
    run(Creatures({main(100), horse(2, 90), horse(3, 100), One(9, 100)}), 1500, rules);
    assert(boss.boss == SPARTAN_BOSS_POSEIDON && boss.shown == 1 && boss.health == 290 && boss.most == 300 && !tracker->AnyBar());
    run(Creatures({main(100), horse(2, 40), horse(3, 100)}), 100, rules);
    assert(boss.health == 240 && Near(boss.trail.At(now), 290.0f / 300));
    tracker->Hit(Blow(2, 40, 0), now);                       // a part dies and goes: it counts as empty
    run(Creatures({main(100), horse(3, 100)}), 3000, rules);
    assert(boss.health == 200 && boss.most == 300 && boss.shown == 1);
    run(Creatures({main(100), horse(4, 100)}), 1500, rules); // another comes for the dead one, and one goes alive
    assert(boss.health == 200 && boss.most == 200 && boss.shown == 1);
    run(Creatures({main(100), horse(4, 100), One(5, 90, "gohelios")}), 500, rules);
    assert(boss.boss == SPARTAN_BOSS_POSEIDON);              // who has the bar keeps it...
    run(Creatures({main(100), horse(4, 100), One(5, 80, "gohelios")}), 500, rules);
    assert(boss.boss == SPARTAN_BOSS_HELIOS && boss.health == 80 && boss.shown == 1); // ...until another is hit
    run(Creatures({One(5, 80, "gohelios")}), 300, rules);
    tracker->Hit(Blow(5, 80, 0), now);
    run(Creatures({}), 1000, rules);
    assert(boss.boss == SPARTAN_BOSS_HELIOS && boss.health == 0 && boss.shown == 1);
    run(Creatures({}), 2000, rules);
    assert(boss.shown == 0 && boss.boss == SPARTAN_BOSS_NONE);

    // Zeus as the game has him: a phase left behind, one that nobody can hurt, and copies that die and come again.
    const auto zeus = [](uint32_t number, float health, const char* name) { return One(number, health, name); };
    run(Creatures({zeus(20, 100, "gozeus20"), zeus(21, 100, "gozeus10")}), 200, rules);
    run(Creatures({zeus(20, 40, "gozeus20"), zeus(21, 100, "gozeus10")}), 500, rules);
    assert(boss.boss == SPARTAN_BOSS_ZEUS && boss.health == 40 && boss.most == 100 && boss.shown == 1);
    for (uint32_t copy = 30; copy < 40; ++copy) {
        run(Creatures({zeus(20, 40, "gozeus20"), zeus(copy, 100, "gozeus30")}), 700, rules);
        run(Creatures({zeus(20, 40, "gozeus20"), zeus(copy, 60, "gozeus30")}), 100, rules);
        assert(boss.object == "gozeus30" && boss.health == 60 && boss.most == 100 && boss.shown == 1);
        tracker->Hit(Blow(copy, 60, 0), now);
        run(Creatures({zeus(20, 40, "gozeus20")}), 100, rules);
        assert(boss.health == 0 && boss.most == 100);
    }
    run(Creatures({zeus(20, 40, "gozeus20")}), 6000, rules);
    assert(boss.object == "gozeus20" && boss.health == 40 && boss.most == 100);
    run(Creatures({}), 3000, rules);

    // The marks: where the joined bar will be when that part gets there.
    auto pair = Creatures({main(100), horse(2, 60)});
    pair.creatures[0].limits[0] = 75, pair.creatures[0].limit_count = 1;
    pair.creatures[1].limits[0] = 90, pair.creatures[1].limits[1] = 40, pair.creatures[1].limit_count = 99; // never past the array
    run(pair, 100, rules);
    pair.creatures[1].health = 50;
    run(pair, 500, rules);
    assert(boss.health == 150 && boss.mark_count == 1 + SPARTAN_LIMITS && Near(boss.marks[0], 125.0f / 200) &&
           Near(boss.marks[1], 190.0f / 200) && Near(boss.marks[2], 140.0f / 200));
    pair.creatures[0].limit_count = pair.creatures[1].limit_count = 0;
    run(pair, 100, rules);
    assert(boss.mark_count == 0);
    run(Creatures({}), 3000, rules);

    run(Creatures({One(6, 90, "gocronos", 0, 900)}), 500, rules); // in the level, far from the fight
    assert(boss.shown == 0);
    run(Creatures({One(6, 100, "gozeus00")}), 500, {});      // off: the small bar's rules have him
    assert(boss.shown == 0);
    run(Creatures({One(6, 50, "gozeus00")}), 500, {});
    assert(boss.shown == 0 && tracker->AnyBar());
    auto many = Creatures({});
    for (uint32_t i = 0; i < 60; ++i) {                      // more parts than are kept, and one that says nothing
        many.count = 1;
        many.creatures[0] = One(100 + i, i ? 10 : NAN, "gozeus00");
        run(many, 16, rules);
    }
    tracker->Clear();
    assert(boss.shown == 0);
}

static void Places() {
    Plate plates[] = {{0, 100, 50, 10}, {20, 105, 50, 10}, {40, 95, 50, 10}, {200, 100, 50, 10}};
    Spread(plates, 2);
    assert(plates[0].up == 0 && plates[3].up == 0);
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < i; ++j) {
            const Plate &a = plates[i], &b = plates[j];
            assert(a.x >= b.x + b.width || b.x >= a.x + a.width || a.y - a.up + a.height < b.y - b.up || b.y - b.up + b.height < a.y - a.up);
        }
    Spread({}, 2);
    const Plate over[] = {{0, 100, 50, 20}, {20, 90, 50, 20, 20}, {30, 0, 50, 10}, {200, 80, 50, 20}};
    assert(Above(over, 25, 100, 10, 40) == 70);  // the second is in the way, the third too far up
    assert(Above(over, 25, 100, 10, 65) == 0);   // one leads to the next
    assert(Above(over, 225, 60, 10, 40) == 60);  // its own bar is under it
    assert(Above({}, 0, 5, 10, 40) == 5);
}

// A language WAD with one text file in it, `lie` more bytes promised than there are.
static std::string Wad(const char* path, const std::string& text, uint32_t lie = 0) {
    std::FILE* file = std::fopen(path, "wb");
    assert(file);
    const auto entry = [&](uint16_t tag, const char* name, uint32_t size) {
        unsigned char head[0x40] = {};
        std::memcpy(head, &tag, 2);
        std::memcpy(head + 4, &size, 4);
        std::strcpy(reinterpret_cast<char*>(head) + 8, name);
        std::fwrite(head, 1, sizeof(head), file);
    };
    entry(0, "EntityCount", 12345); // a count, not a size
    entry(1, "Other", 5);
    std::fwrite("0123456789abcdef", 1, 16, file);
    entry(1, "MSGS_TXT", uint32_t(text.size()) + lie);
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
    std::string read = ReadMessages(path);
    std::remove(path);
    return read;
}

static void NamesOf() {
    const std::string text = "*3*\r\nArcher01\r\nNo\r\n*824*\r\nHERA\r\n\r\nmore\r\n*839T*\r\nZeus\r\n*9399*\r\n32\r\n*9401*\r\nArcher01\r\nAn archer\r\n3\r\n"
                             "*9425*\r\nrabidDog00\r\nHound of \xc3\x81gora\r\n4\r\n*9426*\r\nSatyr00\r\n\r\n3\r\n*9427*\r\nSiren00";
    assert(Wad("health-test.wad", text) == text);
    assert(Wad("health-test.wad", text, 100).empty() && Wad("health-test.wad", text, 0xffffff00u).empty());
    assert(ReadMessages("no such file").empty() && ReadMessages("").empty());
    const GameNames names = ParseNames(text);
    assert(names.kinds.size() == 2);
    const auto is = [&](const char* object, const char* expected) {
        const char* name = GameName(names, object, spartanport_boss(object));
        return expected ? name && !std::strcmp(name, expected) : !name;
    };
    assert(is("goarcher01", "An archer") && is("gorabiddog00", "Hound of \xc3\x81gora") && is("goarcher00", nullptr));
    assert(is("gosatyr00", nullptr) && is("gosiren00", nullptr) && is("", nullptr) && is("go", nullptr) && is("archer01", nullptr));
    assert(is("gozeus10", "Zeus") && is("gohera10", "HERA") && is("goskorpius", nullptr));
    for (const std::string& bad : {std::string{}, std::string("*"), std::string("**"), std::string("*9401*"), std::string("*9401*\nA\n*9402*\nB"),
                                   std::string("*99999999*\nA\nB"), std::string(100000, '*'), std::string(5000, '\n'),
                                   "*9401*\nX\n" + std::string(500, 'a')})
        assert(ParseNames(bad).kinds.empty());
    const auto family = [](const char* object, const char* expected) {
        const char* name = FamilyName(object);
        return expected ? name && !std::strcmp(name, expected) : !name;
    };
    assert(family("goarcher", "Archer") && family("goarcher35", "Archer") && family("gosoulgrunt00", "Soldier") && family("goskorpiusmini", "Scorpion"));
    for (const char* other : {"", "go", "gosoul", "archer00", "goarcherx", "gochest00", "go00", "gosoulsoulgrunt"}) assert(family(other, nullptr));
    assert(!BossName(SPARTAN_BOSS_NONE) && !BossName(SPARTAN_BOSSES) && !std::strcmp(BossName(SPARTAN_BOSS_HEPHAESTUS), "Hephaestus"));
}

int main(int argc, char** argv) {
    Projection();
    Queue();
    Numbers();
    Combo();
    Generated();
    EnemyBars();
    Lag();
    Bosses();
    Places();
    NamesOf();
    for (int i = 1; i < argc; ++i) { // a game's own language files
        const GameNames names = ParseNames(ReadMessages(argv[i]));
        assert(names.kinds.size() > 20 && !names.bosses[SPARTAN_BOSS_ZEUS].empty() && GameName(names, "goharpy00", SPARTAN_BOSS_NONE));
        std::printf("health-test: %s: %zu enemies, %s, %s\n", argv[i], names.kinds.size(), GameName(names, "goharpy00", SPARTAN_BOSS_NONE),
                    names.bosses[SPARTAN_BOSS_POSEIDON].c_str());
    }
    std::puts("health-test: OK");
}
