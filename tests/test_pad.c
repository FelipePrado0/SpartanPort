#define _GNU_SOURCE
#include <assert.h>
#include <unistd.h>
#include "../src/runtime_pad.c"
#ifdef _WIN32
#define setenv(name, value, overwrite) _putenv_s(name, value)
#endif

static int capture;
static int vibration_percent=100;
static uint16_t rumble_low, rumble_high;
int spartanportgpu_overlay_captures_input(void) { return capture; }
int spartanportgpu_vibration_percent(void) { return vibration_percent; }
static int light_bar_percent_set=100;
int spartanportgpu_light_bar_percent(void) { return light_bar_percent_set; }
unsigned spartanportgpu_dualsense_features(int *speaker_gain) { *speaker_gain=4; return 0; }
static int engine_fps_steps, engine_fps_presses;
void spartanportgpu_engine_fps_step(int direction) { engine_fps_steps+=direction; ++engine_fps_presses; }
static int engine_fps_cap=-1, engine_fps_cap_calls, engine_fps_cap_type=-2, engine_fps_held_calls;
static unsigned engine_fps_cap_kinds, engine_fps_held_kinds;
void spartanportgpu_engine_fps_cap(int fps) { engine_fps_cap=fps; ++engine_fps_cap_calls; }
static int hud_blocked=-1;
void spartanportgpu_hud_blocked(int blocked) { hud_blocked=blocked; }
void spartanportgpu_engine_fps_cap_qte(unsigned kinds, int type) { engine_fps_cap_kinds=kinds; engine_fps_cap_type=type; }
void spartanportgpu_engine_fps_cap_held(unsigned kinds) { engine_fps_held_kinds=kinds; ++engine_fps_held_calls; }
int runtime_file_cronos(void) { return 0; }
static SpartanActorSlot test_actor_slots[2];
uintptr_t spartanport_actor_slots_address(void) { return (uintptr_t)test_actor_slots; }
int spartanportgpu_mouse_prompt_distance(void) { return 48; }
void spartanportgpu_mouse_pause_key(void) {}
int spartanportgpu_mouse_aim_style(void) { return 0; }
int spartanportgpu_mouse_aim_sensitivity(void) { return 100; }
static int camera_stick;
static float camera_x, camera_y;
static int camera_steers, camera_recenters;
int spartanport_camera_stick_enabled(void) { return camera_stick; }
static int camera_on=1, camera_toggles;
int spartanport_camera_on(void) { return camera_on; }
static float camera_yaw;
float spartanport_camera_yaw(void) { return camera_yaw; }
void spartanport_camera_toggle(void) { camera_on=!camera_on; ++camera_toggles; }
void spartanport_camera_steer(float x, float y, float seconds, int recenter) {
    (void)seconds;
    if (recenter) { ++camera_recenters; return; }
    camera_x=x; camera_y=y; ++camera_steers;
}
static unsigned camera_writes;
unsigned spartanport_camera_writes(void) { return camera_writes; }
static int camera_live=1;
static int camera_targets;
void spartanport_camera_target(void) { ++camera_targets; }
int spartanport_camera_live(void) { return camera_live; }
static int mouse_locked, camera_looks;
static float camera_look_x, camera_look_y;
int spartanportgpu_mouse_locked(void) { return mouse_locked; }
void spartanport_camera_look(float right_degrees, float down_degrees) {
    camera_look_x=right_degrees; camera_look_y=down_degrees; ++camera_looks;
}

static bool SDLCALL record_rumble(void *userdata, uint16_t low, uint16_t high) {
    (void)userdata;
    rumble_low=low;
    rumble_high=high;
    return true;
}
static int led_writes;
static uint8_t led_rgb[3];
static bool SDLCALL record_led(void *userdata, uint8_t red, uint8_t green, uint8_t blue) {
    (void)userdata;
    ++led_writes;
    led_rgb[0]=red; led_rgb[1]=green; led_rgb[2]=blue;
    return true;
}
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

static void inject(const char *path, const char *tokens) {
    FILE *f=fopen(path,"w");
    assert(f);
    fputs(tokens,f);
    fclose(f);
    usleep(25000);
}
static PadData read_pad(void) {
    PadData d;
    assert(pad_read_state(1,&d)==0);
    return d;
}
/* One finger in the middle of the left (480) or right (1440) half of the touchpad. */
static int touch_at(const PadData *d, int x) {
    return d->touch_count==1 && d->touches[0].x==x && d->touches[0].y==471;
}
static void pump(void) { SDL_UpdateJoysticks(); SDL_UpdateGamepads(); }

