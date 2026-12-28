// SPDX-License-Identifier: GPL-2.0-or-later
// Draws the overlay offscreen into BMP files, through ImGui's SDL software renderer: the Insert menu,
// the trophy window and the trophy notifications, for working on their look without the game (and for
// the pictures in the documentation). The overlay's own code is compiled here under another
// namespace. Nothing of the game is used: the trophies are made up here, their icons drawn, the
// background generated.
//   overlay-preview OUT.bmp SCENE [WIDTH HEIGHT]
// SCENE: menu (SPARTAN_PREVIEW_TAB 0-7, SPARTAN_PREVIEW_MENU_SIZE 60-100), trophies, notifications (the trophy window's pages, with
// SPARTAN_PREVIEW_ORDER 0-2, SPARTAN_PREVIEW_FILTER 0-2 and SPARTAN_PREVIEW_GRADE 0-4), saves (the
// game's save list, SPARTAN_PREVIEW_SAVE=1 to save, SPARTAN_PREVIEW_SAVE_DIR the folder of real saves, SPARTAN_PREVIEW_NOTE its note), overwrite (its question), health (the enemy
// health bar, after a hit down to SPARTAN_PREVIEW_HEALTH percent; with frames, three hits), fight (the
// bars over the enemies, the boss bar and the damage numbers, as SPARTAN_PREVIEW_SETTINGS sets them), or toast.
// SPARTAN_PREVIEW_TOAST=1..4 (bronze..platinum, or several: "1234") adds notifications, over any
// scene, in SPARTAN_PREVIEW_THEME (original, card, card_cinematic, corner), drawn
// SPARTAN_PREVIEW_TOAST_MS after they start; with SPARTAN_PREVIEW_FRAMES=N and SPARTAN_PREVIEW_STEP_MS,
// N pictures OUT_000.bmp, OUT_001.bmp... (the Original theme runs on the real clock, the others on a
// fixed one). SPARTAN_PREVIEW_LANG: the language ("pt", "ru"...); the trophy texts in it come from
// SPARTAN_USER_DIR/trophy_texts/<language>.txt when there is one, as in the game.
#define SPARTAN_OVERLAY_PREVIEW 1
#define SpartanOverlay SpartanOverlayPreview
#include "../shim/spartanport_overlay.cpp"
#undef SpartanOverlay

#include <thread>
#include "imgui_impl_sdlrenderer3.h"

using namespace SpartanOverlayPreview;

// ElfInfo's fields are private to Core::Emulator; the game fills them in gpu/shim/spartanportgpu.cpp,
// the preview with a made-up game (the menu's heading and its About section read them).
namespace Core {
class Emulator {
public:
    static void PreviewElfInfo() {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = "DEMO00000";
        info.title = "SpartanPort";
        info.app_ver = "01.00";
    }
};
} // namespace Core

// What spartanport-probe provides to the library (as tests/test_gpu_runtime_stubs.cpp, with the
// Windows jump buffer): the preview has no guest process, never restarts and never runs game code.
#include "spartanport_toggles.h"
#include "spartanport_native_queue.h"
extern "C" {
SpartanNativeQueue spartanport_native_queue; // liverpool.cpp reads it (the probe defines it)
__thread sigjmp_buf* runtime_fault_recover = nullptr;
uint64_t runtime_disabled_optimizations = 0;
uint64_t runtime_tsc_frequency() { return 1000000000; }
int runtime_file_translate(const char*, char*, size_t) { std::abort(); }
uint64_t runtime_memory_clamp(uintptr_t, uint64_t) { std::abort(); }
uint64_t runtime_process_time_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int runtime_memory_region(uintptr_t, uintptr_t*, uintptr_t*, int*) { std::abort(); }
void runtime_memory_set_gpu_hooks(void (*)(uintptr_t, uint64_t), void (*)(uintptr_t, uint64_t),
                                  void (*)(uintptr_t, uint64_t)) { std::abort(); }
void runtime_thread_attach_host(const char*) {}
void runtime_memory_gpu_protect(uintptr_t, uint64_t, int, int) { std::abort(); }
void runtime_restart() { std::abort(); }
uint64_t runtime_process_time_counter() { return runtime_process_time_us() * 1000; }
uint64_t runtime_read_tsc() { return runtime_process_time_counter(); }
int32_t* runtime_errno() { std::abort(); }
int runtime_memory_write_backing(uintptr_t, const void*, uint64_t) { std::abort(); }
void runtime_memory_read_backing(uintptr_t, void*, uint64_t) { std::abort(); }
uint64_t runtime_wait_begin() { return 0; }
void runtime_wait_end(const char*, uint64_t, const char*, long long) {}
void runtime_report() {}
}

