// Runs the free camera stub (src/camera_hook.h) as the game's render view update would reach it:
// every view calls the port, the view rows the code keeps in registers are reloaded from what the
// port wrote, and the replayed instruction loads xmm8. Then checks the orbit: the
// view stays the world's inverse, the camera keeps its distance to the pivot and faces it.
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <thread>
#include <initializer_list>
#include <windows.h>
#include "../src/camera_hook.h"
#include "../src/scenery_hook.h"
#include "../src/target_hook.h"

// Where the stub resumes: the registers the game reads next, stored after the view.
extern "C" int runtime_savedata_last_story(int, unsigned char*, char*, size_t) { return 0; }
extern "C" void camera_return();
asm(".globl camera_return\ncamera_return:\n"
    "    vmovaps %xmm5, 0x200(%rbx)\n    vmovaps %xmm7, 0x210(%rbx)\n"
    "    vmovaps %xmm13, 0x220(%rbx)\n    vmovaps %xmm12, 0x230(%rbx)\n"
    "    vmovaps %xmm8, 0x240(%rbx)\n    ret\n");

static int applied;
static uint64_t applied_caller;
extern "C" __attribute__((sysv_abi)) void camera_apply(unsigned char* view, uint64_t caller) {
    ++applied;
    applied_caller = caller;
    for (int i = 0; i < 16; ++i) reinterpret_cast<float*>(view)[i] = static_cast<float>(100 + i);
}

// rbx: the render view. The game reaches the site with the stack 16-byte aligned and the
// update's return address 0x28 above it (five pushes).
static void call_stub(unsigned char* stub, void* view, uint64_t caller) {
    asm volatile("sub $0x28, %%rsp\n    mov %2, 0x20(%%rsp)\n    call *%0\n    add $0x28, %%rsp"
                 : : "r"(stub), "b"(view), "r"(caller)
                 : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3",
                   "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
                   "xmm15", "memory", "cc");
}

// The controller's site: rax holds the node, rbx the camera manager; where the stub resumes, rax
// and rdx are read back.
static unsigned char* written_node;
static const unsigned char* written_manager;
extern "C" __attribute__((sysv_abi)) void node_written(unsigned char* node, const unsigned char* manager) {
    written_node = node;
    written_manager = manager;
}
extern "C" void controller_return();
extern "C" uint64_t returned_rax, returned_rdx;
uint64_t returned_rax, returned_rdx;
asm(".globl controller_return\ncontroller_return:\n"
    "    mov %rax, returned_rax(%rip)\n    mov %rdx, returned_rdx(%rip)\n    ret\n");
static void call_controller(unsigned char* stub, void* node, const void* manager) {
    asm volatile("sub $8, %%rsp\n    call *%0\n    add $8, %%rsp"
                 : : "r"(stub), "a"(node), "b"(manager)
                 : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4",
                   "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
                   "memory", "cc");
}

// src/runtime_camera.c, linked in; the menu's Free camera is on.
extern "C" int spartanportgpu_free_camera(void) { return 1; }
static int shoulder;
extern "C" int spartanportgpu_shoulder_camera(void) { return shoulder; }
static int shoulder_picture;
extern "C" int spartanportgpu_target_lock(void) { return 1; }
static int target_marked;
static float target_right, target_up;
extern "C" void spartanportgpu_target_mark(int on, float right, float up) { target_marked = on; target_right = right; target_up = up; }
// The health display's frames (src/runtime_health.c), told while it is on.
static int health_on, health_views, health_play, health_busy;
extern "C" int spartanport_health_enter(void) { return !health_busy; }
extern "C" void spartanport_health_leave(void) {}
extern "C" void spartanport_camera_set_menus(const uintptr_t menus[3]);
extern "C" int spartanportgpu_health_wanted(void) { return health_on; }
extern "C" void spartanport_health_view(const unsigned char*, uint64_t, const float*, uint64_t, uint32_t, float, int play) { ++health_views; health_play = play; }
extern "C" int spartanport_health_ray(float*, uint32_t*) { return 0; }
extern "C" void spartanport_health_ray_result(uint32_t, float, float, double) {}
extern "C" int spartanport_health_logging(void) { return 0; }
extern "C" void spartanport_camera_set_targets(uintptr_t global);
extern "C" void spartanportgpu_shoulder_picture(int on) { shoulder_picture = on; }
extern "C" void spartanport_camera_set_kratos(uintptr_t global);
extern "C" void spartanport_camera_set_control(uintptr_t locked, uintptr_t state);
// The field of view hears every switch between the title screen and play (-1: never told).
static int fov_title = -1;
extern "C" void spartanportgpu_fov_title(int title) { fov_title = title; }
// The level's raycast, faked: it records the filter it was given and, when told to, hits halfway.
alignas(16) static unsigned char fake_filter[SPARTAN_CAMERA_RAY_FILTER_SIZE], fake_hit[SPARTAN_CAMERA_RAY_RESULT_SIZE];
static int fake_ray_calls;
static bool fake_ray_hits;
static float fake_wall_top = -1e9f;  // a low wall: ends below this height are hit at 10%
static uint32_t fake_kinds, fake_excluded, fake_flags;
typedef float FakeV4 __attribute__((vector_size(16)));
extern "C" __attribute__((sysv_abi)) int fake_ray(FakeV4 start, FakeV4 end) {
    ++fake_ray_calls;
    std::memcpy(&fake_kinds, fake_filter, 4);
    std::memcpy(&fake_excluded, fake_filter + 4, 4);
    std::memcpy(&fake_flags, fake_filter + 8, 4);
    const float share = end[1] < fake_wall_top ? 0.1f : 0.5f;
    if (!fake_ray_hits && !(end[1] < fake_wall_top)) return 0;
    const float point[3] = {start[0] + (end[0] - start[0]) * share, start[1] + (end[1] - start[1]) * share,
                            start[2] + (end[2] - start[2]) * share};
    std::memcpy(fake_hit, point, sizeof(point));
    return 1;
}
extern "C" void spartanport_camera_set_ray(uintptr_t function, uintptr_t filter, uintptr_t hit);
extern "C" void spartanport_camera_set_scenery(uintptr_t step, uintptr_t files, uintptr_t find);
extern "C" __attribute__((sysv_abi)) void spartanport_camera_scenery(void);
// No actor recorded (the watch tool's actor search stays idle).
extern "C" uintptr_t spartanport_actor_slots_address(void) { return 0; }
extern "C" uintptr_t runtime_player_object;
uintptr_t runtime_player_object;
extern "C" {
int spartanport_camera_configure(void);
void spartanport_camera_set_player_global(uintptr_t address);
__attribute__((sysv_abi)) void spartanport_camera_apply(unsigned char* render_view, uint64_t caller);
__attribute__((sysv_abi)) void spartanport_camera_node_written(unsigned char* node, const unsigned char* manager);
}

