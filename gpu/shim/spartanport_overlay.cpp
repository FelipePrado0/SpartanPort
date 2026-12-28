// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_overlay.h"
#include "spartanport_overlay_layout.h"
#include "spartanport_hdr_targets.h"
#include "spartanport_ui_font.h"
#include "spartanport_loading_text.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iterator>
#include <span>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include "spartanport_save_list.h"
#include "spartanport_save_photo.h"
#include "spartanport_settings.h"
#include "spartanport_health_names.h"
#include "spartanport_orbs.h"
#include "spartanport_actors.h"
#include "spartanport_graphics.h"
#include "spartanport_perf_stats.h"
#include "spartanport_frame_stats.h"
#include "spartanport_renderer_state.h"
#include "spartanport_system_info.h"
#include "spartanport_trophy_rarity.h"
#include "spartanport_trophy_texts.h"
#include "spartanport_trophy_toast.h"
#include "../../src/actor_hook.h"
#include "../../src/graphics_hook.h" // SPARTAN_GRAPHICS_* (bloom, shadows)

extern SpartanActorSlot spartanport_actor_slots[2];
extern "C" void runtime_restart(void); // src/probe.c: starts run.py again, ends this process
#include "common/elf_info.h"
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture (save pictures)
#include "../spartanportgpu.h"       // spartanportgpu_toast_trophy, spartanportgpu_trophy_setup
#include "imgui_impl_vulkan.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderdoc.h"
#include "video_core/host_shaders/overlay_hdr_frag.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license), and the launcher's
// title face, Cinzel Black (launcher/Cinzel-Black.ttf, SIL OFL 1.1, launcher/OFL-Cinzel.txt), for the
// headings. The offscreen preview (tools/overlay_preview.cpp) compiles this file again and links the
// library's copies.
#ifdef SPARTAN_OVERLAY_PREVIEW
#elif defined(_WIN32)
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global spartanport_font_ttf\n"
    "spartanport_font_ttf:\n"
    ".incbin \"" SPARTAN_FONT_PATH "\"\n"
    ".global spartanport_font_ttf_end\n"
    "spartanport_font_ttf_end:\n"
    ".balign 16\n"
    ".global spartanport_title_ttf\n"
    "spartanport_title_ttf:\n"
    ".incbin \"" SPARTAN_TITLE_FONT_PATH "\"\n"
    ".global spartanport_title_ttf_end\n"
    "spartanport_title_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden spartanport_font_ttf\n"
    ".global spartanport_font_ttf\n"
    "spartanport_font_ttf:\n"
    ".incbin \"" SPARTAN_FONT_PATH "\"\n"
    ".hidden spartanport_font_ttf_end\n"
    ".global spartanport_font_ttf_end\n"
    "spartanport_font_ttf_end:\n"
    ".balign 16\n"
    ".hidden spartanport_title_ttf\n"
    ".global spartanport_title_ttf\n"
    "spartanport_title_ttf:\n"
    ".incbin \"" SPARTAN_TITLE_FONT_PATH "\"\n"
    ".hidden spartanport_title_ttf_end\n"
    ".global spartanport_title_ttf_end\n"
    "spartanport_title_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char spartanport_font_ttf[];
extern "C" const unsigned char spartanport_font_ttf_end[];
extern "C" const unsigned char spartanport_title_ttf[];
extern "C" const unsigned char spartanport_title_ttf_end[];

namespace SpartanOverlay {

namespace {
using SpartanUi::Tr;

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;

// The launcher's colours (launcher-rust/src/ui/theme.rs: BG, PANEL, CARD, LINE, TEXT, MUTED,
// ACCENT, ACCENT_HI), for the menu and the trophy window; gold marks trophies and section titles.
namespace Ink {
constexpr ImVec4 Rgb(int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); }
constexpr ImVec4 Bg = Rgb(0x0d, 0x0b, 0x0b), Panel = Rgb(0x16, 0x12, 0x12), Card = Rgb(0x1d, 0x17, 0x17);
constexpr ImVec4 Line = Rgb(0x2a, 0x22, 0x22), Raised = Rgb(0x34, 0x2a, 0x2a);
constexpr ImVec4 Text = Rgb(0xe6, 0xe0, 0xd8), Muted = Rgb(0x8a, 0x81, 0x7a);
constexpr ImVec4 Accent = Rgb(0xa4, 0x16, 0x1a), AccentHi = Rgb(0xc8, 0x1e, 0x25), AccentDeep = Rgb(0x3a, 0x14, 0x16);
constexpr ImVec4 Gold = Rgb(0xd4, 0xa8, 0x5a);
// The grades, as the launcher's Trophies page colours them (TROPHY_TIERS).
constexpr ImVec4 Bronze = Rgb(0xcd, 0x7f, 0x32), Silver = Rgb(0xc4, 0xc4, 0xc8), GoldGrade = Rgb(0xe0, 0xb4, 0x3a);
constexpr ImVec4 Platinum = Rgb(0x8f, 0xd3, 0xe8);
inline ImVec4 Grade(SpartanToast::Grade grade) {
    switch (grade) {
    case SpartanToast::Grade::Bronze: return Bronze;
    case SpartanToast::Grade::Silver: return Silver;
    case SpartanToast::Grade::Gold: return GoldGrade;
    case SpartanToast::Grade::Platinum: return Platinum;
    default: return Gold;
    }
}
} // namespace Ink
ImFont* title_font = nullptr; // Cinzel with DejaVu Sans for what it lacks; null: the menu's font
constexpr float kTitleSize = 32.0f, kTabSize = 22.0f, kSectionSize = 19.0f; // px at 1080p
std::atomic<bool> menu_open{false};
bool r3_down = false, l2_down = false, r2_down = false;
bool f10_held = false;
std::atomic<bool> loading{false};
std::atomic<u32> loading_done{0}, loading_total{0};
// The shader preparation screen: steps planned (LoadingStep bits), the one running, and why.
std::atomic<u32> loading_steps{0}, loading_stage{0}, loading_reason{LoadingCacheOnly};
std::atomic<u32> background_done{0}, background_total{0};
std::atomic<u32> prefetch_done{0}, prefetch_total{0};
std::atomic<s64> prefetch_until{0}; // "ready" stays this long after the last program
// Shader translations: in progress, and started since the note last appeared.
std::atomic<u32> compile_pending{0}, compile_count{0};
std::atomic<s64> compile_until{0};
// A short message in a corner (saved screenshot), shown until notice_until.
std::mutex notice_mutex;
std::string notice_text;
std::atomic<s64> notice_until{0}; // steady_clock milliseconds
bool dirty = false; // settings changed while open: saved on close
int requested_tab = -1; // switch on the next frame (L1/R1, Q/E, menu opened)
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
bool text_entry_active = false;
std::string text_entry_prompt, text_entry_text;
// The game's save list (sceSaveDataDialog): a choice made with the arrows/D-pad.
std::atomic<bool> choice_active{false};
std::string choice_title;
std::string choice_preview_label;
std::vector<std::string> choice_items;
int choice_index = 0;
std::atomic<int> choice_result{-1}; // -1 open, -2 cancelled, else the chosen index
// Save pictures: decoded by BeginChoice, made textures on the present thread (null = none).
// Closed lists' textures wait in choice_retired until the backend has destroyed them.
std::vector<SpartanPng::Image> choice_pictures;
std::vector<ImTextureData*> choice_textures, choice_retired;
std::atomic<bool> choice_retiring{false};
// The chosen save's large picture: read (or the small one enlarged) on another thread, one at a time.
std::vector<std::string> choice_photos;
ImTextureData* choice_large = nullptr;
int choice_large_index = -1, choice_large_loading = -1;
unsigned choice_generation = 0, choice_large_generation = 0; // a list closed meanwhile drops the picture
std::future<SpartanPng::Image> choice_large_result;
// A list whose rows are read on another thread, only near the chosen one (BeginList): choice_row tells
// what a name's row shows. The text of a row stays once read, its picture only while near.
struct ChoiceRowRead {
    int index;
    std::string text, photo;
    SpartanPng::Image picture;
};
SaveRow choice_row = nullptr;
std::vector<std::string> choice_names;
std::string choice_note;
std::vector<char> choice_loaded;
unsigned choice_rows_generation = 0;
std::future<std::vector<ChoiceRowRead>> choice_rows_result;
float base_scale = 1.0f;

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
SpartanPerfStats::Interval overlay_frames;
std::atomic<bool> report_wanted{false}; // "Copy report": the window thread copies it

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    ImGui::GetIO().MouseDrawCursor = value;
    if (value) {
        requested_tab = SpartanSettings::Get().menu_tab;
    }
    if (!value && dirty) {
        dirty = false;
        SpartanSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_Q: return ImGuiKey_Q;
    case SDLK_E: return ImGuiKey_E;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    const bool swapped = SpartanSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed) != 0;
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return swapped ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return swapped ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

void UiText(const char* text) { ImGui::TextUnformatted(Tr(text)); }
void DisabledText(const char* text) { ImGui::TextDisabled("%s", Tr(text)); }
// A section title: gold, in the title face, over a thin line.
void Separator(const char* text) {
    // The F1 menu's section heading: gold title face, a gold line fading to the right.
    ImGui::Dummy(ImVec2(0.0f, 10.0f * base_scale));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = title_font ? title_font : ImGui::GetFont();
    const float size = kSectionSize * ImGui::GetFontSize() / 18.0f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const ImU32 gold = IM_COL32(0xb8, 0x86, 0x2b, 255), clear = IM_COL32(0xb8, 0x86, 0x2b, 0);
    const char* label = Tr(text);
    const float tw = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label).x;
    dl->AddText(font, size, at, gold, label);
    const float ly = at.y + size * 0.55f, lx = at.x + tw + 16.0f * base_scale;
    if (lx < at.x + w) {
        dl->AddRectFilledMultiColor(ImVec2(lx, ly), ImVec2(at.x + w, ly + 1.0f), IM_COL32(0xb8, 0x86, 0x2b, 150), clear,
                                    clear, IM_COL32(0xb8, 0x86, 0x2b, 150));
    }
    (void)gold;
    ImGui::Dummy(ImVec2(w, size + 10.0f * base_scale));
}
bool Button(const char* text) { return ImGui::Button(Tr(text)); }
// The red rule under a window's heading: bright on the left, fading out on the right.
void HeadingRule() {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float px = base_scale;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    draw->AddRectFilledMultiColor(ImVec2(at.x, at.y + 2.0f * px), ImVec2(at.x + width * 0.6f, at.y + 4.0f * px),
                                  ImGui::GetColorU32(Ink::AccentHi), ImGui::GetColorU32(Ink::Accent),
                                  ImGui::GetColorU32(Ink::Accent), ImGui::GetColorU32(Ink::AccentHi));
    draw->AddRectFilledMultiColor(ImVec2(at.x + width * 0.6f, at.y + 2.0f * px), ImVec2(at.x + width, at.y + 4.0f * px),
                                  ImGui::GetColorU32(Ink::Accent), ImGui::GetColorU32(ImVec4(0, 0, 0, 0)),
                                  ImGui::GetColorU32(ImVec4(0, 0, 0, 0)), ImGui::GetColorU32(Ink::Accent));
    ImGui::Dummy(ImVec2(width, 14.0f * px));
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(Tr(label), &v);
    Store(value, v, changed);
}

// A combo over `count` labels storing an index or a value from `values`.
void Choice(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
            int count) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    std::vector<const char*> translated;
    translated.reserve(count);
    for (int i = 0; i < count; ++i) translated.push_back(Tr(labels[i]));
    if (ImGui::Combo(label, &current, translated.data(), count)) {
        Store(target, values ? values[current] : current, true);
    }
}

// Controller button names in the help text follow SPARTAN_GLYPHS (run.py sets xbox or nintendo when
// the glyph feature is on); unset is PlayStation. Read once: the environment is fixed for a run.
static const char* PadText(const char* playstation, const char* xbox, const char* nintendo) {
    static const char* style = std::getenv("SPARTAN_GLYPHS");
    if (!style) return playstation;
    return !std::strcmp(style, "xbox") ? xbox : !std::strcmp(style, "nintendo") ? nintendo : playstation;
}

// The note for the item under the mouse or the gamepad/keyboard focus, shown in the footer.
const char* footer_help = nullptr;

void Help(const char* text) {
    if (text && (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused())) {
        footer_help = Tr(text);
    }
}

// The F1 menu's rows (Longshot-like list): the name on the left, the value on the right in a box
// with arrows, On/Off as two halves, a percent bar under a value. The focused row has a red bar on
// its left and its value box in red. Up/Down move between rows, Left/Right (or the arrows, or a
// click) change the value, Confirm toggles or steps. One table column, so the tabs keep their
// BeginRows / EndTable pairs.
float menu_k = 1.0f; // base_scale times the menu size (Menu)

bool BeginRows(const char* id) {
    if (!ImGui::BeginTable(id, 1, ImGuiTableFlags_None)) {
        return false;
    }
    ImGui::TableSetupColumn("row", ImGuiTableColumnFlags_WidthStretch);
    return true;
}

float PadIcon(ImDrawList* dl, ImFont* font, ImVec2 c, float s, int face, bool swapped);
ImTextureData* LoadArt(const char* name);

// The size a line of text is drawn at: `size`, or smaller where it has no room for that (a long
// language in a narrow window).
float SizeInRoom(ImFont* font, float size, const char* text, float room) {
    const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    return width > room ? size * std::max(room / width, 0.6f) : size;
}

enum class RowKind { Toggle, Value, Action, Info };
struct RowInput {
    int step = 0;        // -1 / +1: Left / Right, or an arrow clicked
    int set = -1;        // a toggle: 0 Off, 1 On (a half clicked, Left/Right, Confirm)
    float drag = -1.0f;  // a bar held with the mouse: where on it, 0 to 1
    bool pressed = false;
};

RowInput MenuRow(const char* label, RowKind kind, const char* value, float fraction = -1.0f, bool on = false,
                 const char* help = nullptr) {
    RowInput in;
    const float k = menu_k;
    if (ImGui::GetCurrentTable()) { // a row of BeginRows, else (a command between tables) on its own
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
    }
    ImGui::PushID(label);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = 56.0f * k;
    const ImVec2 p1(p0.x + w, p0.y + h);
    bool focused = false, hovered = false, held = false;
    if (kind == RowKind::Info) {
        ImGui::Dummy(ImVec2(w, h));
    } else {
        in.pressed = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav); // pad and arrows reach it
        focused = ImGui::IsItemFocused();
        hovered = ImGui::IsItemHovered();
        held = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    }
    const bool disabled = ImGui::GetItemFlags() & ImGuiItemFlags_Disabled;
    Help(help);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto rgb = [](int r, int g, int b, float a = 1.0f) { return IM_COL32(r, g, b, int(a * 255.0f)); };
    const ImU32 red = ImGui::GetColorU32(Ink::AccentHi), line = ImGui::GetColorU32(Ink::Line);
    const ImU32 text = disabled ? ImGui::GetColorU32(Ink::Muted) : ImGui::GetColorU32(Ink::Text);
    dl->AddRectFilled(p0, p1, focused ? rgb(0x2a, 0x14, 0x15, 0.92f) : rgb(0x1d, 0x17, 0x17, 0.78f));
    dl->AddRect(p0, p1, focused ? red : hovered ? rgb(0x4a, 0x3a, 0x3a) : line, 0.0f, 0, std::max(1.0f, k));
    if (focused) dl->AddRectFilled(p0, ImVec2(p0.x + 5.0f * k, p1.y), red);
    ImFont* font = ImGui::GetFont();
    const float size = 18.0f * k;
    // The value box: 420 px at 1080p, at most 46 % of the row.
    const float vw = std::min(420.0f * k, w * 0.46f);
    const ImVec2 v0(p1.x - vw - 3.0f * k, p0.y + 3.0f * k), v1(p1.x - 3.0f * k, p1.y - 3.0f * k);
    dl->PushClipRect(p0, ImVec2(v0.x - 8.0f * k, p1.y), true);
    const float label_size = SizeInRoom(font, size, Tr(label), v0.x - p0.x - 32.0f * k);
    dl->AddText(font, label_size, ImVec2(p0.x + 24.0f * k, p0.y + (h - label_size) * 0.5f), focused ? IM_COL32_WHITE : text,
                Tr(label));
    dl->PopClipRect();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool clicked = in.pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (focused && !disabled) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) in.step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) in.step = 1;
    }
    const auto centred = [&](const char* s, float y, ImU32 col, float room) {
        const float its = SizeInRoom(font, size, s, room), tw = font->CalcTextSizeA(its, FLT_MAX, 0.0f, s).x;
        dl->AddText(font, its, ImVec2((v0.x + v1.x - tw) * 0.5f, y + (size - its) * 0.5f), col, s);
    };
    switch (kind) {
    case RowKind::Toggle: {
        // Off | On; the current half filled (red on the focused row).
        dl->AddRectFilled(ImVec2(v0.x - 2.0f * k, v0.y - 2.0f * k), ImVec2(v1.x + 2.0f * k, v1.y + 2.0f * k),
                          rgb(0x0d, 0x0b, 0x0b, 0.75f));
        const float mid = (v0.x + v1.x) * 0.5f;
        const char* names[2] = {Tr("Off"), Tr("On")};
        for (int half = 0; half < 2; ++half) {
            const ImVec2 a(half ? mid : v0.x, v0.y), b(half ? v1.x : mid, v1.y);
            const bool current = (half == 1) == on;
            if (current) dl->AddRectFilled(a, b, focused ? red : rgb(0x2a, 0x22, 0x22));
            const float its = SizeInRoom(font, size, names[half], b.x - a.x);
            const float tw = font->CalcTextSizeA(its, FLT_MAX, 0.0f, names[half]).x;
            dl->AddText(font, its, ImVec2((a.x + b.x - tw) * 0.5f, p0.y + (h - its) * 0.5f),
                        current ? IM_COL32_WHITE : ImGui::GetColorU32(Ink::Muted), names[half]);
        }
        if (clicked && mouse.x >= v0.x) in.set = mouse.x >= mid ? 1 : 0;
        else if (in.pressed) in.set = on ? 0 : 1;
        else if (in.step) in.set = in.step > 0 ? 1 : 0;
        break;
    }
    case RowKind::Action: {
        // A small button at the row's end, named by what it does.
        const char* name = Tr(value);
        const float bw = font->CalcTextSizeA(size, FLT_MAX, 0.0f, name).x + 40.0f * k;
        const ImVec2 b0(v1.x - bw, v0.y + 6.0f * k), b1(v1.x, v1.y - 6.0f * k);
        dl->AddRectFilled(b0, b1, focused ? red : rgb(0x0d, 0x0b, 0x0b, 0.75f));
        if (!focused) dl->AddRect(b0, b1, hovered ? rgb(0x4a, 0x3a, 0x3a) : line, 0.0f, 0, std::max(1.0f, k));
        dl->AddText(font, size, ImVec2(b0.x + 20.0f * k, p0.y + (h - size) * 0.5f), focused ? IM_COL32_WHITE : text,
                    name);
        break;
    }
    case RowKind::Value: {
        dl->AddRectFilled(v0, v1, focused ? rgb(0xa4, 0x16, 0x1a, 0.9f) : rgb(0x0d, 0x0b, 0x0b, 0.75f));
        if (!focused) dl->AddRect(v0, v1, line, 0.0f, 0, std::max(1.0f, k));
        const ImU32 chev = focused ? IM_COL32_WHITE : ImGui::GetColorU32(Ink::Muted);
        const float cy = (v0.y + v1.y) * 0.5f, a = 6.0f * k, arrows = 36.0f * k;
        dl->AddTriangleFilled(ImVec2(v0.x + 16.0f * k, cy), ImVec2(v0.x + 16.0f * k + a, cy - a),
                              ImVec2(v0.x + 16.0f * k + a, cy + a), chev);
        dl->AddTriangleFilled(ImVec2(v1.x - 16.0f * k, cy), ImVec2(v1.x - 16.0f * k - a, cy - a),
                              ImVec2(v1.x - 16.0f * k - a, cy + a), chev);
        const bool bar = fraction >= 0.0f;
        const float ty = bar ? cy - size * 0.5f - 5.0f * k : cy - size * 0.5f;
        dl->PushClipRect(ImVec2(v0.x + arrows, v0.y), ImVec2(v1.x - arrows, v1.y), true);
        centred(Tr(value), ty, focused ? IM_COL32_WHITE : text, v1.x - v0.x - arrows * 2.0f);
        dl->PopClipRect();
        // Between the two arrows a bar is dragged; the arrows step it.
        const float press_x = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left].x;
        const bool on_bar = bar && press_x > v0.x + arrows && press_x < v1.x - arrows;
        if (bar) {
            const float bw = std::min(290.0f * k, vw - 90.0f * k), bx = (v0.x + v1.x - bw) * 0.5f,
                        by = ty + size + 6.0f * k, f = std::clamp(fraction, 0.0f, 1.0f);
            if (held && on_bar && !disabled) in.drag = std::clamp((mouse.x - bx) / bw, 0.0f, 1.0f);
            const ImU32 fill = focused ? IM_COL32_WHITE : red;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + 2.0f * k), rgb(0xe6, 0xe0, 0xd8, 0.18f));
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw * f, by + 2.0f * k), fill);
            const ImVec2 knob(bx + bw * f, by + 1.0f * k);
            const float d = 4.5f * k;
            dl->AddQuadFilled(ImVec2(knob.x, knob.y - d), ImVec2(knob.x + d, knob.y), ImVec2(knob.x, knob.y + d),
                              ImVec2(knob.x - d, knob.y), fill);
        }
        if (clicked && press_x >= v0.x && !on_bar) in.step = press_x < (v0.x + v1.x) * 0.5f ? -1 : 1;
        break;
    }
    case RowKind::Info: {
        const float its = SizeInRoom(font, size, Tr(value), v1.x - v0.x - 12.0f * k);
        const float tw = font->CalcTextSizeA(its, FLT_MAX, 0.0f, Tr(value)).x;
        dl->PushClipRect(v0, v1, true);
        dl->AddText(font, its, ImVec2(v1.x - 12.0f * k - tw, p0.y + (h - its) * 0.5f),
                    ImGui::GetColorU32(Ink::Muted), Tr(value));
        dl->PopClipRect();
        break;
    }
    }
    ImGui::Dummy(ImVec2(w, 4.0f * k)); // the gap between rows
    ImGui::PopID();
    return in;
}

// A value stepped through `count` choices, clamped at the ends.
int Stepped(int index, int step, int count) {
    return std::clamp(index + step, 0, std::max(count - 1, 0));
}

void CheckRow(const char* label, std::atomic<bool>& value, const char* help = nullptr) {
    const RowInput in = MenuRow(label, RowKind::Toggle, nullptr, -1.0f, value, help);
    if (in.set >= 0) Store(value, in.set == 1, (in.set == 1) != value);
}

void ChoiceRow(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
               int count, const char* help = nullptr) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    const RowInput in = MenuRow(label, RowKind::Value, count ? labels[current] : "", -1.0f, false, help);
    if (in.step && count) {
        const int next = Stepped(current, in.step, count);
        if (next != current) Store(target, values ? values[next] : next, true);
    }
}

// The step of a slider row: about 20 steps across its range, at least 1.
int SliderStep(int lo, int hi) {
    return std::max(1, (hi - lo) / 20);
}

// A bar dragged to `drag` (0 to 1): the nearest step from lo.
int DraggedTo(float drag, int lo, int hi, int step) {
    return std::clamp(lo + int(std::lround(drag * float(hi - lo) / float(step))) * step, lo, hi);
}

void SliderRow(const char* label, std::atomic<int>& value, int lo, int hi, const char* format, const char* help,
               int step = 0) {
    const int v = value;
    char text[48];
    std::snprintf(text, sizeof(text), Tr(format), v);
    const RowInput in = MenuRow(label, RowKind::Value, text, hi > lo ? float(v - lo) / float(hi - lo) : 0.0f, false, help);
    const int by = step ? step : SliderStep(lo, hi);
    if (in.drag >= 0.0f || in.step) {
        const int next = in.drag >= 0.0f ? DraggedTo(in.drag, lo, hi, by) : std::clamp(v + in.step * by, lo, hi);
        Store(value, next, next != v);
    }
}

// A 0.1x to 100x multiplier, in the steps players use.
void MultiplierRow(const char* label, std::atomic<float>& value, const char* help) {
    static constexpr float kSteps[] = {0.1f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 5.0f, 10.0f, 25.0f, 50.0f, 100.0f};
    const float v = value;
    int current = 0;
    for (int i = 0; i < int(std::size(kSteps)); ++i) {
        if (std::abs(kSteps[i] - v) < std::abs(kSteps[current] - v)) current = i;
    }
    char text[24];
    std::snprintf(text, sizeof(text), "%gx", v);
    const RowInput in = MenuRow(label, RowKind::Value, text, -1.0f, false, help);
    if (in.step) {
        const int next = Stepped(current, in.step, int(std::size(kSteps)));
        value = SpartanOrbs::ClampMultiplier(kSteps[next]);
        dirty = true;
    }
}

// 30 to 240 FPS in steps of 10 (60 is the game's own rate).
void EngineFpsRow(std::atomic<int>& value, const char* help) {
    const int v = value;
    char text[24];
    std::snprintf(text, sizeof(text), "%d FPS", v);
    const float span = float(SpartanGraphics::MaxEngineFps - SpartanGraphics::MinEngineFps);
    const RowInput in = MenuRow("Engine frame rate", RowKind::Value, text,
                                (v - SpartanGraphics::MinEngineFps) / span, false, help);
    if (in.drag >= 0.0f || in.step) {
        const int lo = SpartanGraphics::MinEngineFps, hi = SpartanGraphics::MaxEngineFps;
        const int next = in.drag >= 0.0f ? DraggedTo(in.drag, lo, hi, 10) : std::clamp(v + in.step * 10, lo, hi);
        Store(value, SpartanGraphics::ParseEngineFps(next), next != v);
    }
}

void InfoRow(const char* label, const char* text) {
    MenuRow(label, RowKind::Info, text);
}

// A command as a row: its name on the left, a small button named `button` at the end; Confirm or a click runs it.
bool ActionRow(const char* label, const char* button, const char* help = nullptr) {
    return MenuRow(label, RowKind::Action, button, -1.0f, false, help).pressed;
}

// Gamma is kept in hundredths and shown as 2.20, stepped by 0.05.
void PictureGammaRow(std::atomic<int>& value, const char* help) {
    namespace G = SpartanGraphics;
    const int v = value;
    char text[16];
    std::snprintf(text, sizeof(text), "%.2f", v / 100.0f);
    const RowInput in = MenuRow("Gamma", RowKind::Value, text,
                                float(v - G::PictureGammaMin) / float(G::PictureGammaMax - G::PictureGammaMin), false, help);
    if (in.drag >= 0.0f || in.step) {
        const int next = in.drag >= 0.0f ? DraggedTo(in.drag, G::PictureGammaMin, G::PictureGammaMax, 5)
                                         : std::clamp(v + in.step * 5, G::PictureGammaMin, G::PictureGammaMax);
        Store(value, next, next != v);
    }
}

// Rows over plain values (the trophy options, the overlay items): true when the value changed.
bool ToggleRow(const char* label, bool& value, const char* help = nullptr) {
    const RowInput in = MenuRow(label, RowKind::Toggle, nullptr, -1.0f, value, help);
    if (in.set < 0 || (in.set == 1) == value) return false;
    value = in.set == 1;
    return true;
}

bool IndexRow(const char* label, int& index, const char* const* labels, int count, const char* help = nullptr) {
    const int current = std::clamp(index, 0, std::max(count - 1, 0));
    const RowInput in = MenuRow(label, RowKind::Value, count ? labels[current] : "", -1.0f, false, help);
    if (!in.step || !count) return false;
    const int next = Stepped(current, in.step, count);
    if (next == current) return false;
    index = next;
    return true;
}

bool FloatRow(const char* label, float& value, float lo, float hi, float step, const char* text, const char* help = nullptr) {
    const RowInput in = MenuRow(label, RowKind::Value, text, hi > lo ? (value - lo) / (hi - lo) : 0.0f, false, help);
    if (in.drag < 0.0f && !in.step) return false;
    const float next = in.drag >= 0.0f ? std::clamp(lo + std::round(in.drag * (hi - lo) / step) * step, lo, hi)
                                       : std::clamp(value + in.step * step, lo, hi);
    if (next == value) return false;
    value = next;
    return true;
}

void PictureRows(SpartanSettings::Values& s) {
    namespace G = SpartanGraphics;
    SliderRow("Brightness", s.picture_brightness, G::PictureBrightnessMin, G::PictureBrightnessMax, "%d",
              "Raises or lowers the black level, like a TV's Brightness; white stays white. 0 is the game as "
              "made. Use the game's own Brightness first. Seen when this menu closes, or at once with Keep the game running on.");
    SliderRow("Contrast", s.picture_contrast, G::PictureContrastMin, G::PictureContrastMax, "%d%%",
              "Spreads or narrows the tones around mid grey. 100% is the game as made. Seen when this menu "
              "closes, or at once with Keep the game running on.");
    // Native HDR draws from the unclipped float scene, where the SDR picture controls do not act.
    ImGui::BeginDisabled(s.hdr_native_active.load());
    SliderRow("Saturation", s.picture_saturation, G::PictureSaturationMin, G::PictureSaturationMax, "%d%%",
              s.hdr_native_active.load()
                  ? "Not used in native HDR: use the colour grading settings under HDR output."
                  : "Colour strength. 0% is black and white, 100% is the game as made, 200% doubles it. Seen when this "
                    "menu closes, or at once with Keep the game running on.");
    ImGui::EndDisabled();
    PictureGammaRow(s.picture_gamma,
                    "The display gamma the picture is shaped for: 2.20 is a PC monitor and the game as made, 2.40 "
                    "the TVs the game was made for (darker mid tones). Seen when this menu closes, or at once "
                    "with Keep the game running on.");
}

// Brightness 0, contrast 100%, saturation 100% and gamma 2.20 again; greyed out while they already are.
void PictureResetButton(SpartanSettings::Values& s) {
    namespace G = SpartanGraphics;
    const bool neutral = G::PictureNeutral(s.picture_brightness, s.picture_contrast, s.picture_gamma,
                                         s.picture_saturation);
    if (neutral) ImGui::BeginDisabled();
    if (ActionRow("Picture as made", "Restore", "Brightness 0, contrast 100%, saturation 100% and gamma 2.20: the picture exactly as the game draws it.")) {
        Store(s.picture_brightness, G::PictureBrightnessNeutral, true);
        Store(s.picture_contrast, G::PictureContrastNeutral, true);
        Store(s.picture_gamma, G::PictureGammaNeutral, true);
        Store(s.picture_saturation, G::PictureSaturationNeutral, true);
    }
    if (neutral) ImGui::EndDisabled();
}

const char* UpscalerLabel(int upscaler) {
    switch (upscaler) {
    case SpartanSettings::UpscalerFsr3: return "FSR 3.1";
    case SpartanSettings::UpscalerFsr3Ui: return "FSR 3.1 (native HUD and text)";
    case SpartanSettings::UpscalerFsr4: return "FSR 4";
    case SpartanSettings::UpscalerFsr411: return "FSR 4.1";
    case SpartanSettings::UpscalerTaa: return "TAA";
    case SpartanSettings::UpscalerXess: return "XeSS";
    default: return "";
    }
}

const Vulkan::Instance* overlay_instance = nullptr; // for the overlay's measurements

// The performance overlay's text with the current settings (also the menu's preview).
std::string OverlayText() {
    namespace P = SpartanPerfStats;
    const auto& s = SpartanSettings::Get();
    const unsigned items = s.overlay_items;
    if ((items & (P::Gpu | P::Cpu | P::Ram | P::Vram)) && overlay_instance) {
        P::Start(*overlay_instance);
    }
    static P::Sample sample; // imgui_mutex held
    if (const float frame_ms = overlay_frames.Take(s.overlay_interval); frame_ms > 0.0f) {
        sample = P::Latest();
        sample.fps = 1000.0f / frame_ms;
        sample.frame_ms = frame_ms;
        sample.game_fps = s.frame_generation != 0 ? s.fg_game_fps.load() : 0.0f;
        const SpartanFrameStats::Summary recent = SpartanFrameStats::Recent();
        sample.low1_fps = recent.low1_fps;
        sample.low01_fps = recent.low01_fps;
        sample.cpu_name = P::ShortCpuName(SpartanSystemInfo::Get().cpu);
    }
    sample.upscaler = UpscalerLabel(s.upscaler);
    const auto renderer = SpartanRenderer::state.load(std::memory_order_relaxed);
    sample.renderer = renderer == SpartanRenderer::State::Unknown  ? nullptr
                      : renderer == SpartanRenderer::State::Native ? "Native"
                                                                   : "Emulated";
    return P::Format(sample, items, s.overlay_layout == 0);
}

