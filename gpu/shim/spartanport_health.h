// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the damage numbers, the combo's total and the health bars (spartanport_overlay.cpp draws them). The game's
// thread hands over a view per frame and every loss of health (src/runtime_health.c); the present thread
// takes what belongs to the frame it shows. Times are milliseconds of a clock the caller gives.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include "../../src/health_hook.h"

namespace SpartanHealth {

// With frame generation a picture is shown 8 or more views late: one that is gone clears the bars.
inline constexpr int Views = 32, Hits = 64, Buffers = 16;

/// Where a point of the world is in the picture: -1 to 1 to the right and up. False behind the camera.
inline bool Project(const float* m, const float* at, float& right, float& up) {
    const float w = at[0] * m[3] + at[1] * m[7] + at[2] * m[11] + m[15];
    if (!(w > 0.05f)) return false; // also false for NaN
    right = (at[0] * m[0] + at[1] * m[4] + at[2] * m[8] + m[12]) / w;
    up = (at[0] * m[1] + at[1] * m[5] + at[2] * m[9] + m[13]) / w;
    return std::isfinite(right) && std::isfinite(up);
}

/// Between the two threads. Nobody waits for more than a copy: a full queue loses its oldest hits.
class Exchange {
public:
    void Publish(const SpartanHealthView& view, double now) {
        std::scoped_lock lock{mutex};
        ++serial;
        views[serial % Views] = {view, serial, now};
    }
    void Push(const SpartanHit& hit) {
        std::scoped_lock lock{mutex};
        hits[hit_count++ % Hits] = {hit, serial};
    }
    /// The game asked for its buffer to be shown: what it drew there was drawn with the newest view.
    void FlipQueued(int buffer) {
        std::scoped_lock lock{mutex};
        if (buffer >= 0 && buffer < Buffers) pinned[buffer] = serial;
    }
    uint64_t Pinned(int buffer) {
        std::scoped_lock lock{mutex};
        return buffer >= 0 && buffer < Buffers ? pinned[buffer] : 0;
    }
    /// False when the view was never there or is too old to be kept.
    bool View(uint64_t wanted, SpartanHealthView& out, double& at) {
        std::scoped_lock lock{mutex};
        const auto& kept = views[wanted % Views];
        if (!wanted || kept.serial != wanted) return false;
        out = kept.view;
        at = kept.at;
        return true;
    }
    /// The next hit that the view `shown` already has; `next` is the reader's place. False: no more.
    bool Take(uint64_t shown, uint64_t& next, SpartanHit& out) {
        std::scoped_lock lock{mutex};
        if (hit_count > Hits) next = std::max(next, hit_count - Hits);
        if (next >= hit_count || hits[next % Hits].serial >= shown) return false;
        out = hits[next++ % Hits].hit;
        return true;
    }

private:
    struct KeptView {
        SpartanHealthView view{};
        uint64_t serial = 0;
        double at = 0;
    };
    struct KeptHit {
        SpartanHit hit{};
        uint64_t serial = 0; ///< the newest view when it landed: the next one shows it
    };
    std::mutex mutex;
    KeptView views[Views];
    KeptHit hits[Hits];
    uint64_t serial = 0, hit_count = 0, pinned[Buffers]{};
};
/// The log's: which of the views kept a picture was drawn with, from its shaders' own view times projection.
/// How many views newer the one it was pinned to is; false when none stands out from the others.
inline bool PictureLag(Exchange& exchange, uint64_t pinned, const float* seen, int& lag) {
    SpartanHealthView view;
    double at;
    float best = 1e9f, second = 1e9f, size = 0;
    uint64_t match = 0;
    for (int i = 0; i < 16; ++i) size += std::abs(seen[i]);
    for (uint64_t serial = pinned > 5 ? pinned - 5 : 1; serial <= pinned + 2; ++serial) {
        if (!exchange.View(serial, view, at)) continue;
        float off = 0;
        for (int i = 0; i < 16; ++i) { // the depth's column is the projection's affair, up may be turned over
            if (i % 4 == 2) continue;
            off += i % 4 == 1 ? std::abs(std::abs(view.matrix[i]) - std::abs(seen[i])) : std::abs(view.matrix[i] - seen[i]);
        }
        if (off < best) second = best, best = off, match = serial;
        else second = std::min(second, off);
    }
    if (!match || !(best < size * 0.01f) || second < best * 3 + size * 1e-5f) return false;
    lag = int(int64_t(pinned) - int64_t(match));
    return true;
}
Exchange& Shared();
bool Logging();                                              ///< SPARTAN_HEALTH_LOG (src/runtime_health.c)
void LogPicture(const float* view_projection);               ///< the GPU thread, once a scene
void LogFlip(uint64_t pinned);                               ///< the same thread, once a frame
double Now();  ///< the clock of the views Shared() keeps
std::string NameOf(const char* object, int boss); ///< in the game's words; empty: it has none
bool Wanted(); ///< something of this is on: without it nothing is read, told or drawn

/// What a presented frame was drawn with (Vulkan::Frame): a real one its view; a generated one lies `share`
/// of the way from the view `before` to it.
struct FrameView {
    uint64_t view = 0, before = 0;
    float share = 1;
};

/// A generated frame lies between two real ones: so do its camera and who is in it.
inline SpartanHealthView Between(const SpartanHealthView& before, const SpartanHealthView& after, float share) {
    SpartanHealthView out = after;
    if (!before.play) return out;
    for (int i = 0; i < 16; ++i) out.matrix[i] = before.matrix[i] + (after.matrix[i] - before.matrix[i]) * share;
    for (SpartanCreature& creature : std::span(out.creatures, size_t(std::clamp(out.count, 0, int(SPARTAN_CREATURES))))) {
        for (const SpartanCreature& was : std::span(before.creatures, size_t(std::clamp(before.count, 0, int(SPARTAN_CREATURES))))) {
            if (was.number != creature.number) continue;
            for (int i = 0; i < 3; ++i) creature.top[i] = was.top[i] + (creature.top[i] - was.top[i]) * share;
        }
    }
    return out;
}

/// A number jumping out of somebody.
struct Number {
    float at[3]{};
    float amount = 0;
    int lane = 0;       ///< -1 to 1: the side it leaves to, so quick hits do not cover one another
    bool strong = false; ///< the last blow, or a quarter of the whole health
    uint64_t body = 0;
    double born = -1e9;
};

/// The part of a bar in another colour: from where it was before the last hit, held, then drained to the health now.
struct Trail {
    static constexpr double HoldMs = 350, DrainMs = 450;
    float from = 0, to = 0;
    double hit = -1e9;
    void Set(float fraction) { from = to = fraction; }
    void Hit(float fraction, double now) {
        from = std::max(At(now), fraction); // hit again while it drains: it goes on from where it is
        to = fraction;
        hit = now;
    }
    float At(double now) const {
        return from + (to - from) * float(std::clamp((now - hit - HoldMs) / DrainMs, 0.0, 1.0));
    }
};

/// Which enemies get a bar (the settings enemy_bar_when, enemy_bar_distance and boss_health_bar).
struct BarRules {
    enum { Always = 0, AfterHit, Locked, Bosses };
    int when = AfterHit;
    float reach = 1e9f;
    bool boss_bar = false; ///< the bosses have their own
};

/// A bar's place on the screen; `up` is how far it has to go so that none covers another, `side` how much its
/// name stands out on each side.
struct Plate {
    float x = 0, y = 0, width = 0, height = 0, up = 0, side = 0;
};

/// The bar over an enemy. `creature` is as the last view had it.
struct Bar {
    static constexpr double FadeInMs = 150, FadeOutMs = 300, AfterHitMs = 4000, DeadMs = Trail::HoldMs + Trail::DrainMs;
    SpartanCreature creature{};
    int boss = SPARTAN_BOSS_NONE;
    Trail trail;
    float shown = 0;     ///< 0 to 1: how far it has faded in
    std::string name;    ///< the drawing's, for its language
    int name_language = -1;
    float raised = 0;    ///< pixels, eased by the drawing: up from another bar
    Plate drawn;         ///< where it is on the screen, none if off it: numbers leave from over it
    double hit = -1e9, seen = -1e9, moved = -1e9;
    bool used = false;
    float Fraction() const {
        return creature.most > 0 ? std::clamp(creature.health / creature.most, 0.0f, 1.0f) : 0.0f;
    }
    bool Wanted(const BarRules& rules, double now) const {
        const bool dead = creature.health <= 0; // the last blow drains before it goes, the body gone or not
        if (dead ? now - hit >= DeadMs : seen < moved) return false;
        if (creature.flags & SPARTAN_CREATURE_HIDDEN || creature.away > rules.reach) return false;
        if (boss != SPARTAN_BOSS_NONE && rules.boss_bar) return false;
        switch (rules.when) {
        case BarRules::Always: return true;
        case BarRules::Locked: return creature.flags & SPARTAN_CREATURE_LOCKED;
        case BarRules::Bosses: return boss != SPARTAN_BOSS_NONE;
        default: return now - hit < AfterHitMs;
        }
    }
};

/// The bar of a boss: the object of his that is fought, and all of the same name as one. Several names of one boss
/// are there at once (his phases, his copies), some of which nobody can hurt.
class BossBar {
public:
    static constexpr double LeaveMs = 2000, GoneMs = 500, HoldHitMs = 5000;
    static constexpr float Reach = 60;
    int boss = SPARTAN_BOSS_NONE;
    std::string object; ///< the name of one of his parts, for the log and the game's words
    float health = 0, most = 0, shown = 0;
    Trail trail;
    static constexpr int Marks = 16;
    float marks[Marks]{}; ///< where the bar will be when something happens to him, 0 to 1
    int mark_count = 0;
    float Fraction() const { return most > 0 ? std::clamp(health / most, 0.0f, 1.0f) : 0.0f; }

