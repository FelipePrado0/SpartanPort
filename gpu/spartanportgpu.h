/* C interface of the GPU library (gpu/): shadPS4's Liverpool/Vulkan video core,
 * GnmDriver, VideoOut and kernel event queues, adapted to the native loader. */
#ifndef SPARTANGPU_H
#define SPARTANGPU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache */
    const char *user_dir;       /* pipeline cache/logs directory */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
    const char *game_dir;       /* game folder (/app0): shader code for the shader preparation */
} SpartanGpuConfig;
/* Registers kernel event queues (needed with or without graphics). */
void spartanportgpu_register_kernel(void);
/* Creates window, Vulkan device, presenter and GPU command processor. */
int spartanportgpu_init(const SpartanGpuConfig *config);
/* Unless SPARTAN_CACHE_FLUSH_ON_EXIT=0: waits at most two seconds for queued shader-cache
 * writes before window close, guest exit or restart skips destructors. */
void spartanportgpu_flush_cache(void);
/* Function for an imported NID ("NID#lib#mod"), or 0 when the GPU library does not provide it. */
uintptr_t spartanportgpu_resolve(const char *scoped_nid);
/* Called first by the loader's SIGSEGV handler: 1 when a GPU page-tracking fault was handled. */
int spartanportgpu_handle_fault(void *ucontext, void *address);
/* SPARTAN_WRITE_LOG=1: prints the logged GPU-side writes to guest memory near the fault. */
void spartanportgpu_dump_guest_writes(void *ucontext);
/* Keyboard text entry through the game window (IME dialog). begin returns 0 when
 * no window exists; poll returns 0 typing, 1 confirmed, 2 cancelled (UTF-8 text). */
int spartanportgpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int spartanportgpu_text_input_poll(char *out_utf8, uint64_t size);
/* A list for the player to choose from, drawn over the game (save list). Only the rows near the chosen
 * one are read, on another thread: `row` gives, for the name of a row, its text, the PNG drawn beside it
 * and a larger picture file, read when that row is chosen ("*": the photo from
 * spartanportgpu_save_photo_take; "": none). An empty name is the new save. note: lines shown over the
 * list as one, an empty line between two messages ("": none).
 * begin: 0 when no window exists.
 * poll: -1 while open or while a file of the list is still being read, -2 cancelled, else the chosen index. */
typedef void (*SpartanChoiceRow)(const char *name, char *text, size_t text_size, char *icon, size_t icon_size,
                                 char *photo, size_t photo_size);
int spartanportgpu_choice_begin(const char *title, const char *const *names, int count, int focus,
                                SpartanChoiceRow row, const char *note);
int spartanportgpu_choice_poll(void);
/* Photographs the game's next frame, for the save about to be made (before the save list covers it). */
void spartanportgpu_save_photo_take(void);
/* Writes that photo to `path` (JPEG) once it exists; fresh: photographs the next frame instead. */
void spartanportgpu_save_photo_store(const char *path, int fresh);
/* Confirmation with a separate preview of the new save; PNG data is decoded before returning. */
int spartanportgpu_choice_confirm(const char *title, const char *const *items, int count, int focus,
                                 const unsigned char *png, uint64_t size, const char *caption, const char *unavailable);