/* Switch attacks: move data in a buffer the scan may read, his stats, and the pad's requests. */
static uint8_t *switch_data;
int runtime_memory_is_mapped(uintptr_t address, uint64_t size) {
    const uintptr_t lo=(uintptr_t)switch_data;
    return switch_data && address>=lo && address+size<=lo+0x20000;
}
static uint8_t *switch_put(unsigned at, uint8_t weapon, unsigned target, uint16_t window_end) {
    uint8_t *b=switch_data+at;
    const int32_t rel=(int32_t)target-(int32_t)at;
    memcpy(b,&rel,4);
    b[0x10]=b[0x11]=0xaa; b[0x2c]=b[0x2d]=0xff; b[0x2e]=0x0f; b[0x2f]=weapon; b[0x30]=b[0x31]=1;
    memcpy(b+0x16,&window_end,2);
    return b;
}
static void test_switch_attack(void) {
    setenv("SPARTAN_SWITCH_ATTACKS","1",1);
    spartanport_switch_status(1);
    switch_data=aligned_alloc(0x10000,0x20000);
    memset(switch_data,0,0x20000);
    /* Switch attack moves: Cestus 0x100 (common) and 0x200, Blades 0x300 and 0x400, Claws 0x500. */
    const uint8_t *claws_to_cestus=switch_put(0x1000,0x10,0x100,0x3c00);
    const uint8_t *claws_to_blades=switch_put(0x1038,0x12,0x300,0x3c00);  /* the Claws block */
    switch_put(0x2000,0x12,0x300,0x3c00);
    const uint8_t *blades_to_claws=switch_put(0x3000,0x13,0x500,0x3c00);
    const uint8_t *blades_to_claws_short=switch_put(0x3100,0x13,0x500,0x3266);
    switch_put(0x4000,0x10,0x100,0x3266);
    const uint8_t *cestus_to_blades_short=switch_put(0x4038,0x12,0x300,0x3266);
    const uint8_t *rare_to_cestus=switch_put(0x5000,0x10,0x200,0x3c00);
    const uint8_t *rare_to_blades=switch_put(0x5038,0x12,0x400,0x3c00);
    switch_put(0x6000,0x12,0x300,0x3c00);
    switch_data[0x6000+0x31]=4;                                /* Cross held: found too */
    uint8_t other[0x38]={0};
    other[0x30]=other[0x31]=1; other[0x2f]=0x06;
    static uint8_t stats[0x300];
    stats[0x20b]=0x12;                                         /* the Blades in his hands */
    const uint32_t owned=1u<<15 | 1u<<17 | 1u<<18;             /* Cestus, Blades, Claws */
    memcpy(stats+0x1c4,&owned,4);
    spartanport_switch.stats=(uintptr_t)stats;
    spartanport_switch.caller=0x1234;

    /* No request: switch branches fail (Cross alone no longer cycles), others are the game's. */
    PadData d={0};
    d.timestamp=now_us();
    apply_switch_attack(&d);
    assert(spartanport_switch_input(blades_to_claws,0x1234)==0 && sw.scanned && sw.found==10);
    assert(spartanport_switch_input(other,0x1234)==2 && spartanport_switch_queue(other)==other);
    assert(spartanport_switch_input(blades_to_claws,0x5678)==0);     /* another caller: never (no cycling) */
    assert(spartanport_switch_input(other,0x5678)==2);
    assert(sw.attack[0][0]==switch_data+0x100 && sw.attack[0][1]==switch_data+0x200);
    assert(sw.attack[2][0]==switch_data+0x300 && sw.attack[2][1]==switch_data+0x400 && sw.attack[3][0]==switch_data+0x500);

    /* L1 + d-pad down: the Cestus. The Blades block's branch to the Claws takes it, swapped for one
     * to the Cestus's common switch attack, with the same timing. */
    d.buttons=BTN_L1; d.timestamp=now_us(); apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_DOWN; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(sw.request==0x10);
    assert(spartanport_switch_input(blades_to_claws,0x1234)==1);
    assert(spartanport_switch_queue(blades_to_claws)==claws_to_cestus && !sw.request);
    assert(spartanport_switch_input(blades_to_claws,0x1234)==0);              /* taken once */

    /* L1 + Cross: the weapon in his hands, the Blades, from the Claws block's branch to the Cestus. */
    sw.last_at=0;
    d.buttons=BTN_L1; d.timestamp=now_us(); apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_CROSS; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(sw.request==SWITCH_CURRENT && spartanport_switch_input(claws_to_cestus,0x1234)==1);
    assert(spartanport_switch_queue(claws_to_cestus)==claws_to_blades && !sw.request);
    /* The same weapon again within SWITCH_REPEAT_US: held back; another weapon is not. */
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_CROSS; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(spartanport_switch_input(claws_to_cestus,0x1234)==0 && spartanport_switch_queue(claws_to_cestus)==claws_to_cestus);
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_RIGHT; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(spartanport_switch_input(blades_to_claws,0x1234)==1 && spartanport_switch_queue(blades_to_claws)==blades_to_claws);
    sw.last_at=0;
    /* A branch with the short timing gets one with the short timing. */
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_CROSS; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(spartanport_switch_queue(blades_to_claws_short)==cestus_to_blades_short);
    /* The rare kind leads to the rare kind; a branch to the requested weapon stays. */
    sw.last_at=0;
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_DOWN; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(spartanport_switch_queue(rare_to_blades)==rare_to_cestus);
    sw.last_at=0;
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_RIGHT; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(spartanport_switch_queue(blades_to_claws)==blades_to_claws && !sw.request);

    /* Not owned (the Whip, d-pad left), or without L1: nothing. A request no move takes lapses. */
    d.buttons=BTN_L1; apply_switch_attack(&d);
    d.buttons=BTN_L1|BTN_LEFT; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(sw.request==0x11 && spartanport_switch_input(blades_to_claws,0x1234)==0 && spartanport_switch_queue(blades_to_claws)==blades_to_claws);
    d.buttons=0; d.timestamp+=SWITCH_REQUEST_US+1000; apply_switch_attack(&d);
    assert(!sw.request);
    d.buttons=BTN_DOWN; d.timestamp=now_us(); apply_switch_attack(&d);
    assert(!sw.request);

    spartanport_switch.stats=0;
    free(switch_data);
    switch_data=NULL;
    setenv("SPARTAN_SWITCH_ATTACKS","0",1);
    sw.loaded=0;
}