    void Dead(uint64_t body, double now) {
        for (Part& part : parts)
            if (part.used && part.creature.body == body && part.creature.health > 0) part.creature.health = 0, part.hit = now;
    }
    void View(std::span<const SpartanCreature> told, double now, bool on) {
        for (const SpartanCreature& creature : told) {
            const int its = spartanport_boss(creature.name);
            if (its == SPARTAN_BOSS_NONE || !(creature.most > 0) || !std::isfinite(creature.most) || !std::isfinite(creature.health)) continue;
            Part* part = nullptr;
            for (Part& other : parts)
                if (other.used && other.creature.number == creature.number) part = &other;
            for (Part& other : parts)
                if (!part && !other.used) part = &(other = {});
            if (!part) continue;
            if (!part->used) part->since = now;
            if (part->used && creature.health < part->creature.health) part->hit = now;
            part->used = true;
            part->boss = its;
            part->creature = creature;
            part->seen = now;
        }
        for (Part& part : parts) // a dead one that another came for is not a part any more
            if (part.used && part.creature.health <= 0 && now - part.seen > GoneMs &&
                std::any_of(parts, std::end(parts), [&](const Part& other) {
                    return other.used && other.since > part.seen && !std::strcmp(other.creature.name, part.creature.name);
                }))
                part = {};
        // Who it is about: who was hit last, or else who already has the bar, or the nearest one in reach.
        const Part* next = nullptr;
        double hit = -1e9;
        float away = 1e9f;
        bool stays = false, drains = false; // the last blow is seen before another has the bar
        for (Part& part : parts) {
            if (!part.used) continue;
            const bool here = part.seen == now;
            // Gone alive: another object took his place (a phase). Dead, it counts as empty while others stay.
            if (!here && part.creature.health > 0 && now - part.seen > GoneMs) { part = {}; continue; }
            drains |= Fought(part) && part.creature.health <= 0 && now - part.hit < Bar::DeadMs;
            if (part.creature.health <= 0 || (!here && !Fought(part))) continue;
            stays |= Fought(part);
            if (!Fought(part) && part.creature.health >= part.creature.most) continue; // nobody fights him yet
            const bool close = part.creature.away < Reach + part.creature.size * 4;
            const double last = now - part.hit < HoldHitMs ? part.hit : -1e9;
            if (last > hit || (last == hit && close && part.creature.away < away)) {
                hit = last;
                away = close ? part.creature.away : away;
                next = &part;
            }
        }
        if (next || stays) last_seen = now;
        if (next && !drains && !(stays && hit < 0) && !Fought(*next)) {
            if (next->boss != boss) shown = 0;
            boss = next->boss;
            object = next->creature.name;
            most = 0;
        }
        const bool fight = boss != SPARTAN_BOSS_NONE && now - last_seen < LeaveMs;
        if (fight) {
            float sum = 0, whole = 0;
            for (const Part& part : parts) {
                if (!part.used || !Fought(part)) continue;
                sum += std::max(part.creature.health, 0.0f);
                whole += part.creature.most;
            }
            if (whole > 0) {
                const bool same = whole == most;
                const float before = health;
                health = sum;
                most = whole;
                mark_count = 0;
                for (const Part& part : parts) {
                    if (!part.used || !Fought(part) || !(part.creature.health > 0)) continue;
                    for (int i = 0; i < std::clamp(part.creature.limit_count, 0, int(SPARTAN_LIMITS)) && mark_count < Marks; ++i)
                        marks[mark_count++] = std::clamp((sum - part.creature.health + part.creature.limits[i]) / whole, 0.0f, 1.0f);
                }
                if (!same || sum > before) trail.Set(Fraction());
                else if (sum < before) trail.Hit(Fraction(), now);
            }
        }
        const double step = std::clamp(now - moved, 0.0, 100.0);
        moved = now;
        shown = std::clamp(shown + float(on && fight && most > 0 ? step / Bar::FadeInMs : -step / Bar::FadeOutMs), 0.0f, 1.0f);
        if (!fight && shown <= 0) *this = {};
    }

private:
    struct Part {
        SpartanCreature creature{};
        int boss = SPARTAN_BOSS_NONE;
        bool used = false;
        double seen = -1e9, hit = -1e9, since = -1e9;
    };
    bool Fought(const Part& part) const { return part.boss == boss && object == part.creature.name; }
    Part parts[24];
    double last_seen = -1e9, moved = -1e9;
};

/// The first ones stay where they are, the others go over them.
inline void Spread(std::span<Plate> plates, float gap) {
    for (size_t i = 0; i < plates.size(); ++i) {
        for (size_t tries = 0; tries <= i; ++tries) {
            bool moved = false;
            for (size_t j = 0; j < i; ++j) {
                const Plate &a = plates[j], &b = plates[i];
                const float top = a.y - a.up, mine = b.y - b.up;
                if (b.x - b.side >= a.x + a.width + a.side || a.x - a.side >= b.x + b.width + b.side || mine >= top + a.height + gap || top >= mine + b.height + gap) continue;
                plates[i].up = b.y - (top - b.height - gap);
                moved = true;
            }
            if (!moved) break;
        }
    }
}

/// Where a number that rises `reach` from `y` starts so that it covers no bar or name: over all in its way.
inline float Above(std::span<const Plate> plates, float x, float y, float side, float reach) {
    for (size_t tries = 0; tries < plates.size(); ++tries) {
        const float before = y;
        for (const Plate& plate : plates) {
            const float top = plate.y - plate.up;
            if (std::abs(x - plate.x - plate.width * 0.5f) < plate.width * 0.5f + plate.side + side && top < y && top + plate.height > y - reach) y = top;
        }
        if (y == before) break;
    }
    return y;
}

/// What is on the screen, moved on by the hits and views in the order the game had them.
class Tracker {
public:
    static constexpr double NumberMs = 900, ComboRestMs = 600;
    static constexpr int Numbers = 32, Bars = 32;