// What the System section and the report show: the start's reading (the output size is the game's
// picture, as in last_run.log's header; the window is the Display row) with the live upscaler.
SpartanSystemInfo::Info LiveSystemInfo() {
    SpartanSystemInfo::Info info = SpartanSystemInfo::Get();
    const char* upscaler = UpscalerLabel(SpartanSettings::Get().upscaler);
    info.upscaler = *upscaler ? upscaler : "off";
    using SpartanRenderer::State;
    if (const State state = SpartanRenderer::state.load(std::memory_order_relaxed); state != State::Unknown) {
        info.renderer = state == State::Native ? "Native" : "Emulated";
        info.renderer_note = state == State::Emulated && SpartanRenderer::Wanted() ? SpartanRenderer::Refusal() : "";
    }
    return info;
}

// Window thread (SDL's clipboard): hardware, settings and the end of last_run.log, no user name.
void CopyReport() {
    std::string log;
    const char* dir = std::getenv("SPARTAN_GPU_USER_DIR");
    if (FILE* file = std::fopen((std::string(dir && dir[0] ? dir : "user") + "/last_run.log").c_str(), "rb")) {
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        const long start = std::max(0L, size - 16384L);
        std::fseek(file, start, SEEK_SET);
        log.resize(size_t(size - start));
        log.resize(std::fread(log.data(), 1, log.size(), file));
        std::fclose(file);
    }
    const std::string report = SpartanSystemInfo::Report(LiveSystemInfo(), SpartanSystemInfo::SettingsLine(), log, 60,
                                                         SpartanSystemInfo::UserName());
    ShowNotice(Tr(SDL_SetClipboardText(report.c_str()) ? "Report copied: paste it in your issue."
                                                       : "The report could not be copied."));
}

constexpr const char* Unsupported = "Unavailable: game version or code signature mismatch.";

void LanguageRow(); // with the trophy texts, below
// A DualSense among the connected gamepads (its rows in Controller are shown only then).
bool DualSenseConnected() {
    int count = 0;
    SDL_JoystickID* pads = SDL_GetGamepads(&count);
    bool found = false;
    for (int i = 0; i < count && !found; ++i) found = SDL_GetGamepadTypeForID(pads[i]) == SDL_GAMEPAD_TYPE_PS5;
    SDL_free(pads);
    return found;
}

// The cheats in the order of SpartanSettings' cheats[] and F10 + 1 to 8 (8 is Automatic QTE).
constexpr const char* kCheatNames[] = {"Infinite health", "Infinite magic", "Infinite item meter",
                                       "Infinite Rage of Sparta", "Max red orbs", "Unlock Very Hard",
                                       "Infinite Double Jumps", "Automatic QTE"};
static_assert(std::size(kCheatNames) == SPARTAN_CHEAT_COUNT + 1);

void HealthSample(); // with the bars and numbers, below
// The bars and the damage numbers, with a sample of what is chosen.
void HealthRows(SpartanSettings::Values& s) {
    Separator("Health bars and damage");
    if (!BeginRows("##health")) return;
    ImGui::BeginDisabled(!s.actor_watch_supported.load());
    CheckRow("Enemy health bar", s.enemy_health_bar,
             s.actor_watch_supported.load() ? "Health of the enemies: over each one, or at the top for the last one hit." : Unsupported);
    ImGui::BeginDisabled(!s.enemy_health_bar);
    static const char* const places[] = {"Top of the screen", "Over the enemies"};
    ChoiceRow("Bar position", s.enemy_bar_place, places, nullptr, 2, s.enemy_bars_supported.load() ? nullptr : Unsupported);
    ImGui::BeginDisabled(s.enemy_bar_place != SpartanSettings::BarOver);
    static const char* const times[] = {"Always", "After a hit", "Locked enemy", "Bosses only"};
    ChoiceRow("Show the bars", s.enemy_bar_when, times, nullptr, 4,
              "Which enemies get a bar. Locked enemy: the one held by the target lock of the Over The Shoulder camera.");
    static const char* const distances[] = {"Near", "Medium", "Far", "No limit"};
    ChoiceRow("Bar distance", s.enemy_bar_distance, distances, nullptr, 4);
    static const char* const styles[] = {"Classic", "Slim", "Notched"};
    ChoiceRow("Bar style", s.enemy_bar_style, styles, nullptr, 3);
    ImGui::EndDisabled();
    static const char* const values[] = {"Nothing", "Numbers", "Percent"};
    ChoiceRow("Health in the bar", s.enemy_bar_value, values, nullptr, 3);
    ImGui::BeginDisabled(s.enemy_bar_place != SpartanSettings::BarOver);
    CheckRow("Enemy names", s.enemy_names, "The name over the bar, in the game's own words when it has them. An enemy the port does not know has none.");
    ImGui::EndDisabled();
    static const char* const colours[] = {"Red", "Gold", "Bronze", "Silver", "Platinum"};
    ChoiceRow("Bar colour", s.enemy_bar_colour, colours, nullptr, 5);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!s.enemy_bars_supported.load());
    CheckRow("Boss health bar", s.boss_health_bar,
             s.enemy_bars_supported.load() ? "A large bar at the bottom while a boss is in the fight, in place of the small one." : Unsupported);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!s.damage_numbers_supported.load());
    static const char* const numbers[] = {"Off", "Numbers", "Numbers and combo"};
    ChoiceRow("Damage numbers", s.damage_numbers, numbers, nullptr, 3,
              s.damage_numbers_supported.load()
                  ? "The health each weapon hit of Kratos takes jumps out of the enemy. With the combo, the total so far "
                    "stays on screen while the game counts hits."
                  : Unsupported);
    ImGui::EndDisabled();
    SliderRow("Size of bars and numbers", s.enemy_bar_scale, 50, 200, "%d%%", nullptr, 10);
    SliderRow("Opacity of bars and numbers", s.enemy_bar_opacity, 20, 100, "%d%%", nullptr, 5);
    ImGui::EndTable();
    HealthSample();
}

void GameTab(int part) {
    auto& s = SpartanSettings::Get();
    if (part == 3) {
        if (BeginRows("##language")) {
            LanguageRow();
            ImGui::EndTable();
        }
    }
    if (part == 6) {
        if (BeginRows("##cheats")) {
            static const char* const helps[] = {
                "Health stays full. Only Kratos is protected. Turning it off does not undo past refills.",
                "Magic stays full.", "The item meter (bow, Helios' head, boots) stays full.",
                "Rage of Sparta stays full.", "Red orbs stay at the maximum.",
                "Enable before opening New Game. Does not change an existing save difficulty.",
                "Repeat air jumps without landing. Turn off for normal movement."};
            for (unsigned cheat = 0; cheat < SPARTAN_CHEAT_COUNT; ++cheat) {
                const bool available = (s.cheats_supported.load() & (1u << cheat)) != 0;
                ImGui::BeginDisabled(!available);
                CheckRow(kCheatNames[cheat], s.cheats[cheat], available ? helps[cheat] : Unsupported);
                ImGui::EndDisabled();
            }
            ImGui::BeginDisabled(!s.qte_supported.load());
            CheckRow(kCheatNames[SPARTAN_CHEAT_COUNT], s.auto_qte,
                     s.qte_supported.load() ? "Quick-time prompts answer themselves: single presses, repeated "
                                              "presses, holds and stick rotations."
                                            : Unsupported);
            ImGui::EndDisabled();
            ImGui::EndTable();
        }

    }
    if (part == 4) {
        Separator("Controller");
        if (BeginRows("##controller")) {
            static const char* const glyph_labels[] = {"PlayStation", "Xbox", "Nintendo", "Keyboard", "Automatic"};
            ChoiceRow("Button icons", s.glyph_style, glyph_labels, nullptr, 5,
                      "The button icons the game shows. Automatic follows the last device used. Applied on restart.");
            SliderRow("Vibration", s.vibration, 0, 100, "%d%%",
                      "Strength of the controller's vibration. 0% turns it off.");
            SliderRow("Light bar brightness", s.light_bar_brightness, 0, 100, "%d%%",
                      "Brightness of the controller's light bar (DualShock 4 and DualSense). 0% turns it off.");
            static const char* const confirm_styles[] = {"Cross confirms, Circle cancels", "Circle confirms, Cross cancels"};
            ChoiceRow("Menu confirm button", s.menu_confirm_swap, confirm_styles, nullptr, 2,
                      "Which controller button confirms choices in save/load lists and confirmation dialogs.");
            SliderRow("Mouse prompt distance", s.mouse_prompt_distance, 16, 200, "%d px",
                      "With Joystick prompts on Adaptive mouse: how far the mouse moves for one step of a rotation.");
            static const char* const aim_styles[] = {"Relative", "Absolute"};
            ChoiceRow("Right stick style", s.mouse_aim_style, aim_styles, nullptr, 2,
                      "L2 aim with the mouse (Head of Helios, Bow of Apollo). Relative: the stick follows the "
                      "movement and goes back to neutral when the mouse stops. Absolute: the stick points from "
                      "where the mouse was when L2 was pressed to where it is.");
            SliderRow("Right stick sensitivity", s.mouse_aim_sensitivity, 10, 200, "%d%%",
                      "L2 aim with the mouse: lower needs more mouse movement for the same stick, higher less.");
            CheckRow("Keep mouse in window", s.mouse_lock,
                     "While you play, the mouse stays in the game window; this menu and other windows get it back.");
            ImGui::BeginDisabled(!s.free_camera_supported.load());
            CheckRow("Free camera", s.free_camera,
                     s.free_camera_supported.load()
                         ? "The right stick or the mouse turns the camera around Kratos (L1 + right stick evades). In "
                           "play, G on the keyboard or a tap of L3 switches it off and on (the game's camera, for "
                           "boss fights); QTEs and cuts go back to the game's camera."
                         : Unsupported);
            CheckRow("Over The Shoulder camera", s.shoulder_camera,
                     s.free_camera_supported.load()
                         ? "The camera stays close behind Kratos, over his shoulder, and the right stick or the mouse "
                           "turns it freely. G or a tap of L3 switches it off and on; QTEs, cutscenes and the largest "
                           "fights use the game's camera."
                         : Unsupported);
            CheckRow("Target lock", s.target_lock,
                     s.free_camera_supported.load()
                         ? "With the Over The Shoulder camera, T or a tap of R3 keeps the camera on an enemy; the right stick or "
                           "the mouse goes to the next one at that side."
                         : Unsupported);
            ImGui::EndDisabled();
            ImGui::EndTable();
        }

        if (DualSenseConnected()) {
            Separator("DualSense");
            if (BeginRows("##dualsense")) {
                CheckRow("Speaker", s.dualsense_speaker,
                         "The sounds the game makes for the controller's speaker play on the DualSense's own speaker "
                         "(USB only; a headset in the controller's jack gets them instead). Takes effect at the next start.");
                ImGui::BeginDisabled(!s.dualsense_speaker.load());
                SliderRow("Speaker gain", s.dualsense_speaker_gain, 0, 7, "%d",
                          "The DualSense speaker's own level, which the Windows volume does not reach. The controller beeps "
                          "at the new level when it changes.");
                ImGui::EndDisabled();
                CheckRow("Trigger click", s.dualsense_triggers,
                         "R2 gets a wall that gives way near the end of its travel.");
                CheckRow("Hit flash", s.dualsense_hitflash,
                         "The light bar flashes red when Kratos loses health.");
                CheckRow("QTE light bar", s.dualsense_qte,
                         "While a QTE prompt is up, the light bar blinks in the colour of its button, with a short "
                         "rumble at each new prompt.");
                CheckRow("Motion sensors", s.dualsense_motion,
                         "The controller's gyro and accelerometer are passed to the game.");
                CheckRow("Gyro aim", s.dualsense_gyroaim,
                         "While L2 is held, turning and tilting the controller moves the view. Includes Motion sensors.");
                ImGui::EndTable();
            }
        }

    }
    if (part == 5) {
        Separator("Audio");
        if (BeginRows("##audio")) {
            SliderRow("Volume", s.master_volume, SpartanSettings::MasterVolumeMin, SpartanSettings::MasterVolumeMax, "%d%%",
                      "Master volume of the game's audio. 100% is the game's own mix; more is louder, with a soft "
                      "limiter so loud scenes do not clip.");
            static const char* const speakers[] = {"Automatic", "Stereo", "5.1 surround", "7.1 surround"};
            ChoiceRow("Speakers", s.audio_channels, speakers, nullptr, SpartanSettings::AudioChannelsCount,
                      "Layout the game's 7.1 mix is sent in. Automatic follows your sound device: stereo, 5.1 or 7.1. "
                      "Applies from the next start.");
            ImGui::EndTable();
        }

    }
    if (part == 6) {
        Separator("Multipliers");
        if (ActionRow("Reset all to 1x", "Reset", "Every multiplier back to 1x (the game's normal values).")) {
            for (auto* m : {&s.red_orb_multiplier, &s.green_orb_multiplier, &s.blue_orb_multiplier,
                            &s.gold_orb_multiplier, &s.damage_dealt, &s.damage_taken}) {
                *m = 1.0f;
            }
            dirty = true;
        }
        if (BeginRows("##multipliers")) {
            const bool max_orbs = (s.cheats_supported.load() & (1u << 4)) && s.cheats[4].load();
            ImGui::BeginDisabled(!s.red_orbs_supported.load() || max_orbs);
            MultiplierRow("Red orbs", s.red_orb_multiplier,
                          !s.red_orbs_supported.load() ? Unsupported
                          : max_orbs ? "Turn off Max red orbs to use the multiplier."
                                     : "Red orbs gained. Orbs you have and prices stay the same.");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!s.orb_pickup_supported.load());
            const char* pickup = s.orb_pickup_supported.load() ? nullptr : Unsupported;
            MultiplierRow("Green orbs (health)", s.green_orb_multiplier,
                          pickup ? pickup : "Health from each green orb. The bar stays within its maximum.");
            MultiplierRow("Blue orbs (magic)", s.blue_orb_multiplier,
                          pickup ? pickup : "Magic from each blue orb. The bar stays within its maximum.");
            MultiplierRow("Gold orbs (Rage of Sparta)", s.gold_orb_multiplier,
                          pickup ? pickup : "Rage of Sparta from each gold orb. The bar stays within its maximum.");
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!s.damage_supported.load());
            const char* damage = s.damage_supported.load() ? nullptr : Unsupported;
            MultiplierRow("Damage dealt", s.damage_dealt, damage ? damage : "Damage Kratos does to enemies.");
            MultiplierRow("Damage taken", s.damage_taken, damage ? damage : "Damage Kratos takes.");
            ImGui::EndDisabled();
            ImGui::EndTable();
        }

    }
    if (part == 3) {
        Separator("HUD");
        if (BeginRows("##hud")) {
            CheckRow("Hide HUD (F7)", s.hud_hidden,
                     "Hides the game's HUD while you play, for screenshots and video. Comes back by itself while a "
                     "menu or a prompt is up. Subtitles and other text drawn with the HUD go too. Kept for the next start.");
            ImGui::EndTable();
        }
        HealthRows(s);
    }
}

// spartanport: one native-HDR setting (spartanport_hdr_settings.h): its label, slider or choice, range,
// format and tooltip, as RenoDX's own menus show it.
void HdrSettingRow(SpartanHdrSettings::Values& values, SpartanHdrSettings::Id id) {
    const auto& setting = SpartanHdrSettings::Settings[id];
    const char* help = setting.tooltip[0] ? setting.tooltip : nullptr;
    if (setting.IsChoice()) {
        const int count = setting.ChoiceCount();
        int current = std::clamp(int(std::lround(values[id])), 0, count - 1);
        if (IndexRow(setting.label, current, setting.labels.data(), count, help)) {
            values.value[id] = float(current);
            dirty = true;
        }
    } else {
        float v = values[id];
        char text[48];
        std::snprintf(text, sizeof(text), setting.format, v);
        if (FloatRow(setting.label, v, setting.min, setting.max, (setting.max - setting.min) / 50.0f, text, help)) {
            values.value[id] = SpartanHdrSettings::Clamp(setting, v);
            dirty = true;
        }
    }
}