/* 1 while the in-game settings menu is open: the game's pad input is held neutral. */
int spartanportgpu_overlay_captures_input(void);
/* Game threads: returns once the game is no longer paused by the menu or the trophy list. */
void spartanportgpu_wait_while_paused(void);
/* Controller vibration strength set in the menu, 0 (off) to 100 (the game's own). */
int spartanportgpu_vibration_percent(void);
/* Light bar brightness set in the menu, 0 (off) to 100 (the colour the game set). */
int spartanportgpu_light_bar_percent(void);
/* Menu confirm button: 0 Cross confirms, Circle cancels; 1 Circle confirms, Cross cancels. */
int spartanportgpu_menu_confirm_swap(void);
/* DualSense extras set in the menu (DS_TRIGGERS... of src/dualsense.h) and the speaker gain (0..7). */
unsigned spartanportgpu_dualsense_features(int *speaker_gain);
/* Native Display menu: query (0) or toggle (1); returns 0 off, 1 on, 2 unsupported. */
int spartanportgpu_enemy_health_bar(int toggle);
/* Native Cheats: f00+i query/f10+i toggle (8 cheats); f20+i text/f30+i decrease/f40+i increase/
 * f50+i slider position (6 multipliers); f60 resets multipliers. Graphics Settings: f70+i query,
 * f80+i decrease/f90+i increase (5 controls), fa3 strength position, fb0 defaults. Live Graphics:
 * f75+i query, f85+i toggle or next step, f95 previous step (0 texture quality, 1 shadows,
 * 2 motion blur, 3 bloom; ids in src/graphics_hook.h).
 * Controls: fa4+i query/faa+i decrease/fb1+i increase/fb8+i selected query (6 controls),
 * fb7 restores only the port's controls defaults.
 * Display: fc0+i query/fd0+i decrease/fe0+i increase/ff0+i selected query (8 controls;
 * formatted text), fc9 restart available, fcb confirmed restart request (1 when saved).
 * Text results are stable pointers. */
uint64_t spartanportgpu_native_setting(unsigned function);
/* Master volume of the game's audio set in the menu, 0 to 200 percent (100: the game's own mix;
 * more is boosted behind a soft limiter). Read for every audio buffer. */
int spartanportgpu_audio_volume_percent(void);
/* Speaker layout for the game's 7.1 audio, set in the menu or spartanport.ini (audio_channels):
 * 0 automatic (the device's), 1 stereo, 2 5.1, 3 7.1. Read when an audio port is opened. */
int spartanportgpu_audio_channels(void);
/* SDL_InitSubSystem(SDL_INIT_AUDIO) for every caller in the process (runtime AudioOut, trophy sound),
 * one at a time: SDL's subsystem count is not thread-safe, and a second caller during the first's
 * driver setup gets true with no driver yet, so its streams fail and the game runs silent. */
int spartanportgpu_audio_init(void);
/* Pad, R3 held: R1 (direction 1) or L1 (-1) steps the engine frame rate 5 FPS, applied live. */
void spartanportgpu_engine_fps_step(int direction);
/* The pad thread during a QTE (src/runtime_pad.c): caps the engine frame rate at fps, 0 for no cap.
 * Only stores it (no lock): the present thread applies it within a vblank, unless the menu's
 * auto_safe_fps is off, and engine_fps (saved) never changes. */
void spartanportgpu_engine_fps_cap(int fps);
/* For the log line of the next cap: the prompt kinds counting (SPARTAN_QTE_KIND_* bits, src/qte_hook.h)
 * and the prompt type (+0x10 of the QTE block) when the update counts, else -1. */
void spartanportgpu_engine_fps_cap_qte(unsigned kinds, int type);
/* The overlay or a QTE prompt is up: the hidden HUD shows meanwhile (src/hud_hook.h). */
void spartanportgpu_hud_blocked(int blocked);
/* The cap has been held 20 s: logged once, with the kinds still counting (a hook that also runs
 * outside prompts would keep the game at 60). */
void spartanportgpu_engine_fps_cap_held(unsigned kinds);
/* The video decoder handed the game a picture: a cutscene is on screen (the presenter draws
 * black bars outside its 16:9 picture when the render resolution is not 16:9). */