/* qte_fps_cap_hysteresis: the engine goes to 60 on a prompt's first frame and back only after
 * QTE_ACTIVE_US + QTE_FPS_HOLD_US without one; a prompt in between keeps it (simulated clock). */
static void test_qte_fps_cap(void) {
    uint8_t block[0x20]={0};
    block[SPARTAN_QTE_TYPE_OFFSET]=2;  /* cross */
    uint64_t t=50000000;
    qte_fps_cap(t);                    /* hooks not installed: nothing */
    assert(engine_fps_cap_calls==0);
    spartanport_qte.block=(uintptr_t)block;
    qte_fps_cap(t+=16000);             /* no prompt frame yet */
    assert(engine_fps_cap_calls==0);
    __atomic_add_fetch(&spartanport_qte.heartbeat,1,__ATOMIC_RELAXED);
    qte_fps_cap(t+=16000);
    assert(engine_fps_cap_calls==1 && engine_fps_cap==60 && engine_fps_cap_type==2);
    assert(engine_fps_cap_kinds==1u<<SPARTAN_QTE_KIND_UPDATE);
    for (int i=0;i<30;++i) {
        __atomic_add_fetch(&spartanport_qte.heartbeat,1,__ATOMIC_RELAXED);
        qte_fps_cap(t+=16000);
    }
    assert(engine_fps_cap_calls==1);
    const uint64_t last=t;             /* the prompt's last frame */
    qte_fps_cap(last+QTE_ACTIVE_US+1); /* the prompt is gone, the cap holds */
    qte_fps_cap(last+QTE_ACTIVE_US+QTE_FPS_HOLD_US);
    assert(engine_fps_cap_calls==1 && engine_fps_cap==60);
    /* The next prompt 400 ms after the last one ended: the cap stays, no call. */
    block[SPARTAN_QTE_TYPE_OFFSET]=8;  /* 360CW */
    t=last+QTE_ACTIVE_US+400000;
    __atomic_add_fetch(&spartanport_qte.heartbeat,1,__ATOMIC_RELAXED);
    qte_fps_cap(t);
    assert(engine_fps_cap_calls==1 && engine_fps_cap==60);
    /* Then nothing for the full window: back to the player's rate, once. */
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US);
    assert(engine_fps_cap_calls==1);
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap_calls==2 && engine_fps_cap==0);
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+100000);
    assert(engine_fps_cap_calls==2);
    /* A new prompt later: down and up again, with its own type. */
    t+=10000000;
    __atomic_add_fetch(&spartanport_qte.heartbeat,1,__ATOMIC_RELAXED);
    qte_fps_cap(t);
    assert(engine_fps_cap_calls==3 && engine_fps_cap==60 && engine_fps_cap_type==8);
    /* qte_active does not touch the stick-prompt minigame (qte_rotation resets it). */
    qte.passed=true;
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap_calls==4 && engine_fps_cap==0 && qte.passed);
    qte.passed=false;
    spartanport_qte.block=0;
}

/* qte_fps_cap_sequence: a sequence of single presses with 4 s between the prompts (Poseidon's horse)
 * stays at 60 from the first prompt to the last, then goes back once. */