// spartanport: everything HDR on one page (docs/HDR.md): the output, its brightness, and native HDR's
// RenoDX settings (Vanilla+ tone mapping, the game's grade, colour grading, the cutscene videos).
void HdrTab() {
    namespace G = SpartanGraphics;
    namespace H = SpartanHdrSettings;
    auto& s = SpartanSettings::Get();
    const bool hdr = s.hdr_active;
    const bool native = s.hdr_native_active;
    Separator("HDR output");
    if (!hdr) DisabledText("HDR output is off: turn on HDR in the launcher and in Windows, then restart.");
    if (BeginRows("##hdr")) {
        ImGui::BeginDisabled(!hdr);
        // Native HDR (docs/HDR.md): kept in float from the scene on, instead of the SDR picture expanded.
        CheckRow("Native HDR", s.hdr_native,
                 "The game's own highlights (fire, sky, light, magic) above white, with RenoDX's Vanilla+ "
                 "tone mapping, instead of the SDR picture expanded. White and everything below look as in "
                 "SDR. Applies on restart.");
        CheckRow("Match Windows HDR settings", s.hdr_auto,
                 "HDR brightness and UI Brightness follow Windows' SDR content brightness and HDR peak "
                 "brightness the display's own peak, as Windows reports them; a value Windows does not report "
                 "stays on its slider. Turned on, it applies on restart.");
        ImGui::BeginDisabled(s.hdr_auto && s.hdr_peak_known);
        SliderRow("HDR peak brightness", s.hdr_peak, G::HdrPeakMin, G::HdrPeakMax, "%d nits",
                  "Set it to your display's peak brightness, so the brightest parts keep their detail. "
                  "Seen when this menu closes, or at once with Keep the game running on.");
        ImGui::EndDisabled();
        ImGui::BeginDisabled(s.hdr_auto && s.hdr_paper_white_known);
        SliderRow("HDR brightness", s.hdr_paper_white, G::HdrPaperWhiteMin, G::HdrPaperWhiteMax, "%d nits",
                  "Where the game's white is shown, in nits: higher is brighter. 200 suits most rooms. "
                  "Seen when this menu closes, or at once with Keep the game running on.");
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::EndTable();
    }
    if (hdr && s.startup_hdr_native) {
        using Off = SpartanHdr::TargetsOff;
        const Off off = SpartanHdr::TargetsOffReason();
        if (off == Off::Upscaler) {
            DisabledText("Native HDR: highlights are limited to white while an upscaler runs. For full HDR set "
                         "Upscaler to Off (Graphics tab).");
        } else if (off == Off::ReducedScene) {
            DisabledText("Native HDR: highlights are limited to white below the native render resolution.");
        }
    } else if (hdr) {
        DisabledText("Native HDR is off: the SDR picture is expanded to HDR. The settings below need Native HDR "
                     "(restart after turning it on); Video Upscaling works either way.");
    }
    for (int section = 0; section <= int(H::Section::Video); ++section) {
        Separator(H::SectionNames[section]);
        if (section == int(H::Section::ToneMapping)) {
            DisabledText("Tone mapper: Vanilla+, the game's own tone map without its SDR clip, rolled off to "
                         "HDR peak brightness.");
        }
        ImGui::PushID(section);
        if (BeginRows("##hdr_settings")) {
            for (std::size_t id = 0; id < H::Count; ++id) {
                const auto& setting = H::Settings[id];
                if (int(setting.section) != section) {
                    continue;
                }
                const bool ui_follows = id == H::ToneMapUINits && s.hdr_auto && s.hdr_paper_white_known;
                ImGui::BeginDisabled((setting.native && !native) || ui_follows);
                HdrSettingRow(s.hdr_values, H::Id(id));
                ImGui::EndDisabled();
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }
    if (ActionRow("HDR defaults", "Reset", "Every HDR setting back to its default, except HDR brightness and peak brightness.")) {
        // As RenoDX's reset: brightness and peak stay the player's (they are on their own sliders above).
        s.hdr_values.Reset();
        dirty = true;
    }
}

void ImageTab(int part) {
    namespace G = SpartanGraphics;
    auto& s = SpartanSettings::Get();
    if (part == 0) {
        if (BeginRows("##display")) {
            ChoiceRow("Display mode", s.display_mode, G::DisplayModeNames.data(), nullptr, G::DisplayModeCount,
                      "Windowed, borderless window or exclusive fullscreen.");
            CheckRow("VSync", s.vsync, "Waits for the monitor: no tearing, a little more input delay.");
            // Monitor: automatic, then each screen SDL found (applied on restart).
            std::vector<int> monitors{-1};
            monitors.insert(monitors.end(), s.monitors.begin(), s.monitors.end());
            std::vector<std::string> monitor_names{Tr("Automatic")};
            for (std::size_t i = 1; i < monitors.size(); ++i) monitor_names.push_back(std::string(Tr("Monitor")) + " " + std::to_string(i));
            std::vector<const char*> monitor_labels;
            for (const auto& name : monitor_names) monitor_labels.push_back(name.c_str());
            ChoiceRow("Monitor", s.monitor, monitor_labels.data(), monitors.data(), int(monitors.size()),
                      "The screen the game opens on. Applied on restart.");
            // Aspect ratio: moves the render resolution to the nearest size of that shape (applied on restart).
            const std::vector<std::string> names = G::ResolutionNames();
            const int resolution = std::clamp(s.render_resolution.load(), 0, int(names.size()) - 1);
            std::vector<std::string> aspects;
            for (const auto& name : names) {
                const std::string a = G::AspectLabel(name);
                if (std::find(aspects.begin(), aspects.end(), a) == aspects.end()) aspects.push_back(a);
            }
            std::vector<const char*> aspect_labels;
            for (const auto& a : aspects) aspect_labels.push_back(a.c_str());
            int aspect = int(std::find(aspects.begin(), aspects.end(), G::AspectLabel(names[resolution])) - aspects.begin());
            if (IndexRow("Aspect ratio", aspect, aspect_labels.data(), int(aspect_labels.size()),
                         "The shape of the picture: picks the render resolution of that shape nearest to the one "
                         "chosen now. Applied on restart.")) {
                Store(s.render_resolution, G::NearestOfAspect(names, resolution, aspects[aspect]), true);
            }
            ImGui::EndTable();
        }
        Separator("Picture");
        if (BeginRows("##picture")) {
            PictureRows(s);
            ImGui::EndTable();
        }
        PictureResetButton(s);
    }
    const int iw = s.image_width, ih = s.image_height, ww = s.window_width, wh = s.window_height;
    const bool downscaling = iw > ww || ih > wh;
    // With an upscaler the switch also controls the upscaler's own sharpening, so it stays usable; the
    // strength slider belongs to the host RCAS pass, which needs the image and the window to match.
    // The port's own sharpening (TAA, FSR 3.1 with native HUD) follows the switch; the other upscalers
    // keep the upstream behaviour: the switch and the slider belong to the host pass only.
    const bool own_sharpening = SpartanSettings::OwnSharpening(s.upscaler);
    const bool rcas_host_blocked = s.rcas && !s.rcas_applied;
    const bool rcas_blocked = rcas_host_blocked && !own_sharpening;
    if (part == 1) {
        Separator("Anti-aliasing");
        if (BeginRows("##anti_aliasing")) {
            ChoiceRow("Anti-aliasing", s.anti_aliasing, G::AntiAliasingNames.data(), nullptr, G::AntiAliasingCount,
                      s.anti_aliasing != G::AaOff && !s.aa_applied
                          ? "Anti-aliasing is not active: this graphics card could not set it up."
                          : "Smooths jagged edges. FXAA is cheap and a little soft; SMAA keeps the picture sharper and "
                      "costs a bit more. Both also touch the HUD slightly.");
            ImGui::EndTable();
        }
        Separator("Sharpening");
        if (BeginRows("##scaling")) {
            ImGui::BeginDisabled(rcas_blocked);
            CheckRow("Sharpening (RCAS)", s.rcas,
                     rcas_blocked && downscaling ? "No effect: the game's image is larger than the window."
                     : rcas_blocked              ? "No effect: the game's image is smaller than the window."
                                                 : "Sharpens the final image.");
            ImGui::EndDisabled();
            // The strength also sets FSR's own sharpening (not the TAA's: it has its own slider below).
            const bool strength_usable = s.rcas && (!rcas_host_blocked || s.upscaler == SpartanSettings::UpscalerFsr3Ui);
            ImGui::BeginDisabled(!strength_usable);
            SliderRow("Sharpening strength", s.rcas_strength, 0, 100, "%d%%",
                      "How strong the sharpening is.");
            ImGui::EndDisabled();
            ImGui::EndTable();
        }
        Separator("Upscaling (applied on restart)");
        if (BeginRows("##upscaling")) {
            // The launcher's choices and order (options.rs UPSCALERS, PRESETS); the same values as the
            // Display menu's rows.
    #ifdef _WIN32
            static const char* const upscaler_labels[] = {"Off", "FSR 3.1", "FSR 3.1 (native HUD)", "FSR 4", "FSR 4.1", "TAA", "XeSS"};
            static const int upscaler_values[] = {SpartanSettings::UpscalerOff, SpartanSettings::UpscalerFsr3,
                                                  SpartanSettings::UpscalerFsr3Ui, SpartanSettings::UpscalerFsr4,
                                                  SpartanSettings::UpscalerFsr411,
                                                  SpartanSettings::UpscalerTaa, SpartanSettings::UpscalerXess};
    #else
            static const char* const upscaler_labels[] = {"Off", "FSR 3.1", "FSR 3.1 (native HUD)", "FSR 4", "TAA"};
            static const int upscaler_values[] = {SpartanSettings::UpscalerOff, SpartanSettings::UpscalerFsr3,
                                                  SpartanSettings::UpscalerFsr3Ui, SpartanSettings::UpscalerFsr4,
                                                  SpartanSettings::UpscalerTaa};
    #endif
            ChoiceRow("Upscaler", s.upscaler, upscaler_labels, upscaler_values, int(std::size(upscaler_values)),
                      SpartanSettings::IsFsr4(s.upscaler) && s.fsr4_problem.load()
                          ? "Unavailable; using FSR 3.1"
                          : "FSR 3.1 (native HUD) keeps the game at 1920x1080 so the HUD, text and loading screens are "
                      "not stretched, and has the port's own sharpening. FSR 4.1 needs an AMD Radeon with "
                      "Adrenalin 26.10.1 or newer.");
            // Each preset's render size at the chosen Render resolution, before the restart too.
            // Low to high, so right raises the quality like every other row.
            static const int preset_values[] = {SpartanSettings::UltraPerformance, SpartanSettings::Performance,
                                                SpartanSettings::Balanced, SpartanSettings::Quality,
                                                SpartanSettings::UltraQuality, SpartanSettings::NativeAA};
            const auto names = G::ResolutionNames();
            const auto& name = names[std::clamp(s.render_resolution.load(), 0, int(names.size()) - 1)];
            const auto [ow, oh] = name == "native" ? std::pair{1920, 1080} : G::ResolutionSize(name);
            static std::string preset_text[std::size(preset_values)];
            static const char* preset_labels[std::size(preset_values)];
            for (size_t i = 0; i < std::size(preset_values); ++i) {
                const auto [w, h] = SpartanSettings::UpscaleRenderSize(preset_values[i], ow, oh);
                preset_text[i] = std::string(SpartanSettings::PresetName(preset_values[i])) + " (" +
                                 std::to_string(w) + "x" + std::to_string(h) + ")";
                preset_labels[i] = preset_text[i].c_str();
            }
            ImGui::BeginDisabled(s.upscaler == SpartanSettings::UpscalerOff);
            // These run at the game's own size (RenderPreset).
            ImGui::BeginDisabled(SpartanSettings::NeedsLivePath(s.upscaler));
            ChoiceRow("Quality preset", s.preset, preset_labels, preset_values, int(std::size(preset_values)),
                      "Share of the Render resolution the game renders at; the upscaler rebuilds the full "
                      "Render resolution. Lower renders faster.");
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            // AMD FSR frame generation switches live and works from the frame shown, with or without an upscaler.
            const char* fg_labels[SpartanSettings::FrameGenerationChoiceCount];
            for (int i = 0; i < SpartanSettings::FrameGenerationChoiceCount; ++i) {
                fg_labels[i] = SpartanSettings::FrameGenerationChoices[i].label;
            }
            const int fg_shown = SpartanSettings::FrameGenerationIndex(s.frame_generation, s.frame_generation_frames);
            static std::atomic<int> fg_choice;
            fg_choice = fg_shown;
            ChoiceRow("Frame generation", fg_choice, fg_labels, nullptr, SpartanSettings::FrameGenerationChoiceCount,
                      "Generated frames between the game's own: 2x, 3x or 4x the frames on screen. "
                      "AMD FSR: any graphics card, applied at once.");
            if (fg_choice != fg_shown) {
                const auto& choice = SpartanSettings::FrameGenerationChoices[fg_choice];
                s.frame_generation = choice.mode;
                s.frame_generation_frames = choice.frames;
            }
            ImGui::EndTable();
        }
        Separator("Effects");
        if (BeginRows("##effects")) {
            CheckRow("Motion blur", s.motion_blur,
                     "The game's own motion blur on fast moving objects and the camera. Off removes it.");
            CheckRow("Depth of field", s.depth_of_field,
                     "The game's own blur of distant objects, strongest in cutscenes. Off keeps the whole picture sharp.");
            const uint32_t supported = s.graphics_supported.load();
            ImGui::BeginDisabled(!(supported & (1u << SPARTAN_GRAPHICS_BLOOM)));
            CheckRow("Bloom", s.bloom, supported & (1u << SPARTAN_GRAPHICS_BLOOM)
                                           ? "The game's glow around bright lights and fire. Off gives a flatter, sharper picture."
                                           : Unsupported);
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!(supported & (1u << SPARTAN_GRAPHICS_SHADOWS)));
            CheckRow("Shadows", s.shadows, supported & (1u << SPARTAN_GRAPHICS_SHADOWS)
                                               ? "The game's shadows. Off is faster on weak graphics cards."
                                               : Unsupported);
            ImGui::EndDisabled();
            // Stored 0 = High; shown low to high so right raises the quality like every other row.
            static const char* const quality_labels[] = {"Very Low", "Low", "Medium", "High"};
            static const int quality_values[] = {3, 2, 1, 0};
            static_assert(std::size(quality_values) == SpartanSettings::TextureQualityCount);
            ChoiceRow("Texture quality", s.texture_quality, quality_labels, quality_values,
                      SpartanSettings::TextureQualityCount,
                      "High is the game's own. Each step lower reads textures one size smaller: less video memory, "
                      "blurrier surfaces.");
            ImGui::EndTable();
        }
        Separator("Textures (applied on restart)");
        if (BeginRows("##textures")) {
            static const char* const anisotropy_labels[] = {"Game default", "2x", "4x", "8x", "16x"};
            ChoiceRow("Anisotropic filtering", s.anisotropy, anisotropy_labels, G::Anisotropies.data(),
                      int(G::Anisotropies.size()),
                      "Sharper floors and walls seen at an angle. Little cost on most GPUs.");
            ImGui::EndTable();
        }
        Separator("Camera");
        if (BeginRows("##camera")) {
            SliderRow("Field of view", s.fov_scale, G::FovScaleMin, G::FovScaleMax, "%d%%",
                      "Widens or narrows the world's view at any render size, on the next frame. The HUD keeps its size. 100% is the game's own.");
            ImGui::EndTable();
        }
        Separator("HUD (applied on restart)");
        if (BeginRows("##hud")) {
            SliderRow("HUD scale", s.hud_scale, G::HudScaleMin, G::HudScaleMax, "%d%%",
                      "Size of the combat HUD and the button prompts, kept in the screen's corners. 100% is the game's own.");
            CheckRow("Centered HUD", s.hud_centered,
                     "Wider than 16:9: the combat HUD stays in the 16:9 middle of the screen instead of the far corners.");
            ImGui::EndTable();
        }
        // Last in the tab: they come and go with the upscaler, and must not move its row.
        if (SpartanSettings::IsTaa(s.upscaler)) {
            const bool xess = s.upscaler == SpartanSettings::UpscalerXess;
            Separator(xess ? "XeSS" : "TAA look");
            DisabledText(s.temporal_applied ? "Temporal anti-aliasing is running."
                                            : "Temporal anti-aliasing is selected but not running (see last_run.log).");
            if (xess) {
                if (BeginRows("##xess_look")) {
                    if (const char* problem = s.xess_problem) InfoRow("XeSS status", problem);
                    SliderRow("Texture detail", s.taa_lod, 0, 150, "%d%%",
                              "Sharper textures (a negative mip bias, in percent of one level): XeSS turns the "
                              "extra detail into a clean picture. Higher: more detail, more shimmer. Default 80%.");
                    SliderRow("Moving objects", s.xess_objects, 0, 100, "%d%%",
                              "How much XeSS distrusts its history on characters and objects (a mask from the "
                              "game's stencil). Higher: less ghosting behind them, rougher edges. 0% = off. "
                              "Default 95%.");
                    SliderRow("Sharpening", s.xess_sharpen, 0, 200, "%d%%",
                              "Sharpening after XeSS, separate from the Sharpening (RCAS) switch above. 0% = off. "
                              "Default 145%.");
                    ImGui::EndTable();
                }
            }
            if (!xess && BeginRows("##taa_look")) {
                SliderRow("History on still picture", s.taa_static, 0, 99, "%d%%",
                          "Higher: smoother edges on a still picture, a little more trail. Default 99%.");
                SliderRow("History on moving picture", s.taa_moving, 0, 99, "%d%%",
                          "Higher: smoother while the camera moves, more blur and trail. Default 55%.");
                SliderRow("Colour tolerance", s.taa_tolerance, 30, 300, "%d%%",
                          "Lower: less trail and ghosting, more flicker. Default 175%.");
                SliderRow("Moving objects", s.taa_objects, 0, 100, "%d%%",
                          "How much history a moving character or object loses. Higher: less ghosting there, "
                          "rougher edges. Default 55%.");
                SliderRow("Texture detail", s.taa_lod, 0, 150, "%d%%",
                          "Sharper textures (a negative mip bias, in percent of one level): the accumulation "
                          "turns the extra detail into a clean picture. Higher: more detail, more shimmer. "
                          "Default 80%.");
                SliderRow("Moving object edges", s.taa_spatial, 0, 100, "%d%%",
                          "Smooths the stair-stepped edges of moving characters, where the history is refused: "
                          "a spatial filter on those pixels only. Higher: smoother, slightly softer. Default 55%.");
                CheckRow("Debug view (history)", s.taa_debug,
                         "Shows where the history is used: red = rejected by depth, green = lost to colour "
                         "change, blue = history weight used. For bug reports; not saved.");
                SliderRow("TAA sharpening", s.taa_sharpen, 0, 200, "%d%%",
                          "Sharpening after the accumulation, separate from the Sharpening (RCAS) switch above. 0% = off. Default 130%.");
                ImGui::EndTable();
            }
        }
        if (s.upscaler == SpartanSettings::UpscalerFsr3Ui) {
            Separator("FSR 3.1 look");
            if (BeginRows("##fsr_look")) {
                SliderRow("Texture detail", s.fsr_lod, 0, 150, "%d%%",
                          "Sharper textures (a negative mip bias, in percent of one level) on top of FSR's own: "
                          "the accumulation turns the extra detail into a clean picture. Higher: more detail, "
                          "more shimmer. Default 0%.");
                SliderRow("Moving objects", s.fsr_objects, 0, 100, "%d%%",
                          "How much FSR distrusts its history on characters and objects. Higher: less ghosting "
                          "behind them, rougher edges. Lower: smoother but more trails. Default 100%.");
                ImGui::EndTable();
            }
        }
        DisabledText("F12 saves a screenshot to the user\\screenshots folder.");
    }
    if (part == 2) {
        Separator("Information");
        if (BeginRows("##image_info")) {
            char text[96];
            // The game's own render size: smaller than the game image when an upscaler preset scales it.
            const auto [rw, rh] = SpartanSettings::PictureSize();
            std::snprintf(text, sizeof(text), "%d x %d", rw, rh);
            InfoRow("Render resolution", text);
            InfoRow("Upscaler", s.upscaler ? UpscalerLabel(s.upscaler) : "Off");
            if (const char* problem = s.fsr4_problem.load()) InfoRow("Upscaler status", problem);
            if (s.frame_generation == 0) InfoRow("Frame generation", "Off");
            else if (const char* problem = s.fg_problem.load()) InfoRow("Frame generation", problem);
            else if (const char* status = s.fg_status.load()) InfoRow("Frame generation", status);
            std::snprintf(text, sizeof(text), "%d x %d", iw, ih);
            InfoRow("Game image", text);
            std::snprintf(text, sizeof(text), "%d x %d", ww, wh);
            InfoRow("Window", text);
            const bool upscaler_sharpens = s.rcas && own_sharpening;
            InfoRow("Sharpening", s.rcas_applied ? "applied"
                                  : upscaler_sharpens ? "applied by the upscaler" : "not applied");
            ImGui::EndTable();
        }
    }
}

void PerformanceTab() {
    namespace G = SpartanGraphics;
    auto& s = SpartanSettings::Get();
    Separator("Live");
    if (BeginRows("##live")) {
        // Unlimited: the limit and the engine rate follow the real frame rate, so both are locked.
        const bool unlimited = SpartanSettings::EngineFpsUnlimited();
        if (unlimited) ImGui::BeginDisabled();
        static const char* const fps_labels[] = {"30", "60", "100", "120", "144", "180", "240", "Unlimited"};
        ChoiceRow("Frame rate limit", s.fps_limit, fps_labels, G::FpsLimits.data(), int(G::FpsLimits.size()),
                  "Caps the frame rate. The engine frame rate (below) is the highest it can go.");
        EngineFpsRow(s.engine_fps,
                     s.applied_engine_fps <= 60 && s.engine_fps > 60
                         ? "60 FPS: the frame rate patch is not available for this game build"
                         : "The highest frame rate the game itself runs at, from 30 to 240. 60 for spots that break above "
                     "it (a ledge Kratos cannot cross, a button-mash prompt). Hold R3 and press R1 or L1, or hold F9 "
                     "and press Right or Left: 5 FPS up or down.");
        if (unlimited) ImGui::EndDisabled();
        CheckRow("High Frame Rate Physics Fix", s.auto_safe_fps,
                 "At high frame rates the engine runs at 60 while a quick-time prompt is on screen or during "
                 "the Cronos blade pull, then goes back to the engine frame rate. The saved rate does not change.");
        const int limit = unlimited ? 0 : s.fps_limit.load(); // unlimited locks the limit to none
        const int effective = G::EffectiveFps(limit, SpartanSettings::EngineFpsNow());
        char effective_text[48]; // always shown: a row that comes and goes moves the ones after it
        std::snprintf(effective_text, sizeof(effective_text),
                      limit == 0 || effective < limit ? Tr("%d FPS (engine frame rate)") : "%d FPS", effective);
        InfoRow("Effective limit", effective_text);
        static const char* const queued_labels[] = {"1 (lowest latency)", "2", "Unlimited"};
        ChoiceRow("Frames queued", s.frames_queued, queued_labels, G::FramesQueued.data(),
                  int(G::FramesQueued.size()), "More frames queued: steadier FPS, slower response to input.");
        CheckRow("Compile new shaders in the background", s.async_shaders,
                 "Fewer stutters in new areas; an object or effect may appear a moment later.");
        ImGui::EndTable();
    }
    Separator("Applied on restart");
    if (BeginRows("##restart")) {
        // The built-in sizes, then those of the enabled mods' patch files (ultrawide, for one).
        // The same labels as the launcher (graphics_options.resolution_label): name, exact size, aspect ratio.
        static const char* const builtin_labels[] = {
            "Native · 1920 × 1080 · 16:9", "480p · 854 × 480 · 16:9",
            "720p · 1280 × 720 · 16:9", "900p · 1600 × 900 · 16:9",
            "1440p · 2560 × 1440 · 16:9",
            "1800p · 3200 × 1800 · 16:9", "4K · 3840 × 2160 · 16:9",
            "2560 × 1080 · 21:9 (beta)", "3440 × 1440 · 21:9",
            "3840 × 1600 · 21:9", "5120 × 1440 · 32:9",
            "1920 × 1200 · 16:10", "2560 × 1600 · 16:10",
            "1280 × 800 · 16:10", "1440 × 900 · 16:10",
            "1360 × 768 · 16:9",
            "1280 × 960 · 4:3", "1440 × 1080 · 4:3 (beta)", "1920 × 1440 · 4:3",
            "2048 × 1536 · 4:3 (beta)", "2560 × 1920 · 4:3 (beta)", "5120 × 2160 · 21:9",
            "2880 × 1800 · 16:10 (beta)", "5120 × 2880 · 16:9 (beta)", "11520 × 2160 · 48:9 (beta)",
            "8K · 7680 × 4320 · 16:9 (beta)",
            "1080 × 1920 · 9:16 (beta)", "1200 × 1920 · 5:8 (beta)", "1080 × 1440 · 3:4 (beta)"};
        static_assert(std::size(builtin_labels) == G::Resolutions.size());
        const std::vector<std::string> resolution_names = G::ResolutionNames();
        std::vector<const char*> resolution_labels;
        for (std::size_t i = 0; i < resolution_names.size(); ++i) {
            resolution_labels.push_back(i < G::Resolutions.size() ? builtin_labels[i] : resolution_names[i].c_str());
        }
        ChoiceRow("Render resolution", s.render_resolution, resolution_labels.data(), nullptr,
                  int(resolution_labels.size()), "The resolution the game draws at. Higher is sharper and slower.");
        CheckRow("Game reads GPU data without waiting", s.stale_readback,
                 "Big FPS gain. Switch it off if lighting or objects look wrong.");
        CheckRow("Deferred GPU readbacks", s.deferred_readback,
                 "Fewer waits for the GPU. Switch it off if textures or shadows look wrong.");
        CheckRow("Unlimited engine frame rate", s.engine_fps_unlimited,
                 "The engine frame rate follows the real frame rate, past 240, keeping the game at normal speed. "
                 "Locks the frame rate limit and the engine frame rate. Needs Apply and restart.");
        ImGui::EndTable();
    }
}

void OverlayTab(int part) {
    namespace P = SpartanPerfStats;
    auto& s = SpartanSettings::Get();
    if (part == 2) {
        if (BeginRows("##overlay_on")) {
            CheckRow("Show overlay", s.show_fps, "The performance overlay in a corner of the screen.");
            ImGui::EndTable();
        }
        ImGui::BeginDisabled(!s.show_fps);
        Separator("What to show");
        if (ImGui::BeginTable("##overlay_items", 2)) {
            // Fixed shares: a long preview text took the names' width.
            ImGui::TableSetupColumn("items", ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("preview", ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableNextColumn();
            const float items_top = ImGui::GetCursorPosY();
            static const char* const names[] = {"FPS", "Frametime", "Upscaler", "GPU (name and use)", "CPU (name and use)",
                                                "RAM (game / total)", "VRAM (used / available)", "1% and 0.1% lows",
                                                "Renderer (native or emulated)"};
            for (unsigned item = 0; item < std::size(names); ++item) {
                const unsigned bit = 1u << item;
                bool on = (s.overlay_items & bit) != 0;
                if (ToggleRow(names[item], on)) {
                    s.overlay_items = on ? (s.overlay_items | bit) : (s.overlay_items & ~bit);
                    dirty = true;
                }
            }
            const float items_h = ImGui::GetCursorPosY() - items_top;
            ImGui::TableNextColumn();
            DisabledText("Preview");
            // As tall as the items beside it, whatever its text and size: the rows below stay put.
            ImGui::BeginChild("##preview", ImVec2(0, items_h - ImGui::GetTextLineHeightWithSpacing() * 2.0f),
                              ImGuiChildFlags_Borders);
            ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
            const std::string text = OverlayText();
            UiText(text.empty() ? "(nothing selected)" : text.c_str());
            ImGui::SetWindowFontScale(1.0f);
            ImGui::EndChild();
            ImGui::EndTable();
        }
        Separator("Appearance");
        if (BeginRows("##appearance")) {
            SliderRow("Font size", s.overlay_scale, 50, 300, "%d%%", "Size of the overlay text.");
            static const char* const corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
            ChoiceRow("Corner", s.overlay_corner, corners, nullptr, 4, "Where the overlay sits.");
            SliderRow("Background opacity", s.overlay_opacity, 0, 100, "%d%%", "0% is no background.");
            static const char* const layouts[] = {"One line", "One item per line"};
            ChoiceRow("Layout", s.overlay_layout, layouts, nullptr, 2, "Items side by side or stacked.");
            float interval = s.overlay_interval;
            char seconds[16];
            std::snprintf(seconds, sizeof(seconds), "%.1f s", interval);
            if (FloatRow("Update interval", interval, SpartanSettings::OverlayIntervalMin, SpartanSettings::OverlayIntervalMax,
                         0.1f, seconds, "How often the numbers of the overlay change.")) {
                s.overlay_interval = interval;
                dirty = true;
            }
            ImGui::EndTable();
        }
        ImGui::EndDisabled();
    }
    if (part == 7) {
        Separator("About");
        if (BeginRows("##about")) {
            const auto& elf = Common::ElfInfo::Instance();
            char text[160];
            std::snprintf(text, sizeof(text), "%.*s v%.*s", int(elf.GameSerial().size()), elf.GameSerial().data(),
                          int(elf.AppVer().size()), elf.AppVer().data());
            InfoRow("Game", text);
            const u32 total = background_total;
            if (total) {
                std::snprintf(text, sizeof(text), Tr("loading %u%%"), u32(u64(background_done) * 100 / total));
            } else {
                std::snprintf(text, sizeof(text), "%s", Tr("ready"));
            }
            InfoRow("Shader cache", text);
            ImGui::EndTable();
        }
        Separator("System");
        if (BeginRows("##system")) {
            for (const auto& [label, value] : SpartanSystemInfo::Rows(LiveSystemInfo(), Tr)) {
                InfoRow(label, value.c_str());
            }
            ImGui::EndTable();
        }
        if (ActionRow("Copy report", "Copy", "Hardware, settings and the end of last_run.log, ready to paste in an issue. Your Windows user name is "
             "left out.")) {
            report_wanted = true;
        }
        // What the game's code lets the port reach in this game version (a version or region the hooks
        // do not recognise has fewer): not whether a feature is on, which each tab sets.
        Separator("Supported features");
        ImGui::PushTextWrapPos(0.0f);
        DisabledText("What this game version can use. Each one is turned on or off in its own tab.");
        ImGui::PopTextWrapPos();
        if (BeginRows("##features")) {
            const std::pair<const char*, bool> features[] = {
                {"Cheats", s.cheats_supported.load() != 0}, {"Red orbs", s.red_orbs_supported.load()},
                {"Orb pickups", s.orb_pickup_supported.load()}, {"Damage", s.damage_supported.load()},
                {"Enemy health bar", s.actor_watch_supported.load()}, {"Damage numbers", s.damage_numbers_supported.load()}, {"Automatic QTE", s.qte_supported.load()},
            };
            for (const auto& [name, on] : features) {
                InfoRow(name, on ? "supported" : "not supported");
            }
            ImGui::EndTable();
        }
    }
}

// Startup options changed since this launch (applied by "Apply and restart").
int RestartChanges() {
    const auto& s = SpartanSettings::Get();
    return (s.render_resolution != s.startup_render_resolution) +
           (s.monitor != s.startup_monitor) + (s.hdr != s.startup_hdr) +
           (s.deferred_readback != s.startup_deferred_readback) + (s.stale_readback != s.startup_stale_readback) +
           (s.anisotropy != s.startup_anisotropy) + (s.preset != s.startup_preset) +
           (s.glyph_style != s.startup_glyph_style) + (s.hud_centered != s.startup_hud_centered) +
           (s.hud_scale != s.startup_hud_scale) + (s.engine_fps_unlimited != s.startup_engine_fps_unlimited) +
           ((s.upscaler == SpartanSettings::UpscalerOff) != (s.startup_upscaler == SpartanSettings::UpscalerOff) ||
            SpartanSettings::NeedsLivePath(s.upscaler) != SpartanSettings::NeedsLivePath(s.startup_upscaler) ||
            SpartanSettings::NeedsXessRestart(s.upscaler, s.startup_upscaler));
}

// The MENU tab: the menu itself. Keep the game running is Pause the game turned around.
void MenuTab() {
    auto& s = SpartanSettings::Get();
    if (BeginRows("##menu_look")) {
        bool running = !s.pause_game;
        if (ToggleRow("Keep the game running", running,
                      "On: the game keeps going behind this menu and the trophy list. Off: it waits for you.")) {
            Store(s.pause_game, !running, true);
        }
        SliderRow("Menu opacity", s.menu_opacity, 30, 100, "%d%%", "How much of the game shows through the menu.", 5);
        SliderRow("Menu size", s.menu_size, 60, 100, "%d%%", "The whole menu, text included, from the top left corner.", 5);
        ImGui::EndTable();
    }
}

bool confirming_restart = false; // the Apply and restart question is open: the back button answers it

// The F1 menu over the whole screen: the brand bar with the tabs on top, the open tab's rows on the
// left (at most half the screen), the keys in the bar below. Menu opacity fades the bars and the
// panel; menu size scales all of it, text included, from the top left corner.
void Menu() {
    static ImTextureData* emblem = LoadArt("spartanport.png");
    auto& s = SpartanSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float W = viewport->Size.x, H = viewport->Size.y, ox = viewport->Pos.x, oy = viewport->Pos.y;
    const float size = std::clamp(s.menu_size.load(), 60, 100) / 100.0f;
    const float a = std::clamp(s.menu_opacity.load(), 30, 100) / 100.0f;
    const float k = base_scale * size;
    menu_k = k;
    const bool swapped = s.menu_confirm_swap.load(std::memory_order_relaxed) != 0;

    constexpr int TabCount = 8;
    static const char* const tabs[TabCount] = {"Display", "Graphics", "Performance", "Game",
                                               "Controls", "Audio",    "Cheats",      "Menu"};
    bool keep_open = true;
    if (!ImGui::GetIO().WantTextInput && !confirming_restart) {
        const int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                         : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false)
                             ? -1
                             : 0;
        if (step) requested_tab = (s.menu_tab + step + TabCount) % TabCount;
        if (ImGui::IsKeyPressed(swapped ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false)) {
            keep_open = false;
        }
    }
    if (requested_tab >= 0) {
        s.menu_tab = requested_tab;
        dirty = true;
        requested_tab = -1;
    }
    const int open = std::clamp(s.menu_tab.load(), 0, TabCount - 1);

    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool shown = ImGui::Begin("##menu", nullptr,
                                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                                        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    if (!shown) {
        ImGui::End();
        return;
    }
    footer_help = nullptr;
    const bool appearing = ImGui::IsWindowAppearing();
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32(0, 0, 0, 0)); // the rows draw their own focus
    // The text follows the menu size too.
    ImGui::PushFont(nullptr, ImGui::GetFontSize() / ImGui::GetStyle().FontScaleMain * size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto rgba = [](int r, int g, int b, float alpha) { return IM_COL32(r, g, b, int(alpha * 255.0f)); };
    ImFont* body = ImGui::GetFont();
    ImFont* display = title_font && !SpartanUi::cjk ? title_font : body;
    const ImU32 text = ImGui::GetColorU32(Ink::Text), muted = ImGui::GetColorU32(Ink::Muted),
                line = ImGui::GetColorU32(Ink::Line), gold = rgba(0xb8, 0x86, 0x2b, 1.0f),
                red = ImGui::GetColorU32(Ink::AccentHi), bar = rgba(0x0d, 0x0b, 0x0b, a * 0.95f);
    const float px = std::max(1.0f, k);
    const float kb = base_scale; // the brand bar keeps its size whatever the menu size
    const float bar_h = 64.0f * kb, top = oy + bar_h, bottom = oy + H - 52.0f * k;

    // The game behind: darker at the top and the bottom, and all over while it is paused.
    if (s.pause_game) dl->AddRectFilled(ImVec2(ox, oy), ImVec2(ox + W, oy + H), rgba(6, 5, 5, 0.45f * a));
    const float fade = H * 0.3f;
    dl->AddRectFilledMultiColor(ImVec2(ox, oy), ImVec2(ox + W, oy + fade), rgba(13, 11, 11, a * 0.55f),
                                rgba(13, 11, 11, a * 0.55f), rgba(13, 11, 11, 0.0f), rgba(13, 11, 11, 0.0f));
    dl->AddRectFilledMultiColor(ImVec2(ox, oy + H - fade), ImVec2(ox + W, oy + H), rgba(13, 11, 11, 0.0f),
                                rgba(13, 11, 11, 0.0f), rgba(13, 11, 11, a * 0.55f), rgba(13, 11, 11, a * 0.55f));

    // The brand bar: the launcher's icon and SPARTANPORT, then the tabs between the shoulder buttons,
    // spread to the screen's right edge.
    const float bpx = std::max(1.0f, kb);
    dl->AddRectFilled(ImVec2(ox, oy), ImVec2(ox + W, top), bar);
    dl->AddLine(ImVec2(ox, top), ImVec2(ox + W, top), line, bpx);
    float x = ox + 28.0f * kb;
    if (emblem) {
        const float eh = 40.0f * kb, ew = eh * emblem->Width / emblem->Height;
        dl->AddImage(emblem->GetTexRef(), ImVec2(x, oy + 12.0f * kb), ImVec2(x + ew, oy + 12.0f * kb + eh));
        x += ew + 12.0f * kb;
    }
    const float brand = 20.0f * kb;
    dl->AddText(display, brand, ImVec2(x, oy + (bar_h - brand) * 0.5f), text, "SPARTANPORT");
    x = ox + 300.0f * kb;
    dl->AddLine(ImVec2(x, oy), ImVec2(x, top), line, bpx);
    const float icon = 30.0f * kb, mid_y = oy + bar_h * 0.5f, tab_size = 15.0f * kb;
    const float l1 = PadIcon(dl, body, ImVec2(-1e5f, -1e5f), icon, 4, swapped),
                r1 = PadIcon(dl, body, ImVec2(-1e5f, -1e5f), icon, 5, swapped);
    x += 18.0f * kb;
    PadIcon(dl, body, ImVec2(x + l1 * 0.5f, mid_y), icon, 4, swapped);
    x += l1 + 12.0f * kb;
    const float tabs_end = ox + W - 28.0f * kb - r1 - 12.0f * kb;
    const float tw = std::max(0.0f, tabs_end - x) / TabCount;
    for (int tab = 0; tab < TabCount; ++tab) {
        const std::string label = Tr(tabs[tab]); // the title face's small letters are small capitals
        const float its = SizeInRoom(display, tab_size, label.c_str(), tw - 8.0f * kb);
        const float lw = display->CalcTextSizeA(its, FLT_MAX, 0.0f, label.c_str()).x;
        ImGui::SetCursorScreenPos(ImVec2(x, oy));
        ImGui::PushID(tab);
        if (ImGui::InvisibleButton("##tab", ImVec2(std::max(tw, 1.0f), bar_h), ImGuiButtonFlags_None)) requested_tab = tab;
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (tab == open) {
            dl->AddRectFilledMultiColor(ImVec2(x, oy), ImVec2(x + tw, top), rgba(0xa4, 0x16, 0x1a, 0.10f),
                                        rgba(0xa4, 0x16, 0x1a, 0.10f), rgba(0xa4, 0x16, 0x1a, 0.32f),
                                        rgba(0xa4, 0x16, 0x1a, 0.32f));
            dl->AddRectFilled(ImVec2(x, top - 3.0f * kb), ImVec2(x + tw, top), red);
        }
        dl->PushClipRect(ImVec2(x, oy), ImVec2(x + tw, top), true);
        dl->AddText(display, its, ImVec2(x + (tw - lw) * 0.5f, oy + (bar_h - its) * 0.5f + 1.5f * kb),
                    tab == open || hovered ? text : muted, label.c_str());
        dl->PopClipRect();
        x += tw;
    }
    PadIcon(dl, body, ImVec2(tabs_end + 12.0f * kb + r1 * 0.5f, mid_y), icon, 5, swapped);

    // The panel: the open tab's name in gold over its rows.
    const float panel_w = std::min(860.0f * k, W * 0.5f);
    dl->AddRectFilled(ImVec2(ox, top), ImVec2(ox + panel_w, bottom), rgba(22, 18, 18, a * 0.92f));
    dl->AddLine(ImVec2(ox + panel_w, top), ImVec2(ox + panel_w, bottom), line, px);
    const float heading = 19.0f * k, hx = ox + 46.0f * k, hy = top + 22.0f * k;
    std::string name = Tr(tabs[open]);
    dl->AddText(display, heading, ImVec2(hx, hy), gold, name.c_str());
    const float name_w = display->CalcTextSizeA(heading, FLT_MAX, 0.0f, name.c_str()).x;
    const float rule_y = hy + heading * 0.55f, rule_x = hx + name_w + 16.0f * k, rule_end = ox + panel_w - 30.0f * k;
    if (rule_end > rule_x) {
        dl->AddRectFilledMultiColor(ImVec2(rule_x, rule_y), ImVec2(rule_end, rule_y + px), rgba(0xb8, 0x86, 0x2b, 0.6f),
                                    rgba(0xb8, 0x86, 0x2b, 0.0f), rgba(0xb8, 0x86, 0x2b, 0.0f),
                                    rgba(0xb8, 0x86, 0x2b, 0.6f));
    }

    // The bottom of the panel: a change that needs a restart, then the help of the row in focus.
    const int changes = RestartChanges();
    // The restart line keeps its place while empty, so the rows above do not move.
    const float foot_h = 30.0f * k + ImGui::GetTextLineHeightWithSpacing() * 2.0f;
    const ImVec2 rows_at(hx, hy + heading + 12.0f * k);
    const ImVec2 rows_size(ox + panel_w - 30.0f * k - hx, bottom - 18.0f * k - foot_h - rows_at.y);
    ImGui::SetCursorScreenPos(rows_at);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    if (ImGui::BeginChild("##rows", rows_size, ImGuiChildFlags_NavFlattened)) {
        // A tab opens on its first row, as the pad and the arrows expect.
        static int focused_tab = -1;
        static float tallest = 0.0f, tallest_k = 0.0f;
        if (focused_tab != open || appearing) {
            ImGui::SetKeyboardFocusHere();
            focused_tab = open;
            tallest = 0.0f;
        }
        switch (open) {
        case 0: ImageTab(0); HdrTab(); break;
        case 1: ImageTab(1); break;
        case 2: PerformanceTab(); OverlayTab(2); ImageTab(2); break;
        case 3: GameTab(3); break;
        case 4: GameTab(4); break;
        case 5: GameTab(5); break;
        case 6: GameTab(6); break;
        default: MenuTab(); OverlayTab(7); break;
        }
        // Rows that go away at the end of the tab must not pull the scroll back under the player.
        if (tallest_k != k) tallest = 0.0f;
        tallest_k = k;
        tallest = std::max(tallest, ImGui::GetCursorPosY());
        if (tallest > ImGui::GetCursorPosY()) ImGui::Dummy(ImVec2(0.0f, tallest - ImGui::GetCursorPosY()));
        // The thin track on the panel's left edge: where the rows are scrolled to.
        const float scroll_max = ImGui::GetScrollMaxY();
        if (scroll_max > 0.0f) {
            ImDrawList* panel = ImGui::GetWindowDrawList();
            const float view = rows_size.y, total = view + scroll_max;
            const float thumb = view * view / total, thumb_y = rows_at.y + ImGui::GetScrollY() / scroll_max * (view - thumb);
            const float track_x = ox + 20.0f * k;
            panel->PushClipRect(ImVec2(ox, top), ImVec2(ox + panel_w, bottom), false);
            panel->AddRectFilled(ImVec2(track_x, rows_at.y), ImVec2(track_x + 3.0f * k, rows_at.y + view),
                                 ImGui::GetColorU32(Ink::Card));
            panel->AddRectFilled(ImVec2(track_x, thumb_y), ImVec2(track_x + 3.0f * k, thumb_y + thumb),
                                 ImGui::GetColorU32(Ink::Accent));
            panel->PopClipRect();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::SetCursorScreenPos(ImVec2(hx, bottom - 18.0f * k - foot_h + 8.0f * k));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(rows_size.x);
    if (changes) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + rows_size.x);
        ImGui::TextColored(Ink::Gold, Tr("%d change%s need%s a restart (unsaved progress is lost)."), changes,
                           changes == 1 ? "" : "s", changes == 1 ? "s" : "");
        ImGui::PopTextWrapPos();
    }
    ImGui::SetCursorScreenPos(ImVec2(hx, bottom - 18.0f * k - foot_h + 38.0f * k));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + rows_size.x);
    DisabledText(footer_help ? footer_help : "Changes are saved instantly.");
    ImGui::PopTextWrapPos();
    ImGui::PopItemWidth();
    ImGui::EndGroup();

    // The keys, from the right: Close, Tab, Change, Move.
    dl->AddRectFilled(ImVec2(ox, bottom), ImVec2(ox + W, oy + H), bar);
    dl->AddLine(ImVec2(ox, bottom), ImVec2(ox + W, bottom), line, px);
    const float hint = 15.0f * k, hint_y = bottom + 26.0f * k, icon_k = 30.0f * k;
    float right = ox + W - 30.0f * k;
    // Apply and restart: a small button right of Close, only while a change waits for a restart; asks first.
    if (changes) {
        const char* label = Tr("Apply and restart");
        const float bw = body->CalcTextSizeA(hint, FLT_MAX, 0.0f, label).x + 32.0f * k, bh = 32.0f * k;
        const ImVec2 b0(right - bw, hint_y - bh * 0.5f), b1(right, hint_y + bh * 0.5f);
        const bool can = std::getenv("SPARTAN_RESTART_COMMAND") != nullptr;
        ImGui::SetCursorScreenPos(b0);
        ImGui::BeginDisabled(!can);
        if (ImGui::InvisibleButton("##apply_restart", ImVec2(bw, bh), ImGuiButtonFlags_EnableNav)) {
            ImGui::OpenPopup("##restart_confirm");
            confirming_restart = true;
        }
        const bool hot = can && (ImGui::IsItemHovered() || ImGui::IsItemFocused());
        ImGui::EndDisabled();
        dl->AddRectFilled(b0, b1, hot ? red : rgba(0x2a, 0x14, 0x15, 0.92f));
        dl->AddRect(b0, b1, can ? red : line, 0.0f, 0, px);
        dl->AddText(body, hint, ImVec2(b0.x + 16.0f * k, hint_y - hint * 0.5f), can ? IM_COL32_WHITE : muted, label);
        right -= bw + 34.0f * k;
    }
    ImGui::SetNextWindowPos(ImVec2(ox + W * 0.5f, oy + H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##restart_confirm", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted(Tr("Restart the game now? Unsaved progress is lost."));
        ImGui::Spacing();
        if (ImGui::Button(Tr("Restart"))) {
            // The new launch confirms the options once the game shows; run.py restores the
            // previous ones if it never does (restart_unconfirmed).
            s.restart_unconfirmed = true;
            SpartanSettings::Save();
            runtime_restart();
        }
        ImGui::SameLine();
        if (ImGui::Button(Tr("Cancel")) ||
            ImGui::IsKeyPressed(swapped ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus(); // Cancel: a stray Confirm does not restart
        ImGui::EndPopup();
    } else {
        confirming_restart = false;
    }
    const struct {
        const char* label;
        int first, second;
    } hints[] = {{"Close", 2, -1}, {"Tab", 4, 5}, {"Change", 3, -1}, {"Move", 0, -1}};
    for (const auto& h : hints) {
        for (int face : {h.second, h.first}) {
            if (face < 0) continue;
            const float iw = PadIcon(dl, body, ImVec2(-1e5f, -1e5f), icon_k, face, swapped);
            PadIcon(dl, body, ImVec2(right - iw * 0.5f, hint_y), icon_k, face, swapped);
            right -= iw + 4.0f * k;
        }
        const char* label = Tr(h.label);
        const float lw = body->CalcTextSizeA(hint, FLT_MAX, 0.0f, label).x;
        dl->AddText(body, hint, ImVec2(right - 4.0f * k - lw, hint_y - hint * 0.5f), ImGui::GetColorU32(Ink::Text),
                    label);
        right -= lw + 34.0f * k;
    }
    ImGui::PopFont();
    ImGui::PopStyleColor();
    ImGui::End();
    if (!keep_open) SetOpen(false);
}

// The damage numbers, the combo's total and the health bars, in the menu's look. SetHealthFrame moves them on
// for the frame about to be shown and says whether there is anything to draw.
double health_clock_ms = -1.0; // a fixed clock (tools/overlay_preview.cpp); negative: the real one
double HealthNow() { return health_clock_ms >= 0.0 ? health_clock_ms : SpartanHealth::Now(); }
SpartanHealth::Tracker health_tracker;
SpartanHealthView health_view{};
float picture_shape = 16.0f / 9.0f; // of the game's picture on the screen (SetHealthFrame)
bool health_shown = false;  // the numbers and bars have something to draw on this frame
bool health_away = false;   // a scene, a prompt or a pause: not even the bar at the top

// The bar at the top, from the damage hook's records (spartanport_actors.cpp).
struct TopBarState {
    uint32_t seq = 0;
    double at = -1e9, shown_at = -1e9;
    // The gold part: from where the bar was before the last hit, down to the health now.
    uint64_t actor = 0;
    float trail_from = 0.0f, last_fraction = 0.0f, health = 0.0f, max_health = 0.0f;
} top_bar;
constexpr double kBarShownMs = 4000.0, kTrailHoldMs = 350.0, kTrailDrainMs = 450.0;

// How far the gold part has come down `since` a hit, 0 to 1.
float TrailDrained(double since) {
    return float(std::clamp((since - kTrailHoldMs) / kTrailDrainMs, 0.0, 1.0));
}

bool TopBarOn(double now) {
    const auto& s = SpartanSettings::Get();
    if (!s.actor_watch_supported || !s.enemy_health_bar || s.enemy_bar_place != SpartanSettings::BarTop) return false;
    // Only the copied values are read, never the game's memory: an actor may be gone by now.
    SpartanActorSlot slot;
    std::memcpy(&slot, const_cast<const SpartanActorSlot*>(&spartanport_actor_slots[1]), sizeof(slot));
    TopBarState& bar = top_bar;
    if (slot.seq != bar.seq) {
        const float fraction = SpartanActors::Fraction(slot.health, slot.max_health);
        if (now - bar.at >= kBarShownMs || slot.actor != bar.actor) {
            bar.shown_at = now; // a new enemy, or the bar had gone: no gold, and it fades in
            bar.trail_from = fraction;
        } else {
            // Hit again while the gold drains: it goes on from where it is.
            bar.trail_from = std::max(bar.trail_from + (bar.last_fraction - bar.trail_from) * TrailDrained(now - bar.at), fraction);
        }
        bar.actor = slot.actor;
        bar.last_fraction = fraction;
        bar.seq = slot.seq;
        bar.at = now;
        bar.health = slot.health;
        bar.max_health = slot.max_health;
    }
    return bar.seq != 0 && now - bar.at < kBarShownMs && !s.HudHidden() && !health_away &&
           SpartanActors::Valid(bar.health, bar.max_health);
}

// The colours of the bars: the bright and the deep end, and what the health just lost is drawn in.
struct BarInk {
    ImVec4 bright, deep, lost;
};
BarInk BarColours() {
    const auto deep = [](ImVec4 c) { return ImVec4(c.x * 0.7f, c.y * 0.7f, c.z * 0.7f, c.w); };
    switch (SpartanSettings::Get().enemy_bar_colour) {
    case 1: return {Ink::Gold, deep(Ink::Gold), Ink::Text};
    case 2: return {Ink::Bronze, deep(Ink::Bronze), Ink::Text};
    case 3: return {Ink::Silver, deep(Ink::Silver), Ink::Gold};
    case 4: return {Ink::Platinum, deep(Ink::Platinum), Ink::Gold};
    default: return {Ink::AccentHi, Ink::Accent, Ink::Gold};
    }
}
float HealthScale() { return base_scale * float(SpartanSettings::Get().enemy_bar_scale) / 100.0f; }
float HealthOpacity() { return float(SpartanSettings::Get().enemy_bar_opacity) / 100.0f; }
ImU32 Faded(ImVec4 c, float alpha) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

// The health in words, as chosen: "250 / 1000", "25%" or nothing.
std::string HealthText(float health, float max_health) {
    char text[48] = "";
    switch (SpartanSettings::Get().enemy_bar_value) {
    case SpartanSettings::ValueNumber: std::snprintf(text, sizeof(text), "%.0f / %.0f", std::ceil(health), max_health); break;
    case SpartanSettings::ValuePercent:
        std::snprintf(text, sizeof(text), "%.0f%%", std::ceil(SpartanActors::Fraction(health, max_health) * 100.0f));
        break;
    }
    return text;
}

void TopBar(double now) {
    const TopBarState& bar = top_bar;
    constexpr double kFadeInMs = 150.0, kFadeOutMs = 500.0;
    const double since = now - bar.at;
    const float alpha = float(std::min(std::clamp((now - bar.shown_at) / kFadeInMs, 0.0, 1.0),
                                       std::clamp((kBarShownMs - since) / kFadeOutMs, 0.0, 1.0))) * HealthOpacity();
    const auto ink = [&](ImVec4 c, float a = 1.0f) { return Faded(c, a * alpha); };
    const BarInk colours = BarColours();
    const float fraction = SpartanActors::Fraction(bar.health, bar.max_health);
    const float trail = std::max(bar.trail_from + (fraction - bar.trail_from) * TrailDrained(since), fraction);

    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const float px = HealthScale();
    const float center = ImGui::GetIO().DisplaySize.x * 0.5f;
    ImFont* font = title_font ? title_font : ImGui::GetFont();
    const float font_size = 16.0f * px;
    const std::string text = HealthText(bar.health, bar.max_health);
    const ImVec2 text_size = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text.c_str());

    // The plate, with the red rule of the menu's headings on its top edge, bright in the middle.
    const float width = 360.0f * px, pad = 12.0f * px, bar_height = 8.0f * px, top = 28.0f * base_scale;
    const float height = pad * 0.9f + bar_height + (text.empty() ? 0.0f : 5.0f * px + text_size.y) + pad * 0.6f;
    const ImVec2 p0(center - width * 0.5f, top), p1(center + width * 0.5f, top + height);
    const float rounding = 6.0f * px;
    draw->AddRectFilled(p0, p1, ink(Ink::Bg, 0.82f), rounding);
    draw->AddRect(p0, p1, ink(Ink::Line), rounding, 0, 1.0f * px);
    const ImU32 clear = ink(colours.deep, 0.0f), red = ink(colours.bright);
    const float rule = top + 1.0f * px, half = width * 0.5f - rounding;
    draw->AddRectFilledMultiColor(ImVec2(center - half, rule), ImVec2(center, rule + 2.0f * px), clear, red, red, clear);
    draw->AddRectFilledMultiColor(ImVec2(center, rule), ImVec2(center + half, rule + 2.0f * px), red, clear, clear, red);

    // The bar: the track, the gold just lost, then the health left, all shrinking toward the center.
    const float bar_half = width * 0.5f - pad, bar_top = top + pad * 0.9f, bar_bottom = bar_top + bar_height;
    draw->AddRectFilled(ImVec2(center - bar_half, bar_top), ImVec2(center + bar_half, bar_bottom), ink(Ink::Panel), 2.0f * px);
    if (trail > fraction) {
        draw->AddRectFilled(ImVec2(center - bar_half * trail, bar_top), ImVec2(center + bar_half * trail, bar_bottom),
                            ink(colours.lost, 0.9f), 2.0f * px);
    }
    if (fraction > 0.0f) {
        const float x = std::max(bar_half * fraction, 1.0f * px);
        draw->AddRectFilledMultiColor(ImVec2(center - x, bar_top), ImVec2(center + x, bar_bottom), ink(colours.bright),
                                      ink(colours.bright), ink(colours.deep), ink(colours.deep));
        draw->AddLine(ImVec2(center - x, bar_top + 0.5f * px), ImVec2(center + x, bar_top + 0.5f * px),
                      ink(ImVec4(1, 1, 1, 1), 0.18f), 1.0f * px);
    }
    draw->AddRect(ImVec2(center - bar_half, bar_top), ImVec2(center + bar_half, bar_bottom), ink(Ink::Raised), 2.0f * px, 0,
                  1.0f * px);

    const ImVec2 at(center - text_size.x * 0.5f, bar_bottom + 5.0f * px);
    draw->AddText(font, font_size, ImVec2(at.x + px, at.y + px), ink(ImVec4(0, 0, 0, 1), 0.6f), text.c_str());
    draw->AddText(font, font_size, at, ink(Ink::Text), text.c_str());
}

// Text over the game's picture: dark all around, so it is read on snow and on fire.
void PictureText(ImDrawList* draw, ImFont* font, float size, ImVec2 at, ImVec4 colour, float alpha, const char* text) {
    const float edge = std::max(1.0f, size * 0.06f);
    const ImU32 dark = Faded(Ink::Bg, alpha * 0.7f);
    for (const ImVec2 side : {ImVec2(-edge, 0), ImVec2(edge, 0), ImVec2(0, -edge), ImVec2(edge, edge * 1.5f)})
        draw->AddText(font, size, ImVec2(at.x + side.x, at.y + side.y), dark, text);
    draw->AddText(font, size, at, Faded(colour, alpha), text);
}

// The picture of the game in the window, as the presenter fits it.
struct PictureRect {
    ImVec2 min, size;
    ImVec2 At(float right, float up) const {
        return ImVec2(min.x + (right + 1.0f) * 0.5f * size.x, min.y + (1.0f - up) * 0.5f * size.y);
    }
};
PictureRect GamePicture() {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float wide = std::min(screen.x, screen.y * picture_shape), high = wide / picture_shape;
    return {ImVec2((screen.x - wide) * 0.5f, (screen.y - high) * 0.5f), ImVec2(wide, high)};
}

// A blow's number, `age` (0 to 1) of the way through its life, rising from where the blow was.
void DamageNumber(ImDrawList* draw, ImVec2 from, float amount, bool strong, int lane, float age) {
    const float px = HealthScale(), out = 1.0f - (1.0f - age) * (1.0f - age);
    const float alpha = std::min(std::min(age / 0.06f, (1.0f - age) / 0.3f), 1.0f) * HealthOpacity();
    ImFont* font = title_font ? title_font : ImGui::GetFont();
    const float size = (strong ? 34.0f : 25.0f) * px;
    char text[24];
    std::snprintf(text, sizeof(text), "%.0f", std::max(1.0f, std::round(amount)));
    const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    PictureText(draw, font, size, ImVec2(from.x - width * 0.5f + float(lane) * (22.0f + 26.0f * out) * px, from.y - size - 52.0f * px * out),
                strong ? Ink::Gold : Ink::Text, alpha, text);
}

// The combo's damage so far, ending at `right`: the sum over the menu's fading red rule and its name.
void ComboTotal(ImDrawList* draw, ImVec2 right, float total) {
    const float px = HealthScale(), alpha = HealthOpacity(), size = 40.0f * px, small = 17.0f * px;
    ImFont* font = title_font ? title_font : ImGui::GetFont();
    char text[24];
    std::snprintf(text, sizeof(text), "%.0f", total);
    const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    PictureText(draw, font, size, ImVec2(right.x - width, right.y), Ink::Text, alpha, text);
    const char* name = Tr("Combo damage");
    const float name_width = ImGui::GetFont()->CalcTextSizeA(small, FLT_MAX, 0.0f, name).x;
    const float rule = right.y + size + 3.0f * px, long_ = std::max(width, name_width) + 20.0f * px;
    const ImU32 red = Faded(Ink::AccentHi, alpha), clear = Faded(Ink::AccentHi, 0.0f);
    draw->AddRectFilledMultiColor(ImVec2(right.x - long_, rule), ImVec2(right.x, rule + 2.0f * px), clear, red, red, clear);
    PictureText(draw, ImGui::GetFont(), small, ImVec2(right.x - name_width, rule + 6.0f * px), Ink::Gold, alpha, name);
}

// Divides a bar into `parts` equal ones.
void BarMarks(ImDrawList* draw, ImVec2 p0, ImVec2 p1, int parts, float alpha, float px) {
    for (int i = 1; i < parts; ++i) {
        const float x = std::round(p0.x + (p1.x - p0.x) * float(i) / float(parts));
        draw->AddRectFilled(ImVec2(x, p0.y), ImVec2(x + std::max(1.0f, 1.5f * px), p1.y), Faded(Ink::Bg, alpha));
    }
}

// Where something happens to who has the bar: another phase, a scene. Read on the full part and on the empty one.
void EventMarks(ImDrawList* draw, ImVec2 p0, ImVec2 p1, std::span<const float> marks, float alpha, float px) {
    if (SpartanSettings::Get().enemy_bar_style == SpartanSettings::StyleNotched) return;
    const float line = std::max(1.0f, std::round(px));
    for (const float mark : marks) {
        const float x = std::round(p0.x + (p1.x - p0.x) * mark);
        draw->AddRectFilled(ImVec2(x - line, p0.y), ImVec2(x + 2.0f * line, p1.y), Faded(Ink::Bg, alpha * 0.8f));
        draw->AddRectFilled(ImVec2(x, p0.y), ImVec2(x + line, p1.y), Faded(Ink::Text, alpha));
    }
}

// The body of a bar: its health from the left, what was just lost after it, in the chosen style.
void BarBody(ImDrawList* draw, ImVec2 p0, ImVec2 p1, float fraction, float trail, float alpha, float px) {
    const int style = SpartanSettings::Get().enemy_bar_style;
    const auto ink = [&](ImVec4 c, float a = 1.0f) { return Faded(c, a * alpha); };
    const BarInk colours = BarColours();
    const float line = std::max(1.0f, px), rounding = style == SpartanSettings::StyleSlim ? 0.0f : 2.0f * px;
    if (style == SpartanSettings::StyleSlim) {
        draw->AddRectFilled(ImVec2(p0.x - line, p0.y - line), ImVec2(p1.x + line, p1.y + line), ink(Ink::Bg, 0.8f));
    } else {
        const float pad = 3.0f * px;
        const ImVec2 q0(p0.x - pad, p0.y - pad), q1(p1.x + pad, p1.y + pad);
        draw->AddRectFilled(q0, q1, ink(Ink::Bg, 0.82f), rounding + pad);
        draw->AddRect(q0, q1, ink(Ink::Line), rounding + pad, 0, line);
        draw->AddRectFilled(p0, p1, ink(Ink::Panel), rounding);
    }
    const float width = p1.x - p0.x;
    if (trail > fraction) draw->AddRectFilled(p0, ImVec2(p0.x + width * trail, p1.y), ink(colours.lost, 0.9f), rounding);
    if (fraction > 0.0f) {
        const float x = p0.x + std::max(width * fraction, line);
        draw->AddRectFilledMultiColor(p0, ImVec2(x, p1.y), ink(colours.bright), ink(colours.bright), ink(colours.deep), ink(colours.deep));
        draw->AddLine(ImVec2(p0.x, p0.y + 0.5f * px), ImVec2(x, p0.y + 0.5f * px), ink(ImVec4(1, 1, 1, 1), 0.18f), line);
    }
    if (style == SpartanSettings::StyleNotched) BarMarks(draw, p0, p1, 10, alpha, px);
}

// The face a name can be written with: the title's, the menu's, or none.
ImFont* NameFace(const std::string& name) {
    for (ImFont* font : {title_font, ImGui::GetFont()}) {
        bool all = font != nullptr && !name.empty();
        for (const char *at = name.c_str(), *end = at + name.size(); all && at < end;) {
            unsigned int letter = 0;
            const int bytes = ImTextCharFromUtf8(&letter, at, end);
            all = bytes > 0 && letter < 0x10000 && font->IsGlyphInFont(ImWchar(letter));
            at += std::max(bytes, 1);
        }
        if (all) return font;
    }
    return nullptr;
}
// What an enemy is called: in the game's words, or the port's where the game has none, or in a language it
// does not come in. Empty: nobody knows.
std::string EnemyName(const char* object, int boss) {
    const std::string_view code = SpartanUi::Languages[SpartanUi::language].code;
    const char* family = boss != SPARTAN_BOSS_NONE ? SpartanHealth::BossName(boss) : SpartanHealth::FamilyName(object);
    const std::string own = family ? Tr(family) : "";
    const std::string game = SpartanHealth::NameOf(object, boss);
    const bool foreign = code == "cs" || code == "id" || code == "zh";
    if (foreign && NameFace(own)) return own;
    return NameFace(game) ? game : NameFace(own) ? own : "";
}

// The bar of an enemy, its middle low at `foot`: what is over and under it, and its size.
struct BarShape {
    float px, width, height, text, under, over;
    explicit BarShape(float size, bool named = false)
        : px(HealthScale()), width((size > 1.2f ? 160.0f : 112.0f) * px),
          height((SpartanSettings::Get().enemy_bar_style == SpartanSettings::StyleSlim ? 4.0f : 7.0f) * px),
          text(std::max(11.0f, 14.0f * px)),
          under(SpartanSettings::Get().enemy_bar_value == SpartanSettings::ValueNone ? 0.0f : text + 5.0f * px),
          over(named ? std::max(12.0f, 15.0f * px) + 6.0f * px : 0.0f) {}
    SpartanHealth::Plate Plate(ImVec2 foot) const {
        return {foot.x - width * 0.5f, foot.y - under - height - over, width, over + height + under};
    }
};
void EnemyBar(ImDrawList* draw, const SpartanHealth::Plate& plate, const BarShape& shape, const std::string& name, float health, float most, float trail, float alpha, std::span<const float> marks) {
    const float px = shape.px, y = plate.y - plate.up + shape.over;
    alpha *= HealthOpacity();
    if (ImFont* font = shape.over > 0.0f ? NameFace(name) : nullptr) {
        const float size = shape.over - 6.0f * px, width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, name.c_str()).x;
        PictureText(draw, font, size, ImVec2(plate.x + (plate.width - width) * 0.5f, y - shape.over), Ink::Text, alpha, name.c_str());
    }
    BarBody(draw, ImVec2(plate.x, y), ImVec2(plate.x + plate.width, y + shape.height), SpartanActors::Fraction(health, most), trail, alpha, px);
    EventMarks(draw, ImVec2(plate.x, y), ImVec2(plate.x + plate.width, y + shape.height), marks, alpha, px);
    if (const std::string text = HealthText(health, most); !text.empty()) {
        ImFont* font = title_font ? title_font : ImGui::GetFont();
        const float width = font->CalcTextSizeA(shape.text, FLT_MAX, 0.0f, text.c_str()).x;
        PictureText(draw, font, shape.text, ImVec2(plate.x + (plate.width - width) * 0.5f, y + shape.height + 4.0f * px), Ink::Text, alpha, text.c_str());
    }
}

// The bars over the enemies: the nearest keep their place, the others make room for them.
void EnemyBars(ImDrawList* draw, const PictureRect& picture) {
    struct Shown {
        SpartanHealth::Bar* bar;
        BarShape shape;
    };
    std::vector<Shown> shown;
    std::vector<SpartanHealth::Plate> plates;
    for (SpartanHealth::Bar& bar : health_tracker.AllBars()) {
        bar.drawn = {};
        const SpartanCreature& creature = bar.creature;
        float right, up;
        const float* top = creature.top;
        for (int i = 0; i < std::min(health_view.count, int(SPARTAN_CREATURES)); ++i)
            if (health_view.creatures[i].number == creature.number) top = health_view.creatures[i].top; // the generated frame's
        if (bar.shown <= 0 || !SpartanHealth::Project(health_view.matrix, top, right, up) || std::abs(right) > 1.05f || up < -1.0f)
            continue;
        const bool large = creature.size > 1.2f;
        if (up > (large ? 3.0f : 1.1f)) continue;
        if (SpartanSettings::Get().enemy_names && bar.name_language != SpartanUi::language) {
            bar.name_language = SpartanUi::language;
            bar.name = EnemyName(creature.name, bar.boss);
            if (SpartanHealth::Logging()) std::printf("Health log: name %s: \"%s\"\n", creature.name, bar.name.c_str());
        }
        const BarShape shape(creature.size, SpartanSettings::Get().enemy_names && !bar.name.empty());
        const float room = 2.0f * (shape.over + shape.height + 14.0f * shape.px) / picture.size.y;
        shown.push_back({&bar, shape});
        plates.push_back(shape.Plate(picture.At(right, std::min(up, 1.0f - room - 2.0f * shape.under / picture.size.y))));
        if (ImFont* font = shape.over > 0.0f ? NameFace(bar.name) : nullptr)
            plates.back().side = std::max(0.0f, (font->CalcTextSizeA(shape.over - 6.0f * shape.px, FLT_MAX, 0.0f, bar.name.c_str()).x - shape.width) * 0.5f);
    }
    std::vector<size_t> order(shown.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::ranges::sort(order, {}, [&](size_t i) { return shown[i].bar->creature.away; });
    std::vector<SpartanHealth::Plate> spread;
    for (const size_t i : order) spread.push_back(plates[i]);
    SpartanHealth::Spread(spread, 8.0f * HealthScale());
    for (size_t i = spread.size(); i-- > 0;) { // the nearest over the others
        SpartanHealth::Bar& bar = *shown[order[i]].bar;
        bar.raised += (spread[i].up - bar.raised) * (bar.shown < 0.2f ? 1.0f : std::min(1.0f, ImGui::GetIO().DeltaTime * 12.0f));
        spread[i].up = bar.raised;
        bar.drawn = spread[i];
        float marks[SPARTAN_LIMITS];
        const int count = std::clamp(bar.creature.limit_count, 0, int(SPARTAN_LIMITS));
        for (int m = 0; m < count; ++m) marks[m] = SpartanActors::Fraction(bar.creature.limits[m], bar.creature.most);
        EnemyBar(draw, spread[i], shown[order[i]].shape, bar.name, bar.creature.health, bar.creature.most, bar.trail.At(HealthNow()), bar.shown,
                 {marks, size_t(count)});
    }
}

// The bar of a boss, its middle low at `foot`, `width` wide: his name over it, the menu's face larger.
void BossBarAt(ImDrawList* draw, ImVec2 foot, float width, const std::string& name, float health, float most, float trail, float alpha,
               std::span<const float> marks) {
    const float px = HealthScale(), height = 12.0f * px;
    const std::string text = HealthText(health, most);
    const float small = std::max(11.0f, 15.0f * px), under = text.empty() ? 0.0f : small + 7.0f * px;
    const ImVec2 p0(foot.x - width * 0.5f, foot.y - under - height);
    alpha *= HealthOpacity();
    BarBody(draw, p0, ImVec2(p0.x + width, p0.y + height), SpartanActors::Fraction(health, most), trail, alpha, px);
    EventMarks(draw, p0, ImVec2(p0.x + width, p0.y + height), marks, alpha, px);
    if (!text.empty()) {
        ImFont* font = title_font ? title_font : ImGui::GetFont();
        const float wide = font->CalcTextSizeA(small, FLT_MAX, 0.0f, text.c_str()).x;
        PictureText(draw, font, small, ImVec2(foot.x - wide * 0.5f, p0.y + height + 5.0f * px), Ink::Text, alpha, text.c_str());
    }
    if (ImFont* font = NameFace(name)) {
        const float size = 26.0f * px, wide = font->CalcTextSizeA(size, FLT_MAX, 0.0f, name.c_str()).x;
        PictureText(draw, font, size, ImVec2(foot.x - wide * 0.5f, p0.y - size - 9.0f * px), Ink::Gold, alpha, name.c_str());
    }
}

// The menu's sample, beside its panel: what is on, over a dark picture, drawn as in the game.
void HealthSample() {
    const auto& s = SpartanSettings::Get();
    if (!s.enemy_health_bar && !s.boss_health_bar && s.damage_numbers == SpartanSettings::NumbersOff) return;
    const float k = menu_k, size = HealthScale();
    const ImGuiViewport* screen = ImGui::GetMainViewport();
    const float panel = std::min(860.0f * k, screen->Size.x * 0.5f), room = screen->Size.x - panel; // as Menu has it
    const float wide = std::min(room - 40.0f * k, 640.0f * k), high = 320.0f * k;
    const ImVec2 p0(screen->Pos.x + panel + (room - wide) * 0.5f, screen->Pos.y + (screen->Size.y - high) * 0.5f);
    const ImVec2 p1(p0.x + wide, p0.y + high);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(p0, p1);
    draw->AddRectFilledMultiColor(p0, p1, ImGui::GetColorU32(Ink::Raised), ImGui::GetColorU32(Ink::Raised),
                                  ImGui::GetColorU32(Ink::Bg), ImGui::GetColorU32(Ink::Bg));
    draw->AddRect(p0, p1, ImGui::GetColorU32(Ink::Line), 0.0f, 0, std::max(1.0f, k));
    const float middle = (p0.x + p1.x) * 0.5f, low = p1.y - (s.boss_health_bar ? 90.0f * size : 0.0f) - 30.0f * k;
    static constexpr float horse[] = {0.9f, 0.75f, 0.6f, 0.4f}, centaur[] = {0.792f, 0.205f}; // the game's own
    if (s.boss_health_bar) BossBarAt(draw, ImVec2(middle, p1.y - 16.0f * k), wide * 0.7f, Tr("Poseidon"), 640.0f, 1000.0f, 0.72f, 1.0f, horse);
    if (s.enemy_health_bar) {
        const BarShape shape(0.6f, s.enemy_names);
        EnemyBar(draw, shape.Plate(ImVec2(middle, low)), shape, Tr("Centaur"), 240.0f, 375.0f, 0.78f, 1.0f, centaur);
    }
    if (s.damage_numbers != SpartanSettings::NumbersOff) {
        const float from = low - (s.enemy_health_bar ? (s.enemy_names ? 58.0f : 34.0f) * size : 0.0f);
        DamageNumber(draw, ImVec2(middle, from), 48.0f, false, 0, 0.4f);
        DamageNumber(draw, ImVec2(middle, from), 125.0f, true, 1, 0.4f);
    }
    if (s.damage_numbers == SpartanSettings::NumbersCombo) ComboTotal(draw, ImVec2(p1.x - 24.0f * k, p0.y + 24.0f * k), 1240.0f);
    draw->PopClipRect();
}

void HealthDisplay() {
    const double now = HealthNow();
    if (TopBarOn(now)) TopBar(now);
    if (!health_shown) return;
    using SpartanHealth::Tracker;
    const auto& s = SpartanSettings::Get();
    const PictureRect picture = GamePicture();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    draw->PushClipRect(picture.min, ImVec2(picture.min.x + picture.size.x, picture.min.y + picture.size.y)); // not over the black bars
    EnemyBars(draw, picture);
    if (const SpartanHealth::BossBar& boss = health_tracker.Boss(); boss.shown > 0) {
        BossBarAt(draw, ImVec2(picture.At(0.0f, 0.0f).x, picture.min.y + picture.size.y - 26.0f * base_scale),
                  std::min(640.0f * HealthScale(), picture.size.x * 0.7f), EnemyName(boss.object.c_str(), boss.boss),
                  boss.health, boss.most, boss.trail.At(now), boss.shown, {boss.marks, size_t(boss.mark_count)});
    }
    if (s.damage_numbers != SpartanSettings::NumbersOff) {
        const float px = HealthScale();
        std::array<SpartanHealth::Plate, Tracker::Bars> plates;
        size_t count = 0;
        for (const SpartanHealth::Bar& bar : health_tracker.AllBars())
            if (bar.drawn.width > 0) plates[count++] = bar.drawn;
        for (int i = 0; i < Tracker::Numbers; ++i) {
            const SpartanHealth::Number& number = health_tracker.All()[i];
            float right, up;
            if (!Tracker::Alive(number, now) || !SpartanHealth::Project(health_view.matrix, number.at, right, up) ||
                std::abs(right) > 1.0f || std::abs(up) > 1.0f)
                continue;
            ImVec2 from = picture.At(right, up);
            for (const SpartanHealth::Bar& bar : health_tracker.AllBars())
                if (bar.drawn.width > 0 && bar.creature.body == number.body)
                    from = ImVec2(bar.drawn.x + bar.drawn.width * 0.5f, bar.drawn.y - bar.drawn.up);
            from.y = SpartanHealth::Above({plates.data(), count}, from.x, from.y, 60.0f * px, 90.0f * px) - 2.0f * px;
            if (from.y < picture.min.y + 90.0f * px) from = picture.At(right, up); // no room over the bars
            DamageNumber(draw, from, number.amount, number.strong, number.lane,
                         float((now - number.born) / Tracker::NumberMs));
        }
    }
    if (s.damage_numbers == SpartanSettings::NumbersCombo && health_tracker.ComboTotal() > 0.0f) {
        ComboTotal(draw, picture.At(0.95f, 0.16f), health_tracker.ComboTotal());
    }
    draw->PopClipRect();
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    DisabledText("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel");
    const bool text_entry_swapped = SpartanSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed) != 0;
    DisabledText(text_entry_swapped
        ? PadText("Controller: Circle (B) = OK, Cross (A) = cancel", "Controller: B = OK, A = cancel", "Controller: A = OK, B = cancel")
        : PadText("Controller: Cross (A) = OK, Circle (B) = cancel", "Controller: A = OK, B = cancel", "Controller: B = OK, A = cancel"));
    ImGui::End();
}

ImTextureData* LoadArt(const char* name);

// The save screen's texts in the game's language (SPARTAN_LANGUAGE): the runtime sends them in
// English. Columns: French, Spanish, German, Italian, Portuguese, Russian, Chinese, Polish.
constexpr const char* kSaveTexts[][9] = {
    {"Save game", "Sauvegarder", "Guardar partida", "Spiel speichern", "Salva partita", "Salvar jogo", "Сохранить игру", "保存游戏", "Zapisz grę"},
    {"Load game", "Charger une partie", "Cargar partida", "Spiel laden", "Carica partita", "Carregar jogo", "Загрузить игру", "读取游戏", "Wczytaj grę"},
    {"Delete save", "Supprimer la sauvegarde", "Borrar partida guardada", "Spielstand löschen", "Elimina salvataggio", "Excluir save", "Удалить сохранение", "删除存档", "Usuń zapis"},
    {"New save", "Nouvelle sauvegarde", "Nueva partida guardada", "Neuer Spielstand", "Nuovo salvataggio", "Novo save", "Новое сохранение", "新存档", "Nowy zapis"},
    {"Overwrite this save?", "Écraser cette sauvegarde ?", "¿Sobrescribir esta partida guardada?", "Diesen Spielstand überschreiben?", "Sovrascrivere questo salvataggio?", "Sobrescrever este save?", "Перезаписать это сохранение?", "覆盖此存档？", "Nadpisać ten zapis?"},
    {"Overwrite", "Écraser", "Sobrescribir", "Überschreiben", "Sovrascrivi", "Sobrescrever", "Перезаписать", "覆盖", "Nadpisz"},
    {"Cancel", "Annuler", "Cancelar", "Abbrechen", "Annulla", "Cancelar", "Отмена", "取消", "Anuluj"},
    {"Location unavailable", "Lieu indisponible", "Ubicación no disponible", "Ort nicht verfügbar", "Luogo non disponibile", "Local indisponível", "Место недоступно", "位置不可用", "Lokalizacja niedostępna"},
    {"Date unavailable", "Date indisponible", "Fecha no disponible", "Datum nicht verfügbar", "Data non disponibile", "Data indisponível", "Дата недоступна", "日期不可用", "Data niedostępna"},
    {"Difficulty / play time unavailable", "Difficulté / temps de jeu indisponibles", "Dificultad / tiempo de juego no disponibles", "Schwierigkeit / Spielzeit nicht verfügbar", "Difficoltà / tempo di gioco non disponibili", "Dificuldade / tempo de jogo indisponíveis", "Сложность / время игры недоступны", "难度 / 游戏时间不可用", "Poziom trudności / czas gry niedostępne"},
    {"Preview unavailable", "Aperçu indisponible", "Vista previa no disponible", "Vorschau nicht verfügbar", "Anteprima non disponibile", "Prévia indisponível", "Предпросмотр недоступен", "预览不可用", "Podgląd niedostępny"},
    {"Move", "Déplacer", "Mover", "Bewegen", "Sposta", "Mover", "Перемещение", "移动", "Ruch"},
    {"Confirm", "Confirmer", "Confirmar", "Bestätigen", "Conferma", "Confirmar", "Подтвердить", "确认", "Potwierdź"},
    {"Back", "Retour", "Volver", "Zurück", "Indietro", "Voltar", "Назад", "返回", "Wstecz"},
    {"Skip 10", "Sauter 10", "Saltar 10", "10 überspringen", "Salta 10", "Pular 10", "На 10", "跳过 10", "Przeskocz 10"},
    {"First / last", "Premier / dernier", "Primero / último", "Erster / letzter", "Primo / ultimo", "Primeiro / último", "Первое / последнее", "最前 / 最后", "Pierwszy / ostatni"},
    {"Save limit reached: overwrite a save", "Limite de sauvegardes atteinte : écrasez une sauvegarde", "Límite de partidas alcanzado: sobrescribe una", "Speicherlimit erreicht: Spielstand überschreiben", "Limite di salvataggi raggiunto: sovrascrivine uno", "Limite de saves atingido: sobrescreva um save", "Достигнут предел сохранений: перезапишите одно", "存档已达上限：请覆盖一个存档", "Osiągnięto limit zapisów: nadpisz jeden"},
    {"Older saves not shown:", "Anciennes sauvegardes non affichées :", "Partidas antiguas no mostradas:", "Ältere Spielstände nicht angezeigt:", "Salvataggi più vecchi non mostrati:", "Saves mais antigos não mostrados:", "Старые сохранения не показаны:", "未显示的较早存档：", "Starsze zapisy niepokazane:"},
};

// The column of kSaveTexts for the game's language id, 0 (English) for the others; Chinese only with
// its font loaded. Japanese has no font in the overlay: English.
int SaveLanguage() {
    static const int id = [] {
        const char* v = std::getenv("SPARTAN_LANGUAGE");
        return v ? std::atoi(v) : 1;
    }();
    switch (id) {
    case 2: case 22: return 1;           // French, French (Canada)
    case 3: case 20: return 2;           // Spanish, Spanish (Latin America)
    case 4: return 3;                    // German
    case 5: return 4;                    // Italian
    case 7: case 17: return 5;           // Portuguese, Portuguese (Brazil)
    case 8: return 6;                    // Russian
    case 10: case 11: return SpartanUi::chinese_font ? 7 : 0;
    case 16: return 8;                   // Polish
    default: return 0;
    }
}

// `text` in the game's language, line by line (a save's place and details come from the game).
std::string SaveTr(std::string_view text) {
    const int column = SaveLanguage();
    std::string out;
    for (size_t start = 0; start <= text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        const std::string_view line = text.substr(start, end - start);
        const char* shown = nullptr;
        for (const auto& row : kSaveTexts) {
            if (line == row[0]) shown = row[column];
        }
        if (start) out += '\n';
        out += shown ? std::string_view(shown) : line;
        start = end + 1;
    }
    return out;
}

// A button icon drawn at `c` (centre), `s` tall, in the style of the controller chosen in the
// launcher (SPARTAN_GLYPHS: xbox, nintendo, keyboard; PlayStation otherwise): the d-pad's up and down
// (`face` 0), the confirm button (1) or the back button (2), these swapped by the menu's option, the
// d-pad's left and right (3), the left and right shoulder buttons (4, 5: Q and E on the keyboard), the
// left and right triggers (6, 7: Home and End).
float PadIcon(ImDrawList* dl, ImFont* font, ImVec2 c, float s, int face, bool swapped) {
    static const std::string style = [] {
        const char* v = std::getenv("SPARTAN_GLYPHS");
        return std::string(v ? v : "playstation");
    }();
    const auto rgb = [](int r, int g, int b, float a = 1.0f) { return IM_COL32(r, g, b, int(a * 255.0f)); };
    const ImU32 cap = rgb(0x2a, 0x22, 0x22), edge = rgb(0x8a, 0x81, 0x7a), ink = rgb(0xe6, 0xe0, 0xd8);
    const float r = s * 0.5f, w = std::max(1.5f, s * 0.07f);
    const auto key = [&](const char* label, float width) { // a keyboard key, its label inside
        const ImVec2 p0(c.x - width * 0.5f, c.y - r), p1(c.x + width * 0.5f, c.y + r);
        dl->AddRectFilled(p0, p1, cap, s * 0.18f);
        dl->AddRect(p0, p1, edge, s * 0.18f, 0, w);
        const float ts = s * 0.48f;
        const ImVec2 size = font->CalcTextSizeA(ts, FLT_MAX, 0.0f, label);
        dl->AddText(font, ts, ImVec2(c.x - size.x * 0.5f, c.y - size.y * 0.5f), ink, label);
        return width;
    };
    if (face >= 4 && face <= 7) {
        const bool left = face == 4 || face == 6, trigger = face >= 6;
        const char* label = style == "keyboard" ? (trigger ? (left ? "Home" : "End") : left ? "Q" : "E")
                            : style == "xbox"   ? (trigger ? (left ? "LT" : "RT") : left ? "LB" : "RB")
                            : style == "nintendo" ? (trigger ? (left ? "ZL" : "ZR") : left ? "L" : "R")
                                                  : (trigger ? (left ? "L2" : "R2") : left ? "L1" : "R1");
        return key(label, std::max(s * 1.3f, font->CalcTextSizeA(s * 0.48f, FLT_MAX, 0.0f, label).x + s * 0.5f));
    }
    if (face == 0 || face == 3) {
        const bool across = face == 3; // left and right instead of up and down
        if (style == "keyboard") { // the two arrow keys, side by side
            const float kw = s * 0.9f;
            for (int i = 0; i < 2; ++i) {
                const ImVec2 k(c.x + (i ? 0.5f : -0.5f) * (kw + s * 0.12f), c.y);
                dl->AddRectFilled(ImVec2(k.x - kw * 0.5f, k.y - r), ImVec2(k.x + kw * 0.5f, k.y + r), cap, s * 0.18f);
                dl->AddRect(ImVec2(k.x - kw * 0.5f, k.y - r), ImVec2(k.x + kw * 0.5f, k.y + r), edge, s * 0.18f, 0, w);
                const float a = s * 0.2f, dir = i ? 1.0f : -1.0f;
                if (across) {
                    dl->AddTriangleFilled(ImVec2(k.x + dir * a, k.y), ImVec2(k.x - dir * a * 0.6f, k.y - a),
                                          ImVec2(k.x - dir * a * 0.6f, k.y + a), ink);
                } else {
                    dl->AddTriangleFilled(ImVec2(k.x, k.y + dir * a), ImVec2(k.x - a, k.y - dir * a * 0.6f),
                                          ImVec2(k.x + a, k.y - dir * a * 0.6f), ink);
                }
            }
            return kw * 2.0f + s * 0.12f;
        }
        // The d-pad: a cross, up and down (or left and right) lit.
        const float arm = r * 0.36f;
        const ImU32 dim = rgb(0x5a, 0x4e, 0x4a);
        dl->AddRectFilled(ImVec2(c.x - r, c.y - arm), ImVec2(c.x + r, c.y + arm), dim, s * 0.06f);
        dl->AddRectFilled(ImVec2(c.x - arm, c.y - r), ImVec2(c.x + arm, c.y + r), dim, s * 0.06f);
        if (across) {
            dl->AddRectFilled(ImVec2(c.x - r, c.y - arm), ImVec2(c.x - arm, c.y + arm), ink, s * 0.06f);
            dl->AddRectFilled(ImVec2(c.x + arm, c.y - arm), ImVec2(c.x + r, c.y + arm), ink, s * 0.06f);
        } else {
            dl->AddRectFilled(ImVec2(c.x - arm, c.y - r), ImVec2(c.x + arm, c.y - arm), ink, s * 0.06f);
            dl->AddRectFilled(ImVec2(c.x - arm, c.y + arm), ImVec2(c.x + arm, c.y + r), ink, s * 0.06f);
        }
        return s;
    }
    if (style == "keyboard") {
        const char* label = face == 1 ? "Enter" : "Esc";
        return key(label, std::max(s, font->CalcTextSizeA(s * 0.48f, FLT_MAX, 0.0f, label).x + s * 0.5f));
    }
    const bool south = (face == 1) != swapped; // confirm is the bottom button unless swapped
    if (style == "xbox" || style == "nintendo") {
        const bool xbox = style == "xbox";
        const char* letter = xbox ? (south ? "A" : "B") : (south ? "B" : "A");
        dl->AddCircleFilled(c, r, xbox ? (south ? rgb(0x3f, 0xae, 0x49) : rgb(0xd9, 0x37, 0x2f)) : cap, 32);
        if (!xbox) dl->AddCircle(c, r - w * 0.5f, edge, 32, w);
        const float ts = s * 0.62f;
        const ImVec2 size = font->CalcTextSizeA(ts, FLT_MAX, 0.0f, letter);
        dl->AddText(font, ts, ImVec2(c.x - size.x * 0.5f, c.y - size.y * 0.5f), ink, letter);
        return s;
    }
    // PlayStation: a dark button with the cross (blue) or the circle (red).
    dl->AddCircleFilled(c, r, cap, 32);
    dl->AddCircle(c, r - w * 0.5f, edge, 32, w);
    const float m = r * 0.42f, line = std::max(2.0f, s * 0.1f);
    if (south) {
        const ImU32 blue = rgb(0x6b, 0x9a, 0xe8);
        dl->AddLine(ImVec2(c.x - m, c.y - m), ImVec2(c.x + m, c.y + m), blue, line);
        dl->AddLine(ImVec2(c.x - m, c.y + m), ImVec2(c.x + m, c.y - m), blue, line);
    } else {
        dl->AddCircle(c, m * 1.1f, rgb(0xe5, 0x55, 0x5e), 32, line);
    }
    return s;
}

// A save's text, one line each: the name, the place, the date, then difficulty and play time; an
// unreadable save has two lines and the new save (or an answer) one.
std::vector<std::string_view> SaveLines(const std::string& text) {
    std::vector<std::string_view> lines;
    for (size_t start = 0; start <= text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        if (end > start) lines.emplace_back(text.data() + start, end - start);
        start = end + 1;
    }
    return lines;
}

// The item whose large picture is shown: a confirmation shows the new save's, kept after the answers.
int ChoiceLargeWanted() {
    return choice_preview_label.empty() ? choice_index : int(choice_items.size());
}

// A row of a list still being read (its text may be there from before).
bool ChoiceWaiting(int i) {
    return choice_row && i < int(choice_loaded.size()) && !choice_loaded[i];
}

// A picture fitted to `p0`-`p1` by cropping its UVs (no stretching), or the new save's "+" when null (an
// empty frame while `waiting` for the picture).
void SavePicture(ImDrawList* dl, ImTextureData* picture, ImVec2 p0, ImVec2 p1, bool selected, float k, bool waiting = false) {
    if (picture) {
        const float box = (p1.x - p0.x) / (p1.y - p0.y), art = float(picture->Width) / float(picture->Height);
        const float u = art > box ? box / art : 1.0f, v = art > box ? 1.0f : art / box;
        dl->AddImage(picture->GetTexRef(), p0, p1, ImVec2((1.0f - u) * 0.5f, (1.0f - v) * 0.5f),
                     ImVec2((1.0f + u) * 0.5f, (1.0f + v) * 0.5f));
    } else {
        dl->AddRectFilled(p0, p1, ImGui::GetColorU32(Ink::Panel));
        const ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
        const float arm = waiting ? 0.0f : std::min(p1.x - p0.x, p1.y - p0.y) * 0.16f, w = std::max(2.0f, 3.0f * k);
        const ImU32 ink = ImGui::GetColorU32(selected ? Ink::AccentHi : Ink::Muted);
        dl->AddLine(ImVec2(c.x - arm, c.y), ImVec2(c.x + arm, c.y), ink, w);
        dl->AddLine(ImVec2(c.x, c.y - arm), ImVec2(c.x, c.y + arm), ink, w);
    }
    dl->AddRect(p0, p1, ImGui::GetColorU32(Ink::Line), 0.0f, 0, std::max(1.0f, k));
}

// The game's save list (sceSaveDataDialog) over the whole screen, in the F1 menu's look: the brand bar
// on top, the saves on the left (at most half the screen, the chosen one in red), the chosen save's
// picture and details on the right, the keys in the bar below. Asked to overwrite, the answers are the
// list and the right shows the new save's picture and the save it replaces. Sized by the screen's
// height (by the width where it is narrower than 4:3), so every aspect ratio gets the same list and
// the picture takes the width left.
void ChoiceBox() {
    static ImTextureData* emblem = LoadArt("spartanport.png");
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float W = viewport->Size.x, H = viewport->Size.y, ox = viewport->Pos.x, oy = viewport->Pos.y;
    const float k = SpartanLayout::FitScale(W, H);
    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    ImGui::Begin("##choice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto rgba = [](int r, int g, int b, float a = 1.0f) { return IM_COL32(r, g, b, int(a * 255.0f)); };
    ImFont* body = ImGui::GetFont();
    ImFont* display = title_font && !SpartanUi::cjk ? title_font : body;
    const ImU32 text = ImGui::GetColorU32(Ink::Text), muted = ImGui::GetColorU32(Ink::Muted),
                line = ImGui::GetColorU32(Ink::Line), gold = rgba(0xb8, 0x86, 0x2b),
                bar = rgba(0x0d, 0x0b, 0x0b, 0.94f), red = ImGui::GetColorU32(Ink::AccentHi);

    const bool confirm = !choice_preview_label.empty();
    const size_t details = confirm ? choice_title.find("\n\n") : std::string::npos;
    const std::string heading = SaveTr(choice_title.substr(0, details));
    const int count = int(choice_items.size());
    const size_t listed = std::min(choice_textures.size(), choice_items.size());
    const int saves = count - (choice_row && count && choice_names[0].empty()); // without the new save's row
    const bool pictures = choice_row ? saves > 0
                                     : !confirm && std::any_of(choice_textures.begin(), choice_textures.begin() + listed,
                                                               [](ImTextureData* tex) { return tex != nullptr; });
    const auto picture_of = [&](int i) { return pictures && i < int(listed) ? choice_textures[i] : nullptr; };

    // The game darkened behind, darker under the list.
    const float top = oy + 64.0f * k, bottom = oy + H - 52.0f * k;
    const float list_w = std::min(W * 0.5f, 760.0f * k);
    dl->AddRectFilled(ImVec2(ox, oy), ImVec2(ox + W, oy + H), rgba(6, 5, 5, 0.62f));
    dl->AddRectFilledMultiColor(ImVec2(ox + list_w, top), ImVec2(ox + list_w + 260.0f * k, bottom),
                                rgba(13, 11, 11, 0.55f), rgba(13, 11, 11, 0.0f), rgba(13, 11, 11, 0.0f),
                                rgba(13, 11, 11, 0.55f));

    // Brand bar: the launcher's icon and SPARTANPORT, then the action as the open tab.
    dl->AddRectFilled(ImVec2(ox, oy), ImVec2(ox + W, top), bar);
    dl->AddLine(ImVec2(ox, top), ImVec2(ox + W, top), line, std::max(1.0f, k));
    float x = ox + 28.0f * k;
    if (emblem) {
        const float eh = 40.0f * k, ew = eh * emblem->Width / emblem->Height;
        dl->AddImage(emblem->GetTexRef(), ImVec2(x, oy + 12.0f * k), ImVec2(x + ew, oy + 12.0f * k + eh));
        x += ew + 12.0f * k;
    }
    const float brand = 20.0f * k;
    dl->AddText(display, brand, ImVec2(x, oy + (64.0f * k - brand) * 0.5f), text, "SPARTANPORT");
    x = ox + 300.0f * k;
    dl->AddLine(ImVec2(x, oy), ImVec2(x, top), line, std::max(1.0f, k));
    const float tab = 17.0f * k;
    const float tab_w = display->CalcTextSizeA(tab, FLT_MAX, 0.0f, heading.c_str()).x;
    x += 18.0f * k;
    dl->AddRectFilled(ImVec2(x, oy), ImVec2(x + tab_w + 40.0f * k, top), rgba(0xc8, 0x1e, 0x25, 0.12f));
    dl->AddRectFilled(ImVec2(x, top - 3.0f * k), ImVec2(x + tab_w + 40.0f * k, top), red);
    dl->AddText(display, tab, ImVec2(x + 20.0f * k, oy + (64.0f * k - tab) * 0.5f), text, heading.c_str());

    // At the bar's right end: the chosen save of how many, and what the runtime has to say of the list.
    if (choice_row && saves > 0) {
        const int at = choice_index + 1 - (count - saves);
        const std::string place = (at ? std::to_string(at) + " / " : "") + std::to_string(saves);
        float end = ox + W - 30.0f * k;
        end -= body->CalcTextSizeA(tab, FLT_MAX, 0.0f, place.c_str()).x;
        dl->AddText(body, tab, ImVec2(end, oy + (64.0f * k - tab) * 0.5f), text, place.c_str());
        std::string note = SaveTr(choice_note);
        if (const size_t gap = note.find("\n\n"); gap != std::string::npos) note.replace(gap, 2, "  ·  ");
        std::ranges::replace(note, '\n', ' ');
        const float from = x + tab_w + 60.0f * k, note_w = body->CalcTextSizeA(tab, FLT_MAX, 0.0f, note.c_str()).x;
        end -= 28.0f * k;
        const float size = tab * std::min(1.0f, std::max(end - from, 1.0f) / std::max(note_w, 1.0f)); // narrow screens
        if (!note.empty())
            dl->AddText(body, size, ImVec2(end - note_w * size / tab, oy + (64.0f * k - size) * 0.5f), gold, note.c_str());
    }

    // The list: a row per save (picture, place, date) or per answer.
    dl->AddRectFilled(ImVec2(ox, top), ImVec2(ox + list_w, bottom), rgba(13, 11, 11, 0.86f));
    dl->AddLine(ImVec2(ox + list_w, top), ImVec2(ox + list_w, bottom), line, std::max(1.0f, k));
    const float lx = ox + 46.0f * k, lw = list_w - 76.0f * k;
    const float row_h = (pictures ? 104.0f : 56.0f) * k, gap = 8.0f * k;
    const float view_top = top + 22.0f * k, view_bottom = bottom - 18.0f * k, view_h = view_bottom - view_top;
    const float total = count * row_h + std::max(count - 1, 0) * gap;
    const float centre = choice_index * (row_h + gap) + row_h * 0.5f;
    const float scroll = std::clamp(centre - view_h * 0.5f, 0.0f, std::max(total - view_h, 0.0f));
    // The F1 menu's thin track on the left, here as where the list is scrolled to.
    const float track_x = ox + 20.0f * k;
    dl->AddRectFilled(ImVec2(track_x, view_top), ImVec2(track_x + 3.0f * k, view_bottom), ImGui::GetColorU32(Ink::Card));
    if (total > view_h) {
        const float thumb = view_h * view_h / total, thumb_y = view_top + scroll / (total - view_h) * (view_h - thumb);
        dl->AddRectFilled(ImVec2(track_x, thumb_y), ImVec2(track_x + 3.0f * k, thumb_y + thumb), ImGui::GetColorU32(Ink::Accent));
    }
    const float size = 18.0f * k, small = 15.0f * k;
    dl->PushClipRect(ImVec2(ox, view_top), ImVec2(ox + list_w, view_bottom), true);
    for (int i = 0; i < count; ++i) {
        const float y = view_top + i * (row_h + gap) - scroll;
        if (y + row_h < view_top || y > view_bottom) continue;
        const bool selected = i == choice_index;
        const ImVec2 p0(lx, y), p1(lx + lw, y + row_h);
        dl->AddRectFilled(p0, p1, selected ? rgba(0xa4, 0x16, 0x1a, 0.42f) : rgba(0x1d, 0x17, 0x17, 0.78f));
        dl->AddRect(p0, p1, selected ? red : line, 0.0f, 0, std::max(1.0f, (selected ? 2.0f : 1.0f) * k));
        if (selected) dl->AddRectFilled(p0, ImVec2(p0.x + 5.0f * k, p1.y), red);
        const std::string item = SaveTr(choice_items[i]);
        const auto lines = SaveLines(item);
        float tx = p0.x + 24.0f * k;
        if (pictures) {
            const float ph = row_h - 20.0f * k;
            SavePicture(dl, picture_of(i), ImVec2(tx - 8.0f * k, y + 10.0f * k),
                        ImVec2(tx - 8.0f * k + ph * 16.0f / 9.0f, y + 10.0f * k + ph), selected, k, ChoiceWaiting(i));
            tx += ph * 16.0f / 9.0f + 10.0f * k;
        }
        const std::string_view main = lines.size() >= 3 ? lines[1] : lines.empty() ? std::string_view() : lines[0];
        const std::string_view sub = lines.size() >= 3 ? lines[2] : lines.size() == 2 ? lines[1] : std::string_view();
        const float block = size + (sub.empty() ? 0.0f : 6.0f * k + small);
        const float ty = y + (row_h - block) * 0.5f;
        dl->PushClipRect(ImVec2(tx, y), ImVec2(p1.x - 12.0f * k, y + row_h), true);
        dl->AddText(body, size, ImVec2(tx, ty), selected ? IM_COL32_WHITE : text, main.data(), main.data() + main.size(), 0.0f);
        if (!sub.empty())
            dl->AddText(body, small, ImVec2(tx, ty + size + 6.0f * k), muted, sub.data(), sub.data() + sub.size(), 0.0f);
        dl->PopClipRect();
    }
    dl->PopClipRect();

    // The chosen save (or the new save, asked to overwrite): a large picture, the place, the rest.
    std::string chosen;
    ImTextureData* picture = nullptr;
    bool show = pictures;
    if (confirm) {
        chosen = choice_preview_label;
        if (details != std::string::npos) chosen += "\n" + choice_title.substr(details + 2);
        picture = choice_textures.size() > choice_items.size() ? choice_textures.back() : nullptr;
        show = true;
    } else if (count) {
        chosen = choice_items[choice_index];
        picture = picture_of(choice_index);
    }
    if (choice_large && choice_large_index == ChoiceLargeWanted()) picture = choice_large;
    chosen = SaveTr(chosen);
    if (show && !chosen.empty()) {
        const auto lines = SaveLines(chosen);
        const float area = ox + list_w + 64.0f * k, rw = ox + W - 64.0f * k - area;
        const float place_size = 34.0f * k, info = 19.0f * k, info_gap = 8.0f * k;
        const size_t first = lines.size() >= 3 ? 1 : 0;
        const float text_h = place_size + 26.0f * k + float(lines.size() - 1) * (info + info_gap);
        const float room = view_h - text_h - 24.0f * k;
        const float pw = std::min(rw, room * 16.0f / 9.0f), ph = pw * 9.0f / 16.0f;
        const float rx = area + (rw - pw) * 0.5f; // wide screens: centred in the room right of the list
        if (pw > 80.0f * k) {
            const ImVec2 p0(rx, view_top + 4.0f * k), p1(rx + pw, view_top + 4.0f * k + ph);
            dl->AddRectFilled(ImVec2(p0.x + 10.0f * k, p0.y + 12.0f * k), ImVec2(p1.x + 10.0f * k, p1.y + 12.0f * k),
                              rgba(0, 0, 0, 0.45f));
            SavePicture(dl, picture, p0, p1, true, k, !confirm && ChoiceWaiting(choice_index));
            float y = p1.y + 24.0f * k;
            const std::string_view place = lines.empty() ? std::string_view() : lines[first];
            dl->PushClipRect(ImVec2(rx, y), ImVec2(rx + pw, view_bottom), true);
            dl->AddText(display, place_size, ImVec2(rx, y), text, place.data(), place.data() + place.size());
            y += place_size + 10.0f * k;
            dl->AddRectFilledMultiColor(ImVec2(rx, y), ImVec2(rx + pw * 0.6f, y + 2.0f * k), gold,
                                        rgba(0xb8, 0x86, 0x2b, 0.0f), rgba(0xb8, 0x86, 0x2b, 0.0f), gold);
            y += 16.0f * k;
            for (size_t i = 0; i < lines.size(); ++i) {
                if (i == first || (i == 0 && !confirm && first == 1)) continue; // the game's name: the same on every save
                dl->AddText(body, info, ImVec2(rx, y), i == 0 ? gold : muted, lines[i].data(),
                            lines[i].data() + lines[i].size());
                y += info + info_gap;
            }
            dl->PopClipRect();
        }
    }

    // Keys bar.
    dl->AddRectFilled(ImVec2(ox, bottom), ImVec2(ox + W, oy + H), bar);
    dl->AddLine(ImVec2(ox, bottom), ImVec2(ox + W, bottom), line, std::max(1.0f, k));
    // Keys bar: Move, Confirm and Back with the chosen controller's icons, from the right; then, in a
    // list long enough to need them, the longer moves.
    const bool swapped = SpartanSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed) != 0;
    const float key_size = 17.0f * k, icon = 30.0f * k, mid = bottom + 26.0f * k;
    const int column = SaveLanguage();
    float right = ox + W - 30.0f * k;
    for (int face = 2; face >= 0; --face) {
        const char* label = kSaveTexts[11 + face][column];
        // Measure the icon first (keys are wider), then draw it right-aligned.
        const float iw = PadIcon(dl, body, ImVec2(-1e5f, -1e5f), icon, face, swapped);
        PadIcon(dl, body, ImVec2(right - iw * 0.5f, mid), icon, face, swapped);
        right -= iw + 10.0f * k;
        const float lw = body->CalcTextSizeA(key_size, FLT_MAX, 0.0f, label).x;
        dl->AddText(body, key_size, ImVec2(right - lw, mid - key_size * 0.5f), rgba(0xc9, 0xc4, 0xbd), label);
        right -= lw + 34.0f * k;
    }
    for (int pair = 0; choice_row && count > SpartanSaveList::Jump && pair < 2; ++pair) {
        for (int face = 5 + pair * 2; face >= 4 + pair * 2; --face) {
            const float iw = PadIcon(dl, body, ImVec2(-1e5f, -1e5f), icon, face, swapped);
            PadIcon(dl, body, ImVec2(right - iw * 0.5f, mid), icon, face, swapped);
            right -= iw + 6.0f * k;
        }
        const char* label = kSaveTexts[14 + pair][column];
        const float lw = body->CalcTextSizeA(key_size, FLT_MAX, 0.0f, label).x;
        dl->AddText(body, key_size, ImVec2(right - 4.0f * k - lw, mid - key_size * 0.5f), rgba(0xc9, 0xc4, 0xbd), label);
        right -= lw + 38.0f * k;
    }
    ImGui::End();
}

// The loading screen's art from the launcher folder beside bin/: the launcher's key art, already
// darkened for text (backdrop),
// the SP emblem and the SpartanPort wordmark. Render thread; loaded once, kept for the run.
// shortcut: about 7 MB of textures stay after the screen closes; free them if memory gets tight.
struct LoadingArt {
    ImTextureData* backdrop = nullptr;
    ImTextureData* emblem = nullptr;
    ImTextureData* wordmark = nullptr;
    bool tried = false;
};
LoadingArt loading_art;

ImTextureData* LoadArt(const char* name) {
    const char* base = SDL_GetBasePath();
    const std::filesystem::path bin(base ? base : "");
    // Packages and the AppImage: bin/../launcher. The source tree: out/gpu/../../launcher. The Arch
    // package: /usr/lib/spartanport/../../share/spartanport/launcher.
    for (const auto& dir : {bin / ".." / "launcher", bin / ".." / ".." / "launcher",
                            bin / ".." / ".." / "share" / "spartanport" / "launcher"}) {
        SpartanPng::Image image;
        if (!SpartanPng::LoadRgba((dir / name).string().c_str(), image)) {
            continue;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, image.width, image.height);
        std::memcpy(tex->GetPixels(), image.rgba.data(), image.rgba.size());
        ImGui::RegisterUserTexture(tex);
        return tex;
    }
    std::printf("Overlay: loading screen art %s not found\n", name);
    return nullptr;
}

struct Ember {
    float x, y, vx, vy, life, radius;
};
std::vector<Ember> embers; // render thread
u32 eta_stage = 0;         // the stage the time estimate follows
u32 eta_done = 0;          // its count when the estimate started
u32 eta_total = 0;         // its total
double eta_start = 0.0;    // ImGui time then

ImU32 Rgba(int r, int g, int b, float a = 1.0f) {
    return IM_COL32(r, g, b, int(std::clamp(a, 0.0f, 1.0f) * 255.0f));
}

// A soft round glow, drawn as rings from the edge in.
void Glow(ImDrawList* dl, ImVec2 c, float radius, int r, int g, int b, float alpha) {
    constexpr int kRings = 40;
    for (int i = kRings; i >= 1; --i) {
        const float f = float(i) / kRings;
        dl->AddCircleFilled(c, radius * f, Rgba(r, g, b, alpha * (1.0f - f) * (1.0f - f) * 0.3f), 64);
    }
}

void Label(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const char* text, float align = 0.0f) {
    if (align != 0.0f) {
        at.x -= font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x * align;
    }
    dl->AddText(font, size, at, col, text);
}

// The shader preparation screen (proposal "Brasa"): the launcher's key art darkened, the SP emblem
// with an ember glow, the wordmark, the step and why it runs, a thin gold line with an ember head
// that throws sparks, the count and the time left, the steps, and how to skip.
void LoadingScreen() {
    if (!loading_art.tried) {
        loading_art.tried = true;
        loading_art.backdrop = LoadArt("loading-background.jpg");
        loading_art.emblem = LoadArt("spartanport.png");
        loading_art.wordmark = LoadArt("logo.png");
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float W = viewport->Size.x, H = viewport->Size.y, ox = viewport->Pos.x, oy = viewport->Pos.y;
    const float k = SpartanLayout::FitScale(W, H);
    const float t = float(ImGui::GetTime()), dt = std::min(ImGui::GetIO().DeltaTime, 0.05f);
    const u32 done = loading_done, total = loading_total, stage = loading_stage;
    const float frac = total ? std::clamp(float(done) / float(total), 0.0f, 1.0f) : 0.0f;

    dl->AddRectFilled(ImVec2(ox, oy), ImVec2(ox + W, oy + H), Rgba(5, 4, 4));
    if (ImTextureData* art = loading_art.backdrop) {
        // Cover the screen with a slow zoom: only the visible part of the picture, by its UVs.
        const float zoom = 1.04f + 0.03f * (0.5f + 0.5f * std::sin(t / 14.0f));
        const float scale = std::max(W / art->Width, H / art->Height) * zoom;
        const float uw = W / (art->Width * scale), uh = H / (art->Height * scale);
        const ImVec2 uv0((1.0f - uw) * 0.5f, (1.0f - uh) * 0.5f);
        // In 4 x 4 tiles: the preview's software renderer drops a textured quad this large.
        constexpr int kTiles = 4;
        for (int ty = 0; ty < kTiles; ++ty) {
            for (int tx = 0; tx < kTiles; ++tx) {
                const float fx0 = float(tx) / kTiles, fx1 = float(tx + 1) / kTiles;
                const float fy0 = float(ty) / kTiles, fy1 = float(ty + 1) / kTiles;
                dl->AddImage(art->GetTexRef(), ImVec2(ox + W * fx0, oy + H * fy0), ImVec2(ox + W * fx1, oy + H * fy1),
                             ImVec2(uv0.x + uw * fx0, uv0.y + uh * fy0), ImVec2(uv0.x + uw * fx1, uv0.y + uh * fy1));
            }
        }
    }

    const bool cjk = SpartanUi::cjk || SpartanUi::loading_language != int(SpartanUi::LoadingLanguage::Menu);
    ImFont* body = ImGui::GetFont();
    ImFont* display = title_font && !cjk ? title_font : body;
    const float L = ox + 140.0f * k, R = ox + W - 140.0f * k, y = oy + H - 210.0f * k;
    const ImU32 text = ImGui::GetColorU32(Ink::Text), muted = ImGui::GetColorU32(Ink::Muted);

    // Emblem with a slow ember glow behind it, the wordmark beside it.
    const float eh = 150.0f * k, ey = y - 182.0f * k;
    float ew = eh;
    if (ImTextureData* e = loading_art.emblem) {
        ew = eh * e->Width / e->Height;
        Glow(dl, ImVec2(L + ew * 0.5f, ey + eh * 0.55f), eh * 0.95f, 200, 30, 37,
             0.75f + 0.35f * std::sin(t / 0.9f));
        dl->AddImage(e->GetTexRef(), ImVec2(L, ey), ImVec2(L + ew, ey + eh));
    }
    const float tx = L + ew + 28.0f * k;
    if (ImTextureData* m = loading_art.wordmark) {
        const float mh = 46.0f * k, mw = mh * m->Width / m->Height;
        dl->AddImage(m->GetTexRef(), ImVec2(tx, ey + 6.0f * k), ImVec2(tx + mw, ey + 6.0f * k + mh));
    }

    using SpartanUi::LoadingTr;
    const char* title = stage == LoadingShaders     ? LoadingTr("Preparing shaders")
                        : stage == LoadingPipelines ? LoadingTr("Preparing pipelines")
                        : stage == LoadingCache     ? LoadingTr("Reading the shader cache")
                                                    : Tr("Preparing graphics...");
    static constexpr const char* kReasons[] = {
        "First start: preparing the graphics once", "New graphics driver: preparing the pipelines again",
        "New shader list: preparing what changed", "Port update: preparing the graphics again",
        "Reading the saved shaders from the disk"};
    const char* reason = LoadingTr(kReasons[std::min<u32>(loading_reason, LoadingCacheOnly)]);
    Label(dl, display, 40.0f * k, ImVec2(tx, y - 92.0f * k), text, title);
    Label(dl, body, 20.0f * k, ImVec2(tx, y - 40.0f * k), muted, reason);

    // Count and time left, from this stage's own pace.
    // A new step can start before its first count arrives: a count that falls or a new total also
    // restarts the estimate.
    if (stage != eta_stage || total != eta_total || done < eta_done) {
        eta_stage = stage;
        eta_done = done;
        eta_total = total;
        eta_start = t;
    }
    if (total) {
        const char* code = SpartanUi::loading_language == int(SpartanUi::LoadingLanguage::Menu)
                               ? SpartanUi::Languages[SpartanUi::language].code.data()
                               : std::getenv("SPARTAN_UI_LANGUAGE");
        const std::string_view lang = code ? code : "en";
        const std::string count =
            SpartanUi::FormatCount(done, lang) + " / " + SpartanUi::FormatCount(total, lang);
        Label(dl, body, 30.0f * k, ImVec2(R, y - 82.0f * k), text, count.c_str(), 1.0f);
        const double spent = t - eta_start;
        char left[160] = "";
        if (done >= total) {
            std::snprintf(left, sizeof(left), "%s", LoadingTr("Almost done"));
        } else if (spent >= 2.0 && done > eta_done) {
            const double secs = (total - done) * spent / double(done - eta_done);
            if (secs < 3.0) {
                std::snprintf(left, sizeof(left), "%s", LoadingTr("Almost done"));
            } else if (secs < 60.0) {
                std::snprintf(left, sizeof(left), LoadingTr("About %d s left"), int(std::ceil(secs)));
            } else {
                std::snprintf(left, sizeof(left), LoadingTr("About %d min left"), int(std::ceil(secs / 60.0)));
            }
        }
        Label(dl, body, 20.0f * k, ImVec2(R, y - 40.0f * k), muted, left, 1.0f);
    }

    // The line: a dark track, the gold part so far, and the ember head with its sparks. Without a
    // count the head sweeps back and forth, so the screen never looks stopped.
    dl->AddRectFilled(ImVec2(L, y), ImVec2(R, y + 3.0f * k), Rgba(42, 32, 32));
    const float hx = total ? L + (R - L) * frac : L + (R - L) * (0.5f + 0.5f * std::sin(t * 1.2f));
    if (total) {
        dl->AddRectFilledMultiColor(ImVec2(L, y - 0.5f * k), ImVec2(hx, y + 3.5f * k), Rgba(164, 22, 26),
                                    Rgba(184, 134, 43), Rgba(184, 134, 43), Rgba(164, 22, 26));
    }
    Glow(dl, ImVec2(hx, y + 1.5f * k), 28.0f * k, 240, 190, 90, 0.9f + 0.3f * std::sin(t / 0.18f));
    if (frac < 1.0f && (std::rand() & 1)) {
        embers.push_back({hx + float(std::rand() % 9 - 4) * k, y, float(std::rand() % 41 - 20) * k,
                          -(30.0f + float(std::rand() % 60)) * k, 1.0f,
                          (1.2f + float(std::rand() % 20) / 10.0f) * k});
    }
    for (Ember& e : embers) {
        e.life -= dt * 0.7f;
        e.x += e.vx * dt;
        e.y += e.vy * dt;
        e.vx += float(std::rand() % 61 - 30) * k * dt;
        const ImU32 col = e.life > 0.6f ? Rgba(224, 178, 90, e.life) : Rgba(200, 30, 37, e.life);
        dl->AddCircleFilled(ImVec2(e.x, e.y), e.radius, col, 8);
    }
    std::erase_if(embers, [](const Ember& e) { return e.life <= 0.0f; });

    // The steps planned, the one running in gold.
    static constexpr std::pair<u32, const char*> kSteps[] = {
        {LoadingShaders, "Shaders"}, {LoadingPipelines, "Pipelines"}, {LoadingCache, "Cache"}};
    float sx = L;
    const float sy = y + 46.0f * k, ss = 17.0f * k;
    for (const auto& [bit, name] : kSteps) {
        if (!(loading_steps & bit)) {
            continue;
        }
        const bool now = stage == bit, past = stage > bit;
        const ImU32 col = now ? Rgba(224, 178, 90) : past ? text : Rgba(76, 68, 64);
        const ImVec2 dot(sx + 8.0f * k, sy + ss * 0.6f);
        if (now || past) {
            dl->AddCircleFilled(dot, 6.0f * k, col, 16);
        } else {
            dl->AddCircle(dot, 6.0f * k, col, 16, 1.5f * k);
        }
        const char* label = LoadingTr(name);
        Label(dl, body, ss, ImVec2(sx + 22.0f * k, sy), col, label);
        sx += 22.0f * k + body->CalcTextSizeA(ss, FLT_MAX, 0.0f, label).x + 30.0f * k;
    }
    Label(dl, body, 18.0f * k, ImVec2(R, sy), muted, LoadingTr("Esc or Circle: start playing now"), 1.0f);
}

void FpsCounter() {
    const auto& s = SpartanSettings::Get();
    const std::string text = OverlayText();
    if (text.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    const int corner = s.overlay_corner;
    const bool right = corner == 1 || corner == 3, bottom = corner >= 2;
    ImGui::SetNextWindowPos(ImVec2(right ? viewport->WorkPos.x + viewport->WorkSize.x - pad : viewport->WorkPos.x + pad,
                                   bottom ? viewport->WorkPos.y + viewport->WorkSize.y - pad : viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowBgAlpha(s.overlay_opacity / 100.0f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
    UiText(text.c_str());
    ImGui::End();
}

void BackgroundLoading() {
    const u32 done = background_done, total = std::max(background_total.load(), 1u);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad,
                                   viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.35f);
    ImGui::Begin("##background_loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextDisabled(Tr("Loading shader cache %u%%"), u32(u64(done) * 100 / total));
    ImGui::End();
}

// Trophy texts and list (set once by spartanportgpu_trophy_setup from the runtime, which reads them from the
// launcher's trophy_texts.txt): the labels of the notice and of the in-game trophy window.
struct TrophyLabels {
    std::string heading = "Trophies", notice = "TROPHY UNLOCKED", unlocked = "UNLOCKED", locked = "LOCKED";
    std::string all = "All trophies", only_unlocked = "Unlocked", only_locked = "Locked";
    std::string counter = "{} of {} unlocked";
    std::string hint = "Up/Down: scroll   Left/Right: filter   F8 / R3+R2 / Esc: close";
    std::string notifications = "Notifications";
    std::string order_list = "List order", order_common = "Most earned first", order_rare = "Rarest first";
    std::string rarity = "{}% of players";
    std::string common = "Common", rare = "Rare", very_rare = "Very rare", ultra_rare = "Ultra rare";
    std::string hint_order = "Triangle/Tab: order   L1/R1: notifications";
    std::string hint_notifications = "L1/R1: trophies   F8 / R3+R2 / Esc: close";
};
struct TrophyRow {
    int id = 0;
    std::string name, detail;
    float earned = -1.0f;            // percent of players who earned it (spartanport_trophy_rarity.h); -1 unknown
    SpartanToast::Grade grade = SpartanToast::Grade::Unknown; // by the colour of its icon
    SpartanPng::Image image;         // decoded icon, waiting for its texture
    ImTextureData* tex = nullptr; // render thread, lives for the whole run
};
TrophyLabels trophy_labels;                      // imgui_mutex
std::vector<TrophyRow> trophy_rows;              // imgui_mutex
const volatile uint32_t* trophy_flags = nullptr; // the runtime's unlocked bits, read live
std::atomic<bool> trophy_ready{false}, trophy_started{false};
std::atomic<bool> trophy_view{false};            // the in-game trophy window is open
int trophy_filter = 0;                           // 0 all, 1 unlocked, 2 locked
int trophy_grade = 0;                            // 0 every grade, else only that SpartanToast::Grade
int trophy_order = SpartanTrophyRarity::MostEarned; // SpartanTrophyRarity::Order
int trophy_page = 0;                             // 0 the list, 1 the notification options
bool trophy_focus = false;                       // give the window the focus on its next frame
float trophy_scroll = 0.0f;                      // pixels

// What the notification themes (spartanport_trophy_toast.cpp) show of each trophy, by id: filled
// once by spartanportgpu_trophy_setup's worker, read from any thread.
std::mutex trophy_entry_mutex;
std::vector<SpartanToast::Entry> trophy_entries; // trophy_entry_mutex

SpartanToast::Entry TrophyEntry(int id) {
    std::scoped_lock lock{trophy_entry_mutex};
    return id >= 0 && id < int(trophy_entries.size()) ? trophy_entries[size_t(id)] : SpartanToast::Entry{};
}

// imgui_mutex held (the toast draws inside Render): the list's texture of a trophy's icon.
ImTextureRef TrophyIcon(int id) {
    for (const TrophyRow& row : trophy_rows) {
        if (row.id == id && row.tex) {
            return row.tex->GetTexRef();
        }
    }
    return {};
}

// The launcher's trophy texts in a language (<user>/trophy_texts/<code>.txt); empty when missing.
SpartanTrophyTexts::Texts ReadTrophyTexts(std::string_view code) {
    const char* dir = std::getenv("SPARTAN_USER_DIR");
    const std::string path = std::string(dir && dir[0] ? dir : "user") + "/trophy_texts/" + std::string(code) + ".txt";
    std::ifstream file(path, std::ios::binary);
    return SpartanTrophyTexts::Parse(std::string(std::istreambuf_iterator<char>(file), {}));
}

// The labels, names and descriptions of `texts` over the window's (what the file lacks stays).
void TakeTrophyTexts(const SpartanTrophyTexts::Texts& texts, TrophyLabels& labels, std::vector<TrophyRow>& rows,
                     std::vector<SpartanToast::Entry>& entries) {
    std::string* const fields[] = {&labels.heading, &labels.notice, &labels.unlocked, &labels.locked,
                                   &labels.all, &labels.only_unlocked, &labels.only_locked, &labels.counter,
                                   &labels.hint, &labels.notifications, &labels.order_list, &labels.order_common,
                                   &labels.order_rare, &labels.rarity, &labels.common, &labels.rare,
                                   &labels.very_rare, &labels.ultra_rare, &labels.hint_order,
                                   &labels.hint_notifications};
    static const char* const keys[] = {"heading", "notice", "unlocked", "locked", "all", "only_unlocked",
                                       "only_locked", "counter", "hint", "notifications", "order_list",
                                       "order_common", "order_rare", "rarity", "common", "rare", "very_rare",
                                       "ultra_rare", "hint_order", "hint_notifications"};
    for (const auto& [key, text] : texts.labels) {
        for (size_t k = 0; k < std::size(keys); ++k) {
            if (key == keys[k] && !text.empty()) {
                *fields[k] = text;
            }
        }
    }
    for (TrophyRow& row : rows) {
        const auto& [name, detail] = texts.trophies[size_t(row.id)];
        if (!name.empty()) {
            row.name = name;
            row.detail = detail;
        }
    }
    for (size_t id = 0; id < entries.size() && id < texts.trophies.size(); ++id) {
        if (!texts.trophies[id].first.empty()) {
            entries[id].name = texts.trophies[id].first;
            entries[id].detail = texts.trophies[id].second;
        }
    }
}

// imgui_mutex held: the menu, the trophy window and the notifications in Languages[index] at once.
void ApplyLanguage(int index) {
    index = SpartanUi::SetLanguage(index);
    SpartanToast::SetDefaultTexts(Tr("Trophy unlocked!"), {"", Tr("Bronze"), Tr("Silver"), Tr("Gold"), Tr("Platinum")});
    if (!trophy_ready) {
        return; // spartanportgpu_trophy_setup reads the language's texts itself
    }
    const auto texts = ReadTrophyTexts(SpartanUi::Languages[index].code);
    if (!texts.count) {
        return;
    }
    std::scoped_lock lock{trophy_entry_mutex};
    TakeTrophyTexts(texts, trophy_labels, trophy_rows, trophy_entries);
}

// The language row (the F1 menu's Game tab and the trophy window's Notifications page): "Same as the
// launcher", then every language the overlay can draw (Chinese, Japanese and Korean once their font is loaded).
void LanguageRow() {
    auto& s = SpartanSettings::Get();
    const char* env = std::getenv("SPARTAN_UI_LANGUAGE");
    const int launcher = SpartanUi::FindLanguage(env ? env : "");
    const std::string same = std::string(Tr("Same as the launcher")) + " (" + SpartanUi::Languages[launcher].name + ")";
    // "Same as the launcher" first, then every language the overlay can draw.
    std::vector<const char*> names{same.c_str()};
    std::vector<int> ids{-1};
    for (int i = 0; i < SpartanUi::LanguageCount; ++i) {
        if (!SpartanUi::CanDraw(i)) continue;
        names.push_back(SpartanUi::Languages[i].name);
        ids.push_back(i);
    }
    int index = int(std::find(ids.begin(), ids.end(), s.ui_language.load()) - ids.begin());
    if (index >= int(ids.size())) index = 0;
    if (IndexRow("Language", index, names.data(), int(names.size()),
                 "The language of this menu and of the trophies. Until you choose one, the launcher's is used.")) {
        s.ui_language = ids[index];
        ApplyLanguage(ids[index] >= 0 ? ids[index] : launcher);
        SpartanSettings::Save();
    }
}

// Trophy notices: queued by spartanportgpu_toast/spartanportgpu_toast_icon (any thread), drawn by Render in the
// top-right corner, below the FPS counter.
struct Toast {
    std::string text, detail;     // title (the trophy's name) and the line under it (its description)
    std::string notice;           // the first line; empty: the launcher's label
    std::chrono::steady_clock::time_point start, until;
    SpartanPng::Image image;         // decoded icon, waiting for its texture (empty: none)
    ImTextureData* tex = nullptr; // render thread only
    ImTextureData* shown = nullptr; // a preview's: the trophy list's icon (not owned)
};
std::mutex toast_mutex;
std::vector<Toast> toasts;
std::vector<ImTextureData*> toast_retired; // render thread only; freed once the backend destroyed them
std::atomic<bool> toast_active{false};
constexpr float kToastSeconds = 5.0f;

// Queues a notice (any thread). The notification options can lengthen it and change its first line.
void PushNotice(std::string title, std::string detail, SpartanPng::Image image, ImTextureData* shown = nullptr) {
    const SpartanToast::Options o = SpartanToast::GetOptions();
    const float seconds = o.hold_seconds > 0.0f ? o.hold_seconds : kToastSeconds;
    std::scoped_lock lock{toast_mutex};
    const auto now = std::chrono::steady_clock::now();
    if (toasts.size() >= 6) {
        toasts.front().until = now; // expires now; Render retires its texture
    }
    toasts.push_back({std::move(title), std::move(detail), o.text_banner, now,
                      now + std::chrono::milliseconds(int(seconds * 1000.0f)), std::move(image), nullptr, shown});
    toast_active = true;
}

// The notices' top edge: below the FPS counter when it is showing in the top-right half of the screen.
float NoticeTop(float pad, float gap) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    float y = viewport->WorkPos.y + pad;
    if (ImGuiWindow* fps = ImGui::FindWindowByName("##fps"); fps && fps->Active) {
        const float mid_x = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f;
        const float mid_y = viewport->WorkPos.y + viewport->WorkSize.y * 0.5f;
        if (fps->Pos.y < mid_y && fps->Pos.x + fps->Size.x > mid_x) {
            y = std::max(y, fps->Pos.y + fps->Size.y + gap);
        }
    }
    return y;
}

// The trophy window's second page, the notifications: theme, sound and timing (saved in
// user/custom_trophy/notifications.ini by SpartanToast, not in spartanport.ini), and previews that go
// through the same queue, renderer and sounds as a real unlock (nothing is unlocked or saved).
void NotificationsPage() {
    using SpartanToast::Grade;
    using SpartanToast::Theme;
    const auto T = [](const char* english) { return Tr(english); };
    SpartanToast::Options o = SpartanToast::GetOptions();
    bool changed = false;
    menu_k = base_scale;
    if (BeginRows("##trophy_notifications")) {
        LanguageRow();
        const char* themes[int(Theme::Count)];
        for (int i = 0; i < int(Theme::Count); ++i) {
            themes[i] = SpartanToast::ThemeLabel(Theme(i));
        }
        int theme = int(o.theme);
        if (IndexRow("Theme", theme, themes, int(Theme::Count),
                     "How an unlocked trophy is shown. Original is the port's own notice.")) {
            o.theme = Theme(theme);
            changed = true;
        }
        changed |= ToggleRow("Mute the sound", o.muted, "No sound plays without a sound file in user/custom_trophy.");
        ImGui::BeginDisabled(o.muted);
        {
            float volume = float(o.volume);
            char text[16];
            std::snprintf(text, sizeof(text), "%d%%", o.volume);
            if (FloatRow("Volume", volume, 0.0f, 100.0f, 5.0f, text)) {
                o.volume = int(volume);
                changed = true;
            }
        }
        ImGui::EndDisabled();
        {
            char text[24];
            std::snprintf(text, sizeof(text), "%.1f s", o.hold_seconds);
            changed |= FloatRow("Time on screen", o.hold_seconds, 0.0f, 20.0f, 0.5f,
                                o.hold_seconds < 0.05f ? T("Theme default") : text);
            if (o.hold_seconds < 0.05f) {
                o.hold_seconds = 0.0f;
            }
        }
        if (o.theme == Theme::CardCinematic) {
            float light = float(o.cinematic_intensity);
            char text[16];
            std::snprintf(text, sizeof(text), "%d%%", o.cinematic_intensity);
            if (FloatRow("Platinum light", light, 0.0f, 100.0f, 5.0f, text)) {
                o.cinematic_intensity = int(light);
                changed = true;
            }
        }
        if (o.theme != Theme::Original) {
            changed |= ToggleRow("Animate the platinum", o.platinum_animation,
                                 "Off: the platinum shows its own picture, like the other trophies.");
            changed |= ToggleRow("Write the grade", o.grade_label, "The grade's name before the second line.");
        }
        ImGui::EndTable();
    }
    if (changed) {
        SpartanToast::SetOptions(o);
    }

    // A trophy of each grade, shown as an unlock would be (the first trophy when none has that grade).
    std::vector<SpartanToast::Entry> entries;
    {
        std::scoped_lock lock{trophy_entry_mutex};
        entries = trophy_entries;
    }
    auto preview = [&](Grade grade) {
        int id = -1;
        for (int i = 0; i < int(entries.size()); ++i) {
            if (entries[size_t(i)].name.empty()) {
                continue;
            }
            if (id < 0 || (entries[size_t(i)].grade == grade && entries[size_t(id)].grade != grade)) {
                id = i;
            }
        }
        if (id < 0) {
            return;
        }
        if (o.theme != Theme::Original) {
            SpartanToast::Enqueue(id, true, int(grade));
            return;
        }
        ImTextureData* icon = nullptr;
        for (const TrophyRow& row : trophy_rows) {
            if (row.id == id) {
                icon = row.tex;
            }
        }
        PushNotice(entries[size_t(id)].name, entries[size_t(id)].detail, {}, icon);
        SpartanToast::PlaySound(id, int(grade));
    };
    Separator(T("Preview"));
    ImGui::BeginDisabled(entries.empty());
    static const char* const grade_names[] = {"Bronze", "Silver", "Gold", "Platinum"};
    static const ImVec4 grade_inks[] = {ImVec4(0.80f, 0.50f, 0.42f, 1.0f), ImVec4(0.78f, 0.81f, 0.86f, 1.0f),
                                        ImVec4(0.92f, 0.73f, 0.33f, 1.0f), ImVec4(0.70f, 0.82f, 0.95f, 1.0f)};
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float button_w = (ImGui::GetContentRegionAvail().x - spacing * 3) / 4;
    for (int i = 0; i < 4; ++i) {
        ImGui::PushStyleColor(ImGuiCol_Text, grade_inks[i]);
        if (ImGui::Button(T(grade_names[i]), ImVec2(button_w, 0))) {
            preview(Grade(i + 1));
        }
        ImGui::PopStyleColor();
        Help(T("A preview: it looks and sounds like an unlock; nothing is unlocked or saved."));
        if (i < 3) {
            ImGui::SameLine();
        }
    }
    const float half = (ImGui::GetContentRegionAvail().x - spacing) / 2;
    if (ImGui::Button(T("All four in a row"), ImVec2(half, 0))) {
        for (int i = 1; i <= 4; ++i) {
            preview(Grade(i));
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Three at once"), ImVec2(-FLT_MIN, 0))) {
        for (int i = 0; i < 3; ++i) {
            preview(Grade::Bronze);
        }
    }
    ImGui::EndDisabled();
    Separator(T("Your files"));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s %s", T("Sounds:"), SpartanToast::SoundSummary().c_str());
    ImGui::TextDisabled("%s %s", T("Pictures:"), SpartanToast::PictureSummary().c_str());
    DisabledText(T("Your own sounds, pictures, animations and texts go in user/custom_trophy "
                   "(docs/TROPHIES.md). Sounds reload here; pictures when the game starts."));
    ImGui::PopTextWrapPos();
    if (Button(T("Reload sounds"))) {
        SpartanToast::ReloadSounds();
    }
}

// imgui_mutex held, before NewFrame: icons that arrived become textures, destroyed ones are freed.
void UpdateToastTextures() {
    std::scoped_lock lock{toast_mutex};
    for (Toast& t : toasts) {
        if (t.tex || t.image.rgba.empty()) {
            continue;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, t.image.width, t.image.height);
        std::memcpy(tex->GetPixels(), t.image.rgba.data(), t.image.rgba.size());
        ImGui::RegisterUserTexture(tex);
        t.tex = tex;
        t.image = {};
    }
    std::erase_if(toast_retired, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    toast_active = !toasts.empty() || !toast_retired.empty();
}

// A gold medal with a cup, drawn with shapes: used when a trophy has no icon. a: overall opacity.
void DrawTrophyIcon(ImDrawList* dl, ImVec2 c, float r, float a) {
    auto col = [&](float R, float G, float B, float A) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(R, G, B, A * a));
    };
    dl->AddCircleFilled(c, r, col(0.96f, 0.74f, 0.20f, 1.0f), 48);
    dl->AddCircle(c, r, col(1.0f, 0.92f, 0.60f, 1.0f), 48, std::max(1.5f, r * 0.07f));
    const ImU32 ink = col(0.12f, 0.08f, 0.02f, 1.0f);
    const float u = r / 10.0f;
    dl->AddCircle(ImVec2(c.x - 5.4f * u, c.y - 2.6f * u), 2.2f * u, ink, 20, 1.3f * u);
    dl->AddCircle(ImVec2(c.x + 5.4f * u, c.y - 2.6f * u), 2.2f * u, ink, 20, 1.3f * u);
    dl->AddQuadFilled(ImVec2(c.x - 4.6f * u, c.y - 5.8f * u), ImVec2(c.x + 4.6f * u, c.y - 5.8f * u),
                      ImVec2(c.x + 2.4f * u, c.y + 1.6f * u), ImVec2(c.x - 2.4f * u, c.y + 1.6f * u), ink);
    dl->AddRectFilled(ImVec2(c.x - 0.9f * u, c.y + 1.6f * u), ImVec2(c.x + 0.9f * u, c.y + 4.4f * u), ink);
    dl->AddRectFilled(ImVec2(c.x - 3.2f * u, c.y + 4.4f * u), ImVec2(c.x + 3.2f * u, c.y + 6.0f * u), ink, 0.5f * u);
}

void ToastBox() {
    const auto now = std::chrono::steady_clock::now();
    struct Line {
        std::string text, detail, notice;
        float elapsed, left, seconds;
        ImTextureData* tex;
    };
    std::vector<Line> lines;
    {
        std::scoped_lock lock{toast_mutex};
        for (Toast& t : toasts) {
            if (t.until <= now && t.tex) {
                t.tex->WantDestroyNextFrame = true;
                toast_retired.push_back(t.tex);
                t.tex = nullptr;
            }
        }
        toasts.erase(std::remove_if(toasts.begin(), toasts.end(),
                                    [&](const Toast& t) { return t.until <= now; }),
                     toasts.end());
        for (const Toast& t : toasts) {
            lines.push_back({t.text, t.detail, t.notice, std::chrono::duration<float>(now - t.start).count(),
                             std::chrono::duration<float>(t.until - now).count(),
                             std::chrono::duration<float>(t.until - t.start).count(), t.tex ? t.tex : t.shown});
        }
        toast_active = !toasts.empty() || !toast_retired.empty();
    }
    if (lines.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float s = base_scale;
    const float pad = 20.0f * s, w = 380.0f * s, gap = 10.0f * s;
    const float text_x = 96.0f * s, wrap_w = w - text_x - 16.0f * s;
    const float fs = ImGui::GetFontSize();
    constexpr float kNameScale = 1.3f;
    float y = NoticeTop(pad, gap);
    for (size_t i = 0; i < lines.size(); i++) {
        const Line& l = lines[i];
        // The card grows with the wrapped name and description (never under 88 px).
        const float name_h = ImGui::CalcTextSize(l.text.c_str(), nullptr, false, wrap_w / kNameScale).y * kNameScale;
        const float detail_h = l.detail.empty() ? 0.0f : ImGui::CalcTextSize(l.detail.c_str(), nullptr, false, wrap_w).y;
        const float block = fs * 1.15f + name_h + (detail_h > 0.0f ? 4.0f * s + detail_h : 0.0f);
        const float h = std::max(88.0f * s, block + 28.0f * s);
        const float tin = std::min(1.0f, l.elapsed / 0.4f);
        const float ease = 1.0f - (1.0f - tin) * (1.0f - tin) * (1.0f - tin); // slides in from the right
        const float alpha = std::clamp(std::min(l.left / 0.5f, l.elapsed / 0.2f), 0.0f, 1.0f);
        const float x = viewport->WorkPos.x + viewport->WorkSize.x - pad + (1.0f - ease) * (w + pad);
        ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.05f, 0.08f, 0.92f * alpha));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.96f, 0.74f, 0.20f, 0.9f * alpha));
        char name[40];
        std::snprintf(name, sizeof(name), "##trophy_toast_%zu", i);
        ImGui::Begin(name, nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetWindowPos();
        const ImU32 gold = ImGui::ColorConvertFloat4ToU32(ImVec4(0.96f, 0.74f, 0.20f, alpha));
        const ImU32 goldSoft = ImGui::ColorConvertFloat4ToU32(ImVec4(0.96f, 0.74f, 0.20f, 0.75f * alpha));
        dl->AddRectFilled(p, ImVec2(p.x + 6.0f * s, p.y + h), gold, 10.0f * s, ImDrawFlags_RoundCornersLeft);
        if (l.tex) {
            const float icon = 64.0f * s;
            ImGui::SetCursorPos(ImVec2(18.0f * s, (h - 8.0f * s - icon) * 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            ImGui::Image(l.tex->GetTexRef(), ImVec2(icon, icon));
            ImGui::PopStyleVar();
            dl->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), gold, 3.0f * s, 0, 2.0f * s);
        } else {
            DrawTrophyIcon(dl, ImVec2(p.x + 52.0f * s, p.y + (h - 8.0f * s) * 0.5f), 28.0f * s, alpha);
        }
        const float frac = std::clamp(l.left / l.seconds, 0.0f, 1.0f); // time left
        dl->AddRectFilled(ImVec2(p.x + 14.0f * s, p.y + h - 8.0f * s),
                          ImVec2(p.x + 14.0f * s + (w - 28.0f * s) * frac, p.y + h - 5.0f * s), goldSoft, 1.5f * s);
        const float top = std::max(8.0f * s, (h - 8.0f * s - block) * 0.5f);
        ImGui::PushTextWrapPos(w - 16.0f * s);
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SetCursorPos(ImVec2(text_x, top));
        ImGui::TextColored(ImVec4(0.96f, 0.74f, 0.20f, alpha), "%s",
                           l.notice.empty() ? trophy_labels.notice.c_str() : l.notice.c_str());
        ImGui::SetCursorPos(ImVec2(text_x, top + fs * 1.15f));
        ImGui::SetWindowFontScale(kNameScale);
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, alpha), "%s", l.text.c_str());
        ImGui::SetWindowFontScale(1.0f);
        if (detail_h > 0.0f) {
            ImGui::SetCursorPos(ImVec2(text_x, top + fs * 1.15f + name_h + 4.0f * s));
            ImGui::TextColored(ImVec4(0.80f, 0.83f, 0.90f, alpha), "%s", l.detail.c_str());
        }
        ImGui::PopTextWrapPos();
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        y += h + gap;
    }
}

bool TrophyUnlocked(int id) {
    return trophy_flags && id >= 0 && id < 128 && ((trophy_flags[id / 32] >> (id % 32)) & 1u);
}

void SetTrophyPage(int page) {
    trophy_page = page;
    trophy_focus = page == 1;
    ImGui::GetIO().MouseDrawCursor = page == 1 || menu_open;
}

// The grade filter's order: every grade, then platinum, gold, silver and bronze.
constexpr SpartanToast::Grade kGradeFilters[] = {SpartanToast::Grade::Unknown, SpartanToast::Grade::Platinum,
                                                 SpartanToast::Grade::Gold, SpartanToast::Grade::Silver,
                                                 SpartanToast::Grade::Bronze};

void NextGradeFilter() {
    int at = 0;
    for (int i = 0; i < int(std::size(kGradeFilters)); ++i) {
        if (int(kGradeFilters[i]) == trophy_grade) {
            at = i;
        }
    }
    trophy_grade = int(kGradeFilters[(at + 1) % int(std::size(kGradeFilters))]);
    trophy_scroll = 0.0f;
}

// A small trophy cup (bowl, handles, stem, base) of height `h` centred on `c`: the grade's mark.
void SmallCup(ImDrawList* dl, ImVec2 c, float h, ImU32 ink) {
    const float x = c.x, y = c.y, u = h;
    const ImVec2 bowl[] = {{x - .34f * u, y - .42f * u}, {x + .34f * u, y - .42f * u}, {x + .24f * u, y + .02f * u},
                           {x, y + .12f * u}, {x - .24f * u, y + .02f * u}};
    dl->AddConvexPolyFilled(bowl, 5, ink);
    const float w = std::max(1.0f, .08f * u);
    dl->AddLine({x - .32f * u, y - .32f * u}, {x - .48f * u, y - .32f * u}, ink, w);
    dl->AddLine({x - .48f * u, y - .32f * u}, {x - .36f * u, y - .08f * u}, ink, w);
    dl->AddLine({x + .32f * u, y - .32f * u}, {x + .48f * u, y - .32f * u}, ink, w);
    dl->AddLine({x + .48f * u, y - .32f * u}, {x + .36f * u, y - .08f * u}, ink, w);
    dl->AddRectFilled({x - .06f * u, y + .08f * u}, {x + .06f * u, y + .32f * u}, ink);
    dl->AddRectFilled({x - .26f * u, y + .30f * u}, {x + .26f * u, y + .42f * u}, ink, .04f * u);
}

void SetTrophyView(bool open) {
    trophy_view = open;
    trophy_scroll = 0.0f;
    trophy_filter = 0;
    trophy_grade = 0;
    SetTrophyPage(0);
}

// imgui_mutex held, before NewFrame: the icons of the list become textures (once).
void UpdateTrophyTextures() {
    for (TrophyRow& row : trophy_rows) {
        if (row.tex || row.image.rgba.empty()) {
            continue;
        }
        ImTextureData* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, row.image.width, row.image.height);
        std::memcpy(tex->GetPixels(), row.image.rgba.data(), row.image.rgba.size());
        ImGui::RegisterUserTexture(tex);
        row.tex = tex;
        row.image = {};
    }
}

constexpr float kTrophyRow = 80.0f, kTrophyGap = 6.0f; // layout units (x base_scale)

// The list takes the keys and buttons that scroll, filter and close; the rest of the input stays
// with the game (held neutral by CapturesInput).
bool HandleTrophyEvent(const SDL_Event& event) {
    const float step = (kTrophyRow + kTrophyGap) * base_scale;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        if (key == SDLK_UP || key == SDLK_W) {
            trophy_scroll -= step;
        } else if (key == SDLK_DOWN || key == SDLK_S) {
            trophy_scroll += step;
        } else if (key == SDLK_PAGEUP) {
            trophy_scroll -= 4.0f * step;
        } else if (key == SDLK_PAGEDOWN) {
            trophy_scroll += 4.0f * step;
        } else if (key == SDLK_HOME) {
            trophy_scroll = 0.0f;
        } else if (key == SDLK_END) {
            trophy_scroll = 1.0e6f; // clamped by the window
        } else if (key == SDLK_LEFT || key == SDLK_A || key == SDLK_RIGHT || key == SDLK_D) {
            trophy_filter = (trophy_filter + (key == SDLK_LEFT || key == SDLK_A ? 2 : 1)) % 3;
            trophy_scroll = 0.0f;
        } else if (key == SDLK_G) {
            NextGradeFilter();
        } else if (key == SDLK_TAB) {
            trophy_order = (trophy_order + 1) % 3;
            trophy_scroll = 0.0f;
        } else if (!event.key.repeat && (key == SDLK_Q || key == SDLK_E)) {
            SetTrophyPage(1);
        } else if (!event.key.repeat && (key == SDLK_F8 || key == SDLK_ESCAPE || key == SDLK_BACKSPACE ||
                                         key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_F1)) {
            SetTrophyView(false);
        }
        return true;
    }
    case SDL_EVENT_KEY_UP:
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        trophy_scroll -= event.wheel.y * step;
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
            if (down && r2_down) {
                SetTrophyView(false);
            }
        } else if (down) {
            if (button == SDL_GAMEPAD_BUTTON_DPAD_UP) {
                trophy_scroll -= step;
            } else if (button == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                trophy_scroll += step;
            } else if (button == SDL_GAMEPAD_BUTTON_DPAD_LEFT || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                trophy_filter = (trophy_filter + (button == SDL_GAMEPAD_BUTTON_DPAD_LEFT ? 2 : 1)) % 3;
                trophy_scroll = 0.0f;
            } else if (button == SDL_GAMEPAD_BUTTON_WEST) {
                NextGradeFilter();
            } else if (button == SDL_GAMEPAD_BUTTON_NORTH) {
                trophy_order = (trophy_order + 1) % 3;
                trophy_scroll = 0.0f;
            } else if (button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                SetTrophyPage(1);
            } else if (button == SDL_GAMEPAD_BUTTON_EAST || button == SDL_GAMEPAD_BUTTON_SOUTH) {
                SetTrophyView(false);
            }
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !r2_down && r3_down) {
                r2_down = true;
                SetTrophyView(false);
                return true;
            }
            r2_down = down;
        } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            l2_down = event.gaxis.value > 16000;
        }
        return false;
    default:
        return false;
    }
}

