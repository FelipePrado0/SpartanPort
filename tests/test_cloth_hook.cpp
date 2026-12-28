// The cloth steps above 120 FPS (src/cloth_hook.h), with a stand-in for the game's solver: one hanging
// particle a link holds up by a fixed amount per step, which is what kept the skirt folded.
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <windows.h>
#include "../src/cloth_hook.h"

struct Call { float seconds, last, step, gravity, push; };
static std::vector<Call> calls;
static unsigned char *joints_seen;
constexpr float LINK = 0.0002f;  // what the link gives back in a step: more than gravity's 400 FPS step (0.00006)
extern "C" __attribute__((sysv_abi)) void fake_solver(unsigned char *data, unsigned char *joints, float seconds, float last, float step) {
    float gravity, *push = reinterpret_cast<float *>(data + SPARTAN_CLOTH_PUSH);
    std::memcpy(&gravity, data + SPARTAN_CLOTH_GRAVITY, 4);
    calls.push_back({seconds, last, step, gravity, push[0]});
    joints_seen = joints;
    if (!(seconds > 0)) return;
    float *p = reinterpret_cast<float *>(data + SPARTAN_CLOTH_PARTICLES + 0x38);
    const float moved = (p[1] - p[5]) * 0.96f * (last > 0 ? seconds / last : 1) - 9.8f * gravity * seconds * seconds;
    p[5] = p[1];
    p[1] = std::fmax(p[1] + (moved < -LINK ? moved + LINK : 0), 0.0f);
}

struct Cloth {
    alignas(16) unsigned char object[0x130]{}, model[0x40]{}, joints[256]{}, data[0x1000]{};
    float saved[8 * 4]{};
    Cloth() {
        std::memset(object + SPARTAN_CLOTH_WAITED, 0xff, 4);  // not a number: the game leaves the allocation as it was
        unsigned char *d = data, *m = model, *j = joints;
        std::memcpy(object + SPARTAN_CLOTH_DATA, &d, 8);
        std::memcpy(object + SPARTAN_CLOTH_MODEL, &m, 8);
        std::memcpy(model + SPARTAN_CLOTH_MODEL_JOINTS, &j, 8);
        put(object, SPARTAN_CLOTH_JOINT, 2u);
        put(object, SPARTAN_CLOTH_LAST, 1 / 30.f);
        put(object, SPARTAN_CLOTH_GAME_STEP, 1 / 60.f);
        put(data, SPARTAN_CLOTH_COUNT, 1u);
        put(data, SPARTAN_CLOTH_PARTICLES, 0x38);
        put(data, SPARTAN_CLOTH_GRAVITY, 1.f);
        put(data, SPARTAN_CLOTH_LAG_SIDE, 1.f);
        put(data, SPARTAN_CLOTH_LAG_UP, 1.f);
        for (int i = 0; i < 4; ++i) moved()[i * 5] = 1;
        particle()[1] = particle()[5] = 1;
        calls.clear();
    }
    template <class T> static void put(unsigned char *at, int offset, T value) { std::memcpy(at + offset, &value, sizeof(T)); }
    float get(int offset) const { float v; std::memcpy(&v, object + offset, 4); return v; }
    float *particle() { return reinterpret_cast<float *>(data + SPARTAN_CLOTH_PARTICLES + 0x38); }
    float *moved() { return reinterpret_cast<float *>(data + SPARTAN_CLOTH_MOVED); }
    void run(float seconds, float frame) { spartanport_cloth_run(object, seconds, frame, saved, fake_solver); }
};