static void test_qte_fps_cap_sequence(void) {
    const int calls=engine_fps_cap_calls;
    spartanport_qte.block=0;
    uint64_t t=400000000;
    for (int press=0;press<5;++press) {
        for (int i=0;i<30;++i) {       /* half a second of prompt frames */
            __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_TIMED],1,__ATOMIC_RELAXED);
            qte_fps_cap(t+=16000);
        }
        if (press<4) for (int i=0;i<250;++i) qte_fps_cap(t+=16000);  /* 4 s to the next prompt */
        assert(engine_fps_cap_calls==calls+1 && engine_fps_cap==60);
    }
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap_calls==calls+2 && engine_fps_cap==0);
}

/* A charged prompt (hold a button: chests, doors) is an animation, not physics: it never caps. */
static void test_qte_fps_cap_charged(void) {
    const int calls=engine_fps_cap_calls;
    spartanport_qte.block=0;
    uint64_t t=900000000;
    for (int i=0;i<120;++i) {
        __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_CHARGED],1,__ATOMIC_RELAXED);
        qte_fps_cap(t+=16000);
    }
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap_calls==calls);
}

/* The Automatic QTE stubs' counters (src/qte_hook.h) start a QTE too, without the rotation hooks;
 * a pause of 1 s between mash bursts keeps the cap; a cap held 20 s is reported once, with the
 * kinds still counting. */
static void test_qte_fps_cap_kinds(void) {
    const int calls=engine_fps_cap_calls;
    spartanport_qte.block=0;           /* only the Automatic QTE hooks */
    uint64_t t=200000000;
    qte_fps_cap(t);
    assert(engine_fps_cap_calls==calls);
    __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_REPEAT],1,__ATOMIC_RELAXED);
    qte_fps_cap(t+=16000);
    assert(engine_fps_cap_calls==calls+1 && engine_fps_cap==60);
    assert(engine_fps_cap_kinds==1u<<SPARTAN_QTE_KIND_REPEAT && engine_fps_cap_type==-1);
    const uint64_t start=t;
    /* Mash bursts of 3 s with 1 s pauses, for 24 s: the cap holds, one 20 s report. */
    while (t-start<24000000) {
        for (int i=0;i<187;++i) {
            __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_REPEAT],1,__ATOMIC_RELAXED);
            if (t-start>10000000) __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_TIMED],1,__ATOMIC_RELAXED);
            qte_fps_cap(t+=16000);
        }
        for (int i=0;i<62;++i) qte_fps_cap(t+=16000);  /* about 1 s without a frame */
        assert(engine_fps_cap_calls==calls+1 && engine_fps_cap==60);
        if (t-start<20000000) assert(engine_fps_held_calls==0);
    }
    assert(engine_fps_held_calls==1);
    assert(engine_fps_held_kinds==((1u<<SPARTAN_QTE_KIND_REPEAT)|(1u<<SPARTAN_QTE_KIND_TIMED)));
    /* Over: back after the window, once. */
    const uint64_t last=t-62*16000;
    qte_fps_cap(last+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap_calls==calls+2 && engine_fps_cap==0 && engine_fps_held_calls==1);
    /* The next long cap reports again. */
    t=last+60000000;
    for (int i=0;i<1300;++i) {
        __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_CIRCLE],1,__ATOMIC_RELAXED);
        qte_fps_cap(t+=16000);
    }
    assert(engine_fps_cap_calls==calls+3 && engine_fps_held_calls==2);
    assert(engine_fps_held_kinds==1u<<SPARTAN_QTE_KIND_CIRCLE);
    qte_fps_cap(t+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap==0);
    /* The stick-prompt minigame follows only the rotation prompt's own frames. */
    uint8_t block[0x20]={0};
    block[SPARTAN_QTE_TYPE_OFFSET]=4;  /* Up180CW, stale from an earlier prompt */
    spartanport_qte.block=(uintptr_t)block;
    __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_REPEAT],1,__ATOMIC_RELAXED);
    t+=5000000;
    assert(qte_rotation(t)==-1);
    __atomic_add_fetch(&spartanport_qte.heartbeat,1,__ATOMIC_RELAXED);
    assert(qte_rotation(t+16000)==0);
    qte_fps_cap(t+16000);
    qte_fps_cap(t+16000+QTE_ACTIVE_US+QTE_FPS_HOLD_US+1);
    assert(engine_fps_cap==0);
    spartanport_qte.block=0;
}

/* Runs the switch attack test, then the pad ABI against a virtual SDL gamepad: rumble, the light
 * bar, touchpad clicks, the L1 chord, the engine frame rate and menu combos, and overlay capture. */