// The options page: switching back to the list and closing the window are handled here; the rest
// goes to ImGui as in the menu (false).
bool HandleTrophyOptionsEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        if (event.key.repeat) {
            return false;
        }
        if (key == SDLK_Q || key == SDLK_E) {
            SetTrophyPage(0);
            return true;
        }
        if (key == SDLK_F8 || key == SDLK_ESCAPE || key == SDLK_F1) {
            SetTrophyView(false);
            return true;
        }
        return false;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
            if (down && r2_down) {
                SetTrophyView(false);
            }
            return true;
        }
        if (button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
            if (down) {
                SetTrophyPage(0);
            }
            return true;
        }
        return false;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !r2_down && r3_down) {
                SetTrophyView(false);
            }
            r2_down = down;
        } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            l2_down = event.gaxis.value > 16000;
        }
        return true;
    default:
        return false;
    }
}

std::string TrophyCounter(int have, int total) {
    std::string text = trophy_labels.counter;
    for (const int value : {have, total}) {
        const size_t at = text.find("{}");
        if (at == std::string::npos) {
            break;
        }
        text.replace(at, 2, std::to_string(value));
    }
    return text;
}

// The trophy window, centered over the game, in two pages: the list (icon, name, description, state
// and how many players earned each trophy, in the chosen order) and the notification options.
void TrophyView() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float s = base_scale;
    const ImVec2 size(std::min(780.0f * s, viewport->WorkSize.x - 40.0f * s),
                      std::min(660.0f * s, viewport->WorkSize.y - 60.0f * s));
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    if (trophy_focus) {
        ImGui::SetNextWindowFocus();
        trophy_focus = false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(Ink::Bg.x, Ink::Bg.y, Ink::Bg.z, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, Ink::Line);
    // The list takes its keys itself (HandleTrophyEvent); the options page is driven like the menu.
    ImGui::Begin("##trophy_list", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing |
                     (trophy_page == 0 ? ImGuiWindowFlags_NoNav : 0));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetWindowPos();
    ImGui::SetWindowFontScale(1.0f);
    const float fs = ImGui::GetFontSize();
    // The menu's colours (Ink): gold marks what is unlocked, red what is chosen.
    const ImVec4 gold = Ink::Gold, white = Ink::Text, muted = Ink::Muted;
    auto color = [](const ImVec4& c, float a = 1.0f) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * a));
    };

    int have = 0;
    int grade_have[5] = {}, grade_total[5] = {}; // by SpartanToast::Grade
    std::vector<const TrophyRow*> shown;
    for (const TrophyRow& row : trophy_rows) {
        const bool got = TrophyUnlocked(row.id);
        have += got ? 1 : 0;
        grade_have[int(row.grade)] += got ? 1 : 0;
        ++grade_total[int(row.grade)];
        const bool state = trophy_filter == 0 || (trophy_filter == 1 && got) || (trophy_filter == 2 && !got);
        if (state && (trophy_grade == 0 || int(row.grade) == trophy_grade)) {
            shown.push_back(&row);
        }
    }
    // Most earned or rarest first; trophies without a number keep the list's order, after the others.
    std::stable_sort(shown.begin(), shown.end(), [](const TrophyRow* a, const TrophyRow* b) {
        return SpartanTrophyRarity::Before(a->earned, b->earned, trophy_order);
    });

    // header: the two pages in the title face (the open one underlined in red), the counter, then the
    // filter and the order
    if (title_font) ImGui::PushFont(title_font, kTitleSize * 0.85f);
    const float title_h = ImGui::GetFontSize();
    if (title_font) ImGui::PopFont();
    const bool list = trophy_page == 0;
    const float grades_h = list ? fs + 12.0f * s : 0.0f; // the grade filter's line
    const float header_h = 16.0f * s + title_h + 10.0f * s + fs + 16.0f * s + grades_h;
    const float footer_h = (list ? 2.0f : 1.0f) * (fs + 4.0f * s) + 18.0f * s;
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + header_h), color(Ink::Panel), 12.0f * s, ImDrawFlags_RoundCornersTop);
    dl->AddRectFilledMultiColor(ImVec2(p.x, p.y + header_h - 2.0f * s), ImVec2(p.x + size.x * 0.6f, p.y + header_h),
                                color(Ink::AccentHi), color(Ink::Accent), color(Ink::Accent), color(Ink::AccentHi));
    dl->AddRectFilledMultiColor(ImVec2(p.x + size.x * 0.6f, p.y + header_h - 2.0f * s), ImVec2(p.x + size.x, p.y + header_h),
                                color(Ink::Accent), color(Ink::Accent, 0.0f), color(Ink::Accent, 0.0f), color(Ink::Accent));
    if (title_font) ImGui::PushFont(title_font, kTitleSize * 0.85f);
    else ImGui::SetWindowFontScale(1.5f);
    const std::string* pages[2] = {&trophy_labels.heading, &trophy_labels.notifications};
    float px = 24.0f * s;
    for (int i = 0; i < 2; i++) {
        const float w = ImGui::CalcTextSize(pages[i]->c_str()).x;
        ImGui::SetCursorPos(ImVec2(px, 16.0f * s));
        ImGui::TextColored(i == trophy_page ? white : muted, "%s", pages[i]->c_str());
        if (i == trophy_page) {
            dl->AddRectFilled(ImVec2(p.x + px, p.y + 16.0f * s + title_h + 1.0f * s),
                              ImVec2(p.x + px + w, p.y + 16.0f * s + title_h + 4.0f * s), color(Ink::AccentHi), 1.5f * s);
        }
        px += w + 34.0f * s;
    }
    if (title_font) ImGui::PopFont();
    else ImGui::SetWindowFontScale(1.0f);
    const std::string counter = TrophyCounter(have, int(trophy_rows.size()));
    ImGui::SetCursorPos(ImVec2(size.x - 24.0f * s - ImGui::CalcTextSize(counter.c_str()).x, 16.0f * s + (title_h - fs) * 0.5f));
    ImGui::TextColored(white, "%s", counter.c_str());
    const float fy = 16.0f * s + title_h + 10.0f * s;
    if (list) {
        const std::string* filters[3] = {&trophy_labels.all, &trophy_labels.only_unlocked, &trophy_labels.only_locked};
        float fx = 24.0f * s;
        for (int i = 0; i < 3; i++) {
            const float w = ImGui::CalcTextSize(filters[i]->c_str()).x;
            ImGui::SetCursorPos(ImVec2(fx, fy));
            ImGui::TextColored(i == trophy_filter ? white : muted, "%s", filters[i]->c_str());
            if (i == trophy_filter) {
                dl->AddRectFilled(ImVec2(p.x + fx, p.y + fy + fs + 3.0f * s), ImVec2(p.x + fx + w, p.y + fy + fs + 5.0f * s),
                                  color(Ink::AccentHi), 1.0f * s);
            }
            fx += w + 28.0f * s;
        }
        const std::string& order = trophy_order == SpartanTrophyRarity::MostEarned ? trophy_labels.order_common
                                   : trophy_order == SpartanTrophyRarity::Rarest   ? trophy_labels.order_rare
                                                                                   : trophy_labels.order_list;
        ImGui::SetCursorPos(ImVec2(size.x - 24.0f * s - ImGui::CalcTextSize(order.c_str()).x, fy));
        ImGui::TextColored(gold, "%s", order.c_str());
        // The grades: every one, then each with its cup and how many of them are unlocked.
        float gx = 24.0f * s;
        const float gy = fy + fs + 12.0f * s;
        for (const SpartanToast::Grade grade : kGradeFilters) {
            const bool chosen = int(grade) == trophy_grade;
            const bool every = grade == SpartanToast::Grade::Unknown;
            static const char* const names[] = {"All grades", "Bronze", "Silver", "Gold", "Platinum"};
            char text[96];
            if (every) {
                std::snprintf(text, sizeof(text), "%s", Tr(names[0]));
            } else {
                std::snprintf(text, sizeof(text), "%s %d/%d", Tr(names[int(grade)]), grade_have[int(grade)],
                              grade_total[int(grade)]);
            }
            const float cup = every ? 0.0f : fs * 0.95f;
            const float w = cup + (every ? 0.0f : 5.0f * s) + ImGui::CalcTextSize(text).x;
            if (!every) {
                SmallCup(dl, ImVec2(p.x + gx + cup * 0.5f, p.y + gy + fs * 0.5f), cup, color(Ink::Grade(grade), chosen ? 1.0f : 0.8f));
            }
            ImGui::SetCursorPos(ImVec2(gx + cup + (every ? 0.0f : 5.0f * s), gy));
            ImGui::TextColored(chosen ? white : muted, "%s", text);
            if (chosen) {
                dl->AddRectFilled(ImVec2(p.x + gx, p.y + gy + fs + 3.0f * s), ImVec2(p.x + gx + w, p.y + gy + fs + 5.0f * s),
                                  color(Ink::AccentHi), 1.0f * s);
            }
            gx += w + 22.0f * s;
        }
    }

    const ImVec2 list_min(p.x, p.y + header_h), list_max(p.x + size.x, p.y + size.y - footer_h);
    if (!list) {
        ImGui::SetCursorPos(ImVec2(24.0f * s, header_h + 12.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f * s, 4.0f * s));
        if (ImGui::BeginChild("##trophy_notifications", ImVec2(size.x - 48.0f * s, list_max.y - list_min.y - 18.0f * s),
                              ImGuiChildFlags_AlwaysUseWindowPadding)) {
            NotificationsPage();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    } else {
        // list, drawn by hand so it scrolls by pixels
        const float step = (kTrophyRow + kTrophyGap) * s;
        const float content_h = float(shown.size()) * step + 12.0f * s;
        const float max_scroll = std::max(0.0f, content_h - (list_max.y - list_min.y));
        trophy_scroll = std::clamp(trophy_scroll, 0.0f, max_scroll);
        // The right column: the state, then the rarity tier and the share of players.
        auto earned_text = [&](float percent) {
            char number[16];
            std::snprintf(number, sizeof(number), "%.1f", percent);
            std::string text = trophy_labels.rarity;
            const size_t at = text.find("{}");
            return at == std::string::npos ? text : text.replace(at, 2, number);
        };
        const std::string* tiers[4] = {&trophy_labels.common, &trophy_labels.rare, &trophy_labels.very_rare,
                                       &trophy_labels.ultra_rare};
        static const ImVec4 tier_inks[4] = {ImVec4(0.72f, 0.75f, 0.80f, 1.0f), ImVec4(0.95f, 0.78f, 0.38f, 1.0f),
                                            ImVec4(0.82f, 0.58f, 0.96f, 1.0f), ImVec4(0.42f, 0.80f, 1.0f, 1.0f)};
        float status_w = std::max(ImGui::CalcTextSize(trophy_labels.unlocked.c_str()).x,
                                  ImGui::CalcTextSize(trophy_labels.locked.c_str()).x);
        for (const TrophyRow* row : shown) {
            if (row->earned >= 0.0f) {
                status_w = std::max({status_w, ImGui::CalcTextSize(earned_text(row->earned).c_str()).x,
                                     ImGui::CalcTextSize(tiers[SpartanTrophyRarity::Tier(row->earned)]->c_str()).x});
            }
        }
        ImGui::PushClipRect(list_min, list_max, true);
        for (size_t k = 0; k < shown.size(); k++) {
            const TrophyRow& row = *shown[k];
            const float row_h = kTrophyRow * s;
            const float y = list_min.y + 8.0f * s + float(k) * step - trophy_scroll;
            if (y + row_h < list_min.y || y > list_max.y) {
                continue;
            }
            const bool got = TrophyUnlocked(row.id);
            const ImVec2 a(p.x + 16.0f * s, y), b(p.x + size.x - 16.0f * s - (max_scroll > 0.0f ? 8.0f * s : 0.0f), y + row_h);
            // Unlocked: framed in the grade's colour (the launcher's); the platinum also glows, its frame
            // shades from white to blue and a soft light crosses it now and then. Locked: plain.
            const ImVec4 grade_ink = Ink::Grade(row.grade);
            const bool platinum = got && row.grade == SpartanToast::Grade::Platinum;
            if (platinum) {
                for (int ring = 3; ring >= 1; --ring) {
                    const float e = float(ring) * 2.5f * s;
                    dl->AddRect(ImVec2(a.x - e, a.y - e), ImVec2(b.x + e, b.y + e), color(grade_ink, 0.10f / float(ring)),
                                8.0f * s + e, 0, 2.5f * s);
                }
            }
            dl->AddRectFilled(a, b, color(got ? Ink::Card : Ink::Panel), 8.0f * s);
            if (platinum) {
                const int first = dl->VtxBuffer.Size;
                dl->AddRectFilled(a, b, color(grade_ink, 0.10f), 8.0f * s);
                ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, first, dl->VtxBuffer.Size, a, b,
                                                              color(grade_ink, 1.0f), color(Ink::Card, 1.0f));
                // a soft light crossing the row every few seconds
                const float t = std::fmod(float(ImGui::GetTime()), 4.5f) / 1.2f;
                if (t < 1.0f) {
                    const float band = (b.x - a.x) * 0.22f, x = a.x - band + (b.x - a.x + 2.0f * band) * t;
                    dl->PushClipRect(a, b, true);
                    dl->AddRectFilledMultiColor(ImVec2(x - band * 0.5f, a.y), ImVec2(x, b.y), color(grade_ink, 0.0f),
                                                color(grade_ink, 0.12f), color(grade_ink, 0.12f), color(grade_ink, 0.0f));
                    dl->AddRectFilledMultiColor(ImVec2(x, a.y), ImVec2(x + band * 0.5f, b.y), color(grade_ink, 0.12f),
                                                color(grade_ink, 0.0f), color(grade_ink, 0.0f), color(grade_ink, 0.12f));
                    dl->PopClipRect();
                }
                const int border = dl->VtxBuffer.Size;
                dl->AddRect(a, b, color(grade_ink), 8.0f * s, 0, 2.0f * s);
                ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, border, dl->VtxBuffer.Size, a, b,
                                                              color(Ink::Rgb(0xf4, 0xfa, 0xff)), color(grade_ink));
            } else {
                dl->AddRect(a, b, color(got ? ImVec4(grade_ink.x, grade_ink.y, grade_ink.z, 0.85f) : Ink::Line), 8.0f * s, 0,
                            1.5f * s);
            }
            ImGui::PushClipRect(a, b, true);
            const float icon = 56.0f * s;
            const ImVec2 ip(a.x + 12.0f * s, a.y + (row_h - icon) * 0.5f);
            ImGui::SetCursorScreenPos(ip);
            if (row.tex) {
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, got ? 1.0f : 0.35f);
                ImGui::Image(row.tex->GetTexRef(), ImVec2(icon, icon));
                ImGui::PopStyleVar();
            } else {
                ImGui::Dummy(ImVec2(icon, icon));
            }
            dl->AddRect(ip, ImVec2(ip.x + icon, ip.y + icon), color(grade_ink, got ? 1.0f : 0.35f), 3.0f * s, 0, 1.5f * s);
            const float tx = ip.x + icon + 14.0f * s;
            const float status_x = b.x - 16.0f * s - status_w;
            ImGui::SetWindowFontScale(1.15f);
            // the grade's cup, then the name
            const float cup = fs * 1.05f;
            SmallCup(dl, ImVec2(tx + cup * 0.5f, a.y + 9.0f * s + fs * 0.6f), cup, color(grade_ink, got ? 1.0f : 0.55f));
            ImGui::SetCursorScreenPos(ImVec2(tx + cup + 7.0f * s, a.y + 9.0f * s));
            ImGui::PushTextWrapPos(status_x - 12.0f * s - p.x);
            ImGui::TextColored(got ? white : muted, "%s", row.name.c_str());
            ImGui::PopTextWrapPos();
            ImGui::SetWindowFontScale(1.0f);
            if (!row.detail.empty()) {
                ImGui::SetCursorScreenPos(ImVec2(tx, a.y + 9.0f * s + fs * 1.15f + 4.0f * s));
                ImGui::PushTextWrapPos(status_x - 12.0f * s - p.x);
                ImGui::TextColored(got ? Ink::Rgb(0xcf, 0xc6, 0xbc) : ImVec4(muted.x, muted.y, muted.z, 0.85f), "%s",
                                   row.detail.c_str());
                ImGui::PopTextWrapPos();
            }
            const std::string& state = got ? trophy_labels.unlocked : trophy_labels.locked;
            if (row.earned < 0.0f) {
                ImGui::SetCursorScreenPos(ImVec2(status_x, a.y + (row_h - fs) * 0.5f));
                ImGui::TextColored(got ? grade_ink : muted, "%s", state.c_str());
            } else {
                const float line = fs + 3.0f * s, top = a.y + (row_h - 3.0f * line + 3.0f * s) * 0.5f;
                ImGui::SetCursorScreenPos(ImVec2(status_x, top));
                ImGui::TextColored(got ? grade_ink : muted, "%s", state.c_str());
                const int tier = SpartanTrophyRarity::Tier(row.earned);
                ImGui::SetCursorScreenPos(ImVec2(status_x, top + line));
                ImGui::TextColored(tier_inks[tier], "%s", tiers[tier]->c_str());
                ImGui::SetCursorScreenPos(ImVec2(status_x, top + 2.0f * line));
                ImGui::TextColored(muted, "%s", earned_text(row.earned).c_str());
            }
            ImGui::PopClipRect();
        }
        ImGui::PopClipRect();
        if (max_scroll > 0.0f) { // scroll bar
            const float track = list_max.y - list_min.y - 16.0f * s;
            const float thumb = std::max(24.0f * s, track * (list_max.y - list_min.y) / content_h);
            const float top = list_min.y + 8.0f * s + (track - thumb) * (trophy_scroll / max_scroll);
            dl->AddRectFilled(ImVec2(p.x + size.x - 14.0f * s, top), ImVec2(p.x + size.x - 8.0f * s, top + thumb),
                              color(Ink::Raised), 3.0f * s);
        }
    }
    // footer: the keys
    const std::string order_keys = trophy_labels.hint_order + "   " + Tr("Square/G: grade");
    const std::string* hints[2] = {list ? &trophy_labels.hint : &trophy_labels.hint_notifications, &order_keys};
    for (int i = 0; i < (list ? 2 : 1); i++) {
        const float hint_w = ImGui::CalcTextSize(hints[i]->c_str()).x;
        ImGui::SetCursorPos(ImVec2(std::max(12.0f * s, (size.x - hint_w) * 0.5f),
                                   size.y - footer_h + 9.0f * s + float(i) * (fs + 4.0f * s)));
        ImGui::TextColored(muted, "%s", hints[i]->c_str());
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

s64 NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool NoticeActive() {
    return notice_until.load(std::memory_order_relaxed) > NowMs();
}

// Lower-right notes stack upward from `bottom`: the screenshot notice, then the shader notes.
template <typename Body>
void CornerNote(const char* id, float& bottom, float alpha, Body&& body) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, bottom),
                            ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(alpha);
    ImGui::Begin(id, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    body();
    bottom -= ImGui::GetWindowHeight() + pad / 2;
    ImGui::End();
}