    /// Kratos's own weapon hits only: what else takes health says nothing about his blow.
    void Hit(const SpartanHit& hit, double now) {
        constexpr uint32_t his = SPARTAN_HIT_WEAPON | SPARTAN_HIT_BY_KRATOS;
        const float amount = hit.before - std::max(hit.after, 0.0f);
        if (hit.after <= 0) boss_bar.Dead(hit.body, now);
        for (Bar& bar : bars) // a dead one can be gone from the next view already
            if (bar.used && bar.creature.body == hit.body && hit.after <= 0) Hurt(bar, 0, now);
        if ((hit.flags & his) != his || hit.flags & SPARTAN_HIT_ON_KRATOS || !(amount > 0) || !std::isfinite(amount)) return;
        Number& number = numbers[next++ % Numbers];
        const Number* last = nullptr;
        for (const Number& other : numbers)
            if (other.body == hit.body && now - other.born < NumberMs && (!last || other.born > last->born)) last = &other;
        const int lane = !last ? 0 : last->lane == 0 ? 1 : last->lane == 1 ? -1 : 0;
        number = {{hit.at[0], hit.at[1], hit.at[2]}, amount, lane,
                  hit.after <= 0 || amount >= hit.most * 0.25f, hit.body, now};
        combo_added += amount;
        combo_last = now;
    }
    /// After the hits that came before it.
    void View(const SpartanHealthView& view, double now, const BarRules& rules = {}) {
        ViewBars(view, now, rules);
        const bool over = view.combo < combo_hits;
        if (view.combo < 0 || over) combo_total = 0; // unknown; run out, or another one began meanwhile
        combo_total += combo_added;
        combo_added = 0;
        combo_hits = std::max(view.combo, 0);
        if (combo_hits == 0 && now - combo_last > ComboRestMs) combo_total = 0;
    }
    /// A scene or a pause.
    void Clear() {
        for (Number& number : numbers) number.born = -1e9;
        combo_total = combo_added = 0;
        combo_hits = 0;
        for (Bar& bar : bars) bar = {};
        boss_bar = {};
    }
    const BossBar& Boss() const { return boss_bar; }