namespace {

// The made-up trophies: id, name, what it asks, grade, share of players, unlocked.
struct Demo {
    const char* name;
    const char* detail;
    SpartanToast::Grade grade;
    float earned;
    bool unlocked;
};
using G = SpartanToast::Grade;
constexpr Demo kDemo[] = {
    {"Legend of the Arena", "Unlock every other trophy", G::Platinum, 9.8f, true},
    {"First Blood", "Defeat your first enemy", G::Bronze, 97.4f, true},
    {"Treasure Hunter", "Open 20 chests", G::Bronze, 71.2f, true},
    {"Sure Footed", "Cross the long bridge without falling", G::Bronze, 64.5f, true},
    {"Sharp Eye", "Hit 50 targets from afar", G::Bronze, 55.0f, false},
    {"Marathon", "Run 42 kilometres", G::Bronze, 47.3f, true},
    {"Night Watch", "Light every brazier in the old fort", G::Bronze, 38.9f, false},
    {"Combo Artist", "Land a 200-hit combo", G::Bronze, 22.3f, false},
    {"Collector", "Find every hidden relic", G::Silver, 30.1f, true},
    {"Unbroken", "Finish a chapter without healing", G::Silver, 14.6f, false},
    {"Speed Runner", "Finish the story in under six hours", G::Gold, 4.2f, true},
    {"Untouchable", "Defeat the last boss without being hit", G::Gold, 2.7f, false},
};
constexpr int kDemoCount = int(std::size(kDemo));

// An icon: a dark rounded tile with a cup in the grade's colour (bluish platinum, grey silver, muted
// bronze, saturated gold: the colours SpartanToast::GradeFromIcon tells apart).
SpartanPng::Image DemoIcon(G grade, int seed) {
    constexpr int n = 64;
    SpartanPng::Image image;
    image.width = image.height = n;
    image.rgba.resize(size_t(n) * n * 4);
    unsigned char ink[3] = {200, 200, 200};
    switch (grade) {
    case G::Platinum: ink[0] = 150, ink[1] = 190, ink[2] = 240; break;
    case G::Gold: ink[0] = 235, ink[1] = 175, ink[2] = 35; break;
    case G::Silver: ink[0] = 190, ink[1] = 192, ink[2] = 186; break;
    default: ink[0] = 190, ink[1] = 112, ink[2] = 78; break;
    }
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            unsigned char* p = image.rgba.data() + (size_t(y) * n + x) * 4;
            const float fx = (x - 31.5f) / 32.0f, fy = (y - 31.5f) / 32.0f;
            // a soft vignette, a touch different per trophy
            const float glow = std::max(0.0f, 1.0f - (fx * fx + fy * fy)) * (0.35f + 0.05f * float(seed % 4));
            float r = 14 + 40 * glow, g = 16 + 40 * glow, b = 22 + 46 * glow;
            const bool bowl = fy > -0.55f && fy < 0.05f && std::abs(fx) < 0.42f - (fy + 0.55f) * 0.35f;
            const bool stem = fy >= 0.05f && fy < 0.35f && std::abs(fx) < 0.08f;
            const bool base = fy >= 0.35f && fy < 0.5f && std::abs(fx) < 0.3f;
            const bool handle = fy > -0.45f && fy < -0.15f && std::abs(fx) > 0.42f && std::abs(fx) < 0.56f;
            if (bowl || stem || base || handle) {
                const float shade = 0.75f + 0.25f * (1.0f - (fy + 0.6f));
                r = ink[0] * shade, g = ink[1] * shade, b = ink[2] * shade;
            }
            p[0] = (unsigned char)std::min(r, 255.0f), p[1] = (unsigned char)std::min(g, 255.0f);
            p[2] = (unsigned char)std::min(b, 255.0f), p[3] = 255;
        }
    return image;
}