void Notice(float& bottom) {
    std::string text;
    {
        std::scoped_lock lock{notice_mutex};
        text = notice_text;
    }
    CornerNote("##notice", bottom, 0.6f, [&] { UiText(text.c_str()); });
}

// Launcher: "Shader notes in the corner" (SPARTAN_SHADER_NOTES), off by default.
const bool shader_notes = [] {
    const char* env = std::getenv("SPARTAN_SHADER_NOTES");
    return env && *env != '0';
}();

bool PrefetchActive() {
    const u32 total = prefetch_total;
    return shader_notes && total && (prefetch_done < total || prefetch_until > NowMs());
}

void ShaderPrefetch(float& bottom) {
    const u32 done = prefetch_done, total = std::max(prefetch_total.load(), 1u);
    CornerNote("##shader_prefetch", bottom, 0.35f, [&] {
        if (done >= total) {
            ImGui::TextDisabled("Shader cache ready (%u)", total);
            return;
        }
        ImGui::TextDisabled("Reading shader cache %u%% (%u/%u)", u32(u64(done) * 100 / total), done,
                            total);
        ImGui::ProgressBar(float(done) / float(total),
                           ImVec2(ImGui::GetContentRegionAvail().x, 4.0f * base_scale), "");
    });
}

bool CompileNoteActive() {
    return shader_notes && (compile_pending || compile_until > NowMs());
}