static float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static bool close_to(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// The view times the world is the identity.
static void check_inverse(const unsigned char* render_view) {
    const float* view = reinterpret_cast<const float*>(render_view + SPARTAN_CAMERA_VIEW);
    const float* world = reinterpret_cast<const float*>(render_view + SPARTAN_CAMERA_WORLD);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) sum += world[r * 4 + k] * view[k * 4 + c];
            assert(close_to(sum, r == c ? 1.0f : 0.0f));
        }
}

// A camera at (0, 2, 10) looking down -z (projection [2][3] = -1), the game's view filled in.
static void make_view(unsigned char* render_view) {
    std::memset(render_view, 0, 0x300);
    float* world = reinterpret_cast<float*>(render_view + SPARTAN_CAMERA_WORLD);
    float* view = reinterpret_cast<float*>(render_view + SPARTAN_CAMERA_VIEW);
    float* projection = reinterpret_cast<float*>(render_view + SPARTAN_CAMERA_PROJECTION);
    world[0] = world[5] = world[10] = world[15] = 1;
    world[13] = 2;
    world[14] = 10;
    view[0] = view[5] = view[10] = view[15] = 1;
    view[13] = -2;
    view[14] = -10;
    projection[11] = -1;
}

int main(int argc, char** argv) {
    auto* code = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(code);
    assert(spartanport_camera_build_stub(code, reinterpret_cast<uintptr_t>(&camera_apply),
                                         reinterpret_cast<uintptr_t>(&camera_return)) < 128);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);

    alignas(64) static unsigned char view[0x300];
    float* rows = reinterpret_cast<float*>(view);
    for (int i = 0; i < 16; ++i) rows[i] = static_cast<float>(i);
    for (int i = 0; i < 4; ++i) reinterpret_cast<float*>(view + 0x140)[i] = static_cast<float>(50 + i);

    // The port rewrites the view and the registers hold the new rows; the instruction is replayed.
    assert(rows[0] == 0);
    call_stub(code, view, 0x5cc4a0);
    assert(applied == 1 && applied_caller == 0x5cc4a0);
    const float* registers = reinterpret_cast<float*>(view + 0x200);
    for (int i = 0; i < 16; ++i) assert(registers[i] == static_cast<float>(100 + i));
    assert(reinterpret_cast<float*>(view + 0x240)[0] == 50);

    // Orbit in place: the position stays, the view is the new world's inverse.
    const float up[3] = {0, 1, 0};
    alignas(64) static unsigned char render_view[0x300];
    float* world = reinterpret_cast<float*>(render_view + SPARTAN_CAMERA_WORLD);
    make_view(render_view);
    SpartanCameraState state = {};
    state.yaw = 1.5707963f;  // a quarter turn
    spartanport_camera_orbit(render_view, &state, up);
    assert(close_to(world[12], 0) && close_to(world[13], 2) && close_to(world[14], 10));
    assert(close_to(world[8], 1) && close_to(world[10], 0));  // the third axis turned a quarter around y
    check_inverse(render_view);

    // Orbit around a pivot 10 units ahead, (0, 2, 0): same distance, still facing it.
    for (const float pitch : {0.0f, 0.5f, -0.4f}) {
        make_view(render_view);
        state.yaw = 0.7f;
        state.pitch = pitch;
        state.distance = 10;
        spartanport_camera_orbit(render_view, &state, up);
        const float to_pivot[3] = {0 - world[12], 2 - world[13], 0 - world[14]};
        assert(close_to(std::sqrt(dot(to_pivot, to_pivot)), 10));
        const float forward[3] = {-world[8], -world[9], -world[10]};
        assert(close_to(dot(forward, to_pivot), 10));
        assert(close_to(world[1], 0));  // the right axis stays level: no roll
        check_inverse(render_view);
    }
    // The floor: the camera at (0, 2, 10) looks at a pivot at (0, 0, 0); a pitch that would take it
    // below height 1 stops where it meets it, one that keeps it above stays, and when the game's own
    // camera is lower than the floor the pitch that leaves the camera higher of the two wins.
    {
        make_view(render_view);
        float pose[16];
        std::memcpy(pose, world, sizeof(pose));
        const float pivot[3] = {0, 0, 0};
        SpartanCameraState floor_state = {};
        for (const float pitch : {0.6f, -0.6f}) {
            floor_state.pitch = pitch;
            const float lower = spartanport_camera_orbit_height(pose, pivot, &floor_state, pitch, up);
            if (lower >= 1) {
                assert(spartanport_camera_floor_pitch(pose, pivot, &floor_state, up, 1) == pitch);
                continue;
            }
            const float held = spartanport_camera_floor_pitch(pose, pivot, &floor_state, up, 1);
            assert(std::fabs(held) < std::fabs(pitch) && held * pitch >= 0);
            assert(close_to(spartanport_camera_orbit_height(pose, pivot, &floor_state, held, up), 1));
            // The game's camera (height 2) under a floor at 3: stay with it rather than go lower.
            assert(spartanport_camera_floor_pitch(pose, pivot, &floor_state, up, 3) == 0);
        }
    }
    // Held motion blur: the previous view×projection is view * projection (row vectors).
    {
        alignas(64) static unsigned char blur_view[0x300];
        float* v = reinterpret_cast<float*>(blur_view + SPARTAN_CAMERA_VIEW);
        float* p = reinterpret_cast<float*>(blur_view + SPARTAN_CAMERA_PROJECTION);
        for (int i = 0; i < 16; ++i) v[i] = static_cast<float>(i + 1), p[i] = static_cast<float>((i * 7) % 5 - 2);
        spartanport_camera_hold_blur(blur_view);
        const float* previous = reinterpret_cast<float*>(blur_view + SPARTAN_CAMERA_PREVIOUS_VIEW_PROJECTION);
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column) {
                float expected = 0;
                for (int k = 0; k < 4; ++k) expected += v[row * 4 + k] * p[k * 4 + column];
                assert(close_to(previous[row * 4 + column], expected));
            }
        assert(reinterpret_cast<float*>(blur_view + SPARTAN_CAMERA_VIEW)[0] == 1);  // the view is left alone
    }
    // The controller's stub: the port gets the node and the manager, rax comes back, rdx holds the
    // counter.
    static uint64_t counter;
    alignas(64) static unsigned char node[0x160], manager[0x300];
    assert(spartanport_camera_build_controller_stub(code + 128, reinterpret_cast<uintptr_t>(&node_written),
                                                    reinterpret_cast<uintptr_t>(&counter),
                                                    reinterpret_cast<uintptr_t>(&controller_return)) < 128);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    call_controller(code + 128, node, manager);
    assert(written_node == node && written_manager == manager && returned_rax == reinterpret_cast<uintptr_t>(node) &&
           returned_rdx == reinterpret_cast<uintptr_t>(&counter));

    // The port (src/runtime_camera.c) with the stick on: the node and the view take the turned
    // matrix, again and again without adding up, and the game's own one when the stick is back.
    _putenv_s("SPARTAN_FREE_CAMERA", "1");
    spartanport_camera_configure();
    alignas(64) static unsigned char gameplay[0x400];
    make_view(gameplay);
    const uint64_t head = reinterpret_cast<uintptr_t>(gameplay + 0x380);  // the list's one entry
    const uint64_t camera = reinterpret_cast<uintptr_t>(node);
    const uint32_t priority = 0x200;
    std::memcpy(gameplay + SPARTAN_CAMERA_LIST, &head, 8);
    std::memcpy(gameplay + 0x380, &head, 8);
    std::memcpy(gameplay + 0x380 + SPARTAN_CAMERA_LIST_NODE, &camera, 8);
    std::memcpy(gameplay + 0x380 + SPARTAN_CAMERA_LIST_PRIORITY, &priority, 4);
    float clean[16];
    std::memcpy(clean, gameplay + SPARTAN_CAMERA_WORLD, sizeof(clean));
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
    const int16_t no_parent = -1;
    std::memcpy(node + SPARTAN_CAMERA_NODE_PARENT, &no_parent, 2);
    spartanport_camera_apply(gameplay, 0);  // a new camera: the game's framing
    assert(!std::memcmp(clean, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(clean)));
    spartanport_camera_steer(1, 0, 0.25f, 0);  // 30 degrees to the right
    spartanport_camera_apply(gameplay, 0);
    float turned[16];
    std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
    assert(std::memcmp(turned, clean, sizeof(clean)) && node[SPARTAN_CAMERA_NODE_FLAGS] & 1);
    assert(!std::memcmp(turned, gameplay + SPARTAN_CAMERA_WORLD, sizeof(turned)));
    check_inverse(gameplay);
    assert(close_to(turned[12], 0) && close_to(turned[13], 2) && close_to(turned[14], 10));
    spartanport_camera_apply(gameplay, 0);  // the second update of the frame
    assert(!std::memcmp(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned)));
    // Until the controller runs the port knows no target and turns the camera in place; then it
    // orbits the point the game's camera looks at, 10 ahead, (0, 2, 0): same distance, facing it.
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));  // the controller moves it
    const float target = 10;
    std::memcpy(manager + SPARTAN_CAMERA_MANAGER_DISTANCE, &target, 4);
    spartanport_camera_node_written(node, manager);
    std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
    const float to_target[3] = {0 - turned[12], 2 - turned[13], 0 - turned[14]};
    assert(close_to(std::sqrt(dot(to_target, to_target)), 10) && !close_to(turned[12], 0));
    const float ahead[3] = {-turned[8], -turned[9], -turned[10]};
    assert(close_to(dot(ahead, to_target), 10));
    spartanport_camera_apply(gameplay, 0);  // the view takes the same camera
    assert(!std::memcmp(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned)));
    assert(!std::memcmp(turned, gameplay + SPARTAN_CAMERA_WORLD, sizeof(turned)));
    spartanport_camera_steer(-1, 0, 0.25f, 0);  // back to the game's camera
    spartanport_camera_apply(gameplay, 0);
    assert(!std::memcmp(clean, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(clean)));
    // With the player's object there the camera orbits Kratos, at (3, 0, 0): the same distance to
    // him, the same height above him.
    static uint64_t player_global;
    alignas(16) static unsigned char player[0x100];
    const float kratos[4] = {3, 0, 0, 1};
    std::memcpy(player + SPARTAN_CAMERA_PLAYER_POSITION, kratos, sizeof(kratos));
    player_global = reinterpret_cast<uintptr_t>(player);
    spartanport_camera_set_player_global(reinterpret_cast<uintptr_t>(&player_global));
    spartanport_camera_steer(1, 0, 0.25f, 0);
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
    spartanport_camera_node_written(node, manager);
    std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
    const float before[3] = {clean[12] - kratos[0], clean[13] - kratos[1], clean[14] - kratos[2]};
    const float after[3] = {turned[12] - kratos[0], turned[13] - kratos[1], turned[14] - kratos[2]};
    assert(close_to(dot(before, before), dot(after, after)) && close_to(after[1], before[1]));
    assert(!close_to(turned[12], clean[12]));

    // Walls: the level's raycast from his chest (1.5 above him) to the camera. Clear, the camera
    // stays; a hit halfway brings it in to 0.4 short of the hit at once, on the controller's call
    // only (the view's update reuses it); clear again, it eases back out. The game's filter and hit
    // are as they were after each cast.
    {
        float open[16];
        std::memcpy(open, turned, sizeof(open));
        std::memset(fake_filter, 0xab, sizeof(fake_filter));
        std::memset(fake_hit, 0xcd, sizeof(fake_hit));
        unsigned char kept_filter[sizeof(fake_filter)], kept_hit[sizeof(fake_hit)];
        std::memcpy(kept_filter, fake_filter, sizeof(kept_filter));
        std::memcpy(kept_hit, fake_hit, sizeof(kept_hit));
        spartanport_camera_set_ray(reinterpret_cast<uintptr_t>(&fake_ray), reinterpret_cast<uintptr_t>(fake_filter),
                                   reinterpret_cast<uintptr_t>(fake_hit));
        std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
        spartanport_camera_node_written(node, manager);
        // Two casts: the rise's search (nothing to rise for) and the pull.
        assert(fake_ray_calls == 2 && fake_kinds == SPARTAN_CAMERA_RAY_KINDS &&
               fake_excluded == SPARTAN_CAMERA_RAY_EXCLUDED && fake_flags == SPARTAN_CAMERA_RAY_CLOSEST);
        assert(!std::memcmp(open, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(open)));
        assert(!std::memcmp(kept_filter, fake_filter, sizeof(kept_filter)) && !std::memcmp(kept_hit, fake_hit, sizeof(kept_hit)));

        const float chest[3] = {kratos[0], kratos[1] + 1.5f, kratos[2]};
        const float way[3] = {open[12] - chest[0], open[13] - chest[1], open[14] - chest[2]};
        const float length = std::sqrt(dot(way, way));
        fake_ray_hits = true;
        std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
        spartanport_camera_node_written(node, manager);
        std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
        const float closer[3] = {turned[12] - chest[0], turned[13] - chest[1], turned[14] - chest[2]};
        assert(close_to(std::sqrt(dot(closer, closer)), length * 0.5f - 0.4f));
        assert(close_to(dot(closer, way), std::sqrt(dot(closer, closer)) * length));  // on the same line
        assert(!std::memcmp(turned + 8, open + 8, 3 * sizeof(float)));         // still looking the same way
        assert(!std::memcmp(kept_filter, fake_filter, sizeof(kept_filter)) && !std::memcmp(kept_hit, fake_hit, sizeof(kept_hit)));
        spartanport_camera_apply(gameplay, 0);
        assert(fake_ray_calls == 4 && !std::memcmp(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned)));

        fake_ray_hits = false;
        std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
        spartanport_camera_node_written(node, manager);
        std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
        const float eased[3] = {turned[12] - chest[0], turned[13] - chest[1], turned[14] - chest[2]};
        const float pull = (length * 0.5f - 0.4f) / length;
        assert(close_to(std::sqrt(dot(eased, eased)), length * (pull + (1 - pull) * 0.15f)));

        // Up against a low wall (the way is clear only from higher up): the camera rises over him,
        // a quarter of the rise per cast (pulled in while its way still passes under the wall), and
        // ends above the wall at its full distance, looking down at him.
        fake_wall_top = open[13] + 0.5f;
        for (int cast = 0; cast < 40; ++cast) {
            std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, clean, sizeof(clean));
            spartanport_camera_node_written(node, manager);
        }
        std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
        const float risen[3] = {turned[12] - chest[0], turned[13] - chest[1], turned[14] - chest[2]};
        assert(turned[13] > fake_wall_top && std::sqrt(dot(risen, risen)) > length * 0.95f);
        assert(turned[9] * open[9] >= 0 && std::fabs(turned[9]) > std::fabs(open[9]));  // tilted further down
        fake_wall_top = -1e9f;
        spartanport_camera_set_ray(0, 0, 0);
    }

    // A cut (the game's camera jumped): back to the game's framing, the stick's turn dropped.
    float cut[16];
    std::memcpy(cut, clean, sizeof(cut));
    cut[14] += 20;
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, cut, sizeof(cut));
    spartanport_camera_node_written(node, manager);
    assert(!std::memcmp(cut, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(cut)));

    // No yaw limit by default: the camera goes all the way around Kratos. Half a turn puts it on
    // his other side, at the same distance; a whole turn brings it back where the game had it.
    spartanport_camera_steer(1, 0, 1.5f, 0);  // 180 degrees
    spartanport_camera_node_written(node, manager);
    std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
    const float back[3] = {turned[12] - kratos[0], turned[13] - kratos[1], turned[14] - kratos[2]};
    const float front[3] = {cut[12] - kratos[0], cut[13] - kratos[1], cut[14] - kratos[2]};
    assert(close_to(back[0], -front[0]) && close_to(back[2], -front[2]) && close_to(back[1], front[1]));
    spartanport_camera_steer(1, 0, 1.5f, 0);  // 360
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, cut, sizeof(cut));  // the controller writes the game's camera
    spartanport_camera_node_written(node, manager);
    std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
    for (int i = 0; i < 16; ++i) assert(std::fabs(turned[i] - cut[i]) < 1e-3f);

    // The title screen (the Shell level, its own WADs too) keeps the game's camera until a level of
    // play opens; the game's other files change nothing.
    assert(spartanport_camera_live());
    spartanport_camera_file_opened("/app0/EXEC/WAD/PS4_LE/SHELL.WAD");
    assert(!spartanport_camera_live() && fov_title == 1);
    for (const char* other : {"/app0/EXEC/WAD/PS4_LE/HDS675SHELL.WAD", "/app0/EXEC/WAD/PS4_LE/R_UI.WAD",
                              "/app0/EXEC/WAD/PS4_LE/POSSKYBOX_050.WAD", "/app0/sound/OLY150.BNK"})
        spartanport_camera_file_opened(other);
    assert(!spartanport_camera_live());
    spartanport_camera_steer(1, 0, 0.25f, 0);
    std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, cut, sizeof(cut));
    spartanport_camera_node_written(node, manager);
    assert(!std::memcmp(cut, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(cut)));
    spartanport_camera_file_opened("/app0/EXEC/WAD/PS4_LE/Oly150.WAD");
    assert(spartanport_camera_live() && fov_title == 0);
    spartanport_camera_file_opened("/app0/EXEC/WAD/PS4_LE/SHELL.WAD");
    spartanport_camera_file_opened("/app0/EXEC/WAD/PS4_LE/CHALLENGE01.WAD");
    assert(spartanport_camera_live());

    // The mouse turns it by an angle: 30 degrees to the right, as the stick's quarter second; down
    // looks down, up to the pitch limit.
    spartanport_camera_steer(0, 0, 1, 1);
    spartanport_camera_look(30, 0);
    assert(close_to(spartanport_camera_yaw(), -30 * 0.017453292f));
    spartanport_camera_look(-30, 0);
    spartanport_camera_steer(1, 0, 0.25f, 0);
    assert(close_to(spartanport_camera_yaw(), -30 * 0.017453292f));
    spartanport_camera_steer(0, 0, 1, 1);

    // The shoulder camera: from the game's framing to 0.45 above, 0.6 beside and 2.8 behind Kratos
    // over half a second, looking the player's way; the game's camera turning does not turn it.
    {
        shoulder = 1;
        const auto written = [&](const float* world) {
            std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, world, 16 * sizeof(float));
            spartanport_camera_node_written(node, manager);
            std::memcpy(turned, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(turned));
        };
        const auto in_place = [&](float side, float back) {
            for (int i = 0; i < 3; ++i) {
                const float at = kratos[i] + (i == 1 ? 0.45f : 0) + turned[i] * side + turned[8 + i] * back;
                assert(std::fabs(turned[12 + i] - at) < 1e-3f);
            }
        };
        written(clean);
        assert(!std::memcmp(turned, clean, sizeof(clean)));
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        in_place(0.6f, 2.8f);
        assert(shoulder_picture);
        float looking[3];
        std::memcpy(looking, turned + 8, sizeof(looking));
        float other[16];
        std::memcpy(other, clean, sizeof(other));
        const SpartanCameraState quarter{1.2f, 0, 0, 1, 0, 0};
        const float up[3] = {0, 1, 0};
        spartanport_camera_orbit_about(other, kratos, &quarter, up);
        written(other);
        in_place(0.6f, 2.8f);
        for (int i = 0; i < 3; ++i) assert(std::fabs(turned[8 + i] - looking[i]) < 1e-3f);
        // The game's camera leans: the shoulder's stands level.
        float leaning[16];
        std::memcpy(leaning, clean, sizeof(leaning));
        const float ahead[3] = {clean[8], clean[9], clean[10]};
        for (int row = 0; row < 2; ++row) spartanport_camera_rotate(leaning + row * 4, ahead, std::cos(0.3f), std::sin(0.3f));
        written(leaning);
        assert(std::fabs(turned[1]) < 1e-3f && turned[5] > 0);
        in_place(0.6f, 2.8f);
        // Its own lens while the picture is its, over whatever the game's camera has.
        static float lens = 0.4f;
        const float* const lens_at = &lens;
        std::memcpy(node + SPARTAN_CAMERA_NODE_LENS, &lens_at, sizeof(lens_at));
        written(clean);
        const float own = lens;
        assert(own > 0.8f);
        lens = 0.5f;  // the game changes it
        written(clean);
        assert(close_to(lens, own));
        // The controls taken: the game's framing and lens back over the half second, at once on a cut.
        static int locked = 0, state = SPARTAN_CAMERA_STATE_PLAY;
        spartanport_camera_set_control(reinterpret_cast<uintptr_t>(&locked), reinterpret_cast<uintptr_t>(&state));
        locked = 1;
        spartanport_camera_steer(1, 1, 0.5f, 0);
        written(clean);
        for (int i = 0; i < 16; ++i) assert(std::fabs(turned[i] - clean[i]) < 1e-3f);
        assert(close_to(lens, 0.5f) && !shoulder_picture);
        locked = 0;
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        in_place(0.6f, 2.8f);
        state = 1;
        written(cut);
        assert(!std::memcmp(turned, cut, sizeof(cut)) && close_to(lens, 0.5f));
        state = SPARTAN_CAMERA_STATE_PLAY;
        written(clean);
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        // The game aims between him and his enemies: the shoulder's stays with his body.
        const float between[4] = {9, 2, 9, 1};
        alignas(16) static float body[0x500 / 4];
        static uint64_t his[0x200 / 8] = {0, reinterpret_cast<uintptr_t>(body)};
        static const uint64_t his_global = reinterpret_cast<uintptr_t>(his);
        std::memcpy(body + SPARTAN_CAMERA_ACTOR_MATRIX / 4 + 12, kratos, sizeof(kratos));
        body[SPARTAN_CAMERA_ACTOR_MATRIX / 4 + 13] -= SPARTAN_CAMERA_KRATOS_AIM;
        std::memcpy(player + SPARTAN_CAMERA_PLAYER_POSITION, between, sizeof(between));
        spartanport_camera_set_kratos(reinterpret_cast<uintptr_t>(&his_global));
        written(clean);
        in_place(0.6f, 2.8f);
        // Holding on to a wall or a ceiling, and in a scene acted in the level, the game's camera shows him;
        // in water and while only unhurtable the shoulder's stays. It comes back a second after.
        const auto marks = [&](unsigned move, unsigned unhurt, unsigned carried, bool game) {
            std::memcpy(reinterpret_cast<char *>(body) + SPARTAN_CAMERA_BODY_MOVE, &move, 4);
            std::memcpy(reinterpret_cast<char *>(body) + SPARTAN_CAMERA_BODY_FLAGS, &carried, 4);
            std::memcpy(reinterpret_cast<char *>(his) + SPARTAN_CAMERA_KRATOS_FLAGS, &unhurt, 4);
            spartanport_camera_steer(0, 0, 0.5f, 0);
            written(clean);
            assert(!game || (close_to(lens, 0.5f) && !shoulder_picture));
            if (game) return;
            for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);
            written(clean);
            assert(close_to(lens, 1.0f) && shoulder_picture);
        };
        marks(0x20, 0, 0, true);
        marks(1, 0, 0, false);
        marks(0x10, 0, 0, true);
        marks(0x80, 0, 0, false);
        marks(0x800, 0, 0, true);
        marks(8, SPARTAN_CAMERA_KRATOS_UNHURT, SPARTAN_CAMERA_BODY_CARRIED, true);
        marks(1, 0, 0, false);
        marks(8, 0, SPARTAN_CAMERA_BODY_CARRIED, true);
        marks(1, SPARTAN_CAMERA_KRATOS_UNHURT, 0, false);
        // A flight up or down a shaft is the game's picture, hit or not; an ordinary glide on the wings is the shoulder's.
        marks(0x1000, SPARTAN_CAMERA_KRATOS_UNHURT, 0x180004, true);
        marks(0x1000, 0, 0x80004, true);
        marks(0x1000, SPARTAN_CAMERA_KRATOS_GLIDE, 0x180004, false);
        marks(0x1000, 0x18000 | SPARTAN_CAMERA_KRATOS_GLIDE, 0x100004, false);
        marks(4, 0, 4, false);
        // The wings open a moment before the game marks the glide: that alone does not take the shoulder's picture.
        {
            const auto wings = [&](unsigned flags) {
                const unsigned fly = 0x1000;
                std::memcpy(reinterpret_cast<char *>(body) + SPARTAN_CAMERA_BODY_MOVE, &fly, 4);
                std::memcpy(reinterpret_cast<char *>(his) + SPARTAN_CAMERA_KRATOS_FLAGS, &flags, 4);
                spartanport_camera_steer(0, 0, 0.02f, 0);
            };
            wings(0);
            wings(SPARTAN_CAMERA_KRATOS_GLIDE);
            written(clean);
            assert(close_to(lens, 1.0f) && shoulder_picture);
            marks(1, 0, 0, false);
        }
        // A move a scene puts on him, second in his animator's ring, does it alone.
        {
            alignas(16) static uint64_t animator[64], nodes[2][4], moves[2][32];
            const auto at = [](const void* p) { return reinterpret_cast<uintptr_t>(p); };
            uint64_t* ring = animator + SPARTAN_CAMERA_ANIMATOR_MOVES / 8;
            *ring = at(nodes[0]);
            nodes[0][0] = at(nodes[1]);
            nodes[1][0] = at(ring);
            for (int i = 0; i < 2; ++i) nodes[i][SPARTAN_CAMERA_MOVE_NODE / 8] = at(moves[i]);
            const uint64_t there = at(animator);
            std::memcpy(reinterpret_cast<char *>(body) + SPARTAN_CAMERA_BODY_ANIMATOR, &there, 8);
            const auto move = [&](uint64_t flags, bool game) {
                moves[1][SPARTAN_CAMERA_MOVE_FLAGS / 8] = flags;
                written(clean);
                marks(1, 0, 0, game);
            };
            move(0x10000200, false);  // his evade
            move(0x18200205, false);  // an enemy in his hands
            move(0x10001265, false);  // a long blow
            move(0x10000278, true);
            move(0x10000200, true);  // the end of the same scene
            move(0x20000260, false);
            move(0x10000200, false);
        }
        in_place(0.6f, 2.8f);
        // Magic going down is a spell: the camera stands back while it lasts, and comes in again.
        const auto magic = [&](float left, int frames) {
            std::memcpy(reinterpret_cast<char *>(his) + SPARTAN_CAMERA_KRATOS_MAGIC, &left, 4);
            for (int i = 0; i < frames; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                written(clean);
            }
            return std::hypot(turned[12] - kratos[0], turned[13] - kratos[1], turned[14] - kratos[2]);
        };
        assert(magic(100, 3) < 3.2f && magic(80, 20) > 6);
        assert(magic(90, 170) < 3.2f);
        in_place(0.6f, 2.8f);
        // A new game's level opens under the title: the game's camera until he has left the title's rock.
        spartanport_camera_file_opened("SHELL.WAD");
        spartanport_camera_file_opened("POS050.WAD");
        assert(!spartanport_camera_live());
        float *const feet = reinterpret_cast<float *>(reinterpret_cast<char *>(body) + SPARTAN_CAMERA_ACTOR_MATRIX) + 12;
        feet[0] += 5;
        assert(!spartanport_camera_live());
        feet[0] += 100;
        assert(spartanport_camera_live());
        feet[0] -= 105;
        assert(spartanport_camera_live());
        // The target lock: a tap takes the creature nearest to where the camera looks, keeps it in the
        // middle, a push to a side takes the next one there, a dead one gives way to the next, another
        // tap lets go. A chest (one health point), one far off and one with no place are no targets.
        {
            struct Creature {
                alignas(16) unsigned char body[0x500];
                uint64_t node[0x200 / 8], pose[0x100 / 8];
                float joints[24][16];
            };
            static Creature creature[6];
            alignas(8) static unsigned char table[SPARTAN_TARGET_PLACES * SPARTAN_TARGET_ENTRY];
            const auto put = [&](unsigned i, float x, float z, float health, float most, float wide) {
                Creature &c = creature[i];
                const uint32_t number = i << 23 | 0x40;
                const uint64_t body_at = reinterpret_cast<uintptr_t>(c.body), node_at = reinterpret_cast<uintptr_t>(c.node),
                               pose_at = reinterpret_cast<uintptr_t>(c.pose), joints_at = reinterpret_cast<uintptr_t>(c.joints);
                std::memcpy(table + i * SPARTAN_TARGET_ENTRY + SPARTAN_TARGET_NUMBER, &number, 4);
                std::memcpy(table + i * SPARTAN_TARGET_ENTRY + SPARTAN_TARGET_BODY, &body_at, 8);
                const float at[3] = {x, kratos[1], z};
                std::memcpy(c.body + SPARTAN_BODY_PLACE, at, 12);
                std::memcpy(c.body + SPARTAN_BODY_HEALTH, &health, 4);
                std::memcpy(c.body + SPARTAN_BODY_HEALTH + 4, &most, 4);
                std::memcpy(c.body + SPARTAN_BODY_NODE, &node_at, 8);
                c.body[SPARTAN_BODY_KIND] = 2;
                c.node[SPARTAN_NODE_POSE / 8] = pose_at;
                c.pose[SPARTAN_POSE_NODE / 8] = node_at;
                c.pose[SPARTAN_POSE_JOINTS / 8] = joints_at;
                c.pose[SPARTAN_POSE_COUNT / 8] = 24;
                for (int j = 0; j < 24; ++j) {
                    c.joints[j][12] = x + (j % 3 - 1) * wide;
                    c.joints[j][13] = kratos[1] + (j % 2 ? wide : -wide) * 0.1f;
                    c.joints[j][14] = z;
                }
                c.joints[0][13] = 500;  // a cape the game left far away
            };
            // Ahead of the camera and to its right, in the level plane.
            const float ahead[2] = {-turned[8], -turned[10]}, right[2] = {turned[0], turned[2]};
            const auto stand = [&](unsigned i, float away, float side, float health = 20, float most = 20, float wide = 0.6f) {
                put(i, kratos[0] + ahead[0] * away + right[0] * side, kratos[2] + ahead[1] * away + right[1] * side, health, most, wide);
            };
            stand(1, 6, 1);
            stand(2, 6, 7);
            stand(3, 4, 0, 1, 1);
            stand(4, 200, 0);
            SpartanTarget one;
            const uint64_t at = reinterpret_cast<uintptr_t>(table);
            assert(spartanport_target_read(at, 1, nullptr, 0, &one) && one.number == (1u << 23 | 0x40));
            assert(std::fabs(one.aim[1] - kratos[1] - 0.6f * one.size) < 0.1f && one.size > 0.3f && one.size < 0.7f);
            assert(!spartanport_target_read(at, 0, nullptr, 0, &one) && !spartanport_target_read(at, 3, nullptr, 0, &one));
            assert(!spartanport_target_read(at, 4, kratos, 45, &one));
            assert(spartanport_target_room(0.6f) == 0 && spartanport_target_room(2.2f) > 2 && spartanport_target_room(50) == 12);
            // A colossus: the head, not the middle, which can be under the ground; a head thrown far away is no head.
            stand(5, 9, 0, 300, 300, 8);
            creature[5].joints[6][13] = kratos[1] + 12;
            assert(spartanport_target_read(at, 5, nullptr, 0, &one) && one.size > SPARTAN_TARGET_COLOSSUS && one.aim[1] == kratos[1] + 12);
            creature[5].joints[6][13] = 9000;
            assert(spartanport_target_read(at, 5, nullptr, 0, &one) && one.aim[1] < kratos[1] + 2);
            assert(spartanport_target_head(138) == 10 && spartanport_target_head(145) == 10 && spartanport_target_head(204) == 6);
            // One the game places by its joints only, its own place at the origin: found near him, not from far.
            {
                const float nowhere[3] = {};
                stand(5, 9, 0, 300, 300, 8);
                std::memcpy(creature[5].body + SPARTAN_BODY_PLACE, nowhere, 12);
                assert(spartanport_target_read(at, 5, kratos, 45, &one) && one.place[0] == creature[5].joints[6][12]);
                assert(!spartanport_target_read(at, 5, kratos, 5, &one));
                stand(5, 9, 0, 300, 300, 80);
                std::memcpy(creature[5].body + SPARTAN_BODY_PLACE, nowhere, 12);
                assert(!spartanport_target_read(at, 5, kratos, 1000, &one));
                stand(5, 9, 0);
                std::memcpy(creature[5].body + SPARTAN_BODY_PLACE, nowhere, 12);
                assert(!spartanport_target_read(at, 5, kratos, 45, &one));
                // Not put together yet: its pointers are rubbish, outside any address or where nothing is mapped.
                for (const uint64_t rubbish : {0x2a0027a400000000ull, 0x7ffff0000ull, ~0ull - 7}) {
                    uint64_t was;
                    std::memcpy(&was, creature[5].body + SPARTAN_BODY_NODE, 8);
                    std::memcpy(creature[5].body + SPARTAN_BODY_NODE, &rubbish, 8);
                    assert(!spartanport_target_read(at, 5, kratos, 45, &one));
                    std::memcpy(creature[5].body + SPARTAN_BODY_NODE, &was, 8);
                }
            }
            // The framing: the head of a near colossus in the picture (0.3 half its height) and the camera nearly level.
            for (const float up : {0.7f, 0.4f, 0.1f, -0.3f}) {
                const float back = 14, away = 11, half = 0.3f, pitch = spartanport_target_pitch(up, away, back, half);
                const float over = std::atan2(away * std::sin(up - pitch), back + away * std::cos(up - pitch));
                assert(pitch <= 0.25f && pitch >= std::fmin(up, -0.12f) && over > -0.01f && over < half);
            }
            stand(5, 9, 0, 0);
            static const uint64_t table_global = at;
            spartanport_camera_set_targets(reinterpret_cast<uintptr_t>(&table_global));
            const auto settle = [&] {
                for (int i = 0; i < 24; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                    written(clean);
                }
            };
            const auto looks_at = [&](unsigned i) {
                float to[3];
                std::memcpy(to, creature[i].body + SPARTAN_BODY_PLACE, 12);
                const float d[2] = {to[0] - turned[12], to[2] - turned[14]}, length = std::hypot(d[0], d[1]);
                return (d[0] * -turned[8] + d[1] * -turned[10]) / length / std::hypot(turned[8], turned[10]) > 0.999f;
            };
            written(clean);
            assert(!target_marked);
            spartanport_camera_target();
            settle();
            assert(target_marked && std::fabs(target_right) < 0.05f && looks_at(1));
            spartanport_camera_look(3, 0);  // a small push is not a change
            written(clean);
            settle();
            assert(looks_at(1));
            for (int i = 0; i < 6; ++i) spartanport_camera_look(5, 0);
            settle();
            assert(target_marked && looks_at(2));
            stand(2, 6, 7, 0);
            settle();
            assert(target_marked && looks_at(1));
            stand(5, 9, 0, 300, 300, 4);  // a large one near him: the camera stands farther back
            settle();
            assert(std::hypot(turned[12] - kratos[0], turned[14] - kratos[2]) > 4);
            spartanport_camera_target();
            written(clean);
            assert(!target_marked);
            stand(5, 9, 0, 0);
            for (int i = 0; i < 4; ++i) settle();  // back to its usual place
            spartanport_camera_set_targets(0);
            written(clean);
        }
        // He stands and listens while the game cuts from shot to shot: its framing until he walks away.
        {
            const auto at = [&](float x) { body[SPARTAN_CAMERA_ACTOR_MATRIX / 4 + 12] = x; };
            const auto ticks = [&](int n) { for (int i = 0; i < n; ++i) spartanport_camera_steer(0, 0, 0.1f, 0); };
            const float place = kratos[0];
            at(place);
            written(clean);
            ticks(40);
            written(clean);
            assert(shoulder_picture);
            // A cut of the game's camera while he walks changes nothing.
            for (int i = 1; i <= 6; ++i) { at(place + 0.3f * i); ticks(1); }
            written(cut);
            ticks(1);
            for (int i = 5; i >= 0; --i) { at(place + 0.3f * i); ticks(1); }
            written(clean);
            ticks(20);
            written(clean);
            assert(shoulder_picture);
            // Standing: the game's at once, and through a long shot.
            written(cut);
            ticks(1);
            written(cut);
            assert(!std::memcmp(turned, cut, sizeof(cut)) && !shoulder_picture);
            ticks(300);
            written(cut);
            assert(!std::memcmp(turned, cut, sizeof(cut)));
            // He walks: the shoulder's again, a second and a half after.
            for (int i = 1; i <= 6; ++i) { at(place + 0.3f * i); ticks(1); }
            written(clean);
            ticks(20);
            written(clean);
            assert(shoulder_picture);
            // The scene puts him in his place and cuts at once.
            at(place + 20);
            written(cut);
            ticks(1);
            written(cut);
            assert(!std::memcmp(turned, cut, sizeof(cut)));
            for (int i = 1; i <= 6; ++i) { at(place + 20 + 0.3f * i); ticks(1); }
            written(clean);
            ticks(20);
            written(clean);
            assert(shoulder_picture);
            // A level that just loaded puts him there too: the shoulder's.
            state = 1;
            ticks(1);
            state = SPARTAN_CAMERA_STATE_PLAY;
            at(place);
            written(cut);
            ticks(20);
            written(clean);
            assert(shoulder_picture);
        }
        spartanport_camera_set_kratos(0);
        std::memcpy(player + SPARTAN_CAMERA_PLAYER_POSITION, kratos, sizeof(kratos));
        // Looking far up, the eye stays behind him and hardly below his chest.
        spartanport_camera_look(0, -60);
        written(clean);
        assert(std::fabs(turned[13] - (kratos[1] + 0.45f - 2.8f * std::sin(SPARTAN_CAMERA_BOOM_UP))) < 1e-2f);
        spartanport_camera_look(0, 60);
        written(clean);
        // Walls halfway: beside his head and half the way back, less the margin; never past him.
        fake_ray_hits = true;
        spartanport_camera_set_ray(reinterpret_cast<uintptr_t>(&fake_ray), reinterpret_cast<uintptr_t>(fake_filter),
                                   reinterpret_cast<uintptr_t>(fake_hit));
        for (int i = 0; i < 6; ++i) {  // eased in, over a few hundredths of a second
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            written(other);
        }
        in_place(0, 1.0f);
        fake_ray_hits = false;
        spartanport_camera_set_ray(0, 0, 0);
        // A prompt gives the game's framing back; so does, at once, a scripted scene (the camera
        // moved without the controller), until the controller writes again.
        spartanport_camera_steer(0, 0, 0.5f, 1);
        written(other);
        for (int i = 0; i < 16; ++i) assert(std::fabs(turned[i] - other[i]) < 1e-3f);
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(other);
        assert(std::fabs(turned[12] - other[12]) > 0.1f);
        std::memcpy(node + SPARTAN_CAMERA_NODE_MATRIX, cut, sizeof(cut));
        spartanport_camera_apply(gameplay, 0);
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        spartanport_camera_apply(gameplay, 0);
        assert(!std::memcmp(cut, node + SPARTAN_CAMERA_NODE_MATRIX, sizeof(cut)));
        written(clean);
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        in_place(0.6f, 2.8f);
        shoulder = 0;
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        for (int i = 0; i < 16; ++i) assert(std::fabs(turned[i] - clean[i]) < 1e-3f);
        // The health display hears of every frame while it is on, and that nothing is to be drawn while the
        // controls are taken or the game stands still (paused: neither the camera nor Kratos moves).
        assert(!health_views);
        health_on = 1;
        {
            static int locked = 0, state = SPARTAN_CAMERA_STATE_PLAY;
            spartanport_camera_set_control(reinterpret_cast<uintptr_t>(&locked), reinterpret_cast<uintptr_t>(&state));
            written(clean);
            spartanport_camera_apply(gameplay, 0);
            assert(health_views == 1 && health_play);
            locked = 1;
            written(clean);
            spartanport_camera_apply(gameplay, 0);
            assert(health_views == 2 && !health_play);
            locked = 0;
            for (int i = 0; i < 12; ++i) {
                spartanport_camera_apply(gameplay, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            assert(!health_play);
            written(clean);
            spartanport_camera_apply(gameplay, 0);
            assert(health_play);
            state = 1;
            spartanport_camera_apply(gameplay, 0);
            assert(!health_play);
            state = SPARTAN_CAMERA_STATE_PLAY;
            // One of the game's menus is up: at once, though its own camera moves.
            static int menus[2] = {0, 0};
            const uintptr_t flags[3] = {reinterpret_cast<uintptr_t>(&menus[0]), 0, reinterpret_cast<uintptr_t>(&menus[1])};
            spartanport_camera_set_menus(flags);
            const auto play = [&] { written(clean); spartanport_camera_apply(gameplay, 0); return health_play; };
            assert(play());
            for (int& menu : menus) {
                menu = 1;
                assert(!play());
                menu = 0;
                assert(play());
            }
            const uintptr_t none[3] = {0, 0, 0};                 // not found in this build
            menus[0] = 1;
            spartanport_camera_set_menus(none);
            assert(play());
            // Another thread is at it: this frame is left out.
            const int before = health_views;
            health_busy = 1;
            play();
            assert(health_views == before);
            health_busy = 0;
        }
        health_on = 0;
        // With Kratos's own object there it starts behind him: he faces +x, so does the camera.
        shoulder = 1;
        alignas(16) static float actor[64];
        float* facing = actor + SPARTAN_CAMERA_ACTOR_MATRIX / 4;
        facing[8] = -1;
        std::memcpy(facing + 12, kratos, sizeof(kratos));
        runtime_player_object = reinterpret_cast<uintptr_t>(actor);
        written(clean);
        for (int i = 0; i < 3; ++i) spartanport_camera_steer(0, 0, 0.5f, 0);  // back a second after the game's
        written(clean);
        in_place(0.6f, 2.8f);
        assert(turned[8] < -0.9f && std::fabs(turned[10]) < 1e-3f);
    }
    {   // Scenery parts: a turned camera has all but the special ones, the game's own framing only what it marked.
        static SpartanSceneryFile list, files[2];
        static int steps, finds, definitions[3], level;
        static void* parts[3][11];
        static struct { uint32_t count = 3; char name[3][SPARTAN_SCENERY_NAME_SIZE]; } names;
        std::strcpy(names.name[0], "CXT_BVSCAVE");
        std::strcpy(names.name[1], "CXT_BVSMTNLOD");
        std::strcpy(names.name[2], "CXT_BVSROOM");
        for (int i = 0; i < 3; ++i) parts[i][SPARTAN_SCENERY_DEFINITION / 8] = &definitions[i];
        list.next = &files[0];
        files[0].next = &files[1];
        files[1].next = &list;
        files[0].level = &level;
        files[0].names = reinterpret_cast<const unsigned char*>(&names);
        files[0].part[1] = parts[0];
        files[0].part[2] = parts[1];
        files[0].part[70] = parts[2];
        const auto reset = [] {
            for (auto& file : files) file.highest = 0xffffffffu, file.marked[0] = file.marked[1] = 0;
        };
        void (__attribute__((sysv_abi)) *step)() = [] () __attribute__((sysv_abi)) { ++steps; };
        SpartanSceneryFind find = [] (void*, const char* name) __attribute__((sysv_abi)) -> void* {
            assert(!std::strcmp(name, "CXT_BVSMTNLOD"));
            return ++finds == 1 ? nullptr : &definitions[1];  // the first time it is still loading
        };
        spartanport_camera_set_scenery(reinterpret_cast<uintptr_t>(step), reinterpret_cast<uintptr_t>(&list),
                                       reinterpret_cast<uintptr_t>(find));
        reset();
        spartanport_camera_scenery();
        assert(steps == 1 && files[0].marked[0] == 0);
        for (int i = 0; i < 2; ++i) {
            reset();
            spartanport_camera_scenery();
            assert(finds == 2 && files[0].marked[0] == 2 && files[0].marked[1] == 64 && files[0].highest == 70);
        }
        assert(steps == 3 && files[1].marked[0] == 0 && files[1].highest == 0xffffffffu);
        fov_title = 0;
        spartanport_camera_file_opened("SHELL.WAD");
        reset();
        spartanport_camera_scenery();
        assert(steps == 4 && files[0].marked[0] == 0 && files[0].highest == 0xffffffffu);
    }
    (void)argc;
    (void)argv;
    std::puts("camera-hook-test: OK");
}