uint32_t demo_flags[4];

// The trophy window and the notifications get the made-up trophies, as spartanportgpu_trophy_setup does.
void LoadDemoTrophies() {
    std::vector<TrophyRow> rows;
    std::vector<SpartanToast::Entry> entries;
    for (int id = 0; id < kDemoCount; ++id) {
        TrophyRow row;
        row.id = id;
        row.name = kDemo[id].name;
        row.detail = kDemo[id].detail;
        row.earned = kDemo[id].earned;
        row.image = DemoIcon(kDemo[id].grade, id);
        const G grade = SpartanToast::GradeFromIcon(row.image.rgba.data(), row.image.width, row.image.height);
        row.grade = grade;
        if (grade != kDemo[id].grade) std::printf("Overlay preview: demo icon %d reads as grade %d\n", id, int(grade));
        entries.push_back({row.name, row.detail, grade});
        rows.push_back(std::move(row));
        if (kDemo[id].unlocked) demo_flags[id / 32] |= 1u << (id % 32);
    }
    TrophyLabels labels;
    const char* env = std::getenv("SPARTAN_UI_LANGUAGE");
    const std::string_view code = SpartanUi::Languages[SpartanUi::FindLanguage(env ? env : "")].code;
    const auto texts = ReadTrophyTexts(code);
    if (texts.count) TakeTrophyTexts(texts, labels, rows, entries);
    const char* user = std::getenv("SPARTAN_USER_DIR");
    std::printf("Overlay preview: trophy texts %s/trophy_texts/%.*s.txt: %d trophies\n", user ? user : "user",
                int(code.size()), code.data(), texts.count);
    {
        std::scoped_lock lock{trophy_entry_mutex};
        trophy_entries = std::move(entries);
    }
    trophy_rows = std::move(rows);
    trophy_labels = std::move(labels);
    trophy_flags = demo_flags;
    trophy_ready = true;
    trophy_started = true;
}

// A generated background: a dusky gradient with a few soft warm lights (no picture of the game),
// computed once per size.
void Background(SDL_Renderer* renderer, int width, int height) {
    static SDL_Texture* texture = nullptr;
    if (!texture) {
        std::vector<Uint32> pixels(size_t(width) * height);
        const float lights[][4] = {{0.16f, 0.72f, 0.30f, 0.9f}, {0.70f, 0.38f, 0.38f, 0.7f}, {0.48f, 0.95f, 0.25f, 0.8f}};
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const float t = float(y) / float(height);
                float r = 30 + 26 * t, g = 26 + 12 * t, b = 40 - 16 * t;
                for (const auto& l : lights) {
                    const float dx = (float(x) / float(width) - l[0]) * float(width) / float(height);
                    const float dy = float(y) / float(height) - l[1];
                    const float k = std::exp(-(dx * dx + dy * dy) / (l[2] * l[2])) * l[3];
                    r += 90 * k, g += 46 * k, b += 18 * k;
                }
                pixels[size_t(y) * width + x] = 0xFF000000u | Uint32(std::min(r, 255.0f)) << 16 |
                                                Uint32(std::min(g, 255.0f)) << 8 | Uint32(std::min(b, 255.0f));
            }
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, width, height);
        SDL_UpdateTexture(texture, nullptr, pixels.data(), width * 4);
    }
    SDL_RenderTexture(renderer, texture, nullptr, nullptr);
}

int Env(const char* name, int fallback) {
    const char* value = std::getenv(name);
    return value && *value ? std::atoi(value) : fallback;
}