void ShaderCompiles(float& bottom) {
    const u32 pending = compile_pending, count = compile_count;
    CornerNote("##shader_compiles", bottom, 0.35f, [&] {
        if (pending) {
            ImGui::TextDisabled("Compiling shaders (%u left)", pending);
        } else {
            ImGui::TextDisabled("Compiled %u new shader%s", count, count == 1 ? "" : "s");
        }
    });
}

} // namespace

void ShowNotice(const std::string& text, int milliseconds) {
    {
        std::scoped_lock lock{notice_mutex};
        notice_text = text;
    }
    notice_until.store(NowMs() + milliseconds, std::memory_order_relaxed);
}

void StepEngineFps(int direction) {
    const int fps = SpartanSettings::StepEngineFps(direction);
    ShowNotice(fps ? std::string(Tr("Engine frame rate: ")) + std::to_string(fps) + Tr(" FPS")
                   : std::string(Tr("Engine frame rate: 60 FPS only (no frame rate patch for this game build)")));
}

// The ImGui context's options, style, fonts and language (Init; also tools/overlay_preview.cpp).
// The installed font for Japanese or Korean (the preparation screen and the menu), merged into the menu
// font like Chinese's. No font is bundled. False when none is installed: the text stays in English.
bool ConfigureLoadingFont(ImFontAtlas* atlas, SpartanUi::LoadingLanguage language) {
    const bool japanese = language == SpartanUi::LoadingLanguage::Japanese;
    std::vector<SpartanUi::ChineseFontFile> candidates;
#ifdef _WIN32
    wchar_t directory[MAX_PATH]{};
    const UINT size = GetWindowsDirectoryW(directory, MAX_PATH);
    if (size && size < MAX_PATH) {
        const auto fonts = std::filesystem::path(directory) / L"Fonts";
        for (const wchar_t* name : japanese ? std::initializer_list<const wchar_t*>{L"YuGothM.ttc", L"meiryo.ttc",
                                                                                     L"msgothic.ttc"}
                                            : std::initializer_list<const wchar_t*>{L"malgun.ttf", L"gulim.ttc"}) {
            candidates.push_back({fonts / name, 0});
        }
    }
#else
    // Noto's CJK collection orders Japanese, Korean, Simplified Chinese, Traditional, HK.
    for (const char* name : {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
                             "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                             "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc"}) {
        candidates.push_back({name, japanese ? 0 : 1});
    }
    candidates.push_back({japanese ? "/usr/share/fonts/opentype/noto/NotoSansCJKjp-Regular.otf"
                                   : "/usr/share/fonts/opentype/noto/NotoSansCJKkr-Regular.otf",
                          0});
#endif
    for (const auto& file : candidates) {
        if (!SpartanUi::UsableFont(file.path)) {
            continue;
        }
        static ImVector<ImWchar> both[2]; // alive until the atlas is built, one per language
        ImVector<ImWchar>& ranges = both[japanese ? 0 : 1];
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(atlas->GetGlyphRangesDefault());
        for (const auto& [english, translated] :
             japanese ? std::span(SpartanUi::LoadingJapanese) : std::span(SpartanUi::LoadingKorean)) {
            builder.AddText(translated);
        }
        for (const auto& [english, translated] :
             japanese ? std::span(SpartanUi::JapaneseText) : std::span(SpartanUi::KoreanText)) {
            builder.AddText(translated);
        }
        builder.AddText(japanese ? "日本語" : "한국어");
        builder.BuildRanges(&ranges);
        ImFontConfig config;
        config.MergeMode = true;
        config.FontNo = file.index;
        const auto utf8 = file.path.u8string();
        if (atlas->AddFontFromFileTTF(reinterpret_cast<const char*>(utf8.c_str()), 18.0f, &config, ranges.Data)) {
            return true;
        }
    }
    return false;
}

void ConfigureContext() {
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "spartanport";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 10.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 5.0f;
    style.GrabRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.WindowPadding = ImVec2(20.0f, 16.0f);
    style.FramePadding = ImVec2(10.0f, 5.0f);
    style.ItemSpacing = ImVec2(10.0f, 7.0f);
    style.ScrollbarSize = 10.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(12.0f, 4.0f);
    // The launcher's colours (Ink): warm blacks, cream text, the red of the launcher's buttons.
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = Ink::Text;
    c[ImGuiCol_TextDisabled] = Ink::Muted;
    c[ImGuiCol_WindowBg] = ImVec4(Ink::Bg.x, Ink::Bg.y, Ink::Bg.z, 0.97f);
    c[ImGuiCol_ChildBg] = ImVec4(Ink::Panel.x, Ink::Panel.y, Ink::Panel.z, 0.9f);
    c[ImGuiCol_PopupBg] = Ink::Panel;
    c[ImGuiCol_Border] = Ink::Line;
    c[ImGuiCol_FrameBg] = Ink::Card;
    c[ImGuiCol_FrameBgHovered] = Ink::Line;
    c[ImGuiCol_FrameBgActive] = Ink::Raised;
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = Ink::Panel;
    c[ImGuiCol_CheckMark] = Ink::Rgb(0xf4, 0xec, 0xe0); // the launcher's check: light on red
    c[ImGuiCol_CheckboxSelectedBg] = Ink::AccentHi;
    c[ImGuiCol_TextLink] = Ink::Gold;
    c[ImGuiCol_SliderGrab] = Ink::Accent;
    c[ImGuiCol_SliderGrabActive] = Ink::AccentHi;
    c[ImGuiCol_Button] = Ink::Line;
    c[ImGuiCol_ButtonHovered] = Ink::Accent;
    c[ImGuiCol_ButtonActive] = Ink::AccentHi;
    c[ImGuiCol_Header] = Ink::AccentDeep;
    c[ImGuiCol_HeaderHovered] = ImVec4(Ink::Accent.x, Ink::Accent.y, Ink::Accent.z, 0.55f);
    c[ImGuiCol_HeaderActive] = Ink::Accent;
    c[ImGuiCol_Separator] = c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = Ink::Line;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = Ink::Line;
    c[ImGuiCol_ScrollbarGrabHovered] = Ink::Raised;
    c[ImGuiCol_ScrollbarGrabActive] = Ink::Accent;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = Ink::Line;
    c[ImGuiCol_ResizeGripActive] = Ink::Accent;
    c[ImGuiCol_Tab] = c[ImGuiCol_TabHovered] = c[ImGuiCol_TabSelected] = Ink::Card;
    c[ImGuiCol_TabSelectedOverline] = Ink::AccentHi;
    c[ImGuiCol_TableBorderLight] = c[ImGuiCol_TableBorderStrong] = Ink::Line;
    c[ImGuiCol_NavCursor] = Ink::AccentHi;
    c[ImGuiCol_TextSelectedBg] = ImVec4(Ink::Accent.x, Ink::Accent.y, Ink::Accent.z, 0.45f);

    // The launcher's text face first, DejaVu Sans merged in for what it lacks (or alone without it).
    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    const auto launcher_font = SpartanUi::FindLauncherFont().u8string();
    font_config.MergeMode = !launcher_font.empty() &&
                            io.Fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(launcher_font.c_str()), 18.0f);
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(spartanport_font_ttf),
                                   int(spartanport_font_ttf_end - spartanport_font_ttf), 18.0f, &font_config);
    const char* ui_language = std::getenv("SPARTAN_UI_LANGUAGE");
    // The language chosen in the game, else the launcher's.
    const int chosen = SpartanSettings::Get().ui_language;
    const int wanted = chosen >= 0 ? chosen : SpartanUi::FindLanguage(ui_language ? ui_language : "");
    const std::string_view wanted_code = SpartanUi::Languages[wanted].code;
    if (!SpartanUi::ConfigureChineseFont(io.Fonts, wanted_code, SpartanUi::FindChineseFont()) &&
        SpartanUi::WantsChinese(wanted_code)) {
        std::printf("Overlay: no usable system CJK font; keeping English menu text\n");
    }
    // Japanese and Korean whenever installed, so the language list offers them and switches at once.
    SpartanUi::japanese_font = ConfigureLoadingFont(io.Fonts, SpartanUi::LoadingLanguage::Japanese);
    SpartanUi::korean_font = ConfigureLoadingFont(io.Fonts, SpartanUi::LoadingLanguage::Korean);
    const auto menu_font = SpartanUi::LoadingLanguageFor(wanted_code);
    if ((menu_font == SpartanUi::LoadingLanguage::Japanese && !SpartanUi::japanese_font) ||
        (menu_font == SpartanUi::LoadingLanguage::Korean && !SpartanUi::korean_font)) {
        std::printf("Overlay: no usable system CJK font; keeping English menu text\n");
    }
    SpartanUi::SetLanguage(wanted);
    // The preparation screen follows the launcher language, also where the menu has no table for it.
    // A Japanese or Korean menu already holds the screen's texts and font.
    auto loading_language = chosen >= 0 || SpartanUi::cjk ? SpartanUi::LoadingLanguage::Menu
                                                          : SpartanUi::LoadingLanguageFor(ui_language ? ui_language : "");
    if ((loading_language == SpartanUi::LoadingLanguage::Japanese ||
         loading_language == SpartanUi::LoadingLanguage::Korean) &&
        !ConfigureLoadingFont(io.Fonts, loading_language)) {
        std::printf("Overlay: no usable system CJK font; keeping the loading screen in English\n");
        loading_language = SpartanUi::LoadingLanguage::Menu;
    }
    SpartanUi::loading_language = int(loading_language);
    if (!SpartanUi::cjk) {
        ImFontConfig title_config;
        title_config.FontDataOwnedByAtlas = false;
        title_font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(spartanport_title_ttf),
                                                    int(spartanport_title_ttf_end - spartanport_title_ttf), kTitleSize,
                                                    &title_config);
        if (title_font) { // what Cinzel lacks (Cyrillic, some accents) from DejaVu Sans
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.FontDataOwnedByAtlas = false;
            io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(spartanport_font_ttf),
                                           int(spartanport_font_ttf_end - spartanport_font_ttf), kTitleSize, &merge);
        }
    }
}

