// Damage and green/blue/gold orb multipliers (src/damage_hook.h, src/orb_hook.h).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#include "../src/damage_hook.h"
#include "../src/orb_hook.h"
#include "../src/fov_hook.h"
#include "../src/hud_hook.h"
#include "spartanport_settings.h"

extern "C" uintptr_t spartanport_fov_world();
extern "C" void spartanport_fov_status(int ready, float shape);
extern "C" uintptr_t spartanport_hud_camera();
extern "C" void spartanportgpu_hud_blocked(int blocked);
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

static unsigned char* Executable() {
#ifdef _WIN32
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    auto* code = static_cast<unsigned char*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(code != MAP_FAILED);
#endif
    assert(code);
    return code;
}

static void Seal(unsigned char* code) {
#ifdef _WIN32
    DWORD previous;
    assert(VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &previous));
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
#else
    assert(!mprotect(code, 4096, PROT_READ | PROT_EXEC));
#endif
}

static uintptr_t Address(const void* p) {
    return reinterpret_cast<uintptr_t>(p);
}

// Runs the damage stub as the game's routine entry would: rdi the actor, xmm0 the damage, rbp the
// routine's frame. Returns the damage the routine goes on with (xmm0) and checks the replayed
// instructions stored it in the frame and set r13.
static float Damage(bool player, float damage, float taken, float dealt) {
    unsigned char* code = Executable();
    const unsigned char entry[] = {0x55, 0x41,0x55, 0x48,0x89,0xf5, 0xff,0x25,0,0,0,0};
    std::memcpy(code, entry, sizeof(entry));
    const uintptr_t stub = Address(code + 64), exit = Address(code + 512);
    std::memcpy(code + sizeof(entry), &stub, 8);
    assert(spartanport_damage_build_stub(code + 64, Address(&taken), Address(&dealt), exit) < 448);
    const unsigned char leave[] = {0x4c,0x89,0x2a, 0x41,0x5d, 0x5d, 0xc3};  // mov [rdx], r13
    std::memcpy(code + 512, leave, sizeof(leave));
    Seal(code);
    std::vector<unsigned char> actor(0x400);
    actor[0x298] = player ? 0 : 1;
    float frame[32]{};
    float* top = frame + 32;
    void* r13 = nullptr;
    const float result = reinterpret_cast<float(__attribute__((sysv_abi))*)(void*, void*, void**, float)>(code)(
        actor.data(), top, &r13, damage);
    float stored;
    std::memcpy(&stored, reinterpret_cast<unsigned char*>(top) - 0x60, 4);
    assert(r13 == actor.data());
    assert(std::memcmp(&stored, &result, 4) == 0);
    return result;
}

struct Amounts {
    float health, magic, rage;
};

// Runs the pickup stub with the routine's arguments; the resume point stores them and undoes
// the prologue the stub replayed.
static Amounts Pickup(Amounts in, float green, float blue, float gold) {
    unsigned char* code = Executable();
    assert(spartanport_orb_pickup_build_stub(code, Address(&green), Address(&blue), Address(&gold),
                                      Address(code + 512)) < 512);
    const unsigned char leave[] = {0xc5,0xfa,0x11,0x07, 0xc5,0xfa,0x11,0x4f,0x04, 0xc5,0xfa,0x11,0x57,0x08,
                                   0x48,0x83,0xc4,0x18, 0x5b, 0x5d, 0xc3};
    std::memcpy(code + 512, leave, sizeof(leave));
    Seal(code);
    Amounts out{};
    reinterpret_cast<void(__attribute__((sysv_abi))*)(Amounts*, float, float, float)>(code)(
        &out, in.health, in.magic, in.rage);
    return out;
}

// Runs the field of view stub as the projection code would: xmm0 the sine, [rbp-0xd4] the cosine.
// Returns the tangent the code goes on with.
static float Tangent(float sine, float cosine, float factor) {
    unsigned char* code = Executable();
    const unsigned char entry[] = {0x55, 0x48,0x89,0xfd, 0xff,0x25,0,0,0,0};  // push rbp; mov rbp, rdi
    std::memcpy(code, entry, sizeof(entry));
    const uintptr_t stub = Address(code + 64), exit = Address(code + 512);
    std::memcpy(code + sizeof(entry), &stub, 8);
    assert(spartanport_fov_build_stub(code + 64, Address(&factor), exit) < 448);
    const unsigned char leave[] = {0x5d, 0xc3};
    std::memcpy(code + 512, leave, sizeof(leave));
    Seal(code);
    float frame[64]{};
    float* top = frame + 64;
    std::memcpy(reinterpret_cast<unsigned char*>(top) - 0xd4, &cosine, 4);
    return reinterpret_cast<float(__attribute__((sysv_abi))*)(void*, float)>(code)(top, sine);
}