// A save picture (228 x 128, as the game's): a made-up dusk over hills, its colours by `seed`.
SpartanPng::Image DemoSavePicture(int seed) {
    SpartanPng::Image image;
    image.width = 228;
    image.height = 128;
    image.rgba.resize(size_t(image.width) * image.height * 4);
    const float hue[][3] = {{0.95f, 0.45f, 0.25f}, {0.35f, 0.55f, 0.95f}, {0.85f, 0.75f, 0.35f}, {0.55f, 0.85f, 0.65f}};
    const float* sky = hue[seed % 4];
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            const float u = float(x) / float(image.width), v = float(y) / float(image.height);
            const float ridge = 0.62f + 0.12f * std::sin(u * 7.0f + float(seed)) + 0.06f * std::sin(u * 19.0f + float(seed) * 2.0f);
            const float hills = 0.52f + 0.08f * std::sin(u * 4.0f - float(seed));
            float k = 0.25f + 0.75f * (1.0f - v);
            float r = 30 + 200 * sky[0] * k, g = 20 + 170 * sky[1] * k, b = 30 + 150 * sky[2] * k;
            if (v > hills) r *= 0.55f, g *= 0.55f, b *= 0.6f;
            if (v > ridge) r *= 0.3f, g *= 0.3f, b *= 0.35f;
            unsigned char* p = &image.rgba[(size_t(y) * image.width + x) * 4];
            p[0] = (unsigned char)std::min(r, 255.0f), p[1] = (unsigned char)std::min(g, 255.0f);
            p[2] = (unsigned char)std::min(b, 255.0f), p[3] = 255;
        }
    return image;
}

// SPARTAN_PREVIEW_SAVE_DIR: the "saves" scene lists the saves of that folder, by name, with their pictures.
std::string preview_saves;
void RealSaves(int focus) {
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(preview_saves)) {
        const std::string name = entry.path().filename().string();
        if (entry.is_directory() && !name.ends_with(".sce_sys") && name != "USERDATA") names.push_back(name);
    }
    std::ranges::sort(names, std::greater{});
    const bool saving = Env("SPARTAN_PREVIEW_SAVE", 0) != 0;
    if (saving) names.insert(names.begin(), "");
    const char* note = std::getenv("SPARTAN_PREVIEW_NOTE");
    BeginList(saving ? "Save game" : "Load game", names, focus,
              [](const char* name, char* text, size_t text_size, char* icon, size_t icon_size, char* photo, size_t photo_size) {
                  if (!*name) {
                      std::snprintf(text, text_size, "New save");
                      return;
                  }
                  std::snprintf(text, text_size, "SpartanPort demo\n%s\n26/10/2026 21:14\nDifficulty: Spartan", name);
                  std::snprintf(icon, icon_size, "%s/%s.sce_sys/icon0.png", preview_saves.c_str(), name);
                  std::snprintf(photo, photo_size, "%s/%s.sce_sys/photo.jpg", preview_saves.c_str(), name);
              },
              note ? note : "");
}

// The game's save list with made-up saves: "saves" loads (SPARTAN_PREVIEW_SAVE=1: saves, with a new
// save first), "overwrite" asks before saving over one. Its texts are the runtime's English
// (src/runtime_services.c); the overlay shows them in SPARTAN_LANGUAGE's language.
void DemoSaves(const std::string& scene) {
    if (const char* folder = std::getenv("SPARTAN_PREVIEW_SAVE_DIR"); folder && scene == "saves") {
        preview_saves = folder;
        RealSaves(0);
        return;
    }
    const auto t = [](const char* en, const char*) { return std::string(en); };
    const std::string places[] = {"Storm Peak", "Ember Halls", "Sunken Archive"};
    const char* times[] = {"26/10/2026 21:14", "25/10/2026 23:02", "24/10/2026 19:47"};
    const char* played[] = {"6:42", "4:18", "2:05"};
    std::vector<std::string> items;
    std::vector<SpartanPng::Image> pictures;
    const bool saving = scene == "overwrite" || Env("SPARTAN_PREVIEW_SAVE", 0) != 0;
    if (saving && scene != "overwrite") {
        items.push_back(t("New save", "Novo save"));
        pictures.emplace_back();
    }
    for (int i = 0; i < 3; ++i) {
        items.push_back("SpartanPort demo\n" + places[i] + "\n" + times[i] + "\n" +
                        t("Difficulty: Spartan  ·  Play time ", "Dificuldade: Espartano  ·  Tempo de jogo ") + played[i]);
        pictures.push_back(DemoSavePicture(i));
    }
    if (scene == "overwrite") {
        const std::string question = t("Overwrite this save?", "Sobrescrever este save?") + "\n\n" + places[0] + "\n" +
                                     times[0] + "\n" +
                                     t("Difficulty: Spartan  ·  Play time ", "Dificuldade: Espartano  ·  Tempo de jogo ") +
                                     played[0];
        BeginChoice(question, {t("Overwrite", "Sobrescrever"), t("Cancel", "Cancelar")}, {}, 1,
                    t("New save", "Novo save"), DemoSavePicture(3));
        return;
    }
    BeginChoice(saving ? t("Save game", "Salvar jogo") : t("Load game", "Carregar jogo"), items, std::move(pictures),
                saving ? 2 : 1);
}

} // namespace