// Once: the launcher asked for the native renderer and the game's scenes come from the emulated one.
static void NoticeRefusedRenderer() {
    static bool told = false;
    if (told || !SpartanRenderer::Wanted() ||
        SpartanRenderer::state.load(std::memory_order_relaxed) != SpartanRenderer::State::Emulated) {
        return;
    }
    told = true;
    ShowNotice(std::string(Tr("Emulated renderer in use, not the native one")) + ": " + Tr(SpartanRenderer::Refusal()),
               10000);
}

// The trophy notifications' fonts, pictures and sounds, once the context has its renderer.
void StartNotifications() {
    SpartanToast::Start(ImGui::GetIO().Fonts, &TrophyIcon, &TrophyEntry);
    ApplyLanguage(SpartanUi::language);
}

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count, float hdr10_white_nits) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    SpartanSystemInfo::Collect(instance, hdr10_white_nits > 0.0f, UpscalerLabel(SpartanSettings::Get().upscaler));
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    ConfigureContext();

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    // Font atlas plus the save list pictures (up to 2 * SpartanSaveList::Keep + 1 and the large one, and up
    // to 40 until freed), the trophy icons (35) and the notifications' own pictures (a badge and up to 5
    // animations).
    info.DescriptorPoolSize = 160;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (hdr10_white_nits > 0.0f) {
        // ImGui draws SDR values; on the HDR10 swapchain they are encoded to PQ with white at the
        // paper white in use now (host_shaders/overlay_hdr.frag). The pipeline is built once, so a
        // later move of the HDR brightness slider leaves the menu at this value until a restart. The
        // backend keeps the pointer: the code is static (Init runs once).
        static std::vector<u32> code(std::begin(OVERLAY_HDR_FRAG), std::end(OVERLAY_HDR_FRAG));
        if (!Vulkan::SetSpecConstantDefault(code, 0, hdr10_white_nits)) {
            std::printf("Overlay: menu white not set, the menu stays at 200 nits\n");
        }
        info.CustomShaderFragCreateInfo = {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = code.size() * sizeof(u32),
            .pCode = code.data(),
        };
    }
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    overlay_instance = &instance;
    StartNotifications();
    initialized = true;
    std::printf("Overlay: menu ready (F1 or R3+L2)\n");
}