void spartanportgpu_movie_picture(void);
/* Mouse movement in px that counts as one step of a stick prompt, set in the menu. */
int spartanportgpu_mouse_prompt_distance(void);
/* The pause key (touchpad right) was pressed: it lets go of the mouse lock, or takes it back. */
void spartanportgpu_mouse_pause_key(void);
/* The game has the mouse (the window's lock, relative mode): its movement turns the free camera. */
int spartanportgpu_mouse_locked(void);
/* L2 aim with the mouse, set in the menu: 0 relative (follows movement), 1 absolute. */
int spartanportgpu_mouse_aim_style(void);
/* L2 aim sensitivity in percent (10 to 200), set in the menu. */
int spartanportgpu_mouse_aim_sensitivity(void);
/* Free camera (src/runtime_camera.c) on in the menu or the launcher; G and L3 switch it in play. */
int spartanportgpu_free_camera(void);
int spartanportgpu_shoulder_camera(void);
/* The shoulder camera may lock on an enemy (R3), and where its mark is drawn: right and up of the
 * picture's middle, as shares of the lens' tangent. Told every frame; a mark not told goes away. */
int spartanportgpu_target_lock(void);
void spartanportgpu_target_mark(int on, float right, float up);
/* The damage numbers and the bars over the enemies (src/runtime_health.c, SpartanHit and SpartanHealthView of
 * src/health_hook.h): whether any is on (nothing is read or told while none is), what this game version can
 * give, one loss of health (any thread; never waits for the overlay's drawing) and one frame's view. */
struct SpartanHit;
struct SpartanHealthView;
int spartanportgpu_health_wanted(void);
void spartanportgpu_health_status(int numbers);
void spartanportgpu_health_bars_status(int bars);
/* The game opened its language file (a path of this system): the enemies' names are read from it when asked for. */
void spartanportgpu_health_language_file(const char *path);
void spartanportgpu_health_hit(const struct SpartanHit *hit);
void spartanportgpu_health_view(const struct SpartanHealthView *view);
/* The picture is the Over The Shoulder camera's (1) or the game's (0), told by src/runtime_camera.c. */
void spartanportgpu_shoulder_picture(int on);
/* Title screen (1) or play (0), told by src/runtime_camera.c: the chosen FOV is for play only. */
void spartanportgpu_fov_title(int title);
/* Number of symbols registered by the vendored libraries (diagnostics). */
unsigned spartanportgpu_symbol_count(void);
/* Yields of threads waiting for guest memory copies (CPU report, #209). */
unsigned long long spartanportgpu_copy_yields(void);
/* Trophy notice (any thread), in the theme chosen in the menu. id: the trophy's (-1: a plain notice),
 * title: its name, detail: its description (null or empty: none), png: its icon (PNG bytes; null: a
 * drawn medal). */
void spartanportgpu_toast_trophy(int id, const char *title, const char *detail, const unsigned char *png,
                                 uint64_t png_size);
void spartanportgpu_toast_icon(const char *text, const unsigned char *png, uint64_t png_size);
void spartanportgpu_toast(const char *text);
/* The in-game trophy list (F8 / R3+R2) and the notice labels, handed over once by the runtime.
 * labels: texts of the window and of the notice (null or empty: English). items: the trophies in
 * the order of the list (their strings and png stay valid). unlocked: four 32-bit words, bit
 * id % 32 of word id / 32 set for an unlocked trophy, read live. */
typedef struct {
    const char *heading, *notice, *status_unlocked, *status_locked;
    const char *filter_all, *filter_unlocked, *filter_locked;
    const char *counter; /* "{} of {} unlocked" */
    const char *hint;    /* the keys */
    const char *notifications;                        /* the second page: the notification options */
    const char *order_list, *order_common, *order_rare; /* the orders of the list */
    const char *rarity;                               /* "{}% of players" */
    const char *common, *rare, *very_rare, *ultra_rare; /* the rarity tiers */
    const char *hint_order, *hint_notifications;      /* the keys of the order and of the second page */
} SpartanGpuTrophyLabels;
typedef struct {
    int id;
    const char *name, *detail;
    const unsigned char *png;
    uint64_t png_size;
} SpartanGpuTrophyInfo;
void spartanportgpu_trophy_setup(const SpartanGpuTrophyLabels *labels, const SpartanGpuTrophyInfo *items, int count,
                          const volatile uint32_t *unlocked);
#ifdef __cplusplus
}
#endif
#endif