// Runs the F7 stub as the projection code would: rbx the view, rcx the 2D camera with its width bits
// at +0xd8, xmm1 the width as loaded (a wide patch's cave scales it). Returns the width the code goes
// on with and checks the replayed lea instructions (rsi, rax).
static float HudWidth(uint32_t bits, uint32_t hide, float width, uint32_t* hits, uint32_t mark = SPARTAN_HUD_MARK) {
    unsigned char* code = Executable();
    const unsigned char entry[] = {0x53, 0x48,0x89,0xfb, 0x48,0x89,0xf1, 0xc5,0xf8,0x28,0xc8,
                                   0xff,0x25,0,0,0,0};  // push rbx; rbx, rcx; xmm1 = width
    std::memcpy(code, entry, sizeof(entry));
    const uintptr_t stub = Address(code + 64), exit = Address(code + 512);
    std::memcpy(code + sizeof(entry), &stub, 8);
    std::atomic<uint32_t> flag[2]{hide, 0};
    const uintptr_t table = 0x123456789abcull;
    assert(spartanport_hud_build_stub(code + 64, Address(flag), table, exit, mark) < 448);
    const unsigned char leave[] = {0xc5,0xf8,0x28,0xc1, 0x48,0x89,0x33, 0x48,0x89,0x43,0x08, 0x5b, 0xc3};
    std::memcpy(code + 512, leave, sizeof(leave));
    Seal(code);
    std::vector<unsigned char> camera(0x100), view(0x100);
    std::memcpy(camera.data() + 0xd8, &bits, 4);
    const float result = reinterpret_cast<float(__attribute__((sysv_abi))*)(void*, void*, float)>(code)(
        view.data(), camera.data(), width);
    uintptr_t rsi, rax;
    std::memcpy(&rsi, view.data(), 8);
    std::memcpy(&rax, view.data() + 8, 8);
    assert(rsi == Address(view.data() + 0xc0) && rax == table);
    *hits = flag[1];
    return result;
}