// The enemy health bar's made-up enemy: the hits so far at `ms` on the bar's clock. One picture: a hit
// at 0 ms down to SPARTAN_PREVIEW_HEALTH percent; frames: full, then a hit to half, then one to almost none.
void DemoHealth(double ms, bool frames) {
    struct Hit {
        double at;
        float health;
    };
    constexpr float kMax = 1200.0f;
    const float health = kMax * float(std::clamp(Env("SPARTAN_PREVIEW_HEALTH", 100), 0, 100)) / 100.0f;
    const Hit one[] = {{0.0, health}};
    const Hit three[] = {{0.0, kMax}, {700.0, kMax * 0.5f}, {1900.0, kMax * 0.08f}};
    const Hit* hits = frames ? three : one;
    const int count = frames ? 3 : 1;
    int last = 0;
    while (last + 1 < count && hits[last + 1].at <= ms) ++last;
    SpartanActorSlot& slot = spartanport_actor_slots[1];
    slot.actor = 1;
    slot.health = hits[last].health;
    slot.max_health = kMax;
    slot.seq = uint32_t(last + 1);
    health_clock_ms = ms;
}

// The fight's made-up camera and enemies (scene "fight"), handed over as the game's thread does, one view a
// picture. SPARTAN_PREVIEW_SHAPE: the game's picture in hundredths (178: 16:9).
void DemoFight() {
    auto& shared = SpartanHealth::Shared();
    static uint64_t frame = 0;
    const float shape = float(Env("SPARTAN_PREVIEW_SHAPE", 178)) / 100.0f, lens = 1.0f / std::tan(0.4f);
    SpartanHealthView view{};
    view.matrix[0] = lens / shape;
    view.matrix[5] = lens;
    view.matrix[10] = view.matrix[11] = -1.0f;
    view.matrix[14] = -0.1f;
    view.play = 1;
    view.combo = frame ? 23 : 0;
    // Near, a large one, two behind one another, one dying and one that nobody hit.
    const auto put = [&](uint32_t number, const char* name, float x, float y, float z, float health, float size, float most = 1000,
                         std::initializer_list<float> limits = {}) {
        SpartanCreature& one = view.creatures[view.count++];
        one = {number, number, 0, {x, y, z}, health, most, size, -z, {}, {}, 0};
        for (const float limit : limits) one.limits[one.limit_count++] = limit;
        std::snprintf(one.name, sizeof(one.name), "%s", name);
    };
    const bool before = frame < 2;
    put(1, "goarcher00", -3.0f, 0.9f, -9.0f, before ? 1000 : 904, 0.6f);
    put(2, "gocentaur00", 0.2f, 1.4f, -7.0f, before ? 375 : 200, 1.4f, 375, {297, 77});
    put(3, "gosatyr00", 3.4f, 0.6f, -11.0f, before ? 60 : 0, 0.6f);
    put(4, "gorabiddog00", 3.9f, 0.7f, -12.0f, before ? 700 : 500, 0.6f);
    if (Env("SPARTAN_PREVIEW_BOSS", 0)) {
        put(6, "goposeidonhorse00", 1.0f, 3.5f, -10.0f, before ? 720 : 640, 5.0f, 1000, {900, 750, 600, 400});
    }
    put(5, "gosomebody", -4.0f, 0.0f, -16.0f, 1000, 0.6f);
    shared.Publish(view, HealthNow());
    if (frame++ == 0) {
        constexpr uint32_t his = SPARTAN_HIT_WEAPON | SPARTAN_HIT_BY_KRATOS;
        const SpartanHit hits[] = {{1, {-3.0f, 0.6f, -9.0f}, 1000, 952, 1000, his}, {1, {-3.0f, 0.6f, -9.0f}, 952, 904, 1000, his},
                                   {2, {0.2f, 0.9f, -7.0f}, 375, 200, 375, his}, {3, {3.4f, 0.3f, -11.0f}, 60, 0, 300, his}};
        for (const SpartanHit& hit : hits) shared.Push(hit);
    }
    shared.FlipQueued(0);
    SetHealthFrame({shared.Pinned(0)}, shape);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "overlay-preview OUT.bmp menu|trophies|notifications|saves|overwrite|health|fight|toast [WIDTH HEIGHT]\n");
        return 2;
    }
    const std::string out = argv[1], scene = argv[2];
    const int width = argc > 4 ? std::atoi(argv[3]) : 1920, height = argc > 4 ? std::atoi(argv[4]) : 1080;
    if (const char* language = std::getenv("SPARTAN_PREVIEW_LANG")) {
        // A launcher language the menu has no table for stays "same as the launcher", as in the game
        // (the shader preparation screen still follows it).
        const int index = SpartanUi::FindLanguage(language);
        SpartanSettings::Get().ui_language = index || std::string_view(language) == "en" ? index : -1;
        static std::string env = std::string("SPARTAN_UI_LANGUAGE=") + language;
        putenv(env.data());
    }

    Core::Emulator::PreviewElfInfo();
    SDL_Surface* surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_XRGB8888);
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(surface);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    ConfigureContext();
    io.IniFilename = nullptr;
    // The software renderer draws ImGui's textured thin lines with gaps; plain geometry instead.
    ImGui::GetStyle().AntiAliasedLinesUseTex = false;
    ImGui_ImplSDLRenderer3_Init(renderer);
    LoadDemoTrophies();
    StartNotifications();
    initialized = true;
    const float scale = SpartanLayout::UiScale(float(width), float(height));
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleMain = scale;
    base_scale = scale;

    // As in a game version the hooks recognise (SPARTAN_PREVIEW_HOOKS=0: none of them).
    if (Env("SPARTAN_PREVIEW_HOOKS", 1)) {
        auto& settings = SpartanSettings::Get();
        settings.cheats_supported = (1u << SPARTAN_CHEAT_COUNT) - 1;
        settings.red_orbs_supported = settings.orb_pickup_supported = settings.damage_supported = true;
        settings.actor_watch_supported = settings.qte_supported = settings.damage_numbers_supported = settings.enemy_bars_supported = true;
    }
    // SPARTAN_PREVIEW_SETTINGS: a spartanport.ini with the bars' and numbers' settings to draw with.
    if (const char* ini = std::getenv("SPARTAN_PREVIEW_SETTINGS")) {
        static std::string env = std::string("SPARTAN_CONFIG=") + ini;
        putenv(env.data());
        SpartanSettings::Load();
    }
    if (scene == "menu") {
        SetOpen(true);
        io.MouseDrawCursor = false; // no pointer in the pictures
        requested_tab = std::clamp(Env("SPARTAN_PREVIEW_TAB", 0), 0, 7);
        SpartanSettings::Get().menu_size = std::clamp(Env("SPARTAN_PREVIEW_MENU_SIZE", 100), 60, 100);
    } else if (scene == "trophies" || scene == "notifications") {
        SetTrophyView(true);
        trophy_order = std::clamp(Env("SPARTAN_PREVIEW_ORDER", SpartanTrophyRarity::MostEarned), 0, 2);
        trophy_filter = std::clamp(Env("SPARTAN_PREVIEW_FILTER", 0), 0, 2);
        trophy_grade = std::clamp(Env("SPARTAN_PREVIEW_GRADE", 0), 0, 4); // 1 bronze .. 4 platinum
        if (scene == "notifications") SetTrophyPage(1);
    } else if (scene == "saves" || scene == "overwrite") {
        DemoSaves(scene);
    } else if (scene == "health") {
        SpartanSettings::Get().enemy_health_bar = true;
        SpartanSettings::Get().enemy_bar_place = SpartanSettings::BarTop;
    } else if (scene == "loading") {
        // The shader preparation screen: SPARTAN_PREVIEW_STAGE 1 shaders, 2 pipelines, 4 cache read,
        // SPARTAN_PREVIEW_REASON 0-4 (SpartanOverlay::SetLoadingReason), SPARTAN_PREVIEW_PERCENT.
        const u32 stage = u32(Env("SPARTAN_PREVIEW_STAGE", LoadingShaders));
        const u32 reason = u32(std::clamp(Env("SPARTAN_PREVIEW_REASON", 0), 0, int(LoadingCacheOnly)));
        AddLoadingSteps(reason == LoadingCacheOnly ? LoadingCache
                                                   : LoadingShaders | LoadingPipelines |
                                                         (stage == LoadingCache ? LoadingCache : 0u));
        SetLoadingReason(reason);
        SetLoadingStage(stage);
        const u32 total = stage == LoadingShaders ? 27742 : stage == LoadingPipelines ? 15460 : 25004;
        SetLoading(true, u32(u64(total) * std::clamp(Env("SPARTAN_PREVIEW_PERCENT", 40), 0, 100) / 100), total);
        // As after half a minute of work, so the time left shows.
        eta_stage = stage;
        eta_done = 0;
        eta_total = total;
        eta_start = -30.0;
    }
    // One grade, or several in a row ("1234": bronze, silver, gold, platinum).
    const char* grades = std::getenv("SPARTAN_PREVIEW_TOAST");
    const std::string toasts = grades ? grades : "";
    const int grade = toasts.empty() ? 0 : toasts[0] - '0';
    SpartanToast::Theme theme = SpartanToast::Theme::Card;
    if (const char* name = std::getenv("SPARTAN_PREVIEW_THEME"))
        for (int i = 0; i < int(SpartanToast::Theme::Count); ++i)
            if (std::string(name) == SpartanToast::ThemeKey(SpartanToast::Theme(i))) theme = SpartanToast::Theme(i);
    const bool original = theme == SpartanToast::Theme::Original;
    const double toast_ms = Env("SPARTAN_PREVIEW_TOAST_MS", 1500);
    const int frames = std::max(1, Env("SPARTAN_PREVIEW_FRAMES", 1));
    const double step_ms = Env("SPARTAN_PREVIEW_STEP_MS", 33);
    if (grade >= 1 && grade <= 4) { // any scene: a notification over the menu or the trophy window too
        SpartanToast::SetThemeOverride(theme);
        if (!original) SpartanToast::SetClockOverride(0.0);
        for (const char g : toasts) {
            const int shown = g - '0';
            int id = -1;
            for (int i = 0; i < kDemoCount && id < 0; ++i)
                if (int(kDemo[i].grade) == shown) id = i;
            if (id < 0) continue;
            if (original) PushNotice(kDemo[id].name, kDemo[id].detail, DemoIcon(kDemo[id].grade, id));
            else SpartanToast::Enqueue(id, true, shown);
        }
    }

    auto draw = [&](double ms) {
        if (grade >= 1 && !original) SpartanToast::SetClockOverride(ms);
        UpdateToastTextures();
        UpdateTrophyTextures();
        UpdateChoiceTextures();
        if (scene == "health") DemoHealth(ms, frames > 1);
        if (scene == "fight") {
            health_clock_ms = 1000.0 + ms;
            DemoFight();
        }
        io.DisplaySize = ImVec2(float(width), float(height));
        io.DeltaTime = frames > 1 ? float(step_ms) / 1000.0f : 1.0f / 60.0f; // ImGui's clock (the platinum's light)
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui::NewFrame();
        DrawWindows();
        ImGui::Render();
        Background(renderer, width, height);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    };
    std::this_thread::sleep_for(std::chrono::milliseconds(400)); // the notifications' worker loads its files
    // SPARTAN_PREVIEW_WHEEL=N: the mouse wheel turned N notches down over the middle of the screen
    // (the menu's lower sections).
    const int wheel = Env("SPARTAN_PREVIEW_WHEEL", 0);
    for (int warm = 0; warm < 3 + (wheel ? 3 : 0); ++warm) { // layouts and textures settle over a frame or two
        if (wheel && warm >= 2) {
            io.AddMousePosEvent(float(width) * 0.5f, float(height) * 0.5f);
            io.AddMouseWheelEvent(0.0f, -float(wheel));
        }
        draw(0.0);
    }
    // The rows of a real save list are read on another thread.
    const auto settle = [&] {
        for (int i = 0; !preview_saves.empty() && i < 40; ++i) {
            draw(0.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    };
    settle();
    // SPARTAN_PREVIEW_KEYS: keys pressed one after another before the picture ("down,down,left").
    if (const char* keys = std::getenv("SPARTAN_PREVIEW_KEYS")) {
        static const std::pair<std::string_view, ImGuiKey> names[] = {
            {"up", ImGuiKey_UpArrow}, {"down", ImGuiKey_DownArrow}, {"left", ImGuiKey_LeftArrow},
            {"right", ImGuiKey_RightArrow}, {"enter", ImGuiKey_Enter}, {"q", ImGuiKey_Q}, {"e", ImGuiKey_E}};
        for (std::string_view rest = keys; !rest.empty();) {
            const size_t comma = rest.find(',');
            const std::string_view name = rest.substr(0, comma);
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            if (!preview_saves.empty()) { // the save list has its own keys, by SDL's names
                SDL_Event event{};
                const bool l2 = name == "l2", r2 = name == "r2";
                if (l2 || r2) { // a trigger pressed and let go
                    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
                    event.gaxis.axis = l2 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
                    event.gaxis.value = 32767;
                    HandleEvent(event);
                    event.gaxis.value = 0;
                } else if (const SDL_GamepadButton button = SDL_GetGamepadButtonFromString(std::string(name).c_str());
                           button != SDL_GAMEPAD_BUTTON_INVALID) { // "dpdown", "rightshoulder", "rightstick" (held)
                    event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                    event.gbutton.button = u8(button);
                } else {
                    event.type = SDL_EVENT_KEY_DOWN;
                    event.key.key = SDL_GetKeyFromName(std::string(name).c_str());
                }
                HandleEvent(event);
                std::printf("Overlay preview: %s: row %d of %d, menu %d, f1 combination %d%d\n", std::string(name).c_str(),
                            choice_index + 1, int(choice_items.size()), int(menu_open), int(r3_down), int(l2_down));
                draw(0.0);
            }
            for (const auto& [key_name, key] : names) {
                if (key_name != name) continue;
                io.AddKeyEvent(key, true);
                draw(0.0);
                io.AddKeyEvent(key, false);
                draw(0.0);
            }
        }
    }
    settle();
    bool saved = true;
    if (frames == 1) {
        if (grade >= 1 && original) std::this_thread::sleep_for(std::chrono::milliseconds(int(toast_ms)));
        for (double ms = 0; scene == "fight" && ms < toast_ms; ms += 33) draw(ms); // the bars fade in
        draw(toast_ms);
        saved = SDL_SaveBMP(surface, out.c_str());
    } else {
        const auto start = std::chrono::steady_clock::now();
        for (int f = 0; f < frames && saved; ++f) {
            const double ms = f * step_ms;
            if (original) std::this_thread::sleep_until(start + std::chrono::microseconds(int64_t(ms * 1000.0)));
            draw(ms);
            char name[32];
            std::snprintf(name, sizeof(name), "_%03d.bmp", f);
            const std::string path = out.substr(0, out.rfind('.')) + name;
            saved = SDL_SaveBMP(surface, path.c_str());
        }
    }
    if (scene == "toast") {
        const auto stats = SpartanToast::Stats();
        std::printf("Overlay preview: toast busy %d, %u frames drawn, last %u vertices\n", int(SpartanToast::Busy()),
                    stats.frames, stats.vertices);
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    std::printf("Overlay preview: %s %s\n", out.c_str(), saved ? "written" : SDL_GetError());
    return saved ? 0 : 1;
}