int main(void) {
    test_qte_fps_cap();
    test_qte_fps_cap_kinds();
    test_qte_fps_cap_charged();
    test_qte_fps_cap_sequence();
    test_switch_attack();
    const char *tmp=getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    char path[1024];
    snprintf(path,sizeof(path),"%s/spartanport-pad-test-XXXXXX",tmp);
    int fd=mkstemp(path);
    assert(fd>=0);
    close(fd);
    setenv("SPARTAN_PAD_FILE",path,1);
    setenv("SDL_VIDEODRIVER","dummy",1);
    /* Only the virtual test controller is a gamepad, whatever is plugged in. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT,"0x1d50/0x6189");
    assert(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD));
    assert(pad_init()==0 && pad_open(1,0,0,NULL)==1);

    /* F7 yields only to the overlay and a QTE prompt: a game menu the pad guesses at (up from the
     * start, until a dodge or 2 s of walking) no longer keeps the HUD on screen. */
    PadData hud=read_pad();
    assert(game_menu.up && hud_blocked==0);
    capture=1;
    hud=read_pad();
    assert(hud_blocked==1);
    capture=0;
    hud=read_pad();
    assert(hud_blocked==0);
    __atomic_add_fetch(&spartanport_qte.kinds[SPARTAN_QTE_COUNT_TIMED],1,__ATOMIC_RELAXED);
    hud=read_pad();
    assert(hud_blocked==1);
    usleep(QTE_ACTIVE_US+20000);
    hud=read_pad();
    assert(hud_blocked==0);
    (void)hud;

    /* A click without a touch surface (Back, Tab, Backspace, the pad file) plays like a finger:
     * the touch comes first, the button CLICK_LEAD_US later, and the touch stays CLICK_TAIL_US
     * after the release. SpartanPort opens photo mode on the release of a left click with
     * the finger still down; a touch that appears and vanishes with the button is ignored. */
    inject(path,"cross l3 touchpad_left");
    PadData data=read_pad();
    assert((data.buttons & (BTN_CROSS|BTN_L3))==(BTN_CROSS|BTN_L3));
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,480));
    usleep(60000);
    data=read_pad();
    assert((data.buttons & BTN_TOUCHPAD) && touch_at(&data,480));
    usleep(60000);
    inject(path,"");
    data=read_pad();
    assert(data.buttons==0 && touch_at(&data,480)); /* released: the finger lingers */
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);

    /* A tap shorter than the lead still clicks, for CLICK_HOLD_US. */
    inject(path,"touchpad_right");
    data=read_pad();
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    inject(path,"");
    data=read_pad();
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    usleep(60000);
    data=read_pad();
    assert((data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    usleep(60000);
    data=read_pad();
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);

    /* L1 + the right click is a left click (photo mode on a pad without a touchpad). The side
     * is chosen when the click starts and kept until it ends. */
    inject(path,"l1 touchpad_right");
    data=read_pad();
    assert((data.buttons & BTN_L1) && touch_at(&data,480));
    inject(path,"touchpad_right");
    data=read_pad();
    assert(!(data.buttons & BTN_L1) && touch_at(&data,480));
    inject(path,"");
    data=read_pad(); /* the release is seen here: the tail starts */
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);

    /* The settings menu takes the input and ends a click. A source still held when it closes
     * stays hidden until released: Escape closes the menu and is also the pause key. */
    inject(path,"touchpad_right");
    usleep(60000);
    data=read_pad();
    assert(touch_at(&data,1440));
    capture=1;
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    capture=0;
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    usleep(60000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    inject(path,"");
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    /* Released, the next press clicks again. */
    inject(path,"touchpad_right");
    usleep(60000);
    data=read_pad();
    assert(touch_at(&data,1440));
    inject(path,"");
    data=read_pad(); /* the release is seen here: the tail starts */
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);

    /* Free camera: the right stick turns the camera and the game sees it centred, except with L1
     * (the game's evade) or L2 (the items' aim) held. Off, the game sees the stick as it is. */
    inject(path,"rx=255 ry=0");
    data=read_pad();
    assert(data.right_x==255 && data.right_y==0 && camera_steers==0);
    camera_stick=1;
    data=read_pad();
    assert(data.right_x==128 && data.right_y==128 && camera_x==1 && camera_y==-1);
    inject(path,"rx=140");  /* inside the dead zone */
    data=read_pad();
    assert(data.right_x==128 && camera_x==0);
    inject(path,"l1 rx=255");
    const int steers=camera_steers;
    data=read_pad();
    assert(data.right_x==255 && (data.buttons & BTN_L1) && camera_steers==steers);
    inject(path,"l2 rx=0");
    data=read_pad();
    assert(data.right_x==0 && camera_steers==steers);
    /* A QTE prompt (a button one) on screen: the camera goes back to the game's, the stick reaches
     * the game; once the prompt is gone the stick turns the camera again. */
    static uint8_t prompt[0x20];
    spartanport_qte.block=(uint64_t)(uintptr_t)prompt;
    ++spartanport_qte.heartbeat;
    inject(path,"rx=255");
    data=read_pad();
    assert(data.right_x==255 && camera_recenters==1 && camera_steers==steers);
    usleep(200000);  /* past QTE_ACTIVE_US without a frame: the next prompt may come */
    data=read_pad();
    assert(data.right_x==255 && camera_recenters==2);
    usleep(4000000);  /* five seconds, as the frame rate's cap */
    data=read_pad();
    assert(data.right_x==255 && camera_recenters==3);
    usleep(1000000);
    data=read_pad();
    assert(data.right_x==128 && camera_steers==steers+1);
    spartanport_qte.block=0;
    /* A held button is a prompt as the others. */
    ++spartanport_qte.kinds[SPARTAN_QTE_COUNT_CHARGED];
    data=read_pad();
    assert(data.right_x==255 && camera_recenters==4);
    usleep(5100000);
    /* The keyboard's camera key (G) turns it off: the game's camera, and the stick is the game's
     * again; the key itself never reaches the game. Again, on. */
    inject(path,"camera rx=255");
    data=read_pad();
    assert(camera_toggles==1 && !camera_on && data.right_x==255 && !(data.buttons & CAMERA_TOGGLE));
    data=read_pad();  /* still held: no second toggle */
    assert(camera_toggles==1);
    inject(path,"rx=255");
    data=read_pad();
    inject(path,"camera rx=128");  /* a size of its own: on Windows the file is told apart by mtime and size */
    data=read_pad();
    assert(camera_toggles==2 && camera_on);
    /* The keyboard's lock key (T): one press, one switch of the target lock, and no weapon step. */
    inject(path,"lock");
    data=read_pad();
    assert(camera_targets==1 && !(data.buttons & (TARGET_LOCK|BTN_UP|BTN_DOWN|BTN_LEFT|BTN_RIGHT)));
    data=read_pad();
    assert(camera_targets==1);
    inject(path,"rx=128");
    data=read_pad();
    /* The mouse turns the camera by an angle (0.12° a px at 100 %) while the game has the mouse,
     * not with L2 held (the items' aim keeps it) nor once the window lets go of it. */
    inject(path,"ry=128");
    mouse_locked=1;
    SDL_SetAtomicInt(&mouse_motion[0],100*16);
    SDL_SetAtomicInt(&mouse_motion[1],-50*16);
    data=read_pad();
    assert(camera_looks==1 && fabsf(camera_look_x-12.0f)<1e-4f && fabsf(camera_look_y+6.0f)<1e-4f);
    assert(SDL_GetAtomicInt(&mouse_motion[0])==0 && data.right_x==128);
    SDL_SetAtomicInt(&mouse_motion[0],100*16);
    data=read_pad();
    assert(camera_looks==2);
    data=read_pad();  /* no movement since: no turn either */
    assert(camera_looks==2);
    inject(path,"l2");
    SDL_SetAtomicInt(&mouse_motion[0],100*16);
    data=read_pad();
    assert(camera_looks==2);
    inject(path,"ry=128");
    mouse_locked=0;
    SDL_SetAtomicInt(&mouse_motion[0],100*16);
    data=read_pad();
    assert(camera_looks==2);
    /* Turned camera: the left stick (and the evade with L1) turns with it, so that up goes ahead of
     * the camera. Behind Kratos (half a turn) up is the game's down; a quarter turn left, its left. */
    camera_yaw=3.14159265f;
    inject(path,"ly=0");
    data=read_pad();
    assert(data.left_y==255 && data.left_x>=127 && data.left_x<=129);
    camera_yaw=1.5707963f;
    inject(path,"ly=0 lx=128");
    data=read_pad();
    assert(data.left_x==0 && data.left_y>=127 && data.left_y<=129);
    inject(path,"l1 rx=255 ry=128");
    data=read_pad();
    assert(data.right_y<=1 && data.right_x>=127 && data.right_x<=129);  /* right turns into the game's up */
    /* The pause menu (the touchpad) takes WASD and the right stick as they are, until the game's
     * controller writes the camera again once the settle time is over. */
    const int menu_steers=camera_steers;
    inject(path,"touchpad ly=0 lx=128 rx=255");
    data=read_pad();
    assert(data.left_y==0 && data.left_x==128 && data.right_x==255 && camera_steers==menu_steers);
    ++camera_writes;  /* the frame in flight when it opened */
    inject(path,"ly=0 lx=128 rx=255");
    data=read_pad();
    assert(data.left_y==0 && data.left_x==128 && data.right_x==255);
    usleep(320000);
    data=read_pad();
    assert(data.left_y==0 && data.left_x==128 && data.right_x==255);
    ++camera_writes;  /* play again */
    data=read_pad();
    assert(data.left_x==0 && data.right_x==128 && camera_steers==menu_steers+1);
    /* The title screen (no Kratos): the same, the sticks as they are. */
    camera_live=0;
    data=read_pad();
    assert(data.left_y==0 && data.left_x==128 && data.right_x==255 && camera_steers==menu_steers+1);
    camera_live=1;
    camera_yaw=0;
    camera_stick=0;
    inject(path,"");
    data=read_pad();

    /* Hold R3: each R1 press raises the engine frame rate a step, each L1 press lowers it. Once
     * used, R3, R1 and L1 stay hidden from the game until each one is released (a stray R1
     * would grab in the middle of a ledge). R1 or L1 alone, or R3 alone, reach the game. */
    inject(path,"r3");
    data=read_pad();
    assert(data.buttons==BTN_R3 && engine_fps_presses==0);
    inject(path,"r3 r1 cross");
    data=read_pad();
    assert(engine_fps_steps==1 && engine_fps_presses==1);
    assert(!(data.buttons & (BTN_R3|BTN_R1)) && (data.buttons & BTN_CROSS));
    data=read_pad();  /* held: no repeat */
    assert(engine_fps_presses==1 && !(data.buttons & (BTN_R3|BTN_R1)));
    inject(path,"r3");
    data=read_pad();
    inject(path,"r3 r1");
    data=read_pad();
    assert(engine_fps_steps==2 && engine_fps_presses==2 && data.buttons==0);
    inject(path,"r3 l1");
    data=read_pad();
    assert(engine_fps_steps==1 && engine_fps_presses==3 && data.buttons==0);
    inject(path,"l1");  /* R3 let go first: L1 stays hidden until released */
    data=read_pad();
    assert(data.buttons==0 && engine_fps_presses==3);
    inject(path,"");
    data=read_pad();
    inject(path,"l1");
    data=read_pad();
    assert(data.buttons==BTN_L1 && engine_fps_presses==3);
    inject(path,"r1");
    data=read_pad();
    assert(data.buttons==BTN_R1 && engine_fps_presses==3);
    inject(path,"");
    data=read_pad();
    assert(data.buttons==0);

    /* R3 + R2 opens the trophy list and R3 + L2 the menu: with R3 held the trigger never reaches
     * the game (a stray R2 uses the item), until each one is released. */
    inject(path,"r2");
    data=read_pad();
    assert(data.buttons==BTN_R2 && data.r2==255);
    inject(path,"");
    data=read_pad();
    inject(path,"r3 r2");
    data=read_pad();
    assert(data.buttons==0 && data.r2==0);
    inject(path,"r2");
    data=read_pad();
    assert(data.buttons==0 && data.r2==0);
    inject(path,"r3 l2 cross");
    data=read_pad();
    assert(data.buttons==BTN_CROSS && data.l2==0);
    inject(path,"");
    data=read_pad();
    inject(path,"r3");
    data=read_pad();
    assert(data.buttons==BTN_R3);
    inject(path,"");
    data=read_pad();
    assert(data.buttons==0);

    SDL_VirtualJoystickTouchpadDesc touch={.nfingers=2};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1;
    desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name="spartanport test controller";
    desc.vendor_id=0x1d50;
    desc.product_id=0x6189;
    desc.ntouchpads=1;
    desc.touchpads=&touch;
    desc.Rumble=record_rumble;
    desc.SetLED=record_led;
    SDL_JoystickID id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0);
    SDL_Joystick *joystick=SDL_OpenJoystick(id);
    assert(joystick);
    /* A real touchpad: the fingers and the click go to the game as they are. */
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,0.75f,0.5f,1.0f));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,true,0.25f,1.0f,1.0f));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,true));
    pump();
    data=read_pad();
    assert(gamepad && data.touch_count==2 && (data.buttons & BTN_TOUCHPAD));
    const uint8_t motors[]={255,128};
    assert(pad_vibration(1,motors)==0);
    assert(rumble_low==65535 && rumble_high==32896);
    vibration_percent=50;
    assert(pad_vibration(1,motors)==0);
    assert(rumble_low==32767 && rumble_high==16448);
    vibration_percent=0;
    assert(pad_vibration(1,motors)==0);
    assert(rumble_low==0 && rumble_high==0);
    vibration_percent=100;
    /* The light bar colour the game sets reaches the pad, a null colour is refused, and a reset
     * goes back to the PS4's player 1 blue. */
    const uint8_t red[]={255,16,0,0};
    assert(pad_light_bar(1,red)==0);
    assert(led_writes==1 && led_rgb[0]==255 && led_rgb[1]==16 && led_rgb[2]==0);
    assert(pad_light_bar(1,NULL)==ERR_INVALID_ARG && led_writes==1);
    assert(pad_reset_light_bar(1)==0);
    assert(led_writes==2 && led_rgb[0]==0 && led_rgb[1]==0 && led_rgb[2]==255);
    assert(pad_light_bar(2,red)==ERR_INVALID_HANDLE);
    /* The menu's light bar brightness scales every colour; a change is written at the next read. */
    assert(light_bar_scale(255,100)==255 && light_bar_scale(255,50)==127 && light_bar_scale(255,0)==0);
    assert(light_bar_scale(16,50)==8 && light_bar_scale(255,150)==255);
    light_bar_percent_set=50;
    assert(pad_light_bar(1,red)==0);
    assert(led_writes==3 && led_rgb[0]==127 && led_rgb[1]==8 && led_rgb[2]==0);
    light_bar_percent_set=0;
    (void)read_pad();
    assert(led_writes==4 && led_rgb[0]==0 && led_rgb[1]==0 && led_rgb[2]==0);
    (void)read_pad();
    assert(led_writes==4);
    light_bar_percent_set=100;
    (void)read_pad();
    assert(led_writes==5 && led_rgb[0]==255 && led_rgb[1]==16 && led_rgb[2]==0);
    assert(data.touches[0].x==1439 && data.touches[0].y==471 && data.touches[0].id==0);
    assert(data.touches[1].x==480 && data.touches[1].y==942 && data.touches[1].id==1);
    capture=1;
    data=read_pad();
    assert(data.touch_count==0 && data.buttons==0);
    capture=0;
    /* The click still held when the menu closes stays hidden until released. */
    data=read_pad();
    assert(data.buttons==0);
    usleep(60000);
    data=read_pad();
    assert(data.buttons==0);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,false));
    pump();
    data=read_pad();
    assert(data.buttons==0);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,true));
    /* The click without a finger is played as a left click. */
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,0,0,0));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,false,0,0,0));
    pump();
    data=read_pad();
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,480));
    usleep(60000);
    data=read_pad();
    assert((data.buttons & BTN_TOUCHPAD) && touch_at(&data,480));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,false));
    pump();
    data=read_pad();
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    /* Back (Share, View) is the right click: the pause menu. With L1 it is the left click. */
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_BACK,true));
    pump();
    data=read_pad();
    assert(!(data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    usleep(60000);
    data=read_pad();
    assert((data.buttons & BTN_TOUCHPAD) && touch_at(&data,1440));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_BACK,false));
    pump();
    data=read_pad();
    usleep(220000);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,true));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_BACK,true));
    pump();
    data=read_pad();
    assert((data.buttons & BTN_L1) && !(data.buttons & BTN_TOUCHPAD) && touch_at(&data,480));
    usleep(60000);
    data=read_pad();
    assert((data.buttons & (BTN_L1|BTN_TOUCHPAD))==(BTN_L1|BTN_TOUCHPAD) && touch_at(&data,480));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,false));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_BACK,false));
    pump();
    data=read_pad();
    usleep(220000);
    data=read_pad();
    assert(data.buttons==0 && data.touch_count==0);
    /* Free camera: a tap of L3 alone switches it, one of R3 the target lock; R3 with L2 (the port's menu) or R2 (the trophy
     * list) does not, though overlay_chords has hidden that trigger from the game by then. */
    camera_stick=1;
    const int toggles=camera_toggles, targets=camera_targets;
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_LEFT_STICK,true));
    pump();
    data=read_pad();
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_LEFT_STICK,false));
    pump();
    data=read_pad();
    assert(camera_toggles==toggles+1 && camera_targets==targets);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,true));
    pump();
    data=read_pad();
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,false));
    pump();
    data=read_pad();
    assert(camera_toggles==toggles+1 && camera_targets==targets+1);
    const SDL_GamepadAxis triggers[]={SDL_GAMEPAD_AXIS_LEFT_TRIGGER,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER};
    for (int i=0;i<2;++i) {
        assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,true));
        assert(SDL_SetJoystickVirtualAxis(joystick,triggers[i],32767));
        pump();
        data=read_pad();
        assert(!(data.buttons & (BTN_L2|BTN_R2)));
        assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,false));
        assert(SDL_SetJoystickVirtualAxis(joystick,triggers[i],0));
        pump();
        data=read_pad();
        assert(camera_toggles==toggles+1 && camera_targets==targets+1);
    }
    /* R2 held short of a DualSense's click is hidden from the game but still makes a chord. */
    r2_under_click=true;
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,true));
    pump();
    data=read_pad();
    r2_under_click=false;
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_RIGHT_STICK,false));
    pump();
    data=read_pad();
    assert(camera_toggles==toggles+1 && camera_targets==targets+1);
    camera_stick=0;
    SDL_CloseJoystick(joystick);
    if (gamepad) SDL_CloseGamepad(gamepad);
    gamepad=NULL;
    assert(SDL_DetachVirtualJoystick(id));
    SDL_Quit();
    unlink(path);
    puts("PASS: pad ABI, staged left/right clicks, L1 chord, engine frame rate combo, QTE frame rate cap (all prompt kinds), free camera stick, L3 and R3 taps, SDL touch coordinates, overlay capture, switch attacks");
}