int main() {
    // Up to 120 FPS, a frame limit's rounding included: the game's own call and nothing else.
    for (float fps : {30.f, 60.f, 119.9f, 120.f, 120.5f}) {
        Cloth c;
        for (int i = 0; i < 5; ++i) c.run(1 / fps, 1 / fps);
        assert(calls.size() == 5 && calls[0].last == 1 / 30.f && joints_seen == c.joints + 128);
        for (int i = 0; i < 5; ++i) assert(calls[i].seconds == 1 / fps && calls[i].step == 1 / 60.f && calls[i].gravity == 1);
        assert(calls[4].last == 1 / fps && c.get(SPARTAN_CLOTH_LAST) == 1 / fps && c.get(SPARTAN_CLOTH_WAITED) == 0);
        c.run(0, 1 / fps);  // stopped time, as the game keeps it
        assert(calls[5].seconds == 0 && c.get(SPARTAN_CLOTH_LAST) == 0);
    }
    // Slow motion at 60 FPS is the game's too.
    { Cloth c; c.run(1 / 600.f, 1 / 60.f); assert(calls[0].seconds == 1 / 600.f && c.get(SPARTAN_CLOTH_LAST) == 1 / 600.f); }

    // Above it the cloth falls as at 120 FPS, not less with every frame more, and no time is lost.
    {
        Cloth stuck;  // the game alone at 400 FPS: held up by the link
        for (int i = 0; i < 400; ++i) fake_solver(stuck.data, stuck.joints, 1 / 400.f, 1 / 400.f, 1 / 60.f);
        assert(stuck.particle()[1] == 1);
    }
    for (float fps : {130.f, 144.f, 180.f, 226.f, 240.f, 300.f, 400.f, 700.f, 1000.f}) {
        Cloth c;
        float whole = 0;
        int frames = 0;
        for (; frames < fps * 2; ++frames) {
            const float before = c.particle()[1], before_last = c.particle()[5];
            c.run(1 / fps, 1 / fps);
            float gravity, *push = reinterpret_cast<float *>(c.data + SPARTAN_CLOTH_PUSH);
            std::memcpy(&gravity, c.data + SPARTAN_CLOTH_GRAVITY, 4);
            assert(gravity == 1 && push[0] == 0);
            const Call &call = calls.back();
            if (c.get(SPARTAN_CLOTH_WAITED) == 0) {
                assert(call.seconds >= SPARTAN_CLOTH_STEP * 0.999f && call.seconds < SPARTAN_CLOTH_STEP + 1 / fps + 1e-5f);
                assert(call.gravity == 1 && c.get(SPARTAN_CLOTH_LAST) == call.seconds);
                whole += call.seconds;
            } else {  // shown, then put back
                assert(c.particle()[1] == before && c.particle()[5] == before_last && call.gravity > 1);
                if (whole > 0) assert(std::fabs(call.gravity * call.seconds * call.seconds / (call.last * call.last) - 1) < 1e-4f);
            }
        }
        assert(std::fabs(whole + c.get(SPARTAN_CLOTH_WAITED) - frames / fps) < 1e-3f);
        assert(c.particle()[1] == 0);
    }
    // Back under the limit in the middle of a step: the time gathered goes with that frame.
    {
        Cloth c;
        c.run(1 / 400.f, 1 / 400.f);
        assert(calls.back().last == 1 / 30.f && c.get(SPARTAN_CLOTH_LAST) == 1 / 30.f);
        c.run(1 / 100.f, 1 / 100.f);
        assert(std::fabs(calls.back().seconds - (1 / 400.f + 1 / 100.f)) < 1e-7f && c.get(SPARTAN_CLOTH_WAITED) == 0);
        // Stopped time keeps the step under way and the last whole one.
        c.run(1 / 400.f, 1 / 400.f);
        const float last = c.get(SPARTAN_CLOTH_LAST), waited = c.get(SPARTAN_CLOTH_WAITED);
        c.run(0, 1 / 400.f);
        assert(calls.back().seconds == waited && c.get(SPARTAN_CLOTH_LAST) == last && c.get(SPARTAN_CLOTH_WAITED) == waited);
    }
    // The root's movement still reaches the particles on the frames put back: part of it sideways, part
    // upwards, all of it in a teleport.
    {
        Cloth c;
        Cloth::put(c.data, SPARTAN_CLOTH_LAG_SIDE, 0.75f);
        Cloth::put(c.data, SPARTAN_CLOTH_LAG_UP, 0.5f);
        c.moved()[12] = 0.1f; c.moved()[13] = 0.2f; c.moved()[14] = -0.1f;
        c.run(1 / 400.f, 1 / 400.f);
        const float *p = c.particle();
        for (int k = 0; k < 8; k += 4)
            assert(std::fabs(p[k] - 0.025f) < 1e-6f && std::fabs(p[k + 1] - 1.1f) < 1e-6f && std::fabs(p[k + 2] + 0.025f) < 1e-6f);
        c.moved()[12] = 5;
        c.run(1 / 400.f, 1 / 400.f);
        assert(std::fabs(p[0] - 5.025f) < 1e-5f && std::fabs(p[1] - 1.3f) < 1e-5f);
    }
    // More particles than the room for them: the game's own call.
    { Cloth c; Cloth::put(c.data, SPARTAN_CLOTH_COUNT, 1025u); c.run(1 / 400.f, 1 / 400.f); assert(calls[0].seconds == 1 / 400.f && calls[0].gravity == 1); }

    // The stub reaches the function, and both sites are found once in code that has them.
    {
        auto *code = static_cast<unsigned char *>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        assert(code && spartanport_cloth_stub(code, reinterpret_cast<uintptr_t>(fake_solver)) == 14);
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        Cloth c;
        reinterpret_cast<SpartanClothSolver>(code)(c.data, c.joints, 0.5f, 0.25f, 0.125f);
        assert(calls.size() == 1 && calls[0].seconds == 0.5f && calls[0].last == 0.25f && calls[0].step == 0.125f);
        for (const auto &site : {spartanport_cloth_job_site, spartanport_cloth_frame_site}) {
            int pattern[SPARTAN_SIGNATURE_MAX];
            const unsigned size = spartanport_signature_parse(site.pattern, pattern);
            assert(size);
            std::vector<unsigned char> image(512, 0xcc);
            assert(spartanport_signature_find(image.data(), image.size(), &site) == UINT64_MAX);
            for (unsigned i = 0; i < size; ++i) image[100 + i] = pattern[i] < 0 ? 0x11 : static_cast<unsigned char>(pattern[i]);
            assert(spartanport_signature_find(image.data(), image.size(), &site) == 100);
            if (site.pattern == spartanport_cloth_job_site.pattern) assert(image[100 + SPARTAN_CLOTH_JOB_CALL] == 0xe8);
            else assert(image[100 + SPARTAN_CLOTH_FRAME_LEA] == 0x48 && image[100 + SPARTAN_CLOTH_FRAME_LEA + 2] == 0x05);
        }
    }
    puts("cloth hook: ok");
}