static std::string Read(const char* path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

int main(int argc, char** argv) {
    assert(spartanport_damage_signature_match(spartanport_damage_original, SPARTAN_DAMAGE_HOOK_LENGTH));
    assert(!spartanport_damage_signature_match(spartanport_damage_original, SPARTAN_DAMAGE_HOOK_LENGTH - 1));
    assert(spartanport_orb_pickup_signature_match(spartanport_orb_pickup_original, SPARTAN_ORB_PICKUP_LENGTH));
    if (argc > 1) {
        std::ifstream file(argv[1], std::ios::binary);
        std::vector<unsigned char> image((std::istreambuf_iterator<char>(file)), {});
        assert(image.size() > 0x4000 + SPARTAN_ORB_PICKUP_OFFSET + SPARTAN_ORB_PICKUP_LENGTH);
        assert(spartanport_damage_signature_match(image.data() + 0x4000 + SPARTAN_DAMAGE_HOOK_OFFSET, SPARTAN_DAMAGE_HOOK_LENGTH));
        assert(spartanport_orb_pickup_signature_match(image.data() + 0x4000 + SPARTAN_ORB_PICKUP_OFFSET, SPARTAN_ORB_PICKUP_LENGTH));
    }

    assert(Damage(true, 10, 2, 5) == 20);       // player: taken
    assert(Damage(false, 10, 2, 5) == 50);      // enemy: dealt, before the health thresholds
    assert(Damage(false, 10, 0.5f, 0.1f) == 1);
    assert(Damage(true, -10, 2, 5) == -10);     // healing stays
    assert(Damage(false, 0, 2, 5) == 0);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float left = Damage(false, nan, 2, 5);
    assert(left != left);

    Amounts a = Pickup({10, 20, 30}, 2, 3, 0.5f);
    assert(a.health == 20 && a.magic == 60 && a.rage == 15);
    a = Pickup({0, -5, 4}, 2, 3, 100);
    assert(a.health == 0 && a.magic == -5 && a.rage == 400);

    // Field of view (src/fov_hook.h): the replayed division, then the live factor.
    assert(spartanport_fov_signature_match(spartanport_fov_original, SPARTAN_FOV_HOOK_LENGTH));
    assert(Tangent(3, 4, 1) == 0.75f);
    assert(Tangent(3, 4, 2) == 1.5f);
    assert(Tangent(1, 2, 0.5f) == 0.25f);
    // k of the shape, from the aspect the resolution patches write (their K constant: the same
    // float the caves of the HUD's cameras multiply by, so 100% looks as before).
    const struct { uint32_t aspect, k; } shapes[] = {
        {0x4017b426, 0x3faaaaab},  // 2560x1080, 5120x2160
        {0x4018e38e, 0x3fac0000},  // 3440x1440
        {0x4019999a, 0x3faccccd},  // 3840x1600
        {0x40638e39, 0x40000000},  // 5120x1440
        {0x40aaaaab, 0x40400000},  // 11520x2160
    };
    for (const auto& s : shapes) {
        float aspect, k;
        std::memcpy(&aspect, &s.aspect, 4);
        std::memcpy(&k, &s.k, 4);
        assert(std::fabs(spartanport_fov_shape(aspect) - k) <= k * 1e-6f);
    }
    for (const float taller : {16.0f / 9.0f, 1.6f, 4.0f / 3.0f, 9.0f / 16.0f, 0.0f, -2.0f, 100.0f, nan})
        assert(spartanport_fov_shape(taller) == 1.0f);

    // F7 (src/hud_hook.h): only the combat HUD's camera, only while hidden, collapses.
    {
        const unsigned char site[] = {0x48,0x8d,0xb3,0xc0,0x00,0x00,0x00, 0x48,0x8d,0x05,0x1f,0xc1,0x8a,0x01,
                                      0xc5,0xf2,0x5e,0x10, 0xc5,0xfa,0x10,0x9b,0x80,0x02,0x00,0x00};
        assert(spartanport_hud_signature_match(site, sizeof(site)));
        assert(spartanport_hud_table(site) == Address(site) + 14 + 0x18ac11f);
        // The launcher marks the combat camera's 32.0 one unit up (SPARTAN_HUD_MARK); the others keep 32.0.
        static_assert(SPARTAN_HUD_MARK == 0x42000001u);
        uint32_t hits = 0;
        assert(HudWidth(SPARTAN_HUD_MARK, 1, 32.0f, &hits) >= 1e29f && hits == 1);
        assert(HudWidth(SPARTAN_HUD_MARK, 1, 43.0f, &hits) >= 1e29f && hits == 1);  // a wide cave's scale
        assert(HudWidth(SPARTAN_HUD_MARK, 0, 32.0f, &hits) == 32.0f && hits == 0);
        for (const uint32_t other : {0x42000000u, 0x42000002u, 0x41ffffffu, 0u}) {
            assert(HudWidth(other, 1, 43.0f, &hits) == 43.0f && hits == 0);
        }
        // A HUD scale resizes the camera (150%: 32 / 1.5, one unit up); the launcher passes those bits
        // (--hud-mark) and only they collapse.
        uint32_t scaled;
        const float width = 32.0f / 1.5f;
        std::memcpy(&scaled, &width, 4);
        ++scaled;
        assert(HudWidth(scaled, 1, 28.0f, &hits, scaled) >= 1e29f && hits == 1);
        assert(HudWidth(SPARTAN_HUD_MARK, 1, 32.0f, &hits, scaled) == 32.0f && hits == 0);
        assert(HudWidth(scaled, 1, 28.0f, &hits) == 28.0f && hits == 0);
        assert(spartanport_hud_mark_parse("0x41aaaaac") == 0x41aaaaacu);
        assert(spartanport_hud_mark_parse(nullptr) == SPARTAN_HUD_MARK);
        assert(spartanport_hud_mark_parse("") == SPARTAN_HUD_MARK);
        assert(spartanport_hud_mark_parse("wide") == SPARTAN_HUD_MARK);
        assert(spartanport_hud_mark_parse("0x0") == SPARTAN_HUD_MARK);
    }

    const char* path = "stat-multipliers-test.ini";
    {
        std::ofstream out(path);
        out << "damage_dealt=2.5\ndamage_taken=0.5\ngreen_orb_multiplier=3\n"
               "blue_orb_multiplier=1000\ngold_orb_multiplier=0\n";
    }
#ifdef _WIN32
    _putenv_s("SPARTAN_CONFIG", path);
#else
    setenv("SPARTAN_CONFIG", path, 1);
#endif
    auto& v = SpartanSettings::Get();
    SpartanSettings::Load();
    assert(v.damage_dealt == 2.5f && v.damage_taken == 0.5f && v.green_orb_multiplier == 3.0f);
    assert(v.blue_orb_multiplier == 100.0f && v.gold_orb_multiplier == 0.1f);
    v.gold_orb_multiplier = 4.0f;
    SpartanSettings::Save();
    const std::string saved = Read(path);
    for (const char* line : {"damage_dealt=2.500\n", "damage_taken=0.500\n", "green_orb_multiplier=3.000\n",
                             "blue_orb_multiplier=100.000\n", "gold_orb_multiplier=4.000\n"}) {
        assert(saved.find(line) != std::string::npos);
    }
    // The live factor: the shape's k times the player's field of view, at once.
    v.fov_scale = 120;
    spartanport_fov_status(1, 1.5f);
    assert(v.fov_supported && *reinterpret_cast<float*>(spartanport_fov_world()) == 1.5f * 1.2f);
    v.fov_scale = 200;
    SpartanSettings::SyncFov();
    assert(v.fov_world == 3.0f);
    v.fov_scale = 50; // below the range: the game's own view, never closer in
    SpartanSettings::SyncFov();
    assert(v.fov_world == 1.5f);
    assert(!SpartanSettings::GraphicsNeedRestart());
    // The flag the F7 stub reads: hidden, unless the overlay or a QTE prompt is up (the pad's call).
    const auto* hud = reinterpret_cast<const uint32_t*>(spartanport_hud_camera());
    v.hud_hidden = true;
    spartanportgpu_hud_blocked(0);
    assert(hud[0] == 1);
    spartanportgpu_hud_blocked(1);
    assert(hud[0] == 0);
    v.hud_hidden = false;
    spartanportgpu_hud_blocked(0);
    assert(hud[0] == 0);
    std::remove(path);
    std::puts("PASS: stat multipliers");
}