    std::span<Bar> AllBars() { return bars; }
    bool AnyBar() const {
        return std::any_of(bars, bars + Bars, [](const Bar& bar) { return bar.shown > 0; });
    }
    const Number* All() const { return numbers; }
    static bool Alive(const Number& number, double now) { return now - number.born < NumberMs; }
    bool AnyNumber(double now) const {
        return std::any_of(numbers, numbers + Numbers, [&](const Number& n) { return Alive(n, now); });
    }
    int ComboHits() const { return combo_hits; }
    float ComboTotal() const { return combo_hits > 0 ? combo_total : 0; }
    double ComboLast() const { return combo_last; }

private:
    static void Hurt(Bar& bar, float health, double now) {
        if (health < bar.creature.health) {
            bar.creature.health = health;
            bar.trail.Hit(bar.Fraction(), now);
            bar.hit = now;
        } else if (health > bar.creature.health) {
            bar.creature.health = health;
            bar.trail.Set(bar.Fraction());
        }
    }
    void ViewBars(const SpartanHealthView& view, double now, const BarRules& rules) {
        const std::span told(view.creatures, size_t(std::clamp(view.count, 0, int(SPARTAN_CREATURES))));
        for (const SpartanCreature& creature : told) {
            if (!(creature.most > 0) || !std::isfinite(creature.health) || !std::isfinite(creature.most)) continue;
            Bar *its = nullptr, *spare = nullptr;
            for (Bar& bar : bars) {
                if (bar.used && bar.creature.number == creature.number) its = &bar;
                else if (!spare || (spare->used && (!bar.used || bar.seen < spare->seen))) spare = &bar;
            }
            if (!its) {
                its = spare;
                *its = {};
                its->used = true;
                its->creature = creature;
                its->boss = spartanport_boss(creature.name);
                its->trail.Set(its->Fraction());
            }
            Hurt(*its, creature.health, now);
            its->creature = creature;
            its->seen = now;
        }
        boss_bar.View(told, now, rules.boss_bar);
        for (Bar& bar : bars) {
            if (!bar.used) continue;
            const double step = std::clamp(now - bar.moved, 0.0, 100.0);
            bar.moved = now;
            bar.shown = bar.Wanted(rules, now) ? std::min(1.0f, bar.shown + float(step / Bar::FadeInMs))
                                               : std::max(0.0f, bar.shown - float(step / Bar::FadeOutMs));
            if (now - bar.seen > 1000 && bar.shown <= 0) bar = {};
        }
    }
    Bar bars[Bars];
    BossBar boss_bar;
    Number numbers[Numbers];
    unsigned next = 0;
    float combo_total = 0, combo_added = 0;
    int combo_hits = 0;
    double combo_last = -1e9;
};
} // namespace SpartanHealth