void UpdateTextInput(SDL_Window* window) {
    if (report_wanted.exchange(false)) {
        CopyReport();
    }
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

// imgui_mutex held. The backend frees a texture some frames after its last use.
void RetireChoiceTexture(ImTextureData*& tex) {
    if (tex) {
        tex->WantDestroyNextFrame = true;
        choice_retired.push_back(tex);
        tex = nullptr;
    }
}
void RetireChoiceTextures() {
    for (ImTextureData*& tex : choice_textures) {
        RetireChoiceTexture(tex);
    }
    RetireChoiceTexture(choice_large);
    choice_large_index = -1;
    ++choice_generation;
    choice_textures.clear();
    choice_pictures.clear();
    choice_retiring = !choice_retired.empty();
}

// imgui_mutex held, before NewFrame.
ImTextureData* ChoiceTexture(const SpartanPng::Image& image) {
    if (image.rgba.empty()) {
        return nullptr;
    }
    ImTextureData* tex = IM_NEW(ImTextureData)();
    tex->Create(ImTextureFormat_RGBA32, image.width, image.height);
    std::memcpy(tex->GetPixels(), image.rgba.data(), image.rgba.size());
    ImGui::RegisterUserTexture(tex);
    return tex;
}

template <typename T>
bool Reading(const std::future<T>& result) {
    return result.valid() && result.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
}

// imgui_mutex held, before NewFrame: reads the rows near the chosen one, frees the pictures far from it.
void UpdateChoiceRows() {
    using namespace SpartanSaveList;
    if (Reading(choice_rows_result)) return;
    if (choice_rows_result.valid()) {
        auto rows = choice_rows_result.get();
        if (choice_active && choice_row && choice_rows_generation == choice_generation) {
            for (ChoiceRowRead& row : rows) {
                choice_items[row.index] = std::move(row.text);
                choice_photos[row.index] = std::move(row.photo);
                if (!Kept(choice_index, row.index)) continue; // the player went on meanwhile
                choice_textures[row.index] = ChoiceTexture(row.picture);
                choice_loaded[row.index] = 1;
            }
        }
    }
    if (!choice_active || !choice_row) return;
    for (int i = 0; i < int(choice_loaded.size()); ++i) {
        if (choice_loaded[i] && !Kept(choice_index, i)) {
            RetireChoiceTexture(choice_textures[i]);
            choice_loaded[i] = 0;
        }
    }
    if (choice_retired.size() >= 40 - Batch) return; // the descriptor pool (Init): first those are freed
    std::vector<std::pair<int, std::string>> wanted;
    for (const int i : ToRead(choice_index, choice_loaded)) wanted.emplace_back(i, choice_names[i]);
    if (wanted.empty()) return;
    choice_rows_generation = choice_generation;
    choice_rows_result = std::async(std::launch::async, [wanted = std::move(wanted), describe = choice_row] {
        std::vector<ChoiceRowRead> rows;
        for (const auto& [index, name] : wanted) {
            char text[2700] = "", icon[720] = "", photo[720] = "";
            describe(name.c_str(), text, sizeof(text), icon, sizeof(icon), photo, sizeof(photo));
            ChoiceRowRead& row = rows.emplace_back(index, text, photo);
            if (icon[0] && !SpartanPng::LoadRgba(icon, row.picture)) {
                std::printf("Overlay: save list: no picture from %s\n", icon);
            }
        }
        return rows;
    });
}

// imgui_mutex held, before NewFrame: loads the chosen item's large picture.
void UpdateChoiceLarge() {
    if (Reading(choice_large_result)) return;
    if (choice_large_result.valid()) {
        const SpartanPng::Image image = choice_large_result.get();
        if (choice_active && choice_large_generation == choice_generation) {
            RetireChoiceTexture(choice_large);
            choice_large_index = choice_large_loading;
            choice_large = ChoiceTexture(image);
        }
    }
    const int wanted = ChoiceLargeWanted();
    if (!choice_active || choice_large_index == wanted || ChoiceWaiting(wanted)) return;
    SpartanPng::Image small;
    if (const ImTextureData* tex = wanted < int(choice_textures.size()) ? choice_textures[wanted] : nullptr;
        tex && tex->Pixels) {
        small.width = tex->Width;
        small.height = tex->Height;
        small.rgba.assign(tex->Pixels, tex->Pixels + tex->GetSizeInBytes());
    }
    const std::string path = !choice_preview_label.empty()          ? "*"
                             : wanted < int(choice_photos.size())   ? choice_photos[wanted]
                                                                    : "";
    choice_large_loading = wanted;
    choice_large_generation = choice_generation;
    choice_large_result = std::async(std::launch::async, [path, small = std::move(small)] {
        SpartanPng::Image image;
        if (path == "*") {
            const auto jpeg = SpartanSavePhoto::Current();
            SpartanPng::DecodeRgba(jpeg.data(), jpeg.size(), image);
        } else if (!path.empty()) {
            SpartanPng::LoadRgba(path.c_str(), image);
        }
        return image.rgba.empty() ? SpartanPng::Enlarge(small) : image;
    });
}

// imgui_mutex held, before NewFrame: new pictures become textures, destroyed ones are freed.
void UpdateChoiceTextures() {
    if (!choice_pictures.empty()) {
        choice_textures.assign(choice_pictures.size(), nullptr);
        for (size_t i = 0; i < choice_pictures.size(); ++i) {
            choice_textures[i] = ChoiceTexture(choice_pictures[i]);
        }
        choice_pictures.clear();
    }
    UpdateChoiceRows();
    UpdateChoiceLarge();
    std::erase_if(choice_retired, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    choice_retiring = !choice_retired.empty();
}

// The save list takes the keys and buttons that move and confirm; the rest stays with the game
// (held neutral by CapturesInput).
bool HandleChoiceEvent(const SDL_Event& event) {
    constexpr int kEnd = 1 << 20; // more than any list
    int move = 0, finish = 0; // finish: 1 accept, 2 cancel
    if (event.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Keycode key = event.key.key;
        const bool pressed = !event.key.repeat; // E also opens the list at an altar: held on, it must not move it
        move = key == SDLK_UP || key == SDLK_W                      ? -1
               : key == SDLK_DOWN || key == SDLK_S                  ? 1
               : key == SDLK_PAGEUP || (key == SDLK_Q && pressed)   ? -SpartanSaveList::Jump
               : key == SDLK_PAGEDOWN || (key == SDLK_E && pressed) ? SpartanSaveList::Jump
               : key == SDLK_HOME                                   ? -kEnd
               : key == SDLK_END                                    ? kEnd
                                                                    : 0;
        finish = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ? 1
                 : key == SDLK_ESCAPE || key == SDLK_BACKSPACE                   ? 2
                                                                                 : 0;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) r3_down = true;
        move = button == SDL_GAMEPAD_BUTTON_DPAD_UP          ? -1
               : button == SDL_GAMEPAD_BUTTON_DPAD_DOWN      ? 1
               : button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER  ? -SpartanSaveList::Jump
               : button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER ? SpartanSaveList::Jump
                                                             : 0;
        const bool swapped = SpartanSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed) != 0;
        const u8 confirm_btn = swapped ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_SOUTH;
        const u8 cancel_btn = swapped ? SDL_GAMEPAD_BUTTON_SOUTH : SDL_GAMEPAD_BUTTON_EAST;
        finish = button == confirm_btn ? 1 : button == cancel_btn ? 2 : 0;
    } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        // The triggers and R3 are followed here too: left as they were, the next R3 or L2 after the list
        // would open the F1 menu. With R3 held (that menu's combination) a trigger moves nothing.
        const bool left = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
        if (!left && event.gaxis.axis != SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) return false;
        bool& held = left ? l2_down : r2_down;
        const bool down = event.gaxis.value > 16000;
        if (down && !held && !r3_down) move = left ? -kEnd : kEnd;
        held = down;
        if (!move) return false;
    } else {
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP && event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) r3_down = false;
        return event.type == SDL_EVENT_KEY_UP || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    }
    const int count = int(choice_items.size());
    if (move) {
        choice_index = SpartanSaveList::Moved(choice_index, count, move);
    }
    if (finish) {
        choice_result = finish == 1 && count ? choice_index : -2;
        choice_active = false;
        RetireChoiceTextures();
    }
    return true;
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    // F10 for the cheat hotkeys, followed from the events (SDL_GetKeyboardState is already past an
    // F10 release queued behind the number) and before the trophy views, which take their own keys.
    if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) && event.key.key == SDLK_F10) {
        f10_held = event.type == SDL_EVENT_KEY_DOWN;
    }
    if (!initialized) {
        return false;
    }
    if (choice_active && !menu_open) {
        return HandleChoiceEvent(event);
    }
    if (trophy_view && !menu_open) {
        if (trophy_page == 0) {
            return HandleTrophyEvent(event);
        }
        if (HandleTrophyOptionsEvent(event)) {
            return true;
        }
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open || (trophy_view && trophy_page == 1);
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        static const bool capture_key = [] {
            const char* env = std::getenv("SPARTAN_FRAME_CAPTURE_KEY");
            return env && *env == '1';
        }();
        // Hold F9: Right raises the engine frame rate 5 FPS, Left lowers it (held arrows repeat).
        // F9 and the arrows pressed with it never reach the game.
        if (event.key.key == SDLK_F9) {
            return true;
        }
        if ((event.key.key == SDLK_RIGHT || event.key.key == SDLK_LEFT) &&
            SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F9]) {
            if (down) {
                StepEngineFps(event.key.key == SDLK_RIGHT ? 1 : -1);
            }
            return true;
        }
        // Hold F9: Up widens the field of view 5%, Down narrows it, live (3.3.0 part 3).
        if ((event.key.key == SDLK_UP || event.key.key == SDLK_DOWN) && SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F9]) {
            if (down) {
                const int fov = SpartanSettings::StepFov(event.key.key == SDLK_UP ? 1 : -1);
                ShowNotice(std::string(Tr("Field of view")) + ": " + std::to_string(fov) + "%");
            }
            return true;
        }
        // Hold F10 and press 1 to 8: switches that cheat (#320). F10 and those keys never reach the game.
        if (event.key.key == SDLK_F10) {
            return true;
        }
        if (event.key.key >= SDLK_1 && event.key.key <= SDLK_8 && f10_held) {
            if (down && !event.key.repeat) {
                const int number = int(event.key.key - SDLK_1) + 1;
                const int on = SpartanSettings::ToggleCheat(number);
                ShowNotice(std::string(Tr(kCheatNames[number - 1])) + ": " +
                               Tr(on < 0 ? "Unavailable" : on ? "On" : "Off"),
                           2000);
            }
            return true;
        }
        if (event.key.key == SDLK_F12) {
            if (down && !event.key.repeat) {
                VideoCore::RequestScreenshot(VideoCore::ScreenshotRequest::GameOnly);
            }
            return true;
        }
        if (down && !event.key.repeat && capture_key && event.key.key == SDLK_F11) {
            Vulkan::FrameCapture::Request();
            return true;
        }
        if (event.key.key == SDLK_F7) {
            if (down && !event.key.repeat && !is_open && !text_entry_active) {
                auto& hud = SpartanSettings::Get().hud_hidden;
                const bool hidden = !hud.load();
                hud = hidden;
                ShowNotice(Tr(hidden ? "HUD hidden (F7)" : "HUD shown"), 2000);
                SpartanSettings::Save(); // the menu is closed here: nothing else would write it
            }
            return true; // F7 never reaches the game
        }
        if (down && !event.key.repeat && event.key.key == SDLK_F8 && !is_open && !text_entry_active && trophy_ready) {
            SetTrophyView(true); // the trophy list
            return true;
        }
        if (down && !event.key.repeat &&
            (event.key.key == SDLK_F1 || (is_open && event.key.key == SDLK_ESCAPE))) {
            SetOpen(event.key.key == SDLK_F1 ? !is_open : false);
            return true;
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        // R3+L2 opens the menu: L3+R3 is a game action.
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
            if (down && l2_down) {
                SetOpen(!is_open);
                return true;
            }
            if (down && r2_down && !is_open && trophy_ready) { // R3+R2: the trophy list
                SetTrophyView(true);
                return true;
            }
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !l2_down && r3_down) {
                l2_down = true;
                SetOpen(!is_open);
                return true;
            }
            l2_down = down;
        } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !r2_down && r3_down && !is_open && trophy_ready) {
                r2_down = true;
                SetTrophyView(true);
                return true;
            }
            r2_down = down;
        }
        return false;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

// After "Apply and restart", the new options are kept once the game has shown about ten
// seconds of frames after loading (run.py restores the previous ones otherwise).
void ConfirmRestart() {
    static u32 frames = 0;
    auto& s = SpartanSettings::Get();
    if (!s.restart_unconfirmed || loading || ++frames < 600) {
        return;
    }
    s.restart_unconfirmed = false;
    SpartanSettings::Save();
    std::puts("Settings: graphics options confirmed after restart");
}

void SetBackgroundLoading(u32 done, u32 total) {
    background_done = done;
    background_total = total;
}

void SetShaderPrefetch(u32 done, u32 total) {
    if (total && done >= total) {
        prefetch_until = NowMs() + 2000;
    }
    prefetch_done = done;
    prefetch_total = total;
}

void NoteShaderCompiles(u32 pending, u32 started) {
    const s64 now = NowMs();
    if (!compile_pending && compile_until <= now) {
        compile_count = 0; // a new burst
    }
    compile_count += started;
    compile_pending = pending;
    compile_until = now + 2000;
}

void SetLoading(bool active, u32 done, u32 total) {
    loading_done = done;
    loading_total = total;
    loading = active;
}

void AddLoadingSteps(u32 steps) {
    loading_steps |= steps;
}

void SetLoadingReason(u32 reason) {
    loading_reason = reason;
}

void SetLoadingStage(u32 step) {
    loading_stage = step;
}

// The mark on the target lock's enemy: a small white point with a dark edge, over the game's picture.
// The camera tells it every frame of play, so one not told for a while (a pause, a film) is gone.
struct {
    std::atomic<bool> on{false};
    std::atomic<float> right{0.0f}, up{0.0f};
    std::atomic<s64> at{0};
} target_mark;

void SetTargetMark(bool on, float right, float up) {
    target_mark.right.store(right, std::memory_order_relaxed);
    target_mark.up.store(up, std::memory_order_relaxed);
    target_mark.at.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    target_mark.on.store(on, std::memory_order_release);
}

static bool TargetMarked() {
    using Clock = std::chrono::steady_clock;
    return target_mark.on.load(std::memory_order_acquire) &&
           Clock::now().time_since_epoch() - Clock::duration(target_mark.at.load(std::memory_order_relaxed)) <
               std::chrono::milliseconds(200);
}

static void DrawTargetMark() {
    const auto [x, y] = SpartanLayout::InPicture(target_mark.right.load(std::memory_order_relaxed),
                                                 target_mark.up.load(std::memory_order_relaxed),
                                                 SpartanSettings::Get().fov_world.load(std::memory_order_relaxed), picture_shape);
    if (std::abs(x) > 1.0f || std::abs(y) > 1.0f) return;
    const ImVec2 at = GamePicture().At(x, y);
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    draw->AddCircleFilled(at, 8.0f * base_scale, IM_COL32(0, 0, 0, 150));
    draw->AddCircleFilled(at, 5.5f * base_scale, IM_COL32(255, 255, 255, 235));
}

void SetHealthFrame(const SpartanHealth::FrameView& frame, float shape) {
    static constexpr double kStaleMs = 300.0; // no new view: the game is loading or shows a film
    static uint64_t next_hit = 0, last_view = 0;
    picture_shape = std::max(shape, 0.1f); // the target's mark needs it too
    health_shown = health_away = false;
    if (!SpartanHealth::Wanted()) return;
    const auto& s = SpartanSettings::Get();
    const double now = HealthNow();
    auto& shared = SpartanHealth::Shared();
    double at = 0.0;
    SpartanHit hit;
    const bool known = shared.View(frame.view, health_view, at);
    health_away = (known && !health_view.play) || s.hud_context_blocked || menu_open || text_entry_active || choice_active || trophy_view;
    if (!known || health_away || s.hud_hidden || now - at > kStaleMs) {
        while (shared.Take(~uint64_t(0), next_hit, hit)) {}
        health_tracker.Clear();
        return;
    }
    if (frame.view != last_view) {
        while (shared.Take(frame.view, next_hit, hit)) health_tracker.Hit(hit, now);
        static constexpr float kReach[] = {10.0f, 20.0f, 40.0f, 1e9f}; // near, medium, far, no limit (Kratos is 2 tall)
        const bool over = s.enemy_health_bar && s.enemy_bars_supported && s.enemy_bar_place == SpartanSettings::BarOver;
        health_tracker.View(health_view, now, {.when = s.enemy_bar_when, .reach = over ? kReach[std::clamp(s.enemy_bar_distance.load(), 0, 3)] : -1.0f,
                                               .boss_bar = s.boss_health_bar});
        last_view = frame.view;
        if (SpartanHealth::Logging()) {
            static int boss = SPARTAN_BOSS_NONE;
            static float most = 0;
            if (const auto& its = health_tracker.Boss(); its.boss != boss || its.most != most) {
                std::printf("Health log: boss %d %s: %.0f of %.0f, %d marks\n", its.boss, its.object.c_str(), its.health, its.most, its.mark_count);
                std::fflush(stdout);
                boss = its.boss;
                most = its.most;
            }
        }
    }
    if (SpartanHealthView before; frame.before && shared.View(frame.before, before, at))
        health_view = SpartanHealth::Between(before, health_view, frame.share);
    health_shown = health_tracker.AnyBar() || health_tracker.Boss().shown > 0 ||
                   (s.damage_numbers != SpartanSettings::NumbersOff &&
                    (health_tracker.AnyNumber(now) ||
                     (s.damage_numbers == SpartanSettings::NumbersCombo && health_tracker.ComboTotal() > 0.0f)));
}

bool Visible() {
    const auto& s = SpartanSettings::Get();
    return initialized && (loading || background_total || PrefetchActive() || CompileNoteActive() ||
                           menu_open || text_entry_active || choice_active || choice_retiring ||
                           toast_active || SpartanToast::Busy() || trophy_view || s.show_fps || NoticeActive() ||
                           TargetMarked() || health_shown || TopBarOn(HealthNow()));
}

bool CapturesInput() {
    return menu_open || text_entry_active || choice_active || trophy_view;
}

bool GamePaused() {
    return SpartanSettings::Get().pause_game && (menu_open || trophy_view) && !loading;
}

void WaitWhilePaused() {
    // The game's own thread stops here, between two frames: its clock goes on, and the game takes
    // the gap as one long frame, as after a load.
    while (GamePaused()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// imgui_mutex held.
static void StartChoice(const std::string& title, const std::vector<std::string>& items,
                        std::vector<SpartanPng::Image> pictures, int focus,
                        const std::string& preview_label, SpartanPng::Image preview,
                        std::vector<std::string> photos) {
    RetireChoiceTextures();
    choice_row = nullptr;
    choice_names.clear();
    choice_loaded.clear();
    choice_note.clear();
    choice_pictures = std::move(pictures);
    choice_pictures.resize(items.size());
    choice_preview_label = preview_label;
    if (!preview_label.empty()) choice_pictures.push_back(std::move(preview));
    choice_title = title;
    choice_items = items;
    choice_photos = std::move(photos);
    choice_index = focus >= 0 && focus < int(items.size()) ? focus : 0;
    choice_result = -1;
    choice_active = true;
}

void BeginChoice(const std::string& title, const std::vector<std::string>& items,
                 std::vector<SpartanPng::Image> pictures, int focus,
                 const std::string& preview_label, SpartanPng::Image preview,
                 std::vector<std::string> photos) {
    std::scoped_lock lock{imgui_mutex};
    StartChoice(title, items, std::move(pictures), focus, preview_label, std::move(preview), std::move(photos));
}

void BeginList(const std::string& title, std::vector<std::string> names, int focus, SaveRow row, const std::string& note) {
    std::scoped_lock lock{imgui_mutex};
    const size_t count = names.size();
    StartChoice(title, std::vector<std::string>(count), {}, focus, {}, {}, std::vector<std::string>(count));
    choice_row = row;
    choice_names = std::move(names);
    choice_loaded.assign(count, 0);
    choice_note = note;
}

int PollChoice() {
    // SPARTAN_CHOICE_AUTO=1 (automated test runs): the first list (the title screen's Load)
    // accepts its focused item, as Enter would. Only once: the game's own save prompts later
    // would otherwise write new saves.
    static bool auto_accept = [] {
        const char* env = std::getenv("SPARTAN_CHOICE_AUTO");
        return env && env[0] == '1';
    }();
    if (auto_accept) {
        std::scoped_lock lock{imgui_mutex};
        if (choice_active && !choice_items.empty()) {
            auto_accept = false;
            choice_result = choice_index;
            choice_active = false;
            RetireChoiceTextures();
        }
    }
    // The game may delete the chosen save next: a file of it still open here would stay behind (Windows).
    if (std::scoped_lock lock{imgui_mutex}; choice_result != -1 && (Reading(choice_rows_result) || Reading(choice_large_result))) {
        return -1;
    }
    return choice_result;
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

// Every window of a frame, between NewFrame and Render (Render; also tools/overlay_preview.cpp).
void DrawWindows() {
    if (loading) {
        LoadingScreen();
    } else if (TargetMarked()) {
        DrawTargetMark();
    }
    if (menu_open) {
        Menu();
    }
    if (SpartanSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    float corner = ImGui::GetMainViewport()->WorkPos.y + ImGui::GetMainViewport()->WorkSize.y -
                   12.0f * base_scale;
    if (NoticeActive()) {
        Notice(corner);
    }
    if (PrefetchActive() && !loading && !menu_open) {
        ShaderPrefetch(corner);
    }
    if (CompileNoteActive() && !loading && !menu_open) {
        ShaderCompiles(corner);
    }
    if (!loading && !menu_open) {
        HealthDisplay();
    }
    if (background_total && !loading && !menu_open) {
        BackgroundLoading();
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    if (choice_active && !menu_open) {
        ChoiceBox();
    }
    if (trophy_view && !menu_open) {
        TrophyView();
    }
    if (toast_active) {
        ToastBox();
    }
    if (SpartanToast::Busy()) {
        SpartanToast::Draw(base_scale, NoticeTop(0.0f, 10.0f * base_scale) - ImGui::GetMainViewport()->WorkPos.y);
    }
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    // Present interval for the FPS readout (measured also while nothing is drawn).
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    if (ms > 0.0f && ms < 1000.0f) {
        overlay_frames.Add(ms);
    }
    SpartanFrameStats::Note(ms);
    ConfirmRestart();
    NoticeRefusedRenderer();
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1), or a narrow one's width.
    const float scale = SpartanLayout::UiScale(float(extent.width), float(extent.height));
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    UpdateChoiceTextures();
    UpdateToastTextures();
    UpdateTrophyTextures();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    DrawWindows();
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace SpartanOverlay

#ifndef SPARTAN_OVERLAY_PREVIEW // the preview links the library's
// Called by the runtime (src/runtime_services.c) when the game unlocks a trophy. id: the trophy's
// (-1: a plain notice), title: its name, detail: its description (may be empty), png: the trophy's
// icon (the PNG bytes from trophy00.trp) or null for the drawn medal. The theme chosen in the menu
// shows it; the Original notice is drawn here.
extern "C" void spartanportgpu_toast_trophy(int id, const char* title, const char* detail, const unsigned char* png,
                                     uint64_t png_size) {
    if (!title || !title[0]) {
        return;
    }
    using namespace SpartanOverlay;
    if (id >= 0 && SpartanToast::GetOptions().theme != SpartanToast::Theme::Original) {
        SpartanToast::Enqueue(id, false);
        return;
    }
    // The name and description in the language chosen in the game, when it has them.
    const SpartanToast::Entry entry = id >= 0 ? TrophyEntry(id) : SpartanToast::Entry{};
    if (!entry.name.empty()) {
        title = entry.name.c_str();
        detail = entry.detail.c_str();
    }
    SpartanPng::Image image;
    if (png && png_size) {
        SpartanPng::DecodeRgba(png, size_t(png_size), image); // empty on failure: the medal is drawn
    }
    PushNotice(title, detail ? detail : "", std::move(image));
    if (id >= 0) {
        SpartanToast::PlaySound(id);
    }
}

extern "C" void spartanportgpu_toast_icon(const char* text, const unsigned char* png, uint64_t png_size) {
    spartanportgpu_toast_trophy(-1, text, nullptr, png, png_size);
}

extern "C" void spartanportgpu_toast(const char* text) {
    spartanportgpu_toast_trophy(-1, text, nullptr, nullptr, 0);
}

// Called once by the runtime (src/runtime_services.c) with the trophy texts: the in-game list
// (F8 / R3+R2) and the notice labels. The icons are decoded on a worker thread; unlocked is read live.
extern "C" void spartanportgpu_trophy_setup(const SpartanGpuTrophyLabels* labels, const SpartanGpuTrophyInfo* items, int count,
                                     const volatile uint32_t* unlocked) {
    using namespace SpartanOverlay;
    if (!items || count <= 0 || trophy_started.exchange(true)) {
        return;
    }
    struct Item {
        int id;
        std::string name, detail;
        std::vector<unsigned char> png;
    };
    std::vector<Item> list;
    for (int i = 0; i < count; i++) {
        list.push_back({items[i].id, items[i].name ? items[i].name : "", items[i].detail ? items[i].detail : "",
                        items[i].png && items[i].png_size
                            ? std::vector<unsigned char>(items[i].png, items[i].png + items[i].png_size)
                            : std::vector<unsigned char>()});
    }
    TrophyLabels copy;
    if (labels) {
        auto take = [](std::string& to, const char* from) {
            if (from && from[0]) {
                to = from;
            }
        };
        take(copy.heading, labels->heading);
        take(copy.notice, labels->notice);
        take(copy.unlocked, labels->status_unlocked);
        take(copy.locked, labels->status_locked);
        take(copy.all, labels->filter_all);
        take(copy.only_unlocked, labels->filter_unlocked);
        take(copy.only_locked, labels->filter_locked);
        take(copy.counter, labels->counter);
        take(copy.hint, labels->hint);
        take(copy.notifications, labels->notifications);
        take(copy.order_list, labels->order_list);
        take(copy.order_common, labels->order_common);
        take(copy.order_rare, labels->order_rare);
        take(copy.rarity, labels->rarity);
        take(copy.common, labels->common);
        take(copy.rare, labels->rare);
        take(copy.very_rare, labels->very_rare);
        take(copy.ultra_rare, labels->ultra_rare);
        take(copy.hint_order, labels->hint_order);
        take(copy.hint_notifications, labels->hint_notifications);
    }
    std::thread([list = std::move(list), copy = std::move(copy), unlocked]() mutable {
        std::vector<TrophyRow> rows;
        std::vector<SpartanToast::Entry> entries;
        for (Item& item : list) {
            TrophyRow row;
            row.id = item.id;
            row.name = std::move(item.name);
            row.detail = std::move(item.detail);
            row.earned = SpartanTrophyRarity::Earned(row.id, int(list.size()));
            if (!item.png.empty()) {
                SpartanPng::DecodeRgba(item.png.data(), item.png.size(), row.image); // empty on failure
            }
            row.grade = SpartanToast::GradeFromIcon(row.image.rgba.data(), row.image.width, row.image.height);
            if (row.id >= 0 && row.id < 128) {
                if (int(entries.size()) <= row.id) {
                    entries.resize(size_t(row.id) + 1);
                }
                entries[size_t(row.id)] = {row.name, row.detail, row.grade};
            }
            rows.push_back(std::move(row));
        }
        // The language chosen in the game, when it is not the launcher's (whose texts these are).
        const char* env = std::getenv("SPARTAN_UI_LANGUAGE");
        const int language = SpartanUi::language;
        if (language != SpartanUi::FindLanguage(env ? env : "")) {
            const auto texts = ReadTrophyTexts(SpartanUi::Languages[language].code);
            if (texts.count) {
                TakeTrophyTexts(texts, copy, rows, entries);
            }
        }
        {
            std::scoped_lock lock{trophy_entry_mutex};
            trophy_entries = std::move(entries);
        }
        std::scoped_lock lock{imgui_mutex};
        trophy_rows = std::move(rows);
        trophy_labels = std::move(copy);
        trophy_flags = unlocked;
        trophy_ready = true;
    }).detach();
}
#endif // SPARTAN_OVERLAY_PREVIEW
